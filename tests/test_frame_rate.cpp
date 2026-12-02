// Frame rate (Settings, Graphics): the display's scenes between two of the
// game's (Display::scene_between), its brightness by time, and that with
// Original nothing changes.
#include <array>
#include <cmath>
#include <cstdlib>
#include <cstdint>
#include <vector>

#include "nds/arm9_io.h"
#include "nds/display.h"
#include "nds/geometry_engine.h"
#include "nds/interrupts.h"
#include "nds/polygon_renderer.h"
#include "nds/video_memory.h"
#include "test.h"

namespace {

using bd::nds::Display;
using bd::nds::DisplayEngine;
using bd::nds::GeometryEngine;
using bd::nds::HardwareScene;
using bd::nds::PolygonRenderer;
using bd::nds::VideoMemory;
using u32 = std::uint32_t;

struct Fixture {
  bd::nds::Arm9Io io;
  bd::nds::Interrupts irq;
  VideoMemory video;
  std::array<std::uint8_t, 0x800> palette{}, sprites{};
  GeometryEngine geometry{irq};
  PolygonRenderer renderer;
  Display display{video, palette.data(), sprites.data(), geometry, renderer};

  explicit Fixture(bool blending) {
    display.attach(io);
    renderer.attach(io);
    geometry.attach(io);
    io.write(PolygonRenderer::kClearDepth, 2, 0x7FFF);
    display.set_hardware_3d(true);
    // The main engine (on the bottom screen) shows the 3D as background 0.
    io.write(0x04000000, 4, 1u << 16 | DisplayEngine::kBackground0Is3D | 1u << 8);
    geometry.set_recording(blending);
    display.set_blending(blending);
  }
  void frame() {
    for (unsigned line = 0; line < 263; ++line) {
      display.line_begins(line);
      if (line < 192) display.line_done(line);
      if (line == 192) {
        display.vertical_blank();
        geometry.vertical_blank();
      }
    }
  }
  // A small red triangle moved `across` (in 4096ths) to the right, and "swap
  // buffers".
  void send_triangle(u32 across) {
    io.write(0x04000440, 4, 1);  // The position matrix.
    io.write(0x04000454, 4, 0);  // Identity.
    io.write(0x04000470, 4, across);
    io.write(0x04000470, 4, 0);
    io.write(0x04000470, 4, 0);
    io.write(0x040004A4, 4, 0x001F00C0);
    io.write(0x04000500, 4, 0);
    io.write(0x04000480, 4, 0x001F);
    // A quarter of the screen across: moved, it stays in the view.
    io.write(0x04000490, 4, 0x3F0u | 0x010u << 10);
    io.write(0x04000490, 4, 0x3F0u | 0x3F0u << 10);
    io.write(0x04000490, 4, 0x010u | 0x3F0u << 10);
    io.write(0x04000540, 4, 0);
  }
};

}  // namespace

TEST(frame_rate_original_leaves_the_game_s_pictures_as_they_were) {
  // The same frames with blending off (Original) and on: the screens, what
  // is put in them and the game's scenes are the same, pixel for pixel.
  Fixture original(false), blending(true);
  for (int f = 0; f < 6; ++f) {
    original.send_triangle(static_cast<u32>(f * 512));
    blending.send_triangle(static_cast<u32>(f * 512));
    original.frame();
    blending.frame();
    CHECK(original.display.bottom_screen() == blending.display.bottom_screen());
    CHECK(original.display.top_screen() == blending.display.top_screen());
    CHECK(original.display.frame_fill(1).fill == blending.display.frame_fill(1).fill);
    const HardwareScene& a = original.renderer.scene();
    const HardwareScene& b = blending.renderer.scene();
    CHECK(a.serial == b.serial && a.vertices.size() == b.vertices.size());
    for (std::size_t i = 0; i < a.vertices.size() && i < b.vertices.size(); ++i)
      for (int k = 0; k < 4; ++k) CHECK(a.vertices[i].position[k] == b.vertices[i].position[k]);
  }
  // Original makes no scene between.
  CHECK(original.display.scene_between(0.5) == nullptr);
  CHECK(original.geometry.recorded() == nullptr);
}

TEST(frame_rate_scenes_between_two_of_the_game_s) {
  Fixture f(true);
  f.send_triangle(0);
  f.frame();
  f.send_triangle(0);
  f.frame();  // The first scene: the triangle where it was.
  f.send_triangle(1024);
  f.frame();
  f.frame();  // The second: moved right by one.
  CHECK(f.display.scene_between(0.0) != nullptr);
  const HardwareScene& game = f.renderer.scene();
  const std::uint64_t serial = game.serial;
  const std::vector<HardwareScene::Vertex> newest = game.vertices;
  // Half way: the triangle half way.
  const HardwareScene* half = f.display.scene_between(0.5);
  REQUIRE(half != nullptr && half != &game);
  REQUIRE(half->vertices.size() == newest.size());
  // The game's scene is left as it was.
  CHECK(game.serial == serial && game.vertices.size() == newest.size() && half->serial != serial);
  const std::vector<HardwareScene::Vertex> middle = half->vertices;
  const HardwareScene* start = f.display.scene_between(0.0);
  REQUIRE(start != nullptr);
  for (std::size_t i = 0; i < newest.size(); ++i) {
    const float x0 = start->vertices[i].position[0], x = middle[i].position[0], x1 = newest[i].position[0];
    CHECK(x0 < x && x < x1);
    CHECK(std::abs((x0 + x1) / 2 - x) < 0.01f);
    CHECK(middle[i].position[1] == newest[i].position[1]);
  }
  CHECK(f.display.between_stats().blended == 1 && !f.display.between_stats().camera_cut);
  // At the newest scene's own time: the game's, as it is.
  CHECK(f.display.scene_between(1.0) == nullptr);
  // A frame without a new scene: one scene's time has gone by.
  f.frame();
  CHECK(f.display.scene_between(0.0) == nullptr);
}

TEST(frame_rate_no_scene_between_across_a_cut_or_a_long_gap) {
  Fixture f(true);
  f.send_triangle(0);
  f.frame();
  f.send_triangle(0);
  f.frame();
  // The triangle jumps by more than half the screen: drawn where it is now.
  f.send_triangle(4096 * 3);
  f.frame();
  f.frame();
  CHECK(f.display.scene_between(0.5) == nullptr);
  CHECK(f.display.between_stats().camera_cut);
  // Scenes further apart than kMostSceneGap frames are not blended.
  for (std::uint64_t i = 0; i <= Display::kMostSceneGap; ++i) f.frame();
  f.send_triangle(4096 * 3 + 256);
  f.frame();
  f.frame();
  CHECK(f.display.scene_between(0.0) == nullptr);
}

TEST(frame_rate_brightness_by_time) {
  Fixture f(true);
  // The main engine's master brightness (on the bottom screen): towards
  // black, 4, then 8 two frames later.
  f.send_triangle(0);
  f.io.write(0x0400006C, 2, 2u << 14 | 4);
  f.frame();  // No 3D on the screen yet.
  f.frame();
  f.frame();
  f.io.write(0x0400006C, 2, 2u << 14 | 8);
  f.frame();
  // From 4 to 8 over the two frames after the change.
  Display::Brightness b = f.display.brightness_between(0.0);
  CHECK(b.direction == 2 && b.amount == 4.0f);
  b = f.display.brightness_between(1.0);
  CHECK(b.amount == 6.0f);
  f.frame();
  b = f.display.brightness_between(1.0);
  CHECK(b.amount == 8.0f);
  // Back to none: it goes from 8 to nothing the same way.
  f.io.write(0x0400006C, 2, 0);
  f.frame();
  b = f.display.brightness_between(1.0);
  CHECK(b.direction == 2 && b.amount == 4.0f);
  // Original: the register as it is.
  Fixture o(false);
  o.send_triangle(0);
  o.io.write(0x0400006C, 2, 2u << 14 | 4);
  o.frame();
  o.io.write(0x0400006C, 2, 2u << 14 | 8);
  o.frame();
  CHECK(o.display.brightness_between(0.0).amount == 8.0f);
}
