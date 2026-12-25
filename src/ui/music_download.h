// The music pack the launcher offers to download: music of higher quality
// than the game's own, as Ogg Vorbis files for the replacement music
// (audio/music_pack.h). The launcher fetches and unpacks it
// (app/music_download.h); what the link becomes, what is in the download,
// and where in it the music is, is here, so that it can be tested without
// the network.
//
// The pack is a ZIP archive on Google Drive. Its files are the music folder:
// SEQ_<NAME>.ogg files and perhaps music.ini, at the top of the archive or
// in one folder in it.
#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace bd::ui {

// The pack's link, as Google Drive shares it ("https://drive.google.com/
// file/d/<id>/view?usp=sharing"). Empty until the pack is made: the
// launcher then says it is not available yet.
inline constexpr std::string_view kMusicPackLink = "";
// The pack's SHA-256 (lowercase hexadecimal), checked after the download
// when it is set. Empty: not checked.
inline constexpr std::string_view kMusicPackSha256 = "";

// What curl is to download for a link. A Google Drive share link (or one
// with "id=") becomes the file's direct download, past the page Google
// Drive shows for files too large to scan for viruses. Any other https://
// or file:// link is used as it is. Nothing for anything else (an empty
// link, http://, a Drive link without a file).
std::optional<std::string> download_url(std::string_view link);

// What a download is, from its first bytes.
enum class DownloadKind {
  Zip,    // A ZIP archive.
  Page,   // A web page: Google Drive's answer instead of the file.
  Other,
};
DownloadKind kind_of_download(std::string_view first_bytes);

// Whether a ZIP archive is there to its end, where it says what is in it. One
// cut short (the connection lost, the disk full) starts like a whole one, and
// Windows's tar unpacks what there is of it.
bool whole_zip(const std::filesystem::path& file);

// Whether every file of an archive was unpacked whole: with a full disk
// Windows's tar leaves files cut short or out, and its exit status is not
// known. Each file the archive lists, by its size and CRC-32, has to be
// among those unpacked, whatever its name became. Not looked for are links,
// and names that lead out of the folder, which are not unpacked there. The
// pack is large, so it is read a piece at a time, while the launcher goes on
// drawing.
class UnpackedCheck {
 public:
  enum class State { Reading, Whole, Missing };

  UnpackedCheck(const std::filesystem::path& archive, const std::filesystem::path& unpacked);
  // Reads on, about `bytes` at most.
  State step(std::size_t bytes);

 private:
  using File = std::pair<std::uint64_t, std::uint32_t>;  // Its size and CRC-32.
  std::map<File, std::size_t> wanted_;  // How many of each are still to be found.
  std::vector<std::filesystem::path> files_;  // Still to be read,
  std::ifstream in_;                          // and the one being read.
  File read_;
  bool listed_ = false;  // The archive's list could be read.
};

// Where the music is in an unpacked pack: the folder nearest the top (the
// top itself, or a folder at most three down) with an .ogg file or a
// music.ini in it. Folders whose name starts with "." or "__" (as "__MACOSX")
// are passed over.
std::optional<std::filesystem::path> pack_root(const std::filesystem::path& unpacked);

// The .ogg files in a folder (not in folders in it).
std::size_t music_files(const std::filesystem::path& folder);

}  // namespace bd::ui
