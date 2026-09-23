// SmolOS — the account list file C:\system\users.cfg (v5.4): parse and
// format. Pure code (no kernel calls), so tools/test_users.c builds it on
// Linux and fuzzes the parser. The kernel side (loading, saving, logins,
// the rules) is users.c.
#ifndef SMOLOS_USERS_DB_H
#define SMOLOS_USERS_DB_H
#include <stddef.h>
#include <stdint.h>

#define USERS_MAX       16
#define USER_NAME_MAX   21        // 20 characters + NUL
#define USER_REC_MAX    160       // "pbkdf2-sha256$<iter>$<32 hex>$<64 hex>", "fnv1a$<16 hex>" (before v5.1),
                                  // "!" (locked) or "" (no password)

typedef struct {
    uint32_t uid;                 // >= 1000, never reused
    char     name[USER_NAME_MAX];
    int      admin;               // 1 = Administrator, 0 = Standard user
    char     rec[USER_REC_MAX];   // password record ("" = no password)
    char     nthash[33];          // file sharing password: NT hash in hex ("" = none)
} users_rec_t;

typedef struct {
    users_rec_t u[USERS_MAX];
    int         n;
    uint32_t    next_uid;
    int         www_editors;      // Standard users may change C:\www
} users_db_t;

// 0 = a complete, valid file; -1 = anything else (missing checksum line,
// wrong checksum, a bad line, duplicate names or uids, no Administrator).
// On -1 `db` is left empty.
int      users_db_parse(const char *text, size_t len, users_db_t *db);
// The file text for `db` (with its checksum line), or -1 if `cap` is too small.
int      users_db_format(const users_db_t *db, char *out, size_t cap);
uint32_t users_crc32(const void *p, size_t n);
int      users_rec_valid(const char *rec);   // the shape of a password record (not whether it matches)
#endif
