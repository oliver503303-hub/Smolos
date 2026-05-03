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
NASM    ?= nasm
XORRISO ?= xorriso
QEMU    ?= qemu-system-x86_64

BUILD := build
SRC   := src

CFLAGS  := -ffreestanding -fno-stack-protector -fno-pic -mno-red-zone \
           -mno-mmx -mno-sse -mno-sse2 -mcmodel=kernel \
           -Wall -Wextra -Wstrict-prototypes -Wshadow \
           -O2 -nostdlib -fno-builtin -std=gnu11
LDFLAGS := -nostdlib -static -T $(SRC)/kernel/linker.ld

# `make PIHOLE=1` switches kernel.c onto the headless DNS-sinkhole
# boot path. Same kernel sources, same .iso layout, same Proxmox VM
# spec — only the boot behaviour changes (no login, no WM, just the
# pihole_main_task + watchdog).
ifeq ($(PIHOLE),1)
CFLAGS += -DPIHOLE_BUILD
endif

C_SRCS   := $(wildcard $(SRC)/kernel/*.c)
ASM_SRCS := $(wildcard $(SRC)/kernel/*.asm)

C_OBJS   := $(patsubst $(SRC)/kernel/%.c,$(BUILD)/%.o,$(C_SRCS))
ASM_OBJS := $(patsubst $(SRC)/kernel/%.asm,$(BUILD)/%.o,$(ASM_SRCS))

# entry.o must be FIRST so its .entry section ends up at the start of the binary.
KERNEL_OBJS := $(BUILD)/entry.o $(filter-out $(BUILD)/entry.o,$(ASM_OBJS) $(C_OBJS))

.PHONY: all run run-img run-disk clean dirs

all: $(BUILD)/smolos.iso $(BUILD)/smolos.img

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

$(BUILD)/kernel.bin: $(BUILD)/kernel.elf
	$(OBJCOPY) -O binary $< $@

# --- disk image ---
# v1.0 layout (sectors of 512 bytes):
#   sector  0           : boot.bin (MBR, 512 B)
#   sectors 1..64       : stage2.bin (32 KiB, padded by NASM)
#   sectors 65..1088    : kernel.bin (up to 512 KiB)
#   sector  2048        : SmolFS superblock
#   sectors 2049..2176  : SmolFS inode table (128 inodes * 512 B)
#   sectors 2177..18560 : SmolFS data blocks (8 MiB usable)
# Image is 64 MiB so SmolFS has plenty of room and stays inside LBA28.
# The v1.0 minimum-spec 32 GiB host disk is for the *host*, not what
# the OS itself writes — booting only ever touches the first 64 MiB.
$(BUILD)/smolos.img: $(BUILD)/boot.bin $(BUILD)/stage2.bin $(BUILD)/kernel.bin
	dd if=/dev/zero of=$@ bs=512 count=131072 status=none
	dd if=$(BUILD)/boot.bin   of=$@ bs=512 conv=notrunc status=none
	dd if=$(BUILD)/stage2.bin of=$@ bs=512 seek=1  conv=notrunc status=none
	dd if=$(BUILD)/kernel.bin of=$@ bs=512 seek=65 conv=notrunc status=none

# El Torito ISO with no-emulation BIOS boot of our raw image.
# We deliberately omit -boot-info-table: that option would patch 56 bytes
# at offset 8 of boot.bin and clobber stage1's executable code (the table
# would land right on top of `mov ss, ax` and the rest of early setup).
# Stage1 has no need for the table.
# boot-load-size 4 makes the BIOS pre-load 4 * 512 = 2048 bytes (just
# stage1) at 0x7C00; stage2 and the kernel are then read by stage1/stage2
# via INT 13h LBA in 512-byte units, which SeaBIOS presents correctly for
# this drive.
$(BUILD)/smolos.iso: $(BUILD)/smolos.img
	@mkdir -p $(BUILD)/iso
	cp $(BUILD)/smolos.img $(BUILD)/iso/smolos.img
	$(XORRISO) -as mkisofs \
	    -V "SMOLOS" \
	    -b smolos.img \
	    -no-emul-boot \
	    -boot-load-size 4 \
	    -o $@ \
	    $(BUILD)/iso

# Default network: virtio-net with QEMU's user-mode SLIRP stack.
# DHCP server lives at 10.0.2.2, DNS at 10.0.2.3. The guest gets
# 10.0.2.15 and full outbound NAT to the host's network.
NIC_FLAGS := -nic user,model=virtio-net-pci

# `make run` boots the raw .img as a writeable IDE disk. This is the
# supported path because BIOS exposes 512-byte sectors there, matching
# our bootloaders' assumptions. CD/El Torito boot (make run-cd) currently
# does not work — see boot/boot.asm comment for the sector-size issue.
run: $(BUILD)/smolos.img
	$(QEMU) -drive format=raw,file=$<,if=ide -m 1024 -serial stdio $(NIC_FLAGS)

# Legacy: boot the ISO from CD. Currently broken on QEMU/SeaBIOS because
# the no-emul El Torito path presents 2048-byte sectors and our stage1
# can't reliably re-read stage2/kernel from the CD. Kept for future fixes.
run-cd: $(BUILD)/smolos.iso
	$(QEMU) -cdrom $< -m 1024 -boot d -serial stdio $(NIC_FLAGS)

run-img: $(BUILD)/smolos.img
	$(QEMU) -drive format=raw,file=$<,if=ide -m 1024 -serial stdio $(NIC_FLAGS)

# Boot the ISO but mount the .img as a writeable IDE disk so SmolFS
# can persist files between reboots.
run-disk: $(BUILD)/smolos.iso $(BUILD)/smolos.img
	$(QEMU) -cdrom $(BUILD)/smolos.iso \
	        -drive format=raw,file=$(BUILD)/smolos.img,if=ide \
	        -m 1024 -boot d -serial stdio $(NIC_FLAGS)

# `make run-nonet` is the same path as `make run` but without a NIC,
# matching the pre-network behaviour for parity testing.
run-nonet: $(BUILD)/smolos.img
	$(QEMU) -drive format=raw,file=$<,if=ide -m 1024 -serial stdio

# --- Pi-hole edition convenience targets ---
# `make pihole` rebuilds the kernel with -DPIHOLE_BUILD and writes a
# fresh smolos.iso / smolos.img with the headless DNS-sinkhole boot
# path. The output ISO is the same shape as the desktop edition, so
# the Proxmox spec is unchanged — drop it on a CD and boot.
.PHONY: pihole run-pihole
pihole:
	$(MAKE) clean
	$(MAKE) PIHOLE=1 all

# Boot the Pi-hole edition under QEMU and forward host:5353 -> guest:53
# so a host `dig @127.0.0.1 -p 5353 ads.example.com` round-trips
# through the sinkhole. virtio-net + slirp DHCP is identical to the
# desktop edition.
run-pihole: pihole
	$(QEMU) -drive format=raw,file=$(BUILD)/smolos.img,if=ide -m 1024 \
	        -serial stdio \
	        -nic user,model=virtio-net-pci,hostfwd=udp::5353-:53

clean:
	rm -rf $(BUILD)
