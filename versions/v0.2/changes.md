# SmolOS v0.2 — changes vs v0.1

## New features

### Networking (the headline)

- **virtio-net (legacy PCI) driver.** Detects vendor `0x1AF4` device
  `0x1000`, programs BAR0 I/O space, sets up two virtqueues with 16
  active 2 KiB buffers each, routes the device IRQ through the
  existing dispatcher in `irq.c`.
- **Protocol stack:** Ethernet framing, ARP (table + replies),
  IPv4, ICMP echo (we reply to pings, and we can ping out), UDP,
  DHCP client, DNS A-record resolver.
- **Auto DHCP.** On boot SmolOS broadcasts a Discover, accepts the
  first Offer, and binds. Under QEMU/Proxmox SLIRP the typical
  result is `10.0.2.15` with gateway `10.0.2.2` and DNS `10.0.2.3`.
- **Network app.** The placeholder "Network Neighborhood" is gone;
  there's a real app showing chipset, MAC, link/DHCP state, IP /
  netmask / gateway / DNS, RX+TX counters, and an interactive Ping
  field that takes either a hostname or a dotted-quad.

### Reliability

These were prioritised from `STABILITY.md`'s tier list. Tier S and
most of Tier A are now gone.

- **Pooled task stacks.** `task_exit` no longer leaks 16 KiB of kheap
  per launched app. Stacks are reused from a 16-slot static pool.
  This is the biggest "OS slowly dies" fix.
- **IRQ-safe PMM and kheap.** `cli/sti` bracket bitmap mutations and
  the bump-pointer update so a PIT tick mid-allocation can't double-
  issue a frame.
- **Framebuffer reserved in PMM.** `gfx_init` now feeds the FB range
  into `pmm_reserve_range` so the allocator can never hand out a page
  that the desktop is drawing into.
- **Loud kmalloc OOM.** Instead of returning NULL silently and
  surfacing as a strange downstream bug, the bump heap going dry
  panics immediately with a clear message.
- **Double-fault handler on IST1.** A new 4 KiB stack in the TSS
  hosts `#DF`. A kernel stack overflow now renders a panic screen
  instead of triple-faulting into a silent reboot.
- **BSS zeroed at entry.** `entry.asm` explicitly zeroes the kernel's
  `.bss` before calling `kmain`, so we no longer rely on the
  hypervisor or hardware zero-initialising RAM.

## Bug fixes

- `task_sleep_ms` was already rounding sub-tick sleeps up in the
  predecessor; that round-up is preserved here.

## Build / Makefile

- New `make run-nonet` target boots without a NIC for parity testing
  against v0.1 behaviour.
- `make run`, `make run-img`, `make run-disk`, `make run-cd` now all
  attach `-nic user,model=virtio-net-pci` automatically.

## Compatibility notes

- The on-disk SmolFS layout is unchanged. v0.2 mounts a v0.1 disk
  image cleanly.
- The syscall ABI is unchanged. User binaries built against v0.1 run.

## Known issues remaining

See the repo's `STABILITY.md` for the full list. The biggest ones
that did NOT make it into v0.2:

- **No syscall pointer validation.** A user binary that passes a
  kernel address to `sys_fsread` etc. can still cause the kernel to
  scribble its own memory. (Targeted for v0.3.)
- **ATA PIO blocks the WM task.** Saving a file briefly stalls the
  desktop.
- **No guard pages below stacks.** Stack overflows now hit the IST1
  handler instead of triple-faulting, but they still corrupt
  whatever was below the stack first.
- **No TCP.** ICMP and UDP only.
