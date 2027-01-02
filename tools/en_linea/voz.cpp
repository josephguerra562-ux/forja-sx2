// SPDX-License-Identifier: GPL-3.0+
// Forja SX2 (680 in the app): the voice of a room (ps4/vm/ForjaVoz.cpp, the same file) between two, three and four consoles over bad networks, with
// a clock of its own: what it takes from mouth to ear, what is missing, what it weighs, what it costs, and what comes from somebody who means harm.
//   bash tools/en_linea/voz.sh [voices in .wav, 16 kHz mono]     without them, a voice made here out of a buzz and three resonances
#include "ps4/vm/ForjaVoz.h"

#include <opus/opus.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <memory>
#include <pthread.h>
#include <string>
#include <unistd.h>
#include <vector>

using ForjaVoz::Nucleo;
using Onda = std::vector<int16_t>;

static int s_malos = 0;
static bool s_sin_guarda = false; // the echo's
static void Dice(bool bien, const char* que, const std::string& dato = {})
{
	std::printf("%s  %s%s%s\n", bien ? "BIEN" : "MAL ", que, dato.empty() ? "" : ": ", dato.c_str());
	s_malos += !bien;
}

struct Dado
{
	uint64_t x = 88172645463325252ull;
	double Uno()
	{
		x ^= x << 13, x ^= x >> 7, x ^= x << 17;
		return static_cast<double>(x >> 11) / 9007199254740992.0;
	}
};

static Onda LeeWav(const char* de)
{
	Onda o;
	if (std::FILE* const f = std::fopen(de, "rb"))
	{
		uint8_t c[12], t[8];
		if (std::fread(c, 1, 12, f) == 12)
			while (std::fread(t, 1, 8, f) == 8)
			{
				uint32_t n;
				std::memcpy(&n, t + 4, 4);
				if (std::memcmp(t, "data", 4) == 0)
				{
					o.resize(n / 2);
					o.resize(std::fread(o.data(), 2, o.size(), f));
					break;
				}
				std::fseek(f, static_cast<long>(n + (n & 1)), SEEK_CUR);
			}
		std::fclose(f);
	}
	return o;
}

// Syllables: a buzz at the pitch of somebody who talks, through three resonances that move, and a hiss now and then.
static Onda VozHecha(int quien, double segundos)
{
	Dado dado;
	dado.x ^= static_cast<uint64_t>(quien + 1) * 0x9E3779B97F4A7C15ull;
	Onda o(static_cast<size_t>(segundos * ForjaVoz::kMicro));
	double y[3][2] = {}, fase = 0;
	size_t i = 0;
	while (i < o.size())
	{
		const double f[3] = {300 + 500 * dado.Uno(), 900 + 1300 * dado.Uno(), 2300 + 700 * dado.Uno()}, tono = (quien % 2 ? 200 : 115) * (0.85 + 0.3 * dado.Uno());
		const bool soplo = dado.Uno() < 0.25;
		const size_t dura = static_cast<size_t>((0.09 + 0.16 * dado.Uno()) * ForjaVoz::kMicro);
		const size_t calla = static_cast<size_t>((dado.Uno() < 0.12 ? 0.5 + 0.6 * dado.Uno() : 0.03 * dado.Uno()) * ForjaVoz::kMicro);
		for (size_t k = 0; k < dura + calla && i < o.size(); k++, i++)
		{
			const double va = static_cast<double>(k) / static_cast<double>(dura), sube = k < dura ? std::sin(3.14159265 * std::pow(va, 0.6)) : 0;
			fase += tono * (1 + 0.08 * std::sin(6.28 * 3 * va)) / ForjaVoz::kMicro;
			double x = soplo ? (dado.Uno() - 0.5) * 0.35 : 0;
			if (fase >= 1)
				fase -= 1, x += soplo ? 0 : 1;
			double suma = 0;
			for (int r = 0; r < 3; r++)
			{
				const double g = std::exp(-3.14159265 * (60 + 50 * r) / ForjaVoz::kMicro), c = 2 * g * std::cos(6.2831853 * f[r] / ForjaVoz::kMicro);
				const double s = x + c * y[r][0] - g * g * y[r][1];
				y[r][1] = y[r][0], y[r][0] = s;
				suma += s * (r == 0 ? 1.0 : r == 1 ? 0.6 : 0.3);
			}
			o[i] = static_cast<int16_t>(std::clamp(suma * sube * 2600 + (dado.Uno() - 0.5) * 20, -32000.0, 32000.0));
		}
	}
	return o;
}

struct Red
{
	const char* nombre;
	double base = 0, vaiven = 0, perdidos = 0, pausa_cada = 0, pausa_ms = 0; // ms one way; of 1; s, ms
};
struct Escena
{
	int consolas = 2;
	Red red{};
	double segundos = 40;
	bool todos = false; // all of them talk at once
	double eco = 0, eco_ms = 0; // of each console's loudspeaker, into its own microphone; 0: headphones
	double ruido = 0; // of 1, in every microphone
	double cola_kbps = 0; // a link that takes no more than this
};
struct Persona
{
	std::unique_ptr<Nucleo> n = std::make_unique<Nucleo>();
	Onda dice; // since the start, at 16 kHz
	std::vector<float> oye; // since the start, at 48 kHz
	double bytes = 0;
	int64_t cola = 0; // when its link is free again
};
struct Vuela
{
	int64_t cuando;
	int a, de;
	std::vector<uint8_t> d;
};

static void Corre(const Escena& e, const std::vector<Onda>& voces, std::vector<Persona>& p, uint64_t semilla)
{
	Dado dado;
	dado.x ^= semilla * 0x9E3779B97F4A7C15ull;
	const int64_t empieza = 5000000000ll, acaba = empieza + static_cast<int64_t>(e.segundos * 1e6);
	p.clear();
	p.resize(static_cast<size_t>(e.consolas));
	std::vector<int64_t> micro, red, suena, desfase, pausa(static_cast<size_t>(e.consolas), 0);
	for (int i = 0; i < e.consolas; i++)
	{
		p[i].dice.assign(static_cast<size_t>(e.segundos * ForjaVoz::kMicro), 0);
		p[i].oye.assign(static_cast<size_t>((e.segundos + 1) * ForjaVoz::kAltavoz), 0);
		p[i].n->recuerda = true;
		p[i].n->audifonos = e.eco == 0 || s_sin_guarda;
		// By turns, each one when the one before is about to finish; or all of them together.
		const Onda& v = voces[static_cast<size_t>(i) % voces.size()];
		size_t en = e.todos ? 0 : static_cast<size_t>(i) * 4 * ForjaVoz::kMicro;
		size_t de = 0;
		while (en < p[i].dice.size())
		{
			const size_t cuanto = e.todos ? v.size() : std::min<size_t>(v.size(), 4 * ForjaVoz::kMicro);
			for (size_t k = 0; k < cuanto && en + k < p[i].dice.size(); k++)
				p[i].dice[en + k] = v[(de + k) % v.size()];
			de += cuanto;
			en += e.todos ? cuanto : static_cast<size_t>(4 * e.consolas) * ForjaVoz::kMicro;
		}
		micro.push_back(empieza + static_cast<int64_t>(dado.Uno() * 16000));
		red.push_back(empieza + static_cast<int64_t>(dado.Uno() * 5000));
		suena.push_back(empieza + static_cast<int64_t>(dado.Uno() * 10667));
		desfase.push_back(static_cast<int64_t>(dado.Uno() * 1e9)); // their clocks have nothing to do with each other
	}
	std::vector<Vuela> aire;
	const auto Manda = [&](int de, int a, int quien, const uint8_t* d, size_t n, int64_t ahora) {
		p[de].bytes += static_cast<double>(n) + 12 + 8 + 28;
		if (dado.Uno() < e.red.perdidos)
			return;
		double tarda = e.red.base + e.red.vaiven * std::min(4.0, -0.35 * std::log(1.0 - dado.Uno()));
		if (e.red.pausa_cada > 0)
		{
			if (pausa[de] == 0 || ahora > pausa[de] + static_cast<int64_t>(e.red.pausa_ms * 1e3))
				pausa[de] = ahora + static_cast<int64_t>(e.red.pausa_cada * (0.5 + dado.Uno()) * 1e6);
			if (ahora >= pausa[de])
				tarda += e.red.pausa_ms - static_cast<double>(ahora - pausa[de]) / 1e3;
		}
		if (e.cola_kbps > 0)
		{
			p[de].cola = std::max(p[de].cola, ahora) + static_cast<int64_t>((static_cast<double>(n) + 48) * 8000 / e.cola_kbps);
			tarda += static_cast<double>(p[de].cola - ahora) / 1e3;
			if (tarda > 1500)
				return;
		}
		Vuela v{ahora + static_cast<int64_t>(tarda * 1000), a, quien, {d, d + n}};
		v.d[0] = static_cast<uint8_t>(quien);
		aire.push_back(std::move(v));
	};
	const auto Eco = [&](int i, int64_t en) -> double { // what this console's loudspeaker leaves in its microphone at that sample
		const int64_t k = en * 3 - static_cast<int64_t>(e.eco_ms * 48);
		return e.eco > 0 && k >= 0 && k < static_cast<int64_t>(p[i].oye.size()) ? e.eco * p[i].oye[static_cast<size_t>(k)] * 32768 : 0;
	};
	for (;;)
	{
		int64_t t = INT64_MAX;
		int quien = 0, que = 0;
		for (int i = 0; i < e.consolas; i++)
		{
			if (micro[i] < t)
				t = micro[i], quien = i, que = 0;
			if (red[i] < t)
				t = red[i], quien = i, que = 1;
			if (suena[i] < t)
				t = suena[i], quien = i, que = 2;
		}
		if (t >= acaba)
			break;
		Nucleo& n = *p[quien].n;
		if (que == 0) // 16 ms that have just ended, a little late now and then
		{
			int16_t m[256];
			const int64_t hasta = (t - empieza) * ForjaVoz::kMicro / 1000000;
			for (int k = 0; k < 256; k++)
			{
				const int64_t en = hasta - 256 + k;
				const double x = (en >= 0 && en < static_cast<int64_t>(p[quien].dice.size()) ? p[quien].dice[static_cast<size_t>(en)] : 0) + Eco(quien, en) +
				                 (dado.Uno() - 0.5) * 2 * e.ruido * 32768;
				m[k] = static_cast<int16_t>(std::clamp(x, -32768.0, 32767.0));
			}
			if (n.micro)
				n.Micro(m, 256, t + desfase[quien]);
			micro[quien] = t + 16000;
		}
		else if (que == 1)
		{
			for (size_t k = 0; k < aire.size();)
				if (aire[k].a == quien && aire[k].cuando <= t)
				{
					n.Llega(aire[k].de, aire[k].d.data(), aire[k].d.size(), t + desfase[quien]);
					if (quien == 0) // the host, to the rest
						for (int a = 1; a < e.consolas; a++)
							if (a != aire[k].de)
							{
								const std::vector<uint8_t> d = aire[k].d;
								Manda(0, a, aire[k].de, d.data(), d.size(), t);
							}
					aire.erase(aire.begin() + static_cast<ptrdiff_t>(k));
				}
				else
					k++;
			uint8_t d[ForjaVoz::kMaximo];
			ForjaVoz::Sala s;
			s.cual = 77;
			s.dentro = true;
			s.yo = quien;
			s.estan = static_cast<uint8_t>(((1 << e.consolas) - 1) & ~(1 << quien));
			while (const size_t c = n.Sale(s, d, sizeof(d), t + desfase[quien]))
				for (int a = quien == 0 ? 1 : 0; a < (quien == 0 ? e.consolas : 1); a++)
					Manda(quien, a, quien, d, c, t);
			red[quien] = t + 5000;
			for (const Vuela& v : aire) // poll() wakes up before
				if (v.a == quien)
					red[quien] = std::min(red[quien], std::max(v.cuando, t + 100));
		}
		else
		{
			int16_t m[512];
			n.Mezcla(m, 512, t + desfase[quien]);
			const size_t en = static_cast<size_t>((t - empieza + 21333) * 48 / 1000); // two blocks wait in the PS4's port
			for (size_t k = 0; k < 512 && en + k < p[quien].oye.size(); k++)
				p[quien].oye[en + k] = static_cast<float>(m[k]) / 32768.0f;
			suena[quien] = t + 10667;
		}
	}
}

// How much later than from's mouth each half a second is heard by p, and how much alike it is.
struct Oido
{
	double mediana = 0, peor = 0, parecido = 0;
	int trozos = 0, sin = 0;
};
static Oido Mide(const Persona& p, const Onda& dice)
{
	constexpr int hz = 4000, trozo = hz / 2, mas = hz * 7 / 10; // both at 4 kHz: enough to find one in the other
	std::vector<float> o(p.oye.size() / 12), a(dice.size() / 4);
	for (size_t i = 0; i < o.size(); i++)
		for (size_t k = 0; k < 12; k++)
			o[i] += p.oye[i * 12 + k] / 12;
	for (size_t i = 0; i < a.size(); i++)
		for (size_t k = 0; k < 4; k++)
			a[i] += static_cast<float>(dice[i * 4 + k]) / 4;
	std::vector<double> tarda;
	Oido r;
	for (size_t i = 0; i + trozo + mas < std::min(a.size(), o.size()); i += trozo)
	{
		double ea = 0, eb = 0;
		for (int k = 0; k < trozo; k++)
			ea += static_cast<double>(a[i + k]) * a[i + k], eb += static_cast<double>(o[i + k]) * o[i + k];
		if (std::sqrt(ea / trozo) < 700)
			continue;
		r.trozos++;
		double mejor = 0;
		int en = 0;
		for (int d = 0; d < mas; d++)
		{
			if (eb > 1e-6)
			{
				float c = 0;
				for (int k = 0; k < trozo; k++)
					c += a[i + k] * o[i + d + k];
				if (const double x = c / std::sqrt(ea * eb); x > mejor)
					mejor = x, en = d;
			}
			eb += static_cast<double>(o[i + d + trozo]) * o[i + d + trozo] - static_cast<double>(o[i + d]) * o[i + d];
		}
		r.parecido += mejor;
		if (mejor < 0.3)
			r.sin++;
		else
			tarda.push_back(en * 1000.0 / hz);
	}
	r.parecido /= std::max(1, r.trozos);
	std::sort(tarda.begin(), tarda.end());
	if (!tarda.empty())
		r.mediana = tarda[tarda.size() / 2], r.peor = tarda[tarda.size() * 95 / 100];
	return r;
}

__attribute__((format(printf, 1, 2))) static std::string F(const char* f, ...)
{
	char t[400];
	va_list a;
	va_start(a, f);
	std::vsnprintf(t, sizeof(t), f, a);
	va_end(a);
	return t;
}

static void Redes(const std::vector<Onda>& voces)
{
	const Red redes[] = {
		{"misma casa", 1, 1, 0},
		{"30 ms, 0 %", 15, 3, 0},
		{"60 ms, 1 %", 30, 8, 0.01},
		{"100 ms, 2 %", 50, 14, 0.02},
		{"150 ms, 5 %", 75, 25, 0.05},
		{"60 ms, picos de 60", 30, 8, 0.01, 8, 60},
		{"Wi-Fi malo, 3 %", 20, 30, 0.03, 5, 90},
	};
	std::printf("\nde boca a oido (ms, con 16 del microfono y 21 del puerto del altavoz) y lo que falta; ida y vuelta entre un invitado y el anfitrion\n");
	for (const int consolas : {2, 3, 4})
		for (const Red& red : redes)
		{
			Escena e;
			e.consolas = consolas;
			e.red = red;
			e.segundos = 60;
			std::vector<Persona> p;
			Corre(e, voces, p, static_cast<uint64_t>(consolas));
			Oido directo, lejos;
			int nd = 0, nl = 0, sin = 0, trozos = 0;
			ForjaVoz::Nucleo::Medida m;
			double kbps = 0, anfitrion = p[0].bytes * 8 / 1000 / e.segundos;
			for (int a = 0; a < consolas; a++)
			{
				kbps = std::max(kbps, a ? p[a].bytes * 8 / 1000 / e.segundos : 0);
				for (int b = 0; b < consolas; b++)
				{
					if (a == b)
						continue;
					const Oido o = Mide(p[b], p[a].dice);
					Oido& s = a && b ? lejos : directo;
					s.mediana += o.mediana, s.peor = std::max(s.peor, o.peor), s.parecido += o.parecido;
					(a && b ? nl : nd)++;
					sin += o.sin, trozos += o.trozos;
					const auto x = p[b].n->Mide(a);
					m.tramos += x.tramos, m.arreglados += x.arreglados, m.inventados += x.inventados, m.tarde += x.tarde, m.saltados += x.saltados, m.comienzos += x.comienzos;
				}
			}
			const double todos = m.tramos + m.arreglados + m.inventados;
			std::printf("%d  %-20s con el anfitrion %3.0f (95 %%: %3.0f)%s  parecido %.2f  tramos %5.0f: copia %4.1f %%, inventados %4.1f %%, tarde %.1f %%  sin oirse %d de %d  invitado %.0f kbit/s, anfitrion %.0f\n",
				consolas, red.nombre, directo.mediana / nd, directo.peor, nl ? F("  entre invitados %3.0f (%3.0f)", lejos.mediana / nl, lejos.peor).c_str() : "",
				(directo.parecido + lejos.parecido) / (nd + nl), todos, 100 * m.arreglados / todos, 100 * m.inventados / todos, 100 * m.tarde / todos, sin, trozos, kbps, anfitrion);
			if (trozos < 10 || sin > trozos / 50 || 100 * m.inventados / todos > 6)
				Dice(false, "esa red deja muchos huecos");
		}
	Escena e;
	e.consolas = 4;
	e.todos = true;
	e.red = redes[2];
	std::vector<Persona> p;
	Corre(e, voces, p, 9);
	float pico = 0;
	for (const Persona& x : p)
		for (const float s : x.oye)
			pico = std::max(pico, std::abs(s));
	Dice(pico < 0.86f, "los cuatro hablando a la vez", F("el anfitrion manda %.0f kbit/s y cada invitado %.0f; pico del sonido %.2f", p[0].bytes * 8 / 1000 / e.segundos, p[1].bytes * 8 / 1000 / e.segundos, pico));
}

static void SilencioRuido(const std::vector<Onda>& voces)
{
	for (const double ruido : {0.0, 0.002, 0.01, 0.03})
	{
		Escena e;
		e.ruido = ruido;
		e.segundos = 60;
		e.red = {"", 15, 3, 0};
		std::vector<Persona> p;
		const std::vector<Onda> nada = {Onda(16000, 0)};
		Corre(e, nada, p, 3);
		const uint32_t mudo = p[0].n->enviados;
		Corre(e, voces, p, 3);
		const Oido o = Mide(p[1], p[0].dice);
		Dice(mudo < 25 && o.sin <= o.trozos / 10, "nadie habla, y con ruido de fondo", F("ruido %.3f: %u tramos de 3000 en un minuto callados; hablando, %d de %d trozos sin oirse", ruido, mudo, o.sin, o.trozos));
	}
}

static void Eco(const std::vector<Onda>& voces)
{
	// The guest has the voices on the TV: what the host says goes back into the guest's microphone.
	for (const double eco : {0.1, 0.3, 0.8})
		for (const double tarda : {40.0, 140.0})
		{
			Escena e;
			e.red = {"", 20, 4, 0};
			e.segundos = 60;
			e.eco = eco;
			e.eco_ms = tarda;
			e.ruido = 0.001;
			std::vector<Persona> p;
			Corre(e, voces, p, 5);
			const auto Fuga = [&](const std::vector<Persona>& q) { // what the host hears while only the host talks, over what the guest hears
				double a = 0, b = 0;
				int n = 0;
				const auto& dice0 = q[0].dice;
				const auto& dice1 = q[1].dice;
				for (size_t i = 16000 * 8; i + 16000 < dice0.size(); i += 1600)
				{
					double mio = 0, suyo = 0;
					for (size_t k = 0; k < 1600; k++)
						mio += std::abs(static_cast<double>(dice0[i + k]));
					for (size_t k = 0; k < 16000; k++)
						suyo = std::max(suyo, std::abs(static_cast<double>(dice1[i - 8000 + k])));
					if (mio / 1600 < 300 || suyo > 60)
						continue;
					n++;
					for (size_t k = 0; k < 4800; k++)
						a += std::pow(q[0].oye[(i + 3200) * 3 + k], 2), b += std::pow(q[1].oye[(i + 3200) * 3 + k], 2);
				}
				return n ? 10 * std::log10((a + 1e-9) / (b + 1e-9)) : 0;
			};
			const double con = Fuga(p);
			const Oido o = Mide(p[0], p[1].dice);
			std::vector<Persona> q; // the same with the guard off, as if they wore headphones
			s_sin_guarda = true;
			Corre(e, voces, q, 5);
			s_sin_guarda = false;
			Dice(con < -12 && o.sin <= o.trozos / 3, "por la tele",
				F("eco %.0f %% a los %.0f ms: el que habla se oye a %.0f dB (sin cuidarlo, %.0f); al de la tele se le pierden %d de %d trozos", eco * 100, tarda, con, Fuga(q), o.sin, o.trozos));
		}
}
void Hostil();
void Reglas(const std::vector<Onda>& voces);
void Cuesta(const std::vector<Onda>& voces);
void Atasco(const std::vector<Onda>& voces);
void Hilos(const std::vector<Onda>& voces);

int main(int argc, char** argv)
{
	std::setvbuf(stdout, nullptr, _IOLBF, 0);
	std::vector<Onda> voces;
	for (int i = 1; i < argc; i++)
		if (Onda o = LeeWav(argv[i]); o.size() > 16000)
			voces.push_back(std::move(o));
	if (voces.empty())
		for (int i = 0; i < 4; i++)
			voces.push_back(VozHecha(i, 20));
	std::printf("%s, %zu voces\n", opus_get_version_string(), voces.size());
	const char* const solo = std::getenv("SOLO"); // one of them
	const auto Toca = [&](const char* cual) { return !solo || std::strstr(solo, cual); };
	if (Toca("reglas"))
		Reglas(voces);
	if (Toca("hostil"))
		Hostil();
	if (Toca("hilos"))
		Hilos(voces);
	if (Toca("ruido"))
		SilencioRuido(voces);
	if (Toca("eco"))
		Eco(voces);
	if (Toca("atasco"))
		Atasco(voces);
	if (Toca("redes"))
		Redes(voces);
	if (Toca("cuesta"))
		Cuesta(voces);
	std::printf(s_malos ? "\n%d MAL\n" : "\nTODO BIEN\n", s_malos);
	return s_malos != 0;
}

// What the player chose, and when the microphone is on.
void Reglas(const std::vector<Onda>& voces)
{
	Nucleo n;
	Dice(n.Lista(), "Opus se abre");
	uint8_t d[ForjaVoz::kMaximo];
	int64_t us = 1000000000;
	ForjaVoz::Sala s;
	s.cual = 1;
	s.yo = 0;
	s.estan = 2;
	n.recuerda = true;
	n.Sale(s, d, sizeof(d), us);
	bool bien = !n.micro; // not in the room yet
	s.dentro = true;
	n.Sale(s, d, sizeof(d), us);
	bien &= n.micro;
	n.PonMicro(false);
	bien &= !n.recuerda;
	s.cual = 2;
	n.Sale(s, d, sizeof(d), us);
	bien &= !n.micro;
	Dice(bien, "en una sala con codigo, como lo dejo");
	n.PonMicro(true);
	s.cual = 3;
	s.abierta = true;
	n.Sale(s, d, sizeof(d), us);
	bien = !n.micro && n.recuerda;
	n.PonMicro(true); // on purpose
	bien &= n.micro;
	s.cual = 4;
	n.Sale(s, d, sizeof(d), us);
	bien &= !n.micro && n.recuerda;
	Dice(bien, "en cada sala abierta empieza apagado, y no cambia lo elegido con los amigos");
	s.cual = 5;
	s.abierta = false;
	n.Sale(s, d, sizeof(d), us);
	bien = n.micro;
	s.abierta = true;
	n.Sale(s, d, sizeof(d), us);
	Dice(bien && !n.micro && n.se_abrio, "si la sala se abre a todos, se apaga y avisa");

	// Switched off, nothing of what was said goes out
	n.PonMicro(true);
	for (int i = 0; i + 256 < static_cast<int>(voces[0].size()) && i < 48000; i += 256, us += 16000)
	{
		n.Micro(voces[0].data() + i, 256, us);
		if (i < 16000)
			while (n.Sale(s, d, sizeof(d), us))
				;
	}
	n.PonMicro(false);
	size_t voz = 0;
	for (int i = 0; i < 100; i++, us += 5000)
		while (n.Sale(s, d, sizeof(d), us))
			voz += (d[1] & 2) != 0;
	Dice(voz == 0, "al apagarlo no sale nada de lo que quedaba");
	n.callado[1] = true;
	s.estan = 0;
	n.Sale(s, d, sizeof(d), us);
	Dice(!n.callado[1], "a quien llega despues a ese lugar si se le oye");
}

// From somebody of the room who means harm.
void Hostil()
{
	Dado dado;
	Nucleo n;
	uint8_t d[1500];
	int64_t us = 1000000000;
	ForjaVoz::Sala s;
	s.cual = 1;
	s.dentro = true;
	s.yo = 0;
	s.estan = 14;
	n.Sale(s, d, sizeof(d), us);
	int16_t m[512];
	float pico = 0;
	const auto Oye = [&] {
		n.Mezcla(m, 512, us);
		for (const int16_t x : m)
			pico = std::max(pico, std::abs(static_cast<float>(x) / 32768.0f));
	};
	for (int i = 0; i < 400000; i++) // anything at all
	{
		const size_t largo = static_cast<size_t>(dado.Uno() * (dado.Uno() < 0.1 ? 1500 : 135));
		for (size_t k = 0; k < largo; k++)
			d[k] = static_cast<uint8_t>(dado.Uno() * 256);
		if (dado.Uno() < 0.8 && largo > 6)
		{
			d[1] |= 2;
			d[5] = static_cast<uint8_t>((9 + static_cast<int>(dado.Uno() * 3)) << 3); // SILK of 20 ms, wideband
			if (dado.Uno() < 0.3)
				d[5] = static_cast<uint8_t>((19 + 4 * static_cast<int>(dado.Uno() * 4)) << 3); // CELT of 20 ms
		}
		n.Llega(static_cast<int>(dado.Uno() * 6) - 1, d, largo, us);
		us += static_cast<int64_t>(dado.Uno() * 9000);
		if (i % 2)
			Oye();
	}
	Dice(pico < 0.86f, "400 000 datagramas de cualquier cosa", F("pico %.2f", pico));
	// The loudest thing that fits, out of nowhere, by somebody who was talking softly
	int mal = 0;
	OpusEncoder* const c = opus_encoder_create(16000, 1, OPUS_APPLICATION_AUDIO, &mal);
	s.cual = 2;
	n.Sale(s, d, sizeof(d), us);
	uint16_t numero = 100;
	double energia = 0;
	int cuantas = 0;
	pico = 0;
	for (int i = 0; i < 600; i++, us += 20000)
	{
		int16_t x[320];
		for (int k = 0; k < 320; k++)
			x[k] = static_cast<int16_t>((i < 200 ? 300 : 32767) * ((k / 8) % 2 ? 1 : -1));
		d[0] = 1, d[1] = 3;
		std::memcpy(d + 2, &numero, 2);
		numero++;
		d[4] = 0;
		const int largo = opus_encode(c, x, 320, d + 5, 119);
		n.Llega(1, d, static_cast<size_t>(largo + 5), us);
		for (int k = 0; k < 2; k++)
		{
			n.Mezcla(m, 480, us + k * 10000);
			for (int j = 0; j < 480; j++)
			{
				pico = std::max(pico, std::abs(static_cast<float>(m[j]) / 32768.0f));
				if (i > 202 && i < 210)
					energia += std::pow(static_cast<double>(m[j]) / 32768.0, 2), cuantas++;
			}
		}
	}
	opus_encoder_destroy(c);
	const double db = 10 * std::log10(energia / std::max(1, cuantas) + 1e-9);
	Dice(pico <= 0.56f && db < -10 && cuantas, "un pito a todo volumen de golpe", F("pico %.2f y %.0f dB en el primer instante", pico, db));
	// Numbers that jump, and a queue that nobody empties
	for (int i = 0; i < 200000; i++, us += 300)
	{
		numero = static_cast<uint16_t>(dado.Uno() * 65536);
		std::memcpy(d + 2, &numero, 2);
		n.Llega(1 + i % 3, d, 60, us);
		if (i % 5000 == 0)
			Oye();
	}
	Dice(true, "numeros que saltan y una cola que nadie vacia");
}

// The PS4's own threads, two consoles, with the clock on the wall: with OPCIONES=-fsanitize=thread it says if two of them step on each other. Half of
// the stack that they have there.
void Hilos(const std::vector<Onda>& voces)
{
	static const Onda* de;
	static Nucleo* n[2];
	static std::atomic<bool> basta{false};
	static std::atomic<uint32_t> sonaron{0};
	de = &voces[0];
	const auto Ahora = [] { return static_cast<int64_t>(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count()); };
	static int64_t (*const ahora)() = Ahora;
	std::vector<pthread_t> hilos;
	const auto Lanza = [&](void* (*f)(void*), size_t cual) {
		pthread_attr_t a;
		pthread_attr_init(&a);
		pthread_attr_setstacksize(&a, 128 * 1024);
		hilos.emplace_back();
		if (pthread_create(&hilos.back(), &a, f, reinterpret_cast<void*>(cual)) != 0)
			Dice(false, "un hilo"), hilos.pop_back();
		pthread_attr_destroy(&a);
	};
	for (auto& x : n)
		x = new Nucleo, x->recuerda = true;
	for (size_t i = 0; i < 2; i++)
	{
		Lanza([](void* c) -> void* {
			Nucleo& m = *n[reinterpret_cast<size_t>(c)];
			for (size_t k = 0; !basta; k = (k + 256) % (de->size() - 256))
			{
				if (m.micro && m.Dentro())
					m.Micro(de->data() + k, 256, ahora());
				else
					m.MicroCerrado();
				usleep(4000);
			}
			return nullptr;
		}, i);
		Lanza([](void* c) -> void* {
			int16_t m[512];
			while (!basta)
			{
				sonaron += n[reinterpret_cast<size_t>(c)]->Mezcla(m, 512, ahora());
				usleep(3000);
			}
			return nullptr;
		}, i);
	}
	Lanza([](void*) -> void* { // both networks
		uint8_t d[ForjaVoz::kMaximo];
		for (int v = 0; !basta; v++)
		{
			for (int i = 0; i < 2; i++)
			{
				ForjaVoz::Sala s;
				s.cual = 1 + static_cast<uint32_t>(v / 700), s.dentro = v % 700 > 5, s.yo = i, s.estan = static_cast<uint8_t>(i ? 1 : 2);
				while (const size_t c = n[i]->Sale(s, d, sizeof(d), ahora()))
					n[!i]->Llega(i, d, c, ahora());
				if (v % 700 == 0)
					n[i]->Acaba();
			}
			usleep(1000);
		}
		return nullptr;
	}, 0);
	bool algo = false;
	for (int v = 0; v < 400; v++) // the menus
	{
		Nucleo& m = *n[v % 2];
		if (v % 50 == 40)
			m.PonMicro(!m.micro);
		if (v % 30 == 20)
			m.callado[static_cast<size_t>(!(v % 2))] = v % 60 == 20;
		m.volumen = 50 + v % 100;
		algo |= m.Habla(0, ahora()) | m.SuMicro(1, ahora()) | m.Frenada(ahora());
		usleep(10000);
	}
	basta = true;
	for (const pthread_t h : hilos)
		pthread_join(h, nullptr);
	Dice(sonaron > 50 && algo, "con hilos de verdad y 128 KB de pila", F("%u bloques con voz", sonaron.load()));
	for (Nucleo* x : n)
		delete x;
}

void Atasco(const std::vector<Onda>& voces)
{
	Escena e;
	e.red = {"", 20, 3, 0};
	e.todos = true;
	e.cola_kbps = 30; // less than what one voice needs
	e.segundos = 60;
	std::vector<Persona> p;
	Corre(e, voces, p, 4);
	const double manda = p[0].bytes * 8 / 1000 / e.segundos;
	e.cola_kbps = 0;
	std::vector<Persona> q;
	Corre(e, voces, q, 4);
	Dice(manda < 24 && p[0].n->enviados > 100, "una linea sin sitio para la voz: se calla sola a ratos",
		F("%.0f kbit/s de %.0f que mandaria; %u tramos de %u", manda, q[0].bytes * 8 / 1000 / e.segundos, p[0].n->enviados, q[0].n->enviados));
}

void Cuesta(const std::vector<Onda>& voces)
{
	using Reloj = std::chrono::steady_clock;
	const auto Us = [](Reloj::duration d) { return std::chrono::duration<double, std::micro>(d).count(); };
	const Onda& v = voces[0];
	std::printf("\nlo que cuesta en esta PC cada 20 ms de voz (us)\n");
	std::vector<std::vector<uint8_t>> paquetes;
	for (const int complejidad : {0, 2, 5, 8, 10})
	{
		int mal;
		OpusEncoder* const c = opus_encoder_create(16000, 1, OPUS_APPLICATION_VOIP, &mal);
		opus_encoder_ctl(c, OPUS_SET_BITRATE(24000));
		opus_encoder_ctl(c, OPUS_SET_COMPLEXITY(complejidad));
		opus_encoder_ctl(c, OPUS_SET_INBAND_FEC(1));
		opus_encoder_ctl(c, OPUS_SET_PACKET_LOSS_PERC(5));
		opus_encoder_ctl(c, OPUS_SET_SIGNAL(OPUS_SIGNAL_VOICE));
		opus_encoder_ctl(c, OPUS_SET_MAX_BANDWIDTH(OPUS_BANDWIDTH_WIDEBAND));
		paquetes.clear();
		size_t bytes = 0, mayor = 0;
		std::vector<double> t;
		for (size_t i = 0; i + 320 < v.size(); i += 320)
		{
			uint8_t d[ForjaVoz::kMaxOpus];
			const auto a = Reloj::now();
			const int n = opus_encode(c, v.data() + i, 320, d, sizeof(d));
			t.push_back(Us(Reloj::now() - a));
			paquetes.emplace_back(d, d + std::max(n, 0));
			bytes += static_cast<size_t>(n), mayor = std::max(mayor, static_cast<size_t>(n));
		}
		std::sort(t.begin(), t.end());
		double suma = 0;
		for (const double x : t)
			suma += x;
		std::printf("  codificar, complejidad %2d: %5.0f de media, %5.0f el 99 %%; %zu bytes de media, %zu el mayor\n", complejidad, suma / static_cast<double>(t.size()), t[t.size() * 99 / 100],
			bytes / paquetes.size(), mayor);
		opus_encoder_destroy(c);
	}
	int mal;
	OpusDecoder* const a = opus_decoder_create(48000, 1, &mal);
	double suma = 0;
	for (const auto& p : paquetes)
	{
		int16_t s[960];
		const auto t = Reloj::now();
		if (opus_decode(a, p.data(), static_cast<int>(p.size()), s, 960, 0) != 960)
			Dice(false, "Opus no abre lo suyo");
		suma += Us(Reloj::now() - t);
	}
	opus_decoder_destroy(a);
	std::printf("  abrir una voz: %.0f\n", suma / static_cast<double>(paquetes.size()));
	// All of it, as in a match: this one talks and three are heard
	std::vector<std::unique_ptr<Nucleo>> n;
	for (int i = 0; i < 4; i++)
	{
		n.push_back(std::make_unique<Nucleo>());
		n.back()->recuerda = true;
	}
	double mic = 0, alt = 0;
	int tramos = 0;
	int64_t us = 1000000000;
	for (size_t i = 0; i + 256 < v.size(); i += 256, us += 16000)
	{
		for (int k = 0; k < 4; k++)
		{
			ForjaVoz::Sala s;
			s.cual = 1, s.dentro = true, s.yo = k, s.estan = static_cast<uint8_t>(15 & ~(1 << k));
			uint8_t d[ForjaVoz::kMaximo];
			while (const size_t c = n[k]->Sale(s, d, sizeof(d), us))
				for (int o = 0; o < 4; o++)
					if (o != k)
						n[o]->Llega(k, d, c, us);
			const auto t = Reloj::now();
			n[k]->Micro(v.data() + i, 256, us);
			if (k == 0)
				mic += Us(Reloj::now() - t);
		}
		int16_t m[768];
		const auto t = Reloj::now();
		n[0]->Mezcla(m, 768, us);
		alt += Us(Reloj::now() - t);
		tramos++;
	}
	const double ms = tramos * 16.0;
	std::printf("  todo junto, hablando y oyendo a tres: %.2f %% de un nucleo de esta PC (microfono %.2f, altavoz %.2f)\n", (mic + alt) / ms / 10, mic / ms / 10, alt / ms / 10);
}
