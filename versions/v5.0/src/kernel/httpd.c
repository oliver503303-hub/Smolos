// SmolOS — HTTP server (v5.0, roadmap item 5). Off by default; switched
// on in Control Panel > Network Services. Serves files under C:\www on
// port 80: GET and HEAD, HTTP/1.0 semantics (one request per
// connection), index.html for folders, content types by extension,
// a 404 page. Runs as one kernel task that handles requests in turn;
// concurrent clients wait in the listen backlog.

#include "kernel.h"
#include "vfs.h"
#include "tcp.h"
#include "net.h"

#define WWW_ROOT "/www"
#define HTTPD_PORT 80

static int  g_enabled, g_running, g_lid = -1;
static uint32_t g_requests, g_errors;
static char g_last[96];

// the kernel string set has no strstr/strcat
static const char *k_strstr(const char *h, const char *n) {
    size_t l = strlen(n);
    for (; *h; h++) if (!strncmp(h, n, l)) return h;
    return 0;
}
static void k_strcat(char *d, const char *s) { strcpy(d + strlen(d), s); }

static const char *ctype(const char *path) {
    const char *dot = 0;
    for (const char *p = path; *p; p++) if (*p == '.') dot = p; else if (*p == '/') dot = 0;
    if (!dot) return "application/octet-stream";
    static const struct { const char *ext, *type; } t[] = {
        {".html", "text/html; charset=utf-8"}, {".htm", "text/html; charset=utf-8"}, {".txt", "text/plain; charset=utf-8"},
        {".css", "text/css"}, {".js", "text/javascript"}, {".json", "application/json"}, {".png", "image/png"},
        {".jpg", "image/jpeg"}, {".jpeg", "image/jpeg"}, {".gif", "image/gif"}, {".ico", "image/x-icon"},
        {".svg", "image/svg+xml"}, {".pdf", "application/pdf"}, {".xml", "text/xml"}, {".cfg", "text/plain"}, {".c", "text/plain"}, {".h", "text/plain"},
    };
    for (unsigned i = 0; i < sizeof(t) / sizeof(t[0]); i++) {
        const char *a = dot, *b = t[i].ext; int eq = 1;
        for (; *a && *b; a++, b++) { int x = *a, y = *b; if (x >= 'A' && x <= 'Z') x += 32; if (x != y) { eq = 0; break; } }
        if (eq && !*a && !*b) return t[i].type;
    }
    return "application/octet-stream";
}

static int send_all(int cid, const char *s, uint32_t n) {
    uint32_t done = 0;
    while (done < n) {
        int r = tcp_send(cid, s + done, n - done, 1);
        if (r <= 0) return -1;
        done += (uint32_t)r;
    }
    return 0;
}

static void url_decode(char *s) {
    char *o = s;
    for (char *p = s; *p; p++) {
        if (*p == '%' && p[1] && p[2]) {
            int hi = p[1], lo = p[2];
            hi = hi >= 'a' ? hi - 'a' + 10 : hi >= 'A' ? hi - 'A' + 10 : hi - '0';
            lo = lo >= 'a' ? lo - 'a' + 10 : lo >= 'A' ? lo - 'A' + 10 : lo - '0';
            if (hi >= 0 && hi < 16 && lo >= 0 && lo < 16) { *o++ = (char)(hi * 16 + lo); p += 2; continue; }
        }
        *o++ = *p;
    }
    *o = 0;
}

static void serve(int cid) {
    static char req[2048];
    uint32_t n = 0;
    uint64_t deadline = pit_ticks() + 500;                // 5 s for the request head
    for (;;) {
        int r = tcp_recv(cid, req + n, sizeof(req) - 1 - n, 0);
        if (r > 0) { n += (uint32_t)r; req[n] = 0; if (k_strstr(req, "\r\n\r\n") || k_strstr(req, "\n\n")) break; if (n >= sizeof(req) - 1) break; continue; }
        if (r == 0) break;                                // peer closed
        if (r != -TCP_EAGAIN) return;
        if (pit_ticks() > deadline) return;
        task_sleep_ms(10);
    }
    req[n] = 0;
    // request line
    char method[8] = "", path[512] = "";
    int i = 0, k = 0;
    while (req[i] && req[i] != ' ' && k < 7) method[k++] = req[i++];
    method[k] = 0;
    while (req[i] == ' ') i++;
    k = 0;
    while (req[i] && req[i] != ' ' && req[i] != '\r' && req[i] != '\n' && req[i] != '?' && k < 511) path[k++] = req[i++];
    path[k] = 0;
    url_decode(path);
    int head = !strcmp(method, "HEAD");
    if (!head && strcmp(method, "GET")) {
        const char *m = "HTTP/1.0 405 Method Not Allowed\r\nServer: SmolOS\r\nContent-Type: text/plain\r\nContent-Length: 19\r\nConnection: close\r\n\r\nmethod not allowed\n";
        send_all(cid, m, (uint32_t)strlen(m)); g_errors++;
        return;
    }
    if (path[0] != '/') { strcpy(path, "/"); }
    char canon[VFS_PATH_MAX];
    int bad = vfs_normalize(WWW_ROOT, path + 1, canon, sizeof(canon)) < 0;   // ".." collapses inside normalize
    if (!bad && strncmp(canon, WWW_ROOT "/", strlen(WWW_ROOT) + 1) && strcmp(canon, WWW_ROOT)) bad = 1;
    vfs_stat_t st;
    if (!bad && vfs_stat(canon, &st) == 0 && st.is_dir) {
        uint32_t l = (uint32_t)strlen(canon);
        if (l + 12 < sizeof(canon)) { if (canon[l - 1] != '/') k_strcat(canon, "/"); k_strcat(canon, "index.html"); }
    }
    int h = bad ? -1 : vfs_open(canon, VFS_O_RDONLY);
    g_requests++;
    ksnprintf(g_last, sizeof(g_last), "%s %s", method, path);
    if (h < 0 || vfs_fstat(h, &st) < 0 || st.is_dir) {
        if (h >= 0) vfs_close(h);
        static const char body[] = "<html><body style=\"font-family:sans-serif\"><h1>404 Not Found</h1><p>SmolOS could not find that file under C:\\www.</p></body></html>\n";
        char hdr[200];
        int hl = ksnprintf(hdr, sizeof(hdr), "HTTP/1.0 404 Not Found\r\nServer: SmolOS\r\nContent-Type: text/html; charset=utf-8\r\nContent-Length: %u\r\nConnection: close\r\n\r\n", (unsigned)(sizeof(body) - 1));
        send_all(cid, hdr, (uint32_t)hl);
        if (!head) send_all(cid, body, sizeof(body) - 1);
        g_errors++;
        kprintf("[httpd] %s %s -> 404\n", method, path);
        return;
    }
    char hdr[256];
    int hl = ksnprintf(hdr, sizeof(hdr), "HTTP/1.0 200 OK\r\nServer: SmolOS\r\nContent-Type: %s\r\nContent-Length: %lu\r\nConnection: close\r\n\r\n",
                       ctype(canon), (unsigned long)st.size);
    if (send_all(cid, hdr, (uint32_t)hl) == 0 && !head) {
        static uint8_t buf[8192];
        for (;;) {
            int64_t r = vfs_read(h, buf, sizeof(buf));
            if (r <= 0) break;
            if (send_all(cid, (const char *)buf, (uint32_t)r) < 0) break;
        }
    }
    vfs_close(h);
    kprintf("[httpd] %s %s -> 200 (%lu B)\n", method, path, (unsigned long)st.size);
}

static void httpd_task(void *arg) {
    (void)arg;
    g_running = 1;
    kprintf("[httpd] listening on port %d, root C:\\www\n", HTTPD_PORT);
    for (;;) {
        int cid = tcp_accept(g_lid, 1);
        if (cid < 0) {
            if (cid == -TCP_EAGAIN) { task_sleep_ms(10); continue; }
            break;                                    // listener closed: service stopped
        }
        serve(cid);
        tcp_close(cid);
    }
    kprintf("[httpd] stopped\n");
    g_running = 0;
    task_exit();
}

void httpd_set_enabled(int on) {
    if (on && !g_enabled) {
        int lid = tcp_listen(HTTPD_PORT, 8);
        if (lid < 0) { kprintf("[httpd] cannot listen on %d (%d)\n", HTTPD_PORT, lid); return; }
        g_lid = lid; g_enabled = 1;
        if (!task_spawn_kernel("httpd", httpd_task, 0)) { tcp_listen_close(lid); g_lid = -1; g_enabled = 0; }
    } else if (!on && g_enabled) {
        g_enabled = 0;
        int lid = g_lid; g_lid = -1;
        tcp_listen_close(lid);                        // wakes the task out of accept
    }
}

const char *httpd_status(void) {
    static char s[128];
    if (!g_enabled) ksnprintf(s, sizeof(s), "off (would serve C:\\www on port %d)", HTTPD_PORT);
    else ksnprintf(s, sizeof(s), "on: port %d, %u requests, %u errors%s%s", HTTPD_PORT, g_requests, g_errors, g_last[0] ? ", last " : "", g_last);
    return s;
}
int httpd_running(void) { return g_running; }
