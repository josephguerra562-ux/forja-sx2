// SPDX-License-Identifier: GPL-3.0+
// (AI-assisted) Owner-thread CPU clock samples for the standalone PS4 VM.
#pragma once

#include "common/Pcsx2Defs.h"

namespace PS4ThreadCPUMetrics
{
	enum class Role : unsigned
	{
		EE,
		GS,
		VU1,
		Audio, // compilation 123: the SPU2 mix thread (pcsx2/SPU2/spu2.cpp, ForjaSPU2Thread)
		GSFront, // 335 in the app: "GS en dos hilos", the thread reading the GIF packets (pcsx2/GS/ForjaGsDosHilos.cpp)
		Count
	};

	// Call only from the thread named by role. Cross-thread readers use atomics.
	// Samples are throttled to one clock syscall per 100 ms, even with frequent calls.
	void Sample(Role role);
	u64 Read(Role role);
	// 318 in the app: time this thread spent spinning for work (not working), taken out of its next samples, so a longer spin before
	// sleeping ("Hilos despiertos", 319) doesn't look like work to the CPU automático, the frame generation, the Empujón or the
	// "what held it back" row. Call only from the thread named by role.
	void AddIdleNs(Role role, u64 ns);
	// 321 in the app: the last sample with the moment it was taken (Common::Timer ticks), as one pair, for the use over the real time
	// between two samples (PerformanceMetrics' EE_pct_exact and VU1_pct_exact; EE_pct and VU1_pct divide by the half second instead).
	// False if the owner was writing the pair: it never waits, the caller tries again on its next update. Any thread.
	bool ReadWithTime(Role role, u64* cpu_us, u64* at_ticks);
} // namespace PS4ThreadCPUMetrics
