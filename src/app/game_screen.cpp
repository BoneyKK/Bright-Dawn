#include "app/game_screen.h"
#include "app/frame_overlay.h"
#include "app/system_info.h"

#include <algorithm>
#include <bit>
#include <cinttypes>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <string>
#include <system_error>

#include "core/log.h"
#include "core/version.h"
#include "debug/frame_log.h"
#include "gfx/screen_image.h"
#include "imgui.h"
#include "nds/scene_blend.h"
#include "nds/scene_dump.h"
#include "ui/game_settings.h"

namespace bd::app {

namespace key = ui::key;

static_assert(input::bit(input::DsButton::A) == game::OpeningSkip::kA &&
              input::bit(input::DsButton::B) == game::OpeningSkip::kB &&
              input::bit(input::DsButton::Start) == game::OpeningSkip::kStart);

namespace {

// The console's main memory, for the skip of the opening and the stick's
// walk.
class ConsoleMemory : public game::GuestMemory {
 public:
  explicit ConsoleMemory(nds::Console& console) : console_(console) {}
  std::uint32_t read32(std::uint32_t address) const override { return console_.bus().main_read(address, 4); }
  void write32(std::uint32_t address, std::uint32_t value) override {
    console_.bus().main_write(address, 4, value);
    console_.machine().note_memory_written(address, 4);
  }

 private:
  nds::Console& console_;
};

}  // namespace

GameScreen::GameScreen(App& app, nds::Console& console, bool can_go_back)
    : app_(app), console_(&console), can_go_back_(can_go_back) {
  book_.set_music_folder(music_folder(app_.user_data));
}

GameScreen::~GameScreen() {
  if (app_.options.check_2d) {
    log::writef(log::Level::Info, "2d", "check: %" PRIu64 " of %" PRIu64 " 2D pictures drawn by the graphics hardware differ",
                differed_2d_, checked_2d_);
    log::writef(log::Level::Info, "3d", "check: %" PRIu64 " of %" PRIu64 " screens that would be shown again have changed",
                hardware_.reuses_wrong(), hardware_.reuses_checked());
  }
  write_perf_report();
  frame_log::set_enabled(false);
  frame_log::state().sync = false;
  detach();
  for (SDL_Gamepad* pad : gamepads_) SDL_CloseGamepad(pad);
  if (top_ != nullptr) SDL_DestroyTexture(top_);
  if (bottom_ != nullptr) SDL_DestroyTexture(bottom_);
  for (SDL_Texture* t : enlarged_)
    if (t != nullptr) SDL_DestroyTexture(t);
  for (SDL_Texture* t : rim_chain_)
    if (t != nullptr) SDL_DestroyTexture(t);
  if (logo_texture_ != nullptr) SDL_DestroyTexture(logo_texture_);
}

void GameScreen::detach() {
  if (console_ != nullptr) {
    console_->sound_hardware().on_output = nullptr;
    console_->sound_hardware().on_channels = nullptr;
    console_->sound_driver().sequences().on_prepare = nullptr;
    console_->sound_driver().sequences().on_wave = nullptr;
    console_->polygon_renderer().on_new_texture = nullptr;
  }
  if (music_) music_->stop_all();
  if (dump_) dump_->finish_recordings();
  console_ = nullptr;
}

void GameScreen::connect_sound() {
  console_->sound_hardware().on_output = [this](nds::SoundHardware::Output o) {
    // As Sound quality and Interpolation say (nds/sound_hardware.h).
    mixer_.add_console(o.fine_left, o.fine_right);
  };
  console_->sound_driver().sequences().on_prepare = [this](unsigned player, std::uint32_t starts, std::uint32_t data) {
    if (!nds::Arm9Bus::in_main_memory(data)) return false;
    const ByteSpan memory(console_->bus().main_memory(), nds::Arm9Bus::kMainRamSize);
    const std::size_t at = data & (nds::Arm9Bus::kMainRamSize - 1);
    const bool replaced = music_ && music_->prepared(player, starts, memory, at);
    if (dump_ && dump_->sounds())
      dump_->sequence(player, music_ ? music_->catalog().identify(memory, at) : std::string(), data, replaced);
    return replaced;
  };
}

void GameScreen::connect_dump() {
  if (console_ == nullptr) return;
  nds::SequencePlayer& sequences = console_->sound_driver().sequences();
  if (dump_ && dump_->textures()) {
    console_->polygon_renderer().on_new_texture = [this](int width, int height, const std::vector<std::uint32_t>& rgba) {
      dump_->texture(width, height, rgba);
    };
  } else {
    console_->polygon_renderer().on_new_texture = nullptr;
  }
  if (dump_ && dump_->sounds()) {
    sequences.on_wave = [this](std::uint32_t wave) {
      if (!nds::Arm9Bus::in_main_memory(wave)) return;
      dump_->wave(ByteSpan(console_->bus().main_memory(), nds::Arm9Bus::kMainRamSize),
                  wave & (nds::Arm9Bus::kMainRamSize - 1));
    };
    console_->sound_hardware().on_channels = [this, &sequences](const nds::SoundHardware::ChannelLevels& levels) {
      std::array<int, debug::AssetDump::kChannels> players{};
      for (unsigned c = 0; c < debug::AssetDump::kChannels; ++c) players[c] = sequences.channel_player(c);
      dump_->channels(levels, players);
    };
  } else {
    sequences.on_wave = nullptr;
    console_->sound_hardware().on_channels = nullptr;
  }
}

void GameScreen::set_music(std::unique_ptr<audio::MusicReplacer> music) { music_ = std::move(music); }

void GameScreen::update_music() {
  if (dump_ && console_ != nullptr) {
    std::uint32_t busy = 0;
    for (unsigned p = 0; p < nds::SequencePlayer::kPlayers; ++p) {
      const nds::SequencePlayer::PlayerInfo info = console_->sound_driver().sequences().player_info(p);
      if (info.prepared || info.playing) busy |= 1u << p;
    }
    dump_->update(busy);
  }
  if (!music_ || console_ == nullptr) return;
  nds::SequencePlayer& sequences = console_->sound_driver().sequences();
  std::array<audio::PlayerState, audio::MusicReplacer::kPlayers> players{};
  for (unsigned p = 0; p < audio::MusicReplacer::kPlayers; ++p) {
    const nds::SequencePlayer::PlayerInfo info = sequences.player_info(p);
    players[p] = audio::PlayerState{info.prepared, info.playing, info.paused, info.starts, info.ends, info.decibels, info.skipped};
  }
  const auto master = static_cast<float>(console_->sound_hardware().read(nds::SoundHardware::kControl, 2) & 0x7F) / 127.0f;
  music_->update(players, master, mixer_);
  for (std::uint32_t failed = music_->take_failed(); failed != 0; failed &= failed - 1)
    sequences.set_silent(static_cast<unsigned>(std::countr_zero(failed)), false);
}

void GameScreen::attach(nds::Console& console) {
  detach();
  console_ = &console;
  connect_sound();
  // What was kept of the console before: its captures are numbered anew.
  capture_kept_ = 0;
  shown_3d_ = {};
  hardware_.forget_captures();
  apply_settings(false);
  log_executed_ = console_->machine().executed();
  log_interpreted_ = console_->machine().statistics().interpreted_instructions;
}

bool GameScreen::open(std::string& error) {
  for (SDL_Texture** texture : {&top_, &bottom_}) {
    *texture = SDL_CreateTexture(app_.renderer, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STREAMING,
                                 gfx::kScreenWidth, gfx::kScreenHeight);
    if (*texture == nullptr) {
      error = std::string("Cannot make a texture for the screens: ") + SDL_GetError();
      return false;
    }
    // Opaque: drawn over what is there, not blended.
    SDL_SetTextureBlendMode(*texture, SDL_BLENDMODE_NONE);
  }
  connect_sound();
  if (!app_.options.record_sound.empty()) {
    std::string why;
    if (mixer_.record(app_.options.record_sound, why))
      log::info("sound", "the game's sound is kept in " + app_.options.record_sound.string());
    else
      log::warning("sound", why);
  }
  largest_texture_ = static_cast<int>(SDL_GetNumberProperty(SDL_GetRendererProperties(app_.renderer),
                                                            SDL_PROP_RENDERER_MAX_TEXTURE_SIZE_NUMBER, 4096));
  // Controllers already there: the launcher saw them come.
  int count = 0;
  if (SDL_JoystickID* ids = SDL_GetGamepads(&count)) {
    for (int i = 0; i < count; ++i) add_gamepad(ids[i]);
    SDL_free(ids);
  }
  // Which code runs: linked in, the game built from the player's ROM, or
  // every instruction interpreted (play() decides and sets native_code).
  title_ = std::string("Bright Dawn ") + BD_VERSION +
           (!app_.native_code          ? " (interpreted)"
            : app_.translated_build    ? " (translated)"
                                       : " (built game)");
  SDL_SetWindowTitle(app_.window, title_.c_str());
  // The frame log (launcher, Debug page), when it is on: each frame from
  // here on is a row.
  if (app_.settings.toggle(ui::key::kFrameLog)) {
    const std::filesystem::path path = frame_log_path();
    frame_log_ = std::make_unique<frame_log::File>(path);
    if (frame_log_->is_open()) {
      frame_log::state().sync = app_.settings.toggle(ui::key::kFrameLogSync);
      frame_log::set_enabled(true);
      log::info("frames", "the frame log is written to " + utf8(path) +
                              (frame_log::state().sync ? " (sync mode)" : " (normal mode)"));
    } else {
      log::warning("frames", "the frame log cannot be written to " + utf8(path));
      frame_log_.reset();
    }
  }
  // The performance report (--perf-report FILE; launcher, Debug page).
  if (!app_.options.perf_report.empty()) perf_path_ = app_.options.perf_report;
  else if (app_.settings.toggle(ui::key::kPerfReport)) perf_path_ = perf_report_path();
  if (!perf_path_.empty()) {
    perf_ = std::make_unique<debug::PerfReport>();
    for (const std::string& note : app_.start_notes) perf_->note(0, "fallback", note);
    if (!frame_log_) frame_log::state().sync = app_.settings.toggle(ui::key::kFrameLogSync);
    log::info("frames", "the performance report is written at the end, to " + utf8(perf_path_));
  }
  // Frame by frame: --pause-at and --step-count.
  stepper_.script(app_.options.pause_at, app_.options.step_count);
  describe_gpu();
  apply_settings(true);
  // Worker threads: the game on a thread of its own, but where a debug
  // option needs both on one (each frame held, a frame's scene written,
  // the 2D checked against the processor's, each GPU pass waited for, the
  // performance report's frames).
  {
    const unsigned threads = ui::worker_threads(app_.settings, static_cast<unsigned>(std::max(SDL_GetNumLogicalCPUCores(), 1)));
    std::string why_not;
    if (threads <= 1) why_not = "Worker threads is Off";
    else if (pause_step_) why_not = "frame by frame (debug) is on";
    else if (!app_.options.dump_3d.empty()) why_not = "--dump-3d is given";
    else if (app_.options.check_2d) why_not = "--check-2d is given";
    else if (frame_log::state().sync) why_not = "the frame log is in sync mode";
    else if (perf_) why_not = "the performance report is on";
    pipelined_ = why_not.empty();
    if (pipelined_) pipe_ = std::make_unique<FramePipe<FramePacket>>(kPipeDepth);
    log::writef(log::Level::Info, "game", "worker threads: %u; %s", threads,
                pipelined_ ? "the game runs on a thread of its own, the main thread draws"
                           : ("everything on one thread: " + why_not).c_str());
  }
  if (frame_log::enabled()) {
    // From here the console runs the game's code until the first frame ends.
    frame_log::restart(frame_log::kArm9);
    log_executed_ = console_->machine().executed();
    log_interpreted_ = console_->machine().statistics().interpreted_instructions;
  }
  second_started_ = SDL_GetTicksNS();
  clock_.tick(second_started_);
  return true;
}

void GameScreen::apply_settings(bool first) {
  const platform::Settings& s = app_.settings;
  settings_seen_ = s.revision();
  // Worker threads: the processor's 3D lines split between them (the game
  // on a thread of its own is chosen as it starts, in open()).
  console_->polygon_renderer().set_threads(
      ui::worker_threads(s, static_cast<unsigned>(std::max(SDL_GetNumLogicalCPUCores(), 1))));
  // The bindings (Settings, Controls), named as SDL names keys and
  // controller buttons. A name it does not know is reported once.
  keys_.clear();
  pad_buttons_.clear();
  for (const input::Binding& b : ui::keyboard_bindings(s)) {
    const SDL_Scancode code = SDL_GetScancodeFromName(b.control.c_str());
    if (code != SDL_SCANCODE_UNKNOWN) keys_.push_back({code, input::bit(b.button)});
    else if (unknown_controls_.insert(b.control).second) log::warning("input", "no key is called \"" + b.control + "\"");
  }
  for (const input::Binding& b : ui::controller_bindings(s)) {
    const SDL_GamepadButton button = SDL_GetGamepadButtonFromString(b.control.c_str());
    if (button != SDL_GAMEPAD_BUTTON_INVALID) pad_buttons_.push_back({button, input::bit(b.button)});
    else if (unknown_controls_.insert(b.control).second)
      log::warning("input", "no controller button is called \"" + b.control + "\"");
  }
  const std::string bottom_key = ui::hotkey_binding(s, ui::Hotkey::BottomScreenOnly, true);
  const std::string bottom_button = ui::hotkey_binding(s, ui::Hotkey::BottomScreenOnly, false);
  bottom_only_key_ = bottom_key.empty() ? SDL_SCANCODE_UNKNOWN : SDL_GetScancodeFromName(bottom_key.c_str());
  bottom_only_button_ =
      bottom_button.empty() ? SDL_GAMEPAD_BUTTON_INVALID : SDL_GetGamepadButtonFromString(bottom_button.c_str());
  // The debug hotkeys (launcher, Debug page), each while its setting is on.
  pause_step_ = s.toggle(key::kPauseStep) || app_.options.pause_at != 0;
  overlay_allowed_ = s.toggle(key::kFrameOverlay);
  if (first || !overlay_allowed_) overlay_shown_ = overlay_allowed_;
  capture_hotkey_ = s.toggle(key::kCaptureHotkey);
  debug_keys_.clear();
  for (const ui::Hotkey h : {ui::Hotkey::PauseFrame, ui::Hotkey::StepFrame, ui::Hotkey::ResumeFrame, ui::Hotkey::FrameOverlay,
                             ui::Hotkey::CaptureFrame}) {
    const bool on = h == ui::Hotkey::FrameOverlay ? overlay_allowed_ : h == ui::Hotkey::CaptureFrame ? capture_hotkey_ : pause_step_;
    if (!on) continue;
    const std::string k = ui::hotkey_binding(s, h, true), b = ui::hotkey_binding(s, h, false);
    debug_keys_.push_back({h, k.empty() ? SDL_SCANCODE_UNKNOWN : SDL_GetScancodeFromName(k.c_str()),
                           b.empty() ? SDL_GAMEPAD_BUTTON_INVALID : SDL_GetGamepadButtonFromString(b.c_str())});
  }
  // The overlay and the capture hotkey use the frame log's rows: it runs
  // without its file.
  if ((overlay_allowed_ || capture_hotkey_ || perf_) && !frame_log::enabled()) {
    ticks_per_us_ = frame_log::measure_ticks_per_us();
    frame_log::set_enabled(true);
    frame_log::restart(frame_log::kArm9);
  }
  // The known GPU issues' workarounds (debug/gpu_info.h), unless switched
  // off on the Debug page.
  workarounds_ = 0;
  if (s.toggle(key::kGpuWorkarounds))
    for (const debug::GpuIssue* issue : gpu_issues_) workarounds_ |= issue->workarounds;
  layout_ = ui::layout_options(s);
  // Screen filtering (gfx::ScreenFilter). The screens' own textures are
  // scaled nearest, except for Smooth; for SharpSmoothEdges they are first
  // enlarged into render targets, which are then scaled bilinear. Both
  // steps are done by the graphics hardware as it draws.
  filter_ = ui::screen_filter(s);
  for (SDL_Texture* texture : {top_, bottom_})
    SDL_SetTextureScaleMode(texture, filter_ == gfx::ScreenFilter::Smooth ? SDL_SCALEMODE_LINEAR : SDL_SCALEMODE_NEAREST);
  enlarged_stale_ = {true, true};
  // The 3D scenes: by the graphics hardware where it can, else here.
  bool hardware = ui::hardware_3d(s) && (workarounds_ & debug::kWorkaroundProcessor3D) == 0;
  if (hardware && !hardware_tried_) {
    hardware_tried_ = true;
    std::string why;
    if (!hardware_.open(app_.renderer, why)) {
      log::warning("3d", "the graphics hardware cannot draw 3D scenes, so the processor draws them: " + why);
      hardware_problem_ = "the graphics hardware cannot draw 3D scenes: " + why;
      if (perf_) perf_->note(frames_run_, "gpu_error", hardware_problem_);
    }
  }
  const bool wanted = hardware;
  hardware = hardware && hardware_.is_open() && !hardware_failed_;
  if (wanted && !hardware) console_->display().hardware_3d_failed(hardware_problem_);
  else console_->display().set_hardware_3d(hardware);
  // The 2D pictures: by the graphics hardware too, unless asked otherwise.
  console_->display().set_hardware_2d(hardware && !s.toggle(key::kProcessor2D) &&
                                      (workarounds_ & debug::kWorkaroundProcessor2D) == 0);
  console_->display().set_check_2d(app_.options.check_2d);
  hardware_.set_check_reuse(app_.options.check_2d);
  audio_.set(s.toggle(key::kSound), static_cast<int>(s.number(key::kVolume)));
  console_->sound_hardware().set_full_precision(s.value(key::kSoundQuality) != "original");
  console_->sound_hardware().set_interpolation(
      nds::interpolation_named(s.value(key::kInterpolation)).value_or(nds::Interpolation::kNone));
  const bool replace = s.toggle(key::kReplaceMusic);
  if (replace_music_ && !replace && music_) {
    // The game's own music again, from now on.
    music_->stop_all();
    for (unsigned p = 0; p < nds::SequencePlayer::kPlayers; ++p) console_->sound_driver().sequences().set_silent(p, false);
  }
  replace_music_ = replace;
  if (music_) {
    music_->set_enabled(replace);
    music_->set_volume(static_cast<float>(s.number(key::kMusicVolume)) / 100.0f);
  }
  // Dump assets (launcher, Debug).
  const std::string dump = s.value(key::kDumpAssets);
  const bool dump_textures = dump == "textures" || dump == "both", dump_sounds = dump == "sounds" || dump == "both";
  if ((dump_textures || dump_sounds) && !dump_ && !app_.user_data.empty()) {
    dump_ = std::make_unique<debug::AssetDump>(debug::dump_folder(app_.user_data));
    log::info("dump", "dumping " + dump + " to " + utf8(dump_->folder()));
  }
  if (dump_) dump_->set_kinds(dump_textures, dump_sounds);
  connect_dump();
  if (!hardware) shown_3d_ = {};
  // Widescreen: the main engine's screen wider (16:9 or 16:10), where the
  // graphics hardware draws.
  const nds::WideAspect was_aspect = aspect_;
  aspect_ = hardware ? ui::widescreen(s) : nds::kNotWide;
  wide_ = aspect_.wide();
  hardware_.set_wide(aspect_);
  hardware_.set_anti_aliasing(ui::msaa_samples(s));
  console_->geometry().set_wide(aspect_);
  console_->display().set_sides(wide_);
  // Only the touch screen is ever wide: the top screen stays 4:3, also
  // where it shows the main engine's wide picture (its middle).
  layout_.wide_screen = wide_ ? 1 : -1;
  layout_.wide_width = aspect_.ds_width();
  // The widescreen HUD: at the wide screen's edges, or centred as the game
  // puts it (nds::WideHud).
  wide_hud_ = wide_ && s.choice(key::kWidescreenHud) == "wide";
  // The title's logo on the touch screen too.
  title_logo_ = s.toggle(key::kTitleLogo);
  console_->geometry().set_wide_hud(wide_hud_);
  // Frame rate: the bottom screen's 3D drawn between the game's scenes,
  // with the graphics hardware. Original: as before, nothing recorded.
  const int rate = hardware ? ui::frame_rate(s) : 0;
  if (rate != frame_rate_) {
    frame_rate_ = rate;
    console_->geometry().set_recording(rate != 0);
    console_->display().set_blending(rate != 0);
    chain_ = Chain{};
    between_shown_ = false;
    between_cost_ns_ = 0;
    rate_paused_until_ = 0;
    rate_backoff_ = 0;
    rate_drops_seen_ = clock_.drops();
  }
  console_->polygon_renderer().set_edge_marking(ui::edge_marking(s));
  console_->polygon_renderer().keep_inputs(!app_.options.dump_3d.empty());
  using Filter = nds::PolygonRenderer::TextureFilter;
  const ui::TextureFilter textures = ui::texture_filter(s);
  console_->polygon_renderer().set_texture_filter(textures == ui::TextureFilter::Smooth       ? Filter::Bilinear
                                                  : textures == ui::TextureFilter::ThreePoint ? Filter::ThreePoint
                                                                                              : Filter::Nearest);
  // Vsync: adaptive where the system has it (a late picture is shown at
  // once rather than a whole refresh later), else plain. Without it the
  // window waits for the next step itself.
  const bool want_vsync = s.toggle(key::kVsync) || (workarounds_ & debug::kWorkaroundVsync) != 0;
  if (first || want_vsync != vsync_) {
    vsync_ = false;
    vsync_mode_ = "off";
    if (want_vsync && SDL_SetRenderVSync(app_.renderer, SDL_RENDERER_VSYNC_ADAPTIVE)) {
      vsync_ = true;
      vsync_mode_ = "adaptive";
    } else if (want_vsync && SDL_SetRenderVSync(app_.renderer, 1)) {
      vsync_ = true;
      vsync_mode_ = "every refresh";
    }
    if (!want_vsync) SDL_SetRenderVSync(app_.renderer, 0);
    log::info("window", std::string("vsync ") + (vsync_ ? "on" : want_vsync ? "asked for, but not available" : "off"));
  }
  const bool full = s.toggle(key::kFullscreen);
  if (first || full != fullscreen_applied_) {
    fullscreen_applied_ = full;
    if (!first || full) {
      SDL_SetWindowFullscreen(app_.window, full);
      log::info("window", full ? "full screen" : "in a window");
    }
  }
  const long long scale = s.number(key::kScale);
  if (first || scale != scale_applied_ || aspect_ != was_aspect) {
    scale_applied_ = scale;
    if ((SDL_GetWindowFlags(app_.window) & (SDL_WINDOW_FULLSCREEN | SDL_WINDOW_MAXIMIZED)) == 0) {
      const gfx::Point size = gfx::window_size(static_cast<int>(scale), layout_);
      SDL_SetWindowSize(app_.window, size.x, size.y);
    }
  }
  if (first) {
    log::writef(log::Level::Info, "game", "screens %s%s, %s, filter %s, gap %d; 3D textures %s",
                layout_.arrangement == gfx::Arrangement::Stacked      ? "one above the other"
                : layout_.arrangement == gfx::Arrangement::SideBySide ? "side by side"
                                                                      : "the touch screen alone",
                layout_.bottom_first ? ", touch screen first" : "",
                layout_.scaling == gfx::Scaling::WholeNumbers ? "whole-number scaling" : "filling the window",
                filter_ == gfx::ScreenFilter::SharpSmoothEdges ? "sharp pixels, smooth edges"
                : filter_ == gfx::ScreenFilter::Smooth         ? "smooth"
                                                               : "sharp",
                layout_.gap,
                textures == ui::TextureFilter::Smooth       ? "smooth"
                : textures == ui::TextureFilter::ThreePoint ? "three-point"
                                                            : "sharp");
  }
}

bool GameScreen::frame() {
  ++frames_run_;
  view_ = FrameView::of(*console_, frames_run_);
  update_music();
  audio_.play(mixer_.mix());
  keep_capture();
  if (!handle_events()) return false;
  if (menu_open_ && !run_menu()) return false;
  if (app_.settings.revision() != settings_seen_) apply_settings(false);
  read_input();
  const bool capture_last = app_.options.frames != 0 && frames_run_ == app_.options.frames && !app_.options.capture.empty();
  const bool capture_now = capture_last || (app_.options.capture_every != 0 && !app_.options.capture.empty() &&
                                            frames_run_ >= app_.options.capture_from && frames_run_ % app_.options.capture_every == 0);
  const bool show = app_.options.unthrottled || clock_.frame_done(SDL_GetTicksNS());
  // Late: the frame ended after the next was due (a frame left unshown, or
  // time dropped), as the emulation thread counts it when pipelined.
  late_ = !app_.options.unthrottled && (!show || clock_.drops() != late_drops_seen_);
  late_drops_seen_ = clock_.drops();
  if (clock_.drops() != drops_logged_) {
    const std::uint64_t now = SDL_GetTicksNS();
    if (drops_logged_at_ == 0 || now - drops_logged_at_ >= 10'000'000'000ull) {
      log::writef(log::Level::Info, "game",
                  "behind real time: the game runs slower than the console would (time dropped %" PRIu64
                  " times so far)",
                  clock_.drops());
      drops_logged_ = clock_.drops();
      drops_logged_at_ = now;
    }
  }
  if (!app_.options.dump_3d.empty() && frames_run_ == app_.options.frames) dump_3d();
  // Frame rate: where the game falls behind real time with the pictures
  // between (a frame left unshown, or time dropped), they are left out for
  // a while, longer each time, and the screen is drawn as with Original,
  // so that they never slow the game.
  bool rate_on = frame_rate_ != 0;
  if (rate_on && !app_.options.unthrottled) {
    if (!show || clock_.drops() != rate_drops_seen_) {
      rate_drops_seen_ = clock_.drops();
      if (frames_run_ >= rate_paused_until_) {
        rate_paused_until_ = frames_run_ + (kRatePause << std::min(rate_backoff_, 5u));
        if (rate_backoff_++ == 0)
          log::info("game", "frame rate: the game ran behind real time; the pictures between are left out for a while");
      }
    } else if (frames_run_ >= rate_paused_until_ + kRateSettled) {
      rate_backoff_ = 0;
    }
    rate_on = frames_run_ >= rate_paused_until_;
  }
  if (!show && !capture_now) {
    count_rates(true, false);
    return true;
  }
  return present_frame(capture_now, capture_last, rate_on);
}

// The pictures of the frame in view_: its own, and with Frame rate those
// between it and the next; each presented. Unthrottled, all of the frame's
// at once; else as the clock says, until the next frame is due.
bool GameScreen::present_frame(bool capture_now, bool capture_last, bool rate_on) {
  // Frame rate: the bottom screen is drawn by draw_between(), at the times
  // of its pictures. Unthrottled, those are evenly spaced on a clock of the
  // frames run, so that each is as it would be shown.
  const double step_ns = 1e9 * static_cast<double>(platform::FrameClock::kCyclesPerFrame) /
                         static_cast<double>(platform::FrameClock::kCyclesPerSecond);
  // With vsync, at most as many pictures as the screen refreshes: more
  // would each wait for a refresh, and the game would fall behind.
  // (Unthrottled, for tests and the frame log, the rate as chosen.)
  double rate = frame_rate_;
  if (rate != 0 && vsync_ && !app_.options.unthrottled) {
    const SDL_DisplayMode* mode = SDL_GetCurrentDisplayMode(SDL_GetDisplayForWindow(app_.window));
    if (mode != nullptr && mode->refresh_rate > 0) rate = std::min(rate, static_cast<double>(mode->refresh_rate));
  }
  if (!rate_on) rate = 0;
  const double slot_ns = rate != 0 ? 1e9 / rate : 0;
  const double frame_start_ns = static_cast<double>(view_.frame - 1) * step_ns;
  double next_slot = rate != 0 ? std::ceil(frame_start_ns / slot_ns) : 0;
  upload_screens(rate != 0);
  picture_in_frame_ = 0;
  for (bool first = true;; first = false) {
    if (rate != 0) {
      if (app_.options.unthrottled) {
        const double at_ns = std::max(next_slot * slot_ns, frame_start_ns);
        picture_ns_ = static_cast<std::uint64_t>(at_ns);
        draw_between((at_ns - frame_start_ns) / step_ns, first);
        next_slot += 1;
      } else {
        const std::uint64_t now = SDL_GetTicksNS();
        const auto slot = static_cast<std::uint64_t>(static_cast<double>(now) / slot_ns);
        // A picture for each slot of the rate's time, but not where it
        // would make the next step late.
        const bool time_left = static_cast<double>(clock_.until_due()) > 1.5 * between_cost_ns_ + 500'000.0;
        if (first || (slot != picture_slot_ && time_left)) {
          picture_slot_ = slot;
          picture_ns_ = now;
          if (draw_between(clock_.alpha(), first)) {
            const double cost = static_cast<double>(SDL_GetTicksNS() - now);
            between_cost_ns_ = between_cost_ns_ == 0 ? cost : 0.9 * between_cost_ns_ + 0.1 * cost;
          }
        }
      }
    }
    // With the frame log on, the filter passes are recorded and the wait
    // for the swapchain is made before the picture is presented, so that
    // each has a time of its own.
    {
      frame_log::Scope frame_log_scope(frame_log::kFilter);
      draw();
      if (frame_log::enabled()) SDL_FlushRenderer(app_.renderer);
    }
    if ((first || (rate != 0 && app_.options.unthrottled)) && capture_now) capture(capture_last);
    if (first && capture_asked_) capture_this_frame();
    if (overlay_shown_) {
      frame_log::Scope frame_log_scope(frame_log::kFilter);
      draw_overlay();
    }
    if (frame_log::enabled() && app_.gpu != nullptr) {
      frame_log::Scope frame_log_scope(frame_log::kVsyncWait);
      SDL_WaitForGPUSwapchain(app_.gpu, app_.window);
    }
    {
      frame_log::Scope frame_log_scope(frame_log::kPresent);
      SDL_RenderPresent(app_.renderer);
    }
    if (frame_log::state().sync && app_.gpu != nullptr) {
      frame_log::Scope frame_log_scope(frame_log::kPresentGpu);
      SDL_WaitForGPUIdle(app_.gpu);
    }
    ++frame_log::state().counts.pictures;
    count_rates(first, true);
    ++picture_in_frame_;
    if (app_.options.unthrottled) {
      // The next picture of the rate, if its time is in this frame.
      if (rate != 0 && next_slot * slot_ns < frame_start_ns + step_ns) continue;
      break;
    }
    if (!vsync_) {
      std::uint64_t wait = clock_.until_due();
      // Frame rate: to the next picture's time, if that comes first.
      if (rate != 0) {
        const double next = (std::floor(static_cast<double>(SDL_GetTicksNS()) / slot_ns) + 1) * slot_ns;
        const double until = next - static_cast<double>(SDL_GetTicksNS());
        if (until > 0 && until < static_cast<double>(wait)) wait = static_cast<std::uint64_t>(until);
      }
      frame_log::Scope frame_log_scope(frame_log::kPaceWait);
      if (wait != 0) SDL_DelayPrecise(wait);
    }
    clock_.tick(SDL_GetTicksNS());
    if (clock_.step_due()) break;
    // Waiting for the next step: the window stays responsive.
    if (!handle_events()) return false;
    if (menu_open_) break;
  }
  return true;
}

// Pipelined (Worker threads; docs/DEVELOPMENT.md, "The thread model"): the
// emulation thread's part of frame(), at each frame's end. The input and
// the settings it uses come from the main thread (live_, config_); the
// frame's outputs go to it in a packet. Throttled, it keeps the console's
// pace on a clock of its own, and never waits for the screen.
bool GameScreen::emulation_frame() {
  bool held = false;
  {
    frame_log::Scope frame_log_scope(frame_log::kPaceWait);
    if (!pipe_->between_frames()) return false;
    held = pipe_->was_held();
  }
  // The time held (the menu, a setting changed) is no frame's.
  if (held) emulation_clock_.restart(SDL_GetTicksNS());
  ++frames_run_;
  update_music();
  audio_.play(mixer_.mix());
  LiveInput live;
  EmulationConfig config;
  {
    std::lock_guard<std::mutex> lock(live_mutex_);
    live = live_;
    config = config_;
  }
  apply_input(live, config);
  FramePacket& p = pipe_->free_packet();
  p.frame = frames_run_;
  p.capture_last = app_.options.frames != 0 && frames_run_ == app_.options.frames && !app_.options.capture.empty();
  p.capture_now = p.capture_last ||
                  (app_.options.capture_every != 0 && !app_.options.capture.empty() &&
                   frames_run_ >= app_.options.capture_from && frames_run_ % app_.options.capture_every == 0);
  {
    frame_log::Scope frame_log_scope(frame_log::kHost);
    p.take(*console_, config.between);
  }
  p.late = false;
  p.next_due_ns = 0;
  if (!app_.options.unthrottled) {
    const std::uint64_t now = SDL_GetTicksNS();
    p.late = !emulation_clock_.frame_done(now) || emulation_clock_.drops() != emulation_drops_;
    emulation_drops_ = emulation_clock_.drops();
    p.next_due_ns = now + emulation_clock_.until_due();
  }
  // The frame log's row so far: this thread's times and counts.
  p.logged = frame_log::enabled();
  if (p.logged) {
    frame_log::State& s = frame_log::state();
    frame_log::switch_to(s.current);
    std::copy(std::begin(s.spent), std::end(s.spent), std::begin(p.spent));
    p.switches = s.switches;
    p.counts = s.counts;
    const std::uint64_t executed = console_->machine().executed();
    const std::uint64_t interpreted = console_->machine().statistics().interpreted_instructions;
    p.instructions = executed - log_executed_;
    p.interpreted = interpreted - log_interpreted_;
    log_executed_ = executed;
    log_interpreted_ = interpreted;
    for (std::uint64_t& t : s.spent) t = 0;
    s.switches = 0;
    const frame_log::Counts kept = s.counts;
    s.counts = frame_log::Counts{};
    s.counts.edge_marking = kept.edge_marking;
    s.counts.anti_aliasing = kept.anti_aliasing;
    s.counts.fog = kept.fog;
  }
  if (!pipe_->push(p)) return false;
  if (app_.options.unthrottled) return true;
  // The console's pace: asleep until the next frame is due.
  frame_log::Scope frame_log_scope(frame_log::kPaceWait);
  for (;;) {
    emulation_clock_.tick(SDL_GetTicksNS());
    if (emulation_clock_.step_due()) break;
    SDL_DelayPrecise(emulation_clock_.until_due());
  }
  return true;
}

// Pipelined: the main thread's loop, while the emulation thread runs. Each
// packet's capture is made, in order; the newest is drawn and shown, and
// with Frame rate the pictures between it and the next are made from it
// until the next comes. Unthrottled (tests), every packet is drawn as
// frame() draws it, so that every picture is as with Worker threads Off.
void GameScreen::run_pipelined() {
  publish_config();
  const double step_ns = 1e9 * static_cast<double>(platform::FrameClock::kCyclesPerFrame) /
                         static_cast<double>(platform::FrameClock::kCyclesPerSecond);
  const auto hold = [&](const auto& work) {
    hold_emulation();
    const bool go_on = work();
    release_emulation();
    return go_on;
  };
  for (;;) {
    if (!handle_events()) break;
    if (menu_open_ && !hold([&] { return run_menu(); })) break;
    if (app_.settings.revision() != settings_seen_) hold([&] {
        apply_settings(false);
        return true;
      });
    {
      const LiveInput live = sample_input(shown_packet_ != nullptr ? shown_packet_->hud_plan : nds::HudPlan{});
      std::lock_guard<std::mutex> lock(live_mutex_);
      live_ = live;
    }
    const bool unthrottled = app_.options.unthrottled;
    // The packets handed over: each one's capture, in order; the newest
    // drawn (unthrottled: each).
    FramePacket* newest = nullptr;
    while (FramePacket* p = pipe_->take()) {
      if (newest != nullptr) {
        // Late, so left unshown; but one to be written to a file is drawn.
        if (newest->capture_now)
          show_packet(*newest, false);
        else
          count_rates(true, false);
        finish_row(*newest);
        pipe_->give_back(newest);
      }
      newest = p;
      if (unthrottled) {
        show_packet(*p, true);
        finish_row(*p);
        pipe_->give_back(shown_packet_);
        shown_packet_ = p;
        newest = nullptr;
        if (!handle_events()) break;
      } else {
        view_ = FrameView::of(*p);
        keep_capture();
      }
    }
    if (end_ != GameEnd::Running) break;
    if (newest != nullptr) {
      show_packet(*newest, false);
      finish_row(*newest);
      pipe_->give_back(shown_packet_);
      shown_packet_ = newest;
      continue;
    }
    if (pipe_->ended() && pipe_->waiting() == 0) break;
    // Frame rate: a picture between, at the next slot of the rate's time.
    const int rate = frame_rate_ != 0 && !unthrottled && shown_packet_ != nullptr && shown_packet_->between ? frame_rate_ : 0;
    double wait_ns = step_ns / 2;
    if (rate != 0) {
      double slot_ns = 1e9 / rate;
      if (vsync_) {
        const SDL_DisplayMode* mode = SDL_GetCurrentDisplayMode(SDL_GetDisplayForWindow(app_.window));
        if (mode != nullptr && mode->refresh_rate > 0) slot_ns = std::max(slot_ns, 1e9 / mode->refresh_rate);
      }
      const std::uint64_t now = SDL_GetTicksNS();
      const auto slot = static_cast<std::uint64_t>(static_cast<double>(now) / slot_ns);
      if (slot != picture_slot_) {
        picture_slot_ = slot;
        picture_ns_ = now;
        const double at = std::clamp(1.0 - (static_cast<double>(shown_packet_->next_due_ns) - static_cast<double>(now)) / step_ns,
                                     0.0, 0.999);
        if (draw_between(at, false)) {
          {
            frame_log::Scope frame_log_scope(frame_log::kFilter);
            draw();
          }
          if (overlay_shown_) draw_overlay();
          wait_for_swapchain();
          {
            frame_log::Scope frame_log_scope(frame_log::kPresent);
            SDL_RenderPresent(app_.renderer);
          }
          ++frame_log::state().counts.pictures;
          ++picture_in_frame_;
          count_rates(false, true);
          continue;
        }
      }
      wait_ns = std::min(wait_ns, (std::floor(static_cast<double>(now) / slot_ns) + 1) * slot_ns - static_cast<double>(now));
    }
    // Nothing to show: asleep until a packet comes, or the next picture's
    // time.
    frame_log::Scope frame_log_scope(frame_log::kPaceWait);
    pipe_->wait(std::chrono::nanoseconds(static_cast<std::int64_t>(std::max(wait_ns, 100'000.0))));
  }
  // The emulation stops at its next frame (or now, if it waits for room).
  pipe_->stop();
}

// Pipelined: draws and shows `packet`'s own picture (after its capture,
// which unthrottled is made here too).
void GameScreen::show_packet(FramePacket& packet, bool unthrottled) {
  view_ = FrameView::of(packet);
  if (unthrottled) {
    keep_capture();
    present_frame(packet.capture_now, packet.capture_last, frame_rate_ != 0 && packet.between);
    return;
  }
  const bool rate = frame_rate_ != 0 && packet.between;
  upload_screens(rate);
  picture_in_frame_ = 0;
  if (rate) {
    const std::uint64_t now = SDL_GetTicksNS();
    picture_ns_ = now;
    const double step_ns = 1e9 * static_cast<double>(platform::FrameClock::kCyclesPerFrame) /
                           static_cast<double>(platform::FrameClock::kCyclesPerSecond);
    const double at =
        std::clamp(1.0 - (static_cast<double>(packet.next_due_ns) - static_cast<double>(now)) / step_ns, 0.0, 0.999);
    draw_between(at, true);
  }
  {
    frame_log::Scope frame_log_scope(frame_log::kFilter);
    draw();
  }
  if (packet.capture_now) capture(packet.capture_last);
  if (capture_asked_) capture_this_frame();
  if (overlay_shown_) draw_overlay();
  wait_for_swapchain();
  {
    frame_log::Scope frame_log_scope(frame_log::kPresent);
    SDL_RenderPresent(app_.renderer);
  }
  ++frame_log::state().counts.pictures;
  ++picture_in_frame_;
  count_rates(true, true);
}

// Pipelined: before a picture is presented, until the graphics hardware has
// room for it. The main thread hands it work (each packet's capture, the
// pictures) faster than a slow one does it; without a wait, the work and what
// it holds would pile up without end. Only the main thread waits here.
void GameScreen::wait_for_swapchain() {
  if (app_.gpu == nullptr) return;
  frame_log::Scope frame_log_scope(frame_log::kVsyncWait);
  SDL_WaitForGPUSwapchain(app_.gpu, app_.window);
}

// Pipelined: the frame log's row of `packet`: the emulation thread's times
// and counts with the main thread's since the row before.
void GameScreen::finish_row(FramePacket& packet) {
  if (!packet.logged || !frame_log::enabled()) return;
  frame_log::State& s = frame_log::state();
  frame_log::switch_to(s.current);
  const double per_us = frame_log_ ? frame_log_->ticks_per_us() : ticks_per_us_;
  Row row;
  row.frame = packet.frame;
  std::uint64_t spent[frame_log::kColumns] = {};
  double main_total = 0, emulation_total = 0;
  for (int i = 0; i < frame_log::kColumns; ++i) {
    spent[i] = packet.spent[i] + s.spent[i];
    main_total += static_cast<double>(s.spent[i]);
    emulation_total += static_cast<double>(packet.spent[i]);
  }
  row.spent = spent;
  row.switches = packet.switches + s.switches;
  frame_log::Counts counts = packet.counts;
  const frame_log::Counts& m = s.counts;
  counts.gpu_vertices += m.gpu_vertices;
  counts.scene_draws += m.scene_draws;
  counts.scene_textures += m.scene_textures;
  counts.textures_decoded += m.textures_decoded;
  counts.decoded_bytes += m.decoded_bytes;
  counts.textures_uploaded += m.textures_uploaded;
  counts.texture_bytes += m.texture_bytes;
  counts.screen_bytes += m.screen_bytes;
  counts.vertex_bytes += m.vertex_bytes;
  counts.bank_bytes += m.bank_bytes;
  counts.raster_bytes += m.raster_bytes;
  counts.video_bytes += m.video_bytes;
  counts.gpu_captures += m.gpu_captures;
  counts.gpu_passes += m.gpu_passes;
  counts.gpu_pixels += m.gpu_pixels;
  counts.screens_reused += m.screens_reused;
  counts.pictures += m.pictures;
  counts.capture_textures += m.capture_textures;
  counts.targets_made += m.targets_made;
  counts.capture_made = counts.capture_made || m.capture_made;
  counts.raster_ran = counts.raster_ran || m.raster_ran;
  row.counts = &counts;
  row.instructions = packet.instructions;
  row.interpreted = packet.interpreted;
  row.main_control = packet.main_control;
  row.main_thread_us = main_total / per_us;
  row.emulation_thread_us = emulation_total / per_us;
  row.late = packet.late;
  const FrameView view = view_;
  view_ = FrameView::of(packet);
  write_row(row);
  view_ = view;
  for (std::uint64_t& t : s.spent) t = 0;
  s.switches = 0;
  s.counts = frame_log::Counts{};
}

// The frame log's row: the times since the last row (they add
// up to total_us), then counts, then flags.
void GameScreen::log_frame() {
  if (!frame_log::enabled()) return;
  frame_log::State& s = frame_log::state();
  frame_log::switch_to(s.current);  // The times up to now.
  const double per_us = frame_log_ ? frame_log_->ticks_per_us() : ticks_per_us_;
  Row row;
  row.frame = frames_run_;
  row.spent = s.spent;
  row.switches = s.switches;
  row.counts = &s.counts;
  const std::uint64_t executed = console_->machine().executed();
  const std::uint64_t interpreted = console_->machine().statistics().interpreted_instructions;
  row.instructions = executed - log_executed_;
  row.interpreted = interpreted - log_interpreted_;
  log_executed_ = executed;
  log_interpreted_ = interpreted;
  row.main_control = console_->display().main_engine().control();
  double total = 0;
  for (std::uint64_t t : s.spent) total += static_cast<double>(t);
  row.main_thread_us = total / per_us;
  row.late = late_;
  write_row(row);
  // The next row: times from now; the scene's flags stay until the next scene.
  for (std::uint64_t& t : s.spent) t = 0;
  s.switches = 0;
  const frame_log::Counts kept = s.counts;
  s.counts = frame_log::Counts{};
  s.counts.edge_marking = kept.edge_marking;
  s.counts.anti_aliasing = kept.anti_aliasing;
  s.counts.fog = kept.fog;
}

void GameScreen::write_row(const Row& row) {
  const double per_us = frame_log_ ? frame_log_->ticks_per_us() : ticks_per_us_;
  const frame_log::State& s = frame_log::state();
  const bool hardware = hardware_.is_open() && !hardware_failed_ && ui::hardware_3d(app_.settings);
  if (row_names_.empty()) {
    std::vector<std::string>& names = row_names_;
    names = {"frame", "total_us"};
    for (const char* n : frame_log::kColumnNames) names.emplace_back(n);
    for (const char* n : {"arm9_instructions", "interpreted_instructions", "polygons", "vertices", "gpu_vertices", "scene_draws",
                          "scene_textures", "textures_decoded", "decoded_bytes", "textures_uploaded", "texture_bytes",
                          "screen_bytes", "video_bytes", "vertex_bytes", "bank_bytes", "raster_bytes", "gpu_captures", "gpu_passes",
                          "gpu_pixels", "screens_reused", "pictures", "capture_textures", "timer_switches", "shown", "gpu_3d",
                          "3d_top", "3d_bottom", "capture_made", "capture_shown", "raster_ran", "edge_marking", "anti_aliasing", "fog", "scale", "main_on_top",
                          "main_thread_us", "emulation_thread_us", "late"})
      names.emplace_back(n);
  }
  if (frame_log_ && !frame_log_->started()) {
    std::string driver = "none", device = "none", version;
    if (app_.gpu != nullptr) {
      if (const char* d = SDL_GetGPUDeviceDriver(app_.gpu)) driver = d;
      const SDL_PropertiesID props = SDL_GetGPUDeviceProperties(app_.gpu);
      if (const char* n = SDL_GetStringProperty(props, SDL_PROP_GPU_DEVICE_NAME_STRING, nullptr)) device = n;
      const char* dn = SDL_GetStringProperty(props, SDL_PROP_GPU_DEVICE_DRIVER_NAME_STRING, nullptr);
      const char* dv = SDL_GetStringProperty(props, SDL_PROP_GPU_DEVICE_DRIVER_VERSION_STRING, nullptr);
      const char* di = SDL_GetStringProperty(props, SDL_PROP_GPU_DEVICE_DRIVER_INFO_STRING, nullptr);
      version = std::string(dn != nullptr ? dn : "") + (dv != nullptr ? std::string(" ") + dv : "") +
                (di != nullptr ? std::string(" (") + di + ")" : "");
    }
    int w = 0, h = 0;
    SDL_GetWindowSizeInPixels(app_.window, &w, &h);
    const int scale = scale_3d();
    const char* filter = filter_ == gfx::ScreenFilter::SharpSmoothEdges ? "sharp pixels, smooth edges"
                         : filter_ == gfx::ScreenFilter::Smooth         ? "smooth"
                                                                        : "sharp";
    char line[1024];
    std::snprintf(line, sizeof line,
                  "Bright Dawn frame log | GPU driver: %s, %s | device: %s | window: %d x %d | 3D resolution: %dx "
                  "(%d x %d, setting %s) | screen filter: %s | renderer: %s, 3D by %s | mode: %s",
                  driver.c_str(), version.empty() ? "version unknown" : version.c_str(), device.c_str(), w, h, scale,
                  256 * scale, 192 * scale, app_.settings.choice(ui::key::k3DResolution).c_str(), filter,
                  SDL_GetRendererName(app_.renderer) != nullptr ? SDL_GetRendererName(app_.renderer) : "none",
                  hardware ? "the graphics hardware" : "the processor",
                  s.sync ? "sync (each GPU pass is waited for: its time is its GPU time; the frame rate is lower)"
                         : "normal (CPU times only: GPU passes are not waited for)");
    char second[512];
    std::snprintf(second, sizeof second,
                  "times in microseconds, each frame split so that the times add up to total_us; the timer costs "
                  "about %.0f ns a switch (timer_switches); vsync %s; game code: %s",
                  frame_log_->ns_per_switch(), vsync_ ? "on" : "off", title_.c_str());
    frame_log_->start({line, second}, row_names_);
  }
  std::vector<double> v;
  v.reserve(80);
  v.push_back(static_cast<double>(row.frame));
  double total = 0;
  for (int i = 0; i < frame_log::kColumns; ++i) total += static_cast<double>(row.spent[i]);
  v.push_back(total / per_us);
  for (int i = 0; i < frame_log::kColumns; ++i) v.push_back(static_cast<double>(row.spent[i]) / per_us);
  const std::uint64_t all = row.instructions, by_interpreter = row.interpreted;
  const frame_log::Counts& c = *row.counts;
  for (std::uint64_t n : {all - std::min(all, by_interpreter), by_interpreter, c.polygons, c.vertices, c.gpu_vertices, c.scene_draws,
                          c.scene_textures, c.textures_decoded, c.decoded_bytes, c.textures_uploaded, c.texture_bytes,
                          c.screen_bytes, c.video_bytes, c.vertex_bytes, c.bank_bytes, c.raster_bytes, c.gpu_captures, c.gpu_passes,
                          c.gpu_pixels, c.screens_reused, c.pictures, c.capture_textures, row.switches})
    v.push_back(static_cast<double>(n));
  const FrameView& view = view_;
  const bool main_on_top = (view.power_control & nds::Display::kMainOnTop) != 0;
  const std::uint32_t control = row.main_control;
  const bool main_3d = (control & 0x108u) == 0x108u && ((control >> 16) & 3) == 1;
  const auto filled = [&](int i) { return view.fills[static_cast<std::size_t>(i)]->fill != nds::Display::Fill::kNone; };
  const auto captured = [&](int i) { return view.fills[static_cast<std::size_t>(i)]->fill == nds::Display::Fill::kCapture; };
  const bool top_3d = filled(0) || (main_on_top && main_3d), bottom_3d = filled(1) || (!main_on_top && main_3d);
  for (bool f : {c.pictures != 0, hardware, top_3d, bottom_3d, c.capture_made, captured(0) || captured(1), c.raster_ran,
                 c.edge_marking, c.anti_aliasing, c.fog})
    v.push_back(f ? 1 : 0);
  v.push_back(hardware ? scale_3d() : 1);
  v.push_back(main_on_top ? 1 : 0);
  v.push_back(row.main_thread_us);
  v.push_back(row.emulation_thread_us);
  v.push_back(row.late ? 1 : 0);
  if (frame_log_) frame_log_->row(v);
  row_values_ = v;
  if (perf_) {
    debug::PerfFrame f;
    f.frame = row.frame;
    f.total_us = total / per_us;
    for (std::size_t i = 0; i < f.us.size(); ++i) f.us[i] = static_cast<float>(static_cast<double>(row.spent[i]) / per_us);
    f.polygons = static_cast<std::uint32_t>(c.polygons);
    f.vertices = static_cast<std::uint32_t>(c.vertices);
    f.shown = c.pictures != 0;
    f.top_3d = top_3d;
    f.bottom_3d = bottom_3d;
    f.capture_shown = captured(0) || captured(1);
    f.top_2d_gpu = view.lines[0]->by_hardware;
    f.bottom_2d_gpu = view.lines[1]->by_hardware;
    f.gpu_3d = hardware;
    if (c.textures_uploaded != 0) f.events |= debug::kEventAtlasRefill;
    if (c.targets_made != 0) f.events |= debug::kEventPipeline;
    if (c.gpu_captures != 0 || c.capture_made || captured_this_frame_) f.events |= debug::kEventCapture;
    perf_->add(f);
  }
  captured_this_frame_ = false;
  if (!capture_row_pending_.empty()) {
    write_capture_row(capture_row_pending_);
    capture_row_pending_.clear();
  }
}

void GameScreen::switch_bottom_screen_only() {
  for (const auto& [key, value] : ui::bottom_screen_switch(app_.settings)) app_.set_setting(key, value);
}

bool GameScreen::handle_window_key(const SDL_KeyboardEvent& k) {
  if (k.scancode != SDL_SCANCODE_UNKNOWN && k.scancode == bottom_only_key_) {
    switch_bottom_screen_only();
    return true;
  }
  if (k.scancode == SDL_SCANCODE_F11 || (k.scancode == SDL_SCANCODE_RETURN && (k.mod & SDL_KMOD_ALT) != 0)) {
    app_.set_setting(key::kFullscreen, app_.settings.toggle(key::kFullscreen) ? "off" : "on");
    return true;
  }
  if (k.scancode == SDL_SCANCODE_TAB) {
    app_.set_setting(key::kArrangement,
                     app_.settings.choice(key::kArrangement) == "stacked" ? "side_by_side" : "stacked");
    return true;
  }
  if (k.scancode == SDL_SCANCODE_F12) {
    app_.set_setting(key::kScaling, app_.settings.choice(key::kScaling) == "whole" ? "fill" : "whole");
    return true;
  }
  return false;
}

bool GameScreen::handle_events() {
  SDL_Event event;
  while (SDL_PollEvent(&event)) {
    switch (event.type) {
      case SDL_EVENT_QUIT:
        log::info("window", "closed");
        end_ = GameEnd::Quit;
        return false;
      case SDL_EVENT_KEY_DOWN:
        if (event.key.repeat) break;
        if (event.key.scancode == SDL_SCANCODE_ESCAPE) {
          menu_open_ = true;
        } else if (!debug_hotkey(event.key.scancode, SDL_GAMEPAD_BUTTON_INVALID)) {
          handle_window_key(event.key);
        }
        break;
      case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
        if (event.gbutton.button == SDL_GAMEPAD_BUTTON_GUIDE) menu_open_ = true;
        else if (debug_hotkey(SDL_SCANCODE_UNKNOWN, static_cast<SDL_GamepadButton>(event.gbutton.button))) break;
        else if (bottom_only_button_ != SDL_GAMEPAD_BUTTON_INVALID && event.gbutton.button == bottom_only_button_)
          switch_bottom_screen_only();
        break;
      case SDL_EVENT_GAMEPAD_ADDED:
        add_gamepad(event.gdevice.which);
        break;
      case SDL_EVENT_GAMEPAD_REMOVED:
        remove_gamepad(event.gdevice.which);
        break;
      case SDL_EVENT_WINDOW_FOCUS_LOST:
        log::debug("window", "lost the keyboard");
        break;
      case SDL_EVENT_WINDOW_FOCUS_GAINED:
        log::debug("window", "has the keyboard");
        break;
      case SDL_EVENT_RENDER_TARGETS_RESET:
        // The enlarged screens' contents were lost: made again.
        enlarged_stale_ = {true, true};
        break;
      case SDL_EVENT_RENDER_DEVICE_RESET:
        log::warning("window", "the graphics device was reset");
        if (perf_) perf_->note(view_.frame, "device_lost", "the graphics device was reset (SDL_EVENT_RENDER_DEVICE_RESET)");
        enlarged_stale_ = {true, true};
        hardware_.forget_screens();
        break;
      case SDL_EVENT_WINDOW_RESIZED:
        log::writef(log::Level::Debug, "window", "%d by %d", event.window.data1, event.window.data2);
        break;
      default:
        break;
    }
    // The program's screens follow the display's scale even while hidden.
    if (event.type == SDL_EVENT_WINDOW_DISPLAY_SCALE_CHANGED) app_.gui.process_event(event);
  }
  return true;
}

void GameScreen::add_gamepad(SDL_JoystickID id) {
  for (SDL_Gamepad* pad : gamepads_)
    if (SDL_GetGamepadID(pad) == id) return;
  if (SDL_Gamepad* pad = SDL_OpenGamepad(id)) {
    gamepads_.push_back(pad);
    const char* name = SDL_GetGamepadName(pad);
    log::info("input", std::string("controller connected: ") + (name != nullptr ? name : "(no name)"));
  } else {
    log::warning("input", std::string("a controller could not be opened: ") + SDL_GetError());
  }
}

void GameScreen::remove_gamepad(SDL_JoystickID id) {
  for (auto it = gamepads_.begin(); it != gamepads_.end(); ++it) {
    if (SDL_GetGamepadID(*it) == id) {
      const char* name = SDL_GetGamepadName(*it);
      log::info("input", std::string("controller disconnected: ") + (name != nullptr ? name : "(no name)"));
      SDL_CloseGamepad(*it);
      gamepads_.erase(it);
      return;
    }
  }
}

void GameScreen::read_input() {
  apply_input(sample_input(console_->display().hud_plan()), emulation_config());
}

GameScreen::EmulationConfig GameScreen::emulation_config() const {
  EmulationConfig c;
  // The scene is made during the frame, for the resolution it is drawn at.
  c.fine_positions = app_.settings.toggle(key::kFineCoordinates) && scale_3d() > 1;
  // The HUD moves by a side's width, in whole DS pixels.
  c.hud_shift = wide_hud_ ? Hardware3D::side_shift(scale_3d(), aspect_) : 0;
  // The modern versions of the effects, as Hardware3D::modern_effects().
  c.modern_effects = scale_3d() > 1 || wide_;
  c.between = frame_rate_ != 0;
  c.hud_touch = wide_hud_ && layout_.wide_screen == 1;
  c.analog_walking = app_.settings.toggle(key::kAnalogWalking);
  c.skip_opening = app_.settings.toggle(key::kSkipOpening);
  return c;
}

void GameScreen::publish_config() {
  const EmulationConfig c = emulation_config();
  std::lock_guard<std::mutex> lock(live_mutex_);
  config_ = c;
}

namespace {

// The widescreen HUD's moved elements on the touch screen.
std::vector<gfx::TouchMove> touch_moves(const nds::HudPlan& plan) {
  std::vector<gfx::TouchMove> moves;
  for (unsigned i = 0; i < plan.touch_count; ++i) {
    const nds::HudPlan::Touch& t = plan.touches[i];
    moves.push_back({t.x0, t.y0, t.x1, t.y1, t.dx});
  }
  return moves;
}

}  // namespace

GameScreen::LiveInput GameScreen::sample_input(const nds::HudPlan& plan) {
  LiveInput live;
  // Keys only count while the window has the keyboard: SDL clears its key
  // state when the focus goes.
  int key_count = 0;
  const bool* keys = SDL_GetKeyboardState(&key_count);
  for (const Key& k : keys_)
    if (static_cast<int>(k.code) < key_count && keys[k.code]) live.held |= k.bit;
  // The left stick pushed furthest, of all the controllers.
  const auto reach = [](int x, int y) { return static_cast<long long>(x) * x + static_cast<long long>(y) * y; };
  for (SDL_Gamepad* pad : gamepads_) {
    for (const PadButton& b : pad_buttons_)
      if (SDL_GetGamepadButton(pad, b.button)) live.held |= b.bit;
    const int x = SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_LEFTX), y = SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_LEFTY);
    if (reach(x, y) > reach(live.stick_x, live.stick_y)) {
      live.stick_x = x;
      live.stick_y = y;
    }
    if (SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_LEFT_TRIGGER) >= input::kTriggerThreshold)
      live.held |= input::bit(input::DsButton::L);
    if (SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER) >= input::kTriggerThreshold)
      live.held |= input::bit(input::DsButton::R);
  }
  // The stylus: the left button, on the touch screen, while the window has
  // the mouse. Off the screen is not touching it.
  std::vector<gfx::TouchMove> moves;
  if (wide_hud_ && layout_.wide_screen == 1) moves = touch_moves(plan);
  float wx = 0, wy = 0;
  const SDL_MouseButtonFlags buttons = SDL_GetMouseState(&wx, &wy);
  if ((buttons & SDL_BUTTON_LMASK) != 0 && SDL_GetMouseFocus() == app_.window) {
    float rx = 0, ry = 0;
    if (SDL_RenderCoordinatesFromWindow(app_.renderer, wx, wy, &rx, &ry)) {
      if (const auto point = gfx::touch_point(screens_, rx, ry, moves)) {
        live.touching = true;
        live.at = *point;
      }
    }
  }
  return live;
}

void GameScreen::apply_input(const LiveInput& live, const EmulationConfig& config) {
  // The script's buttons for the frame that is ending: the first is frame 1.
  std::uint32_t held = input::scripted_buttons(app_.options.script, frames_run_) | live.held;
  int stick_x = live.stick_x, stick_y = live.stick_y;
  if (const input::ScriptedStick* scripted = input::scripted_stick(app_.options.sticks, frames_run_)) {
    stick_x = scripted->x * 32767 / 100;
    stick_y = scripted->y * 32767 / 100;
  }
  // The script's touch before the window's.
  bool touching = false;
  gfx::Point at;
  if (const input::ScriptedTouch* scripted = input::scripted_touch(app_.options.touches, frames_run_)) {
    if (!scripted->wide) {
      touching = true;
      at = {scripted->x, scripted->y};
    } else if (const auto point = gfx::wide_touch(scripted->x + 0.5, scripted->y + 0.5,
                                                  config.hud_touch ? touch_moves(console_->display().hud_plan())
                                                                       : std::vector<gfx::TouchMove>{})) {
      touching = true;
      at = *point;
    }
  }
  if (!touching && live.touching) {
    touching = true;
    at = live.at;
  }

  ConsoleMemory memory(*console_);
  game::StickWalk::Input walk;
  walk.held = held;
  walk.stick_x = stick_x;
  walk.stick_y = stick_y;
  walk.stick_directions = input::directions_from_stick(stick_x, stick_y);
  walk.touching = touching;
  walk.enabled = config.analog_walking;
  held = stick_walk_.frame(memory, walk);
  if (stick_walk_.mode() != stick_mode_) {
    stick_mode_ = stick_walk_.mode();
    if (stick_mode_ == game::StickWalk::Mode::Walking) log::debug("input", "the left stick walks on the field");
    if (stick_mode_ == game::StickWalk::Mode::Pad) log::debug("input", "the left stick is the d-pad");
  }
  held = opening_skip_.frame(memory, held, config.skip_opening);
  if (opening_skip_.skipping() && !was_skipping_) log::info("game", "the opening is skipped (Start), up to the title");
  was_skipping_ = opening_skip_.skipping();
  if (held != console_->keypad().held()) console_->keypad().set_held(held);

  if (touching != touching_ || (touching && (at.x != touch_at_.x || at.y != touch_at_.y))) {
    touching_ = touching;
    touch_at_ = at;
    console_->set_touch(touching, static_cast<unsigned>(at.x), static_cast<unsigned>(at.y));
  }

  console_->polygon_renderer().set_fine_positions(config.fine_positions);
  console_->display().set_wide_hud(config.hud_shift);
  console_->display().set_modern_effects(config.modern_effects);
}

void GameScreen::upload_screens(bool bottom_later) {
  for (int i = 0; i < 2; ++i)
    if (i == 0 || !bottom_later) draw_screen(i, nullptr);
}

void GameScreen::draw_screen(int i, const Between* between) {
  const auto upload = [&](SDL_Texture* texture, const std::vector<std::uint32_t>& screen) {
    if (screen.size() != std::size_t{gfx::kScreenWidth} * gfx::kScreenHeight) return;
    frame_log::Scope frame_log_scope(frame_log::kUpload);
    frame_log::state().counts.screen_bytes += screen.size() * 4;
    gfx::to_rgba_bytes(screen.data(), screen.size(), pixels_.data());
    SDL_UpdateTexture(texture, nullptr, pixels_.data(), gfx::kScreenWidth * 4);
  };
  const FrameView& view = view_;
  const auto n = static_cast<std::size_t>(i);
  SDL_Texture* const was_shown = shown_3d_[n];
  const bool was_stale = enlarged_stale_[n];
  enlarged_stale_[n] = true;
  // The screen with what the graphics hardware puts in where it is marked
  // (the frame's scene, or a capture it made), at the resolution for the
  // screens as they were last laid out.
  // A screen whose 2D picture the processor did not draw is drawn by the
  // graphics hardware from its lines (nds/frame_2d.h), with nothing put in
  // where nothing is.
  shown_3d_[n] = nullptr;
  narrow_[n] = false;
  const nds::Display::ScreenFill& fill = *view.fills[n];
  const nds::Frame2D& lines = *view.lines[n];
  const gfx::Rect& place = i == 0 ? screens_.top : screens_.bottom;
  if (!((fill.fill == nds::Display::Fill::kNone && !lines.by_hardware) || !hardware_.is_open() || hardware_failed_ ||
        place.h <= 0)) {
    Hardware3D::Picture picture;
    if (lines.by_hardware) {
      picture.lines = &lines;
      picture.video = view.video_2d;
    } else {
      picture.pixels = view.screens[n];
      if (!view.sides[n]->empty()) picture.sides = view.sides[n];
    }
    const nds::HardwareScene* scene = fill.fill == nds::Display::Fill::kScene ? view.scene : nullptr;
    if (scene != nullptr) picture.scroll_3d = &fill.scroll_3d;
    std::uint64_t capture = fill.capture;
    std::uint16_t brightness = fill.brightness;
    float amount = -1;
    if (between != nullptr) {
      // Frame rate: the scene, the capture and the brightness between two
      // of the game's.
      if (scene != nullptr && between->scene != nullptr) scene = between->scene;
      if (between->capture != 0) capture = between->capture;
      brightness = static_cast<std::uint16_t>((brightness & 0x3FFF) | between->direction << 14);
      amount = between->amount;
    }
    bool failed = false;
    SDL_Texture* t =
        hardware_.draw(i, picture, scene, capture, &fill.lines, brightness, scale_3d(), failed, amount);
    if (failed) {
      give_up_hardware(lines.by_hardware ? "draw a 2D picture" : "draw a 3D scene");
    } else {
      if (lines.by_hardware && app_.options.check_2d) check_2d(i, fill.fill != nds::Display::Fill::kNone);
      if (t != nullptr)
        SDL_SetTextureScaleMode(t, filter_ == gfx::ScreenFilter::Sharp ? SDL_SCALEMODE_NEAREST : SDL_SCALEMODE_LINEAR);
      shown_3d_[n] = t;
      // The very picture shown before: enlarged as it was.
      if (t != nullptr && t == was_shown && hardware_.reused(i)) enlarged_stale_[n] = was_stale;
      // Nothing at its sides (no scene, no capture, no 2D drawn there: the
      // second engine's, as a menu's list): shown as the DS's screen, with
      // the rim light beside it.
      narrow_[n] = scene == nullptr && capture == 0 &&
                   (lines.by_hardware ? lines.second_engine : picture.sides == nullptr);
    }
  }
  if (shown_3d_[n] == nullptr) upload(i == 0 ? top_ : bottom_, *view.screens[n]);
}

bool GameScreen::draw_between(double at, bool first) {
  const nds::Display::ScreenFill& fill = *view_.fills[1];
  Between between;
  nds::Display::Brightness bright;
  if (const FramePacket* p = view_.packet) {
    // Pipelined: made here, from the packet, as the console would.
    {
      frame_log::Scope frame_log_scope(frame_log::kBuildScene);
      if (p->between) {
        between_renderer_.set_registers(p->registers);
        between.scene = nds::Display::scene_between(p->between_inputs, p->hud, at, between_renderer_, p->video,
                                                    between_scene_, between_hud_frame_, between_stats_);
        between_renderer_.forget_textures_if_many();
      } else {
        between_stats_ = {};
      }
    }
    bright = p->between ? nds::Display::brightness_between(p->between_inputs, at)
                        : nds::Display::brightness_between(nds::Display::BetweenInputs{false, {}, 0, {}, {}, fill.brightness}, at);
  } else {
    nds::Display& display = console_->display();
    {
      frame_log::Scope frame_log_scope(frame_log::kBuildScene);
      between.scene = display.scene_between(at);
    }
    bright = display.brightness_between(at);
  }
  between.direction = bright.direction;
  between.amount = bright.amount;
  const float register_amount =
      (fill.brightness >> 14) == 1 || (fill.brightness >> 14) == 2 ? static_cast<float>(std::min(fill.brightness & 0x1F, 16)) : 0.0f;
  const bool brightness_between = bright.amount != register_amount || bright.direction != (fill.brightness >> 14);
  // A capture the screen shows, made of the scene and fed back (a trail):
  // made again for this picture, of the scene between, with weights for
  // the time since the last (scene_blend::feedback_per_picture), so that
  // the trail keeps its length and strength.
  const std::uint64_t now = picture_ns_;
  const double step_ns = 1e9 * static_cast<double>(platform::FrameClock::kCyclesPerFrame) /
                         static_cast<double>(platform::FrameClock::kCyclesPerSecond);
  // The screen shows the game's newest capture, or (in the frame that makes
  // it) the one before.
  if (fill.fill == nds::Display::Fill::kCapture && chain_.number != 0 && chain_.on_bottom == 2 &&
      (fill.capture == chain_.number || fill.capture == chain_.before) && chain_.recipe.source != 1) {
    const bool go_on = chain_.made_ns != 0 && now > chain_.made_ns &&
                       static_cast<double>(now - chain_.made_ns) < 3 * step_ns;
    double first_weight = 1, second_weight = 0;
    if (chain_.recipe.source == 2) {
      first_weight = std::min(chain_.recipe.weight_first, 16u) / 16.0;
      second_weight = std::min(chain_.recipe.weight_second, 16u) / 16.0;
    }
    // Pictures in the time of one of the game's captures.
    const double pictures =
        go_on ? std::max(1.0, static_cast<double>(chain_.period) * step_ns / static_cast<double>(now - chain_.made_ns))
              : 1.0;
    const nds::scene_blend::Weights w = nds::scene_blend::feedback_per_picture(first_weight, second_weight, pictures);
    const double loss = pictures <= 1 ? 1.0 : second_weight >= 1 ? 1 / pictures : (1 - w.second) / (1 - second_weight);
    const nds::HardwareScene& scene = between.scene != nullptr ? *between.scene : *view_.scene;
    between.capture = hardware_.capture_between(scene, chain_.recipe, chain_.source, scale_3d(),
                                                static_cast<float>(w.first), static_cast<float>(w.second),
                                                static_cast<float>(loss), go_on,
                                                chain_.sides.empty() ? nullptr : &chain_.sides);
    if (between.capture != 0) chain_.made_ns = now;
  }
  const bool changed = between.scene != nullptr || between.capture != 0 || brightness_between;
  // Nothing moves: the game's own picture, drawn once.
  if (!first && !changed && !between_shown_) return false;
  draw_screen(1, changed ? &between : nullptr);
  between_shown_ = changed;
  return true;
}

void GameScreen::check_2d(int i, bool with_marks) {
  std::vector<std::uint32_t> pixels;
  if (!hardware_.read_2d(pixels)) return;
  const std::vector<std::uint32_t>& drawn = *view_.screens[static_cast<std::size_t>(i)];
  std::size_t differ = 0, first = 0;
  for (std::size_t n = 0; n < pixels.size() && n < drawn.size(); ++n) {
    const std::uint32_t wanted = nds::DisplayEngine::for_hardware(drawn[n], with_marks);
    // Where the graphics hardware puts in the kept capture under a menu
    // (red's lowest bit; Frame2D::kCaptureMiddle), the processor does not.
    if (pixels[n] == wanted || ((pixels[n] & 1) != 0 && pixels[n] == (wanted | 1))) continue;
    if (differ++ == 0) first = n;
  }
  // Widescreen: the main engine's sides too, on the lines that show the
  // picture (the processor's as drawn; not where a kept capture is put in:
  // red's lowest bit marks those).
  const std::vector<std::uint32_t>& sides = *view_.sides[static_cast<std::size_t>(i)];
  const nds::Frame2D& frame = *view_.lines[static_cast<std::size_t>(i)];
  std::size_t side_differ = 0, side_first = 0;
  std::vector<std::uint32_t> side_pixels;
  constexpr std::size_t kSideRow = 2 * nds::DisplayEngine::kSideColumns;
  if (wide_ && !sides.empty() && !frame.second_engine && hardware_.read_sides(side_pixels)) {
    for (std::size_t n = 0; n < side_pixels.size() && n < sides.size(); ++n) {
      const std::uint32_t control = frame.lines[n / kSideRow * nds::Frame2D::kWords];
      if (((control >> nds::DisplayEngine::kDisplayModeShift) & 3) != 1 || (side_pixels[n] & 1) != 0) continue;
      if ((side_pixels[n] & ~1u) == (nds::DisplayEngine::for_hardware(sides[n], with_marks) & ~1u)) continue;
      if (side_differ++ == 0) side_first = n;
    }
  }
  ++checked_2d_;
  if (differ == 0 && side_differ == 0) return;
  if (++differed_2d_ > 20) return;
  constexpr std::size_t kAcross = kSideRow;
  const std::size_t row = differ != 0 ? first / 256 : side_first / kAcross;
  const std::uint32_t* w = &view_.lines[static_cast<std::size_t>(i)]->lines[row * nds::Frame2D::kWords];
  if (differ != 0) {
    const std::uint32_t wanted = nds::DisplayEngine::for_hardware(drawn[first], with_marks);
    log::writef(log::Level::Warning, "2d",
                "check: frame %" PRIu64 ", %s screen: %zu pixels differ; the first at (%zu, %zu): %08x, not %08x; "
                "control %08x, backgrounds %08x %08x, blend %08x, brightness %08x",
                view_.frame, i == 0 ? "top" : "bottom", differ, first % 256, first / 256, pixels[first], wanted, w[0],
                w[1], w[2], w[19], w[20]);
  }
  if (side_differ != 0) {
    // As a column of the wide screen: less than 0 at the left side.
    const std::size_t column = side_first % kAcross;
    const long x = column < kAcross / 2 ? static_cast<long>(column) - static_cast<long>(kAcross / 2)
                                        : 256 + static_cast<long>(column - kAcross / 2);
    log::writef(log::Level::Warning, "2d",
                "check: frame %" PRIu64 ", %s screen's sides: %zu pixels differ; the first at (%ld, %zu): %08x, not %08x; "
                "control %08x, backgrounds %08x %08x, blend %08x, brightness %08x",
                view_.frame, i == 0 ? "top" : "bottom", side_differ, x, row, side_pixels[side_first],
                nds::DisplayEngine::for_hardware(sides[side_first], with_marks), w[0], w[1], w[2], w[19], w[20]);
  }
}

void GameScreen::keep_capture() {
  const FrameView& view = view_;
  const std::uint64_t number = view.capture;
  if (number == 0 || number == capture_kept_ || !hardware_.is_open() || hardware_failed_) return;
  capture_kept_ = number;
  if (frame_rate_ != 0) {
    // Frame rate: the capture as the game made it, to make again between
    // its captures (draw_between()), and how many frames since the last.
    chain_.period = chain_.frame != 0 ? std::min<std::uint64_t>(view_.frame - chain_.frame, nds::Display::kMostSceneGap) : 1;
    chain_.frame = view_.frame;
    chain_.before = chain_.number;
    chain_.number = number;
    chain_.on_bottom = main_screen() == 1 ? std::min(chain_.on_bottom + 1, 2u) : 0;
    chain_.recipe = *view.recipe;
    chain_.source = *view.capture_source;
    chain_.sides = *view.capture_sides;
  }
  if (!hardware_.capture(*view.scene, *view.recipe, *view.capture_source, number, scale_3d(), view.kept,
                         view.capture_sides->empty() ? nullptr : view.capture_sides))
    give_up_hardware("make a display capture");
}

int GameScreen::scale_3d() const {
  return ui::resolution_3d(app_.settings, static_cast<int>(std::max(screens_.top.h, screens_.bottom.h)));
}

void GameScreen::give_up_hardware(const char* why) {
  log::warning("3d", std::string("the graphics hardware failed to ") + why +
                         ", so the processor draws the 3D pictures from now on");
  hardware_failed_ = true;
  shown_3d_ = {};
  frame_rate_ = 0;
  // The console is changed: pipelined, with the emulation held.
  hold_emulation();
  console_->geometry().set_recording(false);
  console_->display().set_blending(false);
  wide_ = false;
  aspect_ = nds::kNotWide;
  hardware_.set_wide(nds::kNotWide);
  console_->geometry().set_wide(nds::kNotWide);
  console_->display().set_sides(false);
  wide_hud_ = false;
  console_->geometry().set_wide_hud(false);
  console_->display().set_wide_hud(0);
  layout_.wide_screen = -1;
  hardware_problem_ = std::string("the graphics hardware failed to ") + why;
  console_->display().hardware_3d_failed(hardware_problem_);
  release_emulation();
  if (perf_) perf_->note(view_.frame, "gpu_error", hardware_problem_);
}

void GameScreen::hold_emulation() {
  if (pipelined_ && held_++ == 0) pipe_->park();
}

void GameScreen::release_emulation() {
  if (!pipelined_ || held_ == 0 || --held_ != 0) return;
  publish_config();
  pipe_->unpark();
}

void GameScreen::begin_pipelined() {
  pipe_->restart();
  pipe_->give_back(shown_packet_);
  shown_packet_ = nullptr;
  view_ = FrameView{};
  emulation_clock_ = platform::FrameClock{};
  emulation_drops_ = 0;
  // The main thread hands the GPU work without doing any of the emulation's:
  // at most a few passes ahead of it (Hardware3D::set_most_in_flight).
  hardware_.set_most_in_flight(kGpuPassesAhead);
  publish_config();
}

int GameScreen::main_screen() const {
  // The frame drawn's; before the first, and with Worker threads Off, the
  // console's (the same).
  const std::uint32_t power =
      pipelined_ || console_ == nullptr ? view_.power_control : console_->display().power_control();
  return (power & nds::Display::kMainOnTop) != 0 ? 0 : 1;
}

SDL_Texture* GameScreen::enlarged(int i, SDL_Texture* source, int made_at, int factor) {
  const std::size_t n = static_cast<std::size_t>(i);
  SDL_Texture*& t = enlarged_[n];
  // As wide as the source, in the same proportion (a wide picture is wider).
  float source_w = 0, source_h = 0;
  SDL_GetTextureSize(source, &source_w, &source_h);
  const int width = static_cast<int>(source_w) / made_at * factor + static_cast<int>(source_w) % made_at * factor / made_at;
  if (factor != enlarged_factor_[n] || width != enlarged_width_[n]) {
    if (t != nullptr) SDL_DestroyTexture(t);
    t = SDL_CreateTexture(app_.renderer, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_TARGET, width,
                          gfx::kScreenHeight * factor);
    if (t == nullptr) {
      log::warning("window", std::string("cannot make the enlarged screens, so they are shown sharp: ") +
                                 SDL_GetError());
      enlarging_failed_ = true;
      return nullptr;
    }
    SDL_SetTextureScaleMode(t, SDL_SCALEMODE_LINEAR);
    SDL_SetTextureBlendMode(t, SDL_BLENDMODE_NONE);
    enlarged_factor_[n] = factor;
    enlarged_width_[n] = width;
    enlarged_stale_[n] = true;
    log::writef(log::Level::Debug, "window", "screen %d enlarged %d times before smoothing", i, factor);
  }
  if (enlarged_stale_[n]) {
    SDL_SetTextureScaleMode(source, SDL_SCALEMODE_NEAREST);
    SDL_SetRenderTarget(app_.renderer, t);
    SDL_RenderTexture(app_.renderer, source, nullptr, nullptr);
    SDL_SetRenderTarget(app_.renderer, nullptr);
    enlarged_stale_[n] = false;
  }
  return t;
}

void GameScreen::draw_rim(SDL_Texture* picture, const SDL_FRect& from, const gfx::Rect& screen, const SDL_FRect& at) {
  const std::vector<gfx::RimSide> sides =
      gfx::rim_light(screen, gfx::Rect{at.x, at.y, at.w, at.h});
  if (sides.empty() || rim_failed_) return;
  // The blur: made smaller by halves, each step averaging two by two
  // (linear, at exactly half), to 8 by 6: a texel 32 DS pixels across, its
  // edge column spread smoothly down the side.
  if (rim_chain_[0] == nullptr) {
    for (std::size_t k = 0; k < rim_chain_.size(); ++k) {
      rim_chain_[k] = SDL_CreateTexture(app_.renderer, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_TARGET,
                                        gfx::kScreenWidth >> k, gfx::kScreenHeight >> k);
      if (rim_chain_[k] == nullptr) {
        log::warning("window", std::string("cannot make the rim light, so the sides stay black: ") + SDL_GetError());
        rim_failed_ = true;
        return;
      }
      SDL_SetTextureScaleMode(rim_chain_[k], SDL_SCALEMODE_LINEAR);
      SDL_SetTextureBlendMode(rim_chain_[k], SDL_BLENDMODE_NONE);
    }
  }
  constexpr std::size_t kUsed = 5;  // 8 by 6.
  SDL_ScaleMode mode = SDL_SCALEMODE_NEAREST;
  SDL_GetTextureScaleMode(picture, &mode);
  SDL_SetTextureScaleMode(picture, SDL_SCALEMODE_LINEAR);
  SDL_SetRenderTarget(app_.renderer, rim_chain_[0]);
  SDL_RenderTexture(app_.renderer, picture, &from, nullptr);
  SDL_SetTextureScaleMode(picture, mode);
  for (std::size_t k = 1; k <= kUsed; ++k) {
    SDL_SetRenderTarget(app_.renderer, rim_chain_[k]);
    SDL_RenderTexture(app_.renderer, rim_chain_[k - 1], nullptr, nullptr);
  }
  SDL_SetRenderTarget(app_.renderer, nullptr);
  // Each side's two triangles; its texels' middles only (no colour from
  // past the texture's edge).
  SDL_Texture* small = rim_chain_[kUsed];
  const float half_u = 0.5f / static_cast<float>(gfx::kScreenWidth >> kUsed),
              half_v = 0.5f / static_cast<float>(gfx::kScreenHeight >> kUsed);
  const auto vertex = [&](const gfx::RimCorner& c) {
    const float light = static_cast<float>(c.light);
    return SDL_Vertex{{static_cast<float>(c.x), static_cast<float>(c.y)},
                      {light, light, light, 1.0f},
                      {std::clamp(static_cast<float>(c.u), half_u, 1.0f - half_u),
                       std::clamp(static_cast<float>(c.v), half_v, 1.0f - half_v)}};
  };
  for (const gfx::RimSide& side : sides) {
    const SDL_Vertex v[4] = {vertex(side.inner_top), vertex(side.inner_bottom), vertex(side.outer_top),
                             vertex(side.outer_bottom)};
    const int order[6] = {0, 1, 2, 2, 1, 3};
    SDL_RenderGeometry(app_.renderer, small, v, 4, order, 6);
  }
}

void GameScreen::draw() {
  int width = 0, height = 0;
  SDL_GetCurrentRenderOutputSize(app_.renderer, &width, &height);
  if (view_.frame != title_frame_) {
    title_frame_ = view_.frame;
    update_title();
  }
  // With widescreen, the touch screen is the wide one, always (apply_settings).
  screens_ = gfx::lay_out(width, height, layout_);
  // Each screen: the graphics hardware's picture where it made one (at a
  // whole multiple of the DS screen's size), else the console's own. For
  // SharpSmoothEdges it is first enlarged without smoothing to the whole
  // multiple of itself at or above the window's scale, then smoothed to
  // the window, so that each of its pixels is a sharp block and only the
  // window pixel where two meet is a mix of them.
  std::array<SDL_Texture*, 2> shown{top_, bottom_};
  // Where a screen's 256 columns are, on a wide screen with a picture that
  // is not: in the middle.
  const auto middle_of = [&](const gfx::Rect& r, bool wide_screen) {
    if (!wide_screen) return r;
    const double across = r.w * gfx::kScreenWidth / screens_.wide_width;
    return gfx::Rect{r.x + (r.w - across) / 2, r.y, across, r.h};
  };
  // The graphics hardware's pictures at their full size.
  std::array<SDL_Texture*, 2> made = shown_3d_;
  for (std::size_t i = 0; i < 2; ++i) {
    if (shown_3d_[i] != nullptr) shown[i] = shown_3d_[i];
    const gfx::Rect& r = i == 0 ? screens_.top : screens_.bottom;
    if (shown_3d_[i] != nullptr && hardware_.small(static_cast<int>(i))) {
      // Only 2D, made at the DS's size. Where the window shows each of its
      // pixels as a block, whatever the filter, it is shown as it is; else
      // it is enlarged to what the others are made at, and shown as they are.
      made[i] = nullptr;
      if (r.h <= 0) continue;
      const bool enlarges = filter_ == gfx::ScreenFilter::SharpSmoothEdges && !enlarging_failed_;
      if (gfx::shows_blocks(filter_ == gfx::ScreenFilter::Sharp || enlarges ? filter_ : gfx::ScreenFilter::Smooth, screens_.scale,
                            middle_of(r, i == 0 ? screens_.top_wide : screens_.bottom_wide), largest_texture_,
                            hardware_.scale())) {
        SDL_SetTextureScaleMode(shown_3d_[i], SDL_SCALEMODE_NEAREST);
        continue;
      }
      made[i] = hardware_.whole(static_cast<int>(i));
      if (made[i] != nullptr) {
        shown[i] = made[i];
        SDL_SetTextureScaleMode(made[i], filter_ == gfx::ScreenFilter::Sharp ? SDL_SCALEMODE_NEAREST : SDL_SCALEMODE_LINEAR);
      }
    }
    if (filter_ != gfx::ScreenFilter::SharpSmoothEdges || enlarging_failed_) continue;
    float w = 0, h = 0;
    SDL_GetTextureSize(shown[i], &w, &h);
    // By its lines: a wide picture is wider than 256 times that.
    const int made_at = std::max(1, static_cast<int>(h) / gfx::kScreenHeight);
    const int factor = gfx::enlarge_factor(filter_, screens_.scale, largest_texture_, made_at);
    if (factor == made_at) continue;  // Already a whole multiple at or above the scale.
    if (SDL_Texture* e = enlarged(static_cast<int>(i), shown[i], made_at, factor); e != nullptr) shown[i] = e;
  }
  SDL_SetRenderDrawColor(app_.renderer, 0, 0, 0, 255);
  SDL_RenderClear(app_.renderer);
  // A wide picture (the graphics hardware's, with widescreen) fills a wide
  // screen, and only its 256 columns in the middle show on one that is not;
  // a picture of the DS's size goes in the middle of a wide screen.
  // A graphics hardware picture larger than its place (made at 8x, shown
  // at 3x) is made smaller by averaging (Hardware3D::downscaled), but for
  // the Sharp filter: bilinear filtering alone would leave its edges
  // stepped.
  const auto place = [&](std::size_t i, SDL_Texture* texture, const gfx::Rect& r, bool wide_screen) {
    if (r.w <= 0 || r.h <= 0) return;  // Not shown (the touch screen alone).
    float w = 0, h = 0;
    SDL_GetTextureSize(texture, &w, &h);
    const float middle = h * gfx::kScreenWidth / gfx::kScreenHeight;  // The DS's screen's width in the picture.
    bool wide_picture = w > middle + 0.5f;
    SDL_FRect to{static_cast<float>(r.x), static_cast<float>(r.y), static_cast<float>(r.w), static_cast<float>(r.h)};
    SDL_FRect from{0, 0, w, h};
    // A wide picture with nothing at its sides: its middle, as the DS's.
    if (wide_picture && shown_3d_[i] != nullptr && narrow_[i]) {
      from.x = (w - middle) / 2;
      from.w = middle;
      wide_picture = false;
    }
    if (wide_screen && !wide_picture) {
      const gfx::Rect middle_place = middle_of(r, true);
      to.x = static_cast<float>(middle_place.x);
      to.w = static_cast<float>(middle_place.w);
      // Its sides: the rim light, not black.
      draw_rim(texture, from, r, to);
    } else if (wide_screen && wide_picture) {
      // As wide as the screen (nds::WideAspect::picture_width); a picture
      // made for another width, its middle as wide as the screen.
      const float exact = static_cast<float>(h * screens_.wide_width / gfx::kScreenHeight);
      if (exact < w) {
        from.x = (w - exact) / 2;
        from.w = exact;
      }
    } else if (!wide_screen && wide_picture) {
      from.x = (w - middle) / 2;
      from.w = middle;
    }
    if (texture == made[i] && filter_ != gfx::ScreenFilter::Sharp && from.h > to.h * 1.001f) {
      const float left = std::round(to.x), top = std::round(to.y);
      const int across = static_cast<int>(std::round(to.x + to.w) - left), down = static_cast<int>(std::round(to.y + to.h) - top);
      if (SDL_Texture* smaller = hardware_.downscaled(static_cast<int>(i), from.x, from.w, across, down)) {
        const SDL_FRect at{left, top, static_cast<float>(across), static_cast<float>(down)};
        SDL_RenderTexture(app_.renderer, smaller, nullptr, &at);
        return;
      }
    }
    SDL_RenderTexture(app_.renderer, texture, &from, &to);
  };
  place(0, shown[0], screens_.top, screens_.top_wide);
  place(1, shown[1], screens_.bottom, screens_.bottom_wide);
  if (title_logo_ && title_shown_) draw_title_logo();
}

static_assert(Hardware3D::kConsoleKept == nds::Display::kKept, "the graphics hardware keeps the console's captures");

void GameScreen::update_title() {
  // Only while the 3D goes to the other screen in each frame: the title's
  // way (nds::TitleCheck), not the field's, which stays on one.
  const int main = main_screen();
  bool has_logo = false;
  if (title_check_.turning() && view_.scene != nullptr && (title_logo_ || wide_)) {
    nds::TitleLogo found;
    has_logo = nds::find_title_logo(*view_.scene, found);
    if (has_logo) {
      if (found.pixels != logo_.pixels || found.x0 != logo_.x0 || found.y0 != logo_.y0 || found.x1 != logo_.x1 ||
          found.y1 != logo_.y1) {
        logo_ = std::move(found);
        logo_stale_ = true;
      }
    } else {
      text_top_.scene(nds::text_top(*view_.scene));
    }
  }
  const nds::Display::ScreenFill* top = view_.fills[0];
  title_check_.frame(main, view_.capture, has_logo, top != nullptr ? top->capture : 0);
  const bool shown = title_check_.title() && !logo_.empty();
  if (shown != title_shown_) {
    title_shown_ = shown;
    if (!shown) text_top_.reset();
    log::writef(log::Level::Info, "title", shown ? "the title is shown (3D on both screens in turn, its logo on the top "
                                                   "screen's)%s"
                                                 : "the title is no longer shown%s",
                shown && title_logo_ ? "; its logo is shown on the touch screen too" : "");
  }
}

void GameScreen::draw_title_logo() {
  const gfx::Rect& r = screens_.bottom;
  if (r.w <= 0 || r.h <= 0 || logo_.empty()) return;
  // The master brightness of the touch screen, on the logo as on it.
  const std::uint16_t brightness = view_.fills[1] != nullptr ? view_.fills[1]->brightness : 0;
  if (logo_texture_ == nullptr) {
    logo_texture_ = SDL_CreateTexture(app_.renderer, SDL_PIXELFORMAT_ABGR8888, SDL_TEXTUREACCESS_STATIC,
                                      nds::TitleLogo::kWidth, nds::TitleLogo::kHeight);
    if (logo_texture_ == nullptr) {
      log::warning("title", std::string("cannot make the title's logo for the touch screen: ") + SDL_GetError());
      title_logo_ = false;
      return;
    }
    SDL_SetTextureBlendMode(logo_texture_, SDL_BLENDMODE_BLEND_PREMULTIPLIED);
    logo_stale_ = true;
  }
  if (logo_stale_ || brightness != logo_brightness_) {
    // Towards white or black by sixteenths, as the screen (Hardware3D::draw).
    const unsigned direction = brightness >> 14;
    const unsigned amount = std::min(brightness & 0x1Fu, 16u);
    std::vector<std::uint32_t> pixels = logo_.pixels;
    if ((direction == 1 || direction == 2) && amount != 0)
      for (std::uint32_t& p : pixels) {
        const std::uint32_t a = p >> 24;
        std::uint32_t out = a << 24;
        for (unsigned k = 0; k < 3; ++k) {
          const std::uint32_t c = (p >> (8 * k)) & 255;
          const std::uint32_t to = direction == 1 ? c + (a - std::min(c, a)) * amount / 16 : c * (16 - amount) / 16;
          out |= std::min(to, a) << (8 * k);
        }
        p = out;
      }
    SDL_UpdateTexture(logo_texture_, nullptr, pixels.data(), nds::TitleLogo::kWidth * 4);
    logo_stale_ = false;
    logo_brightness_ = brightness;
  }
  SDL_SetTextureScaleMode(logo_texture_, filter_ == gfx::ScreenFilter::Smooth  ? SDL_SCALEMODE_LINEAR
                                         : filter_ == gfx::ScreenFilter::Sharp ? SDL_SCALEMODE_NEAREST
                                                                               : SDL_SCALEMODE_PIXELART);
  // The DS's 256 columns: the middle of a wide screen.
  double left = r.x, across = r.w;
  if (screens_.bottom_wide) {
    across = r.w * gfx::kScreenWidth / screens_.wide_width;
    left = r.x + (r.w - across) / 2;
  }
  const double px = across / gfx::kScreenWidth, py = r.h / gfx::kScreenHeight;
  const nds::LogoPlace place = nds::place_title_logo(logo_, text_top_.top());
  if (place.scale <= 0) return;
  const double w = logo_.x1 - logo_.x0, h = logo_.y1 - logo_.y0;
  const SDL_FRect from{static_cast<float>(logo_.x0), static_cast<float>(logo_.y0), static_cast<float>(w),
                       static_cast<float>(h)};
  const SDL_FRect to{static_cast<float>(left + place.x * px), static_cast<float>(r.y + place.y * py),
                     static_cast<float>(w * place.scale * px), static_cast<float>(h * place.scale * py)};
  SDL_RenderTexture(app_.renderer, logo_texture_, &from, &to);
}

void GameScreen::dump_3d() {
  const nds::Display& display = console_->display();
  nds::SceneDump dump;
  dump.inputs = console_->polygon_renderer().kept_inputs();
  dump.edge_marking = console_->polygon_renderer().edge_marking();
  dump.fine_positions = console_->polygon_renderer().fine_positions();
  dump.scale = scale_3d();
  for (int i = 0; i < 2; ++i) {
    const nds::Display::ScreenFill& fill = display.frame_fill(i);
    const auto n = static_cast<std::size_t>(i);
    dump.screens[n] = i == 0 ? display.top_screen() : display.bottom_screen();
    dump.fills[n] = fill.fill == nds::Display::Fill::kScene ? 1 : fill.fill == nds::Display::Fill::kNone ? 0 : 2;
    dump.brightness[n] = fill.brightness;
  }
  std::string error;
  const std::string name = app_.options.dump_3d.string();
  if (dump.inputs.frame.polygons.empty()) {
    std::fprintf(stderr, "error: no 3D scene to write to %s\n", name.c_str());
  } else if (nds::write_scene_dump(app_.options.dump_3d, dump, error)) {
    log::info("3d", "the 3D scene of the last frame was written to " + name);
    std::printf("The 3D scene of the last frame was written to %s\n", name.c_str());
  } else {
    log::error("3d", error);
    std::fprintf(stderr, "error: %s\n", error.c_str());
  }
}

void GameScreen::capture(bool last) {
  captured_this_frame_ = true;
  SDL_Surface* surface = SDL_RenderReadPixels(app_.renderer, nullptr);
  if (surface == nullptr) {
    log::error("window", std::string("cannot read the window back: ") + SDL_GetError());
    std::fprintf(stderr, "error: cannot read the window back: %s\n", SDL_GetError());
    return;
  }
  std::filesystem::path file = app_.options.capture;
  // Frame rate, unthrottled: a frame's later pictures are numbered after
  // its own (-1200.1).
  if (!last)
    file.replace_filename(file.stem().string() + "-" + std::to_string(view_.frame) +
                          (picture_in_frame_ > 0 ? "." + std::to_string(picture_in_frame_) : std::string()) +
                          file.extension().string());
  const std::string name = file.string();
  if (SDL_SaveBMP(surface, name.c_str())) {
    if (last) {
      captured_ = true;
      log::info("window", "the last frame was written to " + name);
      std::printf("The last frame was written to %s\n", name.c_str());
    }
  } else {
    log::error("window", "cannot write " + name + ": " + SDL_GetError());
    std::fprintf(stderr, "error: cannot write %s: %s\n", name.c_str(), SDL_GetError());
  }
  SDL_DestroySurface(surface);
}

// The window's title shows how many of the game's frames are run a second
// (59.83 on a console; fewer on a computer too slow for it) and how many
// pictures are shown (presented). Called once for every picture and once for
// every frame run unshown; `new_frame` says whether this is the first call
// for a frame, `shown` whether a picture was presented.
// The log has the same once a minute, and every second in detail.
void GameScreen::count_rates(bool new_frame, bool shown) {
  if (new_frame) ++frames_this_second_;
  if (shown) ++pictures_this_second_;
  const std::uint64_t now = SDL_GetTicksNS();
  if (now - second_started_ < 1'000'000'000ull) return;
  const double seconds = static_cast<double>(now - second_started_) / 1e9;
  const double frames = static_cast<double>(frames_this_second_) / seconds;
  const double pictures = static_cast<double>(pictures_this_second_) / seconds;
  char text[64];
  std::snprintf(text, sizeof text, " - game %.1f frames/s, %.1f pictures/s", frames, pictures);
  SDL_SetWindowTitle(app_.window, (title_ + text).c_str());
  ++rates_logged_;
  const log::Level level = rates_logged_ % 60 == 0 ? log::Level::Info : log::Level::Debug;
  log::writef(level, "game", "frame %" PRIu64 ": %.1f frames/s, %.1f pictures/s", view_.frame, frames, pictures);
  second_started_ = now;
  frames_this_second_ = pictures_this_second_ = 0;
}

bool GameScreen::run_menu() {
  log::info("game", "paused: the menu is open");
  menu_page_ = MenuPage::Main;
  // Nothing held while the menu is open.
  console_->keypad().set_held(0);
  if (touching_) {
    touching_ = false;
    console_->set_touch(false, 0, 0);
  }
  while (menu_open_) {
    SDL_Event event;
    while (SDL_PollEvent(&event)) {
      app_.gui.process_event(event);
      if (event.type == SDL_EVENT_QUIT) {
        log::info("window", "closed");
        end_ = GameEnd::Quit;
        return false;
      }
      if (event.type == SDL_EVENT_KEY_DOWN && !event.key.repeat && !book_.waiting_for_input()) {
        if (event.key.scancode == SDL_SCANCODE_ESCAPE) {
          // Escape goes back a page, and from the first closes the menu.
          if (menu_page_ == MenuPage::Settings) menu_page_ = MenuPage::Main;
          else menu_open_ = false;
        } else if (!ImGui::GetIO().WantTextInput) {
          handle_window_key(event.key);
        }
      }
      if (event.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN && event.gbutton.button == SDL_GAMEPAD_BUTTON_GUIDE &&
          !book_.waiting_for_input())
        menu_open_ = false;
      if (event.type == SDL_EVENT_RENDER_TARGETS_RESET || event.type == SDL_EVENT_RENDER_DEVICE_RESET) {
        enlarged_stale_ = {true, true};
        if (event.type == SDL_EVENT_RENDER_DEVICE_RESET) hardware_.forget_screens();
      }
      if (event.type == SDL_EVENT_GAMEPAD_ADDED) add_gamepad(event.gdevice.which);
      if (event.type == SDL_EVENT_GAMEPAD_REMOVED) remove_gamepad(event.gdevice.which);
    }
    if (app_.settings.revision() != settings_seen_) apply_settings(false);
    draw();
    app_.gui.begin_frame();
    draw_menu();
    app_.gui.end_frame();
    SDL_RenderPresent(app_.renderer);
    if (!vsync_) SDL_Delay(15);
    if (end_ != GameEnd::Running) return false;
  }
  log::info("game", "continued");
  clock_.restart(SDL_GetTicksNS());
  second_started_ = SDL_GetTicksNS();
  frames_this_second_ = pictures_this_second_ = 0;
  return true;
}

void GameScreen::draw_menu() {
  const ImGuiViewport* view = ImGui::GetMainViewport();
  // The game is dimmed behind the menu.
  ImGui::GetBackgroundDrawList()->AddRectFilled(view->Pos, ImVec2(view->Pos.x + view->Size.x, view->Pos.y + view->Size.y),
                                                IM_COL32(0, 0, 0, 150));
  const ImGuiWindowFlags flags = ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse |
                                 ImGuiWindowFlags_NoSavedSettings;
  if (menu_page_ == MenuPage::Main) {
    const float width = ImGui::GetFontSize() * 18;
    ImGui::SetNextWindowPos(ImVec2(view->Pos.x + view->Size.x / 2, view->Pos.y + view->Size.y / 2), ImGuiCond_Always,
                            ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(width, 0));
    ImGui::Begin("Paused", nullptr, flags | ImGuiWindowFlags_AlwaysAutoResize);
    const ImVec2 button(-1, 0);
    if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
    if (ImGui::Button("Continue", button)) menu_open_ = false;
    if (ImGui::Button("Settings", button)) menu_page_ = MenuPage::Settings;
    if (ImGui::Button("Report a problem", button)) report_problem(app_);
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip("Opens the form for a problem report on GitHub, and the log folder.\n"
                        "Attach the log; never the ROM, saves or other game files.");
    if (can_go_back_ && ImGui::Button("Back to the launcher", button)) {
      log::info("game", "back to the launcher");
      end_ = GameEnd::ToLauncher;
    }
    if (ImGui::Button("Quit", button)) {
      log::info("game", "quit from the menu");
      end_ = GameEnd::Quit;
    }
    ImGui::End();
    return;
  }
  ImGui::SetNextWindowPos(ImVec2(view->Pos.x + view->Size.x * 0.05f, view->Pos.y + view->Size.y * 0.05f));
  ImGui::SetNextWindowSize(ImVec2(view->Size.x * 0.9f, view->Size.y * 0.9f));
  ImGui::Begin("Settings", nullptr, flags);
  if (ImGui::Button("Back")) menu_page_ = MenuPage::Main;
  ImGui::SameLine();
  ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
  ImGui::TextWrapped("Changes take effect at once and are kept.");
  ImGui::PopStyleColor();
  app_.settings_changed(book_.draw(app_.settings));
  ImGui::End();
}

bool GameScreen::debug_hotkey(SDL_Scancode code, SDL_GamepadButton button) {
  for (const DebugKey& d : debug_keys_) {
    if (!((code != SDL_SCANCODE_UNKNOWN && d.code == code) || (button != SDL_GAMEPAD_BUTTON_INVALID && d.button == button)))
      continue;
    switch (d.hotkey) {
      case ui::Hotkey::PauseFrame:
        stepper_.pause();
        break;
      case ui::Hotkey::StepFrame:
        stepper_.step();
        break;
      case ui::Hotkey::ResumeFrame:
        if (stepper_.paused()) log::info("game", "frame by frame: runs on");
        stepper_.resume();
        break;
      case ui::Hotkey::FrameOverlay:
        overlay_shown_ = !overlay_shown_;
        break;
      case ui::Hotkey::CaptureFrame:
        capture_asked_ = true;
        break;
      default:
        break;
    }
    return true;
  }
  return false;
}

bool GameScreen::hold_if_paused() {
  if (!stepper_.after_frame(frames_run_)) return true;
  log::writef(log::Level::Debug, "game", "frame by frame: held after frame %" PRIu64, frames_run_);
  // Nothing of the game runs: no code, timing, sound or input. The window
  // is redrawn, from the screens as they are, and the hotkeys read.
  for (;;) {
    if (!handle_events()) return false;
    if (menu_open_ && !run_menu()) return false;
    if (app_.settings.revision() != settings_seen_) apply_settings(false);
    draw();
    if (capture_asked_) capture_this_frame();
    if (overlay_shown_) draw_overlay();
    SDL_RenderPresent(app_.renderer);
    if (stepper_.held_redrawn()) break;
    if (!vsync_) SDL_Delay(15);
  }
  // The time held is no frame's.
  clock_.restart(SDL_GetTicksNS());
  second_started_ = SDL_GetTicksNS();
  frames_this_second_ = pictures_this_second_ = 0;
  if (frame_log::enabled()) {
    frame_log::State& s = frame_log::state();
    s.since = frame_log::ticks();
    for (std::uint64_t& t : s.spent) t = 0;
    s.switches = 0;
  }
  return true;
}

void GameScreen::draw_overlay() {
  draw_frame_overlay(app_.renderer, frame_overlay_lines(view_.frame, row_names_, row_values_, gpu_.name, stepper_.paused()));
}

bool GameScreen::write_window(const std::filesystem::path& file) {
  SDL_Surface* surface = SDL_RenderReadPixels(app_.renderer, nullptr);
  if (surface == nullptr) {
    log::error("window", std::string("cannot read the window back: ") + SDL_GetError());
    return false;
  }
  const bool written = SDL_SaveBMP(surface, utf8(file).c_str());
  if (!written) log::error("window", "cannot write " + utf8(file) + ": " + SDL_GetError());
  SDL_DestroySurface(surface);
  return written;
}

void GameScreen::capture_this_frame() {
  capture_asked_ = false;
  captured_this_frame_ = true;
  if (app_.user_data.empty()) {
    log::warning("window", "capture this frame: there is no user data folder to write it to");
    return;
  }
  const std::filesystem::path folder = app_.user_data / "captures";
  std::error_code error;
  std::filesystem::create_directories(folder, error);
  const std::string name = "frame-" + std::to_string(view_.frame);
  if (write_window(folder / (name + ".bmp"))) log::info("window", "this frame was written to " + utf8(folder / (name + ".bmp")));
  // Its frame-log row: there if the game is held after it, else made at
  // the frame's end.
  const std::filesystem::path row = folder / (name + ".csv");
  if (!row_values_.empty() && static_cast<std::uint64_t>(row_values_[0]) == view_.frame) write_capture_row(row);
  else capture_row_pending_ = row;
}

void GameScreen::write_capture_row(const std::filesystem::path& file) {
  std::ofstream out(file, std::ios::binary);
  for (std::size_t i = 0; i < row_names_.size(); ++i) out << (i == 0 ? "" : ",") << row_names_[i];
  out << "\n";
  char text[32];
  for (std::size_t i = 0; i < row_values_.size(); ++i) {
    std::snprintf(text, sizeof text, "%.6g", row_values_[i]);
    out << (i == 0 ? "" : ",") << text;
  }
  out << "\n";
  if (!out) log::warning("window", "cannot write " + utf8(file));
}

void GameScreen::describe_gpu() {
  // The driver's own description (a Vulkan instance of its own) only where
  // it is used: the report, the overlay, or a table to match.
  const bool ask_driver = perf_ || app_.settings.toggle(key::kFrameOverlay) || !debug::known_gpu_issues().empty();
  gpu_ = app::describe_gpu(app_.gpu, ask_driver);
  if (app_.gpu == nullptr) return;
  const debug::DriverVersion version = debug::decode_driver_version(gpu_.vendor_id, gpu_.driver_id, gpu_.driver_version, gpu_.os);
  char ids[64] = "";
  if (gpu_.vendor_id != 0) std::snprintf(ids, sizeof ids, " (vendor 0x%04x, device 0x%04x)", gpu_.vendor_id, gpu_.device_id);
  log::info("window", "graphics card: " + (gpu_.name.empty() ? std::string("name unknown") : gpu_.name) + ids + ", " +
                          gpu_.backend + ", driver " +
                          (gpu_.driver_name.empty() ? gpu_.sdl_driver_name : gpu_.driver_name) + " " +
                          (gpu_.driver_version != 0 ? version.text() : gpu_.sdl_driver_version) +
                          (gpu_.driver_info.empty() ? gpu_.sdl_driver_info.empty() ? "" : " (" + gpu_.sdl_driver_info + ")"
                                                    : " (" + gpu_.driver_info + ")"));
  gpu_issues_ = debug::match_gpu_issues(gpu_, debug::known_gpu_issues());
  const bool apply = app_.settings.toggle(key::kGpuWorkarounds);
  for (const debug::GpuIssue* issue : gpu_issues_) {
    const std::string text = std::string("known GPU issue: ") + std::string(issue->problem) + "; workaround: " +
                             debug::workaround_names(issue->workarounds) + (apply ? "" : " (switched off on the Debug page)");
    log::warning("window", text);
    if (perf_) perf_->note(0, "known_gpu_issue", text);
  }
}

void GameScreen::write_perf_report() {
  if (!perf_) return;
  using Section = debug::PerfReport::Section;
  std::vector<Section> sections;
  sections.push_back(system_section());
  {
    Section g;
    g.name = "gpu";
    const debug::DriverVersion version = debug::decode_driver_version(gpu_.vendor_id, gpu_.driver_id, gpu_.driver_version, gpu_.os);
    const char* renderer = SDL_GetRendererName(app_.renderer);
    char hex[16];
    std::string summary = gpu_.backend.empty() ? std::string("no SDL GPU device; renderer ") + (renderer ? renderer : "none")
                                               : gpu_.backend + ": " + (gpu_.name.empty() ? "name unknown" : gpu_.name);
    if (!gpu_.device_type.empty()) summary += " (" + gpu_.device_type + ")";
    if (gpu_.driver_version != 0) summary += ", driver " + gpu_.driver_name + " " + version.text();
    else if (!gpu_.sdl_driver_version.empty()) summary += ", driver " + gpu_.sdl_driver_name + " " + gpu_.sdl_driver_version;
    if (gpu_.vram_bytes != 0) summary += ", " + std::to_string(gpu_.vram_bytes >> 20) + " MB";
    g.text("summary", summary);
    g.text("backend", gpu_.backend.empty() ? "none" : gpu_.backend);
    g.text("renderer", renderer != nullptr ? renderer : "none");
    g.text("name", gpu_.name);
    g.text("vendor", debug::vendor_name(gpu_.vendor_id));
    std::snprintf(hex, sizeof hex, "0x%04x", gpu_.vendor_id);
    g.text("vendor_id", hex);
    std::snprintf(hex, sizeof hex, "0x%04x", gpu_.device_id);
    g.text("device_id", hex);
    g.text("device_type", gpu_.device_type.empty() ? "unknown" : gpu_.device_type);
    g.number("driver_id", gpu_.driver_id);
    g.text("driver_name", gpu_.driver_name);
    g.text("driver_info", gpu_.driver_info);
    g.number("driver_version_raw", gpu_.driver_version);
    g.text("driver_version", gpu_.driver_version != 0 ? version.text() : "");
    g.text("driver_version_scheme", gpu_.driver_version != 0 ? version.scheme : "");
    g.text("api_version", gpu_.api_version != 0 ? debug::api_version_text(gpu_.api_version) : "");
    g.number("vram_mb", static_cast<double>(gpu_.vram_bytes >> 20));
    g.text("sdl_driver_name", gpu_.sdl_driver_name);
    g.text("sdl_driver_version", gpu_.sdl_driver_version);
    g.text("sdl_driver_info", gpu_.sdl_driver_info);
    std::string fallbacks;
    for (const std::string& n : app_.start_notes) fallbacks += (fallbacks.empty() ? "" : "; ") + n;
    g.text("start_fallbacks", fallbacks);
    g.text("hardware_3d_problem", hardware_problem_);
    sections.push_back(std::move(g));
  }
  {
    Section k;
    k.name = "known_gpu_issues";
    const bool apply = app_.settings.toggle(key::kGpuWorkarounds);
    k.text("summary", gpu_issues_.empty() ? "no known GPU issue matches"
                                          : std::to_string(gpu_issues_.size()) + " known GPU issue(s) match; workarounds " +
                                                (apply ? debug::workaround_names(workarounds_) : "switched off"));
    k.number("matched", static_cast<double>(gpu_issues_.size()));
    k.flag("workarounds_on", apply);
    k.text("workarounds_applied", debug::workaround_names(workarounds_));
    for (std::size_t i = 0; i < gpu_issues_.size(); ++i)
      k.text("issue_" + std::to_string(i + 1), std::string(gpu_issues_[i]->problem) + " -> " +
                                                   debug::workaround_names(gpu_issues_[i]->workarounds));
    sections.push_back(std::move(k));
  }
  {
    const platform::Settings& st = app_.settings;
    Section t;
    t.name = "settings";
    // As the last frame had them: the console may be gone by now.
    const bool hardware = hardware_.is_open() && !hardware_failed_ && ui::hardware_3d(st);
    const debug::PerfFrame last = perf_->frames() != 0 ? perf_->all().back() : debug::PerfFrame{};
    const auto path_2d = [&](int i) { return (i == 0 ? last.top_2d_gpu : last.bottom_2d_gpu) ? "gpu" : "processor"; };
    int w = 0, h = 0;
    SDL_GetWindowSizeInPixels(app_.window, &w, &h);
    const char* filter = filter_ == gfx::ScreenFilter::SharpSmoothEdges ? "sharp pixels, smooth edges"
                         : filter_ == gfx::ScreenFilter::Smooth         ? "smooth"
                                                                        : "sharp";
    char summary[512];
    std::snprintf(summary, sizeof summary,
                  "scale %lld, 3D %dx (%s), widescreen %s (HUD %s), 3D by %s, 2D top %s / bottom %s, filter %s, "
                  "textures %s, window %d x %d%s, vsync %s",
                  st.number(key::kScale), hardware ? scale_3d() : 1, st.choice(key::k3DResolution).c_str(),
                  std::string(aspect_.name()).c_str(), st.choice(key::kWidescreenHud).c_str(), hardware ? "gpu" : "processor", path_2d(0),
                  path_2d(1), filter, st.choice(key::kTextures).c_str(), w, h,
                  fullscreen_applied_ ? " full screen" : "", vsync_mode_.c_str());
    t.text("summary", summary);
    t.number("scale", static_cast<double>(st.number(key::kScale)));
    t.text("resolution_3d_setting", st.choice(key::k3DResolution));
    t.number("resolution_3d", hardware ? scale_3d() : 1);
    t.flag("widescreen", wide_);
    t.text("widescreen_aspect", std::string(aspect_.name()));
    t.text("widescreen_hud", st.choice(key::kWidescreenHud));
    t.text("renderer_3d", hardware ? "gpu" : "processor");
    t.text("renderer_2d_top", path_2d(0));
    t.text("renderer_2d_bottom", path_2d(1));
    t.text("filter", filter);
    t.text("textures", st.choice(key::kTextures));
    t.text("anti_aliasing", st.choice(key::kAntiAliasing));
    t.number("msaa_samples", hardware ? hardware_.msaa_samples() : 1);
    t.text("arrangement", st.choice(key::kArrangement));
    t.number("window_width", w);
    t.number("window_height", h);
    t.flag("fullscreen", fullscreen_applied_);
    t.flag("vsync", vsync_);
    t.text("present_mode", vsync_mode_);
    t.flag("unthrottled", app_.options.unthrottled);
    t.flag("frame_log_sync", frame_log::state().sync);
    t.text("code", !app_.native_code ? "interpreted" : app_.translated_build ? "translated" : "built game");
    sections.push_back(std::move(t));
  }
  const std::string text = perf_->json(sections, frame_log::state().sync, vsync_);
  std::ofstream out(perf_path_, std::ios::binary);
  out << text;
  if (out) {
    log::info("frames", "the performance report was written to " + utf8(perf_path_));
    std::printf("The performance report was written to %s\n", utf8(perf_path_).c_str());
  } else {
    log::warning("frames", "cannot write the performance report to " + utf8(perf_path_));
  }
  perf_.reset();
}

}  // namespace bd::app
