#include "nds/wave.h"

#include <algorithm>

#include "nds/adpcm.h"

namespace bd::nds {

namespace {

std::uint32_t little(ByteSpan m, std::size_t at, unsigned bytes) {
  std::uint32_t v = 0;
  for (unsigned i = 0; i < bytes; ++i) v |= static_cast<std::uint32_t>(m[at + i]) << (8 * i);
  return v;
}

}  // namespace

std::optional<Wave> decode_wave(ByteSpan memory, std::size_t at) {
  if (at > memory.size() || memory.size() - at < Wave::kInfoBytes) return std::nullopt;
  Wave w;
  w.format = memory[at] & 3;
  w.loops = memory[at + 1] != 0;
  const std::uint32_t timer = little(memory, at + 4, 2);
  const std::uint32_t loop_words = little(memory, at + 6, 2);
  const std::uint32_t after_words = little(memory, at + 8, 4) & 0x3FFFFF;
  if (w.format == 3 || timer == 0) return std::nullopt;
  w.rate = static_cast<int>((Wave::kTimerClock + timer / 2) / timer);
  const std::size_t data = at + Wave::kInfoBytes;
  const std::size_t bytes = (std::size_t{loop_words} + after_words) * 4;
  if (bytes == 0 || data > memory.size() || memory.size() - data < bytes) return std::nullopt;
  const std::size_t loop_byte = std::size_t{loop_words} * 4;
  switch (w.format) {
    case 0:
      w.samples.resize(bytes);
      for (std::size_t i = 0; i < bytes; ++i)
        w.samples[i] = static_cast<std::int16_t>(static_cast<std::int8_t>(memory[data + i]) * 256);
      w.loop_start = static_cast<std::uint32_t>(loop_byte);
      break;
    case 1:
      w.samples.resize(bytes / 2);
      for (std::size_t i = 0; i < bytes / 2; ++i)
        w.samples[i] = static_cast<std::int16_t>(little(memory, data + i * 2, 2));
      w.loop_start = static_cast<std::uint32_t>(loop_byte / 2);
      break;
    default: {
      if (bytes <= 4) return std::nullopt;
      const std::uint32_t header = little(memory, data, 4);
      std::int32_t value = static_cast<std::int16_t>(header);
      int index = std::min(static_cast<int>((header >> 16) & 0x7F), 88);
      w.samples.reserve((bytes - 4) * 2);
      for (std::size_t i = 4; i < bytes; ++i) {
        const std::uint8_t b = memory[data + i];
        adpcm::step(value, index, b & 0xF);
        w.samples.push_back(static_cast<std::int16_t>(value));
        adpcm::step(value, index, b >> 4);
        w.samples.push_back(static_cast<std::int16_t>(value));
      }
      w.loop_start = static_cast<std::uint32_t>(loop_byte > 4 ? (loop_byte - 4) * 2 : 0);
      break;
    }
  }
  if (!w.loops) w.loop_start = 0;
  return w;
}

}  // namespace bd::nds
