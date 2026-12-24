#include "ui/game_settings.h"

#include <algorithm>
#include <string>

namespace bd::ui {

using platform::SettingDef;
using platform::SettingKind;

std::vector<SettingDef> game_setting_definitions() {
  const auto toggle = [](std::string_view k, const char* chapter, const char* label, const char* help, bool on) {
    SettingDef d;
    d.key = std::string(k);
    d.chapter = chapter;
    d.label = label;
    d.help = help;
    d.kind = SettingKind::Toggle;
    d.default_value = on ? "on" : "off";
    return d;
  };
  const auto number = [](std::string_view k, const char* chapter, const char* label, const char* help, long long low,
                         long long high, long long value) {
    SettingDef d;
    d.key = std::string(k);
    d.chapter = chapter;
    d.label = label;
    d.help = help;
    d.kind = SettingKind::Number;
    d.low = low;
    d.high = high;
    d.default_value = std::to_string(value);
    return d;
  };
  const auto choice = [](std::string_view k, const char* chapter, const char* label, const char* help,
                         std::vector<platform::SettingChoice> choices, const char* value) {
    SettingDef d;
    d.key = std::string(k);
    d.chapter = chapter;
    d.label = label;
    d.help = help;
    d.kind = SettingKind::Choice;
    d.choices = std::move(choices);
    d.default_value = value;
    return d;
  };

  std::vector<SettingDef> defs;
  defs.push_back(number(key::kScale, "Display", "Window size",
                        "Sets the window's size, in times the DS's size.", 1, 8, 2));
  defs.push_back(choice(key::kArrangement, "Display", "The two screens",
                        "Sets where the DS's two screens are placed.",
                        {{"stacked", "One above the other"}, {"side_by_side", "Side by side"},
                         {"bottom_only", "Bottom screen only"}},
                        "stacked"));
  // The arrangement to go back to from the touch screen alone (Controls,
  // Bottom screen only).
  SettingDef previous;
  previous.key = std::string(key::kPreviousArrangement);
  previous.label = "Screens before the bottom screen only";
  previous.help = "Sets where the Bottom screen only hotkey goes back to.";
  previous.kind = SettingKind::Choice;
  previous.choices = {{"stacked", "One above the other"}, {"side_by_side", "Side by side"}};
  previous.default_value = "stacked";
  defs.push_back(previous);
  defs.push_back(toggle(key::kTouchScreenFirst, "Display", "Touch screen first",
                        "Puts the touch screen above or left of the other.", false));
  defs.push_back(toggle(key::kTitleLogo, "Display", "Title logo on the touch screen",
                        "On the game's title, shows its logo from the top screen on the touch screen too, above "
                        "its text: most of use with Bottom screen only. With the graphics hardware.",
                        true));
  defs.push_back(number(key::kGap, "Display", "Gap between the screens",
                        "Sets the space between the screens, in DS pixels.", 0, 96, 0));
  defs.push_back(choice(key::kScaling, "Display", "Scaling",
                        "Scales the screens by whole numbers, or to fill the window.",
                        {{"whole", "Whole numbers"}, {"fill", "Fill the window"}}, "whole"));
  defs.push_back(choice(key::kScreenFilter, "Display", "Screen filtering",
                        "Sets how the screens' pixels are smoothed when scaled.",
                        {{"sharp_smooth_edges", "Sharp pixels, smooth edges"},
                         {"smooth", "Smooth (bilinear)"},
                         {"sharp", "Sharp (nearest)"}},
                        "sharp_smooth_edges"));
  defs.push_back(toggle(key::kFullscreen, "Display", "Full screen", "Starts full screen; F11 switches it.", false));
  defs.push_back(toggle(key::kVsync, "Display", "Wait for the screen's refresh",
                        "Shows each picture when the screen refreshes, without tearing.", true));
  defs.push_back(choice(key::kRenderer, "Display", "Drawing",
                        "Sets what draws the window, from the next start.",
                        {{"vulkan", "Vulkan"}, {"system", "The system's own"}}, "vulkan"));
  defs.push_back(choice(key::k3DDrawing, "Graphics", "3D drawing",
                        "Sets what draws 3D scenes: the graphics hardware (fast, sharper) or the processor (exact).",
                        {{"hardware", "Graphics hardware"}, {"processor", "Processor"}}, "hardware"));
  defs.push_back(choice(key::k3DResolution, "Graphics", "3D resolution",
                        "Sets how many times the DS's resolution the graphics hardware draws 3D scenes at.",
                        {{"auto", "To fit the window"},
                         {"1", "1x (256 by 192)"},
                         {"2", "2x"},
                         {"3", "3x"},
                         {"4", "4x"},
                         {"5", "5x"},
                         {"6", "6x"},
                         {"7", "7x"},
                         {"8", "8x (2048 by 1536)"}},
                        "auto"));
  defs.push_back(toggle(key::kFineCoordinates, "Graphics", "High-resolution coordinates",
                        "Above 1x, places 3D models between the DS's pixels, so that they move smoothly.", true));
  defs.push_back(choice(key::kEdgeMarking, "Graphics", "Outlines",
                        "Sets the outlines the game draws around 3D models (edge marking): as wide as a DS pixel at "
                        "any resolution, one pixel wide, or none.",
                        {{"original", "Original thickness"}, {"pixel", "1 pixel"}, {"off", "Off"}}, "original"));
  defs.push_back(choice(key::kAntiAliasing, "Graphics", "Anti-aliasing",
                        "Smooths the edges of 3D models drawn by the graphics hardware above 1x and in "
                        "widescreen, where the DS's own smoothing is not drawn. MSAA draws each edge pixel from "
                        "several points of it: more points give smoother edges and cost more. The 2D stays sharp.",
                        {{"off", "Off"}, {"msaa2", "MSAA 2x"}, {"msaa4", "MSAA 4x"}, {"msaa8", "MSAA 8x"}},
                        "off"));
  defs.push_back(choice(key::kFrameRate, "Graphics", "Frame rate",
                        "Draws the bottom screen's 3D at this many pictures a second, with the graphics hardware: "
                        "between two of the game's pictures, each model is drawn where it is at that time. The "
                        "game still runs at its own speed, and the top screen, the text and the menus stay as it "
                        "draws them. With vsync, a screen that refreshes fewer times a second shows as many as it "
                        "refreshes. The 3D is shown about 25 ms later than with Original.",
                        {{"original", "Original"}, {"60", "60"}, {"90", "90"}, {"120", "120"}}, "original"));
  // Once a toggle: an older file's "on" is 16:9.
  SettingDef wide = choice(key::kWidescreen, "Graphics", "Widescreen (3D)",
                           "With the graphics hardware, shows the 3D scene on the main screen wider: 16:9 (a "
                           "third wider) or 16:10 (a fifth wider, as the Steam Deck's screen). The 2D pictures "
                           "stay 4:3, but for the HUD (Widescreen HUD).",
                           {{"off", "Off"}, {"16:9", "16:9"}, {"16:10", "16:10"}}, "off");
  wide.aliases = {{"on", "16:9"}, {"yes", "16:9"}, {"true", "16:9"}, {"1", "16:9"},
                  {"no", "off"},  {"false", "off"}, {"0", "off"}};
  defs.push_back(wide);
  SettingDef hud = choice(key::kWidescreenHud, "Graphics", "Widescreen HUD",
                          "In widescreen, draws the boxes, icons and bars of the menus and the field at the wide "
                          "screen's edges (Wide), or where the game puts them, in the middle (Centred).",
                          {{"wide", "Wide"}, {"centred", "Centred"}}, "wide");
  hud.shown_with = std::string(key::kWidescreen);
  defs.push_back(hud);
  defs.push_back(choice(key::kWorkerThreads, "Graphics", "Worker threads",
                        "Runs the game on one thread and draws and shows its pictures on another, and splits "
                        "the drawing of a picture between this many threads in all. The game, its timing and "
                        "its pictures stay the same; with Off, everything runs on one thread. Auto uses as "
                        "many as this computer has processors, at most 8 (Off with one). Off, or Off no "
                        "more, from the next start of the game.",
                        {{"auto", "Auto"}, {"off", "Off"}, {"2", "2"}, {"4", "4"}, {"8", "8"}}, "auto"));
  defs.push_back(choice(key::kTextures, "Graphics", "Textures in 3D scenes",
                        "Sets whether 3D textures are drawn sharp, as on the DS, or smoothed: from the four "
                        "nearest texels, or from three of them, as the N64 does.",
                        {{"sharp", "Sharp (nearest)"}, {"smooth", "Smooth (bilinear)"}, {"n64", "N64 (3-point)"}},
                        "sharp"));
  defs.push_back(toggle(key::kSound, "Sound", "Sound", "Plays the game's sound and music.", true));
  defs.push_back(number(key::kVolume, "Sound", "Volume", "Sets how loud the game's sound is, in percent.", 0, 100, 100));
  defs.push_back(choice(key::kSoundQuality, "Sound", "Sound quality",
                        "Enhanced plays the mix of the game's sound at full precision. Original rounds it to 10 "
                        "bits, as the DS does.",
                        {{"enhanced", "Enhanced"}, {"original", "Original (as the DS)"}}, "enhanced"));
  defs.push_back(choice(key::kInterpolation, "Sound", "Interpolation",
                        "Makes the game's sampled sounds go smoothly from one sample to the next, in one of "
                        "melonDS's ways, for less hiss. None holds each sample until the next, as the DS does.",
                        {{"none", "None (as the DS)"},
                         {"linear", "Linear"},
                         {"cosine", "Cosine"},
                         {"cubic", "Cubic"},
                         {"gaussian", "Gaussian (as the SNES)"}},
                        "cubic"));
  defs.push_back(toggle(key::kReplaceMusic, "Sound", "Replacement music",
                        "Plays Ogg Vorbis files from the \"music\" folder in the user data folder in place of the "
                        "game's music: a file named after a piece of the game's music (SEQ_MAP1.ogg), or as "
                        "music.ini there says, with a loop of its own. From the next piece of music.",
                        true));
  SettingDef music_volume = number(key::kMusicVolume, "Sound", "Replacement music volume",
                                   "Sets how loud the replacement music is, in percent of its usual level.", 0, 200, 100);
  music_volume.shown_with = std::string(key::kReplaceMusic);
  defs.push_back(music_volume);
  defs.push_back(toggle(key::kPlayBuilt, "Game", "Play the built game",
                        "Plays the game built from your ROM, when there is one.",
                        true));
  defs.push_back(choice(key::kLanguage, "Game", "Language",
                        "Sets the language of the game's text, from the next start of the game.",
                        {{"english", "English"},
                         {"french", "French (Fran\u00e7ais)"},
                         {"german", "German (Deutsch)"},
                         {"italian", "Italian (Italiano)"},
                         {"spanish", "Spanish (Espa\u00f1ol)"},
                         {"japanese", "Japanese"}},
                        "english"));
  defs.push_back(toggle(key::kAnalogWalking, kControlsChapter.data(), "Left stick: analog walking",
                        "On the field, a controller's left stick walks in any direction, from a walk to a run "
                        "by how far it is pushed. Off: the stick is the d-pad, as everywhere else.",
                        true));
  defs.push_back(toggle(key::kSkipOpening, "Quality of life", "Skip the opening with Start",
                        "In a new game, Start skips the long story at the start, up to the game's title.",
                        true));
  SettingDef rom;
  rom.key = std::string(key::kRom);
  rom.label = "ROM";
  rom.help = "Holds the ROM last chosen.";
  rom.kind = SettingKind::Text;
  defs.push_back(rom);
  defs.push_back(number(key::kBuildJobs, "Builder", "Parallel jobs",
                        "Sets how many files the builder compiles at once; 0 for one for each processor.",
                        0, 256, 0));
  SettingDef compiler;
  compiler.key = std::string(key::kBuildCompiler);
  compiler.chapter = "Builder";
  compiler.label = "Compiler";
  compiler.help = "Names a C++ compiler for the builder to use, such as g++ or clang++; empty for Zig.";
  compiler.kind = SettingKind::Text;
  defs.push_back(compiler);
  defs.push_back(choice(key::kLogLevel, "Log", "Detail",
                        "Sets how much the log records.",
                        {{"error", "Errors"}, {"warning", "Warnings"}, {"info", "What happens (normal)"},
                         {"debug", "In detail"}},
                        "info"));
  defs.push_back(number(key::kLogsKept, "Log", "Logs kept", "Sets how many runs' logs are kept.", 1, 100, 10));
  // Shown on the launcher's Mods page, not in a chapter.
  defs.push_back(toggle(key::kMods, "", "Use mods",
                        "Uses the files of the mods below in place of the game's own, from the next start of the game. "
                        "Your ROM is not changed.",
                        false));
  SettingDef mods_off;
  mods_off.key = std::string(key::kModsOff);
  mods_off.label = "Mods switched off";
  mods_off.help = "Holds the folders of the mods that are switched off, each between slashes (/one/two/); the others "
                  "are used.";
  mods_off.kind = SettingKind::Text;
  defs.push_back(mods_off);
  // Shown on the launcher's Updates page, not in a chapter.
  defs.push_back(toggle(key::kCheckUpdates, "", "Check for updates",
                        "When the launcher starts, asks GitHub whether a newer version of Bright Dawn is out. "
                        "Only the list of releases is fetched; nothing about you or your game is sent.",
                        true));
  SettingDef skipped;
  skipped.key = std::string(key::kSkippedVersion);
  skipped.label = "Skipped version";
  skipped.help = "Holds the version that the launcher does not offer again (Skip this version); empty for none.";
  skipped.kind = SettingKind::Text;
  defs.push_back(skipped);
  // Shown on the launcher's Debug page, not in a chapter.
  defs.push_back(toggle(key::kFrameLog, "", "Frame log",
                        "Writes what each frame costs to bright-dawn-frames.csv, next to the program, from the "
                        "next start of the game.",
                        false));
  defs.push_back(toggle(key::kFrameLogSync, "", "Sync mode",
                        "With the frame log: waits for the graphics hardware after each of its passes, so that "
                        "the log has each pass's real time. The game runs slower.",
                        false));
  defs.push_back(toggle(key::kProcessor2D, "", "2D by the processor",
                        "Draws the 2D pictures (backgrounds, sprites, text) with the processor, in place of the "
                        "graphics hardware, to compare the two. The game runs slower.",
                        false));
  defs.push_back(toggle(key::kPauseStep, "", "Pause and step",
                        "Hotkeys hold the game after the current frame (F5), run exactly one frame (F6) and "
                        "run on (F7). While held, nothing of the game runs; only the window is drawn.",
                        false));
  defs.push_back(toggle(key::kFrameOverlay, "", "Frame overlay",
                        "Shows the frame number, the frame's time, its three costliest parts and the graphics "
                        "card in a corner of the window, over the game's screens. F3 shows or hides it.",
                        false));
  defs.push_back(toggle(key::kCaptureHotkey, "", "Capture this frame",
                        "F8 writes the picture shown and the frame's row of the frame log to the captures "
                        "folder in the user data folder.",
                        false));
  defs.push_back(toggle(key::kPerfReport, "", "Performance report",
                        "At the end of each game, writes bright-dawn-performance.json next to the program: the "
                        "system, the graphics card and its driver, the settings and what each frame cost. "
                        "No pictures, game text, names or paths.",
                        false));
  defs.push_back(toggle(key::kGpuWorkarounds, "", "Known GPU issue workarounds",
                        "Applies the workarounds for the graphics card and driver in use where they are known "
                        "to have a problem. Switch off to check whether they are still needed.",
                        true));
  defs.push_back(choice(key::kDumpAssets, "", "Dump assets",
                        "Writes the game's 3D textures (PNG), sounds and music (Ogg Vorbis) to the dumps folder "
                        "as they are first used, from the next start of the game. For you only.",
                        {{"off", "Off"}, {"textures", "Textures"}, {"sounds", "Sounds"}, {"both", "Both"}},
                        "off"));
  // The bindings: not in a chapter of their own, as the Controls page draws
  // them; their defaults are input's.
  const auto bound_by_default = [](const Control& c, bool keyboard) {
    // Hotkeys: F9, and the right stick's button, which the DS has no use for;
    // the debug ones on keys only.
    switch (c.hotkey) {
      case Hotkey::BottomScreenOnly: return std::string(keyboard ? "F9" : "rightstick");
      case Hotkey::PauseFrame: return std::string(keyboard ? "F5" : "");
      case Hotkey::StepFrame: return std::string(keyboard ? "F6" : "");
      case Hotkey::ResumeFrame: return std::string(keyboard ? "F7" : "");
      case Hotkey::FrameOverlay: return std::string(keyboard ? "F3" : "");
      case Hotkey::CaptureFrame: return std::string(keyboard ? "F8" : "");
      case Hotkey::None: break;
    }
    for (const input::Binding& b :
         keyboard ? input::default_keyboard_bindings() : input::default_controller_bindings())
      if (b.button == c.button) return b.control;
    return std::string();
  };
  for (const Control& c : controls()) {
    for (const bool keyboard : {true, false}) {
      SettingDef d;
      d.key = keyboard ? c.keyboard_key : c.controller_key;
      d.label = (keyboard ? "Key for " : "Controller button for ") + c.label;
      d.help = "Binds a control to it; empty for none.";
      d.kind = SettingKind::Text;
      d.default_value = bound_by_default(c, keyboard);
      defs.push_back(d);
    }
  }
  return defs;
}

const std::vector<Control>& controls() {
  static const std::vector<Control> kControls = [] {
    using input::DsButton;
    std::vector<Control> list;
    for (const DsButton button : {DsButton::A, DsButton::B, DsButton::X, DsButton::Y, DsButton::L, DsButton::R,
                                  DsButton::Start, DsButton::Select, DsButton::Up, DsButton::Down, DsButton::Left,
                                  DsButton::Right}) {
      std::string id = input::name(button);
      std::transform(id.begin(), id.end(), id.begin(),
                     [](char ch) { return ch >= 'A' && ch <= 'Z' ? static_cast<char>(ch - 'A' + 'a') : ch; });
      list.push_back({input::name(button), "controls.keyboard." + id, "controls.controller." + id, button});
    }
    list.push_back({"Bottom screen only", "controls.keyboard.bottom_screen_only",
                    "controls.controller.bottom_screen_only", input::DsButton::A, Hotkey::BottomScreenOnly});
    // Debug (launcher, Debug page).
    list.push_back({"Debug: pause", "controls.keyboard.debug_pause", "controls.controller.debug_pause",
                    input::DsButton::A, Hotkey::PauseFrame});
    list.push_back({"Debug: step one frame", "controls.keyboard.debug_step", "controls.controller.debug_step",
                    input::DsButton::A, Hotkey::StepFrame});
    list.push_back({"Debug: resume", "controls.keyboard.debug_resume", "controls.controller.debug_resume",
                    input::DsButton::A, Hotkey::ResumeFrame});
    list.push_back({"Debug: frame overlay", "controls.keyboard.debug_overlay", "controls.controller.debug_overlay",
                    input::DsButton::A, Hotkey::FrameOverlay});
    list.push_back({"Debug: capture this frame", "controls.keyboard.debug_capture", "controls.controller.debug_capture",
                    input::DsButton::A, Hotkey::CaptureFrame});
    return list;
  }();
  return kControls;
}

namespace {

std::vector<input::Binding> bindings(const platform::Settings& settings, bool keyboard) {
  std::vector<input::Binding> list;
  for (const Control& c : controls()) {
    if (c.hotkey != Hotkey::None) continue;
    const std::string control = settings.value(keyboard ? c.keyboard_key : c.controller_key);
    if (!control.empty()) list.push_back({control, c.button});
  }
  return list;
}

bool same_name(const std::string& a, const std::string& b) {
  const auto lower = [](char ch) { return ch >= 'A' && ch <= 'Z' ? static_cast<char>(ch - 'A' + 'a') : ch; };
  return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [&](char x, char y) {
           return lower(x) == lower(y);
         });
}

}  // namespace

std::vector<input::Binding> keyboard_bindings(const platform::Settings& settings) { return bindings(settings, true); }
std::vector<input::Binding> controller_bindings(const platform::Settings& settings) {
  return bindings(settings, false);
}

std::vector<std::string> bound_twice(const platform::Settings& settings, bool keyboard) {
  std::vector<std::string> keys;
  const std::vector<Control>& list = controls();
  const auto key_of = [&](const Control& c) { return keyboard ? c.keyboard_key : c.controller_key; };
  for (std::size_t i = 0; i < list.size(); ++i) {
    const std::string mine = settings.value(key_of(list[i]));
    if (mine.empty()) continue;
    for (std::size_t j = 0; j < list.size(); ++j) {
      if (j != i && same_name(mine, settings.value(key_of(list[j])))) {
        keys.push_back(key_of(list[i]));
        break;
      }
    }
  }
  return keys;
}

std::string hotkey_binding(const platform::Settings& settings, Hotkey hotkey, bool keyboard) {
  for (const Control& c : controls())
    if (c.hotkey == hotkey && hotkey != Hotkey::None) return settings.value(keyboard ? c.keyboard_key : c.controller_key);
  return {};
}

std::vector<std::pair<std::string, std::string>> bottom_screen_switch(const platform::Settings& settings) {
  const std::string current = settings.choice(key::kArrangement);
  if (current == "bottom_only") return {{std::string(key::kArrangement), settings.choice(key::kPreviousArrangement)}};
  return {{std::string(key::kPreviousArrangement), current}, {std::string(key::kArrangement), "bottom_only"}};
}

void reset_controls(platform::Settings& settings) {
  for (const Control& c : controls()) {
    settings.reset(c.keyboard_key);
    settings.reset(c.controller_key);
  }
}

gfx::LayoutOptions layout_options(const platform::Settings& settings) {
  gfx::LayoutOptions options;
  const std::string& arrangement = settings.choice(key::kArrangement);
  options.arrangement = arrangement == "side_by_side"  ? gfx::Arrangement::SideBySide
                        : arrangement == "bottom_only" ? gfx::Arrangement::BottomOnly
                                                       : gfx::Arrangement::Stacked;
  options.scaling = settings.choice(key::kScaling) == "fill" ? gfx::Scaling::Fit : gfx::Scaling::WholeNumbers;
  options.gap = static_cast<int>(settings.number(key::kGap));
  options.bottom_first = settings.toggle(key::kTouchScreenFirst);
  options.wide_width = widescreen(settings).ds_width();
  return options;
}

gfx::ScreenFilter screen_filter(const platform::Settings& settings) {
  const std::string& v = settings.choice(key::kScreenFilter);
  if (v == "smooth") return gfx::ScreenFilter::Smooth;
  if (v == "sharp") return gfx::ScreenFilter::Sharp;
  return gfx::ScreenFilter::SharpSmoothEdges;
}

TextureFilter texture_filter(const platform::Settings& settings) {
  const std::string& v = settings.choice(key::kTextures);
  if (v == "smooth") return TextureFilter::Smooth;
  if (v == "n64") return TextureFilter::ThreePoint;
  return TextureFilter::Sharp;
}

bool hardware_3d(const platform::Settings& settings) { return settings.choice(key::k3DDrawing) == "hardware"; }

int msaa_samples(const platform::Settings& settings) {
  const std::string& v = settings.choice(key::kAntiAliasing);
  return v == "msaa2" ? 2 : v == "msaa4" ? 4 : v == "msaa8" ? 8 : 1;
}

nds::EdgeMarking edge_marking(const platform::Settings& settings) {
  using Marking = nds::EdgeMarking;
  const std::string chosen = settings.choice(key::kEdgeMarking);
  return chosen == "off" ? Marking::Off : chosen == "pixel" ? Marking::OnePixel : Marking::OriginalThickness;
}

nds::WideAspect widescreen(const platform::Settings& settings) {
  return nds::wide_aspect_named(settings.choice(key::kWidescreen));
}

int frame_rate(const platform::Settings& settings) {
  const std::string chosen = settings.choice(key::kFrameRate);
  const int rate = chosen == "60" ? 60 : chosen == "90" ? 90 : chosen == "120" ? 120 : 0;
  return std::min(rate, kMostFrameRate);
}

unsigned worker_threads(const platform::Settings& settings, unsigned cores) {
  const std::string chosen = settings.choice(key::kWorkerThreads);
  if (chosen == "off") return 1;
  if (chosen == "2") return 2;
  if (chosen == "4") return 4;
  if (chosen == "8") return 8;
  return cores <= 1 ? 1 : std::min(cores, 8u);
}

int resolution_3d(const platform::Settings& settings, int shown_height) {
  const std::string chosen = settings.choice(key::k3DResolution);
  if (chosen.size() == 1 && chosen[0] >= '1' && chosen[0] <= '8') return chosen[0] - '0';
  // No more pixels than are shown: the rest of the way is smoothed.
  return std::clamp(shown_height / 192, 1, 8);
}

nds::UserSettings::Language game_language(const platform::Settings& settings) {
  using Language = nds::UserSettings::Language;
  const std::string& v = settings.choice(key::kLanguage);
  if (v == "french") return Language::French;
  if (v == "german") return Language::German;
  if (v == "italian") return Language::Italian;
  if (v == "spanish") return Language::Spanish;
  if (v == "japanese") return Language::Japanese;
  return Language::English;
}

std::filesystem::path settings_file(const std::filesystem::path& user_data) { return user_data / "settings.txt"; }

}  // namespace bd::ui
