// The export of the game's files (assets/export.h), from a ROM made up here.
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "assets/export.h"
#include "damage.h"
#include "export_rom.h"
#include "json.h"
#include "rom_builder.h"
#include "temp_dir.h"
#include "test.h"

namespace {

namespace fs = std::filesystem;
using bd::assets::ExportCounts;
using bd::assets::export_files;
using bd_test::Bytes;
using bd_test::Json;

bd::rom::Rom rom_of(std::vector<std::pair<std::string, Bytes>> files) {
  bd_test::RomSpec spec;
  spec.files = std::move(files);
  auto rom = bd::rom::Rom::from_bytes(bd_test::build_rom(spec).image);
  REQUIRE(rom.ok());
  return std::move(rom.value());
}

std::vector<std::string> files_in(const fs::path& folder) {
  std::vector<std::string> out;
  for (const auto& entry : fs::recursive_directory_iterator(folder))
    if (entry.is_regular_file()) out.push_back(entry.path().lexically_relative(folder).generic_string());
  std::sort(out.begin(), out.end());
  return out;
}

std::string text_of(const fs::path& file) {
  std::ifstream in(file, std::ios::binary);
  return {std::istreambuf_iterator<char>(in), {}};
}
Json model_in(const fs::path& file) {
  const std::string glb = text_of(file);
  REQUIRE(glb.size() > 20 && glb.starts_with("glTF"));
  return Json::parse(glb.substr(20, bd::le32({reinterpret_cast<const std::uint8_t*>(glb.data()), glb.size()}, 12)));
}

}  // namespace

TEST(export_writes_the_whole_rom) {
  const bd::rom::Rom rom = rom_of(bd_test::export_files_of_a_rom());
  bd_test::TempDir dir;
  auto result = export_files(rom, "/", dir.path());
  REQUIRE(result.ok());
  const ExportCounts& c = result.value();
  CHECK(c.textures == 6 && c.models == 6 && c.animations == 4 && c.waves == 2 && c.streams == 1);
  CHECK(c.lone_animations == 1 && c.untextured == 1 && c.other == 1 && c.failed == 0 && c.problems.empty());
  CHECK(files_in(dir.path()) == (std::vector<std::string>{
                                    "READ ME.txt",
                                    "chr/fire.cbmdl/fire.glb",
                                    "chr/fire.cbmdl/flame.png",
                                    "chr/hero.narc/0000/hero.glb",
                                    "chr/hero.narc/0003/stone.png",
                                    "map/field/field.nsbmd/Door.glb",
                                    "map/field/field.nsbmd/door (2).glb",
                                    "map/field/field.nsbmd/field.glb",
                                    "map/field/field.nsbtx/stone.moss_pl.png",
                                    "map/field/field.nsbtx/stone.png",
                                    "map/world.narc/0000/0000/part.glb",
                                    "map/world.narc/0001/0000/land.png",
                                    "map/world.narc/0001/0001/sea.png",
                                    "sound.sdat/streams/WIND.wav",
                                    "sound.sdat/waves/BELLS/0000.wav",
                                    "sound.sdat/waves/BELLS/0001.wav",
                                }));
  CHECK(text_of(dir.path() / "map/field/field.nsbtx/stone.png").starts_with("\x89PNG"));
  CHECK(text_of(dir.path() / "sound.sdat/streams/WIND.wav").starts_with("RIFF"));

  const Json hero = model_in(dir.path() / "chr/hero.narc/0000/hero.glb");
  REQUIRE(hero["animations"].size() == 2 && hero["images"].size() == 1);
  CHECK(hero["animations"][0]["name"].string == "END" && hero["animations"][1]["name"].string == "END (2)");
  CHECK(model_in(dir.path() / "map/field/field.nsbmd/Door.glb")["animations"][0]["name"].string == "Door");
  CHECK(model_in(dir.path() / "map/world.narc/0000/0000/part.glb")["images"].size() == 1);
  // The note says whose data it is, and what is missing.
  const std::string note = text_of(dir.path() / "READ ME.txt");
  CHECK(note.find("for your own use only") != std::string::npos);
  CHECK(note.find("Texture nothing was not found") != std::string::npos && note.find("animation wind") != std::string::npos);
}

TEST(export_of_a_file_or_a_folder) {
  const bd::rom::Rom rom = rom_of(bd_test::export_files_of_a_rom());
  const auto exported = [&](const std::string& path) {
    bd_test::TempDir dir;
    auto result = export_files(rom, path, dir.path());
    REQUIRE(result.ok());
    return files_in(dir.path());
  };
  CHECK(exported("chr").size() == 5);
  CHECK(exported("/chr/").size() == 5 && exported("chr\\hero.narc").size() == 3);
  // The textures beside a model are used, and not written.
  bd_test::TempDir dir;
  REQUIRE(export_files(rom, "map/field/field.nsbmd", dir.path()).ok());
  CHECK(files_in(dir.path()).size() == 4);
  CHECK(model_in(dir.path() / "map/field/field.nsbmd/field.glb")["images"].size() == 1);
  // An animation is written with its model.
  CHECK(exported("map/field/field.nsbca") ==
        (std::vector<std::string>{"READ ME.txt", "map/field/field.nsbmd/Door.glb", "map/field/field.nsbmd/field.glb"}));
  CHECK(!export_files(rom, "ch", dir.path()).ok() && !export_files(rom, "../map", dir.path()).ok());
}

TEST(export_goes_on_after_what_it_cannot_read) {
  auto files = bd_test::export_files_of_a_rom();
  files.push_back({"chr/bad.nsbmd", bd_test::nitro_file("BMD0", {bd_test::mdl0_block({[] {
                     auto spec = bd_test::one_model("bad", "", "");
                     spec.drawing = {0x05, 9};
                     return spec;
                   }()})})});
  // Names that would leave the folder, or that Windows keeps for itself.
  files.push_back({"chr/names.nsbtx", bd_test::nitro_file("BTX0", {bd_test::one_texture("../../nul", {{"pl", {0}}}), bd_test::one_texture("CON.a", {{"pl", {0}}})})});
  // An archive in itself, as deep as one likes.
  Bytes deep = bd_test::build_narc({{"", {1}}});
  for (int i = 0; i < 40; ++i) deep = bd_test::build_narc({{"", deep}});
  files.push_back({"chr/deep.narc", deep});
  const bd::rom::Rom rom = rom_of(files);
  bd_test::TempDir dir;
  auto result = export_files(rom, "chr", dir.path() / "out");
  REQUIRE(result.ok());
  CHECK(result.value().failed == 2 && result.value().problems.size() == 2);
  CHECK(result.value().models == 2);
  CHECK(files_in(dir.path()).size() == 7 && fs::exists(dir.path() / "out/chr/names.nsbtx/_CON.a.png"));
  // A place that cannot be written to.
  std::ofstream(dir.path() / "file") << "x";
  CHECK(!export_files(rom, "chr", dir.path() / "file").ok());
}

TEST(export_survives_random_damage) {
  // Files as they are after their compression, damaged one at a time.
  const auto files = bd_test::export_files_of_a_rom();
  bd_test::TempDir dir;
  for (const char* name : {"chr/hero.narc", "map/world.narc", "chr/fire.cbmdl", "sound.sdat"}) {
    const auto file = std::find_if(files.begin(), files.end(), [&](const auto& f) { return f.first == name; });
    bd_test::for_damaged_copies(file->second, 60, 9, [&](const Bytes& damaged) {
      CHECK(export_files(rom_of({{name, damaged}}), "", dir.path()).ok());
    });
  }
}
