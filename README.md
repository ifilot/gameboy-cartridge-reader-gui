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
| [cli/](cli/) | `cartflash.py`: flash, verify and dump the ATF1502AS + SST39SF0x0 flash cartridge |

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

![Graphical User Interface](img/screenshot_gui.png)

### Bundled games

These games come with the GUI and can be flashed to a writable cartridge:

* [Quartet](https://makrill.itch.io/quartet)
* [Flappybird](https://github.com/pashutk/flappybird-gameboy)

## Command line: cartflash.py

`cartflash.py` flashes the ATF1502AS-based flash cartridge (up to 512 KiB,
32 banks). It needs Python 3 with pyserial.

```sh
python cli/cartflash.py info                 # reader firmware, flash chip, ROM header
python cli/cartflash.py flash testrom.gb     # erase, program and verify
python cli/cartflash.py verify testrom.gb
python cli/cartflash.py read dump.gb --banks 32
python cli/cartflash.py watch                # live view of the data lines, for repairs
```

Without `--port` it finds the reader by its USB ID (2341:0036) and checks
that it answers as a GBCR. Under WSL, run it with the Windows Python
(`python.exe`) so that it can open the COM port.

Reader firmware 3.1.0 or later writes even banks with the banked flash command
`WB` (512 KiB in about 45 s); older firmware needs six bus writes per byte
(about 4 minutes).

## Versions

The GUI and `cartflash.py` are released together under one
[semantic version](https://semver.org/) (`PROGRAM_VERSION` in
[gui/src/config.h](gui/src/config.h) and `__version__` in
[cli/cartflash.py](cli/cartflash.py); CI checks that they agree), tagged
`vX.Y.Z`. [CHANGELOG.md](CHANGELOG.md) lists the changes and the reader
firmware each release needs.

| GUI and CLI | Reader firmware |
|---|---|
| 2.0.0 | 3.x (`WB` for faster flashing with 3.1 or later) |
| 1.0.0 | 2.0.0 |
