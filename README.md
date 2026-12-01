# Urban Strike for the Amiga with a Warp card

**Urban Strike** (Electronic Arts, 1994) on the Amiga. The game never came out on the Amiga,
though its forerunners Desert Strike and Jungle Strike did. This port runs the **original Mega
Drive code natively on the 68060** of a Warp card: the 68000 code of the cartridge is not
emulated, only the Mega Drive hardware (the VDP picture chip, the sound, the pads) is replaced by
Amiga code.

**This is a special port for the Amiga 500 / 1200 / 3000 / 4000 with a Warp accelerator card:
Warp 560, Warp 1240, Warp 1260, Warp 1260 Extreme or Warp 7060.** It was ported and tested on an
A4000 with a Warp 7060 and an A1200 with a Warp 1260 Extreme (68060). The Warp's graphics card
makes full speed possible: every frame of the game, synchronised with the screen, at 50 Hz (like
the European console) or 60 Hz (like the US one), following the screen mode.

- the original game, full speed, every frame, on an RTG screen
- a settings window: Paula or AHI sound, the sound of a real helicopter (optional), keyboard
  with changeable keys, joystick with 1 or 2 buttons, CD32 pad
- joystick play: fire as Start in the menus, a selection dash in the main menu, the weapon of
  each button shown in the corner during missions
- weapons A = Gun, B = Hydra, C = Hellfire; Esc asks before quitting, P pauses
- **bug reports from the game**: F10 saves a picture and the state of the game and opens
  the report window on the Workbench (WarpReport, common to the Mega Drive ports), which
  sends them with your description to the game server

## Play it

The release is in [`releases/amiga`](releases/amiga): `UrbanStrike-<version>.zip`, also unpacked
next to it. On the Amiga: `UnZip UrbanStrike-<version>.zip -d Work:Games`, then put your ROM
into `UrbanStrike/rom` and double-click **Urban Strike**. Read
[`UrbanStrike_en.txt`](releases/amiga/UrbanStrike/doc/UrbanStrike_en.txt) (Polish:
[`UrbanStrike.txt`](releases/amiga/UrbanStrike/doc/UrbanStrike.txt)),
[`Install.txt`](releases/amiga/UrbanStrike/doc/Install.txt) and the release history
[`UrbanStrike_release_en.txt`](releases/amiga/UrbanStrike/doc/UrbanStrike_release_en.txt).

**Requirements:** an Amiga with a 68060 (Warp card), Fast RAM, AmigaOS 3.2, RTG (Picasso96),
`mmu.library` (MMULib by Thomas Richter, tested with version 47). Bug reports need a TCP/IP stack.

**The ROM is not included.** You need your own dump of the cartridge **Urban Strike (USA, Europe)**,
2 097 152 bytes, SHA-1 `897a8f6a08d6d7d6e5316f8047532b3e4603e705`, as
`UrbanStrike/rom/urbanstrike.md`. The program reads it at start; the game code is never stored
in this repository or in the release.

The recordings of the game's sounds in `sounds/` are included with the permission of their
author; the real helicopter sound comes from a film by the author of the port.

## How it works

The 68000 code runs on the 68060 under `mmu.library`: the Mega Drive address space
(ROM at `$000000`, RAM at `$FF0000`) is mapped into the game's own MMU context, accesses to the
Mega Drive hardware fault and are handled by a fast bus error handler, the VBlank interrupt is
delivered as a task exception, and the game's busy waits for the next frame are patched into
real waits. The VDP picture is drawn by a renderer with tile caches into an 8-bit RTG screen,
triple buffered and synchronised with the screen's refresh. Sound: the game's calls to its
sound library are taken over and played from recordings through Paula or AHI.

The full story, the measurements and the knowledge of the Mega Drive hardware gathered on the
way: [`docs/PORTING.md`](docs/PORTING.md).

## Building

- Amiga: bebbo's gcc in Docker (`amigadev/crosstools:m68k-amigaos-gcc10`):
  `port/amiga/native/build.ps1` (the game), `port/amiga/launcher/build.ps1` (the settings window).
- PC reference version (Musashi + SDL2, MSYS2 UCRT64): `port/pc/build.ps1`.
- Release: `sh tools/make_release.sh` (checks that no ROM bytes are in the release:
  `tools/find_rom_bytes.py`).

## Licence

The code of the port (`md/`, `port/`, `tools/`) is under the GNU GPL 2 ([`COPYING`](COPYING)).
Musashi (`port/pc/third_party/Musashi`) and Nuked-OPN2 (`port/pc/third_party/nuked-opn2`) have
their own licences. Urban Strike and its ROM belong to Electronic Arts; they are not part of
this repository.
