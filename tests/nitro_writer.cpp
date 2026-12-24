#include "nitro_writer.h"

#include <cmath>

namespace bd_test {

ByteWriter& ByteWriter::u8(std::uint32_t v) {
  bytes.push_back(static_cast<std::uint8_t>(v));
  return *this;
}
ByteWriter& ByteWriter::u16(std::uint32_t v) { return u8(v).u8(v >> 8); }
ByteWriter& ByteWriter::u32(std::uint32_t v) { return u16(v).u16(v >> 16); }
ByteWriter& ByteWriter::fixed16(double v) { return u16(static_cast<std::uint32_t>(std::lround(v * 4096))); }
ByteWriter& ByteWriter::fixed32(double v) { return u32(static_cast<std::uint32_t>(std::lround(v * 4096))); }
ByteWriter& ByteWriter::text(const std::string& s) {
  bytes.insert(bytes.end(), s.begin(), s.end());
  return *this;
}
ByteWriter& ByteWriter::name(const std::string& s) {
  for (std::size_t i = 0; i < 16; ++i) u8(i < s.size() ? static_cast<std::uint8_t>(s[i]) : 0u);
  return *this;
}
ByteWriter& ByteWriter::append(const Bytes& b) {
  bytes.insert(bytes.end(), b.begin(), b.end());
  return *this;
}
ByteWriter& ByteWriter::align(std::size_t to) {
  while (bytes.size() % to != 0) bytes.push_back(0);
  return *this;
}
void ByteWriter::set16(std::size_t at, std::uint32_t v) {
  bytes.at(at) = static_cast<std::uint8_t>(v);
  bytes.at(at + 1) = static_cast<std::uint8_t>(v >> 8);
}
void ByteWriter::set32(std::size_t at, std::uint32_t v) {
  set16(at, v);
  set16(at + 2, v >> 16);
}

std::size_t named_list_size(std::size_t count, std::size_t entry_size) {
  return 4 + 8 + 4 * count + 4 + count * entry_size + count * 16;
}

Bytes named_list(const std::vector<std::pair<std::string, Bytes>>& entries) {
  const std::size_t count = entries.size();
  const std::size_t entry_size = entries.empty() ? 4 : entries[0].second.size();
  ByteWriter w;
  w.u8(0).u8(static_cast<std::uint32_t>(count)).u16(static_cast<std::uint32_t>(named_list_size(count, entry_size)));
  w.u16(8).u16(static_cast<std::uint32_t>(8 + 4 * count)).u32(0x0000017F);
  for (std::size_t i = 0; i < count; ++i) w.u32(static_cast<std::uint32_t>(i));  // The search tree: not a real one.
  w.u16(static_cast<std::uint32_t>(entry_size)).u16(static_cast<std::uint32_t>(4 + count * entry_size));
  for (const auto& entry : entries) w.append(entry.second);
  for (const auto& entry : entries) w.name(entry.first);
  return w.bytes;
}

Bytes nitro_file(const std::string& stamp, const std::vector<Bytes>& blocks) {
  ByteWriter w;
  w.text(stamp).u16(0xFEFF).u16(2).u32(0).u16(16).u16(static_cast<std::uint32_t>(blocks.size()));
  const std::size_t offsets = w.size();
  for (std::size_t i = 0; i < blocks.size(); ++i) w.u32(0);
  for (std::size_t i = 0; i < blocks.size(); ++i) {
    w.align(4);
    w.set32(offsets + i * 4, static_cast<std::uint32_t>(w.size()));
    w.append(blocks[i]);
  }
  w.set32(8, static_cast<std::uint32_t>(w.size()));
  return w.bytes;
}

Bytes tex0_block(const std::vector<TextureSpec>& textures, const std::vector<PaletteSpec>& palettes) {
  // The data first, to know where each texture and palette starts.
  ByteWriter plain, blocks, tables, colours;
  std::vector<std::pair<std::string, Bytes>> texture_entries, palette_entries;
  for (const TextureSpec& t : textures) {
    ByteWriter& data = t.format == 5 ? blocks : plain;
    const std::size_t offset = data.size();
    data.append(t.texels).align(8);
    if (t.format == 5) {
      tables.append(t.table);
      while (tables.size() < blocks.size() / 2) tables.u8(0);
    }
    ByteWriter entry;
    entry.u32(static_cast<std::uint32_t>(offset / 8) | t.width_code << 20 | t.height_code << 23 | t.format << 26 |
              (t.transparent_0 ? 1u << 29 : 0u));
    // The size again, as real files have it: 11 bits each, and a set bit.
    entry.u32((8u << t.width_code) | (8u << t.height_code) << 11 | 0x80000000u);
    texture_entries.push_back({t.name, entry.bytes});
  }
  for (const PaletteSpec& p : palettes) {
    ByteWriter entry;
    entry.u16(static_cast<std::uint32_t>(colours.size() / 8)).u16(0);
    for (const std::uint16_t c : p.colours) colours.u16(c);
    colours.align(8);
    palette_entries.push_back({p.name, entry.bytes});
  }

  ByteWriter w;
  w.text("TEX0").u32(0);
  w.u32(0).u16(static_cast<std::uint32_t>(plain.size() / 8)).u16(0x3C).u32(0).u32(0);               // 0x08
  w.u32(0).u16(static_cast<std::uint32_t>(blocks.size() / 8)).u16(0x3C).u32(0).u32(0).u32(0);       // 0x18
  w.u32(0).u16(static_cast<std::uint32_t>(colours.size() / 8)).u16(0).u32(0).u32(0);                // 0x2C
  w.append(named_list(texture_entries));
  w.set32(0x34, static_cast<std::uint32_t>(w.size()));
  w.append(named_list(palette_entries)).align(8);
  w.set32(0x14, static_cast<std::uint32_t>(w.size()));
  w.append(plain.bytes);
  w.set32(0x24, static_cast<std::uint32_t>(w.size()));
  w.append(blocks.bytes);
  w.set32(0x28, static_cast<std::uint32_t>(w.size()));
  w.append(tables.bytes).align(8);
  w.set32(0x38, static_cast<std::uint32_t>(w.size()));
  w.append(colours.bytes);
  w.set32(4, static_cast<std::uint32_t>(w.size()));
  return w.bytes;
}

}  // namespace bd_test
