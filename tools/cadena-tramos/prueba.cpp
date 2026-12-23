// SPDX-FileCopyrightText: 2026 Forja SX2
// SPDX-License-Identifier: GPL-3.0+

// Prueba en la PC de "Cadena sin el EE" (pcsx2/ForjaCadenaTramos.h), con cadenas al azar: nada sale de ningún juego.
// El juez es otro intérprete, escrito aparte siguiendo línea a línea lo que hace el EE hoy: vif1Interrupt / vif1SetupTransfer
// (Vif1_Dma.cpp), hwDmacSrcChainWithStack (Hw.cpp), vifTransfer / vifTransferLoop (Vif_Transfer.cpp), los códigos (Vif_Codes.cpp),
// vifUnpackSetup / nVifUnpack (Vif_Unpack.cpp) y el paso de los paquetes de PATH2 (Gif_Unit.h). Anota lo que entra al anillo del VU1 y al del
// GS, en orden, y los registros en cada límite entre etiquetas. Cada tramo del armador tiene que dar lo mismo que ese pedazo del juez.
// Uso: prueba cadenas [semilla]

#include "../../pcsx2/ForjaCadenaTramos.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <vector>

using namespace ForjaTramos;

static u64 s_az = 1;
static u32 Az()
{
	s_az ^= s_az << 13;
	s_az ^= s_az >> 7;
	s_az ^= s_az << 17;
	return static_cast<u32>(s_az >> 16);
}
static u32 Az(u32 n) { return n ? Az() % n : 0; }
static bool Prob(u32 por_mil) { return Az(1000) < por_mil; }

// ---------------------------------------------------------------- la memoria del juego
static constexpr u32 kMem = 1u << 20; // bytes
alignas(64) static u32 g_mem[kMem / 4 + 16];
static u32 g_libre;

// ---------------------------------------------------------------- el juez
struct EvVU
{
	int tipo; // 2 UNPACK, 3 programa, 4 MPG, 5 fila, 6 columna
	u32 f[10];
	std::vector<u32> d;
	bool partido;
};
static constexpr u32 kProg = 0xfeedbee5u, kTapa = 0x5a5a5a5au; // the GS's stream: a program, a PATH2 word (xor kTapa)
struct Limite
{
	Reg r;
	size_t vu, gs, av;
	u32 rara; // tag before this boundary (what it had)
	bool limpio; // no code half done, PATH2 closed
	bool hay_row, hay_col;
	u32 row[4], col[4];
	u64 trx[3];
};
struct Juez
{
	Reg r{};
	int cmd = 0, pass = 0;
	u32 tag_addr = 0, tag_size = 0;
	bool cola = false;
	u32 cola_pc = 0;
	int calls = 0;
	bool stall = false;
	u32 irqoff = 0;
	bool irqoff_on = false;
	u32 packetsize = 0;
	u32 usn = 0, sa = 0, num = 0, uaddr = 0, ucmd = 0;
	u32 row[4] = {}, col[4] = {};
	std::vector<u32> ubuf;
	std::vector<EvVU> vu;
	std::vector<u32> gs; // in order: kProg or a PATH2 word
	std::vector<Aviso> avisos;
	std::vector<Limite> lim;
	u64 trx[3] = {};
	// GIF
	std::vector<u32> gif; // PATH2's bytes not stepped over yet
	bool gif_valido = false;
	u32 g_nloop = 0, g_nregs = 0, g_i = 0, g_flg = 0;
	u64 g_regs = 0;
	bool g_eop = false, g_ad = false, gif_hecho = true;
	u32 rara = 0;
	u32 qwc = 0;
	bool inprogress = false, done = false;
	bool tte = false, tie = false, tte_ahora = false;

	void Exec()
	{
		if (!cola)
			return;
		cola = false;
		if (!gif_hecho)
			rara |= 1u << RARA_P2_ABIERTO;
		vu.push_back({3, {cola_pc, r.top, r.itop}, {}, false});
		gs.push_back(kProg);
	}
	void Gif()
	{
		// Gif_Path::ExecuteGSPacket
		for (;;)
		{
			if (!gif_valido)
			{
				if (gif.size() < 4)
					break;
				const u32 nl = gif[0] & 0x7fff;
				g_eop = (gif[0] >> 15) & 1;
				g_flg = (gif[1] >> 26) & 3;
				const u32 nreg = gif[1] >> 28;
				g_regs = gif[2] | (static_cast<u64>(gif[3]) << 32);
				g_nregs = ((nreg - 1) & 0xf) + 1;
				g_nloop = nl;
				g_i = 0;
				g_ad = false;
				u32 len; // qw
				if (g_flg == 0)
				{
					len = g_nregs * nl;
					for (u32 k = 0; k < g_nregs; k++)
						g_ad |= ((g_regs >> (4 * k)) & 15) == 14;
				}
				else if (g_flg == 1)
					len = (g_nregs * nl + 1) >> 1;
				else
					len = nl;
				if (!g_ad && gif.size() < 4 + len * 4)
					break;
				gif.erase(gif.begin(), gif.begin() + 4);
				if (!g_ad)
					gif.erase(gif.begin(), gif.begin() + len * 4);
				gif_valido = true;
			}
			if (g_ad)
			{
				while (g_nloop)
				{
					if (gif.size() < 4)
						return;
					if (((g_regs >> (4 * g_i)) & 15) == 14)
					{
						const u32 reg = gif[2] & 0xff;
						if (reg >= 0x50 && reg <= 0x52)
							trx[reg - 0x50] = gif[0] | (static_cast<u64>(gif[1]) << 32);
						else if (reg == 0x53)
						{
							if ((gif[0] & 3) == 1)
								rara |= 1u << RARA_DESCARGA;
						}
						else if (reg == 0x60)
							rara |= 1u << RARA_SIGNAL;
						else if (reg == 0x61 || reg == 0x62)
							avisos.push_back({reg, gif[0], gif[1]});
					}
					gif.erase(gif.begin(), gif.begin() + 4);
					if (++g_i >= g_nregs)
						g_i = 0, g_nloop--;
				}
			}
			gif_valido = false;
			if (g_eop && gif.empty())
			{
				gif_hecho = true;
				return;
			}
		}
	}
	// one code or a part of its data; returns the words taken
	u32 Codigo(const u32* data)
	{
		const u32 code = r.code;
		switch (cmd & 0x7f)
		{
			case 0x00:
				cmd = 0;
				Exec();
				if (packetsize > 1 && ((data[1] >> 24) & 0x7f) == 6 && (data[1] & 1))
					stall = true;
				return 1;
			case 0x01: r.cycle = code & 0xffff; cmd = 0; return 1;
			case 0x02: r.dbf = 0; r.ofst = code & 0x3ff; r.tops = r.base; cmd = 0; return 1;
			case 0x03: r.base = code & 0x3ff; cmd = 0; return 1;
			case 0x04: r.itops = code & 0x3ff; cmd = 0; return 1;
			case 0x05: r.mode = code & 3; cmd = 0; return 1;
			case 0x06: rara |= 1u << RARA_MSKPATH3; cmd = 0; return 1;
			case 0x07: rara |= 1u << RARA_MARK; cmd = 0; return 1;
			case 0x10: Exec(); cmd = 0; return 1;
			case 0x11:
			case 0x13:
				Exec();
				if (!gif_hecho)
					rara |= 1u << RARA_P2_ABIERTO;
				cmd = 0;
				return 1;
			case 0x14:
			case 0x15:
			case 0x17:
			{
				const int c = cmd & 0x7f;
				Exec();
				r.itop = r.itops;
				r.top = r.tops & 0x3ff;
				if (r.dbf)
					r.tops = r.base, r.dbf = 0;
				else
					r.tops = r.base + r.ofst, r.dbf = 1;
				cola = true;
				cola_pc = c == 0x17 ? 0xffffffffu : (code & 0xffff) & 0x7ff;
				calls = 0;
				cmd = 0;
				if (c == 0x15)
					Exec();
				else if (packetsize > 1 && ((data[1] >> 24) & 0x60) == 0x60)
					Exec();
				return 1;
			}
			case 0x20:
				if (!pass)
				{
					pass = 1;
					return 1;
				}
				r.mask = data[0];
				cmd = pass = 0;
				return 1;
			case 0x30:
			case 0x31:
			{
				if (!pass)
				{
					tag_addr = 0, tag_size = 4, pass = 1;
					return 1;
				}
				const u32 n = std::min(4 - tag_addr, packetsize);
				u32* m = (cmd & 0x7f) == 0x30 ? row : col;
				for (u32 k = 0; k < n; k++)
					m[tag_addr + k] = data[k];
				tag_addr += n, tag_size -= n;
				if (!tag_size)
				{
					vu.push_back({(cmd & 0x7f) == 0x30 ? 5 : 6, {}, {m, m + 4}, false});
					cmd = pass = 0;
				}
				return n;
			}
			case 0x4a:
			{
				if (!pass)
				{
					const u32 nn = (code >> 16) & 0xff;
					tag_addr = static_cast<u16>(code << 3) & 0x3fff;
					tag_size = nn ? nn * 2 : 512;
					Exec();
					pass = 1;
					return 1;
				}
				const u32 n = std::min(packetsize, tag_size);
				Exec();
				u32 size = n;
				const u32* p = data;
				if (tag_addr + size * 4 > 0x4000)
				{
					const u32 a = 0x4000 - tag_addr;
					if (a)
						vu.push_back({4, {tag_addr, a}, {p, p + a / 4}, false});
					size -= a / 4;
					p += a / 4;
					vu.push_back({4, {0, size * 4}, {p, p + size}, false});
					tag_addr = size * 4;
				}
				else
				{
					vu.push_back({4, {tag_addr, size * 4}, {p, p + size}, false});
					tag_addr += size * 4;
				}
				tag_size -= n;
				if (!tag_size)
					cmd = pass = 0;
				return n;
			}
			case 0x50:
			case 0x51:
			{
				if (!pass)
				{
					const u32 imm = code & 0xffff;
					tag_size = imm ? imm * 4 : 65536 * 4;
					pass = 1;
					return 1;
				}
				const u32 n = std::min(packetsize, tag_size);
				if (tte_ahora || ((m_pos_pieza + (data - m_pieza)) & 3))
					rara |= 1u << RARA_TORCIDO;
				gif_hecho = false;
				gif.insert(gif.end(), data, data + n);
				for (u32 k = 0; k < n; k++)
					gs.push_back(data[k] ^ kTapa);
				Gif();
				tag_size -= n;
				if (!tag_size)
				{
					cmd = pass = 0;
					stall = true;
				}
				return n;
			}
			default:
				break;
		}
		const int c = cmd & 0x7f;
		static const u8 t[16] = {4, 2, 1, 0, 8, 4, 2, 0, 12, 6, 3, 0, 16, 8, 4, 2};
		if (c < 0x60 || !t[c & 15])
		{
			rara |= 1u << RARA_DESCONOCIDO;
			cmd = 0;
			return 1;
		}
		if (!pass)
		{
			calls++;
			if (calls > 3)
				Exec();
			usn = (code >> 14) & 1;
			num = (code >> 16) & 0xff;
			if (!num)
				num = 256;
			const u32 cl = r.cycle & 0xff, wl0 = r.cycle >> 8, wl = wl0 ? wl0 : 256;
			const u32 g = t[c & 15];
			if (wl <= cl)
				tag_size = (num * g + 3) / 4;
			else
			{
				const u32 n = cl * (num / wl) + std::min(num % wl, cl);
				tag_size = (n * g + 3) >> 2;
			}
			u32 a = code;
			if ((a >> 15) & 1)
				a += r.tops;
			uaddr = (a << 4) & 0x3ff0;
			ucmd = c;
			sa = 4 - ((packetsize - 1) & 3);
			pass = 1;
			ubuf.clear();
			if (!tag_size) // CL 0 with a fill: an UNPACK that writes nothing from the stream
			{
				rara |= 1u << RARA_DESCONOCIDO;
				cmd = pass = 0;
			}
			return 1;
		}
		const u32 n = std::min(packetsize, tag_size);
		const bool partido = !ubuf.empty() || n < tag_size;
		ubuf.insert(ubuf.end(), data, data + n);
		tag_size -= n;
		if (!tag_size)
		{
			ubuf.push_back(partido ? 0 : (data[n]));
			vu.push_back({2, {uaddr >> 4, num, ucmd, usn, sa, r.mode, r.cycle, r.mask, r.top, r.itop}, ubuf, partido || tte_ahora});
			cmd = pass = 0;
		}
		return n;
	}
	const u32* m_pieza = nullptr;
	u32 m_pos_pieza = 0;
	// vifTransfer
	bool Transfer(const u32* data, u32 size, bool es_tte, u32 pos)
	{
		u32 transferred = irqoff_on ? irqoff : 0;
		tte_ahora = es_tte;
		m_pieza = data;
		m_pos_pieza = pos;
		packetsize = size;
		while (packetsize > 0 && !stall)
		{
			if (!cmd && !pass)
			{
				r.code = data[0];
				cmd = data[0] >> 24;
				if (cmd & 0x80)
				{
					rara |= 1u << RARA_BIT_I;
					cmd &= 0x7f;
				}
			}
			const u32 n = Codigo(data);
			data += n;
			packetsize -= n;
		}
		transferred += size - packetsize;
		irqoff = transferred % 4;
		if (!es_tte)
		{
			u32 q = std::min(qwc, transferred >> 2);
			r.madr += q << 4;
			qwc -= q;
			if (((r.chcr_tag >> 12) & 7) == 1)
				r.tadr = r.madr;
			irqoff_on = false;
			if (!qwc)
				inprogress = false;
			else if (irqoff)
				irqoff_on = true;
		}
		else
			irqoff_on = irqoff != 0;
		Exec();
		return !stall;
	}
	void Anota()
	{
		Limite l;
		l.r = r;
		std::memset(l.r.relleno, 0, sizeof(l.r.relleno));
		l.r.done = done;
		l.vu = vu.size();
		l.gs = gs.size();
		l.av = avisos.size();
		l.rara = rara;
		l.limpio = !cmd && !pass && gif_hecho;
		std::memcpy(l.row, row, 16);
		std::memcpy(l.col, col, 16);
		std::memcpy(l.trx, trx, 24);
		lim.push_back(l);
		rara = 0;
	}
	void Corre(u32 max)
	{
		Anota();
		while (true)
		{
			stall = false;
			if (inprogress)
			{
				if (!qwc)
					inprogress = false;
				else
				{
					const u32* p = &g_mem[r.madr / 4];
					const u32 o = irqoff_on ? irqoff : 0;
					Transfer(p + o, qwc * 4 - o, false, o);
				}
				if (!inprogress)
					Anota();
				continue;
			}
			if (done || lim.size() > max)
				return;
			// vif1SetupTransfer
			const u32 dir = r.tadr;
			const u32* t = &g_mem[dir / 4];
			r.chcr_tag = static_cast<u16>(t[0] >> 16);
			qwc = t[0] & 0xffff;
			r.madr = t[1];
			if (tte)
			{
				u32 masked[8] = {0, 0, t[2], t[3], 0, 0, 0, 0};
				bool ret;
				if (irqoff_on)
					ret = Transfer(masked + irqoff, 4 - irqoff, true, irqoff);
				else
				{
					irqoff = 2;
					irqoff_on = true;
					ret = Transfer(masked + 2, 2, true, 2);
				}
				if (!ret && irqoff_on)
				{
					qwc = 0;
					continue; // the tag is read again
				}
			}
			irqoff = 0;
			irqoff_on = false;
			r.tag_dir = dir, r.tag0 = t[0], r.tag1 = t[1];
			const u32 id = (t[0] >> 28) & 7;
			// hwDmacSrcChainWithStack
			switch (id)
			{
				case 0: r.tadr += 16; done = true; break;
				case 1: r.madr = r.tadr + 16; r.tadr = r.madr; break;
				case 2:
				{
					const u32 temp = r.madr;
					r.madr = r.tadr + 16;
					r.tadr = temp;
					break;
				}
				case 3:
				case 4: r.tadr += 16; break;
				case 5:
				{
					const u32 temp = r.madr;
					r.madr = r.tadr + 16;
					if (r.asp == 0)
						r.asr0 = r.madr + (qwc << 4), r.asp = 1, r.tadr = temp;
					else if (r.asp == 1)
						r.asr1 = r.madr + (qwc << 4), r.asp = 2, r.tadr = temp;
					else
						done = true;
					break;
				}
				case 6:
					r.madr = r.tadr + 16;
					if (r.asp == 2)
						r.asp = 1, r.tadr = r.asr1, r.asr1 = 0;
					else if (r.asp == 1)
						r.asp = 0, r.tadr = r.asr0, r.asr0 = 0;
					else
						done = true;
					break;
				default: r.madr = r.tadr + 16; done = true; break;
			}
			if (qwc > 0)
				inprogress = true;
			if (tie && (t[0] >> 31))
				done = true;
			if (!inprogress)
				Anota();
		}
	}
};

// ---------------------------------------------------------------- las cadenas al azar
struct Genera
{
	u32 raro = 0; // per thousand
	u32 need = 0; // data words the code in course still wants
	std::vector<u32> gifcola; // PATH2 words decided already (a DIRECT's data)
	std::vector<u32> paquete; // the rest of a GIF packet for the next DIRECT
	u32 cycle = 0x0101;
	int forzado = -1; // the code that must come now
	u32 partir = 150; // per thousand: a GIF packet split over two DIRECTs, a code's data past its tag

	void Paquete(std::vector<u32>& v)
	{
		const u32 tags = 1 + Az(3);
		for (u32 k = 0; k < tags; k++)
		{
			const u32 flg = Prob(600) ? 0 : 1 + Az(3), nreg = Az(16), regs = ((nreg - 1) & 15) + 1;
			const u32 nloop = Prob(60) ? 0 : Az(flg ? 12 : 5);
			const bool eop = k + 1 == tags;
			u32 h[4] = {nloop | (eop ? 0x8000u : 0u) | (Az() << 16), (Az() & 0x03ffffff) | (flg << 26) | (nreg << 28), Az(), Az()};
			const bool con_ad = Prob(350);
			for (u32 i = 0; i < 16; i++)
			{
				const u32 sh = (i & 7) * 4;
				u32& w = h[2 + i / 8];
				u32 x = (w >> sh) & 15;
				if (con_ad ? Prob(500) : false)
					x = 14;
				else if (x == 14)
					x = 1;
				w = (w & ~(15u << sh)) | (x << sh);
			}
			v.insert(v.end(), h, h + 4);
			const u32 len = flg == 0 ? regs * nloop : flg == 1 ? (regs * nloop + 1) >> 1 : nloop;
			for (u32 q = 0; q < len; q++)
			{
				u32 d[4] = {Az(), Az(), Az(), Az()};
				if (flg == 0 && ((h[2 + (q % regs) / 8] >> (((q % regs) & 7) * 4)) & 15) == 14)
				{
					const u32 e = Az(1000);
					u32 reg = Az(0x50);
					if (e < 60)
						reg = 0x50 + Az(3);
					else if (e < 80)
						reg = 0x53;
					else if (e < 90)
						reg = 0x61;
					else if (e < 100)
						reg = 0x62;
					else if (e < 100 + raro)
						reg = 0x60;
					if (reg == 0x53 && !Prob(raro))
						d[0] &= ~3u;
					d[2] = (d[2] & ~0xffu) | reg;
				}
				v.insert(v.end(), d, d + 4);
			}
		}
	}
	// The next word. pos: its place in the piece; largo: the piece's words; tte; resto: the tag's words after this one.
	u32 Palabra(u32 pos, u32 largo, bool tte, u32 resto)
	{
		const bool nuevo = !need;
		const u32 w = Palabra2(pos, largo, tte);
		if (nuevo && need > resto && !Prob(partir)) // its data doesn't fit in the tag: a NOP
		{
			need = 0;
			if (!gifcola.empty())
				paquete.clear();
			gifcola.clear();
			return Az() & 0x00ffffff;
		}
		return w;
	}
	u32 Palabra2(u32 pos, u32 largo, bool tte)
	{
		if (need)
		{
			need--;
			if (!gifcola.empty())
			{
				const u32 w = gifcola.front();
				gifcola.erase(gifcola.begin());
				return w;
			}
			return Az();
		}
		const bool alineado = tte ? pos + 1 == largo : ((pos + 1) & 3) == 0;
		u32 e = Az(1000);
		u32 code = (Az() & 0x00ffffff);
		if (forzado >= 0)
		{
			const int f = forzado;
			forzado = -1;
			return static_cast<u32>(f) << 24 | code;
		}
		if (Prob(raro))
		{
			const u32 q = Az(8);
			if (q == 0)
				return 0x07000000 | code; // MARK
			if (q == 1)
				return 0x06000000 | code; // MSKPATH3
			if (q == 2)
			{
				forzado = 0x06;
				return code; // NOP, MSKPATH3
			}
			if (q == 3)
				return (0x08 + Az(8)) << 24 | code; // unknown
			if (q == 4)
				return 0x80000000 | ((Az(6)) << 24) | code; // interrupt bit
			if (q == 5)
				return 0x63000000 | code;
			// a DIRECT wherever it falls
			return Direct(code);
		}
		if (alineado && e < 250)
			return Direct(code);
		if (e < 330)
			return code; // NOP
		if (e < 400)
		{
			static const u32 cic[8] = {0x0101, 0x0404, 0x0104, 0x0401, 0x0201, 0x0000, 0x0302, 0x0803};
			cycle = Prob(700) ? cic[Az(8)] : (1 + Az(255)) | (Az(256) << 8);
			if ((cycle & 0xff) == 0 && !Prob(raro))
				cycle = 0x0101;
			return 0x01000000 | (code & 0xff0000) | cycle;
		}
		if (e < 420)
			return 0x02000000 | code;
		if (e < 440)
			return 0x03000000 | code;
		if (e < 460)
			return 0x04000000 | code;
		if (e < 490)
			return 0x05000000 | code;
		if (e < 505)
			return 0x10000000 | code;
		if (e < 520)
			return 0x11000000 | code;
		if (e < 530)
			return 0x13000000 | code;
		if (e < 640)
			return 0x14000000 | code;
		if (e < 655)
			return 0x15000000 | code;
		if (e < 700)
			return 0x17000000 | code;
		if (e < 715)
		{
			need = 1;
			return 0x20000000 | code;
		}
		if (e < 740)
		{
			need = 4;
			return (0x30 + Az(2)) << 24 | code;
		}
		if (e < 770)
		{
			const u32 num = Prob(30) ? 0 : 1 + Az(Prob(100) ? 255 : 12);
			u32 at = Az(2048);
			if (Prob(300))
				at = 2047 - Az(num + 2);
			need = num ? num * 2 : 512;
			return 0x4a000000 | (num << 16) | at;
		}
		u32 c = 0x60 + Az(32);
		while ((c & 3) == 3 && c != 0x6f && c != 0x7f)
			c = 0x60 + Az(32);
		const u32 num = Prob(20) ? 0 : 1 + Az(Prob(80) ? 255 : 10);
		code = (c << 24) | (num << 16) | (code & 0xffff);
		need = Armador::PalabrasUnpack(code, cycle);
		if (!need) // CL 0
			return 0;
		return code;
	}
	u32 Direct(u32)
	{
		std::vector<u32> v = paquete;
		paquete.clear();
		if (v.empty() || Prob(300))
			Paquete(v);
		while (Prob(200))
			Paquete(v);
		if (Prob(partir) && v.size() > 8) // split over two DIRECTs
		{
			const size_t cut = 4 + 4 * Az(static_cast<u32>(v.size() / 4 - 1));
			paquete.assign(v.begin() + cut, v.end());
			v.resize(cut);
		}
		need = static_cast<u32>(v.size());
		gifcola = v;
		return (Prob(100) ? 0x51000000u : 0x50000000u) | (need / 4);
	}
};

static u32 Reserva(u32 bytes)
{
	const u32 at = g_libre;
	g_libre += bytes;
	return at;
}

static u64 g_raras[RARA_TOPE], g_vu, g_gsw, g_avisos;
// 399 en la app: el número de cada UNPACK. Uno quiere decir siempre lo mismo (lo que mira la rutina), y con él nunca se pasa de la memoria.
static Numeros g_numeros;
static u64 g_num_que[Numeros::kTope][2], g_con_numero, g_sin_numero;
static const char* NumeroMal(const Paso& p, u32 cyc, u32 mask)
{
	const PasoUnpack u = LeeUnpack(p);
	const u32 cl = cyc & 0xff, wl = (cyc >> 8) & 0xff ? (cyc >> 8) & 0xff : 256, num = u.num ? u.num : 256;
	u32 qw = 0, lugar = 0; // hasta donde escribe, de uno en uno
	for (u32 k = 0, c = 0; k < num; k++)
	{
		qw = lugar + 1;
		lugar++;
		if (++c == wl)
		{
			c = 0;
			if (cl > wl)
				lugar += cl - wl;
		}
	}
	const bool cabe = u.addr + qw <= 0x400;
	const u32 n = p.d & PASO_NUMERO;
	if ((p.d >> 16) != (u.words < 16 ? u.words : 16))
		return "lo que se pide antes";
	if (!n)
	{
		g_sin_numero++;
		return cabe && g_numeros.Cuantos() + 1 < Numeros::kTope ? "sin numero" : nullptr;
	}
	if (!cabe)
		return "numero en uno que se pasa";
	g_con_numero++;
	const u32 tipo = (u.cmd & 0x1f) | (u.usn << 5);
	const u64 que[2] = {1ull << 63 | static_cast<u64>(num) | (static_cast<u64>(tipo) << 16) | (static_cast<u64>((tipo & 0xf) == 9 ? u.sa : u.sa & 1) << 24) |
							(static_cast<u64>(u.mode) << 32),
		(cyc & 0xffff) | (static_cast<u64>(cl < wl || (tipo & 0x10) ? mask : 0) << 32)};
	if (!g_num_que[n][0])
		g_num_que[n][0] = que[0], g_num_que[n][1] = que[1];
	return g_num_que[n][0] == que[0] && g_num_que[n][1] == que[1] ? nullptr : "numero repetido";
}
static int Una(u64 n, u64& tramos, u64& etq, u64& etq_t, u64& etq_limpias, const Listas& l, u32* copia, u32 max_copia)
{
	g_libre = 64;
	Genera g;
	g.raro = Prob(500) ? 0 : 1 + Az(60);
	g.partir = Prob(500) ? 10 : 150;
	Encargo e{};
	e.tte = Prob(600);
	e.tie = Prob(300);
	e.salto16 = Az(64);
	e.media = Az(5000);
	e.max_ciclos = 1 + Az(8000);
	e.max_qw = 1 + Az(300);
	e.numeros = &g_numeros;
	const u32 netiq = 1 + Az(Prob(50) ? 200 : 24);
	Reg& r = e.reg;
	std::memset(&r, 0, sizeof(r));
	r.cycle = g.cycle = Prob(500) ? 0x0101 : 0x0404;
	r.mask = Az();
	r.base = Az(1024), r.ofst = Az(1024), r.itops = Az(1024), r.top = Az(1024), r.itop = Az(1024);
	r.dbf = Az(2);
	r.tops = r.dbf ? r.base + r.ofst : r.base;
	r.mode = Az(4);
	// Tags where the chain goes: at the memory's frontier (tope 0) or, after a RET, in the room the CALL left (up to tope).
	u32 tadr = Reserva(16), tope = 0;
	r.tadr = tadr;
	r.asp = 0;
	u32 asr[2] = {0, 0}, asrt[2] = {0, 0}, asp = 0;
	bool fin = false;
	for (u32 k = 0; !fin; k++)
	{
		if (g_libre > kMem - 80000)
			return 0; // too long: another
		const bool ultima = k + 1 >= netiq;
		u32 id;
		if (ultima)
			id = Prob(500) ? 7 : Prob(500) ? 0 : asp >= 2 ? 5 : 7;
		else
			id = 1 + Az(6);
		if (id == 6 && asp == 0 && !ultima)
			id = 1;
		if (id == 5 && asp >= 2 && !ultima)
			id = 2;
		u32 qwc = Prob(250) ? 0 : Az(!tope && Prob(100) ? 120 : 16);
		if (tope && tadr + 700 > tope && !ultima)
			id = 2, qwc = 0;
		if (ultima && asp == 0 && Prob(300))
			id = 6; // RET with an empty stack ends it
		const bool dentro = id != 0 && id != 3 && id != 4; // its data follows it
		const u32 fin_dato = tadr + 16 + (dentro ? qwc * 16 : 0);
		if (!tope && fin_dato + 16 > g_libre)
			g_libre = fin_dato + 16;
		u32 dato = tadr + 16, sig = 0, addr = Az() & 0x1fffff0;
		if (!dentro)
			dato = addr = Reserva(qwc * 16 + 16 * Az(2));
		u32 sig_tope = tope;
		switch (id)
		{
			case 1:
			case 3:
			case 4: sig = fin_dato; break;
			case 2: sig = addr = Reserva(16), sig_tope = 0; break;
			case 5:
				if (asp >= 2)
				{
					fin = true;
					break;
				}
				if (!tope)
					g_libre = fin_dato + 2048;
				asr[asp] = fin_dato;
				asrt[asp++] = tope ? tope : g_libre;
				sig = addr = Reserva(16);
				sig_tope = 0;
				break;
			case 6:
				if (asp)
					sig = asr[--asp], sig_tope = asrt[asp];
				else
					fin = true;
				break;
			default: fin = true; break;
		}
		const u32 irq = Prob(e.tie ? 60 : 500) ? 0x80000000u : 0;
		if (irq && e.tie)
			fin = true;
		u32* t = &g_mem[tadr / 4];
		t[0] = qwc | (id << 28) | (Az() & 0x0c000000) | irq;
		t[1] = addr;
		t[2] = Az();
		t[3] = Az();
		if (e.tte)
		{
			t[2] = g.Palabra(0, 2, true, qwc * 4 + 1);
			t[3] = g.Palabra(1, 2, true, qwc * 4);
		}
		u32* d = &g_mem[dato / 4];
		for (u32 q = 0; q < qwc * 4; q++)
			d[q] = g.Palabra(q, qwc * 4, false, qwc * 4 - 1 - q);
		tadr = sig;
		tope = sig_tope;
	}
	Juez j;
	j.r = r;
	j.tte = e.tte;
	j.tie = e.tie;
	j.Corre(4000);

	alignas(64) static std::atomic<u32> pub;
	pub = 0;
	static Armador a;
	a.Empieza(l, e, &pub);
	u32 words = 0, tags = 0;
	const u32 st = CopiaYArma(e, a, copia, max_copia, 4000, [](u32 addr, u32 bytes, bool& spr) -> const u32* {
		spr = false;
		return (addr & 15) || static_cast<u64>(addr) + bytes > kMem ? nullptr : &g_mem[addr / 4]; }, words, tags);
	if (st != 1 && st != 5 && st != 6)
	{
		printf("cadena %llu: la copia dice %u\n", static_cast<unsigned long long>(n), st);
		return 1;
	}
	const u32 nt = pub.load();
	const auto mal = [&](u32 k, const char* que, u64 x, u64 y) {
		printf("cadena %llu, tramo %u de %u (etiquetas %u+%u de %zu, tte %d): %s: armador %llx, juez %llx\n",
			static_cast<unsigned long long>(n), k, nt, l.tramos[k].etiq0, l.tramos[k].etiquetas, j.lim.size() - 1, e.tte, que,
			static_cast<unsigned long long>(x), static_cast<unsigned long long>(y));
		return 1;
	};
	u32 ult = 0;
	std::vector<bool> dentro(j.lim.size(), false);
	for (u32 k = 0; k < nt; k++)
	{
		const Tramo& t = l.tramos[k];
		if (t.etiq0 < ult || !t.etiquetas || t.etiq0 + t.etiquetas >= j.lim.size())
			return mal(k, "lugar", t.etiq0, ult);
		ult = t.etiq0 + t.etiquetas;
		const Limite &la = j.lim[t.etiq0], &lb = j.lim[ult];
		if (!la.limpio || !lb.limpio)
			return mal(k, "limite sucio", la.limpio, lb.limpio);
		for (u32 q = t.etiq0 + 1; q <= ult; q++)
		{
			dentro[q] = true;
			if (j.lim[q].rara)
				return mal(k, "etiqueta rara dentro", q, j.lim[q].rara);
		}
		for (int q = 0; q < 2; q++)
		{
			const Reg &x = q ? t.fin : t.ini, &y = q ? lb.r : la.r;
			if (!RegIgual(x, y))
			{
				const u32 *p = reinterpret_cast<const u32*>(&x), *s = reinterpret_cast<const u32*>(&y);
				for (u32 i = 0; i < 12; i++)
					if (p[i] != s[i])
						return mal(k, q ? "registro al fin" : "registro al principio", (static_cast<u64>(i) << 32) | p[i], s[i]);
			}
			if (x.tag_dir != y.tag_dir || x.tag0 != y.tag0 || x.tag1 != y.tag1) // what the EE reads again before it takes a tramo
				return mal(k, q ? "ultima etiqueta al fin" : "ultima etiqueta al principio", x.tag_dir, y.tag_dir);
		}
		const auto dato = [&](u32 ref) { return (ref & REF_APARTE) ? l.aparte + (ref & ~REF_APARTE) : copia + ref; };
		// VU1
		size_t v = la.vu;
		u32 cyc = t.est_cycle, mask = t.est_mask;
		for (u32 q = 0; q < t.npasos; q++)
		{
			const Paso& p = l.pasos[t.paso0 + q];
			const u32 tipo = p.a & 7;
			if (tipo == PASO_ESTADO)
			{
				cyc = p.a >> 16, mask = p.b;
				continue;
			}
			if (v >= lb.vu)
				return mal(k, "sobran pasos", q, t.npasos);
			const EvVU& ev = j.vu[v++];
			if (tipo == PASO_UNPACK)
			{
				const PasoUnpack u = LeeUnpack(p);
				const u32 x[10] = {u.addr, u.num, u.cmd, u.usn, u.sa, u.mode, cyc, mask, u.top, u.itop};
				if (ev.tipo != 2)
					return mal(k, "tipo (unpack)", 2, ev.tipo);
				for (u32 i = 0; i < 10; i++)
					if (x[i] != ev.f[i])
						return mal(k, "campo del unpack", (static_cast<u64>(i) << 32) | x[i], ev.f[i]);
				if (const char* const que = NumeroMal(p, cyc, mask))
					return mal(k, que, p.d, p.a);
				if (u.words + 1 != ev.d.size() || std::memcmp(dato(u.ref), ev.d.data(), u.words * 4))
					return mal(k, "datos del unpack", u.words, ev.d.size());
				if (!ev.partido && dato(u.ref)[u.words] != ev.d[u.words])
					return mal(k, "palabra de despues", dato(u.ref)[u.words], ev.d[u.words]);
			}
			else if (tipo == PASO_PROGRAMA)
			{
				const u32 pc = (p.a & 8) ? 0xffffffffu : (p.a >> 4) & 0x7ff;
				if (ev.tipo != 3 || pc != ev.f[0] || (p.b & 0xffff) != ev.f[1] || (p.b >> 16) != ev.f[2])
					return mal(k, "programa", pc, ev.f[0]);
			}
			else if (tipo == PASO_MPG)
			{
				if (ev.tipo != 4 || (p.a >> 3) != ev.f[0] || p.c != ev.f[1] || std::memcmp(dato(p.b), ev.d.data(), p.c))
					return mal(k, "mpg", p.a >> 3, ev.f[0]);
			}
			else if (tipo == PASO_FILA)
			{
				if (ev.tipo != ((p.a & 8) ? 6 : 5) || std::memcmp(dato(p.b), ev.d.data(), 16))
					return mal(k, "fila", p.a, ev.tipo);
			}
			else
				return mal(k, "paso desconocido", p.a, 0);
		}
		if (v != lb.vu)
			return mal(k, "faltan pasos", v, lb.vu);
		// GS: the same programs and PATH2 words, in the same order
		std::vector<u32> x;
		u32 progs = 0, dq = 0;
		for (u32 q = 0; q < t.nguion; q++)
		{
			const EntradaGS& s = l.guion[t.guion0 + q];
			if (s.a & GS_DIRECT)
			{
				const u32 off = s.a & ~GS_DIRECT;
				if (off & 3)
					return mal(k, "DIRECT sin alinear", off, 0);
				for (u32 w = 0; w < s.b * 4; w++)
					x.push_back(copia[off + w] ^ kTapa);
				dq += s.b;
			}
			else
			{
				progs += s.a;
				x.insert(x.end(), s.a, kProg);
			}
		}
		if (progs != t.programas || dq != t.direct_qw)
			return mal(k, "cuentas del guion", progs, t.programas);
		if (lb.gs - la.gs != x.size() || (x.size() && std::memcmp(x.data(), j.gs.data() + la.gs, x.size() * 4)))
			return mal(k, "guion del GS", x.size(), lb.gs - la.gs);
		// notices, rows, TRX
		if (t.naviso != lb.av - la.av)
			return mal(k, "avisos", t.naviso, lb.av - la.av);
		for (u32 q = 0; q < t.naviso; q++)
			if (std::memcmp(&l.avisos[t.aviso0 + q], &j.avisos[la.av + q], sizeof(Aviso)))
				return mal(k, "aviso distinto", q, 0);
		if (t.fila != REF_NADA ? std::memcmp(dato(t.fila), lb.row, 16) : std::memcmp(la.row, lb.row, 16))
			return mal(k, "ultima fila", t.fila, 0);
		if (t.col != REF_NADA ? std::memcmp(dato(t.col), lb.col, 16) : std::memcmp(la.col, lb.col, 16))
			return mal(k, "ultima columna", t.col, 0);
		for (u32 q = 0; q < 3; q++)
		{
			const bool hay = t.trx && ((l.trx[t.trx - 1].cuales >> q) & 1);
			if ((hay ? l.trx[t.trx - 1].v[q] : la.trx[q]) != lb.trx[q])
				return mal(k, "TRX", q, hay);
		}
	}
	tramos += nt;
	for (u32 k = 0; k < nt; k++)
	{
		g_vu += l.tramos[k].npasos;
		g_gsw += l.tramos[k].nguion;
		g_avisos += l.tramos[k].naviso;
	}
	for (u32 k = 0; k < RARA_TOPE; k++)
		g_raras[k] += a.raras[k];
	etq += j.lim.size() - 1;
	bool limpia = true; // the chain up to the first odd tag
	for (size_t q = 1; q < j.lim.size(); q++)
	{
		etq_t += dentro[q];
		if (j.lim[q].rara)
			limpia = false;
		if (limpia && j.lim[q].limpio && st == 1 && !a.Lleno())
		{
			// every clean tag before the first odd one has to be in a tramo, unless it is after the last good boundary before it
			etq_limpias++;
			bool luego = false; // a later boundary closes it
			for (size_t z = q; z < j.lim.size() && !j.lim[z].rara; z++)
				luego |= j.lim[z].limpio;
			if (luego && !dentro[q])
			{
				printf("cadena %llu: la etiqueta %zu esta limpia y no entro en ningun tramo\n", static_cast<unsigned long long>(n), q - 1);
				printf("  tramos %u, etiquetas del armador %u, st %u, lleno %d; raras:", nt, a.etiquetas, st, a.Lleno());
				for (u32 z : a.raras)
					printf(" %u", z);
				printf("\n");
				for (size_t z = 1; z < j.lim.size() && z < q + 6; z++)
					printf("  %zu: raras %x limpio %d done %d tadr %x\n", z - 1, j.lim[z].rara, j.lim[z].limpio, j.lim[z].r.done, j.lim[z].r.tadr);
				return 1;
			}
		}
	}
	return 0;
}

int main(int argc, char** argv)
{
	const u64 total = argc > 1 ? strtoull(argv[1], nullptr, 10) : 100000;
	const u64 sem = argc > 2 ? strtoull(argv[2], nullptr, 10) : 1;
	Listas l;
	l.max_pasos = 200000, l.max_guion = 200000, l.max_tramos = 8192, l.max_aparte = 400000, l.max_avisos = 4096, l.max_trx = 4096;
	l.pasos = static_cast<Paso*>(aligned_alloc(64, l.max_pasos * sizeof(Paso)));
	l.guion = static_cast<EntradaGS*>(aligned_alloc(64, l.max_guion * sizeof(EntradaGS)));
	l.tramos = static_cast<Tramo*>(aligned_alloc(64, l.max_tramos * sizeof(Tramo)));
	l.aparte = static_cast<u32*>(aligned_alloc(64, l.max_aparte * 4));
	l.avisos = static_cast<Aviso*>(malloc(l.max_avisos * sizeof(Aviso)));
	l.trx = static_cast<Trx*>(malloc(l.max_trx * sizeof(Trx)));
	const u32 max_copia = 4u << 20;
	u32* copia = static_cast<u32*>(aligned_alloc(64, max_copia * 4));
	u64 tramos = 0, etq = 0, etq_t = 0, limpias = 0;
	for (u64 n = 0; n < total; n++)
	{
		s_az = (sem * 1000003ull + n) * 0x9E3779B97F4A7C15ull | 1;
		Az(), Az(), Az();
		if (n % 1000 == 999) // con los datos al azar se acaban: con ellos llenos tambien se prueba, pero no solo asi
		{
			g_numeros.~Numeros();
			new (&g_numeros) Numeros();
			std::memset(g_num_que, 0, sizeof(g_num_que));
		}
		if (Una(n, tramos, etq, etq_t, limpias, l, copia, max_copia))
		{
			printf("MAL\n");
			return 1;
		}
	}
	printf("BIEN: %llu cadenas, %llu etiquetas (%.1f %% en tramos), %llu tramos\n", static_cast<unsigned long long>(total),
		static_cast<unsigned long long>(etq), etq ? 100.0 * etq_t / etq : 0.0, static_cast<unsigned long long>(tramos));
	printf("  pasos %llu, entradas del guion %llu, avisos %llu; etiquetas fuera por: bit_i MARK MSKPATH3 desconocido SIGNAL descarga torcido "
		   "p2_abierto llena:", static_cast<unsigned long long>(g_vu), static_cast<unsigned long long>(g_gsw),
		static_cast<unsigned long long>(g_avisos));
	for (u32 k = 1; k < RARA_TOPE; k++)
		printf(" %llu", static_cast<unsigned long long>(g_raras[k]));
	printf("\n  unpacks con numero %llu, sin el %llu\n", static_cast<unsigned long long>(g_con_numero), static_cast<unsigned long long>(g_sin_numero));
	return 0;
}
