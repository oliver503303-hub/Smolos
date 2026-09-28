// netbench — a network load to measure with (v5.6, tools/bench_srv.py):
// it listens on PORT, serves one connection and ends.
//   run netbench sink PORT [MiB]     reads MiB (default 16), or until the
//                                    other side closes, then answers with
//                                    one line: "sink N bytes in T ms, B bad"
//   run netbench source PORT [MiB]   sends MiB, then closes
//   run netbench echo PORT           sends back what arrives, until the
//                                    other side closes
// The bytes are a pattern (byte i of the stream is i % 251), so both
// sides can check every one: sink counts the wrong ones it received.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include "smolos.h"

static unsigned char buf[16384];

static int usage(void) {
    fprintf(stderr, "usage: netbench sink|source|echo PORT [MiB]\n");
    return 2;
}

// listen on port, take one connection, stop listening
static int serve(int port) {
    int ls = socket(AF_INET, SOCK_STREAM, 0);
    if (ls < 0) { perror("netbench: socket"); return -1; }
    struct sockaddr_in sa; memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET; sa.sin_port = htons((unsigned short)port);
    if (bind(ls, (struct sockaddr *)&sa, sizeof(sa)) < 0 || listen(ls, 1) < 0) {
        perror("netbench: listen");
        close(ls);
        return -1;
    }
    printf("netbench: listening on port %d\n", port);
    int fd = accept(ls, 0, 0);
    close(ls);
    if (fd < 0) perror("netbench: accept");
    return fd;
}

// reads up to `want` bytes (or until the other side closes), checking
// the pattern; the number of wrong bytes in *bad
static long sink(int fd, long want, long *bad) {
    long total = 0;
    while (total < want) {
        long n = recv(fd, buf, sizeof(buf), 0);
        if (n <= 0) break;
        for (long i = 0; i < n; i++) if (buf[i] != (unsigned char)((total + i) % 251)) (*bad)++;
        total += n;
    }
    return total;
}

static long source(int fd, long want) {
    long total = 0;
    while (total < want) {
        long k = want - total < (long)sizeof(buf) ? want - total : (long)sizeof(buf);
        for (long i = 0; i < k; i++) buf[i] = (unsigned char)((total + i) % 251);
        long n = send(fd, buf, (size_t)k, 0);
        if (n <= 0) break;
        total += n;
        if (n < k) break;                       // (a blocking send takes it all, or fails)
    }
    return total;
}

static long echo(int fd) {
    long total = 0;
    for (;;) {
        long n = recv(fd, buf, sizeof(buf), 0);
        if (n <= 0) break;
        long off = 0;
        while (off < n) {
            long m = send(fd, buf + off, (size_t)(n - off), 0);
            if (m <= 0) break;
            off += m;
        }
        total += off;
        if (off < n) break;
    }
    return total;
}

int main(int argc, char **argv) {
    if (argc < 3) return usage();
    const char *mode = argv[1];
    int port = atoi(argv[2]);
    long mib = argc > 3 ? atol(argv[3]) : 16;
    if (port <= 0 || port > 65535 || mib < 1 || mib > 4096) return usage();
    if (strcmp(mode, "sink") && strcmp(mode, "source") && strcmp(mode, "echo")) return usage();
    int fd = serve(port);
    if (fd < 0) return 1;
    long bad = 0, total;
    unsigned long t0 = smol_ticks_ms();
    if (!strcmp(mode, "sink")) {
        total = sink(fd, mib << 20, &bad);
        char line[96];
        int k = snprintf(line, sizeof(line), "sink %ld bytes in %lu ms, %ld bad\n", total, smol_ticks_ms() - t0, bad);
        send(fd, line, (size_t)k, 0);
    } else if (!strcmp(mode, "source")) {
        total = source(fd, mib << 20);
    } else {
        total = echo(fd);
    }
    unsigned long ms = smol_ticks_ms() - t0;
    close(fd);
    printf("netbench %s: %ld bytes in %lu ms (%lu KB/s)%s\n", mode, total, ms,
           ms ? (unsigned long)total / ms : 0UL, bad ? ", some bytes WRONG" : "");
    return bad ? 1 : 0;
}
