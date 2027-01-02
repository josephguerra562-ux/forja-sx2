// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#include "Common.h"
#if defined(PCSX2_PS4)
#include "ForjaIopThread.h" // 397 in the app: QuiereNucleo
#include "ForjaVifThread.h" // 195 in the app, "VIF en su hilo"
#include "ForjaSinEE.h" // 344 in the app, "Cadena sin el EE"
#endif
#include "GS.h"
#include "Gif_Unit.h"
#include "MTVU.h"
#include "VUmicro.h"
#include "Vif_Dma.h"
#include "Vif_Dynarec.h"
#include "OrbisEEDiag.h" // vk-285-100
#include "common/HostSys.h" // 250 in the app: GetCPUTicks
#include <emmintrin.h> // 251 in the app: the copy's streaming stores
#include <thread> // 252 in the app: the copy thread
#include <chrono> // 253 in the app: the EE sleeps until the copy thread has left its core
#include "common/Threading.h" // 252 in the app: Threading::WorkSema
namespace PS4ThreadAffinity { int PinCurrentThreadToVif(); void HurryVif(bool hurry); void RepinVifIfPlanChanged(); bool VifSharesIop(); void YieldCore(); } // ps4/core/ThreadAffinityPS4.cpp (252: the copy thread, on the helpers' core)

extern bool g_forja_vif1_step; // R5900.cpp: 151 in the app, "VIF1 en menos turnos" (CPU_INT joins only these steps)
// 208 in the app, "Cortes del VIF1 juntos" ([Forja] VifCortesJuntos; ps4/vm/main.cpp sets it; vm-vif-cortes-separados turns it off).
// The 207's meter: ~75,000 of Shadow of the Colossus' ~204,000 event tests a second were VIF1 steps after a timing break with no
// command left (the one after each whole DIRECT, ~68,000 a second, Vif_Codes.cpp), each a whole event test. With this on, such a
// step counts as one that moved data for the 151's join (under its limit, no counter due, the IOP not owed): a break that only
// gives the DMA a turn. Never one waiting for the GIF (VGW), the VU1 (waitforvu) or an interrupt.
std::atomic<bool> g_forja_vif_breaks_join{false};
static __fi bool ForjaVif1StepMoves()
{
	if (vif1Regs.stat.VGW)
		return false;
	if (!vif1.vifstalled.enabled)
		return true;
	return vif1.vifstalled.value == VIF_TIMING_BREAK && !vif1.irq && !vif1.waitforvu &&
		g_forja_vif_breaks_join.load(std::memory_order_relaxed);
}

u32 g_vif1Cycles = 0;
// PS5 port (vk-285-99): VIF1 DMA tags read, by ID (REFE, CNT, NEXT, REF, REFS, CALL, RET, END), for the
// [eestat] line: the chains' shape decides how far ahead their tags and data can be prefetched.
u64 g_orbis_vif1_tag_ids[8] = {};
u64 g_forja_chain_vgw = 0; // 248 in the app: the VIF1's waits for the GIF (VGW set; pcsx2/Vif_Codes.cpp and vif1Interrupt)
#if defined(PCSX2_PS4)
// 249 in the app, "Cadena en bruto" (check; MTVU.cpp): the DIRECTs started and their words (pcsx2/Vif_Codes.cpp), and the chain sent.
u64 g_forja_direct_n = 0, g_forja_direct_w = 0;
extern std::atomic<int> g_forja_cadena_mode; // MTVU.cpp
extern std::atomic<int> g_forja_vif_nocopy_mode; // MTVU.cpp (175 in the app)
static bool s_forja_cad_sent = false;
static u64 s_forja_cad_tags0 = 0, s_forja_cad_direct_n0 = 0, s_forja_cad_direct_w0 = 0;
// 250 in the app, "Cadena copiada" (VifCadenaEnBruto = 2; MTVU.cpp reads it): at a chain's start the EE walks the chain's tags itself (the
// DMA's own steps, no VIF1 work) and copies every piece the DMA will send (each tag's upper two words with TTE, each tag's data) into one
// of three buffers, which the VU thread reads instead of the game's RAM; a buffer is reused once that thread is done with its chain
// (g_forja_cad_released), else that chain isn't checked. The real walk then checks each tag it reads against the copied one: the game
// changing its tags (or adding more) while the chain runs shows there. The copies' cost (host ticks), bytes and tags are counted.
extern std::atomic<u32> g_forja_cad_released; // MTVU.cpp
extern void ForjaDirectChainEnd(); // MTVU.cpp (261 in the app: the DIRECTs' GIF walk starts over)
u64 g_forja_cad_copy_n = 0, g_forja_cad_copy_bytes = 0, g_forja_cad_copy_max = 0, g_forja_cad_copy_ticks = 0, g_forja_cad_copy_tags = 0;
u64 g_forja_cad_tag_changed[4] = {}; // a tag's DMA words, its TTE words, more tags read than copied, fewer
static constexpr u32 kForjaCadBufs = 3, kForjaCadBufWords = (8u << 20) / 4, kForjaCadMaxTags = 65536;
struct ForjaCadTag
{
	u32 addr, w[4];
};
static u32 s_forja_cad_seq = 0, s_forja_cad_tagi = 0, s_forja_cad_tag_reports = 0;
static bool s_forja_cad_tagcheck = false;
bool g_forja_sinee_viva = false; // 344 in the app, "Cadena sin el EE" (ForjaSinEE.h)
static bool s_forja_sinee_usada = false; // its buffers' order isn't the chains' any more (ForjaCadBuferLibre)
static ForjaCadTag* s_forja_cad_real = nullptr; // 252 in the app: the tags the real walk read (checked at the chain's end)
// 251 in the app, "Resumen del EE" (mode 2; Proyecto D phase 2b's first step): while it copies a chain the EE reads its VIF1 codes too
// (no work on their data), so it knows from the chain's start how the VIF1's registers end, its programs, DIRECTs and the rest; at the
// chain's end that's checked against the real state. Every other chain is copied alone (the copy's own cost, without the summary) and
// the VU thread checks only the ones with a summary. Per chain: [0] copied alone, [1] with the summary (count, host ticks). Samples
// (every 8th chain, up to 8 between two heartbeats): EE cycles from start to end, data quadwords, tags, programs, FLUSHes, UNPACK words,
// DIRECT words, MPG words, the VU1's busy estimate at the start and at the end (Get_vuCycles), for phase 2b's end-of-chain timing.
struct ForjaCadSum
{
	u32 cycle, mode, mask, tops, base, ofst, itops, dbf, top, itop;
	u32 cmd, need, qwc;
	u32 execs, flushes, unpacks, unpack_w, mpgs, mpg_w, directs, direct_w, rows, odd[4]; // odd: MARK, MSKPATH3, interrupt bit, unknown
};
// The VU1's busy estimate the EE uses for each program (VU_Thread::Get_vuCycles: the last four programs' cycles, averaged).
static __fi u32 ForjaCadVuBusy()
{
	u32 s = 0;
	for (int i = 0; i < 4; i++)
		s += vu1Thread.vuCycles[i].load(std::memory_order_relaxed);
	return s >> 2;
}
static u32 s_forja_cad_sum_reports = 0;
// 252 in the app, "Copia en otro núcleo" (Proyecto D phase 2b's second step): the 251's copy and summary cost the EE ~5 ms a chain (the
// copy ~3, reading the codes ~2: the game's data comes from all over its RAM). The game doesn't touch a chain while it runs (the 250: no
// tag and no data changed), so a thread of its own on the helpers' core makes them now (one job per buffer, in order) while the EE runs
// the chain the normal way; the VU thread reads the copy as it's written (ForjaCadProgress), and at the chain's end the EE checks the
// copy's tags against the ones it read and the summary against the real end, waiting for the job if it isn't done (counted).
struct ForjaCadJob
{
	ForjaCadProgress prog;
	bool handed = false; // 356: the VU thread takes this chain's data from the copy
	u32 tadr = 0, madr = 0, qwc = 0, asr0 = 0, asr1 = 0, asp = 0, seq = 0, busy0 = 0;
	bool chain = false, tte = false, tie = false, with_sum = false;
	ForjaCadSum sum = {};
	ForjaCadTag* tagv = nullptr;
	std::atomic<u32> done{1}; // 0 queued or being copied, 1 done (the copy thread writes it last)
	bool walk = false; // 344 in the app (EE): the VU thread was told of it (g_forja_cad_released says when it's through)
};
static ForjaCadJob s_forja_cad_jobs[ForjaSinEE::kBufs]; // 344 in the app: the fourth one's buffer only with "Cadena sin el EE"
static ForjaCadJob* s_forja_cad_job = nullptr; // the running chain's job (EE)
static constexpr u32 kForjaCadCola = 256; // 579 in the app: "Cadena sin el EE" may have kListas chains asked for (it was 8)
static_assert(kForjaCadCola >= ForjaSinEE::kListas + ForjaSinEE::kBufs);
static u32 s_forja_cad_q[kForjaCadCola]; // a buffer's job, or kBufs + a list of "Cadena sin el EE"
static std::atomic<u32> s_forja_cad_qhead{0}, s_forja_cad_qtail{0};
static Threading::WorkSema* s_forja_cad_wake = nullptr;
static bool s_forja_cad_thread_on = false, s_forja_cad_thread_lost = false;
u64 g_forja_cad_ee_waits = 0, g_forja_cad_ee_wait_ticks = 0, g_forja_cad_lost = 0;
// 253 in the app: the copy thread is born on the EE's core (it takes its creator's) and the EE spun at the 252's first chain end waiting
// for it there: the thread only ran when the EE slept, the job came 0,3 s late and the copy went off for the session. Now the EE sleeps
// until the thread has moved to its own core (started), and a late job is only that chain's (late; off after 8 in a row: lost).
static std::atomic<u32> s_forja_cad_started{0};
static u32 s_forja_cad_late_run = 0;
u64 g_forja_cad_late = 0, g_forja_cad_start_us = 0;
u64 g_forja_cad_hurries = 0; // 356: chain ends where the EE raised the copy thread's priority
u64 g_forja_cad_kind_n[2] = {}, g_forja_cad_kind_ticks[2] = {};
u64 g_forja_cad_sum_n = 0, g_forja_cad_sum_ok = 0, g_forja_cad_sum_bad[4] = {}; // bad: registers, a code half done, tags, DIRECTs
u64 g_forja_cad_sum_tot[9] = {}; // execs, flushes, unpack words, DIRECT words, MPG words, STROW/STCOL, quadwords, EE cycles, busy at start
u64 g_forja_cad_sum_odd[4] = {};
u64 g_forja_cad_samples[8][10] = {};
std::atomic<u32> g_forja_cad_sample_n{0};
#endif
#if defined(PCSX2_PS4)
// 247 in the app, the "Cadena del VIF1" meter (Proyecto D's first step: gathering a whole VIF1 DMA chain and sending it raw to the VU1
// thread only works if the game doesn't look at the DMA halfway through). Chains started (dmaVIF1) and ended (vif1Interrupt), their
// tags and EE cycles from start to end, the ones cut before their end (a new start first), in normal mode and in MFIFO mode; and the
// game's reads of the D1 registers, the VIF1 registers and D_STAT while a VIF1 DMA runs (pcsx2/HwRead.cpp). EE thread only.
u64 g_forja_chain_n = 0, g_forja_chain_tags = 0, g_forja_chain_cycles = 0, g_forja_chain_cut = 0, g_forja_chain_normal = 0;
u64 g_forja_chain_mfifo = 0, g_forja_chain_reads[3] = {};
static u64 s_forja_chain_tags0 = 0, s_forja_chain_cycle0 = 0;
// 248 in the app: around the chain (Proyecto D's next question: whether a chain could go to the VU1's thread as it is). The EE cycles
// between a chain's end and the next one's start; the game's reads after the end (VIF1_STAT, the other VIF1 registers, GIF_STAT, the D1
// registers; pcsx2/HwRead.cpp) and how long after the end it first looks; the GIF DMAs (PATH3) started during a chain and outside it
// (pcsx2/Gif.cpp), and the chains that started with one running. g_forja_chain_on is read by Gif.cpp too.
bool g_forja_chain_on = false;
u64 g_forja_chain_gaps = 0, g_forja_chain_gap_cycles = 0, g_forja_chain_end_cycle = 0;
u64 g_forja_chain_p3[3] = {}, g_forja_after_reads[4] = {};
u64 g_forja_first_look_n = 0, g_forja_first_look_cycles = 0;
bool g_forja_first_look_armed = false;
static __fi u64 ForjaChainTags()
{
	u64 t = 0;
	for (const u64 v : g_orbis_vif1_tag_ids)
		t += v;
	return t + ForjaSinEE::g_etiquetas; // 344 in the app: the ones the EE didn't walk
}

// 250 in the app, "Cadena copiada": the DMA's address map for the copy (dmaGetAddr's: the scratchpad with the SPR bit, else the RAM).
const u32* ForjaCadMap(u32 addr, u32 bytes, bool& spr)
{
	if (addr & 0x80000000u)
	{
		const u32 a = addr & 0x3ff0u;
		if (a + bytes > Ps2MemSize::Scratch)
			return nullptr;
		spr = true;
		return reinterpret_cast<const u32*>(&eeMem->Scratch[a]);
	}
	const u32 a = addr & 0x1ffffff0u;
	if (static_cast<u64>(a) + bytes > Ps2MemSize::ExposedRam)
		return nullptr;
	spr = false;
	return reinterpret_cast<const u32*>(&eeMem->Main[a]);
}

// 251 in the app: words to a 16-byte aligned dst with streaming stores (the VU thread reads them ~25 ms later: nothing to keep cached),
// the last quadword padded with zeros.
static __fi void ForjaCadStream(u32* dst, const u32* src, u32 words)
{
	__m128i* d = reinterpret_cast<__m128i*>(dst);
	const __m128i* s = reinterpret_cast<const __m128i*>(src);
	u32 q = words >> 2;
	for (; q >= 4; q -= 4, s += 4, d += 4)
	{
		const __m128i a = _mm_loadu_si128(s), b = _mm_loadu_si128(s + 1), c = _mm_loadu_si128(s + 2), e = _mm_loadu_si128(s + 3);
		_mm_stream_si128(d, a);
		_mm_stream_si128(d + 1, b);
		_mm_stream_si128(d + 2, c);
		_mm_stream_si128(d + 3, e);
	}
	for (; q; q--, s++, d++)
		_mm_stream_si128(d, _mm_loadu_si128(s));
	if (const u32 r = words & 3)
	{
		alignas(16) u32 t[4] = {};
		std::memcpy(t, s, r * 4);
		_mm_stream_si128(d, _mm_load_si128(reinterpret_cast<const __m128i*>(t)));
	}
}

// 251 in the app, "Resumen del EE": one DMA piece's VIF1 codes (vifTransferLoop's steps without their work, as MTVU.cpp's CadStep reads
// them): the registers they set, the code whose data goes on into the next piece, the counts.
static void ForjaCadSumPiece(ForjaCadSum& s, const u32* d, u32 n)
{
	u32 i = 0;
	while (i < n)
	{
		if (s.need)
		{
			const u32 take = std::min(s.need, n - i);
			if (s.cmd == 0x20)
				s.mask = d[i];
			i += take;
			s.need -= take;
			if (!s.need)
				s.cmd = 0;
			continue;
		}
		const u32 code = d[i++];
		if (code >> 31)
			s.odd[2]++;
		const u32 c = (code >> 24) & 0x7f;
		switch (c)
		{
			case 0x00: // NOP
				break;
			case 0x01: s.cycle = code & 0xffff; break; // STCYCL
			case 0x02: s.ofst = code & 0x3ff, s.dbf = 0, s.tops = s.base; break; // OFFSET
			case 0x03: s.base = code & 0x3ff; break; // BASE
			case 0x04: s.itops = code & 0x3ff; break; // ITOP
			case 0x05: s.mode = code & 0x3; break; // STMOD
			case 0x06: s.odd[1]++; break; // MSKPATH3
			case 0x07: s.odd[0]++; break; // MARK
			case 0x10: // FLUSHE
			case 0x11: // FLUSH
			case 0x13: // FLUSHA
				s.flushes++;
				break;
			case 0x14: // MSCAL
			case 0x15: // MSCALF
			case 0x17: // MSCNT
				s.itop = s.itops & 0x3ff;
				s.top = s.tops & 0x3ff;
				if (s.dbf)
					s.tops = s.base, s.dbf = 0;
				else
					s.tops = s.base + s.ofst, s.dbf = 1;
				s.execs++;
				break;
			case 0x20: s.cmd = c, s.need = 1; break; // STMASK
			case 0x30: // STROW
			case 0x31: // STCOL
				s.cmd = c, s.need = 4, s.rows++;
				break;
			case 0x4a: // MPG
			{
				const u32 num = (code >> 16) & 0xff;
				s.cmd = c, s.need = num ? num * 2 : 512;
				s.mpgs++;
				s.mpg_w += s.need;
				break;
			}
			case 0x50: // DIRECT
			case 0x51: // DIRECTHL
			{
				const u32 imm = code & 0xffff;
				s.cmd = c, s.need = imm ? imm * 4 : 65536 * 4;
				s.directs++;
				s.direct_w += s.need;
				break;
			}
			default:
				if (c >= 0x60 && c != 0x67 && c != 0x77 && c != 0x7b) // UNPACK
				{
					const u32 words = ForjaUnpackWords(code, s.cycle);
					if (nVifT[c & 0x0f] == 0 || words == 0)
					{
						s.odd[3]++;
						break;
					}
					s.cmd = c, s.need = words;
					s.unpacks++;
					s.unpack_w += words;
				}
				else
					s.odd[3]++;
				break;
		}
	}
}

// Copies the VIF1 DMA about to start into buf (vif1SetupTransfer's and hwDmacSrcChainWithStack's steps; normal mode: its one piece), its
// tags into the job's list (252): 1 if copied (its words and tags out), else 4 too big, 5 too many tags, 6 outside the RAM and the scratchpad
// (MTVU.cpp's skip slots). Pieces (251: 16-byte aligned, streaming stores): a quadword with its words | SPR << 31 | TTE << 30 and its
// tag's index, then its words padded to a quadword. With sum, its VIF1 codes read too (251, "Resumen del EE").
static u32 ForjaCadCopy(ForjaCadJob& j)
{
	// 252 in the app: on the copy thread, from the job's registers; the words written so far published every 16 KB (after a fence).
	u32* const buf = j.prog.buf;
	ForjaCadSum* const sum = j.with_sum ? &j.sum : nullptr;
	u32 n = 0, tags = 0, pub = 0;
	auto piece = [&](const u32* src, u32 words, bool spr, bool tte) {
		const u32 padded = (words + 3) & ~3u;
		if (n + 4 + padded > kForjaCadBufWords)
			return false;
		// 254 in the app: word 2, the word after the piece (an UNPACK that ends the piece reads it too, as the EE's does).
		alignas(16) const u32 h[4] = {words | (spr ? 0x80000000u : 0u) | (tte ? 0x40000000u : 0u), tags ? tags - 1 : 0, src[words], 0};
		_mm_stream_si128(reinterpret_cast<__m128i*>(buf + n), _mm_load_si128(reinterpret_cast<const __m128i*>(h)));
		ForjaCadStream(buf + n + 4, src, words);
		if (sum)
		{
			ForjaCadSumPiece(*sum, src, words);
			if (!tte)
				sum->qwc += words >> 2;
		}
		n += 4 + padded;
		if (n - pub >= 4096)
		{
			_mm_sfence();
			j.prog.avail.store(n, std::memory_order_release);
			pub = n;
			if (PS4ThreadAffinity::VifSharesIop() && ForjaIop::QuiereNucleo()) // 366 in the app: that thread's turn (397: if it wants it)
				PS4ThreadAffinity::YieldCore();
		}
		return true;
	};
	if (!j.chain)
	{
		if (j.qwc)
		{
			bool spr = false;
			const u32* d = ForjaCadMap(j.madr, j.qwc * 16, spr);
			if (!d)
				return 6;
			if (!piece(d, j.qwc * 4, spr, false))
				return 4;
		}
		_mm_sfence(); // 251 in the app: the streaming stores out before the VU thread is told
		j.prog.words = n;
		j.prog.tags = 0;
		return 1;
	}
	u32 tadr = j.tadr, asr0 = j.asr0, asr1 = j.asr1, asp = j.asp;
	const bool tte = j.tte, tie = j.tie;
	for (bool done = false; !done;)
	{
		if (tags >= kForjaCadMaxTags)
			return 5;
		bool spr = false;
		const u32* t = ForjaCadMap(tadr, 16, spr);
		if (!t)
			return 6;
		ForjaCadTag& ct = j.tagv[tags++];
		ct.addr = tadr;
		std::memcpy(ct.w, t, 16);
		const u32 qwc = t[0] & 0xffff, id = (t[0] >> 28) & 7, irq = t[0] >> 31, addr = t[1];
		u32 madr = addr; // REFE, REF, REFS: the ADDR field
		switch (id)
		{
			case 0: // REFE
				tadr += 16;
				done = true;
				break;
			case 1: // CNT
				madr = tadr + 16;
				tadr = madr + qwc * 16;
				break;
			case 2: // NEXT
				madr = tadr + 16;
				tadr = addr;
				break;
			case 3: // REF
			case 4: // REFS
				tadr += 16;
				break;
			case 5: // CALL
				madr = tadr + 16;
				if (asp >= 2)
				{
					done = true; // the stack is full: the transfer ends
					break;
				}
				(asp == 0 ? asr0 : asr1) = madr + qwc * 16;
				asp++;
				tadr = addr;
				break;
			case 6: // RET
				madr = tadr + 16;
				if (asp == 2)
					tadr = asr1, asr1 = 0, asp--;
				else if (asp == 1)
					tadr = asr0, asr0 = 0, asp--;
				else
					done = true;
				break;
			default: // END
				madr = tadr + 16;
				done = true;
				break;
		}
		if (tie && irq)
			done = true;
		if (tte && !piece(t + 2, 2, spr, true))
			return 4;
		if (qwc)
		{
			bool dspr = false;
			const u32* d = ForjaCadMap(madr, qwc * 16, dspr);
			if (!d)
				return 6;
			if (!piece(d, qwc * 4, dspr, false))
				return 4;
		}
	}
	_mm_sfence(); // 251 in the app
	j.prog.words = n;
	j.prog.tags = tags;
	return 1;
}

// 252 in the app: the copy thread. Takes the jobs in order; sleeps (WorkSema) when there's none: the helpers' core has the disc reader,
// the log writer and the GS flip too (the 195-197's lesson).
static void ForjaCadThreadMain()
{
	PS4ThreadAffinity::PinCurrentThreadToVif(); // 255 in the app: core 0 or the other cluster's 5 (A/B every 5 s): the same EE (13,52 / 13,50 ms)
	s_forja_cad_started.store(1, std::memory_order_release); // 253: off the EE's core now
	u32 idle = 0;
	for (;;)
	{
		const u32 t = s_forja_cad_qtail.load(std::memory_order_relaxed);
		if (t == s_forja_cad_qhead.load(std::memory_order_acquire))
		{
			if (++idle < 256)
			{
				__builtin_ia32_pause();
				continue;
			}
			idle = 0;
			s_forja_cad_wake->WaitForWork();
			continue;
		}
		idle = 0;
		PS4ThreadAffinity::RepinVifIfPlanChanged(); // 542 in the app
		const u32 cual = s_forja_cad_q[t % kForjaCadCola];
		if (cual >= ForjaSinEE::kBufs) // 344 in the app, "Cadena sin el EE": its own copy and counts
		{
			ForjaSinEE::Copia(cual - ForjaSinEE::kBufs, kForjaCadMaxTags);
			s_forja_cad_qtail.store(t + 1, std::memory_order_release);
			continue;
		}
		ForjaCadJob& j = s_forja_cad_jobs[cual];
		const u64 t0 = GetCPUTicks();
		const u32 st = ForjaCadCopy(j);
		const u64 dt = GetCPUTicks() - t0;
		if (st == 1)
		{
			const u64 bytes = j.prog.words * 4ull;
			g_forja_cad_kind_n[j.with_sum ? 1 : 0]++;
			g_forja_cad_kind_ticks[j.with_sum ? 1 : 0] += dt;
			g_forja_cad_copy_n++;
			g_forja_cad_copy_bytes += bytes;
			g_forja_cad_copy_tags += j.prog.tags;
			if (bytes > g_forja_cad_copy_max)
				g_forja_cad_copy_max = bytes;
		}
		j.prog.avail.store(st == 1 ? j.prog.words : 0, std::memory_order_release);
		j.prog.state.store(st, std::memory_order_release);
		j.done.store(1, std::memory_order_release);
		s_forja_cad_qtail.store(t + 1, std::memory_order_release);
	}
}

// 252 in the app: the buffers (64-byte aligned), the tag lists and the thread, at the first chain copied (never freed).
static void ForjaCadStart()
{
	static bool tried = false;
	if (tried)
		return;
	tried = true;
	s_forja_cad_real = static_cast<ForjaCadTag*>(std::malloc(sizeof(ForjaCadTag) * kForjaCadMaxTags));
	if (!s_forja_cad_real)
		return;
	for (u32 k = 0; k < kForjaCadBufs; k++)
	{
		ForjaCadJob& j = s_forja_cad_jobs[k];
		void* raw = std::malloc(kForjaCadBufWords * 4 + 64);
		j.tagv = static_cast<ForjaCadTag*>(std::malloc(sizeof(ForjaCadTag) * kForjaCadMaxTags));
		if (!raw || !j.tagv)
			return;
		j.prog.buf = reinterpret_cast<u32*>((reinterpret_cast<uptr>(raw) + 63) & ~static_cast<uptr>(63));
	}
	s_forja_cad_wake = new Threading::WorkSema();
	std::thread(ForjaCadThreadMain).detach();
	s_forja_cad_thread_on = true;
	// 253 in the app: the EE sleeps (not spins) so the new thread can run on this core and move to its own; up to 2 s, once.
	const u64 t0 = GetCPUTicks();
	for (int i = 0; i < 2000 && !s_forja_cad_started.load(std::memory_order_acquire); i++)
		std::this_thread::sleep_for(std::chrono::milliseconds(1));
	g_forja_cad_start_us = (GetCPUTicks() - t0) * 1000000ull / GetTickFrequency();
	printf("[cadena] hilo de la copia %s en %llu us\n", s_forja_cad_started.load(std::memory_order_acquire) ? "listo" : "SIN ARRANCAR",
		static_cast<unsigned long long>(g_forja_cad_start_us));
	fflush(stdout);
}

// 344 in the app, "Cadena sin el EE" (ForjaSinEE.h). A buffer nobody uses: the copy thread done with it, the VU thread too with the chain
// it walked from it (the 252's), and with "Cadena sin el EE" its two readers. Without that way the chains take them in turn, as always.
static u32 ForjaCadBufersTomados() // 579 in the app: a bit for each one the chains the VU thread walks have
{
	const u32 rel = g_forja_cad_released.load(std::memory_order_acquire);
	u32 bits = 0;
	for (u32 k = 0; k < ForjaSinEE::kBufs; k++)
	{
		const ForjaCadJob& j = s_forja_cad_jobs[k];
		if (!(j.prog.buf && j.done.load(std::memory_order_acquire) && (!j.walk || static_cast<s32>(rel - j.seq) >= 0)))
			bits |= 1u << k;
	}
	return bits;
}
static int ForjaCadBuferLibre()
{
	const u32 tomados = ForjaCadBufersTomados();
	for (u32 k = 0; k < ForjaSinEE::kBufs; k++)
		if (!((tomados >> k) & 1) && ForjaSinEE::Libre(k))
			return static_cast<int>(k);
	return -1;
}

// EE, dmaVIF1: the chain about to start asked for, if it can be. It isn't walked by the VU thread then ("Cadena en bruto" has nothing of it).
static bool ForjaSinEEInicio()
{
	const int que = ForjaSinEE::Decide();
	if (!que)
		return false;
	if (s_forja_cad_sent) // the last one was cut: the VU thread still has it open, and closes it with the next one's
	{
		ForjaSinEE::NoPuede(ForjaSinEE::NO_CORTADA);
		return false;
	}
	ForjaCadStart();
	if (!s_forja_sinee_usada)
	{
		static bool s_sin_memoria = false;
		if (!s_forja_cad_thread_on || s_sin_memoria)
		{
			ForjaSinEE::NoPuede(ForjaSinEE::NO_HILO);
			return false;
		}
		ForjaCadJob& j = s_forja_cad_jobs[ForjaSinEE::kBufs - 1];
		const bool listas = ForjaSinEE::Reserva();
		void* const raw = listas ? std::malloc(kForjaCadBufWords * 4 + 64) : nullptr;
		j.tagv = raw ? static_cast<ForjaCadTag*>(std::malloc(sizeof(ForjaCadTag) * kForjaCadMaxTags)) : nullptr; // for the 252's chains in it
		if (!j.tagv) // no memory: nothing of it stays taken
		{
			std::free(raw);
			if (listas)
				ForjaSinEE::Libera();
			s_sin_memoria = true;
			ForjaSinEE::NoPuede(ForjaSinEE::NO_HILO);
			return false;
		}
		j.prog.buf = reinterpret_cast<u32*>((reinterpret_cast<uptr>(raw) + 63) & ~static_cast<uptr>(63));
		for (u32 k = 0; k < ForjaSinEE::kBufs; k++)
			ForjaSinEE::PonCopia(k, s_forja_cad_jobs[k].prog.buf, kForjaCadBufWords);
		s_forja_sinee_usada = true;
	}
	if (!s_forja_cad_started.load(std::memory_order_acquire) || s_forja_cad_thread_lost)
	{
		ForjaSinEE::NoPuede(ForjaSinEE::NO_HILO);
		return false;
	}
	const int k = ForjaSinEE::Elige(ForjaCadBufersTomados()); // 579: a place in a buffer, not a whole one
	if (k < 0)
	{
		ForjaSinEE::NoPuede(ForjaSinEE::NO_BUFER);
		return false;
	}
	g_forja_upk_chain_prog = nullptr; // its UNPACKs, programs, MPGs and DIRECTs go whole
	g_forja_upk_chain_on = false;
	g_forja_direct_chain = false;
	ForjaSinEE::Encarga(static_cast<u32>(k), ++s_forja_cad_seq, que);
	const u32 h = s_forja_cad_qhead.load(std::memory_order_relaxed);
	s_forja_cad_q[h % kForjaCadCola] = ForjaSinEE::kBufs + static_cast<u32>(k);
	s_forja_cad_qhead.store(h + 1, std::memory_order_release);
	s_forja_cad_wake->NotifyOfWork();
	return true;
}

// 250 in the app: a tag the real walk read, against the one copied at the chain's start (252: checked at the chain's end).
static void ForjaCadTagReport(const char* what, u32 i, u32 ncopy, const ForjaCadTag* c, const ForjaCadTag* r)
{
	if (s_forja_cad_tag_reports >= 8)
		return;
	s_forja_cad_tag_reports++;
	printf("[cadena] cadena %u, etiqueta %u de %u: %s", s_forja_cad_seq, i, ncopy, what);
	if (c)
		printf(" | copiada: %x %08x %08x %08x %08x", c->addr, c->w[0], c->w[1], c->w[2], c->w[3]);
	if (r)
		printf(" | al leerla: %x %08x %08x %08x %08x", r->addr, r->w[0], r->w[1], r->w[2], r->w[3]);
	printf("\n");
	fflush(stdout);
}
// 252 in the app: the real walk notes each tag it reads (vif1SetupTransfer)...
static __fi void ForjaCadTagRecord(const u32* t)
{
	const u32 i = s_forja_cad_tagi++;
	if (i < kForjaCadMaxTags)
	{
		ForjaCadTag& r = s_forja_cad_real[i];
		r.addr = vif1ch.tadr;
		std::memcpy(r.w, t, 16);
	}
}
// ...and at the chain's end they're checked against the copy's (the first difference counted and reported).
static void ForjaCadTagsCheck(const ForjaCadJob& j)
{
	const u32 nreal = s_forja_cad_tagi, ncopy = j.prog.tags, n = std::min(std::min(nreal, ncopy), kForjaCadMaxTags);
	if (!(nreal == ncopy && std::memcmp(j.tagv, s_forja_cad_real, n * sizeof(ForjaCadTag)) == 0))
	{
		for (u32 i = 0; i < n; i++)
		{
			const ForjaCadTag& c = j.tagv[i];
			const ForjaCadTag& r = s_forja_cad_real[i];
			if (c.addr != r.addr || c.w[0] != r.w[0] || c.w[1] != r.w[1])
			{
				g_forja_cad_tag_changed[0]++;
				ForjaCadTagReport("la etiqueta cambió", i, ncopy, &c, &r);
				return;
			}
			if (j.tte && (c.w[2] != r.w[2] || c.w[3] != r.w[3]))
			{
				g_forja_cad_tag_changed[1]++;
				ForjaCadTagReport("las palabras TTE de la etiqueta cambiaron", i, ncopy, &c, &r);
				return;
			}
		}
		if (nreal > ncopy)
		{
			g_forja_cad_tag_changed[2]++;
			ForjaCadTagReport("el DMA leyó más etiquetas que las copiadas (la última copiada)", n, ncopy, ncopy ? &j.tagv[ncopy - 1] : nullptr,
				n < kForjaCadMaxTags ? &s_forja_cad_real[n] : nullptr);
		}
		else if (nreal < ncopy)
		{
			g_forja_cad_tag_changed[3]++;
			ForjaCadTagReport("el DMA terminó antes que la copia (la siguiente copiada)", n, ncopy, &j.tagv[n], nullptr);
		}
	}
}
#endif
// 170 in the app, "VIF1 por adelantado" ([Forja] VifAdelanto, set at the game's start by ps4/vm/main.cpp). With the VU1 on its own thread
// the EE's VIF1 work is mostly moving the data (the 167-168 showed it: reading each packet from the game's RAM, out of the caches, and
// writing it into the VU ring). A packet's data is read at the vif1Interrupt after its tag's, and the PS5 port asked memory for its
// first 128 bytes then; God of War II's packets are ~500 bytes (~250,000 a second). Now all of it, up to 2 KB, so it's on its way
// during the EE code in between. Asking early changes nothing but when the lines arrive.
std::atomic<bool> g_forja_vif_adelanto{false};

// 239 in the app, "VIF1 de una pasada" ([Forja] VifUnaPasada; ps4/vm/main.cpp sets it; vm-vif-una-pasada-no turns it off). Two shortcuts
// for what the 238's samples showed costs the EE most in Shadow of the Colossus' VIF1 (~35 % of the EE thread, its work already squeezed by
// the 151, 202, 203, 208 and 212): not the data, the trips around it.
// - "Pasada en el sitio": a vif1Interrupt pass that ends with CPU_INT(DMAC_VIF1, ...) joining the event scan (PCSX2's rule under 4 cycles,
//   the 151's under VifMenosTurnos) with nothing else due goes on here, in the vk-285-100 loop, instead of through CPU_INT, back out to the
//   scan, the GIF, SIF0, SIF1 tests, the scan's next round and TESTINT. Exactly what that trip leaves (R5900.cpp ForjaVif1JoinTake): the
//   scan would have done nothing else (ForjaVif1JoinWould checks every pending event is not due; the EE's cycle doesn't move in the scan).
// - "Etiquetas de dos NOP": a DMA tag with TTE whose two words are NOPs (38 % of the VIF1's pieces in the 220's dump, ~273,000 a second) is
//   a whole VIF1transfer (the MTVU kick batch, vifTransfer, the loop's setup, the 212's inner loop, the end) for two NOPs. What it leaves
//   is written here directly (ForjaUnaPasadaTag).
// Mode 1 only checks: each one goes the usual way and what it leaves is compared with the prediction. Mode 2 checks first and goes on after
// 65,536 clean checks of its own (then still checks 1 in 1024); the first difference turns that shortcut off for the session.
std::atomic<int> g_forja_vif_una_pasada{0};
u64 g_forja_up_inplace_used = 0, g_forja_up_inplace_checked = 0, g_forja_up_inplace_bad = 0;
u64 g_forja_up_tag_used = 0, g_forja_up_tag_checked = 0, g_forja_up_tag_bad = 0;
static constexpr u64 kForjaUpArmAfter = 65536;
static bool s_up_inplace_armed = false, s_up_inplace_off = false;
static bool s_up_tag_armed = false, s_up_tag_off = false;
static u32 s_up_inplace_pick = 0, s_up_tag_pick = 0;
static int s_up_pending_check = 0; // the pass being checked: what ForjaVif1JoinWould said (1 PCSX2's rule, 2 the 151's)
extern int ForjaVif1JoinWould151(s32 ecycle); // R5900.cpp: the 151's part (VifMenosTurnos)
extern EE_intProcessStatus eeRunInterruptScan; // R5900.cpp
extern std::atomic<s32> g_forja_vif1_fuse; // R5900.cpp (151 in the app)
extern void ForjaVif1JoinTake(int would);
extern bool ForjaVif1JoinedNow();
extern std::atomic<int> g_forja_vif_inner; // Vif_Transfer.cpp: 212 in the app, "Bucle rápido del VIF1"
extern u64 g_forja_vif_inner_codes;
extern u64* g_forja_vifrec_buf; // Vif_Transfer.cpp: 220 in the app (the VIF1 dump)
#if defined(PCSX2_PS4)
extern bool g_forja_vifm_on; // Vif_Transfer.cpp: 193 in the app (the VIF meter)
#endif

// Whether CPU_INT(DMAC_VIF1, ecycle) at the end of a vif1Interrupt pass would join the event scan AND the scan would then do nothing before
// calling vif1Interrupt again: every other pending event not due (the scan's next round tests MTVU busy first, and GIF, SIF0, SIF1 and
// the rare ones after the VIF1: none would run; the EE's cycle doesn't move in the scan), the VIF1 not stalled, no Instant DMA (it makes
// every event due). 0 no, 1 PCSX2's rule (under 4 cycles), 2 the 151's (R5900.cpp ForjaVif1JoinWould151). 240 in the app: this part
// here, in line (the 239 called R5900.cpp for all of it: 1.42 % of the EE, and ~75 % of the passes stop at the under-4 rule).
static __fi int ForjaVif1JoinWouldHere(s32 ecycle)
{
	if (eeRunInterruptScan == INT_NOT_RUNNING || CHECK_INSTANTDMAHACK || ((cpuRegs.dmastall | cpuRegs.interrupt) & (1u << DMAC_VIF1)))
		return 0;
	for (u32 pend = cpuRegs.interrupt; pend; pend &= pend - 1)
	{
		const int n = __builtin_ctz(pend);
		if (static_cast<int>(cpuRegs.cycle - cpuRegs.sCycle[n]) >= cpuRegs.eCycle[n]) // cpuTestCycle: due
			return 0;
	}
	if (ecycle < 4)
		return 1;
	if (g_forja_vif1_fuse.load(std::memory_order_relaxed) <= 4 || !g_forja_vif1_step)
		return 0;
	return ForjaVif1JoinWould151(ecycle);
}

// At a step's CPU_INT(DMAC_VIF1, cycles): true when the pass goes on in place (the join taken here); otherwise CPU_INT runs as always (and
// ForjaUnaPasadaAfterCpuInt checks the prediction when this one was a check).
static __fi bool ForjaUnaPasadaInPlace(u32 cycles)
{
	s_up_pending_check = 0;
	const int mode = g_forja_vif_una_pasada.load(std::memory_order_relaxed);
	if (mode == 0 || s_up_inplace_off)
		return false;
	const int would = ForjaVif1JoinWouldHere(static_cast<s32>(cycles));
	if (would == 0)
		return false;
	if (s_up_inplace_armed && (++s_up_inplace_pick & 1023) != 0)
	{
		ForjaVif1JoinTake(would);
		g_forja_up_inplace_used++;
		return true;
	}
	s_up_pending_check = would;
	return false;
}

static __fi void ForjaUnaPasadaAfterCpuInt()
{
	if (!s_up_pending_check)
		return;
	const int would = s_up_pending_check;
	s_up_pending_check = 0;
	g_forja_up_inplace_checked++;
	if (!ForjaVif1JoinedNow())
	{
		g_forja_up_inplace_bad++;
		s_up_inplace_off = true;
		s_up_inplace_armed = false;
		printf("[vifunapasada] pasada en el sitio: diferencia (se esperaba que CPU_INT juntara el paso, regla %d, ciclos %d); apagada\n", would,
			static_cast<int>(cpuRegs.eCycle[DMAC_VIF1]));
		fflush(stdout);
		return;
	}
	if (!s_up_inplace_armed && g_forja_vif_una_pasada.load(std::memory_order_relaxed) == 2 &&
		g_forja_up_inplace_checked >= kForjaUpArmAfter && g_forja_up_inplace_bad == 0)
	{
		s_up_inplace_armed = true;
		printf("[vifunapasada] pasada en el sitio: %llu comprobadas sin diferencias, sigue sola (1 de cada 1024 se sigue comprobando)\n",
			static_cast<unsigned long long>(g_forja_up_inplace_checked));
		fflush(stdout);
	}
}

// vif1SetupTransfer's TTE tag (its two upper words, the interrupt offset just set to 2): true when this did the transfer (directly, or the
// usual VIF1transfer with the check); false: the caller does it as always.
static bool ForjaUnaPasadaTag(u32* words, bool& ret)
{
#if defined(PCSX2_PS4)
	const int mode = g_forja_vif_una_pasada.load(std::memory_order_relaxed);
	if (mode == 0 || s_up_tag_off)
		return false;
	const u32 w0 = words[0], w1 = words[1];
	if ((w0 >> 24) != 0 || (w1 >> 24) != 0) // both NOPs, no interrupt bit (a NOP's low bits are only kept in VIF1_CODE)
		return false;
	// What vifTransferLoop would see between codes: no command or interrupt pending, no stall, no program queued; and none of the paths that
	// take the words elsewhere or count them ("VIF en su hilo", "VIF en tramos", the dump, the VIF meter, flags/eediag).
	if (vif1.cmd || vif1.pass || vif1.irq || vif1.vifstalled.enabled || vif1.queued_program || ForjaVifT::On() ||
		g_forja_vif_tramos_mode.load(std::memory_order_relaxed) != 0 || g_forja_vifrec_buf != nullptr || g_forja_vifm_on ||
		OrbisEEDiag::on.load(std::memory_order_relaxed) == 1) // 240: the kernel meter (2, vm-ee-nucleo) leaves the VIF1 as it is
		return false;
	// The 212's inner loop takes both (and counts them) when it's on with the fast codes.
	const bool inner = g_orbis_vif_fast.load(std::memory_order_relaxed) != 0 && g_forja_vif_inner.load(std::memory_order_relaxed) != 0;
	if (s_up_tag_armed && (++s_up_tag_pick & 1023) != 0)
	{
		// vifTransfer<1>(words, 2, TTE) for two NOPs, step for step: the kick batch (nothing kicked in between: only its flush), the loop's
		// VPS and ER1, each NOP's VIF1_CODE (the second stays), the 212's count; the end: transferred = 2 (the offset) + 2, 2 cycles (BIAS 2),
		// the offset 4 % 4 = 0 so off, the packet size used up, no stall, nothing queued for vifExecQueue.
		if (THREAD_VU1)
			vu1Thread.FlushKickIfNotDeferring(); // 240: EndKickBatch(BeginKickBatch()) without the two calls
		vif1Regs.stat.VPS |= VPS_TRANSFERRING;
		vif1Regs.stat.ER1 = false;
		vif1Regs.code = w1;
		if (inner)
			g_forja_vif_inner_codes += 2;
		vif1.vifpacketsize = 0;
		g_vif1Cycles += 2;
		vif1.irqoffset.value = 0;
		vif1.irqoffset.enabled = false;
		ret = true;
		g_forja_up_tag_used++;
		return true;
	}
	// The check: the usual transfer, then what it left against the prediction.
	tVIF_STAT stat_want = vif1Regs.stat;
	stat_want.VPS |= VPS_TRANSFERRING;
	stat_want.ER1 = false;
	const u32 cycles0 = g_vif1Cycles;
	const u64 inner0 = g_forja_vif_inner_codes;
	ret = VIF1transfer(words, 2, true);
	g_forja_up_tag_checked++;
	const bool same = ret && vif1Regs.code == w1 && vif1Regs.stat._u32 == stat_want._u32 && g_vif1Cycles == cycles0 + 2 &&
					  vif1.irqoffset.value == 0 && !vif1.irqoffset.enabled && vif1.vifpacketsize == 0 && !vif1.cmd && !vif1.pass &&
					  !vif1.irq && !vif1.vifstalled.enabled && !vif1.queued_program && g_forja_vif_inner_codes == inner0 + (inner ? 2 : 0);
	if (!same)
	{
		g_forja_up_tag_bad++;
		s_up_tag_off = true;
		s_up_tag_armed = false;
		printf("[vifunapasada] etiquetas de dos NOP: diferencia (palabras %08x %08x; ret %d, CODE %08x, STAT %08x/%08x, ciclos +%u, "
			   "offset %u/%d, quedan %u, cmd %02x, irq %u, stall %d, cola %d, internas +%llu); apagada\n",
			w0, w1, ret ? 1 : 0, vif1Regs.code, vif1Regs.stat._u32, stat_want._u32, g_vif1Cycles - cycles0,
			static_cast<unsigned>(vif1.irqoffset.value), vif1.irqoffset.enabled ? 1 : 0, static_cast<unsigned>(vif1.vifpacketsize),
			static_cast<unsigned>(vif1.cmd), static_cast<unsigned>(vif1.irq), vif1.vifstalled.enabled ? 1 : 0, vif1.queued_program ? 1 : 0,
			static_cast<unsigned long long>(g_forja_vif_inner_codes - inner0));
		fflush(stdout);
	}
	else if (!s_up_tag_armed && mode == 2 && g_forja_up_tag_checked >= kForjaUpArmAfter && g_forja_up_tag_bad == 0)
	{
		s_up_tag_armed = true;
		printf("[vifunapasada] etiquetas de dos NOP: %llu comprobadas sin diferencias, sigue sola (1 de cada 1024 se sigue comprobando)\n",
			static_cast<unsigned long long>(g_forja_up_tag_checked));
		fflush(stdout);
	}
	return true;
#else
	(void)words;
	(void)ret;
	return false;
#endif
}

__fi void vif1FLUSH()
{
	if (VU0.VI[REG_VPU_STAT].UL & 0x500) // T bit stop or Busy
	{
		vif1.waitforvu = true;
		vif1.vifstalled.enabled = VifStallEnable(vif1ch);
		vif1.vifstalled.value = VIF_TIMING_BREAK;
		vif1Regs.stat.VEW = true;
	}
}

void vif1TransferToMemory()
{
	u128* pMem = (u128*)dmaGetAddr(vif1ch.madr, false);

	// VIF from gsMemory
	if (pMem == nullptr)
	{ // Is vif0ptag empty?
		Console.WriteLn("Vif1 Tag BUSERR");
		dmacRegs.stat.BEIS = true; // Bus Error
		vif1Regs.stat.FQC = 0;

		vif1ch.qwc = 0;
		vif1.done = true;
		CPU_INT(DMAC_VIF1, 0);
		return; // An error has occurred.
	}

	// MTGS concerns:  The MTGS is inherently disagreeable with the idea of downloading
	// stuff from the GS.  The *only* way to handle this case safely is to flush the GS
	// completely and execute the transfer there-after.
	//Console.Warning("Real QWC %x", vif1ch.qwc);
	const u32 size = std::min(vif1.GSLastDownloadSize, (u32)vif1ch.qwc);
	//const u128* pMemEnd  = vif1.GSLastDownloadSize + pMem;

#ifdef PCSX2_DEVBUILD
	if (size)
	{
		// Checking if any crazy game does a partial
		// gs primitive and then does a gs download...
		Gif_Path& p1 = gifUnit.gifPath[GIF_PATH_1];
		Gif_Path& p2 = gifUnit.gifPath[GIF_PATH_2];
		Gif_Path& p3 = gifUnit.gifPath[GIF_PATH_3];
		pxAssert(p1.isDone() || !p1.gifTag.isValid);
		pxAssert(p2.isDone() || !p2.gifTag.isValid);
		pxAssert(p3.isDone() || !p3.gifTag.isValid);
	}
#endif

	MTGS::InitAndReadFIFO(reinterpret_cast<u8*>(pMem), size);
	//	pMem += size;

	//Some games such as Alex Ferguson's Player Manager 2001 reads less than GSLastDownloadSize by VIF then reads the remainder by FIFO
	//Clearing the memory is clearing memory it shouldn't be and kills it.
	//The only scenario where this could be used is the transfer size really is less than QWC, not the other way around as it was doing
	//That said, I think this is pointless and a waste of cycles and could cause more problems than good. We will alert this situation below anyway.
	/*if (vif1.GSLastDownloadSize < vif1ch.qwc) {
		if (pMem < pMemEnd) {
			DevCon.Warning("GS Transfer < VIF QWC, Clearing end of space GST %x QWC %x", vif1.GSLastDownloadSize, (u32)vif1ch.qwc);

			__m128 zeroreg = _mm_setzero_ps();
			do {
				_mm_store_ps((float*)pMem, zeroreg);
			} while (++pMem < pMemEnd);
		}
	}*/

	g_vif1Cycles += size * 2;
	vif1ch.madr += size * 16; // mgs3 scene changes
	if (vif1.GSLastDownloadSize >= vif1ch.qwc)
	{
		vif1.GSLastDownloadSize -= vif1ch.qwc;
		vif1Regs.stat.FQC = std::min((u32)16, vif1.GSLastDownloadSize);
		vif1ch.qwc = 0;
	}
	else
	{
		vif1Regs.stat.FQC = 0;
		vif1ch.qwc -= vif1.GSLastDownloadSize;
		vif1.GSLastDownloadSize = 0;
		//This could be potentially bad and cause hangs. I guess we will find out.
		DevCon.Warning("QWC left on VIF FIFO Reverse");
	}
}

bool _VIF1chain()
{
	u32* pMem;

	if (vif1ch.qwc == 0)
	{
		vif1.inprogress &= ~1;
		vif1.irqoffset.value = 0;
		vif1.irqoffset.enabled = false;
		return true;
	}

	// Clarification - this is TO memory mode, for some reason i used the other way round >.<
	if (vif1.dmamode == VIF_NORMAL_TO_MEM_MODE)
	{
		vif1TransferToMemory();
		vif1.inprogress &= ~1;
		return true;
	}

	pMem = (u32*)dmaGetAddr(vif1ch.madr, !vif1ch.chcr.DIR);
	if (pMem == nullptr)
	{
		vif1.cmd = 0;
		vif1.tag.size = 0;
		vif1ch.qwc = 0;
		return true;
	}

	VIF_LOG("VIF1chain size=%d, madr=%lx, tadr=%lx",
		vif1ch.qwc, vif1ch.madr, vif1ch.tadr);

	if (vif1.irqoffset.enabled)
		return VIF1transfer(pMem + vif1.irqoffset.value, vif1ch.qwc * 4 - vif1.irqoffset.value, false);
	else
		return VIF1transfer(pMem, vif1ch.qwc * 4, false);
}

// PS5 port (vk-285-90): a cache prefetch of a DMA address (the same mapping as dmaGetAddr, no side effects;
// nothing for addresses dmaGetAddr would not map to RAM or the scratchpad). vk-285-89's Shadow of the Colossus
// EE profile: the first read of each VIF1 tag and of each packet's first VIF code missed the caches (~2% of
// the EE thread at ~1.2 million packets a second). Needs proper testing.
static __fi void OrbisPrefetchDma(u32 addr)
{
	const u8* p;
	if (DMA_TAG(addr).SPR)
		p = &eeMem->Scratch[addr & 0x3ff0];
	else
	{
		addr &= 0x1ffffff0;
		if (addr >= Ps2MemSize::ExposedRam)
			return;
		p = &eeMem->Main[addr];
	}
	_mm_prefetch(reinterpret_cast<const char*>(p), _MM_HINT_T0);
}

__fi void vif1SetupTransfer()
{
	tDMA_TAG* ptag;

	ptag = dmaGetAddr(vif1ch.tadr, false); //Set memory pointer to TADR

	if (!(vif1ch.transfer("Vif1 Tag", ptag)))
		return;

	vif1ch.madr = ptag[1]._u32; //MADR = ADDR field + SPR
	g_vif1Cycles += 1; // Add 1 g_vifCycles from the QW read for the tag
	vif1.inprogress &= ~1;

	VIF_LOG("VIF1 Tag %8.8x_%8.8x size=%d, id=%d, madr=%lx, tadr=%lx",
		ptag[1]._u32, ptag[0]._u32, vif1ch.qwc, ptag->ID, vif1ch.madr, vif1ch.tadr);

	if (!vif1.done && ((dmacRegs.ctrl.STD == STD_VIF1) && (ptag->ID == TAG_REFS))) // STD == VIF1
	{
		// there are still bugs, need to also check if gif->madr +16*qwc >= stadr, if not, stall
		if ((vif1ch.madr + vif1ch.qwc * 16) > dmacRegs.stadr.ADDR)
		{
			//DevCon.Warning("VIF1 DMA Stall");
			// stalled
			hwDmacIrq(DMAC_STALL_SIS);
			CPU_SET_DMASTALL(DMAC_VIF1, true);
			return;
		}
	}

	if (vif1ch.chcr.TTE)
	{
		// Transfer dma tag if tte is set

		bool ret;

		alignas(16) static u128 masked_tag;

		masked_tag._u64[0] = 0;
		masked_tag._u64[1] = *((u64*)ptag + 1);

		VIF_LOG("\tVIF1 SrcChain TTE=1, data = 0x%08x.%08x", masked_tag._u32[3], masked_tag._u32[2]);

		if (vif1.irqoffset.enabled)
		{
			ret = VIF1transfer((u32*)&masked_tag + vif1.irqoffset.value, 4 - vif1.irqoffset.value, true); //Transfer Tag on stall
			//ret = VIF1transfer((u32*)ptag + (2 + vif1.irqoffset), 2 - vif1.irqoffset);  //Transfer Tag on stall
		}
		else
		{
			// Some games (like killzone) do Tags mid unpack, the nops will just write blank data
			// to the VU's, which breaks stuff, this is where the 128bit packet will fail, so we ignore the first 2 words
			vif1.irqoffset.value = 2;
			vif1.irqoffset.enabled = true;
			if (!ForjaUnaPasadaTag((u32*)&masked_tag + 2, ret)) // 239 in the app: two NOPs written directly
				ret = VIF1transfer((u32*)&masked_tag + 2, 2, true); //Transfer Tag
			//ret = VIF1transfer((u32*)ptag + 2, 2);  //Transfer Tag
		}

		if (!ret && vif1.irqoffset.enabled)
		{
			vif1.inprogress &= ~1; // Better clear this so it has to do it again (Jak 1)
			vif1ch.qwc = 0; // Gumball 3000 pauses the DMA when the tag stalls so we need to reset the QWC, it'll be gotten again later
			return; // IRQ set by VIFTransfer
		}
	}
	vif1.irqoffset.value = 0;
	vif1.irqoffset.enabled = false;

	const u32 orbis_id = ptag->ID; // vk-285-99
	g_orbis_vif1_tag_ids[orbis_id & 7]++;
#if defined(PCSX2_PS4)
	if (s_forja_cad_tagcheck) // 250 in the app, "Cadena copiada": this tag noted, for the check at the chain's end (252)
		ForjaCadTagRecord(reinterpret_cast<const u32*>(ptag));
#endif
	vif1.done |= hwDmacSrcChainWithStack(vif1ch, orbis_id);

	if (vif1ch.qwc > 0)
	{
		vif1.inprogress |= 1;
		// vk-285-90: this packet's data is read at the next vif1Interrupt (after its cycles of EE code), the
		// next tag after that.
		OrbisPrefetchDma(vif1ch.madr);
		if (vif1ch.qwc > 4)
			OrbisPrefetchDma(vif1ch.madr + 64);
		if (g_forja_vif_adelanto.load(std::memory_order_relaxed)) // 170 in the app: the rest of the packet, up to 2 KB
		{
			const u32 bytes = std::min<u32>(vif1ch.qwc << 4, 2048);
			for (u32 off = 128; off < bytes; off += 64)
				OrbisPrefetchDma(vif1ch.madr + off);
		}
	}
	if (!vif1.done)
	{
		// vk-285-99: after a CNT tag, TADR is the data's start (the next tag's address is only set once the
		// data is through: MADR + QWC * 16), so vk-285-90 prefetched the data a second time and never the
		// next tag. Prefetch where the next tag will be.
		OrbisPrefetchDma(orbis_id == TAG_CNT ? vif1ch.madr + (vif1ch.qwc << 4) : vif1ch.tadr);
	}

	//Check TIE bit of CHCR and IRQ bit of tag
	if (vif1ch.chcr.TIE && ptag->IRQ)
	{
		VIF_LOG("dmaIrq Set");

		//End Transfer
		vif1.done = true;
		return;
	}
}

__fi void vif1VUFinish()
{
	// Sync up VU1 so we don't errantly wait.
	while (!THREAD_VU1 && (VU0.VI[REG_VPU_STAT].UL & 0x100))
	{
		const s64 cycle_diff = static_cast<int>(cpuRegs.cycle - VU1.cycle);

		if ((EmuConfig.Gamefixes.VUSyncHack && cycle_diff < VU1.nextBlockCycles) || cycle_diff <= 0)
			break;

		CpuVU1->ExecuteBlock();
	}

	if (VU0.VI[REG_VPU_STAT].UL & 0x500)
	{
		vu1Thread.Get_MTVUChanges();

		if (THREAD_VU1 && !INSTANT_VU1 && (VU0.VI[REG_VPU_STAT].UL & 0x100))
			CPU_INT(VIF_VU1_FINISH, cpuGetCycles(VU_MTVU_BUSY));
		else
			CPU_INT(VIF_VU1_FINISH, 128);
		CPU_SET_DMASTALL(VIF_VU1_FINISH, true);
		return;
	}

	if (VU0.VI[REG_VPU_STAT].UL & 0x100)
	{
		u64 _cycles = VU1.cycle;
		//DevCon.Warning("Finishing VU1");
		vu1Finish(false);
		if (THREAD_VU1 && !INSTANT_VU1 && (VU0.VI[REG_VPU_STAT].UL & 0x100))
			CPU_INT(VIF_VU1_FINISH, cpuGetCycles(VU_MTVU_BUSY));
		else
			CPU_INT(VIF_VU1_FINISH, VU1.cycle - _cycles);
		CPU_SET_DMASTALL(VIF_VU1_FINISH, true);
		return;
	}

	vif1Regs.stat.VEW = false;
	VIF_LOG("VU1 finished");

	if (vif1.waitforvu)
	{
		vif1.waitforvu = false;
		//Check if VIF is already scheduled to interrupt, if it's waiting, kick it :P
		if ((cpuRegs.interrupt & ((1 << DMAC_VIF1) | (1 << DMAC_MFIFO_VIF))) == 0 && vif1ch.chcr.STR && !vif1Regs.stat.test(VIF1_STAT_VSS | VIF1_STAT_VIS | VIF1_STAT_VFS))
		{
			if (dmacRegs.ctrl.MFD == MFD_VIF1)
				vifMFIFOInterrupt();
			else
				vif1Interrupt();
		}
	}

	//DevCon.Warning("VU1 state cleared");
}

std::atomic<u64> g_orbis_ee_vif1ints{0}; // PS5 port (vk-285-90): calls, for the [eestat] line (MTVU.cpp)

// PS5 port (vk-285-100): whether vif1Interrupt can go straight on to its next pass instead of scheduling it.
// Inside the event test's Instant DMA loop (TESTINT ignores the cycles there) with nothing else pending, the
// loop would call vif1Interrupt again at once: CPU_INT sets VIF1's bit, the scan's other TESTINTs find
// nothing, _cpuTestInterrupts returns true (VIF1 not stalled), the loop scans again and TESTINT clears the bit
// and calls it. Going on in place skips that round trip, and the next-event cycles each CPU_INT would have
// set (each chain pass brought the next event test to a few dozen cycles on, with nothing left to do there
// once the chain had ended). Shadow of the Colossus's heavy view: ~2.4 million passes a second.
// flags/vif1nofuse turns it off, live. Needs proper testing.
static __fi bool OrbisVif1Fuse()
{
	return g_orbis_instant_dma_loop && cpuRegs.interrupt == 0 && !(cpuRegs.dmastall & (1u << DMAC_VIF1)) &&
		   dmacRegs.ctrl.DMAE && !(psHu8(DMAC_ENABLER + 2) & 1) && g_orbis_vif1_fuse.load(std::memory_order_relaxed);
}

#if defined(PCSX2_PS4)
#include "ForjaVifRacha.inl" // 605 in the app, "Racha de etiquetas"
#endif

__fi void vif1Interrupt()
{
#if defined(PCSX2_PS4)
  const bool racha = RachaEntra(); // 605 in the app
#endif
  for (;;) // vk-285-100: the passes OrbisVif1Fuse lets go on in place
  {
#if defined(PCSX2_PS4)
	if (racha) // 605 in the app: as many passes as go the simple way, in one loop
	{
		const int r = ForjaVif1Racha();
		if (r == RachaFuera)
			return;
		if (r == RachaSigue)
			continue;
	}
#endif
	VIF_LOG("vif1Interrupt: %8.8llx chcr %x, done %x, qwc %x", cpuRegs.cycle, vif1ch.chcr._u32, vif1.done, vif1ch.qwc);
	g_orbis_ee_vif1ints.store(g_orbis_ee_vif1ints.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);

	g_vif1Cycles = 0;

	if (gifRegs.stat.APATH == 2 && gifUnit.gifPath[GIF_PATH_2].isDone())
	{
		gifRegs.stat.APATH = 0;
		gifRegs.stat.OPH = 0;
		vif1Regs.stat.VGW = false; //Let vif continue if it's stuck on a flush

		if (gifUnit.checkPaths(1, 0, 1))
			gifUnit.Execute(false, true);
	}
	//Some games (Fahrenheit being one) start vif first, let it loop through blankness while it sets MFIFO mode, so we need to check it here.
	if (dmacRegs.ctrl.MFD == MFD_VIF1)
	{
		//Console.WriteLn("VIFMFIFO\n");
		// Test changed because the Final Fantasy 12 opening somehow has the tag in *Undefined* mode, which is not in the documentation that I saw.
		if (vif1ch.chcr.MOD == NORMAL_MODE)
			Console.WriteLn("MFIFO mode is normal (which isn't normal here)! %x", vif1ch.chcr._u32);
		vif1Regs.stat.FQC = std::min((u32)0x10, vif1ch.qwc);
		vifMFIFOInterrupt();
		return;
	}

	// We need to check the direction, if it is downloading
	// from the GS then we handle that separately (KH2 for testing)
	if (vif1ch.chcr.DIR)
	{
		const bool isDirect = (vif1.cmd & 0x7f) == 0x50;
		const bool isDirectHL = (vif1.cmd & 0x7f) == 0x51;
		if ((isDirect && !gifUnit.CanDoPath2()) || (isDirectHL && !gifUnit.CanDoPath2HL()))
		{
			GUNIT_WARN("vif1Interrupt() - Waiting for Path 2 to be ready");
			CPU_INT(DMAC_VIF1, 128);
			if (gifRegs.stat.APATH == 3)
				vif1Regs.stat.VGW = 1, g_forja_chain_vgw++; //We're waiting for path 3. Gunslinger II (248 in the app: counted)
			CPU_SET_DMASTALL(DMAC_VIF1, true);
			return;
		}
		vif1Regs.stat.VGW = 0; //Path 3 isn't busy so we don't need to wait for it.
		vif1Regs.stat.FQC = std::min(vif1ch.qwc, (u32)16);
		//Simulated GS transfer time done, clear the flags
	}

	if (vif1.waitforvu)
	{
		//DevCon.Warning("Waiting on VU1");
		//CPU_INT(DMAC_VIF1, 16);
		CPU_INT(VIF_VU1_FINISH, std::max(16, cpuGetCycles(VU_MTVU_BUSY)));
		CPU_SET_DMASTALL(DMAC_VIF1, true);
		return;
	}

	if (vif1Regs.stat.VGW)
	{
		CPU_SET_DMASTALL(DMAC_VIF1, true);
		return;
	}

	if (!vif1ch.chcr.STR)
	{
		Console.WriteLn("Vif1 running when CHCR == %x", vif1ch.chcr._u32);
		return;
	}

	if (vif1.irq && vif1.vifstalled.enabled && vif1.vifstalled.value == VIF_IRQ_STALL)
	{
		VIF_LOG("VIF IRQ Firing");
		if (!vif1Regs.stat.ER1)
			vif1Regs.stat.INT = true;

		//Yakuza watches VIF_STAT so lets do this here.
		if (((vif1Regs.code >> 24) & 0x7f) != 0x7)
		{
			vif1Regs.stat.VIS = true;
		}

		hwIntcIrq(VIF1intc);
		--vif1.irq;

		if (vif1Regs.stat.test(VIF1_STAT_VSS | VIF1_STAT_VIS | VIF1_STAT_VFS))
		{
			//vif1Regs.stat.FQC = 0;

			//NFSHPS stalls when the whole packet has gone across (it stalls in the last 32bit cmd)
			//In this case VIF will end
			vif1Regs.stat.FQC = std::min((u32)0x10, vif1ch.qwc);
			if ((vif1ch.qwc > 0 || !vif1.done) && !CHECK_VIF1STALLHACK)
			{
				vif1Regs.stat.VPS = VPS_DECODING; //If there's more data you need to say it's decoding the next VIF CMD (Onimusha - Blade Warriors)
				VIF_LOG("VIF1 Stalled");
				CPU_SET_DMASTALL(DMAC_VIF1, true);
				return;
			}
		}
	}

#if defined(PCSX2_PS4)
	if (!ForjaVifT::Pending()) // 195 in the app
#endif
	vif1.vifstalled.enabled = false;

	//Mirroring change to VIF0
	if (vif1.cmd)
	{
		if (vif1.done && (vif1ch.qwc == 0))
			vif1Regs.stat.VPS = VPS_WAITING;
	}
	else
	{
		vif1Regs.stat.VPS = VPS_IDLE;
	}

	if (vif1.inprogress & 0x1)
	{
		_VIF1chain();
		// VIF_NORMAL_FROM_MEM_MODE is a very slow operation.
		// Timesplitters 2 depends on this beeing a bit higher than 128.
		if (vif1ch.chcr.DIR)
			vif1Regs.stat.FQC = std::min(vif1ch.qwc, (u32)16);

		if (!(vif1Regs.stat.VGW && gifUnit.gifPath[GIF_PATH_3].state != GIF_PATH_IDLE)) //If we're waiting on GIF, stop looping, (can be over 1000 loops!)
		{
			if (vif1.waitforvu)
			{
				//if (cpuGetCycles(VU_MTVU_BUSY) > static_cast<int>(g_vif1Cycles))
				//	DevCon.Warning("Waiting %d instead of %d", cpuGetCycles(VU_MTVU_BUSY), static_cast<int>(g_vif1Cycles));
				CPU_INT(DMAC_VIF1, std::max(static_cast<int>(g_vif1Cycles), cpuGetCycles(VU_MTVU_BUSY)));
			}
			else
			{
				if (OrbisVif1Fuse()) // vk-285-100
				{
					g_orbis_vif1_fused++;
					continue;
				}
				g_forja_vif1_step = ForjaVif1StepMoves(); // 151 in the app: a step that moved data on, not a stall (208: or a timing break)
				if (ForjaUnaPasadaInPlace(g_vif1Cycles)) // 239 in the app: the join with nothing else due, in place
				{
					g_forja_vif1_step = false;
					continue;
				}
				// 207 in the app: for the 206's meter (vm-eventos-razones), why: 10000 x the stall (1 timing break, 2 IRQ), 1000 if waiting
				// for the GIF (VGW), plus the VIF command (0 between commands); 100000 more on the chain's second path (the tag read).
				CPU_INT(DMAC_VIF1, g_vif1Cycles, "VIF1 step (10000 stall, 1000 VGW, cmd)",
					(vif1.vifstalled.enabled ? 10000 * static_cast<int>(vif1.vifstalled.value) : 0) + (vif1Regs.stat.VGW ? 1000 : 0) +
						static_cast<int>(vif1.cmd & 0x7f));
				g_forja_vif1_step = false;
				ForjaUnaPasadaAfterCpuInt(); // 239 in the app: a checked pass
			}
		}
		return;
	}

	if (!vif1.done)
	{

		if (!(dmacRegs.ctrl.DMAE) || vif1Regs.stat.VSS) //Stopped or DMA Disabled
		{
			//Console.WriteLn("vif1 dma masked");
			return;
		}

		if ((vif1.inprogress & 0x1) == 0)
		{
#if defined(PCSX2_PS4)
			// 344 in the app, "Cadena sin el EE": a run of tags taken at once instead of this one read.
			if (g_forja_sinee_viva && ForjaSinEE::Etiqueta(static_cast<u32>(ForjaChainTags() - s_forja_chain_tags0))) [[unlikely]]
				return;
#endif
			vif1SetupTransfer();
		}
		if (vif1ch.chcr.DIR)
			vif1Regs.stat.FQC = std::min(vif1ch.qwc, (u32)16);

		if (!(vif1Regs.stat.VGW && gifUnit.gifPath[GIF_PATH_3].state != GIF_PATH_IDLE)) //If we're waiting on GIF, stop looping, (can be over 1000 loops!)
		{
			if (vif1.waitforvu)
			{
				//if (cpuGetCycles(VU_MTVU_BUSY) > static_cast<int>(g_vif1Cycles))
				//	DevCon.Warning("Waiting %d instead of %d", cpuGetCycles(VU_MTVU_BUSY), static_cast<int>(g_vif1Cycles));
				CPU_INT(DMAC_VIF1, std::max(static_cast<int>(g_vif1Cycles), cpuGetCycles(VU_MTVU_BUSY)));
			}
			else
			{
				if (OrbisVif1Fuse()) // vk-285-100
				{
					g_orbis_vif1_fused++;
					continue;
				}
				g_forja_vif1_step = ForjaVif1StepMoves(); // 151 in the app: a step that moved data on, not a stall (208: or a timing break)
				if (ForjaUnaPasadaInPlace(g_vif1Cycles)) // 239 in the app: the join with nothing else due, in place
				{
					g_forja_vif1_step = false;
					continue;
				}
				// 207 in the app: for the 206's meter (vm-eventos-razones), why: 10000 x the stall (1 timing break, 2 IRQ), 1000 if waiting
				// for the GIF (VGW), plus the VIF command (0 between commands); 100000 more on the chain's second path (the tag read).
				CPU_INT(DMAC_VIF1, g_vif1Cycles, "VIF1 step (10000 stall, 1000 VGW, cmd)",
					(vif1.vifstalled.enabled ? 10000 * static_cast<int>(vif1.vifstalled.value) : 0) + (vif1Regs.stat.VGW ? 1000 : 0) +
						static_cast<int>(vif1.cmd & 0x7f) + 100000);
				g_forja_vif1_step = false;
				ForjaUnaPasadaAfterCpuInt(); // 239 in the app: a checked pass
			}
		}
		return;
	}

	if (vif1.vifstalled.enabled && vif1.done)
	{
		DevCon.WriteLn("VIF1 looping on stall at end\n");
		CPU_INT(DMAC_VIF1, 0);
		CPU_SET_DMASTALL(DMAC_VIF1, true);
		return; //Dont want to end if vif is stalled.
	}
#if defined(PCSX2_PS4)
	if (g_forja_sinee_viva && ForjaSinEE::Debe()) [[unlikely]] // 344 in the app: the rest of the last programs' cycle skip first
		return;
#endif
#ifdef PCSX2_DEVBUILD
	if (vif1ch.qwc > 0)
		DevCon.WriteLn("VIF1 Ending with %x QWC left", vif1ch.qwc);
	if (vif1.cmd != 0)
		DevCon.WriteLn("vif1.cmd still set %x tag size %x", vif1.cmd, vif1.tag.size);
#endif

	if ((vif1ch.chcr.DIR == VIF_NORMAL_TO_MEM_MODE) && vif1.GSLastDownloadSize <= 16)
	{
		//Reverse fifo has finished and nothing is left, so lets clear the outputting flag
		gifRegs.stat.OPH = false;
	}

	if (vif1ch.chcr.DIR)
		vif1Regs.stat.FQC = std::min(vif1ch.qwc, (u32)16);

#if defined(PCSX2_PS4)
	if (g_forja_chain_on) // 247 in the app
	{
		g_forja_chain_on = false;
		g_forja_chain_n++;
		g_forja_chain_tags += ForjaChainTags() - s_forja_chain_tags0;
		g_forja_chain_cycles += cpuRegs.cycle - s_forja_chain_cycle0;
		g_forja_chain_end_cycle = cpuRegs.cycle; // 248 in the app
		g_forja_first_look_armed = true;
	}
	if (g_forja_sinee_viva) [[unlikely]] // 344 in the app
		ForjaSinEE::Fin(static_cast<u32>(ForjaChainTags() - s_forja_chain_tags0));
	MTGS::ForjaFlushMtvuIf(3); // 248 in the app, "Avisos del VU1 en tandas": the chain's last programs' GS notices go now
#endif
	vif1ch.chcr.STR = false;
	vif1.vifstalled.enabled = false;
	vif1.irqoffset.enabled = false;
#if defined(PCSX2_PS4)
	// 198 in the app: the DMA ends once its data is in the VIF thread's queue (the 196 waited for the thread here: most of the EE's 14 %
	// of waits in the 197). While the thread has work, its queued program is its own (it runs it at the end of each piece).
	if (vif1.queued_program && !ForjaVifT::Pending())
#else
	if (vif1.queued_program)
#endif
		vifExecQueue(1);
#if defined(PCSX2_PS4)
	if (s_forja_cad_sent) // 249 in the app, "Cadena en bruto" (check): what the EE has at the chain's end, its last program sent or not
	{
		s_forja_cad_sent = false;
		u32 p[20] = {};
		p[0] = vif1.queued_program ? 1u : 0u;
		p[1] = vif1.queued_pc;
		p[2] = vif1Regs.top;
		p[3] = vif1Regs.itop;
		p[4] = *reinterpret_cast<const u32*>(&vif1Regs.cycle) & 0xffffu;
		p[5] = vif1Regs.mode;
		p[6] = vif1Regs.mask;
		p[7] = vif1Regs.tops;
		p[8] = vif1Regs.base;
		p[9] = vif1Regs.ofst;
		p[10] = vif1Regs.itops;
		p[11] = vif1Regs.stat.DBF ? 1u : 0u;
		p[12] = static_cast<u32>(vif1.cmd);
		p[13] = static_cast<u32>(ForjaChainTags() - s_forja_cad_tags0);
		p[14] = static_cast<u32>(g_forja_direct_n - s_forja_cad_direct_n0);
		p[15] = static_cast<u32>(g_forja_direct_w - s_forja_cad_direct_w0);
		// 252 in the app: this chain's job (waited for if the copy thread isn't done: counted; given up after ~0,3 s, and no more jobs for
		// the session), its tags against the ones the real walk read, then the 251's summary against the real end.
		g_forja_upk_chain_prog = nullptr; // 254 in the app: the chain's unpacks from its copy end with it
		g_forja_upk_chain_on = false;
		g_forja_direct_chain = false; // 259 in the app
		ForjaDirectChainEnd(); // 261 in the app
		if (ForjaCadJob* const jp = s_forja_cad_job)
		{
			s_forja_cad_job = nullptr;
			ForjaCadJob& j = *jp;
			if (!j.done.load(std::memory_order_acquire))
			{
				// 253: 50 ms (the copy takes ~3-5 ms of a ~27 ms chain). 356: 4 s if the VU thread takes the chain's data from the copy: given
				// up, that chain's UNPACKs and programs are lost and VU1 runs on garbage (2026-12-22: a screenshot's PNG on the copy's core,
				// 767 against 700, and the game hung). Past 1 ms the copy thread gets a worker's priority until it is done.
				const u64 t0 = GetCPUTicks(), limit = j.handed ? GetTickFrequency() * 4 : GetTickFrequency() / 20;
				const u64 hurry_after = GetTickFrequency() / 1000;
				bool hurry = false;
				while (!j.done.load(std::memory_order_acquire) && GetCPUTicks() - t0 < limit)
				{
					if (!hurry && GetCPUTicks() - t0 > hurry_after)
					{
						hurry = true;
						g_forja_cad_hurries++;
						PS4ThreadAffinity::HurryVif(true);
					}
					__builtin_ia32_pause();
				}
				if (hurry)
					PS4ThreadAffinity::HurryVif(false);
				g_forja_cad_ee_waits++;
				g_forja_cad_ee_wait_ticks += GetCPUTicks() - t0;
			}
			if (j.done.load(std::memory_order_acquire))
				s_forja_cad_late_run = 0; // 253
			if (!j.done.load(std::memory_order_acquire))
			{
				// 253 in the app: only this chain is given up (the VU thread drops it; its buffer stays busy until the copy thread is done)
				j.prog.late.store(1, std::memory_order_release);
				g_forja_cad_late++;
				if (g_forja_cad_late <= 4)
				{
					printf("[cadena] el hilo de la copia no terminó la cadena %u en 50 ms: esa cadena no se comprueba\n", j.seq);
					fflush(stdout);
				}
				if (++s_forja_cad_late_run >= 8)
				{
					g_forja_cad_lost++;
					s_forja_cad_thread_lost = true;
					printf("[cadena] 8 cadenas seguidas sin copia a tiempo: la copia queda apagada\n");
					fflush(stdout);
				}
			}
			else if (j.prog.state.load(std::memory_order_relaxed) == 1)
			{
				if (s_forja_cad_tagcheck)
					ForjaCadTagsCheck(j);
				if (j.with_sum) // 251 in the app, "Resumen del EE": what the copy knew at the chain's start against how it really ended
				{
					const ForjaCadSum& s = j.sum;
					const u32 a[14] = {s.cycle, s.mode, s.mask, s.tops, s.base, s.ofst, s.itops, s.dbf, s.need ? s.cmd : 0u, j.prog.tags, s.directs,
						s.direct_w, s.top, s.itop};
					const u32 b[14] = {p[4], p[5], p[6], p[7], p[8], p[9], p[10], p[11], p[12] & 0x7f, p[13], p[14], p[15], p[2], p[3]};
					const u64 cycles = cpuRegs.cycle - s_forja_chain_cycle0;
					g_forja_cad_sum_n++;
					int bad = -1;
					for (int i = 0; i < 14 && bad < 0; i++)
						if (a[i] != b[i])
							bad = i == 8 ? 1 : i == 9 ? 2 : (i == 10 || i == 11) ? 3 : 0;
					if (bad < 0)
						g_forja_cad_sum_ok++;
					else
					{
						g_forja_cad_sum_bad[bad]++;
						if (s_forja_cad_sum_reports < 6)
						{
							s_forja_cad_sum_reports++;
							printf("[cadena] resumen del EE, cadena %u: STCYCL MODE MASK TOPS BASE OFST ITOPS DBF orden etiquetas DIRECT palabras TOP"
								   " ITOP | resumen:", j.seq);
							for (int i = 0; i < 14; i++)
								printf(" %x", a[i]);
							printf(" | real:");
							for (int i = 0; i < 14; i++)
								printf(" %x", b[i]);
							printf("\n");
							fflush(stdout);
						}
					}
					const u32 busy1 = ForjaCadVuBusy();
					const u64 tot[9] = {s.execs, s.flushes, s.unpack_w, s.direct_w, s.mpg_w, s.rows, s.qwc, cycles, j.busy0};
					for (int i = 0; i < 9; i++)
						g_forja_cad_sum_tot[i] += tot[i];
					for (int i = 0; i < 4; i++)
						g_forja_cad_sum_odd[i] += s.odd[i];
					const u32 k = g_forja_cad_sample_n.load(std::memory_order_relaxed);
					if ((j.seq & 7) == 1 && k < 8)
					{
						const u64 v[10] = {cycles, s.qwc, j.prog.tags, s.execs, s.flushes, s.unpack_w, s.direct_w, s.mpg_w, j.busy0, busy1};
						for (int i = 0; i < 10; i++)
							g_forja_cad_samples[k][i] = v[i];
						g_forja_cad_sample_n.store(k + 1, std::memory_order_release);
					}
				}
			}
		}
		s_forja_cad_tagcheck = false;
		p[16] = s_forja_cad_seq;
		const u64 now = GetCPUTicks();
		p[17] = static_cast<u32>(now);
		p[18] = static_cast<u32>(now >> 32);
		vu1Thread.ForjaCadenaWrite(true, p);
	}
#endif
	g_vif1Cycles = 0;
	VIF_LOG("VIF1 DMA End");
	hwDmacIrq(DMAC_VIF1);
	CPU_SET_DMASTALL(DMAC_VIF1, false);
	return;
  } // vk-285-100: for (;;)
}

void dmaVIF1()
{
#if defined(PCSX2_PS4)
	// 198 in the app: only a transfer to memory (the GS's download) or in MFIFO mode waits for the VIF thread; from memory the queue
	// keeps the order (the 195-197 waited here for every VIF1 DMA).
	if (!vif1ch.chcr.DIR || dmacRegs.ctrl.MFD == MFD_VIF1)
		ForjaVifT::FullDrain(3); // 195 in the app
#endif
	VIF_LOG("dmaVIF1 chcr = %lx, madr = %lx, qwc  = %lx\n"
			"        tadr = %lx, asr0 = %lx, asr1 = %lx",
		vif1ch.chcr._u32, vif1ch.madr, vif1ch.qwc,
		vif1ch.tadr, vif1ch.asr0, vif1ch.asr1);

	g_vif1Cycles = 0;
	vif1.inprogress = 0;
	CPU_SET_DMASTALL(DMAC_VIF1, false);
#if defined(PCSX2_PS4)
	if (g_forja_sinee_viva) [[unlikely]] // 344 in the app: the last chain never got to its end
		ForjaSinEE::Toca();
	// 247 in the app: the "Cadena del VIF1" meter (see g_forja_chain_n). A start before the last one's end counts as cut.
	if (dmacRegs.ctrl.MFD == MFD_VIF1)
		g_forja_chain_mfifo++;
	else
	{
		if (g_forja_chain_on)
			g_forja_chain_cut++;
		if (g_forja_chain_end_cycle) // 248 in the app
		{
			g_forja_chain_gaps++;
			g_forja_chain_gap_cycles += cpuRegs.cycle - g_forja_chain_end_cycle;
		}
		if (gifch.chcr.STR)
			g_forja_chain_p3[2]++;
		if (vif1ch.qwc > 0 && vif1ch.chcr.MOD != CHAIN_MODE)
			g_forja_chain_normal++;
		g_forja_chain_on = true;
		s_forja_chain_tags0 = ForjaChainTags();
		s_forja_chain_cycle0 = cpuRegs.cycle;
		// 249 in the app, "Cadena en bruto" (check): the chain's registers and the VIF1's to the VU thread, which walks it itself. Not for
		// a transfer to memory. Skipped there (word 19): 1 a code half done, 3 another way of the VIF1's on, 4 stall control or a stall.
		s_forja_cad_tagcheck = false; // 250 in the app
		s_forja_cad_job = nullptr; // 252 in the app
		bool forja_sinee = false; // 344 in the app, "Cadena sin el EE"
		if (ForjaSinEE::g_modo.load(std::memory_order_relaxed)) [[unlikely]]
			forja_sinee = ForjaSinEEInicio();
		if (!forja_sinee && g_forja_cadena_mode.load(std::memory_order_relaxed) && THREAD_VU1 && vif1ch.chcr.DIR)
		{
			u32 p[28] = {};
			p[0] = vif1ch.tadr;
			p[1] = vif1ch.madr;
			p[2] = vif1ch.qwc;
			p[3] = vif1ch.chcr._u32;
			p[4] = vif1ch.asr0;
			p[5] = vif1ch.asr1;
			p[6] = *reinterpret_cast<const u32*>(&vif1Regs.cycle) & 0xffffu;
			p[7] = vif1Regs.mode;
			p[8] = vif1Regs.mask;
			p[9] = vif1Regs.tops;
			p[10] = vif1Regs.base;
			p[11] = vif1Regs.ofst;
			p[12] = vif1Regs.itops;
			p[13] = vif1Regs.stat.DBF ? 1u : 0u;
			p[14] = vif1Regs.top;
			p[15] = vif1Regs.itop;
			p[16] = vif1.queued_program ? 1u : 0u;
			p[17] = vif1.queued_pc;
			p[18] = 0;
			p[19] = (vif1.cmd || vif1.pass) ? 1u :
					(ForjaVifT::On() || g_forja_vif_tramos_mode.load(std::memory_order_relaxed) ||
					 g_forja_vif_nocopy_mode.load(std::memory_order_relaxed)) ? 3u :
					(dmacRegs.ctrl.STD == STD_VIF1 || vif1.irqoffset.enabled || vif1.vifstalled.enabled) ? 4u : 0u;
			p[20] = ++s_forja_cad_seq; // 250 in the app
			// 250 in the app, "Cadena copiada" (mode 2): the chain copied now if a buffer is free (word 21: 1 copied, else MTVU.cpp's skip
			// slot: 4 too big, 5 too many tags, 6 outside the RAM and the scratchpad, 7 no buffer free). Buffer k's last chain was 3 back.
			g_forja_upk_chain_prog = nullptr; // 254 in the app: set below if this chain's unpacks may come from its copy
			g_forja_upk_chain_on = false;
			g_forja_direct_chain = false; // 259 in the app
			if (g_forja_cadena_mode.load(std::memory_order_relaxed) >= 2 && !p[19] && !(vif1ch.qwc && vif1ch.chcr.MOD == CHAIN_MODE))
			{
				// 252 in the app, "Copia en otro núcleo": the chain given to the copy thread (word 21: 1 the VU thread checks it as the copy
				// is written, 3 copied alone; words 22-23 its ForjaCadProgress). A buffer is free once the VU thread is done with its last
				// chain (3 back) and the copy thread too.
				u32 k = p[20] % kForjaCadBufs;
				ForjaCadStart();
				bool libre = static_cast<s32>(g_forja_cad_released.load(std::memory_order_acquire) - (p[20] - kForjaCadBufs)) >= 0;
				if (s_forja_sinee_usada) [[unlikely]] // 344 in the app: "Cadena sin el EE" takes them out of turn
				{
					const int kl = ForjaCadBuferLibre();
					libre = kl >= 0;
					k = libre ? static_cast<u32>(kl) : 0;
				}
				ForjaCadJob& j = s_forja_cad_jobs[k];
				if (!s_forja_cad_thread_on || !s_forja_cad_started.load(std::memory_order_acquire) || s_forja_cad_thread_lost ||
					!j.done.load(std::memory_order_acquire) || !libre)
					p[21] = 7;
				else
				{
					j.walk = true;
					const u64 t0 = GetCPUTicks();
					// 251 in the app: odd chains with the summary ("Resumen del EE"; the VU thread checks them), even ones copied alone.
					const bool with_sum = (p[20] & 1) != 0;
					j.tadr = vif1ch.tadr;
					j.madr = vif1ch.madr;
					j.qwc = vif1ch.qwc;
					j.asr0 = vif1ch.asr0;
					j.asr1 = vif1ch.asr1;
					j.asp = vif1ch.chcr.ASP;
					j.chain = vif1ch.chcr.MOD == CHAIN_MODE;
					j.tte = vif1ch.chcr.TTE;
					j.tie = vif1ch.chcr.TIE;
					j.seq = p[20];
					j.with_sum = with_sum;
					j.busy0 = ForjaCadVuBusy();
					j.sum = {};
					j.sum.cycle = p[6];
					j.sum.mode = p[7];
					j.sum.mask = p[8];
					j.sum.tops = p[9];
					j.sum.base = p[10];
					j.sum.ofst = p[11];
					j.sum.itops = p[12] & 0x3ff;
					j.sum.dbf = p[13];
					j.sum.top = p[14];
					j.sum.itop = p[15];
					j.prog.words = j.prog.tags = 0;
					j.prog.avail.store(0, std::memory_order_relaxed);
					j.prog.state.store(0, std::memory_order_relaxed);
					j.prog.late.store(0, std::memory_order_relaxed);
					j.done.store(0, std::memory_order_relaxed);
					const u32 h = s_forja_cad_qhead.load(std::memory_order_relaxed);
					s_forja_cad_q[h % kForjaCadCola] = k;
					s_forja_cad_qhead.store(h + 1, std::memory_order_release);
					s_forja_cad_wake->NotifyOfWork();
					// 254 in the app (mode 3): every chain walked by the VU thread; its unpacks from the copy once the VU thread has checked
					// 65.536 with the word after them (g_forja_upk_go) and the copy is done (VU_Thread::VifUnpack).
					const bool upk3 = g_forja_cadena_mode.load(std::memory_order_relaxed) >= 3;
					p[21] = (with_sum || upk3) ? 1u : 3u;
					if (upk3 && g_forja_upk_go.load(std::memory_order_acquire) == 1)
						g_forja_upk_chain_prog = &j.prog;
					j.handed = g_forja_upk_chain_prog != nullptr; // 356
					// 259 in the app (mode 6, "DIRECT desde la copia"): in such a chain each DIRECT goes with a marker, and the VU thread's walk
					// queues them (p[24]).
					g_forja_direct_chain = g_forja_upk_chain_prog != nullptr && g_forja_cadena_mode.load(std::memory_order_relaxed) >= 6;
					p[24] = g_forja_direct_chain ? 1u : 0u;
					const u64 b = static_cast<u64>(reinterpret_cast<uptr>(&j.prog));
					p[22] = static_cast<u32>(b);
					p[23] = static_cast<u32>(b >> 32);
					s_forja_cad_job = &j;
					s_forja_cad_tagi = 0;
					s_forja_cad_tagcheck = j.chain;
					g_forja_cad_copy_ticks += GetCPUTicks() - t0;
				}
			}
			{
				const u64 now = GetCPUTicks();
				p[26] = static_cast<u32>(now);
				p[27] = static_cast<u32>(now >> 32);
			}
			vu1Thread.ForjaCadenaWrite(false, p);
			s_forja_cad_sent = true;
			s_forja_cad_tags0 = ForjaChainTags();
			s_forja_cad_direct_n0 = g_forja_direct_n;
			s_forja_cad_direct_w0 = g_forja_direct_w;
		}
	}
#endif

	// PS5 port (vk-285-98): the transfer's first tag (chain mode) or data (normal mode), read at its first
	// vif1Interrupt, a few cycles from now. vk-285-97's SotC EE profile had ~0.8% of the thread on the first
	// read of a tag (DMACh::transfer): later tags were prefetched (vk-285-90), a chain's first one wasn't.
	OrbisPrefetchDma(vif1ch.qwc > 0 ? vif1ch.madr : vif1ch.tadr);

	if (vif1ch.qwc > 0) // Normal Mode
	{

		// ignore tag if it's a GS download (Def Jam Fight for NY)
		if (vif1ch.chcr.MOD == CHAIN_MODE && vif1ch.chcr.DIR)
		{
			vif1.dmamode = VIF_CHAIN_MODE;
			//DevCon.Warning(L"VIF1 QWC on Chain CHCR " + vif1ch.chcr.desc());

			if ((vif1ch.chcr.tag().ID == TAG_REFE) || (vif1ch.chcr.tag().ID == TAG_END) || (vif1ch.chcr.tag().IRQ && vif1ch.chcr.TIE))
			{
				vif1.done = true;
			}
			else
			{
				vif1.done = false;
			}
		}
		else //Assume normal mode for reverse FIFO and Normal.
		{
			if (dmacRegs.ctrl.STD == STD_VIF1)
				Console.WriteLn("DMA Stall Control on VIF1 normal not implemented - Report which game to PCSX2 Team");

			if (vif1ch.chcr.DIR) // from Memory
				vif1.dmamode = VIF_NORMAL_FROM_MEM_MODE;
			else
				vif1.dmamode = VIF_NORMAL_TO_MEM_MODE;

			if (vif1.irqoffset.enabled && !vif1.done)
				DevCon.Warning("Warning! VIF1 starting a Normal transfer with vif offset set (Possible force stop?)");
			vif1.done = true;
		}

		vif1.inprogress |= 1;
	}
	else
	{
		vif1.inprogress &= ~0x1;
		vif1.dmamode = VIF_CHAIN_MODE;
		vif1.done = false;
	}

	if (vif1ch.chcr.DIR)
		vif1Regs.stat.FQC = std::min((u32)0x10, vif1ch.qwc);

	// Check VIF isn't stalled before starting the loop.
	// Batman Vengence does something stupid and instead of cancelling a stall it tries to restart VIF, THEN check the stall
	// However if VIF FIFO is reversed, it can continue
	if (!vif1ch.chcr.DIR || !vif1Regs.stat.test(VIF1_STAT_VSS | VIF1_STAT_VIS | VIF1_STAT_VFS))
		CPU_INT(DMAC_VIF1, 4);
}
