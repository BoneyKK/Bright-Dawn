#include "debug/asset_dump.h"

#include <algorithm>
#include <bit>
#include <cinttypes>
#include <cmath>
#include <cstdio>
#include <optional>
#include <system_error>
#include <utility>

#include "audio/ogg_writer.h"
#include "core/log.h"
#include "core/utf8_path.h"
#include "gfx/png_file.h"
#include "nds/wave.h"

namespace bd::debug {

namespace {

// The FNV-1a hash.
constexpr std::uint64_t kHashStart = 0xCBF29CE484222325ull;
std::uint64_t hashed(std::uint64_t hash, std::uint64_t value) { return (hash ^ value) * 0x100000001B3ull; }
std::uint64_t hashed_bytes(std::uint64_t hash, const std::uint8_t* bytes, std::size_t size) {
  for (std::size_t i = 0; i < size; ++i) hash = hashed(hash, bytes[i]);
  return hash;
}

std::string hex(std::uint64_t value) {
  char text[17];
  std::snprintf(text, sizeof text, "%016" PRIx64, value);
  return text;
}

// A name that is safe as a file name: letters, digits, '_' and '-'.
std::string file_name(const std::string& name) {
  std::string out;
  for (char c : name) {
    const bool safe = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-';
    out.push_back(safe ? c : '_');
  }
  return out.empty() ? std::string("unnamed") : out;
}

bool there(const std::filesystem::path& file) {
  std::error_code ec;
  return std::filesystem::exists(file, ec);
}

std::int16_t sample(float level) {
  return static_cast<std::int16_t>(std::lround(std::clamp(level, -1.0f, 32767.0f / 32768.0f) * 32768.0f));
}

}  // namespace

std::filesystem::path dump_folder(const std::filesystem::path& user_data) {
  return user_data.empty() ? std::filesystem::path() : user_data / "dumps";
}

AssetDump::AssetDump(std::filesystem::path folder) : folder_(std::move(folder)) {
  thread_ = std::thread([this] { work(); });
}

AssetDump::~AssetDump() {
  finish_recordings();
  {
    std::lock_guard<std::mutex> lock(mutex_);
    stopping_ = true;
  }
  wake_.notify_all();
  thread_.join();
  const Counts c = counts();
  if (c.textures + c.sounds + c.music + c.failed > 0)
    log::info("dump", std::to_string(c.textures) + " textures, " + std::to_string(c.sounds) + " sounds and " +
                          std::to_string(c.music) + " pieces of music written to " + utf8(folder_) +
                          (c.failed > 0 ? "; " + std::to_string(c.failed) + " could not be" : ""));
}

void AssetDump::set_kinds(bool textures, bool sounds) {
  textures_ = textures;
  if (sounds_ && !sounds) finish_recordings();
  sounds_ = sounds;
}

void AssetDump::texture(int width, int height, const std::vector<std::uint32_t>& rgba) {
  if (!textures_ || width <= 0 || height <= 0 ||
      rgba.size() < static_cast<std::size_t>(width) * static_cast<std::size_t>(height))
    return;
  std::uint64_t hash = hashed(hashed(kHashStart, static_cast<std::uint64_t>(width)), static_cast<std::uint64_t>(height));
  for (std::uint32_t p : rgba) hash = hashed(hash, p);
  if (!textures_seen_.insert(hash).second) return;
  const std::filesystem::path file =
      folder_ / "textures" / (hex(hash) + "_" + std::to_string(width) + "x" + std::to_string(height) + ".png");
  queue([this, file, width, height, pixels = rgba] {
    if (there(file)) return;
    std::error_code ec;
    std::filesystem::create_directories(file.parent_path(), ec);
    const Status s = gfx::write_png(file, width, height, pixels.data());
    if (!s) log::warning("dump", s.error().message);
    note_written(&Counts::textures, s.ok());
  });
}

void AssetDump::wave(ByteSpan memory, std::size_t at) {
  if (!sounds_ || at > memory.size() || memory.size() - at < nds::Wave::kInfoBytes) return;
  // A quick look first: where it is, its info and its first bytes. Only a
  // wave not seen like that is decoded and hashed whole.
  const std::size_t look = std::min<std::size_t>(memory.size() - at, nds::Wave::kInfoBytes + 64);
  const std::uint64_t key = hashed_bytes(hashed(kHashStart, at), memory.data() + at, look);
  if (!wave_keys_seen_.insert(key).second) return;
  std::optional<nds::Wave> w = nds::decode_wave(memory, at);
  if (!w || w->samples.empty()) return;
  std::uint64_t hash = hashed(hashed(kHashStart, static_cast<std::uint64_t>(w->rate)), w->loop_start);
  hash = hashed_bytes(hash, reinterpret_cast<const std::uint8_t*>(w->samples.data()), w->samples.size() * 2);
  if (!waves_seen_.insert(hash).second) return;
  const std::filesystem::path file = folder_ / "sounds" / (hex(hash) + "_" + std::to_string(w->rate) + "hz.ogg");
  queue([this, file, wave = std::move(*w)] {
    if (there(file)) return;
    // A rate too low for the encoder: each sample is held for a whole
    // number of samples at a rate it takes, which is how the DS plays it
    // (without interpolation).
    const int times = (audio::kLowestOggRate + wave.rate - 1) / wave.rate;
    std::vector<std::int16_t> samples;
    samples.reserve(wave.samples.size() * static_cast<std::size_t>(times));
    for (std::int16_t s : wave.samples) samples.insert(samples.end(), static_cast<std::size_t>(times), s);
    std::vector<audio::OggTag> tags = {{"DS_RATE", std::to_string(wave.rate)},
                                       {"DS_FORMAT", wave.format == 0 ? "PCM8" : wave.format == 1 ? "PCM16" : "ADPCM"}};
    if (wave.loops) {
      const std::size_t start = static_cast<std::size_t>(wave.loop_start) * static_cast<std::size_t>(times);
      tags.push_back({"LOOPSTART", std::to_string(start)});
      tags.push_back({"LOOPLENGTH", std::to_string(samples.size() - std::min(start, samples.size()))});
    }
    std::error_code ec;
    std::filesystem::create_directories(file.parent_path(), ec);
    const Status s = audio::write_ogg(file, samples.data(), samples.size(), 1, wave.rate * times, tags);
    if (!s) log::warning("dump", s.error().message);
    note_written(&Counts::sounds, s.ok());
  });
}

void AssetDump::sequence(unsigned player, const std::string& name, std::uint32_t fallback, bool silent) {
  if (player >= kPlayers) return;
  if (recording_ & (1u << player)) finish(player);
  if (!sounds_) return;
  const std::string base = name.empty() ? "sequence_" + hex(fallback).substr(8) : file_name(name);
  if (silent) {
    if (music_seen_.insert(base).second)
      log::info("dump", base + " is replaced by the music pack, so it plays silently and is not recorded; switch "
                               "Replacement music off to dump it");
    return;
  }
  if (!music_seen_.insert(base).second || there(folder_ / "music" / (base + ".ogg"))) return;
  Recording& r = recordings_[player];
  r.on = true;
  r.name = base;
  r.stereo.clear();
  r.stereo.reserve(static_cast<std::size_t>(kMusicRate) * 2 * 10);
  recording_ |= 1u << player;
}

void AssetDump::channels(const ChannelLevels& levels, const std::array<int, kChannels>& players) {
  if (recording_ == 0) return;
  std::array<std::array<float, 2>, kPlayers> mixed{};
  for (unsigned c = 0; c < kChannels; ++c) {
    const int p = players[c];
    if (p < 0 || p >= static_cast<int>(kPlayers) || (recording_ & (1u << p)) == 0) continue;
    mixed[static_cast<std::size_t>(p)][0] += levels[c][0];
    mixed[static_cast<std::size_t>(p)][1] += levels[c][1];
  }
  constexpr std::size_t kMost = static_cast<std::size_t>(kMusicRate) * kMostMusicSeconds * 2;
  for (std::uint32_t left = recording_; left != 0; left &= left - 1) {
    const unsigned p = static_cast<unsigned>(std::countr_zero(left));
    Recording& r = recordings_[p];
    r.stereo.push_back(sample(mixed[p][0]));
    r.stereo.push_back(sample(mixed[p][1]));
    if (r.stereo.size() >= kMost) finish(p);
  }
}

void AssetDump::update(std::uint32_t busy_players) {
  for (std::uint32_t ended = recording_ & ~busy_players; ended != 0; ended &= ended - 1)
    finish(static_cast<unsigned>(std::countr_zero(ended)));
}

void AssetDump::finish_recordings() {
  for (std::uint32_t left = recording_; left != 0; left &= left - 1) finish(static_cast<unsigned>(std::countr_zero(left)));
}

void AssetDump::finish(unsigned player) {
  Recording& r = recordings_[player];
  recording_ &= ~(1u << player);
  if (!r.on) return;
  r.on = false;
  // Without the silence before the first note and after the last.
  std::size_t first = 0, last = r.stereo.size();
  while (first < last && r.stereo[first] == 0) ++first;
  while (last > first && r.stereo[last - 1] == 0) --last;
  first &= ~std::size_t{1};
  last += last & 1;
  if (last <= first) {
    // Nothing heard: it may be heard another time.
    music_seen_.erase(r.name);
    r.stereo = {};
    return;
  }
  std::vector<std::int16_t> stereo(r.stereo.begin() + static_cast<std::ptrdiff_t>(first),
                                   r.stereo.begin() + static_cast<std::ptrdiff_t>(last));
  r.stereo = {};
  const std::filesystem::path file = folder_ / "music" / (r.name + ".ogg");
  queue([this, file, stereo = std::move(stereo)] {
    if (there(file)) return;
    std::error_code ec;
    std::filesystem::create_directories(file.parent_path(), ec);
    const Status s = audio::write_ogg(file, stereo.data(), stereo.size() / 2, 2, kMusicRate, {});
    if (!s) log::warning("dump", s.error().message);
    note_written(&Counts::music, s.ok());
  });
}

void AssetDump::queue(std::function<void()> job) {
  {
    std::lock_guard<std::mutex> lock(mutex_);
    jobs_.push_back(std::move(job));
  }
  wake_.notify_one();
}

void AssetDump::work() {
  std::unique_lock<std::mutex> lock(mutex_);
  for (;;) {
    wake_.wait(lock, [this] { return stopping_ || !jobs_.empty(); });
    if (jobs_.empty()) return;  // Stopping, with nothing left.
    std::function<void()> job = std::move(jobs_.front());
    jobs_.pop_front();
    busy_ = true;
    lock.unlock();
    job();
    lock.lock();
    busy_ = false;
    if (jobs_.empty()) idle_.notify_all();
  }
}

void AssetDump::flush() {
  std::unique_lock<std::mutex> lock(mutex_);
  idle_.wait(lock, [this] { return jobs_.empty() && !busy_; });
}

void AssetDump::note_written(std::uint64_t Counts::*which, bool ok) {
  std::lock_guard<std::mutex> lock(mutex_);
  if (ok) ++(counts_.*which);
  else ++counts_.failed;
}

AssetDump::Counts AssetDump::counts() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return counts_;
}

}  // namespace bd::debug
