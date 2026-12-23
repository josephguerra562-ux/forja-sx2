// SPDX-License-Identifier: GPL-3.0+
// Prueba en la PC de pcsx2/ForjaIopProtocolo.h ("IOP en paralelo", la 336 de la app), el mismo código que usa el emulador. El IOP de
// aquí es de mentira: bloques de largo seudoaleatorio que cambian una memoria sin candados ni atómicas, para que ThreadSanitizer vea
// cualquier cruce sin juntar. Se compila y corre con probar.sh.
//
// Comprueba, en cada junta y al final:
//   - los ciclos que corrió el IOP más los que debe son los que avanzó el EE (nada se pierde ni se repite);
//   - el atraso nunca pasa del tope más un paso;
//   - cada aviso pedido se atiende una sola vez;
//   - en serie (publicar y juntar) el resultado es idéntico, byte a byte, al de correr los turnos en el hilo del EE;
//   - los cambios de lado, el dormir y el despertar no cuelgan ni pierden avisos;
//   - la prueba de la pila distingue los dos hilos.

#include "../../pcsx2/ForjaIopProtocolo.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <semaphore.h>
#include <thread>
#include <unistd.h>

using u8 = uint8_t;
using u32 = uint32_t;
using u64 = uint64_t;
using s64 = int64_t;

#define COMPROBAR(x) \
	do \
	{ \
		if (!(x)) \
		{ \
			std::printf("FALLO: %s (linea %d)\n", #x, __LINE__); \
			std::fflush(stdout); \
			std::abort(); \
		} \
	} while (0)

struct Azar
{
	u64 s;
	u32 operator()()
	{
		s ^= s << 13;
		s ^= s >> 7;
		s ^= s << 17;
		return static_cast<u32>(s >> 16);
	}
};

struct Mundo
{
	static constexpr u64 kMinimo = 512, kTope = 8192;
	static u64 kGiroDormir, kGiroJuntar; // ns

	static void Turno(s64& debe);
	static void Pausa() { __builtin_ia32_pause(); }
	static void Siesta() { usleep(50); }
	static u64 Ticks()
	{
		return static_cast<u64>(std::chrono::steady_clock::now().time_since_epoch().count());
	}
	static void Dormir()
	{
		s_dormidas++;
		while (sem_wait(&s_sema) != 0)
			;
	}
	static void Despertar()
	{
		s_despiertos++;
		sem_post(&s_sema);
	}

	static sem_t s_sema;
	static u64 s_dormidas; // del IOP
	static u64 s_despiertos; // del EE
};
u64 Mundo::kGiroDormir = 20000, Mundo::kGiroJuntar = 200000;
sem_t Mundo::s_sema;
u64 Mundo::s_dormidas = 0, Mundo::s_despiertos = 0;

using Proto = ForjaIop::Protocolo<Mundo>;
static Proto* s_p = nullptr;
static ForjaIop::Pila s_pila;
constexpr size_t kPila = 512 * 1024;

// El estado del IOP: sin atómicas, a propósito.
static struct Iop
{
	u8 ram[4096];
	u64 ciclos, bloques, turnos;
	Azar azar;
	bool dma9, dma10; // como el bit 24 de CHCR: pedido y sin atender
	u64 pedidos;
} s_iop;

static bool s_en_hilo = false; // del IOP en su turno; lo cambia el EE con el IOP quieto

void Mundo::Turno(s64& debe)
{
	COMPROBAR(!s_en_hilo || s_pila.EsLaMia());
	s_iop.turnos++;
	while (debe > 0)
	{
		const u32 r = s_iop.azar();
		const u32 largo = 8 * (1 + (r & 31));
		for (u32 i = 0; i < 1 + (r >> 28); i++)
			s_iop.ram[(r >> 5) + i & 4095] += static_cast<u8>(r >> 12);
		s_iop.ciclos += largo;
		s_iop.bloques++;
		debe -= largo;
		// Un pedido al EE, como psxDma9 y psxDma10: se deja y se sigue.
		if ((r & 0x3f00) == 0x100 && !s_iop.dma9)
		{
			s_iop.dma9 = true;
			s_iop.pedidos++;
			s_p->Avisar(1);
		}
		if ((r & 0x3f00) == 0x200 && !s_iop.dma10)
		{
			s_iop.dma10 = true;
			s_iop.pedidos++;
			s_p->Avisar(2);
		}
	}
}

static u64 Huella()
{
	u64 h = 1469598103934665603ull;
	for (u8 b : s_iop.ram)
		h = (h ^ b) * 1099511628211ull;
	return (h ^ s_iop.ciclos) * 1099511628211ull ^ s_iop.bloques;
}

enum Modo
{
	EnLinea, // todo en el hilo del EE, publicando igual: la referencia
	Serie,
	Usar,
	Lados, // de un lado al otro cada tanto (la A/B)
	Estricto
};

struct Resultado
{
	u64 huella, atendidos, juntas, esperas, topes, publicaciones;
};

static Resultado Correr(Modo modo, u64 semilla, u32 vueltas, bool siestas)
{
	std::memset(&s_iop, 0, sizeof(s_iop));
	s_iop.azar.s = semilla * 2654435761u + 1;
	Proto p;
	s_p = &p;
	Mundo::s_dormidas = Mundo::s_despiertos = 0;
	COMPROBAR(sem_init(&Mundo::s_sema, 0, 0) == 0);

	pthread_t hilo;
	pthread_attr_t attr;
	pthread_attr_init(&attr);
	pthread_attr_setstacksize(&attr, kPila);
	std::atomic<bool> listo{false};
	struct Args
	{
		Proto* p;
		std::atomic<bool>* listo;
	} args = {&p, &listo};
	COMPROBAR(pthread_create(&hilo, &attr, [](void* a) -> void* {
		Args* args = static_cast<Args*>(a);
		s_pila.Anotar(kPila);
		COMPROBAR(s_pila.EsLaMia());
		args->listo->store(true, std::memory_order_release);
		args->p->Hilo();
		return nullptr;
	}, &args) == 0);
	while (!listo.load(std::memory_order_acquire))
		usleep(100);
	COMPROBAR(!s_pila.EsLaMia());

	// 397 en la app: un tercer hilo (la copia de la cadena, en el núcleo del IOP) mira cuánto le falta al IOP.
	std::atomic<bool> basta{false};
	struct Mira
	{
		Proto* p;
		std::atomic<bool>* basta;
		u64 nada = 0, esperan = 0, atrasado = 0;
	} mira = {&p, &basta};
	pthread_t vecino;
	COMPROBAR(pthread_create(&vecino, nullptr, [](void* a) -> void* {
		Mira* m = static_cast<Mira*>(a);
		while (!m->basta->load(std::memory_order_acquire))
		{
			const u64 falta = m->p->Falta();
			if (!falta)
				m->nada++;
			else if (falta == ~static_cast<u64>(0))
				m->esperan++;
			else
				m->atrasado++;
			// Lo hecho se lee antes que la meta: puede salir algo más que el tope, nunca al revés (sería enorme).
			COMPROBAR(falta == ~static_cast<u64>(0) || falta < (static_cast<u64>(1) << 40));
			if (((m->nada + m->esperan + m->atrasado) & 63) == 0)
				sched_yield();
		}
		return nullptr;
	}, &mira) == 0);

	Azar azar{semilla * 7919 + 12345};
	Resultado r = {};
	u64 avanzado = 0;
	s64 en_linea = 0; // lo que se debe con el hilo apagado
	u64 sin_dar = 0; // ditto, sin publicar
	bool lado = modo != EnLinea;
	s_en_hilo = lado;

	const auto quieto = [&]() {
		if (lado)
		{
			const u64 espera = p.Juntar();
			r.juntas++;
			r.esperas += espera != 0;
			COMPROBAR(static_cast<s64>(s_iop.ciclos) + p.Pendiente() == static_cast<s64>(avanzado));
		}
		else
			COMPROBAR(static_cast<s64>(s_iop.ciclos) + en_linea + static_cast<s64>(sin_dar) == static_cast<s64>(avanzado));
	};
	const auto atender = [&]() {
		if (!p.HayAvisos())
			return;
		u32 a = p.TomarAvisos();
		quieto();
		a |= p.TomarAvisos();
		if ((a & 1) && s_iop.dma9)
		{
			s_iop.dma9 = false;
			s_iop.ram[7] ^= 0x55;
			r.atendidos++;
		}
		if ((a & 2) && s_iop.dma10)
		{
			s_iop.dma10 = false;
			s_iop.ram[9] ^= 0xaa;
			r.atendidos++;
		}
	};

	for (u32 v = 0; v < vueltas; v++)
	{
		if (modo == Estricto)
			quieto();
		if (modo == Lados && v % 997 == 996)
		{
			quieto();
			if (lado)
				en_linea = p.Pendiente(), sin_dar = 0;
			else
				p.Igualar(en_linea + static_cast<s64>(sin_dar)), sin_dar = 0;
			lado = !lado;
			s_en_hilo = lado;
		}
		atender();
		const u32 x = azar();
		if ((x & 0xff00) < 0x1200) // un cruce: la EE toca la memoria del IOP
		{
			quieto();
			s_iop.ram[x >> 20] ^= static_cast<u8>(x);
		}
		const bool empujon = (x & 0xff00) < 0x0400;
		const u32 avance = (x >> 16) % ((x & 0x80) ? 3000 : 200);
		avanzado += avance;
		if (lado)
		{
			const bool dado = p.Publicar(avance, empujon && !p.EnTurno());
			r.publicaciones += dado;
			COMPROBAR(p.Atraso() <= Mundo::kTope + 3000 + Mundo::kMinimo);
			if (modo == Serie)
				quieto();
		}
		else
		{
			sin_dar += avance;
			if (sin_dar >= Mundo::kMinimo || (empujon && sin_dar))
			{
				en_linea += static_cast<s64>(sin_dar);
				sin_dar = 0;
				Mundo::Turno(en_linea);
				r.publicaciones++;
			}
		}
		if (siestas && (x & 0x7f000000) == 0x01000000)
			usleep(x & 0x3ff);
	}
	quieto();
	atender();
	COMPROBAR(r.atendidos == s_iop.pedidos);
	COMPROBAR(!p.HayAvisos());
	r.huella = Huella();
	r.topes = p.Topes();
	COMPROBAR(p.Falta() == 0); // quieto: no pide el núcleo
	basta.store(true, std::memory_order_release);
	pthread_join(vecino, nullptr);
	p.PedirSalida();
	pthread_join(hilo, nullptr);
	int quedan = -1;
	sem_getvalue(&Mundo::s_sema, &quedan);
	COMPROBAR(quedan == 0); // cada despertar tuvo su dormida
	COMPROBAR(Mundo::s_dormidas == Mundo::s_despiertos);
	sem_destroy(&Mundo::s_sema);
	s_p = nullptr;
	return r;
}

int main(int argc, char** argv)
{
	const u32 semillas = argc > 1 ? std::atoi(argv[1]) : 20;
	const u32 vueltas = argc > 2 ? std::atoi(argv[2]) : 20000;
	u64 juntas = 0, esperas = 0, topes = 0, publicaciones = 0, dormidas = 0;
	const auto sumar = [&](const Resultado& r) {
		juntas += r.juntas;
		esperas += r.esperas;
		topes += r.topes;
		publicaciones += r.publicaciones;
		dormidas += Mundo::s_dormidas;
	};
	for (u32 s = 1; s <= semillas; s++)
	{
		Mundo::kGiroDormir = (s & 1) ? 2000 : 100000;
		Mundo::kGiroJuntar = (s & 2) ? 1000 : 200000;
		const Resultado a = Correr(EnLinea, s, vueltas, false);
		const Resultado b = Correr(Serie, s, vueltas, (s & 3) == 0);
		COMPROBAR(a.huella == b.huella && a.atendidos == b.atendidos);
		sumar(b);
		sumar(Correr(Estricto, s, vueltas, false));
		sumar(Correr(Usar, s, vueltas, false));
		sumar(Correr(Usar, s, vueltas / 4, true));
		sumar(Correr(Lados, s, vueltas, (s & 1) != 0));
	}
	std::printf("BIEN: %u semillas x %u vueltas; publicaciones=%llu juntas=%llu con_espera=%llu topes=%llu dormidas=%llu\n", semillas,
		vueltas, (unsigned long long)publicaciones, (unsigned long long)juntas, (unsigned long long)esperas, (unsigned long long)topes,
		(unsigned long long)dormidas);
	return 0;
}
