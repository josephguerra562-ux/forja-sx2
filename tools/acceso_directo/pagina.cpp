// SPDX-License-Identifier: GPL-3.0+
// Forja SX2 1.16 (666): what a shortcut hands to Forja, on the PC: written, read back, old, damaged and written on purpose to do harm.
//   g++ -std=c++20 -fsanitize=address,undefined -I ps4/vm tools/acceso_directo/pagina.cpp -o /tmp/pagina && /tmp/pagina
#include "ForjaAccesoPagina.h"

#include <algorithm>
#include <cstdio>
#include <iterator>
#include <random>
#include <set>

using namespace ForjaAccesoPagina;

static int s_bad = 0, s_checks = 0;
static void Check(bool ok, const char* what)
{
	s_checks++;
	if (!ok)
		std::printf("MAL: %s\n", what), s_bad++;
}

int main()
{
	const long long now = 1798736400;
	const auto request = [&](const std::string& page, long long when) { return std::string(Marca) + page + "hora=" + std::to_string(when) + "\n"; };
	Juego out;
	std::string why;
	for (const Juego& game : {Juego{"/data/ForjaSX2/roms/Bully (USA).iso", "SLUS-21269", "Bully (USA)"}, Juego{"/mnt/usb0/PS2/ファイナル = X.chd", "SLPS-25088", "ファイナル = X"},
			 Juego{"/mnt/ext1/لعبة.iso", "", "لعبة"}, Juego{"/data/a%s%n.iso", "SCES_535.26", "%s%n"}})
	{
		const std::string page = Escribir(game, "Abre Forja", "Dañado");
		Check(!page.empty() && Leer(request(page, now - 5), now, out, why) && out == game, "ida y vuelta");
	}
	const std::string page = Escribir({"/data/x.iso", "SLUS-21269", "X"}, "a", "b");
	Check(!Leer(request(page, now - 601), now, out, why), "viejo de mas de diez minutos");
	Check(Leer(request(page, now - 599), now, out, why), "de hace casi diez minutos");
	Check(!Leer(request(page, now + 5000), now, out, why), "del futuro");
	Check(!Leer(std::string(Marca) + page, now, out, why), "sin hora");
	Check(!Leer(std::string(Marca) + page + "hora=99999999999999999999\n", now, out, why), "hora enorme");
	Check(!Leer(std::string(Marca) + page + "hora=-5\n", now, out, why), "hora negativa");
	Check(!Leer("", now, out, why) && !Leer("juego=/data/x.iso\n", now, out, why), "sin marca");
	Check(!Leer(request("titulo=nada\n", now), now, out, why), "sin juego");
	Check(!Leer(request("juego=../../x\nserie=\n", now), now, out, why), "ruta que no empieza en la raiz");
	Check(!Leer(request("juego=/data/../user/x.iso\n", now), now, out, why), "ruta que sube");
	Check(Leer(request("juego=/data/../x\nserie=SLUS-1\n", now), now, out, why) && out.ruta.empty() && out.serie == "SLUS-1", "ruta mala, queda la serie");
	Check(!Leer(request("serie=SLUS/../1\n", now), now, out, why), "serie con barras");
	Check(Leer(request(page + "nuevo=de otra version\nbasura\n=\n", now), now, out, why) && out.ruta == "/data/x.iso", "claves que no conoce");
	Check(!Leer(request(page + std::string(9000, 'x') + "\n", now), now, out, why), "demasiado largo");
	Check(Escribir({"/data/a\nserie=OTRA.iso", "SLUS-1", ""}, "", "").empty(), "nombre de archivo con salto de linea");
	Check(Escribir({"/" + std::string(1001, 'a'), "", ""}, "", "").empty(), "ruta larguisima");
	const std::string big = Escribir({"/" + std::string(990, 'a'), "SLUS-1", std::string(5000, 'b')}, std::string(5000, 'c'), std::string(5000, 'd'));
	Check(!big.empty() && big.size() <= Tope && Leer(request(big, now), now, out, why), "lo mas largo cabe");
	Check(Limpio("ñññ", 3) == "ñ" && Limpio("a\x01\x7f\nb", 9) == "ab", "corte entre letras y sin controles");
	Check(Version(0) == "01.00" && Version(1) == "01.01" && Version(100) == "02.00" && Version(9899) == "99.99" && Version(~0u) == "99.99", "versiones");
	std::set<unsigned> numbers;
	for (int i = 0; i < 300; i++)
		numbers.insert(Numero("/data/ForjaSX2/roms/Juego " + std::to_string(i) + ".iso"));
	Check(numbers.size() > 290 && *numbers.rbegin() < 100000, "numeros repartidos");
	std::mt19937 r(5);
	int taken = 0;
	const std::string whole = request(page, now);
	for (int i = 0; i < 300000; i++)
	{
		std::string t = whole;
		if (i % 4 == 0)
			t = std::string(i % 8 ? Marca : std::string_view()), std::generate_n(std::back_inserter(t), r() % 200, [&] { return char(r()); });
		else
			for (unsigned k = 0; k <= r() % 4; k++)
				t[r() % t.size()] = char(r());
		t.resize(r() % 3 ? t.size() : r() % (t.size() + 1));
		const bool ok = Leer(t, now, out, why);
		taken += ok;
		if (ok && ((out.ruta.empty() && out.serie.empty()) || (!out.ruta.empty() && !RutaBuena(out.ruta)) || (!out.serie.empty() && !SerieBuena(out.serie))))
			Check(false, "acepta algo que no debe");
	}
	std::printf("pagina: %d comprobaciones, %d mal; 300000 pedidos tocados, %d aceptados y todos con sentido\n", s_checks, s_bad, taken);
	return s_bad ? 1 : 0;
}
