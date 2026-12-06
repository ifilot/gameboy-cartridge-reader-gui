/*
 * The reader protocol and the writable cartridges.
 *
 * The two cartridges
 * ------------------
 * Both have the flash's CE# on A15 and OE# on RD, and both are written by
 * the reader with AUDIO (cartridge pin 31) as the flash's WE#.
 *
 * Simple (gb-cart-sst39sf010): flash A0..A14 are the cartridge's, A15..A18
 * are tied low; the cartridge's WR is not connected. 32 KiB, no bank
 * register, and only AUDIO writes reach the flash: sector erase (ESSThhhh)
 * and WRSThhhh at 0x0000-0x7FFF.
 *
 * ATF1502 (gb-cart-atf1502): the flash's A14..A18 come from the CPLD: in
 * 0x4000-0x7FFF they are the bank register (0x2000-0x27FF, bank 0 reads as
 * 1), in 0x0000-0x3FFF they are 0. SST commands need flash A14 = 1 at
 * 0x5555, so they only work while an odd bank is selected. The CPLD also
 * passes the bus's WR (WRhhhhvv) to the flash outside the register window.
 *
 *   bank 0       odd bank selected, WRST at 0x0000-0x3FFF
 *   odd bank N   bank N selected, WRST at 0x4000-0x7FFF
 *   even bank N  firmware 3.1+: WBhhhhbb, 256 bytes; the firmware selects
 *                bank 1 for the unlock and bank N for the data itself.
 *                Older firmware: per byte, with WR: bank 1, AA>5555,
 *                55>2AAA, A0>5555, bank N, data>address (about 17 s per
 *                bank). The bank switch in between is a write the flash
 *                does not see.
 *
 * Erasing is a chip erase with WR. Every bank is read back and compared.
 *
 * Telling them apart
 * ------------------
 * The flash ID (DEVIDSST, an AUDIO command sequence) answers on both with
 * bank 1 selected. With bank 2 selected the ATF1502 puts flash A14 = 0 at
 * 0x5555, the unlock misses, and the "ID" is the ROM's own first two bytes;
 * the simple cartridge ignores the bank write and still answers.
 */
#include "cartflash.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TIMEOUT_MS 3000u
#define BATCH      32u      /* WR commands in flight; many more overrun the reader */
#define CHUNK      256u     /* one WRST or WB */
#define CMD        8u       /* every command is eight ASCII bytes */
#define SECTOR     0x1000u  /* one ESST */

static char error_text[512];

int cf_fail(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(error_text, sizeof error_text, fmt, ap);
    va_end(ap);
    return -1;
}

const char *cf_error(void)
{
    return error_text;
}

/* Bytes as text for messages: printable ASCII, the rest as \xHH. */
static const char *quoted(const uint8_t *p, size_t n)
{
    static char text[4 * 32 + 1];
    size_t i, k = 0;
    for (i = 0; i < n && i < 32; i++) {
        if (p[i] >= 32 && p[i] < 127 && p[i] != '\\')
            text[k++] = (char)p[i];
        else
            k += (size_t)snprintf(text + k, sizeof text - k, "\\x%02X", p[i]);
    }
    text[k] = '\0';
    return text;
}

static int all_ff(const uint8_t *p, size_t n)
{
    size_t i;
    for (i = 0; i < n; i++)
        if (p[i] != 0xFF)
            return 0;
    return 1;
}

static void wr(char *cmd, unsigned address, unsigned value)
{
    char text[CMD + 1];
    snprintf(text, sizeof text, "WR%04X%02X", address & 0xFFFFu, value & 0xFFu);
    memcpy(cmd, text, CMD);
}

/* The caller's poll hook: -1 with "cancelled" when it asks to stop. */
static int stopped(reader_t *r, unsigned done, unsigned total)
{
    if (r->poll && r->poll(r->poll_ctx, done, total))
        return cf_fail("cancelled");
    return 0;
}

/* ---- the reader -------------------------------------------------------- */

int reader_command(reader_t *r, const char *cmd, uint8_t *reply, size_t n)
{
    uint8_t echo[CMD];
    size_t got;

    if (r->link->write(r->link, (const uint8_t *)cmd, CMD) < 0)
        return -1;
    got = r->link->read(r->link, echo, CMD, TIMEOUT_MS);
    if (got != CMD || memcmp(echo, cmd, CMD) != 0)
        return cf_fail("reader echoed '%s' to '%.8s'", quoted(echo, got), cmd);
    if (n) {
        got = r->link->read(r->link, reply, n, TIMEOUT_MS);
        if (got != n)
            return cf_fail("%.8s: %u of %u bytes", cmd, (unsigned)got, (unsigned)n);
    }
    return 0;
}

/* WR commands, BATCH at a time, each batch checked by its echo. */
static int reader_writes(reader_t *r, const char *cmds, size_t count)
{
    uint8_t echo[BATCH * CMD];
    size_t i, n;

    for (i = 0; i < count; i += BATCH) {
        if (count > BATCH && stopped(r, (unsigned)i, (unsigned)count) < 0)
            return -1;
        n = (count - i < BATCH ? count - i : BATCH) * CMD;
        if (r->link->write(r->link, (const uint8_t *)cmds + i * CMD, n) < 0)
            return -1;
        if (r->link->read(r->link, echo, n, TIMEOUT_MS) != n
            || memcmp(echo, cmds + i * CMD, n) != 0)
            return cf_fail("reader lost WR commands");
    }
    return 0;
}

static const char *status_name(unsigned status)
{
    static const char *const names[] = {
        "ok", "invalid command", "invalid address", "transfer timeout",
        "flash timeout", "verify failed or not erased", "diagnostic firmware",
        "unsupported flash ID", "interrupted",
    };
    return status < sizeof names / sizeof names[0] ? names[status] : "?";
}

/* The firmware's saved failure, if any, from the operations since the last. */
static int reader_check(reader_t *r, const char *what, unsigned which)
{
    uint8_t status[2];
    if (reader_command(r, "STATUS00", status, 2) < 0)
        return -1;
    if (status[0])
        return cf_fail("%s %u: reader reports %u (%s)", what, which, status[0],
                       status_name(status[0]));
    return 0;
}

int reader_block(reader_t *r, unsigned address, uint8_t *block)
{
    char cmd[CMD + 1];
    snprintf(cmd, sizeof cmd, "RDBK%04X", address & 0xFFFFu);
    return reader_command(r, cmd, block, BLOCK_SIZE);
}

int reader_attach(reader_t *r, link_t *link, const char *who, const char *version)
{
    int major, minor, patch;
    size_t n = strlen(version);

    memset(r, 0, sizeof *r);
    r->link = link;
    if (n > 16)
        n = 16;
    if (n < 10 || memcmp(version, "GBCR-AVR-V", 10) != 0)
        return cf_fail("%s: not a GBCR reader ('%s')", who,
                       quoted((const uint8_t *)version, n));
    memcpy(r->version, version, n);
    r->version[n] = '\0';
    if (sscanf(r->version + 10, "%d.%d.%d", &major, &minor, &patch) != 3)
        return cf_fail("%s: unreadable firmware version ('%s')", who,
                       quoted((const uint8_t *)version, n));
    if (major != FIRMWARE_MAJOR)
        return cf_fail("%s: firmware %s is not supported; writable cartridges need "
                       "firmware %d.x", who, r->version, FIRMWARE_MAJOR);
    r->banked = minor >= 1;                     /* WBhhhhbb, new in 3.1.0 */
    return 0;
}

int reader_open(reader_t *r, link_t *link, const char *port)
{
    uint8_t info[16], status[2];
    char version[17];

    memset(r, 0, sizeof *r);
    r->link = link;
    /* A DTR drop starts a new session: it unlocks a reader that an aborted
     * transfer left discarding its input. */
    link->set_dtr(link, 0);
    sleep_ms(100);
    link->set_dtr(link, 1);
    sleep_ms(200);
    link->discard_input(link);

    if (reader_command(r, "READINFO", info, sizeof info) < 0)
        return -1;
    memcpy(version, info, sizeof info);
    version[16] = '\0';
    if (reader_attach(r, link, port, version) < 0)
        return -1;
    return reader_command(r, "STATUS00", status, 2);   /* clear an old failure */
}

/* ---- telling the cartridges apart --------------------------------------- */

int cart_select(reader_t *r, unsigned bank)
{
    char cmd[CMD];
    wr(cmd, 0x2000, bank);
    return reader_writes(r, cmd, 1);
}

static int flash_id(reader_t *r, unsigned bank, uint8_t id[2])
{
    if (cart_select(r, bank) < 0)
        return -1;
    return reader_command(r, "DEVIDSST", id, 2);
}

int cart_detect(reader_t *r, cart_t *cart)
{
    static const struct { uint8_t id; const char *name; unsigned banks; } chips[] = {
        {0xB5, "SST39SF010", 8}, {0xB6, "SST39SF020", 16}, {0xB7, "SST39SF040", 32},
    };
    static uint8_t first[BLOCK_SIZE], again[BLOCK_SIZE];
    uint8_t odd[2], even[2];
    unsigned i, chip = 0;
    int floating = 1, banked, rc = -1;

    /* A cartridge that is seated: it drives the bus, and reads the same twice. */
    if (reader_block(r, 0x0000, first) < 0 || reader_block(r, 0x0000, again) < 0)
        return -1;
    for (i = 0; i < BLOCK_SIZE; i++)
        if (first[i] != (i & 0xFF))
            floating = 0;
    if (floating)
        return cf_fail("the cartridge does not drive the data bus (every byte reads back as\n"
                       "  the low address byte): check that it is seated, its power, and the\n"
                       "  flash's solder joints and orientation");
    if (memcmp(first, again, BLOCK_SIZE) != 0)
        return cf_fail("the cartridge reads differently each time: reseat it and clean\n"
                       "  its contacts");

    /* One of the flash chips, with an odd bank (the unlock needs A14 = 1). */
    if (flash_id(r, 1, odd) < 0)
        return -1;
    while (chip < sizeof chips / sizeof chips[0] && !(odd[0] == 0xBF && odd[1] == chips[chip].id))
        chip++;
    if (chip == sizeof chips / sizeof chips[0]) {
        if (odd[0] == first[0] && odd[1] == first[1])
            return cf_fail("no flash chip answers (the ID reads as the ROM's first bytes,\n"
                           "  %02X %02X): this is not a writable cartridge, or it is not seated well",
                           odd[0], odd[1]);
        return cf_fail("flash ID %02X %02X, expected BF B5/B6/B7", odd[0], odd[1]);
    }

    /* With an even bank: the bank register decides whether the ID answers. */
    if (flash_id(r, 2, even) < 0)
        goto restore;
    if (memcmp(odd, first, 2) != 0 && memcmp(even, odd, 2) == 0) {
        banked = 0;
    } else if (memcmp(odd, first, 2) != 0 && memcmp(even, first, 2) == 0) {
        banked = 1;
    } else if (memcmp(odd, first, 2) == 0) {
        /* The ROM starts with the ID itself: whether the bank register
         * changes what 0x4000 shows decides instead. */
        if (cart_select(r, 2) < 0 || reader_block(r, 0x4000, again) < 0
            || cart_select(r, 1) < 0 || reader_block(r, 0x4000, first) < 0)
            goto restore;
        banked = memcmp(first, again, BLOCK_SIZE) != 0;
    } else {
        cf_fail("the flash ID changed from %02X %02X to %02X %02X between two reads:\n"
                "  reseat the cartridge and clean its contacts", odd[0], odd[1],
                even[0], even[1]);
        goto restore;
    }

    cart->kind = banked ? CART_ATF1502 : CART_SIMPLE;
    cart->board = banked ? "ATF1502" : "simple";
    cart->chip = chips[chip].name;
    cart->banks = banked ? chips[chip].banks : 2;
    rc = 0;
restore:
    if (cart_select(r, 1) < 0)
        rc = -1;
    return rc;
}

/* ---- reading ------------------------------------------------------------ */

static int check_bank(const cart_t *cart, unsigned bank)
{
    if (bank >= cart->banks)
        return cf_fail("bank %u: the %s cartridge has %u banks", bank, cart->board,
                       cart->banks);
    return 0;
}

int cart_read_bank(reader_t *r, const cart_t *cart, unsigned bank, uint8_t *data)
{
    unsigned base = bank == 0 ? 0x0000 : 0x4000, o;

    if (check_bank(cart, bank) < 0)
        return -1;
    if (cart->kind == CART_ATF1502 && bank != 0 && cart_select(r, bank) < 0)
        return -1;
    for (o = 0; o < BANK_SIZE; o += BLOCK_SIZE) {
        if (stopped(r, o / BLOCK_SIZE, BANK_SIZE / BLOCK_SIZE) < 0
            || reader_block(r, base + o, data + o) < 0)
            return -1;
    }
    return 0;
}

/* ---- erasing ------------------------------------------------------------ */

/* The ATF1502: a chip erase, with WR. */
static int chip_erase(reader_t *r)
{
    static const unsigned seq[6][2] = {
        {0x5555, 0xAA}, {0x2AAA, 0x55}, {0x5555, 0x80},
        {0x5555, 0xAA}, {0x2AAA, 0x55}, {0x5555, 0x10},
    };
    char cmds[6 * CMD];
    uint8_t block[BLOCK_SIZE];
    uint64_t deadline;
    unsigned i;

    if (cart_select(r, 1) < 0)
        return -1;
    for (i = 0; i < 6; i++)
        wr(cmds + i * CMD, seq[i][0], seq[i][1]);
    if (reader_writes(r, cmds, 6) < 0)
        return -1;
    deadline = now_ms() + 2000;                 /* datasheet: 100 ms at most */
    while (now_ms() < deadline) {
        sleep_ms(50);
        if (reader_block(r, 0x0000, block) < 0)
            return -1;
        if (all_ff(block, BLOCK_SIZE))
            return 0;
    }
    return cf_fail("chip erase did not finish (block 0x0000 is not blank)");
}

/* The simple cartridge: its eight sectors, with AUDIO. The firmware erases,
 * waits and checks each one; FFFF as the reply means it failed. */
static int sector_erase(reader_t *r)
{
    char cmd[CMD + 1];
    uint8_t reply[2];
    unsigned s;

    for (s = 0; s < 0x8000u / SECTOR; s++) {
        if (stopped(r, s, 0x8000u / SECTOR) < 0)
            return -1;
        snprintf(cmd, sizeof cmd, "ESST%04X", s * SECTOR);
        if (reader_command(r, cmd, reply, 2) < 0)
            return -1;
        if (reply[0] == 0xFF && reply[1] == 0xFF) {
            if (reader_check(r, "sector", s) < 0)
                return -1;
            return cf_fail("sector %u: erase failed", s);
        }
    }
    return 0;
}

int cart_erase(reader_t *r, const cart_t *cart)
{
    return cart->kind == CART_ATF1502 ? chip_erase(r) : sector_erase(r);
}

/* ---- programming -------------------------------------------------------- */

/* 256 bytes at a time with a payload command (WRSThhhh or WBhhhhbb),
 * skipping blank chunks; the firmware programs and checks every byte. */
static int program_chunks(reader_t *r, unsigned bank, const uint8_t *data,
                          unsigned base, int banked)
{
    char cmd[CMD + 1];
    unsigned o;

    for (o = 0; o < BANK_SIZE; o += CHUNK) {
        if (stopped(r, o / CHUNK, BANK_SIZE / CHUNK) < 0)
            return -1;
        if (all_ff(data + o, CHUNK))
            continue;
        if (banked)
            snprintf(cmd, sizeof cmd, "WB%04X%02X", base + o, bank & 0xFFu);
        else
            snprintf(cmd, sizeof cmd, "WRST%04X", base + o);
        if (reader_command(r, cmd, NULL, 0) < 0
            || r->link->write(r->link, data + o, CHUNK) < 0)
            return -1;
    }
    return reader_check(r, "bank", bank);
}

/* The ATF1502, byte by byte with WR: offsets[count] within the bank, or all
 * of it. */
static int program_wr(reader_t *r, unsigned bank, const uint8_t *data,
                      const unsigned *offsets, size_t count)
{
    size_t i, n = 0;
    unsigned o;
    char *cmds;
    int rc;

    if (!offsets)
        count = BANK_SIZE;
    cmds = malloc(count * 6 * CMD);
    if (!cmds)
        return cf_fail("out of memory");
    for (i = 0; i < count; i++) {
        o = offsets ? offsets[i] : (unsigned)i;
        if (data[o] == 0xFF)
            continue;
        wr(cmds + (n++) * CMD, 0x2000, 1);
        wr(cmds + (n++) * CMD, 0x5555, 0xAA);
        wr(cmds + (n++) * CMD, 0x2AAA, 0x55);
        wr(cmds + (n++) * CMD, 0x5555, 0xA0);
        wr(cmds + (n++) * CMD, 0x2000, bank);
        wr(cmds + (n++) * CMD, 0x4000 + o, data[o]);
    }
    rc = reader_writes(r, cmds, n);
    free(cmds);
    return rc;
}

int cart_slow_bank(const reader_t *r, const cart_t *cart, unsigned bank)
{
    return cart->kind == CART_ATF1502 && !(bank & 1) && bank != 0 && !r->banked;
}

int cart_program(reader_t *r, const cart_t *cart, unsigned bank, const uint8_t *data)
{
    if (check_bank(cart, bank) < 0)
        return -1;
    if (cart->kind == CART_SIMPLE)
        return program_chunks(r, bank, data, bank == 0 ? 0x0000 : 0x4000, 0);
    if (bank & 1 || bank == 0) {
        if (cart_select(r, bank == 0 ? 1 : bank) < 0)
            return -1;
        return program_chunks(r, bank, data, bank == 0 ? 0x0000 : 0x4000, 0);
    }
    if (r->banked)
        return program_chunks(r, bank, data, 0x4000, 1);
    return program_wr(r, bank, data, NULL, 0);
}

int cart_verify(reader_t *r, const cart_t *cart, unsigned bank, const uint8_t *data,
                int retry)
{
    static uint8_t got[BANK_SIZE];
    static unsigned bad[BANK_SIZE];
    size_t n = 0, i;
    unsigned o, base = bank == 0 ? 0x0000 : 0x4000;
    int fixable = 1;

    if (cart_read_bank(r, cart, bank, got) < 0)
        return -1;
    for (o = 0; o < BANK_SIZE; o++)
        if (got[o] != data[o]) {
            bad[n++] = o;
            if ((got[o] & data[o]) != data[o])
                fixable = 0;            /* a bit would have to go 0 -> 1 */
        }
    if (n == 0)
        return 0;
    if (retry && fixable && cart_slow_bank(r, cart, bank)) {
        /* A byte that only needs more bits cleared can be programmed again. */
        if (program_wr(r, bank, data, bad, n) < 0)
            return -1;
        return cart_verify(r, cart, bank, data, 0);
    }
    o = bad[0];
    i = all_ff(got, BANK_SIZE);
    return cf_fail("bank %u: %u bytes differ, first at %04X: %02X, expected %02X%s",
                   bank, (unsigned)n, base + o, got[o], data[o],
                   i ? "\n  (the bank is blank: nothing was programmed there)" : "");
}

/* ---- the ROM's header ---------------------------------------------------- */

const char *cart_rom_warning(const cart_t *cart, const uint8_t *rom, size_t size)
{
    /* Cartridge types (0x147) with save RAM: MBC1/2/3/5/MMM01/MBC7/HuC1 ... */
    static const uint8_t ram_types[] = {
        0x02, 0x03, 0x06, 0x08, 0x09, 0x0C, 0x0D, 0x0F, 0x10, 0x12, 0x13,
        0x1A, 0x1B, 0x1D, 0x1E, 0x22, 0xFC, 0xFE, 0xFF,
    };
    static char text[256];
    uint8_t type;
    size_t i;

    if (size < 0x150)
        return NULL;                            /* no header to go by */
    type = rom[0x147];
    for (i = 0; i < sizeof ram_types; i++)
        if (type == ram_types[i]) {
            snprintf(text, sizeof text, "the ROM's header asks for save RAM (cartridge type "
                     "%02X), which the %s cartridge does not have: the game cannot save",
                     type, cart->board);
            return text;
        }
    if (cart->kind == CART_SIMPLE && type != 0x00) {
        snprintf(text, sizeof text, "the ROM's header asks for a mapper (cartridge type %02X), "
                 "which the simple cartridge does not have: only its first 32 KiB is used",
                 type);
        return text;
    }
    if (cart->kind == CART_ATF1502 && type != 0x00 && type != 0x01 && type != 0x19
        && type != 0x1C) {
        snprintf(text, sizeof text, "the ROM's header asks for cartridge type %02X; the "
                 "ATF1502 cartridge switches banks like MBC1 or MBC5 (register at "
                 "0x2000-0x27FF)", type);
        return text;
    }
    if (cart->kind == CART_ATF1502 && type == 0x00 && size > 2 * BANK_SIZE) {
        snprintf(text, sizeof text, "the ROM is larger than 32 KiB, but its header names no "
                 "mapper (cartridge type 00): it cannot switch banks");
        return text;
    }
    return NULL;
}

/* D7..D0: '#' when the cartridge drives the line, '.' when it floats (it
 * then keeps the low address byte that the reader put on the bus). */
void driven_lines(const uint8_t *block, unsigned base, char out[9])
{
    unsigned bit, i;
    for (bit = 0; bit < 8; bit++) {
        int floating = 1;
        for (i = 0; i < BLOCK_SIZE; i++)
            if (((block[i] ^ (base + i)) >> bit) & 1)
                floating = 0;
        out[7 - bit] = floating ? '.' : '#';
    }
    out[8] = '\0';
}
