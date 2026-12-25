// The palettes many of the game's characters share.
//
// A character is an archive with its model ("mdl.nsbmdbin"), its textures
// ("mdl.nsbtxbin") and a description ("mdl.mdlr"). The game has room for few
// palettes, so for most characters it does not load the one in their texture
// file: it draws them with one of three that it loads once, at the start,
// from flmodel/pltttest1.nsbtx to pltttest3.nsbtx. The palette in the
// character's own file is a copy that nothing reads. Which one it is stands
// in the description, in a part tagged "PLTT": 0 or 1 for the first two, 3
// for the third, and 2 for the character's own palette, which is then loaded
// with it. Without that part it is the second.
//
// For all such palettes on the screen the game has 3 KiB of video memory,
// less than six of 256 colours; a character for which there is no room is not
// drawn as it should be. So one that gets its own here gets a small one.
//
// Found by reading the game's code, and seen in the running game: with a 2
// there, a character has the colours of its own file.
#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>
#include <vector>

#include "core/bytes.h"

namespace bd::assets {

// The description's name in the archive.
inline constexpr std::string_view kDescriptionName = "mdl.mdlr";

// Which of the three (1 to 3) a character with this description is drawn
// with; nothing when it has a palette of its own.
std::optional<unsigned> shared_palette(ByteSpan description);

// The description changed to say that it has its own. Nothing when it has no place for it: a
// few of the game's are of an older kind.
std::optional<std::vector<std::uint8_t>> with_own_palette(ByteSpan description);

// Whether the palettes of two texture files differ, but for the first colour
// of each: in many characters' files that is another than in the shared
// palette, which shows that the copy is not what the game uses.
bool palettes_differ(ByteSpan before, ByteSpan after);

// The most colours a character gets for itself: 256 bytes of the 3 KiB.
inline constexpr std::size_t kMostOwnColours = 128;

// A character's texture file with only the colours its texels have, reduced
// to `most`, and `first` as the first, which is what the shared palette has
// there. Nothing for a file that is not made as the game's characters are:
// 256-colour textures that all have the one palette, at the end of the file.
std::optional<std::vector<std::uint8_t>> with_small_palette(ByteSpan textures, std::uint16_t first, std::size_t most);

}  // namespace bd::assets
