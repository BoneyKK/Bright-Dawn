// The widescreen HUD (nds::WideHud): elements found by what they are on a
// handmade screen, moved or made longer in the 3D and the 2D, left as they
// are when they cannot be matched; touches on moved elements mapped back.
// No game data: every frame here is made by hand.

#include <array>
#include <cmath>
#include <cstdint>
#include <vector>

#include "gfx/screen_layout.h"
#include "nds/geometry_engine.h"
#include "nds/wide_aspect.h"
#include "nds/wide_hud.h"
#include "test.h"

namespace {

using bd::nds::GeometryEngine;
using bd::nds::HudPlan;
using bd::nds::WideHud;
using u32 = std::uint32_t;
using Frame = GeometryEngine::Frame;
using Polygon = GeometryEngine::Polygon;
using Vertex = GeometryEngine::Vertex;

constexpr int kShift = 43;  // A side at 1x.

// A flat rectangle x0..x1, y0..y1 with texture coordinates s0..s1 across
// (sixteenths of a texel) and `texture` as its texture word.
void rectangle(Frame& f, float x0, float y0, float x1, float y1, int s0, int s1, u32 texture) {
  Polygon p;
  p.first = static_cast<std::uint16_t>(f.vertices.size());
  p.size = 4;
  p.flat = true;
  p.texture = texture;
  const float xs[4] = {x0, x1, x1, x0}, ys[4] = {y0, y0, y1, y1};
  const int ss[4] = {s0, s1, s1, s0}, ts[4] = {0, 0, 128, 128};
  for (int k = 0; k < 4; ++k) {
    Vertex v;
    v.fine_x = static_cast<std::int32_t>(std::lround(xs[k] * 16));
    v.fine_y = static_cast<std::int32_t>(std::lround(ys[k] * 16));
    v.x = v.fine_x / 16;
    v.y = v.fine_y / 16;
    v.w = 0x1000;
    v.s = static_cast<std::int16_t>(ss[k]);
    v.t = static_cast<std::int16_t>(ts[k]);
    f.vertices.push_back(v);
  }
  f.polygons.push_back(p);
}

float left_of(const Frame& f, std::size_t i) {
  float x = 1e9f;
  for (unsigned k = 0; k < f.polygons[i].size; ++k) x = std::min(x, f.vertices[f.polygons[i].first + k].fine_x / 16.0f);
  return x;
}
float right_of(const Frame& f, std::size_t i) {
  float x = -1e9f;
  for (unsigned k = 0; k < f.polygons[i].size; ++k) x = std::max(x, f.vertices[f.polygons[i].first + k].fine_x / 16.0f);
  return x;
}
// Texture s at the polygon's corner with the least (or most) x.
int s_at(const Frame& f, std::size_t i, bool right) {
  const float x = right ? right_of(f, i) : left_of(f, i);
  for (unsigned k = 0; k < f.polygons[i].size; ++k) {
    const Vertex& v = f.vertices[f.polygons[i].first + k];
    if (v.fine_x / 16.0f == x) return v.s;
  }
  return -99999;
}

constexpr u32 kFrameTexture = 0x31c00280, kButtonTexture = 0x31230c00;

// The help bar of a menu: its left end 0..8, middle 8..224, right end
// 224..232, and the B button beside it, 232..256, at the bottom.
Frame help_bar() {
  Frame f;
  rectangle(f, 0, 168, 8, 192, 0, 128, kFrameTexture);
  rectangle(f, 8, 168, 224, 192, 128, 256, kFrameTexture);
  rectangle(f, 224, 168, 232, 192, 256, 384, kFrameTexture);
  rectangle(f, 232, 160, 256, 192, 0, 384, kButtonTexture);
  return f;
}

bool same_frames(const Frame& a, const Frame& b) {
  if (a.polygons.size() != b.polygons.size()) return false;
  for (std::size_t i = 0; i < a.polygons.size(); ++i) {
    const Polygon& p = a.polygons[i];
    const Polygon& q = b.polygons[i];
    if (p.size != q.size || p.texture != q.texture || p.flat != q.flat) return false;
    for (unsigned k = 0; k < p.size; ++k)
      if (!(a.vertices[p.first + k] == b.vertices[q.first + k])) return false;
  }
  return true;
}

}  // namespace

// The help bar is made longer: its left end goes to the wide screen's left
// edge, its right end and the B button to the right side, and its middle
// goes on between with its texture at the same rate (not stretched). At
// 16:9 and at 16:10.
TEST(wide_hud_extends_a_bar_with_its_ends_at_the_new_ends) {
  // At 16:9 a side is 43 DS pixels at 1x, at 16:10 26.
  for (const int shift : {bd::nds::kWide16x9.side_columns(1), bd::nds::kWide16x10.side_columns(1)}) {
    const Frame in = help_bar();
    WideHud hud;
    hud.set_shift(shift);
    Frame out;
    hud.apply_3d(in, out);
    REQUIRE(out.polygons.size() == 4);
    CHECK(left_of(out, 0) == -shift && right_of(out, 0) == 8 - shift);
    CHECK(s_at(out, 0, false) == 0 && s_at(out, 0, true) == 128);
    CHECK(left_of(out, 1) == 8 - shift && right_of(out, 1) == 224 + shift);
    const double rate_in = 128.0 / 216.0;
    const double rate_out = (s_at(out, 1, true) - s_at(out, 1, false)) / (right_of(out, 1) - left_of(out, 1));
    CHECK(std::abs(rate_out - rate_in) < 0.01);
    CHECK(left_of(out, 2) == 224 + shift && right_of(out, 2) == 232 + shift);
    CHECK(s_at(out, 2, false) == 256 && s_at(out, 2, true) == 384);
    CHECK(left_of(out, 3) == 232 + shift && right_of(out, 3) == 256 + shift);
    // The help text with it: all that is on the bar to the left (a long one
    // reaches into the right end), what is past the bar to the right.
    WideHud::Screen2D screen;
    screen.text_layer = 1;
    const HudPlan& plan = hud.plan_2d(screen);
    CHECK(plan.source_x(1, 180, 10 - shift) == 10);
    CHECK(plan.source_x(1, 180, 230 - shift) == 230);
    CHECK(plan.source_x(1, 180, 234 + shift) == 234);
    CHECK(plan.source_x(1, 180, 10) == 10 + shift);
    CHECK(plan.source_x(1, 100, 10) == 10);
    // A touch on the B button goes to it.
    CHECK(plan.touch_x(240 + shift, 180) == 240);
  }
}

// The status screen's details (the menu's Status, then a character): the
// box of the character's numbers at the top left, a frame of nine flat
// pieces 8..136 by 8..144, goes to the wide screen's left edge with its
// text and its sprites (the portrait, the djinn); the character's model
// (not flat) and what is outside the box stay where they are. At 16:9 and
// at 16:10. Its coins box is still the coins box.
TEST(wide_hud_moves_the_status_box_to_the_left_side) {
  for (const int shift : {bd::nds::kWide16x9.side_columns(1), bd::nds::kWide16x10.side_columns(1)}) {
    Frame in;
    constexpr u32 kParchment = 0x32c00c80;
    const float xs[4] = {8, 72, 72, 136}, ys[4] = {8, 48, 56, 144};
    for (int row = 0; row < 3; ++row)
      for (int column = 0; column < 3; ++column)
        rectangle(in, xs[column], ys[row], xs[column + 1], ys[row + 1], 0, 128, kParchment);
    // The model: a polygon with perspective, at the right.
    rectangle(in, 170, 40, 250, 160, 0, 128, 0x12432480);
    in.polygons.back().flat = false;
    // The band at the bottom, across the wide picture.
    rectangle(in, -50, 168, 306, 184, 0, 128, 0x20000000);
    WideHud hud;
    hud.set_shift(shift);
    Frame out;
    hud.apply_3d(in, out);
    REQUIRE(out.polygons.size() == in.polygons.size());
    for (std::size_t i = 0; i < 9; ++i) CHECK(left_of(out, i) == left_of(in, i) - shift);
    CHECK(left_of(out, 9) == 170 && right_of(out, 9) == 250);
    CHECK(left_of(out, 10) == -50 && right_of(out, 10) == 306);
    CHECK(hud.found() == "status box");
    // Its text (background 1) and its sprites with it: the portrait at
    // (16, 16), a djinni at (56, 40); a sprite outside it stays.
    std::array<std::uint8_t, 0x400> sprites{};
    for (unsigned n = 0; n < 128; ++n) sprites[n * 8 + 1] = 2;  // Off.
    const auto sprite = [&](unsigned n, int x, int y, unsigned shape, unsigned size) {
      sprites[n * 8] = static_cast<std::uint8_t>(y);
      sprites[n * 8 + 1] = static_cast<std::uint8_t>(shape << 6);
      sprites[n * 8 + 2] = static_cast<std::uint8_t>(x);
      sprites[n * 8 + 3] = static_cast<std::uint8_t>((x >> 8 & 1) | size << 6);
    };
    sprite(0, 16, 16, 0, 2);   // 32 by 32.
    sprite(1, 56, 40, 0, 0);   // 8 by 8.
    sprite(2, 200, 170, 0, 1);  // 16 by 16: at the band.
    WideHud::Screen2D screen;
    screen.text_layer = 1;
    screen.sprites = sprites.data();
    screen.sprites_on = true;
    const HudPlan& plan = hud.plan_2d(screen);
    REQUIRE(plan.on);
    CHECK(plan.sprite_dx[0] == -shift && plan.sprite_dx[1] == -shift && plan.sprite_dx[2] == 0);
    CHECK(plan.source_x(1, 60, 20 - shift) == 20);
    CHECK(plan.source_x(1, 60, 20) == 20 + shift);
    CHECK(plan.source_x(1, 176, 20) == 20);
    // A touch on the box goes to it.
    CHECK(plan.touch_x(30 - shift, 60) == 30);
    // Not the shape of the box (narrower): not moved.
    Frame narrow;
    for (int row = 0; row < 3; ++row)
      for (int column = 0; column < 3; ++column)
        rectangle(narrow, xs[column], ys[row], column == 2 ? 120 : xs[column + 1], ys[row + 1], 0, 128, kParchment);
    hud.apply_3d(narrow, out);
    CHECK(same_frames(narrow, out));
    // A coins box in the region is the coins box, and moves as it does.
    Frame coins;
    rectangle(coins, 0, 101, 8, 135, 0, 128, kFrameTexture);
    rectangle(coins, 8, 101, 56, 135, 128, 256, kFrameTexture);
    rectangle(coins, 56, 101, 64, 135, 256, 384, kFrameTexture);
    hud.apply_3d(coins, out);
    CHECK(hud.found() == "coins");
    CHECK(left_of(out, 0) == -shift);
  }
}

// A box that cannot be matched (another polygon partly over its place, as
// while a box opens) stays where the game put it; so does its text.
TEST(wide_hud_leaves_an_element_it_cannot_match_centred) {
  Frame in;
  // The coins box: three pieces together 0..64 by 101..135.
  rectangle(in, 0, 101, 8, 135, 0, 128, kFrameTexture);
  rectangle(in, 8, 101, 56, 135, 128, 256, kFrameTexture);
  rectangle(in, 56, 101, 64, 135, 256, 384, kFrameTexture);
  WideHud hud;
  hud.set_shift(kShift);
  Frame out;
  hud.apply_3d(in, out);
  CHECK(left_of(out, 0) == -kShift);
  // Something partly over it.
  rectangle(in, 60, 90, 80, 120, 0, 128, kButtonTexture);
  hud.apply_3d(in, out);
  CHECK(same_frames(in, out));
  WideHud::Screen2D screen;
  screen.text_layer = 1;
  CHECK(!hud.plan_2d(screen).on);
  // A bar without its ends: as it is.
  Frame bar;
  rectangle(bar, 8, 168, 224, 192, 128, 256, kFrameTexture);
  hud.apply_3d(bar, out);
  CHECK(same_frames(bar, out));
  // A sprite partly in the field's corner: not moved.
  std::array<std::uint8_t, 0x400> sprites{};
  for (unsigned n = 0; n < 128; ++n) sprites[n * 8 + 1] = 2;  // Off.
  sprites[0] = 150;  // 32 by 32 at (0, 150): over the map icon's place.
  sprites[1] = 0;
  sprites[3] = 2u << 6;
  screen.sprites = sprites.data();
  screen.sprites_on = true;
  hud.apply_3d(Frame{}, out);
  CHECK(!hud.plan_2d(screen).on);
}

// Centred (no shift): the frame and the 2D are drawn as without the HUD.
TEST(wide_hud_centred_draws_as_without_it) {
  const Frame in = help_bar();
  WideHud hud;  // Shift 0: off.
  Frame out;
  hud.apply_3d(in, out);
  CHECK(same_frames(in, out));
  WideHud::Screen2D screen;
  screen.text_layer = 1;
  CHECK(!hud.plan_2d(screen).on);
  std::array<u32, HudPlan::kWords> words{};
  hud.plan().to_words(words.data());
  for (u32 w : words) CHECK(w == 0);
}

// A touch on a wide touch screen: on a moved element, the DS's place it came
// from; in the DS's columns, as without the HUD; at a side, nothing.
TEST(wide_hud_touch_on_a_moved_icon_maps_back) {
  using namespace bd::gfx;
  for (const bd::nds::WideAspect aspect : {bd::nds::kWide16x9, bd::nds::kWide16x10}) {
    LayoutOptions options;
    options.arrangement = Arrangement::BottomOnly;
    options.wide_screen = 1;
    options.wide_width = aspect.ds_width();
    const Point size = window_size(4, options);
    const ScreenLayout layout = lay_out(size.x, size.y, options);
    REQUIRE(layout.bottom_wide && layout.scale == 4);
    const Rect r = layout.bottom;
    const double wide = aspect.ds_width();
    const int shift = aspect.side_columns(4);
    // Window x of DS column `x` (from the DS screen's left edge).
    const auto window_x = [&](double x) { return r.x + (x + (wide - kScreenWidth) / 2) * r.w / wide; };
    const auto window_y = [&](double y) { return r.y + y * r.h / kScreenHeight; };
    // The map icon moved from (0, 160) to (-shift, 160).
    const std::vector<TouchMove> moves = {{-shift, 160, 32 - shift, 192, -shift}};
    const auto on_icon = touch_point(layout, window_x(-shift + 5.5), window_y(170.5), moves);
    REQUIRE(on_icon.has_value());
    CHECK(on_icon->x == 5 && on_icon->y == 170);
    for (double x : {0.5, 100.5, 255.5}) {
      const auto with = touch_point(layout, window_x(x), window_y(50.5), moves);
      const auto without = touch_point(layout, window_x(x), window_y(50.5));
      REQUIRE(with.has_value() && without.has_value());
      CHECK(with->x == without->x && with->y == without->y);
    }
    CHECK(!touch_point(layout, window_x(-20.5), window_y(50.5), moves).has_value());
    // From a script, in DS pixels.
    const auto scripted = wide_touch(-shift + 5.5, 170.5, moves);
    REQUIRE(scripted.has_value());
    CHECK(scripted->x == 5);
  }
}

// Every widened size comes from the aspect: a side in whole DS pixels (the
// exact side rounded up), the picture's width at every scale (the DS's
// columns in the middle, a side that many DS pixels at the scale), the
// screen's width, and the views of the box test and the cut (an eighth
// past the picture's). An element moved by a side from a screen edge
// reaches the picture's edge exactly, at every scale.
TEST(wide_aspect_sizes_come_from_one_value) {
  using bd::nds::kNotWide;
  using bd::nds::kWide16x10;
  using bd::nds::kWide16x9;
  CHECK(!kNotWide.wide() && kWide16x9.wide() && kWide16x10.wide());
  for (int scale = 1; scale <= 8; ++scale) {
    CHECK(kNotWide.picture_width(scale) == 256 * scale);
    // 16:9: 342 at 1x, 1368 at 4x; 16:10: 308 and 1232.
    CHECK(kWide16x9.picture_width(scale) == 342 * scale);
    CHECK(kWide16x10.picture_width(scale) == 308 * scale);
    CHECK(kWide16x9.side_columns(scale) == 43 && kWide16x10.side_columns(scale) == 26);
    for (const bd::nds::WideAspect a : {kWide16x9, kWide16x10}) {
      const int w = a.picture_width(scale);
      const double exact = 192.0 * scale * a.across / a.down;
      // At most a DS pixel wider than the exact shape (a quarter of a
      // percent), never narrower.
      CHECK(w >= exact && w < exact + 2 * scale);
      CHECK(w == (256 + 2 * a.side_columns(scale)) * scale);
    }
  }
  CHECK(kNotWide.side_columns(1) == 0);
  CHECK(kWide16x9.ds_width() == 342 && kWide16x10.ds_width() == 308 && kNotWide.ds_width() == 256);
  CHECK(kWide16x9.view_times() * 256 == 342 * kWide16x9.view_over());
  CHECK(kWide16x10.view_times() * 256 == 308 * kWide16x10.view_over());
  // The box test's view: 9/8 of the picture's.
  CHECK(kWide16x9.box_times() * 8 * kWide16x9.view_over() == kWide16x9.box_over() * 9 * kWide16x9.view_times());
  CHECK(kWide16x10.box_times() * 8 * kWide16x10.view_over() == kWide16x10.box_over() * 9 * kWide16x10.view_times());
  // Named as the settings write it.
  CHECK(kNotWide.name() == "off" && kWide16x9.name() == "16:9" && kWide16x10.name() == "16:10");
  CHECK(bd::nds::wide_aspect_named("16:10") == kWide16x10 && bd::nds::wide_aspect_named("16:9") == kWide16x9 &&
        bd::nds::wide_aspect_named("off") == kNotWide && bd::nds::wide_aspect_named("on") == kNotWide);
}

namespace {

constexpr u32 kBubbleTexture = 0x31000400;

// A speech bubble of three flat pieces (its left end, middle and right
// end), x0..x1 by y0..y1, that belongs to no element of the HUD.
void bubble(Frame& f, float x0, float y0, float x1, float y1) {
  rectangle(f, x0, y0, x0 + 8, y1, 0, 128, kBubbleTexture);
  rectangle(f, x0 + 8, y0, x1 - 8, y1, 128, 256, kBubbleTexture);
  rectangle(f, x1 - 8, y0, x1, y1, 256, 384, kBubbleTexture);
}

// Sprite `n` of the attribute memory: 16 by 16 at x, y.
void sprite(std::array<std::uint8_t, 0x400>& sprites, unsigned n, int x, int y) {
  sprites[n * 8] = static_cast<std::uint8_t>(y & 0xFF);
  sprites[n * 8 + 1] = 0;
  sprites[n * 8 + 2] = static_cast<std::uint8_t>(x & 0xFF);
  sprites[n * 8 + 3] = static_cast<std::uint8_t>(((x >> 8) & 1) | 1u << 6);
}

std::array<std::uint8_t, 0x400> no_sprites() {
  std::array<std::uint8_t, 0x400> sprites{};
  for (unsigned n = 0; n < 128; ++n) sprites[n * 8 + 1] = 2;  // Off.
  return sprites;
}

}  // namespace

// A speech bubble and its text stay where the game puts them: the 3D of
// the bubble as it is, and nothing of the text layer moved from where it
// is, while the bubble is there and for kBubbleScenes scenes after.
TEST(wide_hud_a_speech_bubble_and_its_text_stay_in_place) {
  // The party's numbers (text, top right) would go to the right side.
  WideHud::Screen2D screen;
  screen.text_layer = 1;
  screen.has_pixels = [](unsigned, int x0, int y0, int x1, int y1) {
    return x0 >= 150 && y0 >= 0 && x1 <= 256 && y1 <= 34;  // Only where the numbers are.
  };
  WideHud hud;
  hud.set_shift(kShift);
  Frame out;
  hud.apply_3d(Frame{}, out);
  REQUIRE(hud.plan_2d(screen).on);
  CHECK(hud.plan().source_x(1, 10, 200 + kShift) == 200);
  // A bubble just under them: its words could reach where they are.
  Frame in;
  bubble(in, 140, 38, 250, 90);
  hud.apply_3d(in, out);
  CHECK(same_frames(in, out));
  REQUIRE(hud.bubbles().size() == 1);
  CHECK(hud.bubbles()[0].x0 == 140 && hud.bubbles()[0].x1 == 250);
  const HudPlan& plan = hud.plan_2d(screen);
  CHECK(!plan.on);
  for (int x = 0; x < 256; x += 5)
    for (int y : {10, 40, 60, 89}) CHECK(plan.source_x(1, y, x) == x);
  CHECK(plan.touch_x(200, 10) == 200);
  // The bubble closes (the game makes a scene every second frame): kept a
  // while, then the numbers move again.
  for (unsigned k = 0; k < WideHud::kBubbleScenes; ++k) {
    hud.apply_3d(Frame{}, out);
    CHECK(!hud.plan_2d(screen).on);
  }
  hud.apply_3d(Frame{}, out);
  CHECK(hud.plan_2d(screen).on);
  // Centred (or no widescreen): nothing is found and nothing moves.
  WideHud off;
  off.apply_3d(in, out);
  CHECK(same_frames(in, out) && off.bubbles().empty() && !off.plan_2d(screen).on);
}

// A help bar under a bubble whose words reach the bar's place: the bar and
// its text are left where they are, not made longer or split.
TEST(wide_hud_a_bar_under_a_bubble_is_not_split) {
  Frame in = help_bar();
  bubble(in, 40, 120, 220, 172);
  WideHud hud;
  hud.set_shift(kShift);
  Frame out;
  hud.apply_3d(in, out);
  CHECK(hud.bubbles().size() == 1);
  CHECK(same_frames(in, out));
  WideHud::Screen2D screen;
  screen.text_layer = 1;
  const HudPlan& plan = hud.plan_2d(screen);
  for (int x = 0; x < 256; x += 3) CHECK(plan.source_x(1, 180, x) == x);
  CHECK(plan.touch_x(240, 180) == 240);
}

// The field's shortcuts move to the corners only when at least three of
// the four are there (one sprite in a corner alone is part of something
// else: the B button of the screen where the hero is named), and a corner
// near a bubble keeps its sprite.
TEST(wide_hud_shortcuts_need_three_corners_and_no_bubble_near) {
  WideHud hud;
  hud.set_shift(kShift);
  Frame out;
  WideHud::Screen2D screen;
  screen.text_layer = 1;
  screen.sprites_on = true;
  std::array<std::uint8_t, 0x400> sprites = no_sprites();
  screen.sprites = sprites.data();
  sprite(sprites, 0, 230, 4);  // In R's corner alone.
  hud.apply_3d(Frame{}, out);
  CHECK(!hud.plan_2d(screen).on);
  sprite(sprites, 1, 4, 4);     // L
  sprite(sprites, 2, 8, 168);   // Y, the map
  hud.apply_3d(Frame{}, out);
  const HudPlan& plan = hud.plan_2d(screen);
  REQUIRE(plan.on);
  CHECK(plan.sprite_dx[0] == kShift && plan.sprite_dx[1] == -kShift && plan.sprite_dx[2] == -kShift);
  // A bubble near R's corner: that one stays, the others move.
  Frame in;
  bubble(in, 120, 36, 250, 100);
  hud.apply_3d(in, out);
  const HudPlan& near = hud.plan_2d(screen);
  CHECK(near.sprite_dx[0] == 0 && near.sprite_dx[1] == -kShift && near.sprite_dx[2] == -kShift);
}

// In a menu, the command ring while it opens (its pieces not yet a ring)
// is not a bubble: the coins box beside it still goes to its corner; nor is
// a shop's box while it slides in.
TEST(wide_hud_an_opening_ring_or_box_is_not_a_bubble) {
  Frame in;
  rectangle(in, 0, 101, 8, 135, 0, 128, kFrameTexture);
  rectangle(in, 8, 101, 56, 135, 128, 256, kFrameTexture);
  rectangle(in, 56, 101, 64, 135, 256, 384, kFrameTexture);
  // The ring, half open: three pieces 44..208 by 130..155, the left one
  // just under the coins box's corner.
  bubble(in, 44, 130, 208, 155);
  WideHud hud;
  hud.set_shift(kShift);
  Frame out;
  hud.apply_3d(in, out);
  CHECK(hud.bubbles().empty());
  CHECK(left_of(out, 0) == -kShift);
  // A shop: the item's information sliding in (not yet at its place)
  // beside the price box: the price box still goes to its side.
  Frame shop;
  rectangle(shop, 192, 102, 200, 135, 0, 128, kFrameTexture);
  rectangle(shop, 200, 102, 248, 135, 128, 256, kFrameTexture);
  rectangle(shop, 248, 102, 256, 135, 256, 384, kFrameTexture);
  bubble(shop, 196, 56, 256, 104);
  hud.apply_3d(shop, out);
  CHECK(hud.bubbles().empty());
  CHECK(left_of(out, 0) == 192 + kShift);
}

namespace {

// Sprite `n`: x, y, its shape (0 square, 1 wide) and size, as the attribute
// memory holds them.
void shaped_sprite(std::array<std::uint8_t, 0x400>& sprites, unsigned n, int x, int y, unsigned shape, unsigned size) {
  sprites[n * 8] = static_cast<std::uint8_t>(y & 0xFF);
  sprites[n * 8 + 1] = static_cast<std::uint8_t>(shape << 6);
  sprites[n * 8 + 2] = static_cast<std::uint8_t>(x & 0xFF);
  sprites[n * 8 + 3] = static_cast<std::uint8_t>(((x >> 8) & 1) | size << 6);
}

}  // namespace

// The acting character's face in a battle (a sprite 32 by 32 at the top,
// left of the party's numbers) moves with the numbers to the right side;
// not where another sprite is by it, nor where the numbers stay.
TEST(wide_hud_moves_a_battle_face_with_the_party_numbers) {
  WideHud hud;
  hud.set_shift(kShift);
  Frame out;
  hud.apply_3d(Frame{}, out);
  bool numbers = true;
  WideHud::Screen2D screen;
  screen.text_layer = 1;
  // The numbers' text at the top right, nothing left of them or under them.
  screen.has_pixels = [&](unsigned layer, int x0, int y0, int, int) {
    return numbers && layer == 1 && x0 == 150 && y0 == 0;
  };
  std::array<std::uint8_t, 0x400> sprites = no_sprites();
  shaped_sprite(sprites, 1, 131, 0, 0, 2);  // 32 by 32.
  shaped_sprite(sprites, 0, 230, 161, 0, 2);  // Elsewhere (the B button).
  screen.sprites = sprites.data();
  screen.sprites_on = true;
  const HudPlan& plan = hud.plan_2d(screen);
  CHECK(plan.on && plan.sprite_dx[1] == kShift && plan.sprite_dx[0] == 0);
  CHECK(plan.source_x(1, 10, 200 + kShift) == 200);
  // Another sprite by the face: not moved.
  shaped_sprite(sprites, 2, 120, 8, 0, 0);
  CHECK(hud.plan_2d(screen).sprite_dx[1] == 0);
  // The numbers not there: not moved.
  sprites = no_sprites();
  shaped_sprite(sprites, 1, 131, 0, 0, 2);
  numbers = false;
  CHECK(hud.plan_2d(screen).sprite_dx[1] == 0);
}

// A battle's message moves to the left side with the band behind it, and
// stays there while a summon leaves the band out: until its text is gone for
// a while, or a menu's bar comes. Without a band before, such text stays.
TEST(wide_hud_keeps_a_battle_message_at_the_side_without_its_band) {
  Frame band;
  for (int line = 0; line < 3; ++line) rectangle(band, -kShift, 158.0f + line, 256 + kShift, 159.0f + line, 0, 0, 0);
  rectangle(band, -kShift, 161, 256 + kShift, 192, 0, 0, 0);
  WideHud hud;
  hud.set_shift(kShift);
  bool text = true;
  WideHud::Screen2D screen;
  screen.text_layer = 1;
  screen.has_pixels = [&](unsigned layer, int, int y0, int, int) { return text && layer == 1 && y0 >= 150; };
  Frame out;
  const auto moved = [&](const Frame& in) {
    hud.apply_3d(in, out);
    return hud.plan_2d(screen).source_x(1, 180, 10 - kShift) == 10;
  };
  CHECK(!moved(Frame{}));
  CHECK(moved(band));
  for (int n = 0; n < 400; ++n) CHECK(moved(Frame{}));
  // The text away for a moment, between two messages.
  text = false;
  for (int n = 0; n < 10; ++n) moved(Frame{});
  text = true;
  CHECK(moved(Frame{}));
  // Away for long: other text is not the message.
  text = false;
  for (int n = 0; n < 40; ++n) CHECK(!moved(Frame{}));
  text = true;
  CHECK(!moved(Frame{}));
  // A menu's bar: the message is over.
  CHECK(moved(band));
  moved(help_bar());
  CHECK(!moved(Frame{}));
}

// The help bar of a battle's commands: the B button beside it is a sprite
// that begins over the bar's top. It goes to the right side with the bar's
// end, and a touch on it reaches it; a sprite further up stays.
TEST(wide_hud_moves_a_battle_help_bars_button_with_its_end) {
  Frame in;
  rectangle(in, 0, 170, 12, 192, 0, 128, kFrameTexture);
  rectangle(in, 12, 170, 218, 192, 128, 256, kFrameTexture);
  rectangle(in, 218, 170, 230, 192, 256, 384, kFrameTexture);
  WideHud hud;
  hud.set_shift(kShift);
  Frame out;
  hud.apply_3d(in, out);
  CHECK(right_of(out, 2) == 230 + kShift);
  std::array<std::uint8_t, 0x400> sprites = no_sprites();
  shaped_sprite(sprites, 0, 230, 161, 0, 2);  // The button, 32 by 32.
  shaped_sprite(sprites, 1, 230, 120, 0, 2);
  WideHud::Screen2D screen;
  screen.text_layer = 1;
  screen.sprites = sprites.data();
  screen.sprites_on = true;
  const HudPlan& plan = hud.plan_2d(screen);
  CHECK(plan.sprite_dx[0] == kShift && plan.sprite_dx[1] == 0);
  CHECK(plan.touch_x(242 + kShift, 176) == 242);
  // The last letter of a long text, on the bar's right end: with the text.
  CHECK(plan.source_x(1, 180, 222 - kShift) == 222);
}

// A menu's page bar ("L Change Page R"): a plate without texture, an L
// button in its left half and an R button in its right half (3D pieces;
// the words between are sprites). The plate's ends go to the sides and the
// buttons with them; a touch on a moved button reaches it.
TEST(wide_hud_spreads_a_menu_page_bar_to_the_sides) {
  constexpr u32 kL = 0x30a30c80, kR = 0x30a30cc0;
  Frame f;
  rectangle(f, 64, 32, 192, 48, 0, 0, 0);
  rectangle(f, 70, 32, 102, 48, 0, 512, kL);
  rectangle(f, 166, 32, 198, 48, 0, 512, kR);
  WideHud hud;
  hud.set_shift(kShift);
  Frame out;
  hud.apply_3d(f, out);
  REQUIRE(hud.found() == "page bar");
  REQUIRE(out.polygons.size() == 3);
  CHECK(left_of(out, 0) == 64 - kShift && right_of(out, 0) == 192 + kShift);
  CHECK(left_of(out, 1) == 70 - kShift && right_of(out, 1) == 102 - kShift);
  CHECK(left_of(out, 2) == 166 + kShift && right_of(out, 2) == 198 + kShift);
  WideHud::Screen2D screen;
  const HudPlan& plan = hud.plan_2d(screen);
  CHECK(plan.touch_x(80 - kShift, 40) == 80);
  CHECK(plan.touch_x(180 + kShift, 40) == 180);
  CHECK(plan.touch_x(128, 40) == 128);

  // Something else flat in its region (a box opening over it): as it is.
  Frame more = f;
  rectangle(more, 120, 20, 140, 40, 0, 0, 0);
  hud.apply_3d(more, out);
  CHECK(hud.found().empty());
  CHECK(same_frames(out, more));
  // A button missing: as it is.
  Frame two = f;
  two.polygons.pop_back();
  hud.apply_3d(two, out);
  CHECK(hud.found().empty());
  CHECK(same_frames(out, two));
}
