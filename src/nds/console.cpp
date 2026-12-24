#include "nds/console.h"

#include <cstring>

#include "debug/frame_log.h"
#include "nds/bios_rom.h"
#include "rom/arm9.h"

namespace bd::nds {
namespace {

using u32 = std::uint32_t;

// Where the firmware leaves a copy of the start of the ROM header.
constexpr u32 kHeaderCopy = 0x027FFE00;

}  // namespace

Console::Console(const Program& program, const TranslatedEntry* translated)
    : program_(program),
      bus_(io_),
      system_control_(bus_),
      video_timing_(timeline_, interrupts_),
      timers_(timeline_, interrupts_),
      sound_hardware_(bus_),
      sound_driver_(timeline_, bus_, sound_hardware_),
      second_processor_(bus_, Cartridge::kChipId, save_memory_),
      ipc_(interrupts_, second_processor_),
      machine_(bus_, *this, translated),
      watched_bus_(bus_, machine_),
      bios_(watched_bus_),
      dma_(watched_bus_, interrupts_),
      cartridge_(interrupts_),
      geometry_(interrupts_),
      display_(bus_.video_memory(), bus_.palette_memory(), bus_.sprite_memory(), geometry_, polygon_renderer_) {
  interrupts_.attach(io_);
  ipc_.attach(io_);
  dma_.attach(io_);
  video_timing_.attach(io_);
  timers_.attach(io_);
  cartridge_.attach(io_);
  math_unit_.attach(io_);
  keypad_.attach(io_);
  bus_.video_memory().attach(io_);
  geometry_.attach(io_);
  geometry_.on_full = [this] { wait_for_geometry_room(); };
  geometry_.on_no_room = [this] { polygon_renderer_.ram_overflowed(); };
  polygon_renderer_.attach(io_);
  display_.attach(io_);
  display_.main_engine().set_main_memory(bus_.main_memory(), Arm9Bus::kMainRamSize);
  video_timing_.on_line_begins = [this](unsigned line) {
    display_.line_begins(line);
    dma_.line_begins(line);
  };
  video_timing_.on_line_done = [this](unsigned line) { display_.line_done(line); };
  // A DMA channel can be set to feed the 3D engine's queue whenever it is
  // less than half full.
  geometry_.on_less_than_half_full = [this] { dma_.trigger(Dma::kStartGeometry); };
  dma_.on_geometry_source = [this](std::uint32_t source) { geometry_.set_source(source); };
  keypad_.on_change = [this] { second_processor_.report_buttons(keypad_.second_processor_register(touched_)); };
  // A DMA channel can be set to take each word the cartridge delivers.
  cartridge_.on_word_ready = [this] { return dma_.trigger(Dma::kStartCartridge); };
  dma_.on_waiting = [this](unsigned mode) {
    if (mode == Dma::kStartCartridge) cartridge_.pump();
    if (mode == Dma::kStartHBlank) video_timing_.watch_horizontal_blank(true);
    if (mode == Dma::kStartGeometry && geometry_.less_than_half_full()) dma_.trigger(Dma::kStartGeometry);
  };
  video_timing_.on_horizontal_blank = [this] {
    // Once no channel waits for it any more, the horizontal blank need not
    // be an event.
    if (!dma_.trigger(Dma::kStartHBlank)) video_timing_.watch_horizontal_blank(false);
  };
  interrupts_.on_change = [this] { machine_.set_interrupt_line(interrupts_.pending()); };
  timeline_.on_refresh = [this] { catch_up(); };
  timeline_.on_rescheduled = [this] { set_alarm(); };
  video_timing_.on_vertical_blank = [this] {
    display_.vertical_blank();
    dma_.trigger(Dma::kStartVBlank);
    geometry_.vertical_blank();
    if (on_frame && !asked_to_end_ && !on_frame()) {
      asked_to_end_ = true;
      machine_.stop();
    }
    if (second_processor_.reset_asked() && !reset_asked_) {
      reset_asked_ = true;
      machine_.stop();
    }
    if (frame_limit_ != 0 && video_timing_.frames() >= frame_limit_ && !frame_limit_reached_) {
      frame_limit_reached_ = true;
      machine_.stop();
    }
  };
  second_processor_.connect(ipc_);
  second_processor_.connect_sound(sound_driver_);
  second_processor_.connect_time(timeline_);
  second_processor_.on_memory_written = [this](std::uint32_t address, std::size_t size) {
    // By the address the memory has in its first copy, where programs are.
    machine_.note_memory_written(0x02000000u | (address & (Arm9Bus::kMainRamSize - 1)), size);
  };
  // The sound hardware is brought up to date whenever time stops for an
  // event. What its capture units record goes into main memory too.
  timeline_.add(sound_hardware_);
  sound_hardware_.on_memory_written = second_processor_.on_memory_written;
}

Status Console::direct_boot() {
  // What follows is the state a game finds when the firmware starts it, as
  // far as it is known to matter. The values are the ones emulators set when
  // they skip the firmware (checked against NooDS) and GBATEK documents.
  system_control_.set_firmware_state();
  io_.set(0x04000247, 1, 0x03);    // Shared memory: all of it to the second processor.
  io_.set(0x04000300, 1, 0x01);    // "The firmware has run."
  io_.set(0x04000304, 2, 0x0001);  // Power: screens on.

  // The main program. The image is already decompressed, so the field that
  // tells the start-up code where the compressed data ends has to be zero, or
  // that code would run its decompressor over the program a second time.
  std::vector<std::uint8_t>& arm9 = arm9_in_memory_;
  arm9 = program_.arm9;
  if (const auto params = rom::find_module_params(arm9)) {
    const std::size_t field = params->offset + 0x14;
    if (field + 4 <= arm9.size()) arm9[field] = arm9[field + 1] = arm9[field + 2] = arm9[field + 3] = 0;
  }
  // This project's own code where the BIOS would be (bios_rom.S).
  std::vector<std::uint8_t> bios(kBiosRomWords * 4);
  for (std::size_t i = 0; i < kBiosRomWords; ++i) {
    for (int b = 0; b < 4; ++b) bios[i * 4 + b] = static_cast<std::uint8_t>(kBiosRom[i] >> (8 * b));
  }
  bus_.set_bios(bios.data(), bios.size());

  if (!bus_.load(program_.arm9_load_address, arm9.data(), arm9.size()))
    return Error{ErrorCode::Corrupt, "the ARM9 program does not fit in main memory at its load address"};
  machine_.note_memory_written(program_.arm9_load_address, arm9.size());

  // Values at the top of main memory.
  bus_.write32(0x027FF800, 0x00001FC2);  // Cartridge chip ID, twice.
  bus_.write32(0x027FF804, 0x00001FC2);
  bus_.write16(0x027FF850, 0x5835);      // Checksum of the second processor's BIOS.
  bus_.write16(0x027FF880, 0x0007);      // Start-up message between the processors.
  bus_.write16(0x027FF884, 0x0006);
  bus_.write32(0x027FFC00, 0x00001FC2);  // Copies of the above.
  bus_.write32(0x027FFC04, 0x00001FC2);
  bus_.write16(0x027FFC10, 0x5835);
  bus_.write16(0x027FFC40, 0x0001);      // Started from a cartridge.
  for (std::size_t i = 0; i < program_.header.size() && i < 0x170; ++i)
    bus_.write8(kHeaderCopy + static_cast<u32>(i), program_.header[i]);

  // The second processor's program starts alongside the main one, and has
  // the console's settings in place before the main program can ask for them.
  if (auto s = second_processor_.start_up(user_settings_); !s) return s;
  second_processor_.report_buttons(keypad_.second_processor_register(touched_));
  sound_driver_.start_up();

  for (const OverlayCode& overlay : program_.overlays)
    machine_.add_overlay(overlay.id, overlay.load_address, overlay.image.data(), overlay.image.size());
  // The main program, and the blocks its start-up code copies elsewhere: the
  // game changes some of that code as it runs.
  for (const rom::Arm9Block& block : rom::arm9_blocks(arm9, program_.arm9_load_address))
    machine_.add_program_code(block.address, arm9.data() + block.offset, block.size);

  // Processor: System mode with interrupts masked, and a stack for each of
  // the three modes a program uses.
  machine_.reset_cpu();
  ds::Cpu& c = machine_.cpu();
  ds::switch_mode(c, 0x12);
  c.r[13] = 0x03003F80;
  ds::switch_mode(c, 0x13);
  c.r[13] = 0x03003FC0;
  ds::switch_mode(c, 0x1F);
  c.r[13] = 0x03002F7C;
  c.r[12] = program_.arm9_entry;
  c.cpsr_ctrl = 0xDF;
  return {};
}

void Console::set_touch(bool touched, unsigned x, unsigned y) {
  touched_ = touched;
  second_processor_.set_touch(touched, x, y);
}

namespace {

// 64-bit FNV-1a over 8 bytes at a time: fast enough for every frame of a
// test run, and any changed byte changes it.
std::uint64_t hash_bytes(std::uint64_t h, const std::uint8_t* data, std::size_t size) {
  constexpr std::uint64_t kPrime = 0x100000001B3ull;
  std::size_t i = 0;
  for (; i + 8 <= size; i += 8) {
    std::uint64_t word = 0;
    std::memcpy(&word, data + i, 8);
    h = (h ^ word) * kPrime;
  }
  for (; i < size; ++i) h = (h ^ data[i]) * kPrime;
  return h;
}

}  // namespace

std::uint64_t Console::state_hash() {
  std::uint64_t h = 0xCBF29CE484222325ull;
  h = hash_bytes(h, bus_.main_memory(), Arm9Bus::kMainRamSize);
  VideoMemory& video = bus_.video_memory();
  for (unsigned bank = 0; bank < VideoMemory::kBanks; ++bank) {
    const std::vector<std::uint8_t>& contents = video.contents(static_cast<VideoMemory::Bank>(bank));
    h = hash_bytes(h, contents.data(), contents.size());
    const std::uint8_t control = video.control(static_cast<VideoMemory::Bank>(bank));
    h = hash_bytes(h, &control, 1);
  }
  h = hash_bytes(h, bus_.palette_memory(), 0x800);
  h = hash_bytes(h, bus_.sprite_memory(), 0x800);
  const ds::Cpu& cpu = machine_.cpu();
  h = hash_bytes(h, reinterpret_cast<const std::uint8_t*>(cpu.r), sizeof cpu.r);
  const std::uint8_t flags[5] = {cpu.N, cpu.Z, cpu.C, cpu.V, cpu.Q};
  h = hash_bytes(h, flags, sizeof flags);
  const std::uint32_t mode[2] = {cpu.cpsr_ctrl, cpu.spsr};
  h = hash_bytes(h, reinterpret_cast<const std::uint8_t*>(mode), sizeof mode);
  return h;
}

RunResult Console::run(std::uint64_t instruction_limit, std::uint64_t frame_limit) {
  stopped_ = false;
  stop_detail_.clear();
  frame_limit_ = frame_limit;
  frame_limit_reached_ = false;
  asked_to_end_ = false;
  machine_.set_instruction_limit(instruction_limit);
  accounted_instructions_ = machine_.executed();
  set_alarm();
  machine_.call_function(program_.arm9_entry, kResetVector);
  RunResult result;
  if (stopped_) {
    result.reason = StopReason::Unhandled;
    result.address = stop_address_;
    result.detail = stop_detail_;
  } else if (asked_to_end_) {
    result.reason = StopReason::Asked;
  } else if (reset_asked_) {
    result.reason = StopReason::Reset;
  } else if (frame_limit_reached_) {
    result.reason = StopReason::FrameLimit;
  } else if (machine_.instruction_limit_reached() && instruction_limit != 0) {
    result.reason = StopReason::InstructionLimit;
    result.address = limit_address_;
  } else {
    result.reason = StopReason::Returned;
  }
  return result;
}

void Console::catch_up() {
  frame_log::Scope frame_log_scope(frame_log::kOtherHardware);
  const std::uint64_t instructions = machine_.executed();
  const std::uint64_t passed = instructions - accounted_instructions_;
  accounted_instructions_ = instructions;
  if (passed != 0) timeline_.advance(passed * kCyclesPerInstruction);
  set_alarm();
}

void Console::set_alarm() {
  const Timeline::Time next = timeline_.next_event();
  if (next == Timeline::kNever) return;
  // Time not yet accounted for counts towards the event too.
  const std::uint64_t pending = machine_.executed() - accounted_instructions_;
  const Timeline::Time now = timeline_.now() + pending * kCyclesPerInstruction;
  const Timeline::Time wait = next > now ? next - now : 0;
  machine_.set_alarm(wait / kCyclesPerInstruction + 1);
}

void Console::alarm() { catch_up(); }

void Console::wait_for_interrupt() {
  frame_log::Scope frame_log_scope(frame_log::kOtherHardware);
  ++sleeps_;
  catch_up();
  const Timeline::Time began = timeline_.now();
  // What ends the sleep is a request from an enabled source; the master
  // switch and the processor's mask decide only whether it is then taken.
  while (!interrupts_.any_enabled_requested() && !machine_.stopped()) {
    const Timeline::Time next = timeline_.next_event();
    if (next == Timeline::kNever) {
      stop(0, "the processor is waiting for an interrupt and nothing is going to raise one");
      machine_.stop();
      return;
    }
    if (next - began > kLongestSleep) {
      stop(0, "the processor waited ten seconds of console time for an interrupt that did not come");
      machine_.stop();
      return;
    }
    timeline_.advance_to(next);
  }
  const Timeline::Time woke = timeline_.now();
  if (woke != last_wake_) {
    last_wake_ = woke;
    sleeps_without_time_ = 0;
  } else if (++sleeps_without_time_ >= kMostSleepsWithoutTime) {
    stop(0, "the program keeps waiting for an interrupt that is requested but never taken, and no time "
            "passes");
    machine_.stop();
    return;
  }
  set_alarm();
}

void Console::wait_for_geometry_room() {
  frame_log::Scope frame_log_scope(frame_log::kOtherHardware);
  catch_up();
  const Timeline::Time began = timeline_.now();
  // Room comes when the engine goes on after a swap, at the vertical blank.
  while (!geometry_.room() && !machine_.stopped()) {
    const Timeline::Time next = timeline_.next_event();
    if (next == Timeline::kNever || next - began > kLongestSleep) {
      stop(0, "the processor is waiting for room in the 3D engine's command queue, which does not come");
      machine_.stop();
      return;
    }
    timeline_.advance_to(next);
  }
  set_alarm();
}

u32 Console::exception_vectors() { return system_control_.high_vectors() ? 0xFFFF0000u : 0u; }

void Console::stop(u32 address, const std::string& what) {
  if (stopped_) return;  // Keep the first cause.
  stopped_ = true;
  stop_address_ = address;
  stop_detail_ = what;
}

// As GBATEK describes it for the main processor: the end of the data memory
// (with the program's stacks and the address of its interrupt handler) and
// the registers cleared, the three stacks at fixed places, the system
// coprocessor's control register set, and on to the entry point named in the
// copy of the ROM header. Nothing is loaded again: that is what the system
// service's reset is for (SecondProcessor::reset_asked()), which is what
// this game asks for when it is reset. That interrupts are masked then is
// taken from how a game is started, as nothing is said about it.
u32 Console::soft_reset(ds::Cpu& cpu) {
  const u32 entry = bus_.main_read(kHeaderCopy + 0x24, 4);
  if (!Arm9Bus::in_main_memory(entry)) {
    stop(0, "BIOS call SoftReset, with no entry point in main memory to start again at");
    machine_.stop();
    return entry;
  }
  const u32 data_memory = system_control_.read(9, 1, 0) & ~0xFFFu;
  for (u32 at = 0x3E00; at < 0x4000; at += 4) watched_bus_.write32(data_memory + at, 0);
  ds::switch_mode(cpu, 0x12);
  cpu.r[13] = 0x00803FA0;
  cpu.r[14] = cpu.spsr = 0;
  ds::switch_mode(cpu, 0x13);
  cpu.r[13] = 0x00803FC0;
  cpu.r[14] = cpu.spsr = 0;
  ds::switch_mode(cpu, 0x1F);
  cpu.r[13] = 0x00803EC0;
  for (int n = 0; n < 13; ++n) cpu.r[n] = 0;
  cpu.cpsr_ctrl |= 0xC0;
  system_control_.write(1, 0, 0, 0x00012078);
  cpu.r[14] = entry;
  return entry;
}

u32 Console::software_interrupt(ds::Cpu& cpu, u32 number, u32 return_address) {
  ++software_interrupts_[number];
  // The three calls that wait for an interrupt run as code on the processor
  // (bios_rom.S), because the program's interrupt handler runs in the middle
  // of them. The processor takes the software interrupt exception for real.
  if (number == 0x04 || number == 0x05 || number == 0x06) {
    machine_.enter_exception(0x13, return_address & ~1u, (return_address & 1u) != 0);
    return exception_vectors() + 0x08;
  }
  // So do the three that get what they unpack from functions of the program.
  if (number == 0x12 || number == 0x13 || number == 0x15) {
    machine_.enter_exception(0x13, return_address & ~1u, (return_address & 1u) != 0);
    return exception_vectors() + (kBiosUnpackVector - kBiosRomAddress);
  }
  if (number == 0x00) return soft_reset(cpu);
  const Bios::Result result = bios_.call(cpu, number);
  if (result.done) return return_address;
  // Carrying on with registers the call should have changed would only
  // produce nonsense further down, so the run ends here.
  const u32 size = (return_address & 1u) ? 2 : 4;
  stop((return_address & ~1u) - size, result.problem);
  machine_.stop();
  return return_address;
}

u32 Console::coprocessor_read(ds::Cpu&, int cp, int opc1, int crn, int crm, int opc2) {
  if (cp != 15 || opc1 != 0) {
    stop(0, "read of a coprocessor register that does not exist");
    machine_.stop();
    return 0;
  }
  return system_control_.read(crn, crm, opc2);
}

void Console::coprocessor_write(ds::Cpu&, int cp, int opc1, int crn, int crm, int opc2, u32 value) {
  if (cp != 15 || opc1 != 0) {
    stop(0, "write to a coprocessor register that does not exist");
    machine_.stop();
    return;
  }
  system_control_.write(crn, crm, opc2, value);
  if (system_control_.wait_requested()) {
    system_control_.clear_wait_request();
    wait_for_interrupt();
  }
}

void Console::unhandled(ds::Cpu&, u32 address, const char* what) {
  if (machine_.instruction_limit_reached()) {
    limit_address_ = address;
    return;
  }
  stop(address, what);
}

}  // namespace bd::nds
