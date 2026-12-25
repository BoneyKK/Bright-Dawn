#include "assets/colour_reduction.h"

#include <algorithm>
#include <array>
#include <limits>

#include "nds/texture_formats.h"

namespace bd::assets {
namespace {

namespace formats = nds::texture_formats;

unsigned part(std::uint16_t colour, unsigned i) { return (colour >> (5 * i)) & 0x1Fu; }

// The nearest of `colours` to one; at least one is there.
std::size_t nearest(const std::vector<std::uint16_t>& colours, std::uint16_t to, std::uint32_t& distance) {
  std::size_t best = 0;
  distance = std::numeric_limits<std::uint32_t>::max();
  for (std::size_t i = 0; i < colours.size() && distance != 0; ++i) {
    const std::uint32_t d = colour_distance15(colours[i], to);
    if (d < distance) {
      distance = d;
      best = i;
    }
  }
  return best;
}

struct Sum {
  std::array<std::uint64_t, 3> parts{};
  std::uint64_t count = 0;
  void add(const WantedColour& w) {
    for (unsigned i = 0; i < 3; ++i) parts[i] += std::uint64_t{part(w.colour, i)} * w.count;
    count += w.count;
  }
  std::uint16_t mean() const {
    unsigned colour = 0;
    for (unsigned i = 0; i < 3; ++i) colour |= static_cast<unsigned>((parts[i] + count / 2) / count) << (5 * i);
    return static_cast<std::uint16_t>(colour);
  }
};

// Median cut: boxes of colours, the one with the most spread among its pixels
// cut in two until there are enough. Gives a mean of each.
std::vector<std::uint16_t> median_cut(std::vector<WantedColour> wanted, std::size_t room) {
  struct Box {
    std::size_t begin, end;
    unsigned widest;
    std::uint64_t weight;
  };
  const auto box = [&wanted](std::size_t begin, std::size_t end) {
    Box b{begin, end, 0, 0};
    std::array<unsigned, 3> low{31, 31, 31}, high{};
    std::uint64_t count = 0;
    for (std::size_t n = begin; n < end; ++n) {
      count += wanted[n].count;
      for (unsigned i = 0; i < 3; ++i) {
        low[i] = std::min(low[i], part(wanted[n].colour, i));
        high[i] = std::max(high[i], part(wanted[n].colour, i));
      }
    }
    static constexpr unsigned kWeight[3] = {3, 4, 2};
    unsigned spread = 0;
    for (unsigned i = 0; i < 3; ++i) {
      if ((high[i] - low[i]) * kWeight[i] <= spread) continue;
      spread = (high[i] - low[i]) * kWeight[i];
      b.widest = i;
    }
    b.weight = std::uint64_t{spread} * spread * count;
    return b;
  };
  std::vector<Box> boxes = {box(0, wanted.size())};
  while (boxes.size() < room) {
    const auto widest = std::max_element(boxes.begin(), boxes.end(), [](const Box& a, const Box& b) { return a.weight < b.weight; });
    if (widest->weight == 0) break;
    const Box b = *widest;
    std::sort(wanted.begin() + static_cast<std::ptrdiff_t>(b.begin), wanted.begin() + static_cast<std::ptrdiff_t>(b.end),
              [&b](const WantedColour& x, const WantedColour& y) {
                return part(x.colour, b.widest) != part(y.colour, b.widest) ? part(x.colour, b.widest) < part(y.colour, b.widest)
                                                                            : x.colour < y.colour;
              });
    std::uint64_t half = 0;
    for (std::size_t n = b.begin; n < b.end; ++n) half += wanted[n].count;
    half /= 2;
    std::size_t cut = b.begin;
    for (std::uint64_t seen = 0; cut < b.end - 1 && (cut == b.begin || seen < half); ++cut) seen += wanted[cut].count;
    *widest = box(b.begin, cut);
    boxes.push_back(box(cut, b.end));
  }
  std::vector<std::uint16_t> colours;
  for (const Box& b : boxes) {
    Sum sum;
    for (std::size_t n = b.begin; n < b.end; ++n) sum.add(wanted[n]);
    colours.push_back(sum.mean());
  }
  return colours;
}

}  // namespace

std::uint32_t colour_distance(std::uint32_t six_bits_a, std::uint32_t six_bits_b) {
  static constexpr std::uint32_t kWeight[3] = {3, 4, 2};
  std::uint32_t sum = 0;
  for (unsigned i = 0; i < 3; ++i) {
    const std::uint32_t a = formats::part_of(six_bits_a, 6 * i), b = formats::part_of(six_bits_b, 6 * i);
    const std::uint32_t d = a > b ? a - b : b - a;
    sum += d * d * kWeight[i];
  }
  return sum;
}

std::uint32_t colour_distance15(std::uint16_t a, std::uint16_t b) {
  return colour_distance(formats::six_bits_each(a & 0x7FFFu), formats::six_bits_each(b & 0x7FFFu));
}

ReducedColours reduce_colours(const std::vector<WantedColour>& wanted, std::size_t room, const std::vector<std::uint16_t>& fixed) {
  ReducedColours result;
  std::vector<WantedColour> open;
  for (const WantedColour& w : wanted)
    if (w.count != 0 && std::find(fixed.begin(), fixed.end(), w.colour) == fixed.end()) open.push_back(w);
  if (open.size() <= room) {
    for (const WantedColour& w : open) result.colours.push_back(w.colour);
    return result;
  }
  if (room != 0) result.colours = median_cut(open, room);
  const auto error_and_sums = [&](std::vector<Sum>& sums) {
    std::vector<std::uint16_t> all = fixed;
    all.insert(all.end(), result.colours.begin(), result.colours.end());
    sums.assign(all.size(), {});
    std::uint64_t error = 0;
    for (const WantedColour& w : open) {
      std::uint32_t distance = 0;
      if (all.empty()) break;
      sums[nearest(all, w.colour, distance)].add(w);
      error += std::uint64_t{distance} * w.count;
    }
    return all.empty() ? std::numeric_limits<std::uint64_t>::max() : error;
  };
  // Each colour to the middle of the pixels nearest to it, as long as that
  // helps.
  std::vector<Sum> sums;
  result.error = error_and_sums(sums);
  for (int round = 0; round < 12 && !result.colours.empty(); ++round) {
    const std::vector<std::uint16_t> before = result.colours;
    for (std::size_t i = 0; i < result.colours.size(); ++i)
      if (const Sum& sum = sums[fixed.size() + i]; sum.count != 0) result.colours[i] = sum.mean();
    const std::uint64_t error = error_and_sums(sums);
    if (error >= result.error) {
      result.colours = before;
      break;
    }
    result.error = error;
  }
  return result;
}

}  // namespace bd::assets
