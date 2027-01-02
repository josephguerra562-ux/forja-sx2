// SPDX-License-Identifier: GPL-3.0+
// Forja SX2: the launcher's Settings page, saved as /data/ForjaSX2/ajustes.ini ("key=value" lines).
// These are the defaults for every game. A game's own gamesettings/<serial>_<crc>.ini (written by the
// pause menu's CPU speed row) still wins for that game, because it is PCSX2's game settings layer.
#pragma once

#include <algorithm>
#include <cstdio>
#include <cstring>

namespace ForjaSettings
{
	constexpr const char* Path = "/data/ForjaSX2/ajustes.ini";
	// GSHardwareDownloadMode values for the readback choices: Enabled, Unsynchronized, NoReadbacks.
	constexpr int ReadbackModes[] = {0, 3, 2};
	// Analog sensitivity steps, in percent (133 is PCSX2's default for DualShock 2 pads).
	constexpr int StickSteps[] = {100, 110, 120, 133, 140, 150, 160, 170, 180, 190, 200};
	constexpr const char* SameBios = "="; // 702 in the app: bios_rooms, the one of playing
	constexpr int StickStepCount = static_cast<int>(sizeof(StickSteps) / sizeof(StickSteps[0]));

	// Compilation 146 (Joseph, 2026-11-18: "una configuración base ... que corra bien para casi todos los juegos ... cuando se actualice
	// forja, forzarles a esa actualización general y luego ya, que configure"): the base of the files written before it is put back
	// once (Load: `migrated`; main.cpp saves it and clears the players' old per-game CPU and skip keys, keeping a copy).
	constexpr int BaseVersion = 149; // 149 in the app: the PS2 CPU "native with a fallback" (147: native, the automático off)

	struct Values
	{
		// EECycleRate, -6..3. Compilation 45: -6 (27 %) was the default, as God of War II measured best (98 %, 2026-10-17)
		// and Crash Nitro Kart kept its own speed at it (2026-10-18); a game that needs more gets it in L3+R3, for that game.
		// Compilation 58: -4 (36 %), with the CPU automático below (27 %) under it. At 27 % the automatic speed had nowhere to
		// go; at 36 % a game gets a third more PS2 CPU where the PS4 has room for it, and comes down to 27 % by itself in its
		// heavy scenes: the recipe God of War II and Crash Nitro Kart's factory profiles have used since build 46 (~41 frames a
		// second in GoW2's Colossus fight). A player's ajustes.ini keeps what it says.
		// Compilation 146: the base is 100 % (the PS2's own) with the CPU automático down to 31 %: with the cycle skip Al vuelo taking
		// the EE's work first, a lower CPU took frames away from the games that don't need it (God of War II, the 143: 35.1 FPS at
		// 100 %, 33.5 at 57 %, the same place) and the automático still brings it down for the ones that do (Dragon Ball 58 -> 89 %,
		// Guitar Hero 93 -> 100 %).
		int ee_rate = 0;
		// [Forja] CpuAuto for every game without its own (compilation 45): 0 off, -1..-6 the lowest EE rate it may step down
		// to (main.cpp, UpdateCpuAuto). -6: a game raised above 27 % in L3+R3 comes back down in its heavy scenes.
		// 149 in the app (Joseph, 2026-11-19: "Sí, nativa con respaldo"): the PS2 CPU at 100 % while the game runs at full speed; one step
		// down only when the EE holds it back 3 s with the cycle skip at its top, and back up when there is room (CpuAutoSube). Down to 31 %.
		// The 147 had it off (native always): the 148 on the console, GTA at 85 % and Guitar Hero at 92 % with the EE holding them back.
		int cpu_auto = -5;
		int version = 0; // compilation 146: the base the file was written with (BaseVersion)
		bool migrated = false; // Load put the new base back: save it
		int upscale = 1;      // internal resolution, 1..4
		int aspect = 1;       // AspectRatioType: 0 Stretch, 1 Auto, 2 4:3, 3 16:9, 4 10:7
		bool overlay = true;  // FPS counter when a game starts
		int stick = 133;      // analog sensitivity, percent
		bool fast_cdvd = false;
		bool fast_boot = true;
		// GPU readbacks: 0 accurate (waits for the GPU), 1 don't wait (Unsynchronized), 2 none (NoReadbacks).
		int readback = 0;
		// Automatic video mode: while a game decodes a movie, run the EE at 50 % (EECycleRate -3).
		bool video_mode = true;
		// Frame generation (AMD FSR3 interpolation): a game steady at 30 fps is shown at 60. Off until tested on the console.
		bool frame_gen = false;
		// Compilation 53: what opens the emulator's menu while playing: 0 L3+R3, 1 a click on the touchpad's right half (its left
		// half stays the PS2's Select), 2 both.
		int menu_button = 0;
		// 2026-10-19: the emulator's language (ForjaLang.h code, "" until one is picked) and whether the library asks for it
		// at every start (Joseph: "al inicio de cada sesión te pide el idioma").
		char language[8] = "";
		bool ask_language = true;
		// Compilation 97: a second folder the library lists games from, besides /data/ForjaSX2/roms ("" none). Inside the app
		// the USB drives are /usb0../usb7.
		char games_folder[192] = "";
		// Compilation 98: which games the library lists: 0 all, 1 the internal folder's, 2 the chosen folder's (Joseph, 2026-10-30:
		// "solo interno, solo son los juegos internos; los USB, solo los de USB, o jugar en todas").
		int games_source = 0;
		// Compilation 143 (Joseph, 2026-11-18): the library's design (ForjaLibraryStyle.h); compilation 145: 0 "Original de Forja" (the grid)
		// or 1 "Carrusel" (the drum), and its color (0 Azul, 1 Morado, 2 Rojo, 3 Verde, 4 Naranja).
		int style = 0;
		int color = 0;
		bool dpad_stick = false; // 627 in the app: the d-pad and the left stick in each other's place, in every game without its own choice
		int vibration = 2; // 695 in the app: how much the controller vibrates (ForjaVibracion.h), ditto
		int game_language = -1; // 557 in the app: the PS2's language the games are told (0 Japanese .. 7 Portuguese); -1 the BIOS's own
		// 702 in the app (Joseph, 2027-01-01: "unas para jugar otras para online"): the files' names in the BIOS folder. bios_play: "" the
		// first one there. bios_rooms, for the rooms this player makes: "" asks when there's more than one, SameBios, or a file.
		char bios_play[128] = "";
		char bios_rooms[128] = "";
		bool from_file = false;
	};

	inline Values Clamp(Values v)
	{
		v.ee_rate = std::clamp(v.ee_rate, -6, 1); // 522 in the app: the row offers 130 % since the 219, and it was lost here
		v.cpu_auto = std::clamp(v.cpu_auto, -6, 0);
		v.upscale = std::clamp(v.upscale, 1, 4);
		v.aspect = std::clamp(v.aspect, 0, 4);
		v.stick = std::clamp(v.stick, 100, 200);
		v.readback = std::clamp(v.readback, 0, 2);
		v.menu_button = std::clamp(v.menu_button, 0, 2);
		v.games_source = std::clamp(v.games_source, 0, 2);
		v.style = std::clamp(v.style, 0, 1);
		v.color = std::clamp(v.color, 0, 4);
		v.game_language = std::clamp(v.game_language, -1, 7);
		// Compilation 146 (Joseph: "cargar rápido los discos ... lectura de la gráfica, que siempre es sin esperar, el más rápido, modo
		// video automático ... una mejora permanente, no quiero que se muestre"): fixed for every game and off the Settings page;
		// frame generation is a game's own choice (L3+R3, or Options on the library), never a default for all.
		v.fast_cdvd = true;
		v.readback = 1;
		v.video_mode = true;
		v.frame_gen = false;
		return v;
	}

	inline Values Load()
	{
		Values v;
		v.version = BaseVersion;
		std::FILE* file = std::fopen(Path, "r");
		if (!file)
			return Clamp(v);
		v.version = 0;
		v.from_file = true;
		char line[256];
		while (std::fgets(line, sizeof(line), file))
		{
			char key[32] = {};
			int value = 0;
			char code[8] = {};
			if (std::sscanf(line, " idioma = %7[a-z]", code) == 1)
			{
				std::snprintf(v.language, sizeof(v.language), "%s", code);
				continue;
			}
			char folder[sizeof(v.games_folder)] = {};
			if (std::sscanf(line, " carpeta_juegos = %191[^\r\n]", folder) == 1)
			{
				std::snprintf(v.games_folder, sizeof(v.games_folder), "%s", folder);
				continue;
			}
			char bios[sizeof(v.bios_play)] = {};
			if (std::sscanf(line, " bios_jugar = %127[^\r\n]", bios) == 1) // 702
			{
				std::snprintf(v.bios_play, sizeof(v.bios_play), "%s", bios);
				continue;
			}
			if (std::sscanf(line, " bios_salas = %127[^\r\n]", bios) == 1)
			{
				std::snprintf(v.bios_rooms, sizeof(v.bios_rooms), "%s", bios);
				continue;
			}
			if (line[0] == ';' || line[0] == '#' || std::sscanf(line, " %31[a-z_] = %d", key, &value) != 2)
				continue;
			if (!std::strcmp(key, "ee_rate"))
				v.ee_rate = value;
			else if (!std::strcmp(key, "cpu_auto"))
				v.cpu_auto = value;
			else if (!std::strcmp(key, "upscale"))
				v.upscale = value;
			else if (!std::strcmp(key, "aspect"))
				v.aspect = value;
			else if (!std::strcmp(key, "overlay"))
				v.overlay = value != 0;
			else if (!std::strcmp(key, "stick"))
				v.stick = value;
			else if (!std::strcmp(key, "fast_cdvd"))
				v.fast_cdvd = value != 0;
			else if (!std::strcmp(key, "fast_boot"))
				v.fast_boot = value != 0;
			else if (!std::strcmp(key, "readback"))
				v.readback = value;
			else if (!std::strcmp(key, "video_mode"))
				v.video_mode = value != 0;
			else if (!std::strcmp(key, "frame_gen"))
				v.frame_gen = value != 0;
			else if (!std::strcmp(key, "menu_boton"))
				v.menu_button = value;
			else if (!std::strcmp(key, "preguntar_idioma"))
				v.ask_language = value != 0;
			else if (!std::strcmp(key, "origen_juegos"))
				v.games_source = value;
			else if (!std::strcmp(key, "estilo"))
				v.style = value;
			else if (!std::strcmp(key, "color"))
				v.color = value;
			else if (!std::strcmp(key, "idioma_juegos"))
				v.game_language = value;
			else if (!std::strcmp(key, "cruceta_palanca")) // 627
				v.dpad_stick = value != 0;
			else if (!std::strcmp(key, "vibracion")) // 695
				v.vibration = value < 0 || value > 3 ? 2 : value;
			else if (!std::strcmp(key, "version"))
				v.version = value;
		}
		std::fclose(file);
		if (v.version < BaseVersion)
		{
			// Compilation 146: an older file gets the new base once; what is the player's own taste (language, folder, style, button,
			// stick, overlay, aspect) stays. 147 in the app: the CPU native; 149: with the CPU automático as its fallback (down to 31 %).
			// A 146 file or newer keeps its resolution.
			if (v.version < 146)
				v.upscale = 1;
			v.ee_rate = 0;
			v.cpu_auto = -5;
			v.version = BaseVersion;
			v.migrated = true;
		}
		return Clamp(v);
	}

	// Written through a temporary file and a rename, so closing the app mid-write keeps the old file.
	inline bool Save(const Values& in)
	{
		const Values v = Clamp(in);
		const char* temporary = "/data/ForjaSX2/ajustes.ini.tmp";
		std::FILE* file = std::fopen(temporary, "w");
		if (!file)
			return false;
		std::fprintf(file,
			"; Forja SX2: ajustes para todos los juegos (pestaña Ajustes de la biblioteca)\n"
			"ee_rate=%d\nupscale=%d\naspect=%d\noverlay=%d\nstick=%d\nfast_cdvd=%d\nfast_boot=%d\nreadback=%d\nvideo_mode=%d\n"
			"frame_gen=%d\ncpu_auto=%d\nmenu_boton=%d\nidioma=%s\npreguntar_idioma=%d\ncarpeta_juegos=%s\norigen_juegos=%d\n"
			"estilo=%d\ncolor=%d\nidioma_juegos=%d\ncruceta_palanca=%d\nvibracion=%d\nbios_jugar=%s\nbios_salas=%s\nversion=%d\n",
			v.ee_rate, v.upscale, v.aspect, v.overlay ? 1 : 0, v.stick, v.fast_cdvd ? 1 : 0, v.fast_boot ? 1 : 0,
			v.readback, v.video_mode ? 1 : 0, v.frame_gen ? 1 : 0, v.cpu_auto, v.menu_button, v.language, v.ask_language ? 1 : 0,
			v.games_folder, v.games_source, v.style, v.color, v.game_language, v.dpad_stick ? 1 : 0, v.vibration, v.bios_play, v.bios_rooms, BaseVersion);
		const bool written = std::fclose(file) == 0;
		return written && std::rename(temporary, Path) == 0;
	}
} // namespace ForjaSettings
