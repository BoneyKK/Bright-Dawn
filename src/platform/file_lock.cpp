#include "platform/file_lock.h"

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#endif

namespace bd::platform {

#if defined(_WIN32)

bool FileLock::hold(const std::filesystem::path& file, bool& taken) {
  taken = false;
  if (held_) return true;
  // Shared with nobody; the system removes it as it is closed.
  const HANDLE handle = CreateFileW(file.c_str(), GENERIC_WRITE | DELETE, 0, nullptr, OPEN_ALWAYS,
                                    FILE_ATTRIBUTE_NORMAL | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
  if (handle == INVALID_HANDLE_VALUE) {
    taken = GetLastError() == ERROR_SHARING_VIOLATION;
    return false;
  }
  handle_ = handle;
  held_ = true;
  return true;
}

void FileLock::release() {
  if (!held_) return;
  CloseHandle(handle_);
  handle_ = nullptr;
  held_ = false;
}

#else

bool FileLock::hold(const std::filesystem::path& file, bool& taken) {
  taken = false;
  if (held_) return true;
  for (int time = 0; time < 100; ++time) {
    const int descriptor = ::open(file.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0644);
    if (descriptor < 0) return false;
    // Another error is a file system without locks: held then, as far as it
    // can be.
    if (::flock(descriptor, LOCK_EX | LOCK_NB) != 0 && errno == EWOULDBLOCK) {
      taken = true;
      ::close(descriptor);
      return false;
    }
    // The one who held it before may have removed it since it was opened
    // here: then this is no longer the file others see.
    struct stat opened{}, there{};
    if (::fstat(descriptor, &opened) == 0 && ::stat(file.c_str(), &there) == 0 && opened.st_dev == there.st_dev &&
        opened.st_ino == there.st_ino) {
      descriptor_ = descriptor;
      file_ = file;
      held_ = true;
      return true;
    }
    ::close(descriptor);
  }
  return false;
}

void FileLock::release() {
  if (!held_) return;
  ::unlink(file_.c_str());
  ::close(descriptor_);
  descriptor_ = -1;
  held_ = false;
}

#endif

}  // namespace bd::platform
