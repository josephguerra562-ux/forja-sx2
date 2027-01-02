// SPDX-License-Identifier: GPL-3.0+
// Forja SX2 (650 in the app): see ForjaEnvio.h.
//   LISTA  host->guest  the delivery's number and each piece's Ficha; until the guest says that it has it
//   TROZO  host->guest  the delivery, the datagram's number, the host's clock, which block, and the block
//   TENGO  guest->host  the first block missing and a map of the 1024 from there; and of the datagrams: the last one, how many, and when
#include "ForjaEnvio.h"

#include "ForjaLanClave.h"

#include <zstd.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>

namespace ForjaEnvio
{
	namespace
	{
		constexpr uint32_t kMapa = 1024; // blocks: 1.2 MB on the way at most
		constexpr uint32_t kRefs = 8; // datagrams that can get there before one that left earlier
		constexpr double kMinimo = 16; // datagrams a second: 150 kbps
		constexpr double kMaximo = 12000; // 115 Mbps

		enum Clase : uint8_t
		{
			LISTA = 1,
			TROZO,
			TENGO,
		};
#pragma pack(push, 1)
		struct CabezaLista
		{
			uint8_t clase;
			uint32_t tanda;
			uint8_t cuantas;
		};
		struct UnaFicha
		{
			uint8_t tipo;
			char nombre[32];
			uint32_t entera, viaja;
			uint8_t suma[16];
		};
		struct CabezaTrozo
		{
			uint8_t clase;
			uint32_t tanda, numero, t, bloque;
		};
		struct CuerpoTengo
		{
			uint8_t clase;
			uint32_t tanda;
			uint8_t lista;
			uint32_t primero, mayor, recibidos, t, demora, su_t; // mayor: the highest datagram's number; t: its clock's; su_t: this one's, when it came
			uint8_t mapa[kMapa / 8];
		};
#pragma pack(pop)
		static_assert(sizeof(CabezaLista) + kPiezas * sizeof(UnaFicha) <= kCuerpo && sizeof(CabezaTrozo) + kTrozo <= kCuerpo);

		uint32_t Bloques(size_t bytes) { return static_cast<uint32_t>((bytes + kTrozo - 1) / kTrozo); }

		bool Cabe(size_t bytes) // a vector that doesn't fit closes the app
		{
			void* const p = std::malloc(bytes);
			std::free(p);
			return p != nullptr;
		}

		void Suma(const void* datos, size_t n, uint8_t suma[16])
		{
			ForjaLanClave::Sha256 s;
			s.Add(datos, n);
			std::memcpy(suma, s.End().data(), 16);
		}

		void Nombre(char (&a)[32], const char* de, size_t n)
		{
			std::memset(a, 0, sizeof(a));
			size_t k = 0;
			for (size_t i = 0; i < n && de[i] && k < sizeof(a) - 1; i++)
			{
				const char c = de[i];
				const bool vale = (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (k && (c == ' ' || c == '.' || c == '-' || c == '_'));
				if (vale)
					a[k++] = c;
			}
		}
	} // namespace

	size_t Tope(Tipo tipo)
	{
		switch (tipo)
		{
			case Tipo::Tarjeta: return 72u << 20; // one of 64 MB with its ECC
			case Tipo::Estado: return 160u << 20;
			default: return 0;
		}
	}

	std::shared_ptr<const Paquete> Prepara(const std::vector<Pieza>& piezas)
	{
		size_t todo = 0;
		if (piezas.empty() || piezas.size() > kPiezas)
			return nullptr;
		for (const Pieza& p : piezas)
		{
			if (p.datos.empty() || p.datos.size() > Tope(p.tipo))
				return nullptr;
			todo += p.datos.size();
		}
		if (todo > kTodo)
			return nullptr;
		auto paquete = std::make_shared<Paquete>();
		for (const Pieza& p : piezas)
		{
			Ficha f;
			f.tipo = static_cast<uint8_t>(p.tipo);
			Nombre(f.nombre, p.nombre.data(), p.nombre.size());
			f.entera = static_cast<uint32_t>(p.datos.size());
			Suma(p.datos.data(), p.datos.size(), f.suma);
			const size_t antes = paquete->bytes.size(), sitio = ZSTD_compressBound(p.datos.size());
			if (!Cabe(antes + sitio))
				return nullptr;
			paquete->bytes.resize(antes + sitio);
			const size_t n = ZSTD_compress(paquete->bytes.data() + antes, sitio, p.datos.data(), p.datos.size(), 3);
			if (ZSTD_isError(n))
				return nullptr;
			paquete->bytes.resize(antes + n);
			f.viaja = static_cast<uint32_t>(n);
			paquete->fichas.push_back(f);
		}
		paquete->bytes.shrink_to_fit();
		return paquete;
	}

	bool Abre(Paquete&& paquete, std::vector<Pieza>& piezas)
	{
		const Paquete p = std::move(paquete);
		piezas.clear();
		size_t en = 0;
		for (const Ficha& f : p.fichas)
		{
			Pieza una;
			una.tipo = static_cast<Tipo>(f.tipo);
			una.nombre = f.nombre;
			uint8_t suma[16];
			// The sizes were looked at in Lista. What it expands to is only written up to what it said, whatever is inside.
			if (en + f.viaja > p.bytes.size() || f.entera == 0 || f.entera > Tope(una.tipo) || !Cabe(f.entera))
				return piezas.clear(), false;
			una.datos.resize(f.entera);
			const size_t n = ZSTD_decompress(una.datos.data(), una.datos.size(), p.bytes.data() + en, f.viaja);
			if (ZSTD_isError(n) || n != f.entera)
				return piezas.clear(), false;
			Suma(una.datos.data(), una.datos.size(), suma);
			if (std::memcmp(suma, f.suma, sizeof(suma)) != 0)
				return piezas.clear(), false;
			en += f.viaja;
			piezas.push_back(std::move(una));
		}
		return !piezas.empty();
	}

	// ---- The host's

	Emisor::Emisor(std::shared_ptr<const Paquete> paquete, uint32_t numero, int ping_ms)
		: m_paquete(std::move(paquete)), m_tanda(numero), m_bloques(Bloques(m_paquete->bytes.size()))
	{
		m_numero.assign(m_bloques, 0);
		m_cuando.assign(m_bloques, 0);
		m_tiene.assign(m_bloques, 0);
		m_ida_vuelta = std::clamp(ping_ms < 0 ? 80 : ping_ms, 5, 400); // the room's, until this one measures its own
	}

	double Emisor::Ritmo() const
	{
		static constexpr double pasos[8] = {1.2, 0.7, 0.94, 0.94, 0.94, 0.94, 0.94, 0.94};
		if (m_tasa <= 0) // nothing measured yet: sixteen, the first time around
			return std::max(kMinimo, 16000.0 / std::max(m_ida_vuelta, 20.0));
		double por = m_fase == Fase::Arranque ? 2.0 : m_fase == Fase::Vacia ? 0.5 : pasos[m_paso];
		// Later than usual, or more lost than a wifi loses: there's a queue, this one's or of the one for another guest in the same uplink. Not in the
		// step that tries more: it's the one that finds the way free again.
		if (m_fase == Fase::Crucero && m_paso != 0 && (m_ida_vuelta > m_minima + std::max({30.0, m_minima * 0.4, m_salta * 3}) || m_perdida > 0.08))
			por = 0.7;
		return std::clamp(m_tasa * por, kMinimo, kMaximo);
	}

	uint32_t Emisor::KBs() const { return m_kb; }

	void Emisor::Mide(uint32_t su_t, uint32_t recibidos, uint64_t ahora)
	{
		// How many got there between two moments of the guest's clock, far enough from each other: a wifi hands them over in handfuls.
		const Muestra esta = {su_t, recibidos};
		const double hueco = std::max(m_minima, 40.0) * 1000;
		double tasa = 0;
		for (uint32_t k = 1; k <= std::min(m_cuantas, 63u); k++)
		{
			const Muestra& otra = m_muestras[(m_cuantas - k) % 64];
			const double pasaron = static_cast<double>(static_cast<uint32_t>(su_t - otra.t));
			if (pasaron < hueco)
				continue;
			if (pasaron < hueco * 3 + 100000)
				tasa = (recibidos - otra.n) * 1e6 / pasaron;
			break;
		}
		m_muestras[m_cuantas++ % 64] = esta;
		if (tasa > 0)
		{
			while (!m_tasas.empty() && m_tasas.back().v <= tasa)
				m_tasas.pop_back();
			m_tasas.push_back({ahora, tasa});
		}
		const uint64_t vale = static_cast<uint64_t>(std::max(m_minima * 10, 1500.0) * 1000);
		while (m_tasas.size() > 1 && ahora - m_tasas.front().en > vale)
			m_tasas.erase(m_tasas.begin());
		if (!m_tasas.empty())
			m_tasa = m_tasas.front().v;

		if (m_fase == Fase::Arranque && m_mayor >= m_ronda) // once around
		{
			m_ronda = m_enviados;
			if (m_tasa > m_tasa_ronda * 1.25)
				m_tasa_ronda = m_tasa, m_igual = 0;
			else if (m_tasa > 0)
				m_igual++;
		}
		const double en_camino = m_enviados - m_mayor, caben = m_tasa * m_minima / 1000;
		if (m_fase == Fase::Arranque && m_tasa > 0 && (m_igual >= 3 || m_ida_vuelta > m_minima + 80))
			m_fase = Fase::Vacia, m_paso_en = ahora;
		if (m_fase == Fase::Vacia && (en_camino <= caben + 4 || ahora - m_paso_en > 2000000))
			m_fase = Fase::Crucero, m_paso = 2, m_paso_en = ahora;
	}

	void Emisor::Repasa(uint64_t ahora)
	{
		const uint32_t t = static_cast<uint32_t>(ahora / 1000);
		const uint32_t pronto = static_cast<uint32_t>(m_ida_vuelta + 10), tarde = static_cast<uint32_t>(m_ida_vuelta * 2 + 80);
		const uint32_t hasta = std::min(m_nuevo, m_primero + kMapa);
		m_perdidos.clear();
		for (uint32_t b = hasta; b-- > m_primero;) // the first ones at the end: they go out first
		{
			if (m_tiene[b])
				continue;
			const uint32_t hace = t - m_cuando[b];
			if (m_numero[b] == 0 || (m_mayor > m_numero[b] + kRefs && hace >= pronto) || hace >= tarde)
			{
				m_numero[b] = 0;
				m_perdidos.push_back(b);
			}
		}
	}

	void Emisor::Recibe(const uint8_t* cuerpo, size_t n, uint64_t ahora)
	{
		CuerpoTengo c;
		if (n < sizeof(c) || cuerpo[0] != TENGO)
			return;
		std::memcpy(&c, cuerpo, sizeof(c));
		// An old one, another delivery's, or one that says that it has what never left.
		if (c.tanda != m_tanda || c.primero > m_nuevo || c.mayor > m_enviados || c.recibidos > c.mayor || c.mayor < m_mayor || c.recibidos < m_recibidos)
			return;
		m_oido = ahora;
		m_lista |= c.lista != 0;
		if (!m_lista)
			return;
		const auto Suyo = [this](uint32_t b) {
			m_suyos += !m_tiene[b];
			m_tiene[b] = 1;
		};
		for (uint32_t b = m_primero; b < c.primero; b++)
			Suyo(b);
		for (uint32_t i = 0; i < kMapa; i++)
			if ((c.mapa[i / 8] >> (i % 8) & 1) && c.primero + i < m_nuevo)
				Suyo(c.primero + i);
		while (m_primero < m_bloques && m_tiene[m_primero])
			m_primero++;
		if (c.mayor > m_mayor)
		{
			const double tardo = static_cast<double>(static_cast<uint32_t>(static_cast<uint32_t>(ahora) - c.t - c.demora)) / 1000;
			if (tardo < 10000)
			{
				m_salta = m_minima > 0 ? m_salta + (std::abs(tardo - m_antes) - m_salta) * 0.1 : 0;
				m_antes = tardo;
				m_ida_vuelta = m_minima > 0 ? m_ida_vuelta + (tardo - m_ida_vuelta) * 0.2 : tardo;
				if (m_minima <= 0 || tardo <= m_minima || ahora - m_minima_en > 30000000)
					m_minima = std::max(tardo, 1.0), m_minima_en = ahora;
			}
			m_perdida += (1.0 - std::min(1.0, static_cast<double>(c.recibidos - m_recibidos) / (c.mayor - m_mayor)) - m_perdida) *
			             std::min(1.0, (c.mayor - m_mayor) / 100.0);
			m_mayor = c.mayor;
			m_recibidos = c.recibidos;
			Mide(c.su_t, c.recibidos, ahora);
		}
		Repasa(ahora);
	}

	uint32_t Emisor::Turno(uint64_t ahora, const Suelta& suelta)
	{
		uint8_t d[kCuerpo];
		if (m_turno == 0)
			m_turno = m_oido = m_kb_en = ahora;
		if (!m_lista)
		{
			if (m_lista_en == 0 || ahora - m_lista_en >= 200000)
			{
				m_lista_en = ahora;
				const CabezaLista c = {LISTA, m_tanda, static_cast<uint8_t>(m_paquete->fichas.size())};
				std::memcpy(d, &c, sizeof(c));
				size_t n = sizeof(c);
				for (const Ficha& f : m_paquete->fichas)
				{
					UnaFicha u = {f.tipo, {}, f.entera, f.viaja, {}};
					std::memcpy(u.nombre, f.nombre, sizeof(u.nombre));
					std::memcpy(u.suma, f.suma, sizeof(u.suma));
					std::memcpy(d + n, &u, sizeof(u));
					n += sizeof(u);
				}
				suelta(d, n);
			}
			m_turno = m_oido = ahora;
			return 10000;
		}
		if (Entero())
			return 100000;
		if (ahora - m_kb_en >= 1000000)
		{
			m_kb = static_cast<uint32_t>((m_suyos - m_kb_antes) * (kTrozo / 1024.0) * 1e6 / static_cast<double>(ahora - m_kb_en));
			m_kb_antes = m_suyos, m_kb_en = ahora;
		}
		// Nothing heard for a while with some on the way: they're lost, and it begins again slowly.
		if (m_enviados > m_mayor && ahora - m_oido > static_cast<uint64_t>(std::max(m_ida_vuelta * 4, 500.0) * 1000))
		{
			m_oido = ahora;
			m_mayor = m_enviados;
			for (Tasa& t : m_tasas)
				t.v /= 2;
			m_tasa /= 2;
			m_fase = Fase::Arranque, m_tasa_ronda = m_tasa, m_igual = 0, m_ronda = m_enviados + 1;
			Repasa(ahora);
		}
		if (m_fase == Fase::Crucero && ahora - m_paso_en >= static_cast<uint64_t>(std::max(m_minima, 40.0) * 1000))
			m_paso = (m_paso + 1) % 8, m_paso_en = ahora;
		const double ritmo = Ritmo();
		// What goes out at once is never more than what a slow uplink takes in a moment; nor is more on its way than what fits in it.
		m_ficha = std::min(m_ficha + ritmo * static_cast<double>(ahora - m_turno) / 1e6, std::max(2.0, ritmo * 0.012));
		m_turno = ahora;
		const double caben = m_tasa <= 0 ? 16 : m_tasa * (m_minima * 2 + 60) / 1000 + 8;
		while (m_ficha >= 1 && m_enviados - m_mayor < caben)
		{
			uint32_t b;
			if (!m_perdidos.empty())
			{
				b = m_perdidos.back();
				m_perdidos.pop_back();
				if (m_tiene[b])
					continue;
				m_repetidos++;
			}
			else if (m_nuevo < m_bloques && m_nuevo < m_primero + kMapa)
				b = m_nuevo++;
			else
				break;
			const size_t desde = static_cast<size_t>(b) * kTrozo, cuantos = std::min(kTrozo, m_paquete->bytes.size() - desde);
			m_enviados++;
			m_numero[b] = m_enviados;
			m_cuando[b] = static_cast<uint32_t>(ahora / 1000);
			const CabezaTrozo c = {TROZO, m_tanda, m_enviados, static_cast<uint32_t>(ahora), b};
			std::memcpy(d, &c, sizeof(c));
			std::memcpy(d + sizeof(c), m_paquete->bytes.data() + desde, cuantos);
			suelta(d, sizeof(c) + cuantos);
			m_ficha -= 1;
		}
		return static_cast<uint32_t>(std::clamp(1e6 / ritmo, 1000.0, 5000.0));
	}

	// ---- The guest's

	Receptor::Receptor(uint32_t numero, uint32_t tipos)
		: m_tanda(numero), m_tipos(tipos)
	{
	}

	void Receptor::Lista(const uint8_t* cuerpo, size_t n)
	{
		CabezaLista c;
		if (n < sizeof(c))
			return;
		std::memcpy(&c, cuerpo, sizeof(c));
		if (c.tanda != m_tanda)
			return;
		m_nuevo = true;
		if (!m_paquete.fichas.empty() || m_rechazado) // the first one is the one that counts
			return;
		if (c.cuantas == 0 || c.cuantas > kPiezas || n < sizeof(c) + c.cuantas * sizeof(UnaFicha))
		{
			m_rechazado = true;
			return;
		}
		size_t entera = 0, viaja = 0;
		std::vector<Ficha> fichas;
		for (size_t i = 0; i < c.cuantas; i++)
		{
			UnaFicha u;
			std::memcpy(&u, cuerpo + sizeof(c) + i * sizeof(u), sizeof(u));
			const size_t tope = u.tipo < 32 && (m_tipos & (1u << u.tipo)) ? Tope(static_cast<Tipo>(u.tipo)) : 0;
			// zstd never makes something longer than this: more would only be to take memory up.
			if (u.entera == 0 || u.entera > tope || u.viaja == 0 || u.viaja > ZSTD_compressBound(u.entera))
			{
				m_rechazado = true;
				return;
			}
			entera += u.entera;
			viaja += u.viaja;
			Ficha f;
			f.tipo = u.tipo;
			Nombre(f.nombre, u.nombre, sizeof(u.nombre));
			f.entera = u.entera, f.viaja = u.viaja;
			std::memcpy(f.suma, u.suma, sizeof(f.suma));
			fichas.push_back(f);
		}
		if (entera > kTodo || !Cabe(viaja + entera))
		{
			m_rechazado = true;
			return;
		}
		m_paquete.fichas = std::move(fichas);
		m_paquete.bytes.resize(viaja);
		m_viaja = viaja;
		m_bloques = Bloques(viaja);
		m_tiene.assign(m_bloques, 0);
	}

	void Receptor::Recibe(const uint8_t* cuerpo, size_t n, uint64_t ahora)
	{
		if (n == 0)
			return;
		if (cuerpo[0] == LISTA)
			return Lista(cuerpo, n);
		CabezaTrozo c;
		if (cuerpo[0] != TROZO || n <= sizeof(c) || m_paquete.fichas.empty())
			return;
		std::memcpy(&c, cuerpo, sizeof(c));
		if (c.tanda != m_tanda || c.bloque >= m_bloques || c.numero == 0)
			return;
		const size_t desde = static_cast<size_t>(c.bloque) * kTrozo;
		if (n - sizeof(c) != std::min(kTrozo, m_viaja - desde))
			return;
		m_nuevo = true;
		m_sin_decir++;
		m_recibidos++;
		if (c.numero > m_mayor)
		{
			m_mayor = c.numero;
			m_t = c.t;
			m_t_en = ahora;
		}
		m_recibidos = std::min(m_recibidos, m_mayor);
		m_mio = static_cast<uint32_t>(ahora);
		if (m_tiene[c.bloque])
			return;
		std::memcpy(m_paquete.bytes.data() + desde, cuerpo + sizeof(c), n - sizeof(c));
		m_tiene[c.bloque] = 1;
		m_tengo++;
		while (m_primero < m_bloques && m_tiene[m_primero])
			m_primero++;
	}

	void Receptor::Turno(uint64_t ahora, const Suelta& suelta)
	{
		if (m_paquete.fichas.empty())
			return;
		const uint64_t hace = ahora - m_dicho;
		if (!(m_nuevo && (hace >= 20000 || m_sin_decir >= 64 || Entero())) && !(hace >= 100000 && !Entero()))
			return;
		m_dicho = ahora;
		m_nuevo = false;
		m_sin_decir = 0;
		CuerpoTengo c = {};
		c.clase = TENGO;
		c.tanda = m_tanda;
		c.lista = 1;
		c.primero = m_primero;
		c.mayor = m_mayor;
		c.recibidos = m_recibidos;
		c.t = m_t;
		c.demora = static_cast<uint32_t>(ahora - m_t_en);
		c.su_t = m_mio;
		for (uint32_t i = 0; i < kMapa && m_primero + i < m_bloques; i++)
			if (m_tiene[m_primero + i])
				c.mapa[i / 8] |= static_cast<uint8_t>(1 << (i % 8));
		suelta(reinterpret_cast<const uint8_t*>(&c), sizeof(c));
	}

	Paquete Receptor::Toma()
	{
		Paquete p;
		if (Entero())
		{
			p.fichas = m_paquete.fichas; // they stay: they say that it's whole
			p.bytes = std::move(m_paquete.bytes);
			m_paquete.bytes.clear();
		}
		return p;
	}
} // namespace ForjaEnvio
