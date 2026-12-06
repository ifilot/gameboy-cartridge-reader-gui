/*
 * The POSIX serial code against the fake reader behind a pseudo-terminal:
 * cartflash opens the pty like a /dev/ttyACM port, a child process plays
 * the reader on the other side.
 */
#define _XOPEN_SOURCE 700
#define _DEFAULT_SOURCE

#include "cartflash.h"
#include "fake_reader.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

static void serve(fake_t *f, int master)
{
    uint8_t buf[4096];

    for (;;) {
        ssize_t k = read(master, buf, sizeof buf);
        if (k <= 0) {
            if (k < 0 && errno != EIO && errno != EINTR)
                _exit(1);
            usleep(1000);                       /* the port is not open yet */
            continue;
        }
        fake_receive(f, buf, (size_t)k);
        while (f->out_pos < f->out_len) {
            ssize_t w = write(master, f->out + f->out_pos, f->out_len - f->out_pos);
            if (w > 0)
                f->out_pos += (size_t)w;
            else if (errno != EAGAIN && errno != EINTR)
                _exit(1);
        }
        f->out_pos = f->out_len = 0;
    }
}

int main(void)
{
    static uint8_t rom[8 * BANK_SIZE], dump[8 * BANK_SIZE];
    char *argv[6];
    const char *slave;
    fake_t *f;
    FILE *file;
    unsigned i;
    int master, rc, ok = 1;
    pid_t child;

    /* shared, so that the test sees what the child wrote to the flash */
    f = mmap(NULL, sizeof *f, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    if (f == MAP_FAILED)
        return 2;
    fake_init(f, "GBCR-AVR-V3.1.0", 0xB7);

    master = posix_openpt(O_RDWR | O_NOCTTY);
    if (master < 0 || grantpt(master) != 0 || unlockpt(master) != 0 || !(slave = ptsname(master))) {
        perror("pty");
        return 2;
    }
    child = fork();
    if (child == 0)
        serve(f, master);

    for (i = 0; i < sizeof rom; i++)
        rom[i] = (uint8_t)(i * 7 + (i >> 14));
    file = fopen("t_pty.gb", "wb");
    fwrite(rom, 1, sizeof rom, file);
    fclose(file);

    argv[0] = "cartflash";
    argv[1] = "--port";
    argv[2] = (char *)slave;
    argv[3] = "flash";
    argv[4] = "t_pty.gb";
    argv[5] = NULL;
    rc = cartflash_main(5, argv);
    if (rc != 0 || memcmp(f->flash, rom, sizeof rom) != 0) {
        fprintf(stderr, "flash over the pty failed (%d)\n", rc);
        ok = 0;
    }
    argv[3] = "read";
    argv[4] = "t_pty_dump.gb";
    rc = cartflash_main(5, argv);
    file = fopen("t_pty_dump.gb", "rb");
    if (rc != 0 || !file || fread(dump, 1, sizeof dump, file) != sizeof dump
        || memcmp(dump, rom, sizeof dump) != 0) {
        fprintf(stderr, "read over the pty failed (%d)\n", rc);
        ok = 0;
    }
    if (file)
        fclose(file);

    kill(child, SIGTERM);
    waitpid(child, NULL, 0);
    remove("t_pty.gb");
    remove("t_pty_dump.gb");
    printf("\n%s\n", ok ? "serial (pty) tests passed" : "serial (pty) tests FAILED");
    return ok ? 0 : 1;
}
