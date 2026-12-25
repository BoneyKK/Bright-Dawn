// What the DS SDK's 3D files have in common: NSBMD (models, "BMD0"), NSBTX
// (textures, "BTX0") and NSBCA (skeletal animations, "BCA0"). Each is a
// header and a few blocks ("MDL0", "TEX0", "JNT0"), and every list in them
// has the same shape: named entries of one size, found by a search tree this
// reader does not need.
//
// The formats are documented by others, from taking such files apart:
// nsbmd_docs and apicula, both by scurest (https://github.com/scurest). The
// files are the player's own and may be damaged, so every read is checked.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "core/bytes.h"
#include "core/result.h"

namespace bd::assets {

// Little-endian numbers at offsets. A read past the end gives 0 and is
// remembered, so that a structure can be read whole and checked once.
class CheckedReader {
 public:
  explicit CheckedReader(ByteSpan data) : data_(data) {}

  bool has(std::uint64_t at, std::uint64_t size) const { return in_range(data_.size(), at, size); }
  bool failed() const { return failed_; }
  std::size_t size() const { return data_.size(); }

  std::uint8_t u8(std::uint64_t at) { return check(at, 1) ? data_[static_cast<std::size_t>(at)] : std::uint8_t{0}; }
  std::uint16_t u16(std::uint64_t at) { return check(at, 2) ? le16(data_, static_cast<std::size_t>(at)) : std::uint16_t{0}; }
  std::uint32_t u32(std::uint64_t at) { return check(at, 4) ? le32(data_, static_cast<std::size_t>(at)) : 0; }
  // Fixed-point numbers with 12 bits of fraction, 16 and 32 bits wide.
  double fixed16(std::uint64_t at) { return static_cast<std::int16_t>(u16(at)) / 4096.0; }
  double fixed32(std::uint64_t at) { return static_cast<std::int32_t>(u32(at)) / 4096.0; }
  bool tag(std::uint64_t at, std::string_view text);

 private:
  bool check(std::uint64_t at, std::uint64_t size) {
    if (has(at, size)) return true;
    failed_ = true;
    return false;
  }

  ByteSpan data_;
  bool failed_ = false;
};

// Whether `file` starts with the header of a file of the kind `stamp`
// ("BMD0").
bool is_nitro_file(ByteSpan file, std::string_view stamp);

// Where the blocks tagged `block` ("TEX0") of such a file start, in their
// order. Offsets inside a block count from its start. An error when it is not
// such a file or its list of blocks makes no sense; no such block is not one.
Result<std::vector<std::size_t>> nitro_blocks(ByteSpan file, std::string_view block);

// An entry of a named list: its name, with characters outside printable
// ASCII made '_', and where its data is, from the start of `data`.
struct NamedEntry {
  std::string name;
  std::size_t at = 0;
};

// The list at `at` of `data`, whose entries take `entry_size` bytes each.
Result<std::vector<NamedEntry>> read_named_list(ByteSpan data, std::uint64_t at, std::size_t entry_size);

// A rotation as the files store most of them, about the X, Y or Z axis: where
// the one is (`form`, 0 to 8), the signs, and two numbers. Row by row.
std::array<double, 9> pivot_rotation(unsigned form, bool negate_one, bool negate_c, bool negate_d, double a, double b);

}  // namespace bd::assets
