# Changelog

All notable changes to the GBCR GUI and the command-line flasher are listed
here. The format follows [Keep a Changelog](https://keepachangelog.com/en/1.1.0/),
and the project uses [semantic versioning](https://semver.org/). The GUI and
`cartflash` are released together under one version, `PROGRAM_VERSION` in
`gui/src/config.h`:

* **MAJOR**: options, file formats or behaviour that users rely on change
  incompatibly, or support for a reader firmware major version is dropped.
* **MINOR**: new features, or support for a new reader firmware version.
* **PATCH**: fixes.

Each release lists the reader firmware it needs; see the firmware's own
[changelog](https://github.com/ifilot/gameboy-cartridge-reader/blob/master/firmware/32u4/CHANGELOG.md).

## [2.0.0] - 2026-12-07

Needs reader firmware 3.x (`STATUS00`) to write cartridges; the ATF1502
cartridge is written faster with the `WB` command of firmware 3.1 or later,
and firmware 3.2.0 or later is updated without pressing the reset button.

### Added

- `cartflash`: a command-line flasher in C for Windows and Linux for the
  writable cartridges: `info`, `flash`, `verify`, `read` and `watch`. It
  finds the reader by its USB ID, refuses firmware other than 3.x, and is
  tested against a simulated reader. The Windows release includes
  `cartflash.exe`.
- Both writable cartridges in the GUI and in `cartflash`, detected
  automatically: the simple SST39SF010 cartridge (32 KiB, sector erase
  through AUDIO) and the ATF1502 cartridge (SST39SF010/020/040, up to
  512 KiB, bank by bank). The two tell them apart by whether the flash ID
  still answers with an even bank selected. The GUI shows the detected
  cartridge in its flash panel, writes ROMs of any size up to the
  cartridge's, and backs up the ATF1502 cartridge through its own bank
  register. Both warn when a ROM's header asks for save RAM or a mapper the
  cartridge lacks, and say so when a cartridge is not seated well.
- Reader firmware updates in the GUI (**Help → Update reader firmware…**):
  a published release from GitHub or a local `.hex` file, written and
  verified through the reader's Caterina bootloader. Reader firmware 3.2.0
  or later restarts into the bootloader by itself (`BOOTLOAD`); older
  firmware needs one press of the reset button. The GUI checks the file and
  the bootloader before erasing, and writes the reset vector last so an
  interrupted update leaves the reader in its bootloader.
- Qt Test suites (GUI, and a simulated serial reader on Linux), a Windows
  MSYS2 build helper and a runtime deployment script.
- A debug log window backed by an application-wide log.

### Changed

- Ported to Qt 6; CMake is the primary build system.
- Redesigned main window: card panels, grouped cartridge details with status
  marks, a connection status light, and icons (Lucide) on all buttons and
  menu items.
- One `CartridgeJob` worker replaces the per-operation reader threads.
- The GUI writes cartridges with `cartflash`'s cartridge code
  (`cli/src/cart.c`) instead of its own; it no longer requires exactly
  32 KiB, and selects bank 1 before writing, where it used to fail with a
  wrong-chip error on an ATF1502 cartridge left on an even bank.
- The flash panel shows an unbranded cartridge drawn in code instead of a
  photo.
- Moved from the reader repository to its own repository. `cartflash` started
  as a Python script in kakuro-gb and was rewritten in C here.

## [1.0.0] - 2024-03-30

The Qt 5 GUI, released in the reader repository's `v1.0.0` (2025-01-14):
read ROMs, back up and restore save RAM, flash SST39SF010 cartridges, and
extract Game Boy Camera photos.
