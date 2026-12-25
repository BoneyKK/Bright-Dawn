// The music pack's download from start to end (app/music_download.h), with
// packs on this disk (file://): the system's curl fetches them, and Python
// or unzip unpacks them. Without those the tests are skipped.
#include <SDL3/SDL.h>

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <utility>
#include <vector>

#include "app/child_process.h"
#include "app/music_download.h"
#include "stalled_server.h"
#include "test.h"
#include "ui/music_download.h"

namespace {

using bd::app::MusicDownload;
namespace fs = std::filesystem;

struct Folder {
  fs::path path;
  explicit Folder(const char* name) : path(fs::temp_directory_path() / name) {
    fs::remove_all(path);
    fs::create_directories(path);
  }
  ~Folder() {
    std::error_code ec;
    fs::remove_all(path, ec);
  }
};

void write(const fs::path& file, const std::string& text) {
  fs::create_directories(file.parent_path());
  std::ofstream(file, std::ios::binary) << text;
}

std::string read(const fs::path& file) {
  std::ifstream in(file, std::ios::binary);
  return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

// A ZIP archive of the files given (name, contents), not compressed.
std::string zip(const std::vector<std::pair<std::string, std::string>>& files) {
  std::string out, directory;
  const auto put = [](std::string& to, std::uint32_t value, int bytes) {
    for (int i = 0; i < bytes; ++i) to += static_cast<char>(value >> (8 * i));
  };
  for (const auto& [name, contents] : files) {
    std::uint32_t crc = 0xFFFFFFFF;
    for (const char c : contents) {
      crc ^= static_cast<unsigned char>(c);
      for (int k = 0; k < 8; ++k) crc = (crc >> 1) ^ ((crc & 1) != 0 ? 0xEDB88320u : 0u);
    }
    std::string entry;  // What a file's own header and the directory's have alike.
    put(entry, 10, 2);
    put(entry, 0, 2);
    put(entry, 0, 2);
    put(entry, 0x58210000, 4);  // The time and day.
    put(entry, ~crc, 4);
    put(entry, static_cast<std::uint32_t>(contents.size()), 4);
    put(entry, static_cast<std::uint32_t>(contents.size()), 4);
    put(entry, static_cast<std::uint32_t>(name.size()), 2);
    put(entry, 0, 2);
    put(directory, 0x02014B50, 4);
    put(directory, 10, 2);
    directory += entry;
    put(directory, 0, 2);
    put(directory, 0, 2);
    put(directory, 0, 2);
    put(directory, 0, 4);
    put(directory, static_cast<std::uint32_t>(out.size()), 4);
    directory += name;
    put(out, 0x04034B50, 4);
    out += entry + name + contents;
  }
  const auto at = static_cast<std::uint32_t>(out.size());
  out += directory;
  put(out, 0x06054B50, 4);
  put(out, 0, 4);
  put(out, static_cast<std::uint32_t>(files.size()), 2);
  put(out, static_cast<std::uint32_t>(files.size()), 2);
  put(out, static_cast<std::uint32_t>(directory.size()), 4);
  put(out, at, 4);
  put(out, 0, 2);
  return out;
}

void need_curl() {
  if (!bd::app::run_program({bd::app::system_program("curl"), "--version"}, 10000).started) SKIP("there is no curl");
}

std::string link_to(const fs::path& file) {
  const std::string path = file.generic_string();
  return (path.front() == '/' ? "file://" : "file:///") + path;
}

// Downloads `pack`, a file, to the end.
void download(MusicDownload& music, const fs::path& pack, const fs::path& user_data) {
  std::string error;
  REQUIRE(music.start(link_to(pack), "", user_data, error));
  const std::uint64_t until = SDL_GetTicks() + 60000;
  while (music.busy() && SDL_GetTicks() < until) {
    music.poll();
    SDL_Delay(5);
  }
  if (music.state() == MusicDownload::State::Failed) std::printf("    %s\n", music.error().c_str());
}

}  // namespace

// The player's own music is never deleted: not by the first pack, nor by a
// pack downloaded again.
TEST(music_pack_keeps_the_music_there_was_each_time) {
  need_curl();
  Folder f("bd-test-fetch-kept");
  const fs::path user = f.path / "user", pack = f.path / "pack.zip";
  write(user / "music" / "SEQ_MAP1.ogg", "the player's own");
  write(pack, zip({{"Pack/SEQ_MAP1.ogg", "the pack's"}, {"Pack/SEQ_MAP2.ogg", "another"}}));
  for (int time = 0; time < 3; ++time) {
    MusicDownload music;
    download(music, pack, user);
    CHECK(music.state() == MusicDownload::State::Done);
    CHECK(read(user / "music" / "SEQ_MAP1.ogg") == "the pack's");
    CHECK(read(user / "music" / "SEQ_MAP2.ogg") == "another");
    CHECK(!fs::exists(user / "music.download"));
    bool kept = false;
    for (const auto& entry : fs::recursive_directory_iterator(user))
      kept = kept || (entry.is_regular_file() && read(entry.path()) == "the player's own");
    CHECK(kept);
  }
}

// A download that cannot be started says why, where the launcher shows it.
TEST(music_pack_says_why_it_could_not_be_started) {
  Folder f("bd-test-fetch-start");
  write(f.path / "user", "a file, not a folder");
  MusicDownload music;
  std::string error;
  CHECK(!music.start("file:///nothing.zip", "", f.path / "user", error));
  CHECK(!error.empty());
  CHECK(music.state() == MusicDownload::State::Failed && music.error() == error);
  // Nor is what curl says lost, whenever it says it.
  need_curl();
  for (int time = 0; time < 5; ++time) {
    download(music, f.path / "missing.zip", f.path / "other");
    CHECK(music.state() == MusicDownload::State::Failed && music.error().find("curl: (37)") != std::string::npos);
  }
}

// Files whose names would lead out of the folder stay in it, or are left out;
// what is not a whole archive leaves the music as it was.
TEST(music_pack_stays_in_its_folder_and_takes_only_a_whole_archive) {
  need_curl();
  Folder f("bd-test-fetch-whole");
  const fs::path user = f.path / "a" / "user", pack = f.path / "pack[1].zip";
  write(user / "music" / "SEQ_MAP1.ogg", "the player's own");
  const std::string whole = zip({{"SEQ_MAP2.ogg", "good"},
                                 {"../../../out.ogg", "bad"},
                                 {"/tmp/bd-test-fetch-out.ogg", "bad"},
                                 {"SEQ_MAP3.ogg", std::string(5000, 'x')}});
  for (const std::string& bad : {whole.substr(0, whole.size() - 100), whole.substr(0, 400), std::string("<html>no"),
                                 std::string("PK\x05\x06"), std::string()}) {
    write(pack, bad);
    MusicDownload music;
    download(music, pack, user);
    CHECK(music.state() == MusicDownload::State::Failed);
    CHECK(read(user / "music" / "SEQ_MAP1.ogg") == "the player's own");
    CHECK(!fs::exists(user / "music.download"));
  }
  write(pack, whole);
  MusicDownload music;
  download(music, pack, user);
  CHECK(!fs::exists(f.path / "out.ogg") && !fs::exists(f.path / "a" / "out.ogg") && !fs::exists(user / "out.ogg"));
  CHECK(!fs::exists("/tmp/bd-test-fetch-out.ogg"));
  CHECK(music.state() == MusicDownload::State::Done);
  CHECK(read(user / "music" / "SEQ_MAP2.ogg") == "good");
}

// Stopped while it runs: nothing is left, and it can be started again.
TEST(music_pack_can_be_stopped_and_started_again) {
  need_curl();
  Folder f("bd-test-fetch-stop");
  const fs::path user = f.path / "user", pack = f.path / "pack.zip";
  write(pack, zip({{"SEQ_MAP1.ogg", std::string(3000000, 'x')}}));
  MusicDownload music;
  std::string error;
  REQUIRE(music.start(link_to(pack), "", user, error));
  CHECK(music.start(link_to(pack), "", user, error));  // One runs: it goes on.
  music.stop();
  CHECK(music.state() == MusicDownload::State::Failed && music.error() == "stopped");
  CHECK(!fs::exists(user / "music.download") && !fs::exists(user / "music"));
  download(music, pack, user);
  CHECK(music.state() == MusicDownload::State::Done);
}

// Two launchers at once: the second is told, and leaves the first's download
// alone, whatever it does; then it can download too.
TEST(music_pack_is_downloaded_by_one_launcher_at_a_time) {
  need_curl();
  Folder f("bd-test-fetch-two");
  const fs::path user = f.path / "user", pack = f.path / "pack.zip";
  write(pack, zip({{"SEQ_MAP1.ogg", std::string(3000000, 'x')}}));
  MusicDownload first;
  std::string error;
  REQUIRE(first.start(link_to(pack), "", user, error));
  {
    MusicDownload second;
    CHECK(!second.start(link_to(pack), "", user, error));
    CHECK(error == "another Bright Dawn is downloading it already");
    CHECK(second.state() == MusicDownload::State::Failed && second.error() == error);
    second.stop();
  }
  CHECK(fs::exists(user / "music.download"));
  const std::uint64_t until = SDL_GetTicks() + 60000;
  while (first.busy() && SDL_GetTicks() < until) {
    first.poll();
    SDL_Delay(5);
  }
  CHECK(first.state() == MusicDownload::State::Done);
  CHECK(read(user / "music" / "SEQ_MAP1.ogg").size() == 3000000);
  MusicDownload third;
  download(third, pack, user);
  CHECK(third.state() == MusicDownload::State::Done);
  CHECK(!fs::exists(user / "music.download") && !fs::exists(user / "music.download.lock"));
}

// With a full disk Windows's tar leaves files short, or as long as they
// should be but not filled, or out, and nothing tells: the pack is compared
// with what was unpacked.
TEST(music_pack_unpacked_in_part_is_found_out) {
  using bd::ui::UnpackedCheck;
  Folder f("bd-test-fetch-part");
  const fs::path pack = f.path / "pack.zip", unpacked = f.path / "unpacked";
  const std::string one(5000, '1'), two(3000000, '2');
  // A piece at a time, so that it takes a few steps.
  const auto check = [&] {
    UnpackedCheck c(pack, unpacked);
    UnpackedCheck::State state = UnpackedCheck::State::Reading;
    for (int step = 0; step < 1000 && state == UnpackedCheck::State::Reading; ++step) state = c.step(100000);
    return state;
  };
  const std::string archive =
      zip({{"Pack/", ""}, {"Pack/a.ogg", one}, {"Pack/b.ogg", two}, {"Pack/empty.txt", ""}, {"../out.ogg", "bad"}});
  write(pack, archive);
  write(unpacked / "Pack" / "a.ogg", one);
  write(unpacked / "Pack" / "empty.txt", "");
  CHECK(check() == UnpackedCheck::State::Missing);
  write(unpacked / "Pack" / "b.ogg", two.substr(0, 1000000));
  CHECK(check() == UnpackedCheck::State::Missing);
  write(unpacked / "Pack" / "b.ogg", two.substr(0, 1000000) + std::string(2000000, '\0'));
  CHECK(check() == UnpackedCheck::State::Missing);
  // Whole: one the archive's name for is not a name here is found too.
  fs::remove(unpacked / "Pack" / "b.ogg");
  write(unpacked / "Pack" / "b_.ogg", two);
  CHECK(check() == UnpackedCheck::State::Whole);
  // A list that cannot be read is not taken for a whole one.
  std::string damaged = archive;
  damaged[damaged.rfind("PK\x01\x02")] = 'x';
  write(pack, damaged);
  CHECK(check() == UnpackedCheck::State::Missing);
}

// The list of a large archive (ZIP64) is found, and the sizes in it.
TEST(music_pack_check_reads_a_large_archive_s_list) {
  using bd::ui::UnpackedCheck;
  Folder f("bd-test-fetch-large");
  const std::string plain = zip({{"a.ogg", "123456789"}});
  const std::size_t list = plain.find("PK\x01\x02"), end = plain.find("PK\x05\x06");
  std::string entry = plain.substr(list, end - list);
  const auto put = [](std::uint64_t value, int bytes) {
    std::string out;
    for (int i = 0; i < bytes; ++i) out += static_cast<char>(value >> (8 * i));
    return out;
  };
  // Its size in a field of its own, after another field.
  entry.replace(24, 4, put(0xFFFFFFFF, 4));
  entry.replace(30, 2, put(6 + 12, 2));
  entry += put(0x7777, 2) + put(2, 2) + "xx" + put(1, 2) + put(8, 2) + put(9, 8);
  const std::string large = std::string("PK\x06\x06", 4) + put(44, 8) + put(45, 2) + put(45, 2) + put(0, 8) + put(1, 8) +
                            put(1, 8) + put(entry.size(), 8) + put(list, 8);
  REQUIRE(large.size() == 56);
  const std::string locator = std::string("PK\x06\x07", 4) + put(0, 4) + put(list + entry.size(), 8) + put(1, 4);
  const std::string record =
      std::string("PK\x05\x06", 4) + put(0, 4) + put(0xFFFF, 2) + put(0xFFFF, 2) + put(0xFFFFFFFF, 4) + put(0xFFFFFFFF, 4) + put(0, 2);
  write(f.path / "pack.zip", plain.substr(0, list) + entry + large + locator + record);
  CHECK(bd::ui::whole_zip(f.path / "pack.zip"));
  write(f.path / "unpacked" / "a.ogg", "12345678");
  CHECK(UnpackedCheck(f.path / "pack.zip", f.path / "unpacked").step(1000) == UnpackedCheck::State::Missing);
  write(f.path / "unpacked" / "a.ogg", "123456789");
  CHECK(UnpackedCheck(f.path / "pack.zip", f.path / "unpacked").step(1000) == UnpackedCheck::State::Whole);
}

// A download that hangs, here after its first bytes, does not go on for
// ever: it ends (after the times curl tries again), and says so.
TEST(music_pack_download_that_hangs_ends) {
  need_curl();
  Folder f("bd-test-fetch-hangs");
  const bd_test::StalledServer server("HTTP/1.0 200 OK\\r\\nContent-Length: 1000000\\r\\n\\r\\nPK\\x03\\x04");
  MusicDownload music;
  music.set_patience(1);
  std::string error;
  REQUIRE(music.start("http://" + server.address() + "/pack.zip", "", f.path / "user", error));
  const std::uint64_t until = SDL_GetTicks() + 60000;
  while (music.busy() && SDL_GetTicks() < until) {
    music.poll();
    SDL_Delay(5);
  }
  CHECK(music.state() == MusicDownload::State::Failed);
  CHECK(music.error().find("curl: (28)") != std::string::npos);  // "Operation too slow".
  CHECK(!fs::exists(f.path / "user" / "music.download"));
}
