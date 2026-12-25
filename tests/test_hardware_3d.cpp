// The graphics hardware's 3D drawing (app/hardware_3d.h) against the
// processor's (nds::PolygonRenderer) at the DS's resolution, where the two
// are to agree: the outlines and the anti-aliased edges. On whatever Vulkan
// device SDL finds; a software one, such as Mesa's lavapipe, will do. Without
// one the tests are skipped.
#include <SDL3/SDL.h>

#include <array>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <algorithm>
#include <cmath>
#include <initializer_list>
#include <random>
#include <string>
#include <vector>

#include "app/hardware_3d.h"
#include "core/log.h"
#include "debug/frame_log.h"
#include "gfx/screen_layout.h"
#include "nds/arm9_io.h"
#include "nds/display.h"
#include "nds/display_engine.h"
#include "nds/fine_textures.h"
#include "nds/geometry_engine.h"
#include "nds/interrupts.h"
#include "nds/polygon_renderer.h"
#include "nds/scene_dump.h"
#include "nds/video_memory.h"
#include "nds/wide_hud.h"
#include "temp_dir.h"
#include "test.h"

namespace {

using bd::app::Hardware3D;
using bd::nds::GeometryEngine;
using bd::nds::PolygonRenderer;
using bd::nds::VideoMemory;
using Vertex = GeometryEngine::Vertex;
using u32 = std::uint32_t;

constexpr int kWidth = PolygonRenderer::kWidth, kHeight = PolygonRenderer::kHeight;
constexpr u32 alpha(u32 a) { return a << 16; }
constexpr u32 number(u32 n) { return n << 24; }
constexpr u32 kOpaque = alpha(31);
constexpr int kOne = 0x1000;  // A w.
// The widescreen aspects, each test of the sides run at each.
constexpr bd::nds::WideAspect kAspects[] = {bd::nds::kWide16x9, bd::nds::kWide16x10};

// The graphics hardware, opened once for all the tests: an offscreen
// renderer on a device of SDL's choosing.
struct Gpu {
  SDL_Renderer* renderer = nullptr;
  Hardware3D hardware;
  std::string missing;  // Why there is none.

  static Gpu& get() {
    static Gpu gpu;
    return gpu;
  }

 private:
  Gpu() {
    SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "offscreen");
    if (!SDL_Init(SDL_INIT_VIDEO)) {
      missing = std::string("no video: ") + SDL_GetError();
      return;
    }
    renderer = SDL_CreateGPURenderer(nullptr, nullptr);
    if (renderer == nullptr) {
      missing = std::string("no graphics device: ") + SDL_GetError();
      return;
    }
    if (!hardware.open(renderer, missing)) return;
    missing.clear();
  }
};

Hardware3D& hardware() {
  Gpu& gpu = Gpu::get();
  if (!gpu.hardware.is_open()) SKIP(gpu.missing.c_str());
  return gpu.hardware;
}

struct Frame {
  bd::nds::Arm9Io io;
  PolygonRenderer r;
  VideoMemory video;
  GeometryEngine::Frame frame;

  Frame() {
    r.attach(io);
    io.write(PolygonRenderer::kClearDepth, 2, 0x7FFF);
    r.keep_inputs(std::getenv("BD_FAILED_SCENES") != nullptr);
  }
  void control(u32 value) { io.write(PolygonRenderer::kControl, 2, value); }

  static Vertex vertex(int x, int y, u32 colour, int z, int w = kOne) {
    Vertex v;
    v.x = x, v.y = y, v.z = z, v.w = w;
    v.fine_x = x * 16, v.fine_y = y * 16;
    v.colour = colour;
    return v;
  }
  void polygon(std::initializer_list<Vertex> corners, u32 attributes) { polygon(corners.begin(), corners.size(), attributes); }
  void polygon(const Vertex* c, std::size_t size, u32 attributes, u32 texture = 0, u32 palette = 0) {
    GeometryEngine::Polygon p;
    p.first = static_cast<std::uint16_t>(frame.vertices.size());
    p.size = static_cast<std::uint8_t>(size);
    p.attributes = attributes;
    p.texture = texture;
    p.palette = palette;
    p.clockwise = (c[1].x - c[0].x) * (c[2].y - c[0].y) - (c[1].y - c[0].y) * (c[2].x - c[0].x) > 0;
    frame.vertices.insert(frame.vertices.end(), c, c + size);
    frame.polygons.push_back(p);
  }

  // The scene, built with a serial not drawn before: the graphics hardware
  // draws a scene again only when its serial is new, and each frame here
  // has a renderer of its own.
  const bd::nds::HardwareScene& fresh_scene(bool wide = false) {
    static std::uint64_t last_serial = 0;
    const bd::nds::HardwareScene* scene = nullptr;
    do scene = &r.build_scene(frame, video, wide);
    while (scene->serial <= last_serial);
    last_serial = scene->serial;
    return *scene;
  }
  // The processor's picture, as it is drawn: six bits a part.
  std::vector<u32> processor() { return r.draw(frame, video); }
  // The graphics hardware's, at the DS's resolution, as the screen shows
  // it: eight bits a part. The screen is all 3D, or `given`.
  std::vector<u32> graphics_hardware(int scale = 1, const std::vector<u32>* given = nullptr, Hardware3D* on = nullptr) {
    Hardware3D& h = on != nullptr ? *on : hardware();
    const std::vector<u32> all_3d(static_cast<std::size_t>(kWidth) * kHeight, bd::nds::DisplayEngine::kMark3D);
    const std::vector<u32>& screen = given != nullptr ? *given : all_3d;
    const bd::nds::HardwareScene* scene = &fresh_scene();
    bool failed = false;
    REQUIRE(h.draw(0, screen, scene, 0, nullptr, 0, scale, failed) != nullptr || !failed);
    REQUIRE(!failed);
    std::vector<u32> pixels;
    REQUIRE(h.read_screen(0, pixels));
    REQUIRE(pixels.size() == screen.size() * static_cast<std::size_t>(scale * scale));
    return pixels;
  }
};

// A part of six bits as the screen shows it in eight.
int shown(u32 colour, unsigned shift) { return static_cast<int>((((colour >> shift) & 63) * 255 + 31) / 63); }

// The pixels where the outlines are, as the processor draws them (where
// they change its picture), and how many the graphics hardware has the same
// colour on, give or take one of 255.
struct Outlines {
  int pixels = 0, same = 0;
};
Outlines compare_outlines(Frame& f, u32 control) {
  f.control(control);
  f.r.set_edge_marking(PolygonRenderer::EdgeMarking::Off);
  const std::vector<u32> plain = f.processor();
  f.r.set_edge_marking(PolygonRenderer::EdgeMarking::OriginalThickness);
  const std::vector<u32> outlined = f.processor();
  const std::vector<u32> hardware_pixels = f.graphics_hardware();
  Outlines o;
  for (std::size_t i = 0; i < plain.size(); ++i) {
    if (plain[i] == outlined[i]) continue;
    ++o.pixels;
    bool same = true;
    for (unsigned part = 0; part < 3; ++part) {
      const int want = shown(outlined[i], part * 6);
      const int got = static_cast<int>((hardware_pixels[i] >> (part * 8)) & 255);
      same = same && std::abs(want - got) <= 1;
    }
    o.same += same ? 1 : 0;
  }
  return o;
}

// A small cave: a far wall, a nearer rock and a slanted ledge in front, each
// of its own polygon number, with outlines in dark brown.
void cave(Frame& f) {
  f.io.write(PolygonRenderer::kEdgeColours, 2, 0x0846);       // Numbers 0 to 7.
  f.io.write(PolygonRenderer::kEdgeColours + 2, 2, 0x0423);   // 8 to 15.
  f.io.write(PolygonRenderer::kClearColour, 4, 0x1084 | 31u << 16 | 0u << 24);
  const u32 wall = 20 | 14 << 6 | 8 << 12, rock = 40 | 30 << 6 | 18 << 12, ledge = 56 | 44 << 6 | 30 << 12;
  f.polygon({Frame::vertex(0, 20, wall, 0x700000), Frame::vertex(0, 150, wall, 0x700000),
             Frame::vertex(256, 170, wall, 0x700000), Frame::vertex(256, 10, wall, 0x700000)},
            kOpaque | number(1));
  f.polygon({Frame::vertex(40, 60, rock, 0x500000), Frame::vertex(25, 140, rock, 0x500000),
             Frame::vertex(150, 150, rock, 0x500000), Frame::vertex(120, 50, rock, 0x500000)},
            kOpaque | number(2));
  f.polygon({Frame::vertex(90, 100, ledge, 0x300000), Frame::vertex(60, 180, ledge, 0x300000),
             Frame::vertex(230, 120, ledge, 0x300000)},
            kOpaque | number(9));
}

}  // namespace

// The outline of a polygon, with anti-aliasing, is half its colour and half
// what is behind it: what the polygon was drawn over, at that pixel.
TEST(hardware_outlines_are_the_processor_s_at_1x) {
  for (const u32 control : {PolygonRenderer::kEdgeMarking, PolygonRenderer::kEdgeMarking | PolygonRenderer::kAntiAliasing}) {
    Frame f;
    cave(f);
    const Outlines o = compare_outlines(f, control);
    std::printf("    %s: %d of %d outline pixels the same\n",
                (control & PolygonRenderer::kAntiAliasing) != 0 ? "anti-aliased" : "plain", o.same, o.pixels);
    CHECK(o.pixels > 300);
    CHECK(o.same == o.pixels);
  }
}

namespace {

// Every pixel of the rasterizer's picture against the processor's; the
// first few that differ are printed.
int compare_raster(Frame& f, u32 control, const char* what) {
  f.control(control);
  const std::vector<u32> wanted = f.processor();
  f.graphics_hardware();
  std::vector<u32> drawn;
  REQUIRE(hardware().read_raster(drawn));
  REQUIRE(drawn.size() == wanted.size());
  int differ = 0;
  for (std::size_t i = 0; i < drawn.size(); ++i) {
    if ((drawn[i] & 0xFFFFFF) == wanted[i]) continue;
    if (++differ == 1) {
      // BD_FAILED_SCENES=dir: each scene that differs is written there, for
      // bd_scene_check.
      if (const char* dir = std::getenv("BD_FAILED_SCENES")) {
        static int written = 0;
        bd::nds::SceneDump dump;
        dump.inputs = f.r.kept_inputs();
        dump.edge_marking = f.r.edge_marking();
        dump.screens[0].assign(static_cast<std::size_t>(kWidth) * kHeight, bd::nds::DisplayEngine::kMark3D);
        dump.fills[0] = 1;
        std::string error;
        const std::filesystem::path path = std::filesystem::path(dir) / (std::string(what) + "-" + std::to_string(++written) + ".scene");
        if (bd::nds::write_scene_dump(path, dump, error)) std::printf("    written to %s\n", path.string().c_str());
      }
    }
    if (differ <= 5)
      std::printf("    %s: (%d, %d) is %06x, not %06x\n", what, static_cast<int>(i % kWidth), static_cast<int>(i / kWidth),
                  drawn[i] & 0xFFFFFF, wanted[i]);
  }
  return differ;
}

}  // namespace

TEST(hardware_rasterizer_draws_as_the_processor_at_1x) {
  for (const u32 control : {PolygonRenderer::kEdgeMarking, PolygonRenderer::kEdgeMarking | PolygonRenderer::kAntiAliasing,
                            PolygonRenderer::kAntiAliasing}) {
    Frame f;
    cave(f);
    CHECK(compare_raster(f, control, "cave") == 0);
  }
}

namespace {

// Scenes of random polygons, with all that the DS draws but outlines-only
// polygons: textures (direct colours, 16 colours, with an alpha of their
// own), translucency, shadows, fog, w as the depth, the alpha test, the
// toon table.
void random_scene(Frame& f, std::mt19937& random, u32 control) {
  const auto any = [&](u32 below) { return static_cast<u32>(random() % below); };
  // Textures: 32 by 32 direct colours at 0, 16 colours at 0x1000, five bits
  // of alpha with eight colours (format 6) at 0x2000.
  f.video.set_control(VideoMemory::kA, VideoMemory::kEnable);
  f.video.set_control(VideoMemory::kE, VideoMemory::kEnable);
  for (u32 i = 0; i < 32 * 32; ++i) f.video.write(0x06800000 + i * 2, 2, any(0x10000));
  for (u32 i = 0; i < 32 * 32 / 2; ++i) f.video.write(0x06801000 + i, 1, any(256));
  for (u32 i = 0; i < 32 * 32; ++i) f.video.write(0x06802000 + i, 1, any(256));
  for (u32 i = 0; i < 16; ++i) f.video.write(0x06880000 + i * 2, 2, any(0x8000));
  f.video.set_control(VideoMemory::kA, VideoMemory::kEnable | 3);
  f.video.set_control(VideoMemory::kE, VideoMemory::kEnable | 3);

  f.control(control | PolygonRenderer::kTextures | (any(2) != 0 ? PolygonRenderer::kAlphaBlending : 0u) |
            (any(4) == 0 ? PolygonRenderer::kAlphaTest : 0u) | (any(2) != 0 ? PolygonRenderer::kHighlight : 0u) |
            (any(2) != 0 ? PolygonRenderer::kFog | any(11) << PolygonRenderer::kFogShift : 0u) |
            (any(4) == 0 ? PolygonRenderer::kFogAlphaOnly : 0u));
  f.frame.depth_is_w = any(3) == 0;
  f.io.write(PolygonRenderer::kAlphaTestReference, 2, any(32));
  f.io.write(PolygonRenderer::kClearColour, 4, any(0x8000) | any(32) << 16 | any(16) << 24 | any(2) << 15);
  f.io.write(PolygonRenderer::kClearDepth, 2, any(3) == 0 ? 0x7FFF : any(0x8000));
  for (u32 i = 0; i < 8; ++i) f.io.write(PolygonRenderer::kEdgeColours + 2 * i, 2, any(0x8000));
  for (u32 i = 0; i < 32; ++i) f.io.write(PolygonRenderer::kToonTable + 2 * i, 2, any(0x8000));
  f.io.write(PolygonRenderer::kFogColour, 4, any(0x8000) | any(32) << 16);
  f.io.write(PolygonRenderer::kFogOffset, 2, any(0x8000));
  for (u32 i = 0; i < 32; ++i) f.io.write(PolygonRenderer::kFogTable + i, 1, any(128));

  const int count = 20 + static_cast<int>(any(40));
  for (int n = 0; n < count; ++n) {
    // Convex: corners around a middle.
    const int size = 3 + static_cast<int>(any(3));
    const double cx = any(257), cy = any(193), radius = 8 + any(90);
    std::vector<double> angles;
    for (int i = 0; i < size; ++i) angles.push_back(any(6283) / 1000.0);
    std::sort(angles.begin(), angles.end());
    if (any(2) != 0) std::reverse(angles.begin(), angles.end());
    const bool perspective = any(2) != 0;
    const int z = static_cast<int>(any(0x1000000));
    Vertex corners[5];
    for (int i = 0; i < size; ++i) {
      Vertex& v = corners[i];
      v.x = std::clamp(static_cast<int>(cx + radius * std::cos(angles[static_cast<std::size_t>(i)])), 0, 256);
      v.y = std::clamp(static_cast<int>(cy + radius * std::sin(angles[static_cast<std::size_t>(i)])), 0, 192);
      v.fine_x = v.x * 16, v.fine_y = v.y * 16;
      v.z = any(16) == 0 ? -512 : std::clamp(z + static_cast<int>(any(0x40000)) - 0x20000, 0, 0xFFFFFF);
      v.w = perspective ? 0x200 + static_cast<int>(any(0x20000)) : kOne;
      v.colour = any(0x40000);
      v.s = static_cast<std::int16_t>(static_cast<int>(any(2048)) - 512);
      v.t = static_cast<std::int16_t>(static_cast<int>(any(2048)) - 512);
    }
    const u32 kind = any(10);
    u32 alpha_part = kind < 6 ? 31 : 1 + any(30);
    u32 mode = any(3);
    u32 number_part = any(16);
    if (kind == 9) {  // A shadow mask and its shadow.
      mode = 3;
      alpha_part = 1 + any(30);
      number_part = any(2) != 0 ? 0 : 1 + any(15);
    }
    const u32 attributes = alpha(alpha_part) | number(number_part) | mode << 4 | (any(2) != 0 ? 1u << 15 : 0u) |
                           (any(8) == 0 ? 1u << 14 : 0u) | (any(2) != 0 ? 1u << 11 : 0u);
    u32 texture = 0;
    switch (any(4)) {
      case 1: texture = 7u << 26 | 2u << 20 | 2u << 23; break;
      case 2: texture = 3u << 26 | 2u << 20 | 2u << 23 | (0x1000 >> 3) | (any(2) != 0 ? 1u << 29 : 0u); break;
      case 3: texture = 6u << 26 | 2u << 20 | 2u << 23 | (0x2000 >> 3); break;
      default: break;
    }
    if (texture != 0) texture |= any(16) << 16;  // Repeating and flipping.
    f.polygon(corners, static_cast<std::size_t>(size), attributes, texture, 0);
  }
}

}  // namespace

TEST(hardware_rasterizer_draws_random_scenes_as_the_processor_at_1x) {
  std::mt19937 random(20261122);
  const u32 controls[] = {PolygonRenderer::kEdgeMarking, PolygonRenderer::kAntiAliasing,
                          PolygonRenderer::kEdgeMarking | PolygonRenderer::kAntiAliasing};
  int failed = 0;
  constexpr int kScenes = 60;
  for (int round = 0; round < kScenes; ++round) {
    Frame f;
    random_scene(f, random, controls[round % 3]);
    if (compare_raster(f, f.r.control(), "random") != 0) ++failed;
  }
  std::printf("    %d of %d scenes drawn the same\n", kScenes - failed, kScenes);
  CHECK(failed == 0);
}

// Fog of the alpha only leaves the colour as it is.
TEST(hardware_rasterizer_fogs_as_the_processor) {
  for (const u32 alpha_only : {0u, PolygonRenderer::kFogAlphaOnly}) {
    Frame f;
    f.io.write(PolygonRenderer::kClearColour, 4, 0x1234 | 31u << 16 | 0x8000);
    f.io.write(PolygonRenderer::kClearDepth, 2, 0x4000);
    f.io.write(PolygonRenderer::kFogColour, 4, 0x7C00 | 10u << 16);
    for (u32 i = 0; i < 32; ++i) f.io.write(PolygonRenderer::kFogTable + i, 1, 64);
    f.polygon({Frame::vertex(10, 10, 63, 0x100), Frame::vertex(10, 20, 63, 0x100), Frame::vertex(20, 20, 63, 0x100)},
              kOpaque | 1u << 15);
    CHECK(compare_raster(f, PolygonRenderer::kAntiAliasing | PolygonRenderer::kFog | alpha_only | 3u << 8, "fog") == 0);
  }
}

// Larger than the DS's, an outline is drawn from the triangles' own pixels,
// solid in its edge colour, as many pixels wide as a DS pixel is, inside the
// polygon's edges: or one, if asked.
namespace {

// The screen with `scene` drawn by the graphics hardware at `scale`.
std::vector<u32> drawn(const bd::nds::HardwareScene& scene, int scale) {
  Hardware3D& h = hardware();
  const std::vector<u32> screen(static_cast<std::size_t>(kWidth) * kHeight, bd::nds::DisplayEngine::kMark3D);
  bool failed = false;
  REQUIRE(h.draw(0, screen, &scene, 0, nullptr, 0, scale, failed) != nullptr || !failed);
  REQUIRE(!failed);
  std::vector<u32> pixels;
  REQUIRE(h.read_screen(0, pixels));
  return pixels;
}

}  // namespace

// Translucent polygons whose textures have pixels of full alpha, drawn
// together where they share no pixel (nds/polygon_outline.h), come out as
// when each is drawn by itself, pixel for pixel: a mesh whose corners and
// edges they share, and spikes over it and over one another.
TEST(hardware_draws_polygons_that_share_no_pixel_together_as_one_by_one) {
  std::mt19937 random(20261124);
  const auto any = [&](u32 below) { return static_cast<u32>(random() % below); };
  for (int round = 0; round < 4; ++round) {
    Frame f;
    for (const auto bank : {VideoMemory::kA, VideoMemory::kE}) f.video.set_control(bank, VideoMemory::kEnable);
    for (u32 i = 0; i < 0x20000; i += 2) f.video.write(0x06800000 + i, 2, any(0x10000));
    for (u32 i = 0; i < 0x10000; i += 2) f.video.write(0x06880000 + i, 2, any(0x10000));
    f.video.set_control(VideoMemory::kA, VideoMemory::kEnable | 3);
    f.video.set_control(VideoMemory::kE, VideoMemory::kEnable | 3);
    f.control(PolygonRenderer::kTextures | PolygonRenderer::kAlphaBlending);
    // Textures with an alpha of their own: three bits (format 1) or five (6).
    const auto texture = [&] { return (any(2) != 0 ? 1u : 6u) << 26 | 2u << 20 | 2u << 23 | any(0x1000) | any(16) << 16; };
    const auto corner = [&](int x, int y) {
      Vertex v = Frame::vertex(std::clamp(x, 0, 256), std::clamp(y, 0, 192), any(0x40000), 0x400000 + static_cast<int>(any(0x100000)),
                               0x1000 + static_cast<int>(any(0x4000)));
      v.s = static_cast<std::int16_t>(any(1024));
      v.t = static_cast<std::int16_t>(any(1024));
      return v;
    };
    // One number and one way with the depth for most, as a model has.
    const u32 number_part = any(64), new_depth = round % 2 != 0 ? 1u << 11 : 0u;
    const auto attributes = [&] { return kOpaque | number(any(16) == 0 ? any(64) : number_part) | new_depth | 3u << 6; };
    const int step = 8 + static_cast<int>(any(12)), columns = 256 / step, rows = 192 / step;
    std::vector<Vertex> grid;
    for (int r = 0; r <= rows; ++r)
      for (int c = 0; c <= columns; ++c) grid.push_back(corner(c * step + static_cast<int>(any(3)) - 1, r * step + static_cast<int>(any(3)) - 1));
    const auto at = [&](int r, int c) { return grid[static_cast<std::size_t>(r * (columns + 1) + c)]; };
    for (int r = 0; r < rows; ++r)
      for (int c = 0; c < columns; ++c) {
        const Vertex quad[4] = {at(r, c), at(r + 1, c), at(r + 1, c + 1), at(r, c + 1)};
        f.polygon(quad, 4, attributes(), texture());
      }
    for (int n = 0; n < 60; ++n) {
      const int x = static_cast<int>(any(256)), y = static_cast<int>(any(192)), width = 1 + static_cast<int>(any(20));
      const Vertex spike[3] = {corner(x, y), corner(x + width, y + 30), corner(x - width, y + 30)};
      f.polygon(spike, 3, attributes(), texture());
    }
    const bd::nds::HardwareScene& merged = f.r.build_scene(f.frame, f.video);
    // The same, each triangle in a pair of runs of its own: the triangles of
    // a convex polygon share no pixel, so that is each polygon by itself.
    bd::nds::HardwareScene alone = merged;
    alone.runs.clear();
    std::size_t triangles = 0;
    for (std::size_t i = 0; i < merged.runs.size(); ++i) {
      const auto& run = merged.runs[i];
      const bool pair = run.kind == bd::nds::HardwareScene::Kind::Solid && i + 1 < merged.runs.size();
      if (!pair) {
        alone.runs.push_back(run);
        continue;
      }
      const auto& second = merged.runs[++i];
      for (std::uint32_t v = 0; v < run.count; v += 3) {
        alone.runs.push_back({run.first + v, 3, run.kind, run.depth_equal, run.number});
        alone.runs.push_back({second.first + v, 3, second.kind, second.depth_equal, second.number});
        ++triangles;
      }
    }
    CHECK(merged.runs.size() * 4 < alone.runs.size());
    static std::uint64_t serial = std::uint64_t{1} << 40;
    bd::nds::HardwareScene first = merged;
    first.serial = ++serial;
    alone.serial = ++serial;
    for (const int scale : {2, 3}) {
      const std::vector<u32> together = drawn(first, scale), one_by_one = drawn(alone, scale);
      std::size_t differ = 0;
      for (std::size_t i = 0; i < together.size(); ++i) differ += together[i] != one_by_one[i] ? 1 : 0;
      if (differ != 0)
        std::printf("    round %d at %dx: %zu runs for %zu triangles, %zu pixels differ\n", round, scale, merged.runs.size(),
                    triangles, differ);
      CHECK(differ == 0);
      first.serial = ++serial;
      alone.serial = ++serial;
    }
  }
}

TEST(hardware_outlines_keep_their_thickness_at_3x) {
  for (const auto marking : {PolygonRenderer::EdgeMarking::OriginalThickness, PolygonRenderer::EdgeMarking::OnePixel}) {
    Frame f;
    f.r.set_edge_marking(marking);
    f.control(PolygonRenderer::kEdgeMarking | PolygonRenderer::kAntiAliasing);
    f.io.write(PolygonRenderer::kEdgeColours + 2, 2, 0x03E0);  // Green, for numbers 8 to 15.
    f.polygon({Frame::vertex(10, 10, 63, 0x100), Frame::vertex(10, 20, 63, 0x100), Frame::vertex(20, 20, 63, 0x100),
               Frame::vertex(20, 10, 63, 0x100)},
              kOpaque | number(8));
    const std::vector<u32> shown_pixels = f.graphics_hardware(3);
    const auto at = [&](int x, int y) { return shown_pixels[static_cast<std::size_t>(y * kWidth * 3 + x)] & 0xFFFFFF; };
    constexpr u32 kGreen = 0x00FF00, kRed = 0x0000FF;
    const int wide = marking == PolygonRenderer::EdgeMarking::OnePixel ? 1 : 3;
    // Across the middle line, and down the middle column.
    for (int i = 29; i < 62; ++i) {
      const bool inside = i >= 30 && i < 60;
      const bool edge = inside && (i < 30 + wide || i >= 60 - wide);
      CHECK(at(i, 45) == (edge ? kGreen : inside ? kRed : 0u));
      CHECK(at(45, i) == (edge ? kGreen : inside ? kRed : 0u));
    }
  }
}

// MSAA above 1x: a slanting edge over the 2D (here black) gets pixels
// between the polygon's colour and the 2D's, by how much of each the
// polygon covers; inside and outside the polygon nothing changes, and
// outlines (from the scene's single points a pixel) are as before.
TEST(hardware_msaa_smooths_slanting_edges_and_keeps_the_rest) {
  constexpr int kScale = 2, kRow = kWidth * kScale;
  constexpr u32 kRed = 0x0000FF;
  const auto draw = [](int samples, bool outlined) {
    Hardware3D& h = hardware();
    h.set_anti_aliasing(samples);
    Frame f;
    f.r.set_edge_marking(outlined ? PolygonRenderer::EdgeMarking::OriginalThickness : PolygonRenderer::EdgeMarking::Off);
    f.control(outlined ? PolygonRenderer::kEdgeMarking : 0);
    f.io.write(PolygonRenderer::kEdgeColours + 2, 2, 0x03E0);  // Green, for numbers 8 to 15.
    f.polygon({Frame::vertex(10, 10, 63, 0x100), Frame::vertex(10, 60, 63, 0x100), Frame::vertex(80, 60, 63, 0x100)},
              kOpaque | number(8));
    f.polygon({Frame::vertex(100, 10, 63, 0x100), Frame::vertex(100, 40, 63, 0x100),
               Frame::vertex(130, 40, 63, 0x100), Frame::vertex(130, 10, 63, 0x100)},
              kOpaque | number(8));
    return f.graphics_hardware(kScale);
  };
  const std::vector<u32> sharp = draw(1, false);
  const std::vector<u32> smooth = draw(4, false);
  const int samples = hardware().msaa_samples();
  const std::vector<u32> sharp_outlined = draw(1, true);
  const std::vector<u32> smooth_outlined = draw(4, true);
  hardware().set_anti_aliasing(1);
  if (samples == 1) SKIP("the graphics device has no MSAA");

  int between = 0, changed_away = 0;
  for (int y = 0; y < kHeight * kScale; ++y)
    for (int x = 0; x < kRow; ++x) {
      const std::size_t i = static_cast<std::size_t>(y * kRow + x);
      const u32 a = sharp[i] & 0xFFFFFF, b = smooth[i] & 0xFFFFFF;
      CHECK(a == kRed || a == 0);
      // Near the slanting edge (x - 2 * 10 = (y - 2 * 10) * 70 / 50).
      const double across = (x + 0.5 - 20.0) - (y + 0.5 - 20.0) * 70.0 / 50.0;
      const bool near_slant = y >= 18 && y < 122 && std::abs(across) < 3.0;
      if (b != 0 && b != kRed) {
        CHECK((b & 0xFFFF00) == 0);  // Only less red.
        if (near_slant) ++between;
      }
      if (a != b && !near_slant) ++changed_away;
    }
  CHECK(between > 40);
  CHECK(changed_away == 0);
  // The square's outlines lie on whole pixels, so MSAA leaves them as they were.
  for (int y = 18; y < 82; ++y)
    for (int x = 198; x < 262; ++x) {
      const std::size_t i = static_cast<std::size_t>(y * kRow + x);
      CHECK((sharp_outlined[i] & 0xFFFFFF) == (smooth_outlined[i] & 0xFFFFFF));
    }
}

// The graphics hardware leaves out a pixel behind what is drawn before it
// works out its colour (scene.frag's WHOLE). What is shown does not depend
// on it: sheets that slant through one another are the same picture whichever
// is drawn first, by z and by w, and the nearer one is on top.
TEST(hardware_shows_the_nearest_polygon_whichever_is_drawn_first) {
  constexpr int kScale = 4;
  constexpr u32 kColours[3] = {63, 63 << 6, 63 << 12};
  for (const bool by_w : {false, true}) {
    // The depth at the left and at the right side of each sheet, in units.
    constexpr int kSides[3][2] = {{10, 90}, {60, 30}, {45, 50}};
    const auto draw = [&](std::array<int, 3> order) {
      Frame f;
      f.frame.depth_is_w = by_w;
      f.control(0);
      for (int k : order) {
        const auto at = [&](int x, int y, int side) {
          const int depth = kSides[k][side];
          return Frame::vertex(x, y, kColours[k], by_w ? 0x123456 : depth * 0x20000, by_w ? depth * 0x1000 : kOne);
        };
        f.polygon({at(0, 0, 0), at(0, 192, 0), at(256, 192, 1), at(256, 0, 1)}, kOpaque | number(static_cast<u32>(k + 1)));
      }
      return f.graphics_hardware(kScale);
    };
    const std::vector<u32> first = draw({0, 1, 2});
    CHECK(first == draw({2, 1, 0}));
    CHECK(first == draw({1, 0, 2}));
    const auto shown_at = [&](int x) { return first[static_cast<std::size_t>(96 * kScale * kWidth * kScale + x * kScale)] & 0xFFFFFF; };
    CHECK(shown_at(4) == 0x0000FF);    // Left: the first is the nearest.
    CHECK(shown_at(250) == 0x00FF00);  // Right: the second.
  }
}

// A polygon drawn where it is as near (a glow on the ground) covers what it
// lies on, however steep that is, by z and by w. With MSAA the ground has a
// depth for each point of a pixel, and the glow one for all of them.
TEST(hardware_draws_a_polygon_as_near_whole_on_steep_ground) {
  constexpr int kScale = 4, kRow = kWidth * kScale;
  Hardware3D& h = hardware();
  int samples = 1;
  for (const int asked : {1, 4})
    for (const bool by_w : {false, true}) {
      h.set_anti_aliasing(asked);
      samples = h.msaa_samples();
      Frame f;
      f.frame.depth_is_w = by_w;
      f.control(0);
      for (const bool glow : {false, true}) {
        const auto at = [&](int x, int y, int depth) {
          return Frame::vertex(x, y, glow ? 63 : 63 << 12, by_w ? 0x123456 : depth * 0x10000, by_w ? depth * 0x1000 : kOne);
        };
        f.polygon({at(20, 20, 10), at(20, 170, 100), at(60, 170, 120), at(60, 20, 30)},
                  kOpaque | number(1) | (glow ? 1u << 14 : 0u));
      }
      const std::vector<u32> pixels = f.graphics_hardware(kScale);
      int missing = 0;
      for (int y = 22 * kScale; y < 168 * kScale; ++y)
        for (int x = 22 * kScale; x < 58 * kScale; ++x)
          missing += (pixels[static_cast<std::size_t>(y * kRow + x)] & 0xFFFFFF) != 0x0000FF ? 1 : 0;
      if (missing != 0) std::printf("    MSAA %dx, by %c: %d pixels of the ground show\n", samples, by_w ? 'w' : 'z', missing);
      CHECK(missing == 0);
    }
  h.set_anti_aliasing(1);
}

// Where MSAA's targets do not fit in the graphics memory, the scene is drawn
// without it: the log says so once, and they are not made again each frame,
// only with the other targets (another scale here).
TEST(hardware_msaa_without_memory_for_it_draws_the_scene_without_it) {
  Hardware3D& h = hardware();
  h.set_anti_aliasing(4);
  const int samples = h.msaa_samples();
  struct Restore {
    Hardware3D& h;
    ~Restore() {
      bd::log::close_file();
      h.refuse_msaa_targets(false);
      h.set_anti_aliasing(1);
    }
  } restore{h};
  if (samples == 1) SKIP("the graphics device has no MSAA");
  const auto draw = [&](int scale) {
    Frame f;
    f.polygon({Frame::vertex(10, 10, 63, 0x100), Frame::vertex(10, 60, 63, 0x100), Frame::vertex(80, 60, 63, 0x100)},
              kOpaque | number(8));
    return f.graphics_hardware(scale);
  };
  const std::vector<u32> smooth = draw(2);
  h.set_anti_aliasing(1);
  const std::vector<u32> sharp = draw(2);
  CHECK(smooth != sharp);

  bd_test::TempDir dir;
  REQUIRE(bd::log::open_file(dir.path() / "log").ok());
  h.refuse_msaa_targets(true);
  h.set_anti_aliasing(4);
  auto& made = bd::frame_log::state().counts.targets_made;
  const std::uint64_t made_before = made;
  for (int frame = 0; frame < 3; ++frame) {
    CHECK(draw(2) == sharp);
    CHECK(h.msaa_samples() == 1);
    h.set_anti_aliasing(4);  // As each time a setting changes.
  }
  CHECK(made == made_before + 1);
  bd::log::close_file();
  const std::string log = dir.read("log");
  const std::size_t said = log.find("cannot make the targets for MSAA 4x");
  CHECK(said != std::string::npos && log.find("cannot make", said + 1) == std::string::npos);

  // With memory for them again, at the next change of the targets.
  h.refuse_msaa_targets(false);
  draw(3);
  CHECK(h.msaa_samples() == samples);
  CHECK(draw(2) == smooth);
}

// With MSAA a glow on the ground (drawn where it is as near) is given some of
// the ground's slope, but never so much that it shows through what stands in
// front: not even at the horizon, where the ground's w grows without end from
// one pixel to the next and there is no ground past it. Nor is the ground
// itself, on a device without a floating point depth buffer, where the shader
// writes every polygon's depth.
TEST(hardware_msaa_hides_the_ground_behind_a_wall_at_the_horizon) {
  constexpr int kScale = 4, kRow = kWidth * kScale;
  hardware();
  for (const bool float_depth : {true, false}) {
    Hardware3D h;
    std::string error;
    if (!h.open(Gpu::get().renderer, error, float_depth)) SKIP(error.c_str());
    h.set_anti_aliasing(4);
    for (const bool with_glow : {false, true})
      for (int horizon = 80 * 16; horizon < 82 * 16; horizon += 4) {
        Frame f;
        f.r.set_fine_positions(true);
        f.frame.depth_is_w = true;
        f.control(0);
        const auto at = [&](int x, int fine_y, u32 colour, int w) {
          Vertex v = Frame::vertex(x, fine_y / 16, colour, 0x123456, w);
          v.fine_y = fine_y;
          return v;
        };
        // The ground from the player's feet to the horizon, and the glow on it.
        for (const bool glow : {false, true}) {
          if (glow && !with_glow) continue;
          const u32 colour = glow ? 63 : 63 << 12;
          f.polygon({at(0, horizon, colour, 0x7FF000), at(0, 192 * 16, colour, 0x1000),
                     at(256, 192 * 16, colour, 0x1000), at(256, horizon, colour, 0x7FF000)},
                    kOpaque | number(1) | (glow ? 1u << 14 : 0u));
        }
        // A wall far in front of the horizon.
        f.polygon({at(40, 60 * 16, 63 << 6, 0x2000), at(40, 90 * 16, 63 << 6, 0x2000),
                   at(200, 90 * 16, 63 << 6, 0x2000), at(200, 60 * 16, 63 << 6, 0x2000)},
                  kOpaque | number(2));
        const std::vector<u32> pixels = f.graphics_hardware(kScale, nullptr, &h);
        int through = 0;
        for (int y = 62 * kScale; y < 88 * kScale; ++y)
          for (int x = 42 * kScale; x < 198 * kScale; ++x)
            through += (pixels[static_cast<std::size_t>(y * kRow + x)] & 0xFFFFFF) != 0x00FF00 ? 1 : 0;
        if (through != 0)
          std::printf("    %s depths, horizon at %d / 16: %d pixels of the %s show through the wall\n",
                      float_depth ? "floating point" : "whole number", horizon, through, with_glow ? "glow" : "ground");
        CHECK(through == 0);
      }
  }
}

// MSAA puts an opaque polygon's edge over the 2D as far as anything of the
// 3D covers the pixel: where a translucent polygon, or a clear colour with an
// alpha of its own, is behind the edge, the DS shows the 3D whole there on
// either side of it, and nothing of the 2D shows along the edge.
TEST(hardware_msaa_shows_no_2d_along_an_edge_over_translucent_3d) {
  constexpr int kScale = 4, kRow = kWidth * kScale;
  Hardware3D& h = hardware();
  h.set_anti_aliasing(4);
  const std::vector<u32> screen(static_cast<std::size_t>(kWidth) * kHeight, bd::nds::DisplayEngine::kMark3D | 63 << 6);
  for (const bool sheet : {true, false}) {
    Frame f;
    f.control(PolygonRenderer::kAlphaBlending);
    f.io.write(PolygonRenderer::kClearColour, 4, sheet ? 0 : 31u << 10 | 8u << 16);
    // Red, a slanting edge; behind it all blue, translucent.
    f.polygon({Frame::vertex(40, 20, 63, 0x100000), Frame::vertex(70, 170, 63, 0x100000),
               Frame::vertex(200, 150, 63, 0x100000)},
              kOpaque | number(1));
    if (sheet)
      f.polygon({Frame::vertex(0, 0, 63 << 12, 0x400000), Frame::vertex(0, 192, 63 << 12, 0x400000),
                 Frame::vertex(256, 192, 63 << 12, 0x400000), Frame::vertex(256, 0, 63 << 12, 0x400000)},
                alpha(8) | number(2));
    const std::vector<u32> pixels = f.graphics_hardware(kScale, &screen);
    int green = 0;
    for (const u32 p : pixels) green += ((p >> 8) & 255) > 8 ? 1 : 0;
    if (green != 0) {
      std::printf("    %s: the 2D shows on %d pixels\n", sheet ? "a translucent polygon" : "the clear colour", green);
      for (std::size_t i = 0; i < pixels.size(); ++i)
        if (((pixels[i] >> 8) & 255) > 8) {
          std::printf("      (%d, %d): %06x\n", static_cast<int>(i % kRow), static_cast<int>(i / kRow), pixels[i] & 0xFFFFFF);
          break;
        }
    }
    CHECK(green == 0);
  }
  h.set_anti_aliasing(1);
}

// With MSAA a pixel at a polygon's edge can have its middle past the edge:
// its texel is still the polygon's, not the one beside it in the texture (a
// model's textures hold many parts side by side).
TEST(hardware_msaa_takes_no_texel_past_a_polygon_s_edge) {
  constexpr int kScale = 4;
  Hardware3D& h = hardware();
  for (const auto filter : {PolygonRenderer::TextureFilter::Nearest, PolygonRenderer::TextureFilter::Bilinear}) {
    h.set_anti_aliasing(4);
    Frame f;
    f.r.set_texture_filter(filter);
    // Red in its left half, green in its right.
    f.video.set_control(VideoMemory::kA, VideoMemory::kEnable);
    for (u32 i = 0; i < 32 * 32; ++i) f.video.write(0x06800000 + i * 2, 2, i % 32 < 16 ? 0x801F : 0x83E0);
    f.video.set_control(VideoMemory::kA, VideoMemory::kEnable | 3);
    f.control(PolygonRenderer::kTextures);
    const auto at = [&](int x, int y, int s, int t, int w) {
      Vertex v = Frame::vertex(x, y, 0x3FFFF, 0x100000, w);
      v.s = static_cast<std::int16_t>(s * 16), v.t = static_cast<std::int16_t>(t * 16);
      return v;
    };
    // The red half alone, on a polygon whose sides slant.
    const Vertex corners[4] = {at(30, 20, 0, 0, 0x1000), at(20, 150, 0, 32, 0x1200), at(70, 160, 16, 32, 0x1400),
                               at(90, 30, 16, 0, 0x1300)};
    f.polygon(corners, 4, kOpaque | number(1), 7u << 26 | 2u << 20 | 2u << 23);
    const std::vector<u32> pixels = f.graphics_hardware(kScale);
    int green = 0, red = 0;
    for (const u32 p : pixels) {
      green += ((p >> 8) & 255) != 0 ? 1 : 0;
      red += (p & 255) != 0 ? 1 : 0;
    }
    if (green != 0) std::printf("    %d pixels have some of the green beside it\n", green);
    CHECK(red > 50 * 100 * kScale * kScale);
    CHECK(green == 0);
  }
  h.set_anti_aliasing(1);
}

// Above 1x, outlines are as thick on every side: one DS pixel (4 pixels at
// 4x) across a straight edge and across a slanting one, measured square to
// the edge, soft on the inner side; none along an edge two polygons of one
// number share; and one line, on the nearer group, where two groups touch.
TEST(hardware_outlines_are_even_soft_and_on_the_nearer_group_at_4x) {
  constexpr int kScale = 4, kRow = kWidth * kScale;
  const auto green = [](u32 p) { return static_cast<double>((p >> 8) & 255) / 255.0; };
  const auto blue = [](u32 p) { return static_cast<double>((p >> 16) & 255) / 255.0; };
  {
    // A square, from (10, 10) to (40, 40), and a diamond about (100, 60).
    Frame f;
    f.control(PolygonRenderer::kEdgeMarking);
    f.io.write(PolygonRenderer::kEdgeColours + 2, 2, 0x03E0);  // Green, for numbers 8 to 15.
    f.polygon({Frame::vertex(10, 10, 63, 0x100), Frame::vertex(10, 40, 63, 0x100), Frame::vertex(40, 40, 63, 0x100),
               Frame::vertex(40, 10, 63, 0x100)},
              kOpaque | number(8));
    f.polygon({Frame::vertex(100, 30, 63, 0x100), Frame::vertex(70, 60, 63, 0x100), Frame::vertex(100, 90, 63, 0x100),
               Frame::vertex(130, 60, 63, 0x100)},
              kOpaque | number(9));
    const std::vector<u32> pixels = f.graphics_hardware(kScale);
    const auto at = [&](int x, int y) { return pixels[static_cast<std::size_t>(y * kRow + x)]; };
    // Across the square's left edge, on a row through its middle: 4.
    double straight = 0;
    for (int x = 30; x < 120; ++x) straight += green(at(x, 25 * kScale));
    // Across the diamond's left edge, on a row half way down its top half:
    // the edge slants at 45 degrees, so 4 square to it is 4 times the root
    // of 2 along the row.
    double slanting = 0;
    for (int x = 70 * kScale; x < 100 * kScale; ++x) slanting += green(at(x, 45 * kScale));
    std::printf("    across a straight edge %.2f pixels, a slanting one %.2f (%.2f square to it)\n", straight, slanting,
                slanting / std::sqrt(2.0));
    CHECK(std::fabs(straight - kScale) < 0.01);
    CHECK(std::fabs(slanting / std::sqrt(2.0) - kScale) < 0.75);
    // Soft: some pixels along the slanting edge are part outline.
    int part = 0;
    for (int x = 70 * kScale; x < 100 * kScale; ++x) part += green(at(x, 45 * kScale)) > 0.05 && green(at(x, 45 * kScale)) < 0.95;
    CHECK(part >= 1);
  }
  {
    // One number, two triangles: no line along the edge they share.
    Frame f;
    f.control(PolygonRenderer::kEdgeMarking);
    f.io.write(PolygonRenderer::kEdgeColours + 2, 2, 0x03E0);
    f.polygon({Frame::vertex(10, 10, 63, 0x100), Frame::vertex(10, 60, 63, 0x100), Frame::vertex(60, 60, 63, 0x100)},
              kOpaque | number(8));
    f.polygon({Frame::vertex(10, 10, 63, 0x100), Frame::vertex(60, 60, 63, 0x100), Frame::vertex(60, 10, 63, 0x100)},
              kOpaque | number(8));
    const std::vector<u32> pixels = f.graphics_hardware(kScale);
    int inside = 0;
    for (int i = 20 * kScale; i < 50 * kScale; ++i) inside += green(pixels[static_cast<std::size_t>(i * kRow + i)]) > 0.0;
    CHECK(inside == 0);
  }
  {
    // Two groups side by side, the left one nearer: one line where they
    // meet, the left one's, as wide as any other.
    Frame f;
    f.control(PolygonRenderer::kEdgeMarking);
    f.io.write(PolygonRenderer::kEdgeColours + 2, 2, 0x03E0);  // Green, 8 to 15.
    f.io.write(PolygonRenderer::kEdgeColours + 4, 2, 0x7C00);  // Blue, 16 to 23.
    f.polygon({Frame::vertex(10, 10, 63, 0x100), Frame::vertex(10, 40, 63, 0x100), Frame::vertex(30, 40, 63, 0x100),
               Frame::vertex(30, 10, 63, 0x100)},
              kOpaque | number(8));
    f.polygon({Frame::vertex(30, 10, 63, 0x200), Frame::vertex(30, 40, 63, 0x200), Frame::vertex(50, 40, 63, 0x200),
               Frame::vertex(50, 10, 63, 0x200)},
              kOpaque | number(16));
    const std::vector<u32> pixels = f.graphics_hardware(kScale);
    double near_line = 0, far_line = 0;
    for (int x = 20 * kScale; x < 40 * kScale; ++x) {
      const u32 p = pixels[static_cast<std::size_t>(25 * kScale * kRow + x)];
      near_line += green(p);
      far_line += blue(p);
    }
    std::printf("    where two groups meet: the nearer's line %.2f pixels, the further's %.2f\n", near_line, far_line);
    CHECK(std::fabs(near_line - kScale) < 0.01 && far_line == 0.0);
  }
}

// Above 1x, as on the DS, only a pixel on its polygon's edge (a side of the
// polygon less than a DS pixel away) is outlined: where two polygons go
// through each other, there is no line along the cut, away from their
// sides. A floor that slants away (green, 8 to 15) and a wall (blue, 16 to
// 23) through it: the floor is in front above line 60, the wall below.
// Each DS pixel outlined at 4x is within a DS pixel of one the processor
// outlines at 1x, and the other way round.
TEST(hardware_outlines_leave_out_where_polygons_go_through_each_other) {
  constexpr int kScale = 4, kRow = kWidth * kScale;
  Frame f;
  f.io.write(PolygonRenderer::kEdgeColours + 2, 2, 0x03E0);  // Green, 8 to 15.
  f.io.write(PolygonRenderer::kEdgeColours + 4, 2, 0x7C00);  // Blue, 16 to 23.
  f.polygon({Frame::vertex(20, 20, 63, 0x1000), Frame::vertex(20, 100, 63, 0x3000), Frame::vertex(120, 100, 63, 0x3000),
             Frame::vertex(120, 20, 63, 0x1000)},
            kOpaque | number(8));
  f.polygon({Frame::vertex(40, 30, 63 << 6, 0x2000), Frame::vertex(40, 90, 63 << 6, 0x2000),
             Frame::vertex(100, 90, 63 << 6, 0x2000), Frame::vertex(100, 30, 63 << 6, 0x2000)},
            kOpaque | number(16));
  // The outlined pixels: where outlines change the picture.
  f.control(0);
  const std::vector<u32> plain_1x = f.processor(), plain_4x = f.graphics_hardware(kScale);
  f.control(PolygonRenderer::kEdgeMarking);
  const std::vector<u32> outlined_1x = f.processor(), outlined_4x = f.graphics_hardware(kScale);
  std::vector<bool> ds(static_cast<std::size_t>(kWidth) * kHeight), large(ds.size());
  for (std::size_t i = 0; i < ds.size(); ++i) ds[i] = plain_1x[i] != outlined_1x[i];
  for (std::size_t i = 0; i < plain_4x.size(); ++i)
    if (plain_4x[i] != outlined_4x[i])
      large[(i / kRow / kScale) * kWidth + (i % kRow) / kScale] = true;
  const auto near = [](const std::vector<bool>& set, int x, int y) {
    for (int dy = -1; dy <= 1; ++dy)
      for (int dx = -1; dx <= 1; ++dx) {
        const int u = x + dx, v = y + dy;
        if (u >= 0 && u < kWidth && v >= 0 && v < kHeight && set[static_cast<std::size_t>(v * kWidth + u)]) return true;
      }
    return false;
  };
  int count_ds = 0, count_large = 0, apart = 0, cut = 0;
  for (int y = 0; y < kHeight; ++y)
    for (int x = 0; x < kWidth; ++x) {
      const auto i = static_cast<std::size_t>(y * kWidth + x);
      count_ds += ds[i] ? 1 : 0;
      count_large += large[i] ? 1 : 0;
      apart += (large[i] && !near(ds, x, y)) || (ds[i] && !near(large, x, y)) ? 1 : 0;
      // Along the cut, away from the sides.
      if (y >= 57 && y <= 63 && x >= 45 && x < 95) cut += large[i] || ds[i] ? 1 : 0;
    }
  std::printf("    %d pixels outlined at 1x, %d at 4x, %d apart, %d along the cut\n", count_ds, count_large, apart, cut);
  CHECK(count_ds > 100 && count_large > 100);
  CHECK(apart == 0);
  CHECK(cut == 0);
  // The wall's bottom side, in front of the floor: outlined in blue.
  const u32 below = outlined_4x[static_cast<std::size_t>((90 * kScale - 1) * kRow + 70 * kScale)];
  CHECK(((below >> 16) & 255) > 200 && ((below >> 8) & 255) < 50);
}

TEST(hardware_outlines_leave_out_a_sliver_thinner_than_a_ds_pixel) {
  // A square in front (40 to 70 down) and one behind from half a DS pixel
  // below it, wider: at 4x the clear plane shows through between them, as
  // the wall between a reaction icon and a head; at 1x it does not.
  constexpr int kScale = 4, kRow = kWidth * kScale;
  Frame f;
  f.r.set_fine_positions(true);
  f.io.write(PolygonRenderer::kEdgeColours + 4, 2, 0x7C00);  // Blue, 16 to 23.
  f.polygon({Frame::vertex(60, 40, 63, 0x1000), Frame::vertex(60, 70, 63, 0x1000), Frame::vertex(120, 70, 63, 0x1000),
             Frame::vertex(120, 40, 63, 0x1000)},
            kOpaque | number(40));
  auto below = [](int x, int y) {
    Vertex v = Frame::vertex(x, y, 63 << 6, 0x2000);
    if (y == 70) v.fine_y = 70 * 16 + 8;
    return v;
  };
  f.polygon({below(50, 70), below(50, 120), below(130, 120), below(130, 70)}, kOpaque | number(16));
  f.control(0);
  const std::vector<u32> plain = f.graphics_hardware(kScale);
  f.control(PolygonRenderer::kEdgeMarking);
  const std::vector<u32> outlined = f.graphics_hardware(kScale);
  // The square behind: its top side under the one in front, and beside it.
  int under = 0, beside = 0;
  for (int y = 70 * kScale; y < 73 * kScale; ++y)
    for (int x = 50 * kScale; x < 130 * kScale; ++x) {
      const auto i = static_cast<std::size_t>(y * kRow + x);
      if (plain[i] == outlined[i]) continue;
      if (x >= 62 * kScale && x < 118 * kScale) ++under;
      if (x >= 52 * kScale && x < 58 * kScale) ++beside;
    }
  std::printf("    %d pixels outlined under the square in front, %d beside it\n", under, beside);
  CHECK(under == 0);
  CHECK(beside > 0);
}

TEST(outlines_are_looked_for_only_near_the_opaque_polygons_shown) {
  // An opaque square from (10, 10) to (40, 40) and a translucent one from
  // (100, 100) to (200, 180), in the DS's pixels; w is 2.
  bd::nds::HardwareScene scene;
  const auto square = [&](float left, float top, float right, float bottom, bd::nds::HardwareScene::Kind kind) {
    bd::nds::HardwareScene::Run run;
    run.first = static_cast<std::uint32_t>(scene.vertices.size());
    run.count = 6;
    run.kind = kind;
    const float corners[6][2] = {{left, top}, {left, bottom}, {right, bottom}, {left, top}, {right, bottom}, {right, top}};
    for (const auto& c : corners) {
      bd::nds::HardwareScene::Vertex v;
      v.position[0] = (c[0] / 128.0f - 1.0f) * 2.0f;
      v.position[1] = (1.0f - c[1] / 96.0f) * 2.0f;
      v.position[2] = 1.0f;
      v.position[3] = 2.0f;
      scene.vertices.push_back(v);
    }
    scene.runs.push_back(run);
  };
  square(10, 10, 40, 40, bd::nds::HardwareScene::Kind::Opaque);
  square(100, 100, 200, 180, bd::nds::HardwareScene::Kind::Translucent);
  using Area = std::array<std::uint32_t, 4>;
  // At 4x: the opaque square only, a pixel more on each side.
  CHECK((Hardware3D::opaque_bounds(scene, 1024, 768) == Area{39, 39, 161, 161}));
  // Where the screen shows the 3D: within a DS pixel of that.
  CHECK((Hardware3D::outline_area(scene, {0, 0, 256, 192}, 4) == Area{39, 39, 161, 161}));
  CHECK((Hardware3D::outline_area(scene, {0, 0, 20, 192}, 4) == Area{39, 39, 84, 161}));
  CHECK((Hardware3D::outline_area(scene, {0, 30, 256, 192}, 4) == Area{39, 116, 161, 161}));
  // Shown away from it, or not at all: nowhere.
  CHECK((Hardware3D::outline_area(scene, {100, 0, 256, 192}, 4) == Area{0, 0, 0, 0}));
  CHECK((Hardware3D::outline_area(scene, {0, 0, 0, 0}, 4) == Area{0, 0, 0, 0}));
  // A corner behind the eye: anywhere.
  scene.vertices[0].position[3] = -1.0f;
  CHECK((Hardware3D::opaque_bounds(scene, 1024, 768) == Area{0, 0, 1024, 768}));
  // No opaque polygon: nowhere.
  scene.runs.erase(scene.runs.begin());
  CHECK((Hardware3D::opaque_bounds(scene, 1024, 768) == Area{0, 0, 0, 0}));
}

namespace {

// What games draw that random polygons seldom are: meshes whose polygons
// share their edges, thin polygons, polygons of up to ten corners, every
// texture format, and many polygons.
void mesh_scene(Frame& f, std::mt19937& random, u32 control) {
  const auto any = [&](u32 below) { return static_cast<u32>(random() % below); };
  for (const auto bank : {VideoMemory::kA, VideoMemory::kB, VideoMemory::kE})
    f.video.set_control(bank, VideoMemory::kEnable);
  for (u32 i = 0; i < 0x20000; i += 2) f.video.write(0x06800000 + i, 2, any(0x10000));  // Bank A, slot 0.
  for (u32 i = 0; i < 0x20000; i += 2) f.video.write(0x06820000 + i, 2, any(0x10000));  // Bank B, slot 1.
  for (u32 i = 0; i < 0x10000; i += 2) f.video.write(0x06880000 + i, 2, any(0x10000));  // Bank E, palettes.
  f.video.set_control(VideoMemory::kA, VideoMemory::kEnable | 3);
  f.video.set_control(VideoMemory::kB, VideoMemory::kEnable | 3 | 8);
  f.video.set_control(VideoMemory::kE, VideoMemory::kEnable | 3);
  f.control(control | PolygonRenderer::kTextures | PolygonRenderer::kAlphaBlending |
            (any(2) != 0 ? PolygonRenderer::kAlphaTest : 0u) | (any(2) != 0 ? PolygonRenderer::kFog | 6u << 8 : 0u));
  f.frame.depth_is_w = any(2) != 0;
  f.io.write(PolygonRenderer::kAlphaTestReference, 2, any(16));
  f.io.write(PolygonRenderer::kClearColour, 4, any(0x8000) | any(32) << 16 | any(64) << 24 | any(2) << 15);
  f.io.write(PolygonRenderer::kFogOffset, 2, any(0x8000));
  for (u32 i = 0; i < 32; ++i) f.io.write(PolygonRenderer::kFogTable + i, 1, i * 4);
  // Forty textures (with the palette, as the polygon gives it), as a scene
  // has: thousands would not fit in the graphics hardware's atlas.
  std::vector<u32> textures;
  for (int i = 0; i < 40; ++i) {
    const u32 format = any(8);
    textures.push_back(format == 0 ? 0u
                                   : format << 26 | any(4) << 20 | any(4) << 23 | any(0x2000) | any(16) << 16 |
                                         (any(2) != 0 ? 1u << 29 : 0u));
  }
  const auto texture = [&] { return textures[any(40)]; };
  const auto corner = [&](int x, int y, int z, int w) {
    Vertex v;
    v.x = std::clamp(x, 0, 256), v.y = std::clamp(y, 0, 192);
    v.fine_x = v.x * 16, v.fine_y = v.y * 16;
    // Corners on the near plane come out of the geometry engine at -512.
    v.z = any(16) == 0 ? -512 : std::clamp(z, 0, 0xFFFFFF), v.w = w;
    v.colour = any(0x40000);
    v.s = static_cast<std::int16_t>(static_cast<int>(any(4096)) - 1024);
    v.t = static_cast<std::int16_t>(static_cast<int>(any(4096)) - 1024);
    return v;
  };
  const bool perspective = any(2) != 0;
  const bool far_away = any(4) == 0;  // w of up to 30 bits.
  const auto w_of = [&] {
    return !perspective ? kOne : far_away ? 0x10000 + static_cast<int>(any(0x3FFF0000)) : 0x1000 + static_cast<int>(any(0x400000));
  };

  // A mesh: a grid of quads, each split into two triangles or kept whole,
  // over most of the screen, its corners shared.
  const int step = 6 + static_cast<int>(any(14));
  const int columns = 256 / step + 1, rows = 192 / step + 1;
  std::vector<Vertex> grid;
  const int base_z = static_cast<int>(any(0x800000));
  for (int r = 0; r <= rows; ++r)
    for (int c = 0; c <= columns; ++c)
      grid.push_back(corner(c * step + static_cast<int>(any(3)) - 1, r * step + static_cast<int>(any(3)) - 1,
                            base_z + static_cast<int>(any(0x10000)), w_of()));
  const u32 mesh_number = any(64), mesh_alpha = any(4) == 0 ? 1 + any(30) : 31;
  for (int r = 0; r < rows; ++r)
    for (int c = 0; c < columns; ++c) {
      const Vertex a = grid[static_cast<std::size_t>(r * (columns + 1) + c)], b = grid[static_cast<std::size_t>(r * (columns + 1) + c + 1)];
      const Vertex d = grid[static_cast<std::size_t>((r + 1) * (columns + 1) + c)], e = grid[static_cast<std::size_t>((r + 1) * (columns + 1) + c + 1)];
      const u32 attributes = alpha(mesh_alpha) | number(any(3) == 0 ? any(64) : mesh_number) | any(3) << 4 | 1u << 15 | 1u << 11;
      const u32 t = texture();
      if (any(2) != 0) {
        const Vertex quad[4] = {a, d, e, b};
        f.polygon(quad, 4, attributes, t, t & 63);
      } else {
        const Vertex one[3] = {a, d, e}, two[3] = {a, e, b};
        f.polygon(one, 3, attributes, t, t & 63);
        f.polygon(two, 3, attributes, t, t & 63);
      }
    }
  // Thin spikes in front, as stalagmites: a pixel to a few wide.
  for (int n = 0; n < 300; ++n) {
    const int x = static_cast<int>(any(256)), y = static_cast<int>(any(192)), width = 1 + static_cast<int>(any(4));
    const int height = 5 + static_cast<int>(any(60)), z = static_cast<int>(any(0x800000));
    const Vertex spike[3] = {corner(x, y, z, w_of()), corner(x + width, y + height, z, w_of()), corner(x - width, y + height, z, w_of())};
    const u32 t = texture();
    f.polygon(spike, 3, alpha(any(3) == 0 ? 1 + any(30) : 31) | number(any(64)) | any(3) << 4, t, t & 63);
  }
  // Polygons of ten corners.
  for (int n = 0; n < 20; ++n) {
    const double cx = any(256), cy = any(192), radius = 4 + any(60);
    Vertex ring[10];
    const int z = static_cast<int>(any(0x800000));
    for (int i = 0; i < 10; ++i)
      ring[i] = corner(static_cast<int>(cx + radius * std::cos(i * 0.6283)), static_cast<int>(cy + radius * std::sin(i * 0.6283)),
                       z, w_of());
    const u32 t = texture();
    f.polygon(ring, 10, alpha(31) | number(any(64)), t, t & 63);
  }
}

}  // namespace

TEST(hardware_rasterizer_draws_meshes_as_the_processor_at_1x) {
  std::mt19937 random(7);
  const u32 controls[] = {PolygonRenderer::kAntiAliasing, PolygonRenderer::kEdgeMarking | PolygonRenderer::kAntiAliasing,
                          PolygonRenderer::kEdgeMarking};
  int failed = 0;
  const int scenes = std::getenv("BD_SCENES") != nullptr ? std::atoi(std::getenv("BD_SCENES")) : 12;
  for (int round = 0; round < scenes; ++round) {
    Frame f;
    mesh_scene(f, random, controls[round % 3]);
    const int differ = compare_raster(f, f.r.control(), "mesh");
    if (differ != 0) {
      ++failed;
      std::printf("    scene %d: %zu polygons, %d pixels differ\n", round, f.frame.polygons.size(), differ);
    }
  }
  CHECK(failed == 0);
}

namespace {

// The screen as shown at 1x, all 3D, against the processor's picture with
// six bits as eight, as the DS's screens show them: the number of pixels not
// the same. Where the processor's picture has no alpha, the screen's own
// pixel (black) shows.
int compare_shown(Frame& f) {
  const std::vector<u32> wanted = f.processor();
  const std::vector<u32> shown_pixels = f.graphics_hardware();
  int differ = 0;
  for (std::size_t i = 0; i < wanted.size(); ++i) {
    const bool seen = ((wanted[i] >> 18) & 63) != 0;
    for (unsigned part = 0; part < 3; ++part) {
      const u32 six = (wanted[i] >> (part * 6)) & 63;
      const u32 want = seen ? (six << 2 | six >> 4) : 0;
      if (((shown_pixels[i] >> (part * 8)) & 255) != want) {
        ++differ;
        break;
      }
    }
  }
  return differ;
}

}  // namespace

// At the DS's resolution the graphics hardware shows what the processor
// draws, pixel for pixel, with or without outlines and smoothed edges.
TEST(hardware_shows_the_processor_s_scene_at_1x) {
  std::mt19937 random(2611);
  const u32 controls[] = {0, PolygonRenderer::kAntiAliasing, PolygonRenderer::kEdgeMarking};
  int failed = 0, scenes = 0;
  for (int round = 0; round < 12; ++round) {
    Frame f;
    if (round % 4 == 3) mesh_scene(f, random, controls[round % 3]);
    else random_scene(f, random, controls[round % 3]);
    const int differ = compare_shown(f);
    ++scenes;
    if (differ != 0) {
      ++failed;
      std::printf("    scene %d (control %04x): %d pixels differ\n", round, f.r.control(), differ);
    }
  }
  std::printf("    %d of %d scenes shown the same\n", scenes - failed, scenes);
  CHECK(failed == 0);
}

// A display capture of the scene alone blended with a bank of video memory,
// then shown: five bits a part, blended in sixteenths, as the processor's
// capture keeps it in video memory (nds::Display).
TEST(hardware_captures_as_the_processor_at_1x) {
  std::mt19937 random(907);
  Frame f;
  random_scene(f, random, PolygonRenderer::kAntiAliasing);
  const std::vector<u32> wanted = f.processor();
  f.graphics_hardware();
  bd::nds::CaptureRecipe recipe;
  recipe.source = 2;
  recipe.only_3d = true;
  recipe.weight_first = 7;
  recipe.weight_second = 10;
  // Video memory holds five bits a part; the recipe has them as six.
  recipe.second_pixels.resize(0x10000);
  for (u32& p : recipe.second_pixels) {
    const u32 five = random() & 0x7FFF;
    p = (five & 0x1F) << 1 | ((five >> 5) & 0x1F) << 7 | ((five >> 10) & 0x1F) << 13;
  }
  const std::vector<u32> screen(static_cast<std::size_t>(kWidth) * kHeight, bd::nds::DisplayEngine::kMark3D);
  Hardware3D& h = hardware();
  REQUIRE(h.capture(f.r.scene(), recipe, screen, 77, 1));
  // Shown as its bank is (display mode 2): each line from its row.
  bd::nds::CaptureLines lines;
  for (int y = 0; y < kHeight; ++y) {
    lines.lines[static_cast<std::size_t>(y)].on = true;
    lines.lines[static_cast<std::size_t>(y)].y0 = y * 256;
  }
  const std::vector<u32> shown(screen.size(), bd::nds::DisplayEngine::kCapturedBelow);
  bool failed = false;
  REQUIRE(h.draw(0, shown, nullptr, 77, &lines, 0, 1, failed) != nullptr);
  std::vector<u32> shown_pixels;
  REQUIRE(h.read_screen(0, shown_pixels));
  int differ = 0;
  for (std::size_t i = 0; i < wanted.size(); ++i) {
    for (unsigned part = 0; part < 3; ++part) {
      const u32 first = (wanted[i] >> (part * 6) & 63) >> 1;
      const u32 second = (recipe.second_pixels[i] >> (part * 6) & 63) >> 1;
      const u32 six = std::min<u32>((first * 7 + second * 10) / 16, 31) << 1;
      if (((shown_pixels[i] >> (part * 8)) & 255) != (six << 2 | six >> 4)) {
        ++differ;
        break;
      }
    }
  }
  std::printf("    %d of %zu pixels differ\n", differ, wanted.size());
  CHECK(differ == 0);
}

// Above 1x (the modern effects): a capture blended with the last (the
// battles' motion trail and cross-fades) keeps eight bits a part, not the
// DS's five, so that what fades does not band; less the DS's loss in its
// rounding down, so that a trail fed back frame after frame is as bright as
// the DS's. At 1x it is the DS's (hardware_captures_as_the_processor_at_1x).
TEST(hardware_modern_capture_blend_keeps_the_ds_s_brightness_in_eight_bits) {
  std::mt19937 random(523);
  Frame f;
  const bd::nds::HardwareScene& scene = f.r.build_scene(f.frame, f.video);
  const auto six_of_five = [](u32 five) {
    return (five & 0x1F) << 1 | ((five >> 5) & 0x1F) << 7 | ((five >> 10) & 0x1F) << 13;
  };
  bd::nds::CaptureRecipe recipe;
  recipe.source = 2;
  recipe.weight_first = 7;
  recipe.weight_second = 10;
  recipe.second_pixels.resize(0x10000);
  for (u32& p : recipe.second_pixels) p = six_of_five(random() & 0x7FFF);
  // The first source: a 2D picture, no 3D.
  std::vector<u32> screen(static_cast<std::size_t>(kWidth) * kHeight);
  for (u32& p : screen) p = six_of_five(random() & 0x7FFF);
  Hardware3D& h = hardware();
  REQUIRE(h.capture(scene, recipe, screen, 78, 2));
  bd::nds::CaptureLines lines;
  for (int y = 0; y < kHeight; ++y) {
    lines.lines[static_cast<std::size_t>(y)].on = true;
    lines.lines[static_cast<std::size_t>(y)].y0 = y * 256;
  }
  const std::vector<u32> shown(screen.size(), bd::nds::DisplayEngine::kCapturedBelow);
  bool failed = false;
  REQUIRE(h.draw(0, shown, nullptr, 78, &lines, 0, 2, failed) != nullptr);
  std::vector<u32> pixels;
  REQUIRE(h.read_screen(0, pixels));
  REQUIRE(pixels.size() == screen.size() * 4);
  // The means of what the DS shows and what is shown here (in fives).
  double ds = 0, modern = 0;
  std::size_t between = 0;
  for (std::size_t i = 0; i < screen.size(); ++i)
    for (unsigned part = 0; part < 3; ++part) {
      const u32 first = (screen[i] >> (part * 6) & 63) >> 1, second = (recipe.second_pixels[i] >> (part * 6) & 63) >> 1;
      // Shown as the screen shows a bank: doubled to six bits, then eight.
      const u32 six = std::min<u32>((first * 7 + second * 10) / 16, 31) << 1;
      ds += (six << 2 | six >> 4) * 31.0 / 255.0;
    }
  for (const u32 p : pixels)
    for (unsigned part = 0; part < 3; ++part) {
      const u32 eight = (p >> (part * 8)) & 255;
      modern += eight * 31.0 / 255.0;
      const u32 five = (eight * 31 + 127) / 255, six = five << 1;
      between += eight != (six << 2 | six >> 4) ? 1 : 0;
    }
  ds /= static_cast<double>(screen.size() * 3);
  modern /= static_cast<double>(pixels.size() * 3);
  std::printf("    mean %.3f (the DS's %.3f), %zu of %zu parts between its steps\n", modern, ds, between, pixels.size() * 3);
  CHECK(std::abs(modern - ds) < 0.2);
  CHECK(between * 4 > pixels.size() * 3);
}

// A 2D layer on top blended with the 3D just below it (nds::DisplayEngine::
// kMark3DBelow): by the two weights, as the DS sums them; where the scene
// has no pixel, the 2D layer as it is.
TEST(hardware_blends_a_layer_with_the_3d_below_it_as_the_processor) {
  using bd::nds::DisplayEngine;
  std::mt19937 random(311);
  Frame f;
  random_scene(f, random, 0);
  const std::vector<u32> scene_pixels = f.processor();
  std::vector<u32> screen(static_cast<std::size_t>(kWidth) * kHeight);
  for (u32& p : screen) {
    const u32 weight_top = random() % 17, weight_3d = random() % 17;
    p = (random() & 0x3FFFF) | DisplayEngine::kMark3DBelow | weight_top << DisplayEngine::kMarkFactorShift |
        weight_3d << DisplayEngine::kMarkBelowWeightShift;
  }
  const std::vector<u32> pixels = f.graphics_hardware(1, &screen);
  int differ = 0, blended = 0;
  for (std::size_t i = 0; i < screen.size(); ++i) {
    const u32 p = screen[i], three = scene_pixels[i];
    const u32 weight_top = (p >> DisplayEngine::kMarkFactorShift) & 31, weight_3d = (p >> DisplayEngine::kMarkBelowWeightShift) & 31;
    u32 want = p & 0x3FFFF;
    if (((three >> 18) & 63) != 0) {
      ++blended;
      want = 0;
      for (unsigned shift = 0; shift < 18; shift += 6)
        want |= std::min<u32>((((p >> shift) & 63) * weight_top + ((three >> shift) & 63) * weight_3d) / 16, 63) << shift;
    }
    for (unsigned part = 0; part < 3; ++part)
      // Six bits as eight, the top two again at the bottom.
      if (((pixels[i] >> (part * 8)) & 255) != (((want >> (part * 6)) & 63) << 2 | ((want >> (part * 6)) & 63) >> 4)) {
        ++differ;
        break;
      }
  }
  std::printf("    %d of %zu pixels differ (%d with the 3D)\n", differ, screen.size(), blended);
  CHECK(differ == 0 && blended > 1000);
}

// The 2D pictures the graphics hardware draws (nds/frame_2d.h,
// shaders/engine2d.frag) against the processor's
// (nds::DisplayEngine::draw_line()): pixel for pixel, with the marks for
// the 3D scene. Video memory, palettes, sprites and registers at random,
// the registers and the palette changed from line to line.
namespace {

// How many colours the frame has, and how many pixels are marked for the
// scene.
struct Held {
  std::ptrdiff_t colours = 0, marked = 0;
  std::size_t blocks_changed = 0;  // Of video memory, while the lines were drawn.
};

// With `wide` (the main engine): widescreen, the sides drawn too
// (DisplayEngine::set_sides), and checked against the processor's.
Held random_2d_frame(bool second, std::mt19937& random, std::uint32_t version, bool wide = false) {
  using bd::nds::DisplayEngine;
  VideoMemory video;
  // Every bank as plain memory, filled at random, then placed for the
  // engine: no page with two banks.
  for (unsigned b = 0; b < VideoMemory::kBanks; ++b)
    video.set_control(static_cast<VideoMemory::Bank>(b), VideoMemory::kEnable);
  for (u32 at = 0; at < VideoMemory::kAllSize; at += 4) video.write(0x06800000 + at, 4, static_cast<u32>(random()));
  // Widescreen, every other frame: the backgrounds' banks (A to C) all one
  // byte, but for a few places, so that backgrounds fixed to the screen go
  // on plain on most lines (DisplayEngine::plain_beyond).
  if (wide && random() % 2 == 0) {
    const u32 byte = 1 + random() % 255;
    for (u32 at = 0; at < 0x60000; at += 4) video.write(0x06800000 + at, 4, random() % 512 == 0 ? random() : byte * 0x01010101u);
  }
  const auto place = [&](VideoMemory::Bank bank, unsigned use, unsigned offset) {
    video.set_control(bank, static_cast<std::uint8_t>(VideoMemory::kEnable | use | offset << 3));
  };
  if (!second) {
    place(VideoMemory::kA, 1, 0);
    place(VideoMemory::kB, 1, 1);
    place(VideoMemory::kC, 1, 2);
    place(VideoMemory::kE, 2, 0);
    place(VideoMemory::kF, 4, 0);  // Extended palettes of backgrounds 0 and 1,
    if (random() % 2 != 0) place(VideoMemory::kG, 4, 1);  // of 2 and 3,
    else place(VideoMemory::kG, 5, 0);                   // or of the sprites.
  } else {
    place(VideoMemory::kC, 4, 0);
    place(VideoMemory::kD, 4, 0);
    place(VideoMemory::kH, 2, 0);
    place(VideoMemory::kI, 3, 0);
  }
  std::array<std::uint8_t, 0x400> palette{}, sprites{};
  for (auto& b : palette) b = static_cast<std::uint8_t>(random());
  for (auto& b : sprites) b = static_cast<std::uint8_t>(random());

  // One engine draws, the other records; both are given the same writes.
  const auto which = second ? DisplayEngine::kSub : DisplayEngine::kMain;
  bd::nds::Arm9Io io_drawn, io_recorded;
  DisplayEngine drawn(which, video, palette.data(), sprites.data()), recorded(which, video, palette.data(), sprites.data());
  drawn.attach(io_drawn);
  recorded.attach(io_recorded);
  drawn.set_hardware_3d(true);
  recorded.set_hardware_3d(true);
  drawn.set_sides(wide);
  recorded.set_sides(wide);
  const u32 base = DisplayEngine::kBases[which];
  const auto reg = [&](u32 offset, unsigned size, u32 value) {
    io_drawn.write(base + offset, size, value);
    io_recorded.write(base + offset, size, value);
  };
  const auto control = [&] {
    u32 c = static_cast<u32>(random());
    if (random() % 4 != 0) c = (c & ~(3u << 16)) | 1u << 16;  // Mostly the picture.
    reg(DisplayEngine::kControl, 4, c);
  };
  const auto point = [&] { return static_cast<u32>(static_cast<int>(random() % 0x40000) - 0x20000); };
  const auto some_registers = [&](bool all) {
    const auto maybe = [&] { return all || random() % 6 == 0; };
    if (maybe()) control();
    for (u32 n = 0; n < 4; ++n) {
      // Widescreen: often fixed to the screen (256 across, not scrolled
      // across), which goes on at the sides only plain.
      const bool fixed = wide && random() % 2 == 0;
      if (maybe()) reg(DisplayEngine::kBackgroundControl + 2 * n, 2, random() & (fixed ? ~(1u << 14) : ~0u));
      if (maybe()) reg(DisplayEngine::kScroll + 4 * n, 4, random() & (fixed ? 0xFFFF0000u : ~0u));
    }
    for (u32 n = 0; n < 2; ++n) {
      const u32 at = DisplayEngine::kMatrix + 0x10 * n;
      if (maybe()) reg(at, 4, random());
      if (maybe()) reg(at + 4, 4, random());
      if (maybe()) reg(at + 8, 4, point());
      if (maybe()) reg(at + 12, 4, point());
    }
    if (maybe()) reg(DisplayEngine::kWindowAcross, 4, random());
    if (maybe()) reg(DisplayEngine::kWindowAcross + 4, 4, random() & 0xBFBFBFBF);
    if (maybe()) reg(DisplayEngine::kWindowInside, 4, random());
    if (maybe()) reg(DisplayEngine::kMosaic, 2, random());
    if (maybe()) reg(DisplayEngine::kBlendControl, 4, random());
    if (maybe()) reg(DisplayEngine::kBlendBrightness, 2, random());
    if (maybe()) reg(DisplayEngine::kMasterBrightness, 2, random() % 3 == 0 ? random() : 0);
  };

  bd::nds::Frame2D frame;
  frame.by_hardware = true;
  frame.second_engine = second;
  const auto copy = [](std::vector<std::uint8_t>& copies, const std::uint8_t* memory) {
    const std::size_t n = copies.size();
    if (n == 0 || !std::equal(memory, memory + 0x400, copies.end() - 0x400)) copies.insert(copies.end(), memory, memory + 0x400);
    return static_cast<u32>(copies.size() / 0x400 - 1);
  };
  some_registers(true);
  drawn.start_frame();
  recorded.start_frame();
  // Video memory as the frame begins, and as it changes while the lines are
  // drawn: runs of 256 bytes or fewer, where the engine reads.
  bd::nds::Video2DRecorder recorder;
  REQUIRE(recorder.place(video));
  recorder.begin(video, !second, second);
  const u32 shown_memory = second ? 0x06200000 : 0x06000000;
  for (int line = 0; line < kHeight; ++line) {
    drawn.start_line(line);
    recorded.start_line(line);
    if (line != 0 && random() % 8 == 0) some_registers(false);
    if (random() % 16 == 0) palette[random() % 0x400] = static_cast<std::uint8_t>(random());
    if (random() % 4 == 0) {
      const u32 at = shown_memory + (static_cast<u32>(random()) % 0x20000 & ~3u);
      for (u32 n = 0, words = 1 + random() % 64; n < words; ++n) video.write(at + 4 * n, 4, static_cast<u32>(random()));
    }
    recorder.line(video, static_cast<unsigned>(line));
    drawn.draw_line(line);
    const u32 p = copy(frame.palettes, palette.data()), s = copy(frame.sprites, sprites.data());
    recorded.record_line(line, frame, p, s);
  }

  REQUIRE(recorder.finish() == 0);
  // A new number for every page: the memory is new.
  bd::nds::Video2D video_2d = recorder.video_2d();
  video_2d.versions.assign(VideoMemory::kAllPages, version);

  // Drawn with an empty scene to put in, so that the marks stay.
  Hardware3D& h = hardware();
  Frame empty;
  static std::uint64_t last_serial = 0;
  const bd::nds::HardwareScene* scene = nullptr;
  do scene = &empty.r.build_scene(empty.frame, empty.video);
  while (scene->serial <= last_serial);
  last_serial = scene->serial;
  Hardware3D::Picture picture;
  picture.lines = &frame;
  picture.video = &video_2d;
  bool failed = false;
  REQUIRE(h.draw(0, picture, scene, 0, nullptr, 0, 1, failed) != nullptr);
  std::vector<u32> pixels;
  REQUIRE(h.read_2d(pixels));
  int differ = 0;
  for (std::size_t i = 0; i < pixels.size(); ++i) {
    const u32 c = drawn.screen()[i];
    // As the processor's picture is handed to the graphics hardware with
    // the marks (red's lowest bit the capture's mark alone).
    const u32 wanted = bd::nds::DisplayEngine::for_hardware(c, true);
    if (pixels[i] == wanted) continue;
    if (differ++ < 5)
      std::printf("    (%zu, %zu): %08x, not %08x (control %08x)\n", i % 256, i / 256, pixels[i], wanted,
                  frame.lines[i / 256 * bd::nds::Frame2D::kWords]);
  }
  int side_differ = 0;
  if (wide) {
    // The sides, on the lines that show the picture (else white or black,
    // as the processor's Display has them, not its engine).
    std::vector<u32> sides;
    REQUIRE(h.read_sides(sides));
    constexpr std::size_t kAcross = 2 * DisplayEngine::kSideColumns;
    REQUIRE(sides.size() == drawn.side_shown().size());
    for (std::size_t i = 0; i < sides.size(); ++i) {
      const std::size_t y = i / kAcross;
      if (((frame.lines[y * bd::nds::Frame2D::kWords] >> DisplayEngine::kDisplayModeShift) & 3) != 1) continue;
      const u32 wanted = DisplayEngine::for_hardware(drawn.side_shown()[i], true);
      if (sides[i] == wanted) continue;
      if (side_differ++ < 5)
        std::printf("    side (%zu, %zu): %08x, not %08x (control %08x, backgrounds %08x %08x, plain %02x)\n", i % kAcross, y,
                    sides[i], wanted, frame.lines[y * bd::nds::Frame2D::kWords], frame.lines[y * bd::nds::Frame2D::kWords + 1],
                    frame.lines[y * bd::nds::Frame2D::kWords + 2], frame.lines[y * bd::nds::Frame2D::kWords + 23] >> 8);
    }
    std::vector<u32> kinds(drawn.side_shown());
    std::sort(kinds.begin(), kinds.end());
    int plain_lines = 0;
    for (int y = 0; y < kHeight; ++y)
      plain_lines += (frame.lines[static_cast<std::size_t>(y) * bd::nds::Frame2D::kWords + 23] >> 8) != 0 ? 1 : 0;
    std::printf("    sides: %d of %zu pixels differ (%td colours, %d lines with a background that goes on plain)\n",
                side_differ, sides.size(), std::unique(kinds.begin(), kinds.end()) - kinds.begin(), plain_lines);
  }
  CHECK(side_differ == 0);
  std::vector<u32> colours(drawn.screen());
  std::sort(colours.begin(), colours.end());
  const auto marked = std::count_if(colours.begin(), colours.end(), [](u32 c) { return c >> 24 != 0; });
  const auto kinds = std::unique(colours.begin(), colours.end()) - colours.begin();
  const std::size_t blocks_changed = video_2d.changed.size() / bd::nds::Video2D::kBlockSize;
  std::printf("    %s engine: %d of %zu pixels differ (%td colours, %td pixels marked, %zu palettes, %zu blocks changed)\n",
              second ? "second" : "main", differ, pixels.size(), kinds, marked, frame.palettes.size() / 0x400,
              blocks_changed);
  CHECK(differ == 0);
  return {kinds, marked, blocks_changed};
}

}  // namespace

TEST(hardware_2d_pictures_as_the_processor_draws_them) {
  hardware();
  std::mt19937 random(2203);
  // That the frames have much in them: colours, marks for the scene, and
  // video memory changed while the lines were drawn.
  int full = 0, with_marks = 0, with_changes = 0;
  for (std::uint32_t n = 1; n <= 36; ++n) {
    const Held held = random_2d_frame(n % 3 == 0, random, n);
    full += held.colours > 100 ? 1 : 0;
    with_marks += held.marked != 0 ? 1 : 0;
    with_changes += held.blocks_changed >= 20 ? 1 : 0;
  }
  CHECK(full >= 30 && with_marks >= 3 && with_changes >= 30);
}

// Widescreen: the main engine's sides as the graphics hardware draws them
// (engine2d.frag's side pass) against the processor's (DisplayEngine::
// set_sides): every background that goes on there, the sprites that reach
// past the screen's edge, the windows, effects and marks, pixel for pixel.
TEST(hardware_2d_sides_as_the_processor_draws_them) {
  Hardware3D& h = hardware();
  std::mt19937 random(4409);
  for (const bd::nds::WideAspect aspect : kAspects) {
    h.set_wide(aspect);
    for (std::uint32_t n = 1; n <= 16; ++n) random_2d_frame(false, random, 100 + n, true);
  }
  h.set_wide(bd::nds::kNotWide);
}

// Widescreen: the scene from the wide frame, drawn wider, with the DS's
// 256 columns in the middle (at 1x 43 columns on each side at 16:9, 26 at
// 16:10): there the 2D picture with the scene put in where marked; at the
// sides the scene on the lines that show it, black on the others.
TEST(hardware_draws_a_wide_scene_with_the_screen_in_the_middle) {
  Hardware3D& h = hardware();
  CHECK(Hardware3D::picture_width(1, bd::nds::kWide16x9) == 342 &&
        Hardware3D::picture_width(3, bd::nds::kWide16x9) == 1026 &&
        Hardware3D::picture_width(4, bd::nds::kNotWide) == 1024);
  CHECK(Hardware3D::picture_width(1, bd::nds::kWide16x10) == 308 &&
        Hardware3D::picture_width(4, bd::nds::kWide16x10) == 1232);
  Frame f;
  // Red with perspective from past the left edge to the middle of the DS's
  // screen, at w = 2 (so not flat).
  const u32 red = 63;
  f.polygon({Frame::vertex(-43, 0, red, 0x100000, 2 * kOne), Frame::vertex(-43, 192, red, 0x100000, 2 * kOne),
             Frame::vertex(128, 192, red, 0x100000, 2 * kOne), Frame::vertex(128, 0, red, 0x100000, 2 * kOne)},
            kOpaque | number(1));
  // The top half shows the 3D; the bottom half is a blue 2D layer.
  std::vector<u32> screen(static_cast<std::size_t>(kWidth) * kHeight, bd::nds::DisplayEngine::kMark3D);
  for (std::size_t i = screen.size() / 2; i < screen.size(); ++i) screen[i] = 63u << 12;
  for (const bd::nds::WideAspect aspect : kAspects) {
    h.set_wide(aspect);
    for (const int scale : {1, 3, 4}) {
      static std::uint64_t last_serial = 0;
      const bd::nds::HardwareScene* scene = nullptr;
      do scene = &f.r.build_scene(f.frame, f.video, true);
      while (scene->serial <= last_serial);
      last_serial = scene->serial;
      CHECK(scene->wide);
      bool failed = false;
      REQUIRE(h.draw(0, screen, scene, 0, nullptr, 0, scale, failed) != nullptr && !failed);
      std::vector<u32> pixels;
      REQUIRE(h.read_screen(0, pixels));
      const int width = Hardware3D::picture_width(scale, aspect), left = (width - kWidth * scale) / 2;
      REQUIRE(pixels.size() == static_cast<std::size_t>(width) * kHeight * scale);
      const auto at = [&](int x, int y) { return pixels[static_cast<std::size_t>(y * scale) * width + x] & 0xFFFFFF; };
      // The DS's column 127 is red, 128 not: the screen is exactly the middle.
      CHECK(at(left + 127 * scale, 10) == 0x0000FF && at(left + 128 * scale, 10) == 0);
      // The left side shows the scene on the lines with 3D, black elsewhere.
      CHECK(at(0, 10) == 0x0000FF && at(left - 1, 10) == 0x0000FF);
      CHECK(at(0, 150) == 0 && at(left - 1, 150) == 0 && at(left, 150) == 0xFF0000);
      // The right side: past the red polygon, nothing.
      CHECK(at(width - 1, 10) == 0 && at(width - 1, 150) == 0);
    }
    // Where outlines are looked for: across all of a wide picture.
    const int left = (Hardware3D::picture_width(1, aspect) - kWidth) / 2;
    const std::array<u32, 4> area = Hardware3D::outline_area(f.r.scene(), {0, 0, 256, 96}, 1, aspect);
    CHECK(area[0] == 0 && static_cast<int>(area[2]) >= left + 127 && static_cast<int>(area[2]) <= left + 130 &&
          area[3] <= 98);
  }
  h.set_wide(bd::nds::kNotWide);
}

namespace {

using Scroll3D = std::array<std::int16_t, 192>;

// A scroll of the 3D layer for each line: small and large, both ways, the
// largest each way, and none.
Scroll3D some_scrolls() {
  const std::int16_t kinds[] = {0, 1, -1, 3, -7, 12, -40, 100, -255, 255, -256, 17, 0, -2};
  Scroll3D scroll{};
  for (std::size_t y = 0; y < scroll.size(); ++y) scroll[y] = kinds[(y * 5 + y / 7) % std::size(kinds)];
  return scroll;
}

// `scene` put into `screen` as the screen shows it at `scale` (in the
// aspect set), moved by `scroll` (null: not moved).
std::vector<u32> shown_scrolled(const bd::nds::HardwareScene& scene, const std::vector<u32>& screen, int scale,
                                const Scroll3D* scroll) {
  Hardware3D& h = hardware();
  Hardware3D::Picture picture;
  picture.pixels = &screen;
  picture.scroll_3d = scroll;
  bool failed = false;
  REQUIRE(h.draw(0, picture, &scene, 0, nullptr, 0, scale, failed) != nullptr && !failed);
  std::vector<u32> pixels;
  REQUIRE(h.read_screen(0, pixels));
  return pixels;
}

}  // namespace

// The 3D layer moved across by background 0's scroll (BG0HOFS), line by
// line (nds::DisplayEngine::scroll_3d()): at 1x, pixel for pixel as the
// processor's picture moved as the DS moves it, under 2D pixels that stay
// where they are; past the picture's edge the 3D layer is empty (what is
// under it shows), never repeated.
TEST(hardware_moves_the_scene_by_the_3d_layer_s_scroll_as_the_processor_at_1x) {
  std::mt19937 random(4417);
  const Scroll3D scroll = some_scrolls();
  const u32 controls[] = {0, PolygonRenderer::kAntiAliasing, PolygonRenderer::kEdgeMarking};
  // A 2D column of blue every fifth column, over the 3D; the rest shows the
  // 3D over black.
  const u32 blue = 63u << 12;
  std::vector<u32> screen(static_cast<std::size_t>(kWidth) * kHeight, bd::nds::DisplayEngine::kMark3D);
  for (std::size_t i = 0; i < screen.size(); ++i)
    if (i % kWidth % 5 == 0) screen[i] = blue;
  int failed = 0;
  for (int round = 0; round < 3; ++round) {
    Frame f;
    random_scene(f, random, controls[round]);
    const std::vector<u32> wanted = f.processor();
    const std::vector<u32> pixels = shown_scrolled(f.fresh_scene(), screen, 1, &scroll);
    int differ = 0;
    for (int y = 0; y < kHeight; ++y)
      for (int x = 0; x < kWidth; ++x) {
        const std::size_t i = static_cast<std::size_t>(y * kWidth + x);
        const int from = x + scroll[static_cast<std::size_t>(y)];
        u32 want = 0;
        if (x % 5 == 0) {
          want = blue;
        } else if (from >= 0 && from < kWidth) {
          const u32 p = wanted[static_cast<std::size_t>(y * kWidth + from)];
          want = ((p >> 18) & 63) != 0 ? p & 0x3FFFF : 0;
        }
        for (unsigned part = 0; part < 3; ++part) {
          const u32 six = (want >> (part * 6)) & 63;
          if (((pixels[i] >> (part * 8)) & 255) != (six << 2 | six >> 4)) {
            ++differ;
            break;
          }
        }
      }
    if (differ != 0) {
      ++failed;
      std::printf("    scene %d: %d pixels differ\n", round, differ);
    }
  }
  CHECK(failed == 0);
}

// Above 1x and in widescreen: moved by scale times the scroll in the
// picture's pixels, its outlines and all. A wide scene is moved as a whole:
// its side comes in over the DS's 256 columns, and the 3D layer is empty
// only past the wide picture's edge.
TEST(hardware_moves_the_scene_by_scale_times_the_scroll_and_a_wide_scene_whole) {
  Hardware3D& h = hardware();
  const Scroll3D scroll = some_scrolls();
  const std::vector<u32> screen(static_cast<std::size_t>(kWidth) * kHeight, bd::nds::DisplayEngine::kMark3D);
  const bd::nds::WideAspect aspects[] = {bd::nds::kNotWide, bd::nds::kWide16x9, bd::nds::kWide16x10};
  for (const bd::nds::WideAspect aspect : aspects) {
    h.set_wide(aspect);
    for (const int scale : {1, 4}) {
      if (!aspect.wide() && scale == 1) continue;  // As the processor (above).
      std::mt19937 random(733);
      Frame f;
      random_scene(f, random, PolygonRenderer::kEdgeMarking);
      // Behind it, from past the wide picture's left edge to past its
      // right, red to green across.
      f.polygon({Frame::vertex(-90, 0, 63, 0xFFF000, 2 * kOne), Frame::vertex(-90, 192, 63, 0xFFF000, 2 * kOne),
                 Frame::vertex(346, 192, 63u << 6, 0xFFF000, 2 * kOne), Frame::vertex(346, 0, 63u << 6, 0xFFF000, 2 * kOne)},
                kOpaque | number(1));
      const bd::nds::HardwareScene& scene = f.fresh_scene(aspect.wide());
      const std::vector<u32> still = shown_scrolled(scene, screen, scale, nullptr);
      const std::vector<u32> moved = shown_scrolled(scene, screen, scale, &scroll);
      const int width = Hardware3D::picture_width(scale, aspect), left = (width - kWidth * scale) / 2;
      REQUIRE(moved.size() == static_cast<std::size_t>(width) * kHeight * scale);
      int differ = 0, side_in = 0;
      for (int y = 0; y < kHeight * scale; ++y) {
        const int by = scroll[static_cast<std::size_t>(y / scale)] * scale;
        for (int x = 0; x < width; ++x) {
          const int from = x + by;
          const u32 want = from >= 0 && from < width ? still[static_cast<std::size_t>(y * width + from)] & 0xFFFFFF : 0;
          const u32 got = moved[static_cast<std::size_t>(y * width + x)] & 0xFFFFFF;
          differ += got != want ? 1 : 0;
          // The DS's last columns showing the wide scene's right side.
          if (aspect.wide() && by > 0 && x >= left + (kWidth * scale) - by && x < left + kWidth * scale && got != 0)
            ++side_in;
        }
      }
      std::printf("    %s at %dx: %d of %zu pixels differ; %d of the side's come in\n",
                  std::string(aspect.name()).c_str(), scale, differ, moved.size(), side_in);
      CHECK(differ == 0);
      CHECK(!aspect.wide() || side_in > 0);
    }
  }
  h.set_wide(bd::nds::kNotWide);
}

// A display capture of the 3D alone takes the scene moved as the screen
// shows it, as the DS's does (melonDS's GetLine serves both).
TEST(hardware_captures_the_scene_moved_by_the_3d_layer_s_scroll_at_1x) {
  std::mt19937 random(611);
  Frame f;
  random_scene(f, random, PolygonRenderer::kAntiAliasing);
  const std::vector<u32> wanted = f.processor();
  f.graphics_hardware();
  bd::nds::CaptureRecipe recipe;
  recipe.source = 0;
  recipe.only_3d = true;
  recipe.scroll_3d = some_scrolls();
  const std::vector<u32> screen(static_cast<std::size_t>(kWidth) * kHeight, bd::nds::DisplayEngine::kMark3D);
  Hardware3D& h = hardware();
  REQUIRE(h.capture(f.r.scene(), recipe, screen, 79, 1));
  bd::nds::CaptureLines lines;
  for (int y = 0; y < kHeight; ++y) {
    lines.lines[static_cast<std::size_t>(y)].on = true;
    lines.lines[static_cast<std::size_t>(y)].y0 = y * 256;
  }
  const std::vector<u32> shown(screen.size(), bd::nds::DisplayEngine::kCapturedBelow);
  bool failed = false;
  REQUIRE(h.draw(0, shown, nullptr, 79, &lines, 0, 1, failed) != nullptr);
  std::vector<u32> pixels;
  REQUIRE(h.read_screen(0, pixels));
  int differ = 0;
  for (int y = 0; y < kHeight; ++y)
    for (int x = 0; x < kWidth; ++x) {
      const int from = x + recipe.scroll_3d[static_cast<std::size_t>(y)];
      const u32 p = from >= 0 && from < kWidth ? wanted[static_cast<std::size_t>(y * kWidth + from)] : 0;
      for (unsigned part = 0; part < 3; ++part) {
        const u32 six = ((p >> (part * 6) & 63) >> 1) << 1;
        if (((pixels[static_cast<std::size_t>(y * kWidth + x)] >> (part * 8)) & 255) != (six << 2 | six >> 4)) {
          ++differ;
          break;
        }
      }
    }
  std::printf("    %d of %zu pixels differ\n", differ, wanted.size());
  CHECK(differ == 0);
}

// A picture made larger than the window shows it is made smaller by
// averaging: at a quarter, each pixel the mean of its 4 by 4.
TEST(hardware_downscales_a_picture_by_averaging) {
  Hardware3D& h = hardware();
  Frame f;
  f.control(PolygonRenderer::kEdgeMarking);
  cave(f);
  const std::vector<u32> large = f.graphics_hardware(4);
  SDL_Texture* small = h.downscaled(0, 0, 1024, 256, 192);
  REQUIRE(small != nullptr);
  std::vector<u32> pixels;
  REQUIRE(h.read_downscaled(0, pixels) && pixels.size() == static_cast<std::size_t>(kWidth) * kHeight);
  int differ = 0;
  for (int y = 0; y < kHeight; ++y)
    for (int x = 0; x < kWidth; ++x)
      for (unsigned part = 0; part < 3; ++part) {
        int sum = 0;
        for (int j = 0; j < 4; ++j)
          for (int i = 0; i < 4; ++i)
            sum += static_cast<int>((large[static_cast<std::size_t>(y * 4 + j) * 1024 + x * 4 + i] >> (8 * part)) & 255);
        const int got = static_cast<int>((pixels[static_cast<std::size_t>(y) * kWidth + x] >> (8 * part)) & 255);
        if (std::abs(got - sum / 16) > 1) ++differ;
      }
  CHECK(differ == 0);
}

namespace {

// Smoothed textures (PolygonRenderer::TextureFilter::Bilinear) as the
// triangles draw them above 1x: a quad over the whole screen, 16 pixels a
// texel, of an 8 by 8 texture, and the colour each pixel should have, mixed
// from the four texels around its middle in floating point. No other
// polygon goes on from the quad's sides: texels wholly past them are not
// mixed in (nds/texture_filter.h).
struct SmoothCase {
  u32 format;        // 7 (direct colours, top bit: there) or 6 (five bits of alpha).
  u32 repeat_flip;   // Bits 16 to 19 of the texture word.
  bool alpha_test;
  u32 reference;     // The alpha test's, five bits.
  bool three_point = false;  // TextureFilter::ThreePoint, not Bilinear.
};

constexpr u32 kGrey15 = 16 | 16 << 5 | 16 << 10;
u32 six(u32 c5) { return c5 == 0 ? 0 : c5 * 2 + 1; }

void smooth_case(const SmoothCase& c) {
  Frame f;
  std::mt19937 random(2600 + c.format * 16 + c.repeat_flip);
  const auto any = [&](u32 below) { return static_cast<u32>(random() % below); };
  // The texture at 0, eight colours (format 6) in the palette at 0, and a
  // neighbour in the atlas: a texture of bright red at 0x200.
  std::array<std::array<float, 4>, 64> texels{};  // Six bits each: red, green, blue, alpha.
  std::array<u32, 8> palette{};
  for (u32& p : palette) p = (8 + any(24)) | (8 + any(24)) << 5 | (8 + any(24)) << 10;
  palette[0] = 0;  // Black, where alpha is 0: it must not darken what is near.
  f.video.set_control(VideoMemory::kA, VideoMemory::kEnable);
  f.video.set_control(VideoMemory::kE, VideoMemory::kEnable);
  for (u32 i = 0; i < 64; ++i) {
    u32 rgb = 0, a5 = 31;
    if (c.format == 7) {
      rgb = (8 + any(24)) | (8 + any(24)) << 5 | (8 + any(24)) << 10;
      if (any(5) == 0) a5 = 0;
      f.video.write(0x06800000 + i * 2, 2, rgb | (a5 != 0 ? 0x8000u : 0u));
    } else {
      const u32 index = any(8);
      a5 = index == 0 ? 0 : any(4) == 0 ? 31 : any(32);
      rgb = palette[index];
      f.video.write(0x06800000 + i, 1, index | a5 << 3);
    }
    texels[i] = {static_cast<float>(six(rgb & 31)), static_cast<float>(six((rgb >> 5) & 31)),
                 static_cast<float>(six((rgb >> 10) & 31)), static_cast<float>(six(a5))};
  }
  for (u32 i = 0; i < 64; ++i) f.video.write(0x06800200 + i * 2, 2, 0x801F);
  for (u32 i = 0; i < 8; ++i) f.video.write(0x06880000 + i * 2, 2, palette[i]);
  f.video.set_control(VideoMemory::kA, VideoMemory::kEnable | 3);
  f.video.set_control(VideoMemory::kE, VideoMemory::kEnable | 3);
  f.control(PolygonRenderer::kTextures | PolygonRenderer::kAlphaBlending | (c.alpha_test ? PolygonRenderer::kAlphaTest : 0u));
  f.io.write(PolygonRenderer::kAlphaTestReference, 2, c.reference);
  f.io.write(PolygonRenderer::kClearColour, 4, kGrey15 | 31u << 16);
  f.r.set_texture_filter(c.three_point ? PolygonRenderer::TextureFilter::ThreePoint
                                        : PolygonRenderer::TextureFilter::Bilinear);

  // s from -4 texels at the left to 12 at the right, t from -2 at the top
  // to 10 at the bottom (sixteenths of a texel).
  const auto corner = [](int x, int y, int s, int t) {
    Vertex v = Frame::vertex(x, y, 0x3FFFF, 0x400000);
    v.s = static_cast<std::int16_t>(s);
    v.t = static_cast<std::int16_t>(t);
    return v;
  };
  const Vertex quad[4] = {corner(0, 0, -64, -32), corner(0, 192, -64, 160), corner(256, 192, 192, 160),
                          corner(256, 0, 192, -32)};
  f.polygon(quad, 4, kOpaque | number(1), c.format << 26 | c.repeat_flip, 0);
  // The neighbour, behind and small: in the atlas, not on the pixels looked at.
  const Vertex small[3] = {corner(0, 0, 0, 0), corner(0, 2, 0, 16), corner(2, 0, 16, 0)};
  f.polygon(small, 3, kOpaque | number(2), 7u << 26 | (0x200 >> 3), 0);

  constexpr int kScale = 2;
  const std::vector<u32> pixels = f.graphics_hardware(kScale);
  const bool repeat_s = (c.repeat_flip & (1u << 16)) != 0, repeat_t = (c.repeat_flip & (1u << 17)) != 0;
  const bool flip_s = (c.repeat_flip & (1u << 18)) != 0, flip_t = (c.repeat_flip & (1u << 19)) != 0;
  const auto wrap = [](int v, bool repeat, bool flip) {
    if (!repeat) return std::clamp(v, 0, 7);
    if (flip && (v & 8) != 0) v = -1 - v;
    return v & 7;
  };
  int looked = 0, wrong = 0;
  for (int y = 1; y < 192 * kScale; y += 7) {
    for (int x = 3; x < 256 * kScale; x += 11) {
      if (x < 4 * kScale && y < 4 * kScale) continue;  // The neighbour.
      const double s = -4.0 + 16.0 * (x + 0.5) / kScale / 256.0, t = -2.0 + 12.0 * (y + 0.5) / kScale / 192.0;
      const double ss = s - 0.5, tt = t - 0.5;
      const int s0 = static_cast<int>(std::floor(ss)), t0 = static_cast<int>(std::floor(tt));
      const double fs = ss - s0, ft = tt - t0;
      // Too near a texel's edge for floating point to agree on which side
      // (or, three-point, the line between the halves of the square).
      if (std::abs(fs - 0.5) > 0.47 || std::abs(ft - 0.5) > 0.47) continue;
      if (c.three_point && std::abs(fs + ft - 1.0) < 0.03) continue;
      const bool upper = fs + ft >= 1.0;
      const double three[4] = {upper ? 0.0 : 1 - fs - ft, upper ? 1 - ft : fs, upper ? 1 - fs : ft, upper ? fs + ft - 1 : 0.0};
      double parts[3] = {0, 0, 0}, sum = 0, whole = 0;
      for (int i = 0; i < 4; ++i) {
        const int ts = s0 + i % 2, tv = t0 + i / 2;
        // The quad's texels: s from -4 to 12, t from -2 to 10.
        if (ts < -4 || ts >= 12 || tv < -2 || tv >= 10) continue;
        const auto& texel = texels[static_cast<std::size_t>(wrap(tv, repeat_t, flip_t) * 8 + wrap(ts, repeat_s, flip_s))];
        const double w = c.three_point ? three[i] : (i % 2 != 0 ? fs : 1 - fs) * (i / 2 != 0 ? ft : 1 - ft);
        if (w <= 0) continue;
        const double weight = c.format == 6 ? w * texel[3] / 63.0 : (texel[3] > 0 ? w : 0.0);
        for (int p = 0; p < 3; ++p) parts[p] += weight * texel[static_cast<std::size_t>(p)];
        sum += weight;
        whole += w;
      }
      double alpha = c.format == 6 ? sum / whole : (sum >= 0.5 * whole ? 1.0 : 0.0);
      if (c.format != 6 && std::abs(sum - 0.5 * whole) < 0.03) continue;
      bool drawn = alpha > 0;
      if (c.alpha_test) {
        const double threshold = (c.reference * 2 + 1.5) / 63.0;
        if (std::abs(alpha - threshold) < 1.5 / 63.0) continue;
        drawn = alpha >= threshold;
      }
      ++looked;
      const u32 got = pixels[static_cast<std::size_t>(y * 256 * kScale + x)];
      bool same = true;
      for (int p = 0; p < 3; ++p) {
        const double grey = 33.0;
        const double colour = drawn && sum > 0 ? parts[p] / sum * alpha + grey * (1 - alpha) : grey;
        const double want = colour * 255.0 / 63.0;
        same = same && std::abs(want - static_cast<double>((got >> (p * 8)) & 255)) <= 5.0;
      }
      if (!same && wrong++ < 4)
        std::printf("    format %u at %d,%d (s %.2f t %.2f): got %06x\n", c.format, x, y, s, t, got & 0xFFFFFF);
    }
  }
  CHECK(looked > 500);
  CHECK(wrong == 0);
}

}  // namespace

// Repeated, mirrored and held at the edge, each across and down on its
// own; never mixed with a neighbour in the atlas.
TEST(hardware_smooths_textures_with_the_texture_s_own_wrapping) {
  for (const u32 repeat_flip : {0u, 1u << 16 | 1u << 18, 1u << 16 | 1u << 17, 1u << 17 | 1u << 19, 0xFu << 16})
    smooth_case({7, repeat_flip, false, 0});
}

// Texels that are not there (alpha 0, or a colour 0 of a palette) do not
// darken those that are: colours are mixed by their alpha, and the alpha
// test then takes the mixed alpha.
TEST(hardware_smooths_cut_out_textures_without_dark_edges) {
  smooth_case({6, 0xFu << 16, false, 0});
  smooth_case({6, 1u << 16 | 1u << 18, true, 14});
  smooth_case({7, 1u << 17, true, 20});
}

// The N64's three-point filter, as the triangles draw it: the three
// corners of the half of the texels' square a point is in, by its place in
// that triangle; cut-out textures as the bilinear filter has them.
TEST(hardware_mixes_three_texels_as_the_n64) {
  smooth_case({7, 0xFu << 16, false, 0, true});
  smooth_case({7, 1u << 16 | 1u << 17, false, 0, true});
  smooth_case({6, 0xFu << 16, false, 0, true});
  smooth_case({7, 1u << 17, true, 20, true});
}

// At 1x the rasterizer draws smoothed textures as the processor does,
// pixel for pixel: bilinear and three-point, each polygon with its seams.
TEST(hardware_rasterizer_smooths_textures_as_the_processor_at_1x) {
  for (const auto filter : {PolygonRenderer::TextureFilter::Bilinear, PolygonRenderer::TextureFilter::ThreePoint}) {
    std::mt19937 random(20261125);
    int failed = 0;
    constexpr int kScenes = 24;
    for (int round = 0; round < kScenes; ++round) {
      Frame f;
      f.r.set_texture_filter(filter);
      random_scene(f, random, round % 2 == 0 ? PolygonRenderer::kEdgeMarking : PolygonRenderer::kAntiAliasing);
      if (compare_raster(f, f.r.control(), "smooth") != 0) ++failed;
    }
    std::printf("    %s: %d of %d scenes drawn the same\n",
                filter == PolygonRenderer::TextureFilter::Bilinear ? "bilinear" : "three-point", kScenes - failed, kScenes);
    CHECK(failed == 0);
  }
}

// Two pictures side by side in one 16 by 16 texture, picture A (s 0 to 7,
// no red) and picture B (s 8 to 15, all red), each on a quad of its own:
// A on the left half of the screen, s 0 to 8; B on the right, s 16 to 8.
// The quads meet in the middle, where their texture coordinates do not go
// on from each other. Smoothed, bilinear or three-point, by the processor
// and the rasterizer at 1x and by the triangles at 4x, repeated, mirrored
// or held at the edge: A's pixels have no red in them (none of B's texels,
// nor, repeated, of the texture's far side), and B's nothing but red.
TEST(smoothed_textures_never_mix_in_texels_past_a_seam) {
  for (const u32 repeat_flip : {0u, 3u << 16, 0xFu << 16}) {
    for (const auto filter : {PolygonRenderer::TextureFilter::Bilinear, PolygonRenderer::TextureFilter::ThreePoint}) {
      Frame f;
      std::mt19937 random(31 + repeat_flip);
      f.video.set_control(VideoMemory::kA, VideoMemory::kEnable);
      for (u32 t = 0; t < 16; ++t)
        for (u32 s = 0; s < 16; ++s) {
          const u32 colour = s < 8 ? (8 + random() % 24) << 5 | (8 + random() % 24) << 10 : 31u;
          f.video.write(0x06800000 + (t * 16 + s) * 2, 2, colour | 0x8000u);
        }
      f.video.set_control(VideoMemory::kA, VideoMemory::kEnable | 3);
      f.control(PolygonRenderer::kTextures);
      f.io.write(PolygonRenderer::kClearColour, 4, 31u << 16);
      f.r.set_texture_filter(filter);
      const auto corner = [](int x, int y, int s, int t) {
        Vertex v = Frame::vertex(x, y, 0x3FFFF, 0x400000);
        v.s = static_cast<std::int16_t>(s * 16);
        v.t = static_cast<std::int16_t>(t * 16);
        return v;
      };
      const u32 texture = 7u << 26 | 1u << 20 | 1u << 23 | repeat_flip;
      const Vertex a[4] = {corner(0, 0, 0, 0), corner(0, 192, 0, 16), corner(128, 192, 8, 16), corner(128, 0, 8, 0)};
      const Vertex b[4] = {corner(128, 0, 16, 0), corner(128, 192, 16, 16), corner(256, 192, 8, 16), corner(256, 0, 8, 0)};
      f.polygon(a, 4, kOpaque | number(1), texture);
      f.polygon(b, 4, kOpaque | number(2), texture);
      // Parts of eight bits; the processor's six are made eight.
      const auto look = [&](const std::vector<u32>& pixels, int scale, bool six, const char* what) {
        int foreign = 0;
        for (int y = 0; y < 192 * scale; ++y)
          for (int x = 0; x < 256 * scale; ++x) {
            const u32 p = pixels[static_cast<std::size_t>(y * 256 * scale + x)];
            const int red = six ? shown(p, 0) : static_cast<int>(p & 255);
            const int green = six ? shown(p, 6) : static_cast<int>((p >> 8) & 255);
            const int blue = six ? shown(p, 12) : static_cast<int>((p >> 16) & 255);
            const bool left = x < 128 * scale;
            if (left ? red > 0 : green > 0 || blue > 0) {
              if (foreign++ < 3)
                std::printf("    %s, %s, wrap %x: at %d,%d red %d green %d blue %d\n", what,
                            filter == PolygonRenderer::TextureFilter::Bilinear ? "bilinear" : "three-point",
                            repeat_flip >> 16, x, y, red, green, blue);
            }
          }
        CHECK(foreign == 0);
      };
      look(f.processor(), 1, true, "processor");
      look(f.graphics_hardware(1), 1, false, "rasterizer");
      look(f.graphics_hardware(4), 4, false, "triangles at 4x");
    }
  }
}

namespace {

// A main engine's picture made by hand for the graphics hardware: bank A as
// its backgrounds' memory (0x06000000), a palette, and the registers of
// each line.
struct Handmade2D {
  VideoMemory video;
  std::array<std::uint8_t, 0x400> palette{};
  bd::nds::Frame2D frame;
  bd::nds::Video2D video_2d;

  Handmade2D() {
    video.set_control(VideoMemory::kA, static_cast<std::uint8_t>(VideoMemory::kEnable | 1));
    frame.by_hardware = true;
    frame.palettes.assign(palette.begin(), palette.end());
    frame.sprites.assign(0x400, 0);
  }
  // Background palette entry `n` as five bits a part.
  void colour(unsigned n, u32 five) {
    palette[2 * n] = static_cast<std::uint8_t>(five);
    palette[2 * n + 1] = static_cast<std::uint8_t>(five >> 8);
  }
  // Every line's register `word`.
  void all(int word, u32 value) {
    for (int y = 0; y < kHeight; ++y) frame.lines[static_cast<std::size_t>(y) * bd::nds::Frame2D::kWords + word] = value;
  }
  u32& at(int line, int word) { return frame.lines[static_cast<std::size_t>(line) * bd::nds::Frame2D::kWords + word]; }
  // Drawn (wide if the hardware is), with no scene unless one is given; a
  // kept capture put in as `lines` say.
  std::vector<u32> draw(std::uint64_t capture = 0, const bd::nds::CaptureLines* lines = nullptr,
                        const bd::nds::HardwareScene* scene = nullptr) {
    frame.palettes.assign(palette.begin(), palette.end());
    bd::nds::Video2DRecorder recorder;
    REQUIRE(recorder.place(video));
    recorder.begin(video, true, false);
    for (unsigned y = 0; y < kHeight; ++y) recorder.line(video, y);
    REQUIRE(recorder.finish() == 0);
    video_2d = recorder.video_2d();
    static std::uint32_t version = 1000;
    video_2d.versions.assign(VideoMemory::kAllPages, ++version);
    Hardware3D& h = hardware();
    Hardware3D::Picture picture;
    picture.lines = &frame;
    picture.video = &video_2d;
    bool failed = false;
    REQUIRE(h.draw(0, picture, scene, capture, lines, 0, 1, failed) != nullptr && !failed);
    std::vector<u32> pixels;
    REQUIRE(h.read_screen(0, pixels));
    REQUIRE(pixels.size() == static_cast<std::size_t>(Hardware3D::picture_width(1, h.aspect())) * kHeight);
    return pixels;
  }
};

// Five bits a part as the screen shows them: eight bits a part, from six
// (the top two bits again at the bottom).
u32 shown_colour(u32 five) {
  const auto eight = [](u32 f) { return (f << 3) | (f >> 3); };
  return eight(five & 31) | eight((five >> 5) & 31) << 8 | eight((five >> 10) & 31) << 16;
}

}  // namespace

// Widescreen, the graphics hardware's 2D: a tiled background under the text
// goes on past the DS's 256 columns at the same scroll, as its map repeats;
// the text layer on top (a bar across the whole screen) and sprites do not.
namespace {

// Background 3 tiled, scrolled 4 across, priority 3, under a text bar on
// tile row 10 (background 1, priority 0).
void tiles_under_a_bar(Handmade2D& m) {
  // Tiles 1 to 32 each of one colour (256 colours a tile), entry k + 1 a
  // colour a little different from the next; 40 the text bar's.
  for (u32 tile = 1; tile <= 40; ++tile)
    for (u32 i = 0; i < 64; i += 4) m.video.write(0x06000000 + tile * 64 + i, 4, tile * 0x01010101u);
  for (unsigned n = 1; n <= 40; ++n) m.colour(n, (n & 31) | ((31 - (n & 31)) << 10) | (n == 40 ? 0x3E0u : 0u));
  // Background 3: map at 0x8000, 256 across, tile (column % 32) + 1 at
  // every row; priority 3. Background 1: map at 0xA000, the bar on tile
  // row 10; priority 0.
  for (u32 row = 0; row < 32; ++row)
    for (u32 column = 0; column < 32; ++column) {
      m.video.write(0x06008000 + (row * 32 + column) * 2, 2, column % 32 + 1);
      m.video.write(0x0600A000 + (row * 32 + column) * 2, 2, row == 10 ? 40u : 0u);
    }
  m.all(0, 1u << 16 | 1u << 9 | 1u << 11);                       // Mode 0, backgrounds 1 and 3, the picture.
  m.all(1, 0x1480u << 16);                                       // 1: 256 colours, map 0xA000, priority 0.
  m.all(2, (0x1083u) << 16);                                     // 3: 256 colours, map 0x8000, priority 3.
  m.all(6, 4);                                                   // 3 scrolled 4 across.
}

}  // namespace

TEST(hardware_2d_sides_go_on_with_the_background_s_tiles) {
  Hardware3D& h = hardware();
  for (const bd::nds::WideAspect aspect : kAspects) {
    h.set_wide(aspect);
    Handmade2D m;
    tiles_under_a_bar(m);
    const std::vector<u32> pixels = m.draw();
    const int width = Hardware3D::picture_width(1, aspect), left = (width - kWidth) / 2;
    const auto at = [&](int x, int y) { return pixels[static_cast<std::size_t>(y) * width + left + x] & 0xFFFFFF; };
    const auto wanted = [&](int x) {
      const unsigned n = static_cast<unsigned>(((x + 4) & 255) >> 3) % 32 + 1;
      return shown_colour((n & 31) | ((31 - (n & 31)) << 10));
    };
    int differ = 0;
    for (const int y : {0, 50, 82, 191})
      for (int x = -left; x < kWidth + left; ++x) {
        // On line 82 the bar covers the DS's columns, not the sides.
        const u32 want = y == 82 && x >= 0 && x < kWidth ? shown_colour(8 | 0x3E0u | 23u << 10) : wanted(x);
        if (at(x, y) != want && differ++ < 5) std::printf("    (%d, %d): %06x, not %06x\n", x, y, at(x, y), want);
      }
    CHECK(differ == 0);
  }
  h.set_wide(bd::nds::kNotWide);
}

// Widescreen, the graphics hardware's 2D, as the processor's
// (DisplayEngine::set_sides): a tiled background 256 across that is not
// scrolled across is fixed to the screen and has nothing at the sides (not
// its edge pixel, not mirrored); one 512 across goes on with the other half
// of its map, not mirrored.
TEST(hardware_2d_sides_are_never_mirrored_nor_the_edge_repeated) {
  Hardware3D& h = hardware();
  for (const bd::nds::WideAspect aspect : kAspects) {
    h.set_wide(aspect);
    Handmade2D m;
    tiles_under_a_bar(m);
    m.all(6, 0);  // Background 3 not scrolled across.
    std::vector<u32> pixels = m.draw();
    const int width = Hardware3D::picture_width(1, aspect), left = (width - kWidth) / 2;
    const auto at = [&](int x, int y) { return pixels[static_cast<std::size_t>(y) * width + left + x] & 0xFFFFFF; };
    const u32 backdrop = shown_colour(0);
    int differ = 0;
    for (const int y : {0, 50, 191})
      for (int x = -left; x < kWidth + left; ++x)
        if ((x < 0 || x >= kWidth) && at(x, y) != backdrop && differ++ < 5)
          std::printf("    fixed (%d, %d): %06x, not %06x\n", x, y, at(x, y), backdrop);
    CHECK(differ == 0);
    // 512 across: the map's second half (at 0x8800) all tile 39.
    for (u32 row = 0; row < 32; ++row)
      for (u32 column = 0; column < 32; ++column) m.video.write(0x06008800 + (row * 32 + column) * 2, 2, 39);
    m.all(2, (0x1083u | 1u << 14) << 16);
    pixels = m.draw();
    const u32 second_half = shown_colour(7 | 24u << 10);
    for (const int y : {0, 50, 191})
      for (int x = -left; x < kWidth + left; ++x)
        if ((x < 0 || x >= kWidth) && at(x, y) != second_half && differ++ < 5)
          std::printf("    512 (%d, %d): %06x, not %06x\n", x, y, at(x, y), second_half);
    CHECK(differ == 0);
  }
  h.set_wide(bd::nds::kNotWide);
}

// Widescreen, the graphics hardware's 2D, as the processor's
// (DisplayEngine::find_side_covers): under the text, a background fixed to
// the screen (256 across, not scrolled across) with a pixel at its edge
// covers those under it on the DS; at the sides neither it nor they go on,
// and the backdrop shows. Scrolled across, it goes on.
TEST(hardware_2d_a_fixed_background_covers_those_under_it_at_the_sides) {
  Hardware3D& h = hardware();
  for (const bd::nds::WideAspect aspect : kAspects) {
    h.set_wide(aspect);
    Handmade2D m;
    tiles_under_a_bar(m);
    // Background 2: tiles of 256 colours, map at 0xB000 (block 22), all tile
    // 41, priority 2.
    for (u32 i = 0; i < 64; i += 4) m.video.write(0x06000000 + 41 * 64 + i, 4, 41 * 0x01010101u);
    m.colour(41, 0x3E0u);
    for (u32 row = 0; row < 32; ++row)
      for (u32 column = 0; column < 32; ++column) m.video.write(0x0600B000 + (row * 32 + column) * 2, 2, 41);
    m.all(0, 1u << 16 | 1u << 9 | 1u << 10 | 1u << 11);  // Mode 0, backgrounds 1, 2 and 3, the picture.
    m.all(2, 0x1083u << 16 | (0x1682u));                 // 2: 256 colours, map 0xB000, priority 2; 3 as before.
    std::vector<u32> pixels = m.draw();
    const int width = Hardware3D::picture_width(1, aspect), left = (width - kWidth) / 2;
    const auto at = [&](int x, int y) { return pixels[static_cast<std::size_t>(y) * width + left + x] & 0xFFFFFF; };
    const u32 backdrop = shown_colour(0), green = shown_colour(0x3E0u);
    int differ = 0;
    for (const int y : {0, 50, 191})
      for (int x = -left; x < kWidth + left; ++x) {
        const u32 want = x < 0 || x >= kWidth ? backdrop : green;
        if (at(x, y) != want && differ++ < 5) std::printf("    fixed (%d, %d): %06x, not %06x\n", x, y, at(x, y), want);
      }
    CHECK(differ == 0);
    // Scrolled 8 across: not fixed, its map goes on.
    m.all(5, 8);
    pixels = m.draw();
    for (const int y : {0, 50, 191})
      for (int x = -left; x < kWidth + left; ++x)
        if (at(x, y) != green && differ++ < 5) std::printf("    scrolled (%d, %d): %06x, not %06x\n", x, y, at(x, y), green);
    CHECK(differ == 0);
  }
  h.set_wide(bd::nds::kNotWide);
}

// The same background under a 3D layer with nothing on it: the rim light at
// the sides, not black, also where the game has the 3D layer made brighter
// or darker by 0 (display_widescreen_rim_light_under_a_3d_layer_...).
TEST(hardware_2d_rim_light_under_a_3d_layer_made_brighter_by_nothing) {
  Hardware3D& h = hardware();
  Frame empty;
  const bd::nds::HardwareScene& scene = empty.r.build_scene(empty.frame, empty.video, true);
  for (const bd::nds::WideAspect aspect : kAspects) {
    h.set_wide(aspect);
    Handmade2D m;
    // Background 2: tiles of 256 colours, map at 0xB000 (block 22), tile 41
    // but for a see-through column near each edge, priority 2.
    for (u32 i = 0; i < 64; i += 4) m.video.write(0x06000000 + 41 * 64 + i, 4, 41 * 0x01010101u);
    m.colour(41, 0x3E0u);
    for (u32 row = 0; row < 32; ++row)
      for (u32 column = 0; column < 32; ++column)
        m.video.write(0x0600B000 + (row * 32 + column) * 2, 2, column == 2 || column == 29 ? 0 : 41);
    m.all(0, 1u << 16 | 1u << 3 | 1u << 8 | 1u << 10);  // Mode 0, the 3D, background 2, the picture.
    m.all(1, 1);                                        // The 3D's priority: 1.
    m.all(2, 0x1682u);
    std::vector<std::vector<u32>> pictures;
    for (const u32 effect : {0u, 2u, 3u}) {
      m.all(19, 1u | effect << 6);
      m.all(20, 0);
      pictures.push_back(m.draw(0, nullptr, &scene));
    }
    const int width = Hardware3D::picture_width(1, aspect), left = (width - kWidth) / 2;
    const auto green = [&](int x) { return pictures[0][static_cast<std::size_t>(96) * width + left + x] >> 8 & 0xFF; };
    CHECK(green(-1) > 60 && green(kWidth) > 60 && green(-left) < green(-1));
    CHECK(pictures[1] == pictures[0]);
    CHECK(pictures[2] == pictures[0]);
  }
  h.set_wide(bd::nds::kNotWide);
}

// Widescreen HUD on the graphics hardware's 2D (engine2d.frag): a text
// area of background 1 drawn the side's width further left, as the
// processor draws it (DisplayEngine::draw_tiles_moved); where it was, the
// background under it. With no plan, as before.
TEST(hardware_2d_draws_a_moved_hud_text_area) {
  Hardware3D& h = hardware();
  for (const bd::nds::WideAspect aspect : kAspects) {
    h.set_wide(aspect);
    Handmade2D m;
    tiles_under_a_bar(m);
    const std::vector<u32> before = m.draw();
    const int kShift = aspect.side_columns(1);
    bd::nds::HudPlan plan;
    plan.add_area(0, 80, 64, 88, -kShift, 1u << 1);
    plan.on = true;
    plan.to_words(m.frame.hud.data());
    const std::vector<u32> pixels = m.draw();
    const int width = Hardware3D::picture_width(1, aspect), left = (width - kWidth) / 2;
    const auto at = [&](int x, int y) { return pixels[static_cast<std::size_t>(y) * width + left + x] & 0xFFFFFF; };
    const auto tiles = [&](int x) {
      const unsigned n = static_cast<unsigned>(((x + 4) & 255) >> 3) % 32 + 1;
      return shown_colour((n & 31) | ((31 - (n & 31)) << 10));
    };
    const u32 bar = shown_colour(8 | 0x3E0u | 23u << 10);
    int differ = 0;
    for (int x = -left; x < kWidth + left; ++x) {
      const u32 want = x >= -kShift && x < 64 - kShift ? bar : x >= 64 && x < kWidth ? bar : tiles(x);
      if (at(x, 82) != want && differ++ < 5) std::printf("    (%d, 82): %06x, not %06x\n", x, at(x, 82), want);
    }
    CHECK(differ == 0);
    // Other lines as without the plan.
    for (const int y : {0, 79, 88, 191})
      for (int x = -left; x < kWidth + left; ++x)
        if (pixels[static_cast<std::size_t>(y) * width + left + x] != before[static_cast<std::size_t>(y) * width + left + x]) ++differ;
    CHECK(differ == 0);
    m.frame.hud.fill(0);
    CHECK(m.draw() == before);
  }
  h.set_wide(bd::nds::kNotWide);
}

// Widescreen, a menu over a display capture of the field that the game has
// blurred in its bank since: the DS's 256 columns show the bank as it is;
// the sides show the kept capture's own sides, lighter or darker as the
// game made it (CaptureLines::offset), under the text, which stays in the
// middle.
namespace {

// The menu's test frame: capture 91 kept, its DS screen one colour
// (kCaptureScreen), its sides another (kCaptureSides); a menu over it whose
// background 2 is a bitmap at the capture's place that the game has filled
// with another colour (kBankFive), and a text bar on lines 40 to 47.
constexpr u32 kCaptureScreen = 20 | 30 << 6 | 40 << 12, kCaptureSides = 10 | 40 << 6 | 50 << 12;
constexpr u32 kBankFive = 3 | 7 << 5 | 11 << 10;

void keep_a_capture_with_sides(Hardware3D& h) {
  // Each side's pixels as the processor drew them.
  const std::vector<u32> screen(static_cast<std::size_t>(kWidth) * kHeight, kCaptureScreen);
  const std::vector<u32> sides(static_cast<std::size_t>(2 * bd::nds::DisplayEngine::kSideColumns) * kHeight, kCaptureSides);
  Frame empty;
  const bd::nds::HardwareScene& scene = empty.r.build_scene(empty.frame, empty.video, true);
  bd::nds::CaptureRecipe recipe;
  REQUIRE(h.capture(scene, recipe, screen, 91, 1, {91, 0, 0}, &sides));
}

void menu_over_a_capture(Handmade2D& m, bd::nds::CaptureLines& lines) {
  m.video.set_control(VideoMemory::kB, static_cast<std::uint8_t>(VideoMemory::kEnable | 1 | 1 << 3));
  // Background 2: a bitmap of direct colours at 0x06000000 (where the
  // capture was), 256 by 256, priority 3. Background 1: the text bar on
  // tile row 5, priority 0, its tiles and map in bank B (0x06020000 on).
  for (u32 i = 0; i < 0x20000; i += 2) m.video.write(0x06000000 + i, 2, 0x8000 | kBankFive);
  for (u32 i = 0; i < 64; i += 4) m.video.write(0x06020000 + 64 + i, 4, 0x09090909u);
  m.colour(9, 31);
  for (u32 column = 0; column < 32; ++column) m.video.write(0x06022000 + (5 * 32 + column) * 2, 2, 1);
  // Mode 5, backgrounds 1 and 2, the picture; tiles and maps from 0x20000.
  m.all(0, 5 | 1u << 9 | 1u << 10 | 1u << 16 | 2u << 24 | 2u << 27);
  m.all(1, 0x0480u << 16);  // 1: 256 colours, map 0x2000, priority 0.
  m.all(2, 0x4087u);        // 2: bitmap, direct colours, 256 by 256, at 0, priority 3.
  m.all(7, 256);            // pa = 256, pb = 0
  m.all(8, 256u << 16);     // pc = 0, pd = 256
  for (int y = 0; y < kHeight; ++y) {
    m.at(y, 12) = static_cast<u32>(y << 8);
    m.at(y, 23) = 1;  // Background 2 shows the kept capture at the sides.
    bd::nds::CaptureLines::Line& l = lines.lines[static_cast<std::size_t>(y)];
    l.on = true;
    l.y0 = y * 256;
  }
  lines.sides_only = true;
  lines.offset = {4, 0, -4};
}

}  // namespace

TEST(hardware_2d_sides_show_a_changed_capture_under_a_menu) {
  Hardware3D& h = hardware();
  for (const bd::nds::WideAspect aspect : kAspects) {
    h.set_wide(aspect);
    keep_a_capture_with_sides(h);
    Handmade2D m;
    bd::nds::CaptureLines lines;
    menu_over_a_capture(m, lines);
    const std::vector<u32> pixels = m.draw(91, &lines);
    const int width = Hardware3D::picture_width(1, aspect), left = (width - kWidth) / 2;
    const auto at = [&](int x, int y) { return pixels[static_cast<std::size_t>(y) * width + left + x] & 0xFFFFFF; };
    const auto near = [](u32 a, u32 b) {
      for (int k = 0; k < 24; k += 8)
        if (std::abs(static_cast<int>((a >> k) & 255) - static_cast<int>((b >> k) & 255)) > 2) return false;
      return true;
    };
    // The capture keeps five bits a part; then the offset, in sixty-fourths.
    const auto part = [](u32 six, int k, int offset) {
      const int five = static_cast<int>((six >> (6 * k)) & 63) >> 1;
      return static_cast<u32>(std::clamp(static_cast<int>((five << 3) | (five >> 3)) + offset * 255 / 63, 0, 255));
    };
    const u32 side_wanted = part(kCaptureSides, 0, 4) | part(kCaptureSides, 1, 0) << 8 | part(kCaptureSides, 2, -4) << 16;
    int differ = 0;
    for (const int y : {0, 44, 100, 191})
      for (int x = -left; x < kWidth + left; ++x) {
        const bool middle = x >= 0 && x < kWidth;
        const u32 want = middle && y == 44 ? shown_colour(31) : middle ? shown_colour(kBankFive) : side_wanted;
        if (!near(at(x, y), want) && differ++ < 5) std::printf("    (%d, %d): %06x, not %06x\n", x, y, at(x, y), want);
      }
    CHECK(differ == 0);
  }
  h.set_wide(bd::nds::kNotWide);
}

// Modern, a menu over the field the game blurred: the kept capture blurred
// once (Hardware3D::blurred, shaders/blur.frag), in the DS's columns too,
// as compose.frag's blurred_smooth() blurs it; drawn again from what was
// kept, and made anew for a new capture.
TEST(hardware_blurs_the_field_under_a_menu_once_for_each_capture) {
  Hardware3D& h = hardware();
  h.set_wide(bd::nds::kWide16x9);
  // Columns of two colours, one DS pixel each.
  constexpr u32 kLight = 60 | 60 << 6 | 60 << 12, kDark = 4 | 4 << 6 | 4 << 12;
  std::vector<u32> screen(static_cast<std::size_t>(kWidth) * kHeight);
  for (std::size_t i = 0; i < screen.size(); ++i) screen[i] = (i % kWidth) % 2 == 0 ? kLight : kDark;
  const std::vector<u32> sides(static_cast<std::size_t>(2 * bd::nds::DisplayEngine::kSideColumns) * kHeight, kLight);
  Frame empty;
  const bd::nds::HardwareScene& scene = empty.r.build_scene(empty.frame, empty.video, true);
  bd::nds::CaptureRecipe recipe;
  REQUIRE(h.capture(scene, recipe, screen, 92, 1, {92, 0, 0}, &sides));
  Handmade2D m;
  bd::nds::CaptureLines lines;
  menu_over_a_capture(m, lines);
  lines.middle = true;
  lines.blur = 1;
  lines.offset = {0, 0, 0};
  for (int y = 0; y < kHeight; ++y) m.at(y, 23) |= bd::nds::Frame2D::kCaptureMiddle;
  const std::vector<u32> first = m.draw(92, &lines);
  const int width = Hardware3D::picture_width(1, bd::nds::kWide16x9), left = (width - kWidth) / 2;
  const auto red = [&](const std::vector<u32>& p, int x, int y) {
    return static_cast<int>(p[static_cast<std::size_t>(y) * width + left + x] & 0xFF);
  };
  // Five bits a part in the capture: 30 and 2, shown as 247 and 16; a box
  // three DS pixels across is near their middle everywhere.
  int far = 0;
  for (int x = 8; x < kWidth - 8; ++x)
    if (std::abs(red(first, x, 100) - (247 + 16) / 2) > 48 && far++ < 5)
      std::printf("    (%d, 100): %d\n", x, red(first, x, 100));
  CHECK(far == 0);
  // The same again, from the blur kept.
  CHECK(m.draw(92, &lines) == first);
  // A new capture, of one colour: blurred anew.
  std::fill(screen.begin(), screen.end(), kDark);
  REQUIRE(h.capture(scene, recipe, screen, 93, 1, {93, 0, 0}, &sides));
  const std::vector<u32> second = m.draw(93, &lines);
  far = 0;
  for (int x = 8; x < kWidth - 8; ++x)
    if (std::abs(red(second, x, 100) - 16) > 2) ++far;
  CHECK(far == 0);
  h.set_wide(bd::nds::kNotWide);
}

// The side pass at native settings: the DS's 256 columns of a wide picture
// (16:9 and 16:10) are the 4:3 picture's, pixel for pixel, for a tiled
// background and for a menu over a kept capture; and with widescreen off
// the sides are not drawn.
TEST(hardware_2d_sides_leave_the_ds_s_columns_as_at_4_3) {
  Hardware3D& h = hardware();
  for (const bd::nds::WideAspect aspect : kAspects) {
    h.set_wide(aspect);
    keep_a_capture_with_sides(h);
    h.set_wide(bd::nds::kNotWide);
    Handmade2D narrow_tiles, wide_tiles, narrow_menu, wide_menu;
    tiles_under_a_bar(narrow_tiles);
    tiles_under_a_bar(wide_tiles);
    bd::nds::CaptureLines narrow_lines, wide_lines;
    menu_over_a_capture(narrow_menu, narrow_lines);
    menu_over_a_capture(wide_menu, wide_lines);
    const std::vector<u32> narrow[2] = {narrow_tiles.draw(), narrow_menu.draw(91, &narrow_lines)};
    h.set_wide(aspect);
    const std::vector<u32> wide[2] = {wide_tiles.draw(), wide_menu.draw(91, &wide_lines)};
    h.set_wide(bd::nds::kNotWide);
    const int width = Hardware3D::picture_width(1, aspect), left = (width - kWidth) / 2;
    for (int k = 0; k < 2; ++k) {
      int differ = 0;
      for (int y = 0; y < kHeight; ++y)
        for (int x = 0; x < kWidth; ++x) {
          const u32 a = narrow[k][static_cast<std::size_t>(y) * kWidth + x] & 0xFFFFFF;
          const u32 b = wide[k][static_cast<std::size_t>(y) * width + left + x] & 0xFFFFFF;
          if (a != b && differ++ < 5)
            std::printf("    %s %d (%d, %d): %06x wide, %06x at 4:3\n", std::string(aspect.name()).c_str(), k, x, y, b,
                        a);
        }
      CHECK(differ == 0);
    }
  }
}

namespace {

// A scene the graphics hardware has not drawn yet: a copy of `scene` with a
// serial of its own.
bd::nds::HardwareScene unseen(const bd::nds::HardwareScene& scene) {
  static std::uint64_t serial = std::uint64_t{1} << 40;
  bd::nds::HardwareScene copy = scene;
  copy.serial = ++serial;
  return copy;
}

// A display capture the game reads back as a texture (a battle's effects):
// captured by the graphics hardware at `scale`, of a red triangle on blue
// whose sloped side is finer than the DS's pixels, into a bank of 256 by
// 256 (lines 0 to 191; the game's green below them); its DS pixels in bank
// A, as texture memory. Then a quad over the DS's screen textured with it
// (direct colours, 256 by 256, at 0; the texture word's repeat and flip
// bits `repeat_flip`; s and t from `s0` and `t0` texels, one a DS pixel),
// with the texture marked as that capture (Texture::capture) if `marked`.
// Gives the picture of the quad and (`kept`) the capture as a screen shows
// its bank (display mode 2), both picture_width() by 192 * scale; and
// (`between`) the quad's picture again from a scene made between two of
// the game's (Frame rate), its texture not marked.
struct CapturedTexture {
  bd::nds::WideAspect aspect = bd::nds::kNotWide;
  int scale = 4;
  bool marked = true;
  u32 repeat_flip = 0;
  int s0 = 0, t0 = 0;
};
constexpr u32 kGameGreen = 0x8000 | 31u << 5;

std::vector<u32> textured_by_capture(const CapturedTexture& c, std::vector<u32>* kept = nullptr,
                                     std::vector<u32>* between = nullptr) {
  Hardware3D& h = hardware();
  h.set_wide(c.aspect);
  const bool wide = c.aspect.wide();
  static std::uint64_t capture = 600;
  const std::uint64_t kept_number = ++capture;
  Frame picture;
  picture.io.write(PolygonRenderer::kClearColour, 4, 31u << 10 | 31u << 16);
  picture.polygon({Frame::vertex(0, 0, 63, 0x400000), Frame::vertex(256, 192, 63, 0x400000),
                   Frame::vertex(0, 192, 63, 0x400000)},
                  kOpaque | number(1));
  const std::vector<u32> screen(static_cast<std::size_t>(kWidth) * kHeight, bd::nds::DisplayEngine::kMark3D);
  REQUIRE(h.capture(unseen(picture.r.build_scene(picture.frame, picture.video, wide)), bd::nds::CaptureRecipe{}, screen,
                    kept_number, c.scale, {kept_number, 0, 0, 0}));
  if (kept != nullptr) {
    bd::nds::CaptureLines lines;
    for (int y = 0; y < kHeight; ++y) {
      lines.lines[static_cast<std::size_t>(y)].on = true;
      lines.lines[static_cast<std::size_t>(y)].y0 = y * 256;
    }
    const std::vector<u32> shown(screen.size(), bd::nds::DisplayEngine::kCapturedBelow);
    bool failed = false;
    REQUIRE(h.draw(0, shown, nullptr, kept_number, &lines, 0, c.scale, failed) != nullptr && !failed);
    REQUIRE(h.read_screen(0, *kept));
  }

  // The capture's DS pixels, as video memory keeps them.
  const std::vector<u32> ds = picture.processor();
  Frame f;
  f.video.set_control(VideoMemory::kA, VideoMemory::kEnable);
  for (u32 i = 0; i < 0x10000; ++i) {
    u32 colour = kGameGreen;
    if (i < ds.size()) {
      const u32 six = ds[i];
      colour = 0x8000 | ((six >> 1) & 31) | ((six >> 7) & 31) << 5 | ((six >> 13) & 31) << 10;
    }
    f.video.write(0x06800000 + i * 2, 2, colour);
  }
  f.video.set_control(VideoMemory::kA, VideoMemory::kEnable | 3);
  f.control(PolygonRenderer::kTextures);
  const auto corner = [&](int x, int y) {
    Vertex v = Frame::vertex(x, y, 0x3FFFF, 0x400000);
    v.s = static_cast<std::int16_t>((c.s0 + x) * 16);
    v.t = static_cast<std::int16_t>((c.t0 + y) * 16);
    return v;
  };
  const Vertex quad[4] = {corner(0, 0), corner(0, 192), corner(256, 192), corner(256, 0)};
  f.polygon(quad, 4, kOpaque | number(1), 7u << 26 | 5u << 20 | 5u << 23 | c.repeat_flip, 0);
  int found = 0;
  if (c.marked)
    f.r.find_capture = [&](unsigned format, u32 address, bd::nds::HardwareScene::Texture& t) {
      ++found;
      CHECK(format == 7 && address == 0 && t.width == 256 && t.height == 256);
      t.capture = kept_number;
      t.capture_start = address / 2;
      t.captured = 256 * 192;
    };
  const bd::nds::HardwareScene scene = unseen(f.r.build_scene(f.frame, f.video, wide));
  CHECK(found == (c.marked ? 1 : 0));
  bool failed = false;
  REQUIRE(h.draw(0, screen, &scene, 0, nullptr, 0, c.scale, failed) != nullptr && !failed);
  std::vector<u32> pixels;
  REQUIRE(h.read_screen(0, pixels));
  if (between != nullptr) {
    bd::nds::HardwareScene unmarked = unseen(scene);
    unmarked.serial |= std::uint64_t{1} << 63;
    for (bd::nds::HardwareScene::Texture& t : unmarked.textures) t.capture = 0;
    REQUIRE(h.draw(0, screen, &unmarked, 0, nullptr, 0, c.scale, failed) != nullptr && !failed);
    REQUIRE(h.read_screen(0, *between));
  }
  h.set_wide(bd::nds::kNotWide);
  return pixels;
}

// How many pixels of the DS's columns of `a` (picture_width(scale,
// aspect) across) are not those of `b`, give or take two of 255 a part:
// `b` read mirrored across if `mirrored`, and from `t0` DS lines down (the
// game's green wanted past its line 191).
int differing(const std::vector<u32>& a, const std::vector<u32>& b, int scale, bd::nds::WideAspect aspect,
              bool mirrored = false, int t0 = 0) {
  const int width = Hardware3D::picture_width(scale, aspect), left = (width - kWidth * scale) / 2;
  int differ = 0;
  for (int y = 0; y < kHeight * scale; ++y)
    for (int x = 0; x < kWidth * scale; ++x) {
      const u32 got = a[static_cast<std::size_t>(y) * width + left + x];
      u32 want = 0;
      const int row = y + t0 * scale;
      if (row >= kHeight * scale) {
        want = 0x00FF00;  // The game's green, as a texel: five bits made six (63), then eight.
      } else {
        const int from = mirrored ? kWidth * scale - 1 - x : x;
        want = b[static_cast<std::size_t>(row) * width + left + from];
      }
      for (int k = 0; k < 24; k += 8)
        if (std::abs(static_cast<int>((got >> k) & 255) - static_cast<int>((want >> k) & 255)) > 2) {
          if (differ++ < 4) std::printf("    (%d, %d): %06x, not %06x\n", x, y, got & 0xFFFFFF, want & 0xFFFFFF);
          break;
        }
    }
  return differ;
}

}  // namespace

// Above 1x, a texture that is a kept display capture is read from the
// capture at its resolution: a quad that shows it pixel for pixel is the
// capture as the screen shows it, its sloped edge as fine; read from the
// DS's pixels, it is not. In widescreen too; and in a scene made between
// the game's (Frame rate), by the mark of the game's.
TEST(hardware_reads_a_texture_that_is_a_kept_capture_at_its_resolution) {
  hardware();
  for (const bd::nds::WideAspect aspect : {bd::nds::kNotWide, bd::nds::kWide16x9, bd::nds::kWide16x10}) {
    const int scale = aspect.wide() ? 2 : 4;
    std::vector<u32> kept, between;
    const std::vector<u32> sharp = textured_by_capture({aspect, scale, true}, &kept, &between);
    CHECK(differing(sharp, kept, scale, aspect) == 0);
    // A scene between the game's takes the mark its texture had.
    CHECK(between == sharp);
    std::vector<u32> kept_again;
    const std::vector<u32> blocky = textured_by_capture({aspect, scale, false}, &kept_again);
    // The DS's pixels along the triangle's side differ.
    const int coarse = differing(blocky, kept_again, scale, aspect);
    std::printf("    %d pixels differ from the DS's\n", coarse);
    CHECK(coarse > 100 * scale);
  }
}

// At 1x the texture is read from the DS's pixels, as before, marked or not.
TEST(hardware_reads_a_texture_that_is_a_kept_capture_as_before_at_1x) {
  hardware();
  for (const bd::nds::WideAspect aspect : {bd::nds::kNotWide, bd::nds::kWide16x9}) {
    const std::vector<u32> marked = textured_by_capture({aspect, 1, true});
    const std::vector<u32> unmarked = textured_by_capture({aspect, 1, false});
    CHECK(marked == unmarked);
  }
}

// Repeated and mirrored as the texture word says, each pixel of the
// capture with it; held at the edge; and the texels past those the capture
// wrote (Texture::captured) are the DS's, from video memory.
TEST(hardware_reads_a_kept_capture_texture_with_its_wrapping) {
  hardware();
  std::vector<u32> kept;
  // s from 256 to 512: the texture mirrored (repeat and flip across).
  const std::vector<u32> mirrored = textured_by_capture({bd::nds::kNotWide, 3, true, 1u << 16 | 1u << 18, 256, 0}, &kept);
  CHECK(differing(mirrored, kept, 3, bd::nds::kNotWide, true) == 0);
  // t from 128: the capture's lines 128 to 191, then the game's green
  // (lines 192 to 255, then held at the last).
  const std::vector<u32> lower = textured_by_capture({bd::nds::kNotWide, 3, true, 0, 0, 128}, &kept);
  CHECK(differing(lower, kept, 3, bd::nds::kNotWide, false, 128) == 0);
}

// Mods' finer pictures of textures (nds/fine_textures.h).
namespace {

using bd::nds::FineTextures;

// A quad over the DS's screen with a texture of 16 by 8 texels (format 3, 16
// colours, number 0 clear), and a finer picture of it, `factor` times as
// fine: each texel's part of it in colours of its own.
struct FineScene : Frame {
  static constexpr int kW = 16, kH = 8;
  std::vector<u32> texels, fine_pixels;
  int factor;
  std::shared_ptr<const FineTextures> textures;

  explicit FineScene(int times, unsigned seed = 7) : factor(times) {
    std::mt19937 random(seed);
    video.set_control(VideoMemory::kA, VideoMemory::kEnable);
    for (u32 i = 0; i < kW * kH / 2; ++i) video.write(0x06800000 + i, 1, random() & 0xFF);
    video.set_control(VideoMemory::kA, VideoMemory::kEnable | 3);
    palette(3);
    control(PolygonRenderer::kTextures);
    io.write(PolygonRenderer::kClearColour, 4, 31u << 10 | 31u << 16);
    // What the game's texture decodes as, as the renderer tells it.
    r.on_new_texture = [this](int, int, const std::vector<u32>& rgba) { texels = rgba; };
    quad(0, 0, kW, kH);
    r.build_scene(frame, video);
    r.on_new_texture = nullptr;
    REQUIRE(texels.size() == kW * kH);

    fine_pixels.resize(texels.size() * static_cast<std::size_t>(factor * factor));
    for (int y = 0; y < kH * factor; ++y)
      for (int x = 0; x < kW * factor; ++x) {
        const bool there = texels[static_cast<std::size_t>(y / factor * kW + x / factor)] >> 24 != 0;
        fine_pixels[static_cast<std::size_t>(y * kW * factor + x)] = (random() & 0xFFFFFF) | (there ? 0xFF000000u : 0u);
      }
    auto fine = std::make_shared<FineTextures::Fine>();
    fine->factor = factor;
    fine->pixels = std::make_shared<const std::vector<u32>>(fine_pixels);
    auto set = std::make_shared<FineTextures>();
    REQUIRE(set->add(kW, kH, texels, fine) == FineTextures::Added::Yes);
    textures = set;
  }

  // The 16 colours, another set for each `kind`.
  void palette(u32 kind) {
    video.set_control(VideoMemory::kE, VideoMemory::kEnable);
    for (u32 i = 0; i < 16; ++i) video.write(0x06880000 + i * 2, 2, (i * 2 + kind) % 32 | (31 - i) << 5 | (i * kind % 32) << 10);
    video.set_control(VideoMemory::kE, VideoMemory::kEnable | 3);
  }
  // The quad alone, `s` and `t` from (s0, t0) at the screen's top left to
  // (s1, t1) at its bottom right.
  void quad(int s0, int t0, int s1, int t1, u32 repeat_flip = 0, bool flat = false) {
    frame.vertices.clear();
    frame.polygons.clear();
    const auto corner = [&](int x, int y) {
      Vertex v = Frame::vertex(x, y, 0x3FFFF, 0x400000);
      v.s = static_cast<std::int16_t>((x == 0 ? s0 : s1) * 16);
      v.t = static_cast<std::int16_t>((y == 0 ? t0 : t1) * 16);
      return v;
    };
    const Vertex corners[4] = {corner(0, 0), corner(0, 192), corner(256, 192), corner(256, 0)};
    polygon(corners, 4, kOpaque | number(1), 3u << 26 | 1u << 20 | 0u << 23 | 1u << 29 | repeat_flip, 0);
    frame.polygons.back().flat = flat;
  }
  // The finer picture's pixel at (x, y), wrapped as the texture word says.
  u32 fine_at(int x, int y, u32 repeat_flip) const {
    const auto wrapped = [&](int c, int size, unsigned bit) {
      if ((repeat_flip >> (16 + bit) & 1) == 0) return std::clamp(c, 0, size - 1);
      const int around = ((c % (2 * size)) + 2 * size) % (2 * size);
      if (around < size) return around;
      return (repeat_flip >> (18 + bit) & 1) != 0 ? 2 * size - 1 - around : around - size;
    };
    const u32 p = fine_pixels[static_cast<std::size_t>(wrapped(y, kH * factor, 1) * kW * factor + wrapped(x, kW * factor, 0))];
    return p >> 24 != 0 ? p & 0xFFFFFF : 0xFF0000;  // The clear colour, blue, behind.
  }
};

bool near(u32 a, u32 b, int most = 2) {
  for (int k = 0; k < 24; k += 8)
    if (std::abs(static_cast<int>((a >> k) & 255) - static_cast<int>((b >> k) & 255)) > most) return false;
  return true;
}

}  // namespace

// Above 1x, a texture with a finer picture is drawn from that: each pixel of
// it where it belongs, repeated, mirrored or held as the texture is, in 3D
// and without perspective (a HUD), running either way, with each filter. The
// quad shows a texel a DS pixel, so at the picture's own factor a pixel each.
TEST(hardware_draws_finer_pictures_of_textures) {
  hardware();
  for (const int factor : {2, 3, 4, 8}) {
    FineScene f(factor);
    f.r.set_fine_textures(f.textures);
    for (const u32 repeat_flip : {0u, 3u << 16, 0xFu << 16}) {
      for (const bool backwards : {false, true}) {
        for (const int how : {0, 1, 2, 3}) {  // Sharp, a HUD, bilinear, three-point.
          if (factor == 8 && how > 1) continue;  // Enough of the large ones.
          f.r.set_texture_filter(how == 2   ? PolygonRenderer::TextureFilter::Bilinear
                                 : how == 3 ? PolygonRenderer::TextureFilter::ThreePoint
                                            : PolygonRenderer::TextureFilter::Nearest);
          if (backwards) f.quad(256, 192, 0, 0, repeat_flip, how == 1);
          else f.quad(0, 0, 256, 192, repeat_flip, how == 1);
          const std::vector<u32> drawn = f.graphics_hardware(factor);
          CHECK(hardware().fine_textures_drawn() == 1);
          int differ = 0;
          const int width = 256 * factor, height = 192 * factor;
          for (int y = 0; y < height; ++y)
            for (int x = 0; x < width; ++x) {
              // A HUD's texels are the DS's: running backwards, each pixel
              // has the one its left (or upper) side is on, one further.
              const int on = backwards && how == 1 ? factor : 0;
              const u32 want = f.fine_at(backwards ? width - 1 - x + on : x, backwards ? height - 1 - y + on : y, repeat_flip);
              const u32 got = drawn[static_cast<std::size_t>(y) * width + x];
              if (near(got, want)) continue;
              if (differ++ < 3)
                std::printf("    %d times, way %d%s, wrap %x: (%d, %d) is %06x, not %06x\n", factor, how,
                            backwards ? " backwards" : "", repeat_flip >> 16, x, y, got & 0xFFFFFF, want);
            }
          CHECK(differ == 0);
        }
      }
    }
  }
}

// A pixel that covers several of the picture's has their average; one that
// covers a whole texel, the texture's own.
TEST(hardware_averages_finer_pictures_drawn_smaller) {
  hardware();
  FineScene f(4);
  f.r.set_fine_textures(f.textures);
  f.quad(0, 0, 256, 192, 3u << 16);
  const std::vector<u32> drawn = f.graphics_hardware(2);
  int differ = 0;
  for (int y = 0; y < 384; ++y)
    for (int x = 0; x < 512; ++x) {
      // The clear and the full part of a texel are the texel's here.
      u32 sum[3] = {};
      for (int i = 0; i < 4; ++i) {
        const u32 p = f.fine_at(x * 2 + i % 2, y * 2 + i / 2, 3u << 16);
        for (int k = 0; k < 3; ++k) sum[k] += (p >> (8 * k)) & 255;
      }
      differ += near(drawn[static_cast<std::size_t>(y) * 512 + x], sum[0] / 4 | sum[1] / 4 << 8 | sum[2] / 4 << 16) ? 0 : 1;
    }
  CHECK(differ == 0);
  // Two texels a DS pixel: one a pixel at 2x.
  f.quad(0, 0, 512, 384, 3u << 16);
  const std::vector<u32> small = f.graphics_hardware(2);
  f.r.set_fine_textures(nullptr);
  CHECK(small == f.graphics_hardware(2));
}

// With MSAA (a full pixel is as without it), in widescreen, and in the scenes
// another renderer makes with the same registers (Frame rate).
TEST(finer_pictures_with_msaa_in_widescreen_and_between) {
  Hardware3D& h = hardware();
  FineScene f(4);
  f.r.set_fine_textures(f.textures);
  f.quad(0, 0, 256, 192, 3u << 16);
  const std::vector<u32> plain = f.graphics_hardware(4);
  h.set_anti_aliasing(4);
  if (h.msaa_samples() > 1) {
    const std::vector<u32> smoothed = f.graphics_hardware(4);
    int differ = 0;
    for (std::size_t i = 0; i < plain.size(); ++i) differ += near(plain[i], smoothed[i]) ? 0 : 1;
    CHECK(differ == 0 && h.fine_textures_drawn() == 1);
  }
  h.set_anti_aliasing(1);

  PolygonRenderer other;
  other.set_registers(f.r.registers());
  bd::nds::HardwareScene between;
  other.build_between(between, f.frame, f.video, true);
  REQUIRE(between.textures.size() == 1);
  CHECK(between.textures[0].fine != nullptr);
  h.set_wide(bd::nds::kWide16x9);
  const std::vector<u32> screen(static_cast<std::size_t>(kWidth) * kHeight, bd::nds::DisplayEngine::kMark3D);
  between = unseen(between);
  bool failed = false;
  std::vector<u32> wide;
  REQUIRE(h.draw(0, screen, &between, 0, nullptr, 0, 4, failed) != nullptr && !failed);
  REQUIRE(h.read_screen(0, wide));
  CHECK(h.fine_textures_drawn() == 1);
  h.set_wide(bd::nds::kNotWide);
  const int width = Hardware3D::picture_width(4, bd::nds::kWide16x9), left = (width - 1024) / 2;
  int differ = 0;
  for (int y = 0; y < 768; ++y)
    for (int x = 0; x < 1024; ++x)
      differ += near(wide[static_cast<std::size_t>(y) * width + left + x], plain[static_cast<std::size_t>(y) * 1024 + x]) ? 0 : 1;
  CHECK(differ == 0);
}

// Without a finer picture for just these texels in just this palette, all is
// as if there were none: another palette (a fade), other texels, at 1x, and
// the processor's picture.
TEST(finer_pictures_never_show_for_another_texture) {
  hardware();
  FineScene f(4);
  const auto same_without = [&](int scale) {
    f.r.set_fine_textures(f.textures);
    const std::vector<u32> with = f.graphics_hardware(scale);
    const std::size_t drawn = hardware().fine_textures_drawn();
    f.r.set_fine_textures(nullptr);
    CHECK(hardware().fine_textures_drawn() == drawn);
    return std::pair(with == f.graphics_hardware(scale), drawn);
  };
  for (const auto filter : {PolygonRenderer::TextureFilter::Nearest, PolygonRenderer::TextureFilter::Bilinear}) {
    f.r.set_texture_filter(filter);
    f.quad(0, 0, 256, 192, 3u << 16);
    CHECK(same_without(4) == std::pair(false, std::size_t{1}));  // It does show where it belongs,
    CHECK(same_without(1) == std::pair(true, std::size_t{0}));   // and not at 1x.
    f.palette(5);
    CHECK(same_without(4) == std::pair(true, std::size_t{0}));
    f.palette(3);
    CHECK(same_without(4) == std::pair(false, std::size_t{1}));  // Back again.
  }
  f.r.set_fine_textures(f.textures);
  const std::vector<u32> processor = f.processor();
  f.r.set_fine_textures(nullptr);
  CHECK(processor == f.processor());
  // One texel of it drawn over by the game.
  f.video.set_control(VideoMemory::kA, VideoMemory::kEnable);
  f.video.write(0x06800000 + 20, 1, static_cast<u32>(f.video.texture(20)) ^ 0x11);
  f.video.write(0x06800000 + 20, 1, 0x5A);
  f.video.write(0x06800000 + 21, 1, 0xA5);
  f.video.set_control(VideoMemory::kA, VideoMemory::kEnable | 3);
  CHECK(same_without(4) == std::pair(true, std::size_t{0}));
}

// More finer pictures than their atlas holds: as many as fit are drawn, the
// other textures from their own texels; and the next scene has its own.
TEST(hardware_draws_what_finer_pictures_fit) {
  hardware();
  Frame f;
  f.control(PolygonRenderer::kTextures);
  std::mt19937 random(3);
  constexpr int kTextures = 6, kSide = 256;
  // Direct colours take too much room for six: two bits a texel.
  f.video.set_control(VideoMemory::kA, VideoMemory::kEnable);
  for (u32 i = 0; i < 0x20000; i += 2) f.video.write(0x06800000 + i, 2, random() & 0xFFFF);
  f.video.set_control(VideoMemory::kA, VideoMemory::kEnable | 3);
  f.video.set_control(VideoMemory::kE, VideoMemory::kEnable);
  for (u32 i = 0; i < 4; ++i) f.video.write(0x06880000 + i * 2, 2, 31u >> i | (31u >> (3 - i)) << 5);
  f.video.set_control(VideoMemory::kE, VideoMemory::kEnable | 3);
  const auto scene_of = [&](int first, int count) {
    f.frame.vertices.clear();
    f.frame.polygons.clear();
    for (int n = 0; n < count; ++n) {
      Vertex corners[4];
      for (int c = 0; c < 4; ++c) {
        const int right = c >= 2, low = c == 1 || c == 2;
        corners[c] = Frame::vertex(n * 40 + right * 40, low * 192, 0x3FFFF, 0x400000);
        corners[c].s = static_cast<std::int16_t>(right * 40 * 16);
        corners[c].t = static_cast<std::int16_t>(low * 192 * 16);
      }
      f.polygon(corners, 4, kOpaque | number(static_cast<u32>(n)),
                2u << 26 | 5u << 20 | 5u << 23 | static_cast<u32>(first + n) * (kSide * kSide / 4 / 8), 0);
    }
  };
  const auto set = std::make_shared<FineTextures>();
  int added = 0;
  f.r.on_new_texture = [&](int width, int height, const std::vector<u32>& rgba) {
    auto fine = std::make_shared<FineTextures::Fine>();
    fine->factor = 8;
    // All of one colour of its own: green is how it is told.
    fine->pixels = std::make_shared<const std::vector<u32>>(static_cast<std::size_t>(width * 8) * height * 8,
                                                            0xFF000000u | static_cast<u32>(++added));
    fine->whole = true;
    CHECK(set->add(width, height, rgba, fine) == FineTextures::Added::Yes);
  };
  scene_of(0, kTextures);
  f.r.build_scene(f.frame, f.video);
  f.r.on_new_texture = nullptr;
  REQUIRE(added == kTextures);
  f.r.set_fine_textures(set);

  const auto fine_ones = [&](const std::vector<u32>& pixels, int count) {
    int fine = 0;
    for (int n = 0; n < count; ++n) {
      const u32 p = pixels[static_cast<std::size_t>(200 * 512 + n * 80 + 41)] & 0xFFFFFF;
      fine += p >= 1 && p <= static_cast<u32>(kTextures) ? 1 : 0;
    }
    return fine;
  };
  const std::vector<u32> all = f.graphics_hardware(2);
  CHECK(hardware().fine_textures_drawn() == 4 && fine_ones(all, kTextures) == 4);
  // Again: nothing goes up a second time.
  const std::uint64_t uploads = bd::frame_log::state().counts.textures_uploaded;
  CHECK(f.graphics_hardware(2) == all);
  CHECK(bd::frame_log::state().counts.textures_uploaded == uploads);
  // The two that had no room, alone: there is room now.
  std::size_t shown_later = 0;
  for (int first : {0, 1, 2, 3, 4, 5}) {
    scene_of(first, 1);
    const std::vector<u32> one = f.graphics_hardware(2);
    shown_later += hardware().fine_textures_drawn();
    CHECK(fine_ones(one, 1) == 1);
  }
  CHECK(shown_later == 6);
}

// Smoothed, a finer picture keeps to the polygon's side of a seam, as
// smoothed_textures_never_mix_in_texels_past_a_seam has it for textures.
TEST(finer_pictures_never_mix_in_texels_past_a_seam) {
  hardware();
  for (const int factor : {2, 3, 4}) {
    for (const auto filter : {PolygonRenderer::TextureFilter::Nearest, PolygonRenderer::TextureFilter::Bilinear,
                              PolygonRenderer::TextureFilter::ThreePoint}) {
      Frame f;
      f.video.set_control(VideoMemory::kA, VideoMemory::kEnable);
      std::vector<u32> texels, pixels(static_cast<std::size_t>(256 * factor * factor));
      for (u32 i = 0; i < 256; ++i) f.video.write(0x06800000 + i * 2, 2, 0x8000 | (i % 16 < 8 ? (8 + i / 16) << 5 : 31u));
      for (int y = 0; y < 16 * factor; ++y)
        for (int x = 0; x < 16 * factor; ++x)
          pixels[static_cast<std::size_t>(y * 16 * factor + x)] =
              0xFF000000u | (x < 8 * factor ? (100u + static_cast<u32>(x * 7 + y * 3) % 100) << 8 : 0xFFu);
      f.video.set_control(VideoMemory::kA, VideoMemory::kEnable | 3);
      f.control(PolygonRenderer::kTextures);
      f.io.write(PolygonRenderer::kClearColour, 4, 31u << 16);
      f.r.set_texture_filter(filter);
      const auto corner = [](int x, int y, int s, int t) {
        Vertex v = Frame::vertex(x, y, 0x3FFFF, 0x400000);
        v.s = static_cast<std::int16_t>(s * 16);
        v.t = static_cast<std::int16_t>(t * 16);
        return v;
      };
      const u32 texture = 7u << 26 | 1u << 20 | 1u << 23;
      const Vertex a[4] = {corner(0, 0, 0, 0), corner(0, 192, 0, 16), corner(128, 192, 8, 16), corner(128, 0, 8, 0)};
      const Vertex b[4] = {corner(128, 0, 16, 0), corner(128, 192, 16, 16), corner(256, 192, 8, 16), corner(256, 0, 8, 0)};
      // And small ones, of which a pixel covers several of the picture's.
      const Vertex c[4] = {corner(10, 10, 0, 0), corner(10, 21, 0, 16), corner(20, 21, 8, 16), corner(20, 10, 8, 0)};
      f.polygon(a, 4, kOpaque | number(1), texture);
      f.polygon(b, 4, kOpaque | number(2), texture);
      Vertex near_c[4];
      for (int i = 0; i < 4; ++i) near_c[i] = c[i], near_c[i].z = 0x200000;
      f.polygon(near_c, 4, kOpaque | number(3), texture);
      f.r.on_new_texture = [&](int, int, const std::vector<u32>& rgba) { texels = rgba; };
      f.r.build_scene(f.frame, f.video);
      auto fine = std::make_shared<FineTextures::Fine>();
      fine->factor = factor;
      fine->whole = true;
      fine->pixels = std::make_shared<const std::vector<u32>>(pixels);
      const auto set = std::make_shared<FineTextures>();
      REQUIRE(set->add(16, 16, texels, fine) == FineTextures::Added::Yes);
      f.r.set_fine_textures(set);
      const std::vector<u32> drawn = f.graphics_hardware(4);
      CHECK(hardware().fine_textures_drawn() == 1);
      int foreign = 0;
      for (int y = 0; y < 768; ++y)
        for (int x = 0; x < 1024; ++x) {
          const u32 p = drawn[static_cast<std::size_t>(y) * 1024 + x];
          foreign += (x < 512 ? (p & 0xFF) != 0 : (p & 0xFFFF00) != 0) ? 1 : 0;
        }
      if (foreign != 0) std::printf("    %d times, filter %d: %d pixels\n", factor, static_cast<int>(filter), foreign);
      CHECK(foreign == 0);
    }
  }
}

// A screen whose picture would come out as it is, is not drawn again
// (Hardware3D::update_made()): with all that goes into it the same, no pass
// runs; with any one thing changed it is drawn, as a screen drawn anew.
namespace {

std::uint64_t passes() { return bd::frame_log::state().counts.gpu_passes; }

// All that draw() is given for a screen.
struct ScreenInputs {
  // The processor's 2D (not `by_lines`), or an engine's lines.
  bool by_lines = false;
  std::vector<u32> pixels, sides;
  std::array<std::int16_t, 192> scroll{};
  bd::nds::Frame2D frame;
  bd::nds::Video2D video;
  const bd::nds::HardwareScene* scene = nullptr;
  std::uint64_t capture = 0;
  bd::nds::CaptureLines lines;
  std::uint16_t brightness = 0;
  int scale = 2;
  float amount = -1;

  // Drawn as screen `which`; whether a pass ran.
  bool draw(int which = 0) const {
    Hardware3D& h = hardware();
    Hardware3D::Picture picture;
    if (by_lines) {
      picture.lines = &frame;
      picture.video = &video;
    } else {
      picture.pixels = &pixels;
      if (!sides.empty()) picture.sides = &sides;
    }
    if (scene != nullptr) picture.scroll_3d = &scroll;
    const std::uint64_t before = passes();
    bool failed = false;
    REQUIRE(h.draw(which, picture, scene, capture, &lines, brightness, scale, failed, amount) != nullptr && !failed);
    CHECK(h.reused(which) == (passes() == before));
    return passes() != before;
  }
};

std::vector<u32> read(int which = 0) {
  std::vector<u32> pixels;
  REQUIRE(hardware().read_screen(which, pixels));
  return pixels;
}

struct Change {
  const char* what;
  void (*make)(ScreenInputs&);
};

// `base` drawn, and drawn again without a pass; then each of `changes` made
// to it alone: drawn, as a fresh drawing of it is, not as `base`; and `base`
// again.
void check_changes(const ScreenInputs& base, const std::vector<Change>& changes) {
  Hardware3D& h = hardware();
  h.forget_screens();
  CHECK(base.draw());
  const std::vector<u32> wanted = read();
  CHECK(!base.draw() && read() == wanted);
  for (const Change& c : changes) {
    ScreenInputs changed = base;
    c.make(changed);
    const bool drawn = changed.draw();
    const std::vector<u32> pixels = read();
    CHECK(!changed.draw() && read() == pixels);
    h.forget_screens();
    CHECK(changed.draw());
    const bool fresh = read() == pixels, other = pixels != wanted;
    const bool back = base.draw() && read() == wanted && !base.draw();
    if (!drawn || !fresh || !other || !back)
      std::printf("    %s: %s, %s a fresh drawing, %s the picture before; %s\n", c.what, drawn ? "drawn" : "not drawn",
                  fresh ? "as" : "not as", other ? "not" : "the same as", back ? "back again" : "not back again");
    CHECK(drawn && fresh && other && back);
  }
}

}  // namespace

TEST(hardware_shows_a_screen_again_only_with_all_that_goes_into_it_the_same) {
  using bd::nds::DisplayEngine;
  Hardware3D& h = hardware();
  for (const bd::nds::WideAspect aspect : {bd::nds::kNotWide, bd::nds::kWide16x9}) {
    h.set_wide(aspect);
    // Two scenes (static: the changes below are plain functions), with
    // outlines and fog.
    static const bd::nds::HardwareScene* scenes[2];
    static bd::nds::HardwareScene kept_scenes[2];
    for (int k = 0; k < 2; ++k) {
      Frame f;
      f.control(PolygonRenderer::kEdgeMarking | PolygonRenderer::kFog | 4 << PolygonRenderer::kFogShift);
      f.io.write(PolygonRenderer::kFogColour, 4, 31 | 31u << 16);
      for (u32 i = 0; i < 32; ++i) f.io.write(PolygonRenderer::kFogTable + i, 1, 2 * i);
      cave(f);
      if (k == 1)
        f.polygon({Frame::vertex(180, 5, 63, 0x100), Frame::vertex(180, 40, 63, 0x100), Frame::vertex(240, 40, 63, 0x100)},
                  kOpaque | number(3));
      kept_scenes[k] = f.fresh_scene(aspect.wide());
      scenes[k] = &kept_scenes[k];
    }
    // Captures of one colour each, in all the places there are.
    h.forget_captures();
    bd::nds::CaptureRecipe recipe;
    for (const std::uint64_t n : {501, 502, 503, 504, 505}) {
      const std::vector<u32> colour(static_cast<std::size_t>(kWidth) * kHeight, n == 501 ? 40u : 40u << 6);
      REQUIRE(h.capture(*scenes[0], recipe, colour, n, 2, {501, 502, 0, 0}));
    }
    // The left third a 2D colour, the middle the capture under the 3D, the
    // right the 3D alone.
    ScreenInputs base;
    base.scene = scenes[0];
    base.capture = 501;
    base.pixels.resize(static_cast<std::size_t>(kWidth) * kHeight);
    for (std::size_t i = 0; i < base.pixels.size(); ++i)
      base.pixels[i] = i % kWidth < 80 ? 20u << 12 : i % kWidth < 160 ? DisplayEngine::kCapturedBelow : DisplayEngine::kMark3D;
    if (aspect.wide())
      base.sides.assign(static_cast<std::size_t>(2 * DisplayEngine::kSideColumns) * kHeight, 9u << 6);
    for (int y = 0; y < kHeight; ++y) {
      base.lines.lines[static_cast<std::size_t>(y)].on = true;
      base.lines.lines[static_cast<std::size_t>(y)].y0 = y * 256;
    }
    std::vector<Change> changes{
        {"the scene", [](ScreenInputs& s) { s.scene = scenes[1]; }},
        {"no scene", [](ScreenInputs& s) { s.scene = nullptr; }},
        {"a pixel", [](ScreenInputs& s) { s.pixels[100 * kWidth + 20] = 63; }},
        {"a mark", [](ScreenInputs& s) { s.pixels.back() = 1; }},
        {"the scroll of a line", [](ScreenInputs& s) { s.scroll[90] = 12; }},
        {"the capture", [](ScreenInputs& s) { s.capture = 502; }},
        {"no capture", [](ScreenInputs& s) { s.capture = 0; }},
        {"a line of the capture's map", [](ScreenInputs& s) { s.lines.lines[7].on = false; }},
        {"the brightness", [](ScreenInputs& s) { s.brightness = 1 << 14 | 8; }},
        {"the brightness by time", [](ScreenInputs& s) { s.brightness = 2 << 14 | 8, s.amount = 7.5f; }},
        {"the scale", [](ScreenInputs& s) { s.scale = 3, s.capture = 0; }},
    };
    // (A change of scale lets go of the captures: last, and not come back
    // from.)
    const Change scale = changes.back();
    changes.pop_back();
    if (aspect.wide()) {
      changes.push_back({"a side's pixel", [](ScreenInputs& s) { s.sides[50] = 63; }});
      changes.push_back({"no sides", [](ScreenInputs& s) { s.sides.clear(); }});
    }
    check_changes(base, changes);

    // The other screen's picture leaves this one's alone; the scene drawn
    // anew for it does not.
    CHECK(!base.draw());
    const std::vector<u32> wanted = read();
    ScreenInputs other = base;
    other.pixels.assign(other.pixels.size(), 63u << 6);
    CHECK(other.draw(1) && !base.draw() && read() == wanted && !other.draw(1));
    other.scene = scenes[1];
    CHECK(other.draw(1) && base.draw() && read() == wanted);
    // The capture made again under the same number, of another colour.
    const std::vector<u32> white(static_cast<std::size_t>(kWidth) * kHeight, 0x3FFFF);
    REQUIRE(h.capture(*scenes[0], recipe, white, 501, 2, {501, 502, 0, 0}));
    CHECK(base.draw() && read() != wanted && !base.draw());
    // MSAA, and back.
    h.set_anti_aliasing(4);
    if (h.msaa_samples() > 1) CHECK(base.draw() && !base.draw());
    h.set_anti_aliasing(1);
    CHECK(base.draw() && !base.draw());
    // The scale: other targets.
    ScreenInputs larger = base;
    scale.make(larger);
    CHECK(larger.draw() && !larger.draw());
    CHECK(read().size() == static_cast<std::size_t>(Hardware3D::picture_width(3, aspect)) * kHeight * 3);
    CHECK(base.draw());
    // Another console: nothing of the one before is used.
    CHECK(!base.draw());
    h.forget_captures();
    CHECK(base.draw());
    // The aspect.
    h.set_wide(aspect.wide() ? bd::nds::kNotWide : bd::nds::kWide16x10);
    CHECK(base.draw() && !base.draw());
  }
  h.set_wide(bd::nds::kNotWide);
}

// The same for a 2D picture drawn from an engine's lines: its registers,
// the palette, the sprites, the HUD's moves and the video memory it reads;
// not the memory that only the other engine reads.
TEST(hardware_shows_a_2d_picture_again_only_with_all_the_engine_reads_the_same) {
  Hardware3D& h = hardware();
  static VideoMemory* video;
  static bd::nds::Video2DRecorder* recorder;
  // Video memory as a frame takes it; `during`: written with `value` before
  // line `line` is drawn.
  static const auto take = [](ScreenInputs& s, u32 during = 0, u32 value = 0x07070707, unsigned line = 100) {
    REQUIRE(recorder->place(*video));
    recorder->begin(*video, true, true);
    for (unsigned y = 0; y < kHeight; ++y) {
      if (y == line && during != 0)
        for (u32 at = during; at < during + 0x800; at += 4) video->write(at, 4, value);
      recorder->line(*video, y);
    }
    REQUIRE(recorder->finish() == 0);
    s.video = recorder->video_2d();
  };
  for (const bool is_second : {false, true}) {
    // Backgrounds in bank A or C, sprites in bank E or D, an extended
    // palette of the other engine's in I or F.
    VideoMemory memory;
    bd::nds::Video2DRecorder records;
    video = &memory, recorder = &records;
    memory.set_control(VideoMemory::kA, static_cast<std::uint8_t>(VideoMemory::kEnable | 1));
    memory.set_control(VideoMemory::kC, static_cast<std::uint8_t>(VideoMemory::kEnable | 4));
    memory.set_control(VideoMemory::kE, static_cast<std::uint8_t>(VideoMemory::kEnable | 2));
    memory.set_control(VideoMemory::kD, static_cast<std::uint8_t>(VideoMemory::kEnable | 4));
    // Both engines the same: tiles 1 to 32 of a colour each, a map of them
    // at 0x8000 (background 3, 256 colours), and a sprite of colour 5.
    for (const u32 base : {0x06000000u, 0x06200000u}) {
      for (u32 tile = 1; tile <= 32; ++tile)
        for (u32 i = 0; i < 64; i += 4) memory.write(base + tile * 64 + i, 4, tile * 0x01010101u);
      for (u32 n = 0; n < 1024; ++n) memory.write(base + 0x8000 + n * 2, 2, n % 32 + 1);
      for (u32 i = 0; i < 64; i += 4) memory.write(base + 0x400000 + 128 + i, 4, 0x05050505u);
    }
    ScreenInputs base;
    base.by_lines = true;
    base.frame.by_hardware = true;
    base.frame.second_engine = is_second;
    base.frame.palettes.assign(0x800, 0);  // Two copies, the first in use.
    base.frame.sprites.assign(0x800, 0);
    for (std::size_t n = 1; n < 0x400; ++n) base.frame.palettes[n] = static_cast<std::uint8_t>(n * 37);
    base.frame.palettes[0x200 + 10] = 31;  // Sprites' colour 5.
    base.frame.sprites[0] = 60, base.frame.sprites[1] = 1 << 5, base.frame.sprites[2] = 100, base.frame.sprites[4] = 4;
    for (std::size_t y = 0; y < kHeight; ++y) {
      base.frame.lines[y * bd::nds::Frame2D::kWords] = 1u << 16 | 1u << 11 | 1u << 12;
      base.frame.lines[y * bd::nds::Frame2D::kWords + 2] = 0x1083u << 16;
    }
    take(base);
    check_changes(
        base, {
                  {"a line's scroll", [](ScreenInputs& s) { s.frame.lines[50 * bd::nds::Frame2D::kWords + 6] = 4; }},
                  {"a line's control", [](ScreenInputs& s) { s.frame.lines[191 * bd::nds::Frame2D::kWords] = 0; }},
                  {"the palette", [](ScreenInputs& s) { s.frame.palettes[20] ^= 7; }},
                  {"a line's palette", [](ScreenInputs& s) { s.frame.lines[9 * bd::nds::Frame2D::kWords + 21] = 1; }},
                  {"a sprite", [](ScreenInputs& s) { s.frame.sprites[2] = 120; }},
                  {"a part the wide HUD moves",
                   [](ScreenInputs& s) {
                     bd::nds::HudPlan plan;
                     plan.add_area(0, 80, 64, 88, 24, 1u << 3);
                     plan.on = true;
                     plan.to_words(s.frame.hud.data());
                   }},
                  {"the processor's picture",
                   [](ScreenInputs& s) {
                     s.by_lines = false;
                     s.pixels.assign(static_cast<std::size_t>(kWidth) * kHeight, 63u << 6);
                   }},
              });
    // Video memory it reads: a tile, the map, the sprite, and a line's
    // change to a tile. Each on the last (the versions only go up), and
    // drawn again once with nothing changed.
    std::vector<u32> was = read();
    const u32 own = is_second ? 0x06200000 : 0x06000000, others = is_second ? 0x06000000 : 0x06200000;
    ScreenInputs s = base;
    CHECK(!s.draw());
    for (const u32 at : {own + 3 * 64, own + 0x8000 + 4, own + 0x400000 + 128}) {
      memory.write(at, 2, 0x0101);
      take(s);
      CHECK(s.draw());
      const std::vector<u32> now = read();
      CHECK(now != was);
      h.forget_screens();
      CHECK(s.draw() && read() == now && !s.draw());
      was = now;
    }
    // What only the other engine reads: not drawn again, and right when that
    // engine is drawn next.
    for (const u32 at : {others + 5 * 64, others + 0x8000 + 8, others + 0x400000 + 128}) {
      memory.write(at, 2, 0x0202);
      take(s);
      CHECK(!s.draw() && read() == was);
    }
    take(s, others + 6 * 64);
    CHECK(!s.draw() && read() == was);
    ScreenInputs of_other = s;
    of_other.frame.second_engine = !is_second;
    CHECK(of_other.draw(1));
    const std::vector<u32> others_picture = read(1);
    h.forget_captures();  // Video memory sent whole again.
    CHECK(of_other.draw(1) && read(1) == others_picture);
    CHECK(s.draw() && read() == was);
    // The same written again, as the game's menus do each frame: not drawn.
    memory.write(own + 3 * 64, 2, 0x0101);
    memory.write(own + 0x8000 + 4, 2, 0x0101);
    take(s);
    CHECK(!s.draw() && read() == was);
    // Changed while the lines are drawn: drawn, and again when the next
    // frame has it from the start. The same change made again each frame,
    // after what it was is put back (as the game's menus do): not drawn;
    // from another line on, or to something else: drawn.
    const auto put_back = [&] {
      for (u32 tile = 6; tile < 6 + 32; ++tile)
        for (u32 i = 0; i < 64; i += 4) memory.write(own + tile * 64 + i, 4, tile <= 32 ? tile * 0x01010101u : 0);
    };
    const auto changed_during = [&](u32 value, unsigned line) {
      put_back();
      take(s, own + 6 * 64, value, line);
    };
    changed_during(0x07070707, 100);
    CHECK(s.draw() && !s.draw());
    std::vector<u32> during = read();
    CHECK(during != was);
    changed_during(0x07070707, 100);
    CHECK(!s.draw() && read() == during);
    for (const auto& [value, line] : {std::pair{0x07070707u, 60u}, {0x09090909u, 60u}, {0x07070707u, 100u}}) {
      changed_during(value, line);
      CHECK(s.draw() && read() != during && !s.draw());
      during = read();
      h.forget_screens();
      CHECK(s.draw() && read() == during);
    }
    take(s);
    CHECK(s.draw() && read() != during && !s.draw());
    was = read();
    // Targets made anew hold no picture, though nothing it is made of has
    // changed.
    h.set_anti_aliasing(4);
    if (h.msaa_samples() > 1) CHECK(s.draw() && read() == was && !s.draw());
    h.set_anti_aliasing(1);
    CHECK(s.draw() && read() == was && !s.draw());
    h.set_wide(bd::nds::kWide16x9);
    CHECK(s.draw() && !s.draw());
    h.set_wide(bd::nds::kNotWide);
    CHECK(s.draw() && read() == was && !s.draw());
    // Two banks change places: the same memory, read elsewhere.
    if (!is_second) {
      const auto place = [&](VideoMemory::Bank bank, unsigned offset) {
        memory.set_control(bank, static_cast<std::uint8_t>(VideoMemory::kEnable | 1 | offset << 3));
      };
      place(VideoMemory::kB, 1);
      take(s);
      s.draw();
      CHECK(!s.draw() && read() == was);
      place(VideoMemory::kB, 0);
      place(VideoMemory::kA, 1);
      take(s);
      CHECK(s.draw() && read() != was);
      place(VideoMemory::kB, 1);
      place(VideoMemory::kA, 0);
      take(s);
      CHECK(s.draw() && read() == was);
    }
    // Its memory put elsewhere.
    memory.set_control(is_second ? VideoMemory::kC : VideoMemory::kA, VideoMemory::kEnable);
    take(s);
    CHECK(s.draw() && read() != was);
    was = read();
    // A bank shown as it is (display mode 2): plain memory.
    if (!is_second) {
      for (std::size_t y = 0; y < kHeight; ++y) s.frame.lines[y * bd::nds::Frame2D::kWords] = 2u << 16;
      take(s);
      CHECK(s.draw() && !s.draw());
      was = read();
      memory.write(0x06800000 + 2 * (90 * kWidth + 30), 2, 0x7FFF);
      take(s);
      CHECK(s.draw() && read() != was);
    }
  }
}

// A smaller picture (downscaled()) is made again only of another picture or
// other columns of it.
TEST(hardware_downscales_the_same_picture_once) {
  Hardware3D& h = hardware();
  Frame f;
  f.control(PolygonRenderer::kEdgeMarking);
  cave(f);
  ScreenInputs s;
  s.scene = &f.fresh_scene();
  s.scale = 4;
  s.pixels.assign(static_cast<std::size_t>(kWidth) * kHeight, bd::nds::DisplayEngine::kMark3D);
  h.forget_screens();
  CHECK(s.draw());
  const auto smaller = [&](float from, float across, int width, int height) {
    const std::uint64_t before = passes();
    REQUIRE(h.downscaled(0, from, across, width, height) != nullptr);
    return passes() != before;
  };
  std::vector<u32> first, second, third;
  CHECK(smaller(0, 1024, 256, 192) && h.read_downscaled(0, first));
  CHECK(!smaller(0, 1024, 256, 192));
  CHECK(!s.draw() && !smaller(0, 1024, 256, 192));
  CHECK(h.read_downscaled(0, second) && second == first);
  // Another picture; the first again; other columns; another size.
  s.pixels[0] = 63;
  CHECK(s.draw() && smaller(0, 1024, 256, 192) && h.read_downscaled(0, second) && second != first);
  s.pixels[0] = bd::nds::DisplayEngine::kMark3D;
  CHECK(s.draw() && smaller(0, 1024, 256, 192) && h.read_downscaled(0, third) && third == first);
  CHECK(smaller(8, 1000, 256, 192) && !smaller(8, 1000, 256, 192));
  CHECK(smaller(8, 1000, 300, 200) && !smaller(8, 1000, 300, 200));
}

// --check-2d's check of all this: a picture that would be shown again is
// drawn anew, and is the same.
TEST(hardware_checks_the_screens_shown_again) {
  Hardware3D& h = hardware();
  Frame f;
  cave(f);
  ScreenInputs s;
  s.scene = &f.fresh_scene();
  s.pixels.assign(static_cast<std::size_t>(kWidth) * kHeight, bd::nds::DisplayEngine::kMark3D);
  h.forget_screens();
  CHECK(s.draw());
  h.set_check_reuse(true);
  const std::uint64_t checked = h.reuses_checked(), wrong = h.reuses_wrong();
  CHECK(s.draw() && s.draw());
  h.set_check_reuse(false);
  CHECK(h.reuses_checked() == checked + 2 && h.reuses_wrong() == wrong);
  CHECK(!s.draw());
}

// A screen with only 2D on it is made at the DS's size (Hardware3D::small())
// and enlarged only where the window needs it so (whole()).
namespace {

std::uint64_t pixels_drawn() { return bd::frame_log::state().counts.gpu_pixels; }

// A picture with every six-bit part in it, no two pixels near each other the
// same.
ScreenInputs only_2d(int scale) {
  ScreenInputs s;
  s.scale = scale;
  s.pixels.resize(static_cast<std::size_t>(kWidth) * kHeight);
  for (std::size_t i = 0; i < s.pixels.size(); ++i) s.pixels[i] = static_cast<u32>(i * 7919 + i / kWidth * 31) & 0x3FFFF;
  return s;
}

// The same put together at the full size: with a capture that is not kept,
// to be shown at the sides only, compose has nothing to put in either, but
// does not know so before.
ScreenInputs at_full_size(ScreenInputs s) {
  s.capture = 987654;
  s.lines.sides_only = true;
  return s;
}

}  // namespace

TEST(hardware_makes_a_screen_with_only_2d_at_the_ds_s_size) {
  Hardware3D& h = hardware();
  Handmade2D made;
  tiles_under_a_bar(made);
  made.draw();
  for (const bd::nds::WideAspect aspect : {bd::nds::kNotWide, bd::nds::kWide16x9, bd::nds::kWide16x10}) {
    h.set_wide(aspect);
    for (const int scale : {1, 2, 3, 4, 7}) {
      for (const std::uint16_t brightness : {0, 1 << 14 | 7, 2 << 14 | 7}) {
        for (const bool by_lines : {false, true}) {
          ScreenInputs s = only_2d(scale);
          s.brightness = brightness;
          s.by_lines = by_lines;
          s.frame = made.frame;
          s.video = made.video_2d;
          s.frame.second_engine = true;
          h.forget_screens();
          std::uint64_t before = pixels_drawn();
          CHECK(s.draw());
          // At 1x there is nothing to spare but a wide picture's sides.
          const bool small = scale > 1 || aspect.wide();
          CHECK(h.small(0) == small);
          const std::uint64_t ds = static_cast<std::uint64_t>(kWidth) * kHeight;
          CHECK(pixels_drawn() - before == ds * (by_lines ? 2 : 1));
          // Enlarged once.
          before = pixels_drawn();
          const std::vector<u32> pixels = read();
          const std::uint64_t enlarged = ds * static_cast<unsigned>(scale * scale);
          CHECK(pixels_drawn() - before ==
                (small ? enlarged + (aspect.wide() ? pixels.size() : 0) : 0));  // (A wide one's sides cleared first.)
          before = pixels_drawn();
          CHECK(read() == pixels && !s.draw() && read() == pixels && pixels_drawn() == before);
          const ScreenInputs full = at_full_size(s);
          CHECK(full.draw() && !h.small(0));
          CHECK(read() == pixels);
          CHECK(s.draw() && h.small(0) == small && read() == pixels);
        }
      }
      // With a scene, or something at a wide picture's sides, it is not.
      ScreenInputs s = only_2d(scale);
      Frame f;
      cave(f);
      s.scene = &f.fresh_scene(aspect.wide());
      CHECK(s.draw() && !h.small(0));
      if (aspect.wide()) {
        s = only_2d(scale);
        s.sides.assign(static_cast<std::size_t>(2 * bd::nds::DisplayEngine::kSideColumns) * kHeight, 63);
        CHECK(s.draw() && !h.small(0));
        s.by_lines = true;
        s.frame = made.frame;
        s.video = made.video_2d;
        CHECK(s.draw() && !h.small(0));
      }
    }
  }
  h.set_wide(bd::nds::kNotWide);
}

namespace {

using bd::gfx::ScreenFilter;

// `texture`'s part `from` drawn at `to` of a window of the size of `width`
// by `height` pixels, as GameScreen::draw() does it with `filter`; `made`:
// it is the graphics hardware's own picture of screen 0, made at `scale`.
std::vector<u32> in_a_window(SDL_Texture* texture, SDL_FRect from, const SDL_FRect& to, ScreenFilter filter, bool made,
                             int scale, int width, int height) {
  SDL_Renderer* renderer = Gpu::get().renderer;
  SDL_Texture* enlarged = nullptr;
  if (made && filter == ScreenFilter::SharpSmoothEdges) {
    const int factor = bd::gfx::enlarge_factor(filter, to.h / kHeight, 8192, scale);
    if (factor != scale) {
      float w = 0, h = 0;
      SDL_GetTextureSize(texture, &w, &h);
      const float times = static_cast<float>(factor / scale);
      enlarged = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_TARGET, static_cast<int>(w * times),
                                   static_cast<int>(h * times));
      REQUIRE(enlarged != nullptr);
      SDL_SetTextureBlendMode(enlarged, SDL_BLENDMODE_NONE);
      SDL_SetTextureScaleMode(texture, SDL_SCALEMODE_NEAREST);
      SDL_SetRenderTarget(renderer, enlarged);
      SDL_RenderTexture(renderer, texture, nullptr, nullptr);
      from = {from.x * times, from.y * times, from.w * times, from.h * times};
      texture = enlarged;
      made = false;
    }
  }
  SDL_Texture* window = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_TARGET, width, height);
  REQUIRE(window != nullptr);
  SDL_FRect source = from, place = to;
  if (made && filter != ScreenFilter::Sharp && from.h > to.h * 1.001f) {
    texture = hardware().downscaled(0, from.x, from.w, static_cast<int>(to.w), static_cast<int>(to.h));
    REQUIRE(texture != nullptr);
    source = {0, 0, to.w, to.h};
    place = {std::round(to.x), std::round(to.y), to.w, to.h};
  } else {
    SDL_SetTextureScaleMode(texture, filter == ScreenFilter::Sharp ? SDL_SCALEMODE_NEAREST : SDL_SCALEMODE_LINEAR);
  }
  SDL_SetRenderTarget(renderer, window);
  SDL_SetRenderDrawColor(renderer, 0, 0, 0, 255);
  SDL_RenderClear(renderer);
  SDL_RenderTexture(renderer, texture, &source, &place);
  SDL_Surface* surface = SDL_RenderReadPixels(renderer, nullptr);
  REQUIRE(surface != nullptr && surface->format == SDL_PIXELFORMAT_RGBA32 && surface->w == width && surface->h == height);
  std::vector<u32> pixels;
  for (int y = 0; y < height; ++y) {
    const auto* row = reinterpret_cast<const u32*>(static_cast<const std::uint8_t*>(surface->pixels) + y * surface->pitch);
    pixels.insert(pixels.end(), row, row + width);
  }
  SDL_DestroySurface(surface);
  SDL_SetRenderTarget(renderer, nullptr);
  SDL_DestroyTexture(window);
  if (enlarged != nullptr) SDL_DestroyTexture(enlarged);
  return pixels;
}

}  // namespace

// In the window, a picture of the DS's size shown without smoothing where
// gfx::shows_blocks() says so is the same, pixel for pixel, as the one made
// at the scale of the 3D and shown with the filter.
TEST(hardware_s_small_pictures_look_the_same_in_the_window) {
  Hardware3D& h = hardware();
  int compared = 0;
  for (const bd::nds::WideAspect aspect : {bd::nds::kNotWide, bd::nds::kWide16x9}) {
    h.set_wide(aspect);
    for (const int made_at : {2, 3, 4, 8})
      for (const int shown_at : {1, 2, 3, 4, 5})
        for (const ScreenFilter filter : {ScreenFilter::SharpSmoothEdges, ScreenFilter::Smooth, ScreenFilter::Sharp}) {
          const int width = 256 * shown_at + 31, height = 192 * shown_at + 9;
          // As the layout's arithmetic leaves it, a hair off.
          const bd::gfx::Rect at{13.00001, 4, 256.0 * shown_at, 192.0 * shown_at};
          if (!bd::gfx::shows_blocks(filter, shown_at, at, 8192, made_at)) {
            CHECK(filter == ScreenFilter::Smooth && made_at < shown_at);
            continue;
          }
          const SDL_FRect to{static_cast<float>(at.x), static_cast<float>(at.y), static_cast<float>(at.w), static_cast<float>(at.h)};
          const ScreenInputs s = only_2d(made_at);
          at_full_size(s).draw();
          REQUIRE(!h.small(0));
          bool failed = false;
          Hardware3D::Picture picture;
          picture.pixels = &s.pixels;
          const int full_width = Hardware3D::picture_width(made_at, aspect);
          const SDL_FRect middle{static_cast<float>(full_width - 256 * made_at) / 2, 0, 256.0f * static_cast<float>(made_at),
                                 192.0f * static_cast<float>(made_at)};
          const std::vector<u32> large = in_a_window(h.whole(0), middle, to, filter, true, made_at, width, height);
          SDL_Texture* small = h.draw(0, picture, nullptr, 0, nullptr, 0, made_at, failed);
          REQUIRE(small != nullptr && h.small(0));
          const std::vector<u32> blocks = in_a_window(small, {0, 0, 256, 192}, to, ScreenFilter::Sharp, false, 1, width, height);
          int differ = 0;
          for (std::size_t i = 0; i < large.size(); ++i) differ += large[i] != blocks[i] ? 1 : 0;
          if (differ != 0)
            std::printf("    made at %dx, shown at %dx, filter %d: %d pixels differ\n", made_at, shown_at,
                        static_cast<int>(filter), differ);
          CHECK(differ == 0);
          ++compared;
        }
  }
  h.set_wide(bd::nds::kNotWide);
  std::printf("    %d windows compared\n", compared);
  CHECK(compared > 80);
}

// With MSAA, the pass before its own draws all but the colour, by shaders
// that do not work it out (scene.frag, NO_COLOUR): the depths, fog marks,
// numbers and edges are the very ones the pass with the colour draws, which
// shows too which pixels each polygon was drawn on (alpha test, stencil).
TEST(hardware_msaa_s_first_pass_draws_all_but_the_colour_as_without_msaa) {
  Hardware3D& h = hardware();
  h.set_anti_aliasing(4);
  const int samples = h.msaa_samples();
  h.set_anti_aliasing(1);
  if (samples == 1) SKIP("the graphics device has no MSAA");
  std::mt19937 random(20261224);
  const PolygonRenderer::TextureFilter filters[] = {PolygonRenderer::TextureFilter::Nearest, PolygonRenderer::TextureFilter::Bilinear,
                                                    PolygonRenderer::TextureFilter::ThreePoint};
  constexpr int kScenes = 36;
  int same = 0, in_part = 0;
  for (int round = 0; round < kScenes; ++round) {
    const bool wide = round % 4 == 3;
    const int scale = 1 + (round % 3) + (wide ? 0 : 1);
    h.set_wide(wide ? bd::nds::kWide16x9 : bd::nds::kNotWide);
    Frame f;
    f.r.set_texture_filter(filters[round / 4 % 3]);
    random_scene(f, random, 0);
    ScreenInputs s;
    s.scale = scale;
    s.pixels.assign(static_cast<std::size_t>(kWidth) * kHeight, bd::nds::DisplayEngine::kMark3D);
    std::vector<u32> depths[2], numbers[2];
    std::uint64_t drawn[2]{};
    const bd::nds::HardwareScene scene = f.fresh_scene(wide);
    for (const int k : {0, 1}) {
      h.set_anti_aliasing(k == 0 ? 1 : 4);
      bd::nds::HardwareScene again = scene;
      again.serial = f.fresh_scene(wide).serial;
      s.scene = &again;
      const std::uint64_t before = pixels_drawn();
      CHECK(s.draw());
      drawn[k] = pixels_drawn() - before;
      REQUIRE(h.read_marks(depths[k], numbers[k]));
    }
    // One target less in the first pass, and MSAA's three of many points.
    const std::uint64_t pixels = depths[0].size();
    CHECK(drawn[1] - drawn[0] == pixels * static_cast<unsigned>(3 * samples - 1));
    same += depths[0] == depths[1] && numbers[0] == numbers[1] ? 1 : 0;
    // Not the clear plane's alone.
    const auto covered = std::count_if(numbers[0].begin(), numbers[0].end(), [](u32 n) { return n >> 24 != 0; });
    in_part += covered > 0 && static_cast<std::uint64_t>(covered) < pixels ? 1 : 0;
  }
  h.set_anti_aliasing(1);
  h.set_wide(bd::nds::kNotWide);
  std::printf("    %d of %d scenes the same\n", same, kScenes);
  CHECK(same == kScenes);
  CHECK(in_part > kScenes / 2);
}

// A battle's frames as the game makes them (docs/DEVELOPMENT.md, the layers
// and effects of a battle), with a made-up scene: the main engine shows bank
// D (display mode 2), and each second frame a capture blends its picture,
// the 3D over the 2D, with the last capture in that bank. The whole way the
// program goes: nds::Display makes the recipe and finds the capture shown,
// Hardware3D makes the capture and the screen.
namespace {

constexpr u32 kEngine = 1u << 8 | 1u << 3;  // Background 0 on, as the 3D.
constexpr u32 kBankD = 3;

struct Battle {
  using Display = bd::nds::Display;
  bd::nds::Arm9Io io;
  bd::nds::Interrupts irq;
  VideoMemory video;
  std::array<std::uint8_t, 0x800> palette{}, sprites{};
  GeometryEngine geometry{irq};
  PolygonRenderer renderer;
  Display display{video, palette.data(), sprites.data(), geometry, renderer};
  int scale;
  bool wide;
  bd::nds::HardwareScene scene;  // The last frame's, as the graphics hardware knows it.
  std::vector<u32> pixels;       // The bottom screen as shown.

  Battle(int at_scale, bd::nds::WideAspect aspect = bd::nds::kNotWide) : scale(at_scale), wide(aspect.wide()) {
    hardware().set_wide(aspect);
    hardware().forget_captures();
    display.attach(io);
    renderer.attach(io);
    geometry.attach(io);
    display.set_hardware_3d(true);
    display.set_modern_effects(scale > 1 || wide);
    if (wide) {
      geometry.set_wide(aspect);
      display.set_sides(true);
    }
    io.write(PolygonRenderer::kClearDepth, 2, 0x7FFF);
    palette[0] = 0xE0, palette[1] = 0x03;  // The backdrop, green.
    video.set_control(VideoMemory::kD, VideoMemory::kEnable);
  }
  ~Battle() { hardware().set_wide(bd::nds::kNotWide); }

  void triangle(u32 polygon_number, u32 colour, u32 z, const std::array<std::array<int, 2>, 3>& corners) {
    io.write(0x040004A4, 4, 0x001F00C0 | polygon_number << 24);
    io.write(0x04000500, 4, 0);
    io.write(0x04000480, 4, colour);
    for (const auto& c : corners)
      io.write(0x04000490, 4, (static_cast<u32>(c[0]) & 0x3FF) | (static_cast<u32>(c[1]) & 0x3FF) << 10 | (z & 0x3FF) << 20);
  }
  // A red triangle with a slanting side, half of it over the 2D's green,
  // half over a blue triangle further back; then "swap buffers".
  void send_scene() {
    triangle(1, 0x7C00, 0x20, {{{-60, 50}, {-60, 0}, {60, 0}}});
    triangle(2, 0x001F, 0, {{{-50, 40}, {-50, -40}, {40, -40}}});
    io.write(0x04000540, 4, 0);
  }
  // A frame; the game asks for its picture's capture first if `blend`
  // (DISPCAPCNT; 0 for none). Then what the graphics hardware does with it.
  void frame(u32 capture = 0) {
    if (capture != 0) io.write(Display::kCaptureControl, 4, capture);
    for (unsigned line = 0; line < 263; ++line) {
      display.line_begins(line);
      if (line < 192) display.line_done(line);
      if (line == 192) {
        display.vertical_blank();
        geometry.vertical_blank();
      }
    }
    Hardware3D& h = hardware();
    scene = unseen(renderer.scene());
    const auto sides = [](const std::vector<u32>& s) { return s.empty() ? nullptr : &s; };
    if (display.frame_capture() != 0)
      REQUIRE(h.capture(scene, display.capture_recipe(), display.capture_source(), display.frame_capture(), scale,
                        display.kept_numbers(), sides(display.capture_sides())));
    show(display.frame_fill(1).capture);
  }
  // The bottom screen, with the capture numbered `number` put in.
  void show(std::uint64_t number) {
    const Display::ScreenFill& fill = display.frame_fill(1);
    Hardware3D::Picture picture;
    picture.pixels = &display.bottom_screen();
    if (!display.screen_sides(1).empty()) picture.sides = &display.screen_sides(1);
    picture.scroll_3d = &fill.scroll_3d;
    bool failed = false;
    REQUIRE(hardware().draw(1, picture, fill.fill == Display::Fill::kScene ? &scene : nullptr, number, &fill.lines,
                            fill.brightness, scale, failed) != nullptr);
    REQUIRE(hardware().read_screen(1, pixels));
  }
};

// The colours of the parts of `p` that are between dark and light.
bool between_colours(u32 p) {
  for (unsigned shift = 0; shift < 24; shift += 8)
    if (((p >> shift) & 255) > 24 && ((p >> shift) & 255) < 220) return true;
  return false;
}
int count_between(const std::vector<u32>& pixels) {
  return static_cast<int>(std::count_if(pixels.begin(), pixels.end(), between_colours));
}
// The largest difference of a part between two pictures.
int most_apart(const std::vector<u32>& a, const std::vector<u32>& b) {
  REQUIRE(a.size() == b.size() && !a.empty());
  int most = 0;
  for (std::size_t i = 0; i < a.size(); ++i)
    for (unsigned shift = 0; shift < 24; shift += 8)
      most = std::max(most, std::abs(static_cast<int>((a[i] >> shift) & 255) - static_cast<int>((b[i] >> shift) & 255)));
  return most;
}

constexpr u32 kIntoBankD = bd::nds::Display::kCaptureOn | 3u << 20 | kBankD << 16;
constexpr u32 kTrail = kIntoBankD | 2u << 29 | 7u << 8 | 9u;  // 9 sixteenths of the new, 7 of the last.

struct AntiAliased {
  explicit AntiAliased(int samples) { hardware().set_anti_aliasing(samples); }
  ~AntiAliased() { hardware().set_anti_aliasing(1); }
};

}  // namespace

// Above 1x the edges of a battle's 3D are as fine through the trail's
// captures as on a screen that shows the scene itself, and MSAA smooths them
// as much: over the 2D and over other polygons, at 2x and 4x.
TEST(hardware_msaa_smooths_a_battle_shown_through_its_captures) {
  for (const bd::nds::WideAspect aspect : {bd::nds::kNotWide, bd::nds::kWide16x9})
    for (const int scale : {2, 4})
      for (const int samples : {1, 4}) {
        if (aspect.wide() && scale == 4) continue;
        const AntiAliased msaa(samples);
        if (hardware().msaa_samples() != samples && samples != 1) SKIP("the graphics device has no MSAA of 4 points");
        // The scene itself (display mode 1).
        Battle direct(scale, aspect);
        direct.io.write(0x04000000, 4, 1u << 16 | kEngine);
        direct.send_scene();
        direct.frame();
        direct.frame();
        REQUIRE(direct.display.frame_fill(1).fill == bd::nds::Display::Fill::kScene);
        // The battle: a capture every second frame, until the trail of the
        // first (video memory was black) is gone.
        Battle battle(scale, aspect);
        battle.io.write(0x04000000, 4, 2u << 16 | kBankD << 18 | kEngine);
        for (int i = 0; i < 24; ++i) {
          battle.send_scene();
          battle.frame(kTrail);
          battle.frame();
        }
        REQUIRE(battle.display.frame_fill(1).fill == bd::nds::Display::Fill::kCapture);
        const int in_direct = count_between(direct.pixels), in_battle = count_between(battle.pixels);
        const int apart = most_apart(direct.pixels, battle.pixels);
        std::printf("    %dx%s, %d point%s: %d pixels between the colours, %d in the scene itself; at most %d of 255 apart\n",
                    scale, aspect.wide() ? " wide" : "", samples, samples == 1 ? "" : "s", in_battle, in_direct, apart);
        // The trail is darker by the DS's loss in its rounding (kBlendLoss
        // over 9 sixteenths: 7 of 255).
        CHECK(apart <= 9);
        if (samples == 1) {
          CHECK(in_battle == 0 && in_direct == 0);
        } else {
          CHECK(in_direct > 200 * scale && std::abs(in_battle - in_direct) < in_direct / 20);
        }
      }
}

// Two more ways the 3D gets to the screen in and around battles: captured
// alone (DISPCAPCNT's bit 24), without the 2D, and under a layer that fades
// into it (kMark3DBelow, as the battle's end). At the edge of a model MSAA
// covers in part, both are as smooth as the 3D put in whole over black.
TEST(hardware_msaa_smooths_the_3d_captured_alone_and_under_a_fading_layer) {
  using bd::nds::DisplayEngine;
  const AntiAliased msaa(4);
  if (hardware().msaa_samples() != 4) SKIP("the graphics device has no MSAA of 4 points");
  constexpr std::size_t kScreen = static_cast<std::size_t>(kWidth) * kHeight;
  const std::vector<u32> over_black(kScreen, DisplayEngine::kMark3D);
  // A black layer of no weight, the 3D below it at 16 sixteenths.
  const std::vector<u32> faded(kScreen, DisplayEngine::kMark3DBelow | 16u << DisplayEngine::kMarkBelowWeightShift);
  bd::nds::CaptureLines lines;
  for (int y = 0; y < kHeight; ++y) {
    lines.lines[static_cast<std::size_t>(y)].on = true;
    lines.lines[static_cast<std::size_t>(y)].y0 = y * 256;
  }
  const std::vector<u32> shows_capture(kScreen, DisplayEngine::kCapturedBelow);
  Hardware3D& h = hardware();
  std::uint64_t capture = 900;
  for (const int scale : {2, 4}) {
    h.forget_captures();
    Frame f;
    f.polygon({Frame::vertex(20, 20, 63, 0x100), Frame::vertex(20, 170, 63, 0x100), Frame::vertex(220, 170, 63, 0x100)},
              kOpaque | number(1));
    const bd::nds::HardwareScene scene = unseen(f.r.build_scene(f.frame, f.video));
    const auto drawn = [&](const std::vector<u32>& screen, const bd::nds::HardwareScene* put, std::uint64_t shown) {
      bool failed = false;
      REQUIRE(h.draw(0, screen, put, shown, shown != 0 ? &lines : nullptr, 0, scale, failed) != nullptr && !failed);
      std::vector<u32> pixels;
      REQUIRE(h.read_screen(0, pixels));
      return pixels;
    };
    const std::vector<u32> whole = drawn(over_black, &scene, 0);
    const std::vector<u32> under = drawn(faded, &scene, 0);
    ++capture;
    bd::nds::CaptureRecipe recipe;
    recipe.only_3d = true;
    REQUIRE(h.capture(scene, recipe, over_black, capture, scale, {capture, 0, 0, 0}));
    const std::vector<u32> alone = drawn(shows_capture, nullptr, capture);
    std::printf("    %dx: %d pixels between the colours; captured alone %d, under a layer %d\n", scale, count_between(whole),
                count_between(alone), count_between(under));
    CHECK(count_between(whole) > 100 * scale);
    CHECK(most_apart(whole, alone) <= 1);
    CHECK(most_apart(whole, under) <= 1);
  }
}
