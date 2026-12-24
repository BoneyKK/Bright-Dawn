// A stand-in for the DS's second processor.
//
// On a real console the second processor runs its own program, which looks
// after sound, the touch screen, the clock, power, wireless and the
// cartridge's save memory, and talks to the main program over the channel in
// ipc.h. That program is not run here. This class answers the main program's
// side of the conversation directly instead.
//
// What it does was read out of the second-processor program of Golden Sun:
// Dark Dawn, the routines named below, unless said otherwise.
//
// - It leaves the console's settings in memory the way that program does as
//   it starts (user_settings.h).
// - It performs the handshake at start-up and marks the services as ready.
// - It receives words as that program's receiving routine does. A word is a
//   service number (bits 0-4), a flag (bit 5) and 26 bits of data. Words for
//   service 0 are dropped. A word for a service the program has no handler
//   for is sent back with its flag set, or dropped if the flag was set
//   already.
// - Service 11, requests to the cartridge: "initialise", "read the chip
//   identifier" and the requests on the save memory that this game's kind of
//   chip takes (save_memory.h) are carried out, and the three requests the
//   program refuses are refused the same way. Anything else is recorded and
//   not answered.
// - It passes on the two buttons and the lid sensor that are wired to it
//   (report_buttons).
// - Service 6, the touch screen: a request for one sample is answered with
//   the state set through set_touch, and the request that sets how far apart
//   readings may lie is accepted. Sampling at regular intervals runs on the
//   console's time, once connected to it (connect_time); without it the
//   request is recorded and not answered.
//
// - Service 7, sound: words go to the stand-in for the sound program
//   (sound_driver.h), if one is connected.
// - Service 13, the console's second cartridge slot (the one for Game Boy
//   Advance cartridges): the check for a cartridge there is answered as for
//   an empty slot.
// - Service 12, the system: the main program's request to reset the console
//   (the buttons L, R, Start and Select together, in this game) is only
//   noted (reset_asked()); the console is then started again by whoever
//   runs it, as a reset loads the game from the cartridge anew.
//
// Words for the other services the program handles are recorded and not
// answered, the clock and power among them: what their requests mean has not
// been read from the program, and an answer made up here could be worse than
// none. What was asked is kept word for word (not_carried_out()), so that a
// run which asks shows what is needed.
//
// An answer is sent the moment the request arrives; on a console it takes
// the second processor some time.
#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <vector>

#include "nds/arm9_bus.h"
#include "nds/ipc.h"
#include "nds/save_memory.h"
#include "nds/sound_driver.h"
#include "nds/timeline.h"
#include "nds/user_settings.h"

namespace bd::nds {

class SecondProcessor : public IpcPeer, public Timeline::Source {
 public:
  // The word in main memory where the second processor marks which of its
  // services are ready, one bit per service number.
  static constexpr std::uint32_t kServicesReady = 0x027FFF8C;
  // The services the game's second-processor program registers a handler
  // for: numbers 4 to 14, 16 and 17.
  static constexpr std::uint32_t kServices = 0x00037FF0;

  // A word as both programs put it on the channel.
  static constexpr std::uint32_t word(unsigned service, bool flag, std::uint32_t data) {
    return (service & 0x1Fu) | (flag ? 0x20u : 0u) | (data << 6);
  }

  // Services without a stand-in that take their requests as the touch
  // screen's does (below).
  static constexpr unsigned kFirmwareService = 4;
  static constexpr unsigned kPowerService = 8;
  static constexpr unsigned kMicrophoneService = 9;

  static constexpr unsigned kTouchService = 6;
  // Requests to the touch screen service.
  static constexpr unsigned kTouchSampleOnce = 0;
  static constexpr unsigned kTouchSampleRegularly = 1;
  static constexpr unsigned kTouchStopSampling = 2;
  static constexpr unsigned kTouchSetTolerance = 3;
  // What a sample taken by regular sampling is announced as: an answer to
  // this request, which the main program never makes itself.
  static constexpr unsigned kTouchRegularSample = 0x10;
  static constexpr unsigned kTouchMostSamplesPerFrame = 4;
  // Results of a touch screen request, in the answer's low byte.
  static constexpr unsigned kTouchDone = 0;
  static constexpr unsigned kTouchUnknownRequest = 1;
  static constexpr unsigned kTouchBadArgument = 2;
  static constexpr unsigned kTouchWrongState = 3;
  // Where a sample is left for the main program: 32 bits, as two 16-bit
  // halves. Bits 0-11 the horizontal reading, 12-23 the vertical, bit 24 set
  // while the screen is touched, bits 25-26 set for a reading that is not
  // usable (both when the screen is not touched).
  static constexpr std::uint32_t kTouchSample = 0x027FFFAA;
  // A request to this group of services is built from 16-bit pieces, one per
  // word: the piece in the data's low 16 bits, its position in bits 16-19,
  // bit 25 on the first word and bit 24 on the last. The request's number is
  // the high byte of piece 0. The answer has both bits, the request's number
  // with its top bit set in bits 8-15, and the result in the low byte. It
  // goes out on the service the request's number belongs to, whichever
  // service the request came in on: 0x00-0x1F touch screen (6), 0x20-0x3F
  // firmware storage (4), 0x40-0x5F microphone (9), 0x60-0x7F power (8).
  static constexpr std::uint32_t kPieceFirst = 0x02000000;
  static constexpr std::uint32_t kPieceLast = 0x01000000;
  static constexpr std::uint32_t group_answer(unsigned request, unsigned result) {
    const unsigned group = (request >> 5) & 3u;
    const unsigned service = group == 0 ? 6u : group == 1 ? 4u : group == 2 ? 9u : 8u;
    return word(service, false, kPieceFirst | kPieceLast | (((request & 0xFFu) | 0x80u) << 8) | (result & 0xFFu));
  }

  static constexpr unsigned kSystemService = 12;
  // A request on the system service: the request in bits 8 to 14 of the
  // word's data. "Reset the console": the main program then waits for the
  // second processor to answer, and loads the game anew.
  static constexpr std::uint32_t kSystemReset = 0x10;

  static constexpr unsigned kSecondSlotService = 13;
  // The one request the program waits for on this service, once: "look at
  // the second slot". The program compares what the slot reads back with 78
  // 16-bit values in main memory (the logo every cartridge for that slot
  // carries), notes the outcome in bit 0 of the byte below, and sends the
  // request's number back. Nothing is in the slot here. An empty slot reads
  // as all ones (as in NooDS), and the last two values are compared with
  // bits masked off, so they can never be all ones: the outcome is always
  // "no such cartridge". After this the program takes one other word on
  // this service, the main program's notice that the cartridge was pulled
  // out, on which it shuts sound and itself down; that is recorded and not
  // acted on.
  static constexpr std::uint32_t kSecondSlotCheck = 1;
  static constexpr std::uint32_t kSecondSlotFlags = 0x027FFC35;

  static constexpr unsigned kCartridgeService = 11;
  // Requests to the cartridge service that are carried out here.
  static constexpr std::uint32_t kCartridgeInitialise = 0;
  static constexpr std::uint32_t kCartridgePrepareSave = 2;  // Sets the chip's status register, if asked to.
  static constexpr std::uint32_t kCartridgeReadChipId = 3;
  static constexpr std::uint32_t kCartridgeReadSave = 6;
  static constexpr std::uint32_t kCartridgeWriteSave = 7;    // Replaces bytes.
  static constexpr std::uint32_t kCartridgeProgramSave = 8;  // Clears bits.
  static constexpr std::uint32_t kCartridgeVerifySave = 9;   // Compares the chip with memory.
  static constexpr std::uint32_t kCartridgeEraseSectors = 11;
  static constexpr std::uint32_t kCartridgeReadStatus = 13;
  // The block of memory the main program shares for cartridge requests.
  static constexpr std::uint32_t kCartridgeBlockResult = 0x00;      // Of the last request.
  static constexpr std::uint32_t kCartridgeBlockSaveKind = 0x04;    // What save memory the game says it has.
  static constexpr std::uint32_t kCartridgeBlockValue = 0x08;       // Returned by "read the chip identifier".
  static constexpr std::uint32_t kCartridgeBlockSource = 0x0C;      // Where to copy from,
  static constexpr std::uint32_t kCartridgeBlockDestination = 0x10; // where to,
  static constexpr std::uint32_t kCartridgeBlockLength = 0x14;      // and how many bytes.
  static constexpr std::uint32_t kCartridgeBlockSaveSize = 0x18;
  static constexpr std::uint32_t kCartridgeBlockSectorSize = 0x1C;
  static constexpr std::uint32_t kCartridgeBlockPageSize = 0x24;
  static constexpr std::uint32_t kCartridgeBlockAddressBytes = 0x28;
  static constexpr std::uint32_t kCartridgeBlockStatusWanted = 0x54;  // One byte; 0xFF: leave it.
  static constexpr std::uint32_t kCartridgeBlockAllowed = 0x58;     // Requests allowed, one bit each.
  // Results.
  static constexpr std::uint32_t kCartridgeDone = 0;
  static constexpr std::uint32_t kCartridgeDiffers = 1;       // "Verify" found a difference.
  static constexpr std::uint32_t kCartridgeBadArgument = 2;   // An erase not on sector boundaries.
  static constexpr std::uint32_t kCartridgeRefused = 3;
  // How this game describes its save memory in the block: serial flash,
  // 2 to the 18th bytes.
  static constexpr std::uint32_t kSaveKind = 0x1202;

  // `chip_id` is what the cartridge answers when asked what it is; `save` is
  // the cartridge's save memory. Both must outlive this object.
  SecondProcessor(Arm9Bus& bus, std::uint32_t chip_id, SaveMemory& save);

  // Must be called once, with the channel this is the other end of, before
  // the program starts.
  void connect(Ipc& ipc);

  // Hands the sound service's words to `sound`, and lets it send words and
  // report memory it changes through this object. `sound` must outlive this
  // object. Without this, words for the sound service are recorded and not
  // answered.
  void connect_sound(SoundDriver& sound);

  // Gives the stand-in the console's time, which regular sampling of the
  // touch screen runs on: a frame's lines are counted from time 0, as
  // VideoTiming does. `timeline` must outlive this object.
  void connect_time(Timeline& timeline);
  Timeline::Time next_event() const override { return next_sample_; }
  void run_until(Timeline::Time now) override;

  // What the second-processor program does with the console's settings when
  // it starts, before the main program can look: the settings block, the
  // network address and the wireless channels go to their places in main
  // memory. Fails, writing nothing, if the settings are not valid.
  Status start_up(const UserSettings& settings);

  // Where the second-processor program leaves the inputs wired to it, for
  // the main program: X in bit 10 and Y in bit 11, 0 = held, as the main
  // program's own button register has its ten; bit 13 for a button only
  // development consoles have; bit 15 set while the lid is closed.
  static constexpr std::uint32_t kButtonWord = 0x027FFFA8;
  // Passes on what the second processor's button register reads
  // (Keypad::second_processor_register). The program does this from a timer,
  // every four milliseconds; here it is to be called at the start and
  // whenever the inputs change.
  void report_buttons(std::uint16_t button_register);

  // The touch screen as the next sample will find it: whether it is being
  // touched, and where, in pixels of the touch screen (0-255 across, 0-191
  // down). The readings handed to the main program are the ones a console
  // with the calibration in the settings block (user_settings.h) would give
  // for that pixel, with no noise.
  void set_touch(bool touched, unsigned x, unsigned y);

  // Called when the stand-in has changed main memory: the address and the
  // number of bytes.
  std::function<void(std::uint32_t, std::size_t)> on_memory_written;

  void sync_written(unsigned value) override;
  void interrupt_requested() override;
  void word_sent(std::uint32_t word) override;

  bool handshake_done() const { return handshake_done_; }

  // Words the main program sent, counted by service number, and the first
  // few as they came.
  const std::map<unsigned, std::uint64_t>& words_by_service() const { return words_by_service_; }
  const std::vector<std::uint32_t>& first_words() const { return first_words_; }
  // Of those, the words for services that have no stand-in yet.
  const std::map<unsigned, std::uint64_t>& unanswered_by_service() const { return unanswered_by_service_; }
  // Whether the main program asked for the console to be reset.
  bool reset_asked() const { return reset_asked_; }
  // Requests that could not be carried out, in words, with how often each
  // came. Nothing was answered to these. For a service that has no stand-in
  // the request itself is named: its number and pieces where the service
  // takes them so (firmware storage, microphone and power, as the touch
  // screen does), its word where that is not known.
  const std::map<std::string, std::uint64_t>& not_carried_out() const { return not_carried_out_; }
  // Words sent to the main program.
  std::uint64_t words_answered() const { return words_answered_; }
  std::uint64_t interrupts_requested() const { return interrupts_requested_; }

 private:
  static constexpr std::size_t kFirstWordsKept = 64;
  // Requests without a stand-in named one by one; any further one that is
  // not among them is only counted.
  static constexpr std::size_t kRequestsNamed = 64;
  // The largest number of pieces a request is built from.
  static constexpr std::size_t kPieces = 16;
  // "No block yet, and the next word is a request number."
  static constexpr std::uint32_t kNoCartridgeBlock = 0x80000000;

  void send(std::uint32_t word);
  void write(std::uint32_t address, unsigned size, std::uint32_t value);
  void touch_word(std::uint32_t data);
  // Leaves a sample of the touch screen for the main program.
  void write_touch_sample();
  // When the first regular sample after `now` is due.
  Timeline::Time sample_after(Timeline::Time now) const;
  // Records a word for a service that has no stand-in.
  void note_unanswered(unsigned service, bool flag, std::uint32_t data);
  void cartridge_word(std::uint32_t data);
  void second_slot_word(std::uint32_t data);
  void cartridge_request();
  // A request on the save memory. Returns false, with the reason in *why,
  // if it cannot be carried out; otherwise the result is in the block.
  bool save_request(std::uint32_t block, std::string* why);

  Arm9Bus& bus_;
  std::uint32_t chip_id_;
  SaveMemory& save_;
  bool save_status_set_ = false;
  Ipc* ipc_ = nullptr;
  SoundDriver* sound_ = nullptr;
  bool second_slot_checked_ = false;
  bool handshake_done_ = false;
  bool reset_asked_ = false;
  // The touch screen service: the pieces of the request being received.
  std::uint16_t touch_pieces_[kPieces] = {};
  bool touched_ = false;
  unsigned touch_x_ = 0, touch_y_ = 0;
  // Regular sampling: samples per frame (0: not running), the display line
  // the first is taken at, and when the next one is due.
  Timeline* timeline_ = nullptr;
  unsigned samples_per_frame_ = 0, sample_line_ = 0;
  Timeline::Time next_sample_ = Timeline::kNever;
  // The cartridge service's two words of state, as the program keeps them.
  std::uint32_t cartridge_block_ = kNoCartridgeBlock;
  std::uint32_t cartridge_request_ = 0;
  std::map<unsigned, std::uint64_t> words_by_service_;
  std::map<unsigned, std::uint64_t> unanswered_by_service_;
  std::map<std::string, std::uint64_t> not_carried_out_;
  // The requests being received by the services that share the touch screen
  // service's handler and have no stand-in, by service: the pieces so far.
  std::map<unsigned, std::vector<std::uint16_t>> pieces_;
  std::size_t requests_named_ = 0;
  std::vector<std::uint32_t> first_words_;
  std::uint64_t words_answered_ = 0;
  std::uint64_t interrupts_requested_ = 0;
};

}  // namespace bd::nds
