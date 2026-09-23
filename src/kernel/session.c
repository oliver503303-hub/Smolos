// SmolOS — the desktop session (v5.4).
//
// The window manager task acts as the logged-on user (its task uid), so
// the kernel apps it runs (Explorer, Terminal, Files, the Control Panel
// pages) are held to that user's rights by vfs.c like every program.
// Programs started from the desktop run as the same user, in their
// Documents folder. Log Off ends those programs, closes every window and
// shows the Welcome screen again; the network services (SYSTEM) keep
// running.

#include "kernel.h"
#include "wm.h"
#include "vfs.h"
#include "users.h"
#include "session.h"

static uint32_t      g_uid = ACC_UID_NOBODY;
static char          g_name[USER_NAME_MAX];
static volatile int  g_logoff;

uint32_t    session_uid(void) { return g_uid; }
const char *session_user(void) { return g_name; }
int         session_is_admin(void) { return g_uid != ACC_UID_NOBODY && users_is_admin(g_uid); }
void        session_request_logoff(void) { g_logoff = 1; }
int         session_logoff_requested(void) { return g_logoff; }

void session_default_dir(char *out, int cap) {
    if (g_uid == ACC_UID_NOBODY) { strncpy(out, "/", (size_t)cap); return; }
    users_default_dir(g_uid, out, cap);
}

int session_spawn(const char *exe, const char *arg) {
    if (g_uid == ACC_UID_NOBODY) return -1;
    char dir[VFS_PATH_MAX];
    session_default_dir(dir, sizeof(dir));
    return proc_spawn_as(exe, arg, 0, g_uid, dir);
}

void session_begin(uint32_t uid) {
    user_info_t u;
    if (users_get(uid, &u) < 0) return;
    users_ensure_home(uid);
    g_uid = uid;
    strncpy(g_name, u.name, sizeof(g_name) - 1);
    g_name[sizeof(g_name) - 1] = 0;
    g_logoff = 0;
    task_set_uid(task_current(), uid);
    kprintf("[boot] login ok, user='%s' (%s)\n", g_name, u.admin ? "Administrator" : "Standard user");
}

void session_end(void) {
    uint32_t uid = g_uid;
    kprintf("[session] '%s' is logging off\n", g_name);
    // 1. the user's programs: kill, then let the reaper close their windows
    uint64_t until = pit_ticks() + 500;
    while (proc_kill_user(uid) > 0 && pit_ticks() < until) {
        proc_reap();
        task_sleep_ms(20);
    }
    // 2. every window that is left (kernel apps, dialogs)
    wm_close_all();
    // 3. nobody at the screen
    task_set_uid(task_current(), ACC_UID_NOBODY);
    g_uid = ACC_UID_NOBODY;
    g_name[0] = 0;
    g_logoff = 0;
    kprintf("[session] logged off\n");
}
