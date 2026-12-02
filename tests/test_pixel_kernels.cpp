// The SIMD versions of the pixel loops (core/pixel_kernels.h): each gives
// the same bits as the plain one, for every input that matters.
#include <algorithm>
#include <cstdint>
#include <string>
#include <vector>

#include "core/pixel_kernels.h"
#include "test.h"

namespace pixels = bd::core::pixels;

namespace {

std::vector<pixels::Level> levels_here() {
  std::vector<pixels::Level> levels = {pixels::Level::kPlain};
  const pixels::Level best = pixels::best_level();
  if (best == pixels::Level::kAvx2) levels.push_back(pixels::Level::kSse2);
  if (best != pixels::Level::kPlain) levels.push_back(best);
  return levels;
}

// Every value of the low 18 bits once, then noise above them; odd lengths so
// that the plain tail of each version runs too.
std::vector<std::uint32_t> all_pixels() {
  std::vector<std::uint32_t> v;
  std::uint32_t noise = 12345;
  for (std::uint32_t p = 0; p < (1u << 18); ++p) {
    noise = noise * 1103515245u + 12345u;
    v.push_back(p | (noise & 0xFFFC0000u));
  }
  v.push_back(0xFFFFFFFFu);
  v.push_back(0x0003FFFFu);
  v.push_back(0u);
  return v;
}

}  // namespace

TEST(pixel_kernels_six_to_rgba_same_bits_in_every_version) {
  const std::vector<std::uint32_t> in = all_pixels();
  const pixels::Level was = pixels::level();
  pixels::set_level(pixels::Level::kPlain);
  std::vector<std::uint8_t> plain(in.size() * 4);
  pixels::six_to_rgba(in.data(), in.size(), plain.data());
  // The plain one is the definition: (six << 2) | (six >> 4), then 255.
  CHECK(plain[4 * 0x3F] == 255 && plain[4 * 0x20] == 0x82 && plain[4 * 0x3F + 3] == 255);
  CHECK(plain[4 * (0x3Fu << 6) + 1] == 255 && plain[4 * (0x3Fu << 12) + 2] == 255 && plain[0] == 0);
  for (const pixels::Level level : levels_here()) {
    pixels::set_level(level);
    CHECK(pixels::level() == level);
    for (const std::size_t count : {in.size(), std::size_t{1}, std::size_t{7}, std::size_t{13}, std::size_t{256}}) {
      std::vector<std::uint8_t> out(count * 4, 0xAA);
      pixels::six_to_rgba(in.data(), count, out.data());
      CHECK(std::equal(out.begin(), out.end(), plain.begin()));
    }
  }
  pixels::set_level(was);
}

TEST(pixel_kernels_blend_555_same_bits_in_every_version) {
  // Every pair of parts, at every pair of weights, with bit 15 and noise set
  // here and there.
  std::vector<std::uint32_t> a, b;
  for (std::uint32_t x = 0; x < 32; ++x)
    for (std::uint32_t y = 0; y < 32; ++y) {
      a.push_back(x | ((31 - x) << 5) | (y << 10) | ((x & 1) << 15));
      b.push_back(y | (x << 5) | ((31 - y) << 10) | ((y & 1) << 15));
    }
  a.push_back(0xFFFF);
  b.push_back(0x7FFF);
  const pixels::Level was = pixels::level();
  bool same = true, defined = true;
  for (std::uint32_t wa = 0; wa <= 16; ++wa) {
    for (std::uint32_t wb = 0; wb <= 16; ++wb) {
      pixels::set_level(pixels::Level::kPlain);
      std::vector<std::uint32_t> plain(a.size());
      pixels::blend_555(a.data(), b.data(), wa, wb, plain.data(), a.size());
      for (std::size_t i = 0; i < a.size(); ++i) {
        std::uint32_t expect = 0x8000;
        for (unsigned s = 0; s < 15; s += 5)
          expect |= std::min<std::uint32_t>((((a[i] >> s) & 31) * wa + ((b[i] >> s) & 31) * wb) / 16, 31) << s;
        defined = defined && plain[i] == expect;
      }
      for (const pixels::Level level : levels_here()) {
        pixels::set_level(level);
        for (const std::size_t count : {a.size(), std::size_t{3}, std::size_t{9}}) {
          std::vector<std::uint32_t> out(count, 0xDEADBEEF);
          pixels::blend_555(a.data(), b.data(), wa, wb, out.data(), count);
          same = same && std::equal(out.begin(), out.end(), plain.begin());
        }
      }
    }
  }
  pixels::set_level(was);
  CHECK(defined);
  CHECK(same);
}

TEST(pixel_kernels_choose_no_better_than_the_processor) {
  const pixels::Level was = pixels::level();
  pixels::set_level(pixels::Level::kAvx2);
  const pixels::Level got = pixels::level();
  const pixels::Level best = pixels::best_level();
  CHECK(got == best || (best != pixels::Level::kAvx2 && got != pixels::Level::kAvx2));
  pixels::set_level(pixels::Level::kPlain);
  CHECK(pixels::level() == pixels::Level::kPlain);
  CHECK(std::string(pixels::name(pixels::Level::kSse2)) == "SSE2");
  pixels::set_level(was);
}
