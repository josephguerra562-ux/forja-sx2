// SPDX-License-Identifier: GPL-3.0+
// Forja SX2, 723 in the app: the speedrun timer's logic (pcsx2/ForjaCrono.h), run in the PC.
//   g++ -std=c++20 -Wall -Wextra -I pcsx2 tools/crono/prueba.cpp -o prueba && ./prueba
#include "ForjaCrono.h"

using namespace ForjaCrono;

static int s_mal = 0, s_bien = 0;
static void Es(bool bien, const char* que)
{
	(bien ? s_bien : s_mal)++;
	if (!bien)
		std::printf("MAL: %s\n", que);
}
#define ES(x) Es((x), #x)

static constexpr std::int64_t S = 1000000;

static void Textos()
{
	ES(Texto(0) == "0.00");
	ES(Texto(59999999) == "59.99"); // cut, never 60.00
	ES(Texto(60 * S) == "1:00.00");
	ES(Texto(3599 * S + 999999) == "59:59.99");
	ES(Texto(3600 * S) == "1:00:00.00");
	ES(Texto(100 * 3600 * S + 62 * S + 30000) == "100:01:02.03");
	ES(Texto(5678901, true) == "5.678");
	ES(Diferencia(-1500000) == "-1.50" && Diferencia(1500000) == "+1.50" && Diferencia(0) == "+0.00");
}

static void Cuadros()
{
	// An hour of refreshes is an hour: NTSC at PCSX2's 59.94 and the exact 60000/1001, and PAL's 50.
	for (const double hz : {59.94, 60000.0 / 1001.0, 50.0, 49.76, 59.82})
	{
		Crono c;
		c.Haz(Orden::Marca, 0);
		const long cuadros = static_cast<long>(hz * 36000.0);
		for (long i = 0; i < cuadros; i++)
			c.Refresco(hz);
		const double debe = cuadros / hz * 1.0e6;
		const double mide = static_cast<double>(c.Ahora(1).juego);
		ES(debe - mide < 20.0 && mide - debe < 20.0); // ten hours, 20 millionths of a second
	}
	// A game that goes from 50 to 60 Hz half way.
	Crono c;
	c.Haz(Orden::Marca, 0);
	for (int i = 0; i < 500; i++)
		c.Refresco(50.0);
	for (int i = 0; i < 600; i++)
		c.Refresco(60.0);
	ES(c.Ahora(0).juego > 20 * S - 3 && c.Ahora(0).juego < 20 * S + 3);
	// Stopped, a refresh counts for nothing.
	Crono d;
	d.Refresco(50.0);
	d.Haz(Orden::Marca, 0);
	ES(d.Ahora(0).juego == 0);
	ES(Picos(0.0) == 0);
}

static void Partida()
{
	Crono c;
	ES(!c.Haz(Orden::Termina, 5) && !c.Haz(Orden::Deshace, 5) && !c.Haz(Orden::Reinicia, 5) && c.EnFase() == Fase::Parado);
	ES(c.Haz(Orden::Marca, 10 * S)); // the attempt counts
	ES(c.marca.intentos == 1 && c.EnFase() == Fase::Corre && c.Ahora(12 * S).real == 2 * S);
	c.Haz(Orden::Marca, 40 * S);
	c.Haz(Orden::Marca, 50 * S);
	ES(c.Tramos().size() == 2);
	c.Haz(Orden::Deshace, 51 * S);
	ES(c.Tramos().size() == 1);
	c.Haz(Orden::Marca, 60 * S);
	ES(c.Haz(Orden::Termina, 110 * S)); // the first: 100 s, parts of 30, 20 and 50
	ES(c.EnFase() == Fase::Terminado && c.marca.Total() == 100 * S && c.marca.Suma() == 100 * S);
	ES(c.Ahora(999 * S).real == 100 * S); // stands still
	Vista v = c.Mira(999 * S);
	ES(v.record && !v.hay_diferencia && v.hay_mejor && v.mejor == 100 * S && v.ultimo == 50 * S);

	// A worse one with a better part: the best run stays, the sum goes down.
	c.Haz(Orden::Reinicia, 120 * S);
	ES(c.EnFase() == Fase::Parado && c.Tramos().empty());
	c.Haz(Orden::Marca, 200 * S);
	c.Haz(Orden::Marca, 225 * S); // 25, gold
	v = c.Mira(225 * S);
	ES(v.hay_diferencia && v.diferencia == -5 * S && v.oro && v.tramos == 3 && v.tramo == 1);
	c.Haz(Orden::Marca, 250 * S); // 25, worse
	v = c.Mira(250 * S);
	ES(v.hay_diferencia && v.diferencia == 0 && !v.oro);
	ES(c.Haz(Orden::Termina, 310 * S)); // 110 s
	v = c.Mira(0);
	ES(!v.record && v.hay_diferencia && v.diferencia == 10 * S);
	ES(c.marca.Total() == 100 * S && c.marca.Suma() == 95 * S && c.marca.intentos == 2);

	// Undoing the end gives back what it had written, and the run goes on with its real time.
	ES(c.Haz(Orden::Deshace, 315 * S));
	ES(c.EnFase() == Fase::Corre && c.marca.Suma() == 100 * S && c.marca.Total() == 100 * S && c.marca.intentos == 2);
	ES(c.Ahora(320 * S).real == 120 * S && c.Tramos().size() == 2);
	ES(c.Haz(Orden::Termina, 330 * S));
	ES(c.marca.Suma() == 95 * S);

	// A record with other splits: its parts take the place of the old ones, and never mix.
	c.Haz(Orden::Reinicia, 0);
	c.Haz(Orden::Marca, 0);
	ES(c.Haz(Orden::Termina, 90 * S));
	v = c.Mira(0);
	ES(v.record && v.hay_diferencia && v.diferencia == -10 * S && !v.oro); // against the run it beat
	ES(c.marca.mejor.size() == 1 && c.marca.tramos.size() == 1 && c.marca.Suma() == 90 * S);
	// Undone, the old record is back.
	ES(c.Haz(Orden::Deshace, 95 * S));
	ES(c.marca.Total() == 100 * S && c.marca.mejor.size() == 3 && c.marca.Suma() == 95 * S);
	c.Haz(Orden::Termina, 105 * S); // 105: no record, and other splits
	ES(c.marca.Total() == 100 * S && c.marca.Suma() == 95 * S && !c.Mira(0).record);
	ES(!c.Haz(Orden::Deshace, 106 * S)); // nothing had been kept: nothing to write

	// The game's time goes on after undoing the end.
	c.Haz(Orden::Reinicia, 0);
	c.Haz(Orden::Marca, 0);
	for (int i = 0; i < 50; i++)
		c.Refresco(50.0);
	c.Haz(Orden::Termina, 200 * S);
	c.Haz(Orden::Deshace, 201 * S);
	c.Refresco(50.0);
	ES(c.Ahora(202 * S).juego == S + 20000);

	// And what the PS2 ran between the end and its undoing counts: the run never stopped.
	c.Haz(Orden::Reinicia, 0);
	c.Haz(Orden::Marca, 0);
	for (int i = 0; i < 5000; i++)
		c.Refresco(50.0);
	c.Haz(Orden::Termina, 100 * S);
	for (int i = 0; i < 1500; i++)
		c.Refresco(50.0);
	ES(c.Ahora(130 * S).juego == 100 * S && c.Ahora(130 * S).real == 100 * S); // finished, it stands still
	c.Haz(Orden::Deshace, 130 * S);
	for (int i = 0; i < 500; i++)
		c.Refresco(50.0);
	ES(c.Ahora(140 * S).real == 140 * S && c.Ahora(140 * S).juego == 140 * S);
}

// A run with a state loaded or cheats never takes the place of a clean one.
static void Limpias()
{
	const auto Corre = [](Crono& c, std::int64_t dura, std::uint32_t avisos) {
		c.Haz(Orden::Reinicia, 0);
		c.Haz(Orden::Marca, 0);
		c.Haz(Orden::Marca, dura / 2);
		c.Avisa(avisos);
		return c.Haz(Orden::Termina, dura);
	};
	Crono c;
	ES(Corre(c, 100 * S, AvisoEstado) && c.Mira(0).record && c.Mira(0).mejor_sucia); // the only one there is
	ES(Corre(c, 90 * S, AvisoEstado) && c.marca.Total() == 90 * S); // against its own kind, the fastest
	ES(Corre(c, 300 * S, 0) && c.Mira(0).record && !c.Mira(0).mejor_sucia && c.marca.Total() == 300 * S); // clean and slower: the best
	ES(c.marca.Suma() == 300 * S && c.marca.tramos[0] == 150 * S); // the other's parts aren't of this kind
	ES(!Corre(c, 50 * S, AvisoTrucos) && !c.Mira(0).record && c.marca.Total() == 300 * S && c.marca.Suma() == 300 * S);
	ES(!c.Haz(Orden::Deshace, 51 * S) && c.marca.Total() == 300 * S);
	ES(Corre(c, 200 * S, AvisoLento | AvisoCpu) && c.marca.Total() == 200 * S); // the timer alone: the player's CPU is the player's
	c = {};
	c.graves = GravesSpeedrun;
	ES(Corre(c, 200 * S, AvisoLento) && !c.Mira(0).mejor_sucia);
	ES(!Corre(c, 100 * S, AvisoCpu) && !Corre(c, 100 * S, AvisoCuadros) && !Corre(c, 100 * S, AvisoMitad) && c.marca.Total() == 200 * S);
	// A warning that came after the end counts only if the end is undone.
	c = {};
	c.Haz(Orden::Marca, 0);
	c.Haz(Orden::Termina, 10 * S);
	c.Avisa(AvisoEstado);
	c.Velocidad(50.0, 1.0);
	ES(c.Avisos() == 0 && c.marca.avisos == 0 && c.Mira(0).peor == 100.0f);
	c.Haz(Orden::Deshace, 11 * S);
	ES(c.Avisos() == AvisoEstado && c.Mira(0).peor == 50.0f);
	c.Haz(Orden::Termina, 12 * S);
	ES(c.Avisos() == AvisoEstado && c.marca.avisos == AvisoEstado);
}

static void Avisos()
{
	Crono c;
	c.Avisa(AvisoEstado);
	ES(c.Avisos() == 0); // nothing before the start
	c.Haz(Orden::Marca, 0);
	c.Velocidad(97.0, 1.0);
	ES(c.Avisos() == 0);
	c.Velocidad(99.0, 1.0);
	c.Velocidad(97.0, 1.0);
	ES(c.Avisos() == 0); // it has to be two seconds together
	c.Velocidad(97.0, 1.0);
	ES(c.Avisos() == AvisoLento);
	{
		Crono d;
		d.Haz(Orden::Marca, 0);
		for (int i = 0; i < 3; i++)
			d.Velocidad(106.0, 1.0); // getting back what a hitch took
		d.Velocidad(100.4, 1.0);
		for (int i = 0; i < 3; i++)
			d.Velocidad(106.0, 1.0);
		ES(d.Avisos() == 0);
		d.Velocidad(106.0, 1.0);
		ES(d.Avisos() == AvisoLimite);
		d.Haz(Orden::Reinicia, S);
		d.Haz(Orden::Marca, 2 * S);
		d.Velocidad(106.0, 1.0);
		ES(d.Avisos() == 0);
	}
	c.Avisa(AvisoTrucos);
	c.Haz(Orden::Termina, S);
	c.Avisa(AvisoEstado);
	ES(c.Avisos() == (AvisoLento | AvisoTrucos) && c.marca.avisos == (AvisoLento | AvisoTrucos));
	ES(c.Mira(0).peor == 97.0f);
	c.Haz(Orden::Reinicia, 0);
	c.Haz(Orden::Marca, 0);
	ES(c.Avisos() == 0);
}

static void Archivo()
{
	Crono c;
	c.Haz(Orden::Marca, 0);
	c.Haz(Orden::Marca, 7 * S + 1);
	c.Haz(Orden::Termina, 9 * S);
	const std::string t = Escribir(c.marca);
	Marca m;
	ES(Leer(t, m) && Escribir(m) == t && m.Total() == 9 * S && m.intentos == 1);
	// Cut anywhere, it is either whole or nothing.
	for (std::size_t i = 0; i + 1 < t.size(); i++)
	{
		Marca x;
		x.intentos = 77;
		if (Leer(std::string_view(t).substr(0, i), x))
			ES(Escribir(x) == t);
		else
			ES(x.intentos == 77);
	}
	Marca x;
	ES(!Leer("", x) && !Leer("fin\n", x) && !Leer("forja-crono 1\nmarca=-4,0\nfin\n", x) && !Leer("forja-crono 1\nmarca=9,0\nmarca=3,0\nfin\n", x));
	ES(!Leer("forja-crono 1\ntramo=-1\nfin\n", x));
	std::string largo = "forja-crono 1\n";
	for (int i = 0; i < 500; i++)
		largo += "tramo=1\n";
	ES(!Leer(largo + "fin\n", x));
	ES(Leer("forja-crono 1\r\nintentos=3\r\nfin\r\n", x) && x.intentos == 3); // edited in Windows
}

static void Muchos()
{
	Crono c;
	c.Haz(Orden::Marca, 0);
	for (int i = 1; i < 1000; i++)
		c.Haz(Orden::Marca, i * S);
	ES(c.Tramos().size() == TramosMax - 1);
	c.Haz(Orden::Termina, 2000 * S);
	Marca m;
	ES(c.Tramos().size() == TramosMax && Leer(Escribir(c.marca), m) && m.mejor.size() == TramosMax);
	c.Mira(0);
	ES(c.Ahora(0).real == 2000 * S);
}

static void Borrada() // "Borrar la mejor marca", and then the end undone
{
	Crono c;
	c.Haz(Orden::Marca, 0);
	c.Haz(Orden::Termina, 100 * S);
	c.Haz(Orden::Reinicia, 100 * S);
	c.Haz(Orden::Marca, 200 * S);
	c.Haz(Orden::Termina, 290 * S);
	ES(c.marca.Total() == 90 * S);
	c.BorraMarca();
	ES(c.marca.mejor.empty() && !c.Mira(290 * S).record && !c.Mira(290 * S).hay_mejor && !c.Mira(290 * S).hay_diferencia);
	ES(!c.Haz(Orden::Deshace, 291 * S) && c.marca.mejor.empty() && c.EnFase() == Fase::Corre); // the one of 100 s doesn't come back
	ES(c.Haz(Orden::Termina, 300 * S) && c.marca.Total() == 100 * S && c.Mira(300 * S).record);
}

static void Pulsaciones()
{
	using M = Mando;
	M m;
	ES(m.Mira(M::Derecha, R3Cruceta, 0.0) == Orden::Nada && m.quita == 0); // alone, it is the game's
	ES(m.Mira(M::Derecha | M::R3, R3Cruceta, 0.1) == Orden::Nada && m.quita == 0); // it was held before R3: still the game's
	m.Mira(0, R3Cruceta, 0.2);
	ES(m.Mira(M::R3, R3Cruceta, 0.3) == Orden::Nada);
	ES(m.Mira(M::R3 | M::Derecha, R3Cruceta, 0.4) == Orden::Marca && m.quita == M::Derecha);
	ES(m.Mira(M::R3 | M::Derecha, R3Cruceta, 0.5) == Orden::Nada && m.quita == M::Derecha); // once
	ES(m.Mira(M::Derecha, R3Cruceta, 0.6) == Orden::Nada && m.quita == M::Derecha); // R3 let go first: still not the game's
	ES(m.Mira(0, R3Cruceta, 0.7) == Orden::Nada && m.quita == 0);
	ES(m.Mira(M::R3 | M::Izquierda, R3Cruceta, 0.8) == Orden::Deshace);
	ES(m.Mira(M::R3 | M::Arriba, R3Cruceta, 0.9) == Orden::Termina);
	// Starting again needs a second, and only once.
	m.Mira(M::R3, R3Cruceta, 1.0);
	ES(m.Mira(M::R3 | M::Abajo, R3Cruceta, 1.1) == Orden::Nada);
	ES(m.Mira(M::R3 | M::Abajo, R3Cruceta, 2.0) == Orden::Nada);
	ES(m.Mira(M::R3 | M::Abajo, R3Cruceta, 2.2) == Orden::Reinicia);
	ES(m.Mira(M::R3 | M::Abajo, R3Cruceta, 9.0) == Orden::Nada);
	m.Mira(M::R3, R3Cruceta, 9.1);
	m.Mira(M::R3 | M::Abajo, R3Cruceta, 9.2);
	m.Mira(M::R3, R3Cruceta, 9.5);
	ES(m.Mira(M::R3 | M::Abajo, R3Cruceta, 10.4) == Orden::Nada); // let go in between: from the start
	// Both sticks are Forja's menu.
	m.Mira(0, R3Cruceta, 11.0);
	ES(m.Mira(M::R3 | M::L3 | M::Derecha, R3Cruceta, 11.1) == Orden::Nada);
	// Two presses that the thumb makes of one; and what was held when the menu closed isn't an order.
	m.Mira(M::R3, R3Cruceta, 11.2);
	ES(m.Mira(M::R3 | M::Derecha, R3Cruceta, 11.3) == Orden::Marca);
	m.Mira(M::R3, R3Cruceta, 11.35);
	ES(m.Mira(M::R3 | M::Derecha, R3Cruceta, 11.4) == Orden::Nada && m.quita == M::Derecha);
	m.Mira(M::R3, R3Cruceta, 11.6);
	ES(m.Mira(M::R3 | M::Derecha, R3Cruceta, 11.75) == Orden::Marca);
	m.Olvida(M::R3 | M::Arriba);
	ES(m.quita == 0 && m.Mira(M::R3 | M::Arriba, R3Cruceta, 11.8) == Orden::Nada);
	// The other set.
	m.Mira(0, L3Figuras, 12.0);
	ES(m.Mira(M::L3 | M::Cruz, L3Figuras, 12.1) == Orden::Marca && m.quita == M::Cruz);
	ES(m.Mira(M::L3 | M::Derecha, L3Figuras, 12.2) == Orden::Nada && m.quita == 0);
	ES(m.Mira(M::L3 | M::Triangulo, L3Figuras, 12.3) == Orden::Termina);
	ES(m.Mira(M::R3 | M::Cruz, L3Figuras, 12.4) == Orden::Nada);
}

int main()
{
	Textos();
	Cuadros();
	Partida();
	Limpias();
	Borrada();
	Avisos();
	Archivo();
	Muchos();
	Pulsaciones();
	std::printf("%d bien, %d mal\n", s_bien, s_mal);
	return s_mal != 0;
}
