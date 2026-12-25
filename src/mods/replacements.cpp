#include "mods/replacements.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <fstream>
#include <functional>
#include <set>
#include <string_view>
#include <unordered_map>
#include <utility>

#include "assets/fine_picture.h"
#include "assets/model.h"
#include "assets/shared_palette.h"
#include "assets/texture_names.h"
#include "assets/texture_paint.h"
#include "assets/texture_set.h"
#include "gfx/png_reader.h"
#include "nds/fine_textures.h"
#include "rom/export_path.h"
#include "rom/file_format.h"
#include "rom/narc.h"
#include "rom/pack.h"

namespace bd::mods {
namespace {

// Files start on the cartridge's 512-byte blocks: the game reads whole ones.
constexpr std::uint64_t kBlock = 0x200;

std::uint64_t aligned(std::uint64_t address) { return (address + kBlock - 1) / kBlock * kBlock; }

std::string lower(std::string_view s) {
  std::string out(s);
  for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return out;
}

// The first address after the ROM's data where mods' files can go.
std::uint64_t free_space(const rom::Rom& rom) {
  const rom::NdsHeader& h = rom.header();
  std::uint64_t end = std::max<std::uint64_t>(h.used_rom_size, h.header_size);
  const auto after = [&end](std::uint64_t offset, std::uint64_t size) { end = std::max(end, offset + size); };
  after(h.arm9.rom_offset, h.arm9.size);
  after(h.arm7.rom_offset, h.arm7.size);
  for (const rom::TableRef& t : {h.fnt, h.fat, h.arm9_overlays, h.arm7_overlays}) after(t.offset, t.size);
  for (const rom::FileRange& f : rom.fs().ranges()) after(f.offset, f.size);
  // A signature of 136 bytes can follow the data.
  end = aligned(end + kBlock);
  // The rest of the chip is filled with one value, FF or 00. If it is not,
  // something is there: leave the whole image alone.
  const ByteSpan image = rom.bytes();
  if (end < image.size()) {
    const ByteSpan rest = image.subspan(static_cast<std::size_t>(end));
    const std::uint8_t fill = rest[0];
    if ((fill != 0xFF && fill != 0x00) || !std::all_of(rest.begin(), rest.end(), [fill](std::uint8_t b) { return b == fill; }))
      end = aligned(image.size());
  }
  return end;
}

bool read_whole(const ModFile& file, std::vector<std::uint8_t>& bytes) {
  std::ifstream in(file.file, std::ios::binary);
  if (!in) return false;
  bytes.resize(static_cast<std::size_t>(file.size));
  in.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
  // Exactly as long as it was when the mod was looked at.
  return in.gcount() == static_cast<std::streamsize>(bytes.size()) && in.peek() == std::ifstream::traits_type::eof();
}

// Whether a name looks like one `bdtool extract --code` gives the program.
bool is_program_name(const std::string& lower_path) {
  const std::string name = lower_path.substr(lower_path.rfind('/') + 1);
  return name.rfind("arm9", 0) == 0 || name.rfind("arm7", 0) == 0 || name.rfind("overlay", 0) == 0;
}

constexpr const char* kProgram =
    "it is part of the game's program, which mods cannot replace (the built game is made from the ROM's own)";

void put_le32(std::vector<std::uint8_t>& data, std::size_t offset, std::uint32_t value) {
  for (unsigned i = 0; i < 4; ++i) data[offset + i] = static_cast<std::uint8_t>(value >> (8 * i));
}

using Bytes = std::vector<std::uint8_t>;
using Layers = std::vector<rom::FileFormat>;

// "LZ40", "LZ40 in LZ40", "not compressed".
std::string text(const Layers& layers) {
  if (layers.empty()) return "not compressed";
  std::string list;
  for (auto it = layers.rbegin(); it != layers.rend(); ++it) list += (list.empty() ? "" : " in ") + std::string(rom::name(*it));
  return list;
}

// Compresses `bytes` in `count` of `layers`, the innermost first, and makes
// sure that each unpacks to what went in.
Result<Bytes> packed(Bytes bytes, const Layers& layers, std::size_t count) {
  while (count-- > 0) {
    Result<Bytes> smaller = rom::pack(layers[count], bytes);
    if (!smaller) return smaller;
    const Result<Bytes> back = rom::decompress(layers[count], smaller.value());
    if (!back || back.value() != bytes)
      return Error{ErrorCode::Corrupt, "it does not come out of its compression as it was"};
    bytes = std::move(smaller.value());
  }
  return bytes;
}

// More than a PNG file of the largest picture's size (assets/fine_picture.h) takes.
constexpr std::uint64_t kLargestPicture = 32ull * 1024 * 1024;

// The files whose palettes the characters share; their pictures are not drawn.
constexpr std::string_view kSharedPalettes = "flmodel/pltttest";

// What lies with a file, for its textures.
struct Beside {
  std::function<void(assets::UsedPalettes&)> find;
  bool can_grow = true;
  // Which of the file's colours the game takes from it.
  assets::TexturePainter::Colours colours = assets::TexturePainter::Colours::Own;
  std::optional<assets::UsedPalettes> found;
  const assets::UsedPalettes& palettes() {
    if (!found) find(found.emplace());
    return *found;
  }
};

// Adds what the models of a file, if it has any, use.
void add_models(assets::UsedPalettes& used, ByteSpan stored) {
  Bytes content;
  rom::compression_layers(stored, &content);
  const auto at = assets::find_3d_file(content);
  if (!at) return;
  if (const auto models = assets::read_models(ByteSpan(content).subspan(*at))) used.add(models.value());
}

Bytes unpacked_of(ByteSpan stored) {
  Bytes content;
  rom::compression_layers(stored, &content);
  return content;
}

// The member whose folder `bdtool export` calls `name`: its number, "0007".
std::optional<std::size_t> member_number(const std::string& name, std::size_t count) {
  if (name.size() < 4 || name.size() > 9 || !std::all_of(name.begin(), name.end(), [](char c) { return c >= '0' && c <= '9'; }))
    return std::nullopt;
  const std::size_t number = std::stoul(name);
  char text[24];
  std::snprintf(text, sizeof text, "%04zu", number);
  return number < count && name == text ? std::optional(number) : std::nullopt;
}

// A mod's file for something: `inside` is where in it, for a member of an
// archive ("0003.bin") or a texture ("stone.png"), and empty for the whole.
struct Edit {
  std::size_t mod;
  const ModFile* file;
  std::string inside;
};

// A picture finer than its texture, and where that is: the members of
// archives to go through in the ROM's file, and the numbers of the texture
// and its palette in the file there.
struct FinePlace {
  std::vector<std::size_t> members;
  std::size_t texture = 0;
  std::optional<std::size_t> palette;
  std::shared_ptr<const nds::FineTextures::Fine> fine;
};
// By their places in `used`.
using FinePlaces = std::map<std::size_t, FinePlace>;

std::string only_in_the_game_s_size(const Mod& mod, const std::string& path, const std::string& why) {
  return mod.name + ": " + path + " is shown in the game's size only: " + why;
}

// Makes the game's files anew from its own and the mods'.
class Composer {
 public:
  Composer(const rom::Rom& rom, const std::vector<Mod>& mods, std::vector<std::string>& problems, std::vector<Used>& used,
           FinePlaces& fine, std::uint64_t fine_room)
      : rom_(rom), mods_(mods), problems_(problems), used_(used), fine_(fine), fine_room_(fine_room) {}

  // Only the first `count` files used stay so.
  void take_back(std::size_t count) {
    used_.resize(count);
    const auto first = fine_.lower_bound(count);
    for (auto it = first; it != fine_.end(); ++it) fine_room_ += it->second.fine->pixels->size() * 4;
    fine_.erase(first, fine_.end());
  }

  // `original`, called `path`, with `edits`, which are in the mods' order.
  // Nothing when none of them can be used.
  std::optional<Bytes> compose(ByteSpan original, std::vector<Edit> edits, const std::string& path, Beside& beside, int depth = 0) {
    // What a mod has for parts of a file goes into its own whole one.
    std::stable_sort(edits.begin(), edits.end(), [](const Edit& a, const Edit& b) {
      return a.mod != b.mod ? a.mod < b.mod : a.inside.empty() && !b.inside.empty();
    });
    // The last whole file that can be used is what the later mods' members
    // go into. What came before it is replaced with it.
    std::optional<Bytes> whole;
    for (std::size_t i = edits.size(); i-- > 0 && !whole;) {
      if (!edits[i].inside.empty()) continue;
      Used u;
      whole = whole_file(original, edits[i], u);
      if (!whole) {
        edits.erase(edits.begin() + static_cast<std::ptrdiff_t>(i));
        continue;
      }
      u.path = path;
      u.mod = edits[i].mod;
      for (std::size_t earlier = 0; earlier < i; ++earlier)
        if (u.not_used.empty() || u.not_used.back() != edits[earlier].mod) u.not_used.push_back(edits[earlier].mod);
      used_.push_back(std::move(u));
      edits.erase(edits.begin(), edits.begin() + static_cast<std::ptrdiff_t>(i) + 1);
    }
    if (edits.empty()) return whole;
    const std::size_t uses = used_.size();
    std::optional<Bytes> made = with_parts(whole ? ByteSpan(*whole) : original, edits, path, beside, depth);
    if (made) return made;
    take_back(uses);
    return whole;
  }

 private:
  void not_used(const Edit& edit, const std::string& why) {
    add_problem(problems_, mods_[edit.mod].name + ": " + edit.file->path + " is not used: " + why);
  }

  // The mod's file as the game reads it: compressed as the game's own is.
  std::optional<Bytes> whole_file(ByteSpan original, const Edit& edit, Used& u) {
    Bytes bytes;
    if (!read_whole(*edit.file, bytes)) {
      not_used(edit, "it cannot be read");
      return std::nullopt;
    }
    u.size = bytes.size();
    u.original_size = original.size();
    const Layers was = rom::compression_layers(original);
    Bytes content;
    bool ended = true;
    const Layers is = rom::compression_layers(bytes, &content, &ended);
    if (!ended) {
      // The game would read on past the end.
      Result<Bytes> anew = packed(std::move(content), is, is.size());
      if (!anew) {
        not_used(edit, "it lacks the mark for the end of LZ40, and cannot be compressed anew: " + anew.error().message);
        return std::nullopt;
      }
      bytes = std::move(anew.value());
      u.compressed = text(is);
    }
    if (is == was) return bytes;
    // A file with the inner layers of the game's own, or none, lacks the
    // outer ones. LZ10 and LZ11 inside another layer are left alone: in this
    // game they are not known to be compression at all, rather than data
    // that looks like it.
    const std::size_t missing = was.size() > is.size() ? was.size() - is.size() : 0;
    bool certain = missing != 0 && std::equal(is.begin(), is.end(), was.begin() + static_cast<std::ptrdiff_t>(missing));
    for (std::size_t i = 1; i < missing; ++i) certain = certain && was[i] == rom::FileFormat::Lz40;
    if (!certain) {
      add_problem(problems_, mods_[edit.mod].name + ": " + edit.file->path + " is " + text(is) +
                                 " and the game's own is " + text(was) + ": the game may not be able to read it");
      return bytes;
    }
    Result<Bytes> smaller = packed(std::move(bytes), was, missing);
    if (!smaller) {
      not_used(edit, "it cannot be compressed as the game's own is: " + smaller.error().message);
      return std::nullopt;
    }
    u.compressed = text(Layers(was.begin(), was.begin() + static_cast<std::ptrdiff_t>(missing)));
    return std::move(smaller.value());
  }

  std::optional<Bytes> with_parts(ByteSpan stored, const std::vector<Edit>& edits, const std::string& path, Beside& beside, int depth) {
    const auto none = [&](const std::string& why) {
      for (const Edit& e : edits) not_used(e, why);
      return std::nullopt;
    };
    Bytes unpacked;
    const Layers layers = rom::compression_layers(stored, &unpacked);
    std::optional<Bytes> made;
    if (unpacked.size() >= 4 && std::equal(unpacked.begin(), unpacked.begin() + 4, "NARC")) {
      if (depth >= kDeepestArchive) return none("it lies in too many archives");
      const Result<rom::Narc> archive = rom::Narc::parse(unpacked);
      if (!archive) return none(path + ": " + archive.error().message);
      made = with_members(unpacked, archive.value(), edits, path, depth);
    } else if (const auto at = assets::find_3d_file(unpacked)) {
      made = with_textures(unpacked, *at, edits, path, beside);
    } else {
      return none(path + " is neither an archive nor a file with textures");
    }
    if (!made) return std::nullopt;
    Result<Bytes> result = packed(std::move(*made), layers, layers.size());
    if (!result) {
      add_problem(problems_, path + " is left without the mods' parts of it: " + result.error().message);
      return std::nullopt;
    }
    return std::move(result.value());
  }

  // The texture file at `at` of `content`, with pictures of mods in it.
  std::optional<Bytes> with_textures(const Bytes& content, std::size_t at, const std::vector<Edit>& edits, const std::string& path,
                                     Beside& beside) {
    const auto none = [&](const std::string& why) {
      for (const Edit& e : edits) not_used(e, why);
      return std::nullopt;
    };
    if (path.starts_with(kSharedPalettes))
      return none("the game takes only the palette from " + path + ", for many characters: replace the file as a whole");
    // A model behind a table, which may say how long it is, keeps its size.
    auto painter = assets::TexturePainter::open(ByteSpan(content).subspan(at), beside.palettes(), beside.colours,
                                               at == 0 && beside.can_grow);
    if (!painter) return none(path + ": " + painter.error().message);

    // By picture, the mods that have it.
    std::map<std::size_t, std::vector<const Edit*>> wanted;
    const std::vector<assets::NamedPicture>& pictures = painter.value().pictures();
    for (const Edit& e : edits) {
      std::string why = "the game's file has no such texture";
      std::size_t found = pictures.size();
      for (std::size_t i = 0; i < pictures.size(); ++i) {
        if (pictures[i].name + ".png" == e.inside) found = i;
        else if (lower(pictures[i].name + ".png") == lower(e.inside)) why = "the texture is " + pictures[i].name + ".png, and capitals must match";
      }
      if (found == pictures.size()) not_used(e, why);
      else wanted[found].push_back(&e);
    }
    bool any = false;
    for (auto& [picture, list] : wanted) {
      while (!list.empty()) {
        const Edit& e = *list.back();
        list.pop_back();
        Bytes file;
        if (e.file->size > kLargestPicture) {
          not_used(e, "it is too large for a texture");
          continue;
        }
        if (!read_whole(*e.file, file)) {
          not_used(e, "it cannot be read");
          continue;
        }
        auto png = gfx::read_png(file, assets::kMostFineSide);
        const auto original = painter.value().original(picture);
        if (!png || !original) {
          not_used(e, (png ? original.error() : png.error()).message);
          continue;
        }
        const assets::Picture painted{png.value().width, png.value().height, std::move(png.value().rgba)};
        const int times = assets::times_finer(painted, original.value());
        if (times == 0) {
          not_used(e, wrong_size(painted, original.value()));
          continue;
        }
        auto note = painter.value().paint(picture, times == 1 ? painted : assets::averaged(painted, times, original.value()));
        if (!note) {
          not_used(e, note.error().message);
          continue;
        }
        Used u;
        u.times_finer = times;
        if (times > 1 && painted.rgba.size() > fine_room_) {
          add_problem(problems_, only_in_the_game_s_size(mods_[e.mod], path + "/" + e.inside,
                                                         "the finer pictures of all mods take too much memory together"));
          u.times_finer = 1;
        } else if (times > 1) {
          fine_room_ -= painted.rgba.size();
          auto fine = fine_of(painted, times, painter.value().alphas(picture));
          fine_[used_.size()] = {inside_, pictures[picture].texture, pictures[picture].palette, std::move(fine)};
        }
        u.path = path + "/" + e.inside;
        u.mod = e.mod;
        u.size = file.size();
        u.texture = true;
        u.note = std::move(note.value());
        for (const Edit* earlier : list)
          if (u.not_used.empty() || u.not_used.back() != earlier->mod) u.not_used.push_back(earlier->mod);
        used_.push_back(std::move(u));
        any = true;
        break;
      }
    }
    if (!any) return std::nullopt;
    Bytes made(content.begin(), content.begin() + static_cast<std::ptrdiff_t>(at));
    made.insert(made.end(), painter.value().file().begin(), painter.value().file().end());
    return made;
  }

  static std::string wrong_size(const assets::Picture& picture, const assets::Picture& original) {
    const auto size = [](int width, int height) { return std::to_string(width) + " x " + std::to_string(height); };
    std::string why = "it is " + size(picture.width, picture.height) + ", and the game's is " + size(original.width, original.height);
    int most = assets::kMostTimesFiner;
    while (most > 1 && std::max(original.width, original.height) * most > assets::kMostFineSide) --most;
    return why + ": a picture has that size, or " + (most > 2 ? "2 to " + std::to_string(most) : std::string("2")) +
           " times as many pixels both ways (" + size(original.width * 2, original.height * 2) +
           (most > 2 ? " to " + size(original.width * most, original.height * most) : std::string()) + ")";
  }

  // `painted` as the graphics hardware shows it. A texture without alphas of
  // its own is drawn or not at each pixel, and one without clear parts is
  // drawn at all.
  static std::shared_ptr<const nds::FineTextures::Fine> fine_of(const assets::Picture& painted, int times,
                                                                assets::TexturePainter::Alphas alphas) {
    using Alphas = assets::TexturePainter::Alphas;
    nds::FineTextures::Fine fine;
    fine.factor = times;
    fine.own_alpha = alphas == Alphas::Many;
    fine.whole = true;
    std::vector<std::uint32_t> pixels(painted.rgba.size() / 4);
    for (std::size_t i = 0; i < pixels.size(); ++i) {
      std::uint32_t p = le32(painted.rgba, i * 4);
      if (alphas != Alphas::Many) p = (p & 0xFFFFFFu) | (alphas == Alphas::Full || p >> 24 >= 128 ? 0xFF000000u : 0u);
      fine.whole = fine.whole && p >> 24 == 0xFF;
      pixels[i] = p;
    }
    fine.pixels = std::make_shared<const std::vector<std::uint32_t>>(std::move(pixels));
    return std::make_shared<const nds::FineTextures::Fine>(std::move(fine));
  }

  std::optional<Bytes> with_members(const Bytes& unpacked, const rom::Narc& archive, const std::vector<Edit>& edits,
                                    const std::string& path, int depth) {
    const std::vector<std::string> names = rom::member_paths(archive);
    std::unordered_map<std::string, std::size_t> by_name;
    for (std::size_t i = 0; i < names.size(); ++i) by_name.emplace(names[i], i);
    std::map<std::size_t, std::vector<Edit>> wanted;
    for (const Edit& e : edits) {
      // The member it names, or one that is an archive and has it inside.
      std::size_t end = 0;
      auto found = by_name.end();
      while (found == by_name.end() && end != std::string::npos) {
        end = e.inside.find('/', end == 0 ? 0 : end + 1);
        found = by_name.find(e.inside.substr(0, end));
      }
      std::optional<std::size_t> member;
      if (found != by_name.end()) {
        member = found->second;
      } else if (end = e.inside.find('/'); end != std::string::npos) {
        member = member_number(e.inside.substr(0, end), names.size());
      }
      if (!member) {
        std::string why = "the game's archive has no such member";
        for (const std::string& name : names)
          if (lower(name) == lower(e.inside)) why = "the member is " + name + ", and capitals must match";
        not_used(e, why);
        continue;
      }
      wanted[*member].push_back({e.mod, e.file, end == std::string::npos ? "" : e.inside.substr(end + 1)});
    }

    Beside beside;
    beside.find = [&archive](assets::UsedPalettes& used) {
      for (std::size_t i = 0; i < archive.file_count(); ++i) add_models(used, archive.file(i));
    };
    // A character drawn in a palette that it shares with others. Colours it
    // does not have take turning on the one in the character's own file.
    // The game has little room for those: none grows here.
    const auto description = by_name.find(std::string(assets::kDescriptionName));
    std::optional<Bytes> own_palette;
    std::optional<unsigned> shared;
    beside.can_grow = description == by_name.end();
    if (description != by_name.end() && !wanted.contains(description->second)) {
      const Bytes content = unpacked_of(archive.file(description->second));
      shared = assets::shared_palette(content);
      if (shared) {
        own_palette = assets::with_own_palette(content);
        beside.colours = own_palette ? assets::TexturePainter::Colours::ButFirst : assets::TexturePainter::Colours::CannotSet;
      }
    }

    std::map<std::size_t, Bytes> made;
    std::map<std::size_t, ByteSpan> members;
    bool other_colours = false;
    std::size_t coloured = 0;  // Which of `used_` brought them.
    for (auto& [index, list] : wanted) {
      const std::string member_path = path + "/" + names[index];
      const bool painted = std::none_of(list.begin(), list.end(), [](const Edit& e) { return e.inside.empty(); });
      inside_.push_back(index);
      auto bytes = compose(archive.file(index), std::move(list), member_path, beside, depth + 1);
      inside_.pop_back();
      if (!bytes) continue;
      if (Bytes content = unpacked_of(*bytes); shared && assets::palettes_differ(unpacked_of(archive.file(index)), content)) {
        other_colours = true;
        coloured = used_.size() - 1;
        if (!own_palette)
          add_problem(problems_, member_path + " has other colours, but the game draws this character in a palette that it has for many");
        // A whole file of a mod's stays as it is.
        auto small = painted ? assets::with_small_palette(content, first_shared_colour(*shared), assets::kMostOwnColours) : std::nullopt;
        if (small) {
          const Layers layers = rom::compression_layers(*bytes);
          if (auto stored = packed(std::move(*small), layers, layers.size())) bytes = std::move(stored.value());
        }
      }
      members.emplace(index, made.emplace(index, std::move(*bytes)).first->second);
    }
    if (members.empty()) return std::nullopt;
    if (other_colours && own_palette) {
      const Layers layers = rom::compression_layers(archive.file(description->second));
      Result<Bytes> stored = packed(std::move(*own_palette), layers, layers.size());
      if (stored) {
        members.emplace(description->second, made.emplace(description->second, std::move(stored.value())).first->second);
        std::string& note = used_[coloured].note;
        note += (note.empty() ? "" : "; ") + std::string("the character has a palette of its own now, in place of a shared one");
      } else {
        add_problem(problems_, path + ": the character cannot get a palette of its own: " + stored.error().message);
      }
    }
    Result<Bytes> result = rom::narc_with(unpacked, members, kLargestFile);
    if (!result) {
      add_problem(problems_, path + " is left without the mods' members: " + result.error().message);
      return std::nullopt;
    }
    return std::move(result.value());
  }

  // The first colour of the palette of that number that the characters share.
  std::uint16_t first_shared_colour(unsigned number) const {
    const rom::NamedFile* file = rom_.fs().find(std::string(kSharedPalettes) + std::to_string(number) + ".nsbtx");
    const auto stored = file != nullptr ? rom_.file(file->file_id) : Result<ByteSpan>(Error{ErrorCode::NotFound, {}});
    if (!stored) return 0;
    const Bytes content = unpacked_of(stored.value());
    const auto set = assets::TextureSet::parse(content);
    if (!set || set.value().palettes().empty()) return 0;
    const assets::TextureSet::Palette& palette = set.value().palettes()[0];
    return palette.start + 2 <= palette.end ? le16(content, palette.start) : std::uint16_t{0};
  }

  const rom::Rom& rom_;
  const std::vector<Mod>& mods_;
  std::vector<std::string>& problems_;
  std::vector<Used>& used_;
  FinePlaces& fine_;
  std::uint64_t fine_room_;  // The bytes left for them.
  std::vector<std::size_t> inside_;  // The archives' members being made.
};

// The files made, each unpacked and gone into as far as the last question
// asked: pictures come one after another for the same.
class Unpacked {
 public:
  // The content of the member `members` of `stored`, which is the ROM's file
  // `file_id`; nothing if there is none.
  const Bytes* at(std::uint16_t file_id, ByteSpan stored, const std::vector<std::size_t>& members) {
    if (levels_.empty() || file_id != file_id_) {
      file_id_ = file_id;
      levels_.clear();
      levels_.push_back({0, unpacked_of(stored)});
    }
    std::size_t same = 0;
    while (same < members.size() && same + 1 < levels_.size() && levels_[same + 1].member == members[same]) ++same;
    levels_.resize(same + 1);
    for (; same < members.size(); ++same) {
      auto inner = member(levels_.back().content, members[same]);
      if (!inner) return nullptr;
      levels_.push_back({members[same], std::move(*inner)});
    }
    return &levels_.back().content;
  }
  // The description of the character that file is of, if it is of one.
  std::optional<Bytes> description() const {
    if (levels_.size() < 2) return std::nullopt;
    const Bytes& archive = levels_[levels_.size() - 2].content;
    const auto narc = rom::Narc::parse(archive);
    if (!narc) return std::nullopt;
    const std::vector<std::string> names = rom::member_paths(narc.value());
    const auto it = std::find(names.begin(), names.end(), assets::kDescriptionName);
    if (it == names.end()) return std::nullopt;
    return unpacked_of(narc.value().file(static_cast<std::size_t>(it - names.begin())));
  }

 private:
  struct Level {
    std::size_t member;
    Bytes content;
  };
  static std::optional<Bytes> member(const Bytes& archive, std::size_t index) {
    const auto narc = rom::Narc::parse(archive);
    if (!narc || index >= narc.value().file_count()) return std::nullopt;
    return unpacked_of(narc.value().file(index));
  }
  std::uint16_t file_id_ = 0;
  std::vector<Level> levels_;
};

}  // namespace

std::string Used::text(const std::string& mod_name) const {
  std::string line = path + ": ";
  if (texture) line += "the picture of " + mod_name;
  else line += std::to_string(size) + " bytes from " + mod_name + " in place of " + std::to_string(original_size);
  if (!compressed.empty()) line += "; compressed as the game's own is (" + compressed + ")";
  if (times_finer > 1) line += ", " + std::to_string(times_finer) + " times as fine";
  if (!note.empty()) line += "; " + note;
  return line;
}

Replacements::Replacements(const rom::Rom& rom, const std::vector<Mod>& mods, std::uint64_t room, std::uint64_t fine_room) {
  if (std::all_of(mods.begin(), mods.end(), [](const Mod& m) { return m.files.empty(); })) return;

  // The game's files, by the paths `bdtool extract` gives them.
  std::unordered_map<std::string, const rom::NamedFile*> by_path;
  std::unordered_map<std::string, std::string> by_lower_path;
  for (const rom::NamedFile& f : rom.fs().named_files()) {
    const auto path = rom::to_export_path(f.path);
    if (!path) continue;
    const std::string text = path->generic_string();
    by_path.emplace(text, &f);
    by_lower_path.emplace(lower(text), text);
  }
  std::set<std::uint16_t> program;
  for (const rom::Overlay& o : rom.arm9_overlays()) program.insert(o.file_id);
  for (const rom::Overlay& o : rom.arm7_overlays()) program.insert(o.file_id);

  // Who has a file for which of them, in the mods' order.
  struct Wanted {
    const rom::NamedFile* original;
    std::vector<Edit> edits;
  };
  std::map<std::uint16_t, Wanted> wanted;
  for (std::size_t m = 0; m < mods.size(); ++m) {
    std::vector<std::string> refused;
    for (const ModFile& file : mods[m].files) {
      const auto refuse = [&](const std::string& why) {
        add_problem(refused, mods[m].name + ": " + file.path + " is not used: " + why);
      };
      // The game's file of that path, or an archive that the path goes into.
      auto found = by_path.find(file.path);
      std::string inside;
      for (std::size_t at = file.path.find('/'); found == by_path.end() && at != std::string::npos;
           at = file.path.find('/', at + 1)) {
        found = by_path.find(file.path.substr(0, at));
        if (found != by_path.end()) inside = file.path.substr(at + 1);
      }
      if (found == by_path.end()) {
        const std::string small = lower(file.path);
        auto near = by_lower_path.find(small);
        for (std::size_t at = small.find('/'); near == by_lower_path.end() && at != std::string::npos;
             at = small.find('/', at + 1))
          near = by_lower_path.find(small.substr(0, at));
        if (near != by_lower_path.end())
          refuse("the game's file is " + near->second + ", and capitals must match");
        else if (is_program_name(small))
          refuse(kProgram);
        else
          refuse("the game has no such file");
      } else if (program.count(found->second->file_id) != 0) {
        refuse(kProgram);
      } else if (file.size == 0) {
        refuse("it is empty");
      } else if (file.size > kLargestFile) {
        refuse("it is larger than " + std::to_string(kLargestFile / (1024 * 1024)) + " MiB");
      } else {
        Wanted& w = wanted[found->second->file_id];
        w.original = found->second;
        w.edits.push_back(Edit{m, &file, inside});
      }
    }
    problems_.insert(problems_.end(), refused.begin(), refused.end());
  }
  if (wanted.empty()) return;

  const ByteSpan image = rom.bytes();
  const rom::TableRef table = rom.header().fat;
  table_address_ = table.offset;
  const ByteSpan original_table = image.subspan(table.offset, table.size);
  table_.assign(original_table.begin(), original_table.end());

  std::uint64_t address = free_space(rom);
  std::vector<std::string> problems;
  FinePlaces fine_places;
  std::map<std::size_t, std::uint16_t> fine_files;  // The ROM's file each of those is in.
  Composer composer(rom, mods, problems, used_, fine_places, fine_room);
  // By the ROM's folders, what lies in them.
  std::map<std::string, Beside> folders;
  const auto folder_of = [](const std::string& path) {
    const std::size_t slash = path.rfind('/');
    return slash == std::string::npos ? std::string() : path.substr(0, slash);
  };
  for (auto& [id, w] : wanted) {
    const ByteSpan original = rom.file(id).value();
    const std::size_t uses = used_.size();
    const std::string folder = folder_of(w.original->path);
    Beside& beside = folders[folder];
    if (!beside.find) {
      beside.find = [&rom, &folder_of, folder](assets::UsedPalettes& used) {
        for (const rom::NamedFile& f : rom.fs().named_files())
          if (folder_of(f.path) == folder)
            if (const auto file = rom.file(f.file_id)) add_models(used, file.value());
      };
    }
    std::optional<Bytes> bytes = composer.compose(original, std::move(w.edits), w.original->path, beside);
    if (!bytes) continue;
    if (address + bytes->size() > room) {
      add_problem(problems, w.original->path + " stays as it is: there is no room left on the cartridge for the mods' file");
      composer.take_back(uses);
      continue;
    }
    for (auto it = fine_places.lower_bound(uses); it != fine_places.end(); ++it) fine_files[it->first] = id;
    Replaced r;
    r.path = w.original->path;
    r.file_id = id;
    r.address = static_cast<std::uint32_t>(address);
    r.size = static_cast<std::uint32_t>(bytes->size());
    r.original_size = static_cast<std::uint32_t>(original.size());
    put_le32(table_, std::size_t{id} * 8, r.address);
    put_le32(table_, std::size_t{id} * 8 + 4, r.address + r.size);
    address = aligned(address + bytes->size());
    replaced_.push_back(std::move(r));
    files_.push_back(std::move(*bytes));
  }

  // What the game will have of the textures with finer pictures, now that
  // all files are as it reads them: their texels in the palette it draws
  // them with, which for most characters is one of those they share.
  std::map<unsigned, Bytes> shared_palettes;
  const auto shared_colours = [&](unsigned number) -> const Bytes& {
    const auto [it, first] = shared_palettes.try_emplace(number);
    if (!first) return it->second;
    const rom::NamedFile* f = rom.fs().find(std::string(kSharedPalettes) + std::to_string(number) + ".nsbtx");
    if (f == nullptr) return it->second;
    std::optional<ByteSpan> stored = file(f->file_id);
    if (const auto own = rom.file(f->file_id); !stored && own) stored = own.value();
    if (!stored) return it->second;
    const Bytes content = unpacked_of(*stored);
    const auto set = assets::TextureSet::parse(content);
    if (!set || set.value().palettes().empty()) return it->second;
    const assets::TextureSet::Palette& palette = set.value().palettes()[0];
    it->second.assign(content.begin() + static_cast<std::ptrdiff_t>(palette.start), content.begin() + static_cast<std::ptrdiff_t>(palette.end));
    return it->second;
  };
  auto fine = std::make_shared<nds::FineTextures>();
  Unpacked made;
  for (auto& [index, place] : fine_places) {
    Used& u = used_[index];
    const auto in_the_game_s_size = [&](const std::string& why) {
      add_problem(problems, only_in_the_game_s_size(mods[u.mod], u.path, why));
      u.times_finer = 1;
    };
    const std::uint16_t id = fine_files.at(index);
    const Bytes* content = made.at(id, *file(id), place.members);
    const auto at = content != nullptr ? assets::find_3d_file(*content) : std::nullopt;
    if (!at) continue;
    Bytes textures(content->begin() + static_cast<std::ptrdiff_t>(*at), content->end());
    auto set = assets::TextureSet::parse(textures);
    if (const auto description = made.description(); set && description && place.palette && *place.palette < set.value().palettes().size()) {
      if (const auto number = assets::shared_palette(*description)) {
        const Bytes& colours = shared_colours(*number);
        const assets::TextureSet::Palette& own = set.value().palettes()[*place.palette];
        std::copy_n(colours.begin(), std::min(colours.size(), own.end - own.start), textures.begin() + static_cast<std::ptrdiff_t>(own.start));
        set = assets::TextureSet::parse(textures);
      }
    }
    if (!set) continue;
    const auto decoded = set.value().decode(place.texture, place.palette);
    if (!decoded) continue;
    std::vector<std::uint32_t> texels(decoded.value().rgba.size() / 4);
    for (std::size_t i = 0; i < texels.size(); ++i) texels[i] = le32(decoded.value().rgba, i * 4);
    switch (fine->add(decoded.value().width, decoded.value().height, std::move(texels), place.fine)) {
      case nds::FineTextures::Added::Yes: break;
      case nds::FineTextures::Added::OneColour:
        in_the_game_s_size("in that size it is all of one colour, as other textures are too, and cannot be told from them");
        break;
      case nds::FineTextures::Added::Ambiguous:
        in_the_game_s_size("in that size it is the same as another finer picture, and the two cannot be told apart (neither is shown)");
        break;
    }
  }
  if (fine->size() != 0) fine_ = std::move(fine);
  problems_.insert(problems_.end(), problems.begin(), problems.end());
}

std::vector<rom::ImagePatch> Replacements::patches() const {
  std::vector<rom::ImagePatch> list;
  if (replaced_.empty()) return list;
  list.push_back({table_address_, table_});
  for (std::size_t i = 0; i < replaced_.size(); ++i) list.push_back({replaced_[i].address, files_[i]});
  return list;
}

std::optional<ByteSpan> Replacements::file(std::uint16_t file_id) const {
  const auto it = std::lower_bound(replaced_.begin(), replaced_.end(), file_id,
                                   [](const Replaced& r, std::uint16_t id) { return r.file_id < id; });
  if (it == replaced_.end() || it->file_id != file_id) return std::nullopt;
  return ByteSpan(files_[static_cast<std::size_t>(it - replaced_.begin())]);
}

}  // namespace bd::mods
