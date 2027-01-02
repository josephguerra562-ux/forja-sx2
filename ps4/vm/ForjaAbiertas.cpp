// SPDX-License-Identifier: GPL-3.0+
// Forja SX2, "Salas abiertas": see ForjaAbiertas.h.
#include "ForjaAbiertas.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <deque>
#include <mutex>
#include <pthread.h>
#include <utility>

namespace ForjaAbiertas
{
	namespace
	{
		// ------------------------------------------------------------------------------------------------------------------------ the letters

		// The next code point of a text, or -1 if what's there isn't UTF-8 (only one byte is skipped then).
		int32_t Letra(std::string_view t, size_t& en)
		{
			const auto Byte = [&](size_t i) { return i < t.size() ? static_cast<unsigned char>(t[i]) : 0u; };
			const unsigned a = Byte(en);
			if (a < 0x80)
				return en++, static_cast<int32_t>(a);
			const int mas = a >= 0xF0 && a <= 0xF4 ? 3 : a >= 0xE0 && a < 0xF0 ? 2 : a >= 0xC2 && a < 0xE0 ? 1 : 0;
			uint32_t v = a & (0x3Fu >> mas);
			bool bien = mas != 0;
			for (int i = 1; bien && i <= mas; i++)
			{
				const unsigned b = Byte(en + static_cast<size_t>(i));
				bien = (b & 0xC0) == 0x80;
				v = v << 6 | (b & 0x3F);
			}
			if (!bien || (mas == 2 && v < 0x800) || (mas == 3 && (v < 0x10000 || v > 0x10FFFF)) || (v >= 0xD800 && v < 0xE000))
				return en++, -1;
			en += static_cast<size_t>(mas) + 1;
			return static_cast<int32_t>(v);
		}

		void Pon(std::string& a, uint32_t v)
		{
			if (v < 0x80)
				a += static_cast<char>(v);
			else if (v < 0x800)
				a += static_cast<char>(0xC0 | v >> 6), a += static_cast<char>(0x80 | (v & 0x3F));
			else if (v < 0x10000)
				a += static_cast<char>(0xE0 | v >> 12), a += static_cast<char>(0x80 | (v >> 6 & 0x3F)), a += static_cast<char>(0x80 | (v & 0x3F));
			else
				a += static_cast<char>(0xF0 | v >> 18), a += static_cast<char>(0x80 | (v >> 12 & 0x3F)), a += static_cast<char>(0x80 | (v >> 6 & 0x3F)),
					a += static_cast<char>(0x80 | (v & 0x3F));
		}

		bool SeDibuja(int32_t v)
		{
			if (v < 0x20 || (v >= 0x7F && v < 0xA0) || v > 0xFFFF)
				return false;
			if (v == '"' || v == '\\' || v == '<' || v == '>')
				return false;
			if (v == 0xAD || v == 0x61C || v == 0x180E || (v >= 0x300 && v < 0x370)) // letters piled up on another one
				return false;
			if ((v >= 0x200B && v < 0x2010) || (v >= 0x2028 && v < 0x202F) || (v >= 0x2060 && v < 0x2070)) // without width, or that turn the line around
				return false;
			// The private ones are this program's own drawings of the buttons.
			return !((v >= 0xE000 && v < 0xF900) || (v >= 0xFE00 && v < 0xFE10) || (v >= 0xFFF0) || v == 0xFEFF);
		}

		// --------------------------------------------------------------------------------------------------------------------------- the JSON

		// RFC 8259, whole and nothing else: a page of something in between, or an answer cut in half, isn't one.
		struct Valor
		{
			enum Tipo : uint8_t
			{
				Nada,
				SiNo,
				Numero, // whole ones: the protocol has no others
				OtroNumero,
				Texto,
				Lista,
				Objeto,
			};
			Tipo tipo = Nada;
			int64_t numero = 0;
			std::string texto;
			std::vector<Valor> lista;
			std::vector<std::pair<std::string, Valor>> objeto;

			const Valor* Campo(std::string_view nombre) const
			{
				for (const auto& [cual, valor] : objeto)
					if (cual == nombre)
						return &valor;
				return nullptr;
			}
			bool Entero(std::string_view nombre, int64_t desde, int64_t hasta, int64_t& sale) const
			{
				const Valor* const v = Campo(nombre);
				if (!v || v->tipo != Numero || v->numero < desde || v->numero > hasta)
					return false;
				sale = v->numero;
				return true;
			}
			std::string_view Palabras(std::string_view nombre) const
			{
				const Valor* const v = Campo(nombre);
				return v && v->tipo == Texto ? std::string_view(v->texto) : std::string_view();
			}
		};

		class Lector
		{
		public:
			explicit Lector(std::string_view t)
				: m_t(t)
			{
			}
			bool Lee(Valor& v)
			{
				Blancos();
				if (!Uno(v, 0))
					return false;
				Blancos();
				return m_en == m_t.size();
			}

		private:
			static constexpr int kHondo = 5;
			static constexpr size_t kMuchos = 8000; // values in all

			bool Hay() const { return m_en < m_t.size(); }
			char Este() const { return Hay() ? m_t[m_en] : '\0'; }
			void Blancos()
			{
				while (Hay() && (Este() == ' ' || Este() == '\t' || Este() == '\n' || Este() == '\r'))
					m_en++;
			}
			bool Sigue(std::string_view p)
			{
				if (m_t.substr(m_en, p.size()) != p)
					return false;
				m_en += p.size();
				return true;
			}
			bool Uno(Valor& v, int hondo)
			{
				if (!Hay() || hondo > kHondo || ++m_cuantos > kMuchos)
					return false;
				switch (Este())
				{
					case '{':
					case '[': return Varios(v, hondo, Este() == '{');
					case '"': v.tipo = Valor::Texto; return Texto(v.texto);
					case 't': v.tipo = Valor::SiNo, v.numero = 1; return Sigue("true");
					case 'f': v.tipo = Valor::SiNo; return Sigue("false");
					case 'n': return Sigue("null");
					default: return Numero(v);
				}
			}
			bool Varios(Valor& v, int hondo, bool objeto)
			{
				const char fin = objeto ? '}' : ']';
				v.tipo = objeto ? Valor::Objeto : Valor::Lista;
				m_en++;
				Blancos();
				if (Este() == fin)
					return m_en++, true;
				for (;;)
				{
					Blancos();
					Valor uno;
					std::string nombre;
					if (objeto)
					{
						if (Este() != '"' || !Texto(nombre))
							return false;
						Blancos();
						if (Este() != ':')
							return false;
						m_en++;
						Blancos();
					}
					if (!Uno(uno, hondo + 1))
						return false;
					if (!objeto)
						v.lista.push_back(std::move(uno));
					else if (!v.Campo(nombre)) // said twice: the first one
						v.objeto.emplace_back(std::move(nombre), std::move(uno));
					Blancos();
					if (Este() == fin)
						return m_en++, true;
					if (Este() != ',')
						return false;
					m_en++;
				}
			}
			bool Cuatro(uint32_t& v)
			{
				v = 0;
				for (int i = 0; i < 4; i++, m_en++)
				{
					const char c = Este();
					const int n = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
					if (n < 0)
						return false;
					v = v << 4 | static_cast<uint32_t>(n);
				}
				return true;
			}
			bool Texto(std::string& sale)
			{
				m_en++;
				while (Hay())
				{
					const char c = m_t[m_en++];
					if (c == '"')
						return true;
					if (static_cast<unsigned char>(c) < 0x20)
						return false;
					if (c != '\\')
					{
						sale += c;
						continue;
					}
					const char e = Este();
					m_en++;
					switch (e)
					{
						case '"':
						case '\\':
						case '/': sale += e; break;
						case 'b': sale += '\b'; break;
						case 'f': sale += '\f'; break;
						case 'n': sale += '\n'; break;
						case 'r': sale += '\r'; break;
						case 't': sale += '\t'; break;
						case 'u':
						{
							uint32_t v, w;
							if (!Cuatro(v))
								return false;
							if (v >= 0xD800 && v < 0xDC00)
							{
								if (!Sigue("\\u") || !Cuatro(w) || w < 0xDC00 || w >= 0xE000)
									return false;
								v = 0x10000 + ((v - 0xD800) << 10) + (w - 0xDC00);
							}
							else if (v >= 0xDC00 && v < 0xE000)
								return false;
							Pon(sale, v);
							break;
						}
						default: return false;
					}
				}
				return false;
			}
			bool Numero(Valor& v)
			{
				const bool menos = Este() == '-';
				if (menos)
					m_en++;
				const auto Cifra = [&] { return Este() >= '0' && Este() <= '9'; };
				if (!Cifra())
					return false;
				const bool cero = Este() == '0';
				const size_t desde = m_en;
				uint64_t n = 0;
				bool grande = false;
				for (; Cifra(); m_en++)
				{
					grande |= n > (static_cast<uint64_t>(INT64_MAX) - 9) / 10;
					n = grande ? 0 : n * 10 + static_cast<uint64_t>(Este() - '0');
				}
				if (cero && m_en - desde > 1)
					return false;
				bool otro = grande;
				if (Este() == '.')
				{
					otro = true;
					m_en++;
					if (!Cifra())
						return false;
					while (Cifra())
						m_en++;
				}
				if (Este() == 'e' || Este() == 'E')
				{
					otro = true;
					m_en++;
					if (Este() == '+' || Este() == '-')
						m_en++;
					if (!Cifra())
						return false;
					while (Cifra())
						m_en++;
				}
				v.tipo = otro ? Valor::OtroNumero : Valor::Numero;
				v.numero = menos ? -static_cast<int64_t>(n) : static_cast<int64_t>(n);
				return true;
			}

			std::string_view m_t;
			size_t m_en = 0, m_cuantos = 0;
		};

		// An answer as far as "it says yes" or why not.
		Dicho Abre(int http, std::string_view cuerpo, size_t maximo, Valor& v)
		{
			Dicho d;
			int64_t ok = 0, espera = 0;
			if (cuerpo.size() > maximo || cuerpo.substr(0, 6) != "{\"ok\":" || !Lector(cuerpo).Lee(v) || !v.Entero("ok", 0, 1, ok))
				return d;
			if (v.Entero("espera_s", 0, 86400, espera))
				d.espera_s = static_cast<int>(espera);
			if (ok == 1)
			{
				d.fallo = http == 200 ? Fallo::Ninguno : Fallo::NoContesta;
				return d;
			}
			static constexpr struct
			{
				std::string_view error;
				Fallo fallo;
			} todos[] = {{"despacio", Fallo::Despacio}, {"otra_direccion", Fallo::OtraDireccion}, {"sin_ipv4", Fallo::OtraDireccion},
				{"llave_mala", Fallo::LlaveMala}, {"no_esta", Fallo::NoEsta}, {"no_existe", Fallo::SinServidor}, {"llena", Fallo::Llena},
				{"ya_empezo", Fallo::YaEmpezo}, {"otra_version", Fallo::OtraVersion}, {"ya_tienes_dos", Fallo::YaTienesDos}, {"lleno", Fallo::Lleno},
				{"peticion_mala", Fallo::Nuestro}, {"origen", Fallo::Nuestro}, {"metodo", Fallo::Nuestro}, {"muy_grande", Fallo::Nuestro}};
			for (const auto& uno : todos)
				if (v.Palabras("error") == uno.error)
					d.fallo = uno.fallo;
			if (d.fallo == Fallo::Nuestro)
				d.campo = Limpia(v.Palabras("campo"), 24);
			return d;
		}

		bool SoloDe(std::string_view t, size_t minimo, size_t maximo, bool (*vale)(char))
		{
			return t.size() >= minimo && t.size() <= maximo && std::all_of(t.begin(), t.end(), vale);
		}
		bool EsId(std::string_view t)
		{
			return SoloDe(t, 4, 32, [](char c) { return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z'); });
		}
		bool EsCodigo(std::string_view t)
		{
			return SoloDe(t, 16, 19, [](char c) { return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || c == '-'; });
		}
		bool EsLlave(std::string_view t)
		{
			return SoloDe(t, 16, 128, [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); });
		}

		void Plazo(const Valor& v, const char* nombre, int menor, int mayor, int& sale)
		{
			int64_t n = 0;
			if (v.Entero(nombre, 1, 86400, n))
				sale = std::clamp(static_cast<int>(n), menor, mayor);
		}

		// Texts of this console's, to send: the same letters that are taken from the others.
		void Escribe(std::string& a, const char* nombre, std::string_view valor)
		{
			a += a.empty() ? "{\"" : ",\"";
			a += nombre;
			a += "\":\"";
			a += Limpia(valor, 200);
			a += '"';
		}
		void Escribe(std::string& a, const char* nombre, uint32_t valor)
		{
			a += a.empty() ? "{\"" : ",\"";
			a += nombre;
			a += "\":";
			a += std::to_string(valor);
		}
	} // namespace

	std::string Limpia(std::string_view texto, size_t bytes)
	{
		std::string sale;
		bool hueco = false;
		for (size_t en = 0; en < texto.size();)
		{
			const int32_t v = Letra(texto, en);
			if (v == ' ' || v == 0xA0 || v == '\t' || v == '\n' || v == '\r' || v == 0x3000 || (v >= 0x2000 && v < 0x200B) || v == 0x202F || v == 0x205F)
			{
				hueco = !sale.empty();
				continue;
			}
			if (!SeDibuja(v))
				continue;
			std::string una;
			if (hueco)
				una = " ";
			Pon(una, static_cast<uint32_t>(v));
			if (sale.size() + una.size() > bytes)
				break;
			sale += una;
			hueco = false;
		}
		return sale;
	}

	bool EsSerie(std::string_view t)
	{
		const auto Letra = [](char c) { return c >= 'A' && c <= 'Z'; };
		const auto Cifra = [](char c) { return c >= '0' && c <= '9'; };
		return t.size() == 10 && SoloDe(t.substr(0, 4), 4, 4, Letra) && t[4] == '-' && SoloDe(t.substr(5), 5, 5, Cifra);
	}

	bool EsBios(std::string_view t)
	{
		const auto Cifra = [](char c) { return c >= '0' && c <= '9'; };
		const auto De_zona = [](char c) { return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '-'; };
		const size_t hueco = t.find(" v"), punto = t.rfind('.');
		return hueco != std::string_view::npos && punto != std::string_view::npos && punto > hueco && SoloDe(t.substr(0, hueco), 1, 8, De_zona) &&
		       SoloDe(t.substr(hueco + 2, punto - hueco - 2), 1, 3, Cifra) && SoloDe(t.substr(punto + 1), 2, 3, Cifra);
	}

	// The name of a site on the web: "algo.workers.dev". Neither a number nor one of the names that only mean something inside a house: a line
	// written wrong would send every console to knock on a device of its own.
	static bool EsDeLaRed(std::string_view casa)
	{
		std::string_view ultima;
		for (std::string_view queda = casa;;)
		{
			const size_t fin = queda.find('.');
			ultima = queda.substr(0, fin);
			if (ultima.empty() || ultima.size() > 63 || ultima.front() == '-' || ultima.back() == '-')
				return false;
			if (fin == std::string_view::npos)
				break;
			queda.remove_prefix(fin + 1);
		}
		static constexpr std::string_view de_casa[] = {"local", "localhost", "localdomain", "lan", "home", "internal", "intranet", "private", "corp", "arpa"};
		return ultima.size() < casa.size() && SoloDe(ultima, 2, 63, [](char c) { return c >= 'a' && c <= 'z'; }) &&
		       std::find(std::begin(de_casa), std::end(de_casa), ultima) == std::end(de_casa);
	}

	bool LeerDireccion(std::string_view texto, bool prueba, std::string& base)
	{
		base.clear();
		if (texto.size() > 4096)
			return false;
		if (texto.substr(0, 3) == "\xEF\xBB\xBF")
			texto.remove_prefix(3);
		while (!texto.empty())
		{
			const size_t fin = std::min(texto.find('\n'), texto.size());
			std::string_view linea = texto.substr(0, fin);
			texto.remove_prefix(std::min(fin + 1, texto.size()));
			while (!linea.empty() && (linea.back() == '\r' || linea.back() == ' ' || linea.back() == '\t'))
				linea.remove_suffix(1);
			while (!linea.empty() && (linea.front() == ' ' || linea.front() == '\t'))
				linea.remove_prefix(1);
			if (linea.empty() || linea.front() == '#')
				continue;
			while (!linea.empty() && linea.back() == '/')
				linea.remove_suffix(1);
			const size_t esquema = linea.starts_with("https://") ? 8 : prueba && linea.starts_with("http://") ? 7 : 0;
			const std::string_view casa = linea.substr(esquema);
			// A name and nothing behind it: no user, no port but the lab's, no path that turns the request into another one.
			const bool vale = esquema && !casa.empty() && casa.size() <= 120 && casa.find('.') != std::string_view::npos && casa.front() != '.' && casa.back() != '.' &&
			                  casa.find("..") == std::string_view::npos && std::all_of(casa.begin(), casa.end(), [prueba](char c) {
								  return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' || c == '-' || (prueba && c == ':');
							  }) &&
			                  (prueba || EsDeLaRed(casa));
			if (!vale)
				return false;
			base = linea;
			return true;
		}
		return false;
	}

	static Dicho LeerSalas(int http, std::string_view cuerpo, std::vector<Sala>& salas, Valor& v)
	{
		salas.clear();
		Dicho d = Abre(http, cuerpo, kMaxLista, v);
		if (d.fallo != Fallo::Ninguno)
			return d;
		const Valor* const lista = v.Campo("salas");
		if (!lista || lista->tipo != Valor::Lista)
		{
			d.fallo = Fallo::NoContesta;
			return d;
		}
		for (const Valor& uno : lista->lista)
		{
			if (salas.size() >= kMaxSalas)
				break;
			Sala s;
			int64_t crc, megas, lugares, personas, compilacion, bios, jugando, hace;
			s.id = uno.Palabras("id");
			s.serie = uno.Palabras("serie");
			// A room with something wrong is left out, and the rest stay.
			if (!EsId(s.id) || !EsSerie(s.serie) || !uno.Entero("crc", 0, UINT32_MAX, crc) || !uno.Entero("megas", 0, 100000, megas) ||
				!uno.Entero("lugares", 2, 4, lugares) || !uno.Entero("personas", 1, lugares, personas) || !uno.Entero("compilacion", 1, 65535, compilacion) ||
				!uno.Entero("bios", 0, UINT32_MAX, bios) || !uno.Entero("jugando", 0, 1, jugando) || !uno.Entero("hace_s", 0, INT32_MAX, hace) ||
				std::any_of(salas.begin(), salas.end(), [&](const Sala& otra) { return otra.id == s.id; }))
				continue;
			s.crc = static_cast<uint32_t>(crc);
			s.megas = static_cast<uint32_t>(megas);
			s.bios = static_cast<uint32_t>(bios);
			s.lugares = static_cast<int>(lugares);
			s.personas = static_cast<int>(personas);
			s.compilacion = static_cast<int>(compilacion);
			s.hace_s = static_cast<int>(hace);
			s.jugando = jugando != 0;
			s.nombre = Limpia(uno.Palabras("nombre"), kNombre);
			if (EsBios(uno.Palabras("bios_nombre")))
				s.bios_nombre = uno.Palabras("bios_nombre");
			const std::string_view pais = uno.Palabras("pais");
			if (SoloDe(pais, 2, 2, [](char c) { return c >= 'A' && c <= 'Z'; }))
				s.pais = pais;
			salas.push_back(std::move(s));
		}
		return d;
	}

	Dicho LeerSalas(int http, std::string_view cuerpo, std::vector<Sala>& salas)
	{
		Valor v;
		return LeerSalas(http, cuerpo, salas, v);
	}

	Dicho LeerNuevas(int http, std::string_view cuerpo, std::vector<Sala>& salas, int& cada_s)
	{
		Valor v;
		const Dicho d = LeerSalas(http, cuerpo, salas, v);
		if (d.fallo == Fallo::Ninguno)
			Plazo(v, "cada_s", 60, 86400, cada_s);
		return d;
	}

	bool EsCorto(std::string_view texto, std::string& corto)
	{
		corto.clear();
		for (char c : texto)
		{
			if (c == ' ' || c == '-')
				continue;
			c = static_cast<char>(c >= 'a' && c <= 'z' ? c - 32 : c);
			c = c == 'O' ? '0' : c == 'I' || c == 'L' ? '1' : c == 'U' ? 'V' : c; // as ForjaEnLinea::LeerCodigo
			if (corto.size() == 5 || !((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z')))
				return corto.clear(), false;
			corto += c;
		}
		return corto.size() == 5 || (corto.clear(), false);
	}

	Dicho LeerAbrir(int http, std::string_view cuerpo, std::string& id, std::string& llave, int& caduca_s, int& cada_s)
	{
		Valor v;
		Dicho d = Abre(http, cuerpo, kMaxRespuesta, v);
		if (d.fallo != Fallo::Ninguno)
			return d;
		if (!EsId(v.Palabras("id")) || !EsLlave(v.Palabras("llave")))
		{
			d.fallo = Fallo::NoContesta;
			return d;
		}
		id = v.Palabras("id");
		llave = v.Palabras("llave");
		Plazo(v, "caduca_s", 30, 3600, caduca_s);
		Plazo(v, "cada_s", 10, 600, cada_s);
		return d;
	}

	Dicho LeerCorto(int http, std::string_view cuerpo, std::string& corto, std::string& llave, int& caduca_s, int& cada_s)
	{
		corto.clear();
		Valor v;
		Dicho d = Abre(http, cuerpo, kMaxRespuesta, v);
		if (d.fallo != Fallo::Ninguno)
			return d;
		if (!EsLlave(v.Palabras("llave")) || !EsCorto(v.Palabras("corto"), corto) || corto != v.Palabras("corto"))
		{
			corto.clear();
			d.fallo = Fallo::NoContesta;
			return d;
		}
		llave = v.Palabras("llave");
		Plazo(v, "caduca_s", 30, 3600, caduca_s);
		Plazo(v, "cada_s", 10, 600, cada_s);
		return d;
	}

	Dicho LeerSigo(int http, std::string_view cuerpo, int& caduca_s, int& cada_s, std::vector<std::string>& llaman)
	{
		llaman.clear();
		Valor v;
		const Dicho d = Abre(http, cuerpo, kMaxRespuesta, v);
		if (d.fallo != Fallo::Ninguno)
			return d;
		Plazo(v, "caduca_s", 30, 3600, caduca_s);
		Plazo(v, "cada_s", 10, 600, cada_s);
		if (const Valor* const lista = v.Campo("llaman"); lista && lista->tipo == Valor::Lista)
			for (const Valor& uno : lista->lista)
				if (uno.tipo == Valor::Texto && EsCodigo(uno.texto) && llaman.size() < 8)
					llaman.push_back(uno.texto);
		return d;
	}

	Dicho LeerEntrar(int http, std::string_view cuerpo, std::string& codigo)
	{
		codigo.clear();
		Valor v;
		Dicho d = Abre(http, cuerpo, kMaxRespuesta, v);
		if (d.fallo != Fallo::Ninguno)
			return d;
		if (EsCodigo(v.Palabras("codigo")))
			codigo = v.Palabras("codigo");
		else
			d.fallo = Fallo::NoContesta;
		return d;
	}

	Dicho LeerBien(int http, std::string_view cuerpo)
	{
		Valor v;
		return Abre(http, cuerpo, kMaxRespuesta, v);
	}

	// ---------------------------------------------------------------------------------------------------------------------------- the list

	// A title's letters and numbers, without what goes in brackets; -1 at the end.
	static int DeLaRaiz(std::string_view t, size_t& en, int& dentro)
	{
		while (en < t.size())
		{
			const char c = t[en++];
			if (c == '(' || c == '[')
				dentro++;
			else if ((c == ')' || c == ']') && dentro > 0)
				dentro--;
			else if (dentro == 0 && c >= 'A' && c <= 'Z')
				return c + 32;
			else if (dentro == 0 && ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || static_cast<unsigned char>(c) >= 0x80))
				return static_cast<unsigned char>(c);
		}
		return -1;
	}

	bool MismoTitulo(std::string_view a, std::string_view b)
	{
		size_t en_a = 0, en_b = 0;
		int dentro_a = 0, dentro_b = 0;
		for (int cuantas = 0;; cuantas++)
		{
			const int una = DeLaRaiz(a, en_a, dentro_a);
			if (una != DeLaRaiz(b, en_b, dentro_b))
				return false;
			if (una < 0)
				return cuantas >= 2;
		}
	}

	Fila Mira(const Sala& sala, const Yo& yo, const std::string& titulo_de_la_base)
	{
		Fila f;
		f.sala = sala;
		bool otra = false;
		for (size_t i = 0; i < yo.juegos.size(); i++)
		{
			const MiJuego& mio = yo.juegos[i];
			if (mio.serie == sala.serie && mio.crc == sala.crc && mio.crc != 0)
			{
				if (f.juego < 0 || (mio.megas == sala.megas && yo.juegos[static_cast<size_t>(f.juego)].megas != sala.megas)) // of two copies, the one like it
					f.juego = static_cast<int>(i);
			}
			else if (mio.serie == sala.serie || MismoTitulo(mio.base.empty() ? mio.titulo : mio.base, titulo_de_la_base))
				otra = true;
			if (mio.serie == sala.serie && f.titulo.empty())
				f.titulo = mio.titulo;
		}
		if (f.juego >= 0)
			f.titulo = yo.juegos[static_cast<size_t>(f.juego)].titulo;
		if (f.titulo.empty())
			f.titulo = titulo_de_la_base;
		for (size_t i = 0; i < yo.bios.size() && f.bios < 0; i++)
			if (yo.bios[i].suma == sala.bios)
				f.bios = static_cast<int>(i);
		f.puede = sala.jugando                      ? Puede::YaEmpezo :
		          sala.personas >= sala.lugares     ? Puede::Llena :
		          f.juego < 0 && !otra              ? Puede::SinJuego :
		          f.juego < 0                       ? Puede::OtraCopia :
		          sala.compilacion != yo.compilacion ? Puede::OtraVersion :
		          f.bios < 0                        ? Puede::OtraBios :
		                                              Puede::Si;
		return f;
	}

	void Ordena(std::vector<Fila>& filas)
	{
		const auto Grupo = [](const Fila& f) {
			return f.puede == Puede::Si ? 0 : f.puede == Puede::Llena ? 2 : f.puede == Puede::YaEmpezo ? 3 : 1;
		};
		std::stable_sort(filas.begin(), filas.end(), [&](const Fila& a, const Fila& b) { return Grupo(a) < Grupo(b); });
	}

	// ---------------------------------------------------------------------------------------------------------------------- this player's

	Mio LeerMio(const char* archivo, uint32_t azar)
	{
		Mio m;
		if (std::FILE* const f = std::fopen(archivo, "r"))
		{
			char linea[256];
			while (std::fgets(linea, sizeof(linea), f))
			{
				std::string_view t = linea;
				while (!t.empty() && (t.back() == '\n' || t.back() == '\r'))
					t.remove_suffix(1);
				const size_t igual = t.find('=');
				if (igual == std::string_view::npos)
					continue;
				const std::string_view clave = t.substr(0, igual), valor = t.substr(igual + 1);
				if (clave == "numero" && valor.size() == 4 && std::all_of(valor.begin(), valor.end(), [](char c) { return c >= '0' && c <= '9'; }))
					m.numero = (valor[0] - '0') * 1000 + (valor[1] - '0') * 100 + (valor[2] - '0') * 10 + (valor[3] - '0');
				else if (clave == "nombre")
					m.nombre = Limpia(valor, kNombre);
				else if (clave == "avisado")
					m.avisado = valor == "2" ? 2 : valor == "1" ? 1 : 0;
				else if (clave == "bios_hermana")
					m.hermana = valor == "1";
				else if (clave == "avisos")
					m.avisos = valor != "0";
			}
			std::fclose(f);
		}
		m.guardado = m.numero >= 1000;
		if (!m.guardado)
			m.numero = 1000 + static_cast<int>(azar % 9000);
		return m;
	}

	bool GuardarMio(const char* archivo, const Mio& m)
	{
		const std::string nuevo = std::string(archivo) + ".nuevo"; // a console turned off halfway keeps the old one
		std::FILE* const f = std::fopen(nuevo.c_str(), "w");
		if (!f)
			return false;
		bool bien = std::fprintf(f, "numero=%04d\nnombre=%s\navisado=%d\nbios_hermana=%d\navisos=%d\n", m.numero, Limpia(m.nombre, kNombre).c_str(), m.avisado,
						m.hermana ? 1 : 0, m.avisos ? 1 : 0) > 0;
		bien = std::fclose(f) == 0 && bien;
		bien = bien && std::rename(nuevo.c_str(), archivo) == 0;
		if (!bien)
			std::remove(nuevo.c_str());
		return bien;
	}

	// ---------------------------------------------------------------------------------------------------------------------- what is sent

	std::string CuerpoAbrir(const Anuncio& a)
	{
		std::string t;
		Escribe(t, "serie", a.serie);
		Escribe(t, "crc", a.crc);
		Escribe(t, "megas", std::min(a.megas, 100000u));
		Escribe(t, "lugares", static_cast<uint32_t>(a.lugares));
		Escribe(t, "personas", static_cast<uint32_t>(std::clamp(a.personas, 1, a.lugares)));
		Escribe(t, "compilacion", static_cast<uint32_t>(a.compilacion));
		Escribe(t, "bios", a.bios);
		Escribe(t, "bios_nombre", EsBios(a.bios_nombre) ? std::string_view(a.bios_nombre) : "?");
		Escribe(t, "nombre", Limpia(a.nombre, kNombre));
		Escribe(t, "codigo", a.codigo);
		return t + "}";
	}

	std::string CuerpoSigo(const std::string& id, const std::string& llave, int personas, bool jugando)
	{
		std::string t;
		Escribe(t, "id", id);
		Escribe(t, "llave", llave);
		Escribe(t, "personas", static_cast<uint32_t>(personas));
		Escribe(t, "jugando", jugando ? 1u : 0u);
		return t + "}";
	}

	std::string CuerpoCerrar(const std::string& id, const std::string& llave)
	{
		std::string t;
		Escribe(t, "id", id);
		Escribe(t, "llave", llave);
		return t + "}";
	}

	std::string CuerpoEntrar(const std::string& id, int compilacion)
	{
		std::string t;
		Escribe(t, "id", id);
		Escribe(t, "compilacion", static_cast<uint32_t>(compilacion));
		return t + "}";
	}

	std::string CuerpoLlamar(const std::string& id, const std::string& codigo)
	{
		std::string t;
		Escribe(t, "id", id);
		Escribe(t, "codigo", codigo);
		return t + "}";
	}

	std::string CuerpoCorto(const std::string& codigo)
	{
		std::string t;
		Escribe(t, "codigo", codigo);
		return t + "}";
	}

	std::string CuerpoDeCorto(const std::string& corto, const char* que, const std::string& valor)
	{
		std::string t;
		Escribe(t, "corto", corto);
		if (que)
			Escribe(t, que, valor);
		return t + "}";
	}

	// --------------------------------------------------------------------------------------------------------------------------- the thread

	namespace
	{
		using Reloj = std::chrono::steady_clock;
		using Punto = Reloj::time_point;
		using ms = std::chrono::milliseconds;

		Ganchos s_ganchos;
		Plazos s_plazos;
		std::string s_donde;

		std::mutex s_llave_hilo; // everything below
		std::condition_variable s_hay, s_listo;
		pthread_t s_hilo{};
		bool s_vivo = false, s_fin = false, s_ocupado = false;

		std::string s_base; // the server's
		bool s_sabe = false; // whether there is one was already found out
		Punto s_base_desde{}, s_base_antes{}; // when it asks again; when it can, if the player looks once more
		int s_base_fallos = 0;

		bool s_mirando = false, s_busca = false;
		Punto s_lista_desde{}, s_lista_antes{}, s_lista_bien{}; // s_lista_bien: the last time that it came
		// 700 in the app: a console left on the list asked 7,200 times a day, and some 14 of them took the server's whole day from everybody.
		Punto s_toco{};
		bool Quieto() { return Reloj::now() - s_toco > ms(s_plazos.quieto); }
		int s_lista_fallos = 0;
		Lista s_lista;

		std::string s_pide; // a room's id, or its short code
		bool s_pide_corto = false, s_llama_corto = false;
		int s_pide_compilacion = 0;
		uint32_t s_pide_vez = 0;
		Entrada s_entrada = Entrada::Nada;
		Fallo s_entrada_fallo = Fallo::Ninguno;
		std::string s_entrada_codigo;

		std::string s_llama_id, s_llama_codigo, s_llamada; // s_llamada: the last room that was asked to call back
		Punto s_llama_desde{};

		Anuncio s_quiero; // the host's room as it is
		bool s_quiere = false;
		struct
		{
			std::string id, llave, codigo; // what the server gave, and the code it was given for
			int personas = 0;
			bool jugando = false;
			int caduca_s = 150, cada_s = 60;
			Punto dicho{}; // the last time it said yes
		} s_mia;
		Punto s_anuncio_desde{}; // not before
		Fallo s_anuncio_fallo = Fallo::Ninguno;
		bool s_anuncio_basta = false; // it said no for good, until the room is another one
		struct Cierre
		{
			std::string id, llave;
			bool corto = false; // it's a short code
		};
		std::vector<Cierre> s_cerrar;
		int s_cerrar_veces = 0;
		Punto s_cerrar_desde{};

		bool s_sin_v2 = false; // 645: the server is the one of before: it has neither short codes nor notices
		std::string s_invita; // the host's room's code; empty: none
		bool s_invita_abierta = false;
		Punto s_invita_en{}; // since when
		struct
		{
			std::string corto, llave, codigo; // what the server gave, and the code it was given for
			int caduca_s = 150, cada_s = 20;
			Punto dicho{};
		} s_corta;
		Punto s_corta_desde{}; // not before
		Fallo s_corta_fallo = Fallo::Ninguno;
		bool s_corta_basta = false;
		int s_corta_fallos = 0;

		bool s_avisa = false; // 646: the notices
		std::atomic<bool> s_avisa_quieto{false}, s_hay_aviso{false};
		std::atomic<int> s_para_mi{0};
		std::atomic<int64_t> s_para_mi_hasta{0}; // ms: a room lasts minutes, and the next look can be an hour away
		Yo s_avisa_yo;
		Punto s_avisa_desde{}, s_aviso_en{}; // when it asks; the last notice
		int s_avisa_fallos = 0;
		std::vector<std::string> s_avisadas; // the rooms that the player was told of, or saw in the list
		bool s_avisadas_leidas = false;
		Aviso s_aviso;
		Sala s_unica; // the first one for this player, and its game as it's called here
		std::string s_unica_titulo;

		std::deque<std::string> s_vueltas;
		Punto s_vuelta_desde{};

		void Registro(const char* formato, ...)
		{
			if (!s_ganchos.registro)
				return;
			char linea[300];
			va_list args;
			va_start(args, formato);
			std::vsnprintf(linea, sizeof(linea), formato, args);
			va_end(args);
			s_ganchos.registro(linea);
		}

		// After a no: what the server asks for, or a while that grows.
		Punto Luego(const Dicho& d, int veces)
		{
			const int64_t propio = static_cast<int64_t>(s_plazos.otra_vez) << std::min(veces, 3);
			return Reloj::now() + ms(std::max<int64_t>(propio, static_cast<int64_t>(d.espera_s) * s_plazos.segundo));
		}
		Punto Pronto(const Dicho& d)
		{
			return Reloj::now() + ms(std::max<int64_t>(s_plazos.minimo, static_cast<int64_t>(d.espera_s) * s_plazos.segundo));
		}

		// With s_llave_hilo in candado; free while it asks.
		bool Pide(std::unique_lock<std::mutex>& candado, const char* ruta, const std::string* post, size_t maximo, int& http, std::string& cuerpo)
		{
			const std::string url = s_base + ruta;
			candado.unlock();
			const Punto empezo = Reloj::now();
			http = 0;
			cuerpo.clear();
			const bool bien = s_ganchos.pedir && s_ganchos.pedir(url, post, http, cuerpo, maximo);
			if (!bien)
				http = 0, cuerpo.clear();
			Registro("Salas abiertas: %s -> %s http %d, %zu bytes, %d ms", ruta, bien ? "ok" : "no answer", http, cuerpo.size(),
				static_cast<int>(std::chrono::duration_cast<ms>(Reloj::now() - empezo).count()));
			candado.lock();
			return bien;
		}

		void Quita(std::string& texto) // a key or a code: nothing of it stays behind
		{
			std::fill(texto.begin(), texto.end(), '\0');
			texto.clear();
		}

		void DejaLaMia(bool cerrarla)
		{
			if (cerrarla && !s_mia.id.empty() && s_cerrar.size() < 4)
				s_cerrar.push_back({s_mia.id, s_mia.llave});
			Quita(s_mia.llave);
			s_mia = {};
		}

		void DejaLaCorta(bool cerrarla)
		{
			if (cerrarla && !s_corta.corto.empty() && s_cerrar.size() < 4)
				s_cerrar.push_back({s_corta.corto, s_corta.llave, true});
			Quita(s_corta.llave), Quita(s_corta.codigo);
			s_corta = {};
		}

		int64_t Milis() { return std::chrono::duration_cast<ms>(Reloj::now().time_since_epoch()).count(); }

		// 646: which ones are for this player. vistas: they are looking at the list, there's nothing to tell.
		void MiraNuevas(const std::vector<Sala>& salas, bool vistas)
		{
			if (!s_avisa || !s_ganchos.bios || !s_ganchos.bios(s_avisa_yo.bios))
				return;
			if (!std::exchange(s_avisadas_leidas, true) && s_ganchos.avisadas)
				if (std::FILE* const f = std::fopen(s_ganchos.avisadas, "r"))
				{
					char id[40];
					while (s_avisadas.size() < kMaxSalas && std::fscanf(f, "%39s", id) == 1)
						if (EsId(id))
							s_avisadas.push_back(id);
					std::fclose(f);
				}
			const Punto ahora = Reloj::now();
			std::vector<std::string> nuevas;
			Aviso aviso;
			int para_mi = 0;
			for (const Sala& sala : salas)
			{
				if (sala.id == s_mia.id)
					continue;
				const Fila f = Mira(sala, s_avisa_yo, {});
				if (f.puede != Puede::Si)
					continue;
				if (para_mi++ == 0)
					s_unica = sala, s_unica_titulo = f.titulo;
				if (std::find(s_avisadas.begin(), s_avisadas.end(), sala.id) != s_avisadas.end())
					continue;
				if (nuevas.empty())
					aviso.nombre = sala.nombre, aviso.titulo = f.titulo;
				nuevas.push_back(sala.id);
			}
			s_para_mi = para_mi;
			s_para_mi_hasta = Milis() + 600ll * s_plazos.segundo;
			// Somebody who opens rooms all the time doesn't fill the screen: what isn't told now is told later, if it's still there.
			if (nuevas.empty() || (!vistas && s_aviso_en != Punto{} && ahora - s_aviso_en < ms(s_plazos.entre_avisos)))
				return;
			aviso.cuantas = static_cast<int>(nuevas.size());
			s_avisadas.insert(s_avisadas.end(), nuevas.begin(), nuevas.end());
			if (s_avisadas.size() > kMaxSalas)
				s_avisadas.erase(s_avisadas.begin(), s_avisadas.end() - kMaxSalas);
			if (std::FILE* const f = s_ganchos.avisadas ? std::fopen(s_ganchos.avisadas, "w") : nullptr) // of the last ones: they last minutes
			{
				for (size_t i = s_avisadas.size() > 40 ? s_avisadas.size() - 40 : 0; i < s_avisadas.size(); i++)
					std::fprintf(f, "%s\n", s_avisadas[i].c_str());
				std::fclose(f);
			}
			if (vistas)
				return;
			s_aviso = std::move(aviso);
			s_aviso_en = ahora;
			s_hay_aviso = true; // the last thing: the game's thread looks at it
		}

		// From one time to the next, a bit more each console: they don't ask all at once.
		Punto AvisoEn(int64_t dentro_ms)
		{
			const int64_t azar = Reloj::now().time_since_epoch().count() / 100 * 7919 % 1000;
			return Reloj::now() + ms(dentro_ms + dentro_ms * azar / 10000);
		}

		void BuscaServidor(std::unique_lock<std::mutex>& candado)
		{
			std::string base;
			if (s_ganchos.de_prueba)
			{
				candado.unlock();
				const bool hay = s_ganchos.de_prueba(base);
				candado.lock();
				if (hay)
				{
					s_base = base;
					s_sabe = true;
					Registro("Salas abiertas: the lab's own server");
					return;
				}
			}
			std::string cuerpo;
			int http = 0;
			s_base = s_donde;
			const bool bien = Pide(candado, "", nullptr, 4096, http, cuerpo);
			s_base.clear();
			if (!bien || (http != 200 && http != 404))
			{
				s_base_desde = Luego({}, s_base_fallos++);
				s_base_antes = Pronto({});
				s_avisa_desde = std::max(s_avisa_desde, AvisoEn(600ll * s_plazos.segundo)); // a console without Internet doesn't knock all day
				s_busca = false;
				return;
			}
			s_sabe = true; // once each time the app opens
			const bool hay = http == 200 && LeerDireccion(cuerpo, false, s_base);
			s_busca = s_busca && hay; // there's nobody to ask anything else
			Registro("Salas abiertas: %s", hay ? "there is a server" : "there's no server yet");
		}

		void PideLista(std::unique_lock<std::mutex>& candado)
		{
			int http = 0;
			std::string cuerpo;
			Pide(candado, "/v1/salas", nullptr, kMaxLista, http, cuerpo);
			std::vector<Sala> salas;
			const Dicho d = LeerSalas(http, cuerpo, salas);
			s_lista.fallo = d.fallo;
			s_lista.buscando = s_busca = false;
			if (d.fallo == Fallo::Ninguno)
			{
				MiraNuevas(salas, true);
				s_lista.salas = std::move(salas);
				s_lista_fallos = 0;
				s_lista_bien = Reloj::now();
				s_lista_desde = s_lista_bien + ms(Quieto() ? s_plazos.lista_quieto : s_plazos.lista);
			}
			else
				s_lista_desde = Luego(d, s_lista_fallos++);
			s_lista_antes = Pronto(d);
			s_lista.vez++;
		}

		void PideEntrada(std::unique_lock<std::mutex>& candado)
		{
			const std::string cuerpo_va = s_pide_corto ? CuerpoDeCorto(s_pide) : CuerpoEntrar(s_pide, s_pide_compilacion);
			const uint32_t vez = s_pide_vez;
			int http = 0;
			std::string cuerpo, codigo;
			s_pide.clear();
			Pide(candado, s_pide_corto ? "/v2/entrar" : "/v1/entrar", &cuerpo_va, kMaxRespuesta, http, cuerpo);
			const Dicho d = LeerEntrar(http, cuerpo, codigo);
			Quita(cuerpo);
			if (vez != s_pide_vez) // the player asked for another one, or for none
				return;
			s_entrada = d.fallo == Fallo::Ninguno ? Entrada::Codigo : Entrada::No;
			s_entrada_fallo = d.fallo;
			s_entrada_codigo = codigo;
			if (d.fallo == Fallo::Nuestro)
				Registro("Salas abiertas: entrar was asked wrong (%s)", d.campo.c_str());
			if (d.fallo != Fallo::Ninguno) // that list is old
				s_lista_desde = std::min(s_lista_desde, s_lista_antes);
		}

		void PideLlamar(std::unique_lock<std::mutex>& candado)
		{
			const std::string id = std::exchange(s_llama_id, {});
			const std::string cuerpo_va = s_llama_corto ? CuerpoDeCorto(id, "codigo", s_llama_codigo) : CuerpoLlamar(id, s_llama_codigo);
			std::string codigo = std::exchange(s_llama_codigo, {});
			int http = 0;
			std::string cuerpo;
			Pide(candado, s_llama_corto ? "/v2/llamar" : "/v1/llamar", &cuerpo_va, kMaxRespuesta, http, cuerpo);
			const Dicho d = LeerBien(http, cuerpo);
			// Others were already waiting for that room to call them, and it takes them at its next word: again in a moment, if this guest still wants to.
			if (d.fallo == Fallo::Despacio && d.espera_s <= 30 && s_llamada == id && s_llama_id.empty())
				s_llama_id = id, s_llama_codigo = codigo, s_llama_desde = Pronto(d);
			else if (d.fallo != Fallo::Ninguno)
				Registro("Salas abiertas: the room wasn't told to call back (%d %s)", static_cast<int>(d.fallo), d.campo.c_str());
			Quita(codigo);
		}

		void Cierra(std::unique_lock<std::mutex>& candado)
		{
			auto [id, llave, corto] = s_cerrar.front();
			const std::string cuerpo_va = corto ? CuerpoDeCorto(id, "llave", llave) : CuerpoCerrar(id, llave);
			int http = 0;
			std::string cuerpo;
			Pide(candado, corto ? "/v2/cerrar" : "/v1/cerrar", &cuerpo_va, kMaxRespuesta, http, cuerpo);
			const Dicho d = LeerBien(http, cuerpo);
			const bool otra_vez = (d.fallo == Fallo::NoContesta || d.fallo == Fallo::Despacio) && ++s_cerrar_veces < 3;
			if (otra_vez)
				s_cerrar_desde = Luego(d, 0);
			else // it goes away by itself otherwise
			{
				Quita(s_cerrar.front().llave);
				s_cerrar.erase(s_cerrar.begin());
				s_cerrar_veces = 0;
			}
			Quita(llave);
		}

		// The host's room: what the server knows of it, as the room is.
		void Anuncia(std::unique_lock<std::mutex>& candado)
		{
			const Punto ahora = Reloj::now();
			const Anuncio a = s_quiero;
			int http = 0;
			std::string cuerpo;
			if (s_mia.id.empty())
			{
				const std::string cuerpo_va = CuerpoAbrir(a);
				std::string id, llave;
				int caduca_s = 150, cada_s = 60;
				Pide(candado, "/v1/abrir", &cuerpo_va, kMaxRespuesta, http, cuerpo);
				const Dicho d = LeerAbrir(http, cuerpo, id, llave, caduca_s, cada_s);
				Quita(cuerpo);
				if (d.fallo == Fallo::Ninguno)
				{
					s_mia.id = id;
					s_mia.llave = llave;
					s_mia.codigo = a.codigo;
					s_mia.personas = a.personas;
					s_mia.caduca_s = caduca_s;
					s_mia.cada_s = cada_s;
					s_mia.dicho = Reloj::now();
					if (!s_quiere || s_quiero.codigo != a.codigo) // meanwhile it was closed
						DejaLaMia(true);
					s_anuncio_desde = Reloj::now() + ms(s_plazos.minimo);
				}
				else
				{
					// The address, or two rooms already: the same question has the same answer.
					s_anuncio_basta = d.fallo == Fallo::OtraDireccion || d.fallo == Fallo::Nuestro;
					s_anuncio_desde = Luego(d, 1);
					if (d.fallo == Fallo::Nuestro)
						Registro("Salas abiertas: abrir was asked wrong (%s)", d.campo.c_str());
				}
				if (s_quiere && s_quiero.codigo == a.codigo)
					s_anuncio_fallo = d.fallo;
				return;
			}
			const std::string id = s_mia.id, cuerpo_va = CuerpoSigo(s_mia.id, s_mia.llave, a.personas, a.jugando);
			std::vector<std::string> llaman;
			int caduca_s = s_mia.caduca_s, cada_s = s_mia.cada_s;
			Pide(candado, "/v1/sigo", &cuerpo_va, kMaxRespuesta, http, cuerpo);
			const Dicho d = LeerSigo(http, cuerpo, caduca_s, cada_s, llaman);
			Quita(cuerpo);
			if (s_mia.id != id)
				return; // it was closed meanwhile
			s_anuncio_desde = Reloj::now() + ms(s_plazos.minimo);
			if (d.fallo == Fallo::Ninguno)
			{
				s_mia.personas = a.personas;
				s_mia.jugando = a.jugando;
				s_mia.caduca_s = caduca_s;
				s_mia.cada_s = cada_s;
				s_mia.dicho = Reloj::now();
				s_anuncio_fallo = Fallo::Ninguno;
				for (std::string& uno : llaman)
					if (s_vueltas.size() < 8)
						s_vueltas.push_back(std::move(uno));
			}
			else if (d.fallo == Fallo::NoEsta || d.fallo == Fallo::LlaveMala)
				DejaLaMia(false); // it opens again, if it's still wanted
			else
			{
				s_anuncio_desde = Luego(d, 0);
				if (ahora - s_mia.dicho > ms(static_cast<int64_t>(s_mia.caduca_s) * s_plazos.segundo))
				{
					DejaLaMia(false); // the server has forgotten it by now
					s_anuncio_fallo = d.fallo;
				}
			}
		}

		// 645: the same room's short code: asked once, and then a word now and then so that it lives.
		void Corta(std::unique_lock<std::mutex>& candado)
		{
			const std::string codigo = s_invita, corto = s_corta.corto;
			int http = 0;
			std::string cuerpo;
			if (corto.empty())
			{
				const std::string cuerpo_va = CuerpoCorto(codigo);
				std::string nuevo, llave;
				int caduca_s = 150, cada_s = 20;
				Pide(candado, "/v2/corto", &cuerpo_va, kMaxRespuesta, http, cuerpo);
				const Dicho d = LeerCorto(http, cuerpo, nuevo, llave, caduca_s, cada_s);
				Quita(cuerpo);
				s_corta_desde = Reloj::now() + ms(s_plazos.minimo);
				if (d.fallo == Fallo::Ninguno)
				{
					s_corta.corto = nuevo, s_corta.llave = llave, s_corta.codigo = codigo;
					s_corta.caduca_s = caduca_s, s_corta.cada_s = cada_s;
					s_corta.dicho = Reloj::now();
					s_corta_fallos = 0;
					if (s_invita != codigo) // meanwhile the room was closed, or it has another code
						return DejaLaCorta(true);
				}
				else if (s_invita != codigo)
					return;
				else
				{
					s_sin_v2 = s_sin_v2 || d.fallo == Fallo::SinServidor;
					s_corta_basta = d.fallo == Fallo::SinServidor || d.fallo == Fallo::OtraDireccion || d.fallo == Fallo::Nuestro;
					s_corta_desde = Luego(d, ++s_corta_fallos);
					if (d.fallo == Fallo::Nuestro)
						Registro("Salas abiertas: corto was asked wrong (%s)", d.campo.c_str());
				}
				s_corta_fallo = d.fallo;
				return;
			}
			const std::string cuerpo_va = CuerpoDeCorto(corto, "llave", s_corta.llave);
			std::vector<std::string> llaman;
			int caduca_s = s_corta.caduca_s, cada_s = s_corta.cada_s;
			Pide(candado, "/v2/sigo", &cuerpo_va, kMaxRespuesta, http, cuerpo);
			const Dicho d = LeerSigo(http, cuerpo, caduca_s, cada_s, llaman);
			Quita(cuerpo);
			if (s_corta.corto != corto)
				return;
			s_corta_desde = Reloj::now() + ms(s_plazos.minimo);
			if (d.fallo == Fallo::Ninguno)
			{
				s_corta.caduca_s = caduca_s, s_corta.cada_s = cada_s;
				s_corta.dicho = Reloj::now();
				for (std::string& uno : llaman)
					if (s_vueltas.size() < 8)
						s_vueltas.push_back(std::move(uno));
			}
			else if (d.fallo == Fallo::NoEsta)
				DejaLaCorta(false); // another one, if the room is still here
			else
			{
				s_corta_desde = Luego(d, 0);
				if (Reloj::now() - s_corta.dicho > ms(static_cast<int64_t>(s_corta.caduca_s) * s_plazos.segundo))
				{
					DejaLaCorta(false); // the server has forgotten it by now
					s_corta_fallo = d.fallo;
				}
			}
		}

		bool TocaCorta(Punto& cuando)
		{
			if (s_invita.empty() || s_corta_basta)
				return false;
			cuando = s_corta_desde;
			// Its word brings the ones who can't come in, too; an open room has another one for that.
			if (!s_corta.corto.empty())
				cuando = std::max(cuando, s_corta.dicho + ms(static_cast<int64_t>(s_invita_abierta ? std::max(s_corta.cada_s, 60) : s_corta.cada_s) * s_plazos.segundo));
			return true;
		}

		void Nuevas(std::unique_lock<std::mutex>& candado) // 646
		{
			int http = 0, cada_s = 120;
			std::string cuerpo;
			std::vector<Sala> salas;
			const std::string ruta = "/v2/nuevas?c=" + std::to_string(s_avisa_yo.compilacion);
			Pide(candado, ruta.c_str(), nullptr, kMaxLista, http, cuerpo);
			const Dicho d = LeerNuevas(http, cuerpo, salas, cada_s);
			if (d.fallo == Fallo::Ninguno)
			{
				s_avisa_fallos = 0;
				if (!s_avisa_quieto && !s_quiere && s_invita.empty()) // it didn't become a host meanwhile
					MiraNuevas(salas, false);
			}
			else
			{
				s_sin_v2 = s_sin_v2 || d.fallo == Fallo::SinServidor;
				cada_s = std::max(600 << std::min(s_avisa_fallos++, 3), d.espera_s);
			}
			s_avisa_desde = AvisoEn(static_cast<int64_t>(cada_s) * s_plazos.segundo);
		}

		// When the host's room has something to say. Playing, once: nothing of this runs during a match.
		bool TocaAnunciar(Punto& cuando)
		{
			if (!s_quiere || s_anuncio_basta)
				return false;
			cuando = s_anuncio_desde;
			if (s_mia.id.empty())
				return !s_quiero.jugando;
			if (s_mia.personas != s_quiero.personas || s_mia.jugando != s_quiero.jugando)
				return true;
			if (s_quiero.jugando)
				return false;
			const int cada = s_quiero.personas < s_quiero.lugares ? std::min(s_plazos.sigo, s_mia.cada_s * s_plazos.segundo) : s_mia.cada_s * s_plazos.segundo;
			cuando = std::max(cuando, s_mia.dicho + ms(cada));
			return true;
		}

		void* Hilo(void*)
		{
			if (s_ganchos.hilo)
				s_ganchos.hilo();
			std::unique_lock candado(s_llave_hilo);
			bool abierta = false; // there may be a connection
			Punto ultimo = Reloj::now();
			while (!s_fin)
			{
				const Punto ahora = Reloj::now();
				Punto cuando = Punto::max(), otro{}, otra{};
				void (*que)(std::unique_lock<std::mutex>&) = nullptr;
				const auto Toca = [&](bool si, Punto desde, void (*esto)(std::unique_lock<std::mutex>&)) {
					if (!si || que)
						return;
					if (desde <= ahora)
						que = esto;
					else
						cuando = std::min(cuando, desde);
				};
				if (!s_vueltas.empty())
				{
					if (s_vuelta_desde <= ahora)
					{
						std::string codigo = std::move(s_vueltas.front());
						s_vueltas.pop_front();
						s_vuelta_desde = ahora + ms(s_plazos.entre_vueltas);
						candado.unlock();
						if (s_ganchos.vuelta)
							s_ganchos.vuelta(codigo);
						Quita(codigo);
						candado.lock();
						continue;
					}
					cuando = std::min(cuando, s_vuelta_desde);
				}
				const bool anunciar = TocaAnunciar(otro), cortar = !s_sin_v2 && TocaCorta(otra);
				const bool avisar = s_avisa && !s_sin_v2 && !s_avisa_quieto && !s_mirando && !s_quiere && s_invita.empty();
				if (!s_sabe)
				{
					Toca(s_mirando || s_busca || !s_pide.empty() || anunciar || cortar, s_base_desde, BuscaServidor);
					Toca(avisar, std::max(s_base_desde, s_avisa_desde), BuscaServidor);
				}
				else if (!s_base.empty())
				{
					Toca(!s_pide.empty(), Punto{}, PideEntrada);
					Toca(!s_llama_id.empty(), s_llama_desde, PideLlamar);
					Toca(!s_cerrar.empty(), s_cerrar_desde, Cierra);
					Toca(anunciar, otro, Anuncia);
					Toca(cortar, otra, Corta);
					Toca(s_mirando || s_busca, s_lista_desde, PideLista);
					Toca(avisar, s_avisa_desde, Nuevas);
				}
				if (que)
				{
					abierta = s_ocupado = true;
					que(candado);
					s_ocupado = false;
					ultimo = Reloj::now();
				}
				// Without a server, or without a way to know, whoever waits is told.
				if ((s_sabe && s_base.empty()) || (!s_sabe && s_base_fallos > 0))
				{
					const Fallo por = s_sabe ? Fallo::SinServidor : Fallo::NoContesta;
					if (!s_pide.empty())
						s_pide.clear(), s_entrada = Entrada::No, s_entrada_fallo = por;
					if (s_quiere)
						s_anuncio_fallo = por;
					if (!s_invita.empty())
						s_corta_fallo = por;
					if (s_lista.buscando || s_lista.fallo != por)
						s_lista.buscando = false, s_lista.fallo = por, s_lista.vez++;
				}
				s_listo.notify_all();
				if (que)
					continue;
				if (abierta)
				{
					if (ahora - ultimo >= ms(s_plazos.ocioso))
					{
						abierta = false;
						candado.unlock();
						if (s_ganchos.soltar)
							s_ganchos.soltar();
						candado.lock();
						continue;
					}
					cuando = std::min(cuando, ultimo + ms(s_plazos.ocioso));
				}
				if (cuando == Punto::max())
					s_hay.wait(candado);
				else
					s_hay.wait_for(candado, cuando - ahora);
			}
			candado.unlock();
			if (abierta && s_ganchos.soltar)
				s_ganchos.soltar();
			return nullptr;
		}

		// With s_llave_hilo.
		void Despierta()
		{
			if (!s_vivo && !s_fin)
			{
				pthread_attr_t attr;
				if (pthread_attr_init(&attr) != 0)
					return;
				pthread_attr_setstacksize(&attr, 512 * 1024);
				s_vivo = pthread_create(&s_hilo, &attr, Hilo, nullptr) == 0;
				pthread_attr_destroy(&attr);
				if (!s_vivo)
					Registro("Salas abiertas: no thread");
			}
			s_hay.notify_all();
		}
	} // namespace

	void Preparar(const Ganchos& ganchos, const std::string& donde, const Plazos& plazos)
	{
		std::lock_guard candado(s_llave_hilo);
		s_ganchos = ganchos;
		s_donde = donde;
		s_plazos = plazos;
	}

	void Parar()
	{
		{
			std::lock_guard candado(s_llave_hilo);
			s_fin = true;
			s_hay.notify_all();
		}
		if (s_vivo)
			pthread_join(s_hilo, nullptr);
		std::lock_guard candado(s_llave_hilo);
		s_vivo = s_fin = s_sabe = s_mirando = s_busca = s_quiere = s_anuncio_basta = false;
		s_sin_v2 = s_pide_corto = s_llama_corto = s_corta_basta = s_avisa = s_avisadas_leidas = false;
		s_avisa_quieto = s_hay_aviso = false;
		s_invita.clear(), s_corta = {}, s_avisadas.clear();
		s_corta_fallo = Fallo::Ninguno;
		s_para_mi = s_avisa_fallos = s_corta_fallos = 0;
		s_corta_desde = s_avisa_desde = s_aviso_en = {};
		s_base.clear();
		s_base_desde = s_base_antes = s_lista_desde = s_lista_antes = s_lista_bien = s_llama_desde = s_anuncio_desde = s_cerrar_desde = s_vuelta_desde = {};
		s_base_fallos = s_lista_fallos = s_cerrar_veces = 0;
		s_lista = {};
		s_entrada = Entrada::Nada;
		s_pide.clear(), s_llama_id.clear(), s_llama_codigo.clear(), s_llamada.clear();
		s_mia = {};
		s_cerrar.clear();
		s_vueltas.clear();
		s_anuncio_fallo = Fallo::Ninguno;
	}

	void Buscar()
	{
		std::lock_guard candado(s_llave_hilo);
		if (s_busca || (s_sabe && s_base.empty()) || (!s_lista.buscando && s_lista.fallo == Fallo::Ninguno && Reloj::now() - s_lista_bien < ms(60 * s_plazos.segundo)))
			return;
		s_busca = true;
		s_base_desde = std::min(s_base_desde, s_base_antes);
		s_lista_desde = std::min(s_lista_desde, s_lista_antes);
		Despierta();
	}

	void Mirar(bool si)
	{
		std::lock_guard candado(s_llave_hilo);
		if (s_mirando == si)
			return;
		s_mirando = si;
		s_toco = Reloj::now();
		if (si)
		{
			s_lista_desde = std::min(s_lista_desde, s_lista_antes);
			s_base_desde = std::min(s_base_desde, s_base_antes);
			Despierta();
		}
	}

	void Toco()
	{
		std::lock_guard candado(s_llave_hilo);
		const bool vuelve = s_mirando && Quieto();
		s_toco = Reloj::now();
		if (!vuelve)
			return;
		s_lista_desde = std::min(s_lista_desde, s_lista_antes);
		Despierta();
	}

	uint32_t VezLista()
	{
		std::lock_guard candado(s_llave_hilo);
		return s_lista.vez;
	}

	Lista VerLista()
	{
		std::lock_guard candado(s_llave_hilo);
		return s_lista;
	}

	Fallo Servidor()
	{
		std::lock_guard candado(s_llave_hilo);
		return s_sabe ? (s_base.empty() ? Fallo::SinServidor : Fallo::Ninguno) : s_base_fallos ? Fallo::NoContesta : Fallo::Ninguno;
	}

	bool HayLista()
	{
		std::lock_guard candado(s_llave_hilo);
		return !s_base.empty() && !s_lista.buscando && s_lista.fallo == Fallo::Ninguno;
	}

	static void Pedir(const std::string& id, int compilacion, bool corto)
	{
		std::lock_guard candado(s_llave_hilo);
		s_pide_vez++;
		Quita(s_entrada_codigo);
		s_pide = id;
		s_pide_compilacion = compilacion;
		s_pide_corto = corto;
		s_entrada = id.empty() ? Entrada::Nada : Entrada::Pidiendo; // empty: the player doesn't want it any more
		s_llamada.clear(), s_llama_id.clear();
		Quita(s_llama_codigo);
		if (id.empty())
			return;
		if (corto) // the player wrote it now: it's looked for once more, though it didn't answer a while ago
			s_base_desde = std::min(s_base_desde, s_base_antes);
		Despierta();
	}
	void Pedir(const std::string& id, int compilacion) { Pedir(id, compilacion, false); }
	void PedirCorto(const std::string& corto) { Pedir(corto, 0, true); }

	Entrada VerEntrada(std::string& codigo, Fallo& fallo)
	{
		std::lock_guard candado(s_llave_hilo);
		const Entrada e = s_entrada;
		if (e == Entrada::Codigo || e == Entrada::No)
		{
			codigo = s_entrada_codigo;
			fallo = s_entrada_fallo;
			Quita(s_entrada_codigo);
			s_entrada = Entrada::Nada;
		}
		return e;
	}

	void Llamar(const std::string& id, const std::string& codigo, bool corto)
	{
		std::lock_guard candado(s_llave_hilo);
		if (id.empty() || codigo.empty() || s_llamada == id)
			return;
		s_llamada = s_llama_id = id;
		s_llama_codigo = codigo;
		s_llama_corto = corto;
		s_llama_desde = {};
		Despierta();
	}

	void Anunciar(const Anuncio& a)
	{
		std::lock_guard candado(s_llave_hilo);
		const bool otra = !s_quiere || s_quiero.codigo != a.codigo;
		if (!otra && s_quiero.personas == a.personas && s_quiero.jugando == a.jugando)
			return;
		if (otra)
		{
			if (!s_mia.id.empty() && s_mia.codigo != a.codigo)
				DejaLaMia(true);
			s_anuncio_fallo = Fallo::Ninguno;
			s_anuncio_basta = false;
			s_vueltas.clear();
		}
		s_quiero = a;
		s_quiere = true;
		Despierta();
	}

	void Retirar()
	{
		std::lock_guard candado(s_llave_hilo);
		if (!s_quiere && s_mia.id.empty())
			return;
		s_quiere = s_anuncio_basta = false;
		s_anuncio_fallo = Fallo::Ninguno;
		Quita(s_quiero.codigo);
		s_vueltas.clear();
		// Playing nothing is said for the whole match: by now the server may have forgotten it, and there's nothing to close.
		DejaLaMia(Reloj::now() - s_mia.dicho < ms(static_cast<int64_t>(s_mia.caduca_s) * s_plazos.segundo));
		if (!s_cerrar.empty())
			Despierta();
	}

	bool Despedir(int espera_ms)
	{
		std::unique_lock candado(s_llave_hilo);
		if (!s_vivo)
			return true;
		return s_listo.wait_for(candado, ms(espera_ms), [] { return s_cerrar.empty() && !s_ocupado; });
	}

	EnLista VerAnuncio()
	{
		std::lock_guard candado(s_llave_hilo);
		return {s_quiere, !s_mia.id.empty(), s_anuncio_fallo, s_mia.id};
	}

	void Invitar(const std::string& codigo, bool abierta)
	{
		std::lock_guard candado(s_llave_hilo);
		s_invita_abierta = abierta;
		if (s_invita == codigo)
			return;
		const bool habia = !s_corta.corto.empty();
		DejaLaCorta(true);
		Quita(s_invita);
		s_invita = codigo;
		s_invita_en = Reloj::now();
		s_corta_fallo = Fallo::Ninguno;
		s_corta_basta = false;
		s_corta_fallos = 0;
		s_corta_desde = {};
		if (!codigo.empty())
			s_base_desde = std::min(s_base_desde, s_base_antes);
		if (habia || (!codigo.empty() && !s_sin_v2))
			Despierta();
	}

	Invitacion VerInvitacion(const std::string& codigo)
	{
		std::lock_guard candado(s_llave_hilo);
		Invitacion i;
		if (codigo.empty() || s_invita != codigo)
			return i;
		i.fallo = s_sin_v2 ? Fallo::SinServidor : s_corta_fallo;
		if (s_corta.codigo == codigo)
			i.corto = s_corta.corto;
		i.pidiendo = i.corto.empty() && i.fallo == Fallo::Ninguno && Reloj::now() - s_invita_en < ms(6 * s_plazos.segundo);
		return i;
	}

	void Avisar(bool si, const Yo& yo)
	{
		std::lock_guard candado(s_llave_hilo);
		if (si && !s_avisa)
			s_avisa_desde = std::max(s_avisa_desde, AvisoEn(s_plazos.primer_aviso));
		s_avisa = si;
		s_avisa_yo = yo;
		if (si)
			Despierta();
		else
			s_para_mi = 0, s_hay_aviso = false;
	}

	void AvisosQuietos(bool si)
	{
		if (s_avisa_quieto.exchange(si) == si)
			return;
		std::lock_guard candado(s_llave_hilo);
		if (si)
			s_hay_aviso = false;
		s_hay.notify_all();
	}

	bool VerAviso(Aviso& a)
	{
		if (!s_hay_aviso.load(std::memory_order_relaxed))
			return false;
		const std::unique_lock candado(s_llave_hilo, std::try_to_lock); // a game's frame doesn't wait for this
		if (!candado.owns_lock() || !s_hay_aviso.exchange(false) || Reloj::now() - s_aviso_en > ms(180ll * s_plazos.segundo)) // it waited for a movie: by now it may be full
			return false;
		a = std::move(s_aviso);
		return true;
	}

	bool LaUnica(Sala& sala, std::string& titulo)
	{
		std::lock_guard candado(s_llave_hilo);
		if (ParaMi() != 1)
			return false;
		sala = s_unica;
		titulo = s_unica_titulo;
		return true;
	}

	int ParaMi()
	{
		const int cuantas = s_para_mi.load(std::memory_order_relaxed);
		return cuantas > 0 && Milis() < s_para_mi_hasta.load(std::memory_order_relaxed) ? cuantas : 0;
	}
} // namespace ForjaAbiertas
