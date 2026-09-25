// SmolOS — who may do what with which file (v5.4). See acc.c.
//
// Pure code with no kernel dependencies: the kernel calls it from vfs.c
// for every open / stat / list / create / delete / rename, and
// tools/test_access.c builds the very same file on Linux (ASan, UBSan)
// to test and fuzz it.
#ifndef SMOLOS_ACC_H
#define SMOLOS_ACC_H
#include <stdint.h>

#define ACC_UID_SYSTEM 0u        // the kernel itself and the network services
#define ACC_UID_NOBODY 1u        // no one is logged on: nothing is allowed
#define ACC_UID_FIRST  1000u     // user accounts count up from here

// Operations (one at a time).
#define ACC_READ    1            // open a file to read its contents
#define ACC_LOOK    2            // stat, list a folder, change into it
#define ACC_WRITE   4            // open to write / truncate / append, create a file or folder
#define ACC_DELETE  8            // delete a file or an empty folder
#define ACC_RENAME 16            // rename / move: checked on the old and on the new path

#define ACC_EACCES 13            // same number as VFS_EACCES / errno EACCES

typedef struct {
    uint32_t    uid;             // ACC_UID_SYSTEM, ACC_UID_NOBODY or an account
    int         admin;           // 1 = Administrator
    const char *name;            // account name = its folder under C:\Users (0 for SYSTEM / NOBODY)
} acc_who_t;

typedef struct {
    int                www_editors;   // 1 = Standard users may change C:\www (Web Hosting)
    const char *const *homes;         // every account's name (their C:\Users\<name> is structural)
    int                nhomes;
} acc_policy_t;

// 0 = allowed, -ACC_EACCES = denied. `path` is the VFS canonical form
// ("/", "/a/b": no drive letter, forward slashes, no "." or ".."). A path
// that is not canonical is denied to everyone but SYSTEM.
int acc_check(const acc_who_t *who, const acc_policy_t *pol, const char *path, int op);

// Is `name` usable as an account name? (1 to 20 of A-Z a-z 0-9 . _ -, not
// starting with '.' or '-', not "Public" or another reserved name.)
int acc_name_valid(const char *name);

// Case-insensitive ASCII equality (FAT names compare without case).
int acc_ieq(const char *a, const char *b);

const char *acc_op_name(int op);
#endif
