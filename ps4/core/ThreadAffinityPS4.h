// SPDX-License-Identifier: GPL-3.0+

#pragma once

namespace PS4ThreadAffinity
{
	// Pins the calling emulation worker to one of the six game CPU cores.
	// Create /data/ForjaSX2/vm-no-thread-affinity to keep the system scheduler.
	void PinCurrentThread(const char* role, int core);
	// Forja SX2: helper threads (disc reads and decompression, log and cache writers, telemetry) go to
	// cores 0-1, which are idle while a game runs (the launcher thread only waits), instead of
	// floating onto the EE/VU1/GS/Audio cores. nucleos.txt can move them with AYUDANTES=<core>.
	void PinCurrentThreadToHelpers(const char* role);
	// Forja SX2 (compilation 84): the software draw's worker threads (GSRasterizerList, for the GameDB's software draws such as
	// Guitar Hero's crowd): the game's cores the EE, the VU1 and the audio don't use, the GS's last (it only waits for them).
	void PinCurrentThreadToSoftwareDraw(int index);
	// Forja SX2 (compilation 116): the GS recorder's thread ("Grabar dibujos en otro hilo", ForjaVkRecorder.h): the first of the
	// game's cores the EE, the VU1, the GS, the audio and the helpers don't use (core 0 with plan B), or GRABAR=<core> in
	// nucleos.txt. Returns the core, or -1 when the thread stays where the system put it.
	int PinCurrentThreadToRecorder();
	// Forja SX2 (195 in the app, "VIF en su hilo"): the VIF thread, on the helpers' core (idle while a game runs) or VIF=<core> in
	// nucleos.txt. Returns the core, or -1.
	int PinCurrentThreadToVif();
	// Forja SX2: the running game's cores, from its profile ([Forja] Nucleos, nucleos.txt's syntax on one line, e.g.
	// "EE=1 VU1=2 GS=3 AUDIO=5 AYUDANTES=4"); empty or "global" = nucleos.txt (or the built-in cores). Each thread takes
	// it the next time it pins itself: PinCurrentThread, or RepinIfPlanChanged from a long-lived thread's loop.
	void SetGamePlan(const char* plan);
	// One atomic load when the plan has not changed since this thread last pinned itself.
	void RepinIfPlanChanged(const char* role, int core);
	// 224 in the app: the GS recorder's thread, from its loop, follows a plan change (the Núcleos row's "Apoyo gráfico" puts it on
	// core 5); returns its core now.
	int RepinRecorderIfPlanChanged(int core);
	// 226 in the app: a long-lived helper (the GS flip thread) follows a plan change (the Núcleos row's "GS aparte" moves the
	// helpers from core 4 to core 3).
	void RepinHelperIfPlanChanged(const char* role);
} // namespace PS4ThreadAffinity
