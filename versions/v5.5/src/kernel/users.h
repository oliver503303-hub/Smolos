// SmolOS — user accounts (v5.4). See users.c.
#ifndef SMOLOS_USERS_H
#define SMOLOS_USERS_H
#include <stdint.h>
#include "acc.h"
#include "users_db.h"

// errors (negative returns)
#define USERS_EWRONG   (-1)     // wrong user name or password
#define USERS_ENOPASS  (-2)     // network login to an account without a password
#define USERS_EDENIED  (-3)     // the caller may not do this (Administrators only, or not your account)
#define USERS_EINVAL   (-4)     // bad name / password length / argument
#define USERS_EEXIST   (-5)     // an account with that name exists
#define USERS_ELAST    (-6)     // would leave no Administrator
#define USERS_ESAVE    (-7)     // C:\system\users.cfg could not be written
#define USERS_EFULL    (-8)     // USERS_MAX accounts
#define USERS_ENOUSER  (-9)     // no such account
#define USERS_ESELF    (-10)    // cannot remove the account you are using
#define USERS_EDAMAGED (-11)    // the account list could not be read: nobody can log on

typedef struct {
    uint32_t uid;
    char     name[USER_NAME_MAX];
    int      admin;
    int      has_password;
    int      has_share_password;
} user_info_t;

void users_init(void);                    // load users.cfg (or upgrade setup.cfg); before services_init()
int  users_demo(void);                    // 1: no accounts were ever made: one Administrator "user", no password
int  users_damaged(void);                 // 1: users.cfg exists but no copy of it could be read
int  users_count(void);
int  users_at(int i, user_info_t *out);   // 1 = filled, 0 = past the end
int  users_get(uint32_t uid, user_info_t *out);          // 0, or -1 when there is no such account
uint32_t users_find(const char *name);                   // uid (case-insensitive name), or 0
int  users_is_admin(uint32_t uid);                       // SYSTEM counts as an Administrator
int  users_admin_count(void);
int  users_caller_is_admin(void);                        // the running task's user
const char *users_strerror(int err);

// logins: uid (>= 1000) or USERS_E*
int  users_login_local(const char *name, const char *pw);     // an account without a password takes ""
int  users_login_network(const char *name, const char *pw);   // an account without a password is refused

// changes; each checks the caller (cred_current()) and saves users.cfg
int  users_first_account(const char *name, const char *pw);   // first-boot Setup: the first Administrator
int  users_add(const char *name, int admin, const char *pw);  // Administrators: uid or error
int  users_remove(uint32_t uid, int delete_files);            // Administrators; never the last one or yourself
int  users_set_admin(uint32_t uid, int admin);                // Administrators; never demote the last one
int  users_set_password(uint32_t uid, const char *old_pw, const char *new_pw);   // yourself (old must match) or an Administrator
int  users_set_share_password(uint32_t uid, const char *pw);  // yourself or an Administrator; "" removes it
int  users_share_hash(const char *name, uint8_t hash[16], uint32_t *uid);        // for the file sharing server
int  users_www_editors(void);
int  users_set_www_editors(int on);                           // Administrators

// homes: "/Users/<name>" (and Documents, Desktop, Downloads inside)
int  users_home(uint32_t uid, char *out, int cap);            // 0 or -1
int  users_ensure_home(uint32_t uid);                         // makes the folders as SYSTEM
void users_default_dir(uint32_t uid, char *out, int cap);     // Documents, else the home, else "/"

// vfs.c: may `uid` do `op` (ACC_*) with the canonical path? 0 or -ACC_EACCES
int  users_acc_check(uint32_t uid, const char *canon, int op);
#endif
