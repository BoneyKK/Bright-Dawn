#if defined(_MSC_VER)
#define _CRT_SECURE_NO_WARNINGS  // std::getenv is used read-only here.
#endif
#include "core/pixel_kernels.h"

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <cstring>
#include <string>

#if defined(__x86_64__) || defined(_M_X64)
#define BD_X86 1
#include <immintrin.h>
#if defined(_MSC_VER) && !defined(__clang__)
#include <intrin.h>
#define BD_AVX2_TARGET
#else
#define BD_AVX2_TARGET __attribute__((target("avx2")))
#endif
#elif defined(__aarch64__) || defined(_M_ARM64)
#define BD_NEON 1
#include <arm_neon.h>
#endif

namespace bd::core::pixels {

namespace {

// The plain versions: the definition of each.

void six_to_rgba_plain(const std::uint32_t* pixels, std::size_t count, std::uint8_t* out) {
  const auto eight = [](std::uint32_t six) { return static_cast<std::uint8_t>((six & 0x3F) << 2 | (six & 0x3F) >> 4); };
  for (std::size_t i = 0; i < count; ++i) {
    const std::uint32_t p = pixels[i];
    out[4 * i + 0] = eight(p);
    out[4 * i + 1] = eight(p >> 6);
    out[4 * i + 2] = eight(p >> 12);
    out[4 * i + 3] = 255;
  }
}

void blend_555_plain(const std::uint32_t* a, const std::uint32_t* b, std::uint32_t wa, std::uint32_t wb,
                     std::uint32_t* out, std::size_t count) {
  for (std::size_t i = 0; i < count; ++i) {
    std::uint32_t pixel = 0x8000;
    for (unsigned shift = 0; shift < 15; shift += 5)
      pixel |= std::min<std::uint32_t>((((a[i] >> shift) & 0x1F) * wa + ((b[i] >> shift) & 0x1F) * wb) / 16, 31) << shift;
    out[i] = pixel;
  }
}

#if defined(BD_X86)

// Four pixels a step; the rest plain. Lanes of 32 bits.
void six_to_rgba_sse2(const std::uint32_t* pixels, std::size_t count, std::uint8_t* out) {
  const __m128i six = _mm_set1_epi32(0x3F), alpha = _mm_set1_epi32(static_cast<int>(0xFF000000u));
  std::size_t i = 0;
  for (; i + 4 <= count; i += 4) {
    const __m128i p = _mm_loadu_si128(reinterpret_cast<const __m128i*>(pixels + i));
    const __m128i r = _mm_and_si128(p, six);
    const __m128i g = _mm_and_si128(_mm_srli_epi32(p, 6), six);
    const __m128i b = _mm_and_si128(_mm_srli_epi32(p, 12), six);
    const __m128i r8 = _mm_or_si128(_mm_slli_epi32(r, 2), _mm_srli_epi32(r, 4));
    const __m128i g8 = _mm_or_si128(_mm_slli_epi32(g, 2), _mm_srli_epi32(g, 4));
    const __m128i b8 = _mm_or_si128(_mm_slli_epi32(b, 2), _mm_srli_epi32(b, 4));
    const __m128i rgba =
        _mm_or_si128(_mm_or_si128(r8, _mm_slli_epi32(g8, 8)), _mm_or_si128(_mm_slli_epi32(b8, 16), alpha));
    _mm_storeu_si128(reinterpret_cast<__m128i*>(out + 4 * i), rgba);
  }
  six_to_rgba_plain(pixels + i, count - i, out + 4 * i);
}

// The products fit in 16 bits (31 * 16 * 2), so the 16-bit multiply and
// minimum of SSE2 do: the upper half of each 32-bit lane stays 0.
void blend_555_sse2(const std::uint32_t* a, const std::uint32_t* b, std::uint32_t wa, std::uint32_t wb,
                    std::uint32_t* out, std::size_t count) {
  const __m128i five = _mm_set1_epi32(0x1F), most = _mm_set1_epi32(31), top = _mm_set1_epi32(0x8000);
  const __m128i va = _mm_set1_epi32(static_cast<int>(wa)), vb = _mm_set1_epi32(static_cast<int>(wb));
  std::size_t i = 0;
  for (; i + 4 <= count; i += 4) {
    const __m128i pa = _mm_loadu_si128(reinterpret_cast<const __m128i*>(a + i));
    const __m128i pb = _mm_loadu_si128(reinterpret_cast<const __m128i*>(b + i));
    __m128i result = top;
    const auto part = [&](int shift) {
      const __m128i ca = _mm_and_si128(_mm_srl_epi32(pa, _mm_cvtsi32_si128(shift)), five);
      const __m128i cb = _mm_and_si128(_mm_srl_epi32(pb, _mm_cvtsi32_si128(shift)), five);
      __m128i sum = _mm_add_epi32(_mm_mullo_epi16(ca, va), _mm_mullo_epi16(cb, vb));
      sum = _mm_min_epi16(_mm_srli_epi32(sum, 4), most);
      return _mm_sll_epi32(sum, _mm_cvtsi32_si128(shift));
    };
    result = _mm_or_si128(result, part(0));
    result = _mm_or_si128(result, part(5));
    result = _mm_or_si128(result, part(10));
    _mm_storeu_si128(reinterpret_cast<__m128i*>(out + i), result);
  }
  blend_555_plain(a + i, b + i, wa, wb, out + i, count - i);
}

BD_AVX2_TARGET void six_to_rgba_avx2(const std::uint32_t* pixels, std::size_t count, std::uint8_t* out) {
  const __m256i six = _mm256_set1_epi32(0x3F), alpha = _mm256_set1_epi32(static_cast<int>(0xFF000000u));
  std::size_t i = 0;
  for (; i + 8 <= count; i += 8) {
    const __m256i p = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(pixels + i));
    const __m256i r = _mm256_and_si256(p, six);
    const __m256i g = _mm256_and_si256(_mm256_srli_epi32(p, 6), six);
    const __m256i b = _mm256_and_si256(_mm256_srli_epi32(p, 12), six);
    const __m256i r8 = _mm256_or_si256(_mm256_slli_epi32(r, 2), _mm256_srli_epi32(r, 4));
    const __m256i g8 = _mm256_or_si256(_mm256_slli_epi32(g, 2), _mm256_srli_epi32(g, 4));
    const __m256i b8 = _mm256_or_si256(_mm256_slli_epi32(b, 2), _mm256_srli_epi32(b, 4));
    const __m256i rgba = _mm256_or_si256(_mm256_or_si256(r8, _mm256_slli_epi32(g8, 8)),
                                         _mm256_or_si256(_mm256_slli_epi32(b8, 16), alpha));
    _mm256_storeu_si256(reinterpret_cast<__m256i*>(out + 4 * i), rgba);
  }
  six_to_rgba_plain(pixels + i, count - i, out + 4 * i);
}

BD_AVX2_TARGET void blend_555_avx2(const std::uint32_t* a, const std::uint32_t* b, std::uint32_t wa, std::uint32_t wb,
                                   std::uint32_t* out, std::size_t count) {
  const __m256i five = _mm256_set1_epi32(0x1F), most = _mm256_set1_epi32(31), top = _mm256_set1_epi32(0x8000);
  const __m256i va = _mm256_set1_epi32(static_cast<int>(wa)), vb = _mm256_set1_epi32(static_cast<int>(wb));
  std::size_t i = 0;
  for (; i + 8 <= count; i += 8) {
    const __m256i pa = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(a + i));
    const __m256i pb = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(b + i));
    __m256i result = top;
    for (int shift = 0; shift < 15; shift += 5) {
      const __m128i count_bits = _mm_cvtsi32_si128(shift);
      const __m256i ca = _mm256_and_si256(_mm256_srl_epi32(pa, count_bits), five);
      const __m256i cb = _mm256_and_si256(_mm256_srl_epi32(pb, count_bits), five);
      __m256i sum = _mm256_add_epi32(_mm256_mullo_epi32(ca, va), _mm256_mullo_epi32(cb, vb));
      sum = _mm256_min_epu32(_mm256_srli_epi32(sum, 4), most);
      result = _mm256_or_si256(result, _mm256_sll_epi32(sum, count_bits));
    }
    _mm256_storeu_si256(reinterpret_cast<__m256i*>(out + i), result);
  }
  blend_555_plain(a + i, b + i, wa, wb, out + i, count - i);
}

bool has_avx2() {
#if defined(_MSC_VER) && !defined(__clang__)
  int info[4] = {};
  __cpuid(info, 0);
  if (info[0] < 7) return false;
  __cpuid(info, 1);
  const bool os_saves_ymm = (info[2] & (1 << 27)) != 0 && (_xgetbv(0) & 6) == 6;
  if (!os_saves_ymm || (info[2] & (1 << 28)) == 0) return false;
  __cpuidex(info, 7, 0);
  return (info[1] & (1 << 5)) != 0;
#else
  __builtin_cpu_init();
  return __builtin_cpu_supports("avx2") != 0;
#endif
}

#endif  // BD_X86

#if defined(BD_NEON)

void six_to_rgba_neon(const std::uint32_t* pixels, std::size_t count, std::uint8_t* out) {
  const uint32x4_t six = vdupq_n_u32(0x3F), alpha = vdupq_n_u32(0xFF000000u);
  std::size_t i = 0;
  for (; i + 4 <= count; i += 4) {
    const uint32x4_t p = vld1q_u32(pixels + i);
    const uint32x4_t r = vandq_u32(p, six);
    const uint32x4_t g = vandq_u32(vshrq_n_u32(p, 6), six);
    const uint32x4_t b = vandq_u32(vshrq_n_u32(p, 12), six);
    const uint32x4_t r8 = vorrq_u32(vshlq_n_u32(r, 2), vshrq_n_u32(r, 4));
    const uint32x4_t g8 = vorrq_u32(vshlq_n_u32(g, 2), vshrq_n_u32(g, 4));
    const uint32x4_t b8 = vorrq_u32(vshlq_n_u32(b, 2), vshrq_n_u32(b, 4));
    const uint32x4_t rgba = vorrq_u32(vorrq_u32(r8, vshlq_n_u32(g8, 8)), vorrq_u32(vshlq_n_u32(b8, 16), alpha));
    vst1q_u8(out + 4 * i, vreinterpretq_u8_u32(rgba));
  }
  six_to_rgba_plain(pixels + i, count - i, out + 4 * i);
}

void blend_555_neon(const std::uint32_t* a, const std::uint32_t* b, std::uint32_t wa, std::uint32_t wb,
                    std::uint32_t* out, std::size_t count) {
  const uint32x4_t five = vdupq_n_u32(0x1F), most = vdupq_n_u32(31), top = vdupq_n_u32(0x8000);
  const uint32x4_t va = vdupq_n_u32(wa), vb = vdupq_n_u32(wb);
  std::size_t i = 0;
  for (; i + 4 <= count; i += 4) {
    const uint32x4_t pa = vld1q_u32(a + i), pb = vld1q_u32(b + i);
    uint32x4_t result = top;
    for (int shift = 0; shift < 15; shift += 5) {
      const int32x4_t right = vdupq_n_s32(-shift), left = vdupq_n_s32(shift);
      const uint32x4_t ca = vandq_u32(vshlq_u32(pa, right), five);
      const uint32x4_t cb = vandq_u32(vshlq_u32(pb, right), five);
      const uint32x4_t sum = vminq_u32(vshrq_n_u32(vaddq_u32(vmulq_u32(ca, va), vmulq_u32(cb, vb)), 4), most);
      result = vorrq_u32(result, vshlq_u32(sum, left));
    }
    vst1q_u32(out + i, result);
  }
  blend_555_plain(a + i, b + i, wa, wb, out + i, count - i);
}

#endif  // BD_NEON

Level detect() {
#if defined(BD_X86)
  return has_avx2() ? Level::kAvx2 : Level::kSse2;
#elif defined(BD_NEON)
  return Level::kNeon;
#else
  return Level::kPlain;
#endif
}

// What BD_SIMD asks for, no better than the processor has.
Level clamp(Level wanted, Level best) {
  if (wanted == Level::kPlain || wanted == best) return wanted;
  if (wanted == Level::kSse2 && best == Level::kAvx2) return wanted;
  return best;
}

std::atomic<int>& chosen() {
  static std::atomic<int> level{-1};
  return level;
}

}  // namespace

Level best_level() {
  static const Level best = detect();
  return best;
}

Level level() {
  int l = chosen().load(std::memory_order_relaxed);
  if (l < 0) {
    Level wanted = best_level();
    if (const char* env = std::getenv("BD_SIMD")) {
      const std::string s = env;
      wanted = s == "plain" ? Level::kPlain
               : s == "sse2" ? Level::kSse2
               : s == "avx2" ? Level::kAvx2
               : s == "neon" ? Level::kNeon
                             : best_level();
    }
    l = static_cast<int>(clamp(wanted, best_level()));
    chosen().store(l, std::memory_order_relaxed);
  }
  return static_cast<Level>(l);
}

void set_level(Level wanted) { chosen().store(static_cast<int>(clamp(wanted, best_level())), std::memory_order_relaxed); }

const char* name(Level level) {
  switch (level) {
    case Level::kPlain:
      return "plain";
    case Level::kSse2:
      return "SSE2";
    case Level::kAvx2:
      return "AVX2";
    case Level::kNeon:
      return "NEON";
  }
  return "plain";
}

void six_to_rgba(const std::uint32_t* pixels, std::size_t count, std::uint8_t* out) {
  switch (level()) {
#if defined(BD_X86)
    case Level::kAvx2:
      return six_to_rgba_avx2(pixels, count, out);
    case Level::kSse2:
      return six_to_rgba_sse2(pixels, count, out);
#elif defined(BD_NEON)
    case Level::kNeon:
      return six_to_rgba_neon(pixels, count, out);
#endif
    default:
      return six_to_rgba_plain(pixels, count, out);
  }
}

void blend_555(const std::uint32_t* a, const std::uint32_t* b, std::uint32_t weight_a, std::uint32_t weight_b,
               std::uint32_t* out, std::size_t count) {
  switch (level()) {
#if defined(BD_X86)
    case Level::kAvx2:
      return blend_555_avx2(a, b, weight_a, weight_b, out, count);
    case Level::kSse2:
      return blend_555_sse2(a, b, weight_a, weight_b, out, count);
#elif defined(BD_NEON)
    case Level::kNeon:
      return blend_555_neon(a, b, weight_a, weight_b, out, count);
#endif
    default:
      return blend_555_plain(a, b, weight_a, weight_b, out, count);
  }
}

}  // namespace bd::core::pixels
