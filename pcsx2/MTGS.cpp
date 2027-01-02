// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#include "GS.h"
#include "OrbisEEDiag.h" // vk-285-100
#include "Gif_Unit.h"
#include "MTGS.h"
#include "ps4/core/WorkerProfilePS4.h"
#include "MTVU.h"
#include "ForjaSinEE.h" // 344 in the app
#include "ForjaLecturas.h" // 415 in the app
#include "Host.h"
#include "IconsFontAwesome.h"
#include "VMManager.h"
#include "OrbisEEProf.h"
#include "ForjaGsPhase.h" // compilation 110
#include "GS/ForjaGsDosHilos.h" // 335 in the app

#include "common/FPControl.h"
#include "common/ScopedGuard.h"
#include "common/StringUtil.h"
#include "common/Timer.h"
#include "common/WrappedMemCopy.h"

#include <immintrin.h> // vk-285-124: _mm_pause (Gif_MTGS_WaitRead)
#include <list>
#include <mutex>
#include <thread>
#include <type_traits>
#if defined(PCSX2_GS_MTGS_PROBE)
#include "GS/GS.h"
#include <cstdlib>
#endif
#if defined(PCSX2_PS4_VM_BOOT)
#include "ps4/core/ThreadAffinityPS4.h"
// (AI-assisted) GSDeviceVK.cpp: flips a completed deferred VideoOut frame without waiting (280: with the VM paused, waiting for it).
extern void PS4GSPollDeferredFlip(bool paused);
#endif
#if defined(PCSX2_PS4_VM_BOOT) && !defined(PCSX2_GS_MTGS_PROBE)
#define FORJA_GS_TWO_THREADS 1 // 335 in the app, "GS en dos hilos": its mode 2 (GS/ForjaGsDosHilos.h)
#endif
#if defined(PCSX2_PS4)
// ps4/vm/PlatformVM.cpp: a "STAGE:" line with the PS4's free flexible memory.
extern "C" void orbis_stage(const char* stage) __attribute__((weak));
#endif

// Uncomment this to enable profiling of the GS RingBufferCopy function.
//#define PCSX2_GSRING_SAMPLING_STATS

#if 0 //PCSX2_DEBUG
#define MTGS_LOG Console.WriteLn
#else
#define MTGS_LOG(...) \
	do                \
	{                 \
	} while (0)
#endif

namespace MTGS
{
	struct BufferedData
	{
		u128 m_Ring[RingBufferSize];
		u8 Regs[Ps2MemSize::GSregs];

		u128& operator[](uint idx)
		{
			pxAssert(idx < RingBufferSize);
			return m_Ring[idx];
		}
	};

	static void ThreadEntryPoint();
	static void MainLoop();
	// 335 in the app: MainLoop's loop. As always it runs in the GS thread (kFront false) until the GS closes. With "GS en dos hilos" in mode
	// 2 it runs in the front's thread (true) while the GS thread runs its packets, and either ends when the mode asks for the other one.
	enum class RingEnd
	{
		Closed,
		OtherThread
	};
	template <bool kFront>
	static RingEnd RingLoop(bool resume);
	static s32 s_ring_credits = 0; // RingLoop's orbis_xgkick_credits, between one thread and the other

#if defined(PCSX2_PS4) && !defined(PCSX2_GS_MTGS_PROBE)
	// 335 in the app, "GS en dos hilos" (GS/ForjaGsDosHilos.h): off, both are what they were. The ring's GIF packets (path as
	// GSState::Transfer's), and anything else, which needs the renderer's state whole.
	static __fi void RingGif(int path, u8* mem, u32 qwc)
	{
		if (ForjaGsDos::g_mode != ForjaGsDos::Off) [[unlikely]]
			ForjaGsDos::Transfer(path, mem, qwc);
		else if (path == 3)
			GSgifTransfer(mem, qwc);
		else if (path == 2)
			GSgifTransfer3(mem, qwc);
		else
			GSgifTransfer2(mem, qwc);
	}
	template <typename F>
	static __fi void RingCommand(F&& f, bool vsync = false)
	{
		ForjaGsDos::Command(std::forward<F>(f), vsync);
	}
	static void ForjaRefresh(const u8* regs); // 580 in the app, "Refresco aparte": Command::VSync's, in the GS thread
#else
	static __fi void RingGif(int path, u8* mem, u32 qwc)
	{
		GSgifTransfer(mem, qwc);
	}
	template <typename F>
	static __fi void RingCommand(F&& f, bool vsync = false)
	{
		f();
	}
#endif

	static void GenericStall(uint size);

	static void PrepDataPacket(Command cmd, u32 size);
	static void PrepDataPacket(GIF_PATH pathidx, u32 size);
	static void SendDataPacket();

	static void SendSimplePacket(Command type, int data0, int data1, int data2);
	static void SendSimpleGSPacket(Command type, u32 offset, u32 size, GIF_PATH path);
	static void SendPointerPacket(Command type, u32 data0, void* data1);
	static void _FinishSimplePacket();
	static u8* GetDataPacketPtr();

	static void SetEvent();

	alignas(__cachelinesize) BufferedData RingBuffer;

	// note: when m_ReadPos == m_WritePos, the fifo is empty
	// Threading info: m_ReadPos is updated by the MTGS thread. m_WritePos is updated by the EE thread
	alignas(__cachelinesize) static std::atomic<unsigned int> s_ReadPos; // cur pos gs is reading from
	alignas(__cachelinesize) static std::atomic<unsigned int> s_WritePos; // cur pos ee thread is writing to

	// PS5 port (vk-285-90): the EE thread's own MTGS state on a cache line nothing else writes. In vk-285-89
	// GenericStall's cached read position (vk-285-84) sat on s_ReadPos's line, which this thread writes per
	// packet, so the cache missed about as often as the load it replaced; s_packet_size sat there too, and
	// s_CopyDataTally on the line of the flags the GS thread polls. An external, 64-byte object keeps its
	// layout (the compiler split and repacked the internal padded ones). The old names are references.
	struct alignas(__cachelinesize) OrbisMtgsEE
	{
		u32 packet_startpos, packet_size, packet_writepos;
		int copy_data_tally;
		uint cached_readpos;
	};
	OrbisMtgsEE g_orbis_mtgs_ee;
	static_assert(sizeof(OrbisMtgsEE) == __cachelinesize);

	// These vars maintain instance data for sending Data Packets.
	// Only one data packet can be constructed and uploaded at a time.
	static u32& s_packet_startpos = g_orbis_mtgs_ee.packet_startpos; // size of the packet (data only, ie. not including the 16 byte command!)
	static u32& s_packet_size = g_orbis_mtgs_ee.packet_size; // size of the packet (data only, ie. not including the 16 byte command!)
	static u32& s_packet_writepos = g_orbis_mtgs_ee.packet_writepos; // index of the data location in the ringbuffer.

	// PS5 port (vk-285-90): on a line of their own. The GS thread loads s_SignalRingEnable after every packet,
	// and it sat on s_WritePos's line, which the EE thread writes per packet.
	alignas(__cachelinesize) static std::atomic<bool> s_SignalRingEnable;
	static std::atomic<int> s_SignalRingPosition;

	static std::atomic<int> s_QueuedFrameCount;
	static std::atomic<bool> s_VsyncSignalListener;

	static std::mutex s_mtx_RingBufferBusy2; // Gets released on semaXGkick waiting...
	static Threading::WorkSema s_sem_event;
	static Threading::UserspaceSemaphore s_sem_OnRingReset;
	static Threading::UserspaceSemaphore s_sem_Vsync;

	// Used to delay the sending of events.  Performance is better if the ringbuffer
	// has more than one command in it when the thread is kicked.
	static int& s_CopyDataTally = g_orbis_mtgs_ee.copy_data_tally; // vk-285-90 (see OrbisMtgsEE)

#ifdef RINGBUF_DEBUG_STACK
	static std::mutex s_lock_Stack;
	static std::list<uint> ringposStack;
#endif

	static Threading::Thread s_thread;
	static std::atomic_bool s_open_flag{false};
	static std::atomic_bool s_shutdown_flag{false};
	static std::atomic_bool s_run_idle_flag{false};
	static Threading::UserspaceSemaphore s_open_or_close_done;
#if defined(PCSX2_GS_MTGS_PROBE)
	static std::function<bool(u8*)> s_probe_open;
	static AsyncCallType s_probe_close;
	static u32 s_probe_async_calls = 0, s_probe_vsyncs = 0, s_probe_wrapped_vsyncs = 0;
	static u32 s_probe_gif_packets = 0, s_probe_gif_qwc = 0, s_probe_wrapped_gif_packets = 0;
	static u32 s_probe_gs_packets = 0, s_probe_gs_bytes = 0, s_probe_gs_blank_packets = 0;
	static u32 s_probe_gs_retired_bytes = 0, s_probe_wrapped_gs_commands = 0;
	static u32 s_probe_gs_path_order = 0, s_probe_gs_path_packets[3]{};
	static u32 ProbeWordChecksum(const u32* words, u32 count, u32 hash = 2166136261u)
	{
		for (u32 i = 0; i < count; i++)
			hash = (hash ^ words[i]) * 16777619u;
		return hash;
	}
	static u32 ProbeTailChecksum(const u32* words) { return ProbeWordChecksum(words, 8); }
#endif
} // namespace MTGS

// =====================================================================================================
//  MTGS Threaded Class Implementation
// =====================================================================================================

const Threading::ThreadHandle& MTGS::GetThreadHandle()
{
	return s_thread;
}

bool MTGS::IsOpen()
{
	return s_open_flag.load(std::memory_order_acquire);
}

void MTGS::StartThread()
{
	if (s_thread.Joinable())
		return;

	pxAssertRel(!s_open_flag.load(), "GS thread should not be opened when starting");
	// Forja SX2: 8 MiB (was 16), Linux's default; upstream PCSX2 gives this thread the system's default (1 MiB on
	// Windows). The PS4 takes the whole stack out of its regular flexible memory when the thread starts.
	s_thread.SetStackSize(8 * 1024 * 1024);
	s_sem_event.Reset();
	s_shutdown_flag.store(false, std::memory_order_release);
#if defined(PCSX2_GS_MTGS_PROBE)
	if (!s_thread.Start(&MTGS::ThreadEntryPoint))
		Host::ReportErrorAsync("MTGS probe", "Failed to create the GS thread.");
#else
	s_thread.Start(&MTGS::ThreadEntryPoint);
#endif
#if defined(PCSX2_PS4)
	if (orbis_stage)
		orbis_stage("GS thread started (8 MiB stack)");
#endif
}

void MTGS::ShutdownThread()
{
	if (!s_thread.Joinable())
		return;

	// just go straight to shutdown, don't wait-for-open again
	s_shutdown_flag.store(true, std::memory_order_release);
	if (IsOpen())
		WaitForClose();

	// make sure the thread actually exits
	s_sem_event.NotifyOfWork();
	s_thread.Join();
}

void MTGS::ThreadEntryPoint()
{
	Threading::SetNameOfCurrentThread("GS");
#if defined(PCSX2_PS4_VM_BOOT)
	PS4ThreadAffinity::PinCurrentThread("GS", 4);
#endif
	printf("[mtgs] thread tid=%llu\n", (unsigned long long)pthread_self());
	fflush(stdout);

	// GS can hit SMC write traps when executing InitAndReadFIFO
	// As racey as it sounds, it should be safe, since InitAndReadFIFO is requested and immediately waited for,
	// so the EE thread shouldn't be touching any of its codegen structures while it happens.
#if !defined(PCSX2_GS_MTGS_PROBE)
	PageFaultHandler::InstallSecondaryThread();
#endif

	// Explicitly set rounding mode to default (nearest, FTZ off).
	// Otherwise it appears to get inherited from the EE thread on Linux.
	FPControlRegister::SetCurrent(FPControlRegister::GetDefault());

	for (;;)
	{
		// wait until we're actually asked to initialize (and config has been loaded, etc)
		while (!s_open_flag.load(std::memory_order_acquire))
		{
			if (s_shutdown_flag.load(std::memory_order_acquire))
			{
				s_sem_event.Kill();
				return;
			}

			s_sem_event.WaitForWork();
		}

		// try initializing.. this could fail
#if defined(PCSX2_GS_MTGS_PROBE)
		const bool opened = s_probe_open && s_probe_open(RingBuffer.Regs);
		if (!opened && s_probe_close)
			s_probe_close();
#else
		Console.WriteLn("[dbg] mtgs: GSopen begin renderer=%d", (int)EmuConfig.GS.Renderer);
		std::memcpy(RingBuffer.Regs, PS2MEM_GS, sizeof(PS2MEM_GS));
		const bool opened = GSopen(EmuConfig.GS, EmuConfig.GS.Renderer, RingBuffer.Regs,
			VMManager::GetEffectiveVSyncMode(), VMManager::ShouldAllowPresentThrottle());
		Console.WriteLn("[dbg] mtgs: GSopen end opened=%d", (int)opened);
#endif
		s_open_flag.store(opened, std::memory_order_release);

		// notify emu thread that we finished opening (or failed)
		s_open_or_close_done.Post();

		// are we open?
		if (!opened)
		{
			// wait until we're asked to try again...
			continue;
		}

		// we're ready to go
		MainLoop();

		// when we come back here, it's because we closed (or shutdown)
		// that means the emu thread should be blocked, waiting for us to be done
		pxAssertRel(!s_open_flag.load(std::memory_order_relaxed), "Open flag is clear on close");
#if defined(PCSX2_GS_MTGS_PROBE)
		if (s_probe_close)
			s_probe_close();
#else
		GSclose();
#endif
		s_open_or_close_done.Post();

		// we need to reset sem_event here, because MainLoop() kills it.
		s_sem_event.Reset();
	}
}

void MTGS::ResetGS(bool hardware_reset)
{
	// MTGS Reset process:
	//  * clear the ringbuffer.
	//  * Signal a reset.
	//  * clear the path and byRegs structs (used by GIFtagDummy)

	if (hardware_reset)
	{
		s_ReadPos = s_WritePos.load();
		s_QueuedFrameCount = 0;
		s_VsyncSignalListener = 0;
	}

	MTGS_LOG("MTGS: Sending Reset...");
	SendSimplePacket(Command::Reset, static_cast<int>(hardware_reset), 0, 0);

	if (hardware_reset)
	{
#if !defined(PCSX2_GS_MTGS_PROBE)
		ForjaSinEE::ReinicioGS(); // 344 in the app: the ends of chains the ring had, sent again
#endif
		SetEvent();
	}
}

// 356 in the app: where the ring's reader is (0 running, 1 asleep for a VU1 XGKICK) and what is left everywhere, for the hang log.
static std::atomic<int> s_forja_ring_at{0};
int MTGS::GetCurrentVsyncQueueSize()
{
	return s_QueuedFrameCount.load(std::memory_order_acquire);
}

struct RingCmdPacket_Vsync
{
	u8 regset1[0x0f0];
	u32 csr;
	u32 imr;
	GSRegSIGBLID siglblid;

	// must be 16 byte aligned
	u32 registers_written;
	u32 pad[3];
};

unsigned long long g_orbis_ee_vsyncq_ticks; // eerec-281: EE blocked because the GS is VsyncQueueSize frames behind
std::atomic<int> g_orbis_ee_waiting{0}; // vk-285-8: > 0 while the EE thread is in an accounted wait (OrbisEEProf.h)
void MTGS::PostVsyncStart(bool registers_written)
{
	// Optimization note: Typically regset1 isn't needed.  The regs in that area are typically
	// changed infrequently, usually during video mode changes.  However, on modern systems the
	// 256-byte copy is only a few dozen cycles -- executed 60 times a second -- so probably
	// not worth the effort or overhead of trying to selectively avoid it.

	uint packsize = sizeof(RingCmdPacket_Vsync) / 16;
	PrepDataPacket(Command::VSync, packsize);
	MemCopy_WrappedDest((u128*)PS2MEM_GS, RingBuffer.m_Ring, s_packet_writepos, RingBufferSize, 0xf);

	u32* remainder = (u32*)GetDataPacketPtr();
	remainder[0] = GSCSRr;
	remainder[1] = GSIMR._u32;
	(GSRegSIGBLID&)remainder[2] = GSSIGLBLID;
	remainder[4] = static_cast<u32>(registers_written);
	s_packet_writepos = (s_packet_writepos + 2) & RingBufferMask;

	SendDataPacket();

	// Vsyncs should always start the GS thread, regardless of how little has actually be queued.
	if (s_CopyDataTally != 0)
		SetEvent();

	// If the MTGS is allowed to queue a lot of frames in advance, it creates input lag.
	// Use the Queued FrameCount to stall the EE if another vsync (or two) are already queued
	// in the ringbuffer.  The queue limit is disabled when both FrameLimiting and Vsync are
	// disabled, since the queue can have perverse effects on framerate benchmarking.

	// Edit: It's possible that MTGS is that much faster than GS that it creates so much lag,
	// a game becomes uncontrollable (software rendering for example).
	// For that reason it's better to have the limit always in place, at the cost of a few max FPS in benchmarks.
	// If those are needed back, it's better to increase the VsyncQueueSize via PCSX_vm.ini.
	// (The Xenosaga engine is known to run into this, due to it throwing bulks of data in one frame followed by 2 empty frames.)

	if ((s_QueuedFrameCount.fetch_add(1) < EmuConfig.GS.VsyncQueueSize) /*|| (!EmuConfig.GS.VsyncEnable && !EmuConfig.GS.FrameLimitEnable)*/)
		return;

	s_VsyncSignalListener.store(true, std::memory_order_release);
	//Console.WriteLn( Color_Blue, "(EEcore Sleep) Vsync\t\tringpos=0x%06x, writepos=0x%06x", m_ReadPos.load(), m_WritePos.load() );

	{
		vu1Thread.FlushKick(); // vk-285-84: before the EE waits on the GS (which may wait on VU1)
		const unsigned long long t0 = __builtin_ia32_rdtsc(); // eerec-281
		OrbisEEWaitScope orbis_wait; // vk-285-8
		s_sem_Vsync.Wait();
		g_orbis_ee_vsyncq_ticks += __builtin_ia32_rdtsc() - t0;
	}
}

void MTGS::InitAndReadFIFO(u8* mem, u32 qwc)
{
	if (EmuConfig.GS.HWDownloadMode >= GSHardwareDownloadMode::Unsynchronized && GSIsHardwareRenderer() &&
		!ForjaLecturas::Mira(vif1.BITBLTBUF.SBP, vif1.BITBLTBUF.SBW, vif1.BITBLTBUF.SPSM, vif1.TRXREG.RRW, vif1.TRXREG.RRH)) // 415 in the app
	{
		// 590 in the app: from the first of these on, nothing may be left for later in the GS's memory (ForjaSubidas): Settle, after this call, writes
		// what there was and leaves none again. Most games never read.
		if (EmuConfig.GS.HWDownloadMode == GSHardwareDownloadMode::Unsynchronized && !ForjaGsDos::g_ee_reads.exchange(true, std::memory_order_acq_rel) &&
			ForjaGsDos::g_key.load(std::memory_order_relaxed) != 0)
		{
			RunOnGSThread([]() {});
			WaitGS(false, false, false);
		}
		if (EmuConfig.GS.HWDownloadMode == GSHardwareDownloadMode::Unsynchronized)
			GSReadLocalMemoryUnsync(mem, qwc, vif1.BITBLTBUF._u64, vif1.TRXPOS._u64, vif1.TRXREG._u64);
		else
			std::memset(mem, 0, qwc * 16);

		return;
	}

	SendPointerPacket(Command::InitAndReadFIFO, qwc, mem);
	WaitGS(false, false, false);
}

union PacketTagType
{
	struct
	{
		u32 command;
		u32 data[3];
	};
	struct
	{
		u32 _command;
		u32 _data[1];
		uptr pointer;
	};
};

unsigned long long g_orbis_gs_idle_ticks, g_orbis_ee_waitgs_ticks, g_orbis_ee_stall_ticks, g_orbis_ee_waitgs_n, g_orbis_ee_stall_n;
void MTGS::MainLoop()
{
	s_ring_credits = 0;
#if defined(FORJA_GS_TWO_THREADS)
	static const ForjaGsDos::Host forja_host = {
		[]() { return RingLoop<true>(true) == RingEnd::Closed; },
		[]() { PS4ThreadAffinity::PlaceCurrentThreadAsGsFront(ForjaGsDos::g_core.load(std::memory_order_relaxed)); },
		[]() { // what RingLoop does before it waits for work
			PS4GSPollDeferredFlip(VMManager::GetState() == VMState::Paused);
			PS4ThreadAffinity::RepinIfPlanChanged("GS", 4);
		},
		&g_orbis_gs_idle_ticks};
	RingEnd end = RingLoop<false>(false);
	while (end == RingEnd::OtherThread)
		end = ForjaGsDos::RunThreads(forja_host) ? RingEnd::Closed : RingLoop<false>(true);
#else
	RingLoop<false>(false);
#endif

#if defined(PCSX2_PS4) && !defined(PCSX2_GS_MTGS_PROBE)
	ForjaGsDos::Close(); // 335 in the app
#endif

	// Unblock any threads in WaitGS in case MTGS gets cancelled while still processing work
	s_ReadPos.store(s_WritePos.load(std::memory_order_acquire), std::memory_order_relaxed);
#if !defined(PCSX2_GS_MTGS_PROBE)
	ForjaSinEE::CierraGS(); // 344 in the app
#endif
	s_sem_event.Kill();
}

#if defined(PCSX2_PS4) && !defined(PCSX2_GS_MTGS_PROBE)
void MTGS::ForjaRefresh(const u8* regs)
{
	RingCmdPacket_Vsync data;
	std::memcpy(&data, regs, sizeof(data));
	std::memcpy(RingBuffer.Regs, data.regset1, sizeof(data.regset1));
	((u32&)RingBuffer.Regs[0x1000]) = data.csr;
	((u32&)RingBuffer.Regs[0x1010]) = data.imr;
	((GSRegSIGBLID&)RingBuffer.Regs[0x1080]) = data.siglblid;
	{
		ForjaGsPhase::Scope forja_phase(ForjaGsPhase::VSync);
		GSvsync((data.csr & 0x2000) ? 0 : 1, data.registers_written != 0, true);
	}
	s_QueuedFrameCount.fetch_sub(1);
	if (s_VsyncSignalListener.exchange(false))
		s_sem_Vsync.Post();
}
#endif

template <bool kFront>
MTGS::RingEnd MTGS::RingLoop(bool resume)
{
#if defined(FORJA_GS_TWO_THREADS)
	// The mode changes only with a command: looked at after each one, and here.
	bool forja_look = true;
	const auto forja_other_thread = [&forja_look]() {
		if (!forja_look) [[likely]]
			return false;
		forja_look = false;
		return (ForjaGsDos::g_mode == ForjaGsDos::Threads) != kFront;
	};
	// ForjaGsPhase is the GS thread's.
	struct NoPhase
	{
		ForjaGsPhase::FrontScope part; // 716: the front has its own
		explicit NoPhase(ForjaGsPhase::Phase phase)
			: part(phase == ForjaGsPhase::WaitVU ? ForjaGsPhase::FrontVU : ForjaGsPhase::FrontWork)
		{
		}
	};
	// And with the key on, how long each wait for the VU1 was (ForjaGsDosHilos.h, g_vu_look_ns).
	struct RingPhase : std::conditional_t<kFront, NoPhase, ForjaGsPhase::Scope>
	{
		const Common::Timer::Value start;
		explicit RingPhase(ForjaGsPhase::Phase phase)
			: std::conditional_t<kFront, NoPhase, ForjaGsPhase::Scope>(phase)
			, start(phase == ForjaGsPhase::WaitVU && ForjaGsDos::g_key.load(std::memory_order_relaxed) != 0 ? Common::Timer::GetCurrentValue() : 0)
		{
		}
		~RingPhase()
		{
			if (start != 0)
				ForjaGsDos::WaitedForVU1(static_cast<u64>(Common::Timer::ConvertValueToNanoseconds(Common::Timer::GetCurrentValue() - start)), kFront);
		}
	};
#else
	using RingPhase = ForjaGsPhase::Scope;
#endif
	// Threading info: run in MTGS thread
	// m_ReadPos is only update by the MTGS thread so it is safe to load it with a relaxed atomic

#ifdef RINGBUF_DEBUG_STACK
	PacketTagType prevCmd;
#endif

	std::unique_lock mtvu_lock(s_mtx_RingBufferBusy2);

	// PS5 port (vk-285-85): see Command::MTVUGSPacket. XGKICK posts claimed ahead, and PATH1 bytes read
	// but not yet given back to readAmount (the VU thread's room check); given back before this thread
	// waits on anything, so the VU thread never waits on bytes this thread already read.
#if !defined(PCSX2_GS_MTGS_PROBE)
	s32 orbis_xgkick_credits = s_ring_credits;
	u32 orbis_path1_read = 0;
	const auto orbis_flush_path1_read = [&orbis_path1_read]() {
		if (orbis_path1_read)
		{
			gifUnit.gifPath[GIF_PATH_1].readAmount.fetch_sub(orbis_path1_read, std::memory_order_acq_rel);
			orbis_path1_read = 0;
		}
	};
	// One VU1 program's packets off PATH1's queue (Command::MTVUGSPacket's; 344 in the app: also a "Cadena sin el EE" script's), waiting for the
	// program if it hasn't ended.
	const auto orbis_take_packet = [&]() __attribute__((always_inline)) {
		// PS5 port (vk-285-85): the per-packet handoff from the VU thread (~26,000 packets a
		// frame in Shadow of the Colossus; ~3.5% of the GS thread in vk-285-84's profile, in
		// atomics on lines the VU thread writes per program). Only this thread takes XGKICK
		// posts, so it claims every post there is at once and counts them down itself; a post
		// means the VU thread pushed its packet first, so the queue needs no empty check then.
		// PATH1's readAmount is given back in batches (orbis_flush_path1_read, before any
		// wait). Before sleeping on a post it spins ~20 us with the lock released.
		// Needs proper testing.
		if (orbis_xgkick_credits > 0)
			orbis_xgkick_credits--;
		else
		{
			s32 got = vu1Thread.semaXGkick.TryWaitAll();
			if (got == 0)
			{
				PS4_WORKER_SCOPE(GSWaitVU);
				RingPhase forja_phase(ForjaGsPhase::WaitVU);
				orbis_flush_path1_read();
#if defined(FORJA_GS_TWO_THREADS)
				if constexpr (kFront)
					ForjaGsDos::TellAll(); // 593
#endif
				mtvu_lock.unlock();
				for (u32 waited = 0; waited < 20000 && got == 0;)
				{
					waited += ShortSpin();
					got = vu1Thread.semaXGkick.TryWaitAll();
				}
				if (got == 0)
				{
					// Wait for MTVU to complete vu1 program
					s_forja_ring_at.store(1, std::memory_order_relaxed);
					vu1Thread.semaXGkick.Wait();
					s_forja_ring_at.store(0, std::memory_order_relaxed);
					got = 1;
				}
				mtvu_lock.lock();
			}
			orbis_xgkick_credits = got - 1;
		}
		Gif_Path& path = gifUnit.gifPath[GIF_PATH_1];
		GS_Packet gsPack = path.mtvu.gsPackQueue.front(); // vu1 program's xgkick packet(s)
		// PS5 port (vk-285-92): with another XGKICK already claimed, the next program's packet is
		// complete (the VU thread pushes before it posts): start pulling its first lines over from
		// the VU thread's cache while this one is parsed. Reading VU1's vertices as they arrived
		// was a string of cross-core misses in vk-285-90's GS profile (Transfer and the vertex
		// handlers). Needs proper testing.
		if (orbis_xgkick_credits > 0)
		{
			const GS_Packet& next = path.mtvu.gsPackQueue.peek(1);
			if (next.size)
			{
				const char* p = reinterpret_cast<const char*>(&path.buffer[next.offset]);
				const u32 lines = std::min<u32>((next.size + 63) / 64, 16);
				for (u32 i = 0; i < lines && i < 4; i++)
					_mm_prefetch(p + i * 64, _MM_HINT_T0);
				for (u32 i = 4; i < lines; i++)
					_mm_prefetch(p + i * 64, _MM_HINT_T1);
			}
		}
		if (gsPack.size)
			RingGif(3, (u8*)&path.buffer[gsPack.offset], gsPack.size / 16);
		orbis_path1_read += gsPack.size + gsPack.readAmount;
		if (orbis_path1_read >= (64u << 10))
			orbis_flush_path1_read();
		path.PopGSPacketMTVU(); // Should be done last, for proper Gif_MTGS_Wait()
	};
#endif

	while (true)
	{
#if !defined(PCSX2_GS_MTGS_PROBE)
		orbis_flush_path1_read(); // vk-285-85: before an idle present or a wait for work
#if defined(FORJA_GS_TWO_THREADS)
		if constexpr (kFront)
			ForjaGsDos::TellAll(); // 593
		if (forja_other_thread()) [[unlikely]]
		{
			s_ring_credits = orbis_xgkick_credits;
			return RingEnd::OtherThread;
		}
#endif
		if (s_run_idle_flag.load(std::memory_order_acquire) && VMManager::GetState() != VMState::Running && GSHasDisplayWindow())
		{
			if (!s_sem_event.CheckForWork())
			{
				RingCommand([]() {
					GSPresentCurrentFrame();
					GSThrottlePresentation();
				});
#if defined(FORJA_GS_TWO_THREADS)
				forja_look = true;
#endif
			}
		}
		else
#endif
		{
#if defined(PCSX2_PS4_VM_BOOT)
			// 280 in the app: with the VM paused the menu draws one frame per button press, and nothing comes after it to flip it: a
			// check without waiting left it held and the screen one press behind (vm-cpu-flip, 2026-12-13). The game is stopped
			// then, so the wait (the menu frame's GPU time, at most 100 ms) costs nothing.
			if constexpr (!kFront)
			{
			PS4GSPollDeferredFlip(VMManager::GetState() == VMState::Paused);
			// Forja SX2: a game's profile can move the GS (its cores plan, the L3+R3 menu's Núcleos row).
			PS4ThreadAffinity::RepinIfPlanChanged("GS", 4);
			}
			else
				PS4ThreadAffinity::PlaceCurrentThreadAsGsFront(ForjaGsDos::g_core.load(std::memory_order_relaxed));
#endif
			if (resume) // 335: the ring goes on where the other thread left it, and its notice of work is gone
				resume = false;
			else
			{
			mtvu_lock.unlock();
			{
				const unsigned long long t0 = __builtin_ia32_rdtsc();
				RingPhase forja_phase(ForjaGsPhase::WaitWork);
				s_sem_event.WaitForWork();
				if constexpr (!kFront)
					g_orbis_gs_idle_ticks += __builtin_ia32_rdtsc() - t0;
			}
			mtvu_lock.lock();
			}
		}

		if (!s_open_flag.load(std::memory_order_acquire))
			break;

		// note: m_ReadPos is intentionally not volatile, because it should only
		// ever be modified by this thread.
		// PS5 port (vk-285-90): s_WritePos is loaded again only when this thread has caught up with the last
		// value it loaded, not after every packet: the EE thread writes it per packet (~1.2 million MTVU
		// packets a second in Shadow of the Colossus), so each load was a cross-core miss. Needs proper testing.
		unsigned int orbis_write_pos = s_WritePos.load(std::memory_order_acquire);
		for (;;)
		{
#if defined(FORJA_GS_TWO_THREADS)
			if (forja_other_thread()) [[unlikely]]
			{
				orbis_flush_path1_read();
				s_ring_credits = orbis_xgkick_credits;
				return RingEnd::OtherThread;
			}
#endif
			if (s_ReadPos.load(std::memory_order_relaxed) == orbis_write_pos)
			{
				orbis_write_pos = s_WritePos.load(std::memory_order_acquire);
				if (s_ReadPos.load(std::memory_order_relaxed) == orbis_write_pos)
					break;
			}
			const unsigned int local_ReadPos = s_ReadPos.load(std::memory_order_relaxed);

			pxAssert(local_ReadPos < RingBufferSize);

			const PacketTagType& tag = (PacketTagType&)RingBuffer[local_ReadPos];
			u32 ringposinc = 1;

#ifdef RINGBUF_DEBUG_STACK
			// pop a ringpos off the stack.  It should match this one!

			s_lock_Stack.Lock();
			uptr stackpos = ringposStack.back();
			if (stackpos != local_ReadPos)
			{
				Console.Error("MTGS Ringbuffer Critical Failure ---> %x to %x (prevCmd: %x)\n", stackpos, local_ReadPos, prevCmd.command);
			}
			pxAssert(stackpos == local_ReadPos);
			prevCmd = tag;
			ringposStack.pop_back();
			s_lock_Stack.Release();
#endif

			switch (static_cast<Command>(tag.command))
			{
#if COPY_GS_PACKET_TO_MTGS == 1 || defined(PCSX2_GS_MTGS_PROBE)
#if !defined(PCSX2_GS_MTGS_PROBE)
				case Command::GIFPath1:
				{
					uint datapos = (local_ReadPos + 1) & RingBufferMask;
					const int qsize = tag.data[0];
					const u128* data = &RingBuffer[datapos];

					MTGS_LOG("(MTGS Packet Read) ringtype=P1, qwc=%u", qsize);

					uint endpos = datapos + qsize;
					if (endpos >= RingBufferSize)
					{
						uint firstcopylen = RingBufferSize - datapos;
						GSgifTransfer((u8*)data, firstcopylen);
						datapos = endpos & RingBufferMask;
						GSgifTransfer((u8*)RingBuffer.m_Ring, datapos);
					}
					else
					{
						GSgifTransfer((u8*)data, qsize);
					}

					ringposinc += qsize;
				}
				break;

				case Command::GIFPath2:
				{
					uint datapos = (local_ReadPos + 1) & RingBufferMask;
					const int qsize = tag.data[0];
					const u128* data = &RingBuffer[datapos];

					MTGS_LOG("(MTGS Packet Read) ringtype=P2, qwc=%u", qsize);

					uint endpos = datapos + qsize;
					if (endpos >= RingBufferSize)
					{
						uint firstcopylen = RingBufferSize - datapos;
						GSgifTransfer2((u32*)data, firstcopylen);
						datapos = endpos & RingBufferMask;
						GSgifTransfer2((u32*)RingBuffer.m_Ring, datapos);
					}
					else
					{
						GSgifTransfer2((u32*)data, qsize);
					}

					ringposinc += qsize;
				}
				break;

#endif
				case Command::GIFPath3:
				{
					uint datapos = (local_ReadPos + 1) & RingBufferMask;
					const int qsize = tag.data[0];
					const u128* data = &RingBuffer[datapos];

					MTGS_LOG("(MTGS Packet Read) ringtype=P3, qwc=%u", qsize);
#if defined(PCSX2_GS_MTGS_PROBE)
					// (AI-assisted) Verify both physical spans before the decoder consumes the copied payload.
					pxAssertRel(qsize > 0 && qsize < static_cast<int>(RingBufferSize - 1), "Invalid queued GIF Path 3 size");
					const u32 first = std::min<u32>(qsize, RingBufferSize - datapos);
					u32 checksum = ProbeWordChecksum(reinterpret_cast<const u32*>(data), first * 4);
					checksum = ProbeWordChecksum(reinterpret_cast<const u32*>(RingBuffer.m_Ring), (qsize - first) * 4, checksum);
					pxAssertRel(checksum == tag.data[1], "MTGS GIF Path 3 payload checksum mismatch");
					if (first < static_cast<u32>(qsize))
					{
						s_probe_wrapped_gif_packets++;
						Console.WriteLn("MTGS GIF wrap: qwc=%d first=%u second=%u start=%u", qsize, first, qsize - first, datapos);
					}
#endif

					uint endpos = datapos + qsize;
					if (endpos >= RingBufferSize)
					{
						uint firstcopylen = RingBufferSize - datapos;
						GSgifTransfer3(reinterpret_cast<u8*>(const_cast<u128*>(data)), firstcopylen);
						datapos = endpos & RingBufferMask;
						GSgifTransfer3(reinterpret_cast<u8*>(RingBuffer.m_Ring), datapos);
					}
					else
					{
						GSgifTransfer3(reinterpret_cast<u8*>(const_cast<u128*>(data)), qsize);
					}

					ringposinc += qsize;
#if defined(PCSX2_GS_MTGS_PROBE)
					s_probe_gif_packets++;
					s_probe_gif_qwc += qsize;
#endif
				}
				break;
#endif
				case Command::GSPacket:
				{
#if defined(PCSX2_GS_MTGS_PROBE)
					pxAssertRel(tag.data[2] <= GIF_PATH_3, "Unsupported probe GIF path");
#endif
					Gif_Path& path = gifUnit.gifPath[tag.data[2]];
					u32 offset = tag.data[0];
					u32 size = tag.data[1];
#if defined(PCSX2_GS_MTGS_PROBE)
					// (AI-assisted) Reference payloads stay owned by the GIF path until this consumer retires them.
					pxAssertRel(size > 0 && (size & 15) == 0, "Invalid probe GSPacket");
					pxAssertRel(path.readAmount.load(std::memory_order_acquire) >= static_cast<int>(size), "GSPacket accounting underflow");
					pxAssertRel(offset == ~0u || (offset <= path.buffSize && size <= path.buffSize - offset), "GSPacket outside path buffer");
					if (local_ReadPos == RingBufferMask)
						s_probe_wrapped_gs_commands++;
#endif
					if (offset != ~0u)
						RingGif(3, (u8*)&path.buffer[offset], size / 16);
					path.readAmount.fetch_sub(size, std::memory_order_acq_rel);
#if defined(PCSX2_GS_MTGS_PROBE)
					if (offset == ~0u)
						s_probe_gs_blank_packets++;
					else
					{
						s_probe_gs_packets++;
						s_probe_gs_bytes += size;
						s_probe_gs_path_packets[tag.data[2]]++;
						s_probe_gs_path_order = (s_probe_gs_path_order << 2) | (tag.data[2] + 1);
					}
					s_probe_gs_retired_bytes += size;
#endif
					break;
				}

#if !defined(PCSX2_GS_MTGS_PROBE)
				case Command::MTVUGSPacket:
				{
					MTVU_LOG("MTGS - Waiting on semaXGkick!");
					// 248 in the app, "Avisos del VU1 en tandas": data[0] packets (0 was one, as before), each as before.
					const u32 forja_n = tag.data[0] ? tag.data[0] : 1u;
					for (u32 forja_k = 0; forja_k < forja_n; forja_k++)
						orbis_take_packet();
					break;
				}

				// 344 in the app, "Cadena sin el EE": a run of a chain's script, in order: the VU1's programs (one PATH1 packet each, as above) and the
				// DIRECTs' data, read from the copy.
				case Command::ForjaTramo:
				{
					const u32* const copia = ForjaSinEE::CopiaDe(tag.data[0]);
					const ForjaTramos::EntradaGS* const g = ForjaSinEE::Guion(tag.data[0]) + tag.data[1];
					for (u32 i = 0; i < tag.data[2]; i++)
					{
						const ForjaTramos::EntradaGS e = g[i];
						if (i + 1 < tag.data[2] && (g[i + 1].a & ForjaTramos::GS_DIRECT)) // the next DIRECT's first lines, from memory meanwhile
						{
							const u32* const d = copia + (g[i + 1].a & ~ForjaTramos::GS_DIRECT);
							__builtin_prefetch(d);
							__builtin_prefetch(d + 16);
						}
						if (e.a & ForjaTramos::GS_DIRECT)
							RingGif(3, reinterpret_cast<u8*>(const_cast<u32*>(copia + (e.a & ~ForjaTramos::GS_DIRECT))), e.b);
						else
						{
							for (u32 j = 0; j < e.a; j++)
								orbis_take_packet();
						}
					}
					break;
				}
				case Command::ForjaSuelta:
					ForjaSinEE::FinGS(tag.data[0], tag.data[1]);
					break;

#endif
				default:
				{
					switch (static_cast<Command>(tag.command))
					{
						case Command::VSync:
						{
							const int qsize = tag.data[0];
							ringposinc += qsize;

							MTGS_LOG("(MTGS Packet Read) ringtype=Vsync, field=%u, skip=%s", !!(((u32&)RingBuffer.Regs[0x1000]) & 0x2000) ? 0 : 1, tag.data[1] ? "true" : "false");

							// Mail in the important GS registers.
							// This seemingly obtuse system is needed in order to handle cases where the vsync data wraps
							// around the edge of the ringbuffer.  If not for that I'd just use a struct. >_<

#if defined(PCSX2_PS4) && !defined(PCSX2_GS_MTGS_PROBE)
							if (ForjaGsDos::g_mode == ForjaGsDos::Threads) // 580 in the app, "Refresco aparte"
							{
								alignas(16) u128 regs[17];
								static_assert(sizeof(regs) == sizeof(RingCmdPacket_Vsync));
								uint from = (local_ReadPos + 1) & RingBufferMask;
								MemCopy_WrappedSrc(RingBuffer.m_Ring, from, RingBufferSize, regs, 17);
								if (ForjaGsDos::RefreshApart(regs, &ForjaRefresh))
									break;
							}
#endif
							RingCommand([&]() { // 335: the registers too (the draws before this refresh read the old ones)
							uint datapos = (local_ReadPos + 1) & RingBufferMask;
							MemCopy_WrappedSrc(RingBuffer.m_Ring, datapos, RingBufferSize, (u128*)RingBuffer.Regs, 0xf);

#if defined(PCSX2_GS_MTGS_PROBE)
							// (AI-assisted) Needs proper testing: the final two quadwords can straddle the ring end.
							alignas(16) u32 tail[8];
							MemCopy_WrappedSrc(RingBuffer.m_Ring, datapos, RingBufferSize, reinterpret_cast<u128*>(tail), 2);
							u32* remainder = tail;
							pxAssertRel(ProbeTailChecksum(remainder) == tag.data[1], "MTGS VSync tail checksum mismatch");
#else
							u32* remainder = (u32*)&RingBuffer[datapos];
#endif
							((u32&)RingBuffer.Regs[0x1000]) = remainder[0];
							((u32&)RingBuffer.Regs[0x1010]) = remainder[1];
							((GSRegSIGBLID&)RingBuffer.Regs[0x1080]) = (GSRegSIGBLID&)remainder[2];

							// CSR & 0x2000; is the pageflip id.
							{
								ForjaGsPhase::Scope forja_phase(ForjaGsPhase::VSync);
								GSvsync((((u32&)RingBuffer.Regs[0x1000]) & 0x2000) ? 0 : 1, remainder[4] != 0);
							}
							}, true);
#if defined(PCSX2_GS_MTGS_PROBE)
							s_probe_vsyncs++;
#endif

							s_QueuedFrameCount.fetch_sub(1);
							if (s_VsyncSignalListener.exchange(false))
								s_sem_Vsync.Post();

							// Do not StateCheckInThread() here
							// Otherwise we could pause while there's still data in the queue
							// Which could make the MTVU thread wait forever for it to empty
						}
						break;

						case Command::AsyncCall:
							{
								AsyncCallType* const func = (AsyncCallType*)tag.pointer;
								RingCommand([func]() { (*func)(); });
								delete func;
#if defined(PCSX2_GS_MTGS_PROBE)
								s_probe_async_calls++;
#endif
							}
							break;

#if !defined(PCSX2_GS_MTGS_PROBE)
						case Command::Freeze:
						{
							MTGS::FreezeData* data = (MTGS::FreezeData*)tag.pointer;
							int mode = tag.data[0];
							RingCommand([data, mode]() { data->retval = GSfreeze((FreezeAction)mode, (freezeData*)data->fdata); });
						}
						break;

						case Command::Reset:
							MTGS_LOG("(MTGS Packet Read) ringtype=Reset");
							RingCommand([&tag]() { GSreset(tag.data[0] != 0); });
							break;

						case Command::SoftReset:
						{
							int mask = tag.data[0];
							MTGS_LOG("(MTGS Packet Read) ringtype=SoftReset");
							RingCommand([mask]() { GSgifSoftReset(mask); });
						}
						break;

						case Command::InitAndReadFIFO:
							MTGS_LOG("(MTGS Packet Read) ringtype=Fifo2, size=%d", tag.data[0]);
							RingCommand([&tag]() { GSInitAndReadFIFO((u8*)tag.pointer, tag.data[0]); });
							break;

#endif
#if defined(PCSX2_GS_MTGS_PROBE)
						default:
							Host::ReportErrorAsync("MTGS probe", "Unsupported VM command in diagnostic queue.");
							std::abort();
#elif defined(PCSX2_DEVBUILD)
						default:
							Console.Error("GSThreadProc, bad packet (%x) at m_ReadPos: %x, m_WritePos: %x", tag.command, local_ReadPos, s_WritePos.load());
							pxFail("Bad packet encountered in the MTGS Ringbuffer.");
							s_ReadPos.store(s_WritePos.load(std::memory_order_acquire), std::memory_order_release);
							continue;
#else
							// Optimized performance in non-Dev builds.
							jNO_DEFAULT;
#endif
					}
#if defined(FORJA_GS_TWO_THREADS)
					forja_look = true;
#endif
				}
			}

			uint newringpos = (s_ReadPos.load(std::memory_order_relaxed) + ringposinc) & RingBufferMask;

			if (IsDevBuild && EmuConfig.GS.SynchronousMTGS) [[unlikely]]
			{
				pxAssert(s_WritePos == newringpos);
			}

			s_ReadPos.store(newringpos, std::memory_order_release);

			if (s_SignalRingEnable.load(std::memory_order_acquire))
			{
				// The EEcore has requested a signal after some amount of processed data.
				if (s_SignalRingPosition.fetch_sub(ringposinc) <= 0)
				{
					// Make sure to post the signal after the m_ReadPos has been updated...
					s_SignalRingEnable.store(false, std::memory_order_release);
					s_sem_OnRingReset.Post();
					continue;
				}
			}
		}

		// TODO: With the new race-free WorkSema do we still need these?

		// Safety valve in case standard signals fail for some reason -- this ensures the EEcore
		// won't sleep the eternity, even if SignalRingPosition didn't reach 0 for some reason.
		// Important: Need to unlock the MTGS busy signal PRIOR, so that EEcore SetEvent() calls
		// parallel to this handler aren't accidentally blocked.
		if (s_SignalRingEnable.exchange(false))
		{
			//Console.Warning( "(MTGS Thread) Dangling RingSignal on empty buffer!  signalpos=0x%06x", m_SignalRingPosition.exchange(0) ) );
			s_SignalRingPosition.store(0, std::memory_order_release);
			s_sem_OnRingReset.Post();
		}

		if (s_VsyncSignalListener.exchange(false))
			s_sem_Vsync.Post();

		//Console.Warning( "(MTGS Thread) Nothing to do!  ringpos=0x%06x", m_ReadPos );
	}
	return RingEnd::Closed;
}

// Waits for the GS to empty out the entire ring buffer contents.
// If syncRegs, then writes pcsx2's gs regs to MTGS's internal copy
// If weakWait, then this function is allowed to exit after MTGS finished a path1 packet
// If isMTVU, then this implies this function is being called from the MTVU thread...
void MTGS::WaitGS(bool syncRegs, bool weakWait, bool isMTVU)
{
	pxAssertMsg(IsOpen(), "MTGS Warning!  WaitGS issued on a closed thread.");
	if (!IsOpen()) [[unlikely]]
		return;
	if (!isMTVU)
		ForjaFlushMtvuIf(2); // 248 in the app: the GS thread can't empty its ring of what it hasn't got

#if defined(PCSX2_GS_MTGS_PROBE)
	pxAssertRel(!syncRegs && !weakWait && !isMTVU, "Probe waits must not synchronize absent EE/VU state");
	SetEvent();
#else
	// vk-285-84: a VU1 kick deferred inside a VIF1 transfer goes out before the EE waits on the GS,
	// which may be waiting on that VU1 program's XGKICK. (From the MTVU thread, isMTVU, there's none.)
	if (!isMTVU)
		vu1Thread.FlushKick();

	Gif_Path& path = gifUnit.gifPath[GIF_PATH_1];

	// Both m_ReadPos and m_WritePos can be relaxed as we only want to test if the queue is empty but
	// we don't want to access the content of the queue

	if (isMTVU)
		s_sem_event.NotifyOfWork(); // 699 in the app: the count is the EE's; cleared from here, it lost what the EE was adding, and ForjaWake with it
	else
		SetEvent();
	if (weakWait && isMTVU)
	{
		// On weakWait we will stop waiting on the MTGS thread if the
		// MTGS thread has processed a vu1 xgkick packet, or is pending on
		// its final vu1 xgkick packet (!curP1Packs)...
		// Note: m_WritePos doesn't seem to have proper atomic write
		// code, so reading it from the MTVU thread might be dangerous;
		// hence it has been avoided...
		u32 startP1Packs = path.GetPendingGSPackets();
		if (startP1Packs)
		{
			while (true)
			{
				// m_mtx_RingBufferBusy2.Wait();
				s_mtx_RingBufferBusy2.lock();
				s_mtx_RingBufferBusy2.unlock();
				if (path.GetPendingGSPackets() != startP1Packs)
					break;
			}
		}
	}
	else
#endif
	{
		const unsigned long long t0 = __builtin_ia32_rdtsc();
		OrbisEEWaitScope orbis_wait; // vk-285-8
		if (!s_sem_event.WaitForEmpty())
			pxFailRel("MTGS Thread Died");
#if defined(FORJA_GS_TWO_THREADS)
		ForjaGsDos::WaitDrained(); // 335: the ring's end is the front's; the GS thread may still have its packets
#endif
		g_orbis_ee_waitgs_ticks += __builtin_ia32_rdtsc() - t0;
		++g_orbis_ee_waitgs_n;
	}

	pxAssert(!(weakWait && syncRegs) && "No synchronization for this!");

	if (syncRegs)
	{
#if !defined(PCSX2_GS_MTGS_PROBE)
		// Completely synchronize GS and MTGS register states.
		memcpy(RingBuffer.Regs, PS2MEM_GS, sizeof(RingBuffer.Regs));
#endif
	}
}

bool MTGS::TimedWaitGS(u32 timeout_ms, bool syncRegs, bool weakWait, bool isMTVU)
{
	// (AI-assisted) Timed GS drain for hang diagnosis. Returns false on timeout.
	// Needs proper testing - diagnostic only, not a fast-path replacement.
	pxAssertMsg(IsOpen(), "MTGS Warning!  TimedWaitGS issued on a closed thread.");
	if (!IsOpen())
		return true;
#if defined(PCSX2_GS_MTGS_PROBE)
	pxAssertRel(!syncRegs && !weakWait && !isMTVU, "Probe waits must not synchronize absent EE/VU state");
	SetEvent();
	return s_sem_event.TimedWaitForEmpty(timeout_ms);
#else
	if (!isMTVU)
		vu1Thread.FlushKick();
	SetEvent();
	if (weakWait && isMTVU)
	{
		u32 startP1Packs = gifUnit.gifPath[GIF_PATH_1].GetPendingGSPackets();
		if (startP1Packs)
		{
			u64 deadline = Common::Timer::GetCurrentValue() + Common::Timer::ConvertMillisecondsToValue(timeout_ms);
			while (true)
			{
				s_mtx_RingBufferBusy2.lock();
				s_mtx_RingBufferBusy2.unlock();
				if (gifUnit.gifPath[GIF_PATH_1].GetPendingGSPackets() != startP1Packs)
					return true;
				if (Common::Timer::GetCurrentValue() >= deadline)
					return false;
				Threading::SpinWait();
			}
		}
		return true;
	}
	const unsigned long long t0 = __builtin_ia32_rdtsc();
	OrbisEEWaitScope orbis_wait;
	bool ok = s_sem_event.TimedWaitForEmpty(timeout_ms);
#if defined(FORJA_GS_TWO_THREADS)
	ok = ok && ForjaGsDos::WaitDrained(timeout_ms); // 335
#endif
	g_orbis_ee_waitgs_ticks += __builtin_ia32_rdtsc() - t0;
	++g_orbis_ee_waitgs_n;
	if (syncRegs && ok)
		memcpy(RingBuffer.Regs, PS2MEM_GS, sizeof(RingBuffer.Regs));
	return ok;
#endif
}

void MTGS::ForjaHangState(char* text, size_t size)
{
#if defined(FORJA_GS_TWO_THREADS)
	const int mode = ForjaGsDos::g_mode, front = ForjaGsDos::g_front_at.load(std::memory_order_relaxed);
	const unsigned long long left = ForjaGsDos::QueueLeft();
#else
	const int mode = 0, front = 0;
	const unsigned long long left = 0;
#endif
	std::snprintf(text, size, "ring read=%u write=%u (command %u) waiting_vu1=%d | two threads: mode=%d front_at=%d (1 its call, 2 its start) "
		"queue_bytes=%llu | vu1 ring read=%d write=%d | path1 packets=%d bytes=%d", s_ReadPos.load(), s_WritePos.load(),
		static_cast<unsigned>(reinterpret_cast<const PacketTagType&>(RingBuffer.m_Ring[s_ReadPos.load() & RingBufferMask]).command),
		s_forja_ring_at.load(std::memory_order_relaxed), mode, front, left, vu1Thread.ForjaRingPos(false), vu1Thread.ForjaRingPos(true),
		gifUnit.gifPath[GIF_PATH_1].GetPendingGSPackets(), gifUnit.gifPath[GIF_PATH_1].readAmount.load());
}

// Sets the gsEvent flag and releases a timeslice.
// For use in loops that wait on the GS thread to do certain things.
void MTGS::SetEvent()
{
	s_sem_event.NotifyOfWork();
	s_CopyDataTally = 0;
}

void MTGS::ForjaWakeForVu() // 699 in the app (MTGS.h)
{
	if (IsOpen())
		s_sem_event.NotifyOfWork(); // the count stays as it is: the VIF's thread comes here too
}

void MTGS::ForjaWake() // 196 in the app (MTGS.h)
{
	if (s_CopyDataTally != 0)
		SetEvent();
}

u8* MTGS::GetDataPacketPtr()
{
	return (u8*)&RingBuffer[s_packet_writepos & RingBufferMask];
}

// Closes the data packet send command, and initiates the gs thread (if needed).
void MTGS::SendDataPacket()
{
	// make sure a previous copy block has been started somewhere.
	pxAssert(s_packet_size != 0);

	uint actualSize = ((s_packet_writepos - s_packet_startpos) & RingBufferMask) - 1;
	pxAssert(actualSize <= s_packet_size);
	pxAssert(s_packet_writepos < RingBufferSize);

	PacketTagType& tag = (PacketTagType&)RingBuffer[s_packet_startpos];
	tag.data[0] = actualSize;

	s_WritePos.store(s_packet_writepos, std::memory_order_release);

	if (IsDevBuild && EmuConfig.GS.SynchronousMTGS) [[unlikely]]
	{
		WaitGS();
	}
	else
	{
		s_CopyDataTally += s_packet_size;
		if (s_CopyDataTally > 0x2000)
			SetEvent();
	}

	s_packet_size = 0;

	//m_PacketLocker.Release();
}

void MTGS::GenericStall(uint size)
{
	// Note on volatiles: m_WritePos is not modified by the GS thread, so there's no need
	// to use volatile reads here.  We do cache it though, since we know it never changes,
	// except for calls to RingbufferRestert() -- handled below.
	const uint writepos = s_WritePos.load(std::memory_order_relaxed);

	// Sanity checks! (within the confines of our ringbuffer please!)
	pxAssert(size < RingBufferSize);
	pxAssert(writepos < RingBufferSize);

	// generic gs wait/stall.
	// if the writepos is past the readpos then we're safe.
	// But if not then we need to make sure the readpos is outside the scope of
	// the block about to be written (writepos + size)

	// PS5 port (vk-285-84): first against the last read position this thread loaded. The GS thread only
	// moves s_ReadPos forward (ResetGS and the thread's exit jump it to s_WritePos, also forward), so an
	// old value can only under-state the room; the shared line (written by the GS thread per packet, a
	// cross-core miss per packet in vk-285-83's SotC profile, ~26,000 VU1 packets a frame) is loaded only
	// when it says there's no room. Needs proper testing.
	uint& s_orbis_cached_readpos = g_orbis_mtgs_ee.cached_readpos; // vk-285-90: its own line (OrbisMtgsEE)
	uint readpos = s_orbis_cached_readpos;
	uint freeroom;

	// PS5 port (vk-285-99): the ring's lines 1 KB past this packet's span, asked for with write intent (see
	// VU_Thread::ReserveSpace): each packet's stores otherwise wait on a read from memory in the store queue.
	// At most 64 lines for a big packet.
	if (g_orbis_pfw.load(std::memory_order_relaxed)) // vk-285-100: flags/nopfw turns these off, live
	{
		constexpr uint ahead = 64; // qwords
		const uint lines = std::min<uint>((size + 3) / 4, 64);
		for (uint i = 0; i < lines; i++)
			__builtin_prefetch(&RingBuffer[(writepos + ahead + i * 4) & RingBufferMask], 1, 3);
	}

	if (writepos < readpos)
		freeroom = readpos - writepos;
	else
		freeroom = RingBufferSize - (writepos - readpos);

	if (freeroom <= size)
	{
		readpos = s_ReadPos.load(std::memory_order_acquire);
		s_orbis_cached_readpos = readpos;
		if (writepos < readpos)
			freeroom = readpos - writepos;
		else
			freeroom = RingBufferSize - (writepos - readpos);
	}

	if (freeroom <= size)
	{
#if !defined(PCSX2_GS_MTGS_PROBE)
		vu1Thread.FlushKick(); // vk-285-84: the GS may be waiting on a VU1 program's XGKICK
#endif
		struct OrbisStallTimer { unsigned long long t0 = __builtin_ia32_rdtsc(); ~OrbisStallTimer() { g_orbis_ee_stall_ticks += __builtin_ia32_rdtsc() - t0; ++g_orbis_ee_stall_n; } } orbis_stall_timer;
		OrbisEEWaitScope orbis_wait; // vk-285-8
		// writepos will overlap readpos if we commit the data, so we need to wait until
		// readpos is out past the end of the future write pos, or until it wraps around
		// (in which case writepos will be >= readpos).

		// Ideally though we want to wait longer, because if we just toss in this packet
		// the next packet will likely stall up too.  So lets set a condition for the MTGS
		// thread to wake up the EE once there's a sizable chunk of the ringbuffer emptied.

		uint somedone = (RingBufferSize - freeroom) / 4;
		if (somedone < size + 1)
			somedone = size + 1;

		// FMV Optimization: FMVs typically send *very* little data to the GS, in some cases
		// every other frame is nothing more than a page swap.  Sleeping the EEcore is a
		// waste of time, and we get better results using a spinwait.

		if (somedone > 0x80)
		{
			pxAssertMsg(s_SignalRingEnable == 0, "MTGS Thread Synchronization Error");
			s_SignalRingPosition.store(somedone, std::memory_order_release);

			//Console.WriteLn( Color_Blue, "(EEcore Sleep) PrepDataPacker \tringpos=0x%06x, writepos=0x%06x, signalpos=0x%06x", readpos, writepos, m_SignalRingPosition );

			while (true)
			{
				s_SignalRingEnable.store(true, std::memory_order_release);
				SetEvent();
				s_sem_OnRingReset.Wait();
				readpos = s_ReadPos.load(std::memory_order_acquire);
				//Console.WriteLn( Color_Blue, "(EEcore Awake) Report!\tringpos=0x%06x", readpos );

				if (writepos < readpos)
					freeroom = readpos - writepos;
				else
					freeroom = RingBufferSize - (writepos - readpos);

				if (freeroom > size)
					break;
			}

			pxAssertMsg(s_SignalRingPosition <= 0, "MTGS Thread Synchronization Error");
		}
		else
		{
			//Console.WriteLn( Color_StrongGray, "(EEcore Spin) PrepDataPacket!" );
			SetEvent();
			while (true)
			{
				Threading::SpinWait();
				readpos = s_ReadPos.load(std::memory_order_acquire);

				if (writepos < readpos)
					freeroom = readpos - writepos;
				else
					freeroom = RingBufferSize - (writepos - readpos);

				if (freeroom > size)
					break;
			}
		}
		s_orbis_cached_readpos = readpos; // vk-285-84
	}
}

void MTGS::PrepDataPacket(Command cmd, u32 size)
{
	ForjaFlushMtvuIf(1); // 248 in the app (before s_packet_size: the flush sends a simple packet)
	s_packet_size = size;
	++size; // takes into account our RingCommand QWC.
	GenericStall(size);

	// Command qword: Low word is the command, and the high word is the packet
	// length in SIMDs (128 bits).
	const unsigned int local_WritePos = s_WritePos.load(std::memory_order_relaxed);

	PacketTagType& tag = (PacketTagType&)RingBuffer[local_WritePos];
	tag.command = static_cast<u32>(cmd);
	tag.data[0] = s_packet_size;
	s_packet_startpos = local_WritePos;
	s_packet_writepos = (local_WritePos + 1) & RingBufferMask;
}

// Returns the amount of giftag data processed (in simd128 values).
// Return value is used by VU1's XGKICK instruction to wrap the data
// around VU memory instead of having buffer overflow...
// Parameters:
//  size - size of the packet data, in smd128's
void MTGS::PrepDataPacket(GIF_PATH pathidx, u32 size)
{
	//m_PacketLocker.Acquire();

	PrepDataPacket(static_cast<Command>(pathidx), size);
}

__fi void MTGS::_FinishSimplePacket()
{
	uint future_writepos = (s_WritePos.load(std::memory_order_relaxed) + 1) & RingBufferMask;
	pxAssert(future_writepos != s_ReadPos.load(std::memory_order_acquire));
	s_WritePos.store(future_writepos, std::memory_order_release);

#if !defined(PCSX2_GS_MTGS_PROBE)
	if (IsDevBuild && EmuConfig.GS.SynchronousMTGS) [[unlikely]]
		WaitGS();
	else
#endif
		++s_CopyDataTally;
}

// 248 in the app, "Avisos del VU1 en tandas" (MTGS.h).
u32 MTGS::s_forja_mtvu_pending = 0;
u32 MTGS::s_forja_mtvu_cap = 0;
u64 MTGS::s_forja_mtvu_held = 0;
u64 MTGS::s_forja_mtvu_sends = 0;
u64 MTGS::s_forja_mtvu_why[4] = {};

void MTGS::ForjaFlushMtvu(int why)
{
	const u32 n = s_forja_mtvu_pending;
	if (n == 0)
		return;
	s_forja_mtvu_pending = 0;
	s_forja_mtvu_sends++;
	s_forja_mtvu_why[why & 3]++;
	SendSimplePacket(Command::MTVUGSPacket, static_cast<int>(n), 0, GIF_PATH_1); // data[0]: how many (0 was one)
	s_CopyDataTally += static_cast<int>(n) - 1; // as n commands would have counted (when the GS thread is woken)
}

// 344 in the app, "Cadena sin el EE" (MTGS.h).
void MTGS::ForjaTramo(u32 k, u32 guion0, u32 nguion, u32 weight)
{
	SendSimplePacket(Command::ForjaTramo, static_cast<int>(k), static_cast<int>(guion0), static_cast<int>(nguion));
	s_CopyDataTally += static_cast<int>(weight);
	if (s_CopyDataTally > 0x2000)
		SetEvent();
}

void MTGS::ForjaSuelta(u32 k, u32 seq)
{
	SendSimplePacket(Command::ForjaSuelta, static_cast<int>(k), static_cast<int>(seq), 0);
	SetEvent(); // once a chain: the GS's thread asleep would keep the buffer until something else woke it
}

u32 MTGS::ForjaPos()
{
	return s_WritePos.load(std::memory_order_relaxed);
}

int MTGS::ForjaCompara(u32 pos, u32 held, u32 end, u32 end_held, const ForjaTramos::EntradaGS* g, u32 n, const u32* copia, u32 det[4])
{
	using namespace ForjaTramos;
	u32 gi = 0, gprog = 0, gquads = 0; // the script: its entry, and how much of it is left
	const u8* gd = nullptr;
	bool p3 = false;
	u32 datos = 0; // quadwords not the same
	const auto mal = [&](u32 que, u32 anillo, u32 lista) {
		det[0] = gi;
		det[1] = que;
		det[2] = anillo;
		det[3] = lista;
		return p3 ? 3 : 1;
	};
	const auto entrada = [&] { // the next entry's, once the last one is through
		while (!gprog && !gquads && gi < n)
		{
			const EntradaGS& e = g[gi++];
			if (e.a & GS_DIRECT)
				gquads = e.b, gd = reinterpret_cast<const u8*>(copia + (e.a & ~GS_DIRECT));
			else
				gprog = e.a;
		}
	};
	const auto programas = [&](u32 c) {
		while (c)
		{
			entrada();
			if (!gprog)
				return false;
			const u32 t = std::min(c, gprog);
			c -= t;
			gprog -= t;
		}
		return true;
	};
	u32 quita = held; // the notices held at the first place are from before it
	for (u32 guard = 0; pos != end; guard++)
	{
		if (guard > RingBufferSize)
			return det[0] = pos, 4;
		const PacketTagType& tag = reinterpret_cast<const PacketTagType&>(RingBuffer[pos]);
		pos = (pos + 1) & RingBufferMask;
		switch (static_cast<Command>(tag.command))
		{
			case Command::MTVUGSPacket:
			{
				const u32 c = tag.data[0] ? tag.data[0] : 1u;
				if (c < quita)
					return det[0] = c, 4;
				const u32 q = c - quita;
				quita = 0;
				if (!programas(q))
					return mal(1, q, gquads);
				break;
			}
			case Command::GSPacket:
			{
				if (tag.data[2] == GIF_PATH_3)
				{
					p3 = true;
					break;
				}
				if (static_cast<u32>(tag.data[0]) == ~0u)
					break;
				const u8* d = &gifUnit.gifPath[tag.data[2]].buffer[static_cast<u32>(tag.data[0])];
				for (u32 left = static_cast<u32>(tag.data[1]) / 16; left;)
				{
					entrada();
					if (!gquads)
						return mal(2, left, gprog);
					const u32 q = std::min(left, gquads);
					if (std::memcmp(d, gd, q * 16) != 0)
					{
						for (u32 i = 0; i < q; i++)
						{
							const u32 *a = reinterpret_cast<const u32*>(d + i * 16), *b = reinterpret_cast<const u32*>(gd + i * 16);
							if (std::memcmp(a, b, 16) == 0 || datos++)
								continue;
							u32 w = 0;
							while (a[w] == b[w])
								w++;
							mal(3, a[w], b[w]);
						}
					}
					d += q * 16;
					gd += q * 16;
					left -= q;
					gquads -= q;
				}
				break;
			}
			case Command::GIFPath1:
			case Command::GIFPath2:
			case Command::GIFPath3:
			case Command::VSync:
				pos = (pos + tag.data[0]) & RingBufferMask;
				break;
			default:
				break;
		}
	}
	if (end_held < quita)
		return det[0] = end_held, 4;
	if (!programas(end_held - quita))
		return mal(4, end_held - quita, gquads);
	entrada();
	if (gprog || gquads)
		return mal(5, 0, gprog | (gquads << 16));
	if (datos)
		det[1] = datos;
	return datos ? 2 : 0;
}

void MTGS::SendSimplePacket(Command type, int data0, int data1, int data2)
{
	//ScopedLock locker( m_PacketLocker );

	ForjaFlushMtvuIf(1); // 248 in the app: the held VU1 notices go first
	GenericStall(1);
	PacketTagType& tag = (PacketTagType&)RingBuffer[s_WritePos.load(std::memory_order_relaxed)];

	tag.command = static_cast<u32>(type);
	tag.data[0] = data0;
	tag.data[1] = data1;
	tag.data[2] = data2;

	_FinishSimplePacket();
}

void MTGS::SendSimpleGSPacket(Command type, u32 offset, u32 size, GIF_PATH path)
{
	SendSimplePacket(type, (int)offset, (int)size, (int)path);

#if !defined(PCSX2_GS_MTGS_PROBE)
	if (!IsDevBuild || !EmuConfig.GS.SynchronousMTGS) [[likely]]
#endif
	{
		s_CopyDataTally += size / 16;
		if (s_CopyDataTally > 0x2000)
			SetEvent();
	}
}

void MTGS::SendPointerPacket(Command type, u32 data0, void* data1)
{
	//ScopedLock locker( m_PacketLocker );

	ForjaFlushMtvuIf(1); // 248 in the app
	GenericStall(1);
	PacketTagType& tag = (PacketTagType&)RingBuffer[s_WritePos.load(std::memory_order_relaxed)];

	tag.command = static_cast<u32>(type);
	tag.data[0] = data0;
	tag.pointer = (uptr)data1;

	_FinishSimplePacket();
}

bool MTGS::WaitForOpen()
{
	if (IsOpen())
		return true;

	StartThread();
#if defined(PCSX2_GS_MTGS_PROBE)
	if (!s_thread.Joinable())
		return false;
#endif

	// request open, and kick the thread.
	s_open_flag.store(true, std::memory_order_release);
	s_sem_event.NotifyOfWork();

	// wait for it to finish its stuff
	s_open_or_close_done.Wait();

	// did we succeed?
	const bool result = s_open_flag.load(std::memory_order_acquire);
	if (!result)
		Console.Error("GS failed to open.");

	return result;
}

void MTGS::WaitForClose()
{
	if (!IsOpen())
		return;

	// ask the thread to stop processing work, by clearing the open flag
	s_open_flag.store(false, std::memory_order_release);

	// and kick the thread if it's sleeping
	s_sem_event.NotifyOfWork();

	// and wait for it to finish up..
	s_open_or_close_done.Wait();
}

void MTGS::Freeze(FreezeAction mode, MTGS::FreezeData& data)
{
	pxAssertRel(IsOpen(), "GS thread is open");

	// synchronize regs before loading
	if (mode == FreezeAction::Load)
		WaitGS(true);

	SendPointerPacket(Command::Freeze, (int)mode, &data);
	WaitGS(false);
}

void MTGS::RunOnGSThread(AsyncCallType func)
{
	SendPointerPacket(Command::AsyncCall, 0, new AsyncCallType(std::move(func)));

	// wake the gs thread in case it's sleeping
SetEvent();
}

#if defined(PCSX2_GS_MTGS_PROBE)
void MTGS::SetProbeLifecycle(std::function<bool(u8*)> open, AsyncCallType close)
{
	pxAssertRel(!s_thread.Joinable(), "Set probe callbacks before starting MTGS");
	s_probe_open = std::move(open);
	s_probe_close = std::move(close);
}

void MTGS::PostProbeVsync(const u8* regs, bool registers_written)
{
	pxAssertRel(IsOpen(), "MTGS must be open before posting VSync");
	constexpr u32 qwc = sizeof(RingCmdPacket_Vsync) / 16;
	static_assert(qwc == 17);
	const u32 start = s_WritePos.load(std::memory_order_relaxed);
	PrepDataPacket(Command::VSync, qwc);
	MemCopy_WrappedDest(reinterpret_cast<const u128*>(regs), RingBuffer.m_Ring, s_packet_writepos, RingBufferSize, 15);
	alignas(16) u32 tail[8]{};
	std::memcpy(&tail[0], regs + 0x1000, 4);
	std::memcpy(&tail[1], regs + 0x1010, 4);
	std::memcpy(&tail[2], regs + 0x1080, 8);
	tail[4] = registers_written;
	// (AI-assisted) Verify transport of the complete tail, including the wrapped registers-written flag.
	reinterpret_cast<PacketTagType&>(RingBuffer[s_packet_startpos]).data[1] = ProbeTailChecksum(tail);
	MemCopy_WrappedDest(reinterpret_cast<const u128*>(tail), RingBuffer.m_Ring, s_packet_writepos, RingBufferSize, 2);
	if (start + qwc + 1 >= RingBufferSize)
		s_probe_wrapped_vsyncs++;
	// (AI-assisted) Count before publishing, so a fast consumer cannot decrement before the increment.
	s_QueuedFrameCount.fetch_add(1);
	SendDataPacket();
	SetEvent();
	if (s_QueuedFrameCount.load(std::memory_order_acquire) >= 2)
	{
		s_VsyncSignalListener.store(true, std::memory_order_release);
		s_sem_Vsync.Wait();
	}
}

void MTGS::PostProbeGIF(const u8* data, u32 qwc)
{
	pxAssertRel(IsOpen() && data && qwc > 0 && qwc < RingBufferSize - 1, "Invalid probe GIF packet");
	pxAssertRel(static_cast<void*>(Threading::ThreadHandle::GetForCallingThread()) != static_cast<void*>(s_thread),
		"GIF packets must originate outside the GS worker");
	PrepDataPacket(Command::GIFPath3, qwc);
	reinterpret_cast<PacketTagType&>(RingBuffer[s_packet_startpos]).data[1] =
		ProbeWordChecksum(reinterpret_cast<const u32*>(data), qwc * 4);
	MemCopy_WrappedDest(reinterpret_cast<const u128*>(data), RingBuffer.m_Ring, s_packet_writepos, RingBufferSize, qwc);
	SendDataPacket();
	SetEvent();
}

MTGS::ProbeStats MTGS::GetProbeStats()
{
	return {s_ReadPos.load(std::memory_order_acquire), s_WritePos.load(std::memory_order_acquire),
		s_probe_async_calls, s_probe_vsyncs, s_probe_wrapped_vsyncs,
		s_probe_gif_packets, s_probe_gif_qwc, s_probe_wrapped_gif_packets,
		s_probe_gs_packets, s_probe_gs_bytes, s_probe_gs_blank_packets, s_probe_gs_retired_bytes, s_probe_wrapped_gs_commands,
		s_probe_gs_path_order, {s_probe_gs_path_packets[0], s_probe_gs_path_packets[1], s_probe_gs_path_packets[2]}};
}
#endif

#if !defined(PCSX2_GS_MTGS_PROBE)
// (AI-assisted) These frontend/VM commands are not part of the standalone MTGS diagnostic.
void MTGS::GameChanged()
{
	pxAssertRel(IsOpen(), "MTGS is running");
	RunOnGSThread(GSGameChanged);
}

void MTGS::ApplySettings()
{
	pxAssertRel(IsOpen(), "MTGS is running");

	RunOnGSThread([opts = EmuConfig.GS]() {
		GSUpdateConfig(opts);
	});

	// We need to synchronize the thread when changing any settings when the download mode
	// is unsynchronized, because otherwise we might potentially read in the middle of
	// the GS renderer being reopened.
	if (EmuConfig.GS.HWDownloadMode == GSHardwareDownloadMode::Unsynchronized)
		WaitGS(false, false, false);
}

void MTGS::ResizeDisplayWindow(u32 width, u32 height, float scale)
{
	pxAssertRel(IsOpen(), "MTGS is running");
	RunOnGSThread([width, height, scale]() {
		GSResizeDisplayWindow(width, height, scale);

		// If we're paused, re-present the current frame at the new window size.
		if (VMManager::GetState() == VMState::Paused)
			GSPresentCurrentFrame();
	});
}

void MTGS::UpdateDisplayWindow()
{
	pxAssertRel(IsOpen(), "MTGS is running");
	RunOnGSThread([]() {
		GSUpdateDisplayWindow();

		// If we're paused, re-present the current frame at the new window size.
		if (VMManager::GetState() == VMState::Paused)
		{
			// Hackity hack, on some systems, presenting a single frame isn't enough to actually get it
			// displayed. Two seems to be good enough. Maybe something to do with direct scanout.
			GSPresentCurrentFrame();
			GSPresentCurrentFrame();
		}
	});
}

void MTGS::SetVSyncMode(GSVSyncMode mode, bool allow_present_throttle)
{
	pxAssertRel(IsOpen(), "MTGS is running");

	RunOnGSThread([mode, allow_present_throttle]() { GSSetVSyncMode(mode, allow_present_throttle); });
}

void MTGS::UpdateVSyncMode()
{
	SetVSyncMode(VMManager::GetEffectiveVSyncMode(), VMManager::ShouldAllowPresentThrottle());
}

void MTGS::SetSoftwareRendering(bool software, GSInterlaceMode interlace, bool display_message /* = true */)
{
	pxAssertRel(IsOpen(), "MTGS is running");

	if (display_message)
	{
		Host::AddIconOSDMessage("SwitchRenderer", ICON_FA_WAND_MAGIC_SPARKLES, software ?
			TRANSLATE_STR("GS", "Switching to Software Renderer...") : TRANSLATE_STR("GS", "Switching to Hardware Renderer..."),
			Host::OSD_QUICK_DURATION);
	}

	RunOnGSThread([software, interlace]() {
		GSSetSoftwareRendering(software, interlace);
	});

	// See note in ApplySettings() for reasoning here.
	if (EmuConfig.GS.HWDownloadMode == GSHardwareDownloadMode::Unsynchronized)
		WaitGS(false, false, false);
}

void MTGS::ToggleSoftwareRendering()
{
	// reading from the GS thread.. but should be okay here
	SetSoftwareRendering(GSIsHardwareRenderer(), EmuConfig.GS.InterlaceMode);
}

bool MTGS::SaveMemorySnapshot(u32 window_width, u32 window_height, bool apply_aspect, bool crop_borders,
	u32* width, u32* height, std::vector<u32>* pixels)
{
	bool result = false;
	RunOnGSThread([window_width, window_height, apply_aspect, crop_borders, width, height, pixels, &result]() {
		result = GSSaveSnapshotToMemory(window_width, window_height, apply_aspect, crop_borders, width, height, pixels);
	});
	WaitGS(false, false, false);
	return result;
}

void MTGS::PresentCurrentFrame()
{
	if (s_run_idle_flag.load(std::memory_order_relaxed))
	{
		// If we're running idle, we're going to re-present anyway.
		return;
	}

	RunOnGSThread([]() {
		GSPresentCurrentFrame();
	});
}

void MTGS::SetRunIdle(bool enabled)
{
	// NOTE: Should only be called on the GS thread.
	s_run_idle_flag.store(enabled, std::memory_order_release);
}

#endif
// Used in MTVU mode... MTVU will later complete a real packet
void Gif_AddGSPacketMTVU(GS_Packet& gsPack, GIF_PATH path)
{
#if defined(PCSX2_GS_MTGS_PROBE)
	// (AI-assisted) Unit arbitration may reference this branch, but the probe has no MTVU producer.
	pxFailRel("MTVU packet is unsupported in the GIF unit diagnostic");
#else
#if defined(PCSX2_PS4)
	// 248 in the app, "Avisos del VU1 en tandas" (MTGS.h): held, and sent with the next send, wait or chain end, or at the cap.
	if (MTGS::s_forja_mtvu_cap > 1 && path == GIF_PATH_1)
	{
		MTGS::s_forja_mtvu_held++;
		if (++MTGS::s_forja_mtvu_pending >= MTGS::s_forja_mtvu_cap)
			MTGS::ForjaFlushMtvu(0);
		return;
	}
#endif
	MTGS::SendSimpleGSPacket(MTGS::Command::MTVUGSPacket, 0, 0, path);
#endif
}

void Gif_AddCompletedGSPacket(GS_Packet& gsPack, GIF_PATH path)
{
	//DevCon.WriteLn("Adding Completed Gif Packet [size=%x]", gsPack.size);
	if (COPY_GS_PACKET_TO_MTGS)
	{
		MTGS::PrepDataPacket(path, gsPack.size / 16);
		MemCopy_WrappedDest((u128*)&gifUnit.gifPath[path].buffer[gsPack.offset], MTGS::RingBuffer.m_Ring,
							MTGS::s_packet_writepos, MTGS::RingBufferSize, gsPack.size / 16);
		MTGS::SendDataPacket();
	}
	else
	{
		pxAssertMsg(!gsPack.readAmount, "Gif Unit - gsPack.readAmount only valid for MTVU path 1!");
		gifUnit.gifPath[path].readAmount.fetch_add(gsPack.size);
		MTGS::SendSimpleGSPacket(MTGS::Command::GSPacket, gsPack.offset, gsPack.size, path);
	}
}

void Gif_AddBlankGSPacket(u32 size, GIF_PATH path)
{
	//DevCon.WriteLn("Adding Blank Gif Packet [size=%x]", size);
	gifUnit.gifPath[path].readAmount.fetch_add(size);
	MTGS::SendSimpleGSPacket(MTGS::Command::GSPacket, ~0u, size, path);
}

void Gif_MTGS_Wait(bool isMTVU)
{
#if defined(PCSX2_GS_MTGS_PROBE)
	pxAssertRel(!isMTVU, "MTVU is not available in the GIF diagnostic");
	MTGS::WaitGS(false);
#else
	MTGS::WaitGS(false, true, isMTVU);
#endif
}

// PS5 port (vk-285-124, AI-assisted): the EE thread's wait for room in a GIF path's buffer (Gif_Path::mtgsReadWait),
// until the GS thread has read the path down to `target` bytes still to read (it gives the bytes back packet by
// packet, MainLoop's GSPacket case), instead of WaitGS's drain of the whole ring. In GTA Liberty City Stories with
// Instant DMA the drains came ~23 times a second, ~11 ms each, and left the GS thread with an empty ring until the
// EE thread caught up (GS idle 16%, EE waiting 26%, fps unchanged at ~48). Spins with pause, then yields. Returns
// false (the caller waits the old way) when the ring is empty before the target is reached, which the accounting
// doesn't allow but which must not spin forever, or when flags/gifwaitfull asks for the old wait (live).
// Counted with WaitGS's waits ([threads] ee_waitgs_ms). Needs proper testing.
extern bool OrbisFlag(const char* name);
unsigned long long g_forja_gif_wait_ticks[3] = {};
bool Gif_MTGS_WaitRead(std::atomic<int>& readAmount, s32 extra, s32 target)
{
#if defined(PCSX2_GS_MTGS_PROBE)
	// (AI-assisted) Drain the actual worker before the producer reuses a path region.
	MTGS::WaitGS(false);
	return readAmount.load(std::memory_order_acquire) + extra <= target;
#else
	if (!MTGS::IsOpen() || OrbisFlag("gifwaitfull"))
		return false;
	MTGS::ForjaFlushMtvuIf(2); // 248 in the app
	// As WaitGS: a VU1 kick deferred inside a VIF1 transfer goes out first (the GS thread may be waiting for that
	// program's XGKICK before it reaches this path's packets).
	vu1Thread.FlushKick();
	MTGS::SetEvent();
	const unsigned long long t0 = __builtin_ia32_rdtsc();
	OrbisEEWaitScope orbis_wait;
	bool reached = true;
	for (u32 spin = 0; readAmount.load(std::memory_order_acquire) + extra > target; spin++)
	{
		if (MTGS::s_ReadPos.load(std::memory_order_acquire) == MTGS::s_WritePos.load(std::memory_order_relaxed) &&
			readAmount.load(std::memory_order_acquire) + extra > target)
		{
			reached = false;
			break;
		}
		if (spin < 4096)
			_mm_pause();
		else
			std::this_thread::yield();
	}
	g_orbis_ee_waitgs_ticks += __builtin_ia32_rdtsc() - t0;
	++g_orbis_ee_waitgs_n;
	return reached;
#endif
}
