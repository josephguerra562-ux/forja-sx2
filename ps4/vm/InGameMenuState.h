// SPDX-License-Identifier: GPL-3.0+
// (AI-assisted) Atomic CPU-to-GS menu snapshot, independent of renderer headers.
#pragma once

#include <algorithm>
#include <atomic>
#include <cstdint>

namespace PS4GameMenu
{
	// Forja SX2: rows of the L3+R3 menu, in the order of its tabs (compilation 35: four tabs, as Dolphin groups its quick
	// menu, instead of one list of fifteen rows; compilation 42: a fifth, Parches).
	enum InGameMenuRow : unsigned
	{
		// Partida
		ROW_RESUME = 0,
		ROW_GO_ON_WITHOUT, // 655 in the app: online, without the player who doesn't come (main.cpp, OnlineWaiting)
		ROW_LEAVE_ROOM, // 655 in the app: out of the room, and the game goes on alone
		ROW_COME_BACK, // 675 in the app: and back to it, when it was the network's fault
		ROW_SAVE_STATE,
		ROW_LOAD_STATE,
		ROW_RESTART,
		ROW_CHANGE_DISC, // compilation 44
		ROW_PLAYERS, // 563 in the app: how many play in this console (main.cpp, PublishPlayersText)
		ROW_ACHIEVEMENTS, // 570 in the app: the game's in RetroAchievements (main.cpp, PublishAchievementsText)
		ROW_BUTTONS, // 579 in the app: what each button of the controller does in this game (ForjaBotones.h)
		ROW_STICK_DPAD, // 627 in the app: the d-pad and the left stick in each other's place (ditto)
		ROW_VIBRATION, // 695 in the app: how much the controller vibrates (ForjaVibracion.h)
		// 723 in the app: the speedrun timer (pcsx2/ForjaCrono.h), its buttons and the game's best run.
		ROW_TIMER,
		ROW_TIMER_BUTTONS,
		ROW_TIMER_PLACE,
		ROW_TIMER_BEST,
		// Imagen
		ROW_RESOLUTION,
		ROW_ASPECT,
		ROW_BRIGHTNESS, // 579 in the app
		ROW_SHARPNESS, // compilation 44
		ROW_DEINTERLACE, // compilation 104
		ROW_TEXTURE_FILTER, // compilation 104
		ROW_SCREEN_FILTER, // 663 in the app: PCSX2's TV shaders (main.cpp, ForjaScreenFilterSteps)
		// 625 in the app (the players, 2026-12-31): PCSX2's texture packs. In No tocar from 59, hidden since the 405; back here once a pack that
		// doesn't fit leaves the rest of the game as it is instead of closing the app (pcsx2/GS/Renderers/HW/ForjaTexturas.h).
		ROW_TEXTURES,
		// Compilation 61 (Joseph, 2026-10-20: "esa no le pongas como no tocar, déjale donde estaba antes"): back from No tocar.
		ROW_FRAME_GEN,
		// 229 in the app: "Cuadros generados" ([Forja] FGPase): Nuevos ("Generación v2", ps4/core/framegen/ForjaFrameGenV2.h) or Clásicos
		// (the 136 pass), changed during the game so the two can be compared in the same place.
		ROW_FG_PASS,
		ROW_OVERLAY,
		// Rendimiento
		ROW_EE_RATE,
		ROW_CPU_AUTO,
		ROW_CYCLE_SKIP, // compilation 100
		ROW_SPEED_LIMIT, // compilation 100
		// 404 in the app: "60 FPS donde quepa" ([Forja] CuadroLibre), only for the games whose profile says where they wait (Bully).
		ROW_FREE_FRAME,
		// 439 in the app: "FPU exacto" (compilation 120, main.cpp, PublishFpuExactText), from "No tocar": only in the games whose GameDB entry
		// asks for it, or where it is on.
		ROW_FPU_EXACT,
		ROW_VIDEO_MODE,
		ROW_CORES,
		// Compilation 47 here; No tocar from 59 to 74. 1.06 (Joseph, 2026-10-21: "lo coloquemos en el lugar que debe estar"):
		// back here, once the guard of 73 kept Dragon Ball at full speed without the flicker.
		ROW_GS_SKIP,
		// Compilation 131: "Modo seguro" ([Forja] ModoSeguro): No / Parcial / Total. The improvements that were rows of No tocar are on for
		// every game and hidden (RowHidden, below); this is the one switch a player has when a game misbehaves with them.
		ROW_SAFE_MODE,
		// Extras (compilation 42 "Parches", 44 "Extras"): the game's patch groups one at a time (main.cpp, PublishPatchMenuText)
		// and where the recommended settings come from
		ROW_PATCH,
		// Compilation 58, in No tocar from 59; 556 in the app (Joseph, 2026-12-28: "vuelvas a agregar el tema de los trucos"): back in Extras,
		// with the game's own button codes by groups (ForjaTrucos.h) and the player's .pnach ones as the last group.
		ROW_CHEAT_GROUP,
		ROW_CHEATS,
		// 557 in the app (Joseph, 2026-12-28: "se puede descargar para todos los juegos y que puedan poner sus propios trucos"): this game's
		// memory cheats from a collection on GitHub (PatchDownload.cpp, FetchCheats), and one of the player's own, with the console's keyboard.
		ROW_CHEAT_FETCH,
		ROW_CHEAT_WRITE,
		// 626 in the app (the players, 2026-12-31): the 128 MB of a developers' PS2, that some mods ask for (pcsx2/Memory.cpp, memSetExtraMemMode).
		ROW_BIG_MEMORY,
		ROW_RECOMMENDED,
		// Compilation 82: the Guitar Hero games' crowd, drawn in software once every N of its passes (main.cpp, PublishCrowdText).
		// Compilation 83 (Joseph, 2026-10-24: "solo es para Guitar Hero, no es para todos los juegos"): in Extras, not Rendimiento.
		ROW_CROWD,
		ROW_ROOM, // 656 in the app: a room for this game, made from it (GameMenu.cpp, OnlineRoom)
		ROW_OPEN_ROOMS, // 646 in the app: somebody opened a room of a game that this player has: to the library's list (main.cpp, PublishOpenRoomsText)
		// 682 in the app, the voice of an online match's room (ForjaVozPS4.h): the microphone, how loud the others are, and each one of them. Only
		// inside a room, and the four places' only for whoever is there.
		ROW_VOICE_MIC,
		ROW_VOICE_VOLUME,
		ROW_VOICE_P1,
		ROW_VOICE_P2,
		ROW_VOICE_P3,
		ROW_VOICE_P4,
		// Compilation 144: playing on the network (main.cpp, PublishNetText): No / Internet (the game's own online, on a fans' server) /
		// Sala LAN (its LAN mode with friends over the internet, ps4/vm/ForjaLan.cpp); the server's DNS; the room's host and key;
		// and whether the router's port may be opened (UPnP).
		ROW_NET_MODE,
		ROW_NET_DNS,
		ROW_NET_HOST,
		ROW_NET_KEY,
		ROW_NET_UPNP,
		// No tocar (compilation 53, Joseph's name): the labs the games are measured with, apart so nobody takes them for settings.
		// Compilation 59 (Joseph, 2026-10-19: "eso es por no tocar hasta no haber pulido"): frame skip and HD textures (in Imagen since the 625)
		// too, until they are tested and polished; God of War II closed four times that day with them on. (Frame generation
		// was here in 59 and 60.) Compilation 62: frame skip stays here with its new skip (Joseph: "es una opción de no tocar").
		// (Frame skip was here from 59 to 74.)
		ROW_VU1_FILTER,
		ROW_GS_FILTER, // compilation 51
		// Compilation 116: "Grabar dibujos en otro hilo", the GS recorder (GS/Renderers/Vulkan/ForjaVkRecorder.h), here until it is
		// measured in the six test games ([Forja] GrabarEnOtroHilo).
		ROW_DRAW_THREAD,
		// Compilation 117: "Dibujo por software con traductor", the software draws' JIT (GS/Renderers/SW/GSDrawScanline.cpp),
		// here until it is measured ([Forja] TraductorSoftware).
		ROW_SW_JIT,
		// Compilation 120 (Joseph, 2026-11-04: "las mejoras para medirlas"): "FPU exacto", PCSX2's full FPU mode (the EE's
		// floating point in double precision, x86/iFPUd.cpp) that the GameDB turns on in some games (Bully, for one bottle in
		// chapter 2); and "Escrituras rápidas del IOP" ([Forja] IopRapido, pcsx2/IopMem.cpp). Both measured with vm-sampler.
		// (439 in the app: "FPU exacto" went to Rendimiento, above: "No tocar" is hidden since the 405, and Bully's bottle needs it.)
		ROW_IOP_FAST,
		// Compilation 122 (Joseph, 2026-11-07, Shadow of the Colossus: "aumentan los FPS pero disminuye la velocidad"): "IOP dormido en el
		// juego" (the IOP's sleep of compilation 67, until now in movies only; [Forja] IopDormido) and "CPU automático vuelve a subir"
		// ([Forja] CpuAutoSube), main.cpp. Its third, "Salto Auto afinado", went in the 146 (app): it tuned the old cycle skip Auto,
		// removed in the 140, and had nothing left to do.
		ROW_IOP_SLEEP,
		ROW_CPU_AUTO_UP,
		// Compilation 124: "Revisión rápida del código" ([Forja] RevisionRapida): the EE recompiler without the check of every block's
		// code (x86/ix86-32/iR5900.cpp, g_ps4_skip_smc_checks; until now only by FTP with vm-skip-smc). Off until each game is tested.
		ROW_FAST_CODE_CHECK,
		// Compilation 126: "VU1 rápido", the microVU's flag hack on and its clamping off for this game (the profile's [EmuCore/Speedhacks]
		// vuFlagHack and [EmuCore/CPU/Recompiler] vu1Overflow, which win over the GameDB: God of War II's turns the flag hack off).
		ROW_VU1_FAST,
		// Compilation 127: "Efectos listos al arrancar" ([Forja] EfectosListos): the effects (Vulkan pipelines) this game used in
		// earlier sessions are made at its start, before it asks for them (GSDeviceVK.cpp, ForjaEffectsTick). Off until measured.
		ROW_EFFECTS_AHEAD,
		// Compilation 128: "Refrescos sin repetir", PCSX2's [EmuCore/GS] SkipDuplicateFrames for this game: a vsync that only repeats the
		// game's last frame is not presented again (Shadow of the Colossus: each frame lasts 3-4 vsyncs). Off until measured.
		ROW_SKIP_REPEATS,
		// Compilation 128: "CPU sin tirones" ([Forja] CpuSinTirones): a change of the PS2 CPU speed patches the EE blocks' cycle adds in
		// place instead of throwing away all the translated code (x86/ix86-32/iR5900.cpp). Off until measured.
		ROW_CPU_SEAMLESS,
		// Compilation 130: "Disco sin esperas" ([Forja] DiscoSinEsperas): a sector not here yet from the console's disc makes the read come
		// back later in the PS2's time instead of the emulator standing still (pcsx2/CDVD/CDVD.cpp). Off until measured.
		ROW_DISC_NO_WAIT,
		// Compilation 132, in sight and off until each was tried on the console; compilation 134, on and hidden like the rows above:
		// "Código listo al arrancar" ([Forja] CodigoListo), "Saltos rápidos del VU1" ([Forja] SaltosVU1) and "Empujón de cuadros"
		// ([Forja] EmpujonCuadros); ForjaGameProfile.h says what each is.
		ROW_CODE_AHEAD,
		ROW_VU_JUMPS,
		ROW_FRAME_PUSH,
		// Compilation 136: "Cuadros generados con margen" ([Forja] FGConMargen), in sight and off until it is tried on the console.
		ROW_FG_MARGIN,
		// 224 in the app: "Gráficos ligeros" (main.cpp: [EmuCore/GS] hw_mipmap off and accurate_blending_unit Minimum for this game),
		// in sight: an experiment that changes the picture.
		ROW_LIGHT_GFX,
		// 322 in the app (test version): "Dibujo repetido" ([Forja] GSDibujoRepetido, pcsx2/ForjaGsRepeat.h), in sight: No / Medir / Sí /
		// A/B. Dragon Ball's profile measures (1); the other games have it off.
		ROW_GS_REPEAT,
		// Reportes (compilation 86, Joseph, 2026-10-24: "entre no tocar y sistema ... para que diga reportes"; until 85 in Sistema)
		ROW_REPORT, // compilation 77: "Reportar este juego" (main.cpp, SendReport; ForjaReport.cpp)
		// Compilation 80: what went wrong, for the report: the picture, the sound and the controls are what no meter sees.
		ROW_REPORT_ISSUE,
		ROW_REPORT_COMMENT, // compilation 86: the player's comment, written with the PS4's keyboard (main.cpp, ForjaKeyboard)
		ROW_REPORT_WHERE, // compilation 88: where on the screen or when it shows, chosen with Left/Right (main.cpp, REPORT_WHERE)
		// Sistema
		ROW_RESET_PROFILE,
		ROW_LIBRARY,
		ROW_EXIT,
		ROW_COUNT
	};

	constexpr unsigned TAB_COUNT = 8;
	constexpr unsigned TAB_PATCHES = 3;
	constexpr unsigned TAB_ONLINE = 4;  // the 145 (Joseph, 2026-11-18): "otro apartado debajo de extras ... el juego en línea"
	constexpr unsigned TAB_LAB = 5;     // compilation 53: "No tocar"
	constexpr unsigned TAB_REPORTS = 6; // compilation 86: "Reportes"
	// The first row of each tab, and ROW_COUNT after the last.
	constexpr unsigned TAB_FIRST_ROW[TAB_COUNT + 1] = {ROW_RESUME, ROW_RESOLUTION, ROW_EE_RATE, ROW_PATCH, ROW_ROOM, ROW_VU1_FILTER,
		ROW_REPORT, ROW_RESET_PROFILE, ROW_COUNT};

	constexpr unsigned TabOfRow(unsigned row)
	{
		unsigned tab = 0;
		while (tab + 1 < TAB_COUNT && row >= TAB_FIRST_ROW[tab + 1])
			tab++;
		return tab;
	}

	// Compilation 131 (Joseph, 2026-11-13: "siempre en sí, de fábrica, y que no esté al ojo público"): the improvements measured as rows of
	// No tocar are on for every game (ForjaGameProfile::Load) and their rows are hidden, so nobody turns off what makes the games run. The
	// lab's file, /data/ForjaSX2/pruebas.ini with [Forja] MostrarFilas = 1, shows them again on that console (main.cpp, ApplyGameProfile).
	// "FPU exacto" is in Rendimiento since the 439: it is the GameDB's accuracy fix, not one of these.
	inline std::atomic<bool> g_lab_rows_shown{false};
	inline std::atomic<bool> g_free_frame_offered{false}; // 404 in the app: this game's profile has it
	inline std::atomic<bool> g_cheat_groups_offered{false}; // 556 in the app: this game has more than one group of cheats
	inline std::atomic<bool> g_fpu_exact_offered{false}; // 439 in the app: the GameDB asks for it in this game, or it is on

	inline std::atomic<bool> g_players_offered{true}; // 563 in the app: a PS2 game
	inline std::atomic<bool> g_open_rooms_offered{false}; // 646 in the app: there is one that they can go into

	// 655 in the app: a match with other consoles.
	enum class Match : int
	{
		None,
		On,
		Alone, // the room ended and the game goes on
	};
	inline std::atomic<Match> g_match{Match::None};
	inline std::atomic<bool> g_go_on_offered{false}; // somebody doesn't come, and there are more than two
	inline std::atomic<bool> g_come_back_offered{false}; // 675: the room may be there yet
	inline std::atomic<bool> g_room_offered{false}; // 656: this game can be played in a room
	inline std::atomic<unsigned> g_timer_offered{0}; // 723: bit 0, the timer is on (its buttons); bit 1, there is a best run

	// 568 in the app, 655 here: the rows that stay in a match. Only the picture's, the controller's, the reports and the way out. Of the rest, some
	// would change the game in one console only (the PS2 CPU's speed, the cheats, a state, another disc, a new start), and others would do nothing
	// now and stay in the player's own profile for later.
	constexpr bool RowStaysInMatch(unsigned row)
	{
		switch (row)
		{
			case ROW_RESUME:
			case ROW_GO_ON_WITHOUT:
			case ROW_LEAVE_ROOM:
			case ROW_COME_BACK:
			case ROW_RESOLUTION:
			case ROW_ASPECT:
			case ROW_BUTTONS: // 579: each console sends what its controller does in the game, already changed
			case ROW_STICK_DPAD: // 627: the same
			case ROW_VIBRATION: // 695: nothing of it goes into the game
			case ROW_BRIGHTNESS:
			case ROW_SHARPNESS:
			case ROW_DEINTERLACE:
			case ROW_TEXTURE_FILTER:
			case ROW_SCREEN_FILTER: // 663: only over the picture on this console's screen
			case ROW_OVERLAY:
			case ROW_VOICE_MIC: // 682: the voice isn't the game's
			case ROW_VOICE_VOLUME:
			case ROW_VOICE_P1:
			case ROW_VOICE_P2:
			case ROW_VOICE_P3:
			case ROW_VOICE_P4:
			case ROW_REPORT:
			case ROW_REPORT_ISSUE:
			case ROW_REPORT_COMMENT:
			case ROW_REPORT_WHERE:
			case ROW_LIBRARY:
			case ROW_EXIT:
				return true;
			default:
				return false;
		}
	}
	inline std::atomic<unsigned> g_voice_offered{0}; // 682 in the app: bit 0, the microphone and the volume; 1-4, each place's voice

	constexpr bool RowIsHiddenLab(unsigned row)
	{
		return row >= ROW_DRAW_THREAD && row <= ROW_FRAME_PUSH; // compilation 134: and the 132's three
	}

	inline bool RowHidden(unsigned row)
	{
		const Match match = g_match.load(std::memory_order_relaxed);
		if (row == ROW_GO_ON_WITHOUT)
			return !g_go_on_offered.load(std::memory_order_relaxed);
		if (row == ROW_COME_BACK)
			return !g_come_back_offered.load(std::memory_order_relaxed);
		if (row == ROW_LEAVE_ROOM)
			return match != Match::On;
		if (match != Match::None && !RowStaysInMatch(row))
			return true;
		if (row == ROW_ROOM)
			return !g_room_offered.load(std::memory_order_relaxed);
		if (row >= ROW_TIMER_BUTTONS && row <= ROW_TIMER_BEST) // 723 in the app
			return !((g_timer_offered.load(std::memory_order_relaxed) >> (row - ROW_TIMER_BUTTONS)) & 1);
		if (row == ROW_FREE_FRAME)
			return !g_free_frame_offered.load(std::memory_order_relaxed);
		if (row == ROW_CHEAT_GROUP)
			return !g_cheat_groups_offered.load(std::memory_order_relaxed);
		if (row == ROW_PLAYERS || row == ROW_ACHIEVEMENTS) // both, for the PS2's games
			return !g_players_offered.load(std::memory_order_relaxed);
		if (row >= ROW_VOICE_MIC && row <= ROW_VOICE_P4) // 682 in the app
			return !((g_voice_offered.load(std::memory_order_relaxed) >> (row < ROW_VOICE_P1 ? 0 : row - ROW_VOICE_P1 + 1)) & 1);
		if (row == ROW_FPU_EXACT)
			return !g_fpu_exact_offered.load(std::memory_order_relaxed);
		if (row == ROW_OPEN_ROOMS)
			return !g_open_rooms_offered.load(std::memory_order_relaxed);
		// 405 in the app (Joseph, 2026-12-22: people left filters on there and asked why some characters weren't drawn): all of "No tocar" is
		// for the lab. What it left on in the players' files goes once (main.cpp, ForjaApplyNoTocar405).
		if (TabOfRow(row) == TAB_LAB)
			return !g_lab_rows_shown.load(std::memory_order_relaxed);
		return RowIsHiddenLab(row) && !g_lab_rows_shown.load(std::memory_order_relaxed);
	}

	// 405 in the app: a section with every row hidden takes no place either.
	inline bool TabHidden(unsigned tab)
	{
		for (unsigned r = TAB_FIRST_ROW[tab]; r < TAB_FIRST_ROW[tab + 1]; r++)
			if (!RowHidden(r))
				return false;
		return true;
	}
	inline unsigned VisibleTabs(unsigned tab) // the sections shown up to this one
	{
		unsigned shown = 0;
		for (unsigned t = 0; t <= tab && t < TAB_COUNT; t++)
			shown += TabHidden(t) ? 0u : 1u;
		return shown;
	}
	inline unsigned FirstShownRow(unsigned tab)
	{
		unsigned row = TAB_FIRST_ROW[tab];
		while (row + 1 < TAB_FIRST_ROW[tab + 1] && RowHidden(row))
			row++;
		return row;
	}

	// The row's place in the list: how many rows are shown before it.
	inline unsigned VisibleIndex(unsigned row)
	{
		unsigned index = 0;
		for (unsigned r = 0; r < row && r < ROW_COUNT; r++)
			index += RowHidden(r) ? 0u : 1u;
		return index;
	}

	struct InGameMenuState
	{
		bool visible = false;
		unsigned selected = 0;
		unsigned upscale = 1;
		unsigned upscale_from = 0; // 464 in the app: the player's own, when the resolution gave way
		unsigned max_upscale = 1;
		unsigned aspect = 1;
		// Forja SX2 (compilation 44): 0 smooth (bilinear), 1 sharp bilinear, 2 AMD CAS, 3 strong CAS, 4 pixels (no filter).
		unsigned sharpness = 0;
		bool show_overlay = true;
		int ee_rate = -1; // Forja SX2: the step of the PS2 CPU's speed, -6..5 (ForjaCpuPs2.h, 628 in the app; up to the 627, EECycleRate)
		// Forja SX2: the game's profile. video: 0 off, 1 100 %, 2 75 %, 3 60 %, 4 50 %, 5 36 %, 6 auto (EE rate during movies).
		unsigned video = 4;
		unsigned frame_gen = 0; // 0 no, 1 yes, 2 fluid (compilation 40), 3 "30 fijos" (540 in the app)
		// cores: 0 global (nucleos.txt), 1 normal, 2 plan B, 3 Apoyo gráfico (224), 4 another plan written by hand (234: no GS aparte).
		unsigned cores = 0;
		// Where each one comes from: 0 global, 1 factory profile, 2 the player's profile (ForjaGameProfile::Origin).
		unsigned video_origin = 0;
		unsigned frame_gen_origin = 0;
		unsigned cores_origin = 0;
		bool has_factory = false;
		bool has_player = false;
		// Forja SX2: save states. slot 0-4 (shown as 1-5), whether it holds a state, and how the last action went.
		unsigned slot = 0;
		bool slot_used = false;
		unsigned action = 0; // StateAction
		// Forja SX2 (compilation 35): the automatic PS2 CPU speed. cpu_auto: 0 off, 1-6 down to EECycleRate -1..-6;
		// cpu_auto_steps: how many steps below the game's own speed it runs right now; and where the setting comes from.
		unsigned cpu_auto = 0;
		unsigned cpu_auto_steps = 0;
		unsigned cpu_auto_origin = 0;
		// Forja SX2 (compilation 47): "Saltar cuadros" (GS frame skip): 0 no, 1 auto, 2 one frame in two; whether it skips now.
		unsigned gs_skip = 0;
		bool gs_skip_active = false;
		unsigned gs_skip_origin = 0;
	};

	// What the last save state action did, for the rows' descriptions.
	enum StateAction : unsigned
	{
		STATE_NONE = 0,
		STATE_SAVED,
		STATE_SAVE_FAILED,
		STATE_LOAD_FAILED,
		STATE_EMPTY,
		STATE_LOAD_DAMAGED, // compilation 61: it loaded, broke the game, and Forja went back to the moment before
	};

	// 227 in the app: the selected row takes bits 0-6 (ROW_COUNT under 127), and bit 7 is the cores plan's third bit: with two bits the
	// 226's "GS aparte" (4) and "Propio" (5) were shown as "Apoyo gráfico" (3).
	static_assert(ROW_COUNT < 127, "the selected row needs bits 0-6 only");

	constexpr std::uint64_t PackInGameMenuState(InGameMenuState value)
	{
		if (!value.visible)
			return 0;
		const unsigned limit = std::clamp(value.max_upscale, 1u, 4u);
		return static_cast<std::uint64_t>((std::min(value.selected, ROW_COUNT - 1u) + 1u) |
				((std::min(value.cores, 7u) >> 2) << 7) | // 227: the cores plan's third bit
				(std::clamp(value.upscale, 1u, limit) << 8) |
				(limit << 12) |
				(std::min(value.aspect, 4u) << 16) | // three bits (0-4): bit 19 is the skip mode's third (compilation 88)
				((std::min(value.gs_skip, 5u) >> 2) << 19) |
				(value.show_overlay ? (1u << 20) : 0u) |
				(std::min(value.video, 6u) << 24) |
				(std::min(value.video_origin, 2u) << 27) |
				(value.frame_gen == 1 || value.frame_gen == 2 ? (1u << 29) : 0u) |
				(value.frame_gen >= 2 ? (1u << 21) : 0u) | // compilation 40: fluid; 540 in the app: alone, without bit 29, "30 fijos"
				((std::min(value.gs_skip, 5u) & 3u) << 22) | // compilation 47; 82: 3; 88: 4 ("2 de 3"), its third bit at 19; 90: 5
				(std::min(value.frame_gen_origin, 2u) << 30)) |
			(static_cast<std::uint64_t>(std::min(value.cores, 7u) & 3u) << 32) |
			(static_cast<std::uint64_t>(std::min(value.cores_origin, 2u)) << 34) |
			(value.has_factory ? (std::uint64_t{1} << 36) : 0u) |
			(value.has_player ? (std::uint64_t{1} << 37) : 0u) |
			(static_cast<std::uint64_t>(std::min(value.slot, 4u)) << 38) |
			(value.slot_used ? (std::uint64_t{1} << 41) : 0u) |
			(static_cast<std::uint64_t>(std::min(value.action, 7u)) << 42) |
			(static_cast<std::uint64_t>(std::min(value.cpu_auto, 6u)) << 45) |
			(static_cast<std::uint64_t>(std::min(value.cpu_auto_steps, 15u)) << 48) |
			(static_cast<std::uint64_t>(std::min(value.cpu_auto_origin, 2u)) << 52) |
			// Compilation 36: the EE rate in four bits of its own (it had three at bit 21, -3..3); 628 in the app: -6..5.
			(static_cast<std::uint64_t>(std::clamp(value.ee_rate, -6, 5) + 6) << 54) |
			(static_cast<std::uint64_t>(std::min(value.sharpness, 4u)) << 58) | // compilation 44
			(value.gs_skip_active ? (std::uint64_t{1} << 61) : 0u) | // compilation 47
			(static_cast<std::uint64_t>(std::min(value.gs_skip_origin, 2u)) << 62);
	}

	constexpr InGameMenuState UnpackInGameMenuState(std::uint64_t value)
	{
		// These fields occupy FOUR bits, not eight. Reading 0xff here mixed the
		// resolution with its limit (1 became 65), and aspect with overlay (0 became 16).
		const unsigned low = static_cast<unsigned>(value);
		const unsigned selection = low & 0x7fu; // 227: bit 7 is the cores plan's
		const unsigned limit = std::clamp((low >> 12) & 0x0fu, 1u, 4u);
		InGameMenuState state;
		state.visible = selection != 0;
		state.selected = selection ? std::min(selection - 1u, ROW_COUNT - 1u) : 0u;
		state.upscale = std::clamp((low >> 8) & 0x0fu, 1u, limit);
		state.max_upscale = limit;
		state.aspect = std::min((low >> 16) & 0x07u, 4u);
		state.show_overlay = (low & (1u << 20)) != 0;
		state.ee_rate = static_cast<int>(std::min(static_cast<unsigned>((value >> 54) & 0x0fu), 11u)) - 6;
		state.video = std::min((low >> 24) & 0x07u, 6u);
		state.video_origin = std::min((low >> 27) & 0x03u, 2u);
		state.frame_gen = (low & (1u << 29)) == 0 ? ((low & (1u << 21)) != 0 ? 3u : 0u) : (low & (1u << 21)) != 0 ? 2u : 1u;
		state.frame_gen_origin = std::min((low >> 30) & 0x03u, 2u);
		state.cores = static_cast<unsigned>((value >> 32) & 0x03u) | (((low >> 7) & 0x01u) << 2); // 227: three bits
		state.cores_origin = std::min(static_cast<unsigned>((value >> 34) & 0x03u), 2u);
		state.has_factory = (value & (std::uint64_t{1} << 36)) != 0;
		state.has_player = (value & (std::uint64_t{1} << 37)) != 0;
		state.slot = std::min(static_cast<unsigned>((value >> 38) & 0x07u), 4u);
		state.slot_used = (value & (std::uint64_t{1} << 41)) != 0;
		state.action = static_cast<unsigned>((value >> 42) & 0x07u);
		state.cpu_auto = std::min(static_cast<unsigned>((value >> 45) & 0x07u), 6u);
		state.cpu_auto_steps = static_cast<unsigned>((value >> 48) & 0x0fu);
		state.cpu_auto_origin = std::min(static_cast<unsigned>((value >> 52) & 0x03u), 2u);
		state.sharpness = std::min(static_cast<unsigned>((value >> 58) & 0x07u), 4u);
		state.gs_skip = std::min(((low >> 22) & 0x03u) | (((low >> 19) & 0x01u) << 2), 5u);
		state.gs_skip_active = (value & (std::uint64_t{1} << 61)) != 0;
		state.gs_skip_origin = std::min(static_cast<unsigned>((value >> 62) & 0x03u), 2u);
		return state;
	}
} // namespace PS4GameMenu
