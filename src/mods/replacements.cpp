#include "mods/replacements.h"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <set>
#include <string_view>
#include <unordered_map>
#include <utility>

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

// A mod's file for something: `inside` is where in it, for a member of an
// archive ("0003.bin"), and empty for the whole.
struct Edit {
  std::size_t mod;
  const ModFile* file;
  std::string inside;
};

// Makes the game's files anew from its own and the mods'.
class Composer {
 public:
  Composer(const std::vector<Mod>& mods, std::vector<std::string>& problems, std::vector<Used>& used)
      : mods_(mods), problems_(problems), used_(used) {}

  // `original`, called `path`, with `edits`, which are in the mods' order.
  // Nothing when none of them can be used.
  std::optional<Bytes> compose(ByteSpan original, std::vector<Edit> edits, const std::string& path, int depth = 0) {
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
    std::optional<Bytes> made = with_members(whole ? ByteSpan(*whole) : original, edits, path, depth);
    if (made) return made;
    used_.resize(uses);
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

  std::optional<Bytes> with_members(ByteSpan stored, const std::vector<Edit>& edits, const std::string& path, int depth) {
    const auto none = [&](const std::string& why) {
      for (const Edit& e : edits) not_used(e, why);
      return std::nullopt;
    };
    Bytes unpacked;
    const Layers layers = rom::compression_layers(stored, &unpacked);
    if (unpacked.size() < 4 || !std::equal(unpacked.begin(), unpacked.begin() + 4, "NARC"))
      return none(path + " is not an archive");
    if (depth >= kDeepestArchive) return none("it lies in too many archives");
    const Result<rom::Narc> archive = rom::Narc::parse(unpacked);
    if (!archive) return none(path + ": " + archive.error().message);

    const std::vector<std::string> names = rom::member_paths(archive.value());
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
      if (found == by_name.end()) {
        std::string why = "the game's archive has no such member";
        for (const std::string& name : names)
          if (lower(name) == lower(e.inside)) why = "the member is " + name + ", and capitals must match";
        not_used(e, why);
        continue;
      }
      wanted[found->second].push_back({e.mod, e.file, end == std::string::npos ? "" : e.inside.substr(end + 1)});
    }

    std::map<std::size_t, Bytes> made;
    std::map<std::size_t, ByteSpan> members;
    for (auto& [index, list] : wanted) {
      if (auto bytes = compose(archive.value().file(index), std::move(list), path + "/" + names[index], depth + 1))
        members.emplace(index, made.emplace(index, std::move(*bytes)).first->second);
    }
    if (members.empty()) return std::nullopt;
    Result<Bytes> result = rom::narc_with(unpacked, members, kLargestFile);
    if (result) result = packed(std::move(result.value()), layers, layers.size());
    if (!result) {
      add_problem(problems_, path + " is left without the mods' members: " + result.error().message);
      return std::nullopt;
    }
    return std::move(result.value());
  }

  const std::vector<Mod>& mods_;
  std::vector<std::string>& problems_;
  std::vector<Used>& used_;
};

}  // namespace

Replacements::Replacements(const rom::Rom& rom, const std::vector<Mod>& mods, std::uint64_t room) {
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
  Composer composer(mods, problems, used_);
  for (auto& [id, w] : wanted) {
    const ByteSpan original = rom.file(id).value();
    const std::size_t uses = used_.size();
    std::optional<Bytes> bytes = composer.compose(original, std::move(w.edits), w.original->path);
    if (!bytes) continue;
    if (address + bytes->size() > room) {
      add_problem(problems, w.original->path + " stays as it is: there is no room left on the cartridge for the mods' file");
      used_.resize(uses);
      continue;
    }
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
