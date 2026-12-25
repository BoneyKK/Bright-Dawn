#include "assets/nitro_file.h"

#include <cstring>

namespace bd::assets {
namespace {

constexpr std::size_t kHeaderBytes = 16;
constexpr unsigned kMostBlocks = 16;  // Real files have one or two.
constexpr std::size_t kNameBytes = 16;

Error corrupt(const std::string& what) { return Error{ErrorCode::Corrupt, what}; }

}  // namespace

bool CheckedReader::tag(std::uint64_t at, std::string_view text) {
  return check(at, text.size()) && std::memcmp(data_.data() + at, text.data(), text.size()) == 0;
}

bool is_nitro_file(ByteSpan file, std::string_view stamp) {
  // The stamp, a byte-order mark, the version, the file's size, the header's
  // size and the number of blocks.
  CheckedReader r(file);
  return r.has(0, kHeaderBytes) && r.tag(0, stamp) && r.u16(4) == 0xFEFF && r.u16(12) == kHeaderBytes;
}

Result<std::vector<std::size_t>> nitro_blocks(ByteSpan file, std::string_view block) {
  CheckedReader r(file);
  if (!r.has(0, kHeaderBytes) || r.u16(4) != 0xFEFF || r.u16(12) != kHeaderBytes)
    return corrupt("not one of the DS's 3D files");
  const unsigned count = r.u16(14);
  if (count > kMostBlocks || !r.has(kHeaderBytes, std::uint64_t{count} * 4))
    return corrupt("its list of blocks runs past the end");
  std::vector<std::size_t> found;
  for (unsigned i = 0; i < count; ++i) {
    const std::size_t at = r.u32(kHeaderBytes + i * 4);
    if (!r.has(at, 8)) return corrupt("a block lies past the end");
    if (r.tag(at, block)) found.push_back(at);
  }
  return found;
}

Result<std::vector<NamedEntry>> read_named_list(ByteSpan data, std::uint64_t at, std::size_t entry_size) {
  // A byte, the count, the list's size; the search tree: 8 bytes and one
  // word an entry; then the entries' size and all their bytes, the entries
  // and their names.
  CheckedReader r(data);
  const std::size_t count = r.u8(at + 1);
  const std::uint64_t sizes = at + 12 + count * 4;
  if (r.failed() || !r.has(sizes, 4)) return corrupt("a list lies past the end");
  if (count != 0 && r.u16(sizes) != entry_size)
    return corrupt("a list has entries of " + std::to_string(r.u16(sizes)) + " bytes, not " + std::to_string(entry_size));
  const std::uint64_t entries = sizes + 4;
  if (!r.has(entries, count * (entry_size + kNameBytes))) return corrupt("a list runs past the end");
  std::vector<NamedEntry> list(count);
  for (std::size_t i = 0; i < count; ++i) {
    list[i].at = static_cast<std::size_t>(entries + i * entry_size);
    const std::size_t name = static_cast<std::size_t>(entries + count * entry_size + i * kNameBytes);
    for (std::size_t c = 0; c < kNameBytes && data[name + c] != 0; ++c) {
      const std::uint8_t ch = data[name + c];
      list[i].name += ch >= 0x20 && ch < 0x7F ? static_cast<char>(ch) : '_';
    }
  }
  return list;
}

std::array<double, 9> pivot_rotation(unsigned form, bool negate_one, bool negate_c, bool negate_d, double a, double b) {
  std::array<double, 9> m{};
  if (form > 8) return {1, 0, 0, 0, 1, 0, 0, 0, 1};  // Not known to occur.
  // The one's column and row; a, c, b and d fill the other two rows and
  // columns: a and c in the first of the rows, b and d in the second.
  const unsigned column = form / 3, row = form % 3;
  const unsigned columns[2] = {column == 0 ? 1u : 0u, column == 2 ? 1u : 2u};
  const unsigned rows[2] = {row == 0 ? 1u : 0u, row == 2 ? 1u : 2u};
  m[row * 3 + column] = negate_one ? -1 : 1;
  m[rows[0] * 3 + columns[0]] = a;
  m[rows[0] * 3 + columns[1]] = negate_c ? -b : b;
  m[rows[1] * 3 + columns[0]] = b;
  m[rows[1] * 3 + columns[1]] = negate_d ? -a : a;
  return m;
}

}  // namespace bd::assets
