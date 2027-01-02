// SPDX-License-Identifier: GPL-3.0+
// Forja SX2, 723 in the app (Joseph, 2027-01-01: "un contador profesional para hacer speedrun en los juegos que mida perfecto según las reglas"):
// the speedrun timer. Two times at once, as the boards ask for them: the real one (RTA, the console's own clock: it goes on in Forja's menu, in a
// load and when the game slows down) and the game's (the PS2's refreshes one by one, each one worth what it lasts in a PS2: the time the same run
// would take in a console at full speed). Only the logic, without PS4 headers: tools/crono/prueba.cpp runs it in the PC.
#pragma once

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <string_view>
#include <vector>

namespace ForjaCrono
{
	// [Forja] Crono, by game: 0 no, 1 yes, 2 speedrun mode (nothing that the boards forbid, and the screen says so).
	enum Modo : int { No, Si, Speedrun, Modos };
	// [Forja] CronoBotones: what is held, and the four buttons that go with it.
	enum Botones : int { R3Cruceta, L3Figuras, Formas };
	// [Forja] CronoLugar: the corner of the screen.
	enum Lugar : int { ArribaDerecha, ArribaIzquierda, AbajoDerecha, AbajoIzquierda, Lugares };
	enum class Fase : std::uint8_t { Parado, Corre, Terminado };
	enum class Orden : std::uint8_t { Nada, Marca, Deshace, Termina, Reinicia };

	constexpr std::size_t TramosMax = 200;
	constexpr double MantenerReinicio = 1.0; // seconds holding the button: a run isn't lost by a slip of the thumb
	constexpr double EntreMarcas = 0.3; // seconds: one press that the thumb makes two of is one, as in LiveSplit

	struct Tiempo
	{
		std::int64_t real = 0; // microseconds
		std::int64_t juego = 0;
	};

	// What stops a run from being a clean one, seen while it ran. They stay until it starts again.
	enum Aviso : std::uint32_t
	{
		AvisoEstado = 1u << 0, // a state loaded
		AvisoTrucos = 1u << 1, // cheats on, or a code typed by Forja
		AvisoCpu = 1u << 2, // the PS2's CPU faster or slower than a PS2
		AvisoCuadros = 1u << 3, // frames skipped or made up
		AvisoLimite = 1u << 4, // the speed limit isn't the PS2's
		AvisoReinicio = 1u << 5, // the game started again with the run on
		AvisoLento = 1u << 6, // below 98 % for two seconds or more: the real time isn't what a PS2 would take
		AvisoMitad = 1u << 7, // speedrun mode turned on with the game already begun: what was changed before may still be there
	};

	// What makes a run another kind of run: it never takes the place of one without them. With the timer alone the player's settings are the player's;
	// in speedrun mode, all but a slow game: that costs time, it doesn't save it.
	constexpr std::uint32_t Graves = AvisoEstado | AvisoTrucos | AvisoLimite | AvisoReinicio;
	constexpr std::uint32_t GravesSpeedrun = Graves | AvisoCpu | AvisoCuadros | AvisoMitad;

	// How long a PS2 refresh lasts, in picoseconds: whole numbers, so that hours of them don't drift.
	inline std::int64_t Picos(double hz)
	{
		return hz > 1.0 ? static_cast<std::int64_t>(1.0e12 / hz + 0.5) : 0;
	}

	// 1:23:45.67, 23:45.67 or 5.67: hundredths, cut and not rounded (59.999 is 59.99, never 60.00).
	inline std::string Texto(std::int64_t us, bool milesimas = false)
	{
		const bool menos = us < 0;
		const std::int64_t ms = (menos ? -us : us) / 1000;
		const long long h = ms / 3600000, m = ms / 60000 % 60, s = ms / 1000 % 60;
		char cola[8], out[40];
		std::snprintf(cola, sizeof(cola), milesimas ? "%03d" : "%02d", static_cast<int>(milesimas ? ms % 1000 : ms % 1000 / 10));
		if (h > 0)
			std::snprintf(out, sizeof(out), "%s%lld:%02lld:%02lld.%s", menos ? "-" : "", h, m, s, cola);
		else if (m > 0)
			std::snprintf(out, sizeof(out), "%s%lld:%02lld.%s", menos ? "-" : "", m, s, cola);
		else
			std::snprintf(out, sizeof(out), "%s%lld.%s", menos ? "-" : "", s, cola);
		return out;
	}

	// The difference with the best run: always with its sign.
	inline std::string Diferencia(std::int64_t us)
	{
		const std::string t = Texto(us < 0 ? -us : us);
		return (us < 0 ? "-" : "+") + t;
	}

	// The best run of a game and the best of each of its parts, in real time. In a text file of its own (ForjaCrono::Leer).
	struct Marca
	{
		std::vector<Tiempo> mejor; // the time at each split; the last one is the run's
		std::vector<std::int64_t> tramos; // the best each part ever took, from any run
		unsigned intentos = 0;
		unsigned avisos = 0; // the best run's

		std::int64_t Total() const { return mejor.empty() ? 0 : mejor.back().real; }
		// The best parts one after another, when every part of the best run has one.
		std::int64_t Suma() const
		{
			if (mejor.empty() || tramos.size() < mejor.size())
				return 0;
			std::int64_t total = 0;
			for (std::size_t i = 0; i < mejor.size(); i++)
				total += tramos[i];
			return total;
		}
	};

	inline std::string Escribir(const Marca& m)
	{
		char line[96];
		std::string out = "forja-crono 1\n";
		std::snprintf(line, sizeof(line), "intentos=%u\navisos=%u\n", m.intentos, m.avisos);
		out += line;
		for (const Tiempo& t : m.mejor)
		{
			std::snprintf(line, sizeof(line), "marca=%lld,%lld\n", static_cast<long long>(t.real), static_cast<long long>(t.juego));
			out += line;
		}
		for (const std::int64_t t : m.tramos)
		{
			std::snprintf(line, sizeof(line), "tramo=%lld\n", static_cast<long long>(t));
			out += line;
		}
		return out + "fin\n";
	}

	// A file cut half way, or with anything that can't be, is no file: false, and `m` stays as new.
	inline bool Leer(std::string_view text, Marca& m)
	{
		Marca v;
		bool head = false, end = false;
		while (!text.empty())
		{
			const std::size_t n = text.find('\n');
			std::string line(text.substr(0, n));
			text = n == std::string_view::npos ? std::string_view() : text.substr(n + 1);
			if (!line.empty() && line.back() == '\r')
				line.pop_back();
			long long a = 0, b = 0;
			unsigned u = 0;
			if (line == "forja-crono 1")
				head = true;
			else if (line == "fin")
				end = true;
			else if (std::sscanf(line.c_str(), "intentos=%u", &u) == 1)
				v.intentos = u;
			else if (std::sscanf(line.c_str(), "avisos=%u", &u) == 1)
				v.avisos = u;
			else if (std::sscanf(line.c_str(), "marca=%lld,%lld", &a, &b) == 2)
			{
				if (a < 0 || b < 0 || v.mejor.size() >= TramosMax || (!v.mejor.empty() && a < v.mejor.back().real))
					return false;
				v.mejor.push_back({a, b});
			}
			else if (std::sscanf(line.c_str(), "tramo=%lld", &a) == 1)
			{
				if (a < 0 || v.tramos.size() >= TramosMax)
					return false;
				v.tramos.push_back(a);
			}
		}
		if (!head || !end)
			return false;
		m = std::move(v);
		return true;
	}

	// What the screen shows, taken whole.
	struct Vista
	{
		Fase fase = Fase::Parado;
		Tiempo ahora; // `real` as of `reloj`; running, the screen adds what has gone by since
		std::int64_t reloj = 0;
		unsigned tramo = 0; // how many are done
		unsigned tramos = 0; // the best run's, 0 without one
		bool hay_mejor = false, hay_diferencia = false, oro = false, record = false, mejor_sucia = false;
		std::int64_t mejor = 0, suma = 0, diferencia = 0; // the last split against the best run's
		std::int64_t ultimo = 0; // what the last part took
		std::uint32_t avisos = 0;
		float peor = 100.0f;
		unsigned intentos = 0;
	};

	class Crono
	{
	public:
		Marca marca;
		std::uint32_t graves = Graves;

		Fase EnFase() const { return m_fase; }
		std::uint32_t Avisos() const { return m_fase == Fase::Terminado ? m_avisos_al_final : m_avisos; }
		const std::vector<Tiempo>& Tramos() const { return m_hechos; }

		// Each of the PS2's refreshes, with the rate it has now: a game that changes it (PAL to 60 Hz) counts right. This and the next two go on after
		// the end, without showing it: undone, the run never stopped.
		void Refresco(double hz)
		{
			if (m_fase != Fase::Parado)
				m_picos += Picos(hz);
		}
		void Avisa(std::uint32_t aviso)
		{
			if (m_fase != Fase::Parado)
				m_avisos |= aviso;
		}
		// The speed of the last stretch (seconds long).
		void Velocidad(double porciento, double segundos)
		{
			if (m_fase == Fase::Parado || porciento <= 0.0)
				return;
			m_peor = std::min(m_peor, static_cast<float>(porciento));
			m_lento = porciento < 98.0 ? m_lento + segundos : 0.0;
			if (m_lento >= 2.0)
				m_avisos |= AvisoLento;
			// Getting back what a hitch took goes over 100 % for a moment; seconds of it is a game faster than a PS2's.
			m_rapido = porciento > 101.0 ? m_rapido + segundos : 0.0;
			if (m_rapido >= 4.0)
				m_avisos |= AvisoLimite;
		}

		Tiempo Ahora(std::int64_t reloj) const
		{
			if (m_fase == Fase::Terminado)
				return m_hechos.back();
			return m_fase == Fase::Corre ? Tiempo{std::max<std::int64_t>(reloj - m_desde, 0), m_picos / 1000000} : Tiempo{};
		}

		// One of the player's orders. True: the best run or the attempts changed, and the file has to be written.
		bool Haz(Orden orden, std::int64_t reloj)
		{
			switch (orden)
			{
				case Orden::Marca:
					if (m_fase == Fase::Parado)
					{
						Empieza(reloj);
						return true;
					}
					if (m_fase == Fase::Corre && m_hechos.size() + 1 < TramosMax)
						m_hechos.push_back(Ahora(reloj));
					return false;
				case Orden::Deshace: // the last split; finished, the run goes on as if it had never stopped
					if (m_fase == Fase::Terminado)
					{
						const bool guardada = m_record || m_tramos_mejores;
						if (guardada)
							marca = m_antes;
						m_record = m_tramos_mejores = false;
						m_hechos.pop_back();
						m_fase = Fase::Corre;
						return guardada;
					}
					if (m_fase == Fase::Corre && !m_hechos.empty())
						m_hechos.pop_back();
					return false;
				case Orden::Termina:
					if (m_fase != Fase::Corre)
						return false;
					m_hechos.push_back(Ahora(reloj));
					m_avisos_al_final = m_avisos;
					m_peor_al_final = m_peor;
					m_fase = Fase::Terminado;
					return Guarda();
				case Orden::Reinicia:
					if (m_fase == Fase::Parado)
						return false;
					m_fase = Fase::Parado;
					m_hechos.clear();
					m_avisos = 0;
					m_record = m_tramos_mejores = false;
					return false;
				default:
					return false;
			}
		}

		// The player erased the best run: undoing an end doesn't bring it back.
		void BorraMarca()
		{
			marca = {};
			m_antes = {};
			m_record = m_tramos_mejores = false;
		}

		Vista Mira(std::int64_t reloj) const
		{
			Vista v;
			v.fase = m_fase;
			v.ahora = Ahora(reloj);
			v.reloj = reloj;
			v.tramo = static_cast<unsigned>(m_hechos.size());
			// Finished with a record, the screen still compares with the run that it beat.
			const Marca& con = m_fase == Fase::Terminado ? m_antes : marca;
			v.tramos = static_cast<unsigned>(con.mejor.size());
			v.hay_mejor = !marca.mejor.empty();
			v.mejor = marca.Total();
			v.suma = marca.Suma();
			v.mejor_sucia = v.hay_mejor && (marca.avisos & graves) != 0;
			v.avisos = Avisos();
			v.peor = m_fase == Fase::Terminado ? m_peor_al_final : m_peor;
			v.intentos = marca.intentos;
			v.record = m_record;
			if (!m_hechos.empty())
			{
				const std::size_t i = m_hechos.size() - 1;
				v.ultimo = m_hechos[i].real - (i ? m_hechos[i - 1].real : 0);
				// The end is compared with the end, whatever the splits in between.
				const bool fin = m_fase == Fase::Terminado;
				if (fin ? !con.mejor.empty() : i + 1 < con.mejor.size())
				{
					v.hay_diferencia = true;
					v.diferencia = m_hechos[i].real - (fin ? con.mejor.back().real : con.mejor[i].real);
				}
				v.oro = i < con.tramos.size() && v.ultimo < con.tramos[i] && (!fin || m_hechos.size() == con.mejor.size());
			}
			return v;
		}

	private:
		void Empieza(std::int64_t reloj)
		{
			m_fase = Fase::Corre;
			m_desde = reloj;
			m_picos = 0;
			m_avisos = 0;
			m_peor = 100.0f;
			m_lento = m_rapido = 0.0;
			m_hechos.clear();
			m_record = m_tramos_mejores = false;
			marca.intentos++;
		}

		// The run is over: is it the best one? And the best of each part, only when it was split as the best run. One with a state loaded or cheats
		// never beats a clean one, and a clean one always beats it.
		bool Guarda()
		{
			m_antes = marca;
			const bool limpia = (m_avisos & graves) == 0, limpia_la_mejor = marca.mejor.empty() || (marca.avisos & graves) == 0;
			if (!limpia && limpia_la_mejor && !marca.mejor.empty())
			{
				m_record = false;
				return false;
			}
			const bool otra_clase = limpia && !limpia_la_mejor;
			m_record = marca.mejor.empty() || otra_clase || m_hechos.back().real < marca.Total();
			const bool iguales = marca.mejor.empty() || (!otra_clase && marca.mejor.size() == m_hechos.size());
			if (m_record)
			{
				marca.mejor = m_hechos;
				marca.avisos = m_avisos;
				if (!iguales)
					marca.tramos.clear(); // other parts than before: theirs are no use for these
			}
			if (iguales || m_record)
			{
				marca.tramos.resize(m_hechos.size(), INT64_MAX);
				for (std::size_t i = 0; i < m_hechos.size(); i++)
				{
					const std::int64_t tramo = m_hechos[i].real - (i ? m_hechos[i - 1].real : 0);
					if (tramo < marca.tramos[i])
					{
						marca.tramos[i] = tramo;
						m_tramos_mejores = true;
					}
				}
			}
			return m_record || m_tramos_mejores;
		}

		Fase m_fase = Fase::Parado;
		std::int64_t m_desde = 0; // the clock at the start, microseconds
		std::int64_t m_picos = 0; // the game's time, in picoseconds (106 days fit)
		std::vector<Tiempo> m_hechos;
		Marca m_antes; // before this run was kept: for undoing its end
		std::uint32_t m_avisos = 0, m_avisos_al_final = 0;
		float m_peor = 100.0f, m_peor_al_final = 100.0f;
		double m_lento = 0.0, m_rapido = 0.0;
		bool m_record = false, m_tramos_mejores = false;
	};

	// The buttons (after the console's controller, before the game's): what is held and what it makes of the four others.
	struct Mando
	{
		// bits of `pulsados`: 0 R3, 1 L3, 2 right, 3 left, 4 up, 5 down, 6 cross, 7 square, 8 triangle, 9 circle
		enum : std::uint32_t { R3 = 1, L3 = 2, Derecha = 4, Izquierda = 8, Arriba = 16, Abajo = 32, Cruz = 64, Cuadrado = 128, Triangulo = 256, Circulo = 512 };
		std::uint32_t quita = 0; // what the game mustn't get, until it is let go

		Orden Mira(std::uint32_t pulsados, int forma, double ahora)
		{
			const bool figuras = forma == L3Figuras;
			const std::uint32_t tecla = figuras ? L3 : R3;
			const std::uint32_t marca = figuras ? Cruz : Derecha, deshace = figuras ? Cuadrado : Izquierda, termina = figuras ? Triangulo : Arriba,
								reinicia = figuras ? Circulo : Abajo;
			const std::uint32_t cuatro = marca | deshace | termina | reinicia;
			const std::uint32_t nuevos = pulsados & ~m_antes;
			m_antes = pulsados;
			quita &= pulsados;
			Orden orden = Orden::Nada;
			if ((pulsados & (R3 | L3)) == tecla) // both are Forja's menu
			{
				quita |= nuevos & cuatro;
				if (nuevos & marca)
				{
					orden = ahora - m_ultima >= EntreMarcas ? Orden::Marca : Orden::Nada;
					m_ultima = ahora;
				}
				else if (nuevos & termina)
					orden = Orden::Termina;
				else if (nuevos & deshace)
					orden = Orden::Deshace;
				if (nuevos & reinicia)
					m_reinicio = ahora;
				if (orden == Orden::Nada && m_reinicio >= 0.0 && (pulsados & reinicia) && ahora - m_reinicio >= MantenerReinicio)
				{
					m_reinicio = -1.0;
					orden = Orden::Reinicia;
				}
			}
			if ((pulsados & reinicia) == 0 || (pulsados & tecla) == 0)
				m_reinicio = -1.0;
			return orden;
		}

		// The menu is open, or the game isn't getting the controller: what is held now was pressed for something else.
		void Olvida(std::uint32_t pulsados)
		{
			m_antes = pulsados;
			m_reinicio = -1.0;
			quita = 0;
		}

	private:
		std::uint32_t m_antes = 0;
		double m_reinicio = -1.0, m_ultima = -1.0;
	};
} // namespace ForjaCrono
