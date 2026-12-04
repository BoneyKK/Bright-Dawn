#include "nds/scene_blend.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <tuple>

namespace bd::nds::scene_blend {
namespace {

constexpr double kOne = GeometryEngine::kOne;

double at(const Matrix& m, int row, int column) { return m[static_cast<std::size_t>(row * 4 + column)] / kOne; }

using Vec = std::array<double, 3>;
using Quat = std::array<double, 4>;

double dot(const Vec& a, const Vec& b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
double length(const Vec& a) { return std::sqrt(dot(a, a)); }

// The quaternion of a rotation matrix whose rows are the turned axes.
Quat quaternion(const std::array<Vec, 3>& r) {
  const double trace = r[0][0] + r[1][1] + r[2][2];
  Quat q;
  if (trace > 0) {
    const double s = std::sqrt(trace + 1.0) * 2;
    q = {(r[1][2] - r[2][1]) / s, (r[2][0] - r[0][2]) / s, (r[0][1] - r[1][0]) / s, 0.25 * s};
  } else if (r[0][0] > r[1][1] && r[0][0] > r[2][2]) {
    const double s = std::sqrt(1.0 + r[0][0] - r[1][1] - r[2][2]) * 2;
    q = {0.25 * s, (r[0][1] + r[1][0]) / s, (r[0][2] + r[2][0]) / s, (r[1][2] - r[2][1]) / s};
  } else if (r[1][1] > r[2][2]) {
    const double s = std::sqrt(1.0 + r[1][1] - r[0][0] - r[2][2]) * 2;
    q = {(r[0][1] + r[1][0]) / s, 0.25 * s, (r[1][2] + r[2][1]) / s, (r[2][0] - r[0][2]) / s};
  } else {
    const double s = std::sqrt(1.0 + r[2][2] - r[0][0] - r[1][1]) * 2;
    q = {(r[0][2] + r[2][0]) / s, (r[1][2] + r[2][1]) / s, 0.25 * s, (r[0][1] - r[1][0]) / s};
  }
  const double n = std::sqrt(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
  for (double& v : q) v /= n;
  return q;
}

// Its rotation matrix, rows the turned axes (the inverse of quaternion()).
std::array<Vec, 3> rotation_matrix(const Quat& q) {
  const double x = q[0], y = q[1], z = q[2], w = q[3];
  return {{{1 - 2 * (y * y + z * z), 2 * (x * y + z * w), 2 * (x * z - y * w)},
           {2 * (x * y - z * w), 1 - 2 * (x * x + z * z), 2 * (y * z + x * w)},
           {2 * (x * z + y * w), 2 * (y * z - x * w), 1 - 2 * (x * x + y * y)}}};
}

std::int32_t fixed(double v) {
  return static_cast<std::int32_t>(std::clamp(std::lround(v * kOne), -2147483647L - 1, 2147483647L));
}

// 3 by 3 matrices, row after row.
using M3 = std::array<double, 9>;

M3 times3(const M3& a, const M3& b) {
  M3 r{};
  for (int i = 0; i < 3; ++i)
    for (int j = 0; j < 3; ++j)
      for (int k = 0; k < 3; ++k) r[static_cast<std::size_t>(i * 3 + j)] += a[static_cast<std::size_t>(i * 3 + k)] * b[static_cast<std::size_t>(k * 3 + j)];
  return r;
}

M3 transposed(const M3& a) { return {a[0], a[3], a[6], a[1], a[4], a[7], a[2], a[5], a[8]}; }

double determinant(const M3& a) {
  return a[0] * (a[4] * a[8] - a[5] * a[7]) - a[1] * (a[3] * a[8] - a[5] * a[6]) + a[2] * (a[3] * a[7] - a[4] * a[6]);
}

// The inverse's transpose: the cofactors over the determinant.
M3 inverse_transposed(const M3& a, double d) {
  return {(a[4] * a[8] - a[5] * a[7]) / d, (a[5] * a[6] - a[3] * a[8]) / d, (a[3] * a[7] - a[4] * a[6]) / d,
          (a[2] * a[7] - a[1] * a[8]) / d, (a[0] * a[8] - a[2] * a[6]) / d, (a[1] * a[6] - a[0] * a[7]) / d,
          (a[1] * a[5] - a[2] * a[4]) / d, (a[2] * a[3] - a[0] * a[5]) / d, (a[0] * a[4] - a[1] * a[3]) / d};
}

Vec row(const M3& a, int i) {
  const auto n = static_cast<std::size_t>(i * 3);
  return {a[n], a[n + 1], a[n + 2]};
}

Vec cross(const Vec& a, const Vec& b) {
  return {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]};
}

// The length of each axis of a stretch (its rows).
Vec sizes(const M3& s) { return {length(row(s, 0)), length(row(s, 1)), length(row(s, 2))}; }

// An axis shorter than this (in the matrix's units) is gone.
constexpr double kGone = 1.0 / 4096;

bool perspective(const Matrix& m) { return m[3] != 0 || m[7] != 0 || m[11] != 0; }

}  // namespace

std::optional<Parts> decompose(const Matrix& m) {
  // No perspective: column 3 is 0, 0, 0, 1.
  if (std::abs(at(m, 0, 3)) > kPerspectiveSlack || std::abs(at(m, 1, 3)) > kPerspectiveSlack ||
      std::abs(at(m, 2, 3)) > kPerspectiveSlack || std::abs(at(m, 3, 3) - 1) > kPerspectiveSlack)
    return std::nullopt;
  M3 a{};
  for (int i = 0; i < 3; ++i)
    for (int j = 0; j < 3; ++j) a[static_cast<std::size_t>(i * 3 + j)] = at(m, i, j);
  // An axis gone (a flat picture): made at right angles to the other two,
  // as long as they are on average, so that the rotation is found; the
  // stretch keeps it gone.
  M3 whole = a;
  int gone = -1;
  for (int i = 0; i < 3; ++i) {
    if (length(row(a, i)) >= kGone) continue;
    if (gone >= 0) return std::nullopt;
    gone = i;
  }
  if (gone >= 0) {
    const Vec u = row(a, (gone + 1) % 3), v = row(a, (gone + 2) % 3);
    Vec c = cross(u, v);
    const double l = length(c);
    if (l < kGone * kGone) return std::nullopt;
    const double size = (length(u) + length(v)) / 2;
    for (std::size_t k = 0; k < 3; ++k) whole[static_cast<std::size_t>(gone * 3) + k] = c[k] / l * size;
  }
  double d = determinant(whole);
  if (std::abs(d) < 1e-12) return std::nullopt;
  // The nearest rotation (or rotation and mirror): Newton's iteration
  // q = (q + q^-T) / 2, scaled to converge in a few steps.
  M3 q = whole;
  bool settled = false;
  for (int step = 0; step < 32 && !settled; ++step) {
    const M3 inverse = inverse_transposed(q, d);
    const double gamma = std::cbrt(1 / std::abs(d));
    M3 next;
    double change = 0;
    for (std::size_t k = 0; k < 9; ++k) {
      next[k] = 0.5 * (gamma * q[k] + inverse[k] / gamma);
      change = std::max(change, std::abs(next[k] - q[k]));
    }
    q = next;
    d = determinant(q);
    settled = change < 1e-12;
  }
  if (!settled || std::abs(std::abs(d) - 1) > 1e-6) return std::nullopt;
  // A mirror is left in the stretch, so that q is a rotation.
  if (d < 0)
    for (double& v : q) v = -v;
  Parts parts;
  parts.stretch = times3(a, transposed(q));
  parts.rotation = quaternion({row(q, 0), row(q, 1), row(q, 2)});
  parts.translation = {at(m, 3, 0), at(m, 3, 1), at(m, 3, 2)};
  return parts;
}

Matrix compose(const Parts& parts) {
  const std::array<Vec, 3> r = rotation_matrix(parts.rotation);
  const M3 rotation = {r[0][0], r[0][1], r[0][2], r[1][0], r[1][1], r[1][2], r[2][0], r[2][1], r[2][2]};
  const M3 a = times3(parts.stretch, rotation);
  Matrix m{};
  for (std::size_t i = 0; i < 3; ++i)
    for (std::size_t j = 0; j < 3; ++j) m[i * 4 + j] = fixed(a[i * 3 + j]);
  for (std::size_t j = 0; j < 3; ++j) m[12 + j] = fixed(parts.translation[j]);
  m[15] = GeometryEngine::kOne;
  return m;
}

std::array<double, 4> slerp(const std::array<double, 4>& a, const std::array<double, 4>& b_in, double t) {
  Quat b = b_in;
  double cosine = a[0] * b[0] + a[1] * b[1] + a[2] * b[2] + a[3] * b[3];
  // The shorter arc: q and -q are the same rotation.
  if (cosine < 0) {
    cosine = -cosine;
    for (double& v : b) v = -v;
  }
  double wa, wb;
  if (cosine > 0.9995) {
    // Nearly the same: a straight line, made unit length below.
    wa = 1 - t;
    wb = t;
  } else {
    const double angle = std::acos(std::min(cosine, 1.0));
    const double s = std::sin(angle);
    wa = std::sin((1 - t) * angle) / s;
    wb = std::sin(t * angle) / s;
  }
  Quat q;
  for (std::size_t i = 0; i < 4; ++i) q[i] = wa * a[i] + wb * b[i];
  const double n = std::sqrt(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
  for (double& v : q) v /= n;
  return q;
}

double angle_between(const std::array<double, 4>& a, const std::array<double, 4>& b) {
  const double cosine = std::abs(a[0] * b[0] + a[1] * b[1] + a[2] * b[2] + a[3] * b[3]);
  return 2 * std::acos(std::min(cosine, 1.0));
}

bool within_limits(const Parts& a, const Parts& b) {
  if (angle_between(a.rotation, b.rotation) > kMostTurn) return false;
  // A mirror that comes or goes is a cut.
  if ((determinant(a.stretch) < 0) != (determinant(b.stretch) < 0)) return false;
  const Vec sa = sizes(a.stretch), sb = sizes(b.stretch);
  for (std::size_t i = 0; i < 3; ++i) {
    if (sa[i] < kGone && sb[i] < kGone) continue;
    if (sa[i] < kGone || sb[i] < kGone) return false;
    if (std::max(sa[i], sb[i]) / std::min(sa[i], sb[i]) > kMostScale) return false;
  }
  return true;
}

std::optional<double> screen_jump(const Matrix& position_a, const Matrix& projection_a, const Matrix& position_b,
                                  const Matrix& projection_b, const std::array<double, 3>& point) {
  // The point (x, y, z, 1) times the position matrix, then the projection.
  const auto place = [&](const Matrix& position, const Matrix& projection) {
    std::array<double, 4> p{};
    for (int k = 0; k < 4; ++k)
      p[static_cast<std::size_t>(k)] = at(position, 3, k) + point[0] * at(position, 0, k) + point[1] * at(position, 1, k) +
                                       point[2] * at(position, 2, k);
    std::array<double, 4> o{};
    for (int j = 0; j < 4; ++j)
      for (int k = 0; k < 4; ++k) o[static_cast<std::size_t>(j)] += p[static_cast<std::size_t>(k)] * at(projection, k, j);
    return o;
  };
  const std::array<double, 4> a = place(position_a, projection_a), b = place(position_b, projection_b);
  constexpr double kNear = 1.0 / 4096;
  if (a[3] < kNear || b[3] < kNear) return std::nullopt;
  // The screen is 2 across and 2 down.
  return std::max(std::abs(b[0] / b[3] - a[0] / a[3]), std::abs(b[1] / b[3] - a[1] / a[3])) / 2;
}

std::optional<Matrix> blend_position(const Matrix& a, const Matrix& b, double t) {
  if (a == b || t >= 1) return b;
  const std::optional<Parts> pa = decompose(a), pb = decompose(b);
  if (!pa || !pb || !within_limits(*pa, *pb)) return std::nullopt;
  if (t <= 0) return a;
  Parts p;
  for (std::size_t i = 0; i < 9; ++i) p.stretch[i] = pa->stretch[i] + (pb->stretch[i] - pa->stretch[i]) * t;
  for (std::size_t i = 0; i < 3; ++i) p.translation[i] = pa->translation[i] + (pb->translation[i] - pa->translation[i]) * t;
  p.rotation = slerp(pa->rotation, pb->rotation, t);
  return compose(p);
}

std::optional<Matrix> blend_projection(const Matrix& a, const Matrix& b, double t) {
  if (a == b || t >= 1) return b;
  if (perspective(a) != perspective(b)) return std::nullopt;
  if (t <= 0) return a;
  Matrix m{};
  for (std::size_t i = 0; i < 16; ++i)
    m[i] = static_cast<std::int32_t>(std::lround(a[i] + (static_cast<double>(b[i]) - a[i]) * t));
  return m;
}

Blended blend_scene(const std::vector<Group>& before, const std::vector<Group>& now, double t) {
  Blended result;
  result.clips.resize(now.size());
  std::vector<GroupKey> a, b;
  a.reserve(before.size());
  b.reserve(now.size());
  for (const Group& g : before) a.push_back(g.key);
  for (const Group& g : now) b.push_back(g.key);
  const std::vector<int> m = match_groups(before, now);
  for (std::size_t i = 0; i < now.size(); ++i) {
    if (m[i] < 0) continue;
    ++result.matched;
    const Group& ga = before[static_cast<std::size_t>(m[i])];
    const Group& gb = now[i];
    if (ga.position == gb.position && ga.projection == gb.projection) continue;
    ++result.changed;
    const std::optional<Matrix> position = blend_position(ga.position, gb.position, t);
    const std::optional<Matrix> projection = blend_projection(ga.projection, gb.projection, t);
    const std::array<double, 3> point = {gb.first[0] / kOne, gb.first[1] / kOne, gb.first[2] / kOne};
    const std::optional<double> jump = screen_jump(ga.position, ga.projection, gb.position, gb.projection, point);
    if (!position || !projection || (jump && *jump > kMostScreenJump)) {
      ++result.cuts;
      continue;
    }
    result.clips[i] = GeometryEngine::product(*position, *projection);
  }
  if (result.changed != 0 && static_cast<double>(result.cuts) > kMostCutShare * static_cast<double>(result.changed)) {
    result.camera_cut = true;
    for (auto& c : result.clips) c.reset();
  }
  return result;
}

Weights feedback_per_picture(double first, double second, double pictures) {
  if (pictures <= 1) return {first, second};
  Weights w;
  w.second = std::pow(std::clamp(second, 0.0, 1.0), 1 / pictures);
  w.first = second >= 1 ? first / pictures : first * (1 - w.second) / (1 - second);
  return w;
}

std::vector<int> match(const std::vector<GroupKey>& before, const std::vector<GroupKey>& now) {
  using Key = std::tuple<std::uint32_t, std::uint32_t, std::uint32_t, std::uint32_t>;
  const auto key = [](const GroupKey& k) { return Key{k.source, k.texture, k.attributes, k.vertices}; };
  std::map<Key, std::vector<int>> found;
  for (std::size_t i = 0; i < before.size(); ++i) found[key(before[i])].push_back(static_cast<int>(i));
  std::map<Key, std::size_t> used;
  std::vector<int> result(now.size(), -1);
  for (std::size_t i = 0; i < now.size(); ++i) {
    const Key k = key(now[i]);
    const auto it = found.find(k);
    if (it == found.end()) continue;
    std::size_t& n = used[k];
    if (n < it->second.size()) result[i] = it->second[n++];
  }
  return result;
}

std::vector<int> match_groups(const std::vector<Group>& before, const std::vector<Group>& now) {
  std::vector<GroupKey> a, b;
  a.reserve(before.size());
  b.reserve(now.size());
  for (const Group& g : before) a.push_back(g.key);
  for (const Group& g : now) b.push_back(g.key);
  std::vector<int> result = match(a, b);
  using Key = std::tuple<std::uint32_t, std::uint32_t, std::uint32_t, std::uint32_t>;
  const auto key = [](const GroupKey& k) { return Key{k.source, k.texture, k.attributes, k.vertices}; };
  std::map<Key, std::pair<std::vector<std::size_t>, std::vector<std::size_t>>> by_key;
  for (std::size_t i = 0; i < a.size(); ++i) by_key[key(a[i])].first.push_back(i);
  for (std::size_t j = 0; j < b.size(); ++j) by_key[key(b[j])].second.push_back(j);
  constexpr double kFar = 1e30;
  for (const auto& [k, lists] : by_key) {
    const std::vector<std::size_t>& was = lists.first;
    const std::vector<std::size_t>& is = lists.second;
    if (was.empty() || is.empty() || (was.size() == 1 && is.size() == 1)) continue;
    // How far each group of `now` is on the screen from each of `before`
    // (its first vertex through each one's matrices).
    std::vector<double> far(was.size() * is.size(), kFar);
    const auto at_far = [&](std::size_t i, std::size_t j) -> double& { return far[i * is.size() + j]; };
    std::vector<double> row_least(was.size(), kFar), column_least(is.size(), kFar);
    for (std::size_t i = 0; i < was.size(); ++i)
      for (std::size_t j = 0; j < is.size(); ++j) {
        const Group& ga = before[was[i]];
        const Group& gb = now[is[j]];
        const std::array<double, 3> point = {gb.first[0] / kOne, gb.first[1] / kOne, gb.first[2] / kOne};
        const std::optional<double> jump = screen_jump(ga.position, ga.projection, gb.position, gb.projection, point);
        if (!jump) continue;
        at_far(i, j) = *jump;
        row_least[i] = std::min(row_least[i], *jump);
        column_least[j] = std::min(column_least[j], *jump);
      }
    const auto nearest = [&](std::size_t i, std::size_t j) {
      const double f = at_far(i, j);
      return f < kFar && f <= row_least[i] + kSameJump && f <= column_least[j] + kSameJump;
    };
    // In the same order, each the nearest to the other: as matched.
    if (was.size() == is.size()) {
      bool in_order = true;
      for (std::size_t n = 0; n < is.size() && in_order; ++n) in_order = nearest(n, n);
      if (in_order) continue;
    }
    // Else each with the one it is nearest to, where that one is nearest to
    // it too; the nearest first, then in order. The others are new.
    for (std::size_t j : is) result[j] = -1;
    struct Pair {
      double far;
      std::size_t apart, i, j;
    };
    std::vector<Pair> pairs;
    for (std::size_t i = 0; i < was.size(); ++i)
      for (std::size_t j = 0; j < is.size(); ++j)
        if (nearest(i, j)) pairs.push_back(Pair{at_far(i, j), i > j ? i - j : j - i, i, j});
    std::sort(pairs.begin(), pairs.end(),
              [](const Pair& x, const Pair& y) { return x.far != y.far ? x.far < y.far : x.apart < y.apart; });
    std::vector<bool> taken(was.size(), false);
    for (const Pair& p : pairs) {
      if (taken[p.i] || result[is[p.j]] >= 0) continue;
      taken[p.i] = true;
      result[is[p.j]] = static_cast<int>(was[p.i]);
    }
  }
  return result;
}

}  // namespace bd::nds::scene_blend
