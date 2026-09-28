// SmolOS user runtime — per-program entry. Compiled once per program
// with -DAPP_LAUNCH=<name>_launch (or -DAPP_LAUNCH_FILE=<fn> for a
// launcher that takes the argument string), so the runtime library
// itself stays generic. crt0.S calls runtime_main.

#include "kernel.h"
#include "wm.h"

void app_runtime_init(const char *arg, const char *exe);

int runtime_main(const char *arg, const char *exe) {
    app_runtime_init(arg, exe);
#ifdef APP_LAUNCH_FILE
    extern void APP_LAUNCH_FILE(const char *);
    APP_LAUNCH_FILE(app_arg()[0] ? app_arg() : 0);
#else
    extern void APP_LAUNCH(void);
    APP_LAUNCH();
#endif
    app_run();
}
