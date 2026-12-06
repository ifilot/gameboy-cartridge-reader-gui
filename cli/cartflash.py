#!/usr/bin/env python3
"""Flash the gb-cart (ATF1502AS mapper + SST39SF0x0) with the Game Boy
Cartridge Reader (GBCR, firmware GBCR-AVR-V3).

    cartflash.py info
    cartflash.py flash testrom.gb
    cartflash.py verify testrom.gb
    cartflash.py read dump.gb [--banks 32]
    cartflash.py watch          (live view of the data lines, for repairs)

Under WSL the reader is a Windows COM port: run it with the Windows Python
(python.exe, with pyserial). Without --port it uses the port with the
reader's USB ID (2341:0036) that answers READINFO as a GBCR.

How the cartridge is written
----------------------------
The flash's A14..A18 come from the CPLD: in 0x4000-0x7FFF they are the bank
register (0x2000-0x27FF, bank 0 reads as 1), in 0x0000-0x3FFF they are 0.
SST commands need flash A14 = 1 at 0x5555, so they only work while an odd
bank is selected. The reader writes the flash with AUDIO as WE#
(WRSThhhh, 256 bytes, programmed and checked by the firmware) and the bus
with WR (WRhhhhvv), which the CPLD also passes to the flash outside the
register window.

  bank 0       odd bank selected, WRST at 0x0000-0x3FFF
  odd bank N   bank N selected, WRST at 0x4000-0x7FFF
  even bank N  firmware 3.1+: WBhhhhbb, 256 bytes; the firmware selects
               bank 1 for the unlock and bank N for the data itself.
               Older firmware: per byte, with WR: bank 1, AA>5555, 55>2AAA,
               A0>5555, bank N, data>address (about 17 s per bank).
               The bank switch in between is a write the flash does not see.

Erasing is a chip erase with WR. Every bank is read back and compared.
"""
from __future__ import annotations

import argparse
import sys
import time

import serial
from serial.tools import list_ports

# Released together with the GUI: keep equal to PROGRAM_VERSION in
# gui/src/config.h (CI checks it).
__version__ = "2.0.0"
FIRMWARE_MAJOR = 3                          # the protocol this version speaks

BANK = 0x4000
BLOCK = 0x1000
READER_USB = (0x2341, 0x0036)
CHIPS = {0xB5: ("SST39SF010", 8), 0xB6: ("SST39SF020", 16), 0xB7: ("SST39SF040", 32)}
STATUS = {0: "ok", 1: "invalid command", 2: "invalid address", 3: "transfer timeout",
          4: "flash timeout", 5: "verify failed or not erased", 6: "diagnostic firmware",
          7: "unsupported flash ID", 8: "interrupted"}
BATCH = 32          # WR commands in flight; many more overrun the reader


class CartError(Exception):
    pass


def wr(address: int, value: int) -> bytes:
    return b"WR%04X%02X" % (address, value)


class Reader:
    def __init__(self, port: str):
        self.port = port
        self.s = serial.Serial(port, 115200, timeout=3)
        # A DTR drop starts a new session: it unlocks a reader that an
        # aborted transfer left discarding its input.
        self.s.dtr = False
        time.sleep(0.1)
        self.s.dtr = True
        time.sleep(0.2)
        self.s.reset_input_buffer()
        info = self.command(b"READINFO", 16)
        if not info.startswith(b"GBCR-AVR-V"):
            raise CartError(f"{port}: not a GBCR reader ({info!r})")
        self.version = info.split(b"\0")[0].decode("ascii", "replace")
        try:
            numbers = tuple(int(n) for n in self.version.rsplit("V", 1)[1].split("."))
        except ValueError:
            raise CartError(f"{port}: unreadable firmware version ({info!r})") from None
        if numbers[0] != FIRMWARE_MAJOR:
            raise CartError(f"{port}: firmware {self.version} is not supported; "
                            f"cartflash {__version__} needs firmware {FIRMWARE_MAJOR}.x")
        self.banked = numbers >= (3, 1)          # WBhhhhbb, new in 3.1.0
        self.command(b"STATUS00", 2)            # clear an old failure

    def command(self, cmd: bytes, reply: int = 0) -> bytes:
        self.s.write(cmd)
        echo = self.s.read(8)
        if echo != cmd:
            raise CartError(f"reader echoed {echo!r} to {cmd!r}")
        data = self.s.read(reply) if reply else b""
        if len(data) != reply:
            raise CartError(f"{cmd.decode()}: {len(data)} of {reply} bytes")
        return data

    def writes(self, cmds: list[bytes]) -> None:
        for i in range(0, len(cmds), BATCH):
            blob = b"".join(cmds[i:i + BATCH])
            self.s.write(blob)
            if self.s.read(len(blob)) != blob:
                raise CartError("reader lost WR commands")

    def check(self, what: str) -> None:
        status = self.command(b"STATUS00", 2)[0]
        if status:
            raise CartError(f"{what}: reader reports {status} ({STATUS.get(status, '?')})")

    def block(self, address: int) -> bytes:
        return self.command(b"RDBK%04X" % address, BLOCK)


class Cart:
    def __init__(self, reader: Reader):
        self.r = reader

    def select(self, bank: int) -> None:
        self.r.writes([wr(0x2000, bank)])

    def read_bank(self, bank: int) -> bytes:
        if bank == 0:
            base = 0x0000
        else:
            self.select(bank)
            base = 0x4000
        return b"".join(self.r.block(base + o) for o in range(0, BANK, BLOCK))

    def probe(self) -> tuple[str, int]:
        """Check that the cartridge answers and return (chip, banks)."""
        data = self.r.block(0x0000)
        if all(b == (i & 0xFF) for i, b in enumerate(data)):
            raise CartError(
                "the cartridge does not drive the data bus (every byte reads back as\n"
                "  the low address byte): check that it is seated, its power, and the\n"
                "  flash's solder joints and orientation")
        self.select(1)                                  # odd: unlock needs A14 = 1
        maker, device = self.r.command(b"DEVIDSST", 2)
        if maker != 0xBF or device not in CHIPS:
            raise CartError(f"flash ID {maker:02X} {device:02X}, expected BF B5/B6/B7")
        return CHIPS[device]

    def chip_erase(self) -> None:
        self.select(1)
        self.r.writes([wr(0x5555, 0xAA), wr(0x2AAA, 0x55), wr(0x5555, 0x80),
                       wr(0x5555, 0xAA), wr(0x2AAA, 0x55), wr(0x5555, 0x10)])
        deadline = time.monotonic() + 2.0                # datasheet: 100 ms max
        while time.monotonic() < deadline:
            time.sleep(0.05)
            if self.r.block(0x0000) == b"\xFF" * BLOCK:
                return
        raise CartError("chip erase did not finish (block 0x0000 is not blank)")

    def program_wrst(self, bank: int, data: bytes) -> None:
        self.select(1 if bank == 0 else bank)
        base = 0x0000 if bank == 0 else 0x4000
        for o in range(0, BANK, 256):
            chunk = data[o:o + 256]
            if chunk != b"\xFF" * 256:
                self.r.command(b"WRST%04X" % (base + o))
                self.r.s.write(chunk)
        self.r.check(f"bank {bank}")

    def program_wr(self, bank: int, data: bytes, offsets=None) -> None:
        cmds = []
        for o in (range(BANK) if offsets is None else offsets):
            if data[o] != 0xFF:
                cmds += [wr(0x2000, 1), wr(0x5555, 0xAA), wr(0x2AAA, 0x55),
                         wr(0x5555, 0xA0), wr(0x2000, bank), wr(0x4000 + o, data[o])]
        self.r.writes(cmds)

    def program_wb(self, bank: int, data: bytes) -> None:
        for o in range(0, BANK, 256):
            chunk = data[o:o + 256]
            if chunk != b"\xFF" * 256:
                self.r.command(b"WB%04X%02X" % (0x4000 + o, bank))
                self.r.s.write(chunk)
        self.r.check(f"bank {bank}")

    def program(self, bank: int, data: bytes) -> None:
        if bank & 1 or bank == 0:
            self.program_wrst(bank, data)
        elif self.r.banked:
            self.program_wb(bank, data)
        else:
            self.program_wr(bank, data)

    def verify(self, bank: int, data: bytes, retry: bool = False) -> None:
        got = self.read_bank(bank)
        bad = [o for o in range(BANK) if got[o] != data[o]]
        if bad and retry and bank & 1 == 0 and bank:
            # A byte that only needs more bits cleared can be programmed again.
            if all(got[o] & data[o] == data[o] for o in bad):
                self.program_wr(bank, data, bad)
                return self.verify(bank, data)
        if bad:
            o = bad[0]
            base = 0 if bank == 0 else 0x4000
            raise CartError(f"bank {bank}: {len(bad)} bytes differ, first at "
                            f"{base + o:04X}: {got[o]:02X}, expected {data[o]:02X}"
                            + hint(got, data))


def hint(got: bytes, want: bytes) -> str:
    if got == b"\xFF" * BANK:
        return "\n  (the bank is blank: nothing was programmed there)"
    return ""


def driven_lines(data: bytes, base: int) -> str:
    """D7..D0: '#' when the cartridge drives the line, '.' when it floats
    (it then keeps the low address byte the reader put on the bus)."""
    out = ""
    for bit in range(7, -1, -1):
        floating = all(((b ^ (base + i)) >> bit) & 1 == 0 for i, b in enumerate(data))
        out += "." if floating else "#"
    return out


def watch(reader: Reader) -> None:
    print("D7..D0 as seen at 0x0000 and 0x4000 ('#' driven, '.' floating); Ctrl+C stops", flush=True)
    last = None
    while True:
        low, high = reader.block(0x0000), reader.block(0x4000)
        state = (f"0x0000 {driven_lines(low, 0x0000)}  0x4000 {driven_lines(high, 0x4000)}"
                 f"  halves {'equal' if low == high else 'differ'}")
        if state != last:
            print(time.strftime("%H:%M:%S"), state, flush=True)
            last = state
        time.sleep(0.5)


def find_port() -> str:
    for p in list_ports.comports():
        if (p.vid, p.pid) == READER_USB:
            return p.device
    raise CartError("no GBCR reader found (USB 2341:0036); give --port")


def load(path: str, banks: int) -> list[bytes]:
    rom = open(path, "rb").read()
    if len(rom) > banks * BANK:
        raise CartError(f"{path}: {len(rom) // 1024} KiB does not fit in {banks * 16} KiB")
    rom += b"\xFF" * (-len(rom) % BANK)
    return [rom[i:i + BANK] for i in range(0, len(rom), BANK)]


def progress(text: str) -> None:
    print(f"\r{text:<60}", end="", flush=True)


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--version", action="version",
                    version=f"cartflash {__version__} (reader firmware {FIRMWARE_MAJOR}.x)")
    ap.add_argument("--port", help="serial port of the reader (default: find it)")
    sub = ap.add_subparsers(dest="cmd", required=True)
    sub.add_parser("info", help="show the flash and the ROM header")
    p = sub.add_parser("flash", help="erase the chip, program a ROM and verify it")
    p.add_argument("rom")
    p = sub.add_parser("verify", help="compare the cartridge with a ROM")
    p.add_argument("rom")
    p = sub.add_parser("read", help="dump the cartridge")
    p.add_argument("out")
    p.add_argument("--banks", type=int, help="banks of 16 KiB (default: the chip size)")
    sub.add_parser("watch", help="show live which data lines the cartridge drives")
    args = ap.parse_args()

    try:
        port = args.port or find_port()
        reader = Reader(port)
        if args.cmd == "watch":
            try:
                watch(reader)
            except KeyboardInterrupt:
                print()
            return 0
        cart = Cart(reader)
        chip, banks = cart.probe()
        print(f"{port}: {reader.version}, {chip}, {banks} banks of 16 KiB")

        if args.cmd == "info":
            header = cart.read_bank(0)[0x100:0x150]
            title = "".join(chr(c) if 32 <= c < 127 else "." for c in header[0x34:0x44].split(b"\0")[0])
            print(f"title {title!r}, type {header[0x47]:02X}, ROM size code {header[0x48]:02X}")

        elif args.cmd == "flash":
            image = load(args.rom, banks)
            t = time.monotonic()
            progress("erasing")
            cart.chip_erase()
            for b, data in enumerate(image):
                slow = not (b & 1 or b == 0 or reader.banked)
                progress(f"bank {b:2}/{len(image) - 1}: programming"
                         + (" (byte by byte)" if slow else ""))
                cart.program(b, data)
                progress(f"bank {b:2}/{len(image) - 1}: verifying")
                cart.verify(b, data, retry=True)
            progress(f"{args.rom}: {len(image) * 16} KiB written and verified "
                     f"in {time.monotonic() - t:.0f} s")
            print()

        elif args.cmd == "verify":
            image = load(args.rom, banks)
            for b, data in enumerate(image):
                progress(f"bank {b:2}/{len(image) - 1}: verifying")
                cart.verify(b, data)
            progress(f"{args.rom}: matches")
            print()

        elif args.cmd == "read":
            n = args.banks or banks
            with open(args.out, "wb") as f:
                for b in range(n):
                    progress(f"bank {b:2}/{n - 1}: reading")
                    f.write(cart.read_bank(b))
            progress(f"{args.out}: {n * 16} KiB")
            print()
        return 0

    except (CartError, serial.SerialException, OSError) as e:
        print(f"\nerror: {e}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
