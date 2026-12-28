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
#include "MTVU.h"
#include "R3000A.h"
#include "VUmicro.h"
#include "CDVD/CDVD.h"
#include "SIO/Multitap/MultitapProtocol.h"
#include "SIO/Pad/Pad.h"
#include "SIO/Pad/PadBase.h"
#include "SIO/Pad/PadDualshock2.h"
#include "SPU2/defs.h"
#include "common/HostSys.h"
#include "common/SettingsInterface.h"

#include <atomic>
#include <cstdio>
#include <cstring>
#include <vector>

#include <nmmintrin.h>

extern void ProbeLog(const char* format, ...);
extern std::atomic<unsigned int> g_orbis_rec_full_resets __attribute__((weak)); // x86/ix86-32/iR5900.cpp

namespace ForjaParejo
{
	int g_modo = kNo;

	namespace
	{
		using D = PadDualshock2;

		// The whole memory in turns, a part at each frame: all of it every 64 (a second).
		constexpr u32 kTramos = 64;
		constexpr u32 kTramoEE = 0x2000000 / kTramos, kTramoIop = 0x200000 / kTramos, kTramoSpu = 0x200000 / kTramos;

		struct Cabecera
		{
			char marca[8];
			u32 tam_linea, tramos, crc_juego, compilacion, vu1_en_su_hilo, reserva[9];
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
		std::vector<char> s_bufer;
		std::vector<Toque> s_guion;
		constexpr u32 kPuestos = 8; // 563 in the app: the PS2's two ports and their multitaps', in Pad::GetPad's order
		Mando s_local[kPuestos];
		u32 s_cuadro = 0, s_tanda = 0;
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
			if (s_cuadro % 600 == 599)
				std::fflush(s_archivo);
		}
	} // namespace

	void Cuadro()
	{
		if (!On())
			return;
		Mando m[kPuestos];
		const u32 puestos = Puestos();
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

	void Reinicio()
	{
		if (!On())
			return;
		s_cuadro = 0;
		s_tanda++;
		Sembrar();
	}

	void Preparar(int modo, const char* registro, u32 crc_juego, u32 compilacion)
	{
		Cerrar();
		g_modo = modo;
		s_cuadro = s_tanda = 0;
		s_semilla = 0;
		if (modo == kNo || !registro)
			return;
		s_archivo = std::fopen(registro, "wb");
		ProbeLog("Parejo (541): mode %d, checksums in %s%s\n", modo, registro, s_archivo ? "" : " (it could not be made)");
		if (!s_archivo)
			return;
		s_bufer.resize(256 * 1024);
		std::setvbuf(s_archivo, s_bufer.data(), _IOFBF, s_bufer.size());
		const Cabecera h = {{'F', 'J', 'P', 'A', 'R', 'E', 'J', '1'}, sizeof(Linea), kTramos, crc_juego, compilacion, 0, {}};
		std::fwrite(&h, sizeof(h), 1, s_archivo);
	}

	void Cerrar()
	{
		if (s_archivo)
			std::fclose(s_archivo);
		s_archivo = nullptr;
		s_guion.clear();
		g_modo = kNo;
	}

	void Ajustes(SettingsInterface& si, const std::string& serial)
	{
		if (!On())
			return;
		// What the CPU's clock, another thread or a measurement decides, and what each console has of its own.
		// 542: what the game's entry in the GameDB asks for stays: some don't start without it.
		int ritmo = 0;
		bool instantaneo = true;
		if (const GameDatabaseSchema::GameEntry* const juego = GameDatabase::findGame(serial))
			for (const auto& [cual, valor] : juego->speedHacks)
			{
				if (cual == SpeedHack::EECycleRate)
					ritmo = valor;
				else if (cual == SpeedHack::InstantVU1)
					instantaneo = valor != 0;
			}
		for (const char* const clave : {"EECycleSkip", "EECycleSkipQuarters", "EECycleSkipAuto"})
			si.SetIntValue("EmuCore/Speedhacks", clave, 0);
		si.SetIntValue("EmuCore/Speedhacks", "EECycleRate", ritmo);
		si.SetBoolValue("EmuCore/Speedhacks", "vu1Instant", instantaneo);
		// The VU1's SIGNAL, FINISH and LABEL reach the EE when its thread gets there. The lab's file can turn it on again to measure.
		si.SetBoolValue("EmuCore/Speedhacks", "vuThread", false);
		si.SetBoolValue("MemoryCards", "Slot1_Enable", false);
		si.SetBoolValue("MemoryCards", "Slot2_Enable", false);
		si.SetBoolValue("EmuCore/Speedhacks", "fastCDVD", false);
		si.SetIntValue("EmuCore/GS", "HWDownloadMode", static_cast<int>(GSHardwareDownloadMode::NoReadbacks));
		si.SetBoolValue("DEV9/Eth", "EthEnable", false);
		si.SetBoolValue("EmuCore", "EnableCheats", false);
		si.SetBoolValue("EmuCore", "EnableWideScreenPatches", false);
		si.SetBoolValue("EmuCore", "EnableNoInterlacingPatches", false);
		si.RemoveSection("Patches"); // the player's; the GameDB's stay
	}
} // namespace ForjaParejo
