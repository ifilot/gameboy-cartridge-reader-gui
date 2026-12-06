#include "fake_reader.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- the cartridge ----------------------------------------------------- */

/* Flash address of a cartridge address. ATF1502: FA14..18 = A14 & bank,
 * bank 0 as 1. Simple: A0..A14 as they are, A15..A18 low. */
static uint32_t flash_address(const fake_t *f, unsigned a)
{
    uint32_t bank = f->bank ? f->bank : 1;
    if (f->simple)
        return a & 0x7FFFu;
    return ((a & 0x4000u) ? bank << 14 : 0) | (a & 0x3FFFu);
}

static uint8_t bus_read(fake_t *f, unsigned a)
{
    if (f->floating || a >= 0x8000)
        return (uint8_t)a;                      /* the reader's address byte */
    if (f->unstable)
        return (uint8_t)(0x5F ^ (((++f->reads * 2654435761u) >> 24) & 0x21));
    if (f->sst_id_mode && (a & 0x3FFFu) < 2)
        return (a & 1) ? f->device_id : 0xBF;
    return f->flash[flash_address(f, a) % f->flash_size];
}

/* A write that reaches the flash: only A0..A14 decode the commands. */
static void flash_write(fake_t *f, unsigned a, uint8_t v)
{
    uint32_t fa = flash_address(f, a) % f->flash_size;
    unsigned cmd = fa & 0x7FFFu;

    if (f->mask_rom)
        return;
    if (v == 0xF0 && f->sst_cycle != 3) {       /* exit ID mode / reset */
        f->sst_cycle = 0;
        f->sst_id_mode = 0;
        return;
    }
    switch (f->sst_cycle) {
    case 0: f->sst_cycle = (cmd == 0x5555 && v == 0xAA) ? 1 : 0; break;
    case 1: f->sst_cycle = (cmd == 0x2AAA && v == 0x55) ? 2 : 0; break;
    case 2:
        f->sst_cycle = 0;
        if (cmd == 0x5555 && v == 0xA0) f->sst_cycle = 3;
        else if (cmd == 0x5555 && v == 0x80) f->sst_cycle = 4;
        else if (cmd == 0x5555 && v == 0x90) f->sst_id_mode = 1;
        break;
    case 3:                                     /* bits 1 -> 0 only */
        if (f->drop_program == fa + 1)
            f->drop_program = 0;                /* a weak program: try again */
        else
            f->flash[fa] &= v;
        f->sst_cycle = 0;
        break;
    case 4: f->sst_cycle = (cmd == 0x5555 && v == 0xAA) ? 5 : 0; break;
    case 5: f->sst_cycle = (cmd == 0x2AAA && v == 0x55) ? 6 : 0; break;
    case 6:
        if (cmd == 0x5555 && v == 0x10)
            memset(f->flash, 0xFF, f->flash_size);
        else if (v == 0x30)
            memset(f->flash + (fa & ~0xFFFu), 0xFF, 0x1000);
        f->sst_cycle = 0;
        break;
    }
}

/* /WR: the bank register at 0x2000-0x27FF, the flash elsewhere below 0x8000.
 * The simple board does not connect WR. */
static void wr_write(fake_t *f, unsigned a, uint8_t v)
{
    if (f->simple)
        return;
    if (a >= 0x2000 && a < 0x2800)
        f->bank = v & 0x1F;
    else if (a < 0x8000)
        flash_write(f, a, v);
}

/* AUDIO as /WE: the flash only. */
static void audio_write(fake_t *f, unsigned a, uint8_t v)
{
    if (a < 0x8000)
        flash_write(f, a, v);
}

/* ---- the firmware ------------------------------------------------------ */

static void reply(fake_t *f, const void *data, size_t n)
{
    if (f->out_len + n > f->out_cap) {
        f->out_cap = (f->out_len + n) * 2 + 4096;
        f->out = realloc(f->out, f->out_cap);
    }
    memcpy(f->out + f->out_len, data, n);
    f->out_len += n;
}

static int hex(const uint8_t *p, size_t n, unsigned *v)
{
    size_t i;
    *v = 0;
    for (i = 0; i < n; i++) {
        unsigned d;
        if (p[i] >= '0' && p[i] <= '9') d = p[i] - '0';
        else if (p[i] >= 'A' && p[i] <= 'F') d = p[i] - 'A' + 10;
        else return 0;
        *v = *v << 4 | d;
    }
    return 1;
}

static void fail(fake_t *f, uint8_t status)
{
    if (!f->status)
        f->status = status;
}

/* The firmware's flash ID (DEVIDSST), and its check before WRST, WB and ESST. */
static void read_id(fake_t *f, uint8_t id[2])
{
    audio_write(f, 0x5555, 0xAA);
    audio_write(f, 0x2AAA, 0x55);
    audio_write(f, 0x5555, 0x90);
    id[0] = bus_read(f, 0);
    id[1] = bus_read(f, 1);
    audio_write(f, 0, 0xF0);
}

static int supported_flash(fake_t *f)
{
    uint8_t id[2];
    read_id(f, id);
    if (id[0] == 0xBF && id[1] >= 0xB5 && id[1] <= 0xB7)
        return 1;
    fail(f, 7);                                 /* unsupported flash ID */
    return 0;
}

/* The firmware's byte program: unlock with AUDIO, then check the byte. */
static void program_byte(fake_t *f, unsigned a, uint8_t v)
{
    audio_write(f, 0x5555, 0xAA);
    audio_write(f, 0x2AAA, 0x55);
    audio_write(f, 0x5555, 0xA0);
    audio_write(f, a, v);
    if (bus_read(f, a) != v)
        fail(f, 5);                             /* verify failed */
}

static void run_payload(fake_t *f)
{
    unsigned i;
    if (f->payload == 'D') {                    /* discarded: no flash, no write */
        f->payload = 0;
        return;
    }
    for (i = 0; i < 256; i++) {                 /* only 1 -> 0 without an erase */
        uint8_t now = bus_read(f, f->payload_address + i);
        if ((now & f->payload_data[i]) != f->payload_data[i]) {
            fail(f, 5);
            f->payload = 0;
            return;
        }
    }
    for (i = 0; i < 256; i++) {
        unsigned a = f->payload_address + i;
        if (f->payload == 'B') {                /* WB: bank 1 to unlock */
            wr_write(f, 0x2000, 1);
            audio_write(f, 0x5555, 0xAA);
            audio_write(f, 0x2AAA, 0x55);
            audio_write(f, 0x5555, 0xA0);
            wr_write(f, 0x2000, (uint8_t)f->payload_bank);
            audio_write(f, a, f->payload_data[i]);
            if (bus_read(f, a) != f->payload_data[i])
                fail(f, 5);
        } else {
            program_byte(f, a, f->payload_data[i]);
        }
    }
    f->payload = 0;
}

static int has_wb(const fake_t *f)
{
    int major = 0, minor = 0;                   /* "GBCR-AVR-V3.1.0": WB from 3.1 */
    sscanf(f->version + 10, "%d.%d", &major, &minor);
    return major > 3 || (major == 3 && minor >= 1);
}

static void run_command(fake_t *f)
{
    const uint8_t *c = f->cmd;
    unsigned a, v, i;

    reply(f, c, 8);                             /* every command is echoed */
    if (memcmp(c, "READINFO", 8) == 0) {
        reply(f, f->version, 16);
    } else if (memcmp(c, "STATUS00", 8) == 0) {
        uint8_t s[2] = {f->status, 0};
        reply(f, s, 2);
        f->status = 0;
    } else if (memcmp(c, "READHDR0", 8) == 0) {
        uint8_t header[0x150];
        for (i = 0; i < sizeof header; i++)
            header[i] = bus_read(f, i);
        reply(f, header, sizeof header);
    } else if (memcmp(c, "RDBK", 4) == 0 && hex(c + 4, 4, &a)) {
        uint8_t block[0x1000];
        for (i = 0; i < 0x1000; i++)
            block[i] = bus_read(f, (a + i) & 0xFFFF);
        reply(f, block, sizeof block);
    } else if (memcmp(c, "WR", 2) == 0 && hex(c + 2, 4, &a) && hex(c + 6, 2, &v)) {
        f->wr_commands++;
        wr_write(f, a, (uint8_t)v);
    } else if (memcmp(c, "DEVIDSST", 8) == 0) {
        uint8_t id[2];
        read_id(f, id);
        reply(f, id, 2);
    } else if (memcmp(c, "WRST", 4) == 0 && hex(c + 4, 4, &a)) {
        f->wrst_commands++;
        f->payload = supported_flash(f) ? 'S' : 'D';
        f->payload_address = a;
        f->payload_len = 0;
    } else if (memcmp(c, "WB", 2) == 0 && has_wb(f) && hex(c + 2, 4, &a) && hex(c + 6, 2, &v)) {
        f->wb_commands++;
        wr_write(f, 0x2000, 1);                 /* the ID needs an odd bank */
        f->payload = supported_flash(f) ? 'B' : 'D';
        if (f->payload == 'B')
            wr_write(f, 0x2000, (uint8_t)v);
        f->payload_address = a;
        f->payload_bank = v;
        f->payload_len = 0;
    } else if (memcmp(c, "ESST", 4) == 0 && hex(c + 4, 4, &a)) {
        uint8_t ok[2] = {0x00, 0x01}, bad[2] = {0xFF, 0xFF};
        int blank = 1;
        f->esst_commands++;
        if ((a & 0xFFF) || a > 0x7000) {
            fail(f, 2);                         /* invalid address */
        } else if (!supported_flash(f)) {
            reply(f, bad, 2);
        } else {                                /* sector erase with AUDIO */
            audio_write(f, 0x5555, 0xAA);
            audio_write(f, 0x2AAA, 0x55);
            audio_write(f, 0x5555, 0x80);
            audio_write(f, 0x5555, 0xAA);
            audio_write(f, 0x2AAA, 0x55);
            audio_write(f, a, 0x30);
            for (i = 0; i < 0x1000; i++)
                if (bus_read(f, a + i) != 0xFF)
                    blank = 0;
            if (!blank)
                fail(f, 5);
            reply(f, blank ? ok : bad, 2);
        }
    } else {
        fail(f, 1);                             /* invalid command */
    }
}

void fake_receive(fake_t *f, const uint8_t *data, size_t n)
{
    size_t i;
    for (i = 0; i < n; i++) {
        if (f->payload) {
            f->payload_data[f->payload_len++] = data[i];
            if (f->payload_len == 256)
                run_payload(f);
            continue;
        }
        f->cmd[f->cmd_len++] = data[i];
        if (f->cmd_len == 8) {
            f->cmd_len = 0;
            run_command(f);
        }
    }
}

/* ---- the link ---------------------------------------------------------- */

static int fake_write(link_t *link, const uint8_t *data, size_t n)
{
    fake_receive((fake_t *)link, data, n);
    return 0;
}

static size_t fake_read(link_t *link, uint8_t *data, size_t n, unsigned timeout_ms)
{
    fake_t *f = (fake_t *)link;
    size_t left = f->out_len - f->out_pos;
    (void)timeout_ms;                           /* what is missing never comes */
    if (n > left)
        n = left;
    memcpy(data, f->out + f->out_pos, n);
    f->out_pos += n;
    if (f->out_pos == f->out_len)
        f->out_pos = f->out_len = 0;
    return n;
}

static void fake_set_dtr(link_t *link, int on)
{
    fake_t *f = (fake_t *)link;
    if (on) {                                   /* a new session */
        f->cmd_len = 0;
        f->payload = 0;
    }
}

static void fake_discard_input(link_t *link)
{
    fake_t *f = (fake_t *)link;
    f->out_pos = f->out_len = 0;
}

static void fake_close(link_t *link)
{
    (void)link;
}

void fake_init(fake_t *f, const char *version, uint8_t device_id)
{
    uint32_t i, x = 12345;

    free(f->out);
    memset(f, 0, sizeof *f);
    f->link.write = fake_write;
    f->link.read = fake_read;
    f->link.set_dtr = fake_set_dtr;
    f->link.discard_input = fake_discard_input;
    f->link.close = fake_close;
    memcpy(f->version, version, strlen(version) < sizeof f->version ? strlen(version)
                                                                  : sizeof f->version);
    f->device_id = device_id;
    f->flash_size = (128u * 1024u) << (device_id - 0xB5);
    for (i = 0; i < FAKE_FLASH; i++) {          /* whatever was there before */
        x = x * 1103515245u + 12345u;
        f->flash[i] = (uint8_t)(x >> 16);
    }
}
