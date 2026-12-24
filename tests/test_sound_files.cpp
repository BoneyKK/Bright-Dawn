// The game's sampled sounds (assets/sound_files.h) and where the sound
// archive has them (rom/sdat.h), on files made up here (nitro_writer.h).
#include <cstring>
#include <string>
#include <vector>

#include "assets/sound_files.h"
#include "damage.h"
#include "nitro_writer.h"
#include "rom/sdat.h"
#include "test.h"

namespace {

using bd::assets::Sound;
using bd_test::Bytes;

using Samples = std::vector<std::int16_t>;

// Two channels in two blocks, the second shorter; 8 bits.
bd_test::StreamSpec stereo() {
  bd_test::StreamSpec s;
  s.channels = 2;
  s.loops = true;
  s.loop_start = 3;
  s.frames = 6;
  s.blocks = 2;
  s.block_bytes = s.block_frames = 4;
  s.last_bytes = 4;  // Filled up to a word, as real ones are.
  s.last_frames = 2;
  s.data = {1, 2, 3, 4, 101, 102, 103, 104, 5, 6, 0, 0, 105, 106, 0, 0};
  return s;
}

}  // namespace

TEST(wave_archive_gives_its_waves) {
  const Bytes file = bd_test::swar_file({{0, true, 760, 1, {0, 1, 2, 3, 0x80, 5, 6, 7}}, {1, false, 1000, 0, {0x34, 0x12, 0, 0x80}}});
  auto offsets = bd::assets::wave_archive_offsets(file);
  REQUIRE(offsets.ok() && offsets.value().size() == 2);
  auto one = bd::assets::sound_at(file, offsets.value()[0]);
  REQUIRE(one.ok());
  CHECK(one.value().loops && one.value().loop_start == 4 && one.value().rate == 22049 && one.value().samples.size() == 8);
  CHECK(one.value().samples[4] == -0x8000 && one.value().samples[7] == 0x700);
  auto two = bd::assets::sound_at(file, offsets.value()[1]);
  REQUIRE(two.ok());
  CHECK(two.value().samples == (Samples{0x1234, -0x8000}) && !two.value().loops);
  auto alone = bd::assets::read_wave_file(bd_test::swav_file({1, false, 1000, 0, {0x34, 0x12, 0, 0x80}}));
  REQUIRE(alone.ok());
  CHECK(alone.value().samples == two.value().samples);

  Bytes bad = file;
  bad[0x3B] = 0x40;  // More waves than there is room for.
  CHECK(!bd::assets::wave_archive_offsets(bad).ok());
  CHECK(!bd::assets::wave_archive_offsets(bd::ByteSpan(file).first(0x30)).ok());
  CHECK(!bd::assets::sound_at(file, file.size() - 4).ok());
  CHECK(!bd::assets::read_wave_file(file).ok());
}

TEST(stream_blocks_go_channel_by_channel) {
  auto sound = bd::assets::read_stream(bd_test::strm_file(stereo()));
  REQUIRE(sound.ok());
  const Sound& s = sound.value();
  CHECK(s.channels == 2 && s.rate == 16000 && s.loops && s.loop_start == 3 && s.frames() == 6);
  Samples want;
  for (int i = 1; i <= 6; ++i) want.insert(want.end(), {static_cast<std::int16_t>(i * 256), static_cast<std::int16_t>((100 + i) * 256)});
  CHECK(s.samples == want);

  // 16 bits, one block.
  bd_test::StreamSpec spec;
  spec.format = 1;
  spec.frames = spec.last_frames = 2;
  spec.last_bytes = 4;
  spec.data = {0x34, 0x12, 0, 0x80};
  sound = bd::assets::read_stream(bd_test::strm_file(spec));
  REQUIRE(sound.ok());
  CHECK(sound.value().samples == (Samples{0x1234, -0x8000}) && !sound.value().loops);

  // Compressed: every block starts with its own level and step. 7 goes up by
  // 11 from the smallest step, 8 then down by 2.
  spec = {};
  spec.format = 2;
  spec.blocks = 2;
  spec.block_bytes = 8;
  spec.block_frames = 8;
  spec.last_bytes = 8;
  spec.last_frames = 1;
  spec.frames = 9;
  spec.data = {0, 0, 0, 0, 0x87, 0, 0, 0, 0xE8, 0x03, 0, 0, 0x07, 0, 0, 0};
  sound = bd::assets::read_stream(bd_test::strm_file(spec));
  REQUIRE(sound.ok());
  REQUIRE(sound.value().samples.size() == 9);
  CHECK(sound.value().samples[0] == 11 && sound.value().samples[1] == 9 && sound.value().samples[8] == 1011);
}

TEST(stream_reports_damage) {
  const auto fails = [](const bd_test::StreamSpec& s) { return !bd::assets::read_stream(bd_test::strm_file(s)).ok(); };
  CHECK(!fails(stereo()));
  bd_test::StreamSpec s = stereo();
  s.blocks = 0xFFFFFFFF;
  CHECK(fails(s));
  s.block_bytes = s.block_frames = 0;
  CHECK(fails(s));
  s = stereo();
  s.frames = 7;  // More than its blocks hold.
  CHECK(fails(s));
  s = stereo();
  s.block_frames = 5;  // More than a block's bytes.
  CHECK(fails(s));
  s = stereo();
  s.data.pop_back();
  CHECK(fails(s));
  for (const unsigned channels : {0u, 3u}) {
    s = stereo();
    s.channels = channels;
    CHECK(fails(s));
  }
  CHECK(!bd::assets::read_stream({}).ok());
}

TEST(wav_file_holds_the_samples_and_the_loop) {
  Sound s;
  s.rate = 8000;
  s.channels = 2;
  s.samples = {1, -1, 2, -2, 3, -3};
  Bytes wav = bd::assets::wav_bytes(s);
  REQUIRE(wav.size() == 44 + 12);
  CHECK(std::memcmp(wav.data(), "RIFF", 4) == 0 && bd::le32(wav, 4) == wav.size() - 8);
  CHECK(bd::le16(wav, 22) == 2 && bd::le32(wav, 24) == 8000 && bd::le32(wav, 28) == 32000 && bd::le16(wav, 34) == 16);
  CHECK(std::memcmp(wav.data() + 36, "data", 4) == 0 && bd::le32(wav, 40) == 12 && bd::le16(wav, 46) == 0xFFFF);
  s.loops = true;
  s.loop_start = 1;
  wav = bd::assets::wav_bytes(s);
  REQUIRE(wav.size() == 44 + 68 + 12);
  CHECK(std::memcmp(wav.data() + 36, "smpl", 4) == 0 && bd::le32(wav, 40) == 60 && bd::le32(wav, 4) == wav.size() - 8);
  CHECK(bd::le32(wav, 44 + 28) == 1);  // One loop: from frame 1 to frame 2, the last.
  CHECK(bd::le32(wav, 44 + 36 + 8) == 1 && bd::le32(wav, 44 + 36 + 12) == 2);
  CHECK(std::memcmp(wav.data() + 104, "data", 4) == 0);
}

TEST(sdat_lists_its_wave_archives_and_streams) {
  const Bytes waves = bd_test::swar_file({{0, false, 760, 0, {1, 2, 3, 4}}}), stream = bd_test::strm_file(stereo());
  Bytes sdat = bd_test::sdat_file({{"WAVE_A", waves}, {"WAVE_B", waves}}, {{"STRM_A", stream}});
  auto archives = bd::rom::sdat_files(sdat, bd::rom::SdatFileKind::WaveArchive);
  auto streams = bd::rom::sdat_files(sdat, bd::rom::SdatFileKind::Stream);
  REQUIRE(archives.ok() && streams.ok());
  REQUIRE(archives.value().size() == 2 && streams.value().size() == 1);
  CHECK(archives.value()[1].index == 1 && archives.value()[1].name == "WAVE_B");
  CHECK(Bytes(archives.value()[1].data.begin(), archives.value()[1].data.end()) == waves);
  CHECK(streams.value()[0].name == "STRM_A" && streams.value()[0].data.size() == stream.size());
  CHECK(bd::rom::sdat_sequences(sdat).ok());

  for (const std::size_t kept : {0x20u, 0x60u, 0x100u, 0x180u})
    CHECK(!bd::rom::sdat_files(bd::ByteSpan(sdat).first(kept), bd::rom::SdatFileKind::WaveArchive).ok());
  bd_test::for_damaged_copies(sdat, 4000, 3, [](const Bytes& damaged) {
    for (const auto kind : {bd::rom::SdatFileKind::WaveArchive, bd::rom::SdatFileKind::Stream}) (void)bd::rom::sdat_files(damaged, kind);
    (void)bd::rom::sdat_sequences(damaged);
  });
}

TEST(sound_files_survive_random_damage) {
  bd_test::for_damaged_copies(bd_test::strm_file(stereo()), 4000, 4, [](const Bytes& damaged) {
    auto s = bd::assets::read_stream(damaged);
    if (s) (void)bd::assets::wav_bytes(s.value());
  });
  bd_test::for_damaged_copies(bd_test::swar_file({{2, true, 760, 1, bd_test::sample_data(64, 5)}, {0, false, 760, 0, {1, 2, 3, 4}}}), 4000, 5,
                              [](const Bytes& damaged) {
                                auto offsets = bd::assets::wave_archive_offsets(damaged);
                                if (!offsets) return;
                                for (const std::size_t at : offsets.value()) (void)bd::assets::sound_at(damaged, at);
                              });
}
