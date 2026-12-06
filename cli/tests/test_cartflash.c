/*
 * cartflash against the fake reader: every command on both cartridges,
 * firmware 3.0 and 3.1, and the errors a user can run into.
 */
#include "cartflash.h"
#include "fake_reader.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static fake_t fake;
static int no_reader;
static uint64_t clock_ms;
static int failures;

#define CHECK(c) do { if (!(c)) { \
    fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #c); failures++; } } while (0)

/* ---- platform stand-ins: the fake reader and a simulated clock --------- */

link_t *serial_open(const char *name)
{
    if (strcmp(name, "FAKE") != 0) {
        cf_fail("%s: no such port", name);
        return NULL;
    }
    return &fake.link;
}

int serial_find_reader(char *name, size_t size)
{
    if (no_reader)
        return cf_fail("no GBCR reader found (USB 2341:0036); give --port");
    snprintf(name, size, "FAKE");
    return 0;
}

void sleep_ms(unsigned ms) { clock_ms += ms; }
uint64_t now_ms(void) { return clock_ms; }

/* ---- helpers ----------------------------------------------------------- */

static int run(const char *first, ...)
{
    char *argv[16];
    int argc = 0;
    const char *a = first;
    va_list ap;

    argv[argc++] = (char *)"cartflash";
    va_start(ap, first);
    while (a) {
        argv[argc++] = (char *)a;
        a = va_arg(ap, const char *);
    }
    va_end(ap);
    argv[argc] = NULL;
    return cartflash_main(argc, argv);
}

static void write_file(const char *path, const uint8_t *data, size_t n)
{
    FILE *f = fopen(path, "wb");
    if (!f || fwrite(data, 1, n, f) != n) {
        fprintf(stderr, "cannot write %s\n", path);
        exit(2);
    }
    fclose(f);
}

static size_t read_file(const char *path, uint8_t *data, size_t max)
{
    FILE *f = fopen(path, "rb");
    size_t n;
    if (!f)
        return 0;
    n = fread(data, 1, max, f);
    fclose(f);
    return n;
}

/* Like the test ROM: a pattern per bank, the upper half of every eighth
 * bank blank, and a header in bank 0. */
static uint8_t *image(unsigned banks)
{
    uint8_t *rom = malloc((size_t)banks * BANK_SIZE);
    unsigned b, o;
    for (b = 0; b < banks; b++)
        for (o = 0; o < BANK_SIZE; o++) {
            uint8_t v = (uint8_t)(o ^ (o >> 8) ^ (b * 0x1D));
            rom[(size_t)b * BANK_SIZE + o] = (b % 8 == 7 && o >= 0x2000) ? 0xFF : v;
        }
    memcpy(rom + 0x134, "CARTTEST", 8);
    return rom;
}

static int has(const char *text)
{
    return strstr(cf_error(), text) != NULL;
}

/* The cartridge code directly, without the command line. */
static int attach(reader_t *r, cart_t *cart)
{
    if (reader_attach(r, &fake.link, "FAKE", fake.version) < 0)
        return -1;
    return cart_detect(r, cart);
}

/* ---- tests ------------------------------------------------------------- */

static void test_detect(void)
{
    static const uint8_t ids[3] = {0xB5, 0xB6, 0xB7};
    reader_t r;
    cart_t cart;
    unsigned i;

    for (i = 0; i < 3; i++) {
        fake_init(&fake, "GBCR-AVR-V3.1.0", ids[i]);
        fake.bank = 4;                          /* an even bank, left by a game */
        CHECK(attach(&r, &cart) == 0);
        CHECK(cart.kind == CART_ATF1502);
        CHECK(cart.banks == 8u << i);
        CHECK(strcmp(cart.chip, i == 0 ? "SST39SF010" : i == 1 ? "SST39SF020" : "SST39SF040") == 0);
        CHECK(fake.bank == 1);                  /* left as a cold start */

        fake_init(&fake, "GBCR-AVR-V3.1.0", ids[i]);
        fake.simple = 1;                        /* a 020 or 040 fits: 32 KiB used */
        CHECK(attach(&r, &cart) == 0);
        CHECK(cart.kind == CART_SIMPLE);
        CHECK(cart.banks == 2);
        CHECK(strcmp(cart.board, "simple") == 0);
    }
}

static void test_detect_rom_starting_with_id(void)
{
    /* The plain bytes at 0x0000 equal the ID: the banks decide. */
    reader_t r;
    cart_t cart;
    fake_init(&fake, "GBCR-AVR-V3.1.0", 0xB7);
    fake.flash[0] = 0xBF;
    fake.flash[1] = 0xB7;
    CHECK(attach(&r, &cart) == 0);
    CHECK(cart.kind == CART_ATF1502);

    fake_init(&fake, "GBCR-AVR-V3.1.0", 0xB5);
    fake.simple = 1;
    fake.flash[0] = 0xBF;
    fake.flash[1] = 0xB5;
    CHECK(attach(&r, &cart) == 0);
    CHECK(cart.kind == CART_SIMPLE);
}

static void test_detect_failures(void)
{
    reader_t r;
    cart_t cart;

    fake_init(&fake, "GBCR-AVR-V3.1.0", 0xB5);
    fake.mask_rom = 1;                          /* a game: no flash answers */
    CHECK(attach(&r, &cart) == -1);
    CHECK(has("no flash chip answers"));
    CHECK(fake.bank == 1);

    fake_init(&fake, "GBCR-AVR-V3.1.0", 0xB5);
    fake.unstable = 1;                          /* bad contacts */
    CHECK(run("info", NULL) == 1);
    CHECK(has("reads differently each time"));

    CHECK(reader_attach(&r, &fake.link, "FAKE", "GBCR-AVR-V2.0.0") == -1);
    CHECK(has("firmware GBCR-AVR-V2.0.0 is not supported"));
    CHECK(reader_attach(&r, &fake.link, "FAKE", "GBCR-8515-V1.0.0") == -1);
    CHECK(has("not a GBCR reader"));
}

static void test_flash_simple(void)
{
    uint8_t *rom = image(2);
    fake_init(&fake, "GBCR-AVR-V3.1.0", 0xB5);
    fake.simple = 1;
    write_file("t_rom.gb", rom, 2 * BANK_SIZE);
    CHECK(run("flash", "t_rom.gb", NULL) == 0);
    CHECK(memcmp(fake.flash, rom, 2 * BANK_SIZE) == 0);
    CHECK(fake.esst_commands == 8);             /* sector erase, with AUDIO */
    CHECK(fake.wb_commands == 0);
    CHECK(fake.wr_commands <= 4);               /* only detection's bank selects */
    CHECK(run("verify", "t_rom.gb", NULL) == 0);
    CHECK(run("read", "t_dump.gb", NULL) == 0);

    /* Old firmware: the same, as WRST is all the simple cartridge needs. */
    fake_init(&fake, "GBCR-AVR-V3.0.0", 0xB5);
    fake.simple = 1;
    write_file("t_rom.gb", rom, 2 * BANK_SIZE - 300);
    CHECK(run("flash", "t_rom.gb", NULL) == 0);
    CHECK(memcmp(fake.flash, rom, 2 * BANK_SIZE - 300) == 0);
    CHECK(fake.flash[2 * BANK_SIZE - 1] == 0xFF);
    free(rom);
}

static void test_simple_limits(void)
{
    uint8_t *rom = image(4);
    static uint8_t data[BANK_SIZE];
    reader_t r;
    cart_t cart;

    fake_init(&fake, "GBCR-AVR-V3.1.0", 0xB7);
    fake.simple = 1;
    write_file("t_rom.gb", rom, 4 * BANK_SIZE);
    CHECK(run("flash", "t_rom.gb", NULL) == 1);
    CHECK(has("64 KiB does not fit in 32 KiB, the size of this simple cartridge"));
    CHECK(fake.esst_commands == 0);             /* refused before erasing */

    CHECK(attach(&r, &cart) == 0);
    CHECK(cart_read_bank(&r, &cart, 2, data) == -1);
    CHECK(has("the simple cartridge has 2 banks"));
    free(rom);
}

/* A poll hook that asks to stop on its fourth call. */
static int poll_three(void *ctx, unsigned done, unsigned total)
{
    unsigned *calls = (unsigned *)ctx;
    (void)done;
    (void)total;
    return ++*calls > 3;
}

static void test_cancel(void)
{
    unsigned calls = 0;
    uint8_t *rom = image(2);
    reader_t r;
    cart_t cart;

    fake_init(&fake, "GBCR-AVR-V3.1.0", 0xB7);
    CHECK(attach(&r, &cart) == 0);
    CHECK(cart_erase(&r, &cart) == 0);
    r.poll_ctx = &calls;
    r.poll = poll_three;
    CHECK(cart_program(&r, &cart, 1, rom + BANK_SIZE) == -1);
    CHECK(has("cancelled"));
    CHECK(calls == 4);
    free(rom);
}

static void test_rom_warning(void)
{
    static uint8_t rom[4 * BANK_SIZE];
    cart_t simple = {CART_SIMPLE, "simple", "SST39SF010", 2};
    cart_t atf = {CART_ATF1502, "ATF1502", "SST39SF040", 32};

    rom[0x147] = 0x00;
    CHECK(cart_rom_warning(&simple, rom, 2 * BANK_SIZE) == NULL);
    CHECK(cart_rom_warning(&atf, rom, 2 * BANK_SIZE) == NULL);
    CHECK(strstr(cart_rom_warning(&atf, rom, 4 * BANK_SIZE), "names no mapper"));
    CHECK(cart_rom_warning(&atf, rom, 0x100) == NULL);  /* no header */
    rom[0x147] = 0x01;                          /* MBC1 */
    CHECK(cart_rom_warning(&atf, rom, 4 * BANK_SIZE) == NULL);
    CHECK(strstr(cart_rom_warning(&simple, rom, 2 * BANK_SIZE), "asks for a mapper"));
    rom[0x147] = 0x19;                          /* MBC5 */
    CHECK(cart_rom_warning(&atf, rom, 4 * BANK_SIZE) == NULL);
    rom[0x147] = 0x03;                          /* MBC1+RAM+BATTERY, like Quartet */
    CHECK(strstr(cart_rom_warning(&atf, rom, 2 * BANK_SIZE), "save RAM"));
    CHECK(strstr(cart_rom_warning(&simple, rom, 2 * BANK_SIZE), "save RAM"));
    rom[0x147] = 0x11;                          /* MBC3 */
    CHECK(strstr(cart_rom_warning(&atf, rom, 4 * BANK_SIZE), "like MBC1 or MBC5"));
}

static void test_flash_banked(void)
{
    uint8_t *rom = image(32);
    fake_init(&fake, "GBCR-AVR-V3.1.0", 0xB7);
    fake.bank = 6;                              /* an even bank: no ID until bank 1 */
    write_file("t_rom.gb", rom, 32 * BANK_SIZE);
    CHECK(run("flash", "t_rom.gb", NULL) == 0);
    CHECK(memcmp(fake.flash, rom, 32 * BANK_SIZE) == 0);
    CHECK(fake.wb_commands > 0);
    CHECK(fake.wr_commands < 1000);             /* no byte-by-byte banks */
    CHECK(run("verify", "t_rom.gb", NULL) == 0);
    free(rom);
}

static void test_flash_old_firmware(void)
{
    uint8_t *rom = image(4);
    fake_init(&fake, "GBCR-AVR-V3.0.0", 0xB7);
    write_file("t_rom.gb", rom, 4 * BANK_SIZE);
    CHECK(run("flash", "t_rom.gb", NULL) == 0);
    CHECK(memcmp(fake.flash, rom, 4 * BANK_SIZE) == 0);
    CHECK(fake.wb_commands == 0);
    CHECK(fake.wr_commands > 6 * 16000);        /* bank 2: six WR per byte */
    free(rom);
}

static void test_short_rom(void)
{
    uint8_t *rom = image(2);
    size_t i;
    int blank = 1;
    fake_init(&fake, "GBCR-AVR-V3.1.0", 0xB7);
    write_file("t_rom.gb", rom, 2 * BANK_SIZE - 100);   /* padded with 0xFF */
    CHECK(run("--port", "FAKE", "flash", "t_rom.gb", NULL) == 0);
    CHECK(memcmp(fake.flash, rom, 2 * BANK_SIZE - 100) == 0);
    for (i = 2 * BANK_SIZE - 100; i < FAKE_FLASH; i++)
        if (fake.flash[i] != 0xFF)
            blank = 0;
    CHECK(blank);                               /* the chip was erased */
    free(rom);
}

static void test_verify_mismatch(void)
{
    uint8_t *rom = image(4);
    fake_init(&fake, "GBCR-AVR-V3.1.0", 0xB7);
    write_file("t_rom.gb", rom, 4 * BANK_SIZE);
    CHECK(run("flash", "t_rom.gb", NULL) == 0);
    fake.flash[3 * BANK_SIZE + 0x123] ^= 0x01;
    CHECK(run("verify", "t_rom.gb", NULL) == 1);
    CHECK(has("bank 3: 1 bytes differ, first at 4123"));
    free(rom);
}

static void test_retry_weak_byte(void)
{
    /* Firmware 3.0 programs even banks byte by byte with WR, unchecked; a
     * byte that missed its program is programmed again after the verify. */
    uint8_t *rom = image(4);
    fake_init(&fake, "GBCR-AVR-V3.0.0", 0xB7);
    write_file("t_rom.gb", rom, 4 * BANK_SIZE);
    fake.drop_program = 2 * BANK_SIZE + 0x0456 + 1;
    CHECK(run("flash", "t_rom.gb", NULL) == 0);
    CHECK(memcmp(fake.flash, rom, 4 * BANK_SIZE) == 0);
    free(rom);
}

static void test_read(void)
{
    static uint8_t dump[3 * BANK_SIZE];
    fake_init(&fake, "GBCR-AVR-V3.1.0", 0xB7);
    CHECK(run("read", "t_dump.gb", "--banks", "2", NULL) == 0);
    CHECK(read_file("t_dump.gb", dump, sizeof dump) == 2 * BANK_SIZE);
    CHECK(memcmp(dump, fake.flash, 2 * BANK_SIZE) == 0);
    CHECK(run("read", "t_dump.gb", NULL) == 0);         /* the whole chip */
    CHECK(read_file("t_dump.gb", dump, sizeof dump) == 3 * BANK_SIZE);
}

static void test_info(void)
{
    fake_init(&fake, "GBCR-AVR-V3.1.0", 0xB6);
    CHECK(run("info", NULL) == 0);
}

static void test_errors(void)
{
    uint8_t *rom = image(16);

    fake_init(&fake, "GBCR-AVR-V3.1.0", 0xB7);
    fake.floating = 1;
    CHECK(run("info", NULL) == 1);
    CHECK(has("does not drive the data bus"));

    fake_init(&fake, "GBCR-AVR-V2.0.0", 0xB7);
    CHECK(run("info", NULL) == 1);
    CHECK(has("firmware GBCR-AVR-V2.0.0 is not supported"));

    fake_init(&fake, "SOMETHING-ELSE", 0xB7);
    CHECK(run("info", NULL) == 1);
    CHECK(has("not a GBCR reader"));

    fake_init(&fake, "GBCR-AVR-V3.1.0", 0xB5);  /* 128 KiB */
    write_file("t_rom.gb", rom, 16 * BANK_SIZE);
    CHECK(run("flash", "t_rom.gb", NULL) == 1);
    CHECK(has("256 KiB does not fit in 128 KiB"));

    fake_init(&fake, "GBCR-AVR-V3.1.0", 0xB7);
    fake.device_id = 0x12;                      /* not an SST39SF0x0 */
    CHECK(run("info", NULL) == 1);
    CHECK(has("flash ID BF 12"));

    fake_init(&fake, "GBCR-AVR-V3.1.0", 0xB7);
    CHECK(run("flash", "t_missing.gb", NULL) == 1);
    CHECK(has("t_missing.gb: cannot open"));

    no_reader = 1;
    CHECK(run("info", NULL) == 1);
    CHECK(has("no GBCR reader found"));
    no_reader = 0;
    CHECK(run("--port", "COM99", "info", NULL) == 1);
    CHECK(has("COM99"));
    free(rom);
}

static void test_usage(void)
{
    CHECK(run(NULL) == 2);
    CHECK(run("frobnicate", NULL) == 2);
    CHECK(run("flash", NULL) == 2);
    CHECK(run("info", "extra", NULL) == 2);
    CHECK(run("read", "x.gb", "--banks", "40", NULL) == 2);
    CHECK(run("--bogus", NULL) == 2);
    CHECK(run("--port", NULL) == 2);
    CHECK(run("--version", NULL) == 0);
    CHECK(run("--help", NULL) == 0);
}

static void test_driven_lines(void)
{
    uint8_t block[BLOCK_SIZE];
    char lines[9];
    unsigned i;
    for (i = 0; i < BLOCK_SIZE; i++)
        block[i] = (uint8_t)i;                  /* nothing drives the bus */
    driven_lines(block, 0x0000, lines);
    CHECK(strcmp(lines, "........") == 0);
    block[5] ^= 0x81;                           /* D7 and D0 differ */
    driven_lines(block, 0x0000, lines);
    CHECK(strcmp(lines, "#......#") == 0);
}

int main(void)
{
    test_detect();
    test_detect_rom_starting_with_id();
    test_detect_failures();
    test_flash_simple();
    test_simple_limits();
    test_cancel();
    test_rom_warning();
    test_flash_banked();
    test_flash_old_firmware();
    test_short_rom();
    test_verify_mismatch();
    test_retry_weak_byte();
    test_read();
    test_info();
    test_errors();
    test_usage();
    test_driven_lines();
    remove("t_rom.gb");
    remove("t_dump.gb");
    if (failures) {
        fprintf(stderr, "\n%d checks failed\n", failures);
        return 1;
    }
    printf("\nall cartflash tests passed\n");
    return 0;
}
