// SmolOS Web Browser — HTML parsing.
//
// A forgiving tokenizer and tree builder in the spirit of the HTML5
// algorithm (without scripting): implied end tags for p, li, dt/dd,
// option, table rows and cells; void elements; raw text for script and
// style (skipped) and RCDATA for title and textarea; comments, doctype
// and processing instructions skipped; SVG and MathML skipped. Text is
// decoded from UTF-8 (or Windows-1252 when the page says so) into the
// 8-bit font's ASCII, with typographic characters mapped to look-alikes.
// Everything is bounded: nesting depth, node count, attribute count.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "browser.h"

#define MAX_DEPTH   200
#define MAX_NODES   250000
#define MAX_ATTRS   48
#define NBSP        '\x1F'          // internal: a space that neither breaks nor collapses

static int lower(int c) { return (c >= 'A' && c <= 'Z') ? c + 32 : c; }
static int is_space(int c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f'; }
static int is_alpha(int c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }
static int is_alnum(int c) { return is_alpha(c) || (c >= '0' && c <= '9'); }

// ---------------------------------------------------------------
// Tags
// ---------------------------------------------------------------
static const char *const g_tags[T__COUNT] = {
    [T_UNKNOWN] = "", [T_HTML] = "html", [T_HEAD] = "head", [T_BODY] = "body", [T_TITLE] = "title",
    [T_META] = "meta", [T_LINK] = "link", [T_BASE] = "base", [T_SCRIPT] = "script", [T_STYLE] = "style",
    [T_NOSCRIPT] = "noscript", [T_TEMPLATE] = "template", [T_SVG] = "svg", [T_IFRAME] = "iframe",
    [T_OBJECT] = "object", [T_CANVAS] = "canvas", [T_VIDEO] = "video", [T_AUDIO] = "audio",
    [T_P] = "p", [T_DIV] = "div", [T_SPAN] = "span", [T_BR] = "br", [T_HR] = "hr",
    [T_H1] = "h1", [T_H2] = "h2", [T_H3] = "h3", [T_H4] = "h4", [T_H5] = "h5", [T_H6] = "h6",
    [T_A] = "a", [T_B] = "b", [T_STRONG] = "strong", [T_I] = "i", [T_EM] = "em", [T_U] = "u",
    [T_S] = "s", [T_STRIKE] = "strike", [T_DEL] = "del", [T_INS] = "ins", [T_CODE] = "code", [T_TT] = "tt",
    [T_KBD] = "kbd", [T_SAMP] = "samp", [T_VAR] = "var", [T_PRE] = "pre", [T_XMP] = "xmp",
    [T_LISTING] = "listing", [T_PLAINTEXT] = "plaintext", [T_BIG] = "big", [T_SMALL] = "small",
    [T_SUB] = "sub", [T_SUP] = "sup", [T_FONT] = "font", [T_CENTER] = "center", [T_BLOCKQUOTE] = "blockquote",
    [T_Q] = "q", [T_CITE] = "cite", [T_ABBR] = "abbr", [T_MARK] = "mark",
    [T_UL] = "ul", [T_OL] = "ol", [T_LI] = "li", [T_DL] = "dl", [T_DT] = "dt", [T_DD] = "dd",
    [T_MENU] = "menu", [T_DIR] = "dir",
    [T_TABLE] = "table", [T_CAPTION] = "caption", [T_THEAD] = "thead", [T_TBODY] = "tbody", [T_TFOOT] = "tfoot",
    [T_TR] = "tr", [T_TD] = "td", [T_TH] = "th", [T_COL] = "col", [T_COLGROUP] = "colgroup",
    [T_IMG] = "img", [T_PICTURE] = "picture", [T_SOURCE] = "source", [T_FIGURE] = "figure", [T_FIGCAPTION] = "figcaption",
    [T_FORM] = "form", [T_INPUT] = "input", [T_TEXTAREA] = "textarea", [T_SELECT] = "select",
    [T_OPTION] = "option", [T_OPTGROUP] = "optgroup", [T_BUTTON] = "button", [T_LABEL] = "label",
    [T_FIELDSET] = "fieldset", [T_LEGEND] = "legend",
    [T_ADDRESS] = "address", [T_ARTICLE] = "article", [T_ASIDE] = "aside", [T_FOOTER] = "footer",
    [T_HEADER] = "header", [T_MAIN] = "main", [T_NAV] = "nav", [T_SECTION] = "section", [T_HGROUP] = "hgroup",
    [T_DETAILS] = "details", [T_SUMMARY] = "summary",
    [T_WBR] = "wbr", [T_NOBR] = "nobr", [T_AREA] = "area", [T_MAP] = "map", [T_EMBED] = "embed",
    [T_PARAM] = "param", [T_TRACK] = "track", [T_DIALOG] = "dialog",
};

int tag_lookup(const char *name, size_t len) {
    if (len == 0 || len > 12) return T_UNKNOWN;
    char n[16];
    for (size_t i = 0; i < len; i++) n[i] = (char)lower((unsigned char)name[i]);
    n[len] = 0;
    for (int t = 1; t < T__COUNT; t++) if (g_tags[t] && !strcmp(g_tags[t], n)) return t;
    if (!strcmp(n, "math")) return T_SVG;           // skipped the same way
    if (!strcmp(n, "image")) return T_IMG;
    return T_UNKNOWN;
}
const char *tag_name(int t) { return (t > 0 && t < T__COUNT && g_tags[t]) ? g_tags[t] : "?"; }

static int is_void(int t) {
    return t == T_BR || t == T_HR || t == T_IMG || t == T_INPUT || t == T_META || t == T_LINK || t == T_BASE ||
           t == T_AREA || t == T_COL || t == T_EMBED || t == T_PARAM || t == T_SOURCE || t == T_TRACK || t == T_WBR;
}
static int closes_p(int t) {
    switch (t) {
    case T_ADDRESS: case T_ARTICLE: case T_ASIDE: case T_BLOCKQUOTE: case T_CENTER: case T_DETAILS: case T_DIALOG:
    case T_DIR: case T_DIV: case T_DL: case T_FIELDSET: case T_FIGCAPTION: case T_FIGURE: case T_FOOTER: case T_FORM:
    case T_H1: case T_H2: case T_H3: case T_H4: case T_H5: case T_H6: case T_HEADER: case T_HGROUP: case T_HR:
    case T_MAIN: case T_MENU: case T_NAV: case T_OL: case T_P: case T_PRE: case T_SECTION: case T_SUMMARY:
    case T_TABLE: case T_UL: case T_LI: case T_DD: case T_DT: case T_XMP: case T_LISTING: case T_PLAINTEXT:
        return 1;
    }
    return 0;
}
static int is_heading(int t) { return t >= T_H1 && t <= T_H6; }

// ---------------------------------------------------------------
// Characters
// ---------------------------------------------------------------
static const uint16_t g_cp1252[32] = {
    0x20AC, 0x81, 0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021, 0x02C6, 0x2030, 0x0160, 0x2039, 0x0152, 0x8D, 0x017D, 0x8F,
    0x90, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014, 0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0x9D, 0x017E, 0x0178,
};

int text_decode_char(const uint8_t *s, size_t n, int latin1, uint32_t *cp) {
    uint8_t c = s[0];
    if (c < 0x80) { *cp = c; return 1; }
    if (latin1) { *cp = (c >= 0x80 && c < 0xA0) ? g_cp1252[c - 0x80] : c; return 1; }
    int len; uint32_t v, min;
    if ((c & 0xE0) == 0xC0) { len = 2; v = c & 0x1F; min = 0x80; }
    else if ((c & 0xF0) == 0xE0) { len = 3; v = c & 0x0F; min = 0x800; }
    else if ((c & 0xF8) == 0xF0) { len = 4; v = c & 0x07; min = 0x10000; }
    else { *cp = 0xFFFD; return 1; }
    if ((size_t)len > n) { *cp = 0xFFFD; return 1; }
    for (int i = 1; i < len; i++) {
        if ((s[i] & 0xC0) != 0x80) { *cp = 0xFFFD; return 1; }
        v = (v << 6) | (s[i] & 0x3F);
    }
    if (v < min || v > 0x10FFFF || (v >= 0xD800 && v <= 0xDFFF)) { *cp = 0xFFFD; return len; }
    *cp = v;
    return len;
}

// Latin-1 Supplement and Latin Extended-A letters -> ASCII base letters.
static const char g_lat1[] =            // U+00C0..U+00FF
    "AAAAAAACEEEEIIII" "DNOOOOOxOUUUUYTs" "aaaaaaaceeeeiiii" "dnooooo/ouuuuyty";
static const char g_latA[] =            // U+0100..U+017F
    "AaAaAaCcCcCcCcDd" "DdEeEeEeEeEeGgGg" "GgGgHhHhIiIiIiIi" "IiJjJjKkkLlLlLlL"
    "lLlNnNnNnnNnOoOo" "OoOoRrRrRrSsSsSs" "SsTtTtTtUuUuUuUu" "UuUuWwYyYZzZzZzs";

int cp_to_ascii(uint32_t cp, char *o) {
    if (cp == '\t' || cp == '\n' || cp == '\r' || cp == '\f') { o[0] = (char)cp; return 1; }
    if (cp < 0x20 || cp == 0x7F) return 0;
    if (cp < 0x7F) { o[0] = (char)cp; return 1; }
    if (cp >= 0xC0 && cp <= 0xFF) { o[0] = g_lat1[cp - 0xC0]; if (cp == 0xC6 || cp == 0xE6) { o[1] = cp == 0xC6 ? 'E' : 'e'; return 2; } if (cp == 0xDF) { o[1] = 's'; return 2; } return 1; }
    if (cp >= 0x100 && cp <= 0x17F) { o[0] = g_latA[cp - 0x100]; if (cp == 0x152 || cp == 0x153) { o[1] = cp == 0x152 ? 'E' : 'e'; return 2; } return 1; }
    const char *s = 0;
    switch (cp) {
    case 0xA0: case 0x202F: o[0] = NBSP; return 1;
    case 0x2002: case 0x2003: case 0x2004: case 0x2005: case 0x2006: case 0x2007: case 0x2008: case 0x2009: case 0x200A: case 0x3000: s = " "; break;
    case 0x200B: case 0x200C: case 0x200D: case 0xFEFF: case 0xAD: case 0x2060: case 0x200E: case 0x200F: return 0;
    case 0x2018: case 0x2019: case 0x201A: case 0x2032: case 0x2BC: case 0xB4: case 0x60: s = "'"; break;
    case 0x201C: case 0x201D: case 0x201E: case 0x2033: s = "\""; break;
    case 0x2010: case 0x2011: case 0x2012: case 0x2013: case 0x2212: case 0x2043: s = "-"; break;
    case 0x2014: case 0x2015: s = "--"; break;
    case 0x2026: s = "..."; break;
    case 0x2022: case 0x25CF: case 0x2023: case 0x25E6: case 0x2043 + 1: s = "*"; break;
    case 0xB7: case 0x2219: case 0x22C5: s = "."; break;
    case 0xA9: s = "(c)"; break;
    case 0xAE: s = "(R)"; break;
    case 0x2122: s = "(TM)"; break;
    case 0xAB: s = "<<"; break;
    case 0xBB: s = ">>"; break;
    case 0x2039: s = "<"; break;
    case 0x203A: s = ">"; break;
    case 0xD7: case 0x2715: case 0x2716: case 0x2717: case 0x2718: s = "x"; break;
    case 0xF7: s = "/"; break;
    case 0x20AC: s = "EUR"; break;
    case 0xA3: s = "GBP"; break;
    case 0xA5: s = "JPY"; break;
    case 0xA2: s = "c"; break;
    case 0xA4: s = "$"; break;
    case 0xB0: s = "o"; break;
    case 0xB1: s = "+/-"; break;
    case 0xB2: s = "2"; break;
    case 0xB3: s = "3"; break;
    case 0xB9: s = "1"; break;
    case 0xBC: s = "1/4"; break;
    case 0xBD: s = "1/2"; break;
    case 0xBE: s = "3/4"; break;
    case 0xA7: s = "S"; break;
    case 0xB6: s = "P"; break;
    case 0xA1: s = "!"; break;
    case 0xBF: s = "?"; break;
    case 0xAA: s = "a"; break;
    case 0xBA: s = "o"; break;
    case 0xB5: s = "u"; break;
    case 0xA6: s = "|"; break;
    case 0xA8: case 0xAF: case 0xB8: return 0;
    case 0xAC: s = "!"; break;
    case 0x2190: s = "<-"; break;
    case 0x2192: s = "->"; break;
    case 0x2191: s = "^"; break;
    case 0x2193: s = "v"; break;
    case 0x2194: s = "<->"; break;
    case 0x21D2: s = "=>"; break;
    case 0x21D0: s = "<="; break;
    case 0x2264: s = "<="; break;
    case 0x2265: s = ">="; break;
    case 0x2260: s = "!="; break;
    case 0x2248: s = "~"; break;
    case 0x221E: s = "inf"; break;
    case 0x2020: s = "+"; break;
    case 0x2021: s = "++"; break;
    case 0x2030: s = "%o"; break;
    case 0x2713: case 0x2714: case 0x2705: s = "v"; break;
    case 0x2605: case 0x2606: case 0x2731: s = "*"; break;
    case 0x25B6: case 0x25BA: case 0x25B8: case 0x276F: s = ">"; break;
    case 0x25C0: case 0x25C4: case 0x25C2: case 0x276E: s = "<"; break;
    case 0x25B2: case 0x25B4: s = "^"; break;
    case 0x25BC: case 0x25BE: s = "v"; break;
    case 0x2261: case 0x2630: s = "="; break;
    case 0x2502: case 0x2503: s = "|"; break;
    case 0x2500: case 0x2501: s = "-"; break;
    case 0x0192: s = "f"; break;
    case 0x02C6: s = "^"; break;
    case 0x02DC: s = "~"; break;
    case 0x0391: s = "A"; break;
    case 0x03B1: s = "a"; break;
    case 0x03B2: s = "b"; break;
    case 0x03BC: s = "u"; break;
    case 0x03C0: s = "pi"; break;
    case 0x03A9: s = "Ohm"; break;
    case 0x2116: s = "No"; break;
    case 0xFFFD: s = "?"; break;
    }
    if (s) { size_t l = strlen(s); memcpy(o, s, l); return (int)l; }
    if (cp >= 0x1F000) return 0;               // emoji and pictographs: nothing to show them with
    if (cp >= 0x2600 && cp < 0x2800) return 0; // dingbats / symbols
    if (cp >= 0xFE00 && cp <= 0xFE0F) return 0; // variation selectors
    if (cp >= 0x300 && cp <= 0x36F) return 0;  // combining marks
    o[0] = '?';
    return 1;
}

// Named character references (the ones pages actually use).
static const struct { const char *n; uint32_t cp; } g_ent[] = {
    { "amp", '&' }, { "lt", '<' }, { "gt", '>' }, { "quot", '"' }, { "apos", '\'' }, { "nbsp", 0xA0 },
    { "copy", 0xA9 }, { "reg", 0xAE }, { "trade", 0x2122 }, { "mdash", 0x2014 }, { "ndash", 0x2013 },
    { "hellip", 0x2026 }, { "laquo", 0xAB }, { "raquo", 0xBB }, { "lsaquo", 0x2039 }, { "rsaquo", 0x203A },
    { "lsquo", 0x2018 }, { "rsquo", 0x2019 }, { "ldquo", 0x201C }, { "rdquo", 0x201D }, { "sbquo", 0x201A }, { "bdquo", 0x201E },
    { "bull", 0x2022 }, { "middot", 0xB7 }, { "times", 0xD7 }, { "divide", 0xF7 }, { "euro", 0x20AC }, { "pound", 0xA3 },
    { "yen", 0xA5 }, { "cent", 0xA2 }, { "curren", 0xA4 }, { "deg", 0xB0 }, { "plusmn", 0xB1 }, { "sup1", 0xB9 }, { "sup2", 0xB2 }, { "sup3", 0xB3 },
    { "frac14", 0xBC }, { "frac12", 0xBD }, { "frac34", 0xBE }, { "sect", 0xA7 }, { "para", 0xB6 }, { "iexcl", 0xA1 },
    { "iquest", 0xBF }, { "micro", 0xB5 }, { "shy", 0xAD }, { "ensp", 0x2002 }, { "emsp", 0x2003 }, { "thinsp", 0x2009 },
    { "zwnj", 0x200C }, { "zwj", 0x200D }, { "larr", 0x2190 }, { "rarr", 0x2192 }, { "uarr", 0x2191 }, { "darr", 0x2193 },
    { "harr", 0x2194 }, { "rArr", 0x21D2 }, { "lArr", 0x21D0 }, { "le", 0x2264 }, { "ge", 0x2265 }, { "ne", 0x2260 },
    { "asymp", 0x2248 }, { "infin", 0x221E }, { "minus", 0x2212 }, { "dagger", 0x2020 }, { "Dagger", 0x2021 },
    { "permil", 0x2030 }, { "prime", 0x2032 }, { "Prime", 0x2033 }, { "hearts", 0x2665 }, { "check", 0x2713 },
    { "star", 0x2606 }, { "starf", 0x2605 }, { "pi", 0x3C0 }, { "alpha", 0x3B1 }, { "beta", 0x3B2 }, { "mu", 0x3BC },
    { "Omega", 0x3A9 }, { "not", 0xAC }, { "brvbar", 0xA6 }, { "uml", 0xA8 }, { "macr", 0xAF }, { "acute", 0xB4 }, { "cedil", 0xB8 },
    { "ordf", 0xAA }, { "ordm", 0xBA }, { "szlig", 0xDF }, { "AElig", 0xC6 }, { "aelig", 0xE6 }, { "OElig", 0x152 }, { "oelig", 0x153 },
    { "Agrave", 0xC0 }, { "Aacute", 0xC1 }, { "Acirc", 0xC2 }, { "Atilde", 0xC3 }, { "Auml", 0xC4 }, { "Aring", 0xC5 },
    { "Ccedil", 0xC7 }, { "Egrave", 0xC8 }, { "Eacute", 0xC9 }, { "Ecirc", 0xCA }, { "Euml", 0xCB }, { "Igrave", 0xCC },
    { "Iacute", 0xCD }, { "Icirc", 0xCE }, { "Iuml", 0xCF }, { "ETH", 0xD0 }, { "Ntilde", 0xD1 }, { "Ograve", 0xD2 },
    { "Oacute", 0xD3 }, { "Ocirc", 0xD4 }, { "Otilde", 0xD5 }, { "Ouml", 0xD6 }, { "Oslash", 0xD8 }, { "Ugrave", 0xD9 },
    { "Uacute", 0xDA }, { "Ucirc", 0xDB }, { "Uuml", 0xDC }, { "Yacute", 0xDD }, { "THORN", 0xDE },
    { "agrave", 0xE0 }, { "aacute", 0xE1 }, { "acirc", 0xE2 }, { "atilde", 0xE3 }, { "auml", 0xE4 }, { "aring", 0xE5 },
    { "ccedil", 0xE7 }, { "egrave", 0xE8 }, { "eacute", 0xE9 }, { "ecirc", 0xEA }, { "euml", 0xEB }, { "igrave", 0xEC },
    { "iacute", 0xED }, { "icirc", 0xEE }, { "iuml", 0xEF }, { "eth", 0xF0 }, { "ntilde", 0xF1 }, { "ograve", 0xF2 },
    { "oacute", 0xF3 }, { "ocirc", 0xF4 }, { "otilde", 0xF5 }, { "ouml", 0xF6 }, { "oslash", 0xF8 }, { "ugrave", 0xF9 },
    { "uacute", 0xFA }, { "ucirc", 0xFB }, { "uuml", 0xFC }, { "yacute", 0xFD }, { "thorn", 0xFE }, { "yuml", 0xFF },
    { "Scaron", 0x160 }, { "scaron", 0x161 }, { "Zcaron", 0x17D }, { "zcaron", 0x17E }, { "fnof", 0x192 },
    { "circ", 0x2C6 }, { "tilde", 0x2DC }, { "lowast", 0x2217 }, { "sdot", 0x22C5 }, { "hyphen", 0x2010 }, { "dash", 0x2010 },
    { "Tab", '\t' }, { "NewLine", '\n' }, { "excl", '!' }, { "num", '#' }, { "dollar", '$' }, { "percnt", '%' },
    { "lpar", '(' }, { "rpar", ')' }, { "ast", '*' }, { "plus", '+' }, { "comma", ',' }, { "period", '.' },
    { "sol", '/' }, { "colon", ':' }, { "semi", ';' }, { "equals", '=' }, { "quest", '?' }, { "commat", '@' },
    { "lsqb", '[' }, { "bsol", '\\' }, { "rsqb", ']' }, { "Hat", '^' }, { "lowbar", '_' }, { "grave", '`' },
    { "lcub", '{' }, { "verbar", '|' }, { "vert", '|' }, { "rcub", '}' },
};

// Decode character references in n bytes of source text (already in
// the page's encoding) into out; returns the length. Non-ASCII bytes are
// decoded as UTF-8 or Windows-1252 first.
static int g_latin1;
int decode_entities(const char *in, size_t n, char *out, size_t cap, int in_attr) {
    size_t o = 0;
    size_t i = 0;
    const uint8_t *s = (const uint8_t *)in;
    while (i < n && o + 8 < cap) {
        uint32_t cp;
        if (s[i] == '&' && i + 1 < n) {
            size_t j = i + 1;
            cp = 0;
            int ok = 0;
            if (s[j] == '#') {
                j++;
                int hex = j < n && (s[j] == 'x' || s[j] == 'X');
                if (hex) j++;
                size_t st = j;
                uint32_t v = 0;
                while (j < n && j - st < 8 && (hex ? ((s[j] >= '0' && s[j] <= '9') || (lower(s[j]) >= 'a' && lower(s[j]) <= 'f')) : (s[j] >= '0' && s[j] <= '9'))) {
                    int d = s[j] <= '9' ? s[j] - '0' : lower(s[j]) - 'a' + 10;
                    v = v * (hex ? 16 : 10) + (uint32_t)d;
                    j++;
                }
                if (j > st) {
                    ok = 1;
                    cp = v;
                    if (cp == 0 || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) cp = 0xFFFD;
                    if (cp >= 0x80 && cp < 0xA0) cp = g_cp1252[cp - 0x80];
                    if (j < n && s[j] == ';') j++;
                }
            } else if (j < n && is_alpha(s[j])) {
                size_t st = j;
                while (j < n && is_alnum(s[j]) && j - st < 10) j++;
                size_t len = j - st;
                for (size_t k = 0; k < sizeof(g_ent) / sizeof(g_ent[0]); k++) {
                    if (strlen(g_ent[k].n) == len && !memcmp(g_ent[k].n, s + st, len)) {
                        // in attributes, "&name=" without ';' is not a reference (query strings)
                        int semi = j < n && s[j] == ';';
                        if (!semi && in_attr && j < n && (s[j] == '=' || is_alnum(s[j]))) break;
                        ok = 1;
                        cp = g_ent[k].cp;
                        if (semi) j++;
                        break;
                    }
                }
            }
            if (ok) {
                o += (size_t)cp_to_ascii(cp, out + o);
                i = j;
                continue;
            }
            out[o++] = '&';
            i++;
            continue;
        }
        int used = text_decode_char(s + i, n - i, g_latin1, &cp);
        i += (size_t)used;
        o += (size_t)cp_to_ascii(cp, out + o);
    }
    out[o] = 0;
    return (int)o;
}

// ---------------------------------------------------------------
// Colours
// ---------------------------------------------------------------
static const struct { const char *n; rgb_t c; } g_colors[] = {
    { "black", 0x000000 }, { "white", 0xFFFFFF }, { "red", 0xFF0000 }, { "green", 0x008000 }, { "blue", 0x0000FF },
    { "yellow", 0xFFFF00 }, { "cyan", 0x00FFFF }, { "aqua", 0x00FFFF }, { "magenta", 0xFF00FF }, { "fuchsia", 0xFF00FF },
    { "gray", 0x808080 }, { "grey", 0x808080 }, { "silver", 0xC0C0C0 }, { "maroon", 0x800000 }, { "olive", 0x808000 },
    { "lime", 0x00FF00 }, { "navy", 0x000080 }, { "purple", 0x800080 }, { "teal", 0x008080 }, { "orange", 0xFFA500 },
    { "darkgray", 0xA9A9A9 }, { "darkgrey", 0xA9A9A9 }, { "lightgray", 0xD3D3D3 }, { "lightgrey", 0xD3D3D3 },
    { "dimgray", 0x696969 }, { "gainsboro", 0xDCDCDC }, { "whitesmoke", 0xF5F5F5 }, { "darkblue", 0x00008B },
    { "darkred", 0x8B0000 }, { "darkgreen", 0x006400 }, { "lightblue", 0xADD8E6 }, { "lightgreen", 0x90EE90 },
    { "pink", 0xFFC0CB }, { "brown", 0xA52A2A }, { "gold", 0xFFD700 }, { "beige", 0xF5F5DC }, { "ivory", 0xFFFFF0 },
    { "lightyellow", 0xFFFFE0 }, { "lightcyan", 0xE0FFFF }, { "steelblue", 0x4682B4 }, { "royalblue", 0x4169E1 },
    { "skyblue", 0x87CEEB }, { "crimson", 0xDC143C }, { "tomato", 0xFF6347 }, { "coral", 0xFF7F50 }, { "salmon", 0xFA8072 },
    { "khaki", 0xF0E68C }, { "violet", 0xEE82EE }, { "indigo", 0x4B0082 }, { "tan", 0xD2B48C }, { "chocolate", 0xD2691E },
    { "firebrick", 0xB22222 }, { "forestgreen", 0x228B22 }, { "seagreen", 0x2E8B57 }, { "slategray", 0x708090 },
    { "slategrey", 0x708090 }, { "darkslategray", 0x2F4F4F }, { "midnightblue", 0x191970 }, { "cornflowerblue", 0x6495ED },
    { "dodgerblue", 0x1E90FF }, { "orangered", 0xFF4500 }, { "darkorange", 0xFF8C00 }, { "linen", 0xFAF0E6 },
    { "lavender", 0xE6E6FA }, { "honeydew", 0xF0FFF0 }, { "aliceblue", 0xF0F8FF }, { "azure", 0xF0FFFF },
    { "snow", 0xFFFAFA }, { "mintcream", 0xF5FFFA }, { "ghostwhite", 0xF8F8FF }, { "floralwhite", 0xFFFAF0 },
    { "oldlace", 0xFDF5E6 }, { "seashell", 0xFFF5EE }, { "wheat", 0xF5DEB3 }, { "cornsilk", 0xFFF8DC },
};

int parse_color(const char *s, rgb_t *out) {
    if (!s) return -1;
    while (is_space((unsigned char)*s)) s++;
    char v[32];
    size_t n = 0;
    while (s[n] && !is_space((unsigned char)s[n]) && s[n] != ';' && s[n] != '!' && n + 1 < sizeof(v)) { v[n] = (char)lower((unsigned char)s[n]); n++; }
    v[n] = 0;
    if (!n) return -1;
    const char *h = v[0] == '#' ? v + 1 : v;
    size_t hl = strlen(h);
    int allhex = hl > 0;
    for (size_t i = 0; i < hl; i++) if (!((h[i] >= '0' && h[i] <= '9') || (h[i] >= 'a' && h[i] <= 'f'))) allhex = 0;
    if (allhex && (hl == 3 || hl == 6) && (v[0] == '#' || hl == 6)) {
        uint32_t x = (uint32_t)strtoul(h, 0, 16);
        if (hl == 3) x = ((x >> 8 & 15) * 0x110000) | ((x >> 4 & 15) * 0x1100) | ((x & 15) * 0x11);
        *out = x;
        return 0;
    }
    if (!strncmp(v, "rgb", 3)) {
        const char *p = strchr(s, '(');
        if (!p) return -1;
        p++;
        int c[3];
        for (int i = 0; i < 3; i++) {
            while (is_space((unsigned char)*p) || *p == ',') p++;
            char *end;
            long x = strtol(p, &end, 10);
            if (end == p) return -1;
            while (*end == '.' || (*end >= '0' && *end <= '9')) end++;
            if (*end == '%') { x = x * 255 / 100; end++; }
            c[i] = x < 0 ? 0 : x > 255 ? 255 : (int)x;
            p = end;
        }
        *out = (rgb_t)((c[0] << 16) | (c[1] << 8) | c[2]);
        return 0;
    }
    for (size_t i = 0; i < sizeof(g_colors) / sizeof(g_colors[0]); i++)
        if (!strcmp(v, g_colors[i].n)) { *out = g_colors[i].c; return 0; }
    return -1;
}

// ---------------------------------------------------------------
// Tree building
// ---------------------------------------------------------------
typedef struct {
    doc_t   *d;
    node_t  *stack[MAX_DEPTH];
    int      depth;                 // stack[0] = root
    int      form;                  // current open <form> index, -1
    int      in_pre;                // drop the first newline after <pre>/<textarea>
    char    *tmp;                   // decode scratch
    size_t   tmpcap;
} builder_t;

const char *node_attr(const node_t *n, const char *name) {
    if (!n || n->is_text) return 0;
    for (int i = 0; i < n->nattr; i++) if (!strcmp(n->attr[i].name, name)) return n->attr[i].value;
    return 0;
}

static node_t *new_node(builder_t *b) {
    if (b->d->nodes >= MAX_NODES) return 0;
    node_t *n = (node_t *)ar_alloc(&b->d->ar, sizeof(node_t));
    if (!n) return 0;
    n->ctl = -1; n->img = -1; n->form = -1;
    b->d->nodes++;
    return n;
}
static void append(node_t *parent, node_t *n) {
    n->parent = parent;
    if (parent->last) parent->last->next = n; else parent->first = n;
    parent->last = n;
}
static node_t *cur(builder_t *b) { return b->stack[b->depth]; }
static void pop_to(builder_t *b, int level) { if (level >= 1 && level <= b->depth) b->depth = level - 1; }
// Deepest open element of this tag, stopping at a boundary tag; -1 if none.
static int find_open(builder_t *b, int tag, const int *stop) {
    for (int i = b->depth; i >= 1; i--) {
        int t = b->stack[i]->tag;
        if (t == tag) return i;
        for (const int *s = stop; s && *s; s++) if (t == *s) return -1;
    }
    return -1;
}
static const int g_scope[] = { T_TABLE, T_TD, T_TH, T_CAPTION, T_BUTTON, T_HTML, 0 };
static const int g_list_scope[] = { T_UL, T_OL, T_TABLE, T_TD, T_TH, T_MENU, T_DIR, 0 };
static const int g_dl_scope[] = { T_DL, T_TABLE, T_TD, T_TH, 0 };
static const int g_table_scope[] = { T_TABLE, 0 };
static const int g_row_scope[] = { T_TR, T_TABLE, 0 };
static const int g_select_scope[] = { T_SELECT, 0 };

static void add_text(builder_t *b, const char *src, size_t n, int raw_newlines) {
    if (!n) return;
    node_t *parent = cur(b);
    // whitespace between table / list parts carries no content
    int ws = 1;
    for (size_t i = 0; i < n; i++) if (!is_space((unsigned char)src[i])) { ws = 0; break; }
    if (ws) {
        int t = parent->tag;
        if (t == T_TABLE || t == T_TBODY || t == T_THEAD || t == T_TFOOT || t == T_TR || t == T_UL || t == T_OL ||
            t == T_DL || t == T_SELECT || t == T_HEAD || t == T_HTML || t == T_COLGROUP || t == T_OPTGROUP) return;
    }
    if (b->tmpcap < n * 4 + 16) {
        size_t nc = n * 4 + 16;
        char *t = (char *)realloc(b->tmp, nc);
        if (!t) return;
        b->tmp = t; b->tmpcap = nc;
    }
    int len = decode_entities(src, n, b->tmp, b->tmpcap, 0);
    (void)raw_newlines;
    const char *txt = b->tmp;
    if (b->in_pre) {
        if (len && txt[0] == '\n') { txt++; len--; }
        b->in_pre = 0;
    }
    if (len <= 0) return;
    // tables: text directly in a table goes before it in real browsers; keep it in the table
    node_t *last = parent->last;
    if (last && last->is_text) {
        size_t ol = strlen(last->text);
        char *nt = (char *)ar_alloc(&b->d->ar, ol + (size_t)len + 1);
        if (!nt) return;
        memcpy(nt, last->text, ol); memcpy(nt + ol, txt, (size_t)len); nt[ol + (size_t)len] = 0;
        last->text = nt;
        return;
    }
    node_t *t = new_node(b);
    if (!t) return;
    t->is_text = 1;
    t->text = ar_strndup(&b->d->ar, txt, (size_t)len);
    append(parent, t);
}

static void push(builder_t *b, node_t *n) {
    append(cur(b), n);
    if (b->depth + 1 < MAX_DEPTH) b->stack[++b->depth] = n;
}

static void start_tag(builder_t *b, node_t *n) {
    int t = n->tag;
    int i;
    if (t == T_HTML) {                      // merge attributes onto the root, no new node
        return;
    }
    if (t == T_BODY) {
        // one body: <body> attributes go on the first one
        node_t *root = b->stack[0];
        for (node_t *c = root->first; c; c = c->next) if (!c->is_text && c->tag == T_BODY) { if (!c->nattr) { c->attr = n->attr; c->nattr = n->nattr; } return; }
        append(root, n);
        b->depth = 0;
        b->stack[++b->depth] = n;
        return;
    }
    if (t == T_HEAD) { append(b->stack[0], n); if (b->depth + 1 < MAX_DEPTH) b->stack[++b->depth] = n; return; }
    // leaving <head> implicitly: any body content
    if (cur(b)->tag == T_HEAD && t != T_TITLE && t != T_META && t != T_LINK && t != T_BASE && t != T_STYLE && t != T_SCRIPT && t != T_NOSCRIPT)
        b->depth--;
    if (closes_p(t) && (i = find_open(b, T_P, g_scope)) > 0) pop_to(b, i);
    if (is_heading(t) && is_heading(cur(b)->tag)) b->depth--;
    if (t == T_LI && (i = find_open(b, T_LI, g_list_scope)) > 0) pop_to(b, i);
    if ((t == T_DT || t == T_DD) && ((i = find_open(b, T_DT, g_dl_scope)) > 0 || (i = find_open(b, T_DD, g_dl_scope)) > 0)) pop_to(b, i);
    if (t == T_OPTION && cur(b)->tag == T_OPTION) b->depth--;
    if (t == T_OPTGROUP) { if (cur(b)->tag == T_OPTION) b->depth--; if (cur(b)->tag == T_OPTGROUP) b->depth--; }
    if (t == T_A && (i = find_open(b, T_A, g_scope)) > 0) pop_to(b, i);
    if (t == T_BUTTON && (i = find_open(b, T_BUTTON, g_scope + 1)) > 0) pop_to(b, i);
    if (t == T_FORM && b->form >= 0 && find_open(b, T_FORM, 0) > 0) return;   // no nested forms
    if (t == T_TR || t == T_THEAD || t == T_TBODY || t == T_TFOOT) {
        if ((i = find_open(b, T_TR, g_table_scope)) > 0) pop_to(b, i);
        if (t != T_TR) {
            if ((i = find_open(b, T_TBODY, g_table_scope)) > 0) pop_to(b, i);
            if ((i = find_open(b, T_THEAD, g_table_scope)) > 0) pop_to(b, i);
            if ((i = find_open(b, T_TFOOT, g_table_scope)) > 0) pop_to(b, i);
        }
    }
    if (t == T_TD || t == T_TH) {
        if ((i = find_open(b, T_TD, g_row_scope)) > 0) pop_to(b, i);
        if ((i = find_open(b, T_TH, g_row_scope)) > 0) pop_to(b, i);
        // a cell needs a row
        if (find_open(b, T_TR, g_table_scope) < 0 && find_open(b, T_TABLE, 0) > 0) {
            node_t *tr = new_node(b);
            if (tr) { tr->tag = T_TR; push(b, tr); }
        }
    }
    if (t == T_CAPTION || t == T_COLGROUP) {
        if ((i = find_open(b, T_TR, g_table_scope)) > 0) pop_to(b, i);
    }
    if (t == T_TABLE && cur(b)->tag == T_TABLE) b->depth--;    // <table><table>: the second closes the first
    if (b->form >= 0 && (t == T_INPUT || t == T_TEXTAREA || t == T_SELECT || t == T_BUTTON)) n->form = b->form;
    if (is_void(t)) { append(cur(b), n); return; }
    push(b, n);
    if (t == T_PRE || t == T_LISTING || t == T_TEXTAREA) b->in_pre = 1;
}

static void end_tag(builder_t *b, int t) {
    int i;
    if (t == T_UNKNOWN || t == T_HTML || t == T_BODY) return;
    if (t == T_BR) { node_t *n = new_node(b); if (n) { n->tag = T_BR; append(cur(b), n); } return; }
    if (t == T_P) {
        if ((i = find_open(b, T_P, g_scope)) > 0) pop_to(b, i);
        else { node_t *n = new_node(b); if (n) { n->tag = T_P; append(cur(b), n); } }   // "</p>" alone makes an empty paragraph
        return;
    }
    if (t == T_FORM) { if ((i = find_open(b, T_FORM, 0)) > 0) pop_to(b, i); b->form = -1; return; }
    if (t == T_LI) { if ((i = find_open(b, T_LI, g_list_scope)) > 0) pop_to(b, i); return; }
    if (t == T_TD || t == T_TH || t == T_TR || t == T_TBODY || t == T_THEAD || t == T_TFOOT || t == T_CAPTION) {
        if ((i = find_open(b, t, g_table_scope)) > 0) pop_to(b, i);
        return;
    }
    if (t == T_OPTION || t == T_OPTGROUP) { if ((i = find_open(b, t, g_select_scope)) > 0) pop_to(b, i); return; }
    if (is_heading(t)) {
        for (i = b->depth; i >= 1; i--) if (is_heading(b->stack[i]->tag)) { pop_to(b, i); return; }
        return;
    }
    // generic: the nearest open element with this tag, but not across a table cell
    static const int stop[] = { T_TD, T_TH, T_TABLE, T_CAPTION, T_HTML, 0 };
    if (t == T_TABLE) { if ((i = find_open(b, T_TABLE, 0)) > 0) pop_to(b, i); return; }
    if ((i = find_open(b, t, stop)) > 0) pop_to(b, i);
}

// Skip "<!-- ... -->" etc.; returns the position after it.
static size_t skip_markup_decl(const char *s, size_t n, size_t i) {
    if (i + 3 < n && s[i + 2] == '-' && s[i + 3] == '-') {
        for (size_t j = i + 4; j + 2 < n; j++) if (s[j] == '-' && s[j + 1] == '-' && s[j + 2] == '>') return j + 3;
        // "<!-->" and unterminated comments
        if (i + 4 < n && s[i + 4] == '>') return i + 5;
        return n;
    }
    const char *gt = memchr(s + i, '>', n - i);
    return gt ? (size_t)(gt - s) + 1 : n;
}

// Case-insensitive search for "</name" from i; returns its index or n.
static size_t find_end_tag(const char *s, size_t n, size_t i, const char *name) {
    size_t nl = strlen(name);
    for (size_t j = i; j + 2 + nl <= n; j++) {
        if (s[j] != '<' || s[j + 1] != '/') continue;
        size_t k = 0;
        while (k < nl && lower((unsigned char)s[j + 2 + k]) == name[k]) k++;
        if (k == nl && (j + 2 + nl == n || !is_alnum((unsigned char)s[j + 2 + nl]))) return j;
    }
    return n;
}

static char *attr_value(builder_t *b, const char *v, size_t vl) {
    if (b->tmpcap < vl * 4 + 16) {
        size_t nc = vl * 4 + 16;
        char *t = (char *)realloc(b->tmp, nc);
        if (!t) return ar_strndup(&b->d->ar, "", 0);
        b->tmp = t; b->tmpcap = nc;
    }
    int len = decode_entities(v, vl, b->tmp, b->tmpcap, 1);
    for (int i = 0; i < len; i++) if (b->tmp[i] == NBSP) b->tmp[i] = ' ';
    return ar_strndup(&b->d->ar, b->tmp, (size_t)len);
}

// Parse a tag starting at s[i] == '<'. Returns the index after it.
static size_t parse_tag(builder_t *b, const char *s, size_t n, size_t i) {
    int end = s[i + 1] == '/';
    size_t j = i + 1 + (size_t)end;
    size_t ns = j;
    while (j < n && !is_space((unsigned char)s[j]) && s[j] != '>' && s[j] != '/') j++;
    int tag = tag_lookup(s + ns, j - ns);
    attr_t attrs[MAX_ATTRS];
    int na = 0;
    int self_close = 0;
    // attributes
    while (j < n && s[j] != '>') {
        while (j < n && (is_space((unsigned char)s[j]) || s[j] == '/')) { if (s[j] == '/' && j + 1 < n && s[j + 1] == '>') self_close = 1; j++; }
        if (j >= n || s[j] == '>') break;
        size_t an = j;
        while (j < n && !is_space((unsigned char)s[j]) && s[j] != '>' && s[j] != '=' && (s[j] != '/' || j == an)) j++;
        size_t anl = j - an;
        while (j < n && is_space((unsigned char)s[j])) j++;
        const char *v = ""; size_t vl = 0;
        if (j < n && s[j] == '=') {
            j++;
            while (j < n && is_space((unsigned char)s[j])) j++;
            if (j < n && (s[j] == '"' || s[j] == '\'')) {
                char q = s[j++];
                v = s + j;
                const char *e = memchr(s + j, q, n - j);
                vl = e ? (size_t)(e - v) : n - j;
                j += vl + (e ? 1 : 0);
            } else {
                v = s + j;
                while (j < n && !is_space((unsigned char)s[j]) && s[j] != '>') j++;
                vl = (size_t)(s + j - v);
            }
        }
        if (!end && anl && anl < 64 && na < MAX_ATTRS && tag != T_UNKNOWN) {
            char nm[64];
            for (size_t k = 0; k < anl; k++) nm[k] = (char)lower((unsigned char)s[an + k]);
            nm[anl] = 0;
            int dup = 0;
            for (int k = 0; k < na; k++) if (!strcmp(attrs[k].name, nm)) dup = 1;
            if (!dup) {
                attrs[na].name = ar_strndup(&b->d->ar, nm, anl);
                attrs[na].value = attr_value(b, v, vl > 65536 ? 65536 : vl);
                if (attrs[na].name && attrs[na].value) na++;
            }
        }
        if (anl == 0 && j < n && s[j] != '>') j++;      // stray character: move on
    }
    size_t after = j < n ? j + 1 : n;
    if (end) { end_tag(b, tag); return after; }
    if (tag == T_UNKNOWN) return after;                 // unknown elements: their content still shows
    // raw text elements
    if (tag == T_SCRIPT || tag == T_STYLE || tag == T_TEMPLATE || tag == T_SVG || tag == T_IFRAME ||
        tag == T_XMP || tag == T_TEXTAREA || tag == T_TITLE) {
        const char *name = tag == T_SVG ? (lower((unsigned char)s[ns]) == 'm' ? "math" : "svg") : tag_name(tag);
        if (self_close && tag == T_SVG) return after;
        size_t close = find_end_tag(s, n, after, name);
        size_t gt = close;
        if (close < n) { const char *e = memchr(s + close, '>', n - close); gt = e ? (size_t)(e - s) + 1 : n; }
        if (tag == T_TITLE || tag == T_TEXTAREA || tag == T_XMP) {
            node_t *el = new_node(b);
            if (!el) return gt;
            el->tag = (uint8_t)tag;
            el->attr = (attr_t *)ar_alloc(&b->d->ar, sizeof(attr_t) * (size_t)(na ? na : 1));
            if (el->attr) { memcpy(el->attr, attrs, sizeof(attr_t) * (size_t)na); el->nattr = (uint16_t)na; }
            start_tag(b, el);
            if (tag == T_XMP) b->in_pre = 0;
            if (close > after) {
                if (tag == T_XMP) {
                    // literal text, no references
                    node_t *t = new_node(b);
                    if (t) { t->is_text = 1; t->text = ar_strndup(&b->d->ar, s + after, close - after); append(cur(b), t); }
                } else add_text(b, s + after, close - after, 1);
            }
            end_tag(b, tag);
        }
        // <iframe>: show a link to its page instead
        if (tag == T_IFRAME) {
            node_t *el = new_node(b);
            if (el) {
                el->tag = T_IFRAME;
                el->attr = (attr_t *)ar_alloc(&b->d->ar, sizeof(attr_t) * (size_t)(na ? na : 1));
                if (el->attr) { memcpy(el->attr, attrs, sizeof(attr_t) * (size_t)na); el->nattr = (uint16_t)na; }
                append(cur(b), el);
            }
        }
        return gt;
    }
    if (tag == T_PLAINTEXT) {
        node_t *el = new_node(b);
        if (el) { el->tag = T_PRE; start_tag(b, el); node_t *t = new_node(b); if (t) { t->is_text = 1; t->text = ar_strndup(&b->d->ar, s + after, n - after); append(cur(b), t); } }
        return n;
    }
    node_t *el = new_node(b);
    if (!el) return after;
    el->tag = (uint8_t)tag;
    if (na) {
        el->attr = (attr_t *)ar_alloc(&b->d->ar, sizeof(attr_t) * (size_t)na);
        if (el->attr) { memcpy(el->attr, attrs, sizeof(attr_t) * (size_t)na); el->nattr = (uint16_t)na; }
    }
    if (tag == T_FORM) {
        if (b->form >= 0 && find_open(b, T_FORM, 0) > 0) return after;
        doc_t *d = b->d;
        if (d->nform >= d->capform) {
            int nc = d->capform ? d->capform * 2 : 8;
            form_t *f = (form_t *)realloc(d->form, sizeof(form_t) * (size_t)nc);
            if (!f) return after;
            d->form = f; d->capform = nc;
        }
        form_t *f = &d->form[d->nform];
        memset(f, 0, sizeof(*f));
        const char *act = node_attr(el, "action");
        char resolved[URL_MAX];
        if (!act || !*act || url_resolve(d->base, act, resolved, sizeof(resolved)) < 0) snprintf(resolved, sizeof(resolved), "%s", d->base);
        char *hash = strchr(resolved, '#'); if (hash) *hash = 0;
        f->action = ar_strndup(&d->ar, resolved, strlen(resolved));
        const char *m = node_attr(el, "method");
        f->post = m && (m[0] == 'p' || m[0] == 'P');
        const char *et = node_attr(el, "enctype");
        f->multipart = et && strstr(et, "multipart") != 0;
        el->form = d->nform;
        b->form = d->nform++;
    }
    start_tag(b, el);
    if (tag == T_BASE) {
        const char *h = node_attr(el, "href");
        char nb[URL_MAX];
        if (h && url_resolve(b->d->base, h, nb, sizeof(nb)) == 0 && (!strncmp(nb, "http", 4) || !strncmp(nb, "file:", 5)))
            snprintf(b->d->base, sizeof(b->d->base), "%s", nb);
    }
    return after;
}

// ---------------------------------------------------------------
// After parsing: title, refresh, colours, controls, images
// ---------------------------------------------------------------
static void text_of(const node_t *n, buf_t *out, size_t max) {
    for (const node_t *c = n->first; c && out->len < max; c = c->next) {
        if (c->is_text) buf_puts(out, c->text);
        else text_of(c, out, max);
    }
}

static control_t *new_control(doc_t *d, node_t *n, int type) {
    if (d->nctl >= d->capctl) {
        int nc = d->capctl ? d->capctl * 2 : 16;
        control_t *c = (control_t *)realloc(d->ctl, sizeof(control_t) * (size_t)nc);
        if (!c) return 0;
        d->ctl = c; d->capctl = nc;
    }
    control_t *c = &d->ctl[d->nctl];
    memset(c, 0, sizeof(*c));
    c->type = type;
    c->node = n;
    c->form = n->form;
    const char *nm = node_attr(n, "name");
    c->name = (char *)(nm ? nm : "");
    c->disabled = node_attr(n, "disabled") != 0;
    c->readonly = node_attr(n, "readonly") != 0;
    const char *ml = node_attr(n, "maxlength");
    c->maxlen = ml ? atoi(ml) : 0;
    if (c->maxlen <= 0 || c->maxlen > 32768) c->maxlen = 32768;
    n->ctl = d->nctl++;
    return c;
}
static void set_value(control_t *c, const char *v) {
    size_t l = strlen(v);
    size_t cap = l + 64;
    char *p = (char *)malloc(cap);
    if (!p) return;
    memcpy(p, v, l + 1);
    free(c->value);
    c->value = p; c->value_cap = cap;
    c->cursor = (int)l;
}

static void add_image(doc_t *d, node_t *n, const char *src) {
    if (!src || !*src || d->nimg >= 400) return;
    char url[URL_MAX];
    if (url_resolve(d->base, src, url, sizeof(url)) < 0) return;
    if (strncmp(url, "http", 4) && strncmp(url, "file:", 5) && strncmp(url, "data:", 5)) return;
    // the same picture twice is loaded once
    for (int i = 0; i < d->nimg; i++) if (!strcmp(d->img[i].src, url)) { n->img = i; return; }
    if (d->nimg >= d->capimg) {
        int nc = d->capimg ? d->capimg * 2 : 16;
        image_t *im = (image_t *)realloc(d->img, sizeof(image_t) * (size_t)nc);
        if (!im) return;
        d->img = im; d->capimg = nc;
    }
    image_t *im = &d->img[d->nimg];
    memset(im, 0, sizeof(*im));
    // data: URLs can be long; keep them whole
    const char *keep = !strncmp(src, "data:", 5) ? src : url;
    im->src = ar_strndup(&d->ar, keep, strlen(keep));
    n->img = d->nimg++;
}

// First URL of a srcset ("a.png 1x, b.png 2x")
static void srcset_first(const char *ss, char *out, size_t cap) {
    while (*ss == ' ') ss++;
    size_t o = 0;
    while (*ss && *ss != ' ' && *ss != ',' && o + 1 < cap) out[o++] = *ss++;
    out[o] = 0;
}

static void walk(doc_t *d, node_t *n, int in_head, int depth) {
    if (depth > MAX_DEPTH + 8) return;
    for (node_t *c = n->first; c; c = c->next) {
        if (c->is_text) continue;
        switch (c->tag) {
        case T_TITLE:
            if (!d->title[0]) {
                buf_t t = {0};
                text_of(c, &t, 400);
                if (t.p) {
                    // collapse whitespace
                    size_t o = 0; int sp = 1;
                    for (size_t i = 0; i < t.len && o + 1 < sizeof(d->title); i++) {
                        char ch = (char)t.p[i];
                        if (is_space((unsigned char)ch) || ch == NBSP) { if (!sp) d->title[o++] = ' '; sp = 1; }
                        else { d->title[o++] = ch; sp = 0; }
                    }
                    while (o && d->title[o - 1] == ' ') o--;
                    d->title[o] = 0;
                }
                buf_free(&t);
            }
            break;
        case T_META: {
            const char *he = node_attr(c, "http-equiv");
            const char *ct = node_attr(c, "content");
            if (he && ct && (he[0] == 'r' || he[0] == 'R') && d->refresh_secs < 0) {
                d->refresh_secs = atoi(ct);
                // content="5; url=next.html"
                const char *u = 0;
                for (const char *q = ct; *q; q++)
                    if (lower((unsigned char)q[0]) == 'u' && lower((unsigned char)q[1]) == 'r' && lower((unsigned char)q[2]) == 'l') {
                        const char *e = q + 3;
                        while (is_space((unsigned char)*e)) e++;
                        if (*e == '=') { u = e + 1; break; }
                    }
                if (u) {
                    while (*u == ' ' || *u == '\'' || *u == '"') u++;
                    char tmp[URL_MAX];
                    size_t o = 0;
                    while (*u && *u != '\'' && *u != '"' && o + 1 < sizeof(tmp)) tmp[o++] = *u++;
                    tmp[o] = 0;
                    if (url_resolve(d->base, tmp, d->refresh_url, sizeof(d->refresh_url)) < 0) d->refresh_url[0] = 0;
                } else snprintf(d->refresh_url, sizeof(d->refresh_url), "%s", d->base);
            }
            break;
        }
        case T_BODY: {
            rgb_t col;
            if (parse_color(node_attr(c, "bgcolor"), &col) == 0) { d->bg = col; d->has_bg = 1; }
            if (parse_color(node_attr(c, "text"), &col) == 0) d->fg = col;
            if (parse_color(node_attr(c, "link"), &col) == 0) d->link = col;
            if (parse_color(node_attr(c, "vlink"), &col) == 0) d->vlink = col;
            break;
        }
        case T_IMG: {
            const char *src = node_attr(c, "src");
            char first[URL_MAX];
            // lazy-loading pages keep the real address elsewhere
            const char *lazy = node_attr(c, "data-src");
            if (!lazy) lazy = node_attr(c, "data-original");
            if (lazy && (!src || !strncmp(src, "data:", 5))) src = lazy;
            if (!src || !*src) {
                const char *ss = node_attr(c, "srcset");
                if (!ss) ss = node_attr(c, "data-srcset");
                if (ss) { srcset_first(ss, first, sizeof(first)); src = first; }
            }
            add_image(d, c, src);
            break;
        }
        case T_INPUT: {
            const char *ty = node_attr(c, "type");
            int type = C_TEXT;
            if (ty) {
                char t[16]; size_t k = 0;
                for (; ty[k] && k + 1 < sizeof(t); k++) t[k] = (char)lower((unsigned char)ty[k]);
                t[k] = 0;
                if (!strcmp(t, "password")) type = C_PASSWORD;
                else if (!strcmp(t, "checkbox")) type = C_CHECKBOX;
                else if (!strcmp(t, "radio")) type = C_RADIO;
                else if (!strcmp(t, "submit")) type = C_SUBMIT;
                else if (!strcmp(t, "reset")) type = C_RESET;
                else if (!strcmp(t, "button")) type = C_BUTTON;
                else if (!strcmp(t, "hidden")) type = C_HIDDEN;
                else if (!strcmp(t, "image")) type = C_IMAGE;
                else if (!strcmp(t, "file")) type = C_FILE;
            }
            control_t *ct = new_control(d, c, type);
            if (!ct) break;
            const char *v = node_attr(c, "value");
            if (type == C_SUBMIT) ct->label = (char *)(v ? v : "Submit");
            else if (type == C_RESET) ct->label = (char *)(v ? v : "Reset");
            else if (type == C_BUTTON) ct->label = (char *)(v ? v : "");
            else if (type == C_FILE) ct->label = (char *)"(file upload not supported)";
            if (type == C_CHECKBOX || type == C_RADIO) {
                ct->checked = ct->initial_checked = node_attr(c, "checked") != 0;
                v = v ? v : "on";
            }
            ct->initial = (char *)(v ? v : "");
            set_value(ct, ct->initial);
            const char *sz = node_attr(c, "size");
            ct->size = sz ? atoi(sz) : 20;
            if (ct->size < 2) ct->size = 2;
            if (ct->size > 80) ct->size = 80;
            if (type == C_IMAGE) {
                add_image(d, c, node_attr(c, "src"));
                const char *alt = node_attr(c, "alt");
                ct->label = (char *)(alt ? alt : "Submit");
            }
            break;
        }
        case T_TEXTAREA: {
            control_t *ct = new_control(d, c, C_TEXTAREA);
            if (!ct) break;
            buf_t t = {0};
            text_of(c, &t, 1 << 20);
            for (size_t i = 0; i < t.len; i++) if (t.p[i] == (uint8_t)NBSP) t.p[i] = ' ';
            ct->initial = ar_strndup(&d->ar, t.p ? (char *)t.p : "", t.len);
            buf_free(&t);
            set_value(ct, ct->initial ? ct->initial : "");
            ct->cursor = 0;
            const char *r = node_attr(c, "rows"), *co = node_attr(c, "cols");
            ct->rows = r ? atoi(r) : 3;
            ct->size = co ? atoi(co) : 40;
            if (ct->rows < 1) ct->rows = 1;
            if (ct->rows > 40) ct->rows = 40;
            if (ct->size < 4) ct->size = 4;
            if (ct->size > 100) ct->size = 100;
            break;
        }
        case T_SELECT: {
            control_t *ct = new_control(d, c, C_SELECT);
            if (!ct) break;
            // options, including inside <optgroup>
            node_t *opts[256];
            int no = 0;
            for (node_t *o = c->first; o && no < 256; o = o->next) {
                if (!o->is_text && o->tag == T_OPTION) opts[no++] = o;
                else if (!o->is_text && o->tag == T_OPTGROUP)
                    for (node_t *g = o->first; g && no < 256; g = g->next) if (!g->is_text && g->tag == T_OPTION) opts[no++] = g;
            }
            ct->nopt = no;
            ct->opt_text = (char **)ar_alloc(&d->ar, sizeof(char *) * (size_t)(no ? no : 1));
            ct->opt_value = (char **)ar_alloc(&d->ar, sizeof(char *) * (size_t)(no ? no : 1));
            if (!ct->opt_text || !ct->opt_value) { ct->nopt = 0; break; }
            int sel = 0;
            for (int k = 0; k < no; k++) {
                buf_t t = {0};
                text_of(opts[k], &t, 200);
                // trim and collapse
                char tmp[204]; size_t o = 0; int sp = 1;
                for (size_t i = 0; i < t.len && o + 1 < sizeof(tmp); i++) {
                    char ch = (char)t.p[i];
                    if (is_space((unsigned char)ch) || ch == NBSP) { if (!sp) tmp[o++] = ' '; sp = 1; } else { tmp[o++] = ch; sp = 0; }
                }
                while (o && tmp[o - 1] == ' ') o--;
                tmp[o] = 0;
                buf_free(&t);
                ct->opt_text[k] = ar_strndup(&d->ar, tmp, o);
                const char *v = node_attr(opts[k], "value");
                ct->opt_value[k] = v ? (char *)v : ct->opt_text[k];
                if (node_attr(opts[k], "selected")) sel = k;
            }
            ct->sel = ct->initial_sel = sel;
            break;
        }
        case T_BUTTON: {
            const char *ty = node_attr(c, "type");
            int type = C_SUBMIT;
            if (ty && (ty[0] == 'r' || ty[0] == 'R')) type = C_RESET;
            else if (ty && (ty[0] == 'b' || ty[0] == 'B')) type = C_BUTTON;
            control_t *ct = new_control(d, c, type);
            if (!ct) break;
            const char *v = node_attr(c, "value");
            ct->initial = (char *)(v ? v : "");
            set_value(ct, ct->initial);
            // the label is the button's content (laid out inside it)
            break;
        }
        }
        if (c->first) walk(d, c, in_head || c->tag == T_HEAD, depth + 1);
    }
}

doc_t *html_parse(const char *s, size_t n, const char *base_url, int latin1, int plain_text) {
    doc_t *d = (doc_t *)calloc(1, sizeof(doc_t));
    if (!d) return 0;
    snprintf(d->base, sizeof(d->base), "%s", base_url ? base_url : "about:blank");
    d->refresh_secs = -1;
    d->fg = 0x000000; d->bg = 0xFFFFFF; d->link = 0x0000EE; d->vlink = 0x551A8B;
    g_latin1 = latin1;
    builder_t b;
    memset(&b, 0, sizeof(b));
    b.d = d;
    b.form = -1;
    node_t *root = (node_t *)ar_alloc(&d->ar, sizeof(node_t));
    if (!root) { free(d); return 0; }
    root->tag = T_HTML; root->ctl = root->img = root->form = -1;
    d->root = root;
    b.stack[0] = root;
    if (plain_text) {
        d->plain = 1;
        node_t *pre = new_node(&b);
        if (pre) {
            pre->tag = T_PRE;
            push(&b, pre);
            // text is shown as it is: no references, no tags
            char *tmp = (char *)malloc(n * 4 + 16);
            if (tmp) {
                size_t o = 0, i = 0;
                while (i < n) {
                    uint32_t cp;
                    int used = text_decode_char((const uint8_t *)s + i, n - i, latin1, &cp);
                    i += (size_t)used;
                    o += (size_t)cp_to_ascii(cp, tmp + o);
                }
                node_t *t = new_node(&b);
                if (t) { t->is_text = 1; t->text = ar_strndup(&d->ar, tmp, o); append(pre, t); }
                free(tmp);
            }
        }
        return d;
    }
    size_t i = 0;
    // skip a UTF-8 byte order mark
    if (n >= 3 && (uint8_t)s[0] == 0xEF && (uint8_t)s[1] == 0xBB && (uint8_t)s[2] == 0xBF) i = 3;
    while (i < n) {
        if (s[i] == '<' && i + 1 < n) {
            char c1 = s[i + 1];
            if (c1 == '!' || c1 == '?') { i = skip_markup_decl(s, n, i); continue; }
            if (is_alpha((unsigned char)c1) || (c1 == '/' && i + 2 < n && is_alpha((unsigned char)s[i + 2]))) {
                i = parse_tag(&b, s, n, i);
                continue;
            }
            if (c1 == '/' && i + 2 < n && s[i + 2] == '>') { i += 3; continue; }
        }
        // text up to the next '<' that may start markup
        size_t j = i + 1;
        while (j < n && s[j] != '<') j++;
        add_text(&b, s + i, j - i, 0);
        i = j;
    }
    free(b.tmp);
    walk(d, root, 0, 0);
    return d;
}

void doc_free(doc_t *d) {
    if (!d) return;
    for (int i = 0; i < d->nctl; i++) free(d->ctl[i].value);
    for (int i = 0; i < d->nimg; i++) image_free(&d->img[i]);
    free(d->ctl);
    free(d->form);
    free(d->img);
    ar_free(&d->ar);
    free(d);
}
