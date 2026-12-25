// The game's sampled sounds, from its sound archive: the waves of a wave
// archive (SWAR), a wave in a file of its own (SWAV) and streams (STRM), as
// 16-bit samples; and a WAV file to keep them in.
//
// The waves' format is the one the sequence player reads (nds/wave.h, which
// decodes them); the files around them are documented as the "Nitro Composer
// File" formats. All 762 waves and 45 streams of the game decode. Many of its
// long waves (the "STRMSEF" archives) drift away from the middle, up to the
// limit: whatever compressed them rounded differently from the console, which
// plays them with the same drift. They are given as the console plays them.
#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

#include "core/bytes.h"
#include "core/result.h"

namespace bd::assets {

struct Sound {
  int rate = 0;
  int channels = 1;
  bool loops = false;
  std::uint32_t loop_start = 0;       // In frames (one sample of each channel).
  std::vector<std::int16_t> samples;  // The channels' samples in turn.

  std::size_t frames() const { return samples.size() / static_cast<std::size_t>(channels); }
};

// Where each wave of a wave archive is, for sound_at(). 0: a number without
// a wave.
Result<std::vector<std::size_t>> wave_archive_offsets(ByteSpan swar);
Result<Sound> sound_at(ByteSpan swar, std::size_t offset);

Result<Sound> read_wave_file(ByteSpan swav);

// A stream: one or two channels, in blocks. Its loop goes from its start
// point to the end.
Result<Sound> read_stream(ByteSpan strm);

// The sound as a WAV file, its loop in the "smpl" chunk, which most sound
// programs read.
std::vector<std::uint8_t> wav_bytes(const Sound& sound);

}  // namespace bd::assets
