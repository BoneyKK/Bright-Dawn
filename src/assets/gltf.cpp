#include "assets/gltf.h"

#include <algorithm>
#include <bit>
#include <charconv>
#include <cmath>
#include <cstring>
#include <limits>
#include <map>
#include <tuple>
#include <utility>

#include "gfx/png_file.h"

namespace bd::assets {
namespace {

constexpr std::size_t kMostBytes = std::size_t{1} << 30;

// glTF's numbers for kinds of data.
constexpr int kUnsignedShort = 5123, kUnsignedInt = 5125, kFloat = 5126;
constexpr int kVertexData = 34962, kIndexData = 34963;

using Quaternion = std::array<double, 4>;  // x, y, z, w.

std::string number(double v) {
  if (!std::isfinite(v)) v = 0;  // JSON has no others; the readers let none through.
  char text[32];
  const auto end = std::to_chars(text, text + sizeof text, static_cast<float>(v)).ptr;
  return std::string(text, end);
}

template <class List>
std::string numbers(const List& list) {
  std::string out = "[";
  for (const auto v : list) out += (out.size() > 1 ? "," : "") + number(static_cast<double>(v));
  return out + "]";
}

// Names are printable ASCII (nitro_file.h).
std::string quoted(const std::string& text) {
  std::string out = "\"";
  for (const char c : text) {
    if (c == '"' || c == '\\') out += '\\';
    out += c;
  }
  return out + "\"";
}

// A list of JSON values being written.
struct JsonList {
  std::string text;
  int count = 0;
  int add(const std::string& value) {
    if (count != 0) text += ",";
    text += value;
    return count++;
  }
};

// The turn a rotation makes. One that mirrors is not a turn: the caller has
// taken that out.
Quaternion quaternion_of(const Rotation& m) {
  Quaternion q;
  const double trace = m[0] + m[4] + m[8];
  if (trace > 0) {
    const double s = std::sqrt(trace + 1) * 2;
    q = {(m[7] - m[5]) / s, (m[2] - m[6]) / s, (m[3] - m[1]) / s, s / 4};
  } else if (m[0] > m[4] && m[0] > m[8]) {
    const double s = std::sqrt(std::max(1 + m[0] - m[4] - m[8], 1e-12)) * 2;
    q = {s / 4, (m[1] + m[3]) / s, (m[2] + m[6]) / s, (m[7] - m[5]) / s};
  } else if (m[4] > m[8]) {
    const double s = std::sqrt(std::max(1 + m[4] - m[0] - m[8], 1e-12)) * 2;
    q = {(m[1] + m[3]) / s, s / 4, (m[5] + m[7]) / s, (m[2] - m[6]) / s};
  } else {
    const double s = std::sqrt(std::max(1 + m[8] - m[0] - m[4], 1e-12)) * 2;
    q = {(m[2] + m[6]) / s, (m[5] + m[7]) / s, s / 4, (m[3] - m[1]) / s};
  }
  const double length = std::sqrt(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
  if (!(length > 1e-9) || !std::isfinite(length)) return {0, 0, 0, 1};
  for (double& v : q) v /= length;
  return q;
}

Rotation rotation_of(const Quaternion& q) {
  const auto [x, y, z, w] = q;
  return {1 - 2 * (y * y + z * z), 2 * (x * y - z * w),     2 * (x * z + y * w),
          2 * (x * y + z * w),     1 - 2 * (x * x + z * z), 2 * (y * z - x * w),
          2 * (x * z - y * w),     2 * (y * z + x * w),     1 - 2 * (x * x + y * y)};
}

double determinant(const Rotation& m) {
  return m[0] * (m[4] * m[8] - m[5] * m[7]) - m[1] * (m[3] * m[8] - m[5] * m[6]) + m[2] * (m[3] * m[7] - m[4] * m[6]);
}

// The turn and scale of a node: a rotation that mirrors is the opposite turn
// and the opposite scale.
struct TurnAndScale {
  Quaternion turn;
  Vector3 scale;
};
TurnAndScale turn_and_scale(Rotation rotation, Vector3 scale) {
  if (determinant(rotation) < 0) {
    for (double& v : rotation) v = -v;
    for (double& v : scale) v = -v;
  }
  return {quaternion_of(rotation), scale};
}

std::optional<Transform> inverse(const Transform& t) {
  const std::array<double, 12>& m = t.m;
  const Rotation r = {m[0], m[1], m[2], m[4], m[5], m[6], m[8], m[9], m[10]};
  const double d = determinant(r);
  if (!(std::abs(d) > 1e-18) || !std::isfinite(d)) return std::nullopt;
  Transform out;
  for (unsigned row = 0; row < 3; ++row) {
    for (unsigned column = 0; column < 3; ++column) {
      // The rest of the matrix without that column and row, turned over.
      const unsigned r1 = (column + 1) % 3, r2 = (column + 2) % 3, c1 = (row + 1) % 3, c2 = (row + 2) % 3;
      out.m[row * 4 + column] = (r[r1 * 3 + c1] * r[r2 * 3 + c2] - r[r1 * 3 + c2] * r[r2 * 3 + c1]) / d;
    }
  }
  for (unsigned row = 0; row < 3; ++row)
    out.m[row * 4 + 3] = -(out.m[row * 4] * m[3] + out.m[row * 4 + 1] * m[7] + out.m[row * 4 + 2] * m[11]);
  return out;
}

// glTF's colours are linear light; the DS's are what the screen shows.
double linear_light(double shown) {
  return shown <= 0.04045 ? shown / 12.92 : std::pow((shown + 0.055) / 1.055, 2.4);
}

class GltfWriter {
 public:
  GltfWriter(const Model& model, const TextureLookup& textures, const std::vector<const SkeletalAnimation*>& animations)
      : model_(model), lookup_(textures), animations_(animations) {}
  Result<GltfFile> write();

 private:
  // Data added to the file's binary part, and what it is.
  template <class T>
  int data(const std::vector<T>& values, std::size_t width, int kind, const char* shape, int target,
           const std::string& extra = "");
  void write_nodes();
  void write_mesh(const ModelMesh& mesh);
  void write_animation(const SkeletalAnimation& animation);
  int material(const ModelMesh& mesh);
  // A texture's place in the file, or -1; its size and transparency.
  struct Texture {
    int index = -1;
    int width = 0, height = 0;
    bool see_through = false, blended = false;
  };
  const Texture& texture(const ModelMaterial& material);
  void note(const std::string& text) {
    if (std::find(file_.notes.begin(), file_.notes.end(), text) == file_.notes.end()) file_.notes.push_back(text);
  }

  const Model& model_;
  const TextureLookup& lookup_;
  const std::vector<const SkeletalAnimation*>& animations_;
  GltfFile file_;
  std::vector<std::uint8_t> binary_;
  JsonList views_, accessors_, nodes_, meshes_, materials_, textures_, images_, samplers_, skins_, moves_;
  std::vector<int> scene_;
  // The glTF nodes of each of the model's: the one that is moved, and the one
  // that is turned and scaled (mostly the same).
  std::vector<int> first_, second_;
  std::vector<bool> nothing_;  // Those scaled to nothing at rest.
  bool skinned_ = false;
  bool all_hidden_ = false;  // Every mesh: they are written all the same.
  bool unlit_ = false;
  std::map<std::pair<int, bool>, int> written_materials_;
  std::map<std::tuple<std::string, std::string>, Texture> pictures_;  // `index` of the image.
  std::map<std::tuple<std::string, std::string, unsigned>, Texture> written_textures_;
};

template <class T>
int GltfWriter::data(const std::vector<T>& values, std::size_t width, int kind, const char* shape, int target,
                     const std::string& extra) {
  static_assert(std::endian::native == std::endian::little);
  while (binary_.size() % 4 != 0) binary_.push_back(0);
  const std::size_t start = binary_.size(), size = values.size() * sizeof(T);
  binary_.resize(start + size);
  if (size != 0) std::memcpy(binary_.data() + start, values.data(), size);
  const int view = views_.add("{\"buffer\":0,\"byteOffset\":" + std::to_string(start) + ",\"byteLength\":" + std::to_string(size) +
                              (target != 0 ? ",\"target\":" + std::to_string(target) : "") + "}");
  return accessors_.add("{\"bufferView\":" + std::to_string(view) + ",\"componentType\":" + std::to_string(kind) +
                        ",\"count\":" + std::to_string(values.size() / width) + ",\"type\":\"" + shape + "\"" + extra + "}");
}

// The skeleton: a root with the model's name, which is also what moves the
// corners no node moves, and the model's nodes below it.
void GltfWriter::write_nodes() {
  const std::size_t count = model_.nodes.size();
  // A node its parent does not scale is two: the first undoes the parent's
  // scale at the node's place, the second turns and scales.
  std::vector<int>&first = first_, &second = second_;
  first.resize(count);
  second.resize(count);
  nothing_.assign(count, false);
  int next = 1;
  for (std::size_t i = 0; i < count; ++i) {
    first[i] = next++;
    second[i] = model_.nodes[i].without_parent_scale ? next++ : first[i];
  }
  std::vector<std::vector<int>> children(count);
  std::vector<int> roots;
  for (std::size_t i = 0; i < count; ++i) {
    const int parent = model_.nodes[i].parent;
    if (parent >= 0) children[static_cast<std::size_t>(parent)].push_back(first[i]);
    else roots.push_back(first[i]);
  }
  const auto list = [](const std::vector<int>& of) { return of.empty() ? std::string() : ",\"children\":" + numbers(of); };
  nodes_.add("{\"name\":" + quoted(model_.name) + list(roots) + "}");
  scene_.push_back(0);

  std::vector<Transform> places(count);  // Each node's own matrix.
  for (std::size_t i = 0; i < count; ++i) {
    const ModelNode& node = model_.nodes[i];
    const TurnAndScale own = turn_and_scale(node.rotation, node.scale);
    const std::string turn_scale = ",\"rotation\":" + numbers(own.turn) + ",\"scale\":" + numbers(own.scale);
    places[i] = Transform::from({0, 0, 0}, rotation_of(own.turn), own.scale);
    if (node.without_parent_scale) {
      const Vector3& s = model_.nodes[static_cast<std::size_t>(node.parent)].scale;
      const Vector3 back = {s[0] == 0 ? 1 : 1 / s[0], s[1] == 0 ? 1 : 1 / s[1], s[2] == 0 ? 1 : 1 / s[2]};
      nodes_.add("{\"name\":" + quoted(node.name + " (place)") + ",\"translation\":" + numbers(node.translation) +
                 ",\"scale\":" + numbers(back) + list({second[i]}) + "}");
      nodes_.add("{\"name\":" + quoted(node.name) + turn_scale + list(children[i]) + "}");
      places[i] = Transform::from(node.translation, {1, 0, 0, 0, 1, 0, 0, 0, 1}, back) * places[i];
    } else {
      nodes_.add("{\"name\":" + quoted(node.name) + ",\"translation\":" + numbers(node.translation) + turn_scale +
                 list(children[i]) + "}");
      places[i].m[3] = node.translation[0];
      places[i].m[7] = node.translation[1];
      places[i].m[11] = node.translation[2];
    }
  }

  // One node or none at rest has everything in one place: no skeleton is
  // needed.
  skinned_ = count > 1 || (count == 1 && !animations_.empty());
  if (!skinned_) return;
  std::vector<float> inverses;
  const auto add_inverse = [&](const Transform& t) {
    for (unsigned column = 0; column < 4; ++column) {
      for (unsigned row = 0; row < 3; ++row) inverses.push_back(static_cast<float>(t.m[row * 4 + column]));
      inverses.push_back(column == 3 ? 1.0f : 0.0f);
    }
  };
  std::vector<int> joints = {0};
  add_inverse({});
  for (std::size_t i = 0; i < count; ++i) {
    // Up through its parents, of which none comes twice (model.h).
    Transform whole = places[i];
    for (int up = model_.nodes[i].parent; up >= 0; up = model_.nodes[static_cast<std::size_t>(up)].parent)
      whole = places[static_cast<std::size_t>(up)] * whole;
    std::optional<Transform> back = inverse(whole);
    if (back && !std::all_of(back->m.begin(), back->m.end(), [](double v) { return std::abs(v) < 1e30; })) back.reset();
    // Scaled to nothing, there is no way back from the model: what it moves
    // is given in the node itself.
    nothing_[i] = !back;
    add_inverse(back.value_or(Transform{}));
    joints.push_back(second[i]);
  }
  const int matrices = data(inverses, 16, kFloat, "MAT4", 0);
  skins_.add("{\"skeleton\":0,\"joints\":" + numbers(joints) + ",\"inverseBindMatrices\":" + std::to_string(matrices) + "}");
}

const GltfWriter::Texture& GltfWriter::texture(const ModelMaterial& material) {
  const unsigned wrap = (material.repeat_s ? 1u : 0u) | (material.repeat_t ? 2u : 0u) | (material.mirror_s ? 4u : 0u) |
                        (material.mirror_t ? 8u : 0u);
  const auto key = std::make_tuple(material.texture, material.palette, wrap);
  if (const auto it = written_textures_.find(key); it != written_textures_.end()) return it->second;

  const auto picture_key = std::make_tuple(material.texture, material.palette);
  auto image = pictures_.find(picture_key);
  if (image == pictures_.end()) {
    Texture t;
    const std::optional<Picture> picture = lookup_ ? lookup_(material.texture, material.palette) : std::nullopt;
    if (picture && picture->width > 0 && picture->height > 0) {
      std::vector<std::uint32_t> pixels(picture->rgba.size() / 4);
      for (std::size_t i = 0; i < pixels.size(); ++i) {
        pixels[i] = le32(picture->rgba, i * 4);
        const std::uint32_t alpha = pixels[i] >> 24;
        t.see_through = t.see_through || alpha == 0;
        t.blended = t.blended || (alpha != 0 && alpha != 255);
      }
      t.width = picture->width;
      t.height = picture->height;
      const std::vector<std::uint8_t> png = gfx::png_bytes(t.width, t.height, pixels.data());
      const std::size_t start = binary_.size();
      binary_.insert(binary_.end(), png.begin(), png.end());
      const int view = views_.add("{\"buffer\":0,\"byteOffset\":" + std::to_string(start) +
                                  ",\"byteLength\":" + std::to_string(png.size()) + "}");
      t.index = images_.add("{\"name\":" + quoted(material.texture) + ",\"mimeType\":\"image/png\",\"bufferView\":" +
                            std::to_string(view) + "}");
    } else {
      note("Texture " + material.texture + " was not found.");
    }
    image = pictures_.emplace(picture_key, t).first;
  }
  Texture t = image->second;
  if (t.index >= 0) {
    const auto wrapped = [](bool repeats, bool mirrors) { return !repeats ? "33071" : mirrors ? "33648" : "10497"; };
    const int sampler = samplers_.add(std::string("{\"magFilter\":9728,\"minFilter\":9728,\"wrapS\":") +
                                      wrapped(material.repeat_s, material.mirror_s) + ",\"wrapT\":" +
                                      wrapped(material.repeat_t, material.mirror_t) + "}");
    t.index = textures_.add("{\"sampler\":" + std::to_string(sampler) + ",\"source\":" + std::to_string(t.index) + "}");
  }
  return written_textures_.emplace(key, t).first->second;
}

int GltfWriter::material(const ModelMesh& mesh) {
  if (mesh.material < 0) return -1;
  const auto key = std::make_pair(mesh.material, mesh.lit);
  if (const auto it = written_materials_.find(key); it != written_materials_.end()) return it->second;
  const ModelMaterial& m = model_.materials[static_cast<std::size_t>(mesh.material)];
  // The diffuse colour is in the corners' colours, where the DS has it.
  std::string json = "{\"name\":" + quoted(m.name) + ",\"pbrMetallicRoughness\":{\"metallicFactor\":0,\"roughnessFactor\":1" +
                     ",\"baseColorFactor\":[1,1,1," + number(m.alpha) + "]";
  bool see_through = false, blended = m.alpha < 1;
  if (!m.texture.empty()) {
    const Texture& t = texture(m);
    if (t.index >= 0) json += ",\"baseColorTexture\":{\"index\":" + std::to_string(t.index) + "}";
    // Decals are drawn over the colour, not cut out of it.
    see_through = t.see_through && m.mode != 1;
    blended = blended || (t.blended && m.mode != 1);
  }
  json += "}";
  if (blended) json += ",\"alphaMode\":\"BLEND\"";
  else if (see_through) json += ",\"alphaMode\":\"MASK\"";
  if (m.draw_front && m.draw_back) json += ",\"doubleSided\":true";
  if (!mesh.lit) {
    json += ",\"extensions\":{\"KHR_materials_unlit\":{}}";
    unlit_ = true;
  }
  if (m.outlines) note("Material " + m.name + " is drawn as outlines on the DS, here as whole triangles.");
  if (m.mode == 3) note("Material " + m.name + " is a shadow on the DS, here a surface.");
  if (m.mode == 1) note("Material " + m.name + " is a decal on the DS, here mixed like the others.");
  return written_materials_[key] = materials_.add(json + "}");
}

void GltfWriter::write_mesh(const ModelMesh& mesh) {
  if (mesh.triangles.empty()) return;
  if (!mesh.visible && !all_hidden_) {
    note("Mesh " + mesh.name + " is hidden at rest and was left out.");
    return;
  }
  const ModelMaterial* m = mesh.material >= 0 ? &model_.materials[static_cast<std::size_t>(mesh.material)] : nullptr;
  const int number_of_material = material(mesh);
  double width = m != nullptr ? m->texture_width : 0, height = m != nullptr ? m->texture_height : 0;
  if (m != nullptr && !m->texture.empty()) {
    if (const Texture& t = texture(*m); t.index >= 0) width = t.width, height = t.height;
  }

  std::vector<float> positions, normals, colours, coordinates, weights;
  std::vector<std::uint16_t> joints;
  std::array<float, 3> low, high;
  low.fill(std::numeric_limits<float>::max());
  high.fill(std::numeric_limits<float>::lowest());
  bool coloured = false;
  for (const ModelVertex& v : mesh.vertices) {
    const std::vector<ModelInfluence>& moved_by = model_.matrices[v.matrix].influences;
    const bool in_nothing =
        skinned_ && std::any_of(moved_by.begin(), moved_by.end(),
                                [&](const ModelInfluence& by) { return nothing_[static_cast<std::size_t>(by.node)]; });
    if (in_nothing && moved_by.size() > 1)
      note("Some corners are moved by several nodes of which one is scaled to nothing at rest: they will not move right.");
    const std::array<float, 3>& position = in_nothing && moved_by.size() == 1 ? v.in_node : v.position;
    for (unsigned i = 0; i < 3; ++i) {
      low[i] = std::min(low[i], position[i]);
      high[i] = std::max(high[i], position[i]);
      colours.push_back(static_cast<float>(linear_light(v.colour[i] / 31.0)));
      coloured = coloured || v.colour[i] != 31;
    }
    positions.insert(positions.end(), position.begin(), position.end());
    normals.insert(normals.end(), v.normal.begin(), v.normal.end());
    coordinates.push_back(width > 0 ? static_cast<float>(v.texel[0] / width) : 0.0f);
    coordinates.push_back(height > 0 ? static_cast<float>(v.texel[1] / height) : 0.0f);
    if (!skinned_) continue;
    // The four nodes with the largest shares.
    std::vector<ModelInfluence> shares = moved_by;
    std::stable_sort(shares.begin(), shares.end(), [](const auto& a, const auto& b) { return a.weight > b.weight; });
    if (shares.size() > 4) {
      shares.resize(4);
      note("Some corners are moved by more than four nodes: the four with the largest shares are kept.");
    }
    double sum = 0;
    for (const ModelInfluence& s : shares) sum += s.weight;
    for (std::size_t i = 0; i < 4; ++i) {
      const bool used = i < shares.size() && sum > 0;
      // Joint 0 is the root.
      joints.push_back(used ? static_cast<std::uint16_t>(shares[i].node + 1) : std::uint16_t{0});
      weights.push_back(used ? static_cast<float>(shares[i].weight / sum) : (i == 0 ? 1.0f : 0.0f));
    }
  }
  std::vector<std::uint32_t> corners = mesh.triangles;
  // Only its backs are drawn: turned round, so that they are its fronts.
  if (m != nullptr && m->draw_back && !m->draw_front)
    for (std::size_t i = 0; i + 2 < corners.size(); i += 3) std::swap(corners[i + 1], corners[i + 2]);

  std::string attributes = "\"POSITION\":" + std::to_string(data(positions, 3, kFloat, "VEC3", kVertexData,
                                                                 ",\"min\":" + numbers(low) + ",\"max\":" + numbers(high)));
  if (mesh.lit) attributes += ",\"NORMAL\":" + std::to_string(data(normals, 3, kFloat, "VEC3", kVertexData));
  if (coloured) attributes += ",\"COLOR_0\":" + std::to_string(data(colours, 3, kFloat, "VEC3", kVertexData));
  if (m != nullptr && !m->texture.empty())
    attributes += ",\"TEXCOORD_0\":" + std::to_string(data(coordinates, 2, kFloat, "VEC2", kVertexData));
  if (skinned_) {
    attributes += ",\"JOINTS_0\":" + std::to_string(data(joints, 4, kUnsignedShort, "VEC4", kVertexData));
    attributes += ",\"WEIGHTS_0\":" + std::to_string(data(weights, 4, kFloat, "VEC4", kVertexData));
  }
  const int index = meshes_.add("{\"name\":" + quoted(mesh.name) + ",\"primitives\":[{\"attributes\":{" + attributes +
                                "},\"indices\":" + std::to_string(data(corners, 1, kUnsignedInt, "SCALAR", kIndexData)) +
                                (number_of_material >= 0 ? ",\"material\":" + std::to_string(number_of_material) : "") + "}]}");
  scene_.push_back(nodes_.add("{\"name\":" + quoted(mesh.name) + ",\"mesh\":" + std::to_string(index) +
                              (skinned_ ? ",\"skin\":0" : "") + "}"));
}

// An animation: for each node that does something else than rest, its
// movement, turn and scale in every frame, or once when they stay the same.
void GltfWriter::write_animation(const SkeletalAnimation& animation) {
  std::vector<float> times(animation.frames);
  for (std::size_t i = 0; i < times.size(); ++i) times[i] = static_cast<float>(static_cast<double>(i) / kAnimationRate);
  const auto timeline = [&](std::size_t frames) {
    const std::vector<float> used(times.begin(), times.begin() + static_cast<std::ptrdiff_t>(frames));
    return data(used, 1, kFloat, "SCALAR", 0, ",\"min\":[0],\"max\":[" + number(used.back()) + "]");
  };
  int all = -1, one = -1;  // The times of every frame, and of the first.
  JsonList channels, samplers;
  // `values`: `width` numbers for each frame; `rest`: those of the node.
  const auto channel = [&](int node, const char* path, std::vector<float> values, std::size_t width, const std::vector<float>& rest) {
    bool still = true;
    for (std::size_t i = width; still && i < values.size(); ++i) still = values[i] == values[i - width];
    if (still) {
      values.resize(width);
      if (values == rest) return;
    }
    int& input = still ? one : all;
    if (input < 0) input = timeline(still ? 1 : animation.frames);
    const int output = data(values, width, kFloat, width == 4 ? "VEC4" : "VEC3", 0);
    const int sampler = samplers.add("{\"input\":" + std::to_string(input) + ",\"output\":" + std::to_string(output) + "}");
    channels.add("{\"sampler\":" + std::to_string(sampler) + ",\"target\":{\"node\":" + std::to_string(node) + ",\"path\":\"" +
                 path + "\"}}");
  };
  // A node's value in a frame; nothing means as at rest.
  const auto in_frame = [](const auto& values, std::size_t frame, const auto& rest) {
    return values.empty() ? rest : values[std::min(frame, values.size() - 1)];
  };
  const auto append = [](std::vector<float>& out, const auto& values) {
    for (const double v : values) out.push_back(static_cast<float>(v));
  };
  const auto undone = [](const Vector3& s) {
    return Vector3{s[0] == 0 ? 1 : 1 / s[0], s[1] == 0 ? 1 : 1 / s[1], s[2] == 0 ? 1 : 1 / s[2]};
  };

  for (std::size_t n = 0; n < model_.nodes.size(); ++n) {
    const ModelNode& node = model_.nodes[n];
    const NodeMotion& motion = animation.nodes[n];
    const std::size_t parent = static_cast<std::size_t>(std::max(node.parent, 0));
    std::vector<float> moves, turns, scales, backs;
    Quaternion before = {0, 0, 0, 0};
    for (std::size_t frame = 0; frame < animation.frames; ++frame) {
      append(moves, in_frame(motion.translation, frame, node.translation));
      TurnAndScale own = turn_and_scale(in_frame(motion.rotation, frame, node.rotation), in_frame(motion.scale, frame, node.scale));
      // Of the two quaternions of a turn, the one nearer to the last.
      if (own.turn[0] * before[0] + own.turn[1] * before[1] + own.turn[2] * before[2] + own.turn[3] * before[3] < 0)
        for (double& v : own.turn) v = -v;
      before = own.turn;
      append(turns, own.turn);
      append(scales, own.scale);
      if (node.without_parent_scale)
        append(backs, undone(in_frame(animation.nodes[parent].scale, frame, model_.nodes[parent].scale)));
    }
    std::vector<float> move, turn, scale, back;
    append(move, node.translation);
    const TurnAndScale rest = turn_and_scale(node.rotation, node.scale);
    append(turn, rest.turn);
    append(scale, rest.scale);
    channel(first_[n], "translation", std::move(moves), 3, move);
    channel(second_[n], "rotation", std::move(turns), 4, turn);
    channel(second_[n], "scale", std::move(scales), 3, scale);
    if (node.without_parent_scale) {
      append(back, undone(model_.nodes[parent].scale));
      channel(first_[n], "scale", std::move(backs), 3, back);
    }
  }
  if (channels.count == 0) {
    note("Animation " + animation.name + " moves nothing and was left out.");
    return;
  }
  moves_.add("{\"name\":" + quoted(animation.name) + ",\"channels\":[" + channels.text + "],\"samplers\":[" + samplers.text + "]}");
}

Result<GltfFile> GltfWriter::write() {
  // A file without anything to see would be of no use.
  all_hidden_ = !model_.meshes.empty() &&
                std::none_of(model_.meshes.begin(), model_.meshes.end(), [](const ModelMesh& mesh) { return mesh.visible; });
  if (all_hidden_) note("All of it is hidden at rest, until the game shows it; here it is seen.");
  write_nodes();
  for (const ModelMesh& mesh : model_.meshes) {
    write_mesh(mesh);
    if (binary_.size() > kMostBytes) return Error{ErrorCode::Unsupported, "model " + model_.name + " is too large for a glTF file"};
  }
  for (const SkeletalAnimation* animation : animations_) {
    if (animation->nodes.size() != model_.nodes.size()) note("Animation " + animation->name + " is for another model and was left out.");
    else write_animation(*animation);
    if (binary_.size() > kMostBytes) return Error{ErrorCode::Unsupported, "model " + model_.name + " is too large for a glTF file"};
  }
  while (binary_.size() % 4 != 0) binary_.push_back(0);

  std::string json = "{\"asset\":{\"version\":\"2.0\",\"generator\":\"Bright Dawn\"},\"scene\":0,\"scenes\":[{\"nodes\":" +
                     numbers(scene_) + "}]";
  const auto section = [&json](const char* name, const JsonList& list) {
    if (list.count != 0) json += std::string(",\"") + name + "\":[" + list.text + "]";
  };
  section("nodes", nodes_);
  section("meshes", meshes_);
  section("skins", skins_);
  section("animations", moves_);
  section("materials", materials_);
  section("textures", textures_);
  section("images", images_);
  section("samplers", samplers_);
  section("accessors", accessors_);
  section("bufferViews", views_);
  if (!binary_.empty()) json += ",\"buffers\":[{\"byteLength\":" + std::to_string(binary_.size()) + "}]";
  if (unlit_) json += ",\"extensionsUsed\":[\"KHR_materials_unlit\"]";
  json += "}";
  while (json.size() % 4 != 0) json += ' ';

  // The container: a header, then the JSON and the binary part, each with its
  // size and kind.
  std::vector<std::uint8_t>& out = file_.bytes;
  const auto word = [&out](std::size_t v) {
    for (unsigned i = 0; i < 4; ++i) out.push_back(static_cast<std::uint8_t>(v >> (8 * i)));
  };
  const std::size_t binary_part = binary_.empty() ? 0 : 8 + binary_.size();
  word(0x46546C67);  // "glTF"
  word(2);
  word(12 + 8 + json.size() + binary_part);
  word(json.size());
  word(0x4E4F534A);  // "JSON"
  out.insert(out.end(), json.begin(), json.end());
  if (binary_part != 0) {
    word(binary_.size());
    word(0x004E4942);  // "BIN"
    out.insert(out.end(), binary_.begin(), binary_.end());
  }
  return std::move(file_);
}

}  // namespace

Result<GltfFile> write_gltf(const Model& model, const TextureLookup& textures,
                            const std::vector<const SkeletalAnimation*>& animations) {
  return GltfWriter(model, textures, animations).write();
}

}  // namespace bd::assets
