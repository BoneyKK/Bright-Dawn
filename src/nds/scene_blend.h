// Blending the bottom screen's 3D between two of the game's scenes, so that
// it can be shown at a higher frame rate than the game makes it (Settings,
// Graphics, Frame rate; docs/DEVELOPMENT.md, "Frame rate").
//
// The game builds a scene every second DS frame. Each group of vertices
// sent under one matrix (a model, a bone, a piece of the map) is matched to
// the same group in the scene before (match()), and drawn in between with
// its matrices blended by time: the position matrix taken apart into a
// stretch, a rotation and a place (decompose()), the place and the stretch
// blended in a straight line, the rotation along the shortest arc (slerp);
// the projection, which holds the camera on the field, part by part. Where
// a matrix cannot be taken apart (perspective in a position matrix, two of
// its axes gone), or a group changes more than the limits below between two
// scenes (a model that jumps), the newer is drawn as it is; where most of a
// scene's groups do (a cut of the camera), the whole newer scene is.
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
using Group = GeometryEngine::Group;

// A position matrix as a stretch, then a rotation, then a place: a point p
// (a row) goes to p * stretch * rotation + translation. This is the polar
// decomposition (Shoemake and Duff, 1992): the rotation is the one nearest
// the matrix, the stretch what is left, a symmetric matrix that holds the
// scale and any shear. Models made of bones have shear where a bone's
// parent is scaled unevenly: the game's characters have such vertices, and
// they are blended with the rest. A mirror is a stretch with a negative
// size. Rotation is a quaternion, x, y, z, w. In the matrix's own units
// (1.0 is 4096).
struct Parts {
  std::array<double, 9> stretch{1, 0, 0, 0, 1, 0, 0, 0, 1};  // Row after row.
  std::array<double, 4> rotation{0, 0, 0, 1};
  std::array<double, 3> translation{};
};

// The matrix taken apart, or nothing where it cannot be: perspective in it
// (column 3 is not 0, 0, 0, 1 within kPerspectiveSlack), or more than one
// of its axes gone (a flat picture drawn in 3D has one: its third axis is
// made at right angles to the others, with no size).
std::optional<Parts> decompose(const Matrix& m);
constexpr double kPerspectiveSlack = 1.0 / 64;
// The matrix of `parts`, rounded to the engine's fixed point.
Matrix compose(const Parts& parts);
// The rotation `t` of the way from `a` to `b` (0 to 1), along the shorter
// arc, at an even speed.
std::array<double, 4> slerp(const std::array<double, 4>& a, const std::array<double, 4>& b, double t);
// The angle between two rotations, in radians (0 to pi).
double angle_between(const std::array<double, 4>& a, const std::array<double, 4>& b);

// Limits on what changes between two of the game's scenes (a thirtieth of
// a second apart) and is still blended; past them it is a cut, and the
// newer scene's matrix is drawn as it is. Chosen from the changes of every
// group that changed in the field (61,000), at the start of a battle
// (49,000) and in a battle with attacks (447,000) of the cave save
// (docs/DEVELOPMENT.md, "Frame rate"): above what 999 in 1,000 of them do,
// and well under what a cut does.
//
// A turn of more than this, in radians. The largest on the field was 0.90,
// at the start of a battle 0.43; in a battle 999 in 1,000 turn less than
// 1.62 (a model spun in an attack). Past about a half turn the shorter way
// may not be the way the game turned.
constexpr double kMostTurn = 1.6;
// An axis that grows or shrinks by more than this factor: 999 in 1,000
// change by less than 1.35 on the field and 1.70 in a battle; the rest are
// things that grow from nothing.
constexpr double kMostScale = 2.0;
// A point of the group (its first vertex) moving by more than this share
// of the screen's width or height: at most 0.18 at the start of a battle
// (the camera's sweep), 999 in 1,000 less than 0.38 in a battle; on the
// field, more only for five pieces of one effect placed anew each scene.
constexpr double kMostScreenJump = 0.5;
// A scene where more than this share of the groups that changed are cuts:
// a cut of the camera, and no group is blended. On the title screen, whose
// 3D goes to each screen in turn, 80% of the groups jump each scene; the
// battle had three such scenes.
constexpr double kMostCutShare = 0.5;

// Whether the change from `a` to `b` is within kMostTurn and kMostScale.
bool within_limits(const Parts& a, const Parts& b);
// How far a point of a group (`point`, as the game sends its vertices, in
// the matrices' units: its first vertex) moves on the screen from the
// matrices `a` to `b` (position, then projection): the larger of the moves
// across and down, as a share of the screen. Nothing where it is behind
// the camera in either.
std::optional<double> screen_jump(const Matrix& position_a, const Matrix& projection_a, const Matrix& position_b,
                                  const Matrix& projection_b, const std::array<double, 3>& point = {});

// The position matrix `t` of the way from `a` to `b`; nothing where it is a
// cut or does not take apart (draw `b`). `b` itself where they are equal.
std::optional<Matrix> blend_position(const Matrix& a, const Matrix& b, double t);
// The same for a projection, blended part by part (the camera's place and
// turn on the field; a zoom); nothing where one has perspective and the
// other not.
std::optional<Matrix> blend_projection(const Matrix& a, const Matrix& b, double t);

// A scene's groups, `t` of the way (0 to 1) from the scene `before` to
// `now`: for each group of `now`, the clip matrix to draw it with, or
// nothing to draw it as the game made it (it is the same, new, or a cut).
struct Blended {
  std::vector<std::optional<Matrix>> clips;
  std::size_t matched = 0;   // Groups found in `before`.
  std::size_t changed = 0;   // Of those, the ones whose matrices changed.
  std::size_t cuts = 0;      // Of those, the ones past the limits.
  bool camera_cut = false;   // More than kMostCutShare of them: none blended.
};
Blended blend_scene(const std::vector<Group>& before, const std::vector<Group>& now, double t);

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
// The same, for the groups of two scenes, so that copies of one model (the
// same key: stalagmites of a cave) are matched to themselves when the game
// draws one more or one fewer (one left out at the view's edge): where
// there is more than one group with a key, the n-th is matched to the n-th
// only if each is the nearest on the screen to the other (within
// kSameJump); else each group to the one nearest to it on the screen,
// where it is the nearest to that one too, and the others are new (drawn
// as the newer scene has them, not blended). Matched by order, a copy
// after the one left out was blended with its neighbour, drawn for a
// picture halfway between two stalagmites.
std::vector<int> match_groups(const std::vector<Group>& before, const std::vector<Group>& now);
// Two moves on the screen this near (a share of it) are as near.
constexpr double kSameJump = 1.0 / 1024;

}  // namespace bd::nds::scene_blend
