#include "nds/fine_textures.h"

#include <algorithm>
#include <utility>

namespace bd::nds {
namespace {

// The colour of a clear texel does not show.
std::uint32_t seen(std::uint32_t texel) { return texel >> 24 == 0 ? 0 : texel; }

bool same(const FineTextures::Texels& a, const FineTextures::Texels& b) {
  return std::equal(a.begin(), a.end(), b.begin(), b.end(), [](std::uint32_t x, std::uint32_t y) { return seen(x) == seen(y); });
}

}  // namespace

std::uint64_t FineTextures::hash(int width, int height, const Texels& texels) {
  std::uint64_t h = 0xCBF29CE484222325ull ^ (static_cast<std::uint64_t>(width) << 32 | static_cast<std::uint32_t>(height));
  for (const std::uint32_t t : texels) h = (h ^ seen(t)) * 0x100000001B3ull;
  return h;
}

FineTextures::Added FineTextures::add(int width, int height, Texels texels, std::shared_ptr<const Fine> fine) {
  if (texels.empty() || std::all_of(texels.begin(), texels.end(), [&](std::uint32_t t) { return seen(t) == seen(texels[0]); }))
    return Added::OneColour;
  const std::uint64_t key = hash(width, height, texels);
  const auto [first, last] = entries_.equal_range(key);
  for (auto it = first; it != last; ++it) {
    Entry& e = it->second;
    if (e.width != width || e.height != height || !same(e.texels, texels)) continue;
    if (e.fine != nullptr && e.fine->factor == fine->factor && *e.fine->pixels == *fine->pixels) return Added::Yes;
    e.fine = nullptr;
    return Added::Ambiguous;
  }
  entries_.emplace(key, Entry{width, height, std::move(texels), std::move(fine)});
  return Added::Yes;
}

std::shared_ptr<const FineTextures::Fine> FineTextures::find(int width, int height, const Texels& texels) const {
  if (entries_.empty()) return nullptr;
  const auto [first, last] = entries_.equal_range(hash(width, height, texels));
  for (auto it = first; it != last; ++it)
    if (it->second.width == width && it->second.height == height && same(it->second.texels, texels)) return it->second.fine;
  return nullptr;
}

}  // namespace bd::nds
