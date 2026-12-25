// Painted pictures put back into the texture file they came from: the other
// way round from texture_set.h.
//
// A picture goes into the texture's own format and size. What was not painted
// over keeps its texels and colours to the bit, so a picture that comes back
// as it was exported changes nothing. For the rest the file's palettes are
// changed where that harms no other picture of the file:
//
//   1. A picture whose colours changed one for one, or that has colours its
//      palette has: the palette's entries, or the texels alone.
//   2. New colours go where no texel of any picture has its colour from; then
//      in place of the picture's own, reduced to what there is room for.
//   3. Is the room taken by other pictures, the picture gets a palette of its
//      own at the end of the file, if no other uses the palette by its name
//      (models name the palettes they use) and the file can grow.
//   4. Else the nearest of the colours that are there.
//
// Texels that show in several pictures (a texture used with several palettes,
// or two textures at one place) get no colours beyond 1 and 4: a new one in
// one palette would be in the wrong place in the others.
//
// Which pictures use which palettes is known from the models that lie with
// the file. A palette that none of them uses is left alone.
#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "assets/screen_picture.h"
#include "assets/texture_names.h"
#include "assets/texture_set.h"
#include "core/bytes.h"
#include "core/result.h"

namespace bd::assets {

// How much longer a file may get by palettes of their own: a little, as the
// game has little video memory for palettes and reserves what the file says.
inline constexpr std::size_t kMostNewPaletteBytes = 512;

class TexturePainter {
 public:
  // Which colours the game takes from the file.
  enum class Colours {
    Own,        // All.
    ButFirst,   // All, but number 0 is not what the file says: not used for anything new.
    CannotSet,  // None: the palettes are copies of what it uses, and stay as they are.
  };
  // `file` starts with a texture set or model (find_3d_file), and ends with
  // it when it `can_grow`.
  static Result<TexturePainter> open(ByteSpan file, const UsedPalettes& used, Colours colours = Colours::Own, bool can_grow = true);

  // The pictures of the file, named as the export does it.
  const std::vector<NamedPicture>& pictures() const { return pictures_; }

  // One of them, as the file had it.
  Result<Picture> original(std::size_t picture) const;
  // What alphas its texels can have.
  enum class Alphas { Full, ClearOrFull, Many };
  Alphas alphas(std::size_t picture) const;

  // Puts one of them in. Gives a sentence on what could not be kept of it, or
  // nothing; an error, and no change, when it does not fit the texture.
  Result<std::string> paint(std::size_t picture, const Picture& painted);

  const std::vector<std::uint8_t>& file() const { return file_; }

 private:
  struct Pixels;
  struct Slots;

  Slots slots_for(const NamedPicture& picture, const std::vector<bool>& changed) const;
  bool named_by_others(const NamedPicture& picture) const;
  bool has_twins(const NamedPicture& picture) const;
  bool grow(std::size_t palette, std::size_t colours);
  std::string paint_numbers(const NamedPicture& picture, const Pixels& pixels);
  std::string paint_blocks(const NamedPicture& picture, const Pixels& pixels);
  void put_colour(std::size_t at, std::uint16_t colour);

  std::vector<std::uint8_t> file_;
  TextureSet original_, now_;
  std::vector<NamedPicture> pictures_;
  Colours from_file_ = Colours::Own;
  bool can_grow_ = true;
  std::size_t grown_ = 0;
};

}  // namespace bd::assets
