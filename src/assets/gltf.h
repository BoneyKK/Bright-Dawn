// A model of the game's as a glTF 2.0 file (.glb, one file with everything
// in it), which Blender and most other 3D programs open: its nodes as a
// skeleton, its meshes moved by them, its materials, and its textures as PNG
// pictures inside the file.
#pragma once

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "assets/model.h"
#include "assets/screen_picture.h"
#include "core/result.h"

namespace bd::assets {

// Gives the picture of a texture by the names a material has for it and its
// palette (empty when it has none), or nothing when there is no such texture.
using TextureLookup = std::function<std::optional<Picture>(const std::string& texture, const std::string& palette)>;

struct GltfFile {
  std::vector<std::uint8_t> bytes;
  // What could not be carried over, a sentence each (the model's own notes
  // are not repeated).
  std::vector<std::string> notes;
};

// Makes the file. Fails only when it would be too large.
Result<GltfFile> write_gltf(const Model& model, const TextureLookup& textures);

}  // namespace bd::assets
