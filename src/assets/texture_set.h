// The 3D textures of a file: a texture set (NSBTX, "BTX0"), or the block of
// textures ("TEX0") a model (NSBMD, "BMD0") can carry. A set is a list of
// named textures and a list of named palettes; which palette goes with which
// texture is said by the materials of the models that use them, not here.
//
// The file format is documented by nsbmd_docs (see nitro_file.h), the seven
// texture formats by GBATEK; the texels are decoded by the 3D engine's own
// code (nds/texture_formats.h).
#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "assets/screen_picture.h"
#include "core/bytes.h"
#include "core/result.h"

namespace bd::assets {

class TextureSet {
 public:
  struct Texture {
    std::string name;
    unsigned format = 0;  // 1 to 7; only 7 has no palette.
    int width = 0, height = 0;
    bool transparent_0 = false;  // Colour number 0 is not drawn (formats 2 to 4).
    // Where its texels are in the file, and the table of format 5.
    std::size_t texels = 0, table = 0;

    bool has_palette() const { return format != 7; }
  };
  struct Palette {
    std::string name;
    // Where its colours start in the file, and where the block of all the
    // set's palettes ends: no size of its own is stored.
    std::size_t start = 0, end = 0;
    std::size_t block = 0, entry = 0;  // Its TEX0 block, and its entry in that one's list.
  };

  // Reads the textures of a texture set or of a model (without compression).
  // A file without any gives an empty set. Fails when a texture or palette
  // lies outside the file.
  static Result<TextureSet> parse(ByteSpan file);

  const std::vector<Texture>& textures() const { return textures_; }
  const std::vector<Palette>& palettes() const { return palettes_; }
  std::optional<std::size_t> find_texture(std::string_view name) const;
  std::optional<std::size_t> find_palette(std::string_view name) const;

  // The palette that most likely belongs to a texture, for showing a set
  // without a model: the one with its name, or its name and "_pl", as the
  // SDK's tools name them; else the one in its place when there are as many
  // palettes as textures; else the only one, or the first. Nothing when the
  // texture needs none or there is none.
  std::optional<std::size_t> likely_palette(std::size_t texture) const;

  // A texture's picture with a palette of the set. Texels whose colour lies
  // past the palettes are transparent. Fails when the texture needs a
  // palette and none is given.
  Result<Picture> decode(std::size_t texture, std::optional<std::size_t> palette) const;

 private:
  std::shared_ptr<const std::vector<std::uint8_t>> file_;
  std::vector<Texture> textures_;
  std::vector<Palette> palettes_;
};

}  // namespace bd::assets
