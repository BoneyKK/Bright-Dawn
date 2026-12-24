// The console runs small hand-assembled programs. The words were produced
// with the same assembler as the guest tests; the source is beside each.
#include <cstdint>
#include <iterator>
#include <string>
#include <vector>

#include "codecs.h"
#include "nds/console.h"
#include "rom_builder.h"
#include "test.h"

namespace {

const TranslatedEntry kNoTranslations[] = {{0, nullptr, -1, nullptr, 0}};

bd::nds::Program program_of(const std::vector<std::uint32_t>& words) {
  bd::nds::Program program;
  program.arm9_load_address = 0x02000000;
  program.arm9_entry = 0x02000000;
  program.arm9.resize(words.size() * 4);
  for (std::size_t i = 0; i < words.size(); ++i) {
    for (int b = 0; b < 4; ++b) program.arm9[i * 4 + b] = static_cast<std::uint8_t>(words[i] >> (8 * b));
  }
  return program;
}

// What a game's start-up code does first, in miniature:
//   02000000  mov  r12, #0x04000000
//   02000004  str  r12, [r12, #0x208]      a hardware register
//   02000008  ldr  r0, =0x027E000A
//   0200000c  mcr  p15, 0, r0, c9, c1, 0   move the data memory
//   02000010  mov  r0, #0x13
//   02000014  msr  cpsr_c, r0              Supervisor mode
//   02000018  ldr  sp, =0x027E3FC0
//   0200001c  mov  r0, #0x12
//   02000020  msr  cpsr_c, r0              IRQ mode
//   02000024  ldr  sp, =0x027E3F80
//   02000028  mov  r0, #0x1F
//   0200002c  msr  cpsr_c, r0              System mode
//   02000030  ldr  sp, =0x027E3000
//   02000034  ldr  r1, =0x12345678
//   02000038  push {r1}                    into the data memory
//   0200003c  bl   helper
//   02000040  ldrh r5, [r12, #6]
//   02000044  b    .
//   02000048  helper: add r4, r1, #1
//   0200004c          bx  lr
//   02000050  the five constants
const std::vector<std::uint32_t> kStartUp = {
    0xE3A0C301, 0xE58CC208, 0xE59F0040, 0xEE090F11, 0xE3A00013, 0xE121F000, 0xE59FD034,
    0xE3A00012, 0xE121F000, 0xE59FD02C, 0xE3A0001F, 0xE121F000, 0xE59FD024, 0xE59F1024,
    0xE52D1004, 0xEB000001, 0xE1DC50B6, 0xEAFFFFFE, 0xE2814001, 0xE12FFF1E, 0x027E000A,
    0x027E3FC0, 0x027E3F80, 0x027E3000, 0x12345678};

}  // namespace

TEST(console_direct_boot_sets_the_firmware_state) {
  const bd::nds::Program program = program_of(kStartUp);
  bd::nds::Console console(program, kNoTranslations);
  CHECK(console.direct_boot().ok());
  ds::Cpu& c = console.machine().cpu();
  CHECK(ds::get_cpsr(c) == 0xDF);  // System mode, interrupts masked.
  CHECK(c.r[13] == 0x03002F7C);
  CHECK(c.r[12] == 0x02000000);
  CHECK(c.bank_r13[2] == 0x03003F80);  // IRQ mode's stack.
  CHECK(c.bank_r13[3] == 0x03003FC0);  // Supervisor mode's stack.
  CHECK(console.system_control().control() == 0x0005707D);
  CHECK(console.bus().read32(0x02000000) == 0xE3A0C301);  // The program is in memory.
  CHECK(console.bus().read32(0x027FF800) == 0x00001FC2);
  CHECK(console.bus().read16(0x027FFC40) == 0x0001);
  CHECK(console.bus().read8(0x04000300) == 0x01);
  CHECK(console.io().unmodelled().at(0x04000300).writes == 0);  // Set by the firmware, not the program.
}

TEST(console_direct_boot_leaves_the_user_settings_in_memory) {
  const bd::nds::Program program = program_of(kStartUp);
  bd::nds::Console console(program, kNoTranslations);
  CHECK(console.direct_boot().ok());
  // The defaults: English, and a network address that is not all zeros.
  CHECK(console.bus().read16(0x027FFC80) == 5);
  CHECK((console.bus().read16(0x027FFCE4) & 7) == 1);
  std::uint32_t address_bytes = 0;
  for (std::uint32_t i = 0; i < 6; ++i) address_bytes |= console.bus().read8(0x02FFFCF4 + i);
  CHECK(address_bytes != 0);

  bd::nds::UserSettings settings;
  settings.language = bd::nds::UserSettings::Language::French;
  settings.nickname = u"Isaac";
  bd::nds::Console french(program, kNoTranslations);
  french.set_user_settings(settings);
  CHECK(french.direct_boot().ok());
  CHECK((french.bus().read16(0x027FFCE4) & 7) == 2);
  CHECK(french.bus().read16(0x027FFC86) == 'I' && french.bus().read16(0x027FFC9A) == 5);

  settings.nickname = u"Far too long a name";
  bd::nds::Console invalid(program, kNoTranslations);
  invalid.set_user_settings(settings);
  CHECK(!invalid.direct_boot().ok());
}

TEST(console_starts_with_the_sound_on_and_silent) {
  //   02000000  b    .
  const bd::nds::Program program = program_of({0xEAFFFFFE});
  bd::nds::Console console(program, kNoTranslations);
  CHECK(console.direct_boot().ok());
  // As the second processor's sound program leaves the hardware: enabled,
  // master volume full, outputs from the mixer.
  CHECK(console.sound_hardware().read(bd::nds::SoundHardware::kControl, 2) == 0x807F);
  // A hundredth of a second (335,140 cycles, one per instruction): 327
  // output samples of 1,024 cycles, none with anything in it, and the sound
  // program has not had its first beat.
  CHECK(console.run(335140).reason == bd::nds::StopReason::InstructionLimit);
  console.timeline().refresh();
  CHECK(console.sound_hardware().statistics().samples == 327);
  CHECK(console.sound_hardware().statistics().samples_with_sound == 0);
  CHECK(console.sound_driver().statistics().beats == 0);
}

TEST(console_runs_dma_at_the_blanks_of_the_display) {
  //   02000000  b    .
  const bd::nds::Program program = program_of({0xEAFFFFFE});
  bd::nds::Console console(program, kNoTranslations);
  CHECK(console.direct_boot().ok());
  constexpr std::uint32_t kTable = 0x02100000, kPlace = 0x02200000, kOther = 0x02200100, kThird = 0x02200200;
  for (std::uint32_t i = 0; i < 600; ++i) console.bus().write16(kTable + 2 * i, static_cast<std::uint16_t>(i + 1));
  constexpr std::uint32_t kEnable = 0x80000000, kRepeat = 1u << 25, kFixedDestination = 2u << 21;
  constexpr std::uint32_t kAtVBlank = 1u << 27, kAtHBlank = 2u << 27;
  const auto run_to = [&](std::uint64_t time) {
    const std::uint64_t now = console.timeline().now();
    CHECK(console.run(time - now).reason == bd::nds::StopReason::InstructionLimit);
    console.timeline().refresh();
    CHECK(console.timeline().now() == time);
  };
  constexpr std::uint64_t kLine = 2130, kHBlank = 1536, kFrame = 263 * kLine;

  // Channel 0: at every horizontal blank, the next 16-bit value of the table
  // to one fixed place. Channel 1: once, three values. Channel 2: at every
  // vertical blank, one value.
  console.io().write(0x040000B0, 4, kTable);
  console.io().write(0x040000B4, 4, kPlace);
  console.io().write(0x040000B8, 4, kEnable | kAtHBlank | kRepeat | kFixedDestination | 1);
  CHECK(console.video_timing().watching_horizontal_blank());
  console.io().write(0x040000BC, 4, kTable + 0x200);
  console.io().write(0x040000C0, 4, kOther);
  console.io().write(0x040000C4, 4, kEnable | kAtHBlank | 3);
  console.io().write(0x040000C8, 4, kTable + 0x400);
  console.io().write(0x040000CC, 4, kThird);
  console.io().write(0x040000D0, 4, kEnable | kAtVBlank | kRepeat | kFixedDestination | 1);
  CHECK(console.dma().statistics().transfers == 0);

  run_to(kHBlank - 1);
  CHECK(console.dma().statistics().transfers == 0);
  run_to(kHBlank);
  CHECK(console.dma().statistics().transfers == 2);
  CHECK(console.bus().read16(kPlace) == 1);
  CHECK(console.bus().read16(kOther) == 0x101 && console.bus().read16(kOther + 4) == 0x103);
  // Channel 1 is finished; channel 0 goes on, a line at a time.
  CHECK((console.io().read(0x040000C4, 4) & kEnable) == 0);
  CHECK((console.io().read(0x040000B8, 4) & kEnable) != 0);
  run_to(kLine + kHBlank - 1);
  CHECK(console.bus().read16(kPlace) == 1);
  run_to(kLine + kHBlank);
  CHECK(console.bus().read16(kPlace) == 2);
  CHECK(console.bus().read16(kOther) == 0x101);

  // Line 191 is the last with a horizontal blank that counts. The vertical
  // blank begins with line 192.
  run_to(191 * kLine + kHBlank);
  CHECK(console.bus().read16(kPlace) == 192);
  CHECK(console.bus().read16(kThird) == 0);
  run_to(192 * kLine - 1);
  CHECK(console.bus().read16(kThird) == 0);
  run_to(192 * kLine);
  CHECK(console.bus().read16(kThird) == 0x201);
  run_to(kFrame + kHBlank - 1);
  CHECK(console.bus().read16(kPlace) == 192);
  CHECK(console.dma().statistics().transfers == 192 + 1 + 1);
  run_to(kFrame + kHBlank);
  CHECK(console.bus().read16(kPlace) == 193);

  // With channel 0 switched off nothing waits for the horizontal blank, and
  // after the next one it is no longer watched for.
  console.io().write(0x040000B8, 4, 0);
  run_to(kFrame + kLine + kHBlank);
  CHECK(console.bus().read16(kPlace) == 193);
  CHECK(!console.video_timing().watching_horizontal_blank());
  run_to(2 * kFrame);
  CHECK(console.bus().read16(kThird) == 0x202);
  CHECK(console.dma().statistics().transfers == 193 + 1 + 2);
}

TEST(console_runs_dma_in_step_with_the_display) {
  //   02000000  b    .
  const bd::nds::Program program = program_of({0xEAFFFFFE});
  bd::nds::Console console(program, kNoTranslations);
  CHECK(console.direct_boot().ok());
  // Every line: the line counter to the next place in memory.
  constexpr std::uint32_t kPlace = 0x02200000;
  console.io().write(0x040000B0, 4, 0x04000006);
  console.io().write(0x040000B4, 4, kPlace);
  console.io().write(0x040000B8, 4, 0x80000000 | (3u << 27) | (1u << 25) | (2u << 23) | 1);
  CHECK(console.run(263 * 2130).reason == bd::nds::StopReason::InstructionLimit);
  CHECK(console.dma().statistics().transfers == 192);
  CHECK(console.bus().read16(kPlace) == 2 && console.bus().read16(kPlace + 2 * 191) == 193);
  CHECK(console.bus().read16(kPlace + 2 * 192) == 0);
  CHECK((console.io().read(0x040000B8, 4) & 0x80000000) == 0);
}

TEST(console_makes_the_processor_wait_while_the_3d_queue_is_full) {
  //   02000000  b    .
  const bd::nds::Program program = program_of({0xEAFFFFFE});
  bd::nds::Console console(program, kNoTranslations);
  CHECK(console.direct_boot().ok());
  // After "swap buffers" the engine stands still until the vertical blank,
  // and what is sent meanwhile queues up: 256 entries and the four the
  // hardware has taken ahead.
  console.io().write(0x04000540, 4, 0);
  for (int i = 0; i < 260; ++i) console.io().write(0x04000440, 4, 1);
  CHECK(console.timeline().now() == 0);
  CHECK(!console.geometry().room());
  // The next write does not come back until there is room: at the vertical
  // blank, which begins with line 192.
  console.io().write(0x04000440, 4, 2);
  CHECK(console.timeline().now() == 192 * 2130);
  CHECK(console.geometry().statistics().waits_for_room == 1);
  CHECK(console.geometry().statistics().swaps == 1);
  CHECK(console.geometry().matrix_mode() == 2);
  CHECK(console.geometry().queued() == 0);
}

TEST(console_feeds_the_3d_queue_by_dma) {
  //   02000000  b    .
  const bd::nds::Program program = program_of({0xEAFFFFFE});
  bd::nds::Console console(program, kNoTranslations);
  CHECK(console.direct_boot().ok());
  constexpr std::uint32_t kList = 0x02100000;
  constexpr std::uint32_t kToQueue = 0x80000000 | (7u << 27) | (1u << 26) | (2u << 21);  // Words, to one place.
  // "Choose the matrix": 2.
  console.bus().write32(kList, 0x00000010);
  console.bus().write32(kList + 4, 2);
  console.io().write(0x040000B0, 4, kList);
  console.io().write(0x040000B4, 4, 0x04000400);
  console.io().write(0x040000B8, 4, kToQueue | 2);
  // The queue is less than half full, so the transfer runs at once.
  CHECK(console.geometry().matrix_mode() == 2);
  CHECK(console.dma().statistics().transfers == 1);
  CHECK((console.io().read(0x040000B8, 4) & 0x80000000) == 0);

  // With the queue half full or more, a transfer waits for it to drain.
  console.io().write(0x04000540, 4, 0);
  for (int i = 0; i < 132; ++i) console.io().write(0x04000440, 4, 1);
  CHECK(!console.geometry().less_than_half_full());
  console.bus().write32(kList + 4, 3);
  console.io().write(0x040000B8, 4, kToQueue | 2);
  CHECK(console.dma().statistics().transfers == 1);
  CHECK(console.run(192 * 2130 + 10).reason == bd::nds::StopReason::InstructionLimit);
  CHECK(console.dma().statistics().transfers == 2);
  CHECK(console.geometry().matrix_mode() == 3);
}

TEST(console_samples_the_touch_screen_at_regular_intervals) {
  //   02000000  b    .
  const bd::nds::Program program = program_of({0xEAFFFFFE});
  std::uint64_t first = 0;
  for (int time = 0; time < 2; ++time) {
    bd::nds::Console console(program, kNoTranslations);
    CHECK(console.direct_boot().ok());
    console.io().write(0x04000184, 2, 0x8000);
    console.io().write(0x04000188, 4, bd::nds::SecondProcessor::word(6, false, 0x02000000 | 0x0101));
    console.io().write(0x04000188, 4, bd::nds::SecondProcessor::word(6, false, 0x01010000 | 200));
    CHECK(console.io().read(0x04100000, 4) == bd::nds::SecondProcessor::group_answer(1, 0));
    // The touch of a frame is set at its vertical blank (line 192), so a
    // sample at line 200 of the same frame has it.
    std::vector<std::uint32_t> seen;
    console.on_frame = [&] {
      if (console.ipc().waiting_words() != 0) seen.push_back(console.bus().main_read(0x027FFFAA, 2));
      console.set_touch(true, static_cast<unsigned>(console.video_timing().frames()), 0);
      return true;
    };
    CHECK(console.run(0, 5).reason == bd::nds::StopReason::FrameLimit);
    CHECK((seen == std::vector<std::uint32_t>{0x10, 0x20, 0x30, 0x40}));
    CHECK(console.ipc().waiting_words() == 4);
    // The same every time.
    if (time == 0) first = console.state_hash();
    CHECK(console.state_hash() == first);
  }
}

TEST(console_draws_what_the_3d_engine_is_sent) {
  //   02000000  b    .
  const bd::nds::Program program = program_of({0xEAFFFFFE});
  bd::nds::Console console(program, kNoTranslations);
  CHECK(console.direct_boot().ok());
  bd::nds::Arm9Io& io = console.io();
  io.write(0x04000354, 2, 0x7FFF);       // Clear depth: the far side.
  io.write(0x040004A4, 4, 0x001F00C0);   // Polygon attributes: both sides, solid.
  io.write(0x04000500, 4, 0);            // Begin: triangles.
  io.write(0x04000480, 4, 0x001F);       // Colour: red.
  // The lower left half of the screen: the corners of the view are at one
  // unit, 0x040 in a vertex of ten bits a coordinate.
  io.write(0x04000490, 4, 0x3C0u | 0x040u << 10);  // (-1, 1): top left.
  io.write(0x04000490, 4, 0x3C0u | 0x3C0u << 10);  // (-1, -1): bottom left.
  io.write(0x04000490, 4, 0x040u | 0x3C0u << 10);  // (1, -1): bottom right.
  CHECK(io.read(0x04000604, 4) == 0x00030001);
  io.write(0x04000540, 4, 0);            // Swap buffers.
  // One instruction is one cycle here: run to past the vertical blank.
  CHECK(console.run(192 * 2130 + 10).reason == bd::nds::StopReason::InstructionLimit);
  CHECK(console.geometry().statistics().swaps == 1);
  const bd::nds::PolygonRenderer::Image& image =
      console.polygon_renderer().draw(console.geometry().finished(), console.bus().video_memory());
  const auto at = [&](int x, int y) { return image[static_cast<std::size_t>(y * 256 + x)]; };
  const std::uint32_t red = 63u | 63u << 18;
  CHECK(at(0, 0) == red && at(0, 191) == red && at(100, 150) == red);
  CHECK(at(255, 0) == 0 && at(150, 50) == 0);

  // The drawing half's control register tells when a frame was too full,
  // until the program writes the flag back.
  CHECK(io.read(0x04000060, 2) == 0);
  io.write(0x04000500, 4, 0);
  for (int i = 0; i < 2049 * 3; ++i) io.write(0x04000490, 4, i % 3 == 0 ? 0u : i % 3 == 1 ? 0x020u : 0x020u << 10);
  CHECK(io.read(0x04000604, 4) == 0x18000800);
  CHECK(io.read(0x04000060, 2) == 0x2000);
  io.write(0x04000060, 2, 0x2000);
  CHECK(io.read(0x04000060, 2) == 0);
}

TEST(console_has_buttons_that_are_not_held) {
  // A program that reads the button register and stops:
  //   02000000  mov  r0, #0x04000000
  //   02000004  add  r0, r0, #0x130
  //   02000008  ldrh r4, [r0]
  //   0200000c  b    .
  const bd::nds::Program program = program_of({0xE3A00301, 0xE2800E13, 0xE1D040B0, 0xEAFFFFFE});
  bd::nds::Console console(program, kNoTranslations);
  CHECK(console.direct_boot().ok());
  CHECK(console.bus().read16(0x027FFFA8) == 0x2C00);  // X, Y and the lid, from the second processor.
  CHECK(console.run(100).reason == bd::nds::StopReason::InstructionLimit);
  CHECK(console.machine().cpu().r[4] == 0x03FF);
  CHECK(console.io().unmodelled().empty());

  // Held buttons show in both places, at once.
  bd::nds::Console held(program, kNoTranslations);
  CHECK(held.direct_boot().ok());
  held.keypad().set_held((1u << static_cast<unsigned>(bd::nds::Button::Start)) |
                         (1u << static_cast<unsigned>(bd::nds::Button::X)));
  CHECK(held.bus().read16(0x027FFFA8) == 0x2800);
  CHECK(held.run(100).reason == bd::nds::StopReason::InstructionLimit);
  CHECK(held.machine().cpu().r[4] == 0x03F7);
  held.keypad().set_lid_closed(true);
  CHECK(held.bus().read16(0x027FFFA8) == 0xA800);

  // Buttons held before the program starts are there when it starts.
  bd::nds::Console early(program, kNoTranslations);
  early.keypad().set_held(1u << static_cast<unsigned>(bd::nds::Button::Y));
  CHECK(early.direct_boot().ok());
  CHECK(early.bus().read16(0x027FFFA8) == 0x2400);
}

TEST(console_direct_boot_rejects_a_program_that_does_not_fit) {
  bd::nds::Program program = program_of(kStartUp);
  program.arm9_load_address = 0x023FFFF0;
  bd::nds::Console console(program, kNoTranslations);
  CHECK(!console.direct_boot().ok());
  program.arm9_load_address = 0x01FF8000;
  bd::nds::Console other(program, kNoTranslations);
  CHECK(!other.direct_boot().ok());
}

TEST(console_direct_boot_copies_the_header_and_clears_the_compression_field) {
  bd_test::RomSpec spec;  // Its ARM9 program is compressed and has start-up parameters.
  const bd_test::BuiltRom built = bd_test::build_rom(spec);
  auto rom = bd::rom::Rom::from_bytes(built.image);
  CHECK(rom.ok());
  if (!rom) return;
  CHECK(rom.value().module_params().has_value());
  if (!rom.value().module_params()) return;
  CHECK(rom.value().module_params()->compressed_static_end != 0);
  auto program = bd::nds::program_from_rom(rom.value());
  CHECK(program.ok());
  if (!program) return;
  bd::nds::Console console(program.value(), kNoTranslations);
  CHECK(console.direct_boot().ok());

  const auto params = bd::rom::find_module_params(program.value().arm9);
  CHECK(params.has_value());
  if (!params) return;
  const std::uint32_t base = program.value().arm9_load_address + params->offset;
  CHECK(console.bus().read32(base + 0x14) == 0);                     // "Not compressed."
  CHECK(console.bus().read32(base + 0x18) == params->sdk_version);   // Its neighbours are untouched.
  CHECK(console.bus().read32(base + 0x10) == params->static_bss_end);
  // The header copy, byte for byte.
  bool same = true;
  for (std::uint32_t i = 0; i < 0x170; ++i) same = same && console.bus().read8(0x027FFE00 + i) == built.image[i];
  CHECK(same);
}

TEST(console_runs_start_up_code) {
  const bd::nds::Program program = program_of(kStartUp);
  bd::nds::Console console(program, kNoTranslations);
  CHECK(console.direct_boot().ok());
  const bd::nds::RunResult result = console.run(1000);
  CHECK(result.reason == bd::nds::StopReason::InstructionLimit);
  CHECK(result.address == 0x02000044);  // In its final loop.

  ds::Cpu& c = console.machine().cpu();
  CHECK((ds::get_cpsr(c) & 0x1F) == 0x1F);
  CHECK(c.r[13] == 0x027E2FFC);
  CHECK(c.r[4] == 0x12345679);  // The helper ran and returned.
  CHECK(c.bank_r13[2] == 0x027E3F80);
  CHECK(c.bank_r13[3] == 0x027E3FC0);
  // The data memory moved, and the push went into it.
  CHECK(console.system_control().read(9, 1, 0) == 0x027E000A);
  CHECK(console.bus().read32(0x027E2FFC) == 0x12345678);
  CHECK(console.bus().read32(0x023E2FFC) == 0);  // Not into the main memory under it.
  // The write to the interrupt master switch reached the interrupt
  // controller (bit 0 of what was written is clear), and the line counter
  // was read: after 17 instructions the display is still on its first line.
  CHECK(!console.interrupts().master());
  CHECK(console.io().unmodelled().empty());
  CHECK(c.r[5] == 0);
  CHECK(console.software_interrupts().empty());
  CHECK(console.machine().statistics().interpreted_instructions == 1000);
}

TEST(console_performs_bios_calls) {
  //   02000000  mov r0, #16
  //   02000004  svc 0x0D0000     the square root
  //   02000008  add r0, r0, #1
  //   0200000c  b   .
  const bd::nds::Program program = program_of({0xE3A00010, 0xEF0D0000, 0xE2800001, 0xEAFFFFFE});
  bd::nds::Console console(program, kNoTranslations);
  CHECK(console.direct_boot().ok());
  const bd::nds::RunResult result = console.run(1000);
  CHECK(result.reason == bd::nds::StopReason::InstructionLimit);
  CHECK(result.address == 0x0200000C);
  CHECK(console.software_interrupts().at(0x0D) == 1);
  CHECK(console.machine().cpu().r[0] == 5);
}

TEST(console_stops_at_a_bios_call_that_is_not_implemented) {
  //   02000000  mov r0, #1
  //   02000004  svc 0x2A0000     no such call
  //   02000008  mov r0, #2
  //   0200000c  b   .
  const bd::nds::Program program = program_of({0xE3A00001, 0xEF2A0000, 0xE3A00002, 0xEAFFFFFE});
  bd::nds::Console console(program, kNoTranslations);
  CHECK(console.direct_boot().ok());
  const bd::nds::RunResult result = console.run(1000);
  CHECK(result.reason == bd::nds::StopReason::Unhandled);
  CHECK(result.address == 0x02000004);
  CHECK(result.detail.find("BIOS call") != std::string::npos);
  CHECK(console.software_interrupts().at(0x2A) == 1);
  CHECK(console.machine().cpu().r[0] == 1);  // Nothing after it ran.
  CHECK(console.machine().statistics().interpreted_instructions == 1);
}

namespace {

// A BIOS call that unpacks data the program's functions hand it:
//   02000000  svc 0x..0000
//   02000004  b   .
//   02000008  open:    mov r3, #0x02200000; stmia r3, {r0-r2}; ldr r0, [r0]
//                      mvn r1, #0; mvn r2, #0; mvn r3, #0; mvn r12, #0; bx lr
//   02000028  close:   ldr r3, =0x0220000C; str r0, [r3]; ldr r0, [r3, #4]; bx lr
//   02000038  word_at: ldr r0, [r0]
//                      mvn r1, #0; mvn r2, #0; mvn r3, #0; mvn r12, #0; bx lr
//   02000050  byte_at: (Thumb) ldrb r0, [r0]; movs r1, #255; movs r2, #255; movs r3, #255; bx lr
std::vector<std::uint32_t> unpacking(std::uint32_t number) {
  return {0xEF000000 | (number << 16), 0xEAFFFFFE, 0xE3A03622, 0xE8830007, 0xE5900000, 0xE3E01000, 0xE3E02000,
          0xE3E03000, 0xE3E0C000, 0xE12FFF1E, 0xE59F302C, 0xE5830000, 0xE5930004, 0xE12FFF1E, 0xE5900000,
          0xE3E01000, 0xE3E02000, 0xE3E03000, 0xE3E0C000, 0xE12FFF1E, 0x21FF7800, 0x23FF22FF, 0x46C04770,
          0x0220000C};
}

struct Unpacking {
  static constexpr std::uint32_t kPacked = 0x02100000, kResult = 0x02180000, kFunctions = 0x02200020,
                                 kBuffer = 0x02200100, kNotes = 0x02200000;
  bd::nds::Program program;
  bd::nds::Console console;
  bd::nds::RunResult result;
  explicit Unpacking(std::uint32_t number, const TranslatedEntry* translated = kNoTranslations)
      : program(program_of(unpacking(number))), console(program, translated) {
    CHECK(console.direct_boot().ok());
    const std::uint32_t functions[5] = {0x02000008, 0x02000028, 0x02000051, 0, 0x02000038};
    for (std::uint32_t i = 0; i < 5; ++i) console.bus().write32(kFunctions + 4 * i, functions[i]);
    for (std::uint32_t i = 0; i < 0x4000; ++i) console.bus().write8(kResult + i, 0xEE);
  }
  void run(const std::vector<std::uint8_t>& packed) {
    for (std::size_t i = 0; i < packed.size(); ++i)
      console.bus().write8(kPacked + static_cast<std::uint32_t>(i), packed[i]);
    ds::Cpu& cpu = console.machine().cpu();
    cpu.r[0] = kPacked;
    cpu.r[1] = kResult;
    cpu.r[2] = kBuffer;
    cpu.r[3] = kFunctions;
    for (std::uint32_t n = 4; n < 12; ++n) cpu.r[n] = 0x11111111 * n;
    result = console.run(1000000);
  }
  std::vector<std::uint8_t> unpacked(std::size_t size) {
    std::vector<std::uint8_t> bytes(size);
    for (std::size_t i = 0; i < size; ++i) bytes[i] = console.bus().read8(kResult + static_cast<std::uint32_t>(i));
    return bytes;
  }
  // The call came back, as a function's call does: the registers a caller
  // counts on, the mode, the stacks.
  bool came_back() {
    const ds::Cpu& cpu = console.machine().cpu();
    bool good = result.reason == bd::nds::StopReason::InstructionLimit && result.address == 0x02000004;
    for (std::uint32_t n = 4; n < 12; ++n) good = good && cpu.r[n] == 0x11111111 * n;
    return good && cpu.r[13] == 0x03002F7C && cpu.bank_r13[3] == 0x03003FC0 && cpu.cpsr_ctrl == 0xDF;
  }
  std::uint32_t r0() { return console.machine().cpu().r[0]; }
  std::uint32_t note(std::uint32_t n) { return console.bus().read32(kNotes + 4 * n); }
};

// Sixteen values of four bits in a tree with every branch as long as the
// others, the values in a mixed order, and `raw` as its codes.
std::vector<std::uint8_t> huffman_packed(const std::vector<std::uint8_t>& raw) {
  const auto value = [](unsigned leaf) { return (leaf * 7 + 3) & 15; };
  std::vector<std::uint8_t> packed = {0x24, static_cast<std::uint8_t>(raw.size()),
                                      static_cast<std::uint8_t>(raw.size() >> 8), 0, 15};
  // Nodes in rows from the root: node n is at n + 1 from the size byte and
  // its children at 2n + 2 and 2n + 3. The last sixteen are the values.
  for (unsigned n = 0; n < 31; ++n) {
    if (n >= 15) {
      packed.push_back(static_cast<std::uint8_t>(value(n - 15)));
    } else {
      const unsigned offset = (2 * n - ((n + 1) & ~1u)) / 2;
      packed.push_back(static_cast<std::uint8_t>(offset | (n >= 7 ? 0xC0 : 0)));
    }
  }
  std::uint32_t word = 0, bits = 0;
  for (std::uint8_t byte : raw) {
    for (unsigned nibble : {byte & 15u, static_cast<unsigned>(byte >> 4)}) {
      unsigned leaf = 0;
      while (value(leaf) != nibble) ++leaf;
      word = (word << 4) | leaf;
      if ((bits += 4) != 32) continue;
      for (int b = 0; b < 4; ++b) packed.push_back(static_cast<std::uint8_t>(word >> (8 * b)));
      word = bits = 0;
    }
  }
  return packed;
}

}  // namespace

TEST(console_unpacks_lz77_from_the_program_s_functions) {
  // (Without runs at distance 1, which this call cannot do: see below.)
  std::vector<std::uint8_t> raw;
  for (int i = 0; i < 3000; ++i) raw.push_back(static_cast<std::uint8_t>("abcabcabcd"[i % 10] + (i / 700)));
  Unpacking u(0x12);
  u.run(bd_test::lz10_compress(raw));
  CHECK(u.came_back());
  CHECK(u.r0() == 3000);
  CHECK(u.unpacked(3000) == raw);
  CHECK(u.console.bus().read8(Unpacking::kResult + 3000) == 0xEE);
  // "Open" was given the call's arguments, "close" how far it had read.
  CHECK(u.note(0) == Unpacking::kPacked && u.note(1) == Unpacking::kResult && u.note(2) == Unpacking::kBuffer);
  CHECK(u.note(3) > Unpacking::kPacked + 4 && u.note(3) <= Unpacking::kPacked + bd_test::lz10_compress(raw).size());
  CHECK(u.console.software_interrupts().at(0x12) == 1);
}

TEST(console_unpacks_lz77_in_halves_of_a_word) {
  // 'A', then three bytes from distance 1. The first of a pair of bytes is
  // not in memory yet when the second is read from there: what was there
  // before is, as on the console (GBATEK).
  Unpacking u(0x12);
  u.run({0x10, 4, 0, 0, 0x40, 'A', 0x00, 0x00});
  CHECK(u.came_back());
  CHECK((u.unpacked(5) == std::vector<std::uint8_t>{'A', 0xEE, 0xEE, 0xEE, 0xEE}));
  // At distance 2 all is there. An odd size leaves the byte after it alone.
  Unpacking v(0x12);
  v.run({0x10, 7, 0, 0, 0x20, 'A', 'B', 0x20, 0x01});
  CHECK(v.came_back());
  CHECK(v.r0() == 7);
  CHECK((v.unpacked(8) == std::vector<std::uint8_t>{'A', 'B', 'A', 'B', 'A', 'B', 'A', 0xEE}));
}

TEST(console_unpacks_run_length_from_the_program_s_functions) {
  Unpacking u(0x15);
  u.run({0x30, 13, 0, 0, 0x82, 'A', 0x02, 'x', 'y', 'z', 0x81, 'Z', 0x00, 'Q'});
  CHECK(u.came_back());
  CHECK(u.r0() == 13);
  CHECK((u.unpacked(14) == std::vector<std::uint8_t>{'A', 'A', 'A', 'A', 'A', 'x', 'y', 'z', 'Z', 'Z', 'Z', 'Z', 'Q',
                                                     0xEE}));
  CHECK(u.note(3) == Unpacking::kPacked + 14);
  // A run past the declared size is cut off there; a size of zero is nothing.
  Unpacking v(0x15);
  v.run({0x30, 2, 0, 0, 0x85, 'Q'});
  CHECK(v.came_back());
  CHECK((v.unpacked(4) == std::vector<std::uint8_t>{'Q', 'Q', 0xEE, 0xEE}));
  Unpacking w(0x15);
  w.run({0x30, 0, 0, 0, 0x85, 'Q'});
  CHECK(w.came_back());
  CHECK(w.r0() == 0 && w.unpacked(1)[0] == 0xEE);
}

TEST(console_unpacks_huffman_from_the_program_s_functions) {
  // GBATEK's example: "Huff" in six bits, 10-11-0-0, the root's first child
  // the value 'f' and its second a node with 'H' and 'u'.
  Unpacking u(0x13);
  u.run({0x28, 4, 0, 0, 3, 0x80, 'f', 0xC0, 'H', 'u', 0, 0, 0, 0, 0, 0xB0});
  CHECK(u.came_back());
  CHECK(u.r0() == 4);
  CHECK((u.unpacked(5) == std::vector<std::uint8_t>{'H', 'u', 'f', 'f', 0xEE}));
  CHECK(u.note(3) == Unpacking::kPacked + 16);
  // Units of four bits, over many words, and a tree of several rows.
  const std::vector<std::uint8_t> raw = bd_test::sample_data(1000, 5);
  Unpacking v(0x13);
  v.run(huffman_packed(raw));
  CHECK(v.came_back());
  CHECK(v.r0() == 1000);
  CHECK(v.unpacked(1000) == raw);
  CHECK(v.unpacked(1001)[1000] == 0xEE);
}

TEST(console_unpacking_gives_up_when_the_program_s_functions_say_so) {
  // "Open" returns a negative number: that comes back, nothing is written and
  // "close" is not called.
  Unpacking u(0x15);
  u.run({0xFE, 0xFF, 0xFF, 0xFF, 0x85, 'Q'});
  CHECK(u.came_back());
  CHECK(u.r0() == 0xFFFFFFFE && u.unpacked(1)[0] == 0xEE && u.note(3) == 0);
  // "Close" does: the data is there, and its number comes back.
  Unpacking v(0x15);
  v.console.bus().write32(Unpacking::kNotes + 0x10, 0xFFFFFFFD);
  v.run({0x30, 4, 0, 0, 0x81, 'Q'});
  CHECK(v.came_back());
  CHECK(v.r0() == 0xFFFFFFFD && v.unpacked(4)[3] == 'Q');
  // There is no "close".
  Unpacking w(0x15);
  w.console.bus().write32(Unpacking::kFunctions + 4, 0);
  w.run({0x30, 4, 0, 0, 0x81, 'Q'});
  CHECK(w.came_back());
  CHECK(w.r0() == 4 && w.note(3) == 0);
}

namespace {

// The program above as translated code: the call, then the branch.
void unpacks(ds::Cpu& c) {
  if (ds::swi(c, 0x15u, 0x02000004u)) return;
  c.r[8] = c.r[0];  // Back here, natively, with the result.
  ds::jump(c, 0x02000004u);
}
const TranslatedEntry kUnpacks[] = {{0x02000000, unpacks, -1, nullptr, 0}, {0, nullptr, -1, nullptr, 0}};

}  // namespace

TEST(console_unpacks_for_translated_code) {
  Unpacking u(0x15, kUnpacks);
  u.run({0x30, 5, 0, 0, 0x82, 'A'});
  CHECK(u.result.reason == bd::nds::StopReason::InstructionLimit && u.result.address == 0x02000004);
  CHECK(u.console.machine().cpu().r[8] == 5);
  CHECK((u.unpacked(6) == std::vector<std::uint8_t>{'A', 'A', 'A', 'A', 'A', 0xEE}));
}

TEST(console_soft_reset_starts_the_program_again) {
  //   02000000  svc 0x000000
  //   02000004  b   .
  //   02000008  again: mrs r0, cpsr; b .          the entry point in the header's copy
  const bd::nds::Program program = program_of({0xEF000000, 0xEAFFFFFE, 0xE10F0000, 0xEAFFFFFE});
  bd::nds::Console console(program, kNoTranslations);
  CHECK(console.direct_boot().ok());
  console.bus().write32(0x027FFE24, 0x02000008);
  console.bus().write32(0x03003DFC, 0x12345678);
  console.bus().write32(0x03003E00, 0x12345678);
  console.bus().write32(0x03003FFC, 0x12345678);
  ds::Cpu& cpu = console.machine().cpu();
  for (int n = 0; n < 13; ++n) cpu.r[n] = 0xBAD;
  cpu.bank_r14[2] = cpu.bank_r14[3] = cpu.bank_spsr[2] = cpu.bank_spsr[3] = 0xBAD;
  const bd::nds::RunResult result = console.run(1000);
  CHECK(result.reason == bd::nds::StopReason::InstructionLimit && result.address == 0x0200000C);
  CHECK((cpu.r[0] & 0xFF) == 0xDF);  // System mode, interrupts masked.
  for (int n = 1; n < 13; ++n) CHECK(cpu.r[n] == 0);
  CHECK(cpu.r[13] == 0x00803EC0 && cpu.r[14] == 0x02000008);
  CHECK(cpu.bank_r13[2] == 0x00803FA0 && cpu.bank_r13[3] == 0x00803FC0);
  CHECK(cpu.bank_r14[2] == 0 && cpu.bank_r14[3] == 0 && cpu.bank_spsr[2] == 0 && cpu.bank_spsr[3] == 0);
  CHECK(console.system_control().control() == 0x00012078);
  // The data memory's last 0x200 bytes are cleared, and only they.
  CHECK(console.bus().read32(0x03003DFC) == 0x12345678);
  CHECK(console.bus().read32(0x03003E00) == 0 && console.bus().read32(0x03003FFC) == 0);
}

TEST(console_soft_reset_without_an_entry_point_ends_the_run) {
  const bd::nds::Program program = program_of({0xEF000000, 0xEAFFFFFE});  // No header with it.
  bd::nds::Console console(program, kNoTranslations);
  CHECK(console.direct_boot().ok());
  const bd::nds::RunResult result = console.run(1000);
  CHECK(result.reason == bd::nds::StopReason::Unhandled);
  CHECK(result.detail.find("SoftReset") != std::string::npos);
}

TEST(console_reports_a_program_that_returns) {
  //   02000000  mov r0, #7
  //   02000004  bx  lr
  const bd::nds::Program program = program_of({0xE3A00007, 0xE12FFF1E});
  bd::nds::Console console(program, kNoTranslations);
  CHECK(console.direct_boot().ok());
  const bd::nds::RunResult result = console.run(1000);
  CHECK(result.reason == bd::nds::StopReason::Returned);
  CHECK(console.machine().cpu().r[0] == 7);
}

TEST(console_stops_at_an_undefined_instruction) {
  //   02000000  mov r0, #7
  //   02000004  an undefined instruction
  const bd::nds::Program program = program_of({0xE3A00007, 0xE7F000F0});
  bd::nds::Console console(program, kNoTranslations);
  CHECK(console.direct_boot().ok());
  const bd::nds::RunResult result = console.run(1000);
  CHECK(result.reason == bd::nds::StopReason::Unhandled);
  CHECK(result.address == 0x02000004);
  CHECK(result.detail.find("undefined instruction") != std::string::npos);
  // The processor is left as it was before the instruction: in the mode the
  // program runs in, not the one the exception would have entered, with the
  // earlier instruction's result, and the undefined mode's registers as
  // they were.
  const ds::Cpu& cpu = console.machine().cpu();
  CHECK((cpu.cpsr_ctrl & 0x1Fu) == 0x1Fu);
  CHECK(cpu.r[0] == 7);
  CHECK(cpu.bank_r14[5] == 0 && cpu.bank_spsr[5] == 0);
}

namespace {

// A program for the interrupt tests. It installs a handler, enables the
// vertical blank interrupt and then does one of eight things, chosen by r7:
//
//   0  counts in a loop                       4  calls Halt in a loop
//   1  sleeps (system coprocessor) in a loop  5  waits for an interrupt that never comes
//   2  calls VBlankIntrWait in a loop         6  as 0, in Thumb state
//   3  as 2, in Thumb state                   7  as 1, with no interrupt enabled
//
// Each loop adds one to r8 per round (r8, because the BIOS calls leave it
// alone even while they are waiting). The handler acknowledges the
// interrupt, records it where IntrWait looks, and adds one to the word at
// 0x02001000.
//
//   02000000  mov r0, #0x04000000; ldr r1, =handler; ldr r2, =0x03003FFC; str r1, [r2]
//   02000010  mov r1, #8; strh r1, [r0, #4]            vertical blank interrupt on
//   02000018  add r2, r0, #0x200; mov r1, #1; cmp r7, #7; moveq r1, #0
//   02000028  str r1, [r2, #0x10]                      enable register
//   0200002c  mov r1, #1; str r1, [r2, #8]             master switch
//   02000034  mov r1, #0x1F; msr cpsr_c, r1            System mode, interrupts unmasked
//   0200003c  mov r8, #0; add pc, pc, r7, lsl #2; nop; eight branches
//   02000068  busy:        add r8, r8, #1; b busy
//   02000070  sleep:       mov r0, #0; mcr p15, 0, r0, c7, c0, 4; add r8, r8, #1; b sleep
//   02000080  vblank_wait: svc 0x050000; add r8, r8, #1; b vblank_wait
//   0200008c  halt_call:   svc 0x060000; add r8, r8, #1; b halt_call
//   02000098  wait_other:  mov r0, #1; mov r1, #2; svc 0x040000; add r8, r8, #1; b wait_other
//   020000ac  two jumps into Thumb state
//   020000bc  t_wait (Thumb): svc 5; movs r0, #1; add r8, r0; b t_wait
//   020000c4  t_busy (Thumb): movs r0, #1; add r8, r0; b t_busy
//   020000cc  handler: mov r0, #0x04000000; add r0, r0, #0x200; ldr r1, [r0, #0x14]; str r1, [r0, #0x14]
//             ldr r2, =0x03003FF8; ldr r3, [r2]; orr r3, r3, r1; str r3, [r2]
//             ldr r2, =0x02001000; ldr r3, [r2]; add r3, r3, #1; str r3, [r2]; bx lr
const std::vector<std::uint32_t> kInterrupts = {
    0xE3A00301, 0xE59F10F4, 0xE59F20F4, 0xE5821000, 0xE3A01008, 0xE1C010B4, 0xE2802C02,
    0xE3A01001, 0xE3570007, 0x03A01000, 0xE5821010, 0xE3A01001, 0xE5821008, 0xE3A0101F,
    0xE121F001, 0xE3A08000, 0xE08FF107, 0xE1A00000, 0xEA000006, 0xEA000007, 0xEA00000A,
    0xEA000014, 0xEA00000B, 0xEA00000D, 0xEA000013, 0xEA000001, 0xE2888001, 0xEAFFFFFD,
    0xE3A00000, 0xEE070F90, 0xE2888001, 0xEAFFFFFB, 0xEF050000, 0xE2888001, 0xEAFFFFFC,
    0xEF060000, 0xE2888001, 0xEAFFFFFC, 0xE3A00001, 0xE3A01002, 0xEF040000, 0xE2888001,
    0xEAFFFFFA, 0xE28F0009, 0xE12FFF10, 0xE28F0009, 0xE12FFF10, 0x2001DF05, 0xE7FB4480,
    0x44802001, 0x0000E7FC, 0xE3A00301, 0xE2800C02, 0xE5901014, 0xE5801014, 0xE59F2024,
    0xE5923000, 0xE1833001, 0xE5823000, 0xE59F2018, 0xE5923000, 0xE2833001, 0xE5823000,
    0xE12FFF1E, 0x020000CC, 0x03003FFC, 0x03003FF8, 0x02001000,
};

// When the fourth vertical blank begins: line 192 of the first frame, and
// three whole frames more.
constexpr std::uint64_t kFourthVerticalBlank = 192 * 2130 + 3 * (263 * 2130);

struct InterruptRun {
  bd::nds::Program program = program_of(kInterrupts);
  bd::nds::Console console{program, kNoTranslations};
  bd::nds::RunResult result;
  // Runs variant `variant` until the fourth vertical blank begins. Three
  // have been and gone by then; the run stops before the fourth is taken.
  explicit InterruptRun(std::uint32_t variant, std::uint64_t frames = 4) {
    if (!console.direct_boot().ok()) return;
    console.machine().cpu().r[7] = variant;
    console.machine().cpu().r[9] = 0xC0FFEE;  // Something for the handler to leave alone.
    result = console.run(50000000, frames);
  }
  std::uint32_t handled() { return console.bus().read32(0x02001000); }
  std::uint32_t rounds() { return console.machine().cpu().r[8]; }
};

}  // namespace

TEST(console_takes_interrupts_in_a_busy_program) {
  InterruptRun run(0);
  CHECK(run.result.reason == bd::nds::StopReason::FrameLimit);
  CHECK(run.handled() == 3);
  CHECK(run.console.machine().statistics().interrupts_taken == 3);
  CHECK(run.console.video_timing().frames() == 4);
  CHECK(run.console.sleeps() == 0);
  // The loop ran all the while. A round is two instructions and the run is
  // 2,089,530 cycles long at one instruction per cycle.
  CHECK(run.rounds() > 1040000 && run.rounds() < 1045000);
  // The interrupted program's registers came back as they were.
  CHECK(run.console.machine().cpu().r[9] == 0xC0FFEE);
  CHECK((ds::get_cpsr(run.console.machine().cpu()) & 0xFF) == 0x1F);
  CHECK(run.console.io().unmodelled().empty());
}

TEST(console_takes_interrupts_in_thumb_state) {
  InterruptRun run(6);
  CHECK(run.result.reason == bd::nds::StopReason::FrameLimit);
  CHECK(run.handled() == 3);
  CHECK(run.rounds() > 693000 && run.rounds() < 697000);  // Three instructions a round here.
}

TEST(console_sleeps_until_an_interrupt) {
  InterruptRun run(1);
  CHECK(run.result.reason == bd::nds::StopReason::FrameLimit);
  CHECK(run.handled() == 3);
  CHECK(run.rounds() == 3);  // One round per interrupt: asleep in between.
  CHECK(run.console.sleeps() == 4);
  // Time jumped from one vertical blank to the next: the run ends exactly
  // when the fourth begins.
  CHECK(run.console.timeline().now() == kFourthVerticalBlank);
  CHECK(run.console.machine().statistics().interpreted_instructions < 200);
}

TEST(console_bios_calls_that_wait) {
  for (std::uint32_t variant : {2u, 3u, 4u}) {  // VBlankIntrWait in ARM and Thumb, Halt.
    InterruptRun run(variant);
    CHECK(run.result.reason == bd::nds::StopReason::FrameLimit);
    CHECK(run.handled() == 3);
    CHECK(run.rounds() == 3);
    CHECK(run.console.timeline().now() == kFourthVerticalBlank);
    CHECK(run.console.software_interrupts().at(variant == 4 ? 6 : 5) == 4);
    CHECK(run.console.machine().cpu().r[9] == 0xC0FFEE);
  }
}

TEST(console_interrupt_wait_ignores_other_interrupts) {
  // IntrWait for an interrupt that never comes: the vertical blank interrupts
  // are handled meanwhile, and the call does not return.
  InterruptRun run(5);
  CHECK(run.result.reason == bd::nds::StopReason::FrameLimit);
  CHECK(run.handled() == 3);
  CHECK(run.rounds() == 0);
  CHECK(run.console.software_interrupts().at(4) == 1);
}

TEST(console_gives_up_on_a_sleep_that_never_ends) {
  // No interrupt is enabled, so nothing can wake the processor.
  InterruptRun run(7, 0);
  CHECK(run.result.reason == bd::nds::StopReason::Unhandled);
  CHECK(run.result.detail.find("ten seconds") != std::string::npos);
  CHECK(run.handled() == 0 && run.rounds() == 0);
  // It gave up at the first event more than ten seconds on, no later.
  const std::uint64_t ten_seconds = 10 * bd::nds::Timeline::kCyclesPerSecond;
  CHECK(run.console.timeline().now() <= ten_seconds);
  CHECK(run.console.timeline().now() > ten_seconds - 2 * 2130);
}

TEST(console_stops_when_execution_leaves_memory) {
  //   02000000  mov r0, #0x08000000
  //   02000004  bx  r0               nothing is mapped there
  const bd::nds::Program program = program_of({0xE3A00302, 0xE12FFF10});
  bd::nds::Console console(program, kNoTranslations);
  CHECK(console.direct_boot().ok());
  const bd::nds::RunResult result = console.run(1000);
  CHECK(result.reason == bd::nds::StopReason::Unhandled);
  CHECK(result.address == 0x08000000);
  CHECK(result.detail.find("no memory") != std::string::npos);
  CHECK(console.machine().statistics().interpreted_instructions == 2);
}

TEST(console_program_reads_the_cartridge) {
  // Reads one word from the cartridge the way a program does: the command,
  // the transfer control, a wait for the word, the data register.
  //   02000000  mov r0, #0x04000000; add r1, r0, #0x1A0
  //   02000008  ldr r2, =0x000100B7; str r2, [r1, #8]     command: B7 00 01 00 ...
  //   02000010  mov r2, #0x10; str r2, [r1, #0xC]         ... 10 00 00 00: read data at 0x00010010
  //   02000018  mov r2, #0x87000000; str r2, [r1, #4]     start, four bytes
  //   02000020  ldr r3, [r1, #4]; tst r3, #0x00800000; beq 0x02000020
  //   0200002c  ldr r3, =0x04100010; ldr r4, [r3]
  //   02000034  ldr r5, [r1, #4]
  //   02000038  b .
  const bd::nds::Program program =
      program_of({0xE3A00301, 0xE2801E1A, 0xE59F202C, 0xE5812008, 0xE3A02010, 0xE581200C, 0xE3A02487, 0xE5812004, 0xE5913004,
                  0xE3130502, 0x0AFFFFFC, 0xE59F300C, 0xE5934000, 0xE5915004, 0xEAFFFFFE, 0x000100B7, 0x04100010});
  std::vector<std::uint8_t> rom(0x20000);
  for (std::uint32_t a = 0; a < rom.size(); a += 4) {
    for (int b = 0; b < 4; ++b) rom[a + b] = static_cast<std::uint8_t>((a ^ 0xA5000000u) >> (8 * b));
  }
  bd::nds::Console console(program, kNoTranslations);
  console.insert_cartridge(bd::ByteSpan(rom.data(), rom.size()));
  CHECK(console.direct_boot().ok());
  const bd::nds::RunResult result = console.run(1000);
  CHECK(result.reason == bd::nds::StopReason::InstructionLimit);
  CHECK(result.address == 0x02000038);
  CHECK(console.machine().cpu().r[4] == (0x00010010u ^ 0xA5000000u));
  CHECK((console.machine().cpu().r[5] & 0x80800000u) == 0);  // Afterwards: not busy, no word waiting.
  CHECK(console.cartridge().statistics().data_reads == 1 && console.cartridge().statistics().data_bytes == 4);
  CHECK(console.io().unmodelled().empty());

  // The same program where other bytes are in the word's place (a mod).
  const std::uint8_t other[] = {0x11, 0x22, 0x33, 0x44};
  bd::nds::Console patched(program, kNoTranslations);
  patched.insert_cartridge(bd::ByteSpan(rom.data(), rom.size()), {{0x00010010, other}});
  CHECK(patched.direct_boot().ok());
  (void)patched.run(1000);
  CHECK(patched.machine().cpu().r[4] == 0x44332211u);

  // The same program with the slot empty reads all ones.
  bd::nds::Console empty(program, kNoTranslations);
  CHECK(empty.direct_boot().ok());
  (void)empty.run(1000);
  CHECK(empty.machine().cpu().r[4] == 0xFFFFFFFFu);
  CHECK(empty.cartridge().statistics().reads_without_cartridge == 1);
}

TEST(console_shows_its_screens_a_line_at_a_time) {
  //   02000000  b    .
  const bd::nds::Program program = program_of({0xEAFFFFFE});
  bd::nds::Console console(program, kNoTranslations);
  CHECK(console.direct_boot().ok());
  // Both engines show their picture, which is only a backdrop: red for the
  // main engine, green for the second.
  console.io().write(0x04000000, 4, 1u << 16);
  console.io().write(0x04001000, 4, 1u << 16);
  console.bus().write16(0x05000000, 0x001F);
  console.bus().write16(0x05000400, 0x03E0);
  // A hundred lines in, the main engine's backdrop is made blue: lines
  // already drawn stay as they were. Then on to the vertical blank.
  CHECK(console.run(100 * 2130).reason == bd::nds::StopReason::InstructionLimit);
  CHECK(console.video_timing().line() >= 99 && console.video_timing().line() < 101);
  const unsigned changed_at = console.video_timing().line() + 1;
  console.bus().write16(0x05000000, 0x7C00);
  console.run(1000000, 1);
  CHECK(console.display().statistics().frames == 1);
  // The main engine is on the bottom screen.
  const std::vector<std::uint32_t>& top = console.display().top_screen();
  const std::vector<std::uint32_t>& bottom = console.display().bottom_screen();
  const std::uint32_t red = 62, green = 62u << 6, blue = 62u << 12;
  CHECK(top[0] == green && top[191 * 256 + 255] == green);
  // The line under way when the change came was already drawn if its dots
  // were done; either way the next line is blue.
  CHECK(bottom[0] == red && bottom[98 * 256 + 255] == red);
  CHECK(bottom[changed_at * 256] == blue && bottom[191 * 256 + 255] == blue);
}

TEST(console_calls_on_frame_at_each_vertical_blank_and_ends_when_asked) {
  //   02000000  b    .
  const bd::nds::Program program = program_of({0xEAFFFFFE});
  bd::nds::Console console(program, kNoTranslations);
  CHECK(console.direct_boot().ok());
  console.io().write(0x04000000, 4, 1u << 16);
  console.bus().write16(0x05000000, 0x001F);
  int calls = 0;
  bool screens_complete = true;
  console.on_frame = [&] {
    ++calls;
    // The frame is shown before the callback, its last line drawn.
    screens_complete = screens_complete && console.display().statistics().frames == static_cast<std::uint64_t>(calls) &&
                       console.display().bottom_screen()[191 * 256 + 255] == 62u;
    console.keypad().set_held(1u << static_cast<unsigned>(bd::nds::Button::Start));
    return calls < 3;
  };
  // Asked to end on the third frame, though the frame limit is reached there too.
  const bd::nds::RunResult result = console.run(10000000, 3);
  CHECK(result.reason == bd::nds::StopReason::Asked);
  CHECK(calls == 3);
  CHECK(screens_complete);
  // What the callback held, the program reads: Start is bit 3, 0 while held.
  CHECK(console.io().read(0x04000130, 2) == (0x03FFu & ~(1u << 3)));
  // A run that is not asked to end stops at its own limit.
  console.on_frame = [&] { return true; };
  CHECK(console.run(10000000, 5).reason == bd::nds::StopReason::FrameLimit);
}

namespace {

// Stands in for translated code that waits for the vertical blank: it calls
// a function that sleeps, in a loop, through the call-site checks the
// translator puts around every call. Translated code does not take
// interrupts, and no time passes while it runs.
void sleeps(ds::Cpu& c) {
  ds::cp_write(c, 15, 0, 7, 0, 4, 0);
  c.ret_to = c.r[14];
}
void waits_for_the_vertical_blank(ds::Cpu& c) {
  for (;;) {
    c.r[14] = 0x02000008u;
    ds::enter(c, 0x02000008u);
    sleeps(c);
    if (ds::leave(c, 0x02000008u)) return;
  }
}
const TranslatedEntry kWaitsForTheVerticalBlank[] = {{0x02000000, waits_for_the_vertical_blank, -1, nullptr, 0},
                                                      {0, nullptr, -1, nullptr, 0}};

}  // namespace

TEST(console_stops_translated_code_that_waits_for_an_interrupt_it_cannot_take) {
  // The words the translation stands for; they are not run.
  const bd::nds::Program program = program_of({0xEAFFFFFE});
  bd::nds::Console console(program, kWaitsForTheVerticalBlank);
  CHECK(console.direct_boot().ok());
  // The vertical blank may request an interrupt.
  console.io().write(0x04000004, 2, 1u << 3);
  console.io().write(0x04000210, 4, 1u);
  const bd::nds::RunResult result = console.run(1000000, 600);
  CHECK(result.reason == bd::nds::StopReason::Unhandled);
  CHECK(result.detail.find("never taken") != std::string::npos);
  // Time stood still at the first vertical blank.
  CHECK(console.timeline().now() == 192 * 2130);
}

TEST(console_lets_interpreted_code_sleep_with_an_interrupt_it_does_not_take) {
  //   02000000  mcr p15, 0, r0, c7, c0, 4   (wait for interrupt)
  //   02000004  b   02000000
  // The vertical blank's request is enabled but the master switch is off:
  // each sleep ends at once and nothing is taken, but time passes with the
  // instructions, so this is not stopped.
  const bd::nds::Program program = program_of({0xEE070F90, 0xEAFFFFFD});
  bd::nds::Console console(program, kNoTranslations);
  CHECK(console.direct_boot().ok());
  console.io().write(0x04000004, 2, 1u << 3);
  console.io().write(0x04000210, 4, 1u);
  console.io().write(0x04000208, 4, 0u);
  const bd::nds::RunResult result = console.run(1000000);
  CHECK(result.reason == bd::nds::StopReason::InstructionLimit);
  CHECK(console.sleeps() > 400000);
}

namespace {

// Code the program copies into its instruction memory at start-up, translated
// with the program:
//   01ff8000  mov r0, #3
//   01ff8004  bx  lr
constexpr std::uint32_t kFastCode = 0x01FF8000;
int g_fast_code_runs = 0;
ds::u8 f_fast_code_changed = 0;
void f_fast_code(ds::Cpu& c) {
  if (f_fast_code_changed != 0) {
    ds::jump(c, kFastCode);
    return;
  }
  ++g_fast_code_runs;
  c.executed += 2;
  c.r[0] = 3;
  c.ret_to = c.r[14];
}
const TranslatedRun kFastCodeRun[] = {{kFastCode, 8}};
const TranslatedEntry kFastCodeTranslated[] = {{kFastCode, f_fast_code, -1, kFastCodeRun, 1, &f_fast_code_changed},
                                               {0, nullptr, -1, nullptr, 0}};

}  // namespace

TEST(console_interprets_code_the_program_changes_in_its_instruction_memory) {
  // The game copies a routine that sends 3D commands into its instruction
  // memory and later changes its first instruction. Run as translated, the
  // old routine sent the commands out of step: black polygons in Saha Town.
  //   02000000  ldr r1, =0x01FF8000
  //   02000004  ldr r2, =0x02000120   the block, in the program image
  //   02000008  ldm r2, {r3, r4}
  //   0200000c  stm r1, {r3, r4}      copied, as the start-up code does
  //   02000010  ldr r3, =0xE3A00005   mov r0, #5
  //   02000014  str r3, [r1]          the program changes its code
  //   02000018  blx r1
  //   0200001c  b   .
  // The start-up parameters at 0x40, and the autoload list at 0x100 with one
  // block: 8 bytes for 0x01FF8000, which follow the main block at 0x120.
  std::vector<std::uint32_t> words(0x128 / 4, 0);
  const std::uint32_t code[] = {0xE59F1018, 0xE59F2018, 0xE8920018, 0xE8810018, 0xE59F3010, 0xE5813000,
                                0xE12FFF31, 0xEAFFFFFE, 0x01FF8000, 0x02000120, 0xE3A00005};
  for (std::size_t i = 0; i < std::size(code); ++i) words[i] = code[i];
  const std::uint32_t params[] = {0x02000100, 0x0200010C, 0x02000120, 0, 0, 0, 0x04020000, 0xDEC00621, 0x2106C0DE};
  for (std::size_t i = 0; i < std::size(params); ++i) words[0x40 / 4 + i] = params[i];
  words[0x100 / 4] = kFastCode;
  words[0x104 / 4] = 8;
  words[0x120 / 4] = 0xE3A00003;
  words[0x124 / 4] = 0xE12FFF1E;
  const bd::nds::Program program = program_of(words);
  bd::nds::Console console(program, kFastCodeTranslated);
  REQUIRE(console.direct_boot().ok());
  g_fast_code_runs = 0;
  CHECK(console.run(100).reason == bd::nds::StopReason::InstructionLimit);
  CHECK(console.machine().cpu().r[0] == 5);
  CHECK(g_fast_code_runs == 0);
}
