# SmolOS v3.0 — changes vs v2.3

Two halves: a **complete desktop reskin** (classic-XP-style, freely
licensed artwork) and a **reliability sweep** across the kernel, the
window manager and most apps. On-disk SmolFS layout, MBR partition
table and bootloaders are byte-for-byte identical to v2.3; v2.x disk
images mount in v3.0 and vice versa (a v2.x image that was not cleanly
shut down triggers the usual fsck-on-mount).

Version bump `2.3` → `3.0`; the Makefile flavour name for the desktop
build is now `xp` (`build/smolos-3.0-xp.{iso,img}`); `make desktop`
replaces `make ubuntu` (kept as an alias).

## 1. Desktop reskin

| Piece | Before (v2.3) | After (v3.0) |
| ----- | ------------- | ------------ |
| Wallpaper | procedural aubergine gradient + orange stripe | CC0 photo *Rolling hills (Unsplash)* by Bruno Soares (`assets/`), cropped/tuned by `tools/gen_wallpaper.py`, compiled in as 512x384 palettised RLE, bilinearly upscaled once at boot into a 3 MiB cache (`desktop.c`) |
| Icons | coloured rectangles | 20 procedurally drawn 32 px + 16 px icons (`tools/gen_icons.py` → `asset_icons.c`), alpha-keyed |
| Window frame | 3 px grey bevel, horizontal aubergine gradient title, square buttons | 4 px blue frame, rounded top corners, three-band blue title gradient, bold shadowed title, round blue min/max buttons and red close button; pale-blue inactive state |
| Taskbar | flat aubergine bar, orange "Apps" tile | 30 px blue gradient bar, green rounded **start** button with "S" orb, blue window buttons (pressed look for the active one; clicking it minimizes), light-blue tray with network icon and 12-hour clock |
| Start menu | single column + one cascading submenu, click-to-open | two columns (pinned programs with 32 px icons / places + settings), blue header with user picture and name, footer with Log Off and Turn Off Computer, hover-tracked cascading submenus (All Programs, Games, Recent Documents built live from the file list), Esc closes |
| Turn Off | immediate | XP-style dialog: Turn Off / Restart / Cancel |
| Login | aubergine form | blue "Welcome" screen with user tile, picture, password field, green go-arrow, bands top and bottom |
| Boot splash | text + orange bar | black screen, product name, sliding blue progress blocks |
| Dialogs | Win98 grey bevels | beige Luna face, rounded dark-blue-outlined gradient push buttons, steel-blue edit fields, blue-captioned group boxes |
| Context menu | grey bevel | white, 1 px grey border, drop shadow, blue highlight; kept on screen |
| Panic | aubergine + orange bars | classic solid blue, white text |
| Tour / About / Help / Display / notes.txt | Ubuntu wording | updated wording; "not affiliated with Microsoft" |

New gfx primitives (`gfx.c`): `gfx_fill_round`, `gfx_gradient_v`,
`gfx_gradient_v_round`, `gfx_blit32`, `gfx_image_draw`,
`gfx_image_decode`, `gfx_text_shadow`, `gfx_text_bold`, `gfx_bpp`;
`gfx_gradient_h` no longer goes through per-pixel `put_px`.
`WM_BORDER` 3→4, `WM_TITLE_H` 22→26, `WM_TASKBAR_H` 36→30.

## 2. Kernel fixes

| Area | Bug | Fix |
| ---- | --- | --- |
| `task.c` | `sched_yield` ran `pick_next`+`switch_to` with IF=1; a PIT tick between `g_current = next` and `task_switch` saved the outgoing task's RSP into the *next* task's slot (two tasks on one stack) | wrapped in `irq_save_cli`/`irq_restore` (helpers moved to `io.h`) |
| `task.c` | `task_exit` returned its own stack to the pool while still running on it, then re-enabled IRQs | exiting tasks become `TASK_ZOMBIE`; `pick_next` frees the stack from another task; `task_kill_current` no longer leaks its slot |
| `task.c` | 16 KiB task stacks vs ~8 KiB of frames from the WM loop + shell + SmolFS write | 32 KiB stacks; the 4 KiB file buffers in Terminal / Command Prompt are static |
| `idt.c` | INT 0x80 was an interrupt gate: syscalls ran with IF=0, `SYS_READ` → `hlt` halted the machine, PIT-timed ATA timeouts could never expire | trap gate (type 0xF) |
| `rtc.c` | unbounded UIP spin (no RTC ⇒ desktop wedge), torn reads, 12 AM/PM off by 12 h, NMI-disable bit left set, no range clamps | bounded wait, read-twice-until-equal, correct 12-h decode, NMI enabled, second/minute/hour/month/day clamped |
| `ata.c` | no mutual exclusion, no capacity check, `ata_abort` only on timeout, poll never terminates with a dead PIT | busy flag with yield, `range_ok` against IDENTIFY sectors, abort on every error exit, 20 M-iteration secondary bound |
| `smolfs.c` | inode read error mid bitmap rebuild left a half-built bitmap and mounted anyway → later writes could steal a live file's blocks | bitmap marked invalid (all used), writes fail cleanly, reads work |
| `smolfs.c` | superblock geometry never validated | version/inode count/block count/first data LBA checked, mismatch refuses to mount |
| `fs.c` | `fs_write`/`fs_unlink` ignored the SmolFS result (file "saved", gone at reboot); >4 KiB on-disk files truncated by the next write | disk first, result propagated; oversized files flagged `readonly` |
| `irq.c` | spurious IRQ 7/15 EOI'd as real | PIC ISR checked; IRQ15 spurious gets master-only EOI |
| `mouse.c` | `kbc_wait_out` timeout treated as data → fabricated i8042 config written back; keyboard IRQ handler was eating the config reply | handshake under `cli`, replies verified, bail out with the mouse off (keyboard intact) on timeout |
| `cursor.c`, `kernel.h` | `g_mouse` not volatile; `cursor_tick` cleared `dirty` after sampling (lost update); WM mixed old/new x/y | volatile fields, clear-before-sample, WM snapshots under `cli` |
| `net.c` | virtio rings not volatile (`used->idx` hoisted out of reap loops); TX buffers reused while the device could still read them | `volatile` ring pointers, `tx_reap` before reuse, `-1` when no descriptor |
| `printf.c` | `ksnprintf` silently capped at 255 bytes | stages into the caller's buffer |
| `gfx.c` | `gfx_text_clip` reserved "..." on every glyph (taskbar titles truncated 3 chars early; tiny widths drew only dots) | ellipsis only when needed |
| `pit.c` | divisor > 0xFFFF clamped to 0xFFFF | encoded as 0 (65536) |
| `kwatchdog.c` | PIT-stall detector unreachable (sleeps on the PIT) | also watches a WM-loop heartbeat and logs a wedged desktop with the current task name |

## 3. Window manager / desktop fixes

- Right-click: the context-menu branches skipped `wm_redraw`, so the menu was never painted and the cursor froze while it was open.
- `dragging_idx`/`resizing_idx` survived `wm_close`; the next window created in that slot inherited the drag. Cleared on close; `deliver_mouse` checks `used`.
- Partial repaints painted over the cursor and later stamped stale pixels back; the cursor is now lifted first.
- `WM_EVT_MOUSE_MOVE` was declared but never sent; delivered to the focused window (Paint uses it for freehand strokes).
- `WM_EVT_FOCUS` is sent to the window promoted by a close.
- Timer dispatch iterates a snapshot of the z-order (handlers may close windows).
- The tenth desktop icon sat under the taskbar and was unclickable; icons now flow into a second column.
- Context menu: geometry computed from the item list, kept on screen, callback captured before the menu is closed (a callback can open a new menu).
- Dialogs: right-click (which never gets a `MOUSE_UP`) no longer latches OK/Cancel; latches cleared on blur; `wm_prompt` drops its completion callback if the owning app window has since been closed (`wm_find_by_user`).
- Taskbar: clicking the active window's button minimizes it; minimizing a window hands focus to the next visible one; the 12-h clock repaints only when it changes.
- Start menu: Esc closes it; a click outside closes it; clicks on dead space do nothing.

## 4. App fixes

| App | Bug | Fix |
| --- | --- | --- |
| Maze | recursive backtracker up to ~207 frames × 80 B on a 16 KiB stack — re-rolling with N could overflow the WM task stack | explicit stack in the heap-allocated state (verified: 40 re-rolls in QEMU) |
| Minesweeper | 8-way recursive flood fill; grid origin in file statics (two windows mis-targeted clicks) | explicit stack; origin from `wm_get_content_rect` in the handler |
| Explorer | Details view (default) hit test was one row off — Delete removed the file *below* the one clicked; no hit test at all in Large-icons view; double-click state shared between windows | shared row-offset helper with scroll and negative-offset rejection; large-view hit test; per-window double-click state |
| Volume Control | `/ (sh - 16)` divides by zero when the window is resized to a specific height (kernel #DE) | guard + `min_h` |
| Notepad | File menu hit test had no y-bound: clicking the dropdown's top border ran "New" and wiped the buffer; `scroll` never written (typing blind past the pane) | bounded hit test; caret-follow scrolling |
| WordPad | text drawn with no vertical clipping (scribbled over windows below); no scrolling | clip to document area; caret-follow scrolling |
| Tetris | `50 - 4*level` went negative at level 13 and wrapped to a huge `uint64_t` — gravity stopped; new game kept `paused` | int clamp; paused reset |
| Snake | `sn_place_food` was `while(1)` — a full board hangs the whole desktop; new game kept `paused` | bounded search + linear fallback + win; paused reset |
| Breakout | collision grid 8 px above the drawn bricks; field origin in statics | offsets match the drawn geometry; origin in state |
| Calculator | right-click latched a key; the next left release anywhere fired it | `button != 1` rejected; latch cleared on blur |
| Clock | RTC month used unchecked as an array index | clamped (also clamped at the driver) |
| Music Box | TOCTOU on `g_play_active` spawned duplicate player tasks; piano keys blocked the WM for 180 ms via `pcspk_beep` | flag set by the spawner; notes use `pcspk_on` + timer-driven `pcspk_off` |
| Paint | tool/palette/canvas origins in statics; `drawing` never cleared on release outside the window; no freehand drawing | origins in state; cleared on blur; `MOUSE_MOVE` strokes |
| Reversi, Tic-Tac-Toe, Solitaire, Life, Memory Match | layout origins in file statics; margins mapped onto column/row 0 by truncating division | origins in state; negative offsets rejected |
| Solitaire | win check unreachable on the winning move | checked after every successful move |
| Task Manager | "End Task" on its own row freed its state then kept using the window; top 4 px of the list selected row 0 | self-close returns immediately; offset guard |
| Network | unresolvable hostname re-sent a DNS query every 100 ms forever | 5 s deadline, "resolve failed" logged |
| PCI Inspector | `scroll` never written, selection compared against a row index — selection walked off screen | scroll follows selection; highlight by device index |
| Hex View | scroll clamps in the wrong order left `-1` for an empty file | order fixed |
| Files | `sfs_stat_at(row)` showed another file's mtime after any deletion | new name-based `sfs_stat()` |
| Control Panel | one click could launch several applets; overlapping labels | return after the first hit; shorter labels |
| Command Prompt, Terminal | 4 KiB file buffers on the WM task stack | static |
| Shell | `beep` with an unbounded duration slept the shell task for days; `head -n`/`tail -n` accumulated without bound (signed overflow) | 5 s cap; 1 000 000 cap |
| Text shell | `help` advertised `write` that didn't exist | implemented |
| All launchers | ignored `wm_create()` returning 0 (17th window) | state freed |

## Known issues / not done

- `kfree` is still a no-op; Paint's 576 KiB canvas leaks per open/close.
- The PIT-stall reboot path in the watchdog cannot fire (needs an RTC/LAPIC source); only the WM-heartbeat warning is live.
- Paint's bucket fill still truncates on very large regions (seed stack of 32 768).
- Solitaire columns of 20+ cards draw past the window.
- Display Properties wallpaper choice is cosmetic.
- No hover feedback on window buttons; the 8x8 bitmap font remains the biggest visual gap.
