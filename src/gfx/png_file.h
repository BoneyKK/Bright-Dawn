// Writes a picture to a PNG file, by stb_image_write (third_party/stb). For
// the asset dump (Debug, Dump assets).
#pragma once

#include <cstdint>
#include <filesystem>
#include <vector>

#include "core/result.h"

namespace bd::gfx {

// `rgba`: `width` by `height` pixels, line after line, each red in the low
// byte, then green, blue and alpha. Written to a ".part" file beside `file`
// and renamed at the end, so no half-written file is left.
Status write_png(const std::filesystem::path& file, int width, int height, const std::uint32_t* rgba);

// The same, as the bytes of a PNG file (empty when it cannot be made).
std::vector<std::uint8_t> png_bytes(int width, int height, const std::uint32_t* rgba);

}  // namespace bd::gfx
