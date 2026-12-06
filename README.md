# Gameboy Cartridge Reader: GUI and command line

[![build](https://github.com/ifilot/gameboy-cartridge-reader-gui/actions/workflows/build.yml/badge.svg)](https://github.com/ifilot/gameboy-cartridge-reader-gui/actions/workflows/build.yml)
[![License: GPL v3](https://img.shields.io/badge/License-GPLv3-blue.svg)](https://www.gnu.org/licenses/gpl-3.0)

Host software for the [Gameboy Cartridge Reader](https://github.com/ifilot/gameboy-cartridge-reader)
(GBCR): a Qt 6 desktop application and a command-line flasher. Both talk to
the reader's firmware over its USB serial protocol, which is documented in the
[firmware guide](https://github.com/ifilot/gameboy-cartridge-reader/blob/master/firmware/32u4/README.md).
The writable cartridges are in
[gameboy-cartridges](https://github.com/ifilot/gameboy-cartridges).

> [!NOTE]
> Download a Windows 64-bit installer for the GUI [via this link](https://github.com/ifilot/gameboy-cartridge-reader-gui/releases/latest/download/gbcr-installer-win64.exe)

| Folder | Contents |
|---|---|
| [gui/](gui/) | Qt 6 application: read ROMs, back up and restore saves, flash writable cartridges, Game Boy Camera photos |
| [cli/](cli/) | `cartflash` (C, Windows and Linux): flash, verify and dump the writable cartridges |

> [!IMPORTANT]
> Please be aware of copyright laws regarding Gameboy and Gameboy Color games.
> Making copies of game data is prohibited in many countries unless you own the
> original cartridge and are creating a backup for personal use where such
> actions are legally permitted. This project is intended solely for
> **educational purposes** and **lawful personal** use.

## GUI

The GUI reads ROM data from cartridges, backs up and writes save files,
verifies data, shows cartridge metadata (title, game ID) and flashes custom or
homebrew games to writable cartridges. It also extracts photos from the
[Game Boy Camera](https://en.wikipedia.org/wiki/Game_Boy_Camera) and exports
them in a choice of color palettes.

See the [GUI build guide](gui/README.md) for Linux and MSYS2 builds,
diagnostics and the architecture.

### Writable cartridges

The GUI and `cartflash` write both writable cartridges from
[gameboy-cartridges](https://github.com/ifilot/gameboy-cartridges) and tell
them apart by themselves; there is nothing to choose:

| Cartridge | Flash | ROM size | How it is written |
|---|---|---|---|
| Simple (`gb-cart-sst39sf010`) | SST39SF010 (an 020 or 040 also fits) | 32 KiB | Sector erase and `WRST`, through AUDIO |
| ATF1502 (`gb-cart-atf1502`) | SST39SF010, 020 or 040 | 128, 256 or 512 KiB | Chip erase, then bank by bank (`WB` with firmware 3.1+) |

Detection only reads and switches banks. It selects bank 1 and reads the
flash ID, then selects bank 2 and reads it again: the ATF1502's bank register
moves the flash's A14, so the ID no longer answers there, while the simple
cartridge has no bank register and still answers. Reading the header in the
GUI detects the cartridge, and writing detects it again in case it was
swapped. Both programs warn when a ROM's header asks for save RAM or a mapper
the cartridge does not have, and refuse a ROM larger than the cartridge.

![GBCR 2.0 main window on Windows 11, before connecting to a reader](img/screenshot_gui.png)

### Bundled ROMs

These ROMs come with the GUI and can be flashed to a writable cartridge from
**Select bundled ROM…**:

* [Quartet](https://makrill.itch.io/quartet)
* [Flappybird](https://github.com/pashutk/flappybird-gameboy)
* Diagnostics cartridge

### Updating the reader firmware

**Help → Update reader firmware…** installs reader firmware from the
[firmware releases](https://github.com/ifilot/gameboy-cartridge-reader/releases)
(`gbcr-vX.Y.Z.hex`) or from a `.hex` file of your own, such as a local build or
the USB-only diagnostic image. The release list only offers firmware for the
protocol this GUI speaks (3.x). The GUI writes the firmware through the
reader's Caterina USB bootloader:

* A reader with firmware 3.2.0 or later restarts into its bootloader on its
  own (`BOOTLOAD` command). With older firmware, or when the GUI is not
  connected, the GUI asks you to press the reset button on the reader once.
* Before erasing, the GUI checks the file (Intel HEX checksums, a GBCR-AVR
  identity, nothing at or above 0x7000 where the bootloader lives) and the
  bootloader (Caterina, ATmega32U4 signature). It then erases, writes and
  verifies every page, and starts the new firmware only after that.
* The first page (the reset vector) is written last. If the update is
  interrupted, the reader stays in its bootloader instead of starting a
  half-written image. Press reset and install again.

## Command line: cartflash

`cartflash` flashes both [writable cartridges](#writable-cartridges): the
simple 32 KiB cartridge and the ATF1502 cartridge (up to 512 KiB, 32 banks).
It is plain C11 for Windows and Linux, without dependencies; the Windows
release ships `cartflash.exe` next to the GUI. The GUI uses the same
cartridge code ([cli/src/cart.c](cli/src/cart.c)).

```sh
cartflash info                       # reader firmware, cartridge, flash chip, ROM header
cartflash flash testrom.gb           # erase, program and verify
cartflash verify testrom.gb
cartflash read dump.gb --banks 8     # default: the whole cartridge
cartflash watch                      # live view of the data lines, for repairs
```

`info` shows what was detected, for example
`COM10: GBCR-AVR-V3.1.0, ATF1502 cartridge, SST39SF040, 512 KiB (32 banks of 16 KiB)`.

Without `--port` it finds the reader by its USB ID (2341:0036): through
SetupAPI on Windows, through `/sys/class/tty` on Linux (`/dev/ttyACM0`; your
user needs access to it, usually through the `dialout` group). Under WSL,
use the Windows build: COM ports are not visible in WSL.

On the ATF1502 cartridge, reader firmware 3.1.0 or later writes even banks
with the banked flash command `WB` (512 KiB in about 45 s); firmware 3.0
needs six bus writes per byte (about 4 minutes). The simple cartridge needs
nothing beyond firmware 3.0.

### Building

```sh
cmake -S cli -B build-cli
cmake --build build-cli --config Release
ctest --test-dir build-cli -C Release      # against a simulated reader
```

This works with GCC or Clang on Linux and with MSVC or MinGW on Windows. The
tests run every command against an in-memory reader that simulates the
firmware, the flash and either cartridge (the ATF1502's bank register, or the
simple board's AUDIO-only writes); on Linux a second test drives the serial
code through a pseudo-terminal. The GUI's Linux tests use the same simulated
reader.

## Versions

The GUI and `cartflash` are released together under one
[semantic version](https://semver.org/) (`PROGRAM_VERSION` in
[gui/src/config.h](gui/src/config.h), which both include), tagged
`vX.Y.Z`. [CHANGELOG.md](CHANGELOG.md) lists the changes and the reader
firmware each release needs.

| GUI and CLI | Reader firmware |
|---|---|
| 2.0.0 | 3.x (`WB` for faster flashing with 3.1 or later; firmware updates without the reset button with 3.2 or later) |
| 1.0.0 | 2.0.0 |
