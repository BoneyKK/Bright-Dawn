#include "ui/music_download.h"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <deque>
#include <fstream>
#include <system_error>
#include <utility>
#include <vector>

namespace bd::ui {
namespace {

constexpr std::string_view kDriveDownload = "https://drive.usercontent.google.com/download?id=";

bool starts_with(std::string_view text, std::string_view start) { return text.substr(0, start.size()) == start; }

std::string lower(std::string_view text) {
  std::string out(text);
  for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return out;
}

bool id_char(char c) { return std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '-' || c == '_'; }

// The file's id after `marker` in `link`, or empty.
std::string id_after(std::string_view link, std::string_view marker) {
  const std::size_t at = link.find(marker);
  if (at == std::string_view::npos) return {};
  std::size_t end = at + marker.size();
  while (end < link.size() && id_char(link[end])) ++end;
  return std::string(link.substr(at + marker.size(), end - at - marker.size()));
}

bool is_music(const std::filesystem::path& file) {
  const std::string name = lower(file.filename().string());
  return name == "music.ini" || (name.size() > 4 && name.ends_with(".ogg"));
}

}  // namespace

std::optional<std::string> download_url(std::string_view link) {
  while (!link.empty() && std::isspace(static_cast<unsigned char>(link.front())) != 0) link.remove_prefix(1);
  while (!link.empty() && std::isspace(static_cast<unsigned char>(link.back())) != 0) link.remove_suffix(1);
  const std::string low = lower(link);
  const bool drive = starts_with(low, "https://drive.google.com/") || starts_with(low, "https://docs.google.com/") ||
                     starts_with(low, "https://drive.usercontent.google.com/");
  if (drive) {
    std::string id = id_after(link, "/d/");
    if (id.empty()) id = id_after(link, "?id=");
    if (id.empty()) id = id_after(link, "&id=");
    if (id.empty()) return std::nullopt;
    return std::string(kDriveDownload) + id + "&export=download&confirm=t";
  }
  if (starts_with(low, "https://") || starts_with(low, "file://")) {
    if (link.find_first_of(" \t\r\n\"") != std::string_view::npos) return std::nullopt;
    return std::string(link);
  }
  return std::nullopt;
}

DownloadKind kind_of_download(std::string_view first_bytes) {
  if (starts_with(first_bytes, std::string_view("PK\x03\x04", 4))) return DownloadKind::Zip;
  // An empty archive starts with its end record.
  if (starts_with(first_bytes, std::string_view("PK\x05\x06", 4))) return DownloadKind::Zip;
  std::size_t at = 0;
  while (at < first_bytes.size() && std::isspace(static_cast<unsigned char>(first_bytes[at])) != 0) ++at;
  const std::string start = lower(first_bytes.substr(at, 64));
  if (starts_with(start, "<!doctype html") || starts_with(start, "<html")) return DownloadKind::Page;
  return DownloadKind::Other;
}

bool whole_zip(const std::filesystem::path& file) {
  // The end record: 22 bytes, then a comment of at most 65535.
  constexpr std::uint64_t kRecord = 22, kLargestComment = 0xFFFF;
  std::ifstream in(file, std::ios::binary | std::ios::ate);
  if (!in) return false;
  const auto size = static_cast<std::uint64_t>(in.tellg());
  if (size < kRecord) return false;
  const std::uint64_t from = size - std::min(size, kRecord + kLargestComment);
  std::string end(static_cast<std::size_t>(size - from), '\0');
  in.seekg(static_cast<std::streamoff>(from));
  if (!in.read(end.data(), static_cast<std::streamsize>(end.size()))) return false;
  const auto number = [&](std::size_t at, int bytes) {
    std::uint64_t value = 0;
    for (int i = 0; i < bytes; ++i)
      value |= std::uint64_t{static_cast<unsigned char>(end[at + static_cast<std::size_t>(i)])} << (8 * i);
    return value;
  };
  for (std::size_t at = end.size() - kRecord + 1; at-- > 0;) {
    if (!starts_with(std::string_view(end).substr(at), std::string_view("PK\x05\x06", 4))) continue;
    if (at + kRecord + number(at + 20, 2) != end.size()) continue;
    // The list of its files ends where the record starts (in a large archive,
    // ZIP64, another record says where it is).
    const std::uint64_t list = number(at + 12, 4), start = number(at + 16, 4);
    if (list == 0xFFFFFFFF || start == 0xFFFFFFFF || start + list <= from + at) return true;
  }
  return false;
}

std::optional<std::filesystem::path> pack_root(const std::filesystem::path& unpacked) {
  std::error_code ec;
  // Folder by folder, the nearest the top first, in name order.
  std::deque<std::pair<std::filesystem::path, int>> folders{{unpacked, 0}};
  while (!folders.empty()) {
    const auto [folder, depth] = folders.front();
    folders.pop_front();
    std::vector<std::filesystem::path> inside;
    bool music = false;
    for (std::filesystem::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec)) {
      const std::filesystem::path& p = it->path();
      if (it->is_symlink(ec)) continue;
      if (it->is_directory(ec)) {
        const std::string name = p.filename().string();
        if (!starts_with(name, ".") && !starts_with(name, "__")) inside.push_back(p);
      } else if (it->is_regular_file(ec) && is_music(p)) {
        music = true;
      }
    }
    if (music) return folder;
    if (depth == 3) continue;
    std::sort(inside.begin(), inside.end());
    for (const auto& p : inside) folders.emplace_back(p, depth + 1);
  }
  return std::nullopt;
}

std::size_t music_files(const std::filesystem::path& folder) {
  std::error_code ec;
  std::size_t count = 0;
  for (std::filesystem::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec)) {
    const std::string name = lower(it->path().filename().string());
    if (it->is_regular_file(ec) && name.size() > 4 && name.ends_with(".ogg")) ++count;
  }
  return count;
}

}  // namespace bd::ui
