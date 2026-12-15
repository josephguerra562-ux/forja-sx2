// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#pragma once

#include "GS.h"

#include "common/Threading.h"

#include <functional>

/////////////////////////////////////////////////////////////////////////////
// MTGS Threaded Class Declaration

// Uncomment this to enable the MTGS debug stack, which tracks to ensure reads
// and writes stay synchronized.  Warning: the debug stack is VERY slow.
//#define RINGBUF_DEBUG_STACK

namespace MTGS
{
	using AsyncCallType = std::function<void()>;

	enum class Command : u32
	{
		GIFPath1,
		GIFPath2,
		GIFPath3,
		VSync,
		Freeze,
		Reset, // issues a GSreset() command.
		SoftReset, // issues a soft reset for the GIF
		GSPacket,
		MTVUGSPacket,
		InitAndReadFIFO,
		AsyncCall,
	};

	struct FreezeData
	{
		freezeData* fdata;
		s32 retval; // value returned from the call, valid only after an mtgsWaitGS()
	};

	const Threading::ThreadHandle& GetThreadHandle();
	bool IsOpen();

	/// Starts the thread, if it hasn't already been started.
	void StartThread();

	/// Fully stops the thread, closing in the process if needed.
	void ShutdownThread();

	/// Re-presents the current frame. Call when things like window resizes happen to re-display
	/// the current frame with the correct proportions. Should only be called from the CPU thread.
	void PresentCurrentFrame();

	/// Waits for the GS to empty out the entire ring buffer contents.
	void WaitGS(bool syncRegs = true, bool weakWait = false, bool isMTVU = false);
	// Forja SX2 (196 in the app, "VIF en su hilo"): EE thread; wakes the GS thread if anything was queued since it last was (the EE
	// waiting for the VIF thread sends it PATH1 turns that it must take for the VU thread to go on).
	void ForjaWake();
	// Forja SX2 (248 in the app, "Avisos del VU1 en tandas"; ps4/vm/main.cpp sets s_forja_mtvu_cap): EE thread. The VU1 programs' GS
	// packet notices (Command::MTVUGSPacket, one per program: ~420,000 a second in Shadow of the Colossus' heavy view) are held and sent
	// as one command with their count. Any other send, a wait on the GS thread or on the VU thread and a VIF1 chain's end send them first,
	// so the GS thread sees the same packets in the same order; a reset drops them. 0 or 1 off.
	extern u32 s_forja_mtvu_pending, s_forja_mtvu_cap;
	extern u64 s_forja_mtvu_held, s_forja_mtvu_sends, s_forja_mtvu_why[4];
	void ForjaFlushMtvu(int why); // why: 0 the cap, 1 another send, 2 a wait, 3 a VIF1 chain's end
	inline void ForjaFlushMtvuIf(int why)
	{
		if (s_forja_mtvu_pending)
			ForjaFlushMtvu(why);
	}
	// (AI-assisted) Timed variant for hang diagnosis. Returns false on timeout.
	// Needs proper testing - does not replace the infinite WaitGS in steady state.
	bool TimedWaitGS(u32 timeout_ms, bool syncRegs = false, bool weakWait = false, bool isMTVU = false);
	void ResetGS(bool hardware_reset);

	bool WaitForOpen();
	void WaitForClose();
	void Freeze(FreezeAction mode, FreezeData& data);

	int GetCurrentVsyncQueueSize();
	void PostVsyncStart(bool registers_written);
	void InitAndReadFIFO(u8* mem, u32 qwc);

	void RunOnGSThread(AsyncCallType func);
#if defined(PCSX2_GS_MTGS_PROBE)
	// (AI-assisted) Diagnostic lifecycle only; queue/worker/synchronization remain the shared MTGS implementation.
	void SetProbeLifecycle(std::function<bool(u8*)> open, AsyncCallType close);
	void PostProbeVsync(const u8* regs, bool registers_written);
	void PostProbeGIF(const u8* data, u32 qwc);
	struct ProbeStats
	{
		u32 read_pos, write_pos, async_calls, vsyncs, wrapped_vsyncs;
		u32 gif_packets, gif_qwc, wrapped_gif_packets;
		u32 gs_packets, gs_bytes, gs_blank_packets, gs_retired_bytes, wrapped_gs_commands;
		u32 gs_path_order;
		u32 gs_path_packets[3];
	};
	// (AI-assisted) Read only after WaitGS(false) or ShutdownThread().
	ProbeStats GetProbeStats();
#endif
	void GameChanged();
	void ApplySettings();
	void ResizeDisplayWindow(u32 width, u32 height, float scale);
	void UpdateDisplayWindow();
	void SetVSyncMode(GSVSyncMode mode, bool allow_present_throttle);
	void UpdateVSyncMode();
	void SetSoftwareRendering(bool software, GSInterlaceMode interlace, bool display_message = true);
	void ToggleSoftwareRendering();
	bool SaveMemorySnapshot(u32 window_width, u32 window_height, bool apply_aspect, bool crop_borders,
		u32* width, u32* height, std::vector<u32>* pixels);
	void SetRunIdle(bool enabled);

	// Size of the ringbuffer as a power of 2 -- size is a multiple of simd128s.
	// (actual size is 1<<m_RingBufferSizeFactor simd vectors [128-bit values])
	// A value of 19 is a 8meg ring buffer.  18 would be 4 megs, and 20 would be 16 megs.
	// Default was 2mb, but some games with lots of MTGS activity want 8mb to run fast (rama)
	static const uint RingBufferSizeFactor = 17;

	// size of the ringbuffer in simd128's.
	static const uint RingBufferSize = 1 << RingBufferSizeFactor;

	// Mask to apply to ring buffer indices to wrap the pointer from end to
	// start (the wrapping is what makes it a ringbuffer, yo!)
	static const uint RingBufferMask = RingBufferSize - 1;
}
