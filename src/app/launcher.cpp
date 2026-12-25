#include "app/launcher.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <cinttypes>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <utility>

#include "core/log.h"
#include "core/version.h"
#include "debug/asset_dump.h"
#include "game_library_host.h"
#include "imgui.h"
#include "platform/paths.h"
#include "rom/game_id.h"
#include "rom/rom.h"
#include "ui/game_settings.h"
#include "ui/music_download.h"
#include "ui/update_check.h"

namespace bd::app {
namespace {

constexpr std::size_t kMostOutputLines = 5000;

// Good and bad news: on the program's dark pages, and on parchment.
const ImVec4 kGood(0.55f, 0.82f, 0.45f, 1.0f);
const ImVec4 kBad(0.93f, 0.45f, 0.38f, 1.0f);
const ImVec4 kGoodOnPaper(0.12f, 0.40f, 0.08f, 1.0f);
const ImVec4 kBadOnPaper(0.66f, 0.12f, 0.06f, 1.0f);

constexpr ImGuiWindowFlags kWholeWindow = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                                          ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBringToFrontOnFocus;

}  // namespace

Launcher::Launcher(App& app) : app_(app) {
  look_ = menu::Look{&skin_, app_.renderer, &app_.gui};
  book_.set_music_folder(music_folder(app_.user_data));
  if (!app_.user_data.empty()) library_ = game_library_path(app_.user_data);
  if (Result<std::filesystem::path> self = platform::executable_path(); self) program_ = self.value();
  const std::string remembered = app_.settings.value(ui::key::kRom);
  if (!remembered.empty()) choose_rom(from_utf8(remembered));
  builder_ = find_builder();
  check_built_game();
  setup_ = needs_setup();
  // Without a ROM there is nothing to play: the page where it is chosen.
  if (!setup_ && !rom_check_.ok) page_ = Page::Build;
  // A newer version: asked of GitHub once a start, when the launcher first
  // shows, for a release only (a build from the source tree is no release
  // to compare). curl asks in a process of its own: the launcher does not
  // wait for it, and without a network the check fails with a line in the
  // log only.
  if (app_.update.state() == UpdateCheck::State::Idle && app_.settings.toggle(ui::key::kCheckUpdates) &&
      ui::parse_release_version(BD_VERSION))
    app_.update.start();
  if (setup_) {
    log::info("launcher", built_state_ == BuiltState::None ? "the setup: the game is not built yet"
                                                           : "the setup: the game built before cannot be used");
    check_tools();
  }
}

bool Launcher::needs_setup() const { return !app_.translated_build && built_state_ != BuiltState::Ready; }

Launcher::~Launcher() {
  fetch_.reset();
  if (build_ == nullptr || !build_->running()) return;
  // The window is closing during a build: the builder is asked to stop, and
  // made to if it does not.
  log::info("builder", "stopping the build: the program is closing");
  build_->close_input();
  for (int i = 0; i < 1500 && build_->running(); ++i) {
    build_->poll([](std::string_view) {});
    SDL_Delay(10);
  }
  if (build_->running()) build_->kill();
}

void Launcher::choose_rom(const std::filesystem::path& path) {
  rom_ = path;
  rom_check_ = {};
  save_.reset();
  rom_typed_ = utf8(path);
  Result<rom::Rom> rom = rom::Rom::open(path);
  if (!rom) {
    rom_check_.text = rom.error().message;
  } else if (Status status = rom::require_dark_dawn(rom.value().header()); !status) {
    rom_check_.text = status.error().message;
  } else {
    const rom::KnownTitle* title = rom::identify_title(rom.value().header());
    rom_check_.ok = true;
    app_.report.game_code = title->game_code;
    read_save(title->game_code);
    rom_check_.text = std::string("Golden Sun: Dark Dawn (") + rom::to_string(title->region) + ", " +
                      std::string(title->game_code) + ")";
  }
  if (rom_check_.ok) read_menu_art(rom.value());
  log::writef(rom_check_.ok ? log::Level::Info : log::Level::Warning, "launcher", "ROM %s: %s", utf8(path).c_str(),
              rom_check_.text.c_str());
  if (rom_check_.ok && app_.settings.value(ui::key::kRom) != utf8(path)) app_.set_setting(ui::key::kRom, utf8(path));
}

void Launcher::read_save(std::string_view game_code) {
  save_.reset();
  if (app_.user_data.empty()) return;
  // Where the game's save is kept between runs (as main.cpp keeps it).
  const std::filesystem::path file = app_.user_data / "saves" / (std::string(game_code) + ".sav");
  std::ifstream in(file, std::ios::binary);
  if (!in) return;
  const std::vector<std::uint8_t> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  save_ = ui::read_save_summary(bytes);
  log::info("launcher", save_ ? "the save: " + save_->name + ", level " + std::to_string(save_->level) + ", " +
                                    ui::play_time(save_->frames_played) + " played"
                              : "the save file holds no saved game yet");
}

void Launcher::read_menu_art(const rom::Rom& rom) {
  skin_.read(rom);
  skin_changed_ = true;
}

void Launcher::check_tools() {
  python_ = find_python();
  builder_ = find_builder();
  tools_checked_ = true;
  log::info("builder", "builder files: " + (builder_ ? utf8(*builder_) : std::string("not found")));
  log::info("builder", python_.found ? "Python " + python_.version + " (" + python_.command[0] + ")" : python_.problem);
}

void Launcher::check_built_game() {
  built_state_ = BuiltState::None;
  built_detail_.clear();
  if (app_.translated_build || library_.empty()) return;
  std::error_code ec;
  if (!std::filesystem::is_regular_file(library_, ec)) return;
  // Loaded to be checked, and let go again: it is loaded for good when the
  // game is played, and must not be held while the builder replaces it.
  runtime::GameLibrary library;
  if (library.open(library_, BD_VERSION)) {
    built_state_ = BuiltState::Ready;
    built_detail_ = std::string("built for ") + library.built_for();
  } else {
    built_detail_ = library.error();
    built_state_ = built_detail_.find("was built for") != std::string::npos ? BuiltState::OtherVersion
                                                                          : BuiltState::Broken;
  }
  log::info("launcher", "game library " + utf8(library_) + ": " +
                            (built_state_ == BuiltState::Ready ? "ready, " : "not usable: ") + built_detail_);
}

void Launcher::begin_build_output() {
  output_.clear();
  progress_ = ui::BuildProgress();
  build_result_.clear();
  build_failed_ = false;
  stopping_ = false;
  build_started_at_ = SDL_GetTicks();
}

void Launcher::add_output(std::string_view text) {
  output_.emplace_back(text);
  if (output_.size() > kMostOutputLines) output_.pop_front();
  scroll_to_end_ = true;
}

void Launcher::start_build() {
  if (building()) return;
  begin_build_output();
  if (setup_ && music_with_build_ && !music_.busy() && ui::download_url(music_pack_link()) &&
      ui::music_files(music_folder(app_.user_data)) == 0) {
    add_output("Downloading the music pack too, into the music folder.");
    start_music_download();
  }
  if (python_.found) {
    start_builder(python_.command);
    return;
  }
  // No Python here: one is fetched for this build, and removed after it.
  const std::optional<Download> download = python_download();
  if (!download) {
    finish_build(false, python_.problem + ": install Python 3.10 or later");
    return;
  }
  fetch_ = std::make_unique<Fetch>();
  std::string error;
  add_output("Getting " + download->what + " for the build (" + std::to_string(download->size / (1024 * 1024)) +
             " MB), from " + download->url);
  if (!fetch_->start(*download, error)) {
    fetch_.reset();
    finish_build(false, download->what + " could not be fetched: " + error);
  }
}

void Launcher::start_builder(const std::vector<std::string>& python) {
  std::vector<std::string> args = python;
  args.push_back(utf8(*builder_ / "tools" / "gamebuilder" / "build_game.py"));
  args.push_back(utf8(rom_));
  args.push_back("--program");
  args.push_back(utf8(program_));
  args.push_back("--out");
  args.push_back(utf8(library_));
  args.push_back("--stop-on-stdin-eof");
  const long long jobs = app_.settings.number(ui::key::kBuildJobs);
  if (jobs > 0) {
    args.push_back("--jobs");
    args.push_back(std::to_string(jobs));
  }
  if (const std::string compiler = app_.settings.value(ui::key::kBuildCompiler); !compiler.empty()) {
    args.push_back("--compiler");
    args.push_back(compiler);
  }
  std::string line;
  for (const std::string& a : args) line += (line.empty() ? "" : " ") + a;
  log::info("builder", "starting: " + line);
  build_ = std::make_unique<ChildProcess>();
  std::string error;
  if (!build_->start(args, true, error)) {
    build_.reset();
    finish_build(false, "The builder could not be started: " + error);
  }
}

void Launcher::stop_build() {
  if (!building() || stopping_) return;
  log::info("builder", "stopping the build, as asked");
  stopping_ = true;
  stop_asked_at_ = SDL_GetTicks();
  if (fetch_ != nullptr) fetch_->stop();
  if (build_ != nullptr) build_->close_input();
}

void Launcher::finish_build(bool ok, const std::string& result) {
  const std::uint64_t seconds = (SDL_GetTicks() - build_started_at_) / 1000;
  char took[64];
  std::snprintf(took, sizeof took, " (%" PRIu64 " min %" PRIu64 " s)", seconds / 60, seconds % 60);
  build_failed_ = !ok;
  build_result_ = result.empty() ? std::string("The game was built") + took + "." : result;
  (build_failed_ ? log::warning : log::info)("builder", build_result_);
  build_.reset();
  // Python fetched for the build goes with it.
  fetch_.reset();
  stopping_ = false;
  check_built_game();
}

void Launcher::poll_build() {
  if (fetch_ != nullptr && build_ == nullptr) {
    fetch_->poll([&](std::string_view text) { add_output(text); });
    if (fetch_->state() == Fetch::State::Done) {
      start_builder({utf8(fetch_->program())});
    } else if (fetch_->state() == Fetch::State::Failed) {
      finish_build(false, stopping_ ? "The build was stopped." : "Python could not be fetched: " + fetch_->error());
    }
    return;
  }
  if (build_ == nullptr) return;
  build_->poll([&](std::string_view text) {
    progress_.take_line(text);
    if (text.rfind("== ", 0) == 0 || text.rfind("error: ", 0) == 0 || text.rfind("The game: ", 0) == 0)
      log::info("builder", std::string(text));
    add_output(text);
  });
  if (stopping_ && build_->running() && SDL_GetTicks() - stop_asked_at_ > 20000) {
    log::warning("builder", "the builder did not stop when asked: it is ended");
    build_->kill();
  }
  if (!build_->ended()) return;
  const bool ok = (!ChildProcess::kExitCodeKnown || build_->exit_code() == 0) && !progress_.game().empty();
  if (stopping_) {
    finish_build(false, "The build was stopped.");
  } else if (ok) {
    finish_build(true, "");
  } else {
    const std::uint64_t seconds = (SDL_GetTicks() - build_started_at_) / 1000;
    char took[64];
    std::snprintf(took, sizeof took, " (%" PRIu64 " min %" PRIu64 " s)", seconds / 60, seconds % 60);
    finish_build(false, "The build failed" + std::string(took) + ": " +
                            (progress_.error().empty() ? "exit status " + std::to_string(build_->exit_code())
                                                       : progress_.error()) +
                            ".");
  }
}

void Launcher::play(LauncherChoice& choice) {
  choice.kind = LauncherChoice::Play;
  choice.rom = rom_;
}

LauncherChoice Launcher::run() {
  LauncherChoice choice;
  SDL_SetWindowTitle(app_.window, (std::string("Bright Dawn ") + BD_VERSION).c_str());
  const bool vsync = SDL_SetRenderVSync(app_.renderer, 1);
  log::info("launcher", "shown");
  bool done = false;
  while (!done) {
    SDL_Event event;
    while (SDL_PollEvent(&event)) {
      app_.gui.process_event(event);
      if (event.type == SDL_EVENT_QUIT) {
        log::info("window", "closed");
        choice.kind = LauncherChoice::Quit;
        done = true;
      }
    }
    std::optional<std::string> chosen;
    std::string dialog_error;
    {
      std::lock_guard lock(dialog_->mutex);
      chosen.swap(dialog_->path);
      dialog_error.swap(dialog_->error);
    }
    if (chosen) choose_rom(from_utf8(*chosen));
    if (!dialog_error.empty()) log::warning("launcher", "the file dialog: " + dialog_error);
    if (rom_asked_) {
      choose_rom(*rom_asked_);
      rom_asked_.reset();
    }
    poll_build();
    app_.update.poll();
    music_.poll();
    if (done) break;
    // The game's menus, read from a ROM just chosen: their font from now on,
    // once the setup is done (the setup shows nothing of the game).
    const bool dressed = skin_.ready() && !setup_;
    if (skin_changed_ || dressed != font_dressed_) {
      skin_changed_ = false;
      font_dressed_ = dressed;
      app_.gui.set_game_font(dressed ? skin_.font() : nullptr);
    }
    app_.gui.set_game_look(look() != nullptr);
    book_.set_look(look());
    SDL_SetRenderDrawColor(app_.renderer, 0, 0, 0, 255);
    SDL_RenderClear(app_.renderer);
    if (look() != nullptr) skin_.draw_background(app_.renderer);
    app_.gui.begin_frame();
    draw(choice, done);
    app_.gui.end_frame();
    SDL_RenderPresent(app_.renderer);
    if (!vsync) SDL_Delay(15);
  }
  // The game's screens are in the program's own look.
  book_.set_look(nullptr);
  app_.gui.set_game_look(false);
  app_.gui.set_game_font(nullptr);
  skin_.release();
  return choice;
}

void Launcher::draw(LauncherChoice& choice, bool& done) {
  hint_.clear();
  if (setup_) {
    draw_setup();
    return;
  }
  // Escape goes between the first page and the others, unless the settings
  // wait for a key to bind.
  if (ImGui::IsKeyPressed(ImGuiKey_Escape, false) && !ImGui::GetIO().WantTextInput && !book_.waiting_for_input() &&
      !update_popup_ && !play_popup_)
    page_ = page_ == Page::Play ? Page::Settings : Page::Play;
  if (look() != nullptr) {
    draw_dressed(choice, done);
    return;
  }
  const ImGuiViewport* view = ImGui::GetMainViewport();
  ImGui::SetNextWindowPos(view->Pos);
  ImGui::SetNextWindowSize(view->Size);
  ImGui::Begin("Bright Dawn", nullptr, kWholeWindow);
  // The title on a panel of its own.
  ImGui::BeginChild("title", ImVec2(0, 0), ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY);
  ImGui::PushFont(nullptr, ImGui::GetStyle().FontSizeBase * 1.8f);
  ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_CheckMark));
  ImGui::TextUnformatted("Bright Dawn");
  ImGui::PopStyleColor();
  ImGui::PopFont();
  ImGui::SameLine();
  ImGui::AlignTextToFramePadding();
  ImGui::TextDisabled("%s%s", BD_VERSION, app_.translated_build ? ", the built game" : "");
  ImGui::EndChild();

  const float index_width = ImGui::GetFontSize() * 11;
  ImGui::BeginChild("pages", ImVec2(index_width, 0), ImGuiChildFlags_Borders);
  const struct {
    Page page;
    const char* name;
  } pages[] = {{Page::Play, "Play"},       {Page::Build, "Build the game"}, {Page::Settings, "Settings"},
               {Page::Mods, "Mods"},       {Page::Updates, "Updates"},      {Page::Log, "Log"},
               {Page::Debug, "Debug"}};
  for (const auto& p : pages) {
    if (p.page == Page::Build && app_.translated_build) continue;
    if (ImGui::Selectable(p.name, page_ == p.page)) {
      go_to(p.page);
    }
  }
  ImGui::EndChild();
  ImGui::SameLine();
  ImGui::BeginChild("page", ImVec2(0, 0), page_ == Page::Settings ? ImGuiChildFlags_None : ImGuiChildFlags_Borders);
  switch (page_) {
    case Page::Play: draw_start(choice, done); break;
    case Page::Build: draw_build(); break;
    case Page::Settings: app_.settings_changed(book_.draw(app_.settings)); break;
    case Page::Mods: draw_mods(); break;
    case Page::Updates: draw_updates(); break;
    case Page::Log: draw_log(); break;
    case Page::Debug: draw_debug(); break;
  }
  ImGui::EndChild();
  draw_play_popup(choice, done);
  ImGui::End();
}

void Launcher::draw_setup() {
  // In the program's own look: nothing of the game is shown before it is built.
  const ImGuiViewport* view = ImGui::GetMainViewport();
  const float em = ImGui::GetFontSize();
  ImGui::SetNextWindowPos(view->Pos);
  ImGui::SetNextWindowSize(view->Size);
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(em * 1.5f, em * 1.2f));
  ImGui::Begin("Setup", nullptr, kWholeWindow);
  ImGui::PopStyleVar();
  ImGui::PushFont(nullptr, ImGui::GetStyle().FontSizeBase * 1.25f);
  ImGui::TextWrapped("Before you start playing, you need to build the game once.");
  ImGui::PopFont();
  if (built_state_ == BuiltState::OtherVersion || built_state_ == BuiltState::Broken)
    note("The game built before cannot be used (" + built_detail_ + "): build it again for this version.");
  if (update_found()) {
    coloured(true, "Bright Dawn " + app_.update.result().latest.tag + " is out: you may want it before you build.");
    if (small_button("Open its page") && !SDL_OpenURL(app_.update.result().latest.page.c_str()))
      log::warning("update", std::string("cannot open the browser: ") + SDL_GetError());
  }
  ImGui::Spacing();
  draw_rom_chooser();
  ImGui::Spacing();
  draw_build_controls();
  // The music pack with the build, where it can be had and is not here yet.
  if (!building() && !music_.busy() && music_.state() != MusicDownload::State::Done &&
      ui::download_url(music_pack_link())) {
    ImGui::Checkbox("Download the music pack too", &music_with_build_);
    explain("Download the music pack from Google Drive while the game is built, into the music folder (not "
            "if it has music in it already). It can also be downloaded later, on the Build page.");
  }
  if (!building() && built_state_ == BuiltState::Ready) {
    const bool go_on = button("Go on to the launcher", ImVec2(em * 14, em * 2.2f));
    if (go_on) {
      log::info("launcher", "the setup is done");
      setup_ = false;
      page_ = rom_check_.ok ? Page::Play : Page::Build;
    }
  }
  ImGui::Spacing();
  draw_music_pack();
  draw_build_output();
  ImGui::End();
}

void Launcher::draw_dressed(LauncherChoice& choice, bool& done) {
  SDL_Renderer* renderer = app_.renderer;
  const ImGuiViewport* view = ImGui::GetMainViewport();
  ImGui::SetNextWindowPos(view->Pos);
  ImGui::SetNextWindowSize(view->Size);
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
  ImGui::Begin("Bright Dawn", nullptr,
               kWholeWindow | ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoScrollbar |
                   ImGuiWindowFlags_NoScrollWithMouse);
  ImGui::PopStyleVar();
  ImDrawList* list = ImGui::GetWindowDrawList();
  const float em = ImGui::GetFontSize();
  const float scale = skin_.picture_scale(renderer);

  // The title on its ribbon, in the sky between the upper gears.
  const char* title = "Bright Dawn";
  const float ribbon_height = 20.0f * scale;
  ImFont* outlined = app_.gui.outlined_font();
  const float title_size = app_.gui.sharp_size(std::max(em, ribbon_height * 0.5f));
  const ImVec2 title_extent = outlined->CalcTextSizeA(title_size, FLT_MAX, 0.0f, title);
  const ImRect band = skin_.draw_ribbon(list, renderer, skin_.at(renderer, 128.0f, skin::kTitleY), ribbon_height,
                                        title_extent.x);
  list->AddText(outlined, title_size,
                ImVec2(std::floor(band.GetCenter().x - title_extent.x / 2),
                       std::floor(band.GetCenter().y - title_extent.y / 2)),
                ImGui::GetColorU32(skin::kText), title);

  // The list of pages and the page chosen, on the board. The keys and a
  // controller go between the list, the page and the message bar as if they
  // were one window.
  const ImRect board = skin_.board(renderer);
  const float inset = std::max(em * 0.5f, 5.0f * scale);
  if (page_ != Page::Play) play_shown_ = false;
  ImGui::SetCursorScreenPos(ImVec2(board.Min.x + inset, board.Min.y + inset));
  ImGui::BeginChild("board", ImVec2(std::max(1.0f, board.GetWidth() - 2 * inset), std::max(1.0f, board.GetHeight() - 2 * inset)),
                    ImGuiChildFlags_NavFlattened, ImGuiWindowFlags_NoBackground);
  draw_pages_dressed(choice, done);
  ImGui::EndChild();

  // The message bar: what is under the pointer, or what to do. On the first
  // page, a click on it goes to the Updates page when a newer version is
  // out, else to the settings.
  const ImRect bar = skin_.area(renderer, skin::kMessageLeft, skin::kMessageTop, skin::kMessageRight, skin::kMessageBottom);
  if (page_ == Page::Play) {
    ImGui::SetCursorScreenPos(bar.Min);
    if (ImGui::InvisibleButton("other pages", bar.GetSize(), ImGuiButtonFlags_EnableNav)) page_ = bar_page();
    if (ImGui::IsItemHovered()) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    explain(update_found() ? "The Updates page: what is new, and where to download it." : "The settings.");
    draw_update_popup();
  }
  draw_play_popup(choice, done);
  menu::message_bar(look(), list, bar, hint_.empty() ? standing_hint() : hint_);
  ImGui::End();
}

void Launcher::draw_play_board(LauncherChoice& choice, bool& done) {
  const ImVec2 origin = ImGui::GetCursorScreenPos();
  const ImVec2 room = ImGui::GetContentRegionAvail();
  const ImRect inside(origin, ImVec2(origin.x + room.x, origin.y + room.y));
  ImDrawList* list = ImGui::GetWindowDrawList();
  const float em = ImGui::GetFontSize();
  ImFont* outlined = app_.gui.outlined_font();
  const ImU32 light = ImGui::GetColorU32(skin::kText);
  // The save, as the game's list of saves shows one: whose game and how
  // far, then how long played and the coins; and the game in the ROM. Each
  // line on a strip of parchment, as the settings' lines are, in their
  // light outlined text, at their size and spacing.
  std::string save_lines[2][2];
  if (!rom_check_.ok) {
    save_lines[0][0] = "No ROM chosen";
    save_lines[1][0] = "Choose it on the Build page.";
  } else if (!save_) {
    save_lines[0][0] = "No saved game yet";
    save_lines[1][0] = "Play starts a new game.";
  } else {
    save_lines[0][0] = save_->name;
    save_lines[0][1] = "Lv. " + std::to_string(save_->level);
    save_lines[1][0] = ui::play_time(save_->frames_played) + " played";
    save_lines[1][1] = std::to_string(save_->coins) + " coins";
  }
  const ImGuiStyle& style = ImGui::GetStyle();
  const float pad = em * 0.6f;
  const float text_height = ImGui::GetTextLineHeight();
  const float strip_height = text_height + pad;
  const float gap = style.ItemSpacing.y;
  const float button_height = em * 2.6f;
  const float heading_height = text_height + gap;
  float y = inside.Min.y;
  const auto heading_text = [&](const char* text) {
    list->AddText(outlined, em, ImVec2(inside.Min.x, y), light, text);
    y += heading_height;
  };
  const auto line = [&](const std::string& left, const std::string& right, const char* hint) {
    const ImVec2 min(inside.Min.x, y), max(inside.Max.x, y + strip_height);
    skin_.draw_strip(list, app_.renderer, min, max);
    const float text_y = std::floor(y + (strip_height - text_height) / 2);
    list->AddText(outlined, em, ImVec2(min.x + pad, text_y), light, left.c_str());
    if (!right.empty()) {
      const float width = outlined->CalcTextSizeA(em, FLT_MAX, 0.0f, right.c_str()).x;
      list->AddText(outlined, em, ImVec2(std::floor(max.x - pad - width), text_y), light, right.c_str());
    }
    if (ImGui::IsWindowHovered() && ImGui::IsMouseHoveringRect(min, max)) hint_ = hint;
    y += strip_height + gap;
  };
  heading_text("Your save");
  const char* save_hint = save_ ? "Your saved game, as the game's own list of saves shows it."
                                : "Your saved game shows here once the game has saved.";
  line(save_lines[0][0], save_lines[0][1], save_hint);
  line(save_lines[1][0], save_lines[1][1], save_hint);
  y += em * 0.4f;
  heading_text("Your ROM");
  line(rom_check_.ok || !rom_.empty() ? rom_check_.text : "None chosen yet", "",
       "The ROM the game is played from; choose another on the Build page.");

  // The Play button below them, in the middle; the keys and a controller
  // start on it.
  y += em * 1.4f - gap;
  const ImVec2 button(std::max(em * 9, inside.GetWidth() * 0.5f), button_height);
  ImGui::SetCursorScreenPos(ImVec2(std::floor(inside.GetCenter().x - button.x / 2), std::floor(y)));
  play_button(choice, done, button);
  ImGui::SetItemDefaultFocus();
  if (play_shown_) return;
  // Just shown: the keys and a controller start on Play (without showing
  // their frame until they are used).
  play_shown_ = true;
  ImGui::SetFocusID(ImGui::GetItemID(), ImGui::GetCurrentWindow());
}

bool Launcher::begin_popup(const char* name) {
  const float em = ImGui::GetFontSize();
  const ImGuiViewport* view = ImGui::GetMainViewport();
  const float width = std::min(view->Size.x * 0.84f, em * 34);
  ImGui::SetNextWindowPos(view->GetCenter(), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
  ImGui::SetNextWindowSizeConstraints(ImVec2(width, 0), ImVec2(width, view->Size.y * 0.9f));
  ImGui::PushStyleColor(ImGuiCol_ModalWindowDimBg, ImVec4(0.0f, 0.0f, 0.0f, 0.45f));
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(em * 1.2f, em));
  const bool open = ImGui::BeginPopupModal(name, nullptr,
                                           ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoMove |
                                               ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings |
                                               (look() != nullptr ? ImGuiWindowFlags_NoBackground : 0));
  ImGui::PopStyleVar();
  ImGui::PopStyleColor();
  if (!open) return false;
  if (look() != nullptr) {
    // On the journal's parchment, in the message bar's brown frame, as the
    // other pages are.
    const ImVec2 min = ImGui::GetWindowPos();
    const ImVec2 max(min.x + ImGui::GetWindowSize().x, min.y + ImGui::GetWindowSize().y);
    ImDrawList* list = ImGui::GetWindowDrawList();
    const float edge = std::max(2.0f, std::floor(em / 6));
    list->PushClipRectFullScreen();
    skin_.draw_paper(list, app_.renderer, min, max);
    list->AddRect(ImVec2(min.x + edge / 2, min.y + edge / 2), ImVec2(max.x - edge / 2, max.y - edge / 2),
                  ImGui::GetColorU32(skin::kMessageEdge), 0.0f, 0, edge);
    list->PopClipRect();
  }
  return true;
}

void Launcher::draw_update_popup() {
  const ui::UpdateResult* found = update_found() ? &app_.update.result() : nullptr;
  if (app_.update_offer.due(found, app_.settings.value(ui::key::kSkippedVersion), page_ == Page::Play && !building())) {
    log::info("update", "the popup about " + found->latest.tag + " is shown");
    ImGui::OpenPopup("newer version");
  }
  update_popup_ = ImGui::IsPopupOpen("newer version");
  if (!update_popup_) return;
  const ui::Release& latest = app_.update.result().latest;
  const float em = ImGui::GetFontSize();
  if (!begin_popup("newer version")) return;
  heading(("Bright Dawn " + latest.tag + " is out").c_str());
  note(std::string("You have ") + BD_VERSION + ".");
  ImGui::Spacing();
  const std::string notes = ui::notes_start(latest.notes, 6, 64);
  if (!notes.empty()) {
    ImGui::PushStyleColor(ImGuiCol_Text, look() != nullptr ? skin::kInk : ImGui::GetStyleColorVec4(ImGuiCol_Text));
    ImGui::TextWrapped("%s", notes.c_str());
    ImGui::PopStyleColor();
  } else {
    note("Its page tells what is new.");
  }
  ImGui::Spacing();
  ImGui::Spacing();
  enum class Answer { None, Open, Later, Skip } answer = Answer::None;
  const float height = em * 1.9f;
  if (button("Open the download page", ImVec2(0, height))) answer = Answer::Open;
  ImGui::SetItemDefaultFocus();
  explain("Opens the new version's page on GitHub in your browser, to download it.");
  ImGui::SameLine();
  if (button("Later", ImVec2(0, height))) answer = Answer::Later;
  explain("Closes this. The next start asks again.");
  ImGui::SameLine();
  if (button("Skip this version", ImVec2(0, height))) answer = Answer::Skip;
  explain("Does not show this again for this version; a newer one is shown.");
  // Escape, or a controller's back button: later.
  if (ImGui::IsKeyPressed(ImGuiKey_Escape, false) || ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false))
    answer = Answer::Later;
  switch (answer) {
    case Answer::None: break;
    case Answer::Open:
      log::info("update", "the popup: the download page is opened");
      if (!SDL_OpenURL(latest.page.c_str())) log::warning("update", std::string("cannot open the browser: ") + SDL_GetError());
      break;
    case Answer::Later: log::info("update", "the popup: later"); break;
    case Answer::Skip:
      log::info("update", "the popup: " + latest.tag + " is skipped");
      app_.set_setting(ui::key::kSkippedVersion, latest.tag);
      break;
  }
  if (answer != Answer::None) {
    ImGui::CloseCurrentPopup();
    update_popup_ = false;
  }
  ImGui::EndPopup();
}

void Launcher::draw_play_popup(LauncherChoice& choice, bool& done) {
  if (std::exchange(play_asked_, false)) {
    log::info("launcher", "Play: the music pack is being downloaded, so the player is asked");
    ImGui::OpenPopup("music pack");
  }
  play_popup_ = ImGui::IsPopupOpen("music pack");
  if (!play_popup_ || !begin_popup("music pack")) return;
  const float em = ImGui::GetFontSize();
  const bool busy = music_.busy();
  heading("Music pack");
  if (busy) {
    note("The music pack is still being downloaded. Playing now stops the download, and what it has so far is lost.");
    ImGui::Spacing();
    draw_music_progress();
  } else {
    draw_music_result();
  }
  ImGui::Spacing();
  ImGui::Spacing();
  const float height = em * 1.9f;
  bool close = button(busy ? "Wait###close" : "Close###close", ImVec2(em * 8, height));
  ImGui::SetItemDefaultFocus();
  explain(busy ? "Closes this. The download goes on; play when it is done." : "Closes this.");
  ImGui::SameLine();
  if (button(busy ? "Play without it###play" : "Play###play", ImVec2(0, height))) {
    if (busy) log::info("launcher", "the popup: play, and the download is given up");
    play(choice);
    done = true;
  }
  explain(busy ? "Stops the download and plays. It can be started again later, on the Build page."
               : "Play Golden Sun: Dark Dawn from your ROM.");
  // Escape, or a controller's back button: wait.
  if (ImGui::IsKeyPressed(ImGuiKey_Escape, false) || ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false)) close = true;
  if (close) log::info("launcher", busy ? "the popup: wait for the download" : "the popup: closed");
  if (close || done) {
    ImGui::CloseCurrentPopup();
    play_popup_ = false;
  }
  ImGui::EndPopup();
}

void Launcher::draw_pages_dressed(LauncherChoice& choice, bool& done) {
  const float em = ImGui::GetFontSize();
  ImGui::BeginChild("pages", ImVec2(em * 8, 0), ImGuiChildFlags_NavFlattened);
  const struct {
    Page page;
    const char* name;
    const char* hint;
  } pages[] = {{Page::Play, "Play", "Your save, and the Play button."},
               {Page::Build, "Build", "Build the game from your ROM, so that its code runs natively."},
               {Page::Settings, "Settings", "How the game is shown and played, and how it is built."},
               {Page::Mods, "Mods", "Files of your own in place of the game's, without changing your ROM."},
               {Page::Updates, "Updates", "Whether a newer version of Bright Dawn is out."},
               {Page::Log, "Log", "Where this run's log is, for when something goes wrong."},
               {Page::Debug, "Debug", "The frame log: what each frame of the game costs."}};
  for (const auto& p : pages) {
    if (p.page == Page::Build && app_.translated_build) continue;
    if (menu::choice_button(look(), p.name, page_ == p.page, ImVec2(-1.0f, em * 1.7f))) {
      go_to(p.page);
    }
    explain(p.hint);
  }
  ImGui::EndChild();
  ImGui::SameLine(0.0f, em * 0.6f);
  if (page_ == Page::Play) {
    // Its strips of parchment on the wood itself, as the settings' are.
    ImGui::BeginChild("page", ImVec2(0, 0), ImGuiChildFlags_NavFlattened, ImGuiWindowFlags_NoBackground);
    draw_play_board(choice, done);
    ImGui::EndChild();
    return;
  }
  if (page_ == Page::Settings) {
    // The settings book lays its strips of parchment on the wood itself.
    ImGui::BeginChild("page", ImVec2(0, 0));
    app_.settings_changed(book_.draw(app_.settings));
    ImGui::EndChild();
    if (!book_.hovered_help().empty()) hint_ = book_.hovered_help();
    return;
  }
  begin_paper("page");
  switch (page_) {
    case Page::Play: break;
    case Page::Build: draw_build(); break;
    case Page::Settings: break;
    case Page::Mods: draw_mods(); break;
    case Page::Updates: draw_updates(); break;
    case Page::Log: draw_log(); break;
    case Page::Debug: draw_debug(); break;
  }
  end_paper();
}

void Launcher::begin_paper(const char* id) {
  const float em = ImGui::GetFontSize();
  const ImVec2 min = ImGui::GetCursorScreenPos();
  const ImVec2 size = ImGui::GetContentRegionAvail();
  const ImVec2 max(min.x + size.x, min.y + size.y);
  ImDrawList* list = ImGui::GetWindowDrawList();
  skin_.draw_paper(list, app_.renderer, min, max);
  list->AddRect(min, max, ImGui::GetColorU32(skin::kMessageEdge), 0.0f, 0, std::max(2.0f, em / 10));
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(em, em * 0.8f));
  ImGui::BeginChild(id, size, ImGuiChildFlags_AlwaysUseWindowPadding);
  ImGui::PopStyleVar();
}

void Launcher::end_paper() { ImGui::EndChild(); }

void Launcher::heading(const char* text) const {
  ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_CheckMark));
  ImGui::PushFont(nullptr, app_.gui.sharp_size(ImGui::GetStyle().FontSizeBase * 1.4f));
  ImGui::TextUnformatted(text);
  ImGui::PopFont();
  ImGui::PopStyleColor();
}

void Launcher::note(const std::string& text) const {
  ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
  ImGui::TextWrapped("%s", text.c_str());
  ImGui::PopStyleColor();
}

ImVec4 Launcher::colour(bool good) const {
  if (look() != nullptr) return good ? kGoodOnPaper : kBadOnPaper;
  return good ? kGood : kBad;
}

void Launcher::coloured(bool good, const std::string& text) const {
  ImGui::PushStyleColor(ImGuiCol_Text, colour(good));
  ImGui::TextWrapped("%s", text.c_str());
  ImGui::PopStyleColor();
}

bool Launcher::button(const char* label, ImVec2 size) const { return menu::action_button(look(), label, size); }

bool Launcher::small_button(const char* label) const {
  return look() != nullptr ? menu::action_button(look(), label) : ImGui::SmallButton(label);
}

void Launcher::explain(const char* text) {
  if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) hint_ = text;
}

std::string Launcher::standing_hint() const {
  const std::string name = std::string("Bright Dawn ") + BD_VERSION;
  if (building()) return "The game is being built from your ROM. This takes some minutes.";
  switch (page_) {
    case Page::Play:
      if (update_found()) return "Bright Dawn " + app_.update.result().latest.tag + " is out: click here.";
      return "Choose a page on the left; Escape goes to the settings.";
    case Page::Build: return "The game is built from your ROM, and its code then runs natively.";
    case Page::Settings: return "Point at a setting to see what it does.";
    case Page::Mods: return "Mods are used from the next start of the game.";
    case Page::Updates: return name + (update_found() ? ": a newer version is out." : ".");
    case Page::Log: return "Attach the log when you report a problem.";
    case Page::Debug: return "Point at a switch to see what it does.";
  }
  return name;
}

void Launcher::draw_rom_chooser() {
  heading("Your ROM");
  note("Your own copy of Golden Sun: Dark Dawn, a .nds file.");
  bool dialog_open = false;
  {
    std::lock_guard lock(dialog_->mutex);
    dialog_open = dialog_->open;
  }
  // The path: typed or pasted (Enter or "Use this"), or chosen in a dialog.
  const float em = ImGui::GetFontSize();
  char buffer[2048];
  std::snprintf(buffer, sizeof buffer, "%s", rom_typed_.c_str());
  ImGui::SetNextItemWidth(-em * 13);
  if (ImGui::InputTextWithHint("##path", "the path of your ROM", buffer, sizeof buffer,
                               ImGuiInputTextFlags_EnterReturnsTrue)) {
    rom_typed_ = buffer;
    rom_asked_ = from_utf8(rom_typed_);
  } else {
    rom_typed_ = buffer;
  }
  ImGui::SameLine();
  if (button("Use this")) rom_asked_ = from_utf8(rom_typed_);
  explain("Use the ROM at the path typed beside this.");
  ImGui::SameLine();
  ImGui::BeginDisabled(dialog_open);
  const bool choose = button("Choose...");
  explain("Choose your own copy of Golden Sun: Dark Dawn: a .nds file.");
  if (choose) {
    static const SDL_DialogFileFilter filters[] = {{"Nintendo DS ROM", "nds"}, {"All files", "*"}};
    std::string folder = rom_.empty() ? std::string() : utf8(rom_.parent_path());
    // The dialog may answer on another thread, after this launcher is gone:
    // it holds its own share of where the answer goes.
    auto* holder = new std::shared_ptr<DialogAnswer>(dialog_);
    {
      std::lock_guard lock(dialog_->mutex);
      dialog_->open = true;
    }
    SDL_ShowOpenFileDialog(
        [](void* userdata, const char* const* files, int) {
          auto* h = static_cast<std::shared_ptr<DialogAnswer>*>(userdata);
          {
            std::lock_guard lock((*h)->mutex);
            (*h)->open = false;
            if (files == nullptr) (*h)->error = SDL_GetError();
            else if (files[0] != nullptr) (*h)->path = files[0];
          }
          delete h;
        },
        holder, app_.window, filters, 2, folder.empty() ? nullptr : folder.c_str(), false);
  }
  ImGui::EndDisabled();
  if (!rom_.empty()) coloured(rom_check_.ok, rom_check_.text);
}

bool Launcher::play_button(LauncherChoice& choice, bool& done, ImVec2 size) {
  ImGui::BeginDisabled(!rom_check_.ok);
  const bool pressed = button("Play", size);
  ImGui::EndDisabled();
  explain(rom_check_.ok ? "Play Golden Sun: Dark Dawn from your ROM." : "Choose your ROM first, on the Build page.");
  if (pressed && music_.busy()) {
    play_asked_ = true;
  } else if (pressed) {
    play(choice);
    done = true;
  }
  return pressed;
}

std::string Launcher::save_text() const {
  if (!rom_check_.ok) return "No ROM chosen";
  if (!save_) return "No saved game yet";
  return save_->name + "    Lv. " + std::to_string(save_->level) + "\n" + ui::play_time(save_->frames_played) +
         " played    " + std::to_string(save_->coins) + " coins";
}

void Launcher::draw_start(LauncherChoice& choice, bool& done) {
  // Only the Play button, and the save below it, in the middle of the page.
  const float em = ImGui::GetFontSize();
  const ImVec2 size(em * 12, em * 3);
  const ImVec2 area = ImGui::GetContentRegionAvail();
  ImGui::SetCursorPos(ImVec2((area.x - size.x) / 2, area.y * 0.35f));
  play_button(choice, done, size);
  ImGui::Spacing();
  const std::string text = save_text();
  std::size_t from = 0;
  while (from <= text.size()) {
    const std::size_t end = std::min(text.find('\n', from), text.size());
    const std::string line = text.substr(from, end - from);
    ImGui::SetCursorPosX((area.x - ImGui::CalcTextSize(line.c_str()).x) / 2);
    ImGui::TextUnformatted(line.c_str());
    from = end + 1;
  }
  draw_update_popup();
}

void Launcher::draw_build() {
  draw_rom_chooser();
  ImGui::Spacing();
  heading("Build the game");
  note("The builder compiles the game's code from your ROM for this computer, so that the game runs natively.");
  ImGui::Spacing();
  ImGui::TextUnformatted("What it needs:");
  const auto requirement = [this](bool ok, const std::string& what, const std::string& detail) {
    ImGui::Bullet();
    ImGui::PushStyleColor(ImGuiCol_Text, colour(ok));
    ImGui::TextUnformatted(what.c_str());
    ImGui::PopStyleColor();
    if (!detail.empty()) {
      ImGui::Indent();
      note(detail);
      ImGui::Unindent();
    }
  };
  requirement(rom_check_.ok, rom_check_.ok ? "Your ROM" : "Your ROM: choose it above", "");
  requirement(builder_.has_value(), builder_ ? "The builder's files" : "The builder's files were not found",
              builder_ ? utf8(*builder_)
                       : "They come with Bright Dawn, in the folder \"builder\" next to the program.");
  const std::optional<Download> python = python_download();
  if (python_.found) {
    requirement(true, "Python " + python_.version, "");
  } else if (python) {
    requirement(true, "Python: " + python->what + " is fetched for the build, and removed after it",
                python_.problem + " on this computer.");
  } else {
    requirement(false, python_.problem,
                "Install Python 3.10 or later, then check again.");
  }
  ImGui::Bullet();
  if (const std::string compiler = app_.settings.value(ui::key::kBuildCompiler); compiler.empty())
    ImGui::TextWrapped("The compiler: Zig, about 95 MB, fetched for the build and removed after it.");
  else
    ImGui::TextWrapped("The compiler: %s, as chosen in Settings, Builder.", compiler.c_str());
  const bool running = building();
  ImGui::BeginDisabled(running);
  if (button("Check again")) check_tools();
  ImGui::EndDisabled();
  explain("Look again for what the build needs.");

  ImGui::Spacing();
  ImGui::TextUnformatted("The built game:");
  ImGui::SameLine();
  ImGui::TextWrapped("%s", library_.empty() ? "(no user data folder)" : utf8(library_).c_str());
  if (!library_.empty()) {
    if (small_button("Open the folder")) open_folder(library_.parent_path());
    explain("Open the folder the built game is in.");
  }
  if (built_state_ == BuiltState::Ready) coloured(true, "Built, and ready: " + built_detail_);
  else if (built_state_ != BuiltState::None) coloured(false, "Built, but it cannot be used: " + built_detail_);

  ImGui::Spacing();
  draw_build_controls();
  ImGui::Spacing();
  draw_music_pack();
  draw_build_output();
}

std::string Launcher::music_pack_link() const {
  return app_.options.music_pack_url.empty() ? std::string(ui::kMusicPackLink) : app_.options.music_pack_url;
}

void Launcher::start_music_download() {
  const std::optional<std::string> url = ui::download_url(music_pack_link());
  if (!url || music_.busy()) return;
  std::string error;
  if (!music_.start(*url, std::string(ui::kMusicPackSha256), app_.user_data, error))
    log::warning("music", "the music pack: " + error);
}

void Launcher::draw_music_progress() const {
  char label[96];
  const double megabytes = static_cast<double>(music_.received()) / (1024.0 * 1024.0);
  if (music_.state() == MusicDownload::State::Downloading)
    std::snprintf(label, sizeof label, "Downloading: %.1f MB", megabytes);
  else
    std::snprintf(label, sizeof label, "Unpacking");
  // How large the pack is, the download does not say: the bar only moves.
  ImGui::ProgressBar(-0.3f * static_cast<float>(ImGui::GetTime()), ImVec2(-1, 0), label);
}

void Launcher::draw_music_result() const {
  if (music_.state() == MusicDownload::State::Done) coloured(true, music_.result());
  if (music_.state() == MusicDownload::State::Failed)
    coloured(false, "The music pack could not be downloaded: " + music_.error() + ".");
}

void Launcher::draw_music_pack() {
  heading("Music pack");
  note("Music of higher quality in place of the game's own, downloaded into the music folder in the user data "
       "folder. It plays from the next start of the game; Settings, Sound, Replacement music switches it off.");
  const std::filesystem::path music = music_folder(app_.user_data);
  const std::optional<std::string> url = ui::download_url(music_pack_link());
  const float em = ImGui::GetFontSize();
  if (music_.busy()) {
    if (button("Stop##music", ImVec2(em * 10, em * 2.2f))) music_.stop();
    explain("Stop the music pack's download. What was downloaded is removed.");
    draw_music_progress();
  } else {
    ImGui::BeginDisabled(!url || music.empty());
    const bool done = music_.state() == MusicDownload::State::Done;
    if (button(done ? "Download it again" : "Download the music pack", ImVec2(em * 14, em * 2.2f)))
      start_music_download();
    ImGui::EndDisabled();
    explain(url ? "Download the music pack from Google Drive and put it in the music folder."
                : "The music pack is not available yet.");
    if (!url) note("The music pack is not available yet: its link is still to come.");
  }
  draw_music_result();
  if (!music.empty()) {
    // Counted again once a second, and as soon as a download is done.
    const std::uint64_t now = SDL_GetTicks();
    if (music_counted_at_ == 0 || now - music_counted_at_ > 1000 || music_.state() != music_counted_state_) {
      music_count_ = ui::music_files(music);
      music_counted_at_ = now;
      music_counted_state_ = music_.state();
    }
    const std::size_t pieces = music_count_;
    ImGui::TextWrapped("In the music folder now: %s", pieces == 0 ? "no music"
                                                     : (std::to_string(pieces) + (pieces == 1 ? " piece" : " pieces"))
                                                           .c_str());
    ImGui::SameLine();
    if (small_button("Open the folder##music")) open_folder(music);
    explain("Open the music folder. Your own Ogg Vorbis files can go there too (SEQ_MAP1.ogg).");
  }
}

bool Launcher::can_build() const {
  return rom_check_.ok && builder_ && (python_.found || python_download()) && !library_.empty() && !program_.empty();
}

void Launcher::draw_build_controls() {
  const bool running = building();
  const bool can = can_build();
  if (!running) {
    ImGui::BeginDisabled(!can);
    if (button(built_state_ != BuiltState::None ? "Build it again" : "Build the game",
               ImVec2(ImGui::GetFontSize() * 10, ImGui::GetFontSize() * 2.2f)))
      start_build();
    ImGui::EndDisabled();
    explain(can ? "Translate the game's code to C++ and compile it for this computer: some minutes."
                : "What the build needs is not all here yet.");
    // What is missing, when it is not the ROM (that is said above).
    if (rom_check_.ok && !can) {
      if (!builder_) coloured(false, "The builder's files were not found: they come with Bright Dawn, in the folder "
                                     "\"builder\" next to the program.");
      else if (!python_.found && !python_download()) coloured(false, python_.problem + ": install Python 3.10 or later.");
      else coloured(false, "There is no folder for the built game on this computer.");
    }
  } else {
    ImGui::BeginDisabled(stopping_);
    if (button(stopping_ ? "Stopping..." : "Stop", ImVec2(ImGui::GetFontSize() * 10, ImGui::GetFontSize() * 2.2f)))
      stop_build();
    ImGui::EndDisabled();
    explain("Stop the build. It starts from the beginning the next time.");
    char label[160];
    if (fetch_ != nullptr && build_ == nullptr)
      std::snprintf(label, sizeof label, "Getting Python for the build");
    else if (progress_.steps() == 0)
      std::snprintf(label, sizeof label, "Starting");
    else
      std::snprintf(label, sizeof label, "Step %d of %d: %s", progress_.step(), progress_.steps(),
                    progress_.step_name().c_str());
    ImGui::ProgressBar(static_cast<float>(progress_.fraction()), ImVec2(-1, 0), label);
    const std::uint64_t seconds = (SDL_GetTicks() - build_started_at_) / 1000;
    ImGui::TextDisabled("%" PRIu64 " min %02" PRIu64 " s", seconds / 60, seconds % 60);
  }
  if (!build_result_.empty()) {
    coloured(!build_failed_, build_result_);
    if (!library_.empty())
      note("Everything the build printed is in " + utf8(library_.parent_path() / "build.log") + ".");
  }
}

void Launcher::draw_build_output() {
  // The setup always has its place for the log; the Build page once there is one.
  if (setup_ || !output_.empty()) {
    ImGui::Spacing();
    heading("Build log");
    // What is left of the page, but at least a dozen lines: the page scrolls.
    const float least = ImGui::GetTextLineHeightWithSpacing() * (setup_ ? 6 : 12);
    const float height = std::max(ImGui::GetContentRegionAvail().y, least);
    ImGui::BeginChild("output", ImVec2(0, height), ImGuiChildFlags_Borders, ImGuiWindowFlags_HorizontalScrollbar);
    if (output_.empty()) ImGui::TextDisabled("What the builder does is shown here.");
    ImGuiListClipper clipper;
    clipper.Begin(static_cast<int>(output_.size()));
    while (clipper.Step())
      for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i)
        ImGui::TextUnformatted(output_[static_cast<std::size_t>(i)].c_str());
    if (scroll_to_end_) {
      ImGui::SetScrollHereY(1.0f);
      scroll_to_end_ = false;
    }
    ImGui::EndChild();
  }
}

void Launcher::draw_log() {
  heading("Log");
  note("Each run writes a log of what happened; attach it when you report a problem.");
  const std::filesystem::path file = log::file_path();
  if (file.empty()) {
    coloured(false, "This run has no log file.");
    return;
  }
  ImGui::TextWrapped("This run's log: %s", utf8(file).c_str());
  if (button("Open the log folder")) open_folder(file.parent_path());
  explain("Open the folder the logs are in. The newest log is this run's.");
  if (button("Report a problem")) {
    const bool built = app_.translated_build ||
                       (built_state_ == BuiltState::Ready && app_.settings.toggle(ui::key::kPlayBuilt));
    app_.report.code = built ? "The built game" : "The interpreter";
    report_problem(app_);
  }
  explain("Open the form for a problem report on GitHub, filled in with this computer and version, and the "
          "log folder. Attach the log; never the ROM, saves or other game files.");
}

void Launcher::go_to(Page page) {
  page_ = page;
  if (page_ == Page::Build && !tools_checked_) check_tools();
  if (page_ == Page::Mods) mods_ = mods::find_mods(mods_folder(app_.user_data));
}

void Launcher::draw_mods() {
  heading("Mods");
  const std::filesystem::path folder = mods_folder(app_.user_data);
  if (folder.empty()) {
    coloured(false, "There is no user data folder on this computer, so there are no mods.");
    return;
  }
  note("Each mod is a folder of files for the game. Bright Dawn runs nothing of a mod, but one can make the game stop, "
       "or spoil your save.");
  ImGui::Spacing();
  draw_toggle(ui::key::kMods, {ui::key::kMods});
  if (button("Open the folder")) open_folder(folder);
  explain("Open the mods folder: put each mod into it as a folder of its own, unpacked.");
  ImGui::SameLine();
  if (button("Look again")) mods_ = mods::find_mods(folder);
  explain("Look through the mods folder again, after a change to it.");
  ImGui::Spacing();
  if (mods_.mods.empty()) note("There are no mods in the folder.");
  const bool all = app_.settings.toggle(ui::key::kMods);
  for (const mods::Mod& mod : mods_.mods) {
    ImGui::PushID(mod.folder.c_str());
    ImGui::Separator();
    const std::string off = app_.settings.value(ui::key::kModsOff);
    const bool on = mods::is_on(off, mod.folder);
    bool clicked = false;
    const char* hint = all ? "This mod, on or off. When two mods have the same file, the lower one on this page has its way."
                           : "This mod, on or off. No mod is used while \"Use mods\" above is off.";
    if (look() != nullptr) {
      clicked = switch_buttons(on, hint);
    } else {
      bool ticked = on;
      clicked = ImGui::Checkbox("##on", &ticked);
    }
    ImGui::SameLine();
    ImGui::AlignTextToFramePadding();
    ImGui::TextWrapped("%s", mod.name.c_str());
    if (clicked) app_.set_setting(ui::key::kModsOff, mods::with_switch(off, mod.folder, !on));
    std::string about = mod.version.empty() ? "" : "Version " + mod.version;
    if (!mod.author.empty()) about += (about.empty() ? "By " : ", by ") + mod.author;
    if (!about.empty()) about += ". ";
    about += std::to_string(mod.files.size()) + (mod.files.size() == 1 ? " file" : " files") + ", folder " + mod.folder;
    note(about);
    if (!mod.description.empty()) ImGui::TextWrapped("%s", mod.description.c_str());
    for (const std::string& p : mod.problems) coloured(false, p);
    ImGui::PopID();
  }
  if (!mods_.problems.empty()) {
    ImGui::Separator();
    ImGui::TextUnformatted("Also in the folder:");
    for (const std::string& p : mods_.problems) coloured(false, p);
  }
  if (!mods_.mods.empty()) {
    ImGui::Separator();
    note("Which files are used, and which mod wins where two have the same one, is in the log of the game's next run.");
  }
}

bool Launcher::update_found() const {
  return app_.update.state() == UpdateCheck::State::Done && app_.update.result().kind == ui::UpdateResult::Newer;
}

void Launcher::draw_updates() {
  heading("Updates");
  ImGui::TextWrapped("This version: %s", BD_VERSION);
  const ui::UpdateResult& result = app_.update.result();
  switch (app_.update.state()) {
    case UpdateCheck::State::Idle: note("Not checked yet."); break;
    case UpdateCheck::State::Checking: note("Asking GitHub..."); break;
    case UpdateCheck::State::Failed: coloured(false, "The check failed: " + app_.update.error() + "."); break;
    case UpdateCheck::State::Done:
      switch (result.kind) {
        case ui::UpdateResult::Newer:
          coloured(true, "Bright Dawn " + result.latest.tag + " is out.");
          break;
        case ui::UpdateResult::UpToDate: coloured(true, "This is the newest version."); break;
        case ui::UpdateResult::NotRelease:
          note("This is a build from the source tree, not a release. The newest release is " + result.latest.tag + ".");
          break;
        case ui::UpdateResult::NoRelease: note("No release is out yet."); break;
        case ui::UpdateResult::Unreadable: break;
      }
      break;
  }
  const bool found = app_.update.state() == UpdateCheck::State::Done && result.kind != ui::UpdateResult::NoRelease &&
                     result.kind != ui::UpdateResult::Unreadable;
  if (found && result.kind != ui::UpdateResult::UpToDate) {
    if (button("Open its page")) {
      if (!SDL_OpenURL(result.latest.page.c_str()))
        log::warning("update", std::string("cannot open the browser: ") + SDL_GetError());
    }
    explain("Open the release's page on GitHub, with its notes and its downloads.");
    ImGui::SameLine();
  }
  ImGui::BeginDisabled(app_.update.state() == UpdateCheck::State::Checking);
  if (button("Check now")) app_.update.start();
  ImGui::EndDisabled();
  explain("Ask GitHub now whether a newer version is out.");
  ImGui::SameLine();
  if (button("All releases")) {
    if (!SDL_OpenURL(std::string(ui::kReleasesPage).c_str()))
      log::warning("update", std::string("cannot open the browser: ") + SDL_GetError());
  }
  explain("Open the list of Bright Dawn's releases on GitHub.");
  ImGui::Spacing();
  draw_toggle(ui::key::kCheckUpdates, {ui::key::kCheckUpdates});
  note("An update is not installed for you: download it from the release's page. Your settings and saves stay "
       "where they are; the game is built again from your ROM for the new version.");
}

bool Launcher::switch_buttons(bool on, const char* hint) {
  bool clicked = menu::choice_button(look(), "On", on) && !on;
  explain(hint);
  ImGui::SameLine();
  if (menu::choice_button(look(), "Off", !on) && on) clicked = true;
  explain(hint);
  return clicked;
}

void Launcher::draw_toggle(std::string_view key, std::initializer_list<std::string_view> columns) {
  const platform::SettingDef* def = app_.settings.find(key);
  if (def == nullptr) return;
  ImGui::PushID(def->key.c_str());
  bool on = app_.settings.toggle(key);
  bool clicked = false;
  if (look() != nullptr) {
    ImGui::AlignTextToFramePadding();
    menu::label(look(), def->label.c_str());
    explain(def->help.c_str());
    // The buttons of each switch one under the other, unless its label is longer.
    // The buttons of the page's switches one under the other, after the
    // longest label (drawn in the outlined font).
    ImGui::PushFont(app_.gui.outlined_font(), 0.0f);
    float widest = 0.0f;
    for (std::string_view k : columns) {
      if (const platform::SettingDef* d = app_.settings.find(k)) widest = std::max(widest, ImGui::CalcTextSize(d->label.c_str()).x);
    }
    ImGui::PopFont();
    ImGui::SameLine(std::max(ImGui::GetFontSize() * 9, ImGui::GetCursorStartPos().x + widest + ImGui::GetStyle().ItemSpacing.x * 2));
    clicked = switch_buttons(on, def->help.c_str());
  } else {
    clicked = ImGui::Checkbox(def->label.c_str(), &on);
    note(def->help);
    on = !on;  // As it was before the click.
  }
  if (clicked) app_.set_setting(key, on ? "off" : "on");
  ImGui::PopID();
}

void Launcher::draw_choice(std::string_view key, std::initializer_list<std::string_view> columns) {
  const platform::SettingDef* def = app_.settings.find(key);
  if (def == nullptr) return;
  ImGui::PushID(def->key.c_str());
  const std::string value = app_.settings.value(key);
  std::string chosen = value;
  if (look() != nullptr) {
    ImGui::AlignTextToFramePadding();
    menu::label(look(), def->label.c_str());
    explain(def->help.c_str());
    ImGui::PushFont(app_.gui.outlined_font(), 0.0f);
    float widest = 0.0f;
    for (std::string_view k : columns) {
      if (const platform::SettingDef* d = app_.settings.find(k)) widest = std::max(widest, ImGui::CalcTextSize(d->label.c_str()).x);
    }
    ImGui::PopFont();
    const float column = std::max(ImGui::GetFontSize() * 9, ImGui::GetCursorStartPos().x + widest + ImGui::GetStyle().ItemSpacing.x * 2);
    ImGui::SameLine(column);
    // The buttons in a row, going on under the first where the page ends.
    const float right = ImGui::GetWindowContentRegionMax().x;
    bool first = true;
    for (const platform::SettingChoice& c : def->choices) {
      if (!first) {
        const float width = ImGui::CalcTextSize(c.label.c_str()).x + ImGui::GetStyle().FramePadding.x * 2;
        ImGui::SameLine();
        if (ImGui::GetCursorPosX() + width > right) {
          ImGui::NewLine();
          ImGui::SetCursorPosX(column);
        }
      }
      first = false;
      if (menu::choice_button(look(), c.label.c_str(), value == c.value)) chosen = c.value;
      explain(def->help.c_str());
    }
  } else {
    ImGui::TextUnformatted(def->label.c_str());
    for (const platform::SettingChoice& c : def->choices) {
      ImGui::SameLine();
      if (ImGui::RadioButton(c.label.c_str(), value == c.value)) chosen = c.value;
    }
    note(def->help);
  }
  if (chosen != value) app_.set_setting(key, chosen);
  ImGui::PopID();
}

void Launcher::draw_debug() {
  const std::initializer_list<std::string_view> all = {ui::key::kFrameLog, ui::key::kFrameLogSync, ui::key::kProcessor2D, ui::key::kPauseStep, ui::key::kFrameOverlay, ui::key::kCaptureHotkey, ui::key::kPerfReport, ui::key::kGpuWorkarounds, ui::key::kDumpAssets};
  heading("Debug");
  note("The frame log writes what each frame of the game costs, part by part, a line a frame; at its end, the "
       "average and the 95th percentile of each part. It starts with the game, the next time the game starts.");
  ImGui::Spacing();
  draw_toggle(ui::key::kFrameLog, all);
  ImGui::Spacing();
  draw_toggle(ui::key::kFrameLogSync, all);
  ImGui::Spacing();
  draw_toggle(ui::key::kProcessor2D, all);
  ImGui::Spacing();
  draw_toggle(ui::key::kPauseStep, all);
  ImGui::Spacing();
  draw_toggle(ui::key::kFrameOverlay, all);
  ImGui::Spacing();
  draw_toggle(ui::key::kCaptureHotkey, all);
  ImGui::Spacing();
  draw_toggle(ui::key::kPerfReport, all);
  ImGui::Spacing();
  draw_toggle(ui::key::kGpuWorkarounds, all);
  ImGui::Spacing();
  draw_choice(ui::key::kDumpAssets, all);
  const std::filesystem::path dumps = debug::dump_folder(app_.user_data);
  if (!dumps.empty()) {
    ImGui::TextWrapped("The dumps: %s", utf8(dumps).c_str());
    if (button("Open the dump folder")) {
      std::error_code made;
      std::filesystem::create_directories(dumps, made);
      open_folder(dumps);
    }
    explain("Open the folder the dumped textures (textures), sounds (sounds) and music (music) are written to. "
            "They are made from your ROM: keep them to yourself, and do not attach them to an issue.");
  }
  ImGui::Spacing();
  const std::filesystem::path file = frame_log_path();
  ImGui::TextWrapped("The frame log: %s", utf8(file).c_str());
  std::error_code ec;
  if (!std::filesystem::exists(file, ec)) note("There is none yet.");
  if (button("Open the frame log's folder")) open_folder(file.parent_path());
  explain("Open the folder the frame log is in, next to the program. Send bright-dawn-frames.csv with a report "
          "on how the game runs.");
  ImGui::TextWrapped("The performance report: %s", utf8(perf_report_path()).c_str());
  explain("Written when the game ends, with the performance report on. Paste it to Claude or attach it to an issue: "
          "it holds no ROM data, pictures, game text, names or paths.");
  if (const std::filesystem::path log_file = log::file_path(); !log_file.empty()) {
    if (button("Open the log folder")) open_folder(log_file.parent_path());
    explain("Open the folder the run logs are in. The newest log is this run's.");
  }
}

}  // namespace bd::app
