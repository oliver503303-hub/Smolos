// SmolOS — web hosting (v5.0 server, v5.1 settings). Off by default;
// switched on in Control Panel > Web Hosting (or Network Services).
//
// Serves the files under C:\www: GET and HEAD, HTTP/1.0 semantics (one
// request per connection), a home page for folders, content types by
// extension, a 404 page. Everything is set in C:\www\site.cfg, which is
// read each time the server starts:
//
//   name=My SmolOS site     shown on the built-in 404 page / listings
//   port=80                 TCP port
//   home=index.html         file sent for "/" and for any folder
//   not_found=404.html      page sent for missing files ("" = built-in)
//   listing=0               1 = list folders without a home page
//   log=1                   1 = append requests to C:\system\web.log
//   https_port=443          v5.2: port of the secure web server (httpsd)
//
// C:\www\README.txt explains this to the user; web_ensure_files()
// creates the folder, the README, a starter site.cfg and 404.html when
// they are missing. site.cfg itself is never served.
//
// One kernel task handles requests in turn; concurrent clients wait in
// the listen backlog. The request head has a 5 s deadline.

#include "kernel.h"
#include "vfs.h"
#include "tcp.h"
#include "net.h"
#include "httpd.h"

static int      g_enabled, g_running, g_lid = -1;
static uint16_t g_port;                   // port we listen on (0 = off)
static uint32_t g_requests, g_errors;
static char     g_last[96];
static char     g_error[96];              // why the last start failed
static site_cfg_t g_cfg;                  // settings in force

// the kernel string set has no strstr/strcat
static const char *k_strstr(const char *h, const char *n) {
    size_t l = strlen(n);
    for (; *h; h++) if (!strncmp(h, n, l)) return h;
    return 0;
}
static void k_strcat(char *d, const char *s) { strcpy(d + strlen(d), s); }
static int k_casecmp(const char *a, const char *b) {
    for (; *a && *b; a++, b++) {
        int x = *a, y = *b;
        if (x >= 'A' && x <= 'Z') x += 32;
        if (y >= 'A' && y <= 'Z') y += 32;
        if (x != y) return x - y;
    }
    return (unsigned char)*a - (unsigned char)*b;
}

// ---------------------------------------------------------------- settings
void web_defaults(site_cfg_t *c) {
    memset(c, 0, sizeof(*c));
    strcpy(c->name, "My SmolOS site");
    c->port = 80;
    strcpy(c->home, "index.html");
    strcpy(c->not_found, "404.html");
    c->listing = 0;
    c->log = 1;
    c->https_port = 443;
}

static void trim(char *s) {
    int n = (int)strlen(s);
    while (n > 0 && (s[n - 1] == ' ' || s[n - 1] == '\t' || s[n - 1] == '\r')) s[--n] = 0;
    int i = 0;
    while (s[i] == ' ' || s[i] == '\t') i++;
    if (i) memmove(s, s + i, (size_t)(n - i + 1));
}

static void copy_val(char *dst, int cap, const char *v) {
    int n = 0;
    while (v[n] && n < cap - 1) { dst[n] = v[n]; n++; }
    dst[n] = 0;
}

void web_load_config(site_cfg_t *c) {
    web_defaults(c);
    static char buf[4096];
    int64_t n = vfs_read_file(WEB_CFG_PATH, buf, sizeof(buf) - 1);
    if (n <= 0) return;
    buf[n] = 0;
    char *line = buf;
    while (line && *line) {
        char *nl = line; while (*nl && *nl != '\n') nl++;
        char *next = *nl ? nl + 1 : 0;
        *nl = 0;
        trim(line);
        char *eq = strchr(line, '=');
        if (line[0] != '#' && eq) {
            *eq = 0;
            char *k = line, *v = eq + 1;
            trim(k); trim(v);
            if (!k_casecmp(k, "name")) copy_val(c->name, sizeof(c->name), v);
            else if (!k_casecmp(k, "port")) {
                uint32_t p = 0; int ok = *v != 0;
                for (const char *q = v; *q; q++) { if (*q < '0' || *q > '9') { ok = 0; break; } p = p * 10 + (uint32_t)(*q - '0'); if (p > 65535) { ok = 0; break; } }
                if (ok && p) c->port = (uint16_t)p;
            }
            else if (!k_casecmp(k, "home")) { if (*v) copy_val(c->home, sizeof(c->home), v); }
            else if (!k_casecmp(k, "not_found")) copy_val(c->not_found, sizeof(c->not_found), v);
            else if (!k_casecmp(k, "listing")) c->listing = v[0] == '1' || !k_casecmp(v, "yes") || !k_casecmp(v, "on");
            else if (!k_casecmp(k, "log")) c->log = v[0] == '1' || !k_casecmp(v, "yes") || !k_casecmp(v, "on");
            else if (!k_casecmp(k, "https_port")) {
                uint32_t p = 0; int ok = *v != 0;
                for (const char *q = v; *q; q++) { if (*q < '0' || *q > '9') { ok = 0; break; } p = p * 10 + (uint32_t)(*q - '0'); if (p > 65535) { ok = 0; break; } }
                if (ok && p) c->https_port = (uint16_t)p;
            }
        }
        line = next;
    }
}

static int name_ok(const char *s) {
    if (!*s) return 1;
    for (const char *p = s; *p; p++) if (*p == '/' || *p == '\\' || *p == ':' || (unsigned char)*p < 0x20) return 0;
    return strcmp(s, ".") && strcmp(s, "..");
}

int web_config_error(const site_cfg_t *c, char *msg, int cap) {
    if (c->port == 0) { ksnprintf(msg, cap, "The port must be a number from 1 to 65535."); return -1; }
    if (c->https_port == 0) { ksnprintf(msg, cap, "The HTTPS port must be a number from 1 to 65535."); return -1; }
    if (c->https_port == c->port) { ksnprintf(msg, cap, "The web server and the secure web server need different ports."); return -1; }
    if (!c->home[0] || !name_ok(c->home)) { ksnprintf(msg, cap, "The home page must be a file name such as index.html (no folders)."); return -1; }
    if (!name_ok(c->not_found)) { ksnprintf(msg, cap, "The not-found page must be a file name such as 404.html, or empty."); return -1; }
    for (const char *p = c->name; *p; p++) if ((unsigned char)*p < 0x20 || *p == '<' || *p == '>') { ksnprintf(msg, cap, "The site name cannot contain < > or control characters."); return -1; }
    if (msg && cap) msg[0] = 0;
    return 0;
}

int web_save_config(const site_cfg_t *c) {
    static char buf[2048];
    int n = ksnprintf(buf, sizeof(buf),
        "# SmolOS web hosting settings (C:\\www\\site.cfg)\n"
        "# Change a value, save, then press Apply in Control Panel > Web Hosting\n"
        "# (or turn the web server off and on). Lines starting with # are comments.\n"
        "# This file is never sent to visitors.\n"
        "\n"
        "# Name shown on the built-in error page and on folder listings\n"
        "name=%s\n"
        "\n"
        "# TCP port to listen on. 80 is the normal web port; with another port\n"
        "# visitors type it after the address, e.g. http://192.168.1.50:8080/\n"
        "port=%u\n"
        "\n"
        "# File sent for \"/\" and for every folder\n"
        "home=%s\n"
        "\n"
        "# Page sent when a file does not exist (empty = built-in page)\n"
        "not_found=%s\n"
        "\n"
        "# 1 = show a list of the files in folders that have no home page\n"
        "listing=%d\n"
        "\n"
        "# 1 = write every request to C:\\system\\web.log\n"
        "log=%d\n"
        "\n"
        "# Port of the secure web server (HTTPS; Control Panel > Web Hosting >\n"
        "# \"Also serve it securely\"). 443 is the normal secure web port.\n"
        "https_port=%u\n",
        c->name, (unsigned)c->port, c->home, c->not_found, c->listing ? 1 : 0, c->log ? 1 : 0, (unsigned)c->https_port);
    return vfs_write_file(WEB_CFG_PATH, buf, (uint64_t)n) < 0 ? -1 : 0;
}

static const char README_TXT[] =
    "SmolOS web hosting\n"
    "==================\n"
    "\n"
    "This folder, C:\\www, is your web site. To publish it you need:\n"
    "\n"
    "  1. index.html  - the home page. Every other file you put in this\n"
    "                   folder (more pages, pictures, style sheets,\n"
    "                   sub-folders) is published too.\n"
    "  2. site.cfg    - the settings: port, home page, not-found page,\n"
    "                   folder listings and the request log. Open it\n"
    "                   with Notepad; every setting is explained inside.\n"
    "  3. 404.html    - optional: the page visitors see for a missing file.\n"
    "\n"
    "Then switch it on:\n"
    "\n"
    "  Control Panel > Web Hosting > tick \"Host this web site\" > Apply\n"
    "\n"
    "The Web Hosting page shows the address to type in a browser on another\n"
    "computer on your network, for example http://192.168.1.50/ . The same\n"
    "page edits site.cfg for you, shows how many requests were served, and\n"
    "has buttons to open this folder and the request log.\n"
    "\n"
    "Good to know\n"
    "------------\n"
    "  * The web server is OFF until you switch it on.\n"
    "  * Only files inside C:\\www can be reached. site.cfg is never sent.\n"
    "  * After editing site.cfg by hand, press Apply (or switch the server\n"
    "    off and on) so it is read again. Pages you edit are live at once.\n"
    "  * File names are not case sensitive: Index.HTML is index.html.\n"
    "  * Requests are logged to C:\\system\\web.log when log=1.\n"
    "  * From the Terminal: services http on | services http off\n"
    "\n"
    "Secure web site (HTTPS)\n"
    "-----------------------\n"
    "  * Web Hosting > \"Also serve it securely\" publishes the same files over\n"
    "    https:// (port https_port= in site.cfg, normally 443), TLS 1.2.\n"
    "  * The first time, this computer makes its own certificate. Browsers\n"
    "    warn once because nobody vouches for it: compare the SHA-256\n"
    "    fingerprint they show with the one on the Web Hosting page, then\n"
    "    accept it (the SmolOS browser can remember it for good).\n"
    "  * To use a certificate from a certificate authority instead, put it\n"
    "    (with its chain) into C:\\system\\https\\cert.pem and its key into\n"
    "    C:\\system\\https\\key.pem, then switch HTTPS off and on.\n"
    "  * From the Terminal: services https on | services https off\n";

static const char INDEX_HTML[] =
    "<!DOCTYPE html>\n<html>\n<head><meta charset=\"utf-8\"><title>SmolOS</title></head>\n"
    "<body style=\"font-family: sans-serif; margin: 2em; background: #f4f6fb\">\n"
    "<h1>SmolOS web server</h1>\n"
    "<p>This page is <code>C:\\www\\index.html</code> on the SmolOS disk. Edit it, then reload.</p>\n"
    "<p>Settings are in <code>C:\\www\\site.cfg</code> and in Control Panel &rarr; Web Hosting.</p>\n"
    "</body>\n</html>\n";

static const char NOTFOUND_HTML[] =
    "<!DOCTYPE html>\n<html>\n<head><meta charset=\"utf-8\"><title>Not found</title></head>\n"
    "<body style=\"font-family: sans-serif; margin: 2em\">\n"
    "<h1>Page not found</h1>\n"
    "<p>There is no such page on this site. <a href=\"/\">Go to the home page</a>.</p>\n"
    "<p style=\"color:#888\">(This is C:\\www\\404.html. Edit it to change this message.)</p>\n"
    "</body>\n</html>\n";

void web_ensure_files(void) {
    vfs_stat_t st;
    uint32_t old = cred_enter_system();      // v5.4: the defaults are made by the kernel, for anyone
    if (vfs_stat(WEB_ROOT, &st) < 0) vfs_mkdir_p(WEB_ROOT);
    if (vfs_stat("/www/README.txt", &st) < 0) vfs_write_file("/www/README.txt", README_TXT, sizeof(README_TXT) - 1);
    if (vfs_stat(WEB_CFG_PATH, &st) < 0) { site_cfg_t c; web_defaults(&c); web_save_config(&c); }
    if (vfs_stat("/www/index.html", &st) < 0) vfs_write_file("/www/index.html", INDEX_HTML, sizeof(INDEX_HTML) - 1);
    if (vfs_stat("/www/404.html", &st) < 0) vfs_write_file("/www/404.html", NOTFOUND_HTML, sizeof(NOTFOUND_HTML) - 1);
    cred_leave(old);
}

// ---------------------------------------------------------------- serving
static const char *ctype(const char *path) {
    const char *dot = 0;
    for (const char *p = path; *p; p++) if (*p == '.') dot = p; else if (*p == '/') dot = 0;
    if (!dot) return "application/octet-stream";
    static const struct { const char *ext, *type; } t[] = {
        {".html", "text/html; charset=utf-8"}, {".htm", "text/html; charset=utf-8"}, {".txt", "text/plain; charset=utf-8"},
        {".css", "text/css"}, {".js", "text/javascript"}, {".json", "application/json"}, {".png", "image/png"},
        {".jpg", "image/jpeg"}, {".jpeg", "image/jpeg"}, {".gif", "image/gif"}, {".ico", "image/x-icon"},
        {".svg", "image/svg+xml"}, {".pdf", "application/pdf"}, {".xml", "text/xml"}, {".cfg", "text/plain"},
        {".c", "text/plain"}, {".h", "text/plain"}, {".bmp", "image/bmp"}, {".wav", "audio/wav"}, {".mp3", "audio/mpeg"},
        {".zip", "application/zip"}, {".wasm", "application/wasm"}, {".webp", "image/webp"}, {".md", "text/plain; charset=utf-8"},
    };
    for (unsigned i = 0; i < sizeof(t) / sizeof(t[0]); i++)
        if (!k_casecmp(dot, t[i].ext)) return t[i].type;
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
        if (*p == '+') { *o++ = ' '; continue; }
        *o++ = *p;
    }
    *o = 0;
}

// Append HTML-escaped text.
static int html_esc(char *out, int cap, int n, const char *s) {
    for (; *s && n < cap - 8; s++) {
        const char *r = 0;
        if (*s == '&') r = "&amp;"; else if (*s == '<') r = "&lt;"; else if (*s == '>') r = "&gt;"; else if (*s == '"') r = "&quot;";
        if (r) { while (*r) out[n++] = *r++; } else out[n++] = *s;
    }
    out[n] = 0;
    return n;
}
// Append a URL-encoded path segment.
static int url_esc(char *out, int cap, int n, const char *s) {
    static const char hex[] = "0123456789ABCDEF";
    for (; *s && n < cap - 4; s++) {
        unsigned char c = (unsigned char)*s;
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~') out[n++] = (char)c;
        else { out[n++] = '%'; out[n++] = hex[c >> 4]; out[n++] = hex[c & 15]; }
    }
    out[n] = 0;
    return n;
}

static void log_request(uint32_t ip, const char *method, const char *path, int status, uint64_t bytes) {
    if (!g_cfg.log) return;
    vfs_stat_t st;
    if (vfs_stat(WEB_LOG_PATH, &st) == 0 && st.size > 256 * 1024) {
        vfs_unlink("/system/web.old.log");
        vfs_rename(WEB_LOG_PATH, "/system/web.old.log");
    }
    rtc_time_t t; rtc_read(&t);
    char ips[20]; net_ip_str(ip, ips, sizeof(ips));
    char line[400];
    int n = ksnprintf(line, sizeof(line), "%04d-%02d-%02d %02d:%02d:%02d  %s  %s %s  %d  %lu\n",
                      t.year, t.month, t.day, t.hour, t.minute, t.second, ips, method, path, status, (unsigned long)bytes);
    vfs_mkdir_p("/system");
    int h = vfs_open(WEB_LOG_PATH, VFS_O_WRONLY | VFS_O_CREAT | VFS_O_APPEND);
    if (h < 0) return;
    vfs_write(h, line, (uint64_t)n);
    vfs_close(h);
}

static void send_simple(int cid, int head, int status, const char *reason, const char *body) {
    char hdr[256];
    uint32_t bl = (uint32_t)strlen(body);
    int hl = ksnprintf(hdr, sizeof(hdr), "HTTP/1.0 %d %s\r\nServer: SmolOS\r\nContent-Type: text/html; charset=utf-8\r\nContent-Length: %u\r\nConnection: close\r\n\r\n",
                       status, reason, bl);
    send_all(cid, hdr, (uint32_t)hl);
    if (!head) send_all(cid, body, bl);
}

// Stream an open file with the given status line. Returns bytes of body sent.
static uint64_t send_file(int cid, int head, int h, const vfs_stat_t *st, const char *canon, int status, const char *reason) {
    char hdr[256];
    int hl = ksnprintf(hdr, sizeof(hdr), "HTTP/1.0 %d %s\r\nServer: SmolOS\r\nContent-Type: %s\r\nContent-Length: %lu\r\nConnection: close\r\n\r\n",
                       status, reason, ctype(canon), (unsigned long)st->size);
    uint64_t sent = 0;
    if (send_all(cid, hdr, (uint32_t)hl) == 0 && !head) {
        static uint8_t buf[8192];
        for (;;) {
            int64_t r = vfs_read(h, buf, sizeof(buf));
            if (r <= 0) break;
            if (send_all(cid, (const char *)buf, (uint32_t)r) < 0) break;
            sent += (uint64_t)r;
        }
    }
    return sent;
}

static void send_not_found(int cid, int head, uint32_t ip, const char *method, const char *path) {
    g_errors++;
    if (g_cfg.not_found[0]) {
        char canon[VFS_PATH_MAX];
        ksnprintf(canon, sizeof(canon), WEB_ROOT "/%s", g_cfg.not_found);
        int h = vfs_open(canon, VFS_O_RDONLY);
        vfs_stat_t st;
        if (h >= 0 && vfs_fstat(h, &st) == 0 && !st.is_dir) {
            uint64_t b = send_file(cid, head, h, &st, canon, 404, "Not Found");
            vfs_close(h);
            log_request(ip, method, path, 404, b);
            kprintf("[httpd] %s %s -> 404\n", method, path);
            return;
        }
        if (h >= 0) vfs_close(h);
    }
    static char body[768];
    int n = ksnprintf(body, sizeof(body), "<!DOCTYPE html><html><head><meta charset=\"utf-8\"><title>404 Not Found</title></head>"
                      "<body style=\"font-family:sans-serif;margin:2em\"><h1>404 Not Found</h1><p>");
    n = html_esc(body, sizeof(body), n, path);
    n += ksnprintf(body + n, sizeof(body) - (size_t)n, " is not on this site.</p><p style=\"color:#888\">");
    n = html_esc(body, sizeof(body), n, g_cfg.name);
    ksnprintf(body + n, sizeof(body) - (size_t)n, " &middot; SmolOS</p></body></html>\n");
    send_simple(cid, head, 404, "Not Found", body);
    log_request(ip, method, path, 404, strlen(body));
    kprintf("[httpd] %s %s -> 404\n", method, path);
}

// Folder listing (listing=1 and no home page in the folder).
static void send_listing(int cid, int head, uint32_t ip, const char *method, const char *canon, const char *path) {
    static char page[16384];
    int n = ksnprintf(page, sizeof(page), "<!DOCTYPE html><html><head><meta charset=\"utf-8\"><title>");
    n = html_esc(page, sizeof(page), n, path);
    n += ksnprintf(page + n, sizeof(page) - (size_t)n, "</title></head><body style=\"font-family:sans-serif;margin:2em\"><h2>");
    n = html_esc(page, sizeof(page), n, g_cfg.name);
    n += ksnprintf(page + n, sizeof(page) - (size_t)n, ": ");
    n = html_esc(page, sizeof(page), n, path);
    n += ksnprintf(page + n, sizeof(page) - (size_t)n, "</h2><ul>");
    if (strcmp(canon, WEB_ROOT)) n += ksnprintf(page + n, sizeof(page) - (size_t)n, "<li><a href=\"../\">..</a></li>");
    vfs_dirent_t d;
    for (uint32_t i = 0; n < (int)sizeof(page) - 700; i++) {
        if (vfs_readdir(canon, i, &d) != 0) break;
        if (!strcmp(canon, WEB_ROOT) && !k_casecmp(d.name, "site.cfg")) continue;
        n += ksnprintf(page + n, sizeof(page) - (size_t)n, "<li><a href=\"");
        n = url_esc(page, sizeof(page), n, d.name);
        if (d.is_dir) page[n++] = '/';
        n += ksnprintf(page + n, sizeof(page) - (size_t)n, "\">");
        n = html_esc(page, sizeof(page), n, d.name);
        if (d.is_dir) n += ksnprintf(page + n, sizeof(page) - (size_t)n, "/</a></li>");
        else n += ksnprintf(page + n, sizeof(page) - (size_t)n, "</a> <span style=\"color:#888\">%lu bytes</span></li>", (unsigned long)d.size);
    }
    n += ksnprintf(page + n, sizeof(page) - (size_t)n, "</ul></body></html>\n");
    send_simple(cid, head, 200, "OK", page);
    log_request(ip, method, path, 200, (uint64_t)n);
    kprintf("[httpd] %s %s -> 200 (listing)\n", method, path);
}

static void serve(int cid) {
    static char req[2048];
    uint32_t n = 0;
    uint32_t ip = 0; uint16_t pport = 0;
    tcp_peer(cid, &ip, &pport);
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
    while (req[i] && req[i] != ' ' && req[i] != '\r' && req[i] != '\n' && req[i] != '?' && req[i] != '#' && k < 511) path[k++] = req[i++];
    path[k] = 0;
    url_decode(path);
    g_requests++;
    ksnprintf(g_last, sizeof(g_last), "%s %s", method, path);
    int head = !strcmp(method, "HEAD");
    if (!head && strcmp(method, "GET")) {
        send_simple(cid, 0, 405, "Method Not Allowed", "<html><body><h1>405 Method Not Allowed</h1></body></html>\n");
        g_errors++;
        log_request(ip, method, path, 405, 0);
        return;
    }
    if (path[0] != '/') { path[0] = '/'; path[1] = 0; }
    int want_dir = path[strlen(path) - 1] == '/';
    char canon[VFS_PATH_MAX];
    int bad = vfs_normalize(WEB_ROOT, path + 1, canon, sizeof(canon)) < 0;   // ".." collapses inside normalize
    if (!bad && strncmp(canon, WEB_ROOT "/", strlen(WEB_ROOT) + 1) && strcmp(canon, WEB_ROOT)) bad = 1;
    if (!bad && !k_casecmp(canon, WEB_CFG_PATH)) bad = 1;                    // the settings stay private
    vfs_stat_t st;
    if (!bad && vfs_stat(canon, &st) == 0 && st.is_dir) {
        if (!want_dir) {
            // "/docs" -> "/docs/" so relative links in the folder work
            char loc[600];
            int ln = ksnprintf(loc, sizeof(loc), "HTTP/1.0 301 Moved Permanently\r\nServer: SmolOS\r\nLocation: ");
            ln = url_esc(loc, sizeof(loc), ln, "");
            for (const char *p = path; *p && ln < (int)sizeof(loc) - 80; p++) {
                if (*p == '/') loc[ln++] = '/';
                else { char one[2] = { *p, 0 }; ln = url_esc(loc, sizeof(loc), ln, one); }
            }
            ln += ksnprintf(loc + ln, sizeof(loc) - (size_t)ln, "/\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
            send_all(cid, loc, (uint32_t)ln);
            log_request(ip, method, path, 301, 0);
            return;
        }
        char dir[VFS_PATH_MAX];
        strcpy(dir, canon);
        uint32_t l = (uint32_t)strlen(canon);
        if (l + strlen(g_cfg.home) + 2 < sizeof(canon)) { if (canon[l - 1] != '/') k_strcat(canon, "/"); k_strcat(canon, g_cfg.home); }
        if (g_cfg.listing && vfs_stat(canon, &st) < 0) { send_listing(cid, head, ip, method, dir, path); return; }
    }
    int h = bad ? -1 : vfs_open(canon, VFS_O_RDONLY);
    if (h < 0 || vfs_fstat(h, &st) < 0 || st.is_dir) {
        if (h >= 0) vfs_close(h);
        send_not_found(cid, head, ip, method, path);
        return;
    }
    uint64_t sent = send_file(cid, head, h, &st, canon, 200, "OK");
    vfs_close(h);
    log_request(ip, method, path, 200, head ? 0 : sent);
    kprintf("[httpd] %s %s -> 200 (%lu B)\n", method, path, (unsigned long)st.size);
}

static void httpd_task(void *arg) {
    int lid = (int)(intptr_t)arg;
    uint16_t my_port = g_cfg.port;
    g_running++;
    kprintf("[httpd] '%s' listening on port %u, root C:\\www (listing=%d log=%d home=%s)\n",
            g_cfg.name, (unsigned)g_port, g_cfg.listing, g_cfg.log, g_cfg.home);
    for (;;) {
        int cid = tcp_accept(lid, 1);
        if (cid < 0) {
            if (cid == -TCP_EAGAIN) { task_sleep_ms(10); continue; }
            break;                                    // listener closed: service stopped or restarted
        }
        serve(cid);
        tcp_close(cid);
    }
    kprintf("[httpd] stopped (port %u)\n", (unsigned)my_port);
    g_running--;
    task_exit();
}

static void start(void) {
    web_ensure_files();
    web_load_config(&g_cfg);
    char msg[96];
    if (web_config_error(&g_cfg, msg, sizeof(msg)) < 0) {
        ksnprintf(g_error, sizeof(g_error), "site.cfg: %s", msg);
        kprintf("[httpd] %s\n", g_error);
        return;
    }
    int lid = tcp_listen(g_cfg.port, 8);
    if (lid < 0) {
        ksnprintf(g_error, sizeof(g_error), lid == -TCP_EADDRINUSE ? "port %u is already used by another service" : "cannot listen on port %u",
                  (unsigned)g_cfg.port);
        kprintf("[httpd] %s\n", g_error);
        return;
    }
    if (!task_spawn_kernel("httpd", httpd_task, (void *)(intptr_t)lid)) {
        tcp_listen_close(lid);
        ksnprintf(g_error, sizeof(g_error), "cannot start the server task");
        return;
    }
    g_lid = lid; g_port = g_cfg.port; g_error[0] = 0;
}

static void stop(void) {
    int lid = g_lid;
    g_lid = -1; g_port = 0;
    if (lid >= 0) tcp_listen_close(lid);              // wakes the task out of accept; it exits
}

void httpd_set_enabled(int on) {
    if (on && !g_enabled) { g_enabled = 1; start(); }
    else if (!on && g_enabled) { g_enabled = 0; stop(); g_error[0] = 0; }
}

void httpd_restart(void) {
    if (!g_enabled) { web_load_config(&g_cfg); return; }
    stop();
    start();
}

int httpd_enabled(void) { return g_enabled; }
uint16_t httpd_port(void) { return g_port; }

void httpd_stats(uint32_t *requests, uint32_t *errors, char *last, int cap) {
    if (requests) *requests = g_requests;
    if (errors) *errors = g_errors;
    if (last && cap) { strncpy(last, g_last, (size_t)cap - 1); last[cap - 1] = 0; }
}

const char *httpd_status(void) {
    static char s[160];
    if (!g_enabled) ksnprintf(s, sizeof(s), "off (Control Panel > Web Hosting)");
    else if (g_error[0]) ksnprintf(s, sizeof(s), "not running: %s", g_error);
    else {
        char ip[20]; uint32_t lip = net_local_ip();
        if (lip) net_ip_str(lip, ip, sizeof(ip)); else strcpy(ip, "(no address yet)");
        if (g_port == 80) ksnprintf(s, sizeof(s), "on: http://%s/  %u requests, %u errors", ip, g_requests, g_errors);
        else ksnprintf(s, sizeof(s), "on: http://%s:%u/  %u requests, %u errors", ip, (unsigned)g_port, g_requests, g_errors);
    }
    return s;
}
