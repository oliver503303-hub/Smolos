// SmolOS — application registry. Each individual app drops a wm_app_t
// here so the start menu / desktop / explorer all see it.

#include "kernel.h"
#include "wm.h"

extern void desktop_init(void);

extern void notepad_launch(void);
extern void calculator_launch(void);
extern void paint_launch(void);
extern void terminal_launch(void);
extern void minesweeper_launch(void);
extern void solitaire_launch(void);
extern void explorer_launch(void);
extern void clock_launch(void);
extern void about_launch(void);
extern void run_launch(void);
extern void help_launch(void);
extern void controlpanel_launch(void);
extern void display_launch(void);
extern void recyclebin_launch(void);
extern void network_launch(void);
extern void find_launch(void);
extern void tetris_launch(void);
extern void snake_launch(void);
extern void reversi_launch(void);
extern void charmap_launch(void);
extern void pong_launch(void);
extern void taskman_launch(void);
extern void wordpad_launch(void);
extern void tictactoe_launch(void);
extern void breakout_launch(void);
extern void volume_launch(void);
extern void imageviewer_launch(void);
extern void sysmon_launch(void);
extern void life_launch(void);
extern void memorymatch_launch(void);
extern void dosprompt_launch(void);
extern void maze_launch(void);
extern void tour_launch(void);
extern void sysinfo_launch(void);
extern void files_launch(void);
extern void musicbox_launch(void);
extern void pciinspect_launch(void);

void apps_register_all(void) {
    desktop_init();

    static const wm_app_t apps[] = {
        {"Notepad",       0xFFFFFF,    notepad_launch},
        {"Calculator",    COL_LIGHT_GRAY, calculator_launch},
        {"Paint",         COL_RED,     paint_launch},
        {"Terminal",      COL_BLACK,   terminal_launch},
        {"Minesweeper",   COL_LIGHT_GRAY, minesweeper_launch},
        {"Solitaire",     COL_GREEN,   solitaire_launch},
        {"Explorer",      COL_ELECTRIC, explorer_launch},
        {"Clock",         COL_YELLOW,  clock_launch},
        {"About",         COL_WHITE,   about_launch},
        {"Run",           COL_LIGHT_GRAY, run_launch},
        {"Help",          COL_YELLOW,  help_launch},
        {"ControlPanel",  COL_LIGHT_GRAY, controlpanel_launch},
        {"Display",       COL_BLUE,    display_launch},
        {"RecycleBin",    COL_GRAY,    recyclebin_launch},
        {"Network",       COL_GREEN,   network_launch},
        {"Find",          COL_YELLOW,  find_launch},
        {"Tetris",        COL_BLUE,    tetris_launch},
        {"Snake",         COL_GREEN,   snake_launch},
        {"Reversi",       COL_GREEN,   reversi_launch},
        {"Charmap",       COL_LIGHT_GRAY, charmap_launch},
        {"Pong",          COL_BLUE,    pong_launch},
        {"TaskManager",   COL_LIGHT_GRAY, taskman_launch},
        {"WordPad",       COL_WHITE,   wordpad_launch},
        {"TicTacToe",     COL_LIGHT_GRAY, tictactoe_launch},
        {"Breakout",      COL_RED,     breakout_launch},
        {"Volume",        COL_LIGHT_GRAY, volume_launch},
        {"ImageViewer",   COL_BLUE,    imageviewer_launch},
        {"SystemMonitor", COL_GREEN,   sysmon_launch},
        {"Life",          COL_GREEN,   life_launch},
        {"MemoryMatch",   COL_LIGHT_GRAY, memorymatch_launch},
        {"DOSPrompt",     COL_BLACK,   dosprompt_launch},
        {"Maze",          COL_DARK_GRAY,maze_launch},
        {"Tour",          COL_BLUE,    tour_launch},
        {"SystemInfo",    COL_LIGHT_GRAY, sysinfo_launch},
        {"Files",         COL_YELLOW,  files_launch},
        {"MusicBox",      COL_TEAL,    musicbox_launch},
        {"PCIInspector",  COL_BLUE,    pciinspect_launch},
    };
    for (size_t i = 0; i < sizeof(apps)/sizeof(apps[0]); i++)
        wm_register_app(&apps[i]);
}
