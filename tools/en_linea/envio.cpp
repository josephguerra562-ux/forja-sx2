// SPDX-License-Identifier: GPL-3.0+
// Forja SX2 (650 in the app): plays ps4/vm/ForjaEnvio.cpp in the PC, with a clock of its own: a house's uplink with its queue, the way to the others with
// its delay, its losses and its jitter, and one to three guests. And the absurd datagrams that somebody with the room's code could send.
//   g++ -std=c++20 -O2 -Ips4/vm tools/en_linea/envio.cpp ps4/vm/ForjaEnvio.cpp -lzstd -o envio && ./envio [seed]
#include "ForjaEnvio.h"

#include <zstd.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <vector>

using namespace ForjaEnvio;

static uint32_t s_azar = 88172645;
static uint32_t Dado() { return s_azar ^= s_azar << 13, s_azar ^= s_azar >> 17, s_azar ^= s_azar << 5; }
static int s_malos = 0;
static void Dice(bool bien, const char* que)
{
	s_malos += !bien;
	std::printf("%s  %s\n", bien ? "BIEN" : "MAL ", que);
	std::fflush(stdout);
}

static std::vector<uint8_t> Ruido(size_t n) // it doesn't compress
{
	std::vector<uint8_t> v(n);
	for (uint8_t& b : v)
		b = static_cast<uint8_t>(Dado() >> 11);
	return v;
}

struct Red
{
	double mbps, ida_vuelta, perdido, vaiven = 0, cola_ms = 250; // of the uplink's router
	int invitados = 1;
	double megas = 3;
	double corte_s = 0; // two seconds with nothing getting through, at that moment
	double baja_s = 0; // from then on a third of the speed: somebody else began to upload
};
struct Camino
{
	std::multimap<uint64_t, std::pair<int, std::vector<uint8_t>>> en_vuelo;
};

static void Prueba(const Red& red)
{
	const std::vector<uint8_t> datos = Ruido(static_cast<size_t>(red.megas * 1048576));
	const Tipo tipo = datos.size() > Tope(Tipo::Tarjeta) ? Tipo::Estado : Tipo::Tarjeta;
	const auto paquete = Prepara({{tipo, "Mcd001.ps2", datos}});
	std::vector<std::unique_ptr<Emisor>> emisor;
	std::vector<std::unique_ptr<Receptor>> receptor;
	for (int i = 0; i < red.invitados; i++)
	{
		emisor.push_back(std::make_unique<Emisor>(paquete, 77, static_cast<int>(red.ida_vuelta)));
		receptor.push_back(std::make_unique<Receptor>(77, Bit(tipo)));
	}
	Camino ida, vuelta;
	uint64_t ahora = 1000000, libre = 0; // when the uplink ends with what it has
	double cola_peor = 0, cola_suma = 0;
	uint64_t cola_n = 0, llenos = 0;
	const auto Tarda = [&] { return static_cast<uint64_t>((red.ida_vuelta / 2 + (red.vaiven > 0 ? Dado() % 1000 / 1000.0 * red.vaiven : 0)) * 1000); };
	const auto Pierde = [&] {
		return Dado() % 10000 < red.perdido * 100 || (red.corte_s > 0 && ahora > red.corte_s * 1e6 && ahora < (red.corte_s + 2) * 1e6);
	};
	std::vector<uint64_t> vez(static_cast<size_t>(red.invitados), 0), fin(static_cast<size_t>(red.invitados), 0);
	const uint64_t empezo = ahora, limite = ahora + 1800ull * 1000000;
	int faltan = red.invitados;
	while (faltan && ahora < limite)
	{
		ahora += 500;
		for (; !ida.en_vuelo.empty() && ida.en_vuelo.begin()->first <= ahora; ida.en_vuelo.erase(ida.en_vuelo.begin()))
		{
			const auto& [quien, d] = ida.en_vuelo.begin()->second;
			receptor[static_cast<size_t>(quien)]->Recibe(d.data(), d.size(), ahora);
		}
		for (; !vuelta.en_vuelo.empty() && vuelta.en_vuelo.begin()->first <= ahora; vuelta.en_vuelo.erase(vuelta.en_vuelo.begin()))
		{
			const auto& [quien, d] = vuelta.en_vuelo.begin()->second;
			emisor[static_cast<size_t>(quien)]->Recibe(d.data(), d.size(), ahora);
			vez[static_cast<size_t>(quien)] = std::min(vez[static_cast<size_t>(quien)], ahora); // the thread wakes up with what comes
		}
		for (int i = 0; i < red.invitados; i++)
		{
			const size_t k = static_cast<size_t>(i);
			if (ahora >= vez[k])
				vez[k] = ahora + 1000 + emisor[k]->Turno(ahora, [&](const uint8_t* d, size_t n) {
					const double mbps = red.baja_s > 0 && ahora > red.baja_s * 1e6 ? red.mbps / 3 : red.mbps;
					const uint64_t sale = std::max(libre, ahora) + static_cast<uint64_t>((n + 48) * 8 / mbps);
					const double cola = static_cast<double>(std::max(libre, ahora) - ahora) / 1000;
					cola_peor = std::max(cola_peor, cola), cola_suma += cola, cola_n++;
					if (cola > red.cola_ms)
						return void(llenos++);
					libre = sale;
					if (!Pierde())
						ida.en_vuelo.emplace(sale + Tarda(), std::make_pair(i, std::vector<uint8_t>(d, d + n)));
				});
			if (ahora % 5000 == 0 || !ida.en_vuelo.empty())
				receptor[k]->Turno(ahora, [&](const uint8_t* d, size_t n) {
					if (!Pierde())
						vuelta.en_vuelo.emplace(ahora + Tarda(), std::make_pair(i, std::vector<uint8_t>(d, d + n)));
				});
			if (!fin[k] && emisor[k]->Entero())
				fin[k] = ahora, faltan--;
		}
	}
	bool bien = faltan == 0;
	uint32_t enviados = 0, repetidos = 0;
	for (int i = 0; i < red.invitados; i++)
	{
		const size_t k = static_cast<size_t>(i);
		enviados += emisor[k]->Enviados(), repetidos += emisor[k]->Repetidos();
		std::vector<Pieza> piezas;
		bien = bien && receptor[k]->Entero() && Abre(receptor[k]->Toma(), piezas) && piezas.size() == 1 && piezas[0].datos == datos && piezas[0].nombre == "Mcd001.ps2";
	}
	const double s = static_cast<double>(*std::max_element(fin.begin(), fin.end()) - empezo) / 1e6;
	const double ideal = static_cast<double>(paquete->bytes.size()) * red.invitados * 8 / 1e6 / red.mbps;
	s_malos += !bien;
	std::printf("%s  %5.1f Mbps, %3.0f ms, %.0f %% perdido, vaiven %2.0f, %d invitado(s), %5.1f MB%s: %6.1f s (lo ideal %6.1f: %3.0f %%), cola %3.0f ms de media y %3.0f de maximo, repetidos %.1f %%, "
				"no cabian %llu\n",
		bien ? "BIEN" : "MAL ", red.mbps, red.ida_vuelta, red.perdido, red.vaiven, red.invitados, red.megas, red.corte_s > 0 ? ", con un corte de 2 s" : red.baja_s > 0 ? ", baja a un tercio" : "", s, ideal,
		ideal * 100 / s, cola_n ? cola_suma / cola_n : 0, cola_peor, enviados ? 100.0 * repetidos / enviados : 0, static_cast<unsigned long long>(llenos));
	std::fflush(stdout);
}

#pragma pack(push, 1)
struct F
{
	uint8_t tipo;
	char nombre[32];
	uint32_t entera, viaja;
	uint8_t suma[16];
};
#pragma pack(pop)
static std::vector<uint8_t> UnaLista(uint32_t tanda, const std::vector<F>& fichas, int dice = -1)
{
	std::vector<uint8_t> d(6 + fichas.size() * sizeof(F));
	d[0] = 1;
	std::memcpy(&d[1], &tanda, 4);
	d[5] = static_cast<uint8_t>(dice < 0 ? static_cast<int>(fichas.size()) : dice);
	if (!fichas.empty())
		std::memcpy(&d[6], fichas.data(), fichas.size() * sizeof(F));
	return d;
}
static void Mete(Receptor& r, const std::vector<uint8_t>& d) // exactly those bytes: the sanitizer sees one more
{
	std::unique_ptr<uint8_t[]> justo(new uint8_t[d.size()]);
	std::memcpy(justo.get(), d.data(), d.size());
	r.Recibe(justo.get(), d.size(), 1000);
}

static void Hostil()
{
	const uint32_t todos = Bit(Tipo::Tarjeta) | Bit(Tipo::Estado);
	const auto No = [&](const char* que, const std::vector<F>& f, int dice = -1, uint32_t tipos = Bit(Tipo::Tarjeta)) {
		Receptor r(5, tipos);
		Mete(r, UnaLista(5, f, dice));
		Dice(r.Rechazado() && !r.Entero(), que);
	};
	No("una lista sin nada", {});
	No("dice ocho y trae una", {{1, "a", 100, 50, {}}}, 8);
	No("dice doscientas", {{1, "a", 100, 50, {}}}, 200);
	No("una tarjeta de 4 GB", {{1, "a", 0xFFFFFFFF, 50, {}}});
	No("una tarjeta de 73 MB", {{1, "a", 73u << 20, 50, {}}});
	No("comprimida ocupa 4 GB", {{1, "a", 8650752, 0xFFFFFFF0, {}}});
	No("de cero bytes", {{1, "a", 0, 0, {}}});
	No("un estado, cuando solo se acepta la tarjeta", {{2, "a", 1000, 500, {}}});
	No("un tipo que no existe", {{31, "a", 1000, 500, {}}}, -1, 0xFFFFFFFF);
	No("un tipo 200", {{200, "a", 1000, 500, {}}}, -1, 0xFFFFFFFF);
	No("dos estados de 160 MB: mas de lo que cabe en una entrega", {{2, "a", 160u << 20, 500, {}}, {2, "b", 160u << 20, 500, {}}}, -1, todos);
	{
		Receptor r(5, todos);
		Mete(r, UnaLista(6, {{1, "a", 1000, 500, {}}}));
		Dice(!r.Rechazado() && r.Kilobytes() == 0, "la lista de otra entrega no cuenta");
	}
	{
		// 72 MB of zeros in a few KB, that say to be 1000 bytes; and the other way round.
		std::vector<uint8_t> ceros(72u << 20), zip(1u << 20);
		zip.resize(ZSTD_compress(zip.data(), zip.size(), ceros.data(), ceros.size(), 3));
		Paquete p;
		p.bytes = zip;
		Ficha f;
		f.tipo = 1, f.entera = 1000, f.viaja = static_cast<uint32_t>(zip.size());
		p.fichas = {f};
		std::vector<Pieza> piezas;
		Dice(!Abre(Paquete(p), piezas) && piezas.empty(), "se infla a mas de lo que dijo");
		p.fichas[0].entera = 72u << 20;
		Dice(!Abre(Paquete(p), piezas), "la suma no es la suya");
		p.fichas[0].viaja += 1;
		Dice(!Abre(Paquete(p), piezas), "dice que trae mas de lo que trajo");
		p.fichas[0].viaja = 9, p.bytes = Ruido(9);
		Dice(!Abre(Paquete(p), piezas), "no es zstd");
	}
	{
		const auto paquete = Prepara({{Tipo::Tarjeta, "../../data/x\n%s/$(rm)", Ruido(5000)}});
		Dice(paquete && std::strcmp(paquete->fichas[0].nombre, "dataxsrm") == 0, "el nombre se queda solo en letras");
	}
	// At random, both ways, with the delivery going on: nothing out of its place, and it ends well all the same.
	long n = 0;
	bool bien = true;
	for (int vuelta = 0; vuelta < 60; vuelta++)
	{
		const std::vector<uint8_t> datos = Ruido(200000 + Dado() % 100000);
		const auto paquete = Prepara({{Tipo::Tarjeta, "x", datos}});
		Emisor e(paquete, 9, 30);
		Receptor r(9, Bit(Tipo::Tarjeta));
		uint64_t ahora = 1000000;
		std::vector<std::vector<uint8_t>> alla, aca;
		for (int i = 0; i < 60000 && !e.Entero(); i++)
		{
			ahora += 2000;
			e.Turno(ahora, [&](const uint8_t* d, size_t k) { alla.emplace_back(d, d + k); });
			r.Turno(ahora, [&](const uint8_t* d, size_t k) { aca.emplace_back(d, d + k); });
			const auto Estropea = [&](std::vector<uint8_t> d) { // heads and lengths; not the block's own bytes, that only who signs them can change
				if (d[0] == 2)
				{
					switch (Dado() % 4)
					{
						case 0: d.resize(1 + Dado() % d.size()); break;
						case 1: d[13 + Dado() % 4] ^= static_cast<uint8_t>(1 + Dado() % 255), d.resize(18 + Dado() % 600); break;
						case 2: d[1 + Dado() % 4] ^= static_cast<uint8_t>(1 + Dado() % 255); break;
						default: d.assign(1 + Dado() % 40, static_cast<uint8_t>(Dado())); break;
					}
				}
				else
					for (int k = 0; k < 6; k++)
						d[Dado() % d.size()] = static_cast<uint8_t>(Dado());
				return d;
			};
			for (const auto& d : alla)
			{
				std::unique_ptr<uint8_t[]> justo(new uint8_t[d.size()]);
				std::memcpy(justo.get(), d.data(), d.size());
				r.Recibe(justo.get(), d.size(), ahora);
				if (Dado() % 3 == 0) // after the good list: the first one is the one that counts
					Mete(r, Estropea(d)), n++;
			}
			alla.clear();
			for (auto d : aca)
			{
				if (vuelta % 2) // the guest lies: at worst it gets nothing
				{
					d = Estropea(d), n++;
					if (Dado() % 2)
						d.resize(1 + Dado() % d.size());
				}
				std::unique_ptr<uint8_t[]> justo(new uint8_t[d.size()]);
				std::memcpy(justo.get(), d.data(), d.size());
				e.Recibe(justo.get(), d.size(), ahora);
			}
			aca.clear();
			if (vuelta % 2 && i > 3000)
				break;
		}
		if (vuelta % 2 == 0)
		{
			std::vector<Pieza> piezas;
			bien = bien && e.Entero() && r.Entero() && Abre(r.Toma(), piezas) && piezas[0].datos == datos;
		}
	}
	std::printf("      %ld datagramas absurdos\n", n);
	Dice(bien, "con datagramas absurdos en medio, llega entera");
}

int main(int argc, char** argv)
{
	if (argc > 1)
		s_azar ^= static_cast<uint32_t>(std::atoi(argv[1])) * 2654435761u | 1;
	Hostil();
	{
		std::vector<uint8_t> grande(66u << 20, 0xFF);
		for (size_t i = 0; i < grande.size(); i += 97)
			grande[i] = static_cast<uint8_t>(Dado());
		const auto p = Prepara({{Tipo::Tarjeta, "64", grande}, {Tipo::Estado, "e", Ruido(3000000)}});
		std::vector<Pieza> piezas;
		Dice(p && Abre(Paquete(*p), piezas) && piezas.size() == 2 && piezas[0].datos == grande && piezas[1].tipo == Tipo::Estado, "una de 64 MB y otra cosa, ida y vuelta");
	}
	for (const double mbps : {1.0, 2.0, 5.0, 10.0, 20.0})
		for (const double ms : {30.0, 80.0, 150.0})
			for (const double perdido : {0.0, 1.0, 3.0})
				Prueba({mbps, ms, perdido, 5, 250, 1, 2});
	Prueba({100, 2, 0, 1, 50, 1, 20}); // the same house
	Prueba({300, 3, 0.5, 4, 50, 3, 10});
	Prueba({1, 60, 1, 10, 600, 3, 1}); // a slow uplink with a long queue, and three guests
	Prueba({5, 60, 1, 10, 600, 3, 2});
	Prueba({10, 90, 1, 30, 40, 2, 3}); // a short queue, and a wifi that jumps
	Prueba({5, 60, 1, 10, 250, 1, 4, 3}); // cut for two seconds
	Prueba({6, 60, 0, 5, 400, 1, 6, 0, 4}); // a third of the speed from the fourth second on
	Prueba({20, 60, 1, 5, 250, 1, 80}); // the biggest there can be
	std::printf(s_malos ? "%d MAL\n" : "TODO BIEN\n", s_malos);
	return s_malos != 0;
}
