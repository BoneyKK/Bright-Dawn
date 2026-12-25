// Bright Dawn: the game in a window.
//
// Started without a ROM, it shows the launcher (app/launcher.h): the ROM is
// chosen, the game built and the settings changed there, without the
// command line. Started with one (or with a folder extracted from it), it
// plays it at once. Either way the settings are those kept in the user data
// directory, which the command line can change for one run, and every run
// writes a log there (core/log.h).
//
// Built as bright-dawn, every instruction of the game is interpreted. Built
// as bright-dawn-game (BD_TRANSLATED_GAME), the game's code translated to C++
// from the user's own ROM is linked in and runs natively wherever it has
// been translated, with the interpreter behind it.
#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cinttypes>
#include <cstdio>
#include <memory>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "app/app.h"
#include "app/build_tools.h"
#include "app/game_screen.h"
#include "app/hang_watch.h"
#include "app/launcher.h"
#include "app/window_icon.h"
#include "audio/music_replacer.h"
#include "core/log.h"
#include "core/version.h"
#include "debug/frame_log.h"
#include "game_library_host.h"
#include "gfx/screen_layout.h"
#include "input/bindings.h"
#include "mods/mod.h"
#include "mods/replacements.h"
#include "nds/bios_rom.h"
#include "nds/console.h"
#include "nds/keypad.h"
#include "nds/program.h"
#include "nds/save_keeper.h"
#include "platform/crash_log.h"
#include "platform/paths.h"
#include "rom/game_id.h"
#include "rom/program_code.h"
#include "rom/rom.h"
#include "rom/sdat.h"
#include "translated_table.h"
#include "ui/game_settings.h"

namespace {

using namespace bd;
using app::App;
using app::complain;

const TranslatedEntry kNoTranslations[] = {{0, nullptr, -1, nullptr, 0}};

#ifdef BD_TRANSLATED_GAME
constexpr bool kHasTranslation = true;
const TranslatedEntry* const kTranslation = translated_table;
#else
constexpr bool kHasTranslation = false;
const TranslatedEntry* const kTranslation = kNoTranslations;
#endif

// The input module's button order is the keypad's.
constexpr bool same_button_order() {
  using bd::input::DsButton;
  using bd::nds::Button;
  constexpr std::array<std::pair<DsButton, Button>, 12> pairs = {{
      {DsButton::A, Button::A}, {DsButton::B, Button::B}, {DsButton::Select, Button::Select},
      {DsButton::Start, Button::Start}, {DsButton::Right, Button::Right}, {DsButton::Left, Button::Left},
      {DsButton::Up, Button::Up}, {DsButton::Down, Button::Down}, {DsButton::R, Button::R},
      {DsButton::L, Button::L}, {DsButton::X, Button::X}, {DsButton::Y, Button::Y},
  }};
  for (const auto& [a, b] : pairs)
    if (static_cast<unsigned>(a) != static_cast<unsigned>(b)) return false;
  return true;
}
static_assert(same_button_order());

constexpr const char* kUsage =
    "Usage: bright-dawn [options] [ROM file, or a directory extracted from it]\n"
    "\n"
    "Without a ROM, the launcher is shown: choose the ROM, build the game, change the\n"
    "settings. With one, it is played at once.\n"
    "\n"
    "These change a setting for this run only (the settings themselves are kept in\n"
    "the user data directory, and changed in the launcher or the game's menu):\n"
    "  --scale N             start with the screens N times their size (1 to 8)\n"
    "  --side-by-side        the screens side by side instead of one above the other\n"
    "  --bottom-only         the touch screen alone\n"
    "  --gap N               N DS pixels between the screens (0 to 96)\n"
    "  --touch-screen-first  the touch screen above (or left of) the other\n"
    "  --fit                 fill the window instead of scaling by whole numbers\n"
    "  --fullscreen          start full screen\n"
    "  --no-vsync            do not wait for the screen's refresh to show a picture\n"
    "  --screen-filter MODE  scaling the screens: sharp_smooth_edges (sharp pixels,\n"
    "                        smooth edges; the default), smooth (bilinear) or\n"
    "                        sharp (nearest)\n"
    "  --textures MODE       3D scenes' textures: sharp (nearest, as on the DS),\n"
    "                        smooth (bilinear) or n64 (the N64's three-point)\n"
    "  --3d WAY              drawing 3D scenes: hardware (the graphics hardware; the\n"
    "                        default) or processor (exact, slower)\n"
    "  --3d-resolution N     the graphics hardware's 3D at N times the DS's\n"
    "                        resolution (1 to 8), or auto (to fit the window)\n"
    "  --anti-aliasing MODE  smoothing of 3D edges with the graphics hardware above\n"
    "                        1x and in widescreen: off (the default), msaa2, msaa4\n"
    "                        or msaa8\n"
    "  --edge-marking MODE   outlines the game draws around 3D models: original (as\n"
    "                        wide as a DS pixel; the default), pixel (one pixel of\n"
    "                        the 3D resolution) or off\n"
    "  --widescreen [ASPECT] the 3D scene on the main screen wider, with the graphics\n"
    "                        hardware: 16:9 (a third wider; the default) or 16:10\n"
    "                        (a fifth wider, as the Steam Deck's screen); off for none\n"
    "  --frame-rate RATE     the bottom screen's 3D drawn at 60, 90 or 120 pictures a\n"
    "                        second, blended between the game's (with the graphics\n"
    "                        hardware), or original (the default)\n"
    "  --threads N           worker threads: auto (the default), off (everything on one\n"
    "                        thread), 2, 4 or 8\n"
    "  --mute                no sound\n"
    "  --sound-quality MODE  the game's sound mixed at full precision: enhanced (the\n"
    "                        default) or original (rounded to 10 bits, as the DS)\n"
    "  --interpolation MODE  sampled sounds between their samples, as melonDS does:\n"
    "                        none (as the DS), linear, cosine, cubic (the default)\n"
    "                        or gaussian\n"
    "  --no-music-pack       the game's own music, not the replacement music\n"
    "  --mods                use the mods in the mods folder of the user data directory\n"
    "  --no-mods             the game's own files only (the default)\n"
    "  --language LANGUAGE   the console's language, which the game shows its text in:\n"
    "                        english, french, german, italian, spanish or japanese\n"
    "  --renderer WAY        drawing the window: vulkan (the default; the system's own\n"
    "                        where Vulkan cannot be used) or system\n"
    "  --log-level LEVEL     error, warning, info or debug\n"
    "  --frame-log           write what each frame costs to bright-dawn-frames.csv,\n"
    "                        next to the program\n"
    "  --frame-log-sync      the same, waiting for the graphics hardware after each\n"
    "                        pass, so that the log has each pass's real time\n"
    "  --processor-2d        draw the 2D pictures with the processor, not the\n"
    "                        graphics hardware (to compare the two)\n"
    "  --dump-assets WHAT    write the game's 3D textures (PNG), sounds and music\n"
    "                        (Ogg Vorbis) to the dumps folder in the user data\n"
    "                        directory as they are used: off, textures, sounds or both\n"
    "\n"
    "Other options:\n"
    "  --no-settings         use the default settings, and do not keep any changes\n"
    "  --log-to-stderr       also write the log to the standard error stream\n"
    "  --unthrottled         run as fast as possible instead of at the console's rate\n"
    "  --frames N            stop after N frames\n"
    "  --hold BUTTON@F[-L]   hold a DS button from frame F to frame L (counting from 1),\n"
    "                        as if pressed; may be given more than once\n"
    "  --touch X,Y@F[-L]     touch the touch screen at pixel X,Y from frame F to frame L;\n"
    "                        may be given more than once\n"
    "  --touch-wide X,Y@F[-L]  the same on a wide touch screen (widescreen): X from -64\n"
    "                        to 319, the DS's columns 0 to 255 in the middle\n"
    "  --stick X,Y@F[-L]     push a controller's left stick to X,Y (percent of its reach,\n"
    "                        -100 to 100, down positive) from frame F to frame L\n"
    "  --capture FILE        with --frames, write the window's last frame to FILE (BMP)\n"
    "  --capture-every N     with --capture, also write every Nth frame, to FILE-N.bmp\n"
    "  --capture-from F      with --capture-every, from frame F on\n"
    "  --dump-3d FILE        with --frames, write the 3D scene of the last frame to FILE,\n"
    "                        to find faults in its drawing (it holds the game's textures)\n"
    "  --pause-at N          hold the game after frame N (as the Pause and step hotkeys)\n"
    "  --step-count M        with --pause-at, then run M frames one at a time, each\n"
    "                        shown (and captured with --capture-every 1), and run on\n"
    "  --perf-report FILE    at the end, write the performance report (JSON) to FILE\n"
    "  --check-2d            draw the 2D pictures with the processor too, and log where\n"
    "                        the graphics hardware's differ\n"
    "  --state-hash FILE     write a hash of the game's state (main and video memory,\n"
    "                        the ARM9's registers) at each frame's end to FILE, a line a frame\n"
    "  --record-sound FILE   keep the program's sound in FILE (WAV, 16-bit stereo,\n"
    "                        48,000 samples a second)\n"
    "  --music-pack-url URL  the launcher's music pack from URL (a Google Drive link,\n"
    "                        https:// or file://), to try a pack before its link is in\n"
    "  --interpret-only      interpret the game's code, even where the game is built\n"
    "  --video-drivers       list the window systems this build can use, and stop\n"
    "  --extract-code ROM DIR  check the ROM, write its program code to DIR (for the\n"
    "                        game builder), and stop\n"
    "  --version             print the version, and stop\n"
    "\n"
    "Keyboard, unless changed in Settings, Controls: arrows, X = A, Z = B, S = X,\n"
    "A = Y, Q = L, W = R, Enter = Start, Right Shift = Select. Controllers: by\n"
    "position, as on the DS. The left mouse\n"
    "button on the touch screen is the stylus. Escape (or a controller's guide\n"
    "button): the menu. F11 or Alt+Enter: full screen. Tab: stacked or side by side.\n"
    "F12: whole-number scaling or fill. F9: the touch screen alone, or back.\n";

struct CommandLine {
  app::Options options;
  bool have_source = false;
  std::vector<std::pair<std::string_view, std::string>> overrides;
  bool no_settings = false;
  bool log_to_stderr = false;
};

bool parse_number(const char* text, long long low, long long high, long long& out) {
  char* end = nullptr;
  const long long value = std::strtoll(text, &end, 10);
  if (end == text || *end != '\0' || value < low || value > high) return false;
  out = value;
  return true;
}

std::string version_text(int version) {
  return std::to_string(SDL_VERSIONNUM_MAJOR(version)) + "." + std::to_string(SDL_VERSIONNUM_MINOR(version)) + "." +
         std::to_string(SDL_VERSIONNUM_MICRO(version));
}

// The log's file in the user data directory, and its first lines: what is
// running, on what, with which settings.
void start_log(const App& a, const CommandLine& cl, int argc, char** argv,
               const std::vector<std::string>& settings_problems, const std::string& data_problem) {
  const auto level = log::level_named(a.settings.choice(ui::key::kLogLevel));
  log::set_level(level.value_or(log::Level::Info));
  log::set_standard_error(cl.log_to_stderr);
  std::string log_problem;
  if (!a.user_data.empty()) {
    const std::filesystem::path folder = a.user_data / "logs";
    std::error_code ec;
    std::filesystem::create_directories(folder, ec);
    // The music folder is there from the start, to be filled.
    std::filesystem::create_directories(app::music_folder(a.user_data), ec);
    std::filesystem::create_directories(app::mods_folder(a.user_data), ec);
    const std::filesystem::path file = log::new_file_name(folder, "bright-dawn-");
    if (Status opened = log::open_file(file); !opened) {
      log_problem = opened.error().message;
    } else {
      log::remove_old_files(folder, "bright-dawn-", static_cast<std::size_t>(a.settings.number(ui::key::kLogsKept)));
      log::remove_old_files(folder, "not-native-", static_cast<std::size_t>(a.settings.number(ui::key::kLogsKept)));
      platform::log_crashes();
    }
  }
  log::info("start", std::string("Bright Dawn ") + BD_VERSION + (kHasTranslation ? ", the built game" : ""));
  std::string line;
  for (int i = 0; i < argc; ++i) line += (i == 0 ? "" : " ") + std::string(argv[i]);
  log::info("start", "command line: " + line);
  if (!data_problem.empty()) log::warning("start", "no user data directory: " + data_problem);
  else log::info("start", "user data: " + app::utf8(a.user_data));
  if (!log_problem.empty()) log::warning("start", log_problem);
  if (a.settings_path.empty()) {
    log::info("settings", "the defaults, not kept");
  } else {
    log::info("settings", "from " + app::utf8(a.settings_path));
    for (const std::string& p : settings_problems) log::warning("settings", p);
  }
  for (const platform::SettingDef& def : a.settings.definitions())
    if (!a.settings.is_default(def.key))
      log::info("settings", def.key + " = " + a.settings.value(def.key) +
                                (a.settings.overridden(def.key) ? " (for this run)" : ""));
}

void log_system(SDL_Renderer* renderer) {
  log::info("system", std::string(SDL_GetPlatform()) + ", " + std::to_string(SDL_GetNumLogicalCPUCores()) +
                          " processors, " + std::to_string(SDL_GetSystemRAM()) + " MB of memory");
  log::info("system", "SDL " + version_text(SDL_GetVersion()) + ", video: " +
                          (SDL_GetCurrentVideoDriver() != nullptr ? SDL_GetCurrentVideoDriver() : "none") +
                          ", renderer: " + (renderer != nullptr ? SDL_GetRendererName(renderer) : "none"));
  int count = 0;
  if (SDL_DisplayID* displays = SDL_GetDisplays(&count)) {
    for (int i = 0; i < count; ++i) {
      const SDL_DisplayMode* mode = SDL_GetCurrentDisplayMode(displays[i]);
      if (mode == nullptr) continue;
      log::writef(log::Level::Info, "system", "display %d: %d by %d at %.2f Hz, scale %.2f", i + 1, mode->w, mode->h,
                  static_cast<double>(mode->refresh_rate), static_cast<double>(SDL_GetDisplayContentScale(displays[i])));
    }
    SDL_free(displays);
  }
}

// Gives the window the program's icon (app/window_icon.h), at each size it
// has: the system picks the one that fits.
void set_window_icon(SDL_Window* window) {
  SDL_Surface* icon = nullptr;
  for (const app::window_icon::Png& png : app::window_icon::kPngs) {
    SDL_Surface* image = SDL_LoadPNG_IO(SDL_IOFromConstMem(png.data, png.size), true);
    if (image == nullptr) continue;
    if (icon == nullptr) {
      icon = image;
    } else {
      SDL_AddSurfaceAlternateImage(icon, image);
      SDL_DestroySurface(image);
    }
  }
  if (icon == nullptr) return;
  if (!SDL_SetWindowIcon(window, icon)) log::debug("window", std::string("the window has no icon: ") + SDL_GetError());
  SDL_DestroySurface(icon);
}

// Opens the window and its renderer, hidden until both are there. With
// `vulkan`, the window is made for Vulkan and drawn with SDL's GPU renderer
// on a Vulkan device, which the graphics hardware's 3D scenes share (else
// with SDL's Vulkan renderer); where neither can be done (no Vulkan driver,
// or one too old), the window is made again for the system's own renderer.
bool open_window(App& a, gfx::Point size, bool vulkan) {
  const SDL_WindowFlags flags = SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIDDEN;
  if (vulkan) {
    a.window = SDL_CreateWindow("Bright Dawn", size.x, size.y, flags | SDL_WINDOW_VULKAN);
    if (a.window != nullptr) {
      a.gpu = SDL_CreateGPUDevice(SDL_GPU_SHADERFORMAT_SPIRV, false, "vulkan");
      if (a.gpu != nullptr) a.renderer = SDL_CreateGPURenderer(a.gpu, a.window);
      if (a.renderer == nullptr) {
        const std::string why = SDL_GetError();
        log::warning("window", "SDL's GPU renderer cannot be used, so its Vulkan renderer draws instead: " + why);
        a.start_notes.push_back(std::string(a.gpu == nullptr ? "the Vulkan GPU device" : "SDL's GPU renderer") +
                                " could not be made (" + why + "); SDL's Vulkan renderer draws instead");
        if (a.gpu != nullptr) SDL_DestroyGPUDevice(a.gpu);
        a.gpu = nullptr;
        a.renderer = SDL_CreateRenderer(a.window, "vulkan");
      }
    }
    if (a.renderer == nullptr) {
      const std::string why = SDL_GetError();
      log::warning("window", "Vulkan cannot be used, so the system's own renderer draws instead: " + why);
      a.start_notes.push_back("Vulkan could not be used (" + why + "); the system's own renderer draws instead");
      if (a.window != nullptr) SDL_DestroyWindow(a.window);
      a.window = nullptr;
    }
  }
  if (a.renderer == nullptr) {
    a.window = SDL_CreateWindow("Bright Dawn", size.x, size.y, flags);
    if (a.window == nullptr) return false;
    a.renderer = SDL_CreateRenderer(a.window, nullptr);
    if (a.renderer == nullptr) {
      SDL_DestroyWindow(a.window);
      a.window = nullptr;
      return false;
    }
  }
  set_window_icon(a.window);
  SDL_ShowWindow(a.window);
  return true;
}

// The launcher's window: 4 by 3, as the game's menu pictures are, and a
// whole multiple of their size (256 by 192) that fits the display, at most
// four times. It cannot be resized; the game's window can.
// The places the game's code ran in the interpreter, not natively, go to a
// file of their own beside the run's log, with the same time in its name
// (logs/not-native-YYYYMMDD-HHMMSS.log), for the list of work to do.
constexpr std::uint64_t kNotNativeEvery = 3600;  // Frames: written again about once a minute.

std::filesystem::path not_native_path() {
  const std::filesystem::path log_file = log::file_path();
  if (log_file.empty()) return {};
  std::u8string name = log_file.filename().u8string();
  const std::u8string prefix = u8"bright-dawn-";
  if (name.rfind(prefix, 0) != 0) return {};
  return log_file.parent_path() / (u8"not-native-" + name.substr(prefix.size()));
}

// With the frames whose 3D the processor drew while the graphics hardware
// was asked for, by reason.
void write_not_native(nds::Console& console, const std::filesystem::path& path) {
  runtime::Machine& machine = console.machine();
  if (path.empty() || !machine.has_translations()) return;
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  out << runtime::not_native_report(machine.gaps());
  const nds::Display& display = console.display();
  const nds::Display::Statistics& d = display.statistics();
  out << "\n# 3D frames with the graphics hardware asked for: " << d.frames_3d_hardware << " drawn by it, "
      << d.frames_3d_processor << " by the processor\n# frames\treason the processor drew them\n";
  for (const auto& [why, frames] : display.fallbacks()) out << frames << '\t' << why << '\n';
  if (!out) log::warning("game", "the report of places not run natively could not be written");
}

void size_for_launcher(SDL_Window* window) {
  if ((SDL_GetWindowFlags(window) & SDL_WINDOW_FULLSCREEN) != 0) SDL_SetWindowFullscreen(window, false);
  if ((SDL_GetWindowFlags(window) & SDL_WINDOW_MAXIMIZED) != 0) SDL_RestoreWindow(window);
  int times = 4;
  SDL_Rect usable;
  if (SDL_GetDisplayUsableBounds(SDL_GetDisplayForWindow(window), &usable))
    times = std::clamp(std::min(usable.w * 9 / 10 / gfx::kScreenWidth, usable.h * 9 / 10 / gfx::kScreenHeight), 2, 4);
  SDL_SetWindowResizable(window, false);
  SDL_SetWindowSize(window, gfx::kScreenWidth * times, gfx::kScreenHeight * times);
  SDL_SetWindowPosition(window, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED);
}

struct Played {
  app::GameEnd end = app::GameEnd::Quit;
  int status = 0;
};

// The replacement music (audio/music_replacer.h): the sequences of the
// ROM's sound archive, by name, and the pack in the user data folder's
// "music" folder (which may be empty: the log still names the music the
// game plays, for whoever makes a pack). Nothing without named sequences.
// A sound archive that a mod replaces is the one the game plays from.
std::unique_ptr<audio::MusicReplacer> replacement_music(const rom::Rom& rom, const mods::Replacements& replacements,
                                                        const std::filesystem::path& user_data) {
  if (user_data.empty()) return nullptr;
  const std::filesystem::path folder = app::music_folder(user_data);
  std::vector<std::string> problems;
  audio::MusicPack pack = audio::MusicPack::scan(folder, problems);
  for (const std::string& p : problems) log::warning("music", p);
  if (pack.size() == 0) log::info("music", "no replacement music (none in " + app::utf8(folder) + ")");
  std::vector<rom::SdatSequence> sequences;
  for (const rom::NamedFile& f : rom.fs().named_files()) {
    const std::string& path = f.path;
    if (path.size() < 5 || path.compare(path.size() - 5, 5, ".sdat") != 0) continue;
    Result<ByteSpan> bytes = rom.file(f.file_id);
    if (const std::optional<ByteSpan> replaced = replacements.file(f.file_id)) bytes = *replaced;
    if (!bytes) continue;
    Result<std::vector<rom::SdatSequence>> found = rom::sdat_sequences(bytes.value());
    if (!found) {
      log::warning("music", path + ": " + found.error().message);
      continue;
    }
    sequences.insert(sequences.end(), found.value().begin(), found.value().end());
  }
  audio::SequenceCatalog catalog(sequences);
  if (catalog.size() == 0) return nullptr;
  if (pack.size() > 0)
    log::info("music", std::to_string(pack.size()) + " pieces of replacement music in " + app::utf8(folder) + ", for " +
                         std::to_string(catalog.size()) + " named sequences of the game");
  for (const auto& [name, track] : pack.tracks()) {
    bool known = false;
    for (const rom::SdatSequence& s : sequences) known = known || audio::sequence_key(s.name) == name;
    if (!known) log::warning("music", app::utf8(track.file.filename()) + ": the game has no sequence " + name);
  }
  return std::make_unique<audio::MusicReplacer>(std::move(catalog), std::move(pack));
}

// The files of the mods in use (mods/replacements.h), read once, before the
// game starts. The log says which mods there are, whose file is used in
// place of which of the game's, and what is not used and why.
mods::Replacements mod_files(const App& a, const rom::Rom& rom) {
  if (a.user_data.empty() || !a.settings.toggle(ui::key::kMods)) return {};
  const std::filesystem::path folder = app::mods_folder(a.user_data);
  mods::ModList found = mods::find_mods(folder);
  for (const std::string& p : found.problems) log::warning("mods", p);
  const std::string switched_off = a.settings.value(ui::key::kModsOff);
  std::vector<mods::Mod> in_use;
  for (mods::Mod& mod : found.mods) {
    if (!mods::is_on(switched_off, mod.folder)) {
      log::info("mods", mod.title() + ": switched off");
      continue;
    }
    log::info("mods", mod.title() + ": " + std::to_string(mod.files.size()) + (mod.files.size() == 1 ? " file" : " files"));
    for (const std::string& p : mod.problems) log::warning("mods", mod.name + ": " + p);
    in_use.push_back(std::move(mod));
  }
  mods::Replacements files(rom, in_use);
  for (const std::string& p : files.problems()) log::warning("mods", p);
  for (const mods::Used& u : files.used()) {
    log::info("mods", u.path + ": " + std::to_string(u.size) + " bytes from " + in_use[u.mod].name + " in place of " +
                          std::to_string(u.original_size) +
                          (u.compressed.empty() ? "" : "; compressed for the game as its own is (" + u.compressed + ")"));
    for (std::size_t other : u.not_used)
      log::warning("mods", u.path + ": " + in_use[other].name + " has it too; " + in_use[u.mod].name +
                               " comes later, so its file is used");
  }
  log::info("mods", files.replaced().empty()
                        ? "no file of the game is replaced (the mods folder: " + app::utf8(folder) + ")"
                        : "files of the game replaced by mods: " + std::to_string(files.replaced().size()));
  return files;
}

// Plays the game from `source` until the run ends.
Played play(App& a, const std::filesystem::path& source, bool can_go_back) {
  Played played;
  std::error_code ec;
  Result<nds::Program> loaded = Error{ErrorCode::Io, "not loaded"};
  Result<rom::Rom> rom = Error{ErrorCode::Io, "no ROM"};
  log::info("game", "loading " + app::utf8(source));
  if (std::filesystem::is_directory(source, ec)) {
    loaded = nds::program_from_directory(source);
  } else {
    rom = rom::Rom::open(source);
    if (!rom) {
      complain(a.window, rom.error().message);
      played.status = 1;
      return played;
    }
    if (auto status = rom::require_dark_dawn(rom.value().header()); !status) {
      complain(a.window, status.error().message);
      played.status = 1;
      return played;
    }
    const rom::KnownTitle* title = rom::identify_title(rom.value().header());
    log::writef(log::Level::Info, "game", "Golden Sun: Dark Dawn, %s, %.*s, %zu bytes", rom::to_string(title->region),
                static_cast<int>(title->game_code.size()), title->game_code.data(), rom.value().bytes().size());
    loaded = nds::program_from_rom(rom.value());
  }
  if (!loaded) {
    complain(a.window, loaded.error().message);
    played.status = 1;
    return played;
  }

  // The game's code: linked in (bright-dawn-game), or the game library built
  // from the player's ROM, or none. The library stays loaded while the
  // console that runs it exists.
  runtime::GameLibrary library;
  const TranslatedEntry* translation = kNoTranslations;
  if (!a.options.interpret_only) {
    if (a.translated_build) {
      translation = a.translation;
    } else if (a.settings.toggle(ui::key::kPlayBuilt) && !a.user_data.empty()) {
      const std::filesystem::path path = app::game_library_path(a.user_data);
      if (std::filesystem::is_regular_file(path, ec)) {
        if (library.open(path, BD_VERSION)) {
          translation = library.table();
          log::info("game", "the game library " + app::utf8(path) + ", built for " + library.built_for());
        } else {
          log::warning("game", "the game library " + app::utf8(path) + " is not used: " + library.error());
        }
      }
    }
  }
  std::size_t translated_functions = 0;
  while (translation[translated_functions].function != nullptr) ++translated_functions;
  std::printf("%zu translated functions in use\n", translated_functions);
  std::fflush(stdout);
  log::writef(log::Level::Info, "game", "%zu translated functions in use%s", translated_functions,
              translated_functions == 0 ? ": every instruction is interpreted" : "");
  a.report.code = translated_functions == 0 ? "The interpreter" : "The built game";
  a.native_code = translated_functions != 0;
  // Before the consoles, which read the mods' files from here.
  mods::Replacements replacements;
  if (rom) replacements = mod_files(a, rom.value());

  // The console: started anew whenever the game asks for a reset, as a reset
  // loads the game from the cartridge again; the save is kept in its file
  // between the two.
  std::optional<app::GameScreen> screen;
  nds::RunResult result;
  std::uint64_t frames_shown = 0;
  std::uint32_t reset_parameter = 0;
  bool reset = false;
  for (;;) {
    nds::Console console(loaded.value(), translation);
    if (rom) console.insert_cartridge(rom.value().bytes(), replacements.patches());
    nds::UserSettings user = console.user_settings();
    user.language = ui::game_language(a.settings);
    console.set_user_settings(user);
    log::info("game", "the console's language: " + a.settings.value(ui::key::kLanguage));

    // The game's save, kept between runs (nds/save_keeper.h): one file for each
    // release, as their saves may differ. A run from a code directory has no
    // cartridge, so no save is kept for it.
    std::optional<nds::SaveKeeper> keeper;
    if (rom && !a.user_data.empty()) {
      const rom::KnownTitle* title = rom::identify_title(rom.value().header());
      a.report.game_code = title->game_code;
      keeper.emplace(console.save_memory(), a.user_data / "saves" / (std::string(title->game_code) + ".sav"));
      if (Status status = keeper->load(); status) {
        log::info("game", "the save is kept in " + app::utf8(keeper->path()));
      } else {
        log::warning("game", status.error().message + "; nothing of this run will be saved");
        complain(a.window, status.error().message + ".\n\nThe game starts without it, and nothing of this run "
                           "will be saved. The file is left as it is.");
      }
    } else {
      log::info("game", "no save is kept for this run");
    }
    if (auto status = console.direct_boot(); !status) {
      complain(a.window, status.error().message);
      played.status = 1;
      return played;
    }
    if (reset) {
      // What the game left for itself before the reset.
      console.bus().main_write(nds::Console::kResetParameter, 4, reset_parameter);
      log::info("game", "started again, as the game asked for a reset");
    }

    if (!screen) {
      screen.emplace(a, console, can_go_back);
      std::string error;
      if (!screen->open(error)) {
        complain(a.window, error);
        screen.reset();  // Before the console it holds.
        played.status = 1;
        return played;
      }
      if (rom) screen->set_music(replacement_music(rom.value(), replacements, a.user_data));
      log::info("game", "started");
    } else {
      screen->attach(console);
    }
    {
      // A crash or a hang from here on names where the game's code was.
      platform::set_crash_guest_address(&console.machine().last_entered());
      app::HangWatch hang_watch(console.machine().last_entered(), std::chrono::seconds(10));
      const std::filesystem::path not_native = not_native_path();
      std::uint64_t frames_to_report = kNotNativeEvery;
      // --state-hash: a line for each frame, as it ends.
      std::unique_ptr<std::FILE, int (*)(std::FILE*)> state_hash(
          a.options.state_hash.empty() ? nullptr : std::fopen(a.options.state_hash.string().c_str(), "a"), &std::fclose);
      const auto write_state_hash = [&state_hash, &console] {
        if (state_hash)
          std::fprintf(state_hash.get(), "%" PRIu64 " %016" PRIx64 "\n", console.display().statistics().frames,
                       console.state_hash());
      };
      console.on_frame = [&screen, &hang_watch, &keeper, &console, &not_native, &frames_to_report, &write_state_hash] {
        bd::frame_log::Scope frame_log_scope(bd::frame_log::kHost);
        hang_watch.pause();
        if (keeper)
          if (Status status = keeper->frame(); !status) log::warning("game", status.error().message);
        if (--frames_to_report == 0) {
          frames_to_report = kNotNativeEvery;
          write_not_native(console, not_native);
        }
        write_state_hash();
        bool go_on = screen->frame();
        screen->log_frame();
        // Pause and step (launcher, Debug page; --pause-at): held here, between
        // frames, while the window is redrawn.
        if (go_on) go_on = screen->hold_if_paused();
        hang_watch.resume();
        return go_on;
      };
      // --frames counts the frames of every start.
      const std::uint64_t most_frames = a.options.frames == 0 ? 0 : a.options.frames - frames_shown;
      if (screen->pipelined()) {
        // Worker threads (docs/DEVELOPMENT.md, "The thread model"): the game
        // on a thread of its own, the main thread drawing and showing.
        console.on_frame = [&screen, &hang_watch, &keeper, &console, &not_native, &frames_to_report, &write_state_hash] {
          bd::frame_log::Scope frame_log_scope(bd::frame_log::kHost);
          hang_watch.pause();
          if (keeper)
            if (Status status = keeper->frame(); !status) log::warning("game", status.error().message);
          if (--frames_to_report == 0) {
            frames_to_report = kNotNativeEvery;
            write_not_native(console, not_native);
          }
          write_state_hash();
          const bool go_on = screen->emulation_frame();
          hang_watch.resume();
          return go_on;
        };
        screen->begin_pipelined();
        struct Run {
          nds::Console* console;
          app::GameScreen* screen;
          app::HangWatch* hang_watch;
          std::uint64_t most_frames;
          nds::RunResult result{};
        } run{&console, &*screen, &hang_watch, most_frames};
        const auto emulate = [](void* data) -> int {
          auto* r = static_cast<Run*>(data);
          platform::guard_thread();
          r->hang_watch->resume();
          r->result = r->console->run(0, r->most_frames);
          r->hang_watch->pause();
          r->screen->emulation_ended();
          return 0;
        };
        // As much stack as the main thread has (CMakeLists.txt, bd_main_stack).
        const SDL_PropertiesID props = SDL_CreateProperties();
        SDL_SetPointerProperty(props, SDL_PROP_THREAD_CREATE_ENTRY_FUNCTION_POINTER, reinterpret_cast<void*>(+emulate));
        SDL_SetStringProperty(props, SDL_PROP_THREAD_CREATE_NAME_STRING, "emulation");
        SDL_SetPointerProperty(props, SDL_PROP_THREAD_CREATE_USERDATA_POINTER, &run);
        SDL_SetNumberProperty(props, SDL_PROP_THREAD_CREATE_STACKSIZE_NUMBER, 16 * 1024 * 1024);
        SDL_Thread* thread = SDL_CreateThreadWithProperties(props);
        SDL_DestroyProperties(props);
        if (thread == nullptr) {
          log::error("game", std::string("the game's thread cannot be started: ") + SDL_GetError());
          played.status = 1;
          console.on_frame = nullptr;
          platform::set_crash_guest_address(nullptr);
          return played;
        }
        screen->run_pipelined();
        SDL_WaitThread(thread, nullptr);
        result = run.result;
      } else {
        hang_watch.resume();
        result = console.run(0, most_frames);
        hang_watch.pause();
      }
      console.on_frame = nullptr;
      platform::set_crash_guest_address(nullptr);
      write_not_native(console, not_native);
      if (!not_native.empty() && console.machine().has_translations())
        log::info("game", "the places not run natively are listed in " + app::utf8(not_native));
    }
    if (keeper) {
      if (Status status = keeper->flush(); !status) {
        log::warning("game", status.error().message);
        complain(a.window, "The game's save could not be written: " + status.error().message);
      }
      log::writef(log::Level::Info, "game", "the save file was written %" PRIu64 " times", keeper->writes());
    }
    const std::uint64_t frames = console.display().statistics().frames;
    frames_shown += frames;
    const runtime::Statistics& stats = console.machine().statistics();
    log::writef(log::Level::Info, "game",
                "ended after %" PRIu64 " frames: %" PRIu64 " instructions interpreted, %zu places interpreted, %" PRIu64
                " interrupts taken, %" PRIu64 " sleeps",
                frames, stats.interpreted_instructions, stats.interpreter_entries.size(), stats.interrupts_taken,
                console.sleeps());
    // Where the time went: translated code, the interpreter behind it, and the
    // places the interpreter was entered most (gaps in the translation).
    log::writef(log::Level::Info, "game",
                "%" PRIu64 " instructions run by translated code; from the interpreter %" PRIu64
                " calls and %" PRIu64 " jumps back into it; %" PRIu64 " overlay translations checked, %" PRIu64
                " rejected",
                stats.translated_instructions, stats.native_calls_from_interpreter, stats.native_jumps_from_interpreter,
                stats.translations_checked, stats.translations_rejected);
    {
      std::vector<std::pair<std::uint64_t, std::uint32_t>> entries;
      for (const auto& [address, count] : stats.interpreter_entries) entries.emplace_back(count, address);
      const std::size_t shown = std::min<std::size_t>(entries.size(), 10);
      std::partial_sort(entries.begin(), entries.begin() + static_cast<std::ptrdiff_t>(shown), entries.end(),
                        std::greater<>());
      for (std::size_t i = 0; i < shown; ++i)
        log::writef(log::Level::Info, "game", "interpreter entered at 0x%08" PRIX32 " %" PRIu64 " times",
                    entries[i].second, entries[i].first);
    }
    if (stats.nesting_dropped != 0)
      log::writef(log::Level::Info, "game",
                  "call sites that were never returned to were let go of %" PRIu64 " times (%u deep each time)",
                  stats.nesting_dropped, runtime::Machine::kDeepestNesting);
    for (const auto& [what, count] : console.polygon_renderer().notes())
      log::writef(log::Level::Info, "game", "asked of the 3D hardware and not done: %s (%" PRIu64 " frames)", what.c_str(),
                  count);
    for (const auto& [what, count] : console.second_processor().not_carried_out())
      log::writef(log::Level::Info, "game", "asked of the second processor and not done: %s (%" PRIu64 " times)",
                  what.c_str(), count);
    {
      const nds::SoundDriver& sound = console.sound_driver();
      for (std::uint32_t n = 0; n < nds::SoundDriver::kCommands; ++n)
        if (sound.statistics().commands[n] != 0)
          log::writef(log::Level::Debug, "sound", "\"%s\": %" PRIu64 " times", nds::SoundDriver::command_name(n),
                      sound.statistics().commands[n]);
      for (const auto& [what, count] : sound.sequences().notes())
        log::writef(log::Level::Info, "sound", "the sequence player: %s (%" PRIu64 " times)", what.c_str(), count);
      for (const auto& [what, count] : sound.not_carried_out())
        log::writef(log::Level::Info, "sound", "asked of the sound program and not done: %s (%" PRIu64 " times)",
                    what.c_str(), count);
    }
    for (const auto& [number, count] : console.software_interrupts())
      log::writef(log::Level::Debug, "game", "BIOS call 0x%02" PRIX32 ": %" PRIu64 " times", number, count);
    reset = result.reason == nds::StopReason::Reset;
    if (reset) reset_parameter = console.bus().main_read(nds::Console::kResetParameter, 4);
    screen->detach();
    if (!reset || (a.options.frames != 0 && frames_shown >= a.options.frames)) break;
  }
  std::printf("%" PRIu64 " frames shown\n", frames_shown);
  played.end = screen->end() == app::GameEnd::Running ? app::GameEnd::Quit : screen->end();
  switch (result.reason) {
    case nds::StopReason::Unhandled: {
      char where[16];
      std::snprintf(where, sizeof where, "0x%08" PRIX32, result.address);
      complain(a.window, std::string("The game stopped at ") + where + ": it needed something Bright Dawn "
                             "does not do yet.\n\n" + result.detail);
      played.status = 2;
      if (can_go_back) played.end = app::GameEnd::ToLauncher;
      break;
    }
    case nds::StopReason::Returned:
      complain(a.window, "The game's program ended.");
      played.status = 2;
      if (can_go_back) played.end = app::GameEnd::ToLauncher;
      break;
    case nds::StopReason::FrameLimit: log::info("game", "the frames asked for were run"); break;
    case nds::StopReason::Asked: break;
    case nds::StopReason::Reset: break;  // Not left with: started anew.
    case nds::StopReason::InstructionLimit: log::info("game", "the instructions asked for were run"); break;
  }
  if (!a.options.capture.empty() && !screen->captured()) played.status = 1;
  return played;
}

int run(CommandLine& cl, int argc, char** argv) {
  App a{platform::Settings(ui::game_setting_definitions())};
  a.options = cl.options;
  a.translation = kTranslation;
  a.translated_build = kHasTranslation;

  std::string data_problem;
  if (Result<std::filesystem::path> data = platform::user_data_dir(); data) a.user_data = data.value();
  else data_problem = data.error().message;
  std::vector<std::string> settings_problems;
  if (!cl.no_settings && !a.user_data.empty()) {
    a.settings_path = ui::settings_file(a.user_data);
    Result<std::vector<std::string>> loaded = a.settings.load(a.settings_path);
    if (loaded) settings_problems = loaded.value();
    else settings_problems.push_back(loaded.error().message);
  }
  for (const auto& [key, value] : cl.overrides) {
    if (Status s = a.settings.set_for_run(key, value); !s) {
      complain(nullptr, s.error().message + "\n\n" + kUsage);
      return 1;
    }
  }
  start_log(a, cl, argc, argv, settings_problems, data_problem);

  SDL_SetAppMetadata("Bright Dawn", BD_VERSION, nullptr);
  if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD)) {
    complain(nullptr, std::string("Cannot start SDL: ") + SDL_GetError());
    return 1;
  }
  int status = 0;
  {
    const gfx::Point size = cl.have_source ? gfx::window_size(static_cast<int>(a.settings.number(ui::key::kScale)),
                                                             ui::layout_options(a.settings))
                                           : gfx::Point{gfx::kScreenWidth * 4, gfx::kScreenHeight * 4};
    if (!open_window(a, size, a.settings.choice(ui::key::kRenderer) == "vulkan")) {
      complain(nullptr, std::string("Cannot open a window: ") + SDL_GetError());
      SDL_Quit();
      return 1;
    }
    SDL_SetWindowMinimumSize(a.window, gfx::kScreenWidth / 2, gfx::kScreenHeight / 2);
    log_system(a.renderer);
    a.report.version = BD_VERSION;
    a.report.os = SDL_GetPlatform();
    if (const char* name = SDL_GetRendererName(a.renderer); name != nullptr) a.report.renderer = name;
    std::string error;
    if (!a.gui.init(a.window, a.renderer, error)) {
      complain(a.window, error);
      status = 1;
    } else {
      std::filesystem::path source = cl.have_source ? cl.options.source : std::filesystem::path();
      const bool from_launcher = !cl.have_source;
      if (from_launcher) size_for_launcher(a.window);
      for (;;) {
        if (source.empty()) {
          app::LauncherChoice choice;
          {
            app::Launcher launcher(a);
            choice = launcher.run();
          }
          if (choice.kind == app::LauncherChoice::Quit) break;
          source = choice.rom;
          SDL_SetWindowResizable(a.window, true);
        }
        const Played played = play(a, source, from_launcher);
        status = played.status;
        if (played.end != app::GameEnd::ToLauncher) break;
        source.clear();
        status = 0;
        size_for_launcher(a.window);
      }
    }
  }
  // The program's screens go before the renderer they draw with.
  a.gui.shutdown();
  SDL_DestroyRenderer(a.renderer);
  if (a.gpu != nullptr) SDL_DestroyGPUDevice(a.gpu);
  SDL_DestroyWindow(a.window);
  SDL_Quit();
  log::writef(log::Level::Info, "start", "the end, with status %d", status);
  log::close_file();
  return status;
}

// The game builder's first step: the ROM checked and its program code
// written out, for the translator. Reports on the standard streams only.
int extract_code(const char* rom_path, const char* folder) {
  Result<rom::Rom> rom = rom::Rom::open(app::from_utf8(rom_path));
  if (!rom) {
    std::fprintf(stderr, "error: %s\n", rom.error().message.c_str());
    return 1;
  }
  if (Status status = rom::require_dark_dawn(rom.value().header()); !status) {
    std::fprintf(stderr, "error: %s\n", status.error().message.c_str());
    return 1;
  }
  const rom::KnownTitle* title = rom::identify_title(rom.value().header());
  std::printf("Golden Sun: Dark Dawn (%s, %.*s)\n", rom::to_string(title->region),
              static_cast<int>(title->game_code.size()), title->game_code.data());
  Result<std::size_t> written = rom::write_program_code(rom.value(), app::from_utf8(folder));
  Result<std::size_t> bios = written ? nds::add_bios_code(app::from_utf8(folder)) : written;
  if (!written || !bios) {
    std::fprintf(stderr, "error: %s\n", (written ? bios : written).error().message.c_str());
    return 1;
  }
  std::printf("Wrote %zu file(s) to %s\n", written.value() + bios.value(), folder);
  return 0;
}

}  // namespace

int main(int argc, char** argv) {
  CommandLine cl;
  app::Options& options = cl.options;
  for (int i = 1; i < argc; ++i) {
    const std::string arg = argv[i];
    long long number = 0;
    const bool has_value = i + 1 < argc;
    if (arg == "--version") {
      std::printf("bright-dawn %s\n", BD_VERSION);
      return 0;
    } else if (arg == "--help" || arg == "-h") {
      std::printf("%s", kUsage);
      return 0;
    } else if (arg == "--extract-code") {
      if (i + 2 >= argc) {
        std::fprintf(stderr, "error: --extract-code needs a ROM and a folder\n");
        return 1;
      }
      return extract_code(argv[i + 1], argv[i + 2]);
    } else if (arg == "--video-drivers") {
      for (int d = 0; d < SDL_GetNumVideoDrivers(); ++d) std::printf("%s\n", SDL_GetVideoDriver(d));
      return 0;
    } else if (arg == "--scale" && has_value && parse_number(argv[i + 1], 1, 8, number)) {
      cl.overrides.emplace_back(ui::key::kScale, argv[++i]);
    } else if (arg == "--gap" && has_value && parse_number(argv[i + 1], 0, 96, number)) {
      cl.overrides.emplace_back(ui::key::kGap, argv[++i]);
    } else if (arg == "--screen-filter" && has_value) {
      cl.overrides.emplace_back(ui::key::kScreenFilter, argv[++i]);
    } else if (arg == "--renderer" && has_value) {
      cl.overrides.emplace_back(ui::key::kRenderer, argv[++i]);
    } else if (arg == "--frame-log") {
      cl.overrides.emplace_back(ui::key::kFrameLog, "on");
    } else if (arg == "--frame-log-sync") {
      cl.overrides.emplace_back(ui::key::kFrameLog, "on");
      cl.overrides.emplace_back(ui::key::kFrameLogSync, "on");
    } else if (arg == "--processor-2d") {
      cl.overrides.emplace_back(ui::key::kProcessor2D, "on");
    } else if (arg == "--mute") {
      cl.overrides.emplace_back(ui::key::kSound, "off");
    } else if (arg == "--language" && has_value) {
      cl.overrides.emplace_back(ui::key::kLanguage, argv[++i]);
    } else if (arg == "--3d" && has_value) {
      cl.overrides.emplace_back(ui::key::k3DDrawing, argv[++i]);
    } else if (arg == "--3d-resolution" && has_value) {
      cl.overrides.emplace_back(ui::key::k3DResolution, argv[++i]);
    } else if (arg == "--anti-aliasing" && has_value) {
      cl.overrides.emplace_back(ui::key::kAntiAliasing, argv[++i]);
    } else if (arg == "--edge-marking" && has_value) {
      cl.overrides.emplace_back(ui::key::kEdgeMarking, argv[++i]);
    } else if (arg == "--threads" && has_value) {
      cl.overrides.emplace_back(ui::key::kWorkerThreads, argv[++i]);
    } else if (arg == "--frame-rate" && has_value) {
      cl.overrides.emplace_back(ui::key::kFrameRate, argv[++i]);
    } else if (arg == "--widescreen") {
      // An aspect after it is taken (it is never a ROM's path); else 16:9.
      const std::string next = has_value ? argv[i + 1] : "";
      if (next == "16:9" || next == "16:10" || next == "off") {
        cl.overrides.emplace_back(ui::key::kWidescreen, next);
        ++i;
      } else {
        cl.overrides.emplace_back(ui::key::kWidescreen, "16:9");
      }
    } else if (arg == "--textures" && has_value) {
      cl.overrides.emplace_back(ui::key::kTextures, argv[++i]);
    } else if (arg == "--sound-quality" && has_value) {
      cl.overrides.emplace_back(ui::key::kSoundQuality, argv[++i]);
    } else if (arg == "--interpolation" && has_value) {
      cl.overrides.emplace_back(ui::key::kInterpolation, argv[++i]);
    } else if (arg == "--dump-assets" && has_value) {
      cl.overrides.emplace_back(ui::key::kDumpAssets, argv[++i]);
    } else if (arg == "--mods") {
      cl.overrides.emplace_back(ui::key::kMods, "on");
    } else if (arg == "--no-mods") {
      cl.overrides.emplace_back(ui::key::kMods, "off");
    } else if (arg == "--no-music-pack") {
      cl.overrides.emplace_back(ui::key::kReplaceMusic, "off");
    } else if (arg == "--log-level" && has_value) {
      cl.overrides.emplace_back(ui::key::kLogLevel, argv[++i]);
    } else if (arg == "--frames" && has_value && parse_number(argv[i + 1], 1, 1LL << 40, number)) {
      options.frames = static_cast<std::uint64_t>(number);
      ++i;
    } else if (arg == "--hold" && has_value) {
      const auto press = input::parse_scripted_press(argv[i + 1]);
      if (!press) {
        complain(nullptr, std::string("Not a button and frames: ") + argv[i + 1] + "\n\n" + kUsage);
        return 1;
      }
      options.script.push_back(*press);
      ++i;
    } else if ((arg == "--touch" || arg == "--touch-wide") && has_value) {
      const auto touch = arg == "--touch" ? input::parse_scripted_touch(argv[i + 1])
                                          : input::parse_scripted_wide_touch(argv[i + 1]);
      if (!touch) {
        complain(nullptr, std::string("Not a point and frames: ") + argv[i + 1] + "\n\n" + kUsage);
        return 1;
      }
      options.touches.push_back(*touch);
      ++i;
    } else if (arg == "--stick" && has_value) {
      const auto stick = input::parse_scripted_stick(argv[i + 1]);
      if (!stick) {
        complain(nullptr, std::string("Not a stick position and frames: ") + argv[i + 1] + "\n\n" + kUsage);
        return 1;
      }
      options.sticks.push_back(*stick);
      ++i;
    } else if (arg == "--capture-from" && has_value && parse_number(argv[i + 1], 1, 1LL << 40, number)) {
      options.capture_from = static_cast<std::uint64_t>(number);
      ++i;
    } else if (arg == "--capture-every" && has_value && parse_number(argv[i + 1], 1, 1LL << 40, number)) {
      options.capture_every = static_cast<std::uint64_t>(number);
      ++i;
    } else if (arg == "--music-pack-url" && has_value) {
      options.music_pack_url = argv[++i];
    } else if (arg == "--state-hash" && has_value) {
      options.state_hash = argv[++i];
    } else if (arg == "--record-sound" && has_value) {
      options.record_sound = argv[++i];
    } else if (arg == "--capture" && has_value) {
      options.capture = argv[++i];
    } else if (arg == "--pause-at" && has_value && parse_number(argv[i + 1], 1, 1LL << 40, number)) {
      options.pause_at = static_cast<std::uint64_t>(number);
      ++i;
    } else if (arg == "--step-count" && has_value && parse_number(argv[i + 1], 1, 1LL << 40, number)) {
      options.step_count = static_cast<std::uint64_t>(number);
      ++i;
    } else if (arg == "--perf-report" && has_value) {
      options.perf_report = app::from_utf8(argv[++i]);
    } else if (arg == "--check-2d") {
      options.check_2d = true;
    } else if (arg == "--dump-3d" && has_value) {
      options.dump_3d = app::from_utf8(argv[++i]);
    } else if (arg == "--side-by-side") {
      cl.overrides.emplace_back(ui::key::kArrangement, "side_by_side");
    } else if (arg == "--bottom-only") {
      cl.overrides.emplace_back(ui::key::kArrangement, "bottom_only");
    } else if (arg == "--touch-screen-first") {
      cl.overrides.emplace_back(ui::key::kTouchScreenFirst, "on");
    } else if (arg == "--fit") {
      cl.overrides.emplace_back(ui::key::kScaling, "fill");
    } else if (arg == "--fullscreen") {
      cl.overrides.emplace_back(ui::key::kFullscreen, "on");
    } else if (arg == "--no-vsync") {
      cl.overrides.emplace_back(ui::key::kVsync, "off");
    } else if (arg == "--no-settings") {
      cl.no_settings = true;
    } else if (arg == "--log-to-stderr") {
      cl.log_to_stderr = true;
    } else if (arg == "--interpret-only") {
      options.interpret_only = true;
    } else if (arg == "--unthrottled") {
      options.unthrottled = true;
    } else if (!arg.empty() && arg[0] != '-' && !cl.have_source) {
      // Command-line arguments arrive as UTF-8 (SDL_main sees to that on
      // Windows).
      options.source = app::from_utf8(argv[i]);
      cl.have_source = true;
    } else {
      complain(nullptr, "Not understood: " + arg + "\n\n" + kUsage);
      return 1;
    }
  }
  if (!options.dump_3d.empty() && options.frames == 0) {
    complain(nullptr, "--dump-3d needs --frames: it writes the last of them.");
    return 1;
  }
  if (!options.capture.empty() && options.frames == 0) {
    complain(nullptr, "--capture needs --frames: it writes the last of them.");
    return 1;
  }
  if (options.frames != 0 && !cl.have_source) {
    complain(nullptr, "--frames needs a ROM: it is for playing one at once.");
    return 1;
  }
  return run(cl, argc, argv);
}
