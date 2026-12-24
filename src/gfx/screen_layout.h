// Where the DS's two screens go in a window, and where a point of the window
// falls on the touch screen.
//
// The screens are 256 by 192 pixels each. They are shown one above the other
// (as on the console) or side by side, with an optional gap between them in
// DS pixels, which is scaled with the screens, or the touch screen alone.
// Either screen can be put first. What is shown is centred in the window
// and scaled:
// - by whole numbers (every DS pixel the same size on screen), the largest
//   that fits; when not even one fits, as by Fit;
// - or to fill as much of the window as the screens' shape allows (Fit).
//
// With the graphics hardware's widescreen (app/hardware_3d.h), one screen,
// the one with the 3D scene, is wider (LayoutOptions::wide_width DS pixels
// across: 342 at 16:9, 308 at 16:10), its 256 columns in the middle; the other stays 4:3, and in a
// stack it is centred over or under the wide one. Both are wide where the
// 3D goes to each in turn and each shows it (the title).
//
// Nothing here knows about a window system: sizes are in window pixels.
#pragma once

#include <optional>
#include <vector>

namespace bd::gfx {

inline constexpr int kScreenWidth = 256, kScreenHeight = 192;

// BottomOnly: the touch screen alone; the top screen is not shown (its
// rectangle has no area), and the gap and which is first do not matter.
enum class Arrangement { Stacked, SideBySide, BottomOnly };
enum class Scaling { WholeNumbers, Fit };

struct LayoutOptions {
  Arrangement arrangement = Arrangement::Stacked;
  Scaling scaling = Scaling::WholeNumbers;
  int gap = 0;                // DS pixels between the screens; 0 or more.
  bool bottom_first = false;  // The touch screen above (or left of) the other.
  int wide_screen = -1;       // The screen shown wide: 0 the top, 1 the touch screen, 2 both, -1 neither.
  // A wide screen's width in DS pixels, at the DS's 192 lines
  // (nds::WideAspect::ds_width(): 342 at 16:9, 308 at 16:10).
  double wide_width = kScreenWidth;
};

struct Rect {
  double x = 0, y = 0, w = 0, h = 0;
};

struct ScreenLayout {
  Rect top, bottom;  // The console's top screen and its touch screen.
  double scale = 0;  // Window pixels per DS pixel.
  // Whether each is wide (wide_width across, the DS's screen in the middle).
  bool top_wide = false, bottom_wide = false;
  double wide_width = kScreenWidth;  // LayoutOptions::wide_width.

};

struct Point {
  int x = 0, y = 0;
};

// The screens' places in a window of `width` by `height` pixels. A window
// with no area gets screens with no area.
ScreenLayout lay_out(int width, int height, const LayoutOptions& options);

// The window size that shows the screens at `scale` (1 or more) with no
// border.
Point window_size(int scale, const LayoutOptions& options);

// How a screen's pixels are scaled to the window.
enum class ScreenFilter {
  // Each DS pixel a sharp block, with the boundary between two blocks mixed
  // over one window pixel where it falls inside one: no block wider than
  // another, and no blur. The screen's picture (the console's, or the
  // graphics hardware's at N times the resolution) is enlarged without
  // smoothing to a whole multiple of itself (enlarge_factor), then smoothed
  // (bilinear) to the window. At whole-number sizes it is the same as Sharp.
  SharpSmoothEdges,
  Smooth,  // Bilinear from the screen's own pixels: soft throughout.
  Sharp,   // Nearest: each DS pixel a block, some a pixel wider at sizes that are not whole numbers
           // (as melonDS shows the screens with its filter off).
};

// The whole multiple of the screen's size to enlarge it to before
// smoothing it to `scale` window pixels per DS pixel: the smallest that is
// at least the scale, so that the smoothing only ever shrinks, by less than
// half; 1 when the scale is below 1. No larger than a texture of
// `largest_texture` pixels across allows (and never below 1).
int prescale_factor(double scale, int largest_texture);

// The pixels per DS pixel a screen's picture, made at `made_at` pixels per
// DS pixel (1 for the console's own picture, N for the graphics hardware's
// at N times the resolution), is enlarged to without smoothing before the
// window shows it at `scale` window pixels per DS pixel with `filter`
// (smoothed but for Sharp). `made_at` when it is not enlarged.
int enlarge_factor(ScreenFilter filter, double scale, int largest_texture, int made_at);

// Whether `filter` shows every pixel of the DS's screen at `at` (the place of
// its 256 columns, `scale` window pixels per DS pixel) as a plain block of
// window pixels, when the screen's picture is made at `made_at` pixels per
// DS pixel: then a picture of the DS's size, shown without smoothing, is the
// same. So it is at whole-number scales on whole window pixels: no window
// pixel lies on two of the DS's. For a filter that smooths, the picture
// must also have, once enlarged (enlarge_factor), as many pixels as the
// window shows, or the smoothing would mix neighbours.
bool shows_blocks(ScreenFilter filter, double scale, const Rect& at, int largest_texture, int made_at);

// The rim light beside a picture of the DS's size on a wide screen (one
// that cannot be widened: a 4:3 picture in the wide place), as a video
// site's ambient light: a little of the picture's colour near each edge,
// blurred far past any detail (the caller samples a picture a few texels
// across), spilt onto the black and fading out to the screen's edge. Each
// side is kRimStrips quads from the picture's edge (inner) to the screen's
// (outer); u the picture's edge (0 at the left, 1 at the right), v down
// it; `light` what the colour is multiplied by: kRimNearLight at the
// picture, then down as the square of what is left of the side, to 0.
// Nothing where the picture fills the screen.
struct RimCorner {
  double x = 0, y = 0, u = 0, v = 0, light = 0;
};
struct RimSide {
  RimCorner inner_top, inner_bottom, outer_top, outer_bottom;
};
inline constexpr int kRimStrips = 8;
inline constexpr double kRimNearLight = 0.55;
double rim_fade(double past);  // The light at `past` (0 at the picture to 1 at the screen's edge).
std::vector<RimSide> rim_light(const Rect& screen, const Rect& picture);

// A place on a wide touch screen where the picture shows something moved
// across (the widescreen HUD, nds::HudPlan::touches): x0 up to x1 and y0
// up to y1 in DS pixels from the DS screen's left edge (less than 0 at the
// left side); a touch there is at x - dx on the DS's screen.
struct TouchMove {
  int x0 = 0, y0 = 0, x1 = 0, y1 = 0, dx = 0;
};

// The touch screen pixel (0-255 across, 0-191 down) under a point of the
// window, or nothing when the point is not on the touch screen. On a wide
// touch screen, its 256 columns in the middle are the DS's, and a place in
// `moves` is the DS's where its element came from.
std::optional<Point> touch_point(const ScreenLayout& layout, double x, double y,
                                 const std::vector<TouchMove>& moves = {});
// A touch at x, y on a wide touch screen (DS pixels, x from the DS screen's
// left edge): on the DS's screen, through `moves`; nothing at the sides
// where nothing was moved.
std::optional<Point> wide_touch(double x, double y, const std::vector<TouchMove>& moves);

}  // namespace bd::gfx
