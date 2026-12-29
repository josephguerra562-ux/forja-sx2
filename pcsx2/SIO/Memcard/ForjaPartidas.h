// SPDX-License-Identifier: GPL-3.0+
// Forja SX2 (565 in the app; players asked for it: "¿se pueden poner save data?"): puts a save that the player brings into a memory card.
//  - Leer: what a file has. One save: .psu (EMS, uLaunchELF), .max (Action Replay Max), .cbs (CodeBreaker), .sps/.xps (SharkPort, X-Port)
//    and .psv (what a PS3 exports). Or a whole card of 8 to 64 MB (.ps2, .mc2, .bin...), with its ECC or without, and each of its saves.
//  - Tarjeta: the PS2's file system on a card's image with ECC. Meter adds a folder as the PS2's own mcman leaves it (checked against a card
//    that seven games wrote), and Importar looks at the result again before giving it: the rest of the saves byte for byte as they were.
// Everything that comes from a file is checked before it is used: it may be cut, or made to break this.
// No PCSX2 headers and nothing of the console: tools/memcard/partidas.cpp tests it on the PC.
#pragma once

#include "ForjaMcdFormat.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace ForjaPartidas
{
	using Bytes = std::vector<uint8_t>;
	using Fecha = std::array<uint8_t, 8>; // unused, second, minute, hour, day, month, year (16 bits); Japan's time

	constexpr size_t Cluster = 1024, Entrada = 512, NombreMax = 32;
	constexpr size_t MaxArchivos = 512; // the most files a save may have; the ones seen have under 40
	constexpr size_t MaxPartida = 8 * 1024 * 1024;
	constexpr size_t MaxFuente = 72 * 1024 * 1024; // a 64 MB card with its ECC
	constexpr uint16_t ModoCarpeta = 0x8427, ModoArchivo = 0x8497, Existe = 0x8000, EsCarpeta = 0x0020, EsArchivo = 0x0010;
	constexpr uint32_t Fin = 0xffffffffu, Usado = 0x80000000u;

	enum class Fallo
	{
		Ninguno,
		NoEsPartida, // nothing this knows
		EsDePs1,
		Danada, // the file is cut or its sums are wrong
		SinArchivos, // a save (or a card) with nothing in it
		TarjetaRara, // the player's card: not an 8 MB one with ECC, or its file system is broken
		AMedias, // 566: the player's card: the PS2 has a write of its own to finish in it, and it would go over what is put now
		SinSitio,
		YaExiste, // there is one with the same name, and nobody said to replace it
		NoCuadra, // the result isn't what was asked for: nothing is written
		NoSeLee, // the console's side (ps4/vm/ForjaImportar.cpp)
		NoSeEscribe,
	};

	struct Archivo
	{
		std::string nombre;
		uint16_t modo = ModoArchivo;
		uint32_t atributos = 0;
		Fecha creado{}, modificado{};
		Bytes datos;
		bool operator==(const Archivo&) const = default;
	};

	struct Partida
	{
		std::string carpeta; // "BASLUS-21978DBZT4"
		uint16_t modo = ModoCarpeta;
		uint32_t atributos = 0;
		Fecha creado{}, modificado{};
		std::vector<Archivo> archivos;
		bool operator==(const Partida&) const = default;

		size_t Tamano() const
		{
			size_t total = 0;
			for (const Archivo& a : archivos)
				total += a.datos.size();
			return total;
		}
	};

	inline uint16_t U16(const uint8_t* a)
	{
		return static_cast<uint16_t>(a[0] | a[1] << 8);
	}
	inline uint32_t U32(const uint8_t* a)
	{
		return ForjaMcdRepair::ReadU32(a);
	}
	inline void Pon16(uint8_t* a, uint16_t v)
	{
		std::memcpy(a, &v, 2);
	}
	inline void Pon32(uint8_t* a, uint32_t v)
	{
		std::memcpy(a, &v, 4);
	}

	// Reads in order and never past the end: once something doesn't fit, everything after fails too.
	struct Lector
	{
		const uint8_t* datos;
		size_t total, en = 0;
		bool bien = true;

		size_t Quedan() const { return total - en; }
		const uint8_t* Toma(size_t n)
		{
			if (!bien || n > total - en)
			{
				bien = false;
				return nullptr;
			}
			const uint8_t* const a = datos + en;
			en += n;
			return a;
		}
		uint32_t Toma32()
		{
			const uint8_t* const a = Toma(4);
			return a ? U32(a) : 0;
		}
	};

	inline std::string Nombre(const uint8_t* a, size_t n)
	{
		size_t largo = 0;
		while (largo < n && a[largo])
			largo++;
		return std::string(reinterpret_cast<const char*>(a), largo);
	}

	// What mcman takes for a name: 1 to 31 characters (the longest ones seen fill the 32), none of its wildcards nor its separators.
	inline bool NombreBueno(std::string_view n)
	{
		if (n.empty() || n.size() > NombreMax || n == "." || n == "..")
			return false;
		for (const char c : n)
			if (static_cast<unsigned char>(c) < 0x20 || c == '/' || c == '\\' || c == '?' || c == '*' || c == ':')
				return false;
		return true;
	}

	// What a source says, in the shape the card takes. The mode keeps the source's protection bits and always says what it is.
	inline uint16_t ModoBueno(uint16_t modo, bool carpeta)
	{
		const uint16_t base = carpeta ? ModoCarpeta : ModoArchivo;
		if (!(modo & Existe) || !(modo & (carpeta ? EsCarpeta : EsArchivo)) || (modo & (carpeta ? EsArchivo : EsCarpeta)))
			return base;
		return static_cast<uint16_t>(modo | 0x0400 | 0x0007);
	}

	inline Fallo Revisar(Partida& p)
	{
		if (!NombreBueno(p.carpeta))
			return Fallo::Danada;
		if (p.archivos.empty())
			return Fallo::SinArchivos;
		if (p.archivos.size() > MaxArchivos || p.Tamano() > MaxPartida)
			return Fallo::Danada;
		p.modo = ModoBueno(p.modo, true);
		for (size_t i = 0; i < p.archivos.size(); i++)
		{
			Archivo& a = p.archivos[i];
			if (!NombreBueno(a.nombre))
				return Fallo::Danada;
			a.modo = ModoBueno(a.modo, false);
			for (size_t k = 0; k < i; k++)
				if (p.archivos[k].nombre == a.nombre)
					return Fallo::Danada;
		}
		return Fallo::Ninguno;
	}

	// A card's image with ECC (528 bytes a page) of any size.
	class Tarjeta
	{
	public:
		// False if it isn't a card this understands, or its file system doesn't hold together. solo_leer (566): a card that saves are only taken
		// from; its broken folders, and the files that share their clusters, don't take the good saves with them.
		bool Abrir(Bytes imagen, bool solo_leer = false)
		{
			m_solo_leer = solo_leer;
			m_saltadas = 0;
			m_pasos = 0;
			m_cupo = SIZE_MAX;
			m_c = std::move(imagen);
			m_fat.clear();
			if (m_c.size() < 1024 * ForjaMcdRepair::PageRaw || std::memcmp(m_c.data(), "Sony PS2 Memory Card Format ", 28) != 0)
				return false;
			const uint8_t* const s = m_c.data();
			const uint32_t clusters = U32(s + 48);
			m_primero = U32(s + 52);
			m_usables = U32(s + 56);
			const uint32_t tope = U32(s + 368);
			if (U16(s + 40) != ForjaMcdRepair::PageData || U16(s + 42) != 2 || U16(s + 44) != 16 || U32(s + 60) != 0 || clusters < 512 ||
				clusters > 65536 || m_c.size() != static_cast<size_t>(clusters) * 2 * ForjaMcdRepair::PageRaw || m_primero >= clusters ||
				m_usables > clusters - m_primero || m_usables < 16)
				return false;
			m_clusters = clusters;
			m_tope = tope >= 16 && tope < m_usables ? tope : m_usables; // what the PS2 counts as free ends here
			m_fat.resize(m_usables);
			for (uint32_t i = 0; i < m_usables; i++)
			{
				size_t donde;
				if (!DondeFat(i, donde))
					return false;
				m_fat[i] = U32(m_c.data() + donde);
			}
			// Every chain of the root and of its folders, once: two files over the same cluster would be a card already broken.
			m_visto.assign(m_usables, 0);
			std::vector<Bytes> raiz;
			if (!Directorio(0, 0, raiz, true) || raiz.size() < 2)
				return false;
			if (!m_solo_leer)
				return Marca(raiz, Hondo);
			m_cupo = 16 * m_c.size(); // what may be read of it, as nobody looked at whether its files go over one another
			return true;
		}

		const Bytes& Imagen() const { return m_c; }

		// The folders that couldn't be read, of a card opened with solo_leer.
		size_t Saltadas() const { return m_saltadas; }

		size_t Libre() const
		{
			uint32_t usados = 0;
			for (const uint32_t f : m_fat)
				usados += (f & Usado) != 0;
			return usados >= m_tope ? 0 : static_cast<size_t>(m_tope - usados) * Cluster;
		}

		// The saves in the order of the card. con_datos: with their files' contents. A folder with others inside (only homebrew makes them) has
		// "FOLDER/" and "FOLDER/FILE" among its files, which Revisar refuses: it isn't a save to be taken, but it is told if it changes.
		std::vector<Partida> Partidas(bool con_datos)
		{
			std::vector<Partida> todas;
			std::vector<Bytes> raiz;
			size_t guardado = 0;
			if (!Directorio(0, 0, raiz, false))
				return todas;
			for (size_t i = 2; i < raiz.size(); i++)
			{
				const uint8_t* const e = raiz[i].data();
				if ((U16(e) & (Existe | EsCarpeta)) != (Existe | EsCarpeta))
					continue;
				Partida p;
				p.carpeta = Nombre(e + 64, NombreMax);
				p.modo = U16(e);
				p.atributos = U32(e + 32);
				std::memcpy(p.creado.data(), e + 8, 8);
				std::memcpy(p.modificado.data(), e + 24, 8);
				size_t bytes = 0;
				if (!Archivos(e, "", con_datos, p, bytes, Hondo))
				{
					m_saltadas++;
					continue;
				}
				if (m_solo_leer && (guardado += p.Tamano()) > 3 * m_c.size())
					break;
				todas.push_back(std::move(p));
			}
			return todas;
		}

		bool Tiene(const std::string& carpeta)
		{
			std::vector<Bytes> raiz;
			return Directorio(0, 0, raiz, false) && Busca(raiz, carpeta) != 0;
		}

		Fallo Meter(const Partida& p, bool reemplazar)
		{
			std::vector<Bytes> raiz;
			if (!Directorio(0, 0, raiz, false))
				return Fallo::TarjetaRara;
			if (const size_t viejo = Busca(raiz, p.carpeta))
			{
				if (!reemplazar)
					return Fallo::YaExiste;
				if (!Quitar(raiz[viejo]))
					return Fallo::TarjetaRara;
				raiz[viejo][1] &= 0x7f; // as mcman: the entry stays, without its "exists" bit
				PonEntrada(0, viejo, raiz[viejo]);
			}
			size_t sitio = 2;
			while (sitio < raiz.size() && (U16(raiz[sitio].data()) & Existe))
				sitio++;
			const bool crece = sitio == raiz.size();
			// What it takes: its files, its folder's own entries, and one more for the root if its last cluster is full.
			size_t clusters = (p.archivos.size() + 2 + 1) / 2 + (crece && sitio % 2 == 0 ? 1 : 0);
			for (const Archivo& a : p.archivos)
				clusters += (a.datos.size() + Cluster - 1) / Cluster;
			if (clusters * Cluster > Libre())
				return Fallo::SinSitio;

			Bytes dentro((p.archivos.size() + 2) * Entrada, 0);
			// ".": where this folder's entry is in the root. "..": nothing (the root's own dates, as mcman).
			Pon(dentro.data(), ModoCarpeta, 0, p.creado, 0, static_cast<uint32_t>(sitio), p.creado, 0, ".");
			Fecha raiz_creada;
			std::memcpy(raiz_creada.data(), raiz[0].data() + 8, 8);
			Pon(dentro.data() + Entrada, ModoCarpeta, 0, raiz_creada, 0, 0, raiz_creada, 0, "..");
			const std::vector<uint32_t> carpeta = Reserva((dentro.size() + Cluster - 1) / Cluster);
			for (size_t i = 0; i < p.archivos.size(); i++)
			{
				const Archivo& a = p.archivos[i];
				const std::vector<uint32_t> suyos = Reserva((a.datos.size() + Cluster - 1) / Cluster);
				Escribe(suyos, a.datos);
				Pon(dentro.data() + (i + 2) * Entrada, a.modo, static_cast<uint32_t>(a.datos.size()), a.creado, suyos.empty() ? Fin : suyos[0], 0,
					a.modificado, a.atributos, a.nombre);
			}
			Escribe(carpeta, dentro);

			if (crece)
			{
				if (sitio % 2 == 0) // the root needs one more cluster
				{
					const std::vector<uint32_t> cadena = Cadena(0);
					const std::vector<uint32_t> nuevo = Reserva(1);
					PonFat(cadena.back(), nuevo[0] | Usado);
					Escribe(nuevo, Bytes(Cluster, 0));
				}
				Pon32(raiz[0].data() + 4, static_cast<uint32_t>(sitio + 1));
				PonEntrada(0, 0, raiz[0]);
			}
			Bytes e(Entrada, 0);
			Pon(e.data(), p.modo, static_cast<uint32_t>(p.archivos.size() + 2), p.creado, carpeta[0], 0, p.modificado, p.atributos, p.carpeta);
			PonEntrada(0, sitio, e);
			return Fallo::Ninguno;
		}

		// PCSX2's checksum: a save state from before the import has another one, so its game sees the card as taken out and put in, and reads it
		// again instead of trusting what it remembers of it.
		void Sellar()
		{
			uint64_t h = 1469598103934665603ull;
			for (size_t i = 0; i < m_c.size(); i++)
				if (i < ForjaMcdFormat::Suma || i >= ForjaMcdFormat::Suma + ForjaMcdFormat::SumaBytes)
					h = (h ^ m_c[i]) * 1099511628211ull;
			if (h == 0 || h == ~0ull)
				h = 0x464f524a41ull;
			std::memcpy(m_c.data() + ForjaMcdFormat::Suma, &h, sizeof(h));
		}

	private:
		uint8_t* Pagina(size_t p) { return m_c.data() + p * ForjaMcdRepair::PageRaw; }

		void Sella(size_t p)
		{
			uint8_t* const a = Pagina(p);
			for (unsigned k = 0; k < 4; k++)
				ForjaMcdRepair::Ecc(a + k * 128, a + ForjaMcdRepair::PageData + k * 3);
			std::memset(a + ForjaMcdRepair::PageData + 12, 0, 4);
		}

		// Where the entry of the FAT is in the image: the superblock's list > the cluster that lists the FAT's > the FAT's.
		bool DondeFat(uint32_t i, size_t& donde)
		{
			const uint32_t lista = i / 65536;
			const uint32_t indirecto = lista < 32 ? U32(m_c.data() + 80 + lista * 4) : m_clusters;
			if (indirecto >= m_clusters)
				return false;
			const uint32_t k = i / 256 % 256;
			const uint32_t tabla = U32(Pagina(static_cast<size_t>(indirecto) * 2 + k / 128) + k % 128 * 4);
			if (tabla >= m_clusters)
				return false;
			donde = (static_cast<size_t>(tabla) * 2 + i % 256 / 128) * ForjaMcdRepair::PageRaw + i % 128 * 4;
			return true;
		}

		void PonFat(uint32_t i, uint32_t valor)
		{
			size_t donde;
			if (i >= m_usables || !DondeFat(i, donde))
				return;
			m_fat[i] = valor;
			Pon32(m_c.data() + donde, valor);
			Sella(donde / ForjaMcdRepair::PageRaw);
		}

		// Empty if it goes out of the card, over a free cluster or round and round.
		std::vector<uint32_t> Cadena(uint32_t primero) const
		{
			std::vector<uint32_t> r;
			uint32_t c = primero;
			while (true)
			{
				m_pasos++;
				if (c >= m_usables || !(m_fat[c] & Usado) || r.size() > m_usables)
					return {};
				r.push_back(c);
				if (m_fat[c] == Fin)
					return r;
				c = m_fat[c] & ~Usado;
			}
		}

		static constexpr int Hondo = 8; // folders inside folders

		// A folder's entries; unlike Directorio, never the root's.
		bool Carpeta(const uint8_t* e, std::vector<Bytes>& dentro, bool marcar)
		{
			if (m_solo_leer && U32(e + 4) > MaxArchivos + 2) // eight of them, one inside another, with all they could have would take up the memory
				return false;
			return U32(e + 4) >= 2 && Directorio(U32(e + 16), U32(e + 4), dentro, marcar);
		}

		// Every chain of these entries' files and folders, once.
		bool Marca(const std::vector<Bytes>& entradas, int hondo)
		{
			for (size_t i = 2; i < entradas.size(); i++)
			{
				const uint8_t* const e = entradas[i].data();
				if (!(U16(e) & Existe))
					continue;
				Bytes nada;
				std::vector<Bytes> dentro;
				if (U16(e) & EsCarpeta ? hondo == 0 || !Carpeta(e, dentro, true) || !Marca(dentro, hondo - 1) :
										 !Contenido(U32(e + 16), U32(e + 4), nada, true))
					return false;
			}
			return true;
		}

		// A folder's files, into p; false if something of it can't be read.
		bool Archivos(const uint8_t* carpeta, const std::string& antes, bool con_datos, Partida& p, size_t& bytes, int hondo)
		{
			std::vector<Bytes> dentro;
			if (hondo == 0 || !Carpeta(carpeta, dentro, false))
				return false;
			for (size_t k = 2; k < dentro.size(); k++)
			{
				const uint8_t* const d = dentro[k].data();
				if (!(U16(d) & Existe))
					continue;
				if (m_solo_leer && p.archivos.size() > MaxArchivos) // the folders too
					return false;
				Archivo a;
				a.nombre = antes + Nombre(d + 64, NombreMax);
				a.modo = U16(d);
				a.atributos = U32(d + 32);
				std::memcpy(a.creado.data(), d + 8, 8);
				std::memcpy(a.modificado.data(), d + 24, 8);
				if (U16(d) & EsCarpeta)
				{
					a.nombre += '/';
					const std::string suya = a.nombre;
					p.archivos.push_back(std::move(a));
					if (!Archivos(d, suya, con_datos, p, bytes, hondo - 1))
						return false;
					continue;
				}
				// Of a card only read, no more than a save may have: with files over one another it could go on and on.
				if (m_solo_leer && (bytes += U32(d + 4)) > MaxPartida)
					return false;
				if ((con_datos || a.nombre == "icon.sys") && !Contenido(U32(d + 16), U32(d + 4), a.datos, false))
					return false;
				p.archivos.push_back(std::move(a));
			}
			return true;
		}

		bool Contenido(uint32_t primero, uint32_t bytes, Bytes& datos, bool marcar)
		{
			datos.clear();
			if (bytes == 0)
				return true;
			if (m_solo_leer && m_pasos > MaxPasos) // chains that go round and round, thousands of them
				return false;
			const std::vector<uint32_t> cadena = Cadena(primero);
			if (cadena.empty() || bytes > cadena.size() * Cluster || cadena.size() * Cluster > m_cupo)
				return false;
			m_cupo -= cadena.size() * Cluster;
			if (marcar)
				for (const uint32_t c : cadena)
					if (m_visto[c]++)
						return false;
			datos.reserve((static_cast<size_t>(bytes) + Cluster - 1) / Cluster * Cluster);
			for (size_t k = 0; k * Cluster < bytes; k++)
				for (size_t p = 0; p < 2; p++)
				{
					const uint8_t* const a = Pagina((static_cast<size_t>(m_primero) + cadena[k]) * 2 + p);
					datos.insert(datos.end(), a, a + ForjaMcdRepair::PageData);
				}
			datos.resize(bytes);
			return true;
		}

		// The entries of a folder; the root (primero 0, entradas 0) says how many it has in its first one.
		bool Directorio(uint32_t primero, uint32_t entradas, std::vector<Bytes>& e, bool marcar)
		{
			e.clear();
			Bytes todo;
			if (primero == 0 && entradas == 0)
			{
				if (!Contenido(0, Entrada, todo, false))
					return false;
				entradas = U32(todo.data() + 4);
			}
			if (entradas < 2 || entradas > m_usables * 2 || !Contenido(primero, static_cast<uint32_t>(entradas * Entrada), todo, marcar))
				return false;
			for (size_t i = 0; i < entradas; i++)
				e.emplace_back(todo.begin() + i * Entrada, todo.begin() + (i + 1) * Entrada);
			return true;
		}

		static size_t Busca(const std::vector<Bytes>& raiz, const std::string& carpeta)
		{
			for (size_t i = 2; i < raiz.size(); i++)
				if ((U16(raiz[i].data()) & Existe) && Nombre(raiz[i].data() + 64, NombreMax) == carpeta)
					return i;
			return 0;
		}

		static void Pon(uint8_t* e, uint16_t modo, uint32_t largo, const Fecha& creado, uint32_t cluster, uint32_t entrada, const Fecha& modificado,
			uint32_t atributos, const std::string& nombre)
		{
			std::memset(e, 0, Entrada);
			Pon16(e, modo);
			Pon32(e + 4, largo);
			std::memcpy(e + 8, creado.data(), 8);
			Pon32(e + 16, cluster);
			Pon32(e + 20, entrada);
			std::memcpy(e + 24, modificado.data(), 8);
			Pon32(e + 32, atributos);
			std::memcpy(e + 64, nombre.data(), std::min(nombre.size(), NombreMax));
		}

		void PonEntrada(uint32_t primero, size_t i, const Bytes& e)
		{
			const std::vector<uint32_t> cadena = Cadena(primero);
			if (i / 2 >= cadena.size())
				return;
			const size_t p = (static_cast<size_t>(m_primero) + cadena[i / 2]) * 2 + i % 2;
			std::memcpy(Pagina(p), e.data(), Entrada);
			Sella(p);
		}

		// The first free clusters, already in a chain. Libre() was looked at before.
		std::vector<uint32_t> Reserva(size_t cuantos)
		{
			std::vector<uint32_t> r;
			for (uint32_t c = 0; c < m_usables && r.size() < cuantos; c++)
				if (!(m_fat[c] & Usado))
					r.push_back(c);
			for (size_t k = 0; k < r.size(); k++)
				PonFat(r[k], k + 1 < r.size() ? r[k + 1] | Usado : Fin);
			return r;
		}

		void Escribe(const std::vector<uint32_t>& cadena, const Bytes& datos)
		{
			for (size_t k = 0; k < cadena.size() * 2; k++)
			{
				const size_t p = (static_cast<size_t>(m_primero) + cadena[k / 2]) * 2 + k % 2, en = k * ForjaMcdRepair::PageData;
				uint8_t* const a = Pagina(p);
				std::memset(a, 0, ForjaMcdRepair::PageData);
				if (en < datos.size())
					std::memcpy(a, datos.data() + en, std::min(ForjaMcdRepair::PageData, datos.size() - en));
				Sella(p);
			}
		}

		// The clusters of a file, or of a folder and all it has inside.
		bool Suelta(const uint8_t* e, std::vector<uint32_t>& sueltos, int hondo)
		{
			if (U16(e) & EsCarpeta)
			{
				std::vector<Bytes> dentro;
				if (hondo == 0 || !Carpeta(e, dentro, false))
					return false;
				for (size_t k = 2; k < dentro.size(); k++)
					if ((U16(dentro[k].data()) & Existe) && !Suelta(dentro[k].data(), sueltos, hondo - 1))
						return false;
			}
			const std::vector<uint32_t> cadena = Cadena(U32(e + 16));
			// An empty file may still have a chain, of a save that was cut: it goes too, but for what is someone else's.
			if (U32(e + 4) == 0)
			{
				if (std::any_of(cadena.begin(), cadena.end(), [this](uint32_t c) { return m_visto[c] != 0; }))
					return true;
			}
			else if (cadena.empty())
				return false;
			sueltos.insert(sueltos.end(), cadena.begin(), cadena.end());
			return true;
		}

		// As mcman deletes: its clusters lose the "used" bit. The caller takes care of the root's entry.
		bool Quitar(const Bytes& e)
		{
			std::vector<uint32_t> sueltos;
			if (!Suelta(e.data(), sueltos, Hondo))
				return false;
			for (const uint32_t c : sueltos)
				PonFat(c, m_fat[c] & ~Usado);
			return true;
		}

		Bytes m_c;
		std::vector<uint32_t> m_fat;
		std::vector<uint8_t> m_visto;
		size_t m_cupo = SIZE_MAX, m_saltadas = 0;
		mutable uint64_t m_pasos = 0; // clusters followed
		static constexpr uint64_t MaxPasos = 1 << 26;
		bool m_solo_leer = false;
		uint32_t m_clusters = 0, m_primero = 0, m_usables = 0, m_tope = 0;
	};

	// 566: whether the PS2 left a write half done. mcman copies a block to the first backup block, notes its number in the second one's first two
	// pages, writes it and erases the note; if it finds the note when it opens the card, it puts the copy back over that block.
	inline bool AMedias(const Bytes& c)
	{
		if (c.size() < 1024 * ForjaMcdRepair::PageRaw)
			return false;
		const size_t nota = static_cast<size_t>(U32(c.data() + 68)) * 16;
		if (nota + 2 > c.size() / ForjaMcdRepair::PageRaw)
			return false;
		const uint32_t a = U32(c.data() + nota * ForjaMcdRepair::PageRaw), b = U32(c.data() + (nota + 1) * ForjaMcdRepair::PageRaw);
		return a != 0 && a != 0xffffffffu && b != 0 && b != 0xffffffffu; // all zeros: a card from a tool that doesn't erase to FF
	}

	// A card without ECC (512 bytes a page), as other emulators and tools keep it.
	inline Bytes ConEcc(const Bytes& s)
	{
		Bytes c(s.size() / ForjaMcdRepair::PageData * ForjaMcdRepair::PageRaw, 0);
		for (size_t p = 0; p < s.size() / ForjaMcdRepair::PageData; p++)
		{
			uint8_t* const a = c.data() + p * ForjaMcdRepair::PageRaw;
			std::memcpy(a, s.data() + p * ForjaMcdRepair::PageData, ForjaMcdRepair::PageData);
			for (unsigned k = 0; k < 4; k++)
				ForjaMcdRepair::Ecc(a + k * 128, a + ForjaMcdRepair::PageData + k * 3);
		}
		return c;
	}

	// --- The files that bring one save ---

	// .psu: a card's entries as they are, each file's data after its own, filled up to 1,024 bytes.
	inline Fallo LeerPsu(const Bytes& f, Partida& p)
	{
		Lector l{f.data(), f.size()};
		const uint8_t* const e = l.Toma(Entrada);
		if (!e || (U16(e) & (Existe | EsCarpeta)) != (Existe | EsCarpeta) || !NombreBueno(Nombre(e + 64, NombreMax)))
			return Fallo::NoEsPartida;
		const uint32_t entradas = U32(e + 4);
		if (entradas < 2 || entradas > MaxArchivos + 2)
			return Fallo::NoEsPartida;
		p.carpeta = Nombre(e + 64, NombreMax);
		p.modo = U16(e);
		p.atributos = U32(e + 32);
		std::memcpy(p.creado.data(), e + 8, 8);
		std::memcpy(p.modificado.data(), e + 24, 8);
		for (uint32_t i = 0; i < entradas; i++)
		{
			const uint8_t* const h = l.Toma(Entrada);
			if (!h)
				return Fallo::Danada;
			const std::string nombre = Nombre(h + 64, NombreMax);
			if (nombre == "." || nombre == "..")
				continue;
			if (U16(h) & EsCarpeta)
				return Fallo::Danada;
			const uint32_t largo = U32(h + 4);
			const uint8_t* const datos = l.Toma(largo);
			if (!datos)
				return Fallo::Danada;
			l.Toma(std::min<size_t>((Cluster - largo % Cluster) % Cluster, l.Quedan())); // the last one's filling may be missing
			Archivo a;
			a.nombre = nombre;
			a.modo = U16(h);
			a.atributos = U32(h + 32);
			std::memcpy(a.creado.data(), h + 8, 8);
			std::memcpy(a.modificado.data(), h + 24, 8);
			a.datos.assign(datos, datos + largo);
			p.archivos.push_back(std::move(a));
		}
		return Fallo::Ninguno;
	}

	// LZARI (Haruhiko Okumura, 1989): the .max files' compression. Written from the algorithm: a ring of 4,096 bytes that starts with spaces,
	// matches of 3 to 60, and an adaptive arithmetic coder of 17 bits.
	class Lzari
	{
	public:
		static bool Abrir(const uint8_t* datos, size_t n, size_t salida, Bytes& r)
		{
			Lzari z(datos, n);
			return z.Todo(salida, r);
		}

	private:
		static constexpr int Anillo = 4096, Largo = 60, Umbral = 2, Letras = 256 - Umbral + Largo;
		static constexpr uint32_t Q1 = 1u << 15, Q2 = 2 * Q1, Q3 = 3 * Q1, Q4 = 4 * Q1, MaxCuenta = Q1 - 1;

		Lzari(const uint8_t* datos, size_t n)
			: m_datos(datos)
			, m_n(n)
		{
		}

		int Bit()
		{
			if (m_mascara == 0)
			{
				m_byte = m_en < m_n ? m_datos[m_en] : 0; // past the end, zeros: the coder reads up to 17 bits more than it was given
				m_en++;
				m_mascara = 128;
			}
			const int b = (m_byte & m_mascara) != 0;
			m_mascara >>= 1;
			return b;
		}

		void Estrecha(uint32_t alto, uint32_t bajo, uint32_t total)
		{
			const uint32_t rango = m_alto - m_bajo;
			m_alto = m_bajo + rango * alto / total;
			m_bajo += rango * bajo / total;
			while (true)
			{
				if (m_bajo >= Q2)
				{
					m_valor -= Q2;
					m_bajo -= Q2;
					m_alto -= Q2;
				}
				else if (m_bajo >= Q1 && m_alto <= Q3)
				{
					m_valor -= Q1;
					m_bajo -= Q1;
					m_alto -= Q1;
				}
				else if (m_alto > Q2)
					break;
				m_bajo += m_bajo;
				m_alto += m_alto;
				m_valor = 2 * m_valor + static_cast<uint32_t>(Bit());
			}
		}

		void Sube(int s)
		{
			if (m_suma[0] >= MaxCuenta)
			{
				uint32_t c = 0;
				for (int i = Letras; i > 0; i--)
				{
					m_suma[i] = c;
					c += (m_cuenta[i] = (m_cuenta[i] + 1) >> 1);
				}
				m_suma[0] = c;
			}
			int i = s;
			while (m_cuenta[i] == m_cuenta[i - 1])
				i--;
			if (i < s)
			{
				const int a = m_letra[i], b = m_letra[s];
				m_letra[i] = b;
				m_letra[s] = a;
				m_simbolo[a] = s;
				m_simbolo[b] = i;
			}
			m_cuenta[i]++;
			while (--i >= 0)
				m_suma[i]++;
		}

		bool Todo(size_t salida, Bytes& r)
		{
			m_simbolo.resize(Letras);
			m_letra.resize(Letras + 1);
			m_cuenta.resize(Letras + 1);
			m_suma.resize(Letras + 1);
			m_posicion.resize(Anillo + 1);
			for (int s = Letras; s >= 1; s--)
			{
				m_simbolo[s - 1] = s;
				m_letra[s] = s - 1;
				m_cuenta[s] = 1;
				m_suma[s - 1] = m_suma[s] + 1;
			}
			for (int i = Anillo; i >= 1; i--)
				m_posicion[i - 1] = m_posicion[i] + 10000 / static_cast<uint32_t>(i + 200);
			for (int i = 0; i < 17; i++)
				m_valor = 2 * m_valor + static_cast<uint32_t>(Bit());
			Bytes anillo(Anillo, 0x20);
			int en = Anillo - Largo;
			r.clear();
			r.reserve(salida);
			while (r.size() < salida)
			{
				if (m_en > m_n + 8) // the text ended long ago
					return false;
				uint32_t rango = m_alto - m_bajo;
				uint32_t cuenta = ((m_valor - m_bajo + 1) * m_suma[0] - 1) / rango;
				int i = 1, j = Letras;
				while (i < j)
				{
					const int k = (i + j) / 2;
					if (m_suma[k] > cuenta)
						i = k + 1;
					else
						j = k;
				}
				Estrecha(m_suma[i - 1], m_suma[i], m_suma[0]);
				const int letra = m_letra[i];
				Sube(i);
				if (letra < 256)
				{
					r.push_back(static_cast<uint8_t>(letra));
					anillo[en] = static_cast<uint8_t>(letra);
					en = (en + 1) % Anillo;
					continue;
				}
				rango = m_alto - m_bajo;
				cuenta = ((m_valor - m_bajo + 1) * m_posicion[0] - 1) / rango;
				i = 1;
				j = Anillo;
				while (i < j)
				{
					const int k = (i + j) / 2;
					if (m_posicion[k] > cuenta)
						i = k + 1;
					else
						j = k;
				}
				Estrecha(m_posicion[i - 1], m_posicion[i], m_posicion[0]);
				const int desde = (en - (i - 1) - 1 + Anillo) % Anillo, largo = letra - 255 + Umbral;
				for (int k = 0; k < largo && r.size() < salida; k++)
				{
					const uint8_t c = anillo[(desde + k) % Anillo];
					r.push_back(c);
					anillo[en] = c;
					en = (en + 1) % Anillo;
				}
			}
			return true;
		}

		const uint8_t* m_datos;
		size_t m_n, m_en = 0;
		uint32_t m_byte = 0, m_mascara = 0, m_bajo = 0, m_alto = Q4, m_valor = 0;
		std::vector<int> m_simbolo, m_letra;
		std::vector<uint32_t> m_cuenta, m_suma, m_posicion;
	};

	inline uint32_t Crc32(const uint8_t* a, size_t n, uint32_t crc = 0)
	{
		static const std::array<uint32_t, 256> tabla = [] {
			std::array<uint32_t, 256> t{};
			for (uint32_t i = 0; i < 256; i++)
			{
				uint32_t c = i;
				for (int k = 0; k < 8; k++)
					c = c & 1 ? c >> 1 ^ 0xedb88320u : c >> 1;
				t[i] = c;
			}
			return t;
		}();
		crc = ~crc;
		for (size_t i = 0; i < n; i++)
			crc = crc >> 8 ^ tabla[(crc ^ a[i]) & 0xff];
		return ~crc;
	}

	// .max: a header of 92 bytes (its CRC-32 is the whole file's with that field at 0; some tools leave it at 0) and its files together, LZARI.
	// The compressed size isn't looked at: real saves have it wrong.
	inline Fallo LeerMax(const Bytes& f, Partida& p)
	{
		constexpr size_t Cabecera = 92;
		if (f.size() < 12 || std::memcmp(f.data(), "Ps2PowerSave", 12) != 0)
			return Fallo::NoEsPartida;
		if (f.size() <= Cabecera)
			return Fallo::Danada;
		const uint32_t crc = U32(f.data() + 12), cuantos = U32(f.data() + 84), largo = U32(f.data() + 88);
		static constexpr uint8_t cero[4] = {};
		if (crc != 0 && crc != Crc32(f.data() + 16, f.size() - 16, Crc32(cero, 4, Crc32(f.data(), 12))))
			return Fallo::Danada;
		if (cuantos == 0)
			return Fallo::SinArchivos;
		if (cuantos > MaxArchivos || largo < 36 || largo > MaxPartida + MaxArchivos * 64)
			return Fallo::Danada;
		p.carpeta = Nombre(f.data() + 16, NombreMax);
		Bytes todo;
		if (!Lzari::Abrir(f.data() + Cabecera, f.size() - Cabecera, largo, todo))
			return Fallo::Danada;
		Lector l{todo.data(), todo.size()};
		for (uint32_t i = 0; i < cuantos; i++)
		{
			const uint32_t bytes = l.Toma32();
			const uint8_t* const nombre = l.Toma(NombreMax);
			const uint8_t* const datos = nombre ? l.Toma(bytes) : nullptr;
			if (!datos)
				return Fallo::Danada;
			Archivo a;
			a.nombre = Nombre(nombre, NombreMax);
			a.datos.assign(datos, datos + bytes);
			p.archivos.push_back(std::move(a));
			l.Toma(std::min((16 - (l.en + 8) % 16) % 16, l.Quedan())); // each one starts 8 bytes before a multiple of 16
		}
		return Fallo::Ninguno;
	}

	// .cbs: a header, then its files, zlib and RC4 with a fixed initial state (the CodeBreaker's, the same for everybody).
	// inflar(in, bytes, out) opens a whole zlib stream into out, which comes with the size it must have.
	template <typename Inflar>
	Fallo LeerCbs(const Bytes& f, Partida& p, Inflar inflar)
	{
		static constexpr uint8_t estado[256] = {
			0x5f, 0x1f, 0x85, 0x6f, 0x31, 0xaa, 0x3b, 0x18, 0x21, 0xb9, 0xce, 0x1c, 0x07, 0x4c, 0x9c, 0xb4,
			0x81, 0xb8, 0xef, 0x98, 0x59, 0xae, 0xf9, 0x26, 0xe3, 0x80, 0xa3, 0x29, 0x2d, 0x73, 0x51, 0x62,
			0x7c, 0x64, 0x46, 0xf4, 0x34, 0x1a, 0xf6, 0xe1, 0xba, 0x3a, 0x0d, 0x82, 0x79, 0x0a, 0x5c, 0x16,
			0x71, 0x49, 0x8e, 0xac, 0x8c, 0x9f, 0x35, 0x19, 0x45, 0x94, 0x3f, 0x56, 0x0c, 0x91, 0x00, 0x0b,
			0xd7, 0xb0, 0xdd, 0x39, 0x66, 0xa1, 0x76, 0x52, 0x13, 0x57, 0xf3, 0xbb, 0x4e, 0xe5, 0xdc, 0xf0,
			0x65, 0x84, 0xb2, 0xd6, 0xdf, 0x15, 0x3c, 0x63, 0x1d, 0x89, 0x14, 0xbd, 0xd2, 0x36, 0xfe, 0xb1,
			0xca, 0x8b, 0xa4, 0xc6, 0x9e, 0x67, 0x47, 0x37, 0x42, 0x6d, 0x6a, 0x03, 0x92, 0x70, 0x05, 0x7d,
			0x96, 0x2f, 0x40, 0x90, 0xc4, 0xf1, 0x3e, 0x3d, 0x01, 0xf7, 0x68, 0x1e, 0xc3, 0xfc, 0x72, 0xb5,
			0x54, 0xcf, 0xe7, 0x41, 0xe4, 0x4d, 0x83, 0x55, 0x12, 0x22, 0x09, 0x78, 0xfa, 0xde, 0xa7, 0x06,
			0x08, 0x23, 0xbf, 0x0f, 0xcc, 0xc1, 0x97, 0x61, 0xc5, 0x4a, 0xe6, 0xa0, 0x11, 0xc2, 0xea, 0x74,
			0x02, 0x87, 0xd5, 0xd1, 0x9d, 0xb7, 0x7e, 0x38, 0x60, 0x53, 0x95, 0x8d, 0x25, 0x77, 0x10, 0x5e,
			0x9b, 0x7f, 0xd8, 0x6e, 0xda, 0xa2, 0x2e, 0x20, 0x4f, 0xcd, 0x8f, 0xcb, 0xbe, 0x5a, 0xe0, 0xed,
			0x2c, 0x9a, 0xd4, 0xe2, 0xaf, 0xd0, 0xa9, 0xe8, 0xad, 0x7a, 0xbc, 0xa8, 0xf2, 0xee, 0xeb, 0xf5,
			0xa6, 0x99, 0x28, 0x24, 0x6c, 0x2b, 0x75, 0x5d, 0xf8, 0xd3, 0x86, 0x17, 0xfb, 0xc0, 0x7b, 0xb3,
			0x58, 0xdb, 0xc7, 0x4b, 0xff, 0x04, 0x50, 0xe9, 0x88, 0x69, 0xc9, 0x2a, 0xab, 0xfd, 0x5b, 0x1b,
			0x8a, 0xd9, 0xec, 0x27, 0x44, 0x0e, 0x33, 0xc8, 0x6b, 0x93, 0x32, 0x48, 0xb6, 0x30, 0x43, 0xa5,
		};
		if (f.size() < 4 || std::memcmp(f.data(), "CFU\0", 4) != 0)
			return Fallo::NoEsPartida;
		if (f.size() < 124)
			return Fallo::Danada;
		const uint32_t cabecera = U32(f.data() + 8), largo = U32(f.data() + 12);
		if (cabecera < 124 || cabecera >= f.size() || largo < 64 || largo > MaxPartida + MaxArchivos * 64)
			return Fallo::Danada;
		p.carpeta = Nombre(f.data() + 20, NombreMax);
		std::memcpy(p.creado.data(), f.data() + 52, 8);
		std::memcpy(p.modificado.data(), f.data() + 60, 8);
		for (const size_t donde : {size_t{72}, size_t{76}}) // the two readers there are don't agree on where it is
			if ((U16(f.data() + donde) & (Existe | EsCarpeta | EsArchivo)) == (Existe | EsCarpeta))
				p.modo = U16(f.data() + donde);
		Bytes cuerpo(f.begin() + cabecera, f.end());
		uint8_t s[256];
		std::memcpy(s, estado, sizeof(s));
		uint8_t j = 0;
		for (size_t k = 0; k < cuerpo.size(); k++)
		{
			const uint8_t i = static_cast<uint8_t>(k + 1);
			j = static_cast<uint8_t>(j + s[i]);
			std::swap(s[i], s[j]);
			cuerpo[k] ^= s[static_cast<uint8_t>(s[i] + s[j])];
		}
		Bytes todo(largo);
		if (!inflar(cuerpo.data(), cuerpo.size(), todo))
			return Fallo::Danada;
		Lector l{todo.data(), todo.size()};
		while (l.Quedan() >= 64)
		{
			const uint8_t* const h = l.Toma(64);
			const uint32_t bytes = U32(h + 16);
			const uint8_t* const datos = l.Toma(bytes);
			if (!datos || p.archivos.size() == MaxArchivos)
				return Fallo::Danada;
			Archivo a;
			a.nombre = Nombre(h + 32, NombreMax);
			a.modo = U16(h + 20);
			std::memcpy(a.creado.data(), h, 8);
			std::memcpy(a.modificado.data(), h + 8, 8);
			a.datos.assign(datos, datos + bytes);
			p.archivos.push_back(std::move(a));
		}
		return Fallo::Ninguno;
	}

	// .sps and .xps: three texts, and then a descriptor (250 bytes, it says so itself) before each thing, the folder's first. The modes have
	// their two bytes the other way round. The sum at the end isn't looked at: there was no real file to check it with.
	inline Fallo LeerSps(const Bytes& f, Partida& p)
	{
		constexpr size_t Descriptor = 98; // what is known of it
		if (f.size() < 21 || std::memcmp(f.data() + 4, "SharkPortSave", 13) != 0)
			return Fallo::NoEsPartida;
		Lector l{f.data(), f.size(), 21};
		for (int i = 0; i < 3; i++)
			l.Toma(l.Toma32());
		l.Toma32(); // the size of what follows
		const auto toma = [&l]() -> const uint8_t* {
			const uint8_t* const h = l.Toma(Descriptor);
			if (!h || U16(h) < Descriptor || !l.Toma(U16(h) - Descriptor))
				return nullptr;
			return h;
		};
		const auto modo = [](const uint8_t* h) { return static_cast<uint16_t>(h[78] << 8 | h[79]); };
		const uint8_t* const e = toma();
		if (!e || !(modo(e) & EsCarpeta) || U32(e + 66) < 2 || U32(e + 66) > MaxArchivos + 2)
			return Fallo::Danada;
		p.carpeta = Nombre(e + 2, NombreMax);
		p.modo = modo(e);
		std::memcpy(p.creado.data(), e + 82, 8);
		std::memcpy(p.modificado.data(), e + 90, 8);
		for (uint32_t i = 2; i < U32(e + 66); i++)
		{
			const uint8_t* const h = toma();
			const uint8_t* const datos = h ? l.Toma(U32(h + 66)) : nullptr;
			if (!datos || (modo(h) & EsCarpeta))
				return Fallo::Danada;
			Archivo a;
			a.nombre = Nombre(h + 2, NombreMax);
			a.modo = modo(h);
			std::memcpy(a.creado.data(), h + 82, 8);
			std::memcpy(a.modificado.data(), h + 90, 8);
			a.datos.assign(datos, datos + U32(h + 66));
			p.archivos.push_back(std::move(a));
		}
		return Fallo::Ninguno;
	}

	// .psv, a PS3's: the folder at 0x68, its files' descriptors from 0xA0 and where in the file each one is. Its signature isn't looked at.
	inline Fallo LeerPsv(const Bytes& f, Partida& p)
	{
		if (f.size() < 0xa0 || std::memcmp(f.data(), "\0VSP", 4) != 0)
			return Fallo::NoEsPartida;
		if (U32(f.data() + 0x3c) == 1)
			return Fallo::EsDePs1;
		// The header's count: the folder's own length (0x78) may count the files deleted from it too.
		const uint32_t cuantos = U32(f.data() + 0x64) != 0 ? U32(f.data() + 0x64) : U32(f.data() + 0x78) - 2;
		if (U32(f.data() + 0x3c) != 2 || cuantos == 0 || cuantos > MaxArchivos)
			return Fallo::Danada;
		std::memcpy(p.creado.data(), f.data() + 0x68, 8);
		std::memcpy(p.modificado.data(), f.data() + 0x70, 8);
		p.modo = U16(f.data() + 0x7c);
		p.carpeta = Nombre(f.data() + 0x80, NombreMax);
		Lector l{f.data(), f.size(), 0xa0};
		size_t suma = 0;
		for (uint32_t i = 0; i < cuantos; i++)
		{
			const uint8_t* const h = l.Toma(60);
			if (!h)
				return Fallo::Danada;
			const uint32_t bytes = U32(h + 16), donde = U32(h + 56);
			if (donde > f.size() || bytes > f.size() - donde || (suma += bytes) > MaxPartida)
				return Fallo::Danada;
			Archivo a;
			std::memcpy(a.creado.data(), h, 8);
			std::memcpy(a.modificado.data(), h + 8, 8);
			a.modo = U16(h + 20);
			a.nombre = Nombre(h + 24, NombreMax);
			a.datos.assign(f.begin() + donde, f.begin() + donde + bytes);
			p.archivos.push_back(std::move(a));
		}
		return Fallo::Ninguno;
	}

	// What a file has, whatever its name says: one save, or a card's (es_tarjeta) without the folders with nothing in them.
	template <typename Inflar>
	Fallo Leer(Bytes f, std::vector<Partida>& partidas, bool& es_tarjeta, Inflar inflar)
	{
		partidas.clear();
		es_tarjeta = false;
		if (f.size() >= 28 && std::memcmp(f.data(), "Sony PS2 Memory Card Format ", 28) == 0)
		{
			es_tarjeta = true;
			Tarjeta t;
			if (f.size() % ForjaMcdRepair::PageRaw != 0)
			{
				if (f.size() % ForjaMcdRepair::PageData != 0)
					return Fallo::Danada;
				f = ConEcc(f);
			}
			if (!t.Abrir(std::move(f), true))
				return Fallo::Danada;
			for (Partida& p : t.Partidas(true))
				if (Revisar(p) == Fallo::Ninguno)
					partidas.push_back(std::move(p));
			return !partidas.empty() ? Fallo::Ninguno : t.Saltadas() ? Fallo::Danada : Fallo::SinArchivos;
		}
		if ((f.size() == ForjaMcdFormat::TamanoPs1 && f[0] == 'M' && f[1] == 'C') || (f.size() > 128 && f.size() % 8192 == 128 && f[0] == 0x51))
			return Fallo::EsDePs1; // a card, or a save with its frame (.mcs)
		Partida p;
		Fallo r = LeerMax(f, p);
		if (r == Fallo::NoEsPartida)
			r = LeerCbs(f, p, inflar);
		if (r == Fallo::NoEsPartida)
			r = LeerSps(f, p);
		if (r == Fallo::NoEsPartida)
			r = LeerPsv(f, p);
		if (r == Fallo::NoEsPartida)
			r = LeerPsu(f, p);
		if (r == Fallo::Ninguno)
			r = Revisar(p);
		if (r == Fallo::Ninguno)
			partidas.push_back(std::move(p));
		return r;
	}

	// --- What the player reads ---

	// The game's serial in a folder's name: "BASLUS-21978DBZT4" is SLUS-21978. Empty if there is none.
	inline std::string Serie(const std::string& carpeta)
	{
		if (carpeta.size() < 12 || carpeta[0] != 'B' || carpeta[6] != '-')
			return {};
		for (size_t i = 2; i < 12; i++)
			if (i < 6 ? carpeta[i] < 'A' || carpeta[i] > 'Z' : i > 6 && (carpeta[i] < '0' || carpeta[i] > '9'))
				return {};
		return carpeta.substr(2, 10);
	}

	// The save's title, from its icon.sys: Shift-JIS, nearly always with the wide Latin letters. Empty if it has something else (Japanese).
	inline std::string Titulo(const Partida& p)
	{
		for (const Archivo& a : p.archivos)
		{
			if (a.nombre != "icon.sys" || a.datos.size() < 260 || std::memcmp(a.datos.data(), "PS2D", 4) != 0)
				continue;
			const size_t corte = U16(a.datos.data() + 6);
			const uint8_t* const t = a.datos.data() + 192;
			std::string r;
			for (size_t i = 0; i < 68 && t[i]; i++)
			{
				if (i == corte && i && !r.empty() && r.back() != ' ')
					r += ' ';
				if (t[i] < 0x80)
				{
					if (t[i] >= 0x20 && t[i] < 0x7f)
						r += static_cast<char>(t[i]);
					continue;
				}
				if (i + 1 >= 68)
					return {};
				const uint8_t c = t[i++], d = t[i];
				static constexpr std::pair<uint8_t, char> signos[] = {{0x40, ' '}, {0x43, ','}, {0x44, '.'}, {0x45, '-'}, {0x46, ':'}, {0x47, ';'},
					{0x48, '?'}, {0x49, '!'}, {0x51, '_'}, {0x5b, '-'}, {0x5c, '-'}, {0x5d, '-'}, {0x5e, '/'}, {0x60, '~'}, {0x65, '\''}, {0x66, '\''},
					{0x67, '"'}, {0x68, '"'}, {0x69, '('}, {0x6a, ')'}, {0x6d, '['}, {0x6e, ']'}, {0x7b, '+'}, {0x7c, '-'}, {0x81, '='}, {0x90, '$'},
					{0x93, '%'}, {0x94, '#'}, {0x95, '&'}, {0x96, '*'}, {0x97, '@'}};
				if (c == 0x82 && d >= 0x4f && d <= 0x58)
					r += static_cast<char>('0' + d - 0x4f);
				else if (c == 0x82 && d >= 0x60 && d <= 0x79)
					r += static_cast<char>('A' + d - 0x60);
				else if (c == 0x82 && d >= 0x81 && d <= 0x9a)
					r += static_cast<char>('a' + d - 0x81);
				else
				{
					const auto* const s = c == 0x81 ? std::find_if(std::begin(signos), std::end(signos), [d](const auto& x) { return x.first == d; }) :
													  std::end(signos);
					if (s == std::end(signos))
						return {};
					r += s->second;
				}
			}
			while (!r.empty() && r.back() == ' ')
				r.pop_back();
			return r;
		}
		return {};
	}

	// The card with the save in it, already checked, in salida. An empty or blank card is formatted. ahora: for the files that bring no date.
	inline Fallo Importar(Bytes tarjeta, Partida p, bool reemplazar, const Fecha& ahora, Bytes& salida)
	{
		if (const Fallo r = Revisar(p); r != Fallo::Ninguno)
			return r;
		const auto fecha = [&ahora](Fecha& f) {
			if (std::all_of(f.begin(), f.end(), [](uint8_t b) { return b == 0; }))
				f = ahora;
		};
		fecha(p.creado);
		fecha(p.modificado);
		for (Archivo& a : p.archivos)
		{
			fecha(a.creado);
			fecha(a.modificado);
		}
		if (tarjeta.empty() || (tarjeta.size() == ForjaMcdFormat::Tamano8 && ForjaMcdFormat::EnBlanco(tarjeta)))
			tarjeta = ForjaMcdFormat::Ps2();
		// What the emulator does when it opens it.
		if (!ForjaMcdRepair::Repair(tarjeta.data(), tarjeta.size(), [](uint32_t, uint32_t) {}).looked)
			return Fallo::TarjetaRara;
		if (AMedias(tarjeta))
			return Fallo::AMedias;
		Tarjeta t;
		if (!t.Abrir(std::move(tarjeta)))
			return Fallo::TarjetaRara;
		std::vector<Partida> antes = t.Partidas(true);
		if (const Fallo r = t.Meter(p, reemplazar); r != Fallo::Ninguno)
			return r;
		t.Sellar();
		// Again from the bytes that will go to the file: every other save as it was, and this one as it came.
		Bytes nueva = t.Imagen();
		Tarjeta otra;
		if (!otra.Abrir(nueva))
			return Fallo::NoCuadra;
		std::vector<Partida> ahora_hay = otra.Partidas(true);
		const auto suya = [&p](const Partida& x) { return x.carpeta == p.carpeta; };
		const auto puesta = std::find_if(ahora_hay.begin(), ahora_hay.end(), suya);
		if (puesta == ahora_hay.end() || !(*puesta == p))
			return Fallo::NoCuadra;
		ahora_hay.erase(puesta);
		std::erase_if(antes, suya);
		if (antes != ahora_hay)
			return Fallo::NoCuadra;
		const ForjaMcdRepair::Result sumas = ForjaMcdRepair::Repair(nueva.data(), nueva.size(), [](uint32_t, uint32_t) {});
		if (!sumas.looked || sumas.erased || sumas.ecc_fixed)
			return Fallo::NoCuadra;
		salida = std::move(nueva);
		return Fallo::Ninguno;
	}
} // namespace ForjaPartidas
