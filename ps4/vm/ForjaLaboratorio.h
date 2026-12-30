// SPDX-License-Identifier: GPL-3.0+
// Forja SX2 (2026-12-22): the lab channel, only in a build made on the lab's PC (FORJA_BUILD_CASA; GitHub's builds never have it).
// Joseph: "prepara las siguientes rondas, pruébalas, analiza y sigue". With the folder /data/ForjaSX2/laboratorio the PC sends each
// test's program by FTP and the installed Forja starts it, so a round of tests needs no package installed nor the controller:
//   orden.ini       which program has to be running (written last by the PC, renamed into place):
//                     compilacion=331            its build number; the process whose number is this one goes on, any other starts it
//                     programa=eboot-331.bin     a file of this folder; "app" is the installed one (/app0/eboot.bin)
//                     tamano=33425552            the file's size, so a half-sent one is never started
//                     vence=1766500000           after that the order is not followed (0: never)
//   reiniciar       the app starts again: at once from the library; with "ya" inside, from a game too
//   intentos.txt    "331 2": how many times that build was started without living a minute; at MaxTries the order moves aside
//   paso.ini        the running step's keys (ForjaAutoprueba.h), over the player's profile and pruebas.ini (ForjaGameProfile.h)
//   recursos/perfiles, recursos/parches    copies that win over the package's (ForjaGameProfile.h, Patch.cpp)
//   recursos/sombreadores                  the shaders of the program under test: the package has the installed one's (GSDevice.cpp)
//   registro.txt    what the channel did, one line each
// While an order has not expired the console does not go to rest (sceSystemServicePowerTick), and a crash or a frozen game starts
// the app again by itself (ps4_crashlog.cpp's g_forja_crash_relaunch, main.cpp's AutotestHung).
#pragma once

#include "ForjaAutoprueba.h"

#include <cstdarg>
#include <cstdio>
#include <ctime>
#include <string>
#include <sys/stat.h>
#include <unistd.h>

namespace ForjaLab
{
	inline constexpr const char* Folder = "/data/ForjaSX2/laboratorio";
	inline constexpr const char* OrderPath = "/data/ForjaSX2/laboratorio/orden.ini";
	inline constexpr const char* FailedPath = "/data/ForjaSX2/laboratorio/orden.fallida";
	inline constexpr const char* RestartPath = "/data/ForjaSX2/laboratorio/reiniciar";
	inline constexpr const char* TriesPath = "/data/ForjaSX2/laboratorio/intentos.txt";
	inline constexpr const char* StepPath = "/data/ForjaSX2/laboratorio/paso.ini";
	inline constexpr const char* PhotoFolder = "/data/ForjaSX2/laboratorio/fotos";
	inline constexpr const char* LogPath = "/data/ForjaSX2/laboratorio/registro.txt";
	inline constexpr const char* InstalledProgram = "/app0/eboot.bin";
	inline constexpr int MaxTries = 3;

	struct Order
	{
		int build = 0;
		std::string program; // a full path
		long long size = 0; // 0 for the installed one
		long long expires = 0;
	};

	__attribute__((format(printf, 1, 2))) inline void Note(const char* format, ...)
	{
		char text[512];
		va_list args;
		va_start(args, format);
		std::vsnprintf(text, sizeof(text), format, args);
		va_end(args);
		if (std::FILE* file = std::fopen(LogPath, "ab"))
		{
			std::fprintf(file, "%lld %s\n", static_cast<long long>(std::time(nullptr)), text);
			std::fflush(file);
			fsync(fileno(file));
			std::fclose(file);
		}
	}

	inline bool FolderExists()
	{
		struct stat info{};
		return stat(Folder, &info) == 0 && S_ISDIR(info.st_mode);
	}

	// Only a plain file name: an order never points outside its folder.
	inline bool PlainName(const std::string& name)
	{
		if (name.empty() || name.size() > 80 || name[0] == '.')
			return false;
		for (const char c : name)
			if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.'))
				return false;
		return true;
	}

	inline bool ParseOrder(const std::string& text, Order& order, std::string& why)
	{
		order = {};
		std::string name;
		for (const std::string& raw : ForjaAutotest::Split(text, '\n'))
		{
			const std::string line = ForjaAutotest::Trim(raw);
			if (line.empty() || line[0] == '#' || line[0] == ';')
				continue;
			const size_t equals = line.find('=');
			const std::string key = equals == std::string::npos ? line : ForjaAutotest::Trim(line.substr(0, equals));
			const std::string value = equals == std::string::npos ? std::string() : ForjaAutotest::Trim(line.substr(equals + 1));
			long long number = 0;
			if (key == "programa")
				name = value;
			else if ((key == "compilacion" || key == "tamano" || key == "vence") && ForjaAutotest::ParseNumber(value, number))
			{
				if (key == "compilacion" && number > 0 && number <= 1000000)
					order.build = static_cast<int>(number);
				else if (key == "tamano")
					order.size = number;
				else if (key == "vence")
					order.expires = number;
			}
			else
			{
				why = "a line it does not understand: " + line.substr(0, 60);
				return false;
			}
		}
		if (order.build <= 0)
		{
			why = "no compilacion= line";
			return false;
		}
		if (name == "app")
		{
			order.program = InstalledProgram;
			order.size = 0;
			return true;
		}
		if (!PlainName(name) || order.size <= 0)
		{
			why = "programa= is not a file name, or tamano= is missing";
			return false;
		}
		order.program = std::string(Folder) + "/" + name;
		return true;
	}

	inline bool LoadOrder(Order& order, std::string& why)
	{
		std::string text;
		if (!ForjaAutotest::ReadFile(OrderPath, text, 4096))
		{
			why = "no order";
			return false;
		}
		return ParseOrder(text, order, why);
	}

	inline bool Expired(const Order& order) { return order.expires > 0 && static_cast<long long>(std::time(nullptr)) > order.expires; }

	inline int ReadTries(int build)
	{
		int kept = 0, tries = 0;
		if (std::FILE* file = std::fopen(TriesPath, "r"))
		{
			if (std::fscanf(file, "%d %d", &kept, &tries) != 2)
				kept = tries = 0;
			std::fclose(file);
		}
		return kept == build ? tries : 0;
	}

	inline bool WriteTries(int build, int tries)
	{
		std::FILE* file = std::fopen(TriesPath, "w");
		if (!file)
			return false;
		std::fprintf(file, "%d %d\n", build, tries);
		std::fflush(file);
		fsync(fileno(file));
		return std::fclose(file) == 0;
	}

	// At the process's start: the program to start instead of this one, or an empty text to go on with this one. The try is written
	// down before (a program that dies at once is not started for ever).
	inline std::string ProgramToStart(int my_build)
	{
		Order order;
		std::string why;
		if (!LoadOrder(order, why))
		{
			if (why != "no order")
			{
				Note("orden no usada: %s", why.c_str());
				std::rename(OrderPath, FailedPath);
			}
			return {};
		}
		if (Expired(order))
			return {};
		if (order.build == my_build)
		{
			Note("compilacion %d: es la de la orden, sigue", my_build);
			unlink(RestartPath); // it has just started: a "ya" the game before did not get to read would start it again and cut the plan
			return {};
		}
		const int tries = ReadTries(order.build);
		if (tries >= MaxTries)
		{
			Note("compilacion %d: %d intentos sin vivir un minuto; la orden queda aparte (orden.fallida)", order.build, tries);
			std::rename(OrderPath, FailedPath);
			return {};
		}
		if (order.size > 0)
		{
			struct stat info{};
			if (stat(order.program.c_str(), &info) != 0 || static_cast<long long>(info.st_size) != order.size)
			{
				Note("compilacion %d: %s no esta o no mide %lld", order.build, order.program.c_str(), order.size);
				std::rename(OrderPath, FailedPath);
				return {};
			}
		}
		if (!WriteTries(order.build, tries + 1))
			return {};
		Note("compilacion %d: arranca la %d (%s), intento %d", my_build, order.build, order.program.c_str(), tries + 1);
		return order.program;
	}

	// The step's keys, "[Section]" and "Key = Value" per line, for ForjaGameProfile::MergeLab; no lines: the file goes.
	inline void WriteStep(const std::vector<ForjaAutotest::IniKey>& keys)
	{
		unlink(StepPath);
		if (keys.empty())
			return;
		if (std::FILE* file = std::fopen(StepPath, "w"))
		{
			for (const ForjaAutotest::IniKey& key : keys)
				std::fprintf(file, "[%s]\n%s = %s\n", key.section.c_str(), key.key.c_str(), key.value.c_str());
			std::fflush(file);
			fsync(fileno(file));
			std::fclose(file);
		}
	}
} // namespace ForjaLab
