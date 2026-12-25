# Development

How Bright Dawn is built, packaged and released, and how its tools are used.
Players do not need any of this: they download a pre-release (see the
[README](../README.md)).

## Pre-built packages

Every change is built and checked, but nothing is published by a push, not
even to `main`. A pre-release is made only when the owner asks for one: on
GitHub, *Actions*, *CI*, *Run workflow* on `main` (a `workflow_dispatch`
run). That run builds and checks `main` as a push does; if every check
passes, its release job publishes the packages it built on the repository's
Releases page, for Windows and Linux (64-bit), tagged `vX.Y.Z-pre.N` with the
run's number. A run asked for on another branch is checked, not published.
Builds that are not published say `dev` in their version. A package holds what a player needs and nothing else:
`bright-dawn`, this project's licence, the licences of the third-party code
built into it (`licenses/`), and `builder/`, with which the launcher builds
the game library (see below): the translator and the few headers the
translated code is compiled with. No ROM, no game data, and none of the
tests, developer documents or tools beyond the builder's.

A pre-release's description starts with the state of the project
(`.github/release-state.md`: whether the game is playable, and what does not
work yet), then lists the big changes since the last pre-release, then how to
start (`.github/prerelease-notes.md`). `tools/release/release_notes.py` writes
it from the commits since the last pre-release's tag: each `Release-Note:`
trailer of a commit is one entry, a commit without one is listed by its
subject, and one with `Release-Note: none` is left out. Every run of the
checks shows in its summary the description a release made from it would
get; the changes listed are those since the last pre-release, however many
pushes to `main` there were in between.

## Using bright-dawn

Start `bright-dawn` without anything else. The first time, and again after an
update, it opens the setup, in the program's own look: choose your ROM (it is
remembered), and build the game from it (next section), following the build's
log. Then it opens its launcher, in a 4 by 3 window that is not resized: its
pages are listed down the left of its wooden board: Play, Build (building
the game again), Settings, Mods ([MODS.md](MODS.md)), Updates, Log (where the
log is) and Debug. Play,
the first, shows what your save holds (name, level, time played, coins) and
the ROM, each on a strip of parchment, and the Play button below them;
Escape, or a click on the message bar, opens the settings. Every page is on
the game's settings menu (its wooden board, title ribbon, parchment strips
and message bar, the travel journal's parchment), and works with the mouse,
the keys and a controller: the arrow keys or the pad go between the list of
pages, the page and the message bar, starting on Play; Enter or the
controller's bottom button chooses. The pictures and the game's font are read from your ROM; nothing
of the game comes with Bright Dawn. Started with a ROM, it plays it at once,
built or not:

```bash
build/bright-dawn path/to/your-rom.nds
```

| Input | DS |
| --- | --- |
| Arrow keys | The +Control Pad |
| X, Z, S, A | A, B, X, Y |
| Q, W | L, R |
| Enter, Right Shift | Start, Select |
| Left mouse button on the touch screen | The stylus |
| A controller | By position, as on the DS: the right face button is A, the bottom one B, the top one X, the left one Y; the shoulders and triggers L and R; the pad the directions, and the left stick too (on the field it walks, see below) |

These are the defaults. Settings, Controls binds another key or controller
button to each DS button: click the binding, then press the key or button.

*Left stick: analog walking* (Settings, Controls; on by default): on the
field, the left stick walks in any direction, from the game's walk to its
run by how far it is pushed (a dead zone of 20%, the run at 90%). It uses the
game's own walk to a point, the walk a touch leaves behind
(`src/game/stick_walk.h`). Where the game's field control does not run (menus,
text boxes, events, battles) and on a ladder (the climb reads the d-pad;
a walk to a point would take the character back down) the stick is the
d-pad; on a ladder a stick within 45° of straight up or down is pure Up or
Down. A climb starts only when the character, held against the ladder,
faces straight at it, and the game shows no ladder before that: so a stick
within 30° of straight up or down that is held against something (the
character stopped, or sliding along it, for two of the game's frames) walks
straight up or down, as the d-pad does, until the stick leaves that cone,
is let go, or the walk goes freely again. A stick a little to one side then
climbs, and does not slide past the ladder; the cost is that against a wall
such a stick stops, as the d-pad does, and slides along it only when pushed
more than 30° to the side. The d-pad, keys and the
stylus win over it; B with it runs. Its limits: the slowest pace is the
game's walk; another button held (A, for example) stops the walk while it is held,
as in the game; the European release (BO5P, version 0) only, with
others the stick is the d-pad. `--stick X,Y@F[-L]` pushes it in a scripted
run (percent, -100 to 100).

Escape, or a controller's guide button, pauses the game and opens its menu:
continue, the settings, report a problem, back to the launcher, quit. F11 or Alt+Enter switches
full screen, Tab puts the screens side by side or one above the other, F9
shows the touch screen alone or goes back (a binding of Settings, Controls), F12
switches between whole-number scaling and filling the window. The title bar
shows the game's frames a second (the console's rate is 59.83) and the
pictures shown a second.

*Screen filtering* (Settings, Display) says how the screens are scaled to the
window. By default each DS pixel stays a crisp block, every one the same size,
with the edges between them softened over one window pixel: the look of
melonDS's display. The screen is enlarged without smoothing to the next whole
multiple of its size, then smoothed (bilinear) down to the window, both by the
graphics hardware. A picture of the graphics hardware made at more pixels than
the window has for it (8x in a 1080p window) is made smaller by averaging the
pixels each window pixel covers, for smooth edges without stairs.
*Smooth* is plain bilinear, *Sharp* plain nearest. The
textures of 3D scenes are separate: sharp, as on the DS, unless *Textures in 3D
scenes* (Settings, Graphics) is set to Smooth (bilinear: four texels mixed)
or N64 (3-point: the N64's filter, three texels mixed), with the processor or
the graphics hardware, each texture wrapped as it asks and never mixed with
its neighbours in the atlas, nor across a polygon's seam (below); polygons
drawn without perspective, as a game draws its HUD in 3D, keep their texels
either way.

The settings are kept in `settings.txt` in the per-user data directory
(`%LOCALAPPDATA%\BrightDawn` on Windows, `~/.local/share/bright-dawn` on
Linux), a text file with each setting described. Every run writes a log to
`logs/` there, keeping the last ten (*Logs kept*, Settings, Log): the system, the settings, what was done
and how the run ended, including a crash (where it happened, in the program
and in the game's code) or the game not finishing a frame for 10 seconds.
With the built game, `logs/not-native-` and the same time lists where the
game's code ran in the interpreter instead of natively, the most
instructions first, with the instruction and why (no translated code starts
there, or its overlay was not in memory): the places still to work on. At
its end it counts the frames whose 3D the graphics hardware drew and the
frames the processor drew instead, with the reason. It is
written about once a minute and when the game ends.
Please attach it when reporting a problem: *Report a problem* (the
launcher's Log page, or the pause menu) opens the bug form on GitHub with the
version, system, renderer, game code and built game or interpreter filled in
(`src/ui/problem_report.h`), and the logs folder. `--log-level debug` (or Settings,
Log) records more.

The launcher's *Updates* page says whether a newer release is out. When the
launcher starts, a release build (version `x.y.z-pre.N` or `x.y.z`) asks
GitHub's API for the releases with the system's curl (`src/app/update_check.h`;
the list is read and compared in `src/ui/update_check.h`, which
`bd_tests` checks); a release is newer than its pre-releases, and drafts and
tags without a version are left out. The check is asked once each time the
program starts (`App::update`, kept while the game is played), and is on by
default. curl runs as a process of its own, so the launcher shows at once and
never waits for it; without a network the check fails without a message, with
one line in the log. When one is newer, the first page's message bar says so
and leads to the page, which opens the release's page on GitHub; and a popup
on the first page, in the launcher's look (parchment in a brown frame),
shows the new version, the start of its release notes (`ui::notes_start`:
some lines, without Markdown) and three buttons: *Open the download page*,
*Later*, and *Skip this version*. Skip keeps the version in the settings
(`updates.skipped_version`), and that version, or an older one, is not shown
in the popup again; a newer one is. The popup is shown once per start of the
program (`ui::UpdateOffer`), not each time the first page is shown, and
waits until the first page is. Escape, or the controller's right button, is
Later. Nothing is downloaded or installed but the list, and nothing is sent
but the request. A build from the source tree (`-dev`) does not ask by
itself; *Check now* shows it the newest release. The switch *Check for
updates* (`updates.check`) turns the check at start off.

The sound (`src/audio`) is mixed in 32-bit floating point at 48,000 samples
a second and handed to SDL a frame at a time (`src/app/audio_out.h`). The
console's sound hardware (`src/nds/sound_hardware.h`) puts out 32,728 samples
a second; a windowed-sinc resampler (`src/audio/resampler.h`: 32 taps, a
Kaiser window, its cutoff at 95% of the lower Nyquist frequency) brings them
to 48,000. Two settings choose what is taken from the hardware.
*Sound quality* (`sound.quality`, `--sound-quality`): *Enhanced* (the
default) keeps the mix at full precision; *Original* rounds it to 10 bits,
as the DS does. *Interpolation* (`sound.interpolation`, `--interpolation`):
how the game's sampled sounds go from one sample to the next, in melonDS's
ways (`src/nds/sound_interpolation.h`, adapted from melonDS's `SPU.cpp`,
GPL-3.0-or-later): *None* holds each sample until the next, as the DS does;
*Linear*, *Cosine*, *Cubic* (the default) and *Gaussian* (the SNES sound
unit's filter) go smoothly, by where each channel's timer is between two
samples, one or two samples late. They give the same levels as melonDS from
the same samples (checked against its code on 20 million cases). Original
with None is the DS's own 10-bit output. The 10-bit output, the capture
units (which the game's echo plays back) and every register are the same
whatever the two settings are: the mix for the speakers is made beside them
(`bd_tests`: `sound_enhanced_output_leaves_what_the_ds_makes_as_it_is`). On
the opening's music Enhanced and Original are as loud (RMS 0.142 and 0.137),
with the same envelope. Mixing costs about 0.07 ms a frame; interpolation
about 0.08 ms more with all 16 channels playing. `--record-sound FILE` keeps the
mix (16-bit, 48,000 a second).

Replacement music plays Ogg Vorbis files in place of the game's music. Put
them in the `music` folder in the user data folder (made at start; *Settings*,
*Sound*, *Music folder* opens it), named after the piece
they replace: `SEQ_MAINJ2.ogg` (or `MAINJ2.ogg`, in any case). The log names
each piece of the game's music as it starts ("SEQ_MAP1 (the game's own) on
player 0"), from the names in the ROM's sound archive (`src/rom/sdat.h`); the
sequence the game asks for is told by its events, which are the same bytes as
in the archive (`src/audio/music_replacer.h`). A file loops where its tags
say (`LOOPSTART`, and `LOOPLENGTH` or `LOOPEND`, in samples, as many music
tools write them), or as `music.ini` in the folder says, or else from its end
to its start; the loop is exact to the sample and need not be where the
game's own music loops. `music.ini` can also name other files and set a
volume (`src/audio/music_pack.h` has the format):

```ini
[pack]
volume = 90            ; percent, for every track

[SEQ_MAP1]             ; or [MAP1]
file = overworld.ogg
loop_start = 1:02.5    ; minutes:seconds, 62.5s, or a sample number
loop_end = 3:10
loop = yes             ; no: once, then silence
volume = 80
```

While a file plays, the game's sequence still runs, note for note, at volume
0, so everything the game reads of it (which players play, their ticks, the
variables a sequence sets) is as before. The file starts, pauses and stops
with the sequence, and follows its player's volume and fader (the game's
fades) and the master volume; a sequence that ends by itself (a fanfare) lets
its file play to its end. After a jingle the game plays the music from before
it again and skips it forward to where it was (a command to skip ticks); the
file then goes on from where it was when the game stopped that sequence, not
from its beginning (with no such place, from its beginning). After a battle
the game starts the field music from its beginning, and so does the file.
The game's tempo changes and what it does to single tracks do not reach the
file. A file at full scale plays at its own level
under the player's volume: the game's own music reaches 0.7 to 0.9 of the
console's full scale (RMS about -15 dB, measured on the opening's music),
about what music files are made to. *Replacement music* (`sound.music_pack`,
`--no-music-pack`) switches it off; *Replacement music volume*
(`sound.music_volume`) sets its level. Files are decoded as they play by
stb_vorbis (`third_party/stb`).

The setup page and the launcher's Build page offer the music pack: *Download
the music pack* fetches a ZIP archive of such files from Google Drive and puts
it in the music folder (`src/app/music_download.h`). On the setup page, *Download
the music pack too* (ticked at first, shown while the pack has a link) starts
that download together with the build, where the music folder has no music
in it yet. Playing ends the launcher and with it a download still running, so
*Play* asks first: wait, or play without it. curl downloads it into
`music.download` in the user data folder; Windows's tar, or elsewhere
Python's `zipfile` (or `unzip`), unpacks it there. A second Bright Dawn cannot
download it at the same time (`music.download.lock`, held while the first
does). The music is the folder
nearest the top of the archive with an `.ogg` file or `music.ini` in it. A
music folder with files in it already is kept as `music.before-pack` (then
`music.before-pack-2` and so on: one kept before is never deleted). A web
page in place of the archive (Google Drive's answer when the file is not
shared with everyone, or was downloaded too often) is reported as such, and
so is an archive cut short (`ui::whole_zip`: on Windows curl's exit status is
not known). For the same reason, before the pack takes the music folder's
place, each file it lists is looked for among those unpacked, by its size and
CRC-32 (`ui::UnpackedCheck`): a full disk leaves some short or out. A
connection that hangs ends the download after half a minute, tried three
times (`curl_patience()`); a slow one goes on. The link is `kMusicPackLink` in `src/ui/music_download.h`: a Google Drive share
link (`https://drive.google.com/file/d/<id>/view?usp=sharing`), which is
turned into the file's direct download. It is empty until the pack is made,
and the button then says that the pack is not available yet. Set
`kMusicPackSha256` there too to have the download checked.
`--music-pack-url URL` (a Drive link, `https://` or `file://`) tries a pack
before its link is in.

Mods put files of their own in place of the game's, without changing the ROM:
folders in `mods` in the user data folder (made at start), switched on and off
on the launcher's Mods page, or for one run with `--mods` and `--no-mods`. How
to use and make them, and how it works: [MODS.md](MODS.md).

To find out what makes a frame slow, switch on the *Frame log* on the
launcher's Debug page (or start with `--frame-log`). From the next start of
the game, `bright-dawn-frames.csv` next to the program has a line for each
frame: the time of each part in microseconds (the game's code, the geometry
engine, making the scene, the 2D engines, each upload and pass for the
graphics hardware, the screen filter, present and the waits), which add up to
the frame's time; the polygons, textures and bytes sent; and what the frame
had (3D on which screen, a display capture, outlines, edge smoothing, fog,
the 3D resolution). Its first line names the graphics hardware and its
driver, the window, the 3D resolution, the screen filter and the mode; its
end, the average and the 95th percentile of each column, and the costliest
one. In the normal mode the times are the processor's own: the graphics
hardware's work is waited for where the program waits for it (mostly at
present). *Sync mode* (or `--frame-log-sync`) waits for the graphics hardware
after each of its passes, so that each has its real time, and the game runs
slower. The Debug page opens the folder the file is in
(`src/debug/frame_log.h`).

The Debug page has more tools, all off by default; each starts with the
next game. Its hotkeys are bound on the Controls page (keyboard defaults in
brackets) and work only while their setting is on.

- *Pause and step*: Pause (F5) holds the game after the frame being run;
  Step (F6) runs exactly one DS frame and holds again; Resume (F7) runs on.
  While held, nothing of the emulated machine runs (game code, timing,
  sound, input); only the window is redrawn, so the menu, the overlay and
  the capture hotkey still work (`src/debug/frame_stepper.h`).
  `--pause-at N` holds after frame N; with `--step-count M` it then takes M
  single steps by itself, each shown (and written with `--capture-every 1`),
  and runs on. Without `--step-count` the hotkeys go on from there.
- *Frame overlay*: a few lines at the window's top-left corner, drawn after
  the screens and the `--capture` pictures, never into the game's screens:
  the frame number, the host's time for the last frame, its three costliest
  frame-log parts in ms and the GPU's name (F3 shows or hides it;
  `src/app/frame_overlay.h`).
- *Capture this frame* (F8): writes the picture shown and that frame's
  frame-log row to `captures/frame-N.bmp` and `frame-N.csv` in the user data
  folder (never next to the program or in the repository).
- *Performance report* (or `--perf-report FILE`): at the end, one JSON file,
  `bright-dawn-performance.json` next to the program, that Claude can read
  (`src/debug/perf_report.h`). It runs the frame log's timing without
  writing the CSV; with `--frame-log-sync` (sync mode) the GPU's passes are
  timed too.
- *Known GPU issue workarounds* (on by default): see the known GPU issues below. Off,
  none is applied, to check whether one is still needed.
- *Dump assets* (`debug.dump_assets`: off, textures, sounds or both;
  `--dump-assets WHAT`): writes what the game uses, as it is first used, to
  `dumps` in the user data folder (`src/debug/asset_dump.h`; *Open the dump
  folder* opens it). The files are made from the player's ROM: they stay on
  their computer and never go in the repository or an issue.
  - `textures/<hash>_<w>x<h>.png`: each 3D texture as the polygon renderer
    decodes it for a scene, with its alpha (PNG by stb_image_write,
    `third_party/stb`). With the processor drawing 3D, a scene is made of
    each frame as well, only for its textures.
  - `sounds/<hash>_<rate>hz.ogg`: each sampled sound a sequence's note
    plays, decoded from main memory (8-bit, 16-bit or ADPCM; `src/nds/wave.h`)
    at its own rate, with its loop in `LOOPSTART` and `LOOPLENGTH`. A rate
    below 8,000 is held to a whole multiple of it, for the encoder.
  - `music/<name>.ogg`: each sequence (music, and sound effects that are
    sequences), recorded from the sound hardware's channels its notes are on
    (`SoundHardware::on_channels`), as heard (full precision, with the chosen
    interpolation), at 32,728 samples a second, from its start until it
    stops, at most 5 minutes; silence at either end is cut. It is named as
    in the sound archive, the name a replacement file takes. A sequence
    whose music is replaced plays silently and is not recorded: switch
    *Replacement music* off to dump it. Sounds the main program plays on
    channels of its own, outside sequences, are not recorded.
  Ogg Vorbis files are encoded (quality 0.6) by libogg 1.3.5 and libvorbis
  1.3.7, which the build downloads like SDL (pinned, SHA-256 checked) and
  compiles from their sources (`bd_vorbis_encoder`). A thread of its own
  writes the files, so the game does not wait for the encoders; a file that
  is there already is not written again. Off, the hooks are not set and
  nothing changes.

The overlay, the capture hotkey and the report time the frame as the frame
log does: with one of them on, the frame waits for the swapchain before it
is presented, as with the frame log. With all of them off, the game runs as
before, the same pictures and the same pacing.

The report starts with `"summary"`: a few lines of text, then the verdict.
The sections that follow are `system` (the OS and its version, the processor,
its cores and threads, the memory, the build type and commit), `gpu` (the SDL
GPU backend, the GPU's name, vendor and device IDs, integrated or discrete,
the driver's name and information, its version decoded by vendor (NVIDIA's
10.8.8.6 bits, Intel's 18.14 on Windows, else major.minor.patch, as Mesa and
AMD) and the Vulkan API version, the device-local memory, what SDL reports,
and the fallbacks taken at start with why; on Direct3D 12 and Metal, what SDL
reports only), `known_gpu_issues` (the entries matched and the workarounds
applied), `settings` (scale, 3D resolution, widescreen and its HUD, which
renderer draws the 3D and each screen's 2D, filter, textures, window size,
full screen, vsync and the present mode), then `timing`: for `total` and each
frame-log column the mean, median, 95th and 99th percentile and maximum in ms
and its share of the host's time; the 20 slowest frames with their 3D
screens, renderer path and polygon and vertex counts; the spikes (runs of
frames above 1.5 times the median) with what changed as each began (a
renderer path switch, a new scene, new textures in the atlas, new render
targets, a capture) and the column that grew most; and `gpu_problems`:
device lost, GPU failures, fallbacks and known issues matched, with their
frame. The verdict names the
column with the largest share and the one with the worst 99th percentile,
and says whether the time is the processor's or a wait on the graphics
hardware (or the display, with vsync). The report holds no ROM data, no
pictures, no game text, no user or host name and no path.

To send a report to Claude: switch on *Performance report* (and, for the
GPU's own times, *Sync mode* with the frame log), play the part that is
slow for a minute, close the game, and paste the file (or attach it to an
issue). Say what was on screen.

Known GPU issues (`src/debug/gpu_info.cpp`, `known_gpu_issues()`) is a table
of data: a vendor ID, a device ID range, a part of the driver's name, the OS,
a driver version range (compared as decoded), the problem, and the
workarounds (the processor draws the 2D, or the 3D; vsync on). At start the
running GPU and driver are matched against it; each match is written to the
log and the report, and its workarounds are applied unless *Known GPU issue workarounds*
is off. An entry is added only when a report proves the issue; the table is
empty for now.

Bright Dawn draws through Vulkan where the computer has it, and through the
system's own renderer (Direct3D on Windows, OpenGL elsewhere) where it does
not: *Drawing* (Settings, Display) or `--renderer system` chooses the latter.
The log says which one is used. With Vulkan, the graphics hardware also draws
the 3D scenes, at *3D resolution* (Settings, Graphics; `--3d-resolution`)
times the DS's, by default the least that fills the screen as shown; *3D
drawing* or `--3d processor` has the processor draw them as the DS does,
256 by 192, and it does where the graphics hardware cannot. The graphics
hardware then draws the two 2D engines' pictures too, as the processor would,
except in frames where a display capture needs the processor's; *2D by the
processor* (the launcher's Debug page) or `--processor-2d` leaves them to the
processor, and `--check-2d` has the processor draw them as well and logs the
frames whose pictures differ (and it draws anew each screen that would be
shown again as it is, below, and logs one that has changed). Either way the 3D layer is moved across by
background 0's scroll (BG0HOFS, nine bits with a sign; its scroll down does
nothing), line by line, as the DS moves it (GBATEK; melonDS's
`GPU3D::GetLine`): the 3D picture is 256 pixels of a ring of 512, so a
screen pixel x shows the picture's x + scroll where that is 0 to 255, and
the 3D layer is empty elsewhere (the layers under it show), never repeated.
The processor moves its picture so (`DisplayEngine::draw_3d`, and in a
capture of the 3D, `Display::capture_line`); the graphics hardware moves its
scene so in `compose.frag` (`scrolled()`), the scroll of each line kept by
the main engine as its lines are drawn or recorded
(`DisplayEngine::scroll_3d`, `Display::ScreenFill::scroll_3d`,
`CaptureRecipe::scroll_3d`), scale times as many of its pixels above 1x. In
widescreen the wide scene moves whole (see *The 3D layer's scroll in
widescreen*, below). In the scenes looked at (the opening, the field and a
battle on the cave save; Saha Town, the world map and a battle with
Psynergy on the Saha Town save) the game never moves the 3D layer (the
register was logged on each line); the one function of its code that
writes the register by its address (0204FD7C) is called only by the event
scenes of overlays 80, 82 and 84, to set it to 0. Above 1x,
*High-resolution coordinates* (Settings, Graphics; on by default) places
vertices between the DS's pixels, as the geometry engine computes them, so
that slowly moving models do not jump from pixel to pixel; polygons drawn
without perspective (message boxes, menus) stay at whole DS pixels, so that
their parts still meet. *Outlines*
(Settings, Graphics; `--edge-marking`) sets the outlines the game asks for
around 3D models (edge marking), in the game's colours: *Original
thickness* (`original`, the default) keeps them one DS pixel wide, so N
pixels wide at N times the resolution; *1 pixel* (`pixel`) makes them one
pixel wide at any resolution; *Off* (`off`) leaves them out. Above 1x they
are drawn from the triangles' own pixels, as wide on every side and soft on
their inner side, and the game's smoothing of polygon edges (anti-aliasing:
the DS blends a polygon's edge pixels by how much of them it covers) is
left out. *Anti-aliasing* (Settings, Graphics; `--anti-aliasing`: `off`,
the default, `msaa2`, `msaa4` or `msaa8`) smooths those edges in its place
with MSAA, above 1x and in widescreen (at 1x without widescreen the DS's own
smoothing is drawn, as the game asks): the scene is drawn a second time,
into targets with 2, 4 or 8 points a pixel (`msaa_colour_` and the rest in
`hardware_3d.h`), whose colours are resolved (averaged) into the scene's
colour target. The depths and polygon numbers stay as the first pass draws
them, one point a pixel, so fog and outlines are as without it; that pass
leaves out the colour (`scene.frag` with `NO_COLOUR`). The numbers' alpha (1
where an opaque polygon is drawn) is resolved too, into `coverage_`: how
much of each pixel opaque polygons cover; and their blue (1 where anything
of the scene is, translucent polygons too): how much of it the scene covers
at all. Compose puts a pixel that opaque polygons cover in part over the 2D
below it by as much as the scene covers (`covers()` in `compose.frag`),
where the DS's rule would put a pixel of the 3D in whole, so that a model's
edge is smooth over a 2D background too, and the 2D does not show along an
edge with something translucent behind it. A device without the count asked for gets the
nearest it has (a software Vulkan device has 4x alone), and the log says
so. Where MSAA's targets do not fit in the graphics memory, the scene is
drawn without it, with a line in the log, until the scale, the aspect or the
setting changes. The 2D stays sharp. In battles the 3D reaches the screen through display
captures, which the graphics hardware makes and keeps at the resolution it
draws at (only the copy in video memory, for the game to read, is the DS's).
MSAA is resolved before a capture is made, so its edges are as smooth as on a
screen that shows the scene itself: `bd_gpu_tests` checks it with a made-up
scene shown through the trail's captures, at 2x, 4x and 2x widescreen, and
with the 3D captured alone and under a layer that fades into it. An outline
stays stepped on its outer side, in battles as elsewhere: it is found from
one point a pixel, and past it a pixel the model covers in part shows the
model's colour. Nobody has yet looked at the game's own battles with MSAA.
*Widescreen (3D)* (Settings, Graphics: *Off*, the default,
*16:9* or *16:10*; `--widescreen` for 16:9, `--widescreen 16:10` for
16:10) shows the touch screen (the bottom screen) with the 3D scene at that
aspect with the graphics hardware: the scene goes on 43 DS pixels further
on each side at 16:9 (342 across), 26 at 16:10 (308 across, for screens
of 16:10 such as the Steam Deck's), the 2D picture stays 256 by 192 in the
middle, and the top screen always stays 4:3 (also when the game puts its
3D scene there); the stylus touches the
middle (and the HUD's moved icons, below). A settings file of an older
version that has the setting `on` is read as 16:9.
Every widened size and test comes from the one aspect value
(`nds::WideAspect`): a side is a whole number of DS pixels at every scale
(`side_columns`, the aspect's exact side rounded up: 43 at 16:9, 26 at
16:10), so the picture is 256 plus two sides across times the scale (342
and 1368 at 1x and 4x at 16:9, 308 and 1232 at 16:10), the DS's 256
columns are its middle pixel for pixel as at 4:3, and an element at the
DS screen's edge moved by a side is at the wide screen's edge exactly (an
aspect a little wider than 16:9 and 16:10, by less than one DS pixel at
each side); the views of the box test, the position test and the cut are
an eighth past the picture (1539/1024 of w at 16:9, 693/512 at 16:10; the
picture shows 171/128 and 77/64). The processor draws 44 columns at each side,
as many as the widest aspect needs; 16:10 shows the 26 nearest the screen. Where the processor draws the 2D (battles), the
2D goes on at the sides too: a battle's backdrop shows more of its picture
(the game keeps all 512 columns of it in main memory and puts 256 of them in
video memory as it scrolls; `DisplayEngine::streamed_source` finds it there;
at a cut of the camera the two differ for one frame, so a place once found is
tried again each frame, and a search made at most every 60 frames),
another background goes on through its matrix or its map (a map 256 across
starts again), a bitmap that shows a display capture goes on with the
capture's own sides, a fixed one has nothing there (but see *plain*
below), sprites that reach past the screen's edge go on, and a flat 3D band
across the whole screen (the battle log) is made longer, its texture not
stretched. A background is fixed to the screen (`DisplayEngine::fixed_at_sides`)
if it is tiled, 256 across and not scrolled across (a text box), or 256
across through a matrix that neither turns it nor makes it larger across,
repeated, with its left edge at the screen's (a menu's picture, as the save
screen's parchment): past its edge it would only start again. Where, of
the backgrounds that can go on at the sides, the one nearest the top with a
pixel at the screen's edge is fixed, it covers those under it on the DS, so
none of them goes on at that side either, and the backdrop shows
(`DisplayEngine::find_side_covers`). A fixed one goes on at a side all the
same, as the DS would wrap round to it, where on that line the 44 columns
it would show there (its last 44 at the left, its first 44 at the right)
are *plain* as at the screen's edge: all see-through as the edge pixel is,
or all solid and each colour part within 4 (of 64) of the edge pixel's
(`DisplayEngine::plain_beyond`). So a plain margin, or the status screen's
blue gradient with its faint glow, goes on; a text box or a frame does
not. No layer is mirrored or stretched at the sides, and no edge pixel is
repeated.
Where the graphics hardware draws the 2D (the field, the menus), a second
pass of `engine2d.frag` draws the main engine's sides as the processor
does: every background shown, each with its own scroll, priority, windows
(as at the edge) and blending, the 3D layer's marks and the sprites that
reach past the screen's edge; a fixed background and those it covers as
above (the plain bits of each line come in its `Frame2D` word 23).
`--check-2d` compares the sides too. With *Widescreen HUD: Wide* (Settings, Graphics,
shown with widescreen; the default) the HUD goes to the wide screen's edges
(see the list below); with *Centred* (`centred`) it stays in the middle, as
the DS has it. Under a
menu the game shows a display capture of the field as a bitmap (background
2), changed in its bank (blurred and lightened); the sides show the kept
capture's own sides, changed to match (see the list below). The DS's box
test (which the field uses to leave out models out of view) finds boxes by
a view a little wider than the wide picture, so those models are drawn at
the sides, and are ready before they come in; so does the position test
when the game measures points against its view's planes (the people and
objects of a town). The title shows its 3D on both screens in turn (each
frame the main engine goes to the other screen and draws that screen's
scene); only the touch screen is wide, showing the last capture of its
scene with the capture's sides (see *Copy of a capture on the second
engine*, below), and the stylus touches the touch screen's middle. The
HUD moves only on the touch screen (with the main engine there).
Beside a picture that cannot be wider (a menu whose fixed background covers
the sides, a 4:3 picture in the wide place) a rim light shows, as a video site's
ambient light: a little of the colour near the picture's edge, blurred far
past any detail, spilt onto the black, 0.55 as light as the picture next to
it and fading as a square to nothing at the window's edge; no detail is
mirrored or copied (`gfx::rim_light` and `GameScreen::draw_rim`, from the
picture made 8 by 6, for a picture drawn at 4:3; `DisplayEngine::kMarkRim`
and `compose.frag`'s `rim_light()`, 25 points over the 80 DS pixels next
to the edge, for the sides where only the backdrop shows under a fixed
background). Its
limits: the view-plane test also moves people at the sides as if they were
on screen, so they can stand in other places than on the DS; at 1x the
polygon edges are not smoothed.

*Title logo on the touch screen* (Settings, Display; on by default) shows
the title's logo on the touch screen too, above its own text ("Touch the
Touch Screen" and the copyright), which matters most with *Bottom screen
only*. On the DS the logo is part of the top screen's 3D scene: two flat
polygons (no perspective, numbers 61 and 62) as large as the screen, each
with a 256 by 256 texture, the logo and its dark shadow, drawn over the sky
and its clouds. The window draws them again over the touch screen's
picture (`nds/title_logo`, `GameScreen::draw_title_logo`): from the top
screen's scene as the graphics hardware has it, each texel shaded as
`scene.frag` shades it and taken at its DS pixel's top left corner, the
shadow not over the logo (the DS's depth test at one depth), with the touch
screen's master brightness. It is as large as on the top screen, in the
middle across, and in the middle of the lines above the touch screen's own
text (the top of the flat polygons of its scene, 123 on the title), 4 DS
pixels from it and from the top; smaller only where it would not fit. While
the text blinks the scene is without it: a top further down counts only
after 15 scenes (`nds::SteadyTextTop`), so the logo stays. It is
drawn at the window's resolution, with the screen filter (sharp, sharp
with smooth edges or smooth), so above 1x it is as sharp as on the top
screen. The title is known by what the screens show, not by the game's
code or memory (`nds::TitleCheck`): the main engine on the other screen
than in the frame before, for 8 frames in a row, and the logo's polygons
(after a polygon with perspective as large as the screen, the sky) in the
scene whose capture the top screen shows in the next frames. The file
select, which shows the logo too, keeps its 3D on one screen, so it is not
taken for the title. The logo needs the graphics hardware's 3D (the
default); with the processor's, it is not shown. Only drawn over the
picture: the game, its memory and its touches are not changed.

What decides what is drawn, and what the wide view does with each (found
on the Saha Town save, in the town, west of it on the field and in a
battle, from the frame log, the geometry commands and the scene):

| Check | Where | What it tests | At the wide sides |
| --- | --- | --- | --- |
| Box test (BOXTEST) | field models and map pieces (the game's draw list at 0211E588, 0211ED58, 02114580) | a box against the view | widened to 1539/1024 at 16:9, 693/512 at 16:10 (`WideAspect::box_times`) |
| Position test (POSTEST) through the view planes | town people and objects (overlay 337 at 02122930, 02122970, 0212404C, 021241C8, 02124514; 0203AFE4) | a point's distance to the four planes the game loads as its projection | the left and right planes moved out to 1539/1024 at 16:9, 693/512 at 16:10 (`widened_view_planes`) |
| The game's own projection to pixels | 0203FB38 projects a point by the clip matrix that 0203FA9C keeps | a point within the DS's 256 by 192 | not widened: in a battle's start it runs twice, to place a menu item; it does not choose backdrop pieces (the backdrop is the streamed 2D picture), and nothing comes in late at the sides |
| Clip matrix read (CLIPMTX_RESULT) at 020432E4 | skinned models | none: used to place vertices | nothing to widen |
| The polygon cut to the view | every polygon | x, y and z within w | the wide frame's polygons are cut past the picture, at 1539/1024 at 16:9, 693/512 at 16:10 (`add_wide_polygon`) |
| Far side | polygons past the far plane | z past w | the same as the DS (not a side check) |
| Polygon and vertex room | 2048 polygons, 6144 vertices | the DS's limits | the wide frame keeps twice as many of its own (`kMostWidePolygons`) |

On these walks no distance cut-off or change of detail was found that
depends on the view's width, and no map piece was missing at the sides
(the cave save's side bands were checked as well).

The layers and effects of a battle (found on the cave save, in battles with
attacks, critical hits, Growth and an enemy's Psynergy, the victory and
fleeing, from the registers of each line and frame and the pictures at 1x,
4x and 4x widescreen; djinn were not seen, as the saves have none; one
summon, Megaera, was seen later, its layers not listed here). Frames are those of one run, to show the order and the length:

| Layer or effect | What it does to the picture | How the game makes it | At 4x and in widescreen, before | Now |
| --- | --- | --- | --- | --- |
| 3D (BG0) | the party, the enemies, the effects of attacks and Psynergy | 3D polygons, outlines | right | right |
| Backdrop (BG2) | the cave behind the 3D; follows the camera | an affine bitmap 512 across (0x6E0B), 1:1, or a little larger as the camera moves in (250/256, 253/256); the game streams its columns from main memory and moves its reference point with the camera | the sides showed its real picture at 1:1, and the 256 columns in video memory repeated (a seam) while larger | its real picture at any scale (`DisplayEngine::streamed_source`) |
| Text and HUD (BG1, sprites) | the battle log, the party's HP and PP, the menu | a tiled background (its scroll changed at line 96, to split the log from the boxes), sprites, and flat textured 3D polygons for the ring and the log's band | the fixed text box repeated its edge pixel at the sides | nothing past a fixed background; the HUD goes to the wide corners |
| Field capture | the field as it was when the battle starts | one display capture of the whole screen into bank D (DISPCAPCNT 0x80370010) | wide, full resolution (captures) | the same |
| Swirl (frames 970 to 1009) | the field turns about a third of a turn and grows about thirteen times, leaving a trail, and goes white | BG3, an affine bitmap, shows the field capture turned and made larger (its matrix from 239, 11, -12, 239 to -8, 17, -18, -8); each frame a capture blends it with the last into bank C, 3 or 4 sixteenths of the new and 13 of the old, from frame 979 16 of the old (it whitens); display mode 2 shows bank C | blocky (the 1x bitmap turned), a seam at the DS's edges, the trail's steps of five bits | the kept capture turned at its own resolution and sampled smoothly, the trail in eight bits, as wide as the picture |
| Rays of light over the swirl | a star of light from the middle | flat untextured 3D polygons (polygon number 59, alpha 8) | cut at the DS's 4:3 view in widescreen | as wide as the picture |
| Fade to black (frames 993 to 1008) | the screen goes black, then the battle cuts in | master brightness down, one sixteenth a frame | right | right |
| Motion trail (from frame 1029) | moving things leave a fading trail | every second frame a capture blends the screen with the last capture in bank D, 7 to 9 sixteenths of the new (2 to 5 in attacks and Psynergy); display mode 2 shows bank D | steps of five bits in the trail | eight bits, the DS's brightness on average |
| Menu cross-fade (frames 1198 to 1232) | after a cut of the camera the last picture fades into the new one | BG3 shows the frozen capture, blended over all (BLDCNT 0x3F48) at 15 sixteenths down to 1, a step every 2 frames | the old picture stopped at the DS's 256 columns (its share 0.19 at the sides, 0.91 in the middle) | over the whole picture (0.92 at the sides) |
| Hit flash (frames 1532 to 1544, 2133 to 2145) | the screen flashes white | master brightness up, to 4 sixteenths and back | right | right |
| Critical hits, Growth, an enemy's Psynergy | sparks, rays and a plant | 3D polygons with the trail and the flash above; no other register changes | right | right |
| Victory (frame 2399 on) | a cut of the camera and a cross-fade | as the menu cross-fade | the first two frames after the cut had wrong sides | right |
| Fleeing | the party fades out in the trail; then black, and the field again | the trail; a cut and a fade | right | right |
| Not used | | mosaic, windows, blur of a background, waves, a shake of a background's scroll or of the 3D layer's (BG0HOFS): none in these battles | | |

The rectangles of solid colour at the bottom of the battle screen at about
frame 2010 are the game's own picture: 1x shows them too.

How often the game makes each screen (measured on the cave save: walking
on the field, its menu, a battle with attacks and Psynergy, the victory;
for each DS frame the buffer swaps of the geometry engine, the reads of the
buttons, POWCNT, the main engine's DISPCNT and DISPCAPCNT):

| Where | Screen of the 3D | New 3D scene | Game logic | Display captures |
| --- | --- | --- | --- | --- |
| Field | bottom (POWCNT 0x020F: no screen swap; the main engine and the 3D are on the bottom screen) | every 2nd DS frame (78 of 79 gaps are 2 frames) | every 2nd DS frame: the buttons are read once, in the frame the new scene is swapped in | none (display mode 1) |
| Field menu | bottom | every 2nd frame; 3, 4 or 15 frames when the menu opens or loads | the same | none |
| Battle start | bottom | every 2nd frame; none for 16 frames in the fade to black | the same | every DS frame: the swirl's feedback, its weights 4 and 3 sixteenths of the new in turn |
| Battle and victory | bottom | every 2nd frame (577 of 583 gaps; a few of 3 to 8 frames at a cut) | the same | every 2nd frame, in the frame of the new scene (display mode 2 shows bank D, the trail) |

So the 30 frames a second are the game's own: its logic steps and builds a
3D scene once every two DS frames, and the DS's 3D engine shows that scene
again in the frame between. They do not come from 3D on both screens: the
top screen has no 3D (it is the second engine's 2D: the map or the party),
and the screens are never swapped.

*Frame rate* (Settings, Graphics; `--frame-rate`; *Original*, 60, 90 or
120; graphics hardware only) draws the bottom screen's 3D at more pictures
a second than the game makes (`nds/scene_blend.h`, `Display::scene_between`,
`GameScreen::draw_between`). The game's logic, its timing, the buttons and
the saves are not changed: the console still runs 59.83 frames a second and
the game still builds a scene every second frame. The method is the one of
the PC ports of console games that run faster than their game (the N64
recompilations): the game's matrices are blended, not its pictures.

- *Recording.* With a rate chosen, the geometry engine keeps, for each
  frame that swaps its buffers, a copy of itself at the frame's start and
  the commands it got, and for each group of vertices sent under one
  matrix (a model, a bone, a piece of the map) its position and projection
  matrix and its first vertex. A group's key is the display list's DMA
  source (or the call that sent it), its texture, its polygon attributes
  and its number of vertices; the n-th group with a key in one scene is
  matched to the n-th with that key in the scene before. Where a key has
  more than one group (the same model twice: a pair of mushrooms in the
  first cave), they are matched by place (`scene_blend::match_groups`): each
  with the one of the scene before whose matrices put its first vertex
  nearest on the screen, where that one is nearest to it too; the others
  are new. By order alone, when one of a pair left the view (walking east
  in the cave), the other was blended from the first one's place for a
  picture: one mushroom where two were, or one in the air. The engine itself
  tells the groups apart: no hook in the translated code is needed. On the
  cave save about 177 groups make a field scene and 700 a battle scene; 98%
  are matched.
- *Blending.* For each picture the time `t` from the scene before to the
  newest is (frames done since the newest scene + how far real time is
  into the next frame) / (frames between the two scenes): the blend is
  over the whole time between the bottom screen's own scenes (two DS
  frames), not the frame between. Each group's position matrix is taken
  apart by the polar decomposition (a rotation, a stretch, a place); the
  rotation is blended along the shorter arc (slerp), the stretch and the
  place in a straight line. The projection (on the field it holds the
  camera) is blended part by part. The scene is then made again by the
  geometry engine's copy with the blended clip matrices and drawn by the
  graphics hardware like any other. A matrix with shear is blended too:
  the battle's characters are made of bones, and their vertices held by
  one bone under an unevenly scaled parent have shear of up to 11°;
  without a blend for them, those parts stepped at 30 a second while the
  rest moved. Matrices with perspective in them or with two axes gone are
  not blended.
- *Cuts.* Where a group changes more than a limit between two scenes, it
  is drawn as the newer scene has it: a turn of more than `kMostTurn` (1.6
  radians), an axis grown or shrunk by more than `kMostScale` (2), a
  mirror, or its first vertex moved by more than `kMostScreenJump` (half
  the screen). Where more than `kMostCutShare` (half) of the groups that
  changed are cuts (a cut of the camera), or a group is new, or the scenes
  are more than `Display::kMostSceneGap` (4) frames apart, nothing is
  blended there. The limits come from the changes of every group in the
  field (61,000), at the start of a battle (49,000) and in a battle
  (447,000): above what 999 in 1,000 of them do (largest turn 0.90 on the
  field and 0.43 at the start of a battle, 1.62 in a battle; scale 1.35 on
  the field, 1.70 in a battle; screen move 0.18 at the start of a battle,
  0.38 in a battle) and well under a cut (the battle's three camera cuts,
  the title, whose 3D goes to each screen in turn: 80% of its groups jump
  each scene, so the title is never blended). Where the 3D goes to both
  screens in turn (the title, a part of a summon) nothing is drawn between
  the captures either: the last two must both be the touch screen's
  (`GameScreen::Chain::on_bottom`), or the two screens' scenes would be
  shown in turn on one.
- *Effects made from captures.* The battle's trail and the swirl at its
  start blend each new capture with the last, `w` of the new each game
  capture. Between the game's captures the program makes captures of its
  own from the blended scenes, in a chain of its own, with the weights
  `w' = 1 - (1 - w)^(1/k)` for `k` pictures in the time of one game
  capture (and the same loss each step), so the trail is as long and as
  strong at every rate. The game's own captures, which it can read back,
  are made as before.
- *Brightness.* The bottom screen's fades and flashes (master brightness)
  are blended by time from the value before the last change to the last.
- *Pacing.* The emulation runs at 59.83 frames a second as always, and
  the buttons are read once a game frame. Between two steps the window
  draws the bottom screen at the chosen rate, but never so that the next
  step is late (a picture is left out when less than one and a half times
  its cost is left), and with vsync at most as many as the screen
  refreshes. Where the game still falls behind real time with them (a
  frame left unshown, or time dropped: the pictures' cost on the graphics
  hardware is not known when they are drawn), the pictures between are
  left out for 120 frames, twice as long each time again, and the screen
  is drawn as with *Original*. On a computer without a graphics card
  (Vulkan by Mesa's llvmpipe, 4 processors), where *Original* itself runs
  at about 55% of real time, the game took 43.6 and 45.1 s for 1,500
  frames at 120, and 42.9 and 44.7 s at *Original*.
- *Delay.* A picture is drawn between the two newest scenes, so the 3D
  is shown later than with *Original*: measured on the field at 120 (each
  picture compared with *Original*'s), the 120's picture holds the scene
  that *Original* shows 1.5 DS frames earlier, about 25 ms (at most one
  of the game's scenes, 33 ms). The help text says so.

What stays at the game's rate: the top screen (never blended, the same as
*Original* at every setting); the bottom screen's 2D layers, its text, the
HUD and menus; the parts of a capture that hold 2D; scroll positions and
the affine matrices of backgrounds and sprites (not blended: the swirl at
a battle's start is a background that turns a capture, and the game turns
it every DS frame, so it steps at 60 a second, and its 3D in between at
the chosen rate); the 3D of
groups at a cut; the title screen; and the processor's 3D (the frame rate
needs the graphics hardware). *Original* records nothing and draws
nothing between: `frame_rate_original_leaves_the_game_s_pictures_as_they_were`
checks that the screens and the scenes are the same, pixel for pixel.

What it costs (frame log, `--frame-log-sync`, 4x widescreen, unthrottled,
the cave save; mean per DS frame of the field, frames 850 to 960, and of
a battle, 1200 to 1600; on a computer without a graphics card, Vulkan by
Mesa's llvmpipe, so the graphics hardware's work is done by the
processors too and the times are far longer than with a graphics card):

| | Field: all work | Field: scenes between (processor) | Field: 3D pass | Battle: all work | Battle: scenes between (processor) | Battle: 3D pass | Battle: captures |
| --- | --- | --- | --- | --- | --- | --- | --- |
| Original | 72.6 ms | 0.5 ms | 23.4 ms | 42.9 ms | 0.2 ms | 5.9 ms | 7.0 ms |
| 60 | 106.0 ms | 3.1 ms | 46.0 ms | 71.8 ms | 1.5 ms | 17.8 ms | 21.5 ms |
| 120 (2.01 pictures a frame) | 191.0 ms | 5.6 ms | 91.8 ms | 115.2 ms | 2.8 ms | 28.2 ms | 34.8 ms |

The processor's part of a picture between (blending the matrices, making
the scene again, turning it into triangles) is 1.4 to 3.1 ms; the rest is
the graphics hardware's: each picture draws the 3D and, in battles, the
trail's capture once more. With a graphics card that is a small part of
a frame; where it is not, the pictures between are left out as above.

Rendering functions of our own: where the DS's way cannot give a higher
resolution, the wide view or smoothing, the program has its own version.
Each is used only while the setting that needs it is on; the DS's way stays
as the reference, and at 1x with widescreen off and sharp textures the
picture is the DS's, pixel for pixel (`bd_gpu_tests` compares them).

- *Wide 2D sides* (`engine2d.frag`, side mode; `DisplayEngine::set_sides`,
  `DisplayEngine::plain_beyond`): for the DS a 2D layer ends at 256
  columns. For widescreen: every layer goes on as a wider DS would show
  it. It differs from the DS in that a background fixed to the screen (a
  text box) has nothing at the sides and covers those under it there,
  unless what the DS would wrap round to is plain as at the edge.
- *Capture sides under a menu* (`Display::capture_at_sides`,
  `Display::blur_between`, `compose.frag`): a DS capture holds 256 by 192
  pixels only. For widescreen: the kept capture is wide, and the game's
  change to it is measured from the bank (a box blur of radius 0 to 3 and
  a change of each colour part), not taken from its code. On the cave save
  the fit is within 1/64 of each part. With modern effects (above 1x or in
  widescreen) the screen's 256 columns show it too (`DisplayEngine::layers`,
  `Frame2D::kCaptureMiddle`): the field at the picture's resolution, its blur
  taken smoothly between the texels (`blurred_smooth`), not the DS's 256 by
  192 blurred bank. The blur is made once for each capture and blur, at the
  capture's resolution, across and then down (`Hardware3D::blurred`,
  `shaders/blur.frag`); each frame compose reads it with four texels a
  pixel, not up to 324. At the sides the capture stands for its bitmap: where the
  bitmap is above the 3D layer, the 3D is under it there too.
- *The 3D layer's scroll in widescreen* (`compose.frag`'s `scrolled()`):
  on the DS the 3D picture is 256 columns, and moved across by background
  0's scroll it leaves the 3D layer empty past them. For widescreen: the
  wide scene is moved as a whole, scale times the scroll in its pixels, so
  its side comes in over the DS's 256 columns, which on the DS would be
  empty there, and the layer is empty only past the wide picture's own
  edge (by as many columns as the scroll, at that side of the window,
  where the 2D under the 3D or black shows, as at the DS's edge). The
  scene is not drawn wider for it, and no edge column is repeated.
- *Box test by a wider view* (`WideAspect::box_times`,
  `GeometryEngine::set_wide`): the DS tests boxes against its 4:3 view. For
  widescreen: x within an eighth more than the wide picture shows, 1539/1024
  of w at 16:9 (the picture shows 171/128), 693/512 at 16:10 (the picture
  shows 77/64).
  The game draws more models than it would.
- *View planes by a wider view* (`GeometryEngine::widened_view_planes`):
  the game loads its view's four planes as a matrix and measures points
  against them with the position test. For widescreen: when a projection
  is such planes (left and right, top and bottom, square to each other, 4
  by 3), the position test uses one with the left and right planes moved
  out to the box test's view (1539/1024 of w at 16:9, 693/512 at 16:10), each as
  long as before; any other matrix is used as it
  is. People and objects stay at the sides; it differs from the DS in that
  the game then moves the people there as if they were on screen.
- *Wide polygons cut past the picture* (`GeometryEngine::add_wide_polygon`):
  a polygon with perspective in a wide frame is cut at the box test's view
  (1539/1024 of w at 16:9, 693/512 at 16:10), not at the wide picture's
  edge (171/128, 77/64): a cut at the edge left its last column empty at
  4x.
- *Widescreen HUD* (`nds/wide_hud`; `engine2d.frag` and
  `DisplayEngine::draw_tiles_moved` for the 2D): the game places its HUD on
  the DS's 256 columns. For *Widescreen HUD: Wide*: each frame the HUD's
  elements are found by what they are on the screen (their place, size and
  layer: the flat 3D polygons of the menus' frames, sprites, the text
  background's tiles), and drawn at the wide edges by the side's width (at
  16:9 43 DS pixels, at 16:10 26, at every scale, so an element at the
  DS screen's edge is at the wide screen's edge exactly;
  `Hardware3D::side_shift`, `WideAspect::side_columns`). Boxes and
  icons move (the coins, a shop's price and item boxes, the status
  screen's box of a character's numbers with its portrait and Djinn icons,
  the field's L, R, Y and X icons, the party's numbers and the acting
  character's face beside them in a battle (a sprite 32 by 32, the only
  one left of the numbers), the battle log's text); bars are made
  longer, their middle going on with its texture at the same rate and their
  ends moved (the help box and its B button, the ring of commands, whose
  icons past the DS's view come from the flat polygons the geometry engine
  keeps for it, `Polygon::beyond`). The text, numbers and cursor in a moved
  box move with it, and a touch on a moved element reaches the game at its
  DS place (`gfx::touch_point` with `TouchMove`; `--touch-wide X,Y@F` for
  runs). The game, its memory and its sprite attributes are not changed.
  An element not found whole in a frame (in a fade, while a box opens) is
  drawn centred that frame, but a battle's message stays at the side while
  a summon leaves out the band behind it (until its text is gone for 30
  frames, or a box, a bar or a bubble comes); where the summon's 3D goes to
  both screens in turn, the message is in a captured picture and centred.
  The B button beside a battle's help bar is a sprite that begins up to 12
  lines above the bar. A speech bubble, and its text, stays where the
  game puts it (`WideHud::bubbles`): a framed box of at least three flat
  pieces that belong to no element is a bubble; an element whose text
  area it reaches is not moved, nor the party's numbers or a field icon
  within 8 DS pixels of it, for four scenes after it was last seen (while
  it opens and closes). In a menu, pieces in the place of its ring or one
  of its boxes are that ring or box, opening or sliding in, not a bubble.
  The field's icons move only with at least three of their four corners
  there: one sprite in a corner alone is part of something else (the B
  button of the screen where the hero is named moved to the edge before).
  It differs from the DS in that the HUD is further apart; elements not in
  the list stay centred (a dialogue's speech bubble, the characters and
  names in the status screen's line-up, the status screen's 3D model of a
  character, the characters in the 3D scene). A menu's page bar
  ("L Change Page R", the items) has its plate made longer to the sides
  and its L and R buttons moved with its ends (3D pieces: a plate without
  texture at 64..192, 32..48, and two buttons 32 by 16 on it, nothing else
  in the region); the words between (sprites) stay in the middle.
- *Battle effects, modern* (`Display::set_modern_effects`, `Hardware3D::modern_effects`,
  `compose.frag`'s `modern()`): on above 1x or in widescreen, off at 1x
  without it, where the DS's way draws as before (`bd_gpu_tests` keeps that
  pixel for pixel); no setting, as the look is the DS's. What it changes:
  - A kept capture turned or made larger (the swirl) is sampled between its
    pixels at its own resolution, not as blocks; only where a line of the
    put has such a matrix (`Hardware3D::turned`), as it costs four reads a
    pixel.
  - A capture blended with an earlier one (the swirl, the motion trail)
    keeps eight bits a part, not the five of video memory, less the DS's
    average loss to rounding down (`kBlendLoss`, 15/32 of a step), so that
    it does not band and is as bright as on the DS (mean 15.756 of 31
    against the DS's 15.761 in `bd_gpu_tests`).
  - A layer blended over the 3D (the frozen picture of the cross-fade) is
    blended with its colour as put in (a kept capture at its resolution),
    not with its DS pixel.
  - A kept capture stays in use while the last capture took it in, also when
    the game has written over its bank: the picture of the cross-fade is the
    capture at its resolution until the fade ends.
  It differs from the DS in that the swirl and the trails are smooth, not in
  steps of a DS pixel or of five bits. At 4x in widescreen a battle's frame
  costs as much as before (llvmpipe, waiting for the graphics hardware:
  39.7 ms against 40.4 ms, frames 1000 to 1600 of the cave save).
- *A capture read back as a texture* (`Display::find_captured`,
  `HardwareScene::Texture::capture`, `scene.frag`'s `captured_texel`): a
  game can map a bank that a display capture wrote as texture memory and
  draw it on polygons; on the DS that texture is the capture's 256 by 192
  pixels. Above 1x: when a scene is made, a texture of direct colours
  (format 7) in banks A to D is compared, texel for texel from its first,
  with each kept capture in that bank, up to the first texel the capture
  did not write or the bank no longer holds as written (changed since by
  the program or a DMA); the texture is marked with the capture, where its
  first texel is in the bank and how many texels are the capture's. The
  scene pass then takes each of those texels' colour from the kept capture
  at its resolution: the part of the capture's pixel the point is in
  (mirrored with the texel where the texture word mirrors it, the edge's
  side where it holds), blended between four of its pixels where textures
  are smoothed; the alpha and the texels past the capture's are the DS's,
  from the atlas. At most 8 such textures a scene, from one capture (one
  more texture bound); others are drawn from the DS's pixels. A scene made
  between two of the game's (Frame rate) takes the marks of the game's
  scene by texture. At 1x it is not used (the picture is the DS's), in
  widescreen the bank's columns are the middle of the wide kept capture.
  The frame log counts the textures so read (`capture_textures`). Where the
  game does it: in none of the scenes tried (the cave save's field, menu
  and battles with attacks and Psynergy and their start; the Saha Town
  save's town, shop, world map and a battle with djinn unleashed; the title
  and the opening of a new game): no texture of direct colours larger than
  16 by 16 was used, and every capture is shown as a background (display
  mode 2 or a bitmap), which is put in at the capture's resolution already.
  `bd_gpu_tests` checks a quad textured with a capture at 4x, at 2x in
  16:9 and 16:10, mirrored and past the capture's lines.
- *Finer textures of mods* (`nds/fine_textures.h`,
  `HardwareScene::Texture::fine`, `Hardware3D::place_fine`, `scene.frag`'s
  `finer_texel`; for players: [MODS.md](MODS.md#pictures-finer-than-the-games)):
  a mod's picture 2 to 8 times as fine as a texture, drawn in its place above
  1x. The game has a texture of its own size, made from it, wherever it puts
  it, so the picture is known by what the texture decodes as.
  `mods::Replacements` works that out from the files it made, with the palette
  the game will use (for most characters a shared one), and
  `PolygonRenderer` looks each texture up when it decodes it: once for new
  contents, not each scene. The lookup is a hash and then a comparison of all
  texels, so a changed palette or texel gives the ordinary texture, never
  another's picture. Without finer textures the cost is one test of a pointer
  for a texture decoded, and in the shader one of a number that is 0. The
  scenes made between the game's (Frame rate) have them by
  `PolygonRenderer::Registers`.
  The pictures have an atlas of their own (4096 by 4096, 64 MiB, made when the
  first is drawn); a texture's own texels are in the ordinary one too. When it
  is full it starts again with the scene's, at once if half of it was others',
  else at most every 60 scenes; what does not fit is drawn from the ordinary
  texture. A vertex has the picture's place and how many times as fine it is
  in bits that were not used (`HardwareScene::kFinerShift`). The shader wraps
  the texel as before and takes the part of it the point is in; smoothing and
  seams (below) go by the picture's own pixels. A pixel of the scene that
  covers more than one of them has the average of up to 4 by 4 points; one that
  covers a texel or more is drawn from the ordinary texture, which is that
  average already. At a polygon without perspective, whose texels are the DS's
  for each of its pixels, the picture is spread over that pixel. At 1x, by the
  processor and for a texture that is a kept capture they are not used.
  `bd_gpu_tests` checks each pixel at 2x, 3x, 4x and 8x, with each wrapping and
  filter, smaller, past a seam, with more than fit, and that nothing changes
  with another palette or texel or at 1x.
- *The capture's mark alone in red's lowest bit*
  (`DisplayEngine::for_hardware`, `engine2d.frag`): a 2D picture handed to
  the graphics hardware with the marks carries, in red's lowest bit, whether
  a kept capture is under the pixel (`compose.frag`'s `composed_from`).
  That bit is now set or cleared, never left as the colour's own: a light
  red's own lowest bit is 1, and was taken for the mark, so a kept capture
  was put in where the pixel was (text over a story picture black or too
  pale, the sun's middle hollow), above 1x and in widescreen.
- *Capture sides on a bitmap* (`DisplayEngine::CaptureSides`,
  `Display::plan_capture_sides`, `Display::sides_as_shown`): a bitmap
  background shows 256 columns of its bank. For widescreen: where it shows a
  kept capture, it goes on past them with the capture's own sides (taken by
  each capture as its middle is, `Display::capture_sides`), by its rows or,
  for a picture shown as the screen was (the cross-fade), by the screen's
  lines. In the first frame after a cut the sides are those of the capture
  with the marks of the layer at the screen's edge.
- *Copy of a capture on the second engine* (`Display::shown_capture`,
  `Display::kKept`): a screen shows a capture at its resolution where it
  shows the capture's bank. The title shows the other screen's last
  capture through the second engine: the game copies it, a line at a time
  in the horizontal blank, into a small bitmap that the second engine shows
  (direct colours, banks H and I), and the capture's bank is written over by
  the next capture. A summon (Megaera) does the same for a part of its
  scene. At every resolution, a
  picture of the second engine that is a kept capture's, pixel for pixel
  where it was made (three quarters of those looked at), shows that capture
  at its resolution, with its sides, though it is no longer in its bank; one
  more capture is kept with the modern effects (four, and five by the
  graphics hardware). Before, at 4x the title showed each screen sharp and
  at 1x in turn. At 1x without widescreen the copy was shown as it is in
  video memory until this was done there too: with the lowest bits that tell
  captures apart (`Display::capture_line`), so that black flickered faintly.
- *Shapes over the scene as wide as the picture*
  (`GeometryEngine::add_wide_polygon`): a flat polygon without a texture
  (the rays of light at a battle's start) is cut at the wide view, not at
  the DS's; flat textured ones (menus, boxes) stay on the DS's view, for the
  widescreen HUD. A shape wholly on or past one edge of the DS's view (a
  menu's dark box left of the screen) is out of sight on the DS and is left
  out of the wide frame (`out_of_view`).
- *Pictures across the screen not drawn out at the sides*
  (`widen_across`, `GeometryEngine::add_wide_polygon`): a flat polygon from
  one edge of the screen to the other is made longer in the wide frame, its
  texture going on. A texture that does not repeat and has detail across
  (half a texel a pixel or more) goes on only to its own edge: a picture as
  large as the screen (the story's parchment) stays as on the DS, and its
  edge texels are not drawn out into streaks. One stretched further (a
  band's shading) goes on. A see-through textured one (a glow or sparkle
  over a picture, as in the story) stays as on the DS: alone on the dark
  sides it showed as coloured blotches.
- *Texels of flat polygons where the DS takes them* (`scene.frag`,
  `HardwareScene::kFlat`): the DS takes a pixel's texel at the pixel's top
  left corner; the graphics hardware above 1x at points inside it. For a
  picture that runs right to left in its texture (a menu's mirrored corner)
  that is the texel past its end, a line of another picture of the atlas.
  For polygons without perspective (HUD, menus), each texel is taken at the
  top left corner of its DS pixel, so they are the DS's texels at every
  scale; polygons with perspective are sampled inside their pixels.
- *As near, within the DS's margin* (`scene.frag`, `Hardware3D`): a polygon
  drawn where it is as near (attribute bit 14: a glow or a mark on the
  ground) passes the DS's depth test within a margin, 0x200 by z or 0xFF by
  w of 24 bits, as in the processor's renderer. The graphics hardware's
  triangle pass (above 1x, or in widescreen) tests its pixels that much
  less far. Without it, such a polygon placed by the game's own sums was
  lost where its depth differed a little from the ground's, as in a scene
  drawn between two of the game's (*Frame rate*): the cave's glow went dark
  for a picture.
- *Hidden pixels left out* (`scene.frag`, `scene.vert`,
  `Hardware3D::make_scene_pipelines`, `HardwareScene::Run::whole`): the
  graphics hardware tests a pixel's depth before its colour is worked out,
  so what lies behind something drawn earlier costs next to nothing. For
  that, the depth is the hardware's own, not one the shader writes. Depths
  by w do not go in proportion across the screen, so they are kept as 1 / w,
  the nearest the largest, in a floating point depth buffer (without one,
  the shader writes them as before). And a run of opaque polygons whose
  textures have no see-through texel (`whole`) has a shader that never
  leaves a pixel out: with one that may, some devices test the depth only
  at the end. Polygons drawn where they are as near (above) still write
  their depth, with MSAA nearer by as far as the depth kept (z, or 1 / w)
  goes in half a pixel, so that a glow on steep ground is not broken up (not
  by how far w goes, which has no end at the horizon). The order drawn is the
  DS's: what
  is drawn from far to near is not left out. Measured on made-up scenes of 1
  to 4 sheets over the whole picture, 4x, llvmpipe, sync mode, the median of
  the 3D pass (the lower of two runs, before and after; two runs differ by
  up to about 15%):

  | Scene (depths by z) | Sharp textures | Smooth textures |
  | --- | --- | --- |
  | 1 sheet (nothing hidden) | 9.4 to 7.2 ms | 16.9 to 16.9 ms |
  | 4, the nearest first | 23.9 to 12.1 ms | 61.7 to 21.4 ms |
  | 4, in mixed order | 45.8 to 37.9 ms | 81.2 to 51.7 ms |
  | 4, the farthest first | 22.3 to 22.6 ms | 60.3 to 58.0 ms |
  | 4, the nearest first, cut-out textures | 22.4 to 23.2 ms | 55.9 to 57.6 ms |

  Depths by w gain as much. The pictures are the same, pixel for pixel; with
  MSAA, but for where polygons go through each other: those cuts are
  smoothed too. Not measured yet: the game's own scenes, and a graphics card.
- *Smooth 3D textures* (`scene.frag`, `raster.comp`,
  `PolygonRenderer::smoothed_texel`, `nds/texture_filter.h`): the DS takes
  one texel. For *Textures in 3D scenes: Smooth*, four texels mixed (bilinear);
  for *N64 (3-point)*, three: the corners of the half of the four texels'
  square the point is in, each by the point's place in that triangle (the
  N64's filter). All three ways of drawing (the processor, the compute
  rasterizer at 1x, the triangles) take the same texels with the same weights
  in 256ths, so at 1x the processor's picture and the graphics hardware's are
  the same, pixel for pixel. Each texture is read in its own place in the
  atlas, with its wrap, mirror and clamp, so no texel of a neighbour in the
  atlas is mixed in. Seams: a model's faces use pictures that lie side by
  side in one texture, and a texture set to repeat can be used once by a
  model; a mix at a polygon's side then took texels of the next picture, or
  of the far side of the texture, as a line of another colour (Karis's cape,
  in the first cave's battle). So each smoothed polygon keeps the sides no
  other polygon goes on from (`texture_filter::find_seams`: the same corners,
  texture and palette, the same texture coordinates at both ends, or a whole
  texture apart where it repeats, and on the other side on the screen), each
  as a line in the texture (`HardwareScene::Seam`, in a storage buffer the
  shaders read; a polygon's first seam and how many in its flags). A texel
  wholly past one of them is left out of the mix, and the weights of the
  others scaled up to the whole; where none is left (a polygon thinner than a
  texel), the texel the pixel falls on. Where nothing is left out, the mix is
  as before. Sharp is not changed. The cost, at 4x in a battle: see
  *Performance*.
- *Outlines above 1x* (`scene.frag`, `edges.frag`, `nearby.frag`,
  `outline.frag`; `Hardware3D::find_edges`): the DS marks outlines by its
  spans at 256 by 192 (at 1x the compute rasterizer does the same). For a
  higher resolution and widescreen: the rule is the DS's (a pixel on its
  polygon's edge, next to one of another polygon number that is further
  away), on the triangles' pixels. A pixel is on its polygon's edge where a
  side of the polygon (not a cut between the triangles of one polygon) is
  less than half a DS pixel away, across or down: the corners carry which
  sides are the polygon's (`HardwareScene::kSidesShift`). So, as on the DS,
  where two models go through each other (a foot in the floor, a house in
  the ground) there is no outline along the cut, only near their sides.
  What is further away counts only where it is at least a DS pixel wide
  across: a sliver of it between two polygons, which the higher resolution
  shows and the DS's pixels do not (the wall between the reaction icon and
  the head under it), gives no outline. The outline is one DS pixel wide on every side, soft on its inner side,
  worked out once for each new scene (`outline.frag`, into a target of its
  own) and only read when the scene is put into a screen or a capture. It
  differs from the DS in that depths nearly equal at a cut can compare the
  other way at a higher resolution (a few pixels at the feet of a model
  standing in a translucent floor patch), and that the game's
  anti-aliasing is left out (the *Anti-aliasing* setting's MSAA can take
  its place).

The shaders are kept compiled in `src/app/hardware_shaders.h`; after a
change to `src/app/shaders`, run `tools/shaders/compile.py` (needs `glslangValidator`).
`bd_gpu_tests` (ctest's `gpu_1` to `gpu_3`, a third of the tests each) draws test scenes with the graphics hardware
and the processor and compares them; it needs a Vulkan device, and is
skipped without one. Mesa's software device will do: on Ubuntu,
`mesa-vulkan-drivers`.

The program's icon is `src/app/icon/bright-dawn.svg`. The Windows program
carries it (`bright-dawn.ico`, put in by `bright-dawn.rc`) and the window
shows it (`src/app/window_icon.h`); after a change to the SVG, run
`tools/icon/make_icon.py` (needs `cairosvg` and Pillow) to make those again.

Where the graphics hardware draws a game's 3D differently from the
processor, `--dump-3d FILE` (with `--frames`) writes the last frame's 3D
scene as it was made: its polygons, the 3D registers, and the texture
memory. `build/tests/bd_scene_check FILE [--out DIR] [--scale N]` draws it
with both and compares them, at 1x: how many pixels of the graphics
hardware's own rasterizer (outlines, anti-aliased edges) differ from the
processor's, and the first polygon after which they do, with its corners;
and for each screen, how far the pixels put in from the triangles and from
the rasterizer are from the processor's. With `--time N` it draws the scene
N times at `--scale` and gives the frame log's mean time (sync mode) of the
scene pass and of putting it in (outlines included). `--outlines off`,
`one` or `original` draws the outlines so, not as the dump says (with the
pictures of each, the outlined pixels at 1x and at a scale can be
compared). Its text holds only numbers, and
can be shared; the dump and the pictures `--out` writes hold the game's
textures and are never to be committed (`*.scene` is ignored by git).
`bd_gpu_tests` with `BD_FAILED_SCENES=DIR` writes a dump of each test
scene that differs.

`bright-dawn --help` lists the options. Some change a setting for one run
(`--scale`, `--side-by-side`, `--textures smooth` or `n64`, ...); `--no-settings` uses
the defaults. Those for the window: `--bottom-only`, `--touch-screen-first`,
`--gap N` (DS pixels between the screens), `--fit` (fill the window, not whole
numbers), `--screen-filter` (`sharp_smooth_edges`, `smooth` or `sharp`),
`--fullscreen` and `--no-vsync`; `--mute` is without sound. For tests:
`--unthrottled` runs as fast as it can, `--log-to-stderr` writes the log to the
terminal too, `--capture-from F` starts `--capture-every` at frame F, and
`--version` prints the version and stops. `--hold` and `--touch` press a button or touch the screen over
given frames (`--touch-wide` also at the sides of a wide touch screen, X from
-64 to 319), and `--frames` with `--capture` write the window's last frame to
a file: together they reproduce a run without a person at the keyboard.

The game's buttons, for such runs: A accepts or interacts, B goes back, X
opens the menu outside battle, Y switches the top screen between the map and
the party's stats, and L and R are shortcuts to Psynergy that the player
chooses. Outside battle the bottom screen always shows the 3D scene. To save
in the game: X, then Left once to the Travel Log, A, a slot, A, then Left to
*Yes* and A.

The game's save is kept in `saves` in the user data directory, one file for
each release (`BO5E.sav`, `BO5P.sav` or `BO5J.sav`): the chip's 256 KiB as
they are, as many emulators keep a DS save. Beside it, `.sav.backup` is the
save as it was before the last run that changed it. A save file that cannot
be used is said so at the start and never written over.

## Performance: threads and where the time goes

Measured before the work on worker threads, on the computer the program is
developed on, which is like the CI machines: 4 cores of an Intel Xeon at
2.1 GHz, no graphics card, Vulkan by Mesa's llvmpipe (lavapipe 25.2), which
does the graphics hardware's work on 4 threads of its own. Its numbers are
therefore far larger than with a graphics card, and its "GPU" times are
processor time on those threads. The cave save, unthrottled, a scripted
run: the field (frames 850 to 960, walking), a battle (1200 to 1600,
attacks and Psynergy) and the field's menu (860 to 990, open, the cursor
moving). Mean per DS frame in ms, from the frame log in sync mode
(`--frame-log-sync`: each GPU pass is waited for, so each has its own
time). "1x" is 4:3; "4x" is 4x widescreen. *Original* and 120 are the
*Frame rate* setting.

| Part | 1x field | 1x battle | 1x menu | 1x 120 field | 1x 120 battle | 4x field | 4x battle | 4x menu | 4x 120 field | 4x 120 battle | 4x 120 menu |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| ARM9 game code (translated, and its bus and BIOS calls) | 3.42 | 2.84 | 2.21 | 3.70 | 3.00 | 4.74 | 2.61 | 2.11 | 3.61 | 2.98 | 1.97 |
| ARM7 and sound (IPC, sound driver, sequences, sound hardware) | 0.37 | 0.76 | 0.38 | 0.38 | 0.79 | 0.47 | 0.70 | 0.35 | 0.37 | 0.77 | 0.34 |
| DMA, timers, interrupts | 0.37 | 0.46 | 0.35 | 0.38 | 0.50 | 0.53 | 0.42 | 0.35 | 0.36 | 0.47 | 0.32 |
| Geometry engine | 1.14 | 0.52 | 0.04 | 1.41 | 0.70 | 1.74 | 0.52 | 0.05 | 1.69 | 0.72 | 0.06 |
| 3D scene for the GPU (processor; at 120 with the scenes between) | 0.31 | 0.14 | 0.03 | 4.48 | 2.94 | 0.57 | 0.17 | 0.03 | 6.02 | 3.03 | 0.30 |
| 3D by the processor (the captures in video memory) | 0.00 | 0.95 | 0.00 | 0.00 | 0.94 | 0.00 | 0.99 | 0.00 | 0.00 | 0.98 | 0.00 |
| 3D raster (GPU; at 1x the compute rasterizer) | 38.04 | 15.54 | 4.04 | 161.13 | 78.72 | 29.34 | 6.17 | 3.27 | 99.49 | 31.81 | 10.20 |
| Upload to the GPU | 0.40 | 0.90 | 0.31 | 0.91 | 2.27 | 0.47 | 0.95 | 0.30 | 0.84 | 2.65 | 0.46 |
| 2D lines (processor: battles, and the captures' frames) | 0.16 | 2.51 | 0.17 | 0.15 | 2.66 | 0.26 | 2.96 | 0.19 | 0.22 | 3.34 | 0.15 |
| 2D pictures (GPU) | 8.68 | 0.00 | 8.44 | 13.47 | 0.00 | 10.49 | 0.00 | 9.47 | 14.72 | 0.00 | 13.08 |
| Compose of 2D and 3D (GPU) | 1.82 | 0.92 | 1.50 | 3.56 | 1.75 | 26.91 | 8.39 | 15.83 | 55.41 | 17.29 | 22.06 |
| Display captures and effects (processor and GPU) | 0.01 | 1.31 | 0.01 | 0.02 | 3.83 | 0.02 | 7.78 | 0.27 | 0.02 | 39.69 | 0.23 |
| Scaling (filter, downscale) and present | 1.56 | 1.49 | 1.50 | 3.26 | 3.14 | 13.26 | 11.80 | 10.98 | 23.11 | 23.95 | 20.21 |
| Vsync and pacing wait | 0.01 | 0.01 | 0.01 | 0.02 | 0.02 | 0.01 | 0.01 | 0.01 | 0.02 | 0.02 | 0.01 |
| Host: events, input, sound mix and out, the save | 0.24 | 0.15 | 0.15 | 0.23 | 0.24 | 0.57 | 0.28 | 0.33 | 0.75 | 0.61 | 0.46 |
| **Total** | **56.5** | **28.5** | **19.1** | **193.1** | **101.5** | **89.4** | **43.8** | **43.5** | **206.6** | **128.3** | **69.8** |
| Pictures a DS frame | 1.00 | 1.00 | 1.00 | 2.01 | 2.01 | 1.00 | 1.00 | 1.00 | 2.01 | 2.01 | 2.01 |

(1x 120 menu: 35.9 ms in all, 14.6 of it the 3D raster and 12.3 the 2D
pictures.) The pictures between game frames cost the difference between a
120 column and its *Original* column: at 4x, 117 ms on the field, 85 ms in
the battle, 26 ms in the menu, nearly all of it GPU work (the 3D pass, the
compose, the trail's capture made again, present).

The main thread's own time (frame log in normal mode, 4x widescreen; the
rest of the frame it waits in present for llvmpipe):

| | Field | Battle | Menu | 120 field | 120 battle | 120 menu |
| --- | --- | --- | --- | --- | --- | --- |
| Frame | 71.4 | 42.7 | 42.7 | 204.3 | 141.4 | 80.4 |
| Waiting for the GPU (present) | 63.8 | 32.1 | 38.9 | 187.9 | 122.6 | 75.3 |
| Own work | 7.6 | 10.5 | 3.9 | 16.4 | 18.8 | 5.1 |
| of it the emulation (all above the 3D raster but the upload) | 6.3 | 9.3 | 3.3 | 6.5 | 11.8 | 3.7 |

`perf` over the battle run (4x widescreen, *Original*): the four llvmpipe
threads have 88 % of the samples, the main thread 9 %. The main thread's
hottest functions are the 2D lines (`DisplayEngine::draw_extended`,
`draw_layers`, `blend`, and `VideoMemory::peek` for every pixel read), the
processor's 3D lines for the captures (`PolygonRenderer::draw_line`,
`texel`), the bus (`Arm9Bus`, `Cpu::rd32`/`wr32`) and the sound hardware's
channels; each is under 0.3 % of all samples.

In real time (throttled, as a player runs it; 1,600 frames, 26.7 s on a
console): at 4x widescreen the game ran at 14.4 frames a second on the field
and 23.1 in the battle, and took 77.1 s (at 120, 80.8 s, with the pictures
between left out for a while once); at 1x, 19.3 and 35.7, 48.1 s. Each frame
waits for llvmpipe before the next is run: the computer cannot keep up, so
the frame clock shows every frame and the game runs slower.

Threads before this work:

- The main thread: the emulation (both processors, all the hardware), then
  the host's part of each frame (events, input, the sound's mix, the GPU's
  passes, present, the pacing).
- The processor's 3D: `PolygonRenderer::draw` hands its lines to
  `core::Workers` (one fewer than the cores, at most 7), each line written
  by one thread only; the main thread waits for all of them.
- SDL's audio thread takes the mixed sound from an `SDL_AudioStream` (SDL
  locks it).
- The hang watch reads the address the game's code last entered (an
  atomic); the asset dump has a thread that writes its files (a queue under
  a mutex).
- The graphics driver's: llvmpipe's 4 rasterizer threads, its swapchain
  threads and the shader cache's.

What depends on what, per DS frame:

- Before the next DS frame can start: the emulation of this one (game
  code, ARM7, DMA, timers, the geometry engine), the 2D lines and the
  display capture into video memory (the game reads captures back, as the
  start of a battle does; those are always drawn by the processor, never
  by the GPU), the scene for the GPU (it reads textures from video memory as
  they are at the frame's end), the input for the next frame, and the
  settings that change the console.
- What can run a frame behind, from a copy of what the frame left: the
  GPU's captures, the upload, the 2D and 3D passes, the compose, the
  scaling and present, the vsync wait and the pictures between game frames
  (they read the last two scenes, the copies of video memory they need, and
  the clock). Nothing the GPU makes goes back into the emulated machine.
- The sound: the sound hardware's samples are made during the emulation;
  the mix with the replacement music and the resampling could run anywhere
  after.

### Worker threads: before and after

The same machine, the same scripted run as above, in real time (throttled,
as a player runs it, vsync on): 1,600 frames, 26.7 s on a console; 4x
widescreen; *Frame rate* Original and 120. "Before" is the program before
this work; Off, 2 and 4 are *Worker threads* (Auto is 4 on this machine).
Frames a second are the game's (59.83 is full speed); pictures a second are
those shown. Late frames: frames that ended after the next was due (the
game behind real time). CPU time per DS frame from `/proc` (each thread's
user and system time over the whole run, divided by 1,600).

| *Original* | Before | Off | 2 | 4 | Auto |
| --- | --- | --- | --- | --- | --- |
| Time for the 1,600 frames (s) | 73.4 | 72.1 | 31.1 | 30.5 | 30.7 |
| Field: frames / pictures a second | 15.0 / 15.0 | 15.3 / 15.3 | 55.0 / 6.6 | 57.4 / 7.9 | 59.8 / 9.5 |
| Battle: frames / pictures a second | 25.5 / 25.5 | 25.9 / 25.9 | 59.6 / 1.5 | 60.0 / 3.1 | 60.6 / 2.6 |
| Frame time, field / battle (ms, wall) | 66.8 / 39.3 | 60.9 / 38.5 | 18.4 / 16.7 | 17.3 / 16.7 | 17.7 / 16.8 |
| Late frames of 1,600 | (591 drops) | 628 | 95 | 72 | 108 |
| Main thread CPU per DS frame (ms) | 8.37 | 8.74 | 1.23 | 1.21 | as 4 |
| Emulation thread and its workers (ms) | – | – | 7.96 | 8.04 | as 4 |
| llvmpipe's threads (ms) | 119.8 | 114.1 | 48.7 | 47.8 | as 4 |

| *Frame rate 120* | Before | Off | 2 | 4 | Auto |
| --- | --- | --- | --- | --- | --- |
| Time for the 1,600 frames (s) | 71.4 | 77.7 | 30.8 | 31.0 | 30.9 |
| Field: frames / pictures a second | 15.1 / 15.1 | 14.5 / 14.5 | 57.2 / 7.3 | 57.2 / 7.4 | 56.5 / 8.2 |
| Battle: frames / pictures a second | 25.6 / 25.6 | 25.2 / 25.2 | 60.2 / 1.4 | 60.3 / 0.8 | 60.0 / 1.3 |
| Frame time, field / battle (ms, wall) | 63.5 / 39.0 | 64.8 / 40.0 | 17.5 / 16.7 | 17.7 / 16.9 | 17.9 / 16.7 |
| Late frames of 1,600 | (612 drops) | 669 | 78 | 111 | 70 |
| Main thread CPU per DS frame (ms) | 8.36 | 8.97 | 1.34 | 1.38 | as 4 |
| Emulation thread and its workers (ms) | – | – | 8.30 | 8.69 | as 4 |
| llvmpipe's threads (ms) | 119.7 | 115.3 | 48.9 | 49.4 | as 4 |

(Before had no late-frame column; its log counts the times it dropped time,
about the same thing. The frame times are wall time per DS frame from the
frame log: with Off one thread does all of a frame's work and waits for
llvmpipe; pipelined, the emulation's frame, paced to the console's.)

What it means:

- **The game keeps time.** With 2 threads or more the emulation runs at
  59.8 frames a second on the field and in the battle, in the frame-rate
  path too, where before it ran at 15 to 26 and paused or dropped time:
  the "game ran behind" pause is not used when pipelined, since the
  emulation never waits for present. The run's 4 s over 26.7 are the
  loads (the battle's start, the scene changes), where most of the late
  frames are.
- **The main thread does a seventh of the work**: 1.2 to 1.4 ms of CPU a DS
  frame instead of 8.4 to 9.0. The emulation's 8 ms a frame (the game's
  code, the ARM7, the geometry engine, the 2D lines, the packet's copies)
  moved to its own thread, which has 8.7 ms of the 16.7 to spare.
- **On this machine, the pictures are the limit.** It has no graphics card:
  llvmpipe does the GPU's work on the same 4 cores as the emulation. At 4x
  widescreen a picture takes it 40 to 80 ms on its 4 threads, and a
  battle's captures about 8 ms a frame (the time split above); a battle
  makes a capture each frame, and each must be made, since the next one is
  made from it. So with the game at full speed,
  llvmpipe shows 7 to 10 pictures a second on the field and 1 to 3 in the
  battle, where Off showed every frame of a game running at a quarter to
  half speed. With 120, the pictures between are left out: there is no time
  for them. On a computer with a graphics card the same work is a small
  part of a frame, and the pictures follow the game.
- Off is as before: the same code, the same pictures (the determinism tests
  below), and the same speed within the noise of these runs.

The CI machines are like this one (no graphics card, llvmpipe): their
numbers measure the processor's share, not what a player with a graphics
card sees.

### Where the time goes now, and native code for the game's functions

Measured again on the same machine (4 cores, llvmpipe), with all the work
since, by the scripted runs above (unthrottled, sync mode, mean per DS
frame in ms; 4x is 4x widescreen):

| Run | Total | Emulation (game code, ARM7, DMA, geometry, 2D lines and captures, scene) | Largest GPU parts |
| --- | --- | --- | --- |
| Field 1x | 35.3 | 5.2 | 3D raster 16.2, 2D 7.3, scene 2.7 |
| Battle 1x | 29.1 | 6.7 | 3D raster 12.8, 2D 4.1, scene 1.8 |
| Menu 1x | 26.2 | 5.0 | 3D raster 8.8, 2D 7.4, scene 1.3 |
| Field 4x | 62.4 | 6.5 | scene 18.4, compose (bottom) 17.1, present 11.9 |
| Battle 4x | 51.3 | 7.3 | present 11.1, compose (bottom) 10.1, scene 9.7 |
| Menu 4x | 132.7, now 57.7 | 5.6 | compose (bottom) 88.8, now 14.3; present 12.0 |

The menu at 4x was the one large cost that could go: compose blurred the
field under the menu for each pixel of each frame (up to 81 places of four
texels each). It is now blurred once for each capture (above); the picture
is within 2 of 255 of what it was.

`perf` over the battle run at 1x (1,600 frames): llvmpipe's shaders have
79 % of the samples, the program 10 %, the translated game code (the
game's own functions, `bright-dawn-game.so`) 0.8 %; the hottest of the
program's functions (video memory reads, the processor's 3D lines for the
captures, the 2D lines, the bus) are each under 0.7 %. Native versions of
the game's functions in place of the translated ones would therefore save
less than 1 % of the time, and none was made: the time is in the graphics
work, which a graphics card does in a small part of a frame.

### Work the GPU is spared

The amounts below are passes and pixels, not times: they are the same on
every machine. The frame log counts them for each frame: `gpu_passes` (what
`Hardware3D` draws; not copies, nor SDL's drawing into the window),
`gpu_pixels` (the pixels of the pictures those passes draw into, each point
of a pixel with MSAA) and `screens_reused`.

- **A screen that would come out as it is, is not drawn again.** The game
  makes a new 3D scene every second frame at most, and menus and the other
  screen often stand still, but each screen was drawn each frame.
  `Hardware3D::draw()` now keeps what the last picture of each screen was
  made of (`Made`) and gives that picture again when all of it is the same
  (`update_made()`): then nothing goes up, and neither the 2D pass (49,152
  pixels) nor compose (49,152 times the scale squared; 786,432 at 4x) runs.
  The picture made smaller for the window (`downscaled()`) and the one
  enlarged for *Sharp pixels, smooth edges* are kept with it.
  What is compared:

  | What goes in | Compared as |
  | --- | --- |
  | The 3D scene, its fog, depths, numbers, coverage and outlines | the scene's serial, and which drawing of it the targets hold |
  | The capture put in | a number given each time a capture is made; its map line by line |
  | The processor's 2D and its sides | pixel by pixel |
  | The 2D the GPU draws: registers of each line, palettes, sprites, the HUD's moves | byte by byte |
  | Video memory | where the pages the engine reads are, and their versions (`Video2D::versions`, which change with a page's contents: the game's menus write the same again each frame); and what changed there while the lines were drawn: the blocks, their lines and contents |
  | Brightness (also by time, *Frame rate*), effects, the 3D layer's scroll | byte by byte |
  | Scale, aspect, MSAA | new targets forget the pictures; so do another console and a reset of the graphics device |

  Only the contents count, not the frame or the packet they come in, so
  frames left out with *Worker threads* change nothing. A capture is always
  made. What is compared or copied for a screen is at most the 2D's own
  bytes (about 25 KB of lines and tables, or 264 KB of the processor's
  pixels), less than was sent to the GPU for it before.
  `tests/test_hardware_3d.cpp` changes each of these alone and compares
  the picture with one drawn anew, and checks that no pass runs with
  nothing changed. In the game (the European release, a new game, 4x, 61 to
  101 frames of each scene; compose passes, of those without the reuse):

  | Scene | Left out | All passes |
  | --- | --- | --- |
  | The makers' logos | 87 of 162 | 492 to 318 |
  | The title | 74 of 202 | 277 to 179 |
  | The menu before the name entry | 90 of 122 | 275 to 95 |
  | The name entry | 285 of 384 | 865 to 295 |
  | The story's first page | 120 of 162 | 242 to 122 |
  | The story's end, and the title again | 90 of 182 | 231 to 141 |
  | The first field scenes (2D on the top screen moves) | 65 of 264 | 796 to 666 |
  | There, with a tip over the field | 69 of 142 | 415 to 277 |
  | There, with talk | 30 of 122 | 368 to 308 |
  | All | 910 of 1742 | 3961 to 2401 |

  The window's pictures (every third frame) were the same with the reuse,
  without it, and by the version before it. Of the rest of the game nothing
  was measured (battles, menus on the field).

- **A screen with only 2D on it is made at the DS's size.** With no scene,
  no kept capture and nothing at a wide picture's sides, compose has only
  the DS's 256 by 192 pixels to show, but drew them at the 3D's scale.
  Now it draws 49,152 pixels, not that times the scale squared
  (`Hardware3D::small()`). In the window (`GameScreen::draw()`) that
  picture is shown as it is, without smoothing, where every filter shows
  each of its pixels as a plain block: at whole-number scales, on whole
  window pixels (`gfx::shows_blocks()`; the default, *Scaling: whole
  numbers*). Elsewhere (*Fill the window*, or bilinear with the 3D at a
  lower scale than the window's) the filters mix neighbours by the size of
  the picture they are given, so it is first enlarged to the size of the
  others, each pixel a block (`Hardware3D::whole()`): a copy in place of
  compose's work for each pixel, and the same picture. A copy of a wide
  picture clears its sides first, as a pass of its own: SDL 3.4's Vulkan
  blit, asked to clear and to cycle its target, clears one texture and
  draws into another. `tests/test_hardware_3d.cpp` compares these with the
  pictures composed at the full size, and what a window shows of them.

- **With MSAA, the first pass of a scene leaves out the colour.** MSAA's
  own pass draws all of the scene again and its colours replace the
  first's. The first pass now has two targets, not three (the depths with
  the fog marks, and the numbers): one write less for each pixel, and
  786,432 pixels of a target less at 4x. Its shaders (`scene.frag` with
  `NO_COLOUR`) work out only the alpha, by the same sums, as it says which
  pixels are drawn: no toon table or kept capture is read, and no texture
  at all for a decal or for a run nothing of which is left out (`whole`).
  The depths, marks and numbers are the same, bit for bit
  (`tests/test_hardware_3d.cpp`, 36 random scenes).

### The thread model

Settings, Graphics, *Worker threads* (Auto, Off, 2, 4, 8; `--threads` for a
run) sets how many threads the drawing may use. Auto is as many as the
computer has processors, at most 8, and Off on a computer with one. With
Off, everything runs on one thread, as before this work. With more than one,
from the start of the game:

- **The emulation thread** (`emulation`, 16 MB of stack, the crash log's
  alternate signal stack: `platform::guard_thread()`) runs the console:
  the game's code, the ARM7 and the sound, DMA, timers, the geometry
  engine, the 2D lines and the captures the game reads back, the 3D scene
  for the GPU, the sound's mix (`GameScreen::emulation_frame()`, called at
  each frame's end from `Console::on_frame`). It owns the console and
  everything in it; no other thread touches the console while it runs. It
  keeps time on a frame clock of its own (`SDL_DelayPrecise` to the next
  frame's time), so it never waits for vsync, present or the pictures
  between game frames. The save file is written by the save keeper's own
  thread from a copy of the chip (`nds::SaveKeeper`): it never waits for
  the disk either.
- **The main thread** owns the window, SDL's events, the menus, the
  settings, the GPU and everything drawn (`GameScreen::run_pipelined()`):
  each frame's GPU captures, the 2D and 3D passes, the compose, the
  scaling, present and the vsync wait, and with *Frame rate* the pictures
  between game frames, drawn with a 3D scene builder of its own from the
  copies the frame left (`nds::Display::scene_between()` is static: it
  reads only what it is given).
- **Workers** (`core::Workers`): the processor's 3D draws its lines on
  *Worker threads* minus one of them, each line written by one thread only.
- The others, as before: SDL's audio thread, the hang watch, the asset
  dump's writer, llvmpipe's threads.

**Frames handed over.** At the end of each frame, the emulation thread
copies what the drawing reads into a `FramePacket` (`app/frame_packet.h`):
the two screens' pictures and sides, the 2D lines and the video memory the
GPU's 2D reads, the 3D scene, the capture and its recipe, the 3D registers
and, with *Frame rate*, the scenes kept and a copy of video memory for the
pictures between. It hands the packet over through a `FramePipe`
(`app/frame_pipe.h`): a queue of at most 8 packets, made once and used
again, under one mutex with one condition variable. The main thread takes
them in order, makes each one's GPU capture (the next capture may be made
from it), and draws and shows the newest; the others' pictures are not
shown, as the frame clock leaves out pictures when the computer cannot keep
up. Nothing spins: the emulation thread sleeps on the condition variable
only when the queue is full (the main thread is 8 frames behind) or held;
the main thread sleeps there until a packet comes or the next picture
between is due. The rendering code reads a `FrameView`, pointers into the
console (Off) or into a packet, so the same code draws both ways.

**The main thread's hold.** Whatever changes the console (the menu, a
setting, the debug hotkeys, a GPU failure) holds the emulation between two
frames first (`FramePipe::park()`, returning once it is held), as if both
ran on one thread, and lets it go after. The emulation thread never reads
the settings or the window: the main thread publishes what it needs (an
`EmulationConfig`, the input sampled at that moment) under a mutex, and the
emulation thread takes a copy at the start of each frame.

**The GPU's backlog.** The main thread only hands work to the GPU; a slow
one (llvmpipe) does it later. Without a limit, the work handed over and what
it holds (Vulkan's descriptor sets, uniform buffers) grew until the process
had no memory mappings left. With the emulation on its own thread, the
GPU's passes wait for the oldest when 3 are in flight
(`Hardware3D::set_most_in_flight()`), and each picture waits for the
swapchain before present.

**Determinism.** The emulation runs exactly the same code at the same
emulated times with any number of threads: only host work moved. The input
of a scripted run (`--hold`, `--stick`) is applied by frame number; a
player's is sampled by the main thread and read at the start of the next
frame, as with Off. What a packet holds is a copy, taken at the frame's end,
of what the drawing read from the console at that moment with Off; the 3D
renderer's lines are each written by one worker, so its picture does not
depend on how many there are. `--state-hash FILE` writes, at the end of each
frame, a 64-bit FNV-1a hash of main memory, video memory and its bank
control, the palettes, OAM and the ARM9's registers. Checked:

- `tests/test_frame_pipe.cpp`: packets in order, the hold, a full queue; a
  packet is a copy of what the drawing reads; the state hash is the same
  for frames run alone, again, and with packets taken; the copy of video
  memory reads as the original; the 3D registers carry over; the processor's
  3D is the same bits with 1, 2, 4 and 8 threads.
- `tools/perf/compare_threads.sh BRIGHT_DAWN ROM --data DIR -- inputs`: runs
  the game (a scripted battle, the field, a menu) with Off and with 2, 4 and
  8, and compares every picture captured and the state hash of every frame.
- CI's *threads* job runs the unit tests under ThreadSanitizer
  (`-DBD_SANITIZE_THREAD=ON`).

Run with the cave save (every picture captured from frame 790 or 800 on,
and the state hash of every frame), each the same as Off:

| Run | Threads | Pictures the same | Frames with the same state |
| --- | --- | --- | --- |
| Field and battle, 4x widescreen, 120 | 4 | 161 of 161 | 1,600 of 1,600 |
| The field's menu opened and used, 4x widescreen, Original | 2 | 43 of 43 | 1,000 of 1,000 |
| Field and battle, 1x, 4:3, Original | 2 and 8 | 81 of 81 each | 1,600 of 1,600 each |
| Bottom screen only, field and battle, 4x widescreen, 60 | 4 | 51 of 51 | 1,300 of 1,300 |
| Field and battle, 1x, 4:3: the program before this work against Off | – | 81 of 81 | (no hash before) |

Pipelining is left off (with a line in the log saying why) where a run
needs the console and the drawing in step: Off, one processor, the debug
pause and step, `--dump-3d`, `--check-2d`, the frame log's sync mode and the
performance report. The thread count is read at the start of the game; a
change to or from Off takes effect at the next start.

### SIMD paths

`core/pixel_kernels.h` holds the pixel loops that are a loop over plain
pixels with no table and no branch per pixel, each in a plain C++ version
(the definition) and in SSE2 and AVX2 (x86-64) and NEON (arm64) versions:

- `six_to_rgba`: pictures of six bits a part into the bytes a texture
  takes (`gfx::to_rgba_bytes`: each screen the processor draws, uploaded
  every frame).
- `blend_555`: a display capture's blend of two sources, a line at a time
  (`Display::capture_line`, source 2 and 3).

The version is chosen once, by what the processor has (`cpuid` on MSVC,
`__builtin_cpu_supports` elsewhere; the AVX2 functions are compiled with a
target attribute, so the rest of the program needs no AVX2); SSE2 is in
every x86-64 processor and NEON in every arm64 one. `BD_SIMD=plain`, `sse2`,
`avx2` or `neon` chooses one (no better than the processor has) to compare
them. `tests/test_pixel_kernels.cpp` checks that every version available
gives the same bits as the plain one: every value of the 18 bits of a pixel,
every pair of parts at every pair of weights, and lengths that leave a
plain tail.

The 2D lines (`DisplayEngine::draw_extended`, `draw_layers`, `blend`), the
processor's 3D texels and the texture decoding are not loops of this kind:
each pixel reads video memory through the banks' mapping and a palette, with
a branch on the layer, the mode or the format. On this machine they are
each under 0.3 % of the samples, and the decoded textures are cached.

### SIMD gains

`BD_SIMD` and a benchmark of the two kernels (best of 200 runs, this
machine):

| Kernel | Plain | SSE2 | AVX2 |
| --- | --- | --- | --- |
| `six_to_rgba`, 1366 x 768 pixels (µs) | 1,300 | 554 | 315 |
| `blend_555`, a 256 x 192 capture (µs) | 192 | 38 | 36 |

In a frame: two processor-drawn screens are 98,304 pixels (0.12 ms plain,
0.03 AVX2), and a blended capture 0.19 ms plain, 0.04 SSE2. A quarter of a
millisecond at most, on the emulation thread.

### What else was measured, and left as it is

- **The 2D lines in bands of scanlines.** The 2D pictures are drawn by the
  GPU; the processor draws 2D lines only for battles and the captures the
  game reads back: 2.5 to 3.3 ms a frame, on the emulation thread, which
  has 8 ms of each 16.7 to spare. Bands would need each line's register
  writes recorded and replayed per band; for at most 3 ms on a thread that
  is not the limit, it was not done.
- **The processor's 3D** already draws its lines on the workers (one line,
  one thread), now as many as *Worker threads* says; its decoded textures
  are cached. Its share of the battle: 1 ms a frame.
- **Upscaling and the GPU's passes** are llvmpipe's, on its own 4 threads
  already; with a graphics card, the GPU's.
- **The sound.** Pipelined, the mix, the replacement music and the
  resampling run on the emulation thread, off the main thread. In the
  battle's profile they are 0.02 % of the samples (under 0.05 ms a frame):
  a thread of their own would cost more in hand-over than it saves. The
  samples are the same as before.
- **Background work.** The save file is written on a thread of its own
  (above). The GPU's pipelines are made when the game opens, before its
  first frame; replacement music is read from disk a little at a time as
  it plays (`audio::VorbisFile`); nothing else is loaded while the game
  runs.
- **LTO** (`-DCMAKE_INTERPROCEDURAL_OPTIMIZATION=ON`, GCC 13): the same
  unthrottled run (1x, Off, 1,600 frames), twice each: 47.0 and 49.0 s
  without, 48.3 and 52.4 s with. No gain to measure: the program's own code
  is a small part of a frame, and the game's code is in the game library,
  which the game builder compiles on the player's computer. Not used.
- **PGO** needs a profile of the program running the game, and so the
  game's ROM: CI has none, and a profile made from a run of the game is not
  kept in this repository. The code it would speed up is the same small
  part as LTO's. Not used.
- **The ARM7 or the game's code on threads of their own** would change
  when each processor sees the other's writes, and so the game's timing;
  not done (it would need the owner's go-ahead first).

## Building the game from your ROM

Without more, `bright-dawn` interprets every instruction of the game. The game
builder makes the game library (`bright-dawn-game.dll` on Windows,
`bright-dawn-game.so` on Linux): the game's code translated to C++ and
compiled for your computer, which `bright-dawn` loads when it plays, with the
interpreter behind it for whatever was not translated. The translation is
made from your ROM, on your computer; it is the game's own code, so it is
never in this repository or in a package.

In the launcher, *Build the game* does it, and shows its steps, its progress
and its output, with a button to stop it. Nothing needs installing first:

- **The compiler** is Zig 0.16.0 (its Clang), downloaded from the Python
  Package Index for the build, its checksum checked, into a temporary folder
  that is deleted afterwards with everything else the build made. *Compiler*
  (Settings, Builder) names one of your own instead, such as `clang++` or
  `g++`.
- **Python**, which runs the builder and the translator: on Windows, if none
  is installed, Python 3.13 is downloaded from NuGet for the build (checked
  and unpacked with Windows's own `curl` and `tar`) and deleted after it.
  Elsewhere the system's Python 3.10+ is used.

The build needs about 2 GB of free space while it runs, and a few minutes on
four cores. Only the library stays, in `game` in the user data folder, with
`build.log`, everything the build printed, beside it. A library is used only
by the version of `bright-dawn` it was built for; after an update, build it
again. Settings, Game, *Play the built game* turns it off; `--interpret-only`
does the same for one run.

From a source tree or a package, the same builder runs from the command line:

```bash
python3 tools/gamebuilder/build_game.py path/to/your-rom.nds --program build/bright-dawn
```

`--program` is the `bright-dawn` the library is for: it reads the game's code
out of the ROM (`bright-dawn --extract-code ROM FOLDER`) and names the version.
`--out` chooses where the library goes, `--compiler` a compiler of your own,
`--keep-temp` keeps the temporary folder for a look inside.

The built game was compared with the interpreted one from the start to the
name entry: the same, and about twice as fast (a release build on four
cores: 600 frames in 11 seconds instead of 24, unthrottled). It has been
played on from there, to battles. See [docs/BOOT.md](BOOT.md).

## Building

Requirements: CMake 3.20+ and a C++20 compiler. The window, `bright-dawn`,
uses SDL 3: the build downloads release 3.4.12 from the SDL project, checks it
against its SHA-256 and builds it in (`-DBD_SYSTEM_SDL=ON` uses an installed
SDL 3 instead; `-DBD_BUILD_APP=OFF` leaves the window out). On Linux, SDL
needs the development headers of the window systems it should support, for
example on Ubuntu `libx11-dev libxext-dev libxrandr-dev libxcursor-dev
libxi-dev libxfixes-dev libxss-dev libwayland-dev libxkbcommon-dev
wayland-protocols libegl-dev libudev-dev`; without them it builds for none
(`bright-dawn --video-drivers` lists what a build has). The tests that execute DS code
also need Python 3.10+ and Clang with its ARM backend, LLD and llvm-objcopy;
without them those tests are listed as disabled and everything else builds. Verified with GCC 13 and Clang 18
on Linux and with MSVC 2022 on Windows (CI). macOS should work but is
unverified: the CI job for it was never given a runner, so it was removed from
the matrix.

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
```

```bash
cmake --build build
```

```bash
ctest --test-dir build --output-on-failure
```

Developer options: `-DBD_SANITIZE=ON` (AddressSanitizer + UBSan on GCC/Clang),
`-DBD_WERROR=ON` (warnings as errors), `-DBD_BUILD_TESTS=OFF`,
`-DBD_STATIC_RUNTIME=ON` (self-contained binaries, as used for releases).

## Using bdtool

```bash
build/bdtool validate path/to/your-rom.nds
```

```bash
build/bdtool survey path/to/your-rom.nds
```

| Command | Purpose |
| --- | --- |
| `validate <rom>` | Exit status 0 only for an intact, recognised copy of the game |
| `info <rom>` | Header, program sizes, SDK version, and how the overlays are stored and whether they decode to the expected size |
| `list <rom>` | Every file in the ROM file system |
| `survey <rom>` | Classifies the contents by format, including archive members and compressed data, and summarises the overlays |
| `extract <rom> [--out DIR] [--code] [--members] [PATH...]` | Writes files to the per-user data directory; with `--code`, also the decompressed program code and a manifest of where each part loads; with `--members`, an archive as a folder with its files in it |
| `export <rom> PATH OUT` | Writes the textures, models, animations and sampled sounds of a file or folder of the ROM (`/` for all of it) as files other programs open ([below](#exporting-the-games-pictures-models-and-sounds)) |
| `mods <rom> [FOLDER]` | Which of the game's files the mods in a folder (or one mod) replace, and what of them is not used and why ([MODS.md](MODS.md)) |
| `pack <lz10\|lz11\|lz40> <file> <new file>` | Compresses a file the way the game's files are |
| `boot <rom or code directory> [--instructions N]` | Runs the game's start-up code in the interpreter and reports what it asked of the machine. A development diagnostic; it does not run the game |

### Exporting the game's pictures, models and sounds

```bash
build/bdtool export path/to/your-rom.nds model/btlchr/pc path/to/a/folder
```

**What it writes is the game's data, in another form. It is for your own use
only: never put it in the repository, attach it to an issue or share it.**
Choose a folder outside the repository. Each export has a `READ ME.txt` that
says the same and lists what was left out.

For each file of the ROM there is a folder with its path, and in it, for an
archive, one for each of its files, by number:

- 3D textures (`.nsbtx`, and those in models) as PNG pictures, once for each
  palette the models beside them use them with. Painted over, they can go into
  a mod ([MODS.md](MODS.md#textures-as-pictures)).
- Models (`.nsbmd`, also in `.cbmdl` files) as glTF 2.0 (`.glb`), which Blender
  opens, with skeleton, weights, materials, textures and the animations that
  belong to them (`.nsbca`, also the battle characters' own kind). Which
  animation is for which model no file says: it is the one beside it with its
  name, or the only one with as many nodes.
- Sampled sounds as WAV with their loop points: the wave archives' (`waves`)
  and the streams (`streams`) of the sound archive. The music is not among
  them: it is sequences, played with these waves (Debug, Dump assets records
  it).

Seen on the European ROM: the whole of it takes under a minute and gives
20,921 textures, 5,337 models with 7,756 animations, 762 waves and 45 streams;
no file failed, and every model passes the Khronos glTF validator. A sample of
the pictures, models and animations was looked at. 38 animations have no model
in the ROM.

What is missing or different: parts that turn to the viewer stand still (1,020
models have some), a texture that is turned on its model is not (376
materials), texture, material and visibility animations are not read, and
corners moved by more than four nodes keep the four largest shares (56 models).
Meshes the game shows only at times are left out, unless a model has no others.
Animations run at the 30 frames a second the game draws at, which is an
assumption. Many long waves drift away from the middle, as on the console
(`src/assets/sound_files.h`).

### How you can help

Build the repository, run `bdtool validate`, `bdtool info`, `bdtool survey` and
`bdtool boot` on your ROM and share the output, including its first line, which names the build. It
contains file names, sizes, addresses and statistics only, no game content. [docs/ROM_SURVEY.md](ROM_SURVEY.md) lists the questions that
are still open.

## Code map (graphify)

[graphify](https://github.com/Graphify-Labs/graphify) maps the repository's
code and docs into a graph that can be asked questions, which is quicker than
searching the files. Claude Code uses it on this project (see
[CLAUDE.md](../CLAUDE.md)); anyone can.

```bash
uv tool install graphifyy==0.9.112
```

```bash
graphify update .
```

The map is made on your computer, without a model, in about 20 seconds, in
`graphify-out/` (not committed). It holds only files git would keep:
graphify follows `.gitignore`, so your ROM and anything made from it are never
read. `.graphifyignore` leaves out Dear ImGui. Then, for example:

```bash
graphify query "how does translated code fall back to the interpreter"
```

```bash
graphify explain "TranslatedEntry"
```

`graphify-out/graph.html` shows the map in a browser.

## Repository layout

```
src/core       Error handling, bounds-checked byte access, checksums, the log
src/platform   Operating-system services: per-user data directory, frame pacing,
               the settings file, crashes noted in the log
src/rom        ROM validation, file system, archives, decompression, format detection
src/mods       Mods: their folders, and their files in the place of the game's
src/runtime    Runs translated code, with the interpreter behind it
src/nds        The console around the processor: memory, registers, interrupts, timing, BIOS calls
src/assets     The game's own formats decoded: the menus' font and screen-sized pictures; 3D
               textures, models, animations and samples, and their export (bdtool export);
               painted textures put back, also finer than the game's
src/gfx        Where the screens go in a window; their pixels for the window system
src/audio      The replacement music: which files, and their loops
src/input      Bindings of keys and controller buttons, scripted input
src/game       What is known of the game's memory: skipping the opening, analog walking
src/ui         Bright Dawn's settings, described; following the game builder
src/debug      The frame log, the frame stepper, the performance report, the known GPU issues and the asset dump
src/app        bright-dawn: the window (SDL 3), launcher, settings book, game screen
src/app/shaders    The shaders; hardware_shaders.h holds them compiled
tools/gamebuilder  Builds the game library from the user's ROM
tools/translator   Machine code to C++
tools/release      Writes the description of each pre-release
tools/status       The project map: its data, and what makes the README's part and the page
tools/shaders      Compiles the shaders
tools/icon         Makes the program's icon files from the SVG
tools/perf         Compares runs with and without worker threads
third_party    SkyEmu's ARM core (the interpreter), Dear ImGui and stb (each with its licence), melonDS's notice
tools/bdtool   Command-line inspection tool
tests          Unit and end-to-end tests, with a synthetic ROM generator
tests/guest    Guest test corpus: reference results for executors of DS code
docs           Assessment, roadmap, architecture, and what has been learned about the game
```
