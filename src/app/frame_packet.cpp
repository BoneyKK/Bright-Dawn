#include "app/frame_packet.h"

namespace bd::app {

void FramePacket::take(nds::Console& console, bool with_between) {
  nds::Display& display = console.display();
  screens[0] = display.top_screen();
  screens[1] = display.bottom_screen();
  for (int i = 0; i < 2; ++i) {
    const auto n = static_cast<std::size_t>(i);
    sides[n] = display.screen_sides(i);
    fills[n] = display.frame_fill(i);
    lines[n] = display.screen_2d(i);
  }
  video_2d = display.video_2d();
  scene = console.polygon_renderer().scene();
  capture = display.frame_capture();
  recipe = display.capture_recipe();
  capture_source = display.capture_source();
  capture_sides = display.capture_sides();
  kept = display.kept_numbers();
  power_control = display.power_control();
  main_control = display.main_engine().control();
  hud_plan = display.hud_plan();
  between = with_between;
  if (with_between) {
    between_inputs = display.between_inputs();
    hud = display.hud();
    registers = console.polygon_renderer().registers();
    video.copy_from(console.bus().video_memory());
  }
}

FrameView FrameView::of(nds::Console& console, std::uint64_t frame) {
  nds::Display& display = console.display();
  FrameView v;
  v.frame = frame;
  v.screens = {&display.top_screen(), &display.bottom_screen()};
  for (int i = 0; i < 2; ++i) {
    const auto n = static_cast<std::size_t>(i);
    v.sides[n] = &display.screen_sides(i);
    v.fills[n] = &display.frame_fill(i);
    v.lines[n] = &display.screen_2d(i);
  }
  v.video_2d = &display.video_2d();
  v.scene = &console.polygon_renderer().scene();
  v.capture = display.frame_capture();
  v.recipe = &display.capture_recipe();
  v.capture_source = &display.capture_source();
  v.capture_sides = &display.capture_sides();
  v.kept = display.kept_numbers();
  v.power_control = display.power_control();
  return v;
}

FrameView FrameView::of(const FramePacket& p) {
  FrameView v;
  v.frame = p.frame;
  v.screens = {&p.screens[0], &p.screens[1]};
  v.sides = {&p.sides[0], &p.sides[1]};
  v.fills = {&p.fills[0], &p.fills[1]};
  v.lines = {&p.lines[0], &p.lines[1]};
  v.video_2d = &p.video_2d;
  v.scene = &p.scene;
  v.capture = p.capture;
  v.recipe = &p.recipe;
  v.capture_source = &p.capture_source;
  v.capture_sides = &p.capture_sides;
  v.kept = p.kept;
  v.power_control = p.power_control;
  v.packet = &p;
  return v;
}

}  // namespace bd::app
