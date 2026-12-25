// The launcher (app/launcher.h) used as a player uses it: clicks and keys
// come from another thread, as the window's events do. In SDL's offscreen
// video driver with its software renderer, so it needs no display.
#include <SDL3/SDL.h>

#include <atomic>
#include <filesystem>
#include <functional>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "app/app.h"
#include "app/build_tools.h"
#include "app/child_process.h"
#include "app/launcher.h"
#include "core/log.h"
#include "rom_builder.h"
#include "temp_dir.h"
#include "test.h"
#include "ui/game_settings.h"

namespace {

using bd::app::LauncherChoice;

// A window with a launcher in it, for a made-up ROM, past the setup.
struct Window {
  bd::app::App app{bd::platform::Settings(bd::ui::game_setting_definitions())};
  bd_test::TempDir dir;

  Window() {
    SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "offscreen");
    if (!SDL_Init(SDL_INIT_VIDEO)) SKIP("no video");
    app.window = SDL_CreateWindow("test", 1024, 768, 0);
    app.renderer = app.window != nullptr ? SDL_CreateRenderer(app.window, "software") : nullptr;
    std::string error;
    if (app.renderer == nullptr || !app.gui.init(app.window, app.renderer, error)) SKIP("no window");
    const bd_test::Bytes image = bd_test::build_rom(bd_test::default_spec()).image;
    dir.write("game.nds", std::string(image.begin(), image.end()));
    app.user_data = dir.path() / "user";
    app.translated_build = true;
    REQUIRE(app.settings.set_for_run(bd::ui::key::kRom, bd::app::utf8(dir.path() / "game.nds")).ok());
    REQUIRE(app.settings.set_for_run(bd::ui::key::kCheckUpdates, "off").ok());
  }
  ~Window() {
    app.gui.shutdown();
    if (app.renderer != nullptr) SDL_DestroyRenderer(app.renderer);
    if (app.window != nullptr) SDL_DestroyWindow(app.window);
  }

  // Runs `launcher` while `player` acts; then the window is closed, unless
  // the player chose before.
  LauncherChoice run(bd::app::Launcher& launcher, const std::function<void(Window&)>& player) {
    std::atomic<bool> acted{false};
    std::thread acting([&] {
      frames();
      player(*this);
      SDL_Event quit{};
      quit.type = SDL_EVENT_QUIT;
      SDL_PushEvent(&quit);
      acted = true;
    });
    const LauncherChoice choice = launcher.run();
    while (!acted) SDL_PumpEvents();  // For frames().
    acting.join();
    SDL_FlushEvents(SDL_EVENT_FIRST, SDL_EVENT_LAST);
    return choice;
  }

  // Waits until the launcher has drawn a few frames more, however long it
  // takes for one: it is called as events are looked for, once or twice a
  // frame.
  static void frames() {
    for (int i = 0; i < 4; ++i) SDL_RunOnMainThread([](void*) {}, nullptr, true);
  }

  void key(SDL_Keycode key) {
    for (const bool down : {true, false}) {
      SDL_Event e{};
      e.type = down ? SDL_EVENT_KEY_DOWN : SDL_EVENT_KEY_UP;
      e.key.windowID = SDL_GetWindowID(app.window);
      e.key.key = key;
      e.key.down = down;
      SDL_PushEvent(&e);
      frames();
    }
  }
  // The Play button, in the middle of the first page.
  void click_play() {
    const float x = 620, y = 340;
    SDL_Event e{};
    e.type = SDL_EVENT_MOUSE_MOTION;
    e.motion.windowID = SDL_GetWindowID(app.window);
    e.motion.x = x;
    e.motion.y = y;
    SDL_PushEvent(&e);
    frames();
    for (const bool down : {true, false}) {
      e = {};
      e.type = down ? SDL_EVENT_MOUSE_BUTTON_DOWN : SDL_EVENT_MOUSE_BUTTON_UP;
      e.button.windowID = SDL_GetWindowID(app.window);
      e.button.button = SDL_BUTTON_LEFT;
      e.button.down = down;
      e.button.x = x;
      e.button.y = y;
      SDL_PushEvent(&e);
      frames();
    }
  }
};

// A server on this computer that takes connections and never says anything:
// a download from it goes on until it is stopped.
struct SilentServer {
  bd::app::ChildProcess process;
  std::string port;

  SilentServer() {
    const bd::app::FoundTool python = bd::app::find_python();
    if (!python.found) SKIP("there is no Python for the server");
    std::vector<std::string> args = python.command;
    args.emplace_back("-c");
    args.emplace_back(
        "import socket,time\n"
        "s=socket.socket()\n"
        "s.bind(('127.0.0.1',0))\n"
        "s.listen()\n"
        "print(s.getsockname()[1],flush=True)\n"
        "time.sleep(300)\n");
    std::string error;
    REQUIRE(process.start(args, false, error));
    const std::uint64_t until = SDL_GetTicks() + 20000;
    while (port.empty() && SDL_GetTicks() < until) {
      process.poll([&](std::string_view line) { port = std::string(line); });
      SDL_Delay(10);
    }
    REQUIRE(!port.empty());
  }
  ~SilentServer() { process.kill(); }
};

}  // namespace

// Play starts the game, but not over the head of a download of the music
// pack, which it would stop: the player is asked, and can wait or go on.
TEST(launcher_asks_before_play_stops_the_music_pack_s_download) {
  Window w;
  {
    // Nothing is downloaded: Play plays (and is where the test clicks).
    bd::app::Launcher launcher(w.app);
    CHECK(w.run(launcher, [](Window& p) { p.click_play(); }).kind == LauncherChoice::Play);
  }
  const SilentServer server;
  w.app.options.music_pack_url = "https://127.0.0.1:" + server.port + "/pack.zip";
  const auto downloading = [&] { return std::filesystem::exists(w.app.user_data / "music.download"); };
  {
    bd::app::Launcher launcher(w.app);
    launcher.start_music_download();
    REQUIRE(downloading());
    // Asked, and Escape waits: the download goes on. Asked again after it.
    REQUIRE(bd::log::open_file(w.dir.path() / "log").ok());
    bool goes_on = false;
    const LauncherChoice choice = w.run(launcher, [&](Window& p) {
      p.click_play();
      p.key(SDLK_ESCAPE);
      p.click_play();
      goes_on = downloading();
    });
    bd::log::close_file();
    CHECK(choice.kind == LauncherChoice::Quit);
    CHECK(goes_on);
    const std::string log = w.dir.read("log");
    const std::size_t asked = log.find("so the player is asked"), waits = log.find("wait for the download");
    CHECK(asked < waits && waits != std::string::npos);
    CHECK(log.find("so the player is asked", waits) != std::string::npos);
  }
  CHECK(!downloading());
  {
    // The button beside "Wait" plays, and the download is stopped.
    bd::app::Launcher launcher(w.app);
    launcher.start_music_download();
    const LauncherChoice choice = w.run(launcher, [](Window& p) {
      p.click_play();
      p.key(SDLK_RIGHT);
      p.key(SDLK_RETURN);
    });
    CHECK(choice.kind == LauncherChoice::Play);
  }
  CHECK(!downloading());
}
