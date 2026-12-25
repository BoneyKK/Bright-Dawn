// Mods: folders of files that take the place of the game's own.
//
// Each folder in the "mods" folder of the user data folder is a mod:
//
//   mods/
//     better-signs/
//       mod.ini                   ; may be left out
//       files/data/sign.bin       ; in place of the game's data/sign.bin
//
// The files lie under "files" as `bdtool extract` writes the game's own:
// their paths in the ROM's file system. A folder in the place of an archive
// holds files for some of its members. mod.ini says what the mod is:
//
//   name = Better signs
//   author = Someone
//   version = 1.0
//   description = Signs that can be read from afar.
//
// A mod holds data only; nothing of it is ever run. It is not trusted: links
// in it are not followed, nothing outside its folder is read, and what is
// not right with it is reported and left out. This part only looks at the
// folders; mods/replacements.h puts the files in the game's place.
#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace bd::mods {

struct ModFile {
  std::string path;  // Below "files", '/'-separated.
  std::filesystem::path file;
  std::uint64_t size = 0;
};

struct Mod {
  std::string folder;  // The folder's name: what the mod is known by, and its place in the order.
  std::filesystem::path path;
  std::string name;  // As mod.ini has it, else the folder's name.
  std::string author, version, description;
  std::vector<ModFile> files;         // By path.
  std::vector<std::string> problems;  // What of it is left out, and why; a line each.

  // For the log: "Better signs 1.0 by Someone (better-signs)".
  std::string title() const;
};

// Adds a line to a list of problems, up to a number of them that a log can
// hold; the last then says that there are more.
void add_problem(std::vector<std::string>& problems, std::string line);

// Reads one mod's folder.
Mod read_mod(const std::filesystem::path& folder);

struct ModList {
  // In their order: by folder name, capitals counted as small letters. When
  // two mods have the same file, the later one's is used.
  std::vector<Mod> mods;
  std::vector<std::string> problems;  // With what else is in the folder.
};
// The mods in a folder. Its not being there is no problem: no mods.
ModList find_mods(const std::filesystem::path& folder);

// The mods switched off, as a setting keeps them: folder names, each between
// slashes ("/a/b/"), which no folder's name can hold. A mod not in it is on.
bool is_on(std::string_view switched_off, std::string_view folder);
std::string with_switch(std::string_view switched_off, std::string_view folder, bool on);

}  // namespace bd::mods
