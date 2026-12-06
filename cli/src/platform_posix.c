/*
 * Linux (POSIX): termios serial ports, the reader found through sysfs.
 */
#define _DEFAULT_SOURCE             /* cfmakeraw */
#define _POSIX_C_SOURCE 200809L

#include "cartflash.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

typedef struct {
    link_t link;
    int fd;
} posix_link_t;

static int fd_of(link_t *link)
{
    return ((posix_link_t *)link)->fd;
}

static int px_write(link_t *link, const uint8_t *data, size_t n)
{
    uint64_t deadline = now_ms() + 3000;
    size_t done = 0;

    while (done < n) {
        ssize_t k = write(fd_of(link), data + done, n - done);
        if (k > 0) {
            done += (size_t)k;
        } else if (k < 0 && errno != EAGAIN && errno != EINTR) {
            return cf_fail("serial write: %s", strerror(errno));
        } else {
            struct pollfd p = {fd_of(link), POLLOUT, 0};
            int64_t left = (int64_t)(deadline - now_ms());
            if (left <= 0)
                return cf_fail("serial write: timeout");
            poll(&p, 1, (int)left);
        }
    }
    return 0;
}

static size_t px_read(link_t *link, uint8_t *data, size_t n, unsigned timeout_ms)
{
    uint64_t deadline = now_ms() + timeout_ms;
    size_t got = 0;

    while (got < n) {
        struct pollfd p = {fd_of(link), POLLIN, 0};
        int64_t left = (int64_t)(deadline - now_ms());
        int rc;
        ssize_t k;

        if (left <= 0)
            break;
        rc = poll(&p, 1, (int)left);
        if (rc < 0 && errno == EINTR)
            continue;
        if (rc <= 0)
            break;
        k = read(fd_of(link), data + got, n - got);
        if (k > 0)
            got += (size_t)k;
        else if (k == 0 || (errno != EAGAIN && errno != EINTR))
            break;                          /* hung up or failed */
    }
    return got;
}

static void px_set_dtr(link_t *link, int on)
{
    int bits = TIOCM_DTR;
    ioctl(fd_of(link), on ? TIOCMBIS : TIOCMBIC, &bits);   /* not on a pty */
}

static void px_discard_input(link_t *link)
{
    tcflush(fd_of(link), TCIFLUSH);
}

static void px_close(link_t *link)
{
    close(fd_of(link));
    free(link);
}

link_t *serial_open(const char *name)
{
    struct termios tio;
    posix_link_t *pl;
    int fd = open(name, O_RDWR | O_NOCTTY | O_NONBLOCK);

    if (fd < 0) {
        cf_fail("%s: %s", name, strerror(errno));
        return NULL;
    }
    if (tcgetattr(fd, &tio) != 0) {
        cf_fail("%s: not a serial port", name);
        close(fd);
        return NULL;
    }
    cfmakeraw(&tio);
    cfsetispeed(&tio, B115200);     /* a USB CDC port ignores the speed */
    cfsetospeed(&tio, B115200);
    tio.c_cflag |= CLOCAL | CREAD;
    tio.c_cc[VMIN] = 0;
    tio.c_cc[VTIME] = 0;
    if (tcsetattr(fd, TCSANOW, &tio) != 0) {
        cf_fail("%s: cannot configure: %s", name, strerror(errno));
        close(fd);
        return NULL;
    }
    pl = calloc(1, sizeof *pl);
    if (!pl) {
        close(fd);
        cf_fail("out of memory");
        return NULL;
    }
    pl->fd = fd;
    pl->link.write = px_write;
    pl->link.read = px_read;
    pl->link.set_dtr = px_set_dtr;
    pl->link.discard_input = px_discard_input;
    pl->link.close = px_close;
    return &pl->link;
}

static unsigned read_hex_file(const char *path)
{
    unsigned v = 0;
    FILE *f = fopen(path, "r");
    if (f) {
        if (fscanf(f, "%x", &v) != 1)
            v = 0;
        fclose(f);
    }
    return v;
}

/* /sys/class/tty/ttyACMn/device is the USB interface; its parent, the USB
 * device, has idVendor and idProduct. */
int serial_find_reader(char *name, size_t size)
{
    char path[512], best[256] = "";
    struct dirent *e;
    DIR *d = opendir("/sys/class/tty");

    if (!d)
        return cf_fail("no GBCR reader found (no /sys/class/tty); give --port");
    while ((e = readdir(d)) != NULL) {
        if (strncmp(e->d_name, "ttyACM", 6) != 0 && strncmp(e->d_name, "ttyUSB", 6) != 0)
            continue;
        snprintf(path, sizeof path, "/sys/class/tty/%s/device/../idVendor", e->d_name);
        if (read_hex_file(path) != READER_VID)
            continue;
        snprintf(path, sizeof path, "/sys/class/tty/%s/device/../idProduct", e->d_name);
        if (read_hex_file(path) != READER_PID)
            continue;
        if (!best[0] || strcmp(e->d_name, best) < 0)       /* the lowest: stable */
            snprintf(best, sizeof best, "%s", e->d_name);
    }
    closedir(d);
    if (!best[0])
        return cf_fail("no GBCR reader found (USB %04X:%04X); give --port",
                       READER_VID, READER_PID);
    snprintf(name, size, "/dev/%s", best);
    return 0;
}

void sleep_ms(unsigned ms)
{
    struct timespec t;
    t.tv_sec = ms / 1000;
    t.tv_nsec = (long)(ms % 1000) * 1000000L;
    while (nanosleep(&t, &t) != 0 && errno == EINTR)
        ;
}

uint64_t now_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000u + (uint64_t)t.tv_nsec / 1000000u;
}
