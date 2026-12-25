// The title screen (nds/title_logo.h): the check that the title is shown,
// the logo found in a scene and where it goes on the touch screen, and
// both screens wide (gfx::lay_out) with touches on the wide touch screen.
// No game data: every scene here is made by hand.

#include <cmath>
#include <cstdint>
#include <memory>
#include <vector>

#include "gfx/screen_layout.h"
#include "nds/hardware_scene.h"
#include "nds/title_logo.h"
#include "nds/wide_aspect.h"
#include "test.h"

namespace {

using bd::nds::HardwareScene;
using bd::nds::LogoPlace;
using bd::nds::TitleCheck;
using bd::nds::TitleLogo;
using u32 = std::uint32_t;

// A rectangle x0..x1, y0..y1 (DS pixels) as two triangles, with texels
// s0..s1, t0..t1 of texture `texture`; flat (no perspective) or with w = 50.
void rectangle(HardwareScene& scene, double x0, double y0, double x1, double y1, float s0, float t0, float s1,
               float t1, u32 texture, u32 number, bool flat, HardwareScene::Kind kind, std::uint8_t alpha = 255) {
  const float w = flat ? 1.0f : 50.0f;
  const auto corner = [&](double x, double y, float s, float t) {
    HardwareScene::Vertex v;
    v.position[0] = static_cast<float>((x / 128.0 - 1.0) * w);
    v.position[1] = static_cast<float>((1.0 - y / 96.0) * w);
    v.position[2] = 0;
    v.position[3] = w;
    v.texel[0] = s;
    v.texel[1] = t;
    v.colour[0] = v.colour[1] = v.colour[2] = 255;
    v.colour[3] = alpha;
    v.info[0] = texture;
    v.info[2] = HardwareScene::kTextured | (flat ? HardwareScene::kFlat : 0u);
    v.info[3] = number;
    return v;
  };
  const u32 first = static_cast<u32>(scene.vertices.size());
  scene.vertices.push_back(corner(x0, y0, s0, t0));
  scene.vertices.push_back(corner(x1, y0, s1, t0));
  scene.vertices.push_back(corner(x1, y1, s1, t1));
  scene.vertices.push_back(corner(x0, y0, s0, t0));
  scene.vertices.push_back(corner(x1, y1, s1, t1));
  scene.vertices.push_back(corner(x0, y1, s0, t1));
  HardwareScene::Run run;
  run.first = first;
  run.count = 6;
  run.kind = kind;
  run.number = static_cast<std::uint8_t>(number);
  scene.runs.push_back(run);
}

// A texture `w` by `h`, clear but for a box x0..x1, y0..y1 of `colour`.
u32 texture(HardwareScene& scene, int w, int h, int x0, int y0, int x1, int y1, u32 colour) {
  auto pixels = std::make_shared<std::vector<u32>>(static_cast<std::size_t>(w) * h, 0u);
  for (int y = y0; y < y1; ++y)
    for (int x = x0; x < x1; ++x) (*pixels)[static_cast<std::size_t>(y) * w + x] = colour;
  HardwareScene::Texture t;
  t.key = scene.textures.size() + 1;
  t.width = w;
  t.height = h;
  t.pixels = pixels;
  scene.textures.push_back(t);
  return static_cast<u32>(scene.textures.size() - 1);
}

// A top screen as the title's: a sky with perspective over the whole
// screen, then the logo (an opaque box at 40..200, 50..120 of the screen,
// from texture rows 32 on) and its shadow (half dark, around it, drawn
// after it and not over it).
HardwareScene title_top() {
  HardwareScene scene;
  const u32 sky = texture(scene, 256, 256, 0, 0, 256, 256, 0xFFFF8040);
  rectangle(scene, 0, 0, 256, 192, 0, 0, 256, 192, sky, 0, false, HardwareScene::Kind::Opaque);
  const u32 logo = texture(scene, 256, 256, 40, 82, 200, 152, 0xFF20C0E0);
  rectangle(scene, 0, 0, 256, 192, 0, 32, 256, 224, logo, 61, true, HardwareScene::Kind::Translucent);
  const u32 shadow = texture(scene, 256, 256, 30, 72, 210, 162, 0x80000000);
  rectangle(scene, 0, 0, 256, 192, 0, 32, 256, 224, shadow, 62, true, HardwareScene::Kind::Translucent);
  return scene;
}

u32 at(const TitleLogo& logo, int x, int y) { return logo.pixels[static_cast<std::size_t>(y) * TitleLogo::kWidth + x]; }

}  // namespace

TEST(title_logo_is_found_in_the_top_screens_scene) {
  const HardwareScene scene = title_top();
  TitleLogo logo;
  REQUIRE(bd::nds::find_title_logo(scene, logo));
  // The box of the logo and its shadow, on the screen.
  CHECK(logo.x0 == 30 && logo.y0 == 40 && logo.x1 == 210 && logo.y1 == 130);
  // The logo, opaque; the shadow not over it; the shadow alone at half,
  // its colour multiplied by its alpha (black); nothing outside.
  CHECK(at(logo, 100, 80) == 0xFF20C0E0);
  CHECK(at(logo, 35, 45) == 0x80000000);
  CHECK(at(logo, 10, 10) == 0);
  CHECK(at(logo, 220, 140) == 0);
}

TEST(title_logo_is_not_found_in_other_scenes) {
  TitleLogo logo;
  // No sky with perspective before it (a menu: flat polygons only).
  HardwareScene menu;
  const u32 box = texture(menu, 256, 256, 0, 0, 256, 256, 0xFF808080);
  rectangle(menu, 0, 0, 256, 192, 0, 0, 256, 192, box, 1, true, HardwareScene::Kind::Opaque);
  CHECK(!bd::nds::find_title_logo(menu, logo));
  // Flat polygons smaller than the screen (the touch screen's text).
  HardwareScene land;
  const u32 ground = texture(land, 256, 256, 0, 0, 256, 256, 0xFF206020);
  rectangle(land, 0, 0, 256, 192, 0, 0, 256, 192, ground, 0, false, HardwareScene::Kind::Opaque);
  const u32 text = texture(land, 128, 32, 0, 0, 128, 32, 0xFFFFFFFF);
  rectangle(land, 64, 123, 192, 155, 0, 0, 128, 32, text, 62, true, HardwareScene::Kind::Translucent);
  CHECK(!bd::nds::find_title_logo(land, logo));
  // Where the touch screen's own text begins.
  CHECK(bd::nds::text_top(land) == 123);
  CHECK(bd::nds::text_top(HardwareScene{}) == TitleLogo::kHeight);
}

TEST(title_logo_is_placed_above_the_touch_screens_text) {
  TitleLogo logo;
  logo.pixels.assign(static_cast<std::size_t>(TitleLogo::kWidth) * TitleLogo::kHeight, 0);
  // 180 by 90, as the logo with its shadow.
  logo.x0 = 30;
  logo.y0 = 40;
  logo.x1 = 210;
  logo.y1 = 130;
  // Text from line 123: 115 lines for it between the margins; at its size,
  // in the middle across and in the middle of those lines down.
  LogoPlace place = bd::nds::place_title_logo(logo, 123);
  CHECK(place.scale == 1.0);
  CHECK(place.x == 38 && place.y == 16);
  CHECK(place.y + (logo.y1 - logo.y0) * place.scale <= 123 - LogoPlace::kMargin);
  // Text higher up: smaller, so that it stays above the text.
  place = bd::nds::place_title_logo(logo, 53);
  CHECK(std::abs(place.scale - 0.5) < 1e-9);
  CHECK(place.y == LogoPlace::kMargin);
  CHECK(std::abs(place.x - (256 - 90) / 2.0) < 1e-9);
  CHECK(place.y + (logo.y1 - logo.y0) * place.scale <= 53 - LogoPlace::kMargin + 1e-9);
  // No text: in the middle of the screen.
  place = bd::nds::place_title_logo(logo, TitleLogo::kHeight);
  CHECK(place.scale == 1.0 && place.y == 51);
  // No room at all: not shown.
  CHECK(bd::nds::place_title_logo(logo, 6).scale == 0);
}

TEST(title_check_needs_the_3d_in_turn_and_the_logo_on_the_top_screen) {
  // The title: the main engine on the other screen each frame; the scenes
  // with the logo (captures 1, 3, 5...) shown on the top screen from the
  // frame after; the touch screen's (2, 4...) on the touch screen.
  TitleCheck title;
  std::uint64_t capture = 0;
  int frames = 0;
  for (; frames < TitleCheck::kTurns + 2; ++frames) {
    ++capture;
    const bool logo = capture % 2 == 1;
    // The top screen shows the last logo scene's capture.
    const std::uint64_t top = capture <= 1 ? 0 : (capture % 2 == 0 ? capture - 1 : capture - 2);
    title.frame(frames % 2, capture, logo, top);
  }
  CHECK(title.turning());
  CHECK(title.title());
  // The main engine stays on one screen (the field, the file select): no
  // longer, at once.
  capture += 2;
  title.frame(1, capture - 1, false, capture - 3);
  title.frame(1, capture, false, capture - 2);
  CHECK(!title.turning() && !title.title());

  // The 3D in turn, but no logo in a scene the top screen shows: not the
  // title (both screens wide, no logo).
  TitleCheck other;
  capture = 0;
  for (int f = 0; f < TitleCheck::kTurns + 4; ++f) {
    ++capture;
    other.frame(f % 2, capture, false, capture - 1);
  }
  CHECK(other.turning() && !other.title());

  // A scene with the logo whose capture the top screen never shows (it is
  // the touch screen's): not the title.
  TitleCheck below;
  capture = 0;
  for (int f = 0; f < TitleCheck::kTurns + 4; ++f) {
    ++capture;
    below.frame(f % 2, capture, true, 0);
  }
  CHECK(!below.title());

  // Too few frames in turn: not yet.
  TitleCheck early;
  for (int f = 0; f < TitleCheck::kTurns - 1; ++f) early.frame(f % 2, f + 1, true, f);
  CHECK(!early.title());
}

TEST(title_logo_stays_while_the_text_blinks) {
  using bd::nds::SteadyTextTop;
  constexpr int kNone = 170;  // Without the text: the line below it.
  SteadyTextTop top;
  CHECK(top.scene(130) == 130);
  // The text away for 3 scenes of every 32, as on the title: no change.
  for (int round = 0; round < 4; ++round)
    for (int n = 0; n < 32; ++n) CHECK(top.scene(n < 3 ? kNone : 130) == 130);
  // Higher text (a menu) counts at once.
  CHECK(top.scene(90) == 90);
  // Gone for good: after kHold scenes, the highest of those since.
  for (int n = 1; n < SteadyTextTop::kHold; ++n) CHECK(top.scene(n == 4 ? 130 : kNone) == 90);
  CHECK(top.scene(kNone) == 130);
  top.reset();
  CHECK(top.scene(kNone) == kNone);
}

TEST(layout_makes_both_screens_wide_with_touches_in_the_middle) {
  using namespace bd::gfx;
  // Both wide (the layout can; the game shows only the touch screen wide),
  // stacked, at 3 times: 1026 by 1152, each 1026 by 576.
  LayoutOptions options;
  options.wide_screen = 2;
  options.wide_width = bd::nds::kWide16x9.ds_width();
  CHECK(window_size(3, options).x == 1026 && window_size(3, options).y == 1152);
  const ScreenLayout stacked = lay_out(1026, 1152, options);
  CHECK(stacked.scale == 3 && stacked.top_wide && stacked.bottom_wide);
  CHECK(stacked.top.x == 0 && stacked.top.y == 0 && stacked.top.w == 1026 && stacked.top.h == 576);
  CHECK(stacked.bottom.x == 0 && stacked.bottom.y == 576 && stacked.bottom.w == 1026 && stacked.bottom.h == 576);
  // Touches: the DS's 256 columns are the middle 768 pixels of the touch
  // screen's 1026; the sides are not the DS's.
  CHECK(!touch_point(stacked, 128.9, 600).has_value());
  const auto first = touch_point(stacked, 129, 576);
  CHECK(first.has_value() && first->x == 0 && first->y == 0);
  const auto middle = touch_point(stacked, 513, 576 + 288);
  CHECK(middle.has_value() && middle->x == 128 && middle->y == 96);
  const auto last = touch_point(stacked, 896.9, 1151.9);
  CHECK(last.has_value() && last->x == 255 && last->y == 191);
  CHECK(!touch_point(stacked, 897, 600).has_value());
  // Nothing on the top screen is a touch.
  CHECK(!touch_point(stacked, 512, 300).has_value());
  // At 4x, both 1368 across; the window as for one wide screen.
  options.wide_screen = 1;
  const Point one_wide = window_size(4, options);
  options.wide_screen = 2;
  CHECK(window_size(4, options).x == one_wide.x && window_size(4, options).y == one_wide.y);
  CHECK(lay_out(1368, 1536, options).scale == 4);
  // Side by side: both wide next to each other.
  options.arrangement = Arrangement::SideBySide;
  CHECK(window_size(3, options).x == 2052 && window_size(3, options).y == 576);
  // The touch screen alone, wide, with the touches in its middle.
  options.arrangement = Arrangement::BottomOnly;
  const ScreenLayout alone = lay_out(1026, 576, options);
  CHECK(alone.bottom_wide && !alone.top_wide && alone.bottom.w == 1026 && alone.bottom.h == 576);
  const auto touch = touch_point(alone, 513, 288);
  CHECK(touch.has_value() && touch->x == 128 && touch->y == 96);
  CHECK(!touch_point(alone, 100, 288).has_value());
  // 16:10: both 308 DS pixels across, stacked at 4 times: 1232, the DS's
  // 1024 pixels in the middle of each.
  options.arrangement = Arrangement::Stacked;
  options.wide_width = bd::nds::kWide16x10.ds_width();
  CHECK(window_size(4, options).x == 1232 && window_size(4, options).y == 1536);
  const ScreenLayout narrower = lay_out(1232, 1536, options);
  CHECK(narrower.scale == 4 && narrower.top_wide && narrower.bottom_wide);
  const double left = narrower.bottom.x + (narrower.bottom.w - 1024) / 2;
  CHECK(left == 104);
  const auto first16x10 = touch_point(narrower, left + 0.1, 768.1);
  CHECK(first16x10.has_value() && first16x10->x == 0 && first16x10->y == 0);
  CHECK(!touch_point(narrower, left - 0.1, 800).has_value());
  const auto last16x10 = touch_point(narrower, left + 1023.9, 1535.9);
  CHECK(last16x10.has_value() && last16x10->x == 255);
}
