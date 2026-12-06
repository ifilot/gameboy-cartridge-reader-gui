/*
 * cartflash: flash the ATF1502AS + SST39SF0x0 cartridge with the Game Boy
 * Cartridge Reader (GBCR, firmware GBCR-AVR-V3).
 *
 * cart.c       the reader protocol and the cartridge
 * commands.c   the command line (info, flash, verify, read, watch)
 * platform_*.c serial ports, finding the reader, time (POSIX or Win32)
 */
#ifndef CARTFLASH_H
#define CARTFLASH_H

#include <stddef.h>
#include <stdint.h>

#define BANK_SIZE      0x4000u
#define BLOCK_SIZE     0x1000u      /* one RDBK */
#define MAX_BANKS      32u          /* 5-bit bank register, 512 KiB */
#define READER_VID     0x2341u
#define READER_PID     0x0036u
#define FIRMWARE_MAJOR 3            /* the protocol this version speaks */

#if defined(__GNUC__)
#define PRINTF_LIKE(f, a) __attribute__((format(printf, f, a)))
#else
#define PRINTF_LIKE(f, a)
#endif

/* A byte link to the reader: a serial port, or a fake reader in the tests. */
typedef struct link link_t;
struct link {
    /* Write all n bytes: 0, or -1 with the error set. */
    int (*write)(link_t *link, const uint8_t *data, size_t n);
    /* Read up to n bytes, waiting at most timeout_ms in all: the count read. */
    size_t (*read)(link_t *link, uint8_t *data, size_t n, unsigned timeout_ms);
    void (*set_dtr)(link_t *link, int on);
    void (*discard_input)(link_t *link);
    void (*close)(link_t *link);
};

/* Platform (platform_posix.c, platform_win32.c, or the tests' stand-ins). */
link_t *serial_open(const char *name);              /* NULL: error set */
int serial_find_reader(char *name, size_t size);    /* 0, or -1: error set */
void sleep_ms(unsigned ms);
uint64_t now_ms(void);                              /* monotonic */

/* Errors: cf_fail() sets the message and returns -1. */
int cf_fail(const char *fmt, ...) PRINTF_LIKE(1, 2);
const char *cf_error(void);

/* The reader */
typedef struct {
    link_t *link;
    char version[17];       /* "GBCR-AVR-V3.1.0" */
    int banked;             /* WBhhhhbb, firmware 3.1 and later */
} reader_t;

int reader_open(reader_t *r, link_t *link, const char *port);
int reader_command(reader_t *r, const char *cmd, uint8_t *reply, size_t n);
int reader_block(reader_t *r, unsigned address, uint8_t *block);

/* The cartridge: data is always one bank, BANK_SIZE bytes */
int cart_select(reader_t *r, unsigned bank);
int cart_read_bank(reader_t *r, unsigned bank, uint8_t *data);
int cart_probe(reader_t *r, const char **chip, unsigned *banks);
int cart_chip_erase(reader_t *r);
int cart_program(reader_t *r, unsigned bank, const uint8_t *data);
int cart_verify(reader_t *r, unsigned bank, const uint8_t *data, int retry);
int cart_slow_bank(const reader_t *r, unsigned bank);   /* byte by byte */
void driven_lines(const uint8_t *block, unsigned base, char out[9]);

/* The program: main() and the tests call this. */
int cartflash_main(int argc, char **argv);

#endif
