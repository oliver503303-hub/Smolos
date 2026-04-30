# SmolOS — build a bootable .iso for a custom 64-bit kernel
#
# Usage:
#   make            -> build smolos.iso
#   make run        -> boot smolos.iso in QEMU
#   make run-img    -> boot the raw .img in QEMU (skips ISO wrapping)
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
           -Wall -Wextra -O2 -nostdlib -fno-builtin -std=gnu11
LDFLAGS := -nostdlib -static -T $(SRC)/kernel/linker.ld

KERNEL_OBJS := $(BUILD)/entry.o \
               $(BUILD)/kernel.o \
               $(BUILD)/gfx.o \
               $(BUILD)/kbd.o

.PHONY: all run run-img clean dirs

all: $(BUILD)/smolos.iso

dirs:
	@mkdir -p $(BUILD)

# --- bootloader ---
$(BUILD)/boot.bin: $(SRC)/boot/boot.asm | dirs
	$(NASM) -f bin $< -o $@

$(BUILD)/stage2.bin: $(SRC)/boot/stage2.asm | dirs
	$(NASM) -f bin $< -o $@

# --- kernel ---
$(BUILD)/entry.o: $(SRC)/kernel/entry.asm | dirs
	$(NASM) -f elf64 $< -o $@

$(BUILD)/%.o: $(SRC)/kernel/%.c | dirs
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD)/kernel.elf: $(KERNEL_OBJS)
	$(LD) $(LDFLAGS) -o $@ $^

$(BUILD)/kernel.bin: $(BUILD)/kernel.elf
	$(OBJCOPY) -O binary $< $@

# --- disk image ---
# Layout (sectors of 512 bytes):
#   sector  0      : boot.bin (MBR, 512 B)
#   sectors 1..64  : stage2.bin (32 KiB, padded by NASM)
#   sectors 65..   : kernel.bin (up to 128 KiB)
$(BUILD)/smolos.img: $(BUILD)/boot.bin $(BUILD)/stage2.bin $(BUILD)/kernel.bin
	dd if=/dev/zero of=$@ bs=512 count=2880 status=none
	dd if=$(BUILD)/boot.bin   of=$@ bs=512 conv=notrunc status=none
	dd if=$(BUILD)/stage2.bin of=$@ bs=512 seek=1  conv=notrunc status=none
	dd if=$(BUILD)/kernel.bin of=$@ bs=512 seek=65 conv=notrunc status=none

# El Torito ISO with no-emulation BIOS boot of our raw image
$(BUILD)/smolos.iso: $(BUILD)/smolos.img
	@mkdir -p $(BUILD)/iso
	cp $(BUILD)/smolos.img $(BUILD)/iso/smolos.img
	$(XORRISO) -as mkisofs \
	    -V "SMOLOS" \
	    -b smolos.img \
	    -no-emul-boot \
	    -boot-load-size 4 \
	    -boot-info-table \
	    -o $@ \
	    $(BUILD)/iso

run: $(BUILD)/smolos.iso
	$(QEMU) -cdrom $< -m 256 -boot d

run-img: $(BUILD)/smolos.img
	$(QEMU) -drive format=raw,file=$<,if=ide -m 256

clean:
	rm -rf $(BUILD)
