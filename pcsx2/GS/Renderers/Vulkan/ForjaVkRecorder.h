// SPDX-License-Identifier: GPL-3.0+
// Forja SX2 (compilation 116, AI-assisted): "Grabar dibujos en otro hilo", the No tocar row ([Forja] GrabarEnOtroHilo).
// The GS thread decides each hardware draw as before (pipeline, uniforms, descriptors, dirty flags); the Vulkan calls that
// write it into the command buffer (pipeline, index buffer, dynamic state, the UBO set, the pushed textures, push
// constants, feedback barriers and the draw) go into a queue instead, and this file's thread makes them on the same command
// buffer, in the same order. Everything else that writes the command buffer takes it through
// GSDeviceVK::GetCurrentCommandBuffer() or GetCurrentInitCommandBuffer(), and a submission drains first: both wait until the
// queue is empty, so the command stream is the one the GS thread alone would have written.
// Why (informes/PASO0_ENVIO_A_LA_GRAFICA_2026-11-04.md, the 115 with vm-profile-gs): vk_bind + vk_send were 9 % of the GS
// thread in Dragon Ball BT4, 16 % in Most Wanted, 11 % in Guitar Hero III at 2x and 27 % in Shadow of the Colossus at 2x; the
// submission itself (vkQueueSubmit) under 1 %. How much of that is the driver, and so moves here, needs proper testing on the
// console: the "GS recorder:" line says what the queue cost and what this thread did.
// On by default since compilation 118 (off in 116 and 117, until it was measured). Only GSDeviceVK.cpp includes this file.
#pragma once

#if defined(PCSX2_PS4_VM_BOOT)

#include "common/HostSys.h" // 321: SPIN_TIME_NS
#include "common/Threading.h"
#include "common/Timer.h"

#include "ps4/core/ThreadAffinityPS4.h"

#include "GS/ForjaGsCopias.h"

#include <atomic>
#include <cstring>
#include <memory>
#include <new>
#include <thread>

#include <immintrin.h>
#include <pthread.h>

extern void ProbeLog(const char* format, ...);

// What the player chose for the running game (main.cpp: the row, and ApplyGameProfile at the game's start). The GS thread
// takes it at the next command buffer, when the queue is empty (ForjaVkRec::FrameBoundary).
std::atomic<bool> g_forja_draw_thread_wanted{false};
// 315 in the app, "Grabador despierto": with a core of its own (5), the recorder spins 2 ms for the next draw before it sleeps, instead
// of 50 us. Each draw that found it asleep made the GS thread wake it with a kernel call (Shadow: KernelSemaphore::Post 3.4 % of the
// GS thread, the 311; ~20,000 draws a second, one every ~50 us). 0 off, 1 on, 2 A/B (a side each Performance window, main.cpp turns it).
// Its naps (a wait longer than the spin: the GS paid for that wake-up) and its waits are counted for the window's line.
std::atomic<int> g_forja_rec_awake_mode{0}, g_forja_rec_awake_side{0};
std::atomic<u64> g_forja_rec_naps{0}, g_forja_rec_waits{0};
// 318: the recorder's core, for the A/B line (ps4/vm/HostVM.cpp): it only spins longer on core 5, its own.
std::atomic<int> g_forja_rec_core{-1};
// 579 in the app, "Dibujo en un registro": what a hardware draw changed (pipeline, uniforms, textures, scissor, blend constant) and the draw
// itself in one record of 64 bytes instead of ~4 of 288, and the thread woken once every few draws. Whoever needs the commands made drains,
// and that wakes it. 0: as before.
std::atomic<int> g_forja_rec_one{1};

namespace ForjaVkRec
{
	// GS thread: the draws' commands go to the queue now. Only FrameBoundary changes it, with the queue empty.
	bool g_on = false;
	std::atomic<bool> g_more{false}; // 383 in the app (GSDeviceVK.h)
	std::atomic<bool> g_copies{true}; // 616 in the app (GSDeviceVK.h)
	u32 g_direct = 0;

	enum Op : u32
	{
		OP_WRAP, // the rest of the ring is unused: go on at its start
		OP_BIND_PIPELINE,
		OP_BIND_INDEX_BUFFER,
		OP_SET_VIEWPORT,
		OP_SET_SCISSOR,
		OP_SET_BLEND_CONSTANTS,
		OP_SET_LINE_WIDTH,
		OP_BIND_DESCRIPTOR_SETS,
		OP_PUSH_CONSTANTS,
		OP_PUSH_DESCRIPTOR_SET,
		OP_IMAGE_BARRIER,
		OP_DRAW,
		OP_DRAW_INDEXED,
		OP_BEGIN_RENDER_PASS, // 383 in the app, "Grabador completo": these three
		OP_END_RENDER_PASS,
		OP_CALL, // the clears of attachments (383) and what 616 queues: the record says who makes it
		OP_HW_DRAW, // 579 in the app
		OP_COPY_PIECES, // 588 in the app, "El grabador copia" (GS/ForjaGsCopias.h): no command, the vertices and indices of the draws behind it
		OP_COPY_WHOLE,
	};

	// Every record starts with this and is a multiple of 16 bytes, so a wrap header always fits before the ring's end.
	struct Header
	{
		u32 op;
		u32 size;
		VkCommandBuffer cmd;
	};
	static_assert(sizeof(Header) == 16);

	struct RBindPipeline { Header h; VkPipelineBindPoint bind_point; u32 pad; VkPipeline pipeline; };
	struct RBindIndexBuffer { Header h; VkBuffer buffer; VkDeviceSize offset; VkIndexType type; u32 pad; };
	struct RViewport { Header h; VkViewport viewport; };
	struct RScissor { Header h; VkRect2D rect; };
	struct RBlendConstants { Header h; float color[4]; };
	struct RLineWidth { Header h; float width; u32 pad; };
	static constexpr u32 MAX_DYNAMIC_OFFSETS = 4;
	struct RBindDescriptorSets
	{
		Header h;
		VkPipelineBindPoint bind_point;
		u32 first_set;
		VkPipelineLayout layout;
		VkDescriptorSet set;
		u32 dynamic_count;
		u32 dynamic_offsets[MAX_DYNAMIC_OFFSETS];
	};
	struct RPushConstants { Header h; VkPipelineLayout layout; VkShaderStageFlags stages; u32 offset; u32 size; u32 pad; }; // + data
	// + VkWriteDescriptorSet[write_count], their VkDescriptorImageInfo, their VkDescriptorBufferInfo
	struct RPushDescriptorSet { Header h; VkPipelineBindPoint bind_point; u32 set; VkPipelineLayout layout; u32 write_count; u32 pad; };
	struct RImageBarrier
	{
		Header h;
		VkPipelineStageFlags src_stages, dst_stages;
		VkDependencyFlags dependency_flags;
		u32 pad;
		VkImageMemoryBarrier barrier;
	};
	struct RDraw { Header h; u32 vertex_count, instance_count, first_vertex, first_instance; };
	struct RDrawIndexed { Header h; u32 index_count, instance_count, first_index; s32 vertex_offset; u32 first_instance, pad; };
	struct RBeginRenderPass { Header h; VkRenderPass pass; VkFramebuffer framebuffer; VkRect2D area; u32 clears; u32 pad[3]; }; // + VkClearValue[clears]
	struct REndRenderPass { Header h; };
	// 616 in the app: the worker's switch has one case for all of these, a call, so that it keeps the shape the compiler's profile knows
	// (ps4/vm/pgo: a function whose branches change goes without it).
	using Make = void (*)(const Header* h);
	struct RCall { Header h; Make make; }; // how all of them start
	struct RClearAttachments { Header h; Make make; VkClearRect rect; u32 count; VkClearAttachment attachments[2]; };
	struct RClearRect { Header h; Make make; VkClearRect rect; VkClearAttachment attachment; };

	// 579 in the app, "Dibujo en un registro". index_count 0: only the state.
	enum HwChange : u32
	{
		HW_PIPELINE = 1,
		HW_UNIFORMS = 2,
		HW_TEXTURES = 4,
		HW_SCISSOR = 8, // these two in RHwMore, behind the record
		HW_BLEND = 16,
	};
	struct RHwDraw { Header h; u32 what; u32 index_count; u32 first_index; s32 vertex_offset; u32 uniforms[2]; VkPipeline pipeline; VkDescriptorSet textures; };
	struct RHwMore { VkRect2D scissor; float blend; u32 pad[5]; };
	static_assert(sizeof(RHwDraw) == 56 && sizeof(RHwMore) == 40);

	struct RCopyPieces { Header h; void* vertices; void* indices; const GSVertex* verts; const u16* from; u32 count; u32 pad[3]; }; // + ForjaVkCopias::Piece[count]
	static_assert(sizeof(RCopyPieces) == 64);
	struct RCopyWhole { Header h; void* vertices; void* indices; const GSVertex* verts; const u16* from; u32 nverts, nindices; };
	static constexpr u32 MAX_COPY_PIECES = 4096; // (a sixteenth of the ring)
	// 616 in the app, "Copias a la cola".
	struct RCopyImage { Header h; Make make; VkImage src, dst; VkImageLayout src_layout, dst_layout; VkImageCopy region; };
	struct RUploadImage { Header h; Make make; VkBuffer src; VkImage dst; VkBufferImageCopy region; VkImageLayout dst_layout; };
	struct RClearImage { Header h; Make make; VkImage image; VkImageLayout layout; VkImageSubresourceRange range; VkClearValue value; };

	// A Dragon Ball BT4 frame is ~2,150 draws of ~10 records (~250 bytes a draw): the ring holds about two, and every render
	// pass change, upload or readback empties it anyway.
	static constexpr u32 RING_BYTES = 1u << 20;

	static std::unique_ptr<u8[]> s_ring;
	// Byte counters that only grow (a 64-bit counter does not wrap). s_head and s_tail_seen are the GS thread's, s_tail the
	// worker's; the published copies are how each one sees the other.
	static u64 s_head = 0, s_tail_seen = 0, s_tail = 0;
	alignas(64) static std::atomic<u64> s_head_published{0};
	alignas(64) static std::atomic<u64> s_tail_published{0};
	static Threading::WorkSema s_sema;
	static std::atomic<bool> s_quit{false};
	static pthread_t s_thread;
	static bool s_thread_started = false;
	static bool s_start_failed = false;
	// From Shutdown until the next device (DeviceCreated): no start, whatever the player wants.
	static bool s_device_closed = false;
	static std::atomic<int> s_core{-1};

	// For the "GS recorder:" line, per interval. s_worker_ticks is the worker's; the rest the GS thread's.
	static u32 s_draws = 0, s_records = 0, s_drains_waited = 0, s_room_waits = 0, s_passes = 0;
	static Common::Timer::Value s_drain_ticks = 0;
	static std::atomic<Common::Timer::Value> s_worker_ticks{0};
	static Common::Timer::Value s_interval_start = 0;

	static constexpr u32 RoundUp16(u32 n) { return (n + 15u) & ~15u; }

	// 579: what the hardware draws always bind with (HwLayout, before the first one).
	static VkPipelineLayout s_hw_layout = VK_NULL_HANDLE;
	static VkDescriptorSet s_hw_uniform_set = VK_NULL_HANDLE;
	// ... and the state of the next one, not in the queue yet: its draw takes it along. Whatever else goes into the queue, or empties it, puts it
	// there first (FlushHw), so the order is the one of the calls.
	struct HwPending
	{
		u32 what = 0;
		u32 uniforms[2];
		VkCommandBuffer cmd;
		VkPipeline pipeline;
		VkDescriptorSet textures;
		VkRect2D scissor;
		float blend;
	};
	static HwPending s_hw;
	static u32 s_unsignalled = 0; // draws since the thread was last woken
	static constexpr u32 SIGNAL_DRAWS = 4;

	static bool s_wrote = false; // the worker's: written with streaming stores, and still in this core's buffers for all it knows

	static void Replay(const Header* h)
	{
		switch (h->op)
		{
			case OP_COPY_PIECES:
			{
				const auto* r = reinterpret_cast<const RCopyPieces*>(h);
				const auto* const pieces = reinterpret_cast<const ForjaVkCopias::Piece*>(r + 1);
				ForjaVkCopias::Copy<true>(r->vertices, r->indices, r->verts, r->from, r->count, [pieces](u32 k) __attribute__((always_inline)) { return pieces[k]; });
				s_wrote = true;
				break;
			}
			case OP_COPY_WHOLE:
			{
				const auto* r = reinterpret_cast<const RCopyWhole*>(h);
				ForjaVkCopias::CopyWhole(r->vertices, r->indices, r->verts, r->from, r->nverts, r->nindices);
				s_wrote = true;
				break;
			}
			case OP_BIND_PIPELINE:
			{
				const auto* r = reinterpret_cast<const RBindPipeline*>(h);
				vkCmdBindPipeline(h->cmd, r->bind_point, r->pipeline);
				break;
			}
			case OP_BIND_INDEX_BUFFER:
			{
				const auto* r = reinterpret_cast<const RBindIndexBuffer*>(h);
				vkCmdBindIndexBuffer(h->cmd, r->buffer, r->offset, r->type);
				break;
			}
			case OP_SET_VIEWPORT:
				vkCmdSetViewport(h->cmd, 0, 1, &reinterpret_cast<const RViewport*>(h)->viewport);
				break;
			case OP_SET_SCISSOR:
				vkCmdSetScissor(h->cmd, 0, 1, &reinterpret_cast<const RScissor*>(h)->rect);
				break;
			case OP_SET_BLEND_CONSTANTS:
				vkCmdSetBlendConstants(h->cmd, reinterpret_cast<const RBlendConstants*>(h)->color);
				break;
			case OP_SET_LINE_WIDTH:
				vkCmdSetLineWidth(h->cmd, reinterpret_cast<const RLineWidth*>(h)->width);
				break;
			case OP_BIND_DESCRIPTOR_SETS:
			{
				const auto* r = reinterpret_cast<const RBindDescriptorSets*>(h);
				vkCmdBindDescriptorSets(h->cmd, r->bind_point, r->layout, r->first_set, 1, &r->set, r->dynamic_count,
					r->dynamic_offsets);
				break;
			}
			case OP_PUSH_CONSTANTS:
			{
				const auto* r = reinterpret_cast<const RPushConstants*>(h);
				vkCmdPushConstants(h->cmd, r->layout, r->stages, r->offset, r->size, r + 1);
				break;
			}
			case OP_PUSH_DESCRIPTOR_SET:
			{
				const auto* r = reinterpret_cast<const RPushDescriptorSet*>(h);
				vkCmdPushDescriptorSetKHR(h->cmd, r->bind_point, r->layout, r->set, r->write_count,
					reinterpret_cast<const VkWriteDescriptorSet*>(r + 1));
				break;
			}
			case OP_IMAGE_BARRIER:
			{
				const auto* r = reinterpret_cast<const RImageBarrier*>(h);
				vkCmdPipelineBarrier(h->cmd, r->src_stages, r->dst_stages, r->dependency_flags, 0, nullptr, 0, nullptr, 1,
					&r->barrier);
				break;
			}
			case OP_DRAW:
			{
				const auto* r = reinterpret_cast<const RDraw*>(h);
				vkCmdDraw(h->cmd, r->vertex_count, r->instance_count, r->first_vertex, r->first_instance);
				break;
			}
			case OP_DRAW_INDEXED:
			{
				const auto* r = reinterpret_cast<const RDrawIndexed*>(h);
				vkCmdDrawIndexed(h->cmd, r->index_count, r->instance_count, r->first_index, r->vertex_offset, r->first_instance);
				break;
			}
			case OP_BEGIN_RENDER_PASS:
			{
				const auto* r = reinterpret_cast<const RBeginRenderPass*>(h);
				const VkRenderPassBeginInfo info = {VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO, nullptr, r->pass, r->framebuffer, r->area, r->clears,
					r->clears ? reinterpret_cast<const VkClearValue*>(r + 1) : nullptr};
				vkCmdBeginRenderPass(h->cmd, &info, VK_SUBPASS_CONTENTS_INLINE);
				break;
			}
			case OP_END_RENDER_PASS:
				vkCmdEndRenderPass(h->cmd);
				break;
			case OP_CALL:
				reinterpret_cast<const RCall*>(h)->make(h);
				break;
			case OP_HW_DRAW: // the order of ApplyTFXState and ApplyBaseState
			{
				const auto* r = reinterpret_cast<const RHwDraw*>(h);
				const u32 what = r->what;
				if (what & (HW_UNIFORMS | HW_TEXTURES))
				{
					const VkDescriptorSet sets[2] = {s_hw_uniform_set, r->textures};
					const u32 first = (what & HW_UNIFORMS) ? 0 : 1;
					const u32 count = (what & HW_TEXTURES) ? 2 - first : 1;
					vkCmdBindDescriptorSets(h->cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, s_hw_layout, first, count, &sets[first], first ? 0 : 2, r->uniforms);
				}
				if (what & HW_PIPELINE)
					vkCmdBindPipeline(h->cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, r->pipeline);
				if (what & (HW_SCISSOR | HW_BLEND))
				{
					const auto* more = reinterpret_cast<const RHwMore*>(r + 1);
					if (what & HW_SCISSOR)
						vkCmdSetScissor(h->cmd, 0, 1, &more->scissor);
					if (what & HW_BLEND)
					{
						const float color[4] = {more->blend, more->blend, more->blend, more->blend};
						vkCmdSetBlendConstants(h->cmd, color);
					}
				}
				if (r->index_count != 0)
					vkCmdDrawIndexed(h->cmd, r->index_count, 1, r->first_index, r->vertex_offset, 0);
				break;
			}
			default:
				break;
		}
	}

	// Worker: every record published so far, publishing its progress after each one (the GS thread waits on it for room and
	// to drain).
	static void ReplayPublished()
	{
		u64 head = s_head_published.load(std::memory_order_acquire);
		while (s_tail != head)
		{
			const Header* h = reinterpret_cast<const Header*>(&s_ring[s_tail & (RING_BYTES - 1)]);
			if (h->op != OP_WRAP)
				Replay(h);
			s_tail += h->size;
			if (s_tail == head && s_wrote) // 588: whoever sees the queue empty may send the draws, and what was copied has to be in memory by then
			{
				_mm_sfence();
				s_wrote = false;
			}
			s_tail_published.store(s_tail, std::memory_order_release);
			if (s_tail == head)
				head = s_head_published.load(std::memory_order_acquire);
		}
	}

	static void* WorkerMain(void*)
	{
		Threading::SetNameOfCurrentThread("GS recorder");
		s_core.store(PS4ThreadAffinity::PinCurrentThreadToRecorder(), std::memory_order_relaxed);
		for (;;)
		{
			// 315 in the app, "Grabador despierto" (above g_forja_rec_awake_mode).
			const int am = g_forja_rec_awake_mode.load(std::memory_order_relaxed);
			const bool awake = (am == 1 || (am == 2 && g_forja_rec_awake_side.load(std::memory_order_relaxed) == 1)) &&
							   s_core.load(std::memory_order_relaxed) == 5;
			// 321: a nap is a wait that slept on the semaphore (the GS thread paid a kernel call to wake it), as the wait itself tells. The
			// 318 timed it (over 2.002 / 0.052 ms): a spin the system interrupted, or work found at its very end, counted as naps too.
			bool slept = false;
			s_sema.WaitForWorkWithSpinNs(awake ? 2000000u : SPIN_TIME_NS, &slept);
			g_forja_rec_waits.fetch_add(1, std::memory_order_relaxed);
			if (slept)
				g_forja_rec_naps.fetch_add(1, std::memory_order_relaxed);
			g_forja_rec_core.store(s_core.load(std::memory_order_relaxed), std::memory_order_relaxed);
			if (s_quit.load(std::memory_order_acquire))
				break;
			// 224 in the app: a change of the cores plan (L3+R3 > Núcleos) moves this thread too.
			s_core.store(PS4ThreadAffinity::RepinRecorderIfPlanChanged(s_core.load(std::memory_order_relaxed)), std::memory_order_relaxed);
			const Common::Timer::Value start = Common::Timer::GetCurrentValue();
			ReplayPublished();
			s_worker_ticks.fetch_add(Common::Timer::GetCurrentValue() - start, std::memory_order_relaxed);
		}
		return nullptr;
	}

	static bool StartWorker()
	{
		if (s_thread_started)
			return true;
		if (s_start_failed)
			return false;
		s_ring.reset(new (std::nothrow) u8[RING_BYTES]);
		if (!s_ring)
		{
			s_start_failed = true;
			ProbeLog("GS recorder: no memory for its queue (%u KiB), stays off\n", RING_BYTES / 1024);
			return false;
		}
		s_tail_seen = s_tail = s_head; // (588: they go on from where the last thread left them: ForjaCopias::s_last)
		s_head_published.store(s_head, std::memory_order_relaxed);
		s_tail_published.store(s_head, std::memory_order_relaxed);
		s_quit.store(false, std::memory_order_relaxed);
		s_sema.Reset();
		pthread_attr_t attr;
		pthread_attr_init(&attr);
		pthread_attr_setstacksize(&attr, 2048 * 1024); // 383: a pass's clear may make the driver compile its own shader here (512 KB before)
		const int rc = pthread_create(&s_thread, &attr, WorkerMain, nullptr);
		pthread_attr_destroy(&attr);
		if (rc != 0)
		{
			s_start_failed = true;
			s_ring.reset();
			ProbeLog("GS recorder: could not start its thread (%d), stays off\n", rc);
			return false;
		}
		s_thread_started = true;
		return true;
	}

	static void FlushHw();

	// GS thread: wait until the worker has made every queued command. The fast case (nothing queued) is one load.
	void Drain()
	{
		if (s_hw.what != 0)
			FlushHw();
		if (s_tail_published.load(std::memory_order_acquire) == s_head)
			return;
		s_drains_waited++;
		const Common::Timer::Value start = Common::Timer::GetCurrentValue();
		s_unsignalled = 0;
		s_sema.NotifyOfWork();
		u32 spins = 0;
		while (s_tail_published.load(std::memory_order_acquire) != s_head)
		{
			_mm_pause();
			if (++spins == 4096)
			{
				spins = 0;
				std::this_thread::yield();
			}
		}
		s_tail_seen = s_head;
		s_drain_ticks += Common::Timer::GetCurrentValue() - start;
	}

	// GS thread: room for one record of size bytes (a multiple of 16), after a wrap record if it does not fit before the end.
	static u8* Reserve(u32 size)
	{
		const u32 pos = static_cast<u32>(s_head & (RING_BYTES - 1));
		const u32 to_end = RING_BYTES - pos;
		const u32 need = (to_end < size) ? to_end + size : size;
		if (s_head + need - s_tail_seen > RING_BYTES)
		{
			s_tail_seen = s_tail_published.load(std::memory_order_acquire);
			if (s_head + need - s_tail_seen > RING_BYTES)
			{
				s_room_waits++;
				s_sema.NotifyOfWork();
				while (s_head + need - (s_tail_seen = s_tail_published.load(std::memory_order_acquire)) > RING_BYTES)
					_mm_pause();
			}
		}
		if (to_end < size)
		{
			Header* wrap = reinterpret_cast<Header*>(&s_ring[pos]);
			wrap->op = OP_WRAP;
			wrap->size = to_end;
			wrap->cmd = VK_NULL_HANDLE;
			s_head += to_end;
			return &s_ring[0];
		}
		return &s_ring[pos];
	}

	template <typename T>
	static T* Begin(Op op, VkCommandBuffer cmd, u32 extra = 0)
	{
		// 579: the state waiting for its draw goes first, except behind what it has nothing to do with.
		if (s_hw.what != 0 && op != OP_HW_DRAW && op != OP_IMAGE_BARRIER && op != OP_COPY_PIECES && op != OP_COPY_WHOLE && (op != OP_PUSH_DESCRIPTOR_SET || (s_hw.what & HW_TEXTURES)))
			FlushHw();
		const u32 size = RoundUp16(static_cast<u32>(sizeof(T)) + extra);
		T* r = reinterpret_cast<T*>(Reserve(size));
		r->h.op = op;
		r->h.size = size;
		r->h.cmd = cmd;
		return r;
	}

	static void Commit(const Header& h)
	{
		s_head += h.size;
		s_records++;
		s_head_published.store(s_head, std::memory_order_release);
	}

	// 579: a draw went into the queue. One in SIGNAL_DRAWS wakes the thread (a locked add on a line the thread is watching); the ones left over
	// at the end of a burst wait for the next draw or for a Drain.
	static void Signal()
	{
		s_draws++;
		if (++s_unsignalled < SIGNAL_DRAWS && g_forja_rec_one.load(std::memory_order_relaxed) != 0)
			return;
		s_unsignalled = 0;
		s_sema.NotifyOfWork();
	}

	// 579: the pending state, and a draw with it unless index_count is 0.
	static void QueueHw(VkCommandBuffer cmd, u32 index_count, u32 first_index, s32 vertex_offset)
	{
		const u32 what = s_hw.what;
		const bool more = (what & (HW_SCISSOR | HW_BLEND)) != 0;
		RHwDraw* r = Begin<RHwDraw>(OP_HW_DRAW, cmd, more ? static_cast<u32>(sizeof(RHwMore)) : 0);
		r->what = what;
		r->index_count = index_count;
		r->first_index = first_index;
		r->vertex_offset = vertex_offset;
		r->uniforms[0] = s_hw.uniforms[0];
		r->uniforms[1] = s_hw.uniforms[1];
		r->pipeline = s_hw.pipeline;
		r->textures = s_hw.textures;
		if (more)
		{
			RHwMore* m = reinterpret_cast<RHwMore*>(r + 1);
			m->scissor = s_hw.scissor;
			m->blend = s_hw.blend;
		}
		s_hw.what = 0;
		Commit(r->h);
	}
	static void FlushHw() { QueueHw(s_hw.cmd, 0, 0, 0); }

	// 579, "Camino recto" (ForjaVkDirecto.inl): the same record for a caller that has all of it at hand.
	__fi static void QueueHwDraw(VkCommandBuffer cmd, u32 what, VkPipeline pipeline, VkDescriptorSet textures, const u32* uniforms, const VkRect2D& scissor,
		float blend, u32 index_count, u32 first_index, s32 vertex_offset)
	{
		if (s_hw.what != 0)
			FlushHw();
		const bool more = (what & (HW_SCISSOR | HW_BLEND)) != 0;
		RHwDraw* r = Begin<RHwDraw>(OP_HW_DRAW, cmd, more ? static_cast<u32>(sizeof(RHwMore)) : 0);
		r->what = what;
		r->index_count = index_count;
		r->first_index = first_index;
		r->vertex_offset = vertex_offset;
		r->uniforms[0] = uniforms[0];
		r->uniforms[1] = uniforms[1];
		r->pipeline = pipeline;
		r->textures = textures;
		if (more)
		{
			RHwMore* m = reinterpret_cast<RHwMore*>(r + 1);
			m->scissor = scissor;
			m->blend = blend;
		}
		Commit(r->h);
		Signal();
	}

	// 588 in the app, "El grabador copia". False: it can't be, and whoever asks copies.
	static u64 CopiesLook(bool wake)
	{
		const u64 tail = s_tail_published.load(std::memory_order_acquire);
		if (wake && tail != s_head)
		{
			s_unsignalled = 0;
			s_sema.NotifyOfWork();
		}
		return tail;
	}
	template <typename Get>
	static bool CopyPieces(void* vertices, void* indices, const GSVertex* verts, const u16* from, u32 count, Get&& get)
	{
		if (!g_on || count > MAX_COPY_PIECES)
			return false;
		RCopyPieces* r = Begin<RCopyPieces>(OP_COPY_PIECES, VK_NULL_HANDLE, count * static_cast<u32>(sizeof(ForjaVkCopias::Piece)));
		r->vertices = vertices;
		r->indices = indices;
		r->verts = verts;
		r->from = from;
		r->count = count;
		ForjaVkCopias::Piece* const pieces = reinterpret_cast<ForjaVkCopias::Piece*>(r + 1);
		for (u32 k = 0; k < count; k++)
			pieces[k] = get(k);
		Commit(r->h); // (its draw comes right behind, and tells the thread)
		ForjaCopias::s_look = &CopiesLook;
		ForjaCopias::s_last = s_head;
		return true;
	}

	static bool CopyWhole(void* vertices, void* indices, const GSVertex* verts, const u16* from, u32 nverts, u32 nindices)
	{
		if (!g_on)
			return false;
		RCopyWhole* r = Begin<RCopyWhole>(OP_COPY_WHOLE, VK_NULL_HANDLE);
		r->vertices = vertices;
		r->indices = indices;
		r->verts = verts;
		r->from = from;
		r->nverts = nverts;
		r->nindices = nindices;
		Commit(r->h);
		ForjaCopias::s_look = &CopiesLook;
		ForjaCopias::s_last = s_head;
		return true;
	}

	static void HwLayout(VkPipelineLayout layout, VkDescriptorSet uniform_set)
	{
		s_hw_layout = layout;
		s_hw_uniform_set = uniform_set;
	}
	// GS thread, a hardware draw's state: whether it can wait for its draw (the setters below).
	static bool HwOne() { return g_on && g_forja_rec_one.load(std::memory_order_relaxed) != 0; }
	static void HwUniforms(VkCommandBuffer cmd, const u32* offsets)
	{
		s_hw.cmd = cmd;
		s_hw.what |= HW_UNIFORMS;
		s_hw.uniforms[0] = offsets[0];
		s_hw.uniforms[1] = offsets[1];
	}
	static void HwTextures(VkCommandBuffer cmd, VkDescriptorSet set)
	{
		s_hw.cmd = cmd;
		s_hw.what |= HW_TEXTURES;
		s_hw.textures = set;
	}
	static void HwPipeline(VkCommandBuffer cmd, VkPipeline pipeline)
	{
		s_hw.cmd = cmd;
		s_hw.what |= HW_PIPELINE;
		s_hw.pipeline = pipeline;
	}
	static void HwScissor(VkCommandBuffer cmd, const VkRect2D& rect)
	{
		s_hw.cmd = cmd;
		s_hw.what |= HW_SCISSOR;
		s_hw.scissor = rect;
	}
	static void HwBlend(VkCommandBuffer cmd, float constant)
	{
		s_hw.cmd = cmd;
		s_hw.what |= HW_BLEND;
		s_hw.blend = constant;
	}

	// The calls. queue = the caller is the hardware draw's path (ApplyTFXState, SendHWDraw, Draw); with it false, or the
	// recorder off, they call Vulkan at once, as before.

	static void CmdBindPipeline(VkCommandBuffer cmd, VkPipelineBindPoint bind_point, VkPipeline pipeline, bool queue)
	{
		if (!queue || !g_on)
			return vkCmdBindPipeline(cmd, bind_point, pipeline);
		RBindPipeline* r = Begin<RBindPipeline>(OP_BIND_PIPELINE, cmd);
		r->bind_point = bind_point;
		r->pipeline = pipeline;
		Commit(r->h);
	}

	static void CmdBindIndexBuffer(VkCommandBuffer cmd, VkBuffer buffer, VkDeviceSize offset, VkIndexType type, bool queue)
	{
		if (!queue || !g_on)
			return vkCmdBindIndexBuffer(cmd, buffer, offset, type);
		RBindIndexBuffer* r = Begin<RBindIndexBuffer>(OP_BIND_INDEX_BUFFER, cmd);
		r->buffer = buffer;
		r->offset = offset;
		r->type = type;
		Commit(r->h);
	}

	static void CmdSetViewport(VkCommandBuffer cmd, const VkViewport& viewport, bool queue)
	{
		if (!queue || !g_on)
			return vkCmdSetViewport(cmd, 0, 1, &viewport);
		RViewport* r = Begin<RViewport>(OP_SET_VIEWPORT, cmd);
		r->viewport = viewport;
		Commit(r->h);
	}

	static void CmdSetScissor(VkCommandBuffer cmd, const VkRect2D& rect, bool queue)
	{
		if (!queue || !g_on)
			return vkCmdSetScissor(cmd, 0, 1, &rect);
		RScissor* r = Begin<RScissor>(OP_SET_SCISSOR, cmd);
		r->rect = rect;
		Commit(r->h);
	}

	static void CmdSetBlendConstants(VkCommandBuffer cmd, const float color[4], bool queue)
	{
		if (!queue || !g_on)
			return vkCmdSetBlendConstants(cmd, color);
		RBlendConstants* r = Begin<RBlendConstants>(OP_SET_BLEND_CONSTANTS, cmd);
		std::memcpy(r->color, color, sizeof(r->color));
		Commit(r->h);
	}

	static void CmdSetLineWidth(VkCommandBuffer cmd, float width, bool queue)
	{
		if (!queue || !g_on)
			return vkCmdSetLineWidth(cmd, width);
		RLineWidth* r = Begin<RLineWidth>(OP_SET_LINE_WIDTH, cmd);
		r->width = width;
		Commit(r->h);
	}

	// One set (all the hardware draws bind).
	static void CmdBindDescriptorSet(VkCommandBuffer cmd, VkPipelineBindPoint bind_point, VkPipelineLayout layout,
		u32 first_set, VkDescriptorSet set, u32 dynamic_count, const u32* dynamic_offsets, bool queue)
	{
		if (!queue || !g_on || dynamic_count > MAX_DYNAMIC_OFFSETS)
		{
			if (queue && g_on)
				Drain();
			return vkCmdBindDescriptorSets(cmd, bind_point, layout, first_set, 1, &set, dynamic_count, dynamic_offsets);
		}
		RBindDescriptorSets* r = Begin<RBindDescriptorSets>(OP_BIND_DESCRIPTOR_SETS, cmd);
		r->bind_point = bind_point;
		r->first_set = first_set;
		r->layout = layout;
		r->set = set;
		r->dynamic_count = dynamic_count;
		std::memcpy(r->dynamic_offsets, dynamic_offsets, dynamic_count * sizeof(u32));
		Commit(r->h);
	}

	static void CmdPushConstants(VkCommandBuffer cmd, VkPipelineLayout layout, VkShaderStageFlags stages, u32 offset,
		u32 size, const void* data, bool queue)
	{
		if (!queue || !g_on)
			return vkCmdPushConstants(cmd, layout, stages, offset, size, data);
		RPushConstants* r = Begin<RPushConstants>(OP_PUSH_CONSTANTS, cmd, size);
		r->layout = layout;
		r->stages = stages;
		r->offset = offset;
		r->size = size;
		std::memcpy(r + 1, data, size);
		Commit(r->h);
	}

	// A copy of the writes and of the image and buffer infos they point to, pointing into the copy (it stays in the ring until
	// the worker has made the push). Writes with a pNext or texel buffer views (none in the hardware draws' texture set) go to
	// Vulkan at once, after the queue.
	static void CmdPushDescriptorSet(VkCommandBuffer cmd, VkPipelineBindPoint bind_point, VkPipelineLayout layout, u32 set,
		u32 write_count, const VkWriteDescriptorSet* writes, bool queue)
	{
		u32 images = 0, buffers = 0;
		bool plain = queue && g_on;
		for (u32 i = 0; plain && i < write_count; i++)
		{
			if (writes[i].pNext || writes[i].pTexelBufferView)
				plain = false;
			if (writes[i].pImageInfo)
				images += writes[i].descriptorCount;
			if (writes[i].pBufferInfo)
				buffers += writes[i].descriptorCount;
		}
		if (!plain)
		{
			if (queue && g_on)
				Drain();
			return vkCmdPushDescriptorSetKHR(cmd, bind_point, layout, set, write_count, writes);
		}
		const u32 extra = write_count * static_cast<u32>(sizeof(VkWriteDescriptorSet)) +
		                  images * static_cast<u32>(sizeof(VkDescriptorImageInfo)) +
		                  buffers * static_cast<u32>(sizeof(VkDescriptorBufferInfo));
		RPushDescriptorSet* r = Begin<RPushDescriptorSet>(OP_PUSH_DESCRIPTOR_SET, cmd, extra);
		r->bind_point = bind_point;
		r->set = set;
		r->layout = layout;
		r->write_count = write_count;
		static_assert(sizeof(RPushDescriptorSet) % alignof(VkWriteDescriptorSet) == 0);
		VkWriteDescriptorSet* w = reinterpret_cast<VkWriteDescriptorSet*>(r + 1);
		VkDescriptorImageInfo* image = reinterpret_cast<VkDescriptorImageInfo*>(w + write_count);
		VkDescriptorBufferInfo* buffer = reinterpret_cast<VkDescriptorBufferInfo*>(image + images);
		for (u32 i = 0; i < write_count; i++)
		{
			w[i] = writes[i];
			if (writes[i].pImageInfo)
			{
				std::memcpy(image, writes[i].pImageInfo, writes[i].descriptorCount * sizeof(VkDescriptorImageInfo));
				w[i].pImageInfo = image;
				image += writes[i].descriptorCount;
			}
			if (writes[i].pBufferInfo)
			{
				std::memcpy(buffer, writes[i].pBufferInfo, writes[i].descriptorCount * sizeof(VkDescriptorBufferInfo));
				w[i].pBufferInfo = buffer;
				buffer += writes[i].descriptorCount;
			}
		}
		Commit(r->h);
	}

	static void CmdImageBarrier(VkCommandBuffer cmd, VkPipelineStageFlags src_stages, VkPipelineStageFlags dst_stages,
		VkDependencyFlags dependency_flags, const VkImageMemoryBarrier& barrier, bool queue)
	{
		if (!queue || !g_on)
			return vkCmdPipelineBarrier(cmd, src_stages, dst_stages, dependency_flags, 0, nullptr, 0, nullptr, 1, &barrier);
		RImageBarrier* r = Begin<RImageBarrier>(OP_IMAGE_BARRIER, cmd);
		r->src_stages = src_stages;
		r->dst_stages = dst_stages;
		r->dependency_flags = dependency_flags;
		r->barrier = barrier;
		Commit(r->h);
	}

	// A draw wakes the worker if it sleeps (the commands before it can wait for it).
	static void CmdDraw(VkCommandBuffer cmd, u32 vertex_count, u32 instance_count, u32 first_vertex, u32 first_instance,
		bool queue)
	{
		if (!queue || !g_on)
			return vkCmdDraw(cmd, vertex_count, instance_count, first_vertex, first_instance);
		RDraw* r = Begin<RDraw>(OP_DRAW, cmd);
		r->vertex_count = vertex_count;
		r->instance_count = instance_count;
		r->first_vertex = first_vertex;
		r->first_instance = first_instance;
		Commit(r->h);
		Signal();
	}

	static void CmdDrawIndexed(VkCommandBuffer cmd, u32 index_count, u32 instance_count, u32 first_index,
		s32 vertex_offset, u32 first_instance, bool queue)
	{
		if (!queue || !g_on)
			return vkCmdDrawIndexed(cmd, index_count, instance_count, first_index, vertex_offset, first_instance);
		if (index_count != 0 && instance_count == 1 && first_instance == 0 && HwOne()) // 579
		{
			QueueHw(cmd, index_count, first_index, vertex_offset);
			return Signal();
		}
		RDrawIndexed* r = Begin<RDrawIndexed>(OP_DRAW_INDEXED, cmd);
		r->index_count = index_count;
		r->instance_count = instance_count;
		r->first_index = first_index;
		r->vertex_offset = vertex_offset;
		r->first_instance = first_instance;
		Commit(r->h);
		Signal();
	}

	// 383 in the app, "Grabador completo" (GSDeviceVK.h, More): with it, the passes' beginnings and ends too.
	static void CmdBeginRenderPass(VkCommandBuffer cmd, const VkRenderPassBeginInfo& info)
	{
		RBeginRenderPass* r = Begin<RBeginRenderPass>(OP_BEGIN_RENDER_PASS, cmd, info.clearValueCount * static_cast<u32>(sizeof(VkClearValue)));
		r->pass = info.renderPass;
		r->framebuffer = info.framebuffer;
		r->area = info.renderArea;
		r->clears = info.clearValueCount;
		if (info.clearValueCount)
			std::memcpy(r + 1, info.pClearValues, info.clearValueCount * sizeof(VkClearValue));
		Commit(r->h);
		s_passes++;
	}
	static void CmdEndRenderPass(VkCommandBuffer cmd)
	{
		Commit(Begin<REndRenderPass>(OP_END_RENDER_PASS, cmd)->h);
	}
	static void CmdClearAttachments(VkCommandBuffer cmd, u32 count, const VkClearAttachment* attachments, const VkClearRect& rect)
	{
		RClearAttachments* r = Begin<RClearAttachments>(OP_CALL, cmd);
		r->make = [](const Header* h) {
			const auto* r = reinterpret_cast<const RClearAttachments*>(h);
			vkCmdClearAttachments(h->cmd, r->count, r->attachments, 1, &r->rect);
		};
		r->rect = rect;
		r->count = count;
		std::memcpy(r->attachments, attachments, count * sizeof(VkClearAttachment));
		Commit(r->h);
	}
	void QueueImageBarrier(VkCommandBuffer cmd, VkPipelineStageFlags src_stages, VkPipelineStageFlags dst_stages, const VkImageMemoryBarrier& barrier)
	{
		CmdImageBarrier(cmd, src_stages, dst_stages, 0, barrier, true);
	}
	// 616 in the app, "Copias a la cola". The record keeps the values; the images and buffers live until their command buffer is done, as for the
	// commands the GS thread makes. A lone one does not wake the thread: the next draw, or whoever drains, does.
	void QueueCopyImage(VkCommandBuffer cmd, VkImage src, VkImageLayout src_layout, VkImage dst, VkImageLayout dst_layout, const VkImageCopy& region)
	{
		RCopyImage* r = Begin<RCopyImage>(OP_CALL, cmd);
		r->make = [](const Header* h) {
			const auto* r = reinterpret_cast<const RCopyImage*>(h);
			vkCmdCopyImage(h->cmd, r->src, r->src_layout, r->dst, r->dst_layout, 1, &r->region);
		};
		r->src = src;
		r->dst = dst;
		r->src_layout = src_layout;
		r->dst_layout = dst_layout;
		r->region = region;
		Commit(r->h);
	}
	void QueueUploadImage(VkCommandBuffer cmd, VkBuffer src, VkImage dst, VkImageLayout dst_layout, const VkBufferImageCopy& region)
	{
		RUploadImage* r = Begin<RUploadImage>(OP_CALL, cmd);
		r->make = [](const Header* h) {
			const auto* r = reinterpret_cast<const RUploadImage*>(h);
			vkCmdCopyBufferToImage(h->cmd, r->src, r->dst, r->dst_layout, 1, &r->region);
		};
		r->src = src;
		r->dst = dst;
		r->region = region;
		r->dst_layout = dst_layout;
		Commit(r->h);
	}
	void QueueClearImage(VkCommandBuffer cmd, VkImage image, VkImageLayout layout, const VkClearValue& value, const VkImageSubresourceRange& range)
	{
		RClearImage* r = Begin<RClearImage>(OP_CALL, cmd);
		r->make = [](const Header* h) {
			const auto* r = reinterpret_cast<const RClearImage*>(h);
			if (r->range.aspectMask == VK_IMAGE_ASPECT_COLOR_BIT)
				vkCmdClearColorImage(h->cmd, r->image, r->layout, &r->value.color, 1, &r->range);
			else
				vkCmdClearDepthStencilImage(h->cmd, r->image, r->layout, &r->value.depthStencil, 1, &r->range);
		};
		r->image = image;
		r->layout = layout;
		r->range = range;
		r->value = value;
		Commit(r->h);
	}
	// A record and a function of its own: with a second caller, CmdClearAttachments would no longer be part of OMSetRenderTargets, which would
	// change its shape (RCall).
	__attribute__((noinline)) static void QueueClearRect(VkCommandBuffer cmd, const VkClearAttachment& attachment, const VkClearRect& rect)
	{
		RClearRect* r = Begin<RClearRect>(OP_CALL, cmd);
		r->make = [](const Header* h) {
			const auto* r = reinterpret_cast<const RClearRect*>(h);
			vkCmdClearAttachments(h->cmd, 1, &r->attachment, 1, &r->rect);
		};
		r->rect = rect;
		r->attachment = attachment;
		Commit(r->h);
	}

	static void LogInterval(double seconds)
	{
		const double worker_ms = Common::Timer::ConvertValueToMilliseconds(s_worker_ticks.exchange(0, std::memory_order_relaxed));
		ProbeLog("GS recorder: interval=%.3f on=%d core=%d draws=%u records=%u drains_waited=%u drain_wait_ms=%.2f "
				 "worker_busy_ms=%.2f room_waits=%u passes=%u\n",
			seconds, g_on ? 1 : 0, s_core.load(std::memory_order_relaxed), s_draws, s_records, s_drains_waited,
			Common::Timer::ConvertValueToMilliseconds(s_drain_ticks), worker_ms, s_room_waits, s_passes);
		s_draws = s_records = s_drains_waited = s_room_waits = s_passes = 0;
		s_drain_ticks = 0;
	}

	// GS thread, at the start of each command buffer (ActivateCommandBuffer, after a submission drained the queue): take the
	// player's choice, and every ~5 s while on, the line.
	void FrameBoundary()
	{
		const Common::Timer::Value now = Common::Timer::GetCurrentValue();
		const bool wanted = g_forja_draw_thread_wanted.load(std::memory_order_relaxed) && !s_device_closed;
		if (wanted != g_on)
		{
			pxAssert(s_tail_published.load(std::memory_order_acquire) == s_head);
			if (g_on && s_interval_start != 0)
				LogInterval(Common::Timer::ConvertValueToSeconds(now - s_interval_start));
			if (!wanted || StartWorker())
			{
				g_on = wanted;
				s_interval_start = now;
				s_draws = s_records = s_drains_waited = s_room_waits = 0;
				s_drain_ticks = 0;
				s_worker_ticks.store(0, std::memory_order_relaxed);
				ProbeLog("GS recorder: %s\n", g_on ? "on (the draws' Vulkan calls on their own thread)" : "off");
			}
		}
		else if (g_on && Common::Timer::ConvertValueToSeconds(now - s_interval_start) >= 5.0)
		{
			LogInterval(Common::Timer::ConvertValueToSeconds(now - s_interval_start));
			s_interval_start = now;
		}
	}

	// GS thread, before the device goes (GSDeviceVK::Destroy, its last submission already made).
	void Shutdown()
	{
		s_device_closed = true;
		if (!s_thread_started)
		{
			g_on = false;
			return;
		}
		Drain();
		g_on = false;
		s_quit.store(true, std::memory_order_release);
		s_sema.NotifyOfWork();
		pthread_join(s_thread, nullptr);
		s_thread_started = false;
		s_ring.reset();
		ProbeLog("GS recorder: stopped with the device\n");
	}

	// GSDeviceVK::Create: a new device, so the recorder may start again.
	void DeviceCreated()
	{
		s_device_closed = false;
	}
} // namespace ForjaVkRec

#endif // PCSX2_PS4_VM_BOOT
