// SPDX-License-Identifier: GPL-3.0+

#include "ThreadAffinityPS4.h"

#include <atomic>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <pthread.h>
#include <strings.h>
#include <unistd.h>

// 177 in the app: these lines went to stdout with printf, from each thread as it starts (the EE, VU1, GS, audio and helper threads
// all start within a moment). The PS4's libc doesn't lock its FILEs for threads it didn't create, and two at once broke stdout's
// buffer: God of War II's start on the 176 (2026-11-22) died in memcpy into a null stdout buffer from the "helper ee pc" line.
// ProbeLog is the boot log's own queue (main.cpp), safe from any thread.
extern void ProbeLog(const char* format, ...);

// OpenOrbis's public header declares these without parameters. Use the ABI
// verified by DolphinPS4 until the SDK declaration is corrected.
extern "C" void* scePthreadSelf();
extern "C" int scePthreadSetaffinity(void* thread, unsigned long long mask);
// Forja SX2: PlayStation thread priorities run from 256 (highest) to 767 (lowest); new threads get 700
// (as PS5SX2's profiler notes and console emulators report). Same ABI shape as scePthreadSetaffinity.
extern "C" int scePthreadSetprio(void* thread, int prio);
extern "C" void scePthreadYield(void);

// Forja SX2: the sampling profiler from the PS4 runtime (ps4/runtime/ps4_sampler.cpp): 1,000 times a second it records where
// each registered thread is, and every 10 s writes the busiest code addresses to /data/ForjaSX2/samples.log (symbolized with
// the vm_boot.sym.gz each release carries, by herramientas/perfil_funciones.py). On with /data/ForjaSX2/vm-sampler.
extern "C" void ps4_sampler_register_thread(const char* name);
extern "C" void ps4_watch_thread(const char* name);
extern "C" void ps4_sampler_start();
extern "C" void ps4_sampler_set_cpu_mask(unsigned long long mask);

// 358 in the app: the sampling profiler (vm-sampler) interrupts whatever runs on its core ~1000 times a second. On the helpers' core it stopped
// the IOP's thread (336) each time, and the EE waited for it ~930 times a second (5 % of the EE in Shadow, r356 in the lab). Now it goes on
// core 6, and vm-sampler-no leaves it off without touching vm-sampler: for the rounds that measure speed.
static bool SamplerWanted()
{
	return access("/data/ForjaSX2/vm-sampler", F_OK) == 0 && access("/data/ForjaSX2/vm-sampler-no", F_OK) != 0;
}

namespace PS4ThreadAffinity
{
	static bool IsEnabled()
	{
		static std::atomic<int> enabled{-1};
		int value = enabled.load(std::memory_order_acquire);
		if (value >= 0)
			return value != 0;

		value = access("/data/ForjaSX2/vm-no-thread-affinity", F_OK) == 0 ? 0 : 1;
		enabled.store(value, std::memory_order_release);
		return value != 0;
	}

	// Forja SX2: optional /data/ForjaSX2/nucleos.txt picks the core of each worker without a rebuild,
	// one "ROLE=core" per line (EE, VU1, GS, Audio; '#' starts a comment). The Jaguar CPU is two clusters
	// of four cores (0-3 and 4-7) with one L2 each, so this lets testers compare keeping EE, VU1 and GS
	// on one cluster against the default split. Cores 0-5 are the game's; 6 needs the SFO 7-CPU flag.
	// A game's profile can bring its own plan in the same syntax ([Forja] Nucleos, SetGamePlan), which then
	// replaces nucleos.txt for that game: roles it leaves out keep their built-in cores.
	struct Override
	{
		char role[12];
		int core;
	};
	static constexpr int MAX_OVERRIDES = 12; // 335: eight were EE VU1 GS AUDIO AYUDANTES GRABAR VIF IOP, and the ninth (GSDELANTE, PRIORIDAD) got lost
	static Override s_file_overrides[MAX_OVERRIDES];
	static int s_file_override_count = 0;
	static Override s_game_overrides[MAX_OVERRIDES];
	static int s_game_override_count = 0;
	static bool s_game_plan = false;
	static std::mutex s_plan_mutex;
	// Bumped by every plan change; each thread remembers the one it last pinned itself with.
	static std::atomic<unsigned> s_plan_generation{1};
	static thread_local unsigned t_pinned_generation = 0;
	static thread_local bool t_priority_raised = false;
	static thread_local bool t_sampler_registered = false;

	// "ROLE=core" pairs separated by spaces, commas, semicolons or new lines; '#' comments out the rest of its line.
	static int ParseOverrides(const char* text, Override* out, int max, const char* source)
	{
		int count = 0;
		const char* p = text;
		while (*p && count < max)
		{
			if (*p == '#')
			{
				while (*p && *p != '\n')
					++p;
				continue;
			}
			if (!std::isalnum(static_cast<unsigned char>(*p)))
			{
				++p;
				continue;
			}
			char role[12] = {};
			int length = 0;
			while (std::isalnum(static_cast<unsigned char>(*p)))
			{
				if (length < 11)
					role[length++] = static_cast<char>(std::toupper(static_cast<unsigned char>(*p)));
				++p;
			}
			while (*p == ' ' || *p == '\t')
				++p;
			if (*p != '=')
				continue;
			++p;
			char* end = nullptr;
			const long core = std::strtol(p, &end, 10);
			if (end == p)
				continue;
			p = end;
			if (core < 0 || core > 6)
			{
				ProbeLog("PS4 thread affinity: %s ignores %s=%ld (cores 0-6 only)\n", source, role, core);
				continue;
			}
			std::strcpy(out[count].role, role);
			out[count].core = static_cast<int>(core);
			++count;
		}
		return count;
	}

	static void LoadOverrides()
	{
		std::FILE* file = std::fopen("/data/ForjaSX2/nucleos.txt", "r");
		if (!file)
			return;
		char text[1024] = {};
		const size_t length = std::fread(text, 1, sizeof(text) - 1, file);
		std::fclose(file);
		text[length] = 0;
		s_file_override_count = ParseOverrides(text, s_file_overrides, MAX_OVERRIDES, "nucleos.txt");
	}

	static std::once_flag s_file_loaded;

	static int ResolveCore(const char* role, int core)
	{
		std::call_once(s_file_loaded, LoadOverrides);
		std::lock_guard lock(s_plan_mutex);
		const Override* overrides = s_game_plan ? s_game_overrides : s_file_overrides;
		const int count = s_game_plan ? s_game_override_count : s_file_override_count;
		for (int i = 0; i < count; ++i)
		{
			const char* a = overrides[i].role;
			const char* b = role;
			while (*a && *b && *a == std::toupper(static_cast<unsigned char>(*b)))
				++a, ++b;
			if (*a == 0 && *b == 0)
				return overrides[i].core;
		}
		return core;
	}

	static const char* PlanSource()
	{
		std::lock_guard lock(s_plan_mutex);
		return s_game_plan ? "game profile" : "nucleos.txt";
	}

	// Forja SX2: PRIORIDAD=1 in nucleos.txt raises the emulation workers (EE, VU1, GS, Audio) above the
	// default 700 and drops helper threads to the lowest priority, so nothing that lands on a worker's core
	// can delay it. Off by default until measured on the console (a busy high-priority thread can starve
	// anything else sharing its core).
	constexpr int WORKER_PRIORITY = 448;
	constexpr int HELPER_PRIORITY = 767;
	constexpr int DEFAULT_PRIORITY = 700;
	constexpr int AUDIO_OUT_PRIORITY = 400; // 542

	static bool PriorityEnabled()
	{
		return ResolveCore("PRIORIDAD", 0) == 1;
	}

	static void ApplyPriority(const char* role, int prio)
	{
		if (PriorityEnabled())
		{
			const int result = scePthreadSetprio(scePthreadSelf(), prio);
			t_priority_raised = true;
			ProbeLog("PS4 thread priority: %s prio=%d sce_result=0x%x\n", role, prio, result);
			std::fflush(stdout);
		}
		else if (t_priority_raised)
		{
			// A game whose plan has no PRIORIDAD=1 after one that had it: back to the default.
			const int result = scePthreadSetprio(scePthreadSelf(), DEFAULT_PRIORITY);
			t_priority_raised = false;
			ProbeLog("PS4 thread priority: %s back to prio=%d sce_result=0x%x\n", role, DEFAULT_PRIORITY, result);
			std::fflush(stdout);
		}
	}

	void PinCurrentThread(const char* role, int core)
	{
		t_pinned_generation = s_plan_generation.load(std::memory_order_acquire);
		if (!IsEnabled())
		{
			ProbeLog("PS4 thread affinity: %s left to scheduler (disabled by marker)\n", role);
			std::fflush(stdout);
			return;
		}
		// (335: the GS's front thread shares its core with the audio's; only with PRIORIDAD=1 does that go first: KeepAudioOut)
		ApplyPriority(role, std::strcmp(role, "GSDELANTE") == 0 ? WORKER_PRIORITY + 1 : WORKER_PRIORITY);

		const int requested = core;
		core = ResolveCore(role, core);
		unsigned long long mask = 1ULL << core;
		int result = scePthreadSetaffinity(scePthreadSelf(), mask);
		if (result != 0 && core == 6) // 542 in the app: the system's share of core 6 isn't there on every console
		{
			// 543: a core no role of the plan names (5 is the GS's in the profiles that have the sound on 6), or the helpers'.
			static const char* const roles[] = {"EE", "VU1", "GS", "GSDELANTE", "GRABAR", "IOP", "VIF", "AYUDANTES"};
			const int denied = result;
			const int helpers = ResolveCore("AYUDANTES", -1);
			// 1.15: with a core for each of the drawing's threads there's none left, and with the IOP's the sound breaks: the recorder's.
			const int shared = ResolveCore("GSDELANTE", -1) >= 0 ? ResolveCore("GRABAR", -1) : helpers;
			core = shared >= 0 && shared < 6 ? shared : 5;
			for (int c = 5; c >= 0; c--)
			{
				bool named = false;
				for (const char* other : roles)
					named = named || ResolveCore(other, -1) == c;
				if (!named)
				{
					core = c;
					break;
				}
			}
			ProbeLog("PS4 thread affinity: %s can't go to core 6 (0x%x): %d\n", role, denied, core);
			mask = 1ULL << core;
			result = scePthreadSetaffinity(scePthreadSelf(), mask);
		}
		// (AI-assisted) Core placement needs proper testing across base/Pro consoles.
		ProbeLog("PS4 thread affinity: %s core=%d%s%s mask=0x%llx sce_result=0x%x\n", role, core,
			core != requested ? " " : "", core != requested ? PlanSource() : "", mask, result);
		std::fflush(stdout);
		// Forja SX2: the three emulation workers into the sampling profiler (it holds four threads), once per thread.
		static const bool s_sampler = SamplerWanted();
		if (s_sampler && !t_sampler_registered &&
			(std::strcmp(role, "EE") == 0 || std::strcmp(role, "VU1") == 0 || std::strcmp(role, "GS") == 0 ||
				std::strcmp(role, "GSDELANTE") == 0)) // 335: the fourth (the profiler holds four); the thread never ends
		{
			t_sampler_registered = true;
			// Its own thread goes on the helpers' cores, never on the worker that happens to start it.
			const int helper = ResolveCore("AYUDANTES", -1);
			ps4_sampler_set_cpu_mask(helper >= 0 ? (1ULL << helper) : 0x3ULL); // if core 6 is not allowed
			ps4_sampler_register_thread(role);
			ps4_sampler_start();
			ProbeLog("PS4 sampler: %s registered\n", role);
			std::fflush(stdout);
		}
	}

	// 542 in the app: the thread that hands the console its 10.7 ms blocks. In a report of Dragon Ball on a Slim (1.11) it gave 5-20 % fewer than it
	// had to, at 100 % of the speed and with the queue full: with "Apoyo gráfico" the GS's front thread is on its core with the same priority. It
	// works some microseconds per block, so it goes ahead of everything there. /data/ForjaSX2/vm-audio-sin-prioridad leaves it as it was.
	void KeepAudioOut()
	{
		static thread_local bool t_placed = false;
		if (t_placed && t_pinned_generation == s_plan_generation.load(std::memory_order_relaxed))
			return;
		t_placed = true;
		PinCurrentThread("Audio", 5);
		static const bool s_plain = access("/data/ForjaSX2/vm-audio-sin-prioridad", F_OK) == 0;
		if (!IsEnabled() || s_plain)
			return;
		const int result = scePthreadSetprio(scePthreadSelf(), AUDIO_OUT_PRIORITY);
		ProbeLog("PS4 thread priority: AudioOut prio=%d sce_result=0x%x\n", AUDIO_OUT_PRIORITY, result);
		std::fflush(stdout);
	}

	void PlaceCurrentThreadAsGsFront(int core)
	{
		static thread_local int t_core = -1;
		if (t_core == core && t_pinned_generation == s_plan_generation.load(std::memory_order_relaxed))
			return;
		t_core = core;
		const int ee = ResolveCore("EE", 2), vu1 = ResolveCore("VU1", 3), gs = ResolveCore("GS", 4);
		const auto taken = [&](int c) { return c == ee || c == vu1 || c == gs; };
		for (int other = 4; taken(core) && other >= 0; other -= 4) // the built-in cores have the GS on 4
			core = other;
		for (int other = 0; taken(core) && other < 6; other++)
			core = other;
		PinCurrentThread("GSDELANTE", core);
	}

	void PinCurrentThreadToHelpers(const char* role)
	{
		if (!IsEnabled())
			return;
		ApplyPriority(role, HELPER_PRIORITY);
		// Default: cores 0 and 1. AYUDANTES=<core> in nucleos.txt narrows them to one core.
		const int single = ResolveCore("AYUDANTES", -1);
		const unsigned long long mask = single >= 0 ? (1ULL << single) : 0x3ULL;
		const int result = scePthreadSetaffinity(scePthreadSelf(), mask);
		ProbeLog("PS4 thread affinity: helper %s mask=0x%llx sce_result=0x%x\n", role, mask, result);
		std::fflush(stdout);
		t_pinned_generation = s_plan_generation.load(std::memory_order_acquire); // 226 in the app: RepinHelperIfPlanChanged
	}

	void PinCurrentThreadToSpareTime(const char* role)
	{
		if (!IsEnabled())
			return;
		PinCurrentThreadToHelpers(role);
		const int result = scePthreadSetprio(scePthreadSelf(), 767); // the last one (256 is the first)
		ProbeLog("PS4 thread affinity: %s in spare time, sce_result=0x%x\n", role, result);
	}

	void PinCurrentThreadToSoftwareDraw(int index)
	{
		if (!IsEnabled())
			return;
		// Cores 0-5 are the game's. Plan B (EE=1 VU1=2 GS=3 AUDIO=5) leaves 0, 4 and the GS's 3; the built-in cores (EE=2 VU1=3
		// GS=4 AUDIO=5) leave 0, 1 and the GS's 4.
		const int ee = ResolveCore("EE", 2), vu1 = ResolveCore("VU1", 3), gs = ResolveCore("GS", 4), audio = ResolveCore("Audio", 5);
		int cores[6];
		int count = 0;
		for (int core = 0; core < 6; core++)
		{
			if (core != ee && core != vu1 && core != audio && core != gs)
				cores[count++] = core;
		}
		if (gs >= 0 && gs < 6 && gs != ee && gs != vu1 && gs != audio)
			cores[count++] = gs;
		if (count == 0)
			return;
		const int core = cores[index % count];
		const int result = scePthreadSetaffinity(scePthreadSelf(), 1ULL << core);
		ProbeLog("PS4 thread affinity: software draw %d core=%d sce_result=0x%x\n", index, core, result);
		std::fflush(stdout);
	}

	static int RecorderCore()
	{
		int core = ResolveCore("GRABAR", -1);
		if (core < 0 || core > 5)
		{
			const int ee = ResolveCore("EE", 2), vu1 = ResolveCore("VU1", 3), gs = ResolveCore("GS", 4), audio = ResolveCore("Audio", 5);
			const int helpers = ResolveCore("AYUDANTES", -1);
			core = -1;
			for (int c = 0; c < 6 && core < 0; c++)
			{
				if (c != ee && c != vu1 && c != gs && c != audio && c != helpers)
					core = c;
			}
		}
		return core;
	}

	int PinCurrentThreadToRecorder()
	{
		if (!IsEnabled())
			return -1;
		ApplyPriority("GRABAR", WORKER_PRIORITY);
		const int core = RecorderCore();
		if (core < 0)
			return -1;
		const int result = scePthreadSetaffinity(scePthreadSelf(), 1ULL << core);
		ProbeLog("PS4 thread affinity: GS recorder core=%d sce_result=0x%x\n", core, result);
		std::fflush(stdout);
		t_pinned_generation = s_plan_generation.load(std::memory_order_acquire); // 224 in the app: RepinRecorderIfPlanChanged
		return core;
	}

	int VifCore()
	{
		int core = ResolveCore("VIF", -1);
		if (core < 0 || core > 6)
		{
			const int ee = ResolveCore("EE", 2), vu1 = ResolveCore("VU1", 3), gs = ResolveCore("GS", 4), audio = ResolveCore("Audio", 5);
			const int helpers = ResolveCore("AYUDANTES", -1);
			core = -1;
			for (int c = 0; c < 6 && core < 0; c++)
			{
				if (c != ee && c != vu1 && c != gs && c != audio && c != helpers)
					core = c;
			}
			if (core < 0)
				core = (helpers >= 0 && helpers <= 5) ? helpers : 4;
			// 543 in the app: "Normal" and the built-in cores have two free, 0 and 1: not the recorder's, which held the copy back (VifPriority).
			if (helpers < 0 && core == RecorderCore())
			{
				for (int c = core + 1; c < 6; c++)
				{
					if (c != ee && c != vu1 && c != gs && c != audio)
					{
						core = c;
						break;
					}
				}
			}
		}
		return core;
	}

	// 336 in the app, "IOP en paralelo".
	int IopPlace()
	{
		const int core = IopCore();
		if (core < 0)
			return -1;
		const int helpers = ResolveCore("AYUDANTES", -1);
		return core + (VifCore() == core ? 8 : 0) + (helpers == core || (helpers < 0 && core < 2) ? 16 : 0) + (ResolveCore("GRABAR", -1) == core ? 32 : 0);
	}

	int IopCore()
	{
		if (!IsEnabled())
			return -1;
		const int asked = ResolveCore("IOP", -1);
		if (asked >= 0 && asked <= 6)
			return asked;
		const int ee = ResolveCore("EE", 2), vu1 = ResolveCore("VU1", 3), gs = ResolveCore("GS", 4), audio = ResolveCore("Audio", 5);
		const int helpers = ResolveCore("AYUDANTES", -1);
		int recorder = ResolveCore("GRABAR", -1);
		int first = -1;
		for (int c = 0; c < 6; c++)
		{
			if (c == ee || c == vu1 || c == gs || c == audio || c == helpers || (helpers < 0 && c < 2)) // no AYUDANTES: they float on 0 and 1
				continue;
			if (recorder < 0 || recorder > 5) // PinCurrentThreadToRecorder takes the first one
				recorder = c;
			if (c != recorder && first < 0)
				first = c;
		}
		return first;
	}

	int PinCurrentThreadToIop(int core)
	{
		const int result = scePthreadSetaffinity(scePthreadSelf(), 1ULL << core);
		ProbeLog("PS4 thread affinity: IOP core=%d sce_result=0x%x\n", core, result);
		if (!t_sampler_registered && SamplerWanted())
		{
			t_sampler_registered = true;
			ps4_sampler_register_thread("IOP");
			ps4_sampler_start();
			ProbeLog("PS4 sampler: IOP registered\n");
		}
		else
			ps4_watch_thread("IOP"); // the hang report lists its stack too
		return result == 0 ? core : -1;
	}

	// 356 in the app: the VIF1's copy thread is late and the EE waits for it: a worker's priority while it finishes (from any thread).
	static std::atomic<void*> s_vif_thread{nullptr};
	static std::atomic<bool> s_vif_shares{false}; // 366 in the app
	// 542 in the app: with "Plan B", "Normal" and the built-in cores the copy is on the recorder's core (0), and behind it: it took 2-7 times longer, the
	// game went on over a chain that was not copied yet, and Need for Speed Most Wanted stopped (2026-12-26). Just ahead of it there.
	static int VifPriority()
	{
		if (s_vif_shares.load(std::memory_order_acquire))
			return DEFAULT_PRIORITY;
		// Without AYUDANTES the helpers (the disc reader, the log writer, the GS flip) go on cores 0 and 1 too: never ahead of those (the 197's hang).
		if (ResolveCore("AYUDANTES", -1) < 0)
			return DEFAULT_PRIORITY;
		if (VifCore() != RecorderCore())
			return HELPER_PRIORITY;
		return (PriorityEnabled() ? WORKER_PRIORITY : DEFAULT_PRIORITY) - 10; // 543: the recorder's is the workers' with PRIORIDAD=1
	}
	bool VifSharesIop() { return s_vif_shares.load(std::memory_order_relaxed); }
	void YieldCore() { scePthreadYield(); }
	void HurryVif(bool hurry)
	{
		if (void* const thread = s_vif_thread.load(std::memory_order_acquire))
			scePthreadSetprio(thread, hurry ? WORKER_PRIORITY : VifPriority());
	}
	void ShareVifCore(bool on)
	{
		if (s_vif_shares.exchange(on, std::memory_order_acq_rel) == on)
			return;
		HurryVif(false);
		ProbeLog("PS4 thread affinity: VIF %s the IOP's core (366)\n", on ? "shares" : "no longer shares");
	}

	int PinCurrentThreadToVif()
	{
		if (!IsEnabled())
			return -1;
		s_vif_thread.store(scePthreadSelf(), std::memory_order_release);
		t_pinned_generation = s_plan_generation.load(std::memory_order_acquire); // 542: RepinVifIfPlanChanged
		// 198 in the app: the lowest priority always (not only with PRIORIDAD=1), and the core the GS recorder picks (the first one no
		// worker and no helper has: core 0 with the usual plan, ~3 % busy). The 195-197 put it on the helpers' core above their
		// priority: the disc reader, the log writer and the GS flip waited for it (the 197's hang). VIF=<core> in nucleos.txt still rules.
		int prio = VifPriority();
		int prio_result = scePthreadSetprio(scePthreadSelf(), prio);
		for (int now = VifPriority(); now != prio; now = VifPriority()) // 543: the EE's thread may share the core with the IOP right now (ShareVifCore)
			prio_result = scePthreadSetprio(scePthreadSelf(), prio = now);
		const int core = VifCore();
		const int result = scePthreadSetaffinity(scePthreadSelf(), 1ULL << core);
		ProbeLog("PS4 thread affinity: VIF core=%d prio=%d (sce_result 0x%x) sce_result=0x%x\n", core, prio, prio_result, result);
		// 199 in the app: the sampling profiler's fourth thread (EE, VU1, GS and this one), with vm-sampler.
		if (!t_sampler_registered && SamplerWanted())
		{
			t_sampler_registered = true;
			ps4_sampler_register_thread("VIF");
			ps4_sampler_start();
			ProbeLog("PS4 sampler: VIF registered\n");
		}
		return core;
	}

	void SetGamePlan(const char* plan)
	{
		std::call_once(s_file_loaded, LoadOverrides);
		const bool use = plan && *plan && strcasecmp(plan, "global") != 0;
		Override parsed[MAX_OVERRIDES] = {};
		const int count = use ? ParseOverrides(plan, parsed, MAX_OVERRIDES, "[Forja] Nucleos") : 0;
		bool changed;
		{
			std::lock_guard lock(s_plan_mutex);
			changed = use != s_game_plan || count != s_game_override_count;
			for (int i = 0; !changed && i < count; ++i)
				changed = std::strcmp(parsed[i].role, s_game_overrides[i].role) != 0 || parsed[i].core != s_game_overrides[i].core;
			s_game_plan = use;
			s_game_override_count = count;
			std::memcpy(s_game_overrides, parsed, sizeof(parsed));
		}
		if (changed)
			s_plan_generation.fetch_add(1, std::memory_order_acq_rel);
		ProbeLog("PS4 thread affinity: game plan %s%s%s\n", use ? "\"" : "", use ? plan : "none (nucleos.txt)", use ? "\"" : "");
		std::fflush(stdout);
	}

	void RepinIfPlanChanged(const char* role, int core)
	{
		if (t_pinned_generation != s_plan_generation.load(std::memory_order_relaxed))
			PinCurrentThread(role, core);
	}

	void RepinVifIfPlanChanged() // 542 in the app: its core and its priority follow a plan changed in the menu
	{
		if (t_pinned_generation != s_plan_generation.load(std::memory_order_relaxed))
			PinCurrentThreadToVif();
	}

	void RepinHelperIfPlanChanged(const char* role)
	{
		if (t_pinned_generation != s_plan_generation.load(std::memory_order_relaxed))
			PinCurrentThreadToHelpers(role);
	}

	int RepinRecorderIfPlanChanged(int core)
	{
		if (t_pinned_generation == s_plan_generation.load(std::memory_order_relaxed))
			return core;
		const int now = PinCurrentThreadToRecorder();
		if (now < 0)
			t_pinned_generation = s_plan_generation.load(std::memory_order_acquire); // no plan: stay, and do not ask again
		return now < 0 ? core : now;
	}
} // namespace PS4ThreadAffinity
