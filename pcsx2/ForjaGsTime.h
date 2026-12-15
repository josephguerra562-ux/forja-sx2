// SPDX-License-Identifier: GPL-3.0+
// Forja SX2, "GS en la gráfica" meter (marker /data/ForjaSX2/vm-gs-grafica; off without it). What it is for: deciding what of the GS thread's
// work can move to the PS4's GPU (informes/GS_EN_LA_GRAFICA_MEDIDORES_2026-12-05.md). The samples of the 237-239 gave shares of functions
// (textures ~8 %, texture cache ~5 %, GIF ~13 %, draw setup ~13 %, min/max ~4.5 %); this gives exact time per part, per texture format,
// and the amounts behind them (draws, vertices, pixels, bytes uploaded, transfers, readbacks and what caused them).
//
// How: the GS thread's whole time is split into parts with no overlap. A Scope charges the time since the last change to the part that
// was running and makes its own part the running one; leaving gives it back. Nested parts (a texture read inside a lookup inside a draw)
// count only their own time, so the parts add up to the thread's wall time (sleep included: WaitWork). ForjaGsPhase::Scope carries one,
// so its places (GIF transfers, Draw, Readback, the waits, VSync) are parts too. One rdtsc per change; the GS thread is the only writer
// and the only reader (the 5 s log runs on it: ps4/vm/HostVM.cpp ForjaLogGsTime). Scopes on other threads (the Vulkan recorder, the
// flip thread) are left out by the thread check in the Vulkan waits' scope (VkwScope). Off, each scope is one load and one branch.
#pragma once

#include <cstdint>
#include <pthread.h>

namespace ForjaGsTime
{
	enum Part : int
	{
		Other = 0, // the ring's bookkeeping and anything without a part
		WaitWork, // ForjaGsPhase's parts, same order: nothing queued by the EE (asleep)
		WaitVU, // waiting for the VU1's packet
		Gif, // GIF packets: registers, vertex kicks (ForjaGsPhase::Transfer)
		Draw, // GSRendererHW::Draw minus its parts below: preparing the draw (state, blending, shaders' keys)
		Readback, // GPU results read back into the GS memory (the wait for the GPU included)
		VSync, // the end of a frame: presenting it
		MinMax, // GSVertexTrace::Update and texel rounding (FlushPrim)
		TcSource, // texture cache: LookupSource/LookupDepthSource, CreateSource, Source::Update's bookkeeping
		TcTarget, // texture cache: LookupDrawTarget, Target::Update's bookkeeping
		TcInvalidate, // texture cache: InvalidateVideoMem/InvalidateVideoMemType (writes into the GS memory)
		TexRead, // converting a texture out of the GS memory (ReadTexture: deswizzle, 4/8/16 -> 32 bits or indices)
		TexHash, // hashing a texture (hash cache, preload)
		TexUpload, // handing the converted texture to Vulkan (Map/Unmap, Update: staging copy and the copy command)
		Clut, // the palette: GSClut::Write/Read/Read32
		Vulkan, // GSDeviceVK::RenderHW: recording the draw
		FenceWait, // waits for the GPU: a command buffer's fence, explicit waits, fence counters, device idle
		Submit, // vkAcquireNextImage, vkQueueSubmit, vkQueuePresent on the GS thread
		Pipeline, // pipeline and shader compiles
		WriteMem, // EE -> GS memory transfers: swizzling into the GS memory (writeImage)
		MoveMem, // GS memory -> GS memory transfers
		ReadMem, // GS memory -> EE transfers
		ClearMem, // GSRendererHW::ClearGSLocalMemory
		Count
	};
	inline constexpr const char* kPartNames[Count] = {"other", "wait_work", "wait_vu", "gif", "draw", "readback", "vsync", "minmax",
		"tc_source", "tc_target", "tc_invalidate", "tex_read", "tex_hash", "tex_upload", "clut", "vulkan", "fence_wait", "submit",
		"pipeline", "write_mem", "move_mem", "read_mem", "clear_mem"};

	// Who asked for a texture read.
	enum TexKind : int
	{
		KindSource = 0, // a texture for a draw (Source::Flush, PreloadTexture)
		KindHash, // expanded to be hashed (HashTextureLevel)
		KindTarget, // the GS memory copied into a render target (Target::Update)
		KindMerged, // CreateMergedSource
		KindCount
	};
	inline constexpr const char* kKindNames[KindCount] = {"source", "hash", "target", "merged"};

	struct Amount
	{
		uint64_t calls, units, ticks;
	};

	struct State
	{
		bool on;
		int cur;
		int enter_parent; // the part running when the last scope was entered (a readback's cause)
		uint64_t last;
		uint64_t transitions;
		uint64_t ticks[Count];
		Amount tex_format[128]; // texture reads by GS format (psm 0-63) and path: [psm * 2 + 1] = indices for a palette on the GPU
		Amount tex_kind[KindCount]; // texels
		Amount upload; // bytes
		Amount hash; // bytes
		// The GS's draws (GSRendererHW::Draw), by primitive class (point, line, triangle, sprite).
		uint64_t draws[4], vertices[4], indices[4], prims[4];
		uint64_t area_px, area_tex_px, tex_from_target, sources_new;
		// What reached Vulkan (RenderHW), with the hazards a compute GS would have to order.
		uint64_t gpu_draws, gpu_textured, gpu_blend, gpu_ztest, gpu_one_barrier, gpu_full_barrier, gpu_feedback, gpu_area_px;
		uint64_t clut_loads;
		uint64_t gif_packets[4], gif_bytes[4]; // [0] path 1, [1] path 2, [2] path 3 (GSgifTransfer1/2/3), [3] GSgifTransfer (the MTGS ring)
		Amount write_format[64]; // EE -> GS memory by destination format: bytes
		Amount move, read_mem, clear; // bytes, bytes, pixels
		Amount readback; // bytes
		uint64_t readback_cause[Count];
		pthread_t gs_thread;
	};
	inline State st;

	inline void Enter(int part, int& prev)
	{
		const uint64_t t = __builtin_ia32_rdtsc();
		st.ticks[st.cur] += t - st.last;
		st.last = t;
		prev = st.cur;
		st.enter_parent = st.cur;
		st.cur = part;
		st.transitions++;
	}
	inline void Leave(int prev)
	{
		const uint64_t t = __builtin_ia32_rdtsc();
		st.ticks[st.cur] += t - st.last;
		st.last = t;
		st.cur = prev;
		st.transitions++;
	}

	class Scope
	{
		int m_prev = -1;

	public:
		explicit Scope(Part part)
		{
			if (st.on) [[unlikely]]
				Enter(part, m_prev);
		}
		~Scope()
		{
			if (m_prev >= 0) [[unlikely]]
				Leave(m_prev);
		}
		Scope(const Scope&) = delete;
		Scope& operator=(const Scope&) = delete;
	};

	// A texture read: its time also goes to its format and to who asked for it. A leaf: nothing inside it has a part.
	class TexScope
	{
		int m_prev = -1;
		int m_slot = 0, m_kind = 0;
		uint32_t m_texels = 0;
		uint64_t m_start = 0;

	public:
		TexScope(uint32_t psm, bool palette, TexKind kind, uint32_t texels)
		{
			if (!st.on) [[likely]]
				return;
			Enter(TexRead, m_prev);
			m_slot = static_cast<int>(((psm & 63u) << 1) | (palette ? 1u : 0u));
			m_kind = kind;
			m_texels = texels;
			m_start = st.ticks[TexRead];
		}
		~TexScope()
		{
			if (m_prev < 0) [[likely]]
				return;
			Leave(m_prev);
			const uint64_t spent = st.ticks[TexRead] - m_start;
			Amount& f = st.tex_format[m_slot];
			f.calls++;
			f.units += m_texels;
			f.ticks += spent;
			Amount& k = st.tex_kind[m_kind];
			k.calls++;
			k.units += m_texels;
			k.ticks += spent;
		}
		TexScope(const TexScope&) = delete;
		TexScope& operator=(const TexScope&) = delete;
	};

	// Time in a part plus an amount (bytes, pixels) for it.
	class AmountScope
	{
		int m_prev = -1;
		int m_part = 0;
		Amount* m_amount = nullptr;
		uint64_t m_units = 0, m_start = 0;

	public:
		AmountScope(Part part, Amount& amount, uint64_t units, bool count = true)
		{
			if (!st.on) [[likely]]
				return;
			Enter(part, m_prev);
			m_part = part;
			m_amount = &amount;
			m_units = units;
			m_start = st.ticks[part];
			if (count)
				amount.calls++;
		}
		~AmountScope()
		{
			if (m_prev < 0) [[likely]]
				return;
			Leave(m_prev);
			m_amount->units += m_units;
			m_amount->ticks += st.ticks[m_part] - m_start; // nested parts excluded
		}
		AmountScope(const AmountScope&) = delete;
		AmountScope& operator=(const AmountScope&) = delete;
	};

	// The Vulkan waits' places (VKOrbisTiming.h's kinds): only on the GS thread, and a wait inside a readback stays the readback's.
	inline Part FromVkw(int kind)
	{
		switch (kind)
		{
			case 0: case 1: case 2: case 6: return FenceWait;
			case 3: case 4: case 5: return Submit;
			default: return Pipeline;
		}
	}
	class VkwScope
	{
		int m_prev = -1;

	public:
		explicit VkwScope(int kind)
		{
			if (st.on && pthread_equal(pthread_self(), st.gs_thread) && st.cur != Readback) [[unlikely]]
				Enter(FromVkw(kind), m_prev);
		}
		~VkwScope()
		{
			if (m_prev >= 0) [[unlikely]]
				Leave(m_prev);
		}
		VkwScope(const VkwScope&) = delete;
		VkwScope& operator=(const VkwScope&) = delete;
	};

	// Counts (no time).
	inline void NoteDraw(unsigned prim_class, uint32_t vertices, uint32_t indices)
	{
		if (!st.on) [[likely]]
			return;
		const unsigned c = prim_class & 3u;
		static constexpr uint32_t kPerPrim[4] = {1, 2, 3, 2};
		st.draws[c]++;
		st.vertices[c] += vertices;
		st.indices[c] += indices;
		st.prims[c] += indices / kPerPrim[c];
	}
	inline void NoteArea(int width, int height, bool textured)
	{
		if (!st.on || width <= 0 || height <= 0) [[likely]]
			return;
		const uint64_t px = static_cast<uint64_t>(width) * static_cast<uint64_t>(height);
		st.area_px += px;
		if (textured)
			st.area_tex_px += px;
	}
	inline void NoteSource(bool from_target)
	{
		if (st.on && from_target) [[unlikely]]
			st.tex_from_target++;
	}
	inline void NoteSourceCreated()
	{
		if (st.on) [[unlikely]]
			st.sources_new++;
	}
	inline void NoteGpuDraw(bool textured, bool blend, bool ztest, bool one_barrier, bool full_barrier, bool feedback, int width, int height)
	{
		if (!st.on) [[likely]]
			return;
		st.gpu_draws++;
		st.gpu_textured += textured;
		st.gpu_blend += blend;
		st.gpu_ztest += ztest;
		st.gpu_one_barrier += one_barrier;
		st.gpu_full_barrier += full_barrier;
		st.gpu_feedback += feedback;
		if (width > 0 && height > 0)
			st.gpu_area_px += static_cast<uint64_t>(width) * static_cast<uint64_t>(height);
	}
	inline void NoteClutLoad()
	{
		if (st.on) [[unlikely]]
			st.clut_loads++;
	}
	inline void NoteGif(int path, uint64_t bytes)
	{
		if (!st.on) [[likely]]
			return;
		st.gif_packets[path & 3]++;
		st.gif_bytes[path & 3] += bytes;
	}
	// Right after the Readback part was entered (GSTextureCache::Read): enter_parent is the part that asked for it.
	inline void NoteReadback(uint64_t bytes)
	{
		if (!st.on) [[likely]]
			return;
		st.readback.calls++;
		st.readback.units += bytes;
		const int cause = (st.cur == Readback) ? st.enter_parent : st.cur;
		st.readback_cause[(cause >= 0 && cause < Count) ? cause : Other]++;
	}
} // namespace ForjaGsTime
