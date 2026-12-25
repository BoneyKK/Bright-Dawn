// A model of the game's as a glTF 2.0 file (.glb, one file with everything
// in it), which Blender and most other 3D programs open: its nodes as a
// skeleton, its meshes moved by them, its materials, and its textures as PNG
// pictures inside the file. Animations of the model can go in it too.
#pragma once

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "assets/model.h"
#include "assets/screen_picture.h"
#include "assets/skeletal_animation.h"
#include "core/result.h"

namespace bd::assets {

// Gives the picture of a texture by the names a material has for it and its
// palette (empty when it has none), or nothing when there is no such texture.
using TextureLookup = std::function<std::optional<Picture>(const std::string& texture, const std::string& palette)>;

struct GltfFile {
  std::vector<std::uint8_t> bytes;
  // What could not be carried over, a sentence each: meshes hidden at rest,
  // for one, are left out, except when all of them are (the model's own notes
  // are not repeated).
  std::vector<std::string> notes;
};

// Frames of an animation in a second: the game steps its logic and draws a
// new scene in every other of the DS's 59.83 frames (docs/DEVELOPMENT.md).
// That its animations move on by one frame each time is an assumption.
inline constexpr double kAnimationRate = 59.83 / 2;

// Makes the file. The animations are for a model with as many nodes as they
// have; others are left out with a note. Fails only when it would be too
// large.
Result<GltfFile> write_gltf(const Model& model, const TextureLookup& textures,
                            const std::vector<const SkeletalAnimation*>& animations = {});

}  // namespace bd::assets
