// SPDX-License-Identifier: GPL-3.0+
// Forja SX2 (652 in the app): see ForjaTarjeta.h.
#include "ForjaTarjeta.h"
#include "ForjaImportar.h"
#include "ForjaLanClave.h"

#include "SIO/Memcard/ForjaMcdFormat.h"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

extern void ProbeLog(const char* format, ...);

namespace ForjaTarjeta
{
	namespace
	{
		using ForjaPartidas::Fallo;

		// What says that there is something to give back: which card, how it was, and how its copy began.
		const std::string kApunte = std::string(kCarpeta) + "/anfitrion.txt";
		const std::string kCopia = std::string(kCarpeta) + "/anfitrion.ps2"; // there's only one match at a time

		std::string Ruta(const std::string& tarjeta) { return std::string(ForjaImportar::CardsFolder) + "/" + tarjeta; }

		bool Nombre(const std::string& n) // a file of the cards' folder, and not something else
		{
			return !n.empty() && n.size() < 128 && n[0] != '.' && n.find_first_of("/\\\r\n") == std::string::npos;
		}

		std::string Hex(const Bytes& datos)
		{
			ForjaLanClave::Sha256 s;
			s.Add(datos.data(), datos.size());
			std::string hex;
			for (const uint8_t b : s.End())
			{
				char dos[3];
				std::snprintf(dos, sizeof(dos), "%02x", b);
				hex += dos;
			}
			return hex;
		}

		bool Lee(const std::string& ruta, Bytes& datos, bool& hay) // there's none: nothing, and true
		{
			datos.clear();
			struct stat info{};
			hay = stat(ruta.c_str(), &info) == 0;
			if (!hay)
				return errno == ENOENT;
			if (!S_ISREG(info.st_mode) || info.st_size < 0 || static_cast<unsigned long long>(info.st_size) > ForjaPartidas::MaxFuente)
				return false;
			std::FILE* const f = std::fopen(ruta.c_str(), "rb");
			if (!f)
				return false;
			datos.resize(static_cast<size_t>(info.st_size));
			const bool bien = datos.empty() || std::fread(datos.data(), datos.size(), 1, f) == 1;
			std::fclose(f);
			return bien;
		}

		void Asienta(const char* carpeta = kCarpeta) // the folder's names, to the disk
		{
			const int f = open(carpeta, O_RDONLY);
			if (f >= 0)
			{
				fsync(f);
				close(f);
			}
		}

		bool Escribe(const std::string& ruta, const void* datos, size_t n) // whole, or nothing of it
		{
			const std::string nuevo = ruta + ".nuevo";
			std::FILE* const f = std::fopen(nuevo.c_str(), "wb");
			if (!f)
				return false;
			bool bien = std::fwrite(datos, n, 1, f) == 1 && std::fflush(f) == 0 && fsync(fileno(f)) == 0;
			bien = std::fclose(f) == 0 && bien;
			bien = bien && std::rename(nuevo.c_str(), ruta.c_str()) == 0;
			if (!bien)
			{
				ProbeLog("Card in linea: writing %s failed (errno %d)\n", ruta.c_str(), errno);
				unlink(nuevo.c_str());
			}
			Asienta();
			return bien;
		}

		bool EsTarjeta(const Bytes& c)
		{
			constexpr size_t ocho = ForjaMcdFormat::Tamano8;
			return (c.size() == ocho || c.size() == ocho * 2 || c.size() == ocho * 4 || c.size() == ocho * 8) &&
			       std::memcmp(c.data(), "Sony PS2 Memory Card Format", 27) == 0;
		}

		void Olvida() // the note first: with it gone the copy is nothing
		{
			unlink(kApunte.c_str());
			Asienta();
			unlink(kCopia.c_str());
		}

		// What the note says: which card, what it was (antes), what it may be by now (luego, 677 in the app) and how the copy began
		struct Apunte
		{
			std::string tarjeta, serie, antes, luego, copia;
		};
		Apunte Abre(const Bytes& texto)
		{
			const std::string t(texto.begin(), texto.end());
			const auto Dato = [&t](const char* cual) {
				const std::string clave = std::string("\n") + cual + "=";
				const size_t en = t.find(clave);
				const size_t desde = en == std::string::npos ? t.size() : en + clave.size();
				return t.substr(desde, t.find('\n', desde) - desde);
			};
			return {Dato("tarjeta"), Dato("serie"), Dato("antes"), Dato("luego"), Dato("copia")};
		}
		bool Anota(const Apunte& a)
		{
			const std::string t = "forja-tarjeta 1\ntarjeta=" + a.tarjeta + "\nserie=" + a.serie + "\nantes=" + a.antes +
			                      (a.luego.empty() ? std::string() : "\nluego=" + a.luego) + "\ncopia=" + a.copia + "\n";
			return Escribe(kApunte, t.data(), t.size());
		}
		bool Pon(const Apunte& a, const Bytes& imagen) // in the card, that already has its copy of before the match
		{
			const bool bien = Escribe(Ruta(a.tarjeta), imagen.data(), imagen.size());
			Asienta(ForjaImportar::CardsFolder);
			return bien;
		}

		bool s_cortada = false; // the note is of a match that the app was cut in: its copy may have half a save, whoever asks for it

		// Where what doesn't go in the card stays: each one with its own name, so that one match never takes another's
		std::string Libre(const std::string& serie)
		{
			const std::string base = std::string(kCarpeta) + "/aparte " + serie;
			std::string ruta = base + ".ps2";
			for (int n = 2; n < 100 && access(ruta.c_str(), F_OK) == 0; n++)
				ruta = base + " (" + std::to_string(n) + ").ps2";
			return ruta;
		}

		void Prepara()
		{
			mkdir(ForjaImportar::CardsFolder, 0777);
			mkdir(kCarpeta, 0777);
		}
	} // namespace

	bool Lee(const std::string& tarjeta, Bytes& imagen)
	{
		imagen.clear();
		// What a match left behind goes in first: otherwise the others would get the card without it.
		if (!Nombre(tarjeta) || Devuelve() == Vuelta::Fallo)
			return false;
		bool hay = false;
		if (!Lee(Ruta(tarjeta), imagen, hay))
			return false;
		if (imagen.empty() || (imagen.size() == ForjaMcdFormat::Tamano8 && ForjaMcdFormat::EnBlanco(imagen))) // as the emulator does when it opens it
			imagen = ForjaMcdFormat::Ps2();
		if (EsTarjeta(imagen))
			return true;
		ProbeLog("Card in linea: %s isn't a whole card's file (%zu bytes)\n", tarjeta.c_str(), imagen.size());
		imagen.clear();
		return false;
	}

	std::string DelAnfitrion(const std::string& tarjeta, const std::string& serie, const Suma& suma)
	{
		Bytes imagen, antes;
		bool hay = false;
		if (!Lee(tarjeta, imagen) || !Lee(Ruta(tarjeta), antes, hay))
			return {};
		ForjaLanClave::Sha256 s;
		s.Add(imagen.data(), imagen.size());
		if (std::memcmp(s.End().data(), suma, sizeof(Suma)) != 0)
		{
			ProbeLog("Card in linea: %s changed since the others got it\n", tarjeta.c_str());
			return {};
		}
		Prepara();
		// The copy, and then the note: a note always has its copy.
		if (!Escribe(kCopia, imagen.data(), imagen.size()) || !Anota({tarjeta, serie.substr(0, 15), hay ? Hex(antes) : "no", {}, Hex(imagen)}))
		{
			Olvida();
			return {};
		}
		s_cortada = false;
		return "en-linea/anfitrion.ps2";
	}

	std::string DeInvitado(const std::string& serie, const std::string& cual)
	{
		const auto Vale = [](char c) { return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '-'; };
		std::string nombre = "sala ";
		for (const char c : serie.substr(0, 15))
			nombre += Vale(c) ? c : '_';
		for (const char c : cual.empty() ? cual : " " + cual) // it comes from the host: letters, numbers and single spaces
			if (nombre.size() < 80 && (Vale(c) || nombre.back() != ' '))
				nombre += Vale(c) ? c : ' ';
		while (nombre.back() == ' ')
			nombre.pop_back();
		return "en-linea/" + nombre + ".ps2";
	}

	std::string DelInvitado(const std::string& serie, const Bytes& imagen, const std::string& cual)
	{
		if (!EsTarjeta(imagen))
			return {};
		const std::string archivo = DeInvitado(serie, cual), nombre = archivo.substr(9, archivo.size() - 9 - 4);
		Prepara();
		const std::string ruta = std::string(kCarpeta) + "/" + nombre;
		// The ones of before stay, the last three: if the room was cut, the player may have gone on saving in it.
		Bytes era;
		if (bool hay = false; Lee(ruta + ".ps2", era, hay) && hay && era != imagen && era != ForjaMcdFormat::Ps2())
		{
			std::rename((ruta + " (anterior 2).ps2").c_str(), (ruta + " (anterior 3).ps2").c_str());
			std::rename((ruta + " (anterior).ps2").c_str(), (ruta + " (anterior 2).ps2").c_str());
			std::rename((ruta + ".ps2").c_str(), (ruta + " (anterior).ps2").c_str());
		}
		return Escribe(ruta + ".ps2", imagen.data(), imagen.size()) ? archivo : std::string();
	}

	Vuelta Asegura(const Bytes& copia)
	{
		Bytes texto, antes;
		bool hay = false;
		if (!Lee(kApunte, texto, hay))
			return Vuelta::Fallo;
		if (!hay)
			return Vuelta::NoHabia;
		Apunte a = Abre(texto);
		if (!Nombre(a.tarjeta) || a.antes.empty() || !EsTarjeta(copia))
			return Vuelta::Fallo;
		const std::string es = Hex(copia);
		if (es == (a.luego.empty() ? a.copia : a.luego))
			return Vuelta::Igual;
		if (!Lee(Ruta(a.tarjeta), antes, hay))
			return Vuelta::Fallo;
		const std::string era = hay ? Hex(antes) : "no";
		if (era != a.antes && (a.luego.empty() || era != a.luego))
			return Vuelta::Aparte; // somebody else wrote in it: Devuelve, at the end
		const bool primera = a.luego.empty();
		if (primera) // the card of before the match, once; the new one doesn't go in yet
		{
			a.luego = es;
			if (!Anota(a))
				return Vuelta::Fallo;
			std::string respaldo;
			if (ForjaImportar::Replace(a.tarjeta, antes, copia, {}, respaldo) != Fallo::Ninguno)
				return a.luego.clear(), Anota(a), Vuelta::Fallo;
			ProbeLog("Card in linea: what was saved is already in %s; the one of before: %s\n", a.tarjeta.c_str(), respaldo.empty() ? "there was none" : respaldo.c_str());
			return Vuelta::Guardada;
		}
		a.antes = era;
		a.luego = es;
		if (!Anota(a) || !Pon(a, copia))
			return Vuelta::Fallo;
		ProbeLog("Card in linea: what was saved is already in %s\n", a.tarjeta.c_str());
		return Vuelta::Guardada;
	}

	Vuelta Devuelve(bool cerrada)
	{
		s_cortada = s_cortada || !cerrada;
		Bytes texto, copia, antes;
		bool hay = false;
		if (!Lee(kApunte, texto, hay))
			return Vuelta::Fallo;
		if (!hay)
		{
			unlink(kCopia.c_str()); // the app closed between forgetting one and the other
			return Vuelta::NoHabia;
		}
		const Apunte a = Abre(texto);
		const std::string &tarjeta = a.tarjeta, &era = a.antes;
		if (!Lee(kCopia, copia, hay))
			return Vuelta::Fallo;
		if (!hay || !Nombre(tarjeta) || !EsTarjeta(copia) || era.empty() || (Hex(copia) == a.copia && a.luego.empty()))
		{
			ProbeLog("Card in linea: nothing to give back to %s\n", tarjeta.c_str());
			Olvida();
			return Vuelta::Igual;
		}
		if (!Lee(Ruta(tarjeta), antes, hay))
			return Vuelta::Fallo;
		const std::string es = hay ? Hex(antes) : "no";
		if (es == Hex(copia)) // it was already put, and the app closed before forgetting it
		{
			Olvida();
			return Vuelta::Guardada;
		}
		const std::string aparte = Libre(a.serie);
		if (s_cortada && es == (a.luego.empty() ? era : a.luego)) // the first save of the match may be the one that was cut too
		{
			ProbeLog("Card in linea: %s has the last whole save; what came after it stays in %s\n", tarjeta.c_str(), aparte.c_str());
			if (std::rename(kCopia.c_str(), aparte.c_str()) != 0)
				return Vuelta::Fallo;
			Olvida();
			return Vuelta::AMedias;
		}
		if (es != era && (a.luego.empty() || es != a.luego))
		{
			ProbeLog("Card in linea: %s isn't the one of before the match: what was saved stays in %s\n", tarjeta.c_str(), aparte.c_str());
			if (std::rename(kCopia.c_str(), aparte.c_str()) != 0)
				return Vuelta::Fallo;
			Olvida();
			return Vuelta::Aparte;
		}
		if (!a.luego.empty() && es == a.luego) // 677 in the app: the one of before the match is already kept
		{
			Apunte fin = a;
			fin.antes = es;
			fin.luego = Hex(copia);
			if (!Anota(fin) || !Pon(fin, copia))
				return Vuelta::Fallo;
			Olvida();
			return Vuelta::Guardada;
		}
		std::string respaldo;
		if (ForjaImportar::Replace(tarjeta, antes, copia, {}, respaldo) != Fallo::Ninguno)
			return Vuelta::Fallo;
		ProbeLog("Card in linea: what was saved in the match is in %s; the one of before: %s\n", tarjeta.c_str(), respaldo.empty() ? "there was none" : respaldo.c_str());
		Olvida();
		return Vuelta::Guardada;
	}
} // namespace ForjaTarjeta
