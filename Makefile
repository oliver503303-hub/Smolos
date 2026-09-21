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
           -Iinclude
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
CFLAGS    += -DPIHOLE_BUILD
FLAVOUR   := pihole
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
ISO_CANONICAL := $(BUILD)/smolos.iso
IMG_CANONICAL := $(BUILD)/smolos.img
endif

ALL_C    := $(wildcard $(SRC)/kernel/*.c)
ASM_SRCS := $(wildcard $(SRC)/kernel/*.asm)

# Desktop-only sources — only linked into the Win98 / Ubuntu
# flavours. Excluded from the Pi-hole binary so its strings table
# can't possibly mention Notepad / Paint / Solitaire / etc.
DESKTOP_C := $(SRC)/kernel/wm.c \
             $(SRC)/kernel/desktop.c \
             $(SRC)/kernel/startmenu.c \
             $(SRC)/kernel/contextmenu.c \
             $(SRC)/kernel/dialog.c \
             $(SRC)/kernel/apps.c \
             $(SRC)/kernel/shell.c \
             $(SRC)/kernel/tshell.c \
             $(wildcard $(SRC)/kernel/app_*.c) \
             $(wildcard $(SRC)/kernel/asset_*.c)

# Pi-hole-only sources — only linked into the Pi-hole flavour.
# Excluded from the desktop binary so it can't accidentally answer
# DNS or expose blocklist strings. v2.0 adds the pihole2_*.c family
# (cache, resolver shim, DHCP server, web UI, audit, policy, …).
PIHOLE_C := $(SRC)/kernel/pihole.c \
            $(wildcard $(SRC)/kernel/pihole2_*.c)

ifeq ($(PIHOLE),1)
EXCLUDE_C := $(DESKTOP_C)
else
EXCLUDE_C := $(PIHOLE_C)
endif

C_SRCS := $(filter-out $(EXCLUDE_C),$(ALL_C))

C_OBJS   := $(patsubst $(SRC)/kernel/%.c,$(BUILD)/%.o,$(C_SRCS))
ASM_OBJS := $(patsubst $(SRC)/kernel/%.asm,$(BUILD)/%.o,$(ASM_SRCS))

# entry.o must be FIRST so its .entry section ends up at the start of the binary.
KERNEL_OBJS := $(BUILD)/entry.o $(filter-out $(BUILD)/entry.o,$(ASM_OBJS) $(C_OBJS))

.PHONY: all run run-img run-disk clean dirs smolfs-format

all: $(ISO) $(IMG) $(ISO_CANONICAL) $(IMG_CANONICAL)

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

$(BUILD)/kernel.elf: $(KERNEL_OBJS)
	$(LD) $(LDFLAGS) -o $@ $^

$(BUILD)/kernel.bin: $(BUILD)/kernel.elf scripts/patch_kheader.py
	$(OBJCOPY) -O binary $< $@
	python3 scripts/patch_kheader.py $< $@ $(KERNEL_LOAD_ADDR) $(NM)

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
IMG_SECTORS := 32768
PART1_LBA   := 2048
PART1_LEN   := $(shell echo $$(( $(IMG_SECTORS) - $(PART1_LBA) )))

# Generate VERSION.TXT from the same single source of truth so the
# packaged docs always match the running kernel.
$(BUILD)/VERSION.TXT: include/smolos/version.h | dirs
	@printf 'SmolOS v%s\nbuild date: %s\nflavour: %s\n' \
	    "$(SMOLOS_VERSION)" "$$(date -u +%Y-%m-%d)" "$(FLAVOUR)" > $@

$(IMG): $(BUILD)/boot.bin $(BUILD)/stage2.bin $(BUILD)/kernel.bin \
        $(BUILD)/VERSION.TXT iso_root/README.TXT iso_root/BOOT.TXT \
        iso_root/LICENSE.TXT iso_root/CHANGELOG.TXT tools/mkfs.smolfs
	dd if=/dev/zero of=$@ bs=512 count=$(IMG_SECTORS) status=none
	dd if=$(BUILD)/boot.bin   of=$@ bs=512 conv=notrunc status=none
	dd if=$(BUILD)/stage2.bin of=$@ bs=512 seek=4  conv=notrunc status=none
	dd if=$(BUILD)/kernel.bin of=$@ bs=512 seek=68 conv=notrunc status=none
	python3 scripts/write_mbr_part.py $@ $(PART1_LBA) $(PART1_LEN)
	# Pre-format the SmolFS region on the host and seed it with the
	# starter file set. The first boot then mounts a populated FS
	# instead of the kernel formatting + seeding on the fly.
	python3 tools/mkfs.smolfs $@ \
	    README.TXT=iso_root/README.TXT \
	    VERSION.TXT=$(BUILD)/VERSION.TXT \
	    BOOT.TXT=iso_root/BOOT.TXT \
	    LICENSE.TXT=iso_root/LICENSE.TXT \
	    CHANGELOG.TXT=iso_root/CHANGELOG.TXT \
	    welcome.txt:"Welcome to SmolOS!\nSee README.TXT for the layout.\n" \
	    motd:"SmolFS on IDE disk - your edits survive reboots.\n"

# Convenience target: re-run mkfs.smolfs against an existing image,
# wiping the SmolFS region only (bootloader + kernel stay put). Useful
# if you've corrupted the filesystem and want a clean start without
# rebuilding the kernel.
smolfs-format: $(IMG) $(BUILD)/VERSION.TXT
	python3 tools/mkfs.smolfs $(IMG) \
	    README.TXT=iso_root/README.TXT \
	    VERSION.TXT=$(BUILD)/VERSION.TXT \
	    BOOT.TXT=iso_root/BOOT.TXT \
	    LICENSE.TXT=iso_root/LICENSE.TXT \
	    CHANGELOG.TXT=iso_root/CHANGELOG.TXT \
	    welcome.txt:"Welcome to SmolOS!\nSee README.TXT for the layout.\n" \
	    motd:"SmolFS on IDE disk - your edits survive reboots.\n"
	python3 tools/fsck.smolfs $(IMG)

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

$(SETUP_IMG): $(BUILD)/boot.bin $(BUILD)/stage2.bin $(BUILD)/kernel.bin
	dd if=/dev/zero of=$@ bs=2048 count=$$(( (34816 + $$(stat -c %s $(BUILD)/kernel.bin) + 2047) / 2048 )) status=none
	dd if=$(BUILD)/boot.bin   of=$@ bs=512 conv=notrunc status=none
	dd if=$(BUILD)/stage2.bin of=$@ bs=512 seek=4  conv=notrunc status=none
	dd if=$(BUILD)/kernel.bin of=$@ bs=512 seek=68 conv=notrunc status=none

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
