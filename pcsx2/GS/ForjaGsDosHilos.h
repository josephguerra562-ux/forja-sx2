// SPDX-License-Identifier: GPL-3.0+
// Forja SX2 (335 in the app): "GS en dos hilos" ([Forja] GsDosHilos). In Shadow of the Colossus the GS thread is full (96 %) and a third of
// it (32 %) is reading the GIF packets: registers, vertices, where a draw ends. That part only needs the state the packets leave, not the GS
// memory nor the GPU, so it can run ahead on a core with room:
//   - the FRONT ("DELANTE", GSDelante in ForjaGsDosHilos.cpp: a GSState with no GS memory and no GPU) reads the packets and leaves, in order,
//     its own packets in a queue: a draw with everything the renderer reads (registers, vertices, indices), a palette load, a piece of an
//     upload, a move;
//   - the BACK ("ATRÁS": the GS thread of always, with g_gs_renderer and Vulkan) runs them.
// Anything else the EE asks of the GS (a refresh, a save state, a reset, a read of the GS memory, a call) is a barrier: the queue empties, the
// state goes whole to the renderer, the command runs in the GS thread as always, and the state comes back.
// Modes: 0 off; 1 compare (the renderer reads and draws as always while the front reads the same packets after it, and both lists of packets
// must be the same); 4 the renderer draws from the packets, in the same thread; 2 two threads; 3 A/B by windows (HostVM.cpp, 0 and 2 in turns).
#pragma once

#include "ForjaGsDosCuentas.h"

#include "common/Pcsx2Defs.h"

#include <atomic>
#include <type_traits>

namespace ForjaGsDos
{
	enum : int
	{
		Off = 0,
		Compare = 1,
		Threads = 2,
		Windows = 3,
		SameThread = 4,
		WhenFull = 5 // 460 in the app, only the key's: one thread, and two for good once the GS thread is what holds the game back (HostVM.cpp)
	};

	extern std::atomic<int> g_key; // the profile's value (ps4/vm/main.cpp)
	extern std::atomic<int> g_want; // what should run now: g_key, or the A/B window's side (0 or 2)
	extern std::atomic<int> g_core; // the front's core ([Forja] GsDosHilosNucleo, 0 to 5; 4 if it isn't given; nucleos.txt GSDELANTE=n goes first)

	// The EE thread read the GS's memory by itself ("unsynchronized" downloads, GSState::ReadLocalMemoryUnsync), which moves the renderer's
	// upload counters: from then on, until the game closes, the front's aren't compared with them.
	extern std::atomic<bool> g_ee_reads;

	// With the key on: how long the thread reading the ring looked for the VU1's next packet before it came or the thread slept (MTGS::RingLoop:
	// 20 us at most each time). With one thread that time is inside GS_pct (22 to 24 points in Shadow of the Colossus, 2026-12-22); with two it is
	// the front's, and taken out of front_pct. So GS_pct with one thread and with two only compare without it.
	extern std::atomic<u64> g_vu_look_ns;
	void WaitedForVU1(u64 ns, bool front); // one wait, whole (looking and asleep), from the thread that waited

	// The mode in force. Written only by the thread running the GS (in mode 2 the back, while the front waits for it).
	extern int g_mode;
	extern std::atomic<int> g_front_at; // 356, for the hang log: 1 the front waits for a command, 2 it waits to start

	// 378 in the app (test version), "Traza delante" ([Forja] GSTrazaDelante): the front, with time to spare, also works out each plain
	// draw's vertex trace (GSVertexTrace::Update, ~5 % of the back's time in Shadow of the Colossus) and sends it in the packet. 0 off,
	// 1 the back works it out too and compares (its own is used), 2 on (the first 4,096 and then 1 in 256 compared; a difference: 1).
	extern std::atomic<int> g_trace;
	unsigned long long QueueLeft(); // 356: bytes of packets not run yet

	// GIF packets, with g_mode != 0, from the thread reading the MTGS ring (path 0 to 3, as GSState::Transfer).
	void Transfer(int path, const u8* mem, u32 qwc);
	void TellAll(); // 593: the front, before it waits for anything outside or leaves the ring: what the back hasn't been told of yet

	// Any other command: fn(arg) with the renderer's state whole, in the GS thread. The mode only changes here.
	void RunCommand(void (*fn)(void*), void* arg, bool vsync);
	// Mode 0's part of a refresh: whether to start.
	void AfterVSync();
	// 580 in the app, "Refresco aparte" (/data/ForjaSX2/vm-gs-refresco-no): a refresh used to be one of those commands. The front stood there
	// until the back had run all that was left in the queue (up to 4 MB, a third of a frame of Battlefield 2) and had shown the picture: 100 to
	// 160 ms of every second. Here the front closes the frame by itself, as the refresh would, leaves it in the queue with the registers it
	// needs, and goes on with the next one. fn (GS thread) gets those: the first 15 quadwords of the privileged registers, then CSR, IMR,
	// SIGLBLID and whether they were written. False: it has to be a command (the mode changes, or the renderer has something to say).
	extern std::atomic<int> g_refresh_apart;
	bool RefreshApart(const void* regs, void (*fn)(const u8* regs));

	template <typename F>
	__fi void Command(F&& f, bool vsync = false)
	{
		if (g_mode == Off) [[likely]]
		{
			f();
			if (vsync && (g_want.load(std::memory_order_relaxed) | g_key.load(std::memory_order_relaxed)) != 0) [[unlikely]]
				AfterVSync();
			return;
		}
		RunCommand([](void* p) { (*static_cast<std::remove_reference_t<F>*>(p))(); }, &f, vsync);
	}

	// The GS closes: what is left in the queue runs and the front goes away (GS thread, with the ring's reading back in it).
	void Close();

	// Mode 2. What pcsx2/MTGS.cpp gives: the MTGS ring's reading (in the front's thread, until the mode changes or the GS closes; true:
	// closes), its core (in the front's thread, before each turn of reading), and the GS thread's chores before it sleeps.
	struct Host
	{
		bool (*read_ring)();
		void (*place_front)();
		void (*before_sleep)();
		unsigned long long* idle_ticks; // the GS thread's time without work
	};
	// GS thread, with g_mode == Threads: the front reads the ring while this thread runs its packets. Returns what read_ring did.
	bool RunThreads(const Host& host);
	// Any other thread, once the ring is empty (WaitGS): until the packets it left have run. False if timeout_ms (0: none) ends first.
	bool WaitDrained(u32 timeout_ms = 0);
} // namespace ForjaGsDos
