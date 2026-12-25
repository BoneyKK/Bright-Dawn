// NARC: the generic archive format of the Nintendo DS SDK. It is a small
// file system of its own, with an allocation table, an optional name table
// and a data block. Golden Sun: Dark Dawn stores most of its assets in NARC
// archives (also under the extension ".cbarc").
#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

#include "core/bytes.h"
#include "core/result.h"

namespace bd::rom {

class Narc {
 public:
  // Parses an archive. The result refers to `data` and must not outlive it.
  static Result<Narc> parse(ByteSpan data);

  std::size_t file_count() const { return files_.size(); }
  ByteSpan file(std::size_t index) const { return files_[index]; }
  // Path of a member inside the archive, or an empty string when the archive
  // stores no name for it (many archives are addressed by index only).
  const std::string& name(std::size_t index) const { return names_[index]; }

 private:
  std::vector<ByteSpan> files_;
  std::vector<std::string> names_;
};

// The name each member has outside the archive, as a file: its path in the
// archive made safe (to_export_path), or for a member without a name its
// number, "0007.bin". No two are the same.
std::vector<std::string> member_paths(const Narc& archive);

// The archive with other contents for some of its members, by number. Names,
// order and the other members' bytes stay; the members are laid out anew,
// aligned as in the original. Fails when the result is over `most` bytes.
Result<std::vector<std::uint8_t>> narc_with(ByteSpan archive, const std::map<std::size_t, ByteSpan>& members,
                                            std::size_t most);

}  // namespace bd::rom
