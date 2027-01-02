// SPDX-License-Identifier: GPL-3.0+
// Forja SX2 (336 in the app), "IOP en paralelo". ForjaIopThread.h says what it is.

#include "PerformanceMetrics.h"
#include "ForjaIopThread.h"
#include "ForjaIopProtocolo.h"

#include "Common.h"
#include "Hw.h"
#include "IopCounters.h"
#include "IopDma.h"
#include "IopHw.h"
#include "R3000A.h"
#include "R5900.h"
#include "ForjaParejo.h"
#include "ForjaVifThread.h"
#include "VMManager.h"

#include "common/Threading.h"

#include "ps4/core/ThreadAffinityPS4.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <immintrin.h>
#include <pthread.h>
#include <thread>
#include <unistd.h>
#include <x86intrin.h>

extern void ProbeLog(const char* format, ...);
void ForjaSif0Reinicio(); // Sif0.cpp
extern std::atomic<u64> g_forja_disc_wait_us; // ps4/core/GSRendererPS4.cpp
extern std::atomic<int> g_forja_cadena_mode; // MTVU.cpp: over 0, the VIF1's chain copy has a thread too

extern u8 g_forja_ahorro_on; // R5900.cpp (492 in the app)

namespace ForjaIop
{
	alignas(64) u8 g_activo = 0;
	std::atomic<int> g_modo{0};
	std::atomic<int> g_lado_pedido{0};
	std::atomic<u64> g_us_en_hilo{0};
	std::atomic<u32> g_tope{0};
	alignas(64) std::atomic<u32> g_hblank_importa{0};
	std::atomic<u32> g_sif0_retenidas{0}, g_sif0_soltadas{0}; // 542
	static std::atomic<u32> s_sin_sif{0}; // 542
	static std::atomic<u32> s_sin_preguntas{0}; // 543: the same without a DMA of the EE to the IOP: its pads may go on alone (Bully, 2026-12-23)
	std::atomic<bool> g_hace_falta{false}, g_dejar_marca{false}; // 542
	std::atomic<bool> g_mirar_coste{true}; // 722
	std::atomic<int> g_coste_recordado{-1}, g_coste_decidido{-1}; // 725
	std::atomic<bool> g_coste_usado{false}; // 725
	static u64 s_sif_hasta = 0; // 542: SifEnviado, the EE's
	static bool s_iop_reiniciado = false, s_avalancha = false; // 542: ditto
	static bool s_hubo_sif = false;

	namespace
	{
		constexpr double kArranque = 10.0; // seconds of game before it turns on (never at the boot)
		constexpr double kTrasEstado = 2.0; // and after a loaded state
		constexpr double kRegistro = 5.0;
		constexpr u64 kPublicarMin = 512, kAtrasoTope = 8192; // EE cycles
		constexpr size_t kPila = 2 * 1024 * 1024;

		constexpr const char* kSitios[kNumSitios] = {
			"sif0", "sif1", "vsync", "hblank", "poll", "compile", "mem", "spu2", "cap", "notices", "mode", "other"};

		double s_ultimo = 0.0; // the last look's time
		double s_corrido = 0.0; // seconds the game has run since the last reset or loaded state (a load's own time, a jump, not counted)
		double s_registro = 0.0; // when this log interval started (0: at the next look)
		u64 s_registro_ticks = 0;

		__fi u64 Ahora() { return __rdtsc(); }

		// The TSC's ticks per microsecond, from the steady clock, once.
		double TicksPorUs()
		{
			static const double s_ticks = [] {
				const auto t0 = std::chrono::steady_clock::now();
				const u64 c0 = Ahora();
				std::chrono::duration<double, std::micro> us;
				do
				{
					us = std::chrono::steady_clock::now() - t0;
				} while (us.count() < 1000.0);
				return static_cast<double>(Ahora() - c0) / us.count();
			}();
			return s_ticks;
		}

		// ---- The thread ----

		struct Mundo
		{
			static constexpr u64 kMinimo = kPublicarMin;
			// 360 in the app: the IOP mixes the sound ~1000 times a second in bursts of ~40 us, and 8192 cycles are 28 us of game: the EE
			// waited for it each time (3.9 % of the EE in Shadow, 2.4 % in Bully). Only the EE reads and writes it.
			static inline u64 kTope = kAtrasoTope;
			static inline u64 kGiroDormir = 3200000; // 2 ms, set with TicksPorUs before the thread starts
			static inline u64 kGiroJuntar = 1600000; // 1 ms, ditto
			static inline Threading::KernelSemaphore* sema = nullptr;

			static void Turno(s64& debe);
			static __fi void Pausa() { _mm_pause(); }
			static __fi void PausaHilo() // 366 in the app: the chain copy's turn, if it's on this core
			{
				if (PS4ThreadAffinity::VifSharesIop())
					PS4ThreadAffinity::YieldCore();
				else
					_mm_pause();
			}
			static void Siesta();
			static __fi u64 Ticks() { return Ahora(); }
			static void Dormir() { sema->Wait(); }
			static void Despertar() { sema->Post(); }
		};

		Protocolo<Mundo> s_p;
		Pila s_pila;
		pthread_t s_ee; // the thread that turned it on
		int s_nucleo_pedido = -1; // the EE's; written with the IOP still
		std::atomic<int> s_nucleo{-2}; // the IOP's thread writes it once it is on its core (-1: it could not)

		// The IOP's in its turn, the EE's with it still.
		struct Turnos
		{
			u64 turnos, corridos, dormidos, ticks, ticks_max;
		};
		alignas(64) Turnos s_t = {};
		u32 s_mxcsr = 0x1f80; // the EE's, for the sound's floating point to stay the same
		std::atomic<u32> s_errores_ciclos{0};

		// The EE's.
		struct Cuentas
		{
			u64 publicaciones, juntas[kNumSitios], esperas[kNumSitios], espera_ticks[kNumSitios], espera_max;
			u64 dma9, dma10, sbus, atraso_max;
		};
		alignas(64) Cuentas s_c = {};
		bool s_empujon = false; // the EE touched the IOP: publish even a short step
		bool s_serie = false, s_estricto = false;
		int s_modo_puesto = 0;
		u32 s_largas = 0; // waits of more than 5 ms in this interval, without the disc
		// 540 in the app: a SIF DMA the IOP asks for is done by the EE a little later, and the IOP goes on meanwhile. What it could have changed by
		// then, since the game started: another address or size, the channel stopped (nothing is moved), or a second one asked for (one is lost).
		struct DmaPedida
		{
			std::atomic<u32> madr{0}, bcr{0}, pendiente{0};
		};
		DmaPedida s_dma_pedida[2];
		std::atomic<u32> s_dma_cambiada{0}, s_dma_parada{0}, s_dma_doble{0};

		void RevisarDma(int cual, u32 madr, u32 bcr, bool en_marcha)
		{
			DmaPedida& d = s_dma_pedida[cual];
			if (!d.pendiente.exchange(0, std::memory_order_acquire))
				return;
			const u32 madr0 = d.madr.load(std::memory_order_relaxed), bcr0 = d.bcr.load(std::memory_order_relaxed);
			if (en_marcha && madr0 == madr && bcr0 == bcr)
				return;
			const u32 n = (en_marcha ? s_dma_cambiada : s_dma_parada).fetch_add(1, std::memory_order_relaxed);
			if (n < 4)
				ProbeLog("IOP parallel (540): SIF DMA %d %s before the EE did it: madr/tadr %08x -> %08x bcr/tag %08x -> %08x (EE pc %08x, IOP pc %08x)\n", cual + 9,
					en_marcha ? "changed" : "stopped", madr0, madr, bcr0, bcr, cpuRegs.pc, psxRegs.pc);
		}
		u64 s_larga_ticks = 8000000;
		u32 s_cruces = 0;
		std::atomic<u32> s_ajenos{0}; // calls from a third thread
		std::atomic<u32> s_tarjeta{0}; // 539 in the app: uses of a memory card, counted; the EE looks at it in Sondeo
		double s_tarjeta_hasta = 0.0; // the EE's: no thread until this second of the game

		void ContarAjeno(const char* donde)
		{
			if (s_ajenos.fetch_add(1, std::memory_order_relaxed) == 0)
				ProbeLog("IOP parallel (336): a third thread touched the IOP's side (site %s)\n", donde);
		}
		const char* s_veto = nullptr; // why it stays off for this game
		bool s_sin_nucleo = false; // 542: ...because the plan has no core for it: another plan may
		int s_cuesta = 0; // 722 in the app: windows in a row where the thread cost the EE more than it saved
		bool s_no_compensa = false; // ditto: mode 6 leaves it off for this session
		double s_uso = 0.0, s_uso_segundos = 0.0; // ditto: the EE's use in this window, by its seconds
		// 725 in the app: the 722 took its two windows, ~10 s of each game of Battlefield 2 at 39 frames a second instead of 47. In the first two windows
		// with the thread on it looks second by second too: three in a row with the EE waiting longer than the IOP works, and the 722's margin in the three
		// together. Not the first one, with the thread just arrived. Without Boost that game waits 1.6-1.7 times what the IOP works, GTA San Andreas
		// 0.2 and Need for Speed 0.35-0.5 (seven rounds of 2027-01-01). Afterwards, only the 722: a load or a menu of 3 s in the middle is no reason.
		struct Segundo
		{
			double ocupa, cuesta, uso;
		};
		Segundo s_seg[3] = {}; // the last three, in turns
		int s_seg_ventanas = 0, s_seg_n = 0, s_seg_seguidos = 0; // windows closed since the thread went on; seconds of this one; costly ones in a row
		u64 s_seg_ticks = 0, s_seg_ocupa = 0, s_seg_espera = 0; // the window's counters when the last second ended
		double s_seg_uso = 0.0, s_seg_uso_segundos = 0.0; // ditto
		bool s_seg_visto = false; // looked at already, in this game and on this core
		char s_seg_texto[168] = {}; // each second's wait/work, for the log
		int s_seg_texto_n = 0;
		bool s_recordado_dicho = false; // g_coste_recordado kept it off in this session
		double s_lineas_hasta = 0.0; // 542: the EE's: no thread until this second of the game, as s_tarjeta_hasta
		bool s_hilo_creado = false;

		u32 s_siestas = 0; // of this wait

		// The EE has waited over 1 ms: the IOP's turn is in something slow (the disc) or stuck.
		void Mundo::Siesta()
		{
			if (++s_siestas == 5000)
				ProbeLog("IOP parallel (336): the EE has been waiting for the IOP's turn for a while (EE pc %08x, IOP pc %08x)\n", cpuRegs.pc,
					psxRegs.pc);
			std::this_thread::sleep_for(std::chrono::microseconds(50));
		}

		// iR3000A.cpp takes 8 EE cycles per IOP cycle in PS2 mode, always: whatever else changed its clock or its slice did it from
		// outside while it ran.
		__fi s32 Correr(s32 debe)
		{
			const u64 antes = psxRegs.cycle;
			const s32 queda = psxCpu->ExecuteBlock(debe);
			if (static_cast<u32>(psxRegs.cycle - antes) * 8u != static_cast<u32>(debe) - static_cast<u32>(queda)) [[unlikely]]
				s_errores_ciclos.fetch_add(1, std::memory_order_relaxed);
			return queda;
		}

		// The IOP's turn: what R5900.cpp's event test does with EEsCycle, with the same tests to leave it asleep.
		void Mundo::Turno(s64& debe64)
		{
			const u64 empezo = Ahora();
			if (s_nucleo_pedido != s_nucleo.load(std::memory_order_relaxed)) [[unlikely]] // another game, another cores plan
			{
				s_nucleo.store(PS4ThreadAffinity::PinCurrentThreadToIop(s_nucleo_pedido), std::memory_order_relaxed);
				s_nucleo_pedido = s_nucleo.load(std::memory_order_relaxed);
			}
			if (_mm_getcsr() != s_mxcsr)
				_mm_setcsr(s_mxcsr);
			s32 debe = static_cast<s32>(debe64);
			const bool llamado = iopEventAction;
			if (debe > 0)
				iopEventAction = true;
			const bool duerme = !llamado && iopEventAction && ForjaIopMaySleep(debe);
			const bool espera = !duerme && !llamado && iopEventAction && ForjaIopMayWait(debe);
			s_t.turnos++;
			if (duerme || espera)
			{
				iopEventAction = false;
				s_t.dormidos++;
				if (duerme)
					g_forja_iop_sleeps++;
				else
					g_forja_iop_batched++;
			}
			else
			{
				g_forja_iop_sleep_lag = 0;
				g_forja_iop_runs++;
				if (iopEventAction)
				{
					debe = Correr(debe);
					iopEventAction = false;
					s_t.corridos++;
				}
				iopEventTest();
			}
			debe64 = debe;
			const u64 ticks = Ahora() - empezo;
			s_t.ticks += ticks;
			s_t.ticks_max = std::max(s_t.ticks_max, ticks);
		}

		void HiloMain()
		{
			s_pila.Anotar(kPila);
			Threading::SetNameOfCurrentThread("IOP");
			s_nucleo.store(PS4ThreadAffinity::PinCurrentThreadToIop(s_nucleo_pedido), std::memory_order_release);
			s_p.Hilo();
		}

		bool CrearHilo()
		{
			if (s_hilo_creado)
				return s_nucleo.load(std::memory_order_acquire) != -2;
			s_hilo_creado = true;
			const double us = TicksPorUs();
			Mundo::kGiroDormir = static_cast<u64>(us * 2000.0);
			Mundo::kGiroJuntar = static_cast<u64>(us * 1000.0);
			s_larga_ticks = static_cast<u64>(us * 5000.0);
			Mundo::sema = new Threading::KernelSemaphore();
			// Never freed: it lives, asleep, as long as the app.
			Threading::Thread* hilo = new Threading::Thread();
			hilo->SetStackSize(static_cast<u32>(kPila));
			if (!hilo->Start(HiloMain))
				return false;
			// The new thread starts on this core: the EE sleeps, not spins, so it can run and move to its own (the 253's lesson).
			for (int i = 0; i < 2000 && s_nucleo.load(std::memory_order_acquire) == -2; i++)
				std::this_thread::sleep_for(std::chrono::milliseconds(1));
			return s_nucleo.load(std::memory_order_acquire) != -2;
		}

		// With the IOP still: EEsCycle and the lag say what it owes, as when it runs in this thread (PSX_INT and the states read them).
		void Deuda()
		{
			EEsCycle = static_cast<s32>(s_p.Pendiente());
			g_forja_iop_sleep_lag = EEsCycle > 0 ? static_cast<u32>((EEsCycle + 7) / 8) : 0;
		}

		void JuntarHilo(Sitio sitio)
		{
			if (!s_p.EnTurno())
				return;
			const u64 disco = g_forja_disc_wait_us.load(std::memory_order_relaxed);
			s_siestas = 0;
			const u64 espera = s_p.Juntar();
			Deuda();
			s_c.juntas[sitio]++;
			if (espera)
			{
				s_c.esperas[sitio]++;
				s_c.espera_ticks[sitio] += espera;
				s_c.espera_max = std::max(s_c.espera_max, espera);
				if (espera > s_larga_ticks && disco == g_forja_disc_wait_us.load(std::memory_order_relaxed))
					s_largas++;
			}
		}

		void Entrar(int modo, double segundos)
		{
			const int nucleo = PS4ThreadAffinity::IopCore();
			s_sin_nucleo = nucleo < 0;
			if (nucleo < 0)
				s_veto = "no core of its own (IOP=<core> in nucleos.txt gives it one)";
			else if (ForjaVifT::g_mode.load(std::memory_order_relaxed) > 0 && nucleo == PS4ThreadAffinity::VifCore())
				s_veto = "its core is the VIF1 thread's (IOP=<core> or VIF=<core> in nucleos.txt parts them)";
			else
			{
				if (!s_hilo_creado || s_nucleo.load(std::memory_order_relaxed) != -1)
				{
					if (s_nucleo_pedido != nucleo)
						s_seg_visto = false; // 725
					s_nucleo_pedido = nucleo;
				}
				if (!CrearHilo())
					s_veto = "the thread did not start";
				else if (s_nucleo.load(std::memory_order_relaxed) == -1)
					s_veto = "the thread could not go to its core";
			}
			if (s_veto)
			{
				ProbeLog("IOP parallel (336): off for this game: %s\n", s_veto);
				return;
			}
			s_ee = pthread_self();
			s_mxcsr = _mm_getcsr();
			s_errores_ciclos.store(0, std::memory_order_relaxed);
			s_p.TomarAvisos();
			s_p.Igualar(EEsCycle);
			s_empujon = iopEventAction;
			s_t = {};
			s_c = {};
			s_largas = 0;
			s_cuesta = 0; // 722: two windows in a row of this stretch
			s_seg_ventanas = s_seg_seguidos = s_seg_texto_n = 0; // 725
			const u32 tope = g_tope.load(std::memory_order_relaxed);
			Mundo::kTope = tope ? tope : kAtrasoTope;
			g_activo = kEnHilo;
			PS4ThreadAffinity::ShareVifCore(nucleo == PS4ThreadAffinity::VifCore()); // 366 in the app: it was a veto
			s_modo_puesto = 0;
			static bool s_dicho = false;
			if (!s_dicho)
				ProbeLog("IOP parallel (336): thread on at %.1f s, mode=%d core=%d\n", segundos, modo, s_nucleo.load(std::memory_order_relaxed));
			s_dicho = true;
		}

		int EscribirSitios(char* out, size_t max, const u64* juntas, const u64* ticks, double intervalo, double pct)
		{
			int n = 0;
			out[0] = 0;
			for (int i = 0; i < kNumSitios; i++)
				if (n < static_cast<int>(max) - 48)
					n += std::snprintf(out + n, max - n, "%s%s=%.0f/%.2f", i ? " " : "", kSitios[i],
						static_cast<double>(juntas[i]) / intervalo, static_cast<double>(ticks[i]) * pct);
			return n;
		}

		void NoCompensa(double cuesta, double ocupa, double uso, const char* quien)
		{
			s_no_compensa = true;
			g_coste_decidido.store(PS4ThreadAffinity::IopPlace(), std::memory_order_relaxed); // 725: main.cpp writes it down
			ProbeLog("IOP parallel (336): it costs more than it saves (%s): the EE waits %.1f %% for an IOP that works %.1f %% (EE %.0f %%): back in the EE's thread\n",
				quien, cuesta, ocupa, uso);
		}

		// 725 in the app: a second of the window ended.
		void MirarSegundo(double segundos, u64 ticks)
		{
			const int n = static_cast<int>(segundos - s_registro);
			if (n <= s_seg_n || ticks <= s_seg_ticks)
				return;
			u64 espera = 0;
			for (const u64 t : s_c.espera_ticks)
				espera += t;
			const double pct = 100.0 / static_cast<double>(ticks - s_seg_ticks), pasados = s_uso_segundos - s_seg_uso_segundos;
			const Segundo s = {static_cast<double>(s_t.ticks - s_seg_ocupa) * pct, static_cast<double>(espera - s_seg_espera) * pct,
				pasados > 0.0 ? (s_uso - s_seg_uso) / pasados : 0.0};
			const bool primero = s_seg_ventanas == 0 && s_seg_n == 0;
			s_seg_n = n;
			s_seg_ticks = ticks;
			s_seg_ocupa = s_t.ticks;
			s_seg_espera = espera;
			s_seg_uso = s_uso;
			s_seg_uso_segundos = s_uso_segundos;
			if (s_seg_texto_n < static_cast<int>(sizeof(s_seg_texto)) - 16)
				s_seg_texto_n += std::snprintf(s_seg_texto + s_seg_texto_n, sizeof(s_seg_texto) - s_seg_texto_n, " %.1f/%.1f", std::min(s.cuesta, 100.0), std::min(s.ocupa, 100.0));
			if (primero)
				return;
			s_seg_seguidos = s.cuesta > s.ocupa ? s_seg_seguidos + 1 : 0;
			s_seg[s_seg_seguidos % 3] = s;
			if (s_seg_seguidos < 3)
				return;
			const double ocupa = (s_seg[0].ocupa + s_seg[1].ocupa + s_seg[2].ocupa) / 3.0, cuesta = (s_seg[0].cuesta + s_seg[1].cuesta + s_seg[2].cuesta) / 3.0;
			const double uso = (s_seg[0].uso + s_seg[1].uso + s_seg[2].uso) / 3.0;
			if (uso < 70.0 || cuesta <= ocupa * 1.25 + 1.0)
				return;
			NoCompensa(cuesta, ocupa, uso, "725");
			ProbeLog("IOP parallel (336): wait/work of each second since it went on (725):%s\n", s_seg_texto);
		}

		void RegistrarHilo(double intervalo, u64 ticks)
		{
			if (intervalo < 0.5 || ticks == 0)
				return;
			// 542 in the app: God Hand and Gran Turismo 4 (reports of the 1.12): 800-20000 answers a second to nobody's question. Healthy games stay under 1600 (Guitar Hero III).
			if (s_c.dma9 > 5000 * intervalo && s_c.dma9 > 10 * s_c.dma10)
				s_avalancha = true;
			if (s_c.dma9 + s_c.dma10 > 20 * intervalo) // 542: VentanasSinSif
				s_hubo_sif = true;
			if (s_c.dma9 + s_c.dma10 != 0 || !s_hubo_sif)
				s_sin_sif.store(0, std::memory_order_relaxed);
			else if (intervalo >= kRegistro)
				s_sin_sif.fetch_add(1, std::memory_order_relaxed);
			if (s_c.dma10 != 0 || !s_hubo_sif)
				s_sin_preguntas.store(0, std::memory_order_relaxed);
			else if (intervalo >= kRegistro)
				s_sin_preguntas.fetch_add(1, std::memory_order_relaxed);
			const double pct = 100.0 / static_cast<double>(ticks), us = intervalo * 1e6 / static_cast<double>(ticks);
			u64 juntas = 0, esperas = 0, espera = 0;
			for (int i = 0; i < kNumSitios; i++)
			{
				juntas += s_c.juntas[i];
				esperas += s_c.esperas[i];
				espera += s_c.espera_ticks[i];
			}
			char sitios[512];
			EscribirSitios(sitios, sizeof(sitios), s_c.juntas, s_c.espera_ticks, intervalo, pct);
			ProbeLog("IOP parallel (336): mode=%d side=B core=%d seconds=%.1f; per second: published=%.0f turns=%.0f ran=%.0f asleep=%.0f; "
					 "iop_busy_pct=%.2f turn_us=%.2f turn_max_us=%.0f\n",
				g_modo.load(std::memory_order_relaxed), s_nucleo.load(std::memory_order_relaxed), intervalo, s_c.publicaciones / intervalo,
				s_t.turnos / intervalo, s_t.corridos / intervalo, s_t.dormidos / intervalo, static_cast<double>(s_t.ticks) * pct,
				s_t.turnos ? static_cast<double>(s_t.ticks) * us / static_cast<double>(s_t.turnos) : 0.0,
				static_cast<double>(s_t.ticks_max) * us);
			ProbeLog("IOP parallel (336): EE joins=%.0f waits=%.0f (per second) wait_pct=%.2f wait_us=%.2f wait_max_us=%.0f long_waits=%u "
					 "by_site(per_second/wait_pct: %s) notices_per_second(sbus=%.0f dma9=%.0f dma10=%.0f) hblank_counts=%u lag_max=%llu "
					 "cycle_errors=%u unseen_crossings=%u other_threads=%u dma_changed=%u dma_stopped=%u dma_twice=%u sif0_held=%u sif0_let_go=%u\n",
				juntas / intervalo, esperas / intervalo, static_cast<double>(espera) * pct,
				esperas ? static_cast<double>(espera) * us / static_cast<double>(esperas) : 0.0, static_cast<double>(s_c.espera_max) * us,
				s_largas, sitios, s_c.sbus / intervalo, s_c.dma9 / intervalo, s_c.dma10 / intervalo,
				g_hblank_importa.load(std::memory_order_relaxed), static_cast<unsigned long long>(s_c.atraso_max),
				s_errores_ciclos.load(std::memory_order_relaxed), s_cruces, s_ajenos.load(std::memory_order_relaxed),
				s_dma_cambiada.load(std::memory_order_relaxed), s_dma_parada.load(std::memory_order_relaxed), s_dma_doble.load(std::memory_order_relaxed),
				g_sif0_retenidas.load(std::memory_order_relaxed), g_sif0_soltadas.load(std::memory_order_relaxed));
			// 722 in the app: the thread saves the EE the IOP's work and costs it the waits for the IOP. It shares its core with the chain copy (366), and it
			// yields it while it has nothing: in Battlefield 2 without Boost the copy holds that core half of the time, the EE waited 14 % for an IOP that
			// works 9, and went from 47 frames a second to 36-42. GTA, Bully and Need for Speed wait 2-7 % for 9-14. Only in mode 6, which came by itself,
			// and only with the EE short of time: with time to spare it waits at the cap for what the limiter would have slept (Dragon Ball at 35 %: 12 for 9).
			if (intervalo >= kRegistro)
			{
				const double ocupa = static_cast<double>(s_t.ticks) * pct, cuesta = static_cast<double>(espera) * pct;
				const double uso = s_uso_segundos > 0.0 ? s_uso / s_uso_segundos : 0.0;
				s_cuesta = uso >= 70.0 && cuesta > ocupa * 1.25 + 1.0 ? s_cuesta + 1 : 0;
				if (s_cuesta >= 2 && !s_no_compensa && g_modo.load(std::memory_order_relaxed) == 6 && g_mirar_coste.load(std::memory_order_relaxed))
					NoCompensa(cuesta, ocupa, uso, "722");
			}
		}

		// ---- Mode 1: the same crossings, with the IOP in this thread, and the thread simulated ----

		// What the simulated thread costs besides the turns themselves (the judge's plan): the turns 15 % slower on their own core
		// (cold caches), and ~100 ns of the EE per publication (two cache lines between cores). Both assumed, not measured.
		constexpr u64 kRecargoPct = 115;
		constexpr double kPublicarNs = 100.0;

		struct Medida
		{
			u64 revisiones, turnos, turnos_corridos, turno_ticks, turno_max;
			u64 publicaciones, juntas[kNumSitios], esperas[kNumSitios], espera_ticks[kNumSitios], espera_max;
			u64 lineas_libres, dma9, dma10, sbus, dma_ticks;
		};
		Medida s_m = {};

		// Its clock is the EE's without the IOP's turns and with the waits it would have had.
		struct Simulacion
		{
			u64 quitado, puesto; // ticks
			u64 fin; // when the thread would be done with everything published
			u64 pendiente; // the turns measured since the last publication
			u64 publicado, sin_publicar; // EE cycles
			u64 en_ee; // of the turn: the SIF DMAs, which stay in the EE thread
			bool en_vuelo, dentro;
			bool aviso, aviso_listo; // asked for in this turn; in the one published at the last event test
			struct Meta
			{
				u64 fin, ciclos;
			} cola[64];
			u32 cabeza, cola_n;
			u64 hecho; // EE cycles done by the simulated thread
		};
		Simulacion s_sim = {};
		u64 s_publicar_ticks = 160;

		__fi u64 AhoraSim() { return Ahora() - s_sim.quitado + s_sim.puesto; }

		void JuntarSim(Sitio sitio)
		{
			if (!s_sim.en_vuelo)
				return;
			s_sim.en_vuelo = false;
			s_m.juntas[sitio]++;
			const u64 ahora = AhoraSim();
			if (static_cast<s64>(s_sim.fin - ahora) > 0)
			{
				const u64 espera = s_sim.fin - ahora;
				s_sim.puesto += espera;
				s_m.esperas[sitio]++;
				s_m.espera_ticks[sitio] += espera;
				s_m.espera_max = std::max(s_m.espera_max, espera);
			}
			s_sim.hecho = s_sim.publicado - s_sim.sin_publicar;
			s_sim.cola_n = 0;
		}

		void PublicarSim(u32 ciclos)
		{
			s_sim.publicado += ciclos;
			s_sim.sin_publicar += ciclos;
			if (s_sim.sin_publicar < kPublicarMin) // as the thread will: a short step waits for the next event test
				return;
			const u64 ahora = AhoraSim();
			// What the thread has finished by now.
			while (s_sim.cola_n && static_cast<s64>(s_sim.cola[s_sim.cabeza].fin - ahora) <= 0)
			{
				s_sim.hecho = s_sim.cola[s_sim.cabeza].ciclos;
				s_sim.cabeza = (s_sim.cabeza + 1) % 64;
				s_sim.cola_n--;
			}
			if (s_sim.en_vuelo && s_sim.publicado - s_sim.hecho > kAtrasoTope)
				JuntarSim(kTope);
			s_sim.sin_publicar = 0;
			const u64 turno = s_sim.pendiente * kRecargoPct / 100;
			s_sim.pendiente = 0;
			s_sim.puesto += s_publicar_ticks;
			const u64 desde = AhoraSim();
			s_sim.fin = (static_cast<s64>(s_sim.fin - desde) > 0 ? s_sim.fin : desde) + turno;
			if (s_sim.cola_n == 64) // the oldest is dropped: its cycles count as not done yet
			{
				s_sim.cabeza = (s_sim.cabeza + 1) % 64;
				s_sim.cola_n--;
			}
			s_sim.cola[(s_sim.cabeza + s_sim.cola_n) % 64] = {s_sim.fin, s_sim.publicado};
			s_sim.cola_n++;
			s_sim.en_vuelo = true;
			s_m.publicaciones++;
		}

		void RegistrarMedida(double intervalo, u64 ticks)
		{
			if (intervalo <= 0.0 || ticks == 0)
				return;
			const double pct = 100.0 / static_cast<double>(ticks), us = intervalo * 1e6 / static_cast<double>(ticks);
			u64 esperas = 0, espera = 0, juntas = 0;
			for (int i = 0; i < kNumSitios; i++)
			{
				juntas += s_m.juntas[i];
				esperas += s_m.esperas[i];
				espera += s_m.espera_ticks[i];
			}
			char sitios[512];
			EscribirSitios(sitios, sizeof(sitios), s_m.juntas, s_m.espera_ticks, intervalo, pct);
			const double iop = static_cast<double>(s_m.turno_ticks) * pct, esperado = static_cast<double>(espera) * pct;
			const double publicar = static_cast<double>(s_m.publicaciones * s_publicar_ticks) * pct;
			const double neto = iop - esperado - publicar;
			ProbeLog("IOP parallel (336): mode=1 measuring; per second: event_tests=%.0f iop_turns=%.0f iop_ran=%.0f; iop_pct=%.2f "
					 "turn_us=%.2f turn_max_us=%.0f sif_dma_pct=%.2f (stays in the EE)\n",
				s_m.revisiones / intervalo, s_m.turnos / intervalo, s_m.turnos_corridos / intervalo, iop,
				s_m.turnos ? static_cast<double>(s_m.turno_ticks) * us / static_cast<double>(s_m.turnos) : 0.0,
				static_cast<double>(s_m.turno_max) * us, static_cast<double>(s_m.dma_ticks) * pct);
			ProbeLog("IOP parallel (336): mode=1 simulated thread: published=%.0f joins=%.0f waits=%.0f (per second) wait_pct=%.2f "
					 "publish_pct=%.2f (assumed %.0f ns) wait_max_us=%.0f by_site(per_second/wait_pct: %s) "
					 "notices_per_second(sbus=%.0f dma9=%.0f dma10=%.0f) hblank_counts=%u hblank_free=%.0f net_points=%.2f (%s)\n",
				s_m.publicaciones / intervalo, juntas / intervalo, esperas / intervalo, esperado, publicar, kPublicarNs,
				static_cast<double>(s_m.espera_max) * us, sitios, s_m.sbus / intervalo, s_m.dma9 / intervalo, s_m.dma10 / intervalo,
				g_hblank_importa.load(std::memory_order_relaxed), s_m.lineas_libres / intervalo, neto,
				neto >= 8.0 ? "8 or more: worth the thread" : "under 8: not worth the thread");
			s_publicar_ticks = static_cast<u64>(kPublicarNs * 1e-9 * static_cast<double>(ticks) / intervalo);
		}
	} // namespace

	// ---- Both ----

	void JuntarLento(Sitio sitio)
	{
		if (EnHilo())
		{
			if (s_pila.EsLaMia()) // the IOP itself, in a function both sides call
				return;
			if (!pthread_equal(pthread_self(), s_ee)) // only the EE's thread may wait for it
			{
				ContarAjeno(kSitios[sitio]);
				return;
			}
			JuntarHilo(sitio);
		}
		else if (!s_sim.dentro)
			JuntarSim(sitio);
	}

	void AtenderLento(Sitio sitio)
	{
		JuntarLento(sitio);
		if (EnHilo() && !s_pila.EsLaMia() && pthread_equal(pthread_self(), s_ee))
			AtenderAvisos();
	}

	bool LineaLenta()
	{
		if (!EnHilo())
		{
			if (g_hblank_importa.load(std::memory_order_relaxed))
				JuntarSim(kHblank);
			else
				s_m.lineas_libres++;
			return false; // the IOP is in this thread: as always
		}
		if (!g_hblank_importa.load(std::memory_order_relaxed))
			return true;
		JuntarHilo(kHblank);
		return false;
	}

	// ---- With the thread ----

	bool EstoyEnElHilo()
	{
		if (s_pila.EsLaMia())
			return true;
		if (!pthread_equal(pthread_self(), s_ee))
		{
			ContarAjeno("event");
			return false;
		}
		if (s_p.EnTurno())
		{
			if (s_cruces++ < 4)
				ProbeLog("IOP parallel (336): unseen crossing: the EE (pc %08x) touched the IOP without waiting for it, from %p\n", cpuRegs.pc,
					__builtin_return_address(0));
			JuntarHilo(kOtros);
		}
		return false;
	}

	void Avisar(Aviso aviso)
	{
		s_p.Avisar(aviso);
	}

	// The EE waits for it, or it is halfway to where the EE would.
	bool QuiereNucleo()
	{
		const u64 falta = s_p.Falta();
		if (!falta)
			return false;
		const u32 tope = g_tope.load(std::memory_order_relaxed);
		return falta >= (tope ? tope : kAtrasoTope) / 2;
	}

	void Pausar()
	{
		s_p.Avisar(kAvisoPausa);
		if (psxRegs.iopCycleEE > 0) // its turn ends here
		{
			psxRegs.iopBreak += psxRegs.iopCycleEE;
			psxRegs.iopCycleEE = 0;
		}
	}

	void SifEnviado()
	{
		if (EnHilo())
			s_sif_hasta = cpuRegs.cycle + 300000;
	}

	void ReinicioDelIop()
	{
		s_iop_reiniciado = true;
	}

	void Tarjeta(bool datos)
	{
		// The lab's: the card with the thread on, to see that Sif0.cpp's cure is enough by itself.
		static const bool s_sin_regla = access("/data/ForjaSX2/vm-iop-tarjeta-en-hilo", F_OK) == 0;
		if (s_sin_regla)
			return;
		static u64 s_ultima = 0; // the IOP's
		const u64 ahora = Ahora();
		const bool uso = datos || ahora - s_ultima > s_larga_ticks * 1000; // 5 s
		s_ultima = ahora;
		if (!uso)
			return;
		s_tarjeta.fetch_add(1, std::memory_order_relaxed);
		if (EnHilo() && s_pila.EsLaMia())
			s_p.Avisar(kAvisoTarjeta);
	}

	void Tocado()
	{
		if (EnHilo())
			s_empujon = true;
	}

	void AvisarDma(Aviso aviso, u32 madr, u32 bcr)
	{
		DmaPedida& d = s_dma_pedida[aviso == kAvisoDma10 ? 1 : 0];
		if (d.pendiente.load(std::memory_order_relaxed))
			s_dma_doble.fetch_add(1, std::memory_order_relaxed);
		d.madr.store(madr, std::memory_order_relaxed);
		d.bcr.store(bcr, std::memory_order_relaxed);
		d.pendiente.store(1, std::memory_order_release);
		Avisar(aviso);
	}

	void AtenderAvisos()
	{
		if (!s_p.HayAvisos()) [[likely]]
			return;
		u32 avisos = s_p.TomarAvisos();
		JuntarHilo(kAvisos);
		avisos |= s_p.TomarAvisos();
		if (avisos & kAvisoDma9)
			RevisarDma(0, HW_DMA9_TADR, *reinterpret_cast<const u32*>(iopPhysMem(HW_DMA9_TADR)), (HW_DMA9_CHCR & 0x01000000) != 0); // 540 in the app
		if (avisos & kAvisoDma10)
			RevisarDma(1, HW_DMA10_MADR, HW_DMA10_BCR, (HW_DMA10_CHCR & 0x01000000) != 0);
		// What IopHw.h's DmaExec2 does, now: if the IOP stopped the channel meanwhile there is nothing to start.
		if ((avisos & kAvisoDma9) && (HW_DMA9_CHCR & 0x01000000))
		{
			s_c.dma9++;
			psxDma9(HW_DMA9_MADR, HW_DMA9_BCR, HW_DMA9_CHCR);
		}
		if ((avisos & kAvisoDma10) && (HW_DMA10_CHCR & 0x01000000))
		{
			s_c.dma10++;
			psxDma10(HW_DMA10_MADR, HW_DMA10_BCR, HW_DMA10_CHCR);
		}
		if (avisos & kAvisoSbus)
		{
			s_c.sbus++;
			hwIntcIrq(INTC_SBUS);
		}
		if (avisos & kAvisoPausa)
		{
			VMManager::SetPaused(true);
			Cpu->ExitExecution();
		}
		if (avisos & kAvisoTarjeta) // 539 in the app: now, not at the next poll
		{
			Salir(nullptr);
			cpuSetNextEventDelta(48); // what the IOP owes, soon
		}
	}

	void EmpezarRevision()
	{
		if (s_estricto)
			JuntarHilo(kModo);
	}

	void TerminarRevision()
	{
		const u64 avance = cpuRegs.cycle - EEoCycle;
		EEoCycle = cpuRegs.cycle;
		if (s_p.EnTurno())
		{
			const u64 tope = cpuRegs.cycle < s_sif_hasta ? std::min<u64>(kAtrasoTope, Mundo::kTope) : Mundo::kTope; // 542: SifEnviado
			if (!g_forja_ahorro_on || s_p.AtrasoTope() + avance > tope) // 492 in the app: the real one only if it may be over the most
			{
				const u64 atraso = s_p.AtrasoAlDia() + avance;
				s_c.atraso_max = std::max(s_c.atraso_max, atraso);
				if (atraso > tope)
					JuntarHilo(kTope); // the protocol does it too: here it is counted
			}
		}
		if (s_p.Publicar(avance, s_empujon))
		{
			s_c.publicaciones++;
			s_empujon = false;
			if (s_serie)
			{
				JuntarHilo(kModo);
				AtenderAvisos(); // as with the IOP in this thread: at once
			}
		}
		else if (!s_p.EnTurno())
		{
			Deuda();
			if (s_empujon) // nothing to give it yet
				cpuSetNextEventDelta(48);
		}
	}

	void Salir(const char* motivo)
	{
		if (!EnHilo())
		{
			g_activo = 0;
			return;
		}
		JuntarHilo(kOtros);
		AtenderAvisos();
		Deuda();
		iopEventAction = true;
		if (motivo)
			ProbeLog("IOP parallel (336): thread off: %s\n", motivo);
		g_activo = 0;
		PS4ThreadAffinity::ShareVifCore(false); // 366 in the app
	}

	void Reinicio(bool juego_nuevo)
	{
		if (EnHilo())
		{
			JuntarHilo(kOtros);
			s_p.TomarAvisos(); // of what is about to be thrown away
			g_activo = 0;
			PS4ThreadAffinity::ShareVifCore(false); // 366 in the app
		}
		g_activo = 0;
		s_corrido = 0.0;
		s_sif_hasta = 0; // the EE's clock moves
		ForjaSif0Reinicio();
		if (juego_nuevo)
		{
			g_hace_falta.store(false, std::memory_order_relaxed);
			s_iop_reiniciado = s_avalancha = false;
			s_ultimo = 0.0;
			s_tarjeta_hasta = s_lineas_hasta = 0.0;
			s_hubo_sif = false;
			s_cuesta = 0;
			s_no_compensa = false;
			s_seg_visto = s_recordado_dicho = false; // 725
			s_sin_sif.store(0, std::memory_order_relaxed);
			s_sin_preguntas.store(0, std::memory_order_relaxed);
			s_sin_nucleo = false;
			s_veto = nullptr;
			s_cruces = 0;
		}
	}

	u32 VentanasSinSif()
	{
		return EnHilo() ? std::max(s_sin_sif.load(std::memory_order_relaxed), s_sin_preguntas.load(std::memory_order_relaxed) / 2) : 0;
	}

	void EscribirParada()
	{
		ProbeLog("IOP stopped (542): DMA9 chcr=%08x DMA10 chcr=%08x dicr=%08x dicr2=%08x istat=%08x imask=%08x ictrl=%08x status=%08x thread=%d windows_without_SIF=%u "
				 "sif0_held=%u sif0_let_go=%u\n",
			HW_DMA9_CHCR, HW_DMA10_CHCR, HW_DMA_ICR, HW_DMA_ICR2, psxHu32(HW_ISTAT), psxHu32(HW_IMASK), psxHu32(HW_ICTRL), psxRegs.CP0.n.Status, g_activo,
			VentanasSinSif(), g_sif0_retenidas.load(std::memory_order_relaxed), g_sif0_soltadas.load(std::memory_order_relaxed));
		// SIFMAN in the kernel's list of modules: {next, name, version, ..., text at +24}; its data (2.02 and 2.03) at text + 0x1100: the envios waiting at +4,
		// the lists of notices at +0x40c (in flight) and +0x410 (pending), each with its count at +0x100. Only numbers, and only inside the IOP's 2 MB.
		if (!iopMem)
			return;
		const auto word = [](u32 at) -> u32 {
			at &= 0x1fffffff;
			u32 value = 0;
			if (at < 0x200000 - 4 && !(at & 3))
				std::memcpy(&value, iopMem->Main + at, sizeof(value));
			return value;
		};
		static constexpr char name[] = "IOP_SIF_manager";
		for (u32 at = 0; at < 0x200000 - sizeof(name); at += 4)
		{
			if (std::memcmp(iopMem->Main + at, name, sizeof(name) - 1) != 0)
				continue;
			for (u32 entry = 0x400; entry < 0x200000 - 40; entry += 4)
			{
				if ((word(entry + 4) & 0x1fffffff) != at)
					continue;
				const u32 text = word(entry + 24), version = word(entry + 8) & 0xffff;
				if (text < 0x400 || text >= 0x200000)
					continue;
				const u32 data = text + 0x1100;
				if (version == 0x0202 || version == 0x0203)
					ProbeLog("IOP stopped (542): SIFMAN %x.%02x waiting=%u in_flight=%u pending=%u\n", version >> 8, version & 0xff, word(data + 4),
						word(word(data + 0x40c) + 0x100), word(word(data + 0x410) + 0x100));
				else
					ProbeLog("IOP stopped (542): SIFMAN %x.%02x\n", version >> 8, version & 0xff);
				return;
			}
		}
	}

	void Sondeo(double segundos, bool corriendo)
	{
		const double paso = std::clamp(segundos - s_ultimo, 0.0, 0.1);
		s_corrido += paso;
		s_ultimo = segundos;
		if (!corriendo)
		{
			s_registro = 0.0; // a pause is not measured: the line starts again after it
			s_cuesta = s_seg_seguidos = 0;
			return;
		}
		if (EnHilo())
		{
			g_us_en_hilo.fetch_add(static_cast<u64>(paso * 1e6), std::memory_order_relaxed);
			s_uso += static_cast<double>(PerformanceMetrics::GetCPUThreadUsage()) * paso;
			s_uso_segundos += paso;
		}
		const int modo = g_modo.load(std::memory_order_relaxed);
		static int s_modo_visto = 0;
		if (modo != s_modo_visto) // the key changed: another try
		{
			s_modo_visto = modo;
			s_veto = nullptr;
			s_cruces = 0;
			s_avalancha = false;
			s_cuesta = 0;
			s_no_compensa = s_seg_visto = false;
		}
		// 539 in the app: the game uses a memory card.
		static u32 s_tarjeta_vista = 0;
		const u32 tarjeta = s_tarjeta.load(std::memory_order_relaxed);
		if (tarjeta != s_tarjeta_vista)
		{
			s_tarjeta_vista = tarjeta;
			if (segundos >= s_tarjeta_hasta && segundos >= kArranque)
				ProbeLog("IOP parallel (336): the game uses a memory card: the IOP in the EE's thread until 3 s after\n");
			s_tarjeta_hasta = std::max(s_tarjeta_hasta, segundos + 3.0); // 543: not less than what a restart of the IOP asked for
		}
		if (s_iop_reiniciado) // 542 in the app: the disc's loader starts the game, or the game its own modules (Resident Evil 4's mod: SIF1 Overrun after it)
		{
			s_iop_reiniciado = false;
			if (segundos >= kArranque)
				ProbeLog("IOP parallel (336): the game restarts the IOP: the IOP in the EE's thread for 10 s\n");
			s_tarjeta_hasta = std::max(s_tarjeta_hasta, segundos + kArranque);
		}
		// 542 in the app: a counter of the IOP counts the scanlines: the EE waits for the IOP's turn at each one, ~31000 a second. In the reports of
		// Ace Combat: Distant Thunder and Dragon Ball Z: Budokai 3 (1.12, a Slim) that was 33-37 % of its time, for an IOP that works 16 %.
		if (g_hblank_importa.load(std::memory_order_relaxed) && modo != 1)
		{
			if (segundos >= s_lineas_hasta && segundos >= kArranque)
				ProbeLog("IOP parallel (336): the game counts scanlines: the IOP in the EE's thread until 5 s after\n");
			s_lineas_hasta = segundos + 5.0;
		}
		// 542 in the app: "Plan B" tried from the menu left it off for the rest of the game.
		if (s_sin_nucleo && s_veto && PS4ThreadAffinity::IopCore() >= 0)
		{
			s_sin_nucleo = false;
			s_veto = nullptr;
		}
		// 543 in the app: another cores plan with the thread going (the L3+R3 menu): out now and in at the next look, on its new core or with s_sin_nucleo.
		// It stayed on the core of the plan before: the VU1's or the GS's in the new one, or waiting behind the recorder until the veto for long waits.
		const bool otro_reparto = EnHilo() && PS4ThreadAffinity::IopCore() != s_nucleo_pedido;
		if (s_no_compensa && PS4ThreadAffinity::IopCore() >= 0 && PS4ThreadAffinity::IopCore() != s_nucleo_pedido) // 722: on another core it may be worth it
		{
			s_cuesta = 0;
			s_no_compensa = false;
		}
		const bool ps2 = PSXCLK == 36864000 && !(psxHu32(HW_ICFG) & (1 << 3));
		if (EnHilo())
		{
			const char* mal = s_errores_ciclos.load(std::memory_order_relaxed) ? "cycle error" :
							  s_cruces									  ? "unseen crossing" :
							  s_largas > 3								  ? "more than 3 waits over 5 ms in 5 s" :
							  !ps2										  ? "PS1 mode" :
							  s_avalancha								  ? "a flood of answers from the IOP" :
																			nullptr;
			if (mal)
			{
				if (s_registro > 0.0)
					RegistrarHilo(segundos - s_registro, Ahora() - s_registro_ticks);
				s_veto = mal;
				Salir(nullptr);
				ProbeLog("IOP parallel (336): off for this game: %s\n", mal);
				if (s_avalancha)
					g_dejar_marca.store(true, std::memory_order_relaxed);
			}
		}
		u8 quiere = 0;
		if (ps2 && !s_veto && !otro_reparto && segundos >= kArranque && s_corrido >= kTrasEstado && segundos >= s_tarjeta_hasta && segundos >= s_lineas_hasta)
		{
			bool falta = modo == 6 && g_hace_falta.load(std::memory_order_relaxed) && !s_no_compensa;
			// 725 in the app: the last sessions found that here it costs more than it saves. Only on that core, and not for ever: main.cpp counts them.
			if (const int recordado = g_coste_recordado.load(std::memory_order_relaxed);
				falta && recordado >= 0 && !EnHilo() && g_mirar_coste.load(std::memory_order_relaxed) && recordado == PS4ThreadAffinity::IopPlace())
			{
				falta = false;
				g_coste_usado.store(true, std::memory_order_relaxed); // each time: the game's next disc has its own file, and its own count
				if (!s_recordado_dicho)
				{
					s_recordado_dicho = true;
					ProbeLog("IOP parallel (336): in this game it cost more than it saved the last time (725): at %.1f s it stays in the EE's thread\n", segundos);
				}
			}
			const bool hilo = modo == 2 || falta || modo == 4 || modo == 5 || (modo == 3 && g_lado_pedido.load(std::memory_order_relaxed) != 0);
			quiere = modo == 1 ? kMidiendo : hilo ? kEnHilo : 0;
		}
		if (quiere != g_activo)
		{
			if (EnHilo())
			{
				if (s_registro > 0.0)
					RegistrarHilo(segundos - s_registro, Ahora() - s_registro_ticks);
				Salir(nullptr);
			}
			if (quiere == kEnHilo)
				Entrar(modo, segundos);
			else
				g_activo = quiere;
			s_registro = 0.0;
		}
		if (EnHilo() && s_modo_puesto != modo)
		{
			s_modo_puesto = modo;
			s_serie = modo == 4;
			s_estricto = modo == 5;
			s_registro = 0.0;
		}
		if (!g_activo)
			return;
		const u64 ticks = Ahora();
		// 725 in the app. Never in "Parejo", where each console would decide by its own times.
		if (s_registro > 0.0 && modo == 6 && EnHilo() && !s_seg_visto && !s_no_compensa && !ForjaParejo::On() && g_mirar_coste.load(std::memory_order_relaxed))
			MirarSegundo(segundos, ticks);
		if (s_registro <= 0.0 || segundos - s_registro >= kRegistro)
		{
			if (s_registro > 0.0)
			{
				if (EnHilo())
				{
					RegistrarHilo(segundos - s_registro, ticks - s_registro_ticks);
					if (++s_seg_ventanas >= 2 && !s_seg_visto) // 725
					{
						s_seg_visto = true;
						if (s_seg_texto_n)
							ProbeLog("IOP parallel (336): wait/work of each second since it went on (725):%s\n", s_seg_texto);
					}
				}
				else
					RegistrarMedida(segundos - s_registro, ticks - s_registro_ticks);
			}
			else
				s_sim = {};
			s_m = {};
			s_t = {};
			s_c = {};
			s_largas = 0;
			s_uso = s_uso_segundos = 0.0;
			s_registro = segundos;
			s_registro_ticks = ticks;
			s_seg_n = 0; // 725
			s_seg_ticks = ticks;
			s_seg_ocupa = s_seg_espera = 0;
			s_seg_uso = s_seg_uso_segundos = 0.0;
		}
	}

	// ---- Measuring ----

	u64 EmpezarTurno()
	{
		s_sim.dentro = true;
		return Ahora();
	}

	void TerminarTurno(u64 empezo, bool corrio)
	{
		u64 ticks = Ahora() - empezo;
		ticks -= std::min(ticks, s_sim.en_ee);
		s_m.dma_ticks += s_sim.en_ee;
		s_sim.en_ee = 0;
		s_sim.dentro = false;
		s_sim.quitado += ticks;
		s_sim.pendiente += ticks;
		s_m.turnos++;
		s_m.turnos_corridos += corrio;
		s_m.turno_ticks += ticks;
		s_m.turno_max = std::max(s_m.turno_max, ticks);
		// With the thread, the EE takes at this point of the event test what the IOP asked for in the turn published at the last one,
		// once the IOP is still.
		if (s_sim.aviso_listo)
			JuntarSim(kAvisos);
		s_sim.aviso_listo = s_sim.aviso;
		s_sim.aviso = false;
	}

	void FinMedida()
	{
		static u64 s_ciclo = 0;
		const u64 ahora = cpuRegs.cycle;
		s_m.revisiones++;
		PublicarSim(static_cast<u32>(ahora - s_ciclo));
		s_ciclo = ahora;
	}

	u64 EmpezarDma() { return Ahora(); }

	void TerminarDma(u64 empezo, Aviso aviso)
	{
		s_sim.en_ee += Ahora() - empezo;
		s_sim.aviso = true;
		s_m.dma9 += aviso == kAvisoDma9;
		s_m.dma10 += aviso == kAvisoDma10;
	}

	void AvisoSbusMedido()
	{
		s_sim.aviso = true;
		s_m.sbus++;
	}
} // namespace ForjaIop
