# VM Station and Container Manager (SmolOS Server)

VM Station runs virtual machines on the server; Container Manager runs
Docker containers in one of them. Both are in the Server Edition only and
do nothing until an Administrator uses them.

## What you need

- **A processor with AMD-V (SVM) and nested paging, or Intel VT-x with
  EPT** (v5.7: Intel too). In Proxmox: CPU type `host`, and nested
  virtualization on the host: `kvm_amd nested=1` on AMD, `kvm_intel
  nested=1` on Intel (`cat /sys/module/kvm_intel/parameters/nested` says
  `Y` when it is on). `vm probe` in the Terminal says which one this
  server has (`hv=AMD-V` or `hv=VT-x`) and runs a test guest once.
- **A core kept free for virtual machines.** Each VM runs on a core of its
  own that runs nothing else. Control Panel > Hardware & Power > Processor
  (or `cpu set reserve=1` in the Terminal), then restart. The server needs
  at least 3 cores for that (core 0 and one more stay with the server).
- **Memory.** A VM's memory is taken from the server while it runs, in
  whole 2 MiB pieces; the server keeps its own reserve free. More than
  1 GiB in the server is needed (VM memory comes from above the first GiB).
- **Disk space on C:.** A VM's disks are files in `C:\system\vms\NAME\`,
  up to 64 GiB each when C: is exFAT (v5.7), 4095 MiB on a FAT32 C:
  (Storage Manager > Convert C: to exFAT). A new disk is
  written with zeros first, so a VM never sees what deleted files left.
  While a VM runs, its disk files cannot be changed, deleted or renamed
  from the server. A disk file outside the VM's own folder is read-only
  for the VM unless it is set with `,rw` (`disk2=C:\Users\Public\x.img,rw`);
  `,ro` makes any disk read-only.

## VM Station

Package Center > Virtualization > VM Station > Open. Or the Terminal:

| Command | What it does |
| --- | --- |
| `vm probe` | can this server run VMs (and a test guest runs once) |
| `vm list` | every VM and its state |
| `vm create NAME [mem=MiB] [disk=MiB] [net=on\|off] [kernel=PATH] [initrd=PATH] ["cmdline=..."]` | a new VM (its folder, `vm.cfg`, a disk); every setting is checked before anything is made |
| `vm set NAME kernel=PATH initrd=PATH "cmdline=..."` | what it boots; also `mem=`, `net=`, `autostart=`, `initrd2=`, `disk1=` .. `disk3=` (a path, with `,ro` or `,rw` after it if wanted) |
| `vm disk NAME add MiB` / `vm disk NAME remove N` | disks (a removed disk file in the VM's folder is deleted) |
| `vm start NAME` / `vm stop NAME` | stop is immediate, like pulling the plug |
| `vm console NAME [POS]` / `vm send NAME TEXT` | its serial console (COM1) |
| `vm stat NAME` | counters, and why it stopped |
| `vm delete NAME` | the VM and its folder |

A VM boots a **64-bit Linux kernel (a bzImage) with its initrd** directly:
there is no BIOS and no installer CD. Upload the kernel and initrd with
File Station (for example Alpine Linux's `vmlinuz-virt` and
`initramfs-virt` from its netboot folder), then set them. Kernel command
line `console=ttyS0` puts Linux's console on the VM's serial port, which
the Console window shows and types into.

The VM's small PC: one CPU; the 8259 interrupt controllers; the 8254
timer; two serial ports (COM1 the console, COM2 for Container Manager's
agent); the clock (CMOS and kvmclock); PCI with up to three virtio disks
(`/dev/vda`..`vdc`) and a virtio network card. The network card is
**bridged**: the VM is another computer on the server's network with a
MAC address of its own (02:53:4d and three random bytes, chosen when the
VM is made and kept in its `vm.cfg`, so it is the same at every start;
a VM made before this keeps the address it had), gets its address by
DHCP, and can reach the server and the other VMs.

The Console shows what the VM writes on its serial port as text: escape
sequences, control characters (also UTF-8's C1 ones) and bytes that are
not UTF-8 are left out, so a VM cannot work the terminal of whoever
reads it (the web admin, `vm console` over SSH or the serial console).
Settings cannot hold control characters. A value with a space and a `"`
at the same time cannot be given to `vm set` (the Terminal has no way to
write it): the web admin says so instead of changing it.

Every change is written to the log (Log Center) with the account that
made it: a VM made, its settings (their names, not their values), disks
added or removed, started, stopped, deleted, and Container Manager's
pull, run, start, stop, remove (the container's name, image and port;
never its variable).

What does not work: other operating systems than 64-bit Linux started
this way (no BIOS or UEFI, no Windows, no ISO boot); more than one CPU per
VM; graphics (serial console only); USB; snapshots; moving a VM while it
runs. A guest that turns paging off is stopped (QEMU's emulation without
KVM skips nested paging then; on Intel it is refused the same way). On
Intel, AMD's VMMCALL instruction is an invalid instruction for the guest
(Linux uses VMCALL there by itself).

## Container Manager

Package Center > Virtualization > Container Manager > Open > Install.
Install downloads Alpine Linux 3.24.2's netboot kernel and initramfs
(about 22 MB) from `dl-cdn.alpinelinux.org` with the server's `fetch`
program, and uses them only if their SHA-256 is the one written in
SmolOS (`vm containers` in the Terminal shows the check; the VM checks
them again at every start). `fetch` writes into `NAME.part` and makes it
`NAME` only when all of it came: an answer that is not a success (2xx),
bigger than the file SmolOS knows, cut short or silent for a minute is
refused and leaves nothing behind; one download runs at a time, and the
web admin stops one that takes more than 20 minutes. Install then makes a
VM called `containers` (1 GiB of memory and a 4000 MiB data disk by
default) that starts with the server, and starts it. It is not made
while another VM's disk is being made (it would get no data disk).

The VM downloads Alpine's kernel modules (about 22 MB) at every start,
and Docker with what it needs (about 95 MB) at its first start, when it
also formats the data disk; later starts take Docker from the data disk.
Images and containers live on the data disk.
If Docker does not start (no internet on the first start, for example),
Container Manager says so; its Console shows why.
When Docker runs, Container Manager lists containers and images, pulls an
image, runs a container with one port and one variable (it starts again
with the VM until you stop it), stops, starts and removes containers,
shows their logs and removes images.

A container's port is on the **VM's own address** (shown at the top of
Container Manager), not the server's: `http://<VM address>:<port>`.

What does not work yet: volumes, networks, compose files, more than one
port or variable per container, private registries that need a password,
limits on memory or CPU per container.

## How it works (for maintainers)

- `src/kernel/srv_vm.c`: the VMs, the `vm` command, the world switch
  (VMRUN on the VM's core), loading Linux, disk I/O, the bridge, Container
  Manager's `vm containers`. `srv_vm_dev.c`: the small PC's devices.
  `srv_vm_tiny.h`: the test guests of `vm tiny`. `srv_ct_ovl.h` (made by
  `tools/mk_ct_ovl.py`): Container Manager's settings for its Alpine VM
  and the agent on COM2. `srv_sha256.c`: SHA-256 in pieces.
- Intel VT-x (v5.7): `src/kernel/srv_vmx.c`, the same small PC: VMXON on
  the VM's core while it runs, a VMCS per VM (written on that core),
  extended page tables built by the same code as AMD's nested ones (with
  EPT's memory-type bits), the MSRs AMD's VMLOAD/VMSAVE switched go
  through the VMCS's MSR areas, CR0/CR4 bits VMX fixes are hidden behind
  read shadows, an NMI that arrives while the guest runs is handed to the
  kernel's own handler. `srv_vm.c` picks it when the processor has VT-x
  and no AMD-V; `vm_msr_other`, `vm_npt_map4k` and `vm_idle` are shared.
- The guest's memory is 2 MiB pieces of the high zone (`pmm_alloc_2m`),
  zeroed, mapped with 2 MiB nested pages. The server touches it only
  through `vm_gp` / `vm_copy`, which check every address against it.
- The VM's task starts on core 0 (memory, files, loading), moves to its
  core, turns SVM on there and runs the guest; disk requests move it to
  core 0 for the file and back, about 1 MiB of data a visit (the rest at
  the next turns of the VM's loop, so the guest keeps running). The disks
  offer at most 1 MiB a segment and 126 segments a request.
- A disk file in at most 64 runs of sectors (a disk VM Station made is
  one or a few) is read and written directly (`blk_direct`: the ATA
  driver, no flush after each write; the guest's FLUSH flushes, and so
  does the VM's stop). Meanwhile the file is pinned (`vfs_vm_disk` in
  `vfs.c`): nobody opens it for writing (deleting or renaming an open file
  is refused anyway), and the disk cache forgets what the VM writes. Other
  files go through the file system, which flushes every write (slow).
- `vm console` / `vm agent NAME POS` answer `pos=` (where to read on),
  `start=` (the VM's starts: the agent's channel begins again at each)
  and `lost=` when bytes after POS were overwritten (64 KiB are kept);
  the web admin then drops the line they were in. The agent sends at most
  32 KiB of output an answer.
- The bridge: two rings a VM; the network task (on the network's core)
  sends the VM's frames on by MAC address and gives it the frames for it
  (`vm_net_poll`, `vm_net_from_wire`, `vm_net_host_tx`, one lock).
- Anything the guest does that this PC cannot do stops the VM, never the
  server.
- Tests: `tools/test_vmstation.py` (the test guests; Alpine Linux with a
  disk and the network), `tools/test_containers.py` (Container Manager
  from the download to a container answering on its port). Both need QEMU
  with `-cpu EPYC`.
- Under Bochs, which emulates Intel VT-x (EPT, unrestricted guest, VPID)
  where QEMU's emulation cannot: `tools/bochs_drive.py SERVER-IMG OUT
  [COMMAND ...]` starts the server there without a window (4 cores, 2 GiB,
  an Intel model by default), signs in on the serial console and runs
  Terminal commands; `--script tools/bochs_vmtiny.txt` runs the test
  guests on Intel, and `--cpu ryzen --script tools/bochs_vmtiny_amd.txt`
  on Bochs's AMD-V. Bochs 2.7 gets some of them wrong (QEMU and the
  processors get them right, and QEMU's AMD-V test checks them all): it
  never ends the guest that spins with interrupts off, on either (at a VM
  entry it keeps the host's interrupt mask when the guest's IF is clear
  too); on AMD-V it refuses a CR0 value that leaves 64-bit mode before it
  looks at the CR0 intercept, and resets itself at a guest's triple fault
  before it looks at the SHUTDOWN intercept. The scripts leave those
  guests out. `tools/bochs_alpine.py SERVER-IMG OUT` boots Alpine Linux in
  a VM there, types a line into its shell and stops it: interrupts put
  into the guest, HLT, its MSRs, `vm stop` of a running guest.
  `--cpuinfo` prints what a model offers (its VMX or SVM capability MSRs,
  decoded). Bochs is slow: the server takes about half a minute to its
  sign-in prompt. There is no network (Bochs has no virtio-net).
