// SmolOS Web Browser — the window, navigation, history, forms.
//
// One window: toolbar (Back, Forward, Reload/Stop, Home, padlock,
// address bar, Go), the page with a scroll bar, a status bar. Pages are
// HTML 4-era documents drawn without scripts or style sheets; http://,
// https:// (TLS 1.2 via BearSSL, certificates checked), file://, data:
// and a few built-in about: pages. Everything unknown is downloaded into
// C:\Users\<name>\Downloads (v5.4).
//
// Loading runs from the main loop, never inside an event handler; while
// it waits for the network it keeps handling events (bp_pump), so the
// window repaints, scrolls, and Stop / a new address interrupt it.
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dirent.h>
#include "ui.h"
#include "smolos.h"

void app_pump(int block);            // user/lib/uwm.c

ui_t U;

#define NAV_PUSH     1              // new history entry
#define NAV_HIST     2              // back / forward: restore the scroll position
#define NAV_RELOAD   4
#define NAV_DOWNLOAD 8              // save, don't show
#define NAV_REPLACE  16             // replace the current history entry

#define HIST_MAX 64
typedef struct { char *url; int scroll; } hist_t;
static hist_t g_hist[HIST_MAX];
static int g_nhist, g_hidx = -1;

static int g_abort, g_quit;
static struct { int pending, flags; char url[URL_MAX]; buf_t post; char post_type[96]; } g_nav;
static int g_img_next = -1;         // next picture to load, -1 = none
static size_t g_img_bytes;          // decoded picture memory of this page
static char g_bad_hosts[8][HOST_MAX];   // picture servers that did not answer (this page)
static int g_nbad;
static uint64_t g_last_layout;
static int g_need_layout;
static uint64_t g_refresh_at;
static char g_refresh_url[URL_MAX];
static int g_refreshes;             // automatic reloads in a row (a loop stops at 5)
static char g_tls_desc[320];
// untrusted certificate page
static uint32_t g_cert_token;
static char g_cert_url[URL_MAX], g_cert_host[HOST_MAX];
static uint8_t *g_cert_der;
static size_t g_cert_len;
static uint8_t g_cert_fp[32];

static void nav_request(const char *url, int flags, const char *post_type, const uint8_t *post, size_t post_len);

// ---------------------------------------------------------------
// Platform hooks used while loading
// ---------------------------------------------------------------
int bp_pump(void) {
    for (int i = 0; i < 16; i++) app_pump(0);
    return g_abort || g_quit;
}
void bp_status(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(U.status, sizeof(U.status), fmt, ap);
    va_end(ap);
    wm_invalidate(U.win);
    app_pump(0);
}
static void status(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(U.status, sizeof(U.status), fmt, ap);
    va_end(ap);
    wm_invalidate(U.win);
}

// ---------------------------------------------------------------
// Layout helpers
// ---------------------------------------------------------------
static void set_title(void) {
    char t[64];
    if (U.title[0]) snprintf(t, sizeof(t), "%.26s - Web Browser", U.title);
    else snprintf(t, sizeof(t), "Web Browser");
    wm_set_title(U.win, t);
}
static void clamp_scroll(void) {
    int m = ui_max_scroll();
    if (U.scroll > m) U.scroll = m;
    if (U.scroll < 0) U.scroll = 0;
}
static void relayout(void) {
    if (!U.doc) return;
    rect_t v; ui_view(&v);
    // keep the same text at the top: remember the scroll as a fraction
    int oldh = U.lay.height;
    int olds = U.scroll;
    layout_doc(U.doc, v.w, &U.lay);
    U.lay_w = v.w;
    if (oldh > 0 && U.lay.height != oldh && olds > 0) U.scroll = (int)((int64_t)olds * U.lay.height / oldh);
    clamp_scroll();
    g_last_layout = smol_ticks_ms();
    g_need_layout = 0;
    wm_invalidate(U.win);
}

static void set_doc(doc_t *d, const char *url, int secure) {
    if (U.doc) doc_free(U.doc);
    layout_free(&U.lay);
    U.doc = d;
    snprintf(U.url, sizeof(U.url), "%s", url);
    snprintf(U.addr, sizeof(U.addr), "%s%s", U.view_source ? "view-source:" : "", url);
    U.addr_cur = (int)strlen(U.addr); U.addr_off = 0;
    U.addr_all = U.focus == FOC_ADDR;          // typing replaces the whole address
    U.secure = secure;
    snprintf(U.title, sizeof(U.title), "%s", d && d->title[0] ? d->title : "");
    U.scroll = 0;
    U.focus_ctl = -1; U.focus_link = -1; U.select_open = -1;
    if (U.focus != FOC_ADDR) U.focus = FOC_PAGE;
    U.hover[0] = 0;
    g_img_bytes = 0;
    g_nbad = 0;
    set_title();
    relayout();
}

static void scroll_to_fragment(const char *url) {
    const char *h = strchr(url, '#');
    if (!h || !h[1] || !U.doc) return;
    // decode %20 etc. in the name
    char name[256]; size_t o = 0;
    for (const char *p = h + 1; *p && o + 1 < sizeof(name); p++) {
        if (*p == '%' && p[1] && p[2]) { char hx[3] = { p[1], p[2], 0 }; name[o++] = (char)strtol(hx, 0, 16); p += 2; }
        else name[o++] = *p;
    }
    name[o] = 0;
    int y = layout_anchor_y(&U.lay, name);
    if (y >= 0) { U.scroll = y > 4 ? y - 4 : 0; clamp_scroll(); }
}

// ---------------------------------------------------------------
// History
// ---------------------------------------------------------------
static void hist_update_buttons(void) {
    U.can_back = g_hidx > 0;
    U.can_fwd = g_hidx >= 0 && g_hidx < g_nhist - 1;
}
static void hist_push(const char *url) {
    if (g_hidx >= 0 && g_hidx < g_nhist && !strcmp(g_hist[g_hidx].url, url)) { hist_update_buttons(); return; }
    for (int i = g_hidx + 1; i < g_nhist; i++) { free(g_hist[i].url); g_hist[i].url = 0; }
    g_nhist = g_hidx + 1;
    if (g_nhist >= HIST_MAX) {
        free(g_hist[0].url);
        memmove(g_hist, g_hist + 1, sizeof(hist_t) * (HIST_MAX - 1));
        g_nhist--;
    }
    g_hist[g_nhist].url = strdup(url);
    g_hist[g_nhist].scroll = 0;
    g_hidx = g_nhist++;
    hist_update_buttons();
}
static void hist_replace(const char *url) {
    if (g_hidx < 0) { hist_push(url); return; }
    free(g_hist[g_hidx].url);
    g_hist[g_hidx].url = strdup(url);
    hist_update_buttons();
}
static void go_hist(int delta) {
    int n = g_hidx + delta;
    if (n < 0 || n >= g_nhist || !g_hist[n].url) return;
    if (g_hidx >= 0) g_hist[g_hidx].scroll = U.scroll;
    g_hidx = n;
    hist_update_buttons();
    nav_request(g_hist[n].url, NAV_HIST, 0, 0, 0);
}

// ---------------------------------------------------------------
// Built-in pages
// ---------------------------------------------------------------
static void html_esc(buf_t *b, const char *s) {
    for (; *s; s++) {
        if (*s == '<') buf_puts(b, "&lt;");
        else if (*s == '>') buf_puts(b, "&gt;");
        else if (*s == '&') buf_puts(b, "&amp;");
        else if (*s == '"') buf_puts(b, "&quot;");
        else buf_putc(b, *s);
    }
}
static void show_html(buf_t *b, const char *url) {
    doc_t *d = html_parse(b->p ? (char *)b->p : "", b->len, url, 0, 0);
    U.view_source = 0;
    set_doc(d, url, 0);
}

static void page_home(buf_t *b) {
    char dl[200];                                   // v5.4: the user's own Downloads folder
    const char *d = bp_downloads_dir();
    snprintf(dl, sizeof(dl), "<li><a href=\"file:///%s/\">Your downloads</a> - where saved files go</li>", d);
    buf_puts(b,
        "<html><head><title>Home</title></head><body bgcolor=#F4F7FC>"
        "<table width=100% cellpadding=10 cellspacing=0><tr><td bgcolor=#3A6EA5>"
        "<h1><font color=white>SmolOS Web Browser</font></h1>"
        "<font color=#DDE8F6>Version " BR_VERSION_STR " - pages without scripts, secure connections with TLS 1.2</font></td></tr></table>"
        "<form action=\"https://html.duckduckgo.com/html/\" method=get><p>"
        "<b>Search the web</b> (DuckDuckGo): <input name=q size=40> <input type=submit value=Search></p></form>"
        "<h3>On this computer</h3><ul>"
        "<li><a href=\"file:///C:/www/\">Your web site (C:\\www)</a> - the pages Web Hosting serves</li>"
        );
    buf_puts(b, dl);
    buf_puts(b,
        "<li><a href=\"file:///C:/\">Drive C:</a></li></ul>"
        "<h3>Good to know</h3><ul>"
        "<li>Type an address (<tt>example.com</tt>), a file (<tt>C:\\www\\index.html</tt>) or words to search for.</li>"
        "<li>Keys: arrows, Page Up / Page Down, Home / End scroll; Tab moves between links and form fields; "
        "Backspace goes back; Esc stops loading. Right-click a link or picture to save it.</li>"
        "<li>The padlock is green for a verified secure connection, red when you accepted a certificate this computer does not trust, "
        "and grey (open) for plain http. Click it for the details.</li>"
        "<li>Files the browser cannot show are saved into your Downloads folder (C:\\Users\\&lt;you&gt;\\Downloads).</li>"
        "<li>Cookies stay in memory and are gone when you close the window.</li></ul>"
        "<p><a href=\"about:version\">About this browser</a> | <a href=\"about:certificates\">Trusted certificates</a></p>"
        "</body></html>");
}

static void page_version(buf_t *b) {
    buf_printf(b, "<html><head><title>About</title></head><body><h2>SmolOS Web Browser %s</h2><table cellpadding=3>", BR_VERSION_STR);
    buf_puts(b, "<tr><td><b>HTML</b></td><td>HTML 4 / HTML5 parsing without scripts or style sheets (some inline styles)</td></tr>"
                "<tr><td><b>Secure connections</b></td><td>TLS 1.2 by BearSSL (git 7bea48e, 2026-04-06): ECDHE, AES-GCM, ChaCha20-Poly1305. No TLS 1.3.</td></tr>"
                "<tr><td><b>Pictures</b></td><td>PNG, JPEG, GIF, BMP by stb_image 2.30</td></tr>");
    buf_printf(b, "<tr><td><b>Trusted authorities</b></td><td>%d built in (Mozilla list of Aug 2026), %d extra from C:\\system\\certs</td></tr>",
               tls_roots_builtin(), tls_roots_extra());
    buf_printf(b, "<tr><td><b>Cookies</b></td><td>%d, in memory only (<a href=\"about:clear-cookies\">clear them</a>)</td></tr>", cookies_count());
    buf_puts(b, "</table><p>Third-party code: BearSSL (MIT licence, Thomas Pornin), stb_image (public domain / MIT, Sean Barrett), "
                "CA list from Mozilla via curl.se. See lib/bearssl, lib/stb, lib/certs in the SmolOS sources.</p>"
                "<p><a href=\"about:home\">Home</a></p></body></html>");
}

static void page_certs(buf_t *b) {
    buf_puts(b, "<html><head><title>Trusted certificates</title></head><body><h2>Trusted certificates</h2>");
    buf_printf(b, "<p>The browser trusts the %d certificate authorities of Mozilla's list (built in), plus the certificates in "
                  "<a href=\"file:///C:/system/certs/\">C:\\system\\certs</a>:</p><ul>", tls_roots_builtin());
    DIR *d = opendir(bp_certs_dir());
    int n = 0;
    if (d) {
        struct dirent *e;
        while ((e = readdir(d))) {
            if (e->d_type == DT_DIR) continue;
            buf_puts(b, "<li><tt>"); html_esc(b, e->d_name); buf_puts(b, "</tt></li>");
            n++;
        }
        closedir(d);
    }
    if (!n) buf_puts(b, "<li><i>none</i></li>");
    buf_puts(b, "</ul><p>To trust your own server or company authority, copy its certificate (PEM or DER: .pem, .crt, .cer) "
                "into C:\\system\\certs (Administrators). To stop trusting one, delete its file.</p>");
    // v5.4: "always trust" pins: one certificate for one host name, this user only
    buf_puts(b, "<p>Certificates you chose to \"always trust\" from a warning page (each only for the site it came from):</p><ul>");
    n = 0;
    if (bp_pins_dir() && (d = opendir(bp_pins_dir()))) {
        struct dirent *e;
        while ((e = readdir(d))) {
            size_t l = strlen(e->d_name);
            if (e->d_type == DT_DIR || l < 5 || strcmp(e->d_name + l - 4, ".pin")) continue;
            buf_puts(b, "<li><tt>"); html_esc(b, e->d_name); buf_puts(b, "</tt></li>");
            n++;
        }
        closedir(d);
    }
    if (!n) buf_puts(b, "<li><i>none</i></li>");
    buf_puts(b, "</ul><p>They are kept in your own folder (C:\\Users\\&lt;name&gt;\\.browser); delete a .pin file there to "
                "stop trusting that certificate.</p><p><a href=\"about:home\">Home</a></p></body></html>");
    tls_reload_roots();
}

static void show_error(const char *url, const resp_t *r) {
    buf_t b = {0};
    buf_puts(&b, "<html><head><title>Cannot open page</title></head><body><h2>The page cannot be shown</h2><p>");
    html_esc(&b, r->err[0] ? r->err : "Unknown error.");
    buf_puts(&b, "</p><p>Address: <tt>");
    html_esc(&b, url);
    buf_puts(&b, "</tt></p><ul><li>Check the address for typing mistakes.</li>"
                 "<li>Check the network: Control Panel &gt; Network shows the address and gateway.</li>"
                 "<li>Some sites only speak TLS 1.3 or need JavaScript; this browser has neither.</li></ul><p><a href=\"");
    html_esc(&b, url);
    buf_puts(&b, "\">Try again</a></p></body></html>");
    doc_t *d = html_parse((char *)b.p, b.len, url, 0, 0);
    U.view_source = 0;
    set_doc(d, url, 0);
    buf_free(&b);
}

static void show_cert_error(const char *url) {
    url_t u;
    url_parse(url, &u);
    free(g_cert_der);
    g_cert_der = 0; g_cert_len = 0;
    if (tls_last.have_ee && tls_last.ee_der && tls_last.ee_len) {
        g_cert_der = (uint8_t *)malloc(tls_last.ee_len);
        if (g_cert_der) { memcpy(g_cert_der, tls_last.ee_der, tls_last.ee_len); g_cert_len = tls_last.ee_len; }
    }
    memcpy(g_cert_fp, tls_last.ee_sha256, 32);
    smol_random(&g_cert_token, sizeof(g_cert_token));
    snprintf(g_cert_url, sizeof(g_cert_url), "%s", url);
    snprintf(g_cert_host, sizeof(g_cert_host), "%s", u.host);
    char fp[100]; size_t o = 0;
    static const char hx[] = "0123456789ABCDEF";
    for (int i = 0; i < 32; i++) { fp[o++] = hx[tls_last.ee_sha256[i] >> 4]; fp[o++] = hx[tls_last.ee_sha256[i] & 15]; if (i < 31) fp[o++] = i == 15 ? ' ' : ':'; }
    fp[o] = 0;                                   // (a space in the middle lets it wrap)
    buf_t b = {0};
    buf_puts(&b, "<html><head><title>Certificate not trusted</title></head><body bgcolor=#FFF4F0>"
                 "<h2><font color=#B00000>This connection is not trusted</font></h2><p><b>");
    html_esc(&b, u.host);
    buf_puts(&b, "</b> sent a certificate that is not signed by any authority this computer trusts.</p>"
                 "<p>That is normal for a server that made its own certificate - a SmolOS computer with secure web hosting "
                 "switched on, a router, a printer - but it is also exactly what someone listening in on the connection "
                 "would send. Only continue if you know this server.</p><table cellpadding=3><tr><td>Certificate for:</td><td><tt>");
    html_esc(&b, tls_last.subject[0] ? tls_last.subject : "(no name)");
    buf_puts(&b, "</tt></td></tr><tr><td>SHA-256 fingerprint:</td><td><tt>");
    buf_puts(&b, fp);
    buf_puts(&b, "</tt></td></tr></table><p>Compare the fingerprint with the one the server shows (a SmolOS server shows it in "
                 "Control Panel &gt; Web Hosting). If they are the same, the connection is really to that server.</p><ul>"
                 "<li><a href=\"about:back\">Go back</a> (recommended)</li>");
    if (g_cert_der) {
        buf_printf(&b, "<li><a href=\"about:cert-continue?t=%08x\">Continue to ", g_cert_token);
        html_esc(&b, u.host);
        buf_printf(&b, " this time</a> (the padlock stays red until you close the browser)</li>"
                       "<li><a href=\"about:cert-trust?t=%08x\">Always trust this certificate for this site</a> "
                       "(only you, only this site; see about:certificates to undo)</li>", g_cert_token);
    }
    buf_puts(&b, "</ul></body></html>");
    doc_t *d = html_parse((char *)b.p, b.len, url, 0, 0);
    U.view_source = 0;
    set_doc(d, url, 0);
    buf_free(&b);
}

// about:... -> 1 handled
static int about_page(const char *url, int flags) {
    url_t u;
    if (url_parse(url, &u) < 0) return 0;
    buf_t b = {0};
    const char *p = u.path;
    uint32_t tok = 0;
    const char *q = strstr(p, "?t=");
    if (q) tok = (uint32_t)strtoul(q + 3, 0, 16);
    if (!strcmp(p, "back")) { go_hist(-1); return 1; }
    if (!strncmp(p, "cert-continue", 13) || !strncmp(p, "cert-trust", 10)) {
        // only from the warning page just shown (the token is random per page)
        if (!g_cert_token || tok != g_cert_token || !g_cert_url[0]) { status("That link only works on the certificate warning page."); return 1; }
        g_cert_token = 0;
        if (p[5] == 't') {
            if (!g_cert_der || tls_trust_cert(g_cert_der, g_cert_len, g_cert_host) != 0) { wm_msgbox("Certificate", "Could not save the certificate in your .browser folder."); return 1; }
            status("The certificate of %s is now trusted.", g_cert_host);
        } else tls_untrusted_allow(g_cert_host, g_cert_fp);
        http_drop_idle();
        nav_request(g_cert_url, NAV_REPLACE, 0, 0, 0);
        return 1;
    }
    if (!strcmp(p, "clear-cookies")) { cookies_clear(); status("Cookies cleared."); page_version(&b); snprintf(u.path, sizeof(u.path), "version"); }
    else if (!strcmp(p, "home")) page_home(&b);
    else if (!strcmp(p, "version") || !strcmp(p, "about") || !strcmp(p, "browser")) page_version(&b);
    else if (!strcmp(p, "certificates") || !strcmp(p, "certs")) page_certs(&b);
    else if (!strcmp(p, "blank")) buf_puts(&b, "<html><body></body></html>");
    else { buf_puts(&b, "<html><body><h2>Unknown page</h2><p>Try <a href=\"about:home\">about:home</a>.</p></body></html>"); }
    char canon[URL_MAX];
    snprintf(canon, sizeof(canon), "about:%s", u.path);
    show_html(&b, canon);
    buf_free(&b);
    if (flags & NAV_REPLACE) hist_replace(canon);
    else if (!(flags & NAV_HIST)) hist_push(canon);
    status("Done");
    return 1;
}

// ---------------------------------------------------------------
// Navigation
// ---------------------------------------------------------------
static void nav_request(const char *url, int flags, const char *post_type, const uint8_t *post, size_t post_len) {
    g_nav.pending = 1;
    g_nav.flags = flags;
    snprintf(g_nav.url, sizeof(g_nav.url), "%s", url);
    g_nav.post.len = 0;
    if (post) { buf_put(&g_nav.post, post, post_len); snprintf(g_nav.post_type, sizeof(g_nav.post_type), "%s", post_type ? post_type : ""); }
    else { buf_free(&g_nav.post); g_nav.post_type[0] = 0; }
    g_refresh_at = 0;
    if (U.loading) g_abort = 1;        // interrupts the current load
}

static int is_latin1(const char *cs) {
    return !strcmp(cs, "iso-8859-1") || !strcmp(cs, "windows-1252") || !strcmp(cs, "latin1") || !strcmp(cs, "iso-8859-15") ||
           !strcmp(cs, "cp1252") || !strcmp(cs, "latin-1");
}
// <meta charset=...> / <meta http-equiv content="...; charset=..."> in the first 2 KB
static void sniff_charset(const buf_t *b, char *cs, size_t cap) {
    size_t n = b->len < 2048 ? b->len : 2048;
    for (size_t i = 0; i + 8 < n; i++) {
        if ((b->p[i] | 32) == 'c' && !strncmp((char *)b->p + i + 1, "harset", 6) && b->p[i + 7] == '=') {
            size_t j = i + 8, o = 0;
            while (j < n && (b->p[j] == '"' || b->p[j] == '\'' || b->p[j] == ' ')) j++;
            while (j < n && o + 1 < cap) {
                int ch = b->p[j];
                if (!((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || ch == '-' || ch == '_')) break;
                cs[o++] = (char)(ch >= 'A' && ch <= 'Z' ? ch + 32 : ch);
                j++;
            }
            cs[o] = 0;
            return;
        }
    }
}

static void finish_page(const char *url, int flags, int had_frag) {
    // history + scroll
    if (flags & NAV_REPLACE) hist_replace(url);
    else if (!(flags & NAV_HIST)) hist_push(url);
    if ((flags & NAV_HIST) && g_hidx >= 0) { U.scroll = g_hist[g_hidx].scroll; clamp_scroll(); }
    else if (had_frag) scroll_to_fragment(url);
    g_img_next = U.doc && U.doc->nimg ? 0 : -1;
    U.loading = g_img_next >= 0;
    if (U.loading) status("Loading pictures...");
    else status("Done");
    wm_invalidate(U.win);
}

static void do_navigate(void) {
    char url[URL_MAX];
    snprintf(url, sizeof(url), "%s", g_nav.url);
    int flags = g_nav.flags;
    buf_t post = g_nav.post;
    char post_type[96];
    snprintf(post_type, sizeof(post_type), "%s", g_nav.post_type);
    memset(&g_nav.post, 0, sizeof(g_nav.post));
    g_nav.pending = 0;
    g_abort = 0;
    g_img_next = -1;
    U.hover[0] = 0;
    // the page's pictures stop loading; remember where we were
    if (g_hidx >= 0 && g_hidx < g_nhist && !(flags & NAV_HIST)) g_hist[g_hidx].scroll = U.scroll;

    int view_source = 0;
    if (!strncmp(url, "view-source:", 12)) { view_source = 1; memmove(url, url + 12, strlen(url + 12) + 1); }
    if (!strncmp(url, "about:", 6)) { buf_free(&post); U.loading = 0; about_page(url, flags); return; }
    if (!strncmp(url, "javascript:", 11)) { buf_free(&post); status("Scripts are not supported."); U.loading = 0; return; }
    if (!strncmp(url, "mailto:", 7) || !strncmp(url, "tel:", 4)) { buf_free(&post); status("No mail program on this computer (%s)", url); U.loading = 0; return; }
    url_t pu;
    if (strncmp(url, "data:", 5) && url_parse(url, &pu) < 0) { buf_free(&post); status("Cannot open \"%s\"", url); U.loading = 0; return; }

    // a jump inside the page shown
    const char *hash = strchr(url, '#');
    if (!view_source && hash && U.doc && !post.len && !(flags & NAV_RELOAD) && !strncmp(url, U.url, (size_t)(hash - url)) &&
        (U.url[hash - url] == 0 || U.url[hash - url] == '#')) {
        buf_free(&post);
        snprintf(U.url, sizeof(U.url), "%s", url);
        snprintf(U.addr, sizeof(U.addr), "%s", url);
        if (!(flags & NAV_HIST)) hist_push(url);
        scroll_to_fragment(url);
        if ((flags & NAV_HIST) && g_hidx >= 0) U.scroll = g_hist[g_hidx].scroll;
        clamp_scroll();
        U.loading = 0;
        wm_invalidate(U.win);
        return;
    }

    U.loading = 1;
    if (U.focus != FOC_ADDR) { snprintf(U.addr, sizeof(U.addr), "%s%s", view_source ? "view-source:" : "", url); U.addr_cur = (int)strlen(U.addr); }
    status("Opening %s ...", url);
    fetch_opts_t o;
    memset(&o, 0, sizeof(o));
    o.method = post.len ? "POST" : "GET";
    o.post = post.len ? post.p : 0;
    o.post_len = post.len;
    o.post_type = post_type[0] ? post_type : 0;
    o.referer = (!strncmp(U.url, "http", 4)) ? U.url : 0;
    o.allow_download = !view_source;
    o.force_download = (flags & NAV_DOWNLOAD) != 0;
    o.max_body = MAX_PAGE;
    resp_t r;
    uint64_t t0 = smol_ticks_ms();
    int rc = fetch(url, &o, &r);
    buf_free(&post);
    if (g_quit) { resp_free(&r); return; }
    if (rc != 0 && (flags & NAV_DOWNLOAD)) {
        // "save link": the page shown stays
        U.loading = 0;
        if (r.err_kind != FETCH_ERR_ABORT) wm_msgbox("Download failed", r.err);
        status("%s", r.err_kind == FETCH_ERR_ABORT ? "Stopped." : r.err);
        resp_free(&r);
        return;
    }
    if (rc != 0) {
        U.loading = 0;
        if (r.err_kind == FETCH_ERR_ABORT) { status("Stopped."); resp_free(&r); snprintf(U.addr, sizeof(U.addr), "%s", U.url); wm_invalidate(U.win); return; }
        if (r.err_kind == FETCH_ERR_CERT) show_cert_error(url);
        else show_error(url, &r);
        if (flags & NAV_REPLACE) hist_replace(url); else if (!(flags & NAV_HIST)) hist_push(url);
        status("%s", r.err);
        resp_free(&r);
        return;
    }
    if (r.is_download) {
        U.loading = 0;
        char msg[400];
        snprintf(msg, sizeof(msg), "Saved as %s (%llu KB).", r.download_path, (unsigned long long)((r.download_size + 1023) >> 10));
        status("Downloaded: %s", msg);
        wm_msgbox("Download finished", msg);
        snprintf(U.addr, sizeof(U.addr), "%s", U.url);
        resp_free(&r);
        return;
    }
    // the final address (after redirects) keeps a #fragment we asked for
    char final[URL_MAX];
    snprintf(final, sizeof(final), "%s", r.url);
    if (hash && !strchr(final, '#')) { size_t l = strlen(final); snprintf(final + l, sizeof(final) - l, "%s", hash); }
    snprintf(g_tls_desc, sizeof(g_tls_desc), "%s", r.tls_desc);
    char cs[24];
    snprintf(cs, sizeof(cs), "%s", r.charset);
    if (!cs[0]) sniff_charset(&r.body, cs, sizeof(cs));
    int latin1 = is_latin1(cs);
    doc_t *d;
    U.view_source = view_source;
    int is_img = !view_source && (!strncmp(r.ctype, "image/", 6) || (!strncmp(r.ctype, "application/octet", 17) && image_sniff(r.body.p, r.body.len)));
    if (is_img) {
        buf_t h = {0};
        char name[128];
        url_filename(final, name, sizeof(name));
        buf_puts(&h, "<html><head><title>");
        html_esc(&h, name);
        buf_puts(&h, "</title></head><body bgcolor=#3C3C3C><center><img src=\"");
        html_esc(&h, strncmp(final, "data:", 5) ? final : "data:,");
        buf_puts(&h, "\"></center></body></html>");
        d = html_parse((char *)h.p, h.len, final, 0, 0);
        buf_free(&h);
        if (d && d->nimg == 1) {
            char err[128];
            image_t *im = &d->img[0];
            if (image_decode(r.body.p, r.body.len, 0x3C3C3C, &im->px, &im->w, &im->h, err, sizeof(err)) == 0) im->state = 2;
            else { im->state = 3; status("Picture: %s", err); }
        }
    } else {
        int plain = view_source || (strcmp(r.ctype, "text/html") && strcmp(r.ctype, "application/xhtml+xml"));
        d = html_parse((const char *)r.body.p, r.body.len, final, latin1, plain);
        if (d && view_source) {
            char t[128];
            snprintf(t, sizeof(t), "Source of %.100s", final);
            snprintf(d->title, sizeof(d->title), "%s", t);
        }
        if (d && !plain && r.refresh[0] && d->refresh_secs < 0) {
            // Refresh: header
            d->refresh_secs = atoi(r.refresh);
            if (url_resolve(final, r.refresh, d->refresh_url, sizeof(d->refresh_url)) < 0) d->refresh_url[0] = 0;
        }
    }
    resp_free(&r);
    if (!d) { U.loading = 0; status("Out of memory."); return; }
    set_doc(d, final, r.secure);
    if (view_source) { snprintf(U.addr, sizeof(U.addr), "view-source:%s", final); U.addr_cur = (int)strlen(U.addr); }
    if (is_img) d->img[0].state = d->img[0].state ? d->img[0].state : 3;
    finish_page(view_source ? U.addr : final, flags, strchr(final, '#') != 0);
    if (is_img) { g_img_next = -1; U.loading = 0; status("Done"); relayout(); }
    kprintf("[browser] loaded %s: %d boxes, %d pictures, %lu ms\n", final, U.lay.nbox, U.doc->nimg, (unsigned long)(smol_ticks_ms() - t0));
    // automatic refresh / redirect pages
    if (d->refresh_secs >= 0 && d->refresh_secs <= 30 && d->refresh_url[0] && g_refreshes < 5) {
        snprintf(g_refresh_url, sizeof(g_refresh_url), "%s", d->refresh_url);
        g_refresh_at = smol_ticks_ms() + (uint64_t)d->refresh_secs * 1000 + 1;
        g_refreshes++;
    } else if (!(flags & NAV_REPLACE)) g_refreshes = 0;
}

// Load the next picture of the page (one per main-loop turn).
static void load_next_image(void) {
    doc_t *d = U.doc;
    if (!d || g_img_next < 0) { g_img_next = -1; return; }
    while (g_img_next < d->nimg && d->img[g_img_next].state != 0) g_img_next++;
    if (g_img_next >= d->nimg) {
        g_img_next = -1;
        U.loading = 0;
        if (g_need_layout) relayout();
        status("Done");
        return;
    }
    int i = g_img_next++;
    image_t *im = &d->img[i];
    // a server that already failed for this page is not tried again
    url_t iu;
    if (url_parse(im->src, &iu) == 0 && iu.host[0])
        for (int k = 0; k < g_nbad; k++) if (!strcmp(g_bad_hosts[k], iu.host)) { im->state = 3; return; }
    im->state = 1;
    status("Loading picture %d of %d...", i + 1, d->nimg);
    fetch_opts_t o;
    memset(&o, 0, sizeof(o));
    o.method = "GET";
    o.image = 1;
    o.referer = !strncmp(U.url, "http", 4) ? U.url : 0;
    o.max_body = 4u << 20;
    resp_t r;
    g_abort = 0;
    int rc = fetch(im->src, &o, &r);
    if (g_quit || U.doc != d) { resp_free(&r); return; }
    if (rc != 0 || r.status >= 400) {
        im->state = 3;
        if (rc != 0 && (r.err_kind == FETCH_ERR_NET || r.err_kind == FETCH_ERR_TLS || r.err_kind == FETCH_ERR_CERT) &&
            g_nbad < 8 && url_parse(im->src, &iu) == 0 && iu.host[0])
            snprintf(g_bad_hosts[g_nbad++], HOST_MAX, "%s", iu.host);
        if (rc != 0 && r.err_kind == FETCH_ERR_ABORT) {
            // Stop: leave the rest (a pending navigation takes over)
            g_img_next = -1; U.loading = 0; status("Stopped.");
            resp_free(&r);
            relayout();
            return;
        }
        resp_free(&r);
        return;
    }
    char err[128];
    uint32_t *px; int w, h;
    if (g_img_bytes > IMG_BUDGET) { im->state = 3; resp_free(&r); return; }
    if (image_decode(r.body.p, r.body.len, U.lay.bg, &px, &w, &h, err, sizeof(err)) == 0) {
        size_t bytes = (size_t)w * (size_t)h * 4;
        if (g_img_bytes + bytes > IMG_BUDGET) { free(px); im->state = 3; }
        else { im->px = px; im->w = w; im->h = h; im->state = 2; g_img_bytes += bytes; }
    } else im->state = 3;
    resp_free(&r);
    // re-layout now and then (every picture may change the page)
    g_need_layout = 1;
    if (smol_ticks_ms() - g_last_layout > 400) relayout();
    else wm_invalidate(U.win);
}

// ---------------------------------------------------------------
// Forms
// ---------------------------------------------------------------
static void form_add(buf_t *b, int multipart, const char *boundary, const char *name, const char *value) {
    if (multipart) {
        buf_printf(b, "--%s\r\nContent-Disposition: form-data; name=\"", boundary);
        for (const char *p = name; *p; p++) buf_putc(b, *p == '"' ? '\'' : (*p == '\r' || *p == '\n') ? ' ' : *p);
        buf_puts(b, "\"\r\n\r\n");
        for (const char *p = value; *p; p++) { if (*p == '\n' && (p == value || p[-1] != '\r')) buf_putc(b, '\r'); buf_putc(b, *p); }
        buf_puts(b, "\r\n");
        return;
    }
    if (b->len) buf_putc(b, '&');
    url_encode(b, name);
    buf_putc(b, '=');
    url_encode(b, value);
}

static void submit_form(int form, int submitter) {
    doc_t *d = U.doc;
    if (!d || form < 0 || form >= d->nform) return;
    form_t *f = &d->form[form];
    char boundary[48];
    uint32_t rnd[2];
    smol_random(rnd, sizeof(rnd));
    snprintf(boundary, sizeof(boundary), "----SmolOSFormBoundary%08x%08x", rnd[0], rnd[1]);
    int mp = f->post && f->multipart;
    buf_t b = {0};
    for (int i = 0; i < d->nctl; i++) {
        control_t *c = &d->ctl[i];
        if (c->form != form || c->disabled) continue;
        if (!c->name[0] && c->type != C_IMAGE) continue;
        const char *v = c->value ? c->value : "";
        switch (c->type) {
        case C_TEXT: case C_PASSWORD: case C_HIDDEN: case C_TEXTAREA: form_add(&b, mp, boundary, c->name, v); break;
        case C_CHECKBOX: case C_RADIO: if (c->checked) form_add(&b, mp, boundary, c->name, v); break;
        case C_SELECT: if (c->nopt) form_add(&b, mp, boundary, c->name, c->opt_value[c->sel]); break;
        case C_SUBMIT: if (i == submitter) form_add(&b, mp, boundary, c->name, v); break;
        case C_IMAGE:
            if (i == submitter) {
                char nx[160];
                snprintf(nx, sizeof(nx), "%s%sx", c->name, c->name[0] ? "." : ""); form_add(&b, mp, boundary, nx, "1");
                snprintf(nx, sizeof(nx), "%s%sy", c->name, c->name[0] ? "." : ""); form_add(&b, mp, boundary, nx, "1");
            }
            break;
        default: break;
        }
    }
    if (mp) buf_printf(&b, "--%s--\r\n", boundary);
    buf_put(&b, "", 0);
    if (f->post) {
        char ct[128];
        if (mp) snprintf(ct, sizeof(ct), "multipart/form-data; boundary=%s", boundary);
        else snprintf(ct, sizeof(ct), "application/x-www-form-urlencoded");
        nav_request(f->action, NAV_PUSH, ct, b.p, b.len);
    } else {
        char url[URL_MAX];
        snprintf(url, sizeof(url), "%s", f->action);
        char *q = strchr(url, '?'); if (q) *q = 0;
        size_t l = strlen(url);
        snprintf(url + l, sizeof(url) - l, "?%s", (char *)b.p);
        nav_request(url, NAV_PUSH, 0, 0, 0);
    }
    buf_free(&b);
    status("Sending the form...");
}

static void reset_form(int form) {
    doc_t *d = U.doc;
    for (int i = 0; i < d->nctl; i++) {
        control_t *c = &d->ctl[i];
        if (c->form != form) continue;
        c->checked = c->initial_checked;
        c->sel = c->initial_sel;
        if (c->type == C_TEXT || c->type == C_PASSWORD || c->type == C_TEXTAREA) {
            free(c->value);
            size_t l = strlen(c->initial ? c->initial : "");
            c->value = (char *)malloc(l + 64);
            if (c->value) { memcpy(c->value, c->initial ? c->initial : "", l + 1); c->value_cap = l + 64; }
            c->cursor = 0; c->scroll = 0;
        }
    }
}

// the form's first submit button (Enter in a text field)
static int default_submit(int form) {
    for (int i = 0; i < U.doc->nctl; i++) if (U.doc->ctl[i].form == form && (U.doc->ctl[i].type == C_SUBMIT || U.doc->ctl[i].type == C_IMAGE)) return i;
    return -1;
}

static void activate_control(int i) {
    control_t *c = &U.doc->ctl[i];
    if (c->disabled) return;
    switch (c->type) {
    case C_CHECKBOX: c->checked = !c->checked; break;
    case C_RADIO:
        for (int k = 0; k < U.doc->nctl; k++) {
            control_t *o = &U.doc->ctl[k];
            if (o->type == C_RADIO && o->form == c->form && !strcmp(o->name, c->name)) o->checked = 0;
        }
        c->checked = 1;
        break;
    case C_SUBMIT: case C_IMAGE: if (c->form >= 0) submit_form(c->form, i); break;
    case C_RESET: if (c->form >= 0) reset_form(c->form); break;
    case C_SELECT: U.select_open = U.select_open == i ? -1 : i; U.select_hover = c->sel; break;
    default: break;
    }
    wm_invalidate(U.win);
}

static void edit_insert(control_t *c, char ch) {
    if (c->readonly || c->disabled) return;
    size_t len = strlen(c->value ? c->value : "");
    if ((int)len >= c->maxlen) return;
    if (len + 2 > c->value_cap) {
        size_t nc = c->value_cap * 2 + 64;
        char *nv = (char *)realloc(c->value, nc);
        if (!nv) return;
        c->value = nv; c->value_cap = nc;
    }
    if (c->cursor > (int)len) c->cursor = (int)len;
    memmove(c->value + c->cursor + 1, c->value + c->cursor, len - (size_t)c->cursor + 1);
    c->value[c->cursor++] = ch;
}
static void edit_delete(control_t *c, int before) {
    if (c->readonly || c->disabled || !c->value) return;
    int len = (int)strlen(c->value);
    int at = before ? c->cursor - 1 : c->cursor;
    if (at < 0 || at >= len) return;
    memmove(c->value + at, c->value + at + 1, (size_t)(len - at));
    if (before) c->cursor--;
}

// ---------------------------------------------------------------
// Hit testing / focus
// ---------------------------------------------------------------
static int box_at(int px, int py) {
    for (int i = U.lay.nbox - 1; i >= 0; i--) {
        const box_t *b = &U.lay.box[i];
        if (b->kind == B_RECT || b->kind == B_FRAME || b->kind == B_HR) continue;
        int slack = b->kind == B_TEXT ? 2 : 0;
        if (px >= b->x && px < b->x + b->w && py >= b->y - slack && py < b->y + b->h + slack) return i;
    }
    return -1;
}
static void ensure_visible(const box_t *b) {
    rect_t v; ui_view(&v);
    if (b->y < U.scroll + 4) U.scroll = b->y - 20;
    else if (b->y + b->h > U.scroll + v.h - 4) U.scroll = b->y + b->h - v.h + 20;
    clamp_scroll();
}
static int link_url(int link, char *out, size_t cap) {
    if (!U.doc || link < 0 || link >= U.lay.nlinks) return -1;
    return url_resolve(U.doc->base, U.lay.links[link].href, out, cap);
}

// Tab: address bar -> links and fields in page order -> address bar
static void focus_next(int dir) {
    int n = U.lay.nbox;
    int cur = -1;
    if (U.focus == FOC_CTL || U.focus == FOC_LINK) {
        for (int i = 0; i < n; i++) {
            const box_t *b = &U.lay.box[i];
            if ((U.focus == FOC_CTL && b->kind == B_CONTROL && b->ref == U.focus_ctl) || (U.focus == FOC_LINK && b->link == U.focus_link && b->link >= 0)) { cur = i; break; }
        }
    }
    int i = cur < 0 ? (dir > 0 ? 0 : n - 1) : cur + dir;
    int last_link = U.focus == FOC_LINK ? U.focus_link : -1;
    for (; i >= 0 && i < n; i += dir) {
        const box_t *b = &U.lay.box[i];
        if (b->kind == B_CONTROL && !(U.doc->ctl[b->ref].disabled) && U.doc->ctl[b->ref].type != C_HIDDEN) {
            if (U.focus == FOC_CTL && b->ref == U.focus_ctl) continue;
            U.focus = FOC_CTL; U.focus_ctl = b->ref; ensure_visible(b); wm_invalidate(U.win); return;
        }
        if (b->link >= 0 && b->link != last_link && (b->kind == B_TEXT || b->kind == B_IMAGE)) {
            U.focus = FOC_LINK; U.focus_link = b->link; ensure_visible(b);
            char u[URL_MAX];
            if (link_url(b->link, u, sizeof(u)) == 0) snprintf(U.hover, sizeof(U.hover), "%s", u);
            wm_invalidate(U.win);
            return;
        }
    }
    U.focus = FOC_ADDR; U.addr_all = 1; U.hover[0] = 0;
    wm_invalidate(U.win);
}

static void follow_link(int link, int download) {
    char u[URL_MAX];
    if (link_url(link, u, sizeof(u)) != 0) return;
    nav_request(u, NAV_PUSH | (download ? NAV_DOWNLOAD : 0), 0, 0, 0);
}

// ---------------------------------------------------------------
// Events
// ---------------------------------------------------------------
static void scroll_by(int dy) { U.scroll += dy; clamp_scroll(); wm_invalidate(U.win); }

static void go_address(void) {
    char url[URL_MAX];
    url_fixup(U.addr, url, sizeof(url));
    U.focus = FOC_PAGE;
    g_refreshes = 0;
    nav_request(url, NAV_PUSH, 0, 0, 0);
}

static void toolbar_action(int id) {
    switch (id) {
    case BTN_BACK: go_hist(-1); break;
    case BTN_FWD: go_hist(1); break;
    case BTN_RELOAD:
        if (U.loading) { g_abort = 1; g_img_next = -1; U.loading = 0; status("Stopped."); }
        else if (U.url[0]) { http_drop_idle(); nav_request(U.view_source ? U.addr : U.url, NAV_RELOAD | NAV_REPLACE, 0, 0, 0); }
        break;
    case BTN_HOME: nav_request("about:home", NAV_PUSH, 0, 0, 0); break;
    case BTN_GO: go_address(); break;
    case BTN_LOCK: {
        char msg[480];
        if (U.secure) snprintf(msg, sizeof(msg), "%s\n\n%s", U.secure == 1 ? "The connection to this site is encrypted and its certificate is trusted." :
                               "The connection is encrypted, but you accepted a certificate this computer does not trust.", g_tls_desc);
        else if (!strncmp(U.url, "http:", 5)) snprintf(msg, sizeof(msg), "This page came over plain http: anyone on the network path can read or change it. Do not type passwords here.");
        else snprintf(msg, sizeof(msg), "This page is on this computer (%s).", U.url);
        wm_msgbox("Page information", msg);
        break;
    }
    }
    wm_invalidate(U.win);
}

static int in_rect(rect_t r, int x, int y) { return x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h; }

// the open drop-down: its rectangle and first option
static int select_list(rect_t *r, int *first, int *count) {
    if (U.select_open < 0 || !U.doc) return 0;
    rect_t v; ui_view(&v);
    for (int i = 0; i < U.lay.nbox; i++) {
        const box_t *b = &U.lay.box[i];
        if (b->kind != B_CONTROL || b->ref != U.select_open) continue;
        control_t *c = &U.doc->ctl[b->ref];
        int n = c->nopt > 15 ? 15 : c->nopt;
        int f = c->sel - 7; if (f + n > c->nopt) f = c->nopt - n; if (f < 0) f = 0;
        r->x = v.x + b->x; r->y = v.y + b->y - U.scroll + b->h; r->w = b->w; r->h = n * 14 + 2;
        *first = f; *count = n;
        return 1;
    }
    return 0;
}

static void mouse_down(int x, int y, int button) {
    rect_t lr; int lf, ln;
    if (select_list(&lr, &lf, &ln)) {
        if (in_rect(lr, x, y)) {
            int k = (y - lr.y - 1) / 14;
            if (k >= 0 && k < ln) U.doc->ctl[U.select_open].sel = lf + k;
        }
        U.select_open = -1;
        wm_invalidate(U.win);
        return;
    }
    if (y < TB_H) {
        for (int id = BTN_BACK; id < BTN__N; id++) {
            rect_t r = ui_button(id);
            if (!in_rect(r, x, y)) continue;
            if (id == BTN_ADDR) {
                if (U.focus != FOC_ADDR) { U.focus = FOC_ADDR; U.addr_all = 1; U.addr_cur = (int)strlen(U.addr); }
                else { U.addr_all = 0; U.addr_cur = U.addr_off + (x - r.x - 4 + 4) / 8; if (U.addr_cur > (int)strlen(U.addr)) U.addr_cur = (int)strlen(U.addr); }
            } else if (button == 1) U.pressed = id;
            wm_invalidate(U.win);
            return;
        }
        return;
    }
    rect_t tr, th;
    ui_scrollbar(&tr, &th);
    if (in_rect(tr, x, y)) {
        rect_t v; ui_view(&v);
        if (in_rect(th, x, y)) { U.drag_thumb = 1; U.drag_off = y - th.y; }
        else if (y < th.y) scroll_by(-(v.h - 30));
        else scroll_by(v.h - 30);
        wm_invalidate(U.win);
        return;
    }
    rect_t v; ui_view(&v);
    if (!in_rect(v, x, y) || !U.doc) return;
    int px = x - v.x, py = y - v.y + U.scroll;
    int bi = box_at(px, py);
    if (U.focus == FOC_ADDR) { snprintf(U.addr, sizeof(U.addr), "%s%s", U.view_source ? "view-source:" : "", U.url); U.addr_cur = (int)strlen(U.addr); }
    U.focus = FOC_PAGE;
    if (bi < 0) { wm_invalidate(U.win); return; }
    const box_t *b = &U.lay.box[bi];
    if (b->kind == B_CONTROL) {
        control_t *c = &U.doc->ctl[b->ref];
        U.focus = FOC_CTL; U.focus_ctl = b->ref;
        if (c->type == C_TEXT || c->type == C_PASSWORD) {
            int pos = c->scroll + (px - b->x - 4 + 4) / 8;
            int len = (int)strlen(c->value ? c->value : "");
            c->cursor = pos < 0 ? 0 : pos > len ? len : pos;
        } else if (c->type == C_TEXTAREA) {
            int cols = (b->w - 20) / 8; if (cols < 1) cols = 1;
            static int starts[4096]; int n;
            textarea_lines(c, cols, starts, 4096, &n);
            int line = c->scroll + (py - b->y - 4) / 11;
            if (line >= n) line = n - 1;
            if (line < 0) line = 0;
            int len = (int)strlen(c->value ? c->value : "");
            int end = line + 1 < n ? starts[line + 1] - 1 : len;
            int pos = starts[line] + (px - b->x - 4 + 4) / 8;
            c->cursor = pos > end ? end : pos;
        } else if (button == 1) activate_control(b->ref);
        wm_invalidate(U.win);
        return;
    }
    if (b->link >= 0) {
        if (button == 2) {
            char u[URL_MAX];
            if (link_url(b->link, u, sizeof(u)) == 0) { status("Saving %s ...", u); nav_request(u, NAV_DOWNLOAD, 0, 0, 0); }
        } else follow_link(b->link, 0);
        return;
    }
    if (b->kind == B_IMAGE && button == 2 && b->ref >= 0 && b->ref < U.doc->nimg) {
        nav_request(U.doc->img[b->ref].src, NAV_DOWNLOAD, 0, 0, 0);
        return;
    }
    wm_invalidate(U.win);
}

static void mouse_up(int x, int y) {
    if (U.pressed) {
        int id = U.pressed;
        U.pressed = 0;
        if (in_rect(ui_button(id), x, y)) toolbar_action(id);
        wm_invalidate(U.win);
    }
    U.drag_thumb = 0;
}

static void mouse_move(int x, int y, int buttons) {
    if (U.drag_thumb && (buttons & 1)) {
        rect_t tr, th; ui_scrollbar(&tr, &th);
        int maxs = ui_max_scroll();
        int range = tr.h - th.h;
        if (range > 0) { U.scroll = (int)((int64_t)(y - U.drag_off - tr.y) * maxs / range); clamp_scroll(); wm_invalidate(U.win); }
        return;
    }
    if (U.drag_thumb) U.drag_thumb = 0;
    rect_t lr; int lf, ln;
    if (select_list(&lr, &lf, &ln)) {
        if (in_rect(lr, x, y)) { int k = (y - lr.y - 1) / 14; if (k >= 0 && k < ln && U.select_hover != lf + k) { U.select_hover = lf + k; wm_invalidate(U.win); } }
        return;
    }
    rect_t v; ui_view(&v);
    char h[URL_MAX] = "";
    if (in_rect(v, x, y) && U.doc) {
        int bi = box_at(x - v.x, y - v.y + U.scroll);
        if (bi >= 0 && U.lay.box[bi].link >= 0) link_url(U.lay.box[bi].link, h, sizeof(h));
    }
    if (strcmp(h, U.hover)) { snprintf(U.hover, sizeof(U.hover), "%s", h); wm_invalidate(U.win); }
}

static void key_addr(int ch) {
    int len = (int)strlen(U.addr);
    if (U.addr_all && ch >= 32 && ch < 127) { U.addr[0] = 0; len = 0; U.addr_cur = 0; U.addr_off = 0; }
    if (U.addr_all && (ch == KEY_BACKSPACE || ch == KEY_DELETE)) { U.addr[0] = 0; U.addr_cur = 0; U.addr_off = 0; U.addr_all = 0; return; }
    if (ch != KEY_ENTER) U.addr_all = 0;
    switch (ch) {
    case KEY_ENTER: go_address(); return;
    case KEY_LEFT: if (U.addr_cur > 0) U.addr_cur--; return;
    case KEY_RIGHT: if (U.addr_cur < len) U.addr_cur++; return;
    case KEY_HOME: U.addr_cur = 0; return;
    case KEY_END: U.addr_cur = len; return;
    case KEY_BACKSPACE: if (U.addr_cur > 0) { memmove(U.addr + U.addr_cur - 1, U.addr + U.addr_cur, (size_t)(len - U.addr_cur + 1)); U.addr_cur--; } return;
    case KEY_DELETE: if (U.addr_cur < len) memmove(U.addr + U.addr_cur, U.addr + U.addr_cur + 1, (size_t)(len - U.addr_cur)); return;
    }
    if (ch >= 32 && ch < 127 && len + 1 < (int)sizeof(U.addr)) {
        memmove(U.addr + U.addr_cur + 1, U.addr + U.addr_cur, (size_t)(len - U.addr_cur + 1));
        U.addr[U.addr_cur++] = (char)ch;
    }
}

static void key_control(int ch) {
    control_t *c = &U.doc->ctl[U.focus_ctl];
    int len = (int)strlen(c->value ? c->value : "");
    switch (c->type) {
    case C_TEXT: case C_PASSWORD:
        if (ch == KEY_ENTER) { if (c->form >= 0) submit_form(c->form, default_submit(c->form)); return; }
        if (ch == KEY_LEFT) { if (c->cursor > 0) c->cursor--; return; }
        if (ch == KEY_RIGHT) { if (c->cursor < len) c->cursor++; return; }
        if (ch == KEY_HOME) { c->cursor = 0; return; }
        if (ch == KEY_END) { c->cursor = len; return; }
        if (ch == KEY_BACKSPACE) { edit_delete(c, 1); return; }
        if (ch == KEY_DELETE) { edit_delete(c, 0); return; }
        if (ch >= 32 && ch < 127) edit_insert(c, (char)ch);
        return;
    case C_TEXTAREA: {
        int w = 0, h = 0;
        layout_control_size(U.doc, c, &w, &h);
        int cols = (w - 20) / 8; if (cols < 1) cols = 1;
        static int starts[4096]; int n;
        textarea_lines(c, cols, starts, 4096, &n);
        int line = 0;
        for (int i = 0; i < n; i++) if (starts[i] <= c->cursor) line = i;
        int col = c->cursor - starts[line];
        if (ch == KEY_UP || ch == KEY_DOWN) {
            int nl = line + (ch == KEY_UP ? -1 : 1);
            if (nl < 0 || nl >= n) return;
            int end = nl + 1 < n ? starts[nl + 1] - 1 : len;
            int pos = starts[nl] + col;
            c->cursor = pos > end ? end : pos;
            return;
        }
        if (ch == KEY_ENTER) { edit_insert(c, '\n'); return; }
        if (ch == KEY_LEFT) { if (c->cursor > 0) c->cursor--; return; }
        if (ch == KEY_RIGHT) { if (c->cursor < len) c->cursor++; return; }
        if (ch == KEY_HOME) { c->cursor = starts[line]; return; }
        if (ch == KEY_END) { c->cursor = line + 1 < n ? starts[line + 1] - 1 : len; if (c->cursor < starts[line]) c->cursor = starts[line]; return; }
        if (ch == KEY_BACKSPACE) { edit_delete(c, 1); return; }
        if (ch == KEY_DELETE) { edit_delete(c, 0); return; }
        if (ch >= 32 && ch < 127) edit_insert(c, (char)ch);
        return;
    }
    case C_SELECT:
        if (U.select_open == U.focus_ctl) {
            if (ch == KEY_UP && U.select_hover > 0) U.select_hover--;
            else if (ch == KEY_DOWN && U.select_hover < c->nopt - 1) U.select_hover++;
            else if (ch == KEY_ENTER || ch == ' ') { c->sel = U.select_hover; U.select_open = -1; }
            return;
        }
        if (ch == KEY_UP && c->sel > 0) c->sel--;
        else if (ch == KEY_DOWN && c->sel < c->nopt - 1) c->sel++;
        else if (ch == KEY_ENTER || ch == ' ') activate_control(U.focus_ctl);
        return;
    default:
        if (ch == ' ' || ch == KEY_ENTER) activate_control(U.focus_ctl);
        return;
    }
}

static void key_page(int ch) {
    rect_t v; ui_view(&v);
    switch (ch) {
    case KEY_UP: scroll_by(-36); break;
    case KEY_DOWN: scroll_by(36); break;
    case KEY_PGUP: scroll_by(-(v.h - 36)); break;
    case KEY_PGDN: case ' ': scroll_by(v.h - 36); break;
    case KEY_HOME: U.scroll = 0; wm_invalidate(U.win); break;
    case KEY_END: U.scroll = ui_max_scroll(); wm_invalidate(U.win); break;
    case KEY_BACKSPACE: go_hist(-1); break;
    case KEY_ENTER: if (U.focus == FOC_LINK) follow_link(U.focus_link, 0); break;
    }
}

static void key(int ch) {
    if (ch == KEY_ESC) {
        if (U.select_open >= 0) U.select_open = -1;
        else if (U.loading) toolbar_action(BTN_RELOAD);
        else if (U.focus == FOC_ADDR) { snprintf(U.addr, sizeof(U.addr), "%s", U.url); U.addr_cur = (int)strlen(U.addr); U.focus = FOC_PAGE; }
        else U.focus = FOC_PAGE;
        wm_invalidate(U.win);
        return;
    }
    if (ch == KEY_TAB) { focus_next(1); return; }
    if (U.focus == FOC_ADDR) key_addr(ch);
    else if (U.focus == FOC_CTL && U.doc && U.focus_ctl >= 0 && U.focus_ctl < U.doc->nctl) key_control(ch);
    else key_page(ch);
    wm_invalidate(U.win);
}

static int on_event(window_t *w, wm_msg_t *m) {
    switch (m->type) {
    case WM_EVT_PAINT: {
        rect_t v; ui_view(&v);
        if (U.doc && v.w != U.lay_w) relayout();
        clamp_scroll();
        paint_window();
        return 0;
    }
    case WM_EVT_CLOSE:
        g_quit = 1; g_abort = 1;
        return 1;                    // the main loop closes the window when loading has stopped
    case WM_EVT_MOUSE_DOWN: mouse_down(m->x - w->cx, m->y - w->cy, m->button); return 0;
    case WM_EVT_MOUSE_UP: mouse_up(m->x - w->cx, m->y - w->cy); return 0;
    case WM_EVT_MOUSE_MOVE: mouse_move(m->x - w->cx, m->y - w->cy, m->button); return 0;
    case WM_EVT_KEY: key((unsigned char)m->ch); return 0;
    case WM_EVT_TIMER: return 0;
    default: return 0;
    }
}

int main(int argc, char **argv) {
    memset(&U, 0, sizeof(U));
    U.select_open = -1; U.focus_ctl = -1; U.focus_link = -1;
    int sw = (int)gfx_w(), sh = (int)gfx_h();
    int ww = sw >= 1000 ? 860 : sw - 40, wh = sh >= 740 ? 640 : sh - 60;
    U.win = wm_create("Web Browser", (sw - ww) / 2, (sh - wh - 30) / 2, ww, wh, COL_WHITE, on_event, &U);
    if (!U.win) { kprintf("[browser] cannot create the window\n"); return 1; }
    snprintf(U.status, sizeof(U.status), "Ready");
    // an address or a file from the command line (Explorer, Run, Terminal)
    char start[URL_MAX];
    if (argc > 1) {
        char joined[URL_MAX] = "";
        for (int i = 1; i < argc; i++) { size_t l = strlen(joined); snprintf(joined + l, sizeof(joined) - l, "%s%s", i > 1 ? " " : "", argv[i]); }
        url_fixup(joined, start, sizeof(start));
        U.focus = FOC_PAGE;
    } else {
        snprintf(start, sizeof(start), "about:home");
        U.focus = FOC_ADDR; U.addr_all = 1;
    }
    kprintf("[browser] start %s\n", start);
    nav_request(start, NAV_PUSH, 0, 0, 0);
    for (;;) {
        if (g_quit) break;
        if (g_nav.pending) { do_navigate(); continue; }
        if (g_img_next >= 0) { load_next_image(); continue; }
        if (g_refresh_at && smol_ticks_ms() >= g_refresh_at) {
            g_refresh_at = 0;
            nav_request(g_refresh_url, NAV_REPLACE, 0, 0, 0);
            continue;
        }
        if (g_need_layout) relayout();
        app_pump(1);
    }
    kprintf("[browser] window closed\n");
    http_drop_idle();
    cookies_clear();
    if (U.doc) doc_free(U.doc);
    layout_free(&U.lay);
    wm_close(U.win);
    return 0;
}
