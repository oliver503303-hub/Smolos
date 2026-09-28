// fetch — download a URL to a file on the SmolOS disk.
//   run fetch http://10.0.2.2:8000/big.bin C:\Documents\big.bin [max=BYTES] [stall=SECONDS]
// The reply goes into NAME.part, which becomes NAME only when all of it came:
// a 2xx answer, as many bytes as it announced, at most max bytes (when
// given). Nothing received for `stall` seconds (60) ends it. On an error
// NAME.part is deleted and NAME is left as it was; of the server's answer
// only its status number is shown (its own words could hold anything).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <unistd.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <netdb.h>
#include "smolos.h"
#include "syscall.h"

static char part[300];
static FILE *out;

static int fail(const char *what, long a, long b) {
    fprintf(stderr, "fetch: ");
    fprintf(stderr, what, a, b);
    fprintf(stderr, "\n");
    if (out) fclose(out);
    unlink(part);
    return 1;
}

// the next bytes of the reply, as soon as they are there; -1 with errno
// ETIMEDOUT after `stall` ms without any (a blocking recv waits for good)
static ssize_t get(int fd, char *buf, size_t n, unsigned long stall) {
    unsigned long t0 = smol_ticks_ms();
    for (;;) {
        ssize_t r = recv(fd, buf, n, MSG_DONTWAIT);
        if (r >= 0 || errno != EAGAIN) return r;
        unsigned long gone = smol_ticks_ms() - t0;
        if (gone >= stall) { errno = ETIMEDOUT; return -1; }
        smol_pollfd_t pf = { fd, SMOL_POLLIN, 0 };
        sys_poll(&pf, 1, (int64_t)(stall - gone < 1000 ? stall - gone : 1000));
    }
}

// "Content-Length: N" of the head (any case), or -1
static long long clength(const char *head) {
    static const char k[] = "\ncontent-length:";
    for (const char *p = head; *p; p++) {
        int i = 0;
        while (k[i] && (p[i] | (p[i] >= 'A' && p[i] <= 'Z' ? 32 : 0)) == k[i]) i++;
        if (!k[i]) { p += i; while (*p == ' ') p++; return *p >= '0' && *p <= '9' ? strtoll(p, 0, 10) : -1; }
    }
    return -1;
}

int main(int argc, char **argv) {
    if (argc < 3) { fprintf(stderr, "usage: fetch URL FILE [max=BYTES] [stall=SECONDS]\n"); return 2; }
    const char *url = argv[1], *dest = argv[2];
    long long max = -1;
    unsigned long stall = 60000;
    for (int i = 3; i < argc; i++) {
        if (!strncmp(argv[i], "max=", 4)) max = strtoll(argv[i] + 4, 0, 10);
        else if (!strncmp(argv[i], "stall=", 6)) stall = strtoul(argv[i] + 6, 0, 10) * 1000;
        else { fprintf(stderr, "fetch: unknown option %s\n", argv[i]); return 2; }
    }
    if (!stall) stall = 1000;
    if (strncmp(url, "http://", 7)) { fprintf(stderr, "fetch: only http:// URLs\n"); return 2; }
    if (snprintf(part, sizeof(part), "%s.part", dest) >= (int)sizeof(part)) { fprintf(stderr, "fetch: name too long\n"); return 2; }
    char host[128]; int port = 80; const char *path;
    const char *p = url + 7; int n = 0;
    while (*p && *p != '/' && *p != ':' && n < 127) host[n++] = *p++;
    host[n] = 0;
    if (*p == ':') { port = atoi(p + 1); while (*p && *p != '/') p++; }
    path = *p ? p : "/";
    // a download of the same file that still runs keeps NAME.part open
    // (a delete is refused then): two at once would mix their bytes
    if (unlink(part) < 0 && errno == EBUSY) { fprintf(stderr, "fetch: %s is being downloaded already\n", dest); return 1; }
    struct hostent *he = gethostbyname(host);
    if (!he) { fprintf(stderr, "fetch: cannot resolve %s\n", host); return 1; }
    struct sockaddr_in sa; memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET; sa.sin_port = htons((unsigned short)port); sa.sin_addr = *(struct in_addr *)he->h_addr;
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0 || connect(fd, (struct sockaddr *)&sa, sizeof(sa)) < 0) { perror("connect"); return 1; }
    char req[512];
    snprintf(req, sizeof(req), "GET %s HTTP/1.0\r\nHost: %s\r\nConnection: close\r\n\r\n", path, host);
    send(fd, req, strlen(req), 0);
    out = fopen(part, "wb");
    if (!out) { perror(part); close(fd); return 1; }
    static char buf[8192]; static char head[4096]; int hn = 0, in_body = 0; long long body = 0, clen = -1; ssize_t r;
    unsigned long t0 = smol_ticks_ms();
    while ((r = get(fd, buf, sizeof(buf), stall)) > 0) {
        char *data = buf; size_t len = (size_t)r;
        if (!in_body) {
            size_t before = (size_t)hn;                     // bytes of head from earlier chunks
            size_t take = len; if (before + take > sizeof(head) - 1) take = sizeof(head) - 1 - before;
            memcpy(head + hn, buf, take); hn += (int)take; head[hn] = 0;
            char *sep = strstr(head, "\r\n\r\n");
            if (!sep) {
                if (hn == (int)sizeof(head) - 1) { close(fd); return fail("the header is over 4 KB", 0, 0); }
                continue;
            }
            // v5.6: the body starts hlen - before bytes into this chunk. It
            // was counted from the chunk's end, wrong when the chunk was
            // longer than the head buffer took: the first KBs of the file
            // were lost when a first read returned more than 4 KB.
            size_t hlen = (size_t)(sep + 4 - head);
            data = buf + (hlen - before); len = (size_t)r - (hlen - before);
            in_body = 1;
            char *sp = strchr(head, ' ');                   // "HTTP/1.x NNN ...": NNN, on the first line
            int status = !strncmp(head, "HTTP/", 5) && sp && sp < strchr(head, '\r') ? atoi(sp + 1) : 0;
            if (status < 200 || status > 299) { close(fd); return status ? fail("the server answered %ld", status, 0) : fail("that is not an HTTP answer", 0, 0); }
            clen = clength(head);
            if (max >= 0 && clen > max) { close(fd); return fail("more than max=%ld bytes", (long)max, 0); }
            printf("HTTP %d\n", status);
        }
        if (max >= 0 && body + (long long)len > max) { close(fd); return fail("more than max=%ld bytes", (long)max, 0); }
        if (len && fwrite(data, 1, len, out) != len) { close(fd); return fail("cannot write the file (C: full?)", 0, 0); }
        body += (long long)len;
        if (body % (64 * 1024) < (long long)len) { printf("\r%ld KB", (long)(body / 1024)); fflush(stdout); }
    }
    int e = errno;
    close(fd);
    if (r < 0) return e == ETIMEDOUT ? fail("nothing for %ld s: stopped", (long)(stall / 1000), 0) : fail("connection error %ld", e, 0);
    if (!in_body) return fail("no complete header", 0, 0);
    if (clen >= 0 && body != clen) return fail("the reply was cut short: %ld of %ld bytes", (long)body, (long)clen);
    int bad = fclose(out) != 0;
    out = 0;
    if (bad) return fail("cannot write the file (C: full?)", 0, 0);
    // (a file of that name goes first: rename does not replace one)
    if ((unlink(dest) < 0 && errno != ENOENT) || rename(part, dest) < 0) return fail("cannot replace the file (in use?)", 0, 0);
    unsigned long ms = smol_ticks_ms() - t0; if (!ms) ms = 1;
    printf("\rsaved %ld bytes to %s in %lu ms (%lu KB/s)\n", (long)body, dest, ms, (unsigned long)(body / ms));
    fprintf(stderr, "[fetch] saved %ld bytes to %s in %lu ms (%lu KB/s)\n", (long)body, dest, ms, (unsigned long)(body / ms));
    return 0;
}
