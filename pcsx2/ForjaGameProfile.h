// SPDX-License-Identifier: GPL-3.0+
// Forja SX2: per-game profiles, in layers like Dolphin's game settings:
//   1. the global settings: ajustes.ini (the launcher's Settings page) and nucleos.txt;
//   2. the factory profile in the package, resources/perfiles/<SERIAL>.ini: what was measured on the console for that game;
//   3. the player's profile, PCSX2's own gamesettings/<SERIAL>_<CRC>.ini (written by the L3+R3 menu), which always wins.
// Both files use PCSX2's sections ([EmuCore/Speedhacks], [EmuCore/GS], ...) plus [Forja] for this port's own settings. What a
// profile sets explicitly also wins over the GameDB, key by key (VMManager::ApplyGameFixes), so a profile can drop one GameDB
// fix and keep the rest, which EnableGameFixes = false could not.
#pragma once

#include "Config.h"
#include "ForjaParejo.h" // 568 in the app
#include "INISettingsInterface.h"
#include "VMManager.h"
#include "common/FileSystem.h"
#include "common/MemorySettingsInterface.h"
#include "common/Path.h"
#include "fmt/format.h"

#include <algorithm>
#include <cstdio>
#include <set>
#include <string>
#include <string_view>

// 159 in the app: true in a build made on the lab's PC (ps4/vm/PatchDownload.cpp): the package's own profile comes first.
extern bool g_forja_build_casa;

namespace ForjaGameProfile
{
	// Where a value comes from, shown by the L3+R3 menu.
	enum class Origin : unsigned
	{
		Global = 0,
		Factory = 1,
		Player = 2,
		Lab = 3, // compilation 131: the lab's file, /data/ForjaSX2/pruebas.ini
		Safe = 4, // compilation 131: turned off by "Modo seguro"
	};

	struct Values
	{
		std::string serial;
		u32 crc = 0;
		bool has_factory = false;
		bool has_player = false;
		// [Forja] VideoMode: -1 not set (ajustes.ini decides), 0 off, 1 on.
		int video_mode = -1;
		Origin video_mode_origin = Origin::Global;
		// [Forja] VideoEECycleRate: the EE rate while a movie plays, -3..0; 1 = not set (-3).
		int video_ee_rate = 1;
		Origin video_ee_rate_origin = Origin::Global;
		// [Forja] FrameGen: -1 not set (ajustes.ini decides), 0 off, 1 on, 2 fluid (compilation 40: every refresh the game's
		// frames leave gets a generated one; OrbisFrameGenPacing.h), 3 "30 fijos" (540 in the app: ps4/core/framegen/ForjaFgCap.h).
		int frame_gen = -1;
		Origin frame_gen_origin = Origin::Global;
		// 541 in the app: [Forja] Parejo, two runs that are the same (ForjaParejo.h); only from the lab's file.
		int parejo = 0;
		Origin parejo_origin = Origin::Global;
		// [Forja] Nucleos: nucleos.txt's syntax on one line ("EE=1 VU1=2 GS=3 AUDIO=5 AYUDANTES=4"); empty or "global" =
		// nucleos.txt (or the built-in cores).
		std::string cores;
		Origin cores_origin = Origin::Global;
		// [Forja] CpuAuto (compilation 35): the automatic PS2 CPU speed's floor, -6..-1 (27 % to 75 %); 0 off; 1 = not set
		// (off). The emulator lowers the EE rate towards it while the game cannot keep full speed (main.cpp, UpdateCpuAuto).
		int cpu_auto = 1;
		Origin cpu_auto_origin = Origin::Global;
		// [Forja] VU1Quitar (compilation 44): the VU1 programs the filter leaves out, their start addresses in hex ("0d30,0f48").
		std::string vu1_skip;
		Origin vu1_skip_origin = Origin::Global;
		// [Forja] GSQuitar (compilation 51): the groups of draws the GS filter leaves out, their keys in hex ("1c07ff5,0e00a44";
		// GSRendererHW.cpp has what a key holds).
		std::string gs_filter;
		Origin gs_filter_origin = Origin::Global;
		// [Forja] SaltarCuadros (compilation 47): the GS frame skip, -1 not set (off), 0 off, 1 auto, 2 always (one frame in
		// two), 3 always with the guard's short pauses ("1 de 2 rápido", compilation 86; 82-85: without the guard). main.cpp,
		// UpdateGsSkip; GSRendererPS4.cpp, VSync.
		int gs_skip = -1;
		Origin gs_skip_origin = Origin::Global;
		// Compilation 146: [Forja] SaltarCuadrosOcultaPantalla, for a game that draws each frame into the picture the TV shows
		// (Dragon Ball Z BT4): that picture is hidden as soon as a frame is chosen to be left out (GSRendererPS4.cpp).
		int gs_skip_hide_shown = -1;
		Origin gs_skip_hide_shown_origin = Origin::Global;
		// 146 in the app: [Forja] SaltoCuidaCuadros, "Al vuelo cuida los cuadros" (ps4/vm/main.cpp): a step up of the cycle skip that
		// cuts the game's frames goes back. Off unless the game's profile turns it on (Downhill Domination, God of War II) until measured.
		int skip_keeps_frames = -1;
		Origin skip_keeps_frames_origin = Origin::Global;
		// 154 in the app: [Forja] SaltoTecho, "Techo del salto": the most sixteenths "Salto de ciclo: Al vuelo" may go up to (ps4/vm/main.cpp,
		// ForjaSkipTecho). -1 (or 48) none. Off unless the profile says.
		int skip_ceiling16 = -1;
		Origin skip_ceiling16_origin = Origin::Global;
		// 272 in the app: [Forja] SaltoBajaSolo, "Salto que baja solo" (ps4/vm/main.cpp, ForjaSkipInstantVsync): 1 on, 2 A/B through
		// "Copia A/B" (B with it, each side with its own skip). 274: on from the factory (-1 = 1); 0 off; 3 A/B of its pace (B every
		// 300 vsyncs, A every 600). 276: every 300 from the factory (B won the 274's A/B).
		int skip_probe = -1;
		Origin skip_probe_origin = Origin::Global;
		// 277 in the app: [Forja] SaltoSinTirones, "Salto sin tirones" (ps4/vm/main.cpp, ForjaSkipInstantVsync): 1 a vsync in which the EE
		// translated code or waited for the disc is out of the cycle skip's count. Off unless the profile says.
		int skip_hitch_free = -1;
		Origin skip_hitch_free_origin = Origin::Global;
		// 154 in the app: [Forja] FlipEnHilo, "Flip en su propio hilo" (ps4/core/ForjaFlipThread.h): 1 the GPU-side flip from a thread
		// of its own instead of the GS thread; 2 (155) that thread waits for the frame and flips from the CPU. Off unless the profile says.
		int flip_thread = -1;
		Origin flip_thread_origin = Origin::Global;
		// 157 in the app: [Forja] VU1RegistrosEntreBloques, "Registros entre bloques" (pcsx2/x86/microVU_Branch.inl): 1 the VU1's direct
		// branches hand their whole VF registers on to the next block. Off unless the profile says.
		int vu1_keep_regs = -1;
		Origin vu1_keep_regs_origin = Origin::Global;
		// 158 in the app: [Forja] VU1TresOperandos, "Tres operandos" (pcsx2/x86/microVU_Upper.inl): 1 the VU1's FMACs write their own
		// register with AVX instead of copying Fs first. [Forja] VU1MemoriaEnRegistro, "Memoria del VU1 en un registro"
		// (pcsx2/x86/microVU_Misc.inl): 1 VU memory's address in a GPR for the rest of the block instead of a movabs at each access.
		// Off unless the profile says.
		int vu1_three_op = -1;
		Origin vu1_three_op_origin = Origin::Global;
		int vu1_mem_reg = -1;
		Origin vu1_mem_reg_origin = Origin::Global;
		// 159 in the app: [Forja] VU1BanderasJustas, "Banderas justas" (pcsx2/x86/microVU_Flags.inl, microVU_Analyze.inl): 1 the VU1
		// computes only the MAC flags a read can see (not the last four of each block). Off unless the profile says.
		int vu1_mac_just = -1;
		Origin vu1_mac_just_origin = Origin::Global;
		// 161 in the app: [Forja] VU1CuentaCiclos, "Ciclos en una sola cuenta" (pcsx2/x86/microVU_Compile.inl): 1 each VU1 block checks
		// and counts its cycles with one subtraction. Off unless the profile says.
		int vu1_one_count = -1;
		Origin vu1_one_count_origin = Origin::Global;
		// 162 in the app: [Forja] VU1MacEnSaltos, "MAC justa en los saltos" (pcsx2/x86/microVU_Flags.inl): 1 a VU1 block before a JR/JALR
		// computes only the MAC instances the next program can read (2), not 4. Off unless the profile says.
		int vu1_mac_jump = -1;
		Origin vu1_mac_jump_origin = Origin::Global;
		// 163 in the app: [Forja] VU1MacAlFinal, "MAC al final" (pcsx2/x86/microVU_Upper.inl, microVU_Branch.inl): 1 each VU1 block saves its
		// last FMAC's result and the program's end computes the MAC flag the next program starts with. Off unless the profile says.
		int vu1_mac_end = -1;
		Origin vu1_mac_end_origin = Origin::Global;
		// 151 in the app: [Forja] VifMenosTurnos, "VIF1 en menos turnos" (pcsx2/R5900.cpp, CPU_INT): the VIF1 DMA's next step, due in fewer
		// cycles than this, runs in the same pass of the event scan instead of a new event test (PCSX2 does it under 4 cycles). Off (the 4)
		// unless the game's profile sets it: God of War II, measured.
		int vif1_fuse = -1;
		Origin vif1_fuse_origin = Origin::Global;
		// 167 in the app: [Forja] VifEnTramos, "VIF en tramos" (pcsx2/Vif_Transfer.cpp, MTVU.cpp): 1 the EE sends the VU thread the runs of
		// VIF1 codes only the VU1 needs in one piece (it starts checking and goes on by itself). Off unless the profile says.
		int vif_tramos = -1;
		Origin vif_tramos_origin = Origin::Global;
		// 169 in the app: [Forja] VU1ColaKB, "Cola corta del VU1" (pcsx2/MTVU.cpp, g_orbis_mtvu_ring_kb): the VU thread's ring lap in KB
		// (256..16384; the whole 16 MB unless the profile says). VU1ColaAlterna = 1 (a test): the lap goes 16384, 2048, 1024, 512 KB,
		// 20 s each, round and round, and the 5 s meter says which one ran, to compare them in the same scenes.
		int vu1_ring_kb = -1;
		Origin vu1_ring_kb_origin = Origin::Global;
		int vu1_ring_alt = -1;
		Origin vu1_ring_alt_origin = Origin::Global;
		// 170 in the app: [Forja] VifAdelanto, "VIF1 por adelantado" (pcsx2/Vif1_Dma.cpp, MTVU.cpp): 1 asks memory early for the whole VIF1
		// packet the next pass reads and for the VU ring's next lines. Off unless the profile says.
		int vif_adelanto = -1;
		Origin vif_adelanto_origin = Origin::Global;
		// 171 in the app: [Forja] GSVerticesUnaVez, "Vértices una vez" (pcsx2/GS/Renderers/Common/GSVertexTrace.cpp): 1 a draw's minimum and
		// maximum read each vertex once (it starts checking and goes on by itself). Off unless the profile says.
		int gs_vt_once = -1;
		Origin gs_vt_once_origin = Origin::Global;
		// 183 in the app: [Forja] GSDibujoAB, "A/B en un dibujo" (pcsx2/GS/GSState.cpp): 1 joins and draws the pieces back one by one (a
		// check), 2 one draw with both textures when the two configurations match (3: also with the second alpha pass).
		// 190: 2 for every game unless the profile says (ps4/vm/main.cpp).
		int gs_ab = -1;
		// 322 in the app (test version): [Forja] GSDibujoRepetido, "Dibujo repetido" (pcsx2/ForjaGsRepeat.h): 1 only measures and compares
		// (never draws the short way), 2 the short way, 3 A/B (the short way on side B, two windows each). Off unless the profile says.
		int gs_rep = -1;
		// 464 in the app: [Forja] ResolucionCede: one step less of internal resolution where the GPU is full and the game under its speed.
		int res_gives = -1;
		Origin res_gives_origin = Origin::Global;
		Origin gs_rep_origin = Origin::Global;
		bool safe_mode_expired = false; // 512 in the app: the guardian's Modo seguro was another build's
		bool gs_rep_blocked = false; // "Modo seguro" Total or the guardian's list: off, the markers too (main.cpp)
		// 333 in the app (test version): [Forja] GSParesJuntos, "Pares juntos" (pcsx2/ForjaGsPares.h, GS/GSState.cpp): a fighter's pieces,
		// sent twice each (opaque, then subtracted), drawn as every first pass and then every second. 1 measures and checks, drawing piece
		// by piece; 2 on; 3 A/B by windows (on side B, two windows each). Off unless the profile says.
		int gs_pares = -1;
		Origin gs_pares_origin = Origin::Global;
		// 349 in the app (test version): [Forja] GSFranjas, "Franjas juntas" (GS/GSState.cpp): a full-screen pass the game sends in strips of
		// the scissor (the same sprite, one strip after another) drawn as one. 1 on. Off unless the profile says.
		int gs_franjas = -1;
		Origin gs_franjas_origin = Origin::Global;
		// 378 in the app (test version): [Forja] GSBorradoUnaVez, "Borrado una vez" (GS/ForjaClearOnce.h): 0 off, 1 only checks, 2 on; and
		// [Forja] GSTrazaDelante, "Traza delante" (GS/ForjaGsDosHilos.h): 0 off, 1 compares, 2 on. -1: off.
		int gs_clear_once = -1;
		Origin gs_clear_once_origin = Origin::Global;
		// 415 in the app: [Forja] LecturasGrandes (pcsx2/ForjaLecturas.h): 1, a picture that the game takes back from the GS is right.
		int lecturas = -1;
		Origin lecturas_origin = Origin::Global;
		// 393 in the app (test version): [Forja] GSABDosFormatos, "Pares de dos formatos" (GS/GSState.cpp g_forja_gs_ab_mix): 0 off, 1 "A/B en
		// un dibujo" also joins a 256-colour texture with a 16-colour one, 2 and "Dibujo repetido" follows AA1 draws. -1: off.
		int gs_ab_mix = -1;
		Origin gs_ab_mix_origin = Origin::Global;
		// 545 in the app: [Forja] GSABPorPasadas, "A/B por pasadas" (GS/GSState.cpp, ForjaAbFlush): 0 off, 1 on, 5 (571, every game's) once the
		// GS thread is full of such pieces (ps4/vm/HostVM.cpp). -1: off.
		int gs_ab_passes = -1;
		Origin gs_ab_passes_origin = Origin::Global;
		int gs_trace_front = -1;
		Origin gs_trace_front_origin = Origin::Global;
		// 383 in the app (test version): [Forja] GSGrabadorCompleto, "Grabador completo" (GS/Renderers/Vulkan/GSDeviceVK.h, ForjaVkRec::More):
		// 1 on, with "Grabar dibujos en otro hilo". -1: off.
		int gs_rec_more = -1;
		Origin gs_rec_more_origin = Origin::Global;
		// 194 in the app: [Forja] VU1AvisoPorPedazo (pcsx2/MTVU.cpp g_orbis_mtvu_batch, the PS5 port's OrbisMTVUBatch, never set in Forja): 1
		// the EE tells the VU thread about new work once per VIF1 piece instead of once per packet. Off unless the profile says.
		int mtvu_batch = -1;
		Origin mtvu_batch_origin = Origin::Global;
		// 195 in the app: [Forja] VifHilo, "VIF en su hilo" (pcsx2/Vif_Transfer.cpp, ForjaVifThread.h): 1 the VIF1's codes run on their own
		// thread. Off unless the profile says.
		int vif_hilo = -1;
		Origin vif_hilo_origin = Origin::Global;
		// 205 in the app: [Forja] EventosSinPrisa, "Eventos sin prisa" (pcsx2/COP0.cpp): 1 EI and ERET ask for an event test 4 cycles on
		// only when an interrupt or VU0 is waiting. Off unless the profile says.
		int ev_calm = -1;
		Origin ev_calm_origin = Origin::Global;
		// 208 in the app: [Forja] VifCortesJuntos, "Cortes del VIF1 juntos" (pcsx2/Vif1_Dma.cpp): 1 a VIF1 timing break joins the scan like
		// a step that moved data (needs VifMenosTurnos). Off unless the profile says.
		int vif_breaks = -1;
		Origin vif_breaks_origin = Origin::Global;
		// 211 in the app: [Forja] SonidoEnTandas, "Sonido en tandas" (pcsx2/IopCounters.cpp): the SPU2's tick every N samples (2-8).
		// Off unless the profile says.
		int spu2_batch = -1;
		Origin spu2_batch_origin = Origin::Global;
		// 212 in the app: [Forja] VifBucleRapido, "Bucle rápido del VIF1" (pcsx2/Vif_Transfer.cpp): 1 the fast VIF1 codes in an inner loop
		// with their pointer and words left in registers. Off unless the profile says.
		int vif_inner = -1;
		Origin vif_inner_origin = Origin::Global;
		// 239 in the app: [Forja] VifUnaPasada, "VIF1 de una pasada" (pcsx2/Vif1_Dma.cpp): a VIF1 step that joins the event scan with nothing
		// else due goes on in place, and a DMA tag's two NOPs (TTE) are written directly. 1 only checks, 2 checks first and goes on after
		// 65,536 clean checks of each. Off unless the profile says.
		int vif_una_pasada = -1;
		Origin vif_una_pasada_origin = Origin::Global;
		// 241 in the app: [Forja] EESemaforos, "Semáforos sin el núcleo" (pcsx2/OrbisEESema.h): WaitSema/SignalSema calls whose outcome
		// is plain (no thread waits or wakes) answered without the PS2 kernel, where it keeps each count learned from the first calls.
		// 1 only checks, 2 checks first and answers after 65,536 clean checks of each; 3 (243 in the app) also the calls right after an
		// interrupt, with a verdict of their own. Unset: 2, for every game (243 in the app).
		int ee_semaforos = -1;
		Origin ee_semaforos_origin = Origin::Global;
		// 244 in the app: [Forja] EEHiloCache, "Hilo sin el núcleo" (pcsx2/OrbisEEHle.h): the PS5 port's GetThreadId cache, off in this
		// port. 1 only checks, 2 checks first and answers after 65,536 the same as the kernel. Unset: 2, for every game (245 in the app).
		int ee_hilo_cache = -1;
		Origin ee_hilo_cache_origin = Origin::Global;
		// 245 in the app: [Forja] IOPEnTandas, "IOP en tandas" (pcsx2/R3000A.cpp, ForjaIopMayWait): the IOP, awake, left behind while it owes
		// fewer than this many EE cycles and nothing is due for it (246: up to 8192; its 384-cycle wait is not an event), and run all at
		// once later. Off unless the profile says.
		int iop_tandas = -1;
		Origin iop_tandas_origin = Origin::Global;
		// 248 in the app: [Forja] VU1AvisosTanda, "Avisos del VU1 en tandas" (pcsx2/MTGS.cpp, MTGS.h): the VU1 programs' GS packet notices
		// held and sent together, up to this many (2-64). Off unless the profile says.
		int vu1_avisos_tanda = -1;
		Origin vu1_avisos_tanda_origin = Origin::Global;
		// 249 in the app: [Forja] VifCadenaEnBruto, "Cadena en bruto" (pcsx2/MTVU.cpp, Vif1_Dma.cpp): 1 the VU thread walks every VIF1 chain
		// itself from the game's RAM and checks it against what the EE sends (changes nothing); 2 (250 in the app, "Cadena copiada") the EE
		// copies each chain at its start and the VU thread reads that copy (and the EE checks every tag it reads against the copied one).
		// Off unless the profile says.
		int vif_cadena = -1;
		Origin vif_cadena_origin = Origin::Global;
		// 344 in the app (test version): [Forja] VifCadenaSinEE, "Cadena sin el EE" (pcsx2/ForjaSinEE.cpp): 1 one VIF1 chain in two compared
		// with the lists the copy thread makes of it (the game runs as always), 2 the EE takes the chains a run of tags at a time from those
		// lists, 3 the same A/B (A A B B Performance windows). Off unless the profile says; vm-vif-sinee-no turns it off.
		int vif_sinee = -1;
		Origin vif_sinee_origin = Origin::Global;
		// 366 in the app: [Forja] VifSinEEEspera, thousands of EE cycles a chain may be left waiting for its lists (-1 or 0: walked).
		int vif_sinee_gif = -1; // 408 in the app (test version): [Forja] VifSinEEGif, the lists also taken while PATH3 sends a texture (ForjaSinEE.cpp)
		Origin vif_sinee_gif_origin = Origin::Global;
		// 448 in the app: [Forja] VifSinEEBitsDT, 1: also in a game that sets the VU1's D or T bit (FBRST). Only for one that was watched with it.
		// 575 in the app: [Forja] GSTexturasPorContenido, 1: the texture cache by content (PCSX2's "Full" preloading) in a game that its game
		// list keeps in "Partial". Only for one that was watched with it.
		int gs_full_textures = 0;
		Origin gs_full_textures_origin = Origin::Global;
		int vif_sinee_dt = -1;
		Origin vif_sinee_dt_origin = Origin::Global;
		int vif_sinee_espera = -1;
		Origin vif_sinee_espera_origin = Origin::Global;
		// 264 in the app: [Forja] VifRecorridoRapido, "Recorrido rápido" (pcsx2/MTVU.cpp): the VU thread's walk of the chain takes the
		// codes that come most in one loop with its place in registers (the 262's "Recorrido con anticipo" lost and is gone). 1 on, 2 A/B
		// (each Performance window, B on first). Off unless the profile says; vm-vif-rapido-no turns it off.
		// 290 in the app, "Recorrido en tandas": 3 on with the walk in batches (once it has what the VU thread asked for, it goes on through
		// the piece), 4 the same with batches A/B through "Copia A/B" (B with them). vm-vif-tandas-no leaves the fast loop alone.
		int vif_rapido = -1;
		Origin vif_rapido_origin = Origin::Global;
		// 215 in the app: [Forja] EERelojEnRegistro, "Reloj en registro" (pcsx2/x86/ix86-32/iR5900.cpp): 1 the EE's cycle counter in r11
		// between linked blocks. Off unless the profile says; taken at the next recompiler reset.
		int ee_cycle_reg = -1;
		Origin ee_cycle_reg_origin = Origin::Global;
		// 423 in the app: [Forja] EESalidasCortas, "Salidas cortas" (iR5900.cpp): 1 the EE's block exits without memory (with the one above).
		int ee_direct_quads = 0; // 495 in the app: [Forja] EECuadruplesDirectos (iR5900.cpp), with EEDirecciones
		Origin ee_direct_quads_origin = Origin::Global;
		int ee_same_addr = 0; // 494 in the app: [Forja] EEDireccionRepetida (iR5900.cpp), with EEDirecciones
		Origin ee_same_addr_origin = Origin::Global;
		int ee_return_stack = 0; // 493 in the app: [Forja] EEPilaRetornos, "Pila de retornos" (iR5900.cpp), with the next one
		Origin ee_return_stack_origin = Origin::Global;
		int ee_short_exits = -1;
		Origin ee_short_exits_origin = Origin::Global;
		// 425 in the app: [Forja] EEBanderasVU0, 1 the COP2 flags only where the game reads them; EEDirecciones, 1 the offsets of its loads and
		// stores in the access (both iR5900.cpp).
		int ee_vu0_lazy = -1;
		Origin ee_vu0_lazy_origin = Origin::Global;
		int ee_direct = -1;
		Origin ee_direct_origin = Origin::Global;
		// 437 in the app: [Forja] EEFuncionesMano, 1 small functions that a game calls over and over, written by hand (ForjaFunciones.h).
		// 507: 2 also the ones of ForjaManoTabla.h, that weigh in one game each (found by the hash of their code, whatever the game says it is);
		// [Forja] EEManoCuales, which families of those, a bit each (ForjaManoTabla.h).
		int ee_hand_functions = -1;
		Origin ee_hand_functions_origin = Origin::Global;
		int ee_hand_which = -1;
		Origin ee_hand_which_origin = Origin::Global;
		// 529 in the app: [Forja] EEManoCosto, the share (%) of their PS2 cycles that the game is charged with the PS2's CPU at 300 % (all of them at
		// 200 % and under; x86/ix86-32/iR5900.cpp, ForjaManoHaz). Nothing or 0: all of them always.
		int ee_hand_cost = -1;
		Origin ee_hand_cost_origin = Origin::Global;
		// 426 in the app: [Forja] EESumas, 1 the EE's additions with the masks from a table (x86/ForjaSumas.h); 427: 2 also without the clamps
		// that change nothing (x86/iFPU.cpp).
		int ee_fast_add = -1;
		Origin ee_fast_add_origin = Origin::Global;
		// 515 in the app: [Forja] EEExactoCorto, "Decimales exactos cortos" (x86/iFPUd.cpp): in the games whose decimals are exact (GameDB,
		// eeClampMode 3), each operation first in single precision, and as before when its result isn't a plain one. With EESumas.
		int ee_short_full = -1;
		Origin ee_short_full_origin = Origin::Global;
		// 216 in the app: [Forja] EEBloquesLargos, "Bloques largos" (pcsx2/x86/ix86-32/iR5900.cpp): 1 an EE block goes on past a forward
		// conditional branch and over a short "b", with the game's registers still in host registers. Off unless the profile says; taken
		// at the next recompiler reset. 217: 2 up to 16 branches in 1024 bytes, the likely ones too. 502: 3 "Regiones", a branch forward to
		// a place in the same block stays in it (only with EESalidasCortas).
		int ee_trace = -1;
		Origin ee_trace_origin = Origin::Global;
		// 218 in the app: [Forja] VU1XgkickUnaPasada, "XGKICK en una pasada" (pcsx2/x86/microVU_Lower.inl, Gif_Unit.h): 1 each XGKICK's
		// GIF tags walked once. 219: on unless the profile says 0 (main.cpp).
		int vu1_xgkick_one = -1;
		Origin vu1_xgkick_one_origin = Origin::Global;
		// 235 in the app: [Forja] VU1AMano, "VU1 a mano" (pcsx2/ForjaVU1Mano.cpp): Shadow of the Colossus's VU1 program 0x05b0 written by
		// hand. 1 compared with microVU (microVU's result kept), 2 used once 256 comparisons came out clean. Off unless the profile says.
		int vu1_mano = -1;
		Origin vu1_mano_origin = Origin::Global;
		// 266 in the app: [Forja] VU1AManoRecorte, "Recorte a mano" (pcsx2/ForjaVU1Mano.cpp): with VU1AMano 2, the runs with a triangle for
		// the clip routine done by hand too (none needing the real clipper). 1 on, 2 A/B through "Copia A/B". Off unless the profile says.
		int vu1_mano_recorte = -1;
		Origin vu1_mano_recorte_origin = Origin::Global;
		// 331 in the app: [Forja] VU1RecorteMano, "Recortador a mano" (pcsx2/ForjaVU1Mano.cpp): with the two above on, the runs with a triangle
		// that needs the real clipper by hand too. 1 only compared with microVU, 2 used once 256 compared runs came out the same, 3 A/B through
		// "Copia A/B". Off unless the profile says.
		int vu1_recorte_real = -1;
		Origin vu1_recorte_real_origin = Origin::Global;
		// 347 in the app: [Forja] VU1ManoBully, "VU1 a mano (Bully)" (pcsx2/ForjaVU1Mano2120.cpp): Bully's hottest VU1 microcode (0x2120 and
		// its own 0x0000) by hand. 1 only compared with microVU, 2 used once 256 compared runs came out the same, 3 A/B through "Copia A/B".
		// Off unless the profile says.
		int vu1_mano_bully = -1;
		Origin vu1_mano_bully_origin = Origin::Global;
		// 362 in the app: [Forja] VU1ManoShadow, "VU1 a mano (Shadow)" (pcsx2/ForjaVU1ManoShadow.cpp): Shadow of the Colossus's other VU1
		// programs (VU1AMano is 0x05b0's) by hand. 1 only compared with microVU, 2 each program used once 256 compared runs came out the
		// same, 3 A/B through "Copia A/B". Off unless the profile says.
		int vu1_mano_shadow = -1;
		Origin vu1_mano_shadow_origin = Origin::Global;
		// 379 in the app (test version): [Forja] VU1Ligero, "VU1 ligero" (pcsx2/Gif_Unit.h, MTVU.cpp, x86/Vif_Dynarec.cpp): 1 on. -1: off.
		int vu1_ligero = -1;
		Origin vu1_ligero_origin = Origin::Global;
		// 407 in the app (test version): [Forja] EsperasSinVueltas, a game's waits of several blocks found by the EE recompiler (x86/ix86-32/ForjaEsperas.h).
		int ee_esperas = -1;
		Origin ee_esperas_origin = Origin::Global;
		Origin gs_ab_origin = Origin::Global;
		// 335 in the app: [Forja] GsDosHilos, "GS en dos hilos" (pcsx2/GS/ForjaGsDosHilos.h): 1 only compares the packets the front would
		// leave with what the renderer reads, 2 two threads, 3 its A/B by windows (AABB), 4 the packets drawn in the same thread, 5 (460) two
		// threads only from when the GS thread is full. Off
		// unless the profile says. GsDosHilosNucleo: the front's core, 0 to 5 (4 if it isn't given).
		int gs_two = -1;
		Origin gs_two_origin = Origin::Global;
		int gs_two_core = -1;
		Origin gs_two_core_origin = Origin::Global;
		// 173 in the app: [Forja] EEPlzcwRapido, "PLZCW rápido" (pcsx2/x86/iMMI.cpp): 1 the EE's PLZCW with LZCNT and no branches. Off unless
		// the profile says.
		int ee_lzcnt = -1;
		Origin ee_lzcnt_origin = Origin::Global;
		// 296 in the app: [Forja] IOPEscriturasEnLinea, "Escrituras del IOP en línea" (pcsx2/x86/iR3000Atables.cpp): 0 the call, 1 on,
		// 2 A/B by windows; -1 not set: 0 (the 296's A/B tied in Bully's heavy area: B-A 0,00 FPS by pairs, 2026-12-15).
		int iop_inline = -1;
		Origin iop_inline_origin = Origin::Global;
		// 303 in the app: [Forja] EventosALaLarga, "Eventos a la larga" (pcsx2/R5900.cpp, R3000A.cpp): with nothing due sooner and no VU
		// running, the EE's next event test 6144 cycles away (3072) and the IOP's own wait 768 (384). 0 off, 1 on, 2 A/B by windows;
		// -1 not set: 0. 305: 1 for every game (for_all below).
		int ev_long = -1;
		Origin ev_long_origin = Origin::Global;
		// 410 in the app (test version): [Forja] EventosHilo, with the IOP in its own thread, the EE cycles to the next look with nothing due
		// sooner (6144 otherwise); [Forja] SprSinAviso, the end of a scratchpad copy without an event of its own (both pcsx2/R5900.cpp).
		int ev_hilo = -1;
		Origin ev_hilo_origin = Origin::Global;
		int spr_libre = -1;
		Origin spr_libre_origin = Origin::Global;
		// 306 in the app: [Forja] GIFMenosTurnos, "GIF en menos turnos" (pcsx2/R5900.cpp ForjaGifMayJoin, Gif.cpp): the GIF DMA's steps
		// that sent data, due in under 1024 cycles, in the same pass of the event scan when no counter, IOP event or other channel comes
		// first. 0 off, 1 on, 2 A/B by windows; -1 not set: 0. 308: 1 for every game (for_all below).
		// 492 in the app: [Forja] GIFPiezas, the GIF's pieces of one tag together (pcsx2/Gif.cpp); [Forja] AhorroAB, only to measure what the
		// 492 saves in the EE thread: 0 without it, 2 a side each window.
		int gif_pieces = 0;
		Origin gif_pieces_origin = Origin::Global;
		// 498 in the app: [Forja] TraductorAB, only to measure: these keys of the EE's recompiler as the profile has them in four windows of each eight
		// and without them in the rest, with its code made again at each change: 1 EESumas (2 without it), 2 EEDireccionRepetida,
		// 4 EECuadruplesDirectos, 8 EEPilaRetornos, 16 EEFuncionesMano (1 without it), 64 EEBloquesLargos. 512 EEExactoCorto (515 in the app). 510 in the app, without making the
		// code again: 128 EventosHilo (6144 without it), 256 the meter of the event reasons (B: off, as in the published builds).
		int rec_ab = 0;
		Origin rec_ab_origin = Origin::Global;
		int saving_ab = 1;
		Origin saving_ab_origin = Origin::Global;
		int gif_join = -1;
		Origin gif_join_origin = Origin::Global;
		// 346 in the app: [Forja] LineasConReloj, "Líneas con reloj" (307 + 309; pcsx2/Counters.cpp): the hblank edges nobody listens to run
		// late, without an event test of their own. 0 off, 1 on, 2 A/B by windows; -1 not set: 0. 1 for every game (for_all below).
		int hlines = -1;
		Origin hlines_origin = Origin::Global;
		// 346 in the app: [Forja] UnionesSinIOP, "Uniones sin la espera del IOP" (310; pcsx2/R5900.cpp ForjaJoinPastIopWait): VIF1 and GIF
		// steps join though the IOP's wait (never an event of its own) comes first. The same values; 1 for every game (for_all below).
		int join_iopwait = -1;
		Origin join_iopwait_origin = Origin::Global;
		// 336 in the app: [Forja] IopParalelo, "IOP en paralelo" (pcsx2/ForjaIopThread.h): 0 off, 1 measure and simulate, 2 its own thread, 3 A/B by the
		// FPS windows, 4 its own thread with the EE
		// waiting for each turn, 5 its own thread and the EE waiting at each event test. -1 not set: 0.
		// Off from the factory; "Modo seguro" and the guardian's list turn off a profile's.
		int iop_par = -1;
		Origin iop_par_origin = Origin::Global;
		// 360 in the app: [Forja] IopTope, how far behind the EE the IOP's thread may be, in EE cycles (-1 or 0: 8192).
		int iop_tope = -1;
		// 389 in the app (test version): [Forja] EEPorciento (x86/ix86-32/iR5900.cpp): with EECycleRate = 1, 101 to 129 per cent. -1 or 0: 130.
		int ee_percent = -1;
		Origin ee_percent_origin = Origin::Global;
		// 394 in the app (test version): [Forja] EEPorcientoA50Hz, the PS2's CPU at 101 to 130 per cent only while the game runs at 50 Hz (a
		// PAL game's own mode): there a frame that misses a refresh costs two, and at 60 Hz the same rate would only slow the game down.
		int ee_percent_50 = -1;
		Origin ee_percent_50_origin = Origin::Global;
		// 403 in the app: [Forja] EEPorcientoSiPuede, the same at any refresh rate (Bully: 130).
		int ee_percent_can = -1;
		// 467 in the app: [Forja] EEPorcientoDeGolpe: EEPorcientoSiPuede all at once or not at all, for a game that draws at each refresh or at
		// every other one and nothing in between (Shadow of the Colossus): up only when all of its work would fit in half the time.
		int ee_can_whole = -1;
		Origin ee_can_whole_origin = Origin::Global;
		// 404 in the app: [Forja] CuadroLibre, "60 FPS donde quepa" (ps4/vm/main.cpp, ForjaFreeFrameVsync): 0 no, 1 where the console has room,
		// 2 always (the lab). CuadroLibreContador is the EE address of the game's count of vsyncs in a frame, and CuadroLibreDir that of
		// the instruction that compares it with 2; without them the game doesn't offer it.
		// 512 in the app: [Forja] AprenderRitmo: what a game needed the last time, from its start (ps4/vm/main.cpp, LearnedRates). 1 for every game.
		int learn_rates = -1;
		Origin learn_rates_origin = Origin::Global;
		// 512 in the app: [Forja] EESiHaceFalta: the PS2's CPU over 100 % for a game whose profile says nothing of it, or that has none, when it
		// is what the game lacks (ps4/vm/main.cpp, UpdateEERateNeeded). 1 for every game; player_ee_rate: the player chose the CPU's speed.
		int ee_needed = -1;
		Origin ee_needed_origin = Origin::Global;
		bool player_ee_rate = false;
		// 527 in the app: [Forja] RecogerGuiones: Lua's own collector called when the game's heap is about to run out (pcsx2/ForjaGuiones.h). Bully.
		int scripts_gc = -1;
		Origin scripts_gc_origin = Origin::Global;
		int free_frame = -1, free_frame_count = -1, free_frame_code = -1;
		Origin free_frame_origin = Origin::Global, free_frame_where = Origin::Global;
		Origin ee_percent_can_origin = Origin::Global;
		Origin iop_tope_origin = Origin::Global;
		// 174 in the app: "Animación a medias" ([Forja] AnimMediasDir, AnimMediasFuncion, AnimMediasVacia; decimal EE addresses; ps4/vm/
		// main.cpp): at every vsync the word at AnimMediasDir (an entry of one of the game's function tables) goes between AnimMediasFuncion
		// and AnimMediasVacia (an empty function of the game), so that function runs one vsync out of two. Off unless all three are set.
		int anim_half_addr = -1, anim_half_fn = -1, anim_half_empty = -1;
		Origin anim_half_origin = Origin::Global;
		// 175 in the app: [Forja] VifSinCopia, "VIF sin copia" (pcsx2/MTVU.cpp, Vif_Unpack.cpp): 1 the VU thread reads each UNPACK from the
		// game's RAM (it starts checking and goes on by itself). Off unless the profile says.
		int vif_nocopy = -1;
		Origin vif_nocopy_origin = Origin::Global;
		// 152 in the app: [Forja] VU1Ahorro, "Ahorro del VU1" (pcsx2/MTVU.cpp, microVU_Execute.inl): the VU1's runs without the emitter's
		// pointers and with the PS5 port's lookup cache, and a microcode upload that changes no byte leaves the programs alone. Off
		// unless the game's profile turns it on: God of War II.
		int vu1_ahorro = -1;
		Origin vu1_ahorro_origin = Origin::Global;
		// 153 in the app: [Forja] VU1BanderasMuertas, "Banderas muertas del VU1" (pcsx2/x86/microVU_Flags.inl): 1 the status flag, 2 the
		// MAC flag, 3 both, that no VU1 code of the game reads across a JR/JALR (measured with vm-vu1-mapa). Off unless the profile says.
		int vu1_dead_flags = -1;
		Origin vu1_dead_flags_origin = Origin::Global;
		// [Forja] Huellas (compilation 55): the draw fingerprint rules turned on for the game, their huellas.ini ids with commas
		// (ps4/vm/main.cpp, LoadRules; pcsx2/ForjaGsRules.h).
		std::string rules_on;
		Origin rules_on_origin = Origin::Global;
		// [Forja] PublicoCada (compilation 82): the Guitar Hero games' crowd, drawn in software (GSHwHack.cpp, GSC_GuitarHero) once
		// every 1, 2, 4 or 8 of its passes; 0 not set (main.cpp's default).
		int crowd_every = 0;
		Origin crowd_every_origin = Origin::Global;
		// [Forja] SaltoAprendido (compilation 139, "Al vuelo con memoria"): the cycle skip, in sixteenths, the game spent most of its last
		// session at with "Al vuelo" (main.cpp writes it); the next session starts there. -1: none yet.
		int learned_skip16 = -1;
		Origin learned_skip16_origin = Origin::Global;
		// [Forja] GrabarEnOtroHilo (compilation 116): the draws' Vulkan calls on their own thread (GS/Renderers/Vulkan/
		// ForjaVkRecorder.h): 0 off; 1 on; -1 not set, on since compilation 118 (tested in the six test games, 2026-11-04).
		int draw_thread = -1;
		Origin draw_thread_origin = Origin::Global;
		// [Forja] TraductorSoftware (compilation 117): the software draws with the generated code (the JIT) instead of the C
		// version (GS/Renderers/SW/GSDrawScanline.cpp): 0 off; 1 on; -1 not set, on since compilation 118 (Dragon Ball and
		// Guitar Hero, 2026-11-04).
		int sw_jit = -1;
		Origin sw_jit_origin = Origin::Global;
		// [Forja] IopRapido (compilation 120): an IOP write into its RAM clears translated code only where there is some
		// (pcsx2/IopMem.cpp, ForjaIopMayHaveCode): 0 off; 1 on; -1 not set, off until it is measured.
		int iop_fast = -1;
		Origin iop_fast_origin = Origin::Global;
		// Compilation 122, each 0 off, 1 on, -1 not set (off until measured): [Forja] IopDormido, the IOP asleep in its idle loop in
		// the game too, not only in movies (pcsx2/R3000A.cpp, ForjaIopMaySleep); [Forja] SaltoAutoAfinado and [Forja] CpuAutoSube,
		// the rules of main.cpp's UpdateCycleSkipAuto and UpdateCpuAuto tried in herramientas/simulaciones/simular_automaticos_escenas.py.
		int iop_sleep = -1;
		Origin iop_sleep_origin = Origin::Global;
		int skip_auto_fine = -1;
		Origin skip_auto_fine_origin = Origin::Global;
		int cpu_auto_up = -1;
		Origin cpu_auto_up_origin = Origin::Global;
		// [Forja] RevisionRapida (compilation 124): the EE recompiler without the check of every block's code: 0 off, 1 on, -1 not set (off).
		int fast_code = -1;
		Origin fast_code_origin = Origin::Global;
		// [Forja] EfectosListos (compilation 127): the effects of the game's list made at its start: 0 off, 1 on, -1 not set (off).
		int effects_ahead = -1;
		Origin effects_ahead_origin = Origin::Global;
		// [Forja] CpuSinTirones (compilation 128): a CPU speed change without a recompiler reset: 0 off, 1 on, -1 not set (off).
		int cpu_seamless = -1;
		Origin cpu_seamless_origin = Origin::Global;
		// 560 in the app. [Forja] VideoSinEstorbar: the Auto of the video mode leaves a movie that already plays well alone. [Forja] VideoNitido:
		// a movie's picture enlarged with the bilinear filter. 0 off, 1 on, -1 not set (on since the 561, measured on 2026-12-28).
		int video_gentle = -1, video_smooth = -1;
		// 563 in the app. [Forja] Multitap, up to four players in this console: 0 when three controllers are on as the game starts, 1 never, 2
		// always. [Forja] MultitapPuerto: in the PS2's port 1 or 2 only, for a game that can't have one in both (0). MandosSimulados: the lab's.
		int multitap = 0, multitap_port = 0, fake_pads = 0;
		// 579 in the app. [Forja] Botones: what each button of the controller does in the game (ps4/vm/ForjaBotones.h; empty, the normal). [Forja]
		// Brillo: the picture's, in % (100 the game's own).
		std::string buttons;
		int brightness = 100;
		Origin buttons_origin = Origin::Global, brightness_origin = Origin::Global;
		// 627 in the app. [Forja] CrucetaPalanca: the d-pad and the left stick in each other's place: 1 yes, 0 no, -1 not set (ajustes.ini's).
		int dpad_stick = -1;
		Origin dpad_stick_origin = Origin::Global;
		// 695 in the app. [Forja] Vibracion: how much the controller vibrates (ForjaVibracion.h: 0 no, 1 to 3: 50, 100, 150 %); -1 not set (ajustes.ini's).
		int vibration = -1;
		Origin vibration_origin = Origin::Global;
		// 723 in the app. [Forja] Crono: the speedrun timer (ForjaCrono.h: 0 no, 1 yes, 2 speedrun mode), CronoBotones, which buttons it has, and
		// CronoLugar, its corner.
		int timer = 0, timer_buttons = 0, timer_place = 0;
		Origin timer_origin = Origin::Global, timer_buttons_origin = Origin::Global, timer_place_origin = Origin::Global;
		Origin multitap_origin = Origin::Global, multitap_port_origin = Origin::Global, fake_pads_origin = Origin::Global;
		Origin video_gentle_origin = Origin::Global, video_smooth_origin = Origin::Global;
		// [Forja] DiscoSinEsperas (compilation 130): no standing still for the console's disc: 0 off, 1 on, -1 not set (off).
		int disc_no_wait = -1;
		Origin disc_no_wait_origin = Origin::Global;
		// [EmuCore/Speedhacks] EECycleSkip * 4 + EECycleSkipQuarters of the factory profile only (compilation 109): where the cycle
		// skip's Auto starts and the least it goes to (main.cpp, UpdateCycleSkipAuto). 0 with no factory profile.
		int cycle_skip_factory = 0;
		// Compilation 131 (Joseph, 2026-11-13): the ten improvements above that were rows of No tocar (GrabarEnOtroHilo ... DiscoSinEsperas)
		// are on for every game, and Load gives each as 0 or 1: the lab's file wins, then "Modo seguro", then the game's factory profile
		// (GTA San Andreas does not start with RevisionRapida), then on. The player's own value counts only while the lab's file shows the
		// rows: hidden, a value saved by an older version would stay out of reach.
		// [Forja] ModoSeguro: 0 no; 1 partial, without the three that change how the game's code and disc are emulated (RevisionRapida,
		// CpuSinTirones, DiscoSinEsperas); 2 total, without all ten (and VMManager.cpp takes back the VU1's clamp and the repeated refreshes).
		// 622 in the app: 1 and 2 also read the disc at the PS2's own speed (VMManager.cpp).
		int safe_mode = 0;
		Origin safe_mode_origin = Origin::Global;
		// The lab's file: read at all; [Forja] MostrarFilas = 1; [Forja] Guardian = 0 (main.cpp, ForjaGuardStart).
		bool has_lab = false;
		bool lab_rows = false;
		bool guard = true;
		// Compilation 140: [Forja] GuardianApagadas, the hidden improvements the guardian turned off for this game, one at a time
		// (main.cpp, ForjaGuardStart), comma-separated; and hidden_on, the hidden ones on for it now (what the guardian picks from).
		std::string guard_off;
		std::string guard_old; // 446 in the app: the list another build's guardian left; not applied, but the first suspects here
		std::string hidden_on;
		// Compilation 132, three rows of No tocar; compilation 134 (Joseph, 2026-11-14, with the official 1.07: "siempre en sí ... e
		// invisibles al público"), on for every game and hidden like the ten above, after the 132 and the 133 on the console (God of War
		// II's VU1 95.2 -> 97.8 % speed; Shadow 9.8 -> 17.5 FPS on a push; "Código listo" made 62,000-250,000 blocks ahead a session).
		// 0 or 1 from Load; "Modo seguro" turns them off too: [Forja] CodigoListo, the EE's blocks of earlier sessions made ahead
		// (x86/ix86-32/iR5900.cpp); [Forja] SaltosVU1, a VU1 jump's cached target taken in the block's own code
		// (x86/microVU_Branch.inl); [Forja] EmpujonCuadros, a two-second raise of the PS2 CPU when the game stays at fewer frames with
		// room to spare (ps4/vm/main.cpp, UpdateFramePush).
		int code_ahead = 0;
		Origin code_ahead_origin = Origin::Global;
		int vu_jumps = 0;
		Origin vu_jumps_origin = Origin::Global;
		int frame_push = 0;
		Origin frame_push_origin = Origin::Global;
		// Compilation 136: [Forja] FGConMargen, "Cuadros generados con margen" (GSDeviceVK.cpp, OrbisFrameGenRecord): a row of No tocar,
		// in sight and off until it is tried on the console.
		int fg_margin = 0;
		Origin fg_margin_origin = Origin::Global;
		// 221 in the app: [Forja] FGSinCandado, "Cuadros generados sin candado" (GSDeviceVK.cpp): 1 frame generation flips from the
		// flip thread (the 155's "Flip sin candado") instead of the GPU-side flip. Off unless the profile says.
		int fg_free_flip = -1;
		Origin fg_free_flip_origin = Origin::Global;
		// 549 in the app: [Forja] FGAvisoUnico, "Un aviso por cuadro" (ps4/runtime/ps4_runtime.cpp): 1 the generated frame's submission
		// doesn't tell the system that the frame is in, so the game's own, right after, doesn't wait for the GPU. 550: on for every game
		// (Black at 3x with the generator, a gunfight: 17.7 and 24.0 -> 25.0 and 25.0 frames; the GS thread's wait 31-40 % -> 1.5-3 %).
		int fg_one_notice = -1;
		Origin fg_one_notice_origin = Origin::Global;
		// 229 in the app: [Forja] FGPase, the generated frame's interpolation (GSDeviceVK.cpp; ps4/core/framegen/ForjaFrameGenV2.h):
		// -1 not set ("Mezcla" since the 231), 1 the 136 pass, 2 "Generación v2", 3 "Mezcla". L3+R3 > Imagen > "Cuadros generados".
		int fg_pass = -1;
		Origin fg_pass_origin = Origin::Global;
		// 222 in the app: [Forja] EESinPushPop, "Sin push/pop en el EE" (x86/ix86-32/recVTLB.cpp, from PS5SX2): 1 the EE's
		// constant-address loads and stores go without the push/pop around their movabs. 223 in the app: on for every game unless
		// the profile says 0.
		int ee_no_pushpop = -1;
		Origin ee_no_pushpop_origin = Origin::Global;
	};

	// Forja SX2 (compilation 44): the settings center's copy (/data/ForjaSX2/centro/perfiles, fetched from the project's GitHub by
	// ps4/vm/PatchDownload.cpp) wins over the package's, so a game's tested settings reach every player without a new package.
	inline std::string FactoryPath(std::string_view serial)
	{
		const std::string name = fmt::format("{}.ini", Path::SanitizeFileName(serial));
		const std::string center = Path::Combine(EmuFolders::DataRoot, "centro/perfiles/" + name);
		// 159 in the app: not in a build made on the PC. 568: nor in "Parejo", where every console needs the same one: the package's.
		if (!g_forja_build_casa && !ForjaParejo::Pedido() && FileSystem::FileExists(center.c_str()))
			return center;
		// 2026-12-22: the lab channel's copy (ps4/vm/ForjaLaboratorio.h), only in a build made on the PC: a test's program started from
		// /data has the installed package's resources, older than its own.
		const std::string lab = Path::Combine(EmuFolders::DataRoot, "laboratorio/recursos/perfiles/" + name);
		if (g_forja_build_casa && FileSystem::FileExists(lab.c_str()))
			return lab;
		return Path::Combine(EmuFolders::Resources, "perfiles/" + name);
	}

	inline std::string PlayerPath(std::string_view serial, u32 crc)
	{
		return (serial.empty() || crc == 0) ? std::string() : VMManager::GetGameSettingsPath(serial, crc);
	}

	// Compilation 140: whether a comma-separated list (the guardian's) has this key.
	// 445 in the app: this build's number (main.cpp, before any game's profile is read; 0: a local build).
	inline int this_build = 0;

	inline bool GuardListHas(const std::string& list, std::string_view key)
	{
		size_t at = 0;
		while (at <= list.size())
		{
			const size_t end = std::min(list.find(',', at), list.size());
			if (list.compare(at, end - at, key) == 0 && end - at == key.size())
				return true;
			at = end + 1;
		}
		return false;
	}

	inline std::string_view Trim(std::string_view text)
	{
		while (!text.empty() && (text.front() == ' ' || text.front() == '\t'))
			text.remove_prefix(1);
		while (!text.empty() && (text.back() == ' ' || text.back() == '\t' || text.back() == '\r' || text.back() == '\n'))
			text.remove_suffix(1);
		return text;
	}

	// Copies every key of the game's factory profile that `si` does not set yet; returns false when there is none. It has a
	// reader of its own (sections, "key = value", whole-line ';' or '#' comments), and nothing ever writes the file back.
	// An INISettingsInterface saves itself when destroyed dirty: callers merging into one call ClearDirty() afterwards.
	// A key the file repeats is a list, as PCSX2's own "Enable = A" / "Enable = B" (compilation 44: only the first was kept).
	// Compilation 131: the reader by itself (MergeFile), for the lab's file too; with `over` the file's keys win over what `si` has.
	inline bool MergeFile(SettingsInterface& si, const std::string& path, bool over = false)
	{
		std::FILE* file = std::fopen(path.c_str(), "r");
		if (!file)
			return false;
		char line[512];
		std::string section;
		std::set<std::string> own; // "section\nkey" this file set, so its repeats add to the list
		while (std::fgets(line, sizeof(line), file))
		{
			const std::string_view text = Trim(line);
			if (text.empty() || text.front() == ';' || text.front() == '#')
				continue;
			if (text.front() == '[')
			{
				const size_t end = text.find(']');
				if (end != std::string_view::npos)
					section = std::string(Trim(text.substr(1, end - 1)));
				continue;
			}
			const size_t equals = text.find('=');
			if (equals == std::string_view::npos || section.empty())
				continue;
			const std::string key(Trim(text.substr(0, equals)));
			const std::string value(Trim(text.substr(equals + 1)));
			if (key.empty())
				continue;
			const std::string id = section + '\n' + key;
			if (own.count(id))
				si.AddToStringList(section.c_str(), key.c_str(), value.c_str());
			else if (over || !si.ContainsValue(section.c_str(), key.c_str()))
			{
				si.SetStringValue(section.c_str(), key.c_str(), value.c_str());
				own.insert(id);
			}
		}
		std::fclose(file);
		return true;
	}

	inline bool MergeFactory(SettingsInterface& si, std::string_view serial)
	{
		return !serial.empty() && MergeFile(si, FactoryPath(serial));
	}

	// Compilation 131: the lab's file, for tests on one console (Joseph, 2026-11-13: "si un día me requieras que desactive algo para
	// probarlo ... a través de mi Play"). Sent by FTP, never made by the app. Its keys win over the player's, the factory's and the
	// defaults, for every game: PCSX2's sections (VMManager.cpp merges them into the game's layer) and [Forja]'s (Load, below), where
	// MostrarFilas = 1 brings back the hidden rows of No tocar and Guardian = 0 keeps the guardian from touching "Modo seguro".
	inline std::string LabPath()
	{
		return Path::Combine(EmuFolders::DataRoot, "pruebas.ini");
	}

	// 2026-12-22: and over it the running step's keys of the automatic test (laboratorio/paso.ini, ps4/vm/ForjaLaboratorio.h), only in
	// a build made on the PC.
	inline bool MergeLab(SettingsInterface& si)
	{
		const bool lab = ForjaParejo::g_pedido != ForjaParejo::kEnLinea && MergeFile(si, LabPath(), true); // in a room, one console alone would have it
		const bool step = g_forja_build_casa && MergeFile(si, Path::Combine(EmuFolders::DataRoot, "laboratorio/paso.ini"), true);
		return lab || step;
	}

	// 512 in the app: [Forja] SinJugador = 1 in the lab's file: the game as someone who just installed the app gets it, without this console's own
	// file for it, which isn't written either. In the tests the player's file won over the profile being tried in 8 of 14 games.
	inline bool LabWithoutPlayer()
	{
		if (!g_forja_build_casa)
			return false;
		MemorySettingsInterface lab;
		int without = 0;
		return MergeLab(lab) && lab.GetIntValue("Forja", "SinJugador", &without) && without != 0;
	}

	// The game's [Forja] values, each with the layer it came from.
	inline Values Load(std::string_view serial, u32 crc)
	{
		Values v;
		v.serial = serial;
		v.crc = crc;
		const std::string player_path = PlayerPath(serial, crc);
		INISettingsInterface player(player_path);
		v.has_player = !player_path.empty() && FileSystem::FileExists(player_path.c_str()) && player.Load();
		MemorySettingsInterface factory;
		v.has_factory = MergeFactory(factory, serial);

		MemorySettingsInterface lab;
		v.has_lab = MergeLab(lab);
		if (v.has_player && LabWithoutPlayer())
			v.has_player = false;
		const auto read_int = [&](const char* key, int* value, Origin* origin) {
			if (v.has_lab && lab.GetIntValue("Forja", key, value)) // 2026-12-22: every key, not only the hidden ones
				*origin = Origin::Lab;
			else if (v.has_player && player.GetIntValue("Forja", key, value))
				*origin = Origin::Player;
			else if (v.has_factory && factory.GetIntValue("Forja", key, value))
				*origin = Origin::Factory;
		};
		read_int("Parejo", &v.parejo, &v.parejo_origin); // 541 in the app
		v.parejo = v.parejo_origin == Origin::Lab ? std::clamp(v.parejo, 0, 1) : 0;
		if (ForjaParejo::g_pedido == ForjaParejo::kEnLinea) // 569 in the app: a match with other consoles
			v.parejo = ForjaParejo::kEnLinea;
		// 589 in the app: but the player's buttons and brightness are read in a match too: each console sends its controller already changed, and
		// the brightness is only of its own picture. Without them the menu saved over what the file had.
		const bool own_there = v.has_player && v.parejo == ForjaParejo::kEnLinea;
		if (v.parejo > 0) // the same on every console: without the player's file, nor what the guardian turned off in this one
			v.has_player = false;
		read_int("VideoMode", &v.video_mode, &v.video_mode_origin);
		read_int("VideoEECycleRate", &v.video_ee_rate, &v.video_ee_rate_origin);
		read_int("FrameGen", &v.frame_gen, &v.frame_gen_origin);
		read_int("CpuAuto", &v.cpu_auto, &v.cpu_auto_origin);
		read_int("SaltarCuadros", &v.gs_skip, &v.gs_skip_origin);
		read_int("SaltarCuadrosOcultaPantalla", &v.gs_skip_hide_shown, &v.gs_skip_hide_shown_origin); // compilation 146
		read_int("SaltoCuidaCuadros", &v.skip_keeps_frames, &v.skip_keeps_frames_origin); // 146 in the app
		read_int("SaltoTecho", &v.skip_ceiling16, &v.skip_ceiling16_origin); // 154 in the app
		read_int("SaltoBajaSolo", &v.skip_probe, &v.skip_probe_origin); // 272 in the app
		read_int("SaltoSinTirones", &v.skip_hitch_free, &v.skip_hitch_free_origin); // 277 in the app
		read_int("FlipEnHilo", &v.flip_thread, &v.flip_thread_origin); // 154 in the app
		read_int("VU1RegistrosEntreBloques", &v.vu1_keep_regs, &v.vu1_keep_regs_origin); // 157 in the app
		read_int("VU1TresOperandos", &v.vu1_three_op, &v.vu1_three_op_origin); // 158 in the app
		read_int("VU1MemoriaEnRegistro", &v.vu1_mem_reg, &v.vu1_mem_reg_origin); // 158 in the app
		read_int("VU1BanderasJustas", &v.vu1_mac_just, &v.vu1_mac_just_origin); // 159 in the app
		read_int("VU1CuentaCiclos", &v.vu1_one_count, &v.vu1_one_count_origin); // 161 in the app
		read_int("VU1MacEnSaltos", &v.vu1_mac_jump, &v.vu1_mac_jump_origin); // 162 in the app
		read_int("VU1MacAlFinal", &v.vu1_mac_end, &v.vu1_mac_end_origin); // 163 in the app
		read_int("VifMenosTurnos", &v.vif1_fuse, &v.vif1_fuse_origin); // 151 in the app
		read_int("VifEnTramos", &v.vif_tramos, &v.vif_tramos_origin); // 167 in the app
		read_int("VU1ColaKB", &v.vu1_ring_kb, &v.vu1_ring_kb_origin); // 169 in the app
		read_int("VU1ColaAlterna", &v.vu1_ring_alt, &v.vu1_ring_alt_origin); // 169 in the app
		read_int("VifAdelanto", &v.vif_adelanto, &v.vif_adelanto_origin); // 170 in the app
		read_int("GSVerticesUnaVez", &v.gs_vt_once, &v.gs_vt_once_origin); // 171 in the app
		read_int("GSDibujoAB", &v.gs_ab, &v.gs_ab_origin); // 183 in the app
		read_int("GSDibujoRepetido", &v.gs_rep, &v.gs_rep_origin); // 322 in the app (test version)
		read_int("ResolucionCede", &v.res_gives, &v.res_gives_origin); // 464 in the app
		read_int("GSParesJuntos", &v.gs_pares, &v.gs_pares_origin); // 333 in the app (test version)
		read_int("GSFranjas", &v.gs_franjas, &v.gs_franjas_origin); // 349 in the app (test version)
		read_int("LecturasGrandes", &v.lecturas, &v.lecturas_origin); // 415 in the app
		read_int("GSBorradoUnaVez", &v.gs_clear_once, &v.gs_clear_once_origin); // 378 in the app (test version)
		read_int("GSABDosFormatos", &v.gs_ab_mix, &v.gs_ab_mix_origin); // 393 in the app (test version)
		read_int("GSABPorPasadas", &v.gs_ab_passes, &v.gs_ab_passes_origin); // 545 in the app
		read_int("GSGrabadorCompleto", &v.gs_rec_more, &v.gs_rec_more_origin); // 383 in the app (test version)
		read_int("GSTrazaDelante", &v.gs_trace_front, &v.gs_trace_front_origin); // 378 in the app (test version)
		read_int("GsDosHilos", &v.gs_two, &v.gs_two_origin); // 335 in the app
		read_int("GsDosHilosNucleo", &v.gs_two_core, &v.gs_two_core_origin);
		read_int("VU1AvisoPorPedazo", &v.mtvu_batch, &v.mtvu_batch_origin); // 194 in the app
		read_int("VifHilo", &v.vif_hilo, &v.vif_hilo_origin); // 195 in the app
		read_int("EventosSinPrisa", &v.ev_calm, &v.ev_calm_origin); // 205 in the app
		read_int("VifCortesJuntos", &v.vif_breaks, &v.vif_breaks_origin); // 208 in the app
		read_int("SonidoEnTandas", &v.spu2_batch, &v.spu2_batch_origin); // 211 in the app
		read_int("VifBucleRapido", &v.vif_inner, &v.vif_inner_origin); // 212 in the app
		read_int("VifUnaPasada", &v.vif_una_pasada, &v.vif_una_pasada_origin); // 239 in the app
		read_int("EESemaforos", &v.ee_semaforos, &v.ee_semaforos_origin); // 241 in the app
		read_int("EEHiloCache", &v.ee_hilo_cache, &v.ee_hilo_cache_origin); // 244 in the app
		read_int("IOPEnTandas", &v.iop_tandas, &v.iop_tandas_origin); // 245 in the app
		read_int("VU1AvisosTanda", &v.vu1_avisos_tanda, &v.vu1_avisos_tanda_origin); // 248 in the app
		read_int("VifCadenaEnBruto", &v.vif_cadena, &v.vif_cadena_origin); // 249 in the app
		read_int("VifCadenaSinEE", &v.vif_sinee, &v.vif_sinee_origin); // 344 in the app
		read_int("VifSinEEEspera", &v.vif_sinee_espera, &v.vif_sinee_espera_origin); // 366 in the app
		read_int("VifSinEEGif", &v.vif_sinee_gif, &v.vif_sinee_gif_origin); // 408 in the app
		read_int("VifSinEEBitsDT", &v.vif_sinee_dt, &v.vif_sinee_dt_origin); // 448 in the app
		read_int("GSTexturasPorContenido", &v.gs_full_textures, &v.gs_full_textures_origin); // 575 in the app
		read_int("VifRecorridoRapido", &v.vif_rapido, &v.vif_rapido_origin); // 264 in the app
		read_int("EERelojEnRegistro", &v.ee_cycle_reg, &v.ee_cycle_reg_origin); // 215 in the app
		read_int("EECuadruplesDirectos", &v.ee_direct_quads, &v.ee_direct_quads_origin); // 495 in the app
		read_int("EEDireccionRepetida", &v.ee_same_addr, &v.ee_same_addr_origin); // 494 in the app
		read_int("EEPilaRetornos", &v.ee_return_stack, &v.ee_return_stack_origin); // 493 in the app
		read_int("EESalidasCortas", &v.ee_short_exits, &v.ee_short_exits_origin); // 423 in the app
		read_int("EEBanderasVU0", &v.ee_vu0_lazy, &v.ee_vu0_lazy_origin); // 425 in the app; 428: 1 watches the game first, 2 at once
		read_int("EEDirecciones", &v.ee_direct, &v.ee_direct_origin);
		read_int("EEFuncionesMano", &v.ee_hand_functions, &v.ee_hand_functions_origin); // 437 in the app
		read_int("EEManoCuales", &v.ee_hand_which, &v.ee_hand_which_origin); // 507 in the app
		read_int("EEManoCosto", &v.ee_hand_cost, &v.ee_hand_cost_origin); // 529 in the app
		read_int("EESumas", &v.ee_fast_add, &v.ee_fast_add_origin); // 426 in the app
		read_int("EEExactoCorto", &v.ee_short_full, &v.ee_short_full_origin); // 515 in the app
		read_int("EEBloquesLargos", &v.ee_trace, &v.ee_trace_origin); // 216 in the app
		read_int("VU1XgkickUnaPasada", &v.vu1_xgkick_one, &v.vu1_xgkick_one_origin); // 218 in the app
		read_int("VU1AMano", &v.vu1_mano, &v.vu1_mano_origin); // 235 in the app
		read_int("VU1AManoRecorte", &v.vu1_mano_recorte, &v.vu1_mano_recorte_origin); // 266 in the app
		read_int("VU1RecorteMano", &v.vu1_recorte_real, &v.vu1_recorte_real_origin); // 331 in the app
		read_int("VU1ManoBully", &v.vu1_mano_bully, &v.vu1_mano_bully_origin); // 347 in the app
		read_int("VU1ManoShadow", &v.vu1_mano_shadow, &v.vu1_mano_shadow_origin); // 362 in the app
		read_int("VU1Ligero", &v.vu1_ligero, &v.vu1_ligero_origin); // 379 in the app (test version)
		read_int("EsperasSinVueltas", &v.ee_esperas, &v.ee_esperas_origin); // 407 in the app (test version)
		read_int("FGSinCandado", &v.fg_free_flip, &v.fg_free_flip_origin); // 221 in the app
		read_int("FGAvisoUnico", &v.fg_one_notice, &v.fg_one_notice_origin); // 549 in the app
		read_int("FGPase", &v.fg_pass, &v.fg_pass_origin); // 229 in the app
		read_int("EESinPushPop", &v.ee_no_pushpop, &v.ee_no_pushpop_origin); // 222 in the app
		read_int("EEPlzcwRapido", &v.ee_lzcnt, &v.ee_lzcnt_origin); // 173 in the app
		read_int("IOPEscriturasEnLinea", &v.iop_inline, &v.iop_inline_origin); // 296 in the app
		read_int("EventosALaLarga", &v.ev_long, &v.ev_long_origin); // 303 in the app
		read_int("EventosHilo", &v.ev_hilo, &v.ev_hilo_origin); // 410 in the app (test version)
		read_int("SprSinAviso", &v.spr_libre, &v.spr_libre_origin); // ditto
		read_int("GIFMenosTurnos", &v.gif_join, &v.gif_join_origin); // 306 in the app
		read_int("GIFPiezas", &v.gif_pieces, &v.gif_pieces_origin); // 492 in the app
		read_int("AhorroAB", &v.saving_ab, &v.saving_ab_origin); // ditto
		read_int("TraductorAB", &v.rec_ab, &v.rec_ab_origin); // 498 in the app
		read_int("LineasConReloj", &v.hlines, &v.hlines_origin); // 346 in the app
		read_int("UnionesSinIOP", &v.join_iopwait, &v.join_iopwait_origin); // 346 in the app
		read_int("IopParalelo", &v.iop_par, &v.iop_par_origin); // 336 in the app
		read_int("IopTope", &v.iop_tope, &v.iop_tope_origin); // 360 in the app
		read_int("EEPorciento", &v.ee_percent, &v.ee_percent_origin); // 389 in the app (test version)
		read_int("EEPorcientoA50Hz", &v.ee_percent_50, &v.ee_percent_50_origin); // 394 in the app (test version)
		read_int("EEPorcientoSiPuede", &v.ee_percent_can, &v.ee_percent_can_origin); // 403 in the app
		read_int("EEPorcientoDeGolpe", &v.ee_can_whole, &v.ee_can_whole_origin); // 467 in the app
		{
			int own_rate = 0; // 406 in the app: the PS2 CPU the player chose in L3+R3 for the game wins over the factory's "where it can"
			v.player_ee_rate = v.has_player && player.GetIntValue("EmuCore/Speedhacks", "EECycleRate", &own_rate); // 512 in the app
			if (v.ee_percent_can_origin == Origin::Factory && v.has_player && player.GetIntValue("EmuCore/Speedhacks", "EECycleRate", &own_rate))
			{
				v.ee_percent_can = 0;
				if (v.cpu_auto_origin == Origin::Factory) // 440 in the app: off only because the other one regulates
					v.cpu_auto_origin = Origin::Global;
			}
		}
		read_int("CuadroLibre", &v.free_frame, &v.free_frame_origin); // 404 in the app
		read_int("RecogerGuiones", &v.scripts_gc, &v.scripts_gc_origin); // 527 in the app
		read_int("AprenderRitmo", &v.learn_rates, &v.learn_rates_origin); // 512 in the app
		read_int("EESiHaceFalta", &v.ee_needed, &v.ee_needed_origin); // ditto
		read_int("CuadroLibreContador", &v.free_frame_count, &v.free_frame_where);
		read_int("CuadroLibreDir", &v.free_frame_code, &v.free_frame_where);
		read_int("AnimMediasDir", &v.anim_half_addr, &v.anim_half_origin); // 174 in the app
		read_int("AnimMediasFuncion", &v.anim_half_fn, &v.anim_half_origin);
		read_int("AnimMediasVacia", &v.anim_half_empty, &v.anim_half_origin);
		read_int("VifSinCopia", &v.vif_nocopy, &v.vif_nocopy_origin); // 175 in the app
		read_int("VU1Ahorro", &v.vu1_ahorro, &v.vu1_ahorro_origin); // 152 in the app
		read_int("VU1BanderasMuertas", &v.vu1_dead_flags, &v.vu1_dead_flags_origin); // 153 in the app
		read_int("PublicoCada", &v.crowd_every, &v.crowd_every_origin);
		read_int("SaltoAprendido", &v.learned_skip16, &v.learned_skip16_origin); // compilation 139
		read_int("GrabarEnOtroHilo", &v.draw_thread, &v.draw_thread_origin);
		read_int("TraductorSoftware", &v.sw_jit, &v.sw_jit_origin);
		read_int("IopRapido", &v.iop_fast, &v.iop_fast_origin);
		read_int("IopDormido", &v.iop_sleep, &v.iop_sleep_origin); // compilation 122
		read_int("SaltoAutoAfinado", &v.skip_auto_fine, &v.skip_auto_fine_origin);
		read_int("CpuAutoSube", &v.cpu_auto_up, &v.cpu_auto_up_origin);
		read_int("RevisionRapida", &v.fast_code, &v.fast_code_origin); // compilation 124
		read_int("EfectosListos", &v.effects_ahead, &v.effects_ahead_origin); // compilation 127
		read_int("CpuSinTirones", &v.cpu_seamless, &v.cpu_seamless_origin); // compilation 128
		read_int("VideoSinEstorbar", &v.video_gentle, &v.video_gentle_origin); // 560 in the app
		read_int("VideoNitido", &v.video_smooth, &v.video_smooth_origin); // 560 in the app
		read_int("Multitap", &v.multitap, &v.multitap_origin); // 563 in the app
		read_int("MultitapPuerto", &v.multitap_port, &v.multitap_port_origin);
		read_int("Brillo", &v.brightness, &v.brightness_origin); // 579 in the app
		if (own_there && v.brightness_origin != Origin::Lab && player.GetIntValue("Forja", "Brillo", &v.brightness)) // 589
			v.brightness_origin = Origin::Player;
		read_int("CrucetaPalanca", &v.dpad_stick, &v.dpad_stick_origin); // 627 in the app
		if (own_there && v.dpad_stick_origin != Origin::Lab && player.GetIntValue("Forja", "CrucetaPalanca", &v.dpad_stick)) // as the buttons
			v.dpad_stick_origin = Origin::Player;
		read_int("Vibracion", &v.vibration, &v.vibration_origin); // 695 in the app
		if (own_there && v.vibration_origin != Origin::Lab && player.GetIntValue("Forja", "Vibracion", &v.vibration))
			v.vibration_origin = Origin::Player;
		read_int("Crono", &v.timer, &v.timer_origin); // 723 in the app
		if (own_there && v.timer_origin != Origin::Lab && player.GetIntValue("Forja", "Crono", &v.timer))
			v.timer_origin = Origin::Player;
		read_int("CronoBotones", &v.timer_buttons, &v.timer_buttons_origin);
		if (own_there && v.timer_buttons_origin != Origin::Lab && player.GetIntValue("Forja", "CronoBotones", &v.timer_buttons))
			v.timer_buttons_origin = Origin::Player;
		read_int("CronoLugar", &v.timer_place, &v.timer_place_origin);
		if (own_there && v.timer_place_origin != Origin::Lab && player.GetIntValue("Forja", "CronoLugar", &v.timer_place))
			v.timer_place_origin = Origin::Player;
		v.timer = std::clamp(v.timer, 0, 2);
		v.timer_buttons = std::clamp(v.timer_buttons, 0, 1);
		v.timer_place = std::clamp(v.timer_place, 0, 3);
		read_int("MandosSimulados", &v.fake_pads, &v.fake_pads_origin);
		if (v.fake_pads_origin != Origin::Lab)
			v.fake_pads = 0;
		read_int("DiscoSinEsperas", &v.disc_no_wait, &v.disc_no_wait_origin); // compilation 130
		// Compilation 131: "Modo seguro", the lab's file, and the ten hidden improvements, each 0 or 1 from here on (see Values).
		read_int("ModoSeguro", &v.safe_mode, &v.safe_mode_origin);
		if (v.has_lab)
		{
			int shown = 0, guard = 1;
			lab.GetIntValue("Forja", "MostrarFilas", &shown);
			lab.GetIntValue("Forja", "Guardian", &guard);
			v.lab_rows = shown != 0;
			v.guard = guard != 0;
			if (lab.GetIntValue("Forja", "ModoSeguro", &v.safe_mode))
				v.safe_mode_origin = Origin::Lab;
		}
		v.safe_mode = std::clamp(v.safe_mode, 0, 2);
		if (v.has_player)
		{
			player.GetStringValue("Forja", "GuardianApagadas", &v.guard_off); // compilation 140
			// 512 in the app: a Modo seguro that the guardian put, not the player, is for the build that saw the game end badly too: every
			// improvement for all the games stayed off in that one for good, whatever was fixed later. Choosing it in the menu clears both marks; one
			// from before the 512 has only the guardian's list next to it, which the menu's row clears as well.
			int safe_build = 0;
			const bool stamped = player.GetIntValue("Forja", "ModoSeguroGuardian", &safe_build);
			if (this_build != 0 && v.safe_mode == 1 && v.safe_mode_origin == Origin::Player && (stamped ? safe_build != this_build : !v.guard_off.empty()))
			{
				v.safe_mode = 0;
				v.safe_mode_origin = Origin::Global;
				v.safe_mode_expired = true;
			}
			// 445 in the app: only while the build is the one the guardian saw end badly. A suspect it turned off stayed off for good: Shadow of
			// the Colossus and God of War II went a month without "DiscoSinEsperas" for hangs that were something else and were fixed long ago.
			// A new build tries everything again; if it was that one after all, the guardian turns it off again.
			int guard_build = 0;
			player.GetIntValue("Forja", "GuardianVersion", &guard_build);
			if (this_build != 0 && guard_build != this_build)
			{
				v.guard_old = v.guard_off;
				v.guard_off.clear();
			}
		}
		v.hidden_on.clear();
		struct Hidden
		{
			const char* key;
			int* value;
			Origin* origin;
			int safe_level; // the "Modo seguro" that turns it off
			int fallback; // with nothing said: 1 for the hidden ones, 0 for the rows still being tried (compilation 132)
			bool in_sight; // its row shows, so the player's value counts
		};
		const Hidden hidden[] = {
			{"GrabarEnOtroHilo", &v.draw_thread, &v.draw_thread_origin, 2, 1, false},
			{"TraductorSoftware", &v.sw_jit, &v.sw_jit_origin, 2, 1, false},
			{"IopRapido", &v.iop_fast, &v.iop_fast_origin, 2, 1, false},
			{"IopDormido", &v.iop_sleep, &v.iop_sleep_origin, 2, 1, false},
			{"SaltoAutoAfinado", &v.skip_auto_fine, &v.skip_auto_fine_origin, 2, 1, false},
			{"CpuAutoSube", &v.cpu_auto_up, &v.cpu_auto_up_origin, 2, 1, false},
			{"RevisionRapida", &v.fast_code, &v.fast_code_origin, 1, 1, false},
			{"EfectosListos", &v.effects_ahead, &v.effects_ahead_origin, 2, 1, false},
			{"CpuSinTirones", &v.cpu_seamless, &v.cpu_seamless_origin, 1, 1, false},
			{"DiscoSinEsperas", &v.disc_no_wait, &v.disc_no_wait_origin, 1, 1, false},
			{"CodigoListo", &v.code_ahead, &v.code_ahead_origin, 1, 1, false},
			{"SaltosVU1", &v.vu_jumps, &v.vu_jumps_origin, 1, 1, false},
			{"EmpujonCuadros", &v.frame_push, &v.frame_push_origin, 1, 1, false},
			{"FGConMargen", &v.fg_margin, &v.fg_margin_origin, 2, 0, true}, // compilation 136
		};
		for (const Hidden& h : hidden)
		{
			int value = h.fallback, read = 0;
			Origin origin = Origin::Global;
			if (v.has_lab && lab.GetIntValue("Forja", h.key, &read))
			{
				value = read != 0 ? 1 : 0;
				origin = Origin::Lab;
			}
			else if (v.safe_mode >= h.safe_level || GuardListHas(v.guard_off, h.key)) // compilation 140: or the guardian's list
			{
				value = 0;
				origin = Origin::Safe;
			}
			else if ((h.in_sight || v.lab_rows) && v.has_player && player.GetIntValue("Forja", h.key, &read))
			{
				value = read != 0 ? 1 : 0;
				origin = Origin::Player;
			}
			else if (v.has_factory && factory.GetIntValue("Forja", h.key, &read))
			{
				value = read != 0 ? 1 : 0;
				origin = Origin::Factory;
			}
			*h.value = value;
			*h.origin = origin;
			if (value != 0)
				v.hidden_on += std::string(v.hidden_on.empty() ? "" : ",") + h.key; // compilation 140
		}
		// 294 in the app (Joseph, 2026-12-14: "Que quede de fábrica, para todos"): what won in Shadow of the Colossus and God of War II
		// and then in Bully (288 -> 292 -> 293: 11,9 -> 13,9 -> 15,4 FPS, the same save), for every game whose profile says nothing.
		// The game's own value (its factory profile or the player's) stays as it was, the lab's file wins over all, and "Modo seguro"
		// (Parcial or Total) or the guardian's list leaves each as up to the 293 (-1: off; EESemaforos 2). Each keeps its file in
		// /data/ForjaSX2/ that turns it off (main.cpp). informes/MEJORAS_POR_PERFIL_2026-12-14.md.
		struct ForAll
		{
			const char* key;
			int* value;
			Origin* origin;
			int on; // the value for every game
		};
		const ForAll for_all[] = {
			{"EventosSinPrisa", &v.ev_calm, &v.ev_calm_origin, 1}, // 205
			{"IOPEnTandas", &v.iop_tandas, &v.iop_tandas_origin, 4096}, // 245-248
			{"SonidoEnTandas", &v.spu2_batch, &v.spu2_batch_origin, 4}, // 211; 294: every sample while an SPU2 IRQ is armed
			{"VifMenosTurnos", &v.vif1_fuse, &v.vif1_fuse_origin, 1024}, // 151-153
			{"VifCortesJuntos", &v.vif_breaks, &v.vif_breaks_origin, 1}, // 208
			{"VifBucleRapido", &v.vif_inner, &v.vif_inner_origin, 1}, // 212
			{"VU1AvisoPorPedazo", &v.mtvu_batch, &v.mtvu_batch_origin, 1}, // 194
			{"VU1AvisosTanda", &v.vu1_avisos_tanda, &v.vu1_avisos_tanda_origin, 64}, // 248
			{"EESemaforos", &v.ee_semaforos, &v.ee_semaforos_origin, 3}, // 243
			{"SaltoSinTirones", &v.skip_hitch_free, &v.skip_hitch_free_origin, 1}, // 277
			{"EERelojEnRegistro", &v.ee_cycle_reg, &v.ee_cycle_reg_origin, 1}, // 215
			{"EEBloquesLargos", &v.ee_trace, &v.ee_trace_origin, 2}, // 216-217
			// 430 in the app: the EE's blocks without the work that changes nothing (423 to 428). Bully's heavy place, the EE's share of its
			// core for each frame a second: 3.6 with the 422, 2.8 with the four; Shadow, GTA, Dragon Ball and God of War II less too, and the
			// same image. The first two and the additions were reviewed apart (AI-assisted) and tried with millions of random blocks on the PC; the VU0's
			// flags watch each game first (iR5900.cpp).
			{"EESalidasCortas", &v.ee_short_exits, &v.ee_short_exits_origin, 1}, // 423-424
			{"EEDirecciones", &v.ee_direct, &v.ee_direct_origin, 1}, // 425
			{"EESumas", &v.ee_fast_add, &v.ee_fast_add_origin, 4}, // 426-427; 509: 4 (496)
			{"EEBanderasVU0", &v.ee_vu0_lazy, &v.ee_vu0_lazy_origin, 1}, // 425, 428
			// 520 in the app: the exact decimals of the 158 editions whose GameDB asks for them (eeClampMode 3), done short (515). Bully in that mode
			// (PS4 Pro, 2026-12-23): 27-28 -> 31.7 FPS and 17.9 -> 21.9. On the PC: 0 differences with the long way in 16,500 random programs.
			{"EEExactoCorto", &v.ee_short_full, &v.ee_short_full_origin, 1},
			// 439 in the app: small functions by hand, known by their code (437, ForjaFunciones.h). Bully's heavy slots 2 and 3 (PS4 Pro,
			// 2026-12-23): the EE 86.4 -> 82.0 % at its 30 FPS; 36.6 -> 38.1 and 35.3 -> 36.3 FPS with "60 FPS donde quepa". Other games: no change.
			// 509: 2, also the ones of ForjaManoTabla.h. Bully: +2.4 and +3.0 % of the EE's work with the first one.
			{"EEFuncionesMano", &v.ee_hand_functions, &v.ee_hand_functions_origin, 2},
			// 509 in the app: the 492-496, for the same reasons. What the EE gets done in a microsecond, each side 20 s in the same session (PS4 Pro,
			// 2026-12-23), the 493-496 and the hand functions together: Bully +9.4 and +14.8 %, Shadow +5.7, God of War II +5.0, Dragon Ball +3.6,
			// Need for Speed +3.5, Mortal Kombat +2.3, GTA the same (-1.1 +- 0.7). On the PC: 0 differences in 4,500 random programs, and the whole
			// game with them and without them gives the same registers and memory at every frame (Bully, 86,400 frames).
			{"EEPilaRetornos", &v.ee_return_stack, &v.ee_return_stack_origin, 1}, // 493
			{"EEDireccionRepetida", &v.ee_same_addr, &v.ee_same_addr_origin, 1}, // 494
			{"EECuadruplesDirectos", &v.ee_direct_quads, &v.ee_direct_quads_origin, 1}, // 495
			{"GIFPiezas", &v.gif_pieces, &v.gif_pieces_origin, 1}, // 492
			{"EEPlzcwRapido", &v.ee_lzcnt, &v.ee_lzcnt_origin, 1}, // 173
			{"VU1Ahorro", &v.vu1_ahorro, &v.vu1_ahorro_origin, 1}, // 152
			{"VU1TresOperandos", &v.vu1_three_op, &v.vu1_three_op_origin, 1}, // 158
			{"VU1MemoriaEnRegistro", &v.vu1_mem_reg, &v.vu1_mem_reg_origin, 1}, // 158
			{"VU1BanderasJustas", &v.vu1_mac_just, &v.vu1_mac_just_origin, 1}, // 159
			{"GSVerticesUnaVez", &v.gs_vt_once, &v.gs_vt_once_origin, 1}, // 171-173 (it checks itself first)
			// 300 in the app: the dead status flag (153) and with it "Estado en una sola copia" (283-285). Bully (298, 2026-12-15): the
			// same heavy place 10,6 -> 15,5 FPS, each VU1 cycle 44 % cheaper. A program that reads the status flag after a jump keeps it
			// (160) and a reader that slips by turns it off for the session (161). Shadow and God of War II keep their 3.
			{"VU1BanderasMuertas", &v.vu1_dead_flags, &v.vu1_dead_flags_origin, 1},
			// 302 in the app: the IOP's stores straight to its RAM, without the call nor flushing the registers (296/297/301). Bully,
			// the 301 with the EE at 100 %: +0,32 +- 0,11 FPS by windows A/B, 0 hangs in 14 min (the 297: 0 in its session too).
			{"IOPEscriturasEnLinea", &v.iop_inline, &v.iop_inline_origin, 1},
			// 305 in the app: the 303's long event waits. Bully, the EE at 100 %: +0,15 +- 0,11 FPS by windows A/B, side B ahead in 21
			// of 30 pairs, 0 hangs; every deadline sooner than the wait still comes at its time (only the "nothing due" look moves).
			{"EventosALaLarga", &v.ev_long, &v.ev_long_origin, 1},
			// 308 in the app: the 306's GIF steps in the same pass. Bully: the EE's event tests ~170,000 -> ~110,000 a second on side B,
			// the cycle skip about one step lower, +0,38 +- 0,31 FPS by windows A/B (not decided by the FPS alone), 0 hangs, the GIF never
			// ahead of another channel (it only joins when nothing else comes first).
			{"GIFMenosTurnos", &v.gif_join, &v.gif_join_origin, 1},
			// 346 in the app: the 309 and the 310 together. Bully's heavy place (337, 50 s a step, 2026-12-22): 15.5 -> 17.6 +- 0.3 FPS, the
			// EE's event tests ~100,000 -> ~73,000 a second. Shadow: the same FPS, 0 differences to be seen.
			{"LineasConReloj", &v.hlines, &v.hlines_origin, 1},
			{"UnionesSinIOP", &v.join_iopwait, &v.join_iopwait_origin, 1},
		};
		for (const ForAll& f : for_all)
		{
			int read = 0;
			if (v.has_lab && lab.GetIntValue("Forja", f.key, &read))
			{
				*f.value = read;
				*f.origin = Origin::Lab;
				continue;
			}
			if (*f.origin != Origin::Global)
			{
				// 441 in the app: "Modo seguro" and the guardian's list win over the ones a factory profile lists too (a factory 0 stays off).
				if (*f.origin == Origin::Factory && *f.value > 0 && (v.safe_mode >= 1 || GuardListHas(v.guard_off, f.key)))
				{
					*f.value = -1;
					*f.origin = Origin::Safe;
				}
				continue; // the game's own profile or the player's
			}
			if (v.safe_mode >= 1 || GuardListHas(v.guard_off, f.key))
			{
				*f.origin = Origin::Safe; // the value stays -1
				continue;
			}
			*f.value = f.on;
			v.hidden_on += std::string(v.hidden_on.empty() ? "" : ",") + f.key;
		}
		const auto for_every_game = [&v](int& value, Origin origin, int on) {
			if (value < 0 && origin == Origin::Global && v.safe_mode < 1)
				value = on;
			else if (value > 0 && origin == Origin::Factory && v.safe_mode >= 1) // any value: Shadow's GsDosHilos is 2, not the 5 of every game
				value = -1; // 512 in the app: 16 profiles (Shadow, Bully, Dragon Ball) repeat some of them, and there Modo seguro left them on
		};
		// 405 in the app (Joseph, 2026-12-22: what helped Bully and Shadow should help the games like them too): the IOP on its own thread
		// (336, 360) and the VIF1's chains without the EE (344, 366) for every game whose profile says nothing. Both check themselves in each
		// game first and go back to the EE's own way when something doesn't match. GTA San Andreas (403): 20.4 -> 23.1 FPS with no cycle skip.
		for_every_game(v.iop_par, v.iop_par_origin, 6); // 542 in the app: only once the EE needs it (it was 2, always)
		for_every_game(v.iop_tope, v.iop_tope_origin, 131072);
		for_every_game(v.vif_sinee, v.vif_sinee_origin, 2);
		for_every_game(v.vif_sinee_espera, v.vif_sinee_espera_origin, 4000);
		// 412 in the app: the waits of several blocks without their rounds (407; GTA San Andreas and Bully), the scratchpad's copies without an
		// event of their own (410) and the VIF1's lists that wait for PATH3 whole (408, 411), for every game.
		for_every_game(v.ee_esperas, v.ee_esperas_origin, 1);
		for_every_game(v.spr_libre, v.spr_libre_origin, 1);
		for_every_game(v.vif_sinee_gif, v.vif_sinee_gif_origin, 1);
		// 336 in the app, "IOP en paralelo": Modo seguro or the guardian's list turn it off, and while it is on the guardian can suspect it.
		// The lab's file wins, as above.
		v.iop_par = std::clamp(v.iop_par, -1, 6);
		if (v.iop_par > 0 && v.iop_par_origin != Origin::Lab)
		{
			if (v.safe_mode >= 1 || GuardListHas(v.guard_off, "IopParalelo"))
			{
				v.iop_par = 0;
				v.iop_par_origin = Origin::Safe;
			}
			else
				v.hidden_on += std::string(v.hidden_on.empty() ? "" : ",") + "IopParalelo";
		}
		// Forja 1.06: [Forja] SaltarCuadrosConGuardian, a factory profile's frame skip for the versions with the guard (73 on),
		// which wins over its SaltarCuadros (never over the player's). The versions before 1.06 fetch the factory profiles from
		// main and read only SaltarCuadros: there it keeps what suits their skip without the guard (Dragon Ball: off).
		int guarded = -1;
		if (v.gs_skip_origin != Origin::Player && v.has_factory && factory.GetIntValue("Forja", "SaltarCuadrosConGuardian", &guarded) &&
			guarded >= 0)
		{
			v.gs_skip = guarded;
			v.gs_skip_origin = Origin::Factory;
		}
		if (v.has_lab && lab.GetStringValue("Forja", "Nucleos", &v.cores)) // 352 in the app: a cores plan per lab step
			v.cores_origin = Origin::Lab;
		else if (v.has_player && player.GetStringValue("Forja", "Nucleos", &v.cores))
			v.cores_origin = Origin::Player;
		else if (v.has_factory && factory.GetStringValue("Forja", "Nucleos", &v.cores))
			v.cores_origin = Origin::Factory;
		if (v.has_lab && lab.GetStringValue("Forja", "Botones", &v.buttons)) // 579 in the app
			v.buttons_origin = Origin::Lab;
		else if ((v.has_player || own_there) && player.GetStringValue("Forja", "Botones", &v.buttons)) // 589: in a match too
			v.buttons_origin = Origin::Player;
		if (v.has_lab && lab.GetStringValue("Forja", "Huellas", &v.rules_on)) // 512 in the app
			v.rules_on_origin = Origin::Lab;
		else if (v.has_player && player.GetStringValue("Forja", "Huellas", &v.rules_on))
			v.rules_on_origin = Origin::Player;
		else if (v.has_factory && factory.GetStringValue("Forja", "Huellas", &v.rules_on))
			v.rules_on_origin = Origin::Factory;
		if (v.has_player && player.GetStringValue("Forja", "VU1Quitar", &v.vu1_skip))
			v.vu1_skip_origin = Origin::Player;
		else if (v.has_factory && factory.GetStringValue("Forja", "VU1Quitar", &v.vu1_skip))
			v.vu1_skip_origin = Origin::Factory;
		if (v.has_player && player.GetStringValue("Forja", "GSQuitar", &v.gs_filter))
			v.gs_filter_origin = Origin::Player;
		else if (v.has_factory && factory.GetStringValue("Forja", "GSQuitar", &v.gs_filter))
			v.gs_filter_origin = Origin::Factory;
		int skip_whole = 0, skip_quarters = 0;
		if (v.has_factory)
		{
			factory.GetIntValue("EmuCore/Speedhacks", "EECycleSkip", &skip_whole);
			factory.GetIntValue("EmuCore/Speedhacks", "EECycleSkipQuarters", &skip_quarters);
		}
		v.cycle_skip_factory = std::clamp(skip_whole, 0, 3) * 4 + std::clamp(skip_quarters, 0, 3);

		// Compilation 49: VideoMode 2 = auto (main.cpp, UpdateVideoMode), and movie rates down to -6 (27 %).
		if (v.video_mode >= 0)
			v.video_mode = std::min(v.video_mode, 2);
		if (v.video_ee_rate <= 0)
			v.video_ee_rate = std::clamp(v.video_ee_rate, -6, 0);
		if (v.frame_gen >= 0)
			v.frame_gen = std::min(v.frame_gen, 3);
		if (v.cpu_auto <= 0)
			v.cpu_auto = std::clamp(v.cpu_auto, -6, 0);
		else
			v.cpu_auto = 0;
		if (v.gs_skip >= 0)
			v.gs_skip = std::min(v.gs_skip, 5); // compilation 82: 3; 88: 4, two in three left out; 90: 5, on the fly
		v.learned_skip16 = std::clamp(v.learned_skip16, -1, 48); // compilation 139
		v.vif1_fuse = std::clamp(v.vif1_fuse, -1, 1024); // 151 in the app
		v.vu1_dead_flags = std::clamp(v.vu1_dead_flags, -1, 3); // 153 in the app
		v.ev_long = std::clamp(v.ev_long, -1, 2); // 303 in the app
		v.gif_join = std::clamp(v.gif_join, -1, 2); // 306 in the app
		v.hlines = std::clamp(v.hlines, -1, 2); // 346 in the app
		v.join_iopwait = std::clamp(v.join_iopwait, -1, 2); // 346 in the app
		v.skip_ceiling16 = std::clamp(v.skip_ceiling16, -1, 48); // 154 in the app
		v.skip_probe = std::clamp(v.skip_probe, -1, 3); // 272-274 in the app
		v.skip_hitch_free = std::clamp(v.skip_hitch_free, -1, 1); // 277 in the app
		v.flip_thread = std::clamp(v.flip_thread, -1, 2); // 154-155 in the app
		v.vu1_keep_regs = std::clamp(v.vu1_keep_regs, -1, 1); // 157 in the app
		v.vu1_three_op = std::clamp(v.vu1_three_op, -1, 1); // 158 in the app
		v.vu1_mem_reg = std::clamp(v.vu1_mem_reg, -1, 1); // 158 in the app
		v.vu1_mac_just = std::clamp(v.vu1_mac_just, -1, 1); // 159 in the app
		v.vu1_one_count = std::clamp(v.vu1_one_count, -1, 1); // 161 in the app
		v.vu1_mac_jump = std::clamp(v.vu1_mac_jump, -1, 1); // 162 in the app
		v.vu1_mac_end = std::clamp(v.vu1_mac_end, -1, 1); // 163 in the app
		v.vif_tramos = std::clamp(v.vif_tramos, -1, 1); // 167 in the app
		v.vu1_ring_kb = v.vu1_ring_kb < 0 ? -1 : std::clamp(v.vu1_ring_kb, 256, 16384); // 169 in the app
		v.vu1_ring_alt = std::clamp(v.vu1_ring_alt, -1, 1); // 169 in the app
		v.vif_adelanto = std::clamp(v.vif_adelanto, -1, 1); // 170 in the app
		v.gs_vt_once = std::clamp(v.gs_vt_once, -1, 1); // 171 in the app
		v.gs_ab = std::clamp(v.gs_ab, -1, 3); // 183 in the app (188: 3 also joins draws with the second alpha pass)
		v.gs_two = std::clamp(v.gs_two, -1, 5); // 335 in the app
		v.gs_two_core = std::clamp(v.gs_two_core, -1, 5);
		v.mtvu_batch = std::clamp(v.mtvu_batch, -1, 1); // 194 in the app
		v.vif_hilo = std::clamp(v.vif_hilo, -1, 1); // 195 in the app
		v.ev_calm = std::clamp(v.ev_calm, -1, 1); // 205 in the app
		v.vif_breaks = std::clamp(v.vif_breaks, -1, 1); // 208 in the app
		v.spu2_batch = std::clamp(v.spu2_batch, -1, 8); // 211 in the app
		v.vif_inner = std::clamp(v.vif_inner, -1, 1); // 212 in the app
		v.vif_una_pasada = std::clamp(v.vif_una_pasada, -1, 2); // 239 in the app
		v.ee_semaforos = std::clamp(v.ee_semaforos, -1, 3); // 241 in the app (243: up to 3)
		v.ee_hilo_cache = std::clamp(v.ee_hilo_cache, -1, 2); // 244 in the app
		v.iop_tandas = std::clamp(v.iop_tandas, -1, 8192); // 245 in the app (246: up to 8192)
		v.vu1_avisos_tanda = std::clamp(v.vu1_avisos_tanda, -1, 64); // 248 in the app
		v.vif_rapido = std::clamp(v.vif_rapido, -1, 4); // 264 in the app (290: 3 and 4, "Recorrido en tandas")
		v.vif_cadena = std::clamp(v.vif_cadena, -1, 6); // 249 in the app (2: 250; 3: 254, "UNPACK desde la copia"; 4: 256, "Programas desde la copia"; 5: 257, "MPG desde la copia"; 6: 259, "DIRECT desde la copia")
		v.vif_sinee = std::clamp(v.vif_sinee, -1, 3); // 344 in the app
		v.ee_cycle_reg = std::clamp(v.ee_cycle_reg, -1, 1); // 215 in the app
		v.ee_trace = std::clamp(v.ee_trace, -1, 4); // 216 in the app (2: the 217's mode; 3: the 502's, 4: the 504's)
		v.vu1_xgkick_one = std::clamp(v.vu1_xgkick_one, -1, 1); // 218 in the app
		v.vu1_mano = std::clamp(v.vu1_mano, -1, 2); // 235 in the app
		v.vu1_mano_recorte = std::clamp(v.vu1_mano_recorte, -1, 2); // 266 in the app
		v.vu1_recorte_real = std::clamp(v.vu1_recorte_real, -1, 3); // 331 in the app
		v.vu1_mano_bully = std::clamp(v.vu1_mano_bully, -1, 3); // 347 in the app
		v.vu1_mano_shadow = std::clamp(v.vu1_mano_shadow, -1, 3); // 362 in the app
		v.fg_free_flip = std::clamp(v.fg_free_flip, -1, 1); // 221 in the app
		v.fg_one_notice = std::clamp(v.fg_one_notice, -1, 1); // 549 in the app
		v.fg_pass = v.fg_pass >= 1 && v.fg_pass <= 3 ? v.fg_pass : -1; // 229 in the app; 231: 3 "Mezcla"
		v.ee_no_pushpop = std::clamp(v.ee_no_pushpop, -1, 1); // 222 in the app
		v.ee_lzcnt = std::clamp(v.ee_lzcnt, -1, 1); // 173 in the app
		v.vif_nocopy = std::clamp(v.vif_nocopy, -1, 1); // 175 in the app
		// 402 in the app: the savings of the 183, 322, 349, 378, 379, 383 and 393 for every game whose profile says nothing. Measured in
		// Shadow of the Colossus, Bully and Dragon Ball (394, 2026-12-22): the GS's thread 5 to 13 points lower in the last two, the same
		// pictures with them and without. "Modo seguro" leaves them off; each keeps its place in the guardian's list, below.
		for_every_game(v.gs_ab, v.gs_ab_origin, 3);
		for_every_game(v.gs_rep, v.gs_rep_origin, 2);
		for_every_game(v.gs_franjas, v.gs_franjas_origin, 1);
		for_every_game(v.gs_clear_once, v.gs_clear_once_origin, 2);
		if (v.lecturas < 0 && v.lecturas_origin == Origin::Global)
			v.lecturas = 1; // 415 in the app. 512: in Modo seguro too: it isn't for speed, without it Dragon Ball gets coloured noise
		// 462 in the app: two GS threads once the GS's is full (Mortal Kombat Armageddon 38 -> 50 FPS, Need for Speed Most Wanted 25 -> 38),
		// and with them the vertex trace in the front. Compared in ten games: 10 million packets, none different.
		for_every_game(v.gs_two, v.gs_two_origin, 5);
		for_every_game(v.gs_trace_front, v.gs_trace_front_origin, 2);
		for_every_game(v.fg_one_notice, v.fg_one_notice_origin, 1); // 550 in the app
		for_every_game(v.learn_rates, v.learn_rates_origin, 1); // 512 in the app
		for_every_game(v.ee_needed, v.ee_needed_origin, 1); // ditto
		// Not here: SaltoCuidaCuadros (146). God of War II without its profile, key by key (509, 2026-12-23): 34.7 frames with it, 33.8 and 36.4
		// without; SaltoTecho = 20 loses 7-17 % of the speed; the VU1's dead flags (3, with VU1MacAlFinal) give 12 %, but they aren't exact in a
		// game nobody has looked at (160-163: it hung).
		for_every_game(v.res_gives, v.res_gives_origin, 1); // 464 in the app: Shadow of the Colossus at 3x, the GPU at 97-99 %
		for_every_game(v.gs_ab_mix, v.gs_ab_mix_origin, 2);
		// 571 in the app: only a game whose GS thread is full of material and light pieces gets it (Battlefield 2: Modern Combat, 35,000 a second);
		// seven of the eight games that every version is compared in have none, and Black's profile has it always.
		for_every_game(v.gs_ab_passes, v.gs_ab_passes_origin, 5);
		for_every_game(v.gs_rec_more, v.gs_rec_more_origin, 1);
		for_every_game(v.vu1_ligero, v.vu1_ligero_origin, 1);
		// 480 in the app: the VU1 programs written by hand are known by their microcode's hash, so every edition (and any other game with the
		// same ones) gets them; the rest of the games only look at 16 to 64 bytes. Need for Speed Most Wanted: the VU1's thread from 80-100 %
		// to 27-39 %, 31 -> 50 FPS in the career's menu; 135,000 runs compared on the PS4, none different.
		for_every_game(v.vu1_mano_shadow, v.vu1_mano_shadow_origin, 2);
		// 322 in the app (test version): "Modo seguro" Total or the guardian's list turn it off (the lab's file wins over both); on, it
		// is one the guardian can pick.
		v.gs_rep = std::clamp(v.gs_rep, -1, 3);
		{
			int lab_rep = 0;
			if (v.has_lab && lab.GetIntValue("Forja", "GSDibujoRepetido", &lab_rep))
			{
				v.gs_rep = std::clamp(lab_rep, 0, 3);
				v.gs_rep_origin = Origin::Lab;
			}
		}
		v.gs_rep_blocked = v.gs_rep_origin != Origin::Lab && (v.safe_mode >= 2 || GuardListHas(v.guard_off, "GSDibujoRepetido"));
		if (v.gs_rep > 0 && v.gs_rep_blocked)
		{
			v.gs_rep = 0;
			v.gs_rep_origin = Origin::Safe;
		}
		else if (v.gs_rep > 0)
			v.hidden_on += std::string(v.hidden_on.empty() ? "" : ",") + "GSDibujoRepetido";
		// 333 in the app (test version): "Modo seguro" Total or the guardian's list turn it off (the lab's file wins over both); on, it is
		// one the guardian can pick.
		v.gs_pares = std::clamp(v.gs_pares, -1, 3);
		if (v.gs_pares > 0)
		{
			if (v.gs_pares_origin != Origin::Lab && (v.safe_mode >= 2 || GuardListHas(v.guard_off, "GSParesJuntos")))
			{
				v.gs_pares = 0;
				v.gs_pares_origin = Origin::Safe;
			}
			else if (v.gs_pares_origin != Origin::Lab) // the lab's file wins over the list: naming it there would hide the real suspect
				v.hidden_on += std::string(v.hidden_on.empty() ? "" : ",") + "GSParesJuntos";
		}
		v.gs_franjas = std::clamp(v.gs_franjas, -1, 1); // 349 in the app (test version): the same
		if (v.gs_franjas > 0)
		{
			if (v.gs_franjas_origin != Origin::Lab && (v.safe_mode >= 2 || GuardListHas(v.guard_off, "GSFranjas")))
			{
				v.gs_franjas = 0;
				v.gs_franjas_origin = Origin::Safe;
			}
			else if (v.gs_franjas_origin != Origin::Lab)
				v.hidden_on += std::string(v.hidden_on.empty() ? "" : ",") + "GSFranjas";
		}
		// 378 in the app (test version): the same
		const auto forja_guarded = [&v](int& value, Origin& origin, const char* name, int max = 2) {
			value = std::clamp(value, -1, max);
			if (value <= 0 || origin == Origin::Lab)
				return;
			if (v.safe_mode >= 2 || GuardListHas(v.guard_off, name))
			{
				value = 0;
				origin = Origin::Safe;
			}
			else
				v.hidden_on += std::string(v.hidden_on.empty() ? "" : ",") + name;
		};
		forja_guarded(v.gs_ab, v.gs_ab_origin, "GSDibujoAB", 3); // 512 in the app: it was in no list
		forja_guarded(v.gs_clear_once, v.gs_clear_once_origin, "GSBorradoUnaVez");
		forja_guarded(v.gs_trace_front, v.gs_trace_front_origin, "GSTrazaDelante");
		forja_guarded(v.gs_ab_mix, v.gs_ab_mix_origin, "GSABDosFormatos"); // 393 in the app (test version)
		forja_guarded(v.gs_ab_passes, v.gs_ab_passes_origin, "GSABPorPasadas", 5); // 545 in the app; 571: 5
		forja_guarded(v.gs_full_textures, v.gs_full_textures_origin, "GSTexturasPorContenido", 1); // 575 in the app
		forja_guarded(v.gs_rec_more, v.gs_rec_more_origin, "GSGrabadorCompleto"); // 383 in the app (test version)
		forja_guarded(v.vu1_ligero, v.vu1_ligero_origin, "VU1Ligero"); // 379 in the app (test version)
		forja_guarded(v.ee_esperas, v.ee_esperas_origin, "EsperasSinVueltas"); // 407 in the app (test version)
		forja_guarded(v.ev_hilo, v.ev_hilo_origin, "EventosHilo", 49152); // 410 in the app (test version); 412: the 410 and 411 cut it to its switch's 2
		forja_guarded(v.spr_libre, v.spr_libre_origin, "SprSinAviso"); // ditto
		// 402 in the app: the ones only a profile turned on until the 405 (the first, for every game since) too.
		forja_guarded(v.vif_sinee, v.vif_sinee_origin, "VifCadenaSinEE", 3);
		forja_guarded(v.gs_two, v.gs_two_origin, "GsDosHilos", 5);
		forja_guarded(v.res_gives, v.res_gives_origin, "ResolucionCede", 1);
		// 552 in the app: it does nothing without generated frames flipped from the flip thread (main.cpp): not a suspect there.
		if (v.frame_gen != 0 && (v.fg_free_flip == 1 || (v.fg_free_flip < 0 && v.frame_gen == 3)))
			forja_guarded(v.fg_one_notice, v.fg_one_notice_origin, "FGAvisoUnico", 1);
		forja_guarded(v.learn_rates, v.learn_rates_origin, "AprenderRitmo", 1); // 512 in the app
		forja_guarded(v.scripts_gc, v.scripts_gc_origin, "RecogerGuiones", 2); // 527 in the app
		forja_guarded(v.ee_hand_cost, v.ee_hand_cost_origin, "EEManoCosto", 100); // 529 in the app
		// It does nothing where the profile or the player already says the PS2 CPU's rate (main.cpp, EENeededMay): not a suspect there.
		if (v.ee_needed_origin == Origin::Global && (v.player_ee_rate || v.ee_percent_can_origin != Origin::Global ||
				v.ee_percent_50_origin != Origin::Global || v.ee_percent_origin != Origin::Global || v.ee_can_whole_origin != Origin::Global))
			v.ee_needed = 0;
		forja_guarded(v.ee_needed, v.ee_needed_origin, "EESiHaceFalta", 1); // ditto
		// "60 FPS donde quepa" on by itself (main.cpp, ForjaFreeFrameOwn) can be a suspect too.
		if (v.free_frame_origin == Origin::Global && v.safe_mode < 1 && !GuardListHas(v.guard_off, "CuadroLibre"))
			v.hidden_on += std::string(v.hidden_on.empty() ? "" : ",") + "CuadroLibre";
		forja_guarded(v.skip_keeps_frames, v.skip_keeps_frames_origin, "SaltoCuidaCuadros", 1); // ditto
		forja_guarded(v.vu1_mano_shadow, v.vu1_mano_shadow_origin, "VU1ManoShadow", 3);
		forja_guarded(v.vu1_mano_bully, v.vu1_mano_bully_origin, "VU1ManoBully", 3);
		if (v.crowd_every != 0 && v.crowd_every != 99) // compilation 137: 99 is "Al vuelo"
			v.crowd_every = v.crowd_every >= 32 ? 32 : v.crowd_every >= 16 ? 16 : v.crowd_every >= 8 ? 8 : v.crowd_every >= 4 ? 4 :
			                v.crowd_every >= 2 ? 2 : 1; // compilation 88: 16 and 32
		if (v.parejo > 0)
		{
			// 541 in the app: what the clock, another thread or a measurement decides, off; the rest gives the same game (the PC's bench,
			// Bully). A key in the lab's file stays, to try them one by one.
			const auto fija = [](int& value, Origin& origin, int to) {
				if (origin == Origin::Lab)
					return;
				value = to;
				origin = Origin::Safe;
			};
			fija(v.iop_par, v.iop_par_origin, 0);
			fija(v.disc_no_wait, v.disc_no_wait_origin, 0);
			fija(v.code_ahead, v.code_ahead_origin, 0);
			fija(v.vif_cadena, v.vif_cadena_origin, 0);
			fija(v.vif_sinee, v.vif_sinee_origin, 0);
			fija(v.vif_sinee_gif, v.vif_sinee_gif_origin, 0);
			fija(v.vif_hilo, v.vif_hilo_origin, 0);
			fija(v.ev_hilo, v.ev_hilo_origin, 0);
			fija(v.cpu_auto, v.cpu_auto_origin, 0);
			fija(v.cpu_auto_up, v.cpu_auto_up_origin, 0);
			fija(v.frame_push, v.frame_push_origin, 0);
			fija(v.ee_needed, v.ee_needed_origin, 0);
			fija(v.learn_rates, v.learn_rates_origin, 0);
			fija(v.ee_percent, v.ee_percent_origin, 0);
			fija(v.ee_percent_50, v.ee_percent_50_origin, 0);
			fija(v.ee_percent_can, v.ee_percent_can_origin, 0);
			fija(v.ee_can_whole, v.ee_can_whole_origin, 0);
			fija(v.ee_hand_cost, v.ee_hand_cost_origin, 100);
			fija(v.free_frame, v.free_frame_origin, 0);
			fija(v.scripts_gc, v.scripts_gc_origin, 0);
			fija(v.anim_half_addr, v.anim_half_origin, 0);
			fija(v.ee_vu0_lazy, v.ee_vu0_lazy_origin, 0);
			fija(v.skip_probe, v.skip_probe_origin, 0);
			fija(v.gs_skip, v.gs_skip_origin, 0);
			fija(v.crowd_every, v.crowd_every_origin, 0);
			fija(v.lecturas, v.lecturas_origin, 0);
			fija(v.video_mode, v.video_mode_origin, 0);
			fija(v.rec_ab, v.rec_ab_origin, 0);
			fija(v.vif_nocopy, v.vif_nocopy_origin, 0); // 568 in the app: the VU1's thread would read the game's memory later than the VIF1 did
			fija(v.vif_tramos, v.vif_tramos_origin, 0);
			// 568 in the app: a comparison by windows changes sides by the clock: in "Parejo" it stays in the side it compares.
			for (int* const value : {&v.iop_inline, &v.ev_long, &v.gif_join, &v.hlines, &v.join_iopwait, &v.saving_ab, &v.vu1_mano_recorte})
				*value = std::min(*value, 1);
			for (int* const value : {&v.vu1_recorte_real, &v.vu1_mano_bully, &v.vu1_mano_shadow})
				*value = std::min(*value, 2);
			v.learned_skip16 = -1;
		}
		else if (v.timer == 2)
		{
			// 723 in the app, "Modo speedrun": a PS2's CPU at its own speed, its disc too, and every frame the game makes and no other. What only
			// changes how the PS4 does the same work stays. PCSX2's own keys: VMManager.cpp, ForjaParejo::AjustesSpeedrun.
			const auto fija = [](int& value, Origin& origin, int to) {
				if (origin == Origin::Lab)
					return;
				value = to;
				origin = Origin::Safe;
			};
			fija(v.disc_no_wait, v.disc_no_wait_origin, 0);
			fija(v.cpu_auto, v.cpu_auto_origin, 0);
			fija(v.cpu_auto_up, v.cpu_auto_up_origin, 0);
			fija(v.frame_push, v.frame_push_origin, 0);
			fija(v.ee_needed, v.ee_needed_origin, 0);
			fija(v.learn_rates, v.learn_rates_origin, 0);
			fija(v.ee_percent, v.ee_percent_origin, 0);
			fija(v.ee_percent_50, v.ee_percent_50_origin, 0);
			fija(v.ee_percent_can, v.ee_percent_can_origin, 0);
			fija(v.ee_can_whole, v.ee_can_whole_origin, 0);
			fija(v.ee_hand_cost, v.ee_hand_cost_origin, 100);
			fija(v.free_frame, v.free_frame_origin, 0);
			fija(v.scripts_gc, v.scripts_gc_origin, 0);
			fija(v.anim_half_addr, v.anim_half_origin, 0);
			fija(v.gs_skip, v.gs_skip_origin, 0);
			fija(v.crowd_every, v.crowd_every_origin, 1); // all of it; 0 is main.cpp's own, one in two
			fija(v.video_mode, v.video_mode_origin, 0);
			fija(v.frame_gen, v.frame_gen_origin, 0);
			for (const auto& [left_out, origin] : {std::pair{&v.rules_on, &v.rules_on_origin}, std::pair{&v.vu1_skip, &v.vu1_skip_origin},
					 std::pair{&v.gs_filter, &v.gs_filter_origin}})
			{
				if (*origin == Origin::Lab)
					continue;
				left_out->clear();
				*origin = Origin::Safe;
			}
			v.learned_skip16 = -1;
			// The guardian picks who to blame for a game that fell from the ones that were on: not these.
			std::string on;
			for (size_t at = 0; at < v.hidden_on.size();)
			{
				const size_t end = std::min(v.hidden_on.find(',', at), v.hidden_on.size());
				const std::string key = v.hidden_on.substr(at, end - at);
				if (!GuardListHas("DiscoSinEsperas,CpuAutoSube,EmpujonCuadros,EESiHaceFalta,AprenderRitmo,EEManoCosto,CuadroLibre,RecogerGuiones,FGAvisoUnico,FGConMargen", key))
					on += (on.empty() ? "" : ",") + key;
				at = end + 1;
			}
			v.hidden_on = std::move(on);
		}
		return v;
	}

	// Edits the player's profile of a game and saves it (PCSX2 creates no file until something is set).
	template <typename Edit>
	inline bool EditPlayer(std::string_view serial, u32 crc, Edit&& edit)
	{
		const std::string path = PlayerPath(serial, crc);
		if (path.empty() || LabWithoutPlayer())
			return false;
		INISettingsInterface ini(path);
		ini.Load();
		edit(ini);
		return ini.Save();
	}

	// "Restablecer este juego": the player's profile becomes <file>.bak (the last one only), so a mistake can be undone by hand.
	inline bool ResetPlayer(std::string_view serial, u32 crc)
	{
		const std::string path = PlayerPath(serial, crc);
		if (path.empty() || LabWithoutPlayer() || !FileSystem::FileExists(path.c_str())) // 512 in the app: SinJugador doesn't touch the file
			return false;
		return std::rename(path.c_str(), (path + ".bak").c_str()) == 0;
	}
} // namespace ForjaGameProfile
