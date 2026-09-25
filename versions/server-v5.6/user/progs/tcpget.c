// tcpget — HTTP GET over a real TCP socket: prints the response.
//   run tcpget 10.0.2.2 8000 /
//   run tcpget example.com 80 /index.html
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <netdb.h>

int main(int argc, char **argv) {
    if (argc < 3) { fprintf(stderr, "usage: tcpget host port [path]\n"); return 2; }
    const char *host = argv[1], *path = argc > 3 ? argv[3] : "/";
    int port = atoi(argv[2]);
    struct hostent *he = gethostbyname(host);
    if (!he) { fprintf(stderr, "tcpget: cannot resolve %s\n", host); return 1; }
    struct sockaddr_in sa; memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET; sa.sin_port = htons((unsigned short)port); sa.sin_addr = *(struct in_addr *)he->h_addr;
    printf("connecting to %s:%d ...\n", inet_ntoa(sa.sin_addr), port);
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) { perror("socket"); return 1; }
    if (connect(fd, (struct sockaddr *)&sa, sizeof(sa)) < 0) { perror("connect"); return 1; }
    char req[512];
    snprintf(req, sizeof(req), "GET %s HTTP/1.0\r\nHost: %s\r\nUser-Agent: SmolOS tcpget\r\nConnection: close\r\n\r\n", path, host);
    if (send(fd, req, strlen(req), 0) < 0) { perror("send"); return 1; }
    char buf[2048]; long total = 0; ssize_t n;
    while ((n = recv(fd, buf, sizeof(buf) - 1, 0)) > 0) {
        buf[n] = 0; total += n;
        if (total <= 4096) fwrite(buf, 1, (size_t)n, stdout);
    }
    if (n < 0) perror("recv");
    close(fd);
    printf("\n[%ld bytes received]\n", total);
    fprintf(stderr, "[tcpget] %ld bytes received from %s:%d%s\n", total, host, port, path);
    return 0;
}
