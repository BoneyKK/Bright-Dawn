// Downloading the music pack (ui/music_download.h) into the music folder
// in the user data folder, while the launcher goes on drawing.
//
// The system's own programs do the work, as for the build (app/fetch.h):
// curl downloads it; tar unpacks it on Windows (its tar reads ZIP archives),
// Python's zipfile elsewhere (Python is there for the build), or unzip. All
// of it happens in "music.download" in the user data folder, which is
// removed afterwards; "music.download.lock" beside it keeps two launchers
// from doing it at once. A music folder that has files in it already is kept
// as "music.before-pack" (or "music.before-pack-2" and so on, beside older
// ones) before the pack takes its place. The music is used from the next
// start of the game.
#pragma once

#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>

#include "app/child_process.h"
#include "platform/file_lock.h"
#include "ui/music_download.h"

namespace bd::app {

class MusicDownload {
 public:
  enum class State { Idle, Downloading, Unpacking, Done, Failed };

  MusicDownload() = default;
  MusicDownload(const MusicDownload&) = delete;
  MusicDownload& operator=(const MusicDownload&) = delete;
  ~MusicDownload();

  // Starts downloading `url` (a link as ui::download_url() makes it) for
  // the music folder of `user_data`, checking it against `sha256` unless
  // that is empty. False, with the reason (and Failed), if it cannot.
  bool start(const std::string& url, const std::string& sha256, const std::filesystem::path& user_data,
             std::string& error);
  // For tests: how long, in seconds, a download may hang (curl_patience()).
  void set_patience(int seconds) { patience_ = seconds; }
  // Moves it on.
  void poll();
  // Ends it where it is, and removes what it had downloaded.
  void stop();

  State state() const { return state_; }
  bool busy() const { return state_ == State::Downloading || state_ == State::Unpacking; }
  const std::string& error() const { return error_; }
  // What the result was, once Done.
  const std::string& result() const { return result_; }
  // Bytes downloaded so far.
  std::uint64_t received() const;

 private:
  void fail(const std::string& why);
  void unpack();
  void install();
  void clean_up();

  std::filesystem::path user_data_, work_, file_, unpacked_;
  platform::FileLock lock_;  // Held while work_ is this one's to fill and remove.
  std::string sha256_;
  std::unique_ptr<ChildProcess> child_;
  std::optional<ui::UnpackedCheck> check_;  // Unpacked: whether all of it was.
  int patience_ = 30;
  State state_ = State::Idle;
  std::string error_, result_;
  std::string printed_;  // The first line the program running has written.
};

}  // namespace bd::app
