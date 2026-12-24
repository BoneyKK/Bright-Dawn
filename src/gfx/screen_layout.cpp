#include "gfx/screen_layout.h"

#include <algorithm>
#include <cmath>

namespace bd::gfx {

namespace {

struct Size {
  double x = 0, y = 0;
};

// A screen's width at `scale`: a wide one's as wide_width * scale, which is
// exact where it is whole.
double screen_width(const LayoutOptions& options, bool wide, double scale) {
  return wide ? std::max<double>(options.wide_width, kScreenWidth) * scale : kScreenWidth * scale;
}
bool top_is_wide(const LayoutOptions& options) { return options.wide_screen == 0 || options.wide_screen == 2; }
bool bottom_is_wide(const LayoutOptions& options) { return options.wide_screen == 1 || options.wide_screen == 2; }
double top_width(const LayoutOptions& options, double scale) { return screen_width(options, top_is_wide(options), scale); }
double bottom_width(const LayoutOptions& options, double scale) {
  return screen_width(options, bottom_is_wide(options), scale);
}

// The pair's size at `scale` (1: in DS pixels).
Size unscaled_size(const LayoutOptions& options, double scale = 1) {
  const double gap = std::max(options.gap, 0) * scale, height = kScreenHeight * scale;
  const double top = top_width(options, scale), bottom = bottom_width(options, scale);
  if (options.arrangement == Arrangement::BottomOnly) return {bottom, height};
  if (options.arrangement == Arrangement::Stacked) return {std::max(top, bottom), 2 * height + gap};
  return {top + bottom + gap, height};
}

}  // namespace

ScreenLayout lay_out(int width, int height, const LayoutOptions& options) {
  ScreenLayout layout;
  if (width <= 0 || height <= 0) return layout;
  const Size size = unscaled_size(options);
  const double fit = std::min(static_cast<double>(width) / size.x, static_cast<double>(height) / size.y);
  double scale = fit;
  if (options.scaling == Scaling::WholeNumbers) {
    // Up to half a pixel short of a whole number counts as it, each way (a
    // window a pixel smaller than window_size gives, as a window system can
    // make it).
    const double whole = std::floor(std::min((width + 0.5) / size.x, (height + 0.5) / size.y));
    if (whole >= 1) scale = whole;
  }
  layout.scale = scale;
  layout.top_wide = top_is_wide(options) && options.arrangement != Arrangement::BottomOnly;
  layout.bottom_wide = bottom_is_wide(options);
  layout.wide_width = std::max<double>(options.wide_width, kScreenWidth);

  const Size scaled = unscaled_size(options, scale);
  const double h = kScreenHeight * scale;
  const double top_w = top_width(options, scale), bottom_w = bottom_width(options, scale);
  const double gap = std::max(options.gap, 0) * scale;
  const double left = (width - scaled.x) / 2, top = (height - scaled.y) / 2;
  if (options.arrangement == Arrangement::BottomOnly) {
    layout.top = Rect{left + bottom_w / 2, top + h / 2, 0, 0};
    layout.bottom = Rect{left, top, bottom_w, h};
    return layout;
  }
  const double first_w = options.bottom_first ? bottom_w : top_w, second_w = options.bottom_first ? top_w : bottom_w;
  Rect first, second;
  if (options.arrangement == Arrangement::Stacked) {
    // Each centred across the wider.
    const double across = scaled.x;
    first = Rect{left + (across - first_w) / 2, top, first_w, h};
    second = Rect{left + (across - second_w) / 2, top + h + gap, second_w, h};
  } else {
    first = Rect{left, top, first_w, h};
    second = Rect{left + first_w + gap, top, second_w, h};
  }
  layout.top = options.bottom_first ? second : first;
  layout.bottom = options.bottom_first ? first : second;
  return layout;
}

Point window_size(int scale, const LayoutOptions& options) {
  const Size size = unscaled_size(options, std::max(scale, 1));
  return {static_cast<int>(std::lround(size.x)), static_cast<int>(std::lround(size.y))};
}

std::optional<Point> wide_touch(double x, double y, const std::vector<TouchMove>& moves) {
  if (y < 0 || y >= kScreenHeight) return std::nullopt;
  const int across = static_cast<int>(std::floor(x)), down = static_cast<int>(std::floor(y));
  for (const TouchMove& m : moves)
    if (across >= m.x0 && across < m.x1 && down >= m.y0 && down < m.y1)
      return Point{std::clamp(across - m.dx, 0, kScreenWidth - 1), down};
  if (across < 0 || across >= kScreenWidth) return std::nullopt;
  return Point{across, down};
}

std::optional<Point> touch_point(const ScreenLayout& layout, double x, double y, const std::vector<TouchMove>& moves) {
  Rect r = layout.bottom;
  if (layout.bottom_wide && !moves.empty() && r.w > 0 && r.h > 0 && x >= r.x && y >= r.y && x < r.x + r.w &&
      y < r.y + r.h) {
    // On a moved element: where it came from. Elsewhere as without it.
    const double across = (x - r.x) * layout.wide_width / r.w - (layout.wide_width - kScreenWidth) / 2;
    const double down = (y - r.y) * kScreenHeight / r.h;
    const int a = static_cast<int>(std::floor(across)), d = static_cast<int>(std::floor(down));
    for (const TouchMove& m : moves)
      if (a >= m.x0 && a < m.x1 && d >= m.y0 && d < m.y1) return wide_touch(across, down, moves);
  }
  if (layout.bottom_wide) {
    // The DS's screen: the columns in the middle.
    const double w = r.w * kScreenWidth / layout.wide_width;
    r = Rect{r.x + (r.w - w) / 2, r.y, w, r.h};
  }
  if (r.w <= 0 || r.h <= 0) return std::nullopt;
  if (x < r.x || y < r.y || x >= r.x + r.w || y >= r.y + r.h) return std::nullopt;
  const int across = static_cast<int>((x - r.x) * kScreenWidth / r.w);
  const int down = static_cast<int>((y - r.y) * kScreenHeight / r.h);
  return Point{std::clamp(across, 0, kScreenWidth - 1), std::clamp(down, 0, kScreenHeight - 1)};
}

int prescale_factor(double scale, int largest_texture) {
  int factor = 1;
  if (scale > 1) {
    // A hair below a whole number counts as it: the layout's arithmetic is
    // in doubles.
    factor = static_cast<int>(std::ceil(scale - 1e-6));
  }
  const int most = largest_texture / kScreenWidth;
  if (factor > most) factor = most;
  return factor < 1 ? 1 : factor;
}

int enlarge_factor(ScreenFilter filter, double scale, int largest_texture, int made_at) {
  if (filter != ScreenFilter::SharpSmoothEdges || made_at < 1) return made_at;
  // The smallest whole multiple of the picture at or above the scale, so that
  // each of its pixels stays a block and the smoothing only shrinks.
  const int at_least = prescale_factor(scale, 1 << 30);
  int factor = (at_least + made_at - 1) / made_at * made_at;
  const int most = largest_texture / kScreenWidth / made_at * made_at;
  if (factor > most) factor = most;
  return factor < made_at ? made_at : factor;
}

bool shows_blocks(ScreenFilter filter, double scale, const Rect& at, int largest_texture, int made_at) {
  const auto whole = [](double v, double near) { return std::abs(v - std::round(v)) < near; };
  if (scale < 0.5 || !whole(scale, 1e-6) || !whole(at.x, 1e-3) || !whole(at.y, 1e-3)) return false;
  return filter == ScreenFilter::Sharp || enlarge_factor(filter, scale, largest_texture, made_at) >= std::lround(scale);
}

double rim_fade(double past) {
  const double left = 1 - std::clamp(past, 0.0, 1.0);
  return kRimNearLight * left * left;
}

std::vector<RimSide> rim_light(const Rect& screen, const Rect& picture) {
  std::vector<RimSide> sides;
  if (picture.w <= 0 || picture.h <= 0) return sides;
  const double top = picture.y, bottom = picture.y + picture.h;
  const auto side = [&](double inner, double outer, double u) {
    if (std::abs(outer - inner) < 0.5) return;  // Less than half a pixel.
    for (int k = 0; k < kRimStrips; ++k) {
      const double a = static_cast<double>(k) / kRimStrips, b = static_cast<double>(k + 1) / kRimStrips;
      const double x0 = inner + (outer - inner) * a, x1 = inner + (outer - inner) * b;
      sides.push_back(RimSide{{x0, top, u, 0, rim_fade(a)},
                              {x0, bottom, u, 1, rim_fade(a)},
                              {x1, top, u, 0, rim_fade(b)},
                              {x1, bottom, u, 1, rim_fade(b)}});
    }
  };
  side(picture.x, screen.x, 0);
  side(picture.x + picture.w, screen.x + screen.w, 1);
  return sides;
}

}  // namespace bd::gfx
