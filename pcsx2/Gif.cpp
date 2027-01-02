// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#include "Common.h"
#if defined(PCSX2_PS4)
#include "ForjaVifThread.h" // 195 in the app, "VIF en su hilo"
#include "ForjaSinEE.h" // 411 in the app: g_espera_gif
// 620 and 621 in the app, at the end of the file
#include "CDVD/CDVD.h"
#include "Counters.h"
#include "IopHw.h"
#include "IopMem.h"
#include "R3000A.h"
#include "VUmicro.h"
#endif
#include "GS.h"
#include "Gif_Unit.h"
#include "Vif_Dma.h"

// A three-way toggle used to determine if the GIF is stalling (transferring) or done (finished).
// Should be a gifstate_t rather then int, but I don't feel like possibly interfering with savestates right now.


alignas(16) GIF_Fifo gif_fifo;
alignas(16) gifStruct gif;

// 306 in the app, "GIF en menos turnos" (R5900.cpp, ForjaGifMayJoin): set around the GifDMAInt of a step that moved data to the GS.
extern bool g_forja_gif_step;
static bool s_forja_gif_to_gs = false; // WRITERING_DMA's last call sent its data to the GS (not to the FIFO, not blocked)

// 305 in the app: the caller's line goes to the meter of what asks for each event test (206, R5900.cpp), so the GIF's events (Bully:
// ~58,000 a second, all of them "Gif.cpp:30" up to the 304) say which step or wait asked for them.
static __fi void GifDMAInt(int cycles, const char* why_file = __builtin_FILE(), int why_line = __builtin_LINE())
{
	if (dmacRegs.ctrl.MFD == MFD_GIF)
	{
		if (!(cpuRegs.interrupt & (1 << DMAC_MFIFO_GIF)) || cpuRegs.eCycle[DMAC_MFIFO_GIF] < (u32)cycles)
		{
			CPU_INT(DMAC_MFIFO_GIF, cycles, why_file, why_line);
		}
	}
	else if (!(cpuRegs.interrupt & (1 << DMAC_GIF)) || cpuRegs.eCycle[DMAC_GIF] < (u32)cycles)
	{
		CPU_INT(DMAC_GIF, cycles, why_file, why_line);
	}
}
__fi void clearFIFOstuff(bool full)
{
	CSRreg.FIFO = full ? CSR_FIFO_FULL : CSR_FIFO_EMPTY;
}

//I suspect this is GS side which should really be handled by GS which also doesn't current have a fifo, but we can guess from our fifo
static __fi void CalculateFIFOCSR()
{
	if (gifRegs.stat.FQC >= 15)
	{
		CSRreg.FIFO = CSR_FIFO_FULL;
	}
	else if (gifRegs.stat.FQC == 0)
	{
		CSRreg.FIFO = CSR_FIFO_EMPTY;
	}
	else
	{
		CSRreg.FIFO = CSR_FIFO_NORMAL;
	}
}


bool CheckPaths()
{
	// Can't do Path 3, so try dma again later...
	if (!gifUnit.CanDoPath3())
	{
		if (!gifUnit.Path3Masked())
		{
			//DevCon.Warning("Path3 stalled APATH %x PSE %x DIR %x Signal %x", gifRegs.stat.APATH, gifRegs.stat.PSE, gifRegs.stat.DIR, gifUnit.gsSIGNAL.queued);
			GifDMAInt(128);
		}
		return false;
	}
	return true;
}

void GIF_Fifo::init()
{
	std::memset(data, 0, sizeof(data));
	fifoSize = 0;
	gifRegs.stat.FQC = 0;

	gif.gifstate = GIF_STATE_READY;
	gif.gspath3done = true;

	gif.gscycles = 0;
	gif.prevcycles = 0;
	gif.mfifocycles = 0;
}


int GIF_Fifo::write_fifo(u32* pMem, int size)
{
	if (fifoSize == 16)
	{
		//GIF_LOG("GIF FIFO Full");
		return 0;
	}

	const int transferSize = std::min(size, 16 - (int)fifoSize);

	int writePos = fifoSize * 4;

	memcpy(&data[writePos], pMem, transferSize * 16);

	fifoSize += transferSize;

	GIF_LOG("GIF FIFO Adding %d QW to GIF FIFO at offset %d FIFO now contains %d QW", transferSize, writePos, fifoSize);

	gifRegs.stat.FQC = fifoSize;
	CalculateFIFOCSR();

	return transferSize;
}

int GIF_Fifo::read_fifo()
{
	if (!fifoSize || !gifUnit.CanDoPath3())
	{
		gifRegs.stat.FQC = fifoSize;
		CalculateFIFOCSR();
		if (fifoSize)
		{
			GIF_LOG("GIF FIFO Can't read, GIF paused/busy. Waiting");
			GifDMAInt(128);
		}
		return 0;
	}

	const int sizeRead = gifUnit.TransferGSPacketData(GIF_TRANS_DMA, (u8*)&data, fifoSize * 16) / 16; //returns the size actually read

	GIF_LOG("GIF FIFO Read %d QW from FIFO Current Size %d", sizeRead, fifoSize);

	if (sizeRead < (int)fifoSize)
	{
		if (sizeRead > 0)
		{
			const int copyAmount = fifoSize - sizeRead;
			const int readpos = sizeRead * 4;

			for (int i = 0; i < copyAmount; i++)
				CopyQWC(&data[i * 4], &data[readpos + (i * 4)]);

			fifoSize = copyAmount;

			GIF_LOG("GIF FIFO rearranged to now only contain %d QW", fifoSize);
		}
		else
		{
			GIF_LOG("GIF FIFO not read");
		}
	}
	else
	{
		GIF_LOG("GIF FIFO now empty");
		fifoSize = 0;
	}

	gifRegs.stat.FQC = fifoSize;
	CalculateFIFOCSR();

	return sizeRead;
}

void incGifChAddr(u32 qwc)
{
	if (gifch.chcr.STR)
	{
		gifch.madr += qwc * 16;
		gifch.qwc -= qwc;
		hwDmacSrcTadrInc(gifch);
	}
	else
		DevCon.Error("incGifAddr() Error!");
}

__fi void gifCheckPathStatus(bool calledFromGIF)
{
	// If GIF is running on it's own, let it handle its own timing.
	if (calledFromGIF && gifch.chcr.STR)
	{
		if (gif_fifo.fifoSize == 16)
			GifDMAInt(16);
		return;
	}

	// Required for Path3 Masking timing!
	if (gifUnit.gifPath[GIF_PATH_3].state == GIF_PATH_WAIT)
		gifUnit.gifPath[GIF_PATH_3].state = GIF_PATH_IDLE;

	if (gifRegs.stat.APATH == 3)
	{
		gifRegs.stat.APATH = 0;
		gifRegs.stat.OPH = 0;

		if (!calledFromGIF && (gifUnit.gifPath[GIF_PATH_3].state == GIF_PATH_IDLE || gifUnit.gifPath[GIF_PATH_3].state == GIF_PATH_WAIT))
		{
			if (gifUnit.checkPaths(1, 1, 0))
				gifUnit.Execute(false, true);
		}
	}

	// GIF DMA isn't running but VIF might be waiting on PATH3 so resume it here
	if (calledFromGIF && gifUnit.gifPath[GIF_PATH_3].state == GIF_PATH_IDLE)
	{
		if (vif1Regs.stat.VGW || ForjaSinEE::g_espera_gif)
		{
			// Check if VIF is in a cycle or is currently "idle" waiting for GIF to come back.
			if (!(cpuRegs.interrupt & (1 << DMAC_VIF1)) || ForjaSinEE::g_espera_gif) // 411 in the app: its next look was a long way off
				CPU_INT(DMAC_VIF1, 1);
			ForjaSinEE::g_espera_gif = false;

			// Make sure it loops if the GIF packet is empty to prepare for the next packet
			// or end if it was the end of a packet.
			// This must trigger after VIF retriggers as VIf might instantly mask Path3
			if ((!gifUnit.Path3Masked() || gifch.qwc == 0) && (gifch.chcr.STR || gif_fifo.fifoSize))
			{
				GifDMAInt(16);
			}
		}
	}
}

__fi void gifInterrupt()
{
	GIF_LOG("gifInterrupt caught qwc=%d fifo=%d(%d) apath=%d oph=%d state=%d!", gifch.qwc, gifRegs.stat.FQC, gif_fifo.fifoSize, gifRegs.stat.APATH, gifRegs.stat.OPH, gifUnit.gifPath[GIF_PATH_3].state);
	gifCheckPathStatus(false);

	if (gifUnit.gifPath[GIF_PATH_3].state == GIF_PATH_IDLE)
	{
		if (vif1Regs.stat.VGW || ForjaSinEE::g_espera_gif)
		{
			// Check if VIF is in a cycle or is currently "idle" waiting for GIF to come back.
			if (!(cpuRegs.interrupt & (1 << DMAC_VIF1)) || ForjaSinEE::g_espera_gif) // 411 in the app: its next look was a long way off
				CPU_INT(DMAC_VIF1, 1);
			ForjaSinEE::g_espera_gif = false;

			// Make sure it loops if the GIF packet is empty to prepare for the next packet
			// or end if it was the end of a packet.
			// This must trigger after VIF retriggers as VIf might instantly mask Path3
			if (!gifUnit.Path3Masked() || gifch.qwc == 0)
			{
				GifDMAInt(16);
			}
			CPU_SET_DMASTALL(DMAC_GIF, gifUnit.Path3Masked() || !gifUnit.CanDoPath3());
			return;
		}
	}

	if (dmacRegs.ctrl.MFD == MFD_GIF)
	{ // GIF MFIFO
		//Console.WriteLn("GIF MFIFO");
		gifMFIFOInterrupt();
		return;
	}

	if (gifUnit.gsSIGNAL.queued)
	{
		GIF_LOG("Path 3 Paused");
		GifDMAInt(128);
		CPU_SET_DMASTALL(DMAC_GIF, true);
		if (gif_fifo.fifoSize == 16)
			return;
	}

	// If there's something in the FIFO and we can do PATH3, empty the FIFO.
	if (gif_fifo.fifoSize > 0)
	{
		const int readSize = gif_fifo.read_fifo();

		if (readSize)
			GifDMAInt(readSize * BIAS);

		// The following is quite timing sensitive so we need to pause/resume the DMA in these certain scenarios
		// If the DMA is masked/blocked and the fifo is full, no need to run the DMA
		// If we just read from the fifo, we want to loop and not read more DMA
		// If there is no DMA data waiting and the DMA is active, let the DMA progress until there is
		if ((!CheckPaths() && gif_fifo.fifoSize == 16) || readSize)
		{
			CPU_SET_DMASTALL(DMAC_GIF, gifUnit.Path3Masked() || !gifUnit.CanDoPath3());
			return;
		}
	}

	if (!(gifch.chcr.STR))
		return;

	if ((gifch.qwc > 0) || (!gif.gspath3done))
	{
		if (!dmacRegs.ctrl.DMAE)
		{
			Console.Warning("gs dma masked, re-scheduling...");
			// Re-raise the int shortly in the future
			GifDMAInt(64);
			CPU_SET_DMASTALL(DMAC_GIF, true);
			return;
		}
		GIFdma();

		return;
	}

	gif.gscycles = 0;
	gifch.chcr.STR = false;
	gifRegs.stat.FQC = gif_fifo.fifoSize;
	CalculateFIFOCSR();
	hwDmacIrq(DMAC_GIF);

	if (gif_fifo.fifoSize)
		GifDMAInt(8 * BIAS);
	GIF_LOG("GIF DMA End QWC in fifo %x (%x) APATH = %x OPH = %x state = %x", gifRegs.stat.FQC, gif_fifo.fifoSize, gifRegs.stat.APATH, gifRegs.stat.OPH, gifUnit.gifPath[GIF_PATH_3].state);
}

// 492 in the app, "GIF por piezas" ([Forja] GIFPiezas): with IMT set, a transfer of up to 64 quadwords goes 8 at a time, and since the 306
// those pieces run one after the other in the same event scan and at the same PS2 cycle: the split no longer spaces them, it only repeats
// the whole round for each (Bully: ~5 % of the EE thread). So the pieces that fall inside the GIF tag already open go in one, but the last
// (the tag's end, its EOP and the masks as always), only where each of them would have joined: no other path at work, nothing in the FIFO,
// no other DMA nor counter due by then, no SIGNAL among them, and from main memory (the scratchpad wraps every 16 KB).
extern int g_forja_gif_piezas;
extern bool ForjaGifStepWouldJoin(s32 ecycle); // R5900.cpp
extern void ForjaGifStepsJoined(u32 pieces); // ditto
u64 g_forja_gif_rondas = 0; // rounds that sent something
u64 g_forja_gif_fundidas = 0; // rounds saved
static u32 s_forja_gif_cuenta = 0; // the quadwords the last one's time is asked for (0: all it sent)

static u32 ForjaGifPiece(const u8* pMem, u32 qwc)
{
	const Gif_Path& path = gifUnit.gifPath[GIF_PATH_3];
	u32 left = 0; // what the open tag still needs
	const bool ad = path.gifTag.isValid && path.gifTag.hasAD;
	if (ad)
		left = path.curOffset == path.curSize ? path.gifTag.nLoop * path.gifTag.nRegs - path.gifTag.nRegIdx : 0;
	else if (!path.gifTag.isValid && path.curSize >= path.curOffset + 16 &&
			 std::memcmp(&path.gifTag.tag, &path.buffer[path.curOffset], 16) == 0) // read already, short of data: not an older one
		left = (16 + path.gifTag.len - (path.curSize - path.curOffset)) / 16;
	if (left <= 16 || left > 0x80000)
		return 8;
	const u32 n = (std::min(qwc, left) - 1) & ~7u;
	if (n <= 8 || gifch.madr >= 0x10000000u || gif_fifo.fifoSize || gifUnit.gsSIGNAL.queued || dmacRegs.ctrl.MFD == MFD_GIF || dmacRegs.ctrl.STD == STD_GIF ||
		gifRegs.ctrl.PSE || gifUnit.checkPaths(true, true, false) || !ForjaGifStepWouldJoin(8 * BIAS + 2))
		return 8;
	if (ad)
	{
		for (u32 i = 0; i < n; i++)
			if (pMem[i * 16 + 8] == GIF_A_D_REG_SIGNAL)
				return 8;
	}
	g_forja_gif_fundidas += n / 8 - 1;
	ForjaGifStepsJoined(n / 8 - 1);
	s_forja_gif_cuenta = 8;
	return n;
}

static u32 WRITERING_DMA(u32* pMem, u32 qwc)
{
	const u32 originalQwc = qwc;
	s_forja_gif_to_gs = false; // 306 in the app
	s_forja_gif_cuenta = 0; // 492 in the app
	g_forja_gif_rondas++;

	if (gifRegs.stat.IMT)
	{
		// Splitting by 8qw can be really slow, so on bigger packets be less picky.
		// Games seem to be more concerned with other channels finishing before PATH 3 finishes
		// so we can get away with transferring "most" of it when it's a big packet.
		// Use Wallace and Gromit Project Zoo or The Suffering for testing
		if (qwc > 64)
			qwc = qwc * 0.5f;
		else if (qwc > 16 && g_forja_gif_piezas && g_forja_ahorro_on)
			qwc = ForjaGifPiece(reinterpret_cast<const u8*>(pMem), qwc); // 492 in the app
		else
			qwc = std::min(qwc, 8u);
	}
	// If the packet is larger than 8qw, try to time the packet somewhat so any "finish" signals don't fire way too early and GIF syncs with other units.
	// (Mana Khemia exhibits flickering characters without).
	else if (qwc > 8)
		qwc -= 8;

	uint size;

	if (CheckPaths() == false || ((qwc < 8 || gif_fifo.fifoSize > 0) && CHECK_GIFFIFOHACK))
	{
		if (gif_fifo.fifoSize < 16)
		{
			size = gif_fifo.write_fifo((u32*)pMem, originalQwc); // Use original QWC here, the intermediate mode is for the GIF unit, not DMA
			incGifChAddr(size);
			return size;
		}
		return 4; // Arbitrary value, probably won't schedule a DMA anwyay since the FIFO is full and GIF is paused
	}

	size = gifUnit.TransferGSPacketData(GIF_TRANS_DMA, (u8*)pMem, qwc * 16) / 16;
	incGifChAddr(size);
	s_forja_gif_to_gs = size > 0; // 306 in the app
	return size;
}

static __fi void GIFchain()
{
	tDMA_TAG* pMem;

	pMem = dmaGetAddr(gifch.madr, false);
	if (pMem == NULL)
	{
		// Must increment madr and clear qwc, else it loops
		gifch.madr += gifch.qwc * 16;
		gifch.qwc = 0;
		Console.Warning("Hackfix - NULL GIFchain");
		return;
	}

	const int transferred = WRITERING_DMA((u32*)pMem, gifch.qwc);
	gif.gscycles += (s_forja_gif_cuenta ? std::min<int>(transferred, s_forja_gif_cuenta) : transferred) * BIAS; // 492: the last piece's

	if (!gifUnit.Path3Masked() || (gif_fifo.fifoSize < 16))
	{
		g_forja_gif_step = s_forja_gif_to_gs; // 306 in the app: a piece sent to the GS may join the event scan
		GifDMAInt(gif.gscycles);
		g_forja_gif_step = false;
	}
}

static __fi bool checkTieBit(tDMA_TAG*& ptag)
{
	if (gifch.chcr.TIE && ptag->IRQ)
	{
		GIF_LOG("dmaIrq Set");
		gif.gspath3done = true;
		return true;
	}
	return false;
}

static __fi tDMA_TAG* ReadTag()
{
	tDMA_TAG* ptag = dmaGetAddr(gifch.tadr, false); // Set memory pointer to TADR

	if (!(gifch.transfer("Gif", ptag)))
		return NULL;

#if defined(PCSX2_PS4_CORE_PROBE)
	// (AI-assisted) Observe native tag reads without changing chain control or data transfer.
	extern void ProbeRecordDMATag(u32 address, u32 id, u32 qwc, u32 target);
	ProbeRecordDMATag(gifch.tadr, ptag->ID, ptag->QWC, ptag[1]._u32);
#endif

	gifch.madr = ptag[1]._u32; // MADR = ADDR field + SPR
	gif.gscycles += 2; // Add 1 cycles from the QW read for the tag

	gif.gspath3done = hwDmacSrcChainWithStack(gifch, ptag->ID);
	return ptag;
}

void GIFdma()
{
	while (gifch.qwc > 0 || !gif.gspath3done)
	{
		tDMA_TAG* ptag;
		gif.gscycles = gif.prevcycles;

		if (gifRegs.ctrl.PSE)
		{ // Temporarily stop
			DevCon.WriteLn("Gif dma paused by PSE bit.");
			GifDMAInt(16);
			CPU_SET_DMASTALL(DMAC_GIF, true);
			return;
		}

		if ((dmacRegs.ctrl.STD == STD_GIF) && (gif.prevcycles != 0))
		{
			//Console.WriteLn("GS Stall Control Source = %x, Drain = %x\n MADR = %x, STADR = %x", (psHu32(0xe000) >> 4) & 0x3, (psHu32(0xe000) >> 6) & 0x3, gifch.madr, psHu32(DMAC_STADR));
			if ((gifch.madr + (gifch.qwc * 16)) > dmacRegs.stadr.ADDR)
			{
				GifDMAInt(4);
				CPU_SET_DMASTALL(DMAC_GIF, true);
				gif.gscycles = 0;
				return;
			}
			gif.prevcycles = 0;
			gifch.qwc = 0;
		}

		if ((gifch.chcr.MOD == CHAIN_MODE) && (!gif.gspath3done) && gifch.qwc == 0) // Chain Mode
		{
			ptag = ReadTag();
			if (ptag == NULL)
				return;
			//DevCon.Warning("GIF Reading Tag MSK = %x", vif1Regs.mskpath3);
			GIF_LOG("gifdmaChain %8.8x_%8.8x size=%d, id=%d, addr=%lx tadr=%lx", ptag[1]._u32, ptag[0]._u32, gifch.qwc, ptag->ID, gifch.madr, gifch.tadr);
			gifRegs.stat.FQC = std::min((u32)0x10, gifch.qwc);
			CalculateFIFOCSR();

			if (dmacRegs.ctrl.STD == STD_GIF)
			{
				// there are still bugs, need to also check if gifch.madr +16*qwc >= stadr, if not, stall
				if ((ptag->ID == TAG_REFS) && ((gifch.madr + (gifch.qwc * 16)) > dmacRegs.stadr.ADDR))
				{
					// stalled.
					// We really need to test this. Pay attention to prevcycles, as it used to trigger GIFchains in the code above. (rama)
					//DevCon.Warning("GS Stall Control start Source = %x, Drain = %x\n MADR = %x, STADR = %x", (psHu32(0xe000) >> 4) & 0x3, (psHu32(0xe000) >> 6) & 0x3,gifch.madr, psHu32(DMAC_STADR));
					gif.prevcycles = gif.gscycles;
					gifch.tadr -= 16;
					gifch.qwc = 0;
					hwDmacIrq(DMAC_STALL_SIS);
					GifDMAInt(128);
					gif.gscycles = 0;
					CPU_SET_DMASTALL(DMAC_GIF, true);
					return;
				}
			}

			checkTieBit(ptag);
		}
		else if (dmacRegs.ctrl.STD == STD_GIF && gifch.chcr.MOD == NORMAL_MODE)
		{
			Console.WriteLn("GIF DMA Stall in Normal mode not implemented - Report which game to PCSX2 Team");
		}

		// Transfer Dn_QWC from Dn_MADR to GIF
		if (gifch.qwc > 0) // Normal Mode
		{
			GIFchain(); // Transfers the data set by the switch
			CPU_SET_DMASTALL(DMAC_GIF, gifUnit.Path3Masked() || !gifUnit.CanDoPath3());
			return;
		}
	}

	gif.prevcycles = 0;
	g_forja_gif_step = true; // 306 in the app: the chain's end (the next look ends the DMA) may join the event scan
	GifDMAInt(16);
	g_forja_gif_step = false;
}

#if defined(PCSX2_PS4)
extern bool g_forja_chain_on; // pcsx2/Vif1_Dma.cpp (248 in the app)
extern u64 g_forja_chain_p3[3];
#endif
void dmaGIF()
{
#if defined(PCSX2_PS4)
	ForjaVifT::FullDrain(2); // 195 in the app: PATH3 after the VIF's packets
	g_forja_chain_p3[g_forja_chain_on ? 0 : 1]++; // 248 in the app: started during a VIF1 chain, or outside one
#endif
	// DevCon.Warning("dmaGIFstart chcr = %lx, madr = %lx, qwc  = %lx\n tadr = %lx, asr0 = %lx, asr1 = %lx", gifch.chcr._u32, gifch.madr, gifch.qwc, gifch.tadr, gifch.asr0, gifch.asr1);

	gif.gspath3done = false; // For some reason this doesn't clear? So when the system starts the thread, we will clear it :)
	CPU_SET_DMASTALL(DMAC_GIF, false);
	if (gifch.chcr.MOD == NORMAL_MODE)
	{ // Else it really is a normal transfer and we want to quit, else it gets confused with chains
		gif.gspath3done = true;
	}

	if (gifch.chcr.MOD == CHAIN_MODE && gifch.qwc > 0)
	{
		//DevCon.Warning(L"GIF QWC on Chain " + gifch.chcr.desc());
		if ((gifch.chcr.tag().ID == TAG_REFE) || (gifch.chcr.tag().ID == TAG_END) || (gifch.chcr.tag().IRQ && gifch.chcr.TIE))
		{
			gif.gspath3done = true;
		}
	}

	gifInterrupt();
}

static u32 QWCinGIFMFIFO(u32 DrainADDR)
{
	u32 ret;

	SPR_LOG("GIF MFIFO Requesting %x QWC from the MFIFO Base %x, SPR MADR %x Drain %x", gifch.qwc, dmacRegs.rbor.ADDR, spr0ch.madr, DrainADDR);
	// Calculate what we have in the fifo.
	if (DrainADDR <= spr0ch.madr)
	{
		// Drain is below the write position, calculate the difference between them
		ret = (spr0ch.madr - DrainADDR) >> 4;
	}
	else
	{
		u32 limit = dmacRegs.rbor.ADDR + dmacRegs.rbsr.RMSK + 16;
		// Drain is higher than SPR so it has looped round,
		// calculate from base to the SPR tag addr and what is left in the top of the ring
		ret = ((spr0ch.madr - dmacRegs.rbor.ADDR) + (limit - DrainADDR)) >> 4;
	}
	if (ret == 0)
		gif.gifstate = GIF_STATE_EMPTY;

	SPR_LOG("%x Available of the %x requested", ret, gifch.qwc);
	return ret;
}

static __fi bool mfifoGIFrbTransfer()
{
	const u32 qwc = std::min(QWCinGIFMFIFO(gifch.madr), gifch.qwc);

	if (qwc == 0) // Either gifch.qwc is 0 (shouldn't get here) or the FIFO is empty.
		return true;

	u8* src = (u8*)PSM(gifch.madr);
	if (src == NULL)
		return false;

	const u32 MFIFOUntilEnd = ((dmacRegs.rbor.ADDR + dmacRegs.rbsr.RMSK + 16) - gifch.madr) >> 4;
	const bool needWrap = MFIFOUntilEnd < qwc;
	const u32 firstTransQWC = needWrap ? MFIFOUntilEnd : qwc;
	const u32 transferred = WRITERING_DMA((u32*)src, firstTransQWC); // First part

	gifch.madr = dmacRegs.rbor.ADDR + (gifch.madr & dmacRegs.rbsr.RMSK);
	gifch.tadr = dmacRegs.rbor.ADDR + (gifch.tadr & dmacRegs.rbsr.RMSK);

	if (needWrap && transferred == MFIFOUntilEnd)
	{
		src = (u8*)PSM(dmacRegs.rbor.ADDR);
		if (src == NULL)
			return false;

		// Need to do second transfer to wrap around
		const uint secondTransQWC = qwc - MFIFOUntilEnd;
		const u32 transferred2 = WRITERING_DMA((u32*)src, secondTransQWC); // Second part

		gif.mfifocycles += (transferred2 + transferred) * 2;
	}
	else
		gif.mfifocycles += transferred * 2;

	return true;
}

static __fi void mfifoGIFchain()
{
	// Is QWC = 0? if so there is nothing to transfer
	if (gifch.qwc == 0)
	{
		gif.mfifocycles += 4;
		return;
	}

	if ((gifch.madr & ~dmacRegs.rbsr.RMSK) == dmacRegs.rbor.ADDR)
	{
		if (QWCinGIFMFIFO(gifch.madr) == 0)
		{
			SPR_LOG("GIF FIFO EMPTY before transfer");
			gif.gifstate = GIF_STATE_EMPTY;
			gif.mfifocycles += 4;
			return;
		}

		if (!mfifoGIFrbTransfer())
		{
			gif.mfifocycles += 4;
			gifch.qwc = 0;
			gif.gspath3done = true;
			return;
		}

		// This ends up being done more often but it's safer :P
		// Make sure we wrap the addresses, dont want it being stuck outside the ring when reading from the ring!
		gifch.madr = dmacRegs.rbor.ADDR + (gifch.madr & dmacRegs.rbsr.RMSK);
		gifch.tadr = gifch.madr;
	}
	else
	{
		SPR_LOG("Non-MFIFO Location transfer doing %x Total QWC", gifch.qwc);
		tDMA_TAG* pMem = dmaGetAddr(gifch.madr, false);
		if (pMem == NULL)
		{
			gif.mfifocycles += 4;
			gifch.qwc = 0;
			gif.gspath3done = true;
			return;
		}

		gif.mfifocycles += WRITERING_DMA((u32*)pMem, gifch.qwc) * 2;
	}

	return;
}

static u32 qwctag(u32 mask)
{
	return (dmacRegs.rbor.ADDR + (mask & dmacRegs.rbsr.RMSK));
}

void mfifoGifMaskMem(int id)
{
	switch (id)
	{
		// These five transfer data following the tag, need to check its within the buffer (Front Mission 4)
		case TAG_CNT:
		case TAG_NEXT:
		case TAG_CALL:
		case TAG_RET:
		case TAG_END:
			if (gifch.madr < dmacRegs.rbor.ADDR) // Probably not needed but we will check anyway.
			{
				SPR_LOG("GIF MFIFO MADR below bottom of ring buffer, wrapping GIF MADR = %x Ring Bottom %x", gifch.madr, dmacRegs.rbor.ADDR);
				gifch.madr = qwctag(gifch.madr);
			}
			else if (gifch.madr > (dmacRegs.rbor.ADDR + (u32)dmacRegs.rbsr.RMSK)) // Usual scenario is the tag is near the end (Front Mission 4)
			{
				SPR_LOG("GIF MFIFO MADR outside top of ring buffer, wrapping GIF MADR = %x Ring Top %x", gifch.madr, (dmacRegs.rbor.ADDR + dmacRegs.rbsr.RMSK) + 16);
				gifch.madr = qwctag(gifch.madr);
			}
			break;
		default:
			// Do nothing as the MADR could be outside
			break;
	}
}

void mfifoGIFtransfer()
{
	gif.mfifocycles = 0;

	if (gifRegs.ctrl.PSE)
	{ // Temporarily stop
		DevCon.WriteLn("Gif MFIFO dma paused by PSE bit.");
		CPU_INT(DMAC_MFIFO_GIF, 16);
		CPU_SET_DMASTALL(DMAC_MFIFO_GIF, true);
		return;
	}

	if (gifch.qwc == 0)
	{
		gifch.tadr = qwctag(gifch.tadr);

		if (QWCinGIFMFIFO(gifch.tadr) == 0)
		{
			SPR_LOG("GIF FIFO EMPTY before tag read");
			gif.gifstate = GIF_STATE_EMPTY;
			GifDMAInt(4);
			CPU_SET_DMASTALL(DMAC_MFIFO_GIF, true);
			return;
		}

		tDMA_TAG* ptag = dmaGetAddr(gifch.tadr, false);
		gifch.unsafeTransfer(ptag);
		gifch.madr = ptag[1]._u32;

		gifRegs.stat.FQC = std::min((u32)0x10, gifch.qwc);
		CalculateFIFOCSR();

		gif.mfifocycles += 2;

		GIF_LOG("dmaChain %8.8x_%8.8x size=%d, id=%d, madr=%lx, tadr=%lx mfifo qwc = %x spr0 madr = %x",
			ptag[1]._u32, ptag[0]._u32, gifch.qwc, ptag->ID, gifch.madr, gifch.tadr, gif.gifqwc, spr0ch.madr);

		gif.gspath3done = hwDmacSrcChainWithStack(gifch, ptag->ID);

		if (dmacRegs.ctrl.STD == STD_GIF && (ptag->ID == TAG_REFS))
		{
			Console.WriteLn("GIF MFIFO DMA Stall not implemented - Report which game to PCSX2 Team");
		}
		mfifoGifMaskMem(ptag->ID);

		gifch.tadr = qwctag(gifch.tadr);

		if ((gifch.chcr.TIE) && (ptag->IRQ))
		{
			SPR_LOG("dmaIrq Set");
			gif.gspath3done = true;
		}
	}

	mfifoGIFchain();

	GifDMAInt(std::max(gif.mfifocycles, (u32)4));

	SPR_LOG("mfifoGIFtransfer end %x madr %x, tadr %x", gifch.chcr._u32, gifch.madr, gifch.tadr);
}

void gifMFIFOInterrupt()
{
	//DevCon.Warning("gifMFIFOInterrupt");
	gif.mfifocycles = 0;

	if (dmacRegs.ctrl.MFD != MFD_GIF)
	{ // GIF not in MFIFO anymore, come out.
		DevCon.WriteLn("GIF Leaving MFIFO - Report if any errors");
		gifInterrupt();
		CPU_SET_DMASTALL(DMAC_MFIFO_GIF, true);
		return;
	}

	gifCheckPathStatus(false);

	if (gifUnit.gifPath[GIF_PATH_3].state == GIF_PATH_IDLE)
	{
		if (vif1Regs.stat.VGW || ForjaSinEE::g_espera_gif)
		{
			// Check if VIF is in a cycle or is currently "idle" waiting for GIF to come back.
			if (!(cpuRegs.interrupt & (1 << DMAC_VIF1)) || ForjaSinEE::g_espera_gif) // 411 in the app: its next look was a long way off
				CPU_INT(DMAC_VIF1, 1);
			ForjaSinEE::g_espera_gif = false;

			// Make sure it loops if the GIF packet is empty to prepare for the next packet
			// or end if it was the end of a packet.
			// This must trigger after VIF retriggers as VIf might instantly mask Path3
			if (!gifUnit.Path3Masked() || gifch.qwc == 0)
			{
				GifDMAInt(16);
			}
			CPU_SET_DMASTALL(DMAC_MFIFO_GIF, gifUnit.Path3Masked() || !gifUnit.CanDoPath3());
			return;
		}
	}

	if (gifUnit.gsSIGNAL.queued)
	{
		GifDMAInt(128);
		CPU_SET_DMASTALL(DMAC_MFIFO_GIF, true);
		return;
	}

	// If there's something in the FIFO and we can do PATH3, empty the FIFO.
	if (gif_fifo.fifoSize > 0)
	{
		const int readSize = gif_fifo.read_fifo();

		if (readSize)
			GifDMAInt(readSize * BIAS);

		// The following is quite timing sensitive so we need to pause/resume the DMA in these certain scenarios
		// If the DMA is masked/blocked and the fifo is full, no need to run the DMA
		// If we just read from the fifo, we want to loop and not read more DMA
		// If there is no DMA data waiting and the DMA is active, let the DMA progress until there is
		if ((!CheckPaths() && gif_fifo.fifoSize == 16) || readSize)
		{
			CPU_SET_DMASTALL(DMAC_MFIFO_GIF, gifUnit.Path3Masked() || !gifUnit.CanDoPath3());
			return;
		}
	}

	if (!gifch.chcr.STR)
		return;

	if (spr0ch.madr == gifch.tadr || (gif.gifstate & GIF_STATE_EMPTY))
	{
		gif.gifstate = GIF_STATE_EMPTY; // In case of madr = tadr we need to set it
		FireMFIFOEmpty();

		if (gifch.qwc > 0 || !gif.gspath3done)
		{
			CPU_SET_DMASTALL(DMAC_MFIFO_GIF, true);
			return;
		}
	}

	if (gifch.qwc > 0 || !gif.gspath3done)
	{
		mfifoGIFtransfer();
		CPU_SET_DMASTALL(DMAC_MFIFO_GIF, gifUnit.Path3Masked() || !gifUnit.CanDoPath3());
		return;
	}

	gif.gscycles = 0;

	gifch.chcr.STR = false;
	gif.gifstate = GIF_STATE_READY;
	gifRegs.stat.FQC = gif_fifo.fifoSize;
	CalculateFIFOCSR();
	hwDmacIrq(DMAC_GIF);
	CPU_SET_DMASTALL(DMAC_MFIFO_GIF, false);
	if (gif_fifo.fifoSize)
		GifDMAInt(8 * BIAS);
	DMA_LOG("GIF MFIFO DMA End");
}

bool SaveStateBase::gifDmaFreeze()
{
	// Note: mfifocycles is not a persistent var, so no need to save it here.
	if (!FreezeTag("GIFdma"))
		return false;

	Freeze(gif);
	Freeze(gif_fifo);

	return IsOkay();
}

#if defined(PCSX2_PS4)
extern void ProbeLog(const char* format, ...);

// 620 in the app, "Espera sin fin del VIF1". Batman Begins (SLES-53387, 2026-12-30): after its first movie the VIF1 stood for good in a FLUSHA that
// waits for the GIF (VGW), with the GIF's DMA over and nothing left to wake it: PATH3's last packet had no end (or its end came unseen). On a PS2 such
// a wait has no end either. With the VIF1 in it and nothing at all due for the VIF1 or the GIF during a whole second of the PS2 (then 10 refreshes, once
// the game showed it), what was left open is dropped, as a reset of the GIF does (Gif_Unit::Reset, "Eragon"), and the VIF1 looks again. Nothing else is
// touched: a game that never stops this way runs the same, bit by bit. vm-gif-rescate-no turns it off.
std::atomic<bool> g_forja_gif_rescate{true};
std::atomic<u32> g_forja_gif_rescates{0};

void ForjaGifRescate() // each refresh, from the EE's thread (Counters.cpp, VSyncStart)
{
	static u32 s_quieto = 0, s_veces = 0, s_cuadro = 0;
	static u32 s_visto[6] = {};
	if (static_cast<u32>(g_FrameCount) < s_cuadro) // another game: before the way out below, that is taken nearly always
	{
		s_veces = s_quieto = 0;
		std::memset(s_visto, 0, sizeof(s_visto));
	}
	s_cuadro = g_FrameCount;
	if (!vif1Regs.stat.VGW) [[likely]]
	{
		s_quieto = 0;
		return;
	}
	constexpr u32 due = (1u << DMAC_VIF1) | (1u << DMAC_GIF) | (1u << DMAC_MFIFO_VIF) | (1u << DMAC_MFIFO_GIF) | (1u << DMAC_GIF_UNIT) | (1u << VIF_VU1_FINISH);
	Gif_Path& p2 = gifUnit.gifPath[GIF_PATH_2];
	Gif_Path& p3 = gifUnit.gifPath[GIF_PATH_3];
	const u32 ahora[6] = {vif1ch.madr, vif1ch.qwc, vif1Regs.code, p2.curSize, p3.curSize, g_orbis_gif_fake.count[GIF_PATH_1]};
	if (!g_forja_gif_rescate.load(std::memory_order_relaxed) || !vif1ch.chcr.STR || !vif1ch.chcr.DIR || (cpuRegs.interrupt & due) || vif1.waitforvu ||
		gifch.chcr.STR || gif_fifo.fifoSize || !gifUnit.CanDoGif() || !dmacRegs.ctrl.DMAE || (psHu8(DMAC_ENABLER + 2) & 1) ||
		std::memcmp(ahora, s_visto, sizeof(ahora)) != 0)
	{
		std::memcpy(s_visto, ahora, sizeof(ahora));
		s_quieto = 0;
		return;
	}
	if (++s_quieto < (s_veces ? 10u : 60u))
		return;
	s_quieto = 0;
	const int open = gifUnit.checkPaths(1, 1, 1);
	if (s_veces++ < 8)
		ProbeLog("GIF wait without end (620): VIF1 code=%08x madr=%08x qwc=%x, paths open=%d (P2 state %d, %u bytes; P3 state %d, %u bytes, tag %d nloop %u) apath=%u; let go\n",
			vif1Regs.code, vif1ch.madr, vif1ch.qwc, open, p2.state, p2.curSize - p2.curOffset, p3.state, p3.curSize - p3.curOffset, p3.gifTag.isValid ? 1 : 0,
			p3.gifTag.nLoop, static_cast<u32>(gifRegs.stat.APATH));
	g_forja_gif_rescates.fetch_add(1, std::memory_order_relaxed);
	if (open & 2)
		p2.Reset(true);
	if (open & 4)
		p3.Reset(true);
	gifRegs.stat.APATH = 0;
	gifRegs.stat.OPH = 0;
	gifRegs.stat.IP3 = 0;
	g_forja_gif_quieto.is = 0; // 606 in the app: the GIF was moved without Execute
	if (open & 1)
		gifUnit.Execute(false, true); // the VU1's packets that were behind
	if (!(cpuRegs.interrupt & (1 << DMAC_VIF1)))
		CPU_INT(DMAC_VIF1, 1);
}

// 621 in the app: the rest of what a game that stopped was waiting for, for the log and the report. The two lines of the 540 said "FLUSHA, waiting for the
// GIF" (Batman Begins) and nothing of why, nor what the EE was asking for in its loop. Numbers only, read as they are from the watch's thread. Of the
// game, the 16 instructions of its loop and four quadwords of its lists: never the kernel's nor the BIOS's.
void ForjaEscribirParada()
{
	const Gif_Path& p1 = gifUnit.gifPath[GIF_PATH_1];
	const Gif_Path& p2 = gifUnit.gifPath[GIF_PATH_2];
	const Gif_Path& p3 = gifUnit.gifPath[GIF_PATH_3];
	ProbeLog("Stopped (621): GIF P1 open=%u state=%d; P2 state=%d left=%u; P3 state=%d left=%u packet=%u tag=%d flg=%u eop=%u nloop=%u of %u regs=%u; signal=%d fifo=%u last=%d; "
			 "DMA madr=%08x qwc=%x tadr=%08x asr=%08x/%08x; let go (620)=%u\n",
		g_orbis_gif_fake.count[GIF_PATH_1], p1.state, p2.state, p2.curSize - p2.curOffset, p3.state, p3.curSize - p3.curOffset, p3.gsPack.size,
		p3.gifTag.isValid ? 1 : 0, static_cast<u32>(p3.gifTag.tag.FLG), static_cast<u32>(p3.gifTag.tag.EOP), p3.gifTag.nLoop, static_cast<u32>(p3.gifTag.tag.NLOOP),
		p3.gifTag.nRegs, gifUnit.gsSIGNAL.queued ? 1 : 0, gif_fifo.fifoSize, gif.gspath3done ? 1 : 0, gifch.madr, gifch.qwc, gifch.tadr, gifch.asr0, gifch.asr1,
		g_forja_gif_rescates.load(std::memory_order_relaxed));
	ProbeLog("Stopped (621): VIF1 cmd=%02x pass=%d done=%d inprogress=%x stalled=%d/%d waitvu=%d irq=%d; due ee=%08x stalled=%08x iop=%08x; INTC %08x/%08x DMAC stat=%08x "
			 "ctrl=%08x pcr=%08x enable=%08x; GS csr=%08x imr=%08x; VPU=%08x\n",
		vif1.cmd & 0xff, vif1.pass, vif1.done ? 1 : 0, vif1.inprogress, vif1.vifstalled.enabled ? 1 : 0, static_cast<int>(vif1.vifstalled.value), vif1.waitforvu ? 1 : 0,
		vif1.irq, cpuRegs.interrupt, cpuRegs.dmastall, psxRegs.interrupt, psHu32(INTC_STAT), psHu32(INTC_MASK), psHu32(DMAC_STAT), psHu32(DMAC_CTRL), psHu32(DMAC_PCR),
		psHu32(DMAC_ENABLER), CSRreg._u32, GSIMR._u32, vuRegs[0].VI[REG_VPU_STAT].UL);
	ProbeLog("Stopped (621): DMA VIF0=%08x IPU0=%08x IPU1=%08x SIF0=%08x/%x SIF1=%08x/%x SPR0=%08x SPR1=%08x; SBUS %08x %08x %08x %08x; IOP i=%08x/%08x ictrl=%x; "
			 "disc cmd=%02x ready=%02x error=%02x intr=%02x status=%02x sector=%u left=%d reading=%d wait_dma=%d fast=%d\n",
		vif0ch.chcr._u32, ipu0ch.chcr._u32, ipu1ch.chcr._u32, sif0ch.chcr._u32, sif0ch.qwc, sif1ch.chcr._u32, sif1ch.qwc, spr0ch.chcr._u32, spr1ch.chcr._u32,
		psHu32(SBUS_F200), psHu32(SBUS_F210), psHu32(SBUS_F220), psHu32(SBUS_F230), psxHu32(0x1070), psxHu32(0x1074), psxHu32(0x1078), cdvd.nCommand, cdvd.Ready,
		cdvd.Error, cdvd.IntrStat, cdvd.Status, cdvd.CurrentSector, cdvd.SectorCnt, cdvd.Reading, cdvd.WaitingDMA, EmuConfig.Speedhacks.fastCDVD ? 1 : 0);
	if (!eeMem)
		return;
	const auto words = [](const char* what, u32 at, u32 count) {
		at &= 0x1ffffff0u;
		if (at < 0x100000 || at + count * 4 > 0x2000000) // the game's own memory only
			return;
		char text[16 * 9 + 1] = {};
		for (u32 i = 0; i < std::min(count, 16u); i++)
			std::snprintf(text + i * 9, 10, " %08x", *reinterpret_cast<const u32*>(eeMem->Main + at + i * 4));
		ProbeLog("Stopped (621): %s %08x:%s\n", what, at, text);
	};
	char text[32 * 9 + 1] = {};
	for (u32 i = 0; i < 32; i++)
		std::snprintf(text + i * 9, 10, " %08x", cpuRegs.GPR.r[i].UL[0]);
	ProbeLog("Stopped (621): EE pc=%08x epc=%08x registers:%s\n", cpuRegs.pc, cpuRegs.CP0.n.EPC, text);
	words("EE loop", cpuRegs.pc, 16);
	words("VIF1 list", vif1ch.madr, 8);
	words("GIF list", gifch.tadr - 16, 8);
}
#endif
