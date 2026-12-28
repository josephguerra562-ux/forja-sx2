// SPDX-License-Identifier: GPL-3.0+
// Forja SX2 (2026-12-22): "Prueba automática". Joseph: "quiero automatizar bastante las pruebas... que tú hagas todas las
// pruebas, sin necesidad que yo toque o mueva algo". With /data/ForjaSX2/autoprueba.ini (the PC writes it by FTP:
// herramientas/autoprueba/autoprueba.py in the lab) Forja opens each step's game by itself, without the library, loads the
// step's save state, lets the game run the step's seconds and starts again for the next step; after the last one it goes back
// to the library (or closes). Without the file nothing changes (new automatic things ship off).
//
// The file, one key per line ('#' or ';' start a comment):
//   plan=20261222-1530             the plan's name; a new name starts the list again
//   vence=1766500000               seconds since 1970 (std::time): after that the file is ignored and renamed .vencida
//   al_terminar=biblioteca         or "salir": what the app does after this build's last step
//   paso=SCES-53326|5|300|325,327  game (serial or full path) | save state slot (1-5, 0 = none) | seconds | builds (empty = all)
// A fifth part, only followed by a build made on the lab's PC (ForjaLaboratorio.h), has the step's options, separated by ';':
//   Forja/VU1RecorteMano=3         a key over the game's profile for this step (repeated, a list: Patches/Enable=60 FPS)
//   boton@5=cross:0.3              at 5 s of the measure, a button pressed 0.3 s (0.2 without the length)
//   palo@20=0,-100:8               the left stick, x,y from -100 to 100, for 8 s
//   camara@20=100,0:0.5           390: the right stick, the same way
//   foto@30                        the game's picture to laboratorio/fotos
//   guardar@60=5                   a save state into an empty slot (one with a state is never written over)
//                                  or sooner, when /data/ForjaSX2/autoprueba-guardar.txt appears (392)
//   cargar@22=5                    526: a save state loaded again in the middle of the step (the clock goes on)
//   Laboratorio/Importar=<file>    565: its saves into memcards/LabPrueba.ps2 before the game starts (with MemoryCards/Slot1_Filename)
//
// Progress (/data/ForjaSX2/autoprueba-estado.txt) is per plan and, inside it, one line per build ("c325=2,0": next step,
// running), so each test build installed runs the list once, also when an earlier build is installed again. A new plan name
// starts every build again. A step marked as running when the app starts again never ended (the app closed, crashed or
// hung): it is written down as "cortada" and the list goes on; every step is tried once, so there is no loop. Every write is
// flushed to the disk (fsync) before the step goes on: a PS4 frozen by a step and switched off by hand must not run it again.
// The player stops the list from the game's menu (Biblioteca or Salir): the file becomes autoprueba.cancelada.
//
// The parsing and the progress have no PS4 code: herramientas/autoprueba/prueba_autoprueba.cpp in the lab checks them on a PC.
#pragma once

#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <string>
#include <unistd.h>
#include <vector>

namespace ForjaAutotest
{
	inline constexpr const char* PlanPath = "/data/ForjaSX2/autoprueba.ini";
	inline constexpr const char* ProgressPath = "/data/ForjaSX2/autoprueba-estado.txt";
	inline constexpr const char* ResultPath = "/data/ForjaSX2/autoprueba-resultado.txt";
	inline constexpr const char* Folder = "/data/ForjaSX2";
	inline constexpr int MaxSteps = 32;
	inline constexpr size_t MaxBuildsKept = 64;
	inline constexpr int MaxSeconds = 3 * 60 * 60;

	struct IniKey
	{
		std::string section, key, value;
	};

	struct Action
	{
		enum Kind
		{
			Button,
			Stick,
			Camera, // 390: the right stick
			Photo,
			Save,
			Load, // 526
		};
		Kind kind = Button;
		double at = 0.0; // seconds of the measure
		double length = 0.0;
		std::string button;
		int x = 0, y = 0;
		int slot = 0;
		int player = 0; // 563: boton2@, palo3@, camara4@; no number, the first
	};

	struct Step
	{
		std::string game; // serial (SCES-53326) or full path
		int slot = 0; // 1-5; 0: no save state, the clock starts with the game
		int seconds = 300;
		std::vector<int> builds; // empty: every build
		std::vector<IniKey> keys; // the fifth part's
		std::vector<Action> actions;
	};

	struct Plan
	{
		std::string id;
		long long expires = 0; // 0: never
		bool exit_at_end = false;
		std::vector<Step> steps;
	};

	struct BuildProgress
	{
		int build = -1;
		int next = 0; // the step that runs (running) or the first not tried yet
		bool running = false;
	};

	struct Progress
	{
		std::string plan;
		std::vector<BuildProgress> builds; // one per build that started this plan

		BuildProgress Get(int build) const
		{
			for (const BuildProgress& entry : builds)
				if (entry.build == build)
					return entry;
			BuildProgress fresh;
			fresh.build = build;
			return fresh;
		}

		void Set(const BuildProgress& entry)
		{
			for (BuildProgress& kept : builds)
			{
				if (kept.build == entry.build)
				{
					kept = entry;
					return;
				}
			}
			if (builds.size() >= MaxBuildsKept)
				builds.erase(builds.begin());
			builds.push_back(entry);
		}
	};

	inline std::string Trim(const std::string& text)
	{
		size_t begin = 0, end = text.size();
		while (begin < end && std::isspace(static_cast<unsigned char>(text[begin])))
			++begin;
		while (end > begin && std::isspace(static_cast<unsigned char>(text[end - 1])))
			--end;
		return text.substr(begin, end - begin);
	}

	// Whole decimal number (optional sign only for "vence"); false for anything else, so a typo is never read as 0.
	inline bool ParseNumber(const std::string& text, long long& value, bool allow_negative = false)
	{
		const std::string trimmed = Trim(text);
		if (trimmed.empty() || trimmed.size() > 18)
			return false;
		size_t i = 0;
		bool negative = false;
		if (allow_negative && trimmed[0] == '-')
		{
			negative = true;
			i = 1;
		}
		if (i >= trimmed.size())
			return false;
		long long result = 0;
		for (; i < trimmed.size(); ++i)
		{
			if (trimmed[i] < '0' || trimmed[i] > '9')
				return false;
			result = result * 10 + (trimmed[i] - '0');
		}
		value = negative ? -result : result;
		return true;
	}

	inline std::vector<std::string> Split(const std::string& text, char separator)
	{
		std::vector<std::string> parts;
		size_t start = 0;
		for (;;)
		{
			const size_t at = text.find(separator, start);
			parts.push_back(text.substr(start, at == std::string::npos ? std::string::npos : at - start));
			if (at == std::string::npos)
				break;
			start = at + 1;
		}
		return parts;
	}

	// "12", "0.3", "2.25": seconds from 0 to MaxSeconds.
	inline bool ParseSeconds(const std::string& text, double& value)
	{
		const std::vector<std::string> parts = Split(Trim(text), '.');
		long long whole = 0, part = 0;
		if (parts.empty() || parts.size() > 2 || !ParseNumber(parts[0], whole) || whole > MaxSeconds)
			return false;
		value = static_cast<double>(whole);
		if (parts.size() == 2)
		{
			if (parts[1].empty() || parts[1].size() > 3 || !ParseNumber(parts[1], part))
				return false;
			double scale = 1.0;
			for (size_t i = 0; i < parts[1].size(); ++i)
				scale *= 0.1;
			value += static_cast<double>(part) * scale;
		}
		return true;
	}

	inline constexpr const char* ButtonNames[] = {"cross", "circle", "square", "triangle", "up", "down", "left", "right", "l1", "r1",
		"l2", "r2", "l3", "r3", "start", "select"};

	inline bool ParseOption(const std::string& text, Step& step, std::string& why)
	{
		const std::string option = Trim(text);
		const size_t equals = option.find('=');
		const std::string name = Trim(option.substr(0, equals));
		const std::string value = equals == std::string::npos ? std::string() : Trim(option.substr(equals + 1));
		const size_t at = name.find('@');
		if (at == std::string::npos)
		{
			const size_t slash = name.find('/');
			if (slash == std::string::npos)
			{
				why = "an option is neither Section/Key=Value nor boton@, palo@, camara@, foto@, guardar@, cargar@: " + option.substr(0, 60);
				return false;
			}
			// The last '/' splits it: sections have one too (EmuCore/GS).
			const size_t last = name.rfind('/');
			IniKey key{Trim(name.substr(0, last)), Trim(name.substr(last + 1)), value};
			if (key.section.empty() || key.key.empty() || equals == std::string::npos || value.size() > 200)
			{
				why = "an option's section, key or value is missing: " + option.substr(0, 60);
				return false;
			}
			step.keys.push_back(std::move(key));
			return true;
		}
		Action action;
		if (!ParseSeconds(name.substr(at + 1), action.at))
		{
			why = "an option's time is not seconds: " + option.substr(0, 60);
			return false;
		}
		std::string kind = Trim(name.substr(0, at));
		if (kind.size() > 4 && kind.back() >= '2' && kind.back() <= '4' && (kind.compare(0, 4, "palo") == 0 || kind.compare(0, 5, "boton") == 0 || kind.compare(0, 6, "camara") == 0))
		{
			action.player = kind.back() - '1';
			kind.pop_back();
		}
		const std::vector<std::string> parts = Split(value, ':');
		bool ok = parts.size() <= 2;
		if (ok && parts.size() == 2)
			ok = ParseSeconds(parts[1], action.length) && action.length > 0.0;
		if (kind == "boton")
		{
			action.kind = Action::Button;
			action.button = Trim(parts[0]);
			if (parts.size() < 2)
				action.length = 0.2;
			bool known = false;
			for (const char* button : ButtonNames)
				known = known || action.button == button;
			ok = ok && known;
		}
		else if (kind == "palo" || kind == "camara") // the left stick, and (390) the right one
		{
			action.kind = kind == "palo" ? Action::Stick : Action::Camera;
			const std::vector<std::string> axes = Split(parts[0], ',');
			long long x = 0, y = 0;
			ok = ok && parts.size() == 2 && axes.size() == 2 && ParseNumber(axes[0], x, true) && ParseNumber(axes[1], y, true) &&
				 x >= -100 && x <= 100 && y >= -100 && y <= 100;
			action.x = static_cast<int>(x);
			action.y = static_cast<int>(y);
		}
		else if (kind == "foto")
		{
			action.kind = Action::Photo;
			ok = ok && value.empty();
		}
		else if (kind == "guardar" || kind == "cargar")
		{
			action.kind = kind == "guardar" ? Action::Save : Action::Load;
			long long slot = 0;
			ok = ok && parts.size() == 1 && ParseNumber(value, slot) && slot >= (kind == "cargar" ? 0 : 1) && slot <= 5; // 563: cargar@s=0 restarts the game
			action.slot = static_cast<int>(slot);
		}
		else
			ok = false;
		if (!ok)
		{
			why = "an option it does not understand: " + option.substr(0, 60);
			return false;
		}
		step.actions.push_back(std::move(action));
		return true;
	}

	inline bool ParseStep(const std::string& value, Step& step, std::string& why)
	{
		const std::vector<std::string> parts = Split(value, '|');
		if (parts.size() < 3 || parts.size() > 5)
		{
			why = "a step needs game|slot|seconds[|builds[|options]]";
			return false;
		}
		step = {};
		step.game = Trim(parts[0]);
		if (step.game.empty() || step.game.size() > 900)
		{
			why = "a step without a game";
			return false;
		}
		long long number = 0;
		if (!ParseNumber(parts[1], number) || number < 0 || number > 5)
		{
			why = "a step's slot is not 0-5";
			return false;
		}
		step.slot = static_cast<int>(number);
		if (!ParseNumber(parts[2], number) || number < 10 || number > MaxSeconds)
		{
			why = "a step's seconds are not 10-10800";
			return false;
		}
		step.seconds = static_cast<int>(number);
		if (parts.size() == 5)
		{
			for (const std::string& option : Split(parts[4], ';'))
				if (!Trim(option).empty() && !ParseOption(option, step, why))
					return false;
		}
		if (parts.size() >= 4 && !Trim(parts[3]).empty())
		{
			for (const std::string& build : Split(parts[3], ','))
			{
				if (!ParseNumber(build, number) || number <= 0 || number > 1000000)
				{
					why = "a step's build list is not numbers separated by commas";
					return false;
				}
				step.builds.push_back(static_cast<int>(number));
			}
		}
		return true;
	}

	// The whole file; false (with why) for any line it does not understand: a plan half read is not run.
	inline bool ParsePlan(const std::string& text, Plan& plan, std::string& why)
	{
		plan = {};
		bool have_id = false;
		size_t start = 0;
		int line_number = 0;
		while (start <= text.size())
		{
			const size_t end = text.find('\n', start);
			std::string line = Trim(text.substr(start, end == std::string::npos ? std::string::npos : end - start));
			++line_number;
			start = end == std::string::npos ? text.size() + 1 : end + 1;
			if (line.size() >= 3 && static_cast<unsigned char>(line[0]) == 0xEF && static_cast<unsigned char>(line[1]) == 0xBB &&
				static_cast<unsigned char>(line[2]) == 0xBF)
				line = Trim(line.substr(3)); // a BOM from a Windows editor
			if (line.empty() || line[0] == '#' || line[0] == ';')
				continue;
			const size_t equals = line.find('=');
			if (equals == std::string::npos)
			{
				why = "line " + std::to_string(line_number) + " has no '='";
				return false;
			}
			const std::string key = Trim(line.substr(0, equals));
			const std::string value = Trim(line.substr(equals + 1));
			if (key == "plan")
			{
				if (value.empty() || value.size() > 64)
				{
					why = "the plan's name is empty or too long";
					return false;
				}
				plan.id = value;
				have_id = true;
			}
			else if (key == "vence")
			{
				if (!ParseNumber(value, plan.expires, true))
				{
					why = "vence is not a number";
					return false;
				}
			}
			else if (key == "al_terminar")
			{
				if (value == "salir")
					plan.exit_at_end = true;
				else if (value == "biblioteca")
					plan.exit_at_end = false;
				else
				{
					why = "al_terminar is not biblioteca or salir";
					return false;
				}
			}
			else if (key == "paso")
			{
				Step step;
				std::string step_why;
				if (!ParseStep(value, step, step_why))
				{
					why = "line " + std::to_string(line_number) + ": " + step_why;
					return false;
				}
				if (plan.steps.size() >= static_cast<size_t>(MaxSteps))
				{
					why = "more than 32 steps";
					return false;
				}
				plan.steps.push_back(std::move(step));
			}
			else
			{
				why = "line " + std::to_string(line_number) + ": unknown key '" + key + "'";
				return false;
			}
		}
		if (!have_id)
		{
			why = "no plan= line";
			return false;
		}
		if (plan.steps.empty())
		{
			why = "no paso= line";
			return false;
		}
		return true;
	}

	inline bool ReadFile(const char* path, std::string& text, size_t limit = 64 * 1024)
	{
		text.clear();
		std::FILE* file = std::fopen(path, "rb");
		if (!file)
			return false;
		char buffer[4096];
		size_t got = 0;
		bool too_big = false;
		while ((got = std::fread(buffer, 1, sizeof(buffer), file)) > 0)
		{
			text.append(buffer, got);
			if (text.size() > limit)
			{
				too_big = true;
				break;
			}
		}
		std::fclose(file);
		return !too_big;
	}

	inline bool LoadPlan(const char* path, Plan& plan, std::string& why)
	{
		std::string text;
		if (!ReadFile(path, text))
		{
			why = "the file could not be read (or is over 64 KB)";
			return false;
		}
		return ParsePlan(text, plan, why);
	}

	inline bool StepForBuild(const Step& step, int build)
	{
		if (step.builds.empty())
			return true;
		for (const int wanted : step.builds)
			if (wanted == build)
				return true;
		return false;
	}

	// The first step at or after from that this build runs; -1 when there is none.
	inline int NextStep(const Plan& plan, int build, int from)
	{
		if (from < 0)
			from = 0;
		for (int i = from; i < static_cast<int>(plan.steps.size()); ++i)
			if (StepForBuild(plan.steps[static_cast<size_t>(i)], build))
				return i;
		return -1;
	}

	// How many steps of the plan this build runs, and which of them (1-based) a step is: for "paso 2 de 3".
	inline int StepsForBuild(const Plan& plan, int build)
	{
		int count = 0;
		for (const Step& step : plan.steps)
			count += StepForBuild(step, build) ? 1 : 0;
		return count;
	}

	inline int OrdinalForBuild(const Plan& plan, int build, int index)
	{
		int ordinal = 0;
		for (int i = 0; i <= index && i < static_cast<int>(plan.steps.size()); ++i)
			ordinal += StepForBuild(plan.steps[static_cast<size_t>(i)], build) ? 1 : 0;
		return ordinal;
	}

	inline Progress ParseProgress(const std::string& text)
	{
		Progress progress;
		for (const std::string& raw : Split(text, '\n'))
		{
			const std::string line = Trim(raw);
			const size_t equals = line.find('=');
			if (equals == std::string::npos)
				continue;
			const std::string key = Trim(line.substr(0, equals));
			const std::string value = Trim(line.substr(equals + 1));
			if (key == "plan")
			{
				progress.plan = value;
				continue;
			}
			// c<build>=<next>,<running>; build 0 is a local one without a number
			long long build = 0, next = 0;
			const std::vector<std::string> parts = Split(value, ',');
			if (key.size() < 2 || key[0] != 'c' || !ParseNumber(key.substr(1), build) || build < 0 || build > 1000000 ||
				parts.size() != 2 || !ParseNumber(parts[0], next) || next > MaxSteps || (Trim(parts[1]) != "0" && Trim(parts[1]) != "1"))
				continue;
			BuildProgress entry;
			entry.build = static_cast<int>(build);
			entry.next = static_cast<int>(next);
			entry.running = Trim(parts[1]) == "1";
			progress.Set(entry);
		}
		return progress;
	}

	inline Progress LoadProgress(const char* path)
	{
		std::string text;
		if (!ReadFile(path, text, 16 * 1024))
			return {};
		return ParseProgress(text);
	}

	inline std::string FormatProgress(const Progress& progress)
	{
		std::string text = "plan=" + progress.plan + "\n";
		for (const BuildProgress& entry : progress.builds)
			text += "c" + std::to_string(entry.build) + "=" + std::to_string(entry.next) + "," + (entry.running ? "1" : "0") + "\n";
		return text;
	}

	// The folder's own entry (the rename) to the disk too: without it a PS4 switched off by hand can come back with the old name.
	inline void SyncFolder(const char* folder)
	{
		const int dir = open(folder, O_RDONLY);
		if (dir >= 0)
		{
			fsync(dir);
			close(dir);
		}
	}

	// Written whole to a .tmp, flushed to the disk and renamed, so a crash or a forced power-off never leaves half a progress
	// file, nor the one before.
	inline bool SaveProgress(const char* path, const Progress& progress, const char* folder = Folder)
	{
		const std::string temporary = std::string(path) + ".tmp";
		std::FILE* file = std::fopen(temporary.c_str(), "wb");
		if (!file)
			return false;
		const std::string text = FormatProgress(progress);
		bool success = std::fwrite(text.data(), 1, text.size(), file) == text.size();
		success = std::fflush(file) == 0 && success;
		success = fsync(fileno(file)) == 0 && success;
		success = std::fclose(file) == 0 && success;
		if (success)
			success = std::rename(temporary.c_str(), path) == 0;
		if (!success)
			std::remove(temporary.c_str());
		else if (folder)
			SyncFolder(folder);
		return success;
	}

	// One line per step, kept across plans: "<time> plan=<id> compilacion=<n> paso=<i>/<count> juego=<game> resultado=<text>
	// segundos=<s>[ <extra>]". The game can have spaces (a full path): the PC reads it up to " resultado=".
	inline void AppendResult(const char* path, const std::string& plan, int build, int ordinal, int count, const std::string& game,
		const char* result, double seconds, const std::string& extra = {})
	{
		std::FILE* file = std::fopen(path, "ab");
		if (!file)
			return;
		std::fprintf(file, "%lld plan=%s compilacion=%d paso=%d/%d juego=%s resultado=%s segundos=%.0f%s%s\n",
			static_cast<long long>(std::time(nullptr)), plan.c_str(), build, ordinal, count, game.c_str(), result, seconds,
			extra.empty() ? "" : " ", extra.c_str());
		std::fflush(file);
		fsync(fileno(file));
		std::fclose(file);
	}

	// The decision at the app's start, without touching files: what to do with the progress read. The caller saves the result.
	struct StartDecision
	{
		Progress progress; // to save (this build's entry running when a step starts)
		int step = -1; // the step to start; -1: none left for this build
		// The steps that never ended: this build's, and another build's when the app closed in it and this one was installed
		// afterwards (only one build runs at a time, so any "running" read here is a cut one).
		struct Cut
		{
			int build;
			int index;
		};
		std::vector<Cut> cuts;
	};

	inline StartDecision DecideStart(const Plan& plan, int build, const Progress& read)
	{
		StartDecision decision;
		decision.progress = read;
		if (read.plan != plan.id)
		{
			decision.progress = {};
			decision.progress.plan = plan.id;
		}
		for (BuildProgress& kept : decision.progress.builds)
		{
			if (!kept.running)
				continue;
			decision.cuts.push_back({kept.build, kept.next});
			kept.running = false;
			++kept.next;
		}
		BuildProgress entry = decision.progress.Get(build);
		const int next = NextStep(plan, build, entry.next);
		if (next < 0)
			entry.next = static_cast<int>(plan.steps.size());
		else
		{
			entry.next = next;
			entry.running = true;
			decision.step = next;
		}
		decision.progress.Set(entry);
		return decision;
	}

	// After a step (ended, cut, cancelled): this build goes on from the step after it; the other builds' lines stay.
	inline Progress AfterStep(const Progress& read, const std::string& plan, int build, int step)
	{
		Progress progress = read;
		if (progress.plan != plan)
		{
			progress = {};
			progress.plan = plan;
		}
		BuildProgress entry;
		entry.build = build;
		entry.next = step + 1;
		entry.running = false;
		progress.Set(entry);
		return progress;
	}
} // namespace ForjaAutotest
