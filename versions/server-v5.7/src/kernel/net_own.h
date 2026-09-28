// SmolOS v5.6 Phase 4: the network's own core.
//
// With 2+ cores, a network card and no "net=0" in C:\system\cpu.cfg, the
// network's state (the card's rings, ARP, DHCP, DNS, UDP, TCP, sockets,
// mDNS) is touched only on core N = g_net_core (core 1): the net task and
// the mDNS task live there, and programs' socket system calls run there
// (isr.c). A network function that other kernel code calls starts with a
// gate: on another core it moves the calling task to N, calls itself
// again there, and moves the task back. The caller must not hold a
// spinlock or have interrupts off (net_gate_enter panics then).
//
// With one core (N = 0), before the scheduler starts, and in the other
// editions and the host tests, the gates do nothing: as v5.5.
#ifndef NET_OWN_H
#define NET_OWN_H

#if defined(SERVER_BUILD) && !defined(HOST_FUZZ) && !defined(HOST_TEST)
int  net_gate_enter(void);          // -1: run here; else the core to go back to
void net_gate_leave(int back);
void net_owned_check(const char *fn);   // counts (and logs once) network code off its core
#define NET_GATE(T, call) do { int _nb = net_gate_enter(); \
        if (_nb >= 0) { T _nr = (call); net_gate_leave(_nb); return _nr; } } while (0)
#define NET_GATE_V(call)  do { int _nb = net_gate_enter(); \
        if (_nb >= 0) { (call); net_gate_leave(_nb); return; } } while (0)
#define NET_OWNED()       net_owned_check(__func__)
#else
#define NET_GATE(T, call) do { } while (0)
#define NET_GATE_V(call)  do { } while (0)
#define NET_OWNED()       do { } while (0)
#endif

#endif
