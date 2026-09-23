// SmolOS — application registry. Each individual app drops a wm_app_t
// here so the start menu / desktop / explorer all see it.

#include "kernel.h"
#include "wm.h"
#include "session.h"

extern void desktop_init(void);

extern void terminal_launch(void);
extern void explorer_launch(void);
extern void about_launch(void);
extern void run_launch(void);
extern void help_launch(void);
extern void controlpanel_launch(void);
extern void services_launch(void);
extern void webhost_launch(void);
extern void filesharing_launch(void);
extern void remoteshell_launch(void);
extern void display_launch(void);
extern void recyclebin_launch(void);
extern void network_launch(void);
extern void find_launch(void);
extern void taskman_launch(void);
extern void volume_launch(void);
extern void sysmon_launch(void);
extern void tour_launch(void);
extern void sysinfo_launch(void);
extern void files_launch(void);
extern void musicbox_launch(void);
extern void pciinspect_launch(void);
extern void useraccounts_launch(void);

// v4.0: Notepad is a user program; "open this file" spawns it with the
// name as its argument (startmenu Recent Documents, Explorer, Terminal).
// v5.4: as the logged-on user, starting in their Documents folder
// (pass full paths: a bare name is looked up there).
void notepad_open_file(const char *name) {
    session_spawn("notepad", name);
}
void hexview_open_file(const char *name) {
    session_spawn("hexview", name);
}
// v5.2: web pages and pictures open in the Web Browser.
void browser_open_file(const char *name) {
    session_spawn("browser", name);
}

void apps_register_all(void) {
    desktop_init();

    static const wm_app_t apps[] = {
        {"WebBrowser",    0x1E6FD0,    0, "browser"},
        {"Notepad",       0xFFFFFF,    0, "notepad"},
        {"Calculator",    COL_LIGHT_GRAY, 0, "calculator"},
        {"Paint",         COL_RED,     0, "paint"},
        {"Terminal",      COL_BLACK,   terminal_launch, 0},
        {"Minesweeper",   COL_LIGHT_GRAY, 0, "minesweeper"},
        {"Solitaire",     COL_GREEN,   0, "solitaire"},
        {"Explorer",      COL_ELECTRIC, explorer_launch, 0},
        {"Clock",         COL_YELLOW,  0, "clock"},
        {"About",         COL_WHITE,   about_launch, 0},
        {"Run",           COL_LIGHT_GRAY, run_launch, 0},
        {"Help",          COL_YELLOW,  help_launch, 0},
        {"ControlPanel",  COL_LIGHT_GRAY, controlpanel_launch, 0},
        {"Display",       COL_BLUE,    display_launch, 0},
        {"RecycleBin",    COL_GRAY,    recyclebin_launch, 0},
        {"Network",       COL_GREEN,   network_launch, 0},
        {"Services",      0x2E8B57,    services_launch, 0},
        {"WebHosting",    0x3A6EA5,    webhost_launch, 0},
        {"FileSharing",   0xC08020,    filesharing_launch, 0},
        {"RemoteShell",   0x202020,    remoteshell_launch, 0},
        {"Find",          COL_YELLOW,  find_launch, 0},
        {"Tetris",        COL_BLUE,    0, "tetris"},
        {"Snake",         COL_GREEN,   0, "snake"},
        {"Reversi",       COL_GREEN,   0, "reversi"},
        {"Charmap",       COL_LIGHT_GRAY, 0, "charmap"},
        {"Pong",          COL_BLUE,    0, "pong"},
        {"TaskManager",   COL_LIGHT_GRAY, taskman_launch, 0},
        {"WordPad",       COL_WHITE,   0, "wordpad"},
        {"TicTacToe",     COL_LIGHT_GRAY, 0, "tictactoe"},
        {"Breakout",      COL_RED,     0, "breakout"},
        {"Volume",        COL_LIGHT_GRAY, volume_launch, 0},
        {"ImageViewer",   COL_BLUE,    0, "imageviewer"},
        {"SystemMonitor", COL_GREEN,   sysmon_launch, 0},
        {"Life",          COL_GREEN,   0, "life"},
        {"MemoryMatch",   COL_LIGHT_GRAY, 0, "memorymatch"},
        {"DOSPrompt",     COL_BLACK,   0, "dosprompt"},
        {"Maze",          COL_DARK_GRAY, 0, "maze"},
        {"Tour",          COL_BLUE,    tour_launch, 0},
        {"SystemInfo",    COL_LIGHT_GRAY, sysinfo_launch, 0},
        {"Files",         COL_YELLOW,  files_launch, 0},
        {"MusicBox",      COL_TEAL,    musicbox_launch, 0},
        {"PCIInspector",  COL_BLUE,    pciinspect_launch, 0},
        {"UserAccounts",  0x3A6EA5,    useraccounts_launch, 0},    // v5.4
        // v4.0: user-space programs from the app pack (see user/apps/).
        {"Hello",         COL_GREEN,   0, "hello"},
        {"CrashTest",     COL_RED,     0, "crashtest"},
    };
    for (size_t i = 0; i < sizeof(apps)/sizeof(apps[0]); i++)
        wm_register_app(&apps[i]);
}
