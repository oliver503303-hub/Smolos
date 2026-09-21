// SmolOS - "System Information" applet. Multi-tab read-only summary of
// the running kernel and the hardware it found at boot.

#include "kernel.h"
#include "wm.h"
#include "smolos/version.h"

typedef struct { int tab; } si_state_t;

static const char *tab_labels[] = {
    "System", "CPU", "Display", "Memory", "Processes", "Storage", "Devices",
};
#define SI_TABS 7

static int si_event(window_t *w, wm_msg_t *m) {
    si_state_t *s = (si_state_t *)w->user;
    int cx, cy, cw, ch;
    wm_get_content_rect(w, &cx, &cy, &cw, &ch);
    int tab_h = 22;
    int tab_w = 78;

    switch (m->type) {
        case WM_EVT_PAINT: {
            gfx_fill(cx, cy, cw, ch, COL_LIGHT_GRAY);
            for (int i = 0; i < SI_TABS; i++) {
                int tx = cx + 8 + i * tab_w;
                if (s->tab == i) wm_draw_panel_raised(tx, cy + 6, tab_w - 2, tab_h);
                else             wm_draw_panel_sunken(tx, cy + 6, tab_w - 2, tab_h);
                gfx_text(tx + 6, cy + 12, tab_labels[i], COL_BLACK, COL_LIGHT_GRAY, 1);
            }
            int by = cy + 6 + tab_h;
            wm_draw_panel_raised(cx + 8, by, cw - 16, ch - 16 - tab_h);

            char buf[160];
            int yy = by + 16;
            switch (s->tab) {
                case 0: {
                    rtc_time_t t; rtc_read(&t);
                    ksnprintf(buf, sizeof(buf),
                              "Operating System: SmolOS %s %s",
                              SMOLOS_EDITION_DESKTOP, SMOLOS_VERSION_TAG);
                    gfx_text(cx + 24, yy, buf, COL_BLACK, COL_LIGHT_GRAY, 1); yy += 14;
                    ksnprintf(buf, sizeof(buf),
                              "Build:            64-bit preemptive kernel (%s)",
                              SMOLOS_BUILD_DATE);
                    gfx_text(cx + 24, yy, buf, COL_BLACK, COL_LIGHT_GRAY, 1); yy += 14;
                    gfx_text(cx + 24, yy, "Boot path:        BIOS -> stage1 -> stage2 -> long mode", COL_BLACK, COL_LIGHT_GRAY, 1); yy += 14;
                    ksnprintf(buf, sizeof(buf),
                              "Wall time:        %04d-%02d-%02d  %02d:%02d:%02d",
                              t.year, t.month, t.day, t.hour, t.minute, t.second);
                    gfx_text(cx + 24, yy, buf, COL_BLACK, COL_LIGHT_GRAY, 1); yy += 14;
                    ksnprintf(buf, sizeof(buf), "Uptime:           %lu seconds",
                              (unsigned long)(pit_ticks() / 100));
                    gfx_text(cx + 24, yy, buf, COL_BLACK, COL_LIGHT_GRAY, 1); yy += 14;
                    gfx_text(cx + 24, yy, "Subsystems:       PMM Heap Tasks VMM Syscalls", COL_BLACK, COL_LIGHT_GRAY, 1); yy += 14;
                    gfx_text(cx + 24, yy, "                  WM SmolFS ATA PCI RTC PCSpk RNG Power", COL_BLACK, COL_LIGHT_GRAY, 1); yy += 14;
                    gfx_text(cx + 24, yy, "License:          MIT", COL_BLACK, COL_LIGHT_GRAY, 1); yy += 14;
                    break;
                }
                case 1:
                    ksnprintf(buf, sizeof(buf), "Vendor:    %s", cpu_vendor());
                    gfx_text(cx + 24, yy, buf, COL_BLACK, COL_LIGHT_GRAY, 1); yy += 14;
                    ksnprintf(buf, sizeof(buf), "Brand:     %s", cpu_brand());
                    gfx_text(cx + 24, yy, buf, COL_BLACK, COL_LIGHT_GRAY, 1); yy += 14;
                    ksnprintf(buf, sizeof(buf),
                              "Features:  SSE=%d  SSE2=%d  AVX=%d  RDRAND=%d  Hypervisor=%d",
                              cpu_has_sse(), cpu_has_sse2(),
                              cpu_has_avx(), cpu_has_rdrand(),
                              cpu_has_hypervisor());
                    gfx_text(cx + 24, yy, buf, COL_BLACK, COL_LIGHT_GRAY, 1); yy += 14;
                    gfx_text(cx + 24, yy, "Mode:      64-bit long mode, ring 0/3", COL_BLACK, COL_LIGHT_GRAY, 1); yy += 14;
                    gfx_text(cx + 24, yy, "Scheduler: round-robin, PIT @ 100 Hz", COL_BLACK, COL_LIGHT_GRAY, 1); yy += 14;
                    gfx_text(cx + 24, yy, "Interrupts: 8259 PIC, 256-vector IDT", COL_BLACK, COL_LIGHT_GRAY, 1); yy += 14;
                    break;
                case 2:
                    ksnprintf(buf, sizeof(buf), "Resolution: %ux%u", gfx_w(), gfx_h());
                    gfx_text(cx + 24, yy, buf, COL_BLACK, COL_LIGHT_GRAY, 1); yy += 14;
                    gfx_text(cx + 24, yy, "Color depth: 24/32 bpp (VESA linear framebuffer)", COL_BLACK, COL_LIGHT_GRAY, 1); yy += 14;
                    gfx_text(cx + 24, yy, "Driver: stage2 VBE 3.0 LFB; software framebuffer", COL_BLACK, COL_LIGHT_GRAY, 1); yy += 14;
                    gfx_text(cx + 24, yy, "Cursor: 12x19 software sprite, save-under blit", COL_BLACK, COL_LIGHT_GRAY, 1); yy += 14;
                    break;
                case 3: {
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
                    gfx_text(cx + 24, yy, "Allocator: bitmap PMM + size-class kheap (guards, poison)", COL_BLACK, COL_LIGHT_GRAY, 1); yy += 14;
                    {
                        char cn[80];
                        ksnprintf(cn, sizeof(cn), "Computer name: %s", setup_computer_name());
                        gfx_text(cx + 24, yy, cn, COL_BLACK, COL_LIGHT_GRAY, 1); yy += 14;
                    }
                    gfx_text(cx + 24, yy, "Virtual memory: per-process PML4, ring 3 isolation", COL_BLACK, COL_LIGHT_GRAY, 1); yy += 14;
                    break;
                }
                case 4: {
                    int ids[16]; const char *names[16];
                    task_list_snapshot(ids, names, 16);
                    gfx_text(cx + 24, yy, " PID  NAME", COL_BLACK, COL_LIGHT_GRAY, 1); yy += 14;
                    for (int j = 0; j < 16 && ids[j]; j++) {
                        ksnprintf(buf, sizeof(buf), " %3d  %s", ids[j], names[j]);
                        gfx_text(cx + 24, yy, buf, COL_BLACK, COL_LIGHT_GRAY, 1); yy += 12;
                    }
                    break;
                }
                case 5: {
                    fs_file_t *files[FS_MAX_FILES];
                    int n = fs_list(files, FS_MAX_FILES);
                    if (ata_present()) {
                        ksnprintf(buf, sizeof(buf), "Drive 0:   %s", ata_model());
                        gfx_text(cx + 24, yy, buf, COL_BLACK, COL_LIGHT_GRAY, 1); yy += 14;
                        ksnprintf(buf, sizeof(buf), "Geometry:  %u sectors (%u MiB)",
                                  ata_total_sectors(), ata_total_sectors() / 2048);
                        gfx_text(cx + 24, yy, buf, COL_BLACK, COL_LIGHT_GRAY, 1); yy += 14;
                    } else {
                        gfx_text(cx + 24, yy, "Drive 0:   <none>", COL_BLACK, COL_LIGHT_GRAY, 1); yy += 14;
                    }
                    if (fs_uses_disk()) {
                        ksnprintf(buf, sizeof(buf),
                                  "FS:        SmolFS  %u/%u inodes  %u/%u blocks",
                                  sfs_used_inodes(), sfs_inode_count(),
                                  sfs_used_blocks(), sfs_total_blocks());
                        gfx_text(cx + 24, yy, buf, COL_BLACK, COL_LIGHT_GRAY, 1); yy += 14;
                        ksnprintf(buf, sizeof(buf),
                                  "Mount #:   %u  (state survives reboots)",
                                  sfs_mount_count());
                        gfx_text(cx + 24, yy, buf, COL_BLACK, COL_LIGHT_GRAY, 1); yy += 14;
                    } else {
                        gfx_text(cx + 24, yy, "FS:        ramfs (volatile)",
                                 COL_BLACK, COL_LIGHT_GRAY, 1); yy += 14;
                    }
                    ksnprintf(buf, sizeof(buf),
                              "Files:     %d / %d  (cap %d KiB cached)",
                              n, FS_MAX_FILES, FS_MAX_SIZE / 1024);
                    gfx_text(cx + 24, yy, buf, COL_BLACK, COL_LIGHT_GRAY, 1); yy += 14;
                    int total = 0;
                    for (int i = 0; i < n; i++) total += files[i]->size;
                    ksnprintf(buf, sizeof(buf), "Used:      %d bytes", total);
                    gfx_text(cx + 24, yy, buf, COL_BLACK, COL_LIGHT_GRAY, 1); yy += 14;
                    break;
                }
                case 6: {
                    ksnprintf(buf, sizeof(buf), "PCI devices: %d", pci_count());
                    gfx_text(cx + 24, yy, buf, COL_BLACK, COL_LIGHT_GRAY, 1); yy += 14;
                    int max = 10;
                    for (int i = 0; i < pci_count() && i < max; i++) {
                        const pci_dev_t *d = pci_at(i);
                        ksnprintf(buf, sizeof(buf),
                                  "  %02x:%02x.%x  %04x:%04x  %s  %s",
                                  d->bus, d->slot, d->fn,
                                  d->vendor, d->device,
                                  pci_vendor_name(d->vendor),
                                  d->name);
                        gfx_text(cx + 24, yy, buf, COL_BLACK, COL_LIGHT_GRAY, 1); yy += 12;
                    }
                    if (pci_count() > max) {
                        ksnprintf(buf, sizeof(buf), "  ... and %d more (see PCI Inspector)",
                                  pci_count() - max);
                        gfx_text(cx + 24, yy, buf, COL_DARK_GRAY, COL_LIGHT_GRAY, 1); yy += 12;
                    }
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
                int tx = cx + 8 + i * tab_w;
                if (m->x >= tx && m->x < tx + tab_w - 2 &&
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
    if (!wm_create("System Information", (W - 600) / 2, (H - 340) / 2,
              600, 340, COL_LIGHT_GRAY, si_event, s)) kfree(s);   // 17th window: no slot
}
