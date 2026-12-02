// Blending the 3D between two of the game's scenes (nds/scene_blend.h), and
// the geometry engine's recording of a frame, made again with other
// matrices (GeometryEngine::replay).
#include <cmath>
#include <cstdint>
#include <initializer_list>
#include <memory>
#include <optional>
#include <vector>

#include "nds/geometry_engine.h"
#include "nds/interrupts.h"
#include "nds/scene_blend.h"
#include "test.h"

namespace {

using bd::nds::GeometryEngine;
namespace sb = bd::nds::scene_blend;
using Matrix = GeometryEngine::Matrix;
constexpr int W = GeometryEngine::kOne;
constexpr double kPi = 3.14159265358979323846;

// Rows are the turned axes (a point is a row times the matrix).
Matrix make(double angle_z, std::array<double, 3> scale, std::array<double, 3> place) {
  const double c = std::cos(angle_z), s = std::sin(angle_z);
  const double rows[3][3] = {{c * scale[0], s * scale[0], 0}, {-s * scale[1], c * scale[1], 0}, {0, 0, scale[2]}};
  Matrix m{};
  for (int i = 0; i < 3; ++i)
    for (int j = 0; j < 3; ++j) m[static_cast<std::size_t>(i * 4 + j)] = static_cast<std::int32_t>(std::lround(rows[i][j] * W));
  for (int j = 0; j < 3; ++j) m[static_cast<std::size_t>(12 + j)] = static_cast<std::int32_t>(std::lround(place[static_cast<std::size_t>(j)] * W));
  m[15] = W;
  return m;
}

bool near(const Matrix& a, const Matrix& b, int slack = 2) {
  for (std::size_t i = 0; i < 16; ++i)
    if (std::abs(a[i] - b[i]) > slack) return false;
  return true;
}

}  // namespace

TEST(scene_blend_a_matrix_is_taken_apart_and_put_together_again) {
  const Matrix m = make(0.5, {2, 1, 0.5}, {3, -1, 7});
  const std::optional<sb::Parts> p = sb::decompose(m);
  REQUIRE(p.has_value());
  CHECK(std::abs(p->scale[0] - 2) < 1e-3 && std::abs(p->scale[1] - 1) < 1e-3 && std::abs(p->scale[2] - 0.5) < 1e-3);
  CHECK(std::abs(p->translation[0] - 3) < 1e-3 && std::abs(p->translation[2] - 7) < 1e-3);
  CHECK(near(sb::compose(*p), m));
  // A mirror: the first axis's scale is negative.
  Matrix mirror = m;
  for (int j = 0; j < 3; ++j) mirror[static_cast<std::size_t>(j)] = -mirror[static_cast<std::size_t>(j)];
  const std::optional<sb::Parts> q = sb::decompose(mirror);
  REQUIRE(q.has_value());
  CHECK(q->scale[0] < 0);
  CHECK(near(sb::compose(*q), mirror));
}

TEST(scene_blend_shear_and_perspective_are_not_taken_apart) {
  Matrix shear = make(0, {1, 1, 1}, {0, 0, 0});
  shear[4] = W / 2;  // The y axis leans towards x.
  CHECK(!sb::decompose(shear).has_value());
  Matrix perspective = make(0, {1, 1, 1}, {0, 0, 0});
  perspective[11] = -W;
  perspective[15] = 0;
  CHECK(!sb::decompose(perspective).has_value());
  // Neither is blended: the newer is drawn.
  CHECK(!sb::blend_position(make(0, {1, 1, 1}, {0, 0, 0}), shear, 0.5).has_value());
}

TEST(scene_blend_slerp_turns_at_an_even_speed_along_the_shorter_arc) {
  const std::array<double, 4> identity{0, 0, 0, 1};
  const std::array<double, 4> quarter{0, std::sin(kPi / 4), 0, std::cos(kPi / 4)};  // 90 degrees about y.
  const std::array<double, 4> half = sb::slerp(identity, quarter, 0.5);
  CHECK(std::abs(sb::angle_between(identity, half) - kPi / 4) < 1e-9);
  CHECK(std::abs(sb::angle_between(half, quarter) - kPi / 4) < 1e-9);
  const std::array<double, 4> third = sb::slerp(identity, quarter, 1.0 / 3);
  CHECK(std::abs(sb::angle_between(identity, third) - kPi / 6) < 1e-9);
  // -q is the same rotation: the way is still the short one.
  const std::array<double, 4> negated{-quarter[0], -quarter[1], -quarter[2], -quarter[3]};
  CHECK(std::abs(sb::angle_between(identity, sb::slerp(identity, negated, 0.5)) - kPi / 4) < 1e-9);
}

TEST(scene_blend_matrices_are_blended_by_time_within_the_limits) {
  const Matrix a = make(0.0, {1, 1, 1}, {0, 0, -20});
  const Matrix b = make(0.4, {1.2, 1.2, 1.2}, {2, 0, -20});
  // Equal: the newer as it is, exactly.
  CHECK(sb::blend_position(b, b, 0.3) == std::optional<Matrix>(b));
  // Half way: half the turn, the scale and the move.
  const std::optional<Matrix> half = sb::blend_position(a, b, 0.5);
  REQUIRE(half.has_value());
  CHECK(near(*half, make(0.2, {1.1, 1.1, 1.1}, {1, 0, -20}), 3));
  CHECK(sb::blend_position(a, b, 1.0) == std::optional<Matrix>(b));
}

TEST(scene_blend_a_cut_is_not_blended) {
  const Matrix a = make(0.0, {1, 1, 1}, {0, 0, -20});
  // Turned more than kMostTurn.
  CHECK(!sb::blend_position(a, make(sb::kMostTurn + 0.1, {1, 1, 1}, {0, 0, -20}), 0.5).has_value());
  CHECK(sb::blend_position(a, make(sb::kMostTurn - 0.1, {1, 1, 1}, {0, 0, -20}), 0.5).has_value());
  // Grown more than kMostScale.
  CHECK(!sb::blend_position(a, make(0, {1.6, 1, 1}, {0, 0, -20}), 0.5).has_value());
  // Moved more than kMostMoveShare of its distance (20) plus kMoveFloor.
  const double most = sb::kMostMoveShare * 20 + sb::kMoveFloor;
  CHECK(sb::blend_position(a, make(0, {1, 1, 1}, {most - 0.5, 0, -20}), 0.5).has_value());
  CHECK(!sb::blend_position(a, make(0, {1, 1, 1}, {most + 2, 0, -20}), 0.5).has_value());
  // A projection that zooms a little is blended; one of another kind is not.
  Matrix p = GeometryEngine::kIdentity, zoomed = p, other = p;
  zoomed[0] = W + W / 16;
  other[0] = W * 3;
  REQUIRE(sb::blend_projection(p, zoomed, 0.5).has_value());
  CHECK((*sb::blend_projection(p, zoomed, 0.5))[0] == W + W / 32);
  CHECK(!sb::blend_projection(p, other, 0.5).has_value());
}

TEST(scene_blend_feedback_keeps_its_length_and_strength_at_any_rate) {
  for (double first : {7.0 / 16, 3.0 / 16, 9.0 / 16})
    for (double pictures : {1.0, 2.0, 3.0, 4.0}) {
      const double second = 1 - first;
      const sb::Weights w = sb::feedback_per_picture(first, second, pictures);
      // 1 - (1 - w)^(1/k).
      CHECK(std::abs(w.first - (1 - std::pow(1 - first, 1 / pictures))) < 1e-12);
      // `pictures` steps of the new weights from any picture x towards a
      // still one a are one step of the old: the same trail and the same
      // brightness, at the end of each of the game's captures.
      for (double x : {0.0, 0.3, 1.0}) {
        const double a = 0.8;
        double y = x;
        for (int i = 0; i < static_cast<int>(pictures); ++i) y = w.first * a + w.second * y;
        CHECK(std::abs(y - (first * a + second * x)) < 1e-12);
      }
    }
  // A picture that whitens (the second weight whole): the same added in the
  // same time.
  const sb::Weights whiten = sb::feedback_per_picture(3.0 / 16, 1.0, 4);
  CHECK(std::abs(whiten.second - 1) < 1e-12 && std::abs(whiten.first - 3.0 / 64) < 1e-12);
  // Weights that do not add up to one (the swirl's 4 and 13): still one
  // step of the old after `pictures` of the new.
  const sb::Weights swirl = sb::feedback_per_picture(4.0 / 16, 13.0 / 16, 3);
  double y = 0.1;
  for (int i = 0; i < 3; ++i) y = swirl.first * 0.9 + swirl.second * y;
  CHECK(std::abs(y - (4.0 / 16 * 0.9 + 13.0 / 16 * 0.1)) < 1e-12);
}

TEST(scene_blend_groups_are_matched_by_their_key_in_order) {
  using K = sb::GroupKey;
  const std::vector<K> before = {{0x100, 1, 2, 30}, {0x200, 1, 2, 12}, {0x100, 1, 2, 30}, {0, 5, 6, 4}};
  // A model gone (0x200), one come (0x300), the two of 0x100 in order.
  const std::vector<K> now = {{0x100, 1, 2, 30}, {0x300, 1, 2, 12}, {0x100, 1, 2, 30}, {0, 5, 6, 4}, {0x100, 1, 2, 30}};
  const std::vector<int> m = sb::match(before, now);
  REQUIRE(m.size() == now.size());
  CHECK(m[0] == 0 && m[1] == -1 && m[2] == 2 && m[3] == 3 && m[4] == -1);
}

namespace {

struct Engine {
  bd::nds::Interrupts irq;
  GeometryEngine g{irq};
  void send(unsigned command, std::initializer_list<std::uint32_t> parameters = {}) {
    if (parameters.size() == 0) g.write_command(command, 0);
    for (std::uint32_t p : parameters) g.write_command(command, p);
  }
  void v(int x, int y, int z) {
    send(GeometryEngine::kVertex16, {(static_cast<std::uint32_t>(x) & 0xFFFF) | (static_cast<std::uint32_t>(y) & 0xFFFF) << 16,
                                     static_cast<std::uint32_t>(z) & 0xFFFF});
  }
  void swap() {
    send(GeometryEngine::kSwapBuffers, {0});
    g.vertical_blank();
  }
  // Two triangles, each under a matrix of its own, from two sources.
  void frame(int shift) {
    send(GeometryEngine::kViewport, {0xBFFF0000});
    send(GeometryEngine::kMatrixMode, {1});
    send(GeometryEngine::kMatrixIdentity);
    send(GeometryEngine::kMatrixTranslate, {static_cast<std::uint32_t>(shift), 0, static_cast<std::uint32_t>(-W)});
    g.set_source(0x02100000);
    send(GeometryEngine::kPolygonAttributes, {GeometryEngine::kDrawFront | GeometryEngine::kDrawBack | 31u << 16});
    send(GeometryEngine::kBeginVertices, {GeometryEngine::kTriangles});
    v(-W / 4, -W / 4, 0);
    v(W / 4, -W / 4, 0);
    v(0, W / 4, 0);
    g.set_source(0);
    send(GeometryEngine::kMatrixIdentity);
    send(GeometryEngine::kMatrixTranslate, {0, static_cast<std::uint32_t>(W / 8), static_cast<std::uint32_t>(-W)});
    send(GeometryEngine::kBeginVertices, {GeometryEngine::kTriangles});
    v(-W / 4, -W / 4, 0);
    v(W / 4, -W / 4, 0);
    v(0, W / 4, 0);
  }
};

}  // namespace

TEST(scene_blend_a_recorded_frame_is_made_again_the_same) {
  Engine e;
  e.g.set_recording(true);
  e.swap();  // Recording starts here.
  CHECK(e.g.recorded() == nullptr);
  e.frame(W / 8);
  e.swap();
  REQUIRE(e.g.recorded() != nullptr);
  const std::shared_ptr<const GeometryEngine::Recording> kept = e.g.recorded();  // Held past the next swap.
  const GeometryEngine::Recording& r = *kept;
  REQUIRE(r.groups.size() == 2);
  CHECK(r.groups[0].key.source == 0x02100000 && r.groups[0].key.vertices == 3);
  CHECK(r.groups[1].key.source == 0 && r.groups[1].key.vertices == 3);
  CHECK(r.groups[0].position[12] == W / 8);
  // Made again without other matrices: the same frame.
  const GeometryEngine::Replayed same = GeometryEngine::replay(r, {});
  CHECK(same.frame.vertices == e.g.finished().vertices);
  REQUIRE(same.frame.polygons.size() == e.g.finished().polygons.size());
  // With the first group's matrix moved back: its triangle moves, the
  // other's does not.
  Matrix moved = GeometryEngine::kIdentity;
  moved[14] = -W;
  Matrix clip = moved;  // The projection is the identity.
  const GeometryEngine::Replayed other = GeometryEngine::replay(r, {clip});
  REQUIRE(other.frame.vertices.size() == 6);
  CHECK(other.frame.vertices[0].x != e.g.finished().vertices[0].x);
  for (std::size_t i = 3; i < 6; ++i) CHECK(other.frame.vertices[i] == e.g.finished().vertices[i]);
  // The next frame's groups match these.
  e.frame(W / 4);
  e.swap();
  const std::vector<int> m = sb::match({r.groups[0].key, r.groups[1].key},
                                       {e.g.recorded()->groups[0].key, e.g.recorded()->groups[1].key});
  CHECK(m[0] == 0 && m[1] == 1);
}

TEST(scene_blend_without_recording_the_engine_is_as_before) {
  Engine a, b;
  b.g.set_recording(true);
  for (int f = 0; f < 3; ++f) {
    a.frame(W / 8 * f);
    a.swap();
    b.frame(W / 8 * f);
    b.swap();
    CHECK(a.g.finished().vertices == b.g.finished().vertices);
  }
  CHECK(a.g.recorded() == nullptr);
}
