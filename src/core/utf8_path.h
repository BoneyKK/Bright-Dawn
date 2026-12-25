// A path as UTF-8 text, for messages and for comparing names.
// std::filesystem::path::string() is not for that: on Windows it gives the
// text in the system's code page, and throws for a name that has characters
// the code page lacks.
#pragma once

#include <filesystem>
#include <string>

namespace bd {

inline std::string utf8(const std::filesystem::path& path) {
  const std::u8string s = path.u8string();
  return std::string(s.begin(), s.end());
}

}  // namespace bd
