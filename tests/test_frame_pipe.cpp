// The Worker threads (docs/DEVELOPMENT.md, "The thread model"): finished
// frames handed from the emulation thread to the main thread, copies of
// what the drawing reads, and the emulated state left as it is.
#include <atomic>
#include <chrono>
#include <cstdint>
#include <thread>
#include <vector>

#include "app/frame_packet.h"
#include "app/frame_pipe.h"
#include "nds/arm9_io.h"
#include "nds/console.h"
#include "nds/display.h"
#include "nds/polygon_renderer.h"
#include "nds/video_memory.h"
#include "test.h"

namespace {

const TranslatedEntry kNoTranslations[] = {{0, nullptr, -1, nullptr, 0}};

struct Numbered {
  int number = 0;
  std::vector<int> payload;
};

// A program that waits for ever (b .), so that only the hardware runs.
bd::nds::Program idle_program() {
  bd::nds::Program program;
  program.arm9_load_address = 0x02000000;
  program.arm9_entry = 0x02000000;
  program.arm9 = {0xFE, 0xFF, 0xFF, 0xEA};
  return program;
}

// Something on both screens: a backdrop colour each, and a bitmap shown
// from video memory on the main engine (display mode 2, bank A).
void draw_something(bd::nds::Console& console) {
  bd::nds::Arm9Bus& bus = console.bus();
  bus.write32(0x04000304, 0x8203);  // Power: both engines on, the main one on top.
  bus.write8(0x04000240, 0x80);     // Bank A to the LCD controller.
  for (std::uint32_t i = 0; i < 256 * 192; ++i)
    bus.write16(0x06800000 + 2 * i, static_cast<std::uint16_t>((i * 37) & 0x7FFF));
  bus.write32(0x04000000, 0x00020000);  // Main engine: display mode 2 (bank A).
  bus.write16(0x05000400, 0x001F);      // The second engine's backdrop: red.
  bus.write32(0x04001000, 0x00010000);  // Its display mode 1, nothing on.
}

}  // namespace

TEST(frame_pipe_hands_packets_over_in_order) {
  bd::app::FramePipe<Numbered> pipe(3);
  constexpr int kFrames = 500;
  std::thread emulation([&] {
    for (int n = 1; n <= kFrames; ++n) {
      if (!pipe.between_frames()) break;
      Numbered& p = pipe.free_packet();
      p.number = n;
      p.payload.assign(64, n);
      if (!pipe.push(p)) break;
    }
    pipe.end();
  });
  int expected = 1;
  bool in_order = true, whole = true;
  std::size_t most_waiting = 0;
  while (expected <= kFrames) {
    most_waiting = std::max(most_waiting, pipe.waiting());
    Numbered* p = pipe.take();
    if (p == nullptr) {
      if (!pipe.wait(std::chrono::milliseconds(50)) && pipe.ended()) break;
      continue;
    }
    in_order = in_order && p->number == expected;
    for (int v : p->payload) whole = whole && v == p->number;
    ++expected;
    pipe.give_back(p);
  }
  emulation.join();
  CHECK(in_order && whole);
  CHECK(expected == kFrames + 1);
  // The queue never holds more than its depth.
  CHECK(most_waiting <= 3);
  CHECK(pipe.pushed() == kFrames);
}

TEST(frame_pipe_holds_the_emulation_between_frames) {
  bd::app::FramePipe<Numbered> pipe(2);
  std::atomic<int> frames{0};
  std::thread emulation([&] {
    while (pipe.between_frames()) {
      frames.fetch_add(1);
      Numbered& p = pipe.free_packet();
      if (!pipe.push(p)) break;
    }
    pipe.end();
  });
  // The main thread keeps taking, so that the emulation never waits for room.
  std::atomic<bool> taking{true};
  std::thread main([&] {
    while (taking.load()) {
      if (Numbered* p = pipe.take()) pipe.give_back(p);
      else pipe.wait(std::chrono::milliseconds(1));
    }
  });
  while (frames.load() < 50) std::this_thread::yield();
  pipe.park();
  CHECK(pipe.parked());
  const int held_at = frames.load();
  std::this_thread::sleep_for(std::chrono::milliseconds(30));
  // No frame ran while it was held.
  CHECK(frames.load() == held_at);
  pipe.unpark();
  while (frames.load() < held_at + 50) std::this_thread::yield();
  CHECK(pipe.was_held());
  pipe.stop();
  taking.store(false);
  main.join();
  emulation.join();
  CHECK(pipe.ended());
}

TEST(frame_pipe_lets_a_full_queue_stop_and_be_held) {
  bd::app::FramePipe<Numbered> pipe(1);
  std::atomic<int> pushed{0};
  std::atomic<bool> refused{false};
  std::thread emulation([&] {
    for (;;) {
      if (!pipe.between_frames()) break;
      Numbered& p = pipe.free_packet();
      if (!pipe.push(p)) {
        refused.store(true);
        break;
      }
      pushed.fetch_add(1);
    }
    pipe.end();
  });
  // Nothing is taken: the second push waits for room, and is held there
  // when asked.
  while (pushed.load() < 1 || pipe.full_waits() < 1) std::this_thread::yield();
  pipe.park();
  CHECK(pipe.parked());
  pipe.unpark();
  pipe.stop();
  emulation.join();
  CHECK(refused.load());
  CHECK(pushed.load() == 1);
}

TEST(frame_packet_is_a_copy_of_what_the_drawing_reads) {
  const bd::nds::Program program = idle_program();
    bd::nds::Console console(program, kNoTranslations);
  CHECK(console.direct_boot().ok());
  draw_something(console);
  bd::app::FramePacket packet;
  int frames = 0;
  bool same = true;
  console.on_frame = [&] {
    packet.take(console, true);
    const bd::app::FrameView own = bd::app::FrameView::of(console, 1);
    const bd::app::FrameView copy = bd::app::FrameView::of(packet);
    for (std::size_t i = 0; i < 2; ++i) {
      same = same && *own.screens[i] == *copy.screens[i] && *own.sides[i] == *copy.sides[i];
      same = same && own.fills[i]->fill == copy.fills[i]->fill && own.fills[i]->brightness == copy.fills[i]->brightness;
      same = same && own.lines[i]->lines == copy.lines[i]->lines && own.lines[i]->by_hardware == copy.lines[i]->by_hardware;
    }
    same = same && own.capture == copy.capture && own.kept == copy.kept && own.power_control == copy.power_control;
    same = same && own.scene->serial == copy.scene->serial && own.video_2d->memory == copy.video_2d->memory;
    same = same && copy.packet == &packet && own.packet == nullptr;
    return ++frames < 3;
  };
  console.run(0, 3);
  CHECK(frames == 3);
  CHECK(same);
  // The bitmap and the backdrop are there.
  CHECK(packet.screens[0].size() == 256u * 192u);
  CHECK(packet.screens[0][1] != packet.screens[0][2]);
  // Video memory as it was, apart from the console's.
  CHECK(packet.video.peek(0x06800002, 2) == 37);
  console.bus().write16(0x06800002, 5);
  CHECK(packet.video.peek(0x06800002, 2) == 37);
  CHECK(console.bus().video_memory().peek(0x06800002, 2) == 5);
}

TEST(frame_packets_leave_the_emulated_state_as_it_is) {
  // The same frames with and without a packet taken at each, on another
  // thread: the same state at each frame's end.
  const auto run = [](bool with_packets) {
    const bd::nds::Program program = idle_program();
    bd::nds::Console console(program, kNoTranslations);
    CHECK(console.direct_boot().ok());
    draw_something(console);
    bd::app::FramePipe<bd::app::FramePacket> pipe(2);
    std::vector<std::uint64_t> hashes;
    std::vector<std::uint32_t> pixels;
    std::thread main;
    if (with_packets) {
      main = std::thread([&] {
        for (;;) {
          bd::app::FramePacket* p = pipe.take();
          if (p == nullptr) {
            if (!pipe.wait(std::chrono::milliseconds(20)) && pipe.ended()) break;
            continue;
          }
          pixels.push_back(p->screens[0][100 * 256 + 100]);
          pipe.give_back(p);
        }
      });
    }
    int frames = 0;
    console.on_frame = [&] {
      hashes.push_back(console.state_hash());
      // The game changes video memory each frame.
      console.bus().write16(0x06800000 + 2 * (100 * 256 + 100), static_cast<std::uint16_t>(frames * 3));
      if (with_packets) {
        bd::app::FramePacket& p = pipe.free_packet();
        p.take(console, true);
        if (!pipe.push(p)) return false;
      }
      return ++frames < 8;
    };
    console.run(0, 8);
    pipe.end();
    if (main.joinable()) main.join();
    return std::make_pair(hashes, pixels);
  };
  const auto alone = run(false);
  const auto again = run(false);
  const auto piped = run(true);
  CHECK(alone.first.size() == 8);
  CHECK(alone.first == again.first);
  CHECK(alone.first == piped.first);
  // Each packet holds its own frame's picture.
  CHECK(piped.second.size() == 8);
  bool changes = false;
  for (std::size_t i = 1; i < piped.second.size(); ++i) changes = changes || piped.second[i] != piped.second[i - 1];
  CHECK(changes);
}

TEST(video_memory_copy_reads_as_the_original) {
  bd::nds::VideoMemory video;
  video.set_control(bd::nds::VideoMemory::kA, 0x83);  // Bank A: texture slot 0.
  video.set_control(bd::nds::VideoMemory::kE, 0x83);  // Bank E: texture palettes.
  video.set_control(bd::nds::VideoMemory::kC, 0x80);  // Bank C: the LCD controller.
  video.poke(0x06840000 + 6, 2, 0x1234);
  bd::nds::VideoMemory copy;
  copy.copy_from(video);
  bool same = true;
  for (std::uint32_t a = 0; a < 0x1000; a += 0x40) same = same && copy.texture(a) == video.texture(a);
  for (std::uint32_t a = 0; a < 0x1000; a += 0x40) same = same && copy.texture_palette(a) == video.texture_palette(a);
  CHECK(same);
  CHECK(copy.peek(0x06840006, 2) == 0x1234);
  for (unsigned b = 0; b < bd::nds::VideoMemory::kBanks; ++b)
    CHECK(copy.control(static_cast<bd::nds::VideoMemory::Bank>(b)) ==
          video.control(static_cast<bd::nds::VideoMemory::Bank>(b)));
}

TEST(polygon_renderer_registers_carry_over) {
  bd::nds::PolygonRenderer a, b;
  a.set_edge_marking(bd::nds::EdgeMarking::OnePixel);
  a.set_fine_positions(true);
  bd::nds::PolygonRenderer::Registers r = a.registers();
  r.control = 0x1234;
  r.clear_colour = 0x7FFF;
  r.fog_table[3] = 9;
  r.toon_table[31] = 0x7C00;
  b.set_registers(r);
  const bd::nds::PolygonRenderer::Registers back = b.registers();
  CHECK(back.control == 0x1234 && back.clear_colour == 0x7FFF && back.fog_table[3] == 9 && back.toon_table[31] == 0x7C00);
  CHECK(back.edge_marking == bd::nds::EdgeMarking::OnePixel && back.fine_positions);
  CHECK(b.edge_marking() == bd::nds::EdgeMarking::OnePixel && b.fine_positions());
}

TEST(polygon_renderer_draws_the_same_with_any_thread_count) {
  // The processor's 3D, lines split between threads: the Worker threads
  // setting changes nothing in the picture (one is Off).
  bd::nds::GeometryEngine::Frame frame;
  bd::nds::VideoMemory video;
  // Two overlapping triangles, one behind the other.
  const auto vertex = [](int x, int y, std::uint32_t colour, int z) {
    bd::nds::GeometryEngine::Vertex v{};
    v.x = x;
    v.y = y;
    v.z = z;
    v.w = 0x1000;
    v.colour = colour;
    return v;
  };
  frame.vertices = {vertex(10, 10, 0x3F, 0x400000),     vertex(200, 30, 0xFC0, 0x400000),
                    vertex(40, 180, 0x3F000, 0x400000), vertex(250, 5, 0x3FFFF, 0x300000),
                    vertex(120, 190, 0x3F03F, 0x500000), vertex(5, 100, 0xFFF, 0x300000)};
  for (std::uint16_t first : {std::uint16_t{0}, std::uint16_t{3}}) {
    bd::nds::GeometryEngine::Polygon p{};
    p.first = first;
    p.size = 3;
    p.attributes = (31u << 16) | 0xC0u;  // Opaque, both sides drawn.
    const auto& c = frame.vertices;
    p.clockwise = (c[first + 1u].x - c[first].x) * (c[first + 2u].y - c[first].y) -
                      (c[first + 1u].y - c[first].y) * (c[first + 2u].x - c[first].x) >
                  0;
    frame.polygons.push_back(p);
  }
  std::vector<std::uint32_t> pictures[4];
  const unsigned counts[4] = {1, 2, 4, 8};
  for (int i = 0; i < 4; ++i) {
    bd::nds::Arm9Io io;
    bd::nds::PolygonRenderer renderer;
    renderer.attach(io);
    io.write(bd::nds::PolygonRenderer::kClearDepth, 2, 0x7FFF);
    renderer.set_threads(counts[i]);
    CHECK(renderer.threads() == counts[i]);
    const auto& image = renderer.draw(frame, video);
    pictures[i].assign(image.begin(), image.end());
  }
  CHECK(pictures[0] == pictures[1] && pictures[0] == pictures[2] && pictures[0] == pictures[3]);
  bool drawn = false;
  for (std::uint32_t p : pictures[0]) drawn = drawn || p != pictures[0][0];
  CHECK(drawn);
}

