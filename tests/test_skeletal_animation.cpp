// The reader of the game's skeletal animations (assets/skeletal_animation.h),
// on animations made up here (nitro_writer.h).
#include <array>
#include <cmath>
#include <cstdio>
#include <numbers>
#include <string>
#include <vector>

#include "assets/skeletal_animation.h"
#include "damage.h"
#include "nitro_writer.h"
#include "test.h"

namespace {

using bd::assets::Rotation;
using bd::assets::SkeletalAnimation;
using bd::assets::Vector3;
using bd_test::AnimationSpec;
using bd_test::ByteWriter;
using bd_test::Bytes;
using bd_test::CurveSpec;

Bytes file_of(const std::vector<AnimationSpec>& specs) {
  return bd_test::nitro_file("BCA0", {bd_test::jnt0_block(specs)});
}

SkeletalAnimation read_one(const AnimationSpec& spec) {
  auto animations = bd::assets::read_skeletal_animations(file_of({spec}));
  if (!animations.ok()) std::printf("    %s\n", animations.error().message.c_str());
  REQUIRE(animations.ok() && animations.value().size() == 1);
  return animations.value()[0];
}

bool near(double a, double b) { return std::abs(a - b) < 0.002; }
bool near(const Rotation& a, const Rotation& b) {
  for (std::size_t i = 0; i < 9; ++i)
    if (!near(a[i], b[i])) return false;
  return true;
}

CurveSpec still(double v) { return {.samples = {v}, .constant = true}; }

Rotation times(const Rotation& a, const Rotation& b) {
  Rotation out{};
  for (std::size_t i = 0; i < 9; ++i)
    for (std::size_t k = 0; k < 3; ++k) out[i] += a[i / 3 * 3 + k] * b[k * 3 + i % 3];
  return out;
}
// A turn about x (0), y or z: from the next axis to the one after it.
Rotation about(std::size_t axis, double turns) {
  const double c = std::cos(turns * 2 * std::numbers::pi), s = std::sin(turns * 2 * std::numbers::pi);
  const std::size_t from = (axis + 1) % 3, to = (axis + 2) % 3;
  Rotation out{};
  out[axis * 4] = 1;
  out[from * 4] = out[to * 4] = c;
  out[to * 3 + from] = s;
  out[from * 3 + to] = -s;
  return out;
}

// Of both kinds of animation: every kind of curve and rotation.
AnimationSpec sdk_animation() {
  AnimationSpec spec{.name = "wave", .frames = 4};
  spec.tracks = {
      {{still(1), {.samples = {0, 1, 2, 3}}, {.samples = {0.5, 0.25, 0, -0.5}, .narrow = true}},
       {{.samples = {0x8000, 0x8001, 0, 1}}},
       {still(2), still(4), {.samples = {1, 2, 4, 8}}}},
      {{}, {still(1)}, {still(1), {.samples = {1, 2, 1, 0.5}, .narrow = true}, still(1)}},
  };
  ByteWriter pivots, rotations;
  // A quarter and three fifths of a turn's worth about z and y.
  pivots.u16(8 | 1u << 5).fixed16(0).fixed16(1).u16(4 | 1u << 5).fixed16(0.8).fixed16(0.6);
  // The first two columns: (0, 0, 1) and (1, 0, 0), then (0.6, 0, 0.8) and
  // (0.8, 0, -0.6). Five words, each a number of thirteen bits and three bits
  // of the sixth, whose highest are in the last word.
  constexpr double kAlmostOne = 4095 / 4096.0;  // The most thirteen bits hold.
  const auto five = [&rotations](const std::array<double, 5>& v, double sixth) {
    const auto last = static_cast<unsigned>(std::lround(sixth * 4096)) & 0x1FFF;
    for (std::size_t i = 0; i < 5; ++i)
      rotations.u16((static_cast<unsigned>(std::lround(v[i] * 4096)) & 0x1FFF) << 3 | (last >> (i == 4 ? 12 : (3 - i) * 3) & 7));
  };
  five({0, 0, kAlmostOne, kAlmostOne, 0}, 0);
  five({0.6, 0, 0.8, 0.8, 0}, -0.6);
  spec.pivots = pivots.bytes;
  spec.rotations = rotations.bytes;
  return spec;
}
AnimationSpec game_animation() {
  AnimationSpec spec{.name = "strike", .frames = 6, .variant = true};
  spec.tracks = {
      {{{.samples = {0, 1, 5, 3}, .keys = {{0, 0}, {2, 0x8001}, {4, 3}}},
        {.samples = {1, 2, 3}, .narrow = true, .keys = {{0, 0x8000}, {2, 2}}},
        {.samples = {7}, .keys = {{0, 0}}}},
       {{.samples = {0xF000, 0xF200, 0, 1}, .keys = {{0, 0}, {2, 0x8001}, {4, 3}}}},
       {{.samples = {1, 3}, .narrow = true, .keys = {{0, 0}, {4, 1}}}, still(2), {.samples = {1, 1, 1, 1, 1, 2}}}},
      {{}, {still(0xB200)}, {}},
  };
  ByteWriter rotations;
  for (const unsigned angle : {0x1000u, 0u, 0u, 0x800u, 0x1000u, 0x3000u}) rotations.u16(angle);
  spec.rotations = rotations.bytes;
  return spec;
}

}  // namespace

TEST(animation_of_the_sdk_s_kind) {
  const SkeletalAnimation a = read_one(sdk_animation());
  CHECK(a.name == "wave" && a.frames == 4);
  REQUIRE(a.nodes.size() == 2 && a.nodes[1].node == 1);
  const auto& arm = a.nodes[0];
  CHECK(arm.translation == (std::vector<Vector3>{{1, 0, 0.5}, {1, 1, 0.25}, {1, 2, 0}, {1, 3, -0.5}}));
  CHECK(arm.scale == (std::vector<Vector3>{{2, 4, 1}, {2, 4, 2}, {2, 4, 4}, {2, 4, 8}}));
  REQUIRE(arm.rotation.size() == 4);
  CHECK(near(arm.rotation[0], {0, -1, 0, 1, 0, 0, 0, 0, 1}));
  CHECK(near(arm.rotation[1], {0.8, 0, -0.6, 0, 1, 0, 0.6, 0, 0.8}));
  CHECK(near(arm.rotation[2], {0, 1, 0, 0, 0, 1, 1, 0, 0}));
  CHECK(near(arm.rotation[3], {0.6, 0.8, 0, 0, 0, 1, 0.8, -0.6, 0}));
  // Left out, one for every frame, and a curve of narrow numbers.
  CHECK(a.nodes[1].translation == (std::vector<Vector3>{{0, 0, 0}}));
  CHECK(a.nodes[1].rotation.size() == 1);
  CHECK(a.nodes[1].scale == (std::vector<Vector3>{{1, 1, 1}, {1, 2, 1}, {1, 1, 1}, {1, 0.5, 1}}));
}

TEST(animation_flags_and_wider_steps) {
  AnimationSpec spec{.name = "steps", .frames = 9};
  // Every fourth frame up to frame 4, then one for each; every second from
  // frame 2, up to the end.
  spec.tracks = {{{{.samples = {0, 4, 5, 6, 7, 9}, .step_code = 2, .end = 4}, {.samples = {1, 3, 5, 9}, .step_code = 1, .start = 2, .end = 8}, still(0)}, {}, {}},
                 {{}, {}, {}, 1},
                 {{}, {}, {}, 4 | 0x80 | 0x400}};
  const SkeletalAnimation a = read_one(spec);
  REQUIRE(a.nodes.size() == 3 && a.nodes[0].translation.size() == 9);
  const std::vector<double> x = {0, 1, 2, 3, 4, 5, 6, 7, 9}, y = {1, 1, 1, 2, 3, 4, 5, 7, 9};
  for (std::size_t i = 0; i < 9; ++i) CHECK(near(a.nodes[0].translation[i][0], x[i]) && near(a.nodes[0].translation[i][1], y[i]));
  // Nothing at all, and everything as the model has it.
  CHECK(a.nodes[1].translation.size() == 1 && a.nodes[1].rotation.size() == 1 && a.nodes[1].scale == (std::vector<Vector3>{{1, 1, 1}}));
  CHECK(a.nodes[2].translation.empty() && a.nodes[2].rotation.empty() && a.nodes[2].scale.empty());
}

TEST(animation_of_the_game_s_own_kind) {
  const SkeletalAnimation a = read_one(game_animation());
  REQUIRE(a.frames == 6 && a.nodes.size() == 2);
  const auto& arm = a.nodes[0];
  REQUIRE(arm.translation.size() == 6 && arm.rotation.size() == 6 && arm.scale.size() == 6);
  // Mixed between keys, a sample for every frame, and the last one held.
  const std::vector<double> x = {0, 0.5, 1, 5, 3, 3}, y = {1, 2, 3, 3, 3, 3}, s = {1, 1.5, 2, 2.5, 3, 3};
  for (std::size_t i = 0; i < 6; ++i) {
    CHECK(near(arm.translation[i][0], x[i]) && near(arm.translation[i][1], y[i]) && near(arm.translation[i][2], 7));
    CHECK(near(arm.scale[i][0], s[i]) && near(arm.scale[i][1], 2) && near(arm.scale[i][2], i == 5 ? 2 : 1));
  }
  CHECK(near(arm.rotation[0], about(2, 0)));
  CHECK(near(arm.rotation[1], about(2, 0.125)));
  CHECK(near(arm.rotation[2], about(2, 0.25)));
  CHECK(near(arm.rotation[3], about(0, 0.25)));
  // Three angles: about x first, z last.
  const Rotation three = times(about(2, 0.75), times(about(1, 0.25), about(0, 0.125)));
  CHECK(near(arm.rotation[4], three) && near(arm.rotation[5], three));
  CHECK(near(a.nodes[1].rotation.at(0), about(1, -0.25)));
}

TEST(animation_rotations_of_the_game_s_kind_are_turns) {
  // All eighteen: where the one is, its sign, and a turn, never a mirror.
  for (unsigned kind = 14; kind < 32; ++kind) {
    AnimationSpec spec{.name = "pivot", .variant = true};
    spec.tracks = {{{}, {still(kind << 11 | 0x100)}, {}}};
    const Rotation m = read_one(spec).nodes[0].rotation.at(0);
    const unsigned form = (kind - 14) / 2;
    CHECK(near(m[form % 3 * 3 + form / 3], (kind & 1) != 0 ? -1 : 1));
    const double determinant = m[0] * (m[4] * m[8] - m[5] * m[7]) - m[1] * (m[3] * m[8] - m[5] * m[6]) + m[2] * (m[3] * m[7] - m[4] * m[6]);
    CHECK(near(determinant, 1));
    // The first of the other columns is the cosine and the sine, downwards.
    const unsigned column = form < 3 ? 1 : 0, first = form % 3 == 0 ? 1 : 0, second = form % 3 == 2 ? 1 : 2;
    CHECK(near(m[first * 3 + column], std::sqrt(0.5)) && near(m[second * 3 + column], std::sqrt(0.5)));
  }
}

TEST(animation_reports_damage) {
  const auto fails = [](const AnimationSpec& spec) { return !bd::assets::read_skeletal_animations(file_of({spec})).ok(); };
  CHECK(!bd::assets::read_skeletal_animations({}).ok());
  CHECK(bd::assets::read_skeletal_animations(bd_test::nitro_file("BCA0", {})).value().empty());
  AnimationSpec spec = game_animation();
  CHECK(!fails(spec));
  auto& keys = spec.tracks[0].translation[0].keys;
  for (const auto& wrong : std::vector<std::vector<std::pair<unsigned, unsigned>>>{
           {{0, 0}, {2, 1}, {2, 2}}, {{0, 0}, {6, 1}}, {{0, 0}, {4, 1}, {3, 2}}, {{0, 0x7FFF}}}) {
    keys = wrong;
    CHECK(fails(spec));
  }
  spec = sdk_animation();
  spec.frames = 0;
  CHECK(fails(spec));
  spec = sdk_animation();
  spec.rotations.clear();
  spec.pivots.clear();
  spec.tracks[0].rotation[0].samples = {0x7FFF, 0, 0, 0};
  CHECK(fails(spec));
  // A small file with ever so many frames.
  spec = {.name = "long", .frames = 0xFFFF};
  for (int i = 0; i < 200; ++i) spec.tracks.push_back({{still(0), still(0), {.samples = {0}, .keys = {{0, 0}}}}, {}, {}});
  spec.variant = true;
  CHECK(fails(spec));
}

TEST(animation_survives_random_damage) {
  int read = 0;
  bd_test::for_damaged_copies(file_of({sdk_animation(), game_animation()}), 6000, 5, [&read](const Bytes& damaged) {
    auto animations = bd::assets::read_skeletal_animations(damaged);
    if (!animations) return;
    ++read;
    for (const SkeletalAnimation& a : animations.value())
      for (const auto& node : a.nodes)
        for (const Rotation& r : node.rotation)
          for (const double v : r) CHECK(std::isfinite(v));
  });
  CHECK(read > 100);
}
