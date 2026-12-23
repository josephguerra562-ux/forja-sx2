// SPDX-License-Identifier: GPL-3.0+
// (AI-assisted) FreeBSD 9 pthread_getcpuclockid returns the caller-relative clock
// for every handle. Read CLOCK_THREAD_CPUTIME_ID on its owner, then publish it.
#include "ThreadCPUMetricsPS4.h"
#include "common/Timer.h"

#include <atomic>
#include <ctime>

namespace PS4ThreadCPUMetrics
{
	namespace
	{
		struct alignas(64) SampleState
		{
			std::atomic<u64> cpu_us{0};
			// 321 in the app: when cpu_us was taken, and a sequence that is odd while the owner writes the pair (ReadWithTime).
			std::atomic<u64> at_ticks{0};
			std::atomic<u32> seq{0};
			Common::Timer::Value next_sample = 0; // Written only by this role's owner.
			u64 idle_ns = 0; // 318: spun waiting for work (owner only)
			u64 last_us = 0; // 318: the last value published (never goes back)
		};
		SampleState s_samples[static_cast<unsigned>(Role::Count)];
	} // namespace

	void Sample(Role role)
	{
		auto& state = s_samples[static_cast<unsigned>(role)];
		const auto now = Common::Timer::GetCurrentValue();
		if (now < state.next_sample)
			return;
		state.next_sample = now + Common::Timer::ConvertMillisecondsToValue(100.0);
		timespec ts{};
		// This is an absolute cumulative CPU time, not elapsed wall time. Console
		// comparison of separate EE/VU1 samples still needs proper testing.
		u64 time = clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts) == 0 ?
		                     static_cast<u64>(ts.tv_sec) * 1000000ULL + static_cast<u64>(ts.tv_nsec) / 1000ULL :
		                     0;
		if (time != 0) // 318: without the spin
		{
			const u64 idle_us = state.idle_ns / 1000ULL;
			time = time > idle_us ? time - idle_us : 0;
			if (time < state.last_us)
				time = state.last_us;
			state.last_us = time;
		}
		// 321 in the app: the value with the moment it was taken, written as a pair under seq (one writer: this thread).
		const u32 seq = state.seq.load(std::memory_order_relaxed);
		state.seq.store(seq + 1u, std::memory_order_relaxed);
		std::atomic_thread_fence(std::memory_order_release);
		state.at_ticks.store(static_cast<u64>(now), std::memory_order_relaxed);
		state.cpu_us.store(time, std::memory_order_relaxed);
		state.seq.store(seq + 2u, std::memory_order_release);
	}

	void AddIdleNs(Role role, u64 ns)
	{
		s_samples[static_cast<unsigned>(role)].idle_ns += ns;
	}

	u64 Read(Role role)
	{
		return s_samples[static_cast<unsigned>(role)].cpu_us.load(std::memory_order_relaxed);
	}

	bool ReadWithTime(Role role, u64* cpu_us, u64* at_ticks)
	{
		const auto& state = s_samples[static_cast<unsigned>(role)];
		for (int tries = 0; tries < 4; tries++)
		{
			const u32 seq = state.seq.load(std::memory_order_acquire);
			if (seq & 1u)
				continue;
			const u64 at = state.at_ticks.load(std::memory_order_relaxed);
			const u64 cpu = state.cpu_us.load(std::memory_order_relaxed);
			std::atomic_thread_fence(std::memory_order_acquire);
			if (state.seq.load(std::memory_order_relaxed) == seq)
			{
				*cpu_us = cpu;
				*at_ticks = at;
				return true;
			}
		}
		return false;
	}
} // namespace PS4ThreadCPUMetrics
