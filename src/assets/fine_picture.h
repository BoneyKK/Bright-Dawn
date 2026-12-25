// Pictures of mods that are finer than the game's textures: a whole number
// of times their size. The game gets one of its own size, made from it.
#pragma once

#include "assets/screen_picture.h"

namespace bd::assets {

// The finest a picture can be, and the longest side it can have.
inline constexpr int kMostTimesFiner = 8;
inline constexpr int kMostFineSide = 2048;

// How many times as large `picture` is as `original`, the same both ways: 1
// for its size; 0 if it is no such number of times, or too many.
int times_finer(const Picture& picture, const Picture& original);

// `fine` in the size of `original`, `times` smaller: each pixel the average
// of those in its place, by how much of each is there. One hardly different
// from the original's is the original's: a picture enlarged by a program
// that smooths would else bring new colours, for which there is little room.
Picture averaged(const Picture& fine, int times, const Picture& original);

}  // namespace bd::assets
