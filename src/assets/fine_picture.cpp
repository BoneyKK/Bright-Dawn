#include "assets/fine_picture.h"

#include <array>
#include <cstddef>
#include <cstdlib>

namespace bd::assets {
namespace {

// Of 255: two of the DS's 32 steps of a colour.
constexpr int kHardlyDifferent = 16;

}  // namespace

int times_finer(const Picture& picture, const Picture& original) {
  if (original.width <= 0 || original.height <= 0) return 0;
  const int times = picture.width / original.width;
  if (times < 1 || times > kMostTimesFiner) return 0;
  if (picture.width != original.width * times || picture.height != original.height * times) return 0;
  return times == 1 || (picture.width <= kMostFineSide && picture.height <= kMostFineSide) ? times : 0;
}

Picture averaged(const Picture& fine, int times, const Picture& original) {
  Picture out{original.width, original.height, {}};
  out.rgba.reserve(original.rgba.size());
  const unsigned count = static_cast<unsigned>(times * times);
  for (int y = 0; y < out.height; ++y) {
    for (int x = 0; x < out.width; ++x) {
      std::array<unsigned, 4> sum{};  // Colours times their alpha; alpha.
      for (int j = 0; j < times; ++j) {
        for (int i = 0; i < times; ++i) {
          const std::size_t at = (static_cast<std::size_t>(y * times + j) * static_cast<std::size_t>(fine.width) +
                                  static_cast<std::size_t>(x * times + i)) * 4;
          const unsigned alpha = fine.rgba[at + 3];
          for (std::size_t part = 0; part < 3; ++part) sum[part] += fine.rgba[at + part] * alpha;
          sum[3] += alpha;
        }
      }
      std::array<std::uint8_t, 4> pixel{};
      if (sum[3] != 0)
        for (std::size_t part = 0; part < 3; ++part) pixel[part] = static_cast<std::uint8_t>((sum[part] + sum[3] / 2) / sum[3]);
      pixel[3] = static_cast<std::uint8_t>((sum[3] + count / 2) / count);
      const std::size_t at = out.rgba.size();
      bool as_it_was = true;
      for (std::size_t part = 0; part < 4; ++part)
        as_it_was = as_it_was && (std::abs(pixel[part] - original.rgba[at + part]) <= kHardlyDifferent ||
                                  (part < 3 && original.rgba[at + 3] == 0));
      for (std::size_t part = 0; part < 4; ++part) out.rgba.push_back(as_it_was ? original.rgba[at + part] : pixel[part]);
    }
  }
  return out;
}

}  // namespace bd::assets
