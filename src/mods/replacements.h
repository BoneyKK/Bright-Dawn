// The files of the mods in use, in the places of the game's own.
//
// The game finds a file by its number in the cartridge's file allocation
// table: where it starts and where it ends. It reads the table and the files
// through the cartridge slot, with the processor or by DMA. So the game is
// given another table, whose entries for the replaced files point to a place
// of the cartridge's address space that holds nothing (past the ROM's data),
// and the mods' files are there. A replacement can then be of any size. The
// ROM image and its header are not changed; the console's cartridge looks
// through these patches first (nds/cartridge.h). The names stay as they are:
// mods replace files, they cannot add any.
//
// A file for a member of an archive (NARC) goes into a new archive, made of
// the game's own and what the mods have for it. A file that is not compressed
// where the game's own is, is compressed the same way (rom/pack.h).
//
// A PNG file for a texture goes into the file with that texture, in its format
// (assets/texture_paint.h), where `bdtool export` writes the picture.
//
// Such a picture can be a whole number of times as large as the texture. The
// file then gets one of the texture's size, made from it, and the graphics
// hardware shows the fine one where the game draws the texture
// (nds/fine_textures.h).
//
// The program itself (ARM9, ARM7, overlays) is not replaced: the built game
// is made from the ROM's own code.
//
// All of it is settled, and the files read, once, before the game starts:
// the game may keep the table.
#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "core/bytes.h"
#include "mods/mod.h"
#include "rom/image_patch.h"
#include "rom/rom.h"

namespace bd::nds {
class FineTextures;
}

namespace bd::mods {

// The largest file a mod can have, and the largest cartridge there is: the
// game's data and the mods' files have to fit in it together.
inline constexpr std::uint64_t kLargestFile = 128ull * 1024 * 1024;
inline constexpr std::uint64_t kLargestCartridge = 512ull * 1024 * 1024;
// Archives in archives are looked into this deep.
inline constexpr int kDeepestArchive = 8;
// The most memory the pictures finer than the game's textures take, all
// together; those past it are shown in the game's size.
inline constexpr std::uint64_t kMostFineBytes = 256ull * 1024 * 1024;

// A file of the ROM's file system that is another one now.
struct Replaced {
  std::string path;
  std::uint16_t file_id = 0;
  std::uint32_t address = 0, size = 0, original_size = 0;  // As on the cartridge.
};

// A mod's file that is used: a whole file of the ROM's, a member of an
// archive ("data/people.narc/0003.bin"), or a texture of either
// ("data/signs.nsbtx/stone.png").
struct Used {
  std::string path;
  std::size_t mod = 0;                // The mod, by its place in the list,
  std::vector<std::size_t> not_used;  // and the earlier ones that have it too, or have a part of it.
  std::uint64_t size = 0, original_size = 0;  // The mod's file, and the game's as it is stored.
  std::string compressed;  // How it was compressed for the game ("LZ40"); empty if it was not.
  bool texture = false;    // A picture painted into a texture; `original_size` is then 0.
  std::string note;        // What to know about how it was put in, if anything.
  int times_finer = 1;     // The picture is shown this many times as fine as the texture.

  // All of that as a line for the log; `mod_name` is the mod's.
  std::string text(const std::string& mod_name) const;
};

class Replacements {
 public:
  Replacements() = default;  // None.
  // The files of `mods` for the game in `rom`: of two for the same file or
  // member the later mod's; a whole archive goes in place of what earlier
  // mods have for its members, and later mods' members go into it. As far
  // as a cartridge of `room` bytes holds them, and pictures finer than the
  // game's in `fine_room` bytes of memory.
  Replacements(const rom::Rom& rom, const std::vector<Mod>& mods, std::uint64_t room = kLargestCartridge,
               std::uint64_t fine_room = kMostFineBytes);
  Replacements(Replacements&&) = default;
  Replacements& operator=(Replacements&&) = default;
  Replacements(const Replacements&) = delete;  // The patches point into it.
  Replacements& operator=(const Replacements&) = delete;

  // By file number.
  const std::vector<Replaced>& replaced() const { return replaced_; }
  const std::vector<Used>& used() const { return used_; }
  // What is not used of the mods' files, or may not work, and why; a line each.
  const std::vector<std::string>& problems() const { return problems_; }
  // What the cartridge holds in place of the ROM's bytes: none without
  // replaced files. They point into this object, which must outlive them.
  std::vector<rom::ImagePatch> patches() const;
  // A replaced file's bytes; nothing for the others.
  std::optional<ByteSpan> file(std::uint16_t file_id) const;
  // The pictures finer than the game's textures, for the graphics hardware;
  // null if there are none.
  const std::shared_ptr<const nds::FineTextures>& fine_textures() const { return fine_; }

 private:
  std::vector<Replaced> replaced_;
  std::vector<Used> used_;
  std::vector<std::vector<std::uint8_t>> files_;  // Of each.
  std::uint32_t table_address_ = 0;
  std::vector<std::uint8_t> table_;
  std::vector<std::string> problems_;
  std::shared_ptr<const nds::FineTextures> fine_;
};

}  // namespace bd::mods
