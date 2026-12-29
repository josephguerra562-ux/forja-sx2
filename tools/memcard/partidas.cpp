// SPDX-FileCopyrightText: 2026 Forja SX2
// SPDX-License-Identifier: GPL-3.0+

// 565 in the app: tests ForjaPartidas.h on the PC. It writes saves in every format it reads, puts them in cards and reads them back; then
// thousands of broken files. With a card of the player's (never in the repository), the same with its saves.
//   g++ -O1 -g -fsanitize=address,undefined -std=c++20 -I pcsx2/SIO/Memcard tools/memcard/partidas.cpp -lz -o partidas
//   ./partidas 1    each part on its own, to run them at once: 1 formats, 2 a card filled up, 3 odd ones, 4 broken files, 5 broken cards
//   ./partidas 6 Mcd001.ps2 [folder where to leave a card and its .psu for another reader]
#include "ForjaPartidas.h"

#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <map>
#include <memory>
#include <random>
#include <zlib.h>

using namespace ForjaPartidas;

static std::mt19937 rng(565);
static uint32_t Azar(uint32_t n)
{
	return n ? rng() % n : 0;
}

static bool Inflar(const uint8_t* datos, size_t n, Bytes& salida)
{
	uLongf largo = static_cast<uLongf>(salida.size());
	return uncompress(salida.data(), &largo, datos, static_cast<uLong>(n)) == Z_OK && largo == salida.size();
}

static void Mas32(Bytes& b, uint32_t v)
{
	for (int i = 0; i < 4; i++)
		b.push_back(static_cast<uint8_t>(v >> i * 8));
}
static void Mas(Bytes& b, const void* a, size_t n)
{
	b.insert(b.end(), static_cast<const uint8_t*>(a), static_cast<const uint8_t*>(a) + n);
}
static void MasNombre(Bytes& b, const std::string& s, size_t n)
{
	Bytes x(n, 0);
	std::memcpy(x.data(), s.data(), std::min(n, s.size()));
	Mas(b, x.data(), n);
}

// Okumura's LZARI, the coder's side: greedy matches by hash.
struct Codigo
{
	static constexpr int N = 4096, F = 60, Umbral = 2, Letras = 256 - Umbral + F;
	static constexpr uint32_t Q1 = 32768, Q2 = 65536, Q3 = 98304, Q4 = 131072;
	Bytes sale;
	uint32_t bajo = 0, alto = Q4, buf = 0, mask = 128;
	int corridos = 0;
	int aSimbolo[Letras], aLetra[Letras + 1];
	uint32_t cuenta[Letras + 1] = {}, suma[Letras + 1] = {}, pos[N + 1] = {};
	void Pon1(int b)
	{
		if (b)
			buf |= mask;
		if (!(mask >>= 1))
		{
			sale.push_back(static_cast<uint8_t>(buf));
			buf = 0;
			mask = 128;
		}
	}
	void Pon(int b)
	{
		Pon1(b);
		for (; corridos > 0; corridos--)
			Pon1(!b);
	}
	void Rango(uint32_t h, uint32_t l, uint32_t t)
	{
		const uint32_t r = alto - bajo;
		alto = bajo + r * h / t;
		bajo += r * l / t;
		for (;;)
		{
			if (alto <= Q2)
				Pon(0);
			else if (bajo >= Q2)
			{
				Pon(1);
				bajo -= Q2;
				alto -= Q2;
			}
			else if (bajo >= Q1 && alto <= Q3)
			{
				corridos++;
				bajo -= Q1;
				alto -= Q1;
			}
			else
				break;
			bajo += bajo;
			alto += alto;
		}
	}
	void Letra(int c)
	{
		const int s = aSimbolo[c];
		Rango(suma[s - 1], suma[s], suma[0]);
		if (suma[0] >= Q1 - 1)
		{
			uint32_t t = 0;
			for (int i = Letras; i > 0; i--)
			{
				suma[i] = t;
				t += (cuenta[i] = (cuenta[i] + 1) >> 1);
			}
			suma[0] = t;
		}
		int i = s;
		for (; cuenta[i] == cuenta[i - 1]; i--)
			;
		if (i < s)
		{
			const int a = aLetra[i], b = aLetra[s];
			aLetra[i] = b;
			aLetra[s] = a;
			aSimbolo[a] = s;
			aSimbolo[b] = i;
		}
		cuenta[i]++;
		while (--i >= 0)
			suma[i]++;
	}
	Bytes Todo(const Bytes& t)
	{
		for (int s = Letras; s >= 1; s--)
		{
			aSimbolo[s - 1] = s;
			aLetra[s] = s - 1;
			cuenta[s] = 1;
			suma[s - 1] = suma[s] + cuenta[s];
		}
		for (int i = N; i >= 1; i--)
			pos[i - 1] = pos[i] + 10000 / (i + 200);
		std::map<uint32_t, size_t> visto;
		for (size_t i = 0; i < t.size();)
		{
			size_t mejor = 0, dist = 0;
			if (i + 3 <= t.size())
			{
				const uint32_t k = t[i] | t[i + 1] << 8 | t[i + 2] << 16;
				if (const auto v = visto.find(k); v != visto.end() && i - v->second <= N - F)
				{
					dist = i - v->second;
					while (mejor < F && i + mejor < t.size() && t[i + mejor] == t[v->second + mejor])
						mejor++;
				}
				visto[k] = i;
			}
			if (mejor > Umbral)
			{
				Letra(static_cast<int>(255 - Umbral + mejor));
				Rango(pos[dist - 1], pos[dist], pos[0]);
				i += mejor;
			}
			else
				Letra(t[i++]);
		}
		corridos++;
		Pon(bajo < Q1 ? 0 : 1);
		for (int i = 0; i < 7; i++)
			Pon1(0);
		return sale;
	}
};

static Bytes HacerPsu(const Partida& p)
{
	Bytes b;
	const auto entrada = [&b](uint16_t modo, uint32_t largo, const Fecha& c, const Fecha& m, uint32_t at, const std::string& n) {
		Bytes e(512, 0);
		Pon16(e.data(), modo);
		Pon32(e.data() + 4, largo);
		std::memcpy(e.data() + 8, c.data(), 8);
		std::memcpy(e.data() + 24, m.data(), 8);
		Pon32(e.data() + 32, at);
		std::memcpy(e.data() + 64, n.data(), n.size());
		Mas(b, e.data(), 512);
	};
	entrada(p.modo, static_cast<uint32_t>(p.archivos.size() + 2), p.creado, p.modificado, p.atributos, p.carpeta);
	entrada(ModoCarpeta, 0, p.creado, p.creado, 0, ".");
	entrada(ModoCarpeta, 0, p.creado, p.creado, 0, "..");
	for (const Archivo& a : p.archivos)
	{
		entrada(a.modo, static_cast<uint32_t>(a.datos.size()), a.creado, a.modificado, a.atributos, a.nombre);
		Mas(b, a.datos.data(), a.datos.size());
		b.insert(b.end(), (1024 - a.datos.size() % 1024) % 1024, 0xff);
	}
	return b;
}

static Bytes HacerMax(const Partida& p, bool con_crc)
{
	Bytes t;
	for (const Archivo& a : p.archivos)
	{
		Mas32(t, static_cast<uint32_t>(a.datos.size()));
		MasNombre(t, a.nombre, 32);
		Mas(t, a.datos.data(), a.datos.size());
		while ((t.size() + 8) % 16)
			t.push_back(0);
	}
	const Bytes z = std::make_unique<Codigo>()->Todo(t);
	Bytes b;
	Mas(b, "Ps2PowerSave", 12);
	Mas32(b, 0);
	MasNombre(b, p.carpeta, 32);
	MasNombre(b, "Prueba", 32);
	Mas32(b, static_cast<uint32_t>(z.size() + 4));
	Mas32(b, static_cast<uint32_t>(p.archivos.size()));
	Mas32(b, static_cast<uint32_t>(t.size()));
	Mas(b, z.data(), z.size());
	if (con_crc)
		Pon32(&b[12], static_cast<uint32_t>(crc32(0, b.data(), static_cast<uInt>(b.size())))); // zlib's, not the header's own
	return b;
}

static Bytes HacerCbs(const Partida& p, const uint8_t* estado)
{
	Bytes t;
	for (const Archivo& a : p.archivos)
	{
		Mas(t, a.creado.data(), 8);
		Mas(t, a.modificado.data(), 8);
		Mas32(t, static_cast<uint32_t>(a.datos.size()));
		Mas32(t, a.modo);
		Mas32(t, 0);
		Mas32(t, 0);
		MasNombre(t, a.nombre, 32);
		Mas(t, a.datos.data(), a.datos.size());
	}
	Bytes z(compressBound(static_cast<uLong>(t.size())));
	uLongf n = static_cast<uLongf>(z.size());
	compress2(z.data(), &n, t.data(), static_cast<uLong>(t.size()), 9);
	z.resize(n);
	uint8_t s[256];
	std::memcpy(s, estado, 256);
	for (size_t k = 0, i = 0, j = 0; k < z.size(); k++)
	{
		i = (i + 1) % 256;
		j = (j + s[i]) % 256;
		std::swap(s[i], s[j]);
		z[k] ^= s[(s[i] + s[j]) % 256];
	}
	Bytes b;
	Mas(b, "CFU\0", 4);
	Mas32(b, 0x1f40);
	Mas32(b, 0x128);
	Mas32(b, static_cast<uint32_t>(t.size()));
	Mas32(b, static_cast<uint32_t>(z.size() + 0x128));
	MasNombre(b, p.carpeta, 32);
	Mas(b, p.creado.data(), 8);
	Mas(b, p.modificado.data(), 8);
	Mas32(b, 0);
	Mas32(b, p.modo);
	b.resize(0x128, 0);
	Mas(b, z.data(), z.size());
	return b;
}

static Bytes HacerSps(const Partida& p)
{
	Bytes b, c;
	const auto pieza = [&c](const std::string& n, uint32_t largo, uint16_t modo, const Fecha& cr, const Fecha& mo) {
		Bytes d(250, 0);
		Pon16(d.data(), 250);
		std::memcpy(&d[2], n.data(), n.size());
		Pon32(&d[66], largo);
		d[78] = static_cast<uint8_t>(modo >> 8);
		d[79] = static_cast<uint8_t>(modo);
		std::memcpy(&d[82], cr.data(), 8);
		std::memcpy(&d[90], mo.data(), 8);
		Mas(c, d.data(), d.size());
	};
	pieza(p.carpeta, static_cast<uint32_t>(p.archivos.size() + 2), p.modo, p.creado, p.modificado);
	for (const Archivo& a : p.archivos)
	{
		pieza(a.nombre, static_cast<uint32_t>(a.datos.size()), a.modo, a.creado, a.modificado);
		Mas(c, a.datos.data(), a.datos.size());
	}
	Mas32(b, 13);
	Mas(b, "SharkPortSave", 13);
	Mas32(b, 0);
	for (const std::string& t : {std::string("Titulo"), std::string("28/12/2026"), std::string("hecho por la prueba")})
	{
		Mas32(b, static_cast<uint32_t>(t.size()));
		Mas(b, t.data(), t.size());
	}
	Mas32(b, static_cast<uint32_t>(c.size()));
	Mas(b, c.data(), c.size());
	Mas32(b, 0);
	return b;
}

static Bytes HacerPsv(const Partida& p)
{
	Bytes b(0x68, 0);
	std::memcpy(b.data(), "\0VSP", 4);
	Pon32(&b[0x38], 0x2c);
	Pon32(&b[0x3c], 2);
	Pon32(&b[0x64], static_cast<uint32_t>(p.archivos.size()));
	Mas(b, p.creado.data(), 8);
	Mas(b, p.modificado.data(), 8);
	Mas32(b, static_cast<uint32_t>(p.archivos.size() + 2));
	Mas32(b, p.modo);
	MasNombre(b, p.carpeta, 32);
	uint32_t donde = static_cast<uint32_t>(b.size() + p.archivos.size() * 60);
	for (const Archivo& a : p.archivos)
	{
		Mas(b, a.creado.data(), 8);
		Mas(b, a.modificado.data(), 8);
		Mas32(b, static_cast<uint32_t>(a.datos.size()));
		Mas32(b, a.modo);
		MasNombre(b, a.nombre, 32);
		Mas32(b, donde);
		donde += static_cast<uint32_t>(a.datos.size());
	}
	for (const Archivo& a : p.archivos)
		Mas(b, a.datos.data(), a.datos.size());
	return b;
}

static Partida AlAzar(int n, size_t tope)
{
	Partida p;
	char nombre[40];
	std::snprintf(nombre, sizeof(nombre), "BASLUS-%05uAZAR%02d", Azar(100000), n % 100);
	p.carpeta = nombre;
	p.creado = {0, 1, 2, 3, 4, 5, 0xea, 7};
	p.modificado = {0, 9, 8, 7, 6, 5, 0xea, 7};
	for (uint32_t k = 0, m = 1 + Azar(12); k < m; k++)
	{
		Archivo a;
		a.nombre = k == 0 ? "icon.sys" : k == 1 ? p.carpeta : "f" + std::to_string(k) + std::string(Azar(28), 'x');
		a.creado = p.creado;
		a.modificado = p.modificado;
		const uint32_t cual = Azar(6);
		const size_t bytes = cual == 0 ? 0 : cual == 1 ? 1024 * (1 + Azar(4)) : cual == 2 ? 1 + Azar(3) : Azar(static_cast<uint32_t>(tope));
		a.datos.resize(bytes);
		const uint32_t clase = Azar(3);
		for (uint8_t& c : a.datos)
			c = static_cast<uint8_t>(clase == 0 ? rng() : clase == 1 ? Azar(3) : 0);
		p.archivos.push_back(std::move(a));
	}
	return p;
}

int main(int argc, char** argv)
{
	int mal = 0;
	const int parte = argc > 1 ? std::atoi(argv[1]) : 0;
	rng.seed(565 + parte);
	std::setvbuf(stdout, nullptr, _IOLBF, 0);
	const auto di = [&mal](const char* que, bool bien) {
		std::printf("%-86s %s\n", que, bien ? "ok" : "WRONG");
		mal += !bien;
	};
	// The state is private to LeerCbs: it is read from the source, so that the coder here has the same.
	uint8_t estado[256] = {};
	{
		std::FILE* f = std::fopen("pcsx2/SIO/Memcard/ForjaPartidas.h", "rb");
		std::string t;
		for (int c; f && (c = std::fgetc(f)) != EOF;)
			t += static_cast<char>(c);
		if (f)
			std::fclose(f);
		size_t en = t.find("estado[256] = {");
		std::vector<int> veces(256, 0);
		for (int i = 0; i < 256 && en != std::string::npos; i++)
		{
			en = t.find("0x", en + 1);
			estado[i] = static_cast<uint8_t>(std::strtoul(t.c_str() + en, nullptr, 16));
			veces[estado[i]]++;
		}
		di("CodeBreaker's state has each byte once", std::all_of(veces.begin(), veces.end(), [](int v) { return v == 1; }));
	}
	const Fecha ahora{0, 11, 22, 13, 28, 12, 0xea, 7};
	const auto lee_una = [](const Bytes& f, Partida& p) {
		std::vector<Partida> v;
		bool tarjeta = false;
		const Fallo r = Leer(f, v, tarjeta, Inflar);
		if (r != Fallo::Ninguno || v.size() != 1 || tarjeta)
			return false;
		p = v[0];
		return true;
	};
	const auto todas_las_formas = [&](const Partida& p) {
		std::vector<std::pair<const char*, Bytes>> f;
		f.emplace_back("psu", HacerPsu(p));
		f.emplace_back("max", HacerMax(p, true));
		f.emplace_back("max0", HacerMax(p, false));
		f.emplace_back("cbs", HacerCbs(p, estado));
		f.emplace_back("sps", HacerSps(p));
		f.emplace_back("psv", HacerPsv(p));
		return f;
	};
	// .max brings neither dates nor modes, and only .psu brings the attributes.
	const auto igual = [](Partida a, Partida b, bool con_fechas) {
		a.atributos = b.atributos = 0;
		for (Partida* p : {&a, &b})
			for (Archivo& x : p->archivos)
			{
				x.atributos = 0;
				if (!con_fechas)
				{
					x.creado = x.modificado = {};
					x.modo = 0;
				}
			}
		if (!con_fechas)
		{
			a.creado = a.modificado = b.creado = b.modificado = {};
			a.modo = b.modo = 0;
		}
		return a == b;
	};
	std::map<std::string, int> buenas;
	int hechas = 0;
	bool tarjeta_bien = true;
	for (int n = 0; parte == 1 && n < 60; n++)
	{
		const Partida p = AlAzar(n, 60000);
		hechas++;
		int cual = 0;
		for (const auto& [forma, f] : todas_las_formas(p))
		{
			Partida q;
			const bool si = lee_una(f, q) && igual(p, q, forma[0] != 'm');
			buenas[forma] += si;
			Bytes c;
			if (si && cual++ == n % 6 && (Importar({}, q, false, ahora, c) != Fallo::Ninguno || c.size() != ForjaMcdFormat::Tamano8))
				tarjeta_bien = false;
		}
	}
	for (const auto& [forma, n] : buenas)
		di(("60 saves at random, written and read: " + forma).c_str(), n == hechas);
	if (parte == 1)
		di("and into a new card", tarjeta_bien);

	// Many in one card, with replacements, until it is full.
	if (parte == 2)
	{
		Bytes c;
		std::map<std::string, Partida> hay;
		int puestas = 0, cambiadas = 0, llenas = 0;
		bool bien = true;
		for (int n = 0; n < 400 && bien && llenas < 6; n++)
		{
			Partida p = AlAzar(n, 160000);
			const bool cambia = !hay.empty() && Azar(3) == 0;
			if (cambia)
				p.carpeta = std::next(hay.begin(), Azar(static_cast<uint32_t>(hay.size())))->first;
			if (cambia)
			{
				Bytes x;
				bien = Importar(c, p, false, ahora, x) == Fallo::YaExiste && x.empty();
			}
			Bytes x;
			const Fallo r = Importar(c, p, cambia, ahora, x);
			if (r == Fallo::SinSitio)
			{
				llenas++;
				continue;
			}
			bien = bien && r == Fallo::Ninguno;
			c = std::move(x);
			hay[p.carpeta] = p;
			(cambia ? cambiadas : puestas)++;
		}
		Tarjeta t;
		bien = bien && t.Abrir(c);
		std::vector<Partida> v = t.Partidas(true);
		bien = bien && v.size() == hay.size();
		for (const Partida& p : v)
			bien = bien && hay.count(p.carpeta) && hay[p.carpeta] == p;
		std::printf("  one card: %d put, %d replaced, %d didn't fit, %zu KB left\n", puestas, cambiadas, llenas, t.Libre() / 1024);
		di("a card filled up, every save as it was put", bien && llenas == 6 && cambiadas > 5);
		std::vector<Partida> w;
		bool tarjeta = false;
		di("a whole card is read: with ECC", Leer(c, w, tarjeta, Inflar) == Fallo::Ninguno && tarjeta && w == v);
		di("and without", Leer(ForjaMcdFormat::SinEcc(c), w, tarjeta, Inflar) == Fallo::Ninguno && tarjeta && w == v);
	}
	if (parte == 3)
	{
		std::vector<Partida> v;
		bool tarjeta = false;
		Bytes c;
		Partida p = AlAzar(1, 5000);
		di("a blank card is formatted", Importar(Bytes(ForjaMcdFormat::Tamano8, 0xff), p, false, ahora, c) == Fallo::Ninguno);
		di("what isn't a card is left alone", Importar(Bytes(1000, 1), p, false, ahora, c) == Fallo::TarjetaRara);
		di("PS1 cards are told apart", Leer(ForjaMcdFormat::Ps1(), v, tarjeta, Inflar) == Fallo::EsDePs1);
		di("nothing, one byte and noise are not saves", Leer({}, v, tarjeta, Inflar) == Fallo::NoEsPartida && Leer({0}, v, tarjeta, Inflar) == Fallo::NoEsPartida &&
			Leer(Bytes(5000, 0x41), v, tarjeta, Inflar) == Fallo::NoEsPartida);
		p.archivos[0].nombre = "../ajustes.ini";
		di("a name with a path in it is refused", Leer(HacerPsu(p), v, tarjeta, Inflar) == Fallo::Danada && Importar({}, p, false, ahora, c) == Fallo::Danada);
		p = AlAzar(2, 5000);
		p.archivos.push_back(p.archivos[0]);
		di("two files with one name are refused", Leer(HacerPsu(p), v, tarjeta, Inflar) == Fallo::Danada);
		p = AlAzar(3, 100);
		p.archivos.resize(1);
		p.archivos[0].datos.assign(8100 * 1024, 7);
		di("one bigger than the card doesn't fit", Importar({}, p, false, ahora, c) == Fallo::SinSitio);
		Partida titulo = AlAzar(4, 100);
		titulo.archivos.resize(1);
		titulo.archivos[0].datos.assign(964, 0);
		std::memcpy(titulo.archivos[0].datos.data(), "PS2D", 4);
		titulo.archivos[0].datos[6] = 8;
		static constexpr uint8_t dbz[] = {0x82, 0x63, 0x82, 0x61, 0x82, 0x79, 0x81, 0x40, 0x82, 0x81, 0x82, 0x50, 0x81, 0x49};
		std::memcpy(&titulo.archivos[0].datos[192], dbz, sizeof(dbz));
		di("the title, from the wide letters", Titulo(titulo) == "DBZ a1!");
		// 566: cards that aren't as the ones this writes.
		std::vector<Partida> cuatro;
		Bytes base;
		for (int i = 0; i < 4; i++)
		{
			Partida x = AlAzar(10 + i, 3000);
			x.archivos.resize(1);
			x.archivos[0].datos.assign(2000 + i, static_cast<uint8_t>(i + 1));
			for (const char* n : {"SUB", "DEEP"})
			{
				Archivo a = x.archivos[0];
				a.nombre = n;
				a.datos.assign(n[0] == 'S' ? 1536 : 5000, static_cast<uint8_t>(0x40 + i));
				x.archivos.push_back(a);
			}
			Bytes sale;
			di("four saves to spoil", Importar(base, x, false, ahora, sale) == Fallo::Ninguno);
			base = sale;
			cuatro.push_back(x);
		}
		const Bytes s = ForjaMcdFormat::SinEcc(base);
		// Where the entry of that name is, the nth one of the card.
		const auto entrada = [](Bytes& b, const std::string& n, int cual) -> uint8_t* {
			for (size_t o = 0; o + Entrada <= b.size(); o += Entrada)
				if ((U16(&b[o]) & Existe) && Nombre(&b[o + 64], NombreMax) == n && cual-- == 0)
					return &b[o];
			std::abort();
		};
		const auto datos_de = [](Bytes& b, uint32_t cluster) { return &b[(static_cast<size_t>(U32(&b[52])) + cluster) * Cluster]; };
		const auto libre = [](const Bytes& x) {
			Tarjeta t;
			return t.Abrir(x) ? t.Libre() : 0;
		};
		const auto sin = [&cuatro](size_t i) {
			std::vector<Partida> r = cuatro;
			r.erase(r.begin() + static_cast<ptrdiff_t>(i));
			return r;
		};
		Partida otra = AlAzar(20, 3000), igual = cuatro[1];
		igual.archivos.resize(1);
		Bytes normal, z;
		di("replacing one, to compare", Importar(base, igual, true, ahora, normal) == Fallo::Ninguno && libre(normal) > libre(base));

		Bytes b = s;
		uint8_t* const sub = entrada(b, "SUB", 1);
		uint8_t* const hondo = entrada(b, "DEEP", 1);
		uint8_t* const dentro = datos_de(b, U32(sub + 16));
		std::memset(dentro, 0, 1536);
		for (int k = 0; k < 2; k++)
		{
			Pon16(dentro + k * Entrada, ModoCarpeta);
			dentro[k * Entrada + 64] = '.';
			dentro[k * Entrada + 65] = k ? '.' : 0;
		}
		std::memcpy(dentro + 2 * Entrada, hondo, Entrada);
		hondo[1] &= 0x7f;
		Pon16(sub, ModoCarpeta);
		Pon32(sub + 4, 3);
		const Bytes anidada = ConEcc(b);
		di("a folder inside a save: another goes in", Importar(anidada, otra, false, ahora, z) == Fallo::Ninguno);
		di("and it can be replaced, with all it had", Importar(anidada, igual, true, ahora, z) == Fallo::Ninguno && libre(z) == libre(normal));
		di("the other saves come out of that card", Leer(anidada, v, tarjeta, Inflar) == Fallo::Ninguno && v == sin(1));

		b = s;
		std::memcpy(entrada(b, "DEEP", 2) + 16, entrada(b, "SUB", 2) + 16, 4);
		Pon32(entrada(b, "DEEP", 2) + 4, 1536);
		di("two files over one cluster: nothing is put", Importar(ConEcc(b), otra, false, ahora, z) == Fallo::TarjetaRara);
		di("but its saves come out", Leer(b, v, tarjeta, Inflar) == Fallo::Ninguno && v.size() == 4 && v[0] == cuatro[0] && v[3] == cuatro[3]);

		b = s;
		Pon32(entrada(b, cuatro[0].carpeta, 0) + 16, 7999);
		di("a broken folder: nothing is put", Importar(ConEcc(b), otra, false, ahora, z) == Fallo::TarjetaRara);
		di("but the other three come out", Leer(b, v, tarjeta, Inflar) == Fallo::Ninguno && v == sin(0));
		for (const Partida& x : cuatro)
			Pon32(entrada(b, x.carpeta, 0) + 16, 7999);
		di("with all of them broken, it says so", Leer(b, v, tarjeta, Inflar) == Fallo::Danada);

		b = s;
		Pon32(entrada(b, "DEEP", 1) + 4, 0);
		di("a save cut short: replacing it gives all its room back", Importar(ConEcc(b), igual, true, ahora, z) == Fallo::Ninguno && libre(z) == libre(normal));
		std::memcpy(entrada(b, "DEEP", 1) + 16, entrada(b, "DEEP", 2) + 16, 4);
		di("but not what is another save's", Importar(ConEcc(b), igual, true, ahora, z) == Fallo::Ninguno && Leer(z, v, tarjeta, Inflar) == Fallo::Ninguno && v.size() == 4);

		b = s;
		for (int k = 0; k < 2; k++)
			Pon32(&b[(static_cast<size_t>(U32(&b[68])) * 16 + k) * ForjaMcdRepair::PageData], 1);
		di("a write half done: nothing is put", Importar(ConEcc(b), otra, false, ahora, z) == Fallo::AMedias && !AMedias(base) && !AMedias(ForjaMcdFormat::Ps2()));
		di("and its saves come out", Leer(b, v, tarjeta, Inflar) == Fallo::Ninguno && v == cuatro);

		b = HacerPsv(cuatro[0]);
		Pon32(&b[0x78], U32(&b[0x78]) + 3);
		di(".psv with deleted files counted in its folder", Leer(b, v, tarjeta, Inflar) == Fallo::Ninguno && v.size() == 1 && v[0].archivos.size() == 3);

		// Every folder of a full root is the same one, with one big file many times: it has to end soon.
		Partida grande = cuatro[0];
		grande.archivos.resize(1);
		grande.archivos[0].datos.assign(7000 * 1024, 9);
		for (int k = 0; k < 400; k++)
		{
			Archivo a = cuatro[0].archivos[0];
			a.nombre = "g" + std::to_string(k);
			a.datos.assign(10, 1);
			grande.archivos.push_back(a);
		}
		di("the big one fits", Importar({}, grande, false, ahora, z) == Fallo::Ninguno);
		b = ForjaMcdFormat::SinEcc(z);
		for (int k = 0; k < 400; k++)
		{
			uint8_t* const g = entrada(b, "g" + std::to_string(k), 0);
			std::memcpy(g + 16, entrada(b, grande.archivos[0].nombre, 0) + 16, 4);
			Pon32(g + 4, 7000 * 1024);
		}
		const std::clock_t empieza = std::clock();
		di("files over one another don't go on for ever", Leer(b, v, tarjeta, Inflar) == Fallo::Danada && std::clock() - empieza < 5 * CLOCKS_PER_SEC);
		// 570: cards made on purpose. A root of thousands of folders whose chain bites its tail: nothing comes out, and soon.
		b = s;
		const auto fat = [](Bytes& c, uint32_t i) { // SinEcc's image: the superblock's list > the FAT's clusters > the FAT
			const uint32_t lista = U32(&c[80 + i / 65536 * 4]), tabla = U32(&c[static_cast<size_t>(lista) * Cluster + i / 256 % 256 * 4]);
			return &c[static_cast<size_t>(tabla) * Cluster + i % 256 * 4];
		};
		{
			const uint32_t usables = U32(&b[56]);
			std::vector<uint32_t> cadena;
			for (uint32_t c = usables / 2; c < usables - 2; c++)
				cadena.push_back(c);
			for (size_t k = 0; k < cadena.size(); k++)
				Pon32(fat(b, cadena[k]), (k + 1 < cadena.size() ? cadena[k + 1] : 0x7fffffff) | 0x80000000u);
			Pon32(fat(b, 0), cadena[0] | 0x80000000u); // the root goes on there
			Pon32(fat(b, usables - 1), (usables - 1) | 0x80000000u); // the one that bites its tail
			const uint32_t cuantas = static_cast<uint32_t>(cadena.size()) * 2;
			for (uint32_t k = 0; k < cuantas; k++)
			{
				uint8_t* const e = datos_de(b, cadena[k / 2]) + k % 2 * Entrada;
				std::memset(e, 0, Entrada);
				Pon16(e, ModoCarpeta);
				Pon32(e + 4, 3);
				Pon32(e + 16, usables - 1);
				std::snprintf(reinterpret_cast<char*>(e + 64), 32, "V%u", k);
			}
			Pon32(datos_de(b, 0) + 4, cuantas + 2);
			const std::clock_t reloj = std::clock();
			const Fallo que = Leer(b, v, tarjeta, Inflar);
			const double tardo = static_cast<double>(std::clock() - reloj) / CLOCKS_PER_SEC;
			std::printf("  %u folders that go round: result %d, %.1f s\n", cuantas, static_cast<int>(que), tardo);
			di("folders that go round and round don't go on for ever", que == Fallo::Danada && tardo < 5);
			// And one folder with more inside than a save may have.
			b = s;
			uint8_t* const e = entrada(b, cuatro[0].carpeta, 0);
			Pon32(e + 4, MaxArchivos + 3);
			for (size_t k = 0; k < cadena.size(); k++)
				Pon32(fat(b, cadena[k]), (k + 1 < cadena.size() ? cadena[k + 1] : 0x7fffffff) | 0x80000000u);
			Pon32(e + 16, cadena[0]);
			di("a folder with too many inside is left out", Leer(b, v, tarjeta, Inflar) == Fallo::Ninguno && v == sin(0));
			// 500 folders, all of them the same one, with 500 more in it, empty: 250000 names.
			Pon32(e + 4, 502);
			for (size_t k = 0; k < cadena.size(); k++)
				Pon32(fat(b, cadena[k]), k == 250 || k == 501 ? 0xffffffffu : cadena[(k + 1) % cadena.size()] | 0x80000000u);
			for (uint32_t k = 0; k < 1004; k++)
			{
				uint8_t* const f = datos_de(b, cadena[k / 2]) + k % 2 * Entrada;
				std::memset(f, 0, Entrada);
				Pon16(f, ModoCarpeta);
				Pon32(f + 4, k < 502 ? 502 : 2);
				Pon32(f + 16, k < 502 ? cadena[251] : cadena[502]);
				std::snprintf(reinterpret_cast<char*>(f + 64), 32, "D%u", k);
			}
			Pon32(fat(b, cadena[502]), 0xffffffffu);
			std::memset(datos_de(b, cadena[502]), 0, Cluster);
			Tarjeta suelta;
			size_t mayor = 0;
			const bool abre = suelta.Abrir(ConEcc(b), true);
			if (abre)
				for (const Partida& x : suelta.Partidas(true))
					mayor = std::max(mayor, x.archivos.size());
			di("folders inside folders are counted too", abre && mayor <= 3 && Leer(b, v, tarjeta, Inflar) == Fallo::Ninguno && v == sin(0));
		}
		di("the serial, from the folder", Serie("BASLUS-21978DBZT4") == "SLUS-21978" && Serie("BWNETCNF").empty() && Serie("BASLUS-2197").empty());
	}
	// Broken files: cut, with bytes changed, or both. None may be read past its end (the sanitizers say so) or make a card that isn't right.
	if (parte == 4)
	{
		int vueltas = 0, leidas = 0;
		bool bien = true;
		for (int n = 0; n < 24; n++)
		{
			const Partida p = AlAzar(n, 3000);
			for (const auto& [forma, f] : todas_las_formas(p))
				for (int k = 0; k < 220; k++)
				{
					Bytes g = f;
					if (Azar(3) == 0)
						g.resize(Azar(static_cast<uint32_t>(g.size())));
					for (uint32_t m = Azar(6); m > 0 && !g.empty(); m--)
						g[Azar(2) ? Azar(static_cast<uint32_t>(std::min<size_t>(g.size(), 700))) : Azar(static_cast<uint32_t>(g.size()))] =
							static_cast<uint8_t>(Azar(3) ? rng() : 0xff);
					std::vector<Partida> v;
					bool tarjeta = false;
					vueltas++;
					if (Leer(g, v, tarjeta, Inflar) != Fallo::Ninguno)
						continue;
					leidas++;
					Bytes c;
					if (k % 40 == 0 && Importar({}, v[0], false, ahora, c) != Fallo::Ninguno)
						bien = false;
				}
		}
		std::printf("  %d broken files, %d still a save\n", vueltas, leidas);
		di("broken files: nothing wrong comes out of them", bien);
	}
	// Broken cards: the file system's own parts changed.
	if (parte == 5)
	{
		Bytes c;
		for (int n = 0; n < 6; n++)
		{
			Bytes x;
			Importar(c, AlAzar(n, 20000), false, ahora, x);
			c = std::move(x);
		}
		int abiertas = 0, vueltas = 0;
		bool bien = true;
		for (int k = 0; k < 90; k++)
		{
			Bytes g = c;
			for (uint32_t m = 1 + Azar(4); m > 0; m--)
			{
				const uint32_t zona = Azar(4);
				const size_t en = zona == 0 ? Azar(400) : zona == 1 ? 528 * 16 + Azar(528) : zona == 2 ? 528 * 18 + Azar(528 * 4) : 528 * 82 + Azar(528 * 60);
				g[en] = static_cast<uint8_t>(rng());
			}
			vueltas++;
			std::vector<Partida> v;
			bool tarjeta = false;
			Leer(g, v, tarjeta, Inflar);
			Bytes x;
			const Fallo r = Importar(g, AlAzar(50, 20000), false, ahora, x);
			abiertas += r == Fallo::Ninguno;
			bien = bien && (r == Fallo::Ninguno) == !x.empty();
		}
		std::printf("  %d broken cards, %d still good for one more save\n", vueltas, abiertas);
		di("broken cards: written only when the result is right", bien);
	}

	if (parte == 6 && argc > 2)
	{
		Bytes c;
		std::FILE* f = std::fopen(argv[2], "rb");
		uint8_t b[65536];
		for (size_t n; f && (n = std::fread(b, 1, sizeof(b), f)) > 0;)
			Mas(c, b, n);
		if (f)
			std::fclose(f);
		Tarjeta t;
		di("the player's card opens", t.Abrir(c));
		const std::vector<Partida> v = t.Partidas(true);
		std::printf("  %zu saves, %zu KB free\n", v.size(), t.Libre() / 1024);
		Bytes nueva;
		int con = 0;
		bool bien = true;
		for (const Partida& p : v)
		{
			std::printf("  %-28s %2zu files %7zu bytes  %-11s %s\n", p.carpeta.c_str(), p.archivos.size(), p.Tamano(), Serie(p.carpeta).c_str(),
				Titulo(p).c_str());
			if (p.archivos.empty())
				continue;
			con++;
			for (const auto& [forma, g] : todas_las_formas(p))
			{
				Partida q;
				Bytes x;
				bien = bien && lee_una(g, q) && igual(p, q, forma[0] != 'm') && Importar(c, q, true, ahora, x) == Fallo::Ninguno;
			}
			Bytes x;
			bien = bien && Importar(nueva, p, false, ahora, x) == Fallo::Ninguno;
			nueva = std::move(x);
		}
		di("its saves, through the six ways, over themselves", bien && con > 0);
		Tarjeta u;
		di("and all of them into a new card", u.Abrir(nueva) && u.Partidas(true).size() == static_cast<size_t>(con));
		if (argc > 3)
		{
			const auto guarda = [&](const std::string& n, const Bytes& x) {
				if (std::FILE* g = std::fopen((std::string(argv[3]) + "/" + n).c_str(), "wb"))
				{
					std::fwrite(x.data(), 1, x.size(), g);
					std::fclose(g);
				}
			};
			guarda("nueva.ps2", nueva);
			for (const Partida& p : v)
				if (!p.archivos.empty())
					for (const auto& [forma, g] : todas_las_formas(p))
						guarda(p.carpeta + "." + forma, g);
		}
	}
	std::printf(mal ? "\n%d WRONG\n" : "\nall ok\n", mal);
	return mal != 0;
}
