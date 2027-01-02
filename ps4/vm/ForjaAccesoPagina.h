// SPDX-License-Identifier: GPL-3.0+
// Forja SX2 1.16 (666): the page of text a game's shortcut carries (/app0/acceso.txt) and hands back to Forja when it is opened
// (/data/ForjaSX2/acceso-pendiente.txt): which game it is, and the notices its small program shows, in the player's language. Lines
// "key=value" after a mark; a key nobody knows is skipped, so a shortcut made by one version is read by the later ones. No PCSX2 nor
// PS4 here: the PC tests it (tools/acceso_directo/pagina.cpp).
#pragma once

#include <cstddef>
#include <cstdlib>
#include <string>
#include <string_view>

namespace ForjaAccesoPagina
{
	inline constexpr std::string_view Marca = "#FORJA-ACCESO-1\n"; // as in acceso_directo/main.c
	inline constexpr std::size_t Tope = 4096 - 16; // what fits after it in the package's page
	inline constexpr std::size_t RutaTope = 1000;
	inline constexpr long long Vale = 600; // seconds: the launcher could not open Forja and the player opens it by hand

	struct Juego
	{
		std::string ruta, serie, titulo;
		bool operator==(const Juego&) const = default;
	};

	// A value goes in one line, whatever the file's name has.
	inline std::string Limpio(std::string_view text, std::size_t most)
	{
		std::string out;
		for (const char c : text)
			if (static_cast<unsigned char>(c) >= 0x20 && c != 0x7f)
				out += c;
		if (out.size() > most)
		{
			std::size_t cut = most;
			while (cut > 0 && (static_cast<unsigned char>(out[cut]) & 0xc0) == 0x80) // not in the middle of a letter
				cut--;
			out.resize(cut);
		}
		return out;
	}

	inline bool SerieBuena(std::string_view serial)
	{
		if (serial.empty() || serial.size() > 16)
			return false;
		for (const char c : serial)
			if (!((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.'))
				return false;
		return true;
	}

	inline bool RutaBuena(std::string_view path)
	{
		if (path.size() < 2 || path.size() > RutaTope || path.front() != '/' || path.back() == '/')
			return false;
		for (const char c : path)
			if (static_cast<unsigned char>(c) < 0x20 || c == 0x7f)
				return false;
		return path.find("/../") == std::string_view::npos && !path.ends_with("/..");
	}

	// The page of a new shortcut, without its mark; empty when the game's path can't go in it.
	inline std::string Escribir(const Juego& game, std::string_view open, std::string_view damaged)
	{
		if (!RutaBuena(game.ruta))
			return {};
		std::string page = "juego=" + game.ruta + '\n';
		if (SerieBuena(game.serie))
			page += "serie=" + game.serie + '\n';
		page += "titulo=" + Limpio(game.titulo, 200) + "\nabrir=" + Limpio(open, 600) + "\ndanado=" + Limpio(damaged, 600) + '\n';
		return page.size() <= Tope ? page : std::string();
	}

	// What the shortcut left: false, with the reason for the log, when it is not one of ours, is old or makes no sense.
	inline bool Leer(std::string_view text, long long now, Juego& game, std::string& why)
	{
		game = {};
		if (text.size() > 4096 + 48 || !text.starts_with(Marca))
			return why = "it is not a shortcut's request", false;
		text.remove_prefix(Marca.size());
		long long when = -1;
		while (!text.empty())
		{
			const std::size_t end = text.find('\n');
			const std::string_view line = text.substr(0, end);
			text.remove_prefix(end == std::string_view::npos ? text.size() : end + 1);
			const std::size_t equal = line.find('=');
			if (equal == std::string_view::npos)
				continue;
			const std::string_view key = line.substr(0, equal), value = line.substr(equal + 1);
			if (key == "juego")
				game.ruta = value;
			else if (key == "serie")
				game.serie = value;
			else if (key == "titulo")
				game.titulo = Limpio(value, 200);
			else if (key == "hora")
			{
				when = 0;
				if (value.empty() || value.size() > 12)
					when = -1;
				for (const char c : value)
					when = when < 0 || c < '0' || c > '9' ? -1 : when * 10 + (c - '0');
			}
		}
		if (!RutaBuena(game.ruta))
			game.ruta.clear();
		if (!SerieBuena(game.serie))
			game.serie.clear();
		if (game.ruta.empty() && game.serie.empty())
			return why = "it names no game", false;
		if (when < 0 || now - when > Vale || when - now > Vale)
			return why = "it is not from now", false;
		return true;
	}

	// The shortcut's number (FRJCnnnnn): from the game's file, so the same game gets the same icon again.
	inline unsigned Numero(std::string_view path)
	{
		unsigned long long hash = 0xcbf29ce484222325ull; // FNV-1a
		for (const char c : path)
			hash = (hash ^ static_cast<unsigned char>(c)) * 0x100000001b3ull;
		return static_cast<unsigned>((hash ^ (hash >> 32)) % 100000);
	}

	// 01.00, 01.01... : a shortcut made again installs over the one there was.
	inline std::string Version(unsigned made)
	{
		made = made > 9899 ? 9899 : made;
		std::string v = "00.00";
		const unsigned whole = 1 + made / 100, part = made % 100;
		v[0] = static_cast<char>('0' + whole / 10), v[1] = static_cast<char>('0' + whole % 10);
		v[3] = static_cast<char>('0' + part / 10), v[4] = static_cast<char>('0' + part % 10);
		return v;
	}
} // namespace ForjaAccesoPagina
