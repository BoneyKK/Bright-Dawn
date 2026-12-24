// What the window program's parts share: the command line, the settings,
// the window and its renderer, and the program's own screens.
#pragma once

#include <SDL3/SDL.h>

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

#include "app/gui.h"
#include "app/update_check.h"
#include "input/bindings.h"
#include "platform/settings.h"
#include "ui/problem_report.h"
#include "translated_table.h"

namespace bd::app {

// What the command line asked for besides settings, which go into the
// settings as values for this run.
struct Options {
  std::filesystem::path source;  // A ROM, or a folder extracted from one; empty: the launcher.
  bool unthrottled = false;
  bool interpret_only = false;
  std::uint64_t frames = 0;
  std::string capture;
  std::uint64_t capture_every = 0;
  std::uint64_t capture_from = 0;  // --capture-every from this frame on.
  // Write the 3D scene of the last frame here (nds/scene_dump.h).
  std::filesystem::path dump_3d;
  // Draw the 2D pictures with the processor too, and log where the graphics
  // hardware's differ.
  bool check_2d = false;
  // Frame by frame (debug/frame_stepper.h): hold after this frame (0:
  // never), then take this many single steps by themselves and run on.
  std::uint64_t pause_at = 0, step_count = 0;
  // Write the performance report here at the end (debug/perf_report.h).
  std::filesystem::path perf_report;
  std::filesystem::path record_sound;
  // Write a hash of the emulated state at each frame's end here
  // (nds::Console::state_hash), a line a frame: for the Worker threads'
  // tests, that every thread count leaves the game as Off does.
  std::filesystem::path state_hash;  // Keep the game's sound in this WAV file.
  // The launcher downloads the music pack from here instead of from its own
  // link (ui/music_download.h): for trying a pack before its link is in.
  std::string music_pack_url;  // Also write a frame every so many, named FILE-frame.bmp.
  std::vector<input::ScriptedPress> script;
  std::vector<input::ScriptedTouch> touches;
  std::vector<input::ScriptedStick> sticks;
};

struct App {
  Options options;
  platform::Settings settings;
  std::filesystem::path user_data;     // Empty if there is none.
  std::filesystem::path settings_path;  // Empty: not saved.
  SDL_Window* window = nullptr;
  SDL_Renderer* renderer = nullptr;
  // The GPU device the renderer draws with, when it is SDL's GPU renderer
  // (on Vulkan): the graphics hardware's 3D scenes use it too. Destroyed
  // after the renderer.
  SDL_GPUDevice* gpu = nullptr;
  Gui gui;
  // The translated code linked in (bright-dawn-game), or an empty table.
  const TranslatedEntry* translation = nullptr;
  bool translated_build = false;
  // Whether the game being played runs translated code (linked in, or the
  // game built from the player's ROM), not only the interpreter.
  bool native_code = false;
  // What happened as the window was opened: a backend that failed and the
  // renderer used instead (for the performance report).
  std::vector<std::string> start_notes;
  // What "Report a problem" fills in; kept up to date as the run goes on.
  ui::ProblemReport report;
  // The check for a newer Bright Dawn: asked of GitHub once a start, when
  // the launcher first shows, and kept while the game is played; and
  // whether its popup has been shown this start (ui/update_check.h).
  UpdateCheck update;
  ui::UpdateOffer update_offer;

  explicit App(platform::Settings s) : settings(std::move(s)) {}

  // The player changed these settings: saved, and logged.
  void settings_changed(const std::vector<std::string>& keys);
  void set_setting(std::string_view key, std::string_view value);
};

// Shows a message in a box, as well as logging it, since on Windows the
// window program has no console to print to.
void complain(SDL_Window* window, const std::string& message);

// Opens a folder in the system's file manager, making it first if need be.
void open_folder(const std::filesystem::path& folder);

// The music folder in the user data folder (empty if there is none): the
// replacement music is read from it (audio/music_pack.h), and the music
// pack goes into it. Made at start, so that it is there to be filled.
std::filesystem::path music_folder(const std::filesystem::path& user_data);

// The mods folder in the user data folder (empty if there is none), with a
// folder for each mod (mods/mod.h). Made at start too.
std::filesystem::path mods_folder(const std::filesystem::path& user_data);

// Where the frame log is written (launcher, Debug page): next to the
// program.
std::filesystem::path frame_log_path();
// Where the performance report is written when the launcher's Debug page
// asks for it: next to the program too.
std::filesystem::path perf_report_path();

// "Report a problem": opens the project's bug form in the browser, with what
// is known of this run filled in, and the folder of the logs, so that the
// log can be attached.
void report_problem(const App& app);

}  // namespace bd::app
