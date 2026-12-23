// SPDX-FileCopyrightText: 2026 Forja SX2
// SPDX-License-Identifier: GPL-3.0+

// "Cadena sin el EE" (pcsx2/ForjaCadenaTramos.h): the four threads' protocol, for ThreadSanitizer. The copy thread writes a buffer's lists while
// the EE takes the tramos already published and sends them to the VU1's and the GS's threads, which read the steps, the script and the copy; a
// buffer is taken again when both said they were through with it. Each word of data carries its chain and its place: a thread that reads a
// buffer already taken for another chain, or not yet written, sees it. Chains are cut at random, releases repeated (ReinicioGS), and a state
// loaded in the middle of a chain: cut, both threads waited for, and then the VU1's ring back to its start (SaveState.cpp's PreLoadPrep, and
// VU_Thread::Reset). With -DCARGA_MAL_ORDENADA it's cut after the waits, as before: this has to catch it.
// g++ -std=c++17 -O1 -g -fsanitize=thread -DFORJA_TRAMOS_SIN_FLUJO -I ../../pcsx2 protocolo.cpp -o protocolo -lpthread

#include "ForjaCadenaTramos.h"

#include <cstdio>
#include <cstdlib>
#include <memory>
#include <random>
#include <thread>
#include <vector>

using namespace ForjaTramos;

constexpr u32 kBufs = 4, kMem = 1u << 18; // words a buffer's "game memory"
static std::atomic<u32> g_mal{0};
static void Mal(const char* q, u32 a, u32 b)
{
	if (g_mal.fetch_add(1) < 10)
		printf("MAL: %s %x %x\n", q, a, b);
}

struct Cola // one writer, one reader
{
	static constexpr u32 N = 1u << 12;
	std::vector<u32> v = std::vector<u32>(N);
	alignas(64) std::atomic<u32> w{0};
	alignas(64) std::atomic<u32> r{0};
	alignas(64) u32 leido = 0; // the reader's own place (m_read_pos): the writer touches it only with the reader asleep
	alignas(64) std::atomic<u32> avisos{0}; // the semaphore: work sent
	std::atomic<u32> dormido{0}; // and the notice up to which the reader went through everything before it slept
	void Espera() // WaitVU, WaitGS
	{
		while (dormido.load(std::memory_order_acquire) != avisos.load(std::memory_order_relaxed))
			std::this_thread::yield();
	}
	void Reinicia() // VU_Thread::Reset
	{
		leido = 0;
		r.store(0, std::memory_order_relaxed);
		w.store(0, std::memory_order_relaxed);
	}
	void Pon(std::initializer_list<u32> l)
	{
		const u32 p = w.load(std::memory_order_relaxed);
		while (p + l.size() - r.load(std::memory_order_acquire) > N)
			std::this_thread::yield();
		u32 i = p;
		for (const u32 x : l)
			v[i++ % N] = x;
		w.store(i, std::memory_order_release);
		avisos.fetch_add(1, std::memory_order_acq_rel);
	}
};
enum : u32 { ORDEN_TRAMO = 1, ORDEN_ANDADO, ORDEN_SUELTA, ORDEN_EMPIEZA, ORDEN_FIN };

struct Buf
{
	Vida vida;
	Listas l;
	Encargo e;
	Armador armador;
	std::vector<u32> mem = std::vector<u32>(kMem + 8), copia = std::vector<u32>(kMem * 2);
	std::vector<Paso> pasos = std::vector<Paso>(65536);
	std::vector<EntradaGS> guion = std::vector<EntradaGS>(16384);
	std::vector<Tramo> tramos = std::vector<Tramo>(4096);
	std::vector<u32> aparte = std::vector<u32>(65536);
	std::vector<Aviso> avisos = std::vector<Aviso>(1024);
	std::vector<Trx> trx = std::vector<Trx>(1024);
	Buf()
	{
		l.pasos = pasos.data(), l.max_pasos = pasos.size();
		l.guion = guion.data(), l.max_guion = guion.size();
		l.tramos = tramos.data(), l.max_tramos = tramos.size();
		l.aparte = aparte.data(), l.max_aparte = aparte.size();
		l.avisos = avisos.data(), l.max_avisos = avisos.size();
		l.trx = trx.data(), l.max_trx = trx.size();
	}
};
static std::unique_ptr<Buf> g_b[kBufs];
static Cola g_vu, g_gs, g_copia;

static void HiloCopia()
{
	Cola& q = g_copia;
	for (u32 r = 0;;)
	{
		if (r == q.w.load(std::memory_order_acquire))
		{
			std::this_thread::yield();
			continue;
		}
		const u32 k = q.v[r % Cola::N];
		q.r.store(++r, std::memory_order_release);
		if (k == ~0u)
			return;
		Buf& b = *g_b[k];
		b.armador.Empieza(b.l, b.e, &b.vida.pub);
		u32 w = 0, t = 0;
		const auto mapa = [&](u32 addr, u32 bytes, bool&) -> const u32* {
			return addr / 4 + bytes / 4 <= kMem ? b.mem.data() + addr / 4 : nullptr;
		};
		const u32 st = CopiaYArma(b.e, b.armador, b.copia.data(), static_cast<u32>(b.copia.size()), 65536, mapa, w, t);
		if (st != 1)
			Mal("copia", st, t);
		b.vida.hecho.store(1, std::memory_order_release);
	}
}

// The VU1's thread (que 0) and the GS's (1).
static void Lector(u32 que)
{
	Cola& q = que ? g_gs : g_vu;
	u32 seq = 0, sigue = 0;
	u64 datos = 0;
	std::minstd_rand azar(que + 1);
	u32 visto = 0;
	for (;;)
	{
		if (q.leido == q.w.load(std::memory_order_acquire))
		{
			q.dormido.store(visto, std::memory_order_release);
			while (q.avisos.load(std::memory_order_acquire) == visto)
				std::this_thread::yield();
			visto = q.avisos.load(std::memory_order_acquire);
			continue;
		}
		u32 r = q.leido;
		const auto lee = [&] { return q.v[r++ % Cola::N]; };
		const u32 orden = lee();
		const auto dato = [&](const u32* p, u32 n) {
			for (u32 i = 0; i < n; i++, sigue++)
			{
				if (p[i] != ((seq << 16) | (sigue & 0xffff)))
				{
					Mal(que ? "dato del GS" : "dato del VU1", p[i], (seq << 16) | (sigue & 0xffff));
					sigue = (p[i] & 0xffff);
				}
			}
			datos += n;
		};
		if (orden == ORDEN_FIN)
		{
			printf("%s: %llu palabras\n", que ? "GS" : "VU1", static_cast<unsigned long long>(datos));
			return;
		}
		if (orden == ORDEN_EMPIEZA)
			seq = lee() & 0xffff, sigue = 0;
		else if (orden == ORDEN_ANDADO)
			sigue += lee();
		else if (orden == ORDEN_SUELTA)
		{
			const u32 k = lee(), s = lee();
			(que ? g_b[k]->vida.suelta_gs : g_b[k]->vida.suelta_vu).store(s, std::memory_order_release);
		}
		else
		{
			const u32 k = lee(), p0 = lee(), n = lee();
			const Buf& b = *g_b[k];
			if ((azar() & 15) == 0)
				std::this_thread::yield();
			for (u32 i = 0; i < n; i++)
			{
				if (que)
				{
					const EntradaGS e = b.l.guion[p0 + i];
					if (e.a & GS_DIRECT)
						dato(b.copia.data() + (e.a & ~GS_DIRECT) + 4, e.b * 4 - 4); // past the GIF tag
				}
				else if ((b.l.pasos[p0 + i].a & 7) == PASO_UNPACK)
				{
					const PasoUnpack u = LeeUnpack(b.l.pasos[p0 + i]);
					dato((u.ref & REF_APARTE) ? b.l.aparte + (u.ref & ~REF_APARTE) : b.copia.data() + u.ref, u.words);
				}
			}
		}
		q.leido = r;
		q.r.store(r, std::memory_order_release);
	}
}

int main(int argc, char** argv)
{
	const u32 cadenas = argc > 1 ? std::atoi(argv[1]) : 3000;
	std::mt19937 azar(argc > 2 ? std::atoi(argv[2]) : 1);
	for (auto& b : g_b)
		b = std::make_unique<Buf>();
	std::thread hc(HiloCopia), hv(Lector, 0), hg(Lector, 1);
	u64 tomadas = 0, sin_bufer = 0, cortadas = 0, cargas = 0, etq = 0, etq_tramo = 0, tarde = 0;
	std::vector<u32> upk, dir; // each tag's words of data
	for (u32 seq = 1; seq <= cadenas; seq++)
	{
		if ((azar() & 7) == 0) // MTGS::ResetGS: the releases sent again
			for (u32 k = 0; k < kBufs; k++)
				if (g_b[k]->vida.mandado && g_b[k]->vida.soltado)
					g_gs.Pon({ORDEN_SUELTA, k, g_b[k]->vida.seq});
		u32 k = 0;
		for (u32 vez = 0; vez < ((azar() & 7) ? 100000u : 1u); vez++) // mostly an EE slow enough for one to be free
		{
			for (k = 0; k < kBufs && !g_b[k]->vida.Libre();)
				k++;
			if (k < kBufs)
				break;
			std::this_thread::yield();
		}
		if (k == kBufs) // the usual way
		{
			sin_bufer++;
			std::this_thread::yield();
			continue;
		}
		Buf& b = *g_b[k];
		b.vida.Toma(seq);
		// The chain: CNT tags with an UNPACK (V4-32), sometimes a program, sometimes a DIRECT of an IMAGE packet.
		const u32 n = 20 + azar() % 400;
		upk.clear(), dir.clear();
		u32 p = 0, cu = 0, cd = 0;
		for (u32 i = 0; i < n; i++)
		{
			const u32 qu = 1 + azar() % 12, qd = (azar() & 3) ? 0 : 1 + azar() % 40;
			const u32 t = p;
			b.mem[p] = 0, b.mem[p + 1] = 0, b.mem[p + 2] = 0x01000404, b.mem[p + 3] = 0;
			p += 4;
			b.mem[p] = 0, b.mem[p + 1] = 0, b.mem[p + 2] = 0, b.mem[p + 3] = 0x6c000000 | (qu << 16);
			p += 4;
			for (u32 j = 0; j < qu * 4; j++)
				b.mem[p++] = ((seq & 0xffff) << 16) | (cu++ & 0xffff);
			b.mem[p] = (azar() & 1) ? 0x14000000 : 0, b.mem[p + 1] = 0, b.mem[p + 2] = 0, b.mem[p + 3] = qd ? 0x50000000 | (qd + 1) : 0;
			p += 4;
			if (qd)
			{
				b.mem[p] = 0x8000 | qd, b.mem[p + 1] = 2u << 26, b.mem[p + 2] = 0, b.mem[p + 3] = 0;
				p += 4;
				for (u32 j = 0; j < qd * 4; j++)
					b.mem[p++] = ((seq & 0xffff) << 16) | (cd++ & 0xffff);
			}
			b.mem[t] = ((p - t) / 4 - 1) | (i + 1 == n ? 7u << 28 : 1u << 28);
			upk.push_back(qu * 4), dir.push_back(qd * 4);
		}
		b.e = {};
		b.e.tte = true;
		b.e.salto16 = 16, b.e.media = 300, b.e.max_ciclos = 1500, b.e.max_qw = 256;
		g_copia.Pon({k});
		g_vu.Pon({ORDEN_EMPIEZA, seq});
		g_gs.Pon({ORDEN_EMPIEZA, seq});
		tomadas++;
		const u32 corta = (azar() & 7) == 0 ? azar() % n : ~0u; // the game writes the channel there
		const bool carga = corta != ~0u && (azar() & 1); // or a state is loaded
		const u32 lento = azar() & 3;
		u32 st = 0;
		for (u32 i = 0; i < n;)
		{
			if (i >= corta)
			{
				cortadas++;
				break;
			}
			// An EE slower than the copy (3 of 4 chains): it finds the tramos written, just written or being written.
			while (lento && st >= b.vida.pub.load(std::memory_order_acquire) && !b.vida.hecho.load(std::memory_order_acquire) && (azar() & 63))
				std::this_thread::yield();
			const u32 pub = b.vida.pub.load(std::memory_order_acquire);
			while (st < pub && b.l.tramos[st].etiq0 < i)
				st++;
			if (st < pub && b.l.tramos[st].etiq0 == i)
			{
				const Tramo& t = b.l.tramos[st++];
				b.vida.Manda();
				if (t.npasos)
					g_vu.Pon({ORDEN_TRAMO, k, t.paso0, t.npasos});
				if (t.nguion)
					g_gs.Pon({ORDEN_TRAMO, k, t.guion0, t.nguion});
				i += t.etiquetas;
				etq += t.etiquetas, etq_tramo += t.etiquetas;
				continue;
			}
			tarde++;
			etq++;
			g_vu.Pon({ORDEN_ANDADO, upk[i]});
			g_gs.Pon({ORDEN_ANDADO, dir[i]});
			i++;
		}
		const auto cierra = [&] { // ForjaSinEE::Suelta
			if (b.vida.Cierra())
			{
				g_vu.Pon({ORDEN_SUELTA, k, seq});
				g_gs.Pon({ORDEN_SUELTA, k, seq});
			}
		};
		if (carga)
		{
			cargas++;
#ifndef CARGA_MAL_ORDENADA
			cierra(); // Corta, in PreLoadPrep
#endif
			g_vu.Espera(), g_gs.Espera();
#ifdef CARGA_MAL_ORDENADA
			cierra(); // Corta, in vif1Freeze
#endif
			g_vu.Reinicia();
			for (u32 q = 0; q < kBufs; q++) // ReinicioVU
			{
				Vida& v = g_b[q]->vida;
				if (!v.mandado)
					continue;
				v.soltado = true;
				v.suelta_vu.store(v.seq, std::memory_order_release);
				g_gs.Pon({ORDEN_SUELTA, q, v.seq});
			}
		}
		cierra();
	}
	g_copia.Pon({~0u});
	g_vu.Pon({ORDEN_FIN});
	g_gs.Pon({ORDEN_FIN});
	hc.join(), hv.join(), hg.join();
	printf("cadenas %u: con bufer %llu, sin bufer %llu, cortadas %llu (%llu por una carga); etiquetas %llu, en tramos %llu, andadas %llu; fallos %u\n", cadenas,
		static_cast<unsigned long long>(tomadas), static_cast<unsigned long long>(sin_bufer), static_cast<unsigned long long>(cortadas),
		static_cast<unsigned long long>(cargas),
		static_cast<unsigned long long>(etq), static_cast<unsigned long long>(etq_tramo), static_cast<unsigned long long>(tarde), g_mal.load());
	for (u32 k = 0; k < kBufs; k++)
		if (!g_b[k]->vida.Libre())
			Mal("un bufer que nadie suelta", k, g_b[k]->vida.seq);
	return g_mal.load() ? 1 : 0;
}
