// The DS as the game's main program sees it: processor, memory, system
// coprocessor and hardware registers, put together and started the way the
// console's firmware starts a game.
//
// This is a first assembly. Interrupts are taken, from the display's timing,
// the timers, DMA and the channel to the second processor; time passes with
// the instructions interpreted and jumps ahead when the processor sleeps.
// Some BIOS calls are implemented (bios.h, bios_rom.S). The second
// processor's program is not run: a stand-in answers for it, as far as it
// goes (second_processor.h), and another drives the sound hardware as that
// program's sound part does (sound_driver.h). Whatever the program asks for
// that is not there is recorded, and a BIOS call that is not implemented
// stops the run.
#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include "nds/arm9_bus.h"
#include "nds/arm9_io.h"
#include "nds/bios.h"
#include "nds/cartridge.h"
#include "nds/dma.h"
#include "nds/display.h"
#include "nds/geometry_engine.h"
#include "nds/polygon_renderer.h"
#include "nds/interrupts.h"
#include "nds/ipc.h"
#include "nds/keypad.h"
#include "nds/math_unit.h"
#include "nds/program.h"
#include "nds/save_memory.h"
#include "nds/second_processor.h"
#include "nds/sound_driver.h"
#include "nds/sound_hardware.h"
#include "nds/system_control.h"
#include "nds/timeline.h"
#include "nds/timers.h"
#include "nds/user_settings.h"
#include "nds/video_timing.h"
#include "machine.h"

namespace bd::nds {

enum class StopReason {
  Returned,          // Control came back to where the entry point was called from.
  InstructionLimit,  // The requested number of interpreted instructions ran.
  FrameLimit,        // The requested number of frames passed.
  Asked,             // on_frame asked for the run to end.
  Reset,             // The program asked for the console to be reset: it is to be started anew.
  Unhandled,         // The program needs something that is not implemented.
};

struct RunResult {
  StopReason reason = StopReason::Unhandled;
  std::uint32_t address = 0;  // Where it stopped, for the last two.
  std::string detail;
};

class Console : private runtime::System {
 public:
  // The address the entry point "returns" to. A DS program never returns; if
  // it jumps here, to the reset vector, it has ended.
  static constexpr std::uint32_t kResetVector = 0xFFFF0000u;
  // Where the program leaves a number for itself across a reset (the
  // parameter it asks for the reset with), in main memory.
  static constexpr std::uint32_t kResetParameter = 0x027FFC20u;

  // `program` and `translated` (a table ending with a null function; may be
  // empty) must outlive the console.
  Console(const Program& program, const TranslatedEntry* translated);

  // The console's language, its owner's details and its network address
  // (user_settings.h). Takes effect at the next direct_boot.
  void set_user_settings(const UserSettings& settings) { user_settings_ = settings; }
  const UserSettings& user_settings() const { return user_settings_; }

  // Places the program in memory and sets registers and memory the way the
  // firmware leaves them. Returns an error if the program does not fit or the
  // user settings are not valid.
  Status direct_boot();

  // How much console time one interpreted instruction is taken to use, in
  // system clock cycles. A coarse figure: the real cost depends on the
  // instruction and on what memory it touches. What the program sees of time
  // is mostly the display's rhythm, which this keeps steady.
  static constexpr Timeline::Time kCyclesPerInstruction = 1;

  // How long the processor may sleep waiting for an interrupt before the run
  // is ended, in console time. A program that waits this long is waiting for
  // something that will not come.
  static constexpr Timeline::Time kLongestSleep = 10 * Timeline::kCyclesPerSecond;

  // How many sleeps in a row may end without console time passing before
  // the run is ended. A sleep ends at once while an enabled interrupt is
  // requested. Interpreted code then takes the interrupt, or time passes
  // with its instructions; translated code does neither yet, so a program
  // that waits for an interrupt in translated code would wait at the same
  // moment for ever.
  static constexpr std::uint64_t kMostSleepsWithoutTime = 100000;

  // Runs from the entry point. `instruction_limit` bounds the instructions
  // interpreted and `frame_limit` the frames displayed (0 = no bound);
  // translated code is not counted.
  RunResult run(std::uint64_t instruction_limit, std::uint64_t frame_limit = 0);
  // A hash of the emulated state, for tests that the host's work changes
  // none of it (the Worker threads; --state-hash): main memory, video
  // memory, the palettes and sprite attributes, and the ARM9's registers.
  std::uint64_t state_hash();

  // Called at the start of each vertical blank, when both screens of the
  // frame are complete, after the hardware's own vertical blank work and
  // before the frame limit is checked. It may show the screens and change the
  // buttons and the touch screen. Returning false ends the run
  // (StopReason::Asked).
  std::function<bool()> on_frame;

  Arm9Bus& bus() { return bus_; }
  Arm9Io& io() { return io_; }
  SystemControl& system_control() { return system_control_; }
  Interrupts& interrupts() { return interrupts_; }
  Ipc& ipc() { return ipc_; }
  Dma& dma() { return dma_; }
  // The 3D hardware's command queue and matrices.
  GeometryEngine& geometry() { return geometry_; }
  PolygonRenderer& polygon_renderer() { return polygon_renderer_; }
  Display& display() { return display_; }
  Cartridge& cartridge() { return cartridge_; }
  // Puts a cartridge in the slot: a ROM image, which must outlive the console.
  // `patches` hold other bytes in places (mods), and what they point to must
  // outlive it too.
  void insert_cartridge(ByteSpan rom, std::vector<rom::ImagePatch> patches = {}) {
    cartridge_.insert(rom, std::move(patches));
  }
  Timeline& timeline() { return timeline_; }
  VideoTiming& video_timing() { return video_timing_; }
  Timers& timers() { return timers_; }
  // Times the processor slept waiting for an interrupt.
  std::uint64_t sleeps() const { return sleeps_; }
  SecondProcessor& second_processor() { return second_processor_; }
  // The sound hardware, and the stand-in for the second processor's sound
  // program that drives it.
  SoundHardware& sound_hardware() { return sound_hardware_; }
  SoundDriver& sound_driver() { return sound_driver_; }
  // The buttons and the lid. Nothing is held and the lid is open until this
  // is told otherwise.
  Keypad& keypad() { return keypad_; }
  // The touch screen: whether it is touched, and where, in its own pixels.
  void set_touch(bool touched, unsigned x, unsigned y);
  // The cartridge's save memory. Blank, as in a new cartridge, unless a save
  // is loaded into it before the program starts.
  SaveMemory& save_memory() { return save_memory_; }
  runtime::Machine& machine() { return machine_; }

  // Software interrupts the program made, by number.
  const std::map<std::uint32_t, std::uint64_t>& software_interrupts() const { return software_interrupts_; }

 private:
  std::uint32_t software_interrupt(ds::Cpu& cpu, std::uint32_t number, std::uint32_t return_address) override;
  std::uint32_t exception_vectors() override;
  void alarm() override;
  // Accounts for the instructions interpreted since the last call as time
  // passed, and sets the alarm for the next event.
  void catch_up();
  void set_alarm();
  // The processor sleeps until an enabled interrupt is requested.
  void wait_for_interrupt();
  // The processor waits until the 3D engine's command queue has room.
  void wait_for_geometry_room();
  std::uint32_t coprocessor_read(ds::Cpu& cpu, int cp, int opc1, int crn, int crm, int opc2) override;
  void coprocessor_write(ds::Cpu& cpu, int cp, int opc1, int crn, int crm, int opc2,
                         std::uint32_t value) override;
  void unhandled(ds::Cpu& cpu, std::uint32_t address, const char* what) override;
  void stop(std::uint32_t address, const std::string& what);
  // The BIOS call SoftReset. Returns where the program starts again.
  std::uint32_t soft_reset(ds::Cpu& cpu);

  const Program& program_;
  // The main program as it is put in memory: what translations of the code
  // always in memory are checked against (runtime::Machine::add_program_code).
  std::vector<std::uint8_t> arm9_in_memory_;
  UserSettings user_settings_;
  Arm9Io io_;
  Arm9Bus bus_;
  SystemControl system_control_;
  Interrupts interrupts_;
  Timeline timeline_;
  VideoTiming video_timing_;
  Timers timers_;
  SaveMemory save_memory_;
  Keypad keypad_;
  bool touched_ = false;
  SoundHardware sound_hardware_;
  SoundDriver sound_driver_;
  SecondProcessor second_processor_;
  Ipc ipc_;
  runtime::Machine machine_;
  // Memory as the BIOS and DMA write it: like the program's own writes, theirs
  // must be seen by the machine, which watches for code being replaced.
  class WatchedBus : public runtime::Bus {
   public:
    WatchedBus(Arm9Bus& bus, runtime::Machine& machine) : bus_(bus), machine_(machine) {}
    std::uint8_t read8(std::uint32_t a) override { return bus_.read8(a); }
    std::uint16_t read16(std::uint32_t a) override { return bus_.read16(a); }
    std::uint32_t read32(std::uint32_t a) override { return bus_.read32(a); }
    void write8(std::uint32_t a, std::uint8_t v) override {
      machine_.watch_write(a);
      bus_.write8(a, v);
    }
    void write16(std::uint32_t a, std::uint16_t v) override {
      machine_.watch_write(a);
      bus_.write16(a, v);
    }
    void write32(std::uint32_t a, std::uint32_t v) override {
      machine_.watch_write(a);
      bus_.write32(a, v);
    }

   private:
    Arm9Bus& bus_;
    runtime::Machine& machine_;
  };
  WatchedBus watched_bus_;
  Bios bios_;
  Dma dma_;
  Cartridge cartridge_;
  GeometryEngine geometry_;
  PolygonRenderer polygon_renderer_;
  Display display_;
  MathUnit math_unit_;
  std::map<std::uint32_t, std::uint64_t> software_interrupts_;
  std::uint64_t accounted_instructions_ = 0;
  std::uint64_t frame_limit_ = 0;
  bool frame_limit_reached_ = false;
  bool asked_to_end_ = false;
  bool reset_asked_ = false;  // The program asked for a reset (StopReason::Reset).
  Timeline::Time last_wake_ = 0;
  std::uint64_t sleeps_without_time_ = 0;
  std::uint64_t sleeps_ = 0;
  bool stopped_ = false;
  std::uint32_t stop_address_ = 0;
  std::uint32_t limit_address_ = 0;
  std::string stop_detail_;
};

}  // namespace bd::nds
