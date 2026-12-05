#include "nds/texture_filter.h"

#include <algorithm>
#include <cstdlib>
#include <tuple>

namespace bd::nds::texture_filter {

using u32 = std::uint32_t;
using Seam = HardwareScene::Seam;

std::array<u32, 4> weights(bool three_point, unsigned fs, unsigned ft) {
  if (!three_point) return {(16 - fs) * (16 - ft), fs * (16 - ft), (16 - fs) * ft, fs * ft};
  if (fs + ft < 16) return {(16 - fs - ft) * 16, fs * 16, ft * 16, 0};
  return {0, (16 - ft) * 16, (16 - fs) * 16, (fs + ft - 16) * 16};
}

bool polygons_texel(const std::vector<Seam>& seams, u32 first, u32 count, int s, int t) {
  constexpr int reach = HardwareScene::kSeamReach;
  for (u32 i = first; i < first + count; ++i) {
    const Seam& seam = seams[i];
    const int ds = std::clamp(16 * s + 8 - seam.s0, -reach, reach);
    const int dt = std::clamp(16 * t + 8 - seam.t0, -reach, reach);
    if (seam.nx * ds + seam.ny * dt + 8 * (std::abs(seam.nx) + std::abs(seam.ny)) <= 0) return false;
  }
  return true;
}

Seam seam_for(int s0, int t0, int s1, int t1, bool counterclockwise) {
  int nx = -(t1 - t0), ny = s1 - s0;
  if (!counterclockwise) nx = -nx, ny = -ny;
  // Made small enough for the sum (the same way it points).
  const int largest = std::max(std::abs(nx), std::abs(ny));
  int by = 1;
  while (largest / by > HardwareScene::kSeamLargest) by *= 2;
  return {nx / by, ny / by, s0, t0};
}

namespace {

using Place = std::tuple<std::int32_t, std::int32_t, std::int32_t, std::int32_t>;  // fine x, fine y, z, w.

Place place_of(const GeometryEngine::Vertex& v) { return {v.fine_x, v.fine_y, v.z, v.w}; }

// The corner of `polygon` that is i-th around it.
const GeometryEngine::Vertex& corner(const GeometryEngine::Frame& frame, const GeometryEngine::Polygon& polygon,
                                     unsigned i) {
  const unsigned k = polygon.strip_order && (i == 2 || i == 3) ? 5 - i : i;
  return frame.vertices[polygon.first + std::size_t{k}];
}

// A side of a polygon: its ends in order (the lesser place first), and the
// texture coordinates there.
struct Side {
  Place low, high;
  u32 polygon = 0;
  int low_s = 0, low_t = 0, high_s = 0, high_t = 0;
  // Which way the polygon's other corners lie from the side, on the screen:
  // the sign of the cross product, -1, 0 or 1.
  int towards = 0;
};

// Whether two texture coordinates name the same texel place, as a texture
// of `size` texels repeats (every other time mirrored) or not.
bool same_place(int a, int b, int size, bool repeat, bool flip) {
  if (a == b) return true;
  if (!repeat) return false;
  const int period = size * 16 * (flip ? 2 : 1);
  return (a - b) % period == 0;
}

}  // namespace

std::vector<Seams> find_seams(const GeometryEngine::Frame& frame, const std::vector<bool>& filtered,
                              std::vector<Seam>& seams) {
  std::vector<Seams> found(frame.polygons.size());
  std::vector<Side> sides;
  for (u32 p = 0; p < frame.polygons.size(); ++p) {
    if (p >= filtered.size() || !filtered[p]) continue;
    const GeometryEngine::Polygon& polygon = frame.polygons[p];
    if (polygon.size < 3) continue;
    std::int64_t middle_x = 0, middle_y = 0;
    for (unsigned i = 0; i < polygon.size; ++i) {
      middle_x += corner(frame, polygon, i).fine_x;
      middle_y += corner(frame, polygon, i).fine_y;
    }
    for (unsigned i = 0; i < polygon.size; ++i) {
      const GeometryEngine::Vertex& a = corner(frame, polygon, i);
      const GeometryEngine::Vertex& b = corner(frame, polygon, (i + 1) % polygon.size);
      Side side;
      side.polygon = p;
      const bool in_order = place_of(a) < place_of(b);
      const GeometryEngine::Vertex& low = in_order ? a : b;
      const GeometryEngine::Vertex& high = in_order ? b : a;
      side.low = place_of(low);
      side.high = place_of(high);
      side.low_s = low.s, side.low_t = low.t, side.high_s = high.s, side.high_t = high.t;
      const std::int64_t n = polygon.size;
      const std::int64_t cross = std::int64_t{high.fine_x - low.fine_x} * (middle_y - n * low.fine_y) -
                                 std::int64_t{high.fine_y - low.fine_y} * (middle_x - n * low.fine_x);
      side.towards = cross > 0 ? 1 : cross < 0 ? -1 : 0;
      sides.push_back(side);
    }
  }
  std::sort(sides.begin(), sides.end(),
            [](const Side& a, const Side& b) { return std::tie(a.low, a.high, a.polygon) < std::tie(b.low, b.high, b.polygon); });

  // For each polygon, which of its sides another polygon goes on from: by
  // polygon, the low and high place of each such side.
  std::vector<std::vector<std::pair<Place, Place>>> continued(frame.polygons.size());
  for (std::size_t from = 0; from < sides.size();) {
    std::size_t to = from + 1;
    while (to < sides.size() && sides[to].low == sides[from].low && sides[to].high == sides[from].high) ++to;
    for (std::size_t i = from; i < to; ++i) {
      const Side& a = sides[i];
      const GeometryEngine::Polygon& pa = frame.polygons[a.polygon];
      const int size_s = 8 << ((pa.texture >> 20) & 7), size_t_ = 8 << ((pa.texture >> 23) & 7);
      const bool repeat_s = (pa.texture & (1u << 16)) != 0, repeat_t = (pa.texture & (1u << 17)) != 0;
      const bool flip_s = (pa.texture & (1u << 18)) != 0, flip_t = (pa.texture & (1u << 19)) != 0;
      for (std::size_t j = from; j < to; ++j) {
        const Side& b = sides[j];
        const GeometryEngine::Polygon& pb = frame.polygons[b.polygon];
        // Another polygon, on the other side of it, with the same texture,
        // the same texel at each end.
        if (b.polygon == a.polygon || pb.texture != pa.texture || pb.palette != pa.palette) continue;
        if (a.towards == 0 || b.towards != -a.towards) continue;
        if (same_place(a.low_s, b.low_s, size_s, repeat_s, flip_s) &&
            same_place(a.high_s, b.high_s, size_s, repeat_s, flip_s) &&
            same_place(a.low_t, b.low_t, size_t_, repeat_t, flip_t) &&
            same_place(a.high_t, b.high_t, size_t_, repeat_t, flip_t)) {
          continued[a.polygon].push_back({a.low, a.high});
          break;
        }
      }
    }
    from = to;
  }

  for (u32 p = 0; p < frame.polygons.size(); ++p) {
    if (p >= filtered.size() || !filtered[p]) continue;
    const GeometryEngine::Polygon& polygon = frame.polygons[p];
    if (polygon.size < 3) continue;
    // Which way its texture coordinates go round: none, if they are all on
    // a line (it has no inside to keep to).
    std::int64_t area = 0;
    for (unsigned i = 0; i < polygon.size; ++i) {
      const GeometryEngine::Vertex& a = corner(frame, polygon, i);
      const GeometryEngine::Vertex& b = corner(frame, polygon, (i + 1) % polygon.size);
      area += std::int64_t{a.s} * b.t - std::int64_t{b.s} * a.t;
    }
    if (area == 0) continue;
    const auto first = static_cast<u32>(seams.size());
    for (unsigned i = 0; i < polygon.size; ++i) {
      const GeometryEngine::Vertex& a = corner(frame, polygon, i);
      const GeometryEngine::Vertex& b = corner(frame, polygon, (i + 1) % polygon.size);
      if (a.s == b.s && a.t == b.t) continue;
      const Place low = std::min(place_of(a), place_of(b)), high = std::max(place_of(a), place_of(b));
      const auto& c = continued[p];
      if (std::find(c.begin(), c.end(), std::make_pair(low, high)) != c.end()) continue;
      const Seam seam = seam_for(a.s, a.t, b.s, b.t, area > 0);
      if (seam.nx != 0 || seam.ny != 0) seams.push_back(seam);
    }
    const auto count = static_cast<u32>(seams.size()) - first;
    if (first + count > HardwareScene::kMostSeams) {
      seams.resize(first);
      continue;
    }
    found[p] = {first, count};
  }
  return found;
}

}  // namespace bd::nds::texture_filter
