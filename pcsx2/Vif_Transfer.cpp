// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#include "Common.h"
#include "Vif_Dma.h"
#include "Gif_Unit.h" // 167 in the app: gifUnit.checkPaths
#include "OrbisCopy.h" // 168 in the app
#include "Vif_Dynarec.h"
#include "MTVU.h" // vk-285-84: VU_Thread kick batching
#include "MTGS.h" // 196 in the app: MTGS::ForjaWake
#include "OrbisEEDiag.h" // vk-285-100

// 167 in the app, "VIF en tramos" (Vif_Dma.h says what it is).
std::atomic<int> g_forja_vif_tramos_mode{0};
std::atomic<bool> g_forja_vif_tramos_check_only{false}; // vm-vif-tramos-comprobar: it checks and never goes on by itself
std::atomic<u64> g_forja_vif_tramos_runs{0}, g_forja_vif_tramos_unpacks{0}, g_forja_vif_tramos_words{0};
std::atomic<u64> g_forja_vif_tramos_checked{0}, g_forja_vif_tramos_wrong{0};
// The first wrong one: the prediction and what the normal path sent (data pointer the same, addr, size, cmd, usn, start_aligned, num,
// cycle, mode, mask). Written once by the EE thread before g_forja_vif_tramos_wrong becomes 1 (release); main.cpp's meter prints it.
u32 g_forja_vif_tramos_first_wrong[2][10] = {};
extern std::atomic<int> g_orbis_vif1_exec_early; // Vif_Unpack.cpp
extern std::atomic<int> g_forja_vif_nocopy_mode; // MTVU.cpp (175 in the app, "VIF sin copia"; 203: the whole-UNPACK path needs it off)
std::atomic<u64> g_forja_upk_whole{0}; // 203 in the app: UNPACKs taken whole in one go (ps4/vm/main.cpp's meter)
// 212 in the app, "Bucle rápido del VIF1" ([Forja] VifBucleRapido; ps4/vm/main.cpp sets it; vm-vif-bucle-viejo turns it off). The
// 211's samples: vifTransferLoop<1> 9.2 % of Shadow of the Colossus' EE at ~2.3 million VIF1 codes a second, a state machine that
// stores and reloads its state for every code (the packet's words left, the data pointer the caller owns, cmd, pass, irq), each
// load waiting on the store just before it. A run of the codes it takes fast (NOP, STMOD, STCYCL, BASE, OFFSET, ITOP and the
// 203's whole UNPACK, none with the interrupt bit, no interrupt pending) now goes in an inner loop that keeps the pointer and the
// words left in registers: they reach vif1.vifpacketsize and the caller only before vifUnpackSetup (which reads the words left)
// and when the run ends. Each code does what the loop below does with it, step for step; any other code leaves the inner loop
// untouched and goes the usual way. The codes it took (EE thread, for the meter).
std::atomic<int> g_forja_vif_inner{0};
u64 g_forja_vif_inner_codes = 0;
// 220 in the app, "Volcado del VIF1" (project C, phase 0: informes/PROYECTO_C_TUBERIA_VIF1_2026-11-27.md). With the marker
// vm-vif1-volcado, ps4/vm/main.cpp gives this buffer at the 12th heartbeat of play and writes it to logs/vif1-0.bin when it is full:
// every VIF1 code as the loop below takes it, 8 bytes each (the code word; and CL, WL, MODE, TOPS and the kind), the start of each
// DMA piece (its words), and the MASK register before a masked UNPACK. Never the game's data words. EE thread only: the heartbeat
// runs there too, between blocks, so nothing here races.
u64* g_forja_vifrec_buf = nullptr;
u32 g_forja_vifrec_n = 0, g_forja_vifrec_cap = 0;
// kind: 0 a code the 212's inner loop took (NOP, the simple register codes), 1 a whole UNPACK it took, 2 a code read the usual way,
// 3 the start of a DMA piece (the word is its size), 5 the MASK register (before a masked UNPACK).
static __fi void ForjaVifRec(u32 word, u32 kind)
{
	if (g_forja_vifrec_n >= g_forja_vifrec_cap)
		return;
	const u32 st = vif1Regs.cycle.cl | (static_cast<u32>(vif1Regs.cycle.wl) << 8) | ((vif1Regs.mode & 3u) << 16) | ((vif1Regs.tops & 0x3ffu) << 18) |
					 ((kind & 0xfu) << 28);
	g_forja_vifrec_buf[g_forja_vifrec_n++] = static_cast<u64>(word) | (static_cast<u64>(st) << 32);
}
#if defined(PCSX2_PS4)
#include <thread>
#include <unistd.h>
#include "ForjaVifThread.h"
#include "common/Threading.h" // 198 in the app: Threading::WorkSema
namespace ForjaVifT
{
	static thread_local bool t_on_thread = false; // 195 in the app (ForjaVifThread.h: OnThread)
	static thread_local bool t_hit_hard = false;
	bool OnThreadSlow() { return t_on_thread; } // 240 in the app: ForjaVifThread.h's OnThread tests s_started first
} // namespace ForjaVifT
namespace PS4ThreadAffinity { int PinCurrentThreadToVif(); } // ps4/core/ThreadAffinityPS4.cpp (195)
#endif
#if defined(PCSX2_PS4)
// 193 in the app, "VIF en su hilo", step 2 (informes/VIF_HILO_PROPIO_PLAN_2026-11-22.md): each VIF1 piece (one vifTransfer) measured.
// "Hard" codes are the ones another thread couldn't run by itself: DIRECT/DIRECTHL (the GIF's PATH2, ordered with PATH3 and PATH1),
// FLUSH/FLUSHA/MSCALF (wait for the GIF), MARK, MSKPATH3, and any code with the interrupt bit. [0] pieces without one, [1] with;
// codes, the EE's time (TSC ticks), and in the hard pieces the codes before the first hard one (another thread could take those).
u64 g_forja_vifm_pieces[2] = {}, g_forja_vifm_codes[2] = {}, g_forja_vifm_ticks[2] = {}, g_forja_vifm_hardcodes = 0, g_forja_vifm_prefix = 0;
u64 g_forja_vifm_hard_by[8] = {}; // 0 DIRECT, 1 DIRECTHL, 2 FLUSH, 3 FLUSHA, 4 MSCALF, 5 MARK, 6 MSKPATH3, 7 interrupt bit
// 202 in the app: the meter only with /data/ForjaSX2/vm-vif-medidor (ps4/vm/main.cpp). Its two TSC reads a piece were 2.4 % of the EE in
// Shadow of the Colossus' heavy view (~530,000 pieces a second; the 201's samples: both hot spots of VIF1transfer were its rdtsc), and its
// sorting of every code a jump table more per code.
bool g_forja_vifm_on = false;
static u32 s_forja_vifm_codes = 0, s_forja_vifm_first_hard = 0;
static bool s_forja_vifm_hard = false;
#endif

namespace
{
	// Mode 1: the UNPACKs the walk predicted for the run the normal path is about to read, in order. Only good inside one
	// vifTransferLoop (cleared at its start: a stall or the piece's end leaves the rest unread).
	struct ForjaTramoPrediction
	{
		ForjaTramoUnpack up;
		u32 cycle, mode, mask;
		const u32* data;
	};
	ForjaTramoPrediction s_tramo_pred[256];
	u32 s_tramo_pred_n = 0, s_tramo_pred_i = 0;
} // namespace

// Walks a run of VIF1 codes from data (pSize words left in the DMA piece). live: applies the EE's side of each code (as its handler
// would) and sends the run to the VU thread; else (mode 1) only predicts its UNPACKs. Returns the words the run takes (0: the first
// code goes the normal way).
static u32 ForjaVif1Tramo(const u32* data, u32 pSize, bool live)
{
	// 168 in the app: room for the run is reserved before the walk (Vif1TramoBegin), so not too much: 4096 words (the 167 took up to 16384;
	// GoW's runs are ~90 words).
	constexpr u32 kMaxWords = 4096;
	const u32 limit = std::min<u32>(pSize, kMaxWords);
	ForjaTramoState s;
	s.cycle = *reinterpret_cast<const u32*>(&vif1Regs.cycle) & 0xffffu;
	s.mode = vif1Regs.mode;
	s.mask = vif1Regs.mask;
	s.tops = vif1Regs.tops;
	s.base = vif1Regs.base;
	const ForjaTramoState s0 = s;
	// A queued VU1 program starts at the UNPACK that takes unpackcalls past exec_after (vifUnpackSetup) or at a NOP (the loop): what
	// came before it must reach the ring first. Only if it really would start (vifExecQueue's own tests; nothing in a run changes them).
	bool queued = vif1.queued_program && !(VU0.VI[REG_VPU_STAT].UL & 0x100) && !(vif1.queued_gif_wait && gifUnit.checkPaths(1, 1, 0));
	const int exec_after = g_orbis_vif1_exec_early.load(std::memory_order_relaxed) ? 0 : 3;
	int calls = vif1.unpackcalls;
	u32 k = 0, unpacks = 0, last_code = 0;
	// 168 in the app: the run goes into the ring as the walk goes (each UNPACK's code and data copied as it's passed). The 167 walked
	// first, reading only the code words, ~240 bytes apart and not in the caches: a wait for memory per UNPACK (ForjaVif1Tramo 7.8 % of
	// the EE in the Colossus), and then copied it all again. Copying as it goes streams the data as VifUnpack did, and the next code is
	// the word right after what was just copied: already in the cache.
	u32* out = nullptr;
	u32 copied = 0;
	if (!live)
		s_tramo_pred_n = s_tramo_pred_i = 0;
	while (k < limit)
	{
		const u32 code = data[k];
		const u32 cmd = (code >> 24) & 0x7f;
		if (!live && cmd >= 0x60 && s_tramo_pred_n >= sizeof(s_tramo_pred) / sizeof(s_tramo_pred[0]))
			break;
		ForjaTramoUnpack up;
		// Only an UNPACK or a NOP can stop the run after this call, and neither changes s.
		const u32 n = ForjaTramoCode(data, k, pSize - k, s, &up, live ? &vif1.MaskRow : nullptr, live ? &vif1.MaskCol : nullptr);
		if (n == 0 || k + n > limit)
			break;
		if (cmd == 0x00)
		{
			if (pSize - k > 1 && ((data[k + 1] >> 24) & 0x7f) == 0x6 && (data[k + 1] & 0x1))
				break; // MSKPATH3 next: the loop stalls at this NOP
			if (queued)
			{
				if (k)
					break; // the program starts at this NOP: the run so far first
				queued = false;
				if (live)
					vifExecQueue(1);
			}
		}
		else if (up.size)
		{
			if (queued && calls + 1 > exec_after)
			{
				if (k)
					break; // the program starts before this UNPACK's data: the run so far first
				queued = false;
				if (live)
					vifExecQueue(1);
			}
			calls++;
			unpacks++;
			if (live)
			{
				// vifUnpackSetup, then nVifUnpack's whole transfer
				vif1.usn = static_cast<u8>(up.usn);
				vif1.tag.addr = up.addr;
				vif1.tag.cmd = up.cmd;
				vif1.tag.size = 0;
				vif1.cl = 0;
				vif1.start_aligned = static_cast<u8>(up.start_aligned);
			}
			else
				s_tramo_pred[s_tramo_pred_n++] = {up, s.cycle, s.mode, s.mask, data + k + 1};
		}
		else if (live)
		{
			switch (cmd)
			{
				case 0x01: *reinterpret_cast<u32*>(&vif1Regs.cycle) = s.cycle; break;
				case 0x02:
					vif1Regs.stat.DBF = false;
					vif1Regs.ofst = code & 0x3ff;
					vif1Regs.tops = vif1Regs.base;
					break;
				case 0x03: vif1Regs.base = code & 0x3ff; break;
				case 0x04: vif1Regs.itops = code & 0x3ff; break;
				case 0x05: vif1Regs.mode = s.mode; break;
				case 0x20:
					vif1Regs.mask = s.mask;
					vif1.tag.size = 0;
					break;
				case 0x30:
				case 0x31:
					vif1.tag.addr = 4;
					vif1.tag.size = 0;
					break;
				default: break;
			}
		}
		// 168 in the app: the ring's room once this run has its first code (a queued program this code starts went to the ring first,
		// above); nothing else writes to the ring until Vif1TramoEnd.
		if (live && !out)
			out = vu1Thread.Vif1TramoBegin(limit);
		last_code = code;
		k += n;
		if (live && up.size)
		{
			OrbisCopy(out + copied, data + copied, (k - copied) * 4);
			copied = k;
		}
	}
	if (k == 0 || !live)
		return k;
	vif1Regs.code = last_code;
	if (unpacks)
		vif1Regs.num = 0;
	vif1.unpackcalls = calls;
	if (k > copied)
		OrbisCopy(out + copied, data + copied, (k - copied) * 4);
	vu1Thread.Vif1TramoEnd(k, s0, pSize, unpacks, data[k]); // 168 in the app
	g_forja_vif_tramos_runs.fetch_add(1, std::memory_order_relaxed);
	g_forja_vif_tramos_unpacks.fetch_add(unpacks, std::memory_order_relaxed);
	g_forja_vif_tramos_words.fetch_add(k, std::memory_order_relaxed);
	return k;
}

void ForjaVif1TramoCheck(const vifStruct& vif, const VIFregisters& regs, const void* data)
{
	if (s_tramo_pred_i >= s_tramo_pred_n)
		return; // an UNPACK no run covered (split between pieces, after a stop): nothing to compare
	const ForjaTramoPrediction& p = s_tramo_pred[s_tramo_pred_i++];
	const u32 cycle = *reinterpret_cast<const u32*>(&regs.cycle) & 0xffffu;
	const bool same = p.data == data && p.up.addr == vif.tag.addr && p.up.size == vif.tag.size && p.up.cmd == vif.tag.cmd &&
					  p.up.cmd == static_cast<u32>(vif.cmd) && p.up.usn == vif.usn && p.up.start_aligned == vif.start_aligned &&
					  vif.cl == 0 && vif.pass == 1 && p.up.num == regs.num && p.cycle == cycle && p.mode == regs.mode &&
					  p.mask == regs.mask;
	if (same)
	{
		const u64 ok = g_forja_vif_tramos_checked.fetch_add(1, std::memory_order_relaxed) + 1;
		if (ok >= 100000 && !g_forja_vif_tramos_check_only.load(std::memory_order_relaxed) &&
			g_forja_vif_tramos_wrong.load(std::memory_order_relaxed) == 0)
			g_forja_vif_tramos_mode.store(2, std::memory_order_relaxed);
		return;
	}
	if (g_forja_vif_tramos_wrong.load(std::memory_order_relaxed) == 0)
	{
		const u32 a[10] = {1, p.up.addr, p.up.size, p.up.cmd, p.up.usn, p.up.start_aligned, p.up.num, p.cycle, p.mode, p.mask};
		const u32 b[10] = {p.data == data ? 1u : 0u, vif.tag.addr, vif.tag.size, vif.tag.cmd, vif.usn, vif.start_aligned, regs.num,
						   cycle, regs.mode, regs.mask};
		memcpy(g_forja_vif_tramos_first_wrong[0], a, sizeof(a));
		memcpy(g_forja_vif_tramos_first_wrong[1], b, sizeof(b));
	}
	g_forja_vif_tramos_wrong.fetch_add(1, std::memory_order_release);
	g_forja_vif_tramos_mode.store(0, std::memory_order_relaxed);
	s_tramo_pred_n = s_tramo_pred_i = 0;
}

//------------------------------------------------------------------
// VifCode Transfer Interpreter (Vif0/Vif1)
//------------------------------------------------------------------

// Interprets packet
_vifT void vifTransferLoop(u32* &data) {
	vifStruct& vifX = GetVifX;

	u32& pSize = vifX.vifpacketsize;

	int ret = 0;

	// 202 in the app: what can't change during the loop, read once instead of at every code (Shadow of the Colossus' heavy view: ~2.8
	// million VIF1 codes a second; the 201's samples had ~5 % of the EE in these checks: "VIF en tramos"' five loads, the VIF thread's
	// thread-local mark, the 193's meter, the fast codes' switch and the 150's counters).
	const int tramos = (idx && THREAD_VU1) ? g_forja_vif_tramos_mode.load(std::memory_order_relaxed) : 0;
	const bool vif_fast = g_orbis_vif_fast.load(std::memory_order_relaxed) != 0;
	const bool diag = idx && OrbisEEDiag::on.load(std::memory_order_relaxed) == 1; // 240: not the kernel meter's 2 (vm-ee-nucleo)
	// 203 in the app: an UNPACK whose data is all in this piece, set up and sent to the VU thread's ring in one go, as pass 1 and pass 2
	// would (vifUnpackSetup, then nVifUnpack's whole-transfer branch): no second trip round this loop, no two indirect calls through
	// the handler table, none of nVifUnpack's checks for what can't happen here. Only on the VU thread's ring (MTVU), with "VIF en
	// tramos" and "VIF sin copia" off and no split UNPACK pending; flags/vifslow (the fast codes' switch) turns it off with them.
	const bool upk_whole = idx && THREAD_VU1 && vif_fast && tramos == 0 && g_forja_vif_nocopy_mode.load(std::memory_order_relaxed) == 0;
#if defined(PCSX2_PS4)
	const bool on_thread = idx && ForjaVifT::t_on_thread;
	const bool meter = idx && !on_thread && g_forja_vifm_on;
	// 212 in the app: the inner loop (above), only where every code it takes would go one of the fast ways below anyway.
	const bool inner = idx && vif_fast && tramos == 0 && !on_thread && !meter && !diag &&
					   !(IsDevBuild && TraceLogging.EE.VIFcode.IsActive()) && g_forja_vif_inner.load(std::memory_order_relaxed) != 0;
	const bool rec = idx && g_forja_vifrec_buf != nullptr; // 220 in the app
	if (rec)
		ForjaVifRec(pSize, 3);
	if (!on_thread) // 195 in the app: vif1Regs.stat is the EE's
#endif
	{
		vifXRegs.stat.VPS |= VPS_TRANSFERRING;
		vifXRegs.stat.ER1  = false;
	}
	if (idx)
		s_tramo_pred_n = s_tramo_pred_i = 0; // 167 in the app: predictions don't outlive the loop
	//VIF_LOG("Starting VIF%d loop, pSize = %x, stalled = %x", idx, pSize, vifX.vifstalled.enabled );
	while (pSize > 0 && !vifX.vifstalled.enabled) {

#if defined(PCSX2_PS4)
		// 212 in the app, "Bucle rápido del VIF1" (g_forja_vif_inner, above). Entered between codes only (cmd and pass 0) and with no
		// interrupt pending, so the get-new-code step below would leave irq as it is (no code here has the interrupt bit) and store the
		// code in VIF1_CODE, which each code here does. It leaves with the code it doesn't take still unread: the steps below take it.
		if (inner && !vifX.cmd && !vifX.pass && !vifX.irq)
		{
			u32* d = data;
			u32 left = pSize;
			u32 taken = 0;
			while (left > 0 && !vifX.vifstalled.enabled)
			{
				const u32 code = d[0];
				if (static_cast<s32>(code) < 0)
					break; // the interrupt bit: the usual way
				const u32 cmd = code >> 24;
				if (cmd == 0) // NOP (vk-285-96's fast path below)
				{
					// 492 in the app: a run of them at once but the last, that goes on as always (VIF1_CODE, and the look at what comes after).
					// Bully's lists have runs of over a hundred: ~1 % of the EE thread.
					if (left >= 8 && !rec && !vifX.queued_program && g_forja_ahorro_on)
					{
						const __m128i high = _mm_set1_epi32(static_cast<int>(0xff000000u));
						u32 n = 1;
						while (n + 8 <= left)
						{
							const __m128i a = _mm_loadu_si128(reinterpret_cast<const __m128i*>(d + n));
							const __m128i b = _mm_loadu_si128(reinterpret_cast<const __m128i*>(d + n + 4));
							if (!_mm_testz_si128(_mm_or_si128(a, b), high))
								break;
							n += 8;
						}
						while (n < left && !(d[n] & 0xff000000u))
							n++;
						d += n - 1;
						left -= n - 1;
						taken += n - 1;
					}
					if (rec)
						ForjaVifRec(code, 0); // 220
					vifXRegs.code = d[0]; // 492: it may be a later one
					if (vifX.queued_program)
						vifExecQueue(idx);
					if (left > 1 && ((d[1] >> 24) & 0x7f) == 0x6 && (d[1] & 0x1)) // is mskpath3 next
					{
						vifX.vifstalled.enabled = VifStallEnable(vifXch);
						vifX.vifstalled.value = VIF_TIMING_BREAK;
					}
					d += 1;
					left -= 1;
					taken++;
					continue;
				}
				if (cmd <= 0x05) // STCYCL, OFFSET, BASE, ITOP, STMOD (vk-285-102's fast path below; VIF1)
				{
					if (rec)
						ForjaVifRec(code, 0); // 220
					vifXRegs.code = code;
					switch (cmd)
					{
						case 0x05: vifXRegs.mode = code & 0x3; break;
						case 0x01: *reinterpret_cast<u32*>(&vifXRegs.cycle) = code & 0xffffu; break;
						case 0x03: vif1Regs.base = code & 0x3ff; break;
						case 0x02:
							ForjaVifT::DbfSet(false); // 195 in the app
							vif1Regs.ofst = code & 0x3ff;
							vif1Regs.tops = vif1Regs.base;
							break;
						default: vifXRegs.itops = code & 0x3ff; break; // 0x04
					}
					d += 1;
					left -= 1;
					taken++;
					continue;
				}
				if (upk_whole && cmd >= 0x60) // the 203's whole UNPACK below (cmd < 0x80: no interrupt bit)
				{
					if (rec) // 220
					{
						if (cmd & 0x10)
							ForjaVifRec(vif1Regs.mask, 5);
						ForjaVifRec(code, 1);
					}
					vifXRegs.code = code;
					vifX.cmd = cmd;
					pSize = left; // vifUnpackSetup reads the words left (start_aligned)
					vifUnpackSetup<idx>(d); // pass 1: the code word
					d += 1;
					left -= 1;
					taken++;
					const u32 words = vifX.tag.size;
					if (words <= left && nVif[idx].bSize == 0 && !vifX.vifstalled.enabled)
					{
						vu1Thread.VifUnpack(vifX, vifXRegs, reinterpret_cast<const u8*>(d), (words << 2) + 4, 0);
						vifX.pass = 0;
						vifX.tag.size = 0;
						vifX.cmd = 0;
						vifXRegs.num = 0;
						d += words;
						left -= words;
						g_forja_upk_whole.store(g_forja_upk_whole.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
						continue;
					}
					break; // a split one (cmd and pass set): pass 2 the usual way
				}
				break; // any other code: the usual way, unread
			}
			data = d;
			pSize = left;
			g_forja_vif_inner_codes += taken;
			if (pSize == 0 || vifX.vifstalled.enabled)
				break; // what the outer loop's test would do now
		}
#endif

		// 167 in the app, "VIF en tramos": a run of codes only the VU1 needs goes to the VU thread in one piece (mode 2), or (mode 1) the
		// walk predicts its UNPACKs for the normal path to compare.
		if (tramos && !vifX.cmd && !vifX.pass && !vifX.irq) // 202 in the app: the mode read once
		{
			if (tramos == 2)
			{
				const u32 n = ForjaVif1Tramo(data, pSize, true);
				if (n)
				{
					data += n;
					pSize -= n;
					continue;
				}
			}
			else if (tramos == 1 && s_tramo_pred_i == s_tramo_pred_n)
				ForjaVif1Tramo(data, pSize, false);
		}

#if defined(PCSX2_PS4)
		// 197 in the app: a DIRECT/DIRECTHL the EE started (often in a DMA tag's two words) goes on into the next piece, and its data goes
		// to the GIF, which is the EE's. The 196 closed here: the VIF thread fed the GIF while the EE ran it (Gif_Unit::Execute found
		// GIF_STAT.APATH at 0 in the middle of a packet). The check below only saw new codes.
		if (on_thread && vifX.cmd && ((vifX.cmd & 0x7f) == 0x50 || (vifX.cmd & 0x7f) == 0x51))
		{
			ForjaVifT::t_hit_hard = true;
			ForjaVifT::g_direct_left.fetch_add(1, std::memory_order_relaxed);
			break;
		}
#endif
		if(!vifX.cmd) { // Get new VifCode
#if defined(PCSX2_PS4)
			// 195 in the app, "VIF en su hilo": the VIF thread leaves a hard code (and all after it in the piece) to the EE.
			if (on_thread && ForjaVifT::IsHardForThread(data, pSize))
			{
				ForjaVifT::t_hit_hard = true;
				break;
			}
#endif

			if(!vifXRegs.err.MII)
			{
				if(vifX.irq && !CHECK_VIF1STALLHACK)
					break;

				vifX.irq      |= data[0] >> 31;
			}

#if defined(PCSX2_PS4)
			if (rec) // 220 in the app
			{
				if ((data[0] >> 24 & 0x70) == 0x70)
					ForjaVifRec(vif1Regs.mask, 5);
				ForjaVifRec(data[0], 2);
			}
#endif
			vifXRegs.code = data[0];
			vifX.cmd	  = data[0] >> 24;
#if defined(PCSX2_PS4)
			if (meter) // 193 in the app: the piece's codes and its first hard one (EE only; 202: with vm-vif-medidor)
			{
				const u32 c = vifX.cmd & 0x7f;
				const int hb = (vifX.cmd & 0x80) ? 7 : c == 0x50 ? 0 : c == 0x51 ? 1 : c == 0x11 ? 2 : c == 0x13 ? 3 : c == 0x15 ? 4 : c == 0x07 ? 5 :
								 c == 0x06 ? 6 : -1;
				if (hb >= 0)
				{
					if (!s_forja_vifm_hard)
						s_forja_vifm_first_hard = s_forja_vifm_codes;
					s_forja_vifm_hard = true;
					g_forja_vifm_hardcodes++;
					g_forja_vifm_hard_by[hb]++;
				}
				s_forja_vifm_codes++;
			}
#endif
			if (diag) // 202 in the app: read once
				ORBIS_EEDIAG(OrbisEEDiag::vif1_codes[vifX.cmd & 0x7f]++; OrbisEEDiag::vif1_irq_codes += vifX.cmd >> 7); // vk-285-100; 150


			VIF_LOG("New VifCMD %x tagsize %x irq %d", vifX.cmd, vifX.tag.size, vifX.irq);
			if (IsDevBuild && TraceLogging.EE.VIFcode.IsActive()) {
				// Pass 2 means "log it"
				vifCmdHandler[idx][vifX.cmd & 0x7f](2, data);
			}
		}

		// PS5 port (vk-285-96): a NOP (code 0, no IRQ bit) without the handler table's indirect call:
		// vifCode_Nop's pass 1, step for step. Shadow of the Colossus's VIF1 lists have enough of them
		// that the handler was ~1.7% of the EE thread at its heaviest view (vk-285-95's profile).
		if (vifX.cmd == 0 && vifX.pass == 0)
		{
			if (vifX.queued_program)
				vifExecQueue(idx);
			if (pSize > 1 && ((data[1] >> 24) & 0x7f) == 0x6 && (data[1] & 0x1)) // is mskpath3 next
			{
				vifX.vifstalled.enabled = VifStallEnable(vifXch);
				vifX.vifstalled.value = VIF_TIMING_BREAK;
			}
			data  += 1;
			pSize -= 1;
			continue;
		}

		// PS5 port (vk-285-102): the simple register codes too (pass 1 of vifCode_STMod, _STCycl, _Base, _Offset
		// and _ITop, step for step), without the handler table's indirect call. Shadow of the Colossus's heavy
		// view, per second: STMOD 1.54M, STCYCL 0.43M, BASE and OFFSET 0.18M each (of 11.6M VIF1 codes,
		// vk-285-101's [vifcodes]). IRQ-bit forms (cmd | 0x80) still take the table. flags/vifslow turns
		// these off, live. Needs proper testing.
		if (vifX.pass == 0 && vifX.cmd <= 0x05 && vif_fast) // 202 in the app: read once
		{
			bool done = true;
			switch (vifX.cmd)
			{
				case 0x05: // STMOD
					vifXRegs.mode = vifXRegs.code & 0x3;
					break;
				case 0x01: // STCYCL (whole-word store, as vk-285-99's vifCode_STCycl)
					*reinterpret_cast<u32*>(&vifXRegs.cycle) = vifXRegs.code & 0xffffu;
					break;
				case 0x03: // BASE (VIF1 only)
					if (!idx)
						done = false;
					else
						vif1Regs.base = vif1Regs.code & 0x3ff;
					break;
				case 0x02: // OFFSET (VIF1 only)
					if (!idx)
						done = false;
					else
					{
#if defined(PCSX2_PS4)
						ForjaVifT::DbfSet(false); // 195 in the app
#else
						vif1Regs.stat.DBF = false;
#endif
						vif1Regs.ofst = vif1Regs.code & 0x3ff;
						vif1Regs.tops = vif1Regs.base;
					}
					break;
				case 0x04: // ITOP
					vifXRegs.itops = vifXRegs.code & 0x3ff;
					break;
				default:
					done = false;
					break;
			}
			if (done)
			{
				vifX.cmd = 0;
				data += 1;
				pSize -= 1;
				continue;
			}
		}

		if (upk_whole && vifX.cmd >= 0x60 && vifX.cmd < 0x80 && vifX.pass == 0) // 203 in the app (no interrupt bit)
		{
			vifUnpackSetup<idx>(data); // pass 1: the code word
			data += 1;
			pSize -= 1;
			const u32 words = vifX.tag.size;
			if (words <= pSize && nVif[idx].bSize == 0 && !vifX.vifstalled.enabled) // the loop checks a stall before pass 2 too
			{
				// nVifUnpack's whole transfer on the VU thread: the data and the word after it (4 bytes more, as there).
				vu1Thread.VifUnpack(vifX, vifXRegs, reinterpret_cast<const u8*>(data), (words << 2) + 4, 0);
				vifX.pass = 0;
				vifX.tag.size = 0;
				vifX.cmd = 0;
				vifXRegs.num = 0;
				data += words;
				pSize -= words;
				g_forja_upk_whole.store(g_forja_upk_whole.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
			}
			continue; // a split one: pass 2 the usual way, next time round
		}
		ret = vifCmdHandler[idx][vifX.cmd & 0x7f](vifX.pass, data);
		data   += ret;
		pSize  -= ret;
		if (vifX.vifstalled.enabled)
		{
			int current_STR = idx ? vif1ch.chcr.STR : vif0ch.chcr.STR;
			if (!current_STR)
				DevCon.Warning("Warning! VIF%d stalled during FIFO transfer!", idx);
		}
	}
}

#if defined(PCSX2_PS4)
// ---------------------------------------------------------------------------------------------------------------------------------
// 195 in the app, "VIF en su hilo" (informes/VIF_HILO_PROPIO_PLAN_2026-11-22.md). Shadow of the Colossus' heavy view: ~440,000 VIF1
// pieces a second that only feed the VU1 (~5 codes each) took ~30 % of the EE (the 193). The EE copies each piece into a queue and
// counts it as transferred (the DMA, its tags and its timing stay on the EE: g_vif1Cycles goes by size); the VIF thread runs the same
// vifTransferLoop on it, with the same VIF state, writing the same packets into the VU1's ring. Before a hard code (DIRECT/DIRECTHL,
// FLUSH/FLUSHA/MSCALF, MARK, MSKPATH3, the interrupt bit, or a program while the VU1 shows busy) it stops, and the EE runs from there
// at its next event. The EE waits for the queue to empty before it reads or writes the VIF1's registers, writes the VU1's ring itself,
// starts a GIF DMA, saves or loads a state, or resets the VIF1.
namespace ForjaVifT
{
	std::atomic<int> g_mode{0}; // 0 off, 1 on (ps4/vm/main.cpp, [Forja] VifHilo)
	static thread_local int t_in_drain = 0;
	std::atomic<u64> g_skip_cycles{0};
	std::atomic<u32> g_mtvu_gif_pending{0};
	std::atomic<u32> g_stopped{0};
	std::atomic<u64> g_pieces_thread{0}, g_pieces_inline{0}, g_stops{0}, g_drains{0}, g_full_waits{0}, g_stalls_left{0};
	std::atomic<u64> g_inline_why[4] = {}, g_breaks_through{0}, g_discards{0}, g_long_waits{0}; // 196 in the app
	std::atomic<u64> g_direct_left{0}, g_offset_pieces{0}; // 197 in the app
	std::atomic<u64> g_wait_ticks[10] = {}, g_wait_n[10] = {}, g_sleeps{0}; // 198 in the app
	std::atomic<u64> g_thread_busy_ticks{0}, g_mtvu_polls{0}; // 199 in the app
	static constexpr u32 kCap = 1u << 20; // words (4 MB)
	static constexpr u32 kWrap = 0xffffffffu;
	static u32* s_q = nullptr;
	static std::atomic<u32> s_head{0}, s_tail{0};
	static std::atomic<bool> s_busy{false};
	static u32 s_stop_pos = 0, s_stop_left = 0, s_stop_next = 0; // written by the thread before g_stopped
	std::atomic<bool> s_started{false}; // 240 in the app: read by ForjaVifThread.h's inline checks
	static bool s_dbf = false; // the thread's DBF while it owns the VIF1's state
	static bool s_ee_owns_dbf = true; // after a drain the EE's vif1Regs.stat.DBF is the one; the next push hands it over
	static std::thread::id s_ee_tid;
	// 198 in the app: the thread sleeps here when it has nothing to do or waits for the EE (the 195-197 spun: on the helpers' core, at a
	// higher priority than the disc reader, the log writer and the GS flip, it kept them off the core; the EE waited for the disc and
	// the thread for the EE: the 197's hang, its log cut short and its 17 ms flips). The EE wakes it after each piece and each stop.
	static Threading::WorkSema* s_wake = nullptr;
	bool DbfGet() { return t_on_thread ? s_dbf : vif1Regs.stat.DBF; }
	void DbfSet(bool v)
	{
		if (t_on_thread)
			s_dbf = v;
		else
			vif1Regs.stat.DBF = v;
	}
	static bool s_off_for_good = false; // something the thread can't follow showed up (an interrupt bit through the EE): EE only

	bool IsHardForThread(const u32* data, u32 pSize)
	{
		const u32 w = data[0];
		const u32 c = (w >> 24) & 0x7f;
		if (w & 0x80000000u)
			return true;
		switch (c)
		{
			case 0x06: case 0x07: case 0x11: case 0x13: case 0x15: case 0x50: case 0x51:
				return true;
			case 0x00: // a NOP that announces MSKPATH3 stalls
				return pSize > 1 && ((data[1] >> 24) & 0x7f) == 0x6 && (data[1] & 0x1);
			case 0x10: case 0x14: case 0x17: // FLUSHE, MSCAL, MSCNT: the EE handles a VU1 that shows busy (or stopped by a T bit)
				return (VU0.VI[REG_VPU_STAT].UL & 0x500) != 0;
			default:
				return false;
		}
	}

	static void ThreadMain()
	{
		t_on_thread = true;
		PS4ThreadAffinity::PinCurrentThreadToVif();
		u32 idle = 0;
		for (;;)
		{
			if (g_stopped.load(std::memory_order_acquire))
			{
				if (++idle < 1024) // the EE usually takes a stop at its next event, a few microseconds away
				{
					__builtin_ia32_pause();
					continue;
				}
				idle = 0;
				g_sleeps.fetch_add(1, std::memory_order_relaxed);
				s_wake->WaitForWork(); // 198 in the app
				continue;
			}
			const u32 tail = s_tail.load(std::memory_order_relaxed);
			const u32 head = s_head.load(std::memory_order_acquire);
			if (tail == head)
			{
				if (++idle < 1024)
				{
					__builtin_ia32_pause();
					continue;
				}
				idle = 0;
				g_sleeps.fetch_add(1, std::memory_order_relaxed);
				s_wake->WaitForWork(); // 198 in the app (the 195-197: usleep(20) after 4000 spins)
				continue;
			}
			idle = 0;
			const u32 n = s_q[tail];
			if (n == kWrap)
			{
				s_tail.store(0, std::memory_order_release);
				continue;
			}
			s_busy.store(true, std::memory_order_relaxed);
			const u64 busy_t0 = __builtin_ia32_rdtsc(); // 199 in the app
			u32* data = &s_q[tail + 1];
			t_hit_hard = false;
			vif1.vifpacketsize = n;
			vifTransferLoop<1>(data);
			const u32 left = vif1.vifpacketsize;
			if (left > 0 || t_hit_hard || vif1.vifstalled.enabled)
			{
				s_stop_pos = tail + 1 + (n - left);
				s_stop_left = left;
				s_stop_next = tail + 1 + n;
				g_stops.fetch_add(1, std::memory_order_relaxed);
				g_thread_busy_ticks.fetch_add(__builtin_ia32_rdtsc() - busy_t0, std::memory_order_relaxed);
				s_busy.store(false, std::memory_order_relaxed);
				g_stopped.store(1, std::memory_order_release);
				continue;
			}
			vifExecQueue(1);
			g_pieces_thread.fetch_add(1, std::memory_order_relaxed);
			g_thread_busy_ticks.fetch_add(__builtin_ia32_rdtsc() - busy_t0, std::memory_order_relaxed);
			s_tail.store(tail + 1 + n, std::memory_order_release);
			s_busy.store(false, std::memory_order_release);
		}
	}

	bool OnSlow()
	{
		if (g_mode.load(std::memory_order_relaxed) == 0 || s_off_for_good || !THREAD_VU1)
			return false;
		if (!s_started.load(std::memory_order_acquire))
		{
			s_q = static_cast<u32*>(_aligned_malloc(sizeof(u32) * kCap, 64));
			if (!s_q)
			{
				s_off_for_good = true;
				return false;
			}
			s_ee_tid = std::this_thread::get_id();
			s_wake = new Threading::WorkSema(); // 198 in the app
			s_started.store(true, std::memory_order_release);
			std::thread(ThreadMain).detach();
		}
		return true;
	}

	bool PendingSlow()
	{
		return s_started.load(std::memory_order_relaxed) &&
			   (s_tail.load(std::memory_order_acquire) != s_head.load(std::memory_order_relaxed) || s_busy.load(std::memory_order_acquire) ||
				   g_stopped.load(std::memory_order_acquire));
	}

	// The EE's share of what the thread did: the MTVU GIF transfer after its programs, and the cycle skip's cycles.
	void ApplyPending()
	{
		if (t_on_thread)
			return;
		// 196 in the app: one MTVU GIF transfer per VU1 program the thread started, as ExecuteVU does on the EE. Each tells the GS thread
		// to take one PATH1 packet from the VU thread's queue; the 195 sent one per event, so the GS thread took them late (the missing
		// horse and rider, the white screen), the VU thread's packet queue filled (65,536 packets, ~2 frames of Shadow) and the VU
		// thread, the VIF thread and the EE all waited for each other (the hang).
		if (g_mtvu_gif_pending.load(std::memory_order_relaxed))
		{
			for (u32 n = g_mtvu_gif_pending.exchange(0, std::memory_order_acq_rel); n; n--)
				gifUnit.TransferGSPacketData(GIF_TRANS_MTVU, NULL, 0);
			vu1Thread.Get_MTVUChanges(); // 199 in the app: as ExecuteVU does after its GS turn
		}
		if (g_skip_cycles.load(std::memory_order_relaxed))
		{
			const u64 sk = g_skip_cycles.exchange(0, std::memory_order_acq_rel);
			cpuRegs.cycle += sk;
			VU0.cycle += sk;
		}
	}

	// EE: the thread stopped before a hard code; run from there to the piece's end, the usual way. False if it stalled again.
	bool ServiceStop()
	{
		if (!g_stopped.load(std::memory_order_acquire) || std::this_thread::get_id() != s_ee_tid)
			return !g_stopped.load(std::memory_order_acquire);
		t_in_drain++;
		vif1Regs.stat.DBF = s_dbf; // the thread's DBF, for the EE's run
		ApplyPending(); // 196 in the app: the thread's programs before the EE's codes (their PATH1 before this DIRECT's PATH2)
		if (vif1.vifstalled.enabled)
		{
			if (vif1.waitforvu && (VU0.VI[REG_VPU_STAT].UL & 0x500))
			{
				t_in_drain--;
				return false;
			}
			vif1.vifstalled.enabled = false;
			vif1.waitforvu = false;
			vif1Regs.stat.VEW = false;
		}
		bool done = true;
		while (s_stop_left > 0)
		{
			u32* data = &s_q[s_stop_pos];
			vif1.vifpacketsize = s_stop_left;
			vifTransferLoop<1>(data);
			const u32 left = vif1.vifpacketsize;
			s_stop_pos += s_stop_left - left;
			s_stop_left = left;
			if (left == 0)
				break;
			// 196 in the app: a timing break (after a DIRECT, before MSKPATH3...) only gives the DMA a turn, and here the DMA already ran
			// ahead: go on. A real wait (the GIF busy: VGW; the VU1: waitforvu; an interrupt) waits for the EE's next event.
			if (vif1.vifstalled.enabled && vif1.vifstalled.value == VIF_TIMING_BREAK && !vif1Regs.stat.VGW && !vif1.waitforvu && !vif1.irq)
			{
				vif1.vifstalled.enabled = false;
				g_breaks_through.fetch_add(1, std::memory_order_relaxed);
				continue;
			}
			g_stalls_left.fetch_add(1, std::memory_order_relaxed);
			done = false;
			break;
		}
		if (done && vif1.vifstalled.enabled && vif1.vifstalled.value == VIF_TIMING_BREAK && !vif1Regs.stat.VGW && !vif1.waitforvu && !vif1.irq)
			vif1.vifstalled.enabled = false; // 196: a break at the piece's end, the same
		if (done)
		{
			if (vif1.irq)
				s_off_for_good = true; // an interrupt bit: its stall and IRQ belong to the DMA, which already ran ahead; EE only from here
			vifExecQueue(1);
			s_dbf = vif1Regs.stat.DBF; // back to the thread
			s_tail.store(s_stop_next, std::memory_order_release);
			g_stopped.store(0, std::memory_order_release);
			s_wake->NotifyOfWork(); // 198 in the app
		}
		t_in_drain--;
		return done;
	}

	// EE: until the queue is empty (or a hard code can't go on yet: then as far as it can).
	void FullDrain(int site)
	{
		if (t_on_thread || t_in_drain || !s_started.load(std::memory_order_relaxed) || std::this_thread::get_id() != s_ee_tid)
			return;
		t_in_drain++;
		g_drains.fetch_add(1, std::memory_order_relaxed);
		u32 spins = 0;
		u64 t0 = 0;
		bool warned = false;
		for (;;)
		{
			if (g_stopped.load(std::memory_order_acquire))
			{
				t_in_drain--;
				const bool ok = ServiceStop();
				t_in_drain++;
				if (!ok)
					break;
				continue;
			}
			if (s_tail.load(std::memory_order_acquire) == s_head.load(std::memory_order_relaxed) && !s_busy.load(std::memory_order_acquire))
				break;
			if (++spins == 1)
			{
				g_full_waits.fetch_add(1, std::memory_order_relaxed);
				t0 = __builtin_ia32_rdtsc();
			}
			// 196 in the app: the VU1 programs the thread starts while the EE waits get their GS turn now, or the VU thread can wait for
			// room in its packet queue, the VIF thread for room in the VU1's ring, and the EE for the VIF thread.
			ApplyPending();
			if ((spins & 0x3fff) == 0)
				MTGS::ForjaWake(); // and the GS thread hears of it
			if (!warned && (spins & 0xffff) == 0 && __builtin_ia32_rdtsc() - t0 > 4000000000ull)
			{
				warned = true;
				g_long_waits.fetch_add(1, std::memory_order_relaxed);
				Console.Error("VIF thread (196 in the app): the EE has waited over 2 s for it: head=%u tail=%u busy=%d stopped=%u stop_left=%u",
					s_head.load(std::memory_order_relaxed), s_tail.load(std::memory_order_relaxed), s_busy.load(std::memory_order_relaxed) ? 1 : 0,
					g_stopped.load(std::memory_order_relaxed), s_stop_left);
			}
			__builtin_ia32_pause();
		}
		if (spins) // 198 in the app: the meter of the EE's waits
		{
			const int k = (site >= 0 && site < 10) ? site : 9;
			g_wait_ticks[k].fetch_add(__builtin_ia32_rdtsc() - t0, std::memory_order_relaxed);
			g_wait_n[k].fetch_add(1, std::memory_order_relaxed);
		}
		ApplyPending();
		if (!g_stopped.load(std::memory_order_acquire) && !s_ee_owns_dbf) // empty: the EE takes the DBF back
		{
			vif1Regs.stat.DBF = s_dbf;
			s_ee_owns_dbf = true;
		}
		vif1Regs.stat.VPS = VPS_IDLE;
		t_in_drain--;
	}

	void EventHook()
	{
		if (std::this_thread::get_id() != s_ee_tid)
			return;
		ApplyPending(); // 196 in the app: before the EE runs a hard code
		if (g_stopped.load(std::memory_order_relaxed))
			ServiceStop();
	}

	void Discard()
	{
		if (t_on_thread || t_in_drain || !s_started.load(std::memory_order_relaxed) || std::this_thread::get_id() != s_ee_tid)
			return;
		FullDrain(5);
		if (!g_stopped.load(std::memory_order_acquire))
			return;
		// The thread waits on g_stopped and reads s_tail only after it clears: what's left goes.
		s_tail.store(s_head.load(std::memory_order_relaxed), std::memory_order_release);
		s_stop_left = 0;
		if (!s_ee_owns_dbf)
		{
			vif1Regs.stat.DBF = s_dbf;
			s_ee_owns_dbf = true;
		}
		vif1.vifstalled.enabled = false;
		g_discards.fetch_add(1, std::memory_order_relaxed);
		g_stopped.store(0, std::memory_order_release);
		s_wake->NotifyOfWork(); // 198 in the app
	}

	static bool Push(const u32* data, u32 n);

	// 199 in the app: the queue is full: wait for room for this piece (the 195-198 waited for the whole queue to empty: 14.6 % of the
	// EE in the 198). Stops are taken and the GS gets its turns meanwhile. False: the piece goes the usual way (after a full drain).
	static bool PushWaiting(const u32* data, u32 n)
	{
		const u64 t0 = __builtin_ia32_rdtsc();
		bool ok = false;
		for (u32 spins = 1;; spins++)
		{
			if (g_stopped.load(std::memory_order_acquire) && !ServiceStop())
				break; // a real wait (the GIF, the VU1): the old way below
			ApplyPending();
			if (Push(data, n))
			{
				ok = true;
				break;
			}
			if (s_tail.load(std::memory_order_acquire) == s_head.load(std::memory_order_relaxed) && !s_busy.load(std::memory_order_acquire) &&
				!g_stopped.load(std::memory_order_acquire))
				break; // empty and still no room: never, but not a hang
			if ((spins & 0x3fff) == 0)
				MTGS::ForjaWake();
			__builtin_ia32_pause();
		}
		g_wait_ticks[8].fetch_add(__builtin_ia32_rdtsc() - t0, std::memory_order_relaxed);
		g_wait_n[8].fetch_add(1, std::memory_order_relaxed);
		if (!ok)
		{
			FullDrain(8);
			ok = Push(data, n);
		}
		return ok;
	}

	static bool Push(const u32* data, u32 n)
	{
		u32 head = s_head.load(std::memory_order_relaxed);
		const u32 tail = s_tail.load(std::memory_order_acquire);
		const u32 need = n + 1;
		if (head >= tail)
		{
			if (head + need + 1 > kCap) // no room before the end: wrap (needs room at the start, not reaching the reader)
			{
				if (need + 1 >= tail)
					return false;
				s_q[head] = kWrap;
				head = 0;
			}
		}
		else if (head + need + 1 >= tail)
			return false;
		if (s_ee_owns_dbf) // the thread is idle (the queue was drained): it takes the DBF from here
		{
			s_dbf = vif1Regs.stat.DBF;
			s_ee_owns_dbf = false;
		}
		std::memcpy(&s_q[head + 1], data, sizeof(u32) * n);
		s_q[head] = n;
		s_head.store(head + need, std::memory_order_release);
		s_wake->NotifyOfWork(); // 198 in the app
		return true;
	}
} // namespace ForjaVifT
#endif

#if defined(PCSX2_PS4)
void ForjaVifTransferLoop1(u32*& data) // 605 in the app (ForjaVifRacha.inl): what a run of tags doesn't take itself
{
	vifTransferLoop<1>(data);
}
#endif

_vifT static __fi bool vifTransfer(u32 *data, int size, bool TTE) {
	vifStruct& vifX = GetVifX;
#if defined(PCSX2_PS4)
	// 195 in the app, "VIF en su hilo": while the DMA runs, the piece goes to the VIF thread whole (no stall on the EE's side).
	if (idx && ForjaVifT::On())
	{
		ForjaVifT::EventHook();
		if (vif1ch.chcr.STR && size > 0 && !vifX.vifstalled.enabled) // 197 in the app: with an interrupt offset too
		{
			bool pushed = ForjaVifT::Push(data, static_cast<u32>(size));
			if (!pushed)
				pushed = ForjaVifT::PushWaiting(data, static_cast<u32>(size)); // 199 in the app (was a full drain)
			if (pushed)
			{
				// 197 in the app: vifTransfer's usual end for a piece that went across whole, its interrupt offset included (with TTE a DMA
				// tag's two words come with the offset at 2; the 196 left every one of those on the EE, ~13,000 a second, each a wait).
				const bool had_offset = vifX.irqoffset.enabled;
				if (had_offset)
					ForjaVifT::g_offset_pieces.fetch_add(1, std::memory_order_relaxed);
				int transferred = (had_offset ? (int)vifX.irqoffset.value : 0) + size;
				g_vif1Cycles += std::max(1, (int)((transferred * BIAS) >> 2));
				vifX.irqoffset.value = transferred % 4;
				if (!TTE)
				{
					transferred = std::min((int)vifXch.qwc, transferred >> 2);
					vifXch.madr += (transferred << 4);
					vifXch.qwc -= transferred;
					hwDmacSrcTadrInc(vifXch);
					vifX.irqoffset.enabled = false;
					if (!vifXch.qwc)
						vifX.inprogress &= ~0x1;
					else if (vifX.irqoffset.value != 0)
						vifX.irqoffset.enabled = true;
				}
				else
					vifX.irqoffset.enabled = vifX.irqoffset.value != 0;
				return true;
			}
		}
		ForjaVifT::g_inline_why[!vif1ch.chcr.STR ? 0 : size <= 0 ? 1 : vifX.vifstalled.enabled ? 2 : 3].fetch_add(1, std::memory_order_relaxed);
		ForjaVifT::FullDrain(); // anything else goes the usual way, after the queue
		ForjaVifT::g_pieces_inline.fetch_add(1, std::memory_order_relaxed);
	}
#endif

	// PS5 port (vk-285-84): with EmuCore/Speedhacks/OrbisMTVUBatch on, the MTVU packets this transfer
	// writes (unpacks, MSCAL/MSCNT, STROW...) wake the VU thread once, at the end, instead of each doing
	// a locked add on the semaphore state (MTVU.h, m_defer_kicks). Needs proper testing.
	struct OrbisKickBatch
	{
		bool active = false, was = false;
		~OrbisKickBatch() { if (active) vu1Thread.EndKickBatch(was); }
	} orbis_batch;
	if (idx && THREAD_VU1)
	{
		orbis_batch.was = vu1Thread.BeginKickBatch();
		orbis_batch.active = true;
	}

	// irqoffset necessary to add up the right qws, or else will spin (spiderman)
	int transferred = vifX.irqoffset.enabled ? vifX.irqoffset.value : 0;

	vifX.vifpacketsize = size;
#if defined(PCSX2_PS4)
	u64 forja_vifm_t0 = 0;
	const bool forja_vifm = idx && g_forja_vifm_on; // 202 in the app
	if (forja_vifm) // 193 in the app
	{
		forja_vifm_t0 = __builtin_ia32_rdtsc();
		s_forja_vifm_codes = 0;
		s_forja_vifm_hard = false;
	}
#endif
	vifTransferLoop<idx>(data);
#if defined(PCSX2_PS4)
	if (forja_vifm)
	{
		const int h = s_forja_vifm_hard ? 1 : 0;
		g_forja_vifm_pieces[h]++;
		g_forja_vifm_codes[h] += s_forja_vifm_codes;
		g_forja_vifm_ticks[h] += __builtin_ia32_rdtsc() - forja_vifm_t0;
		if (h)
			g_forja_vifm_prefix += s_forja_vifm_first_hard;
	}
#endif

	transferred += size - vifX.vifpacketsize;

	//Make this a minimum of 1 cycle so if it's the end of the packet it doesnt just fall through.
	//Metal Saga can do this, just to be safe :)
	if (!idx) g_vif0Cycles += std::max(1, (int)((transferred * BIAS) >> 2));
	else	  g_vif1Cycles += std::max(1, (int)((transferred * BIAS) >> 2));

	vifX.irqoffset.value = transferred % 4; // cannot lose the offset

	if (vifX.irq && vifX.cmd == 0) {
		VIF_LOG("Vif%d IRQ Triggering", idx);
		//Always needs to be set to return to the correct offset if there is data left.
		vifX.vifstalled.enabled = VifStallEnable(vifXch);
		vifX.vifstalled.value = VIF_IRQ_STALL;
	}

	if (!TTE) // *WARNING* - Tags CAN have interrupts! so lets just ignore the dma modifying stuffs (GT4)
	{
		transferred  = transferred >> 2;
		transferred = std::min((int)vifXch.qwc, transferred);
		vifXch.madr +=(transferred << 4);
		vifXch.qwc  -= transferred;

		hwDmacSrcTadrInc(vifXch);

		vifX.irqoffset.enabled = false;

		if(!vifXch.qwc)
			vifX.inprogress &= ~0x1;
		else if (vifX.irqoffset.value != 0)
			vifX.irqoffset.enabled = true;
	}
	else
	{
		if(vifX.irqoffset.value != 0){
			vifX.irqoffset.enabled = true;
		}else
			vifX.irqoffset.enabled = false;
	}

	vifExecQueue(idx);

	return !vifX.vifstalled.enabled;
}

// When TTE is set to 1, MADR and QWC are not updated as part of the transfer.
bool VIF0transfer(u32 *data, int size, bool TTE) {
	return vifTransfer<0>(data, size, TTE);
}
bool VIF1transfer(u32 *data, int size, bool TTE) {
	return vifTransfer<1>(data, size, TTE);
}
