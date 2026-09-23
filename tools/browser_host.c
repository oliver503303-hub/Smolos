// SmolOS Web Browser — the platform layer (bplat functions of
// user/browser/browser.h) on Linux, for tools/test_browser.sh: the
// browser's network, TLS, HTML and layout code runs here under
// AddressSanitizer / UBSan against real servers and fuzzed input.
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <poll.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/random.h>
#include <sys/socket.h>
#include "../user/browser/browser.h"

int host_verbose;

int bp_resolve(const char *host, uint32_t *ip) {
    struct addrinfo hints, *res = 0;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    if (getaddrinfo(host, 0, &hints, &res) != 0 || !res) return -1;
    *ip = ntohl(((struct sockaddr_in *)res->ai_addr)->sin_addr.s_addr);
    freeaddrinfo(res);
    return 0;
}
int bp_connect(uint32_t ip, int port, int timeout_ms) {
    int fd = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK, 0);
    if (fd < 0) return -1;
    struct sockaddr_in a;
    memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET; a.sin_port = htons((uint16_t)port); a.sin_addr.s_addr = htonl(ip);
    if (connect(fd, (struct sockaddr *)&a, sizeof(a)) < 0 && errno != EINPROGRESS) { close(fd); return -1; }
    struct pollfd p = { fd, POLLOUT, 0 };
    int r = poll(&p, 1, timeout_ms);
    if (r <= 0) { close(fd); return r == 0 ? BP_TIMEOUT : -1; }
    int err = 0; socklen_t el = sizeof(err);
    getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &el);
    if (err) { close(fd); return -1; }
    return fd;
}
int bp_send(int fd, const void *buf, size_t n) {
    ssize_t r = send(fd, buf, n, MSG_DONTWAIT | MSG_NOSIGNAL);
    if (r < 0) return (errno == EAGAIN || errno == EWOULDBLOCK) ? BP_AGAIN : -1;
    return (int)r;
}
int bp_recv(int fd, void *buf, size_t n) {
    ssize_t r = recv(fd, buf, n, MSG_DONTWAIT);
    if (r < 0) return (errno == EAGAIN || errno == EWOULDBLOCK) ? BP_AGAIN : -1;
    return (int)r;
}
int bp_wait(int fd, int for_write, int timeout_ms) {
    struct pollfd p = { fd, (short)(for_write ? POLLOUT : POLLIN), 0 };
    int r = poll(&p, 1, timeout_ms);
    return r > 0 ? 1 : 0;
}
void bp_close(int fd) { close(fd); }
void bp_random(void *buf, size_t n) {
    if (getrandom(buf, n, 0) != (ssize_t)n) abort();
}
uint64_t bp_unix_time(void) { const char *t = getenv("BROWSER_TIME"); return t ? strtoull(t, 0, 10) : (uint64_t)time(0); }
uint64_t bp_ms(void) { struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); return (uint64_t)ts.tv_sec * 1000 + (uint64_t)ts.tv_nsec / 1000000; }
int bp_pump(void) { return 0; }
void bp_status(const char *fmt, ...) {
    if (!host_verbose) return;
    va_list ap; va_start(ap, fmt);
    fprintf(stderr, "[status] "); vfprintf(stderr, fmt, ap); fprintf(stderr, "\n");
    va_end(ap);
}
const char *bp_certs_dir(void) { const char *d = getenv("BROWSER_CERTS"); return d ? d : "/nonexistent-certs"; }
const char *bp_downloads_dir(void) { const char *d = getenv("BROWSER_DOWNLOADS"); return d ? d : "/tmp/browser-downloads"; }
const char *bp_pins_dir(void) { return getenv("BROWSER_PINS"); }
