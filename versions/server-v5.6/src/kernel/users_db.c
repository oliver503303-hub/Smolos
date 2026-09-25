// SmolOS — C:\system\users.cfg: parse and format (v5.4). See users_db.h.
//
//   # comment lines
//   version=1
//   next_uid=1002
//   www_editors=0
//   user=1000:Oliver:admin:pbkdf2-sha256$50000$<salt hex>$<key hex>:<NT hash hex or empty>
//   user=1001:bob:standard::
//   end=<CRC-32 of every byte before this line, 8 hex digits>
//
// The kernel writes the file whole (users.new, then renamed into place);
// the checksum line makes a file cut short by a crash look damaged
// instead of like a shorter list of accounts, and the kernel then falls
// back to the previous copy. The parser trusts nothing: every field is
// checked for shape and range, names must be valid account names and
// unique without case, uids unique and below next_uid, and there must be
// at least one Administrator.

#include "users_db.h"
#include "acc.h"

static size_t slen(const char *s) { size_t n = 0; while (s[n]) n++; return n; }
static int mcmp(const void *a, const void *b, size_t n) {
    const uint8_t *x = (const uint8_t *)a, *y = (const uint8_t *)b;
    for (size_t i = 0; i < n; i++) if (x[i] != y[i]) return 1;
    return 0;
}
static int is_hex_lower(char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); }
static int is_digit(char c) { return c >= '0' && c <= '9'; }

uint32_t users_crc32(const void *p, size_t n) {
    const uint8_t *b = (const uint8_t *)p;
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < n; i++) {
        crc ^= b[i];
        for (int k = 0; k < 8; k++) crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1)));
    }
    return ~crc;
}

// Decimal number of 1..9 digits in [s, e): value, or -1.
static long num(const char *s, const char *e) {
    if (e <= s || e - s > 9) return -1;
    long v = 0;
    for (const char *p = s; p < e; p++) { if (!is_digit(*p)) return -1; v = v * 10 + (*p - '0'); }
    return v;
}
static int hexrun(const char *s, int n) { for (int i = 0; i < n; i++) if (!is_hex_lower(s[i])) return 0; return 1; }

int users_rec_valid(const char *rec) {
    if (!rec) return 0;
    size_t n = slen(rec);
    if (n == 0) return 1;                                // no password
    if (n == 1 && rec[0] == '!') return 1;               // locked: no password matches
    if (n >= USER_REC_MAX) return 0;
    const char *P = "pbkdf2-sha256$", *F = "fnv1a$";
    size_t pl = slen(P), fl = slen(F);
    if (n > pl && !mcmp(rec, P, pl)) {
        const char *s = rec + pl, *e = s;
        while (is_digit(*e)) e++;
        long it = num(s, e);
        if (it < 1 || it > 2000000 || *e != '$') return 0;
        e++;
        if (slen(e) != 32 + 1 + 64 || !hexrun(e, 32) || e[32] != '$' || !hexrun(e + 33, 64)) return 0;
        return 1;
    }
    if (n == fl + 16 && !mcmp(rec, F, fl)) return hexrun(rec + fl, 16);
    return 0;
}

static void db_clear(users_db_t *db) {
    uint8_t *p = (uint8_t *)db;
    for (size_t i = 0; i < sizeof(*db); i++) p[i] = 0;
}

// One "user=" value: uid:name:type:rec:nthash
static int parse_user(const char *v, const char *end, users_rec_t *u) {
    const char *f[6]; int nf = 0;
    f[nf++] = v;
    for (const char *p = v; p < end; p++) {
        if (*p == ':') { if (nf >= 5) return -1; f[nf++] = p + 1; }
        else if ((unsigned char)*p < 0x21 || (unsigned char)*p > 0x7E) return -1;
    }
    if (nf != 5) return -1;
    f[5] = end + 1;                                      // so f[i+1]-1 is the end of field i
    long uid = num(f[0], f[1] - 1);
    if (uid < (long)ACC_UID_FIRST || uid > 0xFFFFFF) return -1;
    u->uid = (uint32_t)uid;
    size_t nl = (size_t)(f[2] - 1 - f[1]);
    if (nl == 0 || nl >= USER_NAME_MAX) return -1;
    for (size_t i = 0; i < nl; i++) u->name[i] = f[1][i];
    u->name[nl] = 0;
    if (!acc_name_valid(u->name)) return -1;
    size_t tl = (size_t)(f[3] - 1 - f[2]);
    if (tl == 5 && !mcmp(f[2], "admin", 5)) u->admin = 1;
    else if (tl == 8 && !mcmp(f[2], "standard", 8)) u->admin = 0;
    else return -1;
    size_t rl = (size_t)(f[4] - 1 - f[3]);
    if (rl >= USER_REC_MAX) return -1;
    for (size_t i = 0; i < rl; i++) u->rec[i] = f[3][i];
    u->rec[rl] = 0;
    if (!users_rec_valid(u->rec)) return -1;
    size_t hl = (size_t)(end - f[4]);
    if (hl != 0 && hl != 32) return -1;
    if (hl == 32 && !hexrun(f[4], 32)) return -1;
    for (size_t i = 0; i < hl; i++) u->nthash[i] = f[4][i];
    u->nthash[hl] = 0;
    return 0;
}

int users_db_parse(const char *text, size_t len, users_db_t *db) {
    db_clear(db);
    if (!text || len == 0 || len > 65536) return -1;
    // the checksum line is the last line: "end=xxxxxxxx" with an optional "\n"
    size_t L = len;
    if (text[L - 1] == '\n') L--;
    if (L < 12) return -1;
    const char *endl = text + L - 12;
    if (mcmp(endl, "end=", 4) || !hexrun(endl + 4, 8)) return -1;
    if (endl != text && endl[-1] != '\n') return -1;
    uint32_t want = 0;
    for (int i = 0; i < 8; i++) { char c = endl[4 + i]; want = (want << 4) | (uint32_t)(c <= '9' ? c - '0' : c - 'a' + 10); }
    size_t body = (size_t)(endl - text);
    if (users_crc32(text, body) != want) return -1;

    users_db_t d; db_clear(&d);
    int have_version = 0, have_next = 0;
    const char *p = text, *stop = text + body;
    while (p < stop) {
        const char *e = p;
        while (e < stop && *e != '\n') e++;
        if (e == stop) return -1;                        // every line ends with \n before the checksum
        const char *le = e;
        if (le > p && le[-1] == '\r') le--;
        if (le > p && *p != '#') {
            const char *eq = p;
            while (eq < le && *eq != '=') eq++;
            if (eq == le) return -1;
            size_t kl = (size_t)(eq - p);
            const char *v = eq + 1;
            if (kl == 7 && !mcmp(p, "version", 7)) {
                if (num(v, le) != 1) return -1;
                have_version = 1;
            } else if (kl == 8 && !mcmp(p, "next_uid", 8)) {
                long n = num(v, le);
                if (n < (long)ACC_UID_FIRST || n > 0x1000000) return -1;
                d.next_uid = (uint32_t)n; have_next = 1;
            } else if (kl == 11 && !mcmp(p, "www_editors", 11)) {
                long n = num(v, le);
                if (n != 0 && n != 1) return -1;
                d.www_editors = (int)n;
            } else if (kl == 4 && !mcmp(p, "user", 4)) {
                if (d.n >= USERS_MAX) return -1;
                if (parse_user(v, le, &d.u[d.n]) < 0) return -1;
                d.n++;
            }
            // other keys: ignored (a later version may add some)
        }
        p = e + 1;
    }
    if (!have_version || !have_next || d.n == 0) return -1;
    int admins = 0;
    for (int i = 0; i < d.n; i++) {
        if (d.u[i].admin) admins++;
        if (d.u[i].uid >= d.next_uid) return -1;
        for (int j = 0; j < i; j++)
            if (d.u[j].uid == d.u[i].uid || acc_ieq(d.u[j].name, d.u[i].name)) return -1;
    }
    if (!admins) return -1;
    *db = d;
    return 0;
}

// bounded appender
typedef struct { char *o; size_t cap, n; int bad; } out_t;
static void put(out_t *w, const char *s) {
    for (; *s; s++) { if (w->n + 1 >= w->cap) { w->bad = 1; return; } w->o[w->n++] = *s; }
    w->o[w->n] = 0;
}
static void put_u(out_t *w, uint32_t v) {
    char b[12]; int i = 11; b[i] = 0;
    do { b[--i] = (char)('0' + v % 10); v /= 10; } while (v && i > 0);
    put(w, b + i);
}

int users_db_format(const users_db_t *db, char *out, size_t cap) {
    if (!out || cap < 16) return -1;
    out_t w = { out, cap, 0, 0 };
    out[0] = 0;
    put(&w, "# SmolOS user accounts. Control Panel > User Accounts keeps this file;\n"
            "# only SYSTEM can read it. Do not edit it: the last line is a checksum.\n");
    put(&w, "version=1\nnext_uid="); put_u(&w, db->next_uid);
    put(&w, "\nwww_editors="); put(&w, db->www_editors ? "1" : "0"); put(&w, "\n");
    for (int i = 0; i < db->n && i < USERS_MAX; i++) {
        const users_rec_t *u = &db->u[i];
        put(&w, "user="); put_u(&w, u->uid); put(&w, ":"); put(&w, u->name);
        put(&w, u->admin ? ":admin:" : ":standard:");
        put(&w, u->rec); put(&w, ":"); put(&w, u->nthash); put(&w, "\n");
    }
    if (w.bad) return -1;
    uint32_t crc = users_crc32(out, w.n);
    char tail[16] = "end=";
    for (int i = 0; i < 8; i++) tail[4 + i] = "0123456789abcdef"[(crc >> (28 - 4 * i)) & 15];
    tail[12] = '\n'; tail[13] = 0;
    put(&w, tail);
    if (w.bad) return -1;
    return (int)w.n;
}
