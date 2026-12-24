// The DS's seven 3D texture formats (GBATEK, "DS 3D Texture Formats"), one
// texel at a time: shared by the 3D engine's drawing, which reads textures
// from video memory (nds/polygon_renderer.cpp), and the decoder of the
// game's texture files (assets/texture_set.cpp).
//
//   1  32 colours and 8 alphas, 8 bits    2  4 colours, 2 bits
//   3  16 colours, 4 bits                 4  256 colours, 8 bits
//   5  blocks of 4 by 4, compressed       6  8 colours and 32 alphas, 8 bits
//   7  colours as such, 16 bits
//
// Colours are the 3D engine's: six bits each of red (lowest), green, blue
// and alpha. All but 7 take their colours from a palette.
#pragma once

#include <algorithm>
#include <cstdint>

namespace bd::nds::texture_formats {

// Bits a texel takes, by format (format 5 has a table besides, half as
// large again).
inline constexpr std::uint32_t kBits[8] = {0, 8, 2, 4, 8, 2, 8, 16};
// Colours its palette has, by format; format 5's depends on its table.
inline constexpr std::uint32_t kColours[8] = {0, 32, 4, 16, 256, 0, 8, 0};

inline std::uint32_t alpha_of(std::uint32_t colour) { return (colour >> 18) & 0x3F; }
inline std::uint32_t part_of(std::uint32_t colour, unsigned shift) { return (colour >> shift) & 0x3F; }

// Five bits each of red, green, blue and alpha (alpha from bit 15) made six:
// doubled, and one more unless zero.
inline std::uint32_t six_bits_each(std::uint32_t colour) {
  std::uint32_t result = 0;
  for (unsigned i = 0; i < 4; ++i) {
    std::uint32_t part = ((colour >> (5 * i)) & 0x1F) * 2;
    if (part != 0) ++part;
    result |= part << (6 * i);
  }
  return result;
}

// Such a colour as eight bits each, red in the low byte, then green, blue
// and alpha.
inline std::uint32_t eight_bits_each(std::uint32_t colour) {
  std::uint32_t result = 0;
  for (unsigned i = 0; i < 4; ++i) {
    const std::uint32_t six = (colour >> (6 * i)) & 0x3F;
    result |= ((six << 2) | (six >> 4)) << (8 * i);
  }
  return result;
}

// The value at `x` on the way from `v1` at `x1` to `v2` at `x2`.
inline std::uint32_t linear(std::uint32_t v1, std::uint32_t v2, std::uint32_t x1, std::uint32_t x, std::uint32_t x2) {
  if (x <= x1) return v1;
  if (x >= x2) return v2;
  if (v1 <= v2) return v1 + (v2 - v1) * (x - x1) / (x2 - x1);
  return v2 + (v1 - v2) * (x2 - x) / (x2 - x1);
}

// Red, green and blue on the way from `c1` to `c2`; the larger alpha.
inline std::uint32_t colour_between(std::uint32_t c1, std::uint32_t c2, std::uint32_t x1, std::uint32_t x,
                                    std::uint32_t x2) {
  std::uint32_t result = std::max(alpha_of(c1), alpha_of(c2)) << 18;
  for (unsigned shift = 0; shift < 18; shift += 6)
    result |= linear(part_of(c1, shift), part_of(c2, shift), x1, x, x2) << shift;
  return result;
}

// The texel at column `s`, line `t` of a texture `width` texels wide, both
// inside it. `texture`, `table` (format 5's) and `palette` give the byte that
// many bytes from the start of each, or -1 where there is none: a texel that
// needs one is transparent. `transparent_0`: colour number 0 of formats 2 to
// 4 is not drawn.
template <class Texture, class Table, class Palette>
inline std::uint32_t texel(unsigned format, std::uint32_t width, std::uint32_t s, std::uint32_t t, bool transparent_0,
                           const Texture& texture, const Table& table, const Palette& palette) {
  const std::uint32_t at_texel = t * width + s;
  // A colour of the palette, 16 bits, or -1.
  const auto from_palette = [&](std::uint32_t base, std::uint32_t index) {
    const int low = palette(base + index * 2), high = palette(base + index * 2 + 1);
    return low < 0 || high < 0 ? -1 : low | high << 8;
  };
  const auto opaque = [](int colour) {
    return six_bits_each((0x1Fu << 15) | (static_cast<std::uint32_t>(colour) & 0x7FFF));
  };

  switch (format) {
    case 1:    // Five bits of colour number, three of alpha.
    case 6: {  // Three bits of colour number, five of alpha.
      const int data = texture(at_texel);
      if (data < 0) return 0;
      const std::uint32_t byte = static_cast<std::uint32_t>(data);
      const std::uint32_t number = format == 1 ? byte & 0x1F : byte & 0x07;
      const std::uint32_t raw = byte >> (format == 1 ? 5 : 3);
      const std::uint32_t alpha = format == 1 ? raw * 4 + raw / 2 : raw;
      const int colour = from_palette(0, number);
      if (colour < 0) return 0;
      return six_bits_each((alpha << 15) | (static_cast<std::uint32_t>(colour) & 0x7FFF));
    }
    case 2:    // Four colours: two bits a texel.
    case 3:    // 16 colours: four bits.
    case 4: {  // 256 colours: eight bits.
      const unsigned bits = format == 2 ? 2 : format == 3 ? 4 : 8;
      const unsigned in_a_byte = 8 / bits;
      const int data = texture(at_texel / in_a_byte);
      if (data < 0) return 0;
      const std::uint32_t number = (static_cast<std::uint32_t>(data) >> ((s % in_a_byte) * bits)) & ((1u << bits) - 1);
      if (transparent_0 && number == 0) return 0;
      const int colour = from_palette(0, number);
      return colour < 0 ? 0 : opaque(colour);
    }
    case 5: {
      // Blocks of four by four texels, two bits a texel, with four colours a
      // block. Which colours, and how the last two are made, is in the table.
      const std::uint32_t block = (t / 4) * (width / 4) + s / 4;
      const int data = texture(block * 4 + t % 4);
      if (data < 0) return 0;
      const std::uint32_t number = (static_cast<std::uint32_t>(data) >> ((s % 4) * 2)) & 3;
      const int low = table(block * 2), high = table(block * 2 + 1);
      if (low < 0 || high < 0) return 0;
      const std::uint32_t entry = static_cast<std::uint32_t>(low | high << 8);
      const std::uint32_t base = (entry & 0x3FFF) * 4;
      const auto colour = [&](std::uint32_t index) {
        const int c = from_palette(base, index);
        return c < 0 ? 0 : opaque(c);
      };
      // A colour made from two others is not looked up: a block with only two
      // colours of its own can be the last of its palette.
      switch (entry >> 14) {
        case 0: return number == 3 ? 0 : colour(number);
        case 1:
          if (number == 2) return colour_between(colour(0), colour(1), 0, 1, 2);
          return number == 3 ? 0 : colour(number);
        case 2: return colour(number);
        default:
          if (number == 2) return colour_between(colour(0), colour(1), 0, 3, 8);
          if (number == 3) return colour_between(colour(0), colour(1), 0, 5, 8);
          return colour(number);
      }
    }
    case 7: {  // Colours as such, 16 bits a texel; the top bit is the alpha.
      const int low = texture(at_texel * 2), high = texture(at_texel * 2 + 1);
      if (low < 0 || high < 0) return 0;
      const std::uint32_t colour = static_cast<std::uint32_t>(low | high << 8);
      return six_bits_each(((colour & 0x8000) != 0 ? 0x1Fu << 15 : 0u) | (colour & 0x7FFF));
    }
    default: return 0;  // No texture.
  }
}

}  // namespace bd::nds::texture_formats
