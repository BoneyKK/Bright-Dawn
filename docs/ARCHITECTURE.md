# Architecture

This describes the module structure and records the decisions made so far.
Every module below exists; where one is meant to do more than it does, its row says what is to come. Modules are added when there is working
code to put in them, not before. What works is in [STATUS.md](STATUS.md).

## Data flow

```
 user's ROM
     |
     v
 +-------+     +-----------------+     +------------------------------+
 |  rom  |---->|  recompiler     |---->|  game module (generated C,   |
 |       |     |  (offline tool) |     |  built on the user's machine)|
 +-------+     +-----------------+     +------------------------------+
     |                                          | calls
     v                                          v
 +--------+   +------+                 +-----------------+
 | assets |<--| mods |                 |     runtime     |  guest memory,
 +--------+   +------+                 |  (SDK replaced) |  threads, files
     |                                 +-----------------+
     |                 +----------+------------+-----------+
     |                 v          v            v
     |             +-------+  +-------+   +---------+
     +------------>|  gfx  |  | audio |   |  input  |
                   +-------+  +-------+   +---------+
                       |          |            |
                       v          v            v
                   +--------------------------------+
                   |            platform            |
                   +--------------------------------+
```

Between `runtime` and `gfx`, `audio` and `input` stands
`nds`, the model of the console: the game's own copy of the SDK runs as
translated code on it, rather than being replaced function by function, as
was first planned.

## Modules and their boundaries

| Module | Responsibility | May depend on |
| --- | --- | --- |
| `core` | Errors, byte access, checksums, the log | nothing |
| `debug` | The frame log: each moment of a frame given to one part, and the file it is written to | `core` |
| `platform` | Files, paths, windowing, devices, the settings file, crashes noted in the log | `core` |
| `rom` | The only code that reads the user's ROM: validation, file system, decompression | `core` |
| `assets` | Decodes original formats into neutral descriptions: screen-sized pictures, as the menus' backgrounds are kept, and the game's font; 3D texture sets, models, skeletal animations and sampled sounds, and their export as PNG, glTF and WAV (built, in a library of its own, `bd_game_files`, for `bdtool`); sequences; asset identifiers; cache in the user data directory (to come) | `core`, `rom`; `bd_game_files` also `nds`, whose texture, wave and 3D command decoders it shares, and `gfx` for PNG |
| `mods` | Files of the player's in place of the game's: the mods' folders and what they say of themselves, their order, and the cartridge's file table and address space with their files in it; PNG pictures for the textures in them (built). Replacements for other assets in common formats (to come) | `core`, `rom`, `assets`, `gfx` (the PNG reader) |
| `tools/translator` | Offline: machine code to C++ (Python). The owner's translator, with the changes listed in its README | nothing in `src` |
| `runtime` | What the translated game calls: the dispatcher and the fallback interpreter. Knows nothing of the DS beyond its processor | `third_party/skyemu` |
| `nds` | The console around the processor: memory map, system coprocessor, hardware registers, BIOS calls, interrupts, a stand-in for the second processor and its sound program, the 2D and 3D engines drawn by the processor, and what the graphics hardware needs to draw them in their place (built) | `core`, `rom`, `runtime`, `debug` (the frame log) |
| `gfx` | Where the DS's screens go in a window and how they are scaled, their pixels for the window system, PNG files (built). The renderer on the graphics hardware is in `app` (`hardware_3d`, `shaders`) | `core`, `third_party/stb` |
| `audio` | The mix the device plays (48,000 a second, floating point), the change of rate, replacement music: Ogg Vorbis files with loops of their own in place of the game's sequences, which are told by name from the ROM's sound archive (built). The sequences themselves are played by the stand-in for the second processor's sound program, in `nds` | `core`, `rom`, `third_party/stb` |
| `input` | Which keys and controller buttons press which of the DS's, scripted input (built); replacements for touch (to come). The devices themselves are read in `app`, through SDL | `core` |
| `game` | What Bright Dawn knows of the game's own objects in memory: Start skips the story at the start of a new game, and the left stick walks at any angle (built) | `core` |
| `ui` | What the settings book and setup screens show and keep, without drawing it: Bright Dawn's settings, each described once; following the game builder; the check for updates, the music pack's link, the save's summary, the filled-in problem report (built) | `platform`, `gfx`, `input`, `assets`, `nds` |
| `app` | The window program: the setup, the launcher, the settings book and the pause menu drawn with Dear ImGui (the launcher in the look of the game's menus, from the ROM), the game's screens and the drawing of 2D and 3D by the graphics hardware, the sound handed to the audio device, the game builder run and followed (built) | everything above, SDL 3 |

Rules that keep game logic independent of presentation:

- The game module, `runtime` and `nds` never include a graphics API header.
  `nds` hands over a description of each frame: the 3D scene as triangles and
  textures (`nds/hardware_scene.h`), what each line of the 2D engines was drawn
  with (`nds/frame_2d.h`), how a display capture is made, and which screen shows
  what (`nds/display.h`). `app/hardware_3d` draws from it.
- `rom` is the only module that knows how a ROM file is laid out. (Assets asked
  for by identifier come with `mods`.)
- Dependencies point downwards in the table; `core` depends on nothing.

## The boundary between translated code and the runtime

The translated game code sees the machine only through a narrow interface: a
processor state it passes to every function, memory reads and writes, a
dispatcher for calls to addresses known only at run time, and hooks for system
calls and coprocessor access. `runtime` implements that interface. This is the
seam that keeps game logic independent of everything else: nothing above it
knows about ARM, and nothing below it knows about windows or graphics APIs.

How the runtime executes translated code, including what happens where there
is no translation, is described in FALLBACK_INTERPRETER.md. In short:

- **Translated code first.** An address with a translation always runs
  natively. An interpreter runs everything else and hands back at every call
  or jump to a translated function.
- **Native frames are disposable.** Translated code keeps all state in the
  processor model and guest memory, and every call site records what it is
  waiting for. Control can therefore leave and re-enter native code by any
  route, including a switch to another stack, and the runtime picks up
  correctly.

- **Calls that never return.** The game uses `bl` as a long jump in places:
  a call whose callee goes on elsewhere and never comes back. Each such call
  leaves a call site waiting, and a native frame under it, without end; in
  a few minutes of play they reach thousands, more than the 1 MB a Windows
  program's main thread has by default. When more than
  `Machine::kDeepestNesting` (1024) call sites wait above the outermost run,
  the runtime lets go of all of them as for a jump out, and execution goes on
  at the address it was going to, in the run the letting go ends in (the
  outermost, or one at its depth that a computed jump began). A call site let go of that is
  returned to after all is met as a return elsewhere, and execution goes on
  there, so nothing the game does changes. The program's main thread also
  has 16 MB of stack on Windows, as on Linux, and so has the thread the
  game runs on with *Worker threads* (docs/DEVELOPMENT.md, "The thread
  model").

- **A translation stands for particular bytes.** Several overlays are
  translated for the same address. The runtime uses an overlay's translation
  only while the bytes it was made from are in guest memory, so it follows
  whatever the game's own loader does without knowing anything about it.
  The main program's code is held to the same rule: the game changes some
  of it as it runs (an instruction in fast memory becomes a branch). A
  write to translated code sets a mark of that function, which it tests
  first (one load and compare), as translated code calls it directly; while
  set, it is interpreted.

- **Interrupts.** Translated code cannot be interrupted at an arbitrary
  instruction: it does not keep the program counter. It polls instead, where
  the translator knows the address of the next instruction and the whole
  state is in the processor model: before each backward branch (every loop),
  after writes to the system coprocessor (which can wait for an interrupt)
  and to the status register (which can unmask one). The runtime also takes
  one before a call or jump it resolves, and after a BIOS call. The poll is
  one load and compare (`ds::poll`) while nothing is requested. Taking it,
  the runtime enters IRQ mode and runs the handler, interpreted or
  translated, as if a call site waited for its return to the interrupted
  instruction; a handler that switches threads goes elsewhere, and the
  waiting native frames are given up as for any other jump out.
- **Time.** Translated code counts the instructions it runs (`c.executed`,
  added at each place code is entered: the start of a function and each
  branch target), and the runtime turns them into console time at its next
  request: a memory access, a call it resolves, a BIOS call. A BIOS call that
  runs as code (the ones that wait for an interrupt) is run until it returns,
  from translated code as from interpreted.

## How the three headline features attach

**Single screen.** Not built yet: today the player chooses to show both screens
or the touch screen alone (F9), and the game's situation changes nothing. The
plan: the frame description keeps the two DS screens separate and labelled. A
presentation stage applies a *layout profile* chosen by the current game
situation (field, battle, menu, dialogue, two-screen cutscene). A profile says
which screen fills the viewport and what becomes of the other one: an overlay,
a panel opened on demand, or a natively drawn replacement. Profiles are data
plus a small amount of code; the game logic is not modified to know about them.
Identifying the current situation requires per-revision knowledge of the game's
state, supplied as symbol data.

**Resolution and widescreen.** 3D geometry reaches the renderer as polygons,
not pixels, so it can be rasterised at any resolution. The first widescreen
(Settings, Graphics, *Widescreen (3D)*: 16:9 or 16:10; graphics hardware only)
changes no game code: the geometry engine builds each frame a second time
(`GeometryEngine::set_wide`), with polygons drawn with perspective cut a little
past the wide picture (x = ±3/2 w at 16:9, ±27/20 w at 16:10) instead of ±w,
and the hardware scene is drawn from it wider (a third at 16:9, a fifth at
16:10), x times 256·scale / width in the vertex shader so that the DS's screen
is the exact middle. Every widened size comes from one value, the aspect
(`nds::WideAspect`). Orthographic polygons (HUD, message boxes) are cut and
placed as on the DS. The compose pass puts the 2D picture in the middle; at the
sides the 2D layers go on where they have something to show there
(`DisplayEngine::set_sides`), and the HUD is moved to the wide edges
(`nds::WideHud`). The frame the game reads (counts, limits) is the DS's. The
game leaves out models by the hardware's box test and position test, whose
answers are given for a view a little past the wide one, so that models at the
sides are sent too; what it leaves out by other means can still appear late.
DEVELOPMENT.md has each rule.

**Graphics compatibility.** Where a DS feature is bound to its resolution or
hardware (display capture, blending, edge marking, anti-aliasing), the program
has a version of its own for higher resolutions and widescreen, used only while
a setting needs it; the DS's way stays as the reference at 1x. They are listed,
with how each differs from the DS, in
[DEVELOPMENT.md](DEVELOPMENT.md#using-bright-dawn), "Rendering functions of our
own".

**Mods.** Built: files of the ROM's file system and of its archives,
replaced in the console's cartridge, and textures in them by PNG pictures of
the same size ([MODS.md](MODS.md)). Planned beyond that: `assets` gives
every original asset a stable identifier (ROM path, index within its container, and a content hash). `mods` is an ordered stack of
packs that may supply a replacement for an identifier; lookup falls through to
the original. Packs are directories with a versioned manifest; they contain
data only, never executable code. Textures are images, models are glTF 2.0
with a mapping file for skeleton differences, music is audio files with loop
metadata.

## Decisions

| Decision | Reason |
| --- | --- |
| C++20, CMake | The recompiler's output is C; C++ is the common language for the surrounding runtime and for the graphics, audio and windowing libraries likely to be used. |
| Third-party code kept to a minimum | SkyEmu's `arm7.h` (MIT) is the fallback interpreter, chosen after comparing six candidates on licence and fit and then proving it on the test corpus. Each later dependency is assessed the same way. SDL 3 (zlib licence) is the window, input and sound layer: a pinned release, downloaded and checked against its hash by the build. Only the window program (`src/app`) uses it; `gfx`, `input` and `audio` hold the rules that need no window or device, and are tested without one. stb_vorbis (public domain or MIT) decodes the replacement music: one file without dependencies that seeks to an exact sample, behind `src/audio/vorbis_file.h`. |
| The interpreter sits behind a C interface of its own | Nothing but one wrapper file includes the third-party header, so the interpreter can be replaced without touching the runtime. |
| The translator stays in Python | It is the owner's tested code and runs once, offline. Rewriting it would discard its test history for no gain. |
| Errors as values (`Result<T>`) in parsers | Input is untrusted and failures are expected; callers must handle them. |
| Every read of ROM data is bounds-checked | A malformed or malicious file must produce an error message, not a crash. Enforced by the damage tests under AddressSanitizer. |
| In-house test harness | A few dozen lines; avoids a dependency this early. |
| Extracted data goes to the user data directory | Keeps game data out of the repository and out of the install directory. |
| Screens: sharp pixels with smooth edges; textures of 3D scenes smoothed only if asked | Nearest scaling makes some DS pixels a window pixel wider than others at sizes that are not whole numbers; bilinear scaling blurs the HUD and text. By default each screen's picture (the console's, or the graphics hardware's at N times the resolution) is enlarged nearest to the next whole multiple of itself at or above the window's scale, and that is scaled bilinear to the window (gfx::ScreenFilter::SharpSmoothEdges, gfx::enlarge_factor): crisp blocks of one size, with their edges mixed over one window pixel. Nearest (Sharp) is what melonDS shows with its filter off: blocks one window pixel apart in size, nothing mixed. Two draws per screen, both on the graphics hardware. A picture of the graphics hardware made larger than the window shows it (8x shown at 3x) is instead made smaller by averaging all the pixels each window pixel covers (shaders/resolve.frag): bilinear filtering takes four, and would leave the edges stepped. Plain bilinear and nearest remain choices. Smoothing textures (bilinear) is a separate choice for the 3D scenes and is done in the 3D renderer, before the screens are put together, for polygons drawn with perspective only: a polygon whose w does not depend on where its corners are was drawn with an orthographic projection, which is how a game draws a HUD in 3D. Textures whose texels are there or not keep hard outlines (a pixel is drawn where at least half of what it mixes is there). |
| The settings are described once | Each setting (key, chapter, label, help, kind, values, default) is described in `ui/game_settings.cpp`. The settings book, the settings file (a commented text file a person can edit) and the checks on values are all made from the descriptions, so a new setting needs no screen work. The command line changes settings for one run only, without saving them. |
| Dear ImGui for the program's own screens | MIT licence, kept in the repository like SkyEmu's core, with its SDL 3 backends: widgets, keyboard and controller navigation and text input that work everywhere SDL does, drawn with SDL's renderer. The look of the book is a matter of style and drawing on top of it; the settings and the builder are kept apart from it (`ui`), so the screens can be redrawn without touching them. |
| Every run writes a log | A player's problem has to be traceable afterwards: a log in the user data directory, a line per event with wall-clock time and time since start, written out at once so that it ends with what happened last even when the program crashes, which is noted in it. The last ten runs are kept. The builder writes everything it and its programs print to `build.log`. |
| The game builder runs on the player's computer, from the package | The translated code is the game's own, so it is made where the ROM is. The package carries the translator and the headers the translated code is compiled with (`builder/`, no game data); `bright-dawn --extract-code` reads the code out of the ROM. Nothing has to be installed: the compiler (Zig 0.16.0's Clang, from the Python Package Index) and, on Windows without Python, Python 3.13 (from NuGet) are downloaded for the build at pinned versions, their SHA-256 checked, into a temporary folder deleted afterwards with all the build made. The launcher follows its steps and output; closing its standard input stops it and every program it started. |
| The game is built once before the launcher opens | The setup asks for the ROM and builds the game library for this version, and only then opens the launcher; after an update it asks again. It is in the program's own look: nothing of the game is shown before the game is built. A ROM given on the command line still plays at once, interpreted if not built, for development. |
| The launcher looks like the game's own menus, from the player's ROM | Bright Dawn carries nothing of the game: the page of the list of saves (the first page, with Play and what the save holds, `ui/save_summary.h`), the settings menu's background, parchment strips and title ribbon, the travel journal's parchment and the menus' font (NFTR, `assets/font.h`) are decoded from the ROM when it is chosen and held in memory. The pictures are enlarged by whole numbers and drawn with linear filtering, as the screens are; the launcher's window has their shape (4 by 3, a whole multiple of 256 by 192 that fits the display) and is not resized. The font is drawn at whole multiples of its pixels, outlined in black on wood and plain on parchment; its full-width punctuation is set close for Latin text. Buttons and the message bar take the menus' colours. Without a ROM the launcher keeps ImGui's own look. |
| Vulkan first, the system's renderer after | SDL's GPU renderer on a Vulkan device draws the window where the computer has Vulkan (else SDL's Vulkan renderer); where neither can be made (no driver, no device), the window is made again for the system's own renderer (Direct3D 11 on Windows), and the log says so. |
| 3D scenes on the graphics hardware, for speed rather than exactness | Where the window is drawn through SDL's GPU API, the game's 3D is drawn by the graphics hardware on the same Vulkan device, at a whole number of times the DS's resolution (`app/hardware_3d.h`). The program still turns each frame's polygons into triangles where it would draw them, and decodes each texture once by its contents (`nds/hardware_scene.h`): a tenth of the processor time of drawing them. The main engine's screen is put together without the 3D layer, each pixel where the 3D layer would be on top marked with how it would be mixed there, and each pixel of a layer that the game blends with the 3D layer just below it (as a glow over the field) left unblended and marked with the two weights, for the graphics hardware to blend; the graphics hardware draws the scene with a depth buffer (and a stencil buffer for the rule that a translucent polygon is not drawn twice over itself, and for shadow polygons: a run of masks marks where it is hidden, a shadow unmarks the pixels of its own polygon number and is drawn where marked, as the processor draws them) and puts it in where marked. Fog is drawn by the processor's sums: the scene pass also writes each pixel's depth and whether every polygon drawn on it takes fog, and the pixel is mixed with the fog colour. Outlines (edge marking) and anti-aliasing cannot be drawn from triangles: on the DS an outline pixel is half its edge colour and half the pixel's second layer, what was behind the polygon there, and which pixels are edges and what that layer holds follow from the DS's spans, which pixels a shared edge gives to both polygons, and the order drawn. So at 1x the polygons are drawn once more as the DS draws them, by two compute shaders (`app/shaders/raster.comp`, `finish.comp`): the processor's `draw_polygon` and `finish_line` followed step by step, two layers a pixel, and every pixel of the scene is taken from there, so the 3D is the processor's, pixel for pixel, which tests check on a Vulkan device (Mesa's software one will do). Above 1x the compute shaders are not used: at 4x they cost many times what the triangles do (a whole graphics card), and their outlines, drawn by the DS's spans, did not meet the triangles' edges. There the scene pass also writes the number of the opaque polygon on each pixel, and the outlines are drawn from the triangles' own pixels, in the game's edge colours, as wide as a DS pixel (or one pixel, as chosen). The scene pass also marks each opaque pixel on its polygon's edge, as the DS does: where a side of the polygon (the corners say which sides of a triangle are the polygon's, not cuts inside it) is less than half a DS pixel away. A small pass (`edges.frag`) finds the edges, a bit a pixel, 16 pixels to each of its own: an opaque pixel on its polygon's edge next to one of another number that is further away, so on the nearer of two groups only, never inside one, and not along the cut where two models go through each other; a gap narrower than a DS pixel inside a model, or a sliver of what is behind narrower than a DS pixel between two polygons, is not taken for an edge. A second (`nearby.frag`) marks the blocks of 16 by 16 pixels with an edge within reach. A third (`outline.frag`), once for each new scene, has each pixel of an opaque polygon in such a block look along the lines within reach for the nearest edge of its own number, and writes the edge colour and how far the pixel is within the width (soft on the inner side, so the line is as wide on every side and its slopes are smooth) into a target of its own; when the screen is put together (`compose.frag`, each frame), that is mixed over the scene's pixel, then fog and brightness. The passes are drawn only where the opaque polygons are and the screen shows the 3D, and the work grows with the pixels, not with the square of the scale. The game's anti-aliasing is left out above 1x; MSAA, a setting, can smooth the edges in its place. Polygons drawn as outlines only are left out. A display capture is made by the graphics hardware too, at its resolution, whatever it takes (the main engine's picture or the 3D alone, a bank, or two blended, as 3D on both screens and the trail behind what moves in battles use) and wherever it goes in its bank, at 1x five bits a colour part and blended in sixteenths, as video memory keeps it (above 1x and in widescreen eight bits): the capture in memory, which the game can read back (as a texture or a background, as the start of a battle does), holds the 3D picture as the processor draws it in such a frame, put in as the scene would be (where the 3D goes, the lowest bit of each colour part tells it from the captures before), the graphics hardware keeps its own copy at the higher resolution, laid out as its bank, a capture that reads a bank holding one of these reads that copy, and each screen is marked where it shows a capture completed in an earlier frame and still in its bank, under the 3D layer too where the screen has the scene (as behind a message box the game draws in 3D), so that the copy at the higher resolution is shown there (`nds/display.h`). The program's own drawing stays where the graphics hardware cannot be used, and when chosen; the frames it draws then are counted, by reason, at the end of the not-native log. |
| The 2D engines on the graphics hardware, as the processor draws them | With the 3D drawn by the graphics hardware, so are the two 2D engines' pictures: a shader (`app/shaders/engine2d.frag`) does for each pixel what `DisplayEngine::draw_line` does for a line, step by step (backgrounds of each kind, sprites, windows, blending, brightness, the marks for the 3D scene). The processor only records, at the end of each line, the registers the line is drawn with, and a copy of palette and sprite attribute memory where it changed (`nds/frame_2d.h`). Video memory goes up as it is when a frame begins, only the pages of 16 KiB written since; then, at each line, the blocks of 256 bytes that changed since the line before, in the pages the engines read: this game writes a map's row in video memory in the horizontal blank before each line. So the pictures are the processor's, pixel for pixel, which a test checks on random frames and `--check-2d` in the game, and the processor's part of the 2D costs about a tenth of drawing it. The processor still draws an engine whose picture it needs: the main engine in a frame with a display capture, and both while a recent capture of the graphics hardware may be on a screen. |
| A crash or a hang is told in the log with where it happened | A crash's line names the signal or exception, the address read or written, the module and offset in the program, and the address in the game's code last entered; a stack overflow is caught on a stack kept for it. A watch thread notes when the game has not finished a frame for 10 seconds, and when it goes on. |
| The translated game is a library the program loads | One program for players, whether built or not, and no compiler of the program's own needed: the library (`bright-dawn-game.dll`/`.so`) may be compiled by another compiler than the program, so what passes between them is plain C (`src/runtime/game_library.h`): the program hands over the functions translated code needs, the library answers with its table and what it was built for. Sizes, an offset and the version are checked before any of it is used; a library built for another version is not. It exports one symbol. |
| The game's logic steps at the original rate; what is shown follows real time | The game's code, translated or interpreted, advances one fixed step per console frame (about 59.83 a second) and counts frames for its timers, physics and animations: feeding it variable time would mean rewriting each of its systems and would change how it plays. Presentation is decoupled instead (`platform/frame_clock.h`): real elapsed time (the delta) goes into an account, a console frame is run for each whole step in it, and pictures are shown at the screen's own refresh, with the fraction of the next step that has passed. That fraction is what a renderer needs to interpolate between a scene's last two states: the way to show the 3D of both screens, which the DS draws for one screen a frame (30 a second each), 60 or more times a second. |
