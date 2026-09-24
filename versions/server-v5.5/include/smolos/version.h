// SmolOS — single source of truth for the kernel version.
//
// Every banner, About box, Help screen, terminal `ver` command, ISO
// filename, and packaging script reads from these macros. There must be
// no other "1.4" / "v1.4" hardcoded anywhere in the tree — bump the
// numbers here and the next build picks it up everywhere.

#ifndef SMOLOS_VERSION_H
#define SMOLOS_VERSION_H

#define SMOLOS_VERSION_MAJOR 5
#define SMOLOS_VERSION_MINOR 5
#define SMOLOS_VERSION_STR   "5.5"
#define SMOLOS_BUILD_DATE    __DATE__

// Convenience strings used by various banners. Keep them centralised so
// "v1.3" never drifts out of sync with the macros above.
#define SMOLOS_NAME            "SmolOS"
#define SMOLOS_EDITION_DESKTOP "Desktop Edition"
#define SMOLOS_EDITION_PIHOLE  "Pi-hole Edition"
#define SMOLOS_EDITION_SERVER  "Server"            // v5.5: "SmolOS Server"
#define SMOLOS_THEME_NAME      "classic-XP-style (Luna-inspired) desktop"
#define SMOLOS_VERSION_TAG     "v" SMOLOS_VERSION_STR

#endif
