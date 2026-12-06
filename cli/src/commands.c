/*
 * The command line: info, flash, verify, read and watch.
 */
#include "cartflash.h"
#include "config.h"         /* PROGRAM_VERSION, shared with the GUI */

#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static const char usage_text[] =
    "usage: cartflash [--port PORT] COMMAND [ARGUMENTS]\n"
    "\n"
    "Flash the writable cartridges with the Game Boy Cartridge Reader (GBCR,\n"
    "firmware 3.x): the simple SST39SF010 cartridge (32 KiB) and the ATF1502\n"
    "cartridge (SST39SF010/020/040, up to 512 KiB). The cartridge is detected.\n"
    "\n"
    "commands:\n"
    "  info                 show the reader, the cartridge and the ROM header\n"
    "  flash ROM            erase the cartridge, program a ROM and verify it\n"
    "  verify ROM           compare the cartridge with a ROM\n"
    "  read OUT [--banks N] dump the cartridge (default: all of it)\n"
    "  watch                show live which data lines the cartridge drives\n"
    "\n"
    "options:\n"
    "  --port PORT          serial port of the reader (default: find it by\n"
    "                       its USB ID 2341:0036)\n"
    "  --version            show the version\n"
    "  -h, --help           show this help\n";

static void progress(const char *fmt, ...) PRINTF_LIKE(1, 2);

static void progress(const char *fmt, ...)
{
    char text[128];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(text, sizeof text, fmt, ap);
    va_end(ap);
    printf("\r%-60s", text);
    fflush(stdout);
}

/* The ROM, padded with 0xFF to whole banks: *count banks. */
static uint8_t *load(const char *path, const cart_t *cart, unsigned *count)
{
    FILE *f = fopen(path, "rb");
    uint8_t *rom;
    long size;

    if (!f) {
        cf_fail("%s: cannot open", path);
        return NULL;
    }
    if (fseek(f, 0, SEEK_END) != 0 || (size = ftell(f)) < 0 || fseek(f, 0, SEEK_SET) != 0) {
        fclose(f);
        cf_fail("%s: cannot read", path);
        return NULL;
    }
    if ((unsigned long)size > (unsigned long)cart->banks * BANK_SIZE) {
        fclose(f);
        cf_fail("%s: %ld KiB does not fit in %u KiB, the size of this %s cartridge", path,
                size / 1024, cart->banks * 16, cart->board);
        return NULL;
    }
    *count = (unsigned)((size + BANK_SIZE - 1) / BANK_SIZE);
    rom = malloc((size_t)(*count ? *count : 1) * BANK_SIZE);
    if (!rom) {
        fclose(f);
        cf_fail("out of memory");
        return NULL;
    }
    memset(rom, 0xFF, (size_t)*count * BANK_SIZE);
    if (fread(rom, 1, (size_t)size, f) != (size_t)size) {
        fclose(f);
        free(rom);
        cf_fail("%s: cannot read", path);
        return NULL;
    }
    fclose(f);
    return rom;
}

static int do_info(reader_t *r, const cart_t *cart)
{
    static uint8_t bank0[BANK_SIZE];
    const uint8_t *header = bank0 + 0x100;
    char title[17];
    unsigned i;

    if (cart_read_bank(r, cart, 0, bank0) < 0)
        return -1;
    for (i = 0; i < 16 && header[0x34 + i]; i++) {
        uint8_t c = header[0x34 + i];
        title[i] = c >= 32 && c < 127 ? (char)c : '.';
    }
    title[i] = '\0';
    printf("title '%s', type %02X, ROM size code %02X\n", title, header[0x47], header[0x48]);
    return 0;
}

/* A ROM that may not run as intended still gets written: say why. */
static void warn_header(const cart_t *cart, const uint8_t *rom, size_t size)
{
    const char *why = cart_rom_warning(cart, rom, size);
    if (why) {
        fflush(stdout);
        fprintf(stderr, "warning: %s\n", why);
    }
}

static int do_flash(reader_t *r, const cart_t *cart, const char *path)
{
    unsigned count, b;
    uint64_t start = now_ms();
    uint8_t *rom = load(path, cart, &count);
    int rc = -1;

    if (!rom)
        return -1;
    warn_header(cart, rom, (size_t)count * BANK_SIZE);
    progress("erasing");
    if (cart_erase(r, cart) < 0)
        goto done;
    for (b = 0; b < count; b++) {
        const uint8_t *data = rom + (size_t)b * BANK_SIZE;
        progress("bank %2u/%u: programming%s", b, count - 1,
                 cart_slow_bank(r, cart, b) ? " (byte by byte)" : "");
        if (cart_program(r, cart, b, data) < 0)
            goto done;
        progress("bank %2u/%u: verifying", b, count - 1);
        if (cart_verify(r, cart, b, data, 1) < 0)
            goto done;
    }
    progress("%s: %u KiB written and verified in %u s", path, count * 16,
             (unsigned)((now_ms() - start + 500) / 1000));
    printf("\n");
    rc = 0;
done:
    free(rom);
    return rc;
}

static int do_verify(reader_t *r, const cart_t *cart, const char *path)
{
    unsigned count, b;
    uint8_t *rom = load(path, cart, &count);
    int rc = 0;

    if (!rom)
        return -1;
    for (b = 0; b < count && rc == 0; b++) {
        progress("bank %2u/%u: verifying", b, count - 1);
        rc = cart_verify(r, cart, b, rom + (size_t)b * BANK_SIZE, 0);
    }
    free(rom);
    if (rc == 0) {
        progress("%s: matches", path);
        printf("\n");
    }
    return rc;
}

static int do_read(reader_t *r, const cart_t *cart, const char *path, unsigned count)
{
    static uint8_t data[BANK_SIZE];
    FILE *f = fopen(path, "wb");
    unsigned b;

    if (!f)
        return cf_fail("%s: cannot create", path);
    for (b = 0; b < count; b++) {
        progress("bank %2u/%u: reading", b, count - 1);
        if (cart_read_bank(r, cart, b, data) < 0) {
            fclose(f);
            return -1;
        }
        if (fwrite(data, 1, BANK_SIZE, f) != BANK_SIZE) {
            fclose(f);
            return cf_fail("%s: cannot write", path);
        }
    }
    if (fclose(f) != 0)
        return cf_fail("%s: cannot write", path);
    progress("%s: %u KiB", path, count * 16);
    printf("\n");
    return 0;
}

static volatile sig_atomic_t stop;

static void on_interrupt(int sig)
{
    (void)sig;
    stop = 1;
}

static int do_watch(reader_t *r)
{
    static uint8_t low[BLOCK_SIZE], high[BLOCK_SIZE];
    char last[96] = "", state[96], a[9], b[9], stamp[16];
    time_t t;

    printf("D7..D0 as seen at 0x0000 and 0x4000 ('#' driven, '.' floating); Ctrl+C stops\n");
    fflush(stdout);
    stop = 0;
    signal(SIGINT, on_interrupt);
    while (!stop) {
        if (reader_block(r, 0x0000, low) < 0 || reader_block(r, 0x4000, high) < 0) {
            signal(SIGINT, SIG_DFL);
            return -1;
        }
        driven_lines(low, 0x0000, a);
        driven_lines(high, 0x4000, b);
        snprintf(state, sizeof state, "0x0000 %s  0x4000 %s  halves %s", a, b,
                 memcmp(low, high, BLOCK_SIZE) == 0 ? "equal" : "differ");
        if (strcmp(state, last) != 0) {
            t = time(NULL);
            strftime(stamp, sizeof stamp, "%H:%M:%S", localtime(&t));
            printf("%s %s\n", stamp, state);
            fflush(stdout);
            strcpy(last, state);
        }
        sleep_ms(500);
    }
    signal(SIGINT, SIG_DFL);
    printf("\n");
    return 0;
}

static int usage_error(const char *what)
{
    fprintf(stderr, "cartflash: %s\n\n%s", what, usage_text);
    return 2;
}

int cartflash_main(int argc, char **argv)
{
    const char *port = NULL, *cmd = NULL, *arg = NULL;
    char found[256];
    unsigned read_banks = 0;
    reader_t reader;
    cart_t cart;
    link_t *link;
    int i, rc;

    for (i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (strcmp(a, "-h") == 0 || strcmp(a, "--help") == 0) {
            fputs(usage_text, stdout);
            return 0;
        } else if (strcmp(a, "--version") == 0) {
            printf("cartflash %s (reader firmware %d.x)\n", PROGRAM_VERSION, FIRMWARE_MAJOR);
            return 0;
        } else if (strcmp(a, "--port") == 0) {
            if (++i == argc)
                return usage_error("--port needs a port");
            port = argv[i];
        } else if (strncmp(a, "--port=", 7) == 0) {
            port = a + 7;
        } else if (strcmp(a, "--banks") == 0 || strncmp(a, "--banks=", 8) == 0) {
            const char *n = a[7] == '=' ? a + 8 : (++i < argc ? argv[i] : NULL);
            char *end;
            long v = n ? strtol(n, &end, 10) : 0;
            if (!n || *end || v < 1 || v > (long)MAX_BANKS)
                return usage_error("--banks needs a number from 1 to 32");
            read_banks = (unsigned)v;
        } else if (a[0] == '-' && a[1]) {
            fprintf(stderr, "cartflash: unknown option %s\n\n%s", a, usage_text);
            return 2;
        } else if (!cmd) {
            cmd = a;
        } else if (!arg) {
            arg = a;
        } else {
            return usage_error("too many arguments");
        }
    }
    if (!cmd)
        return usage_error("no command");
    if (strcmp(cmd, "flash") == 0 || strcmp(cmd, "verify") == 0 || strcmp(cmd, "read") == 0) {
        if (!arg)
            return usage_error(strcmp(cmd, "read") == 0 ? "read needs a file to write"
                                                        : "this command needs a ROM file");
    } else if (strcmp(cmd, "info") == 0 || strcmp(cmd, "watch") == 0) {
        if (arg)
            return usage_error("too many arguments");
    } else {
        fprintf(stderr, "cartflash: unknown command %s\n\n%s", cmd, usage_text);
        return 2;
    }

    if (!port) {
        if (serial_find_reader(found, sizeof found) < 0)
            goto fail;
        port = found;
    }
    link = serial_open(port);
    if (!link)
        goto fail;
    rc = reader_open(&reader, link, port);
    if (rc == 0 && strcmp(cmd, "watch") == 0) {
        rc = do_watch(&reader);
    } else if (rc == 0 && (rc = cart_detect(&reader, &cart)) == 0) {
        printf("%s: %s, %s cartridge, %s, %u KiB (%u banks of 16 KiB)\n", port,
               reader.version, cart.board, cart.chip, cart.banks * 16, cart.banks);
        fflush(stdout);
        if (strcmp(cmd, "info") == 0)
            rc = do_info(&reader, &cart);
        else if (strcmp(cmd, "flash") == 0)
            rc = do_flash(&reader, &cart, arg);
        else if (strcmp(cmd, "verify") == 0)
            rc = do_verify(&reader, &cart, arg);
        else
            rc = do_read(&reader, &cart, arg, read_banks ? read_banks : cart.banks);
    }
    link->close(link);
    if (rc == 0)
        return 0;
fail:
    fflush(stdout);
    fprintf(stderr, "\nerror: %s\n", cf_error());
    return 1;
}
