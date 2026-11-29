// A wave of the game's: a sampled sound as the sound program finds it in
// main memory (the info of an SWAV in a loaded wave archive), decoded to
// 16-bit samples, for the asset dump (Debug, Dump assets).
//
// The info, 12 bytes: the format (0: 8-bit, 1: 16-bit, 2: compressed), whether
// it loops, its rate (16 bits), the timer it is played with at its own pitch
// (16 bits), the loop's start in 4-byte words (16 bits) and the words after it
// (32 bits; 22 used). The data follows. The sequence player reads the same
// fields (nds/sequence_player.cpp).
#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

#include "core/bytes.h"

namespace bd::nds {

struct Wave {
  static constexpr std::size_t kInfoBytes = 12;
  // The sound hardware's timer counts at half the second processor's clock
  // (33,513,982 a second): a timer of t gives this / (0x10000 - t) samples a
  // second. A wave's timer field is that 0x10000 - t.
  static constexpr std::uint32_t kTimerClock = 16756991;
  // At most what a channel can play: 0x3FFFFF words after the loop's start.
  static constexpr std::size_t kMostBytes = 0x40000 * 4 + 0x3FFFFF * 4;

  int format = 0;
  bool loops = false;
  int rate = 0;                 // Samples a second, from the timer.
  std::uint32_t loop_start = 0; // In samples.
  std::vector<std::int16_t> samples;
};

// Decodes the wave whose info is at `at` of `memory`. Nothing when the info
// makes no sense (an unknown format, no timer, no data) or the data runs past
// the end of `memory`. A compressed wave's 4-byte header (its first level and
// step index) is not a sample: its samples are the 4-bit values after it, as
// in the usual decoders, and its loop starts at the sample of the loop's word.
std::optional<Wave> decode_wave(ByteSpan memory, std::size_t at);

}  // namespace bd::nds
