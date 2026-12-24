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

// The compression a file has as a whole, or Unknown.
rom::FileFormat compression(ByteSpan data) {
  const rom::FileFormat format = rom::sniff(data).format;
  return format == rom::FileFormat::Lz10 || format == rom::FileFormat::Lz11 || format == rom::FileFormat::Lz40
             ? format
             : rom::FileFormat::Unknown;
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
  struct Offer {
    std::size_t mod;
    const ModFile* file;
  };
  struct Wanted {
    const rom::NamedFile* original;
    std::vector<Offer> offers;
  };
  std::map<std::uint16_t, Wanted> wanted;
  for (std::size_t m = 0; m < mods.size(); ++m) {
    std::vector<std::string> refused;
    for (const ModFile& file : mods[m].files) {
      const auto refuse = [&](const std::string& why) {
        add_problem(refused, mods[m].name + ": " + file.path + " is not used: " + why);
      };
      const auto found = by_path.find(file.path);
      if (found == by_path.end()) {
        const std::string small = lower(file.path);
        const auto near = by_lower_path.find(small);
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
        w.offers.push_back(Offer{m, &file});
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
  for (const auto& [id, w] : wanted) {
    // The last that can be used; the others are left out for it.
    std::vector<std::uint8_t> bytes;
    std::size_t used = w.offers.size();
    while (used > 0) {
      const Offer& offer = w.offers[used - 1];
      const char* why = nullptr;
      if (address + offer.file->size > room) why = "there is no room left on the cartridge";
      else if (!read_whole(*offer.file, bytes)) why = "it cannot be read";
      if (why == nullptr) break;
      add_problem(problems, mods[offer.mod].name + ": " + offer.file->path + " is not used: " + why);
      --used;
    }
    if (used == 0) continue;
    const Offer& winner = w.offers[used - 1];
    const ByteSpan original = rom.file(id).value();

    const rom::FileFormat was = compression(original), is = compression(bytes);
    if (was != is) {
      add_problem(problems, mods[winner.mod].name + ": " + winner.file->path + " is " +
                                 (is == rom::FileFormat::Unknown ? std::string("not compressed") : std::string(rom::name(is))) +
                                 " and the game's own is " +
                                 (was == rom::FileFormat::Unknown ? std::string("not compressed") : std::string(rom::name(was))) +
                                 ": the game may not be able to read it");
    }

    Replaced r;
    r.path = w.original->path;
    r.file_id = id;
    r.mod = winner.mod;
    for (std::size_t i = 0; i + 1 < used; ++i) r.not_used.push_back(w.offers[i].mod);
    r.address = static_cast<std::uint32_t>(address);
    r.size = static_cast<std::uint32_t>(bytes.size());
    r.original_size = static_cast<std::uint32_t>(original.size());
    put_le32(table_, std::size_t{id} * 8, r.address);
    put_le32(table_, std::size_t{id} * 8 + 4, r.address + r.size);
    address = aligned(address + bytes.size());
    replaced_.push_back(std::move(r));
    files_.push_back(std::move(bytes));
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
