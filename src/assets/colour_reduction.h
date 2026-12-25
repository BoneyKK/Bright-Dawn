// Fewer colours for a picture: the ones a palette has room for, chosen so
// that the picture changes least. No dithering: at the size of the DS's
// textures it would show as dots.
#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace bd::assets {

// A colour of the DS (5 bits each of red, lowest, green and blue) and how
// many pixels want it.
struct WantedColour {
  std::uint16_t colour = 0;
  std::uint32_t count = 0;
};

// How different two colours look, in the 3D engine's six bits a part: 0 for
// the same. Green counts most, then red.
std::uint32_t colour_distance(std::uint32_t six_bits_a, std::uint32_t six_bits_b);
// The same for two colours of the DS.
std::uint32_t colour_distance15(std::uint16_t a, std::uint16_t b);

struct ReducedColours {
  std::vector<std::uint16_t> colours;  // At most as many as asked for.
  std::uint64_t error = 0;             // The distances of all pixels to the nearest colour.
};
// The best `room` colours for `wanted` (each colour in it once), beside the
// `fixed` ones, which are there in any case. Exact when they all fit.
ReducedColours reduce_colours(const std::vector<WantedColour>& wanted, std::size_t room,
                              const std::vector<std::uint16_t>& fixed = {});

}  // namespace bd::assets
