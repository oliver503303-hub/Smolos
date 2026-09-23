// SmolOS Web Browser — shared declarations.
//
// The browser is split so that everything except the window code
// (main.c, paint.c) also builds on Linux: tools/test_browser.sh runs the
// URL, HTTP, TLS, cookie, HTML, layout and image code there under
// AddressSanitizer against real servers and fuzzed input. The only
// SmolOS-specific pieces are behind bplat.h (plat_smol.c here,
// tools/browser_host.c on Linux).

#ifndef SMOL_BROWSER_H
#define SMOL_BROWSER_H

#include <stddef.h>
#include <stdint.h>

#include "smolos/version.h"
#define BR_VERSION_STR SMOLOS_VERSION_STR
#define BR_UA "Mozilla/5.0 (compatible; SmolOS-Browser/" BR_VERSION_STR ")"

#define URL_MAX      2048
#define HOST_MAX     256
#define MAX_PAGE     (8u << 20)      // HTML / text / one picture kept in memory
#define MAX_DOWNLOAD (256u << 20)    // a download streamed to C:\Downloads
#define MAX_REDIRECTS 10

typedef uint32_t rgb_t;             // 0xRRGGBB

// ------------------------------------------------------------------
// Platform (bplat.h functions, one implementation per system)
// ------------------------------------------------------------------
// Waits call bp_pump(); a non-zero return means "the user pressed Stop"
// (or closed the window) and the operation gives up with BP_ABORT.
#define BP_AGAIN  (-2)
#define BP_ABORT  (-3)
#define BP_TIMEOUT (-4)
int      bp_resolve(const char *host, uint32_t *ip);      // 0 ok (host order)
int      bp_connect(uint32_t ip, int port, int timeout_ms); // fd, or <0 (BP_ABORT, BP_TIMEOUT, -1)
int      bp_send(int fd, const void *buf, size_t n);      // bytes, BP_AGAIN, -1
int      bp_recv(int fd, void *buf, size_t n);            // bytes, 0 = end, BP_AGAIN, -1
int      bp_wait(int fd, int for_write, int timeout_ms);  // 1 ready, 0 timeout, BP_ABORT
void     bp_close(int fd);
void     bp_random(void *buf, size_t n);
uint64_t bp_unix_time(void);
uint64_t bp_ms(void);
int      bp_pump(void);                                  // non-zero = abort requested
void     bp_status(const char *fmt, ...);                // status bar text while loading
const char *bp_certs_dir(void);                          // extra trusted roots
const char *bp_pins_dir(void);                           // v5.4: the user's "always trust" pins (0 = none)
const char *bp_downloads_dir(void);

// ------------------------------------------------------------------
// Growing byte buffer
// ------------------------------------------------------------------
typedef struct { uint8_t *p; size_t len, cap; } buf_t;
int  buf_put(buf_t *b, const void *data, size_t n);      // 0 ok, -1 no memory
int  buf_putc(buf_t *b, int c);
int  buf_puts(buf_t *b, const char *s);
int  buf_printf(buf_t *b, const char *fmt, ...);
void buf_free(buf_t *b);

// ------------------------------------------------------------------
// URLs (url.c)
// ------------------------------------------------------------------
typedef struct {
    char scheme[8];                 // "http", "https", "file", "about"
    char host[HOST_MAX];            // lower case, no brackets
    int  port;                      // explicit or the scheme default
    char path[URL_MAX];             // path + query, starts with '/' (http/https/file)
    char frag[256];                 // without '#'
} url_t;
int  url_parse(const char *s, url_t *u);                  // absolute URL -> 0, else -1
int  url_resolve(const char *base, const char *ref, char *out, size_t cap);   // 0 ok
void url_string(const url_t *u, int with_frag, char *out, size_t cap);
void url_fixup(const char *typed, char *out, size_t cap); // what the user typed -> a URL
int  url_encode(buf_t *b, const char *s);                 // application/x-www-form-urlencoded
const char *url_filename(const char *url, char *out, size_t cap);   // last path segment, safe for FAT

// ------------------------------------------------------------------
// Cookies (cookies.c) — kept in memory for this browser window only
// ------------------------------------------------------------------
void cookies_set(const url_t *u, const char *set_cookie_value);
int  cookies_header(const url_t *u, char *out, size_t cap);   // "a=1; b=2" -> length
void cookies_clear(void);
int  cookies_count(void);

// ------------------------------------------------------------------
// TLS (tls.c, BearSSL)
// ------------------------------------------------------------------
typedef struct tls_conn tls_conn_t;
#define TLS_ERR_UNTRUSTED 1         // tls_last.cert_error meanings for the UI
typedef struct {
    int      bearssl_err;           // br_ssl_engine_last_error of the last failure
    int      cert_error;            // BR_ERR_X509_* of the last handshake (0 = fine)
    char     text[160];             // human-readable reason
    uint8_t  ee_sha256[32];         // server certificate fingerprint
    int      have_ee;
    uint8_t *ee_der;                // server certificate (DER), valid until the next handshake
    size_t   ee_len;
    char     subject[128];          // server certificate CN (display only)
    char     version[16];           // "TLS 1.2"
    char     suite[64];             // cipher suite name
} tls_info_t;
extern tls_info_t tls_last;
tls_conn_t *tls_open(int fd, const char *host);             // runs the handshake
int  tls_write(tls_conn_t *t, const void *buf, size_t n);  // n or <0
int  tls_read(tls_conn_t *t, void *buf, size_t n, int timeout_ms); // bytes, 0 = closed, <0 error
void tls_close(tls_conn_t *t, int fd_too);
int  tls_fd(tls_conn_t *t);
void tls_reload_roots(void);                               // re-read the extra roots
int  tls_roots_builtin(void);
int  tls_roots_extra(void);
int  tls_trust_cert(const uint8_t *der, size_t len, const char *host);  // v5.4: pin it for this host (bp_pins_dir)
// "Continue this time" (this window only): the one certificate the user
// saw on the warning page (by SHA-256) is accepted for that host.
void tls_untrusted_allow(const char *host, const uint8_t sha256[32]);

// ------------------------------------------------------------------
// HTTP / file / about: loading (http.c)
// ------------------------------------------------------------------
typedef struct {
    int     status;                 // HTTP status (200 ...), 0 for file:/about:
    char    url[URL_MAX];           // final URL after redirects
    char    ctype[64];              // media type, lower case, without parameters
    char    charset[24];            // lower case, "" if none
    char    filename[128];          // suggested file name for a download
    char    refresh[URL_MAX];       // Refresh: header target ("" = none)
    buf_t   body;                   // the body (not for downloads)
    int     secure;                 // 0 plain, 1 TLS with a trusted certificate, 2 TLS, untrusted certificate accepted
    char    tls_desc[320];          // "TLS 1.2, suite, certificate name, SHA-256 fingerprint" 
    int     is_download;            // body went to download_path
    char    download_path[260];
    uint64_t download_size;
    char    err[200];               // non-empty: the load failed, reason
    int     err_kind;               // FETCH_ERR_*
} resp_t;
#define FETCH_ERR_NONE   0
#define FETCH_ERR_NET    1
#define FETCH_ERR_TLS    2
#define FETCH_ERR_CERT   3          // untrusted certificate (tls_last has details)
#define FETCH_ERR_ABORT  4
#define FETCH_ERR_HTTP   5          // malformed reply
#define FETCH_ERR_TOOBIG 6
#define FETCH_ERR_FILE   7

typedef struct {
    const char *method;             // "GET" / "POST"
    const char *post_type;          // Content-Type of the body for POST
    const uint8_t *post; size_t post_len;
    const char *referer;            // "" / NULL = none
    int allow_download;             // unknown types go to the Downloads folder
    int force_download;             // everything (a successful reply) goes there ("save link")
    int image;                      // loading a picture (different Accept)
    size_t max_body;
} fetch_opts_t;
int  fetch(const char *url, const fetch_opts_t *o, resp_t *r);    // 0 ok (r->status may be 404 etc.)
void resp_free(resp_t *r);
void http_drop_idle(void);          // close the kept-alive connection
int  gunzip(const uint8_t *in, size_t n, int zlib_wrapper, size_t max_out, buf_t *out); // 0 ok

// ------------------------------------------------------------------
// Text helpers (html.c)
// ------------------------------------------------------------------
// Decode input bytes to the browser's 8-bit ASCII text: UTF-8 or
// Windows-1252, with typographic characters mapped to ASCII ones.
int  text_decode_char(const uint8_t *s, size_t n, int latin1, uint32_t *cp); // bytes used
int  cp_to_ascii(uint32_t cp, char *out);                  // 0..4 chars written
int  decode_entities(const char *in, size_t n, char *out, size_t cap, int in_attr);

// ------------------------------------------------------------------
// Document tree (html.c)
// ------------------------------------------------------------------
enum {
    T_UNKNOWN = 0, T_HTML, T_HEAD, T_BODY, T_TITLE, T_META, T_LINK, T_BASE,
    T_SCRIPT, T_STYLE, T_NOSCRIPT, T_TEMPLATE, T_SVG, T_IFRAME, T_OBJECT, T_CANVAS, T_VIDEO, T_AUDIO,
    T_P, T_DIV, T_SPAN, T_BR, T_HR, T_H1, T_H2, T_H3, T_H4, T_H5, T_H6,
    T_A, T_B, T_STRONG, T_I, T_EM, T_U, T_S, T_STRIKE, T_DEL, T_INS, T_CODE, T_TT, T_KBD, T_SAMP, T_VAR,
    T_PRE, T_XMP, T_LISTING, T_PLAINTEXT, T_BIG, T_SMALL, T_SUB, T_SUP, T_FONT, T_CENTER, T_BLOCKQUOTE, T_Q, T_CITE, T_ABBR, T_MARK,
    T_UL, T_OL, T_LI, T_DL, T_DT, T_DD, T_MENU, T_DIR,
    T_TABLE, T_CAPTION, T_THEAD, T_TBODY, T_TFOOT, T_TR, T_TD, T_TH, T_COL, T_COLGROUP,
    T_IMG, T_PICTURE, T_SOURCE, T_FIGURE, T_FIGCAPTION,
    T_FORM, T_INPUT, T_TEXTAREA, T_SELECT, T_OPTION, T_OPTGROUP, T_BUTTON, T_LABEL, T_FIELDSET, T_LEGEND,
    T_ADDRESS, T_ARTICLE, T_ASIDE, T_FOOTER, T_HEADER, T_MAIN, T_NAV, T_SECTION, T_HGROUP, T_DETAILS, T_SUMMARY,
    T_WBR, T_NOBR, T_AREA, T_MAP, T_EMBED, T_PARAM, T_TRACK, T_DIALOG,
    T__COUNT
};

typedef struct attr { char *name, *value; } attr_t;

typedef struct node node_t;
struct node {
    uint8_t  is_text;
    uint8_t  tag;                   // T_*
    uint16_t nattr;
    node_t  *parent, *first, *last, *next;
    char    *text;                  // text nodes: decoded characters
    attr_t  *attr;
    int      ctl;                   // form control index or -1
    int      img;                   // image index or -1
    int      form;                  // enclosing form index or -1
};

typedef struct arena_blk { struct arena_blk *next; size_t used, cap; } arena_blk_t;
typedef struct { arena_blk_t *head; size_t total; } arena_t;
void *ar_alloc(arena_t *a, size_t n);
char *ar_strndup(arena_t *a, const char *s, size_t n);
void  ar_free(arena_t *a);

// Form controls (created while parsing so their state survives re-layout)
enum { C_TEXT, C_PASSWORD, C_CHECKBOX, C_RADIO, C_SUBMIT, C_RESET, C_BUTTON, C_HIDDEN, C_TEXTAREA, C_SELECT, C_IMAGE, C_FILE };
typedef struct {
    int      type;                  // C_*
    int      form;                  // form index or -1
    node_t  *node;
    char    *name;                  // "" if none
    char    *value;                 // heap string (malloc) for editable text
    size_t   value_cap;
    char    *initial;               // value in the page (reset)
    int      checked, initial_checked;
    int      size;                  // columns for text, rows for textarea
    int      rows;
    int      maxlen;
    int      sel, initial_sel;      // selected option
    int      nopt;
    char   **opt_text, **opt_value;
    int      cursor;                // edit position
    int      scroll;                // first visible character / line
    int      disabled, readonly;
    char    *label;                 // button text
} control_t;

typedef struct {
    char *action;                   // resolved URL
    int   post;                     // method="post"
    int   multipart;                // enctype multipart (sent as urlencoded; files unsupported)
} form_t;

typedef struct {
    char   *src;                    // resolved URL
    int     state;                  // 0 not loaded, 1 loading, 2 ok, 3 failed
    int     w, h;                   // natural size
    uint32_t *px;                   // w*h pixels 0xRRGGBB (alpha blended over the page colour)
    int     sw, sh;                 // scaled copy
    uint32_t *spx;
} image_t;

typedef struct {
    arena_t  ar;
    node_t  *root;
    char     title[128];
    char     base[URL_MAX];         // URL the relative links resolve against
    char     refresh_url[URL_MAX];  // <meta http-equiv=refresh>
    int      refresh_secs;          // -1 none
    rgb_t    bg, fg, link, vlink;   // <body bgcolor text link>
    int      has_bg;
    control_t *ctl; int nctl, capctl;
    form_t    *form; int nform, capform;
    image_t   *img; int nimg, capimg;
    int      nodes;
    int      plain;                 // text/plain shown as preformatted
} doc_t;

doc_t *html_parse(const char *src, size_t n, const char *base_url, int latin1, int plain_text);
void   doc_free(doc_t *d);
const char *node_attr(const node_t *n, const char *name);   // NULL if absent
int    tag_lookup(const char *name, size_t len);
const char *tag_name(int t);
int    parse_color(const char *s, rgb_t *out);              // CSS / HTML colour -> 0 ok

// ------------------------------------------------------------------
// Layout (layout.c): the document becomes a list of positioned boxes
// ------------------------------------------------------------------
enum { B_TEXT, B_RECT, B_FRAME, B_HR, B_IMAGE, B_CONTROL, B_BULLET };
#define F_BOLD      1
#define F_ITALIC    2
#define F_UNDER     4
#define F_STRIKE    8
#define F_MONO      16
#define F_LINK      32
#define F_HASBG     64              // B_TEXT: fill bg behind the text (<mark>, coloured cells)
#define F_ALT       128             // B_IMAGE: picture not loaded yet / failed, text = alt

typedef struct {
    uint8_t  kind;                  // B_*
    uint8_t  scale;                 // text size (1 or 2)
    uint16_t flags;                 // F_*
    int      x, y, w, h;            // page coordinates
    rgb_t    fg, bg;
    const char *text; int len;      // B_TEXT (points into the document)
    int      link;                  // index into lay->links or -1
    int      ref;                   // image / control index
} box_t;

typedef struct { const char *href; const char *target; } link_t;   // raw attribute values (resolved on use)
typedef struct { const char *name; int y; } anchor_t;

typedef struct {
    box_t   *box; int nbox, capbox;
    link_t  *links; int nlinks, caplinks;
    anchor_t *anchors; int nanch, capanch;
    int      width, height;         // laid-out size
    rgb_t    bg;
    arena_t  ar;                    // generated text (list numbers, quotes)
    int      overflow;              // hit the box limit: the page was cut short
} layout_t;

void layout_doc(doc_t *d, int width, layout_t *lay);   // replaces lay's contents
void layout_free(layout_t *lay);
int  layout_anchor_y(const layout_t *lay, const char *name);  // -1 if absent
int  layout_control_size(const doc_t *d, const control_t *c, int *w, int *h);

// ------------------------------------------------------------------
// Pictures (image.c, stb_image)
// ------------------------------------------------------------------
#define IMG_MAX_DIM     4096
#define IMG_BUDGET      (96u << 20) // decoded pixels for one page, bytes
int  image_decode(const uint8_t *data, size_t n, rgb_t bg, uint32_t **px, int *w, int *h, char *err, size_t errcap);
int  image_scaled(image_t *im, int w, int h);               // (re)build spx at w x h
void image_free(image_t *im);
int  image_sniff(const uint8_t *data, size_t n);            // 1 = PNG/JPEG/GIF/BMP signature

#endif
