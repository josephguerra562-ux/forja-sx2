// SPDX-FileCopyrightText: 2026 Forja SX2
// SPDX-License-Identifier: GPL-3.0+

// 362 in the app, "VU1 a mano (Shadow)" ([Forja] VU1ManoShadow: 0 off, 1 compared with microVU, 2 used once 256 comparisons came out
// clean, 3 the same on side B of "Copia A/B" only). ForjaVU1Mano.cpp does Shadow of the Colossus's 0x05b0, half of the VU1's program time in
// the heavy place; the programs that start at 0x01e0, 0x0598, 0x0920, 0x0628, 0x0080, 0x0698, 0x0970 and 0x0020 are another ~20 points
// of that thread, and it's the game's next brake.
//
// This file is the frame they share, and has none of them: which program a run is (by its start and its microcode's hashes), the
// comparing, the arming, the turning off and the counting, each program on its own. The programs are in ForjaVU1ManoShadowA.cpp and
// ForjaVU1ManoShadowB.cpp (ForjaVU1ManoShadowComun.h says how one looks). The plan and the bench: herramientas/de-las-sesiones/2026-12-22/
// vu1_shadow in the lab.
//
// The comparison is ForjaVU1Mano2120.cpp's: all of the VU1's memory, VF, VI, ACC, Q, P, I, the clip flag, TPC, every XGKICK (address and
// contents, in order), what the XGKICK and the DIV leave in microVU, and the cycles. One difference turns that program off for the
// session (the others go on). The MAC and status flags and the Q before the last one are only counted: with "Banderas muertas" microVU
// doesn't work out all of them either, and none of the game's programs reads them before its own FMACs.
//
// microVU's time in the log comes from runs it does alone (timed, one in 64 where it has the run anyway, one in 512 of those by hand), not
// from the compared ones: there the XGKICKs are hashed too. In mode 2 that's a cold microVU (its code is hardly run): the A/B (3) says more.

#include "ForjaVU1ManoShadow.h"
#include "ForjaVU1ManoShadowComun.h"
#include "Gif_Unit.h"

#include <atomic>
#include <chrono>
#include <cstdio>

std::atomic<int> g_forja_vu1_mano_shadow{0}; // set by ps4/vm/main.cpp
std::atomic<bool> g_forja_vu1_save_bad{false}; // main.cpp: 574 in the app, the lab's (vm-vu1-corridas-mal)
extern std::atomic<int> g_forja_vu1_ligero; // Gif_Unit.cpp (379 in the app)
extern std::atomic<int> g_forja_copia_ab; // pcsx2/MTVU.cpp ("Copia A/B"): 1 on side B
extern void (*g_forja_vu1_kick_hook)(u32 addr); // pcsx2/ForjaVU1Mano.cpp: every XGKICK of microVU's run inside a comparison
extern void ForjaVU1ManoEnd(u32 kick_vi, u32 div_flag); // pcsx2/x86/microVU.cpp (and the next ones)
extern u32 ForjaVU1ManoKickVI();
extern u32 ForjaVU1ManoDivFlag();
extern std::atomic<u32> g_forja_vu1_micro_gen; // bumped when VU1 microcode is cleared or reset

namespace ForjaShadow
{
	static FORJA_HOT u64 Mix(u64 h, u64 v)
	{
		h = (h ^ v) * 0x9e3779b97f4a7c15ull;
		return h ^ (h >> 29);
	}

	static void Note(KickLog& log, const u8* mem, u32 a, u32 addr) // the packet as the GIF walks it (as in ForjaVU1Mano.cpp)
	{
		u32 total = 0;
		u64 h = Mix(0x2545f4914f6cdd1dull, addr & 0x3ff), quiet = h;
		for (;;)
		{
			u64 tag[2];
			std::memcpy(tag, mem + a * 16, 16);
			const u32 nloop = static_cast<u32>(tag[0]) & 0x7fff, flg = static_cast<u32>(tag[0] >> 58) & 3;
			const u32 nreg = (tag[0] >> 60) ? static_cast<u32>(tag[0] >> 60) : 16;
			const u32 size = 1 + (flg == 0 ? nloop * nreg : flg == 1 ? (nloop * nreg + 1) / 2 : nloop);
			for (u32 i = 0; i < size && total < 1024; i++, total++)
			{
				u64 q[2];
				std::memcpy(q, mem + ((a + i) & 0x3ff) * 16, 16);
				h = Mix(Mix(h, q[0]), q[1]);
				const __m128i v = _mm_loadu_si128(reinterpret_cast<const __m128i*>(q)), sign = _mm_set1_epi32(0x7fffffff);
				const __m128i nan = _mm_cmpgt_epi32(_mm_and_si128(v, sign), _mm_set1_epi32(0x7f800000));
				if (const int which = _mm_movemask_ps(_mm_castsi128_ps(nan)); which != 0)
				{
					u32 w[4];
					std::memcpy(w, q, 16);
					for (u32 l = 0; l < 4; l++)
					{
						if ((which >> l & 1) == 0)
							continue;
						if (log.nans < KickLog::kNans)
							log.nan[log.nans] = w[l];
						else
							log.more = Mix(log.more, w[l]);
						log.nans++;
					}
				}
				_mm_storeu_si128(reinterpret_cast<__m128i*>(q), _mm_or_si128(_mm_andnot_si128(nan, v), _mm_and_si128(nan, sign)));
				quiet = Mix(Mix(quiet, q[0]), q[1]);
			}
			a = (a + size) & 0x3ff;
			if (((tag[0] >> 15) & 1) != 0 || total >= 1024)
				break;
		}
		if (log.n < 24)
			log.each[log.n] = h;
		log.all = Mix(log.all, h);
		log.quiet = Mix(log.quiet, quiet);
		log.n++;
	}
	void NoteKick(KickLog& log, const u8* mem, u32 addr) { Note(log, mem, addr & 0x3ff, addr); }
	void NoteDirect(KickLog& log, const u8* packet, u32 addr) { Note(log, packet, 0, addr); }

	// 580 in the app, "VU1 directo" (the header says what for).
	std::atomic<int> g_directo{2}; // main.cpp: vm-vu1-directo-no, 0; vm-vu1-directo-sin-pedir, 1
	std::atomic<int> g_columnas{1}; // main.cpp: vm-vu1-columnas-no
	std::atomic<u64> g_directo_bytes{0}, g_directo_packets{0}; // the VU thread writes them, and main.cpp's log reads them
	// 585 in the app, "Vertices ya hechos" (ForjaVerticesHechos.h). Only what is really sent: a comparison looks at the usual packets.
	bool Kicker::Made(u32 pieces) const
	{
		if (!live || log || !ForjaHechos::g_on.load(std::memory_order_relaxed))
			return false;
		ForjaHechos::g_pieces.store(ForjaHechos::g_pieces.load(std::memory_order_relaxed) + pieces, std::memory_order_relaxed);
		return true;
	}
	alignas(64) static u8 s_direct[0x8000]; // the comparisons' place
	u8* Kicker::Reserve(u32 bytes) const
	{
		const int mode = g_directo.load(std::memory_order_relaxed);
		if (mode == 0 || bytes + kSpare > 0x4000)
			return nullptr;
		if (!live)
			return s_direct;
		// What mVU_XGKICK_ asks before it takes its short way.
		if (g_forja_vu1_kick_hook || !THREAD_VU1 || CHECK_XGKICKHACK || !g_forja_xgkick_one.load(std::memory_order_relaxed)) [[unlikely]]
			return nullptr;
		return gifUnit.gifPath[GIF_PATH_1].ForjaReserveMTVU(bytes + kSpare);
	}
	void Kicker::Commit(u32 bytes, u32 packets) const
	{
		if (!live) [[unlikely]]
			return;
		gifUnit.gifPath[GIF_PATH_1].ForjaCommitMTVU(bytes);
		g_forja_xgk_packets.store(g_forja_xgk_packets.load(std::memory_order_relaxed) + packets, std::memory_order_relaxed);
		g_directo_packets.store(g_directo_packets.load(std::memory_order_relaxed) + packets, std::memory_order_relaxed);
		g_directo_bytes.store(g_directo_bytes.load(std::memory_order_relaxed) + bytes, std::memory_order_relaxed);
	}
} // namespace ForjaShadow
std::atomic<int> ForjaHechos::g_on{1}; // main.cpp: vm-vu1-vertices-no
std::atomic<int> ForjaHechos::g_pairs{1}; // vm-vu1-parejas-no
std::atomic<int> ForjaHechos::g_known{1}; // vm-vu1-sabidas-no: 0; vm-vu1-sabidas-vu1: 2
std::atomic<u64> ForjaHechos::g_pieces{0};

namespace
{
	using namespace ForjaShadow;

	constexpr u32 kArm = 256; // clean comparisons before a program is used
	// Once used, one run in 256 is still compared; of the ones without arithmetic (copies: half of the runs), one in 4096. A comparison
	// copies and compares the VU1's 16 KB and leaves nothing else in the 32 KB cache.
	constexpr u32 kEvery = 256, kEveryCopy = 4096;

	const char* const s_reason_names[kReasons] = {"cuenta", "sitio", "camino", "números", "estado", "ajustes"};

	enum Field
	{
		fMem,
		fVF,
		fVI,
		fACC,
		fQ,
		fP,
		fI,
		fClip,
		fTPC,
		fKick,
		fCycles,
		fFields
	};
	const char* const s_field_names[fFields] = {"memoria", "VF", "VI", "ACC", "Q", "P", "I", "recorte", "TPC", "XGKICK", "ciclos"};

	// A program's tallies (the VU thread's only).
	struct Stats
	{
		u64 runs, hand, left; // seen with its microcode, done by hand, sent to microVU (by reason)
		u64 reasons[kReasons];
		u64 checked, bad, fields[fFields], other_mac, other_status, other_q, other_nan;
		u64 check_hand, check_mvu; // ticks of the two in the comparisons
		u64 hand_ticks, hand_n, mvu_ticks, mvu_n; // of the ones timed alone
		u64 notes[kNotes];
	};
	struct Entry
	{
		const Program* p;
		u8 next; // the next one with the same start, + 1
		bool ok, have; // its microcode is in place; it has been seen once with the right hashes
		bool armed, off;
		u32 gen, looks; // g_forja_vu1_micro_gen when it was last looked at; runs since the start
		u8* good; // its chunks' bytes, one after another, once they passed the hashes
		Stats s, was;
	};
	Entry s_all[kMostPrograms];
	u32 s_count = 0;
	bool s_ready = false;
	u8 s_first[2048]; // by start / 8: the first of s_all, + 1; 0: none
	alignas(64) u8 s_good[kMostCode];

	alignas(64) VURegs s_copy;
	alignas(64) u8 s_mem[0x4000];
	alignas(64) u8 s_before[sizeof(VURegs) + 0x4000]; // what a compared run was given
	u32 s_pick = 0x3c6ef35fu, s_calls = 0, s_logged = 0;
	KickLog s_kicks_hand, s_kicks_mvu;
	void NoteMvuKick(u32 addr) { NoteKick(s_kicks_mvu, VU1.Mem, addr); }

	u64 Fnv1a(const u8* p, u32 n)
	{
		u64 h = 0xcbf29ce484222325ull;
		for (u32 i = 0; i < n; i++)
			h = (h ^ p[i]) * 0x100000001b3ull;
		return h;
	}

	// The two groups' tables put together, at the first run with the key on.
	__attribute__((noinline)) void Build()
	{
		s_ready = true;
		u32 code = 0;
		const auto add = [&code](const Program* t, u32 n) {
			for (u32 i = 0; i < n; i++)
			{
				const Program& p = t[i];
				u32 bytes = 0;
				bool fits = p.run && p.count != 0 && s_count < kMostPrograms;
				for (u32 c = 0; c < p.count; c++)
				{
					bytes += p.chunks[c].size;
					fits &= p.chunks[c].addr < 0x4000 && p.chunks[c].size <= 0x4000 - p.chunks[c].addr;
				}
				// 479 in the app: programs of the same microcode, one after another in the table, share its copy.
				const Entry* const same_code = i != 0 && t[i - 1].chunks == p.chunks && s_count != 0 && s_all[s_count - 1].p == &t[i - 1] ? &s_all[s_count - 1] : nullptr;
				if (same_code)
					bytes = 0;
				if (!fits || code + bytes > kMostCode)
				{
					printf("[vu1shadow] %s: no cabe en las tablas, queda al microVU\n", p.name);
					continue;
				}
				Entry& e = s_all[s_count++];
				e.p = &p;
				e.gen = ~g_forja_vu1_micro_gen.load(std::memory_order_relaxed);
				e.good = same_code ? same_code->good : s_good + code;
				code += bytes;
				u8* at = &s_first[(p.start / 8) & 2047];
				while (*at)
					at = &s_all[*at - 1].next;
				*at = static_cast<u8>(s_count);
			}
		};
		u32 n = 0;
		const Program* t = ProgramsA(n);
		add(t, n);
		n = 0;
		t = ProgramsB(n);
		add(t, n);
		n = 0;
		t = ProgramsC(n); // 479 in the app
		add(t, n);
		n = 0;
		t = ProgramsD(n); // 481 in the app
		add(t, n);
		n = 0;
		t = ProgramsE(n); // 572 in the app
		add(t, n);
		printf("[vu1shadow] %u programas a mano:", s_count);
		for (u32 i = 0; i < s_count; i++)
			printf(" %s", s_all[i].p->name);
		printf(" (%u bytes de microcódigo comprobados por huella)\n", code);
		fflush(stdout);
	}

	// Its microcode is the one it knows: looked at again whenever VU1 microcode was uploaded or cleared, and every 65536 runs anyway. Shadow
	// of the Colossus's uploads take turns in the same place, so it's compared with a copy of the bytes that passed the hashes once.
	__attribute__((noinline)) bool Look(Entry& e, u32 gen)
	{
		e.gen = gen;
		const Program& p = *e.p;
		u32 at = 0;
		if (e.have)
		{
			for (u32 c = 0; c < p.count; at += p.chunks[c].size, c++)
				if (std::memcmp(VU1.Micro + p.chunks[c].addr, e.good + at, p.chunks[c].size) != 0)
					return e.ok = false;
			return e.ok = true;
		}
		for (u32 c = 0; c < p.count; c++)
			if (Fnv1a(VU1.Micro + p.chunks[c].addr, p.chunks[c].size) != p.chunks[c].hash)
				return e.ok = false;
		for (u32 c = 0; c < p.count; at += p.chunks[c].size, c++)
			std::memcpy(e.good + at, VU1.Micro + p.chunks[c].addr, p.chunks[c].size);
		e.have = true;
		return e.ok = true;
	}
	FORJA_HOT bool Code(Entry& e)
	{
		const u32 g = g_forja_vu1_micro_gen.load(std::memory_order_relaxed);
		if (g == e.gen && (++e.looks & 0xffff) != 0) [[likely]]
			return e.ok;
		return Look(e, g);
	}

	// The log's lines, one for each program seen since the last time, every ~5 s (or now, when something changes). The counts are since the
	// game's start, the rates and the notes since the last lines.
	__attribute__((noinline)) void Report(bool now)
	{
		static std::chrono::steady_clock::time_point s_last;
		static u64 s_last_tsc = 0;
		const auto t = std::chrono::steady_clock::now();
		const u64 tsc = __builtin_ia32_rdtsc();
		const bool first = s_last_tsc == 0;
		const double secs = first ? 0.0 : std::chrono::duration<double>(t - s_last).count();
		if (!now && !first && secs < 5.0)
			return;
		const int mode = g_forja_vu1_mano_shadow.load(std::memory_order_relaxed);
		const auto ull = [](u64 v) { return static_cast<unsigned long long>(v); };
		const auto per = [](u64 a, u64 n) { return n ? static_cast<double>(a) / static_cast<double>(n) : 0.0; };
		const auto rate = [&](u64 a, u64 b) { return secs > 0.0 ? static_cast<double>(a - b) / secs : 0.0; };
		double all_saved = 0.0;
		u32 shown = 0;
		for (u32 i = 0; i < s_count; i++)
		{
			Entry& e = s_all[i];
			const Stats &s = e.s, &w = e.was;
			if (s.runs == w.runs)
				continue;
			shown++;
			const double hand = per(s.hand_ticks, s.hand_n), mvu = per(s.mvu_ticks, s.mvu_n);
			const double saved = (!first && hand > 0.0 && mvu > 0.0 && tsc > s_last_tsc) ?
									 100.0 * static_cast<double>(s.hand - w.hand) * (mvu - hand) / static_cast<double>(tsc - s_last_tsc) : 0.0;
			all_saved += saved;
			printf("[vu1shadow] %s modo %d%s | corridas %llu (%.0f/s): a mano %llu (%.0f/s), al microVU %llu", e.p->name, mode,
				e.off ? ", APAGADO por diferencia" : e.armed ? (mode == 3 ? ", usando en el lado B" : ", usando") : ", comparando", ull(s.runs),
				rate(s.runs, w.runs), ull(s.hand), rate(s.hand, w.hand), ull(s.left));
			for (u32 r = 0, some = 0; r < kReasons; r++)
				if (s.reasons[r])
					printf("%s%s %llu", some++ ? ", " : " (", s_reason_names[r], ull(s.reasons[r]));
			printf("%s | comparadas %llu: malas %llu", s.left ? ")" : "", ull(s.checked), ull(s.bad));
			if (s.bad)
				for (int f = 0, some = 0; f < fFields; f++)
					if (s.fields[f])
						printf("%s%s %llu", some++ ? ", " : " en ", s_field_names[f], ull(s.fields[f]));
			printf("; toleradas: otra MAC %llu, otro estado %llu, otra Q anterior %llu, otro no-número %llu | tics por corrida: a mano %.0f (%llu medidas), microVU %.0f "
				   "(%llu); en las comparadas %.0f y %.0f | ahorra %.2f %% del reloj del hilo",
				ull(s.other_mac), ull(s.other_status), ull(s.other_q), ull(s.other_nan), hand, ull(s.hand_n), mvu, ull(s.mvu_n), per(s.check_hand, s.checked),
				per(s.check_mvu, s.checked), saved);
			const u64 done = (s.hand + s.checked) - (w.hand + w.checked);
			for (u32 n = 0, some = 0; n < kNotes; n++)
				if (e.p->notes[n])
					printf("%s%s %.2f", some++ ? ", " : " | por corrida: ", e.p->notes[n], per(s.notes[n] - w.notes[n], done));
			printf("\n");
			e.was = s;
		}
		if (shown > 1)
			printf("[vu1shadow] entre todos ahorran %.2f %% del reloj del hilo\n", all_saved);
		fflush(stdout);
		s_last = t;
		s_last_tsc = tsc;
	}

	void LogBad(const Entry& e, Field f, const Run& r, int idx, u32 hand, u32 mvu)
	{
		if (s_logged >= 40)
			return;
		s_logged++;
		printf("[vu1shadow] diferencia #%u en %s: %s[%d]: a mano %08x, microVU %08x (TOP %03x, ITOP %03x", s_logged, e.p->name, s_field_names[f], idx,
			hand, mvu, r.top & 0x3ff, r.itop & 0x3ff);
		for (u32 n = 0; n < kNotes; n++)
			if (e.p->notes[n])
				printf(", %s %u", e.p->notes[n], r.notes[n]);
		printf(")\n");
		fflush(stdout);
	}

	// 575 in the app. A strip's last vertices also read what is behind it, and Battlefield 2 leaves small negative integers there, which are NaNs
	// for the x86. An operation on two of them gives back its first operand's bits, and which one is first depends on how microVU gave out
	// the registers (seen on the PS4: ffffffc9 by hand and ffffffe0 microVU, both of the same input quadword; on the PC both gave ffffffc9). true:
	// a and b are both NaNs, and both were in the run's input: next to each other in memory (a vertex, or two in a row), or one in a register.
	__attribute__((noinline)) bool OtherNaN(u32 a, u32 b)
	{
		if ((a & 0x7fffffff) <= 0x7f800000 || (b & 0x7fffffff) <= 0x7f800000)
			return false;
		constexpr s32 kNever = -0x10000, kNear = 128;
		bool near = false, has_a = false, has_b = false;
		const auto look = [&](const u8* from, u32 bytes) {
			s32 at_a = kNever, at_b = kNever * 2;
			for (u32 i = 0; i < bytes; i += 4)
			{
				u32 w;
				std::memcpy(&w, from + i, 4);
				w |= 0x400000; // a signaling one comes out quiet
				const bool is_a = w == (a | 0x400000), is_b = w == (b | 0x400000);
				if (!is_a && !is_b)
					continue;
				at_a = is_a ? static_cast<s32>(i) : at_a;
				at_b = is_b ? static_cast<s32>(i) : at_b;
				near |= std::abs(at_a - at_b) <= kNear;
			}
			has_a |= at_a >= 0;
			has_b |= at_b >= 0;
		};
		const VURegs& in = *reinterpret_cast<const VURegs*>(s_before);
		look(reinterpret_cast<const u8*>(&in.VF), sizeof(in.VF));
		look(reinterpret_cast<const u8*>(&in.ACC), sizeof(in.ACC));
		const bool some = has_a || has_b;
		look(s_before + sizeof(VURegs), 0x4000);
		return near || (some && has_a && has_b);
	}

	// The packets sent, when they aren't the same bytes: whether each word that differs is one of those pairs. (A packet that the same run wrote
	// over afterwards is only here, not in what the memory's comparison sees.)
	bool KicksOtherNaN()
	{
		const KickLog &a = s_kicks_hand, &b = s_kicks_mvu;
		if (a.quiet != b.quiet || a.nans != b.nans || a.more != b.more)
			return false;
		for (u32 i = 0; i < std::min(a.nans, KickLog::kNans); i++)
			if (a.nan[i] != b.nan[i] && !OtherNaN(a.nan[i], b.nan[i]))
				return false;
		return true;
	}

	// The run by hand (on s_copy and s_mem) against microVU's (on VU1). true: the same.
	bool Compare(Entry& e, const Run& r)
	{
		Stats& s = e.s;
		bool wrong[fFields] = {};
		const auto mark = [&](Field f, int idx, u32 a, u32 b) {
			if (!wrong[f])
				LogBad(e, f, r, idx, a, b);
			wrong[f] = true;
		};
		u32 nans = 0;
		const auto same = [&](Field f, int idx, u32 a, u32 b) {
			if (a == b)
				return;
			if ((f == fMem || f == fVF || f == fACC) && OtherNaN(a, b))
				nans++;
			else
				mark(f, idx, a, b);
		};
		if (std::memcmp(s_mem, VU1.Mem, 0x4000) != 0)
			for (u32 i = 0; i < 0x4000; i += 4)
			{
				u32 a, b;
				std::memcpy(&a, s_mem + i, 4);
				std::memcpy(&b, VU1.Mem + i, 4);
				same(fMem, static_cast<int>(i), a, b);
			}
		const Program& p = *e.p;
		for (int v = 0; v < 32; v++)
			for (int l = 0; l < 4 && (!p.only_live || (p.live_vf >> v & 1)); l++)
				same(fVF, v * 4 + l, s_copy.VF[v].UL[l], VU1.VF[v].UL[l]);
		for (int v = 1; v < 16; v++)
			if (!p.only_live || (p.live_vi >> v & 1))
				same(fVI, v, s_copy.VI[v].US[0], VU1.VI[v].US[0]);
		if (!p.only_live)
		{
			for (int l = 0; l < 4; l++)
				same(fACC, l, s_copy.ACC.UL[l], VU1.ACC.UL[l]);
			same(fQ, 0, s_copy.VI[REG_Q].UL, VU1.VI[REG_Q].UL);
			same(fP, 0, s_copy.VI[REG_P].UL, VU1.VI[REG_P].UL);
			same(fP, 1, s_copy.pending_p, VU1.pending_p);
			same(fI, 0, s_copy.VI[REG_I].UL, VU1.VI[REG_I].UL);
			same(fI, 1, s_copy.VI[REG_R].UL, VU1.VI[REG_R].UL); // 479 in the app
			same(fClip, 4, s_copy.VI[REG_CLIP_FLAG].UL, VU1.VI[REG_CLIP_FLAG].UL);
			for (int i = 0; i < 4; i++)
				same(fClip, i, s_copy.micro_clipflags[i], VU1.micro_clipflags[i]);
			same(fKick, 1, r.div_flag, ForjaVU1ManoDivFlag());
		}
		same(fTPC, 0, s_copy.VI[REG_TPC].UL, VU1.VI[REG_TPC].UL);
		// With only_live, about the same: they're only added up (Get_vuCycles, the log).
		if (const u32 mine = static_cast<u32>(s_copy.cycle), its = static_cast<u32>(VU1.cycle); !p.only_live || (mine > its ? mine - its : its - mine) > 64 + its / 8)
			same(fCycles, 0, mine, its);
		same(fKick, 0, r.kick_vi & 0xffff, ForjaVU1ManoKickVI() & 0xffff);
		if (s_kicks_hand.n != s_kicks_mvu.n)
			mark(fKick, 100, s_kicks_hand.n, s_kicks_mvu.n);
		else if (s_kicks_hand.all != s_kicks_mvu.all && KicksOtherNaN())
			nans++;
		else if (s_kicks_hand.all != s_kicks_mvu.all)
		{
			u32 k = 0;
			while (k < 24 && k < s_kicks_hand.n && s_kicks_hand.each[k] == s_kicks_mvu.each[k])
				k++;
			mark(fKick, static_cast<int>(k + 2), 0, 0); // which one
		}
		bool any = false;
		for (int f = 0; f < fFields; f++)
			if (wrong[f])
			{
				s.fields[f]++;
				any = true;
			}
		s.bad += any;
		s.other_nan += nans != 0;
		s.other_q += s_copy.pending_q != VU1.pending_q;
		s.other_mac += s_copy.VI[REG_MAC_FLAG].UL != VU1.VI[REG_MAC_FLAG].UL || std::memcmp(s_copy.micro_macflags, VU1.micro_macflags, 16) != 0;
		s.other_status += s_copy.VI[REG_STATUS_FLAG].UL != VU1.VI[REG_STATUS_FLAG].UL ||
						  std::memcmp(s_copy.micro_statusflags, VU1.micro_statusflags, 16) != 0;
		return !any;
	}

	// The program's run on vu. With microVU's clamps (vu1Overflow) or without them, which the program looks at, but not its extra ones; the
	// rounding towards zero with denormals as zero. And the clip flag's four copies the same, as every run that gets to its E bit leaves
	// them: after one cut short (its cycles) they aren't, and it's microVU that puts them right, also in a program without a CLIP.
	// 481 in the app: the settings are asked before anything else (Knows). A program they rule out never gets armed, and each of its runs
	// went through the comparison's copy of the 16 KB first.
	FORJA_HOT bool Knows(const Program& p)
	{
		const u32 mxcsr = EmuConfig.Cpu.VU1FPCR.bitmask;
		if (CHECK_VU_EXTRA_OVERFLOW(1) || CHECK_VU_SIGN_OVERFLOW(1) || EmuConfig.Gamefixes.IbitHack || EmuConfig.Gamefixes.XgKickHack ||
			EmuConfig.Gamefixes.VuAddSubHack || (mxcsr & 0xe040) != 0xe040 || (p.no_clamps && CHECK_VU_OVERFLOW(1))) [[unlikely]]
		{
			static bool s_told = false;
			if (!s_told)
			{
				s_told = true;
				printf("[vu1shadow] ajustes que no sabe: límites %d, límites extra %d, límites con signo %d, IbitHack %d, XgKickHack %d, "
					   "VuAddSubHack %d, MXCSR %04x\n",
					CHECK_VU_OVERFLOW(1) ? 1 : 0, CHECK_VU_EXTRA_OVERFLOW(1) ? 1 : 0, CHECK_VU_SIGN_OVERFLOW(1) ? 1 : 0, EmuConfig.Gamefixes.IbitHack ? 1 : 0,
					EmuConfig.Gamefixes.XgKickHack ? 1 : 0, EmuConfig.Gamefixes.VuAddSubHack ? 1 : 0, mxcsr);
				fflush(stdout);
			}
			return false;
		}
		return true;
	}
	FORJA_HOT bool Hand(const Program& p, VURegs& vu, bool live, KickLog* log, Run& r)
	{
		const u32 mxcsr = EmuConfig.Cpu.VU1FPCR.bitmask;
		const __m128i clips = _mm_cmpeq_epi32(_mm_loadu_si128(reinterpret_cast<const __m128i*>(vu.micro_clipflags)),
			_mm_set1_epi32(static_cast<int>(vu.VI[REG_CLIP_FLAG].UL)));
		if (_mm_movemask_epi8(clips) != 0xffff) [[unlikely]]
		{
			r.reason = kState;
			return false;
		}
		const Kicker kick{vu.Mem, live, log};
		if (!p.fpu)
			return p.run(vu, kick, r);
		const u32 csr = _mm_getcsr();
		_mm_setcsr(mxcsr);
		const bool done = p.run(vu, kick, r);
		_mm_setcsr(csr);
		return done;
	}

	FORJA_HOT void Start(Run& r, u32 top, u32 itop)
	{
		std::memset(&r, 0, sizeof(r));
		r.top = top;
		r.itop = itop;
		r.kick_vi = ForjaVU1ManoKickVI(); // a run without an XGKICK or a DIV leaves the ones before
		r.div_flag = ForjaVU1ManoDivFlag();
	}

	bool Left(Entry& e, const Run& r)
	{
		e.s.left++;
		e.s.reasons[r.reason < kReasons ? r.reason : static_cast<u32>(kPath)]++;
		return false;
	}

	// microVU alone, timed.
	__attribute__((noinline)) bool TimeMvu(Entry& e, u32 run_cycles)
	{
		const u64 t0 = __builtin_ia32_rdtsc();
		CpuVU1->Execute(run_cycles);
		e.s.mvu_ticks += __builtin_ia32_rdtsc() - t0;
		e.s.mvu_n++;
		return true;
	}

	// 574 in the app, the lab's (vm-vu1-corridas-mal): the inputs of the first 32 runs that came out different, each one to a file as MTVU.cpp's
	// ForjaVU1RecordRun makes them (they hold the game's microcode: they stay on the PC).
	__attribute__((noinline)) void SaveBad(const u8* before, u32 start, u32 top, u32 itop)
	{
		static u32 s_saved = 0;
		if (s_saved >= 32)
			return;
		char path[96];
		std::snprintf(path, sizeof(path), "/data/ForjaSX2/logs/vu1corridas-mal-%u.bin", s_saved++);
		if (FILE* const f = std::fopen(path, "wb"))
		{
			const u32 all[2] = {1, static_cast<u32>(sizeof(VURegs))}, head[4] = {start, top, itop, 0};
			std::fwrite("VU1RUNS1", 1, 8, f);
			std::fwrite(all, 1, 8, f);
			std::fwrite(head, 1, 16, f);
			std::fwrite(before, 1, sizeof(VURegs), f);
			std::fwrite(VU1.Micro, 1, 0x4000, f);
			std::fwrite(before + sizeof(VURegs), 1, 0x4000, f);
			std::fclose(f);
		}
	}

	// A run compared: by hand on a copy, then microVU's on VU1 (the one kept). false: this doesn't do it, and microVU didn't run.
	__attribute__((noinline)) bool CheckRun(Entry& e, u32 run_cycles, u32 top, u32 itop, int mode)
	{
		Stats& s = e.s;
		Run r;
		Start(r, top, itop);
		std::memcpy(static_cast<void*>(&s_copy), &VU1, sizeof(VURegs));
		std::memcpy(s_mem, VU1.Mem, sizeof(s_mem));
		s_copy.Mem = s_mem;
		s_kicks_hand.Clear();
		s_kicks_mvu.Clear();
		const u64 t0 = __builtin_ia32_rdtsc();
		const bool done = Hand(*e.p, s_copy, false, &s_kicks_hand, r);
		const u64 t1 = __builtin_ia32_rdtsc();
		if (!done)
			return Left(e, r);
		// What came in, for OtherNaN and SaveBad: VU1 is still as it was.
		std::memcpy(s_before, static_cast<const void*>(&VU1), sizeof(VURegs));
		std::memcpy(s_before + sizeof(VURegs), VU1.Mem, 0x4000);
		const u64 t1b = __builtin_ia32_rdtsc();
		g_forja_vu1_kick_hook = NoteMvuKick;
		CpuVU1->Execute(run_cycles);
		g_forja_vu1_kick_hook = nullptr;
		const u64 t2 = __builtin_ia32_rdtsc();
		s.checked++;
		s.check_hand += t1 - t0;
		s.check_mvu += t2 - t1b;
		for (u32 n = 0; n < kNotes; n++)
			s.notes[n] += r.notes[n];
		if (!Compare(e, r))
		{
			if (g_forja_vu1_save_bad.load(std::memory_order_relaxed)) [[unlikely]]
				SaveBad(s_before, e.p->start, top, itop);
			if (!e.off && mode != 4)
			{
				e.off = true;
				e.armed = false;
				printf("[vu1shadow] %s, una diferencia: %s por esta sesión\n", e.p->name, mode >= 2 ? "vuelve al microVU" : "se deja de comparar");
				Report(true);
			}
		}
		else if (mode >= 2 && !e.armed && !e.off && s.checked >= kArm && mode != 4)
		{
			e.armed = true;
			printf("[vu1shadow] %s: %u corridas comparadas sin ninguna diferencia, desde ahora a mano%s\n", e.p->name, kArm,
				mode == 3 ? " (en el lado B)" : "");
			Report(true);
		}
		return true;
	}
} // namespace

bool ForjaVU1ManoShadow(u32 run_cycles, u32 top, u32 itop, u32 start_pc)
{
	if (!s_ready) [[unlikely]]
		Build();
	u32 i = s_first[(start_pc / 8) & 2047];
	if (i == 0) // none of these
		return false;
	while (!Code(s_all[i - 1])) // another upload's program with the same start
		if ((i = s_all[i - 1].next) == 0)
			return false;
	Entry& e = s_all[i - 1];
	Stats& s = e.s;
	s.runs++;
	if ((++s_calls & 0x1fff) == 0) [[unlikely]]
		Report(false);
	if (e.off)
		return false;
	if (!Knows(*e.p)) [[unlikely]] // 481 in the app
	{
		s.left++;
		s.reasons[kConfig]++;
		return false;
	}
	const int mode = g_forja_vu1_mano_shadow.load(std::memory_order_relaxed);
	s_pick = s_pick * 1664525u + 1013904223u;
	const u32 pick = s_pick >> 12; // 20 bits
	const bool side_a = mode == 3 && g_forja_copia_ab.load(std::memory_order_relaxed) != 1;
	if (mode == 1 || (side_a && e.armed)) // microVU's, whole; one in 64 timed; mode 1: one in 64 compared
	{
		if ((pick & 63) == 0)
			return TimeMvu(e, run_cycles);
		return mode == 1 && (pick & 63) == 1 && CheckRun(e, run_cycles, top, itop, mode);
	}
	// 379 in the app, "VU1 ligero": one in 4,096 of each, once 2,048 came out clean.
	const bool light = s.checked >= 2048 && g_forja_vu1_ligero.load(std::memory_order_relaxed);
	// 576: a program that nearly always leaves the run to microVU (paths not done by hand) would never get to kArm, and each look costs a copy of
	// the VU1's 16 KB: then only one in 64 is looked at.
	if (!e.armed && s.left > 64 + 4 * s.checked && (pick & 63) != 1)
	{
		s.left++;
		s.reasons[kPath]++;
		return false;
	}
	if (!e.armed || (pick & (light ? 4095 : (e.p->fpu ? kEvery : kEveryCopy) - 1)) == 1)
		return CheckRun(e, run_cycles, top, itop, mode);
	if ((pick & (light ? 4095 : 511)) == 2) // so that the log has microVU's time without the A/B
		return TimeMvu(e, run_cycles);
	Run r;
	Start(r, top, itop);
	const bool timed = (pick & 63) == 0;
	const u64 t0 = timed ? __builtin_ia32_rdtsc() : 0;
	if (!Hand(*e.p, VU1, true, nullptr, r))
		return Left(e, r);
	ForjaVU1ManoEnd(r.kick_vi, r.div_flag);
	if (timed)
	{
		s.hand_ticks += __builtin_ia32_rdtsc() - t0;
		s.hand_n++;
	}
	s.hand++;
	for (u32 n = 0; n < kNotes; n++)
		s.notes[n] += r.notes[n];
	return true;
}
