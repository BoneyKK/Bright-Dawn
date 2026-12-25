// Textures of mods finer than the DS has them (mods/replacements.h), for the
// graphics hardware (HardwareScene::Texture::fine).
//
// The game has such a texture in its own size, made from the fine picture,
// and moves it in video memory as it likes. So it is known by what it is
// there: all its texels in the palette they are drawn with, as decoded. If
// anything of that is otherwise (the game changed the palette, for a fade or
// an animation, or drew into the texture), it is not found, and the texture
// is drawn as it is.
//
// PolygonRenderer looks for one only when it decodes a texture, which it
// does once for new contents: without mods' fine textures that is one test
// of a pointer, and with them one hash of a texture's texels.
#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <unordered_map>
#include <vector>

#include "nds/hardware_scene.h"

namespace bd::nds {

class FineTextures {
 public:
  using Fine = HardwareScene::Fine;
  // A texture's texels: red in the low byte, then green, blue and alpha.
  using Texels = std::vector<std::uint32_t>;

  enum class Added {
    Yes,
    // The game's texture is all of one colour: too many others are too.
    OneColour,
    // There is another fine picture for the same texels: which one is meant
    // cannot be told, so neither is used.
    Ambiguous,
  };
  // `fine` is to show where a texture `width` by `height` decodes as `texels`.
  Added add(int width, int height, Texels texels, std::shared_ptr<const Fine> fine);

  // The fine picture for a texture with these texels, or null.
  std::shared_ptr<const Fine> find(int width, int height, const Texels& texels) const;

  std::size_t size() const { return entries_.size(); }

 private:
  struct Entry {
    int width = 0, height = 0;
    Texels texels;
    std::shared_ptr<const Fine> fine;  // Null: ambiguous.
  };
  static std::uint64_t hash(int width, int height, const Texels& texels);
  std::unordered_multimap<std::uint64_t, Entry> entries_;
};

}  // namespace bd::nds
