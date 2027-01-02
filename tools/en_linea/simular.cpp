// SPDX-License-Identifier: GPL-3.0+
// Forja SX2 (631 and 641 in the app): how much delay a match in línea ends up with and what it costs in waits, over networks of every kind. The code is
// ps4/vm/ForjaEnLinea.cpp itself, once for each console, with the clock and the network of simular_reloj.h: half an hour of a match takes some
// seconds, and nothing else that the PC does changes it. The "game" is a number that depends on every controller of every frame.
// "retraso" is from when a controller is read to when the frame that it is for begins, in every console; it doesn't have what the game takes to
// make the picture and the TV to show it (pantalla.cpp).
//   bash tools/en_linea/simular.sh [minutes] [part of a case's name] [talk]     (simular.sh: how to mix it with an older one)
#include "simular_reloj.h"

struct Caso;
struct Resultado
{
	bool entro = false;
	uint32_t cuadros = 0, suma = 1, separadas = 0, esperas = 0, esperado_ms = 0, largos = 0, primeras = 0, primeras_ms = 0;
	double retraso = 0, fps = 0, peor = 0, kbps = 0, real_ms = 0, real_peor = 0; // real: from when the controller was read to its frame
	int final = 0, motivo = 0, puerto = 0;
	uint64_t bytes = 0;
	int64_t desde = 0;
	std::string curva; // the delay each five seconds
	std::vector<uint32_t> sumas; // each 60 frames
};
struct Red
{
	double base = 0, vaiven = 0; // ms one way; how much it moves (most of them less than half of it, one of each hundred up to four times)
	double perdidos = 0; // of 1
	double pausa_cada = 0, pausa_ms = 0; // s, ms: the Wi-Fi goes away for a moment
	double racha_cada = 0, racha_ms = 0; // s, ms: nothing arrives for a moment
	double lenta_cada = 0, lenta_dura = 0, lenta_ms = 0; // s, s, ms: somebody else in the house downloads
};
struct Tramo
{
	double desde; // of 1
	Red red;
};
struct Caso
{
	const char* nombre;
	std::vector<Tramo> tramos;
	int consolas = 2;
	double pesados = 0, deriva = 0; // frames that take longer than they have, of 1; the second console's clock, of each million
	uint32_t carga_cada = 0;
	double carga_ms = 0;
	int version[4] = {1, 1, 1, 1};
	double hz = 59.94, fase = 0; // ms: each console's first frame, after the one before
	double tv_fase = 0, tv_ppm = 0; // 643 in the app: ms, each TV's refresh after the one before; the second one's clock. 0: without it
	double vecinos = 1; // 644 in the app, of 1: until when what a guest sends to another one gets there
};
static bool s_habla = false;
static uint32_t s_cuadro_visto = 0;
namespace SimVoz // 680 in the app: datagrams like ForjaVoz.cpp's, with the time when they left inside
{
	static int64_t toca[4] = {};
	static uint64_t salen = 0, llegan = 0, malos = 0;
	static double ms = 0, peor = 0;
	static void Nueva() { salen = llegan = malos = 0, ms = peor = 0, std::fill(std::begin(toca), std::end(toca), 0); }
	static size_t Sale(int yo, uint8_t* d)
	{
		if (SimReloj::t < toca[yo])
			return 0;
		toca[yo] = std::max(toca[yo] + 20000000, SimReloj::t - 40000000);
		const size_t n = 40 + static_cast<size_t>(SimReloj::t / 1000 % 40);
		std::memset(d, 0, n);
		d[0] = static_cast<uint8_t>(yo), d[1] = 3, d[13] = static_cast<uint8_t>(yo);
		std::memcpy(d + 5, &SimReloj::t, 8);
		salen++;
		return n;
	}
	static void Llega(int aqui, int lugar, const uint8_t* d, size_t n)
	{
		int64_t t;
		std::memcpy(&t, d + 5, 8);
		const double tardo = static_cast<double>(SimReloj::t - t) / 1e6;
		malos += n < 40 || lugar == aqui || d[13] != lugar;
		llegan++, ms += tardo, peor = std::max(peor, tardo);
	}
} // namespace SimVoz

#include SIM_COPIAS

static void Corre(const Caso& caso, uint32_t cuadros, uint64_t semilla, std::vector<Resultado>& r)
{
	std::map<int, int64_t> racha, lenta; // and when nothing of it arrives, or its house downloads
	r.assign(static_cast<size_t>(caso.consolas), {});
	Sim::tomas.clear();
	Sim::red.x = 88172645463325252ull ^ (semilla * 0x9E3779B97F4A7C15ull);
	s_cuadro_visto = 0;
	SimVoz::Nueva();
	std::map<int, int64_t> pausa; // by the port that sends: when its Wi-Fi goes away
	Sim::tarda = [&](int de, int para) -> double {
		const double va = static_cast<double>(s_cuadro_visto) / cuadros;
		if (va >= caso.vecinos && r[0].puerto && de != r[0].puerto && para != r[0].puerto)
			return -1;
		Red red = caso.tramos[0].red;
		for (const Tramo& t : caso.tramos)
			if (va >= t.desde)
				red = t.red;
		if (Sim::red.Uno() < red.perdidos)
			return -1;
		const auto Toca = [](int64_t& p, double cada, double dura) { // inside of one of them, or the next one's time
			if (p == 0 || SimReloj::t > p + static_cast<int64_t>(dura * 1e6))
				p = SimReloj::t + static_cast<int64_t>(cada * (0.5 + Sim::red.Uno()) * 1e9);
			return SimReloj::t >= p;
		};
		if (red.racha_cada > 0 && Toca(racha[de], red.racha_cada, red.racha_ms))
			return -1;
		double ms = red.base + red.vaiven * std::min(4.0, -0.35 * std::log(1.0 - Sim::red.Uno()));
		if (red.pausa_cada > 0)
		{
			int64_t& p = pausa[de];
			if (p == 0 || SimReloj::t > p + static_cast<int64_t>(red.pausa_ms * 1e6))
				p = SimReloj::t + static_cast<int64_t>(red.pausa_cada * (0.5 + Sim::red.Uno()) * 1e9);
			if (SimReloj::t >= p)
				ms += red.pausa_ms - static_cast<double>(SimReloj::t - p) / 1e6;
		}
		if (red.lenta_cada > 0 && Toca(lenta[de], red.lenta_cada, red.lenta_dura * 1000))
			ms += red.lenta_ms;
		return ms;
	};
	std::string codigo;
	int salieron = 0;
	Sim::Nueva([&] { Con0::SimJuega(caso, cuadros, r[0], codigo, salieron); });
	Sim::Nueva([&] { Con1::SimJuega(caso, cuadros, r[1], codigo, salieron); });
	if (caso.consolas > 2)
		Sim::Nueva([&] { Con2::SimJuega(caso, cuadros, r[2], codigo, salieron); });
	if (caso.consolas > 3)
		Sim::Nueva([&] { Con3::SimJuega(caso, cuadros, r[3], codigo, salieron); });
	Sim::Corre();
}

int main(int argc, char** argv)
{
	const double minutos = argc > 1 ? std::atof(argv[1]) : 10;
	const char* solo = argc > 2 ? argv[2] : "";
	s_habla = argc > 3;
	const uint32_t cuadros = static_cast<uint32_t>(minutos * 60 * 59.94);
	const std::vector<Caso> casos = {
		{"misma casa, cable", {{0, {0.4, 0.6, 0}}}},
		{"misma casa, Wi-Fi", {{0, {1.5, 5, 0.003}}}},
		{"misma casa, Wi-Fi malo", {{0, {2, 12, 0.01, 6, 45}}}},
		{"20 ms", {{0, {10, 4, 0.002}}}},
		{"40 ms", {{0, {20, 6, 0.005}}}},
		{"40 ms y Wi-Fi", {{0, {21, 12, 0.008, 20, 40}}}},
		{"60 ms", {{0, {30, 6, 0.005}}}},
		{"80 ms, 1 %", {{0, {40, 8, 0.01}}}},
		{"100 ms, 1 %", {{0, {50, 12, 0.01}}}},
		{"140 ms, 2 %", {{0, {70, 15, 0.02}}}},
		{"180 ms, 8 %", {{0, {90, 30, 0.08}}}},
		{"empeora y vuelve", {{0, {15, 4, 0.002}}, {0.33, {45, 14, 0.01}}, {0.66, {15, 4, 0.002}}}},
		{"va y viene cada poco", {{0, {15, 4, 0.002}}, {0.2, {35, 10, 0.01}}, {0.3, {15, 4, 0.002}}, {0.5, {35, 10, 0.01}}, {0.6, {15, 4, 0.002}}, {0.8, {35, 10, 0.01}},
								 {0.9, {15, 4, 0.002}}}},
		{"pico de 60 ms cada 10 s", {{0, {20, 5, 0.003, 10, 60}}}},
		{"cuatro, 60 ms, 1 %", {{0, {30, 8, 0.01}}}, 4},
		{"tres, 30 ms", {{0, {15, 5, 0.005}}}, 3},
		{"relojes distintos, 40 ms", {{0, {20, 6, 0.005}}}, 2, 0, 300},
		{"juego pesado, 40 ms", {{0, {20, 6, 0.005}}}, 2, 0.03},
		{"cargas largas, 40 ms", {{0, {20, 6, 0.005}}}, 2, 0, 0, 1500, 400},
		// 641 in the app: houses. Nothing of these was measured: what is written of each kind of connection, on the bad side.
		{"casa: fibra y cable, 30 ms", {{0, {15, 2, 0.0005}}}},
		{"casa: fibra y Wi-Fi 5 GHz, 30 ms", {{0, {16, 6, 0.002, 30, 25}}}},
		{"casa: Wi-Fi 2,4 lleno, 60 ms", {{0, {30, 16, 0.01, 8, 50, 20, 25}}}},
		{"casa: 4G, 60 ms", {{0, {30, 25, 0.005, 15, 60}}}},
		{"casa: 4G malo, 100 ms, 3 %", {{0, {50, 30, 0.03, 10, 80, 30, 60}}}},
		{"casa: otra ciudad, 100 ms", {{0, {50, 5, 0.002}}}},
		{"casa: otro pais, 150 ms, 1 %", {{0, {75, 8, 0.01}}}},
		{"casa: otro pais, 150 ms, 3 %", {{0, {75, 12, 0.03, 20, 40, 30, 30}}}},
		{"casa: alguien descarga", {{0, {20, 5, 0.003, 0, 0, 0, 0, 60, 12, 45}}}},
		{"PAL 50 Hz, 60 ms", {{0, {30, 6, 0.005}}}, 2, 0, 0, 0, 0, {1, 1, 1, 1}, 50.0},
		{"PAL 50 Hz, deriva, 40 ms", {{0, {20, 6, 0.005}}}, 2, 0, 200, 0, 0, {1, 1, 1, 1}, 50.0},
		{"a destiempo 8 ms, 40 ms", {{0, {20, 6, 0.005}}}, 2, 0, 50, 0, 0, {1, 1, 1, 1}, 59.94, 8.3},
		{"cada una con su TV, 2 ms, 40 ms", {{0, {20, 6, 0.005}}}, 2, 0, 0, 0, 0, {1, 1, 1, 1}, 59.94, 0, 2, 0},
		{"cada una con su TV, 8 ms, 40 ms", {{0, {20, 6, 0.005}}}, 2, 0, 20, 0, 0, {1, 1, 1, 1}, 59.94, 0, 8.3, 30},
		{"cada una con su TV, 12 ms, 60 ms", {{0, {30, 6, 0.005}}}, 2, 0, -30, 0, 0, {1, 1, 1, 1}, 59.94, 0, 12, -40},
		{"cada una con su TV, misma casa", {{0, {1.5, 5, 0.003}}}, 2, 0, 20, 0, 0, {1, 1, 1, 1}, 59.94, 0, 8.3, 30},
		{"tres con su TV, 60 ms", {{0, {30, 6, 0.005}}}, 3, 0, 20, 0, 0, {1, 1, 1, 1}, 59.94, 0, 6, 30},
		{"tres, 60 ms, sin verse entre ellos", {{0, {30, 6, 0.005}}}, 3, 0, 0, 0, 0, {1, 1, 1, 1}, 59.94, 0, 0, 0, 0},
		{"tres, 60 ms, se dejan de ver", {{0, {30, 6, 0.005}}}, 3, 0, 0, 0, 0, {1, 1, 1, 1}, 59.94, 0, 0, 0, 0.5},
		{"tres casas, 60 ms y Wi-Fi", {{0, {30, 10, 0.005, 20, 30}}}, 3},
		{"cuatro casas, 100 ms, 1 %", {{0, {50, 10, 0.01}}}, 4},
	};
	int malos = 0;
	if (Con0::kProtocolo != Con1::kProtocolo) // a room of one version and a console of another: nobody plays, and who came in knows why
	{
		std::vector<Resultado> r;
		Corre(casos[3], 600, 1, r);
		const bool bien = !r[0].cuadros && !r[1].cuadros && !r[1].entro && r[1].motivo == static_cast<int>(Con1::Motivo::OtraVersion);
		std::printf("%s  la sala con el protocolo %d y quien llega con el %d: motivo %d, %s\n", bien ? "BIEN" : "MAL ", Con0::kProtocolo, Con1::kProtocolo, r[1].motivo,
			r[1].entro ? "entro" : "no entro");
		return !bien;
	}
	double suma_retraso = 0, suma_esperas = 0, suma_ms = 0, suma_primeras = 0, suma_largos = 0, suma_kbps = 0;
	int n = 0;
	int parte = 0, partes = 1; // PARTE=1/3: the second of each three
	if (const char* const p = std::getenv("PARTE"))
		std::sscanf(p, "%d/%d", &parte, &partes);
	for (size_t c = 0; c < casos.size(); c++)
	{
		if (static_cast<int>(c) % partes != parte)
			continue;
		if (!std::strstr(casos[c].nombre, solo))
			continue;
		std::vector<Resultado> r;
		Corre(casos[c], cuadros, c + 1 + static_cast<size_t>(std::getenv("SEMILLA") ? std::atoi(std::getenv("SEMILLA")) : 0) * 1000, r);
		bool bien = true;
		double retraso = 0, fps = 1e9, kbps = 0, peor = 0;
		uint32_t esperas = 0, ms = 0, largos = 0, primeras = 0, primeras_ms = 0;
		std::string finales;
		for (const Resultado& x : r)
		{
			bien &= x.cuadros == cuadros && x.sumas == r[0].sumas && x.suma == r[0].suma && !x.separadas;
			retraso += x.real_ms / static_cast<double>(r.size()), peor = std::max(peor, x.real_peor);
			esperas += x.esperas, ms += x.esperado_ms, largos += x.largos, primeras += x.primeras, primeras_ms += x.primeras_ms;
			fps = std::min(fps, x.fps), kbps = std::max(kbps, x.kbps);
			finales += (finales.empty() ? "" : "/") + std::to_string(static_cast<int>(std::lround(x.real_ms)));
		}
		malos += !bien;
		const double m = (cuadros - std::min(900u, cuadros / 4)) / 59.94 / 60 * static_cast<double>(r.size());
		std::printf("%s  %-33s retraso %5.1f ms (%s; peor %.0f)  esperas/min %5.1f (%6.1f ms)  > 25 ms/min %5.1f  %.2f FPS  %.0f kbit/s  al empezar %.0f (%.0f ms)\n", bien ? "IGUAL" : "MAL  ",
			casos[c].nombre, retraso, finales.c_str(), peor, esperas / m, ms / m, largos / m, fps, kbps, static_cast<double>(primeras) / static_cast<double>(r.size()),
			static_cast<double>(primeras_ms) / static_cast<double>(r.size()));
		if (SimVoz::salen)
		{
			std::printf("       %s voz: %llu datagramas, llegan %.1f de cada 100 a cada uno, en %.1f ms de media (el peor %.0f)\n", SimVoz::malos ? "MAL " : "", static_cast<unsigned long long>(SimVoz::salen),
				100.0 * static_cast<double>(SimVoz::llegan) / static_cast<double>(SimVoz::salen * (r.size() - 1)), SimVoz::ms / static_cast<double>(std::max<uint64_t>(1, SimVoz::llegan)), SimVoz::peor);
			malos += SimVoz::malos != 0;
		}
		if (solo[0])
			for (const Resultado& x : r)
				std::printf("        cada 5 s: %s\n", x.curva.c_str());
		std::fflush(stdout);
		suma_retraso += retraso, suma_esperas += esperas / m, suma_ms += ms / m, suma_primeras += primeras_ms / static_cast<double>(r.size()), n++;
		suma_largos += largos / m, suma_kbps += kbps;
	}
	std::printf("suma %d %.6f %.6f %.6f %.6f %.6f %.6f\n", n, suma_retraso, suma_esperas, suma_ms, suma_largos, suma_kbps, suma_primeras);
	std::printf("media de %d redes, %u cuadros cada una: retraso %.1f ms, esperas/min %.1f (%.1f ms), > 25 ms/min %.2f, %.0f kbit/s, al empezar %.0f ms\n", n, cuadros, suma_retraso / n,
		suma_esperas / n, suma_ms / n, suma_largos / n, suma_kbps / n, suma_primeras / n);
	std::printf(malos ? "%d MAL\n" : "TODO IGUAL\n", malos);
	return malos != 0;
}
