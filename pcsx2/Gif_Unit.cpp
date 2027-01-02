// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#include "Common.h"

#include "Gif_Unit.h"
#include "Vif_Dma.h"
#include "MTVU.h"
#include "ForjaPunto.h" // 671 in the app

OrbisGifFakeCounts g_orbis_gif_fake; // vk-285-90 (Gif_Unit.h); before gifUnit, whose paths' Reset writes it
ForjaGifQuieto g_forja_gif_quieto; // 606 in the app (Gif_Unit.h); before gifUnit too
Gif_Unit gifUnit;
std::atomic<u32> g_forja_gif_exceeded{0}; // Forja SX2 (compilation 61): Gif_Unit.h, GetGSPacketSize
std::atomic<bool> g_forja_xgkick_one{false}; // 218 in the app (Gif_Unit.h)
std::atomic<int> g_forja_vu1_ligero{0}; // 379 in the app (Gif_Unit.h)
u32 g_forja_quick_checked = 0, g_forja_quick_wrong = 0;
alignas(64) s32 g_forja_pend_read = 0;
s32 g_forja_pend = 0;
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Winvalid-offsetof"
void Gif_Path::ForjaLayout()
{
	static_assert(offsetof(Gif_Path, mtvu) + sizeof(Gif_Path_MTVU) == sizeof(Gif_Path), "mtvu must be last: save states");
}
#pragma clang diagnostic pop
std::atomic<u64> g_forja_xgk_packets{0}, g_forja_xgk_ad{0}, g_forja_xgk_handler{0};
std::atomic<u32> g_forja_vu1_hot{512 * 1024}; // 581 in the app (main.cpp: vm-vu1-anillo-no, or its KB in vm-vu1-anillo)
u32 g_forja_vu1_hot_turns = 0;
std::atomic<int> g_forja_vu1_pide{0}; // 582 in the app (main.cpp: vm-vu1-pide); off: measured on the console, it saves nothing

#if defined(PCSX2_PS4)
extern std::atomic<u32> g_forja_downloads; // GS/GSState.cpp (481 in the app): the downloads the game has asked for
#endif

// Returns true on stalling SIGNAL
bool Gif_HandlerAD(u8* pMem)
{
	u32 reg = pMem[8];
	u32* data = (u32*)pMem;
	if (reg >= GIF_A_D_REG_BITBLTBUF && reg <= GIF_A_D_REG_TRXREG)
	{
		vif1.transfer_registers[reg - GIF_A_D_REG_BITBLTBUF] = *(u64*)pMem;
	}
	else if (reg == GIF_A_D_REG_TRXDIR)
	{ // TRXDIR
		if ((pMem[0] & 3) == 1)
		{                // local -> host
			u8 bpp = 32; // Onimusha does TRXDIR without BLTDIVIDE first, assume 32bit
			switch (vif1.BITBLTBUF.SPSM & 7)
			{
				case 0:
					bpp = 32;
					break;
				case 1:
					bpp = 24;
					break;
				case 2:
					bpp = 16;
					break;
				case 3:
					bpp = 8;
					break;
				default: // 4 is 4 bit but this is forbidden
					Console.Error("Illegal format for GS upload: SPSM=0%02o", vif1.BITBLTBUF.SPSM);
					break;
			}
			// qwords, rounded down; any extra bits are lost
			// games must take care to ensure transfer rectangles are exact multiples of a qword
			vif1.GSLastDownloadSize = vif1.TRXREG.RRW * vif1.TRXREG.RRH * bpp >> 7;
#if defined(PCSX2_PS4)
			g_forja_downloads.fetch_add(1, std::memory_order_relaxed); // 481 in the app
#endif
		}
	}
	else if (reg == GIF_A_D_REG_SIGNAL)
	{ // SIGNAL
		if (CSRreg.SIGNAL)
		{ // Time to ignore all subsequent drawing operations.
			GUNIT_WARN(Color_Orange, "GIF Handler - Stalling SIGNAL");
			if (!gifUnit.gsSIGNAL.queued)
			{
				gifUnit.gsSIGNAL.queued = true;
				gifUnit.gsSIGNAL.data[0] = data[0];
				gifUnit.gsSIGNAL.data[1] = data[1];
				return true; // Stalling SIGNAL
			}
		}
		else
		{
			GUNIT_WARN("GIF Handler - SIGNAL");
			GSSIGLBLID.SIGID = (GSSIGLBLID.SIGID & ~data[1]) | (data[0] & data[1]);
			if (!GSIMR.SIGMSK)
				gsIrq();
			CSRreg.SIGNAL = true;
		}
	}
	else if (reg == GIF_A_D_REG_FINISH)
	{ // FINISH
		GUNIT_WARN("GIF Handler - FINISH");
		gifUnit.gsFINISH.gsFINISHFired = false;
		gifUnit.gsFINISH.gsFINISHPending = true;
	}
	else if (reg == GIF_A_D_REG_LABEL)
	{ // LABEL
		GUNIT_WARN("GIF Handler - LABEL");
		GSSIGLBLID.LBLID = (GSSIGLBLID.LBLID & ~data[1]) | (data[0] & data[1]);
	}
	else if (reg >= 0x63 && reg != 0x7f)
	{
		//DevCon.Warning("GIF Handler - Write to unknown register! [reg=%x]", reg);
	}
	return false;
}

void Gif_HandlerAD_MTVU(u8* pMem)
{
	// Note: Atomic communication is with MTVU.cpp Get_GSChanges
	const u8 reg = pMem[8] & 0x7f;
	const u32* data = (u32*)pMem;

	if (reg == GIF_A_D_REG_SIGNAL)
	{ // SIGNAL
		GUNIT_WARN("GIF Handler - SIGNAL");
		if (vu1Thread.mtvuInterrupts.load(std::memory_order_acquire) & VU_Thread::InterruptFlagSignal)
			Console.Error("GIF Handler MTVU - Double SIGNAL Not Handled");
		vu1Thread.gsSignal.store(((u64)data[1] << 32) | data[0], std::memory_order_relaxed);
		vu1Thread.mtvuInterrupts.fetch_or(VU_Thread::InterruptFlagSignal, std::memory_order_release);
	}
	else if (reg == GIF_A_D_REG_FINISH)
	{ // FINISH
		GUNIT_WARN("GIF Handler - FINISH");
		u32 old = vu1Thread.mtvuInterrupts.fetch_or(VU_Thread::InterruptFlagFinish, std::memory_order_relaxed);
		if (old & VU_Thread::InterruptFlagFinish)
			Console.Error("GIF Handler MTVU - Double FINISH Not Handled");
	}
	else if (reg == GIF_A_D_REG_LABEL)
	{ // LABEL
		GUNIT_WARN("GIF Handler - LABEL");
		// It's okay to coalesce label updates
		u32 labelData = data[0];
		u32 labelMsk = data[1];
		u64 existing = 0;
		u64 wanted = ((u64)labelMsk << 32) | labelData;
		while (!vu1Thread.gsLabel.compare_exchange_weak(existing, wanted, std::memory_order_relaxed))
		{
			u32 existingData = (u32)existing;
			u32 existingMsk = (u32)(existing >> 32);
			u32 wantedData = (existingData & ~labelMsk) | (labelData & labelMsk);
			u32 wantedMsk = existingMsk | labelMsk;
			wanted = ((u64)wantedMsk << 32) | wantedData;
		}
		vu1Thread.mtvuInterrupts.fetch_or(VU_Thread::InterruptFlagLabel, std::memory_order_release);
	}
	else if (reg >= 0x63 && reg != 0x7f)
	{
		DevCon.Warning("GIF Handler Debug - Write to unknown register! [reg=%x]", reg);
	}
}

// Returns true if pcsx2 needed to process the packet...
bool Gif_HandlerAD_Debug(u8* pMem)
{
	const u8 reg = pMem[8] & 0x7f;
	if (reg == 0x50)
	{
		Console.Error("GIF Handler Debug - BITBLTBUF");
		return 1;
	}
	else if (reg == 0x52)
	{
		Console.Error("GIF Handler Debug - TRXREG");
		return 1;
	}
	else if (reg == 0x53)
	{
		Console.Error("GIF Handler Debug - TRXDIR");
		return 1;
	}
	else if (reg == 0x60)
	{
		Console.Error("GIF Handler Debug - SIGNAL");
		return 1;
	}
	else if (reg == 0x61)
	{
		Console.Error("GIF Handler Debug - FINISH");
		return 1;
	}
	else if (reg == 0x62)
	{
		Console.Error("GIF Handler Debug - LABEL");
		return 1;
	}
	else if (reg >= 0x63 && reg != 0x7f)
	{
		DevCon.Warning("GIF Handler Debug - Write to unknown register! [reg=%x]", reg);
	}
	return 0;
}

void Gif_FinishIRQ()
{
	if (gifUnit.gsFINISH.gsFINISHPending)
	{
		CSRreg.FINISH = true;
		gifUnit.gsFINISH.gsFINISHPending = false;
	}
	if (CSRreg.FINISH && !GSIMR.FINISHMSK && !gifUnit.gsFINISH.gsFINISHFired)
	{
		gsIrq();
		gifUnit.gsFINISH.gsFINISHFired = true;
	}
}

bool SaveStateBase::gifPathFreeze(u32 path)
{

	Gif_Path& gifPath = gifUnit.gifPath[path];
	pxAssertMsg(!gifPath.readAmount, "Gif Path readAmount should be 0!");
	pxAssertMsg(!gifPath.gsPack.readAmount, "GS Pack readAmount should be 0!");
	pxAssertMsg(!gifPath.GetPendingGSPackets(), "MTVU GS Pack Queue should be 0!");

	if (!gifPath.isMTVU())
	{ // FixMe: savestate freeze bug (Gust games) with MTVU enabled
		if (IsSaving())
		{                            // Move all the buffered data to the start of buffer
			gifPath.RealignPacket(); // May add readAmount which we need to clear on load
		}
	}
	u8* bufferPtr = gifPath.buffer; // Backup current buffer ptr
	const u32 bufferSize = gifPath.buffSize, bufferLimit = gifPath.buffLimit; // 671 in the app: and how big it is here
	Freeze(g_orbis_gif_fake.count[path]); // vk-285-90: was gifPath.mtvu.fakePackets (same size and place)
	FreezeMem(&gifPath, sizeof(gifPath) - sizeof(gifPath.mtvu));
	if (IsLoading())
	{
		Gif_Tag real; // its length is added to places of the buffer
		real.setTag(reinterpret_cast<u8*>(&gifPath.gifTag.tag));
		const bool fits = !ForjaPunto::g_cargando ||
			((!gifPath.gifTag.isValid || (gifPath.gifTag.len == real.len && gifPath.gifTag.nLoop <= real.nLoop)) && gifPath.gifTag.nRegs <= 16 &&
			gifPath.curSize <= bufferSize && gifPath.curOffset <= gifPath.curSize && gifPath.dmaRewind <= gifPath.curSize &&
			gifPath.gsPack.offset <= bufferSize && gifPath.gsPack.size <= bufferSize - gifPath.gsPack.offset &&
			static_cast<u32>(gifPath.state) <= static_cast<u32>(GIF_PATH_IMAGE) && static_cast<u32>(gifPath.idx) == path);
		gifPath.buffer = bufferPtr;
		gifPath.buffSize = bufferSize;
		gifPath.buffLimit = bufferLimit;
		if (!fits)
		{
			gifPath.Reset();
			m_error = true;
			return false;
		}
	}
	if (IsSaving() && gifPath.isMTVU() && gifPath.curOffset == gifPath.curSize)
	{
		// 585 in the app: with the GS waited for, those bytes are packets already drawn, that nobody reads again (a loaded state goes on after them),
		// and they may have vertices in the app's own layout (ForjaVerticesHechos.h). That doesn't go into a saved state: zeros in their place.
		alignas(16) static u8 nothing[4096] = {};
		for (u32 left = gifPath.curSize; left != 0;)
		{
			const u32 now = std::min<u32>(left, sizeof(nothing));
			FreezeMem(nothing, now);
			left -= now;
		}
	}
	else
		FreezeMem(bufferPtr, gifPath.curSize);
	gifPath.buffer = bufferPtr;
	if (!IsSaving())
	{
		gifPath.readAmount = 0;
		gifPath.gsPack.readAmount = 0;
	}

	return IsOkay();
}

bool SaveStateBase::gifFreeze()
{
	bool mtvuMode = THREAD_VU1;
	pxAssert(vu1Thread.IsDone());
	MTGS::WaitGS();
	if (!FreezeTag("Gif Unit"))
		return false;

	g_forja_gif_quieto.is = 0; // 606 in the app
	Freeze(mtvuMode);
	Freeze(gifUnit.stat);
	Freeze(gifUnit.gsSIGNAL);
	Freeze(gifUnit.gsFINISH);
	Freeze(gifUnit.lastTranType);
	gifPathFreeze(GIF_PATH_1);
	gifPathFreeze(GIF_PATH_2);
	gifPathFreeze(GIF_PATH_3);
	if (!IsSaving())
	{
		if (mtvuMode != THREAD_VU1)
		{
			DevCon.Warning("gifUnit: MTVU Mode has switched between save/load state");
			// ToDo: gifUnit.SwitchMTVU(mtvuMode);
		}
	}

	return true;
}
