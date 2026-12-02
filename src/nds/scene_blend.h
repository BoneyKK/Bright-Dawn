// Blending the bottom screen's 3D between two of the game's scenes, so that
// it can be shown at a higher frame rate than the game makes it (Settings,
// Graphics, Frame rate; docs/DEVELOPMENT.md, "Frame rate").
//
// The game builds a scene every second DS frame. Each group of vertices
// sent under one matrix (a model, a bone, a piece of the map) is matched to
// the same group in the scene before (match()), and drawn in between with
// its matrices blended by time: the position matrix taken apart into a
// scale, a rotation and a place (decompose()), the place and the scale
// blended in a straight line, the rotation along the shortest arc (slerp);
// the projection, which a game changes only to zoom, part by part. Where a
// matrix cannot be taken apart cleanly (shear, perspective in a position
// matrix), or changes more than the limits below between two scenes (a
// cut of the camera, a model that jumps), the newer is drawn as it is.
//
// The same idea as the PC ports of console games that run faster than
// their game (the N64 recompilations): the game's matrices, not its
// pictures, are blended, so that each picture is drawn whole and sharp.
#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <vector>

#include "nds/geometry_engine.h"

namespace bd::nds::scene_blend {

using Matrix = GeometryEngine::Matrix;

// A position matrix as a scale, then a rotation, then a place: a point p
// goes to ((p * scale) turned by rotation) + translation. Rotation is a
// quaternion, x, y, z, w. In the matrix's own units (1.0 is 4096).
struct Parts {
  std::array<double, 3> scale{1, 1, 1};
  std::array<double, 4> rotation{0, 0, 0, 1};
  std::array<double, 3> translation{};
};

// How far the matrix may be from one that takes apart cleanly: rows 0 to 2
// (the axes) at right angles within kShearSlack (the cosine of the angle
// between them), no perspective (column 3 is 0, 0, 0, 1) within the same.
// The game makes its matrices in 12-bit fixed point, so a sixty-fourth
// leaves room for their rounding and none for a real shear.
constexpr double kShearSlack = 1.0 / 64;

// The matrix taken apart, or nothing where it does not take apart cleanly.
std::optional<Parts> decompose(const Matrix& m);
// The matrix of `parts`, rounded to the engine's fixed point.
Matrix compose(const Parts& parts);
// The rotation `t` of the way from `a` to `b` (0 to 1), along the shorter
// arc, at an even speed.
std::array<double, 4> slerp(const std::array<double, 4>& a, const std::array<double, 4>& b, double t);
// The angle between two rotations, in radians (0 to pi).
double angle_between(const std::array<double, 4>& a, const std::array<double, 4>& b);

// Limits on what changes between two of the game's scenes and is still
// blended (in one scene's time, a thirtieth of a second); past them it is a
// cut, and the newer scene's matrix is drawn as it is. Chosen from the
// changes measured in battles and on the field of the cave save (docs/
// DEVELOPMENT.md, "Frame rate"): the largest smooth change seen, with room
// to spare, and well under what a cut of the camera does.
//
// A turn of more than a quarter turn: the fastest smooth turn seen was a
// model spinning in an attack, about 0.4 radians a scene; a cut turns by
// anything.
constexpr double kMostTurn = 1.6;
// A scale that grows or shrinks by more than this factor on any axis.
constexpr double kMostScale = 1.5;
// A place that moves by more than this share of its distance from the
// camera (the larger of the two) plus kMoveFloor: the camera's sweep at a
// battle's start moves the scene by about a twentieth of its distance a
// scene; a cut by about all of it.
constexpr double kMostMoveShare = 0.5;
// In the matrix's units (1.0 = 4096): models drawn close to the camera's
// place (near 0) may move this much whatever their distance.
constexpr double kMoveFloor = 1.0;
// A projection whose parts change by more than this share of the largest
// part: a zoom changes them slowly, a new kind of view at once.
constexpr double kMostProjectionChange = 0.25;

// Whether the change from `a` to `b` is within the limits.
bool within_limits(const Parts& a, const Parts& b);

// The position matrix `t` of the way from `a` to `b`; nothing where it is a
// cut or does not take apart (draw `b`). `b` itself where they are equal.
std::optional<Matrix> blend_position(const Matrix& a, const Matrix& b, double t);
// The same for a projection, blended part by part.
std::optional<Matrix> blend_projection(const Matrix& a, const Matrix& b, double t);

// A display capture blended with the last (a trail, a picture that fades):
// `first` of the new picture and `second` of the last, as parts of one,
// each time the game captures. Drawn `pictures` times in the same time
// (pictures >= 1), the weights each time that keep its length and its
// strength: the last fades by the same amount in the same time (second'
// = second^(1/pictures)), and a picture held still is shown as bright in
// the end (first' = first (1 - second') / (1 - second); where second is 1,
// as a picture that whitens, first / pictures). With first + second = 1,
// first' = 1 - (1 - first)^(1/pictures).
struct Weights {
  double first = 1, second = 0;
};
Weights feedback_per_picture(double first, double second, double pictures);

// A group of vertices of a scene (GeometryEngine::GroupKey): its source,
// texture, attributes and number of vertices.
using GroupKey = GeometryEngine::GroupKey;
// For each group of `now`, the index of the same group in `before`, or -1:
// the n-th group with a key is the n-th with that key before.
std::vector<int> match(const std::vector<GroupKey>& before, const std::vector<GroupKey>& now);

}  // namespace bd::nds::scene_blend
