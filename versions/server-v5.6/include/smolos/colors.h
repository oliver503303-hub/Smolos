// SmolOS colour palette — shared by the kernel and the user runtime.
#ifndef SMOLOS_COLORS_H
#define SMOLOS_COLORS_H
#include <stdint.h>

// Color helpers — input is 0xRRGGBB.
typedef uint32_t color_t;

#define COL_BLACK      0x000000
#define COL_WHITE      0xFFFFFF
#define COL_LIGHT_GRAY 0xECE9D8   // = COL_XP_FACE: dialog face
#define COL_SILVER     0xC0C0C0   // classic 3-D grey (Paint palette etc.)
#define COL_GRAY       0x808080
#define COL_DARK_GRAY  0x404040
#define COL_TEAL       0x008080
#define COL_BLUE       0x0000A8
#define COL_LIGHT_BLUE 0x1084D0
#define COL_ELECTRIC   0x1E90FF
#define COL_RED        0xC00000
#define COL_YELLOW     0xFFFF00
#define COL_GREEN      0x008000

// Classic-XP-style ("Luna"-inspired) palette. Every piece of desktop
// chrome — wallpaper tint, title bars, taskbar, Start menu, buttons,
// menus, the Welcome screen — is built from these. The values are our
// own picks in the spirit of the early-2000s blue/green look; nothing
// here is copied artwork.
#define COL_XP_FACE        0xECE9D8   // dialog / panel face (beige)
#define COL_XP_FACE_DK     0xD4D0C8   // face shadow
#define COL_XP_FACE_LT     0xF7F5EE   // face highlight
#define COL_XP_BLUE        0x0A246A   // deep navy (selected text bg etc.)
#define COL_XP_TITLE_A     0x0058EE   // active title bar gradient start
#define COL_XP_TITLE_B     0x3A93FF   // active title bar gradient end
#define COL_XP_TITLE_C     0x0A48DB   // active title bar lower edge
#define COL_XP_FRAME       0x0831D9   // window frame blue
#define COL_XP_FRAME_LT    0x3D8BF0   // frame inner highlight
#define COL_XP_INACT_A     0x7A96DF   // inactive title bar gradient start
#define COL_XP_INACT_B     0xA5B8EA   // inactive title bar gradient end
#define COL_XP_INACT_FRAME 0x7697E5
#define COL_XP_CLOSE       0xD75434   // close button red
#define COL_XP_CLOSE_LT    0xE8836B
#define COL_XP_CLOSE_DK    0xB0331A
#define COL_XP_BTN_BLUE    0x3C7FFF   // min/max button face
#define COL_XP_BTN_BLUE_DK 0x1C4FD0
#define COL_XP_TASKBAR_A   0x245EDC   // taskbar gradient top
#define COL_XP_TASKBAR_B   0x3168D5   // taskbar gradient middle
#define COL_XP_TASKBAR_C   0x1941A5   // taskbar bottom edge
#define COL_XP_TASKBAR_HL  0x3F8CF3   // taskbar top highlight line
#define COL_XP_TRAY        0x0F8AE8   // system tray light blue
#define COL_XP_TRAY_DK     0x0B6DC0
#define COL_XP_START_A     0x3C8F2A   // start button green top
#define COL_XP_START_B     0x2E7B1F   // start button green bottom
#define COL_XP_START_HL    0x6FCF55
#define COL_XP_START_DK    0x1E5A12
#define COL_XP_PILL        0x3C81F3   // taskbar button face
#define COL_XP_PILL_DN     0x1E52B7   // pressed (focused) taskbar button
#define COL_XP_PILL_HL     0x5AA0FF
#define COL_XP_MENU_BG     0xFFFFFF   // menu / start-menu left column
#define COL_XP_MENU_RIGHT  0xD3E5FA   // start-menu right column
#define COL_XP_MENU_BORDER 0xACA899   // context / popup menu border
#define COL_XP_MENU_SEP    0xC5D6E9
#define COL_XP_HILITE      0x316AC5   // menu selection blue
#define COL_XP_SM_HEAD_A   0x1B55C7   // start menu header gradient
#define COL_XP_SM_HEAD_B   0x3A8AF0
#define COL_XP_SM_FOOT     0x3F8CF3
#define COL_XP_SM_BORDER   0x1B4FBF
#define COL_XP_BTN_BORDER  0x003C74   // Luna push-button outline
#define COL_XP_BTN_HL      0xFFC73C   // Luna button hover glow (orange)
#define COL_XP_FIELD_BRD   0x7F9DB9   // edit-control border
#define COL_XP_TEXT_DIS    0xACA899   // disabled text
#define COL_XP_WELCOME_A   0x5A7EDC   // Welcome screen background
#define COL_XP_WELCOME_B   0x3B6EE0
#define COL_XP_WELCOME_BAND 0x00309C  // Welcome screen top/bottom bands
#define COL_XP_WELCOME_LINE 0xF0A030  // orange separator line
#define COL_XP_BSOD        0x0000AA   // blue-screen background

// Aliases kept for older call sites that still name the previous
// theme's colours. They now map onto the blue/beige palette so any app
// that reaches for them stays on-theme.
#define COL_AUBERGINE        COL_XP_TITLE_A
#define COL_AUBERGINE_DARK   COL_XP_BLUE
#define COL_AUBERGINE_MID    COL_XP_TITLE_B
#define COL_UBUNTU_ORANGE    COL_XP_START_A
#define COL_UBUNTU_ORANGE_LT COL_XP_START_HL
#define COL_WARM_GREY        0x333333
#define COL_COOL_GREY        COL_XP_MENU_BORDER
#define COL_LAUNCHER_BG      COL_XP_TASKBAR_C

#endif
