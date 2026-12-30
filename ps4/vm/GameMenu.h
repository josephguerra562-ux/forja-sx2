// SPDX-License-Identifier: GPL-3.0+
// (AI-assisted) Small controller-driven launcher for the PS4 VM frontend.
#pragma once
#include "GamePlatform.h"
#include "InGameMenuState.h"
#include "ForjaBotones.h"
#include "ForjaLogros.h"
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
	// 570 in the app, GS thread: the achievements' notices over the game.
	void DrawNotices();
	// CPU thread: the list of the game's achievements over the pause panel; focus is the row under the cursor.
	void SetAchievementList(bool visible, const std::string& game, const std::string& summary, const std::vector<ForjaLogros::Logro>& all, size_t focus);
	// 579 in the app, CPU thread: the list of the controller's buttons over the pause panel; focus is the row under the cursor.
	void SetButtonList(bool visible, const std::string& game, const ForjaBotones::Mapa& map, unsigned focus);
	// CPU thread: publish the pause panel and request a presentation while paused (a state with visible = false hides it).
	void SetInGameMenu(const InGameMenuState& state);
	// CPU thread (compilation 42): the Parches tab's row, which the u64 state can't carry: "Parche 1 de 3:  < name >  Sí" and its
	// description.
	void SetPatchMenuText(const std::string& label, const std::string& description);
	// CPU thread (compilation 44): any row's own text, for the rows whose values are names (Extras, Cambiar disco).
	void SetRowText(unsigned row, const std::string& label, const std::string& description);
	// CPU thread (compilation 58): when the chosen save state slot was saved ("19/10 a las 02:31"; empty for an empty slot).
	void SetStateSlotDate(const std::string& date);
} // namespace PS4GameMenu
