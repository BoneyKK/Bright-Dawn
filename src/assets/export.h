// Writes the game's textures, models, animations and sampled sounds as files
// other programs open (bdtool export): PNG pictures, glTF 2.0 models with
// their textures and animations in them, and WAV sounds.
//
// The results are the game's data in another form. They are for the player's
// own use, and never belong in this repository, an issue or anywhere they
// would be shared; every export says so in a file of its own.
//
// Which texture set and which animations belong to a model no file says. In
// the game they lie together, in one archive or one folder of the ROM: a
// model's textures are its own or in the set beside it (or beside the archive
// it is in, or in another archive there) that has them; an animation is for the model beside it with its
// name and as many nodes, or for the only model there with as many nodes.
#pragma once

#include <cstddef>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

#include "core/result.h"
#include "rom/rom.h"

namespace bd::assets {

// Written into every export, with what could not be carried over.
inline constexpr const char* kExportNoteFile = "READ ME.txt";

struct ExportCounts {
  std::size_t textures = 0, models = 0, animations = 0, waves = 0, streams = 0;
  // Animations read for which no model was found; they are not written.
  std::size_t lone_animations = 0;
  // Models with a texture that was not found.
  std::size_t untextured = 0;
  // Files of kinds that are not exported, and what could not be read, with
  // the first of the reasons.
  std::size_t other = 0, failed = 0;
  std::vector<std::string> problems;
};

// Exports the file `path` of the ROM or everything in the folder `path`
// ("/" for the whole ROM) into the folder `out`: for each file of the ROM a
// folder with its path, for each file in an archive one more with its number.
// Files that cannot be read are counted and left out. Fails when nothing has
// that path, a file cannot be written, or the ROM holds more than any real
// one.
Result<ExportCounts> export_files(const rom::Rom& rom, std::string_view path, const std::filesystem::path& out);

}  // namespace bd::assets
