// SPDX-License-Identifier: GPL-3.0+
// Forja SX2 (compilation 110): what the GS thread is doing now, read 200 times a second by the meter in ps4/vm/HostVM.cpp ("GS thread split").
// Drawing was ~8 of the 21 ms of God of War II's GS per refresh (2026-11-02) and the other 13 had no name. The GS (MTGS) thread sets it at the start
// of each part and gives back the one it was in at the end, so nested parts (a readback inside a draw) count where they are. A read can be one part
// late; over 1000 samples that doesn't show. Plain stores: no lock, no clock.
#pragma once

#include <atomic>

#include "ForjaGsTime.h" // the "GS en la gráfica" meter: each phase is also a part with exact time (off without its marker)

namespace ForjaGsPhase
{
	enum Phase : int
	{
		Other = 0, // the ring's own bookkeeping, and anything without a name yet
		WaitWork, // nothing queued by the EE
		WaitVU, // waiting for the VU1 thread's packet (XGKICK)
		Transfer, // reading GIF packets: registers, vertices, image transfers into the GS memory
		Draw, // GSRendererHW::Draw: texture cache, uploads, the Vulkan commands
		Readback, // the GS memory read back from the GPU's copy
		VSync, // the end of a frame: presenting it
		Count
	};
	// A cache line of its own: the GS thread writes it hundreds of thousands of times a second (a packet each), and a neighbour written by the EE
	// thread (g_orbis_ee_waiting, say) on the same line would have the two threads taking it from each other.
	struct alignas(64) Now
	{
		std::atomic<int> phase{Other};
	};
	inline Now now;

	// 716 in the app: what "Transfer" is made of for the back of "GS en dos hilos" (it was 38 % of Battlefield 2's with no name), and the front's whole
	// thread. Read by the same meter ("GS back transfer", "GS front split"); plain stores on a line of each thread's own.
	enum Step : int
	{
		StepPacket = 0, // taking a packet out, its registers
		StepDraw, // a draw's packet into the renderer's state, before and after GSRendererHW::Draw
		StepCopy, // a draw's vertices and indices to the renderer's own buffers, or each part of a run with two slots to its own
		StepClut, // palettes
		StepCache, // an upload: which textures and targets it makes stale
		StepNoted, // an upload: its blocks' names, or only written down for later (590)
		StepWritten, // an upload: its bytes into the GS memory
		StepMove, // GS memory to GS memory
		StepFunde, // the draws of "Juntar siempre" (579), which don't go through GSRendererHW::Draw: these are drawing, not state
		StepCount
	};
	enum Front : int
	{
		FrontWork = 0, // nothing queued by the EE or the VU1 (or the front isn't running)
		FrontTags, // GIF tags, registers and vertices
		FrontDraw, // a draw's packet
		FrontUpload, // an upload's bytes: read, named and copied
		FrontRoom, // no room in the queues: the back is behind
		FrontVU, // waiting for the VU1's packet
		FrontCount
	};
	inline Now step;
	inline Now front;
	class FrontScope
	{
		const int m_previous;

	public:
		explicit FrontScope(Front part)
			: m_previous(front.phase.load(std::memory_order_relaxed))
		{
			front.phase.store(part, std::memory_order_relaxed);
		}
		~FrontScope() { front.phase.store(m_previous, std::memory_order_relaxed); }
		FrontScope(const FrontScope&) = delete;
		FrontScope& operator=(const FrontScope&) = delete;
	};
	inline void StepIs(Step s) { step.phase.store(s, std::memory_order_relaxed); }
	struct CopyScope
	{
		CopyScope() { StepIs(StepCopy); }
		~CopyScope() { StepIs(StepDraw); }
	};
	struct FundeScope
	{
		FundeScope() { StepIs(StepFunde); }
		~FundeScope() { StepIs(StepDraw); }
	};
	static_assert(static_cast<int>(VSync) == static_cast<int>(ForjaGsTime::VSync) && static_cast<int>(Transfer) == static_cast<int>(ForjaGsTime::Gif));
	class Scope
	{
		int m_previous;
		ForjaGsTime::Scope m_time; // the same numbers: Transfer is the meter's Gif

	public:
		explicit Scope(Phase phase)
			: m_previous(now.phase.load(std::memory_order_relaxed))
			, m_time(static_cast<ForjaGsTime::Part>(phase))
		{
			now.phase.store(phase, std::memory_order_relaxed);
		}
		~Scope() { now.phase.store(m_previous, std::memory_order_relaxed); }
		Scope(const Scope&) = delete;
		Scope& operator=(const Scope&) = delete;
	};
} // namespace ForjaGsPhase
