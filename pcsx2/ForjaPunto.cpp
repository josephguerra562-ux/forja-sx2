// SPDX-License-Identifier: GPL-3.0+
// Forja SX2 (670 in the app), "Punto común": see ForjaPunto.h.
#include "ForjaPunto.h"

#include "Common.h"
#include "ForjaIopThread.h"
#include "ForjaParejo.h"
#include "Gif.h"
#include "Gif_Unit.h"
#include "IopMem.h"
#include "MTGS.h"
#include "MTVU.h"
#include "R3000A.h"
#include "SaveState.h"
#include "Sif.h"
#include "VMManager.h"
#include "VUmicro.h"
#include "Vif_Dma.h"
#include "CDVD/CDVD.h"
#include "CDVD/Ps1CD.h"
#include "IPU/IPU.h"
#include "IPU/IPU_Fifo.h"
#include "IPU/IPU_MultiISA.h"
#include "SIO/Memcard/MemoryCardFile.h"
#include "SIO/Multitap/MultitapProtocol.h"
#include "SIO/Pad/Pad.h"
#include "SIO/Pad/PadBase.h"
#include "SIO/Sio.h"
#include "SIO/Sio0.h"
#include "SIO/Sio2.h"
#include "SPU2/defs.h"
#include "common/Error.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <vector>

extern void ProbeLog(const char* format, ...);

namespace ForjaPunto
{
	bool g_cargando = false, g_con_tarjeta = false;

	namespace
	{
		constexpr char kMarca[8] = {'F', 'J', 'P', 'U', 'N', 'T', 'O', '1'};
		constexpr size_t kMaximo = 160u << 20; // ForjaEnvio::Tope's

		struct Cola // at the end of the state's file, that SaveState.cpp doesn't read
		{
			char marca[8];
			u32 compilacion, cuadro, crc, suma; // suma: of all that is before
			u64 bytes; // ditto
			char serie[16];
			struct // mcds, that a state doesn't keep: a game can be halfway through a sector
			{
				u32 sector, transfer, eject;
				u8 term, msb, lsb, flag;
			} card[2][4];
		};
		static_assert(sizeof(Cola) == 176);

		Cola MiCola(u32 compilacion, u32 cuadro)
		{
			Cola c = {};
			for (u32 i = 0; i < 8; i++)
			{
				const _mcd& m = mcds[i / 4][i % 4];
				c.card[i / 4][i % 4] = {m.sectorAddr, m.transferAddr, static_cast<u32>(m.autoEjectTicks), m.term, m.msb, m.lsb, static_cast<u8>(m.FLAG | (m.goodSector ? 0x80 : 0))};
			}
			std::memcpy(c.marca, kMarca, sizeof(c.marca));
			c.compilacion = compilacion;
			c.cuadro = cuadro;
			c.crc = VMManager::GetDiscCRC();
			std::strncpy(c.serie, VMManager::GetDiscSerial().c_str(), sizeof(c.serie) - 1);
			return c;
		}

		bool Lee(const std::string& archivo, std::vector<u8>& d)
		{
			std::FILE* const f = std::fopen(archivo.c_str(), "rb");
			if (!f)
				return false;
			std::fseek(f, 0, SEEK_END);
			const long n = std::ftell(f);
			std::fseek(f, 0, SEEK_SET);
			bool bien = n > static_cast<long>(sizeof(Cola)) && static_cast<size_t>(n) <= kMaximo;
			if (bien)
			{
				d.resize(static_cast<size_t>(n));
				bien = std::fread(d.data(), 1, d.size(), f) == d.size();
			}
			std::fclose(f);
			return bien;
		}

		bool Entre(s64 v, s64 menos, s64 mas) { return v >= menos && v <= mas; }
	} // namespace

	std::string Hacer(const std::string& archivo, u32 compilacion, u32 cuadro)
	{
		if (EmuConfig.Cpu.ExtraMemory)
			return "the PS2 has 128 MB in this game, and in a room it has 32";
		if (MemcardBusy::WritingNow())
			return kAMedias; // the card's file isn't up to date: half a second after the last write it is, and not the five of any other state
		ForjaIop::Juntar(ForjaIop::kOtros);
		FileMcd_FlushNow("punto comun"); // the card goes with it
		// What the VU1 owes the game: a saved state keeps it where its thread leaves it, and "Parejo" doesn't look there.
		if (THREAD_VU1)
			vu1Thread.ForjaAlDia();
		else if (VU0.VI[REG_VPU_STAT].UL & 0x100)
			vu1Finish(false); // the others have the VU1 in a thread: a program isn't left halfway there
		MTGS::WaitGS(false);
		if (g_orbis_gif_fake.count[GIF_PATH_1] != 0 || gifUnit.gifPath[GIF_PATH_1].GetPendingGSPackets() != 0)
			return kAMedias; // what the VU1 drew waits for its turn, and a state doesn't have it: whoever loaded it would wait for ever
		std::string mal;
		g_con_tarjeta = true;
		VMManager::SaveState(archivo.c_str(), false, false, [&mal](const std::string& por_que) { mal = por_que.empty() ? "?" : por_que; });
		g_con_tarjeta = false;
		std::vector<u8> d;
		if (mal.empty() && !Lee(archivo, d))
			mal = "the file isn't there";
		if (mal.empty())
		{
			Cola c = MiCola(compilacion, cuadro);
			c.bytes = d.size();
			c.suma = ForjaParejo::Suma(d.data(), d.size());
			std::FILE* const f = std::fopen(archivo.c_str(), "ab");
			if (!f || std::fwrite(&c, sizeof(c), 1, f) != 1)
				mal = "no room";
			if (f && std::fclose(f) != 0)
				mal = "no room";
		}
		if (!mal.empty())
			std::remove(archivo.c_str());
		else
			ProbeLog("Punto comun (670 in the app): made at frame %u, %u KB, sum %08x\n", cuadro, static_cast<u32>(d.size() >> 10), ForjaParejo::Suma(d.data(), d.size()));
		return mal;
	}

	std::string Cargar(const std::string& archivo, u32 compilacion, u32 cuadro)
	{
		std::vector<u8> d;
		if (!Lee(archivo, d))
			return "the file isn't there, or its size can't be";
		Cola c, mia = MiCola(compilacion, cuadro);
		std::memcpy(&c, d.data() + d.size() - sizeof(c), sizeof(c));
		d.resize(d.size() - sizeof(c));
		if (std::memcmp(c.marca, mia.marca, sizeof(c.marca)) != 0 || c.bytes != d.size() || c.suma != ForjaParejo::Suma(d.data(), d.size()))
			return "it isn't whole";
		if (c.compilacion != mia.compilacion)
			return "it's of another version";
		if (c.crc != mia.crc || std::memcmp(c.serie, mia.serie, sizeof(c.serie)) != 0)
			return "it's of another game";
		if (c.cuadro != mia.cuadro)
			return "it's of another frame";
		Error error;
		if (!SaveState_ForjaRevisa(d, &error))
			return error.GetDescription();
		d = {};
		for (u32 i = 0; i < 8; i++) // before the state: it takes out a card that isn't the one it was made with
		{
			_mcd& m = mcds[i / 4][i % 4];
			const auto& s = c.card[i / 4][i % 4];
			m.sectorAddr = s.sector;
			m.transferAddr = s.transfer;
			m.autoEjectTicks = std::min<u32>(s.eject, 60);
			m.term = s.term;
			m.msb = s.msb;
			m.lsb = s.lsb;
			m.FLAG = s.flag & 0x7f;
			m.goodSector = s.flag & 0x80;
		}
		g_cargando = g_con_tarjeta = true;
		const bool bien = VMManager::LoadState(archivo.c_str(), &error);
		g_cargando = g_con_tarjeta = false;
		if (!bien)
			return error.GetDescription().empty() ? "it can't be loaded" : error.GetDescription();
		ProbeLog("Punto comun (670 in the app): loaded, frame %u, sum %08x\n", cuadro, c.suma);
		return {};
	}

	// Only what is used as it comes. The rest are values of the PS2, and a game can put any there.
	const char* Torcido()
	{
		if (!Cerca(EEoCycle, cpuRegs.cycle) || !Entre(EEsCycle, -40'000'000, 40'000'000) || !Entre(psxRegs.iopCycleEE, -40'000'000, 40'000'000) ||
			!Cerca(psxNextStartCounter, psxRegs.cycle))
			return "the clocks";
		if (cachedTlbs.count > 48)
			return "the TLB";
		for (const _sif* const s : {&sif0, &sif1})
			if (!Entre(s->fifo.readPos, 0, FIFO_SIF_W - 1) || !Entre(s->fifo.writePos, 0, FIFO_SIF_W - 1) || !Entre(s->fifo.size, 0, FIFO_SIF_W))
				return "the SIF";
		for (const u32 waiting : g_orbis_gif_fake.count)
			if (waiting != 0)
				return "the VU1's drawing"; // Hacer's kAMedias
		if (gif_fifo.fifoSize > 16)
			return "the GIF's FIFO";
		for (const vifStruct* const v : {&vif0, &vif1})
		{
			const int orden = v->cmd & 0x7f;
			const u32 hasta = orden == 0x4a ? (v == &vif1 ? 0x4000 : 0x1000) : orden == 0x30 || orden == 0x31 ? 4 : ~0u; // MPG; STROW and STCOL
			if (v->tag.addr > hasta || v->tag.size > 0x40000 || v->vifpacketsize > 0x40000 || v->irqoffset.value > 0x40000 || v->usn > 1)
				return "the VIF";
		}
		for (const int p : {ipu_fifo.in.readpos, ipu_fifo.in.writepos, ipu_fifo.out.readpos, ipu_fifo.out.writepos})
			if (!Entre(p, 0, 31) || (p & 3))
				return "the IPU's FIFO";
		constexpr uint kMacro = (sizeof(macroblock_8) + sizeof(macroblock_16) + sizeof(macroblock_rgb32) + sizeof(macroblock_rgb16)) / 16;
		if (g_BP.BP > 128 || g_BP.FP > 2 || g_BP.IFC > 8 || decoder.ipu0_idx > kMacro || decoder.ipu0_data > kMacro - decoder.ipu0_idx)
			return "the IPU";
		if (!Entre(ipu_cmd.index, 0, 2048) || !Entre(ipu_cmd.pos[0], 0, 128))
			return "the IPU's order";
		for (int i = 1; i < 6; i++)
			if (!Entre(ipu_cmd.pos[i], 0, 64))
				return "the IPU's order";

		if (cdvd.NCMDParamCnt > 16 || cdvd.NCMDParamPos > 16 || cdvd.SCMDParamCnt > 16 || cdvd.SCMDParamPos > 16 || cdvd.SCMDResultCnt > 16 ||
			cdvd.SCMDResultPos > 16 || !Entre(cdvd.mg_size, 0, sizeof(cdvd.mg_buffer)) || !Entre(cdvd.mg_maxsize, 0, sizeof(cdvd.mg_buffer)) ||
			!Entre(cdvd.BlockSize, 0, 2352))
			return "the DVD";
		if (cdr.ParamP > 8 || cdr.ParamC > 8 || cdr.ResultP > 8 || cdr.ResultC > 8)
			return "the CD";
		cdr.pTransfer = cdr.Transfer; // a PS1 disc's; the file has an address of the console that made it

		if (g_Sio0.port > 1 || g_Sio0.slot > 3 || g_Sio2.port > 1 || g_Sio2.queuePosition > g_Sio2.CmdQueue.size() || g_Sio2FifoIn.size() > 0x10000 ||
			g_Sio2FifoOut.size() > 0x10000)
			return "the SIO";
		for (MultitapProtocol& m : g_MultitapArr)
			if (m.GetPadSlot() > 3 || m.GetMemcardSlot() > 3)
				return "the multitap";
		if (vu1Thread.vuCycleIdx > 3)
			return "the VU1's count";
		return nullptr;
	}

	bool TorcidoElSonido()
	{
		for (u32 i = 0; i < 2; i++)
		{
			const V_Core& c = Cores[i];
			const u64 iop = reinterpret_cast<u64>(iopPhysMem(0));
			for (const u16* const p : {c.DMAPtr, c.DMARPtr})
				if (p && (reinterpret_cast<u64>(p) < iop || reinterpret_cast<u64>(p) > iop + 0x1fffff))
					return true;
			if (c.Index != i || c.TSA > 0xFFFFF || c.ActiveTSA > 0x100000 || c.IRQA > 0xFFFFF || c.EffectsStartA > 0xFFFFF || c.EffectsEndA > 0xFFFFF ||
				c.RevbSampleBufPos > 63 || (c.InputPosWrite > 0x1FF && c.InputPosWrite != 0xFFFF) || c.InputDataProgress > 0x100000 ||
				c.ReadSize > 0x100000 || c.InputDataLeft > 0x100000 || !Entre(c.DMAICounter, -0x10000000, 0x10000000))
				return true;
			// A transfer halfway doesn't leave the IOP's memory either.
			if (c.DMAPtr && reinterpret_cast<u64>(c.DMAPtr) - iop + (static_cast<u64>(c.ReadSize) + c.InputDataProgress + c.InputDataLeft) * 2 > 0x200000 + 0x1000)
				return true;
			if (c.DMARPtr && reinterpret_cast<u64>(c.DMARPtr) - iop + static_cast<u64>(c.ReadSize) * 2 > 0x200000)
				return true;
			for (const V_Voice& v : c.Voices)
				if (v.NextA > 0xFFFFF || v.LoopStartA > 0xFFFFF || v.StartA > 0xFFFFF || !Entre(v.ADSR.Phase, 0, V_ADSR::ADSR_PHASES - 1) || !Entre(v.SP, 0, 0xFFFFF))
					return true;
		}
		return OutPos >= 0x200;
	}
} // namespace ForjaPunto
