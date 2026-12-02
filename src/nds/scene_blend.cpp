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

}  // namespace

std::optional<Parts> decompose(const Matrix& m) {
  // No perspective: column 3 is 0, 0, 0, 1.
  if (std::abs(at(m, 0, 3)) > kShearSlack || std::abs(at(m, 1, 3)) > kShearSlack || std::abs(at(m, 2, 3)) > kShearSlack ||
      std::abs(at(m, 3, 3) - 1) > kShearSlack)
    return std::nullopt;
  std::array<Vec, 3> axes;
  Parts parts;
  for (int i = 0; i < 3; ++i) {
    axes[static_cast<std::size_t>(i)] = {at(m, i, 0), at(m, i, 1), at(m, i, 2)};
    const double l = length(axes[static_cast<std::size_t>(i)]);
    if (l < 1.0 / kOne) return std::nullopt;
    parts.scale[static_cast<std::size_t>(i)] = l;
    for (double& v : axes[static_cast<std::size_t>(i)]) v /= l;
  }
  for (int i = 0; i < 3; ++i)
    for (int j = i + 1; j < 3; ++j)
      if (std::abs(dot(axes[static_cast<std::size_t>(i)], axes[static_cast<std::size_t>(j)])) > kShearSlack)
        return std::nullopt;
  // A mirror: the first axis's scale made negative, so that the rest is a
  // rotation.
  const Vec& a = axes[0];
  const Vec& b = axes[1];
  const Vec& c = axes[2];
  const double determinant = a[0] * (b[1] * c[2] - b[2] * c[1]) - a[1] * (b[0] * c[2] - b[2] * c[0]) +
                             a[2] * (b[0] * c[1] - b[1] * c[0]);
  if (determinant < 0) {
    parts.scale[0] = -parts.scale[0];
    for (double& v : axes[0]) v = -v;
  }
  parts.rotation = quaternion(axes);
  parts.translation = {at(m, 3, 0), at(m, 3, 1), at(m, 3, 2)};
  return parts;
}

Matrix compose(const Parts& parts) {
  const std::array<Vec, 3> r = rotation_matrix(parts.rotation);
  Matrix m{};
  for (std::size_t i = 0; i < 3; ++i) {
    for (std::size_t j = 0; j < 3; ++j) m[i * 4 + j] = fixed(r[i][j] * parts.scale[i]);
    m[i * 4 + 3] = 0;
  }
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
  for (std::size_t i = 0; i < 3; ++i) {
    // A mirror that comes or goes is a cut.
    if ((a.scale[i] < 0) != (b.scale[i] < 0)) return false;
    const double ratio = std::abs(a.scale[i]) > std::abs(b.scale[i]) ? a.scale[i] / b.scale[i] : b.scale[i] / a.scale[i];
    if (ratio > kMostScale) return false;
  }
  const Vec d = {b.translation[0] - a.translation[0], b.translation[1] - a.translation[1],
                 b.translation[2] - a.translation[2]};
  const double distance = std::max(length(a.translation), length(b.translation));
  return length(d) <= kMostMoveShare * distance + kMoveFloor;
}

std::optional<Matrix> blend_position(const Matrix& a, const Matrix& b, double t) {
  if (a == b || t >= 1) return b;
  const std::optional<Parts> pa = decompose(a), pb = decompose(b);
  if (!pa || !pb || !within_limits(*pa, *pb)) return std::nullopt;
  if (t <= 0) return a;
  Parts p;
  for (std::size_t i = 0; i < 3; ++i) {
    p.scale[i] = pa->scale[i] + (pb->scale[i] - pa->scale[i]) * t;
    p.translation[i] = pa->translation[i] + (pb->translation[i] - pa->translation[i]) * t;
  }
  p.rotation = slerp(pa->rotation, pb->rotation, t);
  return compose(p);
}

std::optional<Matrix> blend_projection(const Matrix& a, const Matrix& b, double t) {
  if (a == b || t >= 1) return b;
  std::int64_t largest = 1;
  for (std::size_t i = 0; i < 16; ++i) largest = std::max<std::int64_t>({largest, std::abs(std::int64_t{a[i]}), std::abs(std::int64_t{b[i]})});
  Matrix m{};
  for (std::size_t i = 0; i < 16; ++i) {
    const double change = static_cast<double>(b[i]) - static_cast<double>(a[i]);
    if (std::abs(change) > kMostProjectionChange * static_cast<double>(largest)) return std::nullopt;
    m[i] = static_cast<std::int32_t>(std::lround(a[i] + change * std::clamp(t, 0.0, 1.0)));
  }
  return m;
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

}  // namespace bd::nds::scene_blend
