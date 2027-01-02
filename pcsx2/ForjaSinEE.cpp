// SPDX-FileCopyrightText: 2026 Forja SX2
// SPDX-License-Identifier: GPL-3.0+

#include "Common.h"

#if defined(PCSX2_PS4)
#include "ForjaIopThread.h"
#include "ForjaSinEE.h"
#include "ForjaVifThread.h"
#include "GS.h"
#include "Gif_Unit.h"
#include "MTGS.h"
#include "MTVU.h"
#include "VUmicro.h"
#include "Vif_Dma.h"
#include "Vif_Dynarec.h"
#include "ps4/core/ThreadAffinityPS4.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>

using namespace ForjaTramos;

extern std::atomic<int> g_forja_vif_nocopy_mode; // MTVU.cpp (175 in the app)
extern std::atomic<int> g_orbis_vif1_exec_early; // Vif_Unpack.cpp
extern std::atomic<bool> g_forja_vu1_bit_t; // x86/microVU.cpp (445 in the app)

namespace ForjaSinEE
{
std::atomic<int> g_modo{0};
std::atomic<int> g_lado{0};
std::atomic<u32> g_espera{0};
std::atomic<bool> g_tope_auto{false}; // 721
std::atomic<bool> g_gif{false};
std::atomic<bool> g_bits_dt{false};
std::atomic<int> g_seguidas{1};
std::atomic<int> g_chicas{16};
bool g_espera_gif = false;
u64 g_etiquetas = 0;

// ---------------------------------------------------------------------------------------------------------------------------------
// The buffers' lists
// ---------------------------------------------------------------------------------------------------------------------------------
namespace
{
	constexpr u32 kPasos = 131072, kGuion = 32768, kTramos = 4096, kAparte = 131072, kAvisos = 1024, kTrx = 2048;
	constexpr u32 kMaxCiclos = 6144, kMaxQw = 1024; // a tramo's size

	Reparto* s_rep = nullptr;
	Lista* s_buf = nullptr; // its kListas
	Armador s_armador; // the copy thread's
	Numeros s_numeros; // 399 in the app: the copy thread's
	static_assert(Numeros::kTope == FORJA_UPK_NUMEROS);

	// What the copy thread did (written by it).
	struct alignas(64) CuentaCopia
	{
		u64 n = 0, ticks = 0, palabras = 0, pasos = 0, tramos = 0, etiquetas = 0, en_tramos = 0, falla[8] = {}, raras[RARA_TOPE] = {}, tardias = 0;
	};
	CuentaCopia s_cc;

	void* s_crudos[3 + kBufs * 6]; // what malloc gave, for Libera
	u32 s_ncrudos = 0;

	template <class T>
	T* Pide(u32 n)
	{
		void* const raw = std::malloc(sizeof(T) * n + 64);
		if (!raw)
			return nullptr;
		s_crudos[s_ncrudos++] = raw;
		return reinterpret_cast<T*>((reinterpret_cast<uptr>(raw) + 63) & ~static_cast<uptr>(63));
	}
} // namespace

// ---------------------------------------------------------------------------------------------------------------------------------
// The EE's state
// ---------------------------------------------------------------------------------------------------------------------------------
namespace
{
	// What the EE has before each tag of a chain being checked.
	struct alignas(64) Foto
	{
		Reg r;
		u64 ciclo, vueltas_vu; // the EE's clock; the VU1's ring: laps
		s32 pos_vu; // and place
		u32 pos_gs, avisos_gs; // the GS's ring: place, and the VU1's notices held outside it
		u32 t; // host ticks since the chain's start >> 6, without the checking's own
		u32 media;
		u8 salto16, gif_libre, p3_libre, sin_cola;
		u8 relleno[24];
	};
	static_assert(sizeof(Foto) == 128);
	constexpr u32 kFotos = 16384; // the last ones: a tramo is compared as soon as it's written
	Foto* s_fotos = nullptr;

	enum Dif : u32
	{
		DIF_REG, // the registers at a tramo's end
		DIF_VU, // the VU1's ring: another order or another field
		DIF_VU_DATOS, // only the data
		DIF_GS, // the GS's ring
		DIF_GS_DATOS, // only the data, and too much of it (DatosGS)
		DIF_ORDEN, // a list that makes no sense
		DIF_TOPE,
	};

	struct alignas(64) Estado
	{
		Lista* b = nullptr;
		int que = 0; // 1 check, 2 use
		u32 seq = 0, k = 0; // the chain; its next tramo
		u32 fotos = 0; // the tags seen
		bool rota = false; // a difference in this chain: no more comparing
		u64 t0 = 0, t_comp = 0; // the chain's start (host ticks) and the ticks spent checking it
		u32 media0 = 0;
		double real = 0, calculado = 0; // its tramos' EE cycles
		u32 comparadas = 0; // tags in the tramos compared
		u32 iguales = 0; // its tramos compared whole, both rings, the same
		// The same chain as the EE would take it (Simula).
		u64 sim = 0;
		u32 sim_etiqueta = 0, sim_sin_ee = 0, sim_tarde = 0;
		// Mode 2: the tags up to `hasta` walked for `por`; the skip's cycles still owed.
		u32 hasta = 0, por = 0, debe = 0;
		u32 esp_gif = 0; // 411: looks at this tramo with PATH3 sending
		// 366 in the app: the cycles left to the game so far, the ones the clock still has to take back, when it was left last (host ticks), and
		// whether the game had nothing to do with them.
		u32 esperado = 0, credito = 0;
		// 721: the tags copied at the last wait, the cycles left to the game since then without one more, and the ones at this same tag (before tramo
		// parada_k). Mode 1: the first tag (+ 1) the EE went through with it not copied yet, and when; atras: that was long before.
		u32 va = 0, quieta = 0, parada = 0, parada_k = 0, sin_leer = 0, sin_leer_c = 0;
		bool atras = false;
		u64 t_espera = 0;
		bool ociosa = false;
		u32 direct_qw = 0, gs_qw = 0; // its DIRECTs' quadwords compared, and the ones the game had changed since the copy
		double k_x = 0, k_r = 0; // K: its tramos' quadwords and tags, and their cycles without the programs' skip
	};
	Estado s;
	std::atomic<bool> s_vetada{false};
	constexpr u32 kArma = 120; // the chains checked first in modes 2 and 3 (then 1 in 64)
	std::atomic<u32> s_buenas{0}; // checked whole without a difference
	u32 s_avisos_log = 0, s_avisos_gs = 0;
	// Toca: 8 touches within 512 chains. The seven games measured with it (2,451 windows, 408 to 444) never had one; Downhill Domination has one
	// in 4 chains, and 40 s after its first the VU1 got start addresses that aren't of any program and never came back (r445a).
	constexpr u32 kToques = 8, kToquesCadenas = 512;
	u32 s_toques = 0;
	u64 s_toques_desde = 0;
	// 449 in the app: chains with a SIGNAL of the GS in the middle (counted by the copy thread). It calls the game's own handler, which starts
	// what the rest of the chain needs (Guitar Hero III: the menu's next texture, by PATH3). A chain that doesn't take the time it took doesn't
	// wait for it: the texts and the covers were gone (r445a, r447a), with every tramo compared the same. None of the other ten games measured
	// has one, in any window: such a game keeps the usual way.
	constexpr u32 kConSignal = 4;
	std::atomic<u32> s_con_signal{0};
	// EE cycles a quadword or tag (besides the programs' skip): 1 is the VIF1's own count, and a step joined to the event scan (the 151's)
	// takes none. From the last checked chains' totals (their cycles over their quadwords and tags, the older ones weighing 7/8 each time),
	// worked out at each one's end: it's right before the first chain is used, and a few checked chains after the scene changes.
	std::atomic<float> s_K{0.9f};
	double s_kx = 0, s_kr = 0; // EE
	constexpr u32 kTope = 12288; // the most the clock jumps at once: under an hblank (the programs' own jumps, one by one, are under 3.000)
	constexpr u32 kDetras = 64; // 721: tags: nothing changes in the time the EE walks them
	constexpr u32 kPerdones = 64; // 721: the lists of a session that may be different because they were copied late (a fault here shows in the others)
	u32 s_perdones = 0;

	// Why a tag of a chain without the EE was walked.
	enum Andada : u32
	{
		AND_TARDE, // its tramo wasn't written yet
		AND_FUERA, // in no tramo
		AND_GIF, // the GIF busy (PATH3 going on, a SIGNAL waiting), or a FLUSHA with PATH3 waiting
		AND_VIF, // the VIF1 or the DMA controller with something pending
		AND_TOPE,
	};

	// 408 in the app: why the GIF didn't take a tramo.
	enum PorGif : u32
	{
		GIF_PARADO, // SIGNAL, PSE or DIR
		GIF_P2, // PATH2 at it, or with a packet open
		GIF_P1, // PATH1 at it, or its packets waiting and the tramo flushes them
		GIF_P3_FLUSHA, // PATH3 at it: the tramo has a FLUSHA or a DIRECTHL
		GIF_P3_ESPERA, // a FLUSH after one of its programs
		GIF_P3_DIRECT, // a DIRECT
		GIF_P3_CORTE, // one of the last two, and PATH3's image could be cut there (IMT)
		GIF_P3_SOLO, // none: it could be taken, not asked for (VifSinEEGif = 0)
		GIF_P3_QUIETO, // PATH3 not at it and not done: a packet to go on with
		GIF_TOPE,
	};

	// The session's counts, for the log (the EE writes them).
	struct alignas(64) Cuentas
	{
		u64 cadenas = 0, no[NO_MOTIVOS] = {}, comprobadas = 0, cortadas = 0;
		u64 etiquetas = 0; // in the chains asked for
		u64 iguales = 0, dif[DIF_TOPE] = {}, sin_comparar[4] = {}; // tramos; not compared: ring gone round, GIF busy, PATH3 in between, other
		u64 copia_tarde = 0; // chains whose copy wasn't done at their end
		u64 tarde = 0; // tags the EE got to before their tramo was written
		u64 gif = 0; // tags whose tramo the GIF wouldn't have taken
		u64 sim_sin_ee = 0, sim_ticks = 0, sim_normal = 0, sim_n = 0;
		double error = 0, real = 0;
		u64 error_n = 0;
		double error_peor = 0; // in % (with its sign), one chain
		u64 t_comp = 0;
		u64 gsd_cadenas = 0, gsd_qw = 0; // chains, and quadwords for the GS, the game changed after the copy (tolerated)
		// Modes 2 and 3.
		u64 usadas = 0, u_etiquetas = 0, u_sin_ee = 0, u_tramos = 0, u_programas = 0, u_andadas[AND_TOPE] = {}, u_avisos = 0, u_ticks = 0;
		u64 u_esperas = 0, u_ociosas = 0, u_giros = 0, u_giro_ticks = 0, u_quietas = 0, perdones = 0; // 366: times the game went on; chains it had nothing to do in; the lists waited for here
		u64 u_gif[GIF_TOPE] = {}, u_p3 = 0, u_p3_tramos = 0, u_esp_gif = 0; // 408: the tags walked for the GIF, by why; the ones taken with PATH3 sending
		u64 u_pagos = 0, u_cambiadas = 0; // the skip paid in more than one go; chains whose last tag wasn't the copied one any more
	};
	Cuentas c;

	// The VU1's thread, at MTVU_FORJA_SUELTA.
	struct alignas(64) CuentaVU
	{
		std::atomic<u64> suma{0}, n{0};
		std::atomic<u32> peor{0};
	};
	CuentaVU s_cvu;

	constexpr u64 kTicksEtiqueta = 1440; // 0,9 us: what a tag costs the EE the usual way (the 339's profile: 375 ms of DMA a second, 412.000 tags)
	constexpr u64 kTicksTramo = 3200; // 2 us (a guess): what taking a tramo will

	__fi u32 Media() { return vu1Thread.ForjaMedia(); }

	void Lee(Reg& r)
	{
		r.tadr = vif1ch.tadr;
		r.madr = vif1ch.madr;
		r.asr0 = vif1ch.asr0;
		r.asr1 = vif1ch.asr1;
		r.cycle = *reinterpret_cast<const u32*>(&vif1Regs.cycle) & 0xffffu;
		r.mask = vif1Regs.mask;
		r.code = vif1Regs.code;
		r.tops = static_cast<u16>(vif1Regs.tops);
		r.base = static_cast<u16>(vif1Regs.base);
		r.ofst = static_cast<u16>(vif1Regs.ofst);
		r.itops = static_cast<u16>(vif1Regs.itops);
		r.top = static_cast<u16>(vif1Regs.top);
		r.itop = static_cast<u16>(vif1Regs.itop);
		r.chcr_tag = static_cast<u16>(vif1ch.chcr._u32 >> 16);
		r.asp = static_cast<u8>(vif1ch.chcr.ASP);
		r.done = vif1.done ? 1 : 0;
		r.dbf = vif1Regs.stat.DBF ? 1 : 0;
		r.mode = static_cast<u8>(vif1Regs.mode);
		std::memset(r.relleno, 0, sizeof(r.relleno));
		r.tag_dir = r.tag0 = r.tag1 = r.relleno2 = 0;
	}

	// The GIF as Gif_Unit::OrbisMtvuFastPacket wants it: idle, PATH2 done, no notice of the VU1's waiting, PATH3 done or masked.
	bool GifLibre(bool& p3_libre)
	{
		const tGIF_STAT st = gifRegs.stat;
		const Gif_Path& p3 = gifUnit.gifPath[GIF_PATH_3];
		p3_libre = p3.isDone();
		if (st.APATH != 0 || st.PSE || st.DIR || gifUnit.gsSIGNAL.queued || g_orbis_gif_fake.count[GIF_PATH_1] != 0 ||
			!gifUnit.gifPath[GIF_PATH_2].isDone())
			return false;
		return p3_libre || ((st.M3R || st.M3P) && (p3.state == GIF_PATH_IDLE || p3.state == GIF_PATH_WAIT));
	}

	// 408 in the app: what a tramo finds when the GIF isn't idle. GIF_TOPE: PATH3 is sending (a texture going up) and nothing in the tramo has
	// to wait for it: its programs' packets go through the GIF's own arbitration, as in the walk.
	u32 PorQueGif(const Tramo& t)
	{
		const tGIF_STAT st = gifRegs.stat;
		if (st.PSE || st.DIR || gifUnit.gsSIGNAL.queued)
			return GIF_PARADO;
		if (st.APATH == 2 || !gifUnit.gifPath[GIF_PATH_2].isDone())
			return GIF_P2;
		if (st.APATH == 1 || (g_orbis_gif_fake.count[GIF_PATH_1] != 0 && (t.banderas & (PIDE_P1_LIBRE | TIENE_DIRECT))))
			return GIF_P1;
		if (t.banderas & PIDE_P3_LIBRE)
			return GIF_P3_FLUSHA;
		if (st.APATH != 3)
			return GIF_P3_QUIETO;
		if (t.banderas & (PIDE_ESPERA_P1 | TIENE_DIRECT))
			return gifUnit.CanDoP3Slice() ? GIF_P3_CORTE : (t.banderas & TIENE_DIRECT) ? GIF_P3_DIRECT : GIF_P3_ESPERA;
		return g_gif.load(std::memory_order_relaxed) ? GIF_TOPE : GIF_P3_SOLO;
	}

	// VU_Thread::ExecuteVU's cycle skip for `programas` programs of `media` cycles.
	__fi u32 Salto(u32 programas, u32 media, u32 salto16)
	{
		return programas * (std::min(std::max(media, 4u), 3000u) * salto16 / 16);
	}

	const char* const kDif[DIF_TOPE] = {"registros", "orden para el VU1", "datos para el VU1", "orden para el GS", "datos para el GS", "lista"};

	// 721 in the app: this list was copied long after the EE went through it: the game had changed it by then. It isn't compared, and says nothing
	// of the others.
	bool Perdona()
	{
		if (!s.atras || s_perdones >= kPerdones)
			return false;
		s_perdones++;
		c.perdones++;
		s.rota = true;
		return true;
	}

	void Diferencia(u32 cual, const Tramo& t, u32 a, u32 b, u32 d, u32 e)
	{
		if (Perdona())
			return;
		c.dif[cual]++;
		s.rota = true;
		s_vetada.store(true, std::memory_order_relaxed);
		if (++s_avisos_log <= 8)
		{
			printf("[sinee] DIFERENCIA en la cadena %u, tramo %u (etiquetas %u a %u, %u programas): %s: %x %x | %x %x; los modos 2 y 3 quedan "
				   "apagados en este juego hasta el proximo arranque\n",
				s.seq, s.k, t.etiq0, t.etiq0 + t.etiquetas, t.programas, kDif[cual], a, b, d, e);
			fflush(stdout);
		}
	}

	void DiferenciaReg(const Tramo& t, const Reg& lista, const Reg& real, const char* donde)
	{
		if (Perdona())
			return;
		if (s_avisos_log < 8)
		{
			const u32 x[2][19] = {{lista.tadr, lista.madr, lista.asr0, lista.asr1, lista.cycle, lista.mask, lista.code, lista.tops, lista.base,
									  lista.ofst, lista.itops, lista.top, lista.itop, lista.chcr_tag, lista.asp, lista.done, lista.dbf, lista.mode, 0},
				{real.tadr, real.madr, real.asr0, real.asr1, real.cycle, real.mask, real.code, real.tops, real.base, real.ofst, real.itops, real.top,
					real.itop, real.chcr_tag, real.asp, real.done, real.dbf, real.mode, 0}};
			for (int i = 0; i < 2; i++)
			{
				printf("[sinee] %s %s (TADR MADR ASR0 ASR1 CYCLE MASK CODE TOPS BASE OFST ITOPS TOP ITOP TAG ASP fin DBF MODE):", donde,
					i ? "real " : "lista");
				for (int k = 0; k < 18; k++)
					printf(" %x", x[i][k]);
				printf("\n");
			}
		}
		Diferencia(DIF_REG, t, lista.tadr, lista.code, real.tadr, real.code);
	}
} // namespace

void Enciende(int modo, u32 juego)
{
	static u32 s_juego = 0;
	const bool otro = juego != s_juego || modo != g_modo.load(std::memory_order_relaxed);
	s_juego = juego;
	g_modo.store(modo, std::memory_order_relaxed);
	if (!otro) // the same game's profile read again (a row of the menu): a difference seen stays seen
		return;
	g_lado.store(0, std::memory_order_relaxed);
	s_vetada.store(false, std::memory_order_relaxed);
	s_perdones = 0;
	Rearma();
	s_K.store(0.9f, std::memory_order_relaxed);
	s_avisos_log = s_avisos_gs = 0;
	s_toques = 0;
	s_con_signal.store(0, std::memory_order_relaxed);
}

bool Armada()
{
	return s_buenas.load(std::memory_order_relaxed) >= kArma;
}

void Rearma()
{
	s_buenas.store(0, std::memory_order_relaxed);
	s_kx = s_kr = 0; // K from its first chain on
}

bool Vetada()
{
	return s_vetada.load(std::memory_order_relaxed);
}

const Paso* Pasos(u32 k) { return s_buf[k].l.pasos; }
const EntradaGS* Guion(u32 k) { return s_buf[k].l.guion; }
const u32* CopiaDe(u32 k) { return s_buf[k].copia; }
const u32* AparteDe(u32 k) { return s_buf[k].l.aparte; }

void Mal(u32 que)
{
	if (!s_vetada.exchange(true, std::memory_order_relaxed))
	{
		printf("[sinee] un paso que el hilo del VU1 no conoce (%x): los modos 2 y 3 quedan apagados en este juego hasta el proximo arranque\n", que);
		fflush(stdout);
	}
}

void Libera()
{
	s_buf = nullptr;
	s_rep = nullptr;
	s_fotos = nullptr;
	while (s_ncrudos)
		std::free(s_crudos[--s_ncrudos]);
	printf("[sinee] sin memoria para las listas: apagada\n");
	fflush(stdout);
}

bool Reserva()
{
	static bool s_intento = false;
	if (s_intento)
		return s_buf != nullptr;
	s_intento = true;
	Reparto* const rep = Pide<Reparto>(1);
	Foto* const fotos = Pide<Foto>(kFotos);
	bool bien = rep && fotos;
	if (rep)
		new (rep) Reparto();
	for (u32 k = 0; bien && k < kBufs; k++)
	{
		Reparto::Bufer& b = rep->bufer[k];
		b.l.pasos = Pide<Paso>(b.l.max_pasos = kPasos);
		b.l.guion = Pide<EntradaGS>(b.l.max_guion = kGuion);
		b.l.tramos = Pide<Tramo>(b.l.max_tramos = kTramos);
		b.l.aparte = Pide<u32>(b.l.max_aparte = kAparte);
		b.l.avisos = Pide<Aviso>(b.l.max_avisos = kAvisos);
		b.l.trx = Pide<Trx>(b.l.max_trx = kTrx);
		bien = b.l.pasos && b.l.guion && b.l.tramos && b.l.aparte && b.l.avisos && b.l.trx;
	}
	if (!bien)
	{
		Libera();
		return false;
	}
	s_fotos = fotos; // whole, or not at all: the resets read them whenever they come
	s_rep = rep;
	s_buf = rep->lista;
	return true;
}

bool Libre(u32 buf)
{
	return !s_rep || s_rep->Libre(buf);
}

void PonCopia(u32 buf, u32* copia, u32 words)
{
	s_rep->bufer[buf].copia = copia;
	s_rep->bufer[buf].max_copia = words;
}

int Elige(u32 otros)
{
	return s_rep->Elige(otros, g_seguidas.load(std::memory_order_relaxed) != 0);
}

void NoPuede(u32 motivo)
{
	c.no[motivo]++;
}

// The VU1's D or T bit asked for (FBRST, set once at boot): a program could stop halfway and call the EE, and those games stay out.
// 445 in the app: it takes a program with the T bit in it, and microVU sees it when it translates one; the D bit stops nothing here
// (microVU_Misc.h, doDBitHandling). So the four measured games that set it got in: Need for Speed Most Wanted gained (24.1 to 26 frames a
// second), but Downhill Domination hung (Toca) and Guitar Hero III's menu wasn't right (r445a). 448: only the games whose profile says so.
static bool ParaPorBitT()
{
	const u32 fbrst = VU0.VI[REG_FBRST].UL;
	if ((fbrst & 0x0c00) == 0) [[likely]]
		return false;
	return !g_bits_dt.load(std::memory_order_relaxed) || ((fbrst & 0x0800) != 0 && g_forja_vu1_bit_t.load(std::memory_order_relaxed));
}

// 579 in the app: whether the chain about to start ends within g_chicas tags and kChicaQw quadwords (more data than that is worth the copy). As
// CopiaYArma walks it.
static bool Chica()
{
	constexpr u32 kChicaQw = 512;
	const int tope = g_chicas.load(std::memory_order_relaxed);
	u32 tadr = vif1ch.tadr, qw = 0, asp = vif1ch.chcr.ASP, asr[2] = {vif1ch.asr0, vif1ch.asr1};
	for (int n = 0; n < tope; n++)
	{
		bool spr = false;
		const u32* const t = ForjaCadMap(tadr, 16, spr);
		if (!t || asp > 2)
			return false;
		const u32 qwc = t[0] & 0xffff, detras = tadr + 16 + qwc * 16;
		if ((qw += qwc) > kChicaQw)
			return false;
		if ((t[0] >> 31) && vif1ch.chcr.TIE)
			return true;
		switch ((t[0] >> 28) & 7)
		{
			case 1: // CNT
				tadr = detras;
				break;
			case 2: // NEXT
				tadr = t[1];
				break;
			case 3: // REF
			case 4: // REFS
				tadr += 16;
				break;
			case 5: // CALL: with the stack full the transfer ends
				if (asp == 2)
					return true;
				asr[asp++] = detras;
				tadr = t[1];
				break;
			case 6: // RET: with it empty too
				if (asp == 0)
					return true;
				tadr = asr[--asp];
				break;
			default: // REFE, END
				return true;
		}
	}
	return false;
}

int Decide()
{
	c.cadenas++;
	const int modo = g_modo.load(std::memory_order_relaxed);
	const auto no = [](u32 m) { c.no[m]++; return 0; };
	if (!THREAD_VU1 || !INSTANT_VU1)
		return no(NO_VU1);
	if (!vif1ch.chcr.DIR || vif1ch.chcr.MOD != CHAIN_MODE || vif1ch.qwc != 0)
		return no(NO_FORMA);
	if (dmacRegs.ctrl.MFD == MFD_VIF1 || dmacRegs.ctrl.STD == STD_VIF1 || !dmacRegs.ctrl.DMAE)
		return no(NO_DMAC);
	if (vif1.cmd || vif1.pass || vif1.irq || vif1.irqoffset.enabled || vif1.vifstalled.enabled || vif1.waitforvu || vif1.queued_program ||
		vif1Regs.stat.test(VIF1_STAT_VSS | VIF1_STAT_VIS | VIF1_STAT_VFS | VIF1_STAT_FDR | VIF1_STAT_VGW))
		return no(NO_A_MEDIAS);
	if (ForjaVifT::On() || g_forja_vif_tramos_mode.load(std::memory_order_relaxed) || g_forja_vif_nocopy_mode.load(std::memory_order_relaxed) ||
		g_orbis_vif1_exec_early.load(std::memory_order_relaxed))
		return no(NO_OTRA_VIA);
	if (CHECK_VIF1STALLHACK || CHECK_VIFFIFOHACK || CHECK_XGKICKHACK || CHECK_DMABUSYHACK || CHECK_INSTANTDMAHACK || CHECK_EETIMINGHACK)
		return no(NO_ARREGLO);
	if (ParaPorBitT())
		return no(NO_BITS_DT);
	if (Chica())
		return no(NO_CHICA);
	static u32 s_turno = 0;
	s_turno++;
	if (modo == 1) // one chain in two (the others are today's, untouched)
		return (s_turno & 1) ? 1 : no(NO_LADO_A);
	if (s_vetada.load(std::memory_order_relaxed))
		return no(NO_VETO);
	if (!Armada())
		return 1;
	if (modo == 3 && !g_lado.load(std::memory_order_relaxed))
		return no(NO_LADO_A);
	return (s_turno & 63) == 0 ? 1 : 2;
}

void Encarga(u32 k, u32 seq, int que)
{
	Lista& b = s_buf[k];
	b.vida.Toma(seq);
	Lee(b.e.reg);
	b.e.reg.done = 0;
	b.e.tte = vif1ch.chcr.TTE;
	b.e.tie = vif1ch.chcr.TIE;
	b.e.salto16 = VU_Thread::ForjaSalto16();
	b.e.media = Media();
	b.e.max_ciclos = kMaxCiclos;
	b.e.tope = g_tope_auto.load(std::memory_order_relaxed); // 721
	b.e.max_qw = kMaxQw;
	b.e.numeros = &s_numeros;
	s = {};
	s.b = &b;
	s.que = que;
	s.seq = seq;
	s.t0 = __builtin_ia32_rdtsc();
	g_forja_sinee_viva = true;
}

u32 Copia(u32 k, u32 max_tags)
{
	const u64 t0 = __builtin_ia32_rdtsc();
	u32 *buf = nullptr, max_words = 0;
	Lista& b = s_rep->Abre(k, buf, max_words); // 579 in the app
	Armador& armador = s_armador;
	armador.Empieza(b.l, b.e, &b.vida.pub);
	u32 words = 0, tags = 0;
	struct Mapa
	{
		Lista& b;
		const bool cede, tope;
		u32 vueltas = 0, leidas = 0;
		bool tardia = false; // 721: the EE is ahead: the game may have changed what it read
		const u32* operator()(u32 addr, u32 bytes, bool& spr)
		{
			// 366 in the app: on the IOP's core, that thread's turn. 397: only when it has something to do (looked at every ~4 us).
			if (cede && (++vueltas & 15) == 0 && ForjaIop::QuiereNucleo())
				PS4ThreadAffinity::YieldCore();
			return ForjaCadMap(addr, bytes, spr);
		}
		const u32* Etiqueta(u32 addr, bool& spr) // 721
		{
			const u32* const p = (*this)(addr, 16, spr);
			if (!tope)
				return p;
			if (b.vida.ee.load(std::memory_order_relaxed) > leidas + kDetras) [[unlikely]]
			{
				tardia = true;
				return nullptr;
			}
			b.vida.va.store(++leidas, std::memory_order_relaxed);
			return p;
		}
	};
	Mapa mapa{b, PS4ThreadAffinity::VifSharesIop(), b.e.tope};
	const u32 st = CopiaYArma(b.e, armador, buf, max_words, max_tags, mapa, words, tags);
	s_rep->Acaba(k, armador.Usado(), words, st != 4, !mapa.tardia);
	s_cc.n++;
	s_cc.ticks += __builtin_ia32_rdtsc() - t0;
	s_cc.palabras += words;
	s_cc.pasos += armador.Pasos();
	s_cc.tramos += armador.Tramos();
	s_cc.etiquetas += armador.etiquetas;
	s_cc.en_tramos += armador.etiquetas_en_tramos;
	for (u32 i = 0; i < RARA_TOPE; i++)
		s_cc.raras[i] += armador.raras[i];
	if (mapa.tardia)
		s_cc.tardias++;
	else if (st != 1)
		s_cc.falla[st & 7]++;
	// 543 in the app: a list that points outside the memory: the game had written over the chain before it was copied. The second time in a session the
	// game is left to go on over its chain a quarter of what it was (g_espera, 366). Need for Speed Most Wanted stopped after one (2026-12-26).
	if (static std::atomic<u32> s_fuera{0}; st == 6 && !mapa.tardia && s_fuera.fetch_add(1, std::memory_order_relaxed) + 1 == 2)
	{
		const u32 antes = g_espera.load(std::memory_order_relaxed);
		if (antes > 1000000)
			g_espera.store(1000000, std::memory_order_relaxed);
		printf("[sinee] dos listas de este juego apuntan fuera de la memoria: la cadena espera %u ciclos como mucho (antes %u)\n", std::min(antes, 1000000u), antes);
		fflush(stdout);
	}
	if (armador.raras[RARA_SIGNAL] && s_con_signal.fetch_add(1, std::memory_order_relaxed) + 1 == kConSignal &&
		!s_vetada.exchange(true, std::memory_order_relaxed))
	{
		printf("[sinee] las listas de este juego lo llaman a mitad de camino (SIGNAL): apagada en este juego hasta el proximo arranque\n");
		fflush(stdout);
	}
	b.vida.hecho.store(1, std::memory_order_release);
	return st;
}

// ---------------------------------------------------------------------------------------------------------------------------------
// Mode 1: what the EE did against the lists
// ---------------------------------------------------------------------------------------------------------------------------------
namespace
{
	void Fotografia(u32 i)
	{
		Foto& f = s_fotos[i % kFotos];
		Lee(f.r);
		f.ciclo = cpuRegs.cycle;
		f.vueltas_vu = vu1Thread.OrbisWraps();
		f.pos_vu = vu1Thread.ForjaPos();
		f.pos_gs = MTGS::ForjaPos();
		f.avisos_gs = MTGS::s_forja_mtvu_pending;
		f.media = Media();
		f.salto16 = static_cast<u8>(std::min(VU_Thread::ForjaSalto16(), 255u));
		bool p3 = false;
		f.gif_libre = GifLibre(p3);
		f.p3_libre = p3;
		f.sin_cola = !vif1.queued_program;
		f.t = static_cast<u32>((__builtin_ia32_rdtsc() - s.t0 - s.t_comp) >> 6);
	}

	// This tramo as an EE that doesn't walk would have met it: nothing of the game's own code in between counted (the worst for the copy).
	void Simula(const Tramo& t, const Foto& a, u32 pub_ticks)
	{
		s.sim += static_cast<u64>(t.etiq0 - s.sim_etiqueta) * kTicksEtiqueta; // the tags in no tramo
		const bool sirve = a.gif_libre && a.sin_cola && (a.p3_libre || !(t.banderas & PIDE_P3_LIBRE));
		if (sirve && pub_ticks <= s.sim)
		{
			s.sim += kTicksTramo;
			s.sim_sin_ee += t.etiquetas;
		}
		else
		{
			s.sim += static_cast<u64>(t.etiquetas) * kTicksEtiqueta;
			s.sim_tarde += t.etiquetas;
		}
		s.sim_etiqueta = t.etiq0 + t.etiquetas;
		if (!sirve)
			c.gif += t.etiquetas;
	}

	// Only the data of a DIRECT differs: the game wrote it with the chain already running (Shadow of the Colossus, one checked chain in 18:
	// colours and alphas of effects). The EE read them later, the copy has them as they were at the chain's start; neither is what the PS2
	// would have to the cycle, and the packets' shape is the copy's own in modes 2 and 3 (the script was made from it). Counted, told a few
	// times, and only too much of it turns the way off (Fin): a game that fills its data while the DMA goes would send the last frame's.
	void DatosGS(const Tramo& t, const u32 d[4])
	{
		if (!s.gs_qw)
			c.gsd_cadenas++;
		s.gs_qw += d[1];
		c.gsd_qw += d[1];
		if (++s_avisos_gs <= 6)
		{
			printf("[sinee] datos para el GS que el juego cambio con la cadena andando (no apaga): cadena %u, tramo %u (etiquetas %u a %u), %u de %u "
				   "cuadwords; el primero en la entrada %u: el EE %x, la copia %x\n",
				s.seq, s.k, t.etiq0, t.etiq0 + t.etiquetas, d[1], t.direct_qw, d[0], d[2], d[3]);
			fflush(stdout);
		}
	}

	void Compara(const Tramo& t)
	{
		const Lista& b = *s.b;
		if (!t.etiquetas || t.paso0 + t.npasos > b.l.max_pasos || t.guion0 + t.nguion > b.l.max_guion)
		{
			Diferencia(DIF_ORDEN, t, t.paso0, t.npasos, t.guion0, t.nguion);
			return;
		}
		const u32 fin = t.etiq0 + t.etiquetas;
		if (s.fotos - t.etiq0 > kFotos)
		{
			c.sin_comparar[0]++;
			return;
		}
		const Foto& a = s_fotos[t.etiq0 % kFotos];
		const Foto& z = s_fotos[fin % kFotos];
		// When it was written, from the chain's start (t_pub counts in 256 host ticks and goes round).
		const u32 pub = static_cast<u32>(static_cast<s32>(t.t_pub - static_cast<u32>(s.t0 >> 8)));
		const u32 pub_ticks = static_cast<s32>(pub) > 0 ? pub << 8 : 0;
		if ((pub_ticks >> 6) > a.t)
			c.tarde += t.etiquetas;
		Simula(t, a, pub_ticks);

		if (!RegIgual(t.ini, a.r))
		{
			DiferenciaReg(t, t.ini, a.r, "antes");
			return;
		}
		if (!RegIgual(t.fin, z.r))
		{
			DiferenciaReg(t, t.fin, z.r, "despues");
			return;
		}
		// The clock: the real cycles between the two boundaries and the ones a tramo would take.
		{
			const double real = static_cast<double>(z.ciclo - a.ciclo), salto = Salto(t.programas, a.media, a.salto16);
			s.real += real;
			const double x = static_cast<double>(t.qw) + t.etiquetas;
			s.calculado += salto + s_K.load(std::memory_order_relaxed) * x;
			s.k_x += x;
			s.k_r += real - salto;
			s.comparadas += t.etiquetas;
		}
		u32 det[4] = {};
		const int vu = vu1Thread.ForjaCompara(a.pos_vu, a.vueltas_vu, z.pos_vu, z.vueltas_vu, b.l.pasos + t.paso0, t.npasos, t.est_cycle, t.est_mask,
			b.copia, b.l.aparte, det);
		if (vu == 1 || vu == 2)
		{
			Diferencia(vu == 1 ? DIF_VU : DIF_VU_DATOS, t, det[0], det[1], det[2], det[3]);
			return;
		}
		if (vu >= 3)
		{
			c.sin_comparar[vu == 3 ? 0 : 3]++;
			return;
		}
		if (!a.gif_libre || !z.gif_libre || !a.sin_cola || !z.sin_cola)
		{
			c.sin_comparar[1]++;
			return;
		}
		const int gs = MTGS::ForjaCompara(a.pos_gs, a.avisos_gs, z.pos_gs, z.avisos_gs, b.l.guion + t.guion0, t.nguion, b.copia, det);
		if (gs == 1)
		{
			Diferencia(DIF_GS, t, det[0], det[1], det[2], det[3]);
			return;
		}
		if (gs >= 3)
		{
			c.sin_comparar[gs == 3 ? 2 : 3]++;
			return;
		}
		s.direct_qw += t.direct_qw;
		if (gs == 2)
			DatosGS(t, det);
		else
			c.iguales++;
		s.iguales++;
	}

	// The tramos written so far whose tags the EE is through with.
	void ComparaHasta(u32 etiqueta)
	{
		const u32 pub = s.b->vida.pub.load(std::memory_order_acquire);
		if (s.k >= pub || s.rota)
			return;
		const u64 t0 = __builtin_ia32_rdtsc();
		while (s.k < pub && !s.rota)
		{
			const Tramo& t = s.b->l.tramos[s.k];
			if (t.etiq0 + t.etiquetas > etiqueta)
				break;
			Compara(t);
			s.k++;
		}
		const u64 dt = __builtin_ia32_rdtsc() - t0;
		s.t_comp += dt;
		c.t_comp += dt;
	}
} // namespace

// ---------------------------------------------------------------------------------------------------------------------------------
// Modes 2 and 3: a tramo taken at once
// ---------------------------------------------------------------------------------------------------------------------------------
namespace
{
	// The chain's part from its buffer is over: the two threads say when they get there, and the buffer is free then.
	void Suelta()
	{
		Vida& v = s.b->vida;
		const u32 t = static_cast<u32>(__builtin_ia32_rdtsc() >> 8);
		if (v.Cierra())
		{
			const u32 k = static_cast<u32>(s.b - s_buf);
			vu1Thread.ForjaSuelta(k, s.seq, t);
			MTGS::ForjaSuelta(k, s.seq);
		}
		else
			vu1Thread.ForjaSuelta(kSinBufer, 0, t);
	}

	// Whether the VIF1 and its channel are as the armador takes them between two tags.
	bool VifLibre()
	{
		if (!THREAD_VU1 || !INSTANT_VU1) // the settings changed with the chain going: two threads can't run the VU1
			return false;
		return !(vif1.cmd || vif1.pass || vif1.irq || vif1.irqoffset.enabled || vif1.vifstalled.enabled || vif1.waitforvu || vif1.queued_program ||
				 vif1ch.qwc || vif1Regs.stat.test(VIF1_STAT_VSS | VIF1_STAT_VIS | VIF1_STAT_VFS | VIF1_STAT_FDR | VIF1_STAT_VGW) ||
				 dmacRegs.ctrl.STD == STD_VIF1 || ParaPorBitT());
	}

	__fi const u32* Dato(const Lista& b, u32 ref)
	{
		return (ref & REF_APARTE) ? b.l.aparte + (ref & ~REF_APARTE) : b.copia + ref;
	}

	// The registers at a tramo's end, as its last tag leaves them.
	void Pon(const Lista& b, const Tramo& t)
	{
		const Reg& r = t.fin;
		vif1ch.tadr = r.tadr;
		vif1ch.madr = r.madr;
		vif1ch.asr0 = r.asr0;
		vif1ch.asr1 = r.asr1;
		vif1ch.chcr._u32 = (vif1ch.chcr._u32 & 0xffcfu) | (static_cast<u32>(r.asp) << 4) | (static_cast<u32>(r.chcr_tag) << 16);
		*reinterpret_cast<u32*>(&vif1Regs.cycle) = r.cycle;
		vif1Regs.mask = r.mask;
		vif1Regs.code = r.code;
		vif1Regs.tops = r.tops;
		vif1Regs.base = r.base;
		vif1Regs.ofst = r.ofst;
		vif1Regs.itops = r.itops;
		vif1Regs.top = r.top;
		vif1Regs.itop = r.itop;
		vif1Regs.mode = r.mode;
		vif1Regs.num = 0;
		vif1Regs.stat.DBF = r.dbf != 0;
		vif1Regs.stat.VPS = 0;
		vif1Regs.stat.VEW = 0;
		vif1Regs.stat.FQC = 0;
		vif1.done = r.done != 0;
		vif1.irqoffset.value = 0;
		if (t.fila != REF_NADA)
			std::memcpy(&vif1.MaskRow, Dato(b, t.fila), 16);
		if (t.col != REF_NADA)
			std::memcpy(&vif1.MaskCol, Dato(b, t.col), 16);
		if (t.trx)
		{
			const Trx& x = b.l.trx[t.trx - 1];
			for (u32 k = 0; k < 3; k++)
			{
				if ((x.cuales >> k) & 1)
					vif1.transfer_registers[k] = x.v[k];
			}
		}
	}

	// The GIF's side of the tramo's programs and DIRECTs (Gif_Unit::Execute's end, OrbisMtvuFastPacket's), and its FINISH and LABEL notices.
	void PonGif(const Lista& b, const Tramo& t, bool p3_libre)
	{
		if (!t.nguion)
			return;
		gifUnit.gifPath[GIF_PATH_3].dmaRewind = 0;
		tGIF_STAT st = gifRegs.stat;
		st.P1Q = 0;
		if (t.direct_qw)
			st.P2Q = 0;
		st.OPH = 0;
		gifRegs.stat._u32 = st._u32;
		for (u32 k = 0; k < t.naviso; k++)
		{
			const Aviso& a = b.l.avisos[t.aviso0 + k];
			if (a.reg == 0x61)
			{
				gifUnit.gsFINISH.gsFINISHFired = false;
				gifUnit.gsFINISH.gsFINISHPending = true;
			}
			else
				GSSIGLBLID.LBLID = (GSSIGLBLID.LBLID & ~a.hi) | (a.lo & a.hi);
			c.u_avisos++;
		}
		if (p3_libre && !st.P2Q && !st.P3Q)
			Gif_FinishIRQ();
	}

	bool Anda(u32 por)
	{
		c.u_andadas[por]++;
		return false;
	}

	void Reloj(u32 ciclos)
	{
		cpuRegs.cycle += ciclos;
		VU0.cycle += ciclos;
	}

	void AvisaCopia(u32 etiqueta) // 721
	{
		if (s.b->e.tope && !s.b->vida.hecho.load(std::memory_order_relaxed))
			s.b->vida.ee.store(etiqueta, std::memory_order_relaxed);
	}

	// 721, mode 1, at each tag and at the end: did the game have kQuieta cycles or more since the EE went through a tag that wasn't copied yet? (The
	// one the copy thread is in counts as read before it is.)
	constexpr s32 kEspera = 8192;
	constexpr u32 kQuieta = 5 * kEspera, kParada = 8 * kEspera;
	void Atras(u32 etiqueta)
	{
		if (!s.b->e.tope || s.atras)
			return;
		const u32 ahora = static_cast<u32>(cpuRegs.cycle);
		if (s.sin_leer && ahora - s.sin_leer_c >= kQuieta)
		{
			s.atras = true;
			return;
		}
		const u32 leidas = s.b->vida.hecho.load(std::memory_order_relaxed) ? ~0u : s.b->vida.va.load(std::memory_order_relaxed);
		if (leidas > s.sin_leer)
			s.sin_leer = 0;
		if (!s.sin_leer && leidas < etiqueta + 2)
		{
			s.sin_leer = etiqueta + 1;
			s.sin_leer_c = ahora;
		}
	}

	// What's left of a tramo's skip, a step at a time with the event test in between (as the programs' own jumps, one by one), and before the
	// chain goes on: nothing piles up for its end.
	void Paga()
	{
		const u32 ya = std::min(s.debe, kTope);
		s.debe -= ya;
		Reloj(ya);
		c.u_pagos++;
		CPU_INT(DMAC_VIF1, 4);
	}

	// 366 in the app: a late list ([Forja] VifSinEEEspera). Shadow's chain is walked in 18 ms and its lists take 8 to 18: walking, the EE got
	// there first for 82 % of the tags. The game doesn't look at the VIF1 until millions of cycles after a chain, so it goes on kEspera
	// cycles at a time and the chain's clock takes them back later (credito). A game with nothing to do (it's waiting for something: those cycles
	// went by in no time) would only lose them: then the EE waits here for the next tramo, which the copy thread writes sooner than the EE walks it.
	constexpr u64 kOciosa = 4800, kGiro = 128000; // host ticks: 3 us, 80 us
	enum : u32
	{
		TARDE_YA, // written meanwhile
		TARDE_LUEGO, // the next step is scheduled
		TARDE_ANDA,
		TARDE_CORTA, // 721: and the whole chain: the game had time to change what's not copied yet
	};
	u32 Espera(const Vida& v)
	{
		const u32 tope = g_espera.load(std::memory_order_relaxed);
		if (!tope)
			return TARDE_ANDA;
		const u64 ahora = __builtin_ia32_rdtsc();
		if (!s.ociosa && s.t_espera && ahora - s.t_espera < kOciosa)
		{
			s.ociosa = true;
			c.u_ociosas++;
		}
		bool quieta = false;
		if (s.b->e.tope) // 721 in the app
		{
			if (const u32 va = v.va.load(std::memory_order_relaxed); va != s.va)
			{
				s.va = va;
				s.quieta = 0;
			}
			if (s.k != s.parada_k)
			{
				s.parada_k = s.k;
				s.parada = 0;
			}
			quieta = s.quieta >= kQuieta || s.parada >= kParada;
			c.u_quietas += quieta;
		}
		if (!s.ociosa && !quieta && s.esperado < tope)
		{
			s.esperado += kEspera;
			s.quieta += kEspera;
			s.parada += kEspera;
			s.credito += kEspera;
			s.t_espera = ahora;
			c.u_esperas++;
			CPU_INT(DMAC_VIF1, kEspera);
			return TARDE_LUEGO;
		}
		c.u_giros++;
		u64 t = ahora;
		bool ya = false;
		do
		{
			__builtin_ia32_pause();
			ya = v.pub.load(std::memory_order_acquire) > s.k || v.hecho.load(std::memory_order_acquire);
			t = __builtin_ia32_rdtsc();
		} while (!ya && t - ahora < kGiro);
		c.u_giro_ticks += t - ahora;
		return ya ? TARDE_YA : quieta ? TARDE_CORTA : TARDE_ANDA;
	}

	// 411 in the app: a tramo that has to wait for PATH3 (a texture going up). It was walked whole, tag by tag, up to the one that waits
	// (GTA San Andreas: 57 % of its tags, Bully: 34 %). Now it waits at its start, and goes whole when PATH3's packet ends: Gif.cpp gives the
	// VIF1 its turn there, as with VGW. Not over kEsperaGif looks (they come only if PATH3 takes that long, or never ends).
	constexpr u32 kEsperaGif = 8;
	constexpr s32 kEsperaGifCiclos = 4096;
	bool EsperaGif(u32 por)
	{
		if (!g_gif.load(std::memory_order_relaxed) || (por != GIF_P3_FLUSHA && por != GIF_P3_ESPERA && por != GIF_P3_DIRECT) ||
			gifRegs.stat.APATH != 3 || !gifch.chcr.STR || s.esp_gif >= kEsperaGif)
			return false;
		s.esp_gif++;
		c.u_esp_gif++;
		g_espera_gif = true;
		CPU_INT(DMAC_VIF1, kEsperaGifCiclos);
		return true;
	}

	bool Usa(u32 etiqueta)
	{
		g_espera_gif = false;
		if (s.debe)
		{
			Paga();
			return true;
		}
		if (Vetada()) // the VU1's thread, on a step of this chain
		{
			Corta(true);
			return false;
		}
		c.u_etiquetas++;
		AvisaCopia(etiqueta);
		if (etiqueta < s.hasta) // inside a tramo that couldn't be taken
			return Anda(s.por);
		Lista& b = *s.b;
		bool hecho = b.vida.hecho.load(std::memory_order_acquire) != 0;
		u32 pub = b.vida.pub.load(std::memory_order_acquire);
		while (s.k < pub && b.l.tramos[s.k].etiq0 < etiqueta) // the EE walked past its start
			s.k++;
		// 366: at a tramo's start (or the chain's) and nothing written from here on.
		if (s.k >= pub && !hecho && (s.k ? b.l.tramos[s.k - 1].etiq0 + b.l.tramos[s.k - 1].etiquetas == etiqueta : etiqueta == 0))
		{
			const u32 que = Espera(b.vida);
			if (que == TARDE_LUEGO)
			{
				c.u_etiquetas--; // it comes back
				return true;
			}
			if (que == TARDE_CORTA)
			{
				Corta(true);
				return Anda(AND_TARDE);
			}
			if (que == TARDE_YA)
			{
				hecho = b.vida.hecho.load(std::memory_order_acquire) != 0;
				pub = b.vida.pub.load(std::memory_order_acquire);
			}
		}
		// Inside a tramo whose start it walked before the tramo was written.
		const bool dentro = s.k && etiqueta < b.l.tramos[s.k - 1].etiq0 + b.l.tramos[s.k - 1].etiquetas;
		if (s.k >= pub)
			return Anda(hecho && !dentro ? AND_FUERA : AND_TARDE);
		const Tramo& t = b.l.tramos[s.k];
		if (t.etiq0 != etiqueta)
			return Anda(dentro ? AND_TARDE : AND_FUERA);
		const u64 t0 = __builtin_ia32_rdtsc();
		bool p3_libre = false;
		const bool vif = VifLibre();
		const bool gif = vif && GifLibre(p3_libre) && (!(t.banderas & PIDE_P3_LIBRE) || p3_libre);
		const u32 por_gif = vif && !gif ? PorQueGif(t) : static_cast<u32>(GIF_TOPE);
		if (!vif || por_gif != GIF_TOPE)
		{
			if (vif && EsperaGif(por_gif))
			{
				c.u_etiquetas--; // it comes back
				return true;
			}
			s.esp_gif = 0;
			if (vif)
				c.u_gif[por_gif] += t.etiquetas;
			s.hasta = etiqueta + t.etiquetas;
			s.por = vif ? AND_GIF : AND_VIF;
			s.k++;
			return Anda(s.por);
		}
		Reg r;
		Lee(r);
		if (!RegIgual(t.ini, r) || !t.etiquetas || t.paso0 + t.npasos > b.l.max_pasos || t.guion0 + t.nguion > b.l.max_guion)
		{
			// The chain isn't the one that was copied (the game changed it on the way), or a fault here.
			DiferenciaReg(t, t.ini, r, "antes");
			c.u_etiquetas--; // it goes the usual way until its end, counted no more
			Corta(true);
			return false;
		}
		// Its last tag, read again: a game that makes a chain longer while it runs writes there (END or REFE to another). Then from here on the
		// chain is the memory's, not the copy's.
		bool spr = false;
		const u32* const ultima = ForjaCadMap(t.fin.tag_dir, 16, spr);
		if (!ultima || ultima[0] != t.fin.tag0 || ultima[1] != t.fin.tag1)
		{
			c.u_cambiadas++;
			c.u_etiquetas--;
			Corta(true);
			return false;
		}
		const u32 k = static_cast<u32>(s.b - s_buf);
		b.vida.Manda();
		// The VU1's order first, then the GS's command (its programs' notices): the EE waits for the VU1's thread at neither, and the GS's thread
		// never waits for a program that wasn't sent.
		if (t.npasos)
			vu1Thread.ForjaTramo(k, t.paso0, t.npasos, t.est_cycle, t.est_mask, VU0.VI[REG_FBRST].UL);
		if (gif) [[likely]]
		{
			if (t.nguion)
				MTGS::ForjaTramo(k, t.guion0, t.nguion, t.direct_qw + t.programas);
			Pon(b, t);
			PonGif(b, t, p3_libre);
		}
		else
		{
			// 408: only programs. Their packets wait for PATH3's, or cut in on it, as Gif_Unit::TransferGSPacketData leaves each one of them.
			Pon(b, t);
			if (t.programas)
			{
				g_orbis_gif_fake.count[GIF_PATH_1] += t.programas;
				gifUnit.Execute(false, true);
			}
			c.u_p3 += t.etiquetas;
			c.u_p3_tramos++;
		}
		if (t.programas)
			VU0.VI[REG_VPU_STAT].UL &= ~0xFF00;
		vu1Thread.Get_MTVUChanges();

		// The clock: the programs' cycle skip (ExecuteVU's), at most kTope cycles at once (the rest before the next step: Paga), and the VIF1's.
		u32 salto = Salto(t.programas, Media(), VU_Thread::ForjaSalto16());
		if (s.credito) [[unlikely]] // 366: the game had some of them already
		{
			const u32 menos = std::min(s.credito, salto);
			salto -= menos;
			s.credito -= menos;
		}
		const u32 ya = std::min(salto, kTope);
		s.debe = salto - ya;
		Reloj(ya);
		s.k++;
		s.esp_gif = 0;
		g_etiquetas += t.etiquetas;
		c.u_etiquetas += t.etiquetas - 1;
		c.u_sin_ee += t.etiquetas;
		c.u_programas += t.programas;
		c.u_tramos++;
		c.u_ticks += __builtin_ia32_rdtsc() - t0;
		u32 base = std::max(static_cast<u32>(s_K.load(std::memory_order_relaxed) * static_cast<float>(t.qw + t.etiquetas)), 4u);
		if (s.credito) [[unlikely]]
		{
			const u32 menos = std::min(s.credito, base - 4);
			base -= menos;
			s.credito -= menos;
		}
		CPU_INT(DMAC_VIF1, static_cast<s32>(base));
		return true;
	}
} // namespace

bool Etiqueta(u32 etiqueta)
{
	if (s.que == 2)
		return Usa(etiqueta);
	Atras(etiqueta);
	if (etiqueta == s.fotos)
	{
		Fotografia(etiqueta);
		s.fotos++;
	}
	else if (etiqueta > s.fotos) // a tag read somewhere else: this chain isn't followed any more
	{
		Corta();
		return false;
	}
	ComparaHasta(etiqueta);
	return false;
}

bool Debe()
{
	if (!s.debe)
		return false;
	Paga();
	return true;
}

void Fin(u32 etiquetas)
{
	if (s.que == 2)
	{
		s.b->vida.ee.store(~0u, std::memory_order_relaxed); // 721
		g_forja_sinee_viva = false;
		c.usadas++;
		Suelta();
		return;
	}
	if (etiquetas != s.fotos)
	{
		Corta();
		return;
	}
	Fotografia(etiquetas);
	s.fotos++;
	Atras(etiquetas);
	// The copy is done long before a chain's end; if it isn't, up to 10 ms.
	Vida& v = s.b->vida;
	if (!v.hecho.load(std::memory_order_acquire))
	{
		c.copia_tarde++;
		const u64 t0 = __builtin_ia32_rdtsc();
		while (!v.hecho.load(std::memory_order_acquire) && __builtin_ia32_rdtsc() - t0 < 16000000ull)
			__builtin_ia32_pause();
	}
	v.ee.store(~0u, std::memory_order_relaxed); // 721
	ComparaHasta(etiquetas);
	// See DatosGS. Too much: over 1/16 of the chain's DIRECT data (and 64 quadwords), or half of it in a small one.
	if (!s.rota && s.gs_qw > 16 && (s.gs_qw > std::max(64u, s.direct_qw / 16) || s.gs_qw * 2 > s.direct_qw))
		Diferencia(DIF_GS_DATOS, s.b->l.tramos[s.k ? s.k - 1 : 0], s.gs_qw, s.direct_qw, 0, 0);
	g_forja_sinee_viva = false;
	c.comprobadas++;
	c.etiquetas += etiquetas;
	if (!s.rota)
	{
		if (s.iguales) // a chain with nothing compared says nothing
			s_buenas.fetch_add(1, std::memory_order_relaxed);
		s.sim += static_cast<u64>(etiquetas - s.sim_etiqueta) * kTicksEtiqueta;
		c.sim_sin_ee += s.sim_sin_ee;
		c.sim_ticks += s.sim;
		c.sim_normal += etiquetas * kTicksEtiqueta;
		c.sim_n++;
		if (s.k_x > 0)
		{
			s_kx = s_kx * 0.875 + s.k_x;
			s_kr = s_kr * 0.875 + s.k_r;
			s_K.store(static_cast<float>(std::clamp(s_kr / s_kx, 0.0, 2.0)), std::memory_order_relaxed);
		}
		if (s.real > 0 && s.comparadas * 2 >= etiquetas)
		{
			const double e = 100.0 * (s.calculado - s.real) / s.real;
			c.error += s.calculado - s.real;
			c.real += s.real;
			c.error_n++;
			if (std::abs(e) > std::abs(c.error_peor))
				c.error_peor = e;
		}
	}
	Suelta();
}

void Corta(bool paga)
{
	g_forja_sinee_viva = false;
	g_espera_gif = false;
	s.b->vida.ee.store(~0u, std::memory_order_relaxed); // 721
	c.cortadas++;
	if (paga)
		Reloj(std::min(s.debe, kTope));
	s.debe = 0;
	if (s.b->vida.mandado && !s.b->vida.soltado)
		Suelta();
}

void Toca()
{
	Corta(true);
	if (!s_toques || c.cadenas - s_toques_desde > kToquesCadenas)
	{
		s_toques = 0;
		s_toques_desde = c.cadenas;
	}
	if (++s_toques < kToques || s_vetada.exchange(true, std::memory_order_relaxed))
		return;
	printf("[sinee] este juego toca el VIF1 con su lista en marcha (%u veces en %u listas): apagada en este juego hasta el proximo arranque\n", s_toques,
		static_cast<u32>(c.cadenas - s_toques_desde + 1));
	fflush(stdout);
}

void ReinicioVU()
{
	g_espera_gif = false;
	g_forja_sinee_viva = false;
	if (!s_buf)
		return;
	const bool gs = MTGS::IsOpen();
	for (u32 k = 0; k < kListas; k++)
	{
		Vida& v = s_buf[k].vida;
		if (!v.mandado || v.Libre())
			continue;
		v.soltado = true;
		v.suelta_vu.store(v.seq, std::memory_order_release);
		if (gs)
			MTGS::ForjaSuelta(k, v.seq); // twice does nothing more
		else
			v.suelta_gs.store(v.seq, std::memory_order_release);
	}
}

void ReinicioGS()
{
	if (!s_buf)
		return;
	for (u32 k = 0; k < kListas; k++)
	{
		const Vida& v = s_buf[k].vida;
		if (v.mandado && v.soltado && !v.Libre()) // the chain running sends its own
			MTGS::ForjaSuelta(k, v.seq);
	}
}

void CierraGS()
{
	if (!s_buf)
		return;
	for (u32 k = 0; k < kListas; k++)
		s_buf[k].vida.suelta_gs.store(s_buf[k].vida.seq, std::memory_order_release);
}

void FinGS(u32 k, u32 seq)
{
	s_buf[k].vida.suelta_gs.store(seq, std::memory_order_release);
}

void FinVU(u32 k, u32 seq, u32 t_ee)
{
	if (k != kSinBufer)
		s_buf[k].vida.suelta_vu.store(seq, std::memory_order_release);
	const s32 d = static_cast<s32>(static_cast<u32>(__builtin_ia32_rdtsc() >> 8) - t_ee);
	const u32 u = d > 0 ? static_cast<u32>(d) : 0;
	s_cvu.suma.store(s_cvu.suma.load(std::memory_order_relaxed) + u, std::memory_order_relaxed);
	s_cvu.n.store(s_cvu.n.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
	if (u > s_cvu.peor.load(std::memory_order_relaxed))
		s_cvu.peor.store(u, std::memory_order_relaxed);
}

// ---------------------------------------------------------------------------------------------------------------------------------
// The log (ps4/vm/main.cpp's heartbeat; the counts are read as they are: other threads write them)
// ---------------------------------------------------------------------------------------------------------------------------------
bool Linea(u32 n, char* out, size_t size, double seg)
{
	static Cuentas p; // the last ones told
	static CuentaCopia pc;
	static u64 s_vu_suma = 0, s_vu_n = 0;
	static Cuentas d;
	static CuentaCopia dc;
	if (n == 0)
	{
		const Cuentas a = c;
		const CuentaCopia ac = s_cc;
		d = a;
		dc = ac;
		const auto resta = [](u64& x, u64 y) { x -= y; };
		resta(d.cadenas, p.cadenas);
		for (u32 i = 0; i < NO_MOTIVOS; i++)
			resta(d.no[i], p.no[i]);
		resta(d.comprobadas, p.comprobadas);
		resta(d.cortadas, p.cortadas);
		resta(d.etiquetas, p.etiquetas);
		resta(d.iguales, p.iguales);
		for (u32 i = 0; i < 4; i++)
			resta(d.sin_comparar[i], p.sin_comparar[i]);
		resta(d.copia_tarde, p.copia_tarde);
		resta(d.tarde, p.tarde);
		resta(d.gif, p.gif);
		for (u32 k = 0; k < GIF_TOPE; k++)
			resta(d.u_gif[k], p.u_gif[k]);
		resta(d.u_p3, p.u_p3);
		resta(d.u_p3_tramos, p.u_p3_tramos);
		resta(d.u_esp_gif, p.u_esp_gif);
		resta(d.sim_sin_ee, p.sim_sin_ee);
		resta(d.sim_ticks, p.sim_ticks);
		resta(d.sim_normal, p.sim_normal);
		resta(d.sim_n, p.sim_n);
		resta(d.error_n, p.error_n);
		resta(d.t_comp, p.t_comp);
		resta(d.usadas, p.usadas);
		resta(d.u_etiquetas, p.u_etiquetas);
		resta(d.u_sin_ee, p.u_sin_ee);
		resta(d.u_tramos, p.u_tramos);
		resta(d.u_programas, p.u_programas);
		for (u32 i = 0; i < AND_TOPE; i++)
			resta(d.u_andadas[i], p.u_andadas[i]);
		resta(d.u_avisos, p.u_avisos);
		resta(d.u_ticks, p.u_ticks);
		d.error -= p.error;
		d.real -= p.real;
		resta(d.gsd_cadenas, p.gsd_cadenas);
		resta(d.gsd_qw, p.gsd_qw);
		resta(d.u_pagos, p.u_pagos);
		resta(d.u_esperas, p.u_esperas);
		resta(d.u_ociosas, p.u_ociosas);
		resta(d.u_quietas, p.u_quietas);
		resta(d.perdones, p.perdones);
		resta(d.u_giros, p.u_giros);
		resta(d.u_giro_ticks, p.u_giro_ticks);
		resta(d.u_cambiadas, p.u_cambiadas);
		resta(dc.n, pc.n);
		resta(dc.tardias, pc.tardias);
		resta(dc.ticks, pc.ticks);
		resta(dc.palabras, pc.palabras);
		resta(dc.pasos, pc.pasos);
		resta(dc.tramos, pc.tramos);
		resta(dc.etiquetas, pc.etiquetas);
		resta(dc.en_tramos, pc.en_tramos);
		for (u32 i = 0; i < 8; i++)
			resta(dc.falla[i], pc.falla[i]);
		for (u32 i = 0; i < RARA_TOPE; i++)
			resta(dc.raras[i], pc.raras[i]);
		p = a;
		pc = ac;
		c.error_peor = 0;
	}
	if (!d.cadenas || seg <= 0)
		return false;
	const auto u = [](u64 v) { return static_cast<unsigned long long>(v); };
	const auto por = [](double a, double b) { return b > 0 ? a / b : 0.0; };
	// Lines 1 and 2 only with chains checked; line 3 with chains used.
	if (n >= 1 && !d.comprobadas)
		n += 2;
	if (n >= 3 && !d.usadas)
		return false;
	switch (n)
	{
		case 0:
		{
			const u64 suma = s_cvu.suma.load(std::memory_order_relaxed), nv = s_cvu.n.load(std::memory_order_relaxed);
			const double ms = 256.0 / 1600000.0, vu_ms = por((suma - s_vu_suma) * ms, nv - s_vu_n), vu_peor = s_cvu.peor.load(std::memory_order_relaxed) * ms;
			static u64 s_empezados = 0;
			const u64 empezados = s_rep ? s_rep->empezados : 0;
			const u32 mayor = s_rep ? s_rep->mayor.load(std::memory_order_relaxed) : 0, media = s_rep ? s_rep->media.load(std::memory_order_relaxed) : 0;
			const double por_bufer = por(d.usadas + d.comprobadas, empezados - s_empezados);
			s_empezados = empezados;
			s_vu_suma = suma;
			s_vu_n = nv;
			s_cvu.peor.store(0, std::memory_order_relaxed);
			std::snprintf(out, size,
				"[sinee] modo=%d%s cadenas=%.1f/s sin_EE=%.1f/s comprobadas=%.1f/s cortadas=%llu | no: vu1=%llu forma=%llu dmac=%llu a_medias=%llu otra_via=%llu "
				"arreglo=%llu bits_dt=%llu hilo=%llu bufer=%llu tras_corte=%llu veto=%llu las_de_siempre=%llu chicas=%llu | copia+listas ms=%.2f MB=%.2f "
				"etiquetas=%.0f pasos=%.0f tramos=%.0f fallas=%llu/%llu/%llu (sitio/etiquetas/fuera) | VU1 termina +%.2f ms despues del EE (peor %.2f) | "
				"FBRST=%x bit_T=%d | seguidas (579)=%d: %.1f por bufer, la mayor %.1f%% de uno, la media %.2f%%\n",
				g_modo.load(std::memory_order_relaxed),
				Vetada() ? (s_toques >= kToques									? " APAGADA(el juego toca su lista)" :
							   s_con_signal.load(std::memory_order_relaxed) >= kConSignal ? " APAGADA(la lista llama al juego)" :
																							" APAGADA(diferencia)") : g_modo.load(std::memory_order_relaxed) == 1 ? "" : Armada() ? " en_marcha" : " comprobando_primero",
				d.cadenas / seg, d.usadas / seg, d.comprobadas / seg, u(d.cortadas), u(d.no[NO_VU1]), u(d.no[NO_FORMA]),
				u(d.no[NO_DMAC]), u(d.no[NO_A_MEDIAS]), u(d.no[NO_OTRA_VIA]), u(d.no[NO_ARREGLO]), u(d.no[NO_BITS_DT]), u(d.no[NO_HILO]),
				u(d.no[NO_BUFER]), u(d.no[NO_CORTADA]), u(d.no[NO_VETO]), u(d.no[NO_LADO_A]), u(d.no[NO_CHICA]), por(dc.ticks / 1600000.0, dc.n),
				por(dc.palabras * 4.0 / 1048576.0, dc.n), por(dc.etiquetas, dc.n), por(dc.pasos, dc.n), por(dc.tramos, dc.n), u(dc.falla[4]),
				u(dc.falla[5]), u(dc.falla[6]), vu_ms, vu_peor, VU0.VI[REG_FBRST].UL, g_forja_vu1_bit_t.load(std::memory_order_relaxed) ? 1 : 0,
				g_seguidas.load(std::memory_order_relaxed), por_bufer, mayor * 100.0 / Reparto::kLleno, media * 100.0 / Reparto::kLleno);
			return true;
		}
		case 1:
			std::snprintf(out, size,
				"[sinee] etiquetas en tramos=%.2f%% | fuera: bit_i=%llu MARK=%llu MSKPATH3=%llu desconocido=%llu SIGNAL=%llu descarga=%llu torcido=%llu "
				"p2_abierto=%llu llena=%llu | tramos iguales=%llu DIFERENCIAS=%llu (registros=%llu vu1=%llu vu1_datos=%llu gs=%llu gs_datos=%llu "
				"lista=%llu, en total) datos_gs_cambiados=%llu cadenas %llu cuadwords (tolerados) sin_comparar=%llu/%llu/%llu/%llu (vuelta/gif/path3/otro) "
				"comparar_ms=%.2f\n",
				100.0 * por(dc.en_tramos, dc.etiquetas), u(dc.raras[RARA_BIT_I]), u(dc.raras[RARA_MARK]), u(dc.raras[RARA_MSKPATH3]),
				u(dc.raras[RARA_DESCONOCIDO]), u(dc.raras[RARA_SIGNAL]), u(dc.raras[RARA_DESCARGA]), u(dc.raras[RARA_TORCIDO]),
				u(dc.raras[RARA_P2_ABIERTO]), u(dc.raras[RARA_LLENA]), u(d.iguales),
				u(d.dif[0] + d.dif[1] + d.dif[2] + d.dif[3] + d.dif[4] + d.dif[5]), u(d.dif[DIF_REG]), u(d.dif[DIF_VU]), u(d.dif[DIF_VU_DATOS]),
				u(d.dif[DIF_GS]), u(d.dif[DIF_GS_DATOS]), u(d.dif[DIF_ORDEN]), u(d.gsd_cadenas), u(d.gsd_qw), u(d.sin_comparar[0]), u(d.sin_comparar[1]),
				u(d.sin_comparar[2]), u(d.sin_comparar[3]), por(d.t_comp / 1600000.0, d.comprobadas));
			return true;
		case 2:
		{
			std::snprintf(out, size,
				"[sinee] reloj: medio=%+.2f%% peor_cadena=%+.2f%% ciclos_reales=%.0f K=%.2f | el EE llega antes que la lista: %.2f%% de las etiquetas, "
				"gif_ocupado=%.2f%%, copia sin terminar al fin=%llu | simulado (0,9 us por etiqueta): sin_EE=%.1f%% EE por cadena %.2f ms en vez de %.2f "
				"(ahorro %.2f)\n",
				100.0 * por(d.error, d.real), d.error_peor, por(d.real, d.error_n), s_K.load(std::memory_order_relaxed), 100.0 * por(d.tarde, d.etiquetas),
				100.0 * por(d.gif, d.etiquetas), u(d.copia_tarde), 100.0 * por(d.sim_sin_ee, por(d.sim_normal, kTicksEtiqueta)),
				por(d.sim_ticks / 1600000.0, d.sim_n), por(d.sim_normal / 1600000.0, d.sim_n),
				por((static_cast<double>(d.sim_normal) - static_cast<double>(d.sim_ticks)) / 1600000.0, d.sim_n));
			return true;
		}
		case 3:
			std::snprintf(out, size,
				"[sinee] en uso: etiquetas=%.0f por cadena, sin el EE=%.1f%% en %.0f tramos | andadas: lista_tarde=%.2f%% fuera=%.2f%% gif=%.2f%% "
				"vif=%.2f%% | avisos=%.1f/s cambiadas_por_el_juego=%llu reloj_en_partes=%.1f por cadena K=%.2f | us por tramo=%.2f; ahorro estimado del EE (0,9 us por etiqueta)=%.2f ms por cadena, %.1f ms por segundo | esperas (366): el juego sigue=%.1f veces "
				"por cadena, ocioso en %.1f%% de las cadenas, giros=%.1f por cadena %.2f ms\n",
				por(d.u_etiquetas, d.usadas), 100.0 * por(d.u_sin_ee, d.u_etiquetas), por(d.u_tramos, d.usadas),
				100.0 * por(d.u_andadas[AND_TARDE], d.u_etiquetas), 100.0 * por(d.u_andadas[AND_FUERA], d.u_etiquetas),
				100.0 * por(d.u_andadas[AND_GIF], d.u_etiquetas), 100.0 * por(d.u_andadas[AND_VIF], d.u_etiquetas), d.u_avisos / seg,
				u(d.u_cambiadas), por(d.u_pagos, d.usadas), s_K.load(std::memory_order_relaxed),
				por(d.u_ticks / 1600.0, d.u_tramos), por((d.u_sin_ee * static_cast<double>(kTicksEtiqueta) - d.u_ticks) / 1600000.0, d.usadas),
				(d.u_sin_ee * static_cast<double>(kTicksEtiqueta) - d.u_ticks) / 1600000.0 / seg, por(d.u_esperas, d.usadas),
				100.0 * por(d.u_ociosas, d.usadas), por(d.u_giros, d.usadas), por(d.u_giro_ticks / 1600000.0, d.usadas));
			return true;
		case 4: // 408 in the app
			std::snprintf(out, size,
				"[sinee] tope (721): %s; la copia quieta y el EE sigue solo=%llu, copias tardias=%llu, cambiadas antes de copiarlas=%llu | GIF (408): con PATH3 mandando, sin el EE=%.1f%% de las etiquetas en %.0f tramos por cadena | andadas: parado=%.1f%% PATH2=%.1f%% PATH1=%.1f%% "
				"FLUSHA=%.1f%% FLUSH=%.1f%% DIRECT=%.1f%% cortable=%.1f%% apagado=%.1f%% PATH3_quieto=%.1f%% | esperas a PATH3 (411)=%.1f por cadena\n",
				g_tope_auto.load(std::memory_order_relaxed) ? "si" : "no", u(d.u_quietas), u(dc.tardias), u(d.perdones),
				100.0 * por(d.u_p3, d.u_etiquetas), por(d.u_p3_tramos, d.usadas), 100.0 * por(d.u_gif[GIF_PARADO], d.u_etiquetas),
				100.0 * por(d.u_gif[GIF_P2], d.u_etiquetas), 100.0 * por(d.u_gif[GIF_P1], d.u_etiquetas), 100.0 * por(d.u_gif[GIF_P3_FLUSHA], d.u_etiquetas),
				100.0 * por(d.u_gif[GIF_P3_ESPERA], d.u_etiquetas), 100.0 * por(d.u_gif[GIF_P3_DIRECT], d.u_etiquetas),
				100.0 * por(d.u_gif[GIF_P3_CORTE], d.u_etiquetas), 100.0 * por(d.u_gif[GIF_P3_SOLO], d.u_etiquetas),
				100.0 * por(d.u_gif[GIF_P3_QUIETO], d.u_etiquetas), por(d.u_esp_gif, d.usadas));
			return true;
		default: return false;
	}
}
} // namespace ForjaSinEE
#endif
