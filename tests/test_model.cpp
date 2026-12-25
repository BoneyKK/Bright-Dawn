// The reader of the game's 3D models (assets/model.h) and their export to
// glTF (assets/gltf.h), on models made up here (nitro_writer.h).
#include <cmath>
#include <cstring>
#include <optional>
#include <string>
#include <vector>

#include "assets/gltf.h"
#include "assets/model.h"
#include "damage.h"
#include "json.h"
#include "nitro_writer.h"
#include "test.h"

namespace {

using bd::assets::Model;
using bd::assets::ModelVertex;
using bd_test::ByteWriter;
using bd_test::Bytes;
using bd_test::Json;
using bd_test::MeshCommands;
using bd_test::ModelSpec;

bool near(double a, double b) { return std::abs(a - b) < 0.002; }
bool is_at(const ModelVertex& v, double x, double y, double z) {
  return near(v.position[0], x) && near(v.position[1], y) && near(v.position[2], z);
}

Model read_one(const ModelSpec& spec) {
  auto models = bd::assets::read_models(bd_test::nitro_file("BMD0", {bd_test::mdl0_block({spec})}));
  if (!models.ok()) std::printf("    %s\n", models.error().message.c_str());
  REQUIRE(models.ok() && models.value().size() == 1);
  return models.value()[0];
}

// A model of one node and one material that draws one mesh.
ModelSpec simple(const Bytes& commands) {
  ModelSpec spec;
  spec.name = "simple";
  spec.nodes = {{"root"}};
  spec.materials = {{"skin", "stone", "stone_pl"}};
  spec.meshes = {{"mesh0", commands}};
  spec.drawing = {0x26, 0, 0, 0, 0, 0x04, 0, 0x05, 0};
  return spec;
}

// An arm of two nodes: `upper` 1 up from the origin, `lower` 2 along x from
// it and turned a quarter about z. The mesh has a corner moved by each, and
// one moved by both (a quarter and three quarters).
ModelSpec arm() {
  ModelSpec spec;
  spec.name = "arm";
  spec.nodes = {{"upper", {0, 1, 0}, {}, 0, {}}, {"lower", {2, 0, 0}, {0, 1}, 8 | 1u << 5, {}}};
  spec.materials = {{"skin", "stone", "stone_pl", 0x7C1F, 0, 0x001F0081}};
  spec.meshes = {{"sleeve", MeshCommands()
                                .begin(0)
                                .add(0x21, {0x1FFu})  // The normal along x, just short of 1.
                                .add(0x14, {0})
                                .corner(0.5, 0, 0)
                                .add(0x14, {1})
                                .corner(0.5, 0, 0)
                                .add(0x14, {2})
                                .corner(2, 2, 0)
                                .end()
                                .bytes()}};
  // Take the model to each node: the opposite of where the nodes are.
  spec.inverse_binds = {{1, 0, 0, 0, 0, 1, 0, -1, 0, 0, 1, 0}, {0, 1, 0, -1, -1, 0, 0, 2, 0, 0, 1, 0}};
  spec.drawing = {0x26, 0, 0, 0, 0,                   // upper, kept in 0
                  0x26, 1, 0, 0, 1,                   // lower, from it, kept in 1
                  0x09, 2, 2, 0, 0, 64, 1, 1, 192,    // both, kept in 2
                  0x02, 0, 1, 0x04, 0, 0x05, 0};
  return spec;
}

struct Glb {
  Json json;
  Bytes binary;

  std::vector<double> data(std::size_t accessor) const {
    const Json& a = json["accessors"][accessor];
    const Json& view = json["bufferViews"][a["bufferView"].index()];
    const std::string& shape = a["type"].string;
    const std::size_t width = shape == "SCALAR" ? 1 : shape == "VEC2" ? 2 : shape == "VEC3" ? 3 : shape == "VEC4" ? 4 : 16;
    const std::size_t kind = a["componentType"].index(), bytes = kind == 5123 ? 2 : 4;
    std::vector<double> out;
    for (std::size_t i = 0; i < a["count"].index() * width; ++i) {
      const std::size_t at = view["byteOffset"].index() + i * bytes;
      REQUIRE(at + bytes <= binary.size() && (i + 1) * bytes <= view["byteLength"].index());
      if (kind == 5126) {
        float f;
        std::memcpy(&f, binary.data() + at, 4);
        out.push_back(f);
      } else {
        out.push_back(kind == 5123 ? bd::le16(binary, at) : bd::le32(binary, at));
      }
    }
    return out;
  }
};

Glb read_glb(const std::vector<std::uint8_t>& file) {
  Glb glb;
  REQUIRE(file.size() > 20 && file.size() % 4 == 0);
  CHECK(bd::le32(file, 0) == 0x46546C67 && bd::le32(file, 4) == 2 && bd::le32(file, 8) == file.size());
  const std::size_t json = bd::le32(file, 12);
  REQUIRE(bd::le32(file, 16) == 0x4E4F534A && 20 + json <= file.size());
  glb.json = Json::parse(std::string(file.begin() + 20, file.begin() + 20 + static_cast<std::ptrdiff_t>(json)));
  if (20 + json == file.size()) return glb;
  REQUIRE(bd::le32(file, 24 + json) == 0x004E4942 && 28 + json + bd::le32(file, 20 + json) == file.size());
  glb.binary.assign(file.begin() + 28 + static_cast<std::ptrdiff_t>(json), file.end());
  CHECK(glb.json["buffers"][0]["byteLength"].index() == glb.binary.size());
  return glb;
}

// Each node's matrix (column by column) in the scene, as a viewer works it
// out from the file.
using Matrix = std::vector<double>;
Matrix times(const Matrix& a, const Matrix& b) {
  Matrix out(16, 0);
  for (std::size_t c = 0; c < 4; ++c)
    for (std::size_t r = 0; r < 4; ++r)
      for (std::size_t i = 0; i < 4; ++i) out[c * 4 + r] += a[i * 4 + r] * b[c * 4 + i];
  return out;
}
void place_nodes(const Json& nodes, std::size_t node, const Matrix& parent, std::vector<Matrix>& places) {
  const Json& n = nodes[node];
  const auto list = [&n](const char* key, std::vector<double> values) {
    if (n.has(key))
      for (std::size_t i = 0; i < values.size(); ++i) values[i] = n[key][i].number;
    return values;
  };
  const auto t = list("translation", {0, 0, 0}), q = list("rotation", {0, 0, 0, 1}), s = list("scale", {1, 1, 1});
  const double x = q[0], y = q[1], z = q[2], w = q[3];
  CHECK(near(x * x + y * y + z * z + w * w, 1));
  const Matrix own = {(1 - 2 * (y * y + z * z)) * s[0], 2 * (x * y + z * w) * s[0], 2 * (x * z - y * w) * s[0], 0,
                      2 * (x * y - z * w) * s[1], (1 - 2 * (x * x + z * z)) * s[1], 2 * (y * z + x * w) * s[1], 0,
                      2 * (x * z + y * w) * s[2], 2 * (y * z - x * w) * s[2], (1 - 2 * (x * x + y * y)) * s[2], 0,
                      t[0], t[1], t[2], 1};
  places.at(node) = times(parent, own);
  if (n.has("children"))
    for (const Json& child : n["children"].list) place_nodes(nodes, child.index(), places.at(node), places);
}

// The corners of a mesh of the file as a viewer moves them with its skin.
std::vector<std::vector<double>> shown_corners(const Glb& glb, std::size_t mesh) {
  std::vector<Matrix> places(glb.json["nodes"].size(), Matrix(16, 0));
  const Matrix identity = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
  for (const Json& root : glb.json["scenes"][0]["nodes"].list) place_nodes(glb.json["nodes"], root.index(), identity, places);
  const Json& attributes = glb.json["meshes"][mesh]["primitives"][0]["attributes"];
  const Json& skin = glb.json["skins"][0];
  const auto positions = glb.data(attributes["POSITION"].index()), joints = glb.data(attributes["JOINTS_0"].index());
  const auto weights = glb.data(attributes["WEIGHTS_0"].index()), inverses = glb.data(skin["inverseBindMatrices"].index());
  std::vector<std::vector<double>> out;
  for (std::size_t v = 0; v * 3 < positions.size(); ++v) {
    std::vector<double> place(3, 0);
    for (std::size_t j = 0; j < 4; ++j) {
      const auto joint = static_cast<std::size_t>(joints[v * 4 + j]);
      const auto start = inverses.begin() + static_cast<std::ptrdiff_t>(joint * 16);
      const Matrix m = times(places.at(skin["joints"][joint].index()), Matrix(start, start + 16));
      for (std::size_t i = 0; i < 3; ++i)
        place[i] += weights[v * 4 + j] * (m[i] * positions[v * 3] + m[4 + i] * positions[v * 3 + 1] +
                                          m[8 + i] * positions[v * 3 + 2] + m[12 + i]);
    }
    out.push_back(place);
  }
  return out;
}

bd::assets::Picture picture(int size, std::uint8_t alpha) {
  bd::assets::Picture p;
  p.width = p.height = size;
  p.rgba.assign(static_cast<std::size_t>(size * size) * 4, 255);
  p.rgba[3] = alpha;  // Of one texel.
  return p;
}

}  // namespace

TEST(model_corners_in_every_form_and_lists_of_every_kind) {
  // 10 bits a coordinate, only two of them, a difference; and the colours.
  const auto two = [](double a, double b) {
    return (static_cast<std::uint32_t>(std::lround(a * 4096)) & 0xFFFF) | static_cast<std::uint32_t>(std::lround(b * 4096)) << 16;
  };
  Model m = read_one(simple(MeshCommands()
                                .begin(0)
                                .add(0x20, {31u | 15u << 5})
                                .add(0x22, {0xFFF00020u})  // 2 and -1 texels.
                                .corner(1, 2, 3)
                                .add(0x24, {64u | (0x3FFu << 10) | (128u << 20)})
                                .add(0x25, {two(-1, 1.5)})
                                .add(0x26, {two(4, 5)})
                                .add(0x27, {two(6, 7)})
                                .add(0x28, {1u | 0x3FFu << 10})
                                .end()
                                .bytes()));
  REQUIRE(m.meshes.size() == 1 && m.meshes[0].vertices.size() == 6);
  const std::vector<ModelVertex>& v = m.meshes[0].vertices;
  CHECK(is_at(v[0], 1, 2, 3));
  CHECK(is_at(v[1], 1, -1.0 / 64, 2));
  CHECK(is_at(v[2], -1, 1.5, 2));
  CHECK(is_at(v[3], 4, 1.5, 5));
  CHECK(is_at(v[4], 4, 6, 7));
  CHECK(v[5].position[0] == 4 + 1 / 4096.0f && v[5].position[1] == 6 - 1 / 4096.0f);
  CHECK(v[0].colour == (std::array<std::uint8_t, 3>{31, 15, 0}) && v[0].texel == (std::array<float, 2>{2, -1}));
  CHECK(!m.meshes[0].lit && m.meshes[0].triangles == (std::vector<std::uint32_t>{0, 1, 2, 3, 4, 5}));
  CHECK(m.notes.empty());

  const auto triangles = [](unsigned kind, int corners) {
    MeshCommands c;
    c.begin(kind);
    for (int i = 0; i < corners; ++i) c.corner(i, 0, 0);
    return read_one(simple(c.end().bytes())).meshes[0].triangles;
  };
  // Corners that complete nothing are left out; every other triangle of a
  // strip runs the other way.
  CHECK(triangles(0, 5) == (std::vector<std::uint32_t>{0, 1, 2}));
  CHECK(triangles(1, 5) == (std::vector<std::uint32_t>{0, 1, 2, 0, 2, 3}));
  CHECK(triangles(2, 5) == (std::vector<std::uint32_t>{0, 1, 2, 2, 1, 3, 2, 3, 4}));
  CHECK(triangles(3, 6) == (std::vector<std::uint32_t>{0, 1, 3, 0, 3, 2, 2, 3, 5, 2, 5, 4}));
}

TEST(model_nodes_and_the_corners_they_move) {
  const Model m = read_one(arm());
  REQUIRE(m.nodes.size() == 2);
  CHECK(m.name == "arm" && m.nodes[0].name == "upper" && m.nodes[0].parent == -1 && m.nodes[1].parent == 0);
  // A quarter turn about z: x to y.
  CHECK(m.nodes[1].rotation == (bd::assets::Rotation{0, -1, 0, 1, 0, 0, 0, 0, 1}));
  REQUIRE(m.meshes.size() == 1 && m.meshes[0].vertices.size() == 3);
  const std::vector<ModelVertex>& v = m.meshes[0].vertices;
  CHECK(is_at(v[0], 0.5, 1, 0));
  CHECK(is_at(v[1], 2, 1.5, 0));
  CHECK(is_at(v[2], 2, 2, 0));  // As sent: it is given in the model at rest.
  CHECK(near(v[0].normal[0], 1) && near(v[1].normal[1], 1) && near(v[2].normal[0], 1));
  const auto& shares = m.matrices[v[2].matrix].influences;
  REQUIRE(shares.size() == 2);
  CHECK(shares[0].node == 0 && shares[0].weight == 0.25 && shares[1].node == 1 && shares[1].weight == 0.75);
  REQUIRE(m.matrices[v[1].matrix].influences.size() == 1);
  CHECK(m.matrices[v[1].matrix].influences[0].node == 1);
  // Lit: the material's diffuse colour.
  CHECK(m.meshes[0].lit && v[0].colour == (std::array<std::uint8_t, 3>{31, 0, 31}));
}

TEST(model_rotations_about_an_axis) {
  // The nine places of the one; the numbers are a cosine and a sine.
  const double c = 0.8, s = 0.6;
  const std::vector<std::vector<double>> want = {{1, 0, 0, 0, c, -s, 0, s, c}, {0, c, -s, 1, 0, 0, 0, s, c},
                                                 {0, c, -s, 0, s, c, 1, 0, 0}, {0, 1, 0, c, 0, -s, s, 0, c},
                                                 {c, 0, -s, 0, 1, 0, s, 0, c}, {c, 0, -s, s, 0, c, 0, 1, 0},
                                                 {0, 0, 1, c, -s, 0, s, c, 0}, {c, -s, 0, 0, 0, 1, s, c, 0},
                                                 {c, -s, 0, s, c, 0, 0, 0, 1}};
  for (unsigned form = 0; form < 9; ++form) {
    ModelSpec spec = simple(MeshCommands().bytes());
    spec.nodes = {{"root", {1, 2, 3}, {c, s}, form | 1u << 5, {2, 3, 4}}};
    const Model m = read_one(spec);
    for (std::size_t i = 0; i < 9; ++i) CHECK(near(m.nodes[0].rotation[i], want[form][i]));
    CHECK(near(m.nodes[0].translation[2], 3) && near(m.nodes[0].scale[1], 3));
  }
  // The other two signs, and a whole rotation.
  ModelSpec spec = simple(MeshCommands().bytes());
  spec.nodes = {{"root", {}, {c, s}, 1u << 4 | 1u << 6, {}}};
  bd::assets::Rotation r = read_one(spec).nodes[0].rotation;
  CHECK(r[0] == -1 && near(r[4], c) && near(r[5], s) && near(r[7], s) && near(r[8], -c));
  spec.nodes = {{"root", {}, {0.1, 0.2, 0.3, 0.4, 0.5, 0.6, 0.7, 0.8, 0.9}, 0, {5, 6, 7}}};
  const Model m = read_one(spec);
  for (std::size_t i = 0; i < 9; ++i) CHECK(near(m.nodes[0].rotation[i], 0.1 * static_cast<double>(i + 1)));
  CHECK(near(m.nodes[0].scale[2], 7));
}

TEST(model_materials_and_scales) {
  ModelSpec spec = simple(MeshCommands().begin(0).add(0x22, {0x00200010}).corner(1, 0, 0).end().bytes());
  spec.materials = {{"glass", "stone", "stone_pl", 0x001F83E0, 0x7C000000, 0x000F00C5, 0x40050000, 16, 32, {2, 3}, {0.25, 0.5}},
                    {"bare", "", ""},
                    {"other", "stone", "gold_pl"}};
  spec.up_scale = 4;
  spec.drawing = {0x26, 0, 0, 0, 0, 0x0B, 0x04, 0, 0x05, 0, 0x2B, 0x02, 0, 0, 0x04, 1, 0x05, 0};
  const Model m = read_one(spec);
  REQUIRE(m.materials.size() == 3);
  const bd::assets::ModelMaterial& glass = m.materials[0];
  CHECK(glass.name == "glass" && glass.texture == "stone" && glass.palette == "stone_pl");
  CHECK(m.materials[1].texture.empty() && m.materials[2].texture == "stone" && m.materials[2].palette == "gold_pl");
  CHECK(glass.repeat_s && !glass.repeat_t && glass.mirror_s && !glass.mirror_t && glass.coordinates == 1);
  CHECK(glass.diffuse[1] == 1 && glass.diffuse[0] == 0 && glass.ambient[0] == 1 && glass.emission[2] == 1);
  CHECK(near(glass.alpha, 15 / 31.0) && glass.draw_front && glass.draw_back && glass.lights == 5);
  // Scaled up and back down; the second time hidden. The diffuse colour is
  // the corners' too, where the material says so (bit 15).
  REQUIRE(m.meshes.size() == 2);
  CHECK(is_at(m.meshes[0].vertices[0], 4, 0, 0) && is_at(m.meshes[1].vertices[0], 1, 0, 0));
  CHECK(m.meshes[0].visible && !m.meshes[1].visible);
  // An alpha of 0: nothing is drawn, or outlines where the material says so.
  spec.materials[0].attributes = 0x000000C0;
  Model unseen = read_one(spec);
  CHECK(!unseen.meshes[0].visible && !unseen.materials[0].outlines);
  spec.materials[0].flags = 0x20;
  unseen = read_one(spec);
  CHECK(unseen.meshes[0].visible && unseen.materials[0].outlines);
  CHECK(m.meshes[0].vertices[0].colour == (std::array<std::uint8_t, 3>{0, 31, 0}));
  // The texture matrix, from the bottom left as in Maya: s' = (1/16 - 1/4) *
  // 2, t' = 1 - (1 - 2/32 - 1/2) * 3, in textures.
  CHECK(near(m.meshes[0].vertices[0].texel[0], -0.375 * 16));
  CHECK(near(m.meshes[0].vertices[0].texel[1], (1 - 0.4375 * 3) * 32));
  CHECK(near(m.meshes[1].vertices[0].texel[0], 1));
}

TEST(gltf_shows_the_corners_where_the_model_has_them) {
  ModelSpec spec = arm();
  // Scales at both nodes, a node that mirrors, and one its parent does not
  // scale.
  spec.scaling_rule = 1;
  spec.nodes[0].scale = {2, 1, 0.5};
  spec.nodes[1].rotation = {0, 1};
  spec.nodes[1].form_and_signs = 8;  // Not a turn: it mirrors.
  spec.nodes[1].scale = {1, 3, 1};
  for (const std::uint8_t compensates : {0, 1}) {
    spec.drawing[8] = compensates;
    // What takes the model to the nodes as they are now.
    if (compensates == 0) spec.inverse_binds = {{0.5, 0, 0, 0, 0, 1, 0, -1, 0, 0, 2, 0}, {0, 1, 0, -1, 1 / 6.0, 0, 0, -4 / 6.0, 0, 0, 2, 0}};
    else spec.inverse_binds = {{0.5, 0, 0, 0, 0, 1, 0, -1, 0, 0, 2, 0}, {0, 1, 0, -1, 1 / 3.0, 0, 0, -4 / 3.0, 0, 0, 1, 0}};
    const Model m = read_one(spec);
    CHECK(m.nodes[1].without_parent_scale == (compensates == 1));
    // Node 1 is 4 along x now, twice its place; its y goes along x.
    CHECK(is_at(m.meshes[0].vertices[1], 4, 1.5, 0));
    CHECK(is_at(m.meshes[0].vertices[2], 2, 2, 0));
    auto file = bd::assets::write_gltf(m, nullptr);
    REQUIRE(file.ok());
    const auto shown = shown_corners(read_glb(file.value().bytes), 0);
    REQUIRE(shown.size() == 3);
    for (std::size_t v = 0; v < 3; ++v)
      for (std::size_t i = 0; i < 3; ++i) CHECK(near(shown[v][i], m.meshes[0].vertices[v].position[i]));
  }
}

TEST(gltf_has_the_model_s_materials_and_textures) {
  ModelSpec spec = arm();
  spec.name = "a \"quoted\\name";
  spec.materials[0].texture_word = 1u << 16 | 1u << 17 | 1u << 19;
  spec.materials.push_back({"back", "leaf", "leaf_pl", 0x7FFF, 0, 0x001F0040});
  spec.materials.push_back({"gone", "nothing", "", 0x7FFF, 0, 0x000A00C0});
  spec.meshes.push_back({"leaf", MeshCommands().begin(0).add(0x20, {15}).add(0x22, {0x00200010}).corner(0, 0, 0).corner(1, 0, 0).corner(0, 1, 0).bytes()});
  spec.drawing.insert(spec.drawing.end(), {0x04, 1, 0x05, 1, 0x04, 2, 0x05, 1, 0x02, 0, 0, 0x05, 1});
  const Model m = read_one(spec);
  std::vector<std::string> asked;
  auto file = bd::assets::write_gltf(m, [&](const std::string& texture, const std::string& palette) {
    asked.push_back(texture + "/" + palette);
    if (texture == "stone") return std::optional(picture(8, 255));
    if (texture == "leaf") return std::optional(picture(16, 0));
    return std::optional<bd::assets::Picture>();
  });
  REQUIRE(file.ok());
  CHECK(asked == (std::vector<std::string>{"stone/stone_pl", "leaf/leaf_pl", "nothing/"}));
  CHECK(file.value().notes.size() == 2);  // The texture not found, and the hidden mesh.
  const Glb glb = read_glb(file.value().bytes);
  CHECK(glb.json["nodes"][0]["name"].string == spec.name.substr(0, 16));
  REQUIRE(glb.json["meshes"].size() == 3 && glb.json["materials"].size() == 3);
  REQUIRE(glb.json["images"].size() == 2 && glb.json["textures"].size() == 2);
  const Json& lit = glb.json["materials"][0];
  const Json& leaf = glb.json["materials"][1];
  const Json& gone = glb.json["materials"][2];
  CHECK(!lit.has("extensions") && !lit.has("alphaMode") && !lit.has("doubleSided"));
  CHECK(leaf.has("extensions") && leaf["alphaMode"].string == "MASK");
  CHECK(gone["alphaMode"].string == "BLEND" && gone.has("doubleSided"));
  CHECK(!gone["pbrMetallicRoughness"].has("baseColorTexture"));
  const Json& sampler = glb.json["samplers"][0];
  CHECK(sampler["wrapS"].number == 10497 && sampler["wrapT"].number == 33648);
  CHECK(glb.json["samplers"][1]["wrapS"].number == 33071);
  // The leaf: only its back is drawn, so it is turned round; its texture is
  // 16 texels wide, whatever the material says; its colour in linear light.
  const Json& primitive = glb.json["meshes"][1]["primitives"][0];
  CHECK(glb.data(primitive["indices"].index()) == (std::vector<double>{0, 2, 1}));
  const auto coordinates = glb.data(primitive["attributes"]["TEXCOORD_0"].index());
  CHECK(near(coordinates[0], 1 / 16.0) && near(coordinates[1], 2 / 16.0));
  const auto colours = glb.data(primitive["attributes"]["COLOR_0"].index());
  CHECK(near(colours[0], 0.1986) && colours[1] == 0);
  CHECK(!primitive["attributes"].has("NORMAL"));
  // The picture is a PNG.
  const Json& image = glb.json["bufferViews"][glb.json["images"][0]["bufferView"].index()];
  CHECK(std::memcmp(glb.binary.data() + image["byteOffset"].index(), "\x89PNG", 4) == 0);
}

TEST(gltf_animations_move_the_corners_as_the_model_would) {
  // An animation of both nodes, the second of which its parent does not
  // scale and is scaled to nothing at rest.
  ModelSpec spec = arm();
  spec.scaling_rule = 1;
  spec.drawing[8] = 1;
  spec.drawing.resize(10);
  spec.drawing.insert(spec.drawing.end(), {0x02, 0, 1, 0x04, 0, 0x05, 0});
  spec.meshes[0].commands = MeshCommands().begin(0).add(0x14, {0}).corner(0.5, 0, 0).add(0x14, {1}).corner(0.5, 1, 0).corner(0, 0, 3).bytes();
  spec.nodes[1].scale = {0, 0, 0};
  const Model rest = read_one(spec);

  const std::vector<bd::assets::Rotation> turns = {{1, 0, 0, 0, 1, 0, 0, 0, 1}, {0, -1, 0, 1, 0, 0, 0, 0, 1}, {-1, 0, 0, 0, -1, 0, 0, 0, 1}};
  bd::assets::SkeletalAnimation reach{"reach", 3, {}}, other{"other", 1, {}}, nothing{"nothing", 1, {}};
  reach.nodes.push_back({0, {{0, 1, 0}, {0, 2, 0}, {1, 3, 0}}, {turns[1]}, {{2, 1, 1}, {4, 1, 1}, {1, 1, 8}}});
  reach.nodes.push_back({1, {}, turns, {{1, 1, 1}, {1, 2, 1}, {0, 0, 0}}});
  other.nodes.resize(5);
  nothing.nodes.resize(2);
  auto file = bd::assets::write_gltf(rest, nullptr, {&reach, &other, &nothing});
  REQUIRE(file.ok());
  CHECK(file.value().notes.size() == 3);  // The texture, and two animations.
  const Glb glb = read_glb(file.value().bytes);
  REQUIRE(glb.json["animations"].size() == 1);
  const Json& animation = glb.json["animations"][0];
  CHECK(animation["name"].string == "reach");
  for (std::size_t frame = 0; frame < 3; ++frame) {
    Glb posed = glb;
    for (const Json& channel : animation["channels"].list) {
      const Json& sampler = animation["samplers"][channel["sampler"].index()];
      const auto input = glb.data(sampler["input"].index()), output = glb.data(sampler["output"].index());
      const std::string path = channel["target"]["path"].string;
      const std::size_t width = path == "rotation" ? 4 : 3, key = std::min(frame, input.size() - 1);
      REQUIRE(output.size() == input.size() * width);
      CHECK(near(input[key], static_cast<double>(key) / bd::assets::kAnimationRate));
      Json& value = posed.json.object.at("nodes").list.at(channel["target"]["node"].index()).object[path];
      value.list.assign(width, Json{});
      for (std::size_t i = 0; i < width; ++i) value.list[i].number = output[key * width + i];
    }
    // The model that has this pose at rest.
    ModelSpec pose = spec;
    for (std::size_t n = 0; n < 2; ++n) {
      const auto& motion = reach.nodes[n];
      const auto at = [&](const auto& list) { return list[std::min(frame, list.size() - 1)]; };
      if (!motion.translation.empty()) {
        const auto t = at(motion.translation);
        pose.nodes[n].translation = {t[0], t[1], t[2]};
      }
      const auto r = at(motion.rotation);
      pose.nodes[n].rotation.assign(r.begin(), r.end());
      pose.nodes[n].form_and_signs = 0;
      const auto s = at(motion.scale);
      pose.nodes[n].scale = {s[0], s[1], s[2]};
    }
    const Model want = read_one(pose);
    const auto shown = shown_corners(posed, 0);
    REQUIRE(shown.size() == 3);
    for (std::size_t v = 0; v < 3; ++v)
      for (std::size_t i = 0; i < 3; ++i) CHECK(near(shown[v][i], want.meshes[0].vertices[v].position[i]));
  }
}

TEST(gltf_shows_a_model_that_is_hidden_as_a_whole) {
  ModelSpec spec = simple(MeshCommands().begin(0).add(0x21, {0}).corner(0, 0, 0).corner(1, 0, 0).corner(0, 1, 0).bytes());
  spec.materials[0].attributes = 0x00000080;
  const Model m = read_one(spec);
  CHECK(!m.meshes[0].visible);
  // A normal without a length is not one: it keeps a length of 1.
  CHECK(m.meshes[0].vertices[0].normal == (std::array<float, 3>{0, 0, 1}));
  auto file = bd::assets::write_gltf(m, nullptr);
  REQUIRE(file.ok());
  CHECK(read_glb(file.value().bytes).json["meshes"].size() == 1);
}

TEST(gltf_of_a_model_with_one_node_has_no_skeleton) {
  const Model m = read_one(simple(MeshCommands().begin(0).corner(0, 0, 0).corner(1, 0, 0).corner(0, 1, 0).bytes()));
  auto file = bd::assets::write_gltf(m, nullptr);
  REQUIRE(file.ok());
  const Glb glb = read_glb(file.value().bytes);
  CHECK(!glb.json.has("skins") && glb.json["meshes"].size() == 1);
  // And nothing to draw is a file too.
  file = bd::assets::write_gltf(read_one(simple(Bytes{})), nullptr);
  REQUIRE(file.ok());
  CHECK(!read_glb(file.value().bytes).json.has("meshes"));
}

TEST(model_reports_damage) {
  const auto fails = [](const ModelSpec& spec) {
    return !bd::assets::read_models(bd_test::nitro_file("BMD0", {bd_test::mdl0_block({spec})})).ok();
  };
  CHECK(!bd::assets::read_models({}).ok());
  CHECK(bd::assets::read_models(bd_test::nitro_file("BMD0", {})).value().empty());
  ModelSpec spec = arm();
  CHECK(!fails(spec));
  for (const Bytes& drawing : {Bytes{0x05, 9}, Bytes{0x04, 9}, Bytes{0x06, 9, 0, 0}, Bytes{0x1F}}) {
    spec.drawing = drawing;
    CHECK(fails(spec));
  }
  spec = arm();
  spec.inverse_binds.clear();  // A mixed matrix of what is not there.
  CHECK(fails(spec));
  CHECK(fails(simple(MeshCommands().add(0x99).bytes())));
  CHECK(fails(simple({0x23, 0, 0, 0, 1, 0, 0, 0})));  // A corner cut short.
  // A small file that draws a mesh again and again, for ever more corners.
  MeshCommands many;
  many.begin(0);
  for (int i = 0; i < 1000; ++i) many.corner(0, 0, 0);
  spec = simple(many.bytes());
  for (int i = 0; i < 1000; ++i) spec.drawing.insert(spec.drawing.end(), {0x05, 0});
  CHECK(fails(spec));
}

TEST(model_survives_random_damage) {
  const Bytes good = bd_test::nitro_file("BMD0", {bd_test::mdl0_block({arm(), simple(MeshCommands().begin(2).corner(1, 1, 1).corner(1, 1, 1).corner(1, 1, 1).bytes())})});
  int read = 0;
  bd_test::for_damaged_copies(good, 6000, 2, [&read](const Bytes& damaged) {
    auto models = bd::assets::read_models(damaged);
    if (!models) return;
    ++read;
    for (const Model& m : models.value()) {
      auto file = bd::assets::write_gltf(m, nullptr);
      if (file) (void)read_glb(file.value().bytes);
    }
  });
  CHECK(read > 100);  // Some damage does not show: what is read is still written.
}
