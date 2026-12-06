/*
 * Windows: Win32 COM ports, the reader found through SetupAPI.
 */
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0601      /* Windows 7: GetTickCount64 */
#endif
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <setupapi.h>

#include "cartflash.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    link_t link;
    HANDLE h;
    DWORD read_timeout;             /* the one in COMMTIMEOUTS now */
} win_link_t;

static HANDLE handle_of(link_t *link)
{
    return ((win_link_t *)link)->h;
}

static const char *last_error(void)
{
    static char text[256];
    DWORD n = FormatMessageA(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
                             NULL, GetLastError(), 0, text, sizeof text, NULL);
    while (n > 0 && (text[n - 1] == '\n' || text[n - 1] == '\r' || text[n - 1] == '.'))
        text[--n] = '\0';
    return n ? text : "unknown error";
}

static int set_timeouts(win_link_t *wl, DWORD read_ms)
{
    COMMTIMEOUTS t;
    memset(&t, 0, sizeof t);
    t.ReadTotalTimeoutConstant = read_ms;   /* ReadFile waits for all, or this */
    t.WriteTotalTimeoutConstant = 3000;
    if (!SetCommTimeouts(wl->h, &t))
        return -1;
    wl->read_timeout = read_ms;
    return 0;
}

static int w_write(link_t *link, const uint8_t *data, size_t n)
{
    size_t done = 0;
    while (done < n) {
        DWORD k = 0;
        if (!WriteFile(handle_of(link), data + done, (DWORD)(n - done), &k, NULL))
            return cf_fail("serial write: %s", last_error());
        if (k == 0)
            return cf_fail("serial write: timeout");
        done += k;
    }
    return 0;
}

static size_t w_read(link_t *link, uint8_t *data, size_t n, unsigned timeout_ms)
{
    win_link_t *wl = (win_link_t *)link;
    ULONGLONG deadline = GetTickCount64() + timeout_ms;
    size_t got = 0;

    while (got < n) {
        ULONGLONG now = GetTickCount64();
        DWORD k = 0, left;
        if (now >= deadline)
            break;
        left = (DWORD)(deadline - now);
        if (left != wl->read_timeout && set_timeouts(wl, left) < 0)
            break;
        if (!ReadFile(wl->h, data + got, (DWORD)(n - got), &k, NULL))
            break;
        got += k;
        if (k == 0)
            break;                          /* the total timeout passed */
    }
    return got;
}

static void w_set_dtr(link_t *link, int on)
{
    EscapeCommFunction(handle_of(link), on ? SETDTR : CLRDTR);
}

static void w_discard_input(link_t *link)
{
    PurgeComm(handle_of(link), PURGE_RXCLEAR);
}

static void w_close(link_t *link)
{
    CloseHandle(handle_of(link));
    free(link);
}

link_t *serial_open(const char *name)
{
    char path[64];
    DCB dcb;
    win_link_t *wl;
    HANDLE h;

    /* \\.\COMn: the only form that works from COM10 on */
    if (strncmp(name, "\\\\.\\", 4) == 0)
        snprintf(path, sizeof path, "%s", name);
    else
        snprintf(path, sizeof path, "\\\\.\\%s", name);
    h = CreateFileA(path, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        cf_fail("%s: %s", name, last_error());
        return NULL;
    }
    memset(&dcb, 0, sizeof dcb);
    dcb.DCBlength = sizeof dcb;
    if (!GetCommState(h, &dcb)) {
        cf_fail("%s: not a serial port (%s)", name, last_error());
        CloseHandle(h);
        return NULL;
    }
    dcb.BaudRate = 115200;          /* a USB CDC port ignores the speed */
    dcb.ByteSize = 8;
    dcb.Parity = NOPARITY;
    dcb.StopBits = ONESTOPBIT;
    dcb.fBinary = TRUE;
    dcb.fParity = FALSE;
    dcb.fOutxCtsFlow = FALSE;
    dcb.fOutxDsrFlow = FALSE;
    dcb.fDtrControl = DTR_CONTROL_ENABLE;
    dcb.fDsrSensitivity = FALSE;
    dcb.fOutX = FALSE;
    dcb.fInX = FALSE;
    dcb.fNull = FALSE;
    dcb.fRtsControl = RTS_CONTROL_ENABLE;
    dcb.fAbortOnError = FALSE;
    if (!SetCommState(h, &dcb)) {
        cf_fail("%s: cannot configure (%s)", name, last_error());
        CloseHandle(h);
        return NULL;
    }
    SetupComm(h, 65536, 65536);
    wl = calloc(1, sizeof *wl);
    if (!wl) {
        CloseHandle(h);
        cf_fail("out of memory");
        return NULL;
    }
    wl->h = h;
    if (set_timeouts(wl, 3000) < 0) {
        cf_fail("%s: cannot set timeouts (%s)", name, last_error());
        CloseHandle(h);
        free(wl);
        return NULL;
    }
    wl->link.write = w_write;
    wl->link.read = w_read;
    wl->link.set_dtr = w_set_dtr;
    wl->link.discard_input = w_discard_input;
    wl->link.close = w_close;
    return &wl->link;
}

/* The device setup class of COM ports: GUID_DEVCLASS_PORTS. */
static const GUID ports_class = {
    0x4d36e978, 0xe325, 0x11ce, {0xbf, 0xc1, 0x08, 0x00, 0x2b, 0xe1, 0x03, 0x18}};

/* The first present COM port whose hardware has the reader's USB ID; its
 * instance ID looks like USB\VID_2341&PID_0036\<serial>. */
int serial_find_reader(char *name, size_t size)
{
    char want[32], id[256], port[64];
    SP_DEVINFO_DATA info;
    HDEVINFO set;
    DWORD i;
    int found = 0;

    snprintf(want, sizeof want, "VID_%04X&PID_%04X", READER_VID, READER_PID);
    set = SetupDiGetClassDevsA(&ports_class, NULL, NULL, DIGCF_PRESENT);
    if (set == INVALID_HANDLE_VALUE)
        return cf_fail("cannot list COM ports (%s); give --port", last_error());
    info.cbSize = sizeof info;
    for (i = 0; !found && SetupDiEnumDeviceInfo(set, i, &info); i++) {
        HKEY key;
        DWORD type, len = sizeof port - 1;
        char *c;

        if (!SetupDiGetDeviceInstanceIdA(set, &info, id, sizeof id, NULL))
            continue;
        for (c = id; *c; c++)
            if (*c >= 'a' && *c <= 'z')
                *c = (char)(*c - 'a' + 'A');
        if (!strstr(id, want))
            continue;
        key = SetupDiOpenDevRegKey(set, &info, DICS_FLAG_GLOBAL, 0, DIREG_DEV, KEY_READ);
        if (key == INVALID_HANDLE_VALUE)
            continue;
        if (RegQueryValueExA(key, "PortName", NULL, &type, (LPBYTE)port, &len) == ERROR_SUCCESS
            && type == REG_SZ && len > 0) {
            port[len] = '\0';              /* the value need not end in one */
            snprintf(name, size, "%s", port);
            found = 1;
        }
        RegCloseKey(key);
    }
    SetupDiDestroyDeviceInfoList(set);
    if (!found)
        return cf_fail("no GBCR reader found (USB %04X:%04X); give --port",
                       READER_VID, READER_PID);
    return 0;
}

void sleep_ms(unsigned ms)
{
    Sleep(ms);
}

uint64_t now_ms(void)
{
    return (uint64_t)GetTickCount64();
}
