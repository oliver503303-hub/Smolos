#include <stdio.h>
// SmolOS Web Browser — the platform layer (bplat functions of browser.h)
// on SmolOS system calls. bp_pump / bp_status live in main.c.
#include <string.h>
#include "browser.h"
#include "smolos.h"
#include "syscall.h"

#define SLICE_MS 50                 // how often the window gets a turn while waiting

int bp_resolve(const char *host, uint32_t *ip) {
    // this computer (the kernel sends 127.x over its loopback path)
    if (!strcmp(host, "localhost") || !strcmp(host, "localhost.localdomain")) { *ip = 0x7F000001; return 0; }
    // dotted quad?
    uint32_t v = 0, part = 0; int dots = 0, digits = 0;
    const char *p = host;
    for (; *p; p++) {
        if (*p >= '0' && *p <= '9') { part = part * 10 + (uint32_t)(*p - '0'); digits++; if (part > 255 || digits > 3) break; }
        else if (*p == '.' && digits) { v = (v << 8) | part; part = 0; digits = 0; dots++; }
        else break;
    }
    if (!*p && dots == 3 && digits) { *ip = (v << 8) | part; return 0; }
    bp_pump();                       // let "Looking up..." show: the lookup blocks up to 5 s
    return sys_resolve(host, ip) == 0 ? 0 : -1;
}

int bp_connect(uint32_t ip, int port, int timeout_ms) {
    int fd = sys_socket(SMOL_SOCK_STREAM);
    if (fd < 0) return -1;
    int r = sys_connect_nb(fd, ip, (uint16_t)port);
    if (r < 0) { sys_close(fd); return -1; }
    uint64_t deadline = smol_ticks_ms() + (uint64_t)timeout_ms;
    for (;;) {
        smol_pollfd_t pf = { fd, SMOL_POLLOUT, 0 };
        int n = sys_poll(&pf, 1, SLICE_MS);
        if (n > 0 && (pf.revents & SMOL_POLLOUT)) return fd;
        if (n > 0 && (pf.revents & SMOL_POLLHUP)) { sys_close(fd); return -1; }     // refused / unreachable
        if (bp_pump()) { sys_close(fd); return BP_ABORT; }
        if (smol_ticks_ms() >= deadline) { sys_close(fd); return BP_TIMEOUT; }
    }
}

int bp_send(int fd, const void *buf, size_t n) {
    int64_t r = sys_send(fd, buf, n, SMOL_MSG_DONTWAIT);
    if (r == -11) return BP_AGAIN;
    if (r < 0) return -1;
    if (r == 0) return BP_AGAIN;
    return (int)r;
}

int bp_recv(int fd, void *buf, size_t n) {
    int64_t r = sys_recv(fd, buf, n, SMOL_MSG_DONTWAIT);
    if (r == -11) return BP_AGAIN;
    if (r < 0) return -1;
    return (int)r;
}

int bp_wait(int fd, int for_write, int timeout_ms) {
    uint64_t deadline = smol_ticks_ms() + (uint64_t)timeout_ms;
    for (;;) {
        smol_pollfd_t pf = { fd, (int16_t)(for_write ? SMOL_POLLOUT : SMOL_POLLIN), 0 };
        int n = sys_poll(&pf, 1, SLICE_MS);
        if (n > 0 && (pf.revents & (for_write ? SMOL_POLLOUT : SMOL_POLLIN | SMOL_POLLHUP))) return 1;
        if (n > 0 && (pf.revents & SMOL_POLLHUP)) return 1;     // the next read / write reports it
        if (bp_pump()) return BP_ABORT;
        if (smol_ticks_ms() >= deadline) return 0;
    }
}

void bp_close(int fd) { sys_close(fd); }
void bp_random(void *buf, size_t n) { smol_random(buf, n); }
uint64_t bp_unix_time(void) { return sys_rtc_now(); }
uint64_t bp_ms(void) { return smol_ticks_ms(); }
const char *bp_certs_dir(void) { return "C:/system/certs"; }
// v5.4: "always trust" pins, per user (C:\Users\<name>\.browser)
const char *bp_pins_dir(void) {
    static char dir[96];
    if (!dir[0]) {
        smol_userinfo_t u;
        memset(&u, 0, sizeof(u));
        if (sys_userinfo(0, -1, &u) == 0 && u.name[0]) snprintf(dir, sizeof(dir), "C:/Users/%s/.browser", u.name);
        else return 0;
    }
    return dir;
}
// v5.4: the user's own Downloads folder (C:\Users\<name>\Downloads)
const char *bp_downloads_dir(void) {
    static char dir[96];
    if (!dir[0]) {
        smol_userinfo_t u;
        memset(&u, 0, sizeof(u));
        if (sys_userinfo(0, -1, &u) == 0 && u.name[0]) snprintf(dir, sizeof(dir), "C:/Users/%s/Downloads", u.name);
        else snprintf(dir, sizeof(dir), "C:/Users/Public");
    }
    return dir;
}
