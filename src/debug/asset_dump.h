// The asset dump (launcher, Debug, Dump assets): while the game runs, what
// it uses is written to files in the user data folder's "dumps" folder:
//
// - textures/: each 3D texture, the first time its contents are seen, as a
//   PNG file, as the polygon renderer decodes it (nds/polygon_renderer.h):
//   <hash>_<width>x<height>.png.
// - sounds/: each sampled sound (wave) a sequence plays, decoded from main
//   memory (nds/wave.h), as an Ogg Vorbis file at its own rate, with its
//   loop in LOOPSTART and LOOPLENGTH (as music_pack.h reads them):
//   <hash>_<rate>hz.ogg.
// - music/: each sequence (music, and the sound effects that are
//   sequences), recorded from the channels its notes play on, as the sound
//   hardware mixes them (at full precision, with the interpolation chosen),
//   from its start until it stops, or for kMostMusicSeconds: <name>.ogg, by
//   its name in the sound archive (SEQ_MAP1.ogg), the name a replacement
//   for it is looked for under. A sequence whose music is replaced plays
//   silently, so it is not recorded.
//
// Everything is made from the player's ROM, on their computer, and stays
// there. Files are written by a thread of their own, so the game does not
// wait for the encoders. A file that is there already is not written again.
#pragma once

#include <array>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_set>
#include <vector>

#include "core/bytes.h"

namespace bd::debug {

class AssetDump {
 public:
  static constexpr unsigned kPlayers = 16;
  static constexpr unsigned kChannels = 16;
  // The sound hardware's rate: the system clock (33,513,982 Hz) / 1,024.
  static constexpr int kMusicRate = 32728;
  // A sequence that loops plays for ever: its recording ends here.
  static constexpr int kMostMusicSeconds = 300;
  // Each channel's part of an output sample, left and right
  // (nds::SoundHardware::ChannelLevels), 1 being full scale.
  using ChannelLevels = std::array<std::array<float, 2>, kChannels>;

  struct Counts {
    std::uint64_t textures = 0, sounds = 0, music = 0;  // Files written.
    std::uint64_t failed = 0;                           // Files that could not be.
  };

  // `folder`: the dumps folder (dump_folder()).
  explicit AssetDump(std::filesystem::path folder);
  // Ends the recordings (writing them) and writes what is waiting.
  ~AssetDump();
  AssetDump(const AssetDump&) = delete;
  AssetDump& operator=(const AssetDump&) = delete;

  void set_kinds(bool textures, bool sounds);
  bool textures() const { return textures_; }
  bool sounds() const { return sounds_; }

  // A texture the polygon renderer decoded (red in the low byte).
  void texture(int width, int height, const std::vector<std::uint32_t>& rgba);
  // A note of a sampled instrument begins: its wave's info is at `at` of
  // main memory.
  void wave(ByteSpan memory, std::size_t at);
  // A sequence is prepared on `player`, named `name` (empty: not known; it
  // is then named by `fallback`, a number from its data). `silent`: its
  // music is replaced, so it plays silently.
  void sequence(unsigned player, const std::string& name, std::uint32_t fallback, bool silent);
  // Each output sample: each channel's levels, and the player whose note
  // each channel plays (-1: none).
  void channels(const ChannelLevels& levels, const std::array<int, kChannels>& players);
  // Each frame: which players are still busy with a sequence (prepared or
  // playing), one bit each. A recording on a player that is not ends.
  void update(std::uint32_t busy_players);
  // Ends every recording now (written if it holds sound).
  void finish_recordings();
  // Waits until every file asked for so far is written (for tests).
  void flush();

  Counts counts() const;
  const std::filesystem::path& folder() const { return folder_; }

 private:
  struct Recording {
    bool on = false;
    std::string name;
    std::vector<std::int16_t> stereo;
  };

  void finish(unsigned player);
  void queue(std::function<void()> job);
  void work();
  void note_written(std::uint64_t Counts::*which, bool ok);

  std::filesystem::path folder_;
  bool textures_ = false, sounds_ = false;
  std::unordered_set<std::uint64_t> textures_seen_, waves_seen_, wave_keys_seen_;
  std::unordered_set<std::string> music_seen_;
  std::array<Recording, kPlayers> recordings_{};
  std::uint32_t recording_ = 0;  // Players with a recording on, one bit each.

  mutable std::mutex mutex_;
  std::condition_variable wake_, idle_;
  std::deque<std::function<void()>> jobs_;
  bool busy_ = false, stopping_ = false;
  Counts counts_;
  std::thread thread_;
};

// The dumps folder in the user data folder (empty if there is none).
std::filesystem::path dump_folder(const std::filesystem::path& user_data);

}  // namespace bd::debug
