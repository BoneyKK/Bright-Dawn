// The music pack's download: what its link becomes, what a download is,
// and where the music is in an unpacked pack.
#include <filesystem>
#include <fstream>
#include <string>

#include "test.h"
#include "ui/music_download.h"

using bd::ui::download_url;

namespace {

constexpr const char* kDirect = "https://drive.usercontent.google.com/download?id=1AbC-d_9&export=download&confirm=t";

void touch(const std::filesystem::path& file) {
  std::filesystem::create_directories(file.parent_path());
  std::ofstream(file) << "x";
}

struct Folder {
  std::filesystem::path path;
  explicit Folder(const char* name) : path(std::filesystem::temp_directory_path() / name) {
    std::filesystem::remove_all(path);
    std::filesystem::create_directories(path);
  }
  ~Folder() {
    std::error_code ec;
    std::filesystem::remove_all(path, ec);
  }
};

}  // namespace

TEST(music_download_turns_a_drive_link_into_its_download) {
  CHECK(download_url("https://drive.google.com/file/d/1AbC-d_9/view?usp=sharing") == kDirect);
  CHECK(download_url("  https://drive.google.com/file/d/1AbC-d_9/view  ") == kDirect);
  CHECK(download_url("https://drive.google.com/open?id=1AbC-d_9") == kDirect);
  CHECK(download_url("https://drive.google.com/uc?export=download&id=1AbC-d_9") == kDirect);
  CHECK(download_url("https://drive.usercontent.google.com/download?id=1AbC-d_9&export=download") == kDirect);
  // Not a file, or not a link curl is to follow.
  CHECK(!download_url("https://drive.google.com/drive/my-drive").has_value());
  CHECK(!download_url("").has_value());
  CHECK(!download_url("http://example.com/pack.zip").has_value());
  CHECK(!download_url("-o /etc/passwd").has_value());
  CHECK(!download_url("https://example.com/a pack.zip").has_value());
  // Other links as they are.
  CHECK(download_url("https://example.com/pack.zip") == "https://example.com/pack.zip");
  CHECK(download_url("file:///tmp/pack.zip") == "file:///tmp/pack.zip");
}

TEST(music_download_tells_an_archive_from_a_page) {
  using bd::ui::DownloadKind;
  CHECK(bd::ui::kind_of_download(std::string("PK\x03\x04rest", 8)) == DownloadKind::Zip);
  CHECK(bd::ui::kind_of_download("\n  <!DOCTYPE html><html>...") == DownloadKind::Page);
  CHECK(bd::ui::kind_of_download("<HTML><head>") == DownloadKind::Page);
  CHECK(bd::ui::kind_of_download("OggS") == DownloadKind::Other);
  CHECK(bd::ui::kind_of_download("") == DownloadKind::Other);
}

TEST(music_download_finds_the_music_in_the_pack) {
  {
    Folder f("bd-test-pack-top");
    touch(f.path / "SEQ_MAP1.ogg");
    touch(f.path / "readme.txt");
    CHECK(bd::ui::pack_root(f.path) == f.path);
    CHECK(bd::ui::music_files(f.path) == 1);
  }
  {
    // In a folder of its own, beside what a Mac adds.
    Folder f("bd-test-pack-folder");
    touch(f.path / "__MACOSX" / "Bright Dawn music" / "._SEQ_MAP1.ogg");
    touch(f.path / "Bright Dawn music" / "SEQ_MAP1.OGG");
    touch(f.path / "Bright Dawn music" / "SEQ_MAP2.ogg");
    touch(f.path / "Bright Dawn music" / "music.ini");
    CHECK(bd::ui::pack_root(f.path) == f.path / "Bright Dawn music");
    CHECK(bd::ui::music_files(f.path / "Bright Dawn music") == 2);
  }
  {
    // music.ini alone is music too; nothing deeper than three folders.
    Folder f("bd-test-pack-deep");
    touch(f.path / "a" / "b" / "music.ini");
    CHECK(bd::ui::pack_root(f.path) == f.path / "a" / "b");
    Folder g("bd-test-pack-none");
    touch(g.path / "a" / "b" / "c" / "d" / "SEQ_MAP1.ogg");
    touch(g.path / "notes.txt");
    CHECK(!bd::ui::pack_root(g.path).has_value());
    CHECK(bd::ui::music_files(g.path / "missing") == 0);
  }
}
