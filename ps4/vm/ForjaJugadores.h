// SPDX-License-Identifier: GPL-3.0+
// Forja SX2 (568 in the app): how many can play a game (Joseph, 2026-12-28: "todo depende del juego, si es de peleas de dos pues ahí no, y
// eso lo reconozca el emulador"). 569: first the package's list (assets/jugadores.ini, made by tools/en_linea/jugadores.py); for a game that
// isn't in it, what it asked for: only one for three or more looks for controllers in a multitap (SIO/Sio2.cpp, g_forja_mtap_seen). That it
// reads the second controller says nothing: many games for one player read it all the time. Both files: a line per game, SERIAL PLAYERS.
#pragma once

#include <cstdio>
#include <string>
#include <utility>
#include <vector>

namespace ForjaJugadores
{
	inline constexpr const char* kLista = "/app0/resources/jugadores.ini";
	inline constexpr const char* kVistos = "/data/ForjaSX2/cache/jugadores.txt";

	inline std::vector<std::pair<std::string, int>> LeerTodos(const char* archivo)
	{
		std::vector<std::pair<std::string, int>> todos;
		std::FILE* f = std::fopen(archivo, "r");
		if (!f && archivo == kLista) // the lab's builds run over the package of another one
			f = std::fopen("/data/ForjaSX2/laboratorio/jugadores.ini", "r");
		if (f)
		{
			char linea[256], serie[32];
			int n = 0;
			while (std::fgets(linea, sizeof(linea), f))
				if (linea[0] != '#' && linea[0] != ';' && std::sscanf(linea, "%31s %d", serie, &n) == 2 && (n == 1 || n == 2 || n == 4))
					todos.emplace_back(serie, n);
			std::fclose(f);
		}
		return todos;
	}

	// 0: it isn't there. 4: three or more.
	inline int Leer(const char* archivo, const std::string& serie)
	{
		int hallados = 0;
		for (const auto& [nombre, n] : LeerTodos(archivo))
			if (nombre == serie)
				hallados = n;
		return hallados;
	}

	inline bool Guardar(const char* archivo, const std::string& serie, int jugadores)
	{
		std::vector<std::pair<std::string, int>> todos = LeerTodos(archivo);
		std::erase_if(todos, [&](const auto& uno) { return uno.first == serie; });
		todos.emplace_back(serie, jugadores);
		const std::string nuevo = std::string(archivo) + ".nuevo"; // a console that is turned off halfway keeps the old one
		std::FILE* const f = std::fopen(nuevo.c_str(), "w");
		if (!f)
			return false;
		bool bien = true;
		for (const auto& [nombre, n] : todos)
			bien &= std::fprintf(f, "%s %d\n", nombre.c_str(), n) > 0;
		bien &= std::fclose(f) == 0;
		std::remove(bien ? archivo : nuevo.c_str());
		return bien && std::rename(nuevo.c_str(), archivo) == 0;
	}
} // namespace ForjaJugadores
