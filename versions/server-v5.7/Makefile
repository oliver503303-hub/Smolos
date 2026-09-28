# SmolOS - build a bootable .iso + .img for a custom 64-bit kernel
#
# Usage:
#   make            -> build smolos.iso (and smolos.img)
#   make run        -> boot smolos.iso in QEMU (read-only CD)
#   make run-img    -> boot the raw .img in QEMU (writeable HDD)
#   make run-disk   -> boot ISO but ALSO attach .img as a writeable IDE
#                      disk so SmolFS state persists across reboots
#   make clean      -> remove build artifacts
#
# Required tools (install names vary by distro):
#   nasm            (assembler)
#   x86_64-elf-gcc  (cross-compiler producing freestanding ELF64)
#   x86_64-elf-ld   (cross-linker, ships with the cross-gcc)
#   x86_64-elf-objcopy
#   xorriso         (for ISO creation)
#   qemu-system-x86_64 (only needed for `make run`)

CC      ?= x86_64-elf-gcc
LD      ?= x86_64-elf-ld
OBJCOPY ?= x86_64-elf-objcopy
NM      ?= x86_64-elf-nm
NASM    ?= nasm
XORRISO ?= xorriso
QEMU    ?= qemu-system-x86_64

# Kernel link/load address (must match SECTIONS in src/kernel/linker.ld).
# Stage2 reads this address out of the boot header at runtime, so the
# assembly side never has to learn about it — we only feed it to the
# post-link patcher so it can stamp the correct value into the header.
KERNEL_LOAD_ADDR := 0x100000

BUILD := build
SRC   := src

CFLAGS  := -ffreestanding -fno-stack-protector -fno-pic -mno-red-zone \
           -mno-mmx -mno-sse -mno-sse2 -mcmodel=kernel \
           -fno-omit-frame-pointer \
           -Wall -Wextra -Wstrict-prototypes -Wshadow \
           -O2 -nostdlib -fno-builtin -std=gnu11 \
           -Iinclude -Ilib/crypto/compat-kernel -Ilib/crypto/compat -Ilib/crypto/openssh -Ilib/crypto/smol
# v5.6 Phase 6: defines for a test build only (in its own BUILD folder),
# e.g. the negative control of `cpu selftest`'s TLB part (srv_smp.c):
#   make ... BUILD=build-test SERVER=1 KDEFS=-DSMP_TEST_NO_SHOOTDOWN
# (-DPAK_TEST_NO_RUN: pak.c acts as if no run of pages were free for the
# programs, so each is unpacked into memory of its own)
CFLAGS  += $(KDEFS)
LDFLAGS := -nostdlib -static -T $(SRC)/kernel/linker.ld

# `make PIHOLE=1` switches the build onto the headless DNS-sinkhole
# flavour. We don't just flip a #define — we also swap which .c files
# get compiled in, so the resulting binary contains *only* the
# Pi-hole flavour's code. No desktop chrome, no WM, no app_*.c
# strings leak into the Pi-hole ISO. Same the other way: the desktop
# build doesn't link pihole.c.
#
# This is the "unified kernel, separate systems" rule from
# versions/AGENTS.md — one source tree, three flavours, but the
# running binary is fully one of them.
ifeq ($(PIHOLE),1)
CFLAGS    += -DPIHOLE_BUILD -Os   # v5.0: keep the headless kernel inside stage2's 574 KiB load window
FLAVOUR   := pihole
else ifeq ($(SERVER),1)
# v5.5: `make BUILD=build-server SERVER=1` — the Server edition: the
# desktop edition's code, set up and managed from a web browser (the
# webadmind program), the screen shows the web admin's address.
CFLAGS    += -DSERVER_BUILD
# v5.6: a changed header rebuilds what includes it (the .d files are read
# at the end of this file); without it a struct that grew in a header
# left stale objects that disagreed about its size
CFLAGS    += -MMD -MP
FLAVOUR   := server
else
# v3.0: the desktop flavour is the classic-XP-style ("xp") desktop.
FLAVOUR   := xp
endif

# Version comes from the single source of truth in include/smolos/version.h
# via awk so we never duplicate it.
SMOLOS_VERSION := $(shell awk '/SMOLOS_VERSION_STR/ { gsub("\"",""); print $$3; exit }' include/smolos/version.h)
# We produce two pairs of names per flavour:
#   smolos-<ver>-<flavour>.{iso,img}   versioned, archived
#   smolos.{iso,img}                    canonical (only for desktop)
ISO := $(BUILD)/smolos-$(SMOLOS_VERSION)-$(FLAVOUR).iso
IMG := $(BUILD)/smolos-$(SMOLOS_VERSION)-$(FLAVOUR).img

ifneq ($(PIHOLE),1)
ifneq ($(SERVER),1)
ISO_CANONICAL := $(BUILD)/smolos.iso
IMG_CANONICAL := $(BUILD)/smolos.img
endif
endif

ALL_C    := $(wildcard $(SRC)/kernel/*.c)
ASM_SRCS := $(wildcard $(SRC)/kernel/*.asm)

# Desktop-only sources — only linked into the Win98 / Ubuntu
# flavours. Excluded from the Pi-hole binary so its strings table
# can't possibly mention Notepad / Paint / Solitaire / etc.
DESKTOP_C := $(SRC)/kernel/wm.c \
             $(SRC)/kernel/proc.c \
             $(SRC)/kernel/tcp.c \
             $(SRC)/kernel/socket.c \
             $(SRC)/kernel/httpd.c \
             $(SRC)/kernel/ntp.c \
             $(SRC)/kernel/services.c \
             $(SRC)/kernel/cmdshell.c \
             $(SRC)/kernel/desktop.c \
             $(SRC)/kernel/startmenu.c \
             $(SRC)/kernel/contextmenu.c \
             $(SRC)/kernel/dialog.c \
             $(SRC)/kernel/apps.c \
             $(SRC)/kernel/shell.c \
             $(SRC)/kernel/tshell.c \
             $(SRC)/kernel/acc.c \
             $(SRC)/kernel/users.c \
             $(SRC)/kernel/users_db.c \
             $(SRC)/kernel/session.c \
             $(SRC)/kernel/logon.c \
             $(SRC)/kernel/sysstat.c \
             $(SRC)/kernel/klog.c \
             $(SRC)/kernel/netcfg.c \
             $(SRC)/kernel/mdns.c \
             $(SRC)/kernel/shutdown.c \
             $(SRC)/kernel/acpi.c \
             $(SRC)/kernel/qga.c \
             $(SRC)/kernel/update.c \
             $(SRC)/kernel/update_fmt.c \
             $(SRC)/kernel/vfs_grow.c \
             $(wildcard $(SRC)/kernel/app_*.c) \
             $(wildcard $(SRC)/kernel/asset_*.c)

# v5.5: Server-edition-only sources (the status page on the screen).
SERVER_C := $(wildcard $(SRC)/kernel/srv_*.c)

# Pi-hole-only sources — only linked into the Pi-hole flavour.
# Excluded from the desktop binary so it can't accidentally answer
# DNS or expose blocklist strings. v2.0 adds the pihole2_*.c family
# (cache, resolver shim, DHCP server, web UI, audit, policy, …).
PIHOLE_C := $(SRC)/kernel/pihole.c \
            $(wildcard $(SRC)/kernel/pihole2_*.c)

ifeq ($(PIHOLE),1)
EXCLUDE_C := $(DESKTOP_C) $(SERVER_C)
else ifeq ($(SERVER),1)
EXCLUDE_C := $(PIHOLE_C)
else
EXCLUDE_C := $(PIHOLE_C) $(SERVER_C)
endif

C_SRCS := $(filter-out $(EXCLUDE_C),$(ALL_C))

C_OBJS   := $(patsubst $(SRC)/kernel/%.c,$(BUILD)/%.o,$(C_SRCS))
ASM_OBJS := $(patsubst $(SRC)/kernel/%.asm,$(BUILD)/%.o,$(ASM_SRCS))

# v5.1: the crypto the kernel needs (SHA-512 for the entropy pool; the
# ChaCha20 core is header-only). Vendored from OpenSSH, see lib/crypto.
KCRYPTO_SRCS := lib/crypto/openssh/openbsd-compat/sha2.c lib/crypto/smol/util.c lib/crypto/smol/pbkdf2.c lib/crypto/smol/md4.c
ifeq ($(SERVER),1)
KCRYPTO_SRCS += lib/crypto/openssh/poly1305.c    # v5.6 Phase 6: the swap pages' tags (srv_swap.c)
endif
KCRYPTO_OBJS := $(patsubst %.c,$(BUILD)/kcrypto_%.o,$(notdir $(KCRYPTO_SRCS)))

# entry.o must be FIRST so its .entry section ends up at the start of the binary.
KERNEL_OBJS := $(BUILD)/entry.o $(filter-out $(BUILD)/entry.o,$(ASM_OBJS) $(C_OBJS)) $(KCRYPTO_OBJS)

.DEFAULT_GOAL := all

# --- v4.0: user-space programs (user/apps/*.c) and the app pack ---
# Each program links user/lib (crt0 + runtime) against user/user.ld at
# 1 GiB, is stripped, and goes into build/apps.pak (tools/mkpak.py). The
# launcher symbol is <name>_launch unless APP_FLAGS_<name> overrides it.
# The desktop build ships the pack; the Pi-hole build has no programs.
#
# v4.1: user/libc (headers in user/include) is linked into every program.
# USER_PROGS are ordinary C programs with main(argc, argv) in
# user/progs/*.c: they use stdio through a console window and are started
# from the Terminal ("run name args") or the Run dialog.
USER_DIR   := user
USER_BUILD := $(BUILD)/user
USER_APPS  := hello crashtest breakout calculator charmap clock hexview imageviewer life maze memorymatch minesweeper notepad paint pong reversi snake solitaire tetris tictactoe wordpad dosprompt
USER_PROGS := hello_c cat guess primes wc libctest tcpget fetch diskstress crashme
ifeq ($(SERVER),1)
# v5.6: the Server Edition's test programs: the network's (Phase 4) and memory's (Phase 6)
USER_PROGS += netbench memtest
endif
USER_CFLAGS := -ffreestanding -fno-stack-protector -fno-pic -fno-pie -mno-red-zone \
               -fno-omit-frame-pointer -Wall -Wextra -Wshadow -O2 -nostdlib -fno-builtin \
               -ffunction-sections -fdata-sections \
               -std=gnu11 -I$(USER_DIR)/include -I$(USER_DIR)/lib -Iinclude -I$(SRC)/kernel
ifeq ($(SERVER),1)
USER_CFLAGS += -DSERVER_BUILD       # v5.6 Phase 6: the Server Edition's libc gives freed memory back (SYS_MDISCARD)
USER_CFLAGS += -MMD -MP             # v5.6: header changes rebuild programs too
endif
USER_LDFLAGS := -nostdlib -static --gc-sections -T $(USER_DIR)/user.ld
USER_LIB_SRCS := $(filter-out $(USER_DIR)/lib/appmain.c,$(wildcard $(USER_DIR)/lib/*.c))
USER_LIB_OBJS := $(patsubst $(USER_DIR)/lib/%.c,$(USER_BUILD)/lib_%.o,$(USER_LIB_SRCS))
USER_LIBC_SRCS := $(filter-out $(USER_DIR)/libc/start.c,$(wildcard $(USER_DIR)/libc/*.c))
USER_LIBC_OBJS := $(patsubst $(USER_DIR)/libc/%.c,$(USER_BUILD)/libc_%.o,$(USER_LIBC_SRCS))
USER_HDRS := $(USER_DIR)/lib/kernel.h $(USER_DIR)/lib/wm.h $(USER_DIR)/lib/syscall.h include/smolos/abi.h include/smolos/version.h $(wildcard $(USER_DIR)/include/*.h) $(wildcard $(USER_DIR)/include/sys/*.h)
USER_RT_OBJS := $(USER_LIB_OBJS) $(USER_LIBC_OBJS)
USER_ELFS := $(patsubst %,$(USER_BUILD)/%.elf,$(USER_APPS) $(USER_PROGS))
APP_FLAGS_notepad := -DAPP_LAUNCH_FILE=notepad_open_file
APP_FLAGS_hexview := -DAPP_LAUNCH_FILE=hexview_open_file
ifeq ($(PIHOLE),1)
PAK :=
else
PAK := $(BUILD)/apps.pak
endif
ifeq ($(SERVER),1)
# the Server Edition's pack holds each program LZ4-compressed when that is
# smaller (pak.c unpacks them at boot): room in its 2 MiB between LBA 2048
# and 6144, which cannot move without changing the disk layout
PAK_FLAGS := --lz4
PAK_DEPS  := scripts/lz4k.py
endif

$(USER_BUILD)/crt0.o: $(USER_DIR)/lib/crt0.S | dirs
	@mkdir -p $(USER_BUILD)
	$(CC) -c $< -o $@

$(USER_BUILD)/lib_%.o: $(USER_DIR)/lib/%.c $(USER_HDRS) | dirs
	@mkdir -p $(USER_BUILD)
	$(CC) $(USER_CFLAGS) -c $< -o $@

$(USER_BUILD)/libc_%.o: $(USER_DIR)/libc/%.c $(USER_HDRS) | dirs
	@mkdir -p $(USER_BUILD)
	$(CC) $(USER_CFLAGS) -c $< -o $@

$(USER_BUILD)/%.app.o: $(USER_DIR)/apps/%.c $(USER_HDRS) | dirs
	@mkdir -p $(USER_BUILD)
	$(CC) $(USER_CFLAGS) -c $< -o $@

$(USER_BUILD)/%.main.o: $(USER_DIR)/lib/appmain.c $(USER_HDRS) | dirs
	@mkdir -p $(USER_BUILD)
	$(CC) $(USER_CFLAGS) $(if $(APP_FLAGS_$*),$(APP_FLAGS_$*),-DAPP_LAUNCH=$*_launch) -c $< -o $@

# GUI apps: launcher entry from appmain.c.
$(USER_BUILD)/%.elf: $(USER_BUILD)/%.app.o $(USER_BUILD)/%.main.o $(USER_BUILD)/crt0.o $(USER_RT_OBJS) $(USER_DIR)/user.ld
	$(LD) $(USER_LDFLAGS) -o $@ $(USER_BUILD)/crt0.o $< $(USER_BUILD)/$*.main.o $(USER_RT_OBJS)
	cp $@ $@.dbg
	$(OBJCOPY) --strip-all $@

# C programs: main() entry from user/libc/start.c.
$(USER_BUILD)/%.prog.o: $(USER_DIR)/progs/%.c $(USER_HDRS) | dirs
	@mkdir -p $(USER_BUILD)
	$(CC) $(USER_CFLAGS) -c $< -o $@

$(USER_BUILD)/libc_start.o: $(USER_DIR)/libc/start.c $(USER_HDRS) | dirs
	@mkdir -p $(USER_BUILD)
	$(CC) $(USER_CFLAGS) -c $< -o $@

$(foreach p,$(USER_PROGS),$(eval $(USER_BUILD)/$(p).elf: $(USER_BUILD)/$(p).prog.o $(USER_BUILD)/libc_start.o $(USER_BUILD)/crt0.o $(USER_RT_OBJS) $(USER_DIR)/user.ld ; \
	$(LD) $(USER_LDFLAGS) -o $$@ $(USER_BUILD)/crt0.o $(USER_BUILD)/$(p).prog.o $(USER_BUILD)/libc_start.o $(USER_RT_OBJS) && cp $$@ $$@.dbg && $(OBJCOPY) --strip-all $$@))

# v5.2: BearSSL (lib/bearssl, upstream sources unchanged, see SMOLOS.txt)
# built for user space into one archive; a program links only the
# objects it uses. No OS random source or clock: programs inject entropy
# from SYS_GETRANDOM and pass the RTC date to the X.509 engine.
ifeq ($(origin AR),default)
AR := $(patsubst %gcc,%ar,$(CC))
endif
BEARSSL_SRCS := $(shell find lib/bearssl/src -name '*.c' | sort)
BEARSSL_OBJS := $(patsubst lib/bearssl/src/%.c,$(USER_BUILD)/bearssl/%.o,$(BEARSSL_SRCS))
BEARSSL_LIB  := $(USER_BUILD)/libbearssl.a
BEARSSL_DEFS := -DBR_USE_URANDOM=0 -DBR_USE_GETENTROPY=0 -DBR_USE_WIN32_RAND=0 -DBR_RDRAND=0 \
                -DBR_USE_UNIX_TIME=0 -DBR_USE_WIN32_TIME=0 -DBR_AES_X86NI=0 -DBR_SSE2=0 -DBR_POWER8=0
BEARSSL_CFLAGS := $(USER_CFLAGS) -Ilib/bearssl/inc -Ilib/bearssl/src $(BEARSSL_DEFS) \
                  -Wno-shadow -Wno-sign-compare -Wno-unused-parameter -Wno-implicit-fallthrough
$(USER_BUILD)/bearssl/%.o: lib/bearssl/src/%.c | dirs
	@mkdir -p $(dir $@)
	$(CC) $(BEARSSL_CFLAGS) -c $< -o $@
$(BEARSSL_LIB): $(BEARSSL_OBJS)
	rm -f $@
	$(AR) rcs $@ $^

# v5.1: network daemons (user/daemons/<name>/*.c). They link the crypto
# vendored from OpenSSH 9.9p2 (lib/crypto/openssh, unchanged files) and
# SmolOS's own helpers (lib/crypto/smol), compiled for user space.
USER_DAEMONS := sshd smbd httpsd
ifeq ($(SERVER),1)
USER_DAEMONS += webadmind           # v5.5: the Server edition's web admin
endif
UCRYPTO_SRCS := lib/crypto/openssh/chacha.c lib/crypto/openssh/poly1305.c \
                lib/crypto/openssh/smult_curve25519_ref.c lib/crypto/openssh/ed25519.c \
                lib/crypto/openssh/hash.c lib/crypto/openssh/cipher-chachapoly.c \
                lib/crypto/openssh/openbsd-compat/sha2.c \
                lib/crypto/openssh/openbsd-compat/md5.c lib/crypto/smol/util.c \
                lib/crypto/smol/hmac.c lib/crypto/smol/md4.c lib/crypto/smol/pbkdf2.c
UCRYPTO_OBJS := $(patsubst %,$(USER_BUILD)/crypto_%.o,$(basename $(notdir $(UCRYPTO_SRCS))))
UCRYPTO_CFLAGS := $(USER_CFLAGS) -Ilib/crypto/compat -Ilib/crypto/openssh -Ilib/crypto/smol
define UCRYPTO_RULE
$(USER_BUILD)/crypto_$(basename $(notdir $(1))).o: $(1) | dirs
	@mkdir -p $(USER_BUILD)
	$$(CC) $$(UCRYPTO_CFLAGS) -Wno-shadow -Wno-sign-compare -Wno-unused-parameter -c $$< -o $$@
endef
$(foreach f,$(UCRYPTO_SRCS),$(eval $(call UCRYPTO_RULE,$(f))))
DAEMON_HDRS := $(wildcard $(USER_DIR)/daemons/common/*.h) $(wildcard lib/crypto/compat/*.h) $(wildcard lib/crypto/smol/*.h)
$(USER_BUILD)/daemon_%.o: $(USER_DIR)/daemons/common/%.c $(USER_HDRS) $(DAEMON_HDRS) | dirs
	@mkdir -p $(USER_BUILD)
	$(CC) $(UCRYPTO_CFLAGS) -I$(USER_DIR)/daemons/common -c $< -o $@
DAEMON_COMMON_OBJS := $(patsubst $(USER_DIR)/daemons/common/%.c,$(USER_BUILD)/daemon_%.o,$(wildcard $(USER_DIR)/daemons/common/*.c))
define DAEMON_RULE
$(1)_SRCS := $$(wildcard $(USER_DIR)/daemons/$(1)/*.c)
$(1)_OBJS := $$(patsubst $(USER_DIR)/daemons/$(1)/%.c,$(USER_BUILD)/$(1)_%.o,$$($(1)_SRCS)) $(DAEMON_COMMON_OBJS)
$(USER_BUILD)/$(1)_%.o: $(USER_DIR)/daemons/$(1)/%.c $(USER_HDRS) $$(wildcard $(USER_DIR)/daemons/$(1)/*.h) $(DAEMON_HDRS) | dirs
	@mkdir -p $(USER_BUILD)
	$$(CC) $$(UCRYPTO_CFLAGS) -Ilib/bearssl/inc -I$(USER_DIR)/daemons/$(1) -I$(USER_DIR)/daemons/common -c $$< -o $$@
$(USER_BUILD)/$(1).elf: $$($(1)_OBJS) $(USER_BUILD)/libc_start.o $(USER_BUILD)/crt0.o $(USER_RT_OBJS) $(UCRYPTO_OBJS) $$(BEARSSL_LIB) $(USER_DIR)/user.ld
	$$(LD) $$(USER_LDFLAGS) -o $$@ $(USER_BUILD)/crt0.o $$($(1)_OBJS) $(USER_BUILD)/libc_start.o $(USER_RT_OBJS) $(UCRYPTO_OBJS) $$(BEARSSL_LIB) && cp $$@ $$@.dbg && $$(OBJCOPY) --strip-all $$@
endef
$(foreach d,$(USER_DAEMONS),$(eval $(call DAEMON_RULE,$(d))))
# v5.5: the web admin's UI (HTML, CSS, JS) is compiled in, gzipped
$(USER_DIR)/daemons/webadmind/ui_assets.c: $(wildcard $(USER_DIR)/daemons/webadmind/ui/*) tools/gen_webui.py
	python3 tools/gen_webui.py $(USER_DIR)/daemons/webadmind/ui $@
USER_ELFS += $(patsubst %,$(USER_BUILD)/%.elf,$(USER_DAEMONS))

# v5.2: the Web Browser (user/browser): http/https/file, HTML layout,
# pictures (stb_image, lib/stb), forms. roots.c is generated from
# lib/certs/cacert.pem by tools/gen_trust_anchors.sh.
BROWSER_SRCS := $(wildcard $(USER_DIR)/browser/*.c)
BROWSER_OBJS := $(patsubst $(USER_DIR)/browser/%.c,$(USER_BUILD)/browser_%.o,$(BROWSER_SRCS))
$(USER_BUILD)/browser_%.o: $(USER_DIR)/browser/%.c $(USER_HDRS) $(wildcard $(USER_DIR)/browser/*.h) lib/stb/stb_image.h | dirs
	@mkdir -p $(USER_BUILD)
	$(CC) $(USER_CFLAGS) $(BROWSER_CFLAGS_$*) -Ilib/bearssl/inc -c $< -o $@
# stb_image's JPEG IDCT can overflow int on corrupt data (the result is
# clamped anyway): make that wrap-around defined instead of undefined.
BROWSER_CFLAGS_image := -fwrapv
$(USER_BUILD)/browser.elf: $(BROWSER_OBJS) $(USER_BUILD)/libc_start.o $(USER_BUILD)/crt0.o $(USER_RT_OBJS) $(BEARSSL_LIB) $(USER_DIR)/user.ld
	$(LD) $(USER_LDFLAGS) -o $@ $(USER_BUILD)/crt0.o $(BROWSER_OBJS) $(USER_BUILD)/libc_start.o $(USER_RT_OBJS) $(BEARSSL_LIB)
	cp $@ $@.dbg
	$(OBJCOPY) --strip-all $@
USER_PROGRAMS_EXTRA := browser
USER_ELFS += $(USER_BUILD)/browser.elf

$(BUILD)/apps.pak: $(USER_ELFS) tools/mkpak.py $(PAK_DEPS)
	python3 tools/mkpak.py $(PAK_FLAGS) $@ $(foreach a,$(USER_APPS) $(USER_PROGS) $(USER_DAEMONS) $(USER_PROGRAMS_EXTRA),$(a)=$(USER_BUILD)/$(a).elf)

.PHONY: all run run-img run-disk clean dirs apps

apps: $(BUILD)/apps.pak

# v5.5: the update file (Control Panel > Update & Restore in the Server
# edition, or "update apply" in a Terminal): boot code, stage2, kernel
# and app pack with SHA-256s (tools/mkupdate.py, src/kernel/update_fmt.h)
ifneq ($(PAK),)
SUP := $(BUILD)/smolos-$(SMOLOS_VERSION)-$(FLAVOUR).sup
endif

all: $(ISO) $(IMG) $(ISO_CANONICAL) $(IMG_CANONICAL) $(SUP)

ifneq ($(PAK),)
$(SUP): $(BUILD)/boot.bin $(BUILD)/stage2.bin $(BUILD)/kernel.bin $(PAK) tools/mkupdate.py
	python3 tools/mkupdate.py $@ --edition $(FLAVOUR) --version $(SMOLOS_VERSION) --build $$(date -u +%Y-%m-%d) \
	    --stage1 $(BUILD)/boot.bin --stage2 $(BUILD)/stage2.bin --kernel $(BUILD)/kernel.bin --pack $(PAK)
endif

dirs:
	@mkdir -p $(BUILD)

# --- bootloader ---
$(BUILD)/boot.bin: $(SRC)/boot/boot.asm | dirs
	$(NASM) -f bin $< -o $@

$(BUILD)/stage2.bin: $(SRC)/boot/stage2.asm | dirs
	$(NASM) -f bin $< -o $@

# --- kernel ---
$(BUILD)/%.o: $(SRC)/kernel/%.asm | dirs
	$(NASM) -f elf64 $< -o $@

$(BUILD)/%.o: $(SRC)/kernel/%.c | dirs
	$(CC) $(CFLAGS) -c $< -o $@

# v5.6 Phase 6: memset and memcpy themselves: GCC must not turn their byte
# loops into calls to memset/memcpy (they would call themselves)
$(BUILD)/string.o: $(SRC)/kernel/string.c | dirs
	$(CC) $(CFLAGS) -fno-tree-loop-distribute-patterns -c $< -o $@

$(BUILD)/kcrypto_sha2.o: lib/crypto/openssh/openbsd-compat/sha2.c | dirs
	$(CC) $(CFLAGS) -DSHA2_SMALL -c $< -o $@

$(BUILD)/kcrypto_util.o: lib/crypto/smol/util.c | dirs
	$(CC) $(CFLAGS) -c $< -o $@
$(BUILD)/kcrypto_pbkdf2.o: lib/crypto/smol/pbkdf2.c lib/crypto/smol/pbkdf2.h | dirs
	$(CC) $(CFLAGS) -c $< -o $@
$(BUILD)/kcrypto_md4.o: lib/crypto/smol/md4.c lib/crypto/smol/md4.h | dirs
	$(CC) $(CFLAGS) -c $< -o $@
$(BUILD)/kcrypto_poly1305.o: lib/crypto/openssh/poly1305.c lib/crypto/openssh/poly1305.h | dirs
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD)/kernel.elf: $(KERNEL_OBJS)
	$(LD) $(LDFLAGS) -o $@ $^

# v5.6: kernel.raw is the plain image (version-1 header); kernel.bin, what
# goes on the disk, the CD and into update files, is it compressed (LZ4,
# version-2 header, scripts/lz4k.py): stage2 unpacks it, so the kernel may
# outgrow stage2's 575 KiB load window.
$(BUILD)/kernel.raw: $(BUILD)/kernel.elf scripts/patch_kheader.py
	$(OBJCOPY) -O binary $< $@
	python3 scripts/patch_kheader.py $< $@ $(KERNEL_LOAD_ADDR) $(NM)

$(BUILD)/kernel.bin: $(BUILD)/kernel.raw scripts/lz4k.py
	python3 scripts/lz4k.py pack $< $@

# --- disk image ---
# v1.1 layout (sectors of 512 bytes):
#   sector  0           : boot.bin (MBR, 512 B) — now also carries an
#                         honest DOS partition table at offset 446.
#                         Parted/fdisk used to see a "blank" 64 MiB
#                         image; v1.1 declares one partition covering
#                         the SmolFS region so the disk looks
#                         partitioned instead of raw.
#   sectors 1..3        : unused (v3.3: the layout is 2048-byte aligned so
#                         the same bytes boot from an El Torito CD, whose
#                         sectors are 2048 bytes)
#   sectors 4..67       : stage2.bin (32 KiB, padded by NASM)
#   sectors 68..1217    : kernel.bin (up to 574 KiB — stage2's load window)
#   sector  2048        : SmolFS superblock (== partition 1 start)
#   sectors 2049..2176  : SmolFS inode table (128 inodes * 512 B)
#   sectors 2177..18560 : SmolFS data blocks (8 MiB usable)
# Image is 16 MiB. v1.0 was 64 MiB but only the first ~9 MiB ever held
# real bytes — the remainder was zero padding that bloated every
# release tarball. SmolFS still stays inside LBA28 with three orders
# of magnitude to spare. The 16 MiB file is the *qcow2 source* you
# import on Proxmox; the VM disk you carve out of your storage pool
# can still be whatever you like.
#
# Partition table written by `printf | dd` into bytes 446..510 of the
# MBR. Partition 1 covers sectors 2048..end (every byte the running
# kernel ever touches), is type 0xDA "Non-FS data" because SmolFS is
# not a Linux filesystem, and is *not* flagged bootable — BIOS reaches
# the kernel via the MBR boot code, not the partition. Boot code
# itself is well under 446 bytes (see `nasm -l`), so writing the
# table at offset 446 doesn't disturb stage1's instructions.
# v5.0 layout: the app pack (up to 2 MiB) sits at LBA 2048 right after
# the boot area, and partition 1 (FAT32, type 0x0C) runs from LBA 6144
# (3 MiB) to the end of the disk. The pack location is recorded in the
# MBR (offsets 438/442) for pak.c. Setup uses the same numbers.
IMG_SECTORS := 32768
PACK_LBA    := 2048
PART1_LBA   := 6144
PART1_LEN   := $(shell echo $$(( $(IMG_SECTORS) - $(PART1_LBA) )))

# Generate VERSION.TXT from the same single source of truth so the
# packaged docs always match the running kernel.
$(BUILD)/VERSION.TXT: include/smolos/version.h | dirs
	@printf 'SmolOS v%s\nbuild date: %s\nflavour: %s\n' \
	    "$(SMOLOS_VERSION)" "$$(date -u +%Y-%m-%d)" "$(FLAVOUR)" > $@

$(IMG): $(BUILD)/boot.bin $(BUILD)/stage2.bin $(BUILD)/kernel.bin $(PAK) \
        $(BUILD)/VERSION.TXT iso_root/README.TXT iso_root/BOOT.TXT \
        iso_root/LICENSE.TXT iso_root/CHANGELOG.TXT tools/mkfs_fat32.py tools/fat32.py
	dd if=/dev/zero of=$@ bs=512 count=$(IMG_SECTORS) status=none
	dd if=$(BUILD)/boot.bin   of=$@ bs=512 conv=notrunc status=none
	dd if=$(BUILD)/stage2.bin of=$@ bs=512 seek=4  conv=notrunc status=none
	dd if=$(BUILD)/kernel.bin of=$@ bs=512 seek=68 conv=notrunc status=none
ifneq ($(PAK),)
	test $$(( $$(stat -c %s $(PAK)) )) -le $$(( ($(PART1_LBA) - $(PACK_LBA)) * 512 )) || (echo "apps.pak does not fit the image" && false)
	dd if=$(PAK) of=$@ bs=512 seek=$(PACK_LBA) conv=notrunc status=none
	python3 scripts/write_mbr_part.py $@ $(PART1_LBA) $(PART1_LEN) 0C --pack $$(( $(PACK_LBA) * 512 )) $$(stat -c %s $(PAK))
else
	python3 scripts/write_mbr_part.py $@ $(PART1_LBA) $(PART1_LEN) 0C
endif
	# Format the partition as FAT32 on the host and seed the starter
	# file tree (same layout Setup produces on a fresh disk).
	python3 tools/mkfs_fat32.py $@ $(PART1_LBA) $(PART1_LEN) \
	    Documents/ www/ system/ Docs/ \
	    Docs/README.TXT=iso_root/README.TXT \
	    VERSION.TXT=$(BUILD)/VERSION.TXT \
	    Docs/BOOT.TXT=iso_root/BOOT.TXT \
	    Docs/LICENSE.TXT=iso_root/LICENSE.TXT \
	    Docs/CHANGELOG.TXT=iso_root/CHANGELOG.TXT \
	    welcome.txt:"Welcome to SmolOS!\nSee Docs\\README.TXT for the layout.\n" \
	    motd.txt:"FAT32 on IDE disk - your edits survive reboots.\n" \
	    Documents/notes.txt:"My Documents\nSave your files here.\n"
	python3 tools/fatls.py $@ $(PART1_LBA) --check

# El Torito ISO with no-emulation BIOS boot (v3.3: a real installer CD).
#
# The boot image is build/setup.img: stage1 + stage2 + kernel only, laid
# out exactly like the first 600-odd KiB of the disk image. xorriso's
# -boot-info-table writes the image's CD LBA into stage1 at offset 12
# (stage1 reserves offsets 8..63 for it), which is how stage1/stage2
# find their sectors on a 2048-byte-sector device. boot-load-size 4
# makes the BIOS pre-load 4 * 512 = 2048 bytes (stage1 plus padding)
# at 0x7C00.
#
# The kernel notices it was booted from a CD (bootinfo boot_sector_size
# == 2048) and runs Setup, which installs the same stage1/stage2/kernel
# bytes — taken from the pristine low-memory copy stage2 loaded, CRC
# verified — onto the first IDE disk and formats SmolFS there.
#
# The ISO root also carries the doc set so a user mounting the .iso on
# the host can read README/BOOT/etc. without booting first.
SETUP_IMG := $(BUILD)/setup.img

$(SETUP_IMG): $(BUILD)/boot.bin $(BUILD)/stage2.bin $(BUILD)/kernel.bin $(PAK) scripts/write_pack_fields.py
	dd if=/dev/zero of=$@ bs=2048 count=$$(( (34816 + $$(stat -c %s $(BUILD)/kernel.bin) + 2047) / 2048 )) status=none
	dd if=$(BUILD)/boot.bin   of=$@ bs=512 conv=notrunc status=none
	dd if=$(BUILD)/stage2.bin of=$@ bs=512 seek=4  conv=notrunc status=none
	dd if=$(BUILD)/kernel.bin of=$@ bs=512 seek=68 conv=notrunc status=none
ifneq ($(PAK),)
	# v4.0: the app pack follows the kernel on the next 2048-byte boundary.
	packoff=$$(stat -c %s $@); cat $(PAK) >> $@; \
	python3 scripts/write_pack_fields.py $@ $$packoff $$(stat -c %s $(PAK)); \
	truncate -s $$(( ( $$(stat -c %s $@) + 2047 ) / 2048 * 2048 )) $@
endif

$(ISO): $(SETUP_IMG) iso_root/README.TXT iso_root/BOOT.TXT iso_root/LICENSE.TXT \
        iso_root/CHANGELOG.TXT $(BUILD)/VERSION.TXT
	@rm -rf $(BUILD)/iso
	@mkdir -p $(BUILD)/iso
	cp $(SETUP_IMG) $(BUILD)/iso/setup.img
	cp iso_root/README.TXT      $(BUILD)/iso/
	cp iso_root/BOOT.TXT        $(BUILD)/iso/
	cp iso_root/LICENSE.TXT     $(BUILD)/iso/
	cp iso_root/CHANGELOG.TXT   $(BUILD)/iso/
	cp $(BUILD)/VERSION.TXT     $(BUILD)/iso/
	$(XORRISO) -as mkisofs \
	    -V "SMOLOS_$(SMOLOS_VERSION)" \
	    -b setup.img \
	    -no-emul-boot \
	    -boot-load-size 4 \
	    -boot-info-table \
	    -o $@ \
	    $(BUILD)/iso

# Canonical-name copies for the desktop flavour. The user-facing names
# are smolos.iso / smolos.img per the v1.3 spec; the versioned names
# stick around so an upgrade keeps both releases on disk.
$(BUILD)/smolos.iso: $(ISO)
	cp $< $@

$(BUILD)/smolos.img: $(IMG)
	cp $< $@

# Default network: virtio-net with QEMU's user-mode SLIRP stack.
# DHCP server lives at 10.0.2.2, DNS at 10.0.2.3. The guest gets
# 10.0.2.15 and full outbound NAT to the host's network.
NIC_FLAGS := -nic user,model=virtio-net-pci

# `make run` boots the raw .img as a writeable IDE disk (a pre-installed
# system). `make run-cd` boots the installer CD instead.
run: $(IMG)
	$(QEMU) -drive format=raw,file=$<,if=ide -m 1024 -serial stdio $(NIC_FLAGS)

# Boot the installer CD with a blank 32 MiB IDE disk: this is the
# "install SmolOS on a new machine" path. Setup partitions and formats
# build/install-target.img; `make run-installed` then boots it.
run-cd: $(ISO)
	test -f $(BUILD)/install-target.img || dd if=/dev/zero of=$(BUILD)/install-target.img bs=1M count=32 status=none
	$(QEMU) -cdrom $< -drive format=raw,file=$(BUILD)/install-target.img,if=ide \
	        -m 1024 -boot d -serial stdio $(NIC_FLAGS)

run-installed:
	$(QEMU) -drive format=raw,file=$(BUILD)/install-target.img,if=ide -m 1024 -serial stdio $(NIC_FLAGS)

run-img: $(IMG)
	$(QEMU) -drive format=raw,file=$<,if=ide -m 1024 -serial stdio $(NIC_FLAGS)

# Boot the ISO but mount the .img as a writeable IDE disk so SmolFS
# can persist files between reboots.
run-disk: $(ISO) $(IMG)
	$(QEMU) -cdrom $(ISO) \
	        -drive format=raw,file=$(IMG),if=ide \
	        -m 1024 -boot d -serial stdio $(NIC_FLAGS)

# `make run-nonet` is the same path as `make run` but without a NIC,
# matching the pre-network behaviour for parity testing.
run-nonet: $(IMG)
	$(QEMU) -drive format=raw,file=$<,if=ide -m 1024 -serial stdio

# --- Per-flavour convenience targets ---
# These force a clean rebuild before switching flavours so you can
# never end up with a half-Ubuntu / half-Pi-hole binary from stale
# .o files cached with the wrong -DPIHOLE_BUILD setting.
#
# `make desktop` -> XP-style desktop only. Output: smolos-<ver>-xp.{iso,img}
# `make pihole` -> Pi-hole headless only. Output: smolos-pihole.{iso,img}
.PHONY: desktop ubuntu pihole run-pihole

desktop:
	$(MAKE) clean
	$(MAKE) all

# Historical alias (the v1.x/v2.x desktop line was Ubuntu-themed).
ubuntu: desktop

pihole:
	$(MAKE) clean
	$(MAKE) PIHOLE=1 all

# Boot the Pi-hole edition under QEMU and forward host:5353 -> guest:53
# so a host `dig @127.0.0.1 -p 5353 ads.example.com` round-trips
# through the sinkhole. virtio-net + slirp DHCP is identical to the
# desktop edition.
run-pihole: pihole
	$(QEMU) -drive format=raw,file=$(BUILD)/smolos-$(SMOLOS_VERSION)-pihole.img,if=ide \
	        -m 1024 -serial stdio \
	        -nic user,model=virtio-net-pci,hostfwd=udp::5353-:53

clean:
	rm -rf $(BUILD)

ifeq ($(SERVER),1)
-include $(shell find $(BUILD) -name '*.d' 2>/dev/null)
endif
