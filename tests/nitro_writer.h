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

// The 3D engine's commands, packed four to a word as meshes hold them.
class MeshCommands {
 public:
  MeshCommands& add(unsigned command, const std::vector<std::uint32_t>& words = {});
  // A corner with 16 bits a coordinate; begins and ends of corner lists.
  MeshCommands& corner(double x, double y, double z);
  MeshCommands& begin(unsigned kind) { return add(0x40, {kind}); }
  MeshCommands& end() { return add(0x41); }
  Bytes bytes() const;

 private:
  std::vector<std::pair<unsigned, std::vector<std::uint32_t>>> commands_;
};

struct NodeSpec {
  std::string name;
  std::vector<double> translation = {};  // Three numbers, or none.
  // Nine numbers, row by row; or two, the numbers of a rotation about an
  // axis, with its form and signs (as in the flags, from bit 4); or none.
  std::vector<double> rotation = {};
  unsigned form_and_signs = 0;
  std::vector<double> scale = {};
};
struct MaterialSpec {
  std::string name, texture, palette;
  std::uint32_t diffuse_ambient = 0x7FFF, specular_emission = 0;
  std::uint32_t attributes = 0x001F0080;  // Opaque, the front drawn, no lights.
  std::uint32_t texture_word = 0;
  unsigned width = 8, height = 8;
  std::vector<double> texture_scale = {};  // Two numbers, or none.
  std::vector<double> texture_move = {};
  unsigned flags = 0;  // More of them (0x20: outlines).
};
struct MeshSpec {
  std::string name;
  Bytes commands;
};
struct ModelSpec {
  std::string name;
  std::vector<NodeSpec> nodes;
  std::vector<MaterialSpec> materials;
  std::vector<MeshSpec> meshes;
  Bytes drawing;  // The commands that draw it, without the last (1).
  // For mixed matrices: twelve numbers each, three rows of four.
  std::vector<std::array<double, 12>> inverse_binds = {};
  double up_scale = 1;
  unsigned scaling_rule = 0;
};
Bytes mdl0_block(const std::vector<ModelSpec>& models);

// A number that changes over an animation, by its samples: written as fixed
// point, or as they are for rotations.
struct CurveSpec {
  std::vector<double> samples;
  bool constant = false;  // The first sample is all there is.
  bool narrow = false;    // 16 bits each.
  // How the samples lie: `step_code` 0 to 2 (1, 2 or 4 frames apart), from
  // the frame `start` to `end` (0: the last).
  unsigned step_code = 0, start = 0, end = 0;
  // The variant's: a frame and the number of its sample (0x8000: every frame
  // up to the next key has one). Step code 3 then.
  std::vector<std::pair<unsigned, unsigned>> keys = {};
};
struct TrackSpec {
  // Three curves or none, one or none, three or none; what is not there gets
  // the flag that says so, or `flags` with its own.
  std::vector<CurveSpec> translation, rotation, scale;
  unsigned flags = 0;
};
struct AnimationSpec {
  std::string name;
  unsigned frames = 1;
  bool variant = false;  // The game's own (skeletal_animation.h).
  std::vector<TrackSpec> tracks = {};
  Bytes pivots = {}, rotations = {};  // The lists of rotations.
};
Bytes jnt0_block(const std::vector<AnimationSpec>& animations);

// A wave of a wave archive: its 12 bytes of info (nds/wave.h), then its data.
struct WaveSpec {
  unsigned format = 0;
  bool loops = false;
  unsigned timer = 760;
  unsigned loop_words = 0;
  Bytes data;  // Whole words.
};
Bytes swar_file(const std::vector<WaveSpec>& waves);
Bytes swav_file(const WaveSpec& wave);

// A stream, its samples as they are in the blocks: for each block, each
// channel's bytes after the other's.
struct StreamSpec {
  unsigned format = 0;
  bool loops = false;
  unsigned channels = 1, rate = 16000;
  unsigned loop_start = 0, frames = 0;
  unsigned block_bytes = 0, block_frames = 0, last_bytes = 0, last_frames = 0, blocks = 1;
  Bytes data;
};
Bytes strm_file(const StreamSpec& stream);

// A sound archive (SDAT) with these wave archives and streams, by name.
Bytes sdat_file(const std::vector<std::pair<std::string, Bytes>>& wave_archives,
                const std::vector<std::pair<std::string, Bytes>>& streams);

}  // namespace bd_test
