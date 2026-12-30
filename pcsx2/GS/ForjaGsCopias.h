// SPDX-License-Identifier: GPL-3.0+
// Forja SX2 (588 in the app, AI-assisted): "El grabador copia". With "GS en dos hilos" the vertices of a run are written by the front, stay in its
// queue (ForjaGsDosHilos.cpp, "Vertices en su sitio") and the back copied them from there to Vulkan's buffers: with their coordinates known to be
// the same ("Misma malla sabida") it was the only thing that it still touched them for. The GS recorder (ForjaVkRecorder.h), which has time to
// spare on a core of its own, copies them now, just before the draw that uses them; the back only decides where they go. What the front wrote isn't
// let go of until it has been copied: the back says how far it got only up to there.
// Every variable here is the thread's that draws. /data/ForjaSX2/vm-gs-grabador-copia-no: as before.
#pragma once

#include "common/Pcsx2Types.h"

#include <atomic>

namespace ForjaCopias
{
	extern std::atomic<int> g_on;
	// What the running packet lent (ForjaRunDraw): these stay as they are until they're copied. Null: everything has to be copied at once.
	extern const void* s_vertices;
	extern const void* s_indices;
	inline bool Lent(const void* vertices, const void* indices)
	{
		return vertices == s_vertices && indices == s_indices && vertices != nullptr && g_on.load(std::memory_order_relaxed) != 0;
	}
	// Positions of the recorder's queue, that only grow: behind the last copy it was given, and how far it had got when somebody last looked.
	extern u64 s_last, s_copied;
	inline bool Waiting() { return s_last > s_copied; }
	// How far it is. wake: it may be asleep with a few records that nobody told it of. The device sets it (null: nobody makes copies).
	extern u64 (*s_look)(bool wake);
} // namespace ForjaCopias
