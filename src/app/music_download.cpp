#include "app/music_download.h"

#include <SDL3/SDL.h>

#include <fstream>
#include <system_error>
#include <utility>
#include <vector>

#include "app/app.h"
#include "app/build_tools.h"
#include "core/log.h"
#include "core/sha256.h"
#include "ui/music_download.h"

namespace bd::app {
namespace {

std::string read_start(const std::filesystem::path& file) {
  std::ifstream in(file, std::ios::binary);
  std::string bytes(512, '\0');
  in.read(bytes.data(), static_cast<std::streamsize>(bytes.size()));
  bytes.resize(static_cast<std::size_t>(in.gcount()));
  return bytes;
}

bool has_files(const std::filesystem::path& folder) {
  std::error_code ec;
  return std::filesystem::is_directory(folder, ec) && !std::filesystem::is_empty(folder, ec);
}

}  // namespace

MusicDownload::~MusicDownload() { stop(); }

bool MusicDownload::start(const std::string& url, const std::string& sha256, const std::filesystem::path& user_data,
                          std::string& error) {
  if (busy()) return true;
  error_.clear();
  result_.clear();
  printed_.clear();
  // Failed, for the launcher to say so and why.
  const auto failed = [&] {
    state_ = State::Failed;
    error_ = error;
    return false;
  };
  if (user_data.empty()) {
    error = "there is no user data folder for the music";
    return failed();
  }
  user_data_ = user_data;
  sha256_ = sha256;
  work_ = user_data / "music.download";
  file_ = work_ / "pack.zip";
  unpacked_ = work_ / "unpacked";
  std::error_code ec;
  std::filesystem::create_directories(user_data, ec);
  const std::filesystem::path lock = user_data / "music.download.lock";
  if (bool taken = false; !lock_.hold(lock, taken)) {
    error = taken ? "another Bright Dawn is downloading it already" : "cannot make " + utf8(lock);
    return failed();
  }
  std::filesystem::remove_all(work_, ec);
  if (!std::filesystem::create_directories(work_, ec)) {
    error = "cannot make " + utf8(work_) + (ec ? ": " + ec.message() : "");
    lock_.release();
    return failed();
  }
  child_ = std::make_unique<ChildProcess>();
  std::vector<std::string> args = {system_program("curl"), "--location",
                                   // Never on to a link without encryption, nor "[" or "{" as a pattern.
                                   "--proto-redir", "=https", "--globoff", "--fail", "--silent", "--show-error",
                                   "--retry", "2", "--output", utf8(file_), url};
  for (std::string& a : curl_patience(patience_)) args.push_back(std::move(a));
  log::info("music", "downloading the music pack: " + url);
  if (!child_->start(args, false, error)) {
    error = "the download could not be started (" + args[0] + "): " + error;
    child_.reset();
    clean_up();
    return failed();
  }
  state_ = State::Downloading;
  return true;
}

std::uint64_t MusicDownload::received() const {
  std::error_code ec;
  const auto size = std::filesystem::file_size(file_, ec);
  return ec ? 0 : static_cast<std::uint64_t>(size);
}

void MusicDownload::fail(const std::string& why) {
  error_ = why;
  state_ = State::Failed;
  log::warning("music", "the music pack: " + why);
  child_.reset();
  check_.reset();
  clean_up();
}

void MusicDownload::clean_up() {
  if (!lock_.held()) return;  // Another's, or nothing.
  std::error_code ec;
  // On Windows a file can stay in use for a moment after its program ended.
  for (int i = 0; i < 20; ++i) {
    std::filesystem::remove_all(work_, ec);
    if (!std::filesystem::exists(work_, ec)) break;
    SDL_Delay(50);
  }
  if (std::filesystem::exists(work_, ec)) log::warning("music", "could not remove " + utf8(work_));
  lock_.release();
}

void MusicDownload::poll() {
  if (check_) {
    // A few megabytes a frame.
    switch (check_->step(8 << 20)) {
      case ui::UnpackedCheck::State::Reading: return;
      case ui::UnpackedCheck::State::Whole:
        check_.reset();
        install();
        return;
      case ui::UnpackedCheck::State::Missing:
        fail("not all of it could be unpacked" + (printed_.empty() ? "" : " (" + printed_ + ")") +
             "; the disk may be full");
        return;
    }
  }
  if (child_ == nullptr) return;
  child_->poll([&](std::string_view line) {
    log::info("music", std::string(line));
    if (printed_.empty()) printed_ = std::string(line);
  });
  if (!child_->ended()) return;
  const int code = child_->exit_code();
  child_.reset();
  // What it said first: read in this call or in an earlier one.
  const std::string printed = std::exchange(printed_, {});
  if (state_ == State::Downloading) {
    if (ChildProcess::kExitCodeKnown && code != 0) {
      fail("the download failed (curl exit status " + std::to_string(code) + (printed.empty() ? "" : ": " + printed) +
           ")");
      return;
    }
    switch (ui::kind_of_download(read_start(file_))) {
      case ui::DownloadKind::Zip: break;
      case ui::DownloadKind::Page:
        fail("Google Drive sent a page instead of the pack: the link may not be shared with everyone, or the "
             "file may have been downloaded too often today; try again later");
        return;
      case ui::DownloadKind::Other:
        fail(received() == 0 ? "the download failed: nothing was received" + (printed.empty() ? "" : " (" + printed + ")")
                             : "what was downloaded is not a ZIP archive");
        return;
    }
    // Where the exit status is not known (Windows), a lost connection shows
    // only in this.
    if (!ui::whole_zip(file_)) {
      fail("the download ended before the pack did" + (printed.empty() ? "" : " (" + printed + ")") + "; try again");
      return;
    }
    if (!sha256_.empty()) {
      const auto sha = sha256_of_file(file_);
      if (!sha || *sha != sha256_) {
        fail("the download is not what was expected (SHA-256 " + sha.value_or("?") + "); try again");
        return;
      }
    }
    log::info("music", "downloaded " + std::to_string(received()) + " bytes");
    unpack();
    return;
  }
  if (state_ == State::Unpacking) {
    if (ChildProcess::kExitCodeKnown && code != 0) {
      fail("it could not be unpacked (exit status " + std::to_string(code) + (printed.empty() ? "" : ": " + printed) +
           ")");
      return;
    }
    // Before it takes the music folder's place: where the exit status is not
    // known (Windows), a full disk shows only in this.
    check_.emplace(file_, unpacked_);
    printed_ = printed;
  }
}

void MusicDownload::unpack() {
  std::error_code ec;
  std::filesystem::create_directories(unpacked_, ec);
  std::vector<std::string> args;
#if defined(_WIN32)
  // Windows's own tar (bsdtar) reads ZIP archives, and leaves out names
  // that would reach outside the folder.
  args = {system_program("tar"), "-x", "-f", utf8(file_), "-C", utf8(unpacked_)};
#else
  // Python's zipfile leaves out what would reach outside the folder too.
  const FoundTool python = find_python();
  if (python.found) {
    args = python.command;
    for (const char* a : {"-m", "zipfile", "-e"}) args.emplace_back(a);
    args.push_back(utf8(file_));
    args.push_back(utf8(unpacked_));
  } else {
    args = {"unzip", "-q", utf8(file_), "-d", utf8(unpacked_)};
  }
#endif
  child_ = std::make_unique<ChildProcess>();
  std::string error;
  if (!child_->start(args, false, error)) {
    fail("it could not be unpacked (" + args[0] + "): " + error + "; install Python 3 or unzip");
    return;
  }
  state_ = State::Unpacking;
}

void MusicDownload::install() {
  const std::optional<std::filesystem::path> root = ui::pack_root(unpacked_);
  if (!root) {
    fail("there is no music in it (no .ogg file and no music.ini)");
    return;
  }
  const std::filesystem::path music = music_folder(user_data_);
  std::filesystem::path before = user_data_ / "music.before-pack";
  std::error_code ec;
  // Beside what was kept before: that can be the player's own music, and the
  // folder now a pack downloaded since.
  for (int n = 2; std::filesystem::exists(std::filesystem::symlink_status(before, ec)); ++n)
    before = user_data_ / ("music.before-pack-" + std::to_string(n));
  bool kept = false;
  if (has_files(music)) {
    std::filesystem::rename(music, before, ec);
    if (ec) {
      fail("the music folder there is could not be put aside: " + ec.message());
      return;
    }
    kept = true;
  } else {
    std::filesystem::remove_all(music, ec);
  }
  std::filesystem::rename(*root, music, ec);
  if (ec) {
    const std::string why = ec.message();
    if (kept) std::filesystem::rename(before, music, ec);
    fail("the music could not be put in place: " + why);
    return;
  }
  const std::size_t pieces = ui::music_files(music);
  result_ = "The music pack is in place: " + std::to_string(pieces) + (pieces == 1 ? " piece" : " pieces") +
            " of music, from the next start of the game." +
            (kept ? " The music folder there was before is kept as \"" + utf8(before.filename()) + "\"." : "");
  log::info("music", result_ + " (" + utf8(music) + ")");
  state_ = State::Done;
  clean_up();
}

void MusicDownload::stop() {
  if (child_ != nullptr) {
    child_->kill();
    for (int i = 0; i < 200 && !child_->ended(); ++i) {
      child_->poll([](std::string_view) {});
      SDL_Delay(10);
    }
    child_.reset();
  }
  check_.reset();
  if (busy()) {
    state_ = State::Failed;
    error_ = "stopped";
    log::info("music", "the music pack's download was stopped");
  }
  clean_up();
}

}  // namespace bd::app
