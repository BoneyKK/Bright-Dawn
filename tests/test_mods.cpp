// Mods: the game's files read through the console's cartridge slot, as the
// game reads them, with files of mods in their place. Every ROM is made here.
#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <utility>
#include <vector>

#include "assets/export.h"
#include "assets/fine_picture.h"
#include "assets/shared_palette.h"
#include "assets/texture_names.h"
#include "damage.h"
#include "export_rom.h"
#include "gfx/png_file.h"
#include "mods/mod.h"
#include "mods/replacements.h"
#include "nds/arm9_bus.h"
#include "nds/arm9_io.h"
#include "nds/cartridge.h"
#include "nds/dma.h"
#include "nds/fine_textures.h"
#include "nds/interrupts.h"
#include "rom/compression.h"
#include "rom/narc.h"
#include "rom/pack.h"
#include "rom/rom.h"
#include "rom_builder.h"
#include "temp_dir.h"
#include "test.h"

namespace {

namespace fs = std::filesystem;
using bd::mods::Mod;
using bd::mods::ModList;
using bd::mods::Replacements;
using bd::rom::Rom;
using bd_test::Bytes;
using bd_test::sample_data;

constexpr std::uint32_t kBlock = 0x200;

// The slot wired as in the console, and a game's way of reading a file: the
// table's entry for its number, then whole blocks of 512 bytes.
struct Game {
  bd::nds::Arm9Io io;
  bd::nds::Arm9Bus bus{io};
  bd::nds::Interrupts irq;
  bd::nds::Dma dma{bus, irq};
  bd::nds::Cartridge card{irq};
  const Rom& rom;

  Game(const Rom& r, std::vector<bd::rom::ImagePatch> patches) : rom(r) {
    irq.attach(io);
    dma.attach(io);
    card.attach(io);
    card.on_word_ready = [this] { return dma.trigger(bd::nds::Dma::kStartCartridge); };
    card.insert(rom.bytes(), std::move(patches));
  }
  void start(std::uint32_t address, unsigned size) {
    bus.write32(0x040001A8, 0xB7u | (address >> 24) << 8 | ((address >> 16) & 0xFFu) << 16 | ((address >> 8) & 0xFFu) << 24);
    bus.write32(0x040001AC, address & 0xFFu);
    bus.write32(0x040001A4, 0x80000000u | (size << 24));
  }
  std::uint32_t word(std::uint32_t address) {
    start(address, 7);
    return bus.read32(0x04100010);
  }
  // The processor takes each word.
  Bytes read(std::uint32_t address, std::uint32_t size) {
    Bytes out;
    const std::uint32_t first = address & ~(kBlock - 1);
    for (std::uint32_t block = first; block < address + size; block += kBlock) {
      start(block, 1);
      for (std::uint32_t i = 0; i < kBlock / 4; ++i) {
        const std::uint32_t w = bus.read32(0x04100010);
        for (int b = 0; b < 4; ++b) out.push_back(static_cast<std::uint8_t>(w >> (8 * b)));
      }
    }
    return Bytes(out.begin() + (address - first), out.begin() + (address - first) + size);
  }
  // DMA channel 3 takes each word into main memory.
  Bytes read_by_dma(std::uint32_t address, std::uint32_t size) {
    const std::uint32_t first = address & ~(kBlock - 1);
    std::uint32_t to = 0x02100000;
    for (std::uint32_t block = first; block < address + size; block += kBlock, to += kBlock) {
      bus.write32(0x040000DC, 0);
      bus.write32(0x040000D4, 0x04100010);
      bus.write32(0x040000D8, to);
      bus.write32(0x040000DC, 0x80000000u | (1u << 26) | (2u << 23) | (1u << 25) | (5u << 27) | 1);
      start(block, 1);
    }
    bus.write32(0x040000DC, 0);  // Else it goes on taking the words.
    Bytes out;
    for (std::uint32_t i = 0; i < size; ++i) out.push_back(bus.read8(0x02100000 + (address - first) + i));
    return out;
  }
  bd::rom::FileRange entry(std::uint16_t id) {
    const std::uint32_t at = rom.header().fat.offset + id * 8u;
    const std::uint32_t begin = word(at), end = word(at + 4);
    return {begin, end - begin};
  }
  Bytes file(const std::string& path, bool by_dma = false) {
    const auto range = entry(rom.fs().find(path)->file_id);
    return by_dma ? read_by_dma(range.offset, range.size) : read(range.offset, range.size);
  }
};

// Generated, with everything the game reads where it can be read.
Bytes game_image() {
  bd_test::RomSpec spec = bd_test::default_spec();
  spec.tables_from = 0x9000;
  return bd_test::build_rom(spec).image;
}

struct Fixture {
  bd_test::TempDir dir;
  Rom rom;
  explicit Fixture(Bytes image = game_image())
      : rom(Rom::from_bytes(std::move(image)).value()) {}

  void put(const std::string& path, const Bytes& data) const {
    const fs::path file = dir.path() / path;
    fs::create_directories(file.parent_path());
    std::ofstream(file, std::ios::binary)
        .write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
  }
  void put(const std::string& path, const std::string& text) const { put(path, Bytes(text.begin(), text.end())); }
  ModList find() const { return bd::mods::find_mods(dir.path()); }
  Bytes original(const std::string& path) const {
    const bd::ByteSpan b = rom.file(rom.fs().find(path)->file_id).value();
    return Bytes(b.begin(), b.end());
  }
};

bool any_has(const std::vector<std::string>& lines, const std::string& text) {
  return std::any_of(lines.begin(), lines.end(), [&](const std::string& l) { return l.find(text) != std::string::npos; });
}

Bytes bytes(bd::ByteSpan b) { return Bytes(b.begin(), b.end()); }

const bd::mods::Used* used(const Replacements& files, const std::string& path) {
  for (const auto& u : files.used())
    if (u.path == path) return &u;
  static const bd::mods::Used none{"none", 999, {}, 0, 0, {}, false, {}};
  return &none;
}

}  // namespace

TEST(mods_replace_files_of_any_size) {
  Fixture f;
  const Bytes smaller = sample_data(10, 101), larger = sample_data(150000, 102), equal = sample_data(64, 103);
  REQUIRE(f.original("data/model/town.bin").size() == 700 && f.original("script/ev/0001.bin").size() == 64);
  f.put("one/files/data/model/town.bin", smaller);
  f.put("one/files/readme.txt", larger);
  f.put("one/files/script/ev/0001.bin", equal);
  const ModList list = f.find();
  REQUIRE(list.mods.size() == 1 && list.problems.empty() && list.mods[0].problems.empty());
  const Replacements files(f.rom, list.mods);
  CHECK(files.problems().empty());
  REQUIRE(files.replaced().size() == 3);

  Game game(f.rom, files.patches());
  for (bool by_dma : {false, true}) {
    CHECK(game.file("data/model/town.bin", by_dma) == smaller);
    CHECK(game.file("readme.txt", by_dma) == larger);
    CHECK(game.file("script/ev/0001.bin", by_dma) == equal);
  }
  // Every other file is the game's own, and so are the table's other entries.
  for (const auto& named : f.rom.fs().named_files()) {
    if (files.file(named.file_id)) continue;
    CHECK(game.file(named.path) == f.original(named.path));
  }
  for (const auto& overlay : f.rom.arm9_overlays()) {
    const auto range = game.entry(overlay.file_id);
    CHECK(range.offset == f.rom.fs().ranges()[overlay.file_id].offset);
    CHECK(range.size == f.rom.fs().ranges()[overlay.file_id].size);
  }
  CHECK(game.card.statistics().highest_address >= f.rom.bytes().size());
}

TEST(mods_reads_across_file_borders) {
  Fixture f;
  const Bytes a = sample_data(0x203, 7), b = sample_data(0x1FE, 8);
  f.put("one/files/data/model/town.bin", a);
  f.put("one/files/readme.txt", b);
  const Replacements files(f.rom, f.find().mods);
  REQUIRE(files.replaced().size() == 2);
  const auto& first = files.replaced()[0].address < files.replaced()[1].address ? files.replaced()[0] : files.replaced()[1];
  const auto& second = &first == &files.replaced()[0] ? files.replaced()[1] : files.replaced()[0];
  // Each on a block of its own; between them nothing, which reads as FF.
  CHECK(first.address % kBlock == 0 && second.address % kBlock == 0);
  Bytes expected(second.address - first.address, 0xFF);
  const bd::ByteSpan x = *files.file(first.file_id), y = *files.file(second.file_id);
  std::copy(x.begin(), x.end(), expected.begin());
  expected.insert(expected.end(), y.begin(), y.end());
  Game game(f.rom, files.patches());
  CHECK(game.read(first.address, static_cast<std::uint32_t>(expected.size())) == expected);
  CHECK(game.read_by_dma(first.address, static_cast<std::uint32_t>(expected.size())) == expected);
  // The table's patch ends where the game's own bytes go on.
  const auto fat = f.rom.header().fat;
  const Bytes around = game.read(fat.offset - 8, fat.size + 24);
  const bd::ByteSpan own = f.rom.bytes().subspan(fat.offset - 8, fat.size + 24);
  CHECK(std::equal(around.begin(), around.begin() + 8, own.begin()));
  CHECK(std::equal(around.end() - 16, around.end(), own.end() - 16));
}

TEST(cartridge_patches_word_by_word) {
  bd::nds::Interrupts irq;
  Fixture f;
  // Two patches that meet inside a word, one past the image's end, an empty
  // one; read at addresses that are not whole words.
  const Bytes a = {1, 2, 3}, b = {4, 5}, c = {6}, nothing;
  const std::uint32_t end = static_cast<std::uint32_t>(f.rom.bytes().size());
  Game game(f.rom, {{end + 2, c}, {0x8103, b}, {0x8100, a}, {0x8200, nothing}});
  const auto own = [&](std::uint32_t at) { return static_cast<std::uint32_t>(f.rom.bytes()[at]); };
  CHECK(game.word(0x8100) == 0x04030201u);
  CHECK(game.word(0x8104) == (5u | own(0x8105) << 8 | own(0x8106) << 16 | own(0x8107) << 24));
  CHECK(game.word(0x80FE) == (own(0x80FE) | own(0x80FF) << 8 | 1u << 16 | 2u << 24));
  CHECK(game.word(0x8200) == bd::le32(f.rom.bytes(), 0x8200));
  CHECK(game.word(end) == 0xFF06FFFFu);
  CHECK(game.card.statistics().reads_beyond_the_end == 0);
  CHECK(game.word(end + 4) == bd::nds::Cartridge::kNoData);
  CHECK(game.card.statistics().reads_beyond_the_end == 1);
}

TEST(mods_none_leaves_every_read_as_it_was) {
  Fixture f;
  // No folder, an empty one, and a mod none of whose files are the game's.
  CHECK(bd::mods::find_mods(f.dir.path() / "missing").mods.empty());
  CHECK(Replacements(f.rom, f.find().mods).patches().empty());
  f.put("one/files/no/such/file.bin", sample_data(8, 1));
  const Replacements files(f.rom, f.find().mods);
  CHECK(files.patches().empty() && files.replaced().empty());
  Game with(f.rom, files.patches()), without(f.rom, {});
  const std::uint32_t size = static_cast<std::uint32_t>(f.rom.bytes().size());
  const Bytes all = with.read(0x8000, size - 0x8000 + 0x400);
  CHECK(all == without.read(0x8000, size - 0x8000 + 0x400));
  CHECK(std::equal(f.rom.bytes().begin() + 0x8000, f.rom.bytes().end(), all.begin()));
  CHECK(with.card.statistics().reads_beyond_the_end == without.card.statistics().reads_beyond_the_end);
  CHECK(with.card.statistics().data_bytes == without.card.statistics().data_bytes);
}

TEST(mods_the_later_folder_wins) {
  Fixture f;
  const Bytes from_a = sample_data(100, 1), from_b = sample_data(200, 2), alone = sample_data(30, 3);
  f.put("B-second/files/readme.txt", from_b);
  f.put("a-first/files/readme.txt", from_a);
  f.put("a-first/files/data/model/town.bin", alone);
  ModList list = f.find();
  REQUIRE(list.mods.size() == 2);
  CHECK(list.mods[0].folder == "a-first" && list.mods[1].folder == "B-second");  // Capitals do not count.
  const Replacements files(f.rom, list.mods);
  Game game(f.rom, files.patches());
  CHECK(game.file("readme.txt") == from_b);
  CHECK(game.file("data/model/town.bin") == alone);
  for (const auto& r : files.used()) {
    if (r.path == "readme.txt") CHECK(r.mod == 1 && r.not_used == std::vector<std::size_t>{0});
    else CHECK(r.mod == 0 && r.not_used.empty());
  }
  // The later mod's file is gone since: the earlier one's is used.
  fs::remove(f.dir.path() / "B-second/files/readme.txt");
  const Replacements fallen(f.rom, list.mods);
  CHECK(any_has(fallen.problems(), "B-second: readme.txt is not used: it cannot be read"));
  Game after(f.rom, fallen.patches());
  CHECK(after.file("readme.txt") == from_a);
}

TEST(mods_refused_files) {
  Bytes image = game_image();
  // The overlay table points overlay 4 at a file with a name (the last).
  Fixture plain;
  const std::uint16_t named = plain.rom.fs().find("script/ev/0001.bin")->file_id;
  bd_test::put_le32(image, plain.rom.header().arm9_overlays.offset + 4 * 32 + 24, named);
  Fixture f(image);
  f.put("m/files/script/ev/0001.bin", sample_data(64, 1));  // An overlay.
  f.put("m/files/overlay9_0001.bin", sample_data(64, 1));
  f.put("m/files/arm9.bin", sample_data(64, 1));
  f.put("m/files/README.TXT", sample_data(64, 1));
  f.put("m/files/data/other.bin", sample_data(64, 1));
  f.put("m/files/data/model/town.bin", Bytes{});
  const ModList list = f.find();
  const Replacements files(f.rom, list.mods);
  CHECK(files.replaced().empty() && files.patches().empty());
  CHECK(files.problems().size() == 6);
  CHECK(any_has(files.problems(), "script/ev/0001.bin is not used: it is part of the game's program"));
  CHECK(any_has(files.problems(), "overlay9_0001.bin is not used: it is part of the game's program"));
  CHECK(any_has(files.problems(), "arm9.bin is not used: it is part of the game's program"));
  CHECK(any_has(files.problems(), "README.TXT is not used: the game's file is readme.txt"));
  CHECK(any_has(files.problems(), "data/other.bin is not used: the game has no such file"));
  CHECK(any_has(files.problems(), "town.bin is not used: it is empty"));
}

TEST(mods_huge_files_and_paths_out_of_the_folder) {
  Fixture f;
  // A file only as long as is too much: nothing is written for its length.
  f.put("m/files/readme.txt", Bytes{1});
  std::error_code ec;
  fs::resize_file(f.dir.path() / "m/files/readme.txt", bd::mods::kLargestFile + 1, ec);
  if (ec) SKIP("no room for a large file");
  CHECK(any_has(Replacements(f.rom, f.find().mods).problems(), "readme.txt is not used: it is larger than 128 MiB"));

  // Paths no folder gives, as if one did.
  Mod mod;
  mod.name = "m";
  f.put("secret.bin", Bytes{9});
  mod.files = {{"../secret.bin", f.dir.path() / "secret.bin", 1}, {"/readme.txt", f.dir.path() / "secret.bin", 1}};
  const Replacements files(f.rom, {mod});
  CHECK(files.replaced().empty() && files.problems().size() == 2);

}

TEST(mods_no_room_left) {
  Fixture f;
  f.put("m/files/readme.txt", sample_data(0x1000, 1));
  f.put("m/files/data/model/town.bin", sample_data(0x1000, 2));
  const ModList list = f.find();
  const std::uint64_t start = Replacements(f.rom, list.mods).replaced().at(0).address;
  const Replacements files(f.rom, list.mods, start + 0x1800);
  CHECK(files.replaced().size() == 1 && files.problems().size() == 1);
  CHECK(any_has(files.problems(), "there is no room left on the cartridge"));
  CHECK(Replacements(f.rom, list.mods, start + 0x2000).replaced().size() == 2);
}

TEST(mods_links_are_not_followed) {
  Fixture f;
  f.put("outside.bin", sample_data(64, 5));
  f.put("elsewhere/town.bin", sample_data(64, 5));
  f.put("m/files/data/font/main.nftr", sample_data(64, 6));
  std::error_code ec;
  fs::create_symlink(f.dir.path() / "outside.bin", f.dir.path() / "m/files/readme.txt", ec);
  if (ec) SKIP("links cannot be made here");
  fs::create_directory_symlink(f.dir.path() / "elsewhere", f.dir.path() / "m/files/data/model", ec);
  fs::create_directory_symlink(f.dir.path() / "m", f.dir.path() / "linked", ec);
  fs::create_directories(f.dir.path() / "n");
  fs::create_directory_symlink(f.dir.path() / "elsewhere", f.dir.path() / "n/files", ec);
  fs::create_symlink(f.dir.path() / "outside.bin", f.dir.path() / "n/mod.ini", ec);
  REQUIRE(!ec);
  const ModList list = f.find();
  CHECK(any_has(list.problems, "linked is not used: it is a link"));
  CHECK(any_has(list.problems, "outside.bin is not used: a mod is a folder"));
  REQUIRE(list.mods.size() == 3);  // "elsewhere" is one, with nothing in it.
  const Mod& m = list.mods[1];
  CHECK(m.files.size() == 1 && m.files[0].path == "data/font/main.nftr");
  CHECK(any_has(m.problems, "readme.txt is not used: it is a link"));
  CHECK(any_has(m.problems, "data/model is not used: it is a link"));
  const Mod& n = list.mods[2];
  CHECK(n.files.empty() && any_has(n.problems, "\"files\" is not a folder of its own"));
  CHECK(any_has(n.problems, "mod.ini is not read"));
}

TEST(mods_ini) {
  Fixture f;
  f.put("signs/mod.ini", std::string("\xEF\xBB\xBF[mod]\r\n; a comment\r\nName = Better signs\r\nauthor=Someone\r\n"
                                     "version = 1.0\r\ndescription = Bigger; a = b\tc\r\nurl = x\r\nnonsense\r\n"));
  f.put("signs/files/readme.txt", Bytes{1});
  f.put("plain/files/readme.txt", Bytes{1});
  f.put("huge/mod.ini", std::string(100000, 'x'));
  f.put("long/mod.ini", "name = " + std::string(199, 'a') + "\xC3\xA9 and more\n");
  f.put("packed.zip", std::string("PK"));
  const ModList list = f.find();
  REQUIRE(list.mods.size() == 4);
  CHECK(any_has(list.problems, "packed.zip is not used: unpack it"));
  CHECK(any_has(list.mods[0].problems, "mod.ini is not read: it is larger"));
  CHECK(any_has(list.mods[0].problems, "it has no folder \"files\""));
  CHECK(list.mods[1].name == std::string(199, 'a'));  // Not cut inside the character.
  CHECK(list.mods[2].name == "plain" && list.mods[2].title() == "plain");
  const Mod& signs = list.mods[3];
  CHECK(signs.name == "Better signs" && signs.author == "Someone" && signs.version == "1.0");
  CHECK(signs.description == "Bigger; a = b c");
  CHECK(signs.problems.size() == 2 && any_has(signs.problems, "line 7") && any_has(signs.problems, "line 8"));
  CHECK(signs.title() == "Better signs 1.0 by Someone (signs)");
}

TEST(mods_compress_what_the_game_has_compressed) {
  Fixture f;
  const Bytes plain = sample_data(3000, 9), packed = bd::rom::pack(bd::rom::FileFormat::Lz40, sample_data(400, 10)).value();
  f.put("m/files/model/hero.cbmdl", plain);        // The game's own is LZ40,
  f.put("m/files/model/twice.nsbtx", plain);       // twice,
  f.put("m/files/data/model/hero.nsbmd", plain);   // LZ10,
  f.put("m/files/model/packed.narc", packed);      // LZ40 as this one is already,
  f.put("m/files/model/hero.cbarc", packed);       // and not compressed.
  const Replacements files(f.rom, f.find().mods);
  CHECK(files.replaced().size() == 5);
  CHECK(files.problems().size() == 1);
  CHECK(any_has(files.problems(), "model/hero.cbarc is LZ40 and the game's own is not compressed"));
  Game game(f.rom, files.patches());
  using bd::rom::FileFormat;
  const std::pair<const char*, std::vector<FileFormat>> kinds[] = {
      {"model/hero.cbmdl", {FileFormat::Lz40}},
      {"model/twice.nsbtx", {FileFormat::Lz40, FileFormat::Lz40}},
      {"data/model/hero.nsbmd", {FileFormat::Lz10}}};
  for (const auto& [path, layers] : kinds) {
    Bytes content;
    CHECK(bd::rom::compression_layers(game.file(path), &content) == layers);
    CHECK(content == plain);
    CHECK(used(files, path)->mod == 0 && !used(files, path)->compressed.empty() && used(files, path)->size == 3000);
  }
  CHECK(used(files, "model/twice.nsbtx")->compressed == "LZ40 in LZ40");
  CHECK(game.file("model/packed.narc") == packed && used(files, "model/packed.narc")->compressed.empty());

  // Packed by another tool, without LZ40's mark for the end, which the game
  // needs: packed anew.
  {
    Fixture h;
    const Bytes no_mark = bd_test::lz40_compress(plain);
    h.put("m/files/model/hero.cbmdl", no_mark);
    const Replacements anew(h.rom, h.find().mods);
    REQUIRE(anew.replaced().size() == 1 && anew.problems().empty());
    const Bytes read = Game(h.rom, anew.patches()).file("model/hero.cbmdl");
    Bytes content;
    bool ended = false;
    CHECK(read != no_mark && bd::rom::compression_layers(read, &content, &ended).size() == 1);
    CHECK(ended && content == plain && anew.used()[0].compressed == "LZ40");
  }

  // One layer is there, the outer is not.
  Fixture g;
  g.put("m/files/model/twice.nsbtx", packed);
  const Replacements outer(g.rom, g.find().mods);
  REQUIRE(outer.replaced().size() == 1 && outer.problems().empty());
  CHECK(bd::rom::lz40_decompress_file(Game(g.rom, outer.patches()).file("model/twice.nsbtx")).value() == packed);

  // More than a packed file can hold: the game's own stays.
  g.put("m/files/model/twice.nsbtx", Bytes(bd::rom::kMostPacked + 1));
  const Replacements large(g.rom, g.find().mods);
  CHECK(large.replaced().empty() && any_has(large.problems(), "it cannot be compressed as the game's own is"));
}

TEST(mods_replace_members_of_archives) {
  Fixture f;
  const Bytes texture = sample_data(900, 1), third = sample_data(33, 2), inner = sample_data(5000, 3);
  f.put("m/files/model/hero.cbarc/hero.nsbtx", texture);
  f.put("m/files/model/hero.cbarc/0002.bin", third);
  f.put("m/files/model/packed.narc/0000.bin", inner);
  const Replacements files(f.rom, f.find().mods);
  CHECK(files.problems().empty());
  CHECK(files.replaced().size() == 2 && files.used().size() == 3);
  Game game(f.rom, files.patches());

  const Bytes was = f.original("model/hero.cbarc");
  const Bytes is = game.file("model/hero.cbarc", true);
  const auto before = bd::rom::Narc::parse(was), after = bd::rom::Narc::parse(is);
  REQUIRE(before.ok() && after.ok() && after.value().file_count() == 3);
  for (std::size_t i = 0; i < 3; ++i) CHECK(after.value().name(i) == before.value().name(i));
  // The first is LZ40 in the game's archive, so it is in this one.
  CHECK(bd::rom::lz40_decompress_file(after.value().file(0)).value() == texture);
  CHECK(used(files, "model/hero.cbarc/hero.nsbtx")->compressed == "LZ40");
  CHECK(bytes(after.value().file(1)) == bytes(before.value().file(1)));
  CHECK(bytes(after.value().file(2)) == third);

  // The archive is compressed as a whole, as before.
  const auto unpacked = bd::rom::lz40_decompress_file(game.file("model/packed.narc"));
  REQUIRE(unpacked.ok());
  CHECK(bytes(bd::rom::Narc::parse(unpacked.value()).value().file(0)) == inner);
}

TEST(mods_members_conflict_one_by_one) {
  Fixture f;
  const Bytes a = sample_data(50, 1), b = sample_data(60, 2), c = sample_data(68, 3);
  f.put("a/files/model/hero.cbarc/hero.nsbca", a);
  f.put("a/files/model/hero.cbarc/0002.bin", a);
  f.put("b/files/model/hero.cbarc/0002.bin", b);
  {
    const Replacements files(f.rom, f.find().mods);
    const Bytes made = Game(f.rom, files.patches()).file("model/hero.cbarc");
    const auto narc = bd::rom::Narc::parse(made);
    REQUIRE(narc.ok());
    CHECK(bytes(narc.value().file(1)) == a && bytes(narc.value().file(2)) == b);
    CHECK(used(files, "model/hero.cbarc/hero.nsbca")->not_used.empty());
    CHECK(used(files, "model/hero.cbarc/0002.bin")->mod == 1);
    CHECK(used(files, "model/hero.cbarc/0002.bin")->not_used == std::vector<std::size_t>{0});
  }
  // A whole archive after them: theirs are gone. Members after it go into it,
  // by the names it has.
  const Bytes whole = bd_test::build_narc({{"new.bin", c}, {"other.bin", c}});
  f.put("c/files/model/hero.cbarc", whole);
  f.put("d/files/model/hero.cbarc/new.bin", a);
  f.put("d/files/model/hero.cbarc/hero.nsbca", a);
  {
    const Replacements files(f.rom, f.find().mods);
    const Bytes made = Game(f.rom, files.patches()).file("model/hero.cbarc");
    CHECK(made == bd_test::build_narc({{"new.bin", a}, {"other.bin", c}}));
    CHECK(files.used().size() == 2);
    CHECK(used(files, "model/hero.cbarc")->mod == 2);
    CHECK(used(files, "model/hero.cbarc")->not_used == (std::vector<std::size_t>{0, 1}));
    CHECK(used(files, "model/hero.cbarc/new.bin")->mod == 3);
    CHECK(files.problems().size() == 1);
    CHECK(any_has(files.problems(), "d: model/hero.cbarc/hero.nsbca is not used: the game's archive has no such member"));
  }
  // The whole file cannot be read any more: the earlier members are back.
  const ModList list = f.find();
  fs::remove(f.dir.path() / "c/files/model/hero.cbarc");
  const Replacements files(f.rom, list.mods);
  const Bytes made = Game(f.rom, files.patches()).file("model/hero.cbarc");
  CHECK(bytes(bd::rom::Narc::parse(made).value().file(1)) == a);  // d's, after a's.
  CHECK(used(files, "model/hero.cbarc/hero.nsbca")->mod == 3);
}

TEST(mods_members_of_archives_in_archives) {
  const Bytes own = sample_data(44, 1);
  bd_test::RomSpec spec = bd_test::default_spec();
  spec.tables_from = 0x9000;
  const Bytes inside = bd_test::lz40_compress(bd_test::build_narc({{"x.bin", own}, {"y.bin", own}}));
  Bytes deep = bd_test::build_narc({{"", own}});
  for (int i = 0; i < 12; ++i) deep = bd_test::build_narc({{"", deep}});
  for (auto& file : spec.files) {
    if (file.first == "model/hero.cbarc") file.second = bd_test::build_narc({{"in.narc", inside}, {"z.bin", own}});
    if (file.first == "model/packed.narc") file.second = deep;
  }
  Fixture f(bd_test::build_rom(spec).image);
  const Bytes other = sample_data(500, 2);
  f.put("m/files/model/hero.cbarc/in.narc/y.bin", other);
  std::string far = "m/files/model/packed.narc";
  for (int i = 0; i < 12; ++i) far += "/0000.bin";
  f.put(far, other);
  const Replacements files(f.rom, f.find().mods);
  CHECK(files.replaced().size() == 1);
  CHECK(files.problems().size() == 1 && any_has(files.problems(), "it lies in too many archives"));
  CHECK(used(files, "model/hero.cbarc/in.narc/y.bin")->mod == 0);
  const Bytes made = Game(f.rom, files.patches()).file("model/hero.cbarc");
  const auto outer = bd::rom::Narc::parse(made);
  REQUIRE(outer.ok());
  CHECK(bytes(outer.value().file(1)) == own);
  const auto unpacked = bd::rom::lz40_decompress_file(outer.value().file(0));
  REQUIRE(unpacked.ok());
  CHECK(unpacked.value() == bd_test::build_narc({{"x.bin", own}, {"y.bin", other}}));
}

TEST(mods_refused_members) {
  Fixture f;
  // Names that differ in capitals alone are one on Windows: a mod for each.
  f.put("m-capitals/files/model/hero.cbarc/HERO.nsbca", Bytes{1});
  f.put("m-folder/files/MODEL/packed.narc/0000.bin", Bytes{1});
  f.put("m/files/model/hero.cbarc/0001.bin", Bytes{1});  // It has a name.
  f.put("m/files/model/hero.cbarc/hero.nsbca/x.bin", Bytes{1});
  f.put("m/files/model/hero.cbarc/0002.bin", Bytes{});
  f.put("m/files/readme.txt/0000.bin", Bytes{1});
  const Replacements files(f.rom, f.find().mods);
  CHECK(files.replaced().empty() && files.used().empty() && files.patches().empty());
  CHECK(files.problems().size() == 6);
  CHECK(any_has(files.problems(), "HERO.nsbca is not used: the member is hero.nsbca, and capitals must match"));
  CHECK(any_has(files.problems(), "0001.bin is not used: the game's archive has no such member"));
  CHECK(any_has(files.problems(), "x.bin is not used: model/hero.cbarc/hero.nsbca is neither an archive nor a file with textures"));
  CHECK(any_has(files.problems(), "0002.bin is not used: it is empty"));
  CHECK(any_has(files.problems(), "0000.bin is not used: readme.txt is neither an archive nor a file with textures"));
  CHECK(any_has(files.problems(), "MODEL/packed.narc/0000.bin is not used: the game's file is model/packed.narc"));
}

TEST(mods_archives_with_any_damage) {
  const Bytes good = bd_test::build_narc({{"a.bin", sample_data(90, 1)}, {"", sample_data(50, 2)}, {"c.bin", sample_data(70, 3)}});
  Fixture f;
  f.put("a/files/model/hero.cbarc", good);
  f.put("b/files/model/hero.cbarc/a.bin", sample_data(200, 4));
  f.put("b/files/model/hero.cbarc/0001.bin", sample_data(20, 5));
  const std::vector<Mod> mods = f.find().mods;
  std::uint32_t random = 4711;
  const auto next = [&random] { return random = random * 1664525u + 1013904223u, random >> 8; };
  std::size_t rebuilt = 0;
  for (int round = 0; round < 1500; ++round) {
    Bytes bad = good;
    for (std::uint32_t i = 0, n = 1 + next() % 3; i < n; ++i) bad[next() % 90] = static_cast<std::uint8_t>(next());
    f.put("a/files/model/hero.cbarc", bad);
    const Replacements files(f.rom, mods);
    REQUIRE(files.replaced().size() == 1);  // At the least the damaged file itself.
    if (files.used().size() == 1) CHECK(bytes(*files.file(files.replaced()[0].file_id)) == bad && !files.problems().empty());
    else ++rebuilt;
  }
  CHECK(rebuilt > 20);
}

TEST(mods_go_in_the_empty_end_of_the_chip) {
  Bytes image = game_image();
  const std::size_t used = image.size();
  image.resize(used + 0x4000, 0xFF);
  Fixture padded(image);
  padded.put("m/files/readme.txt", sample_data(0x1000, 3));
  {
    const Replacements files(padded.rom, padded.find().mods);
    REQUIRE(files.replaced().size() == 1);
    CHECK(files.replaced()[0].address > used && files.replaced()[0].address < image.size());
    Game game(padded.rom, files.patches());
    CHECK(game.file("readme.txt") == sample_data(0x1000, 3));
  }
  // Something is there after all: nothing of the image is covered.
  image[used + 0x3000] = 0x12;
  Fixture other(image);
  other.put("m/files/readme.txt", sample_data(0x1000, 3));
  const Replacements files(other.rom, other.find().mods);
  REQUIRE(files.replaced().size() == 1);
  CHECK(files.replaced()[0].address >= image.size());
}

TEST(mods_switched_on_and_off) {
  using bd::mods::is_on;
  using bd::mods::with_switch;
  CHECK(is_on("", "a"));
  std::string off = with_switch("", "a b", false);
  off = with_switch(off, "c", false);
  off = with_switch(off, "c", false);
  CHECK(off == "/a b/c/");
  CHECK(!is_on(off, "a b") && !is_on(off, "c") && is_on(off, "a") && is_on(off, "b"));
  off = with_switch(off, "a b", true);
  CHECK(off == "/c/" && is_on(off, "a b"));
  CHECK(with_switch(off, "c", true).empty());
}

namespace {

Bytes image_with(std::vector<std::pair<std::string, Bytes>> files) {
  bd_test::RomSpec spec;
  spec.tables_from = 0x9000;
  spec.files = std::move(files);
  return bd_test::build_rom(spec).image;
}
// A picture, all of one colour (red lowest).
Bytes png_of(int width, int height, std::uint32_t colour) {
  const std::vector<std::uint32_t> pixels(static_cast<std::size_t>(width * height), colour);
  return bd::gfx::png_bytes(width, height, pixels.data());
}
Bytes unpacked(const Bytes& file) {
  Bytes content;
  bd::rom::compression_layers(file, &content);
  return content;
}
// The first pixel of a texture of a file, by its name in the export.
std::uint32_t first_pixel(const Bytes& file, const std::string& name) {
  const Bytes content = unpacked(file);
  const auto at = bd::assets::find_3d_file(content);
  REQUIRE(at.has_value());
  const auto set = bd::assets::TextureSet::parse(bd::ByteSpan(content).subspan(*at));
  REQUIRE(set.ok());
  for (const auto& p : bd::assets::named_pictures(set.value(), {}))
    if (p.name == name) return bd::le32(set.value().decode(p.texture, p.palette).value().rgba, 0);
  return 0;
}
Bytes member(const Bytes& archive, std::size_t index) {
  const Bytes content = unpacked(archive);
  const auto narc = bd::rom::Narc::parse(content);
  REQUIRE(narc.ok() && index < narc.value().file_count());
  return bytes(narc.value().file(index));
}

constexpr std::uint32_t kBlue = 0xFFFF0000, kGreen = 0xFF00FF00;

// A character as the game has it: its palette is one of those for many.
Bytes character(std::uint32_t palette) {
  bd_test::PaletteSpec colours{"hero_pl", {}};
  for (unsigned i = 0; i < 256; ++i) colours.colours.push_back(static_cast<std::uint16_t>(i * 3));
  Bytes texels(64, 7);
  texels[63] = 0;
  const Bytes textures = bd_test::nitro_file(
      "BTX0", {bd_test::tex0_block({{.name = "hero", .format = 4, .texels = texels, .table = {}}}, {colours})});
  bd_test::ByteWriter description;
  description.text("MDLR").u8(0).u32(4).text("hero").u8(0).text("PLTT").u8(0).u32(4).u32(palette).text("REND").u8(0);
  return bd_test::lz40_compress(bd_test::build_narc(
      {{"mdl.mdlr", bd_test::lz40_compress(description.bytes)}, {"mdl.nsbtxbin", bd_test::lz40_compress(textures)}}));
}
Bytes shared_file(std::uint16_t first) {
  return bd_test::nitro_file("BTX0", {bd_test::tex0_block({}, {{"many_pl", {first, 1, 2, 3}}})});
}

}  // namespace

TEST(mods_take_back_what_was_exported) {
  Fixture f(image_with(bd_test::export_files_of_a_rom()));
  const auto counts = bd::assets::export_files(f.rom, "/", f.dir.path() / "m/files");
  REQUIRE(counts.ok());
  // Its pictures only, as they are: all are used, and what is in the game's
  // files stays as it was.
  std::vector<fs::path> others;
  for (const auto& e : fs::recursive_directory_iterator(f.dir.path() / "m/files"))
    if (e.is_regular_file() && e.path().extension() != ".png") others.push_back(e.path());
  for (const fs::path& p : others) fs::remove(p);
  const Replacements files(f.rom, f.find().mods);
  CHECK(files.problems().empty());
  CHECK(files.used().size() == counts.value().textures);
  CHECK(std::all_of(files.used().begin(), files.used().end(), [](const auto& u) { return u.texture && u.note.empty(); }));
  CHECK(files.replaced().size() == 4);
  Game game(f.rom, files.patches());
  for (const std::string path : {"map/field/field.nsbtx", "chr/hero.narc", "chr/fire.cbmdl"})
    CHECK(unpacked(game.file(path)) == unpacked(f.original(path)));
}

TEST(mods_paint_textures) {
  Fixture f(image_with(bd_test::export_files_of_a_rom()));
  f.put("a/files/map/field/field.nsbtx/stone.png", png_of(8, 8, kBlue));
  f.put("a/files/chr/hero.narc/0003/stone.png", png_of(8, 8, kBlue));
  f.put("a/files/chr/fire.cbmdl/flame.png", png_of(8, 8, kBlue));
  f.put("a/files/map/world.narc/0001/0000.bin/land.png", png_of(8, 8, kBlue));  // As a member's file is named.
  f.put("b/files/chr/hero.narc/0003/stone.png", png_of(8, 8, kGreen));
  f.put("b/files/map/world.narc/0001/0001/sea.png", png_of(8, 8, kGreen));
  const Replacements files(f.rom, f.find().mods);
  CHECK(files.problems().empty());
  CHECK(files.replaced().size() == 4 && files.used().size() == 5);
  Game game(f.rom, files.patches());
  CHECK(first_pixel(game.file("map/field/field.nsbtx"), "stone") == kBlue);
  // Compressed twice, as the game's own is.
  CHECK(bd::rom::compression_layers(game.file("map/field/field.nsbtx")).size() == 2);
  CHECK(first_pixel(member(game.file("chr/hero.narc"), 3), "stone") == kGreen);
  CHECK(used(files, "chr/hero.narc/0003.bin/stone.png")->mod == 1);
  CHECK(used(files, "chr/hero.narc/0003.bin/stone.png")->not_used == std::vector<std::size_t>{0});
  CHECK(first_pixel(game.file("chr/fire.cbmdl"), "flame") == kBlue);
  const Bytes land = member(game.file("map/world.narc"), 1);
  CHECK(first_pixel(member(land, 0), "land") == kBlue && first_pixel(member(land, 1), "sea") == kGreen);
  CHECK(used(files, "map/world.narc/0001.bin/0000.bin/land.png")->text("Mod") ==
        "map/world.narc/0001.bin/0000.bin/land.png: the picture of Mod");
}

TEST(mods_textures_go_into_a_whole_file) {
  Fixture f(image_with(bd_test::export_files_of_a_rom()));
  const Bytes own = bd_test::nitro_file("BTX0", {bd_test::one_texture("moss", {{"moss_pl", {0, 5, 0, 0}}})});
  f.put("a/files/map/field/field.nsbtx/stone.png", png_of(8, 8, kBlue));
  f.put("b/files/map/field/field.nsbtx", own);
  f.put("c/files/map/field/field.nsbtx/stone.png", png_of(8, 8, kBlue));  // Not in b's.
  f.put("c/files/map/field/field.nsbtx/moss.png", png_of(8, 8, kGreen));
  const Replacements files(f.rom, f.find().mods);
  Game game(f.rom, files.patches());
  CHECK(first_pixel(game.file("map/field/field.nsbtx"), "moss") == kGreen);
  CHECK(used(files, "map/field/field.nsbtx")->not_used == std::vector<std::size_t>{0});
  CHECK(files.problems().size() == 1);
  CHECK(any_has(files.problems(), "c: map/field/field.nsbtx/stone.png is not used: the game's file has no such texture"));
}

TEST(mods_refused_textures) {
  Fixture f(image_with(bd_test::export_files_of_a_rom()));
  f.put("a/files/chr/hero.narc/0003/stone.png", png_of(8, 8, kBlue));
  f.put("b/files/chr/hero.narc/0003/stone.png", png_of(20, 16, kBlue));
  f.put("c/files/map/field/field.nsbtx/Stone.png", png_of(8, 8, kBlue));  // Not in b: one name on Windows.
  f.put("b/files/map/field/field.nsbtx/stone.png", std::string("not a picture"));
  f.put("b/files/chr/hero.narc/0009/stone.png", png_of(8, 8, kBlue));
  f.put("b/files/chr/hero.narc/3/stone.png", png_of(8, 8, kBlue));
  f.put("b/files/sound.sdat/stone.png", png_of(8, 8, kBlue));
  const Replacements files(f.rom, f.find().mods);
  // The earlier mod's is used where the later one's cannot be.
  CHECK(files.replaced().size() == 1 && files.used().size() == 1 && files.used()[0].mod == 0);
  CHECK(files.problems().size() == 6);
  CHECK(any_has(files.problems(), "stone.png is not used: it is 20 x 16, and the game's is 8 x 8: a picture has that size, or 2 to 8 times as many pixels both ways (16 x 16 to 64 x 64)"));
  CHECK(any_has(files.problems(), "Stone.png is not used: the texture is stone.png, and capitals must match"));
  CHECK(any_has(files.problems(), "field.nsbtx/stone.png is not used: it is not a PNG file"));
  CHECK(any_has(files.problems(), "0009/stone.png is not used: the game's archive has no such member"));
  CHECK(any_has(files.problems(), "/3/stone.png is not used: the game's archive has no such member"));
  CHECK(any_has(files.problems(), "sound.sdat is neither an archive nor a file with textures"));
}

TEST(mods_characters_get_their_painted_colours) {
  const std::string path = "flmodel/hero.narc";
  const std::vector<std::pair<std::string, Bytes>> shared = {{"flmodel/pltttest1.nsbtx", shared_file(11)},
                                                             {"flmodel/pltttest2.nsbtx", shared_file(22)},
                                                             {"flmodel/pltttest3.nsbtx", shared_file(33)}};
  const auto rom_with = [&](std::uint32_t palette) {
    auto files = shared;
    files.push_back({path, character(palette)});
    return image_with(files);
  };
  const auto description = [&](const Bytes& archive) { return bd::assets::shared_palette(unpacked(member(archive, 0))); };
  {
    // A colour that the shared palette lacks.
    Fixture f(rom_with(1));
    f.put("m/files/flmodel/hero.narc/0001/hero.png", png_of(8, 8, kBlue));
    const Replacements files(f.rom, f.find().mods);
    const Bytes made = Game(f.rom, files.patches()).file(path);
    CHECK(files.problems().empty());
    CHECK(!description(made) && description(f.original(path)) == 2u);
    CHECK(first_pixel(member(made, 1), "hero") == kBlue);
    CHECK(used(files, path + "/mdl.nsbtxbin/hero.png")->note.find("a palette of its own now") != std::string::npos);
    // It is small, and compressed as before.
    CHECK(unpacked(member(made, 1)).size() == unpacked(member(f.original(path), 1)).size() - 512 + 16);
    CHECK(bd::rom::compression_layers(member(made, 0)).size() == 1);
  }
  {
    // Only one pixel: what was the shared palette's first colour stays that.
    Fixture f(rom_with(1));
    std::vector<std::uint32_t> pixels(64, 0xFF0000AD);  // Colour 7: 21 of red.
    pixels[0] = kBlue;
    pixels[63] = 0xFF000000;  // As the file has number 0.
    f.put("m/files/flmodel/hero.narc/mdl.nsbtxbin/hero.png", bd::gfx::png_bytes(8, 8, pixels.data()));
    const Replacements files(f.rom, f.find().mods);
    const Bytes textures = unpacked(member(Game(f.rom, files.patches()).file(path), 1));
    const auto set = bd::assets::TextureSet::parse(textures);
    REQUIRE(set.ok());
    CHECK(bd::le16(textures, set.value().palettes()[0].start) == 22);
    CHECK(textures[set.value().textures()[0].texels + 63] == 0);
  }
  {
    // Colours that it has: no palette of its own.
    Fixture f(rom_with(3));
    f.put("m/files/flmodel/hero.narc/0001/hero.png", png_of(8, 8, 0xFF00004A));  // 9 of red: colour 3.
    const Replacements files(f.rom, f.find().mods);
    const Bytes made = Game(f.rom, files.patches()).file(path);
    CHECK(description(made) == 3u && used(files, path + "/mdl.nsbtxbin/hero.png")->note.empty());
    CHECK(first_pixel(member(made, 1), "hero") == 0xFF00004D);
  }
  {
    // A mod's own file with other colours gets them too, but not where the
    // mod says itself what the description is.
    Fixture f(rom_with(0));
    const Bytes other = bd_test::nitro_file("BTX0", {bd_test::one_texture("hero", {{"hero_pl", {0, 5, 0, 0}}})});
    f.put("m/files/flmodel/hero.narc/mdl.nsbtxbin", other);
    const Replacements files(f.rom, f.find().mods);
    const Bytes made = Game(f.rom, files.patches()).file(path);
    CHECK(!description(made) && unpacked(member(made, 1)) == other);
    f.put("m/files/flmodel/hero.narc/mdl.mdlr", unpacked(member(f.original(path), 0)));
    const Replacements both(f.rom, f.find().mods);
    CHECK(description(Game(f.rom, both.patches()).file(path)) == 1u);
  }
  {
    // One mod with both, the picture first by its path: it goes into the file.
    Fixture f(rom_with(2));
    f.put("m/files/flmodel/hero.narc/0001/moss.png", png_of(8, 8, kGreen));
    f.put("m/files/flmodel/hero.narc/mdl.nsbtxbin",
          bd_test::nitro_file("BTX0", {bd_test::one_texture("moss", {{"moss_pl", {0, 5, 0, 0}}})}));
    const Replacements files(f.rom, f.find().mods);
    CHECK(files.used().size() == 2 && files.problems().empty());
    CHECK(first_pixel(member(Game(f.rom, files.patches()).file(path), 1), "moss") == kGreen);
  }
  {
    // One that has its own already; and the files of the shared ones.
    Fixture f(rom_with(2));
    f.put("m/files/flmodel/hero.narc/0001/hero.png", png_of(8, 8, kBlue));
    f.put("m/files/flmodel/pltttest1.nsbtx/many.png", png_of(8, 8, kBlue));
    const Replacements files(f.rom, f.find().mods);
    CHECK(files.replaced().size() == 1 && files.used()[0].note.empty());
    CHECK(any_has(files.problems(), "the game takes only the palette from flmodel/pltttest1.nsbtx"));
  }
}

namespace {

// A picture `times` as fine as one of 8 by 8: its texel (x, y) in the colour
// `at(x, y)`, with a pixel of it lighter and one darker by as much.
template <typename At>
Bytes finer_png(int times, const At& at) {
  const int side = 8 * times;
  std::vector<std::uint32_t> pixels(static_cast<std::size_t>(side * side));
  for (int y = 0; y < side; ++y)
    for (int x = 0; x < side; ++x) {
      const std::uint32_t c = at(x / times, y / times);
      const bool first = y % times == 0 && x % times == 0, second = y % times == 0 && x % times == 1;
      pixels[static_cast<std::size_t>(y * side + x)] = first ? c + 0x080808 : second ? c - 0x080808 : c;
    }
  return bd::gfx::png_bytes(side, side, pixels.data());
}
std::uint32_t checks(int x, int y) { return (x + y) % 2 == 0 ? 0xFFC63918u : 0xFF29A584u; }

std::vector<std::uint32_t> texels_of(const Bytes& file, const std::string& name, const std::vector<std::uint16_t>& other_colours = {}) {
  Bytes content = unpacked(file);
  auto set = bd::assets::TextureSet::parse(content);
  REQUIRE(set.ok());
  for (const auto& p : bd::assets::named_pictures(set.value(), {})) {
    if (p.name != name) continue;
    const std::size_t start = set.value().palettes()[*p.palette].start;
    for (std::size_t i = 0; i < other_colours.size(); ++i) {
      content[start + 2 * i] = static_cast<std::uint8_t>(other_colours[i]);
      content[start + 2 * i + 1] = static_cast<std::uint8_t>(other_colours[i] >> 8);
    }
    set = bd::assets::TextureSet::parse(content);
    const auto picture = set.value().decode(p.texture, p.palette).value();
    std::vector<std::uint32_t> texels;
    for (std::size_t i = 0; i < picture.rgba.size(); i += 4) texels.push_back(bd::le32(picture.rgba, i));
    return texels;
  }
  return {};
}

}  // namespace

TEST(mods_finer_pictures) {
  auto rom_files = bd_test::export_files_of_a_rom();
  for (auto& [path, file] : rom_files)  // With one palette, which can have new colours.
    if (path == "map/field/field.nsbtx") file = bd_test::nitro_file("BTX0", {bd_test::one_texture("stone", {{"stone_pl", {0, 5, 9, 0}}})});
  Fixture f(image_with(rom_files));
  f.put("a/files/map/field/field.nsbtx/stone.png", finer_png(4, checks));
  f.put("a/files/chr/hero.narc/0003/stone.png", finer_png(3, [](int x, int y) { return checks(x / 2, y); }));
  const Replacements files(f.rom, f.find().mods);
  CHECK(files.problems().empty());
  REQUIRE(files.fine_textures() != nullptr);
  CHECK(files.fine_textures()->size() == 2);
  CHECK(used(files, "map/field/field.nsbtx/stone.png")->text("Mod").starts_with(
      "map/field/field.nsbtx/stone.png: the picture of Mod, 4 times as fine"));
  // The game gets one of its own size, and is known by it.
  Game game(f.rom, files.patches());
  const auto field = texels_of(game.file("map/field/field.nsbtx"), "stone");
  REQUIRE(field.size() == 64);
  // The averages, in the DS's 32 steps of a colour.
  CHECK((field[0] & 0xF8F8F8) == (checks(0, 0) & 0xF8F8F8) && (field[1] & 0xF8F8F8) == (checks(1, 0) & 0xF8F8F8));
  const auto fine = files.fine_textures()->find(8, 8, field);
  REQUIRE(fine != nullptr);
  CHECK(fine->factor == 4 && fine->pixels->size() == 32 * 32 && fine->whole && (*fine->pixels)[0] == 0xFFCE4120);
  const auto hero = files.fine_textures()->find(8, 8, texels_of(member(game.file("chr/hero.narc"), 3), "stone"));
  CHECK(hero != nullptr && hero->factor == 3);
  // Not with another colour, size, or the texture as it was.
  auto faded = field;
  faded[9] ^= 0x08;
  CHECK(files.fine_textures()->find(8, 8, faded) == nullptr);
  CHECK(files.fine_textures()->find(16, 4, field) == nullptr);
  CHECK(files.fine_textures()->find(8, 8, texels_of(f.original("map/field/field.nsbtx"), "stone")) == nullptr);
  // One takes 4 KiB: the other has no room, and is used in the game's size.
  const Replacements little(f.rom, f.find().mods, bd::mods::kLargestCartridge, 5000);
  CHECK(little.used().size() == 2 && little.fine_textures()->size() == 1);
  CHECK(little.problems().size() == 1 && any_has(little.problems(), "is shown in the game's size only: the finer pictures of all mods"));
  // Without mods, or with none finer, there is nothing to look in.
  CHECK(Replacements(f.rom, {}).fine_textures() == nullptr);
  f.put("a/files/map/field/field.nsbtx/stone.png", png_of(8, 8, kBlue));
  f.put("a/files/chr/hero.narc/0003/stone.png", png_of(8, 8, kGreen));
  CHECK(Replacements(f.rom, f.find().mods).fine_textures() == nullptr);
}

// The game's own picture enlarged leaves its file as it was, also by a
// program that changes the colours a little.
TEST(mods_enlarged_pictures_change_no_byte) {
  Fixture f(image_with(bd_test::export_files_of_a_rom()));
  const auto own = texels_of(f.original("map/field/field.nsbtx"), "stone");
  for (const int change : {0, 7, 40}) {
    std::vector<std::uint32_t> pixels(16 * 16);
    for (std::size_t i = 0; i < pixels.size(); ++i) {
      const std::uint32_t c = own[i / 32 * 8 + i % 16 / 2];
      for (unsigned shift = 0; shift < 24; shift += 8) {
        const int part = static_cast<int>((c >> shift) & 255);
        pixels[i] |= static_cast<std::uint32_t>(part < 128 ? part + change : part - change) << shift;
      }
      pixels[i] |= c & 0xFF000000u;
    }
    f.put("a/files/map/field/field.nsbtx/stone.png", bd::gfx::png_bytes(16, 16, pixels.data()));
    const Replacements files(f.rom, f.find().mods);
    REQUIRE(files.used().size() == 1);
    Game game(f.rom, files.patches());
    CHECK((unpacked(game.file("map/field/field.nsbtx")) == unpacked(f.original("map/field/field.nsbtx"))) == (change < 40));
  }
}

TEST(mods_finer_pictures_that_cannot_be_told_apart) {
  Fixture f(image_with(bd_test::export_files_of_a_rom()));
  // All of one colour in the game's size.
  f.put("a/files/map/field/field.nsbtx/stone.png", finer_png(4, [](int, int) { return 0xFFC63918u; }));
  // Two that are the same there, but not in full.
  f.put("a/files/chr/hero.narc/0003/stone.png", finer_png(4, checks));
  f.put("a/files/chr/fire.cbmdl/flame.png", finer_png(2, checks));
  const Replacements files(f.rom, f.find().mods);
  CHECK(files.used().size() == 3);  // In the game's size, all are used.
  CHECK(any_has(files.problems(), "field.nsbtx/stone.png is shown in the game's size only: in that size it is all of one colour"));
  Game game(f.rom, files.patches());
  const auto stone = texels_of(member(game.file("chr/hero.narc"), 3), "stone");
  CHECK(any_has(files.problems(), "flame.png is shown in the game's size only: in that size it is the same as another finer picture") ||
        any_has(files.problems(), "stone.png is shown in the game's size only: in that size it is the same as another finer picture"));
  CHECK(files.fine_textures()->find(8, 8, stone) == nullptr);
  // The same twice is no problem.
  bd::nds::FineTextures set;
  const std::vector<std::uint32_t> texels = {1, 2, 0xFF000003, 0xFF000004};
  const auto fine = [](std::uint32_t colour) {
    auto made = std::make_shared<bd::nds::FineTextures::Fine>();
    made->factor = 2;
    made->pixels = std::make_shared<const std::vector<std::uint32_t>>(16, colour);
    return made;
  };
  using Added = bd::nds::FineTextures::Added;
  CHECK(set.add(2, 2, texels, fine(5)) == Added::Yes && set.add(2, 2, texels, fine(5)) == Added::Yes);
  CHECK(set.find(2, 2, {7, 0, 0xFF000003, 0xFF000004}) != nullptr);  // Clear is clear.
  CHECK(set.add(2, 2, texels, fine(6)) == Added::Ambiguous && set.find(2, 2, texels) == nullptr);
  CHECK(set.add(2, 2, texels, fine(5)) == Added::Ambiguous && set.find(2, 2, texels) == nullptr);
}

// A character is known in the palette the game draws it with: the shared
// one, or its own if it got one.
TEST(mods_finer_pictures_of_characters) {
  const std::string path = "flmodel/hero.narc";
  std::vector<std::uint16_t> shared_colours(256);
  for (std::size_t i = 0; i < 256; ++i) shared_colours[i] = static_cast<std::uint16_t>(i * 3);
  shared_colours[0] = 0x1234;
  const Bytes shared = bd_test::nitro_file("BTX0", {bd_test::tex0_block({}, {{"many_pl", shared_colours}})});
  Fixture f(image_with({{"flmodel/pltttest1.nsbtx", shared}, {"flmodel/pltttest2.nsbtx", shared},
                        {"flmodel/pltttest3.nsbtx", shared}, {path, character(1)}}));
  const auto own = texels_of(member(f.original(path), 1), "hero");
  std::vector<std::uint32_t> pixels(16 * 16);
  for (std::size_t i = 0; i < pixels.size(); ++i) pixels[i] = own[i / 32 * 8 + i % 16 / 2];
  f.put("m/files/flmodel/hero.narc/0001/hero.png", bd::gfx::png_bytes(16, 16, pixels.data()));
  {
    const Replacements files(f.rom, f.find().mods);
    REQUIRE(files.fine_textures() != nullptr);
    const Bytes made = Game(f.rom, files.patches()).file(path);
    CHECK(files.fine_textures()->find(8, 8, texels_of(member(made, 1), "hero", {0x1234})) != nullptr);
    CHECK(files.fine_textures()->find(8, 8, texels_of(member(made, 1), "hero")) == nullptr);  // Its copy is not used.
  }
  f.put("m/files/flmodel/hero.narc/0001/hero.png", finer_png(2, checks));
  {
    const Replacements files(f.rom, f.find().mods);
    REQUIRE(files.fine_textures() != nullptr);
    const Bytes made = Game(f.rom, files.patches()).file(path);
    CHECK(!bd::assets::shared_palette(unpacked(member(made, 0))));
    CHECK(files.fine_textures()->find(8, 8, texels_of(member(made, 1), "hero")) != nullptr);
  }
}

TEST(mods_finer_pictures_have_whole_sizes) {
  using bd::assets::Picture;
  const auto size = [](int width, int height) { return Picture{width, height, {}}; };
  CHECK(bd::assets::times_finer(size(16, 8), size(16, 8)) == 1);
  CHECK(bd::assets::times_finer(size(48, 24), size(16, 8)) == 3);
  CHECK(bd::assets::times_finer(size(128, 64), size(16, 8)) == 8);
  for (const Picture& p : {size(144, 72), size(32, 8), size(32, 24), size(8, 4), size(24, 12), size(33, 16), size(0, 0)})
    CHECK(bd::assets::times_finer(p, size(16, 8)) == 0);
  CHECK(bd::assets::times_finer(size(2048, 2048), size(1024, 1024)) == 2);
  CHECK(bd::assets::times_finer(size(3072, 3072), size(1024, 1024)) == 0);
  // By how much of each pixel is there: a clear one's colour does not count.
  const Picture red_and_clear{2, 2, {200, 0, 0, 255, 9, 99, 199, 0, 100, 0, 0, 255, 9, 99, 199, 0}};
  CHECK(bd::assets::averaged(red_and_clear, 2, {1, 1, {0, 0, 0, 0}}).rgba == Bytes({150, 0, 0, 128}));
}

TEST(mods_textures_with_any_damage) {
  // The game's file and the picture, damaged.
  Fixture f(image_with(bd_test::export_files_of_a_rom()));
  const Bytes good = png_of(8, 8, kBlue);
  bd_test::for_damaged_copies(good, 60, 5, [&](const Bytes& png) {
    f.put("m/files/map/field/field.nsbtx/stone.png", png);
    const Replacements files(f.rom, f.find().mods);
    CHECK(files.used().size() + files.problems().size() == 1);
  });
  f.put("m/files/flmodel/hero.narc/0001/hero.png", good);
  bd_test::for_damaged_copies(unpacked(character(1)), 300, 6, [&](const Bytes& archive) {
    const Rom rom = Rom::from_bytes(image_with({{"flmodel/hero.narc", archive}})).value();
    const Replacements files(rom, f.find().mods);
    CHECK(files.used().size() <= 1);
  });
  f.put("m/files/flmodel/hero.narc/0001/hero.png", finer_png(2, checks));
  bd_test::for_damaged_copies(unpacked(character(1)), 300, 7, [&](const Bytes& archive) {
    const Rom rom = Rom::from_bytes(image_with({{"flmodel/hero.narc", archive}})).value();
    const Replacements files(rom, f.find().mods);
    CHECK(files.used().size() <= 1);
  });
}
