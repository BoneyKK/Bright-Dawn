// Writes sound to an Ogg Vorbis file, by libvorbis (fetched by the build,
// CMakeLists.txt, bd_vorbis_encoder). For the asset dump (Debug, Dump
// assets); only this file's .cpp sees the library.
#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <utility>
#include <vector>

#include "core/result.h"

namespace bd::audio {

// A comment of the file: a name ("LOOPSTART") and its value ("4096").
using OggTag = std::pair<std::string, std::string>;

// Variable bit rate quality, from -0.1 (smallest) to 1 (best). 0.6 is about
// 160 kilobits a second for 44,100 samples of stereo a second, far above
// what the DS's sounds hold.
inline constexpr float kOggQuality = 0.6f;

// Encodes `frames` frames of `channels` interleaved samples (1 or 2) at
// `rate` samples a second. The file is written to a ".part" file beside it
// first and renamed at the end, so no half-written file is left. Fails for
// a rate libvorbis has no setting for (fewer than about 8,000 a second) and
// for no frames.
Status write_ogg(const std::filesystem::path& file, const std::int16_t* samples, std::size_t frames, int channels,
                 int rate, const std::vector<OggTag>& tags, float quality = kOggQuality);

// The lowest rate write_ogg() is sure to take.
inline constexpr int kLowestOggRate = 8000;

}  // namespace bd::audio
