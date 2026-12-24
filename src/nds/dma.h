// The four DMA channels of the main processor: hardware that copies or fills
// memory on the program's behalf.
//
// Transfers that start at once are performed; so are transfers fed by the
// cartridge, a word at a time as the cartridge delivers, transfers that
// start with the vertical blank or with the horizontal blank of each visible
// line, transfers that feed the 3D engine's command queue while it is less
// than half full, transfers in step with the display's lines ("start of the
// display"), and transfers that feed the display from main memory. A
// transfer set to start with the second cartridge slot stays pending and is
// counted: only a cartridge in that slot asks for one, and there is none.
//
// The feed from main memory brings the display its pixels, eight at a time
// as it draws them. Here a line's come all at once as the line begins. They
// go to the register the display would take them from (0x04000068), and
// nothing takes them there yet: the display does not show or capture a
// picture fed this way (display_engine.h, display.h).
//
// A transfer to the 3D engine's queue moves all its words at once here. The
// hardware moves 112 at a time and waits for the queue to drain in between;
// with a queue that never fills while the engine runs, the outcome is the
// same.
#pragma once

#include <cstdint>
#include <functional>

#include "machine.h"
#include "nds/arm9_io.h"
#include "nds/interrupts.h"

namespace bd::nds {

class Dma {
 public:
  static constexpr int kChannels = 4;

  // Transfers read and write through `bus`.
  Dma(runtime::Bus& bus, Interrupts& interrupts);

  // Registers per channel n: source (0x040000B0 + 12n), destination (+4) and
  // control (+8); and the four fill-data registers at 0x040000E0, which are
  // plain storage a program uses as the source of a fill.
  void attach(Arm9Io& io);

  // Start modes (bits 27-29 of a channel's control register).
  static constexpr unsigned kStartAtOnce = 0;
  static constexpr unsigned kStartVBlank = 1;
  static constexpr unsigned kStartHBlank = 2;  // Of visible lines only.
  static constexpr unsigned kStartDisplay = 3;     // Each line from 2 to 193; ended at 194.
  static constexpr unsigned kStartMainMemory = 4;  // Each eight pixels of a frame; ended at the vertical blank.
  static constexpr unsigned kStartCartridge = 5;
  static constexpr unsigned kStartSecondSlot = 6;  // Never happens: the slot is empty.
  static constexpr unsigned kStartGeometry = 7;

  // The event of start mode `mode` has happened. Every channel waiting for
  // it moves the number of units it is set to and, unless set to repeat, is
  // then finished. Returns whether any channel moved anything.
  bool trigger(unsigned mode);
  // Whether any channel waits for that event.
  bool waiting(unsigned mode) const;
  // The events of start mode `mode` are over: channels waiting for one are
  // switched off, repeating or not, without the completion interrupt.
  void end(unsigned mode);
  // The display begins line `line` (0 to 262): the events of the two modes
  // in step with it.
  void line_begins(unsigned line);

  // Called when a channel has been enabled in a mode that waits for an
  // event, with the mode: the event may already be due.
  std::function<void(unsigned mode)> on_waiting;
  // Called as a transfer into the geometry engine starts, with the
  // channel's source address (a display list's), and as it ends, with the
  // one before (0 for none): what the engine is sent comes from there
  // (GeometryEngine::set_source).
  std::function<void(std::uint32_t source)> on_geometry_source;

  struct Statistics {
    std::uint64_t transfers = 0;       // Performed.
    std::uint64_t units = 0;           // 16- or 32-bit units moved.
    // Transfers the program started in a mode that waits for an event, by
    // start mode. Those for the second cartridge slot never run.
    std::uint64_t waiting_for_event[8] = {};
  };
  const Statistics& statistics() const { return statistics_; }

 private:
  struct Channel {
    std::uint32_t source = 0, destination = 0, control = 0;
    // Where a transfer in progress has got to. Taken from the registers when
    // the channel is enabled.
    std::uint32_t at_source = 0, at_destination = 0;
  };
  void write_control(int channel, std::uint32_t value, std::uint32_t mask);
  // Moves the channel's count of units, then finishes it or, for a repeating
  // transfer that waits for events, leaves it enabled for the next.
  void run(int channel);

  runtime::Bus& bus_;
  Interrupts& interrupts_;
  Channel channels_[kChannels];
  std::uint32_t fill_[kChannels] = {};
  Statistics statistics_;
  bool feeding_display_ = false;  // A channel waited to feed the display as this frame began.
  std::uint32_t geometry_source_ = 0;  // As on_geometry_source() was last told.
};

}  // namespace bd::nds
