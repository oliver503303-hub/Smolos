// SmolOS — "System Information" applet. Multi-tab read-only summary of
// the running kernel.

#include "kernel.h"
#include "wm.h"

typedef struct { int tab; } si_state_t;

static const char *tab_labels[] = {
    "System", "Display", "Memory", "Processes", "Storage",
};
#define SI_TABS 5

static int si_event(window_t *w, wm_msg_t *m) {
    si_state_t *s = (si_state_t *)w->user;
    int cx, cy, cw, ch;
    wm_get_content_rect(w, &cx, &cy, &cw, &ch);
    int tab_h = 22;

    switch (m->type) {
        case WM_EVT_PAINT: {
            gfx_fill(cx, cy, cw, ch, COL_LIGHT_GRAY);
            // tabs
            for (int i = 0; i < SI_TABS; i++) {
                int tx = cx + 8 + i * 90;
                if (s->tab == i) wm_draw_panel_raised(tx, cy + 6, 86, tab_h);
                else             wm_draw_panel_sunken(tx, cy + 6, 86, tab_h);
                gfx_text(tx + 6, cy + 12, tab_labels[i], COL_BLACK, COL_LIGHT_GRAY, 1);
            }
            int by = cy + 6 + tab_h;
            wm_draw_panel_raised(cx + 8, by, cw - 16, ch - 16 - tab_h);

            char buf[120];
            int yy = by + 16;
            switch (s->tab) {
                case 0:
                    gfx_text(cx + 24, yy, "Operating System: SmolOS Win98 Edition", COL_BLACK, COL_LIGHT_GRAY, 1); yy += 14;
                    gfx_text(cx + 24, yy, "Build:            64-bit preemptive kernel", COL_BLACK, COL_LIGHT_GRAY, 1); yy += 14;
                    gfx_text(cx + 24, yy, "Boot path:        BIOS -> stage1 -> stage2 -> long mode", COL_BLACK, COL_LIGHT_GRAY, 1); yy += 14;
                    ksnprintf(buf, sizeof(buf), "Uptime:           %lu seconds",
                              (unsigned long)(pit_ticks() / 100));
                    gfx_text(cx + 24, yy, buf, COL_BLACK, COL_LIGHT_GRAY, 1); yy += 14;
                    gfx_text(cx + 24, yy, "Compiler:         x86_64-elf-gcc / freestanding", COL_BLACK, COL_LIGHT_GRAY, 1); yy += 14;
                    gfx_text(cx + 24, yy, "Subsystems:       PMM, Heap, Tasks, VMM, Syscalls, Ramfs, WM", COL_BLACK, COL_LIGHT_GRAY, 1); yy += 14;
                    gfx_text(cx + 24, yy, "License:          MIT", COL_BLACK, COL_LIGHT_GRAY, 1); yy += 14;
                    break;
                case 1:
                    ksnprintf(buf, sizeof(buf), "Resolution: %ux%u", gfx_w(), gfx_h());
                    gfx_text(cx + 24, yy, buf, COL_BLACK, COL_LIGHT_GRAY, 1); yy += 14;
                    gfx_text(cx + 24, yy, "Color depth: 24/32 bpp (VESA linear framebuffer)", COL_BLACK, COL_LIGHT_GRAY, 1); yy += 14;
                    gfx_text(cx + 24, yy, "Driver: stage2 VBE 3.0 LFB; software framebuffer", COL_BLACK, COL_LIGHT_GRAY, 1); yy += 14;
                    gfx_text(cx + 24, yy, "Cursor: 12x19 software sprite, save-under blit", COL_BLACK, COL_LIGHT_GRAY, 1); yy += 14;
                    break;
                case 2: {
                    uint64_t fr = pmm_free_count_frames();
                    uint64_t tt = pmm_total_frames();
                    ksnprintf(buf, sizeof(buf), "Total physical: %lu frames (%lu MiB)",
                              (unsigned long)tt, (unsigned long)((tt * PAGE_SIZE) >> 20));
                    gfx_text(cx + 24, yy, buf, COL_BLACK, COL_LIGHT_GRAY, 1); yy += 14;
                    ksnprintf(buf, sizeof(buf), "Free:           %lu frames (%lu MiB)",
                              (unsigned long)fr, (unsigned long)((fr * PAGE_SIZE) >> 20));
                    gfx_text(cx + 24, yy, buf, COL_BLACK, COL_LIGHT_GRAY, 1); yy += 14;
                    ksnprintf(buf, sizeof(buf), "Used:           %lu frames (%lu MiB)",
                              (unsigned long)(tt - fr),
                              (unsigned long)(((tt - fr) * PAGE_SIZE) >> 20));
                    gfx_text(cx + 24, yy, buf, COL_BLACK, COL_LIGHT_GRAY, 1); yy += 14;
                    gfx_text(cx + 24, yy, "Allocator: 4 KiB-frame bitmap PMM + 1 MiB bump kheap", COL_BLACK, COL_LIGHT_GRAY, 1); yy += 14;
                    gfx_text(cx + 24, yy, "Virtual memory: per-process PML4, ring 3 isolation", COL_BLACK, COL_LIGHT_GRAY, 1); yy += 14;
                    break;
                }
                case 3: {
                    int ids[16]; const char *names[16];
                    task_list_snapshot(ids, names, 16);
                    gfx_text(cx + 24, yy, " PID  NAME", COL_BLACK, COL_LIGHT_GRAY, 1); yy += 14;
                    for (int j = 0; j < 16 && ids[j]; j++) {
                        ksnprintf(buf, sizeof(buf), " %3d  %s", ids[j], names[j]);
                        gfx_text(cx + 24, yy, buf, COL_BLACK, COL_LIGHT_GRAY, 1); yy += 12;
                    }
                    break;
                }
                case 4: {
                    fs_file_t *files[FS_MAX_FILES];
                    int n = fs_list(files, FS_MAX_FILES);
                    ksnprintf(buf, sizeof(buf), "Drives: 1 (C:\\, ramfs)");
                    gfx_text(cx + 24, yy, buf, COL_BLACK, COL_LIGHT_GRAY, 1); yy += 14;
                    ksnprintf(buf, sizeof(buf), "Files:  %d / %d (cap %d KiB each)",
                              n, FS_MAX_FILES, FS_MAX_SIZE / 1024);
                    gfx_text(cx + 24, yy, buf, COL_BLACK, COL_LIGHT_GRAY, 1); yy += 14;
                    int total = 0;
                    for (int i = 0; i < n; i++) total += files[i]->size;
                    ksnprintf(buf, sizeof(buf), "Used:   %d bytes", total);
                    gfx_text(cx + 24, yy, buf, COL_BLACK, COL_LIGHT_GRAY, 1); yy += 14;
                    break;
                }
            }
            return 0;
        }
        case WM_EVT_TIMER:
            wm_invalidate(w);
            return 0;
        case WM_EVT_MOUSE_DOWN:
            for (int i = 0; i < SI_TABS; i++) {
                int tx = cx + 8 + i * 90;
                if (m->x >= tx && m->x < tx + 86 &&
                    m->y >= cy + 6 && m->y < cy + 6 + tab_h) {
                    s->tab = i;
                    wm_invalidate(w);
                    return 0;
                }
            }
            return 0;
        case WM_EVT_CLOSE: kfree(s); return 0;
        default: return 0;
    }
}

void sysinfo_launch(void) {
    si_state_t *s = (si_state_t *)kzalloc(sizeof(*s));
    if (!s) return;
    int W = (int)gfx_w(), H = (int)gfx_h();
    wm_create("System Information", (W - 540) / 2, (H - 320) / 2,
              540, 320, COL_LIGHT_GRAY, si_event, s);
}
