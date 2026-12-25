// The other way round from rom/compression.h: packs data in the LZ schemes
// the game's files use, so that a file of a mod can be what the game expects.
//
// What is packed here is read by the console's and the game's own unpackers,
// so it keeps to what those are known to take. LZ10 and LZ11: no copy from
// one byte back, which data unpacked straight to video memory (written two
// bytes at a time) cannot have, and zeros to a whole word at the end. LZ40:
// what the game's own files have, among it the mark for the end. The size is always in the header's 24 bits.
#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

#include "core/bytes.h"
#include "core/result.h"
#include "rom/file_format.h"

namespace bd::rom {

// The most data one packed file holds: what its header's 24 bits can say.
inline constexpr std::size_t kMostPacked = 0xFFFFFF;

// Packs `data` as Lz10, Lz11 or Lz40. Fails for another format, for no data
// and for more than kMostPacked bytes.
Result<std::vector<std::uint8_t>> pack(FileFormat format, ByteSpan data);

// The compression a file has as a whole, from the outside in (the game packs
// some files twice), at most four deep; `content`, when given, receives what
// is inside. A stream counts only when it accounts for the whole file, but
// for a little padding: other data can begin with the same byte. `ended`
// says whether each LZ40 layer has the mark for its end, without which the
// game cannot read it (other packers may leave it out).
std::vector<FileFormat> compression_layers(ByteSpan data, std::vector<std::uint8_t>* content = nullptr,
                                           bool* ended = nullptr);

}  // namespace bd::rom
