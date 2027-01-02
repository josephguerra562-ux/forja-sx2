// SPDX-License-Identifier: GPL-3.0+
// Forja SX2 (541 in the app), "Parejo": see ForjaParejo.h.
#include "ForjaParejo.h"

#include "Common.h"
#include "Config.h"
#include "Counters.h"
#include "GS.h"
#include "GameDatabase.h"
#include "IopCounters.h"
#include "IopMem.h"
#include "IPU/IPU.h"
#include "MTVU.h"
#include "R3000A.h"
#include "VUmicro.h"
#include "CDVD/CDVD.h"
#include "ps2/BiosTools.h"
#include "SIO/Memcard/MemoryCardFile.h"
#include "SIO/Multitap/MultitapProtocol.h"
#include "SIO/Pad/Pad.h"
#include "SIO/Pad/PadBase.h"
#include "SIO/Pad/PadDualshock2.h"
#include "SPU2/defs.h"
#include "common/HostSys.h"
#include "common/SettingsInterface.h"

#include "fmt/format.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <vector>

#include <nmmintrin.h>
#include <unistd.h>

extern void ProbeLog(const char* format, ...);
extern bool g_forja_fastmem_guards; // ps4/core/HostSysPS4.cpp
extern bool ForjaDirectQuadsOn(); // x86/ix86-32/iR5900.cpp
extern int g_orbis_ps2_language; // CDVD/CDVD.cpp
extern std::atomic<unsigned int> g_orbis_rec_full_resets __attribute__((weak)); // x86/ix86-32/iR5900.cpp
// Acordar's (569)
extern std::atomic<int> g_forja_ee_trace, g_forja_hand_functions, g_forja_fast_add, g_forja_full_short, g_forja_loose_code; // iR5900.cpp
extern std::atomic<bool> g_forja_ee_esperas, g_forja_ee_cycle_reg, g_forja_ee_short_exits, g_forja_ee_return_stack;
extern std::atomic<bool> g_forja_direct_quads, g_forja_same_addr;
extern bool g_ps4_skip_smc_checks;
extern std::atomic<int> g_forja_sema_mode; // R5900OpcodeImpl.cpp
extern std::atomic<int> g_forja_tid_mode; // ps4/core/OrbisCompatPS4.cpp
extern std::atomic<int> g_forja_vif_una_pasada, g_forja_vif_inner, g_forja_vif_tramos_mode; // Vif1_Dma.cpp, Vif_Transfer.cpp
extern std::atomic<int> g_forja_vif_nocopy_mode; // MTVU.cpp
extern u32 g_forja_parejo_plazo;
extern int g_forja_iop_inline_mode; // x86/iR3000A.cpp
extern std::atomic<int> g_forja_ev_calm; // COP0.cpp
extern int g_forja_hlines_mode, g_forja_ev_long_mode, g_forja_gif_join_mode, g_forja_join_iopwait_mode; // Counters.cpp, R5900.cpp
extern std::atomic<int> g_forja_spu2_batch, g_orbis_vif_fast; // IopCounters.cpp, Vif1_Dma.cpp
extern std::atomic<bool> g_forja_iop_fast, g_forja_vif_breaks_join; // x86/iR3000A.cpp, Vif1_Dma.cpp
extern std::atomic<s32> g_forja_vif1_fuse; // R5900.cpp

void ForjaSemaReinicio(); // R5900OpcodeImpl.cpp
void ForjaTidReinicio(); // ps4/core/OrbisCompatPS4.cpp

namespace ForjaParejo
{
	int g_modo = kNo;
	int g_pedido = 0;
	void (*g_red)(u32 cuadro, const Mando& mio, Mando* puestos) = nullptr;
	void (*g_red_huella)(u32 cuadro, u32 suma) = nullptr;
	std::atomic<bool> g_esperando_red{false};

	bool Marca(const char* archivo) { return !Pedido() && access(archivo, F_OK) == 0; }

	namespace
	{
		using D = PadDualshock2;

		// The whole memory in turns, a part at each frame: all of it every 64 (a second).
		constexpr u32 kTramos = 64;
		constexpr u32 kTramoEE = 0x2000000 / kTramos, kTramoIop = 0x200000 / kTramos, kTramoSpu = 0x200000 / kTramos;

		struct Cabecera
		{
			char marca[8];
			u32 tam_linea, tramos, crc_juego, compilacion, vu1_en_su_hilo;
			Acuerdo acuerdo; // 568 in the app: written at the first frame
			u32 reserva[3];
		};
		static_assert(sizeof(Cabecera) == 64);
		struct Linea
		{
			u32 cuadro, tanda; // tanda: one more at each start of the PS2 or state loaded
			u64 ciclo;
			u32 pc, gpr, cop0, fpu, eventos, contadores;
			u32 iop_regs, iop_cont, spr, vu0, vu1, hw, iop_hw, rtc;
			u32 ee_tramo, iop_tramo, mandos, gs, spu, reinicios;
			u32 coste_us, espera_us; // not compared
		};
		static_assert(sizeof(Linea) == 104);

		std::FILE* s_archivo = nullptr;
		std::FILE* s_detalle = nullptr;
		std::FILE* s_eventos = nullptr;
		Cabecera s_cabecera = {};
		std::vector<char> s_bufer;
		std::vector<Toque> s_guion;
		constexpr u32 kPuestos = 8; // 563 in the app: the PS2's two ports and their multitaps', in Pad::GetPad's order
		Mando s_local[kPuestos];
		u32 s_cuadro = 0, s_tanda = 0;
		u32 s_cuadro_red = 0;
		u32 s_semilla = 0, s_azar_desde = 0, s_azar_puestos = 1; // bit i: the place i plays at random
		u32 s_azar[kPuestos] = {}, s_azar_hasta[kPuestos] = {};
		Mando s_azar_mando[kPuestos];

		u32 Puestos() { return EmuConfig.Pad.MultitapPort0_Enabled || EmuConfig.Pad.MultitapPort1_Enabled ? kPuestos : 2; }

		void Sembrar()
		{
			for (u32 i = 0; i < kPuestos; i++) // the first one's is the 541's
			{
				s_azar[i] = (((s_semilla + i * 7919u) * 2654435761u)) | 1;
				s_azar_hasta[i] = 0;
			}
		}

		// The processor's CRC-32C, three at a time (one takes 3 cycles and another can start at each).
		u32 Crc(const void* datos, size_t n, u64 semilla = 0x464A3031)
		{
			const u64* q = static_cast<const u64*>(datos);
			const size_t k = n / 24;
			u64 a = semilla & 0xffffffffu, b = a ^ 0x9E3779B9u, c = a ^ 0x85EBCA6Bu;
			for (size_t i = 0; i < k; i++)
			{
				a = _mm_crc32_u64(a, q[i]);
				b = _mm_crc32_u64(b, q[i + k]);
				c = _mm_crc32_u64(c, q[i + 2 * k]);
			}
			for (size_t i = 3 * k; i < n / 8; i++)
				a = _mm_crc32_u64(a, q[i]);
			return static_cast<u32>(_mm_crc32_u64(_mm_crc32_u64(a, b), c));
		}

		void Aplicar(u32 puerto, const Mando& m)
		{
			PadBase* const pad = Pad::GetPad(static_cast<u8>(puerto));
			if (!pad)
				return;
			for (u32 i = 0; i < 16; i++)
			{
				const bool si = (m.botones >> i) & 1;
				const u8 fuerza = i == D::PAD_L2 ? m.l2 : i == D::PAD_R2 ? m.r2 : si ? 255 : 0;
				pad->SetRawPressureButton(i, {si, fuerza});
			}
			pad->SetRawAnalogs({m.lx, m.ly}, {m.rx, m.ry});
		}

		u32 Siguiente(u32& azar)
		{
			azar ^= azar << 13;
			azar ^= azar >> 17;
			azar ^= azar << 5;
			return azar;
		}

		Mando DelGuion(u32 puerto, u32 cuadro)
		{
			Mando m;
			if (((s_azar_puestos >> puerto) & 1) && s_semilla && cuadro >= s_azar_desde)
			{
				Mando& suyo = s_azar_mando[puerto];
				if (cuadro >= s_azar_hasta[puerto])
				{
					s_azar_hasta[puerto] = cuadro + 8 + Siguiente(s_azar[puerto]) % 50;
					const u32 a = Siguiente(s_azar[puerto]);
					suyo = {};
					suyo.lx = static_cast<u8>(a);
					suyo.ly = static_cast<u8>(a >> 8);
					suyo.botones = static_cast<u16>((a >> 16) & 0xFFFF);
					suyo.botones &= static_cast<u16>(~((1u << D::PAD_START) | (1u << D::PAD_SELECT)));
					suyo.l2 = (suyo.botones & (1u << D::PAD_L2)) ? 255 : 0;
					suyo.r2 = (suyo.botones & (1u << D::PAD_R2)) ? 255 : 0;
				}
				m = suyo;
			}
			for (const Toque& t : s_guion)
			{
				if (t.puerto != puerto || cuadro < t.desde || cuadro >= t.hasta)
					continue;
				if (t.tipo == Toque::kBoton)
				{
					m.botones |= static_cast<u16>(1u << t.boton);
					if (t.boton == D::PAD_L2)
						m.l2 = 255;
					if (t.boton == D::PAD_R2)
						m.r2 = 255;
				}
				else if (t.tipo == Toque::kIzquierda)
				{
					m.lx = t.x;
					m.ly = t.y;
				}
				else
				{
					m.rx = t.x;
					m.ry = t.y;
				}
			}
			return m;
		}

		void Huellas(const Mando* m, u32 puestos, u32 espera_us)
		{
			if (!s_archivo)
				return;
			const u64 t0 = GetCPUTicks();
			Linea l = {};
			const u32 k = s_cuadro % kTramos;
			l.cuadro = s_cuadro;
			l.tanda = s_tanda;
			l.ciclo = cpuRegs.cycle;
			l.pc = cpuRegs.pc;
			l.gpr = Crc(&cpuRegs.GPR, sizeof(cpuRegs.GPR) + 32); // with HI and LO, next to them
			l.cop0 = Crc(&cpuRegs.CP0, sizeof(cpuRegs.CP0), cpuRegs.sa);
			l.fpu = Crc(fpuRegs.fpr, sizeof(fpuRegs.fpr), fpuRegs.ACC.UL);
			l.eventos = Crc(cpuRegs.sCycle, sizeof(cpuRegs.sCycle), Crc(cpuRegs.eCycle, sizeof(cpuRegs.eCycle), cpuRegs.interrupt));
			u64 c = 0;
			for (const Counter& p : counters)
				c = _mm_crc32_u64(_mm_crc32_u64(_mm_crc32_u64(_mm_crc32_u64(c, p.count), p.modeval), p.target), p.startCycle);
			l.contadores = static_cast<u32>(c);
			l.iop_regs = Crc(&psxRegs.GPR, sizeof(psxRegs.GPR) / 8 * 8, psxRegs.pc ^ static_cast<u32>(psxRegs.cycle) ^ psxRegs.interrupt);
			c = 0;
			for (const psxCounter& p : psxCounters)
				c = _mm_crc32_u64(_mm_crc32_u64(_mm_crc32_u64(c, p.count), p.target), p.startCycle);
			l.iop_cont = static_cast<u32>(c);
			l.spr = Crc(eeMem->Scratch, 0x4000);
			l.vu0 = Crc(vuRegs[0].Mem, 0x1000, Crc(vuRegs[0].Micro, 0x1000, Crc(&vuRegs[0], 1024))); // VF and VI are first
			// With the VU1 in its own thread its memory isn't still, and waiting for it here would make this run another one: only what
			// it leaves in the EE is seen then.
			l.vu1 = THREAD_VU1 ? 0 : Crc(vuRegs[1].Mem, 0x4000, Crc(vuRegs[1].Micro, 0x4000));
			l.hw = Crc(eeHw, sizeof(eeHw));
			l.iop_hw = Crc(iopHw, sizeof(iopHw));
			c = 0;
			std::memcpy(&c, &cdvd.RTC, sizeof(c) < sizeof(cdvd.RTC) ? sizeof(c) : sizeof(cdvd.RTC));
			l.rtc = static_cast<u32>(_mm_crc32_u64(0, c));
			l.ee_tramo = Crc(eeMem->Main + k * kTramoEE, kTramoEE);
			l.iop_tramo = Crc(iopMem->Main + k * kTramoIop, kTramoIop);
			// 563: with a multitap, and which place the game has chosen in each one.
			const u32 elegidos = puestos <= 2 ? 0 : g_MultitapArr[0].GetPadSlot() | (g_MultitapArr[1].GetPadSlot() << 4);
			l.mandos = Crc(m, sizeof(Mando) * puestos, 0x464A3031u ^ (elegidos << 8));
			l.gs = GSCSRr;
			l.spu = Crc(reinterpret_cast<const u8*>(_spu2mem) + k * kTramoSpu, kTramoSpu, Crc(spu2regs, 0x800));
			l.reinicios = &g_orbis_rec_full_resets ? g_orbis_rec_full_resets.load(std::memory_order_relaxed) : 0;
			l.espera_us = espera_us;
			l.coste_us = static_cast<u32>((GetCPUTicks() - t0) * 1000000ull / GetTickFrequency());
			std::fwrite(&l, sizeof(l), 1, s_archivo);
			if (s_eventos)
			{
				const bool dentro = s_cuadro >= g_eventos_desde && s_cuadro < g_eventos_desde + 140;
				if (dentro)
					Anota(0x10000u + s_cuadro);
				else if (g_anota)
					Anota(~0u);
				g_anota = dentro;
			}
			if (s_detalle) // 1 + 32 + 32 + 4 * 4 + 6 values of 64 bits
			{
				u64 v[87] = {static_cast<u64>(s_tanda) << 32 | s_cuadro};
				u32 n = 1;
				for (u32 i = 0; i < 32; i++)
					v[n++] = cpuRegs.sCycle[i], v[n++] = cpuRegs.eCycle[i];
				for (const Counter& p : counters)
					v[n++] = p.count, v[n++] = p.modeval, v[n++] = p.target, v[n++] = p.startCycle;
				v[n++] = cpuRegs.interrupt, v[n++] = cpuRegs.cycle, v[n++] = cpuRegs.nextEventCycle, v[n++] = cpuRegs.lastEventCycle;
				v[n++] = nextStartCounter, v[n++] = static_cast<u64>(static_cast<s64>(nextDeltaCounter));
				std::fwrite(v, sizeof(v), 1, s_detalle);
			}
			if (s_cuadro % 600 == 599)
				std::fflush(s_archivo);
		}

		// 569 in the app: a part of the game at one frame, small: once a second it goes to the others.
		u32 Resumen(u32 cuadro)
		{
			const u32 k = (cuadro / 60) % kTramos;
			u32 c = Crc(&cpuRegs.GPR, sizeof(cpuRegs.GPR) + 32, cpuRegs.pc);
			c = static_cast<u32>(_mm_crc32_u64(c, cpuRegs.cycle));
			c = Crc(fpuRegs.fpr, sizeof(fpuRegs.fpr), c);
			c = Crc(&psxRegs.GPR, sizeof(psxRegs.GPR) / 8 * 8, c ^ psxRegs.pc);
			c = Crc(eeMem->Scratch, 0x4000, c);
			c = Crc(eeMem->Main + k * kTramoEE, kTramoEE, c);
			return Crc(iopMem->Main + k * kTramoIop, kTramoIop, c);
		}
	} // namespace

	u32 Suma(const void* datos, size_t n) { return Crc(datos, n); }

	Mando Escrito(u32 puesto, u32 cuadro) { return DelGuion(std::min(puesto, kPuestos - 1), cuadro); }

	u32 Procesador(bool anota)
	{
		const u32 cpu[] = {EmuConfig.Cpu.bitset, EmuConfig.Cpu.Recompiler.bitset, EmuConfig.Cpu.FPUFPCR.bitmask, EmuConfig.Cpu.FPUDivFPCR.bitmask,
			EmuConfig.Cpu.VU0FPCR.bitmask, EmuConfig.Cpu.VU1FPCR.bitmask, EmuConfig.Gamefixes.bitset, EmuConfig.Speedhacks.bitset,
			static_cast<u32>(EmuConfig.Speedhacks.EECycleRate), static_cast<u32>(EmuConfig.Speedhacks.EECycleSkip),
			static_cast<u32>(EmuConfig.Speedhacks.EECycleSkipQuarters), static_cast<u32>(EmuConfig.Speedhacks.EECycleSkipAuto),
			// 569: Forja's own, the ones that decide where a block ends, what a call costs or in which order something is read
			static_cast<u32>(g_forja_ee_trace.load()), g_forja_ee_esperas.load(), g_forja_ee_cycle_reg.load(), g_forja_ee_short_exits.load(),
			g_forja_ee_return_stack.load(), g_forja_direct_quads.load(), g_forja_same_addr.load(), static_cast<u32>(g_forja_hand_functions.load()),
			static_cast<u32>(g_forja_fast_add.load()), static_cast<u32>(g_forja_full_short.load()), static_cast<u32>(g_forja_sema_mode.load()),
			static_cast<u32>(g_forja_tid_mode.load()), static_cast<u32>(g_forja_vif_una_pasada.load()), static_cast<u32>(g_forja_vif_inner.load()),
			static_cast<u32>(g_forja_vif_tramos_mode.load()), static_cast<u32>(g_forja_vif_nocopy_mode.load()),
			static_cast<u32>(g_forja_iop_inline_mode), g_ps4_skip_smc_checks, static_cast<u32>(g_forja_loose_code.load()), THREAD_VU1,
			static_cast<u32>(EmuConfig.Pad.MultitapPort0_Enabled), static_cast<u32>(EmuConfig.Pad.MultitapPort1_Enabled), g_forja_parejo_plazo,
			// 704: the ones of the events, the IOP and the sound. The PC's bench played 1800 frames of Bully as the PS4 only once it had them the same
			g_forja_spr_libre, static_cast<u32>(g_forja_ev_calm.load()), static_cast<u32>(g_forja_hlines_mode), static_cast<u32>(g_forja_ev_long_mode),
			static_cast<u32>(g_forja_iop_batch), static_cast<u32>(g_forja_spu2_batch.load()), g_forja_iop_fast.load(),
			static_cast<u32>(g_orbis_vif_fast.load()), static_cast<u32>(g_forja_vif1_fuse.load()), g_forja_vif_breaks_join.load(),
			static_cast<u32>(g_forja_gif_join_mode), static_cast<u32>(g_forja_join_iopwait_mode), g_ps4_ipu_feed, g_ps4_ipu0_burst, g_ps4_ipu_csc_reuse};
		if (anota) // 701 in the app: two consoles that don't agree say which value it is
		{
			std::string lista;
			for (const u32 v : cpu)
				lista += fmt::format(" {:x}", v);
			ProbeLog("Parejo (701): what the settings' sum is made of:%s\n", lista.c_str());
		}
		return Crc(cpu, sizeof(cpu));
	}

	Acuerdo Acordar()
	{
		Acuerdo a;
		a.procesador = Procesador();
		a.bios = BiosRom.empty() ? 0 : Crc(BiosRom.data(), BiosRom.size());
		const u64 tamano = (static_cast<u64>(cdvd.DiscType) << 32) | cdvd.MaxSector;
		a.disco = Crc(&tamano, sizeof(tamano));
		alignas(8) static u8 sector[2352];
		for (u32 i = 16; i < 24; i++) // the volume's description: who made it, when and how long it is
			if (CDVD && CDVD->readSector(sector, i, CDVD_MODE_2048) == 0)
				a.disco = Crc(sector, 2048, a.disco);
		a.traductor = (CHECK_FASTMEM ? 1 : 0) | (g_forja_fastmem_guards ? 2 : 0) | (ForjaDirectQuadsOn() ? 4 : 0) |
			(std::abs(reinterpret_cast<sptr>(SysMemory::GetEERec()) - reinterpret_cast<sptr>(&g_modo)) < 0x70000000 ? 8 : 0);
		a.idioma = static_cast<u32>(g_orbis_ps2_language);
		a.tarjeta = FileMcd_Suma(0);
		return a;
	}

	Acuerdo Empezar()
	{
		if (!On())
			return {};
		const Acuerdo a = s_cabecera.acuerdo = Acordar();
		Procesador(true);
		s_cabecera.vu1_en_su_hilo = THREAD_VU1 ? 1 : 0;
		ProbeLog("Parejo (568): settings %08x, BIOS %08x, disc %08x, translator %x, language %d, card %08x, the VU1 %s\n", a.procesador, a.bios, a.disco,
			a.traductor, static_cast<int>(a.idioma), a.tarjeta, THREAD_VU1 ? "in its own thread" : "in the EE's");
		if (!s_archivo)
			return a;
		std::fseek(s_archivo, 0, SEEK_SET);
		std::fwrite(&s_cabecera, sizeof(s_cabecera), 1, s_archivo);
		std::fseek(s_archivo, 0, SEEK_END);
		return a;
	}

	void Cuadro()
	{
		if (!On())
			return;
		Mando m[kPuestos];
		const u32 puestos = Puestos();
		if (g_modo == kEnLinea && g_red)
		{
			const u64 t0 = GetCPUTicks();
			g_red(s_cuadro_red, s_local[0], m);
			const u32 espera_us = static_cast<u32>((GetCPUTicks() - t0) * 1000000ull / GetTickFrequency());
			for (u32 i = 0; i < puestos; i++)
				Aplicar(i, m[i]);
			if (s_cuadro_red % 60 == 0 && s_cuadro_red != 0 && g_red_huella)
				g_red_huella(s_cuadro_red, Resumen(s_cuadro_red));
			Huellas(m, puestos, espera_us);
			s_cuadro_red++;
			s_cuadro++;
			return;
		}
		for (u32 i = 0; i < puestos; i++)
		{
			m[i] = DelGuion(i, s_cuadro);
			Aplicar(i, m[i]);
		}
		Huellas(m, puestos, 0);
		s_cuadro++;
	}

	void Local(u32 puerto, const Mando& mando)
	{
		if (puerto < kPuestos)
			s_local[puerto] = mando;
	}

	void Guion(const Toque& toque) { s_guion.push_back(toque); }

	void Azar(u32 semilla, u32 desde, u32 puestos)
	{
		s_semilla = semilla;
		s_azar_desde = desde;
		s_azar_puestos = puestos;
		Sembrar();
	}

	u32 Cuadros() { return s_cuadro; }

	void Desde(u32 cuadro)
	{
		s_cuadro_red = cuadro;
		for (u32 i = 0; i < kPuestos; i++)
			Aplicar(i, {});
	}

	u32 Todo()
	{
		u32 c[12], n = 0;
		c[n++] = Crc(&cpuRegs.GPR, sizeof(cpuRegs.GPR) + 32, cpuRegs.pc); // with HI and LO, next to them
		c[n++] = Crc(&cpuRegs.CP0, sizeof(cpuRegs.CP0), cpuRegs.cycle);
		c[n++] = Crc(fpuRegs.fpr, sizeof(fpuRegs.fpr), fpuRegs.ACC.UL);
		c[n++] = Crc(&psxRegs.GPR, sizeof(psxRegs.GPR) / 8 * 8, psxRegs.pc ^ static_cast<u32>(psxRegs.cycle));
		c[n++] = Crc(eeMem->Main, 0x2000000, Crc(eeMem->Scratch, 0x4000));
		c[n++] = Crc(eeHw, sizeof(eeHw));
		c[n++] = Crc(iopMem->Main, 0x200000);
		c[n++] = Crc(iopHw, sizeof(iopHw));
		c[n++] = Crc(_spu2mem, 0x200000, Crc(spu2regs, 0x800));
		c[n++] = Crc(vuRegs[0].Mem, 0x1000, Crc(vuRegs[0].Micro, 0x1000, Crc(&vuRegs[0], 1024)));
		c[n++] = Crc(vuRegs[1].Mem, 0x4000, Crc(vuRegs[1].Micro, 0x4000));
		c[n++] = FileMcd_Suma(0);
		// 704 in the app: the settings aren't here any more. A game changes some of them as it goes (what its profile says for a part of it) and a point
		// doesn't carry them: each console's were agreed when it came in (Acordar).
		const u32 todo = std::max(Crc(c, sizeof(c)), 1u);
		ProbeLog("Parejo (704): the whole PS2 %08x: EE %08x %08x %08x, IOP %08x, memory %08x, hw %08x, IOP's %08x %08x, sound %08x, VU %08x %08x, card %08x; settings %08x\n",
			todo, c[0], c[1], c[2], c[3], c[4], c[5], c[6], c[7], c[8], c[9], c[10], c[11], Procesador());
		return todo;
	}

	void Reinicio()
	{
		if (!On())
			return;
		s_cuadro = 0;
		s_tanda++;
		Sembrar();
		ForjaSemaReinicio();
		ForjaTidReinicio();
	}

	bool g_detalle = false;
	u32 g_eventos_desde = 0;
	bool g_anota = false;

	void Anota(u32 donde)
	{
		static u64 s_bloque[4096 * 4];
		static u32 s_n = 0;
		if (donde != ~0u)
		{
			u64* const v = &s_bloque[s_n * 4];
			v[0] = cpuRegs.cycle;
			v[1] = (static_cast<u64>(donde) << 32) | cpuRegs.pc;
			v[2] = (static_cast<u64>(cpuRegs.interrupt) << 32) | Crc(&cpuRegs.GPR, sizeof(cpuRegs.GPR) + 32);
			v[3] = (static_cast<u64>(static_cast<u32>(psxRegs.cycle)) << 32) | psxRegs.pc;
			if (++s_n < 4096)
				return;
		}
		if (s_eventos)
			std::fwrite(s_bloque, 32, s_n, s_eventos);
		s_n = 0;
	}

	void Preparar(int modo, const char* registro, u32 crc_juego, u32 compilacion)
	{
		Cerrar();
		g_modo = modo;
		s_cuadro = s_tanda = s_cuadro_red = 0;
		s_semilla = 0;
		if (modo == kNo || !registro)
			return;
		s_archivo = std::fopen(registro, "wb");
		ProbeLog("Parejo (541): mode %d, checksums in %s%s\n", modo, registro, s_archivo ? "" : " (it could not be made)");
		if (!s_archivo)
			return;
		if (g_detalle)
			s_detalle = std::fopen((std::string(registro) + ".det").c_str(), "wb");
		if (g_eventos_desde > 1)
			s_eventos = std::fopen((std::string(registro) + ".eve").c_str(), "wb");
		s_bufer.resize(256 * 1024);
		std::setvbuf(s_archivo, s_bufer.data(), _IOFBF, s_bufer.size());
		s_cabecera = {{'F', 'J', 'P', 'A', 'R', 'E', 'J', '1'}, sizeof(Linea), kTramos, crc_juego, compilacion, 0, {}, {}};
		std::fwrite(&s_cabecera, sizeof(s_cabecera), 1, s_archivo);
	}

	void Cerrar()
	{
		if (s_archivo)
			std::fclose(s_archivo);
		s_archivo = nullptr;
		if (s_detalle)
			std::fclose(s_detalle);
		s_detalle = nullptr;
		if (s_eventos)
			std::fclose(s_eventos);
		s_eventos = nullptr;
		g_anota = false;
		s_guion.clear();
		g_modo = kNo;
	}

	std::string g_tarjeta;
	s64 g_fecha = 0;

	void Ajustes(SettingsInterface& si, const std::string& serial)
	{
		if (!On())
			return;
		// What the CPU's clock, another thread or a measurement decides, and what each console has of its own.
		// 542: what the game's entry in the GameDB asks for stays: some don't start without it.
		int ritmo = 0;
		bool instantaneo = true, vu1_en_su_hilo = true;
		if (const GameDatabaseSchema::GameEntry* const juego = GameDatabase::findGame(serial))
			for (const auto& [cual, valor] : juego->speedHacks)
			{
				if (cual == SpeedHack::EECycleRate)
					ritmo = valor;
				else if (cual == SpeedHack::InstantVU1)
					instantaneo = valor != 0;
				else if (cual == SpeedHack::MTVU)
					vu1_en_su_hilo = valor != 0;
			}
		for (const char* const clave : {"EECycleSkip", "EECycleSkipQuarters", "EECycleSkipAuto"})
			si.SetIntValue("EmuCore/Speedhacks", clave, 0);
		si.SetIntValue("EmuCore/Speedhacks", "EECycleRate", ritmo);
		si.SetBoolValue("EmuCore/Speedhacks", "vu1Instant", instantaneo);
		// Off until the 566: the VU1's SIGNAL, FINISH and LABEL reached the EE when its thread got there. Since the 567 they come at the same
		// cycle in every console (VU_Thread::ParejoAtender).
		si.SetBoolValue("EmuCore/Speedhacks", "vuThread", vu1_en_su_hilo);
		si.SetBoolValue("MemoryCards", "Slot1_Enable", !g_tarjeta.empty());
		if (!g_tarjeta.empty())
			si.SetStringValue("MemoryCards", "Slot1_Filename", g_tarjeta.c_str());
		si.SetBoolValue("MemoryCards", "Slot2_Enable", false);
		si.SetBoolValue("EmuCore/Speedhacks", "fastCDVD", false);
		si.SetBoolValue("EmuCore/CPU", "ExtraMemory", false); // 626
		si.SetBoolValue("EmuCore", "HostFs", false); // 671: a game doesn't read this console's files, and less if its state came from another one
		si.SetIntValue("EmuCore/GS", "HWDownloadMode", static_cast<int>(GSHardwareDownloadMode::NoReadbacks));
		si.SetBoolValue("DEV9/Eth", "EthEnable", false);
		si.SetBoolValue("EmuCore", "EnableCheats", false);
		si.SetBoolValue("EmuCore", "EnableWideScreenPatches", false);
		si.SetBoolValue("EmuCore", "EnableNoInterlacingPatches", false);
		si.RemoveSection("Patches"); // the player's; the GameDB's stay
	}

	int RitmoDelJuego(const std::string& serial)
	{
		if (const GameDatabaseSchema::GameEntry* const juego = GameDatabase::findGame(serial))
			for (const auto& [cual, valor] : juego->speedHacks)
				if (cual == SpeedHack::EECycleRate)
					return valor;
		return 0;
	}

	std::atomic<bool> g_speedrun{false};
	bool AjustesSpeedrun(SettingsInterface& si, const std::string& serial)
	{
		int modo = 0;
		const bool on = !On() && si.GetIntValue("Forja", "Crono", &modo) && modo == 2;
		g_speedrun.store(on, std::memory_order_relaxed);
		if (!on)
			return false;
		for (const char* const clave : {"EECycleSkip", "EECycleSkipQuarters", "EECycleSkipAuto"})
			si.SetIntValue("EmuCore/Speedhacks", clave, 0);
		si.SetIntValue("EmuCore/Speedhacks", "EECycleRate", RitmoDelJuego(serial)); // as above: some games need it to start
		si.SetBoolValue("EmuCore/Speedhacks", "fastCDVD", false);
		si.SetBoolValue("EmuCore/CPU", "ExtraMemory", false);
		si.SetBoolValue("EmuCore", "EnableCheats", false);
		si.SetBoolValue("EmuCore", "EnableWideScreenPatches", false);
		si.SetBoolValue("EmuCore", "EnableNoInterlacingPatches", false);
		si.SetFloatValue("Framerate", "NominalScalar", 1.0f);
		si.SetBoolValue("EmuCore/GS", "SyncToHostRefreshRate", false); // up to 5 % faster
		si.RemoveSection("Patches");
		return true;
	}
} // namespace ForjaParejo
