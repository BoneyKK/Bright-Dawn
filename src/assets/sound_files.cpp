#include "assets/sound_files.h"

#include <algorithm>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "assets/nitro_file.h"
#include "nds/adpcm.h"
#include "nds/wave.h"

namespace bd::assets {
namespace {

Error corrupt(const std::string& what) { return Error{ErrorCode::Corrupt, what}; }

// The parts of a sound file: a header of 16 bytes, then the tag and size of
// its first block.
bool sound_file(CheckedReader& r, std::string_view stamp, std::string_view block) {
  return r.has(0, 0x18) && r.tag(0, stamp) && r.u16(4) == 0xFEFF && r.tag(0x10, block);
}

constexpr std::size_t kStreamData = 0x28;  // Where its header says where the samples start.

}  // namespace

Result<std::vector<std::size_t>> wave_archive_offsets(ByteSpan swar) {
  // After the block's tag and size 32 bytes for the program's use, then how
  // many waves, and where each is from the file's start.
  CheckedReader r(swar);
  if (!sound_file(r, "SWAR", "DATA")) return corrupt("not a wave archive");
  const std::uint32_t count = r.u32(0x38);
  if (r.failed() || !r.has(0x3C, std::uint64_t{count} * 4)) return corrupt("wave archive: its list runs past the end");
  std::vector<std::size_t> offsets(count);
  for (std::uint32_t i = 0; i < count; ++i) offsets[i] = r.u32(0x3C + std::uint64_t{i} * 4);
  return offsets;
}

Result<Sound> sound_at(ByteSpan swar, std::size_t offset) {
  std::optional<nds::Wave> wave = nds::decode_wave(swar, offset);
  if (!wave || wave->samples.empty()) return corrupt("a wave that makes no sense or runs past the end");
  Sound sound;
  sound.rate = wave->rate;
  sound.loops = wave->loops;
  sound.loop_start = wave->loop_start;
  sound.samples = std::move(wave->samples);
  return sound;
}

Result<Sound> read_wave_file(ByteSpan swav) {
  CheckedReader r(swav);
  if (!sound_file(r, "SWAV", "DATA")) return corrupt("not a wave file");
  return sound_at(swav, 0x18);
}

Result<Sound> read_stream(ByteSpan strm) {
  CheckedReader r(strm);
  if (!sound_file(r, "STRM", "HEAD")) return corrupt("not a stream");
  const unsigned format = r.u8(0x18);  // 0: 8 bits, 1: 16 bits, 2: compressed.
  Sound sound;
  sound.loops = r.u8(0x19) != 0;
  sound.channels = r.u8(0x1A);
  sound.rate = r.u16(0x1C);
  sound.loop_start = r.u32(0x20);
  const std::uint32_t frames = r.u32(0x24);
  const std::uint64_t data = r.u32(kStreamData);
  // Blocks, each with a channel's part after the other's; the last is
  // shorter.
  const std::uint32_t blocks = r.u32(0x2C), block_bytes = r.u32(0x30), block_frames = r.u32(0x34);
  const std::uint32_t last_bytes = r.u32(0x38), last_frames = r.u32(0x3C);
  if (r.failed()) return corrupt("stream: its header runs past the end");
  if (format > 2 || sound.channels < 1 || sound.channels > 2 || sound.rate == 0 || blocks == 0)
    return corrupt("stream: a header that makes no sense");
  const auto channels = static_cast<std::uint64_t>(sound.channels);
  const auto holds = [format](std::uint32_t bytes) {
    if (format == 2) return bytes < 4 ? 0 : (std::uint64_t{bytes} - 4) * 2;
    return std::uint64_t{bytes} / (format + 1);
  };
  if (block_frames > holds(block_bytes) || last_frames > holds(last_bytes) || (blocks > 1 && block_frames == 0) ||
      std::uint64_t{blocks - 1} * block_frames + last_frames < frames || frames == 0)
    return corrupt("stream: blocks that do not hold its samples");
  // Checked as a whole: every block's bytes are then in the file, and there
  // are not more samples than twice its size.
  if (!r.has(data, (std::uint64_t{blocks - 1} * block_bytes + last_bytes) * channels))
    return corrupt("stream: its samples run past the end");

  sound.samples.assign(static_cast<std::size_t>(frames * channels), 0);
  for (std::uint64_t channel = 0; channel < channels; ++channel) {
    std::uint64_t frame = 0;
    for (std::uint32_t block = 0; block < blocks && frame < frames; ++block) {
      const bool last = block == blocks - 1;
      const std::uint64_t at = data + std::uint64_t{block} * block_bytes * channels + channel * (last ? last_bytes : block_bytes);
      const std::uint64_t count = std::min<std::uint64_t>(last ? last_frames : block_frames, frames - frame);
      // Each block of compressed samples starts anew.
      std::int32_t value = format == 2 ? static_cast<std::int16_t>(r.u16(at)) : 0;
      int index = format == 2 ? std::min(r.u16(at + 2) & 0x7F, 88) : 0;
      for (std::uint64_t i = 0; i < count; ++i, ++frame) {
        if (format == 0) {
          value = static_cast<std::int8_t>(r.u8(at + i)) * 256;
        } else if (format == 1) {
          value = static_cast<std::int16_t>(r.u16(at + i * 2));
        } else {
          nds::adpcm::step(value, index, (r.u8(at + 4 + i / 2) >> (i % 2 * 4)) & 0xFu);
        }
        sound.samples[static_cast<std::size_t>(frame * channels + channel)] = static_cast<std::int16_t>(value);
      }
    }
  }
  if (!sound.loops || sound.loop_start >= frames) {
    sound.loops = false;
    sound.loop_start = 0;
  }
  return sound;
}

std::vector<std::uint8_t> wav_bytes(const Sound& sound) {
  std::vector<std::uint8_t> out;
  const auto put = [&out](std::uint64_t v, unsigned bytes) {
    for (unsigned i = 0; i < bytes; ++i) out.push_back(i < 8 ? static_cast<std::uint8_t>(v >> (8 * i)) : std::uint8_t{0});
  };
  const auto tag = [&out](const char* four) { out.insert(out.end(), four, four + 4); };
  const auto rate = static_cast<std::uint32_t>(sound.rate);
  const auto channels = static_cast<std::uint32_t>(sound.channels);
  const std::size_t data = sound.samples.size() * 2, loop = sound.loops ? 8 + 60 : 0;
  tag("RIFF");
  put(4 + 24 + loop + 8 + data, 4);
  tag("WAVE");
  tag("fmt ");
  put(16, 4);
  put(1, 2);  // Samples as such.
  put(channels, 2);
  put(rate, 4);
  put(rate * channels * 2, 4);
  put(channels * 2, 2);
  put(16, 2);
  if (sound.loops) {
    tag("smpl");
    put(60, 4);
    put(0, 8);  // Maker and product.
    put(1000000000 / std::max(rate, 1u), 4);  // A sample's length in nanoseconds.
    put(60, 4);  // The key it was sampled at: the middle C, which means nothing here.
    put(0, 12);
    put(1, 4);  // One loop.
    put(0, 4);
    put(0, 8);  // Its number; forwards.
    put(sound.loop_start, 4);
    put(sound.frames() - 1, 4);  // The last frame it plays.
    put(0, 8);  // For ever.
  }
  tag("data");
  put(data, 4);
  for (const std::int16_t s : sound.samples) put(static_cast<std::uint16_t>(s), 2);
  return out;
}

}  // namespace bd::assets
