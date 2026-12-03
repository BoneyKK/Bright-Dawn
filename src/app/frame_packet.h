// A finished DS frame, as the main thread draws and shows it while the
// emulation thread runs the next (the Worker threads setting; docs/
// DEVELOPMENT.md, "The thread model").
//
// The emulation thread fills a FramePacket at the frame's vertical blank,
// where the game's frame ends: a copy of everything the drawing reads of
// the console (nds::Display's outputs, the 3D scene), and, with Frame rate,
// what the pictures between two of the game's are made from (the scenes
// kept, the 3D registers, video memory). The main thread draws from the
// copy, so that nothing of it is read while the next frame changes it.
//
// FrameView is what the drawing reads: with Worker threads Off it points
// into the console itself, as before there were packets; else into a
// packet. The same code draws from either, so the pictures are the same.
#pragma once

#include <array>
#include <cstdint>
#include <vector>

#include "debug/frame_log.h"
#include "nds/console.h"
#include "nds/display.h"
#include "nds/frame_2d.h"
#include "nds/hardware_scene.h"
#include "nds/polygon_renderer.h"
#include "nds/video_memory.h"
#include "nds/wide_hud.h"

namespace bd::app {

struct FramePacket {
  std::uint64_t frame = 0;  // The frames run when it ended (1 for the first).
  // nds::Display's outputs, as Display's accessors of the same names.
  std::array<std::vector<std::uint32_t>, 2> screens;  // Top, bottom.
  std::array<std::vector<std::uint32_t>, 2> sides;
  std::array<nds::Display::ScreenFill, 2> fills;
  std::array<nds::Frame2D, 2> lines;
  nds::Video2D video_2d;
  nds::HardwareScene scene;  // PolygonRenderer::scene().
  std::uint64_t capture = 0;
  nds::CaptureRecipe recipe;
  std::vector<std::uint32_t> capture_source, capture_sides;
  std::array<std::uint64_t, nds::Display::kKept> kept{};
  std::uint32_t power_control = 0, main_control = 0;
  nds::HudPlan hud_plan;

  // Frame rate: the pictures between are made from these (nds::Display::
  // scene_between). Only when `between` is set.
  bool between = false;
  nds::Display::BetweenInputs between_inputs;
  nds::WideHud hud;
  nds::PolygonRenderer::Registers registers;
  nds::VideoMemory video;

  // What the emulation thread decided for the frame.
  bool capture_now = false, capture_last = false;
  bool late = false;            // Finished after the next frame was due.
  std::uint64_t next_due_ns = 0;  // When the next frame is due (SDL_GetTicksNS()), throttled.

  // The frame log's row so far: the emulation thread's times and counts.
  bool logged = false;
  std::uint64_t spent[frame_log::kColumns] = {};
  std::uint64_t switches = 0;
  frame_log::Counts counts;
  std::uint64_t instructions = 0, interpreted = 0;

  // Fills the frame's outputs from the console; with `with_between`, what
  // the pictures between are made from too.
  void take(nds::Console& console, bool with_between);
};

struct FrameView {
  std::uint64_t frame = 0;
  std::array<const std::vector<std::uint32_t>*, 2> screens{};
  std::array<const std::vector<std::uint32_t>*, 2> sides{};
  std::array<const nds::Display::ScreenFill*, 2> fills{};
  std::array<const nds::Frame2D*, 2> lines{};
  const nds::Video2D* video_2d = nullptr;
  const nds::HardwareScene* scene = nullptr;
  std::uint64_t capture = 0;
  const nds::CaptureRecipe* recipe = nullptr;
  const std::vector<std::uint32_t>* capture_source = nullptr;
  const std::vector<std::uint32_t>* capture_sides = nullptr;
  std::array<std::uint64_t, nds::Display::kKept> kept{};
  std::uint32_t power_control = 0;
  const FramePacket* packet = nullptr;  // Null: the console's own.

  static FrameView of(nds::Console& console, std::uint64_t frame);
  static FrameView of(const FramePacket& packet);
};

}  // namespace bd::app
