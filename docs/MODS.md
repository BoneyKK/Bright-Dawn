# Mods

A mod is a folder of files that Bright Dawn gives the game in place of the
game's own. Your ROM is not changed, and switching the mod off brings the
game's own files back at the next start.

**Not tried with the real game yet.** What is below is tested with ROM images
the test suite generates, read as a game reads them. How the real game takes
a file of another size or content is still to be found out.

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
  game unpacks what it reads. Give a file as the game's own is: compressed if
  that one is, else not. Bright Dawn does not compress it for you; it only
  warns when the two differ. `bdtool survey` tells which kinds are compressed.
- **Archives.** Many files are archives (NARC) of others. An archive is
  replaced as a whole; there is no way yet to replace one file in it.
- **The program is not replaced**: ARM9, ARM7 and the overlays. The built game
  is made from the ROM's own code, so other code would not be what runs. Such
  files are refused.
- **No new files.** The game knows its files by number, and a mod cannot add
  one.
- **The sound archive** (`.sdat`) can be replaced like any file. For music
  alone, Ogg Vorbis files in the `music` folder are much simpler
  ([DEVELOPMENT.md](DEVELOPMENT.md#using-bright-dawn), Replacement music).

### Which mod wins

Mods are taken in the order of their folders' names, small and capital
letters alike. When two have the same file, **the later one is used**: `b`
wins over `a`, `20-signs` over `10-signs`. Rename a folder to change its
place. The log names every file that two mods have, and whose is used. Other
files of the two mods are not affected.

### What is refused

Each has a line in the log, and the game's own file (or an earlier mod's) is
used: a file the game does not have, or has with other capitals; an empty
file, or one over 128 MiB; a file for which there is no room; part of the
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

The table has no checksum. The header is not changed: it says where the table
is, and that stays the same. The ROM file is only read, and the checks of it
(and the built game) see it as it is. All of this is settled, and the files
are read into memory, before the game starts, so it does not matter that the
game keeps the table. Without mods there are no such places and every read
is what it was.

Not known until it is tried with the real game: whether it compares addresses
with the size of the chip that the header names (new files are put below that
size as long as there is room), and whether any file is read other than
through the table.
