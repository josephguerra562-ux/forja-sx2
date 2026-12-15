// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#pragma once

// 241 in the app, "Semáforos sin el núcleo" ([Forja] EESemaforos; ps4/vm/main.cpp sets g_forja_sema_mode; vm-ee-semaforos-nucleo turns
// it off). The 240's kernel meter: in Shadow of the Colossus' heavy view the game calls WaitSema (EE syscall 0x44) and SignalSema (0x42)
// 22,000-47,000 times a second each, in pairs (a lock made of a semaphore), and every call makes the whole trip through the PS2 kernel:
// the exception entry, the kernel's syscall dispatch, the function, the context restore and the ERET. Like the GetThreadId cache
// (OrbisEEHle.h), the calls whose outcome is plain are answered here instead:
// - WaitSema on a semaphore whose count is above 0: the count goes down by one and the call returns the semaphore's id;
// - SignalSema on a semaphore with no thread waiting and its count under its maximum: the count goes up by one, the id comes back.
// Anything else (a thread would wait or wake) goes to the kernel as before.
//
// Where the kernel keeps each semaphore's count is learned, not assumed: the first calls go to the kernel with a copy of the kernel's
// memory (the first 512 KiB of RAM) taken before and compared after its ERET; the one word that went down by one (WaitSema) or up by
// one (SignalSema) in two such calls on the same id is that semaphore's count. The words after it are read as the internal layout
// people have described (max_count right after count, wait_threads 16 bytes after it); a wrong guess there only means the check below
// fails and the shortcut turns itself off.
//
// After an interrupt, the next of these calls always goes to the kernel ("dirty"): an interrupt handler may have made a thread ready,
// and the kernel's own call is where it would switch to it.
//
// Mode 1 only checks: each call it could answer goes to the kernel anyway and, at the ERET, the kernel's answer (v0, the count, the
// same thread back at the next instruction with the same stack) is compared with what this would have done. Mode 2 checks first and
// answers by itself after 65,536 clean checks of that call, still checking 1 in 1024; the first difference turns that call's shortcut
// off for the session. The guest cycles the kernel took on the checked calls are measured and the same average is added when this
// answers, so the game's timing stays as it was. The checks also note which of the game's other registers the kernel changed
// (the shortcut leaves them as they were; the calls' ABI lets the kernel change the caller-saved ones). Needs proper testing.
//
// 243 in the app: on for every game from the factory (mode 2; the 241 and the 242 in Shadow of the Colossus: not one difference, and
// the EE's own work per refresh 16.46 -> 14.75 ms). Mode 3, "Semáforos tras interrupción" (Shadow's profile): the calls right after an
// interrupt (~1,100 a second there) go the same way, checked first with a verdict of their own: 65,536 the same as the kernel and they
// are answered too (1 in 1024 still checked); a difference (the kernel switching threads in such a call, say) turns off only them.
// vm-ee-semaforos-interrupcion-no leaves mode 3 at 2.

#include "R5900.h"
#include "OrbisEEHle.h"
#include <atomic>

extern std::atomic<int> g_forja_sema_mode; // 0 off, 1 check only, 2 check then answer, 3 the same and also right after an interrupt
// [0] WaitSema, [1] SignalSema
extern u64 g_forja_sema_used[2], g_forja_sema_checked[2], g_forja_sema_bad[2];
extern u64 g_forja_sema_kcycles_sum[2], g_forja_sema_kcycles_n[2]; // guest cycles of the kernel's way, checked calls
extern u64 g_forja_sema_kticks_sum[2], g_forja_sema_kticks_n[2]; // host rdtsc ticks of the kernel's way (1 in 8 checked calls)
extern u64 g_forja_sema_not_plain[2], g_forja_sema_dirty_calls, g_forja_sema_unknown_calls, g_forja_sema_learn_shots;
extern u64 g_forja_sema_regs_differ, g_forja_sema_regs_mask;
extern u32 g_forja_sema_learned_ids;
extern u64 g_forja_sema_irq_used, g_forja_sema_irq_checked, g_forja_sema_irq_bad; // 243 in the app: right after an interrupt

struct alignas(64) ForjaSemaState
{
	bool dirty = true; // an interrupt since the last of these calls that went through the kernel
	bool off[2] = {false, false};
	bool armed[2] = {false, false};
	u32 pick = 0;
	u32 add_cycles[2] = {0, 0}; // what the kernel took on average (set when armed)
	// 242 in the app: v1 as the kernel leaves it (the 241's checks: the only one of the game's registers it changed). Taken on the
	// checks; when it was the same on all of them, the shortcut leaves the same value there.
	u64 v1_val[2] = {0, 0};
	bool v1_seen[2] = {false, false};
	bool v1_same[2] = {true, true};
	// 243 in the app, mode 3: the calls right after an interrupt, with their own verdict and the kernel's cycles on them.
	bool irq_off = false;
	bool irq_armed = false;
	bool pend_irq = false; // the check in flight is one of those
	u32 irq_pick = 0;
	u32 irq_add_cycles[2] = {0, 0};
	u64 irq_kcycles_sum[2] = {0, 0};
	u64 irq_kcycles_n[2] = {0, 0};
	// 246 in the app: checks the kernel ended in another thread (no verdict), this session; past 8 they count as a difference.
	u32 other_thread[2] = {0, 0};
	// The call in flight through the kernel: 0 none, 1 check, 2 learn, 3 only clears dirty.
	int pend = 0;
	int pend_k = 0;
	u32 pend_id = 0;
	u32 pend_addr = 0; // offset of the count in eeMem->Main
	s32 pend_count = 0; // the count expected after
	u64 pend_seq = 0; // g_orbis_tid.seq before the SYSCALL's exception
	u32 pend_cycle = 0;
	u64 pend_tsc = 0;
	u32 addr[256] = {}; // learned offset of each id's count (0: not yet)
};
extern ForjaSemaState g_forja_sema;

bool ForjaSemaSyscallSlow(u32 call); // R5900OpcodeImpl.cpp
void ForjaSemaEretSlow(); // R5900OpcodeImpl.cpp

// SYSCALL 0x42/0x44 with v1 positive, before the exception: true when answered here (the caller returns without raising it).
static __fi bool ForjaSemaSyscall(u32 call)
{
	if (g_forja_sema_mode.load(std::memory_order_relaxed) == 0)
		return false;
	return ForjaSemaSyscallSlow(call);
}

// Every exception entry (cpuException): an interrupt makes the next of these calls go through the kernel.
static __fi void ForjaSemaException(u32 code)
{
	if ((code & 0x7C) == 0)
		g_forja_sema.dirty = true;
}

// ERET, after the new pc is set and before OrbisTidEret (which moves g_orbis_tid.seq on).
static __fi void ForjaSemaEret()
{
	if (g_forja_sema.pend != 0) [[unlikely]]
		ForjaSemaEretSlow();
}
