#include "assets/texture_paint.h"

#include <algorithm>
#include <array>
#include <limits>
#include <map>
#include <utility>

#include "assets/colour_reduction.h"
#include "nds/texture_formats.h"

namespace bd::assets {
namespace {

namespace formats = nds::texture_formats;

constexpr const char* kTwins =
    "its texels are shown with other colours elsewhere, so they keep to the colours it has, and the other pictures change with it";

// Numbers of colours in format 5's table have 14 bits, for two colours each.
constexpr std::size_t kMostBlockColours = std::size_t{0x4000} * 2;

std::uint32_t six(std::uint16_t colour) { return formats::six_bits_each(colour & 0x7FFFu); }

// Where the number of a texel's colour is, in formats 1 to 4 and 6.
struct NumberAt {
  std::size_t byte;
  unsigned shift, mask;
};
NumberAt number_at(const TextureSet::Texture& t, std::size_t pixel) {
  switch (t.format) {
    case 1: return {t.texels + pixel, 0, 0x1F};
    case 6: return {t.texels + pixel, 0, 0x07};
    case 2: return {t.texels + pixel / 4, static_cast<unsigned>(pixel % 4) * 2, 0x03};
    case 3: return {t.texels + pixel / 2, static_cast<unsigned>(pixel % 2) * 4, 0x0F};
    default: return {t.texels + pixel, 0, 0xFF};
  }
}

// A block of 4 by 4 texels of format 5. The table's upper two bits say how
// its colours are made; by them, how many it has of its own.
constexpr std::size_t kBlockColours[4] = {3, 2, 4, 2};

std::array<std::uint32_t, 4> block_colours(unsigned mode, const std::uint32_t* own) {
  switch (mode) {
    case 0: return {own[0], own[1], own[2], 0};
    case 1: return {own[0], own[1], formats::colour_between(own[0], own[1], 0, 1, 2), 0};
    case 2: return {own[0], own[1], own[2], own[3]};
    default: return {own[0], own[1], formats::colour_between(own[0], own[1], 0, 3, 8), formats::colour_between(own[0], own[1], 0, 5, 8)};
  }
}

struct WantedBlock {
  std::array<std::uint32_t, 16> colour{};  // Six bits a part,
  std::array<bool, 16> clear{};
  bool any_clear = false;
};

// How far a block with these colours is from what is wanted; stops at `most`.
std::uint64_t block_error(const WantedBlock& want, unsigned mode, const std::uint32_t* own, std::uint64_t most) {
  if (want.any_clear && mode >= 2) return std::numeric_limits<std::uint64_t>::max();
  const std::array<std::uint32_t, 4> has = block_colours(mode, own);
  const unsigned count = mode < 2 ? 3 : 4;
  std::uint64_t error = 0;
  for (std::size_t i = 0; i < 16 && error < most; ++i) {
    if (want.clear[i]) continue;
    std::uint32_t best = std::numeric_limits<std::uint32_t>::max();
    for (unsigned c = 0; c < count; ++c) best = std::min(best, colour_distance(want.colour[i], has[c]));
    error += best;
  }
  return error;
}

// A way to write a block: its mode, and colours of its own.
struct BlockWay {
  unsigned mode = 0;
  std::vector<std::uint16_t> colours;
  std::uint64_t error = std::numeric_limits<std::uint64_t>::max();
  std::size_t pairs() const { return (colours.size() + 1) / 2; }
};

// The best with two colours, the others made from them.
BlockWay way_with_two(const WantedBlock& want, const std::vector<WantedColour>& colours) {
  BlockWay best;
  best.mode = want.any_clear ? 1 : 3;
  const auto consider = [&](std::uint16_t a, std::uint16_t b) {
    const std::uint32_t own[2] = {six(a), six(b)};
    const std::uint64_t error = block_error(want, best.mode, own, best.error);
    if (error < best.error) {
      best.error = error;
      best.colours = {a, b};
    }
  };
  if (colours.empty()) consider(0, 0);
  for (std::size_t a = 0; a < colours.size(); ++a)
    for (std::size_t b = a; b < colours.size(); ++b) consider(colours[a].colour, colours[b].colour);
  return best;
}

// The best with a colour for each number.
BlockWay way_with_all(const WantedBlock& want, const std::vector<WantedColour>& colours) {
  BlockWay way;
  way.mode = want.any_clear ? 0 : 2;
  const ReducedColours reduced = reduce_colours(colours, kBlockColours[way.mode]);
  way.colours = reduced.colours;
  way.colours.resize(kBlockColours[way.mode], reduced.colours.empty() ? std::uint16_t{0} : reduced.colours[0]);
  std::array<std::uint32_t, 4> own{};
  for (std::size_t i = 0; i < way.colours.size(); ++i) own[i] = six(way.colours[i]);
  way.error = block_error(want, way.mode, own.data(), std::numeric_limits<std::uint64_t>::max());
  return way;
}

std::string counted(std::size_t n, const char* one, const char* many) { return std::to_string(n) + " " + (n == 1 ? one : many); }

}  // namespace

// What is wanted of each pixel, in the DS's five bits a part.
struct TexturePainter::Pixels {
  std::vector<bool> changed;  // Against the picture in the file as it came.
  std::vector<std::uint16_t> colour;
  std::vector<std::uint8_t> alpha;
};

// The colours of a palette from its start to the end of all the palettes.
struct TexturePainter::Slots {
  std::vector<std::uint16_t> colour;
  std::vector<bool> others;  // Used by other pictures of the file, or by who knows whom,
  std::vector<bool> own;     // and by the texels of this one that were not painted over.
};

Result<TexturePainter> TexturePainter::open(ByteSpan file, const UsedPalettes& used, Colours colours, bool can_grow) {
  auto set = TextureSet::parse(file);
  if (!set) return set.error();
  TexturePainter painter;
  painter.file_.assign(file.begin(), file.end());
  painter.original_ = std::move(set.value());
  painter.now_ = painter.original_;
  painter.pictures_ = named_pictures(painter.original_, used);
  painter.from_file_ = colours;
  painter.can_grow_ = can_grow && colours != Colours::CannotSet;
  return painter;
}

void TexturePainter::put_colour(std::size_t at, std::uint16_t colour) {
  file_[at] = static_cast<std::uint8_t>(colour);
  file_[at + 1] = static_cast<std::uint8_t>(colour >> 8);
}

bool TexturePainter::named_by_others(const NamedPicture& picture) const {
  return std::any_of(pictures_.begin(), pictures_.end(), [&](const NamedPicture& other) {
    return other.texture != picture.texture && other.palette == picture.palette;
  });
}

// Whether other pictures of the file have the same texels.
bool TexturePainter::has_twins(const NamedPicture& picture) const {
  const auto end = [](const TextureSet::Texture& t) {
    return t.texels + static_cast<std::size_t>(t.width) * static_cast<std::size_t>(t.height) * formats::kBits[t.format] / 8;
  };
  const TextureSet::Texture& mine = now_.textures()[picture.texture];
  return std::any_of(pictures_.begin(), pictures_.end(), [&](const NamedPicture& other) {
    if (other.name == picture.name) return false;
    const TextureSet::Texture& t = now_.textures()[other.texture];
    return t.texels < end(mine) && mine.texels < end(t);
  });
}

TexturePainter::Slots TexturePainter::slots_for(const NamedPicture& picture, const std::vector<bool>& changed) const {
  const std::vector<TextureSet::Palette>& palettes = now_.palettes();
  const TextureSet::Palette& mine = palettes[*picture.palette];
  Slots slots;
  for (std::size_t at = mine.start; at + 2 <= mine.end; at += 2) slots.colour.push_back(le16(file_, at) & 0x7FFF);
  slots.others.assign(slots.colour.size(), from_file_ == Colours::CannotSet);
  slots.own.assign(slots.colour.size(), false);
  const auto mark = [&](std::vector<bool>& in, std::size_t start, std::size_t number) {
    const std::size_t at = start + number * 2;
    if (at >= mine.start && at + 2 <= mine.end) in[(at - mine.start) / 2] = true;
  };
  std::vector<bool> known(palettes.size(), false);
  for (const NamedPicture& p : pictures_) {
    if (!p.palette) continue;
    known[*p.palette] = true;
    const TextureSet::Texture& t = now_.textures()[p.texture];
    const std::size_t start = palettes[*p.palette].start;
    const bool same = p.texture == picture.texture && p.palette == picture.palette;
    std::vector<bool>& in = same ? slots.own : slots.others;
    const std::size_t width = static_cast<std::size_t>(t.width), count = width * static_cast<std::size_t>(t.height);
    if (t.format == 5) {
      for (std::size_t block = 0; block < count / 16; ++block) {
        if (same) {
          bool painted = false;
          for (std::size_t i = 0; i < 16; ++i)
            painted = painted || changed[(block / (width / 4) * 4 + i / 4) * width + block % (width / 4) * 4 + i % 4];
          if (painted) continue;
        }
        const std::uint32_t entry = le16(file_, t.table + block * 2);
        for (std::size_t i = 0; i < kBlockColours[entry >> 14]; ++i) mark(in, start, (entry & 0x3FFF) * 2 + i);
      }
      continue;
    }
    std::array<bool, 256> numbers{};
    for (std::size_t i = 0; i < count; ++i) {
      if (same && changed[i]) continue;
      const NumberAt n = number_at(t, i);
      numbers[(file_[n.byte] >> n.shift) & n.mask] = true;
    }
    for (std::size_t n = 0; n < numbers.size(); ++n)
      if (numbers[n]) mark(in, start, n);
  }
  // A palette nothing here uses: up to where the next one starts.
  for (std::size_t p = 0; p < palettes.size(); ++p) {
    if (known[p]) continue;
    std::size_t end = palettes[p].end;
    for (const TextureSet::Palette& other : palettes)
      if (other.start > palettes[p].start) end = std::min(end, other.start);
    for (std::size_t at = palettes[p].start; at < end; at += 2) mark(slots.others, at, 0);
  }
  return slots;
}

// Room for that many more colours at the end of the file, where the palettes
// are; `palette`, when it is one of them, then starts there.
bool TexturePainter::grow(std::size_t palette, std::size_t colours) {
  const std::size_t bytes = (colours * 2 + 15) / 16 * 16;
  if (!can_grow_ || grown_ + bytes > kMostNewPaletteBytes || now_.palettes().empty()) return false;
  const std::size_t block = now_.palettes()[palette < now_.palettes().size() ? palette : 0].block;
  const std::size_t all = std::size_t{le16(file_, block + 0x30)} * 8, start = block + le32(file_, block + 0x38);
  // Palettes of all formats but the smallest start at a multiple of 16 bytes.
  const std::size_t fill = (16 - all % 16) % 16;
  if (start + all != file_.size() || block + le32(file_, block + 4) != file_.size() || (all + fill + bytes) / 8 > 0xFFFF) return false;
  std::vector<std::uint8_t> before = file_;
  file_.resize(file_.size() + fill + bytes, 0);
  const auto put32 = [this](std::size_t at, std::size_t value) {
    for (unsigned i = 0; i < 4; ++i) file_[at + i] = static_cast<std::uint8_t>(value >> (8 * i));
  };
  put32(8, file_.size());
  put32(block + 4, file_.size() - block);
  put_colour(block + 0x30, static_cast<std::uint16_t>((all + fill + bytes) / 8));
  if (palette < now_.palettes().size()) put_colour(now_.palettes()[palette].entry, static_cast<std::uint16_t>((all + fill) / 8));
  auto set = TextureSet::parse(file_);
  if (!set) {  // A damaged file, whose parts lie over each other.
    file_ = std::move(before);
    return false;
  }
  now_ = std::move(set.value());
  grown_ += fill + bytes;
  return true;
}

Result<Picture> TexturePainter::original(std::size_t number) const {
  if (number >= pictures_.size()) return Error{ErrorCode::InvalidArgument, "no such picture"};
  return original_.decode(pictures_[number].texture, pictures_[number].palette);
}

TexturePainter::Alphas TexturePainter::alphas(std::size_t number) const {
  const TextureSet::Texture& t = original_.textures()[pictures_[number].texture];
  if (t.format == 1 || t.format == 6) return Alphas::Many;
  return t.format == 5 || t.format == 7 || t.transparent_0 ? Alphas::ClearOrFull : Alphas::Full;
}

Result<std::string> TexturePainter::paint(std::size_t number, const Picture& painted) {
  if (number >= pictures_.size()) return Error{ErrorCode::InvalidArgument, "no such picture"};
  const NamedPicture& picture = pictures_[number];
  const TextureSet::Texture& t = original_.textures()[picture.texture];
  auto before = original_.decode(picture.texture, picture.palette);
  if (!before) return before.error();
  if (painted.width != t.width || painted.height != t.height)
    return Error{ErrorCode::Unsupported, "it is " + std::to_string(painted.width) + " x " + std::to_string(painted.height) +
                                             ", and the game's is " + std::to_string(t.width) + " x " + std::to_string(t.height) +
                                             ": a texture keeps its size"};
  const std::size_t count = before.value().rgba.size() / 4;
  if (painted.rgba.size() != count * 4) return Error{ErrorCode::InvalidArgument, "it has too few pixels"};

  const bool many_alphas = alphas(number) == Alphas::Many;
  const bool clear_known = alphas(number) != Alphas::Full;
  Pixels pixels;
  pixels.changed.resize(count);
  pixels.colour.resize(count);
  pixels.alpha.resize(count);
  bool any = false;
  std::size_t half_clear = 0, clear = 0;
  for (std::size_t i = 0; i < count; ++i) {
    // The upper five bits of eight: the nearest of what the DS has, and the
    // same again for a colour that came from it.
    const auto at = [i](const Picture& from, std::size_t part) { return static_cast<unsigned>(from.rgba[i * 4 + part] >> 3); };
    const auto colour = [&](const Picture& from) { return static_cast<std::uint16_t>(at(from, 0) | at(from, 1) << 5 | at(from, 2) << 10); };
    pixels.colour[i] = colour(painted);
    pixels.alpha[i] = static_cast<std::uint8_t>(at(painted, 3));
    const unsigned old = at(before.value(), 3);
    const bool same = pixels.alpha[i] == old && (old == 0 || pixels.colour[i] == colour(before.value()));
    pixels.changed[i] = !same;
    if (same) continue;
    any = true;
    if (many_alphas) continue;
    if (pixels.alpha[i] != 0 && pixels.alpha[i] != 31) ++half_clear;
    pixels.alpha[i] = pixels.alpha[i] >= 16 ? 31 : 0;
    if (pixels.alpha[i] == 0 && !clear_known) {
      ++clear;
      pixels.alpha[i] = 31;
    }
  }
  if (!any) return std::string();

  const std::vector<std::uint8_t> file_before = file_;
  const TextureSet set_before = now_;
  std::vector<std::string> notes;
  if (clear != 0) notes.push_back("the game draws this texture without clear parts, and " + counted(clear, "clear pixel is", "clear pixels are") + " drawn in the colour the file has for it");
  if (half_clear != 0) notes.push_back(counted(half_clear, "pixel is", "pixels are") + " half clear, and the texture has only clear and full");
  if (t.format == 7) {
    for (std::size_t i = 0; i < count; ++i)
      if (pixels.changed[i]) put_colour(t.texels + i * 2, static_cast<std::uint16_t>(pixels.colour[i] | (pixels.alpha[i] != 0 ? 0x8000 : 0)));
  } else {
    std::string note = t.format == 5 ? paint_blocks(picture, pixels) : paint_numbers(picture, pixels);
    if (!note.empty()) notes.push_back(std::move(note));
  }
  auto set = TextureSet::parse(file_);
  if (!set) {
    file_ = file_before;
    now_ = set_before;
    return Error{ErrorCode::Corrupt, "the parts of the game's file lie over each other"};
  }
  now_ = std::move(set.value());
  std::string text;
  for (const std::string& note : notes) text += (text.empty() ? "" : "; ") + note;
  return text;
}

std::string TexturePainter::paint_numbers(const NamedPicture& picture, const Pixels& pixels) {
  const TextureSet::Texture t = now_.textures()[picture.texture];
  const std::size_t count = pixels.colour.size();
  Slots slots = slots_for(picture, pixels.changed);
  std::size_t room = std::min<std::size_t>(formats::kColours[t.format], slots.colour.size());
  // Number 0 has no colour, or none that is known.
  const std::size_t first = t.transparent_0 || from_file_ != Colours::Own ? 1 : 0;
  const bool alone = !has_twins(picture);

  const auto number = [&](std::size_t i) {
    const NumberAt n = number_at(t, i);
    return static_cast<std::size_t>((file_[n.byte] >> n.shift) & n.mask);
  };
  // In formats 1 and 6 the alpha is in the bits above the number.
  const auto put = [&](std::size_t i, std::size_t value) {
    const NumberAt n = number_at(t, i);
    std::size_t rest = file_[n.byte] & ~(std::size_t{n.mask} << n.shift);
    if (t.format == 6) rest = std::size_t{pixels.alpha[i]} << 3;
    if (t.format == 1 && pixels.changed[i]) {
      std::size_t best = 0;
      const auto off = [&](std::size_t raw) { return std::abs(static_cast<int>(raw * 4 + raw / 2) - static_cast<int>(pixels.alpha[i])); };
      for (std::size_t raw = 1; raw < 8; ++raw)
        if (off(raw) < off(best)) best = raw;
      rest = best << 5;
    }
    file_[n.byte] = static_cast<std::uint8_t>(rest | value << n.shift);
  };
  const auto put_all = [&](const std::map<std::uint16_t, std::size_t>& numbers, bool changed_only) {
    for (std::size_t i = 0; i < count; ++i) {
      if (changed_only && !pixels.changed[i]) continue;
      if (!pixels.changed[i] && pixels.alpha[i] != 0 && number(i) < first) continue;  // It keeps the unknown colour.
      if (pixels.alpha[i] == 0) put(i, 0);
      else if (const auto it = numbers.find(pixels.colour[i]); it != numbers.end()) put(i, it->second);
    }
  };

  // Which colours are wanted: by what was painted, and by all.
  std::map<std::uint16_t, std::uint32_t> painted, all;
  for (std::size_t i = 0; i < count; ++i) {
    if (pixels.alpha[i] == 0) continue;
    if (pixels.changed[i]) ++painted[pixels.colour[i]];
    // A texel left alone that has the unknown colour keeps it.
    if (pixels.changed[i] || number(i) >= first) ++all[pixels.colour[i]];
  }

  const auto there = [&] {
    std::map<std::uint16_t, std::size_t> numbers;
    for (std::size_t n = first; n < room; ++n) numbers.emplace(slots.colour[n], n);
    return std::all_of(painted.begin(), painted.end(), [&](const auto& w) { return numbers.contains(w.first); })
               ? std::optional(numbers)
               : std::nullopt;
  };
  // Another colour for some numbers, the same for all texels of each.
  const auto recoloured = [&]() -> std::optional<std::map<std::size_t, std::uint16_t>> {
    std::map<std::size_t, std::uint16_t> to;
    std::array<bool, 256> kept{};
    const Picture was = std::move(now_.decode(picture.texture, picture.palette).value());
    for (std::size_t i = 0; i < count; ++i) {
      const std::size_t n = number(i);
      if (!pixels.changed[i]) {
        kept[n] = kept[n] || pixels.alpha[i] != 0;
        continue;
      }
      if (pixels.alpha[i] != was.rgba[i * 4 + 3] >> 3) return std::nullopt;
      if (pixels.alpha[i] == 0) continue;
      if (n < first || n >= room || slots.others[n] || to.emplace(n, pixels.colour[i]).first->second != pixels.colour[i]) return std::nullopt;
    }
    for (const auto& [n, colour] : to)
      if (kept[n]) return std::nullopt;
    return to;
  };

  if (alone) {
    if (const auto numbers = there()) {
      put_all(*numbers, true);
      return {};
    }
  }
  if (const auto to = recoloured()) {
    for (const auto& [n, colour] : *to) put_colour(now_.palettes()[*picture.palette].start + n * 2, colour);
    return {};
  }
  if (const auto numbers = there()) {
    put_all(*numbers, true);
    return alone ? std::string() : kTwins;
  }

  // Puts the colours in numbers that are free, and each texel to the nearest.
  const auto list = [](const std::map<std::uint16_t, std::uint32_t>& of) {
    std::vector<WantedColour> wanted;
    for (const auto& [colour, times] : of) wanted.push_back({colour, times});
    return wanted;
  };
  struct Plan {
    std::vector<std::size_t> kept, open;
    ReducedColours reduced;
  };
  const auto plan = [&](const std::map<std::uint16_t, std::uint32_t>& of, const auto& is_kept) {
    Plan p;
    std::vector<std::uint16_t> fixed;
    for (std::size_t n = first; n < room; ++n) {
      if (is_kept(n)) {
        p.kept.push_back(n);
        fixed.push_back(slots.colour[n]);
      } else {
        p.open.push_back(n);
      }
    }
    p.reduced = reduce_colours(list(of), p.open.size(), fixed);
    return p;
  };
  const auto carry_out = [&](const Plan& p, const std::map<std::uint16_t, std::uint32_t>& of, bool changed_only) {
    std::vector<std::size_t> in_use = p.kept;
    for (std::size_t i = 0; i < p.reduced.colours.size(); ++i) {
      const std::size_t n = p.open[i];
      in_use.push_back(n);
      slots.colour[n] = p.reduced.colours[i];
      put_colour(now_.palettes()[*picture.palette].start + n * 2, slots.colour[n]);
    }
    std::map<std::uint16_t, std::size_t> numbers;
    for (const auto& [colour, times] : of) {
      std::uint32_t best = std::numeric_limits<std::uint32_t>::max();
      for (const std::size_t n : in_use) {
        const std::uint32_t d = colour_distance15(slots.colour[n], colour);
        if (d < best) {
          best = d;
          numbers[colour] = n;
        }
      }
    }
    put_all(numbers, changed_only);
  };

  if (!alone) {
    // The texels go with several palettes: another colour in one would be in
    // the wrong place in the others.
    carry_out(plan(painted, [](std::size_t) { return true; }), painted, true);
    return kTwins;
  }
  Plan beside = plan(painted, [&](std::size_t n) { return slots.others[n] || slots.own[n]; });
  Plan anew = plan(all, [&](std::size_t n) { return slots.others[n]; });
  const bool whole = beside.reduced.error > anew.reduced.error;
  std::uint64_t error = std::min(beside.reduced.error, anew.reduced.error);
  const std::size_t most = formats::kColours[t.format];
  if (error != 0 && anew.open.size() < most - first && !named_by_others(picture)) {
    const ReducedColours own = reduce_colours(list(all), most - first);
    if (own.error < error && grow(*picture.palette, first + own.colours.size())) {
      put_colour(now_.palettes()[*picture.palette].start, slots.colour.empty() ? std::uint16_t{0} : slots.colour[0]);
      slots.colour.assign(first + own.colours.size(), 0);
      room = slots.colour.size();
      Plan p;
      for (std::size_t n = first; n < room; ++n) p.open.push_back(n);
      p.reduced = own;
      carry_out(p, all, false);
      return own.error == 0 ? std::string() : "it has " + std::to_string(all.size()) + " colours, reduced to the " + std::to_string(own.colours.size()) + " its format has";
    }
  }
  const std::size_t open = whole ? anew.open.size() : beside.open.size();
  carry_out(whole ? anew : beside, whole ? all : painted, !whole);
  if (error == 0) return {};
  const bool shared = std::find(slots.others.begin(), slots.others.begin() + static_cast<std::ptrdiff_t>(room), true) !=
                      slots.others.begin() + static_cast<std::ptrdiff_t>(room);
  if (from_file_ == Colours::CannotSet)
    return "the game draws it in a palette that it has for many models: the nearest of its colours were used";
  if (shared)
    return "its palette is used by other textures too, and has room for " + counted(open, "other colour", "other colours") + ": the nearest there are were used";
  return "it has " + std::to_string(all.size()) + " colours, reduced to the " + std::to_string(room - first) + " there is room for";
}

std::string TexturePainter::paint_blocks(const NamedPicture& picture, const Pixels& pixels) {
  const TextureSet::Texture t = now_.textures()[picture.texture];
  const std::size_t width = static_cast<std::size_t>(t.width), across = width / 4;
  const std::size_t blocks = pixels.colour.size() / 16;
  Slots slots = slots_for(picture, pixels.changed);
  const bool alone = !has_twins(picture);

  std::vector<std::uint32_t> colours;
  const auto take_colours = [&] {
    colours.clear();
    for (std::size_t i = 0; i < std::min(slots.colour.size(), kMostBlockColours); ++i) colours.push_back(six(slots.colour[i]));
  };
  take_colours();

  struct Block {
    std::size_t number = 0;
    WantedBlock want;
    std::vector<WantedColour> list;
    // The best with the colours that are there, and then the one taken.
    unsigned mode = 0;
    std::size_t base = 0;  // In pairs of colours.
    std::uint64_t error = std::numeric_limits<std::uint64_t>::max();
    BlockWay two, four;
    bool placed = false;
  };
  const auto search = [&](Block& b) {
    b.error = std::numeric_limits<std::uint64_t>::max();
    for (std::size_t base = 0; base * 2 < colours.size() && b.error != 0; ++base) {
      for (unsigned mode = 0; mode < 4; ++mode) {
        if (base * 2 + kBlockColours[mode] > colours.size()) continue;
        const std::uint64_t error = block_error(b.want, mode, &colours[base * 2], b.error);
        if (error >= b.error) continue;
        b.error = error;
        b.mode = mode;
        b.base = base;
      }
    }
  };

  std::vector<Block> painted;
  for (std::size_t n = 0; n < blocks; ++n) {
    Block b;
    b.number = n;
    bool changed = false;
    std::map<std::uint16_t, std::uint32_t> counts;
    for (std::size_t i = 0; i < 16; ++i) {
      const std::size_t at = (n / across * 4 + i / 4) * width + n % across * 4 + i % 4;
      changed = changed || pixels.changed[at];
      b.want.colour[i] = six(pixels.colour[at]);
      b.want.clear[i] = pixels.alpha[at] == 0;
      b.want.any_clear = b.want.any_clear || b.want.clear[i];
      if (!b.want.clear[i]) ++counts[pixels.colour[at]];
    }
    if (!changed) continue;
    for (const auto& [colour, count] : counts) b.list.push_back({colour, count});
    search(b);
    painted.push_back(std::move(b));
  }

  std::vector<bool> taken(slots.colour.size(), false);
  for (std::size_t i = 0; i < taken.size(); ++i) taken[i] = !alone || slots.others[i] || slots.own[i];
  std::size_t demand = 0;
  for (Block& b : painted) {
    if (b.list.empty()) {
      b.placed = true;  // All of it clear: it needs no colours.
    } else if (b.error == 0) {
      for (std::size_t i = 0; i < kBlockColours[b.mode]; ++i) taken[b.base * 2 + i] = true;
      b.placed = true;
    } else if (alone) {
      b.two = way_with_two(b.want, b.list);
      b.four = way_with_all(b.want, b.list);
      if (std::min(b.two.error, b.four.error) < b.error) {
        demand += b.four.error < b.two.error ? 2 : 1;
      } else {
        for (std::size_t i = 0; i < kBlockColours[b.mode]; ++i) taken[b.base * 2 + i] = true;
        b.placed = true;
      }
    }
  }
  const auto free_pair = [&](std::size_t pair) {
    return pair * 2 + 2 <= std::min(taken.size(), kMostBlockColours) && !taken[pair * 2] && !taken[pair * 2 + 1];
  };
  std::size_t free = 0;
  for (std::size_t pair = 0; pair * 2 < taken.size(); ++pair) free += free_pair(pair) ? 1 : 0;
  if (demand > free) {
    const std::size_t left = kMostNewPaletteBytes - std::min(grown_, kMostNewPaletteBytes);
    const std::size_t bytes = std::min((demand - free) * 4 + 4, left) / 16 * 16;
    if (bytes != 0 && grow(now_.palettes().size(), bytes / 2)) {
      const TextureSet::Palette& p = now_.palettes()[*picture.palette];
      slots.colour.resize((p.end - p.start) / 2, 0);
      taken.resize(slots.colour.size(), false);
      free = 0;
      for (std::size_t pair = 0; pair * 2 < taken.size(); ++pair) free += free_pair(pair) ? 1 : 0;
    }
  }

  // Colours for the blocks that gain most by them. Two blocks with the same
  // share them.
  std::map<std::vector<std::uint16_t>, std::size_t> bases;
  const auto place = [&](Block& b, const BlockWay& way) {
    auto it = bases.find(way.colours);
    if (it == bases.end()) {
      std::size_t pair = 0;
      const auto fits = [&] {
        for (std::size_t i = 0; i < way.pairs(); ++i)
          if (!free_pair(pair + i)) return false;
        return true;
      };
      while (pair * 2 < taken.size() && !fits()) ++pair;
      if (pair * 2 >= taken.size()) return;
      for (std::size_t i = 0; i < way.colours.size(); ++i) {
        slots.colour[pair * 2 + i] = way.colours[i];
        put_colour(now_.palettes()[*picture.palette].start + (pair * 2 + i) * 2, way.colours[i]);
      }
      for (std::size_t i = 0; i < way.pairs() * 2; ++i) taken[pair * 2 + i] = true;
      it = bases.emplace(way.colours, pair).first;
    }
    b.mode = way.mode;
    b.base = it->second;
    b.error = way.error;
    b.placed = true;
  };
  // With room for all, each gets the better of its two ways. Else always the
  // one that gains most, after what the others got: a colour can serve many.
  if (demand <= free) {
    for (Block& b : painted)
      if (!b.placed && std::min(b.two.error, b.four.error) < b.error) place(b, b.four.error < b.two.error ? b.four : b.two);
  } else {
    constexpr std::size_t kMostRounds = 1024;  // For the time it takes; textures this large are rare.
    for (std::size_t round = 0; round < kMostRounds; ++round) {
      Block* best = nullptr;
      const BlockWay* way = nullptr;
      double most = 0;
      for (Block& b : painted) {
        if (b.placed) continue;
        for (const BlockWay* w : {&b.two, &b.four}) {
          if (w->error >= b.error) continue;
          const double gain = static_cast<double>(b.error - w->error) / static_cast<double>(w->pairs());
          if (gain <= most) continue;
          best = &b;
          way = w;
          most = gain;
        }
      }
      if (best == nullptr) break;
      place(*best, *way);
      if (!best->placed) {
        if (way->pairs() == 1) break;  // Nothing is left.
        best->four.error = std::numeric_limits<std::uint64_t>::max();  // No two pairs side by side.
        continue;
      }
      take_colours();
      for (Block& b : painted) {
        if (b.placed) continue;
        for (std::size_t base = best->base; base < best->base + way->pairs(); ++base)
          for (unsigned mode = 0; mode < 4; ++mode)
            if (base * 2 + kBlockColours[mode] <= colours.size())
              b.error = std::min(b.error, block_error(b.want, mode, &colours[base * 2], b.error));
      }
    }
  }

  take_colours();
  std::size_t without = 0;
  for (Block& b : painted) {
    if (!b.placed) {
      search(b);
      if (b.error != 0) ++without;
      if (b.error == std::numeric_limits<std::uint64_t>::max()) continue;  // No palette to speak of.
    }
    const std::array<std::uint32_t, 4> has = [&] {
      std::array<std::uint32_t, 4> own{};
      for (std::size_t i = 0; i < kBlockColours[b.mode] && b.base * 2 + i < colours.size(); ++i) own[i] = colours[b.base * 2 + i];
      return block_colours(b.mode, own.data());
    }();
    const std::size_t entry = b.base | std::size_t{b.mode} << 14;
    put_colour(t.table + b.number * 2, static_cast<std::uint16_t>(entry));
    for (std::size_t line = 0; line < 4; ++line) {
      unsigned byte = 0;
      for (std::size_t x = 0; x < 4; ++x) {
        const std::size_t i = line * 4 + x;
        unsigned best = 3;
        if (!b.want.clear[i]) {
          best = 0;
          for (unsigned c = 1; c < (b.mode < 2 ? 3u : 4u); ++c)
            if (colour_distance(b.want.colour[i], has[c]) < colour_distance(b.want.colour[i], has[best])) best = c;
        }
        byte |= best << (2 * x);
      }
      file_[t.texels + b.number * 4 + line] = static_cast<std::uint8_t>(byte);
    }
  }
  if (!alone) return kTwins;
  if (without == 0) return {};
  return "there is no room for the colours of " + std::to_string(without) + " of its " + counted(painted.size(), "painted block", "painted blocks") +
         " of 4 by 4 pixels: the nearest there are were used";
}

}  // namespace bd::assets
