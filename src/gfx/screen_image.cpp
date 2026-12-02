#include "gfx/screen_image.h"

#include "core/pixel_kernels.h"

namespace bd::gfx {

void to_rgba_bytes(const std::uint32_t* pixels, std::size_t count, std::uint8_t* out) {
  // The same bytes as eight_bits() of each part (core/pixel_kernels.h).
  core::pixels::six_to_rgba(pixels, count, out);
}

}  // namespace bd::gfx
