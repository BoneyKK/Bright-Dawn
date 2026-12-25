// The game's 3D models (NSBMD, "BMD0"), as plain data: a skeleton of nodes,
// materials, and meshes of triangles whose corners say which nodes move them.
//
// A file does not hold that as such. It holds a list of commands that draws
// the model: work out the matrix of each node, keep it in a place of the 3D
// engine's matrix stack, set a material, send a mesh, which is a list of the
// 3D engine's own commands. The reader carries both out without drawing and
// writes down what comes by: the nodes' parents are the matrices they were
// worked out from, and a corner's nodes those of the matrix in force when it
// was sent.
//
// Written from the documentation of the format (nsbmd_docs and apicula, see
// nitro_file.h) and of the 3D engine's commands (GBATEK), and checked on the
// game's 5,337 models (docs/ROM_SURVEY.md).
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "core/bytes.h"
#include "core/result.h"

namespace bd::assets {

using Vector3 = std::array<double, 3>;
using Rotation = std::array<double, 9>;  // Row by row; its columns are the axes.

// Turns, scales and moves a point: three rows of four; the point is a column.
struct Transform {
  std::array<double, 12> m = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};

  // First `other`, then this.
  Transform operator*(const Transform& other) const;
  Vector3 point(const Vector3& p) const;
  // Scaled, then turned, then moved.
  static Transform from(const Vector3& translation, const Rotation& rotation, const Vector3& scale);
};

// A node (a bone, or a part that moves as one), at rest: where it is in its
// parent, scaled first, then turned, then moved.
struct ModelNode {
  std::string name;
  int parent = -1;  // Always a node the model works out earlier; -1: none.
  Vector3 translation = {0, 0, 0};
  Rotation rotation = {1, 0, 0, 0, 1, 0, 0, 0, 1};
  Vector3 scale = {1, 1, 1};
  // Its parent's scale does not scale it, only move it (Maya's "segment
  // scale compensate").
  bool without_parent_scale = false;
};

struct ModelMaterial {
  std::string name;
  std::string texture, palette;  // Their names, in the model's textures or another file's; empty for none.
  int texture_width = 0, texture_height = 0;  // As the model was made with.
  bool repeat_s = false, repeat_t = false;    // Else held at the edge.
  bool mirror_s = false, mirror_t = false;    // Every other repeat.
  // The colours, 0 to 1 each, as the screen shows them (not linear light).
  std::array<double, 3> diffuse{}, ambient{}, specular{}, emission{};
  double alpha = 1;
  bool draw_front = true, draw_back = false;
  bool outlines = false;     // Drawn as outlines only.
  unsigned mode = 0;         // The DS's polygon mode: 0 modulation, 1 decal, 2 toon or highlight, 3 shadow.
  unsigned lights = 0;       // A bit for each of the four lights that light it.
  // Where texture coordinates come from: 0 as sent, 1 through the texture
  // matrix (done by the reader), 2 the normal, 3 the position.
  unsigned coordinates = 0;
};

// What moves some of the corners: nodes, each with its share (they add up
// to about 1). None: the model as a whole.
struct ModelInfluence {
  int node = 0;
  double weight = 1;
};
struct ModelMatrix {
  Transform value;  // From a corner as sent to its place in the model, at rest.
  std::vector<ModelInfluence> influences;
};

struct ModelVertex {
  std::array<float, 3> position{};       // In the model, at rest.
  std::array<float, 3> normal = {0, 0, 1};  // Likewise; length 1.
  // The colour sent, 5 bits each as 0 to 31, or the material's diffuse colour
  // where the corner is lit.
  std::array<std::uint8_t, 3> colour = {31, 31, 31};
  // Where one node moves it: its place in that node, before the node's own
  // scale. The only place it has when the node is scaled to nothing at rest.
  std::array<float, 3> in_node{};
  std::array<float, 2> texel{};          // In the texture, in texels from its top left.
  std::uint16_t matrix = 0;              // In Model::matrices.
};

// One mesh drawn with one material. Triangles run anticlockwise seen from
// the front.
struct ModelMesh {
  std::string name;
  int material = -1;
  // Not when its node is hidden at rest or its material has an alpha of 0:
  // the game's animations can show it.
  bool visible = true;
  bool lit = false;          // It has normals, for lighting.
  std::vector<ModelVertex> vertices;
  std::vector<std::uint32_t> triangles;  // Three corners each, in `vertices`.
};

struct Model {
  std::string name;
  std::vector<ModelNode> nodes;
  std::vector<ModelMaterial> materials;
  std::vector<ModelMatrix> matrices;
  std::vector<ModelMesh> meshes;  // In the order they are drawn.
  // What the reader left out or is not sure of, a sentence each.
  std::vector<std::string> notes;
};

// The models of a file (without compression). Fails when anything in it is
// out of bounds, or larger than a DS could draw.
Result<std::vector<Model>> read_models(ByteSpan file);

}  // namespace bd::assets
