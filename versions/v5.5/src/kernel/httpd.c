// SmolOS — web hosting (v5.0 server, v5.1 settings). Off by default;
// switched on in Control Panel > Web Hosting (or Network Services).
//
// Serves the files under C:\www: GET and HEAD, HTTP/1.1 with keep-alive,
// a home page for folders, content types by extension (include/smolos/
// mime.h, shared with httpsd), a 404 page. Everything is set in C:\www\site.cfg, which is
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
// One kernel task serves up to 16 connections at once without waiting on
// any of them (see "serving" below), so a slow or silent visitor cannot
// hold up the others.

#include "kernel.h"
#include "vfs.h"
#include "tcp.h"
#include "net.h"
#include "httpd.h"
#include "smolos/mime.h"

static int      g_enabled, g_running, g_lid = -1;
static uint16_t g_port;                   // port we listen on (0 = off)
static uint32_t g_requests, g_errors;
static char     g_last[96];
static char     g_error[96];              // why the last start failed
static site_cfg_t g_cfg;                  // settings in force

// the kernel string set has no strcat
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
    "<!DOCTYPE html>\n<html lang=\"en\">\n<head>\n<meta charset=\"utf-8\">\n"
    "<meta name=\"viewport\" content=\"width=device-width, initial-scale=1\">\n<title>SmolOS</title>\n</head>\n"
    "<body style=\"font-family: sans-serif; margin: 2em; background: #f4f6fb\">\n"
    "<h1>SmolOS web server</h1>\n"
    "<p>This page is <code>C:\\www\\index.html</code> on the SmolOS disk. Edit it, then reload.</p>\n"
    "<p>Settings are in <code>C:\\www\\site.cfg</code> and in Control Panel &rarr; Web Hosting.</p>\n"
    "</body>\n</html>\n";

static const char NOTFOUND_HTML[] =
    "<!DOCTYPE html>\n<html lang=\"en\">\n<head>\n<meta charset=\"utf-8\">\n"
    "<meta name=\"viewport\" content=\"width=device-width, initial-scale=1\">\n<title>Not found</title>\n</head>\n"
    "<body style=\"font-family: sans-serif; margin: 2em\">\n"
    "<h1>Page not found</h1>\n"
    "<p>There is no such page on this site. <a href=\"/\">Go to the home page</a>.</p>\n"
    "<p style=\"color:#666\">(This is C:\\www\\404.html. Edit it to change this message.)</p>\n"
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
//
// v5.4: one task serves up to HTTPD_SLOTS connections at once without
// blocking on any of them. Each connection is a small state machine:
// P_HEAD reads a request head (the first one within HEAD_MS, a kept-alive
// connection's next one within IDLE_MS), P_SEND sends the response head,
// then a generated page or the file in OUT_MAX pieces. HTTP/1.1 keep-alive
// (at most MAX_KEEP requests per connection) lets a browser fetch a page's
// style sheets, scripts and pictures over the connections it already has.
// A visitor who connects and sends nothing, or sends slowly, only holds
// its own slot; when every slot is taken and someone new is waiting, the
// connection that has been waiting for a request the longest is closed.
// The task sleeps in task_nap_ms() and tcp_watch() wakes it when any of
// its connections has news.

#define HTTPD_SLOTS 16
#define REQ_MAX     4096          // request head (request line + headers)
#define OUT_MAX     8192          // response head, then file pieces
#define HEAD_MS     10000
#define IDLE_MS     15000
#define SEND_MS     30000         // no progress while sending
#define MAX_KEEP    100

enum { P_FREE = 0, P_HEAD, P_SEND };

typedef struct {
    int      phase, cid;
    uint32_t ip;
    uint64_t last;                // pit tick of the last progress
    uint32_t limit_ms;            // allowed without progress in this phase
    int      served, keep;
    char    *req;  uint32_t req_n;               // REQ_MAX + 1
    char    *out;  uint32_t out_n, out_off;      // OUT_MAX
    char    *gen;  uint32_t gen_n, gen_off;      // generated page (listing, built-in 404), or 0
    int      fh;   uint64_t file_left;           // file still to send (-1 = none)
    char     method[8];
    char     path[200];           // for the log
    int      status;
    uint64_t bytes;
} hconn_t;

typedef struct {
    int     lid;
    int     pressure;             // every slot busy and more waiting: no keep-alive
    hconn_t c[HTTPD_SLOTS];
} hrun_t;

static uint64_t ms_since(uint64_t tick) { uint64_t now = pit_ticks(); return now > tick ? (now - tick) * 10 : 0; }

static void url_decode(char *s) {
    // %XX escapes; "+" stays "+" (it means a space only in form data, never in a path)
    char *o = s;
    for (char *p = s; *p; p++) {
        if (*p == '%' && p[1] && p[2]) {
            int hi = p[1], lo = p[2];
            hi = hi >= 'a' && hi <= 'f' ? hi - 'a' + 10 : hi >= 'A' && hi <= 'F' ? hi - 'A' + 10 : hi >= '0' && hi <= '9' ? hi - '0' : -1;
            lo = lo >= 'a' && lo <= 'f' ? lo - 'a' + 10 : lo >= 'A' && lo <= 'F' ? lo - 'A' + 10 : lo >= '0' && lo <= '9' ? lo - '0' : -1;
            if (hi >= 0 && lo >= 0) { *o++ = (char)(hi * 16 + lo); p += 2; if (!o[-1]) o[-1] = 1; continue; }   // %00 -> 0x01: refused below as a control character, never a string end
        }
        *o++ = *p;
    }
    *o = 0;
}

// Append HTML-escaped text.
static int html_esc(char *out, int cap, int n, const char *s) {
    for (; *s && n < cap - 8; s++) {
        const char *r = 0;
        if (*s == '&') r = "&amp;"; else if (*s == '<') r = "&lt;"; else if (*s == '>') r = "&gt;"; else if (*s == '"') r = "&quot;";
        else if (*s == '\'') r = "&#39;";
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
    // the path as a visitor sent it: no control characters in the log
    char safe[200]; int k = 0;
    for (const char *p = path; *p && k < (int)sizeof(safe) - 1; p++) safe[k++] = ((unsigned char)*p < 0x20 || *p == 0x7F) ? '?' : *p;
    safe[k] = 0;
    char line[400];
    int n = ksnprintf(line, sizeof(line), "%04d-%02d-%02d %02d:%02d:%02d  %s  %s %s  %d  %lu\n",
                      t.year, t.month, t.day, t.hour, t.minute, t.second, ips, method, safe, status, (unsigned long)bytes);
    vfs_mkdir_p("/system");
    int h = vfs_open(WEB_LOG_PATH, VFS_O_WRONLY | VFS_O_CREAT | VFS_O_APPEND);
    if (h < 0) return;
    vfs_write(h, line, (uint64_t)n);
    vfs_close(h);
}

// ---- building responses ----

// The response head into c->out. type 0 = no body type (redirects).
static void resp_head(hconn_t *c, int status, const char *reason, const char *type, uint64_t len, const char *extra) {
    c->status = status;
    c->out_off = 0;
    int n = ksnprintf(c->out, OUT_MAX, "HTTP/1.1 %d %s\r\nServer: SmolOS\r\n", status, reason);
    if (extra) n += ksnprintf(c->out + n, OUT_MAX - (size_t)n, "%s", extra);
    if (type) n += ksnprintf(c->out + n, OUT_MAX - (size_t)n, "Content-Type: %s\r\n", type);
    n += ksnprintf(c->out + n, OUT_MAX - (size_t)n,
                   "Content-Length: %lu\r\nX-Content-Type-Options: nosniff\r\nCache-Control: no-cache\r\nConnection: %s\r\n\r\n",
                   (unsigned long)len, c->keep ? "keep-alive" : "close");
    c->out_n = (uint32_t)n;
}

// A generated page (kmalloc'd, taken over by the connection).
static void resp_page(hconn_t *c, int head, int status, const char *reason, char *page, uint32_t len) {
    resp_head(c, status, reason, "text/html; charset=utf-8", len, 0);
    if (head || !page) { if (page) kfree(page); return; }
    c->gen = page; c->gen_n = len; c->gen_off = 0;
    c->bytes = len;
}

static void resp_small(hconn_t *c, int head, int status, const char *reason, const char *extra, const char *text) {
    char *page = (char *)kmalloc(512);
    uint32_t len = 0;
    if (page) len = (uint32_t)ksnprintf(page, 512, "<!DOCTYPE html>\n<html lang=\"en\"><head><meta charset=\"utf-8\">"
                                        "<title>%d %s</title></head><body><h1>%d %s</h1><p>%s</p></body></html>\n",
                                        status, reason, status, reason, text);
    resp_head(c, status, reason, "text/html; charset=utf-8", len, extra);
    if (head || !page) { if (page) kfree(page); return; }
    c->gen = page; c->gen_n = len; c->gen_off = 0;
    c->bytes = len;
}

// The file (open handle) as the response body.
static void resp_file(hconn_t *c, int head, int h, const vfs_stat_t *st, const char *canon, int status, const char *reason) {
    resp_head(c, status, reason, smol_mime_type(canon), st->size, 0);
    if (head) { vfs_close(h); return; }
    c->fh = h; c->file_left = st->size;
    c->bytes = st->size;
}

static void resp_not_found(hconn_t *c, int head, const char *path) {
    g_errors++;
    if (g_cfg.not_found[0]) {
        char canon[VFS_PATH_MAX];
        ksnprintf(canon, sizeof(canon), WEB_ROOT "/%s", g_cfg.not_found);
        int h = vfs_open(canon, VFS_O_RDONLY);
        vfs_stat_t st;
        if (h >= 0 && vfs_fstat(h, &st) == 0 && !st.is_dir) { resp_file(c, head, h, &st, canon, 404, "Not Found"); return; }
        if (h >= 0) vfs_close(h);
    }
    char *body = (char *)kmalloc(1024);
    if (!body) { resp_small(c, head, 404, "Not Found", 0, "There is no such page on this site."); return; }
    int n = ksnprintf(body, 1024, "<!DOCTYPE html>\n<html lang=\"en\"><head><meta charset=\"utf-8\">"
                      "<meta name=\"viewport\" content=\"width=device-width, initial-scale=1\"><title>404 Not Found</title></head>"
                      "<body style=\"font-family:sans-serif;margin:2em\"><h1>404 Not Found</h1><p>");
    n = html_esc(body, 1024, n, path);
    n += ksnprintf(body + n, 1024 - (size_t)n, " is not on this site.</p><p style=\"color:#666\">");
    n = html_esc(body, 1024, n, g_cfg.name);
    n += ksnprintf(body + n, 1024 - (size_t)n, " &middot; SmolOS</p></body></html>\n");
    resp_page(c, head, 404, "Not Found", body, (uint32_t)n);
}

// Folder listing (listing=1 and no home page in the folder).
static void resp_listing(hconn_t *c, int head, const char *canon, const char *path) {
    const int cap = 16384;
    char *page = (char *)kmalloc((size_t)cap);
    if (!page) { resp_small(c, head, 500, "Internal Server Error", 0, "Out of memory."); return; }
    int n = ksnprintf(page, (size_t)cap, "<!DOCTYPE html>\n<html lang=\"en\"><head><meta charset=\"utf-8\">"
                      "<meta name=\"viewport\" content=\"width=device-width, initial-scale=1\"><title>");
    n = html_esc(page, cap, n, path);
    n += ksnprintf(page + n, (size_t)(cap - n), "</title></head><body style=\"font-family:sans-serif;margin:2em\"><h2>");
    n = html_esc(page, cap, n, g_cfg.name);
    n += ksnprintf(page + n, (size_t)(cap - n), ": ");
    n = html_esc(page, cap, n, path);
    n += ksnprintf(page + n, (size_t)(cap - n), "</h2><ul>");
    if (strcmp(canon, WEB_ROOT)) n += ksnprintf(page + n, (size_t)(cap - n), "<li><a href=\"../\">..</a></li>");
    vfs_dirent_t d;
    for (uint32_t i = 0; n < cap - 2600; i++) {          // room for one more entry (a 255-character name, escaped twice)
        if (vfs_readdir(canon, i, &d) != 0) break;
        if (!strcmp(canon, WEB_ROOT) && !k_casecmp(d.name, "site.cfg")) continue;
        n += ksnprintf(page + n, (size_t)(cap - n), "<li><a href=\"");
        n = url_esc(page, cap, n, d.name);
        if (d.is_dir) page[n++] = '/';
        n += ksnprintf(page + n, (size_t)(cap - n), "\">");
        n = html_esc(page, cap, n, d.name);
        if (d.is_dir) n += ksnprintf(page + n, (size_t)(cap - n), "/</a></li>");
        else n += ksnprintf(page + n, (size_t)(cap - n), "</a> <span style=\"color:#666\">%lu bytes</span></li>", (unsigned long)d.size);
    }
    n += ksnprintf(page + n, (size_t)(cap - n), "</ul></body></html>\n");
    resp_page(c, head, 200, "OK", page, (uint32_t)n);
}

// ---- reading requests ----

// Offset just past the blank line that ends the head, or -1.
static int head_end(const char *b, uint32_t n) {
    for (uint32_t i = 0; i + 1 < n; i++) {
        if (b[i] != '\n') continue;
        if (b[i + 1] == '\n') return (int)(i + 2);
        if (b[i + 1] == '\r' && i + 2 < n && b[i + 2] == '\n') return (int)(i + 3);
    }
    return -1;
}
static int lower(int ch) { return ch >= 'A' && ch <= 'Z' ? ch + 32 : ch; }
// case-insensitive: does [v, v+n) contain the token t?
static int has_token(const char *v, int n, const char *t) {
    int tl = (int)strlen(t);
    for (int i = 0; i + tl <= n; i++) {
        int k = 0;
        while (k < tl && lower(v[i + k]) == t[k]) k++;
        if (k == tl) return 1;
    }
    return 0;
}

// Handle the request whose head is c->req[0 .. hl). Leaves the response in
// c->out / c->gen / c->fh and the connection in P_SEND.
static void handle(hconn_t *c, int hl) {
    const char *r = c->req;
    int i = 0, k = 0;
    c->method[0] = 0; c->path[0] = 0; c->status = 0; c->bytes = 0;
    c->gen = 0; c->gen_n = c->gen_off = 0; c->fh = -1; c->file_left = 0;
    c->phase = P_SEND; c->last = pit_ticks(); c->limit_ms = SEND_MS;
    g_requests++;
    // request line: METHOD SP target SP HTTP/1.x
    while (i < hl && r[i] != ' ' && r[i] != '\r' && r[i] != '\n' && k < 7) c->method[k++] = r[i++];
    c->method[k] = 0;
    int ok = i < hl && r[i] == ' ';
    while (i < hl && r[i] == ' ') i++;
    int ts = i;
    while (i < hl && r[i] != ' ' && r[i] != '\r' && r[i] != '\n') i++;
    int te = i;
    while (i < hl && r[i] == ' ') i++;
    int vs = i;
    while (i < hl && r[i] != '\r' && r[i] != '\n') i++;
    int http11 = 0;
    if (i - vs == 8 && !strncmp(r + vs, "HTTP/1.1", 8)) http11 = 1;
    else if (!(i - vs == 8 && !strncmp(r + vs, "HTTP/1.0", 8))) ok = 0;
    // headers
    int ka = http11, close = 0, body = 0;
    while (i < hl && r[i] != '\n') i++;
    i++;
    while (i < hl) {
        int ls = i;
        while (i < hl && r[i] != '\n') i++;
        int le = i > ls && r[i - 1] == '\r' ? i - 1 : i;
        i++;
        if (le == ls) break;                                     // the blank line
        if (r[ls] == ' ' || r[ls] == '\t') { ok = 0; break; }    // obsolete line folding
        int colon = ls;
        while (colon < le && r[colon] != ':') colon++;
        if (colon == le) { ok = 0; break; }
        int nl = colon - ls;
        const char *v = r + colon + 1; int vn = le - colon - 1;
        if (nl == 10 && has_token(r + ls, nl, "connection")) {
            if (has_token(v, vn, "close")) close = 1;
            if (has_token(v, vn, "keep-alive")) ka = 1;
        } else if ((nl == 14 && has_token(r + ls, nl, "content-length")) || (nl == 17 && has_token(r + ls, nl, "transfer-encoding"))) {
            int zero = 1;
            for (int q = 0; q < vn; q++) if (v[q] != ' ' && v[q] != '\t' && v[q] != '0') zero = 0;
            if (!zero) body = 1;                                 // a body we do not read: close afterwards
        }
    }
    c->keep = ok && ka && !close && !body && c->served + 1 < MAX_KEEP;
    // the target: an absolute path; the query and fragment are not part of the file name
    int tn = te - ts, pn = 0;
    char path[512];
    for (int q = ts; q < te && r[q] != '?' && r[q] != '#' && pn < (int)sizeof(path) - 1; q++) path[pn++] = r[q];
    path[pn] = 0;
    if (tn >= (int)sizeof(path) - 1) ok = 0;
    int head = !strcmp(c->method, "HEAD");
    if (!ok || path[0] != '/') {
        c->keep = 0;
        g_errors++;
        strcpy(c->path, "-");
        resp_small(c, head, 400, "Bad Request", 0, "The request could not be understood.");
        return;
    }
    url_decode(path);
    int ctl = 0;
    for (char *p = path; *p; p++) if ((unsigned char)*p < 0x20 || *p == 0x7F) ctl = 1;
    strncpy(c->path, path, sizeof(c->path) - 1); c->path[sizeof(c->path) - 1] = 0;
    ksnprintf(g_last, sizeof(g_last), "%s %s", c->method, c->path);
    if (!head && strcmp(c->method, "GET")) {
        c->keep = 0;                                             // a body may follow: do not read it as the next request
        g_errors++;
        resp_small(c, 0, 405, "Method Not Allowed", "Allow: GET, HEAD\r\n", "This site only answers GET and HEAD.");
        return;
    }
    if (ctl) { g_errors++; resp_small(c, head, 400, "Bad Request", 0, "The address contains control characters."); return; }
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
            int ln = ksnprintf(loc, sizeof(loc), "Location: ");
            for (const char *p = path; *p && ln < (int)sizeof(loc) - 80; p++) {
                if (*p == '/') loc[ln++] = '/';
                else { char one[2] = { *p, 0 }; ln = url_esc(loc, sizeof(loc), ln, one); }
            }
            ksnprintf(loc + ln, sizeof(loc) - (size_t)ln, "/\r\n");
            resp_head(c, 301, "Moved Permanently", 0, 0, loc);
            return;
        }
        char dir[VFS_PATH_MAX];
        strcpy(dir, canon);
        uint32_t l = (uint32_t)strlen(canon);
        if (l + strlen(g_cfg.home) + 2 < sizeof(canon)) { if (canon[l - 1] != '/') k_strcat(canon, "/"); k_strcat(canon, g_cfg.home); }
        if (g_cfg.listing && vfs_stat(canon, &st) < 0) { resp_listing(c, head, dir, path); return; }
    }
    int h = bad ? -1 : vfs_open(canon, VFS_O_RDONLY);
    if (h < 0 || vfs_fstat(h, &st) < 0 || st.is_dir) {
        if (h >= 0) vfs_close(h);
        resp_not_found(c, head, path);
        return;
    }
    resp_file(c, head, h, &st, canon, 200, "OK");
}

// ---- connections ----

static void conn_free(hconn_t *c, int abort) {
    if (c->phase == P_FREE) return;
    if (c->fh >= 0) vfs_close(c->fh);
    if (c->gen) kfree(c->gen);
    if (c->req) kfree(c->req);
    if (c->out) kfree(c->out);
    tcp_watch(c->cid, 0);
    if (abort) tcp_abort(c->cid); else tcp_close(c->cid);
    memset(c, 0, sizeof(*c));
    c->fh = -1; c->cid = -1;
}

static int conn_open(hconn_t *c, int cid) {
    memset(c, 0, sizeof(*c));
    c->fh = -1; c->cid = cid;
    c->req = (char *)kmalloc(REQ_MAX + 1);
    c->out = (char *)kmalloc(OUT_MAX);
    if (!c->req || !c->out) {
        if (c->req) kfree(c->req);
        if (c->out) kfree(c->out);
        c->req = c->out = 0;
        tcp_abort(cid);
        c->cid = -1;
        return -1;
    }
    uint16_t pport = 0;
    tcp_peer(cid, &c->ip, &pport);
    c->phase = P_HEAD; c->last = pit_ticks(); c->limit_ms = HEAD_MS;
    tcp_watch(cid, 1);
    return 0;
}

// what a visitor sent, for the kernel log: a line break (%0A in the path)
// must not start a log line of its own that looks like another event (v5.5)
static void log_safe(char *out, size_t cap, const char *in) {
    size_t k = 0;
    for (; *in && k + 1 < cap; in++) out[k++] = ((unsigned char)*in < 0x20 || *in == 0x7F) ? '?' : *in;
    out[k] = 0;
}

// The response is out: log it, then wait for the next request or close.
static void finish(hrun_t *run, hconn_t *c) {
    log_request(c->ip, c->method, c->path, c->status, c->bytes);
    char m[8], pth[200];
    log_safe(m, sizeof(m), c->method);
    log_safe(pth, sizeof(pth), c->path);
    if (c->status >= 400 || c->status == 0) kprintf("[httpd] %s %s -> %d\n", m, pth, c->status);
    else kprintf("[httpd] %s %s -> %d (%lu B)\n", m, pth, c->status, (unsigned long)c->bytes);
    if (c->fh >= 0) { vfs_close(c->fh); c->fh = -1; }
    if (c->gen) { kfree(c->gen); c->gen = 0; }
    c->out_n = c->out_off = 0;
    if (!c->keep || run->pressure) { conn_free(c, 0); return; }
    c->served++;
    c->phase = P_HEAD; c->last = pit_ticks(); c->limit_ms = IDLE_MS;
}

// Move one connection forward without blocking. 1 = something happened.
static int step(hrun_t *run, hconn_t *c) {
    int did = 0;
    if (c->phase == P_HEAD) {
        int hl = head_end(c->req, c->req_n);
        while (hl < 0) {
            if (c->req_n >= REQ_MAX) {                           // head too large
                c->keep = 0; g_errors++; strcpy(c->method, "?"); strcpy(c->path, "-");
                c->phase = P_SEND; c->last = pit_ticks(); c->limit_ms = SEND_MS;
                c->gen = 0; c->fh = -1; c->bytes = 0;
                resp_small(c, 0, 431, "Request Header Fields Too Large", 0, "The request head is too large.");
                return 1;
            }
            int r = tcp_recv(c->cid, c->req + c->req_n, REQ_MAX - c->req_n, 0);
            if (r > 0) { c->req_n += (uint32_t)r; c->last = pit_ticks(); did = 1; hl = head_end(c->req, c->req_n); continue; }
            if (r == 0 || r != -TCP_EAGAIN) { conn_free(c, r != 0); return 1; }   // closed by the visitor, or an error
            if (ms_since(c->last) > c->limit_ms) { conn_free(c, 0); return 1; }
            return did;
        }
        handle(c, hl);
        // keep what follows the head: the next request of a pipelining client
        memmove(c->req, c->req + hl, c->req_n - (uint32_t)hl);
        c->req_n -= (uint32_t)hl;
        return 1;
    }
    if (c->phase == P_SEND) {
        for (int spin = 0; spin < 16; spin++) {
            if (c->out_off < c->out_n) {
                int r = tcp_send(c->cid, c->out + c->out_off, c->out_n - c->out_off, 0);
                if (r > 0) { c->out_off += (uint32_t)r; c->last = pit_ticks(); did = 1; continue; }
                if (r == -TCP_EAGAIN) break;
                conn_free(c, 1); return 1;
            }
            if (c->gen && c->gen_off < c->gen_n) {
                int r = tcp_send(c->cid, c->gen + c->gen_off, c->gen_n - c->gen_off, 0);
                if (r > 0) { c->gen_off += (uint32_t)r; c->last = pit_ticks(); did = 1; continue; }
                if (r == -TCP_EAGAIN) break;
                conn_free(c, 1); return 1;
            }
            if (c->fh >= 0 && c->file_left > 0) {
                uint32_t want = c->file_left < OUT_MAX ? (uint32_t)c->file_left : OUT_MAX;
                int64_t r = vfs_read(c->fh, c->out, want);
                if (r <= 0) { conn_free(c, 1); return 1; }       // the file shrank: the promised length cannot be kept
                c->out_n = (uint32_t)r; c->out_off = 0; c->file_left -= (uint64_t)r; did = 1;
                continue;
            }
            finish(run, c);
            return 1;
        }
        if (!did && ms_since(c->last) > c->limit_ms) { conn_free(c, 1); return 1; }
        return did;
    }
    return 0;
}

static void httpd_task(void *arg) {
    hrun_t *run = (hrun_t *)arg;
    uint16_t my_port = g_cfg.port;
    for (int i = 0; i < HTTPD_SLOTS; i++) { run->c[i].phase = P_FREE; run->c[i].fh = -1; run->c[i].cid = -1; }
    g_running++;
    kprintf("[httpd] '%s' listening on port %u, root C:\\www (listing=%d log=%d home=%s)\n",
            g_cfg.name, (unsigned)g_port, g_cfg.listing, g_cfg.log, g_cfg.home);
    tcp_listen_watch(run->lid, 1);
    for (;;) {
        int pending = tcp_listen_pending(run->lid);
        if (pending < 0) break;                               // listener closed: service stopped or restarted
        int did = 0, used = 0, freeslot = -1;
        for (int i = 0; i < HTTPD_SLOTS; i++) { if (run->c[i].phase != P_FREE) used++; else if (freeslot < 0) freeslot = i; }
        run->pressure = pending > 0 && freeslot < 0;
        if (run->pressure) {
            // make room: close the connection that has waited for a request the longest
            hconn_t *old = 0;
            for (int i = 0; i < HTTPD_SLOTS; i++) {
                hconn_t *c = &run->c[i];
                if (c->phase == P_HEAD && (!old || c->last < old->last)) old = c;
            }
            if (old) { conn_free(old, 0); freeslot = (int)(old - run->c); did = 1; }
        }
        while (freeslot >= 0) {
            int cid = tcp_accept(run->lid, 0);
            if (cid < 0) break;
            if (conn_open(&run->c[freeslot], cid) == 0) did = 1;
            freeslot = -1;
            for (int i = 0; i < HTTPD_SLOTS; i++) if (run->c[i].phase == P_FREE) { freeslot = i; break; }
        }
        for (int i = 0; i < HTTPD_SLOTS; i++)
            if (run->c[i].phase != P_FREE) did |= step(run, &run->c[i]);
        if (!did) task_nap_ms(used ? 20 : 100);
        else sched_yield();
    }
    for (int i = 0; i < HTTPD_SLOTS; i++) conn_free(&run->c[i], 1);
    kprintf("[httpd] stopped (port %u)\n", (unsigned)my_port);
    kfree(run);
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
    int lid = tcp_listen(g_cfg.port, 16);
    if (lid < 0) {
        ksnprintf(g_error, sizeof(g_error), lid == -TCP_EADDRINUSE ? "port %u is already used by another service" : "cannot listen on port %u",
                  (unsigned)g_cfg.port);
        kprintf("[httpd] %s\n", g_error);
        return;
    }
    hrun_t *run = (hrun_t *)kmalloc(sizeof(hrun_t));
    if (run) run->lid = lid;
    if (!run || !task_spawn_kernel("httpd", httpd_task, run)) {
        if (run) kfree(run);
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
