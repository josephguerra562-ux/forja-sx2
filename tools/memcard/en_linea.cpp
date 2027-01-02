// SPDX-License-Identifier: GPL-3.0+
// Forja SX2 (652 in the app): plays ps4/vm/ForjaTarjeta.cpp in the PC: the host's memory card of a match, its copy and the way back, with the console
// switched off at each step (each file opened, written, renamed or erased) and after it the app that opens again. Whatever the step, the card is the one
// of before or the one with the match's saves, whole; and once the app has opened again, always the second. A guest's own card is never touched.
// It needs a /data of its own (as root):
//   g++ -std=c++20 -O2 -Ips4/vm -Ipcsx2 tools/memcard/en_linea.cpp ps4/vm/ForjaTarjeta.cpp ps4/vm/ForjaImportar.cpp -lz -o en_linea
//       -Wl,--wrap=fopen,--wrap=fwrite,--wrap=fsync,--wrap=rename,--wrap=unlink
//   unshare -m sh -c 'mkdir -p /data; mount -t tmpfs none /data; mkdir -p /data/ForjaSX2; ./en_linea'
#include "ForjaImportar.h"
#include "ForjaLanClave.h"
#include "ForjaTarjeta.h"

#include "SIO/Memcard/ForjaMcdFormat.h"

#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <string>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

using ForjaTarjeta::Bytes;
using ForjaTarjeta::Vuelta;

static bool s_habla = false;
void ProbeLog(const char* formato, ...)
{
	if (!s_habla)
		return;
	va_list a;
	va_start(a, formato);
	std::vprintf(formato, a);
	va_end(a);
}

// The console is switched off at that step; with sin_sitio, from there on nothing can be written.
static int s_paso = 0, s_corte = 0;
static bool s_sin_sitio = false;
static bool Corta(bool escribe)
{
	s_paso++;
	if (s_corte && s_paso == s_corte && !s_sin_sitio)
		_exit(77);
	return s_sin_sitio && escribe && s_paso >= s_corte;
}
extern "C" {
FILE* __real_fopen(const char*, const char*);
size_t __real_fwrite(const void*, size_t, size_t, FILE*);
int __real_fsync(int);
int __real_rename(const char*, const char*);
int __real_unlink(const char*);
FILE* __wrap_fopen(const char* a, const char* b) { return Corta(b[0] == 'w') ? nullptr : __real_fopen(a, b); }
size_t __wrap_fwrite(const void* d, size_t t, size_t n, FILE* f)
{
	if (s_corte && s_paso + 1 == s_corte && f != stdout) // half of it
	{
		__real_fwrite(d, 1, t * n / 2, f);
		std::fflush(f);
	}
	return Corta(true) ? 0 : __real_fwrite(d, t, n, f);
}
int __wrap_fsync(int f) { return Corta(false), __real_fsync(f); }
int __wrap_rename(const char* a, const char* b) { return Corta(true) ? -1 : __real_rename(a, b); }
int __wrap_unlink(const char* a) { return Corta(false), __real_unlink(a); }
}

static const std::string C = "/data/ForjaSX2/memcards/";
static Bytes Lee(const std::string& ruta)
{
	Bytes d;
	if (FILE* const f = __real_fopen(ruta.c_str(), "rb"))
	{
		std::fseek(f, 0, SEEK_END);
		d.resize(static_cast<size_t>(std::ftell(f)));
		std::rewind(f);
		if (!d.empty() && std::fread(d.data(), d.size(), 1, f) != 1)
			d.clear();
		std::fclose(f);
	}
	return d;
}
static void Pon(const std::string& ruta, const Bytes& d)
{
	FILE* const f = __real_fopen(ruta.c_str(), "wb");
	__real_fwrite(d.data(), 1, d.size(), f);
	std::fclose(f);
}
static std::vector<std::string> Hay(const std::string& carpeta)
{
	std::vector<std::string> v;
	if (DIR* const d = opendir(carpeta.c_str()))
	{
		while (const dirent* const e = readdir(d))
			if (e->d_name[0] != '.' && std::strcmp(e->d_name, "en-linea") != 0)
				v.push_back(e->d_name);
		closedir(d);
	}
	return v;
}
static void Limpia()
{
	for (const std::string& c : {C + "en-linea/", C})
		for (const std::string& n : Hay(c))
			__real_unlink((c + n).c_str());
	rmdir((C + "en-linea").c_str());
	rmdir(C.c_str());
	mkdir(C.c_str(), 0777);
}
static Bytes Con(Bytes c, uint32_t que) // something written in it
{
	for (size_t i = 3000000; i < 3100000; i++)
		c[i] = static_cast<uint8_t>((que = que * 1664525u + 1013904223u) >> 24);
	return c;
}
static int s_malos = 0;
static void Dice(bool bien, const std::string& que)
{
	s_malos += !bien;
	std::printf("%s  %s\n", bien ? "BIEN" : "MAL ", que.c_str());
	std::fflush(stdout);
}
static std::string Empieza(const std::string& tarjeta)
{
	Bytes imagen;
	if (!ForjaTarjeta::Lee(tarjeta, imagen))
		return {};
	ForjaLanClave::Sha256 s;
	s.Add(imagen.data(), imagen.size());
	return ForjaTarjeta::DelAnfitrion(tarjeta, "SLUS-20973", *reinterpret_cast<const ForjaTarjeta::Suma*>(s.End().data()));
}
static int Hijo(int corte, bool sin_sitio, const auto& que) // in a process of its own, cut there
{
	std::fflush(stdout);
	const pid_t p = fork();
	if (p == 0)
	{
		s_paso = 0, s_corte = corte, s_sin_sitio = sin_sitio;
		que();
		_exit(0);
	}
	int estado = 0;
	waitpid(p, &estado, 0);
	return WIFEXITED(estado) ? WEXITSTATUS(estado) : -1;
}

int main(int argc, char**)
{
	s_habla = argc > 1;
	if (access("/data/ForjaSX2", F_OK) != 0 || !Hay(C).empty())
		return std::puts("a /data/ForjaSX2 of its own, empty"), 2;
	const Bytes vacia = ForjaMcdFormat::Ps2(), mia = Con(vacia, 1), jugada = Con(vacia, 2), otra = Con(vacia, 3);
	const std::string copia = C + "en-linea/anfitrion.ps2";

	Limpia();
	Dice(Empieza("Mcd001.ps2") == "en-linea/anfitrion.ps2" && Lee(copia) == vacia && Hay(C).empty(), "sin tarjeta todavia: una nueva, con formato");
	Pon(copia, jugada);
	Dice(ForjaTarjeta::Devuelve() == Vuelta::Guardada && Lee(C + "Mcd001.ps2") == jugada && Hay(C + "en-linea").empty() && Hay(C).size() == 1, "y lo guardado se queda en ella");
	Dice(ForjaTarjeta::Devuelve() == Vuelta::NoHabia, "una sola vez");
	Limpia();
	Pon(C + "Mcd001.ps2", mia);
	Dice(!Empieza("Mcd001.ps2").empty() && Lee(copia) == mia && ForjaTarjeta::Devuelve() == Vuelta::Igual && Lee(C + "Mcd001.ps2") == mia && Hay(C).size() == 1, "si nadie guarda, no se toca ni se hace otra copia");
	Bytes blanca(ForjaMcdFormat::Tamano8, 0xFF);
	Pon(C + "Mcd001.ps2", blanca);
	Dice(!Empieza("Mcd001.ps2").empty() && Lee(copia) == vacia, "una en blanco: con formato");
	ForjaTarjeta::Devuelve();
	for (const Bytes& rara : {Bytes(131072, 0), Bytes(ForjaMcdFormat::Tamano8, 7), Bytes(vacia.begin(), vacia.end() - 528), Bytes(8u << 20, 0)})
	{
		Pon(C + "Mcd001.ps2", rara);
		Dice(Empieza("Mcd001.ps2").empty() && Lee(C + "Mcd001.ps2") == rara && Hay(C + "en-linea").empty(), "algo que no es una tarjeta entera: sin ella, y no se toca");
	}
	mkdir((C + "carpeta.ps2").c_str(), 0777);
	Dice(Empieza("carpeta.ps2").empty(), "una tarjeta de carpeta: sin ella");
	rmdir((C + "carpeta.ps2").c_str());
	for (const char* const n : {"../Mcd001.ps2", "", ".", "en-linea/x.ps2", "a\nb.ps2"})
		Dice(Empieza(n).empty(), std::string("un nombre que se sale de la carpeta"));

	Limpia();
	Pon(C + "Mcd001.ps2", mia);
	Empieza("Mcd001.ps2");
	Pon(copia, jugada);
	Pon(C + "Mcd001.ps2", otra); // by FTP, say
	Dice(ForjaTarjeta::Devuelve() == Vuelta::Aparte && Lee(C + "Mcd001.ps2") == otra && Lee(C + "en-linea/aparte SLUS-20973.ps2") == jugada, "la tarjeta cambio mientras tanto: lo guardado queda aparte");
	{
		Limpia();
		Pon(C + "Mcd001.ps2", mia);
		Empieza("Mcd001.ps2");
		Pon(copia, jugada);
		Bytes i;
		Dice(ForjaTarjeta::Lee("Mcd001.ps2", i) && i == jugada, "otra partida antes de devolverla: los demas reciben lo guardado");
	}

	// Switched off at each step of the beginning
	int n = 1, malos = 0;
	for (;; n++)
	{
		Limpia();
		Pon(C + "Mcd001.ps2", mia);
		if (Hijo(n, false, [] { Empieza("Mcd001.ps2"); }) != 77)
			break;
		malos += Lee(C + "Mcd001.ps2") != mia;
		const Vuelta v = ForjaTarjeta::Devuelve();
		malos += (v != Vuelta::NoHabia && v != Vuelta::Igual) || Lee(C + "Mcd001.ps2") != mia;
	}
	Dice(malos == 0 && n > 8, "apagada en cada uno de los " + std::to_string(n - 1) + " pasos de empezar: la tarjeta, como estaba");

	// And of the way back, and then again in the next time the app opens
	int vueltas = 0;
	malos = 0;
	for (n = 1;; n++)
	{
		int fin = 0;
		for (int m = 1 + n % 5;; m += 5) // one of each five of the second, or it takes minutes
		{
			Limpia();
			Pon(C + "Mcd001.ps2", mia);
			Empieza("Mcd001.ps2");
			Pon(copia, jugada);
			fin = Hijo(n, false, [] { ForjaTarjeta::Devuelve(); });
			Bytes ahora = Lee(C + "Mcd001.ps2");
			malos += ahora != mia && ahora != jugada;
			const int otra_vez = Hijo(m, false, [] { ForjaTarjeta::Devuelve(); });
			ahora = Lee(C + "Mcd001.ps2");
			malos += ahora != mia && ahora != jugada;
			ForjaTarjeta::Devuelve();
			malos += Lee(C + "Mcd001.ps2") != jugada || !Hay(C + "en-linea").empty();
			bool antes = false;
			for (const std::string& h : Hay(C))
				antes |= h != "Mcd001.ps2" && Lee(C + h) == mia;
			malos += !antes;
			vueltas++;
			if (otra_vez != 77)
				break;
		}
		if (fin != 77)
			break;
	}
	Dice(malos == 0 && n > 10, "apagada en cada uno de los " + std::to_string(n - 1) + " pasos de devolverla, y otra vez al volver (" + std::to_string(vueltas) +
								   " maneras): siempre entera, al final con lo guardado, y con la copia de antes");

	malos = 0;
	for (n = 1; n < 40; n++)
	{
		Limpia();
		Pon(C + "Mcd001.ps2", mia);
		Empieza("Mcd001.ps2");
		Pon(copia, jugada);
		Hijo(n, true, [] { ForjaTarjeta::Devuelve(); });
		const Bytes ahora = Lee(C + "Mcd001.ps2");
		malos += ahora != mia && ahora != jugada;
		malos += ForjaTarjeta::Devuelve() == Vuelta::Fallo || Lee(C + "Mcd001.ps2") != jugada;
	}
	Dice(malos == 0, "sin sitio en el disco: la tarjeta como estaba, y lo guardado entra en cuanto hay sitio");

	// 677 in the app: each save goes to the card as soon as it's whole, and the app may be cut at any step of that too.
	using ForjaTarjeta::Asegura;
	const Bytes segunda = Con(vacia, 4);
	Bytes media = jugada; // a third save, halfway
	std::copy(segunda.begin() + 3000000, segunda.begin() + 3040000, media.begin() + 3000000);
	Limpia();
	Pon(C + "Mcd001.ps2", mia);
	Dice(Asegura(jugada) == Vuelta::NoHabia && Lee(C + "Mcd001.ps2") == mia, "sin partida en linea no se toca nada");
	Empieza("Mcd001.ps2");
	Dice(Asegura(mia) == Vuelta::Igual && Hay(C).size() == 1, "nadie guardo todavia: ni copia");
	Pon(copia, jugada);
	Dice(Asegura(jugada) == Vuelta::Guardada && Lee(C + "Mcd001.ps2") == jugada && Asegura(jugada) == Vuelta::Igual, "lo guardado ya esta en la tarjeta, con el juego abierto");
	Pon(copia, segunda);
	Dice(Asegura(segunda) == Vuelta::Guardada && Lee(C + "Mcd001.ps2") == segunda && Hay(C).size() == 2, "y otra vez, con una sola copia de antes de la partida");
	Pon(copia, media);
	Dice(ForjaTarjeta::Devuelve(false) == Vuelta::AMedias && Lee(C + "Mcd001.ps2") == segunda && Lee(C + "en-linea/aparte SLUS-20973.ps2") == media, "un corte a medio guardar: queda el ultimo entero, y lo de a medias aparte");
	Limpia();
	Pon(C + "Mcd001.ps2", mia);
	Empieza("Mcd001.ps2");
	Pon(copia, jugada);
	Asegura(jugada);
	Pon(copia, segunda);
	Dice(ForjaTarjeta::Devuelve() == Vuelta::Guardada && Lee(C + "Mcd001.ps2") == segunda && Hay(C).size() == 2 && Hay(C + "en-linea").empty(), "al terminar bien: lo ultimo, sin mas copias");
	Limpia();
	Pon(C + "Mcd001.ps2", mia);
	Empieza("Mcd001.ps2");
	Pon(copia, jugada);
	Asegura(jugada);
	Pon(C + "Mcd001.ps2", otra);
	Pon(copia, segunda);
	Dice(Asegura(segunda) == Vuelta::Aparte && ForjaTarjeta::Devuelve() == Vuelta::Aparte && Lee(C + "Mcd001.ps2") == otra, "si la tarjeta cambio por otro lado, no se pisa");
	for (const int vez : {1, 2})
		for (const bool sin : {false, true})
		{
			int aparte = 0;
			malos = 0;
			for (n = 1; n < 200; n++)
			{
				Limpia();
				Pon(C + "Mcd001.ps2", mia);
				Empieza("Mcd001.ps2");
				Pon(copia, jugada);
				if (vez == 2)
				{
					Asegura(jugada);
					Pon(copia, segunda);
				}
				const Bytes &ultima = vez == 2 ? segunda : jugada, &antes = vez == 2 ? jugada : mia;
				const int fin = Hijo(n, sin, [&] { Asegura(ultima); });
				Bytes ahora = Lee(C + "Mcd001.ps2");
				malos += ahora != antes && ahora != ultima;
				if (ForjaTarjeta::Devuelve(false) == Vuelta::AMedias) // it wasn't noted yet: it may be half a save, and it's said
					aparte++, malos += Lee(C + "Mcd001.ps2") != antes || Lee(C + "en-linea/aparte SLUS-20973.ps2") != ultima;
				else
					malos += Lee(C + "Mcd001.ps2") != ultima;
				bool guardada = Lee(C + "Mcd001.ps2") == mia; // it may still be the card itself
				for (const std::string& h : Hay(C))
					guardada |= h != "Mcd001.ps2" && Lee(C + h) == mia;
				malos += !guardada;
				if (sin ? n >= 40 : fin != 77)
					break;
			}
			Dice(malos == 0 && n > 8, std::string(sin ? "sin sitio desde" : "apagada en") + " cada uno de los " + std::to_string(n - 1) + " pasos de asegurar el guardado " + std::to_string(vez) +
										  ": la tarjeta siempre entera, y al abrir otra vez, con lo guardado (" + std::to_string(aparte) + " aparte, y se dice)");
		}

	Limpia();
	Pon(C + "Mcd001.ps2", mia);
	const std::string suya = ForjaTarjeta::DelInvitado("SLUS-20973", jugada);
	Dice(suya == "en-linea/sala SLUS-20973.ps2" && Lee(C + suya) == jugada && Lee(C + "Mcd001.ps2") == mia, "el invitado: la copia aparte, y la suya sin tocar");
	Pon(C + suya, otra); // it went on alone, and saved
	Dice(ForjaTarjeta::Devuelve() == Vuelta::NoHabia && Lee(C + suya) == otra && Lee(C + "Mcd001.ps2") == mia, "lo que guardo solo sigue ahi");
	ForjaTarjeta::DelInvitado("SLUS-20973", jugada);
	Dice(Lee(C + suya) == jugada && Lee(C + "en-linea/sala SLUS-20973 (anterior).ps2") == otra, "y con otra sala, una vuelta mas");
	Dice(ForjaTarjeta::DelInvitado("../../x", jugada) == "en-linea/sala ______x.ps2" && ForjaTarjeta::DelInvitado("A", Bytes(100)).empty(), "ni nombres raros ni lo que no es una tarjeta");
	const std::string dia = ForjaTarjeta::DelInvitado("SLUS-20973", jugada, "Burnout 3: Takedown\n../x 31-12-2026");
	Dice(dia == "en-linea/sala SLUS-20973 Burnout 3 Takedown x 31-12-2026.ps2" && Lee(C + dia) == jugada && dia == ForjaTarjeta::DeInvitado("SLUS-20973", "Burnout 3: Takedown\n../x 31-12-2026"), "con el juego y el dia: " + dia);
	Pon(C + dia, segunda); // alone for a while
	ForjaTarjeta::DelInvitado("SLUS-20973", jugada, "Burnout 3 Takedown x 31-12-2026");
	Pon(C + dia, otra);
	ForjaTarjeta::DelInvitado("SLUS-20973", jugada, "Burnout 3 Takedown x 31-12-2026");
	ForjaTarjeta::DelInvitado("SLUS-20973", jugada, "Burnout 3 Takedown x 31-12-2026");
	const std::string sin_ps2 = C + dia.substr(0, dia.size() - 4);
	Dice(Lee(sin_ps2 + " (anterior).ps2") == otra && Lee(sin_ps2 + " (anterior 2).ps2") == segunda, "volver dos veces a la misma partida no se lleva lo que guardo solo");
	for (int i = 0; i < 14; i++)
	{
		Pon(C + "Mcd001.ps2", Con(mia, static_cast<uint32_t>(100 + i)));
		Empieza("Mcd001.ps2");
		Pon(copia, Con(mia, static_cast<uint32_t>(200 + i)));
		ForjaTarjeta::Devuelve();
	}
	Dice(Hay(C).size() <= 1 + ForjaImportar::BackupsKept + ForjaImportar::PlayedKept, "catorce partidas: " + std::to_string(Hay(C).size() - 1) + " copias de antes");
	Limpia();
	std::printf(s_malos ? "%d MAL\n" : "TODO BIEN\n", s_malos);
	return s_malos != 0;
}
