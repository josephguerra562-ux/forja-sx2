// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#pragma once
#include <atomic>
#include <deque>
#include <immintrin.h>
#include "OrbisCopy.h" // vk-285-98
#include "OrbisEEDiag.h" // vk-285-100: g_orbis_pfw
#include "Gif.h"
#include "Vif.h"
#include "GS.h"
#include "GS/GSRegs.h"
#include "MTGS.h"

// FIXME common path ?
#include "common/boost_spsc_queue.hpp"

// Forja SX2 (compilation 61): how many times a PATH1 packet came out bigger than VU memory (GetGSPacketSize), in Gif_Unit.cpp.
extern std::atomic<u32> g_forja_gif_exceeded;
// 218 in the app, "XGKICK en una pasada" ([Forja] VU1XgkickUnaPasada; Gif_Unit.cpp; read by mVU_XGKICK_ on the VU thread): the
// packet's tags are walked once in VU1 memory. Counts written only by the VU thread (plain stores), for the main.cpp meter.
extern std::atomic<bool> g_forja_xgkick_one;
// 379 in the app (test version), "VU1 ligero" ([Forja] VU1Ligero, ps4/vm/main.cpp): the VU thread's own costs around each program, less.
// Here, a packet of one tag whose registers are already known to have no A+D is measured without taking the tag apart.
extern std::atomic<int> g_forja_vu1_ligero;
extern u32 g_forja_quick_checked, g_forja_quick_wrong;
extern s32 g_forja_pend_read, g_forja_pend; // 381: PATH1's packets the VU thread hasn't told the MTGS yet (their bytes, how many)
extern std::atomic<u64> g_forja_xgk_packets, g_forja_xgk_ad, g_forja_xgk_handler;

// 581 in the app, "Anillo caliente": how much of PATH1's buffer the VU1's thread fills before it goes back to its start, if the GS thread is
// near (0: always all of it, as before). ForjaBackMTVU.
extern std::atomic<u32> g_forja_vu1_hot;
extern u32 g_forja_vu1_hot_turns; // the VU thread's count
// 582 in the app, "Pasos del VU1 pedidos antes" (1): what the VU thread waits for from memory and from other cores while it goes through a
// list's steps: the steps themselves and all of an UNPACK's data asked for in time (MTVU.cpp, forja_tramo), and the packets' queue without a
// look at the GS thread's index for each one. 0: as before.
extern std::atomic<int> g_forja_vu1_pide;
struct GS_Packet;
extern void Gif_MTGS_Wait(bool isMTVU);
// vk-285-124 (PS5 port): waits until a path's readAmount + extra is at most target (MTGS.cpp); false: wait the old way.
extern bool Gif_MTGS_WaitRead(std::atomic<int>& readAmount, s32 extra, s32 target);
extern unsigned long long g_forja_gif_wait_ticks[3]; // compilation 100: the EE's waits for room, by GIF path (the log's "EE waits")
extern void Gif_FinishIRQ();
extern bool Gif_HandlerAD(u8* pMem);
extern u8 g_forja_ahorro_on; // R5900.cpp (492 in the app)
extern void Gif_HandlerAD_MTVU(u8* pMem);
extern bool Gif_HandlerAD_Debug(u8* pMem);
extern void Gif_AddBlankGSPacket(u32 size, GIF_PATH path);
extern void Gif_AddGSPacketMTVU(GS_Packet& gsPack, GIF_PATH path);
extern void Gif_AddCompletedGSPacket(GS_Packet& gsPack, GIF_PATH path);
extern void Gif_ParsePacket(u8* data, u32 size, GIF_PATH path);
extern void Gif_ParsePacket(GS_Packet& gsPack, GIF_PATH path);

struct Gif_Tag
{
	struct HW_Gif_Tag
	{
		u16 NLOOP : 15;
		u16 EOP : 1;
		u16 _dummy0 : 16;
		u32 _dummy1 : 14;
		u32 PRE : 1;
		u32 PRIM : 11;
		u32 FLG : 2;
		u32 NREG : 4;
		u32 REGS[2];
	} tag;

	u32 nLoop;    // NLOOP left to process
	u32 nRegs;    // NREG (1~16)
	u32 nRegIdx;  // Current nReg Index (packed mode processing)
	u32 len;      // Packet Length in Bytes (not including tag)
	u32 cycles;   // Time needed to process packet data in ee-cycles
	u8 regs[16];  // Regs
	bool hasAD;   // Has an A+D Write
	bool isValid; // Tag is valid

	__ri Gif_Tag() { Reset(); }
	__ri Gif_Tag(u8* pMem, bool analyze = false)
	{
		setTag(pMem, analyze);
	}

	__ri void Reset() { std::memset(this, 0, sizeof(*this)); }
	__ri u8 curReg() { return regs[nRegIdx & 0xf]; }

	__ri void packedStep()
	{
		if (nLoop > 0)
		{
			nRegIdx++;
			if (nRegIdx >= nRegs)
			{
				nRegIdx = 0;
				nLoop--;
			}
		}
	}

	__ri void setTag(u8* pMem, bool analyze = false)
	{
		tag = *(HW_Gif_Tag*)pMem;
		nLoop = tag.NLOOP;
		hasAD = false;
		nRegIdx = 0;
		isValid = 1;
		len = 0; // avoid uninitialized compiler warning
		switch (tag.FLG)
		{
			case GIF_FLG_PACKED:
				nRegs = ((tag.NREG - 1) & 0xf) + 1;
				len = (nRegs * tag.NLOOP) * 16;
				cycles = len << 1; // Packed Mode takes 2 ee-cycles
				if (analyze)
					analyzeTag();
				break;
			case GIF_FLG_REGLIST:
				nRegs = ((tag.NREG - 1) & 0xf) + 1;
				len = ((nRegs * tag.NLOOP + 1) >> 1) * 16;
				cycles = len << 2; // Reg-list Mode takes 4 ee-cycles
				break;
			case GIF_FLG_IMAGE:
			case GIF_FLG_IMAGE2:
				nRegs = 0;
				len = tag.NLOOP * 16;
				cycles = len << 2; // Image Mode takes 4 ee-cycles
				tag.FLG = GIF_FLG_IMAGE;
				break;
				jNO_DEFAULT;
		}
	}

	__ri void analyzeTag()
	{
#ifdef ARCH_X86
		// zero out bits for registers which shouldn't be tested
		__m128i vregs = _mm_loadl_epi64(reinterpret_cast<const __m128i*>(tag.REGS));
		vregs = _mm_and_si128(vregs, _mm_srli_epi64(_mm_set1_epi32(0xFFFFFFFFu), (64 - nRegs * 4)));

		// get upper nibbles, interleave with lower nibbles, clear upper bits from low nibbles
		vregs = _mm_and_si128(_mm_unpacklo_epi8(vregs, _mm_srli_epi32(vregs, 4)), _mm_set1_epi8(0x0F));

		// compare with GIF_REG_A_D, set hasAD if any lanes passed
		hasAD = (_mm_movemask_epi8(_mm_cmpeq_epi8(vregs, _mm_set1_epi8(GIF_REG_A_D))) != 0);

		// write out unpacked registers
		_mm_storeu_si128(reinterpret_cast<__m128i*>(regs), vregs);
#elif defined(ARCH_ARM64)
		// zero out bits for registers which shouldn't be tested
		u64 REGS64;
		std::memcpy(&REGS64, tag.REGS, sizeof(u64));
		REGS64 &= (0xFFFFFFFFFFFFFFFFULL >> (64 - nRegs * 4));
		uint8x16_t vregs = vreinterpretq_u8_u64(vsetq_lane_u64(REGS64, vdupq_n_u64(0), 0));

		// get upper nibbles, interleave with lower nibbles, clear upper bits from low nibbles
		vregs = vandq_u8(vzip1q_u8(vregs, vshrq_n_u8(vregs, 4)), vdupq_n_u8(0x0F));

		// compare with GIF_REG_A_D, set hasAD if any lanes passed
		const uint8x16_t comp = vceqq_u8(vregs, vdupq_n_u8(GIF_REG_A_D));
		hasAD = vmaxvq_u8(comp) & 1;

		// write out unpacked registers
		vst1q_u8(regs, vregs);
#else
		// Reference C implementation.
		hasAD = false;
		u32 t = tag.REGS[0];
		u32 i = 0;
		u32 j = std::min<u32>(nRegs, 8);
		for (; i < j; i++)
		{
			regs[i] = t & 0xf;
			hasAD |= (regs[i] == GIF_REG_A_D);
			t >>= 4;
		}
		t = tag.REGS[1];
		j = nRegs;
		for (; i < j; i++)
		{
			regs[i] = t & 0xf;
			hasAD |= (regs[i] == GIF_REG_A_D);
			t >>= 4;
		}
#endif
	}
};

struct GS_Packet
{
	// PERF note: this struct is copied various time in hot path. Don't add
	// new field

	u32 offset;     // Path buffer offset for start of packet
	u32 size;       // Full size of GS-Packet
	s32 cycles;     // EE Cycles taken to process this GS packet
	s32 readAmount; // Dummy read-amount data needed for proper buffer calculations
	GS_Packet() { Reset(); }
	void Reset() { std::memset(this, 0, sizeof(*this)); }
};

struct GS_SIGNAL
{
	u32 data[2];
	bool queued;
	void Reset() { std::memset(this, 0, sizeof(*this)); }
};

struct GS_FINISH
{
	bool gsFINISHFired;
	bool gsFINISHPending;

	void Reset() { std::memset(this, 0, sizeof(*this)); }
};

static __fi void incTag(u32& offset, u32& size, u32 incAmount)
{
	size += incAmount;
	offset += incAmount;
}

// PS5 port (vk-285-90): the MTVU fake-packet counts of the three paths (only PATH1's is ever non-zero), in
// place of Gif_Path_MTVU::fakePackets, on a cache line of their own. The EE thread counts every VU1
// program's packet up and down, and the old field shared its line with PATH1's gsPack and gifTag, which the
// VU thread writes on every XGKICK: a cross-core miss per program in vk-285-89's Shadow of the Colossus EE
// profile (~1.2 million programs a second). Only the EE thread (and the savestate code on it) touches them.
// Gif_Path_MTVU keeps its (now unused) field, so Gif_Path's layout and the savestate format stay the same.
struct alignas(64) OrbisGifFakeCounts
{
	u32 count[3];
	u32 pad[13];
};
extern OrbisGifFakeCounts g_orbis_gif_fake;

// 606 in the app, "GIF quieto": a program's packet (GIF_TRANS_MTVU) while a texture goes in by PATH3 in slices (IMT) and the rest of it isn't
// here yet. Execute looks at that texture's tag twice and changes the active path three times to end where it was, with the packet sent (Need
// for Speed Most Wanted: 64 % of the programs). Once Execute has left things so, the next packets are just sent; if it left the packet waiting
// for its turn (a DIRECT halfway, no slices), they are just counted. Until something moves: new data for a path, another Execute, GIF_STAT, a
// reset or a loaded state. EE thread. vm-gif-quieto-no turns it off.
struct ForjaGifQuieto
{
	std::atomic<u32> on{0}; // from the game's start (main.cpp)
	u32 is = 0; // what Execute left, if nothing has moved since: 1, a program's packet waiting; 2, sent between two slices of PATH3
	u32 stat = 0; // GIF_STAT then
	u32 n = 0; // packets without Execute
};
extern ForjaGifQuieto g_forja_gif_quieto;

struct Gif_Path_MTVU
{
	u32 fakePackets; // PS5 port (vk-285-90): unused, see g_orbis_gif_fake (kept for the layout)
	GS_Packet fakePacket;
	// Set a size based on MTGS but keep a factor 2 to avoid too waste to much
	// memory overhead. Note the struct is instantied 3 times (for each gif
	// path)
	ringbuffer_base<GS_Packet, MTGS::RingBufferSize / 2> gsPackQueue;
	Gif_Path_MTVU() { Reset(); }
	void Reset()
	{
		fakePackets = 0;
		gsPackQueue.reset();
		fakePacket.Reset();
		fakePacket.size = ~0u; // Used to indicate that its a fake packet
	}
};

struct Gif_Path
{
	std::atomic<int> readAmount; // Amount of data MTGS still needs to read
	u8* buffer;                  // Path packet buffer
	u32 buffSize;                // Full size of buffer
	u32 buffLimit;               // Cut off limit to wrap around
	u32 curSize;                 // Used buffer in bytes
	u32 curOffset;               // Offset of current gifTag
	u32 dmaRewind;               // Used by path3 when only part of a DMA chain is used
	Gif_Tag gifTag;              // Current GS Primitive tag
	GS_Packet gsPack;            // Current GS Packet info
	GIF_PATH idx;                // Gif Path Index
	GIF_PATH_STATE state;        // Path State
	Gif_Path_MTVU mtvu;          // Must be last for saved states

	static void ForjaLayout(); // 381 in the app: checks that no member came after mtvu (Gif_Unit.cpp)
	Gif_Path() { Reset(); }
	~Gif_Path() { _aligned_free(buffer); }

	void Init(GIF_PATH _idx, u32 _buffSize, u32 _buffSafeZone)
	{
		idx = _idx;
		buffSize = _buffSize;
		buffLimit = _buffSize - _buffSafeZone;
		buffer = (u8*)_aligned_malloc(buffSize, 16);
		Reset();
	}

	void Reset(bool softReset = false)
	{
		state = GIF_PATH_IDLE;
		if (softReset)
		{
			if (!isMTVU()) // MTVU Freaks out if you try to reset it, so let's just let it transfer
			{
				GUNIT_WARN("Gif Path %d - Soft Reset", idx + 1);
				gifTag.Reset();
				gsPack.Reset();
				curSize = curOffset;
				gsPack.offset = curOffset;
			}
			return;
		}
		mtvu.Reset();
		if (static_cast<u32>(idx) < 3) // vk-285-90 (idx is 0 when the constructor runs, before Init)
			g_orbis_gif_fake.count[idx] = 0;
		curSize = 0;
		curOffset = 0;
		readAmount = 0;
		gifTag.Reset();
		gsPack.Reset();
	}

	bool isMTVU() const { return !idx && THREAD_VU1; }
	s32 getReadAmount() { return readAmount.load(std::memory_order_acquire) + gsPack.readAmount + (idx ? 0 : g_forja_pend_read); }

	// 381 in the app, "VU1 ligero": the packets of up to 8 of a list's programs told to the MTGS at once (readAmount and semaXGkick are on
	// lines the GS thread also writes: two locked adds a program). The VU thread's; ForjaFlushBatchMTVU before it waits on anything.
	// NO member may be added to this struct: gifPathFreeze saves all of it but mtvu, and every save state would stop loading.
	void ForjaFlushBatchMTVU(); // MTVU.cpp
	__fi void ForjaFinishBatchMTVU()
	{
		g_forja_pend_read += gsPack.size + gsPack.readAmount;
		const bool seen = g_forja_vu1_pide.load(std::memory_order_relaxed) != 0; // 582 in the app
		while (!(seen ? mtvu.gsPackQueue.push_seen(gsPack) : mtvu.gsPackQueue.push(gsPack)))
		{
			ForjaFlushBatchMTVU();
			_mm_pause();
		}
		gsPack.Reset();
		gsPack.offset = curOffset;
		if (++g_forja_pend >= 8)
			ForjaFlushBatchMTVU();
	}
	bool hasDataRemaining() const { return curOffset < curSize; }
	bool isDone() const { return isMTVU() ? !g_orbis_gif_fake.count[GIF_PATH_1] : (!hasDataRemaining() && (state == GIF_PATH_IDLE || state == GIF_PATH_WAIT)); }

	// Waits on the MTGS to process gs packets
	// PS5 port (vk-285-124, AI-assisted): `target` is the most getReadAmount() can be for the caller's room check to
	// pass. On the EE thread the wait ends once the GS thread has read that far (Gif_MTGS_WaitRead, MTGS.cpp) instead
	// of draining the whole ring: GTA Liberty City Stories with Instant DMA pushes ~200 MB/s through PATH2, so this
	// buffer wrapped ~23 times a second and each wrap emptied the GS thread's ring (~11 ms of the EE waiting, then the
	// GS thread idle until the EE caught up again: 26% and 16% of the two threads).
	void mtgsReadWait(s32 target)
	{
		const unsigned long long wait_t0 = __builtin_ia32_rdtsc();
		if (!idx && (g_forja_pend_read || g_forja_pend)) // 381 in the app
			ForjaFlushBatchMTVU();
		const bool waited = !isMTVU() && Gif_MTGS_WaitRead(readAmount, gsPack.readAmount, target);
		g_forja_gif_wait_ticks[idx] += __builtin_ia32_rdtsc() - wait_t0;
		if (waited)
			return;
		if (IsDevBuild)
		{
			DevCon.WriteLn(Color_Red, "Gif Path[%d] - MTGS Wait! [r=0x%x]", idx + 1, getReadAmount());
			Gif_MTGS_Wait(isMTVU());
			DevCon.WriteLn(Color_Green, "Gif Path[%d] - MTGS Wait! [r=0x%x]", idx + 1, getReadAmount());
			return;
		}
		Gif_MTGS_Wait(isMTVU());
	}

	// Moves packet data to start of buffer
	void RealignPacket()
	{
		GUNIT_LOG("Path Buffer: Realigning packet!");
		s32 offset = curOffset - gsPack.size;
		s32 sizeToAdd = curSize - offset;
		s32 intersect = sizeToAdd - offset;
		if (intersect < 0)
			intersect = 0;
		for (;;)
		{
			s32 frontFree = offset - getReadAmount();
			if (frontFree >= sizeToAdd - intersect)
				break;
			mtgsReadWait(offset - (sizeToAdd - intersect)); // vk-285-124: frontFree >= sizeToAdd - intersect
		}
		if (offset < (s32)buffLimit)
		{ // Needed for correct readAmount values
			if (isMTVU())
				gsPack.readAmount += buffLimit - offset;
			else
				Gif_AddBlankGSPacket(buffLimit - offset, idx);
		}
		//DevCon.WriteLn("Realign Packet [%d]", curSize - offset);
		if (intersect)
			memmove(buffer, &buffer[offset], curSize - offset);
		else
			memcpy(buffer, &buffer[offset], curSize - offset);
		curSize -= offset;
		curOffset = gsPack.size;
		gsPack.offset = 0;
	}

	// 581 in the app, "Anillo caliente": the packets went round all of the buffer's 8 MB, so each of their lines came from memory for the VU1's
	// thread and again for the GS thread. When a run starts and the GS thread is at most a quarter of the hot part behind, the next one goes to
	// the start: while it keeps up they stay in the L2 that both cores share. If it falls behind afterwards, the buffer is filled up to its end as
	// always; the start can only make this thread wait for that last quarter. The jump is told as RealignPacket does.
	__fi void ForjaBackMTVU()
	{
		const u32 hot = g_forja_vu1_hot.load(std::memory_order_relaxed);
		if (hot == 0 || curOffset < hot || gsPack.size != 0 || curSize != curOffset || curOffset >= buffLimit || g_forja_pend != 0 || !isMTVU())
			return; // g_forja_pend: with a list's packets, once for each batch told: readAmount is on a line of the GS thread's
		if (getReadAmount() > static_cast<s32>(hot / 4))
			return;
		gsPack.readAmount += buffLimit - curOffset;
		curSize = 0;
		curOffset = 0;
		gsPack.offset = 0;
		g_forja_vu1_hot_turns++;
	}

	void CopyGSPacketData(u8* pMem, u32 size, bool aligned = false)
	{
		if (!idx) // 581 in the app
			ForjaBackMTVU();
		else
			g_forja_gif_quieto.is = 0; // 606 in the app
		if (curSize + size > buffSize)
		{ // Move gsPack to front of buffer
			GUNIT_LOG("CopyGSPacketData: Realigning packet!");
			RealignPacket();
		}
		for (;;)
		{
			s32 offset = curOffset - gsPack.size;
			s32 readPos = offset - getReadAmount();
			if (readPos >= 0)
				break; // MTGS is reading in back of curOffset
			if ((s32)buffLimit + readPos > (s32)curSize + (s32)size)
				break;      // Enough free front space
			// 589 in the app: nothing told is left to read, so only this run's own packet is in the buffer and the place after it is free. The gap
			// that ForjaBackMTVU and RealignPacket count is given back when the GS thread reads this packet, which isn't told yet: a run longer
			// than where the jump was made waited for it forever (from 512 KB on with "Anillo caliente", from 4 MB on before).
			if (isMTVU() && curSize + size <= buffSize && g_forja_pend_read == 0 && readAmount.load(std::memory_order_acquire) == 0)
				break;
			// Let MTGS run to free up buffer space. vk-285-124: either check above passes once getReadAmount() is at
			// most offset (readPos >= 0) or below buffLimit + offset - curSize - size.
			mtgsReadWait(std::max<s32>(offset, (s32)buffLimit + offset - (s32)curSize - (s32)size - 1));
		}
		pxAssertMsg(curSize + size <= buffSize, "Gif Path Buffer Overflow!");
		// PS5 port (vk-285-99): the next copy's lines, 1 KB on, asked for with write intent (see
		// VU_Thread::ReserveSpace); the buffer is written in order and its lines are long out of the caches.
		// vk-285-100: flags/nopfw turns these off, live.
		if (g_orbis_pfw.load(std::memory_order_relaxed))
			for (u32 at = (curSize + 1024) & ~63u, end = std::min<u32>(curSize + size + 1024, buffSize); at < end; at += 64)
				__builtin_prefetch(&buffer[at], 1, 3);
		OrbisCopy(&buffer[curSize], pMem, size); // vk-285-98 (OrbisCopy.h)
		curSize += size;
	}

	// 580 in the app, "VU1 directo": a place for size bytes of whole packets that the VU1's thread writes itself (ForjaVU1ManoShadowComun.h),
	// with CopyGSPacketData's checks and, before them, the ones of the walk after it. Null: there's something half done, the normal way.
	u8* ForjaReserveMTVU(u32 size)
	{
		if (curSize != curOffset || (curSize & 15) != 0) [[unlikely]]
			return nullptr;
		ForjaBackMTVU();
		if (curOffset > buffLimit || curSize + size > buffSize) [[unlikely]]
			RealignPacket();
		for (;;)
		{
			const s32 offset = curOffset - gsPack.size;
			const s32 readPos = offset - getReadAmount();
			if (readPos >= 0 || (s32)buffLimit + readPos > (s32)curSize + (s32)size)
				break;
			if (curSize + size <= buffSize && g_forja_pend_read == 0 && readAmount.load(std::memory_order_acquire) == 0) // 589: as there
				break;
			mtgsReadWait(std::max<s32>(offset, (s32)buffLimit + offset - (s32)curSize - (s32)size - 1));
		}
		return &buffer[curSize];
	}
	__fi void ForjaCommitMTVU(u32 size)
	{
		curSize += size;
		incTag(curOffset, gsPack.size, size);
		gifTag.isValid = false;
	}

	// If completed a GS packet (with EOP) then set done to true
	// MTVU: This function only should be called called on EE thread
	GS_Packet ExecuteGSPacket(bool& done)
	{
		u32& fakePackets = g_orbis_gif_fake.count[idx]; // vk-285-90
		if (fakePackets)
		{ // For MTVU mode...
			fakePackets--;
			done = true;
			return mtvu.fakePacket;
		}
		pxAssert(!isMTVU());
		for (;;)
		{
			if (!gifTag.isValid)
			{ // Need new Gif Tag
				// We don't have enough data for a Gif Tag
				if (curOffset + 16 > curSize)
				{
					//GUNIT_LOG("Path Buffer: Not enough data for gif tag! [%d]", curSize-curOffset);
					GUNIT_WARN("PATH %d not enough data pre tag, available %d wanted %d", gifRegs.stat.APATH, curSize - curOffset, 16);
					return gsPack;
				}

				// Move packet to start of buffer
				if (curOffset > buffLimit)
				{
					RealignPacket();
				}

				gifTag.setTag(&buffer[curOffset], 1);

				state = (GIF_PATH_STATE)(gifTag.tag.FLG + 1);
				GUNIT_WARN("PATH %d New tag State %d FLG %d EOP %d NLOOP %d", gifRegs.stat.APATH, gifRegs.stat.APATH, state, gifTag.tag.FLG, gifTag.tag.EOP, gifTag.tag.NLOOP);
				// We don't have enough data for a complete GS packet
				if (!gifTag.hasAD && curOffset + 16 + gifTag.len > curSize)
				{
					gifTag.isValid = false; // So next time we test again
					GUNIT_WARN("PATH %d not enough data, available %d wanted %d", gifRegs.stat.APATH, curSize - curOffset, 16 + gifTag.len);
					return gsPack;
				}

				incTag(curOffset, gsPack.size, 16); // Tag Size
				gsPack.cycles += 2 + gifTag.cycles; // Tag + Len ee-cycles
			}

			if (gifTag.hasAD)
			{ // Only can be true if GIF_FLG_PACKED
				bool dblSIGNAL = false;
				// 492 in the app: a tag of only A+D (what games send their registers with), without the steps' bookkeeping for each: of the
				// registers only 0x50-0x62 do anything in Gif_HandlerAD. Bully: ~1 million a second, 0.9 % of the EE thread in the loop below.
				if (gifTag.nRegs == 1 && gifTag.regs[0] == GIF_REG_A_D && g_forja_ahorro_on && !isMTVU())
				{
					const u32 have = std::min((curSize - curOffset) / 16, gifTag.nLoop);
					u8* q = &buffer[curOffset];
					u32 i = 0;
					while (i < have)
					{
						const u32 r = static_cast<u32>(q[8]) - GIF_A_D_REG_BITBLTBUF;
						if (r <= GIF_A_D_REG_LABEL - GIF_A_D_REG_BITBLTBUF && Gif_HandlerAD(q)) [[unlikely]]
							dblSIGNAL = true;
						i++;
						q += 16;
						if (dblSIGNAL) [[unlikely]]
							break;
					}
					incTag(curOffset, gsPack.size, i * 16);
					gifTag.nLoop -= i;
					if (gifTag.nLoop && !dblSIGNAL)
						return gsPack; // not enough data, as below
				}
				while (gifTag.nLoop && !dblSIGNAL)
				{
					if (curOffset + 16 > curSize)
					{
						GUNIT_WARN("PATH %d not enough data AD, available %d wanted %d", gifRegs.stat.APATH, curSize - curOffset, 16);
						return gsPack; // Exit Early
					}
					if (gifTag.curReg() == GIF_REG_A_D)
					{
						if (!isMTVU())
							dblSIGNAL = Gif_HandlerAD(&buffer[curOffset]);
					}
					incTag(curOffset, gsPack.size, 16); // 1 QWC
					gifTag.packedStep();
				}
				if (dblSIGNAL && !(gifTag.tag.EOP && !gifTag.nLoop))
				{
					GUNIT_WARN("PATH %d early exit (double signal)", gifRegs.stat.APATH);
					return gsPack; // Exit Early
				}
			}
			else
				incTag(curOffset, gsPack.size, gifTag.len); // Data length

			// Reload gif tag next loop
			gifTag.isValid = false;

			if (gifTag.tag.EOP)
			{
				GS_Packet t = gsPack;
				done = true;

				dmaRewind = 0;

				gsPack.Reset();
				gsPack.offset = curOffset;
				GUNIT_WARN("EOP PATH %d", gifRegs.stat.APATH);
				//Path 3 Masking is timing sensitive, we need to simulate its length! (NFSU2/Outrun 2006)

				if ((gifRegs.stat.APATH - 1) == GIF_PATH_3)
				{
					state = GIF_PATH_WAIT;

					if (curSize - curOffset > 0 && (gifRegs.stat.M3R || gifRegs.stat.M3P))
					{
						//Including breaking packets early (Rewind DMA to pick up where left off)
						//but only do this when the path is masked, else we're pointlessly slowing things down.
						dmaRewind = curSize - curOffset;
						curSize = curOffset;
					}
				}
				else
					state = GIF_PATH_IDLE;

				return t; // Complete GS packet
			}
		}
	}

	// 218 in the app: ExecuteGSPacketMTVU for a whole packet of size bytes just copied, whose walk in VU1 memory found no A+D write
	// the handler acts on (Gif_Unit::ForjaXgkickWalk). The walk would only move curOffset and gsPack.size over every tag up to the
	// EOP, which is the end of the copy: the same end, at once. herramientas/de-las-sesiones/2026-11-27/xgkick tests the two.
	void ForjaExecuteKnownMTVU(u32 size)
	{
		if (curOffset > buffLimit)
			RealignPacket();
		incTag(curOffset, gsPack.size, size);
		gifTag.isValid = false;
	}

	// MTVU: Gets called on VU XGkicks on MTVU thread
	void ExecuteGSPacketMTVU()
	{
		// Move packet to start of buffer
		if (curOffset > buffLimit)
		{
			RealignPacket();
		}
		for (;;)
		{ // needed to be processed by pcsx2...
			if (curOffset + 16 > curSize)
				break;
			gifTag.setTag(&buffer[curOffset], 1);

			if (!gifTag.hasAD && curOffset + 16 + gifTag.len > curSize)
				break;
			incTag(curOffset, gsPack.size, 16); // Tag Size

			if (gifTag.hasAD)
			{ // Only can be true if GIF_FLG_PACKED
				while (gifTag.nLoop)
				{
					if (curOffset + 16 > curSize)
						break; // Exit Early
					if (gifTag.curReg() == GIF_REG_A_D)
					{
						// pxAssertMsg(Gif_HandlerAD_Debug(&buffer[curOffset]), "Unhandled GIF packet");
						Gif_HandlerAD_MTVU(&buffer[curOffset]);
					}
					incTag(curOffset, gsPack.size, 16); // 1 QWC
					gifTag.packedStep();
				}
			}
			else
				incTag(curOffset, gsPack.size, gifTag.len); // Data length
			if (curOffset >= curSize)
				break;
			if (gifTag.tag.EOP)
				break;
		}
		pxAssert(curOffset == curSize);
		gifTag.isValid = false;
	}

	// MTVU: Gets called after VU1 execution on MTVU thread
	void FinishGSPacketMTVU()
	{
		// Performance note: fetch_add atomic operation might create some stall for atomic
		// operation in gsPack.push
		readAmount.fetch_add(gsPack.size + gsPack.readAmount, std::memory_order_acq_rel);
		while (!mtvu.gsPackQueue.push(gsPack))
			_mm_pause(); // (AI-assisted) relax spin wait to relieve memory bus pressure; needs proper testing

		gsPack.Reset();
		gsPack.offset = curOffset;
	}

	// MTVU: Gets called by MTGS thread
	GS_Packet GetGSPacketMTVU()
	{
		// FIXME is the error path useful ?
		if (!mtvu.gsPackQueue.empty())
		{
			return mtvu.gsPackQueue.front();
		}

		Console.Error("MTVU: Expected gsPackQueue to have elements!");
		pxAssert(0);
		return GS_Packet(); // gsPack.size will be 0
	}

	// MTVU: Gets called by MTGS thread
	void PopGSPacketMTVU()
	{
		mtvu.gsPackQueue.pop();
	}

	// MTVU: Returns the amount of pending
	// GS Packets that MTGS hasn't yet processed
	u32 GetPendingGSPackets()
	{
		return (u32)mtvu.gsPackQueue.size();
	}
};

struct Gif_Unit
{
	Gif_Path gifPath[3];
	GS_SIGNAL gsSIGNAL; // Stalling Signal
	GS_FINISH gsFINISH; // Finish Signal
	tGIF_STAT& stat;
	GIF_TRANSFER_TYPE lastTranType; // Last Transfer Type

	Gif_Unit()
		: gsSIGNAL()
		, gsFINISH()
		, stat(gifRegs.stat)
		, lastTranType(GIF_TRANS_INVALID)
	{
		gifPath[0].Init(GIF_PATH_1, _1mb * 9, _1mb + _1kb);
		// Forja SX2 (compilation 100): 24 MB, not 9. When it fills the EE waits for the GS (Gif_MTGS_WaitRead): at 36 % in Guitar Hero, with no
		// frame repeated, 2.8 of the EE's 22.8 ms; without them it would be at its 20 ms. PATH3 at 24 MB (the 99) changed nothing.
		gifPath[1].Init(GIF_PATH_2, _1mb * 24, _1mb + _1kb);
		// Compilation 101: this one too. With PATH2 at 24 MB (the 100) the EE's wait in Guitar Hero at 36 % fell from 2.8 to 0.5 ms a frame, and
		// what's left is here (path3=2.0 in its heavy stretches, 2026-10-31). The free flexible memory didn't change (47 MB).
		gifPath[2].Init(GIF_PATH_3, _1mb * 24, _1mb + _1kb);
	}

	// Enable softReset when resetting during game emulation
	void Reset(bool softReset = false)
	{
		GUNIT_WARN(Color_Red, "Gif Unit Reset!!! [soft=%d]", softReset);
		ResetRegs();
		g_forja_gif_quieto.is = 0; // 606 in the app
		gsSIGNAL.Reset();
		gsFINISH.Reset();
		gifPath[0].Reset(softReset);
		gifPath[1].Reset(softReset);
		gifPath[2].Reset(softReset);
		if (!softReset)
		{
			lastTranType = GIF_TRANS_INVALID;
		}
		//If the VIF has paused waiting for PATH3, recheck it after the reset has occurred (Eragon)
		if (vif1Regs.stat.VGW)
		{
			if (!(cpuRegs.interrupt & (1 << DMAC_VIF1)))
				CPU_INT(DMAC_VIF1, 1);
		}
	}

	// Resets Gif HW Regs
	// Warning: Do not mess with the DMA here, the reset does *NOT* touch this.
	void ResetRegs()
	{
		gifRegs.stat.reset();
		gifRegs.ctrl.reset();
		gifRegs.mode.reset();
		CSRreg.FIFO = CSR_FIFO_EMPTY; // This is the GIF unit side FIFO, not DMA!
	}

	// Adds a finished GS Packet to the MTGS ring buffer
	__fi void AddCompletedGSPacket(GS_Packet& gsPack, GIF_PATH path)
	{
		if (gsPack.size == ~0u)
			Gif_AddGSPacketMTVU(gsPack, path);
		else
			Gif_AddCompletedGSPacket(gsPack, path);
		if (PRINT_GIF_PACKET)
			Gif_ParsePacket(gsPack, path);
	}

	// 218 in the app: the walk of an XGKICK packet in VU1 memory, once. Returns what GetGSPacketSize(GIF_PATH_1, pMem, offset, ~0u,
	// true) returns with the VU1 recompiler and without the XgKick fix (the size up to the first EOP; 0, counted, past 16 KB), and
	// needs_ad: an A+D write in it to SIGNAL, FINISH or LABEL, or to a register from 0x63 up other than 0x7f (the ones
	// Gif_HandlerAD_MTVU acts on or warns about). Without one, ExecuteGSPacketMTVU's walk does nothing but move on.
	u32 ForjaXgkickWalk(u8* pMem, u32 offset, bool& needs_ad)
	{
		u32 curSize = 0;
		bool ad = false;
		needs_ad = false;
		for (;;)
		{
			Gif_Tag gifTag(&pMem[offset & 0x3fffu], true); // analyzed: hasAD and the registers
			const u32 data = offset + 16;
			incTag(offset, curSize, 16 + gifTag.len);
			if (curSize >= 0x4000)
			{
				const u32 times = g_forja_gif_exceeded.fetch_add(1, std::memory_order_relaxed) + 1;
				if (times <= 16 || (times & 0x3fffu) == 0)
					DevCon.Warning("Gif Unit - GS packet size exceeded VU memory size! (%u times)", times);
				return 0;
			}
			if (gifTag.hasAD && !needs_ad)
			{
				ad = true;
				u32 q = data;
				for (u32 loop = 0; loop < gifTag.nLoop && !needs_ad; loop++)
				{
					for (u32 r = 0; r < gifTag.nRegs; r++, q += 16)
					{
						if (gifTag.regs[r] != GIF_REG_A_D)
							continue;
						const u8 reg = pMem[(q + 8) & 0x3fffu] & 0x7f;
						if (reg >= 0x60 && reg != 0x7f)
							needs_ad = true;
					}
				}
			}
			if (gifTag.tag.EOP)
			{
				g_forja_xgk_packets.store(g_forja_xgk_packets.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
				if (ad)
					g_forja_xgk_ad.store(g_forja_xgk_ad.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
				if (needs_ad)
					g_forja_xgk_handler.store(g_forja_xgk_handler.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
				return curSize;
			}
		}
	}

	// 379 in the app, "VU1 ligero": ForjaXgkickWalk's size for one PACKED tag with EOP and a register list seen before without A+D; 0: walk it.
	__fi u32 ForjaXgkickQuick(u8* pMem, u32 offset)
	{
		// 381: the first word by itself (the program has just written it: a wider read would wait for that write to reach the cache).
		u32 first, up;
		u64 regs;
		std::memcpy(&first, &pMem[offset & 0x3fffu], 4);
		std::memcpy(&up, &pMem[(offset & 0x3fffu) + 4], 4);
		if (!(first & 0x8000u) || (up & 0x0c000000u)) // no EOP, or not PACKED
			return 0;
		std::memcpy(&regs, &pMem[(offset & 0x3fffu) + 8], 8);
		const u32 nreg = up >> 28, nregs = nreg ? nreg : 16;
		u64 x = regs ^ 0xeeeeeeeeeeeeeeeeull; // a digit of the list that is A+D (0xe) becomes 0
		if (nreg)
			x |= ~0ull << (nreg * 4);
		if ((x - 0x1111111111111111ull) & ~x & 0x8888888888888888ull)
			return 0;
		const u32 size = 16 + (first & 0x7fffu) * nregs * 16;
		return size < 0x4000 ? size : 0;
	}

	// Returns GS Packet Size in bytes
	u32 GetGSPacketSize(GIF_PATH pathIdx, u8* pMem, u32 offset = 0, u32 size = ~0u, bool flush = false)
	{
		u32 memMask = pathIdx ? ~0u : 0x3fffu;
		u32 curSize = 0;
		for (;;)
		{
			Gif_Tag gifTag(&pMem[offset & memMask]);
			incTag(offset, curSize, 16 + gifTag.len); // Tag + Data length
			if (pathIdx == GIF_PATH_1 && curSize >= 0x4000)
			{
				// Forja SX2 (compilation 61): said 16 times, then once every 16384. Crash Nitro Kart said it ~200,000 times in
				// three minutes and 8 million in another try (2026-10-20, a damaged save state): writing the log held the
				// emulator back on top of the broken picture, and the L3+R3 menu no longer opened. The count tells main.cpp
				// (CheckLoadedState) that a state did not load well.
				const u32 times = g_forja_gif_exceeded.fetch_add(1, std::memory_order_relaxed) + 1;
				if (times <= 16 || (times & 0x3fffu) == 0)
					DevCon.Warning("Gif Unit - GS packet size exceeded VU memory size! (%u times)", times);
				return 0; // Bios does this... (Fixed if you delay vu1's xgkick by 103 vu cycles)
			}
			if (curSize >= size)
				return size;
			if(((flush && gifTag.tag.EOP) || !flush) && (CHECK_XGKICKHACK || !REC_VU1))
			{
				return curSize | ((u32)gifTag.tag.EOP << 31);
			}
			if (gifTag.tag.EOP )
			{
				return curSize;
			}
		}
	}

	// PS5 port (vk-285-90): a VU1 program's MTVU packet (VU_Thread::ExecuteVU, on the EE thread) when the GIF
	// is idle, no other MTVU packet is pending and PATH2 and PATH3 have nothing to send (or PATH3 is masked):
	// the steps Execute's arbitration takes in that case -- PATH1 takes the packet and hands it to the MTGS,
	// the GIF goes idle again, VIF1 is rechecked if it waits on the GIF, and FINISH is raised if nothing is
	// queued -- without its loop and without reading PATH1's fields, which the VU thread writes on every
	// XGKICK (in MTVU mode PATH1's state never leaves IDLE, so the packet is always added). vk-285-89's
	// Shadow of the Colossus EE profile: Execute and ExecuteGSPacket were ~7.5% of the EE thread at ~1.2
	// million programs a second. Anything else takes Execute as before. Needs proper testing.
	u64 orbis_mtvu_fast = 0, orbis_mtvu_slow = 0; // per-second counts for the [eestat] line (EE thread)
	__fi bool OrbisMtvuFastPacket()
	{
		const tGIF_STAT s = stat; // one load; everything below reads this copy
		if (s.APATH != 0 || s.PSE || s.DIR || gsSIGNAL.queued) // idle and CanDoGif()
			return false;
		if (g_orbis_gif_fake.count[GIF_PATH_1] != 0 || !gifPath[GIF_PATH_2].isDone())
			return false;
		const bool p3_done = gifPath[GIF_PATH_3].isDone();
		if (!p3_done && !((s.M3R || s.M3P) && (gifPath[GIF_PATH_3].state == GIF_PATH_IDLE ||
								gifPath[GIF_PATH_3].state == GIF_PATH_WAIT))) // Path3Masked()
			return false;

		gifPath[GIF_PATH_3].dmaRewind = 0;
		// Execute: OPH set, PATH1 chosen (P1Q cleared), its packet added, then APATH and OPH cleared. Nothing
		// in between reads or writes GIF_STAT (the MTGS send may wait on the GS thread, which doesn't touch it).
		Gif_AddGSPacketMTVU(gifPath[GIF_PATH_1].mtvu.fakePacket, GIF_PATH_1); // the packet itself isn't read
		tGIF_STAT ns = s;
		ns.P1Q = 0;
		ns.OPH = 0;
		stat._u32 = ns._u32; // one store (no byte stores followed by a wider load)
		if (vif1Regs.stat.VGW && !(cpuRegs.interrupt & (1 << DMAC_VIF1)))
			CPU_INT(DMAC_VIF1, 1);
		if (p3_done && !s.P2Q && !s.P3Q) // !checkPaths(1, 1, 1, true), P1Q now clear
			Gif_FinishIRQ();
		orbis_mtvu_fast++;
		return true;
	}

	// Specify the transfer type you are initiating
	// The return value is the amount of data (in bytes) that was processed
	// If transfer cannot take place at this moment the return value is 0
	u32 TransferGSPacketData(GIF_TRANSFER_TYPE tranType, u8* pMem, u32 size, bool aligned = false)
	{
		if (THREAD_VU1)
		{
			Gif_Path& path1 = gifPath[GIF_PATH_1];
			if (tranType == GIF_TRANS_XGKICK)
			{ // This is on the MTVU thread
				path1.CopyGSPacketData(pMem, size, aligned);
				path1.ExecuteGSPacketMTVU();
				return size;
			}
			if (tranType == GIF_TRANS_MTVU)
			{ // This is on the EE thread
				if (OrbisMtvuFastPacket()) // vk-285-90
					return 0;
				orbis_mtvu_slow++;
				g_orbis_gif_fake.count[GIF_PATH_1]++; // vk-285-90: was path1.mtvu.fakePackets
				ForjaGifQuieto& q = g_forja_gif_quieto; // 606 in the app
				if (q.is && q.stat == stat._u32 && !gsSIGNAL.queued)
				{
					q.n++;
					gifPath[GIF_PATH_3].dmaRewind = 0; // as Execute
					if (q.is == 2)
					{
						g_orbis_gif_fake.count[GIF_PATH_1]--;
						Gif_AddGSPacketMTVU(gifPath[GIF_PATH_1].mtvu.fakePacket, GIF_PATH_1);
						if (!stat.P2Q) // !checkPaths(1, 1, 0, true): PATH1 and PATH2 are done, and P1Q is clear
							Gif_FinishIRQ();
					}
					return 0;
				}
				if (CanDoGif())
				{
					Execute(false, true);
					if (q.on.load(std::memory_order_relaxed) && stat.APATH >= 2 && !gsSIGNAL.queued)
					{
						const Gif_Path& p3 = gifPath[GIF_PATH_3];
						q.stat = stat._u32;
						if (g_orbis_gif_fake.count[GIF_PATH_1] != 0)
							q.is = 1;
						else if (stat.APATH == 3 && CanDoP3Slice() && !p3.gsPack.size && !p3.gifTag.isValid && !stat.P1Q && gifPath[GIF_PATH_2].isDone())
							q.is = 2;
					}
				}
				return 0;
			}
		}

		GUNIT_LOG("%s - [path=%d][size=%d]", Gif_TransferStr[(tranType >> 8) & 0xf], (tranType & 3) + 1, size);
		if (size == 0)
		{
			GUNIT_WARN("Gif Unit - Size == 0");
			return 0;
		}
		if (!CanDoGif())
		{
			GUNIT_WARN("Gif Unit - Signal or PSE Set or Dir = GS to EE");
		}
		//pxAssertDev((stat.APATH==0) || checkPaths(1,1,1), "Gif Unit - APATH wasn't cleared?");
		lastTranType = tranType;

		if (tranType == GIF_TRANS_FIFO)
		{
			if (!CanDoPath3())
				DevCon.Warning("Gif Unit - Path 3 FIFO transfer while !CanDoPath3()");
		}
		if (tranType == GIF_TRANS_DMA)
		{
			if (!CanDoPath3())
			{
				if (!Path3Masked())
					stat.P3Q = 1;
				return 0;
			} // DMA Stall
			  //if (stat.P2Q) DevCon.WriteLn("P2Q while path 3");
		}
		if (tranType == GIF_TRANS_XGKICK)
		{
			if (!CanDoPath1())
			{
				stat.P1Q = 1;
			} // We always buffer path1 packets
		}
		if (tranType == GIF_TRANS_DIRECT)
		{
			if (!CanDoPath2())
			{
				stat.P2Q = 1;
				return 0;
			} // Direct Stall
		}
		if (tranType == GIF_TRANS_DIRECTHL)
		{
			if (!CanDoPath2HL())
			{
				stat.P2Q = 1;
				return 0;
			} // DirectHL Stall
		}

		gifPath[tranType & 3].CopyGSPacketData(pMem, size, aligned);
		size -= Execute(tranType == GIF_TRANS_DMA, false);
		return size;
	}

	// Checks path activity for the given paths
	// Returns an int with a bit enabled if the corresponding
	// path is not finished (needs more data/processing for an EOP)
	__fi int checkPaths(bool p1, bool p2, bool p3, bool checkQ = false)
	{
		int ret = 0;
		ret |= (p1 && !gifPath[GIF_PATH_1].isDone()) << 0;
		ret |= (p2 && !gifPath[GIF_PATH_2].isDone()) << 1;
		ret |= (p3 && !gifPath[GIF_PATH_3].isDone()) << 2;
		return ret | (checkQ ? checkQueued(p1, p2, p3) : 0);
	}

	__fi int checkQueued(bool p1, bool p2, bool p3)
	{
		int ret = 0;
		ret |= (p1 && stat.P1Q) << 0;
		ret |= (p2 && stat.P2Q) << 1;
		ret |= (p3 && stat.P3Q) << 2;
		return ret;
	}

	// Send processed GS Primitive(s) to the MTGS thread
	// Note: Only does so if current path fully completed all
	// of its given gs primitives (but didn't upload them yet)
	void FlushToMTGS()
	{
		if (!stat.APATH)
			return;
		Gif_Path& path = gifPath[stat.APATH - 1];
		if (path.gsPack.size && !path.gifTag.isValid)
		{
			AddCompletedGSPacket(path.gsPack, (GIF_PATH)(stat.APATH - 1));
			path.gsPack.offset = path.curOffset;
			path.gsPack.size = 0;
		}
	}

	// Processes gif packets and performs path arbitration
	// on EOPs or on Path 3 Images when IMT is set.
	int Execute(bool isPath3, bool isResume)
	{
		if (!CanDoGif())
		{
			DevCon.Error("Gif Unit - Signal or PSE Set or Dir = GS to EE");
			return 0;
		}
		g_forja_gif_quieto.is = 0; // 606 in the app
		bool didPath3 = false;
		bool path3Check = isPath3;
		int curPath = stat.APATH > 0 ? stat.APATH - 1 : 0; //Init to zero if no path is already set.
		gifPath[2].dmaRewind = 0;
		stat.OPH = 1;

		for (;;)
		{
			if (stat.APATH)
			{ // Some Transfer is happening
				Gif_Path& path = gifPath[stat.APATH - 1];
				bool done = false;
				GS_Packet gsPack = path.ExecuteGSPacket(done);
				if (!done)
				{
					if (stat.APATH == 3 && CanDoP3Slice() && !gsSIGNAL.queued)
					{
						if (!didPath3 && /*!Path3Masked() &&*/ checkPaths(1, 1, 0))
						{ // Path3 slicing
							didPath3 = true;
							stat.APATH = 0;
							stat.IP3 = 1;
							GUNIT_LOG(Color_Magenta, "Gif Unit - Path 3 slicing arbitration");
							if (gsPack.size > 16)
							{                                                 // Packet had other tags which we already processed
								u32 subOffset = path.gifTag.isValid ? 16 : 0; // if isValid, image-primitive not finished
								gsPack.size -= subOffset;                     // Remove the image-tag (should be last thing read)
								AddCompletedGSPacket(gsPack, GIF_PATH_3);     // Consider current packet complete
								path.gsPack.Reset();                          // Reset gs packet info
								path.curOffset -= subOffset;                  // Start the next GS packet at the image-tag
								path.gsPack.offset = path.curOffset;          // Set to image-tag
								path.gifTag.isValid = false;                  // Reload tag next ExecuteGSPacket()
								pxAssert((s32)path.curOffset >= 0);
								pxAssert(path.state == GIF_PATH_IMAGE);
								GUNIT_LOG(Color_Magenta, "Gif Unit - Sending path 3 sliced gs packet!");
							}
							continue;
						}
					}
					//FlushToMTGS();
					//DevCon.WriteLn("Incomplete GS Packet for path %d, size=%d", stat.APATH, gsPack.size);
					break; // Not finished with GS packet
				}
				//DevCon.WriteLn("Adding GS Packet for path %d", stat.APATH);
				if (gifPath[curPath].state == GIF_PATH_WAIT || gifPath[curPath].state == GIF_PATH_IDLE)
				{
					AddCompletedGSPacket(gsPack, (GIF_PATH)(stat.APATH - 1));
				}
			}
			if (!gsSIGNAL.queued && !gifPath[0].isDone())
			{
				GUNIT_WARN("Swapping to PATH 1");
				stat.APATH = 1;
				stat.P1Q = 0;
				curPath = 0;
			}
			else if (!gsSIGNAL.queued && !gifPath[1].isDone())
			{
				GUNIT_WARN("Swapping to PATH 2");
				stat.APATH = 2;
				stat.P2Q = 0;
				curPath = 1;
			}
			else if (!gsSIGNAL.queued && !gifPath[2].isDone() && !Path3Masked())
			{
				GUNIT_WARN("Swapping to PATH 3");
				stat.APATH = 3;
				stat.P3Q = 0;
				stat.IP3 = 0;
				curPath = 2;
				path3Check = true;
			}
			else
			{
				GUNIT_WARN("Finished Processing");
				// If PATH3 was stalled due to another transfer but the DMA ended, it'll never check this
				// So lets quickly check if it's currently set to path3
				if (stat.APATH == 3 || path3Check)
					gifCheckPathStatus(true);
				else
				{
					if (vif1Regs.stat.VGW)
					{
						// Check if VIF is in a cycle or is currently "idle" waiting for GIF to come back.
						if (!(cpuRegs.interrupt & (1 << DMAC_VIF1)))
							CPU_INT(DMAC_VIF1, 1);
					}

					stat.APATH = 0;
					stat.OPH = 0;
				}

				break;
			}
		}
		//Some loaders/Refresh Rate selectors and things dont issue "End of Packet" commands
		//So we look and see if the end of the last tag is all there, if so, stick it in the buffer for the GS :)
		//(Invisible Screens on Terminator 3 and Growlanser 2/3)
		if (gifPath[curPath].curOffset == gifPath[curPath].curSize)
		{
			FlushToMTGS();
		}

		if(!checkPaths(stat.APATH != 1, stat.APATH != 2, stat.APATH != 3, true))
			Gif_FinishIRQ();

		//Path3 can rewind the DMA, so we send back the amount we go back!
		if (isPath3)
			return gifPath[2].dmaRewind;
		else
			return 0;
	}

	// XGkick
	bool CanDoPath1() const
	{
		return (stat.APATH == 0 || stat.APATH == 1 || (stat.APATH == 3 && CanDoP3Slice())) && CanDoGif();
	}
	// Direct
	bool CanDoPath2() const
	{
		return (stat.APATH == 0 || stat.APATH == 2 || (stat.APATH == 3 && CanDoP3Slice())) && CanDoGif();
	}
	// DirectHL
	bool CanDoPath2HL() const
	{
		return (stat.APATH == 0 || stat.APATH == 2) && CanDoGif();
	}
	// Gif DMA
	bool CanDoPath3() const
	{
		return ((stat.APATH == 0 && !Path3Masked()) || stat.APATH == 3) && CanDoGif();
	}

	bool CanDoP3Slice() const { return stat.IMT == 1 && gifPath[GIF_PATH_3].state == GIF_PATH_IMAGE; }
	bool CanDoGif() const { return stat.PSE == 0 && stat.DIR == 0 && gsSIGNAL.queued == 0; }
	//Mask stops the next packet which hasnt started from transferring
	bool Path3Masked() const { return ((stat.M3R || stat.M3P) && (gifPath[GIF_PATH_3].state == GIF_PATH_IDLE || gifPath[GIF_PATH_3].state == GIF_PATH_WAIT)); }

	void PrintInfo(bool printP1 = 1, bool printP2 = 1, bool printP3 = 1)
	{
		u32 a = checkPaths(1, 1, 1), b = checkQueued(1, 1, 1);
		(void)a; // Don't warn about unused variable
		(void)b;
		GUNIT_LOG("Gif Unit - LastTransfer = %s, Paths = [%d,%d,%d], Queued = [%d,%d,%d]",
				  Gif_TransferStr[(lastTranType >> 8) & 0xf],
				  !!(a & 1), !!(a & 2), !!(a & 4), !!(b & 1), !!(b & 2), !!(b & 4));
		GUNIT_LOG("Gif Unit - [APATH = %d][Signal = %d][PSE = %d][DIR = %d]",
				  stat.APATH, gsSIGNAL.queued, stat.PSE, stat.DIR);
		GUNIT_LOG("Gif Unit - [CanDoGif = %d][CanDoPath3 = %d][CanDoP3Slice = %d]",
				  CanDoGif(), CanDoPath3(), CanDoP3Slice());
		if (printP1)
			PrintPathInfo(GIF_PATH_1);
		if (printP2)
			PrintPathInfo(GIF_PATH_2);
		if (printP3)
			PrintPathInfo(GIF_PATH_3);
	}

	void PrintPathInfo(GIF_PATH path)
	{
		GUNIT_LOG("Gif Path %d - [hasData = %d][state = %d]", path,
				  gifPath[path].hasDataRemaining(), gifPath[path].state);
	}
};

extern Gif_Unit gifUnit;
