// SPDX-FileCopyrightText: 2026 Forja SX2
// SPDX-License-Identifier: GPL-3.0+

#pragma once

namespace ForjaGsDos
{
	// What the back thread counts, on lines of its own: beside what the front reads for every draw, each count took that line from it.
	struct alignas(64) BackCounters
	{
		unsigned long long trace_checked = 0, trace_wrong = 0, trace_taken = 0; // "Traza delante"
		unsigned long long run_checked = 0, run_wrong = 0, run_taken = 0; // 573: the runs' (m_forja_ab_trace)
		unsigned long long clut_skipped = 0, clut_checked = 0, clut_wrong = 0; // 573: palette loads that the next one covers
	};
	extern BackCounters g_back;
} // namespace ForjaGsDos
