// SPDX-FileCopyrightText: 2026 Forja SX2
// SPDX-License-Identifier: GPL-3.0+

// 605 in the app, "Racha de etiquetas" (Vif1_Dma.cpp includes this; ps4/vm/main.cpp turns it on at the game's start unless vm-vif-racha-no is there).
// The VIF1 chains the EE still walks tag by tag: the games that leave the D bit on (FBRST=404), where "Cadena sin el EE" never starts, and
// what it leaves to the EE in the others. A player's log (SLUS-21134, 2026-12-31): 372,000 tags a second, each one STCYCL and an UNPACK in
// the tag's two words and the UNPACK's data in its quadwords, that is, for ~20 bytes of news: two vif1Interrupt passes, two VIF1transfer,
// two vifTransferLoop, two calls through the handler table, nVifUnpack and VifUnpack.
// Here a run of passes goes in one loop: what the passes check over and over (the DMA's mode, the GIF's, the stalls, what else is due) is
// checked once, and again after anything that could have changed it (a program, a DIRECT, a MSKPATH3...). Each pass does what the usual way
// does, step for step: the same VIF1, DMA and VU1 ring words, the same cycles, the same joins (the 151's rule and its cap of 4096). Two
// things aren't seen by anybody but the VU thread: its write position is given every few tags instead of every packet, and so is its wake-up.
// What isn't written here (an interrupt bit, a split UNPACK that goes on in the next tag, any odd state) goes the usual way: this returns at
// the start of a pass, or after a pass whose end isn't the simple one.

#include "OrbisCopy.h"
#include "ForjaParejo.h"
#include <smmintrin.h>

std::atomic<int> g_forja_vif_racha{0};
u64 g_forja_racha[8] = {}; // runs, tag passes, data passes, UNPACKs written here, codes by the handlers, usual ends, by the usual loop, -

extern u32 s_forja_vif1_run; // R5900.cpp (151 in the app): joined in a row
extern u64 g_forja_vif1_fused; // R5900.cpp
extern std::atomic<int> g_orbis_vif1_exec_early; // Vif_Unpack.cpp
extern std::atomic<u64> g_forja_upk_whole; // Vif_Transfer.cpp (203 in the app)
extern u8 g_forja_ahorro_on; // 492 in the app
void ForjaVifTransferLoop1(u32*& data); // Vif_Transfer.cpp: vifTransferLoop<1>

namespace
{
	enum : int
	{
		RachaNada = 0, // at the start of a pass: the usual way does it
		RachaSigue, // its last pass ended joining the event scan: another pass now
		RachaFuera, // its last pass ended with CPU_INT: back to the scan
	};

	// The checks a run needs. Returns the most cycles a pass can take and still join the scan (the 151's rule), or -1: not now.
	__fi int RachaPuede()
	{
		// The DMA from memory, running, not the MFIFO's nor with stall control; the VIF1 not stopped, stalled or waiting.
		if (vif1ch.chcr.DIR != 1 || !vif1ch.chcr.STR || dmacRegs.ctrl.MFD == MFD_VIF1 || dmacRegs.ctrl.STD == STD_VIF1 || !dmacRegs.ctrl.DMAE ||
			(vif1Regs.stat._u32 & (VIF1_STAT_VGW | VIF1_STAT_VSS)) || vif1.waitforvu || vif1.irq || vif1.irqoffset.enabled ||
			vif1.dmamode == VIF_NORMAL_TO_MEM_MODE)
			return -1;
		// What the scan would do between two passes: nothing (ForjaVif1JoinWouldHere's tests; the cycle doesn't move in a run).
		if (eeRunInterruptScan == INT_NOT_RUNNING || CHECK_INSTANTDMAHACK || ((cpuRegs.dmastall | cpuRegs.interrupt) & (1u << DMAC_VIF1)))
			return -1;
		for (u32 pend = cpuRegs.interrupt; pend; pend &= pend - 1)
		{
			const int n = __builtin_ctz(pend);
			if (static_cast<int>(cpuRegs.cycle - cpuRegs.sCycle[n]) >= cpuRegs.eCycle[n])
				return -1;
		}
		// A pass under 4 cycles always joins; a longer one while no counter nor the IOP is due by then: if a long one fits, so do the shorter.
		const s32 fuse = g_forja_vif1_fuse.load(std::memory_order_relaxed);
		if (fuse > 4)
			for (const s32 e : {fuse - 1, 127, 15})
				if (e < fuse && ForjaVif1JoinWould151(e) == 2)
					return e;
		return 3;
	}

	// What can't change during a chain: read when a run starts.
	__fi bool RachaEntra()
	{
		return g_forja_vif_racha.load(std::memory_order_relaxed) != 0 && s_up_inplace_armed && !s_up_inplace_off && THREAD_VU1 &&
			   !g_forja_sinee_viva && !s_forja_cad_tagcheck && !ForjaVifT::On() && !ForjaVifT::Pending() &&
			   g_forja_cadena_mode.load(std::memory_order_relaxed) == 0 && g_forja_vif_nocopy_mode.load(std::memory_order_relaxed) == 0 &&
			   g_forja_vif_tramos_mode.load(std::memory_order_relaxed) == 0 && g_forja_vifrec_buf == nullptr && !g_forja_vifm_on &&
			   OrbisEEDiag::on.load(std::memory_order_relaxed) == 0 && !g_forja_vif_adelanto.load(std::memory_order_relaxed) &&
			   !vif1Regs.err.MII && !ForjaParejo::On();
	}

	struct Racha
	{
		VU_Thread::RachaAnillo anillo;
		u32 pases = 0, juntos = 0, etiquetas = 0, datos = 0, manejados = 0, lentos = 0;
		u64 internos = 0; // the codes taken here; << 32, the whole UNPACKs among them
		u32 exec_after;
		u32 u_addr = 0, u_cmd = 0, u_usn = 0;
		bool u_hay = false;
		alignas(32) __m256i cab[2];
		bool tocado = false; // something ran that may have changed what RachaPuede looks at

		// vifExecQueue, when there's a program to look at.
		__fi void Programa()
		{
			if (vif1.queued_program)
			{
				anillo.Entrega();
				vifExecQueue(1);
				Toma();
				tocado = true;
			}
		}

		// What an UNPACK's packet has that only STMASK, a program or a handler changes; the rest is written over it.
		__fi void Cabecera()
		{
			static_assert(sizeof(VIFregistersMTVU) == 24 && offsetof(VIFregistersMTVU, top) == 20, "VIFregistersMTVU layout");
			alignas(32) u32 h[16] = {VU_Thread::RachaAnillo::kUnpack, 0, 0, 0, static_cast<u32>(vif1.tag.wl) | (static_cast<u32>(vif1.tag.cl) << 16),
				0, 1 /* pass */, 0 /* cl */, 0, 0, 0, 0, vif1Regs.mask, vif1Regs.itop, vif1Regs.top, 0};
			cab[0] = _mm256_load_si256(reinterpret_cast<const __m256i*>(h));
			cab[1] = _mm256_load_si256(reinterpret_cast<const __m256i*>(h + 8));
		}

		// The ring and the packet's fixed part again, after something else ran.
		__fi void Toma()
		{
			anillo.Toma();
			Cabecera();
		}

		// An UNPACK's packet, word for word as VU_Thread::VifUnpack writes it (with the word after the data too).
		__fi void Unpack(const u32* d, u32 words, u32 num, u32 addr, u32 cmd, u32 usn_aligned)
		{
			const u32 size = (words << 2) + 4;
			u32* const p = anillo.Pide(16 + words + 1);
			_mm256_storeu_si256(reinterpret_cast<__m256i*>(p), cab[0]);
			_mm256_storeu_si256(reinterpret_cast<__m256i*>(p + 8), cab[1]);
			p[1] = addr;
			p[2] = words;
			p[3] = cmd;
			p[5] = cmd;
			p[8] = usn_aligned;
			p[9] = *reinterpret_cast<const u32*>(&vif1Regs.cycle);
			p[10] = vif1Regs.mode;
			p[11] = num;
			p[15] = size;
			if (size <= 1024) [[likely]]
			{
				// Exactly its bytes, the last block over the one before: an UNPACK that fills may read past the packet's end, and what is
				// there has to be what the usual copy leaves.
				const u8* const from = reinterpret_cast<const u8*>(d);
				u8* const to = reinterpret_cast<u8*>(p + 16);
				if (size >= 32)
				{
					const u32 last = size - 32;
					for (u32 at = 0; at < last; at += 32)
						_mm256_storeu_si256(reinterpret_cast<__m256i*>(to + at), _mm256_loadu_si256(reinterpret_cast<const __m256i*>(from + at)));
					_mm256_storeu_si256(reinterpret_cast<__m256i*>(to + last), _mm256_loadu_si256(reinterpret_cast<const __m256i*>(from + last)));
				}
				else if (size >= 16)
				{
					const __m128i a = _mm_loadu_si128(reinterpret_cast<const __m128i*>(from));
					const __m128i b = _mm_loadu_si128(reinterpret_cast<const __m128i*>(from + size - 16));
					_mm_storeu_si128(reinterpret_cast<__m128i*>(to), a);
					_mm_storeu_si128(reinterpret_cast<__m128i*>(to + size - 16), b);
				}
				else
					for (u32 k = 0; k <= words; k++) // 1 to 3 words
						p[16 + k] = d[k];
			}
			else
				OrbisCopy(p + 16, d, size);
			anillo.Pon(16 + words + 1);
		}

		// What the last whole UNPACK leaves in the VIF1 (vifUnpackSetup; the rest is 0 once it's done): only before something reads it.
		__fi void Deja()
		{
			if (!u_hay)
				return;
			u_hay = false;
			vif1.tag.addr = u_addr;
			vif1.tag.cmd = u_cmd;
			vif1.cl = 0;
			vif1.usn = u_usn & 1;
			vif1.start_aligned = static_cast<u8>(u_usn >> 8);
		}

		// A code by its handler, from its start or halfway, till it has all it takes or the words end. False: stalled.
		__fi bool Maneja(const u32*& d, u32& left)
		{
			manejados++;
			Deja();
			anillo.Entrega();
			tocado = true;
			do
			{
				vif1.vifpacketsize = left;
				const int ret = vifCmdHandler[1][vif1.cmd & 0x7f](vif1.pass, d);
				d += ret;
				left -= ret;
			} while (left && vif1.cmd && !vif1.vifstalled.enabled);
			Toma();
			return !vif1.vifstalled.enabled;
		}

		// A transfer's words (vifTransferLoop<1>). Returns the ones left (a stall, or a handler that waits).
		__fi u32 Codigos(const u32* d, u32 left)
		{
			// The rest of an UNPACK whose code came before (in the DMA tag's words).
			if (vif1.cmd) [[likely]]
			{
				if (vif1.pass == 1 && (vif1.cmd & 0xe0) == 0x60 && vif1.tag.size <= left && nVif[1].bSize == 0) [[likely]]
				{
					const u32 words = vif1.tag.size;
					Unpack(d, words, vif1Regs.num, vif1.tag.addr, vif1.cmd, vif1.usn | (static_cast<u32>(vif1.start_aligned) << 8));
					vif1.pass = 0;
					vif1.tag.size = 0;
					vif1.cmd = 0;
					vif1Regs.num = 0;
					d += words;
					left -= words;
				}
				else if (!Maneja(d, left))
					return left;
			}
			while (left)
			{
				const u32 code = *d;
				const u32 cmd = code >> 24;
				if (cmd == 0) // NOP
				{
					// 492 in the app: a run of them at once but the last.
					if (left >= 8 && !vif1.queued_program && g_forja_ahorro_on)
					{
						const __m128i high = _mm_set1_epi32(static_cast<int>(0xff000000u));
						u32 n = 1;
						while (n + 8 <= left && _mm_testz_si128(_mm_or_si128(_mm_loadu_si128(reinterpret_cast<const __m128i*>(d + n)),
													_mm_loadu_si128(reinterpret_cast<const __m128i*>(d + n + 4))), high))
							n += 8;
						while (n < left && !(d[n] & 0xff000000u))
							n++;
						d += n - 1;
						left -= n - 1;
						internos += n - 1;
					}
					vif1Regs.code = *d;
					Programa();
					if (left > 1 && ((d[1] >> 24) & 0x7f) == 0x6 && (d[1] & 0x1)) // is mskpath3 next
					{
						vif1.vifstalled.enabled = VifStallEnable(vif1ch);
						vif1.vifstalled.value = VIF_TIMING_BREAK;
						internos++;
						return left - 1;
					}
				}
				else if (cmd <= 0x05)
				{
					vif1Regs.code = code;
					switch (cmd)
					{
						case 0x01: *reinterpret_cast<u32*>(&vif1Regs.cycle) = code & 0xffffu; break;
						case 0x05: vif1Regs.mode = code & 0x3; break;
						case 0x03: vif1Regs.base = code & 0x3ff; break;
						case 0x02:
							vif1Regs.stat.DBF = false;
							vif1Regs.ofst = code & 0x3ff;
							vif1Regs.tops = vif1Regs.base;
							break;
						default: vif1Regs.itops = code & 0x3ff; break; // 0x04
					}
				}
				else if (cmd >= 0x60 && cmd < 0x80)
				{
					// vifUnpackSetup<1>
					vif1Regs.code = code;
					if (++vif1.unpackcalls > static_cast<int>(exec_after))
						Programa();
					u32 num = (code >> 16) & 0xff;
					num = num ? num : 256;
					const u32 gsize = nVifT[cmd & 0x0f], cl = vif1Regs.cycle.cl;
					const u32 wl = vif1Regs.cycle.wl ? vif1Regs.cycle.wl : 256;
					const u32 n = wl <= cl ? num : cl * (num / wl) + std::min(num % wl, cl); // skipping, filling
					const u32 words = (n * gsize + 3) >> 2;
					const u32 addr = ((code + ((code & 0x8000) ? vif1Regs.tops : 0)) << 4) & 0x3ff0;
					const u32 usn = ((code >> 14) & 0x01) | ((4 - ((left - 1) & 0x3)) << 8); // and start_aligned
					d++;
					left--;
					if (words <= left && nVif[1].bSize == 0) [[likely]]
					{
						Unpack(d, words, num, addr, cmd, usn);
						u_addr = addr;
						u_cmd = cmd;
						u_usn = usn;
						u_hay = true;
						d += words;
						left -= words;
						internos += (1ull << 32) + 1;
						continue;
					}
					internos++;
					u_hay = false;
					vif1.tag.addr = addr;
					vif1.tag.cmd = cmd;
					vif1.cl = 0;
					vif1.cmd = cmd;
					vif1.usn = usn & 1;
					vif1.start_aligned = static_cast<u8>(usn >> 8);
					vif1.tag.size = words;
					vif1.pass = 1;
					vif1Regs.num = num;
					if (left) // some of its data, not all
						return Lento(d, left);
					return 0; // all of it in the next transfer
				}
				else if (cmd < 0x80) // the rest without the interrupt bit: its handler, till it has all it takes
				{
					vif1Regs.code = code;
					vif1.cmd = cmd;
					if (!Maneja(d, left))
						return left;
					continue;
				}
				else
					return Lento(d, left);
				internos++;
				d++;
				left--;
			}
			return 0;
		}

		__noinline u32 Lento(const u32* d, u32 left)
		{
			lentos++;
			Deja();
			anillo.Entrega();
			tocado = true;
			u32* w = const_cast<u32*>(d);
			vif1.vifpacketsize = left;
			ForjaVifTransferLoop1(w);
			Toma();
			return vif1.vifpacketsize;
		}

		// The end of vifTransfer that both kinds of transfer share: after an interrupt bit, the stall.
		__fi void Irq()
		{
			if (vif1.irq && vif1.cmd == 0) [[unlikely]]
			{
				vif1.vifstalled.enabled = VifStallEnable(vif1ch);
				vif1.vifstalled.value = VIF_IRQ_STALL;
			}
		}

		// Whether the next pass is one of these: the tag or the data in the RAM, no interrupt at the tag. If not, nothing is done.
		__fi bool Posible(bool datos) const
		{
			const u32 at = datos ? vif1ch.madr : vif1ch.tadr;
			if ((at & 0x80000000u) || (at & 0x1ffffff0u) >= Ps2MemSize::ExposedRam) [[unlikely]]
				return false;
			return datos ? vif1ch.qwc != 0 : !vif1ch.chcr.TIE || !(*reinterpret_cast<const u32*>(&eeMem->Main[at & 0x1ffffff0u]) & 0x80000000u);
		}

		// vif1SetupTransfer.
		__fi void Etiqueta()
		{
			const u32 tadr = vif1ch.tadr;
			const u32* const t = reinterpret_cast<const u32*>(&eeMem->Main[tadr & 0x1ffffff0u]);
			const u32 t0 = t[0], chcr = vif1ch.chcr._u32;
			const u32 id = (t0 >> 28) & 7, qwc = t0 & 0xffffu;
			vif1ch.chcr._u32 = (chcr & 0xffffu) | (t0 & 0xffff0000u);
			vif1ch.qwc = qwc;
			const u32 madr = t[1];
			vif1ch.madr = madr;
			g_vif1Cycles += 1;
			vif1.inprogress &= ~1;
			if (chcr & 0x40) // TTE
			{
				alignas(16) const u32 words[4] = {t[2], t[3], 0, 0};
				vif1Regs.stat._u32 = (vif1Regs.stat._u32 | VPS_TRANSFERRING) & ~VIF1_STAT_ER1;
				const u32 left = Codigos(words, 2);
				g_vif1Cycles += (4 - left) * BIAS >> 2; // 2 of the offset, and never under 1
				vif1.vifpacketsize = left;
				vif1.irqoffset.value = left ? 4 - left : 0;
				vif1.irqoffset.enabled = left != 0;
				Irq();
				Programa();
				if (vif1.vifstalled.enabled && vif1.irqoffset.enabled) [[unlikely]]
				{
					vif1.inprogress &= ~1;
					vif1ch.qwc = 0;
					return;
				}
			}
			vif1.irqoffset.value = 0;
			vif1.irqoffset.enabled = false;
			g_orbis_vif1_tag_ids[id]++;
			u32 sigue; // where the next tag will be
			switch (id)
			{
				case TAG_CNT:
					vif1ch.madr = vif1ch.tadr = tadr + 16;
					sigue = tadr + 16 + (qwc << 4);
					break;
				case TAG_NEXT:
					vif1ch.madr = tadr + 16;
					vif1ch.tadr = sigue = madr;
					break;
				case TAG_REF:
				case TAG_REFS:
					vif1ch.tadr = sigue = tadr + 16;
					break;
				default:
					vif1.done |= hwDmacSrcChainWithStack(vif1ch, static_cast<int>(id));
					sigue = vif1ch.tadr;
					break;
			}
			if (qwc)
			{
				vif1.inprogress |= 1;
				OrbisPrefetchDma(vif1ch.madr);
				if (qwc > 4)
					OrbisPrefetchDma(vif1ch.madr + 64);
			}
			if (!vif1.done)
				OrbisPrefetchDma(sigue);
		}

		// _VIF1chain.
		__fi void Datos()
		{
			const u32 madr = vif1ch.madr, qwc = vif1ch.qwc;
			vif1Regs.stat._u32 = (vif1Regs.stat._u32 | VPS_TRANSFERRING) & ~VIF1_STAT_ER1;
			const u32 size = qwc << 2;
			const u32 left = Codigos(reinterpret_cast<const u32*>(&eeMem->Main[madr & 0x1ffffff0u]), size);
			const u32 took = size - left;
			g_vif1Cycles += std::max<u32>(1, took * BIAS >> 2);
			vif1.vifpacketsize = left;
			vif1.irqoffset.value = took % 4;
			Irq();
			vif1ch.madr += took >> 2 << 4;
			vif1ch.qwc -= took >> 2;
			hwDmacSrcTadrInc(vif1ch);
			vif1.irqoffset.enabled = false;
			if (!vif1ch.qwc)
				vif1.inprogress &= ~1;
			else if (vif1.irqoffset.value != 0)
				vif1.irqoffset.enabled = true;
			Programa();
		}

		void Cuentas()
		{
			g_orbis_ee_vif1ints.store(g_orbis_ee_vif1ints.load(std::memory_order_relaxed) + pases, std::memory_order_relaxed);
			g_forja_up_inplace_used += juntos;
			g_forja_vif_inner_codes += static_cast<u32>(internos);
			g_forja_upk_whole.store(g_forja_upk_whole.load(std::memory_order_relaxed) + (internos >> 32), std::memory_order_relaxed);
			g_forja_racha[0]++;
			g_forja_racha[1] += etiquetas;
			g_forja_racha[2] += datos;
			g_forja_racha[3] += internos >> 32;
			g_forja_racha[4] += manejados;
			g_forja_racha[6] += lentos;
		}
	};
} // namespace

// At the start of a vif1Interrupt pass.
static __noinline int ForjaVif1Racha()
{
	int cabe = RachaPuede();
	if (cabe < 0)
		return RachaNada;
	Racha r{};
	r.exec_after = g_orbis_vif1_exec_early.load(std::memory_order_relaxed) ? 0 : 3;
	const bool was = vu1Thread.BeginKickBatch();
	r.anillo.Empieza();
	r.Cabecera();
	u32 run = s_forja_vif1_run;
	int que = RachaNada;
	for (;;)
	{
		const bool datos = vif1.inprogress & 1;
		if (!datos && vif1.done) // the chain's end
			break;
		if (!r.Posible(datos)) [[unlikely]]
			break;
		// The pass's start: a DIRECT that has ended leaves the GIF; a stall that only gave the DMA a turn is over.
		if (gifRegs.stat.APATH == 2 && gifUnit.gifPath[GIF_PATH_2].isDone())
		{
			r.anillo.Entrega();
			gifRegs.stat.APATH = 0;
			gifRegs.stat.OPH = 0;
			if (gifUnit.checkPaths(1, 0, 1))
			{
				gifUnit.Execute(false, true);
				r.tocado = true;
			}
			r.Toma();
		}
		// A DIRECT halfway (its code was the last word of the tag or of its data) goes on once the GIF is free: the usual way waits for it.
		if ((vif1.cmd & 0x7e) == 0x50 && !((vif1.cmd & 1) ? gifUnit.CanDoPath2HL() : gifUnit.CanDoPath2()))
			break;
		vif1.vifstalled.enabled = false;
		// VPS: waiting for data only past the last tag's.
		const u32 stat0 = vif1Regs.stat._u32;
		if (!vif1.cmd)
			vif1Regs.stat._u32 = stat0 & ~3u;
		else if (vif1.done && vif1ch.qwc == 0)
			vif1Regs.stat._u32 = (stat0 & ~3u) | VPS_WAITING;
		g_vif1Cycles = 0;
		if (datos)
			r.Datos();
		else
			r.Etiqueta();
		r.pases++;
		(datos ? r.datos : r.etiquetas)++;
		if (r.tocado) // something more than this VIF1's own state may have moved: looked at again
		{
			r.anillo.Avisa(was);
			r.Toma();
			s_forja_vif1_run = run;
			cabe = vif1.vifstalled.enabled ? -1 : RachaPuede();
		}
		if (cabe >= 0) [[likely]]
		{
			// It isn't stalled or waiting, and only its cycles say if it joins.
			const s32 e = static_cast<s32>(g_vif1Cycles);
			if (!vif1.vifstalled.enabled && (e < 4 || (e <= cabe && run < 4096))) [[likely]]
			{
				r.tocado = false;
				if (e >= 4)
				{
					run++;
					g_forja_vif1_fused++;
				}
				r.juntos++;
				if ((r.pases & 7) == 0)
					r.anillo.Avisa(was);
				continue;
			}
		}
		// The usual end of a pass.
		r.anillo.Entrega();
		r.anillo.Avisa(was);
		s_forja_vif1_run = run;
		vif1Regs.stat.FQC = std::min(vif1ch.qwc, (u32)16);
		g_forja_racha[5]++;
		que = RachaFuera;
		if (!(vif1Regs.stat.VGW && gifUnit.gifPath[GIF_PATH_3].state != GIF_PATH_IDLE))
		{
			if (vif1.waitforvu)
				CPU_INT(DMAC_VIF1, std::max(static_cast<int>(g_vif1Cycles), cpuGetCycles(VU_MTVU_BUSY)));
			else
			{
				g_forja_vif1_step = ForjaVif1StepMoves();
				if (const int would = ForjaVif1JoinWouldHere(static_cast<s32>(g_vif1Cycles)))
				{
					ForjaVif1JoinTake(would);
					r.juntos++;
					que = RachaSigue;
				}
				else
					CPU_INT(DMAC_VIF1, g_vif1Cycles, "VIF1 step (10000 stall, 1000 VGW, cmd)",
						(vif1.vifstalled.enabled ? 10000 * static_cast<int>(vif1.vifstalled.value) : 0) + (vif1Regs.stat.VGW ? 1000 : 0) +
							static_cast<int>(vif1.cmd & 0x7f) + (datos ? 0 : 100000));
				g_forja_vif1_step = false;
			}
		}
		if (que != RachaSigue)
			break;
		run = s_forja_vif1_run;
		que = RachaNada;
		r.tocado = false;
		cabe = RachaPuede();
		if (cabe < 0)
		{
			que = RachaSigue;
			break;
		}
		r.Toma();
	}
	r.Deja();
	r.anillo.Entrega();
	vu1Thread.EndKickBatch(was);
	if (que == RachaNada && r.pases)
	{
		// At the start of a pass, joined: what the last one left.
		s_forja_vif1_run = run;
		cpuRegs.sCycle[DMAC_VIF1] = cpuRegs.cycle;
		cpuRegs.eCycle[DMAC_VIF1] = 0;
		vif1Regs.stat.FQC = std::min(vif1ch.qwc, (u32)16);
	}
	r.Cuentas();
	return que;
}
