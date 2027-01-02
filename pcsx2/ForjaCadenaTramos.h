// SPDX-FileCopyrightText: 2026 Forja SX2
// SPDX-License-Identifier: GPL-3.0+

// "Cadena sin el EE" ([Forja] VifCadenaSinEE; 344 in the app): what the copy thread leaves written of a VIF1 DMA chain so the EE does not
// have to walk it: the VU1's steps, the GS's script and the "tramos" (runs of whole DMA tags) with every register at their two ends.
// No PCSX2 headers here: tools/cadena-tramos builds this same file on the PC, against another interpreter written apart.
//
// The order is the one the EE's walk (Vif_Transfer.cpp, Vif_Codes.cpp, Vif_Unpack.cpp) puts things in the VU1's ring today, which is not the
// order of the chain's text: MSCAL/MSCNT only queue their program (vif1.queued_program) and it goes out at the piece's end, at a NOP, at
// a flush, before an MPG, before the 4th UNPACK after it, at once if an UNPACK follows it in the same piece, and (not in the design's list)
// right after a DIRECT ends, because a finished DIRECT breaks the transfer and every transfer ends with vifExecQueue.

#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <emmintrin.h>

namespace ForjaTramos
{
using u8 = std::uint8_t;
using u16 = std::uint16_t;
using u32 = std::uint32_t;
using s32 = std::int32_t;
using u64 = std::uint64_t;

// The lists and the copy go out with streaming stores (another core reads them later: nothing to keep in the L2 the EE, VU1 and GS share).
// ThreadSanitizer knows nothing of them or of sfence: the PC's protocol test builds with normal stores.
static inline void Flujo16(void* dst, const void* src)
{
#if defined(FORJA_TRAMOS_SIN_FLUJO)
	std::memcpy(dst, src, 16);
#else
	_mm_stream_si128(static_cast<__m128i*>(dst), _mm_loadu_si128(static_cast<const __m128i*>(src)));
#endif
}
static inline void Valla()
{
#if !defined(FORJA_TRAMOS_SIN_FLUJO)
	_mm_sfence();
#endif
}

// ---------------------------------------------------------------------------------------------------------------------------------
// The VU1's steps (16 bytes, everything worked out)
// ---------------------------------------------------------------------------------------------------------------------------------
enum : u32
{
	PASO_ESTADO = 1, // a: tipo | CYCLE << 16; b: MASK
	PASO_UNPACK = 2, // a: tipo | addr (qw) << 3 | num << 13 | (cmd & 0x1f) << 22 | usn << 27 | (start_aligned - 1) << 28 | mode << 30
	                 // b: ref (the word after the data is the copy's next one: the unpack may read it); c: words (11) | top << 12 | itop << 22
	                 // d: its number (Numeros; 0: none) | where its data's next line may start, in words << 16
	PASO_PROGRAMA = 3, // a: tipo | sigue (MSCNT) << 3 | addr (instrucción) << 4; b: top | itop << 16
	PASO_MPG = 4, // a: tipo | addr (bytes) << 3; b: ref; c: bytes; d: 3 << 16 (as UNPACK's: there is data to ask for)
	PASO_FILA = 5, // a: tipo | columna << 3; b: ref; d: 3 << 16
};
static constexpr u32 PASO_NUMERO = 0xffff; // of d
struct alignas(16) Paso
{
	u32 a, b, c, d;
};
static_assert(sizeof(Paso) == 16);

// Where the bytes are: a word offset in the copy, or in the side area (data split between two pieces, put together).
static constexpr u32 REF_APARTE = 0x80000000u, REF_NADA = 0xffffffffu;

// UNPACK's fields out of a step.
struct PasoUnpack
{
	u32 addr, num, cmd, usn, sa, mode, ref, words, top, itop;
};
static inline PasoUnpack LeeUnpack(const Paso& p)
{
	PasoUnpack u;
	u.addr = (p.a >> 3) & 0x3ff;
	u.num = (p.a >> 13) & 0x1ff;
	u.cmd = 0x60 | ((p.a >> 22) & 0x1f);
	u.usn = (p.a >> 27) & 1;
	u.sa = ((p.a >> 28) & 3) + 1;
	u.mode = p.a >> 30;
	u.ref = p.b;
	u.words = p.c & 0x7ff;
	u.top = (p.c >> 12) & 0x3ff;
	u.itop = p.c >> 22;
	return u;
}

// 399 in the app: a number for each different UNPACK, that is its step's bits without the address (count, format, USN, alignment, mode) with
// CYCLE and MASK; always the same one from then on, so the VU1's thread has each routine in a table by number, with nothing to work out or
// compare (~47,000 a frame in Shadow of the Colossus: looking them up was ~12 % of that thread). The copy thread's only.
class Numeros
{
public:
	static constexpr u32 kTope = 8192; // numbers: 1 to kTope - 1

	// The number of the UNPACK whose step's first word is a; 0: none left, or it reaches past the VU1's memory (the usual way knows how).
	u32 De(u32 a, u32 cycle, u32 mask)
	{
		const u32 cl = cycle & 0xff, wl = (cycle >> 8) & 0xff ? (cycle >> 8) & 0xff : 256, fmt = (a >> 22) & 0x1f;
		const bool llena = cl < wl;
		u32 key = a >> 13;
		if ((fmt & 0xf) != 9) // only V3-16's routine looks at the whole alignment; the others, at its first bit (dVifUnpack's key)
			key &= ~(2u << 15);
		if (!llena && !(fmt & 0x10)) // a MASK nobody uses: games leave anything there
			mask = 0;
		const u64 estado = (cycle & 0xffffu) | (static_cast<u64>(mask) << 32);
		u32 i = ((key * 0x9e3779b1u) ^ ((cycle & 0xffffu) * 0x85ebca6bu) ^ (mask * 0xc2b2ae35u)) >> 18;
		for (;; i = (i + 1) & (kLugares - 1))
		{
			Lugar& e = m_lugar[i];
			if (!e.n)
			{
				if (m_n + 1 >= kTope)
					return 0;
				const u32 num = (key & 0xff) ? (key & 0xff) : 256;
				e.key = key;
				e.n = static_cast<u16>(++m_n);
				e.qw = static_cast<u16>(llena ? num : num + ((num + wl - 1) / wl - 1) * (cl - wl));
				e.estado = estado;
			}
			else if (e.key != key || e.estado != estado)
				continue;
			return ((a >> 3) & 0x3ff) + e.qw <= 0x400 ? e.n : 0;
		}
	}
	u32 Cuantos() const { return m_n; }

private:
	static constexpr u32 kLugares = 16384; // 14 bits of the hash
	struct alignas(16) Lugar
	{
		u32 key;
		u16 n, qw; // its number (0: empty); the quadwords it reaches
		u64 estado; // CYCLE | MASK << 32
	};
	Lugar m_lugar[kLugares] = {};
	u32 m_n = 0;
};

// ---------------------------------------------------------------------------------------------------------------------------------
// The GS's script: a run of the VU1's programs (one PATH1 packet each) or a piece of a DIRECT, read from the copy
// ---------------------------------------------------------------------------------------------------------------------------------
struct EntradaGS
{
	u32 a; // bit 31: DIRECT, its place in the copy (words, a multiple of 4); else how many programs
	u32 b; // DIRECT: its quadwords
};
static constexpr u32 GS_DIRECT = 0x80000000u;

// ---------------------------------------------------------------------------------------------------------------------------------
// The registers at a boundary between DMA tags, and a tramo
// ---------------------------------------------------------------------------------------------------------------------------------
struct alignas(64) Reg
{
	u32 tadr, madr, asr0, asr1;
	u32 cycle, mask, code;
	u16 tops, base, ofst, itops, top, itop;
	u16 chcr_tag; // CHCR 31:16
	u8 asp, done, dbf, mode;
	u8 relleno[2]; // from here on RegIgual doesn't compare
	u32 tag_dir, tag0, tag1; // the DMA tag read last before it: where it is and its first two words (a tramo's end: whether it's still that one)
	u32 relleno2;
};
static_assert(sizeof(Reg) == 64);
static inline bool RegIgual(const Reg& a, const Reg& b)
{
	return std::memcmp(&a, &b, offsetof(Reg, relleno)) == 0;
}

enum : u32
{
	PIDE_P3_LIBRE = 1, // FLUSHA or DIRECTHL: PATH3 really done, not only masked
	// 408 in the app: what else a tramo wants of the GIF, to be taken while PATH3 is sending (a texture going up).
	PIDE_P1_LIBRE = 2, // a FLUSH (or MSCALF): no program's packet still waiting, at its start
	PIDE_ESPERA_P1 = 4, // a FLUSH after one of its own programs: that one's packet has to have gone
	TIENE_DIRECT = 8,
};
struct alignas(64) Tramo
{
	Reg ini, fin;
	u32 etiq0, etiquetas, qw, programas; // etiq0: its first tag's place in the chain
	u32 paso0, npasos, guion0, nguion;
	u32 direct_qw, fila, col; // fila, col: the last STROW/STCOL (ref; REF_NADA: none)
	u32 aviso0;
	u8 naviso, banderas;
	u16 est_cycle; // CYCLE and MASK of the last UNPACK before it (the VU1's thread has them; its steps only say what changes)
	u32 est_mask;
	u32 trx; // its last BITBLTBUF/TRXPOS/TRXREG by A+D (place + 1; 0 none)
	u32 t_pub; // when it was published (rdtsc >> 8)
};
static_assert(sizeof(Tramo) == 192);

// A FINISH (0x61) or LABEL (0x62) by A+D in a DIRECT, in order.
struct Aviso
{
	u32 reg, lo, hi;
};
struct Trx
{
	u32 cuales, relleno;
	u64 v[3];
};

// Why a tag goes the usual way.
enum : u32
{
	RARA_NO = 0,
	RARA_BIT_I, // interrupt bit
	RARA_MARK,
	RARA_MSKPATH3,
	RARA_DESCONOCIDO, // a code that isn't one, or an UNPACK without data
	RARA_SIGNAL,
	RARA_DESCARGA, // TRXDIR local -> host
	RARA_TORCIDO, // a DIRECT's data not on a quadword (or in a tag's TTE words)
	RARA_P2_ABIERTO, // a program or a flush with PATH2's packet still open
	RARA_LLENA, // no room left in a list
	RARA_TOPE,
};

struct Listas
{
	Paso* pasos = nullptr;
	EntradaGS* guion = nullptr;
	Tramo* tramos = nullptr;
	u32* aparte = nullptr;
	Aviso* avisos = nullptr;
	Trx* trx = nullptr;
	u32 max_pasos = 0, max_guion = 0, max_tramos = 0, max_aparte = 0, max_avisos = 0, max_trx = 0;
};

// What the EE asks for at the chain's start.
struct Encargo
{
	Reg reg; // the registers there (done 0)
	bool tte, tie;
	u32 salto16, media; // the cycle skip in sixteenths and the VU1's cycles a program: only to size the tramos
	u32 max_ciclos, max_qw; // a tramo is closed at this many estimated cycles or quadwords
	Numeros* numeros = nullptr; // 399: without it, no UNPACK has one
	bool tope = false; // 721: the game is only left to go on while the list is being copied
};

// ---------------------------------------------------------------------------------------------------------------------------------
// PATH2's GIF packets, as Gif_Path::ExecuteGSPacket steps over them: only the tags' headers and the A+D quadwords are read
// ---------------------------------------------------------------------------------------------------------------------------------
class CaminaGif
{
public:
	// Bytes still to come, the header or packet left open. Closed: nothing of PATH2 pending (Gif_Path::isDone).
	bool Abierto() const { return m_abierto; }
	void Limpia() { *this = CaminaGif(); }

	// words of a DIRECT, in order, any amount. ad(reg, lo, hi) for each A+D.
	template <class Ad>
	void Come(const u32* p, u32 words, Ad&& ad)
	{
		if (!words)
			return;
		m_abierto = true;
		while (words)
		{
			if (m_npar || words < 4) // a quadword in two parts: put together
			{
				m_par[m_npar++] = *p++;
				words--;
				if (m_npar == 4)
				{
					m_npar = 0;
					Quad(m_par, ad);
				}
				continue;
			}
			if (m_quedan && !m_admask) // data nobody here looks at
			{
				const u32 q = m_quedan < (words >> 2) ? m_quedan : (words >> 2);
				p += q * 4;
				words -= q * 4;
				m_quedan -= q;
				if (!m_quedan)
					FinTag();
				continue;
			}
			Quad(p, ad);
			p += 4;
			words -= 4;
		}
	}

private:
	u32 m_quedan = 0, m_admask = 0, m_nregs = 0, m_k = 0, m_npar = 0;
	u32 m_par[4] = {};
	bool m_eop = false, m_abierto = false;

	void FinTag()
	{
		if (m_eop)
			m_abierto = false;
	}
	template <class Ad>
	void Quad(const u32* p, Ad&& ad)
	{
		if (m_quedan)
		{
			if ((m_admask >> m_k) & 1)
				ad(p[2] & 0xff, p[0], p[1]);
			if (++m_k >= m_nregs)
				m_k = 0;
			if (--m_quedan == 0)
				FinTag();
			return;
		}
		m_abierto = true;
		const u32 nloop = p[0] & 0x7fff, flg = (p[1] >> 26) & 3;
		m_nregs = (((p[1] >> 28) - 1) & 0xf) + 1;
		m_eop = ((p[0] >> 15) & 1) != 0;
		m_k = 0;
		m_admask = 0;
		if (flg == 0) // PACKED
		{
			m_quedan = m_nregs * nloop;
			const u64 regs = p[2] | (static_cast<u64>(p[3]) << 32);
			for (u32 i = 0; i < m_nregs; i++)
				if (((regs >> (4 * i)) & 0xf) == 0xe)
					m_admask |= 1u << i;
		}
		else if (flg == 1) // REGLIST
			m_quedan = (m_nregs * nloop + 1) >> 1;
		else // IMAGE
			m_quedan = nloop;
		if (!m_quedan)
			FinTag();
	}
};

// ---------------------------------------------------------------------------------------------------------------------------------
// The armador: reads a chain's pieces in order and writes the lists
// ---------------------------------------------------------------------------------------------------------------------------------
class Armador
{
public:
	Reg r; // the registers as the walk goes
	u32 raras[RARA_TOPE] = {}; // tags left out, by why
	u32 etiquetas = 0, etiquetas_en_tramos = 0;

	void Empieza(const Listas& l, const Encargo& e, std::atomic<u32>* pub)
	{
		m_l = l;
		m_e = e;
		m_pub = pub;
		r = e.reg;
		std::memset(r.relleno, 0, sizeof(r.relleno));
		r.tag_dir = r.tag0 = r.tag1 = r.relleno2 = 0;
		std::memset(raras, 0, sizeof(raras));
		etiquetas = etiquetas_en_tramos = 0;
		m_cmd = m_need = m_hecho = m_calls = 0;
		m_cola = false;
		m_gif.Limpia();
		m_c = {};
		m_t = 0;
		m_rara = RARA_NO;
		m_lleno = false;
		const u32 m = e.media < 4 ? 4 : e.media > 3000 ? 3000 : e.media;
		m_por_prog = m * e.salto16 / 16;
		m_ntrx = 0;
		Abre();
	}
	u32 Tramos() const { return m_t; }
	u32 Pasos() const { return m_c.np; }
	bool Lleno() const { return m_lleno; }
	// 579 in the app: how much of each list this chain took (the next one's begins after it, in the same buffer).
	struct Uso
	{
		u32 pasos, guion, tramos, aparte, avisos, trx;
	};
	Uso Usado() const { return {m_c.np, m_c.ng, m_t, m_c.npa, m_c.nav, m_ntrx}; }

	// A piece the DMA sends: its n words (d, still in the game's memory) and where they went in the copy (off, words). tte: a tag's two
	// words. despues: the word after it.
	void Pedazo(const u32* d, u32 n, u32 off, bool tte, u32 despues)
	{
		u32 i = 0;
		while (i < n)
		{
			if (m_need)
			{
				i += Datos(d, i, n, off, tte, despues);
				continue;
			}
			const u32 code = d[i], avail = n - i;
			r.code = code;
			if (code >> 31)
				Rara(RARA_BIT_I);
			const u32 c = (code >> 24) & 0x7f;
			i++;
			switch (c)
			{
				case 0x00: Cola(); break; // NOP
				case 0x01: r.cycle = code & 0xffff; break; // STCYCL
				case 0x02: r.ofst = code & 0x3ff, r.dbf = 0, r.tops = r.base; break; // OFFSET
				case 0x03: r.base = code & 0x3ff; break; // BASE
				case 0x04: r.itops = code & 0x3ff; break; // ITOP
				case 0x05: r.mode = code & 0x3; break; // STMOD
				case 0x06: Rara(RARA_MSKPATH3); break;
				case 0x07: Rara(RARA_MARK); break;
				case 0x13: // FLUSHA
					m_c.banderas |= PIDE_P3_LIBRE;
					[[fallthrough]];
				case 0x11: // FLUSH
					m_c.banderas |= PIDE_P1_LIBRE | (m_cola || m_c.programas != m_base.programas ? PIDE_ESPERA_P1 : 0u);
					if (m_gif.Abierto())
						Rara(RARA_P2_ABIERTO);
					[[fallthrough]];
				case 0x10: // FLUSHE
					Cola();
					break;
				case 0x15: // MSCALF
					m_c.banderas |= PIDE_P1_LIBRE | (m_cola || m_c.programas != m_base.programas ? PIDE_ESPERA_P1 : 0u);
					[[fallthrough]];
				case 0x14: // MSCAL
				case 0x17: // MSCNT
					Cola();
					r.itop = r.itops;
					r.top = r.tops & 0x3ff;
					if (r.dbf)
						r.tops = r.base, r.dbf = 0;
					else
						r.tops = static_cast<u16>(r.base + r.ofst), r.dbf = 1;
					m_cola = true;
					m_cola_a = PASO_PROGRAMA | (c == 0x17 ? 8u : ((code & 0x7ff) << 4));
					m_calls = 0;
					if (c == 0x15 || (avail > 1 && ((d[i] >> 24) & 0x60) == 0x60)) // MSCALF, or an UNPACK right after it
						Cola();
					break;
				case 0x20: Espera(c, 1); break; // STMASK
				case 0x30: // STROW
				case 0x31: // STCOL
					Espera(c, 4);
					break;
				case 0x4a: // MPG
				{
					Cola();
					const u32 num = (code >> 16) & 0xff;
					m_addr = (code << 3) & 0x3fff;
					Espera(c, num ? num * 2 : 512);
					break;
				}
				case 0x51: // DIRECTHL
					m_c.banderas |= PIDE_P3_LIBRE;
					[[fallthrough]];
				case 0x50: // DIRECT
				{
					m_c.banderas |= TIENE_DIRECT;
					const u32 imm = code & 0xffff;
					Espera(c, (imm ? imm : 65536) * 4);
					break;
				}
				default:
				{
					const u32 words = c >= 0x60 ? PalabrasUnpack(code, r.cycle) : 0;
					if (!words)
					{
						Rara(RARA_DESCONOCIDO);
						break;
					}
					if (++m_calls > 3)
						Cola();
					u32 num = (code >> 16) & 0xff;
					if (!num)
						num = 256;
					const u32 addr = (code + ((code >> 15) & 1 ? r.tops : 0u)) & 0x3ff;
					m_upk_a = PASO_UNPACK | (addr << 3) | (num << 13) | ((c & 0x1f) << 22) | (((code >> 14) & 1) << 27) |
							  ((3 - ((avail - 1) & 3)) << 28) | (static_cast<u32>(r.mode) << 30);
					Espera(c, words);
					break;
				}
			}
		}
		Cola(); // every transfer ends with vifExecQueue
	}

	// The tag's end (its data through): the DMA's registers there. The VIF1's are already in r.
	void TerminaEtiqueta(u32 qwc)
	{
		etiquetas++;
		m_c.etiquetas++;
		m_c.qw += qwc;
		const bool bueno = m_need == 0 && !m_gif.Abierto();
		if (m_rara != RARA_NO || m_lleno)
		{
			// From the last good boundary on, these tags go the usual way (what they wrote in the lists stays there, in no tramo).
			const u32 por = m_lleno ? RARA_LLENA : m_rara;
			if (m_abierto)
			{
				raras[por] += m_c.etiquetas - m_marca.etiquetas;
				Cierra(m_ini, m_base, m_marca, m_marca_reg);
				m_abierto = false;
			}
			else
				raras[por]++;
			if (bueno && !m_lleno) // else until PATH2's packet or the code's data ends
			{
				m_rara = RARA_NO;
				Abre();
			}
			return;
		}
		if (!bueno)
		{
			if (r.done) // the chain ends with a code or a packet half done: up to the last good boundary
				Cierra(m_ini, m_base, m_marca, m_marca_reg);
			return;
		}
		const bool aviso = m_c.nav != m_marca.nav;
		if (aviso && m_marca.etiquetas != m_base.etiquetas)
		{
			// The tag with the notice goes alone, so the notice comes out with it and not with the ones before.
			Cierra(m_ini, m_base, m_marca, m_marca_reg);
			m_ini = m_marca_reg;
			m_base = m_marca;
		}
		m_marca = m_c;
		m_marca_reg = r;
		const u32 prog = m_c.programas - m_base.programas, qw = m_c.qw - m_base.qw;
		if (r.done || aviso || qw >= m_e.max_qw || static_cast<u64>(prog) * m_por_prog + qw >= m_e.max_ciclos)
		{
			Cierra(m_ini, m_base, m_marca, m_marca_reg);
			Abre();
		}
	}

	static u32 PalabrasUnpack(u32 code, u32 cycle)
	{
		static constexpr u8 tam[16] = {4, 2, 1, 0, 8, 4, 2, 0, 12, 6, 3, 0, 16, 8, 4, 2}; // nVifT
		const u32 g = tam[(code >> 24) & 0xf];
		u32 num = (code >> 16) & 0xff;
		if (!num)
			num = 256;
		const u32 cl = cycle & 0xff, wl = (cycle >> 8) & 0xff ? (cycle >> 8) & 0xff : 256;
		if (wl <= cl)
			return (num * g + 3) >> 2;
		const u32 resto = num % wl;
		const u32 n = cl * (num / wl) + (resto < cl ? resto : cl);
		return (n * g + 3) >> 2;
	}

private:
	struct Cuenta
	{
		u32 etiquetas = 0, qw = 0, programas = 0, direct_qw = 0;
		u32 np = 0, ng = 0, npa = 0, nav = 0; // places in the lists
		u32 est_cycle = 0, est_mask = 0; // the last UNPACK's
		bool est = false;
		u32 banderas = 0, fila = REF_NADA, col = REF_NADA;
		u32 trx = 0; // which of the three
		u64 trxv[3] = {};
	};
	Listas m_l;
	Encargo m_e;
	std::atomic<u32>* m_pub = nullptr;
	Cuenta m_c, m_base, m_marca; // now, at the open tramo's start, at the last good boundary
	Reg m_ini, m_marca_reg;
	CaminaGif m_gif;
	u32 m_cmd = 0, m_need = 0, m_hecho = 0, m_addr = 0; // the code whose data is going on
	u32 m_upk_a = 0, m_cola_a = 0, m_calls = 0;
	u32 m_t = 0, m_por_prog = 0, m_rara = RARA_NO, m_ntrx = 0;
	bool m_cola = false, m_abierto = false, m_lleno = false;
	alignas(16) u32 m_junta[1024 + 4]; // a split UNPACK, STROW or STCOL

	void Rara(u32 r_)
	{
		if (m_rara == RARA_NO)
			m_rara = r_;
	}
	void Espera(u32 c, u32 need)
	{
		m_cmd = c;
		m_need = need;
		m_hecho = 0;
	}
	void Abre()
	{
		m_abierto = true;
		m_c.banderas = 0;
		m_c.fila = m_c.col = REF_NADA;
		m_c.trx = 0;
		m_ini = m_marca_reg = r;
		m_base = m_marca = m_c;
	}
	void Pon(u32 a, u32 b, u32 c, u32 d)
	{
		if (m_c.np >= m_l.max_pasos)
		{
			m_lleno = true;
			return;
		}
		alignas(16) const u32 v[4] = {a, b, c, d};
		Flujo16(&m_l.pasos[m_c.np++], v);
	}
	void PonGS(u32 a, u32 b)
	{
		if (m_c.ng >= m_l.max_guion)
		{
			m_lleno = true;
			return;
		}
		m_l.guion[m_c.ng++] = {a, b};
	}
	// The queued program out (vifExecQueue).
	void Cola()
	{
		if (!m_cola)
			return;
		m_cola = false;
		if (m_gif.Abierto()) // the GIF would keep its packet for after PATH2's
			Rara(RARA_P2_ABIERTO);
		Pon(m_cola_a, r.top | (static_cast<u32>(r.itop) << 16), 0, 0);
		PonGS(1, 0);
		m_c.programas++;
	}
	// n words of m_junta to the side area.
	u32 Aparte(u32 n)
	{
		const u32 p = (n + 3) & ~3u;
		if (m_c.npa + p > m_l.max_aparte)
		{
			m_lleno = true;
			return 0;
		}
		const u32 at = m_c.npa;
		for (u32 k = 0; k < p; k += 4)
			Flujo16(m_l.aparte + at + k, m_junta + k);
		m_c.npa += p;
		return at | REF_APARTE;
	}
	void PonUnpack(u32 ref, u32 words)
	{
		if (!m_c.est || m_c.est_cycle != r.cycle || m_c.est_mask != r.mask)
		{
			m_c.est = true;
			m_c.est_cycle = r.cycle;
			m_c.est_mask = r.mask;
			Pon(PASO_ESTADO | (r.cycle << 16), r.mask, 0, 0);
		}
		// words: 1-1024
		Pon(m_upk_a, ref, (words & 0x7ff) | (static_cast<u32>(r.top) << 12) | (static_cast<u32>(r.itop) << 22),
			(m_e.numeros ? m_e.numeros->De(m_upk_a, r.cycle, r.mask) : 0) | ((words < 16 ? words : 16) << 16));
	}

	// Data of the code in course from d[i] on; returns the words taken.
	u32 Datos(const u32* d, u32 i, u32 n, u32 off, bool tte, u32 despues)
	{
		const u32 take = m_need < n - i ? m_need : n - i;
		const bool todo = m_hecho == 0 && take == m_need;
		m_need -= take;
		switch (m_cmd)
		{
			case 0x20: // STMASK
				r.mask = d[i];
				break;
			case 0x30: // STROW
			case 0x31: // STCOL
			{
				if (!todo)
					std::memcpy(m_junta + m_hecho, d + i, take * 4);
				m_hecho += take;
				if (m_need)
					break;
				const u32 ref = todo ? off + i : Aparte(4);
				Pon(PASO_FILA | (m_cmd == 0x31 ? 8u : 0u), ref, 0, 3u << 16);
				(m_cmd == 0x31 ? m_c.col : m_c.fila) = ref;
				break;
			}
			case 0x4a: // MPG: each piece on its own, split at the micro memory's end (_vifCode_MPG)
			{
				u32 bytes = take * 4, from = off + i;
				if (m_addr + bytes > 0x4000)
				{
					const u32 primero = 0x4000 - m_addr;
					if (primero)
						Pon(PASO_MPG | (m_addr << 3), from, primero, 3u << 16);
					from += primero / 4;
					bytes -= primero;
					m_addr = 0;
				}
				if (bytes)
					Pon(PASO_MPG | (m_addr << 3), from, bytes, 3u << 16);
				m_addr += bytes;
				break;
			}
			case 0x50: // DIRECT
			case 0x51:
			{
				if (tte || (i & 3) || (take & 3))
					Rara(RARA_TORCIDO);
				else
				{
					PonGS(GS_DIRECT | (off + i), take >> 2);
					m_c.direct_qw += take >> 2;
				}
				m_gif.Come(d + i, take, [this](u32 reg, u32 lo, u32 hi) { AD(reg, lo, hi); });
				if (!m_need)
					Cola(); // a finished DIRECT breaks the transfer: the queued program goes out before what follows in the piece
				break;
			}
			default: // UNPACK
				if (todo)
					PonUnpack(off + i, take);
				else
				{
					std::memcpy(m_junta + m_hecho, d + i, take * 4);
					m_hecho += take;
					if (!m_need)
					{
						m_junta[m_hecho] = i + take < n ? d[i + take] : despues;
						const u32 ref = Aparte(m_hecho + 1);
						PonUnpack(ref, m_hecho);
					}
				}
				break;
		}
		return take;
	}

	// A PATH2 packet's A+D (Gif_HandlerAD).
	void AD(u32 reg, u32 lo, u32 hi)
	{
		if (reg >= 0x50 && reg <= 0x52)
		{
			m_c.trx |= 1u << (reg - 0x50);
			m_c.trxv[reg - 0x50] = lo | (static_cast<u64>(hi) << 32);
		}
		else if (reg == 0x53)
		{
			if ((lo & 3) == 1)
				Rara(RARA_DESCARGA);
		}
		else if (reg == 0x60)
			Rara(RARA_SIGNAL);
		else if (reg == 0x61 || reg == 0x62)
		{
			if (m_c.nav >= m_l.max_avisos || m_c.nav - m_marca.nav >= 255)
				m_lleno = true;
			else
				m_l.avisos[m_c.nav++] = {reg, lo, hi};
		}
	}

	// A tramo from b (its registers ini) to f (fin), written and published.
	void Cierra(const Reg& ini, const Cuenta& b, const Cuenta& f, const Reg& fin)
	{
		if (f.etiquetas == b.etiquetas)
			return;
		if (m_t >= m_l.max_tramos)
		{
			m_lleno = true;
			return;
		}
		Tramo& t = m_l.tramos[m_t];
		t.ini = ini;
		t.fin = fin;
		t.etiq0 = b.etiquetas;
		t.etiquetas = f.etiquetas - b.etiquetas;
		t.qw = f.qw - b.qw;
		t.programas = f.programas - b.programas;
		t.paso0 = b.np;
		t.npasos = f.np - b.np;
		// The programs in a row, in one entry.
		u32 w = b.ng;
		for (u32 k = b.ng; k < f.ng; k++)
		{
			const EntradaGS e = m_l.guion[k];
			if (w > b.ng && !(e.a & GS_DIRECT) && !(m_l.guion[w - 1].a & GS_DIRECT))
				m_l.guion[w - 1].a += e.a;
			else
				m_l.guion[w++] = e;
		}
		t.guion0 = b.ng;
		t.nguion = w - b.ng;
		t.direct_qw = f.direct_qw - b.direct_qw;
		t.fila = f.fila;
		t.col = f.col;
		t.aviso0 = b.nav;
		t.naviso = static_cast<u8>(f.nav - b.nav);
		t.banderas = static_cast<u8>(f.banderas);
		t.est_cycle = static_cast<u16>(b.est_cycle);
		t.est_mask = b.est_mask;
		t.trx = 0;
		if (f.trx)
		{
			if (m_ntrx >= m_l.max_trx)
			{
				m_lleno = true;
				return;
			}
			Trx& x = m_l.trx[m_ntrx];
			x.cuales = f.trx;
			x.relleno = 0;
			for (u32 k = 0; k < 3; k++)
				x.v[k] = f.trxv[k];
			t.trx = ++m_ntrx;
		}
#if defined(FORJA_TRAMOS_SIN_FLUJO)
		t.t_pub = 0;
#else
		t.t_pub = static_cast<u32>(__builtin_ia32_rdtsc() >> 8);
#endif
		etiquetas_en_tramos += t.etiquetas;
		m_t++;
		Valla(); // its steps, its bytes: out before anybody is told
		m_pub->store(m_t, std::memory_order_release);
	}
};

// ---------------------------------------------------------------------------------------------------------------------------------
// The DMA's walk (vif1SetupTransfer, hwDmacSrcChainWithStack): each piece copied and read by the armador
// ---------------------------------------------------------------------------------------------------------------------------------
static inline void CopiaFlujo(u32* dst, const u32* src, u32 words, u32 resto) // words to a 16-byte aligned dst; resto: the word after them
{
	u32 q = words >> 2;
	for (; q; q--, src += 4, dst += 4)
		Flujo16(dst, src);
	if (const u32 k = words & 3)
	{
		alignas(16) u32 t[4] = {};
		std::memcpy(t, src, k * 4);
		t[k] = resto;
		Flujo16(dst, t);
	}
}

// mapa(addr, bytes, spr): the DMA's address in memory (one word past it readable), or null. The copy: each piece (a tag's two words with
// TTE, a tag's data) on a quadword, with the word that follows it in the game's memory right behind it. Returns 1 copied whole, 4 no room
// (or a list full), 5 too many tags, 6 outside the memory; the tramos published before that are good.
template <class Mapa>
static u32 CopiaYArma(const Encargo& e, Armador& a, u32* buf, u32 max_words, u32 max_tags, Mapa&& mapa, u32& words_out, u32& tags_out)
{
	u32 n = 0, tags = 0;
	const auto pedazo = [&](const u32* src, u32 words, bool tte) {
		if (n + words + 4 > max_words)
			return false;
		const u32 despues = src[words], off = n;
		CopiaFlujo(buf + off, src, words, despues);
		n += (words + 3) & ~3u;
		if (!(words & 3))
		{
			alignas(16) const u32 h[4] = {despues, 0, 0, 0};
			Flujo16(buf + n, h);
			n += 4;
		}
		a.Pedazo(src, words, off, tte, despues);
		return true;
	};
	u32 st = 1;
	u32 tadr = e.reg.tadr, madr = e.reg.madr, asr0 = e.reg.asr0, asr1 = e.reg.asr1, asp = e.reg.asp;
	for (bool done = false; !done;)
	{
		if (tags >= max_tags)
		{
			st = 5;
			break;
		}
		bool spr = false;
		const u32* t;
		if constexpr (requires { mapa.Etiqueta(tadr, spr); }) // 721 in the app: this one is the tag itself, not what's asked for ahead
			t = mapa.Etiqueta(tadr, spr);
		else
			t = mapa(tadr, 16, spr);
		if (!t)
		{
			st = 6;
			break;
		}
		tags++;
		const u32 w0 = t[0], addr = t[1], dir = tadr;
		const u32 qwc = w0 & 0xffff, id = (w0 >> 28) & 7;
		bool cnt = false;
		switch (id)
		{
			case 0: // REFE
				madr = addr;
				tadr += 16;
				done = true;
				break;
			case 1: // CNT
				madr = tadr + 16;
				tadr = madr;
				cnt = true;
				break;
			case 2: // NEXT
				madr = tadr + 16;
				tadr = addr;
				break;
			case 3: // REF
			case 4: // REFS
				madr = addr;
				tadr += 16;
				break;
			case 5: // CALL
				madr = tadr + 16;
				if (asp >= 2)
					done = true; // the stack is full: the transfer ends
				else
				{
					(asp == 0 ? asr0 : asr1) = madr + qwc * 16;
					asp++;
					tadr = addr;
				}
				break;
			case 6: // RET
				madr = tadr + 16;
				if (asp == 2)
					tadr = asr1, asr1 = 0, asp = 1;
				else if (asp == 1)
					tadr = asr0, asr0 = 0, asp = 0;
				else
					done = true;
				break;
			default: // END
				madr = tadr + 16;
				done = true;
				break;
		}
		if (e.tie && (w0 >> 31))
			done = true;
		if (!done)
		{
			// 365 in the app: every tag, and the data a REF points at, is a read from memory (another core wrote it). The next tag's line is
			// asked for now, with this one's data still to copy; and if it's in the line of this one, the data it points at too.
			const u32 sig = cnt ? madr + qwc * 16 : tadr;
			bool nada = false;
			if (const u32* const p = mapa(sig, 16, nada))
			{
				if ((sig ^ dir) >> 6)
				{
					__builtin_prefetch(p);
					__builtin_prefetch(p + 16);
				}
				else if (const u32 sid = (p[0] >> 28) & 7; sid == 0 || sid == 3 || sid == 4)
				{
					if (const u32* const d = mapa(p[1], 16, nada))
					{
						__builtin_prefetch(d);
						__builtin_prefetch(d + 16);
					}
				}
			}
		}
		if (e.tte && !pedazo(t + 2, 2, true))
		{
			st = 4;
			break;
		}
		if (qwc)
		{
			bool dspr = false;
			const u32* d = mapa(madr, qwc * 16, dspr);
			if (!d)
			{
				st = 6;
				break;
			}
			if (!pedazo(d, qwc * 4, false))
			{
				st = 4;
				break;
			}
			madr += qwc * 16;
			if (cnt)
				tadr = madr; // hwDmacSrcTadrInc
		}
		Reg& r = a.r;
		r.tadr = tadr;
		r.madr = madr;
		r.asr0 = asr0;
		r.asr1 = asr1;
		r.asp = static_cast<u8>(asp);
		r.chcr_tag = static_cast<u16>(w0 >> 16);
		r.done = done ? 1 : 0;
		r.tag_dir = dir;
		r.tag0 = w0;
		r.tag1 = addr;
		a.TerminaEtiqueta(qwc);
		if (a.Lleno())
		{
			st = 4; // the rest goes the usual way
			break;
		}
	}
	Valla();
	words_out = n;
	tags_out = tags;
	return st;
}

// ---------------------------------------------------------------------------------------------------------------------------------
// A buffer's life. One writer each: the copy thread (pub, hecho), the EE (seq, mandado, soltado), the VU1's thread (suelta_vu), the thread
// that reads the GS's ring (suelta_gs). Each on a line of its own.
// ---------------------------------------------------------------------------------------------------------------------------------
struct Vida
{
	alignas(64) std::atomic<u32> pub{0}; // tramos published (release, after their bytes)
	alignas(64) std::atomic<u32> hecho{1}; // 0 being copied
	alignas(64) std::atomic<u32> suelta_vu{0}; // the last chain (seq) that thread is done with
	alignas(64) std::atomic<u32> suelta_gs{0};
	alignas(64) std::atomic<u32> ee{0}; // 721: the tag the EE walks, with the list not copied yet (~0: it's through with it)
	alignas(64) std::atomic<u32> va{0}; // 721: the tags the copy thread has read
	alignas(64) u32 seq = 0; // EE: the chain that has it
	bool mandado = false; // EE: something of it was sent to the two threads
	bool soltado = true; // EE: the two releases were sent

	// EE: nobody reads it any more.
	bool Libre() const
	{
		if (!hecho.load(std::memory_order_acquire))
			return false;
		if (!mandado)
			return true;
		return soltado && suelta_vu.load(std::memory_order_acquire) == seq && suelta_gs.load(std::memory_order_acquire) == seq;
	}
	// EE: taken for a chain (before the job is queued).
	void Toma(u32 seq_)
	{
		seq = seq_;
		mandado = false;
		soltado = true;
		pub.store(0, std::memory_order_relaxed);
		ee.store(0, std::memory_order_relaxed);
		va.store(0, std::memory_order_relaxed);
		hecho.store(0, std::memory_order_relaxed);
	}
	// EE: something of it goes to the two threads now.
	void Manda()
	{
		mandado = true;
		soltado = false;
	}
	// EE, at the chain's end or cut: whether the two releases have to be sent (once).
	bool Cierra()
	{
		if (!mandado || soltado)
			return false;
		return soltado = true;
	}
};

// ---------------------------------------------------------------------------------------------------------------------------------
// 579 in the app, "Listas seguidas": a buffer holds many chains, one after another, and is free again when all of them are through. Battlefield 2
// sends 36 small chains a frame, 1/25 of a buffer each: with one in each buffer, the four were taken in the frame's first moments (the VU1's
// thread and the GS's are behind the EE) and 40 to 65 % of its chains were walked by the EE after all.
// ---------------------------------------------------------------------------------------------------------------------------------
struct Lista // one chain's lists: the copy thread gives them their places in its buffer (read by the others only once a tramo is published)
{
	Vida vida;
	Listas l;
	Encargo e;
	const u32* copia = nullptr;
};

class Reparto
{
public:
	static constexpr u32 kBufs = 4, kPorBufer = 32, kListas = kBufs * kPorBufer; // a list's number: its buffer * kPorBufer + its place
	static constexpr u32 kLleno = 65536; // a whole buffer

	struct alignas(64) Bufer
	{
		Listas l; // whole
		u32* copia = nullptr;
		u32 max_copia = 0; // words
		u32 dadas = 0; // EE: the lists given since it was empty
		// The copy thread's: how much of it the chains before took.
		Armador::Uso uso = {};
		u32 uso_copia = 0;
		// The copy thread to the EE: the chains copied since it was empty, and how full it is.
		alignas(64) std::atomic<u32> hechas{0};
		std::atomic<u32> lleno{0};
	};
	Lista lista[kListas];
	Bufer bufer[kBufs];
	// The copy thread's, for the EE: the part of a buffer the biggest of the last chains took (1/64 less each chain), and an average one.
	std::atomic<u32> mayor{0}, media{0};
	u64 empezados = 0; // EE: buffers begun

	// EE: nobody reads that buffer's lists or copies any more. The last one first: they end in order, and while that one isn't through the others
	// say nothing.
	bool Libre(u32 buf) const
	{
		for (u32 i = bufer[buf].dadas; i-- > 0;)
			if (!lista[buf * kPorBufer + i].vida.Libre())
				return false;
		return true;
	}

	// EE: the list for the chain about to start, or -1: no room. otros: a bit for each buffer somebody else has. seguidas: false, one a buffer.
	int Elige(u32 otros, bool seguidas)
	{
		const u32 desde = seguidas ? m_ya : 0;
		for (u32 i = 0; i < kBufs; i++)
		{
			const u32 n = (desde + i) % kBufs;
			if ((otros >> n) & 1)
				continue;
			Bufer& g = bufer[n];
			if (Libre(n))
			{
				g.dadas = 0;
				g.hechas.store(0, std::memory_order_relaxed);
				g.lleno.store(0, std::memory_order_relaxed);
				empezados++;
			}
			else if (!seguidas || i != 0 || g.dadas >= kPorBufer)
				continue;
			else
			{
				// After the ones in it, if one as big as the biggest of late still fits (of the ones not copied yet, one as big and the others as
				// most). One that doesn't after all is only part of a list: the EE walks its rest.
				const u32 faltan = g.dadas - g.hechas.load(std::memory_order_acquire), m = mayor.load(std::memory_order_relaxed);
				const u64 pend = faltan ? m + static_cast<u64>(faltan - 1) * media.load(std::memory_order_relaxed) : 0;
				if (g.lleno.load(std::memory_order_relaxed) + pend + m + m / 4 > kLleno)
					continue;
			}
			m_ya = n;
			return static_cast<int>(n * kPorBufer + g.dadas++);
		}
		return -1;
	}

	// The copy thread: list k's places, after the ones before it (each on lines of its own); the first one starts its buffer from empty.
	Lista& Abre(u32 k, u32*& copia, u32& max_words)
	{
		Lista& b = lista[k];
		Bufer& g = bufer[k / kPorBufer];
		Armador::Uso& uso = g.uso;
		if (k % kPorBufer == 0)
		{
			uso = {};
			g.uso_copia = 0;
		}
		b.l.pasos = g.l.pasos + uso.pasos;
		b.l.guion = g.l.guion + uso.guion;
		b.l.tramos = g.l.tramos + uso.tramos;
		b.l.aparte = g.l.aparte + uso.aparte;
		b.l.avisos = g.l.avisos + uso.avisos;
		b.l.trx = g.l.trx + uso.trx;
		b.l.max_pasos = g.l.max_pasos - uso.pasos;
		b.l.max_guion = g.l.max_guion - uso.guion;
		b.l.max_tramos = g.l.max_tramos - uso.tramos;
		b.l.max_aparte = g.l.max_aparte - uso.aparte;
		b.l.max_avisos = g.l.max_avisos - uso.avisos;
		b.l.max_trx = g.l.max_trx - uso.trx;
		b.copia = copia = g.copia + g.uso_copia;
		max_words = g.max_copia - g.uso_copia;
		return b;
	}

	// The copy thread, with list k written: how much it took. cabe: false, it didn't fit. Before vida.hecho: with all of them through, the EE
	// starts the buffer again. mide: false, left half way (721): it says nothing of how much the next ones take.
	void Acaba(u32 k, const Armador::Uso& u, u32 words, bool cabe, bool mide = true)
	{
		Bufer& g = bufer[k / kPorBufer];
		u32 parte = 0, lleno = 0;
		const auto suma = [&](u32& van, u32 mas, u32 max, u32 linea) {
			const u32 p = static_cast<u32>(static_cast<u64>(mas) * kLleno / max);
			parte = p > parte ? p : parte;
			van = (van + mas + linea - 1) / linea * linea;
			van = van < max ? van : max;
			const u32 q = static_cast<u32>(static_cast<u64>(van) * kLleno / max);
			lleno = q > lleno ? q : lleno;
		};
		suma(g.uso.pasos, u.pasos, g.l.max_pasos, 4);
		suma(g.uso.guion, u.guion, g.l.max_guion, 8);
		suma(g.uso.tramos, u.tramos, g.l.max_tramos, 1);
		suma(g.uso.aparte, u.aparte, g.l.max_aparte, 16);
		suma(g.uso.avisos, u.avisos, g.l.max_avisos, 16);
		suma(g.uso.trx, u.trx, g.l.max_trx, 2);
		suma(g.uso_copia, words + 16, g.max_copia, 16); // and a line in between: an UNPACK may read a little past its data
		if (!cabe) // the next one begins a buffer
			lleno = kLleno;
		if (mide)
		{
			const u32 m = mayor.load(std::memory_order_relaxed), n = media.load(std::memory_order_relaxed);
			mayor.store(parte > m - m / 64 ? parte : m - m / 64, std::memory_order_relaxed);
			media.store(n + static_cast<s32>(parte - n) / 16, std::memory_order_relaxed);
		}
		g.lleno.store(lleno, std::memory_order_relaxed);
		g.hechas.store(k % kPorBufer + 1, std::memory_order_release);
	}

private:
	u32 m_ya = 0; // EE: the buffer being filled
};
} // namespace ForjaTramos
