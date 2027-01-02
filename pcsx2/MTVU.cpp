// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#include "Common.h"
#if defined(PCSX2_PS4)
#include "ForjaVifThread.h" // 195 in the app, "VIF en su hilo"
#include "ForjaSinEE.h" // 344 in the app, "Cadena sin el EE"
#include "ForjaParejo.h"
#include "ForjaVU1Mano.h" // 235 in the app, "VU1 a mano"
#include "ForjaVU1Mano2120.h" // 347 in the app, "VU1 a mano (Bully)"
#include "ForjaVU1ManoShadow.h" // 362 in the app, "VU1 a mano (Shadow)"
#endif
#include "Gif_Unit.h"
#include "MTVU.h"
#include "OrbisCopy.h" // vk-285-98
#include "OrbisEEDiag.h" // vk-285-100
#include "VMManager.h"
#include "Vif_Dynarec.h"
#include "OrbisEEProf.h"
#include "common/HostSys.h" // 250 in the app: GetCPUTicks
#include "ps4/core/WorkerProfilePS4.h"

#include <thread>
#if defined(PCSX2_PS4_VM_BOOT)
#include "ps4/core/ThreadCPUMetricsPS4.h"
#include "ps4/core/ThreadAffinityPS4.h"
#endif
#if defined(PCSX2_PS4)
// ps4/vm/PlatformVM.cpp: a "STAGE:" line with the PS4's free flexible memory.
extern "C" void orbis_stage(const char* stage) __attribute__((weak));
#endif

VU_Thread vu1Thread;
unsigned long long g_orbis_vu_idle_ticks, g_orbis_ee_waitvu_ticks, g_orbis_ee_vuring_ticks; // eerec-281
void OrbisCpuSample(int slot); // eerec-285 (GSRenderer.cpp)
void OrbisVUProfStart(); // vk-285-29 (orbis_eeprof.cpp)
std::atomic<int> g_orbis_vu_waiting{0}; // vk-285-29: the VU1 profiler skips the ring waits
// vk-285-74: VU1 cycles and program runs the MTVU thread executed (the [load] line prints them per
// second, so VU busy ms over VU1 cycles says how fast the recompiled code runs), and the vudump
// request the GS thread raises when /data/PCSX2/flags/vudump appears (served here, between
// programs, where the recompiler's lists can't change under it; x86/microVU.cpp).
std::atomic<u64> g_orbis_vu1_cycles{0}, g_orbis_vu1_runs{0};
// 152 in the app, "Ahorro del VU1" ([Forja] VU1Ahorro, set at the game's start by ps4/vm/main.cpp): the microVU runs of the PS5 port
// (microVU_Execute.inl) and, in ExecuteRingBuffer, a microcode upload with the bytes already there leaves the translated programs alone. The
// uploads and the ones kept (VU thread), for the heartbeat.
std::atomic<bool> g_forja_vu1_ahorro{false};
// 153 in the app, "Banderas muertas del VU1" ([Forja] VU1BanderasMuertas): microVU_Flags.inl reads it when it compiles VU1 code.
std::atomic<int> g_forja_vu1_dead_flags{0};
// 157 in the app, "Registros entre bloques" ([Forja] VU1RegistrosEntreBloques): microVU_Branch.inl reads it when it compiles VU1 code;
// the blocks compiled for a handed-on map and the branches that handed registers on (both counted at compile time).
std::atomic<bool> g_forja_vu1_keep_regs{false};
std::atomic<u64> g_forja_vu1_kept_blocks{0}, g_forja_vu1_kept_links{0};
// 158 in the app, "Tres operandos" ([Forja] VU1TresOperandos, microVU_Upper.inl) and "Memoria del VU1 en un registro"
// ([Forja] VU1MemoriaEnRegistro, microVU_Misc.inl): read when VU1 code is compiled; the copies left out, and the VU memory addresses
// that loaded the base into a GPR or reused it (all counted at compile time).
std::atomic<bool> g_forja_vu1_three_op{false}, g_forja_vu1_mem_reg{false};
// 159 in the app, "Banderas justas" ([Forja] VU1BanderasJustas, microVU_Flags.inl and microVU_Analyze.inl): read when VU1 code is
// compiled; the MAC flag calculations left out (counted at compile time).
std::atomic<bool> g_forja_vu1_mac_just{false};
std::atomic<u64> g_forja_vu1_mac_left_out{0};
// 160 in the app, "Banderas muertas seguras" (microVU_Flags.inl, microVU_Misc.inl): the VU1 programs that keep a flag exact at their
// jumps because their microcode reads it right after one, and the readers found at compile time that the scan hadn't seen.
std::atomic<u64> g_forja_vu1_flag_risk_progs{0}, g_forja_vu1_flag_missed{0};
// 161 in the app: the dead flags a program's start showed read (the previous program's flag): kept at every jump from then on.
std::atomic<int> g_forja_vu1_dead_flags_learned{0};
// 283 in the app, "Estado en una sola copia" (microVU_Branch.inl, normJumpCompile): with "Banderas muertas", a JR/JALR hands the next
// block one state instead of one per status instance; the jumps compiled that way (counted at compile time). Set by ps4/vm/main.cpp.
std::atomic<bool> g_forja_vu1_status_one_copy{false};
std::atomic<u64> g_forja_vu1_status_one_copy_jumps{0};
// 284 in the app: the same at the other branch ends (microVU_Flags.inl, mVUsetupFlags), counted at compile time.
std::atomic<u64> g_forja_vu1_status_one_copy_branches{0};
// 286 in the app, "MAC en una sola copia" (microVU_Flags.inl mVUsetupFlags, microVU_Branch.inl normJumpCompile): the MAC flag's
// instance index (xM) a branch hands on, always 0; the branch ends that moved one (counted at compile time). Set by ps4/vm/main.cpp.
std::atomic<bool> g_forja_vu1_mac_one_copy{false};
std::atomic<u64> g_forja_vu1_mac_one_copy_moves{0};
// 161 in the app, "Ciclos en una sola cuenta" ([Forja] VU1CuentaCiclos, microVU_Compile.inl): read when VU1 code is compiled.
std::atomic<bool> g_forja_vu1_one_count{false};
// 162 in the app, "MAC justa en los saltos" ([Forja] VU1MacEnSaltos, microVU_Flags.inl): read when VU1 code is compiled.
std::atomic<bool> g_forja_vu1_mac_jump{false};
// 163 in the app, "MAC al final" ([Forja] VU1MacAlFinal, microVU_Upper.inl, microVU_Flags.inl, microVU_Branch.inl): read when VU1
// code is compiled.
std::atomic<bool> g_forja_vu1_mac_end{false};
std::atomic<u64> g_forja_vu1_three_op_copies{0}, g_forja_vu1_mem_reg_loads{0}, g_forja_vu1_mem_reg_reuses{0};
u64 g_forja_mpg_total = 0, g_forja_mpg_same = 0;

#if defined(PCSX2_PS4_VM_BOOT)
extern void ProbeLog(const char* format, ...);
// Forja SX2 (compilation 35): the VU1's programs by the time they take, for a game's heaviest scenes. In God of War II's
// biggest fights the VU1 is the limit (2026-10-16: ~66 % of its thread in the game's own microcode), and a game's effects are
// VU1 programs of their own: this tells which start addresses (MSCAL) cost the most, the first step towards leaving out a
// costly effect per game, as Sony's emulator does for God of War. Every ~5 s the boot log gets "VU1 programs:" with the 8
// costliest, their share of the VU1's run time, their runs and their VU cycles a second. Only this thread writes the table.
namespace
{
	struct ForjaVU1Program
	{
		u64 ticks = 0, cycles = 0;
		u32 runs = 0;
	};
	ForjaVU1Program s_forja_vu1_programs[2048]; // by start address / 8
	u32 s_forja_vu1_ligero_pick = 0x2545f491u; // 379 in the app
	u64 s_forja_upk_pasos = 0, s_forja_upk_slow = 0; // 379 in the app: the lists' steps, and their UNPACKs that went the usual way
	u32 s_forja_upk_checked = 0, s_forja_upk_wrong = 0, s_forja_upk_tramos = 0; // 395 in the app: the quick ones looked for the old way too
	u64 s_forja_vu1_programs_since = 0;
} // namespace

// Forja SX2 (compilation 44): the VU1 filter, an effects lab for any game (L3+R3 > Extras, main.cpp). A program the player
// leaves out (by its start address / 8, one bit each) doesn't run: what it would have drawn isn't drawn, and its VU1 time is
// saved. The last ~5 s's eight costliest programs (start / 8 << 16 | share in permille) are what the menu offers.
std::atomic<u32> g_forja_vu1_skip[64];
std::atomic<u32> g_forja_vu1_top[8];
std::atomic<u32> g_forja_vu1_top_count{0};
std::atomic<u32> g_forja_vu1_skipped_runs{0};

namespace
{

	void ForjaVU1ProgramsLog(u64 now)
	{
		if (s_forja_vu1_programs_since == 0)
		{
			s_forja_vu1_programs_since = now;
			return;
		}
		if (now - s_forja_vu1_programs_since < 5ull * 1600000000ull) // the PS4's TSC runs at ~1.6 GHz
			return;
		const double seconds = static_cast<double>(now - s_forja_vu1_programs_since) / 1600000000.0;
		s_forja_vu1_programs_since = now;
		if (static u32 s_ligero_logs = 0; g_forja_vu1_ligero.load(std::memory_order_relaxed) || g_forja_quick_wrong || s_forja_upk_wrong) // 379 in the app
			if ((s_ligero_logs++ & 3) == 0)
				printf("[vu1ligero] %s | pasos %llu, UNPACK por el camino de siempre %llu, comprobados %u, malos %u | paquetes medidos de una vez, "
					   "comprobados %u, malos %u\n",
					g_forja_vu1_ligero.load(std::memory_order_relaxed) ? "usando" : "APAGADO por una diferencia",
					static_cast<unsigned long long>(s_forja_upk_pasos), static_cast<unsigned long long>(s_forja_upk_slow), s_forja_upk_checked,
					s_forja_upk_wrong, g_forja_quick_checked, g_forja_quick_wrong);
		u64 total = 0;
		for (const ForjaVU1Program& program : s_forja_vu1_programs)
			total += program.ticks;
		if (total == 0)
			return;
		// The 24 costliest (396 in the app; the menu keeps 8), highest first (insertion into a short sorted list).
		constexpr unsigned kTop = 24;
		unsigned top[kTop] = {};
		unsigned found = 0;
		for (unsigned i = 0; i < 2048; i++)
		{
			const u64 ticks = s_forja_vu1_programs[i].ticks;
			if (ticks == 0 || (found == kTop && ticks <= s_forja_vu1_programs[top[kTop - 1]].ticks))
				continue;
			unsigned at = found < kTop ? found : kTop - 1;
			while (at > 0 && s_forja_vu1_programs[top[at - 1]].ticks < ticks)
			{
				top[at] = top[at - 1];
				at--;
			}
			top[at] = i;
			if (found < kTop)
				found++;
		}
		char line[1280];
		int len = std::snprintf(line, sizeof(line), "VU1 programs: run_time_pct=%.1f top24(start=share/runs_per_s/kcycles_per_s):",
			static_cast<double>(total) * 100.0 / (seconds * 1600000000.0));
		for (unsigned k = 0; k < found && len > 0 && len < static_cast<int>(sizeof(line)); k++)
		{
			const ForjaVU1Program& program = s_forja_vu1_programs[top[k]];
			len += std::snprintf(line + len, sizeof(line) - len, " %04x=%.1f%%/%.0f/%.0f", top[k] * 8,
				static_cast<double>(program.ticks) * 100.0 / static_cast<double>(total), program.runs / seconds,
				static_cast<double>(program.cycles) / seconds / 1000.0);
		}
		ProbeLog("%s\n", line);
		found = std::min(found, 8u);
		for (unsigned k = 0; k < found; k++)
		{
			const u32 permille = static_cast<u32>(s_forja_vu1_programs[top[k]].ticks * 1000 / total);
			g_forja_vu1_top[k].store((top[k] << 16) | std::min(permille, 1000u), std::memory_order_relaxed);
		}
		g_forja_vu1_top_count.store(found, std::memory_order_release);
		if (const u32 skipped = g_forja_vu1_skipped_runs.exchange(0, std::memory_order_relaxed))
			ProbeLog("VU1 filter: %.0f runs a second left out\n", skipped / seconds);
		for (ForjaVU1Program& program : s_forja_vu1_programs)
			program = ForjaVU1Program();
	}
} // namespace
#endif
std::atomic<int> g_orbis_vu1_dump_request{0};
void OrbisVU1Dump();
#if defined(PCSX2_PS4_VM_BOOT)
// 478 in the app, the lab's (vm-vu1-corridas; main.cpp raises g_orbis_vu1_dump_request to 2): 256 whole VU1 runs' inputs, one in ~2,048 at
// random, to logs/vu1corridas-<n>.bin (8 a launch): what a program written by hand is compared with on the PC, instead of invented vertices.
// The file: "VU1RUNS1", u32 runs, u32 sizeof(VURegs), and for each run u32 start (bytes), TOP, ITOP, 0, the VURegs, the micro memory and
// the data memory (16 KB each). They hold the game's microcode: they stay on the PC.
static void ForjaVU1RecordRun(u32 start, u32 top, u32 itop)
{
	constexpr u32 kRuns = 256, kFiles = 8;
	constexpr size_t kOne = 16 + sizeof(VURegs) + 0x8000;
	static u8* s_buf = nullptr;
	static u32 s_n = 0, s_files = 0, s_pick = 0x6b43a9b5u;
	if (!s_buf)
	{
		if (s_files >= kFiles || !(s_buf = static_cast<u8*>(std::malloc(16 + kRuns * kOne))))
		{
			g_orbis_vu1_dump_request.store(0, std::memory_order_relaxed);
			return;
		}
		s_n = 0;
	}
	s_pick = s_pick * 1664525u + 1013904223u;
	if ((s_pick >> 21) != 0)
		return;
	u8* p = s_buf + 16 + s_n * kOne;
	const u32 head[4] = {start, top, itop, 0};
	std::memcpy(p, head, 16);
	std::memcpy(p + 16, static_cast<const void*>(&VU1), sizeof(VURegs));
	std::memcpy(p + 16 + sizeof(VURegs), VU1.Micro, 0x4000);
	std::memcpy(p + 16 + sizeof(VURegs) + 0x4000, VU1.Mem, 0x4000);
	if (++s_n < kRuns)
		return;
	const u32 all[2] = {kRuns, static_cast<u32>(sizeof(VURegs))};
	std::memcpy(s_buf, "VU1RUNS1", 8);
	std::memcpy(s_buf + 8, all, 8);
	g_orbis_vu1_dump_request.store(0, std::memory_order_relaxed);
	std::thread([buf = s_buf, n = s_files]() {
		char path[96];
		std::snprintf(path, sizeof(path), "/data/ForjaSX2/logs/vu1corridas-%u.bin", n);
		FILE* f = std::fopen(path, "wb");
		const size_t size = 16 + kRuns * kOne, written = f ? std::fwrite(buf, 1, size, f) : 0;
		if (f)
			std::fclose(f);
		printf("[vudump] %u runs' inputs -> %s: %s\n", kRuns, path, written == size ? "written" : "write failed");
		fflush(stdout);
		std::free(buf);
	}).detach();
	s_buf = nullptr;
	s_files++;
}
#endif
// vk-285-75: the emulated VU1 speed in percent, for Instant VU1 off (ExecuteVU): the busy time the EE
// sees is the recent programs' average cycles divided by this. Set by main-boot.cpp from the settings
// key EmuCore/Speedhacks/OrbisVU1Speed (gs.ini or a game's settings file; 25..800, default 100).
// Needs proper testing.
std::atomic<u32> g_orbis_vu1_speed{100};
// vk-285-77: how long VU1 programs run. Per second (GSRenderer.cpp prints "[vuruns]" and resets them):
// runs by length in VU1 cycles (<1k, <4k, <16k, <64k, <256k, <1M, <2.9M, and the rest, which is the
// 3M-cycle budget of one Execute: a program that didn't reach its E-bit), the longest run, and the start
// PC (bytes; 0xffff = continued, MSCNT) and VIF1 TOP of the last run of 1M cycles or more.
std::atomic<u32> g_orbis_vu1_run_hist[8];
std::atomic<u32> g_orbis_vu1_run_max{0}, g_orbis_vu1_long_pc{0}, g_orbis_vu1_long_top{0}, g_orbis_vu1_long_tpc{0};

// vk-285-80: the last 24 ring commands the MTVU thread ran (what reached VU1 memory before a program),
// and Shadow of the Colossus's lighting program (MSCAL 0xb0) checked at its start: it reads NLOOP at TOP
// (after copying qword 0 to 0x1a6) and counts down by 2, so an odd value can never end. Counts per second
// (GSRenderer.cpp prints them on the [vuruns] line) and the first 10 odd starts of a launch, each with the
// history. Needs proper testing.
std::atomic<u32> g_orbis_vu1_b0_runs{0}, g_orbis_vu1_b0_odd{0};

// vk-285-84: the EE thread's share of handing work to the VU thread (vk-285-83's SotC profile: about half
// of the EE thread at ~26,000 VU1 programs a frame). Set by main-boot.cpp from the settings keys
// EmuCore/Speedhacks/OrbisMTVUSpin and OrbisMTVUBatch (gs.ini or a game's settings file, live).
// - spin: the VU thread spins up to ~50 us for new work before it sleeps, so the EE's kick is rarely a
//   semaphore post (a system call; ~7% of the EE thread in that profile). Default on.
// - batch: inside a VIF1 transfer the kicks wait for its end (VU_Thread::BeginKickBatch). Default off.
// Needs proper testing.
std::atomic<int> g_orbis_mtvu_spin{1};
std::atomic<int> g_orbis_mtvu_batch{0};
// vk-285-90: the ring's length in KB (EmuCore/Speedhacks/OrbisMTVURingKB, live, taken at the next wrap):
// 16384 (the whole 16 MB buffer, as before) by default. A shorter lap keeps the lines the EE thread writes
// in the caches (a 16 MB lap comes back to lines long gone to memory). 256..16384. Needs proper testing.
std::atomic<u32> g_orbis_mtvu_ring_kb{16384};
extern std::atomic<bool> g_forja_vif_adelanto; // Vif1_Dma.cpp (170 in the app)
// 175 in the app, "VIF sin copia" ([Forja] VifSinCopia, set at the game's start by ps4/vm/main.cpp; the EE side in Vif_Unpack.cpp).
// What the EE spends on the VIF is mostly moving the data: each UNPACK's bytes read from the game's RAM and written into this ring
// (the 167-170 showed the bookkeeping isn't the cost). The VU thread can read them from the game's RAM itself, if the game hasn't
// written them again by then. A check (MTVU_VIF_UNPACK_CHECK) sends the copy and the address: the VU thread compares the copy with the
// RAM right when it would read it, and unpacks the copy.
// 176 in the app: the 175 found, at its 119th check, an 80-byte packet the game had already written again (per-frame data), and
// turned itself off. Now it learns per 4 KB page of the game's RAM: a page's packets go as checks until the page has 256 the same,
// then as their address (1 in 32 still a check); a page that ever gives a different one is per-frame data for good (always the copy).
// Mode: 0 off, 1 learns only (checks, never the address: vm-vif-sincopia-comprobar), 2 learns and uses. If pages that were already
// used give 8 different ones (a check sampled in mode 2 that failed), mode 1 for the rest of the session.
std::atomic<int> g_forja_vif_nocopy_mode{0};
std::atomic<bool> g_forja_vif_nocopy_check_only{false};
std::atomic<u64> g_forja_vif_nocopy_checked{0}, g_forja_vif_nocopy_wrong{0}, g_forja_vif_nocopy_ptr{0}, g_forja_vif_nocopy_late{0};
u32 g_forja_vif_nocopy_first_wrong[2] = {}; // the unpack's bytes, the first byte that differed
std::atomic<u16> g_forja_vif_page_good[Ps2MemSize::MainRam >> 12] = {};
std::atomic<u8> g_forja_vif_page_dynamic[Ps2MemSize::MainRam >> 12] = {};

static void ForjaVifNoCopyChecked(const u8* copy, const u8* live, u32 bytes, bool sampled)
{
	const uptr base = reinterpret_cast<uptr>(eeMem->Main);
	const u32 p0 = static_cast<u32>((reinterpret_cast<uptr>(live) - base) >> 12);
	const u32 p1 = static_cast<u32>((reinterpret_cast<uptr>(live) + bytes + 3 - base) >> 12);
	if (std::memcmp(copy, live, bytes) == 0)
	{
		g_forja_vif_nocopy_checked.store(g_forja_vif_nocopy_checked.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
		for (u32 p = p0; p <= p1 && p < (Ps2MemSize::MainRam >> 12); p++)
		{
			const u16 g = g_forja_vif_page_good[p].load(std::memory_order_relaxed);
			if (g != 0xFFFF)
				g_forja_vif_page_good[p].store(static_cast<u16>(g + 1), std::memory_order_relaxed);
		}
		return;
	}
	if (g_forja_vif_nocopy_wrong.load(std::memory_order_relaxed) == 0)
	{
		u32 at = 0;
		while (at < bytes && copy[at] == live[at])
			at++;
		g_forja_vif_nocopy_first_wrong[0] = bytes;
		g_forja_vif_nocopy_first_wrong[1] = at;
	}
	for (u32 p = p0; p <= p1 && p < (Ps2MemSize::MainRam >> 12); p++)
		g_forja_vif_page_dynamic[p].store(1, std::memory_order_relaxed);
	g_forja_vif_nocopy_wrong.fetch_add(1, std::memory_order_release);
	if (sampled && g_forja_vif_nocopy_late.fetch_add(1, std::memory_order_relaxed) + 1 >= 8)
		g_forja_vif_nocopy_mode.store(1, std::memory_order_relaxed); // used pages going wrong: learn only from here
}
// 169 in the app: nothing ever set it (no EmuCore/Speedhacks/OrbisMTVURingKB is read): the lap was always the whole 16 MB, 8 times the
// 2 MB L2 the EE, VU1 and GS cores share (nucleos.txt: 1, 2, 3), so every line the EE writes into the ring and the VU thread reads back
// goes out to memory and returns (~120-250 MB/s in God of War II). ps4/vm/main.cpp now sets it from [Forja] VU1ColaKB.
extern std::atomic<u64> g_orbis_ee_evtests; // R5900.cpp
extern std::atomic<u64> g_orbis_ee_vif1ints; // Vif1_Dma.cpp
// Cumulative counts: event tests, VIF1 DMA interrupts, MTVU packets through the GIF fast path and through
// Execute, VIF1 unpacks handed to the VU thread, VU-thread kicks (locked adds on its semaphore), and
// (vk-285-93) ring wraps and the wraps that waited for the VU thread to leave the lap's first packet.
// vk-285-99: the VIF1 DMA tags read per ID (Vif1_Dma.cpp), for the [eestat] line.
extern u64 g_orbis_vif1_tag_ids[8];
void OrbisEETagStats(u64 out[8])
{
	for (int i = 0; i < 8; i++)
		out[i] = g_orbis_vif1_tag_ids[i];
}
void OrbisEEStats(u64 out[8])
{
	out[0] = g_orbis_ee_evtests.load(std::memory_order_relaxed);
	out[1] = g_orbis_ee_vif1ints.load(std::memory_order_relaxed);
	out[2] = gifUnit.orbis_mtvu_fast;
	out[3] = gifUnit.orbis_mtvu_slow;
	out[4] = vu1Thread.OrbisUnpacks(); // on the EE thread's line of VU_Thread
	out[5] = vu1Thread.OrbisKicks();
	out[6] = vu1Thread.OrbisWraps();
	out[7] = vu1Thread.OrbisLapWaits();
}
static s32 OrbisRingLimitWords(s32 buffer_words)
{
	u32 kb = g_orbis_mtvu_ring_kb.load(std::memory_order_relaxed);
	kb = std::clamp<u32>(kb, 256u, 16384u);
	return std::min<s32>(buffer_words, static_cast<s32>(kb * 256u)); // KB -> u32s
}
namespace
{
	struct OrbisMtvuHist
	{
		u8 type;
		u32 a, b, c, d;
	};
	OrbisMtvuHist s_orbis_hist[24];
	u32 s_orbis_hist_pos = 0;
	__fi void OrbisHist(u8 type, u32 a, u32 b, u32 c, u32 d)
	{
		s_orbis_hist[s_orbis_hist_pos % 24] = {type, a, b, c, d};
		s_orbis_hist_pos++;
	}
	// The history, oldest first, on the current line (the caller ends it).
	void OrbisPrintHist()
	{
		for (u32 i = 0; i < 24; i++)
		{
			const OrbisMtvuHist& h = s_orbis_hist[(s_orbis_hist_pos + i) % 24];
			switch (h.type)
			{
				case 1: printf(" [EXEC pc %04x top %03x at %u]", h.a, h.b, h.c); break;
				case 2: printf(" [UNPACK to %03x cmd %02x num %u size %u]", h.a, h.b, h.c, h.d); break;
				case 3: printf(" [DATA to %03x %u B]", h.a, h.b); break;
				case 4: printf(" [MICRO to %04x %u B]", h.a, h.b); break;
				case 5: printf(" [REGS]"); break;
				case 6: printf(" [WRAP at %u, lap %u]", h.a, h.b); break;
				default: break;
			}
		}
	}
} // namespace

#define MTVU_ALWAYS_KICK 0
#define MTVU_SYNC_MODE 0

// Rounds up a size in bytes for size in u32's
static __fi u32 size_u32(u32 x) { return (x + 3) >> 2; }

enum MTVU_EVENT
{
	MTVU_VU_EXECUTE,     // Execute VU program
	MTVU_VU_WRITE_MICRO, // Write to VU micro-mem
	MTVU_VU_WRITE_DATA,  // Write to VU data-mem
	MTVU_VU_WRITE_VIREGS,// Write to VU registers
	MTVU_VU_WRITE_VFREGS,// Write to VU registers
	MTVU_VIF_WRITE_COL,  // Write to Vif col reg
	MTVU_VIF_WRITE_ROW,  // Write to Vif row reg
	MTVU_VIF_UNPACK,     // Execute Vif Unpack
	MTVU_NULL_PACKET,    // Go back to beginning of buffer
	MTVU_RESET,
	MTVU_VIF1_TRAMO,     // 167 in the app, "VIF en tramos": a run of VIF1 codes (Vif_Dma.h)
	MTVU_VIF_UNPACK_CHECK, // 175 in the app, "VIF sin copia": an unpack's copy and the address it came from (compared)
	MTVU_VIF_UNPACK_PTR,   // 175 in the app: an unpack read from the game's RAM
	MTVU_FORJA_CADENA,     // 249 in the app, "Cadena en bruto": a VIF1 DMA chain starts (its registers and the VIF1's, checked here)
	MTVU_FORJA_CADENA_FIN, // 249 in the app: that chain ended (what the EE has then)
	MTVU_FORJA_UPK_COPIA,  // 254 in the app, "UNPACK desde la copia": the chain's next UNPACKs, from its copy (255: two words, the second how many)
	MTVU_FORJA_MPG_COPIA,  // 257 in the app, "MPG desde la copia": the chain's next MPG piece (address, bytes), from its copy
	MTVU_FORJA_DIRECT_COPIA, // 259 in the app, "DIRECT desde la copia": the chain's next DIRECT (its words; top bit: send it to the GS)
	MTVU_FORJA_SUELTA, // 344 in the app, "Cadena sin el EE": a chain's end (its buffer and number, when the EE got there)
	MTVU_FORJA_TRAMO // 344 in the app: a run of the chain's steps (buffer, first, how many, CYCLE, MASK, FBRST)
};

// Calls the vif unpack functions from the MTVU thread
static void MTVU_Unpack(void* data, VIFregisters& vifRegs)
{
	PS4_WORKER_SCOPE(VUUnpack);
	u16 wl = vifRegs.cycle.wl > 0 ? vifRegs.cycle.wl : 256;
	bool isFill = vifRegs.cycle.cl < wl;
	if (newVifDynaRec)
		dVifUnpack<1>((u8*)data, isFill);
	else
		_nVifUnpack(1, (u8*)data, vifRegs.mode, isFill);
}

// 167 in the app, "VIF en tramos": the VU thread reads a run with the same steps the EE took (ForjaTramoCode), from the registers the run
// started with; each UNPACK gets the state the normal path would have copied for it (VifUnpack) and unpacks as MTVU_VIF_UNPACK does.
// STROW/STCOL go to its own MaskRow/MaskCol, in their place among the UNPACKs, as WriteRow/WriteCol did.
static void ForjaVif1TramoRun(const u32* d, u32 words, ForjaTramoState s, u32 packet, vifStruct& vif, VIFregisters& vifRegs)
{
	for (u32 k = 0; k < words;)
	{
		ForjaTramoUnpack up;
		const u32 n = ForjaTramoCode(d, k, packet - k, s, &up, &vif.MaskRow, &vif.MaskCol);
		if (n == 0)
			break; // can't be: the EE took the same steps
		if (up.size)
		{
			vif.tag.addr = up.addr;
			vif.tag.size = up.size;
			vif.tag.cmd = up.cmd;
			vif.cmd = static_cast<int>(up.cmd);
			vif.pass = 1;
			vif.cl = 0;
			vif.usn = static_cast<u8>(up.usn);
			vif.start_aligned = static_cast<u8>(up.start_aligned);
			*reinterpret_cast<u32*>(&vifRegs.cycle) = s.cycle;
			vifRegs.mode = s.mode;
			vifRegs.mask = s.mask;
			vifRegs.num = up.num;
			MTVU_Unpack(const_cast<u32*>(&d[k + 1]), vifRegs);
		}
		k += n;
	}
	*reinterpret_cast<u32*>(&vifRegs.cycle) = s.cycle;
	vifRegs.mode = s.mode;
	vifRegs.mask = s.mask;
}

#if defined(PCSX2_PS4)
// 249 in the app, "Cadena en bruto, modo comprobación" (Proyecto D, phase 2a; [Forja] VifCadenaEnBruto, set at the game's start by
// ps4/vm/main.cpp; vm-vif-cadena-no turns it off). Proyecto D wants the whole VIF1 DMA chain walked by this thread, not the EE: in Shadow
// of the Colossus the VIF1 is ~28 % of the EE's work and the game never looks at the VIF1 while a chain runs (the 247 and the 248). This
// step changes nothing: at each chain's start the EE sends its DMA registers and the VIF1's (MTVU_FORJA_CADENA); this thread walks the
// chain itself from the game's RAM (its tags, each tag's two words with TTE, its VIF1 codes) and checks every UNPACK, program start, MPG
// and STROW/STCOL the EE sends the normal way against its own, each kind in its own order; at the chain's end (MTVU_FORJA_CADENA_FIN) it
// checks the rest: nothing left over, the VIF1's registers, the tags and the DIRECTs the EE counted. A chain that goes wrong is reported
// (stdout, "[cadena]") and dropped; the next one starts again. Data that differs with everything else the same is counted apart (the game
// wrote it again before this thread read it: phase 2b would need it copied).
std::atomic<int> g_forja_cadena_mode{0}; // 0 off, 1 check (main.cpp)
u64 g_forja_cad_begin = 0, g_forja_cad_ok = 0, g_forja_cad_skip[8] = {}, g_forja_cad_bad[8] = {};
u64 g_forja_cad_upk = 0, g_forja_cad_exec = 0, g_forja_cad_mpg = 0, g_forja_cad_rows = 0, g_forja_cad_codes = 0, g_forja_cad_tags = 0;
u64 g_forja_cad_data_diff[2] = {}, g_forja_cad_spr_bytes = 0, g_forja_cad_ram_bytes = 0, g_forja_cad_other = 0, g_forja_cad_late_exec = 0;
// 250 in the app, "Cadena copiada" (VifCadenaEnBruto = 2): the 249 read each chain from the RAM when this thread got to it, and in the game
// most chains came out with a different tail. Now the EE copies the chain at its start (Vif1_Dma.cpp, ForjaCadCopy) and this thread reads
// the VIF1's codes from that copy. The last chain this thread is done with goes in g_forja_cad_released (the EE reuses one of its three
// buffers only after that; 251: the pieces 16-byte aligned, every other chain copied alone and left here). How late this thread gets
// each chain's start and end (host ticks, from the EE's writing them); g_forja_cad_skip
// slots 4-7 are the chains the EE couldn't copy (too big, too many tags, outside the RAM and the scratchpad, no buffer free).
std::atomic<u32> g_forja_cad_released{0};
u64 g_forja_cad_vu_waits = 0, g_forja_cad_vu_wait_ticks = 0; // 252 in the app: this thread waiting for the copy thread
u64 g_forja_cad_vu_late = 0; // 253 in the app: chains dropped because the EE gave up on their copy
// 254 in the app, "UNPACK desde la copia" (VifCadenaEnBruto = 3; vm-vif-unpack-copia-no leaves it at 2): this thread walks every chain from
// its copy. First it checks the EE's unpacks against its own as before and the word after each one's data too (VifUnpack sends it: an
// unpack may read it); after 65.536 the same in a row (go 1), once a chain's copy is done the EE sends a one-word marker in each unpack's
// place (VU_Thread::VifUnpack: same place in the ring, so the same order with the programs, STROW/STCOL and MPG) and this thread unpacks
// it from the copy with the state its walk has (what the 249-253 checked). Split unpacks still go the usual way (the EE's buffer has
// another word after them). A difference after go: that chain's walk goes on without checking, no more chains (go 2).
std::atomic<int> g_forja_upk_go{0};
// 257 in the app, "Sin compartir líneas": the 256's symbols showed the EE's hot variables and this thread's in the same 64-byte cache
// lines (g_forja_vif1_exec and g_forja_prog_copia next to g_forja_prog_run; the EE's FBRST and cycle skip next to the VU1's random pick):
// each program made both cores pass the line back and forth, and the EE's work went up 0,7 ms. Each thread's group starts a line now.
alignas(64) ForjaCadProgress* g_forja_upk_chain_prog = nullptr; // EE
bool g_forja_upk_chain_on = false; // EE
u64 g_forja_upk_copia = 0, g_forja_upk_ring = 0, g_forja_upk_split = 0; // EE: markers; unpacks sent in such chains (before the copy, split)
alignas(64) u64 g_forja_upk_good = 0; // this thread (257: its own line)
u64 g_forja_upk_after_bad[2] = {}, g_forja_upk_run = 0, g_forja_upk_lost = 0; // this thread
static u32 s_upk_good = 0; // checked the same in a row
// 255 in the app, "Marcas juntas": the 254's markers cost the EE a ring write each (~860.000 a second in Shadow of the Colossus' heavy
// view). Now the EE only counts them; the count goes into the ring ahead of the next thing written there (ReserveSpace, in the same
// room), before the EE waits for this thread (WaitVU), at the end of each VIF1 batch (EndKickBatch) and every 1.024. The order with the
// programs, STROW/STCOL and MPG stays the ring's. EE only (not the VIF thread's, 195).
// 257 in the app: the EE's count state (255-256) in lines of its own: pend (events counted), progs (programs among them), the FBRST the
// last full program carried, the programs seen (one in 256 full), the bits (1 a program).
struct alignas(64) ForjaEvEE
{
	u32 pend = 0, progs = 0, fbrst_sent = ~0u, prog_n = 0;
	u32 bits[32] = {};
};
static ForjaEvEE s_ev;
alignas(64) u64 g_forja_upk_marks = 0; // EE (257: the EE's counters, a line of their own)
u64 g_forja_upk_flush = 0; // EE: count markers written (all), those written alone (ForjaUpkFlush)
// 256 in the app, "Programas desde la copia" (VifCadenaEnBruto = 4): the programs the chain's MSCAL/MSCNT start go in the same count, one
// bit each (1 a program, 0 an unpack, in the EE's order), and this thread takes their address, TOP and ITOP from its walk (what the
// 249-255 checked: ~1,7 million a 5 s, none different). Only with the FBRST the last full one carried; one in 256 still goes full and is
// checked. The EE's other parts of ExecuteVU (the MTVU GIF transfer, the cycle skip) stay. EE: the bits, the programs among them.
bool g_forja_vif1_exec = false; // EE: Vif_Codes.cpp's vifExecQueue around vu1ExecMicro
bool g_forja_vif1_mpg = false; // EE: Vif_Codes.cpp's _vifCode_MPG around WriteMicroMem (257)
u64 g_forja_prog_copia = 0; // EE: programs sent as a bit
u64 g_forja_mpg_copia = 0; // EE: MPG pieces sent as a marker (257)
// 259 in the app, "DIRECT desde la copia" (VifCadenaEnBruto = 6): in a chain whose unpacks go as markers, each DIRECT goes as a marker
// (2 words) and a VU1-style GS notice; this thread copies its bytes from the walk into PATH1's buffer and hands them to the GS thread as
// it does a program's XGKICKs (the GS thread runs both through the same Transfer<3>). EE: the chain's DIRECTs go as markers (set at
// the chain's start, p[24]), the DIRECT being sent has its marker; DIRECTs sent from the copy, sent whole with a marker.
bool g_forja_direct_chain = false, g_forja_direct_marked = false, g_forja_direct_in_chain = false;
u64 g_forja_direct_copia = 0, g_forja_direct_entero = 0;
// 260 in the app: why the EE sent a chain's DIRECT whole: [0] HL, [1] its data not all in this piece, [2] the GIF busy or with something
// queued, [3] the copy off; 261: [4] "Avisos a tiempo" (an A+D to SIGNAL, FINISH, LABEL or TRXDIR: the EE's GIF acts on it at once, as
// before), [5] the A/B's side A, [6] an open packet's rest that couldn't go from the copy (the copy stops), [7] a GIF tag the EE couldn't
// follow (split between two DIRECTs). EE only; its own line.
alignas(64) u64 g_forja_direct_why[8] = {};
// 258 in the app, "Copia A/B" (259 and 261: for the DIRECTs): -1 off (as the mode says); 1 side B (from the copy), 0 side A (sent whole).
// ps4/vm/HostVM.cpp switches it at each Performance window; the EE reads it per DIRECT.
alignas(64) std::atomic<int> g_forja_copia_ab{-1};
// 264 in the app, "Recorrido rápido" ([Forja] VifRecorridoRapido, set by ps4/vm/main.cpp): 0 off, 1 on, 2 A/B (on while
// g_forja_copia_ab is 1). The 262's "Recorrido con anticipo" (the copy prefetched ahead of the walk) lost 1,5 FPS by pairs and is gone:
// the walk (~9,6 % of this thread, 142.000 codes a chain, ~34 ns a code) is mostly its own bookkeeping, not the copy's lines.
alignas(64) std::atomic<int> g_forja_rapido{0};
alignas(64) u64 g_forja_prog_run = 0; // this thread (257: its own line)
// 290 in the app, "Recorrido en tandas" (VifRecorridoRapido = 3; 4: A/B through "Copia A/B", B with it): the fast loop (264) stopped
// at every UNPACK or program start the VU thread asked for, so each one paid a CadWalkUntil call and the loop's place loaded and
// stored again (~1,1 million a second in Shadow of the Colossus' heavy view; in the 288's samples the walk's way in and out were
// about a third of it). Now, once it has what was asked for, it goes on through the piece (its data is all there) until a code it
// leaves to CadStep or half a queue (128 UNPACKs, 32 programs), and the callers look at the queue before calling. Same steps, same order.
alignas(64) std::atomic<int> g_forja_tandas{0}; // 0 off, 1 on, 2 A/B (main.cpp)
u64 g_forja_tandas_ahead = 0; // this thread: UNPACKs and program starts queued past the one asked for
u64 g_forja_prog_lost = 0, g_forja_prog_checked = 0; // this thread: run from the walk, without one, full ones checked
u64 g_forja_mpg_run = 0, g_forja_mpg_lost = 0; // this thread: MPG pieces taken from the walk, without one (257)
// 259 in the app: this thread's DIRECTs from the walk (sent to the GS, skipped as sent whole), without one or different, ending inside a
// GIF packet, with an A+D to SIGNAL/FINISH/LABEL, and their bytes.
u64 g_forja_direct_run = 0, g_forja_direct_skip = 0, g_forja_direct_lost = 0, g_forja_direct_partial = 0, g_forja_direct_ad = 0;
u64 g_forja_direct_bytes = 0;
// 261 in the app: this thread's PATH1 holds a DIRECT's GIF packet still open (the rest comes with the next DIRECT); a VU1 program starting
// then would put its XGKICKs in the middle of it ("mixed": counted, and the copy stops).
bool g_forja_direct_open_vu = false;
u64 g_forja_direct_mixed = 0;
u64 g_forja_rapido_codes = 0, g_forja_rapido_upk = 0, g_forja_rapido_exec = 0; // 264 in the app: this thread's codes taken by the fast loop
u64 g_forja_cad_lag_sum[2] = {}, g_forja_cad_lag_n[2] = {}, g_forja_cad_lag_max[2] = {};

namespace
{
	constexpr u32 kCadBeginWords = 28, kCadEndWords = 20; // 250 in the app: + the copy, the chain's number and the EE's ticks

	struct CadSlice
	{
		const u8* p;
		u32 bytes;
		bool spr;
	};
	struct CadUpk
	{
		u32 addr, cmd, usn, sa, num, cycle, mode, mask, top, itop, words, ns;
		CadSlice s[4];
		u32 after; // 254 in the app: the word after the data (the next one read, or the copy's piece's word 2 at a piece's end)
		bool at_end;
	};
	struct CadExec
	{
		u32 addr, top, itop;
	};
	struct CadRow
	{
		u32 w[4];
		u32 col;
	};
	struct CadMpg
	{
		u32 addr, bytes, ns, done;
		CadSlice s[4];
	};
	struct CadDirect // 259 in the app: a DIRECT's words and where its data is in the copy (up to 8 pieces)
	{
		u32 words, ns;
		bool hl;
		CadSlice s[8];
	};

	template <typename T, u32 N>
	struct CadQ
	{
		T e[N];
		u32 r = 0, w = 0;
		bool empty() const { return r == w; }
		bool full() const { return w - r >= N; }
		u32 size() const { return w - r; }
		T& push() { return e[(w++) % N]; }
		T& front() { return e[r % N]; }
		void pop() { r++; }
		void clear() { r = w = 0; }
	};

	struct CadWalk
	{
		bool on = false; // a chain being checked
		u32 index = 0; // chains begun this session
		// The DMA: the next tag's address, the address stack, TTE/TIE, the chain's end seen, a tag's data still to come.
		u32 tadr = 0, asr0 = 0, asr1 = 0, asp = 0, data_madr = 0, data_qwc = 0;
		bool tte = false, tie = false, done = false, data_next = false;
		// The DMA piece being read: its words left (a code's avail), from the scratchpad or not.
		const u32* pw = nullptr;
		u32 left = 0;
		bool piece_spr = false;
		// The VIF1's registers as its codes set them.
		u32 cycle = 0, mode = 0, mask = 0, tops = 0, base = 0, ofst = 0, itops = 0, dbf = 0, top = 0, itop = 0;
		// The code whose data is being read (0 none), the words it still takes.
		u32 cmd = 0, need = 0, rowi = 0, rowbuf[4] = {};
		CadUpk upk = {};
		CadMpg mpg = {};
		u32 direct_n = 0, direct_w = 0, tags = 0, codes = 0;
		// 250 in the app: the chain read from the EE's copy (pieces: a word with its words | SPR << 31 | TTE << 30, a word with its tag's
		// index, then its words), the copy's words left, the chain's tags.
		bool copy = false;
		const ForjaCadProgress* prog = nullptr; // 252 in the app: the copy thread's progress, the words read so far
		u32 cpos = 0;
		const u32* ph = nullptr; // 254 in the app: the copy's piece being read (its header)
		bool handoff = false, nocheck = false; // 254 in the app: unpacks from this walk; a difference seen (walk on, checks off)
		CadQ<CadUpk, 256> qu;
		CadQ<CadExec, 64> qe;
		CadQ<CadRow, 64> qr;
		CadQ<CadMpg, 16> qm;
		bool dq = false; // 259 in the app: this chain's DIRECTs queued (the EE sends a marker for each)
		CadDirect dir = {};
		CadQ<CadDirect, 64> qd;
	};
	CadWalk s_cw; // the VU thread's (Reset clears it with the thread idle)
	// 250 in the app: reports by kind (g_forja_cad_bad's slots), 2 each in the first 1.000 chains (the menus took all 24 in the 249) and
	// 4 each after; the changed data, 2 and 6.
	u8 s_cad_rep[2][8] = {};
	u32 s_cad_data_reports[2] = {};
} // namespace

static void CadReport(int slot, const char* what, const u32* want, const u32* got, int n)
{
	const int late = s_cw.index >= 1000 ? 1 : 0;
	if (s_cad_rep[late][slot & 7] >= (late ? 4 : 2))
		return;
	s_cad_rep[late][slot & 7]++;
	printf("[cadena] cadena %u (etiqueta %u, código %u%s): %s", s_cw.index, s_cw.tags, s_cw.codes, s_cw.copy ? ", copia" : "", what);
	if (n > 0)
	{
		printf(" | la cadena:");
		for (int i = 0; i < n; i++)
			printf(" %x", want[i]);
		printf(" | lo del EE:");
		for (int i = 0; i < n; i++)
			printf(" %x", got[i]);
	}
	if (s_cw.copy) // 250 in the app: where the walk was
		printf(" | recorrido: copia leída hasta la palabra %u, pedazo con %u, orden %x faltan %u", s_cw.cpos, s_cw.left, s_cw.cmd, s_cw.need);
	else
		printf(" | recorrido: tadr=%x asp=%u fin=%u, pedazo con %u, orden %x faltan %u", s_cw.tadr, s_cw.asp, s_cw.done ? 1u : 0u, s_cw.left,
			s_cw.cmd, s_cw.need);
	printf("\n");
	fflush(stdout);
}

// Drops the chain being checked: why (g_forja_cad_bad's slot), with what was expected and what came.
static void CadBad(int why, const char* what, const u32* want = nullptr, const u32* got = nullptr, int n = 0)
{
	s_upk_good = 0; // 254 in the app
	if (s_cw.handoff && why != 4 && why != 7) // 254 in the app: this walk gives the unpacks: it goes on, without checking
	{
		if (s_cw.nocheck)
			return;
		s_cw.nocheck = true;
		g_forja_cad_bad[why & 7]++;
		CadReport(why, what, want, got, n);
		int one = 1;
		if (g_forja_upk_go.compare_exchange_strong(one, 2))
		{
			printf("[cadena] UNPACK desde la copia: diferencia en la cadena %u, apagado para las que siguen\n", s_cw.index);
			fflush(stdout);
		}
		return;
	}
	g_forja_cad_bad[why & 7]++;
	CadReport(why, what, want, got, n);
	s_cw.on = false;
}

// 250 in the app: this thread is done with chain s (the EE may reuse its copy's buffer), and how late it got an EE message (its ticks).
static void CadRelease(u32 s)
{
	if (static_cast<s32>(s - g_forja_cad_released.load(std::memory_order_relaxed)) > 0)
		g_forja_cad_released.store(s, std::memory_order_release);
}
static void CadLag(int k, const u32* t)
{
	const u64 t0 = static_cast<u64>(t[0]) | (static_cast<u64>(t[1]) << 32);
	if (!t0)
		return;
	const u64 now = GetCPUTicks();
	const u64 d = now > t0 ? now - t0 : 0;
	g_forja_cad_lag_sum[k] += d;
	g_forja_cad_lag_n[k]++;
	if (d > g_forja_cad_lag_max[k])
		g_forja_cad_lag_max[k] = d;
}

// The DMA's address map (dmaGetAddr): the scratchpad with the SPR bit, else the RAM; anything else, or past either's end, is nullptr.
static const u8* CadMap(u32 addr, u32 bytes, bool& spr)
{
	if (addr & 0x80000000u)
	{
		const u32 a = addr & 0x3ff0u;
		if (a + bytes > Ps2MemSize::Scratch)
			return nullptr;
		spr = true;
		return &eeMem->Scratch[a];
	}
	const u32 a = addr & 0x1ffffff0u;
	if (static_cast<u64>(a) + bytes > Ps2MemSize::ExposedRam)
		return nullptr;
	spr = false;
	return &eeMem->Main[a];
}

// The next DMA piece (vif1SetupTransfer, hwDmacSrcChainWithStack): a tag's two upper words with TTE, then its data. False at the chain's
// end or on an error (s_cw.on false then).
// 252 in the app: waits until the copy thread has written up to word upto (true), or ended short of it (false, its state in st); gives up
// after ~0,5 s (st 0).
static bool CadCopyWait(u32 upto, u32& st)
{
	const ForjaCadProgress* pr = s_cw.prog;
	st = 0;
	if (pr->avail.load(std::memory_order_acquire) >= upto)
		return true;
	// 253: 0,1 s (the EE gives up at 50 ms past the chain's end); 254: 2 s in a chain whose unpacks may come from the walk
	const u64 t0 = GetCPUTicks(), limit = s_cw.handoff ? GetTickFrequency() * 5 : GetTickFrequency() / 10; // 356: 5 s (the EE waits 4)
	bool ok = false;
	for (;;)
	{
		st = pr->state.load(std::memory_order_acquire);
		if (pr->avail.load(std::memory_order_acquire) >= upto)
		{
			ok = true;
			break;
		}
		if (st != 0)
			break;
		if (pr->late.load(std::memory_order_acquire)) // 253: the EE gave up on this copy
		{
			st = 8;
			break;
		}
		if (GetCPUTicks() - t0 > limit)
			break;
		__builtin_ia32_pause();
	}
	g_forja_cad_vu_waits++;
	g_forja_cad_vu_wait_ticks += GetCPUTicks() - t0;
	return ok;
}

static bool CadNextPiece()
{
	CadWalk& w = s_cw;
	if (w.copy) // 250 in the app: the next piece of the EE's copy (the tags were walked there)
	{
		// 252 in the app: the copy thread may still be writing it.
		u32 st = 0;
		if (!CadCopyWait(w.cpos + 4, st))
		{
			if (st == 1) // the copy's end
			{
				w.tags = w.prog->tags;
				return false;
			}
			if (st == 8) // 253: the EE gave up on this copy
			{
				g_forja_cad_vu_late++;
				w.on = false;
				return false;
			}
			if (st >= 4) // the copy thread couldn't copy it (too big, too many tags, outside the RAM)
			{
				g_forja_cad_skip[st & 7]++;
				w.on = false;
				return false;
			}
			CadBad(4, "la copia no llegó en 0,1 s", &w.cpos, &w.cpos, 1);
			return false;
		}
		// 251 in the app: a quadword of header, the words padded to a quadword.
		const u32* hp = w.prog->buf + w.cpos;
		w.ph = hp; // 254 in the app
		const u32 h = hp[0], words = h & 0x3fffffffu, padded = (words + 3) & ~3u;
		if (!CadCopyWait(w.cpos + 4 + padded, st))
		{
			if (st == 8) // 253: the EE gave up on this copy
			{
				g_forja_cad_vu_late++;
				w.on = false;
				return false;
			}
			CadBad(4, "copia rota", &h, &w.cpos, 1);
			return false;
		}
		w.tags = hp[1] + 1;
		w.pw = hp + 4;
		w.left = words;
		w.piece_spr = (h >> 31) != 0;
		w.cpos += 4 + padded;
		return true;
	}
	for (;;)
	{
		if (w.data_next)
		{
			w.data_next = false;
			if (w.data_qwc)
			{
				bool spr = false;
				const u8* p = CadMap(w.data_madr, w.data_qwc * 16, spr);
				if (!p)
				{
					const u32 a[2] = {w.data_madr, w.data_qwc};
					CadBad(4, "datos fuera de la RAM y del scratchpad", a, a, 2);
					return false;
				}
				w.pw = reinterpret_cast<const u32*>(p);
				w.left = w.data_qwc * 4;
				w.piece_spr = spr;
				return true;
			}
		}
		if (w.done)
			return false;
		if (++w.tags > 200000)
		{
			CadBad(4, "más de 200.000 etiquetas");
			return false;
		}
		bool spr = false;
		const u32* t = reinterpret_cast<const u32*>(CadMap(w.tadr, 16, spr));
		if (!t)
		{
			CadBad(4, "etiqueta fuera de la RAM y del scratchpad", &w.tadr, &w.tadr, 1);
			return false;
		}
		const u32 qwc = t[0] & 0xffff, id = (t[0] >> 28) & 7, irq = t[0] >> 31, addr = t[1];
		u32 madr = addr; // REFE, REF, REFS: the ADDR field
		switch (id)
		{
			case 0: // REFE
				w.tadr += 16;
				w.done = true;
				break;
			case 1: // CNT
				madr = w.tadr + 16;
				w.tadr = madr + qwc * 16;
				break;
			case 2: // NEXT
				madr = w.tadr + 16;
				w.tadr = addr;
				break;
			case 3: // REF
			case 4: // REFS
				w.tadr += 16;
				break;
			case 5: // CALL
				madr = w.tadr + 16;
				if (w.asp >= 2)
				{
					w.done = true; // the stack is full: the transfer ends
					break;
				}
				(w.asp == 0 ? w.asr0 : w.asr1) = madr + qwc * 16;
				w.asp++;
				w.tadr = addr;
				break;
			case 6: // RET
				madr = w.tadr + 16;
				if (w.asp == 2)
					w.tadr = w.asr1, w.asr1 = 0, w.asp--;
				else if (w.asp == 1)
					w.tadr = w.asr0, w.asr0 = 0, w.asp--;
				else
					w.done = true;
				break;
			default: // END
				madr = w.tadr + 16;
				w.done = true;
				break;
		}
		if (w.tie && irq)
			w.done = true;
		w.data_next = true;
		w.data_madr = madr;
		w.data_qwc = qwc;
		if (w.tte)
		{
			w.pw = t + 2;
			w.left = 2;
			w.piece_spr = spr;
			return true;
		}
	}
}

static bool CadSlicesEqual(const CadSlice* s, u32 ns, const u8* data, u32 off, u32 bytes, u32* first_diff)
{
	u32 pos = 0, at = 0;
	for (u32 i = 0; i < ns && bytes; i++)
	{
		const u32 len = s[i].bytes;
		if (off >= pos + len)
		{
			pos += len;
			continue;
		}
		const u32 start = off - pos;
		const u32 n = std::min(len - start, bytes);
		if (std::memcmp(s[i].p + start, data, n) != 0)
		{
			for (u32 k = 0; k < n; k++)
				if (s[i].p[start + k] != data[k])
				{
					*first_diff = at + k;
					break;
				}
			return false;
		}
		data += n;
		bytes -= n;
		off += n;
		at += n;
		pos += len;
	}
	*first_diff = at;
	return bytes == 0;
}

// One VIF1 code, or one DMA piece's share of a code's data (vifTransferLoop and the handlers in Vif_Codes.cpp, Vif_Unpack.cpp).
static void CadStep()
{
	CadWalk& w = s_cw;
	if (w.cmd == 0)
	{
		const u32 code = w.pw[0];
		const u32 avail = w.left; // vifpacketsize at this code
		w.pw++;
		w.left--;
		w.codes++;
		if (code >> 31)
		{
			CadBad(4, "código con el bit de interrupción", &code, &code, 1);
			return;
		}
		const u32 c = code >> 24;
		switch (c)
		{
			case 0x00: // NOP
			case 0x06: // MSKPATH3
			case 0x07: // MARK
			case 0x10: // FLUSHE
			case 0x11: // FLUSH
			case 0x13: // FLUSHA
				return;
			case 0x01: w.cycle = code & 0xffff; return; // STCYCL
			case 0x02: w.ofst = code & 0x3ff, w.dbf = 0, w.tops = w.base; return; // OFFSET
			case 0x03: w.base = code & 0x3ff; return; // BASE
			case 0x04: w.itops = code & 0x3ff; return; // ITOP
			case 0x05: w.mode = code & 0x3; return; // STMOD
			case 0x14: // MSCAL
			case 0x15: // MSCALF
			case 0x17: // MSCNT (vuExecMicro)
			{
				if (w.qe.full() && !w.nocheck) // 254: without checks, the starts just aren't kept
				{
					CadBad(7, "demasiados programas adelantados");
					return;
				}
				w.itop = w.itops & 0x3ff;
				w.top = w.tops & 0x3ff;
				if (w.dbf)
					w.tops = w.base, w.dbf = 0;
				else
					w.tops = w.base + w.ofst, w.dbf = 1;
				if (w.qe.full())
					return;
				CadExec& e = w.qe.push();
				e.addr = c == 0x17 ? 0xffffffffu : (code & 0x7ff);
				e.top = w.top;
				e.itop = w.itop;
				return;
			}
			case 0x20: // STMASK
				w.cmd = c, w.need = 1;
				return;
			case 0x30: // STROW
			case 0x31: // STCOL
				w.cmd = c, w.need = 4, w.rowi = 0;
				return;
			case 0x4a: // MPG
			{
				const u32 num = (code >> 16) & 0xff;
				w.cmd = c;
				w.need = num ? num * 2 : 512;
				w.mpg.addr = static_cast<u16>(code << 3) & 0x3fff;
				w.mpg.bytes = w.need * 4;
				w.mpg.ns = 0;
				w.mpg.done = 0;
				return;
			}
			case 0x50: // DIRECT
			case 0x51: // DIRECTHL
			{
				const u32 imm = code & 0xffff;
				w.cmd = c;
				w.need = imm ? imm * 4 : 65536 * 4;
				w.direct_n++;
				w.direct_w += w.need;
				w.dir.words = w.need; // 259 in the app
				w.dir.ns = 0;
				w.dir.hl = c == 0x51;
				return;
			}
			default:
				break;
		}
		if (c >= 0x60 && c != 0x67 && c != 0x77 && c != 0x7b) // UNPACK (vifUnpackSetup)
		{
			const u32 words = ForjaUnpackWords(code, w.cycle);
			if (nVifT[c & 0x0f] == 0 || words == 0)
			{
				const u32 a[2] = {code, w.cycle};
				CadBad(4, "UNPACK sin datos", a, a, 2);
				return;
			}
			CadUpk& u = w.upk;
			u32 addr = code;
			if ((addr >> 15) & 1)
				addr += w.tops;
			u.addr = (addr << 4) & 0x3ff0;
			u.cmd = c;
			u.usn = (code >> 14) & 1;
			u.sa = 4 - ((avail - 1) & 0x3);
			u.num = ((code >> 16) & 0xff) ? ((code >> 16) & 0xff) : 256;
			u.cycle = w.cycle;
			u.mode = w.mode;
			u.mask = w.mask;
			u.top = w.top;
			u.itop = w.itop;
			u.words = words;
			u.ns = 0;
			w.cmd = c;
			w.need = words;
			return;
		}
		CadBad(4, "código desconocido", &code, &code, 1);
		return;
	}
	const u32 take = std::min(w.need, w.left);
	const u32* d = w.pw;
	w.pw += take;
	w.left -= take;
	w.need -= take;
	switch (w.cmd)
	{
		case 0x20:
			w.mask = d[0];
			break;
		case 0x30:
		case 0x31:
			for (u32 i = 0; i < take; i++)
				w.rowbuf[w.rowi++] = d[i];
			break;
		case 0x4a:
			if (w.mpg.ns == 4)
			{
				CadBad(4, "MPG en más de 4 pedazos");
				return;
			}
			w.mpg.s[w.mpg.ns++] = {reinterpret_cast<const u8*>(d), take * 4, w.piece_spr};
			break;
		case 0x50:
		case 0x51:
			if (w.dq) // 259 in the app: where its data is (more than 8 pieces: counted, not sent)
			{
				if (w.dir.ns < 8)
					w.dir.s[w.dir.ns] = {reinterpret_cast<const u8*>(d), take * 4, w.piece_spr};
				w.dir.ns++;
			}
			break;
		default:
			if (w.upk.ns == 4)
			{
				CadBad(4, "UNPACK en más de 4 pedazos");
				return;
			}
			w.upk.s[w.upk.ns++] = {reinterpret_cast<const u8*>(d), take * 4, w.piece_spr};
			break;
	}
	if (w.need)
		return;
	switch (w.cmd)
	{
		case 0x30:
		case 0x31:
		{
			if (w.qr.full())
			{
				if (w.nocheck) // 254
					break;
				CadBad(7, "demasiados STROW/STCOL adelantados");
				return;
			}
			CadRow& r = w.qr.push();
			std::memcpy(r.w, w.rowbuf, 16);
			r.col = w.cmd == 0x31;
			break;
		}
		case 0x4a:
			if (w.qm.full())
			{
				if (w.nocheck) // 254
					break;
				CadBad(7, "demasiados MPG adelantados");
				return;
			}
			w.qm.push() = w.mpg;
			break;
		case 0x20:
			break;
		case 0x50:
		case 0x51:
			if (w.dq) // 259 in the app
			{
				if (w.qd.full())
				{
					if (w.nocheck)
						break;
					CadBad(7, "demasiados DIRECT adelantados");
					return;
				}
				w.qd.push() = w.dir;
			}
			break;
		default:
			if (w.qu.full())
			{
				CadBad(7, "demasiados UNPACK adelantados");
				return;
			}
			w.upk.at_end = w.left == 0; // 254 in the app: the word after the data
			w.upk.after = (w.left || !w.copy) ? w.pw[0] : w.ph[2];
			w.qu.push() = w.upk;
			break;
	}
	w.cmd = 0;
}

// 264 in the app, "Recorrido rápido" ([Forja] VifRecorridoRapido): CadStep's own steps for the codes that come most (the ones that only
// set a register or do nothing, the programs' starts, and the UNPACKs whose data is all in this piece), in one loop with the walk's place
// and registers in registers (CadStep keeps them in s_cw, re-read around every word it reads). Starts at a code (w.cmd 0); anything else
// (a code with data across pieces, STMASK, STROW/STCOL, MPG, DIRECT, a code CadStep reports, a full queue) is left to CadStep, untouched.
// True when it queued what the caller waits for (want 0 an UNPACK, 1 a program).
static bool CadFastRun(CadWalk& w, int want, bool batch)
{
	const u32* pw = w.pw;
	u32 left = w.left, codes = w.codes;
	u32 cycle = w.cycle, mode = w.mode, tops = w.tops, base = w.base, ofst = w.ofst, itops = w.itops, dbf = w.dbf, top = w.top,
		itop = w.itop;
	const u32 mask = w.mask;
	const bool spr = w.piece_spr;
	u32 n = 0, nu = 0, ne = 0, ahead = 0;
	bool got = false;
	while (left)
	{
		const u32 code = pw[0];
		const u32 c = code >> 24; // the interrupt bit makes it 0x80 or more: CadStep's
		if (c < 0x14)
		{
			switch (c)
			{
				case 0x00: // NOP
				case 0x06: // MSKPATH3
				case 0x07: // MARK
				case 0x10: // FLUSHE
				case 0x11: // FLUSH
				case 0x13: // FLUSHA
					break;
				case 0x01: cycle = code & 0xffff; break; // STCYCL
				case 0x02: ofst = code & 0x3ff, dbf = 0, tops = base; break; // OFFSET
				case 0x03: base = code & 0x3ff; break; // BASE
				case 0x04: itops = code & 0x3ff; break; // ITOP
				case 0x05: mode = code & 0x3; break; // STMOD
				default: // 0x08-0x0f, 0x12: CadStep's "código desconocido"
					goto out;
			}
			pw++, left--, codes++, n++;
			continue;
		}
		if (c == 0x14 || c == 0x15 || c == 0x17) // MSCAL, MSCALF, MSCNT (vuExecMicro)
		{
			if (w.qe.full())
				break; // CadStep's: reported, or the start not kept
			itop = itops & 0x3ff;
			top = tops & 0x3ff;
			if (dbf)
				tops = base, dbf = 0;
			else
				tops = base + ofst, dbf = 1;
			CadExec& e = w.qe.push();
			e.addr = c == 0x17 ? 0xffffffffu : (code & 0x7ff);
			e.top = top;
			e.itop = itop;
			pw++, left--, codes++, n++, ne++;
			if (got)
				ahead++;
			else if (want == 1)
			{
				got = true;
				if (!batch)
					break;
			}
			if (got && (w.qe.size() >= 32 || w.qu.size() >= 128)) // 290: half a queue ahead is enough
				break;
			continue;
		}
		if (c < 0x60 || c >= 0x80 || c == 0x67 || c == 0x77 || c == 0x7b)
			break;
		// UNPACK (vifUnpackSetup), its data all in this piece and room in the queue
		const u32 words = ForjaUnpackWords(code, cycle);
		if (nVifT[c & 0x0f] == 0 || words == 0 || words > left - 1 || w.qu.full())
			break;
		CadUpk& u = w.qu.push();
		u32 addr = code;
		if ((addr >> 15) & 1)
			addr += tops;
		u.addr = (addr << 4) & 0x3ff0;
		u.cmd = c;
		u.usn = (code >> 14) & 1;
		u.sa = 4 - ((left - 1) & 0x3); // left at the code: vifpacketsize
		u.num = ((code >> 16) & 0xff) ? ((code >> 16) & 0xff) : 256;
		u.cycle = cycle;
		u.mode = mode;
		u.mask = mask;
		u.top = top;
		u.itop = itop;
		u.words = words;
		u.ns = 1;
		u.s[0] = {reinterpret_cast<const u8*>(pw + 1), words * 4, spr};
		pw += 1 + words;
		left -= 1 + words;
		codes++, n++, nu++;
		u.at_end = left == 0; // 254 in the app: the word after the data
		u.after = (left || !w.copy) ? pw[0] : w.ph[2];
		if (got)
			ahead++;
		else if (want == 0)
		{
			got = true;
			if (!batch)
				break;
		}
		if (got && (w.qu.size() >= 128 || w.qe.size() >= 32)) // 290
			break;
	}
out:
	w.pw = pw;
	w.left = left;
	w.codes = codes;
	w.cycle = cycle;
	w.mode = mode;
	w.tops = tops;
	w.base = base;
	w.ofst = ofst;
	w.itops = itops;
	w.dbf = dbf;
	w.top = top;
	w.itop = itop;
	g_forja_rapido_codes += n;
	g_forja_rapido_upk += nu;
	g_forja_rapido_exec += ne;
	g_forja_tandas_ahead += ahead; // 290
	return got;
}

// Walks until an event of the kind asked for is waiting (0 UNPACK, 1 program, 2 STROW/STCOL, 3 MPG, 4 DIRECT; -1 to the chain's end).
static void CadWalkUntil(int want)
{
	CadWalk& w = s_cw;
	// 264 in the app: "Recorrido rápido" on (1), or on this A/B side (2 while "Copia A/B" says B).
	const int fr = g_forja_rapido.load(std::memory_order_relaxed);
	const bool fast = fr == 1 || (fr == 2 && g_forja_copia_ab.load(std::memory_order_relaxed) == 1);
	// 290 in the app: "Recorrido en tandas" on (1), or on this A/B side (2 while "Copia A/B" says B); only with the fast loop.
	const int tb = g_forja_tandas.load(std::memory_order_relaxed);
	const bool batch = fast && (tb == 1 || (tb == 2 && g_forja_copia_ab.load(std::memory_order_relaxed) == 1));
	for (;;)
	{
		if ((want == 0 && !w.qu.empty()) || (want == 1 && !w.qe.empty()) || (want == 2 && !w.qr.empty()) || (want == 3 && !w.qm.empty()) ||
			(want == 4 && !w.qd.empty()))
			return;
		if (!w.on)
			return;
		if (w.left == 0)
		{
			if (!CadNextPiece())
				return;
			continue;
		}
		if (fast && w.cmd == 0)
		{
			if (CadFastRun(w, want, batch))
				return;
			if (w.left == 0)
				continue;
		}
		CadStep();
	}
}

static void ForjaCadenaBegin(const u32* p)
{
	CadWalk& w = s_cw;
	g_forja_cad_begin++;
	CadLag(0, p + 26); // 250 in the app
	if (w.on)
		CadBad(7, "otra cadena empezó antes del fin de esta");
	w.copy = false;
	// 254 in the app: once go isn't 0 the EE may send this chain's unpacks as markers (it read go at the chain's start, after this thread
	// set it): a difference then doesn't stop the walk (the unpacks need it), it only stops the checks.
	w.handoff = g_forja_upk_go.load(std::memory_order_acquire) != 0;
	w.nocheck = false;
	w.ph = nullptr;
	CadRelease(p[20] - 1); // 250 in the app: the chains before this one are done with
	w.index++;
	if (p[19])
	{
		g_forja_cad_skip[p[19] == 1 ? 0 : p[19] == 3 ? 2 : 3]++;
		return;
	}
	const u32 chcr = p[3];
	const bool chain = ((chcr >> 2) & 3) == 1;
	if (p[2] && chain)
	{
		g_forja_cad_skip[1]++; // starts with a tag's data left: not walked yet
		return;
	}
	if (p[21] >= 4) // 250 in the app: the EE couldn't copy it (4 too big, 5 too many tags, 6 outside the RAM, 7 no buffer free)
	{
		g_forja_cad_skip[p[21] & 7]++;
		return;
	}
	if (p[21] == 3) // 251 in the app: copied alone (the copy's own cost measured), not checked here
		return;
	w.tadr = p[0];
	w.asr0 = p[4];
	w.asr1 = p[5];
	w.asp = (chcr >> 4) & 3;
	w.tte = (chcr >> 6) & 1;
	w.tie = (chcr >> 7) & 1;
	w.data_next = p[2] != 0; // normal mode: one piece
	w.data_madr = p[1];
	w.data_qwc = p[2];
	w.done = !chain;
	w.pw = nullptr;
	w.left = 0;
	w.cycle = p[6] & 0xffff;
	w.mode = p[7];
	w.mask = p[8];
	w.tops = p[9];
	w.base = p[10];
	w.ofst = p[11];
	w.itops = p[12] & 0x3ff;
	w.dbf = p[13];
	w.top = p[14];
	w.itop = p[15];
	w.cmd = w.need = w.rowi = 0;
	w.direct_n = w.direct_w = w.tags = w.codes = 0;
	if (p[21] == 1) // 250 in the app: read from the copy (252: the copy thread's, as it's written)
	{
		w.copy = true;
		w.prog = reinterpret_cast<const ForjaCadProgress*>(static_cast<uptr>(p[22]) | (static_cast<uptr>(p[23]) << 32));
		w.cpos = 0;
		w.done = true;
		w.data_next = false;
	}
	w.qu.clear();
	w.qe.clear();
	w.qr.clear();
	w.qm.clear();
	w.qd.clear(); // 259 in the app: and the DIRECTs, queued when the EE says it sends a marker for each
	w.dq = w.copy && p[24] != 0;
	if (p[16]) // a program the VIF1 queued before this chain: its start comes first
	{
		CadExec& e = w.qe.push();
		e.addr = p[17];
		e.top = p[14];
		e.itop = p[15];
	}
	w.on = true;
}

static void ForjaCadenaEndCheck(const u32* p)
{
	CadWalk& w = s_cw;
	if (!w.on)
		return;
	CadWalkUntil(-1);
	if (!w.on)
		return;
	if (w.nocheck) // 254 in the app: walked to the end for the unpacks, not checked
	{
		w.on = false;
		return;
	}
	if (!w.qu.empty() || !w.qr.empty() || !w.qm.empty())
	{
		const u32 a[3] = {w.qu.size(), w.qr.size(), w.qm.size()};
		const u32 b[3] = {0, 0, 0};
		CadBad(5, "a la cadena le quedan UNPACK/STROW/MPG que el EE no mandó", a, b, 3);
		return;
	}
	if (w.qe.size() > 1 || (w.qe.size() == 1) != (p[0] != 0))
	{
		const u32 a[1] = {w.qe.size()};
		CadBad(5, "programas que quedan contra el programa en cola del EE", a, p, 1);
		return;
	}
	if (w.qe.size() == 1)
	{
		const CadExec& e = w.qe.front();
		const u32 a[3] = {e.addr, e.top, e.itop};
		if (a[0] != p[1] || a[1] != p[2] || a[2] != p[3])
		{
			CadBad(1, "el programa que queda en cola", a, p + 1, 3);
			return;
		}
		g_forja_cad_late_exec++;
	}
	const u32 a[12] = {w.cycle, w.mode, w.mask, w.tops, w.base, w.ofst, w.itops, w.dbf, w.cmd, w.tags, w.direct_n, w.direct_w};
	u32 b[12];
	for (int i = 0; i < 12; i++)
		b[i] = p[4 + i];
	b[0] &= 0xffff;
	b[8] &= 0x7f;
	if (std::memcmp(a, b, sizeof(a)) != 0)
	{
		CadBad(6, "al final: STCYCL MODE MASK TOPS BASE OFST ITOPS DBF orden etiquetas DIRECT palabras", a, b, 12);
		return;
	}
	g_forja_cad_ok++;
	g_forja_cad_codes += w.codes;
	g_forja_cad_tags += w.tags;
	w.on = false;
}

// 250 in the app: the check, then the chain's copy goes back to the EE (this thread doesn't read it after this).
static void ForjaCadenaEnd(const u32* p)
{
	CadLag(1, p + 17);
	ForjaCadenaEndCheck(p);
	s_cw.on = false;
	s_cw.copy = false;
	s_cw.handoff = s_cw.nocheck = false; // 254 in the app
	CadRelease(p[16]);
}

static void ForjaCadenaUnpack(const vifStruct& vif, const VIFregisters& regs, const u8* data, u32 size)
{
	CadWalk& w = s_cw;
	CadWalkUntil(0);
	if (!w.on)
		return;
	const u32 got[12] = {vif.tag.addr, static_cast<u32>(vif.cmd) & 0x7f, vif.usn, vif.start_aligned, static_cast<u32>(vif.cl), regs.num,
		static_cast<u32>(regs.cycle.cl) | (static_cast<u32>(regs.cycle.wl) << 8), regs.mode, regs.mask, regs.top, regs.itop, size};
	if (w.qu.empty())
	{
		CadBad(5, "un UNPACK del EE que la cadena no tiene (dirección orden usn alineado cl num STCYCL MODE MASK TOP ITOP tamaño)", got, got, 12);
		return;
	}
	const CadUpk u = w.qu.front();
	w.qu.pop();
	const u32 want[12] = {u.addr, u.cmd, u.usn, u.sa, 0, u.num, u.cycle, u.mode, u.mask, u.top, u.itop, u.words * 4 + 4};
	if (std::memcmp(want, got, sizeof(want)) != 0)
	{
		CadBad(0, "UNPACK (dirección orden usn alineado cl num STCYCL MODE MASK TOP ITOP tamaño)", want, got, 12);
		return;
	}
	g_forja_cad_upk++;
	bool spr = false;
	for (u32 i = 0; i < u.ns; i++)
	{
		spr |= u.s[i].spr;
		(u.s[i].spr ? g_forja_cad_spr_bytes : g_forja_cad_ram_bytes) += u.s[i].bytes;
	}
	u32 at = 0;
	if (!CadSlicesEqual(u.s, u.ns, data, 0, u.words * 4, &at))
	{
		s_upk_good = 0; // 254 in the app
		g_forja_cad_data_diff[spr ? 1 : 0]++;
		const int late = w.index >= 1000 ? 1 : 0; // 250 in the app
		if (s_cad_data_reports[late] < (late ? 6u : 2u))
		{
			s_cad_data_reports[late]++;
			printf("[cadena] cadena %u%s: los datos de un UNPACK cambiaron (byte %u de %u, %s, a VU %04x orden %02x)\n", w.index,
				w.copy ? " (copia)" : "", at, u.words * 4, spr ? "scratchpad" : "RAM", u.addr, u.cmd);
			fflush(stdout);
		}
	}
	else if (u.ns == 1 && size == u.words * 4 + 4) // 254 in the app: the word after the data too (split ones: the EE's buffer's word)
	{
		u32 ee_after;
		std::memcpy(&ee_after, data + u.words * 4, 4);
		if (ee_after != u.after)
		{
			s_upk_good = 0;
			const u64 nb = ++g_forja_upk_after_bad[u.at_end ? 1 : 0];
			if (nb <= 3)
			{
				printf("[cadena] cadena %u: la palabra después de un UNPACK (%s, orden %02x, %u palabras, a VU %04x): copia %08x, EE %08x\n",
					w.index, u.at_end ? "al final del pedazo" : "dentro del pedazo", u.cmd, u.words, u.addr, u.after, ee_after);
				fflush(stdout);
			}
		}
		else
		{
			g_forja_upk_good++;
			if (++s_upk_good >= 65536 && g_forja_cadena_mode.load(std::memory_order_relaxed) >= 3)
			{
				int zero = 0;
				if (g_forja_upk_go.compare_exchange_strong(zero, 1))
				{
					printf("[cadena] UNPACK desde la copia: 65.536 seguidos iguales (con la palabra de después) en la cadena %u: prendido\n", w.index);
					fflush(stdout);
				}
			}
		}
	}
}

static void ForjaCadenaExec(u32 addr, u32 top, u32 itop)
{
	CadWalk& w = s_cw;
	CadWalkUntil(1);
	if (!w.on)
		return;
	const u32 got[3] = {addr, top, itop};
	if (w.qe.empty())
	{
		CadBad(5, "un programa del EE que la cadena no tiene (dirección TOP ITOP)", got, got, 3);
		return;
	}
	const CadExec e = w.qe.front();
	w.qe.pop();
	const u32 want[3] = {e.addr, e.top, e.itop};
	if (std::memcmp(want, got, sizeof(want)) != 0)
	{
		CadBad(1, "programa (dirección TOP ITOP)", want, got, 3);
		return;
	}
	g_forja_cad_exec++;
	if (w.handoff) // 256 in the app: a full one in a walk whose programs may go as bits
		g_forja_prog_checked++;
}

static void ForjaCadenaMicro(u32 addr, const u8* data, u32 size)
{
	CadWalk& w = s_cw;
	CadWalkUntil(3);
	if (!w.on)
		return;
	const u32 got[2] = {addr, size};
	if (w.qm.empty())
	{
		CadBad(5, "un MPG del EE que la cadena no tiene (dirección bytes)", got, got, 2);
		return;
	}
	CadMpg& m = w.qm.front();
	const u32 want[2] = {(m.addr + m.done) & 0x3fff, std::min(size, m.bytes - m.done)};
	if (want[0] != got[0] || want[1] != got[1])
	{
		CadBad(2, "MPG (dirección bytes)", want, got, 2);
		return;
	}
	u32 at = 0;
	if (!CadSlicesEqual(m.s, m.ns, data, m.done, size, &at))
	{
		bool spr = false;
		for (u32 i = 0; i < m.ns; i++)
			spr |= m.s[i].spr;
		g_forja_cad_data_diff[spr ? 1 : 0]++;
	}
	m.done += size;
	if (m.done == m.bytes)
	{
		w.qm.pop();
		g_forja_cad_mpg++;
	}
}

static void ForjaCadenaRow(u32 col, const u32* data)
{
	CadWalk& w = s_cw;
	CadWalkUntil(2);
	if (!w.on)
		return;
	if (w.qr.empty())
	{
		CadBad(5, "un STROW/STCOL del EE que la cadena no tiene", data, data, 4);
		return;
	}
	const CadRow r = w.qr.front();
	w.qr.pop();
	if (r.col != col || std::memcmp(r.w, data, 16) != 0)
	{
		const u32 a[5] = {r.col, r.w[0], r.w[1], r.w[2], r.w[3]};
		const u32 b[5] = {col, data[0], data[1], data[2], data[3]};
		CadBad(3, "STROW/STCOL (columna fila)", a, b, 5);
		return;
	}
	g_forja_cad_rows++;
}

// 254 in the app, "UNPACK desde la copia": an unpack the walk has, run as MTVU_VIF_UNPACK runs the EE's (the same state: the 249-253
// checked each field against the EE's, and the data and the word after it against what the EE sent).
static void CadUpkRun(const CadUpk& u)
{
	alignas(16) static u8 s_tmp[4096 + 32];
	vifStruct& vif = vu1Thread.vif;
	VIFregisters& regs = vu1Thread.vifRegs;
	vif.tag.addr = u.addr;
	vif.tag.size = u.words;
	vif.tag.cmd = u.cmd;
	vif.cmd = static_cast<int>(u.cmd);
	vif.pass = 1;
	vif.cl = 0;
	vif.usn = static_cast<u8>(u.usn);
	vif.start_aligned = static_cast<u8>(u.sa);
	regs.cycle.cl = static_cast<u8>(u.cycle & 0xff);
	regs.cycle.wl = static_cast<u8>(u.cycle >> 8);
	regs.mode = u.mode;
	regs.num = u.num;
	regs.mask = u.mask;
	regs.top = u.top;
	regs.itop = u.itop;
	const u8* data = u.s[0].p;
	if (u.at_end) // the word after the data isn't the copy's next one: the piece's word 2
	{
		const u32 bytes = u.words * 4;
		std::memcpy(s_tmp, data, bytes);
		std::memcpy(s_tmp + bytes, &u.after, 4);
		data = s_tmp;
	}
	MTVU_Unpack(const_cast<u8*>(data), regs);
}

// 254 in the app: the EE's marker for the chain's next UNPACK.
// 257 in the app: bytes off..off+bytes of a code's data, from its slices (as CadSlicesEqual reads them).
static bool CadSlicesCopy(const CadSlice* s, u32 ns, u8* out, u32 off, u32 bytes)
{
	u32 pos = 0;
	for (u32 i = 0; i < ns && bytes; i++)
	{
		const u32 len = s[i].bytes;
		if (off >= pos + len)
		{
			pos += len;
			continue;
		}
		const u32 start = off - pos;
		const u32 n = std::min(len - start, bytes);
		std::memcpy(out, s[i].p + start, n);
		out += n;
		bytes -= n;
		off += n;
		pos += len;
	}
	return bytes == 0;
}

// 257 in the app, "MPG desde la copia": the chain's next MPG piece from the walk, checked against the EE's address and bytes (false: no
// walk or another piece; go 2 as for an unpack).
static bool ForjaCadenaMicroCopia(u32 addr, u8* out, u32 size)
{
	CadWalk& w = s_cw;
	w.handoff = true;
	if (w.on)
		CadWalkUntil(3);
	bool ok = w.on && w.copy && !w.qm.empty() && size <= 0x4000;
	if (ok)
	{
		CadMpg& m = w.qm.front();
		ok = ((m.addr + m.done) & 0x3fff) == addr && std::min(size, m.bytes - m.done) == size && CadSlicesCopy(m.s, m.ns, out, m.done, size);
		if (ok)
		{
			m.done += size;
			if (m.done == m.bytes)
				w.qm.pop();
			g_forja_mpg_run++;
			return true;
		}
	}
	if (++g_forja_mpg_lost <= 4)
	{
		printf("[cadena] cadena %u: un MPG desde la copia sin recorrido o distinto (dirección %x bytes %u en=%u cola=%u)\n", w.index, addr, size,
			w.on ? 1u : 0u, w.qm.size());
		fflush(stdout);
	}
	int one = 1;
	g_forja_upk_go.compare_exchange_strong(one, 2);
	return false;
}

// 259 in the app, "DIRECT desde la copia": the chain's next DIRECT from the walk. h: its words, top bit set if the EE sends it from here
// (else the EE sent it whole and it's only taken off the queue). Sent: its bytes go into PATH1's buffer, its GIF packets are read as a
// program's XGKICKs are, and its packet goes to the GS thread (one, for the EE's one notice). None or different: go 2 (the EE stops).
static void ForjaCadenaDirectCopia(u32 h)
{
	CadWalk& w = s_cw;
	const bool send = (h >> 31) != 0;
	const u32 words = h & 0x7fffffffu;
	w.handoff = true;
	if (w.on)
		CadWalkUntil(4);
	bool ok = w.on && w.copy && w.dq && !w.qd.empty();
	CadDirect d = {};
	if (ok)
	{
		d = w.qd.front();
		w.qd.pop();
		ok = d.words == words && d.ns <= 8;
	}
	if (!ok)
	{
		if (++g_forja_direct_lost <= 4)
		{
			printf("[cadena] cadena %u: un DIRECT desde la copia sin recorrido o distinto (palabras %u, recorrido %u, pedazos %u, en=%u cola=%u, %s)\n",
				w.index, words, d.words, d.ns, w.on ? 1u : 0u, w.qd.size(), send ? "para mandar" : "mandado entero");
			fflush(stdout);
		}
		int one = 1;
		g_forja_upk_go.compare_exchange_strong(one, 2);
		if (!send)
			return;
		d.ns = 0; // nothing to send: an empty packet keeps the GS thread's count right
	}
	if (!send)
	{
		g_forja_direct_skip++;
		return;
	}
	Gif_Path& p1 = gifUnit.gifPath[GIF_PATH_1];
	const u32 before = vu1Thread.mtvuInterrupts.load(std::memory_order_relaxed);
	u32 bytes = 0;
	for (u32 i = 0; i < d.ns; i++)
	{
		p1.CopyGSPacketData(const_cast<u8*>(d.s[i].p), d.s[i].bytes);
		bytes += d.s[i].bytes;
	}
	// Every GIF packet in it (ExecuteGSPacketMTVU stops at each EOP); one that doesn't end here is counted (it waits for more data,
	// as a program's would).
	for (u32 guard = 0; p1.curOffset < p1.curSize && guard < 65536; guard++)
	{
		const u32 at = p1.curOffset;
		p1.ExecuteGSPacketMTVU();
		if (p1.curOffset == at)
		{
			g_forja_direct_partial++;
			break;
		}
	}
	// 261 in the app: the packet still open (a tag's data or the packet's EOP still to come with the next DIRECT).
	g_forja_direct_open_vu = p1.curOffset < p1.curSize || !p1.gifTag.tag.EOP;
	p1.FinishGSPacketMTVU();
	vu1Thread.semaXGkick.Post(); // Tell MTGS a path1 packet is complete
	const u32 after = vu1Thread.mtvuInterrupts.load(std::memory_order_relaxed);
	if (after & ~before & (VU_Thread::InterruptFlagSignal | VU_Thread::InterruptFlagFinish | VU_Thread::InterruptFlagLabel))
		g_forja_direct_ad++;
	g_forja_direct_run++;
	g_forja_direct_bytes += bytes;
}

// 256 in the app, "Programas desde la copia": the chain's next program from the walk (false: none; go 2 as for an unpack).
static bool ForjaCadenaExecCopia(CadExec& out)
{
	CadWalk& w = s_cw;
	w.handoff = true;
	if (w.on && w.qe.empty()) // 290: one already queued needs no call
		CadWalkUntil(1);
	if (!w.on || w.qe.empty())
	{
		if (++g_forja_prog_lost <= 4)
		{
			printf("[cadena] cadena %u: un programa desde la copia sin recorrido (en=%u cola=%u)\n", w.index, w.on ? 1u : 0u, w.qe.size());
			fflush(stdout);
		}
		int one = 1;
		g_forja_upk_go.compare_exchange_strong(one, 2);
		return false;
	}
	out = w.qe.front();
	w.qe.pop();
	g_forja_prog_run++;
	return true;
}

static void ForjaCadenaUpkCopia()
{
	CadWalk& w = s_cw;
	w.handoff = true;
	if (w.on && w.qu.empty()) // 290
		CadWalkUntil(0);
	if (!w.on || !w.copy || w.qu.empty() || w.qu.front().ns != 1 || w.qu.front().words > 1024)
	{
		if (++g_forja_upk_lost <= 4)
		{
			printf("[cadena] cadena %u: un UNPACK desde la copia sin recorrido (en=%u copia=%u cola=%u)\n", w.index, w.on ? 1u : 0u,
				w.copy ? 1u : 0u, w.qu.size());
			fflush(stdout);
		}
		int one = 1;
		g_forja_upk_go.compare_exchange_strong(one, 2);
		if (w.on && !w.qu.empty())
			w.qu.pop();
		return;
	}
	CadUpkRun(w.qu.front()); // 290: from the queue itself, not a copy (CadUpkRun doesn't touch the queues)
	w.qu.pop();
	g_forja_upk_run++;
}
#endif

// Called on Saving/Loading states...
bool SaveStateBase::mtvuFreeze()
{
	if (!FreezeTag("MTVU"))
		return false;

#if defined(PCSX2_PS4)
	// 196 in the app: nothing from the VIF thread goes into the VU1's ring while it's saved or reset
	if (IsLoading())
		ForjaVifT::Discard();
	else
		ForjaVifT::FullDrain(5);
#endif
#if defined(PCSX2_PS4)
	// 344 in the app: nothing should be left in the ring here (PreLoadPrep waited for it); if anything wrote in it since, the thread goes
	// through it before its place is put back to 0 (this assert does nothing in the console's build).
	if (!IsSaving() && !vu1Thread.IsDone())
		vu1Thread.WaitVU();
#endif
	pxAssert(vu1Thread.IsDone());
	if (!IsSaving())
	{
		vu1Thread.Reset();
		vu1Thread.WriteCol(vif1);
		vu1Thread.WriteRow(vif1);
		// 419 in the app: not VU1.Micro and VU1.Mem. The state's own (vu1MicroMem.bin, vu1Memory.bin) are read after this, straight into the
		// memory both threads use, and what was queued here (the memory from before the load) went over them when GS.bin woke this thread.
		// Most games send their VU1 programs again all the time and nobody noticed; Crash Nitro Kart sends them once: its states stayed black.
		vu1Thread.WriteVIRegs(&VU1.VI[0]);
		vu1Thread.WriteVFRegs(&VU1.VF[0]);
	}
	for (size_t i = 0; i < 4; ++i)
	{
		unsigned int v = vu1Thread.vuCycles[i].load();
		Freeze(v);
	}

	u32 gsInterrupts = vu1Thread.mtvuInterrupts.load();
	Freeze(gsInterrupts);
	vu1Thread.mtvuInterrupts.store(gsInterrupts);
	u64 gsSignal = vu1Thread.gsSignal.load();
	Freeze(gsSignal);
	vu1Thread.gsSignal.store(gsSignal);
	u64 gsLabel = vu1Thread.gsLabel.load();
	Freeze(gsLabel);
	vu1Thread.gsLabel.store(gsLabel);

	Freeze(vu1Thread.vuCycleIdx);
	return IsOkay();
}

VU_Thread::VU_Thread()
{
	Reset();
}

VU_Thread::~VU_Thread()
{
	Close();
}

void VU_Thread::Open()
{
	if (IsOpen())
		return;

	Reset();
	semaEvent.Reset();
	m_shutdown_flag.store(false, std::memory_order_release);
	m_thread.SetStackSize(VMManager::EMU_THREAD_STACK_SIZE);
	m_thread.Start([this]() { ExecuteRingBuffer(); });
#if defined(PCSX2_PS4)
	if (orbis_stage)
		orbis_stage("VU1 thread started");
#endif
}

void VU_Thread::Close()
{
	if (!IsOpen())
		return;

	m_shutdown_flag.store(true, std::memory_order_release);
	semaEvent.NotifyOfWork();
	m_thread.Join();
}

void VU_Thread::Reset()
{
	vuCycleIdx = 0;
	m_ato_write_pos = 0;
	m_write_pos = 0;
	m_ato_read_pos = 0;
	m_read_pos = 0;
	m_cached_read_pos = 0; // vk-285-84
	m_defer_kicks = false;
	m_kick_pending = false;
	MTGS::s_forja_mtvu_pending = 0; // 248 in the app: the GS notices held for the old programs go with them
	s_cw.on = false; // 249 in the app: the chain being checked goes with the ring
	s_cw.handoff = s_cw.nocheck = false; // 254 in the app
	g_forja_upk_chain_prog = nullptr;
	g_forja_upk_chain_on = false;
	s_ev.pend = 0; // 255 in the app
	s_ev.progs = 0; // 256 in the app
	std::memset(s_ev.bits, 0, sizeof(s_ev.bits));
	s_ev.fbrst_sent = ~0u;
	m_orbis_batch = g_orbis_mtvu_batch.load(std::memory_order_relaxed) != 0; // vk-285-90
	m_orbis_ring_limit = OrbisRingLimitWords(buffer_size);
	ForjaSinEE::ReinicioVU(); // 344 in the app: nothing of its chains is left in the ring
	std::memset(&vif, 0, sizeof(vif));
	std::memset(&vifRegs, 0, sizeof(vifRegs));
	for (size_t i = 0; i < 4; ++i)
		vu1Thread.vuCycles[i] = 0;
	vu1Thread.mtvuInterrupts = 0;
#if defined(PCSX2_PS4)
	ParejoCero();
#endif
}

// 381 in the app, "VU1 ligero" (Gif_Unit.h)
void Gif_Path::ForjaFlushBatchMTVU()
{
	if (g_forja_pend_read)
	{
		readAmount.fetch_add(g_forja_pend_read, std::memory_order_acq_rel);
		g_forja_pend_read = 0;
	}
	if (const s32 n = g_forja_pend)
	{
		g_forja_pend = 0;
		vu1Thread.semaXGkick.Post(n);
	}
}

void VU_Thread::ExecuteRingBuffer()
{
#if defined(PCSX2_PS4_VM_BOOT)
	u32 cpu_sample_commands = 0;
#endif
	Threading::SetNameOfCurrentThread("MTVU");
#if defined(PCSX2_PS4_VM_BOOT)
	PS4ThreadAffinity::PinCurrentThread("VU1", 3);
#endif
	// 256 in the app, "Programas desde la copia": a program's run (MTVU_VU_EXECUTE's, with VU1.cycle, TOP, ITOP and vuFBRST set), also for
	// the programs a count marker brings from the walk. hist_pos: the ring position the history shows.
	bool forja_batch = false; // 381 in the app: inside a list's steps with "VU1 ligero": its programs' packets told in batches
	const auto forja_run_exec = [&](s32 addr, s32 hist_pos) {
					if (addr != -1)
						VU1.VI[REG_TPC].UL = addr & 0x7FF;
#if defined(PCSX2_PS4_VM_BOOT)
					// 379 in the app, "VU1 ligero": a program written by hand, without the history, the run lengths and the clocks around it.
					bool forja_hand_tried = false;
					if (g_forja_vu1_ligero.load(std::memory_order_relaxed) && !g_forja_direct_open_vu &&
						!g_orbis_vu1_dump_request.load(std::memory_order_relaxed)) [[likely]]
					{
						const u32 program = VU1.VI[REG_TPC].UL & 2047;
						if (!((g_forja_vu1_skip[program >> 5].load(std::memory_order_relaxed) >> (program & 31)) & 1)) [[likely]]
						{
							VU1.start_pc = VU1.VI[REG_TPC].UL << 3; // SetStartPC
							s_forja_vu1_ligero_pick = s_forja_vu1_ligero_pick * 1664525u + 1013904223u;
							const u32 pick = s_forja_vu1_ligero_pick >> 29; // one run in 8 timed, at random (208)
							const u64 t0 = pick == 0 ? __builtin_ia32_rdtsc() : 0;
							bool done = false;
							if (program == (0x5b0 / 8) && g_forja_vu1_mano.load(std::memory_order_relaxed) != 0)
							{
								forja_hand_tried = true;
								done = ForjaVU1Mano(vu1RunCycles, vifRegs.top);
							}
							else if ((program == (0x2120 / 8) || program == 0) && g_forja_vu1_mano_bully.load(std::memory_order_relaxed) != 0)
							{
								forja_hand_tried = true;
								done = ForjaVU1ManoBully(vu1RunCycles, vifRegs.top, vifRegs.itop, program * 8);
							}
							if (!done && g_forja_vu1_mano_shadow.load(std::memory_order_relaxed) != 0)
							{
								forja_hand_tried = true;
								done = ForjaVU1ManoShadow(vu1RunCycles, vifRegs.top, vifRegs.itop, program * 8);
							}
							if (done)
							{
								ForjaVU1Program& p = s_forja_vu1_programs[program];
								p.cycles += VU1.cycle;
								p.runs++;
								if (pick == 0)
								{
									const u64 t1 = __builtin_ia32_rdtsc();
									p.ticks += (t1 - t0) * 8;
									ForjaVU1ProgramsLog(t1);
								}
								if (forja_batch) [[likely]]
									gifUnit.gifPath[GIF_PATH_1].ForjaFinishBatchMTVU();
								else
								{
									gifUnit.gifPath[GIF_PATH_1].FinishGSPacketMTVU();
									semaXGkick.Post();
								}
								vuCycles[vuCycleIdx].store(VU1.cycle, std::memory_order_release);
								vuCycleIdx = (vuCycleIdx + 1) & 3;
								if (ForjaParejo::On())
									ParejoHecho();
								g_orbis_vu1_cycles.store(g_orbis_vu1_cycles.load(std::memory_order_relaxed) + VU1.cycle, std::memory_order_relaxed);
								g_orbis_vu1_runs.store(g_orbis_vu1_runs.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
								return;
							}
						}
					}
#endif
					// vk-285-80: the lighting program's count, checked before it runs.
					if (addr != -1 && (addr & 0x7ff) == (0xb0 >> 3))
					{
						const u32* mem = reinterpret_cast<const u32*>(VU1.Mem);
						const u32 top = vifRegs.top & 0x3ff;
						// vk-285-81: the program reads its count with ILWR.x vi03, 0(vi00): qword 0, whatever TOP is
						// (vk-285-80 misread it as TOP). A count of 0 makes the loop go round 32768 times (~1M cycles),
						// its stores sweeping all of VU1 memory.
						const u32 nloop = mem[0] & 0x7fff;
						g_orbis_vu1_b0_runs.store(g_orbis_vu1_b0_runs.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
						if ((nloop & 1) || nloop == 0)
						{
							g_orbis_vu1_b0_odd.store(g_orbis_vu1_b0_odd.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
							static u32 s_logged = 0;
							if (s_logged < 10)
							{
								s_logged++;
								printf("[vuodd] #%u MSCAL 00b0 top %03x itop %03x nloop %u (odd or 0) | q[0] %08x %08x %08x %08x | q[top] %08x %08x %08x %08x | "
									   "q[1a6] %08x %08x %08x %08x | last ring commands (oldest first):",
									s_logged, top, vifRegs.itop & 0x3ff, nloop, mem[0], mem[1], mem[2], mem[3], mem[top * 4], mem[top * 4 + 1],
									mem[top * 4 + 2], mem[top * 4 + 3], mem[0x1a6 * 4], mem[0x1a6 * 4 + 1], mem[0x1a6 * 4 + 2], mem[0x1a6 * 4 + 3]);
								OrbisPrintHist();
								printf("\n");
								fflush(stdout);
							}
						}
					}
					OrbisHist(1, addr == -1 ? 0xffffu : static_cast<u32>(addr & 0x7ff) * 8, vifRegs.top & 0x3ff, static_cast<u32>(hist_pos), 0);
					// vk-285-82: the state each run starts from, for the long-run log after it.
					const u32 orbis_start_tpc = (VU1.VI[REG_TPC].UL & 0x7ff) * 8;
					const u16 orbis_start_vi3 = VU1.VI[3].US[0], orbis_start_vi4 = VU1.VI[4].US[0];
					const u32 orbis_start_q0 = reinterpret_cast<const u32*>(VU1.Mem)[0];
#if defined(PCSX2_PS4_VM_BOOT)
					if (g_orbis_vu1_dump_request.load(std::memory_order_relaxed) == 2) [[unlikely]] // 478 in the app
						ForjaVU1RecordRun(orbis_start_tpc, vifRegs.top & 0x3ff, vifRegs.itop & 0x3ff);
#endif
					CpuVU1->SetStartPC(VU1.VI[REG_TPC].UL << 3);
#if defined(PCSX2_PS4_VM_BOOT)
					// 261 in the app: a program with a DIRECT's GIF packet still open in PATH1 (on the PS2 its XGKICK would wait for the rest):
					// counted, told once, and the copy stops for what's left of the game (the EE then sends every DIRECT whole).
					if (g_forja_direct_open_vu) [[unlikely]]
					{
						g_forja_direct_open_vu = false;
						if (++g_forja_direct_mixed <= 4)
						{
							printf("[cadena] un programa del VU1 con un paquete de un DIRECT abierto (%llu): se apaga la copia\n",
								static_cast<unsigned long long>(g_forja_direct_mixed));
							fflush(stdout);
						}
						int one = 1;
						g_forja_upk_go.compare_exchange_strong(one, 2);
					}
					// 208 in the app: the clock read on one run in 8, picked at random (a fixed one in 8 could keep landing on the same program
					// in a repeating list), its time counted 8 times. Two rdtsc a run were ~1-2 % of the VU1 thread at Shadow of the Colossus'
					// ~280,000 runs a second (the 207's samples: the instructions right after each rdtsc). The runs and cycles stay exact.
					alignas(64) static u32 s_forja_vu1_pick = 0x2545f491u; // the VU thread only (257: a line of its own)
					s_forja_vu1_pick = s_forja_vu1_pick * 1664525u + 1013904223u;
					const bool forja_timed = (s_forja_vu1_pick >> 29) == 0;
					const u64 forja_t0 = forja_timed ? __builtin_ia32_rdtsc() : 0;
#endif
#if defined(PCSX2_PS4_VM_BOOT)
					// Forja SX2 (compilation 44): the VU1 filter: a program the player left out doesn't run.
					const u32 forja_program = (orbis_start_tpc / 8) & 2047;
					if ((g_forja_vu1_skip[forja_program >> 5].load(std::memory_order_relaxed) >> (forja_program & 31)) & 1)
						g_forja_vu1_skipped_runs.fetch_add(1, std::memory_order_relaxed);
					// 235 in the app, "VU1 a mano" ([Forja] VU1AMano; ForjaVU1Mano.cpp): Shadow of the Colossus's program 0x05b0 by hand, or
					// compared with microVU. It checks the code at the addresses the run goes through; false: microVU as always.
					else if (!forja_hand_tried && forja_program == (0x5b0 / 8) && g_forja_vu1_mano.load(std::memory_order_relaxed) != 0 &&
							 ForjaVU1Mano(vu1RunCycles, vifRegs.top))
					{
					}
					// 347 in the app, "VU1 a mano (Bully)" ([Forja] VU1ManoBully; ForjaVU1Mano2120.cpp): the same for Bully's draws that start at
					// 0x2120 and at that microcode's own 0x0000.
					else if (!forja_hand_tried && (forja_program == (0x2120 / 8) || forja_program == 0) &&
							 g_forja_vu1_mano_bully.load(std::memory_order_relaxed) != 0 &&
							 ForjaVU1ManoBully(vu1RunCycles, vifRegs.top, vifRegs.itop, forja_program * 8))
					{
					}
					// 362 in the app, "VU1 a mano (Shadow)" ([Forja] VU1ManoShadow; ForjaVU1ManoShadow.cpp): the same for the rest of Shadow of
					// the Colossus's programs, by a table with their starts. Off, only the key is read.
					else if (!forja_hand_tried && g_forja_vu1_mano_shadow.load(std::memory_order_relaxed) != 0 &&
							 ForjaVU1ManoShadow(vu1RunCycles, vifRegs.top, vifRegs.itop, forja_program * 8))
					{
					}
					else
#endif
					{
						PS4_WORKER_SCOPE(VUExecute);
						CpuVU1->Execute(vu1RunCycles);
					}
#if defined(PCSX2_PS4_VM_BOOT)
					{
						ForjaVU1Program& program = s_forja_vu1_programs[(orbis_start_tpc / 8) & 2047];
						program.cycles += VU1.cycle;
						program.runs++;
						if (forja_timed) // 208 in the app
						{
							const u64 forja_t1 = __builtin_ia32_rdtsc();
							program.ticks += (forja_t1 - forja_t0) * 8;
							ForjaVU1ProgramsLog(forja_t1);
						}
					}
#endif
					if (forja_batch) // 381 in the app
						gifUnit.gifPath[GIF_PATH_1].ForjaFlushBatchMTVU();
					gifUnit.gifPath[GIF_PATH_1].FinishGSPacketMTVU();
					semaXGkick.Post(); // Tell MTGS a path1 packet is complete
					vuCycles[vuCycleIdx].store(VU1.cycle, std::memory_order_release);
					vuCycleIdx = (vuCycleIdx + 1) & 3;
#if defined(PCSX2_PS4)
					if (ForjaParejo::On())
						ParejoHecho();
#endif
					// vk-285-74: only this thread writes them, so no locked adds.
					g_orbis_vu1_cycles.store(g_orbis_vu1_cycles.load(std::memory_order_relaxed) + VU1.cycle, std::memory_order_relaxed);
					g_orbis_vu1_runs.store(g_orbis_vu1_runs.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
					{
						// vk-285-77: the run's length (the GS thread reads and resets these once a second).
						const u64 c = VU1.cycle;
						const int b = c < 1024 ? 0 : c < 4096 ? 1 : c < 16384 ? 2 : c < 65536 ? 3 : c < 262144 ? 4 :
							c < 1048576 ? 5 : c < 2900000 ? 6 : 7;
						g_orbis_vu1_run_hist[b].store(g_orbis_vu1_run_hist[b].load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
						const u32 c32 = static_cast<u32>(std::min<u64>(c, 0xffffffffu));
						if (c32 > g_orbis_vu1_run_max.load(std::memory_order_relaxed))
							g_orbis_vu1_run_max.store(c32, std::memory_order_relaxed);
						if (b >= 6)
						{
							// vk-285-82: every run of 1M cycles or more, the first 40 of a launch: where and with what it
							// started (a continuation starts at its TPC with the VI registers the last run left).
							static u32 s_long_logged = 0;
							if (s_long_logged < 40)
							{
								s_long_logged++;
								printf("[vulong] #%u %s %04x -> stop %04x, %llu cycles | at start: vi03 %04x vi04 %04x q0.x %08x top %03x | at stop: vi03 %04x vi04 %04x\n",
									s_long_logged, addr == -1 ? "MSCNT from" : "MSCAL", orbis_start_tpc, VU1.VI[REG_TPC].UL * 8,
									static_cast<unsigned long long>(c), orbis_start_vi3, orbis_start_vi4, orbis_start_q0, vifRegs.top & 0x3ff,
									VU1.VI[3].US[0], VU1.VI[4].US[0]);
								fflush(stdout);
							}
							g_orbis_vu1_long_pc.store(addr == -1 ? 0xffffu : static_cast<u32>(addr & 0x7ff) * 8, std::memory_order_relaxed);
							g_orbis_vu1_long_top.store(vifRegs.top, std::memory_order_relaxed);
							g_orbis_vu1_long_tpc.store(VU1.VI[REG_TPC].UL * 8, std::memory_order_relaxed);
						}
						if (b == 7)
						{
							// vk-285-78: a run that used the whole budget: its VI registers and the qwords the
							// program reads its count from (0, TOP, 0x1a6: Shadow of the Colossus's lighting program
							// copies qword 0 to 0x1a6 and reads NLOOP at TOP), the first 12 of a launch, then one
							// every ~5 s. Needs proper testing.
							static u32 s_logged = 0;
							static u64 s_last = 0;
							const u64 now = __builtin_ia32_rdtsc();
							if (s_logged < 12 || now - s_last > 5ull * 1600000000ull)
							{
								s_logged++;
								s_last = now;
								const u32* mem = reinterpret_cast<const u32*>(VU1.Mem);
								const auto q = [mem](u32 qw, char* out, size_t n) {
									const u32 i = (qw & 0x3ff) * 4;
									snprintf(out, n, "%08x %08x %08x %08x", mem[i], mem[i + 1], mem[i + 2], mem[i + 3]);
								};
								char q0[40], qt[40], qb[40];
								q(0, q0, sizeof(q0));
								q(vifRegs.top, qt, sizeof(qt));
								q(0x1a6, qb, sizeof(qb));
								printf("[vurunaway] start %04x stop %04x top %03x itop %03x | vi1-15:", addr == -1 ? 0xffffu :
									static_cast<u32>(addr & 0x7ff) * 8, VU1.VI[REG_TPC].UL * 8, vifRegs.top, vifRegs.itop);
								for (int i = 1; i < 16; i++)
									printf(" %04x", VU1.VI[i].US[0]);
								printf(" | q[0] %s | q[top] %s | q[1a6] %s\n", q0, qt, qb);
								fflush(stdout);
							}
						}
					}
					if (g_orbis_vu1_dump_request.load(std::memory_order_relaxed) == 1) [[unlikely]]
					{
						g_orbis_vu1_dump_request.store(0, std::memory_order_relaxed);
						OrbisVU1Dump();
					}
	};

	// 395 in the app: MTVU_FORJA_TRAMO's steps in a function of their own (as a case of the ring's loop, its registers went to the stack and
	// back at each step: ~80,000 steps a frame in Shadow of the Colossus).
	const auto forja_tramo = [&]() __attribute__((noinline)) {
		using namespace ForjaTramos;
		const u32 k = Read();
		const Paso* p = ForjaSinEE::Pasos(k) + Read();
		const Paso* const end = p + Read();
		u32 cycle = buffer[m_read_pos] & 0xffff; // cl | wl << 8
		vifRegs.cycle.cl = static_cast<u8>(cycle & 0xff);
		vifRegs.cycle.wl = static_cast<u8>(cycle >> 8);
		m_read_pos++;
		vifRegs.mask = Read();
		vuFBRST = Read();
		const u32* const copia = ForjaSinEE::CopiaDe(k);
		const u32* const aparte = ForjaSinEE::AparteDe(k);
		OrbisHist(5, k, static_cast<u32>(end - p), 0, 0);
		// Its bytes: the copy's or the side area's by the ref's top bit, which stays in it (so the side area is taken from 2^31 words before).
		const uptr sitios[2] = {reinterpret_cast<uptr>(copia), reinterpret_cast<uptr>(aparte) - (static_cast<uptr>(REF_APARTE) << 2)};
		const auto dato = [&sitios](u32 ref) { return reinterpret_cast<const u32*>(sitios[ref >> 31] + (static_cast<uptr>(ref) << 2)); };
		// The copy thread writes the copy past the caches: each step's data is a read from memory. Asked for some steps ahead (about two
		// programs), so those reads go on while the programs before them run.
		constexpr s32 kAntes = 6;
		const auto pide = [&dato](const Paso& q) {
			if (const u32 d = q.d) // 399: 0 when it has none
			{
				const u32* const w = dato(q.b);
				__builtin_prefetch(w);
				__builtin_prefetch(w + (d >> 16)); // where its next line may start
			}
		};
		// 582 in the app, "Pasos del VU1 pedidos antes": those are an UNPACK's first two lines, and 2 in 5 lines are in the ones of 129 bytes to 448
		// (Battlefield 2's vertices). The copy has them one after another: from where the last step's asking ended to this one's start is what was
		// left of the one before, so every line is asked for, and only once.
		const bool todo = g_forja_vu1_pide.load(std::memory_order_relaxed) != 0;
		uptr pedido = 0; // the first line not asked for
		const auto pide_todo = [&dato, &pedido](const Paso& q) {
			if (const u32 d = q.d)
			{
				const uptr w = reinterpret_cast<uptr>(dato(q.b));
				uptr en = pedido;
				if (w + 64 - en > 12 * 64) // somewhere else (the side area, or the copy again)
					en = w & ~static_cast<uptr>(63);
				for (const uptr fin = w + (static_cast<uptr>(d >> 16) << 2); en <= fin; en += 64)
					__builtin_prefetch(reinterpret_cast<const void*>(en));
				pedido = en;
			}
		};
		const bool ligero = g_forja_vu1_ligero.load(std::memory_order_relaxed) != 0; // 379 in the app
		const u32 numero = ligero ? PASO_NUMERO : 0; // 399: number 0 has no routine: every step goes below
		const uptr mem = reinterpret_cast<uptr>(VU1.Mem);
		u32 lentos = 0;
		forja_batch = ligero;
		for (s32 i = 0; i < kAntes && i < end - p; i++)
		{
			if (todo)
				pide_todo(p[i]);
			else
				pide(p[i]);
		}
		// 399: in one tramo out of 16, one of its UNPACKs is looked for as dVifUnpack does too.
		const Paso* prueba = nullptr;
		s_forja_upk_pasos += static_cast<u64>(end - p);
		if ((++s_forja_upk_tramos & 15) == 0 && end != p)
			prueba = p + (s_forja_upk_tramos >> 4) % static_cast<u32>(end - p);
		const Paso* const pide_fin = end - p > kAntes ? end - kAntes : p;
		for (; p != end; ++p)
		{
			if (p < pide_fin)
			{
				if (todo) // 582 in the app
				{
					// The steps come from memory too: their line, some more ahead (a prefetch past the list's end is harmless).
					__builtin_prefetch(p + kAntes + 12);
					__builtin_prefetch(&g_forja_upk_code[p[kAntes].d & numero]);
					pide_todo(p[kAntes]);
				}
				else
					pide(p[kAntes]);
			}
			const u32 a = p->a;
			// 379 in the app, "VU1 ligero": an UNPACK straight to its routine. 399: by its number (Vif_Dynarec.h); any other step has none.
			if (const u32 code = g_forja_upk_code[p->d & numero]) [[likely]]
			{
				if (p == prueba) [[unlikely]]
				{
					if (!ForjaUpkCheck(a, cycle & 0xff, cycle >> 8, vifRegs.mask, code) || (a & 7) != PASO_UNPACK)
					{
						s_forja_upk_wrong++;
						g_forja_vu1_ligero.store(0, std::memory_order_relaxed); // the usual way from the next run on
					}
					s_forja_upk_checked++;
				}
				reinterpret_cast<nVifrecCall>(g_forja_upk_base + code)(mem + ((a << 1) & 0x3ff0), reinterpret_cast<uptr>(dato(p->b)));
				continue;
			}
			if ((a & 7) == PASO_UNPACK)
			{
				const PasoUnpack u = LeeUnpack(*p);
				vif.tag.addr = u.addr << 4;
				vif.tag.size = u.words;
				vif.tag.cmd = u.cmd;
				vif.cmd = static_cast<int>(u.cmd);
				vif.pass = 1;
				vif.cl = 0;
				vif.usn = static_cast<u8>(u.usn);
				vif.start_aligned = static_cast<u8>(u.sa);
				vifRegs.mode = u.mode;
				vifRegs.num = u.num;
				vifRegs.top = u.top;
				vifRegs.itop = u.itop;
				MTVU_Unpack(const_cast<u32*>(dato(u.ref)), vifRegs);
				if (ligero && newVifDynaRec) // 379 in the app
				{
					ForjaUpkLearn(p->d & numero, a, cycle & 0xff, cycle >> 8, vifRegs.mask);
					lentos++;
				}
				continue;
			}
			switch (a & 7)
			{
				case PASO_ESTADO:
					cycle = a >> 16;
					vifRegs.cycle.cl = static_cast<u8>(cycle & 0xff);
					vifRegs.cycle.wl = static_cast<u8>(cycle >> 8);
					vifRegs.mask = p->b;
					break;
				case PASO_PROGRAMA:
					VU1.cycle = 0;
					vifRegs.top = p->b & 0xffff;
					vifRegs.itop = p->b >> 16;
					forja_run_exec((a & 8) ? -1 : static_cast<s32>(a >> 4), m_read_pos);
					break;
				case PASO_MPG: // as MTVU_VU_WRITE_MICRO
				{
					const u32 addr = a >> 3, bytes = p->c;
					const u32* const d = dato(p->b);
					if (!bytes || addr + bytes > 0x4000)
						break;
					g_forja_mpg_total++;
					if (g_forja_vu1_ahorro.load(std::memory_order_relaxed) && std::memcmp(&VU1.Micro[addr], d, bytes) == 0)
					{
						g_forja_mpg_same++;
						break;
					}
					CpuVU1->Clear(addr, bytes);
					std::memcpy(&VU1.Micro[addr], d, bytes);
					break;
				}
				case PASO_FILA:
					std::memcpy((a & 8) ? &vif.MaskCol : &vif.MaskRow, dato(p->b), 16);
					break;
				default:
					ForjaSinEE::Mal(a);
					break;
			}
		}
		s_forja_upk_slow += lentos;
		forja_batch = false; // 381 in the app
		gifUnit.gifPath[GIF_PATH_1].ForjaFlushBatchMTVU();
	};

	for (;;)
	{
		{
			PS4_WORKER_SCOPE(VUIdle);
			const unsigned long long t0 = __builtin_ia32_rdtsc(); // eerec-281
			g_orbis_vu_waiting.store(1, std::memory_order_relaxed); // vk-285-29
#if defined(PCSX2_PS4_VM_BOOT)
			PS4ThreadCPUMetrics::Sample(PS4ThreadCPUMetrics::Role::VU1);
			// Forja SX2: a game's profile can move the VU1 (the L3+R3 menu's Núcleos row).
			PS4ThreadAffinity::RepinIfPlanChanged("VU1", 3);
#endif
			if (g_orbis_mtvu_spin.load(std::memory_order_relaxed)) // vk-285-84
				semaEvent.WaitForWorkWithSpin();
			else
				semaEvent.WaitForWork();
			g_orbis_vu_waiting.store(0, std::memory_order_relaxed);
			g_orbis_vu_idle_ticks += __builtin_ia32_rdtsc() - t0;
			OrbisCpuSample(2); // eerec-285
			OrbisVUProfStart(); // vk-285-29
		}
		if (m_shutdown_flag.load(std::memory_order_acquire))
			break;

		while (m_ato_read_pos.load(std::memory_order_relaxed) != GetWritePos())
		{
			u32 tag = Read();
#if defined(PCSX2_PS4_VM_BOOT)
			// (AI-assisted) Avoid a clock check for every VU command in a busy ring.
			if ((++cpu_sample_commands & 255) == 0)
			{
				PS4ThreadCPUMetrics::Sample(PS4ThreadCPUMetrics::Role::VU1);
				// Forja SX2: in heavy scenes the ring never empties, so the check above the wait is not reached for minutes:
				// with Plan B picked in play the VU1 stayed on core 3, where the GS had just moved (2026-10-16, Tales).
				PS4ThreadAffinity::RepinIfPlanChanged("VU1", 3);
			}
#endif
			switch (tag)
			{
				case MTVU_VU_EXECUTE:
				{
					VU1.cycle = 0;
					s32 addr = Read();
					vifRegs.top = Read();
					vifRegs.itop = Read();
					vuFBRST = Read();
					if (s_cw.on) // 249 in the app, "Cadena en bruto" (check)
						ForjaCadenaExec(static_cast<u32>(addr), vifRegs.top, vifRegs.itop);
					forja_run_exec(addr, m_read_pos - 5); // 256 in the app: the run (forja_run_exec, at the top), shared with the programs from the copy
					break;
				}
				case MTVU_FORJA_MPG_COPIA: // 257 in the app, "MPG desde la copia": as MTVU_VU_WRITE_MICRO, the bytes from the walk
				{
					const u32 vu_micro_addr = Read();
					const u32 size = Read();
					OrbisHist(4, vu_micro_addr, size, 0, 0);
					alignas(16) static u8 s_mpg[0x4000];
					if (!ForjaCadenaMicroCopia(vu_micro_addr, s_mpg, size) || vu_micro_addr + size > 0x4000)
						break;
					g_forja_mpg_total++;
					if (g_forja_vu1_ahorro.load(std::memory_order_relaxed) && std::memcmp(&VU1.Micro[vu_micro_addr], s_mpg, size) == 0)
					{
						g_forja_mpg_same++;
						break;
					}
					CpuVU1->Clear(vu_micro_addr, size);
					std::memcpy(&VU1.Micro[vu_micro_addr], s_mpg, size);
					break;
				}
				case MTVU_FORJA_DIRECT_COPIA: // 259 in the app, "DIRECT desde la copia"
				{
					const u32 h = Read();
					OrbisHist(5, h, 0, 0, 0);
					ForjaCadenaDirectCopia(h);
					break;
				}
				case MTVU_FORJA_SUELTA: // 344 in the app, "Cadena sin el EE"
				{
					const u32 k = Read();
					const u32 seq = Read();
					ForjaSinEE::FinVU(k, seq, Read());
					break;
				}
				case MTVU_FORJA_TRAMO: // 344 in the app: each step as the EE's command would have been (same state, same calls), from the copy
					forja_tramo();
					break;
				case MTVU_VU_WRITE_MICRO:
				{
					u32 vu_micro_addr = Read();
					u32 size = Read();
					OrbisHist(4, vu_micro_addr, size, 0, 0); // vk-285-80
					if (s_cw.on) // 249 in the app
						ForjaCadenaMicro(vu_micro_addr, reinterpret_cast<const u8*>(&buffer[m_read_pos]), size);
					// 152 in the app ("Ahorro del VU1"): God of War II uploads microcode ~3,400 times a second (vm-eediag, 2026-11-20). Each
					// Clear empties the quick table and the pipeline state, and the next runs search the programs again (bcmp, mVUcompileJIT).
					// Bytes equal to what is there change nothing: the translated programs stay right, as if no upload had come.
					g_forja_mpg_total++;
					if (g_forja_vu1_ahorro.load(std::memory_order_relaxed) && size &&
						std::memcmp(&VU1.Micro[vu_micro_addr], &buffer[m_read_pos], size) == 0)
					{
						m_read_pos += size_u32(size);
						g_forja_mpg_same++;
						break;
					}
					CpuVU1->Clear(vu_micro_addr, size);
					Read(&VU1.Micro[vu_micro_addr], size);
					break;
				}
				case MTVU_VU_WRITE_DATA:
				{
					u32 vu_data_addr = Read();
					u32 size = Read();
					OrbisHist(3, vu_data_addr >> 4, size, 0, 0); // vk-285-80
					g_forja_cad_other += s_cw.on; // 249 in the app: not from the VIF1 (counted)
					Read(&VU1.Mem[vu_data_addr], size);
					break;
				}
				case MTVU_VU_WRITE_VIREGS:
					OrbisHist(5, 0, 0, 0, 0); // vk-285-80
					g_forja_cad_other += s_cw.on; // 249 in the app
					Read(&VU1.VI, size_u32(32));
					break;
				case MTVU_VU_WRITE_VFREGS:
					OrbisHist(5, 1, 0, 0, 0); // vk-285-80
					g_forja_cad_other += s_cw.on; // 249 in the app
					Read(&VU1.VF, size_u32(4*32));
					break;
				case MTVU_VIF_WRITE_COL:
					if (s_cw.on) // 249 in the app
						ForjaCadenaRow(1, &buffer[m_read_pos]);
					Read(&vif.MaskCol, sizeof(vif.MaskCol));
					break;
				case MTVU_VIF_WRITE_ROW:
					if (s_cw.on) // 249 in the app
						ForjaCadenaRow(0, &buffer[m_read_pos]);
					Read(&vif.MaskRow, sizeof(vif.MaskRow));
					break;
				case MTVU_VIF_UNPACK:
				{
					u32 vif_copy_size = static_cast<u32>((uptr)&vif.StructEnd - (uptr)&vif.tag);
					Read(&vif.tag, vif_copy_size);
					ReadRegs(&vifRegs);
					u32 size = Read();
					OrbisHist(2, (vif.tag.addr >> 4) & 0x3ff, vif.tag.cmd & 0xff, vifRegs.num, size); // vk-285-80
					if (s_cw.on) // 249 in the app
						ForjaCadenaUnpack(vif, vifRegs, reinterpret_cast<const u8*>(&buffer[m_read_pos]), size);
					MTVU_Unpack(&buffer[m_read_pos], vifRegs);
					m_read_pos += size_u32(size);
					break;
				}
				case MTVU_VIF1_TRAMO: // 167 in the app, "VIF en tramos"
				{
					if (s_cw.on) // 249 in the app: another way of the VIF1's (main.cpp leaves the check off with it)
						CadBad(7, "llegó un tramo del VIF");
					const u32 words = Read();
					ForjaTramoState s;
					s.cycle = Read();
					s.mode = Read();
					s.mask = Read();
					s.tops = Read();
					s.base = Read();
					const u32 packet = Read();
					ForjaVif1TramoRun(&buffer[m_read_pos], words, s, packet, vif, vifRegs);
					m_read_pos += words + 1;
					break;
				}
				case MTVU_VIF_UNPACK_PTR: // 175 in the app, "VIF sin copia": straight from the game's RAM
				{
					if (s_cw.on) // 249 in the app
						CadBad(7, "llegó un UNPACK sin copia");
					u32 vif_copy_size = static_cast<u32>((uptr)&vif.StructEnd - (uptr)&vif.tag);
					Read(&vif.tag, vif_copy_size);
					ReadRegs(&vifRegs);
					Read(); // the size (the unpack knows its own)
					const u32 lo = Read();
					const u32 hi = Read();
					MTVU_Unpack(reinterpret_cast<void*>(static_cast<uptr>(lo) | (static_cast<uptr>(hi) << 32)), vifRegs);
					g_forja_vif_nocopy_ptr.store(g_forja_vif_nocopy_ptr.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
					break;
				}
				case MTVU_VIF_UNPACK_CHECK: // 175 in the app: the copy against the game's RAM now, then the copy unpacked
				{
					if (s_cw.on) // 249 in the app
						CadBad(7, "llegó un UNPACK sin copia comprobado");
					u32 vif_copy_size = static_cast<u32>((uptr)&vif.StructEnd - (uptr)&vif.tag);
					Read(&vif.tag, vif_copy_size);
					ReadRegs(&vifRegs);
					const u32 size = Read();
					const u32* copy = &buffer[m_read_pos];
					m_read_pos += size_u32(size);
					const u32 lo = Read();
					const u32 hi = Read();
					const u8* live = reinterpret_cast<const u8*>(static_cast<uptr>(lo) | (static_cast<uptr>(hi) << 32));
					const bool sampled = Read() != 0; // 176 in the app
					// The unpack's own bytes: VifUnpack is given 4 more (the word after them, which an unpack may read).
					ForjaVifNoCopyChecked(reinterpret_cast<const u8*>(copy), live, size >= 4 ? size - 4 : size, sampled);
					MTVU_Unpack(const_cast<u32*>(copy), vifRegs);
					break;
				}
				case MTVU_FORJA_CADENA: // 249 in the app, "Cadena en bruto" (check)
					ForjaCadenaBegin(&buffer[m_read_pos]);
					m_read_pos += kCadBeginWords;
					break;
				case MTVU_FORJA_CADENA_FIN: // 249 in the app
					ForjaCadenaEnd(&buffer[m_read_pos]);
					m_read_pos += kCadEndWords;
					break;
				case MTVU_FORJA_UPK_COPIA: // 254 in the app, "UNPACK desde la copia" (255: how many, in one marker)
				{
					// 256 in the app: the top bit says the programs' bits follow (1 a program, 0 an unpack); copied before the walk runs.
					// 258: bit 30 (without bits) says the last one is a program, sent right away.
					const u32 h = Read();
					const u32 n = std::min<u32>(h & 0x3fffffffu, 1024u);
					u32 bits[32];
					const u32 nb = (h >> 31) ? (n + 31) >> 5 : 0;
					const u32 last_prog = (!(h >> 31) && ((h >> 30) & 1) && n) ? n - 1 : ~0u;
					for (u32 i = 0; i < nb; i++)
						bits[i] = Read();
					for (u32 i = 0; i < n; i++)
					{
						if (i == last_prog || (nb && ((bits[i >> 5] >> (i & 31)) & 1)))
						{
							CadExec e;
							if (!ForjaCadenaExecCopia(e))
								continue;
							VU1.cycle = 0;
							vifRegs.top = e.top;
							vifRegs.itop = e.itop;
							forja_run_exec(static_cast<s32>(e.addr), m_read_pos);
						}
						else
							ForjaCadenaUpkCopia();
					}
					break;
				}
				case MTVU_NULL_PACKET:
					m_orbis_rlaps++; // vk-285-93
					OrbisHist(6, static_cast<u32>(m_read_pos - 1), m_orbis_rlaps, 0, 0);
					m_read_pos = 0;
					break;
				default:
					// vk-285-93: was jNO_DEFAULT (a bad command jumped through the switch's table into the
					// weeds; vk-285-92's crashes at 6x). Now a report, then a stop.
					OrbisBadCommand(tag);
			}

			CommitReadPos();
		}
	}

	semaEvent.Kill();
}


// Should only be called by ReserveSpace()
__ri void VU_Thread::WaitOnSize(s32 size)
{
	// PS5 port (vk-285-9): every ReserveSpace comes through here, so test for room first; the [load]
	// timer (two rdtsc) and the profiler's wait scope (two locked ops) cost ~2% of the EE thread at a
	// fight's peak when they ran for every packet (vk-285-8 profile). Same conditions as the loop.
	// vk-285-84: first against the last read position this thread loaded (see m_cached_read_pos in
	// MTVU.h: an old value only under-states the room), then the shared one.
	{
		const s32 readPos = m_cached_read_pos;
		if (readPos <= m_write_pos || readPos > m_write_pos + size + _4kb)
			return;
	}
	{
		const s32 readPos = GetReadPos();
		m_cached_read_pos = readPos;
		if (readPos <= m_write_pos || readPos > m_write_pos + size + _4kb)
			return;
	}
	MTGS::ForjaFlushMtvuIf(2); // 248 in the app: before waiting for the VU thread (it may wait for the GS thread)
	MTGS::ForjaWakeForVu(); // 699 in the app
	struct OrbisRingTimer { unsigned long long t0 = __builtin_ia32_rdtsc(); ~OrbisRingTimer() { g_orbis_ee_vuring_ticks += __builtin_ia32_rdtsc() - t0; } } orbis_ring_timer; // eerec-281
	OrbisEEWaitScope orbis_wait; // vk-285-8
	for (;;)
	{
		s32 readPos = GetReadPos();
		m_cached_read_pos = readPos; // vk-285-84
		if (readPos <= m_write_pos)
			break; // MTVU is reading in back of write_pos
		// FIXME greg: there is a bug somewhere in the queue pointer
		// management. It creates a deadlock/corruption in SotC intro (before
		// the first menu). I added a 4KB safety net which seem to avoid to
		// trigger the bug.
		// Note: a wait lock instead of a yield also helps to avoid the bug.
		if (readPos > m_write_pos + size + _4kb)
			break; // Enough free front space
		{          // Let MTVU run to free up buffer space
			KickStart();
			// Locking might trigger a full flush of the ring buffer. Yield
			// will be more aggressive, and only flush the minimal size.
			// Performance will be smoother but it will consume extra CPU cycle
			// on the EE thread (not an issue on 4 cores).
			std::this_thread::yield();
		}
	}
}

// PS5 port (vk-285-93): the wrap's missing wait. Ring positions don't say which lap they're in, and the
// checks above take a read position at or behind the write position as "the VU thread is behind, in this
// lap". That's wrong for one value: a read position of 0 when the write position goes back to 0. The VU
// thread then stands at the start of the lap just written (on its first packet, whose end it hasn't stored
// yet), with the whole lap unread, and both sides see an empty ring: WaitOnSize finds room at 0 and the new
// lap's first packets go over the old lap's; the VU thread, done with its packet, reads on at the new lap's
// data. It happens when the ring runs full (the EE a lap ahead, waiting in WaitOnSize), which is SotC's
// heavy view at 6x (vuring 100..300 ms a second): when the VU thread wraps, the EE is only the 4K-word
// safety margin from its own wrap, and a VU1 program at the lap's start (it may wait for the GS thread in its
// XGKICK) can outlast the EE's writing of those 16 KB. Both of vk-285-92's crashes read their bad command at position 5,
// right after a 5-word MTVU_VU_EXECUTE at 0. (Upstream's "FIXME greg" above is likely this bug; its 4 KB
// net only narrows the window.)
// So before the write position goes back to 0, wait for the read position to be past this lap's first
// packet and not past the NULL packet at null_pos (still in this lap: a lap cut shorter by OrbisMTVURingKB
// can leave the VU thread in the one before, beyond null_pos). The VU thread can't be at 0 again until it
// follows that NULL packet, which it can't see before the new write position is stored.
void VU_Thread::OrbisWaitLapStart(s32 null_pos)
{
	s32 readPos = GetReadPos();
	if (readPos != 0 && readPos <= null_pos) [[likely]]
		return;
	m_orbis_lap_waits++;
	MTGS::ForjaFlushMtvuIf(2); // 248 in the app
	MTGS::ForjaWakeForVu(); // 699 in the app
	struct OrbisRingTimer { unsigned long long t0 = __builtin_ia32_rdtsc(); ~OrbisRingTimer() { g_orbis_ee_vuring_ticks += __builtin_ia32_rdtsc() - t0; } } orbis_ring_timer;
	OrbisEEWaitScope orbis_wait;
	do
	{
		KickStart();
		std::this_thread::yield();
		readPos = GetReadPos();
	} while (readPos == 0 || readPos > null_pos);
	m_cached_read_pos = readPos;
}

// PS5 port (vk-285-93): a ring command the VU thread doesn't know. A report on boot.log (the command, where,
// both positions, the laps each side went round, the ring's words around it, and the last 24 commands run),
// then a stop: carrying on would leave the GS thread waiting for XGKICKs of programs never run.
void VU_Thread::OrbisBadCommand(u32 tag)
{
	const s32 pos = m_read_pos - 1;
	printf("[mtvubad] unknown ring command %08x at %d | read pos %d (stored %d), write pos stored %d (EE's own %d), limit %d words | "
		   "VU thread laps %u, EE wraps %llu, EE lap-start waits %llu\n",
		tag, pos, m_read_pos, m_ato_read_pos.load(std::memory_order_relaxed), m_ato_write_pos.load(std::memory_order_relaxed),
		m_write_pos, m_orbis_ring_limit, m_orbis_rlaps, static_cast<unsigned long long>(m_orbis_wraps),
		static_cast<unsigned long long>(m_orbis_lap_waits));
	const s32 from = std::max<s32>(0, pos - 24), to = std::min<s32>(buffer_size, pos + 40);
	printf("[mtvubad] ring words %d..%d:", from, to - 1);
	for (s32 i = from; i < to; i++)
		printf(i == pos ? " <%08x>" : " %08x", buffer[i]);
	printf("\n[mtvubad] last ring commands run (oldest first):");
	OrbisPrintHist();
	printf("\n");
	fflush(stdout);
	__builtin_trap();
}

// Makes sure theres enough room in the ring buffer
// to write a continuous 'size * sizeof(u32)' bytes
void VU_Thread::ReserveSpace(s32 size)
{
#if defined(PCSX2_PS4)
	if (!ForjaVifT::OnThread() && ForjaVifT::Pending()) // 195 in the app: the EE writes the ring only after the VIF thread's queue
		ForjaVifT::FullDrain(6);
	if (s_ev.pend && !ForjaVifT::OnThread()) // 255 in the app: the markers counted so far go first, in the same room
	{
		const u32 n = s_ev.pend, nb = s_ev.progs ? (n + 31) >> 5 : 0; // 256: and the programs' bits
		s_ev.pend = 0;
		s_ev.progs = 0;
		g_forja_upk_marks++;
		ReserveSpace(size + 2 + static_cast<s32>(nb));
		Write(MTVU_FORJA_UPK_COPIA);
		Write(n | (nb ? 0x80000000u : 0u));
		for (u32 i = 0; i < nb; i++)
		{
			Write(s_ev.bits[i]);
			s_ev.bits[i] = 0;
		}
		return;
	}
#endif
	pxAssert(m_write_pos < buffer_size);
	pxAssert(size < buffer_size);
	pxAssert(size > 0);

	if (m_write_pos + size > (m_orbis_ring_limit - 1)) // vk-285-90: was buffer_size
	{
		WaitOnSize(1); // Size of MTVU_NULL_PACKET
		Write(MTVU_NULL_PACKET);
		// vk-285-93: not before the VU thread has left this lap's first packet (see OrbisWaitLapStart).
		OrbisWaitLapStart(m_write_pos - 1);
		// Reset local write pointer/position
		m_write_pos = 0;
		CommitWritePos();
		m_orbis_wraps++;
		// vk-285-84: a fresh read position for the new lap (the cached one is only ever older).
		m_cached_read_pos = GetReadPos();
		// vk-285-90: the next lap's length. The VU thread may still be reading the last lap past a new,
		// shorter limit: it wraps at the NULL packet above, and WaitOnSize sees it as ahead (room enough).
		m_orbis_ring_limit = OrbisRingLimitWords(buffer_size);
	}

	WaitOnSize(size);

	// PS5 port (vk-285-99): the ring's lines 1 KB past this packet's end, asked for with write intent. Each
	// was last touched a 16 MB lap ago and is long out of the caches, so the packets' stores (~0.9 GB/s of
	// them in Shadow of the Colossus's heavy view) each waited on a read from memory in the store queue, and
	// every load that had to wait for an older store (see VifUnpack) waited on those. Needs proper testing.
	if (g_orbis_pfw.load(std::memory_order_relaxed)) // vk-285-100: flags/nopfw turns these off, live
	{
		constexpr s32 ahead = 256; // u32s: the lines this packet's span will be 1 KB on
		const s32 to = std::min<s32>(m_write_pos + size + ahead, m_orbis_ring_limit);
		for (s32 at = (m_write_pos + ahead) & ~15; at < to; at += 16)
			__builtin_prefetch(&buffer[at], 1, 3);
	}
}

// Use this when reading read_pos from ee thread
__fi s32 VU_Thread::GetReadPos()
{
	return m_ato_read_pos.load(std::memory_order_acquire);
}

// Use this when reading write_pos from vu thread
__fi s32 VU_Thread::GetWritePos()
{
	return m_ato_write_pos.load(std::memory_order_acquire);
}

// Gets the effective write pointer after
__fi u32* VU_Thread::GetWritePtr()
{
	pxAssert(m_write_pos < buffer_size);
	return &buffer[m_write_pos];
}

__fi void VU_Thread::CommitWritePos()
{
	m_ato_write_pos.store(m_write_pos, std::memory_order_release);

	if (MTVU_ALWAYS_KICK)
		KickStart();
	if (MTVU_SYNC_MODE)
		WaitVU();
}

__fi void VU_Thread::CommitReadPos()
{
	m_ato_read_pos.store(m_read_pos, std::memory_order_release);
}

__fi u32 VU_Thread::Read()
{
	u32 ret = buffer[m_read_pos];
	m_read_pos++;
	return ret;
}

__fi void VU_Thread::Read(void* dest, u32 size)
{
	memcpy(dest, &buffer[m_read_pos], size);
	m_read_pos += size_u32(size);
}

__fi void VU_Thread::ReadRegs(VIFregisters* dest)
{
	VIFregistersMTVU* src = (VIFregistersMTVU*)&buffer[m_read_pos];
	dest->cycle = src->cycle;
	dest->mode = src->mode;
	dest->num = src->num;
	dest->mask = src->mask;
	dest->itop = src->itop;
	dest->top = src->top;
	m_read_pos += size_u32(sizeof(VIFregistersMTVU));
}

__fi void VU_Thread::Write(u32 val)
{
	GetWritePtr()[0] = val;
	m_write_pos += 1;
}

__fi void VU_Thread::Write(const void* src, u32 size)
{
	memcpy(GetWritePtr(), src, size);
	m_write_pos += size_u32(size);
}

__fi void VU_Thread::WriteRegs(VIFregisters* src)
{
	VIFregistersMTVU* dest = (VIFregistersMTVU*)GetWritePtr();
	dest->cycle = src->cycle;
	dest->mode = src->mode;
	dest->num = src->num;
	dest->mask = src->mask;
	dest->top = src->top;
	dest->itop = src->itop;
	m_write_pos += size_u32(sizeof(VIFregistersMTVU));
}

// Returns Average number of vu Cycles from last 4 runs
// Used for vu cycle stealing hack
u32 VU_Thread::Get_vuCycles()
{
#if defined(PCSX2_PS4)
	if (ForjaParejo::On()) [[unlikely]]
		return ParejoCiclos();
#endif
	return (vuCycles[0].load(std::memory_order_acquire) +
			vuCycles[1].load(std::memory_order_acquire) +
			vuCycles[2].load(std::memory_order_acquire) +
			vuCycles[3].load(std::memory_order_acquire)) >>
		   2;
}

// What Get_MTVUChanges does with each notice (567: apart, for "Parejo").
u64 g_forja_vu1_aviso = 0, g_forja_vu1_avisos = 0; // 707 in the app: the cycle of the last one, and how many. The EE's thread only.
// A PS2 that starts, or that comes from a saved state: its cycles are others. Three seconds to see whether it is one of those games.
void ForjaVU1AvisoOtraVez()
{
	g_forja_vu1_aviso = cpuRegs.cycle - PS2CLK * 7ull;
}

static void ForjaVU1Aviso()
{
	g_forja_vu1_aviso = cpuRegs.cycle;
	g_forja_vu1_avisos++;
}

static void VU1Senal(u64 signal)
{
	ForjaVU1Aviso();
	ORBIS_EEDIAG(OrbisEEDiag::mtvu_signal++); // 150 in the app
	GUNIT_WARN("SIGNAL firing");
	const u32 signalMsk = (u32)(signal >> 32);
	const u32 signalData = (u32)signal;
	if (CSRreg.SIGNAL)
	{
		GUNIT_WARN("Queue SIGNAL");
		gifUnit.gsSIGNAL.queued = true;
		//DevCon.Warning("Firing pending signal");
		gifUnit.gsSIGNAL.data[0] = signalData;
		gifUnit.gsSIGNAL.data[1] = signalMsk;
	}
	else
	{
		CSRreg.SIGNAL = true;
		GSSIGLBLID.SIGID = (GSSIGLBLID.SIGID & ~signalMsk) | (signalData & signalMsk);

		if (!GSIMR.SIGMSK)
			gsIrq();
	}
}

static void VU1Finish()
{
	ForjaVU1Aviso();
	ORBIS_EEDIAG(OrbisEEDiag::mtvu_finish++); // 150 in the app
	GUNIT_WARN("Finish firing");
	gifUnit.gsFINISH.gsFINISHFired = false;
	gifUnit.gsFINISH.gsFINISHPending = true;

	if (!gifUnit.checkPaths(false, true, true, true))
		Gif_FinishIRQ();
}

static void VU1Etiqueta(u64 label)
{
	ForjaVU1Aviso();
	ORBIS_EEDIAG(OrbisEEDiag::mtvu_label++); // 150 in the app
	GUNIT_WARN("LABEL firing");
	const u32 labelMsk = (u32)(label >> 32);
	const u32 labelData = (u32)label;
	GSSIGLBLID.LBLID = (GSSIGLBLID.LBLID & ~labelMsk) | (labelData & labelMsk);
}

static void VU1TBit()
{
	ForjaVU1Aviso();
	VU0.VI[REG_VPU_STAT].UL &= ~0xFF00;
	VU0.VI[REG_VPU_STAT].UL |= 0x0400;
	ORBIS_EEDIAG(OrbisEEDiag::mtvu_tbit++); // 150 in the app
	//DevCon.Warning("T-Bit registered %x", VU0.VI[REG_VPU_STAT].UL);
	hwIntcIrq(7);
}

#if defined(PCSX2_PS4)
// 567 in the app, "Parejo" with the VU1 in its thread. A program's SIGNAL, FINISH, LABEL and T bit reached the game when this console's
// thread got to them: Crash Nitro Kart came out another game after 746 frames. Here each program has its number: the thread leaves what
// it sent in its place, and the EE takes the places in order, at a cycle that only depends on the game: kPlazo cycles after it asked for the
// program, waiting for the thread if it isn't there yet. It only waits when the game could notice: with the notice's interrupt on, or when it
// reads the GS's registers; and a game that reads them over and over since its last program is waiting for the VU1, so it gets all of them.
namespace
{
	struct AvisoVU1
	{
		u64 senal, etiqueta;
		u32 avisos, ciclos;
	};
	constexpr u32 kAvisos = 4096; // programs asked for and not taken yet, at most
	constexpr u32 kLecturas = 8;
	AvisoVU1 s_av[kAvisos]; // the thread writes a program's before counting it
	u64 s_av_ciclo[kAvisos]; // EE: when it asked for it
	alignas(64) std::atomic<u32> s_av_hechos{0}; // the thread's
	alignas(64) u32 s_av_pedidos = 0; // from here on, the EE's
	u32 s_av_tomados = 0, s_av_hechos_vistos = 0, s_av_lecturas = 0;
	bool s_av_tbit = false;
} // namespace
u32 g_forja_parejo_plazo = 300000; // ~1 ms of the PS2 ([Forja] ParejoPlazoVU1, ForjaParejo.cpp)
u64 g_forja_parejo_espera_ticks = 0, g_forja_parejo_esperas = 0; // the EE's, waiting for the thread

void VU_Thread::ParejoCero()
{
	s_av_hechos.store(0, std::memory_order_relaxed);
	s_av_pedidos = s_av_tomados = s_av_hechos_vistos = s_av_lecturas = 0;
	s_av_tbit = false;
}

void VU_Thread::ParejoHecho()
{
	const u32 n = s_av_hechos.load(std::memory_order_relaxed);
	AvisoVU1& a = s_av[n % kAvisos];
	const u32 avisos = mtvuInterrupts.load(std::memory_order_relaxed);
	a.avisos = avisos;
	a.ciclos = static_cast<u32>(VU1.cycle);
	if (avisos & ~InterruptFlagVUEBit) // the end's stays set, as always; this thread is the only one that touches them here
	{
		mtvuInterrupts.store(0, std::memory_order_relaxed);
		a.senal = gsSignal.load(std::memory_order_relaxed);
		a.etiqueta = gsLabel.exchange(0, std::memory_order_relaxed);
	}
	s_av_hechos.store(n + 1, std::memory_order_release);
}

void VU_Thread::ParejoEsperar(u32 hechos)
{
	const auto listo = [hechos]() {
		s_av_hechos_vistos = s_av_hechos.load(std::memory_order_acquire);
		return static_cast<s32>(s_av_hechos_vistos - hechos) >= 0;
	};
	if (static_cast<s32>(s_av_hechos_vistos - hechos) >= 0 || listo())
		return;
	FlushKick();
	MTGS::ForjaFlushMtvuIf(2); // the thread may be waiting for the GS's to read its packets
	const u64 t0 = GetCPUTicks();
	const u64 tope = GetTickFrequency() / 50;
	bool hecho = false;
	for (u32 i = 0; !(hecho = listo()); i++)
	{
		if (i == 2000)
			MTGS::ForjaWakeForVu(); // 699 in the app: only now, there are hundreds of short waits in each frame
		if (i < 2000)
			_mm_pause();
		else if (GetCPUTicks() - t0 < tope)
			Threading::Timeslice();
		else
			break;
	}
	if (!hecho) // 20 ms: the wait everything else uses, until the ring is empty
	{
		WaitVU();
		if (!listo())
			Console.Error("Parejo: the VU1's thread ended %u programs, %u asked for", s_av_hechos_vistos, hechos);
	}
	g_forja_parejo_espera_ticks += GetCPUTicks() - t0;
	g_forja_parejo_esperas++;
}

void VU_Thread::ParejoEntregar()
{
	ParejoEsperar(s_av_tomados + 1);
	const AvisoVU1& a = s_av[s_av_tomados % kAvisos];
	s_av_tomados++;
	if (a.avisos == InterruptFlagVUEBit && !(VU0.VI[REG_VPU_STAT].UL & 0xFF00))
		return;
	if (a.avisos & InterruptFlagSignal)
		VU1Senal(a.senal);
	if (a.avisos & InterruptFlagFinish)
		VU1Finish();
	if (a.avisos & InterruptFlagLabel)
		VU1Etiqueta(a.etiqueta);
	if ((a.avisos & InterruptFlagVUEBit) && INSTANT_VU1)
		VU0.VI[REG_VPU_STAT].UL &= ~0xFF00;
	if (a.avisos & InterruptFlagVUTBit)
		VU1TBit();
}

void VU_Thread::ForjaAlDia()
{
	WaitVU();
	if (!ForjaParejo::On())
		return Get_MTVUChanges();
	while (s_av_tomados != s_av_pedidos)
		ParejoEntregar();
}

void VU_Thread::ParejoPedido(u32 fbrst)
{
	if (s_av_pedidos - s_av_tomados >= kAvisos - 1)
		ParejoEntregar();
	s_av_ciclo[s_av_pedidos % kAvisos] = cpuRegs.cycle;
	s_av_pedidos++;
	s_av_lecturas = 0;
	s_av_tbit = (fbrst & 0x0c00) != 0; // DE1, TE1
}

void VU_Thread::ParejoAtender(Mira mira)
{
	if (s_av_tomados == s_av_pedidos)
		return;
	if (mira == Mira::Lee)
	{
		if (++s_av_lecturas >= kLecturas)
		{
			while (s_av_tomados != s_av_pedidos)
				ParejoEntregar();
			return;
		}
	}
	else if (mira == Mira::Pasa && GSIMR.SIGMSK && GSIMR.FINISHMSK && !s_av_tbit)
		return; // it can't notice until it reads them
	while (s_av_tomados != s_av_pedidos && cpuRegs.cycle - s_av_ciclo[s_av_tomados % kAvisos] >= g_forja_parejo_plazo)
		ParejoEntregar();
}

u32 VU_Thread::ParejoCiclos()
{
	// Get_vuCycles is the last four the thread has ended: here, four that it surely has, always the same ones.
	constexpr u32 kDetras = 8;
	if (s_av_pedidos < kDetras + 4)
		return 0;
	const u32 hasta = s_av_pedidos - kDetras;
	ParejoEsperar(hasta);
	u32 suma = 0;
	for (u32 i = 1; i <= 4; i++)
		suma += s_av[(hasta - i) % kAvisos].ciclos;
	return suma >> 2;
}
#endif

void VU_Thread::Get_MTVUChanges()
{
#if defined(PCSX2_PS4)
	if (ForjaParejo::On()) [[unlikely]]
	{
		ParejoAtender(Mira::Pasa);
		return;
	}
#endif
	// Note: Atomic communication is with Gif_Unit.cpp Gif_HandlerAD_MTVU
	u32 interrupts = mtvuInterrupts.load(std::memory_order_relaxed);
	if (!interrupts)
		return;
	// vk-285-84: the E-bit flag now stays set between programs (mVUEBit sets it only when it's clear,
	// and it's cleared below only when there's a VU1 status bit for it to clear), so the line stays
	// shared instead of bouncing between the threads twice per program. The common case ends here.
	if (interrupts == InterruptFlagVUEBit && !(VU0.VI[REG_VPU_STAT].UL & 0xFF00))
		return;

	if (interrupts & InterruptFlagSignal)
	{
		std::atomic_thread_fence(std::memory_order_acquire);
		const u64 signal = gsSignal.load(std::memory_order_relaxed);
		// If load of signal was moved after clearing the flag, the other thread could write a new value before we load without noticing the double signal
		// Prevent that with release semantics
		mtvuInterrupts.fetch_and(~InterruptFlagSignal, std::memory_order_release);
		VU1Senal(signal);
	}
	if (interrupts & InterruptFlagFinish)
	{
		mtvuInterrupts.fetch_and(~InterruptFlagFinish, std::memory_order_relaxed);
		VU1Finish();
	}
	if (interrupts & InterruptFlagLabel)
	{
		mtvuInterrupts.fetch_and(~InterruptFlagLabel, std::memory_order_acquire);
		// If other thread updates gsLabel for a second interrupt, that's okay.  Worst case we think there's a label interrupt but gsLabel is 0
		// We do not want the exchange of gsLabel to move ahead of clearing the flag, or the other thread could add more work before we clear the flag, resulting in an update with the flag unset
		// acquire semantics should supply that guarantee
		VU1Etiqueta(gsLabel.exchange(0, std::memory_order_relaxed));
	}
	if (interrupts & InterruptFlagVUEBit)
	{
		// vk-285-84: only clears VU1 status bits with Instant VU1 on (as before); the flag is left set
		// while there are none to clear (see above). With Instant VU1 under MTVU only the T-bit below
		// sets them.
		if (INSTANT_VU1 && (VU0.VI[REG_VPU_STAT].UL & 0xFF00))
		{
			mtvuInterrupts.fetch_and(~InterruptFlagVUEBit, std::memory_order_relaxed);
			VU0.VI[REG_VPU_STAT].UL &= ~0xFF00;
		}
		//DevCon.Warning("E-Bit registered %x", VU0.VI[REG_VPU_STAT].UL);
	}
	if (interrupts & InterruptFlagVUTBit)
	{
		// vk-285-84: an E-bit flag already seen above goes with it, so a stale one can't clear the
		// T-bit stop set here.
		mtvuInterrupts.fetch_and(~(InterruptFlagVUTBit | (interrupts & InterruptFlagVUEBit)), std::memory_order_relaxed);
		VU1TBit();
	}
}

void VU_Thread::KickStart()
{
	m_kick_pending = false; // vk-285-84
	m_orbis_kicks++; // vk-285-90
	semaEvent.NotifyOfWork();
}

// vk-285-84: see m_defer_kicks in MTVU.h. The VIF1 transfer (Vif_Transfer.cpp) brackets its packets with
// BeginKickBatch/EndKickBatch; WaitVU, WaitOnSize (KickStart), and MTGS's WaitGS, GenericStall and vsync
// queue waits flush a deferred kick before they wait. Needs proper testing.
__fi void VU_Thread::KickAfterWrite()
{
	if (m_defer_kicks)
		m_kick_pending = true;
	else
		KickStart();
}

void VU_Thread::FlushKick()
{
	if (m_kick_pending)
		KickStart();
}

bool VU_Thread::BeginKickBatch()
{
	const bool was = m_defer_kicks;
	m_defer_kicks = m_orbis_batch; // vk-285-90: refreshed per vsync (OrbisVsyncRefresh)
	return was;
}

void VU_Thread::OrbisVsyncRefresh()
{
#if defined(PCSX2_PS4)
	if (s_ev.pend) // 257 in the app: what a frame left counted goes now
		ForjaUpkFlush();
#endif
	m_orbis_batch = g_orbis_mtvu_batch.load(std::memory_order_relaxed) != 0;
}

void VU_Thread::EndKickBatch(bool was_deferring)
{
#if defined(PCSX2_PS4)
	// 255 in the app: the batch's last markers, with its kick. 258: always again (the 257 sent them only when this thread waited for work
	// or 256 were counted: the VU thread started later and the EE's work went up; reading this thread's waiting flag was ~1 % of the EE).
	if (s_ev.pend)
		ForjaUpkFlush();
#endif
	m_defer_kicks = was_deferring;
	if (!was_deferring)
		FlushKick();
}

bool VU_Thread::IsDone()
{
	return GetReadPos() == GetWritePos();
}

void VU_Thread::WaitVU()
{
	MTVU_LOG("MTVU - WaitVU!");
#if defined(PCSX2_PS4)
	if (!ForjaVifT::OnThread() && ForjaVifT::Pending()) // 195 in the app: the VU1 isn't done while the VIF thread has work queued
		ForjaVifT::FullDrain(7);
	if (s_ev.pend) // 255 in the app: the VU1 isn't done while markers are only counted
		ForjaUpkFlush();
#endif
	FlushKick(); // vk-285-84: WaitForEmpty takes a spinning or sleeping thread as done
	MTGS::ForjaFlushMtvuIf(2); // 248 in the app: the VU thread may be waiting for the GS thread to read its packets
	if (!IsDone())
		MTGS::ForjaWakeForVu(); // 699 in the app
	const unsigned long long t0 = __builtin_ia32_rdtsc(); // eerec-281
	OrbisEEWaitScope orbis_wait; // vk-285-8
	semaEvent.WaitForEmpty();
	g_orbis_ee_waitvu_ticks += __builtin_ia32_rdtsc() - t0;
}

// Forja SX2 (compilation 135): the cycle skip in sixteenths of a VU1 program's cycles, -1 when the row's quarters rule (ExecuteVU).
alignas(64) std::atomic<int> g_forja_skip16{-1}; // 257 in the app: a line of its own (the EE reads it at each program)

#if defined(PCSX2_PS4)
// 195 in the app, "VIF en su hilo": a VU1 program started by the VIF thread. Only the ring; the EE's parts of ExecuteVU go to the EE's
// next event (ForjaVifT::ApplyPending): the MTVU GIF transfer, and the cycle skip's cycles (Instant VU1 is on: no busy time).
void VU_Thread::ForjaExecuteVUFromVifThread(u32 vu_addr, u32 vif_top, u32 vif_itop, u32 fbrst)
{
	s_ev.fbrst_sent = ~0u; // 256 in the app: its FBRST isn't tracked
	ReserveSpace(5);
	{
		const s32 wp = m_write_pos;
		u32* p = &buffer[wp];
		p[0] = MTVU_VU_EXECUTE;
		p[1] = vu_addr;
		p[2] = vif_top;
		p[3] = vif_itop;
		p[4] = fbrst;
		m_write_pos = wp + 5;
	}
	CommitWritePos();
	KickAfterWrite();
	ForjaVifT::g_mtvu_gif_pending.fetch_add(1, std::memory_order_release); // 196 in the app: one per program (the 195 kept a flag)
	const int skip_fine = g_forja_skip16.load(std::memory_order_relaxed);
	const u32 cycle_skip16 = ForjaParejo::On() ? 0 : skip_fine >= 0 ? static_cast<u32>(skip_fine) : // 569 in the app: not in "Parejo"
	                                          (EmuConfig.Speedhacks.EECycleSkip * 4u + EmuConfig.Speedhacks.EECycleSkipQuarters) * 4u;
	if (cycle_skip16)
	{
		const u32 cycles = std::max(Get_vuCycles(), 4u);
		const u32 skip_cycles = std::min(cycles, 3000u);
		ForjaVifT::g_skip_cycles.fetch_add(skip_cycles * cycle_skip16 / 16, std::memory_order_relaxed);
	}
}
#endif

#if defined(PCSX2_PS4)
// 344 in the app, "Cadena sin el EE" (MTVU.h).
u32 VU_Thread::ForjaSalto16()
{
	const int fine = g_forja_skip16.load(std::memory_order_relaxed);
	return ForjaParejo::On() ? 0 : fine >= 0 ? static_cast<u32>(fine) : (EmuConfig.Speedhacks.EECycleSkip * 4u + EmuConfig.Speedhacks.EECycleSkipQuarters) * 4u;
}

void VU_Thread::ForjaSuelta(u32 k, u32 seq, u32 t_ee)
{
	ReserveSpace(4);
	Write(MTVU_FORJA_SUELTA);
	Write(k);
	Write(seq);
	Write(t_ee);
	CommitWritePos();
	KickAfterWrite();
}

void VU_Thread::ForjaTramo(u32 k, u32 paso0, u32 npasos, u32 cycle, u32 mask, u32 fbrst)
{
	ReserveSpace(7);
	Write(MTVU_FORJA_TRAMO);
	Write(k);
	Write(paso0);
	Write(npasos);
	Write(cycle);
	Write(mask);
	Write(fbrst);
	CommitWritePos();
	s_ev.fbrst_sent = fbrst; // 256 in the app
	KickAfterWrite();
}

int VU_Thread::ForjaCompara(s32 pos, u64 laps, s32 end, u64 end_laps, const ForjaTramos::Paso* p, u32 n, u32 cycle, u32 mask, const u32* copia,
	const u32* aparte, u32 det[4]) const
{
	using namespace ForjaTramos;
	if (m_orbis_wraps - laps > 1 || (m_orbis_wraps != laps && m_write_pos >= pos))
		return 3;
	const auto dato = [&](u32 ref) { return (ref & REF_APARTE) ? aparte + (ref & ~REF_APARTE) : copia + ref; };
	u32 k = 0, a = 0, b = 0;
	bool datos = false;
	const auto mal = [&](u32 que, u32 anillo, u32 lista) {
		det[0] = k;
		det[1] = que;
		det[2] = anillo;
		det[3] = lista;
		return 1;
	};
	while (pos != end || laps != end_laps)
	{
		const u32* w = &buffer[pos];
		const u32 tag = w[0];
		if (tag == MTVU_NULL_PACKET)
		{
			pos = 0;
			laps++;
			continue;
		}
		if (tag == MTVU_VU_WRITE_DATA) // the game's own write to the VU1's memory
		{
			pos += 3 + size_u32(w[2]);
			continue;
		}
		if (tag == MTVU_VU_WRITE_MICRO && w[2] == 0) // an MPG that ended exactly at the micro memory's end leaves one
		{
			pos += 3;
			continue;
		}
		if (tag != MTVU_VU_EXECUTE && tag != MTVU_VU_WRITE_MICRO && tag != MTVU_VIF_WRITE_COL && tag != MTVU_VIF_WRITE_ROW && tag != MTVU_VIF_UNPACK)
			return det[0] = tag, 4;
		while (k < n && (p[k].a & 7) == PASO_ESTADO)
		{
			cycle = p[k].a >> 16;
			mask = p[k].b;
			k++;
		}
		if (k >= n)
			return mal(100, tag, 0);
		const Paso& e = p[k];
		const u32 tipo = e.a & 7;
		switch (tag)
		{
			case MTVU_VU_EXECUTE:
				if (tipo != PASO_PROGRAMA)
					return mal(1, tag, tipo);
				a = w[1] == ~0u ? 0x8000u : (w[1] & 0x7ff), b = (e.a & 8) ? 0x8000u : ((e.a >> 4) & 0x7ff);
				if (a != b)
					return mal(2, a, b);
				a = (w[2] & 0xffff) | (w[3] << 16);
				if (a != e.b)
					return mal(3, a, e.b);
				pos += 5;
				break;
			case MTVU_VU_WRITE_MICRO:
				if (tipo != PASO_MPG)
					return mal(1, tag, tipo);
				if (w[1] != e.a >> 3 || w[2] != e.c)
					return mal(4, w[1] | (w[2] << 16), (e.a >> 3) | (e.c << 16));
				if (std::memcmp(w + 3, dato(e.b), w[2]) != 0 && !datos)
					datos = true, mal(5, w[1], w[2]);
				pos += 3 + size_u32(w[2]);
				break;
			case MTVU_VIF_WRITE_COL:
			case MTVU_VIF_WRITE_ROW:
				if (tipo != PASO_FILA || ((e.a >> 3) & 1) != (tag == MTVU_VIF_WRITE_COL ? 1u : 0u))
					return mal(1, tag, tipo);
				if (std::memcmp(w + 1, dato(e.b), 16) != 0 && !datos)
					datos = true, mal(6, w[1], dato(e.b)[0]);
				pos += 5;
				break;
			default: // MTVU_VIF_UNPACK
			{
				if (tipo != PASO_UNPACK)
					return mal(1, tag, tipo);
				const PasoUnpack u = LeeUnpack(e);
				static_assert(offsetof(vifStruct, StructEnd) - offsetof(vifStruct, tag) == 30 && sizeof(VIFregistersMTVU) == 24);
				const VIFregistersMTVU& r = *reinterpret_cast<const VIFregistersMTVU*>(w + 9);
				const u32 size = w[15];
				a = w[1], b = u.addr << 4;
				if (a != b)
					return mal(7, a, b);
				a = (w[3] & 0x7f) | ((w[8] & 0xff) << 8) | ((w[8] >> 8) << 16), b = u.cmd | (u.usn << 8) | (u.sa << 16);
				if (a != b)
					return mal(8, a, b);
				a = *reinterpret_cast<const u32*>(&r.cycle) & 0xffff;
				if (a != cycle)
					return mal(9, a, cycle);
				if (r.mask != mask)
					return mal(10, r.mask, mask);
				a = r.num | (r.mode << 16), b = u.num | (u.mode << 16);
				if (a != b)
					return mal(11, a, b);
				a = (r.top & 0xffff) | (r.itop << 16), b = u.top | (u.itop << 16);
				if (a != b)
					return mal(12, a, b);
				if (size < u.words * 4)
					return mal(13, size, u.words);
				if (std::memcmp(w + 16, dato(u.ref), u.words * 4) != 0 && !datos)
				{
					u32 i = 0;
					while (w[16 + i] == dato(u.ref)[i])
						i++;
					datos = true, mal(14 | (i << 8), w[16 + i], dato(u.ref)[i]);
				}
				pos += 16 + size_u32(size);
				break;
			}
		}
		k++;
	}
	if (k != n)
		return mal(101, 0, k < n ? p[k].a : 0);
	return datos ? 2 : 0;
}
#endif

void VU_Thread::ExecuteVU(u32 vu_addr, u32 vif_top, u32 vif_itop, u32 fbrst)
{
	MTVU_LOG("MTVU - ExecuteVU!");
	Get_MTVUChanges(); // Clear any pending interrupts
#if defined(PCSX2_PS4)
	if (ForjaParejo::On()) [[unlikely]]
		ParejoPedido(fbrst);
#endif
#if defined(PCSX2_PS4)
	// 256 in the app, "Programas desde la copia": in a chain whose unpacks already go as markers, a program the VIF1 starts goes from the copy.
	// 258: right away, as the last of the count (2 words: the unpacks counted before it and the program), not as a bit sent later: the 256
	// and 257 started the VU1's programs later and the EE's work went up with it. g_forja_copia_ab 0: whole (the 255's way).
	if (g_forja_vif1_exec && g_forja_upk_chain_on && fbrst == s_ev.fbrst_sent && (++s_ev.prog_n & 255) != 0 &&
		g_forja_cadena_mode.load(std::memory_order_relaxed) >= 4 && !ForjaVifT::OnThread()) // 259: no A/B (the 258's tied)
	{
		const u32 n = s_ev.pend + 1;
		s_ev.pend = 0; // so ReserveSpace doesn't put them in front again
		ReserveSpace(2);
		Write(MTVU_FORJA_UPK_COPIA);
		Write(n | 0x40000000u); // bit 30: the last one is a program
		CommitWritePos();
		g_forja_upk_marks++;
		g_forja_prog_copia++;
	}
	else
#endif
	{
	ReserveSpace(5);
	{
		// vk-285-90: written through a local pointer; m_write_pos (which the stores might alias, as far as the
		// compiler knows) was reloaded after every Write.
		const s32 wp = m_write_pos;
		u32* p = &buffer[wp];
		p[0] = MTVU_VU_EXECUTE;
		p[1] = vu_addr;
		p[2] = vif_top;
		p[3] = vif_itop;
		p[4] = fbrst;
		m_write_pos = wp + 5;
	}
	CommitWritePos();
#if defined(PCSX2_PS4)
	s_ev.fbrst_sent = fbrst; // 256 in the app: this thread's vuFBRST now
#endif
	}
	// vk-285-90: the kick (a locked add on the semaphore state, which also waits for this thread's pending
	// stores to reach the cache) before the MTGS packet, so the ring stores just written drain with it and
	// the MTGS ring's stores drain in the background. The data packets before it (unpacks, memory and
	// register writes) no longer kick on their own: this kick covers them.
	KickAfterWrite(); // vk-285-84
	gifUnit.TransferGSPacketData(GIF_TRANS_MTVU, NULL, 0);
	// vk-285-84: the recent programs' cycles (four atomics the VU thread writes per program, so a
	// cross-core miss) are only used by the EE cycle skip and by Instant VU1 off.
	// Forja SX2 (compilation 102): in quarters. 1 took Guitar Hero III to 100 %, with 18 % of its frames shown twice; 0 was at 90 %.
	// Compilation 135: in sixteenths while "Salto de ciclo: Al vuelo" has it (g_forja_skip16, ps4/vm/main.cpp, ForjaSkipInstantVsync, on this
	// same EE thread); -1 = the row's quarters.
	const int skip_fine = g_forja_skip16.load(std::memory_order_relaxed);
	const u32 cycle_skip16 = ForjaParejo::On() ? 0 : skip_fine >= 0 ? static_cast<u32>(skip_fine) : // 569 in the app: not in "Parejo"
	                                          (EmuConfig.Speedhacks.EECycleSkip * 4u + EmuConfig.Speedhacks.EECycleSkipQuarters) * 4u;
	const bool instant = INSTANT_VU1;
	u32 cycles = 4;
	if (cycle_skip16 || !instant)
	{
		cycles = std::max(Get_vuCycles(), 4u);
		const u32 skip_cycles = std::min(cycles, 3000u);
		cpuRegs.cycle += skip_cycles * cycle_skip16 / 16;
		VU0.cycle += skip_cycles * cycle_skip16 / 16;
	}
	Get_MTVUChanges();

	if (!instant)
	{
		// vk-285-75: OrbisVU1Speed scales the busy time (percent; 100 leaves it as counted).
		const u32 speed = g_orbis_vu1_speed.load(std::memory_order_relaxed);
		const u32 busy = (speed == 100 || speed == 0) ? cycles :
			std::max<u32>(4u, static_cast<u32>(static_cast<u64>(cycles) * 100u / speed));
		VU0.VI[REG_VPU_STAT].UL |= 0x100;
		CPU_INT(VU_MTVU_BUSY, busy);
	}
}

#if defined(PCSX2_PS4)
// 605 in the app, "Racha de etiquetas" (MTVU.h, ForjaVifRacha.inl)
static_assert(VU_Thread::RachaAnillo::kUnpack == MTVU_VIF_UNPACK);

void VU_Thread::RachaAnillo::Empieza()
{
	t = &vu1Thread;
	pfw = g_orbis_pfw.load(std::memory_order_relaxed);
	Toma();
}

// The ring's end, or no room that this thread knows of: ReserveSpace, which goes round or waits.
void VU_Thread::RachaAnillo::Lleno(s32 words)
{
	Entrega();
	t->ReserveSpace(words);
	Toma();
}
#endif

void VU_Thread::VifUnpack(vifStruct& _vif, VIFregisters& _vifRegs, const u8* data, u32 size, int nocopy)
{
	MTVU_LOG("MTVU - VifUnpack!");
#if defined(PCSX2_PS4)
	// 254 in the app, "UNPACK desde la copia": in a chain the VU thread walks, once its copy is done, a marker in the unpack's place (not a
	// split one: data in nVif's buffer, with another word after it than the copy's).
	if (const ForjaCadProgress* const pr = g_forja_upk_chain_prog)
	{
		// 255 in the app: from the chain's start, not only once its copy is done (state 0, being copied: this thread's walk waits for the
		// copy, up to 2 s; in the 254 it waited ~100 times a session). A copy that fails after (state 4-6: none in the 250-254) is lost.
		if (nocopy == 0 && data != nVif[1].buffer && (g_forja_upk_chain_on || pr->state.load(std::memory_order_acquire) <= 1))
		{
			g_forja_upk_chain_on = true;
			g_forja_upk_copia++;
			if (ForjaVifT::OnThread()) // 255: counted only on the EE
			{
				ReserveSpace(2);
				Write(MTVU_FORJA_UPK_COPIA);
				Write(1u);
				CommitWritePos();
				OrbisDataKick();
				return;
			}
			if (++s_ev.pend >= 1024)
				ForjaUpkFlush();
			return;
		}
		(data == nVif[1].buffer ? g_forja_upk_split : g_forja_upk_ring)++;
	}
#endif
	const u32 vif_copy_size = (u32)((uptr)&_vif.StructEnd - (uptr)&_vif.tag);
	const bool with_data = nocopy != 2; // 175 in the app (176: 3 is a sampled check, of a page already used)
	const s32 words = 1 + size_u32(vif_copy_size) + size_u32(sizeof(VIFregistersMTVU)) + 1 + (with_data ? size_u32(size) : 0) +
					  (nocopy == 2 ? 2 : nocopy ? 3 : 0);
	ReserveSpace(words);
	{
		// vk-285-90: the same layout as Write/WriteRegs, through a local pointer.
		const s32 wp = m_write_pos;
		u32* p = &buffer[wp];
		p[0] = nocopy == 2 ? MTVU_VIF_UNPACK_PTR : nocopy ? MTVU_VIF_UNPACK_CHECK : MTVU_VIF_UNPACK; // 175 in the app
		p += 1;
		// PS5 port (vk-285-99): the VIF state from tag to StructEnd field by field, each read with the width
		// vifUnpackSetup has just written it (volatile, so the compiler doesn't merge the reads). memcpy read
		// the 30 bytes as two 16-byte loads, and a load that spans several recent stores can't take its value
		// from them: it waited for all of them to reach the cache, behind every older store in the queue
		// (the ring's). The same bytes, in the same places, as the VU thread's memcpy expects them.
		static_assert(offsetof(vifStruct, cmd) - offsetof(vifStruct, tag) == 16 &&
					  offsetof(vifStruct, StructEnd) - offsetof(vifStruct, tag) == 30, "vifStruct layout");
		{
			const auto rd32 = [](const auto& field) { return *reinterpret_cast<const volatile u32*>(&field); };
			const auto rd16 = [](const auto& field) { return static_cast<u32>(*reinterpret_cast<const volatile u16*>(&field)); };
			const auto rd8 = [](const auto& field) { return static_cast<u32>(*reinterpret_cast<const volatile u8*>(&field)); };
			p[0] = rd32(_vif.tag.addr);
			p[1] = rd32(_vif.tag.size);
			p[2] = rd32(_vif.tag.cmd);
			p[3] = rd16(_vif.tag.wl) | (rd16(_vif.tag.cl) << 16);
			p[4] = rd32(_vif.cmd);
			p[5] = rd32(_vif.pass);
			p[6] = rd32(_vif.cl);
			p[7] = rd8(_vif.usn) | (rd8(_vif.start_aligned) << 8);
		}
		p += size_u32(vif_copy_size);
		VIFregistersMTVU* regs = reinterpret_cast<VIFregistersMTVU*>(p);
		regs->cycle = _vifRegs.cycle;
		regs->mode = _vifRegs.mode;
		regs->num = _vifRegs.num;
		regs->mask = _vifRegs.mask;
		regs->top = _vifRegs.top;
		regs->itop = _vifRegs.itop;
		p += size_u32(sizeof(VIFregistersMTVU));
		p[0] = size;
		p += 1;
		if (with_data)
		{
			OrbisCopy(p, data, size); // vk-285-98 (OrbisCopy.h)
			p += size_u32(size);
		}
		if (nocopy) // 175 in the app: where the data is in the game's RAM
		{
			const uptr at = reinterpret_cast<uptr>(data);
			p[0] = static_cast<u32>(at);
			p[1] = static_cast<u32>(static_cast<u64>(at) >> 32);
			if (nocopy != 2)
				p[2] = nocopy == 3 ? 1u : 0u; // 176 in the app: a sampled check (its page was being read without the copy)
		}
		m_write_pos = wp + words;
		// 170 in the app, "VIF1 por adelantado": the ring's next 512 bytes asked for writing now (the 16 MB ring's lines are long out of the
		// caches, and each write first has to bring its line in), as Gif_Path::CopyGSPacketData does for the GS packets (vk-285-124).
		if (g_forja_vif_adelanto.load(std::memory_order_relaxed) && m_write_pos + 128 < buffer_size)
		{
			const char* next = reinterpret_cast<const char*>(&buffer[m_write_pos]);
			for (int off = 0; off < 512; off += 64)
				__builtin_prefetch(next + off, 1, 3);
		}
	}
	CommitWritePos();
	OrbisDataKick(); // vk-285-90
	m_orbis_unpacks++;
}

// 167 in the app, "VIF en tramos": the VIF registers at the run's start, the DMA piece's words left there (each UNPACK's start_aligned),
// then the codes and the word after them (VifUnpack copies 4 bytes past an UNPACK's data too: the same word for the run's last one).
// 168 in the app: the EE copies the codes in while it walks them (Vif_Transfer.cpp): Begin reserves room for the longest run and returns
// where its codes go (after the 8 header words); End writes the header and the word after the codes, then commits.
u32* VU_Thread::Vif1TramoBegin(u32 max_words)
{
	ReserveSpace(8 + static_cast<s32>(max_words) + 1);
	return &buffer[m_write_pos + 8];
}

void VU_Thread::Vif1TramoEnd(u32 words, const ForjaTramoState& s, u32 packet, u32 unpacks, u32 next_word)
{
	const s32 wp = m_write_pos;
	u32* p = &buffer[wp];
	p[0] = MTVU_VIF1_TRAMO;
	p[1] = words;
	p[2] = s.cycle;
	p[3] = s.mode;
	p[4] = s.mask;
	p[5] = s.tops;
	p[6] = s.base;
	p[7] = packet;
	p[8 + words] = next_word;
	m_write_pos = wp + 8 + static_cast<s32>(words) + 1;
	CommitWritePos();
	OrbisDataKick(); // vk-285-90
	m_orbis_unpacks += unpacks;
}

#if defined(PCSX2_PS4)
// 261 in the app: the GIF's walk over the DIRECTs sent from the copy (EE only). left: the bytes of an open tag's data still to come; eop:
// the last tag's EOP (true between packets); ad_open: that open tag has A+D registers in the part still to come; open: a packet left open
// for the next DIRECT. A whole line of its own: the first build put it next to the VU thread's s_forja_vu1_pick (written every run).
struct alignas(64) ForjaGifWalk
{
	u32 left = 0;
	bool eop = true, ad_open = false, open = false;
};
ForjaGifWalk g_forja_gw; // not static: the compiler split the static one into its fields (one landed next to s_forja_vu1_pick again)

// 261 in the app: a DIRECT's bytes walked as the GIF would, from where g left off. aviso: an A+D to SIGNAL (0x60), FINISH (0x61), LABEL
// (0x62) or TRXDIR (0x53), or A+D's the walk can't read (still to come); odd: a tag header split between two DIRECTs, or more than 512
// tags. Only the tags' headers and the A+D's register bytes are read.
static void ForjaDirectWalk(const u8* p, u32 bytes, ForjaGifWalk& g, bool& aviso, bool& odd)
{
	u32 off = 0;
	if (g.left)
	{
		const u32 n = std::min(g.left, bytes);
		g.left -= n;
		off = n;
		if (g.ad_open)
			aviso = true;
	}
	for (u32 tags = 0; off < bytes; tags++)
	{
		if (tags >= 512 || off + 16 > bytes)
		{
			odd = true;
			g.open = true;
			return;
		}
		u64 lo, hi;
		std::memcpy(&lo, p + off, sizeof(lo));
		std::memcpy(&hi, p + off + 8, sizeof(hi));
		const u32 nloop = static_cast<u32>(lo & 0x7fff);
		const u32 flg = static_cast<u32>((lo >> 58) & 3);
		const u32 nregs = ((static_cast<u32>(lo >> 60) - 1) & 0xf) + 1;
		const u32 len = flg == 0 ? nregs * nloop * 16 : flg == 1 ? ((nregs * nloop + 1) >> 1) * 16 : nloop * 16;
		off += 16;
		g.eop = ((lo >> 15) & 1) != 0;
		g.ad_open = false;
		const u32 have = std::min(len, bytes - off); // its data in this DIRECT
		if (flg == 0 && nloop)
		{
			u32 admask = 0;
			for (u32 k = 0; k < nregs; k++)
				if (((hi >> (4 * k)) & 0xf) == 0xe)
					admask |= 1u << k;
			if (admask)
			{
				for (u32 q = 0, k = 0; q * 16 < have; q++, k = (k + 1 == nregs) ? 0 : k + 1)
				{
					if ((admask >> k) & 1)
					{
						const u8 r = p[off + q * 16 + 8];
						if (r == 0x60 || r == 0x61 || r == 0x62 || r == 0x53)
							aviso = true;
					}
				}
				g.ad_open = have < len;
			}
		}
		if (have < len)
		{
			g.left = len - have;
			g.open = true;
			return;
		}
		off += len;
	}
	g.open = g.left != 0 || !g.eop;
}

// 259 in the app, "DIRECT desde la copia" (Vif_Codes.cpp's _vifCode_Direct, its first data): in a chain whose DIRECTs go as markers, this
// one's marker. Sent from the copy (true: the caller takes its data as done) when it's a DIRECT (not HL) whole in this piece, the copy still
// good, the GIF idle with nothing queued (the MTVU notice then takes the fast way, as a program's does), the A/B's side B and (261, "Avisos
// a tiempo") no A+D to SIGNAL, FINISH, LABEL or TRXDIR: those go whole, so the EE's GIF acts on them right away (from the copy they reached
// the EE when the VU thread got there, 12-18 ms late: the frame's FINISH too, and Shadow lost ~0,9 FPS in the 259's side B). A packet left
// open goes on from the copy with the next DIRECT (the GIF waits for it on the PS2 too); a program starting in between is counted on the VU
// thread ("mixed"). The 260's rule (open ones whole) sent the big uploads whole and lost the EE's gain: gone.
int VU_Thread::ForjaDirect(bool hl, u32 words, u32 avail, const u8* data)
{
	if (ForjaVifT::OnThread())
		return 0;
	const bool cont = g_forja_gw.open; // this DIRECT brings the rest of a packet sent from the copy
	int why = -1;
	if (hl)
		why = 0;
	else if (avail < words)
		why = 1;
	else if (!cont && (gifUnit.stat.APATH != 0 || gifUnit.stat.PSE || gifUnit.stat.DIR || gifUnit.stat.P1Q || gifUnit.stat.P2Q ||
						  gifUnit.stat.P3Q || gifUnit.gsSIGNAL.queued || !gifUnit.gifPath[GIF_PATH_2].isDone() ||
						  !gifUnit.gifPath[GIF_PATH_3].isDone()))
		why = 2;
	else if (g_forja_upk_go.load(std::memory_order_relaxed) != 1)
		why = 3;
	else if (!cont && g_forja_copia_ab.load(std::memory_order_relaxed) == 0)
		why = 5;
	if (why < 0)
	{
		ForjaGifWalk g = g_forja_gw;
		bool aviso = false, odd = false;
		ForjaDirectWalk(data, words * 4, g, aviso, odd);
		if (!cont && (aviso || odd))
			why = aviso ? 4 : 7;
		else
		{
			if (odd)
			{
				g_forja_direct_why[7]++;
				g = {}; // lost track: taken as closed
			}
			g_forja_gw = g;
		}
	}
	if (why >= 0 && cont)
	{
		// The rest of a packet sent from the copy can't go from the copy: counted, told once, and the copy stops.
		if (++g_forja_direct_why[6] <= 4)
		{
			printf("[cadena] el resto de un paquete de un DIRECT desde la copia va entero (razón %d): se apaga la copia\n", why);
			fflush(stdout);
		}
		int one = 1;
		g_forja_upk_go.compare_exchange_strong(one, 2);
	}
	const bool send = why < 0;
	ReserveSpace(2);
	Write(MTVU_FORJA_DIRECT_COPIA);
	Write(words | (send ? 0x80000000u : 0u));
	CommitWritePos();
	if (!send)
	{
		g_forja_gw = {};
		OrbisDataKick();
		g_forja_direct_entero++;
		g_forja_direct_why[why]++;
		return 0;
	}
	KickAfterWrite();
	gifUnit.TransferGSPacketData(GIF_TRANS_MTVU, NULL, 0); // the GS thread's notice: the packet this thread hands over for it
	g_forja_direct_copia++;
	return 1;
}

// 261 in the app (Vif1_Dma.cpp, at a chain's end): the GIF walk starts over. A packet still open there (its rest never came from the copy)
// is counted with the rests that went whole, and the copy stops.
void ForjaDirectChainEnd()
{
	if (g_forja_gw.open)
	{
		if (++g_forja_direct_why[6] <= 4)
		{
			printf("[cadena] una cadena termina con un paquete de un DIRECT abierto: se apaga la copia\n");
			fflush(stdout);
		}
		int one = 1;
		g_forja_upk_go.compare_exchange_strong(one, 2);
	}
	g_forja_gw = {};
}

// 255 in the app, "Marcas juntas": the counted markers written alone (2 words), committed, with a kick (deferred in a VIF1 batch).
void VU_Thread::ForjaUpkFlush()
{
	if (!s_ev.pend || ForjaVifT::OnThread())
		return;
	const u32 n = s_ev.pend, nb = s_ev.progs ? (n + 31) >> 5 : 0; // 256: and the programs' bits
	s_ev.pend = 0;
	s_ev.progs = 0;
	ReserveSpace(2 + static_cast<s32>(nb));
	Write(MTVU_FORJA_UPK_COPIA);
	Write(n | (nb ? 0x80000000u : 0u));
	for (u32 i = 0; i < nb; i++)
	{
		Write(s_ev.bits[i]);
		s_ev.bits[i] = 0;
	}
	CommitWritePos();
	OrbisDataKick();
	g_forja_upk_marks++;
	g_forja_upk_flush++;
}
#endif

void VU_Thread::WriteMicroMem(u32 vu_micro_addr, const void* data, u32 size)
{
	MTVU_LOG("MTVU - WriteMicroMem!");
#if defined(PCSX2_PS4)
	// 257 in the app, "MPG desde la copia" (VifCadenaEnBruto = 5): in a chain whose unpacks go as markers, an MPG piece the VIF1 sends goes
	// as its address and bytes (~1 MB a chain the EE no longer copies into the ring); this thread takes the bytes from its walk.
	if (g_forja_vif1_mpg && g_forja_upk_chain_on && size && g_forja_cadena_mode.load(std::memory_order_relaxed) >= 5 &&
		!ForjaVifT::OnThread()) // 259: no A/B (the 258's tied)
	{
		ReserveSpace(3);
		Write(MTVU_FORJA_MPG_COPIA);
		Write(vu_micro_addr);
		Write(size);
		CommitWritePos();
		OrbisDataKick();
		g_forja_mpg_copia++;
		return;
	}
#endif
	ReserveSpace(3 + size_u32(size));
	Write(MTVU_VU_WRITE_MICRO);
	Write(vu_micro_addr);
	Write(size);
	Write(data, size);
	CommitWritePos();
	OrbisDataKick(); // vk-285-90
}

void VU_Thread::WriteDataMem(u32 vu_data_addr, const void* data, u32 size)
{
	MTVU_LOG("MTVU - WriteDataMem!");
	ReserveSpace(3 + size_u32(size));
	Write(MTVU_VU_WRITE_DATA);
	Write(vu_data_addr);
	Write(size);
	Write(data, size);
	CommitWritePos();
	OrbisDataKick(); // vk-285-90
}

void VU_Thread::WriteVIRegs(REG_VI* viRegs)
{
	MTVU_LOG("MTVU - WriteRegs!");
	ReserveSpace(1 + size_u32(32));
	Write(MTVU_VU_WRITE_VIREGS);
	Write(viRegs, size_u32(32));
	CommitWritePos();
	OrbisDataKick(); // vk-285-90
}

void VU_Thread::WriteVFRegs(VECTOR* vfRegs)
{
	MTVU_LOG("MTVU - WriteRegs!");
	ReserveSpace(1 + size_u32(32*4));
	Write(MTVU_VU_WRITE_VFREGS);
	Write(vfRegs, size_u32(32*4));
	CommitWritePos();
	OrbisDataKick(); // vk-285-90
}

void VU_Thread::WriteCol(vifStruct& _vif)
{
	MTVU_LOG("MTVU - WriteCol!");
	ReserveSpace(1 + size_u32(sizeof(_vif.MaskCol)));
	Write(MTVU_VIF_WRITE_COL);
	Write(&_vif.MaskCol, sizeof(_vif.MaskCol));
	CommitWritePos();
	OrbisDataKick(); // vk-285-90
}

void VU_Thread::WriteRow(vifStruct& _vif)
{
	MTVU_LOG("MTVU - WriteRow!");
	ReserveSpace(1 + size_u32(sizeof(_vif.MaskRow)));
	Write(MTVU_VIF_WRITE_ROW);
	Write(&_vif.MaskRow, sizeof(_vif.MaskRow));
	CommitWritePos();
	OrbisDataKick(); // vk-285-90
}

// 249 in the app, "Cadena en bruto" (check): a VIF1 chain's start (28 words since the 250) or end (20), from the EE (Vif1_Dma.cpp).
void VU_Thread::ForjaCadenaWrite(bool end, const u32* words)
{
	const u32 n = end ? kCadEndWords : kCadBeginWords;
	ReserveSpace(1 + static_cast<s32>(n));
	Write(end ? MTVU_FORJA_CADENA_FIN : MTVU_FORJA_CADENA);
	Write(words, n * 4);
	CommitWritePos();
	OrbisDataKick(); // vk-285-90
}
