// Skeletal animations (NSBCA, "BCA0"): how the nodes of a model
// (assets/model.h) move, turn and scale, frame by frame. An animation names
// nodes by number, not the model it is for.
//
// Two kinds are read. The SDK's own is written from the documentation of the
// format (nsbmd_docs and apicula, see nitro_file.h). The game's battle
// characters (.cbarc) have a variant of it, which nobody has documented: the
// same tracks, but rotations packed into 16 bits and curves with keys. It was
// worked out from the numbers in the files; see the .cpp.
#pragma once

#include <string>
#include <vector>

#include "assets/model.h"
#include "core/bytes.h"
#include "core/result.h"

namespace bd::assets {

struct NodeMotion {
  int node = 0;
  // Nothing: as the model has it at rest. One: the same in every frame.
  // Else one for each frame.
  std::vector<Vector3> translation;
  std::vector<Rotation> rotation;
  std::vector<Vector3> scale;
};

struct SkeletalAnimation {
  std::string name;
  unsigned frames = 0;  // At least one.
  // One for each node of the model, in the model's order.
  std::vector<NodeMotion> nodes;
};

// The animations of a file (without compression).
Result<std::vector<SkeletalAnimation>> read_skeletal_animations(ByteSpan file);

}  // namespace bd::assets
