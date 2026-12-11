// The widescreen's shape: 16:9 or 16:10 of the DS's 192 lines, made a whole
// number of DS pixels at each side, so that what the widescreen HUD moves
// from a screen edge reaches the wide picture's edge exactly at every
// scale: 43 at 16:9 (342 across, for 341 1/3), 26 at 16:10 (308, for
// 307.2), about a quarter of a percent wider than the exact shape. The
// DS's own 4:3 is no widescreen. Every widened size and test is made from
// this one value:
// - a side's width in DS pixels (side_columns()), by which the widescreen
//   HUD moves its elements (nds::WideHud);
// - the picture's width at a scale (picture_width()), the DS's 256 columns
//   in its middle, pixel for pixel as at 4:3, a side side_columns() times
//   the scale;
// - the wide frame's view (view_times() / view_over() of w: the picture's
//   edge) and the box test's and the cut's view, an eighth further
//   (box_times() / box_over() of w; GeometryEngine::set_wide);
// - the screen's width in DS pixels in the window (ds_width(),
//   gfx::LayoutOptions::wide_width).
#pragma once

#include <cstdint>
#include <numeric>
#include <string_view>

namespace bd::nds {

struct WideAspect {
  int across = 4, down = 3;

  constexpr bool wide() const { return across * 3 > down * 4; }
  constexpr bool operator==(const WideAspect& o) const { return across == o.across && down == o.down; }
  constexpr bool operator!=(const WideAspect& o) const { return !(*this == o); }

  // A side in whole DS pixels: the exact side (16:9, 42 2/3; 16:10, 25.6)
  // rounded up, 43 and 26; 0 without widescreen. The same at every scale
  // (the parameter is for the callers that pass one).
  constexpr int side_columns(int = 1) const {
    if (!wide()) return 0;
    const std::int64_t num = std::int64_t{128} * (3 * across - 4 * down), den = std::int64_t{4} * down;
    return static_cast<int>((num + den - 1) / den);
  }
  // The wide picture's width to the DS's 256 columns, times / over in
  // lowest terms: 171/128 at 16:9 (342 / 256), 77/64 at 16:10 (308 / 256),
  // 1 without widescreen.
  constexpr std::int64_t view_times() const { return (256 + 2 * side_columns()) / gcd(256 + 2 * side_columns(), 256); }
  constexpr std::int64_t view_over() const { return 256 / gcd(256 + 2 * side_columns(), 256); }
  // The box test's and the cut's view: an eighth further than the
  // picture's (9/8 of it): 1539/1024 at 16:9, 693/512 at 16:10.
  constexpr std::int64_t box_times() const {
    return 9 * view_times() / std::gcd(9 * view_times(), 8 * view_over());
  }
  constexpr std::int64_t box_over() const { return 8 * view_over() / std::gcd(9 * view_times(), 8 * view_over()); }
  // The screen's width in DS pixels: 342 at 16:9, 308 at 16:10, 256
  // without widescreen.
  constexpr double ds_width() const { return 256.0 + 2.0 * side_columns(); }
  // How many pixels across a picture `scale` times the DS's is: the DS's
  // 256 * scale columns in its middle and a side of side_columns() * scale
  // (16:9: 342 at 1x, 1368 at 4x; 16:10: 308 at 1x, 1232 at 4x).
  constexpr int picture_width(int scale) const { return (256 + 2 * side_columns()) * (scale < 1 ? 1 : scale); }
  // As the settings and the command line write it: "off", "16:9", "16:10".
  constexpr std::string_view name() const {
    if (!wide()) return "off";
    return across == 16 && down == 9 ? "16:9" : across == 16 && down == 10 ? "16:10" : "other";
  }

 private:
  static constexpr std::int64_t gcd(std::int64_t a, std::int64_t b) { return std::gcd(a, b); }
};

inline constexpr WideAspect kNotWide{4, 3};
inline constexpr WideAspect kWide16x9{16, 9};
inline constexpr WideAspect kWide16x10{16, 10};

// "off", "16:9" or "16:10" as one of those; anything else, kNotWide.
constexpr WideAspect wide_aspect_named(std::string_view name) {
  if (name == kWide16x9.name()) return kWide16x9;
  if (name == kWide16x10.name()) return kWide16x10;
  return kNotWide;
}

}  // namespace bd::nds
