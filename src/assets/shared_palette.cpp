#include "assets/shared_palette.h"

#include <algorithm>
#include <array>
#include <map>

#include "assets/colour_reduction.h"
#include "assets/nitro_file.h"
#include "assets/texture_names.h"
#include "assets/texture_set.h"

namespace bd::assets {
namespace {

constexpr std::uint32_t kOwn = 2;

struct Parts {
  std::size_t first = 0;                // Where the first part starts,
  std::optional<std::size_t> palette;   // and where the number of the palette is.
};

// The description's parts, passed over as the game does it: a tag; a byte in
// some; their size; their data.
std::optional<Parts> parts_of(ByteSpan file) {
  CheckedReader r(file);
  if (file.size() < 9 || !r.tag(0, "MDLR")) return std::nullopt;
  Parts parts;
  std::uint64_t at = 9 + std::uint64_t{r.u32(5)} + 1;  // A byte, then the name with its ending zero.
  parts.first = static_cast<std::size_t>(std::min<std::uint64_t>(at, file.size()));
  while (r.has(at, 4)) {
    const std::uint64_t data = at + 4;
    if (r.tag(at, "PLTT")) {
      if (!r.has(data + 5, 4)) return std::nullopt;
      parts.palette = static_cast<std::size_t>(data + 5);  // Of several, the last counts.
      at = data + 5 + r.u32(data + 1);
    } else if (r.tag(at, "ANMC") || r.tag(at, "LCTR")) {
      at = data + 5 + r.u32(data + 1);
    } else if (r.tag(at, "COLL")) {
      at = data + 4 + r.u32(data);
    } else if (r.tag(at, "BBOX")) {
      at = data + 25;
    } else if (r.tag(at, "REND")) {
      return parts;
    } else {
      break;
    }
    if (r.failed()) break;
  }
  return std::nullopt;
}

}  // namespace

std::optional<unsigned> shared_palette(ByteSpan description) {
  const auto parts = parts_of(description);
  if (!parts || !parts->palette) return 2;
  const std::uint32_t number = le32(description, *parts->palette);
  if (number == kOwn) return std::nullopt;
  return number < 2 ? number + 1 : 3;
}

std::optional<std::vector<std::uint8_t>> with_own_palette(ByteSpan description) {
  const auto parts = parts_of(description);
  if (!parts) return std::nullopt;
  std::vector<std::uint8_t> file(description.begin(), description.end());
  static constexpr std::uint8_t kPart[] = {'P', 'L', 'T', 'T', 0, 4, 0, 0, 0, kOwn, 0, 0, 0};
  if (parts->palette) std::copy(kPart + 9, kPart + 13, file.begin() + static_cast<std::ptrdiff_t>(*parts->palette));
  else file.insert(file.begin() + static_cast<std::ptrdiff_t>(parts->first), std::begin(kPart), std::end(kPart));
  return file;
}

bool palettes_differ(ByteSpan before, ByteSpan after) {
  const auto colours = [](ByteSpan file) {
    std::vector<std::vector<std::uint8_t>> list;
    const auto at = find_3d_file(file);
    if (!at) return list;
    file = file.subspan(*at);
    const auto set = TextureSet::parse(file);
    if (!set) return list;
    for (const TextureSet::Palette& p : set.value().palettes()) {
      const std::size_t from = std::min(p.start + 2, p.end);
      list.emplace_back(file.begin() + static_cast<std::ptrdiff_t>(from), file.begin() + static_cast<std::ptrdiff_t>(p.end));
    }
    return list;
  };
  return colours(before) != colours(after);
}

std::optional<std::vector<std::uint8_t>> with_small_palette(ByteSpan textures, std::uint16_t first, std::size_t most) {
  const auto set = TextureSet::parse(textures);
  if (!set || set.value().textures().empty() || set.value().palettes().empty() || most < 2) return std::nullopt;
  const TextureSet::Palette& palette = set.value().palettes()[0];
  for (const TextureSet::Palette& p : set.value().palettes())
    if (p.block != palette.block || p.start != palette.start) return std::nullopt;
  if (palette.end != textures.size() || palette.start != palette.block + std::size_t{le32(textures, palette.block + 0x38)} ||
      palette.block + std::size_t{le32(textures, palette.block + 4)} != textures.size())
    return std::nullopt;

  std::vector<std::uint8_t> file(textures.begin(), textures.end());
  std::vector<bool> texel(file.size(), false);  // Textures can lie one on the other.
  std::array<std::uint32_t, 256> count{};
  for (const TextureSet::Texture& t : set.value().textures()) {
    if (t.format != 4) return std::nullopt;
    for (std::size_t i = 0; i < static_cast<std::size_t>(t.width) * static_cast<std::size_t>(t.height); ++i) {
      if (!texel[t.texels + i]) ++count[file[t.texels + i]];
      texel[t.texels + i] = true;
    }
  }
  std::map<std::uint16_t, std::uint32_t> colours;
  const std::size_t there = (palette.end - palette.start) / 2;
  const auto colour = [&](std::size_t n) {
    return static_cast<std::uint16_t>(n < there ? le16(textures, palette.start + n * 2) & 0x7FFF : 0);
  };
  for (std::size_t n = 1; n < count.size(); ++n)
    if (count[n] != 0) colours[colour(n)] += count[n];
  std::vector<WantedColour> wanted;
  for (const auto& [c, times] : colours) wanted.push_back({c, times});
  const std::vector<std::uint16_t> kept = reduce_colours(wanted, most - 1).colours;

  std::array<std::uint8_t, 256> number{};
  for (std::size_t n = 1; n < count.size(); ++n) {
    std::uint32_t best = 0;
    for (std::size_t k = 0; k < kept.size(); ++k) {
      const std::uint32_t distance = colour_distance15(kept[k], colour(n));
      if (k != 0 && distance >= best) continue;
      best = distance;
      number[n] = static_cast<std::uint8_t>(k + 1);
    }
  }
  for (std::size_t i = 0; i < file.size(); ++i)
    if (texel[i]) file[i] = number[file[i]];
  const std::size_t bytes = ((kept.size() + 1) * 2 + 15) / 16 * 16;
  file.resize(palette.start + bytes);
  std::fill(file.begin() + static_cast<std::ptrdiff_t>(palette.start), file.end(), std::uint8_t{0});
  const auto put16 = [&file](std::size_t at, std::size_t value) {
    file[at] = static_cast<std::uint8_t>(value);
    file[at + 1] = static_cast<std::uint8_t>(value >> 8);
  };
  put16(palette.start, first);
  for (std::size_t k = 0; k < kept.size(); ++k) put16(palette.start + 2 + k * 2, kept[k]);
  put16(palette.block + 0x30, bytes / 8);
  const std::size_t size = file.size() - palette.block;
  put16(palette.block + 4, size);
  put16(palette.block + 6, size >> 16);
  put16(8, file.size());
  put16(10, file.size() >> 16);
  return file;
}

}  // namespace bd::assets
