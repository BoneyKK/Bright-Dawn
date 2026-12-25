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
archive that has none of that name, or that is no archive; part of the
program; a link, whether to a file or a folder (links are never followed, so
nothing outside the mod's folder is read); a file that cannot be read.

### Sharing a mod

**A mod you share must not contain the game's own files.** They belong to the
game's makers, and a file you changed a little is still mostly theirs. Share
only what you made yourself. If a mod needs something of the game, share the
steps (or a tool) that make the file from the player's own ROM. Mods with game
files are not accepted in this repository or its issues.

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
  scene: changed on the screen. Their **colours** did not change with the
  palettes in those files, so the game seems to take those from elsewhere;
- the sound archive in a new place, unchanged, and files read from past the
  end of the 256 MiB chip: the same pictures and the same sound.

Not known: anything later in the game, whether any file is read other than
through the table, and how much larger than its own a file may be before the
game's memory for it is full.
