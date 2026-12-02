// The loops over pixels the frame's work spends its time in, with
// SSE2 and AVX2 (x86-64) and NEON (arm64) versions, chosen as the program
// starts by what the processor has (docs/DEVELOPMENT.md, "SIMD paths").
//
// Every version gives the same bits as the plain one, which is the
// definition: a test runs each against it (tests/test_pixel_kernels.cpp).
// The environment variable BD_SIMD (plain, sse2, avx2 or neon) chooses a
// version, no better than the processor has, to compare them.
#pragma once

#include <cstddef>
#include <cstdint>

namespace bd::core::pixels {

enum class Level { kPlain, kSse2, kAvx2, kNeon };

// The best this processor has.
Level best_level();
// The one in use: the best, or BD_SIMD's, or set_level()'s.
Level level();
// For tests and measurements: `wanted`, or the best there is below it.
void set_level(Level wanted);
const char* name(Level level);

// Pixels of six bits a part (red in bits 0-5, green 6-11, blue 12-17;
// anything above ignored) into four bytes each: red, green, blue, 255. Each
// part made eight bits as (six << 2) | (six >> 4).
void six_to_rgba(const std::uint32_t* pixels, std::size_t count, std::uint8_t* out);

// A display capture's blend of two sources (five bits a part, red lowest):
// each part (a * weight_a + b * weight_b) / 16, at most 31, and bit 15 set.
// The weights are 0 to 16.
void blend_555(const std::uint32_t* a, const std::uint32_t* b, std::uint32_t weight_a, std::uint32_t weight_b,
               std::uint32_t* out, std::size_t count);

}  // namespace bd::core::pixels
