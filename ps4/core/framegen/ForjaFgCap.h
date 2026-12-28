// SPDX-License-Identifier: GPL-3.0+
// Forja SX2 (540 in the app), "30 fijos" ([Forja] FrameGen = 3). Joseph, 2026-12-26: "una manera de limitar los FPS a 30 para que unos usen
// 30 FPS más el generador de fotogramas". The generated frames need the game's own to last two refreshes each (OrbisFrameGenPacing.h); a game
// that goes at 35-55 has frames of one and of two, so none are made. Here the game's frames are shown on a grid of two of the PS2's vsyncs:
// one that comes sooner waits for the next vsync (the picture shown then is the newest one), so the pacing sees 2-2-2-2 and puts one of its own
// between each two. 30 + 30 for a 60 Hz game, 25 + 25 for a 50 Hz one. It only chooses which pictures are shown: the game runs as before.
//
// Header-only and with no PS4 code, so a PC checks it with the pacing (herramientas/simulaciones/tope30 in the lab).
#pragma once

#include <algorithm>
#include <cstdint>

namespace orbis_fg
{
	class Cap
	{
	public:
		enum class Turn
		{
			Pass, // the cap is off: as before
			Show, // the game's newest frame, now
			Wait, // nothing new to show at this vsync
		};
		static constexpr uint32_t kVsyncs = 2;

		// One vsync of the PS2; new_frame: the game finished one since the last call.
		Turn Vsync(bool on, bool new_frame)
		{
			if (!on)
			{
				m_pending = false;
				m_since = kVsyncs;
				return Turn::Pass;
			}
			m_since = std::min(m_since + 1u, 60u);
			if (new_frame && m_pending)
				m_dropped++; // the one that waited was never shown
			m_pending = m_pending || new_frame;
			if (!m_pending || m_since < kVsyncs)
			{
				m_waited += m_pending ? 1u : 0u;
				return Turn::Wait;
			}
			m_pending = false;
			m_since = 0;
			m_shown++;
			return Turn::Show;
		}
		// The frame that was to be shown was hidden by something else (Saltar cuadros): at the next vsync.
		void Again()
		{
			m_pending = true;
			m_since = kVsyncs;
			m_shown -= m_shown ? 1u : 0u;
		}
		void Take(uint32_t* shown, uint32_t* waited, uint32_t* dropped)
		{
			*shown = m_shown;
			*waited = m_waited;
			*dropped = m_dropped;
			m_shown = m_waited = m_dropped = 0;
		}

	private:
		uint32_t m_since = kVsyncs; // vsyncs since the last frame shown
		uint32_t m_shown = 0, m_waited = 0, m_dropped = 0;
		bool m_pending = false;
	};
} // namespace orbis_fg
