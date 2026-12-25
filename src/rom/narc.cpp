#include "rom/narc.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <set>
#include <tuple>
#include <utility>

#include "rom/export_path.h"
#include "rom/nitrofs.h"

namespace bd::rom {
namespace {

Error corrupt(std::string what) {
  return Error{ErrorCode::Corrupt, "NARC archive is corrupt: " + std::move(what)};
}

// Finds a section by tag starting at `pos` and returns its body (without the
// 8-byte section header), advancing `pos` past the section.
Result<ByteSpan> take_section(ByteSpan data, std::size_t& pos, const char* tag) {
  if (!in_range(data.size(), pos, 8)) return corrupt(std::string("missing section ") + tag);
  if (std::memcmp(data.data() + pos, tag, 4) != 0)
    return corrupt(std::string("expected section ") + tag);
  const std::uint32_t size = le32(data, pos + 4);
  if (size < 8 || !in_range(data.size(), pos, size))
    return corrupt(std::string("section ") + tag + " has an invalid size");
  const ByteSpan body = data.subspan(pos + 8, size - 8);
  pos += size;
  return body;
}

}  // namespace

Result<Narc> Narc::parse(ByteSpan data) {
  if (data.size() < 16 || std::memcmp(data.data(), "NARC", 4) != 0)
    return corrupt("missing NARC signature");
  std::size_t pos = le16(data, 12);  // Header size; 16 in practice.
  if (pos < 16) return corrupt("header size is too small");

  // Section tags are stored byte-reversed: "BTAF" is the allocation table,
  // "BTNF" the name table and "GMIF" the file data.
  auto fat = take_section(data, pos, "BTAF");
  if (!fat) return fat.error();
  auto fnt = take_section(data, pos, "BTNF");
  if (!fnt) return fnt.error();
  auto image = take_section(data, pos, "GMIF");
  if (!image) return image.error();

  if (fat.value().size() < 4) return corrupt("allocation table is too small");
  const std::size_t count = le16(fat.value(), 0);
  if (!in_range(fat.value().size(), 4, std::uint64_t{count} * 8))
    return corrupt("allocation table is shorter than its file count");

  Narc narc;
  narc.files_.reserve(count);
  for (std::size_t i = 0; i < count; ++i) {
    const std::uint32_t start = le32(fat.value(), 4 + i * 8);
    const std::uint32_t end = le32(fat.value(), 8 + i * 8);
    if (start > end || end > image.value().size())
      return corrupt("member " + std::to_string(i) + " lies outside the data section");
    narc.files_.push_back(image.value().subspan(start, end - start));
  }

  narc.names_.assign(count, std::string());
  auto table = parse_name_table(fnt.value(), count);
  if (!table) return corrupt("name table: " + table.error().message);
  for (const NamedFile& file : table.value().files) narc.names_[file.file_id] = file.path;
  return narc;
}

std::vector<std::string> member_paths(const Narc& archive) {
  std::vector<std::string> paths(archive.file_count());
  std::set<std::string> taken;  // Small letters: on some systems "A" and "a" are one file.
  const auto take = [&taken](std::string path) {
    for (char& c : path)
      if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return taken.insert(std::move(path)).second;
  };
  for (std::size_t i = 0; i < paths.size(); ++i) {
    if (archive.name(i).empty()) continue;
    const auto path = to_export_path(archive.name(i));
    if (path && take(path->generic_string())) paths[i] = path->generic_string();
  }
  for (std::size_t i = 0; i < paths.size(); ++i) {
    if (!paths[i].empty()) continue;
    char number[32];
    std::snprintf(number, sizeof number, "%04zu", i);
    paths[i] = std::string(number) + ".bin";
    while (!take(paths[i])) paths[i] = "_" + paths[i];  // Another member has that very name.
  }
  return paths;
}

Result<std::vector<std::uint8_t>> narc_with(ByteSpan data, const std::map<std::size_t, ByteSpan>& members,
                                            std::size_t most) {
  // The same walk as in parse(), which has checked everything read here.
  if (auto valid = Narc::parse(data); !valid) return valid.error();
  std::size_t pos = le16(data, 12);
  const std::size_t table = pos + 8 + 4;  // Of the allocation table's first entry.
  const std::size_t count = le16(data, pos + 8);
  (void)take_section(data, pos, "BTAF").value();
  (void)take_section(data, pos, "BTNF").value();
  const std::size_t image_section = pos;
  const ByteSpan image = take_section(data, pos, "GMIF").value();
  const ByteSpan rest = data.subspan(pos);

  struct Entry {
    std::uint32_t start, end;
    std::size_t index;
  };
  std::vector<Entry> entries;
  entries.reserve(count);
  for (std::size_t i = 0; i < count; ++i) entries.push_back({le32(data, table + i * 8), le32(data, table + i * 8 + 4), i});
  std::sort(entries.begin(), entries.end(), [](const Entry& a, const Entry& b) {
    return std::tie(a.start, a.end, a.index) < std::tie(b.start, b.end, b.index);
  });

  // How the original is laid out: what every start is a multiple of (at
  // least 4, at most a cartridge's block), and what is between the members.
  std::uint32_t starts = 512;
  for (const Entry& e : entries)
    if (e.end > e.start) starts |= e.start;
  const std::size_t alignment = std::max<std::size_t>(starts & (~starts + 1u), 4);
  const std::size_t end_alignment = image.size() % alignment == 0 ? alignment : 4;
  std::uint8_t fill = 0xFF;
  for (std::size_t i = 0; i < entries.size(); ++i) {
    const std::size_t next = i + 1 < entries.size() ? entries[i + 1].start : image.size();
    if (entries[i].end < next) {
      fill = image[entries[i].end];
      break;
    }
  }

  std::vector<std::uint8_t> out(data.begin(), data.begin() + static_cast<std::ptrdiff_t>(image_section + 8));
  const std::size_t base = out.size();
  if (base + rest.size() > most) return Error{ErrorCode::Unsupported, "the archive is too large"};
  const std::size_t room = most - base - rest.size();
  const auto align = [&](std::size_t to) {
    while ((out.size() - base) % to != 0) out.push_back(fill);
  };
  const auto put32 = [&out](std::size_t at, std::size_t value) {
    for (unsigned i = 0; i < 4; ++i) out[at + i] = static_cast<std::uint8_t>(value >> (8 * i));
  };
  if (!entries.empty()) {  // What is before the first member stays there.
    const ByteSpan before = image.first(entries[0].start);
    if (before.size() > room) return Error{ErrorCode::Unsupported, "the archive is too large"};
    out.insert(out.end(), before.begin(), before.end());
  }
  // Members can share their bytes: those that keep them still do.
  std::map<std::pair<std::uint32_t, std::uint32_t>, std::size_t> placed;
  for (const Entry& e : entries) {
    const auto other = members.find(e.index);
    const ByteSpan bytes = other != members.end() ? other->second : image.subspan(e.start, e.end - e.start);
    align(alignment);
    std::size_t start = out.size() - base;
    bool copy = true;
    if (other == members.end()) {
      const auto [shared, is_new] = placed.emplace(std::pair(e.start, e.end), start);
      copy = is_new;
      start = shared->second;
    }
    if (copy) {
      if (bytes.size() + alignment > room || out.size() - base > room - bytes.size() - alignment)
        return Error{ErrorCode::Unsupported, "the archive is too large"};
      out.insert(out.end(), bytes.begin(), bytes.end());
    }
    put32(table + e.index * 8, start);
    put32(table + e.index * 8 + 4, start + bytes.size());
  }
  align(end_alignment);
  const std::size_t size = out.size() - base;
  put32(image_section + 4, size + 8);
  put32(8, le32(data, 8) + size - image.size());  // The whole file's.
  out.insert(out.end(), rest.begin(), rest.end());
  return out;
}

}  // namespace bd::rom
