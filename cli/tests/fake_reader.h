/*
 * A reader with a writable cartridge, in memory: the firmware protocol
 * (GBCR-AVR-V3), the SST39SF0x0 command set, and either the ATF1502 board
 * (its bank register) or the simple board (flash A0..A14 on the bus, the
 * cartridge's WR not connected).
 */
#ifndef FAKE_READER_H
#define FAKE_READER_H

#include "cartflash.h"

#ifdef __cplusplus
extern "C" {
#endif

#define FAKE_FLASH (512u * 1024u)

typedef struct {
    link_t link;                /* first: a fake_t is a link_t */

    /* the cartridge */
    uint8_t flash[FAKE_FLASH];
    uint32_t flash_size;        /* 128, 256 or 512 KiB */
    uint8_t device_id;          /* B5, B6 or B7 */
    int simple;                 /* the simple board instead of the ATF1502 */
    int mask_rom;               /* not a flash: ignores every write (a game) */
    int floating;               /* nothing drives the data bus */
    int unstable;               /* bad contacts: reads change every time */
    unsigned reads;
    uint8_t bank;               /* the CPLD's bank register */
    int sst_cycle, sst_id_mode;
    uint32_t drop_program;      /* flash address + 1: miss its next program */

    /* the firmware */
    char version[16];           /* READINFO, e.g. "GBCR-AVR-V3.1.0" */
    uint8_t status;             /* STATUS00 */
    uint8_t cmd[8];
    size_t cmd_len;
    int payload;                /* 0, 'S' (WRST) or 'B' (WB): 256 bytes follow */
    unsigned payload_address, payload_bank;
    uint8_t payload_data[256];
    size_t payload_len;

    /* replies not yet read */
    uint8_t *out;
    size_t out_len, out_pos, out_cap;

    /* counts, for the tests */
    unsigned wr_commands, wb_commands, wrst_commands, esst_commands;
} fake_t;

void fake_init(fake_t *f, const char *version, uint8_t device_id);
/* Feed bytes as the host sends them (link->write does this). */
void fake_receive(fake_t *f, const uint8_t *data, size_t n);

#ifdef __cplusplus
}
#endif

#endif
