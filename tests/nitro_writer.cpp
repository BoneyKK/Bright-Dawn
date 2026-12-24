#include "nitro_writer.h"

#include <algorithm>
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

MeshCommands& MeshCommands::add(unsigned command, const std::vector<std::uint32_t>& words) {
  commands_.push_back({command, words});
  return *this;
}

MeshCommands& MeshCommands::corner(double x, double y, double z) {
  const auto fixed = [](double v) { return static_cast<std::uint32_t>(std::lround(v * 4096)) & 0xFFFF; };
  return add(0x23, {fixed(x) | fixed(y) << 16, fixed(z)});
}

Bytes MeshCommands::bytes() const {
  ByteWriter w;
  for (std::size_t i = 0; i < commands_.size(); i += 4) {
    for (std::size_t n = i; n < i + 4; ++n) w.u8(n < commands_.size() ? commands_[n].first : 0);
    for (std::size_t n = i; n < i + 4 && n < commands_.size(); ++n)
      for (const std::uint32_t word : commands_[n].second) w.u32(word);
  }
  return w.bytes;
}

namespace {

// A list of named offsets, counted from where the list starts less `before`,
// and after it what each points to.
Bytes named_offsets(const std::vector<std::pair<std::string, Bytes>>& items, std::size_t before, std::size_t gap = 0) {
  std::size_t at = before + named_list_size(items.size(), 4) + gap;
  std::vector<std::pair<std::string, Bytes>> entries;
  ByteWriter contents;
  for (const auto& [name, bytes] : items) {
    entries.push_back({name, ByteWriter().u32(static_cast<std::uint32_t>(at + contents.size())).bytes});
    contents.append(bytes).align(4);
  }
  Bytes out = named_list(entries);
  out.insert(out.end(), gap, 0);
  out.insert(out.end(), contents.bytes.begin(), contents.bytes.end());
  return out;
}

Bytes node_bytes(const NodeSpec& node) {
  ByteWriter w;
  const bool about_axis = node.rotation.size() == 2;
  w.u16((node.translation.empty() ? 1u : 0u) | (node.rotation.empty() ? 2u : 0u) | (node.scale.empty() ? 4u : 0u) |
        (about_axis ? 8u : 0u) | node.form_and_signs << 4);
  // The first number of a whole rotation; they go column by column.
  w.fixed16(node.rotation.size() == 9 ? node.rotation[0] : 0);
  for (const double v : node.translation) w.fixed32(v);
  if (about_axis) w.fixed16(node.rotation[0]).fixed16(node.rotation[1]);
  if (node.rotation.size() == 9)
    for (const std::size_t i : {3u, 6u, 1u, 4u, 7u, 2u, 5u, 8u}) w.fixed16(node.rotation[i]);
  for (const double v : node.scale) w.fixed32(v);
  for (const double v : node.scale) w.fixed32(v != 0 ? 1 / v : 0);
  return w.bytes;
}

Bytes material_bytes(const MaterialSpec& m) {
  ByteWriter w;
  const bool matrix = !m.texture_scale.empty() || !m.texture_move.empty();
  w.u16(0).u16(0).u32(m.diffuse_ambient).u32(m.specular_emission).u32(m.attributes).u32(0x3F1FF8FF);
  w.u32(m.texture_word).u32(0xFFFFFFFF).u16(0);
  w.u16((matrix ? 1u : 0u) | (m.texture_scale.empty() ? 2u : 0u) | 4u | (m.texture_move.empty() ? 8u : 0u) | 0x1FC0 | m.flags);
  w.u16(m.width).u16(m.height).fixed32(1).fixed32(1);
  for (const double v : m.texture_scale) w.fixed32(v);
  for (const double v : m.texture_move) w.fixed32(v);
  w.set16(2, static_cast<std::uint32_t>(w.size()));
  return w.bytes;
}

// The names of textures or palettes, each with the numbers of its materials.
struct Pairing {
  Bytes list, numbers;
};
Pairing pairing(const std::vector<MaterialSpec>& materials, std::string MaterialSpec::*name, std::size_t numbers_at) {
  std::vector<std::pair<std::string, Bytes>> entries;
  Pairing out;
  for (const MaterialSpec& m : materials) {
    if ((m.*name).empty()) continue;
    bool there = false;
    for (const auto& entry : entries) there = there || entry.first == m.*name;
    if (there) continue;
    ByteWriter entry;
    entry.u16(static_cast<std::uint32_t>(numbers_at + out.numbers.size()));
    unsigned count = 0;
    for (std::size_t i = 0; i < materials.size(); ++i)
      if (materials[i].*name == m.*name) out.numbers.push_back(static_cast<std::uint8_t>(i)), ++count;
    entry.u8(count).u8(0);
    entries.push_back({m.*name, entry.bytes});
  }
  out.list = named_list(entries);
  return out;
}

Bytes materials_bytes(const std::vector<MaterialSpec>& materials) {
  // The two lists of names come between the materials' list and the
  // materials; their size does not depend on where the numbers are.
  const std::size_t lists = 4 + named_list_size(materials.size(), 4);
  const std::size_t texture_list = pairing(materials, &MaterialSpec::texture, 0).list.size();
  const std::size_t palette_list = pairing(materials, &MaterialSpec::palette, 0).list.size();
  const Pairing textures = pairing(materials, &MaterialSpec::texture, lists + texture_list + palette_list);
  const Pairing palettes =
      pairing(materials, &MaterialSpec::palette, lists + texture_list + palette_list + textures.numbers.size());
  ByteWriter between;
  between.append(textures.list).append(palettes.list).append(textures.numbers).append(palettes.numbers).align(4);
  std::vector<std::pair<std::string, Bytes>> items;
  for (const MaterialSpec& m : materials) items.push_back({m.name, material_bytes(m)});
  Bytes list = named_offsets(items, 4, between.size());
  std::copy(between.bytes.begin(), between.bytes.end(),
            list.begin() + static_cast<std::ptrdiff_t>(named_list_size(items.size(), 4)));
  ByteWriter w;
  w.u16(static_cast<std::uint32_t>(lists)).u16(static_cast<std::uint32_t>(lists + texture_list)).append(list);
  return w.bytes;
}

Bytes model_bytes(const ModelSpec& model) {
  std::vector<std::pair<std::string, Bytes>> nodes, meshes;
  for (const NodeSpec& n : model.nodes) nodes.push_back({n.name, node_bytes(n)});
  for (const MeshSpec& m : model.meshes) {
    ByteWriter w;
    w.u16(0).u16(16).u32(0).u32(16).u32(static_cast<std::uint32_t>(m.commands.size())).append(m.commands);
    meshes.push_back({m.name, w.bytes});
  }
  ByteWriter w;
  for (int i = 0; i < 5; ++i) w.u32(0);
  w.u8(0).u8(model.scaling_rule).u8(0).u8(static_cast<std::uint32_t>(nodes.size()));
  w.u8(static_cast<std::uint32_t>(model.materials.size())).u8(static_cast<std::uint32_t>(meshes.size())).u8(1).u8(0);
  w.fixed32(model.up_scale).fixed32(1 / model.up_scale);
  for (int i = 0; i < 4; ++i) w.u16(0);     // Counts of corners and polygons.
  for (int i = 0; i < 6; ++i) w.fixed16(0);  // A box around it.
  w.fixed32(1).fixed32(1);
  w.append(named_offsets(nodes, 0)).align(4);
  w.set32(0x04, static_cast<std::uint32_t>(w.size()));
  w.append(model.drawing).u8(1).align(4);
  w.set32(0x08, static_cast<std::uint32_t>(w.size()));
  w.append(materials_bytes(model.materials)).align(4);
  w.set32(0x0C, static_cast<std::uint32_t>(w.size()));
  w.append(named_offsets(meshes, 0)).align(4);
  w.set32(0x10, static_cast<std::uint32_t>(w.size()));
  for (const std::array<double, 12>& m : model.inverse_binds) {
    for (std::size_t column = 0; column < 4; ++column)
      for (std::size_t row = 0; row < 3; ++row) w.fixed32(m[row * 4 + column]);
    for (int i = 0; i < 9; ++i) w.fixed32(i % 4 == 0 ? 1 : 0);
  }
  w.set32(0, static_cast<std::uint32_t>(w.size()));
  return w.bytes;
}

}  // namespace

Bytes mdl0_block(const std::vector<ModelSpec>& models) {
  std::vector<std::pair<std::string, Bytes>> items;
  for (const ModelSpec& m : models) items.push_back({m.name, model_bytes(m)});
  ByteWriter w;
  w.text("MDL0").u32(0).append(named_offsets(items, 8));
  w.set32(4, static_cast<std::uint32_t>(w.size()));
  return w.bytes;
}

namespace {

ByteWriter wave_bytes(const WaveSpec& wave) {
  ByteWriter w;
  const std::size_t words = wave.data.size() / 4;
  w.u8(wave.format).u8(wave.loops ? 1 : 0).u16(16756991 / wave.timer).u16(wave.timer).u16(wave.loop_words);
  w.u32(static_cast<std::uint32_t>(words - wave.loop_words)).append(wave.data);
  return w;
}

ByteWriter sound_header(const std::string& stamp, unsigned blocks) {
  ByteWriter w;
  w.text(stamp).u16(0xFEFF).u16(0x0100).u32(0).u16(16).u16(blocks);
  return w;
}

}  // namespace

namespace {

Bytes animation_bytes(const AnimationSpec& a) {
  ByteWriter w;
  w.u8('J').u8(a.variant ? 1 : 0).text("AC").u16(a.frames).u16(static_cast<std::uint32_t>(a.tracks.size()));
  w.u32(0).u32(0).u32(0);  // The lists of rotations, filled in below.
  for (std::size_t i = 0; i < a.tracks.size(); ++i) w.u16(0);
  w.align(4);
  struct Waiting {
    std::size_t at;  // The curve's second word.
    CurveSpec curve;
    bool rotation, scale;
  };
  std::vector<Waiting> waiting;
  for (std::size_t i = 0; i < a.tracks.size(); ++i) {
    const TrackSpec& track = a.tracks[i];
    unsigned flags = track.flags;
    if (track.flags == 0) flags = (track.translation.empty() ? 2u : 0u) | (track.rotation.empty() ? 0x40u : 0u) | (track.scale.empty() ? 0x200u : 0u);
    for (std::size_t n = 0; n < track.translation.size(); ++n) flags |= track.translation[n].constant ? 8u << n : 0;
    for (const CurveSpec& c : track.rotation) flags |= c.constant ? 0x100u : 0;
    for (std::size_t n = 0; n < track.scale.size(); ++n) flags |= track.scale[n].constant ? 0x800u << n : 0;
    w.set16(20 + i * 2, static_cast<std::uint32_t>(w.size()));
    w.u16(flags).u8(0).u8(static_cast<std::uint32_t>(i));
    const auto curve = [&](const CurveSpec& c, bool rotation, bool scale) {
      if (c.constant) {
        if (rotation) w.u16(static_cast<std::uint32_t>(c.samples[0])).u16(0);
        else w.fixed32(c.samples[0]);
        if (scale) w.fixed32(1 / c.samples[0]);
        return;
      }
      const unsigned end = c.end != 0 ? c.end : a.frames;
      w.u32(c.start | end << 16 | (c.narrow ? 2u << 28 : 0) | (c.keys.empty() ? c.step_code : 3u) << 30);
      waiting.push_back({w.size(), c, rotation, scale});
      w.u32(0);
    };
    for (const CurveSpec& c : track.translation) curve(c, false, false);
    for (const CurveSpec& c : track.rotation) curve(c, true, false);
    for (const CurveSpec& c : track.scale) curve(c, false, true);
  }
  // The variant has its one list of rotations before the samples; real files
  // say one more for the first.
  w.set32(12, static_cast<std::uint32_t>(w.size()) + (a.variant ? 1 : 0));
  w.append(a.pivots);
  w.set32(16, static_cast<std::uint32_t>(w.size()));
  w.append(a.rotations).align(4);
  for (const Waiting& c : waiting) {
    w.set32(c.at, static_cast<std::uint32_t>(w.size()));
    if (!c.curve.keys.empty()) {
      w.u16(static_cast<std::uint32_t>(c.curve.keys.size()));
      for (const auto& key : c.curve.keys) w.u16(key.first);
      for (const auto& key : c.curve.keys) w.u16(key.second);
      if (!c.rotation && !c.curve.narrow) w.align(4);
    }
    for (const double v : c.curve.samples) {
      if (c.rotation) w.u16(static_cast<std::uint32_t>(v));
      else if (c.curve.narrow) w.fixed16(v);
      else w.fixed32(v);
      if (!c.scale || !c.curve.keys.empty()) continue;
      if (c.curve.narrow) w.fixed16(1 / v);
      else w.fixed32(1 / v);
    }
    w.align(4);
  }
  return w.bytes;
}

}  // namespace

Bytes jnt0_block(const std::vector<AnimationSpec>& animations) {
  std::vector<std::pair<std::string, Bytes>> list;
  std::vector<Bytes> parts;
  std::size_t at = 8 + named_list_size(animations.size(), 4);
  for (const AnimationSpec& a : animations) {
    parts.push_back(animation_bytes(a));
    ByteWriter offset;
    offset.u32(static_cast<std::uint32_t>(at));
    list.push_back({a.name, offset.bytes});
    at += parts.back().size();
  }
  ByteWriter w;
  w.text("JNT0").u32(static_cast<std::uint32_t>(at)).append(named_list(list));
  for (const Bytes& part : parts) w.append(part);
  return w.bytes;
}

Bytes swar_file(const std::vector<WaveSpec>& waves) {
  ByteWriter w = sound_header("SWAR", 1);
  w.text("DATA").u32(0);
  for (int i = 0; i < 8; ++i) w.u32(0);
  w.u32(static_cast<std::uint32_t>(waves.size()));
  const std::size_t offsets = w.size();
  for (std::size_t i = 0; i < waves.size(); ++i) w.u32(0);
  for (std::size_t i = 0; i < waves.size(); ++i) {
    w.set32(offsets + i * 4, static_cast<std::uint32_t>(w.size()));
    w.append(wave_bytes(waves[i]).bytes);
  }
  w.set32(8, static_cast<std::uint32_t>(w.size()));
  w.set32(0x14, static_cast<std::uint32_t>(w.size() - 0x10));
  return w.bytes;
}

Bytes swav_file(const WaveSpec& wave) {
  ByteWriter w = sound_header("SWAV", 1);
  w.text("DATA").u32(static_cast<std::uint32_t>(wave.data.size() + 20)).append(wave_bytes(wave).bytes);
  w.set32(8, static_cast<std::uint32_t>(w.size()));
  return w.bytes;
}

Bytes strm_file(const StreamSpec& s) {
  ByteWriter w = sound_header("STRM", 2);
  w.text("HEAD").u32(0x50).u8(s.format).u8(s.loops ? 1 : 0).u8(s.channels).u8(0);
  w.u16(s.rate).u16(16756991 / s.rate).u32(s.loop_start).u32(s.frames).u32(0x68);
  w.u32(s.blocks).u32(s.block_bytes).u32(s.block_frames).u32(s.last_bytes).u32(s.last_frames);
  while (w.size() < 0x60) w.u8(0);
  w.text("DATA").u32(static_cast<std::uint32_t>(s.data.size() + 8)).append(s.data);
  w.set32(8, static_cast<std::uint32_t>(w.size()));
  return w.bytes;
}

Bytes sdat_file(const std::vector<std::pair<std::string, Bytes>>& wave_archives,
                const std::vector<std::pair<std::string, Bytes>>& streams) {
  // The two kinds are the fourth and the eighth of eight records, in the
  // names' block and in the infos'.
  const std::vector<std::pair<std::string, Bytes>>* kinds[8] = {nullptr, nullptr, nullptr, &wave_archives,
                                                                nullptr, nullptr, nullptr, &streams};
  ByteWriter names, infos, fat, files;
  names.text("SYMB").u32(0);
  infos.text("INFO").u32(0);
  for (ByteWriter* b : {&names, &infos})
    for (int i = 0; i < 14; ++i) b->u32(0);  // The eight records, and 24 bytes unused.
  std::uint32_t file = 0;
  for (std::size_t kind = 0; kind < 8; ++kind) {
    const std::size_t count = kinds[kind] == nullptr ? 0 : kinds[kind]->size();
    for (ByteWriter* b : {&names, &infos}) {
      b->set32(8 + kind * 4, static_cast<std::uint32_t>(b->size()));
      b->u32(static_cast<std::uint32_t>(count));
      const std::size_t list = b->size();
      for (std::size_t i = 0; i < count; ++i) b->u32(0);
      for (std::size_t i = 0; i < count; ++i) {
        b->set32(list + i * 4, static_cast<std::uint32_t>(b->size()));
        if (b == &names) b->text((*kinds[kind])[i].first).u8(0);
        else b->u16(file + static_cast<std::uint32_t>(i)).u16(0).u32(127).u32(0);
      }
      b->align(4);
    }
    file += static_cast<std::uint32_t>(count);
  }
  for (ByteWriter* b : {&names, &infos}) b->set32(4, static_cast<std::uint32_t>(b->size()));

  const std::size_t fat_size = 12 + file * 16;
  const std::size_t files_at = 0x40 + names.size() + infos.size() + fat_size;
  files.text("FILE").u32(0).u32(file).u32(0);
  fat.text("FAT ").u32(static_cast<std::uint32_t>(fat_size)).u32(file);
  for (const auto* kind : kinds) {
    if (kind == nullptr) continue;
    for (const auto& entry : *kind) {
      fat.u32(static_cast<std::uint32_t>(files_at + files.size())).u32(static_cast<std::uint32_t>(entry.second.size()));
      fat.u32(0).u32(0);
      files.append(entry.second).align(4);
    }
  }
  files.set32(4, static_cast<std::uint32_t>(files.size()));
  ByteWriter w;
  w.text("SDAT").u16(0xFEFF).u16(0x0100).u32(0).u16(0x40).u16(4);
  std::size_t at = 0x40;
  for (const ByteWriter* b : {&names, &infos, &fat, &files}) {
    w.u32(static_cast<std::uint32_t>(at)).u32(static_cast<std::uint32_t>(b->size()));
    at += b->size();
  }
  while (w.size() < 0x40) w.u8(0);
  w.append(names.bytes).append(infos.bytes).append(fat.bytes).append(files.bytes);
  w.set32(8, static_cast<std::uint32_t>(w.size()));
  return w.bytes;
}

}  // namespace bd_test
