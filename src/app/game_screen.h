// The game: both DS screens in the window, a frame at a time, at the
// console's rate. The keyboard and any number of game controllers press the
// DS's buttons; the left mouse button on the touch screen is the stylus.
//
// The game's step and the pictures are kept apart (platform/frame_clock.h).
// In a new game, Start skips the long story at the start, up to the title
// (game/opening_skip.h), unless switched off in Settings, Quality of life.
// On the field, a controller's left stick walks at any angle and pace
// (game/stick_walk.h), unless switched off in Settings, Controls; elsewhere
// it is the d-pad.
// Escape, or a controller's guide button, pauses the game and opens the
// menu: continue, the settings book, back to the launcher, quit. Settings
// changed there take effect at once. Keys of the window itself: F11 or
// Alt+Enter, full screen; Tab, the screens one above the other or side by
// side; F12, whole-number scaling or filling the window. These change the
// settings too, so they are kept.
#pragma once

#include <SDL3/SDL.h>

#include <array>
#include <cstdint>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <vector>

#include "app/app.h"
#include "app/audio_out.h"
#include "audio/mixer.h"
#include "audio/music_replacer.h"
#include "app/build_tools.h"
#include "app/frame_packet.h"
#include "app/frame_pipe.h"
#include "debug/asset_dump.h"
#include "debug/frame_log_file.h"
#include "debug/frame_stepper.h"
#include "debug/gpu_info.h"
#include "debug/perf_report.h"
#include "game/opening_skip.h"
#include "game/stick_walk.h"
#include "app/hardware_3d.h"
#include "app/settings_book.h"
#include "ui/game_settings.h"
#include "gfx/screen_layout.h"
#include "nds/console.h"
#include "nds/title_logo.h"
#include "platform/frame_clock.h"

namespace bd::app {

enum class GameEnd {
  Running,     // Not ended.
  Quit,        // The window was closed, or Quit chosen.
  ToLauncher,  // Back to the launcher was chosen.
};

class GameScreen {
 public:
  // `can_go_back`: the launcher is there to go back to.
  GameScreen(App& app, nds::Console& console, bool can_go_back);
  GameScreen(const GameScreen&) = delete;
  GameScreen& operator=(const GameScreen&) = delete;
  ~GameScreen();

  bool open(std::string& error);
  // After the console is reset: the one started anew, in place of the one
  // before (which may then go). detach() lets go of it.
  void attach(nds::Console& console);
  void detach();
  // At each frame (Console::on_frame): the screens shown, the input read,
  // time kept. False when the run is to end; end() says why.
  bool frame();
  GameEnd end() const { return end_; }
  // The frame log's row for the frame just run (Console::on_frame), when
  // the log is on (debug/frame_log.h).
  void log_frame();
  // After the frame's row (Console::on_frame): while the frame stepper
  // holds the game (debug/frame_stepper.h), the window is redrawn and the
  // hotkeys read, and nothing of the game runs. False if the run is to end.
  bool hold_if_paused();
  bool captured() const { return captured_; }

  // Worker threads (docs/DEVELOPMENT.md, "The thread model"). Pipelined:
  // the game runs on a thread of its own (main.cpp), which calls
  // emulation_frame() at each frame's end instead of frame(), log_frame()
  // and hold_if_paused(); the main thread meanwhile draws and shows the
  // frames it hands over in run_pipelined(), which returns when the game
  // ends (the window closed, the menu's Quit or Back, or the emulation
  // ended: emulation_ended()). Else frame() does both, on one thread.
  bool pipelined() const { return pipelined_; }
  bool emulation_frame();
  void emulation_ended() { pipe_->end(); }
  // Before the emulation thread starts (each start of the game).
  void begin_pipelined();
  void run_pipelined();
  // Replacement music (Settings, Sound): the sequences of the ROM's sound
  // archive, and the music pack. Kept across resets.
  void set_music(std::unique_ptr<audio::MusicReplacer> music);

 private:
  struct Key {
    SDL_Scancode code;
    std::uint32_t bit;
  };
  struct PadButton {
    SDL_GamepadButton button;
    std::uint32_t bit;
  };
  enum class MenuPage { Main, Settings };

  void apply_settings(bool first);
  bool handle_events();
  bool handle_window_key(const SDL_KeyboardEvent& key);
  // The touch screen alone, or back to the arrangement before (a hotkey).
  void switch_bottom_screen_only();
  void add_gamepad(SDL_JoystickID id);
  void remove_gamepad(SDL_JoystickID id);
  // The player's input: what the window and the controllers hold now
  // (sampled on the main thread), then the frame's input made of it and
  // the script's, given to the console (on the thread the game runs on).
  struct LiveInput {
    std::uint32_t held = 0;
    int stick_x = 0, stick_y = 0;
    bool touching = false;
    gfx::Point at;
  };
  // What the emulation thread uses of the settings and the window, made on
  // the main thread (publish_config()), so that it reads neither.
  struct EmulationConfig {
    bool fine_positions = false, modern_effects = false, between = false;
    int hud_shift = 0;
    bool analog_walking = false, skip_opening = false;
    bool hud_touch = false;  // The widescreen HUD's moves apply to the touch screen.
  };
  LiveInput sample_input(const nds::HudPlan& plan);
  void apply_input(const LiveInput& live, const EmulationConfig& config);
  EmulationConfig emulation_config() const;
  void read_input();
  void publish_config();
  bool present_frame(bool capture_now, bool capture_last, bool rate_on);
  void wait_for_swapchain();
  void show_packet(FramePacket& packet, bool unthrottled);
  void finish_row(FramePacket& packet);
  struct Row {
    std::uint64_t frame = 0;
    const std::uint64_t* spent = nullptr;
    std::uint64_t switches = 0;
    const frame_log::Counts* counts = nullptr;
    std::uint64_t instructions = 0, interpreted = 0;
    std::uint32_t main_control = 0;
    double main_thread_us = 0, emulation_thread_us = 0;
    bool late = false;
  };
  void write_row(const Row& row);
  // Both screens, as the frame last run left them; but for the bottom one
  // with `bottom_later` (draw_between() draws it).
  void upload_screens(bool bottom_later = false);
  // Frame rate (Settings, Graphics): what the bottom screen shows between
  // two of the game's pictures (nds::Display::scene_between()).
  struct Between {
    const nds::HardwareScene* scene = nullptr;  // Null: the game's.
    std::uint64_t capture = 0;                   // A capture made between the game's (Hardware3D::capture_between), or 0.
    unsigned direction = 0;                      // The master brightness, by time.
    float amount = 0;
  };
  // Screen i, by the graphics hardware where it can (with `between`, if
  // given), else uploaded.
  void draw_screen(int i, const Between* between);
  // The bottom screen `at` DS frames after the frame last run began. False
  // where nothing changed since the last picture (`first`: drawn always).
  bool draw_between(double at, bool first);
  // The graphics hardware's capture of the frame just run, if it made one.
  void keep_capture();
  // --check-2d: the 2D picture the graphics hardware drew of screen `i`
  // against the processor's.
  void check_2d(int i, bool with_marks);
  // The scale of the graphics hardware's 3D for the screens as laid out.
  int scale_3d() const;
  // The processor draws the 3D pictures from the next frame on.
  void give_up_hardware(const char* why);
  // Screen i's picture `source` (the console's or the graphics hardware's),
  // enlarged without smoothing to `factor` times the DS screen's size, made
  // again when the factor changes or the screens do; nothing if it cannot be.
  // `source` (made at `made_at` times the DS's resolution) enlarged `factor`
  // / `made_at` times, for screen `i`.
  SDL_Texture* enlarged(int i, SDL_Texture* source, int made_at, int factor);
  // Beside a picture of the DS's size on the wide touch screen (`screen`,
  // the picture at `at`, from `from` of `picture`): the rim light
  // (gfx::rim_light), from the picture made small (blurred).
  void draw_rim(SDL_Texture* picture, const SDL_FRect& from, const gfx::Rect& screen, const SDL_FRect& at);
  // The screen the main engine shows (0 the top, 1 the touch screen): the
  // one that is wide with widescreen on.
  int main_screen() const;
  // Once a frame of the game, as it is drawn: whether the title is shown
  // (nds::TitleCheck), its logo, and whether both screens are wide.
  void update_title();
  // The title's logo over the touch screen (Settings, Display: Title logo
  // on the touch screen), where nds::place_title_logo() puts it.
  void draw_title_logo();
  void draw();
  void capture(bool last);
  // Writes the window's picture as a BMP file; false (logged) if it cannot.
  bool write_window(const std::filesystem::path& file);
  // The debug hotkeys (launcher, Debug page), when bound and on: true if
  // `code` or `button` was one.
  bool debug_hotkey(SDL_Scancode code, SDL_GamepadButton button);
  // The frame overlay (launcher, Debug page), over the window's corner:
  // never into the game's screens.
  void draw_overlay();
  // Capture this frame: the picture shown now, and its frame-log row (now,
  // or once log_frame() has it).
  void capture_this_frame();
  void write_capture_row(const std::filesystem::path& file);
  // The performance report's file, at the end (debug/perf_report.h).
  void write_perf_report();
  // The graphics card and the known issues it matches: logged, kept for the
  // report, and their workarounds applied unless switched off.
  void describe_gpu();
  // Writes the last 3D scene, as made, to --dump-3d's file.
  void dump_3d();
  void count_rates(bool new_frame, bool shown);
  // The pause menu, until it is closed. False if the run is to end.
  bool run_menu();
  void draw_menu();

  App& app_;
  // The frame drawn: the console's own (Worker threads Off), or a packet.
  FrameView view_;
  bool pipelined_ = false;
  static constexpr std::size_t kPipeDepth = 8;
  static constexpr unsigned kGpuPassesAhead = 3;  // Frames handed over, at most, before the emulation waits.
  unsigned held_ = 0;  // How many hold the emulation (hold_emulation()).
  void hold_emulation();
  void release_emulation();
  std::unique_ptr<FramePipe<FramePacket>> pipe_;
  FramePacket* shown_packet_ = nullptr;  // The newest packet drawn, kept while pictures between are made of it.
  // The pictures between, made on the main thread from a packet.
  nds::PolygonRenderer between_renderer_;
  nds::HardwareScene between_scene_;
  nds::GeometryEngine::Frame between_hud_frame_;
  nds::Display::BetweenStats between_stats_;
  // Handed from the main thread to the emulation thread.
  std::mutex live_mutex_;
  LiveInput live_;
  EmulationConfig config_;
  platform::FrameClock emulation_clock_;  // The emulation thread's pace.
  std::uint64_t emulation_drops_ = 0;
  bool late_ = false;  // Off: the frame last run finished after the next was due.
  std::uint64_t late_drops_seen_ = 0;
  nds::Console* console_;  // Null once detached.
  const bool can_go_back_;
  gfx::LayoutOptions layout_;
  gfx::ScreenLayout screens_;
  SDL_Texture* top_ = nullptr;
  SDL_Texture* bottom_ = nullptr;
  gfx::ScreenFilter filter_ = gfx::ScreenFilter::SharpSmoothEdges;
  std::array<SDL_Texture*, 2> enlarged_{};  // Render targets: top, bottom.
  std::array<int, 2> enlarged_factor_{};
  std::array<int, 2> enlarged_width_{};
  std::array<bool, 2> enlarged_stale_{true, true};
  bool enlarging_failed_ = false;
  // The rim light's blur: the picture at 256 by 192, then each half the
  // size of the last, down to 8 by 6 (render targets); nothing made yet or
  // it cannot be (then the sides stay black).
  std::array<SDL_Texture*, 6> rim_chain_{};
  // Each screen's graphics hardware picture has nothing at its sides (it is
  // drawn as the DS's screen, with the rim light beside it).
  std::array<bool, 2> narrow_{};
  bool rim_failed_ = false;
  int largest_texture_ = 4096;
  // The 3D scenes by the graphics hardware (Settings, Graphics): tried once
  // when first asked for; the main engine's screen as it made it, for the
  // frame last shown, or null when the frame was drawn here.
  Hardware3D hardware_;
  bool hardware_tried_ = false, hardware_failed_ = false;
  bool wide_ = false;  // Widescreen, with the graphics hardware (Hardware3D::set_wide).
  nds::WideAspect aspect_ = nds::kNotWide;  // Its aspect (16:9 or 16:10); kNotWide when off.
  bool wide_hud_ = false;  // And its HUD at the wide screen's edges (nds::WideHud).
  // The title (nds/title_logo.h): the frame last looked at; the check; the
  // logo found in the top screen's scene, the first
  // line of the touch screen's own text, and the logo as a texture, with
  // the master brightness it was made with.
  bool title_logo_ = true;  // The setting.
  std::uint64_t title_frame_ = 0;
  nds::TitleCheck title_check_;
  bool title_shown_ = false;
  nds::TitleLogo logo_;
  nds::SteadyTextTop text_top_;
  SDL_Texture* logo_texture_ = nullptr;
  bool logo_stale_ = false;
  std::uint16_t logo_brightness_ = 0;
  std::uint64_t checked_2d_ = 0, differed_2d_ = 0;  // --check-2d: pictures checked, and those that differ.
  std::string hardware_problem_;  // Why the graphics hardware cannot draw, when it is asked for.
  // The screens as the graphics hardware drew them (top, bottom), where it
  // did, and the last capture it made.
  std::array<SDL_Texture*, 2> shown_3d_{};  // (Of the DS's size where Hardware3D::small().)
  std::uint64_t capture_kept_ = 0;
  // Frame rate (Settings, Graphics): pictures a second for the bottom
  // screen's 3D, 0 for Original; the slot of time of the last picture
  // drawn, and when, by the clock or (unthrottled) a clock of the frames
  // run; what an extra picture costs (a running average), not to delay the
  // next step; whether the bottom screen shows one between the game's.
  int frame_rate_ = 0;
  int picture_in_frame_ = 0;  // The pictures drawn of the frame last run so far.
  std::uint64_t picture_slot_ = ~std::uint64_t{0}, picture_ns_ = 0;
  double between_cost_ns_ = 0;
  bool between_shown_ = false;
  // Where the game falls behind real time with the pictures between, they
  // are left out until this frame: kRatePause frames, doubled each time
  // again (at most 32 times), and the doubling forgotten after
  // kRateSettled frames on time.
  static constexpr std::uint64_t kRatePause = 120, kRateSettled = 600;
  std::uint64_t rate_paused_until_ = 0, rate_drops_seen_ = 0;
  unsigned rate_backoff_ = 0;
  // The game's last capture, to make again between its captures. Only with
  // both of the last two made for the touch screen (`on_bottom` of them in a
  // row): where the 3D goes to both screens in turn (the title, a summon),
  // the newest capture can be the top screen's, while the touch screen shows
  // the one before.
  struct Chain {
    std::uint64_t number = 0, before = 0, frame = 0, period = 1, made_ns = 0;
    unsigned on_bottom = 0;
    nds::CaptureRecipe recipe;
    std::vector<std::uint32_t> source, sides;
  };
  Chain chain_;
  // The game's sound (Settings, Sound), mixed a frame at a time, with the
  // replacement music beside it.
  void connect_sound();
  void update_music();
  // The asset dump (launcher, Debug, Dump assets; debug/asset_dump.h), made
  // when first asked for; its hooks into the console, set as it asks.
  void connect_dump();
  std::unique_ptr<debug::AssetDump> dump_;
  audio::Mixer mixer_;
  std::unique_ptr<audio::MusicReplacer> music_;
  bool replace_music_ = false;
  AudioOut audio_;
  std::vector<SDL_Gamepad*> gamepads_;
  std::vector<Key> keys_;
  std::vector<PadButton> pad_buttons_;
  std::set<std::string> unknown_controls_;  // Reported in the log already.
  SDL_Scancode bottom_only_key_ = SDL_SCANCODE_UNKNOWN;
  SDL_GamepadButton bottom_only_button_ = SDL_GAMEPAD_BUTTON_INVALID;
  std::array<std::uint8_t, gfx::kScreenWidth * gfx::kScreenHeight * 4> pixels_{};
  bool touching_ = false;
  gfx::Point touch_at_;
  platform::FrameClock clock_;
  bool vsync_ = false;
  std::uint64_t settings_seen_ = 0;
  long long scale_applied_ = 0;
  bool fullscreen_applied_ = false;
  std::string title_;
  std::uint64_t frames_run_ = 0, frames_this_second_ = 0, pictures_this_second_ = 0, second_started_ = 0;
  std::uint64_t rates_logged_ = 0, drops_logged_ = 0, drops_logged_at_ = 0;
  bool captured_ = false;
  bool menu_open_ = false;
  MenuPage menu_page_ = MenuPage::Main;
  SettingsBook book_;
  GameEnd end_ = GameEnd::Running;
  // Start skips the story at the start of a new game, up to the title
  // (Settings, Quality of life).
  game::OpeningSkip opening_skip_;
  bool was_skipping_ = false;
  game::StickWalk stick_walk_;
  game::StickWalk::Mode stick_mode_ = game::StickWalk::Mode::Idle;
  // The frame log, when it is on (debug/frame_log.h).
  std::unique_ptr<frame_log::File> frame_log_;
  std::uint64_t log_executed_ = 0, log_interpreted_ = 0;
  // The frame log's row of the last frame: names and values, whether or not
  // the file is written (the overlay, the capture and the report use it).
  std::vector<std::string> row_names_;
  std::vector<double> row_values_;
  bool captured_this_frame_ = false;
  // Debug (launcher, Debug page; debug/frame_stepper.h).
  frame_log::FrameStepper stepper_;
  bool pause_step_ = false, overlay_allowed_ = false, overlay_shown_ = false, capture_hotkey_ = false;
  bool capture_asked_ = false;
  std::filesystem::path capture_row_pending_;  // Written by log_frame() once the row is there.
  struct DebugKey {
    ui::Hotkey hotkey;
    SDL_Scancode code;
    SDL_GamepadButton button;
  };
  std::vector<DebugKey> debug_keys_;
  // The performance report, when asked for, and where it goes.
  std::unique_ptr<debug::PerfReport> perf_;
  std::filesystem::path perf_path_;
  // The graphics card, the known issues it matches, and the workarounds
  // applied (debug/gpu_info.h).
  debug::GpuDescription gpu_;
  std::vector<const debug::GpuIssue*> gpu_issues_;
  std::uint32_t workarounds_ = 0;
  double ticks_per_us_ = 1;      // The frame log's clock, when it runs without its file.
  std::string vsync_mode_ = "off";
};

}  // namespace bd::app
