#include "ui/music_download.h"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <deque>
#include <fstream>
#include <system_error>
#include <utility>
#include <vector>

#include "core/checksum.h"
#include "core/utf8_path.h"

namespace bd::ui {
namespace {

// An archive's end record, without its comment: it says where the list of
// the files is.
constexpr std::size_t kEndRecord = 22;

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
  const std::string name = lower(utf8(file.filename()));
  return name == "music.ini" || (name.size() > 4 && name.ends_with(".ogg"));
}

// `bytes` bytes of `text` from `at`, the lowest first.
std::uint64_t number(std::string_view text, std::size_t at, int bytes) {
  std::uint64_t value = 0;
  for (int i = 0; i < bytes; ++i)
    value |= std::uint64_t{static_cast<unsigned char>(text[at + static_cast<std::size_t>(i)])} << (8 * i);
  return value;
}

// Where the end record starts in the last bytes of an archive, `end`, which
// start at `from` in it; nothing if it is not whole.
std::optional<std::size_t> end_record(std::string_view end, std::uint64_t from) {
  if (end.size() < kEndRecord) return std::nullopt;
  for (std::size_t at = end.size() - kEndRecord + 1; at-- > 0;) {
    if (!starts_with(end.substr(at), std::string_view("PK\x05\x06", 4))) continue;
    if (at + kEndRecord + number(end, at + 20, 2) != end.size()) continue;
    // The list of its files ends where the record starts (in a large archive,
    // ZIP64, another record says where it is).
    const std::uint64_t list = number(end, at + 12, 4), start = number(end, at + 16, 4);
    if (list == 0xFFFFFFFF || start == 0xFFFFFFFF || start + list <= from + at) return at;
  }
  return std::nullopt;
}

// The last bytes of a file, as many as an end record and a comment take, and
// where they start.
bool read_end(std::ifstream& in, std::string& end, std::uint64_t& from) {
  constexpr std::uint64_t kLargestComment = 0xFFFF;
  in.seekg(0, std::ios::end);
  if (!in) return false;
  const auto size = static_cast<std::uint64_t>(in.tellg());
  from = size - std::min(size, kEndRecord + kLargestComment);
  end.assign(static_cast<std::size_t>(size - from), '\0');
  in.seekg(static_cast<std::streamoff>(from));
  return static_cast<bool>(in.read(end.data(), static_cast<std::streamsize>(end.size())));
}

// The archive's list of its files, as it is in it.
std::optional<std::string> read_list(const std::filesystem::path& archive) {
  std::ifstream in(archive, std::ios::binary);
  std::string end;
  std::uint64_t from = 0;
  if (!in || !read_end(in, end, from)) return std::nullopt;
  const std::optional<std::size_t> record = end_record(end, from);
  if (!record) return std::nullopt;
  // It lies just before the record; in a ZIP64 archive just before another
  // one (56 bytes, then the 20 that say where that is).
  std::uint64_t size = number(end, *record + 12, 4), ends_at = from + *record;
  constexpr std::uint64_t kLargeRecord = 56, kLocator = 20;
  if (ends_at >= kLargeRecord + kLocator) {
    std::string large(kLargeRecord + kLocator, '\0');
    in.seekg(static_cast<std::streamoff>(ends_at - large.size()));
    if (!in.read(large.data(), static_cast<std::streamsize>(large.size()))) return std::nullopt;
    if (starts_with(large, std::string_view("PK\x06\x06", 4)) &&
        starts_with(std::string_view(large).substr(kLargeRecord), std::string_view("PK\x06\x07", 4))) {
      size = number(large, 40, 8);
      ends_at -= large.size();
    }
  }
  if (size > ends_at) return std::nullopt;
  std::string list(static_cast<std::size_t>(size), '\0');
  in.seekg(static_cast<std::streamoff>(ends_at - size));
  if (!in.read(list.data(), static_cast<std::streamsize>(list.size()))) return std::nullopt;
  return list;
}

// Whether a name in an archive leads out of the folder it is unpacked into.
bool leads_out(std::string_view name) {
  if (name.empty() || name.front() == '/' || name.front() == '\\' || name.find(':') != std::string_view::npos) return true;
  for (std::size_t at = 0; at <= name.size();) {
    const std::size_t end = std::min(name.find_first_of("/\\", at), name.size());
    if (name.substr(at, end - at) == "..") return true;
    at = end + 1;
  }
  return false;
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
  std::ifstream in(file, std::ios::binary);
  std::string end;
  std::uint64_t from = 0;
  return in && read_end(in, end, from) && end_record(end, from).has_value();
}

UnpackedCheck::UnpackedCheck(const std::filesystem::path& archive, const std::filesystem::path& unpacked) {
  const std::optional<std::string> list = read_list(archive);
  if (!list) return;
  const std::string_view entries = *list;
  constexpr std::size_t kEntry = 46;  // An entry's fixed part; its name and more follow.
  std::map<std::string_view, File> by_name;  // Of two with the same name, the last stays.
  for (std::size_t at = 0; at < entries.size();) {
    if (entries.size() - at < kEntry || !starts_with(entries.substr(at), std::string_view("PK\x01\x02", 4))) return;
    const std::size_t name_size = number(entries, at + 28, 2), extra_size = number(entries, at + 30, 2);
    const std::size_t next = at + kEntry + name_size + extra_size + number(entries, at + 32, 2);
    if (next > entries.size()) return;
    const std::string_view name = entries.substr(at + kEntry, name_size);
    const std::string_view extra = entries.substr(at + kEntry + name_size, extra_size);
    const auto crc = static_cast<std::uint32_t>(number(entries, at + 16, 4));
    std::uint64_t size = number(entries, at + 24, 4);
    // ZIP64: a size too large for its place is the first in a field of its own.
    for (std::size_t field = 0; size == 0xFFFFFFFF && field + 12 <= extra.size();
         field += 4 + number(extra, field + 2, 2))
      if (number(extra, field, 2) == 1) {
        size = number(extra, field + 4, 8);
        break;
      }
    // Unix's file type, for archives made there: a link has no contents.
    const bool made_on_unix = entries[at + 5] == 3;
    const bool link = made_on_unix && (number(entries, at + 40, 2) & 0170000) == 0120000;
    if (!link && !leads_out(name) && name.back() != '/' && name.back() != '\\') by_name[name] = {size, crc};
    at = next;
  }
  for (const auto& [name, file] : by_name) ++wanted_[file];
  listed_ = true;
  std::error_code ec;
  for (std::filesystem::recursive_directory_iterator it(unpacked, ec), end; !ec && it != end; it.increment(ec)) {
    std::error_code none;
    if (!it->is_symlink(none) && it->is_regular_file(none)) files_.push_back(it->path());
  }
}

UnpackedCheck::State UnpackedCheck::step(std::size_t bytes) {
  if (!listed_) return State::Missing;
  std::vector<char> piece(std::min<std::size_t>(bytes, 1 << 20));
  for (std::size_t done = 0; done < bytes && !wanted_.empty();) {
    if (!in_.is_open()) {
      if (files_.empty()) return State::Missing;
      in_.open(files_.back(), std::ios::binary);
      files_.pop_back();
      read_ = {};
      if (!in_.is_open()) continue;
    }
    in_.read(piece.data(), static_cast<std::streamsize>(piece.size()));
    const auto count = static_cast<std::size_t>(in_.gcount());
    read_.first += count;
    read_.second = crc32({reinterpret_cast<const std::uint8_t*>(piece.data()), count}, read_.second);
    done += count;
    if (in_) continue;
    // At its end.
    in_.close();
    in_.clear();
    if (const auto found = wanted_.find(read_); found != wanted_.end() && --found->second == 0) wanted_.erase(found);
  }
  return wanted_.empty() ? State::Whole : State::Reading;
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
        const std::string name = utf8(p.filename());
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
    const std::string name = lower(utf8(it->path().filename()));
    if (it->is_regular_file(ec) && name.size() > 4 && name.ends_with(".ogg")) ++count;
  }
  return count;
}

}  // namespace bd::ui
