// SPDX-License-Identifier: GPL-3.0+
// (AI-assisted) Small controller-driven launcher for the PS4 VM frontend.
#pragma once
#include "GamePlatform.h"
#include "InGameMenuState.h"
#include "ForjaBotones.h"
#include "ForjaLogros.h"
#include "ForjaCrono.h" // 723 in the app
#include <string>
#include <vector>

namespace PS4GameMenu
{
	// CPU thread, after CPUThreadInitialize. Empty path means BIOS; false means exit/error.
	bool Select(int& pad, std::string& path, GamePlatform& platform);
	// Forja SX2 (2026-12-22): the automatic test (ForjaAutoprueba.h). ResolveGame finds a serial (SCES-53326) in the library's
	// folders, without covers, or checks a full path, and opens the image once; it draws nothing. StartDirect is the library's
	// start without the library: the language, the menu's artwork and the loading screen with status. False only when the GS
	// did not open (as Select).
	bool ResolveGame(const std::string& request, std::string& path, GamePlatform& platform, std::string& why);
	bool StartDirect(const std::string& status);
	// GS thread only, called from RenderOSD for the launcher or pause panel.
	bool Render();
	// CPU thread: update the full-screen boot artwork and its real startup stage.
	void ShowLoading(unsigned progress, const char* status);
	void HideLoading();
	// 723 in the app, the speedrun timer over the game (pcsx2/ForjaCrono.h). The CPU thread gives what there is at each of the PS2's refreshes; the
	// real time goes on by itself on the screen.
	struct TimerView
	{
		ForjaCrono::Vista v;
		int mode = 0, place = 0; // ForjaCrono::Modo and Lugar
		float speed = 0.0f, fps = 0.0f;
		char who[64] = {}; // the emulator, its build and the console
	};
	void SetTimer(const TimerView& view);
	std::int64_t TimerClock(); // microseconds
	// 570 in the app, GS thread: the achievements' notices over the game.
	void DrawNotices();
	// CPU thread: the list of the game's achievements over the pause panel; focus is the row under the cursor.
	void SetAchievementList(bool visible, const std::string& game, const std::string& summary, const std::vector<ForjaLogros::Logro>& all, size_t focus);
	// 579 in the app, CPU thread: the list of the controller's buttons over the pause panel; focus is the row under the cursor.
	void SetButtonList(bool visible, const std::string& game, const ForjaBotones::Mapa& map, unsigned focus);
	// CPU thread: publish the pause panel and request a presentation while paused (a state with visible = false hides it).
	void SetInGameMenu(const InGameMenuState& state);
	// 655 in the app, CPU thread: the same over a game that goes on. still: the game stands waiting for another console and draws nothing by itself.
	// It never waits for the GS thread: the others would wait with it.
	void SetInGameMenuLive(const InGameMenuState& state, bool still);

	// 656 in the app, CPU thread: a room made from the game (L3+R3 > En línea > Jugar en línea este juego), with the library's own dialog. The
	// game goes on while people come in; the match is another start of the emulator (main.cpp, RoomSuspend).
	enum class RoomHere
	{
		Nothing,
		Changed, // the panel has to be drawn again
		Start, // everybody opens the game: this console too
		GoTo, // into somebody else's room: ForjaReabrir::kDestino has it
	};
	void RoomHereOpen(const std::string& path, const std::string& serial, std::uint32_t crc, const std::string& name);
	bool RoomHereVisible();
	RoomHere RoomHerePress(std::uint32_t direction, std::uint32_t pressed); // direction: up or down; pressed: X or Circle
	RoomHere RoomHereTick(); // some times a second, with the panel open or not
	void RoomHereEnd(); // the game ends without a match
	void RoomHereText(); // the row's
	bool RoomHereMade(); // there's one of this console, with its dialog open or not
	// CPU thread (compilation 42): the Parches tab's row, which the u64 state can't carry: "Parche 1 de 3:  < name >  Sí" and its
	// description.
	void SetPatchMenuText(const std::string& label, const std::string& description);
	// CPU thread (compilation 44): any row's own text, for the rows whose values are names (Extras, Cambiar disco).
	void SetRowText(unsigned row, const std::string& label, const std::string& description);
	// CPU thread (compilation 58): when the chosen save state slot was saved ("19/10 a las 02:31"; empty for an empty slot).
	void SetStateSlotDate(const std::string& date);
} // namespace PS4GameMenu
