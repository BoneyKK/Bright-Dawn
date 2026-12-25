# Mods

A mod is a folder of files that Bright Dawn gives the game in place of the
game's own. Your ROM is not changed, and switching the mod off brings the
game's own files back at the next start.

**Tried with the real game, but only its beginning**: from the start to the
first minute of the first scene. See [what was tried](#what-was-tried-with-the-real-game).

## Using mods

1. Open the launcher's Mods page, and there *Open the folder*: `mods` in the
   user data folder (Windows: `%LOCALAPPDATA%\BrightDawn\mods`; Linux:
   `~/.local/share/bright-dawn/mods`).
2. Unpack each mod into it as a folder of its own. ZIP archives are not read.
3. *Look again*, and switch *Use mods* on. Every mod in the folder is then
   used, except those you switch off one by one.
4. Start the game. Mods are read when it starts: a change counts from the
   next start.

*Use mods* is off until you switch it on. `--mods` and `--no-mods` set it for
one run. The choice is kept in the settings file (`mods.enabled`, and
`mods.switched_off` for the mods switched off).

Bright Dawn runs nothing of a mod: it is data for the game only. But the game
does not expect other files than its own. A bad one can make it stop, or do
wrong things and then save them, and the save is the same one with and without
mods. Keep a copy of your save (`saves` in the user data folder). When you
report a problem, try it without mods first.

## Making a mod

```
mods/
  better-signs/
    mod.ini
    files/
      data/sign.bin
```

Under `files` lies each new file, with the path the file it replaces has in
the ROM. `bdtool list` names the ROM's files and `bdtool extract` writes them
in the same layout ([DEVELOPMENT.md](DEVELOPMENT.md#using-bdtool)): copy the
ones you change. Capitals must be as in the ROM. A name that Windows cannot
hold has `%XX` in place of some characters, as `extract` writes it.

`mod.ini` may be left out. It is UTF-8 text, a line for each:

```ini
name = Better signs
author = Someone
version = 1.0
description = Signs that can be read from afar.
```

To see what the mod would do, without running the game:

```bash
build/bdtool mods path/to/your-rom.nds path/to/better-signs
```

It lists each file of the game that is replaced, and what of the mod is not
used and why. The same is in the log of each run with mods (lines with
`mods`).

What to know about the files:

- **Size.** A new file can be smaller or larger than the game's own, up to
  128 MiB. All of them have to fit, with the game's data, in the 512 MiB of
  the largest cartridge: for the European ROM that leaves about 297 MiB.
  Whether the game has room in its memory for a larger file is another
  question.
- **Compression.** Most of the game's files are compressed (LZ40), and the
  game unpacks what it reads. You can leave a file as it is: where the game's
  own is compressed, Bright Dawn compresses yours the same way when the game
  starts (LZ10, LZ11 or LZ40; twice, if the own one is), makes sure that it
  unpacks to the same bytes, and says so in the log. The file must then be
  smaller than 16 MiB, the most such a file can say it holds. A file that is
  compressed already is used as it is, unless it is LZ40 without the mark for
  the end: some tools leave that out, the game stops at such a file, and so it
  is compressed anew (only not inside an archive that you give whole). When it is compressed in another way
  than the game's own, or that one is not compressed at all, there is a
  warning.
- **Archives.** Many files are archives (NARC, `.narc` and `.cbarc`) of
  others. You can replace a whole archive, or single files in it: see below.
- **The program is not replaced**: ARM9, ARM7 and the overlays. The built game
  is made from the ROM's own code, so other code would not be what runs. Such
  files are refused.
- **No new files.** The game knows its files by number, and a mod cannot add
  one.
- **The sound archive** (`.sdat`) can be replaced like any file. For music
  alone, Ogg Vorbis files in the `music` folder are much simpler
  ([DEVELOPMENT.md](DEVELOPMENT.md#using-bright-dawn), Replacement music).

### Files in archives

To replace a file in an archive, make a folder with the archive's name in its
place, and put the file in there:

```
files/data/people.narc/hero.nsbtx
files/data/people.narc/0007.bin
```

The first is the archive's file `hero.nsbtx`. Many archives have no names for
their files, or not for all: such a file goes by its number, from `0000.bin`
on (always `.bin`, whatever it holds). The folder needs only the files you
change. To get an archive's files in this layout:

```bash
build/bdtool extract path/to/your-rom.nds --members --out some-folder data/people.narc
```

When the game starts, Bright Dawn makes the archive anew in memory: the
number, order and names of its files stay, and so do the contents of all you
did not replace. It is compressed as a whole if the game's own is, and each
new file in it if the file it replaces is. An archive in an archive is one
more folder. Files cannot be added to an archive.

### Textures as pictures

The textures of the game's 3D models and maps can be replaced by PNG files,
one by one. `bdtool export` writes them
([DEVELOPMENT.md](DEVELOPMENT.md#exporting-the-games-pictures-models-and-sounds)),
and a mod has a painted one **at the same path and under the same name**:

```bash
build/bdtool export path/to/your-rom.nds map/field path/to/a/folder
```

Say this wrote `map/field/field.nsbtx/stone.png` (a made-up name) in that
folder. Then:

1. Open it in a paint program and paint over it. Keep the size, or make it
   larger for a finer picture ([below](#pictures-finer-than-the-games)).
2. Save it as PNG, not interlaced, as
   `mods/red-stones/files/map/field/field.nsbtx/stone.png`.
3. See what becomes of it, without running the game:

   ```bash
   build/bdtool mods path/to/your-rom.nds path/to/mods/red-stones
   ```

   ```
   map/field/field.nsbtx/stone.png: the picture of red-stones; it has 40 colours, reduced to the 15 there is room for
   ```

For a texture in an archive the path has the archive's folder and the number
of the file in it, as the export writes it: `chr/hero.narc/0003/stone.png`.
(The file's name in the archive will do as well as its number.) Put only the
pictures you painted in the mod, not the whole export.

When the game starts, each picture is turned into what the texture was: its
size, its format, its place in its file. What you did not paint over stays as
it was to the bit. The DS's formats set limits, and where a picture had to
give way, the log and `bdtool mods` say so:

- **Size.** The picture has the texture's size, or is a whole number of times
  as large ([below](#pictures-finer-than-the-games)). Any other is refused.
- **Colours.** The DS has 32 steps each of red, green and blue. Most textures
  have a palette, of 4, 8, 16, 32 or 256 colours. More colours are reduced to
  those that fit best, without dithering. (Format 5, in blocks of 4 by 4
  pixels with up to 4 colours each, has no palette of the usual kind; the
  game has two such textures.)
- **Clear parts.** Some formats have 8 or 32 steps from clear to full, others
  only the two: half and more counts as full. Some textures have no clear
  parts at all; a clear pixel in one gets the colour that the file has for it.
- **Shared palettes.** Several textures of a file can use one palette. Those
  you did not paint keep their colours: yours gets the places that no texture
  uses, or a palette of its own if the file allows it and it stays small (512
  bytes a file), or else the nearest of the colours that are there. Only
  what lies in the same folder or archive is looked at for who uses what.
- **Two pictures of one texture.** `stone.png` and `stone.moss_pl.png` are the
  same texture in two palettes. Changing its colours one for one changes one
  of them; painting anything else changes both.

Of two mods with the same picture the later one's is used, as with files; one
that cannot be used leaves the place to the earlier. When a mod replaces the
whole file, pictures of the same or a later mod go into that one.

PNG files with 1 to 16 bits a colour are read, with a palette or without, with
or without transparency, up to 2048 pixels a side. Colour profiles are not
applied. Models, animations and the 2D pictures (menus, text) cannot be
replaced by files in common formats yet.

### Pictures finer than the game's

A picture can be 2 to 8 times as large as the texture, the same number both
ways: for one of 64 x 32 pixels, 128 x 64, 192 x 96 and so on up to 512 x 256.
No side can be longer than 2048 pixels. It goes to the same place under the
same name; nothing else is needed. `bdtool mods` and the log then say, for
example, `the picture of red-stones, 4 times as fine`.

You see it where the graphics hardware draws the 3D (Settings, Graphics, *3D
drawing*; it does from the start) at more than the DS's resolution (*3D
resolution*). It is there with all
its colours and pixels, repeated, mirrored, lit and smoothed as the game and
your settings have it for the texture. Where a texture without half-clear
parts is replaced, each pixel of the picture is drawn or not, by whether it is
at least half there.

The game itself gets a picture of the texture's own size, each pixel the
average of those in its place. That one is drawn by the processor's 3D, at the
DS's resolution, and where the game draws the texture so small that the finer
picture would not show. What stands above on colours, clear parts and palettes
is about that one. Where its average is nearly the game's own colour (up to
two of the DS's 32 steps), the game's own stays: enlarging the game's picture
with a program, which changes colours a little, then brings no new ones for
which there may be no room.

**How it is known where the picture belongs.** The game moves its textures
about in video memory, so Bright Dawn looks at what a texture is there: all its
pixels with the colours it is drawn with. It shows the finer picture only where
these are to the last bit what the game was given. So:

- When the game changes the texture's colours (a fade, a palette animation),
  draws into it, or uses it with another palette, it has the texture's own size
  for as long as that lasts. A texture that is used with several palettes has a
  picture for each (`stone.png` and `stone.moss_pl.png`): give each its own.
- Two finer pictures for textures that are the same in the game's size cannot
  be told apart, and neither is shown. If the pictures are the same too, there
  is no question, and it is shown for both.
- The game has many textures several times, in several files. One that you did
  not replace, but that is the same in all its pixels and colours, gets the
  finer picture too. That is so when you only made a texture finer. If you
  painted it over, only the file you replaced has it: when a picture does not
  show in the game, another file has the texture that is drawn.
- A picture that is all of one colour in the game's size is not shown: too many
  other textures can be the same.

The finer pictures of all mods together can take 256 MiB of memory (4 bytes a
pixel: 1,000 pictures of 256 x 256). In one scene as many are shown as fit on
4096 x 4096 pixels. The others are shown in the game's size; the log says so.

### The colours of characters

Characters in the field are archives in `flmodel`. **Most of them are not
drawn with the palette in their own file.** The game has three palettes for
all of them, which it loads at the start from `flmodel/pltttest1.nsbtx`,
`pltttest2.nsbtx` and `pltttest3.nsbtx`; the one in the character's file is a
copy that is not used. Which one it is says a number in the character's
`mdl.mdlr`: after the letters `PLTT`, a zero byte and the four bytes
`04 00 00 00`, it is 0, 1 or 3 for the three files in turn. With a 2 there, the
character is drawn with the palette of its own file.

With pictures you need not care: paint the character, and

- if it has only colours that its palette has, it stays with the shared one;
- if not, Bright Dawn puts the 2 there and gives it a palette of its own, with
  at most 127 colours beside the first.

The same is done with the number when you replace `mdl.nsbtxbin` as a whole
file with other colours, unless your mod has a `mdl.mdlr` too.

The game has room for 3 KiB of such palettes on the screen at a time, in which
some of its own models have theirs. A palette of 128 colours takes 256 bytes,
so about ten painted characters fit; a whole file with 256 colours takes 512,
and only five of those fit. What the game does with one more was not tried.
If you want to be sure, keep to the colours of the shared palette.

To change the colours of **all** characters of a palette at once, replace its
`pltttest` file as a whole. Its picture is not drawn, so a PNG for it is
refused.

### Compressing a file yourself

You need this only to see how large a file gets, or for a file that lies where
Bright Dawn does not look (inside a format other than NARC):

```bash
build/bdtool pack lz40 sign.bin sign.lz
```

The kinds are `lz10`, `lz11` and `lz40`. The new file must not be there yet.

### Which mod wins

Mods are taken in the order of their folders' names, small and capital
letters alike. When two have the same file, **the later one is used**: `b`
wins over `a`, `20-signs` over `10-signs`. Rename a folder to change its
place. The log names every file that two mods have, and whose is used. Other
files of the two mods are not affected.

Files in an archive count one by one: two mods can each replace other files of
the same archive. When a mod replaces a **whole archive**, what earlier mods
have for files in it is not used, and files of later mods go into the new
archive, by the names and numbers it has. A new file for an archive's file
that is an archive too counts as whole in the same way.

### What is refused

Each has a line in the log, and the game's own file (or an earlier mod's) is
used: a file the game does not have, or has with other capitals; an empty
file, or one over 128 MiB; a file for which there is no room; a file for an
archive that has none of that name, or that is no archive; a picture
whose size is neither its texture's nor 2 to 8 times that, for a texture that
is not there, or that is no PNG file; part of the program; a link, whether to a file or a folder (links are never followed, so
nothing outside the mod's folder is read); a file that cannot be read.

### Sharing a mod

**A mod you share must not contain the game's own files.** They belong to the
game's makers, and a file you changed a little is still mostly theirs. Share
only what you made yourself. If a mod needs something of the game, share the
steps (or a tool) that make the file from the player's own ROM. An exported
picture that you painted over a little is one of the game's files too. Mods
with game files are not accepted in this repository or its issues.

## How it works

The game finds a file by its number in the cartridge's file allocation table,
which holds where each file starts and ends. It reads the table, and then the
file, through the cartridge slot, with the processor or by DMA. Nothing in the
game's code is changed. The console's cartridge (`src/nds/cartridge.h`) can
hold other bytes than the ROM image in some places (`src/rom/image_patch.h`),
and mods use that for two things (`src/mods/replacements.h`):

- the new files, each on a block of 512 bytes of its own, after the end of the
  ROM's data. That is first the empty rest of the chip (the European ROM uses
  214 of 256 MiB; the rest is checked to be empty), then the addresses past
  its end;
- the table, a copy whose entries for the replaced files point there.

An archive with files of mods is made from the game's own (`narc_with` in
`src/rom/narc.h`): the table of its files is written anew, each file starts at
a multiple of what the files of the original start at, the space between is
filled as there, and names and other data are copied. What is compressed
(`src/rom/pack.h`) keeps to what the console's own unpackers can do as well as
the game's: in particular no copy from one byte back, which data unpacked
straight to video memory cannot have.

A picture goes the other way round of `bdtool export`: the same code names the
pictures of a file (`src/assets/texture_names.h`), the picture becomes texels
and colours (`src/assets/texture_paint.h`), and the texture file goes into its
archive and compression as any other. All of the game's 20,921 exported
pictures but nine are found again under their names and change no byte when
given back as they are. (Six of the nine lie in archives nested deeper than is
looked into, and three are the pictures of the shared palettes.)
`src/assets/shared_palette.h` has what is known of the characters' palettes.

A finer picture is averaged down first (`src/assets/fine_picture.h`). When all
files are made, each such texture is read from the file as the game will get
it, in the palette it will be drawn with, and the finer picture is put into a
table by those texels (`src/nds/fine_textures.h`). How it is drawn:
[DEVELOPMENT.md](DEVELOPMENT.md#using-bright-dawn), *Finer textures of mods*.

In the real ROM's own LZ40 files the mark for the end is always there, and the
game needs it. Compressed here, the 14,989 files and archive members it has in
LZ40 come out 0.4 percent smaller together than its own; 1,146 are larger,
the worst by 6 percent, and none by more than 196 bytes.

The table has no checksum. The header is not changed: it says where the table
is, and that stays the same. The ROM file is only read, and the checks of it
(and the built game) see it as it is. All of this is settled, and the files
are read into memory, before the game starts, so it does not matter that the
game keeps the table. Without mods there are no such places and every read
is what it was.

## What was tried with the real game

With the European version and the built game, up to about 2,500 frames from
the start (logos, title, name, the first scene), pictures taken every 20 or
100 frames and compared with a run without mods:

- a file given as it is in the ROM, only in its new place: the same pictures;
- the 140 files read in that time (the sound archive and the program aside),
  given uncompressed, the archives as folders with all their files: the same
  pictures up to the first scene. In it everything looked the same, but the
  scene ran about a frame apart, as files of another size take another time
  to read;
- a changed text, a changed logo, and one that is many times larger when
  compressed than the game's own: all as changed on the screen;
- one file in each of nine archives, the textures of people in the first
  scene: changed on the screen, but not their colours, which come from the
  shared palettes ([above](#the-colours-of-characters)). With those files
  changed the people had the new colours, and with the 2 in its `mdl.mdlr` one
  of them had those of its own file;
- painted pictures: two characters in the first scene, one in each of two runs,
  and the 17 textures without clear parts of its land made grey. They looked as
  painted. With five characters painted, the palettes of their own that the
  game had loaded took 1,104 of its 3,072 bytes;
- pictures 4 times as fine: the 16 textures of the first scene's land and
  buildings, at 4 times the DS's resolution, once enlarged smoothly and once
  with a grid along the edges of the game's pixels. The grid's lines lay on
  those edges everywhere, and the rest of the picture stayed in its place.
  All 47 textures drawn up to there that the game's files have as 3D textures
  had the very pixels of their exported pictures. A character, seen
  close in a later scene, had its finer picture too;
- the sound archive in a new place, unchanged, and files read from past the
  end of the 256 MiB chip: the same pictures and the same sound.

Not known: anything later in the game, whether any file is read other than
through the table, and how much larger than its own a file may be before the
game's memory for it is full.
