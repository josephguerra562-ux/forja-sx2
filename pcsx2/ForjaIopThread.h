// SPDX-License-Identifier: GPL-3.0+
// Forja SX2 (336 in the app), "IOP en paralelo" ([Forja] IopParalelo; ps4/vm/main.cpp reads it).
//
// Bully's EE thread is at 98 % and 17-18 % of it is the IOP: its recompiled code, its events, its counters and its sound registers,
// run in line at nearly every EE event test (pruebas/2026-12-22_disenos/juzgar-bully-iop.md in the lab has the count and the plan).
//
//   0 off (the factory's): nothing changes, one byte read per event test.
//   1 measure: the IOP stays in the EE thread; each turn is timed, each place where the EE would have to wait for an IOP thread is
//     counted, and that thread is simulated with those times: the gain it would give, before risking anything.
//   2 use: the IOP runs in its own thread, on a core of its own, and the EE goes on.
//   3 A/B: 0 and 2 in turns, by the FPS windows (A A B B).
//   4 serial: the IOP runs in its own thread (core 0) and the EE waits for each turn. No gain: it is there to try everything else.
//   5 strict: both run, but every event test of the EE waits for the IOP first.
//
// With the thread (ForjaIopProtocolo.h): at the end of each event test the EE publishes the EE cycles the IOP may run and goes on. Before
// touching anything of the IOP's (its memory, its registers, its hardware, the sound chip, the disc, the memory cards) it waits for
// the IOP to finish what was published: Juntar(). What the IOP needs from the EE (the SIF's DMAs, an interrupt) it leaves noted, and the
// EE does it at its next event test. The IOP's own clock and the order of its own events stay exactly as they are.
//
// Everything here belongs to the EE thread unless it says otherwise.
#pragma once

#include "common/Pcsx2Defs.h"

#include <atomic>

namespace ForjaIop
{
	// The places where the EE touches the IOP's state (it has to be still there).
	enum Sitio : int
	{
		kSif0, // dmaSIF0
		kSif1, // dmaSIF1, dmaSIF2
		kVsync, // the vsync's start and end (IOP patches, controllers, memory cards, the CD's vsync)
		kHblank, // a scanline, only while an IOP counter counts them or has a gate
		kSondeo, // VMHostPoll: menus, states, pause, settings
		kTraducir, // the EE's recompiler (both recompilers share iCore.cpp's registers)
		kMem, // the EE reading or writing the IOP's memory, hardware, SPU2 or DEV9
		kSpu2, // SPU2 calls from the CPU thread
		kTope, // the IOP more than 8192 EE cycles behind
		kAvisos, // the IOP asked for a SIF DMA or an interrupt
		kModo, // modes 4 and 5
		kOtros, // states, resets, SBUS_F240's bits 18 and 19, leaving the recompiled code
		kNumSitios
	};

	// What the IOP asks the EE for.
	enum Aviso : u32
	{
		kAvisoDma9 = 1,
		kAvisoDma10 = 2,
		kAvisoSbus = 4,
		kAvisoPausa = 8, // its code went to an address without memory (iR3000A.cpp, iopRecError): stop the game
		kAvisoTarjeta = 16, // 539 in the app: the game uses a memory card: the IOP back to the EE's thread
	};

	enum Activo : u8
	{
		kMidiendo = 1,
		kEnHilo = 2,
	};

	// 0, kMidiendo or kEnHilo. Only the EE writes it, with the IOP still, so the IOP's thread may read it in its turn.
	extern u8 g_activo;
	extern std::atomic<int> g_modo; // the key, as main.cpp set it (with the markers applied)
	// Mode 3: the side HostVM.cpp asks for at each window's end (0 the IOP in the EE's thread, 1 in its own). The EE takes it, joined, at its
	// next poll.
	extern std::atomic<int> g_lado_pedido;
	// The microseconds of game with the IOP in its own thread, since the app started: HostVM.cpp's A/B line says how much of the window it was
	// (a window with a loaded state or a change of mode in it is a mix of both sides).
	extern std::atomic<u64> g_us_en_hilo;
	// 360 in the app: how far behind the IOP may be before the EE waits for it, in EE cycles (0: 8192, 28 us of game). main.cpp writes it, the
	// EE takes it when the thread goes on.
	extern std::atomic<u32> g_tope;

	// Whether a scanline matters to the IOP: its counter 1 or 3 counts them, or its counter 0 has a gate (IopCounters.cpp writes it).
	extern std::atomic<u32> g_hblank_importa;

	// 542 in the app: the ends of the SIF0's DMA that waited for the IOP's interrupts to open (Sif0.cpp), and those let go after 0.11 ms.
	extern std::atomic<u32> g_sif0_retenidas, g_sif0_soltadas;
	// 542 in the app: for how many windows of 5 s in a row there has been no SIF DMA with the thread on, after there were. A game's pads alone make
	// some each frame: with the game stopped too, a module of the IOP waits for something that will not come.
	u32 VentanasSinSif();
	// 542 in the app: mode 6, for the games whose profile says nothing: the thread only once the EE needs it (main.cpp's UpdateIopNeeded), for the
	// rest of the session. The random stops of the 1.12 (God Hand, Gran Turismo 4, Guitar Hero III) came with the thread, and in most games the EE
	// has time to spare: nothing was gained there.
	extern std::atomic<bool> g_hace_falta;
	// 722 in the app: mode 6 leaves the thread when it costs the EE more than it saves (/data/ForjaSX2/vm-iop-coste-no: not).
	extern std::atomic<bool> g_mirar_coste;
	// 725 in the app: what the 722 found, for the game's next starts. Here only numbers; main.cpp reads and writes the file, out of the game's threads.
	// Where the last sessions found that it costs more than it saves (PS4ThreadAffinity::IopPlace; -1: not known): mode 6 doesn't try it there.
	extern std::atomic<int> g_coste_recordado;
	extern std::atomic<int> g_coste_decidido; // found now, and where (-1: nothing to write down)
	extern std::atomic<bool> g_coste_usado; // this session went by g_coste_recordado
	// 542 in the app: the thread did something that stops games: main.cpp writes it down for the next start.
	extern std::atomic<bool> g_dejar_marca;
	// 542 in the app: the EE sent something to the IOP (a SIF1 DMA): for 1 ms of game the IOP follows it closely. A second call to the same RPC server
	// before the IOP took the first links that server's queue to itself, and the IOP answers for ever.
	void SifEnviado();
	void ReinicioDelIop(); // 542 in the app: the EE is about to restart the IOP with other modules: its boot in the EE's thread, as the console's
	void EscribirParada(); // the log of a stopped game: the SIF's registers and SIFMAN's lists of notices

	void JuntarLento(Sitio sitio);
	void AtenderLento(Sitio sitio);
	bool EstoyEnElHilo();
	bool LineaLenta();

	// The IOP runs in its own thread now: nothing of it may be read or written from the EE without Juntar().
	__forceinline_odr bool EnHilo()
	{
		return (g_activo & kEnHilo) != 0;
	}

	// The EE is about to touch the IOP's state.
	__forceinline_odr void Juntar(Sitio sitio)
	{
		if (g_activo) [[unlikely]]
			JuntarLento(sitio);
	}
	// Ditto, and does first what the IOP asked for (a SIF DMA and a state's saving have to find it done).
	__forceinline_odr void JuntarYAtender(Sitio sitio)
	{
		if (g_activo) [[unlikely]]
			AtenderLento(sitio);
	}

	// For the functions both sides call: whether this is the IOP's thread. From the EE's with the IOP running, it is an access nobody
	// joined for: it is counted, waited for, and the thread goes off for the session.
	__forceinline_odr bool SoyElIop()
	{
		return EnHilo() && EstoyEnElHilo();
	}
	// The SBUS flags change on both sides: in one locked instruction. (Functions, so the pointer counts as an aligned u32's: on
	// psHu32 itself, a byte array's, the compiler asked for the library's atomics, which this build does not have.)
	__forceinline_odr void Poner(u32* reg, u32 bits)
	{
		__atomic_fetch_or(reg, bits, __ATOMIC_SEQ_CST);
	}
	__forceinline_odr void Quitar(u32* reg, u32 bits)
	{
		__atomic_fetch_and(reg, ~bits, __ATOMIC_SEQ_CST);
	}

	// 397 in the app, from the thread that shares the IOP's core (the chain's copy): whether to give it the core now. A turn given with
	// nothing to do in it costs ~20 us (two changes of thread), and the copy gave one every 15 us: half of its time.
	bool QuiereNucleo();

	void Avisar(Aviso aviso); // from the IOP's thread
	void AvisarDma(Aviso aviso, u32 madr, u32 bcr); // ditto, a SIF DMA: counted if its registers aren't the same when the EE does it (540 in the app)
	void Pausar(); // ditto: stop the game (it ends its turn there)
	void Tocado(); // from the EE: the IOP has something to look at now (an interrupt, an event)
	// 539 in the app: a command to a memory card (Sio2.cpp, in whichever thread the IOP runs). Guitar Hero III stopped for good at "checking
	// the memory card" in about half of the tries with the IOP in its own thread, and in none without it. While a game uses the card, and 3 s
	// more, the IOP runs in the EE's thread, as in PCSX2: no game needs the speed there. `datos`: more than asking whether there is a card;
	// games that only ask, all the time, keep the thread (the first question in 5 s counts as a use).
	void Tarjeta(bool datos);

	// A scanline's start or end (~31.000 a second): true when nothing in the IOP looks at it.
	__forceinline_odr bool Linea()
	{
		return g_activo && LineaLenta();
	}

	// The EE's event test, with the thread: its start, the IOP's place in it, and its end.
	void EmpezarRevision();
	void AtenderAvisos();
	void TerminarRevision();

	// Ditto, measuring: around the IOP's turn, and the end.
	u64 EmpezarTurno();
	void TerminarTurno(u64 empezo, bool corrio);
	void FinMedida();
	// Measuring: a SIF DMA the IOP starts. With the thread, the EE does it (it writes the EE's memory), so it is not the IOP's time.
	u64 EmpezarDma();
	void TerminarDma(u64 empezo, Aviso aviso);
	void AvisoSbusMedido();

	// VMHostPoll, at most 100 times a second, after Juntar: turns on and off, watches, and writes the log's line every 5 s.
	void Sondeo(double segundos, bool corriendo);
	// The EE (and the IOP) start again, or a state is about to be loaded: off until the game has run for a while.
	void Reinicio(bool juego_nuevo);
	// Off right now, keeping everything as it was (before VMManager::Shutdown).
	void Salir(const char* motivo);
} // namespace ForjaIop
