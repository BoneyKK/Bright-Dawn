// Writes the DS SDK's 3D and sound files, for the tests of their decoders:
// made-up textures, models, animations and sounds. Written from the
// documentation of the formats (nsbmd_docs by scurest, GBATEK, and the
// "Nitro Composer" description of the sound files), with the fields the
// decoders do not look at filled in as real files are said to have them.
#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "codecs.h"

namespace bd_test {

// Bytes put one after the other, little-endian.
class ByteWriter {
 public:
  Bytes bytes;

  std::size_t size() const { return bytes.size(); }
  ByteWriter& u8(std::uint32_t v);
  ByteWriter& u16(std::uint32_t v);
  ByteWriter& u32(std::uint32_t v);
  // 12 bits of fraction, in 16 or 32 bits.
  ByteWriter& fixed16(double v);
  ByteWriter& fixed32(double v);
  ByteWriter& text(const std::string& s);
  ByteWriter& name(const std::string& s);  // 16 bytes, filled up with zeros.
  ByteWriter& append(const Bytes& b);
  ByteWriter& align(std::size_t to);
  void set16(std::size_t at, std::uint32_t v);
  void set32(std::size_t at, std::uint32_t v);
};

// A list of named entries, each `entry` bytes of the same size.
Bytes named_list(const std::vector<std::pair<std::string, Bytes>>& entries);
// How long that list is: what follows it starts there.
std::size_t named_list_size(std::size_t count, std::size_t entry_size);

// A file of the kind `stamp` ("BMD0") with these blocks.
Bytes nitro_file(const std::string& stamp, const std::vector<Bytes>& blocks);

struct TextureSpec {
  std::string name;
  unsigned format = 0;
  unsigned width_code = 0, height_code = 0;  // The size is 8 << code.
  bool transparent_0 = false;
  Bytes texels;
  Bytes table;  // Of format 5.
};
struct PaletteSpec {
  std::string name;
  std::vector<std::uint16_t> colours;  // A multiple of 4 is written, filled up with zeros.
};
Bytes tex0_block(const std::vector<TextureSpec>& textures, const std::vector<PaletteSpec>& palettes);

}  // namespace bd_test
