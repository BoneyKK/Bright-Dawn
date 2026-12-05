// How smoothed textures are sampled (nds/texture_filter.h): the weights of
// the bilinear and the three-point (N64) filters, and the seams that keep a
// polygon's mixed texels its own. The pictures each way of drawing makes
// with them are in test_hardware_3d.cpp.
#include <array>
#include <cstdint>
#include <cstdlib>
#include <vector>

#include "nds/geometry_engine.h"
#include "nds/hardware_scene.h"
#include "nds/texture_filter.h"
#include "test.h"

namespace {

namespace tf = bd::nds::texture_filter;
using bd::nds::GeometryEngine;
using bd::nds::HardwareScene;
using Weights = std::array<std::uint32_t, 4>;
using Vertex = GeometryEngine::Vertex;

Vertex corner(int x, int y, int s, int t) {
  Vertex v;
  v.x = x, v.y = y, v.fine_x = x * 16, v.fine_y = y * 16, v.z = 0x1000, v.w = 0x1000;
  v.s = static_cast<std::int16_t>(s * 16);
  v.t = static_cast<std::int16_t>(t * 16);
  return v;
}

void add(GeometryEngine::Frame& frame, std::initializer_list<Vertex> corners, std::uint32_t texture = 7u << 26) {
  GeometryEngine::Polygon p;
  p.first = static_cast<std::uint16_t>(frame.vertices.size());
  p.size = static_cast<std::uint8_t>(corners.size());
  p.texture = texture;
  frame.vertices.insert(frame.vertices.end(), corners);
  frame.polygons.push_back(p);
}

// Whether texel (s, t) is polygon p's, as found.
bool texel_of(const std::vector<tf::Seams>& found, const std::vector<HardwareScene::Seam>& seams, std::size_t p, int s,
              int t) {
  return tf::polygons_texel(seams, found[p].first, found[p].count, s, t);
}

}  // namespace

// The N64's three-point filter: the three corners of the half of the
// texels' square the point is in, by its place in that triangle.
TEST(three_point_weighs_the_corners_of_the_half_the_point_is_in) {
  // On a texel's middle: that texel alone.
  CHECK((tf::weights(true, 0, 0) == Weights{256, 0, 0, 0}));
  // Half way across, or down: the two texels, half each.
  CHECK((tf::weights(true, 8, 0) == Weights{128, 128, 0, 0}));
  CHECK((tf::weights(true, 0, 8) == Weights{128, 0, 128, 0}));
  // In the top left half: the top left texel and the two next to it.
  CHECK((tf::weights(true, 4, 4) == Weights{128, 64, 64, 0}));
  CHECK((tf::weights(true, 2, 10) == Weights{64, 32, 160, 0}));
  // On the line between the halves and past it: the bottom right half,
  // the top left texel weighing nothing.
  CHECK((tf::weights(true, 8, 8) == Weights{0, 128, 128, 0}));
  CHECK((tf::weights(true, 12, 12) == Weights{0, 64, 64, 128}));
  CHECK((tf::weights(true, 15, 15) == Weights{0, 16, 16, 224}));
  // Always the whole, and the point's place: the weights' middle is the point.
  for (unsigned fs = 0; fs < 16; ++fs)
    for (unsigned ft = 0; ft < 16; ++ft) {
      const Weights w = tf::weights(true, fs, ft);
      CHECK(w[0] + w[1] + w[2] + w[3] == 256);
      CHECK((w[1] + w[3]) * 16 == fs * 256 && (w[2] + w[3]) * 16 == ft * 256);
      CHECK(w[0] == 0 || w[3] == 0);  // Never all four.
    }
}

// The bilinear filter, for comparison: all four, by how near each is.
TEST(bilinear_weighs_the_four_texels_by_how_near_each_is) {
  CHECK((tf::weights(false, 0, 0) == Weights{256, 0, 0, 0}));
  CHECK((tf::weights(false, 8, 8) == Weights{64, 64, 64, 64}));
  CHECK((tf::weights(false, 4, 12) == Weights{48, 16, 144, 48}));
}

// A texel is the polygon's unless it is wholly past one of its seams: one
// that touches the side, or reaches over it, is.
TEST(texture_filter_leaves_out_texels_wholly_past_a_seam) {
  // A side from s 8 to s 8 (t 0 to 16), the polygon to the left of it
  // (texels 0 to 7): texel 8 is past it, 7 is not.
  // (The polygon's corners go round the other way: s 0 to 8, t 0 to 16.)
  const std::vector<HardwareScene::Seam> seams{tf::seam_for(8 * 16, 16 * 16, 8 * 16, 0, false)};
  CHECK(tf::polygons_texel(seams, 0, 1, 7, 3));
  CHECK(!tf::polygons_texel(seams, 0, 1, 8, 3));
  CHECK(!tf::polygons_texel(seams, 0, 1, 15, 3));
  CHECK(tf::polygons_texel(seams, 0, 1, -5, 3));
  // A side that ends inside a texel leaves that texel in (the DS shows it).
  const std::vector<HardwareScene::Seam> part{tf::seam_for(8 * 16 + 7, 16 * 16, 8 * 16 + 7, 0, false)};
  CHECK(tf::polygons_texel(part, 0, 1, 8, 3));
  CHECK(!tf::polygons_texel(part, 0, 1, 9, 3));
  // A slanted side, from (0, 8) to (8, 0): the texels whose square reaches
  // to its left (toward 0, 0) are the polygon's.
  const std::vector<HardwareScene::Seam> slant{tf::seam_for(0, 8 * 16, 8 * 16, 0, false)};
  CHECK(tf::polygons_texel(slant, 0, 1, 3, 3));
  CHECK(tf::polygons_texel(slant, 0, 1, 4, 3));   // Its square reaches over the side.
  CHECK(!tf::polygons_texel(slant, 0, 1, 4, 4));  // Its square only touches it, at (4, 4).
  CHECK(!tf::polygons_texel(slant, 0, 1, 6, 6));
  // No seams: all texels are the polygon's.
  CHECK(tf::polygons_texel(seams, 0, 0, 100, -100));
  // The largest coordinates stay in range: a side from one corner of their
  // range to the other, and texels at its far ends.
  const std::vector<HardwareScene::Seam> long_side{tf::seam_for(-2048 * 16, 2047 * 16, 2047 * 16, -2048 * 16, true)};
  CHECK(std::abs(long_side[0].nx) <= HardwareScene::kSeamLargest && std::abs(long_side[0].ny) <= HardwareScene::kSeamLargest);
  CHECK(tf::polygons_texel(long_side, 0, 1, 2040, 2040) && !tf::polygons_texel(long_side, 0, 1, -2048, -2048));
  CHECK(tf::polygons_texel(long_side, 0, 1, 2047, -2046) && !tf::polygons_texel(long_side, 0, 1, -2048, 2045));
}

// Two pictures side by side in one texture, each on a quad of its own that
// meet on the screen: neither takes the other's texels. Two triangles of
// one picture, meeting on their slanted side: the texels across it stay in.
TEST(texture_filter_finds_the_sides_no_other_polygon_goes_on_from) {
  GeometryEngine::Frame frame;
  const std::uint32_t texture = 7u << 26 | 1u << 20 | 1u << 23;  // 16 by 16.
  // Picture A (s 0 to 8) on the left of the screen, picture B (s 8 to 16,
  // the other way round) on the right: the two quads meet at x 128, where
  // A is at s 8 and B at s 16.
  add(frame, {corner(0, 0, 0, 0), corner(0, 96, 0, 16), corner(128, 96, 8, 16), corner(128, 0, 8, 0)}, texture);
  add(frame, {corner(128, 0, 16, 0), corner(128, 96, 16, 16), corner(256, 96, 8, 16), corner(256, 0, 8, 0)}, texture);
  // Picture A again, below, as two triangles that share their slanted side.
  add(frame, {corner(0, 100, 0, 0), corner(0, 190, 0, 16), corner(128, 190, 8, 16)}, texture);
  add(frame, {corner(0, 100, 0, 0), corner(128, 190, 8, 16), corner(128, 100, 8, 0)}, texture);
  std::vector<HardwareScene::Seam> seams;
  const std::vector<tf::Seams> found = tf::find_seams(frame, std::vector<bool>(frame.polygons.size(), true), seams);
  REQUIRE(found.size() == 4);
  // The quads: all four sides are seams.
  CHECK(found[0].count == 4 && found[1].count == 4);
  CHECK(texel_of(found, seams, 0, 7, 5) && !texel_of(found, seams, 0, 8, 5));
  CHECK(texel_of(found, seams, 1, 8, 5) && texel_of(found, seams, 1, 15, 5));
  CHECK(!texel_of(found, seams, 1, 7, 5) && !texel_of(found, seams, 1, 16, 5));
  // Nor over the texture's top and bottom (a repeated texture's far side).
  CHECK(!texel_of(found, seams, 0, 3, -1) && !texel_of(found, seams, 0, 3, 16));
  // The triangles: two seams each, not the slanted side they share.
  CHECK(found[2].count == 2 && found[3].count == 2);
  CHECK(texel_of(found, seams, 2, 6, 2));  // Across the slanted side.
  CHECK(texel_of(found, seams, 3, 2, 6));
  CHECK(!texel_of(found, seams, 2, -1, 6) && !texel_of(found, seams, 3, 8, 6));

  // A polygon drawn twice on itself (as for a glow): each copy is on the
  // same side of every side as the other, so none goes on from the other.
  GeometryEngine::Frame twice;
  add(twice, {corner(0, 0, 0, 0), corner(0, 96, 0, 16), corner(128, 96, 8, 16), corner(128, 0, 8, 0)}, texture);
  add(twice, {corner(0, 0, 0, 0), corner(0, 96, 0, 16), corner(128, 96, 8, 16), corner(128, 0, 8, 0)}, texture);
  std::vector<HardwareScene::Seam> twice_seams;
  const std::vector<tf::Seams> twice_found = tf::find_seams(twice, std::vector<bool>(2, true), twice_seams);
  CHECK(twice_found[0].count == 4 && twice_found[1].count == 4);

  // A polygon not smoothed has none.
  std::vector<HardwareScene::Seam> none;
  const std::vector<tf::Seams> unfound = tf::find_seams(frame, std::vector<bool>(frame.polygons.size(), false), none);
  CHECK(none.empty() && unfound[0].count == 0);
}

// A floor of repeated tiles: each quad holds the texture once and the next
// one goes on from it (the texture coordinates there are the same, or a
// whole texture apart): no seams between them, so the mix goes on across.
TEST(texture_filter_keeps_repeated_tiles_mixed_across) {
  GeometryEngine::Frame frame;
  const std::uint32_t repeated = 7u << 26 | 1u << 16 | 1u << 17 | 1u << 20 | 1u << 23;  // 16 by 16, repeated.
  add(frame, {corner(0, 0, 0, 0), corner(0, 64, 0, 16), corner(64, 64, 16, 16), corner(64, 0, 16, 0)}, repeated);
  add(frame, {corner(64, 0, 0, 0), corner(64, 64, 0, 16), corner(128, 64, 16, 16), corner(128, 0, 16, 0)}, repeated);
  std::vector<HardwareScene::Seam> seams;
  const std::vector<tf::Seams> found = tf::find_seams(frame, std::vector<bool>(2, true), seams);
  CHECK(found[0].count == 3 && found[1].count == 3);
  CHECK(texel_of(found, seams, 0, 16, 5));   // The next tile's first texel, repeated: texel 0.
  CHECK(texel_of(found, seams, 1, -1, 5));
  CHECK(!texel_of(found, seams, 0, -1, 5));  // But not past the floor's own edge.
  // Without repeating, the same corners are not the same texels.
  GeometryEngine::Frame held = frame;
  for (GeometryEngine::Polygon& p : held.polygons) p.texture &= ~(3u << 16);
  std::vector<HardwareScene::Seam> held_seams;
  const std::vector<tf::Seams> held_found = tf::find_seams(held, std::vector<bool>(2, true), held_seams);
  CHECK(held_found[0].count == 4 && held_found[1].count == 4);
}
