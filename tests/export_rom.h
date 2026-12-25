// The files of a made-up ROM for the tests of the export (assets/export.h):
// models beside their textures and animations, in the ways the game has them.
#pragma once

#include <string>
#include <utility>
#include <vector>

#include "codecs.h"
#include "nitro_writer.h"

namespace bd_test {

inline Bytes one_texture(const std::string& name, const std::vector<PaletteSpec>& palettes) {
  // 8 by 8 texels, all colour 1 of 4.
  return tex0_block({{.name = name, .format = 2, .width_code = 0, .height_code = 0, .texels = Bytes(16, 0x55), .table = {}}}, palettes);
}

inline ModelSpec one_model(const std::string& name, const std::string& texture, const std::string& palette, std::size_t nodes = 1) {
  ModelSpec spec;
  spec.name = name;
  for (std::size_t i = 0; i < nodes; ++i) {
    const auto n = static_cast<std::uint8_t>(i);
    spec.nodes.push_back({.name = "node" + std::to_string(i)});
    for (const std::uint8_t b : {std::uint8_t{0x26}, n, std::uint8_t{0}, std::uint8_t{0}, n}) spec.drawing.push_back(b);
  }
  spec.materials = {{.name = "skin", .texture = texture, .palette = palette}};
  spec.meshes = {{"mesh", MeshCommands().begin(0).corner(0, 0, 0).corner(1, 0, 0).corner(0, 1, 0).end().bytes()}};
  for (const std::uint8_t b : {0x04, 0, 0x05, 0}) spec.drawing.push_back(b);
  return spec;
}

inline AnimationSpec one_animation(const std::string& name, std::size_t nodes = 1) {
  AnimationSpec spec{.name = name, .frames = 2};
  const CurveSpec still{.samples = {0}, .constant = true};
  for (std::size_t i = 0; i < nodes; ++i) spec.tracks.push_back({{{.samples = {0, 1}}, still, still}, {}, {}});
  return spec;
}

inline std::vector<std::pair<std::string, Bytes>> export_files_of_a_rom() {
  const PaletteSpec red{"stone_pl", {0, 31, 0, 0}}, green{"moss_pl", {0, 31 << 5, 0, 0}};
  std::vector<std::pair<std::string, Bytes>> files;
  // A field: models, their textures and their animations in a file each. The
  // texture is used with two palettes.
  files.push_back({"map/field/field.nsbmd",
                   lz40_compress(nitro_file("BMD0", {mdl0_block({one_model("field", "stone", "stone_pl"), one_model("Door", "stone", "moss_pl", 2),
                                                                 one_model("door", "nothing", "")})}))});
  files.push_back({"map/field/field.nsbtx", lz40_compress(lz40_compress(nitro_file("BTX0", {one_texture("stone", {red, green})})))});
  files.push_back({"map/field/field.nsbca", nitro_file("BCA0", {jnt0_block({one_animation("Door", 2), one_animation("field"), one_animation("wind", 9)})})});
  files.push_back({"map/field/field.txt", {'h', 'i'}});
  // A character, in an archive: its animations have other names, twice the
  // same.
  const Bytes walk = nitro_file("BCA0", {jnt0_block({one_animation("END", 3)})});
  files.push_back({"chr/hero.narc", lz40_compress(build_narc({{"", nitro_file("BMD0", {mdl0_block({one_model("hero", "stone", "stone_pl", 3)})})},
                                                              {"", walk},
                                                              {"", walk},
                                                              {"", nitro_file("BTX0", {one_texture("stone", {red})})}}))});
  // A model with its own textures, behind a small table.
  Bytes container = {8, 0, 0, 0, 1, 0, 0, 0};
  const Bytes own = nitro_file("BMD0", {mdl0_block({one_model("fire", "flame", "stone_pl")}), one_texture("flame", {red})});
  container.insert(container.end(), own.begin(), own.end());
  files.push_back({"chr/fire.cbmdl", container});
  // The world: parts in archives of an archive, their textures in another.
  const Bytes part = build_narc({{"", nitro_file("BMD0", {mdl0_block({one_model("part", "sea", "stone_pl")})})}});
  const Bytes textures = build_narc({{"", nitro_file("BTX0", {one_texture("land", {red})})}, {"", nitro_file("BTX0", {one_texture("sea", {red})})}});
  files.push_back({"map/world.narc", build_narc({{"", part}, {"", textures}})});
  const WaveSpec wave{.format = 0, .data = Bytes(16, 1)};
  const StreamSpec stream{.frames = 16, .block_bytes = 16, .block_frames = 16, .last_bytes = 16, .last_frames = 16, .data = Bytes(16, 2)};
  files.push_back({"sound.sdat", sdat_file({{"BELLS", swar_file({wave, wave})}}, {{"WIND", strm_file(stream)}})});
  return files;
}

}  // namespace bd_test
