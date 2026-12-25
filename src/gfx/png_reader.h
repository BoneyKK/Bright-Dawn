// Reads the PNG files paint programs write, for the pictures of mods. The
// files come from anyone: nothing in one is trusted, no more is unpacked than
// the picture it announces needs, and a damaged one is an error.
//
// Written from the PNG specification (ISO/IEC 15948) and RFC 1950 and 1951
// (zlib, deflate). Read are all kinds of colour with 1 to 16 bits a part (of
// 16 the upper eight count), with transparency. Not read: files saved
// interlaced. Colour profiles and gamma are not applied, as the project's own
// PNG writer (png_file.h) writes none.
#pragma once

#include <cstdint>
#include <vector>

#include "core/bytes.h"
#include "core/result.h"

namespace bd::gfx {

struct PngPicture {
  int width = 0, height = 0;
  std::vector<std::uint8_t> rgba;  // Line after line, four bytes a pixel.
};

// Fails for a picture wider or higher than `most_side`, before unpacking it.
Result<PngPicture> read_png(ByteSpan file, int most_side);

}  // namespace bd::gfx
