// SmolOS — placeholder app launchers. Each one pops a "coming soon"
// message box. As real apps land in following commits these are
// replaced by removing the placeholder here and adding a real .c.

#include "kernel.h"
#include "wm.h"

#define STUB(name, label) \
    __attribute__((weak)) void name(void) { \
        wm_msgbox(label, "This part of SmolOS is still being built.\nCheck back soon!"); \
    }

STUB(notepad_launch,      "Notepad")
STUB(calculator_launch,   "Calculator")
STUB(paint_launch,        "Paint")
STUB(terminal_launch,     "Terminal")
STUB(minesweeper_launch,  "Minesweeper")
STUB(solitaire_launch,    "Solitaire")
STUB(explorer_launch,     "Windows Explorer")
STUB(clock_launch,        "Clock")
STUB(about_launch,        "About SmolOS")
STUB(run_launch,          "Run")
STUB(help_launch,         "Help")
STUB(controlpanel_launch, "Control Panel")
STUB(display_launch,      "Display Properties")
STUB(recyclebin_launch,   "Recycle Bin")
STUB(network_launch,      "Network Neighborhood")
STUB(find_launch,         "Find")

__attribute__((weak)) void notepad_open_file(const char *name) {
    char buf[80];
    ksnprintf(buf, sizeof(buf), "Open '%s' (Notepad coming soon)", name);
    wm_msgbox("Notepad", buf);
}
