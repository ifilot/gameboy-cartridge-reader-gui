/*
 * cartflash: flash the writable Game Boy cartridges with the Game Boy
 * Cartridge Reader (GBCR, firmware GBCR-AVR-V3). The GUI uses the same
 * cartridge code (cart.c) through its own serial link.
 *
 * cart.c       the reader protocol and the cartridges
 * commands.c   the command line (info, flash, verify, read, watch)
 * platform_*.c serial ports, finding the reader, time (POSIX or Win32)
 */
#ifndef CARTFLASH_H
#define CARTFLASH_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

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

/* Platform (platform_posix.c, platform_win32.c, the GUI, or the tests). */
link_t *serial_open(const char *name);              /* NULL: error set */
int serial_find_reader(char *name, size_t size);    /* 0, or -1: error set */
void sleep_ms(unsigned ms);
uint64_t now_ms(void);                              /* monotonic */

/* Errors: cf_fail() sets the message and returns -1. One message for the
 * process: use the reader from one thread at a time. */
int cf_fail(const char *fmt, ...) PRINTF_LIKE(1, 2);
const char *cf_error(void);

/* The reader */
typedef struct {
    link_t *link;
    char version[17];       /* "GBCR-AVR-V3.1.0" */
    int banked;             /* WBhhhhbb, firmware 3.1 and later */
    /* Optional, set after reader_open/reader_attach: called during long
     * operations with the work done of the total of the current call (a
     * bank, or the erase). Nonzero stops the operation ("cancelled"). */
    int (*poll)(void *ctx, unsigned done, unsigned total);
    void *poll_ctx;
} reader_t;

/* Start a session (DTR), identify the reader and check its firmware. */
int reader_open(reader_t *r, link_t *link, const char *port);
/* Use a link whose reader is already identified as version (READINFO). */
int reader_attach(reader_t *r, link_t *link, const char *who, const char *version);
int reader_command(reader_t *r, const char *cmd, uint8_t *reply, size_t n);
int reader_block(reader_t *r, unsigned address, uint8_t *block);

/* The writable cartridges (repository gameboy-cartridges):
 *   CART_SIMPLE   gb-cart-sst39sf010: 32 KiB, no mapper. The flash is
 *                 written through AUDIO only; the cartridge's WR pin is not
 *                 connected, so it has no bank register.
 *   CART_ATF1502  gb-cart-atf1502: an ATF1502AS bank register at
 *                 0x2000-0x27FF, an SST39SF010/020/040 of up to 512 KiB. */
typedef enum { CART_SIMPLE, CART_ATF1502 } cart_kind_t;

typedef struct {
    cart_kind_t kind;
    const char *board;      /* "simple" or "ATF1502" */
    const char *chip;       /* "SST39SF010", "SST39SF020" or "SST39SF040" */
    unsigned banks;         /* 16 KiB banks that can be used */
} cart_t;

/* Which writable cartridge is inserted, without changing its contents. It
 * leaves bank 1 selected. Fails for a cartridge without one of the flash
 * chips, or one that does not read back the same twice (contacts). */
int cart_detect(reader_t *r, cart_t *cart);

/* The cartridge: data is always one bank, BANK_SIZE bytes */
int cart_select(reader_t *r, unsigned bank);        /* the ATF1502's register */
int cart_read_bank(reader_t *r, const cart_t *cart, unsigned bank, uint8_t *data);
int cart_erase(reader_t *r, const cart_t *cart);    /* the whole flash */
int cart_program(reader_t *r, const cart_t *cart, unsigned bank, const uint8_t *data);
int cart_verify(reader_t *r, const cart_t *cart, unsigned bank, const uint8_t *data,
                int retry);
int cart_slow_bank(const reader_t *r, const cart_t *cart, unsigned bank);
/* Why a ROM of size bytes may not run as intended on the cartridge (its
 * header asks for a mapper or save RAM the cartridge does not have), or
 * NULL. The text stays valid until the next call. */
const char *cart_rom_warning(const cart_t *cart, const uint8_t *rom, size_t size);
void driven_lines(const uint8_t *block, unsigned base, char out[9]);

/* The program: main() and the tests call this. */
int cartflash_main(int argc, char **argv);

#ifdef __cplusplus
}
#endif

#endif
