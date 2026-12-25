// The launcher: what the window program shows when it is started without a
// ROM, so that a player never needs the command line.
//
// Until the game has been built for this version of Bright Dawn, it is the
// setup instead: one page, in the program's own look (nothing of the game is
// shown before the game is built), on which the player chooses their ROM and
// builds the game, and only then goes on to the launcher. The launcher is
// dressed in the game's own settings menu, read from that ROM: its wooden
// board, strips of parchment, title ribbon and message bar, the travel
// journal's parchment, and the game's font (app/menu_skin.h), on every page.
// Its window is 4 by 3, as those pictures are, and is not resized.
//
// The launcher's pages, listed down the board's left side on each of them:
//   Play      the first page: the save (whose game, how far, how long
//             played) and the ROM on strips of parchment, and the Play
//             button; Escape, or a click on the message bar, opens the
//             settings; when a newer version is out, a popup says so, once
//             a start (ui::UpdateOffer);
//   Build     choose the ROM (remembered), and build the game library from
//             it, its code translated to C++ and compiled for this computer,
//             following the builder as it goes; what it needs and the
//             computer lacks is fetched for the build and removed after it;
//             and download the music pack (as on the setup's page too);
//   Settings  the settings book;
//   Mods      the mods in the mods folder (docs/MODS.md): all of them on or
//             off, each on or off, and the folder;
//   Updates   whether a newer Bright Dawn is out on GitHub (asked when the
//             launcher starts, unless switched off), and its page; when
//             one is, the first page's message bar says so;
//   Log       where this run's log is.
#pragma once

#include <deque>
#include <filesystem>
#include <initializer_list>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>

#include "app/app.h"
#include "app/build_tools.h"
#include "app/child_process.h"
#include "app/fetch.h"
#include "app/menu_skin.h"
#include "app/menu_widgets.h"
#include "app/music_download.h"
#include "app/settings_book.h"
#include "app/update_check.h"
#include "mods/mod.h"
#include "rom/rom.h"
#include "ui/build_progress.h"
#include "ui/save_summary.h"

namespace bd::app {

struct LauncherChoice {
  enum Kind { Quit, Play } kind = Quit;
  std::filesystem::path rom;
};

class Launcher {
 public:
  explicit Launcher(App& app);
  ~Launcher();
  // Shows the launcher until the player chooses.
  LauncherChoice run();
  // Starts the music pack's download into the music folder, if it has a
  // link and none is running; the log says why it could not start.
  void start_music_download();

 private:
  enum class Page { Play, Build, Settings, Mods, Updates, Log, Debug };
  struct RomCheck {
    bool ok = false;
    std::string text;  // What it is, or what is wrong with it.
  };
  enum class BuiltState { None, Ready, OtherVersion, Broken };

  // Between frames only: the game's menus, read from the ROM, change.
  void choose_rom(const std::filesystem::path& path);
  // The game's menus from the ROM, now open, for the launcher's look.
  void read_menu_art(const rom::Rom& rom);
  // In the game's look when its menus could be read from the ROM, and the
  // setup is done; null for ImGui's own.
  const menu::Look* look() const {
    return !setup_ && skin_.ready() && app_.gui.has_game_font() ? &look_ : nullptr;
  }
  // What the save of the game in the ROM holds, if there is one.
  void read_save(std::string_view game_code);
  // Whether the setup has to be gone through first: the game is not built
  // for this version (the build of the developers' own, with the game linked
  // in, needs none).
  bool needs_setup() const;
  void check_tools();
  void check_built_game();
  bool building() const { return fetch_ != nullptr || build_ != nullptr; }
  void begin_build_output();
  void add_output(std::string_view text);
  void start_build();
  void start_builder(const std::vector<std::string>& python);
  void stop_build();
  void finish_build(bool ok, const std::string& result);
  void poll_build();
  void play(LauncherChoice& choice);

  void draw(LauncherChoice& choice, bool& done);
  void draw_setup();
  // In the game's look, as its settings menu: the title on its ribbon, the
  // page on the wooden board, and the message bar below it.
  void draw_dressed(LauncherChoice& choice, bool& done);
  // The first page: the save and the ROM, on strips of parchment as the
  // settings' lines are, and the Play button.
  void draw_play_board(LauncherChoice& choice, bool& done);
  // The popup about a newer version (ui::UpdateOffer: once a start), and
  // the player's answer: its page, later, or skip this version.
  void draw_update_popup();
  // Play was pressed while the music pack is downloaded, which playing
  // stops: a popup says so, and the player goes on or waits.
  void draw_play_popup(LauncherChoice& choice, bool& done);
  // A popup in the middle of the window, in either look; as
  // ImGui::BeginPopupModal, ended by ImGui::EndPopup when true.
  bool begin_popup(const char* name);
  void draw_pages_dressed(LauncherChoice& choice, bool& done);
  // The first page in the program's own look.
  void draw_start(LauncherChoice& choice, bool& done);
  // A page on parchment, filling what is left of the current window.
  void begin_paper(const char* id);
  void end_paper();
  void draw_rom_chooser();
  bool play_button(LauncherChoice& choice, bool& done, ImVec2 size);
  // The save, in a line or two.
  std::string save_text() const;
  void draw_build();
  bool can_build() const;
  // The build's button (or Stop, and how far it is), and its result.
  void draw_build_controls();
  // Everything the build printed, in what is left of the page.
  void draw_build_output();
  // The music pack: its button (or Stop, and how far it is), its result,
  // and what is in the music folder now.
  void draw_music_pack();
  // How far the download running is, and how the last one ended.
  void draw_music_progress() const;
  void draw_music_result() const;
  // The link the music pack is downloaded from: --music-pack-url, or the
  // pack's own (ui/music_download.h); empty if there is none yet.
  std::string music_pack_link() const;
  void draw_log();
  // The page `page` is gone to: what it shows is looked up again.
  void go_to(Page page);
  void draw_mods();
  // The check for a newer version, and its result.
  void draw_updates();
  // Whether the check found a newer version.
  bool update_found() const;
  // Where a click on the first page's message bar goes.
  Page bar_page() const { return update_found() ? Page::Updates : Page::Settings; }
  // Tools to find out what is slow or wrong: the frame log.
  void draw_debug();
  // On and off, at the cursor, in the game's look: true when the other than
  // `on` was clicked.
  bool switch_buttons(bool on, const char* hint);
  // A setting that is on or off, in either look; its buttons lined up with
  // those of the page's other switches, `columns`.
  void draw_toggle(std::string_view key, std::initializer_list<std::string_view> columns);
  // A choice of the Debug page, as draw_toggle() draws a switch: a button
  // for each value.
  void draw_choice(std::string_view key, std::initializer_list<std::string_view> columns);

  // Pieces of the pages, in either look.
  void heading(const char* text) const;
  void note(const std::string& text) const;
  void coloured(bool good, const std::string& text) const;
  ImVec4 colour(bool good) const;
  bool button(const char* label, ImVec2 size = ImVec2(0, 0)) const;
  bool small_button(const char* label) const;
  // What the item just drawn does, for the message bar when it is hovered.
  void explain(const char* text);
  // The message bar's text when nothing is hovered.
  std::string standing_hint() const;

  App& app_;
  Page page_ = Page::Play;
  bool setup_ = false;  // The setup is shown instead of the launcher.
  MenuSkin skin_;
  menu::Look look_;
  bool skin_changed_ = false;  // The game font is to change before the next frame.
  std::string hint_;           // For the message bar, this frame.
  bool update_popup_ = false;  // The popup about a newer version is open.
  bool play_asked_ = false;    // Play was pressed during the music pack's download: its popup is to open,
  bool play_popup_ = false;    // and is open.
  bool play_shown_ = false;    // The first page was shown last frame too.
  SettingsBook book_;
  std::filesystem::path rom_;
  // Typed by the player during a frame: chosen before the next.
  std::optional<std::filesystem::path> rom_asked_;
  RomCheck rom_check_;
  std::optional<ui::SaveSummary> save_;
  bool font_dressed_ = false;  // The game's font is the program's now.
  std::string rom_typed_;
  // The file dialog answers from another thread.
  struct DialogAnswer {
    std::mutex mutex;
    std::optional<std::string> path;
    std::string error;
    bool open = false;
  };
  std::shared_ptr<DialogAnswer> dialog_ = std::make_shared<DialogAnswer>();

  std::filesystem::path library_;  // Where the game library is kept.
  std::filesystem::path program_;  // This program, which the library is built for.
  std::optional<std::filesystem::path> builder_;
  FoundTool python_;
  bool tools_checked_ = false;
  BuiltState built_state_ = BuiltState::None;
  std::string built_detail_;

  std::unique_ptr<Fetch> fetch_;
  std::unique_ptr<ChildProcess> build_;
  ui::BuildProgress progress_;
  std::deque<std::string> output_;
  bool scroll_to_end_ = false;
  bool stopping_ = false;
  std::uint64_t stop_asked_at_ = 0;
  std::uint64_t build_started_at_ = 0;
  std::string build_result_;
  bool build_failed_ = false;

  mods::ModList mods_;  // As the Mods page last found them.

  MusicDownload music_;
  // The setup: the music pack is downloaded when the build starts (a box,
  // ticked at first), where the music folder has no music yet.
  bool music_with_build_ = true;
  std::size_t music_count_ = 0;  // The pieces of music in the music folder, as last counted,
  std::uint64_t music_counted_at_ = 0;  // when (SDL's ticks),
  MusicDownload::State music_counted_state_ = MusicDownload::State::Idle;  // and the download's state then.
};

}  // namespace bd::app
