// SPDX-License-Identifier: GPL-3.0+
// Forja SX2 (335 in the app): "GS en dos hilos". See ForjaGsDosHilos.h.

#include "GS/ForjaGsDosHilos.h"
#include "ForjaGsPares.h"

#if defined(PCSX2_PS4)

#include "Config.h"
#include "ForjaGsPhase.h"
#include "ForjaGsTime.h"
#include "ForjaParejo.h"
#include "GS/ForjaClearOnce.h"
#include "GS/ForjaGsCopias.h"
#include "GS/GS.h"
#include "GS/GSState.h"
#include "GS/GSUtil.h"
#include "GS/Renderers/Common/GSDevice.h"
#include "GS/Renderers/Common/GSRenderer.h"

#include "common/AlignedMalloc.h"
#include "common/Assertions.h"
#include "common/FPControl.h"
#include "common/HostSys.h"
#include "common/Threading.h"
#include "common/Timer.h"

#if defined(PCSX2_PS4_VM_BOOT)
#include "ps4/core/ThreadCPUMetricsPS4.h"
#endif

#include "GS/ForjaStripInOrder.h"
#include <algorithm>
#include <bit>
#include <cstring>
#include <immintrin.h>
#include <new>
#include <thread>
#include <utility>
#if defined(PCSX2_PS4_VM_BOOT)
#include <unistd.h>
#endif

extern void ProbeLog(const char* format, ...); // ps4/core/ProbeLoggerPS4.cpp

extern std::atomic<u32> g_forja_reads_apart; // GSState.cpp
extern std::atomic<int> g_forja_gs_in_place, g_forja_gs_hot, g_forja_gs_run_trace; // the same (579)
extern std::atomic<int> g_forja_gs_nap, g_forja_gs_lead; // the same (587)
extern std::atomic<int> g_forja_gs_fetch; // the same (592)
extern std::atomic<int> g_forja_gs_tell; // the same (593)

namespace ForjaCopias
{
	std::atomic<int> g_on{1};
	const void* s_vertices = nullptr;
	const void* s_indices = nullptr;
	u64 s_last = 0, s_copied = 0;
	u64 (*s_look)(bool wake) = nullptr;
} // namespace ForjaCopias

namespace ForjaGsDos
{
	std::atomic<int> g_key{0};
	std::atomic<int> g_want{0};
	std::atomic<int> g_core{4};
	std::atomic<int> g_front_at{0};
	std::atomic<int> g_trace{0};
	__attribute__((used)) BackCounters g_back;
	static std::atomic<bool> s_run_off{false}; // one came out different: no more runs' traces this session (the plain draws' go on)
	std::atomic<bool> g_ee_reads{false};
	std::atomic<int> g_refresh_apart{1}; // 580
	static std::atomic<bool> s_refresh_whole{true}; // the next refresh goes as a command: only then does Settle look at the mode
	alignas(16) static u8 s_front_regs[sizeof(GSPrivRegSet)]; // the front's own registers, as of the last refresh it sent
	__attribute__((section(".data.forja_front"))) std::atomic<u64> g_vu_look_ns{0}; // with the front's others (GSState.cpp): it writes it
	alignas(64) int g_mode = Off; // read by both threads for every packet

	// ---------------------------------------------------------------------------------------------------------------------------------
	//  The packets. Every size is a multiple of 32 and every packet starts at one, inside one contiguous piece of the queue.
	// ---------------------------------------------------------------------------------------------------------------------------------
	enum Op : u32
	{
		OpWrap, // nothing: the rest of the ring up to its end
		OpDraw,
		OpClut, // a palette load
		OpTrxInit, // TRXDIR 0 or 1: a transfer starts
		OpData, // a piece of an upload
		OpFlushWrite, // what was sent of an upload goes to the GS memory
		OpMove, // GS memory -> GS memory
		OpCall, // mode 2: anything else, with the state whole (RunCommand); the front waits for it
		OpRefresh, // 580, mode 2: a refresh the front doesn't wait for (RefreshApart)
	};

	struct Header
	{
		u32 op, size;
	};

	// The registers of a GSDrawingContext (12), then its scissor and offsets apart: GSOffset has padding, so it can't be compared.
	static constexpr u32 CTX_REGS = 96;
	static constexpr u32 ENV_GLOBALS = 120; // PRIM ... TRXREG
	static constexpr u32 ENV_DRAW_GLOBALS = 88; // PRIM ... PABE: what a draw keeps when it starts (GSState::VertexKick)

	struct alignas(32) PkDraw
	{
		Header h;
		u32 nv, ni; // vertices and indices that follow
		u32 head, tail, next;
		u32 reason;
		u32 dirty;
		s32 backed_up_ctx;
		u32 uv_hack;
		u32 nsegs; // "A/B en un dibujo": its pieces (0: a plain draw)
		GSClut::ForjaMeta clut;
		alignas(32) GSVertex v;
		u8 env[ENV_GLOBALS];
		u8 env_ctx[2][CTX_REGS];
		u8 prev[ENV_DRAW_GLOBALS];
		u8 prev_ctx[CTX_REGS];
		alignas(16) GSVector4i prev_scissor[3];
		GSOffset prev_fb, prev_zb;
		alignas(32) GSVertexTrace::ForjaResult trace; // 378 in the app, "Traza delante": has_trace says whether it's there
		alignas(32) u32 has_trace;
		u64 v_at, v_end; // 579: where its vertices are in their own queue, and what it lets go of there when it has run; 0 and 0: they follow
	};

	struct alignas(32) PkAbSlot
	{
		u8 regs[CTX_REGS];
		GSVector4i scissor[3];
		GSOffset fb, zb;
	};

	struct alignas(32) PkAb
	{
		u64 tex[2], prim[2];
		u32 ctx[2];
		u32 has_b, slot;
		u32 by_rule, fogcol[2], pad; // 579
		PkAbSlot env[2];
		alignas(32) GSVertexTrace::ForjaResult trace[2]; // 573: each slot's whole piece of the run
		alignas(32) u32 has_trace[2];
	};

	struct alignas(32) PkClut
	{
		Header h;
		u32 flags; // GSState::m_forja_clut_note
		u32 pad;
		u64 tex0, texclut;
		GSClut::ForjaMeta before;
	};

	// 593 in the app, "Subida entera": in an OpData, instead of the TRXDIR 0 it has: the upload begins with it (its OpTrxInit is this packet too).
	// Only 2 bits of the register are something, and no game leaves this in the rest.
	static constexpr u64 TRX_BEGINS = 0x0593F0C0A5C3965Cull;
	struct alignas(32) PkTransfer
	{
		Header h;
		u32 len; // OpData
		u32 from; // 590: where its bytes start in the queue of uploads
		u64 blit, dir, pos, reg; // BITBLTBUF, TRXDIR, TRXPOS, TRXREG
		const u8* mem; // OpData whose bytes aren't behind: while comparing, or in the queue of uploads
		u64 hash; // 579, OpData: a whole upload's bytes (ForjaSubidas); 0: not taken
	};
	struct alignas(32) PkCall
	{
		Header h;
		u32 vsync, pad;
		void (*fn)(void*);
		void* arg;
	};
	static_assert(sizeof(PkCall) == 32);
	static constexpr u32 REFRESH_REGS = 17 * 16; // MTGS's RingCmdPacket_Vsync
	struct alignas(32) PkRefresh
	{
		Header h;
		void (*fn)(const u8* regs);
		alignas(16) u8 regs[REFRESH_REGS];
	};
	static_assert(sizeof(PkRefresh) == 288);
	static_assert(sizeof(PkTransfer) == 64 && sizeof(PkClut) % 32 == 0 && sizeof(PkDraw) % 32 == 0 && sizeof(PkAb) % 32 == 0);

	static constexpr u32 Align32(u32 size) { return (size + 31u) & ~31u; }

	// ---------------------------------------------------------------------------------------------------------------------------------
	//  Where the packets go: the queue, or a list each while comparing.
	// ---------------------------------------------------------------------------------------------------------------------------------
	static constexpr u32 RING_BYTES = 4u << 20; // the biggest packet (a draw of 65,532 vertices) takes 3 MB

	struct alignas(64) Producer
	{
		u64 head = 0;
		u64 tail_seen = 0;
		u64 told = 0; // up to where the back knows of (s_head)
		u64 asked = 0; // 575: up to where the lines were asked for (Commit)
		u64 looked = 0; // 579: where the back's position was last looked at to go back to the beginning (Reserve)
		u32 quiet = 0; // inside a GIF packet: how much waits to be told (Publish)
	};
	struct alignas(64) Consumer
	{
		u64 tail = 0;
		u64 asked = 0; // 592: up to where its lines are on their way to the cache
	};
	struct alignas(64) Ring
	{
		u8* at = nullptr;
	};
	// "used": without it the compiler takes these apart, and the front's position, written for every packet, ended up in the line of the
	// queue's address, which the back reads for every packet.
	__attribute__((used)) static Ring s_ring;
	__attribute__((used)) static Producer s_prod;
	__attribute__((used)) static Consumer s_cons;
	// Bytes ever written and ever run: what is between waits. A line each (one thread writes, the other reads).
	struct alignas(64) Position
	{
		std::atomic<u64> at{0};
	};
	static Position s_head, s_tail;

	// 590 in the app, "Subidas perezosas" (ForjaSubidas.h): the bytes of the uploads the back may never write, apart from the packets. The
	// front fills it; `kept` is up to where it can be filled again, which stays behind what the back has run.
	struct alignas(64) LateRing
	{
		u8* at = nullptr;
		u32 head = 0; // bytes ever taken
		u32 kept_seen = 0;
	};
	static LateRing s_uploads;
	struct alignas(64) LatePosition
	{
		std::atomic<u32> at{0};
	};
	static LatePosition s_uploads_kept;

	// Mode 2's thread and its waits. Never freed: the thread stays for the next game (the sampling profiler keeps it registered).
	struct alignas(64) Threaded
	{
		struct alignas(64) Flag
		{
			std::atomic<int> on{0};
		};
		Flag back_asleep; // the back sleeps: whoever leaves work wakes it
		Flag front_short; // the front sleeps for room
		Flag front_left; // the front stopped reading the ring: 1 the mode changed, 2 the GS closes
		Threading::KernelSemaphore wake_back, wake_front, start;
		Threading::UserspaceSemaphore called; // a command has run
		Threading::Thread thread;
		Host host = {};
	};
	static Threaded* s_threads = nullptr;
	static bool s_no_thread = false;

	static void WakeBack()
	{
		if (s_threads->back_asleep.on.exchange(0) != 0)
			s_threads->wake_back.Post();
	}

	struct List
	{
		u8* data = nullptr;
		u32 size = 0, capacity = 0;

		u8* Reserve(u32 bytes)
		{
			if (size + bytes > capacity)
			{
				const u32 grown = std::max<u32>((size + bytes) * 2, 1u << 20);
				u8* p = static_cast<u8*>(_aligned_malloc(grown, 64));
				if (!p)
					pxFailRel("GS en dos hilos: no memory to compare");
				if (size)
					std::memcpy(p, data, size);
				_aligned_free(data);
				data = p;
				capacity = grown;
			}
			return data + size;
		}
		void Free()
		{
			_aligned_free(data);
			data = nullptr;
			size = capacity = 0;
		}
	};
	static List s_list[2]; // compare: [0] the renderer's, [1] the front's
	static List* s_target = nullptr; // null: the queue

	// ---------------------------------------------------------------------------------------------------------------------------------
	//  Counters
	// ---------------------------------------------------------------------------------------------------------------------------------
	enum Why : u32
	{
		WhyEnv, // the registers of the next draw
		WhyDraw, // the registers of this draw
		WhyVertices,
		WhyIndices,
		WhyClut,
		WhyUpload,
		WhyOrder, // another packet, or one missing
		WhyState, // what is left after the packets
		WhyCount
	};
	static u64 s_diff[WhyCount] = {};
	static u64 s_diffs = 0, s_soft = 0; // soft: only the palette's "a draw wrote over it" mark (see GSState::FlushPrim)
	static bool s_diff_off = false; // a difference was seen: no more drawing from packets until the game closes
	static u32 s_diff_lines = 0;
	static const char* s_why_off = "-";

	struct alignas(64) FrontCounters // the front's
	{
		u64 draws = 0, cluts = 0, transfers = 0, bytes = 0, commands = 0, command_ticks = 0, room_waits = 0, room_ticks = 0, queue_max = 0,
			compared = 0, vu_waits = 0, vu_long = 0, palettes_once = 0, naps = 0, tells = 0, whole = 0;
	};
	static FrontCounters s_count;

	static void Different(Why why, const char* what, u32 where, u64 a, u64 b)
	{
		s_diff[why]++;
		s_diffs++;
		s_diff_off = true;
		if (s_diff_lines < 12)
		{
			s_diff_lines++;
			ProbeLog("GS dos hilos: difference in %s, word %u: renderer %016llx, front %016llx (mode %d, packet %llu)\n", what, where,
				static_cast<unsigned long long>(a), static_cast<unsigned long long>(b), g_mode, static_cast<unsigned long long>(s_count.compared));
		}
	}

	// The first different 8 bytes of two blocks, or -1.
	static int FirstDifference(const void* a, const void* b, u32 bytes)
	{
		if (std::memcmp(a, b, bytes) == 0)
			return -1;
		for (u32 i = 0; i + 8 <= bytes; i += 8)
		{
			if (std::memcmp(static_cast<const u8*>(a) + i, static_cast<const u8*>(b) + i, 8) != 0)
				return static_cast<int>(i / 8);
		}
		return static_cast<int>(bytes / 8);
	}
	static u64 Word(const void* p, int index, u32 bytes)
	{
		u64 v = 0;
		const u32 at = static_cast<u32>(index) * 8;
		if (at < bytes)
			std::memcpy(&v, static_cast<const u8*>(p) + at, std::min<u32>(8, bytes - at));
		return v;
	}
	static bool SameBlock(Why why, const char* what, const void* a, const void* b, u32 bytes)
	{
		const int at = FirstDifference(a, b, bytes);
		if (at < 0)
			return true;
		Different(why, what, static_cast<u32>(at), Word(a, at, bytes), Word(b, at, bytes));
		return false;
	}

	// ---------------------------------------------------------------------------------------------------------------------------------
	//  The queue
	// ---------------------------------------------------------------------------------------------------------------------------------
	static bool Consume();

	// 593 in the app, "Avisos por tanda": s_head's line is always in the back's cache, and an ordered store waits for it with everything written
	// before: some hundred cycles, at the end of each GIF packet of a frame of Battlefield 2 that left something, most of them a palette or some
	// small uploads. With it those wait for the draw behind them (told by itself, as always: the back must not run dry), for 8 KB, or for the
	// front to wait for anything (WaitRoom, VertexWait, the commands, and MTGS::RingLoop with TellAll).
	static constexpr u32 TELL_BYTES = 8192;
	static void Tell()
	{
		s_count.tells++;
		s_prod.told = s_prod.head;
		// In this order for both (BackWait does the opposite pair): either the back sees the packet or this sees it asleep.
		s_head.at.store(s_prod.head, std::memory_order_seq_cst);
		if (s_threads->back_asleep.on.load(std::memory_order_seq_cst) != 0) [[unlikely]]
			WakeBack();
	}

	// 587 in the app, "Siesta sin llamada": when the back is the slow one the queues are always full, and it woke the front with a kernel call for
	// every little it freed: 3,300 a second in Battlefield 2, 8 % of the thread that decides the FPS. The front, which has time to spare, looks at
	// the queue by itself every so often until an eighth of it is free. Nobody waits for that: what is left is milliseconds of the back's work.
	static bool Naps() { return g_forja_gs_nap.load(std::memory_order_relaxed) != 0; }
	template <typename Enough>
	static void FrontWait(const Enough& enough, u32 look_ns)
	{
		ForjaGsPhase::FrontScope part(ForjaGsPhase::FrontRoom); // 716
		s_count.room_waits++;
		const Common::Timer::Value start = Common::Timer::GetCurrentValue();
		u32 looked = 0;
		while (!enough())
		{
			if (looked < look_ns)
				looked += ShortSpin();
			else if (Naps())
			{
				s_count.naps++;
#if defined(PCSX2_PS4_VM_BOOT)
				usleep(100);
#else
				std::this_thread::sleep_for(std::chrono::microseconds(100));
#endif
			}
			else
			{
				s_threads->front_short.on.store(1);
				s_threads->wake_front.TimedWait(1); // or 1 ms: no wake-up can be lost
			}
		}
		if (s_threads->front_short.on.load(std::memory_order_relaxed) != 0)
			s_threads->front_short.on.store(0, std::memory_order_relaxed);
#if defined(PCSX2_PS4_VM_BOOT)
		PS4ThreadCPUMetrics::AddIdleNs(PS4ThreadCPUMetrics::Role::GSFront, looked); // looking isn't work: out of front_pct
#endif
		s_count.room_ticks += Common::Timer::GetCurrentValue() - start;
	}

	// Room for bytes more: waiting for the back, or running what waits when it is the same thread.
	static void WaitRoom(u32 bytes)
	{
		const auto fits = [bytes]() { return s_prod.head + bytes - s_prod.tail_seen <= RING_BYTES; };
		if (fits()) [[likely]]
			return;
		s_prod.tail_seen = s_tail.at.load(std::memory_order_acquire);
		if (fits())
			return;
		if (g_mode == Threads && s_prod.told != s_prod.head)
			Tell(); // nothing frees room for what the back doesn't know of
		if (g_mode != Threads)
		{
			s_count.room_waits++;
			const Common::Timer::Value start = Common::Timer::GetCurrentValue();
			Consume();
			s_prod.tail_seen = s_tail.at.load(std::memory_order_acquire);
			s_count.room_ticks += Common::Timer::GetCurrentValue() - start;
			return;
		}
		// The back is far behind: ~20 us looking, then asleep until it frees part of the queue.
		const u64 more = Naps() ? RING_BYTES / 8 : 0;
		FrontWait(
			[&]() {
				s_prod.tail_seen = s_tail.at.load(std::memory_order_acquire);
				return s_prod.head + bytes + more - s_prod.tail_seen <= RING_BYTES || s_prod.tail_seen == s_prod.head;
			},
			20000);
	}

	static void Publish(u32 bytes)
	{
		s_prod.head += bytes;
		if (g_mode != Threads)
		{
			s_head.at.store(s_prod.head, std::memory_order_release);
			s_prod.told = s_prod.head;
			return;
		}
		// 573: palettes and small uploads (four of every five packets in Battlefield 2) don't cost a trip of s_head's line to the back and
		// home each: they are told with the draw behind them, and always before the front leaves the GIF packet or waits.
		if (s_prod.head - s_prod.told < s_prod.quiet)
			return;
		Tell();
	}

	// 579 in the app, "Anillo caliente": a queue that goes round its 4 MB always writes and reads lines that have long left the CPU's 2 MB cache
	// (Battlefield 2: 5 MB a frame). While the back keeps up, the front goes back to the beginning every 256 KB instead, whose lines are still
	// there: as soon as what is free there is twice what waits (or it would be the front who waits), else it goes on as before.
	static constexpr u32 HOT_BYTES = 256u << 10;
	static bool HotAgain(u64 head, u64 tail, u32 size, u64 least)
	{
		const u64 lap = head & ~static_cast<u64>(size - 1);
		return tail > lap && tail - lap >= std::max<u64>(least, (head - tail) * 2);
	}

	static u8* Reserve(u32 bytes)
	{
		if (s_target)
			return s_target->Reserve(bytes);
		pxAssertRel(bytes <= RING_BYTES, "GS en dos hilos: packet bigger than the queue");
		const u32 pos = static_cast<u32>(s_prod.head & (RING_BYTES - 1));
		const u32 to_end = RING_BYTES - pos;
		bool wrap = to_end < bytes;
		if (!wrap && pos >= HOT_BYTES && s_prod.head - s_prod.looked >= HOT_BYTES / 8 && g_forja_gs_hot.load(std::memory_order_relaxed) != 0)
		{
			s_prod.looked = s_prod.head;
			s_prod.tail_seen = s_tail.at.load(std::memory_order_acquire);
			wrap = HotAgain(s_prod.head, s_prod.tail_seen, RING_BYTES, std::max<u64>(HOT_BYTES / 2, bytes));
		}
		if (wrap) // published by itself, so a packet of any size finds room once the queue is empty
		{
			WaitRoom(to_end);
			const Header h = {OpWrap, to_end};
			std::memcpy(s_ring.at + pos, &h, sizeof(h));
			Publish(to_end);
		}
		WaitRoom(bytes);
		return s_ring.at + (s_prod.head & (RING_BYTES - 1));
	}

	// 590: room for an upload's bytes in their own queue, all in one piece, or null: they go with the packet.
	static constexpr u32 UploadRoom(u32 len) { return (len + 63u) & ~63u; }
	static u8* ReserveUpload(u32 len, u32* from)
	{
		LateRing& q = s_uploads;
		const u32 bytes = UploadRoom(len), pos = q.head & (ForjaSubidas::kLateRing - 1);
		if (s_target || bytes > (512u << 10))
			return nullptr;
		const u32 start = pos + bytes > ForjaSubidas::kLateRing ? q.head + (ForjaSubidas::kLateRing - pos) : q.head;
		const auto fits = [&q, start, bytes]() { return start + bytes - q.kept_seen <= ForjaSubidas::kLateRing; };
		if (!fits())
		{
			q.kept_seen = s_uploads_kept.at.load(std::memory_order_acquire);
			if (!fits()) // the back is a megabyte and a half of uploads behind: this one goes with the packets, which wait for room if they must
				return nullptr;
		}
		q.head = start + bytes;
		*from = start;
		return q.at + (start & (ForjaSubidas::kLateRing - 1));
	}

	static void Commit(u32 bytes)
	{
		if (s_target)
		{
			s_target->size += bytes;
			return;
		}
		s_count.bytes += bytes;
		Publish(bytes);
		// The next packet's lines, asked for with write intent: they come from memory (the ring is bigger than the cache).
		// 575: each one once: most packets are of 64 to 192 bytes, and all sixteen were asked for again behind each of them.
		const u64 to = (s_prod.head + 1024) & ~static_cast<u64>(63);
		for (u64 i = std::max(s_prod.asked, s_prod.head & ~static_cast<u64>(63)); i < to; i += 64)
			__builtin_prefetch(s_ring.at + (i & (RING_BYTES - 1)), 1, 3);
		s_prod.asked = to;
	}

	// ---------------------------------------------------------------------------------------------------------------------------------
	//  579 in the app, "Vertices en su sitio": the vertices' own queue. The front writes each draw's straight there, one after another, and its
	//  packet says where they are: they aren't copied into the packet. Positions, as the other queue's, are bytes ever written; the back frees
	//  a draw's when it has run (PkDraw::v_end). The indices are few and go in the packet as always.
	// ---------------------------------------------------------------------------------------------------------------------------------
	static constexpr u32 VERTEX_BYTES = 4u << 20;
	static constexpr u32 VERTEX_MOST = 70000; // of one draw (65,532 with its triangles); past this they go back to the state's own buffers
	static constexpr u32 VERTEX_LEAST = 1024; // a draw doesn't begin with less room than this
	struct alignas(64) InPlace // the front's
	{
		u8* at = nullptr;
		u16* indices = nullptr;
		u64 begin = 0; // the draw being made
		u64 end = 0; // what the back has been told of
		u64 seen = 0, tail = 0; // what the back has let go of, and up to where that leaves free (begin, if it's everything)
		GSVertex* own_vertices = nullptr;
		u16* own_indices = nullptr;
		u32 own_most = 0;
	};
	static InPlace s_in_place;
	static Position s_vertex_tail; // the back's

	static void VertexTail()
	{
		s_in_place.seen = s_vertex_tail.at.load(std::memory_order_acquire);
		s_in_place.tail = s_in_place.seen == s_in_place.end ? s_in_place.begin : std::max(s_in_place.tail, s_in_place.seen);
	}
	// How many fit from there in one piece.
	static u32 VertexRoom(u64 at)
	{
		const u64 left = VERTEX_BYTES - (at & (VERTEX_BYTES - 1)), used = at - s_in_place.tail;
		return used > VERTEX_BYTES ? 0 : static_cast<u32>(std::min<u64>(std::min(left, VERTEX_BYTES - used) / sizeof(GSVertex), VERTEX_MOST));
	}
	// The back is a whole queue behind (or it is this same thread): until it frees something since VertexTail. (Something of its is there, or there
	// would be room.)
	static void VertexWait()
	{
		if (g_mode != Threads)
		{
			Consume();
			return;
		}
		if (s_prod.told != s_prod.head)
			Tell();
		const u64 least = Naps() ? VERTEX_BYTES / 8 : 1;
		FrontWait(
			[&]() {
				const u64 tail = s_vertex_tail.at.load(std::memory_order_acquire);
				return tail - s_in_place.seen >= least || (tail != s_in_place.seen && tail == s_in_place.end);
			},
			20000);
	}

	// 587 in the app, "Ventaja corta": a queue that is always full is 4 MB of packets and 4 MB of vertices, and the back reads each line long after
	// it left the 2 MB cache that both cores share. With a limit the front stays only some draws ahead, and "Anillo caliente" goes round in little.
	static constexpr u32 LEAD_MOST = 256; // a power of two
	static u64 s_lead_at[LEAD_MOST] = {}; // where each of the last draws ended
	static u64 s_lead_draws = 0;
	static void KeepLead()
	{
		const u64 draws = std::min<u32>(static_cast<u32>(std::max(g_forja_gs_lead.load(std::memory_order_relaxed), 0)), LEAD_MOST - 1);
		if (draws == 0 || g_mode != Threads)
			return;
		s_lead_at[s_lead_draws++ & (LEAD_MOST - 1)] = s_prod.head;
		if (s_lead_draws <= draws)
			return;
		if (s_prod.tail_seen >= s_lead_at[(s_lead_draws - 1 - draws) & (LEAD_MOST - 1)])
			return;
		s_prod.tail_seen = s_tail.at.load(std::memory_order_acquire);
		if (s_prod.tail_seen >= s_lead_at[(s_lead_draws - 1 - draws) & (LEAD_MOST - 1)])
			return;
		const u64 until = s_lead_at[(s_lead_draws - 1 - draws * 3 / 4) & (LEAD_MOST - 1)]; // a quarter of them at once
		FrontWait([&]() { return (s_prod.tail_seen = s_tail.at.load(std::memory_order_acquire)) >= until; }, 400000);
	}

	// ---------------------------------------------------------------------------------------------------------------------------------
	//  The front
	// ---------------------------------------------------------------------------------------------------------------------------------
	class GSDelante final : public GSState
	{
	public:
		GSDelante()
			: GSState(ForjaNoMemory())
		{
			m_forja_role = ForjaFront;
		}
		void Draw() override { pxFailRel("GS en dos hilos: the front doesn't draw"); }
		// The packet went out in GSState (ForjaNoteTransfer). Every way out of the renderer's Move leaves the transfer finished.
		void Move() override { m_env.TRXDIR.XDIR = 3; }
		// Only with AA1 in hardware, which turns this off (Blocked).
		bool IsCoverageAlphaSupported() override { return false; }
	};
	static GSDelante* s_front = nullptr;
	static constexpr u32 MAX_FRONT_SLOT = 65536;
	static u16 s_front_slot[MAX_FRONT_SLOT]; // 573: the indices of one slot of a run
	alignas(16) static u16 s_front_used[65536 + 8]; // 378 in the app: the front's own list for GSVertexTrace::Update

	// Compare: whether "A/B en un dibujo" leaves a pair of textures alone depends on a table the draws write (GSState::ForjaAbJoinCut): the
	// front takes the renderer's answers in order.
	static u8 s_skip[8192];
	static u32 s_skip_in = 0, s_skip_out = 0;
	bool SkipAnswer(bool renderer, bool skip)
	{
		if (renderer)
		{
			if (s_skip_in < sizeof(s_skip))
				s_skip[s_skip_in++] = skip;
			return skip;
		}
		return s_skip_out < s_skip_in ? s_skip[s_skip_out++] != 0 : skip;
	}
} // namespace ForjaGsDos

using namespace ForjaGsDos;

// -----------------------------------------------------------------------------------------------------------------------------------------
//  GSState's side: writing the packets (the front, and the renderer while comparing) and running them (the renderer).
// -----------------------------------------------------------------------------------------------------------------------------------------

void GSState::ForjaVerticesTake(u64 at, u32 count, u32 room)
{
	GSVertex* const to = reinterpret_cast<GSVertex*>(s_in_place.at + (at & (VERTEX_BYTES - 1)));
	if (count != 0)
		std::memmove(to, m_vertex->buff, count * sizeof(GSVertex));
	s_in_place.begin = at;
	m_vertex->buff = to;
	m_max_vertex_count = room - 4;
}

void GSState::ForjaVerticesInPlace(bool on)
{
	InPlace& p = s_in_place;
	if (on == m_forja_in_place)
		return;
	if (on)
	{
		if (m_used_buffers_idx != 1 || m_current_buffer_idx != 0 || GSConfig.UserHacks_DrawBuffering)
			return;
		if (!p.at)
		{
			p.at = static_cast<u8*>(_aligned_malloc(VERTEX_BYTES, 64));
			p.indices = static_cast<u16*>(_aligned_malloc((VERTEX_MOST * 3 + 16) * sizeof(u16), 64));
			if (!p.at || !p.indices)
			{
				_aligned_free(p.at);
				_aligned_free(p.indices);
				p.at = nullptr;
				p.indices = nullptr;
				return;
			}
		}
		const u32 count = std::max(m_vertex->tail, m_vertex->next);
		if (count >= VERTEX_MOST - 4)
			return;
		p.own_vertices = m_vertex->buff;
		p.own_indices = m_index->buff;
		p.own_most = m_max_vertex_count;
		const u64 from = p.begin = (p.end + VERTEX_BYTES - 1) & ~static_cast<u64>(VERTEX_BYTES - 1);
		VertexTail();
		m_forja_in_place = true;
		ForjaVerticesTake(from, count, VertexRoom(from));
		std::memcpy(p.indices, m_index->buff, m_index->tail * sizeof(u16));
		m_index->buff = p.indices;
		return;
	}
	m_forja_in_place = false;
	const GSVertex* const vertices = m_vertex->buff;
	const u32 count = std::max(m_vertex->tail, m_vertex->next), tail = m_vertex->tail, indices = m_index->tail;
	m_vertex->buff = p.own_vertices;
	m_index->buff = p.own_indices;
	m_max_vertex_count = p.own_most;
	m_vertex->tail = m_index->tail = 0; // (growing keeps nothing of them)
	while (m_max_vertex_count < count + 4 || m_max_vertex_count * 6 < indices)
		GrowVertexBuffer();
	std::memcpy(m_vertex->buff, vertices, count * sizeof(GSVertex));
	std::memcpy(m_index->buff, p.indices, indices * sizeof(u16));
	m_vertex->tail = tail;
	m_index->tail = indices;
}

bool GSState::ForjaVerticesGrow()
{
	InPlace& p = s_in_place;
	const u32 was = m_max_vertex_count, want = std::max(was + was / 2, 4096u);
	const u32 count = std::max(m_vertex->tail, m_vertex->next);
	if (want + 4 > VERTEX_MOST && was + 4 >= VERTEX_MOST)
	{
		ForjaVerticesInPlace(false);
		return false;
	}
	const u32 need = std::min(want + 4, VERTEX_MOST);
	for (;;)
	{
		VertexTail();
		if (const u32 room = VertexRoom(p.begin); room >= need)
		{
			m_max_vertex_count = room - 4;
			return true;
		}
		const u64 next = (p.begin | (VERTEX_BYTES - 1)) + 1;
		if (p.tail == p.begin) // nothing of the back's is there: from the beginning, over itself if need be
			p.tail = next;
		if (const u32 room = VertexRoom(next); room >= need)
		{
			ForjaVerticesTake(next, count, room);
			return true;
		}
		VertexWait();
	}
}

void GSState::ForjaVerticesNext(u32 count, u64 from, u64& at, u64& end)
{
	InPlace& p = s_in_place;
	at = from;
	end = p.end = from + ((count * sizeof(GSVertex) + 63) & ~static_cast<size_t>(63));
	const u64 tail = s_vertex_tail.at.load(std::memory_order_acquire), next = (end + VERTEX_BYTES - 1) & ~static_cast<u64>(VERTEX_BYTES - 1);
	const u32 used = static_cast<u32>(end & (VERTEX_BYTES - 1));
	const bool again = used >= HOT_BYTES && g_forja_gs_hot.load(std::memory_order_relaxed) != 0 && HotAgain(end, tail, VERTEX_BYTES, HOT_BYTES / 2);
	p.begin = again || VERTEX_BYTES - used < VERTEX_LEAST * 4 * sizeof(GSVertex) ? next : end;
	// (The room there is looked at when the packet has gone out: ForjaNoteDraw.)
}

// FlushPrim, before the draw: everything the renderer reads to draw it.
void GSState::ForjaNoteDraw()
{
	ForjaGsPhase::FrontScope part(ForjaGsPhase::FrontDraw); // 716
	ForjaSendOwedClut();
	const bool in_place = m_forja_in_place;
	const u32 nv = std::max(m_vertex->tail, m_vertex->next);
	const u32 ni = m_index->tail;
	const u32 nsegs = m_forja_ab.used ? static_cast<u32>(m_forja_ab.segs.size()) : 0;
	const u32 ab_bytes = nsegs ? sizeof(PkAb) + Align32(nsegs * sizeof(ForjaAbSeg)) : 0;
	const u32 bytes = sizeof(PkDraw) + ab_bytes + (in_place ? 0 : nv * sizeof(GSVertex)) + Align32(ni * sizeof(u16));
	u8* out = Reserve(bytes);
	PkDraw* const p = reinterpret_cast<PkDraw*>(out);
	p->h = {OpDraw, bytes};
	p->nv = nv;
	p->ni = ni;
	p->head = m_vertex->head;
	p->tail = m_vertex->tail;
	p->next = m_vertex->next;
	p->reason = static_cast<u32>(m_state_flush_reason);
	p->dirty = m_dirty_gs_regs;
	p->backed_up_ctx = m_backed_up_ctx;
	p->uv_hack = m_isPackedUV_HackFlag;
	p->nsegs = nsegs;
	m_mem.m_clut.ForjaGetMeta(p->clut);
	std::memcpy(&p->v, &m_v, sizeof(m_v));
	std::memcpy(p->env, &m_env, ENV_GLOBALS);
	std::memcpy(p->env_ctx[0], &m_env.CTXT[0], CTX_REGS);
	std::memcpy(p->env_ctx[1], &m_env.CTXT[1], CTX_REGS);
	const GSDrawingContext& ctx = m_prev_env.CTXT[m_prev_env.PRIM.CTXT];
	std::memcpy(p->prev, &m_prev_env, ENV_DRAW_GLOBALS);
	std::memcpy(p->prev_ctx, &ctx, CTX_REGS);
	std::memcpy(p->prev_scissor, &ctx.scissor, sizeof(ctx.scissor));
	p->prev_fb = ctx.offset.fb;
	p->prev_zb = ctx.offset.zb;
	p->has_trace = 0;
	// 573: and of a piece that waited for the other slot's and never got it: the back draws it from these same buffers (ForjaAbFlush).
	const bool alone = nsegs == 1 && !m_forja_ab.has_b && g_forja_gs_ab_regs.load(std::memory_order_relaxed) && ForjaAbAloneAsIs();
	if (m_forja_role == ForjaFront && (nsegs == 0 || alone) && ni != 0 && g_trace.load(std::memory_order_relaxed) > 0)
	{
		// 378 in the app, "Traza delante": the draw's vertex trace, here with what the back will draw it with (m_prev_env, ForjaRunDraw).
		const GSDrawingEnvironment* const env_was = m_draw_env;
		const GIFRegPRIM* const prim_was = PRIM;
		m_draw_env = &m_prev_env;
		PRIM = &m_prev_env.PRIM;
		UpdateContext();
		m_vt.m_forja_used_buffer = s_front_used;
		if (m_forja_running[0].Whole(ni) && g_forja_gs_run_trace.load(std::memory_order_relaxed) != 0) // 579, "Traza en la tira"
			m_vt.m_forja_running = &m_forja_running[0];
		m_vt.Update(m_vertex->buff, m_index->buff, alone ? m_vertex->next : m_vertex->tail, ni, GSUtil::GetPrimClass(PRIM->PRIM));
		m_vt.ForjaGive(p->trace);
		p->has_trace = 1;
		m_draw_env = env_was;
		PRIM = prim_was;
		UpdateContext();
	}
	out += sizeof(PkDraw);
	if (nsegs)
	{
		PkAb* const a = reinterpret_cast<PkAb*>(out);
		const ForjaAbState& ab = m_forja_ab;
		for (u32 s = 0; s < 2; s++)
		{
			a->tex[s] = ab.tex[s];
			a->prim[s] = ab.prim[s].U64;
			a->ctx[s] = ab.ctx[s];
			a->fogcol[s] = ab.fogcol[s];
			std::memcpy(a->env[s].regs, &ab.env[s], CTX_REGS);
			std::memcpy(a->env[s].scissor, &ab.env[s].scissor, sizeof(ab.env[s].scissor));
			a->env[s].fb = ab.env[s].offset.fb;
			a->env[s].zb = ab.env[s].offset.zb;
		}
		a->has_b = ab.has_b;
		a->slot = ab.slot;
		a->by_rule = ab.by_rule | (ab.other_mesh ? 2u : 0u);
		a->has_trace[0] = a->has_trace[1] = 0;
		if (m_forja_role == ForjaFront && ab.has_b && ni <= MAX_FRONT_SLOT && g_forja_gs_ab_passes.load(std::memory_order_relaxed) > 0 &&
			g_forja_gs_ab_regs.load(std::memory_order_relaxed) && !s_run_off.load(std::memory_order_relaxed) &&
			g_trace.load(std::memory_order_relaxed) > 0 &&
			(ForjaAbGoesByPasses() || (g_forja_gs_funde.load(std::memory_order_relaxed) != 0 && ForjaFundeFirst(true) >= 0))) // 579 in the app
		{
			// 573: a run that may go whole by passes is two draws, one for each slot: their traces here too. ForjaAbFlush gives every slot
			// its own copy of the vertices it uses; only the correction of a flat draw looks at the others, and those are left to the back.
			const GIFRegPRIM* const prim_was = PRIM;
			m_vt.m_forja_used_buffer = s_front_used;
			// 574: each piece nearly always goes through its vertices in order (ForjaStripInOrder), after the piece before's: then the ones that
			// each slot uses are ranges, and Update doesn't have to look for them.
			u32 each[2] = {}; // 579, "Traza en la tira": the indices of each slot, and if its strips left their trace
			for (u32 k = 0; k < nsegs; k++)
				each[ab.segs[k].slot] += (k + 1 < nsegs ? ab.segs[k + 1].start : ni) - ab.segs[k].start;
			const bool made = g_forja_gs_run_trace.load(std::memory_order_relaxed) != 0;
			const bool run[2] = {made && m_forja_running[0].Whole(each[0]), made && m_forja_running[1].Whole(each[1])};
			bool ordered = g_forja_gs_lotes.load(std::memory_order_relaxed) != 0 && !(run[0] && run[1]);
			u32 past = 0;
			for (u32 k = 0; ordered && k < nsegs; k++)
			{
				const u32 begin = ab.segs[k].start, end = k + 1 < nsegs ? ab.segs[k + 1].start : ni;
				if (begin >= end)
					continue;
				ordered = m_index->buff[begin] >= past && ForjaStripInOrder(m_index->buff, begin, end);
				past = m_index->buff[end - 1] + 1u;
			}
			for (u32 s = 0; s < 2; s++)
			{
				u32 n = 0, unique = 0;
				PRIM = &m_forja_ab.prim[s];
				m_context = &m_forja_ab.env[s];
				m_vt.m_forja_flat = false;
				if (run[s])
				{
					m_vt.m_forja_running = &m_forja_running[s];
					n = each[s];
				}
				else if (ordered && m_vt.ForjaWantsUsed())
				{
					for (u32 k = 0; k < nsegs; k++)
					{
						if (ab.segs[k].slot != s)
							continue;
						const u32 begin = ab.segs[k].start, end = k + 1 < nsegs ? ab.segs[k + 1].start : ni;
						if (begin >= end)
							continue;
						const u32 first = m_index->buff[begin], count = m_index->buff[end - 1] + 1u - first;
						__m128i x = _mm_add_epi16(_mm_set1_epi16(static_cast<s16>(first)), _mm_setr_epi16(0, 1, 2, 3, 4, 5, 6, 7));
						for (u32 j = 0; j < count; j += 8, x = _mm_add_epi16(x, _mm_set1_epi16(8)))
							_mm_storeu_si128(reinterpret_cast<__m128i*>(s_front_used + unique + j), x);
						unique += count;
						n += end - begin;
					}
				}
				if (run[s])
					;
				else if (n >= 6 && unique * 3 <= n * 2)
					m_vt.m_forja_used_given = unique;
				else
				{
					n = 0;
					for (u32 k = 0; k < nsegs; k++)
					{
						if (ab.segs[k].slot != s)
							continue;
						const u32 begin = ab.segs[k].start, count = (k + 1 < nsegs ? ab.segs[k + 1].start : ni) - begin;
						std::memcpy(s_front_slot + n, m_index->buff + begin, count * sizeof(u16));
						n += count;
					}
				}
				if (n == 0)
					continue;
				m_vt.Update(m_vertex->buff, s_front_slot, m_vertex->tail, n, GSUtil::GetPrimClass(PRIM->PRIM));
				if (m_vt.m_forja_flat)
					continue;
				m_vt.ForjaGive(a->trace[s]);
				a->has_trace[s] = 1;
			}
			PRIM = prim_was;
			UpdateContext();
		}
		std::memcpy(a + 1, ab.segs.data(), nsegs * sizeof(ForjaAbSeg));
		out += ab_bytes;
	}
	if (in_place) // 579
	{
		std::memcpy(out, m_index->buff, ni * sizeof(u16));
		ForjaVerticesNext(nv, s_in_place.begin, p->v_at, p->v_end);
		Commit(bytes);
		if (s_prod.told != s_prod.head)
			Tell();
		s_count.bytes += nv * sizeof(GSVertex);
		s_count.draws++;
		KeepLead();
		for (VertexTail(); VertexRoom(s_in_place.begin) < VERTEX_LEAST; VertexTail())
			VertexWait();
		ForjaVerticesTake(s_in_place.begin, 0, VertexRoom(s_in_place.begin));
		return;
	}
	p->v_at = p->v_end = 0;
	std::memcpy(out, m_vertex->buff, nv * sizeof(GSVertex));
	std::memcpy(out + nv * sizeof(GSVertex), m_index->buff, ni * sizeof(u16));
	Commit(bytes);
	if (s_prod.told != s_prod.head) // 593: as above
		Tell();
	if (m_forja_role == ForjaFront)
		s_count.draws++;
}

// 579 in the app, "Paletas repetidas": the pieces of a run (A1 B1 A2 B2 ...) load again and again the two palettes that the back has kept since the
// first two (ForjaClutKeepBefore, ForjaClutKeepAfter): 6,000 loads a frame of Battlefield 2. All that they change is which one is left loaded when the
// run ends: when both have been loaded since the last time the GS's memory changed, only the last one matters (where the two are over each other the
// last one wins, and the rest of the other's is already there). So they wait here, and the last one goes before whatever comes next.
void GSState::ForjaOweClut(int i)
{
	ForjaOwedClut& o = m_forja_owed_clut;
	o.flags = (o.on ? o.flags : 0) | m_forja_clut_note;
	o.on = true;
	o.tex0 = m_env.CTXT[i].TEX0.U64;
	o.texclut = m_env.TEXCLUT.U64;
	m_mem.m_clut.ForjaGetMeta(o.before);
	if (m_forja_role == ForjaFront)
		s_count.palettes_once++;
}

void GSState::ForjaSendOwedClut()
{
	ForjaOwedClut& o = m_forja_owed_clut;
	if (!o.on) [[likely]]
		return;
	o.on = false;
	PkClut* const p = reinterpret_cast<PkClut*>(Reserve(sizeof(PkClut)));
	p->h = {OpClut, sizeof(PkClut)};
	p->flags = o.flags;
	p->pad = 0;
	p->tex0 = o.tex0;
	p->texclut = o.texclut;
	p->before = o.before;
	Commit(sizeof(PkClut));
	if (m_forja_role == ForjaFront)
		s_count.cluts++;
}

// ApplyTEX0, before the palette load.
void GSState::ForjaNoteClut(int i)
{
	ForjaSendOwedClut();
	PkClut* const p = reinterpret_cast<PkClut*>(Reserve(sizeof(PkClut)));
	p->h = {OpClut, sizeof(PkClut)};
	p->flags = m_forja_clut_note;
	if (m_forja_ab.expect && !m_forja_ab.clut_ok[m_forja_ab.expect_slot]) // ForjaAbAfterClutWrite keeps it
		p->flags |= ForjaClutKeepAfter | (m_forja_ab.expect_slot << ForjaClutSlotShift);
	p->pad = 0;
	p->tex0 = m_env.CTXT[i].TEX0.U64;
	p->texclut = m_env.TEXCLUT.U64;
	m_mem.m_clut.ForjaGetMeta(p->before);
	Commit(sizeof(PkClut));
	if (m_forja_role == ForjaFront)
		s_count.cluts++;
}

void GSState::ForjaNoteTransferPacket(u32 op, const u8* mem, u32 len)
{
	ForjaSendOwedClut();
	m_forja_ab.clut_sent[0] = m_forja_ab.clut_sent[1] = false; // 579
	const bool copy = op == OpData && !s_target;
	const bool hash = copy && m_tr.end == 0 && static_cast<int>(len) >= m_tr.total && ForjaSubidas::Knows(m_tr.m_blit.DPSM) &&
		ForjaSubidas::On();
	u32 from = 0;
	u8* apart = nullptr; // 590
	if (hash && ForjaSubidas::s_late_may.load(std::memory_order_relaxed) &&
		ForjaSubidas::CanBeLate(m_tr.m_blit, m_tr.x, m_tr.y, m_tr.w, m_tr.h, m_tr.total) &&
		ForjaSubidas::WorthBeingLate(m_tr.m_blit, m_tr.x, m_tr.y))
		apart = ReserveUpload(len, &from);
	const u32 bytes = sizeof(PkTransfer) + (copy && !apart ? Align32(len) : 0);
	PkTransfer* const p = reinterpret_cast<PkTransfer*>(Reserve(bytes));
	p->h = {op, bytes};
	p->len = len;
	p->from = from;
	p->blit = m_env.BITBLTBUF.U64;
	p->dir = m_env.TRXDIR.U64;
	p->pos = m_env.TRXPOS.U64;
	p->reg = m_env.TRXREG.U64;
	p->mem = copy ? apart : mem;
	p->hash = 0;
	if (copy)
	{
		ForjaGsPhase::FrontScope part(ForjaGsPhase::FrontUpload); // 716
		if (apart)
			p->hash = ForjaSubidas::Hash<true, true>(apart, mem, len);
		else if (hash)
			p->hash = ForjaSubidas::Hash<true>(reinterpret_cast<u8*>(p + 1), mem, len); // 579: while it copies them
		else
			std::memcpy(p + 1, mem, len);
	}
	Commit(bytes);
	if (m_forja_role == ForjaFront)
		s_count.transfers++;
}

// TRXDIR 0 or 1.
void GSState::ForjaNoteTrxInit()
{
	ForjaNoteTransferPacket(OpTrxInit, nullptr, 0);
}

void GSState::ForjaNoteMove()
{
	ForjaNoteTransferPacket(OpMove, nullptr, 0);
}

// Write, after m_tr.Update. True for the front: its counters move on as WriteData's do and there's nothing else to do.
bool GSState::ForjaNoteData(const u8* mem, int len)
{
	ForjaNoteTransferPacket(OpData, mem, static_cast<u32>(len));
	if (m_forja_role != ForjaFront)
		return false;
	if (m_tr.end == 0 && len >= m_tr.total)
	{
		m_tr.start = m_tr.end = m_tr.total;
		m_env.TRXDIR.XDIR = 3;
		return true;
	}
	m_tr.end += len;
	if (m_tr.end >= m_tr.total && m_tr.write)
	{
		m_tr.start = m_tr.end;
		m_env.TRXDIR.XDIR = 3;
	}
	return true;
}

// 593 in the app, "Subida entera": an upload comes nearly always in one piece and with the same shape: a tag with its registers by their address
// (BITBLTBUF or not, TRXPOS, TRXREG, TRXDIR 0) and right behind it the tag of its IMAGE, with all of it there; four of every five packets of
// Battlefield 2 with uploads are five of those in a row. The front does here, once, what the four handlers, Transfer and Write do for one, in the
// same order, and the back gets one packet instead of two: OpData with TRX_BEGINS in the place of TRXDIR, which here is 0. The draws that an upload
// makes go (Flush, CheckWriteOverlap) come out before that packet and used to come between the two: drawing looks neither at the upload's registers
// nor at m_tr. Returns the quadwords read, and leaves the path as the last tag does; 0: what comes isn't that.
u32 GSState::ForjaUploads(const u8* const mem, const u32 size, GIFPath& path)
{
	extern u32 g_forja_crowd_trace;
	if (m_forja_role != ForjaFront || s_target || g_forja_crowd_trace > 0)
		return 0;
	const u8* at = mem;
	const u8* last = nullptr;
	u32 left = size;
	while (left > 5 && (!m_tr.write || m_tr.end <= m_tr.start)) // (nothing of another one waiting: FlushWrite)
	{
		u64 tag, image, dir;
		std::memcpy(&tag, at, 8);
		// PACKED, one register (A+D), without PRIM; 3 of them, or 4
		if ((tag & (0xfull << 60 | 3ull << 58 | 1ull << 46)) != 1ull << 60 || (at[8] & 15) != GIF_REG_A_D)
			break;
		const u32 regs = static_cast<u32>(tag & 0x7fff);
		if (regs != 3 && (regs != 4 || (at[24] & 0x7F) != GIF_A_D_REG_BITBLTBUF || left < 7))
			break;
		const u8* const r = at + (regs - 2) * 16; // TRXPOS
		std::memcpy(&dir, r + 32, 8);
		std::memcpy(&image, r + 48, 8);
		const u32 qwc = static_cast<u32>(image & 0x7fff);
		if ((r[8] & 0x7F) != GIF_A_D_REG_TRXPOS || (r[24] & 0x7F) != GIF_A_D_REG_TRXREG || (r[40] & 0x7F) != GIF_A_D_REG_TRXDIR || dir != 0 ||
			((image >> 58) & 3) != GIF_FLG_IMAGE || qwc == 0 || left < regs + 2 + qwc)
			break;

		if (regs == 4)
			std::memcpy(&m_env.BITBLTBUF, at + 16, 8);
		std::memcpy(&m_env.TRXPOS, r, 8);
		std::memcpy(&m_env.TRXREG, r + 16, 8);
		m_forja_pares_written = true;
		if (m_forja_ab.used || m_forja_pares.used)
			Flush(GSFlushReason::GSTRANSFER);
		m_env.TRXDIR.U64 = 0;
		m_tr.Init(m_env.TRXPOS, m_env.TRXREG, m_env.BITBLTBUF, true);
		ForjaSendOwedClut();
		m_forja_ab.clut_sent[0] = m_forja_ab.clut_sent[1] = false;
		if (m_forja_ab.used || m_forja_pares.used) // Write's
			Flush(GSFlushReason::GSTRANSFER);
		ForjaUploadCut(); // 594
		int len = static_cast<int>(qwc * 16);
		if (m_tr.Update(m_tr.w, m_tr.h, GSLocalMemory::m_psm[m_tr.m_blit.DPSM].trbpp, len)) [[likely]]
		{
			m_env.TRXDIR.U64 = TRX_BEGINS;
			ForjaNoteData(r + 64, len);
			m_env.TRXDIR.U64 ^= TRX_BEGINS;
		}
		else
		{
			ForjaNoteTrxInit();
			m_env.TRXDIR.XDIR = 3;
		}
		s_count.whole++;
		last = r + 48;
		at = r + 64 + qwc * 16;
		left -= regs + 2 + qwc;
	}
	if (last)
	{
		path.SetTag(last);
		path.nloop = 0;
		m_q = 1.0f;
	}
	return size - left;
}

// FlushWrite. True for the front.
bool GSState::ForjaNoteFlushWrite()
{
	if (!m_tr.write || m_tr.end - m_tr.start <= 0)
		return true; // nothing pending, for either
	ForjaNoteTransferPacket(OpFlushWrite, nullptr, 0);
	if (m_forja_role != ForjaFront)
		return false;
	m_tr.start = m_tr.end;
	if (m_tr.start >= m_tr.total)
		m_env.TRXDIR.XDIR = 3;
	return true;
}

// FlushPrim in the front, after its packet: what drawing leaves in the state this side keeps.
void GSState::ForjaFrontDrew()
{
	if (m_forja_ab.used)
	{
		m_env.CTXT[m_forja_ab.ctx[0] & 1].UpdateScissor();
		if (m_forja_ab.has_b)
			m_env.CTXT[m_forja_ab.ctx[1] & 1].UpdateScissor();
		ForjaAbReset();
	}
	else
		m_env.CTXT[PRIM->CTXT].UpdateScissor();
	// GSRendererHW::Draw does it with the palettes drawn by the CPU (cpuCLUTRender), except for the draws it leaves early: comparing, that
	// is the "soft" count. It only decides how the next draws look for a palette being drawn.
	// 457 in the app: and with the palettes taken from a target (gpuTargetCLUT), as Draw does.
	if (GSConfig.UserHacks_CPUCLUTRender > 0 || GSConfig.UserHacks_GPUTargetCLUTMode != GSGPUTargetCLUTMode::Disabled)
		m_mem.m_clut.ClearDrawInvalidity();
}

// The renderer's table for its SwPrimRender (its own, looked up by FRAME and ZBUF as the register handlers do).
struct alignas(64) ForjaFzb4Cache // a line of its own
{
	u64 key[2];
	GSPixelOffset4* off[2];
	u32 next;
};
static ForjaFzb4Cache s_fzb4 = {};

GSPixelOffset4* GSState::ForjaFzb4(const GSDrawingContext& ctx)
{
	const u64 key = (static_cast<u64>(ctx.FRAME.U32[0] & 0x3f3f01ff) << 32) | (ctx.ZBUF.U32[0] & 0x3f0001ff);
	for (u32 i = 0; i < 2; i++)
	{
		if (s_fzb4.off[i] && s_fzb4.key[i] == key)
			return s_fzb4.off[i];
	}
	const u32 i = s_fzb4.next;
	s_fzb4.next ^= 1;
	s_fzb4.key[i] = key;
	s_fzb4.off[i] = m_mem.GetPixelOffset4(ctx.FRAME, ctx.ZBUF);
	return s_fzb4.off[i];
}

// 579 in the app, "Material y luz en un dibujo": both slots' traces are here and can be taken without looking at the vertices, which are still the
// whole run's. Now and then it says no, and ForjaTraceTake compares them.
bool GSState::ForjaFundeTraces()
{
	static u32 s_turn = 0;
	return m_forja_ab_trace[0] && m_forja_ab_trace[1] && g_trace.load(std::memory_order_relaxed) > 1 && !s_run_off.load(std::memory_order_relaxed) &&
		   g_back.run_checked >= 4096 && (++s_turn & 255) != 0;
}

// 378 in the app, "Traza delante". True: the front's vertex trace is this draw's. Mode 1 works both out, compares and keeps this side's.
bool GSState::ForjaTraceTake()
{
	const bool tme = PRIM->TME != 0;
	const int mode = g_trace.load(std::memory_order_relaxed);
	if (mode <= 0)
		return false;
	static u32 s_turn = 0;
	if (m_forja_trace == m_forja_ab_trace[0] || m_forja_trace == m_forja_ab_trace[1]) // 573
	{
		static u32 s_run_turn = 0;
		if (s_run_off.load(std::memory_order_relaxed))
			return false;
		if (!m_forja_trace_sure && (mode == 1 || g_back.run_checked < 4096 || (++s_run_turn & 255) == 0))
		{
			m_vt.Update(m_vertex->buff, m_index->buff, m_vertex->tail, m_index->tail, GSUtil::GetPrimClass(PRIM->PRIM));
			g_back.run_checked++;
			if (!m_vt.ForjaSame(*m_forja_trace, tme) ||
				(tme && m_context->TEX1.MXL != 0 && std::memcmp(&m_vt.m_lod, &m_forja_trace->lod, sizeof(m_vt.m_lod)) != 0))
			{
				g_back.run_wrong++;
				s_run_off.store(true, std::memory_order_relaxed);
			}
			return true;
		}
		m_vt.ForjaTake(*m_forja_trace, tme);
		g_back.run_taken++;
		return true;
	}
	if (mode == 1 || g_back.trace_checked < 4096 || (++s_turn & 255) == 0)
	{
		m_vt.Update(m_vertex->buff, m_index->buff, m_vertex->tail, m_index->tail, GSUtil::GetPrimClass(PRIM->PRIM));
		g_back.trace_checked++;
		if (!m_vt.ForjaSame(*m_forja_trace, tme) && ++g_back.trace_wrong && mode == 2)
			g_trace.store(1, std::memory_order_relaxed); // only comparing from now on
		return true;
	}
	m_vt.ForjaTake(*m_forja_trace, tme);
	g_back.trace_taken++;
	return true;
}

void GSState::ForjaRunDraw(const void* packet)
{
	const PkDraw* const p = static_cast<const PkDraw*>(packet);
	const u8* in = reinterpret_cast<const u8*>(p + 1);
	m_vertex->tail = m_vertex->next = m_vertex->head = 0;
	m_index->tail = 0;
	// (With pieces of two slots, a vertex per index too: a draw that has to take its indices apart would grow them while they are another's.)
	while (m_max_vertex_count < std::max(p->nv, p->nsegs ? p->ni : 0u) || m_max_vertex_count * 6 < p->ni)
		GrowVertexBuffer();

	std::memcpy(&m_env, p->env, ENV_GLOBALS);
	std::memcpy(&m_env.CTXT[0], p->env_ctx[0], CTX_REGS);
	std::memcpy(&m_env.CTXT[1], p->env_ctx[1], CTX_REGS);
	std::memcpy(&m_prev_env, p->prev, ENV_DRAW_GLOBALS);
	GSDrawingContext& ctx = m_prev_env.CTXT[m_prev_env.PRIM.CTXT];
	std::memcpy(&ctx, p->prev_ctx, CTX_REGS);
	std::memcpy(&ctx.scissor, p->prev_scissor, sizeof(ctx.scissor));
	ctx.offset.fb = p->prev_fb;
	ctx.offset.zb = p->prev_zb;
	ctx.offset.fzb4 = ForjaFzb4(ctx);
	std::memcpy(&m_v, &p->v, sizeof(m_v));
	m_mem.m_clut.ForjaPutMeta(p->clut);
	m_state_flush_reason = static_cast<GSFlushReason>(p->reason);
	m_dirty_gs_regs = p->dirty;
	m_backed_up_ctx = p->backed_up_ctx;
	m_isPackedUV_HackFlag = p->uv_hack != 0;

	if (p->nsegs)
	{
		const PkAb* const a = reinterpret_cast<const PkAb*>(in);
		ForjaAbState& ab = m_forja_ab;
		ab.used = true;
		ab.expect = false;
		ab.has_b = a->has_b != 0;
		ab.slot = a->slot;
		ab.by_rule = (a->by_rule & 1) != 0;
		ab.other_mesh = (a->by_rule & 2) != 0;
		ab.need_rule = false; // learnt in the front
		for (u32 s = 0; s < (ab.has_b ? 2u : 1u); s++)
		{
			ab.tex[s] = a->tex[s];
			ab.prim[s].U64 = a->prim[s];
			ab.ctx[s] = a->ctx[s];
			ab.fogcol[s] = a->fogcol[s];
			std::memcpy(&ab.env[s], a->env[s].regs, CTX_REGS);
			std::memcpy(&ab.env[s].scissor, a->env[s].scissor, sizeof(ab.env[s].scissor));
			ab.env[s].offset.fb = a->env[s].fb;
			ab.env[s].offset.zb = a->env[s].zb;
			ab.env[s].offset.fzb4 = ForjaFzb4(ab.env[s]);
		}
		const ForjaAbSeg* const segs = reinterpret_cast<const ForjaAbSeg*>(a + 1);
		ab.segs.assign(segs, segs + p->nsegs);
		for (u32 s = 0; s < 2; s++)
			m_forja_ab_trace[s] = a->has_trace[s] ? &a->trace[s] : nullptr; // 573
		in += sizeof(PkAb) + Align32(p->nsegs * sizeof(ForjaAbSeg));
	}

	// 575 in the app: a run with its two slots is never drawn from these buffers: each part is copied apart (ForjaAbCompact), only reading
	// from here. It reads them from the packet, which stays in the ring until this comes back.
	GSVertex* const own_vertices = m_vertex->buff;
	u16* const own_indices = m_index->buff;
	const u8* const vertices = p->v_end != 0 ? s_in_place.at + (p->v_at & (VERTEX_BYTES - 1)) : in; // 579
	const u8* const indices = p->v_end != 0 ? in : in + p->nv * sizeof(GSVertex);
	const bool lent = p->nsegs != 0 && m_forja_ab.has_b && (reinterpret_cast<uintptr_t>(vertices) & 31) == 0 && g_forja_gs_ab_regs.load(std::memory_order_relaxed);
	if (lent)
	{
		m_vertex->buff = const_cast<GSVertex*>(reinterpret_cast<const GSVertex*>(vertices));
		m_index->buff = const_cast<u16*>(reinterpret_cast<const u16*>(indices));
		ForjaCopias::s_vertices = vertices; // 588
		ForjaCopias::s_indices = indices;
	}
	else if (p->has_trace && p->v_end != 0 && (reinterpret_cast<uintptr_t>(vertices) & 31) == 0 && ForjaCopias::g_on.load(std::memory_order_relaxed) != 0 &&
			 GSIsHardwareRenderer())
	{
		// 588: a plain draw too, as long as it goes the short way ("Dibujo repetido"), which looks at none of them. What changes a vertex in its
		// place may do it: the front doesn't read them again. Whoever goes the whole way takes them first to the buffers of always, that grow
		// and are exchanged (ForjaOwnVertices).
		m_forja_own_vertices = own_vertices;
		m_forja_own_indices = own_indices;
		m_vertex->buff = const_cast<GSVertex*>(reinterpret_cast<const GSVertex*>(vertices));
		m_index->buff = const_cast<u16*>(reinterpret_cast<const u16*>(indices));
		ForjaCopias::s_vertices = vertices;
		ForjaCopias::s_indices = indices;
	}
	else
	{
		ForjaGsPhase::CopyScope copying; // 716
		std::memcpy(m_vertex->buff, vertices, p->nv * sizeof(GSVertex));
		std::memcpy(m_index->buff, indices, p->ni * sizeof(u16));
	}
	m_vertex->head = p->head;
	m_vertex->tail = p->tail;
	m_vertex->next = p->next;
	m_index->tail = p->ni;

	m_draw_env = &m_prev_env;
	PRIM = &m_prev_env.PRIM;
	UpdateContext();

	m_forja_trace = p->has_trace ? &p->trace : nullptr; // 378 in the app
	FlushPrimDraw();
	m_forja_trace = nullptr;
	m_forja_ab_trace[0] = m_forja_ab_trace[1] = nullptr;
	if (lent)
	{
		m_vertex->buff = own_vertices;
		m_index->buff = own_indices;
		ForjaCopias::s_vertices = ForjaCopias::s_indices = nullptr;
	}
	else if (m_forja_own_vertices)
	{
		m_vertex->buff = std::exchange(m_forja_own_vertices, nullptr);
		m_index->buff = m_forja_own_indices;
		ForjaCopias::s_vertices = ForjaCopias::s_indices = nullptr;
	}

	m_draw_env = &m_env;
	PRIM = &m_env.PRIM;
	UpdateContext();
	m_backed_up_ctx = -1;
	m_dirty_gs_regs = 0;
	m_state_flush_reason = GSFlushReason::UNKNOWN;
	m_vertex->head = m_vertex->tail = m_vertex->next = 0;
	m_index->tail = 0;
}

// 588: what the running packet lent, to the buffers of always.
__noinline void GSState::ForjaTakeVertices()
{
	GSVertex* const vertices = std::exchange(m_forja_own_vertices, nullptr);
	std::memcpy(vertices, m_vertex->buff, std::max(m_vertex->tail, m_vertex->next) * sizeof(GSVertex));
	std::memcpy(m_forja_own_indices, m_index->buff, m_index->tail * sizeof(u16));
	m_vertex->buff = vertices;
	m_index->buff = m_forja_own_indices;
	ForjaCopias::s_vertices = ForjaCopias::s_indices = nullptr;
}

void GSState::ForjaRunClut(const void* packet)
{
	const PkClut* const p = static_cast<const PkClut*>(packet);
	GSClut& clut = m_mem.m_clut;
	clut.ForjaPutMeta(p->before);
	if (p->flags & ForjaClutKeepBefore)
		clut.ForjaSave(m_forja_ab_clut[0]);
	if (p->flags & ForjaClutNewAddress)
		m_channel_shuffle_finish = true;
	GIFRegTEX0 TEX0;
	GIFRegTEXCLUT TEXCLUT;
	TEX0.U64 = p->tex0;
	TEXCLUT.U64 = p->texclut;
	clut.Write(TEX0, TEXCLUT);
	if (p->flags & ForjaClutKeepAfter)
		clut.ForjaSave(m_forja_ab_clut[(p->flags >> ForjaClutSlotShift) & 1]);
}

// 573 in the app: a palette load with another one right behind it (OpClut, OpClut) that writes over all of its entries: true to leave it out.
// Between the two nobody reads the table nor changes the GS's memory, and the second begins by putting back its own registers (`before`).
// The first 4,096 and then one of every 256 are done both ways and compared.
bool GSState::ForjaSkipClut(const void* packet, const void* next)
{
	const PkClut* const a = static_cast<const PkClut*>(packet);
	const PkClut* const b = static_cast<const PkClut*>(next);
	if (b->h.op != OpClut || (a->flags & ForjaClutKeepAfter) || (b->flags & ForjaClutKeepBefore) || g_back.clut_wrong != 0 ||
		!g_forja_gs_ab_regs.load(std::memory_order_relaxed))
		return false;
	GIFRegTEX0 A, B;
	A.U64 = a->tex0;
	B.U64 = b->tex0;
	const auto four = [](u32 psm) { return psm == PSMT4 || psm == PSMT4HL || psm == PSMT4HH; };
	const auto eight = [](u32 psm) { return psm == PSMT8 || psm == PSMT8H; };
	if (A.CSM != 0 || B.CSM != 0 || A.CPSM != PSMCT32 || B.CPSM != PSMCT32 || A.CSA != B.CSA)
		return false;
	if (four(B.PSM) ? !four(A.PSM) : (!eight(B.PSM) || (!eight(A.PSM) && !(four(A.PSM) && B.CSA == 0))))
		return false;
	static u32 turn = 0;
	if (g_back.clut_checked < 4096 || (++turn & 255) == 0)
	{
		static GSClut::ForjaSaved start, both, one;
		GSClut& clut = m_mem.m_clut;
		const bool finish = m_channel_shuffle_finish;
		GSClut::ForjaSaved* const slots = m_forja_ab_clut;
		static GSClut::ForjaSaved apart[3];
		m_forja_ab_clut = apart; // the second keeps its table for a run (ForjaClutKeepAfter) when its turn comes, not here
		clut.ForjaSave(start);
		ForjaRunClut(a);
		ForjaRunClut(b);
		clut.ForjaSave(both);
		clut.ForjaRestore(start);
		ForjaRunClut(b);
		clut.ForjaSave(one);
		clut.ForjaRestore(start);
		m_forja_ab_clut = slots;
		m_channel_shuffle_finish = finish;
		g_back.clut_checked++;
		if (std::memcmp(both.clut, one.clut, sizeof(one.clut)) != 0 || both.write.TEX0.U64 != one.write.TEX0.U64 ||
			both.write.TEXCLUT.U64 != one.write.TEXCLUT.U64 || both.write.dirty != one.write.dirty || both.write.next_tex0 != one.write.next_tex0 ||
			both.cbp[0] != one.cbp[0] || both.cbp[1] != one.cbp[1])
			g_back.clut_wrong++;
		return false; // done as always
	}
	if (a->flags & ForjaClutNewAddress)
		m_channel_shuffle_finish = true;
	g_back.clut_skipped++;
	return true;
}

void GSState::ForjaRunTransfer(const void* packet)
{
	const PkTransfer* const p = static_cast<const PkTransfer*>(packet);
	m_env.BITBLTBUF.U64 = p->blit;
	m_env.TRXDIR.U64 = p->dir;
	m_env.TRXPOS.U64 = p->pos;
	m_env.TRXREG.U64 = p->reg;
	switch (p->h.op)
	{
		case OpTrxInit:
			m_tr.Init(m_env.TRXPOS, m_env.TRXREG, m_env.BITBLTBUF, m_env.TRXDIR.XDIR == 0);
			break;
		case OpData:
		{
			int len = static_cast<int>(p->len);
			if (p->dir == TRX_BEGINS) // 593: with its OpTrxInit in it
			{
				m_env.TRXDIR.U64 = 0;
				m_tr.Init(m_env.TRXPOS, m_env.TRXREG, m_env.BITBLTBUF, true);
			}
			if (m_tr.Update(m_tr.w, m_tr.h, GSLocalMemory::m_psm[m_tr.m_blit.DPSM].trbpp, len))
				WriteData(p->mem ? p->mem : reinterpret_cast<const u8*>(p + 1), len, p->hash);
			break;
		}
		case OpFlushWrite:
			FlushWriteData();
			break;
		case OpMove:
			Move();
			break;
		default:
			break;
	}
}

// 457 in the app: nothing waiting and only the first of drawBuffering's buffers in use: how the renderer draws from the packets, one draw in
// each (the front does the waiting), and how it takes the front's state.
void GSState::ForjaOneBuffer()
{
	for (int i = 0; i < MAX_DRAW_BUFFERS; i++)
	{
		m_vertex_buffers[i].head = m_vertex_buffers[i].tail = m_vertex_buffers[i].next = m_vertex_buffers[i].xy_tail = 0;
		m_index_buffers[i].tail = 0;
	}
	m_used_buffers_idx = 1;
	m_current_buffer_idx = 0;
	m_vertex = &m_vertex_buffers[0];
	m_index = &m_index_buffers[0];
}

// The state GIF packets leave, whole, from one side to the other (nothing in the queue).
void GSState::ForjaHandOver(GSState& to, const GSState& from)
{
	const bool to_front = to.m_forja_role == ForjaFront;
	std::memcpy(&to.m_env, &from.m_env, sizeof(to.m_env));
	std::memcpy(&to.m_prev_env, &from.m_prev_env, sizeof(to.m_prev_env));
	for (GSDrawingEnvironment* env : {&to.m_env, &to.m_prev_env})
	{
		for (GSDrawingContext& ctx : env->CTXT)
			ctx.offset.fzb4 = to_front ? nullptr : to.m_mem.GetPixelOffset4(ctx.FRAME, ctx.ZBUF);
	}
	std::memcpy(&to.m_v, &from.m_v, sizeof(to.m_v));
	to.m_q = from.m_q;
	std::memcpy(to.m_path, from.m_path, sizeof(to.m_path));
	GSClut::ForjaMeta meta;
	from.m_mem.m_clut.ForjaGetMeta(meta);
	to.m_mem.m_clut.ForjaPutMeta(meta);

	// 457 in the app: with drawBuffering up to three draws wait at once, each with its registers. All of them go, and which one is current.
	const bool buffering = GSConfig.UserHacks_DrawBuffering || from.m_used_buffers_idx != 1 || from.m_current_buffer_idx != 0;
	const int buffers = buffering ? MAX_DRAW_BUFFERS : 1;
	to.ForjaOneBuffer();
	for (int i = 0; i < buffers; i++) // room in all of them first: growing only keeps what is up to each one's tail
	{
		const u32 nv = std::max(from.m_vertex_buffers[i].tail, from.m_vertex_buffers[i].next);
		while (to.m_max_vertex_count < nv || to.m_max_vertex_count * 6 < from.m_index_buffers[i].tail)
			to.GrowVertexBuffer();
	}
	for (int i = 0; i < buffers; i++)
	{
		const GSVertexBuff& vf = from.m_vertex_buffers[i];
		GSVertexBuff& vt = to.m_vertex_buffers[i];
		const u32 nv = std::max(vf.tail, vf.next);
		const u32 ni = from.m_index_buffers[i].tail;
		std::memcpy(vt.buff, vf.buff, nv * sizeof(GSVertex));
		std::memcpy(to.m_index_buffers[i].buff, from.m_index_buffers[i].buff, ni * sizeof(u16));
		vt.head = vf.head;
		vt.tail = vf.tail;
		vt.next = vf.next;
		vt.xy_tail = vf.xy_tail;
		std::memcpy(vt.xy, vf.xy, sizeof(vt.xy));
		vt.xyhead = vf.xyhead;
		to.m_index_buffers[i].tail = ni;
		if (buffering)
		{
			std::memcpy(&to.m_env_buffers[i], &from.m_env_buffers[i], sizeof(to.m_env_buffers[i]));
			for (GSDrawingContext& ctx : to.m_env_buffers[i].m_env.CTXT) // (an empty one's registers are all 0: page 0)
				ctx.offset.fzb4 = to_front ? nullptr : to.m_mem.GetPixelOffset4(ctx.FRAME, ctx.ZBUF);
		}
	}
	to.m_used_buffers_idx = from.m_used_buffers_idx;
	to.m_current_buffer_idx = from.m_current_buffer_idx;
	to.m_vertex = &to.m_vertex_buffers[to.m_current_buffer_idx];
	to.m_index = &to.m_index_buffers[to.m_current_buffer_idx];

	to.m_env_buffers[0].m_dirty_regs = from.m_env_buffers[0].m_dirty_regs;
	to.m_env_buffers[0].draw_rect = from.m_env_buffers[0].draw_rect;
	to.temp_draw_rect = from.temp_draw_rect;
	to.m_dirty_gs_regs = from.m_dirty_gs_regs;
	to.m_backed_up_ctx = from.m_backed_up_ctx;
	to.m_texflush_flag = from.m_texflush_flag;
	to.m_scanmask_used = from.m_scanmask_used;
	to.m_isPackedUV_HackFlag = from.m_isPackedUV_HackFlag;
	to.m_recent_buffer_switch = from.m_recent_buffer_switch;
	to.m_state_flush_reason = GSFlushReason::UNKNOWN;

	to.m_forja_ab = from.m_forja_ab;
	to.m_forja_ab_tag = from.m_forja_ab_tag;
	to.m_forja_running[0].indices = to.m_forja_running[1].indices = 1u << 31; // 579: the draw that waits has none
	to.m_forja_ab.first = {}; // 588: nor this
	for (GSDrawingContext& ctx : to.m_forja_ab.env)
		ctx.offset.fzb4 = (to_front || !to.m_forja_ab.used) ? nullptr : to.m_mem.GetPixelOffset4(ctx.FRAME, ctx.ZBUF);

	if (to_front)
	{
		// The renderer keeps the bytes of an upload; the front only its counters.
		to.m_tr.x = from.m_tr.x;
		to.m_tr.y = from.m_tr.y;
		to.m_tr.w = from.m_tr.w;
		to.m_tr.h = from.m_tr.h;
		to.m_tr.start = from.m_tr.start;
		to.m_tr.end = from.m_tr.end;
		to.m_tr.total = from.m_tr.total;
		to.m_tr.rect = from.m_tr.rect;
		to.m_tr.m_blit = from.m_tr.m_blit;
		to.m_tr.m_pos = from.m_tr.m_pos;
		to.m_tr.m_reg = from.m_tr.m_reg;
		to.m_tr.write = from.m_tr.write;
		to.m_regs = from.m_regs;
		to.m_nativeres = from.m_nativeres;
		to.m_mipmap = from.m_mipmap;
		to.ForjaSyncHandlers();
	}

	to.m_draw_env = &to.m_env;
	to.PRIM = &to.m_env.PRIM;
	to.UpdateContext();
	to.UpdateVertexKick();
}

// The upload's counters, kept by both sides: the renderer's (true) or the front's would be wrong if they weren't the same.
bool GSState::ForjaSameTransfer(const GSState& renderer, const GSState& front)
{
	const auto& a = renderer.m_tr;
	const auto& b = front.m_tr;
	if (((a.start == b.start && a.end == b.end) || g_ee_reads.load(std::memory_order_relaxed)) && a.total == b.total && a.write == b.write &&
		a.m_blit.U64 == b.m_blit.U64)
		return true;
	Different(WhyUpload, "the upload's counters", static_cast<u32>(b.total), (static_cast<u64>(a.start) << 32) | static_cast<u32>(a.end),
		(static_cast<u64>(b.start) << 32) | static_cast<u32>(b.end));
	return false;
}

static bool SameClut(const GSClut::ForjaMeta& a, const GSClut::ForjaMeta& b, const char* what)
{
	if (a.dirty != b.dirty && (GSConfig.UserHacks_CPUCLUTRender > 0 || GSConfig.UserHacks_GPUTargetCLUTMode != GSGPUTargetCLUTMode::Disabled) &&
		((a.dirty ^ b.dirty) & ~3u) == 0 && a.dirty != 0 && b.dirty != 0)
	{
		s_soft++; // GSState::ForjaFrontDrew
		GSClut::ForjaMeta c = b;
		c.dirty = a.dirty;
		return SameBlock(WhyClut, what, &a, &c, sizeof(a));
	}
	return SameBlock(WhyClut, what, &a, &b, sizeof(a));
}

// Compare: the state both sides are left with after the same packets. m_prev_env is left out: it only counts with a draw pending (then it
// goes out in the draw's packet) and drawing changes the renderer's.
bool GSState::ForjaSameState(const GSState& a, const GSState& b)
{
	bool same = SameBlock(WhyState, "the registers left", &a.m_env, &b.m_env, ENV_GLOBALS);
	same &= SameBlock(WhyState, "context 1 left", &a.m_env.CTXT[0], &b.m_env.CTXT[0], CTX_REGS);
	same &= SameBlock(WhyState, "context 2 left", &a.m_env.CTXT[1], &b.m_env.CTXT[1], CTX_REGS);
	same &= SameBlock(WhyState, "the vertex being sent", &a.m_v, &b.m_v, sizeof(m_v));
	const u32 counts_a[8] = {a.m_vertex->head, a.m_vertex->tail, a.m_vertex->next, a.m_index->tail, a.m_scanmask_used,
		a.m_index->tail ? a.m_dirty_gs_regs : 0u, static_cast<u32>(a.m_backed_up_ctx), a.m_texflush_flag};
	const u32 counts_b[8] = {b.m_vertex->head, b.m_vertex->tail, b.m_vertex->next, b.m_index->tail, b.m_scanmask_used,
		b.m_index->tail ? b.m_dirty_gs_regs : 0u, static_cast<u32>(b.m_backed_up_ctx), b.m_texflush_flag};
	same &= SameBlock(WhyState, "the counters left", counts_a, counts_b, sizeof(counts_a));
	if (a.m_index->tail > 0 && b.m_index->tail > 0)
		same &= SameBlock(WhyState, "the pending draw's rectangle", &a.temp_draw_rect, &b.temp_draw_rect, sizeof(a.temp_draw_rect));
	if (a.m_used_buffers_idx > 1 || b.m_used_buffers_idx > 1) // 457 in the app: drawBuffering's waiting draws
	{
		const u32 used_a[2] = {static_cast<u32>(a.m_used_buffers_idx), static_cast<u32>(a.m_current_buffer_idx)};
		const u32 used_b[2] = {static_cast<u32>(b.m_used_buffers_idx), static_cast<u32>(b.m_current_buffer_idx)};
		same &= SameBlock(WhyState, "the draws waiting", used_a, used_b, sizeof(used_a));
		for (int i = 0; same && i < a.m_used_buffers_idx; i++)
		{
			const GSVertexBuff& va = a.m_vertex_buffers[i];
			const GSVertexBuff& vb = b.m_vertex_buffers[i];
			const u32 wait_a[4] = {va.head, va.tail, va.next, a.m_index_buffers[i].tail};
			const u32 wait_b[4] = {vb.head, vb.tail, vb.next, b.m_index_buffers[i].tail};
			same &= SameBlock(WhyState, "a waiting draw's counters", wait_a, wait_b, sizeof(wait_a));
			if (i == a.m_current_buffer_idx || a.m_index_buffers[i].tail == 0) // the current one's registers are m_prev_env
				continue;
			const GSDrawBufferEnv& ea = a.m_env_buffers[i];
			const GSDrawBufferEnv& eb = b.m_env_buffers[i];
			same &= SameBlock(WhyState, "a waiting draw's registers", &ea.m_env, &eb.m_env, ENV_DRAW_GLOBALS);
			same &= SameBlock(WhyState, "a waiting draw's context 1", &ea.m_env.CTXT[0], &eb.m_env.CTXT[0], CTX_REGS);
			same &= SameBlock(WhyState, "a waiting draw's context 2", &ea.m_env.CTXT[1], &eb.m_env.CTXT[1], CTX_REGS);
			same &= SameBlock(WhyState, "a waiting draw's rectangle", &ea.draw_rect, &eb.draw_rect, sizeof(ea.draw_rect));
		}
	}
	GSClut::ForjaMeta ma, mb;
	a.m_mem.m_clut.ForjaGetMeta(ma);
	b.m_mem.m_clut.ForjaGetMeta(mb);
	same &= SameClut(ma, mb, "the palette left");
	same &= ForjaSameTransfer(a, b);
	return same;
}

// Nothing in this renderer that the packets can't carry (GSState's part of Blocked), and its room for "A/B en un dibujo"'s palettes, which
// the front asks it to keep.
bool GSState::ForjaCanSplit()
{
	if (m_dump || (!GSConfig.UserHacks_DrawBuffering && (m_used_buffers_idx != 1 || m_current_buffer_idx != 0)))
		return false;
	if (!m_forja_ab_clut)
		m_forja_ab_clut = static_cast<GSClut::ForjaSaved*>(_aligned_malloc(sizeof(GSClut::ForjaSaved) * 3, 32));
	return m_forja_ab_clut != nullptr;
}

namespace ForjaGsDos
{
	// ---------------------------------------------------------------------------------------------------------------------------------
	//  Running the packets
	// ---------------------------------------------------------------------------------------------------------------------------------
	static void Deliver();
	static void Settle(bool vsync);
	static void Report();
	static const char* Blocked();

	// 588 in the app, "El grabador copia" (GS/ForjaGsCopias.h): what the back has run and what it lets go of, which is less while the recorder has
	// something of it to copy. It looks at how far the recorder is once every so many bytes (a line that comes from the other cores each time).
	struct Held
	{
		u64 vertices = 0; // how far it has run in the vertices' queue (s_cons.tail in the other one)
		u64 looked = 0;
		u64 copy = 0, copy_tail = 0, copy_vertices = 0; // once the recorder is past the first, the other two can go (0: none)
	};
	static Held s_held;
	static void LetGo(u64 tail, u64 vertices)
	{
		if (s_vertex_tail.at.load(std::memory_order_relaxed) != vertices)
			s_vertex_tail.at.store(vertices, std::memory_order_release);
		s_tail.at.store(tail, std::memory_order_release);
		if (s_threads && s_threads->front_short.on.load(std::memory_order_relaxed) != 0 &&
			s_head.at.load(std::memory_order_relaxed) - tail <= RING_BYTES / 4 * 3 && s_threads->front_short.on.exchange(0) != 0)
			s_threads->wake_front.Post();
	}
	// A packet has run.
	static void Ran()
	{
		if (!ForjaCopias::Waiting()) [[likely]]
			return LetGo(s_cons.tail, s_held.vertices);
		const u64 now = s_cons.tail + s_held.vertices;
		if (now - s_held.looked < 16384)
			return;
		s_held.looked = now;
		ForjaCopias::s_copied = ForjaCopias::s_look(false);
		if (!ForjaCopias::Waiting())
		{
			s_held.copy = 0;
			return LetGo(s_cons.tail, s_held.vertices);
		}
		if (s_held.copy != 0 && ForjaCopias::s_copied >= s_held.copy)
		{
			LetGo(s_held.copy_tail, s_held.copy_vertices);
			s_held.copy = 0;
		}
		if (s_held.copy == 0)
		{
			s_held.copy = ForjaCopias::s_last;
			s_held.copy_tail = s_cons.tail;
			s_held.copy_vertices = s_held.vertices;
		}
	}
	// Until all of it is copied and let go of. or_work: or until there is another packet to run (false).
	static bool AllCopied(bool or_work)
	{
		if (!ForjaCopias::Waiting()) [[likely]]
			return true;
		u32 spins = 0;
		for (bool wake = true; (ForjaCopias::s_copied = ForjaCopias::s_look(wake)) < ForjaCopias::s_last; wake = false)
		{
			if (or_work && s_head.at.load(std::memory_order_acquire) != s_cons.tail)
				return false;
			_mm_pause();
			if (++spins == 4096)
			{
				spins = 0;
				std::this_thread::yield();
			}
		}
		s_held.copy = 0;
		LetGo(s_cons.tail, s_held.vertices);
		return true;
	}
	// 592 in the app, "Paquetes a tiempo": what the packets behind this one say comes from the front's cache while this one runs, each line asked for
	// once. A joined draw's packet is of 1.7 KB and its indices, and only the first one was asked for (its second slot's state was not); the small
	// ones asked for the same sixteen lines again and again. Only what the front has finished: 573, further on it is writing, and asking for those
	// lines took them from it.
	static constexpr u32 FETCH_BYTES = 3072;
	static __fi void FetchAhead(u64 from, u64 head)
	{
		const u64 to = std::min(from + FETCH_BYTES, head) & ~static_cast<u64>(63);
		u64 i = std::max(s_cons.asked, from & ~static_cast<u64>(63));
		if (i >= to)
			return;
		for (; i < to; i += 64)
			_mm_prefetch(reinterpret_cast<const char*>(s_ring.at + (i & (RING_BYTES - 1))), _MM_HINT_T0);
		s_cons.asked = to;
	}

	static constexpr ForjaGsPhase::Step kStepOf[16] = {ForjaGsPhase::StepPacket, ForjaGsPhase::StepDraw, ForjaGsPhase::StepClut, ForjaGsPhase::StepPacket,
		ForjaGsPhase::StepPacket, ForjaGsPhase::StepPacket, ForjaGsPhase::StepMove}; // by Op
	static_assert(OpDraw == 1 && OpClut == 2 && OpMove == 6);

	// Everything published so far; false if there was nothing.
	static bool Consume()
	{
		u64 head = s_head.at.load(std::memory_order_acquire);
		if (s_cons.tail == head)
			return false;
		GSState* r = g_gs_renderer.get();
		bool called = false;
		const bool fetch = g_forja_gs_fetch.load(std::memory_order_relaxed) != 0;
		ForjaGsPhase::Scope phase(ForjaGsPhase::Transfer); // Draw sets its own
		while (s_cons.tail != head)
		{
			const u8* const at = s_ring.at + (s_cons.tail & (RING_BYTES - 1));
			const Header h = *reinterpret_cast<const Header*>(at);
			if (fetch)
				FetchAhead(s_cons.tail + h.size, head);
			else if (s_cons.tail + h.size != head) // the next packet's first lines come from the front's cache while this one runs
			{
				const u8* const next = s_ring.at + ((s_cons.tail + h.size) & (RING_BYTES - 1));
				// Only what the front has finished: 573, further on it is writing, and asking for those lines took them from it.
				const u32 ready = static_cast<u32>(std::min<u64>(1024, head - (s_cons.tail + h.size)));
				if (next + 1024 <= s_ring.at + RING_BYTES)
				{
					for (u32 i = 0; i < ready; i += 64)
						_mm_prefetch(reinterpret_cast<const char*>(next + i), _MM_HINT_T1);
				}
			}
			ForjaGsPhase::StepIs(kStepOf[h.op & 15]); // 716: a table, not an if, so that this function keeps its usage profile
			switch (h.op)
			{
				case OpWrap:
					break;
				case OpDraw:
					r->ForjaRunDraw(at);
					if (const u64 end = reinterpret_cast<const PkDraw*>(at)->v_end; end != 0) // 579
						s_held.vertices = end;
					break;
				case OpClut:
				{
					// 573: another load right behind that covers this one whole: nobody can read this one (more than half of Battlefield 2's).
					const u64 after = s_cons.tail + h.size;
					if (after != head && r->ForjaSkipClut(at, s_ring.at + (after & (RING_BYTES - 1))))
						break;
					r->ForjaRunClut(at);
					break;
				}
				case OpData:
				{
					const PkTransfer* const d = reinterpret_cast<const PkTransfer*>(at);
					if (!d->mem)
					{
						r->ForjaRunTransfer(at);
						break;
					}
					ForjaSubidas::s_late_now = ForjaSubidas::s_late_may.load(std::memory_order_relaxed); // 590
					ForjaSubidas::s_late_from = d->from;
					r->ForjaRunTransfer(at);
					ForjaSubidas::s_late_now = false;
					s_uploads_kept.at.store(ForjaSubidas::LateFrom(d->from + UploadRoom(d->len)), std::memory_order_release);
					break;
				}
				case OpTrxInit:
				case OpFlushWrite:
				case OpMove:
					r->ForjaRunTransfer(at);
					break;
				case OpCall:
				{
					const PkCall* const c = reinterpret_cast<const PkCall*>(at);
					ForjaGsPhase::Scope other(ForjaGsPhase::Other);
					AllCopied(false); // 588
					Deliver();
					if (c->vsync == 0)
						ForjaSubidas::NeedAll(); // 590: whatever it is (a state, a readback, another renderer)
					c->fn(c->arg);
					Settle(c->vsync != 0);
					if (c->vsync != 0)
						Report();
					r = g_gs_renderer.get(); // it may be another one now
					called = true;
					break;
				}
				case OpRefresh:
				{
					ForjaGsPhase::Scope other(ForjaGsPhase::Other);
					const PkRefresh* const p = reinterpret_cast<const PkRefresh*>(at);
					p->fn(p->regs);
					const int want = g_want.load(std::memory_order_relaxed);
					if ((want != Threads && want != Windows) || s_diff_off || Blocked()) // the next one stops this
						s_refresh_whole.store(true, std::memory_order_relaxed);
					Report();
					break;
				}
				default:
					pxFailRel("GS en dos hilos: unknown packet");
			}
			s_cons.tail += h.size;
			Ran();
			if (called) // the queue is empty and the front waits
			{
				called = false;
				AllCopied(false); // (nothing of what a call draws is lent: it only makes sure)
				s_threads->called.Post();
			}
			if (s_cons.tail == head)
				head = s_head.at.load(std::memory_order_acquire);
		}
		if (g_mode != Threads) // 588: the front is this same thread, and it looks for room when this comes back
			AllCopied(false);
		return true;
	}

	// ---------------------------------------------------------------------------------------------------------------------------------
	//  Mode 2: the front's thread, and the GS thread as the back
	// ---------------------------------------------------------------------------------------------------------------------------------
	static void FrontThread()
	{
		Threading::SetNameOfCurrentThread("GS delante");
		FPControlRegister::SetCurrent(FPControlRegister::GetDefault()); // the GS thread's (MTGS::ThreadEntryPoint)
		for (;;)
		{
			g_front_at.store(2, std::memory_order_relaxed);
			s_threads->start.Wait();
			g_front_at.store(0, std::memory_order_relaxed);
			s_threads->host.place_front();
			ForjaGsPhase::front.phase.store(ForjaGsPhase::FrontTags, std::memory_order_relaxed); // 716
			const bool closed = s_threads->host.read_ring();
			ForjaGsPhase::front.phase.store(ForjaGsPhase::FrontWork, std::memory_order_relaxed);
			s_threads->front_left.on.store(closed ? 2 : 1);
			WakeBack();
		}
	}

	static bool BackHasWork()
	{
		return s_head.at.load(std::memory_order_seq_cst) != s_cons.tail || s_threads->front_left.on.load(std::memory_order_seq_cst) != 0;
	}

	// Nothing to run: ~50 us looking (the front goes on in a moment, and waking a thread costs it a kernel call), then asleep.
	static void BackWait()
	{
		ForjaGsPhase::Scope phase(ForjaGsPhase::WaitWork);
		const unsigned long long start = __builtin_ia32_rdtsc();
		u32 looked = 0;
		bool work = false;
		while (looked < 50000 && !(work = BackHasWork()))
			looked += ShortSpin();
#if defined(PCSX2_PS4_VM_BOOT)
		PS4ThreadCPUMetrics::AddIdleNs(PS4ThreadCPUMetrics::Role::GS, looked); // looking isn't work: out of GS_pct
#endif
		if (!work)
		{
			s_threads->host.before_sleep();
			s_threads->back_asleep.on.store(1);
			// Woken by Publish or FrontThread, which take the mark down and post once. If this side takes it down there's no post to come.
			if (BackHasWork() || !s_threads->wake_back.TimedWait(100))
			{
				if (s_threads->back_asleep.on.exchange(0) == 0)
					s_threads->wake_back.Wait();
			}
		}
		*s_threads->host.idle_ticks += __builtin_ia32_rdtsc() - start;
	}

	void WaitedForVU1(u64 ns, bool front)
	{
		const u64 looked = std::min<u64>(ns, 20000); // RingLoop's limit; the rest it slept
		s_count.vu_waits++;
		s_count.vu_long += ns > 25000;
		g_vu_look_ns.store(g_vu_look_ns.load(std::memory_order_relaxed) + looked, std::memory_order_relaxed); // one thread reads the ring at a time
#if defined(PCSX2_PS4_VM_BOOT)
		if (front) // as BackWait: looking isn't work
			PS4ThreadCPUMetrics::AddIdleNs(PS4ThreadCPUMetrics::Role::GSFront, looked);
#endif
	}

	bool RunThreads(const Host& host)
	{
		s_threads->host = host;
		s_threads->front_left.on.store(0);
		s_threads->start.Post();
		for (;;)
		{
			if (Consume() || !AllCopied(true)) // (588: nobody sleeps nor leaves with something to let go of)
				continue;
			const int left = s_threads->front_left.on.load(std::memory_order_acquire);
			if (left == 0)
				BackWait();
			else if (s_head.at.load(std::memory_order_acquire) == s_cons.tail) // its last packets came before the mark
				return left == 2;
		}
	}

	unsigned long long QueueLeft()
	{
		return s_head.at.load(std::memory_order_relaxed) - s_tail.at.load(std::memory_order_relaxed);
	}

	bool WaitDrained(u32 timeout_ms)
	{
		const u64 target = s_head.at.load(std::memory_order_acquire);
		if (s_tail.at.load(std::memory_order_acquire) >= target) [[likely]] // always, except in mode 2
			return true;
		const Common::Timer::Value start = Common::Timer::GetCurrentValue();
		u32 looked = 0;
		// (Close sets both back to 0)
		while (s_tail.at.load(std::memory_order_acquire) < target && s_head.at.load(std::memory_order_acquire) >= target)
		{
			if (looked < 200000)
				looked += ShortSpin();
			else
				Threading::Sleep(1);
			if (timeout_ms != 0 && Common::Timer::ConvertValueToMilliseconds(Common::Timer::GetCurrentValue() - start) >= timeout_ms)
				return false;
		}
		return true;
	}

	static bool StartThread()
	{
		if (!s_threads)
		{
			void* const p = _aligned_malloc(sizeof(Threaded), alignof(Threaded));
			if (!p)
				return false;
			s_threads = new (p) Threaded();
		}
		if (s_threads->thread.Joinable())
			return true;
		if (s_no_thread)
			return false;
		s_threads->thread.SetStackSize(512 * 1024);
		s_no_thread = !s_threads->thread.Start(&FrontThread);
		return !s_no_thread;
	}

	// ---------------------------------------------------------------------------------------------------------------------------------
	//  Compare
	// ---------------------------------------------------------------------------------------------------------------------------------
	static bool SameDraw(const PkDraw* a, const PkDraw* b)
	{
		if (a->nv != b->nv || a->ni != b->ni || a->nsegs != b->nsegs)
		{
			Different(a->nsegs != b->nsegs ? WhyDraw : a->nv != b->nv ? WhyVertices : WhyIndices, "a draw's size", a->nsegs,
				(static_cast<u64>(a->nv) << 32) | a->ni, (static_cast<u64>(b->nv) << 32) | b->ni);
			return false;
		}
		bool same = SameBlock(WhyDraw, "a draw's counters", &a->head, &b->head, offsetof(PkDraw, nsegs) - offsetof(PkDraw, head));
		same &= SameClut(a->clut, b->clut, "a draw's palette");
		same &= SameBlock(WhyEnv, "a draw's next vertex", &a->v, &b->v, sizeof(a->v));
		same &= SameBlock(WhyEnv, "a draw's next registers", a->env, b->env, ENV_GLOBALS);
		same &= SameBlock(WhyEnv, "a draw's next context 1", a->env_ctx[0], b->env_ctx[0], CTX_REGS);
		same &= SameBlock(WhyEnv, "a draw's next context 2", a->env_ctx[1], b->env_ctx[1], CTX_REGS);
		same &= SameBlock(WhyDraw, "a draw's registers", a->prev, b->prev, ENV_DRAW_GLOBALS);
		same &= SameBlock(WhyDraw, "a draw's context", a->prev_ctx, b->prev_ctx, CTX_REGS);
		same &= SameBlock(WhyDraw, "a draw's scissor", a->prev_scissor, b->prev_scissor, sizeof(a->prev_scissor));
		const u8* pa = reinterpret_cast<const u8*>(a + 1);
		const u8* pb = reinterpret_cast<const u8*>(b + 1);
		if (a->nsegs)
		{
			const PkAb* const aa = reinterpret_cast<const PkAb*>(pa);
			const PkAb* const ab = reinterpret_cast<const PkAb*>(pb);
			if (aa->has_b != ab->has_b || aa->slot != ab->slot)
			{
				Different(WhyDraw, "an A/B draw's slots", 0, (static_cast<u64>(aa->has_b) << 32) | aa->slot,
					(static_cast<u64>(ab->has_b) << 32) | ab->slot);
				return false;
			}
			for (u32 s = 0; s < (aa->has_b ? 2u : 1u); s++)
			{
				same &= SameBlock(WhyDraw, "an A/B draw's texture", &aa->tex[s], &ab->tex[s], 8);
				same &= SameBlock(WhyDraw, "an A/B draw's primitive", &aa->prim[s], &ab->prim[s], 8);
				same &= SameBlock(WhyDraw, "an A/B draw's context", aa->env[s].regs, ab->env[s].regs, CTX_REGS);
				same &= SameBlock(WhyDraw, "an A/B draw's scissor", aa->env[s].scissor, ab->env[s].scissor, sizeof(aa->env[s].scissor));
			}
			const u32 segs = a->nsegs * sizeof(GSState::ForjaAbSeg);
			// (588: what the front knows of their meshes isn't noted on the other side)
			for (u32 k = 0; k < a->nsegs; k++)
			{
				const GSState::ForjaAbSeg& ka = reinterpret_cast<const GSState::ForjaAbSeg*>(aa + 1)[k];
				const GSState::ForjaAbSeg& kb = reinterpret_cast<const GSState::ForjaAbSeg*>(ab + 1)[k];
				const u64 wa = ka.start | (static_cast<u64>(ka.slot) << 32), wb = kb.start | (static_cast<u64>(kb.slot) << 32);
				same &= SameBlock(WhyDraw, "an A/B draw's pieces", &wa, &wb, sizeof(wa));
			}
			pa += sizeof(PkAb) + Align32(segs);
			pb += sizeof(PkAb) + Align32(segs);
		}
		same &= SameBlock(WhyVertices, "a draw's vertices", pa, pb, a->nv * sizeof(GSVertex));
		same &= SameBlock(WhyIndices, "a draw's indices", pa + a->nv * sizeof(GSVertex), pb + b->nv * sizeof(GSVertex), a->ni * sizeof(u16));
		return same;
	}

	static void CompareLists(GSState& renderer, GSState& front)
	{
		const List& la = s_list[0];
		const List& lb = s_list[1];
		u32 pa = 0, pb = 0;
		bool same = true;
		while (pa < la.size || pb < lb.size)
		{
			const Header* const a = pa < la.size ? reinterpret_cast<const Header*>(la.data + pa) : nullptr;
			const Header* const b = pb < lb.size ? reinterpret_cast<const Header*>(lb.data + pb) : nullptr;
			s_count.compared++;
			if (!a || !b || a->op != b->op)
			{
				Different(WhyOrder, "the packets' order", 0, a ? a->op : ~0ull, b ? b->op : ~0ull);
				same = false;
				break;
			}
			switch (a->op)
			{
				case OpDraw:
					same &= SameDraw(reinterpret_cast<const PkDraw*>(a), reinterpret_cast<const PkDraw*>(b));
					break;
				case OpClut:
				{
					const PkClut* const ca = reinterpret_cast<const PkClut*>(a);
					const PkClut* const cb = reinterpret_cast<const PkClut*>(b);
					same &= SameBlock(WhyClut, "a palette load", &ca->flags, &cb->flags, 24);
					same &= SameClut(ca->before, cb->before, "the palette before a load");
					break;
				}
				default:
					same &= SameBlock(WhyUpload, "a transfer", &reinterpret_cast<const PkTransfer*>(a)->len,
						&reinterpret_cast<const PkTransfer*>(b)->len, 48);
					break;
			}
			pa += a->size;
			pb += b->size;
		}
		same &= GSState::ForjaSameState(renderer, front);
		if (!same) // start again from the renderer's
			GSState::ForjaHandOver(front, renderer);
	}

	// ---------------------------------------------------------------------------------------------------------------------------------
	//  The mode
	// ---------------------------------------------------------------------------------------------------------------------------------
	// Why the packets can't be used now (null: they can). What a packet doesn't carry, or what reads the state from outside.
	static const char* Blocked()
	{
		GSRenderer* const r = g_gs_renderer.get();
		if (!r || !g_gs_device || !GSIsHardwareRenderer())
			return "no_hardware_renderer";
		// (457: drawBuffering is fine. The front keeps the draws that wait and leaves each one's packet as it goes out.)
		// (351: "unsynchronized" downloads are fine. The EE reads the renderer's memory by itself, without waiting for the GS's thread: with
		// two threads it is as late as with one, and the front has its own transfer counters. Shadow of the Colossus's profile has it.)
		// (457: palettes from a target too: only the renderer looks for them, as it draws. The front loads each palette's registers as always.)
		if (GSConfig.MoveHandlerFunctionId >= 0)
			return "move_handler";
		static const s16 s_irem = GSLookupGetSkipCountFunctionId("GSC_IRem"); // it writes SCANMSK in the state while drawing
		if (s_irem >= 0 && GSConfig.GetSkipCountFunctionId == s_irem)
			return "skip_handler";
		if (GSConfig.DumpGSData)
			return "dump";
		if (g_gs_device->Features().aa1)
			return "aa1";
		if (ForjaGsTime::st.on) // the "GS en la gráfica" meter expects one thread
			return "gs_meter";
		if (!r->ForjaCanSplit())
			return "renderer_state";
		return nullptr;
	}

	static bool Prepare(int want)
	{
		if (!s_ring.at)
			s_ring.at = static_cast<u8*>(_aligned_malloc(RING_BYTES, 64));
		if (!s_uploads.at && ForjaSubidas::g_lazy.load(std::memory_order_relaxed) != 0)
			s_uploads.at = static_cast<u8*>(_aligned_malloc(ForjaSubidas::kLateRing, 64)); // 590; without it they go with the packets
		if (!s_front)
			s_front = new GSDelante();
		return s_ring.at && s_front && (want != Threads || StartThread());
	}

	static void SetMode(int mode, const char* why)
	{
		if (mode == g_mode)
			return;
		if (g_key.load(std::memory_order_relaxed) != Windows || why)
			ProbeLog("GS dos hilos (335): mode %d -> %d%s%s\n", g_mode, mode, why ? ", off: " : "", why ? why : "");
		g_mode = mode;
	}

	// The end of a command, with the state whole in the renderer.
	static void Settle(bool vsync)
	{
		g_gs_renderer->m_forja_owed_clut.on = false; // 579: (only comparing: it has loaded them all)
		int want = g_want.load(std::memory_order_relaxed);
		const char* why = nullptr;
		// Also when it is to stop: until the refresh that stops it the packets go on, and this command may have changed the renderer.
		if (want != Off || g_mode != Off)
		{
			why = Blocked();
			if (!why && s_diff_off && want != Compare)
				why = "difference";
			if (!why && want == Windows)
				want = Threads;
#if !defined(PCSX2_PS4_VM_BOOT) || defined(PCSX2_GS_MTGS_PROBE)
			if (!why && want == Threads)
				why = "threads_not_built";
#endif
			if (!why && want != g_mode && vsync && !Prepare(want))
				why = "no_memory_or_thread";
		}
		s_why_off = why ? why : "-";
		if (why)
			SetMode(Off, why);
		else if (vsync && want != g_mode)
			SetMode(want, nullptr);
		// 590: not once the EE reads the GS's memory by itself (MTGS::InitAndReadFIFO, which waits for this the first time), nor in the lab's runs
		// that note who wrote it.
		const bool late = (g_mode == SameThread || g_mode == Threads) && ForjaSubidas::g_lazy.load(std::memory_order_relaxed) != 0 &&
			s_uploads.at && ForjaSubidas::On() && !g_ee_reads.load(std::memory_order_acquire) && !ForjaParejo::On();
		ForjaSubidas::s_late_may.store(late, std::memory_order_relaxed);
		if (!late)
			ForjaSubidas::NeedAll();
		s_fzb4 = {}; // its pointers are the renderer's, which the command may have changed
		if (g_mode != Off)
		{
			s_front->m_forja_quiet = g_mode == Compare;
			s_front->ForjaVerticesInPlace(false);
			s_front->m_forja_owed_clut.on = false;
			GSState::ForjaHandOver(*s_front, *g_gs_renderer);
			if (g_mode != Compare && g_forja_gs_in_place.load(std::memory_order_relaxed) != 0) // 579
				s_front->ForjaVerticesInPlace(true);
			if (g_mode != Compare)
				g_gs_renderer->ForjaOneBuffer(); // 457: what waits is the front's now
			s_front->PCRTCDisplays = g_gs_renderer->PCRTCDisplays; // 580
		}
		if (vsync)
			s_refresh_whole.store(why != nullptr, std::memory_order_relaxed); // 580
	}

	// The front's state back to the renderer, with nothing in the queue.
	static void Deliver()
	{
		GSState::ForjaSameTransfer(*g_gs_renderer, *s_front); // counts it, and Settle turns this off
		GSState::ForjaHandOver(*g_gs_renderer, *s_front);
	}

	static void Report()
	{
		static Common::Timer::Value s_last = 0;
		static FrontCounters s_seen;
		static u64 s_front_us = 0, s_look_ns = 0;
		const Common::Timer::Value now = Common::Timer::GetCurrentValue();
		if (s_last != 0 && Common::Timer::ConvertValueToSeconds(now - s_last) < 5.0)
			return;
		const double seconds = s_last ? Common::Timer::ConvertValueToSeconds(now - s_last) : 0.0;
		s_last = now;
		const FrontCounters c = s_count, s = s_seen;
		s_seen = c;
		if (g_trace.load(std::memory_order_relaxed) > 0 || ForjaClearOnce::g_mode.load(std::memory_order_relaxed) > 0)
			ProbeLog("GS clears once (378): mode=%d pages written=%llu skipped=%llu checked=%llu wrong=%llu resets=%llu | trace in the front: mode=%d "
					 "taken=%llu checked=%llu wrong=%llu\n", ForjaClearOnce::g_mode.load(std::memory_order_relaxed),
				static_cast<unsigned long long>(ForjaClearOnce::s_written), static_cast<unsigned long long>(ForjaClearOnce::s_skipped),
				static_cast<unsigned long long>(ForjaClearOnce::s_checked), static_cast<unsigned long long>(ForjaClearOnce::s_wrong),
				static_cast<unsigned long long>(ForjaClearOnce::s_resets), g_trace.load(std::memory_order_relaxed), g_back.trace_taken,
				g_back.trace_checked, g_back.trace_wrong);
		{
			const ForjaSubidas::Counters& k = ForjaSubidas::s_count; // 579
			if (k.uploads != 0)
				ProbeLog("GS uploads by content (579): on=%d uploads=%llu blocks=%llu sources: same=%llu back=%llu made=%llu hashes=%llu checked=%llu wrong=%llu "
						 "| for later (590): on=%d uploads=%llu blocks=%llu written=%llu\n",
					ForjaSubidas::g_on.load(std::memory_order_relaxed), static_cast<unsigned long long>(k.uploads), static_cast<unsigned long long>(k.blocks),
					static_cast<unsigned long long>(k.same), static_cast<unsigned long long>(k.revived), static_cast<unsigned long long>(k.made),
					static_cast<unsigned long long>(k.hashes), static_cast<unsigned long long>(k.checked), static_cast<unsigned long long>(k.wrong),
					ForjaSubidas::s_late_may.load(std::memory_order_relaxed) ? 1 : 0, static_cast<unsigned long long>(k.late), static_cast<unsigned long long>(k.late_blocks),
					static_cast<unsigned long long>(k.late_written));
		}
		s_count.queue_max = 0;
#if defined(PCSX2_PS4_VM_BOOT)
		const u64 front_us = PS4ThreadCPUMetrics::Read(PS4ThreadCPUMetrics::Role::GSFront);
#else
		const u64 front_us = 0;
#endif
		const double front_s = static_cast<double>(front_us - s_front_us) / 1000000.0;
		s_front_us = front_us;
		const u64 look_ns = g_vu_look_ns.load(std::memory_order_relaxed);
		const double look_ms = static_cast<double>(look_ns - s_look_ns) / 1000000.0;
		s_look_ns = look_ns;
		if (seconds <= 0.0)
			return;
		ProbeLog("GS dos hilos (335): key=%d mode=%d off=%s front_pct=%.1f draws_s=%.0f palettes_s=%.0f transfers_s=%.0f kb_s=%.0f commands_s=%.1f "
				 "commands_ms_s=%.1f room_waits_s=%.1f room_ms_s=%.1f queue_max_kb=%llu "
				 "compared=%llu diff=%llu diff_why=[next=%llu,draw=%llu,vertices=%llu,indices=%llu,palette=%llu,upload=%llu,order=%llu,state=%llu] "
				 "soft=%llu vu_waits_s=%.0f vu_over_25us_s=%.0f vu_look_ms_s=%.1f ee_apart=%u palettes_once_s=%.0f naps_s=%.0f tells_s=%.0f whole_s=%.0f\n",
			g_key.load(std::memory_order_relaxed), g_mode, s_why_off, front_s * 100.0 / seconds, (c.draws - s.draws) / seconds,
			(c.cluts - s.cluts) / seconds, (c.transfers - s.transfers) / seconds, (c.bytes - s.bytes) / 1024.0 / seconds,
			(c.commands - s.commands) / seconds, Common::Timer::ConvertValueToMilliseconds(c.command_ticks - s.command_ticks) / seconds,
			(c.room_waits - s.room_waits) / seconds, Common::Timer::ConvertValueToMilliseconds(c.room_ticks - s.room_ticks) / seconds,
			static_cast<unsigned long long>(c.queue_max >> 10),
			static_cast<unsigned long long>(c.compared), static_cast<unsigned long long>(s_diffs),
			static_cast<unsigned long long>(s_diff[WhyEnv]), static_cast<unsigned long long>(s_diff[WhyDraw]),
			static_cast<unsigned long long>(s_diff[WhyVertices]), static_cast<unsigned long long>(s_diff[WhyIndices]),
			static_cast<unsigned long long>(s_diff[WhyClut]), static_cast<unsigned long long>(s_diff[WhyUpload]),
			static_cast<unsigned long long>(s_diff[WhyOrder]), static_cast<unsigned long long>(s_diff[WhyState]),
			static_cast<unsigned long long>(s_soft), (c.vu_waits - s.vu_waits) / seconds, (c.vu_long - s.vu_long) / seconds, look_ms / seconds,
			g_forja_reads_apart.load(std::memory_order_relaxed), (c.palettes_once - s.palettes_once) / seconds, (c.naps - s.naps) / seconds, (c.tells - s.tells) / seconds,
			(c.whole - s.whole) / seconds);
	}

	void AfterVSync()
	{
		if (g_want.load(std::memory_order_relaxed) != Off)
			Settle(true);
		Report();
	}

	static void Run(GSState& state, int path, const u8* mem, u32 qwc)
	{
		switch (path)
		{
			case 0: state.Transfer<0>(mem, qwc); break;
			case 1: state.Transfer<1>(mem, qwc); break;
			case 2: state.Transfer<2>(mem, qwc); break;
			default: state.Transfer<3>(mem, qwc); break;
		}
	}

	void Transfer(int path, const u8* mem, u32 qwc)
	{
		if (g_mode == Compare)
		{
			GSRenderer& r = *g_gs_renderer;
			ForjaGsPhase::Scope phase(ForjaGsPhase::Transfer);
			s_list[0].size = s_list[1].size = 0;
			s_skip_in = s_skip_out = 0;
			s_target = &s_list[0];
			r.m_forja_role = GSState::ForjaNotes;
			Run(r, path, mem, qwc);
			r.m_forja_role = GSState::ForjaNone;
			s_target = &s_list[1];
			Run(*s_front, path, mem, qwc);
			s_target = nullptr;
			CompareLists(r, *s_front);
			return;
		}
		if (g_mode == Threads) [[likely]]
		{
			const bool many = g_forja_gs_tell.load(std::memory_order_relaxed) != 0; // 593
			s_prod.quiet = many ? TELL_BYTES : 1024;
			Run(*s_front, path, mem, qwc);
			s_prod.quiet = 0;
			if (s_prod.head - s_prod.told >= (many ? TELL_BYTES : 1))
				Tell();
			return;
		}
		{
			ForjaGsPhase::Scope phase(ForjaGsPhase::Transfer);
			Run(*s_front, path, mem, qwc);
		}
		Consume();
	}

	void TellAll()
	{
		if (g_mode == Threads && s_prod.told != s_prod.head)
			Tell();
	}

	bool RefreshApart(const void* regs, void (*fn)(const u8* regs))
	{
		if (g_mode != Threads || g_refresh_apart.load(std::memory_order_relaxed) == 0 || s_refresh_whole.load(std::memory_order_relaxed))
			return false;
		const int want = g_want.load(std::memory_order_relaxed);
		GSState& front = *s_front;
		if ((want != Threads && want != Windows) || front.m_scanmask_used != 0) // (composing the picture counts that one down)
			return false;
#if defined(PCSX2_PS4_VM_BOOT)
		PS4ThreadCPUMetrics::Sample(PS4ThreadCPUMetrics::Role::GSFront);
#endif
		const Common::Timer::Value start = Common::Timer::GetCurrentValue();
		s_count.commands++;
		s_count.queue_max = std::max<u64>(s_count.queue_max, s_prod.head - s_tail.at.load(std::memory_order_relaxed));
		front.ForjaSendOwedClut();
		// GSvsync's beginning, with the registers of this refresh: the renderer still draws what came before with the old ones.
		std::memcpy(s_front_regs, regs, 15 * 16);
		const GSPrivRegSet* const theirs = front.m_regs;
		front.m_regs = reinterpret_cast<GSPrivRegSet*>(s_front_regs);
		GSForjaDisplays(front);
		front.Flush(GSState::VSYNC);
		front.m_regs = const_cast<GSPrivRegSet*>(theirs);
		front.ForjaSendOwedClut();
		PkRefresh* const p = reinterpret_cast<PkRefresh*>(Reserve(sizeof(PkRefresh)));
		p->h = {OpRefresh, sizeof(PkRefresh)};
		p->fn = fn;
		std::memcpy(p->regs, regs, REFRESH_REGS);
		Commit(sizeof(PkRefresh));
		if (s_prod.told != s_prod.head)
			Tell();
		s_count.command_ticks += Common::Timer::GetCurrentValue() - start;
		return true;
	}

	void RunCommand(void (*fn)(void*), void* arg, bool vsync)
	{
		s_count.commands++;
		if (g_mode != Compare)
			s_front->ForjaSendOwedClut(); // 579
		if (g_mode == Threads)
		{
#if defined(PCSX2_PS4_VM_BOOT)
			PS4ThreadCPUMetrics::Sample(PS4ThreadCPUMetrics::Role::GSFront);
#endif
			const Common::Timer::Value start = Common::Timer::GetCurrentValue();
			s_count.queue_max = std::max<u64>(s_count.queue_max, s_prod.head - s_tail.at.load(std::memory_order_relaxed));
			PkCall* const c = reinterpret_cast<PkCall*>(Reserve(sizeof(PkCall)));
			c->h = {OpCall, sizeof(PkCall)};
			c->vsync = vsync;
			c->pad = 0;
			c->fn = fn;
			c->arg = arg;
			Commit(sizeof(PkCall));
			if (s_prod.told != s_prod.head)
				Tell();
			g_front_at.store(1, std::memory_order_relaxed);
			s_threads->called.Wait(); // from here g_mode may be another one
			g_front_at.store(0, std::memory_order_relaxed);
			s_count.command_ticks += Common::Timer::GetCurrentValue() - start;
			return;
		}
		if (g_mode == Compare)
		{
			fn(arg);
			Settle(vsync);
		}
		else
		{
			Consume();
			Deliver();
			if (!vsync)
				ForjaSubidas::NeedAll(); // 590
			fn(arg);
			Settle(vsync);
		}
		if (vsync)
			Report();
	}

	void Close()
	{
		if (g_mode == SameThread || g_mode == Threads)
		{
			s_front->ForjaSendOwedClut(); // 579
			Consume();
			AllCopied(false); // 588
			Deliver();
		}
		ForjaSubidas::NeedAll(); // 590
		ForjaSubidas::s_late_may.store(false, std::memory_order_relaxed);
		g_mode = Off;
		s_diff_off = false;
		s_why_off = "-";
		g_ee_reads.store(false, std::memory_order_relaxed);
		if (s_front)
			s_front->ForjaVerticesInPlace(false); // 579
		delete s_front;
		s_front = nullptr;
		_aligned_free(s_in_place.at);
		_aligned_free(s_in_place.indices);
		s_in_place = {};
		s_vertex_tail.at.store(0, std::memory_order_release);
		_aligned_free(s_ring.at);
		s_ring.at = nullptr;
		if (s_uploads.at)
			_aligned_free(s_uploads.at);
		s_uploads = {};
		s_uploads_kept.at.store(0, std::memory_order_release);
		s_prod = {};
		s_lead_draws = 0;
		s_cons = {};
		s_held = {};
		s_head.at.store(0, std::memory_order_release);
		s_tail.at.store(0, std::memory_order_release);
		s_list[0].Free();
		s_list[1].Free();
		s_fzb4 = {};
	}
} // namespace ForjaGsDos

#endif
