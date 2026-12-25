// A file only one program holds at a time, for what two Bright Dawns running
// at once must not both do. The system lets go of it when the program ends,
// however it ends.
#pragma once

#include <filesystem>

namespace bd::platform {

class FileLock {
 public:
  FileLock() = default;
  FileLock(const FileLock&) = delete;
  FileLock& operator=(const FileLock&) = delete;
  ~FileLock() { release(); }

  // Makes and holds `file`, without waiting. False if another holds it (this
  // program too), or it cannot be made: then `taken` is false.
  bool hold(const std::filesystem::path& file, bool& taken);
  // Lets go of it, and removes it.
  void release();
  bool held() const { return held_; }

 private:
  bool held_ = false;
#if defined(_WIN32)
  void* handle_ = nullptr;
#else
  int descriptor_ = -1;
  std::filesystem::path file_;
#endif
};

}  // namespace bd::platform
