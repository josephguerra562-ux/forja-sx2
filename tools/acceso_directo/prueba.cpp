// SPDX-License-Identifier: GPL-3.0+
// Forja SX2 1.16 (665): the shortcut's package on the PC: made by ForjaAccesoPkg.cpp from the template, to set beside
// the one PkgTool makes from the same files, and with templates and requests that are broken.
//   g++ -std=c++20 -O2 -I 3rdparty/stb/include tools/acceso_directo/prueba.cpp ps4/vm/ForjaAccesoPkg.cpp -lz -o /tmp/prueba
//   comparar.py uses "crear" and "icono"; "hostil" goes built with -fsanitize=address,undefined.
#include "../../ps4/vm/ForjaAccesoPkg.h"

#define STB_IMAGE_IMPLEMENTATION
#include "stb_image.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>

using Bytes = std::vector<std::uint8_t>;

static Bytes Leer(const char* path)
{
	Bytes out;
	if (std::FILE* f = std::fopen(path, "rb"))
	{
		std::uint8_t part[65536];
		for (std::size_t n; (n = std::fread(part, 1, sizeof(part), f)) > 0;)
			out.insert(out.end(), part, part + n);
		std::fclose(f);
	}
	return out;
}
static bool Escribir(const char* path, const Bytes& data)
{
	std::FILE* f = std::fopen(path, "wb");
	const bool ok = f && std::fwrite(data.data(), 1, data.size(), f) == data.size();
	return f && std::fclose(f) == 0 && ok;
}

int main(int argc, char** argv)
{
	const std::string que = argc > 1 ? argv[1] : "";
	std::string error;
	if (que == "crear" && argc == 10) // template icon title_id content_id title version page out
	{
		ForjaAccesoPkg::Pedido p;
		const Bytes page = Leer(argv[8]);
		p.icono = Leer(argv[3]);
		p.title_id = argv[4];
		p.content_id = argv[5];
		p.titulo = argv[6];
		p.version = argv[7];
		p.pagina.assign(page.begin(), page.end());
		const Bytes tpl = Leer(argv[2]);
		Bytes pkg;
		const auto t0 = std::chrono::steady_clock::now();
		const bool ok = ForjaAccesoPkg::Crear(tpl, p, pkg, error);
		const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
		std::printf("%s %s: %zu bytes en %.0f ms %s\n", ok ? "hecho" : "NO", argv[4], pkg.size(), ms, error.c_str());
		return ok && Escribir(argv[9], pkg) ? 0 : 1;
	}
	if (que == "icono" && argc == 4) // cover out.png
	{
		int w = 0, h = 0, n = 0;
		std::uint8_t* px = stbi_load(argv[2], &w, &h, &n, 4);
		if (!px)
			return std::printf("no se pudo leer %s\n", argv[2]), 1;
		const Bytes png = ForjaAccesoPkg::Icono(px, unsigned(w), unsigned(h));
		stbi_image_free(px);
		int w2 = 0, h2 = 0, n2 = 0;
		std::uint8_t* back = png.empty() ? nullptr : stbi_load_from_memory(png.data(), int(png.size()), &w2, &h2, &n2, 0);
		std::printf("icono de %dx%d: %zu bytes, vuelve a leerse como %dx%d de %d canales\n", w, h, png.size(), w2, h2, n2);
		const bool ok = back && w2 == 512 && h2 == 512 && n2 == 3;
		stbi_image_free(back);
		return ok && Escribir(argv[3], png) ? 0 : 1;
	}
	if (que == "ruido" && argc == 3) // the worst icon there is: noise, which does not compress
	{
		std::mt19937 r(7);
		Bytes px(512 * 512 * 4);
		for (auto& b : px)
			b = std::uint8_t(r());
		const Bytes png = ForjaAccesoPkg::Icono(px.data(), 512, 512);
		std::printf("icono de puro ruido: %zu bytes (tope %zu)\n", png.size(), ForjaAccesoPkg::IconoMaximo);
		return !png.empty() && png.size() <= ForjaAccesoPkg::IconoMaximo && Escribir(argv[2], png) ? 0 : 1;
	}
	if (que == "hostil" && argc == 5) // template icon rounds: nothing may read or write outside its memory (built with the sanitizers)
	{
		const Bytes tpl = Leer(argv[2]);
		ForjaAccesoPkg::Pedido good;
		good.title_id = "FRJC00001";
		good.content_id = "IV0000-FRJC00001_00-FORJAACCESO00001";
		good.titulo = "Prueba";
		good.pagina = "juego=/data/x.iso\n";
		good.icono = Leer(argv[3]);
		Bytes pkg;
		if (!ForjaAccesoPkg::Crear(tpl, good, pkg, error))
			return std::printf("la buena falla: %s\n", error.c_str()), 1;
		int taken = 0, wrong = 0;
		const auto refuse = [&](const char* what, const Bytes& t, const ForjaAccesoPkg::Pedido& p) {
			if (ForjaAccesoPkg::Crear(t, p, pkg, error))
				std::printf("ACEPTA %s\n", what), wrong++;
		};
		refuse("plantilla vacia", {}, good);
		for (const std::size_t n : {std::size_t(1), std::size_t(0x1000), std::size_t(0x80000), tpl.size() - 1, tpl.size() - 65536 * 25})
			refuse("plantilla cortada", Bytes(tpl.begin(), tpl.begin() + n), good);
		auto p = good;
		p.title_id = "frjc00001", refuse("titulo en minusculas", tpl, p), p = good;
		p.title_id = "../../x01", refuse("ruta de titulo", tpl, p), p = good;
		p.content_id = "IV0000-FRJC00002_00-FORJAACCESO00001", refuse("contenido de otro", tpl, p), p = good;
		p.titulo = "\n\x01\xff", refuse("titulo de basura", tpl, p), p = good;
		p.pagina.assign(5000, 'a'), refuse("pagina larga", tpl, p), p = good;
		p.icono.resize(10), refuse("icono corto", tpl, p), p = good;
		p.icono.resize(600000), refuse("icono enorme", tpl, p), p = good;
		p.icono[1] = 'X', refuse("icono que no es PNG", tpl, p), p = good;
		p.titulo = std::string(300, 'x');
		if (!ForjaAccesoPkg::Crear(tpl, p, pkg, error))
			std::printf("no recorta un titulo largo: %s\n", error.c_str()), wrong++;
		std::mt19937 r(11);
		const int rounds = std::atoi(argv[4]);
		for (int i = 0; i < rounds; i++)
		{
			Bytes t = tpl;
			// Half of them touch the file system, half the head; those of the head with its digests put right would need the digest too.
			const std::size_t from = i & 1 ? 0x80000 + 65536 * (r() % 8) : 0, room = i & 1 ? 65536 : 0x6000;
			for (int k = 0; k < 1 + int(r() % 8); k++)
				t[from + r() % room] = std::uint8_t(r());
			taken += ForjaAccesoPkg::Crear(t, good, pkg, error);
		}
		std::printf("hostil: %d pedidos malos aceptados; %d plantillas tocadas de %d dan un paquete, sin salirse de la memoria\n", wrong, taken, rounds);
		return wrong ? 1 : 0;
	}
	std::printf("prueba crear|icono|ruido|hostil ...\n");
	return 2;
}
