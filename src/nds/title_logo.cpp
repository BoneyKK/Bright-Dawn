#include "nds/title_logo.h"

#include <algorithm>
#include <cmath>

namespace bd::nds {

namespace {

using Vertex = HardwareScene::Vertex;

// A corner's place on the DS's screen, in DS pixels.
struct Point {
  double x = 0, y = 0;
};
Point on_screen(const Vertex& v) {
  const double w = v.position[3] != 0 ? v.position[3] : 1;
  return {(v.position[0] / w + 1) * TitleLogo::kWidth / 2, (1 - v.position[1] / w) * TitleLogo::kHeight / 2};
}

// Whether triangles first..first+count of the scene cover the whole screen,
// within half a DS pixel: their box does.
bool covers_screen(const HardwareScene& scene, std::size_t first, std::size_t count) {
  double x0 = 1e9, y0 = 1e9, x1 = -1e9, y1 = -1e9;
  for (std::size_t i = first; i < first + count; ++i) {
    const Point p = on_screen(scene.vertices[i]);
    x0 = std::min(x0, p.x);
    y0 = std::min(y0, p.y);
    x1 = std::max(x1, p.x);
    y1 = std::max(y1, p.y);
  }
  return x0 <= 0.5 && y0 <= 0.5 && x1 >= TitleLogo::kWidth - 1.5 && y1 >= TitleLogo::kHeight - 1.5;
}

bool flat(const Vertex& v) { return (v.info[2] & HardwareScene::kFlat) != 0; }
bool textured(const Vertex& v) { return (v.info[2] & HardwareScene::kTextured) != 0; }
unsigned number(const Vertex& v) { return v.info[3] & HardwareScene::kNumberMask; }

// A polygon of the logo: its triangles (by their first vertex), and how
// they are drawn.
struct Layer {
  unsigned number = 0;
  std::vector<std::size_t> triangles;
  HardwareScene::Kind kind = HardwareScene::Kind::Translucent;
  bool depth_equal = false;
};

// The texture coordinate `c` within `size` texels, as the graphics
// hardware wraps it (shaders/scene.frag, wrapped()).
int wrapped(int c, int size, bool repeat, bool flip) {
  if (!repeat) return std::clamp(c, 0, size - 1);
  if (flip && (c & size) != 0) c = -1 - c;
  return c & (size - 1);
}

struct Colour {
  double r = 0, g = 0, b = 0, a = 0;  // 0 to 1, not multiplied by the alpha.
};

Colour from_bytes(std::uint32_t p) {
  return {(p & 255) / 255.0, ((p >> 8) & 255) / 255.0, ((p >> 16) & 255) / 255.0, (p >> 24) / 255.0};
}

// A texel shaded as shaders/scene.frag shades it, for a polygon of colour
// `v` (0 to 1).
Colour shaded(const HardwareScene& scene, const Colour& texel, const Colour& v, std::uint32_t flags) {
  const unsigned mode = flags & HardwareScene::kModeMask;
  const int shade = std::clamp(static_cast<int>(v.r * 63.0 + 0.5) / 2, 0, 31);
  const auto& toon = scene.toon[static_cast<std::size_t>(shade)];
  if (mode == 0) return {texel.r * v.r, texel.g * v.g, texel.b * v.b, texel.a * v.a};
  if (mode == 1)
    return {v.r + (texel.r - v.r) * texel.a, v.g + (texel.g - v.g) * texel.a, v.b + (texel.b - v.b) * texel.a, v.a};
  if (scene.highlight)
    return {std::min(texel.r * v.r + toon[0], 1.0), std::min(texel.g * v.g + toon[1], 1.0),
            std::min(texel.b * v.b + toon[2], 1.0), texel.a * v.a};
  return {texel.r * toon[0], texel.g * toon[1], texel.b * toon[2], texel.a * v.a};
}

// The edge function of p against a to b (twice the signed area).
double edge(const Point& a, const Point& b, double px, double py) {
  return (b.x - a.x) * (py - a.y) - (b.y - a.y) * (px - a.x);
}

}  // namespace

bool find_title_logo(const HardwareScene& scene, TitleLogo& logo) {
  // The runs in the order drawn: first a polygon with perspective as large
  // as the screen (the sky); after it, the flat textured ones as large.
  bool sky = false;
  std::vector<Layer> layers;
  for (const HardwareScene::Run& run : scene.runs) {
    if (run.count < 3 || run.first + run.count > scene.vertices.size()) continue;
    const Vertex& v = scene.vertices[run.first];
    const bool shadow = run.kind >= HardwareScene::Kind::ShadowClear;
    if (shadow) continue;
    if (!flat(v)) {
      if (!sky && covers_screen(scene, run.first, run.count)) sky = true;
      continue;
    }
    if (!sky || !textured(v)) continue;
    // A run can hold several polygons: by number, each whole.
    for (std::size_t t = run.first; t + 2 < run.first + run.count; t += 3) {
      const Vertex& c = scene.vertices[t];
      if (!flat(c) || !textured(c)) continue;
      Layer* layer = nullptr;
      for (Layer& l : layers)
        if (l.number == number(c) && l.kind == run.kind) layer = &l;
      if (layer == nullptr) {
        layers.push_back(Layer{number(c), {}, run.kind, run.depth_equal});
        layer = &layers.back();
      }
      layer->triangles.push_back(t);
    }
  }
  // Only those as large as the screen.
  std::erase_if(layers, [&](const Layer& l) {
    double x0 = 1e9, y0 = 1e9, x1 = -1e9, y1 = -1e9;
    for (std::size_t t : l.triangles)
      for (std::size_t k = 0; k < 3; ++k) {
        const Point p = on_screen(scene.vertices[t + k]);
        x0 = std::min(x0, p.x);
        y0 = std::min(y0, p.y);
        x1 = std::max(x1, p.x);
        y1 = std::max(y1, p.y);
      }
    return !(x0 <= 0.5 && y0 <= 0.5 && x1 >= TitleLogo::kWidth - 1.5 && y1 >= TitleLogo::kHeight - 1.5);
  });
  if (layers.empty()) return false;

  constexpr int kW = TitleLogo::kWidth, kH = TitleLogo::kHeight;
  // Premultiplied colour, 0 to 1, and where a layer keeps its depth.
  std::vector<double> rgba(static_cast<std::size_t>(kW) * kH * 4, 0.0);
  std::vector<bool> depth(static_cast<std::size_t>(kW) * kH, false);
  const double threshold = scene.alpha_threshold;
  for (const Layer& layer : layers) {
    const bool solid = layer.kind == HardwareScene::Kind::Solid || layer.kind == HardwareScene::Kind::Opaque;
    const bool keeps_depth = layer.kind != HardwareScene::Kind::Overlay;
    std::vector<bool> written(static_cast<std::size_t>(kW) * kH, false);
    for (std::size_t t : layer.triangles) {
      const Vertex* v[3] = {&scene.vertices[t], &scene.vertices[t + 1], &scene.vertices[t + 2]};
      const Point p[3] = {on_screen(*v[0]), on_screen(*v[1]), on_screen(*v[2])};
      const double area = edge(p[0], p[1], p[2].x, p[2].y);
      if (std::abs(area) < 1e-9) continue;
      const std::uint32_t index = v[0]->info[0];
      if (index >= scene.textures.size() || !scene.textures[index].pixels) continue;
      const HardwareScene::Texture& texture = scene.textures[index];
      const int tw = texture.width, th = texture.height;
      if (tw <= 0 || th <= 0 || texture.pixels->size() < static_cast<std::size_t>(tw) * th) continue;
      const std::uint32_t flags = v[0]->info[2];
      const Colour colour{v[0]->colour[0] / 255.0, v[0]->colour[1] / 255.0, v[0]->colour[2] / 255.0,
                          v[0]->colour[3] / 255.0};
      const int bx0 = std::max(0, static_cast<int>(std::floor(std::min({p[0].x, p[1].x, p[2].x}))));
      const int by0 = std::max(0, static_cast<int>(std::floor(std::min({p[0].y, p[1].y, p[2].y}))));
      const int bx1 = std::min(kW, static_cast<int>(std::ceil(std::max({p[0].x, p[1].x, p[2].x}))));
      const int by1 = std::min(kH, static_cast<int>(std::ceil(std::max({p[0].y, p[1].y, p[2].y}))));
      for (int y = by0; y < by1; ++y)
        for (int x = bx0; x < bx1; ++x) {
          // Covered where the pixel's middle is inside; its texel at its top
          // left corner.
          const double cx = x + 0.5, cy = y + 0.5;
          double w[3] = {edge(p[1], p[2], cx, cy) / area, edge(p[2], p[0], cx, cy) / area,
                         edge(p[0], p[1], cx, cy) / area};
          if (w[0] < 0 || w[1] < 0 || w[2] < 0) continue;
          const std::size_t i = static_cast<std::size_t>(y) * kW + static_cast<std::size_t>(x);
          if (written[i]) continue;  // The pixel the triangle before drew.
          w[0] = edge(p[1], p[2], x, y) / area;
          w[1] = edge(p[2], p[0], x, y) / area;
          w[2] = 1 - w[0] - w[1];
          const double s = w[0] * v[0]->texel[0] + w[1] * v[1]->texel[0] + w[2] * v[2]->texel[0];
          const double u = w[0] * v[0]->texel[1] + w[1] * v[1]->texel[1] + w[2] * v[2]->texel[1];
          const int ts = wrapped(static_cast<int>(std::floor(s + 1.0 / 1024)), tw, (flags & HardwareScene::kRepeatS) != 0,
                                 (flags & HardwareScene::kFlipS) != 0);
          const int tt = wrapped(static_cast<int>(std::floor(u + 1.0 / 1024)), th, (flags & HardwareScene::kRepeatT) != 0,
                                 (flags & HardwareScene::kFlipT) != 0);
          const Colour c = shaded(scene, from_bytes((*texture.pixels)[static_cast<std::size_t>(tt) * tw + ts]), colour, flags);
          written[i] = true;
          if (c.a <= 0 || c.a < threshold) continue;
          // As the DS's depth test, all at one depth: not where a layer
          // before kept its depth.
          if (depth[i] && !layer.depth_equal) continue;
          const bool full = c.a >= 1.0 - 0.5 / 63.0;
          if (solid && !full) continue;
          const double a = full ? 1.0 : c.a;
          double* d = &rgba[i * 4];
          d[0] = c.r * a + d[0] * (1 - a);
          d[1] = c.g * a + d[1] * (1 - a);
          d[2] = c.b * a + d[2] * (1 - a);
          d[3] = a + d[3] * (1 - a);
          if (keeps_depth) depth[i] = true;
        }
    }
  }
  logo.pixels.assign(static_cast<std::size_t>(kW) * kH, 0);
  logo.x0 = kW;
  logo.y0 = kH;
  logo.x1 = logo.y1 = 0;
  for (int y = 0; y < kH; ++y)
    for (int x = 0; x < kW; ++x) {
      const std::size_t i = static_cast<std::size_t>(y) * kW + static_cast<std::size_t>(x);
      const double* d = &rgba[i * 4];
      const auto byte = [](double c) { return static_cast<std::uint32_t>(std::clamp(c, 0.0, 1.0) * 255.0 + 0.5); };
      const std::uint32_t a = byte(d[3]);
      if (a == 0) continue;
      logo.pixels[i] = byte(d[0]) | byte(d[1]) << 8 | byte(d[2]) << 16 | a << 24;
      logo.x0 = std::min(logo.x0, x);
      logo.y0 = std::min(logo.y0, y);
      logo.x1 = std::max(logo.x1, x + 1);
      logo.y1 = std::max(logo.y1, y + 1);
    }
  if (logo.empty()) logo.x0 = logo.y0 = logo.x1 = logo.y1 = 0;
  return !logo.empty();
}

int text_top(const HardwareScene& scene) {
  double top = TitleLogo::kHeight;
  for (const HardwareScene::Run& run : scene.runs) {
    if (run.first + run.count > scene.vertices.size()) continue;
    for (std::size_t i = run.first; i < run.first + run.count; ++i) {
      const Vertex& v = scene.vertices[i];
      if (!flat(v)) continue;
      top = std::min(top, std::max(0.0, on_screen(v).y));
    }
  }
  return static_cast<int>(std::floor(top));
}

int SteadyTextTop::scene(int top) {
  if (top <= top_) {
    top_ = top;
    lower_ = TitleLogo::kHeight;
    scenes_ = 0;
    return top_;
  }
  lower_ = std::min(lower_, top);
  if (++scenes_ >= kHold) {
    top_ = lower_;
    lower_ = TitleLogo::kHeight;
    scenes_ = 0;
  }
  return top_;
}

LogoPlace place_title_logo(const TitleLogo& logo, int text_top) {
  LogoPlace place;
  if (logo.empty()) return place;
  const double w = logo.x1 - logo.x0, h = logo.y1 - logo.y0;
  const double room = std::max(0, std::min(text_top, TitleLogo::kHeight) - 2 * LogoPlace::kMargin);
  place.scale = std::min({1.0, room / h, (TitleLogo::kWidth - 2.0 * LogoPlace::kMargin) / w});
  if (place.scale <= 0) {
    place.scale = 0;
    return place;
  }
  // Whole DS pixels at its own size, so that its pixels are the screen's.
  place.x = (TitleLogo::kWidth - w * place.scale) / 2;
  place.y = LogoPlace::kMargin + (room - h * place.scale) / 2;
  if (place.scale == 1.0) {
    place.x = std::floor(place.x);
    place.y = std::floor(place.y);
  }
  return place;
}

void TitleCheck::frame(int main_screen, std::uint64_t capture, bool scene_has_logo, std::uint64_t top_shows) {
  turns_ = last_main_ >= 0 && main_screen != last_main_ ? std::min(turns_ + 1, kTurns) : 0;
  last_main_ = main_screen;
  if (logo_frames_ > 0) --logo_frames_;
  // Not this frame's capture: it is shown from the next.
  if (top_shows != 0 && (top_shows == logo_captures_[0] || top_shows == logo_captures_[1])) logo_frames_ = kLogoFrames;
  if (scene_has_logo && capture != 0) {
    logo_captures_[1] = logo_captures_[0];
    logo_captures_[0] = capture;
  }
}

}  // namespace bd::nds
