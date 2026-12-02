#include "nds/save_keeper.h"

#include <fstream>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

namespace bd::nds {
namespace {

// A path in UTF-8 for messages; path::string() can fail on Windows for names
// outside the system's code page.
std::string text(const std::filesystem::path& path) {
  const std::u8string u8 = path.u8string();
  return std::string(u8.begin(), u8.end());
}

}  // namespace

SaveKeeper::SaveKeeper(SaveMemory& save, std::filesystem::path path) : save_(save), path_(std::move(path)) {}

SaveKeeper::~SaveKeeper() {
  if (!thread_.joinable()) return;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    stopping_ = true;
  }
  changed_.notify_all();
  thread_.join();
}

std::filesystem::path SaveKeeper::backup_path() const {
  std::filesystem::path backup = path_;
  backup += ".backup";
  return backup;
}

std::uint64_t SaveKeeper::edits() const {
  return save_.statistics().bytes_written + save_.statistics().sectors_erased;
}

Status SaveKeeper::load() {
  written_edits_ = seen_edits_ = edits();
  quiet_frames_ = 0;
  std::error_code ec;
  const bool exists = std::filesystem::exists(path_, ec);
  if (ec) {
    keeping_ = false;
    return Error{ErrorCode::Io, "cannot look for the save file " + text(path_) + ": " + ec.message()};
  }
  if (!exists) return {};
  const std::uintmax_t size = std::filesystem::file_size(path_, ec);
  if (ec || size != SaveMemory::kSize) {
    keeping_ = false;
    return Error{ErrorCode::Corrupt, "the save file " + text(path_) + " is not a save of this game: it holds " +
                                         (ec ? std::string("an unknown number of") : std::to_string(size)) +
                                         " bytes, not " + std::to_string(SaveMemory::kSize)};
  }
  std::vector<std::uint8_t> bytes(SaveMemory::kSize);
  std::ifstream in(path_, std::ios::binary);
  in.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
  if (!in || in.gcount() != static_cast<std::streamsize>(bytes.size())) {
    keeping_ = false;
    return Error{ErrorCode::Io, "cannot read the save file " + text(path_)};
  }
  if (Status status = save_.load(ByteSpan(bytes.data(), bytes.size())); !status) {
    keeping_ = false;
    return status;
  }
  return {};
}

Status SaveKeeper::frame() {
  const std::uint64_t now = edits();
  if (now != seen_edits_) {
    seen_edits_ = now;
    quiet_frames_ = 0;
    return {};
  }
  if (now != written_edits_ && ++quiet_frames_ >= kQuietFrames) write();
  // An earlier write's error, once.
  std::lock_guard<std::mutex> lock(mutex_);
  if (!failed_) return {};
  Error error = *failed_;
  failed_.reset();
  return error;
}

Status SaveKeeper::flush() {
  seen_edits_ = edits();
  if (seen_edits_ != written_edits_) write();
  return wait_for_writer();
}

std::uint64_t SaveKeeper::writes() {
  std::unique_lock<std::mutex> lock(mutex_);
  changed_.wait(lock, [&] { return !pending_ && !writing_; });
  return writes_;
}

void SaveKeeper::write() {
  // Whatever happens, this change is not tried again until the next one.
  written_edits_ = edits();
  quiet_frames_ = 0;
  if (!keeping_) return;
  const ByteSpan bytes = save_.contents();
  {
    // A copy not yet written is replaced: the newest is the one to keep.
    std::lock_guard<std::mutex> lock(mutex_);
    pending_.emplace(bytes.data(), bytes.data() + bytes.size());
    if (!thread_.joinable()) thread_ = std::thread([this] { writer(); });
  }
  changed_.notify_all();
}

void SaveKeeper::writer() {
  std::unique_lock<std::mutex> lock(mutex_);
  for (;;) {
    changed_.wait(lock, [&] { return pending_ || stopping_; });
    if (!pending_) return;
    std::vector<std::uint8_t> bytes = std::move(*pending_);
    pending_.reset();
    writing_ = true;
    lock.unlock();
    Status status = write_file(bytes);
    lock.lock();
    writing_ = false;
    if (status) {
      ++writes_;
    } else if (!failed_) {
      failed_ = status.error();
    }
    changed_.notify_all();
  }
}

Status SaveKeeper::wait_for_writer() {
  std::unique_lock<std::mutex> lock(mutex_);
  changed_.wait(lock, [&] { return !pending_ && !writing_; });
  if (!failed_) return {};
  Error error = *failed_;
  failed_.reset();
  return error;
}

Status SaveKeeper::write_file(const std::vector<std::uint8_t>& contents) {
  std::error_code ec;
  std::filesystem::create_directories(path_.parent_path(), ec);
  if (!backed_up_) {
    if (std::filesystem::exists(path_, ec))
      std::filesystem::copy_file(path_, backup_path(), std::filesystem::copy_options::overwrite_existing, ec);
    if (ec) return Error{ErrorCode::Io, "cannot keep a copy of the save file as " + text(backup_path()) + ": " + ec.message()};
    backed_up_ = true;
  }
  std::filesystem::path temporary = path_;
  temporary += ".new";
  {
    std::ofstream out(temporary, std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char*>(contents.data()), static_cast<std::streamsize>(contents.size()));
    out.flush();
    if (!out) {
      out.close();
      std::filesystem::remove(temporary, ec);
      return Error{ErrorCode::Io, "cannot write the save file " + text(temporary)};
    }
  }
  std::filesystem::rename(temporary, path_, ec);
  if (ec) {
    const std::string why = ec.message();
    std::filesystem::remove(temporary, ec);
    return Error{ErrorCode::Io, "cannot replace the save file " + text(path_) + ": " + why};
  }
  return {};
}

}  // namespace bd::nds
