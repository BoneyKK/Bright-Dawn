#include "assets/skeletal_animation.h"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <utility>

#include "assets/nitro_file.h"

namespace bd::assets {
namespace {

// Movements and turns kept for the animations of a file together: far more
// than a DS animation has, little enough for memory.
constexpr std::size_t kMostKept = 1000000;

Error corrupt(const std::string& what) { return Error{ErrorCode::Corrupt, "animation: " + what}; }

// The rotation with these two columns; the third is square to both.
Rotation from_columns(const Vector3& a, const Vector3& b) {
  const Vector3 c = {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]};
  return {a[0], b[0], c[0], a[1], b[1], c[1], a[2], b[2], c[2]};
}

// Bits of a track: what it leaves out, and which curves are one number.
constexpr unsigned kNothing = 1u << 0;
// Translation, rotation and scale each have a bit for "none at all" (no
// movement, no turn, a scale of one) and the next for "as the model has it";
// the documentation only knows that either leaves the curves out.
constexpr unsigned kNoTranslation = 1u << 1, kRestTranslation = 1u << 2, kConstantTranslation = 1u << 3;
constexpr unsigned kNoRotation = 1u << 6, kRestRotation = 1u << 7, kConstantRotation = 1u << 8;
constexpr unsigned kNoScale = 1u << 9, kRestScale = 1u << 10, kConstantScale = 1u << 11;

// Which samples of a curve make its value in a frame: the two around it, and
// how far it is from the first.
struct Between {
  std::uint32_t first = 0, second = 0;
  double part = 0;
};
struct Curve {
  std::uint64_t samples = 0;  // Where they are.
  bool narrow = false;        // 16 bits a number, not 32.
  bool keys = false;          // The variant's, with keys.
  std::vector<Between> frames;
};

class AnimationReader {
 public:
  AnimationReader(ByteSpan file, std::size_t start, std::string name, std::size_t& kept)
      : r_(file), start_(start), kept_(kept) {
    animation_.name = std::move(name);
  }
  Status read();
  SkeletalAnimation take() { return std::move(animation_); }

 private:
  Status read_track(std::uint64_t at, NodeMotion& motion);
  // Three curves of numbers, for the axes. `stride`: numbers a sample has, of
  // which the first is used (a scale is followed by one over it, except in
  // the curves with keys).
  Status read_axes(std::uint64_t& at, unsigned constant, unsigned stride, std::vector<Vector3>& out);
  Status read_rotation(std::uint64_t& at, bool constant, std::vector<Rotation>& out);
  // A curve's two words: how its samples lie, and where. `width`: the bytes
  // of a sample's number, where the words do not say it (0).
  Result<Curve> read_curve(std::uint64_t at, unsigned width);
  Status read_keys(std::uint64_t at, Curve& curve);
  Rotation rotation(unsigned number);
  Rotation packed_rotation(unsigned number);
  bool keep(std::size_t count) { return (kept_ += count) <= kMostKept; }

  CheckedReader r_;
  std::size_t start_;
  std::size_t& kept_;
  std::uint64_t pivots_ = 0, bases_ = 0;
  bool packed_ = false;  // The game's own variant.
  SkeletalAnimation animation_;
};

Status AnimationReader::read() {
  packed_ = r_.tag(start_, std::string_view("J\1AC", 4));
  if (!packed_ && !r_.tag(start_, std::string_view("J\0AC", 4))) return corrupt("not of a kind this reads");
  animation_.frames = r_.u16(start_ + 4);
  const unsigned tracks = r_.u16(start_ + 6);
  pivots_ = start_ + std::uint64_t{r_.u32(start_ + 12)};
  bases_ = start_ + std::uint64_t{r_.u32(start_ + 16)};
  if (r_.failed() || !r_.has(start_ + 20, std::uint64_t{tracks} * 2)) return corrupt("its header runs past the end");
  if (animation_.frames == 0) return corrupt("it has no frames");
  // Models have at most 255 nodes.
  if (tracks > 255) return corrupt("more nodes than a model has");
  animation_.nodes.resize(tracks);
  for (unsigned i = 0; i < tracks; ++i) {
    animation_.nodes[i].node = static_cast<int>(i);
    if (auto s = read_track(start_ + std::uint64_t{r_.u16(start_ + 20 + i * 2)}, animation_.nodes[i]); !s) return s;
  }
  return {};
}

Status AnimationReader::read_track(std::uint64_t at, NodeMotion& motion) {
  const unsigned flags = r_.u16(at);
  at += 4;
  if ((flags & kNothing) != 0) {
    motion.translation = {{0, 0, 0}};
    motion.rotation = {{1, 0, 0, 0, 1, 0, 0, 0, 1}};
    motion.scale = {{1, 1, 1}};
    return r_.failed() ? Status(corrupt("a track lies past the end")) : Status();
  }
  if ((flags & kNoTranslation) != 0) motion.translation = {{0, 0, 0}};
  else if ((flags & kRestTranslation) == 0)
    if (auto s = read_axes(at, flags / kConstantTranslation & 7, 1, motion.translation); !s) return s;
  if ((flags & kNoRotation) != 0) motion.rotation = {{1, 0, 0, 0, 1, 0, 0, 0, 1}};
  else if ((flags & kRestRotation) == 0)
    if (auto s = read_rotation(at, (flags & kConstantRotation) != 0, motion.rotation); !s) return s;
  if ((flags & kNoScale) != 0) motion.scale = {{1, 1, 1}};
  else if ((flags & kRestScale) == 0)
    if (auto s = read_axes(at, flags / kConstantScale & 7, 2, motion.scale); !s) return s;
  return r_.failed() ? Status(corrupt("a track lies past the end")) : Status();
}

Result<Curve> AnimationReader::read_curve(std::uint64_t at, unsigned width) {
  const std::uint32_t word = r_.u32(at);
  const unsigned frames = animation_.frames, step = 1u << (word >> 30);
  std::uint32_t start = word & 0xFFFF, end = (word >> 16) & 0xFFF;
  Curve curve;
  curve.samples = start_ + std::uint64_t{r_.u32(at + 4)};
  curve.narrow = width == 2 || (word >> 28 & 3) != 0;
  if (r_.failed()) return corrupt("a track lies past the end");
  if (packed_ && step == 8) {
    if (auto s = read_keys(curve.samples, curve); !s) return s.error();
    return curve;
  }
  // Samples lie `step` frames apart from the start to the end; where the
  // animation goes on after that, every further frame has its own. (The game
  // only has step 1 up to the last frame; the rest is from the
  // documentation.)
  end = std::max(end, start);
  std::uint32_t last = (end - start) / step;
  if (end < frames) last += frames - 1 - end;
  else if (last > 0 && (end - start) % step == 0) --last;
  curve.frames.resize(frames);
  for (unsigned frame = 0; frame < frames; ++frame) {
    Between& b = curve.frames[frame];
    if (frame >= end) {
      b.first = b.second = (end - start) / step + (frame - end);
    } else if (frame > start) {
      b.first = (frame - start) / step;
      b.second = b.first + 1;
      b.part = static_cast<double>((frame - start) % step) / step;
    }
    b.first = std::min(b.first, last);
    b.second = std::min(b.second, last);
  }
  return curve;
}

// The variant's curves with keys: their count, the frame of each, the sample
// of each, then the samples. A key with bit 15 set has a sample for every
// frame up to the next key; the frames after others are mixed from the two.
// The last key holds to the end.
Status AnimationReader::read_keys(std::uint64_t at, Curve& curve) {
  const unsigned count = r_.u16(at);
  if (count == 0 || count > animation_.frames || !r_.has(at + 2, std::uint64_t{count} * 4))
    return corrupt("a curve with a wrong number of keys");
  const auto frame_of = [&](unsigned key) { return unsigned{r_.u16(at + 2 + key * 2)}; };
  const auto sample_of = [&](unsigned key) { return unsigned{r_.u16(at + 2 + (count + key) * 2)}; };
  curve.keys = true;
  curve.samples = at + 2 + std::uint64_t{count} * 4;
  // Numbers start at a multiple of their size, counted from the animation.
  if (!curve.narrow) curve.samples += (4 - (curve.samples - start_) % 4) % 4;
  const unsigned last = sample_of(count - 1) & 0x7FFF;
  curve.frames.assign(animation_.frames, {last, last, 0});
  for (unsigned key = 0; key + 1 < count; ++key) {
    const unsigned from = frame_of(key), to = frame_of(key + 1), sample = sample_of(key) & 0x7FFF;
    if (to <= from || to >= animation_.frames) return corrupt("a curve whose keys are out of order");
    const bool each = (sample_of(key) & 0x8000) != 0;
    for (unsigned frame = from; frame < to; ++frame) {
      if (each) curve.frames[frame] = {sample + frame - from, sample + frame - from, 0};
      else curve.frames[frame] = {sample, sample_of(key + 1) & 0x7FFFu, static_cast<double>(frame - from) / (to - from)};
    }
  }
  return {};
}

Status AnimationReader::read_axes(std::uint64_t& at, unsigned constant, unsigned stride, std::vector<Vector3>& out) {
  const std::size_t count = constant == 7 ? 1 : animation_.frames;
  if (!keep(count)) return corrupt("more of them than fit");
  out.assign(count, {0, 0, 0});
  for (unsigned axis = 0; axis < 3; ++axis) {
    if ((constant >> axis & 1) != 0) {
      const double value = r_.fixed32(at);
      at += stride * 4;
      for (Vector3& v : out) v[axis] = value;
      continue;
    }
    auto curve = read_curve(at, 0);
    if (!curve) return curve.error();
    at += 8;
    const Curve& c = curve.value();
    const std::uint64_t numbers = c.keys ? 1 : stride;
    const auto sample = [&](std::uint64_t i) {
      return c.narrow ? r_.fixed16(c.samples + i * numbers * 2) : r_.fixed32(c.samples + i * numbers * 4);
    };
    for (unsigned frame = 0; frame < animation_.frames; ++frame) {
      const Between& b = c.frames[frame];
      const double first = sample(b.first);
      out[frame][axis] = b.part == 0 ? first : first + (sample(b.second) - first) * b.part;
      if (r_.failed()) return corrupt("a curve runs past the end");
    }
  }
  return {};
}

// Part of the way from one rotation to another: the matrices mixed, and its
// columns made square and of length 1 again.
Rotation between(const Rotation& from, const Rotation& to, double part) {
  Rotation m;
  for (std::size_t i = 0; i < 9; ++i) m[i] = from[i] + (to[i] - from[i]) * part;
  Vector3 a = {m[0], m[3], m[6]}, b = {m[1], m[4], m[7]};
  const auto shorten = [](Vector3& v) {
    const double length = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
    if (length < 1e-6) return false;
    for (double& x : v) x /= length;
    return true;
  };
  if (!shorten(a)) return from;
  const double along = a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
  for (std::size_t i = 0; i < 3; ++i) b[i] -= a[i] * along;
  if (!shorten(b)) return from;
  return from_columns(a, b);
}

Status AnimationReader::read_rotation(std::uint64_t& at, bool constant, std::vector<Rotation>& out) {
  const std::size_t count = constant ? 1 : animation_.frames;
  if (!keep(count)) return corrupt("more of them than fit");
  if (constant) {
    out = {rotation(r_.u16(at))};
    at += 4;
    return {};
  }
  auto curve = read_curve(at, 2);
  if (!curve) return curve.error();
  at += 8;
  const Curve& c = curve.value();
  out.reserve(count);
  for (const Between& b : c.frames) {
    Rotation m = rotation(r_.u16(c.samples + std::uint64_t{b.first} * 2));
    if (b.part != 0) m = between(m, rotation(r_.u16(c.samples + std::uint64_t{b.second} * 2)), b.part);
    if (r_.failed()) return corrupt("a curve runs past the end");
    out.push_back(m);
  }
  return {};
}

// Rotations are kept once each, in two lists: those about an axis (bit 15),
// and others, as two columns of the matrix in five numbers.
Rotation AnimationReader::rotation(unsigned number) {
  if (packed_) return packed_rotation(number);
  const std::uint64_t index = number & 0x7FFF;
  if ((number & 0x8000) != 0) {
    const std::uint64_t at = pivots_ + index * 6;
    const unsigned flags = r_.u16(at);
    return pivot_rotation(flags & 15, (flags & 0x10) != 0, (flags & 0x20) != 0, (flags & 0x40) != 0, r_.fixed16(at + 2),
                          r_.fixed16(at + 4));
  }
  // Thirteen bits each, the sixth from the three bits left over in each of
  // the five.
  const std::uint64_t at = bases_ + index * 10;
  double z[6];
  unsigned rest = 0;
  const auto thirteen = [](unsigned v) { return (static_cast<int>(v & 0x1FFF) - ((v & 0x1000) != 0 ? 0x2000 : 0)) / 4096.0; };
  for (unsigned i = 0; i < 5; ++i) {
    const unsigned word = r_.u16(at + (i + 4) % 5 * 2);
    z[i] = thirteen(word >> 3);
    rest = rest << 3 | (word & 7);
  }
  z[5] = thirteen(rest);
  return from_columns({z[1], z[2], z[3]}, {z[4], z[0], z[5]});
}

// The variant's: either about an axis, all in the 16 bits (where the one is
// and its sign, and an angle of 2048 to the turn), or the number of three
// angles about X, Y and Z, 16384 to the turn, in a list.
Rotation AnimationReader::packed_rotation(unsigned number) {
  constexpr double kTurn = 2 * std::numbers::pi;
  constexpr unsigned kFirstPivot = 14;
  const unsigned kind = number >> 11;
  if (kind >= kFirstPivot) {
    const unsigned form = (kind - kFirstPivot) / 2;
    const bool negative = (kind & 1) != 0;
    const double angle = (number & 0x7FF) * kTurn / 2048;
    // The other two columns keep it a turn, not a mirror.
    const bool odd = form % 2 != 0;
    return pivot_rotation(form, negative, negative == odd, negative != odd, std::cos(angle), std::sin(angle));
  }
  const std::uint64_t at = bases_ + std::uint64_t{number} * 6;
  double s[3], c[3];
  for (unsigned i = 0; i < 3; ++i) {
    const double angle = r_.u16(at + i * 2) * kTurn / 16384;
    s[i] = std::sin(angle);
    c[i] = std::cos(angle);
  }
  // First about X, then Y, then Z.
  return from_columns({c[1] * c[2], c[1] * s[2], -s[1]},
                      {s[0] * s[1] * c[2] - c[0] * s[2], s[0] * s[1] * s[2] + c[0] * c[2], s[0] * c[1]});
}

}  // namespace

Result<std::vector<SkeletalAnimation>> read_skeletal_animations(ByteSpan file) {
  auto blocks = nitro_blocks(file, "JNT0");
  if (!blocks) return corrupt(blocks.error().message);
  std::vector<SkeletalAnimation> animations;
  std::size_t kept = 0;
  for (const std::size_t block : blocks.value()) {
    auto list = read_named_list(file, block + 8, 4);
    if (!list) return corrupt(list.error().message);
    CheckedReader r(file);
    for (const NamedEntry& entry : list.value()) {
      AnimationReader reader(file, block + std::size_t{r.u32(entry.at)}, entry.name, kept);
      if (auto status = reader.read(); !status)
        return Error{status.error().code, status.error().message + " (in " + entry.name + ")"};
      animations.push_back(reader.take());
    }
  }
  return animations;
}

}  // namespace bd::assets
