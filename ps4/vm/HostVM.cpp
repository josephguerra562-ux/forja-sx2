// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+
#include "Host.h"
#include "GS/GS.h"
#include "VMManager.h"
#include "MTGS.h"
#include "Config.h"
#include "BuildVersion.h"
#include "common/Console.h"
#include "common/FileSystem.h"
#include "common/WindowInfo.h"
#include "INISettingsInterface.h"
#include "PerformanceMetrics.h"
#include "GS/Renderers/Vulkan/VKShaderCache.h"
#include "common/Timer.h"
#include "ps4/core/IPUProfilePS4.h"
#include "ps4/core/EEEventProfilePS4.h"
#include "ps4/core/GSProfilePS4.h"
#include "ps4/core/WorkerProfilePS4.h"
#include "SessionStats.h"
#include "ps4/core/ThreadAffinityPS4.h"
#include "R5900.h"
#include "Memory.h"
#include "OrbisEEProf.h" // compilation 110: g_orbis_ee_waiting
#include "ForjaGsPhase.h"
#include "ps4/core/ForjaFlipThread.h" // 154 in the app
#include "ps4/core/TelemetryPS4.h" // 233 in the app: the one-second line for the PC's live dashboard
extern std::atomic<u64> g_forja_disc_reads, g_forja_disc_read_ns, g_forja_disc_read_max_ns; // pcsx2/CDVD/ThreadedFileReader.cpp (156)
extern std::atomic<int> g_forja_disc_usb;
#include <unistd.h>
#include <string>
extern double GetVerticalFrequency(); // pcsx2/GS.h (Counters.cpp): the PS2's refresh at the game's own rate (compilation 77)
#include <mutex>
#include <cstring>
#include <cstdio>
#include <ctime> // the GS dump's name
#include <deque>
#include <future>
#include <pthread.h>
#include <atomic>
#include <algorithm>
#include <functional>
#include <iterator>
#include <cmath>  // 233 in the app
#include <limits> // 233 in the app

// (AI-assisted) CPU work is queued to the thread that owns VMManager and its memory.
static pthread_t s_cpu_thread;
static std::mutex s_queue_mutex;
static std::deque<std::function<void()>> s_cpu_queue;
static std::atomic<bool> s_cpu_queue_pending{false};
static u64 s_cpu_queue_drain_locks = 0; // CPU thread only.
u64 VMHostGetCPUQueueLockCount() { return s_cpu_queue_drain_locks; }
void VMHostSetCPUThread() { s_cpu_thread = pthread_self(); }
void VMHostDrainCPUQueue()
{
	// (AI-assisted) This runs at every EE event. Avoid locking an empty queue;
	// producers and the consumer update the hint while holding the same mutex.
	// Concurrent enqueue near the last pop still needs proper console testing.
	while (s_cpu_queue_pending.load(std::memory_order_acquire))
	{
		std::function<void()> task;
		{
			std::lock_guard lock(s_queue_mutex);
			++s_cpu_queue_drain_locks;
			if (s_cpu_queue.empty())
			{
				s_cpu_queue_pending.store(false, std::memory_order_release);
				break;
			}
			task = std::move(s_cpu_queue.front());
			s_cpu_queue.pop_front();
			s_cpu_queue_pending.store(!s_cpu_queue.empty(), std::memory_order_release);
		}
		task();
	}
}
void VMHostPoll();
extern void ProbeLog(const char*, ...);

// Compilation 106: where the game's code spends the EE's time, to find loops that only wait: 200 times a second a helper thread reads the PS2's
// program counter, which the recompiler writes at the end of each block, into buckets of 16 bytes, and every 1000 samples (~5 s) logs the busiest. A
// race is harmless: a sample off by one block. It runs for everyone so reports bring it too; the marker vm-sin-medidor-ee turns it off, and with the
// marker vm-ee-pc-codigo it also logs the game's instructions around the 3 busiest (never in a report: ReportLogLines keeps only "EE guest PC:").
// Compilation 110: a sample with the EE thread in a wait (the speed limiter, the GS's queue, the VU1; OrbisEEWaitScope) is counted apart. Its PC is wherever
// the EE stopped, often the PS2's own idle loop (00081fc0, EENULL_START): Budokai 3 and Tourist Trophy showed it at 25-29 % of the samples exactly
// when they had time to spare (reports F-5E51 and F-C01D, 2026-11-02). "samples" now counts the working ones only, so its shares are of the EE's work,
// and "EE guest PC: waiting=W of T" says how much was left out. The same thread reads what the GS thread is doing (ForjaGsPhase.h): "GS thread split".
static void* ForjaEePcMeterThread(void*)
{
	PS4ThreadAffinity::PinCurrentThreadToHelpers("ee pc");
	const bool with_code = access("/data/ForjaSX2/vm-ee-pc-codigo", F_OK) == 0;
	// 171 in the app: /data/ForjaSX2/vm-ee-pc-todo also logs every bucket with 2 samples or more in each window ("EE guest PC all:", up to
	// 96), so a whole session maps where the game's code spends the EE (God of War II's is flat: its busiest block ~1-2 %).
	const bool with_all = access("/data/ForjaSX2/vm-ee-pc-todo", F_OK) == 0;
	struct Bucket
	{
		u32 pc;
		u32 count;
	};
	static constexpr u32 kBuckets = 512;
	static constexpr u32 kWindow = 1000;
	static constexpr u32 kShown = 8;
	Bucket buckets[kBuckets] = {};
	u32 samples = 0, dropped = 0, waiting = 0, total = 0;
	u32 gs_phases[ForjaGsPhase::Count] = {};
	for (;;)
	{
		usleep(5000);
		if (VMManager::GetState() != VMState::Running)
			continue;
		const int gs_phase = ForjaGsPhase::now.phase.load(std::memory_order_relaxed);
		gs_phases[(gs_phase >= 0 && gs_phase < ForjaGsPhase::Count) ? gs_phase : ForjaGsPhase::Other]++;
		if (g_orbis_ee_waiting.load(std::memory_order_relaxed) > 0)
			waiting++;
		else
		{
			samples++;
			const u32 pc = cpuRegs.pc & ~15u;
			u32 slot = (pc >> 4) * 2654435761u >> 23; // 512 slots
			u32 tries = 0;
			while (buckets[slot].count != 0 && buckets[slot].pc != pc && tries < 8)
			{
				slot = (slot + 1) % kBuckets;
				tries++;
			}
			if (buckets[slot].count == 0 || buckets[slot].pc == pc)
			{
				buckets[slot].pc = pc;
				buckets[slot].count++;
			}
			else
			{
				dropped++;
			}
		}
		if (++total < kWindow)
			continue;
		if (samples > 0)
		{
			std::partial_sort(std::begin(buckets), std::begin(buckets) + kShown, std::end(buckets), [](const Bucket& a, const Bucket& b) { return a.count > b.count; });
			char line[256];
			int size = std::snprintf(line, sizeof(line), "EE guest PC: samples=%u dropped=%u top=", samples, dropped);
			for (u32 i = 0; i < kShown && buckets[i].count != 0 && size > 0 && size < static_cast<int>(sizeof(line)) - 20; i++)
				size += std::snprintf(line + size, sizeof(line) - size, "%s%08x:%u", i ? "," : "", buckets[i].pc, buckets[i].count);
			ProbeLog("%s\n", line);
			if (with_all) // 171 in the app
			{
				constexpr u32 kAll = 96;
				std::partial_sort(std::begin(buckets), std::begin(buckets) + kAll, std::end(buckets), [](const Bucket& a, const Bucket& b) { return a.count > b.count; });
				char all[1400];
				int used = std::snprintf(all, sizeof(all), "EE guest PC all:");
				for (u32 i = 0; i < kAll && buckets[i].count >= 2 && used > 0 && used < static_cast<int>(sizeof(all)) - 20; i++)
					used += std::snprintf(all + used, sizeof(all) - used, " %08x:%u", buckets[i].pc, buckets[i].count);
				ProbeLog("%s\n", all);
			}
			if (with_code && eeMem)
			{
				for (u32 i = 0; i < 3 && buckets[i].count != 0; i++)
				{
					const u32 address = buckets[i].pc & 0x01FFFFFFu;
					if (address + 32 > Ps2MemSize::MainRam)
						continue;
					const u32* code = reinterpret_cast<const u32*>(eeMem->Main + address);
					ProbeLog("EE guest code %08x: %08x %08x %08x %08x %08x %08x %08x %08x\n", buckets[i].pc, code[0], code[1], code[2], code[3], code[4], code[5], code[6], code[7]);
				}
			}
		}
		ProbeLog("EE guest PC: waiting=%u of %u samples (the EE thread in a wait: speed limiter, GS queue, VU1)\n", waiting, total);
		ProbeLog("GS thread split: samples=%u wait_work=%u wait_vu=%u transfer=%u draw=%u readback=%u vsync=%u other=%u\n", total,
			gs_phases[ForjaGsPhase::WaitWork], gs_phases[ForjaGsPhase::WaitVU], gs_phases[ForjaGsPhase::Transfer], gs_phases[ForjaGsPhase::Draw],
			gs_phases[ForjaGsPhase::Readback], gs_phases[ForjaGsPhase::VSync], gs_phases[ForjaGsPhase::Other]);
		std::memset(buckets, 0, sizeof(buckets));
		std::memset(gs_phases, 0, sizeof(gs_phases));
		samples = dropped = waiting = total = 0;
	}
	return nullptr;
}

static void ForjaStartEePcMeter()
{
	static bool s_started = false;
	if (s_started)
		return;
	s_started = true;
	if (access("/data/ForjaSX2/vm-sin-medidor-ee", F_OK) == 0)
		return;
	pthread_t thread;
	if (pthread_create(&thread, nullptr, ForjaEePcMeterThread, nullptr) == 0)
		pthread_detach(thread);
}
extern void ForjaLogFramePacing(); // compilation 65: ps4/core/GSRendererPS4.cpp, the frame pacing meter
extern bool g_orbis_fg_movie;   // pcsx2/GS/Renderers/Vulkan/GSDeviceVK.cpp: a movie playing (main.cpp sets it)
extern bool g_orbis_fg_engaged; // ...and frame generation generating now
extern bool g_orbis_fg_wanted;
// Compilation 80: the session's scenes and controllers (SessionStats.h): every draw of the GS (GSRendererHW.cpp), and the
// controllers connected (main.cpp, the second pad).
extern std::atomic<u64> g_forja_gs_draws_total;
extern std::atomic<int> g_forja_pads;
// Compilation 82: the EE thread's waits for the GS thread (pcsx2/MTGS.cpp, the PS5 port's counters, in TSC ticks): two
// refreshes already queued (vsyncq), its ring full (stall), a wait for it to empty (waitgs); and the GS thread's own wait for
// work. Only the EE thread writes the first three and only the GS thread the last: a meter's reads, no lock.
extern unsigned long long g_orbis_ee_vsyncq_ticks, g_orbis_ee_stall_ticks, g_orbis_ee_waitgs_ticks, g_orbis_gs_idle_ticks;
extern unsigned long long g_forja_ee_limiter_ticks[3]; // pcsx2/VMManager.cpp (243 in the app)
extern std::atomic<int> g_forja_copia_ab; // pcsx2/MTVU.cpp (258 in the app, "Copia A/B")
extern int g_forja_iop_inline_mode; // pcsx2/x86/iR3000A.cpp (296 in the app, "Escrituras del IOP en línea")
extern u8 g_forja_iop_inline_on;
extern u64 g_forja_vif_inner_codes; // pcsx2/Vif_Transfer.cpp (212 in the app)
extern void OrbisEEStats(u64 out[8]); // pcsx2/MTVU.cpp ([2]: the VU1's programs, Gif_Unit's fast way)
extern unsigned long long g_forja_gif_wait_ticks[3];
// Compilation 85: the GameDB's software draws (GSRendererHW.cpp), the GS thread's waits for their workers and each worker's
// drawing (pcsx2/GS/Renderers/SW/GSRasterizer.cpp, the PS5 port's counters), for the "Software draws" line.
extern unsigned long long g_forja_sw_draws, g_forja_sw_ticks, g_orbis_gs_swsync_ticks, g_orbis_sw_busy_ticks[16];
// Compilation 117: whether they use the generated code (the JIT) and how much of its block it filled
// (pcsx2/GS/Renderers/SW/GSDrawScanline.cpp).
extern std::atomic<bool> g_forja_sw_jit;
extern "C" int ForjaSwJitCodeKB();
// Forja 1.06: what held the last 5 s back (SessionStats.h, ForjaSession::Limit), for UIVM.cpp's HUD.
std::atomic<int> g_forja_limit{0};

namespace BuildVersion
{
	int GitTagHi = 0, GitTagMid = 0, GitTagLo = 1;
}

void Host::CommitBaseSettingChanges()
{
}

void Host::AddOSDMessage(std::string message, float)
{
	Console.WriteLn("OSD: %s", message.c_str());
}

void Host::AddIconOSDMessage(std::string key, const char*, std::string_view message, float)
{
	Console.WriteLn("OSD [%s]: %.*s", key.c_str(), static_cast<int>(message.size()), message.data());
}

void Host::AddKeyedOSDMessage(std::string key, std::string message, float)
{
	Console.WriteLn("OSD [%s]: %s", key.c_str(), message.c_str());
}

void Host::RemoveKeyedOSDMessage(std::string)
{
}

void Host::ClearOSDMessages()
{
}

void Host::ReportInfoAsync(std::string_view, std::string_view)
{
}

extern "C" void forja_guard_mark(const char* reason); // ps4/runtime/ps4_crashlog.cpp (compilation 131)

void Host::ReportErrorAsync(std::string_view title, std::string_view message)
{
	Console.Error("Host Error [%.*s]: %.*s", static_cast<int>(title.size()), title.data(),
		static_cast<int>(message.size()), message.data());
	// Compilation 131: the EE jumped where there is no code and the game stays stopped (Need for Speed Most Wanted, 2026-11-13, the 130:
	// "Jump to unaligned address" 356 s in, after a storm of TLB misses). Nothing closes, so nothing else would tell the guardian.
	if (title.find("R5900 Exception") != std::string_view::npos)
		forja_guard_mark("ee exception");
}

bool Host::RequestResetSettings(bool, bool, bool, bool, bool)
{
	return false;
}

void Host::RequestResizeHostDisplay(s32, s32)
{
}

void Host::RunOnCPUThread(std::function<void()> function, bool block)
{
	if (pthread_equal(pthread_self(), s_cpu_thread))
	{
		function();
		return;
	}
	auto task = std::make_shared<std::packaged_task<void()>>(std::move(function));
	auto done = task->get_future();
	{
		std::lock_guard lock(s_queue_mutex);
		s_cpu_queue.emplace_back([task]() { (*task)(); });
		s_cpu_queue_pending.store(true, std::memory_order_release);
	}
	if (block)
		done.wait();
}
void Host::RunOnGSThread(std::function<void()> function)
{
	MTGS::RunOnGSThread(std::move(function));
}

void Host::RefreshGameListAsync(bool)
{
}

void Host::CancelGameListRefresh()
{
}

void Host::RequestVMShutdown(bool, bool, bool)
{
	VMManager::SetState(VMState::Stopping);
}

void Host::OnVMStarting()
{
	Console.WriteLn("VM starting");
}

void Host::OnVMStarted()
{
	Console.WriteLn("VM started");
}

void Host::OnVMDestroyed()
{
	Console.WriteLn("VM destroyed");
}

void Host::OnVMPaused()
{
}

void Host::OnVMResumed()
{
}

void Host::OnGameChanged(const std::string& title, const std::string&, const std::string&, const std::string&, u32, u32)
{
	Console.WriteLn("Game changed: %s", title.c_str());
}

std::string Host::TranslatePluralToString(const char*, const char* msg, const char*, int count)
{
	// Forja SX2 (compilation 33): no translations, but the message itself, with its count. An empty string made the patch
	// notice say "No cheats or patches ... are found / enabled" while one was on (God of War II, 2026-10-16).
	std::string text(msg ? msg : "");
	for (size_t pos = text.find("%n"); pos != std::string::npos; pos = text.find("%n", pos))
		text.replace(pos, 2, std::to_string(count));
	return text;
}

bool Host::InBatchMode()
{
	return false;
}

bool Host::InNoGUIMode()
{
	return true;
}

void Host::OpenURL(const std::string_view)
{
}

bool Host::CopyTextToClipboard(const std::string_view)
{
	return false;
}

std::string Host::GetTextFromClipboard()
{
	return "";
}

std::optional<WindowInfo> Host::AcquireRenderWindow(bool)
{
	WindowInfo info{};
	info.type = WindowInfo::Type::Surfaceless;
	info.surface_width = 1920;
	info.surface_height = 1080;
	info.surface_refresh_rate = 60.0f;
	return info;
}

void Host::ReleaseRenderWindow()
{
}

void Host::BeginPresentFrame()
{
}

bool Host::IsFullscreen()
{
	return false;
}

void Host::SetFullscreen(bool)
{
}

void Host::SetDefaultUISettings(SettingsInterface&)
{
}

std::unique_ptr<ProgressCallback> Host::CreateHostProgressCallback()
{
	return nullptr;
}

int Host::LocaleSensitiveCompare(std::string_view lhs, std::string_view rhs)
{
	if (lhs < rhs)
		return -1;
	if (lhs > rhs)
		return 1;
	return 0;
}

void Host::LoadSettings(SettingsInterface& si, std::unique_lock<std::mutex>&)
{
	// No persistent settings storage on PS4; use defaults.
}

// 233 in the app: Forja SX2 en vivo (herramientas/en_vivo on the PC). PerformanceMetrics recomputes its values every ~0.5 s and the
// "Performance:" line copies only the last half second every 5 s; this adds up every half second, weighted by its length, and
// once a second sends their means, the flips (images on the screen, generated frames too) and whether frames are being generated
// as one short telemetry line. Only while the telemetry is connected to the PC: without /data/ForjaSX2/telemetry.conf (the
// players) or with the PC's server closed, nothing is added up nor sent.
static void ForjaTelemetryLive(Common::Timer::Value now, Common::Timer::Value first_update)
{
	enum { kHz, kSpeed, kFps, kFrameMs, kEe, kEeMs, kVu1, kVu1Ms, kGs, kGsMs, kGpu, kGpuMs, kCount };
	static Common::Timer::Value start = 0, previous = 0;
	static double sum[kCount] = {}, weight[kCount] = {};
	static double frame_max = 0.0;
	static std::uint64_t flips_at_start = 0, ns_at_start = 0;
	if (!PS4Telemetry::IsConnected())
	{
		start = 0;
		return;
	}
	if (start == 0)
	{
		start = previous = now;
		std::fill(std::begin(sum), std::end(sum), 0.0);
		std::fill(std::begin(weight), std::end(weight), 0.0);
		frame_max = 0.0;
		flips_at_start = ForjaFlipThread::flips.load(std::memory_order_relaxed);
		ns_at_start = ForjaFlipThread::ns.load(std::memory_order_relaxed);
		return;
	}
	const double dt = Common::Timer::ConvertValueToSeconds(now - previous);
	previous = now;
	const double values[kCount] = {PerformanceMetrics::GetFPS(), PerformanceMetrics::GetSpeed(), PerformanceMetrics::GetInternalFPS(),
		PerformanceMetrics::GetAverageFrameTime(), PerformanceMetrics::GetCPUThreadUsage(), PerformanceMetrics::GetCPUThreadAverageTime(),
		PerformanceMetrics::GetVUThreadUsage(), PerformanceMetrics::GetVUThreadAverageTime(), PerformanceMetrics::GetGSThreadUsage(),
		PerformanceMetrics::GetGSThreadAverageTime(), PerformanceMetrics::GetGPUUsage(), PerformanceMetrics::GetGPUAverageTime()};
	for (int i = 0; i < kCount; i++)
	{
		if (std::isfinite(values[i]) && dt > 0.0)
		{
			sum[i] += values[i] * dt;
			weight[i] += dt;
		}
	}
	const double frame_max_now = PerformanceMetrics::GetMaximumFrameTime();
	if (std::isfinite(frame_max_now))
		frame_max = std::max(frame_max, frame_max_now);
	const double secs = Common::Timer::ConvertValueToSeconds(now - start);
	if (secs < 0.95)
		return;
	const auto mean = [&](int i) { return weight[i] > 0.0 ? sum[i] / weight[i] : std::numeric_limits<double>::quiet_NaN(); };
	const std::uint64_t flips = ForjaFlipThread::flips.load(std::memory_order_relaxed);
	const std::uint64_t flip_ns = ForjaFlipThread::ns.load(std::memory_order_relaxed);
	const std::uint64_t d_flips = flips - flips_at_start;
	PS4Telemetry::LiveSample sample;
	sample.seconds = Common::Timer::ConvertValueToSeconds(now - first_update);
	sample.ps2_hz = mean(kHz);
	sample.speed_pct = mean(kSpeed);
	sample.game_fps = mean(kFps);
	sample.frame_ms = mean(kFrameMs);
	sample.frame_max_ms = frame_max;
	sample.ee_pct = mean(kEe);
	sample.ee_ms = mean(kEeMs);
	sample.vu1_pct = mean(kVu1);
	sample.vu1_ms = mean(kVu1Ms);
	sample.gs_pct = mean(kGs);
	sample.gs_ms = mean(kGsMs);
	sample.gpu_pct = mean(kGpu);
	sample.gpu_ms = mean(kGpuMs);
	sample.images_per_s = static_cast<double>(d_flips) / secs;
	sample.flip_ms = d_flips ? static_cast<double>(flip_ns - ns_at_start) / static_cast<double>(d_flips) / 1e6 : 0.0;
	sample.generating = g_orbis_fg_wanted && g_orbis_fg_engaged ? 1 : 0;
	sample.limit = ForjaSession::LimitName(ForjaSession::ClassifyLimit(sample.speed_pct, sample.ee_pct, sample.vu1_pct, sample.gs_pct,
		sample.gpu_pct));
	PS4Telemetry::Live(sample);
	start = now;
	std::fill(std::begin(sum), std::end(sum), 0.0);
	std::fill(std::begin(weight), std::end(weight), 0.0);
	frame_max = 0.0;
	flips_at_start = flips;
	ns_at_start = flip_ns;
}

// "GS en la gráfica": a GS dump of the frames being played (ps4/vm/CaptureVM.cpp writes it uncompressed), for the PC's bench. The marker
// /data/ForjaSX2/vm-gs-volcado (looked at every 5 s, here on the GS thread) queues one when it appears: as many PS2 refreshes as the number
// written inside it (2-600; empty: 30, ~10 of Shadow's frames at 20 FPS), into /data/ForjaSX2/logs/gs-volcado-<serial>-<time>.gs plus a
// .png of the picture. Another one only after the marker is taken away and put back. Writing it slows the game while it lasts (~1 s).
static void ForjaGsDumpMarker()
{
	static bool s_done = false;
	FILE* marker = std::fopen("/data/ForjaSX2/vm-gs-volcado", "r");
	if (!marker)
	{
		s_done = false;
		return;
	}
	int refreshes = 0;
	if (std::fscanf(marker, "%d", &refreshes) != 1)
		refreshes = 30;
	std::fclose(marker);
	if (s_done)
		return;
	s_done = true;
	refreshes = std::clamp(refreshes, 2, 600);
	char path[256];
	std::snprintf(path, sizeof(path), "/data/ForjaSX2/logs/gs-volcado-%s-%lld.png", VMManager::GetDiscSerial().c_str(),
		static_cast<long long>(time(nullptr)));
	GSQueueSnapshot(path, static_cast<u32>(refreshes));
	ProbeLog("GS dump (vm-gs-volcado): %d refreshes queued into %.*s.gs\n", refreshes, static_cast<int>(std::strlen(path)) - 4, path);
}

// "GS en la gráfica" meter (pcsx2/ForjaGsTime.h). The marker /data/ForjaSX2/vm-gs-grafica is looked at here, every 5 s on the GS thread (this
// callback's thread, the meter's one writer), so it can be put or taken while playing; the first window after it is put is not logged (it
// started in the middle). Four lines a window, everything per PS2 refresh (Performance's GS_ms is per refresh too); the reader is
// herramientas/gs_en_la_grafica.py:
// - "GS GPU time": the GS thread's wall time split into parts with no overlap (they add up to one refresh); the meter's own cost is about
//   transitions_per_refresh x rdtsc_ticks.
// - "GS GPU work": the GS's draws by primitive class, vertices, primitives, the pixels their boxes cover, what reached Vulkan and its hazards.
// - "GS GPU textures": texture reads by who asked and by GS format (calls/thousands of texels/ms), the uploads and the hashing.
// - "GS GPU memory": transfers EE -> GS, GS -> GS, GS -> EE, clears, and the readbacks of the GPU's copy with what asked for them.
static void ForjaLogGsTime(double interval)
{
	using namespace ForjaGsTime;
	static bool s_first = true;
	static uint64_t s_rdtsc_ticks = 0;
	const bool want = access("/data/ForjaSX2/vm-gs-grafica", F_OK) == 0;
	auto clear = [](uint64_t now) {
		const bool on = st.on;
		const int cur = st.cur;
		const pthread_t gs = st.gs_thread;
		st = State{};
		st.on = on;
		st.cur = cur;
		st.gs_thread = gs;
		st.last = now;
	};
	if (!want)
	{
		if (st.on)
		{
			st.on = false;
			ProbeLog("GS GPU meter: off (no marker vm-gs-grafica)\n");
		}
		return;
	}
	const uint64_t now = __builtin_ia32_rdtsc();
	if (!st.on)
	{
		// What one clock read costs, to take the meter's own cost out.
		uint64_t best = ~0ull;
		for (int i = 0; i < 64; i++)
		{
			const uint64_t a = __builtin_ia32_rdtsc();
			const uint64_t b = __builtin_ia32_rdtsc();
			best = std::min<uint64_t>(best, b - a);
		}
		s_rdtsc_ticks = best;
		st.gs_thread = pthread_self();
		st.cur = Other;
		clear(now);
		st.on = true;
		s_first = true;
		ProbeLog("GS GPU meter: on (marker vm-gs-grafica), rdtsc_ticks=%llu\n", static_cast<unsigned long long>(s_rdtsc_ticks));
		return;
	}
	st.ticks[st.cur] += now - st.last;
	st.last = now;
	uint64_t total = 0;
	for (int i = 0; i < Count; i++)
		total += st.ticks[i];
	const double refreshes = interval * PerformanceMetrics::GetFPS();
	if (s_first || interval <= 0.0 || refreshes < 1.0 || total == 0)
	{
		s_first = false;
		clear(now);
		return;
	}
	const double tsc_hz = static_cast<double>(total) / interval;
	const double ms = 1000.0 / tsc_hz / refreshes; // ticks -> ms per refresh
	const double per = 1.0 / refreshes;
	char line[2048];
	int n = std::snprintf(line, sizeof(line), "GS GPU time: interval=%.3f refreshes=%.1f tsc_mhz=%.1f transitions_per_refresh=%.0f rdtsc_ticks=%llu "
		"gpu_ms=%.2f ms_per_refresh", interval, refreshes, tsc_hz / 1e6, static_cast<double>(st.transitions) * per,
		static_cast<unsigned long long>(s_rdtsc_ticks), static_cast<double>(PerformanceMetrics::GetGPUAverageTime()));
	for (int i = 0; i < Count && n > 0 && n < static_cast<int>(sizeof(line)) - 40; i++)
		n += std::snprintf(line + n, sizeof(line) - n, " %s=%.3f", kPartNames[i], static_cast<double>(st.ticks[i]) * ms);
	ProbeLog("%s\n", line);

	ProbeLog("GS GPU work: per_refresh draws_point=%.1f draws_line=%.1f draws_tri=%.1f draws_sprite=%.1f vertices=%.0f indices=%.0f "
		"prims_point=%.0f prims_line=%.0f prims_tri=%.0f prims_sprite=%.0f area_kpx=%.1f area_tex_kpx=%.1f tex_from_target=%.1f sources_new=%.2f "
		"clut_loads=%.1f gpu_draws=%.1f gpu_textured=%.1f gpu_blend=%.1f gpu_ztest=%.1f gpu_one_barrier=%.1f gpu_full_barrier=%.1f "
		"gpu_feedback=%.1f gpu_area_kpx=%.1f gif_kb_p1=%.1f gif_kb_p2=%.1f gif_kb_p3=%.1f gif_kb_ring=%.1f gif_packets=%.0f\n",
		st.draws[0] * per, st.draws[1] * per, st.draws[2] * per, st.draws[3] * per,
		(st.vertices[0] + st.vertices[1] + st.vertices[2] + st.vertices[3]) * per, (st.indices[0] + st.indices[1] + st.indices[2] + st.indices[3]) * per,
		st.prims[0] * per, st.prims[1] * per, st.prims[2] * per, st.prims[3] * per, st.area_px * per / 1e3, st.area_tex_px * per / 1e3,
		st.tex_from_target * per, st.sources_new * per, st.clut_loads * per, st.gpu_draws * per, st.gpu_textured * per, st.gpu_blend * per,
		st.gpu_ztest * per, st.gpu_one_barrier * per, st.gpu_full_barrier * per, st.gpu_feedback * per, st.gpu_area_px * per / 1e3,
		st.gif_bytes[0] * per / 1024.0, st.gif_bytes[1] * per / 1024.0, st.gif_bytes[2] * per / 1024.0, st.gif_bytes[3] * per / 1024.0,
		(st.gif_packets[0] + st.gif_packets[1] + st.gif_packets[2] + st.gif_packets[3]) * per);

	auto amount = [&](const Amount& a, double unit) {
		static char text[8][64];
		static int next = 0;
		char* t = text[next++ & 7];
		std::snprintf(t, 64, "%.2f/%.2f/%.3f", a.calls * per, a.units * per / unit, a.ticks * ms);
		return t;
	};
	n = std::snprintf(line, sizeof(line), "GS GPU textures: per_refresh (calls/thousands/ms) read_source=%s read_hash=%s read_target=%s "
		"read_merged=%s upload_kb=%s hash_kb=%s formats=", amount(st.tex_kind[KindSource], 1e3), amount(st.tex_kind[KindHash], 1e3),
		amount(st.tex_kind[KindTarget], 1e3), amount(st.tex_kind[KindMerged], 1e3), amount(st.upload, 1024.0),
		amount(st.hash, 1024.0));
	{
		// The formats with the most time first (up to 16): psm in hex, "p" = indices for a palette on the GPU.
		int order[128];
		int count = 0;
		for (int i = 0; i < 128; i++)
			if (st.tex_format[i].calls)
				order[count++] = i;
		std::sort(order, order + count, [](int a, int b) { return st.tex_format[a].ticks > st.tex_format[b].ticks; });
		for (int i = 0; i < count && i < 16 && n > 0 && n < static_cast<int>(sizeof(line)) - 64; i++)
		{
			const Amount& a = st.tex_format[order[i]];
			n += std::snprintf(line + n, sizeof(line) - n, "%s%02x%s:%.2f/%.2f/%.3f", i ? "," : "", order[i] >> 1, (order[i] & 1) ? "p" : "",
				a.calls * per, a.units * per / 1e3, a.ticks * ms);
		}
	}
	ProbeLog("%s\n", line);

	n = std::snprintf(line, sizeof(line), "GS GPU memory: per_refresh (calls/KB or kpx/ms) host_to_local=");
	{
		Amount all = {};
		for (const Amount& a : st.write_format)
		{
			all.calls += a.calls;
			all.units += a.units;
			all.ticks += a.ticks;
		}
		n += std::snprintf(line + n, sizeof(line) - n, "%s local_to_local=%s local_to_host=%s clear_kpx=%s readbacks=%.2f/%.1f readback_ms=%.3f causes=",
			amount(all, 1024.0), amount(st.move, 1024.0), amount(st.read_mem, 1024.0), amount(st.clear, 1e3), st.readback.calls * per,
			st.readback.units * per / 1024.0, static_cast<double>(st.ticks[Readback]) * ms);
		bool any = false;
		for (int i = 0; i < Count && n > 0 && n < static_cast<int>(sizeof(line)) - 48; i++)
			if (st.readback_cause[i])
			{
				n += std::snprintf(line + n, sizeof(line) - n, "%s%s:%.2f", any ? "," : "", kPartNames[i], st.readback_cause[i] * per);
				any = true;
			}
		if (!any && n > 0 && n < static_cast<int>(sizeof(line)) - 8)
			n += std::snprintf(line + n, sizeof(line) - n, "none");
		n += (n > 0 && n < static_cast<int>(sizeof(line)) - 16) ? std::snprintf(line + n, sizeof(line) - n, " write_formats=") : 0;
		any = false;
		for (int i = 0; i < 64 && n > 0 && n < static_cast<int>(sizeof(line)) - 48; i++)
			if (st.write_format[i].calls)
			{
				n += std::snprintf(line + n, sizeof(line) - n, "%s%02x:%.2f/%.1f", any ? "," : "", i, st.write_format[i].calls * per,
					st.write_format[i].units * per / 1024.0);
				any = true;
			}
	}
	ProbeLog("%s\n", line);
	clear(now);
}

void Host::OnPerformanceMetricsUpdated()
{
	// (AI-assisted) This callback runs on the GS thread, which owns these metrics.
	// Reading them from the CPU heartbeat would introduce unsynchronized access.
	static Common::Timer::Value first_update = Common::Timer::GetCurrentValue();
	static Common::Timer::Value last_log = 0;
	const auto now = Common::Timer::GetCurrentValue();
	ForjaTelemetryLive(now, first_update); // 233 in the app: only with the telemetry connected
	// Forja SX2: keep the Vulkan pipeline cache on disk while playing (every 30 s, only when it changed),
	// so closing the app from the PS button does not throw away the compiled effects.
	static Common::Timer::Value last_cache_save = now;
	if (Common::Timer::ConvertValueToSeconds(now - last_cache_save) >= 30.0)
	{
		last_cache_save = now;
		if (g_vulkan_shader_cache)
			g_vulkan_shader_cache->FlushPipelineCacheInBackground();
	}
	ForjaStartEePcMeter();
	if (last_log != 0 && Common::Timer::ConvertValueToSeconds(now - last_log) < 5.0)
		return;
	const double profile_interval = last_log ? Common::Timer::ConvertValueToSeconds(now - last_log) : 0.0;
	last_log = now;
	const auto fps_method = PerformanceMetrics::GetInternalFPSMethod();
	const char* method = fps_method == PerformanceMetrics::InternalFPSMethod::GSPrivilegedRegister ? "GS-reg" :
		fps_method == PerformanceMetrics::InternalFPSMethod::DISPFBBlit ? "FB-blit" : "unavailable";
	const double ee_usage = PerformanceMetrics::GetCPUThreadUsage();
	const double gs_usage = PerformanceMetrics::GetGSThreadUsage();
	const double vu_usage = PerformanceMetrics::GetVUThreadUsage();
	const float gpu_ms = PerformanceMetrics::GetGPUAverageTime();
	// Forja 1.06: what held these 5 s back (ForjaSession::ClassifyLimit), and the window for the session's summary.
	const int limit = ForjaSession::ClassifyLimit(PerformanceMetrics::GetSpeed(), ee_usage, vu_usage, gs_usage,
		PerformanceMetrics::GetGPUUsage());
	g_forja_limit.store(limit, std::memory_order_relaxed);
	// Compilation 80: the GS's draws in these 5 s, for the scene.
	static u64 last_draws = 0;
	const u64 draws = g_forja_gs_draws_total.load(std::memory_order_relaxed);
	const double draws_per_s = profile_interval > 0.0 ? static_cast<double>(draws - last_draws) / profile_interval : 0.0;
	last_draws = draws;
	if (profile_interval > 0.0)
	{
		// Compilation 77: the limiting part's time per PS2 refresh against a refresh at the game's own rate (the summary's "cuánto
		// más barato").
		const double hz = GetVerticalFrequency();
		const double budget_ms = hz > 20.0 && hz < 100.0 ? 1000.0 / hz : 0.0;
		const double limit_ms = limit == ForjaSession::LimitEE ? PerformanceMetrics::GetCPUThreadAverageTime() :
		                        limit == ForjaSession::LimitVU1 ? PerformanceMetrics::GetVUThreadAverageTime() :
		                        limit == ForjaSession::LimitGS  ? PerformanceMetrics::GetGSThreadAverageTime() :
		                        limit == ForjaSession::LimitGPU ? static_cast<double>(gpu_ms) : 0.0;
		ForjaSession::Window window;
		window.speed = PerformanceMetrics::GetSpeed();
		window.fps = PerformanceMetrics::GetInternalFPS();
		window.limit = limit;
		window.movie = g_orbis_fg_movie;
		// Compilation 106: only while it's on. The flag stayed up after turning it off, and Guitar Hero III's summary said "generated 100 % of the time".
		window.fg_generating = g_orbis_fg_wanted && g_orbis_fg_engaged;
		window.limit_ms = limit_ms;
		window.budget_ms = budget_ms;
		// Compilation 80: the scene (game, menu, movie, load), the controllers, and whether a second part was at its limit too:
		// Guitar Hero's EE at 99 % and GS at 93 % (2026-10-23) said only "EE".
		window.scene = ForjaSession::ClassifyScene(g_orbis_fg_movie, PerformanceMetrics::GetFPS(), window.fps, draws_per_s, vu_usage);
		window.pads = g_forja_pads.load(std::memory_order_relaxed);
		double usages[] = {ee_usage, vu_usage, gs_usage, PerformanceMetrics::GetGPUUsage()};
		std::sort(std::begin(usages), std::end(usages), std::greater<double>());
		window.two_at_limit = window.speed < 97.0 && usages[1] >= 80.0 && usages[0] - usages[1] <= 10.0;
		ForjaSession::AddWindow(window);
	}
	ProbeLog("Performance: seconds=%.1f PS2_Hz=%.2f Speed_pct=%.2f Game_FPS=%.2f FPS_method=%s "
		"Frame_ms=%.2f Frame_max_ms=%.2f EE_pct=%.2f EE_ms=%.2f GS_pct=%.2f GS_ms=%.2f "
		"VU1_pct=%.2f VU1_ms=%.2f CPU_timing=%s CPU_clock=owner_sampled_100ms GPU_pct=%.2f GPU_ms=%.2f GPU_timing=%s Limit=%s\n",
		Common::Timer::ConvertValueToSeconds(now - first_update), PerformanceMetrics::GetFPS(),
		PerformanceMetrics::GetSpeed(), PerformanceMetrics::GetInternalFPS(), method,
		PerformanceMetrics::GetAverageFrameTime(), PerformanceMetrics::GetMaximumFrameTime(),
		ee_usage, PerformanceMetrics::GetCPUThreadAverageTime(), gs_usage, PerformanceMetrics::GetGSThreadAverageTime(),
		vu_usage, PerformanceMetrics::GetVUThreadAverageTime(),
		(ee_usage + gs_usage + vu_usage > 0.0) ? "samples" : "no_samples",
		PerformanceMetrics::GetGPUUsage(), gpu_ms, gpu_ms > 0.0f ? "samples" : "no_samples", ForjaSession::LimitName(limit));
	// Compilation 82: how long the EE waited for the GS each PS2 refresh. Guitar Hero III's songs (2026-10-24) had the EE and the GS
	// at ~50 ms a refresh in every window, rising and falling together (44.9/47.8, 52.0/50.5, 31.1/32.4): the EE may be
	// waiting for the GS, not working, and "Limit=EE" would then point at the wrong part.
	{
		static unsigned long long last[4] = {};
		const unsigned long long now_ticks[4] = {g_orbis_ee_vsyncq_ticks, g_orbis_ee_stall_ticks, g_orbis_ee_waitgs_ticks,
			g_orbis_gs_idle_ticks};
		double ms[4] = {};
		const double refreshes = profile_interval * PerformanceMetrics::GetFPS();
		for (int i = 0; i < 4; i++)
		{
			const unsigned long long delta = now_ticks[i] >= last[i] ? now_ticks[i] - last[i] : 0;
			last[i] = now_ticks[i];
			ms[i] = refreshes > 0.0 ? static_cast<double>(delta) / 1600000.0 / refreshes : 0.0; // the PS4's TSC runs at ~1.6 GHz
		}
		if (profile_interval > 0.0)
			ProbeLog("EE waits for the GS: per_refresh_ms total=%.2f vsync_queue=%.2f ring_full=%.2f wait_gs=%.2f of EE_ms=%.2f; "
					 "GS idle per_refresh_ms=%.2f of GS_ms=%.2f\n",
				ms[0] + ms[1] + ms[2], ms[0], ms[1], ms[2], PerformanceMetrics::GetCPUThreadAverageTime(), ms[3],
				PerformanceMetrics::GetGSThreadAverageTime());
		// 243 in the app: the EE's CPU time without what it does inside the limiter (pcsx2/VMManager.cpp: "Código listo" and the spin,
		// which only fill time it would otherwise sleep), and how long it slept there, per PS2 refresh.
		{
			static unsigned long long last_lim[3] = {};
			double lim[3] = {};
			for (int i = 0; i < 3; i++)
			{
				const unsigned long long v = g_forja_ee_limiter_ticks[i];
				lim[i] = refreshes > 0.0 && v >= last_lim[i] ? static_cast<double>(v - last_lim[i]) / 1600000.0 / refreshes : 0.0;
				last_lim[i] = v;
			}
			const double ee_ms = PerformanceMetrics::GetCPUThreadAverageTime();
			if (profile_interval > 0.0)
				ProbeLog("EE without the limiter (243): per_refresh_ms EE_work=%.2f of EE_ms=%.2f; code_ahead=%.2f spin=%.2f sleep=%.2f\n",
					std::max(0.0, ee_ms - lim[0] - lim[1]), ee_ms, lim[0], lim[1], lim[2]);
		}
		// 258 in the app, "Copia A/B" (261: the chain's DIRECTs; B from the copy through the VU thread with "Avisos a tiempo", A sent whole;
		// 262: "Recorrido con anticipo", B with the prefetch; 264: "Recorrido rápido", B with the fast loop, A without): this window's side,
		// with the VIF1 codes and the VU1 programs it ran (the windows differ in load), then the other side for the next.
		{
			static u64 s_ab_codes = 0, s_ab_progs = 0;
			u64 st[8];
			OrbisEEStats(st);
			const u64 codes = g_forja_vif_inner_codes, progs = st[2];
			const int ab = g_forja_copia_ab.load(std::memory_order_relaxed);
			if (ab >= 0 && profile_interval > 0.0)
			{
				ProbeLog("VIF1 copy A/B (264): side=%c codes=%llu programs=%llu\n", ab ? 'B' : 'A',
					static_cast<unsigned long long>(codes - s_ab_codes), static_cast<unsigned long long>(progs - s_ab_progs));
				g_forja_copia_ab.store(ab ^ 1, std::memory_order_relaxed);
			}
			s_ab_codes = codes;
			s_ab_progs = progs;
		}
		// 296 in the app, "Escrituras del IOP en línea" A/B: this window's side (B inline, A the call), then the other one.
		if (g_forja_iop_inline_mode == 2 && profile_interval > 0.0)
		{
			ProbeLog("IOP stores A/B (296): side=%c\n", g_forja_iop_inline_on ? 'B' : 'A');
			g_forja_iop_inline_on ^= 1;
		}
		// 154 in the app: the time inside the VideoOut flip call (ac_ps4_submit_flip: sceGnmSubmitAndFlipCommandBuffers, which returns
		// once the GPU reaches the flip) per flip, in the GS thread (the old way) or in its own thread ("Flip en su propio hilo",
		// ForjaFlipThread.h), and the GS thread's waits for room in that thread's queue.
		{
			static std::uint64_t last_flips = 0, last_ns = 0, last_threaded = 0, last_room = 0, last_room_ns = 0;
			const std::uint64_t flips = ForjaFlipThread::flips.load(std::memory_order_relaxed);
			const std::uint64_t flip_ns = ForjaFlipThread::ns.load(std::memory_order_relaxed);
			const std::uint64_t threaded = ForjaFlipThread::threaded.load(std::memory_order_relaxed);
			const std::uint64_t room = ForjaFlipThread::room_waits.load(std::memory_order_relaxed);
			const std::uint64_t room_ns = ForjaFlipThread::room_wait_ns.load(std::memory_order_relaxed);
			const std::uint64_t d_flips = flips - last_flips, d_ns = flip_ns - last_ns, d_threaded = threaded - last_threaded;
			const std::uint64_t d_room = room - last_room, d_room_ns = room_ns - last_room_ns;
			last_flips = flips;
			last_ns = flip_ns;
			last_threaded = threaded;
			last_room = room;
			last_room_ns = room_ns;
			const std::uint64_t longest = ForjaFlipThread::max_ns.exchange(0, std::memory_order_relaxed);
			const std::uint32_t queue_max = ForjaFlipThread::queue_max.exchange(0, std::memory_order_relaxed);
			// 156 in the app: the disc reader's reads in these seconds (pcsx2/CDVD/ThreadedFileReader.cpp), and where the image is.
			{
				static std::uint64_t last_reads = 0, last_read_ns = 0;
				const std::uint64_t reads = g_forja_disc_reads.load(std::memory_order_relaxed);
				const std::uint64_t read_ns = g_forja_disc_read_ns.load(std::memory_order_relaxed);
				const std::uint64_t d_reads = reads - last_reads, d_read_ns = read_ns - last_read_ns;
				last_reads = reads;
				last_read_ns = read_ns;
				const std::uint64_t read_longest = g_forja_disc_read_max_ns.exchange(0, std::memory_order_relaxed);
				const int usb = g_forja_disc_usb.load(std::memory_order_relaxed);
				if (d_reads > 0 && profile_interval > 0.0)
					ProbeLog("Disc reads (156 in the app): %llu reads, %.2f ms each (longest %.1f), %.0f %% of the reader's time; the image %s\n",
						static_cast<unsigned long long>(d_reads), static_cast<double>(d_read_ns) / 1e6 / static_cast<double>(d_reads),
						static_cast<double>(read_longest) / 1e6, static_cast<double>(d_read_ns) / 1e7 / profile_interval,
						usb == 1 ? "on a USB drive" : usb == 0 ? "inside the PS4" : "?");
			}
			{
				// 223 in the app, "Generado de una vez": generated frames presented once and held on screen by the flip thread.
				static std::uint64_t last_holds = 0, last_hold_refreshes = 0, last_hold_ns = 0, last_hold_missed = 0;
				const std::uint64_t holds = ForjaFlipThread::holds.load(std::memory_order_relaxed);
				const std::uint64_t hold_refreshes = ForjaFlipThread::hold_refreshes.load(std::memory_order_relaxed);
				const std::uint64_t hold_ns = ForjaFlipThread::hold_ns.load(std::memory_order_relaxed);
				const std::uint64_t hold_missed = ForjaFlipThread::hold_missed.load(std::memory_order_relaxed);
				const std::uint64_t d_holds = holds - last_holds, d_missed = hold_missed - last_hold_missed;
				if ((d_holds > 0 || d_missed > 0) && profile_interval > 0.0)
					ProbeLog("GS flip (223 in the app): %llu generated frames presented once and held %.2f refreshes each by the flip thread "
							 "(%.1f ms before the next flip each); %llu not seen on screen in 200 ms; flip time not believed %llu times in all\n",
						static_cast<unsigned long long>(d_holds),
						d_holds ? static_cast<double>(hold_refreshes - last_hold_refreshes) / static_cast<double>(d_holds) : 0.0,
						d_holds ? static_cast<double>(hold_ns - last_hold_ns) / 1e6 / static_cast<double>(d_holds) : 0.0,
						static_cast<unsigned long long>(d_missed),
						static_cast<unsigned long long>(ForjaFlipThread::hold_ptime_odd.load(std::memory_order_relaxed)));
				last_holds = holds;
				last_hold_refreshes = hold_refreshes;
				last_hold_ns = hold_ns;
				last_hold_missed = hold_missed;
			}
			if (d_flips > 0 && profile_interval > 0.0)
				ProbeLog("GS flip (154 in the app): %llu flips, %.2f ms each inside the flip call (longest %.2f), %llu in its own thread; "
						 "the GS waited for room %llu times (%.2f ms); queue up to %u\n",
					static_cast<unsigned long long>(d_flips), static_cast<double>(d_ns) / 1e6 / static_cast<double>(d_flips),
					static_cast<double>(longest) / 1e6, static_cast<unsigned long long>(d_threaded), static_cast<unsigned long long>(d_room),
					static_cast<double>(d_room_ns) / 1e6, queue_max);
		}
		// Compilation 100: which GIF path's buffer the EE waits on.
		static unsigned long long last_path[3] = {};
		double path_ms[3] = {};
		for (int i = 0; i < 3; i++)
		{
			const unsigned long long now_path = g_forja_gif_wait_ticks[i];
			path_ms[i] = refreshes > 0.0 ? static_cast<double>(now_path - last_path[i]) / 1600000.0 / refreshes : 0.0;
			last_path[i] = now_path;
		}
		if (profile_interval > 0.0)
			ProbeLog("EE waits for GIF room: per_refresh_ms path1=%.2f path2=%.2f path3=%.2f\n", path_ms[0], path_ms[1], path_ms[2]);
	}
	// Compilation 85: the software draws in these 5 s, a second: how many, the GS thread's whole time in them, its waits for the
	// workers, and each of the 3 workers' drawing. Whole time much more than the workers' drawing: the cost is the setup around
	// each draw, not its pixels (Guitar Hero's crowd went from ~36 to ~28 ms a pass with 3 workers, not to ~12).
	{
		static unsigned long long last_draws = 0, last_ticks = 0, last_sync = 0, last_busy[3] = {};
		const unsigned long long draws_now = g_forja_sw_draws, ticks_now = g_forja_sw_ticks, sync_now = g_orbis_gs_swsync_ticks;
		const double to_ms_per_s = profile_interval > 0.0 ? 1.0 / 1600000.0 / profile_interval : 0.0; // TSC at ~1.6 GHz
		if (profile_interval > 0.0 && draws_now > last_draws)
		{
			double busy[3];
			for (int i = 0; i < 3; i++)
				busy[i] = static_cast<double>(g_orbis_sw_busy_ticks[i] - last_busy[i]) * to_ms_per_s;
			ProbeLog("Software draws: per_second=%.0f gs_thread_ms=%.1f waiting_workers_ms=%.1f workers_drawing_ms=%.1f,%.1f,%.1f "
					 "jit=%d jit_code_kb=%d\n",
				static_cast<double>(draws_now - last_draws) / profile_interval, static_cast<double>(ticks_now - last_ticks) * to_ms_per_s,
				static_cast<double>(sync_now - last_sync) * to_ms_per_s, busy[0], busy[1], busy[2],
				g_forja_sw_jit.load(std::memory_order_relaxed) ? 1 : 0, ForjaSwJitCodeKB());
		}
		last_draws = draws_now;
		last_ticks = ticks_now;
		last_sync = sync_now;
		for (int i = 0; i < 3; i++)
			last_busy[i] = g_orbis_sw_busy_ticks[i];
	}
	PS4IPUProfile::LogInterval(profile_interval);
	PS4EEEventProfile::LogInterval(profile_interval);
	PS4GSProfile::LogInterval(profile_interval);
	ForjaLogGsTime(profile_interval); // "GS en la gráfica" meter (marker vm-gs-grafica)
	ForjaGsDumpMarker(); // and its GS dump (marker vm-gs-volcado)
	PS4WorkerProfile::LogInterval(profile_interval);
	ForjaLogFramePacing(); // compilation 65: ps4/core/GSRendererPS4.cpp
	ProbeLog("Render configuration: internal_scale=%.2f aspect_mode=%u\n",
		static_cast<double>(GSConfig.UpscaleMultiplier), static_cast<unsigned>(GSConfig.AspectRatio));
}

void Host::CheckForSettingsChanges(const Pcsx2Config&)
{
}

void Host::PumpMessagesOnCPUThread()
{
	::VMHostPoll();
}

s32 Host::Internal::GetTranslatedStringImpl(const std::string_view, const std::string_view message, char* buffer, size_t capacity)
{
	if (capacity < message.size())
		return -1;
	std::memcpy(buffer, message.data(), message.size());
	return static_cast<s32>(message.size());
}
