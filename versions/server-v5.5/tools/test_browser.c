// SmolOS Web Browser — host test driver (see tools/test_browser.sh).
//
//   test_browser fetch <url> [width]   load a page (http/https/file/data),
//                                      lay it out, print it as text
//   test_browser html <file> [width]   the same for a local HTML file
//   test_browser unit                  URL / cookie / entity / gzip checks
//   test_browser fuzz <iterations> <seed files...>
//                                      mutate the seeds and feed them to the
//                                      HTML parser + layout, URL resolver,
//                                      cookie parser, gunzip and picture
//                                      decoder (build with ASan/UBSan)
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../user/browser/browser.h"

extern int host_verbose;
static int g_fail, g_checks;

#define CHECK(cond, ...) do { g_checks++; if (!(cond)) { g_fail++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static int cmp_box(const void *a, const void *b) {
    const box_t *x = *(const box_t * const *)a, *y = *(const box_t * const *)b;
    if (x->y != y->y) return x->y - y->y;
    return x->x - y->x;
}

static void dump(doc_t *d, int width) {
    layout_t lay;
    memset(&lay, 0, sizeof(lay));
    // pretend every picture is loaded at 32x32 to exercise that path too
    layout_doc(d, width, &lay);
    printf("title: %s\nlayout: %dx%d, %d boxes, %d links, %d anchors, %d controls, %d forms, %d images%s\n",
           d->title, lay.width, lay.height, lay.nbox, lay.nlinks, lay.nanch, d->nctl, d->nform, d->nimg, lay.overflow ? " (OVERFLOW)" : "");
    box_t **v = (box_t **)malloc(sizeof(box_t *) * (size_t)(lay.nbox + 1));
    int n = 0;
    for (int i = 0; i < lay.nbox; i++) v[n++] = &lay.box[i];
    qsort(v, (size_t)n, sizeof(box_t *), cmp_box);
    int lasty = -1000;
    int col = 0;
    for (int i = 0; i < n; i++) {
        box_t *b = v[i];
        if (b->y > lasty + 3) { if (lasty >= 0) printf("\n"); printf("%5d|", b->y); lasty = b->y; col = 0; }
        int want = b->x / 8;
        while (col < want) { putchar(' '); col++; }
        switch (b->kind) {
        case B_TEXT:
            for (int k = 0; k < b->len; k++) { char c = b->text[k]; putchar(c == '\x1F' ? ' ' : (c < 32 ? ' ' : c)); }
            col += b->len;
            break;
        case B_IMAGE: printf("[img %dx%d]", b->w, b->h); col += 12; break;
        case B_CONTROL: printf("[ctl %d]", b->ref); col += 7; break;
        case B_HR: printf("-----"); col += 5; break;
        case B_BULLET: printf("*"); col++; break;
        default: break;
        }
    }
    printf("\n");
    for (int i = 0; i < lay.nlinks && i < 20; i++) printf("link %d: %s\n", i, lay.links[i].href);
    free(v);
    layout_free(&lay);
}

static int cmd_fetch(const char *url, int width) {
    host_verbose = 1;
    fetch_opts_t o;
    memset(&o, 0, sizeof(o));
    o.method = "GET";
    o.allow_download = 1;
    resp_t r;
    int rc = fetch(url, &o, &r);
    printf("rc=%d status=%d url=%s ctype=%s charset=%s len=%zu secure=%d\n", rc, r.status, r.url, r.ctype, r.charset, r.body.len, r.secure);
    if (r.secure || tls_last.text[0]) printf("tls: %s %s cn=%s err=%d cert_err=%d text=%s\n", tls_last.version, tls_last.suite, tls_last.subject, tls_last.bearssl_err, tls_last.cert_error, tls_last.text);
    if (rc) { printf("error(kind %d): %s\n", r.err_kind, r.err); resp_free(&r); return 1; }
    if (r.is_download) { printf("download: %s (%llu bytes)\n", r.download_path, (unsigned long long)r.download_size); resp_free(&r); http_drop_idle(); return 0; }
    if (!strncmp(r.ctype, "image/", 6)) {
        uint32_t *px; int w, h; char err[128];
        int ir = image_decode(r.body.p, r.body.len, 0xFFFFFF, &px, &w, &h, err, sizeof(err));
        printf("image: rc=%d %dx%d %s\n", ir, w, h, ir ? err : "");
        free(px);
    } else {
        int latin1 = !strcmp(r.charset, "iso-8859-1") || !strcmp(r.charset, "windows-1252");
        doc_t *d = html_parse((const char *)r.body.p, r.body.len, r.url, latin1, strcmp(r.ctype, "text/html") && strcmp(r.ctype, "application/xhtml+xml"));
        dump(d, width);
        doc_free(d);
    }
    resp_free(&r);
    http_drop_idle();
    return 0;
}

static char *read_file(const char *path, size_t *n) {
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    fseek(f, 0, SEEK_END);
    long l = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *b = (char *)malloc((size_t)l + 1);
    if (fread(b, 1, (size_t)l, f) != (size_t)l) { fclose(f); free(b); return 0; }
    fclose(f);
    b[l] = 0;
    *n = (size_t)l;
    return b;
}

static void unit(void) {
    char out[URL_MAX];
    struct { const char *base, *ref, *want; } rt[] = {
        // RFC 3986 section 5.4.1 normal examples (base http://a/b/c/d;p?q)
        { "http://a/b/c/d;p?q", "g", "http://a/b/c/g" },
        { "http://a/b/c/d;p?q", "./g", "http://a/b/c/g" },
        { "http://a/b/c/d;p?q", "g/", "http://a/b/c/g/" },
        { "http://a/b/c/d;p?q", "/g", "http://a/g" },
        { "http://a/b/c/d;p?q", "//g", "http://g/" },
        { "http://a/b/c/d;p?q", "?y", "http://a/b/c/d;p?y" },
        { "http://a/b/c/d;p?q", "g?y", "http://a/b/c/g?y" },
        { "http://a/b/c/d;p?q", "#s", "http://a/b/c/d;p?q#s" },
        { "http://a/b/c/d;p?q", "g#s", "http://a/b/c/g#s" },
        { "http://a/b/c/d;p?q", "g?y#s", "http://a/b/c/g?y#s" },
        { "http://a/b/c/d;p?q", ";x", "http://a/b/c/;x" },
        { "http://a/b/c/d;p?q", "g;x", "http://a/b/c/g;x" },
        { "http://a/b/c/d;p?q", "", "http://a/b/c/d;p?q" },
        { "http://a/b/c/d;p?q", ".", "http://a/b/c/" },
        { "http://a/b/c/d;p?q", "./", "http://a/b/c/" },
        { "http://a/b/c/d;p?q", "..", "http://a/b/" },
        { "http://a/b/c/d;p?q", "../", "http://a/b/" },
        { "http://a/b/c/d;p?q", "../g", "http://a/b/g" },
        { "http://a/b/c/d;p?q", "../..", "http://a/" },
        { "http://a/b/c/d;p?q", "../../", "http://a/" },
        { "http://a/b/c/d;p?q", "../../g", "http://a/g" },
        // abnormal examples
        { "http://a/b/c/d;p?q", "../../../g", "http://a/g" },
        { "http://a/b/c/d;p?q", "../../../../g", "http://a/g" },
        { "http://a/b/c/d;p?q", "/./g", "http://a/g" },
        { "http://a/b/c/d;p?q", "/../g", "http://a/g" },
        { "http://a/b/c/d;p?q", "g.", "http://a/b/c/g." },
        { "http://a/b/c/d;p?q", ".g", "http://a/b/c/.g" },
        { "http://a/b/c/d;p?q", "g..", "http://a/b/c/g.." },
        { "http://a/b/c/d;p?q", "..g", "http://a/b/c/..g" },
        { "http://a/b/c/d;p?q", "./../g", "http://a/b/g" },
        { "http://a/b/c/d;p?q", "./g/.", "http://a/b/c/g/" },
        { "http://a/b/c/d;p?q", "g/./h", "http://a/b/c/g/h" },
        { "http://a/b/c/d;p?q", "g/../h", "http://a/b/c/h" },
        { "http://a/b/c/d;p?q", "g;x=1/./y", "http://a/b/c/g;x=1/y" },
        { "http://a/b/c/d;p?q", "g;x=1/../y", "http://a/b/c/y" },
        { "http://a/b/c/d;p?q", "g?y/./x", "http://a/b/c/g?y/./x" },
        { "http://a/b/c/d;p?q", "g?y/../x", "http://a/b/c/g?y/../x" },
        { "http://a/b/c/d;p?q", "g#s/./x", "http://a/b/c/g#s/./x" },
        { "http://a/b/c/d;p?q", "http:g", "http://g/" },
        // browser specifics
        { "https://Example.COM:443/x", "y z", "https://example.com/y%20z" },
        { "http://h:8080/a/b", "c", "http://h:8080/a/c" },
        { "http://user:pw@h/a", "/b", "http://h/b" },
        { "http://h/a", "mailto:x@y", "mailto:x@y" },
        { "http://h/a", "  /b\n\t ", "http://h/b" },
        { "file:///C:/www/index.html", "img/a.png", "file:///C:/www/img/a.png" },
        { "file:///C:/www/", "../system/x", "file:///C:/system/x" },
        { "http://h/a", "HTTPS://Other/", "https://other/" },
    };
    for (size_t i = 0; i < sizeof(rt) / sizeof(rt[0]); i++) {
        int r = url_resolve(rt[i].base, rt[i].ref, out, sizeof(out));
        CHECK(r == 0 && !strcmp(out, rt[i].want), "resolve(%s, \"%s\") = \"%s\", want \"%s\"", rt[i].base, rt[i].ref, out, rt[i].want);
    }
    struct { const char *in, *want; } fx[] = {
        { "example.com", "http://example.com" }, { "localhost:8080", "http://localhost:8080" },
        { "https://x.org/a", "https://x.org/a" }, { "C:\\www\\index.html", "file:///C:/www/index.html" },
        { "router", "http://router/" }, { "hello world", "https://html.duckduckgo.com/html/?q=hello+world" },
        { "about:home", "about:home" }, { "10.0.2.2:18080/x", "http://10.0.2.2:18080/x" },
    };
    for (size_t i = 0; i < sizeof(fx) / sizeof(fx[0]); i++) {
        url_fixup(fx[i].in, out, sizeof(out));
        CHECK(!strcmp(out, fx[i].want), "fixup(\"%s\") = \"%s\", want \"%s\"", fx[i].in, out, fx[i].want);
    }
    url_t u;
    {   // v5.4: "always trust" is a pin for one host in the user's folder, never a new authority
        char dir[] = "/tmp/pinsXXXXXX";
        if (mkdtemp(dir)) {
            setenv("BROWSER_PINS", dir, 1);
            static const uint8_t der[] = { 0x30, 0x03, 0x02, 0x01, 0x05 };
            CHECK(tls_trust_cert(der, sizeof(der), "server.lan") == 0, "pin saved");
            char path[600], text[300] = "";
            snprintf(path, sizeof(path), "%s/server.lan.pin", dir);
            FILE *f = fopen(path, "rb");
            if (f) { size_t n = fread(text, 1, sizeof(text) - 1, f); text[n] = 0; fclose(f); }
            const char *want = "host=server.lan\nsha256=";
            CHECK(!strncmp(text, want, strlen(want)) && strlen(text) == strlen(want) + 64 + 1, "pin file: %s", text);
            CHECK(tls_trust_cert(der, sizeof(der), "../../evil") == 0, "odd host name pinned");
            snprintf(path, sizeof(path), "%s/.._.._evil.pin", dir);
            f = fopen(path, "rb");
            CHECK(f != 0, "a host name cannot leave the pins folder");
            if (f) fclose(f);
            CHECK(tls_roots_extra() == 0, "a pin is not a trust anchor");
            unsetenv("BROWSER_PINS");
        }
    }
    CHECK(url_parse("http://[::1]/", &u) < 0, "IPv6 literal rejected");
    CHECK(url_parse("http://ho st/", &u) < 0, "space in host rejected");
    CHECK(url_parse("http://h:99999/", &u) < 0, "bad port rejected");
    CHECK(url_parse("javascript:alert(1)", &u) < 0, "javascript: not loadable");
    CHECK(url_parse("http://h/\r\nX-Injected: 1", &u) == 0 && !strchr(u.path, '\n') && !strchr(u.path, ' '), "no CR LF / spaces in request path: %s", u.path);
    char fn[128];
    CHECK(!strcmp(url_filename("http://h/dir/My%20File.tar.gz?x=1", fn, sizeof(fn)), "My_File.tar.gz"), "filename %s", fn);
    CHECK(!strcmp(url_filename("http://h/..%2F..%2Fsystem", fn, sizeof(fn)), "_._.._system"), "filename traversal %s", fn);
    CHECK(!strcmp(url_filename("http://h/", fn, sizeof(fn)), "download"), "filename empty %s", fn);

    // cookies
    url_t a, b, s2, o2;
    url_parse("http://www.example.com/shop/cart", &a);
    url_parse("http://example.com/", &b);
    url_parse("https://www.example.com/shop/", &s2);
    url_parse("http://evil.com/", &o2);
    cookies_clear();
    cookies_set(&a, "sid=abc; Path=/; HttpOnly");
    cookies_set(&a, "cart=1");                       // default path /shop
    cookies_set(&a, "wide=w; Domain=.example.com; Path=/");
    cookies_set(&a, "bad=1; Domain=evil.com");       // refused
    cookies_set(&a, "tld=1; Domain=com");            // refused
    cookies_set(&a, "sec=1; Secure");                // refused over http
    cookies_set(&s2, "sec2=1; Secure");
    char ck[1024];
    cookies_header(&a, ck, sizeof(ck));
    CHECK(strstr(ck, "sid=abc") && strstr(ck, "cart=1") && strstr(ck, "wide=w") && !strstr(ck, "bad") && !strstr(ck, "tld") && !strstr(ck, "sec"), "cookies for a: %s", ck);
    cookies_header(&b, ck, sizeof(ck));
    CHECK(!strcmp(ck, "wide=w"), "cookies for parent domain: %s", ck);
    cookies_header(&o2, ck, sizeof(ck));
    CHECK(!ck[0], "cookies for evil.com: %s", ck);
    cookies_header(&s2, ck, sizeof(ck));
    CHECK(strstr(ck, "sec2=1") != 0, "secure cookie over https: %s", ck);
    cookies_set(&a, "sid=gone; Path=/; Max-Age=0");
    cookies_set(&a, "wide=x; Domain=example.com; Path=/; Expires=Thu, 01 Jan 1970 00:00:00 GMT");
    cookies_header(&a, ck, sizeof(ck));
    CHECK(!strstr(ck, "sid") && !strstr(ck, "wide"), "deleted cookies: %s", ck);

    // entities / decoding
    char dec[256];
    decode_entities("a&amp;b&lt;&#65;&#x42;&copy;&nbsp;&bogus;&amp", 45, dec, sizeof(dec), 0);
    CHECK(!strcmp(dec, "a&b<AB(c)\x1F&bogus;&"), "entities: %s", dec);
    decode_entities("?a=1&copy=2&amp;x", 17, dec, sizeof(dec), 1);
    CHECK(!strcmp(dec, "?a=1&copy=2&x"), "attribute entities: %s", dec);
    decode_entities("caf\xC3\xA9 \xE2\x80\x9Cq\xE2\x80\x9D \xF0\x9F\x98\x80!", 19, dec, sizeof(dec), 0);
    CHECK(!strcmp(dec, "cafe \"q\" !"), "utf-8: %s", dec);
    decode_entities("\xC0\xAF\xED\xA0\x80", 5, dec, sizeof(dec), 0);
    CHECK(!strcmp(dec, "??"), "bad utf-8 (one ? per bad sequence): %s", dec);
    rgb_t col;
    CHECK(parse_color("#abc", &col) == 0 && col == 0xAABBCC, "#abc");
    CHECK(parse_color("rgb(1, 2,3)", &col) == 0 && col == 0x010203, "rgb()");
    CHECK(parse_color("Navy", &col) == 0 && col == 0x000080, "navy");
    CHECK(parse_color("bogus", &col) < 0, "bogus colour");

    // gzip: "hello\n" compressed by gzip -9
    static const uint8_t gz[] = { 0x1f,0x8b,0x08,0x00,0x00,0x00,0x00,0x00,0x02,0x03,0xcb,0x48,0xcd,0xc9,0xc9,0xe7,0x02,0x00,0x20,0x30,0x3a,0x36,0x06,0x00,0x00,0x00 };
    buf_t g = {0};
    CHECK(gunzip(gz, sizeof(gz), 0, 1 << 20, &g) == 0 && g.len == 6 && !memcmp(g.p, "hello\n", 6), "gunzip");
    buf_free(&g);
    CHECK(gunzip(gz, sizeof(gz), 0, 3, &g) != 0, "gunzip output limit");
    buf_free(&g);

    // HTML tree fix-ups
    const char *h = "<title>T &amp; t</title><p>one<p>two<ul><li>a<li>b</ul><table><td>x<td>y<tr><td colspan=2>z</table>"
                    "<form action=/s method=post><input name=q value=v><select name=s><option>1<option selected>2</select>"
                    "<textarea name=t>\nline</textarea><input type=submit></form><a href=x>link</a><img src=i.png alt=pic>";
    doc_t *d = html_parse(h, strlen(h), "http://h/dir/page", 0, 0);
    CHECK(d && !strcmp(d->title, "T & t"), "title %s", d ? d->title : "");
    CHECK(d->nctl == 4 && d->nform == 1 && d->nimg == 1, "controls %d forms %d images %d", d->nctl, d->nform, d->nimg);
    CHECK(d->nform == 1 && !strcmp(d->form[0].action, "http://h/s") && d->form[0].post, "form action %s", d->nform ? d->form[0].action : "");
    CHECK(d->nctl >= 3 && d->ctl[1].sel == 1 && !strcmp(d->ctl[2].value, "line"), "select / textarea state");
    CHECK(!strcmp(d->img[0].src, "http://h/dir/i.png"), "img src %s", d->img[0].src);
    dump(d, 640);
    doc_free(d);
    printf("unit: %d checks, %d failed\n", g_checks, g_fail);
}

// ---- mutation fuzzer ----
static uint64_t g_rng = 88172645463325252ULL;
static uint64_t rnd(void) { g_rng ^= g_rng << 13; g_rng ^= g_rng >> 7; g_rng ^= g_rng << 17; return g_rng; }

static const char *g_dict[] = {
    "<", ">", "</", "/>", "<!--", "-->", "<table>", "<tr>", "<td colspan=99 rowspan=99>", "</td>", "</table>", "<p>", "<li>",
    "<ul>", "<ol start=-5 type=i>", "<pre>", "\t", "\n", "&#x110000;", "&#0;", "&amp", "&nbsp;", "<img width=99999 height=0 src=x>",
    "<input type=text size=-1>", "<select><option>", "<textarea>", "</textarea>", "<script>", "</script>", "<svg>", "<b><i><u>",
    "<a href='", "'>", "style=\"display:none\"", "style='color:rgb(999,-1'", "<font size=+99 color=#zzzzzz>", "\xF0\x9F", "\xC3",
    "<form action=?>", "<button>", "<base href=http://x/>", "<meta http-equiv=refresh content='0;url=", "<th width=150%>",
    "<hr width=-3>", "<br>", "<dl><dt><dd>", "<blockquote>", "<center>", "<plaintext>", "<xmp>", "<iframe src=a>", "&", "\"", "'",
};

static void mutate(buf_t *b, const uint8_t *seed, size_t n) {
    b->len = 0;
    buf_put(b, seed, n);
    int m = 1 + (int)(rnd() % 16);
    for (int k = 0; k < m; k++) {
        size_t pos = b->len ? (size_t)(rnd() % (b->len + 1)) : 0;
        switch (rnd() % 6) {
        case 0: if (b->len) b->p[rnd() % b->len] = (uint8_t)rnd(); break;
        case 1: { const char *w = g_dict[rnd() % (sizeof(g_dict) / sizeof(g_dict[0]))]; size_t wl = strlen(w);
                  buf_put(b, w, wl); memmove(b->p + pos + wl, b->p + pos, b->len - wl - pos); memcpy(b->p + pos, w, wl); break; }
        case 2: if (b->len > 1) { size_t l = (size_t)(rnd() % (b->len - pos + 1)); if (l > 256) l = 256; memmove(b->p + pos, b->p + pos + l, b->len - pos - l); b->len -= l; } break;
        case 3: if (b->len > 2 && b->len < (1 << 20)) { size_t s = rnd() % b->len, l = rnd() % 512; if (s + l > b->len) l = b->len - s;
                  uint8_t *tmp = malloc(l); memcpy(tmp, b->p + s, l); buf_put(b, tmp, l); memmove(b->p + pos + l, b->p + pos, b->len - l - pos); memcpy(b->p + pos, tmp, l); free(tmp); } break;
        case 4: for (int r = 0; r < 20; r++) { const char *w = g_dict[rnd() % (sizeof(g_dict) / sizeof(g_dict[0]))]; buf_puts(b, w); } break;
        case 5: if (b->len) b->p[rnd() % b->len] ^= (uint8_t)(1u << (rnd() % 8)); break;
        }
    }
    buf_put(b, "", 0);
}

static void cmd_fuzz(long iters, int nseeds, char **seeds) {
    if (getenv("FUZZ_SEED")) g_rng ^= strtoull(getenv("FUZZ_SEED"), 0, 10) * 0x9E3779B97F4A7C15ULL;
    size_t *len = calloc((size_t)nseeds, sizeof(size_t));
    char **data = calloc((size_t)nseeds, sizeof(char *));
    int ok = 0;
    for (int i = 0; i < nseeds; i++) { data[i] = read_file(seeds[i], &len[i]); if (data[i]) ok++; }
    if (!ok) { printf("no seeds\n"); return; }
    buf_t b = {0};
    layout_t lay;
    memset(&lay, 0, sizeof(lay));
    for (long it = 0; it < iters; it++) {
        int s = (int)(rnd() % (uint64_t)nseeds);
        if (!data[s]) continue;
        mutate(&b, (const uint8_t *)data[s], len[s]);
        int kind = (int)(rnd() % 10);
        if (kind < 7) {
            doc_t *d = html_parse((const char *)b.p, b.len, "http://fuzz.example/a/b?c#d", (int)(rnd() & 1), kind == 6);
            if (d) {
                // some pictures "loaded" with odd sizes
                for (int i = 0; i < d->nimg; i++) if (rnd() & 1) { d->img[i].state = 2; d->img[i].w = 1 + (int)(rnd() % 3000); d->img[i].h = 1 + (int)(rnd() % 3000); }
                layout_doc(d, 40 + (int)(rnd() % 1200), &lay);
                for (int i = 0; i < lay.nlinks; i++) { char out[URL_MAX]; url_resolve(d->base, lay.links[i].href, out, sizeof(out)); }
                for (int i = 0; i < lay.nbox; i++) {
                    box_t *x = &lay.box[i];
                    if (x->kind == B_TEXT && x->len > 0) { volatile char c = x->text[x->len - 1]; (void)c; }
                }
                doc_free(d);
            }
        } else if (kind == 7) {
            char out[URL_MAX];
            url_resolve("http://fuzz.example/a/b?c#d", (const char *)b.p, out, sizeof(out));
            url_fixup((const char *)b.p, out, sizeof(out));
            url_t u;
            if (url_parse((const char *)b.p, &u) == 0) cookies_set(&u, (const char *)b.p);
        } else if (kind == 8) {
            buf_t o = {0};
            gunzip(b.p, b.len, (int)(rnd() & 1), 1 << 22, &o);
            buf_free(&o);
        } else {
            uint32_t *px = 0; int w, h; char err[128];
            if (image_decode(b.p, b.len, 0xFFFFFF, &px, &w, &h, err, sizeof(err)) == 0) {
                image_t im; memset(&im, 0, sizeof(im));
                im.px = px; im.w = w; im.h = h;
                image_scaled(&im, 1 + (int)(rnd() % 500), 1 + (int)(rnd() % 500));
                image_free(&im);
            }
        }
        if (it % 20000 == 0) { printf("fuzz %ld/%ld\n", it, iters); fflush(stdout); }
    }
    cookies_clear();
    layout_free(&lay);
    buf_free(&b);
    for (int i = 0; i < nseeds; i++) free(data[i]);
    free(data); free(len);
    printf("fuzz: %ld iterations done, no crash\n", iters);
}

int main(int argc, char **argv) {
    if (argc >= 3 && !strcmp(argv[1], "fetch")) return cmd_fetch(argv[2], argc > 3 ? atoi(argv[3]) : 800);
    if (argc >= 3 && !strcmp(argv[1], "html")) {
        size_t n; char *s = read_file(argv[2], &n);
        if (!s) return 1;
        doc_t *d = html_parse(s, n, "http://local.test/", 0, 0);
        dump(d, argc > 3 ? atoi(argv[3]) : 800);
        doc_free(d);
        free(s);
        return 0;
    }
    if (argc >= 2 && !strcmp(argv[1], "unit")) { unit(); return g_fail ? 1 : 0; }
    if (argc >= 4 && !strcmp(argv[1], "fuzz")) { cmd_fuzz(atol(argv[2]), argc - 3, argv + 3); return 0; }
    fprintf(stderr, "usage: test_browser fetch URL [w] | html FILE [w] | unit | fuzz N seeds...\n");
    return 2;
}
