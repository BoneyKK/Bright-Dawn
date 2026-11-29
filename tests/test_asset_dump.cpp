// The asset dump (debug/asset_dump.h) and its parts: the Ogg Vorbis and PNG
// writers, and the decoder of the game's waves. Made-up sounds and
// pictures only.
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

#include "audio/ogg_writer.h"
#include "audio/vorbis_file.h"
#include "debug/asset_dump.h"
#include "gfx/png_file.h"
#include "nds/wave.h"
#include "temp_dir.h"
#include "test.h"

namespace {

std::vector<std::int16_t> sine(std::size_t frames, int channels, double cycles_per_frame, double level) {
  std::vector<std::int16_t> out(frames * static_cast<std::size_t>(channels));
  for (std::size_t f = 0; f < frames; ++f)
    for (int c = 0; c < channels; ++c)
      out[f * static_cast<std::size_t>(channels) + static_cast<std::size_t>(c)] =
          static_cast<std::int16_t>(std::lround(std::sin(6.283185307179586 * cycles_per_frame * static_cast<double>(f)) * level * 32767.0));
  return out;
}

std::size_t files_in(const std::filesystem::path& folder) {
  std::error_code ec;
  if (!std::filesystem::is_directory(folder, ec)) return 0;
  std::size_t n = 0;
  for (const auto& e : std::filesystem::directory_iterator(folder)) n += e.is_regular_file() ? 1 : 0;
  return n;
}

// A wave's 12 bytes of info, then its data.
std::vector<std::uint8_t> wave_bytes(int format, bool loops, std::uint16_t timer, std::uint16_t loop_words,
                                     std::uint32_t after_words, const std::vector<std::uint8_t>& data) {
  std::vector<std::uint8_t> m = {static_cast<std::uint8_t>(format), static_cast<std::uint8_t>(loops ? 1 : 0), 0, 0,
                                 static_cast<std::uint8_t>(timer), static_cast<std::uint8_t>(timer >> 8),
                                 static_cast<std::uint8_t>(loop_words), static_cast<std::uint8_t>(loop_words >> 8),
                                 static_cast<std::uint8_t>(after_words), static_cast<std::uint8_t>(after_words >> 8),
                                 static_cast<std::uint8_t>(after_words >> 16), 0};
  m.insert(m.end(), data.begin(), data.end());
  return m;
}

}  // namespace

TEST(ogg_writer_writes_a_file_stb_vorbis_reads_back_with_its_tags) {
  bd_test::TempDir dir;
  const std::filesystem::path file = dir.path() / "tone.ogg";
  constexpr std::size_t kFrames = 22050;
  const std::vector<std::int16_t> tone = sine(kFrames, 2, 440.0 / 22050.0, 0.5);
  REQUIRE(bd::audio::write_ogg(file, tone.data(), kFrames, 2, 22050, {{"LOOPSTART", "100"}, {"LOOPLENGTH", "2000"}}).ok());
  CHECK(!std::filesystem::exists(dir.path() / "tone.ogg.part"));
  auto opened = bd::audio::VorbisFile::open(file);
  REQUIRE(opened.ok());
  bd::audio::VorbisFile& v = *opened.value();
  CHECK(v.rate() == 22050);
  CHECK(v.channels() == 2);
  CHECK(v.length() == kFrames);
  CHECK(v.tags().at("LOOPSTART") == "100");
  CHECK(v.tags().at("LOOPLENGTH") == "2000");
  // The sound is the sound written, near enough for a lossy encoder.
  std::vector<float> back(kFrames * 2);
  REQUIRE(v.read(back.data(), kFrames) == kFrames);
  double error = 0, signal = 0;
  for (std::size_t i = 2000; i < kFrames * 2 - 2000; ++i) {
    const double want = tone[i] / 32768.0;
    error += (back[i] - want) * (back[i] - want);
    signal += want * want;
  }
  CHECK(error < signal * 0.01);  // Better than 20 dB.
}

TEST(ogg_writer_refuses_no_sound_and_wrong_channels) {
  bd_test::TempDir dir;
  const std::vector<std::int16_t> one = {0, 0};
  CHECK(!bd::audio::write_ogg(dir.path() / "a.ogg", one.data(), 0, 1, 22050, {}).ok());
  CHECK(!bd::audio::write_ogg(dir.path() / "b.ogg", one.data(), 1, 3, 22050, {}).ok());
  CHECK(files_in(dir.path()) == 0);
}

TEST(png_writer_makes_a_png_of_the_size_asked) {
  const std::vector<std::uint32_t> pixels = {0xFF0000FFu, 0xFF00FF00u, 0x80FF0000u, 0x00000000u, 0xFFFFFFFFu, 0xFF123456u};
  const std::vector<std::uint8_t> png = bd::gfx::png_bytes(3, 2, pixels.data());
  REQUIRE(png.size() > 33);
  const std::uint8_t signature[8] = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
  for (int i = 0; i < 8; ++i) CHECK(png[static_cast<std::size_t>(i)] == signature[i]);
  // IHDR: width and height, big-endian; 8 bits of RGBA (colour type 6).
  CHECK(png[12] == 'I' && png[13] == 'H' && png[14] == 'D' && png[15] == 'R');
  CHECK(png[19] == 3 && png[23] == 2 && png[24] == 8 && png[25] == 6);
  bd_test::TempDir dir;
  REQUIRE(bd::gfx::write_png(dir.path() / "t.png", 3, 2, pixels.data()).ok());
  CHECK(std::filesystem::file_size(dir.path() / "t.png") == png.size());
  CHECK(!bd::gfx::write_png(dir.path() / "none.png", 0, 2, pixels.data()).ok());
}

TEST(wave_decoder_reads_8_and_16_bit_waves_and_their_loops) {
  // 8-bit, looping from word 1: 8 samples, the loop at sample 4.
  const std::vector<std::uint8_t> eight = wave_bytes(0, true, 760, 1, 1, {0x00, 0x7F, 0x80, 0xFF, 1, 2, 3, 4});
  auto w = bd::nds::decode_wave(eight, 0);
  REQUIRE(w.has_value());
  CHECK(w->rate == 22049);  // 16,756,991 / 760, rounded.
  CHECK(w->loops && w->loop_start == 4);
  REQUIRE(w->samples.size() == 8);
  CHECK(w->samples[1] == 0x7F00 && w->samples[2] == -0x8000 && w->samples[3] == -0x100);
  // 16-bit, not looping: its loop start is 0 whatever the info says.
  const std::vector<std::uint8_t> sixteen = wave_bytes(1, false, 1000, 1, 1, {0x34, 0x12, 0x00, 0x80, 1, 0, 2, 0});
  w = bd::nds::decode_wave(sixteen, 0);
  REQUIRE(w.has_value());
  CHECK(!w->loops && w->loop_start == 0);
  REQUIRE(w->samples.size() == 4);
  CHECK(w->samples[0] == 0x1234 && w->samples[1] == -0x8000 && w->samples[3] == 2);
  // Data past the end, no timer, or the square-wave format: nothing.
  CHECK(!bd::nds::decode_wave(wave_bytes(0, false, 760, 0, 3, {1, 2, 3, 4}), 0).has_value());
  CHECK(!bd::nds::decode_wave(wave_bytes(0, false, 0, 0, 1, {1, 2, 3, 4}), 0).has_value());
  CHECK(!bd::nds::decode_wave(wave_bytes(3, false, 760, 0, 1, {1, 2, 3, 4}), 0).has_value());
}

TEST(wave_decoder_decodes_adpcm_as_the_sound_hardware) {
  // The header: level 0, index 0. Then 0x7 (up 11, index 8) and 0x8 (down
  // 16 / 8 = 2, index 7), then zeros.
  const std::vector<std::uint8_t> adpcm = wave_bytes(2, true, 760, 2, 0, {0, 0, 0, 0, 0x87, 0, 0, 0});
  auto w = bd::nds::decode_wave(adpcm, 0);
  REQUIRE(w.has_value());
  REQUIRE(w->samples.size() == 8);
  CHECK(w->samples[0] == 11);
  CHECK(w->samples[1] == 9);
  // The loop's word 2 is the second word of data, after the 4-byte header:
  // sample (8 - 4) * 2.
  CHECK(w->loop_start == 8);
}

TEST(asset_dump_writes_each_texture_and_wave_once) {
  bd_test::TempDir dir;
  {
    bd::debug::AssetDump dump(dir.path());
    dump.set_kinds(true, true);
    const std::vector<std::uint32_t> red(8 * 4, 0xFF0000FFu), blue(8 * 4, 0xFFFF0000u);
    dump.texture(8, 4, red);
    dump.texture(8, 4, red);
    dump.texture(8, 4, blue);
    std::vector<std::uint8_t> memory(64, 0);
    const std::vector<std::uint8_t> wave = wave_bytes(0, true, 760, 1, 1, {10, 20, 30, 40, 50, 60, 70, 80});
    std::copy(wave.begin(), wave.end(), memory.begin() + 16);
    dump.wave(memory, 16);
    dump.wave(memory, 16);
    dump.flush();
    CHECK(dump.counts().textures == 2);
    CHECK(dump.counts().sounds == 1);
  }
  CHECK(files_in(dir.path() / "textures") == 2);
  REQUIRE(files_in(dir.path() / "sounds") == 1);
  const auto file = std::filesystem::directory_iterator(dir.path() / "sounds")->path();
  CHECK(file.filename().string().find("_22049hz.ogg") != std::string::npos);
  auto opened = bd::audio::VorbisFile::open(file);
  REQUIRE(opened.ok());
  CHECK(opened.value()->tags().at("LOOPSTART") == "4");
  CHECK(opened.value()->tags().at("LOOPLENGTH") == "4");
  CHECK(opened.value()->tags().at("DS_RATE") == "22049");
}

TEST(asset_dump_holds_a_slow_wave_at_a_rate_the_encoder_takes) {
  bd_test::TempDir dir;
  bd::debug::AssetDump dump(dir.path());
  dump.set_kinds(false, true);
  // 16,756,991 / 4,190 = 3,999 a second: each sample held 3 times.
  std::vector<std::uint8_t> memory = wave_bytes(0, true, 4190, 1, 1, {10, 20, 30, 40, 50, 60, 70, 80});
  dump.wave(memory, 0);
  dump.flush();
  REQUIRE(dump.counts().sounds == 1);
  const auto file = std::filesystem::directory_iterator(dir.path() / "sounds")->path();
  auto opened = bd::audio::VorbisFile::open(file);
  REQUIRE(opened.ok());
  CHECK(opened.value()->rate() == 3999 * 3);
  CHECK(opened.value()->length() == 24);
  CHECK(opened.value()->tags().at("LOOPSTART") == "12");
}

TEST(asset_dump_records_a_sequence_from_its_channels_until_it_ends) {
  bd_test::TempDir dir;
  bd::debug::AssetDump dump(dir.path());
  dump.set_kinds(false, true);
  dump.sequence(3, "SEQ_TEST", 0x02100000, false);
  dump.sequence(4, "SEQ_REPLACED", 0x02200000, true);  // Silent: not recorded.
  bd::debug::AssetDump::ChannelLevels levels{};
  std::array<int, bd::debug::AssetDump::kChannels> players{};
  players.fill(-1);
  players[5] = 3;
  players[6] = 4;
  players[7] = 3;
  // Silence first (cut), then 0.5 s of sound on channels 5 and 7.
  for (int i = 0; i < 1000; ++i) dump.channels(levels, players);
  for (int i = 0; i < bd::debug::AssetDump::kMusicRate / 2; ++i) {
    const float s = 0.25f * std::sin(static_cast<float>(i) * 0.05f);
    levels[5] = {s, 0.0f};
    levels[6] = {0.9f, 0.9f};
    levels[7] = {0.0f, s};
    dump.channels(levels, players);
  }
  dump.update(1u << 3 | 1u << 4);  // Both still busy.
  dump.flush();
  CHECK(dump.counts().music == 0);
  dump.update(0);  // Both ended.
  dump.flush();
  CHECK(dump.counts().music == 1);
  CHECK(files_in(dir.path() / "music") == 1);
  auto opened = bd::audio::VorbisFile::open(dir.path() / "music" / "SEQ_TEST.ogg");
  REQUIRE(opened.ok());
  CHECK(opened.value()->rate() == bd::debug::AssetDump::kMusicRate);
  CHECK(opened.value()->channels() == 2);
  // The leading silence cut: about half a second.
  const auto length = static_cast<long long>(opened.value()->length());
  CHECK(std::abs(length - bd::debug::AssetDump::kMusicRate / 2) < 64);
  // Played again: not recorded again.
  dump.sequence(3, "SEQ_TEST", 0x02100000, false);
  levels[5] = {0.5f, 0.5f};
  for (int i = 0; i < 1000; ++i) dump.channels(levels, players);
  dump.update(0);
  dump.flush();
  CHECK(dump.counts().music == 1);
}
