// SPDX-License-Identifier: GPL-3.0+
// (AI-assisted) Live telemetry client: PS4 -> PC debug server over TCP.
// Streams logs, heartbeats and execution time to a PC listener.

#pragma once

#include <cstddef>
#include <cstdint>

namespace PS4Telemetry
{
	// Reads /data/ForjaSX2/telemetry.conf (host=IP port=NUM) and starts background thread.
	// Returns true if thread started (even if not yet connected). Never blocks EE thread.
	bool Start();

	// Signals thread to stop, drains queue, closes socket. Call before ProbeLogger::Stop.
	void Stop();

	// Enqueue a log line (called from ProbeLogger::WriteSink). Non-blocking, drops if full.
	// Requires Start() to have been called; otherwise no-op.
	void Write(const char* text, std::size_t length);

	// Heartbeat with execution time and VM state. Non-blocking.
	void Heartbeat(double boot_seconds, double vm_seconds, std::uint32_t ee_pc, std::uint32_t iop_pc,
		double ee_mcycles, double polls_per_s, double clock_checks_per_s,
		int vm_state, bool menu_open, int vsync_q, const char* game_file);

	// Lifecycle / stage events.
	void Stage(const char* stage);
	void GameSelect(const char* filename, const char* platform);

	// 233 in the app: Forja's build number, sent in each hello with the last game chosen, so a PC server opened after the app
	// still knows them (the queue's first lines, the BUILD one among them, are lost while nobody listens). Call before Start().
	void SetBuild(int build);

	// 233 in the app: Forja SX2 en vivo (herramientas/en_vivo on the PC). One short line a second with the means of that second,
	// sent only while connected (nothing is queued while the PC's server is closed). NaN or infinite values go as null.
	struct LiveSample
	{
		double seconds = 0, ps2_hz = 0, speed_pct = 0, game_fps = 0, frame_ms = 0, frame_max_ms = 0;
		double ee_pct = 0, ee_ms = 0, vu1_pct = 0, vu1_ms = 0, gs_pct = 0, gs_ms = 0, gpu_pct = 0, gpu_ms = 0;
		double images_per_s = 0, flip_ms = 0; // the flips (images on the screen, generated frames too) and ms inside each
		int generating = 0;                   // frame generation generating now (g_orbis_fg_engaged)
		const char* limit = "";               // ForjaSession::LimitName of this second
	};
	void Live(const LiveSample& sample);

	// Returns true if currently connected to PC server.
	bool IsConnected();

	// Returns seconds since Start() (boot execution time).
	double GetBootSeconds();
} // namespace PS4Telemetry
