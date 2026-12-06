# Changelog

All notable changes to the GBCR GUI and the command-line flasher are listed
here. The format follows [Keep a Changelog](https://keepachangelog.com/en/1.1.0/),
and the project uses [semantic versioning](https://semver.org/). The GUI and
`cartflash.py` are released together under one version:

* **MAJOR**: options, file formats or behaviour that users rely on change
  incompatibly, or support for a reader firmware major version is dropped.
* **MINOR**: new features, or support for a new reader firmware version.
* **PATCH**: fixes.

Each release lists the reader firmware it needs; see the firmware's own
[changelog](https://github.com/ifilot/gameboy-cartridge-reader/blob/master/firmware/32u4/CHANGELOG.md).

## [2.0.0] - unreleased

Needs reader firmware 3.x (`STATUS00`); `cartflash.py` uses the faster
`WB` command with firmware 3.1 or later.

### Added

- `cartflash.py`: a command-line flasher for the ATF1502AS flash cartridge
  (up to 512 KiB): `info`, `flash`, `verify`, `read` and `watch`.
- Qt Test suites (GUI, and a simulated serial reader on Linux), a Windows
  MSYS2 build helper and a runtime deployment script.
- A debug log window backed by an application-wide log.

### Changed

- Ported to Qt 6; CMake is the primary build system.
- Redesigned main window: card panels, grouped cartridge details with status
  marks, a connection status light, and icons (Lucide) on all buttons and
  menu items.
- One `CartridgeJob` worker replaces the per-operation reader threads.
- The flash panel shows an unbranded cartridge drawn in code instead of a
  photo.
- Moved from the reader repository to its own repository, together with
  `cartflash.py` from kakuro-gb.

## [1.0.0] - 2024-03-30

The Qt 5 GUI, released in the reader repository's `v1.0.0` (2025-01-14):
read ROMs, back up and restore save RAM, flash SST39SF010 cartridges, and
extract Game Boy Camera photos.
