// SPDX-License-Identifier: GPL-3.0+
// Forja SX2 (630 in the app): what a player writes in the PS4's keyboard, up to what the menu says, in the PC and without any real account:
//   the keyboard     a libSceImeDialog made here, that takes the dots only on the basic Latin type or on numbers. It's what is believed of the
//                    console's, and not proof of it: only a PS4's log can say so. What this proves is that the list has a way out in both cases
//   the text         16 bits to UTF-8 and there and back
//   the request      ForjaCuenta.h, with rcheevos' own code, against servidor.py
//   bash tools/logros/probar.sh
#include "ForjaCuenta.h"
#include "ForjaTeclado.h"
#include <arpa/inet.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <random>
#include <sys/socket.h>
#include <unistd.h>

using namespace ForjaLogros;
static int s_mal = 0, s_van = 0;
static void Va(bool bien, const std::string& que)
{
	s_van++;
	if (!bien)
		s_mal++, std::printf("MAL  %s\n", que.c_str());
}

static int s_puerto = 0;
static bool Red(const std::string& url, const std::string& post, int& http, std::vector<unsigned char>& body, SinRespuesta& why)
{
	why.error = static_cast<int>(0x80431063);
	const int s = socket(AF_INET, SOCK_STREAM, 0);
	sockaddr_in a{};
	a.sin_family = AF_INET;
	a.sin_port = htons(static_cast<uint16_t>(s_puerto));
	a.sin_addr.s_addr = htonl(INADDR_LOOPBACK); // never anywhere else
	std::string all;
	const std::string path = url.substr(url.find('/', url.find("://") + 3));
	const std::string ask = "POST " + path + " HTTP/1.1\r\nHost: prueba\r\nContent-Type: application/x-www-form-urlencoded\r\nContent-Length: " +
	                        std::to_string(post.size()) + "\r\nConnection: close\r\n\r\n" + post;
	if (connect(s, reinterpret_cast<sockaddr*>(&a), sizeof(a)) == 0 && write(s, ask.data(), ask.size()) == static_cast<ssize_t>(ask.size()))
	{
		char block[4096];
		for (ssize_t n; (n = read(s, block, sizeof(block))) > 0;)
			all.append(block, static_cast<size_t>(n));
	}
	close(s);
	const size_t end = all.find("\r\n\r\n");
	if (end == std::string::npos)
		return false;
	http = std::atoi(all.c_str() + 9);
	const size_t length = static_cast<size_t>(std::atoi(all.c_str() + all.find("Content-Length: ") + 16));
	body.assign(all.begin() + static_cast<long>(end) + 4, all.end());
	return body.size() == length;
}

// libSceImeDialog, as far as this goes.
struct Teclado
{
	bool sin_puntos = false; // no way of asking with dots is good
	char16_t* donde = nullptr;
	int abiertos = 0;
	bool Abre(int tipo, uint32_t opcion, char16_t* buffer)
	{
		const bool dots = opcion & 4;
		if (dots && (sin_puntos || (tipo != 1 && tipo != 4)))
			return false;
		donde = buffer;
		abiertos++;
		return true;
	}
	void Escribe(const std::u16string& text) { std::memcpy(donde, text.data(), text.size() * 2), donde[text.size()] = 0; }
};
static bool Abrir(Teclado& t, int clase, char16_t* buffer)
{
	int n = 0;
	const ForjaTeclado::Intento* const way = ForjaTeclado::Intentos(clase, n);
	for (int i = 0; i < n; i++)
		if (t.Abre(way[i].tipo, way[i].opcion, buffer))
			return true;
	return false;
}

int main(int argc, char** argv)
{
	if (argc < 3)
		return 2;
	{
		std::ifstream f(argv[1]);
		f >> s_puerto;
	}
	const std::string servidor = "http://127.0.0.1:" + std::to_string(s_puerto);
	const std::time_t bien = 1798675200;

	// The keyboards
	{
		char16_t buffer[201] = {};
		Teclado ps4;
		// The 1.15's two ways for the password: type 0 with 0x26, and type 0 with 0x4.
		Va(!ps4.Abre(0, 0x26, buffer) && !ps4.Abre(0, 0x4, buffer), "the 1.15's password keyboard doesn't open here either");
		Va(ps4.Abre(0, 0x22, buffer), "and its user's does");
		for (const int clase : {0, 1, 2, 3})
			Va(Abrir(ps4, clase, buffer), "keyboard " + std::to_string(clase));
		ps4.sin_puntos = true;
		Va(!Abrir(ps4, ForjaTeclado::Clave, buffer) && Abrir(ps4, ForjaTeclado::ClaveVisible, buffer), "without dots, the one that shows");
	}

	// Whatever is written, from the keyboard's 16 bits to the server and back.
	std::ifstream f(argv[2]);
	int claves = 0;
	for (std::string line; std::getline(f, line); claves++)
	{
		const size_t tab = line.find('\t');
		const std::string user = line.substr(0, tab), wanted = line.substr(tab + 1);
		char16_t buffer[201];
		std::fill(std::begin(buffer), std::end(buffer), u'x'); // what was there before
		ForjaTeclado::ToUtf16(wanted, buffer, 201);
		std::u16string typed(buffer);
		std::fill(std::begin(buffer), std::end(buffer), u'x');
		Teclado ps4;
		Va(Abrir(ps4, ForjaTeclado::Clave, buffer), "open");
		ps4.Escribe(typed);
		std::string text = ForjaTeclado::ToUtf8(buffer);
		Va(text == wanted, "the text of " + user);
		Cuenta c;
		c.servidor = servidor;
		Dicho d = PedirEntrada(user, text, c, Red, bien);
		Va(d.como == Entrada::Dentro && c.usuario == user && c.token == "llave-de-" + user, "it comes in: " + user + " (" + std::to_string(d.http) + ")");
		Va(text.empty(), "the password goes");
		std::string bad = wanted + "x";
		Cuenta other;
		other.servidor = servidor;
		d = PedirEntrada(user, bad, other, Red, bien);
		Va(d.como == Entrada::ClaveMala && other.token.empty(), "refused with one letter more: " + user);
	}

	const struct
	{
		const char* user;
		Entrada como;
		const char* dice;
	} modos[] = {{"modo-401", Entrada::ClaveMala, nullptr}, {"modo-403", Entrada::Fallo, "Access denied. Please verify your email address."}, {"modo-429", Entrada::Muchas, nullptr},
		{"modo-502", Entrada::Fallo, ""}, {"modo-vacia", Entrada::Fallo, ""}, {"modo-cortada", Entrada::SinRed, nullptr}};
	for (const auto& m : modos)
	{
		Cuenta c;
		c.servidor = servidor;
		std::string clave = "una";
		const Dicho d = PedirEntrada(m.user, clave, c, Red, bien);
		Va(d.como == m.como && c.token.empty() && (!m.dice || d.mensaje == m.dice), std::string(m.user) + ": " + std::to_string(static_cast<int>(d.como)) + " " + d.mensaje);
		Va(d.mensaje.find("una") == std::string::npos, "nothing of the password in the message");
	}

	// Without a network, with the date wrong, and with a certificate of another date.
	{
		const auto muda = [](bool cert) {
			return [cert](const std::string&, const std::string&, int&, std::vector<unsigned char>&, SinRespuesta& why) { return why = {static_cast<int>(0x80435060), cert}, false; };
		};
		const auto prueba = [&](bool cert, std::time_t now) {
			Cuenta c;
			std::string clave = "una";
			return PedirEntrada("yo", clave, c, muda(cert), now);
		};
		Va(prueba(false, bien).como == Entrada::SinRed && prueba(false, bien).mensaje == "0x80435060", "no network");
		Va(prueba(false, 1577836800).como == Entrada::Fecha, "the console thinks that it's 2020");
		Va(prueba(false, 0).como == Entrada::Fecha && prueba(false, 4102444800).como == Entrada::Fecha, "1970, 2100");
		Va(prueba(true, bien).como == Entrada::Fecha, "a certificate that isn't of today");
		Cuenta c;
		c.servidor = servidor;
		std::string clave = "clave-de-juguete";
		Va(PedirEntrada("PruebaForja", clave, c, Red, 0).como == Entrada::Dentro, "with a wrong date and an answer all the same: it comes in");
		clave = "";
		Va(PedirEntrada("yo", clave, c, Red, bien).como == Entrada::Fallo, "no password");
	}
	std::printf("%d claves, %d comprobaciones, %d mal\n", claves, s_van, s_mal);
	return s_mal != 0;
}
