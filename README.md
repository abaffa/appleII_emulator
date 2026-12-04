# AppleII Emulator
This is an AppleII Emulator for Baffa-6502 Homebrew Computer Project and running AppleII+ rom.

Project may be compiled using GCC/Mingw and Microsoft Visual C++

. MSVC Project at /6502_vc/ folder

![basic1](imgs/basic1.jpg?raw=true "AppleII Basic")

![basic2](imgs/basic2.jpg?raw=true "AppleII Basic: Listing Program")

![choplifter1](imgs/chop1.jpg?raw=true "Choplifter Game")

![choplifter2](imgs/chop2.jpg?raw=true "Choplifter Game")


## Machine configuration

Apple ][+ with 48K, 1.023 MHz 6502 (59.92 frames per second) and these cards:

| Slot | Card | Notes |
|------|------|-------|
| 0 | Saturn 128K RAM Board | language card compatible, 8 x 16K banks (`$C080-$C08F`) |
| 2 | Super Serial Card | 6551 ACIA, serial line = TCP port 1977 (`telnet localhost 1977`) |
| 3 | Videx Videoterm | 80 columns, enabled by `PR#3`, soft video switch on AN0 |
| 4 | Microsoft Z80 SoftCard | Z80 at ~2 MHz, CPU switch by writing to `$C400` (`$E400` on the Z80) |
| 5 | Mockingboard | 2 x 6522 + 2 x AY-3-8910, stereo, timer IRQs |
| 6 | Disk II interface | drive 1 and drive 2, `.dsk` `.do` `.po` `.nib`, read and write |
| 7 | ProDOS ROM drive | `GamesWithFirmware.po`, only when there is no disk in drive 1 |

`-mb4` puts the Mockingboard in slot 4 and removes the Z80 SoftCard (slot 5 stays empty). Most games look for the Mockingboard in slot 4.

The Apple ][+ autostart ROM boots the highest slot with a bootable card, so the ProDOS ROM drive (slot 7) is only installed when no disk is inserted in drive 1 (or when `-s7` is used).

## ROM files

They are loaded from the working directory:

| File | Contents |
|------|----------|
| `appleIIp.rom` | Apple ][+ ROM (64K image with the ROM at `$D000-$FFFF`, a 12K file also works) |
| `appleII_video_small.rom` | character generator |
| `videx_firmware.rom`, `videx_chars.rom` | Videx Videoterm firmware (1K) and character ROM (4K) |
| `disk2.rom` | Disk II boot PROM 341-0027 (P5, 256 bytes) - **not included** |
| `ssc.rom` | Super Serial Card firmware 341-0065 (2K) - **not included** |

`disk2.rom` and `ssc.rom` must be copied to the working directory (AppleWin has them as `DISK2.rom` and `SSC.rom`). Without `disk2.rom` the slot 6 card can't boot; without `ssc.rom` the serial card still works at the register level but `PR#2`/`IN#2` don't.

## Build

Linux (needs `libsdl2-dev`):

    make -f Makefile_linux
    ./bin/main -d1 mydisk.dsk

Windows: `Makefile` / `Makefile_win` (MinGW, SDL2 headers in `include/SDL2` and libraries in `lib`) or the Visual Studio project in `6502_vc`.

## Usage

    main [options] [disk image]

    -d1 <file> / -d2 <file>  Disk II drive 1 / drive 2 (slot 6)
    -s7 <file>               ProDOS ROM drive image in slot 7
    -nos7                    no card in slot 7
    -mb4                     Mockingboard in slot 4, removes the Z80 SoftCard
    -noz80 -nomb -nossc -novidex -nosaturn   remove a card
    -port <n>                Super Serial Card TCP port (default 1977, 0 = off)
    -rom <file>  -video <file>  -disk2rom <file>  -sscrom <file>
    -mono                    monochrome monitor
    -warp                    run as fast as possible
    -nosound                 no audio
    -scale <n>               window scale (default 2)

    test / automation:
    -headless                no window and no sound
    -frames <n>              stop after n frames (60 per second)
    -type <text>             type the text (\n = RETURN) after -typeat frames (default 120)
    -dump                    print the text screen when finished
    -screenshot <file.bmp>   save the screen when finished
    -serialecho              copy the serial card output to stdout
    -wav <file>              record the sound
    -trace <n>               print every 6502 instruction from frame n on

Keys:

| Key | Function |
|-----|----------|
| Ctrl+F12 / Ctrl+Del | RESET |
| Ctrl+Shift+F12 | power off / on |
| F9 | color / monochrome |
| F10 | full screen |
| F11 | warp speed |
| Shift+Insert | paste the clipboard as keystrokes |
| Left Alt / Right Alt | paddle buttons 0 / 1 (a joystick is used when connected) |
| drop a file on the window | insert the disk in drive 1 (hold Shift: drive 2) |

Changes written by the Apple to `.dsk`/`.do`/`.po`/`.nib` images are saved back to the file when the disk is ejected and when the emulator exits.

Example, running a game that needs a Mockingboard in slot 4:

    ./bin/main -mb4 -d1 game.dsk

Example, Super Serial Card: `telnet localhost 1977`, then on the Apple `PR#2` / `IN#2`.

## Credits

. 6502 core based on Fake6502 / MoarNES CPU by Mike Chambers (GPL v2)

. Z80 core by Nicolas Allemand, https://github.com/superzazu/z80 (MIT license, `src/z80.cpp`)

. Videx Videoterm based on Apple II Simulator by Peter Koch


-----BEGIN LICENSE NOTICE----- 

AppleII Emulator

Copyright (C) 2023  Augusto Baffa, (baffa-6502.baffasoft.com.br)

This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with this program; if not, write to the Free Software
Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301, USA.

-----END LICENSE NOTICE----- 
