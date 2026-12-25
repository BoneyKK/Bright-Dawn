// The names under which `bdtool export` writes the pictures in the game's
// files, so that a picture painted over finds its way back to its texture
// (mods/replacements.h).
#pragma once

#include <cstddef>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "assets/model.h"
#include "assets/texture_set.h"
#include "core/bytes.h"

namespace bd::assets {

// A name from a file of the game as a file name: without a folder, not one
// Windows keeps for itself, and not one given before (where upper and lower
// case are the same).
class FileNames {
 public:
  std::string next(const std::string& name);

 private:
  std::set<std::string> used_;
};

// The palettes the materials of models use with each texture, by name.
class UsedPalettes {
 public:
  void add(const std::vector<Model>& models);
  const std::vector<std::string>* of(const std::string& texture) const;

 private:
  std::map<std::string, std::vector<std::string>> by_texture_;
};

// A picture of a set: a texture with a palette, by their numbers.
struct NamedPicture {
  std::string name;  // Of its file, without ".png".
  std::size_t texture = 0;
  std::optional<std::size_t> palette;
};
// All of a set, given the models that lie with it: each texture with every
// palette they use it with, or without such a model with its likely one.
std::vector<NamedPicture> named_pictures(const TextureSet& set, const UsedPalettes& used);

// Where in a file's content the 3D file is: at its start, or for the game's
// .cbmdl files, a model after a small table, past that. Nothing for other
// files.
std::optional<std::size_t> find_3d_file(ByteSpan content);

}  // namespace bd::assets
