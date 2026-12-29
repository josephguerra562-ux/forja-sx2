// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

// (AI-assisted) Minimal defaults for optional instrumentation inherited from the PS5 port.

#include "pcsx2/OrbisEEHle.h"
#include "common/Pcsx2Defs.h"

#include <algorithm>
#include <atomic>
#include <cstdio>

bool OrbisFlag(const char*)
{
	return false;
}

void OrbisCpuSample(int)
{
}

void OrbisVUProfStart()
{
}

void OrbisEEVsyncClock()
{
}

// Preserve the upstream-safe behavior of PS5-only fast paths until the PS4
// build has a runtime configuration adapter for them.
std::atomic<int> g_orbis_hle_flush{0};
std::atomic<int> g_orbis_pfw{0};
std::atomic<int> g_orbis_gs_pfw{0};
std::atomic<int> g_orbis_hle_tid{0};
std::atomic<int> g_orbis_eret_fast{0};
std::atomic<int> g_orbis_vif1_fuse{0};
u64 g_orbis_vif1_fused = 0;

// 150 in the app: the PS5 port's EE counters (pcsx2/OrbisEEDiag.h), kept by the EE thread while /data/ForjaSX2/vm-eediag is there.
namespace OrbisEEDiag
{
	std::atomic<int> on{0};
	u64 syscalls[256] = {};
	u64 cpu_int[32] = {};
	u64 dmac_irq[16] = {};
	u64 intc_irq[16] = {};
	u64 exc_intc = 0, exc_dmac = 0;
	u64 ev_dma = 0;
	u64 iop_rapid = 0;
	u64 rcnt = 0;
	u64 vif1_codes[128] = {};
	u64 vif1_irq_codes = 0, mtvu_finish = 0, mtvu_signal = 0, mtvu_label = 0, mtvu_tbit = 0;
} // namespace OrbisEEDiag
OrbisTidCache g_orbis_tid{};
u64 g_orbis_hle_flushes = 0;
u64 g_orbis_tid_hits = 0;
u64 g_forja_tid_kernel = 0; // 243 in the app: GetThreadId calls the cache could not answer (to the kernel)

// 244 in the app, "Hilo sin el núcleo" (pcsx2/OrbisEEHle.h): a GetThreadId call the cache could have answered, back from the kernel on
// the same thread. Counts it, notes the kernel's cycles and v1, turns the cache off at the first difference and on (mode 2) after
// 65,536 the same. EE thread.
std::atomic<int> g_forja_tid_mode{0};
u64 g_forja_tid_kcycles_sum = 0, g_forja_tid_kcycles_n = 0;
void ForjaTidChecked(u64 id)
{
	OrbisTidCache& t = g_orbis_tid;
	g_orbis_tid_checks++;
	if (id != t.expected)
	{
		g_orbis_tid_mismatches++;
		if (!t.off && g_forja_tid_mode.load(std::memory_order_relaxed) != 0)
		{
			t.off = true;
			g_orbis_hle_tid.store(0, std::memory_order_relaxed);
			std::printf("[hilo] GetThreadId: the kernel gave %llx, the cache had %llx: the cache is off for the session\n",
				static_cast<unsigned long long>(id), static_cast<unsigned long long>(t.expected));
		}
		return;
	}
	g_forja_tid_kcycles_sum += static_cast<u32>(cpuRegs.cycle - t.pend_cycle);
	g_forja_tid_kcycles_n++;
	const u64 v1 = cpuRegs.GPR.n.v1.UD[0];
	if (!t.v1_seen)
	{
		t.v1_seen = true;
		t.v1_val = v1;
	}
	else if (v1 != t.v1_val)
		t.v1_same = false;
	if (!t.off && g_orbis_hle_tid.load(std::memory_order_relaxed) == 0 && g_forja_tid_mode.load(std::memory_order_relaxed) == 2 &&
		g_orbis_tid_checks >= 65536 && g_orbis_tid_mismatches == 0)
	{
		t.add_cycles = static_cast<u32>(std::min<u64>(g_forja_tid_kcycles_sum / std::max<u64>(g_forja_tid_kcycles_n, 1), 20000));
		g_orbis_hle_tid.store(1, std::memory_order_relaxed);
		std::printf("[hilo] GetThreadId: %llu checks the same as the kernel, the cache answers now (adds %u cycles, the kernel's average; "
					"v1 %s %llx)\n",
			static_cast<unsigned long long>(g_orbis_tid_checks), t.add_cycles, t.v1_same ? "always" : "varies, last",
			static_cast<unsigned long long>(t.v1_val));
	}
}
u64 g_orbis_tid_checks = 0;
u64 g_orbis_tid_mismatches = 0;
void ForjaTidReinicio() // 569 in the app: as ForjaSemaReinicio
{
	g_orbis_tid = {};
	g_orbis_hle_tid.store(0, std::memory_order_relaxed);
	g_forja_tid_kcycles_sum = g_forja_tid_kcycles_n = g_orbis_tid_checks = g_orbis_tid_mismatches = 0;
}
u64 g_orbis_eret_skips = 0;
u64 g_orbis_eret_block[4] = {};
