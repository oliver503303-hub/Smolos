// fetch — download a URL to a file on the SmolOS disk.
//   run fetch http://10.0.2.2:8000/big.bin C:\Documents\big.bin
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <netdb.h>
#include "smolos.h"

int main(int argc, char **argv) {
    if (argc < 3) { fprintf(stderr, "usage: fetch http://host[:port]/path outfile\n"); return 2; }
    const char *url = argv[1];
    if (strncmp(url, "http://", 7)) { fprintf(stderr, "fetch: only http:// URLs\n"); return 2; }
    char host[128]; int port = 80; const char *path;
    const char *p = url + 7; int n = 0;
    while (*p && *p != '/' && *p != ':' && n < 127) host[n++] = *p++;
    host[n] = 0;
    if (*p == ':') { port = atoi(p + 1); while (*p && *p != '/') p++; }
    path = *p ? p : "/";
    struct hostent *he = gethostbyname(host);
    if (!he) { fprintf(stderr, "fetch: cannot resolve %s\n", host); return 1; }
    struct sockaddr_in sa; memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET; sa.sin_port = htons((unsigned short)port); sa.sin_addr = *(struct in_addr *)he->h_addr;
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0 || connect(fd, (struct sockaddr *)&sa, sizeof(sa)) < 0) { perror("connect"); return 1; }
    char req[512];
    snprintf(req, sizeof(req), "GET %s HTTP/1.0\r\nHost: %s\r\nConnection: close\r\n\r\n", path, host);
    send(fd, req, strlen(req), 0);
    FILE *out = fopen(argv[2], "wb");
    if (!out) { perror(argv[2]); return 1; }
    static char buf[8192]; static char head[4096]; int hn = 0, in_body = 0; long body = 0; ssize_t r;
    unsigned long t0 = smol_ticks_ms();
    while ((r = recv(fd, buf, sizeof(buf), 0)) > 0) {
        char *data = buf; size_t len = (size_t)r;
        if (!in_body) {
            size_t take = len; if (hn + take > sizeof(head) - 1) take = sizeof(head) - 1 - (size_t)hn;
            memcpy(head + hn, buf, take); hn += (int)take; head[hn] = 0;
            char *sep = strstr(head, "\r\n\r\n");
            if (!sep) continue;
            size_t hlen = (size_t)(sep + 4 - head);
            size_t consumed_before = (size_t)hn - len;      // bytes of head from earlier chunks
            data = buf + (hlen - consumed_before); len = (size_t)r - (hlen - consumed_before);
            in_body = 1;
            char *eol = strchr(head, '\r'); if (eol) *eol = 0;
            printf("%s\n", head);
        }
        if (len) { fwrite(data, 1, len, out); body += (long)len; }
        if (body % (64 * 1024) < (long)len) { printf("\r%ld KB", body / 1024); fflush(stdout); }
    }
    fclose(out); close(fd);
    unsigned long ms = smol_ticks_ms() - t0; if (!ms) ms = 1;
    printf("\rsaved %ld bytes to %s in %lu ms (%lu KB/s)\n", body, argv[2], ms, (unsigned long)(body / ms));
    fprintf(stderr, "[fetch] saved %ld bytes to %s in %lu ms (%lu KB/s)\n", body, argv[2], ms, (unsigned long)(body / ms));
    return r < 0 ? 1 : 0;
}
