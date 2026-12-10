// The widescreen's shape: the wide picture's width to its height (the DS's
// 192 lines), 16:9 or 16:10. The DS's own 4:3 is no widescreen. Every
// widened size and test is made from this one value:
// - the picture's width at a scale (picture_width()), the DS's 256 columns
//   in its middle, pixel for pixel as at 4:3;
// - a side's width in whole DS pixels (side_columns()), by which the
//   widescreen HUD moves its elements (nds::WideHud);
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

  // The wide picture's width to the DS's 256 columns, times / over in
  // lowest terms: 4/3 at 16:9, 6/5 at 16:10, 1 without widescreen.
  constexpr std::int64_t view_times() const { return wide() ? 3 * across / gcd(3 * across, 4 * down) : 1; }
  constexpr std::int64_t view_over() const { return wide() ? 4 * down / gcd(3 * across, 4 * down) : 1; }
  // The box test's and the cut's view: an eighth further than the
  // picture's (9/8 of it): 3/2 at 16:9, 27/20 at 16:10. A picture is a
  // whole number of pixels, up to a little wider than the exact width.
  constexpr std::int64_t box_times() const {
    return 9 * view_times() / std::gcd(9 * view_times(), 8 * view_over());
  }
  constexpr std::int64_t box_over() const { return 8 * view_over() / std::gcd(9 * view_times(), 8 * view_over()); }
  // The screen's width in DS pixels: 341 1/3 at 16:9, 307.2 at 16:10.
  constexpr double ds_width() const {
    return 256.0 * static_cast<double>(view_times()) / static_cast<double>(view_over());
  }
  // How many pixels across a picture `scale` times the DS's is: the exact
  // width rounded up to an even number, so that the DS's 256 * scale
  // columns are in its middle with whole sides (16:9: 342 at 1x, 1366 at
  // 4x; 16:10: 308 at 1x, 1230 at 4x); 256 times it without widescreen.
  constexpr int picture_width(int scale) const {
    if (!wide()) return 256 * scale;
    const std::int64_t half = std::int64_t{128} * scale * view_times();
    return static_cast<int>(2 * ((half + view_over() - 1) / view_over()));
  }
  // A side of the picture at `scale`, in whole DS pixels (rounded down):
  // 16:9, 43 at 1x and 2x, 42 at 3x and 4x; 16:10, 26 at 1x and 2x, 25 at
  // 3x and 4x; 0 without widescreen.
  constexpr int side_columns(int scale) const {
    scale = scale < 1 ? 1 : scale;
    return (picture_width(scale) - 256 * scale) / (2 * scale);
  }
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
