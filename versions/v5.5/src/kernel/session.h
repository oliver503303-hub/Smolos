// SmolOS — the desktop session: who is logged on at the screen (v5.4).
#ifndef SMOLOS_SESSION_H
#define SMOLOS_SESSION_H
#include <stdint.h>

uint32_t    session_uid(void);          // ACC_UID_NOBODY at the Welcome screen
const char *session_user(void);         // "" at the Welcome screen
int         session_is_admin(void);
void        session_begin(uint32_t uid);   // WM task: after a good logon
void        session_end(void);             // WM task: ends the user's programs, closes every window
void        session_request_logoff(void);  // Start menu > Log Off
int         session_logoff_requested(void);
int         session_spawn(const char *exe, const char *arg);   // a program for the logged-on user (in Documents)
void        session_default_dir(char *out, int cap);           // canonical: Documents, else home, else "/"

// logon.c: the Welcome screen. Runs on the WM task; returns the uid of
// the account that logged on. `auto_name` (after first-boot Setup)
// logs that account on without asking.
uint32_t    logon_run(const char *auto_name);
#endif
