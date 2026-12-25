#include "assets/model.h"

#include <algorithm>
#include <cmath>
#include <utility>

#include "assets/nitro_file.h"
#include "nds/geometry_engine.h"

namespace bd::assets {
namespace {

using nds::GeometryEngine;

// A DS frame has at most 6,144 corners. Files with many times more, or with
// commands without end that draw little, are damaged: this much is allowed
// for all the models of a file together.
constexpr std::size_t kMostVertices = 500000;
constexpr std::size_t kMostCommands = 4000000;
constexpr std::size_t kMostTerms = 100000;  // Of mixed matrices.
struct Used {
  std::size_t vertices = 0, commands = 0, terms = 0;
};
constexpr std::size_t kMostMatrices = 4096;  // In one model.
constexpr std::size_t kStackSize = 32;

Error corrupt(const std::string& what) { return Error{ErrorCode::Corrupt, "model: " + what}; }

std::array<double, 3> colour_of(std::uint32_t fifteen_bits) {
  return {(fifteen_bits & 31) / 31.0, ((fifteen_bits >> 5) & 31) / 31.0, ((fifteen_bits >> 10) & 31) / 31.0};
}
std::array<std::uint8_t, 3> five_bits_of(std::uint32_t fifteen_bits) {
  return {static_cast<std::uint8_t>(fifteen_bits & 31), static_cast<std::uint8_t>((fifteen_bits >> 5) & 31),
          static_cast<std::uint8_t>((fifteen_bits >> 10) & 31)};
}
std::int32_t ten_bits(std::uint32_t word, unsigned shift) {
  const auto value = static_cast<std::int32_t>((word >> shift) & 0x3FF);
  return value >= 0x200 ? value - 0x400 : value;
}
std::int16_t low16(std::uint32_t word) { return static_cast<std::int16_t>(word & 0xFFFF); }
std::int16_t high16(std::uint32_t word) { return static_cast<std::int16_t>(word >> 16); }

// What the reader needs of a material besides what it hands on.
struct MaterialState {
  std::uint32_t diffuse_word = 0;  // Bit 15: the diffuse colour is the vertex colour too.
  // The texture matrix: scale and movement, in texels.
  double scale_s = 1, scale_t = 1, move_s = 0, move_t = 0;
  bool gone = false;  // Not drawn at rest: seen through completely.
};

struct MeshData {
  std::string name;
  std::size_t commands = 0, size = 0;  // In the file, in bytes.
};

// A matrix with what it was made from: one in the matrix stack, or the
// current one.
struct Slot {
  Transform value;
  std::vector<ModelInfluence> influences;
  Transform in_node;  // The part of it that is not the node's.
  int node = -1;      // The node whose matrix it is, unmixed.
  int written = -1;   // Its place in Model::matrices, once a corner used it.
};

class ModelReader {
 public:
  ModelReader(ByteSpan file, std::size_t start, std::string name, Used& used)
      : file_(file), r_(file), start_(start), used_(used) {
    model_.name = std::move(name);
  }

  Status read();
  Model take() { return std::move(model_); }

 private:
  Status read_nodes(std::uint64_t at);
  Status read_materials(std::uint64_t at);
  Status pair_names(std::uint64_t materials, std::uint64_t list, std::string ModelMaterial::*name);
  void read_texture_matrix(std::uint64_t at, unsigned flags, ModelMaterial& material, MaterialState& state);
  Status read_mesh_list(std::uint64_t at);
  Status run(std::uint64_t at);
  Status work_out_node(unsigned node, unsigned flags);
  Status mix(std::uint64_t at, unsigned terms);
  void scale(const Vector3& by);
  Status draw(unsigned mesh);
  Status vertex(ModelMesh& mesh);
  void note(const std::string& text) {
    if (std::find(model_.notes.begin(), model_.notes.end(), text) == model_.notes.end()) model_.notes.push_back(text);
  }

  ByteSpan file_;
  CheckedReader r_;
  std::size_t start_;
  Used& used_;
  Model model_;
  unsigned scaling_ = 0, texture_matrices_ = 0;
  double up_ = 1, down_ = 1;
  std::uint64_t inverse_binds_ = 0;
  std::vector<MaterialState> states_;
  std::vector<MeshData> meshes_;

  // While the commands run, as the 3D engine would have it.
  Slot current_;
  std::array<Slot, kStackSize> stack_;
  int current_place_ = -1;  // Where in the stack `current_` was taken from, unchanged since.
  std::vector<bool> worked_out_;
  int material_ = -1;
  bool visible_ = true;
  std::array<std::int16_t, 3> position_{};
  Vector3 normal_ = {0, 0, 1};
  std::array<std::uint8_t, 3> colour_ = {31, 31, 31};
  bool lit_ = false;  // The last colour came from a normal.
  std::array<double, 2> texel_{};
  // The kind of corner list, and its corners so far.
  unsigned kind_ = 0;
  std::vector<std::uint32_t> list_;
};

Status ModelReader::read() {
  // The offsets of the drawing commands, the materials, the meshes and the
  // inverse matrices, all from the model's start; how scales are inherited
  // and texture matrices made; the scale of the corners' positions. The nodes
  // follow, 0x40 from the start.
  const std::uint64_t commands = start_ + std::uint64_t{r_.u32(start_ + 0x04)};
  const std::uint64_t materials = start_ + std::uint64_t{r_.u32(start_ + 0x08)};
  const std::uint64_t meshes = start_ + std::uint64_t{r_.u32(start_ + 0x0C)};
  inverse_binds_ = start_ + std::uint64_t{r_.u32(start_ + 0x10)};
  scaling_ = r_.u8(start_ + 0x15);
  texture_matrices_ = r_.u8(start_ + 0x16);
  up_ = r_.fixed32(start_ + 0x1C);
  down_ = r_.fixed32(start_ + 0x20);
  if (r_.failed()) return corrupt("its header runs past the end");
  if (auto s = read_nodes(start_ + 0x40); !s) return s;
  if (auto s = read_materials(materials); !s) return s;
  if (auto s = read_mesh_list(meshes); !s) return s;
  if (scaling_ > 1) note("Its nodes inherit scales in a way that is not carried out (rule " + std::to_string(scaling_) + ").");
  return run(commands);
}

Status ModelReader::read_nodes(std::uint64_t at) {
  auto list = read_named_list(file_, at, 4);
  if (!list) return corrupt("nodes: " + list.error().message);
  for (NamedEntry& entry : list.value()) {
    std::uint64_t p = at + r_.u32(entry.at);
    ModelNode node;
    // The bits say what is left out; a rotation can be one about an axis.
    const unsigned flags = r_.u16(p);
    const double first = r_.fixed16(p + 2);
    p += 4;
    if ((flags & 1) == 0) {
      for (std::size_t i = 0; i < 3; ++i) node.translation[i] = r_.fixed32(p + i * 4);
      p += 12;
    }
    if ((flags & 8) != 0) {
      node.rotation = pivot_rotation((flags >> 4) & 15, (flags & 0x100) != 0, (flags & 0x200) != 0, (flags & 0x400) != 0,
                                     r_.fixed16(p), r_.fixed16(p + 2));
      p += 4;
    } else if ((flags & 2) == 0) {
      // Nine numbers, column by column, the first of them above.
      node.rotation[0] = first;
      for (std::size_t i = 1; i < 9; ++i) node.rotation[(i % 3) * 3 + i / 3] = r_.fixed16(p + (i - 1) * 2);
      p += 16;
    }
    if ((flags & 4) == 0) {
      for (std::size_t i = 0; i < 3; ++i) node.scale[i] = r_.fixed32(p + i * 4);
    }
    if (r_.failed()) return corrupt("node " + entry.name + " runs past the end");
    node.name = std::move(entry.name);
    model_.nodes.push_back(std::move(node));
  }
  worked_out_.assign(model_.nodes.size(), false);
  return {};
}

Status ModelReader::read_materials(std::uint64_t at) {
  const std::uint64_t textures = at + r_.u16(at), palettes = at + r_.u16(at + 2);
  if (r_.failed()) return corrupt("its materials lie past the end");
  auto list = read_named_list(file_, at + 4, 4);
  if (!list) return corrupt("materials: " + list.error().message);
  for (NamedEntry& entry : list.value()) {
    const std::uint64_t p = at + r_.u32(entry.at);
    ModelMaterial material;
    MaterialState state;
    // Words for the 3D engine: the colours, the polygon attributes (then
    // which of their bits count), the texture.
    const std::uint32_t diffuse_ambient = r_.u32(p + 4), specular_emission = r_.u32(p + 8);
    const std::uint32_t attributes = r_.u32(p + 12), texture = r_.u32(p + 20);
    const unsigned flags = r_.u16(p + 30);
    material.texture_width = r_.u16(p + 32);
    material.texture_height = r_.u16(p + 34);
    material.diffuse = colour_of(diffuse_ambient);
    material.ambient = colour_of(diffuse_ambient >> 16);
    material.specular = colour_of(specular_emission);
    material.emission = colour_of(specular_emission >> 16);
    material.lights = attributes & 15;
    material.mode = (attributes >> 4) & 3;
    material.draw_back = (attributes & GeometryEngine::kDrawBack) != 0;
    material.draw_front = (attributes & GeometryEngine::kDrawFront) != 0;
    const unsigned alpha = (attributes >> 16) & 31;
    // An alpha of 0 is an outline to the 3D engine, but the DS SDK draws one
    // only for this bit; else it leaves the material's meshes out.
    material.outlines = (flags & 0x20) != 0;
    state.gone = alpha == 0 && !material.outlines;
    material.alpha = alpha == 0 ? 1 : alpha / 31.0;
    material.repeat_s = (texture & 1u << 16) != 0;
    material.repeat_t = (texture & 1u << 17) != 0;
    material.mirror_s = (texture & 1u << 18) != 0;
    material.mirror_t = (texture & 1u << 19) != 0;
    material.coordinates = texture >> 30;
    state.diffuse_word = diffuse_ambient;
    material.name = std::move(entry.name);
    if ((flags & 1) != 0 && material.coordinates == 1) read_texture_matrix(p + 44, flags, material, state);
    if (material.coordinates >= 2)
      note("Material " + material.name + " takes its texture coordinates from " +
           (material.coordinates == 2 ? "normals" : "positions") + ": they are as sent, without that.");
    if (r_.failed()) return corrupt("material " + material.name + " runs past the end");
    model_.materials.push_back(std::move(material));
    states_.push_back(state);
  }
  if (auto s = pair_names(at, textures, &ModelMaterial::texture); !s) return s;
  return pair_names(at, palettes, &ModelMaterial::palette);
}

// The names of textures, or palettes, each with the materials that use it.
Status ModelReader::pair_names(std::uint64_t materials, std::uint64_t at, std::string ModelMaterial::*name) {
  auto list = read_named_list(file_, at, 4);
  if (!list) return corrupt("the materials' textures: " + list.error().message);
  for (const NamedEntry& entry : list.value()) {
    const std::uint64_t numbers = materials + r_.u16(entry.at);
    const unsigned count = r_.u8(entry.at + 2);
    for (unsigned i = 0; i < count; ++i) {
      const unsigned material = r_.u8(numbers + i);
      if (r_.failed() || material >= model_.materials.size()) return corrupt(entry.name + " names a material there is not");
      model_.materials[material].*name = entry.name;
    }
  }
  return {};
}

void ModelReader::read_texture_matrix(std::uint64_t at, unsigned flags, ModelMaterial& material, MaterialState& state) {
  // The bits say what is left out: scale, rotation, translation.
  double move[2] = {0, 0};
  bool turned = false;
  if ((flags & 2) == 0) {
    state.scale_s = r_.fixed32(at);
    state.scale_t = r_.fixed32(at + 4);
    at += 8;
  }
  if ((flags & 4) == 0) {
    turned = r_.u16(at) != 0;  // The sine, then the cosine.
    at += 4;
  }
  if ((flags & 8) == 0) {
    move[0] = r_.fixed32(at);
    move[1] = r_.fixed32(at + 4);
  }
  // Maya's way (0) places the picture from its bottom left: with u to the
  // right and v up, u' = (u - move) * scale and v' = (v - move) * scale,
  // where v is 1 - t.
  if (texture_matrices_ == 0) {
    state.move_s = -move[0] * state.scale_s * material.texture_width;
    state.move_t = (1 - state.scale_t + move[1] * state.scale_t) * material.texture_height;
  } else if (move[0] != 0 || move[1] != 0) {
    note("Material " + material.name + " moves its texture in a way that is not carried out.");
  }
  if (turned) note("Material " + material.name + " turns its texture, which is not carried out.");
}

Status ModelReader::read_mesh_list(std::uint64_t at) {
  auto list = read_named_list(file_, at, 4);
  if (!list) return corrupt("meshes: " + list.error().message);
  for (NamedEntry& entry : list.value()) {
    const std::uint64_t p = at + r_.u32(entry.at);
    const std::uint64_t commands = p + r_.u32(p + 8);
    const std::uint32_t size = r_.u32(p + 12);
    if (r_.failed() || !r_.has(commands, size) || size % 4 != 0)
      return corrupt("mesh " + entry.name + " runs past the end");
    meshes_.push_back({std::move(entry.name), static_cast<std::size_t>(commands), size});
  }
  return {};
}

// The commands that draw the model. The low five bits say what to do, the
// high three how.
Status ModelReader::run(std::uint64_t at) {
  const auto load = [&](unsigned place) {
    current_ = stack_[place % kStackSize];
    current_place_ = static_cast<int>(place % kStackSize);
  };
  const auto store = [&](unsigned place) {
    stack_[place % kStackSize] = current_;
    current_place_ = static_cast<int>(place % kStackSize);
  };
  for (;;) {
    if (!r_.has(at, 1)) return corrupt("its drawing commands run past the end");
    if (++used_.commands > kMostCommands) return corrupt("too many commands");
    const unsigned code = r_.u8(at), what = code & 31;
    const bool stores = (code & 0x20) != 0, loads = (code & 0x40) != 0;
    const std::uint64_t p = at + 1;
    switch (what) {
      case 0x00:
        at += 1;
        break;
      case 0x01: return {};
      case 0x02:  // Whether the node's meshes that follow are shown.
        visible_ = r_.u8(p + 1) != 0;
        at += 3;
        break;
      case 0x03:
        load(r_.u8(p));
        at += 2;
        break;
      case 0x04: {
        const unsigned material = r_.u8(p);
        if (material >= model_.materials.size()) return corrupt("a material past the last");
        material_ = static_cast<int>(material);
        if ((states_[material].diffuse_word & 0x8000) != 0) {
          colour_ = five_bits_of(states_[material].diffuse_word);
          lit_ = false;
        }
        at += 2;
        break;
      }
      case 0x05:
        if (r_.failed()) return corrupt("its drawing commands run past the end");
        if (auto s = draw(r_.u8(p)); !s) return s;
        at += 2;
        break;
      case 0x06: {  // The node, its parent, flags, where to store, where to load first.
        const unsigned node = r_.u8(p), flags = r_.u8(p + 2);
        if (loads) load(r_.u8(p + 3 + (stores ? 1 : 0)));
        if (r_.failed()) return corrupt("its drawing commands run past the end");
        if (auto s = work_out_node(node, flags); !s) return s;
        if (stores) store(r_.u8(p + 3));
        at += 4u + (stores ? 1 : 0) + (loads ? 1 : 0);
        break;
      }
      case 0x07:
      case 0x08:  // Turned to the viewer: the node, where to store, where to load first.
        if (loads) load(r_.u8(p + 1 + (stores ? 1 : 0)));
        if (stores) store(r_.u8(p + 1));
        note("It has parts that turn to the viewer, which stand still here.");
        at += 2u + (stores ? 1 : 0) + (loads ? 1 : 0);
        break;
      case 0x09: {
        const unsigned place = r_.u8(p), terms = r_.u8(p + 1);
        if (auto s = mix(p + 2, terms); !s) return s;
        store(place);
        at += 3 + terms * 3;
        break;
      }
      case 0x0B: {
        const double by = stores ? down_ : up_;
        scale({by, by, by});
        at += 1;
        break;
      }
      case 0x0C:
      case 0x0D:
        note("It has materials that mirror their surroundings, which is left out.");
        at += 3;
        break;
      default: return corrupt("an unknown drawing command (" + std::to_string(code) + ")");
    }
    if (r_.failed()) return corrupt("its drawing commands run past the end");
  }
}

// The current matrix times that of a node.
Status ModelReader::work_out_node(unsigned number, unsigned flags) {
  if (number >= model_.nodes.size()) return corrupt("a node past the last");
  ModelNode& node = model_.nodes[number];
  const int parent = current_.node;
  if (!worked_out_[number]) {
    worked_out_[number] = true;
    if (parent != static_cast<int>(number)) node.parent = parent;
    node.without_parent_scale = scaling_ == 1 && (flags & 1) != 0 && node.parent >= 0;
  }
  if (node.without_parent_scale) {
    // The parent's scale taken back between the movement and the rest.
    const Vector3& s = model_.nodes[static_cast<std::size_t>(node.parent)].scale;
    const Vector3 back = {s[0] == 0 ? 1 : 1 / s[0], s[1] == 0 ? 1 : 1 / s[1], s[2] == 0 ? 1 : 1 / s[2]};
    current_.value = current_.value * Transform::from(node.translation, {1, 0, 0, 0, 1, 0, 0, 0, 1}, back) *
                     Transform::from({0, 0, 0}, node.rotation, node.scale);
  } else {
    current_.value = current_.value * Transform::from(node.translation, node.rotation, node.scale);
  }
  current_.node = static_cast<int>(number);
  current_.influences.assign(1, ModelInfluence{static_cast<int>(number), 1.0});
  current_.in_node = {};
  current_.written = -1;
  current_place_ = -1;
  return {};
}

// A matrix mixed from several, for corners that more than one node moves:
// each is a matrix of the stack, times a matrix of the file's that takes the
// corner from the model at rest to the node, times a share of 256.
Status ModelReader::mix(std::uint64_t at, unsigned terms) {
  used_.terms += terms;
  if (used_.terms > kMostTerms) return corrupt("too many mixed matrices");
  Slot mixed;
  mixed.value.m.fill(0);
  std::vector<double> shares(model_.nodes.size(), 0);
  for (unsigned i = 0; i < terms; ++i, at += 3) {
    const Slot& from = stack_[r_.u8(at) % kStackSize];
    const double weight = r_.u8(at + 2) / 256.0;
    // Twelve numbers, column by column, then nine for normals.
    const std::uint64_t inverse = inverse_binds_ + std::uint64_t{r_.u8(at + 1)} * (21 * 4);
    Transform back;
    for (unsigned n = 0; n < 12; ++n) back.m[(n % 3) * 4 + n / 3] = r_.fixed32(inverse + n * 4);
    if (r_.failed()) return corrupt("a mixed matrix runs past the end");
    const Transform term = from.value * back;
    if (terms == 1) mixed.in_node = from.in_node * back;
    for (std::size_t n = 0; n < 12; ++n) mixed.value.m[n] += term.m[n] * weight;
    for (const ModelInfluence& influence : from.influences)
      shares[static_cast<std::size_t>(influence.node)] += influence.weight * weight;
  }
  for (std::size_t n = 0; n < shares.size(); ++n)
    if (shares[n] > 0) mixed.influences.push_back({static_cast<int>(n), shares[n]});
  current_ = std::move(mixed);
  return {};
}

void ModelReader::scale(const Vector3& by) {
  const Transform t = Transform::from({0, 0, 0}, {1, 0, 0, 0, 1, 0, 0, 0, 1}, by);
  current_.value = current_.value * t;
  current_.in_node = current_.in_node * t;
  current_.written = -1;
  current_place_ = -1;
}

// Sends a mesh: the 3D engine's commands, four numbers to a word and then
// what each needs.
Status ModelReader::draw(unsigned number) {
  if (number >= meshes_.size()) return corrupt("a mesh past the last");
  const MeshData& data = meshes_[number];
  ModelMesh mesh;
  mesh.name = data.name;
  mesh.material = material_;
  const MaterialState material = material_ >= 0 ? states_[static_cast<std::size_t>(material_)] : MaterialState{};
  mesh.visible = visible_ && !material.gone;
  list_.clear();
  kind_ = 0;

  const std::size_t end = data.commands + data.size;
  for (std::size_t at = data.commands; at < end;) {
    const std::uint32_t packed = r_.u32(at);
    at += 4;
    for (unsigned i = 0; i < 4; ++i) {
      const unsigned command = (packed >> (8 * i)) & 0xFF;
      if (command == 0) continue;
      if (!GeometryEngine::exists(command)) return corrupt("mesh " + data.name + " has an unknown command");
      const unsigned words = GeometryEngine::parameters(command);
      if (words * 4 > end - at) return corrupt("mesh " + data.name + " ends inside a command");
      if (++used_.commands > kMostCommands) return corrupt("too many commands");
      const std::uint32_t p = words > 0 ? r_.u32(at) : 0, q = words > 1 ? r_.u32(at + 4) : 0;
      bool corner = false;
      switch (command) {
        case GeometryEngine::kMatrixRestore:
          current_ = stack_[p % kStackSize];
          current_place_ = static_cast<int>(p % kStackSize);
          break;
        case GeometryEngine::kMatrixScale:
          scale({r_.fixed32(at), r_.fixed32(at + 4), r_.fixed32(at + 8)});
          break;
        case GeometryEngine::kColour:
          colour_ = five_bits_of(p);
          lit_ = false;
          break;
        case GeometryEngine::kNormal:
          for (unsigned n = 0; n < 3; ++n) normal_[n] = ten_bits(p, 10 * n) / 512.0;
          lit_ = true;
          break;
        case GeometryEngine::kTextureCoordinates:
          texel_ = {low16(p) / 16.0 * material.scale_s + material.move_s, high16(p) / 16.0 * material.scale_t + material.move_t};
          break;
        case GeometryEngine::kVertex16:
          position_ = {low16(p), high16(p), low16(q)};
          corner = true;
          break;
        case GeometryEngine::kVertex10:
          for (unsigned n = 0; n < 3; ++n) position_[n] = static_cast<std::int16_t>(ten_bits(p, 10 * n) * 64);
          corner = true;
          break;
        case GeometryEngine::kVertexXY:
          position_[0] = low16(p);
          position_[1] = high16(p);
          corner = true;
          break;
        case GeometryEngine::kVertexXZ:
          position_[0] = low16(p);
          position_[2] = high16(p);
          corner = true;
          break;
        case GeometryEngine::kVertexYZ:
          position_[1] = low16(p);
          position_[2] = high16(p);
          corner = true;
          break;
        case GeometryEngine::kVertexDifference:
          for (unsigned n = 0; n < 3; ++n) position_[n] = static_cast<std::int16_t>(position_[n] + ten_bits(p, 10 * n));
          corner = true;
          break;
        case GeometryEngine::kBeginVertices:
          kind_ = p & 3;
          list_.clear();
          break;
        case GeometryEngine::kEndVertices: break;
        default:
          note("Mesh " + data.name + " has a command that is left out (" + GeometryEngine::command_name(command) + ").");
          break;
      }
      at += words * 4;
      if (corner) {
        if (auto s = vertex(mesh); !s) return s;
      }
    }
  }
  if (r_.failed()) return corrupt("mesh " + data.name + " runs past the end");
  model_.meshes.push_back(std::move(mesh));
  return {};
}

// A corner of the list, with everything in force, and the triangles it
// completes.
Status ModelReader::vertex(ModelMesh& mesh) {
  if (++used_.vertices > kMostVertices) return corrupt("more corners than a DS could draw");
  if (current_.written < 0) {
    if (model_.matrices.size() >= kMostMatrices) return corrupt("too many matrices");
    for (const double v : current_.value.m)
      if (!(std::abs(v) < 1e9)) return corrupt("a matrix with numbers out of all bounds");
    current_.written = static_cast<int>(model_.matrices.size());
    if (current_place_ >= 0) stack_[static_cast<std::size_t>(current_place_)].written = current_.written;
    model_.matrices.push_back({current_.value, current_.influences});
  }
  ModelVertex v;
  v.matrix = static_cast<std::uint16_t>(current_.written);
  const Vector3 sent = {position_[0] / 4096.0, position_[1] / 4096.0, position_[2] / 4096.0};
  const Vector3 place = current_.value.point(sent), in_node = current_.in_node.point(sent);
  for (unsigned i = 0; i < 3; ++i) {
    v.position[i] = static_cast<float>(place[i]);
    v.in_node[i] = static_cast<float>(in_node[i]);
  }
  if (lit_) {
    // Normals go through the inverse of the matrix, turned over: up to its
    // size, the products of its columns.
    const std::array<double, 12>& m = current_.value.m;
    const auto column = [&m](unsigned c) { return Vector3{m[c], m[4 + c], m[8 + c]}; };
    const auto cross = [](const Vector3& a, const Vector3& b) {
      return Vector3{a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]};
    };
    const Vector3 x = column(0), y = column(1), z = column(2);
    const Vector3 yz = cross(y, z), zx = cross(z, x), xy = cross(x, y);
    const double sign = x[0] * yz[0] + x[1] * yz[1] + x[2] * yz[2] < 0 ? -1 : 1;
    Vector3 n;
    for (unsigned i = 0; i < 3; ++i) n[i] = (yz[i] * normal_[0] + zx[i] * normal_[1] + xy[i] * normal_[2]) * sign;
    // Scaled to nothing, it stays as sent. Some models send one without a
    // length, too, which keeps the one it had here.
    for (const Vector3& candidate : {n, normal_}) {
      const double length = std::sqrt(candidate[0] * candidate[0] + candidate[1] * candidate[1] + candidate[2] * candidate[2]);
      if (!(length > 1e-12) || !std::isfinite(length)) continue;
      for (unsigned i = 0; i < 3; ++i) v.normal[i] = static_cast<float>(candidate[i] / length);
      break;
    }
    mesh.lit = true;
    if (material_ >= 0) v.colour = five_bits_of(states_[static_cast<std::size_t>(material_)].diffuse_word);
  } else {
    v.colour = colour_;
  }
  v.texel = {static_cast<float>(texel_[0]), static_cast<float>(texel_[1])};
  list_.push_back(static_cast<std::uint32_t>(mesh.vertices.size()));
  mesh.vertices.push_back(v);

  const std::size_t n = list_.size();
  const auto triangle = [&](std::size_t a, std::size_t b, std::size_t c) {
    mesh.triangles.insert(mesh.triangles.end(), {list_[a], list_[b], list_[c]});
  };
  switch (kind_) {
    case GeometryEngine::kTriangles:
      if (n % 3 == 0) triangle(n - 3, n - 2, n - 1);
      break;
    case GeometryEngine::kQuads:
      if (n % 4 == 0) {
        triangle(n - 4, n - 3, n - 2);
        triangle(n - 4, n - 2, n - 1);
      }
      break;
    case GeometryEngine::kTriangleStrip:
      // Every other triangle of a strip runs the other way.
      if (n >= 3 && n % 2 == 1) triangle(n - 3, n - 2, n - 1);
      if (n >= 4 && n % 2 == 0) triangle(n - 2, n - 3, n - 1);
      break;
    default:
      // Around each piece of the strip: the first two, then the last two
      // turned round.
      if (n >= 4 && n % 2 == 0) {
        triangle(n - 4, n - 3, n - 1);
        triangle(n - 4, n - 1, n - 2);
      }
      break;
  }
  return {};
}

}  // namespace

Transform Transform::operator*(const Transform& other) const {
  Transform out;
  for (unsigned row = 0; row < 3; ++row) {
    for (unsigned column = 0; column < 4; ++column) {
      double sum = column == 3 ? m[row * 4 + 3] : 0;
      for (unsigned i = 0; i < 3; ++i) sum += m[row * 4 + i] * other.m[i * 4 + column];
      out.m[row * 4 + column] = sum;
    }
  }
  return out;
}

Vector3 Transform::point(const Vector3& p) const {
  Vector3 out{};
  for (unsigned row = 0; row < 3; ++row)
    out[row] = m[row * 4] * p[0] + m[row * 4 + 1] * p[1] + m[row * 4 + 2] * p[2] + m[row * 4 + 3];
  return out;
}

Transform Transform::from(const Vector3& translation, const Rotation& rotation, const Vector3& scale) {
  Transform out;
  for (unsigned row = 0; row < 3; ++row) {
    for (unsigned column = 0; column < 3; ++column) out.m[row * 4 + column] = rotation[row * 3 + column] * scale[column];
    out.m[row * 4 + 3] = translation[row];
  }
  return out;
}

Result<std::vector<Model>> read_models(ByteSpan file) {
  auto blocks = nitro_blocks(file, "MDL0");
  if (!blocks) return corrupt(blocks.error().message);
  std::vector<Model> models;
  Used used;
  for (const std::size_t block : blocks.value()) {
    // The block's tag and size, then the list of its models.
    auto list = read_named_list(file, block + 8, 4);
    if (!list) return corrupt(list.error().message);
    CheckedReader r(file);
    for (const NamedEntry& entry : list.value()) {
      ModelReader reader(file, block + std::size_t{r.u32(entry.at)}, entry.name, used);
      if (auto status = reader.read(); !status)
        return Error{status.error().code, status.error().message + " (in " + entry.name + ")"};
      models.push_back(reader.take());
    }
  }
  return models;
}

}  // namespace bd::assets
