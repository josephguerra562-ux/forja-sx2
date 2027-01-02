// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#include "Common.h"
#include "OrbisPaths.h" // vk-285-33 (the port's include-orbis)
#include "OrbisEEDiag.h" // vk-285-126: the wider wait-loop rule's switch and counters
#include "CDVD/CDVD.h"
#include "DebugTools/Breakpoints.h"
#include "Elfheader.h"
#include "GS.h"
#include "Host.h"
#include "Memory.h"
#include "MTVU.h" // 600 in the app: vu1Thread.IsDone
#include "Patch.h"
#include "R3000A.h"
#include "R5900OpcodeTables.h"
#include "VMManager.h"
#include "vtlb.h"
#include "x86/BaseblockEx.h"
#include "x86/iR5900.h"
#include "x86/iR5900Analysis.h"

#include <algorithm> // 217 in the app: std::clamp
#include <atomic>
#include <chrono> // Forja SX2 (compilation 128): "CPU sin tirones"
#include <cstring>
#include <vector>
#include "common/AlignedMalloc.h"
#include "common/FastJmp.h"
#include "common/HeapArray.h"
#include "common/Perf.h"
#if defined(PCSX2_PS4_VM_BOOT)
#include "ps4/core/SMCCheckPS4.h"
#endif
#if defined(PCSX2_PS4_VM_EE_BLOCK_PROFILE)
#include "ps4/core/EEHotspotsPS4.h"
#endif

// Only for MOVQ workaround.
#include "common/emitter/internal.h"

// Orbis on-screen boot console (live pc/block feed). Header is ours (port).
#include "debug_overlay.h"
#include <pthread.h>

// Orbis: stdout is now 1MB-buffered (see main-boot). Hot-path fflush calls
// would defeat it, so neuter them in this TU. Crash safety comes from the
// crash handler, which flushes first thing (separate TU, unaffected).
#undef fflush
#define fflush(f) ((void)0)

//#define DUMP_BLOCKS 1
//#define TRACE_BLOCKS 1

#ifdef DUMP_BLOCKS
#include "Zydis/Zydis.h"
#include "Zycore/Format.h"
#include "Zycore/Status.h"
#endif
#include "ForjaIopThread.h" // 336 in the app, "IOP en paralelo"
#include "x86/ix86-32/ForjaEsperas.h" // 407 in the app, "Esperas sin vueltas" for every game
#include "x86/ix86-32/ForjaEsperasExactas.h" // 600 in the app, "Esperas exactas"
#include "ForjaFunciones.h" // 437 in the app, "Funciones a mano"
#include "ForjaManoTabla.h" // 507 in the app: the other ones

#ifdef TRACE_BLOCKS
#include <mutex>
#include <zlib.h>
#endif

using namespace x86Emitter;
using namespace R5900;

static bool eeRecNeedsReset = false;
// vk-285-27: the EE recompiler's churn, printed once a second after the [load] line
// (GSRenderer.cpp, OrbisPrintLoad): blocks compiled, manual blocks their integrity check discarded,
// pages the counted-block logic reset, and whole-cache resets. /data/PCSX2/rec_nocount compiles
// every manual block uncounted (memory_protect_recompiled_code); switching it resets the cache.
std::atomic<u32> g_orbis_rec_compiles{0}, g_orbis_rec_discards{0}, g_orbis_rec_page_resets{0},
	g_orbis_rec_full_resets{0};
std::atomic<int> g_orbis_rec_nocount{0};
// (AI-assisted) PS4 FMV diagnostic: the console port cannot use the desktop
// page-protection path, so every RAM block normally validates its guest bytes
// on entry. The launcher may omit that prologue to measure its full cost.
// Self-modifying guest code needs proper console testing before this is safe.
bool g_ps4_skip_smc_checks = false;
static int s_orbis_rec_nocount = 0;
// vk-285-28: how much of the EE code cache is in use (GSRenderer.cpp, [rec] line).
size_t OrbisRecEEUsed(size_t* size);
static bool eeCpuExecuting = false;
static bool eeRecExitRequested = false;
static bool g_resetEeScalingStats = false;

#define PC_GETBLOCK(x) PC_GETBLOCK_(x, recLUT)

u32 maxrecmem = 0;
alignas(16) static uptr recLUT[_64kb];
alignas(16) static u32 hwLUT[_64kb];

static __fi u32 HWADDR(u32 mem) { return hwLUT[mem >> 16] + mem; }

u32 s_nBlockCycles = 0; // cycles of current block recompiling
bool s_nBlockInterlocked = false; // Block is VU0 interlocked
u32 pc; // recompiler pc
int g_branch; // set for branch

alignas(16) GPR_reg64 g_cpuConstRegs[32] = {};
u32 g_cpuHasConstReg = 0, g_cpuFlushedConstReg = 0;
bool g_cpuFlushedPC, g_cpuFlushedCode, g_recompilingDelaySlot, g_maySignalException;

eeProfiler EE::Profiler;

////////////////////////////////////////////////////////////////
// Static Private Variables - R5900 Dynarec

#define X86

static DynamicHeapArray<u8, 4096> recRAMCopy;
static DynamicHeapArray<BASEBLOCK, 4096> recLutReserve_RAM;
static DynamicHeapArray<BASEBLOCK, 4096> recLutUnmapped;
static size_t recLutEntries;
static bool extraRam;

static BASEBLOCK* recRAM = nullptr; // and the ptr to the blocks here
static BASEBLOCK* recROM = nullptr; // and here
static BASEBLOCK* recROM1 = nullptr; // also here
static BASEBLOCK* recROM2 = nullptr; // also here

static BaseBlocks recBlocks;
static u8* recPtr = nullptr;
static u8* recPtrEnd = nullptr;
size_t OrbisRecEEUsed(size_t* size)
{
	*size = HostMemoryMap::EErecSize;
	return recPtr ? static_cast<size_t>(recPtr - SysMemory::GetEERec()) : 0;
}
EEINST* s_pInstCache = nullptr;
static u32 s_nInstCacheSize = 0;

static BASEBLOCK* s_pCurBlock = nullptr;
static BASEBLOCKEX* s_pCurBlockEx = nullptr;
u32 s_nEndBlock = 0; // what pc the current block ends
u32 s_branchTo;
static bool s_nBlockFF;
static bool s_orbis_ff_ext; // vk-285-126: s_nBlockFF only by the wider rule (counted when it runs)
static bool s_ps4_multiblock_wait;
static u32 s_ps4_multiblock_wait_config;
// 407 in the app, "Esperas sin vueltas": a wait loop of several blocks, found when it is translated (ForjaEsperas.h; it took the place of the
// 147's list in the games' profiles). [Forja] EsperasSinVueltas; ps4/vm/main.cpp
// sets g_forja_ee_esperas, taken at each reset like the 216's; vm-ee-esperas-no turns it off.
std::atomic<bool> g_forja_ee_esperas{false};
static bool s_forja_esperas_active = false; // the mode of the blocks in the buffer
static bool s_forja_espera; // this block jumps back to the start of a wait
static ForjaEsperas::Bucle s_forja_espera_bucle;
static ForjaEsperas::Lugar s_forja_espera_lugares[256]; // 535 in the app: one for each jump back in the buffer; the EE's thread only
static u32 s_forja_espera_usados = 0;
static ForjaEsperas::Lugar* s_forja_espera_lugar; // of this block
u64 g_forja_ee_saltados = 0; // 491 in the app: the PS2 cycles gone over in the waits below, not run (HostVM.cpp, "EE work (491)")
u64 g_forja_espera_vueltas = 0, g_forja_espera_saltos = 0; // looks at a round (535: not every round), and how many went on to the next event
std::atomic<u32> g_forja_espera_bloques{0};
u64 g_forja_espera_recordadas = 0, g_forja_espera_distintas = 0; // 720 in the app, below (ForjaEsperaSigue)
static u32 s_forja_espera_tanda = 1; // 720: up when a block goes: what was remembered of a round may be another code's
// 600 in the app, "Esperas exactas": the waits the rules above don't know, gone over in whole rounds, with everything the game would see as if
// they had been run (ForjaEsperasExactas.h). Taken at each reset; ps4/vm/main.cpp, vm-esperas-exactas-no: off.
extern std::atomic<u64> g_orbis_ee_evtests; // R5900.cpp: up with each event test
std::atomic<bool> g_forja_exactas{true};
static bool s_forja_exactas_active = false; // the mode of the blocks in the buffer
static ForjaEsperasExactas::Lugar s_forja_exacta_lugares[512]; // one for each jump back in the buffer; the EE's thread only
static u32 s_forja_exacta_usados = 0;
static ForjaEsperasExactas::Lugar* s_forja_exacta_lugar; // of this block's last jump; null: it isn't one's
u32 g_forja_salto_pc = 0; // the branch being translated (iR5900Branch.cpp)
static u64 s_forja_exactas_codigo = 1; // up with every block made and every change of what they add to the clock: what a round costs is measured again
u64 g_forja_exactas_miradas = 0, g_forja_exactas_saltos = 0, g_forja_exactas_vueltas = 0; // looks, times it went on and rounds not run
// 707 in the app: with the VU1's thread at work too, where a round changes nothing, and only up to where a PS2 on time would be by now
// (VMManager.cpp, ForjaAtraso). The heavy place of Battlefield 2 spent a tenth of the EE's thread going round its wait for the vsync.
std::atomic<bool> g_forja_exactas_vu1{false};
extern s64 ForjaAtraso(u64 ciclo);
extern u64 g_forja_vu1_aviso; // MTVU.cpp: the cycle of the last notice (SIGNAL, FINISH, LABEL, T bit) the VU1's thread gave the game
u64 g_forja_exactas_vu1_no = 0, g_forja_exactas_vu1_saltos = 0, g_forja_exactas_vu1_ciclos = 0; // looks the VU1 stopped, skips with it at work and their cycles
u64 g_forja_exactas_ciclos = 0; // the PS2 cycles of those rounds; not in g_forja_ee_saltados, which the CPU automático decides with: that stays as it was

u64 g_ps4_multiblock_wait_blocks = 0;
u64 g_ps4_multiblock_wait_runs = 0;
u64 g_ps4_multiblock_wait_iterations = 0;
bool g_ps4_bytecopy_fusion = true;
static bool s_ps4_bytecopy_loop;
static u32 s_ps4_bytecopy_config;
static const u8* s_ps4_bytecopy_native;
u64 g_ps4_bytecopy_blocks = 0;
u64 g_ps4_bytecopy_runs = 0;
u64 g_ps4_bytecopy_bytes = 0;
u64 g_ps4_bytecopy_short = 0;
u64 g_ps4_bytecopy_deadline = 0;
u64 g_ps4_bytecopy_mapping = 0;
u64 g_ps4_bytecopy_state = 0;
u64 g_ps4_bytecopy_scratch = 0;
u32 g_ps4_bytecopy_last_source = 0;
u32 g_ps4_bytecopy_last_destination = 0;

// save states for branches
GPR_reg64 s_saveConstRegs[32];
static u32 s_saveHasConstReg = 0, s_saveFlushedConstReg = 0;
static EEINST* s_psaveInstInfo = nullptr;

static u32 s_savenBlockCycles = 0;

static void iBranchTest(u32 newpc = 0xffffffff);
static void ForjaCycleAdd(const xRegister64& reg); // 423 in the app: used before its place
static void ClearRecLUT(BASEBLOCK* base, int count);
static u32 scaleblockcycles();
static void recExitExecution();

// Forja SX2 (compilation 128): "CPU sin tirones". The PS2 CPU speed (EECycleRate) goes into every block as the immediate of its cycle
// add (scaleblockcycles), so a change used to throw away all the translated code: in Bully (2026-11-08) the movies' video mode and the
// CPU automático reset the EE recompiler (and the IOP's and the VUs') and the next frames recompiled 2,000-6,000 blocks, 100-230 ms
// hitches. With the game's row on, the recompiler writes those adds with a 32-bit immediate and keeps where each one is and its
// unscaled cycles; a change of the rate alone rewrites them in place (VMManager::CheckForCPUConfigChanges -> ForjaEERecRepatchCycleRate),
// outside the recompiled code (recExecute), and nothing is reset. The mode is taken at each reset.
struct ForjaCycleSite
{
	u8* imm; // the add's immediate in the code buffer: 32 bits, or 8 (423 in the app: FORJA_CYCLE_BYTE in raw)
	u32 raw; // the block's cycles at the add, before scaling (3-bit fixed point)
};
static std::vector<ForjaCycleSite> s_forja_cycle_sites;
static bool s_forja_cycle_patchable = false; // the mode of the blocks in the buffer
static bool s_forja_cycle_overflow = false; // too many adds kept: a change resets as before
static bool s_forja_repatch_pending = false;
static int s_forja_repatch_from = 0;
static constexpr size_t FORJA_CYCLE_SITES_MAX = 200000;
static constexpr u32 FORJA_CYCLE_BYTE = 0x80000000u; // 423 in the app: that add has an 8-bit immediate
static constexpr u32 FORJA_CYCLE_PART = 0x40000000u, FORJA_CYCLE_MINUS = 0x20000000u; // 502 in the app: ForjaRegionScaled's
// Cycles: at EECycleRate -6, the slowest there is, 127. 445 in the app: it was 40 and -5 (the lowest step of "CPU automático") or -6 reset
// the whole recompiler, a hitch just when the game was at its slowest.
static constexpr u32 FORJA_CYCLE_BYTE_MAX = 33;
static_assert((((5 - 2 * (Pcsx2Config::SpeedhackOptions::MIN_EE_CYCLE_RATE + 1)) * (FORJA_CYCLE_BYTE_MAX * 8 + 7)) >> 5) <= 127);
std::atomic<bool> g_forja_cpu_seamless{false}; // ps4/vm/main.cpp: the game's row
bool g_forja_cpu_seamless_active = false; // what the blocks in the buffer were made with
static void ForjaRepatchNow();
static s32 ForjaRegionScaled(u32 raw, s8 cyclerate); // 502 in the app
// 389 in the app (test version): [Forja] EEPorciento, the PS2 CPU's speed in per cent when EECycleRate is 1 (its 130 %): 101-129. 0: 130.
// Shadow of the Colossus at its own 50 Hz has 20 % more cycles a frame than at 60: a bit over 100 % may be all it needs.
std::atomic<u32> g_forja_ee_percent{0};
static u32 s_forja_ee_percent = 0; // what the blocks in the buffer were made with: taken at each reset

// 215 in the app, "Reloj en registro" ([Forja] EERelojEnRegistro; ps4/vm/main.cpp sets g_forja_ee_cycle_reg; vm-ee-reloj-memoria turns
// it off; the mode is taken at each reset, like the 128's). The 214's dump of Shadow of the Colossus' hot list routine: 47 % of its x86
// was the block exits' bookkeeping, and the cycle counter went through memory from each block to the next (load, add, store: each
// load waiting on the store just before it). With this on, the counter lives in r11 while recompiled code runs: each exit adds to
// r11, still stores it to cpuRegs.cycle (so C code always sees what it did before: the block's start value), and compares r11 with
// nextEventCycle; nothing loads it back. r11 is taken from cpuRegs.cycle wherever recompiled code is entered from C (DispatcherReg,
// which DispatcherEvent falls into, and JITCompile), at the end of a block that called C or wrote the counter itself (the emitter
// counts the calls it writes; ForjaCycleAddClear marks the writes), after a backpatched memory access's handler (recVTLB.cpp), and
// where a wait loop rewrote it and links on. The register allocator leaves r11 alone (iCore.cpp).
std::atomic<bool> g_forja_ee_cycle_reg{false};
bool g_forja_cycle_reg_active = false;
static u32 s_forja_block_calls0 = 0; // xCallsEmitted when this block's code began
static bool s_forja_block_cycle_written = false; // this block wrote cpuRegs.cycle in the middle (ForjaCycleAddClear)
// At a block's exit with the mode on: r11 from memory if anything in the block may have changed cpuRegs.cycle.
static void ForjaCycleRegSync()
{
	if (xCallsEmitted != s_forja_block_calls0 || s_forja_block_cycle_written)
		xMOV(x86Emitter::r11, ptr64[&cpuRegs.cycle]);
}

// 423 in the app, "Salidas cortas" ([Forja] EESalidasCortas; ps4/vm/main.cpp sets g_forja_ee_short_exits; taken at each reset, only with
// the 215's register). Bully's and San Andreas' translated code (the 421's dumps): the exits' bookkeeping was a third of its bytes and a
// fifth of what runs: the PC to memory, the add, the counter to memory, the compare with nextEventCycle in memory, the jump to the next
// block and one to the event test, 42 bytes. With this on, r11 holds how far the counter is past nextEventCycle (below zero while no
// event is due), so an exit is the add and the jump, and nothing goes to memory:
//     add r11, cycles / js next block / mov eax, pc / jmp DispatcherTest
// The last two only run when an event is due or the next block isn't made yet (its jump then goes on at the instruction after it:
// BaseBlocks::go_on). C code still sees what it did: the emitter tells about each call it writes (xCallWrap), and around every one of them
// the counter goes to cpuRegs.cycle and comes back, with cpuRegs.pc at the block's start as the exits left it. The few places of
// recompiled code that work with the counter use ForjaCycleLoad, ForjaCycleStore, ForjaCycleAddClearMem and ForjaEventNow.
std::atomic<bool> g_forja_ee_short_exits{false};
bool g_forja_short_exits_active = false; // what the blocks in the buffer were made with
static u32 s_forja_wrap_pc = 0; // cpuRegs.pc for the C code called from the code being written

// What each exit leaves to memory in the other mode, for C code called from here. r11 is left for the call to clobber.
static void ForjaClockOut()
{
	xADD(x86Emitter::r11, ptr64[&cpuRegs.nextEventCycle]);
	xMOV(ptr64[&cpuRegs.cycle], x86Emitter::r11);
}

static void ForjaClockIn()
{
	xMOV(x86Emitter::r11, ptr64[&cpuRegs.cycle]);
	xSUB(x86Emitter::r11, ptr64[&cpuRegs.nextEventCycle]);
}

// 493 in the app, "Pila de retornos" ([Forja] EEPilaRetornos; taken at each reset, only with "Salidas cortas"). A function's return (jr ra)
// went through the table of blocks with an indirect jump: two loads, the second one on a line of the table that is only for that place,
// and a jump that the CPU guesses badly when the function has many callers (Bully, a dump of the 487: 9 million a second, and the block
// after one takes 5 ns more than the others). With this on the caller's jump is a real CALL with the return's address of the PS2 pushed before
// it, and the return compares its ra with that one and is a real RET, that the CPU guesses from its own stack:
//     push ra / call function / pop rcx / jmp block at ra          cmp edx, [rsp + 8] / jne / ret
// It's right whatever the game does: what is after each CALL is always the way to the block at the ra pushed with it (its jump is one more
// of the links, kept up to date), and a return with another ra looks for it a few places up, or goes through the table as before. What is
// left behind on the stack goes when a block is made (JITCompile, that may also empty the buffer) or, if it's a lot, at an event test.
std::atomic<bool> g_forja_ee_return_stack{false};
static bool s_forja_return_stack = false; // what the blocks in the buffer were made with
u32 g_forja_call_ra = 0; // iR5900Jump.cpp: the jump being written is a call that returns here
bool g_forja_is_return = false; // ditto: it's a jr ra
u64 g_forja_ret_found = 0, g_forja_ret_missed = 0; // returns whose place was further up, and those through the table
static u64 s_forja_stack_base = 0, s_forja_stack_limit = 0; // of the recompiled code, at EnterRecompiledCode
static constexpr u32 FORJA_STACK_MOST = 64 * 1024;

// 437 in the app, "Funciones a mano" ([Forja] EEFuncionesMano; taken at each reset, only with "Salidas cortas"): ForjaFunciones.h.
std::atomic<int> g_forja_hand_functions{0};
std::atomic<u32> g_forja_hand_calls{0}, g_forja_hand_left{0}; // the names' keys made here, and those left to the game's code
static bool s_forja_hand_functions = false;
static ForjaFunciones::Clave s_forja_keys[4]; // each one found since the reset: its block's call carries which
static u32 s_forja_keys_pc[std::size(s_forja_keys)]; // 522 in the app: a block made again takes the same place
static u32 s_forja_keys_n = 0;
// 507 in the app (EEFuncionesMano=2): the ones of ForjaManoTabla.h found since the reset. [Forja] EEManoCuales: which families, a bit each.
std::atomic<u32> g_forja_hand_which{~0u};
u32 g_forja_mano_calls[ForjaMano::MAX_FUNCIONES] = {}, g_forja_mano_left[ForjaMano::MAX_FUNCIONES] = {}; // of each one: done here, left to the game's code
// 529 in the app: [Forja] EEManoCosto, the share (%) of a hand-written function's PS2 cycles that the game is charged with the PS2's CPU at 300 %; 100
// at 200 % and under, in proportion between the two. 531: that is the least of it (main.cpp, ForjaHandCostVsync). Here they take next to nothing, and at its top speed Bully was still waiting for them: in
// the crowd of its slot 4 a path in the tree of actions alone is 22-29 % of the PS2's time, with the EE's thread at 56 % of each refresh.
std::atomic<u32> g_forja_hand_cost{100};
u64 g_forja_mano_cycles[2] = {}; // as the PS2's CPU at this speed, and charged
static struct { const ForjaMano::Funcion* f; u32 cual; ForjaMano::Datos d; } s_forja_mano[64];
static u32 s_forja_mano_n = 0, s_forja_mano_which = 0;
static void ForjaCallWrap(bool before)
{
	if (!before)
	{
		ForjaClockIn();
		return;
	}
	if (!g_cpuFlushedPC)
		xMOV(ptr32[&cpuRegs.pc], s_forja_wrap_pc);
	ForjaClockOut();
}

// The EE's clock for the code of an instruction (iCOP0.cpp, microVU_Macro.inl): the counter in reg and back.
void ForjaCycleLoad(const xRegister64& reg)
{
	if (!g_forja_short_exits_active)
	{
		xMOV(reg, ptr64[&cpuRegs.cycle]);
		return;
	}
	xMOV(reg, ptr64[&cpuRegs.nextEventCycle]);
	xADD(reg, x86Emitter::r11);
}

void ForjaCycleStore(const xRegister64& reg)
{
	if (!g_forja_short_exits_active)
	{
		xMOV(ptr64[&cpuRegs.cycle], reg);
		return;
	}
	xMOV(x86Emitter::r11, reg);
	xSUB(x86Emitter::r11, ptr64[&cpuRegs.nextEventCycle]);
}

// nextEventCycle = cycle: an event test at the next exit.
void ForjaEventNow()
{
	if (!g_forja_short_exits_active)
	{
		xMOV(rax, ptr64[&cpuRegs.cycle]);
		xMOV(ptr64[&cpuRegs.nextEventCycle], rax);
		return;
	}
	xADD(x86Emitter::r11, ptr64[&cpuRegs.nextEventCycle]);
	xMOV(ptr64[&cpuRegs.nextEventCycle], x86Emitter::r11);
	xXOR(xRegister32(x86Emitter::r11), xRegister32(x86Emitter::r11));
}

// 425 in the app, "Banderas del VU0 a pedido" ([Forja] EEBanderasVU0; iR5900Analysis.cpp says what it does). Taken at each reset; off for
// the game once something reads flags left from before. 428: that first read got the flags of who knows when (the code that should have made
// them had already run), so the game is watched first: with 1 this only comes on after ten minutes of play, of this session and earlier ones,
// with nothing that reads them; what was learned stays in a file by CRC (main.cpp). 2: at once, unless the file says that it reads them.
// What is left: a game whose first read comes later than that gets one old value, once; from then on they are always made for it.
#if defined(PCSX2_PS4_VM_BOOT)
extern void ProbeLog(const char* format, ...);
#endif
std::atomic<int> g_forja_vu0_lazy{0};
bool g_forja_vu0_lazy_active = false;
static std::atomic<bool> s_forja_vu0_needed{false};
static std::mutex s_forja_vu0_lock; // the three below: the EE's thread and the main one's beat
static int s_forja_vu0_known = -1; // what the file says: 0 it reads them, 1 it doesn't, -1 not known yet
static unsigned s_forja_vu0_played = 0, s_forja_vu0_noted = 0; // seconds, and how many of them the file has
static constexpr unsigned FORJA_VU0_WATCH = 600;
static u32 s_forja_vu0_crc = 0; // the game all this is about
extern bool ForjaVu0ReadsEarlierFlags(u32 start, u32 end);
static void recSafeExitExecution();
#if defined(PCSX2_PS4_VM_BOOT)
extern int ForjaVu0Kept(u32 crc, unsigned* seconds); // main.cpp
extern void ForjaVu0Keep(u32 crc, int known, unsigned seconds);
#else
static int ForjaVu0Kept(u32, unsigned*) { return -1; }
static void ForjaVu0Keep(u32, int, unsigned) {}
#endif

static void ForjaVu0SameGame()
{
	const u32 crc = VMManager::GetCurrentCRC();
	std::unique_lock lock(s_forja_vu0_lock);
	if (crc == s_forja_vu0_crc)
		return;
	s_forja_vu0_crc = crc;
	s_forja_vu0_played = 0;
	s_forja_vu0_known = crc != 0 ? ForjaVu0Kept(crc, &s_forja_vu0_played) : -1;
	s_forja_vu0_noted = s_forja_vu0_played;
	s_forja_vu0_needed = s_forja_vu0_known == 0;
}

// At each reset, and once a loaded state's CRC is in place (430 in the app; SaveState.cpp): its game may be another of the disc's programs.
void ForjaVu0TakeMode()
{
	ForjaVu0SameGame();
	g_forja_vu0_lazy_active = !s_forja_vu0_needed && g_forja_vu0_lazy.load(std::memory_order_relaxed) >= (s_forja_vu0_known == 1 ? 1 : 2);
}

// Every few seconds of play (VMHostPoll). What it learns is taken at the recompiler's next reset.
void ForjaVu0Beat(unsigned seconds)
{
	std::unique_lock lock(s_forja_vu0_lock);
	if (g_forja_vu0_lazy.load(std::memory_order_relaxed) == 0 || s_forja_vu0_crc == 0 || s_forja_vu0_crc != VMManager::GetCurrentCRC())
		return;
	s_forja_vu0_played += seconds;
	const int now = s_forja_vu0_needed ? 0 : s_forja_vu0_known < 0 && s_forja_vu0_played >= FORJA_VU0_WATCH ? 1 : s_forja_vu0_known;
	if (now == s_forja_vu0_known && (now >= 0 || s_forja_vu0_played < s_forja_vu0_noted + 120))
		return;
	s_forja_vu0_known = now;
	s_forja_vu0_noted = s_forja_vu0_played;
	ForjaVu0Keep(s_forja_vu0_crc, now, s_forja_vu0_played);
}

// Also noted while it is off: a VU0 program is looked at once, when it is made, which may be before the option is on.
void ForjaVu0FlagsNeeded(const char* why, u32 where)
{
	ForjaVu0SameGame();
	const bool already = s_forja_vu0_needed.exchange(true);
	if (already && !g_forja_vu0_lazy_active)
		return;
	if (std::unique_lock lock(s_forja_vu0_lock); !already && g_forja_vu0_lazy.load(std::memory_order_relaxed) != 0 && s_forja_vu0_crc != 0)
	{
		s_forja_vu0_known = 0;
		ForjaVu0Keep(s_forja_vu0_crc, 0, s_forja_vu0_played);
	}
	if (g_forja_vu0_lazy_active)
	{
		eeRecNeedsReset = true;
		if (eeCpuExecuting) // 428 in the app: now, not at the next block that isn't made yet
			recSafeExitExecution();
	}
#if defined(PCSX2_PS4_VM_BOOT)
	if (g_forja_vu0_lazy.load(std::memory_order_relaxed) != 0)
		ProbeLog("VU0 flags on demand (425 in the app): this game reads flags from before (%s, %08x): made always%s\n", why, where,
			g_forja_vu0_lazy_active ? " from now on" : "");
#endif
}

// 426 in the app, "Sumas sin saltos" ([Forja] EESumas; ForjaSumas.h, iFPU.cpp). The table is read 16 bytes at any 4: only with AVX.
// 427: 2 also the clamps that change nothing left out and the comparisons without jumps (iFPU.cpp; not with the FPU's full mode, iFPUd.cpp).
std::atomic<int> g_forja_fast_add{0};
int g_forja_fast_add_active = 0;
std::atomic<int> g_forja_full_short{0}; // 515 in the app, "Decimales exactos cortos" ([Forja] EEExactoCorto; iFPUd.cpp)
bool g_forja_full_short_active = false;
bool g_forja_fpu_chop = true; // 515 in the app: the EE's decimals round towards zero, as the PS2's

// 425 in the app, "Direcciones directas" ([Forja] EEDirecciones). A load or store of the game was: the base register's low half to edi, the
// offset added, and the access at the fast memory's base plus rdi. Now the offset goes in the access, and where this block shows that the
// base register is a sign extended 32-bit value (s_forja_sx), so does the register itself. What falls outside the 4 GiB (an address from
// 0x80000000 up, or an offset over an end) lands in the room kept on both sides (HostSysPS4.cpp): a fault, as an access to the hardware's
// registers is one, and that place of the game is made again the old way. The kernel's own blocks keep the copy of the register: their
// stack is up there.
std::atomic<bool> g_forja_direct_addr{false};
static bool s_forja_direct_active = false;
static bool s_forja_direct_base = false; // this block may use its registers as they are
static u32 s_forja_sx = 1, s_forja_sx_saved = 1; // a bit for each GPR; after each instruction, ForjaSignExtended
#if defined(PCSX2_PS4)
extern bool g_forja_fastmem_guards;
#endif

// What the instruction leaves in its destination: a 32-bit value sign extended to 64 bits for sure, or not.
static void ForjaSignExtended(u32 code)
{
	const u32 rs = (code >> 21) & 31, rt = (code >> 16) & 31, rd = (code >> 11) & 31;
	const auto is = [](u32 r) { return ((s_forja_sx >> r) & 1) != 0; };
	const auto set = [](u32 r, bool on) { s_forja_sx = ((s_forja_sx & ~(1u << r)) | (static_cast<u32>(on) << r)) | 1; };
	switch (code >> 26)
	{
		case 0x00:
			switch (code & 63)
			{
				case 0x00: case 0x02: case 0x03: case 0x04: case 0x06: case 0x07: // sll srl sra sllv srlv srav
				case 0x20: case 0x21: case 0x22: case 0x23: // add addu sub subu
					set(rd, true);
					break;
				case 0x24: case 0x25: case 0x26: // and or xor
					set(rd, is(rs) && is(rt));
					break;
				case 0x2d: // daddu, with $zero a move
					set(rd, (rs == 0 && is(rt)) || (rt == 0 && is(rs)));
					break;
				case 0x08: case 0x0c: case 0x0f: case 0x11: case 0x13: case 0x29: // jr syscall sync mthi mtlo mtsa
					break;
				default:
					set(rd, false);
					break;
			}
			break;
		case 0x01: // bltzal and the like
		case 0x03: // jal
			set(31, false);
			break;
		case 0x02: case 0x04: case 0x05: case 0x06: case 0x07: case 0x14: case 0x15: case 0x16: case 0x17: // branches
		case 0x1f: case 0x28: case 0x29: case 0x2a: case 0x2b: case 0x2c: case 0x2d: case 0x2e: case 0x3f: // stores
		case 0x2f: case 0x33: case 0x31: case 0x39: case 0x36: case 0x3e: // cache pref lwc1 swc1 lqc2 sqc2
			break;
		case 0x08: case 0x09: case 0x0f: // addi addiu lui
		case 0x20: case 0x21: case 0x23: case 0x24: case 0x25: // lb lh lw lbu lhu
			set(rt, true);
			break;
		case 0x0d: case 0x0e: // ori xori: bits 0-15
			set(rt, is(rs));
			break;
		case 0x0a: case 0x0b: case 0x0c: case 0x18: case 0x19: case 0x1a: case 0x1b: case 0x1e: case 0x22: case 0x26: case 0x27: case 0x37:
			set(rt, false);
			break;
		case 0x1c: // MMI
			set(rd, false);
			break;
		case 0x10: case 0x11: case 0x12:
			set(rt, false);
			break;
		default:
			s_forja_sx = 1;
			break;
	}
}

// to = the register's low half + imm.
void ForjaMoveGPRtoRAdd(const xRegister32& to, int fromgpr, s32 imm)
{
	if (s_forja_direct_active && imm != 0 && fromgpr != 0 && !GPR_IS_CONST1(fromgpr))
	{
		const int reg = _checkX86reg(X86TYPE_GPR, fromgpr, MODE_READ);
		if (reg >= 0 && (reg & 7) != 4) // the emitter can't make [r12 + imm] (it writes no SIB byte)
		{
			xLEA(to, ptr32[xAddressReg(reg) + imm], true); // true: the LEA itself, not a MOV and an ADD
			return;
		}
	}
	_eeMoveGPRtoR(to, fromgpr);
	if (imm != 0)
		xADD(to, imm);
}

// 494 in the app, "Dirección repetida" ([Forja] EEDireccionRepetida; taken at each reset, only with the one above). Each load or store took its
// base to rdi again, and the ones of 128 bits took the address's low four bits off it again too: in Bully 72 million instructions of the
// 1,000 million a second. Now rdi is known to hold the last base used (or it without its low four bits) while nothing wrote to that register
// or to rdi: the translations of the instructions below (ForjaKeepsAddress) don't touch rdi, and a call to C, that may, is counted by the
// emitter (xCallsEmitted). A 128-bit access with an offset multiple of 16: (base + offset) & ~15 is (base & ~15) + offset.
std::atomic<bool> g_forja_same_addr{false};
static bool s_forja_same_active = false;
static int s_forja_addr_rs = 0; // the base in rdi (0: none known)
static bool s_forja_addr_quad = false; // without its low four bits
static bool s_forja_addr_used = false; // the load or store being made left rdi as the two above say
static u32 s_forja_addr_calls = 0; // xCallsEmitted then

bool ForjaAddressLive() { return s_forja_addr_rs != 0; } // recVTLB.cpp: a slow access has to leave rdi as it was

static bool ForjaAddressKnown(int rs)
{
	return s_forja_same_active && rs != 0 && s_forja_addr_rs == rs && s_forja_addr_calls == xCallsEmitted;
}

static void ForjaAddressSet(int rs, bool quad)
{
	s_forja_addr_rs = s_forja_same_active ? rs : 0;
	s_forja_addr_quad = quad;
	s_forja_addr_used = true;
	s_forja_addr_calls = xCallsEmitted;
}

// Whether the translation of an instruction leaves rdi alone: 0 no, 1 yes, 2 a load or store (it says so itself). dest: the register it writes.
static int ForjaKeepsAddress(u32 code, u32* dest)
{
	const u32 rs = (code >> 21) & 31, rt = (code >> 16) & 31, rd = (code >> 11) & 31, funct = code & 63;
	*dest = 0;
	switch (code >> 26)
	{
		case 0x00:
			*dest = rd;
			return funct <= 0x07 || funct == 0x0a || funct == 0x0b || (funct >= 0x10 && funct <= 0x17) || (funct >= 0x20 && funct <= 0x2f) || funct >= 0x38;
		case 0x08: case 0x09: case 0x0a: case 0x0b: case 0x0c: case 0x0d: case 0x0e: case 0x0f: case 0x18: case 0x19: // the immediates
			*dest = rt;
			return 1;
		case 0x11: // COP1, not its branches
			*dest = rs < 4 ? rt : 0;
			return rs != 0x08;
		case 0x1e: case 0x20: case 0x21: case 0x23: case 0x24: case 0x25: case 0x27: case 0x37: // lq lb lh lw lbu lhu lwu ld
			*dest = rt;
			return 2;
		case 0x1f: case 0x28: case 0x29: case 0x2b: case 0x3f: case 0x31: case 0x39: case 0x36: case 0x3e: // sq sb sh sw sd lwc1 swc1 lqc2 sqc2
			return 2;
		default:
			return 0;
	}
}

// 495 in the app, "Cuádruples directos" ([Forja] EECuadruplesDirectos; taken at each reset, only with "Direcciones directas"). The PS2 drops
// the low four bits of the address of a 128-bit access, and each one paid for that (a copy to rdi and an and), when the games' are always
// aligned. Now the access is made at the address as it is: the processor stops at one that isn't aligned (vmovaps), and that place is
// written again with the and (vtlb_ForjaMisalignedQuad), once.
std::atomic<bool> g_forja_direct_quads{false};
// (499 to 505 in the app: a branch on the flags of what made its register, and each block at the start of a line of 64 bytes. In Bully
// +0,33 +- 0,54 % and -0,14 +- 0,80 %: nothing, so they are gone.)

bool ForjaFlushKeepsFlags()
{
	// Writing the registers to memory is moves only, unless there are two zeros or more among the constants (_flushConstRegs makes one with xor).
	int zeros = 0;
	for (u32 i = 1; i < 32; i++)
		zeros += GPR_IS_CONST1(i) && !(g_cpuFlushedConstReg & (1u << i)) && g_cpuConstRegs[i].SD[0] == 0;
	return zeros < 2;
}

static bool s_forja_quads_active = false;
bool ForjaDirectQuadsOn() { return s_forja_quads_active; }

// The same for an access of 128 bits, whose address loses its low four bits.
int ForjaDirectAddressQuad(int rs, s32 imm, s16* disp)
{
	if (s_forja_quads_active && CHECK_FASTMEM && rs != 0 && !vtlb_IsFaultingPC(pc) && !vtlb_IsMisalignedPC(pc)) // 495 in the app
		return ForjaDirectAddress(rs, imm, disp);
	*disp = 0;
	if (!s_forja_same_active || !CHECK_FASTMEM || rs == 0 || (imm & 15) || vtlb_IsFaultingPC(pc))
	{
		ForjaMoveGPRtoRAdd(arg1regd, rs, imm);
		xAND(arg1regd, ~0x0F); // force 16 byte alignment
		s_forja_addr_rs = 0;
		return arg1regd.GetId();
	}
	*disp = static_cast<s16>(imm);
	const bool known = ForjaAddressKnown(rs);
	if (!known)
		_eeMoveGPRtoR(arg1regd, rs);
	if (!known || !s_forja_addr_quad)
		xAND(arg1regd, ~0x0F);
	ForjaAddressSet(rs, true);
	return arg1regd.GetId();
}

// The register with the address of the load or store at pc, and what the access has to add to it.
int ForjaDirectAddress(int rs, s32 imm, s16* disp)
{
	*disp = 0;
	if (!s_forja_direct_active || !CHECK_FASTMEM || rs == 0 || vtlb_IsFaultingPC(pc))
	{
		s_forja_addr_rs = 0; // 494 in the app
		ForjaMoveGPRtoRAdd(arg1regd, rs, imm);
		return arg1regd.GetId();
	}
	*disp = static_cast<s16>(imm);
	if (s_forja_direct_base && ((s_forja_sx >> rs) & 1))
	{
		int reg = _checkX86reg(X86TYPE_GPR, rs, MODE_READ);
		if (reg < 0 && _checkXMMreg(XMMTYPE_GPRREG, rs, MODE_READ) < 0 && !EEINST_XMMUSEDTEST(rs) && EEINST_USEDTEST(rs))
			reg = _allocX86reg(X86TYPE_GPR, rs, MODE_READ);
		if (reg >= 0)
		{
			s_forja_addr_used = true; // 494 in the app: rdi as it was
			return reg;
		}
	}
	if (ForjaAddressKnown(rs) && !s_forja_addr_quad) // 494 in the app
	{
		s_forja_addr_used = true;
		return arg1regd.GetId();
	}
	_eeMoveGPRtoR(arg1regd, rs);
	ForjaAddressSet(rs, false);
	return arg1regd.GetId();
}

// 216 in the app, "Bloques largos" ([Forja] EEBloquesLargos; ps4/vm/main.cpp sets g_forja_ee_trace; vm-ee-bloques-cortos turns it off;
// taken at each reset, like the 215's). The 214's dump of Shadow of the Colossus' hot list routine: blocks of 2-9 game instructions,
// each ending at a branch; at every end the game's registers go to cpuRegs and the next block loads them again (20 % of its x86), on
// top of the exit itself. With this on, a block goes on past a conditional branch (BEQ BNE BLEZ BGTZ BLTZ BGEZ; not the likely ones,
// not the -AL ones) that does not jump back into it: the taken side leaves the block as before (the same flush, exit and link), and
// the side that does not jump goes on in the same block with the game's registers still in host registers. A short "b" forward
// (BEQ r,r) goes over the code it skips without leaving the block. At most 8 per block, within 512 bytes of its start, never across a
// page. Not in a block with COP2 instructions (their passes look along the block), and a long block is none of the special loops
// (wait loops, copies, timeouts): those stay as they were. The liveness pass takes every exit in the middle as "everything live there"
// and the code a "b" skips as not there. recClear looks a bit further back: a long block can hold a shorter one that ends before it.
// 217 in the app (EEBloquesLargos = 2): up to 16 branches within 1024 bytes, and the likely ones (BEQL BNEL BLEZL BGTZL BLTZL BGEZL)
// too: their delay slot runs only on the taken side, so the side that goes on starts right after it. Mode 1 is the 216's.
std::atomic<int> g_forja_ee_trace{0}; // 0 off, 1 the 216's, 2 the 217's, 3 the 502's
static bool ForjaTraceUnsafeDelay(u32 code);
std::atomic<u64> g_forja_trace_blocks{0}; // blocks made long
std::atomic<u64> g_forja_trace_kept{0}; // branches kept inside them
static bool s_forja_trace_active = false; // the mode of the blocks in the buffer
static int s_forja_trace_mode = 0;
static u32 s_forja_longest_block = 0; // 421 in the app: bytes of game code in the longest block made since the last reset
std::atomic<u32> g_forja_clear_calls{0}, g_forja_clear_blocks{0}; // 421 in the app: recClear's (ps4/vm/main.cpp logs them)
static constexpr u32 FORJA_TRACE_MAX = 32; // the most of any mode (the 216's: 8, the 217's: 16)
static constexpr u32 FORJA_TRACE_SPAN = 1024; // ditto, bytes from a block's start to the end of its last kept branch's delay slot
static constexpr u32 FORJA_TRACE_GAP = 64; // the longest "b" gone over
static constexpr u32 FORJA_TRACE_REACH = FORJA_TRACE_SPAN + FORJA_TRACE_GAP + 8; // how far before a block a long one holding it starts
static u32 s_forja_trace_n = 0; // branches kept in the block being made
static u32 s_forja_trace_pc[FORJA_TRACE_MAX]; // where they are
static u32 s_forja_trace_next[FORJA_TRACE_MAX]; // where the block goes on after each: its delay slot + 4, or the "b"'s target
static u32 s_forja_trace_resume = 0; // the last of those
static u32 s_forja_trace_start = 0; // the start of the block being made

// 502 in the app, "Regiones" (EEBloquesLargos = 3, only with the 423's exits). In Bully two of each three branches kept inside a long block
// took the side that leaves it: ~13 million exits a second to a place a few instructions further on, each with its cycles, its jump and
// the game's registers read again from memory. Now a branch forward, to the same page and within 1024 bytes of the block's start, stays in
// the block: its jump goes to that place in this same code, and there the host registers that hold the same on every way in go on. Each
// way in has its registers written to memory (so what isn't kept is read again, as at a block's start) and adds to the counter only what it
// ran. A jump, a call or a return in the middle doesn't end the block while a branch before it goes further on.
static constexpr u32 FORJA_REGION_MAX = 24, FORJA_REGION_WAYS = 8, FORJA_REGION_SPAN = 1024;
struct ForjaRegionState
{
	u32 target; // in the game's code
	u32 cycles; // the block's so far, on every way in
	u32 consts, sx;
	u32 ways; // jumps to it so far
	u8* jumps[FORJA_REGION_WAYS]; // their 32-bit distances
	bool live; // the two below are there
	u8 regs[34], fpuregs[33]; // the liveness pass, before it
	GPR_reg64 value[32];
	_x86regs x86[iREGCNT_GPR];
	_xmmregs xmm[iREGCNT_XMM];
};
static ForjaRegionState s_forja_region[FORJA_REGION_MAX];
static u32 s_forja_region_n = 0;
static u32 s_forja_region_out_pc[FORJA_TRACE_MAX], s_forja_region_out_next[FORJA_TRACE_MAX]; // the jumps in the middle, and where the block goes on
static u32 s_forja_region_out_n = 0;
std::atomic<u64> g_forja_region_jumps{0}; // branches that stay in their block
std::atomic<u32> g_forja_region_rest{0}; // places a block didn't get to

static u32 s_forja_trace_limit = 0; // 503 in the app: the block being made ends there, as if another one started there
static bool ForjaRegionTransfer(u32 code)
{
	const u32 op = code >> 26, rt = (code >> 16) & 31, fn = code & 63;
	return (op >= 2 && op <= 7) || (op >= 20 && op <= 23) || (op == 1 && (rt < 4 || (rt >= 16 && rt < 20))) || (op == 0 && (fn == 8 || fn == 9)) ||
		(op >= 16 && op <= 18 && ((code >> 21) & 31) == 8);
}

static u32 ForjaRegionFirst(u32 from) // the first of those places from there on, or 0
{
	u32 first = 0;
	for (u32 n = 0; n < s_forja_region_n; n++)
		if (s_forja_region[n].target >= from && (first == 0 || s_forja_region[n].target < first))
			first = s_forja_region[n].target;
	return first;
}

static ForjaRegionState* ForjaRegionAt(u32 target)
{
	if (target < s_nEndBlock)
		for (u32 n = 0; n < s_forja_region_n; n++)
			if (s_forja_region[n].target == target)
				return &s_forja_region[n];
	return nullptr;
}

static int ForjaTraceAt(u32 bpc)
{
	for (u32 k = 0; k < s_forja_trace_n; k++)
		if (s_forja_trace_pc[k] == bpc)
			return static_cast<int>(k);
	return -1;
}

// The liveness pass: 1 if addr is code a kept "b" goes over, 2 if it is the delay slot of a kept conditional branch, 0 otherwise.
static int ForjaTraceWhat(u32 addr)
{
	for (u32 k = 0; k < s_forja_trace_n; k++)
	{
		const u32 b = s_forja_trace_pc[k], next = s_forja_trace_next[k];
		if (next != b + 8)
		{
			if (addr >= b + 8 && addr < next)
				return 1;
		}
		else if (addr == b + 4)
			return 2;
	}
	return 0;
}

static void ForjaTraceAllLive(EEINST* p)
{
	for (u8& r : p->regs)
		r |= EEINST_LIVE;
	for (u8& r : p->fpuregs)
		r |= EEINST_LIVE;
	for (u8& r : p->vfregs)
		r |= EEINST_LIVE;
	for (u8& r : p->viregs)
		r |= EEINST_LIVE;
}

// A branch, jump, system call, BREAK or COP0/1/2 instruction: not in the delay slot of a kept branch.
static bool ForjaTraceUnsafeDelay(u32 code)
{
	const u32 op = code >> 26;
	if (op == 17 && s_forja_trace_mode >= 4) // 504 in the app: the FPU's, but its branches
		return ((code >> 21) & 31) == 8;
	if ((op >= 2 && op <= 7) || (op >= 20 && op <= 23) || (op >= 16 && op <= 18))
		return true;
	if (op == 1)
	{
		const u32 rt = (code >> 16) & 31;
		return rt < 4 || (rt >= 16 && rt < 20);
	}
	if (op == 0)
	{
		const u32 fn = code & 63;
		return fn == 8 || fn == 9 || fn == 12 || fn == 13;
	}
	return false;
}

#ifdef TRACE_BLOCKS
static void pauseAAA()
{
	fprintf(stderr, "\nPaused\n");
	fflush(stdout);
	fflush(stderr);
#ifdef _MSC_VER
	__debugbreak();
#else
	sleep(1);
#endif
}
#endif

#ifdef DUMP_BLOCKS
static ZydisFormatterFunc s_old_print_address;
static ZydisFormatterFunc s_old_print_disp;

static bool Address2Symbol(u64 address, SmallString& buf)
{

#define A(x) ((u64)(x))

	if (address >= A(eeMem->Main) && address < A(eeMem->Scratch))
	{
		buf.append_format("eeMem+0x{:08X}", static_cast<u32>(address - A(eeMem->Main)));
	}
	else if (address >= A(eeMem->Scratch) && address < A(eeMem->ROM))
	{

		buf.append_format("eeScratchpad+0x{:08X}", static_cast<u32>(address - A(eeMem->Scratch)));
	}
	else if (address >= A(&cpuRegs.GPR) && address < A(&cpuRegs.HI))
	{
		const u32 offset = static_cast<u32>(address - A(&cpuRegs)) % 16u;
		if (offset != 0)
			buf.append_format("cpuRegs.GPR.{}+{}", GPR_REG[static_cast<u32>(address - A(&cpuRegs)) / 16u], offset);
		else
			buf.append_format("cpuRegs.GPR.{}", GPR_REG[static_cast<u32>(address - A(&cpuRegs)) / 16u]);
	}
	else if (address >= A(&cpuRegs.HI) && address < A(&cpuRegs.CP0))
	{
		const u32 offset = static_cast<u32>(address - A(&cpuRegs.HI)) % 16u;
		if (offset != 0)
			buf.append_format("cpuRegs.{}+{}", (address >= A(&cpuRegs.LO) ? "LO" : "HI"), offset);
		else
			buf.append_format("cpuRegs.{}", (address >= A(&cpuRegs.LO) ? "LO" : "HI"));
	}
	else if (address == A(&cpuRegs.pc))
	{
		buf.append_format("cpuRegs.pc");
	}
	else if (address == A(&cpuRegs.cycle))
	{
		buf.append_format("cpuRegs.cycle");
	}
	else if (address == A(&cpuRegs.nextEventCycle))
	{
		buf.append_format("cpuRegs.nextEventCycle");
	}
	else if (address >= A(fpuRegs.fpr) && address < A(fpuRegs.fprc))
	{
		buf.append_format("fpuRegs.f{:02}", static_cast<u32>(address - A(fpuRegs.fpr)) / 4u);
	}
	else if (address >= A(&VU0.VF[0]) && address < A(&VU0.VI[0]))
	{
		const u32 offset = static_cast<u32>(address - A(&VU0.VF[0])) % 16u;
		if (offset != 0)
			buf.append_format("VU0.VF[{:02}]+{}", static_cast<u32>(address - A(&VU0.VF[0])) / 16u, offset);
		else
			buf.append_format("VU0.VF[{:02}]", static_cast<u32>(address - A(&VU0.VF[0])) / 16u);
	}
	else if (address >= A(&VU0.VI[0]) && address < A(&VU0.ACC))
	{
		const u32 offset = static_cast<u32>(address - A(&VU0.VI[0])) % 16u;
		const u32 vi = static_cast<u32>(address - A(&VU0.VI[0])) / 16u;
		if (offset != 0)
			buf.append_format("VU0.{}+{}", COP2_REG_CTL[vi], offset);
		else
			buf.append_format("VU0.{}", COP2_REG_CTL[vi]);
	}
	else if (address >= A(&VU0.ACC) && address < A(&VU0.q))
	{
		const u32 offset = static_cast<u32>(address - A(&VU0.ACC));
		if (offset != 0)
			buf.append_format("VU0.ACC+{}", offset);
		else
			buf.append("VU0.ACC");
	}
	else if (address >= A(&VU0.q) && address < A(&VU0.idx))
	{
		const u32 offset = static_cast<u32>(address - A(&VU0.q)) % 16u;
		const char* reg = (address >= A(&VU0.p)) ? "p" : "q";
		if (offset != 0)
			buf.append_format("VU0.{}+{}", reg, offset);
		else
			buf.append_format("VU0.{}", reg);
	}
	else
	{
		return false;
	}

#undef A

	return true;
}

static ZyanStatus ZydisFormatterPrintDisplacement(const ZydisFormatter* formatter,
	ZydisFormatterBuffer* buffer, ZydisFormatterContext* context)
{
	u64 address = (u64)R5900_TEXTPTR + context->operand->mem.disp.value;
	bool did_print = false;
	SmallString buf;

	// hardcoded RTEXTPTR
	if (context->operand->mem.base == ZYDIS_REGISTER_RBX)
	{
		did_print = Address2Symbol(address, buf);
	}

	if (did_print)
	{
		ZYAN_CHECK(ZydisFormatterBufferAppend(buffer, ZYDIS_TOKEN_SYMBOL));
		ZyanString* string;
		ZYAN_CHECK(ZydisFormatterBufferGetString(buffer, &string));
		return ZyanStringAppendFormat(string, "-%s+&%s", "R5900_TEXTPTR", buf.c_str());
	}

	return s_old_print_disp(formatter, buffer, context);
}

static ZyanStatus ZydisFormatterPrintAddressAbsolute(const ZydisFormatter* formatter,
	ZydisFormatterBuffer* buffer, ZydisFormatterContext* context)
{
	ZyanU64 address;
	ZYAN_CHECK(ZydisCalcAbsoluteAddress(context->instruction, context->operand,
		context->runtime_address, &address));

	bool did_print = false;
	SmallString buf;

	did_print = Address2Symbol(address, buf);

	if (did_print)
	{
		ZYAN_CHECK(ZydisFormatterBufferAppend(buffer, ZYDIS_TOKEN_SYMBOL));
		ZyanString* string;
		ZYAN_CHECK(ZydisFormatterBufferGetString(buffer, &string));
		return ZyanStringAppendFormat(string, "&%s", buf.c_str());
	}

	return s_old_print_address(formatter, buffer, context);
}
#endif

void _eeFlushAllDirty()
{
	_flushXMMregs();
	_flushX86regs();

	// flush constants, do them all at once for slightly better codegen
	_flushConstRegs(false);
}

void _eeMoveGPRtoR(const xRegister32& to, int fromgpr, bool allow_preload)
{
	if (fromgpr == 0)
		xXOR(to, to);
	else if (GPR_IS_CONST1(fromgpr))
		xMOV(to, g_cpuConstRegs[fromgpr].UL[0]);
	else
	{
		int x86reg = _checkX86reg(X86TYPE_GPR, fromgpr, MODE_READ);
		int xmmreg = _checkXMMreg(XMMTYPE_GPRREG, fromgpr, MODE_READ);

		if (allow_preload && x86reg < 0 && xmmreg < 0)
		{
			if (EEINST_XMMUSEDTEST(fromgpr))
				xmmreg = _allocGPRtoXMMreg(fromgpr, MODE_READ);
			else if (EEINST_USEDTEST(fromgpr))
				x86reg = _allocX86reg(X86TYPE_GPR, fromgpr, MODE_READ);
		}

		if (x86reg >= 0)
			xMOV(to, xRegister32(x86reg));
		else if (xmmreg >= 0)
			xMOVD(to, xRegisterSSE(xmmreg));
		else
			xMOV(to, ptr[&cpuRegs.GPR.r[fromgpr].UL[0]]);
	}
}

void _eeMoveGPRtoR(const xRegister64& to, int fromgpr, bool allow_preload)
{
	if (fromgpr == 0)
		xXOR(xRegister32(to), xRegister32(to));
	else if (GPR_IS_CONST1(fromgpr))
		xMOV64(to, g_cpuConstRegs[fromgpr].UD[0]);
	else
	{
		int x86reg = _checkX86reg(X86TYPE_GPR, fromgpr, MODE_READ);
		int xmmreg = _checkXMMreg(XMMTYPE_GPRREG, fromgpr, MODE_READ);

		if (allow_preload && x86reg < 0 && xmmreg < 0)
		{
			if (EEINST_XMMUSEDTEST(fromgpr))
				xmmreg = _allocGPRtoXMMreg(fromgpr, MODE_READ);
			else if (EEINST_USEDTEST(fromgpr))
				x86reg = _allocX86reg(X86TYPE_GPR, fromgpr, MODE_READ);
		}

		if (x86reg >= 0)
			xMOV(to, xRegister64(x86reg));
		else if (xmmreg >= 0)
			xMOVD(to, xRegisterSSE(xmmreg));
		else
			xMOV(to, ptr32[&cpuRegs.GPR.r[fromgpr].UD[0]]);
	}
}

void _eeMoveGPRtoM(uptr to, int fromgpr)
{
	if (GPR_IS_CONST1(fromgpr))
		xMOV(ptr32[(u32*)(to)], g_cpuConstRegs[fromgpr].UL[0]);
	else
	{
		int x86reg = _checkX86reg(X86TYPE_GPR, fromgpr, MODE_READ);
		int xmmreg = _checkXMMreg(XMMTYPE_GPRREG, fromgpr, MODE_READ);

		if (x86reg < 0 && xmmreg < 0)
		{
			if (EEINST_XMMUSEDTEST(fromgpr))
				xmmreg = _allocGPRtoXMMreg(fromgpr, MODE_READ);
			else if (EEINST_USEDTEST(fromgpr))
				x86reg = _allocX86reg(X86TYPE_GPR, fromgpr, MODE_READ);
		}

		if (x86reg >= 0)
		{
			xMOV(ptr32[(void*)(to)], xRegister32(x86reg));
		}
		else if (xmmreg >= 0)
		{
			xMOVSS(ptr32[(void*)(to)], xRegisterSSE(xmmreg));
		}
		else
		{
			xMOV(eax, ptr32[&cpuRegs.GPR.r[fromgpr].UL[0]]);
			xMOV(ptr32[(void*)(to)], eax);
		}
	}
}

// Use this to call into interpreter functions that require an immediate branchtest
// to be done afterward (anything that throws an exception or enables interrupts, etc).
void recBranchCall(void (*func)())
{
	// In order to make sure a branch test is performed, the nextBranchCycle is set
	// to the current cpu cycle.

	ForjaEventNow(); // 423 in the app: the same two moves with the counter in memory

	recCall(func);
	g_branch = 2;
}

void recCall(void (*func)())
{
	iFlushCall(FLUSH_INTERPRETER);
	xFastCall((void*)func);
}

// =====================================================================================================
//  R5900 Dispatchers
// =====================================================================================================

static void recRecompile(const u32 startpc);
static void dyna_block_discard(u32 start, u32 sz);
static void dyna_page_reset(u32 start, u32 sz);
static void recError(u32 error);

static const void* DispatcherEvent = nullptr;
static const void* DispatcherReg = nullptr;
// 423 in the app, "Salidas cortas": DispatcherReg is for recompiled code (r11 as it is); this one comes from C. With the PC in eax:
// DispatcherTest does an event test if one is due, DispatcherGo doesn't look.
static const void* DispatcherSync = nullptr;
static const void* DispatcherTest = nullptr;
static const void* DispatcherGo = nullptr;
static const void* DispatcherRetEvent = nullptr; // 493 in the app: a return (its PC in edx) with an event due
static const void* DispatcherRetMiss = nullptr; // ditto, whose ra isn't the last call's
static const void* DispatcherRetNone = nullptr; // 508 in the app: ditto, to 0xffffffff with no call left: it's what the first place has as its ra
static const void* JITCompile = nullptr;
static const void* EnterRecompiledCode = nullptr;
static const void* DispatchBlockDiscard = nullptr;
static const void* DispatchPageReset = nullptr;
static const void* UnmappedRecLUTPage = nullptr;
#if defined(PCSX2_PS4_VM_BOOT)
extern void VMHostPoll();
#endif

#if defined(PCSX2_PS4_VM_BOOT)
extern void ProbeLog(const char* format, ...);
// 214 in the app, "Volcado del traductor del EE" (/data/ForjaSX2/vm-ee-jit-volcado; ps4/vm/main.cpp asks for it at ~60 and ~120 s of
// play, on this EE thread, between blocks). Every block whose start is in [lo, hi), with its guest code and the x86 this recompiler made
// for it, to /data/ForjaSX2/logs/eejit-<n>.bin (herramientas/ee_jit.py reads it). For project B (informes/SHADOW_RUTA_50_FPS): what each
// small block of Shadow of the Colossus' hot list routine costs around its few guest instructions. The guest code is the game's: it
// stays on the PC, never published. Layout, little-endian: "EEJIT001", u32 count, then per block u32 startpc, u32 guest words,
// u32 x86 bytes, u32 0, u64 x86 address, the guest words, the x86 bytes.
// 429 in the app: with /data/ForjaSX2/vm-ee-cuentas too, how many times each block started (and went on after each branch kept inside it) in
// the 20 s before the dump, to logs/eecuentas-<n>.bin: pairs of u32, PC and times. With the PCs' histogram: what a pass of each block costs.
bool g_forja_ee_counts = false;
static constexpr u32 FORJA_COUNTS = 1u << 18;
static u32 s_forja_counts[FORJA_COUNTS], s_forja_counts_pc[FORJA_COUNTS];
static u32 s_forja_counts_n = 0;

static void ForjaCountPass(u32 at)
{
	if (s_forja_counts_n >= FORJA_COUNTS)
		return;
	s_forja_counts_pc[s_forja_counts_n] = at;
	xADD(ptr32[&s_forja_counts[s_forja_counts_n++]], 1);
}

void ForjaEECountsZero()
{
	std::memset(s_forja_counts, 0, sizeof(s_forja_counts));
}

void ForjaEEJitDump(u32 lo, u32 hi)
{
	static int s_n = 0;
	if (s_n >= 4)
		return;
	char path[96];
	std::snprintf(path, sizeof(path), "/data/ForjaSX2/logs/eejit-%d.bin", s_n++);
	FILE* f = std::fopen(path, "wb");
	if (!f)
	{
		ProbeLog("EE JIT dump (214): could not open %s\n", path);
		return;
	}
	std::fwrite("EEJIT001", 1, 8, f);
	u32 count = 0;
	std::fwrite(&count, 4, 1, f);
	u64 bytes = 0;
	for (int i = 0;; i++)
	{
		const BASEBLOCKEX* b = recBlocks[i];
		if (!b)
			break;
		if (b->startpc < lo || b->startpc >= hi || b->x86size == 0 || b->x86size > 65536 || b->size > 16384)
			continue;
		const u32 hdr[4] = {b->startpc, b->size, b->x86size, 0};
		const u64 at = static_cast<u64>(b->fnptr);
		std::fwrite(hdr, 4, 4, f);
		std::fwrite(&at, 8, 1, f);
		const u32* guest = reinterpret_cast<const u32*>(PSM(b->startpc));
		for (u32 k = 0; k < b->size; k++)
		{
			const u32 w = guest ? guest[k] : 0;
			std::fwrite(&w, 4, 1, f);
		}
		std::fwrite(reinterpret_cast<const void*>(b->fnptr), 1, b->x86size, f);
		bytes += b->x86size;
		count++;
	}
	std::fseek(f, 8, SEEK_SET);
	std::fwrite(&count, 4, 1, f);
	std::fclose(f);
	if (g_forja_ee_counts)
	{
		std::snprintf(path + std::strlen("/data/ForjaSX2/logs/"), 40, "eecuentas-%d.bin", s_n - 1);
		if (FILE* c = std::fopen(path, "wb"))
		{
			for (u32 i = 0; i < s_forja_counts_n; i++)
			{
				const u32 pair[2] = {s_forja_counts_pc[i], s_forja_counts[i]};
				if (pair[1] != 0)
					std::fwrite(pair, sizeof(pair), 1, c);
			}
			std::fclose(c);
		}
	}
	ProbeLog("EE JIT dump (214): %u blocks in %08x-%08x, %llu bytes of x86, to %s\n", count, lo, hi,
		static_cast<unsigned long long>(bytes), path);
}
#endif

static void recEventTest()
{
	// (AI-assisted) Probe bypass: avoid per-event stack canary and probe overhead on ~600k events/s.
	// Needs proper testing across games.
#if defined(PCSX2_PS4_DEBUG_PROBES)
	{
		static unsigned evt_probe = 0;
		if ((evt_probe & 4095) == 0)
		{
			// Orbis: RSP canary. Main-thread stack lives ~32GB; anything
			// below 64GB here means the stack pointer went wild. Print once
			// per crossing so the log brackets the pivot, then carry on.
			unsigned long long sp = 0;
			asm volatile("mov %%rsp, %0" : "=r"(sp));
			static unsigned long long last_sp = 0;
			if (sp < 0x1000000000ULL && last_sp >= 0x1000000000ULL)
				printf("[dbg] RSP-WILD ee pc=%08x cy=%u rsp=%llx\n", cpuRegs.pc, (unsigned)cpuRegs.cycle, sp);
			last_sp = sp;
		}
		if ((evt_probe & 65535) == 0)
		{
			// Orbis: execution heartbeat (event tests run constantly during
			// execution, unlike compiles). Brackets the true crash site.
			unsigned long long sp = 0;
			asm volatile("mov %%rsp, %0" : "=r"(sp));
			if (0)
				printf("[dbg] evthb ev=%u pc=%08x cy=%u rsp=%llx\n", evt_probe, cpuRegs.pc, (unsigned)cpuRegs.cycle, sp);
		}
		evt_probe++;
	}
#endif
	_cpuEventTest_Shared();
#if defined(PCSX2_PS4_VM_BOOT)
	// The interpreter returns through VMManager::Execute and pumps host input
	// there. Recompiled EE blocks can run indefinitely, so perform the same
	// throttled host poll from the generated event-test boundary.
	VMHostPoll();
#endif

	if (eeRecExitRequested)
	{
		eeRecExitRequested = false;
		ForjaIop::Juntar(ForjaIop::kOtros); // 336 in the app: outside the recompiled code the IOP is always still
		recExitExecution();
	}
}

extern "C" __attribute__((visibility("default"), used)) void orbis_rec_dump()
{
	printf("[dbg] recdump: recRAM=%p recROM=%p\n", (void*)recRAM, (void*)recROM);
	printf("[dbg] recdump: recRAM[0]=%p recRAM[1]=%p recROM[0]=%p recROM[1]=%p\n",
		(void*)recRAM[0].GetFnptr(), (void*)recRAM[1].GetFnptr(),
		(void*)recROM[0].GetFnptr(), (void*)recROM[1].GetFnptr());
	printf("[dbg] recdump: recLUT[bfc0]=%p recLUT[0000]=%p recLUT[8000]=%p\n",
		(void*)recLUT[0xbfc0], (void*)recLUT[0x0000], (void*)recLUT[0x8000]);
	fflush(stdout);
}

static void __attribute__((noinline)) orbis_probe_disp2()
{
	u32 pc = cpuRegs.pc;
	uptr base = recLUT[pc >> 16];
	uptr target = *(uptr*)(base + (uptr)pc * 2);
	unsigned long long sp = 0, bx = 0, r14 = 0, r15 = 0;
	asm volatile(
		"mov %%rsp, %0\n\t"
		"mov %%rbx, %1\n\t"
		"mov %%r14, %2\n\t"
		"mov %%r15, %3\n\t"
		: "=r"(sp), "=r"(bx), "=r"(r14), "=r"(r15));
	printf("[dbg] disp: pc=%08x lut=%p target=%p rsp=%llx rbx=%llx r14=%llx r15=%llx\n",
		pc, (void*)base, (void*)target, sp, bx, r14, r15);
	fflush(stdout);
}

static void __attribute__((noinline)) orbis_probe_rsp()
{
	unsigned long long sp = 0, bx = 0, r14 = 0, r15 = 0;
	asm volatile(
		"mov %%rsp, %0\n\t"
		"mov %%rbx, %1\n\t"
		"mov %%r14, %2\n\t"
		"mov %%r15, %3\n\t"
		: "=r"(sp), "=r"(bx), "=r"(r14), "=r"(r15));
	printf("[dbg] rsp: enter=%p rsp=%p pc=%08x rbx=%llx r14=%llx r15=%llx\n",
		(void*)EnterRecompiledCode, (void*)sp, cpuRegs.pc, bx, r14, r15);
	fflush(stdout);
}

static void __attribute__((noinline)) orbis_probe_disp()
{
	u32 pc = cpuRegs.pc;
	uptr base = recLUT[pc >> 16];
	uptr entry = *(uptr*)(base + (uptr)pc * 2);
	printf("[dbg] jc: pc=%08x lut=%p target=%p\n", pc, (void*)base, (void*)entry);
	fflush(stdout);
}

// The address for all cleared blocks.  It recompiles the current pc and then
// dispatches to the recompiled block address.
// 423 in the app: the first thing in the buffer, and with its call at the same place in every mode, followed by a jump to DispatcherSync:
// recRecompile may reset the recompiler (a full buffer, a new game), which writes the dispatchers again, maybe for another mode, and then
// comes back here. With "Salidas cortas" the PC comes in edx (DispatcherReg and SetBranchReg leave it there) and isn't in memory yet.
static const void* _DynGen_JITCompile()
{
	u8* retval = xGetAlignedCallTarget();

	u8* const before = xGetPtr();
	xMOV(ptr32[&cpuRegs.pc], edx);
	ForjaClockOut();
	if (!g_forja_short_exits_active)
	{
		u8* const after = xGetPtr();
		xSetPtr(before);
		while (xGetPtr() < after)
			xNOP();
	}
	xMOV(rsp, ptr64[&s_forja_stack_base]); // 493 in the app: the buffer may start over in there, with what the stack's calls return to
	xFastCall((const void*)recRecompile, ptr32[&cpuRegs.pc]);

	return retval;
}

// called when jumping to variable pc address
static const void* _DynGen_DispatcherReg()
{
	u8* retval = xGetPtr(); // fallthrough target, can't align it!

	if (g_forja_short_exits_active) // 423 in the app: from C it falls in here; from recompiled code, after r11 is taken
	{
		DispatcherSync = retval;
		ForjaClockIn();
		retval = xGetPtr();
	}
	else if (g_forja_cycle_reg_active) // 215 in the app: into recompiled code from C (DispatcherEvent falls in here)
		xMOV(r11, ptr64[&cpuRegs.cycle]);

	// C equivalent:
	// u32 addr = cpuRegs.pc;
	// void(**base)() = (void(**)())recLUT[addr >> 16];
	// base[addr >> 2]();
	xMOV(eax, ptr[&cpuRegs.pc]);
	xMOV(edx, eax); // 423 in the app: JITCompile takes it from here with "Salidas cortas"
	xSHR(eax, 16);
	xMOV(rcx, ptrNative[xComplexAddress(rcx, recLUT, rax * wordsize)]);
	xJMP(ptrNative[rdx * (wordsize / 4) + rcx]);

	return retval;
}

static const void* _DynGen_DispatcherEvent()
{
	u8* retval = xGetPtr();

	if (g_forja_short_exits_active) // 423 in the app
		ForjaClockOut();
	xFastCall((const void*)recEventTest);
	if (s_forja_return_stack) // 493 in the app: too many calls that never came back (the game's threads, longjmps)
	{
		xCMP(rsp, ptr64[&s_forja_stack_limit]);
		xForwardJAE8 fine;
		xMOV(rsp, ptr64[&s_forja_stack_base]);
		fine.SetTarget();
	}

	return retval;
}

static const void* _DynGen_EnterRecompiledCode()
{
	pxAssertMsg(DispatcherReg, "Dynamically generated dispatchers are required prior to generating EnterRecompiledCode!");

	u8* retval = xGetAlignedCallTarget();

#ifdef ENABLE_VTUNE
	xScopedStackFrame frame(true, true);
#else
#ifdef _WIN32
	// Shadow space for Win32
	static constexpr u32 stack_size = 32 + 8;
#else
	// Stack still needs to be aligned
	static constexpr u32 stack_size = 8 + 16; // 493 in the app: and the first place of the calls' stack, that no return matches
#endif

	// We never return through this function, instead we fastjmp() out.
	// So we don't need to worry about preserving callee-saved registers, but we do need to align the stack.
	xSUB(rsp, stack_size);
#endif
	// The generated entry starts with SysV function-entry alignment (RSP % 16 == 8).
	// Align before calling the diagnostic helper; printf before this adjustment can
	// fault in the PS4 eboot runtime.
	xFastCall((const void*)orbis_probe_rsp);

	if (u8* ptr = xGetTextPtr())
		xLoadFarAddr(RTEXTPTR, ptr);

	// 493 in the app; after RTEXTPTR (500): with the code in small pages, far from the program, that's what these addresses go by.
	xMOV(ptr64[&s_forja_stack_base], rsp);
	xLEA(rax, ptrNative[rsp - static_cast<int>(FORJA_STACK_MOST)]);
	xMOV(ptr64[&s_forja_stack_limit], rax);
	xMOV(rax, -1);
	xMOV(ptr64[rsp + 8], rax);
	if (s_forja_return_stack)
	{
		xLoadFarAddr(rax, const_cast<void*>(DispatcherRetNone));
		xMOV(ptr64[rsp], rax);
	}

	if (CHECK_FASTMEM)
		xMOV(RFASTMEMBASE, ptrNative[&vtlb_private::vtlbdata.fastmem_base]);

	xJMP(DispatcherSync);

	return retval;
}

static const void* _DynGen_DispatchBlockDiscard()
{
	u8* retval = xGetPtr();
	if (g_forja_short_exits_active) // 423 in the app
		ForjaClockOut();
	xFastCall((const void*)dyna_block_discard);
	xJMP(DispatcherSync);
	return retval;
}

static const void* _DynGen_DispatchPageReset()
{
	u8* retval = xGetPtr();
	if (g_forja_short_exits_active) // 423 in the app
		ForjaClockOut();
	xFastCall((const void*)dyna_page_reset);
	xJMP(DispatcherSync);
	return retval;
}

// 423 in the app: where the exits' rare side goes, the PC in eax.
static void _DynGen_DispatcherShort()
{
	DispatcherTest = xGetPtr();
	xMOV(ptr32[&cpuRegs.pc], eax);
	xTEST(x86Emitter::r11, x86Emitter::r11);
	xJS(DispatcherReg);
	xJMP(DispatcherEvent);
	DispatcherGo = xGetPtr();
	xMOV(ptr32[&cpuRegs.pc], eax);
	xJMP(DispatcherReg);

	if (!s_forja_return_stack)
		return;
	// 493 in the app: the returns' two rare sides, the PC in edx.
	DispatcherRetEvent = xGetPtr();
	xTEST(edx, 3);
	xForwardJNZ32 unaligned_event;
	xMOV(ptr32[&cpuRegs.pc], edx);
	xCMP(edx, ptr32[rsp + 8]);
	xJNE(DispatcherEvent);
	xADD(rsp, 16); // it is back from that call all the same
	xJMP(DispatcherEvent);

	DispatcherRetMiss = xGetPtr();
	xTEST(edx, 3);
	xForwardJNZ32 unaligned;
	xLEA(rax, ptrNative[rsp + 16]);
	xMOV(ecx, 8);
	const u8* const look = xGetPtr();
	xCMP(rax, ptr64[&s_forja_stack_base]);
	xForwardJA8 none;
	xCMP(edx, ptr32[rax + 8]);
	xForwardJE8 found;
	xADD(rax, 16);
	xSUB(ecx, 1);
	xJNZ(look);
	none.SetTarget();
	xADD(ptr64[&g_forja_ret_missed], 1);
	xMOV(eax, edx);
	xSHR(eax, 16);
	xMOV(rcx, ptrNative[xComplexAddress(rcx, recLUT, rax * wordsize)]);
	xJMP(ptrNative[rdx * (wordsize / 4) + rcx]);
	found.SetTarget();
	xADD(ptr64[&g_forja_ret_found], 1);
	xMOV(rsp, rax);
	xRET();

	unaligned_event.SetTarget();
	unaligned.SetTarget();
	xMOV(ptr32[&cpuRegs.pc], edx);
	ForjaClockOut();
	xFastCall((const void*)recError, 1);

	DispatcherRetNone = xGetPtr();
	xSUB(rsp, 8);
	xJMP(DispatcherRetMiss);
}

static const void* _DynGen_UnmappedRecLUTPage()
{
	u8* retval = xGetPtr();
	if (g_forja_short_exits_active) // 423 in the app
	{
		xMOV(ptr32[&cpuRegs.pc], edx);
		ForjaClockOut();
	}
	xFastCall((const void*)recError, 0);
	return retval;
}

static void _DynGen_Dispatchers()
{
	const u8* start = xGetAlignedCallTarget();

	JITCompile = _DynGen_JITCompile(); // 423 in the app: first (see there)
	xForwardJump32 made;

	// Place the EventTest and DispatcherReg stuff at the top, because they get called the
	// most and stand to benefit from strong alignment and direct referencing.
	DispatcherEvent = _DynGen_DispatcherEvent();
	DispatcherSync = nullptr;
	made.SetTarget();
	DispatcherReg = _DynGen_DispatcherReg();
	if (!DispatcherSync)
		DispatcherSync = DispatcherReg;
	else
		_DynGen_DispatcherShort(); // 423 in the app

	EnterRecompiledCode = _DynGen_EnterRecompiledCode();
	DispatchBlockDiscard = _DynGen_DispatchBlockDiscard();
	DispatchPageReset = _DynGen_DispatchPageReset();
	UnmappedRecLUTPage = _DynGen_UnmappedRecLUTPage();

	recBlocks.SetJITCompile(JITCompile, g_forja_short_exits_active);

	Perf::any.Register(start, static_cast<u32>(xGetPtr() - start), "EE Dispatcher");
}


//////////////////////////////////////////////////////////////////////////////////////////
//

static void recError(u32 error)
{
	{
		static const char* const names[32] = {"zr", "at", "v0", "v1", "a0", "a1", "a2", "a3", "t0", "t1", "t2", "t3", "t4", "t5", "t6", "t7",
			"s0", "s1", "s2", "s3", "s4", "s5", "s6", "s7", "t8", "t9", "k0", "k1", "gp", "sp", "fp", "ra"};
		std::printf("[recerr] error=%u pc=%08x cycle=%llu EPC=%08x Status=%08x Cause=%08x\n", error, cpuRegs.pc,
			(unsigned long long)cpuRegs.cycle, cpuRegs.CP0.n.EPC, cpuRegs.CP0.n.Status.val, cpuRegs.CP0.n.Cause);
		for (int i = 0; i < 32; i += 4)
			std::printf("[recerr] %s=%08x_%08x %s=%08x_%08x %s=%08x_%08x %s=%08x_%08x\n",
				names[i], cpuRegs.GPR.r[i].UL[1], cpuRegs.GPR.r[i].UL[0], names[i + 1], cpuRegs.GPR.r[i + 1].UL[1], cpuRegs.GPR.r[i + 1].UL[0],
				names[i + 2], cpuRegs.GPR.r[i + 2].UL[1], cpuRegs.GPR.r[i + 2].UL[0], names[i + 3], cpuRegs.GPR.r[i + 3].UL[1], cpuRegs.GPR.r[i + 3].UL[0]);
		(fflush)(stdout);
		static bool s_dumped = false;
		if (!s_dumped)
		{
			s_dumped = true;
			FILE* df = std::fopen(OrbisLogPath("eeram.bin").c_str(), "wb");
			if (df)
			{
				std::fwrite(eeMem->Main, 1, Ps2MemSize::MainRam, df);
				std::fclose(df);
				std::printf("[recerr] eeram dumped\n");
				(fflush)(stdout);
			}
		}
	}
	switch (error)
	{
		case 0:
			Host::ReportErrorAsync("R5900 Exception", fmt::format("Jump to unmapped recLUT page (PC: 0x{:08x})", cpuRegs.pc));
			break;
		case 1:
			Host::ReportErrorAsync("R5900 Exception", fmt::format("Jump to unaligned address (PC: 0x{:08x})", cpuRegs.pc));
			break;
	}

	VMManager::SetPaused(true);
	recExitExecution();
}

static __ri void ClearRecLUT(BASEBLOCK* base, int memsize)
{
	for (int i = 0; i < memsize / 4; i++)
		base[i].SetFnptr((uptr)JITCompile);
}

static void recReserveRAM()
{
	// One entry per possible call target
	recLutEntries = (Ps2MemSize::ExposedRam + Ps2MemSize::Rom + Ps2MemSize::Rom1 + Ps2MemSize::Rom2) / 4;
	printf("[dbg] recReserveRAM: entries=%zu\n", static_cast<size_t>(recLutEntries));
	fflush(stdout);

	if (recRAMCopy.size() != Ps2MemSize::ExposedRam)
		recRAMCopy.resize(Ps2MemSize::ExposedRam);
	printf("[dbg] recReserveRAM: ramcopy done size=%zu\n", recRAMCopy.size());
	fflush(stdout);

	if (recLutReserve_RAM.size() != recLutEntries)
		recLutReserve_RAM.resize(recLutEntries);
	printf("[dbg] recReserveRAM: lut done size=%zu\n", recLutReserve_RAM.size());
	fflush(stdout);

	// Allocate one LUT page of memory for unmapped pages to reference
	recLutUnmapped.resize(_64kb / 4);
	printf("[dbg] recReserveRAM: lutunmapped done size=%zu\n", recLutUnmapped.size());
	fflush(stdout);

	BASEBLOCK* basepos = recLutReserve_RAM.data();
	recRAM = basepos;
	basepos += (Ps2MemSize::ExposedRam / 4);
	recROM = basepos;
	basepos += (Ps2MemSize::Rom / 4);
	recROM1 = basepos;
	basepos += (Ps2MemSize::Rom1 / 4);
	recROM2 = basepos;
	basepos += (Ps2MemSize::Rom2 / 4);

	BASEBLOCK* unmapped = recLutUnmapped.data();
	for (int i = 0; i < 0x10000; i++)
	{
		recLUT_SetPage(recLUT, hwLUT, unmapped, i, 0, 0);
	}

	for (int i = 0x0000; i < (int)(Ps2MemSize::ExposedRam / 0x10000); i++)
	{
		recLUT_SetPage(recLUT, hwLUT, recRAM, 0x0000, i, i);
		recLUT_SetPage(recLUT, hwLUT, recRAM, 0x2000, i, i);
		recLUT_SetPage(recLUT, hwLUT, recRAM, 0x3000, i, i);
		recLUT_SetPage(recLUT, hwLUT, recRAM, 0x8000, i, i);
		recLUT_SetPage(recLUT, hwLUT, recRAM, 0xa000, i, i);
		recLUT_SetPage(recLUT, hwLUT, recRAM, 0xb000, i, i);
		recLUT_SetPage(recLUT, hwLUT, recRAM, 0xc000, i, i);
		recLUT_SetPage(recLUT, hwLUT, recRAM, 0xd000, i, i);
	}

	for (int i = 0x1fc0; i < 0x2000; i++)
	{
		recLUT_SetPage(recLUT, hwLUT, recROM, 0x0000, i, i - 0x1fc0);
		recLUT_SetPage(recLUT, hwLUT, recROM, 0x8000, i, i - 0x1fc0);
		recLUT_SetPage(recLUT, hwLUT, recROM, 0xa000, i, i - 0x1fc0);
	}

	for (int i = 0x1e00; i < 0x1e40; i++)
	{
		recLUT_SetPage(recLUT, hwLUT, recROM1, 0x0000, i, i - 0x1e00);
		recLUT_SetPage(recLUT, hwLUT, recROM1, 0x8000, i, i - 0x1e00);
		recLUT_SetPage(recLUT, hwLUT, recROM1, 0xa000, i, i - 0x1e00);
	}

	for (int i = 0x1e40; i < 0x1e80; i++)
	{
		recLUT_SetPage(recLUT, hwLUT, recROM2, 0x0000, i, i - 0x1e40);
		recLUT_SetPage(recLUT, hwLUT, recROM2, 0x8000, i, i - 0x1e40);
		recLUT_SetPage(recLUT, hwLUT, recROM2, 0xa000, i, i - 0x1e40);
	}
}

static void recReserve()
{
	printf("[dbg] recReserve: eerec=%p ExposedRam=%u\n", (void*)SysMemory::GetEERec(), Ps2MemSize::ExposedRam);
	fflush(stdout);
	recPtr = SysMemory::GetEERec();
	recPtrEnd = SysMemory::GetEERecEnd() - _64kb;
	recReserveRAM();

	pxAssertRel(!s_pInstCache, "InstCache not allocated");
	s_nInstCacheSize = 128;
	s_pInstCache = (EEINST*)malloc(sizeof(EEINST) * s_nInstCacheSize);
	if (!s_pInstCache)
		pxFailRel("Failed to allocate R5900 InstCache array");
}

alignas(16) static u16 manual_page[Ps2MemSize::TotalRam >> 12];
alignas(16) static u8 manual_counter[Ps2MemSize::TotalRam >> 12];

////////////////////////////////////////////////////
// Forja SX2 (compilation 132): "Código listo al arrancar" ([Forja] CodigoListo), "Efectos listos" for the EE's code.
// Need for Speed Most Wanted (2026-11-13, the 131): 18 of its 24 hitches in 2 min 50 s were the game reaching code for the first time,
// 800-3,000 blocks translated in one go (55-223 ms, ~70 us a block). The blocks a game runs are nearly the same from one session to the
// next, so the list of what was translated (where each block starts, how long it is, and a hash of its instructions) is kept per game,
// and in the next session those blocks are translated in the time the speed limiter would sleep (VMManager::Internal::Throttle), a
// few at each vsync, before the game gets to them.
// A block is made ahead only while the game's memory holds exactly the instructions it was made from last time (the hash), so it is
// the block the game would get by reaching it now; from there on it is a block like any other (the same checks, the same clears).
// Only main RAM above the kernel, only after the game's own entry point ran, never when a reset could come (the code buffer nearly
// full, the counting rule about to change), and one block of work past the budget at most.
#include "common/Timer.h"
#include "ForjaParejo.h" // 542
#include <cstdio>
#include <unordered_set>
#include <vector>

std::atomic<bool> g_forja_code_ahead{false}; // ps4/vm/main.cpp: the game's row
std::atomic<u32> g_forja_code_ahead_known{0}, g_forja_code_ahead_done{0}, g_forja_code_ahead_left{0};
// Compilation 133, for the log: whether the game was seen started, and how many calls got as far as looking at the list.
std::atomic<u32> g_forja_code_ahead_started{0}, g_forja_code_ahead_passes{0};
std::atomic<u32> g_forja_code_ahead_caught{0}; // compilation 134, for the log: blocks made by the catch-ups

namespace
{
	struct ForjaCodeEntry
	{
		u32 pc;
		u32 hash;
		u16 words;
		u8 done;
		u8 spare;
	};
	constexpr size_t FORJA_CODE_MAX = 200000;
	constexpr u32 FORJA_CODE_FIRST = 0x00100000, FORJA_CODE_END = 0x02000000;
	constexpr u32 FORJA_CODE_MAGIC = 0x41434A46; // "FJCA"

	struct
	{
		std::vector<ForjaCodeEntry> entries;
		std::unordered_set<u64> known; // pc and hash: the same place with other code (an overlay) is another entry
		size_t limit = 0, cursor = 0, saved = 0;
		u32 left = 0, done = 0, generation = 0;
		bool compiling = false;
		// A reset that is not the game's first is a save state being loaded. What the game needs right after it are the blocks it
		// made right after the same load when the list was learned: they start at `mark` (how long the list was at that reset, kept
		// in the file), so that is where the pass starts then. And the first 400 ms of them are made at once, 40 ms a vsync at
		// most, without waiting for spare time: the load is a pause already, and those blocks are the bursts of 1,000-3,000 that
		// follow it (Need for Speed and Bully, 2026-11-13: four to six hitches in the 5 s after each load).
		// herramientas/simulaciones/simular_codigo_listo.py.
		size_t mark = 0, origin = 0;
		double eager_ms = 0.0;
		u64 next_pass = 0;
		// Compilation 133: the game itself started (its entry point's block was seen made). Kept from then on: in the 132 the entry
		// point was looked up at every call, and a reset (every save state loaded) takes that block away for good, since the game
		// never runs its entry point again. Joseph loads a state at the start of every session (2026-11-14, the 132's four
		// sessions): not one block was made ahead.
		bool started = false;
		u32 seen_known = 0; // compilation 137: blocks of the list the game itself made before `started`
		// Compilation 134 (the 133 on the console, 2026-11-14): "Código listo" made 62,000-250,000 blocks ahead a session, and the code
		// hitches stayed, nearly all of them in the first frame after a save state's load (1,300-5,500 blocks in that one frame, at
		// ~50 us each) or after a reset for a CPU change without "CPU sin tirones" (Need for Speed Most Wanted: 9,588 and 13,090 blocks,
		// 489 and 670 ms). The ahead of the 132 runs at the vsyncs, and the game makes its first frame before the first one comes. So
		// at a reset with the game running, the blocks that were made before it (the ones the game was running: `hot`, in the order
		// they were learned) are made at once where nothing runs: at the end of the load (SaveState.cpp, PostLoadPrep) or before the
		// EE starts again after a reset (recExecute), with a budget (ForjaCodeAheadCatchUp). The order: ForjaCodeAheadOnReset.
		std::vector<u32> hot;
		size_t hot_next = 0;
	} s_fca;

	// 417 in the app: after a save state's load the game went at 55-70 % for 5 to 10 seconds: it was making its code again while it ran
	// (Bully's slot 4: 28,000 blocks; the list above is the whole game's, 74,000-106,000, and does not know which ones that place needs).
	// So each slot has a list of its own: what the game itself had to make in the 20 s after that slot's last loads. At the next load
	// those are made in the load's own pause (ForjaCodeAheadSlotCatchUp). Checked against the memory's code as always.
	struct
	{
		std::string path;
		std::vector<ForjaCodeEntry> entries;
		std::unordered_set<u64> seen;
		size_t saved = 0;
		u64 until = 0; // the timer's value where what the game makes stops being noted; 0: not noting
	} s_fca_slot;
	constexpr size_t FORJA_CODE_SLOT_MAX = 40000;


	u32 ForjaCodeHash(const u32* words, u32 count)
	{
		u32 hash = 2166136261u;
		for (u32 i = 0; i < count; i++)
		{
			hash ^= words[i];
			hash *= 16777619u;
		}
		return hash;
	}

	bool ForjaCodeFits(u32 pc, u32 words)
	{
		return pc >= FORJA_CODE_FIRST && pc < FORJA_CODE_END && (pc & 3) == 0 && words != 0 && (pc & 0xfff) + words * 4 <= 0x1000;
	}

	void ForjaCodePublish()
	{
		g_forja_code_ahead_known.store(static_cast<u32>(s_fca.entries.size()), std::memory_order_relaxed);
		g_forja_code_ahead_done.store(s_fca.done, std::memory_order_relaxed);
		g_forja_code_ahead_left.store(s_fca.left, std::memory_order_relaxed);
		g_forja_code_ahead_started.store(s_fca.started ? 1u : 0u, std::memory_order_relaxed);
	}
} // namespace

// A new game: the list of its earlier sessions (an empty path: none, and nothing is kept). `running`: the row was turned on with the
// game already going.
void ForjaCodeAheadBegin(const char* path, bool running)
{
	s_fca.started = running;
	s_fca.seen_known = 0;
	s_fca.entries.clear();
	s_fca.known.clear();
	s_fca.limit = s_fca.cursor = s_fca.saved = 0;
	s_fca.left = s_fca.done = 0;
	s_fca.compiling = false;
	s_fca.mark = s_fca.origin = 0;
	s_fca.eager_ms = 0.0;
	s_fca.next_pass = 0;
	s_fca.generation++;
	if (path && *path)
	{
		if (std::FILE* file = std::fopen(path, "rb"))
		{
			u32 head[4] = {};
			if (std::fread(head, sizeof(u32), 4, file) == 4 && head[0] == FORJA_CODE_MAGIC && head[1] == 2 && head[2] <= FORJA_CODE_MAX)
			{
				s_fca.entries.resize(head[2]);
				if (head[2] != 0 && std::fread(s_fca.entries.data(), sizeof(ForjaCodeEntry), head[2], file) != head[2])
					s_fca.entries.clear();
				else
					s_fca.mark = head[3];
			}
			std::fclose(file);
		}
		size_t kept = 0;
		for (size_t i = 0; i < s_fca.entries.size(); i++)
		{
			ForjaCodeEntry e = s_fca.entries[i];
			if (!ForjaCodeFits(e.pc, e.words) || !s_fca.known.insert((static_cast<u64>(e.pc) << 32) | e.hash).second)
				continue;
			e.done = 0;
			e.spare = 0;
			s_fca.entries[kept++] = e;
		}
		if (kept != s_fca.entries.size() || s_fca.mark >= kept)
			s_fca.mark = 0; // entries left out: the place no longer means anything
		s_fca.entries.resize(kept);
		s_fca.limit = s_fca.saved = kept;
		s_fca.left = static_cast<u32>(kept);
	}
	ForjaCodePublish();
}

// The list with this session's blocks added. Not forced: only when it grew enough to be worth a write.
bool ForjaCodeAheadSave(const char* path, bool force)
{
	if (!path || !*path || s_fca.entries.size() == s_fca.saved || (!force && s_fca.entries.size() < s_fca.saved + 200))
		return false;
	const std::string temp = std::string(path) + ".nuevo";
	std::FILE* file = std::fopen(temp.c_str(), "wb");
	if (!file)
		return false;
	const u32 head[4] = {FORJA_CODE_MAGIC, 2, static_cast<u32>(s_fca.entries.size()), static_cast<u32>(s_fca.mark)};
	bool ok = std::fwrite(head, sizeof(u32), 4, file) == 4;
	ok = ok && std::fwrite(s_fca.entries.data(), sizeof(ForjaCodeEntry), s_fca.entries.size(), file) == s_fca.entries.size();
	ok = (std::fclose(file) == 0) && ok;
	if (!ok || std::rename(temp.c_str(), path) != 0)
	{
		std::remove(temp.c_str());
		return false;
	}
	s_fca.saved = s_fca.entries.size();
	return true;
}

// recRecompile: a block was made (by the game, not ahead).
static void ForjaCodeAheadRecord(u32 startpc, u32 words)
{
	if (s_fca.compiling || !g_forja_code_ahead.load(std::memory_order_relaxed) || !ForjaCodeFits(startpc, words))
		return;
	const u32* source = reinterpret_cast<const u32*>(PSM(startpc));
	if (!source)
		return;
	const u32 hash = ForjaCodeHash(source, words);
	if (s_fca_slot.until != 0) // 417 in the app
	{
		if (Common::Timer::GetCurrentValue() >= s_fca_slot.until || s_fca_slot.entries.size() >= FORJA_CODE_SLOT_MAX)
			s_fca_slot.until = 0;
		else if (s_fca_slot.seen.insert((static_cast<u64>(startpc) << 32) | hash).second)
			s_fca_slot.entries.push_back({startpc, hash, static_cast<u16>(words), 0, 0});
	}
	if (s_fca.entries.size() >= FORJA_CODE_MAX)
		return;
	if (!s_fca.known.insert((static_cast<u64>(startpc) << 32) | hash).second)
	{
		// Compilation 137: a block of the list (same place, same code) the game itself just made: its code is in memory, so the
		// list can be made ahead. God of War II (2026-11-14, the 136, started without a save state): its ELF's entry point never
		// showed as made (the game runs another executable loaded over it) and "Código listo" made 0 of 34,387 blocks in 5 minutes.
		if (!s_fca.started && ++s_fca.seen_known >= 32)
		{
			s_fca.started = true;
			g_forja_code_ahead_started.store(1, std::memory_order_relaxed);
		}
		return;
	}
	s_fca.entries.push_back({startpc, hash, static_cast<u16>(words), 1, 0});
	g_forja_code_ahead_known.store(static_cast<u32>(s_fca.entries.size()), std::memory_order_relaxed);
}

// recResetRaw: every block is gone, so everything known can be made ahead again (the reset's own hitch is this same work).
static void ForjaCodeAheadOnReset()
{
	bool had_blocks = false;
	s_fca.hot.clear();
	s_fca.hot_next = 0;
	for (size_t i = 0; i < s_fca.entries.size(); i++)
	{
		ForjaCodeEntry& e = s_fca.entries[i];
		e.spare = 0;
		if (e.done != 0)
		{
			had_blocks = true;
			e.spare = 1; // compilation 134: made before the reset
		}
		e.done = 0;
	}
	// Only with the game itself running: the resets while the console's own program hands over to the game are not a load.
	if (had_blocks && s_fca.started)
	{
		if (s_fca.mark == 0)
			s_fca.mark = s_fca.entries.size(); // learned now: what comes after this load goes after this place
		s_fca.origin = s_fca.mark < s_fca.entries.size() ? s_fca.mark : 0;
		s_fca.eager_ms = 400.0;
	}
	else
		s_fca.origin = 0;
	// Compilation 134: the catch-up's order. First what was made before the reset from the place of the game's first load on (the
	// game's own area: what it was running), then the rest of that area as the list learned it (after the same load in an earlier
	// session), and last what was made before that place (the console's start and the game's menus).
	if (had_blocks && s_fca.started)
	{
		const size_t from = s_fca.origin, count = s_fca.entries.size();
		s_fca.hot.reserve(count);
		for (size_t i = from; i < count; i++)
			if (s_fca.entries[i].spare)
				s_fca.hot.push_back(static_cast<u32>(i));
		for (size_t i = from; i < count; i++)
			if (!s_fca.entries[i].spare)
				s_fca.hot.push_back(static_cast<u32>(i));
		for (size_t i = 0; i < from && i < count; i++)
			if (s_fca.entries[i].spare)
				s_fca.hot.push_back(static_cast<u32>(i));
	}
	for (ForjaCodeEntry& e : s_fca.entries)
		e.spare = 0;
	s_fca.limit = s_fca.entries.size();
	s_fca.left = static_cast<u32>(s_fca.limit);
	s_fca.cursor = 0;
	s_fca.next_pass = 0;
	s_fca.generation++;
	ForjaCodePublish();
}

// The EE thread, between two blocks, with `budget_ms` it would otherwise sleep; 0: only what is owed right after a save state's load.
// True when it used some time.
bool ForjaCodeAheadTick(double budget_ms)
{
	// Has the game itself started? Its entry point's block being made is what tells; looked at here, at every vsync, until it is.
	if (!s_fca.started)
	{
		if (!g_forja_code_ahead.load(std::memory_order_relaxed) || !eeCpuExecuting)
			return false;
		const u32 entry = VMManager::Internal::GetCurrentELFEntryPoint();
		if (entry < FORJA_CODE_FIRST || entry >= FORJA_CODE_END || PC_GETBLOCK(entry)->GetFnptr() == (uptr)JITCompile)
			return false;
		s_fca.started = true;
		g_forja_code_ahead_started.store(1, std::memory_order_relaxed);
	}
	const bool eager = budget_ms <= 0.0;
	if (eager)
	{
		if (s_fca.eager_ms <= 0.0)
			return false;
		budget_ms = std::min(s_fca.eager_ms, 40.0);
	}
	if (!g_forja_code_ahead.load(std::memory_order_relaxed) || !eeCpuExecuting || s_fca.compiling || s_fca.left == 0 || eeRecNeedsReset ||
		!recPtr || recPtrEnd - recPtr < static_cast<sptr>(8 * 1024 * 1024) ||
		g_orbis_rec_nocount.load(std::memory_order_relaxed) != s_orbis_rec_nocount)
		return false;
	const u64 start = Common::Timer::GetCurrentValue();
	g_forja_code_ahead_passes.fetch_add(1, std::memory_order_relaxed);
	if (s_fca.cursor >= s_fca.limit)
	{
		// A whole pass done: what is left waits for its code to be loaded; look again in a while.
		if (start < s_fca.next_pass)
			return false;
		s_fca.cursor = 0;
	}
	const u32 generation = s_fca.generation;
	unsigned looked = 0;
	bool used = false;
	while (s_fca.cursor < s_fca.limit && looked < 4000)
	{
		const size_t index = (s_fca.origin + s_fca.cursor) % s_fca.limit;
		s_fca.cursor++;
		ForjaCodeEntry& e = s_fca.entries[index];
		looked++;
		if (e.done)
			continue;
		if (PC_GETBLOCK(e.pc)->GetFnptr() != (uptr)JITCompile)
		{
			e.done = 1; // the game got there first
			s_fca.left--;
			continue;
		}
		const u32* source = reinterpret_cast<const u32*>(PSM(e.pc));
		if (!source || ForjaCodeHash(source, e.words) != e.hash)
			continue; // not loaded yet, or other code there now
		if (HWADDR(e.pc) == VMManager::Internal::GetCurrentELFEntryPoint())
			continue; // compilation 134: the game's entry point has a job of its own when it is made (EntryPointCompilingOnCPUThread)
		const u32 pc = e.pc;
		s_fca.compiling = true;
		recRecompile(pc);
		s_fca.compiling = false;
		used = true;
		if (generation != s_fca.generation)
			break; // a reset after all: the list starts over
		s_fca.entries[index].done = 1;
		s_fca.left--;
		s_fca.done++;
		if (eeRecNeedsReset || recPtrEnd - recPtr < static_cast<sptr>(8 * 1024 * 1024) ||
			Common::Timer::ConvertValueToMilliseconds(Common::Timer::GetCurrentValue() - start) >= budget_ms)
			break;
	}
	if (generation == s_fca.generation && s_fca.cursor >= s_fca.limit)
		s_fca.next_pass = Common::Timer::GetCurrentValue() + Common::Timer::ConvertSecondsToValue(5.0);
	if (eager)
	{
		// What was owed is paid with the time spent; a call that made nothing (all there already, or the code not loaded) ends it.
		const double spent = Common::Timer::ConvertValueToMilliseconds(Common::Timer::GetCurrentValue() - start);
		s_fca.eager_ms = used ? s_fca.eager_ms - std::max(spent, 1.0) : 0.0;
	}
	ForjaCodePublish();
	return used || looked >= 1000;
}

// Compilation 134: where nothing runs (the end of a save state's load, or before the EE starts again after a reset), the blocks the
// game was running before the reset, up to `budget_ms`. True when it made some.
bool ForjaCodeAheadCatchUp(double budget_ms)
{
	if (!g_forja_code_ahead.load(std::memory_order_relaxed) || !s_fca.started || eeCpuExecuting || s_fca.compiling || eeRecNeedsReset ||
		s_fca.hot_next >= s_fca.hot.size() || !recPtr || recPtrEnd - recPtr < static_cast<sptr>(8 * 1024 * 1024) ||
		g_orbis_rec_nocount.load(std::memory_order_relaxed) != s_orbis_rec_nocount)
		return false;
	const u32 entry = VMManager::Internal::GetCurrentELFEntryPoint();
	const u64 start = Common::Timer::GetCurrentValue();
	const u32 generation = s_fca.generation;
	const u32 code_before = cpuRegs.code; // the recompiler uses it as its scratch; nothing runs, but it is part of the saved state
	u32 made = 0;
	while (s_fca.hot_next < s_fca.hot.size())
	{
		const u32 index = s_fca.hot[s_fca.hot_next++];
		if (index >= s_fca.entries.size())
			continue;
		ForjaCodeEntry& e = s_fca.entries[index];
		if (e.done)
			continue;
		if (PC_GETBLOCK(e.pc)->GetFnptr() != (uptr)JITCompile)
		{
			e.done = 1;
			s_fca.left--;
			continue;
		}
		const u32* source = reinterpret_cast<const u32*>(PSM(e.pc));
		if (!source || ForjaCodeHash(source, e.words) != e.hash || HWADDR(e.pc) == entry)
			continue;
		s_fca.compiling = true;
		recRecompile(e.pc);
		s_fca.compiling = false;
		if (generation != s_fca.generation)
			break;
		e.done = 1;
		s_fca.left--;
		s_fca.done++;
		made++;
		if (eeRecNeedsReset || recPtrEnd - recPtr < static_cast<sptr>(8 * 1024 * 1024) ||
			Common::Timer::ConvertValueToMilliseconds(Common::Timer::GetCurrentValue() - start) >= budget_ms)
			break;
	}
	cpuRegs.code = code_before;
	g_forja_code_ahead_caught.fetch_add(made, std::memory_order_relaxed);
	ForjaCodePublish();
	return made != 0;
}

// 417 in the app: the slot's list (s_fca_slot) kept in its file; nothing new, nothing written. With the game paused or at its end.
bool ForjaCodeAheadSlotSave()
{
	if (s_fca_slot.path.empty() || s_fca_slot.entries.size() == s_fca_slot.saved)
		return false;
	const std::string temp = s_fca_slot.path + ".nuevo";
	std::FILE* file = std::fopen(temp.c_str(), "wb");
	if (!file)
		return false;
	const u32 head[4] = {FORJA_CODE_MAGIC, 3, static_cast<u32>(s_fca_slot.entries.size()), 0};
	bool ok = std::fwrite(head, sizeof(u32), 4, file) == 4;
	ok = ok && std::fwrite(s_fca_slot.entries.data(), sizeof(ForjaCodeEntry), s_fca_slot.entries.size(), file) == s_fca_slot.entries.size();
	ok = (std::fclose(file) == 0) && ok;
	if (!ok || std::rename(temp.c_str(), s_fca_slot.path.c_str()) != 0)
	{
		std::remove(temp.c_str());
		return false;
	}
	s_fca_slot.saved = s_fca_slot.entries.size();
	return true;
}

// 417 in the app: the end of a save state's load, nothing running: what that slot's list has, up to `budget_ms`, and from here on what
// the game still has to make by itself is noted for the next time. `path`: the list's file (empty: no list, nothing noted).
void ForjaCodeAheadSlotCatchUp(const char* path, double budget_ms)
{
	ForjaCodeAheadSlotSave(); // the slot loaded before this one
	s_fca_slot.path = path ? path : "";
	s_fca_slot.entries.clear();
	s_fca_slot.seen.clear();
	s_fca_slot.saved = 0;
	s_fca_slot.until = 0;
	if (s_fca_slot.path.empty() || !g_forja_code_ahead.load(std::memory_order_relaxed))
		return;
	if (std::FILE* file = std::fopen(path, "rb"))
	{
		u32 head[4] = {};
		if (std::fread(head, sizeof(u32), 4, file) == 4 && head[0] == FORJA_CODE_MAGIC && head[1] == 3 && head[2] <= FORJA_CODE_SLOT_MAX)
		{
			s_fca_slot.entries.resize(head[2]);
			if (head[2] != 0 && std::fread(s_fca_slot.entries.data(), sizeof(ForjaCodeEntry), head[2], file) != head[2])
				s_fca_slot.entries.clear();
		}
		std::fclose(file);
	}
	const u64 start = Common::Timer::GetCurrentValue();
	u32 made = 0, there = 0, other = 0;
	size_t kept = 0;
	bool room = s_fca.started && !eeCpuExecuting && !s_fca.compiling && recPtr &&
		g_orbis_rec_nocount.load(std::memory_order_relaxed) == s_orbis_rec_nocount;
	const u32 entry_point = VMManager::Internal::GetCurrentELFEntryPoint();
	const u32 code_before = cpuRegs.code, generation = s_fca.generation;
	for (size_t i = 0; i < s_fca_slot.entries.size(); i++)
	{
		const ForjaCodeEntry e = s_fca_slot.entries[i];
		if (!ForjaCodeFits(e.pc, e.words))
			continue;
		const u32* source = reinterpret_cast<const u32*>(PSM(e.pc));
		if (!source || ForjaCodeHash(source, e.words) != e.hash)
		{
			other++; // the slot was saved again somewhere else: it leaves the list
			continue;
		}
		if (!s_fca_slot.seen.insert((static_cast<u64>(e.pc) << 32) | e.hash).second)
			continue;
		s_fca_slot.entries[kept++] = e;
		if (PC_GETBLOCK(e.pc)->GetFnptr() != (uptr)JITCompile)
		{
			there++;
			continue;
		}
		room = room && !eeRecNeedsReset && generation == s_fca.generation && recPtrEnd - recPtr >= static_cast<sptr>(8 * 1024 * 1024) &&
			Common::Timer::ConvertValueToMilliseconds(Common::Timer::GetCurrentValue() - start) < budget_ms;
		if (!room || HWADDR(e.pc) == entry_point)
			continue;
		s_fca.compiling = true;
		recRecompile(e.pc);
		s_fca.compiling = false;
		made++;
	}
	cpuRegs.code = code_before;
	const size_t before = s_fca_slot.entries.size();
	s_fca_slot.entries.resize(kept);
	s_fca_slot.saved = before == kept ? kept : ~static_cast<size_t>(0);
	s_fca_slot.until = Common::Timer::GetCurrentValue() + Common::Timer::ConvertSecondsToValue(20.0);
	g_forja_code_ahead_caught.fetch_add(made, std::memory_order_relaxed);
#if defined(PCSX2_PS4_VM_BOOT)
	ProbeLog("Code of the slot (417 in the app): %zu blocks in its list, %u made in %.0f ms, %u there already, %u with other code now\n", before, made,
		Common::Timer::ConvertValueToMilliseconds(Common::Timer::GetCurrentValue() - start), there, other);
#endif
}

static void ForjaForgetLoose(); // 559, below
static void recResetRaw()
{
	g_orbis_rec_full_resets.fetch_add(1, std::memory_order_relaxed); // vk-285-27
	Console.WriteLn(Color_StrongBlack, "EE/iR5900 Recompiler Reset");
	// Compilation 128: the code buffer starts over, and with it the list of cycle adds; the mode is taken now.
	s_forja_cycle_sites.clear();
	s_forja_cycle_overflow = false;
	s_forja_repatch_pending = false;
	s_forja_cycle_patchable = g_forja_cpu_seamless.load(std::memory_order_relaxed);
	g_forja_cpu_seamless_active = s_forja_cycle_patchable;
	// 215 in the app: before the dispatchers below and every block of this buffer.
	g_forja_cycle_reg_active = g_forja_ee_cycle_reg.load(std::memory_order_relaxed);
	s_forja_ee_percent = g_forja_ee_percent.load(std::memory_order_relaxed);
#if defined(PCSX2_PS4_VM_BOOT)
	if (g_forja_cycle_reg_active)
		ProbeLog("EE clock in a register (215 in the app): on for this recompiler buffer (r11)\n");
#endif
	g_forja_short_exits_active = g_forja_cycle_reg_active && g_forja_ee_short_exits.load(std::memory_order_relaxed); // 423 in the app
#if defined(PCSX2_PS4_VM_BOOT)
	if (g_forja_short_exits_active)
		ProbeLog("EE short exits (423 in the app): on for this recompiler buffer\n");
#endif
	s_forja_return_stack = g_forja_short_exits_active && g_forja_ee_return_stack.load(std::memory_order_relaxed); // 493 in the app
#if defined(PCSX2_PS4_VM_BOOT)
	if (s_forja_return_stack)
		ProbeLog("EE return stack (493 in the app): on for this recompiler buffer\n");
#endif
	s_forja_hand_functions = g_forja_short_exits_active && g_forja_hand_functions.load(std::memory_order_relaxed) != 0; // 437 in the app
	s_forja_keys_n = 0;
	s_forja_mano_n = 0;
	s_forja_mano_which = g_forja_short_exits_active && g_forja_hand_functions.load(std::memory_order_relaxed) >= 2 ? g_forja_hand_which.load(std::memory_order_relaxed) : 0; // 507 in the app
	ForjaVu0TakeMode(); // 425 in the app
	ForjaFpuC(false); // 496 in the app: a reset may come with the code running (recRecompile) and change what's below
	g_forja_fast_add_active = x86Emitter::use_avx ? std::clamp(g_forja_fast_add.load(std::memory_order_relaxed), 0, CHECK_FPU_FULL ? 1 : 4) : 0; // 426, 427 in the app
	// The masks of the table and three operands, denormals as zero both ways (the PS2 has none).
	g_forja_full_short_active = CHECK_FPU_FULL && g_forja_fast_add_active && g_forja_full_short.load(std::memory_order_relaxed) != 0 &&
		EmuConfig.Cpu.FPUFPCR.GetDenormalsAreZero() && EmuConfig.Cpu.FPUFPCR.GetFlushToZero() && EmuConfig.Cpu.FPUDivFPCR.GetDenormalsAreZero() &&
		EmuConfig.Cpu.FPUDivFPCR.GetFlushToZero();
	// 496 in the app: what takes the PS2's rounding (iFPU.cpp, fpuProduct and ForjaAddSub) only with it. 515: some 200 editions of the GameDB
	// ask for another one (eeRoundMode), and until then they went without all the rest of the 496 too, which doesn't look at the rounding.
	g_forja_fpu_chop = EmuConfig.Cpu.FPUFPCR.GetRoundMode() == FPRoundMode::ChopZero;
	if (g_forja_fast_add_active >= 3 && (!EmuConfig.Cpu.FPUFPCR.GetDenormalsAreZero() || !EmuConfig.Cpu.FPUFPCR.GetFlushToZero()))
		g_forja_fast_add_active = 2;
	if (eeCpuExecuting)
		ForjaFpuC(true);
#if defined(PCSX2_PS4)
	s_forja_direct_active = g_forja_direct_addr.load(std::memory_order_relaxed) && g_forja_fastmem_guards && CHECK_FASTMEM;
	s_forja_same_active = s_forja_direct_active && g_forja_same_addr.load(std::memory_order_relaxed); // 494 in the app
	s_forja_quads_active = s_forja_direct_active && g_forja_direct_quads.load(std::memory_order_relaxed); // 495 in the app
	if (s_forja_quads_active)
	{
		static bool s_tried = false;
		static bool s_works = false;
		if (!s_tried)
		{
			// Whether this system tells of an access that isn't aligned, and where: one made on purpose, in the recompiler's own memory.
			s_tried = true;
			alignas(16) static u8 s_bytes[32];
			u8* const code = SysMemory::GetEERec();
			static constexpr u8 access[] = {0xc5, 0xf8, 0x28, 0x07, 0xc3}; // vmovaps xmm0, [rdi]; ret
			HostSys::BeginCodeWrite();
			std::memcpy(code, access, sizeof(access));
			HostSys::EndCodeWrite();
			vtlb_ForjaMisalignedTest(reinterpret_cast<uptr>(code), 4);
			reinterpret_cast<void (*)(void*)>(code)(s_bytes + 8);
			s_works = vtlb_ForjaMisalignedWorks();
		}
		s_forja_quads_active = s_works;
	}
#if defined(PCSX2_PS4_VM_BOOT)
	if (s_forja_quads_active)
		ProbeLog("EE direct quads (495 in the app): on for this recompiler buffer\n");
	if (s_forja_same_active)
		ProbeLog("EE same address (494 in the app): on for this recompiler buffer\n");
#endif
#endif
#if defined(PCSX2_PS4_VM_BOOT)
	if (g_forja_vu0_lazy_active || s_forja_direct_active || g_forja_fast_add_active)
		ProbeLog("EE code (425 and 426 in the app) for this recompiler buffer: VU0 flags %s, addresses %s, additions %s\n",
			!g_forja_vu0_lazy_active ? "always" : EmuConfig.Speedhacks.vuFlagHack ? "on demand" : "always (the game's mvuFlag = 0)", s_forja_direct_active ? "in the access" : "as before", g_forja_fast_add_active >= 4 ? "from the table where needed, no clamp that changes nothing, C in a byte (496)" : g_forja_fast_add_active >= 3 ? "from the table where needed, no clamp that changes nothing (496)" : g_forja_fast_add_active >= 2 ? "from the table, no clamp twice" : g_forja_fast_add_active ? "from the table" : "as before");
#endif
	// 216 in the app: likewise, for every block of this buffer.
	s_forja_trace_mode = std::clamp(g_forja_ee_trace.load(std::memory_order_relaxed), 0, g_forja_short_exits_active ? 4 : 2);
	s_forja_trace_active = s_forja_trace_mode != 0;
#if defined(PCSX2_PS4_VM_BOOT)
	if (s_forja_trace_active)
		ProbeLog("EE long blocks (%s in the app): on for this recompiler buffer (up to %u branches in %u bytes%s)\n",
			s_forja_trace_mode >= 4 ? "504, short branches forward inside, registers written late" : s_forja_trace_mode >= 3 ? "502, short branches forward inside" : s_forja_trace_mode >= 2 ? "217" : "216", s_forja_trace_mode >= 3 ? 32u : s_forja_trace_mode >= 2 ? 16u : 8u, s_forja_trace_mode >= 2 ? 1024u : 512u,
			s_forja_trace_mode >= 2 ? ", likely ones too" : "");
#endif
	s_forja_esperas_active = g_forja_ee_esperas.load(std::memory_order_relaxed); // 407 in the app: likewise
	s_forja_espera_usados = 0; // 535 in the app
	s_forja_espera_tanda++; // 720 in the app
	s_forja_exactas_active = g_forja_exactas.load(std::memory_order_relaxed); // 600 in the app
	s_forja_exacta_usados = 0;
	s_forja_exactas_codigo++;
	ForjaCodeAheadOnReset(); // compilation 132

	if (CHECK_EXTRAMEM != extraRam)
	{
		recRAMCopy.deallocate(); // 626 in the app: 32 and 64 MB, or 128 and 256: never both at once in the console's heap. Nothing in them counts now
		recLutReserve_RAM.deallocate();
		recReserveRAM();
		extraRam = !extraRam;
	}

	EE::Profiler.Reset();

	printf("[dbg] recreset: textptr=%p\n", (void*)R5900_TEXTPTR);
	fflush(stdout);
	xSetTextPtr(R5900_TEXTPTR);
	printf("[dbg] recreset: eerec=%p\n", (void*)SysMemory::GetEERec());
	fflush(stdout);
	xSetPtr(SysMemory::GetEERec());
	printf("[dbg] recreset: _DynGen_Dispatchers begin\n");
	fflush(stdout);
	_DynGen_Dispatchers();
	printf("[dbg] recreset: _DynGen_Dispatchers done\n");
	fflush(stdout);
	{
		u8* p = (u8*)SysMemory::GetEERec();
		printf("[dbg] codeprobe: text=%p\n", (void*)p);
		for (int i = 0; i < 16; i += 16)
		{
			printf("[dbg] codeprobe: +%03x: %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x\n", i,
				p[i], p[i + 1], p[i + 2], p[i + 3], p[i + 4], p[i + 5], p[i + 6], p[i + 7],
				p[i + 8], p[i + 9], p[i + 10], p[i + 11], p[i + 12], p[i + 13], p[i + 14], p[i + 15]);
		}
		fflush(stdout);
		printf("[dbg] stubaddrs: Event=%p Reg=%p JIT=%p Enter=%p Discard=%p PageReset=%p Unmapped=%p end=%p evttest=%p\n",
			(void*)DispatcherEvent, (void*)DispatcherReg, (void*)JITCompile, (void*)EnterRecompiledCode,
			(void*)DispatchBlockDiscard, (void*)DispatchPageReset, (void*)UnmappedRecLUTPage, (void*)xGetPtr(),
			(const void*)recEventTest);
		fflush(stdout);
		{
			// Orbis: vmap survey for this block. For each mapped page of the
			// block, print the runtime vtlb vmap entry + expected host pointer.
			// Tags: VMH = vmap handler (not RAM), VMB = mapped buffer.
			// NOTE: s_pCurBlockEx is null during recReset (no block compiled yet);
			// dereferencing it faults at addr 0, which the guest PageFaultHandler
			// mistakes for a PS2-RAM access and redirects into JIT code.
			if (!s_pCurBlockEx)
			{
				printf("[dbg] vmapsurvey: skip (no current block)\n");
				fflush(stdout);
			}
			else
			{
				u32 bpc = s_pCurBlockEx->startpc;
				u32 bn = s_pCurBlockEx->size;
				for (u32 w = 0; w < bn; w += 256)
				{
					u32 pcw = (bpc + w * 4) & 0x1fffffff;
					const auto& ent = vtlb_private::vtlbdata.vmap[pcw >> vtlb_private::VTLB_PAGE_BITS];
					if (ent.isHandler(pcw))
						printf("[dbg] vmapsurvey: page=%05x VMH raw=%llx\n", pcw >> vtlb_private::VTLB_PAGE_BITS, (unsigned long long)ent.raw());
					else
						printf("[dbg] vmapsurvey: page=%05x VMB host=%p\n", pcw >> vtlb_private::VTLB_PAGE_BITS, (void*)ent.assumePtr(pcw));
				}
				fflush(stdout);
			}
		}
		// Orbis (vk-285-70): the "sibprobe" survey that stood here is gone. It
		// took the dispatcher's SIB disp32 (an absolute address: no base register)
		// as RIP-relative and read memory at the address that made, which a
		// tester's console on firmware 12.00 had unmapped: signal 11 in recResetRaw
		// at a game's first start (fault 0x6926c89da, TMNT, 2026-09-26). It only
		// printed, so nothing else changes (needs proper testing on 12.00).
	}
	vtlb_DynGenDispatchers();
	printf("[dbg] recreset: vtlb done\n");
	fflush(stdout);
	recPtr = xGetPtr();

	printf("[dbg] recreset: lut ptr=%p size=%zu recRAMCopy=%zu\n",
		(void*)recLutReserve_RAM.data(), recLutReserve_RAM.size(), recRAMCopy.size());
	fflush(stdout);
	ClearRecLUT(recLutReserve_RAM.data(),
		Ps2MemSize::ExposedRam + Ps2MemSize::Rom + Ps2MemSize::Rom1 + Ps2MemSize::Rom2);
	printf("[dbg] recreset: ClearRecLUT done\n");
	fflush(stdout);
	{
		BASEBLOCK* r0 = (BASEBLOCK*)recLutReserve_RAM.data();
		printf("[dbg] clearprobe: base=%p r0fn=%p raw0=%llx raw1=%llx\n",
			(void*)r0, (void*)r0[0].GetFnptr(),
			(unsigned long long)((u64*)r0)[0], (unsigned long long)((u64*)r0)[1]);
		fflush(stdout);
	}

	for (int i = 0; i < _64kb / 4; i++)
		recLutUnmapped.data()[i].SetFnptr((uptr)UnmappedRecLUTPage);
	printf("[dbg] recreset: lutunmapped done\n");
	fflush(stdout);

	recRAMCopy.fill(0);

	maxrecmem = 0;

	if (s_pInstCache)
		memset(s_pInstCache, 0, sizeof(EEINST) * s_nInstCacheSize);

	recBlocks.Reset();
	ForjaForgetLoose(); // 559
	s_forja_longest_block = 0; // 421 in the app
	printf("[dbg] recreset: recBlocks done\n");
	fflush(stdout);
	vtlb_ClearLoadStoreInfo();
	printf("[dbg] recreset: loadstore done\n");
	fflush(stdout);

	g_branch = 0;
	g_resetEeScalingStats = true;

	memset(manual_page, 0, sizeof(manual_page));
	memset(manual_counter, 0, sizeof(manual_counter));
	printf("[dbg] recreset: all done\n");
	fflush(stdout);
	{
		printf("[dbg] probe: recLUT addr=%p\n", (void*)recLUT);
		printf("[dbg] probe: recRAM=%p recROM=%p basepos=%p\n", (void*)recRAM, (void*)recROM, (void*)recLutReserve_RAM.data());
		printf("[dbg] probe: recLUT[bfc0]=%p recLUT[0000]=%p recLUT[8000]=%p\n", (void*)recLUT[0xbfc0], (void*)recLUT[0x0000], (void*)recLUT[0x8000]);
		printf("[dbg] probe: recLUT[1fc0]=%p recLUT[2000]=%p recLUT[bfc0]-recROM=%p\n", (void*)recLUT[0x1fc0], (void*)recLUT[0x2000], (void*)(recLUT[0xbfc0] - (uptr)recROM));
		printf("[dbg] probe: JITCompile=%p\n", (void*)JITCompile);
		printf("[dbg] probe: unmapped data=%p\n", (void*)recLutUnmapped.data());
		printf("[dbg] probe: recROM0 fnptr=%p\n", (void*)recROM[0].GetFnptr());
		printf("[dbg] probe: recRAM0 fnptr=%p\n", (void*)recRAM[0].GetFnptr());
		printf("[dbg] probe: dispTargetAddr=%p\n", (void*)(recLUT[0xbfc0] + 0xbfc00000u * 2));
		fflush(stdout);
	}
}

void recShutdown()
{
	recRAMCopy.deallocate();
	recLutReserve_RAM.deallocate();

	recBlocks.Reset();

	recRAM = recROM = recROM1 = recROM2 = nullptr;

	safe_free(s_pInstCache);
	s_nInstCacheSize = 0;

	recPtr = nullptr;
	recPtrEnd = nullptr;
}

void recStep()
{
}

static fastjmp_buf m_SetJmp_StateCheck;

static void recExitExecution()
{
	fastjmp_jmp(&m_SetJmp_StateCheck, 1);
}

static void recSafeExitExecution()
{
	// If we're currently processing events, we can't safely jump out of the recompiler here, because we'll
	// leave things in an inconsistent state. So instead, we flag it for exiting once cpuEventTest() returns.
	// Exiting in the middle of a rec block with the registers unsaved would be a bad idea too..
	eeRecExitRequested = true;

	// Force an event test at the end of this block.
	if (!eeEventTestIsActive)
	{
		// EE is running.
		cpuRegs.nextEventCycle = 0;
	}
	else
	{
		// IOP might be running, so break out if so. (336 in the app: not when it has its own thread.)
		if (!ForjaIop::EnHilo() && psxRegs.iopCycleEE > 0)
		{
			psxRegs.iopBreak += psxRegs.iopCycleEE; // record the number of cycles the IOP didn't run.
			psxRegs.iopCycleEE = 0;
		}
	}
}

static void recResetEE()
{
	if (eeCpuExecuting)
	{
		// get outta here as soon as we can
		eeRecNeedsReset = true;
		recSafeExitExecution();
		return;
	}

	recResetRaw();
}

static void recCancelInstruction()
{
	pxFailRel("recCancelInstruction() called, this should never happen!");
}

static void recExecute()
{
	// Reset before we try to execute any code, if there's one pending.
	// We need to do this here, because if we reset while we're executing, it sets the "needs reset"
	// flag, which triggers a JIT exit (the fastjmp_set below), and eventually loops back here.
	if (eeRecNeedsReset)
	{
		eeRecNeedsReset = false;
		recResetRaw();
		ForjaCodeAheadCatchUp(150.0); // compilation 134: what the game was running, before it starts again
		if (eeRecNeedsReset && s_forja_vu0_needed && g_forja_vu0_lazy_active) // 428 in the app: one of those reads flags from before
		{
			eeRecNeedsReset = false;
			recResetRaw();
			ForjaCodeAheadCatchUp(150.0);
		}
	}
	// Compilation 128: a CPU speed change waiting for the recompiled code to be left.
	if (s_forja_repatch_pending)
	{
		s_forja_repatch_pending = false;
		ForjaRepatchNow();
	}

	// setjmp will save the register context and will return 0
	// A call to longjmp will restore the context (included the eip/rip)
	// but will return the longjmp 2nd parameter (here 1)
	ForjaFpuC(true); // 496 in the app
	if (!fastjmp_set(&m_SetJmp_StateCheck))
	{
		eeCpuExecuting = true;
		printf("[dbg] exec: pc=%08x EnterRec=%p recRecompile=%p JITCompile=%p\n",
			cpuRegs.pc, (void*)EnterRecompiledCode, (void*)recRecompile, (void*)JITCompile);
		{
			unsigned long long sp = 0;
			asm volatile("mov %%rsp, %0" : "=r"(sp));
			printf("[dbg] exec: rsp=%p\n", (void*)sp);
		}
		{
			// Orbis: raw RSP at every EE entry (which thread/stack runs JIT?).
			static unsigned exec_n = 0;
			if (exec_n < 3)
			{
				unsigned long long sp = 0;
				asm volatile("mov %%rsp, %0" : "=r"(sp));
				printf("[dbg] exec: entry[%u] rsp=%llx tid=%llu\n", exec_n,
					sp, (unsigned long long)pthread_self());
			}
			exec_n++;
		}
		{
			u8* jc = (u8*)JITCompile;
			printf("[dbg] exec: jc bytes: %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x\n",
				jc[0], jc[1], jc[2], jc[3], jc[4], jc[5], jc[6], jc[7],
				jc[8], jc[9], jc[10], jc[11], jc[12], jc[13], jc[14], jc[15]);
		}
		fflush(stdout);
		{
			extern BASEBLOCK* recROM_extern;
			printf("[dbg] exec2: recROM0=%p recRAM0=%p\n",
				(void*)recROM[0].GetFnptr(), (void*)recRAM[0].GetFnptr());
			u8* p2 = (u8*)SysMemory::GetEERec();
			printf("[dbg] exec2: code+04e: %02x %02x %02x %02x %02x %02x %02x %02x\n",
				p2[0x4e], p2[0x4f], p2[0x50], p2[0x51], p2[0x52], p2[0x53], p2[0x54], p2[0x55]);
			fflush(stdout);
		}
		((void (*)())EnterRecompiledCode)();

		// Generally unreachable code here ...
	}

	eeCpuExecuting = false;
	ForjaFpuC(false); // 496 in the app

	EE::Profiler.Print();
}

////////////////////////////////////////////////////
static void ForjaFlushCacheConst(); // compilation 141, below
void R5900::Dynarec::OpcodeImpl::recSYSCALL()
{
	EE::Profiler.EmitOp(eeOpcode::SYSCALL);
	if (GPR_IS_CONST1(3))
	{
		// If it's FlushCache or iFlushCache, we can skip it since we don't support cache in the JIT.
		if (g_cpuConstRegs[3].UC[0] == 0x64 || g_cpuConstRegs[3].UC[0] == 0x68)
		{
			// Compilation 141: with "Revisión rápida" an instruction cache flush is when the game's new code is checked.
			if (g_ps4_skip_smc_checks)
				recCall(ForjaFlushCacheConst);
			// Emulate the amount of cycles it takes for the exception handlers to run
			// This number was found by using github.com/F0bes/flushcache-cycles
			s_nBlockCycles += 5650;
			return;
		}
	}
	recCall(R5900::Interpreter::OpcodeImpl::SYSCALL);
	g_branch = 2; // Indirect branch with event check.
}

////////////////////////////////////////////////////
void R5900::Dynarec::OpcodeImpl::recBREAK()
{
	EE::Profiler.EmitOp(eeOpcode::BREAK);

	recCall(R5900::Interpreter::OpcodeImpl::BREAK);
	g_branch = 2; // Indirect branch with event check.
}

// Size is in dwords (4 bytes)
// 421 in the app: only the blocks with code in the range. Since the 216 ("Bloques largos") this went back from the range block by block with
// a limit that moved back with it, so with one long block in the buffer it never got to it: each call cleared every block of the game before
// the range (one call for each first access of the game to the hardware's registers, for each piece of code the game changed), and the game had
// to make them again: most of the slow seconds after a save state's load and many of the hitches of a new area.
void recClear(u32 addr, u32 size)
{
	if ((addr) >= maxrecmem || !(recLUT[(addr) >> 16] + (addr & ~0xFFFFUL)))
		return;
	addr = HWADDR(addr);

	s_forja_espera_tanda++; // 720 in the app
	const u32 removed = recBlocks.RemoveOver(addr, addr + size * 4, s_forja_longest_block,
		[](u32 startpc) { return PC_GETBLOCK(startpc) == s_pCurBlock; },
		[](u32 startpc) { PC_GETBLOCK(startpc)->SetFnptr((uptr)JITCompile); });
	g_forja_clear_calls.fetch_add(1, std::memory_order_relaxed);
	g_forja_clear_blocks.fetch_add(removed, std::memory_order_relaxed);
}


// Compilation 141: "Código al día". In this port every RAM block relies on its own check of the code it was made from (no page
// protection), and "Revisión rápida del código" ([Forja] RevisionRapida, g_ps4_skip_smc_checks) leaves that check out: then nothing
// notices when the game puts other code where translated code was, until the recompiler starts over. Until the 140 that happened often
// by accident: every change of the PS2 CPU (the video mode at each movie) reset it. With "CPU sin tirones" those resets stopped, and
// Need for Speed (2026-11-17, the 138) jumped to 0xeeeeeeee right after two movies without a reset. Two ways the code comes in, the two
// of a real PS2 (whose instruction cache has the same problem):
//  - the disc, through SIF0 (Sif0.cpp, WriteFifoToEE): the blocks under what was written are compared with the copy of the code they
//    were made from (recRAMCopy), and the ones that changed are made again (the same code read again costs nothing);
//  - the game's own stores, which a game must follow with FlushCache(2) (or 3) before running them: then every block is compared the
//    same way (at most one full pass every 100 ms).
// Only with RevisionRapida on: with the checks in the blocks, each block finds out by itself as before.
std::atomic<u32> g_forja_fresh_loads{0}, g_forja_fresh_load_blocks{0}, g_forja_fresh_flushes{0}, g_forja_fresh_scans{0};
std::atomic<u32> g_forja_fresh_flush_blocks{0}, g_forja_fresh_scan_us{0};

// 559 in the app, "Código suelto al día". A PS2 game that copies code itself must at least write the data cache back before it runs it:
// FlushCache(0). Asking for the instruction cache too (2) is what the manual says, but a game that leaves it out works on the console, whose
// 16 KB of instruction cache have long forgotten the old code. Need for Speed: Most Wanted does so with its banks of sounds, which bring code of
// their own (EA's AEMS): after a movie a bank took the place of another, the port ran the old bank's translation over the new one's data, and
// that went over the game's whole memory (2026-12-28, the 166: twice in the same place; the 130 and the 138 before).
// So FlushCache(0) counts too. Games call it hundreds of times a second, so only the "loose" blocks are compared then: the ones that are not the
// game's executable as it is on the disc. A few hundred in most games. A game whose whole code is loose (a packed executable) has tens of
// thousands: half a millisecond at once at most, 1 % of the time (with 20 ms saved up), and what is left goes on at the next refresh.
std::atomic<int> g_forja_loose_code{1}; // 0: as until the 558
std::atomic<u32> g_forja_loose_flushes{0}, g_forja_loose_scans{0}, g_forja_loose_changed{0}, g_forja_loose_us{0}, g_forja_loose_blocks{0}, g_forja_loose_late{0}, g_forja_loose_longest_us{0}, g_forja_loose_no_time{0};
struct ForjaElfPiece { u32 start; std::vector<u8> data; };
static std::vector<ForjaElfPiece> s_forja_elf; // what the executable brings from the disc
static std::vector<std::pair<u32, u32>> s_forja_loose; // startpc, instructions: in order
static std::vector<std::pair<u32, u32>> s_forja_loose_new; // the ones made since the last tidying
struct ForjaLooseRun { u32 start, bytes, first, count; }; // blocks with nothing between them: one comparison for all
static std::vector<ForjaLooseRun> s_forja_loose_runs;
static size_t s_forja_loose_at = 0; // the run where the last pass stopped
static bool s_forja_loose_untidy = false, s_forja_loose_pending = false, s_forja_full_pending = false;

// VMManager::UpdateELFInfo: a new executable (piece 0 empties the list).
void ForjaElfPieceLoaded(int piece, u32 start, const u8* data, u32 size)
{
	if (piece == 0)
		s_forja_elf.clear();
	if (size && start < Ps2MemSize::MainRam && size <= Ps2MemSize::MainRam - start)
		s_forja_elf.push_back({start, std::vector<u8>(data, data + size)});
}

// 570 in the app: only the new ones are sorted, and the list goes in step with the one of the blocks (both in the order of their address). Sorting
// it all and searching for each block took 8 to 10 ms at once with the 52,000 of Shadow of the Colossus.
static void ForjaTidyLoose()
{
	std::sort(s_forja_loose_new.begin(), s_forja_loose_new.end());
	static std::vector<std::pair<u32, u32>> both;
	both.resize(s_forja_loose.size() + s_forja_loose_new.size());
	std::merge(s_forja_loose.begin(), s_forja_loose.end(), s_forja_loose_new.begin(), s_forja_loose_new.end(), both.begin());
	s_forja_loose.swap(both);
	s_forja_loose_new.clear();
	const u32 next = s_forja_loose_at < s_forja_loose_runs.size() ? s_forja_loose_runs[s_forja_loose_at].start : 0; // 562: goes on from there
	s_forja_loose_runs.clear();
	u32 n = 0, before = 0xffffffffu;
	int at = 0;
	for (const auto [startpc, size] : s_forja_loose)
	{
		if (startpc == before)
			continue;
		before = startpc;
		const BASEBLOCKEX* b = recBlocks[at];
		for (int steps = 0; b && b->startpc < startpc; steps++)
		{
			if (steps == 8) // far: many of the disc's own in between
			{
				at = recBlocks.LastIndex(startpc);
				b = recBlocks[at];
				break;
			}
			b = recBlocks[++at];
		}
		if (!b || b->startpc != startpc)
			continue;
		const u32 end = startpc + b->size * 4;
		ForjaLooseRun* const run = s_forja_loose_runs.empty() ? nullptr : &s_forja_loose_runs.back();
		if (run && startpc <= run->start + run->bytes && run->bytes < 16384)
		{
			run->bytes = std::max(run->bytes, end - run->start);
			run->count++;
		}
		else
			s_forja_loose_runs.push_back({startpc, end - startpc, n, 1});
		s_forja_loose[n++] = {startpc, b->size};
	}
	s_forja_loose.resize(n);
	s_forja_loose_at = static_cast<size_t>(std::lower_bound(s_forja_loose_runs.begin(), s_forja_loose_runs.end(), next,
		[](const ForjaLooseRun& run, u32 at) { return run.start < at; }) - s_forja_loose_runs.begin());
	s_forja_loose_untidy = false;
}

static void ForjaForgetLoose()
{
	s_forja_loose.clear();
	s_forja_loose_new.clear();
	s_forja_loose_runs.clear();
	s_forja_loose_at = 0;
	s_forja_loose_untidy = s_forja_loose_pending = s_forja_full_pending = false;
}

// Each block made (recRecompile), once its code is in recRAMCopy. The BIOS's own (under 512 KB) is not the game's to change without telling.
static void ForjaNoteLoose(u32 startpc, u32 bytes)
{
	if (!g_ps4_skip_smc_checks || startpc < 0x80000 || startpc + bytes > Ps2MemSize::ExposedRam) // 626: MainRam's 32 MB, or the 128
		return;
	for (const ForjaElfPiece& e : s_forja_elf)
		if (startpc >= e.start && startpc + bytes <= e.start + e.data.size() && std::memcmp(&e.data[startpc - e.start], &recRAMCopy[startpc], bytes) == 0)
			return;
	s_forja_loose_new.emplace_back(startpc, bytes / 4);
}

static bool ForjaBlockChanged(const BASEBLOCKEX& b)
{
	if (b.size == 0 || b.startpc >= Ps2MemSize::ExposedRam || b.startpc + b.size * 4 > Ps2MemSize::ExposedRam)
		return false;
	const void* now = PSM(b.startpc);
	return now && std::memcmp(&recRAMCopy[b.startpc], now, b.size * 4) != 0;
}

// Compilation 143: by ranges. recClear checks every block left after each call, and Need for Speed's 378 changed blocks one by one took
// 82 ms (the 142, 2026-11-18); blocks less than 256 bytes apart are made again together (the few unchanged ones between them too).
static u32 ForjaRedoChanged(std::vector<std::pair<u32, u32>>& changed)
{
	std::sort(changed.begin(), changed.end());
	for (size_t i = 0; i < changed.size();)
	{
		const u32 start = changed[i].first;
		u32 end = start + changed[i].second * 4;
		size_t j = i + 1;
		while (j < changed.size() && changed[j].first <= end + 256)
		{
			end = std::max(end, changed[j].first + changed[j].second * 4);
			j++;
		}
		recClear(start, (end - start) / 4);
		i = j;
	}
	return static_cast<u32>(changed.size());
}

// The loose blocks (559), those whose code is another now made again. `again`: from where the last pass stopped, only what it left. False: some
// are left.
// 731 in the app: `must`, the game said "new code, I'm going to run it" (FlushCache 2 or 3): looked at whole whatever time it takes, and not paid from
// the 1 %. Jak X (report F-5E58, 2027-01-01) asks for it 254 times in its first seconds, links its code over the one of before, and with the 1 %
// spent 17 of its 539 notices weren't looked at until the next refresh: it ran the old block, jumped to 0x1c and stayed black for good.
static bool ForjaCheckLoose(bool again, bool must = false)
{
	// 562 in the app: the processor's own counter (1.594 GHz in every PS4), not the system's clock: God of War II gives over 10000 notices a second.
	constexpr double TICKS_PER_US = 1594.0;
	static u64 last = 0;
	static double saved_us = 20000.0;
	static size_t left = 0;
	const bool parejo = ForjaParejo::On(); // it has no clock
	const u64 start = __builtin_ia32_rdtsc();
	if (last != 0 && start > last)
		saved_us = std::min(20000.0, saved_us + static_cast<double>(start - last) * (0.01 / TICKS_PER_US));
	last = start;
	const bool now = saved_us > 0.0 || parejo || must;
	if (now && ((s_forja_loose_untidy && !must) || s_forja_loose_new.size() >= std::max<size_t>(128, s_forja_loose.size() / 16))) // 562: fewer for a long list
	{
		ForjaTidyLoose();
		again = false;
	}
	if (!again)
		left = s_forja_loose_runs.size();
	if (!now)
	{
		g_forja_loose_no_time.fetch_add(1, std::memory_order_relaxed);
		return left == 0 && s_forja_loose_new.empty();
	}
	static std::vector<std::pair<u32, u32>> changed;
	changed.clear();
	const auto look = [](const std::pair<u32, u32>& block) {
		if (std::memcmp(&recRAMCopy[block.first], eeMem->Main + block.first, block.second * 4) == 0)
			return;
		const BASEBLOCKEX* const b = recBlocks.Get(block.first);
		if (!b || b->startpc != block.first) // cleared already; the block made in its place noted itself
			s_forja_loose_untidy = true;
		else if (ForjaBlockChanged(*b))
			changed.emplace_back(b->startpc, b->size);
	};
	for (const auto& block : s_forja_loose_new)
		look(block);
	left = std::min(left, s_forja_loose_runs.size());
	for (u32 n = 1; left != 0; n++)
	{
		if (s_forja_loose_at >= s_forja_loose_runs.size())
			s_forja_loose_at = 0;
		const ForjaLooseRun& run = s_forja_loose_runs[s_forja_loose_at++];
		if (std::memcmp(&recRAMCopy[run.start], eeMem->Main + run.start, run.bytes) != 0)
			for (u32 i = 0; i < run.count; i++)
				look(s_forja_loose[run.first + i]);
		left--;
		if ((n & 63) == 0 && !parejo && !must && static_cast<double>(__builtin_ia32_rdtsc() - start) > 500.0 * TICKS_PER_US)
			break;
	}
	if (!changed.empty())
	{
		g_forja_loose_changed.fetch_add(ForjaRedoChanged(changed), std::memory_order_relaxed);
		s_forja_loose_untidy = true;
	}
	const double us = static_cast<double>(__builtin_ia32_rdtsc() - start) / TICKS_PER_US;
	if (!must)
		saved_us -= us;
	if (static_cast<u32>(us) > g_forja_loose_longest_us.load(std::memory_order_relaxed))
		g_forja_loose_longest_us.store(static_cast<u32>(us), std::memory_order_relaxed);
	static double fraction = 0.0;
	fraction += us;
	const u32 whole = static_cast<u32>(fraction);
	fraction -= whole;
	g_forja_loose_us.fetch_add(whole, std::memory_order_relaxed);
	g_forja_loose_scans.fetch_add(1, std::memory_order_relaxed);
	g_forja_loose_blocks.store(static_cast<u32>(s_forja_loose.size() + s_forja_loose_new.size()), std::memory_order_relaxed);
	return left == 0;
}

// Sif0.cpp: the disc wrote `bytes` at `addr` (a DMA address of the EE's RAM).
void ForjaCodeLoaded(u32 addr, u32 bytes)
{
	if (!g_ps4_skip_smc_checks || bytes < 4 || (addr & 0x80000000u) || addr >= maxrecmem)
		return;
	const u32 first = HWADDR(addr), last = first + bytes - 4;
	int idx = recBlocks.LastIndex(last);
	static std::vector<std::pair<u32, u32>> changed;
	changed.clear();
	for (BASEBLOCKEX* b; idx >= 0 && (b = recBlocks[idx]); idx--)
	{
		if (b->startpc + s_forja_longest_block <= first) // 421 in the app: a long block further back may reach it
			break;
		if (b->startpc + b->size * 4 > first && ForjaBlockChanged(*b))
			changed.emplace_back(b->startpc, b->size);
	}
	if (changed.empty())
		return;
	g_forja_fresh_loads.fetch_add(1, std::memory_order_relaxed);
	g_forja_fresh_load_blocks.fetch_add(ForjaRedoChanged(changed), std::memory_order_relaxed);
}

// R5900OpcodeImpl.cpp (SYSCALL) and the FlushCache below: the game asked to invalidate the instruction cache (op 2 or 3), or only wrote its data
// back (559, above).
void ForjaICacheFlushed(u32 op)
{
	if (!g_ps4_skip_smc_checks)
		return;
	const bool loose = g_forja_loose_code.load(std::memory_order_relaxed) != 0;
	if (op != 2 && op != 3)
	{
		if (!loose)
			return;
		g_forja_loose_flushes.fetch_add(1, std::memory_order_relaxed);
		s_forja_loose_pending = !ForjaCheckLoose(false);
		return;
	}
	g_forja_fresh_flushes.fetch_add(1, std::memory_order_relaxed);
	// 731 in the app: all of them at each of these notices, while it takes under 5 % of the time. Only one in 100 ms was looked at whole until now, and a
	// block of the game's own executable isn't in the loose ones: changed and run at once, the old one ran (60 times of 60 in the lab's bench).
	static auto last_scan = std::chrono::steady_clock::time_point{}, last_notice = last_scan;
	static double whole_us = 30000.0;
	const auto start = std::chrono::steady_clock::now();
	whole_us = std::min(30000.0, whole_us + std::chrono::duration<double, std::micro>(start - last_notice).count() * 0.05);
	last_notice = start;
	if (!ForjaParejo::On() && whole_us <= 0.0 && start - last_scan < std::chrono::milliseconds(100)) // 542: Parejo has no clock
	{
		if (loose) // 559: not forgotten: the loose ones now, all of them at a refresh from then on
		{
			s_forja_loose_pending = !ForjaCheckLoose(false, true);
			s_forja_full_pending = true;
		}
		return;
	}
	last_scan = start;
	s_forja_full_pending = s_forja_loose_pending = false;
	static std::vector<std::pair<u32, u32>> changed;
	changed.clear();
	for (int i = 0;; i++)
	{
		const BASEBLOCKEX* b = recBlocks[i];
		if (!b)
			break;
		if (ForjaBlockChanged(*b))
			changed.emplace_back(b->startpc, b->size);
	}
	const u32 redone = changed.empty() ? 0 : ForjaRedoChanged(changed);
	g_forja_fresh_scans.fetch_add(1, std::memory_order_relaxed);
	g_forja_fresh_flush_blocks.fetch_add(redone, std::memory_order_relaxed);
	const double us = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - start).count();
	whole_us -= us;
	g_forja_fresh_scan_us.fetch_add(static_cast<u32>(us), std::memory_order_relaxed);
}

#if defined(BANCO_JUEGO)
u32 ForjaStaleBlocks(u32* where, u32 most) // herramientas/banco_juego, viejo=1
{
	u32 n = 0;
	for (int i = 0; const BASEBLOCKEX* b = recBlocks[i]; i++)
		if (ForjaBlockChanged(*b))
		{
			if (n < most)
				where[n] = b->startpc;
			n++;
		}
	return n;
}
#endif
// Counters.cpp, each refresh: what there was no time for.
void ForjaFreshVsync()
{
	if (!g_ps4_skip_smc_checks || (!s_forja_loose_pending && !s_forja_full_pending))
		return;
	g_forja_loose_late.fetch_add(1, std::memory_order_relaxed);
	if (s_forja_full_pending)
	{
		g_forja_fresh_flushes.fetch_sub(1, std::memory_order_relaxed); // the same flush, counted already
		ForjaICacheFlushed(2);
	}
	else
		s_forja_loose_pending = !ForjaCheckLoose(true);
}

static void ForjaFlushCacheConst()
{
	ForjaICacheFlushed(cpuRegs.GPR.n.a0.UL[0]);
}

static int* s_pCode;


// 493 in the app, "Pila de retornos": the pieces of a call and of a return, written byte by byte where BaseBlocks::NotYet counts them.
static void ForjaWritePush(u32 ra)
{
	xWrite8(0x68); // push imm32
	xWrite32(ra);
}

static void ForjaWriteJump(const void* to)
{
	xWrite8(0xe9);
	const u8* const at = xGetPtr();
	xWrite32(static_cast<u32>(static_cast<const u8*>(to) - (at + 4)));
}

// What goes after the CALL: the callee's RET took its own address off, the ra pushed is left. 16 bytes (BaseBlocks::CALL_NOT_YET).
static void ForjaWriteReturn(u32 ra)
{
	xWrite8(0x59); // pop rcx
	xWrite8(0xe9);
	s32* const at = reinterpret_cast<s32*>(xGetPtr());
	xWrite32(0);
	recBlocks.Link(HWADDR(ra), at);
	xWrite8(0xb8); // mov eax, ra
	xWrite32(ra);
	ForjaWriteJump(DispatcherGo);
}

// After the block's cycles were added: the call to newpc, or its event test.
static void ForjaCallLink(u32 newpc, u32 ra)
{
	xForwardJNS8 event;
	ForjaWritePush(ra);
	xWrite8(0xe8);
	s32* const at = reinterpret_cast<s32*>(xGetPtr());
	xWrite32(0);
	recBlocks.Link(HWADDR(newpc), at);
	[[maybe_unused]] const u8* const after = xGetPtr();
	ForjaWriteReturn(ra);
	pxAssert(xGetPtr() - after == BaseBlocks::CALL_NOT_YET);
	event.SetTarget();
	xMOV(eax, newpc);
	xJMP(DispatcherTest);
}

// A return to edx, the flags of the counter in r11 against the event just set.
static void ForjaReturn()
{
	xJcc(Jcc_Unsigned, DispatcherRetEvent);
	xCMP(edx, ptr32[rsp + 8]);
	xJNE(DispatcherRetMiss);
	xRET();
}

// Branch to a runtime variable target
// pass the target in eax
void SetBranchReg()
{
	g_branch = 1;

	if (s_forja_return_stack && g_forja_is_return) // 493 in the app
	{
		xMOV(edx, eax);
		iFlushCall(FLUSH_EVERYTHING);
		ForjaCycleAdd(x86Emitter::r11);
		ForjaReturn();
		return;
	}
	if (g_forja_short_exits_active) // 423 in the app: the PC stays in edx (the flush only uses rax); the table's jump goes here
	{
		xMOV(edx, eax);
		xTEST(al, 3);
		xForwardJNZ32 unaligned;

		iFlushCall(FLUSH_EVERYTHING);
		ForjaCycleAdd(x86Emitter::r11);
		xForwardJump32 event(Jcc_Unsigned);
		xMOV(eax, edx);
		xSHR(eax, 16);
		xMOV(rcx, ptrNative[xComplexAddress(rcx, recLUT, rax * wordsize)]);
		if (s_forja_return_stack && g_forja_call_ra) // 493 in the app
		{
			ForjaWritePush(g_forja_call_ra);
			xWrite8(0xff); // call [rcx + rdx * 2]
			xWrite8(0x14);
			xWrite8(0x51);
			static_assert(wordsize / 4 == 2);
			ForjaWriteReturn(g_forja_call_ra);
		}
		else
		xJMP(ptrNative[rdx * (wordsize / 4) + rcx]);

		event.SetTarget();
		xMOV(ptr32[&cpuRegs.pc], edx);
		xJMP(DispatcherEvent);

		unaligned.SetTarget();
		xMOV(ptr32[&cpuRegs.pc], edx);
		g_cpuFlushedPC = true;
		xFastCall((const void*)recError, 1);
		return;
	}

	xMOV(ptr32[&cpuRegs.pc], eax);

	// Test for jump to unaligned, only needed for register branches
	//  since unaligned targets can't be encoded with imm
	xTEST(eax, 3);
	xForwardJNZ32 unaligned;

	iFlushCall(FLUSH_EVERYTHING);
	iBranchTest();

	unaligned.SetTarget();
	xFastCall((const void*)recError, 1);
}

void SetBranchImm(u32 imm)
{
	g_branch = 1;

	pxAssert(imm);

	// end the current block
	iFlushCall(FLUSH_EVERYTHING);
	if (!g_forja_short_exits_active) // 423 in the app: only on the exit's rare side
		xMOV(ptr32[&cpuRegs.pc], imm);
	iBranchTest(imm);
}

u8* recBeginThunk(u32 guest_pc)
{
	// if recPtr reached the mem limit reset whole mem
	if (recPtr >= recPtrEnd)
		eeRecNeedsReset = true;

	xSetTextPtr(R5900_TEXTPTR);
	xSetPtr(recPtr);
	recPtr = xGetAlignedCallTarget();

	x86Ptr = recPtr;
	if (g_forja_short_exits_active) // 423 in the app: the handler's call
	{
		s_forja_wrap_pc = guest_pc;
		g_cpuFlushedPC = false;
		xCallWrap = ForjaCallWrap;
	}
	return recPtr;
}

u8* recEndThunk()
{
	xCallWrap = nullptr;
	u8* block_end = x86Ptr;

	pxAssert(block_end < SysMemory::GetEERecEnd());
	recPtr = block_end;
	return block_end;
}

bool TrySwapDelaySlot(u32 rs, u32 rt, u32 rd, bool allow_loadstore)
{
#if 1
	if (g_recompilingDelaySlot)
		return false;

	const u32 opcode_encoded = *(u32*)PSM(pc);
	if (opcode_encoded == 0)
	{
		recompileNextInstruction(true, true);
		return true;
	}

	//std::string disasm;
	//disR5900Fasm(disasm, opcode_encoded, pc, false);

	const u32 opcode_rs = ((opcode_encoded >> 21) & 0x1F);
	const u32 opcode_rt = ((opcode_encoded >> 16) & 0x1F);
	const u32 opcode_rd = ((opcode_encoded >> 11) & 0x1F);

	switch (opcode_encoded >> 26)
	{
		case 8: // ADDI
		case 9: // ADDIU
		case 10: // SLTI
		case 11: // SLTIU
		case 12: // ANDIU
		case 13: // ORI
		case 14: // XORI
		case 24: // DADDI
		case 25: // DADDIU
		{
			if ((rs != 0 && rs == opcode_rt) || (rt != 0 && rt == opcode_rt) || (rd != 0 && (rd == opcode_rs || rd == opcode_rt)))
				goto is_unsafe;
		}
		break;

		case 26: // LDL
		case 27: // LDR
		case 30: // LQ
		case 31: // SQ
		case 32: // LB
		case 33: // LH
		case 34: // LWL
		case 35: // LW
		case 36: // LBU
		case 37: // LHU
		case 38: // LWR
		case 39: // LWU
		case 40: // SB
		case 41: // SH
		case 42: // SWL
		case 43: // SW
		case 44: // SDL
		case 45: // SDR
		case 46: // SWR
		case 55: // LD
		case 63: // SD
		{
			// We can't allow loadstore swaps for BC0x/BC2x, since they could affect the condition.
			if (!allow_loadstore || (rs != 0 && rs == opcode_rt) || (rt != 0 && rt == opcode_rt) || (rd != 0 && (rd == opcode_rs || rd == opcode_rt)))
				goto is_unsafe;
		}
		break;

		case 15: // LUI
		{
			if ((rs != 0 && rs == opcode_rt) || (rt != 0 && rt == opcode_rt) || (rd != 0 && rd == opcode_rt))
				goto is_unsafe;
		}
		break;

		case 49: // LWC1
		case 57: // SWC1
		case 54: // LQC2
		case 62: // SQC2
			// fprintf(stderr, "SWAPPING coprocessor load delay slot (block %08X) %08X %s\n", s_pCurBlockEx->startpc, pc, disasm.c_str());
			break;

		case 0: // SPECIAL
		{
			switch (opcode_encoded & 0x3F)
			{
				case 0: // SLL
				case 2: // SRL
				case 3: // SRA
				case 4: // SLLV
				case 6: // SRLV
				case 7: // SRAV
				case 10: // MOVZ
				case 11: // MOVN
				case 20: // DSLLV
				case 22: // DSRLV
				case 23: // DSRAV
				case 24: // MULT
				case 25: // MULTU
				case 32: // ADD
				case 33: // ADDU
				case 34: // SUB
				case 35: // SUBU
				case 36: // AND
				case 37: // OR
				case 38: // XOR
				case 39: // NOR
				case 42: // SLT
				case 43: // SLTU
				case 44: // DADD
				case 45: // DADDU
				case 46: // DSUB
				case 47: // DSUBU
				case 56: // DSLL
				case 58: // DSRL
				case 59: // DSRA
				case 60: // DSLL32
				case 62: // DSRL31
				case 64: // DSRA32
				{
					if ((rs != 0 && rs == opcode_rd) || (rt != 0 && rt == opcode_rd) || (rd != 0 && (rd == opcode_rs || rd == opcode_rt)))
						goto is_unsafe;
				}
				break;

				case 15: // SYNC
				case 26: // DIV
				case 27: // DIVU
					break;

				default:
					goto is_unsafe;
			}
		}
		break;

		case 16: // COP0
		{
			switch ((opcode_encoded >> 21) & 0x1F)
			{
				case 0: // MFC0
				case 2: // CFC0
				{
					if ((rs != 0 && rs == opcode_rt) || (rt != 0 && rt == opcode_rt) || (rd != 0 && rd == opcode_rt))
						goto is_unsafe;
				}
				break;

				case 4: // MTC0
				case 6: // CTC0
					break;

				case 16: // TLB (technically would be safe, but we don't use it anyway)
				default:
					goto is_unsafe;
			}
			break;
		}
		break;

		case 17: // COP1
		{
			switch ((opcode_encoded >> 21) & 0x1F)
			{
				case 0: // MFC1
				case 2: // CFC1
				{
					if ((rs != 0 && rs == opcode_rt) || (rt != 0 && rt == opcode_rt) || (rd != 0 && rd == opcode_rt))
						goto is_unsafe;
				}
				break;

				case 6: // CTC1. 505 in the app: before a BC1 it would give it the new C (upstream moves it, and C.F)
					goto is_unsafe;

				case 4: // MTC1
				case 16: // S
				{
					const u32 funct = (opcode_encoded & 0x3F);
					if (((opcode_encoded >> 21) & 0x1F) == 16 && (funct == 48 || funct == 50 || funct == 52 || funct == 54)) // C.F, C.EQ, C.LT, C.LE
					{
						// affects flags that we're comparing
						goto is_unsafe;
					}
				}
					[[fallthrough]];

				case 20: // W
				{
					// fprintf(stderr, "Swapping FPU delay slot (block %08X) %08X %s\n", s_pCurBlockEx->startpc, pc, disasm.c_str());
				}
				break;

				default:
					goto is_unsafe;
			}
		}
		break;

		case 18: // COP2
		{
			switch ((opcode_encoded >> 21) & 0x1F)
			{
				case 8: // BC2XX
					goto is_unsafe;

				case 1: // QMFC2
				case 2: // CFC2
				{
					if ((rs != 0 && rs == opcode_rt) || (rt != 0 && rt == opcode_rt) || (rd != 0 && rd == opcode_rt))
						goto is_unsafe;
				}
				break;

				default:
					break;
			}

			// fprintf(stderr, "Swapping COP2 delay slot (block %08X) %08X %s\n", s_pCurBlockEx->startpc, pc, disasm.c_str());
		}
		break;

		case 28: // MMI
		{
			switch (opcode_encoded & 0x3F)
			{
				case 8: // MMI0
				case 9: // MMI1
				case 10: // MMI2
				case 40: // MMI3
				case 41: // MMI3
				case 52: // PSLLH
				case 54: // PSRLH
				case 55: // LSRAH
				case 60: // PSLLW
				case 62: // PSRLW
				case 63: // PSRAW
				{
					if ((rs != 0 && rs == opcode_rd) || (rt != 0 && rt == opcode_rd) || (rd != 0 && rd == opcode_rd))
						goto is_unsafe;
				}
				break;

				default:
					goto is_unsafe;
			}
		}
		break;

		default:
			goto is_unsafe;
	}

	// fprintf(stderr, "Swapping delay slot %08X %s\n", pc, disasm.c_str());
	recompileNextInstruction(true, true);
	return true;

is_unsafe:
	// fprintf(stderr, "NOT SWAPPING delay slot %08X %s\n", pc, disasm.c_str());
	return false;
#else
	return false;
#endif
}

void SaveBranchState()
{
	s_savenBlockCycles = s_nBlockCycles;
	memcpy(s_saveConstRegs, g_cpuConstRegs, sizeof(g_cpuConstRegs));
	s_saveHasConstReg = g_cpuHasConstReg;
	s_saveFlushedConstReg = g_cpuFlushedConstReg;
	s_forja_sx_saved = s_forja_sx; // 425 in the app
	s_psaveInstInfo = g_pCurInstInfo;

	memcpy(s_saveXMMregs, xmmregs, sizeof(xmmregs));
}

void LoadBranchState()
{
	s_nBlockCycles = s_savenBlockCycles;

	memcpy(g_cpuConstRegs, s_saveConstRegs, sizeof(g_cpuConstRegs));
	g_cpuHasConstReg = s_saveHasConstReg;
	g_cpuFlushedConstReg = s_saveFlushedConstReg;
	s_forja_sx = s_forja_sx_saved; // 425 in the app
	s_forja_addr_rs = 0; // 494 in the app: the delay slot made on the other side left its base in rdi there, not here
	g_pCurInstInfo = s_psaveInstInfo;

	memcpy(xmmregs, s_saveXMMregs, sizeof(xmmregs));
}

// 216 in the app: the register caches at a kept branch, right after its jump. The taken side's exit frees them (SetBranchImm); on the
// side that goes on in the block the host registers still hold what they held at the jump, so the caches go back as they were there.
static _x86regs s_forja_trace_x86[iREGCNT_GPR];
static _xmmregs s_forja_trace_xmm[iREGCNT_XMM];
static u32 s_forja_trace_has_const = 0, s_forja_trace_flushed_const = 0; // 505 in the app

bool ForjaTraceKept(u32 bpc)
{
	return ForjaTraceAt(bpc) >= 0;
}

void ForjaTraceSnapshot(u32 bpc)
{
	if (ForjaTraceAt(bpc) < 0)
		return;
	memcpy(s_forja_trace_x86, x86regs, sizeof(x86regs));
	memcpy(s_forja_trace_xmm, xmmregs, sizeof(xmmregs));
	s_forja_trace_has_const = g_cpuHasConstReg;
	s_forja_trace_flushed_const = g_cpuFlushedConstReg;
}

// On the side that goes on, before its delay slot: the x86 cache back (the XMM one too when the delay slot was moved before the
// branch, as LoadBranchState did not run then).
void ForjaTraceRestore(u32 bpc, bool xmm_too)
{
	if (ForjaTraceAt(bpc) < 0)
		return;
	memcpy(x86regs, s_forja_trace_x86, sizeof(x86regs));
	if (xmm_too)
	{
		memcpy(xmmregs, s_forja_trace_xmm, sizeof(xmmregs));
		if (s_forja_trace_mode >= 4) // 505 in the app: the other side wrote the constants it had left and forgot them (their values stay)
		{
			g_cpuHasConstReg = s_forja_trace_has_const;
			g_cpuFlushedConstReg = s_forja_trace_flushed_const;
		}
	}
}

// After the delay slot of the branch at bpc, on the side that goes on at dest: true if this block goes on there (nothing is written;
// the caller leaves out its SetBranchImm). For a "b", the code it goes over is not made. The liveness table's pointer is set from the
// address (entry j before the instruction at startpc + 4 j): a delay slot moved before its branch leaves it one entry back, and a "b"
// skips the entries of the code it goes over.
bool ForjaTraceGoOn(u32 bpc, u32 dest)
{
	const int k = ForjaTraceAt(bpc);
	if (k < 0 || s_forja_trace_next[k] != dest)
		return false;
	g_pCurInstInfo = s_pInstCache + (dest - s_forja_trace_start) / 4;
	pc = dest;
	g_branch = 0;
	return true;
}

void iFlushCall(int flushtype)
{
	// Free registers that are not saved across function calls (x86-32 ABI):
	for (u32 i = 0; i < iREGCNT_GPR; i++)
	{
		if (!x86regs[i].inuse)
			continue;

		if (xRegisterBase::IsCallerSaved(i) ||
			((flushtype & FLUSH_FREE_VU0) && x86regs[i].type == X86TYPE_VIREG) ||
			((flushtype & FLUSH_FREE_NONTEMP_X86) && x86regs[i].type != X86TYPE_TEMP) ||
			((flushtype & FLUSH_FREE_TEMP_X86) && x86regs[i].type == X86TYPE_TEMP))
		{
			_freeX86reg(i);
		}
	}

	for (u32 i = 0; i < iREGCNT_XMM; i++)
	{
		if (!xmmregs[i].inuse)
			continue;

		if (xRegisterSSE::IsCallerSaved(i) ||
			(flushtype & FLUSH_FREE_XMM) ||
			((flushtype & FLUSH_FREE_VU0) && xmmregs[i].type == XMMTYPE_VFREG))
		{
			_freeXMMreg(i);
		}
	}

	if (flushtype & FLUSH_ALL_X86)
		_flushX86regs();

	if (flushtype & FLUSH_FLUSH_XMM)
		_flushXMMregs();

	if (flushtype & FLUSH_CONSTANT_REGS)
		_flushConstRegs(true);

	if ((flushtype & FLUSH_PC) && !g_cpuFlushedPC)
	{
		xMOV(ptr32[&cpuRegs.pc], pc);
		g_cpuFlushedPC = true;
	}

	if ((flushtype & FLUSH_CODE) && !g_cpuFlushedCode)
	{
		xMOV(ptr32[&cpuRegs.code], cpuRegs.code);
		g_cpuFlushedCode = true;
	}

#if 0
	if ((flushtype == FLUSH_CAUSE) && !g_maySignalException)
	{
		if (g_recompilingDelaySlot)
			xOR(ptr32[&cpuRegs.CP0.n.Cause], 1 << 31); // BD
		g_maySignalException = true;
	}
#endif
}

// Note: scaleblockcycles() scales s_nBlockCycles respective to the EECycleRate value for manipulating the cycles of current block recompiling.
// s_nBlockCycles is 3 bit fixed point.  Divide by 8 when done!
// Scaling blocks under 40 cycles seems to produce countless problem, so let's try to avoid them.

#define DEFAULT_SCALED_BLOCKS() (s_nBlockCycles >> 3)

// Forja SX2 (compilation 128): the same arithmetic for any block's cycles and rate, so "CPU sin tirones" can rewrite an add later.
static u32 ForjaScaledCycles(const u32 raw, const s8 cyclerate)
{
	const bool lowcycles = (raw <= 40);
	u32 scale_cycles = 0;

	if (cyclerate == 0 || lowcycles || cyclerate < -99 || cyclerate > 3)
		scale_cycles = raw >> 3;

	else if (cyclerate > 1)
		scale_cycles = raw >> (2 + cyclerate);

	else if (cyclerate == 1 && s_forja_ee_percent)
		scale_cycles = (raw * 100 + 4 * s_forja_ee_percent) / (8 * s_forja_ee_percent); // the nearest: a short block isn't sped up more than a long one

	else if (cyclerate == 1)
		scale_cycles = (raw >> 3) / 1.3f; // Adds a mild 30% increase in clockspeed for value 1.

	else if (cyclerate == -1) // the mildest value.
		// These values were manually tuned to yield mild speedup with high compatibility
		scale_cycles = (raw <= 80 || raw > 168 ? 5 : 7) * raw / 32;

	else
		scale_cycles = ((5 + (-2 * (cyclerate + 1))) * raw) >> 5;

	// Ensure block cycle count is never less than 1.
	return (scale_cycles < 1) ? 1 : scale_cycles;
}

static u32 scaleblockcycles_calculation()
{
	return ForjaScaledCycles(s_nBlockCycles, EmuConfig.Speedhacks.EECycleRate);
}

// Compilation 128: the cycle adds. A block of 40 cycles or less is never scaled, so its add stays as it was.
static void ForjaCycleNote(u8* imm, u32 raw)
{
	if (s_forja_cycle_sites.size() >= FORJA_CYCLE_SITES_MAX)
	{
		s_forja_cycle_overflow = true;
		return;
	}
	if (s_forja_cycle_sites.capacity() == 0)
		s_forja_cycle_sites.reserve(32768);
	s_forja_cycle_sites.push_back({imm, raw});
}

static void ForjaEmitCycleAdd(const xIndirect64orLess& mem, u32 raw, u32 scaled)
{
	if (!s_forja_cycle_patchable || raw <= 40)
	{
		xADD(mem, scaled);
		return;
	}
	xOpWrite(mem.GetPrefix16(), 0x81, G1Type_ADD, mem, 4); // add [mem], imm32 (never the 8-bit form)
	ForjaCycleNote(xGetPtr(), raw);
	xWrite32(scaled);
}

static void ForjaEmitCycleAdd(const xRegister64& reg, u32 raw, u32 scaled)
{
	if (!s_forja_cycle_patchable || raw <= 40)
	{
		xADD(reg, scaled);
		return;
	}
	if (g_forja_short_exits_active && (raw >> 3) <= FORJA_CYCLE_BYTE_MAX && scaled <= 127) // 423 in the app
	{
		xOpWrite(reg.GetPrefix16(), 0x83, G1Type_ADD, reg); // add reg, imm8
		ForjaCycleNote(xGetPtr(), raw | FORJA_CYCLE_BYTE);
		xWrite8(static_cast<u8>(scaled));
		return;
	}
	xOpWrite(reg.GetPrefix16(), 0x81, G1Type_ADD, reg); // add reg, imm32 (never the 8-bit form)
	ForjaCycleNote(xGetPtr(), raw);
	xWrite32(scaled);
}

static void ForjaCycleAdd(const xIndirect64orLess& mem)
{
	const u32 raw = s_nBlockCycles;
	ForjaEmitCycleAdd(mem, raw, scaleblockcycles());
}

static void ForjaCycleAdd(const xRegister64& reg)
{
	const u32 raw = s_nBlockCycles;
	ForjaEmitCycleAdd(reg, raw, scaleblockcycles());
}

void ForjaCycleAddClear(const xIndirect64orLess& mem)
{
	s_forja_block_cycle_written = true; // 215 in the app
	const u32 raw = s_nBlockCycles;
	const u32 scaled = scaleblockcycles_clear();
	ForjaEmitCycleAdd(mem, raw, scaled);
}

// 423 in the app: the block's cycles so far to the counter, wherever it is.
void ForjaCycleAddClearMem()
{
	if (!g_forja_short_exits_active)
	{
		ForjaCycleAddClear(ptr64[&cpuRegs.cycle]);
		return;
	}
	ForjaCycleAddClear(x86Emitter::r11);
}

void ForjaCycleAddClear(const xRegister64& reg)
{
	s_forja_block_cycle_written = true; // 215 in the app
	const u32 raw = s_nBlockCycles;
	const u32 scaled = scaleblockcycles_clear();
	ForjaEmitCycleAdd(reg, raw, scaled);
}

static ForjaMano::Codigo ForjaManoCodigo()
{
	return {eeMem->Main, [](u32 word) { return static_cast<u32>(R5900::GetInstruction(word).cycles) * (2u - ((cpuRegs.CP0.n.Config >> 18) & 1)); },
		[](u32 raw) { return ForjaScaledCycles(raw, EmuConfig.Speedhacks.EECycleRate); }};
}

// 522 in the app: what the hand functions cost at the new speed (ForjaManoTabla.h keeps it scaled). Up to the 521 only the blocks changed: in Bully,
// which starts at 100-130 % and goes up to 200-290 %, a hand function took more than twice the PS2's time it should until the next reset.
static void ForjaManoCostes()
{
	const ForjaMano::Codigo c = ForjaManoCodigo();
	for (u32 k = 0; k < s_forja_mano_n; k++)
	{
		ForjaMano::Datos d{s_forja_mano[k].d.pc};
		if (s_forja_mano[k].f->es(c, d.pc, d)) // else the code there is another one by now: its block is made again before it runs
			s_forja_mano[k].d = d;
	}
}

static void ForjaRepatchNow()
{
	const s8 rate = EmuConfig.Speedhacks.EECycleRate;
	const auto start = std::chrono::steady_clock::now();
	s_forja_ee_percent = g_forja_ee_percent.load(std::memory_order_relaxed); // 406 in the app: every scaled add is written again below
	s_forja_exactas_codigo++; // 600 in the app
	for (const ForjaCycleSite& site : s_forja_cycle_sites)
	{
		const u32 value = (site.raw & FORJA_CYCLE_PART) ? static_cast<u32>(ForjaRegionScaled(site.raw, rate)) : // 502 in the app
		                                                  ForjaScaledCycles(site.raw & ~FORJA_CYCLE_BYTE, rate);
		if (site.raw & FORJA_CYCLE_BYTE) // 423 in the app
			*site.imm = static_cast<u8>(value);
		else
			std::memcpy(site.imm, &value, sizeof(value));
	}
	ForjaManoCostes(); // 522 in the app
	const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
	Console.WriteLn("Forja SX2: CPU change without a recompiler reset: EE rate %d -> %d, %u cycle adds and %u hand functions rewritten in %.2f ms",
		s_forja_repatch_from, static_cast<int>(rate), static_cast<unsigned>(s_forja_cycle_sites.size()), s_forja_mano_n, ms);
}

// VMManager::CheckForCPUConfigChanges, when only EECycleRate changed: true when it was taken care of without a reset. The scaling
// left in a block by scaleblockcycles_clear is the same for every rate up to 1 (130 %), so only those are rewritten.
bool ForjaEERecRepatchCycleRate(int old_rate, int new_rate)
{
	if (!g_forja_cpu_seamless_active || s_forja_cycle_overflow || old_rate > 1 || new_rate > 1 || old_rate < -99 || new_rate < -99)
		return false;
	if (g_forja_short_exits_active && new_rate < Pcsx2Config::SpeedhackOptions::MIN_EE_CYCLE_RATE) // 423 in the app: the 8-bit adds go up to there
		return false;
	s_forja_repatch_from = old_rate;
	if (eeCpuExecuting)
	{
		// Outside the recompiled code: recExecute does it before going back in.
		s_forja_repatch_pending = true;
		recSafeExitExecution();
	}
	else
		ForjaRepatchNow();
	return true;
}

// 406 in the app: the per cent of EECycleRate = 1 changed and nothing else (main.cpp, UpdateEERateCan). False: not without a reset.
bool ForjaEERecRepatchPercent(u32 percent)
{
	g_forja_ee_percent.store(percent, std::memory_order_relaxed);
	return ForjaEERecRepatchCycleRate(EmuConfig.Speedhacks.EECycleRate, EmuConfig.Speedhacks.EECycleRate);
}

static u32 scaleblockcycles()
{
	const u32 scaled = scaleblockcycles_calculation();

#if 0 // Enable this to get some runtime statistics about the scaling result in practice
	static u32 scaled_overall = 0, unscaled_overall = 0;
	if (g_resetEeScalingStats)
	{
		scaled_overall = unscaled_overall = 0;
		g_resetEeScalingStats = false;
	}
	u32 unscaled = DEFAULT_SCALED_BLOCKS();
	if (!unscaled) unscaled = 1;

	scaled_overall += scaled;
	unscaled_overall += unscaled;
	float ratio = static_cast<float>(unscaled_overall) / scaled_overall;

	DevCon.WriteLn(L"Unscaled overall: %d,  scaled overall: %d,  relative EE clock speed: %d %%",
	               unscaled_overall, scaled_overall, static_cast<int>(100 * ratio));
#endif

	return scaled;
}

// 407 in the app: an instruction for ForjaEsperas.h, from where the EE's map has it now. Not in memory: 0xffffffff, which no wait has.
static u32 ForjaEsperaLee(u32 pc)
{
	using namespace vtlb_private;
	if (!vtlbdata.vmap)
		return 0xffffffffu;
	const VTLBVirtual mapping = vtlbdata.vmap[pc >> VTLB_PAGE_BITS];
	return mapping.isHandler(pc) ? 0xffffffffu : *reinterpret_cast<const u32*>(mapping.assumePtr(pc));
}

// A load of the round done again. RAM and scratchpad, and of the hardware the registers that change with an event: the DMAC's, INTC_STAT and
// INTC_MASK, the GIF's and the VIFs', as they are stored (no handler: nothing happens for having looked). Not the timers, which count while
// the loop goes round, nor the VUs' memory or the IOP's, which others write.
static bool ForjaEsperaCarga(u32 address, u32 bytes, u64& value)
{
	using namespace vtlb_private;
	const VTLBVirtual mapping = vtlbdata.vmap[address >> VTLB_PAGE_BITS];
	value = 0;
	if (!mapping.isHandler(address))
	{
		const uptr host = mapping.assumePtr(address);
		if (host - reinterpret_cast<uptr>(eeMem->Main) >= Ps2MemSize::ExposedRam && host - reinterpret_cast<uptr>(eeMem->Scratch) >= Ps2MemSize::Scratch)
			return false;
		std::memcpy(&value, reinterpret_cast<const void*>(host), bytes);
		return true;
	}
	const u32 phys = mapping.assumeHandlerGetPAddr(address);
	const bool dmac = phys >= 0x10008000u && phys < 0x1000e060u;
	const bool gif_vif = phys >= 0x10003000u && phys < 0x10004000u;
	if (bytes > 4 || !(dmac || gif_vif || phys == 0x1000f000u || phys == 0x1000f010u))
		return false;
	std::memcpy(&value, &psHu8(phys), bytes);
	return true;
}

// 535 in the app: a store of the round done again, of a function it calls. Only one that leaves RAM or the scratchpad as they are.
static bool ForjaEsperaGuarda(u32 address, u32 bytes, u64 value)
{
	using namespace vtlb_private;
	const VTLBVirtual mapping = vtlbdata.vmap[address >> VTLB_PAGE_BITS];
	if (mapping.isHandler(address))
		return false;
	const uptr host = mapping.assumePtr(address);
	if (host - reinterpret_cast<uptr>(eeMem->Main) >= Ps2MemSize::ExposedRam && host - reinterpret_cast<uptr>(eeMem->Scratch) >= Ps2MemSize::Scratch)
		return false;
	return std::memcmp(reinterpret_cast<const void*>(host), &value, bytes) == 0;
}

// 720 in the app, "Esperas recordadas": doing the round again cost some 3,500 instructions, and nearly all the rounds looked at are the one before
// (Black: 33,000 looks a second, one in 1,800 with another answer; a tenth of what its EE thread does). A round's answer comes from its code, the
// registers it starts with and what it reads: when it is "yes" that is kept, and the next look only compares the registers and reads the same
// addresses, by the same ways. Anything else, or any block made again since, and the round is done as before. One in 256 is done both ways: if the
// answers differ, the log says so and nothing is remembered any more. Same answers, so "Parejo" has it too. /data/ForjaSX2/vm-esperas-recuerdo-no: off.
struct ForjaEsperaVista
{
	const ForjaEsperas::Lugar* lugar; // null: nothing remembered
	u32 tanda, n;
	u64 gpr[32];
	struct { u64 valor; u32 dir; u16 bytes, guarda; } visto[12];
};
static ForjaEsperaVista s_forja_espera_vistas[8]; // by place; the EE's thread only
static int s_forja_espera_recuerda = -1;

static bool ForjaEsperaIgual(const ForjaEsperaVista& m, const ForjaEsperas::Lugar* lugar, const u64* gpr)
{
	if (m.lugar != lugar || m.tanda != s_forja_espera_tanda)
		return false;
	u64 otro = 0;
	for (u32 r = 0; r < 32; r++)
		otro |= m.gpr[r] ^ gpr[r];
	if (otro)
		return false;
	for (u32 i = 0; i < m.n; i++)
	{
		const auto& x = m.visto[i];
		u64 valor;
		if (x.guarda ? !ForjaEsperaGuarda(x.dir, x.bytes, x.valor) : (!ForjaEsperaCarga(x.dir, x.bytes, valor) || valor != x.valor))
			return false;
	}
	return true;
}

// The round done on a copy, and what it looked at.
static bool ForjaEsperaRepite(const ForjaEsperas::Bucle& loop, const ForjaEsperas::Lugar* lugar, const u64* gpr, ForjaEsperaVista& m)
{
	u32 n = 0;
	const auto apunta = [&m, &n](u32 dir, u32 bytes, u64 valor, bool guarda) {
		if (n < std::size(m.visto))
			m.visto[n] = {valor, dir, static_cast<u16>(bytes), static_cast<u16>(guarda)};
		n++;
	};
	m.lugar = nullptr;
	const bool si = ForjaEsperas::Repite(
		loop, gpr, ForjaEsperaLee,
		[&apunta](u32 dir, u32 bytes, u64& valor) {
			const bool da = ForjaEsperaCarga(dir, bytes, valor);
			apunta(dir, bytes, valor, false);
			return da;
		},
		[&apunta](u32 dir, u32 bytes, u64 valor) {
			apunta(dir, bytes, valor, true);
			return ForjaEsperaGuarda(dir, bytes, valor);
		});
	if (si && n <= std::size(m.visto))
	{
		std::memcpy(m.gpr, gpr, sizeof(m.gpr));
		m.n = n;
		m.tanda = s_forja_espera_tanda;
		m.lugar = lugar;
	}
	return si;
}

// The jump back of a wait: if one round more from here would leave everything as it is, the EE's time goes on to the next event, as the
// single-block wait loops do (s_nBlockFF); if not (what it waits for came, or this round has something to do), the game goes on as it is.
static void ForjaEsperaSigue(ForjaEsperas::Lugar* lugar)
{
	lugar->faltan = 0;
	if (cpuRegs.nextEventCycle <= cpuRegs.cycle)
		return;
	++g_forja_espera_vueltas;
	ForjaEsperas::Bucle loop;
	loop.inicio = lugar->inicio;
	loop.salto = lugar->salto;
	loop.n = (loop.salto - loop.inicio) / 4 + 2;
	u64 gpr[32];
	for (u32 r = 0; r < 32; r++)
		gpr[r] = cpuRegs.GPR.r[r].UD[0];
	if (s_forja_espera_recuerda < 0) // 720 in the app
		s_forja_espera_recuerda = !ForjaParejo::Marca("/data/ForjaSX2/vm-esperas-recuerdo-no");
	ForjaEsperaVista& vista = s_forja_espera_vistas[(lugar - s_forja_espera_lugares) & 7];
	bool si = s_forja_espera_recuerda > 0 && ForjaEsperaIgual(vista, lugar, gpr);
	if (!si)
		si = ForjaEsperaRepite(loop, lugar, gpr, vista);
	else if ((++g_forja_espera_recordadas & 255) == 0 && !ForjaEsperas::Repite(loop, gpr, ForjaEsperaLee, ForjaEsperaCarga, ForjaEsperaGuarda))
	{
		si = false;
		g_forja_espera_distintas++;
		s_forja_espera_recuerda = 0;
	}
	ForjaEsperas::Descanso(*lugar, si); // 535 in the app: the next look, after some rounds if this one was for nothing
	if (!si)
		return;
	g_forja_ee_saltados += cpuRegs.nextEventCycle - cpuRegs.cycle; // 491 in the app
	cpuRegs.cycle = cpuRegs.nextEventCycle;
	++g_forja_espera_saltos;
}

// 600 in the app: a load of a round done on a copy. RAM and scratchpad as they are; of the hardware, by the game's own way in (a round of the
// game reads it too), only what changes with an event and nothing else: not the timers, nor what moves the clock or counts the looks.
static bool ForjaExactaCarga(u32 address, u32 bytes, u64& value)
{
	using namespace vtlb_private;
	const VTLBVirtual mapping = vtlbdata.vmap[address >> VTLB_PAGE_BITS];
	value = 0;
	if (!mapping.isHandler(address))
	{
		const uptr host = mapping.assumePtr(address);
		if (host - reinterpret_cast<uptr>(eeMem->Main) >= Ps2MemSize::ExposedRam && host - reinterpret_cast<uptr>(eeMem->Scratch) >= Ps2MemSize::Scratch)
			return false;
		std::memcpy(&value, reinterpret_cast<const void*>(host), bytes);
		return true;
	}
	const u32 phys = mapping.assumeHandlerGetPAddr(address);
	if (phys != (address & 0x1fffffffu))
		return false;
	const bool dmac = phys >= 0x10008000u && phys < 0x1000e060u;
	const bool gif_vif = phys >= 0x10003000u && phys < 0x10004000u;
	const bool intc = phys == 0x1000f010u || (phys == 0x1000f000u && !EmuConfig.Speedhacks.IntcStat); // with it, a look moves the clock (IntCHackCheck)
	const bool gs = phys >= 0x12001000u && phys < 0x12002000u; // CSR and SIGLBLID, for all of them
	if (!(dmac || gif_vif || intc || gs) || (gif_vif && CHECK_OPHFLAGHACK) || (dmac && phys >= 0x1000d000u && g_forja_spr_pend) || (gs && ForjaParejo::On()))
		return false;
	switch (bytes)
	{
		case 1: value = vtlb_memRead<mem8_t>(address); return true;
		case 2: value = vtlb_memRead<mem16_t>(address); return true;
		case 4: value = vtlb_memRead<mem32_t>(address); return true;
		default: value = vtlb_memRead<mem64_t>(address); return true;
	}
}

static u8* ForjaExactaRam(u32 address)
{
	using namespace vtlb_private;
	const VTLBVirtual mapping = vtlbdata.vmap[address >> VTLB_PAGE_BITS];
	if (mapping.isHandler(address))
		return nullptr;
	const uptr host = mapping.assumePtr(address);
	if (host - reinterpret_cast<uptr>(eeMem->Main) >= Ps2MemSize::ExposedRam && host - reinterpret_cast<uptr>(eeMem->Scratch) >= Ps2MemSize::Scratch)
		return nullptr;
	return reinterpret_cast<u8*>(host);
}

// The arrival at a jump back, the block's cycles already added and the registers in memory. The rounds that end before the next event and are
// known one by one are left out: the clock goes on by what they take, and what they count, by as many; the game does the last one.
static void ForjaExactaSigue(ForjaEsperasExactas::Lugar* l)
{
	using namespace ForjaEsperasExactas;
	l->faltan = l->cortas;
	const s64 quedan = static_cast<s64>(cpuRegs.nextEventCycle - cpuRegs.cycle) - 1; // up to there there's no event
	const u64 eventos = g_orbis_ee_evtests.load(std::memory_order_relaxed);
	const bool medida = l->ciclos != 0 && l->codigo == s_forja_exactas_codigo;
	if (quedan <= 0)
		return;
	if (medida && quedan < static_cast<s64>(l->ciclos * 4)) // running them costs less than looking; always so (a movie's events), less and less often
	{
		l->cortas = std::min(l->cortas + 1, 48);
		l->faltan = static_cast<int32_t>(static_cast<u64>(quedan) / l->ciclos) + l->cortas;
		return;
	}
	l->faltan = l->cortas = 0;
	// The VU1's thread at work: its FINISH and SIGNAL come when it ends, by the real clock. The PS2's doesn't go ahead of it faster than up to now;
	// 707 in the app: when it is late, it goes up to it. But not in a game that lives by those notices (one in the last 10 seconds of the PS2's): its
	// wait may be for a flag that the notice's handler sets, and that one would come after the vsync. Nor in a wait that looks at the hardware.
	const bool ocupado = THREAD_VU1 && !vu1Thread.IsDone();
	s64 hasta = quedan;
	if (ocupado)
	{
		if (!g_forja_exactas_vu1.load(std::memory_order_relaxed) || ForjaParejo::On() || (l->mascara && l->aparatos) || cpuRegs.cycle - g_forja_vu1_aviso < PS2CLK * 10ull)
			hasta = 0;
		else if (l->cuenta != 0) // it was seen to count something, or to look at the hardware
		{
			l->cuenta--;
			hasta = 0;
		}
		else
			hasta = std::min(quedan, ForjaAtraso(cpuRegs.cycle));
		if (hasta <= (medida ? static_cast<s64>(l->ciclos * 4) : 0))
		{
			++g_forja_exactas_vu1_no;
			l->faltan = 31;
			return;
		}
	}
	const auto descansa = [l](int32_t tope) { // like the 535's rests
		l->castigo = std::min(l->castigo * 2 + 1, tope);
		l->faltan = l->castigo;
		l->eventos = 0;
	};
	++g_forja_exactas_miradas;
	if (medida && l->mascara)
	{
		u32 i = 0, m = l->mascara;
		for (; m && cpuRegs.GPR.r[__builtin_ctz(m)].UD[0] == l->regs[i]; m &= m - 1)
			i++;
		bool igual = m == 0;
		for (u32 k = 0; igual && k < l->nl; k++)
		{
			u64 v;
			igual = ForjaExactaCarga(l->l[k].dir, l->l[k].bytes, v) && v == l->l[k].v;
		}
		if (igual)
		{
			const u64 n = static_cast<u64>(hasta) / l->ciclos;
			cpuRegs.cycle += n * l->ciclos;
			g_forja_exactas_vu1_saltos += ocupado;
			g_forja_exactas_vu1_ciclos += ocupado ? n * l->ciclos : 0;
			g_forja_exactas_ciclos += n * l->ciclos;
			++g_forja_exactas_saltos;
			g_forja_exactas_vueltas += n;
			return;
		}
	}
	static Vuelta t;
	u64 bajo[32], alto[32];
	for (u32 r = 0; r < 32; r++)
	{
		bajo[r] = cpuRegs.GPR.r[r].UD[0];
		alto[r] = cpuRegs.GPR.r[r].UD[1];
	}
	if (!Verifica(l->inicio, l->salto, l->n, bajo, alto, t, l->pista, ForjaEsperaLee, ForjaExactaCarga, [](u32 dir) { return reinterpret_cast<u64>(ForjaExactaRam(dir)); }))
	{
		descansa(1023);
		return;
	}
	if (!medida || l->camino != t.camino)
	{
		// Its cycles: from the last arrival to this one, if that round was one of these and nothing else happened in it.
		const bool vale = l->eventos == eventos && l->codigo_desde == s_forja_exactas_codigo && l->camino_desde == t.camino && cpuRegs.cycle > l->desde &&
			l->huella_desde == Huella(t, bajo, false);
		if (!vale && l->eventos != 0) // an event in between, or another way: again some rounds later
		{
			descansa(255);
			return;
		}
		if (!vale)
		{
			l->eventos = eventos;
			l->codigo_desde = s_forja_exactas_codigo;
			l->camino_desde = t.camino;
			l->desde = cpuRegs.cycle;
			l->huella_desde = Huella(t, bajo, true);
			return;
		}
		l->ciclos = cpuRegs.cycle - l->desde;
		l->codigo = s_forja_exactas_codigo;
		l->camino = t.camino;
		l->mascara = 0;
	}
	l->castigo = 0;
	l->eventos = 0;
	bool quieta = true;
	for (u32 r = 1; r < 32; r++)
		quieta &= t.d[r] == 0;
	for (u32 i = 0; i < t.nc; i++)
		quieta &= t.c[i].d0 == 0;
	const u64 n = std::min<u64>(static_cast<u64>(hasta) / l->ciclos, static_cast<u64>(t.tope));
	l->mascara = 0;
	bool aparatos = t.nl > kLecturas;
	for (u32 k = 0; k < t.nl && !aparatos; k++)
		aparatos = vtlb_private::vtlbdata.vmap[t.l[k].dir >> vtlb_private::VTLB_PAGE_BITS].isHandler(t.l[k].dir);
	if (ocupado && (!quieta || aparatos))
	{
		l->cuenta = 64;
		l->faltan = 31;
		return;
	}
	if (quieta)
	{
		const u32 m = t.leidos | t.escritos;
		if (m && !t.altos && t.nc == 0 && t.nl <= kLecturas && __builtin_popcount(m) <= static_cast<int>(kRegs))
		{
			l->mascara = m;
			l->aparatos = aparatos;
			l->nl = t.nl;
			u32 i = 0;
			for (u32 k = m; k; k &= k - 1)
				l->regs[i++] = bajo[__builtin_ctz(k)];
			for (u32 k = 0; k < t.nl; k++)
				l->l[k] = {t.l[k].dir, t.l[k].bytes, t.l[k].v};
		}
	}
	else if (n)
	{
		for (u32 r = 1; r < 32; r++)
			if (t.d[r])
				cpuRegs.GPR.r[r].UD[0] = bajo[r] + n * static_cast<u64>(t.d[r]);
		for (u32 i = 0; i < t.nc; i++)
			if (t.c[i].d0)
			{
				const u64 v = t.c[i].v0 + n * static_cast<u64>(t.c[i].d0);
				std::memcpy(ForjaExactaRam(t.c[i].dir), &v, t.c[i].bytes);
			}
	}
	if (!n)
		return;
	cpuRegs.cycle += n * l->ciclos;
	g_forja_exactas_vu1_saltos += ocupado;
	g_forja_exactas_vu1_ciclos += ocupado ? n * l->ciclos : 0;
	g_forja_exactas_ciclos += n * l->ciclos;
	++g_forja_exactas_saltos;
	g_forja_exactas_vueltas += n;
}

// The place of a jump back that may be a wait's, the same one when it is translated again. Null: it can't be, or there is no room left.
static ForjaEsperasExactas::Lugar* ForjaExactaLugar(u32 inicio, u32 salto)
{
	if (!ForjaEsperasExactas::Puede(inicio, salto, ForjaEsperaLee))
		return nullptr;
	u32 k = 0;
	while (k < s_forja_exacta_usados && (s_forja_exacta_lugares[k].salto != salto || s_forja_exacta_lugares[k].inicio != inicio))
		k++;
	if (k >= std::size(s_forja_exacta_lugares))
		return nullptr;
	s_forja_exacta_usados = std::max(s_forja_exacta_usados, k + 1);
	ForjaEsperasExactas::Lugar* const l = &s_forja_exacta_lugares[k];
	*l = {};
	l->inicio = inicio;
	l->salto = salto;
	l->n = (salto - inicio) / 4 + 2;
	return l;
}

// The place for this exit of the block: its last jump, or a branch a long block goes on past, when it goes back to before the block.
static ForjaEsperasExactas::Lugar* ForjaExactaDe(u32 newpc)
{
	if (!s_forja_exactas_active || newpc == 0xffffffffu)
		return nullptr;
	if (newpc == s_branchTo)
		return s_forja_exacta_lugar;
	const u32 bpc = g_forja_salto_pc;
	if (newpc >= s_forja_trace_start || bpc < s_forja_trace_start || ForjaTraceAt(bpc) < 0 || ForjaEsperasExactas::Destino(bpc, ForjaEsperaLee(bpc)) != newpc)
		return nullptr;
	return ForjaExactaLugar(newpc, bpc);
}

static void PS4FastForwardMultiBlockWait(u32 config)
{
	const u32 counter_reg = config & 31;
	const u32 limit_reg = (config >> 5) & 31;
	const u32 loop_cycles = config >> 10;
	if (loop_cycles == 0 || cpuRegs.nextEventCycle <= cpuRegs.cycle)
		return;

	const u64 counter = cpuRegs.GPR.r[counter_reg].UD[0];
	const u64 limit = cpuRegs.GPR.r[limit_reg].UD[0];
	if (counter > limit)
		return;

	const u64 event_iterations = (cpuRegs.nextEventCycle - cpuRegs.cycle) / loop_cycles;
	const u64 timeout_iterations = limit - counter + 1;
	const u64 iterations = std::min(event_iterations, timeout_iterations);
	if (iterations == 0)
		return;

	// (AI-assisted) The recognized loop increments its timeout counter once per
	// MMIO poll. Preserve that guest-visible state while advancing to the event
	// which can complete the DMA. This needs proper testing on other games.
	cpuRegs.GPR.r[counter_reg].UD[0] = counter + iterations;
	cpuRegs.cycle += iterations * loop_cycles;
	g_forja_ee_saltados += iterations * loop_cycles; // 491 in the app
	++g_ps4_multiblock_wait_runs;
	g_ps4_multiblock_wait_iterations += iterations;
}

#if defined(PCSX2_PS4_VM_BOOT)
static bool PS4ResolveCopyRAM(u32 address, u32 length, u8** pointer, bool* scratch)
{
	using namespace vtlb_private;
	if (!vtlbdata.vmap || length > VTLB_PAGE_SIZE - (address & VTLB_PAGE_MASK))
		return false;

	const VTLBVirtual mapping = vtlbdata.vmap[address >> VTLB_PAGE_BITS];
	if (mapping.isHandler(address))
		return false;

	// (AI-assisted) Consult the current virtual mapping, including scratchpad
	// and RAM aliases. A direct pointer alone does not imply writable RAM (ROM).
	const uptr host = mapping.assumePtr(address);
	const auto inside = [host, length](const u8* base, u32 size) {
		const uptr offset = host - reinterpret_cast<uptr>(base);
		return offset < size && length <= size - offset;
	};
	*scratch = inside(eeMem->Scratch, Ps2MemSize::Scratch);
	if (!*scratch && !inside(eeMem->Main, Ps2MemSize::ExposedRam))
		return false;
	*pointer = reinterpret_cast<u8*>(host);
	return true;
}

// 437 in the app: the key of a name (ForjaFunciones.h), called at the start of that function's block. 0: nothing done, the game's code goes on.
// The registers that the function's caller may look at are left as the game's code leaves them; its own frame, below the stack, isn't written.
static u32 ForjaNameKey(u32 which)
{
	const ForjaFunciones::Clave& key = s_forja_keys[which];
	const u32 from = cpuRegs.GPR.n.a0.UL[0];
	const u32 to = key.destino;
	const u32 room = std::min({256u, 4096u - (from & 4095u), 4096u - (to & 4095u)});
	u8* source;
	u8* buffer;
	u8* kinds;
	bool scratch;
	ForjaFunciones::ClaveSale out;
	if ((cpuRegs.GPR.n.ra.UL[0] & 3) || (from - to + 256u) < 512u || !PS4ResolveCopyRAM(from, room, &source, &scratch) ||
		!PS4ResolveCopyRAM(to, room, &buffer, &scratch) || scratch || !PS4ResolveCopyRAM(key.tabla - 128, 256, &kinds, &scratch) ||
		!ForjaFunciones::HazClave(source, buffer, kinds + 128, room, out))
	{
		g_forja_hand_left.store(g_forja_hand_left.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
		return 0;
	}
	cpuRegs.GPR.n.v0.UD[0] = out.clave & 0x7fffffffu;
	cpuRegs.GPR.n.v1.SD[0] = static_cast<s32>(out.n ? out.antes : to + 1);
	cpuRegs.GPR.n.a0.SD[0] = static_cast<s32>(to + out.n);
	cpuRegs.GPR.n.a1.SD[0] = static_cast<s32>(out.clave);
	cpuRegs.GPR.n.a3.SD[0] = static_cast<s32>(to);
	cpuRegs.cycle += ForjaScaledCycles(key.raw_fijo + key.raw_letra * out.n, EmuConfig.Speedhacks.EECycleRate);
	g_forja_hand_calls.store(g_forja_hand_calls.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
	return 1;
}

static int ForjaIsNameKey(u32 startpc) // which, or -1
{
	if (!s_forja_hand_functions || (startpc & 0xf0000000u) || startpc >= Ps2MemSize::MainRam - 64)
		return -1;
	u32 n = 0;
	while (n < s_forja_keys_n && s_forja_keys_pc[n] != startpc)
		n++;
	if (n == std::size(s_forja_keys))
		return -1;
	const auto code = [](u32 address, int words) {
		return address < Ps2MemSize::MainRam - words * 4u ? reinterpret_cast<const u32*>(PSM(address)) : nullptr;
	};
	const u32 issue = 2 - ((cpuRegs.CP0.n.Config >> 18) & 1); // as recompileNextInstruction counts
	const auto cost = [issue](u32 word) { return static_cast<u32>(R5900::GetInstruction(word).cycles) * issue; };
	ForjaFunciones::Clave key;
	if (!ForjaFunciones::EsClave(startpc, code, cost, key))
		return -1;
	s_forja_keys[n] = key;
	s_forja_keys_pc[n] = startpc;
	s_forja_keys_n = std::max(s_forja_keys_n, n + 1);
	return static_cast<int>(n);
}

// 507 in the app: a function of ForjaManoTabla.h, called at the start of its first block. What it returns: ForjaMano::Funcion::haz.
static u32 ForjaManoHaz(u32 which)
{
	const auto& mine = s_forja_mano[which];
	if (cpuRegs.GPR.n.ra.UL[0] & 3)
		return 0;
	u32 share = g_forja_hand_cost.load(std::memory_order_relaxed); // 529 in the app
	if (share < 100)
	{
		const u32 percent = EmuConfig.Speedhacks.EECycleRate == 1 ? std::min(g_forja_ee_percent.load(std::memory_order_relaxed), 300u) : 0;
		share = percent <= 200 ? 100 : 100 - (percent - 200) * (100 - std::max(share, 5u)) / 100;
	}
	const s64 free_cycles = static_cast<s64>(cpuRegs.nextEventCycle - cpuRegs.cycle);
	ForjaMano::Maquina m{reinterpret_cast<uint64_t(*)[2]>(cpuRegs.GPR.r), reinterpret_cast<uint32_t*>(fpuRegs.fpr), eeMem->Main, eeMem->Scratch,
		share == 100 ? free_cycles : free_cycles * 100 / static_cast<s64>(share)};
	const u32 to = mine.f->haz(m, mine.d);
	if (to)
	{
		const u32 charged = std::max(share == 100 ? m.ciclos : static_cast<u32>(static_cast<u64>(m.ciclos) * share / 100), 1u);
		cpuRegs.cycle += charged;
		g_forja_mano_cycles[0] += m.ciclos;
		g_forja_mano_cycles[1] += charged;
		g_forja_mano_calls[mine.cual]++;
	}
	else
		g_forja_mano_left[mine.cual]++;
	return to;
}

bool ForjaManoCuenta(char* text, size_t size)
{
	static u32 calls[ForjaMano::MAX_FUNCIONES] = {}, left[ForjaMano::MAX_FUNCIONES] = {};
	size_t n = 0;
	text[0] = 0;
	for (u32 k = 0; k < std::size(ForjaMano::FUNCIONES); k++)
	{
		const u32 c = g_forja_mano_calls[k], l = g_forja_mano_left[k];
		if (n < size && (c != calls[k] || l != left[k]))
			n += static_cast<size_t>(std::snprintf(text + n, size - n, " %s %u+%u;", ForjaMano::FUNCIONES[k].nombre, c - calls[k], l - left[k]));
		calls[k] = c;
		left[k] = l;
	}
	return n != 0;
}

// The block at startpc is the start of one of them: which, for ForjaManoHaz. -1: it isn't.
static int ForjaManoBusca(u32 startpc)
{
	if (!s_forja_mano_which || (startpc & 0xf0000000u) || startpc >= Ps2MemSize::MainRam - 64)
		return -1;
	const u32* const code = reinterpret_cast<const u32*>(PSM(startpc));
	for (u32 k = 0; k < std::size(ForjaMano::FUNCIONES); k++)
	{
		const ForjaMano::Funcion& f = ForjaMano::FUNCIONES[k];
		if (code[0] != f.primera || code[1] != f.segunda || !(f.familia & s_forja_mano_which) || (f.coma && (CHECK_FPU_FULL || !g_forja_fpu_chop)))
			continue;
		const ForjaMano::Codigo c = ForjaManoCodigo();
		u32 n = 0; // made again: the same place
		while (n < s_forja_mano_n && s_forja_mano[n].d.pc != startpc)
			n++;
		if (n == std::size(s_forja_mano))
			return -1;
		ForjaMano::Datos d{startpc};
		if (!f.es(c, startpc, d))
			continue;
		s_forja_mano[n].f = &f;
		s_forja_mano[n].cual = k;
		s_forja_mano[n].d = d;
		s_forja_mano_n = std::max(s_forja_mano_n, n + 1);
		return static_cast<int>(n);
	}
	return -1;
}

// 660 in the app: a cheat or a patch (Patch.cpp) wrote another thing at addr. With "Revisión rápida" nothing else would know, and the game went
// on with the translation of the code that was there: Bully's "Infinite Health" was on, in the memory, and did nothing.
void ForjaPatchWrote(u32 addr, u32 bytes)
{
	const u32 first = addr & 0x1ffffffcu, last = (addr & 0x1fffffffu) + bytes;
	if (last > Ps2MemSize::ExposedRam)
		return;
	ForjaCodeLoaded(first, (last - first + 3) & ~3u);
	const ForjaMano::Codigo c = ForjaManoCodigo();
	for (u32 k = 0; k < s_forja_mano_n; k++) // a hand-written function starts at its first block, and what changed may be further on
	{
		const u32 pc = s_forja_mano[k].d.pc;
		if (last <= pc || first >= pc + 0x4000)
			continue;
		ForjaMano::Datos d{pc};
		if (!s_forja_mano[k].f->es(c, pc, d))
			recClear(pc, 1);
	}
}

// 660 in the app: the word the game's disc has at addr, if the game has run it as code: what a cheat turned off leaves there.
bool ForjaCodeOnDisc(u32 addr, u32* word)
{
	addr &= 0x1ffffffcu;
	if (addr >= Ps2MemSize::ExposedRam)
		return false;
	bool code = false;
	int idx = recBlocks.LastIndex(addr);
	for (const BASEBLOCKEX* b; !code && idx >= 0 && (b = recBlocks[idx]) && b->startpc + s_forja_longest_block > addr; idx--)
		code = b->startpc <= addr && b->startpc + b->size * 4 > addr;
	if (!code)
		return false;
	for (const ForjaElfPiece& e : s_forja_elf)
		if (addr >= e.start && addr - e.start + 4 <= e.data.size())
		{
			std::memcpy(word, &e.data[addr - e.start], 4);
			return true;
		}
	return false;
}

static u32 PS4FastByteCopyLoop(u32 config)
{
	const u32 value_reg = config & 31;
	const u32 count_reg = (config >> 5) & 31;
	const u32 source_reg = (config >> 10) & 31;
	const u32 destination_reg = (config >> 15) & 31;
	const u32 limit_reg = (config >> 20) & 31;
	const u32 loop_cycles = config >> 25;
	const u32 start_pc = cpuRegs.pc;
	const u32 source_address = cpuRegs.GPR.r[source_reg].UL[0];
	const u32 destination_address = cpuRegs.GPR.r[destination_reg].UL[0];
	const u32 count = cpuRegs.GPR.r[count_reg].UL[0];
	const s64 limit = cpuRegs.GPR.r[limit_reg].SD[0];

	// (AI-assisted) ADDIU sign-extends 32 bits, whereas BNE compares 64 bits.
	// Declining must leave every guest register, memory byte and cycle unchanged.
	if (limit != static_cast<s32>(limit) || loop_cycles == 0)
	{
		++g_ps4_bytecopy_state;
		return 0;
	}
	if (cpuRegs.nextEventCycle <= cpuRegs.cycle)
	{
		++g_ps4_bytecopy_deadline;
		return 0;
	}

	const u32 iterations_to_limit = count - static_cast<u32>(limit);
	u64 iterations = iterations_to_limit != 0 ? iterations_to_limit : (1ULL << 32);
	const u64 cycles_until_event = cpuRegs.nextEventCycle - cpuRegs.cycle;
	// Events are checked after a whole guest loop, just as in iBranchTest().
	const u64 event_iterations = cycles_until_event / loop_cycles + (cycles_until_event % loop_cycles != 0);
	// (AI-assisted) Execute even the final one to seven guest iterations in
	// this helper. The event check below still runs after the complete batch,
	// matching the normal branch path; declining these short budgets forced a
	// C++ call followed by one native guest iteration for every byte.
	if (event_iterations == 0)
	{
		++g_ps4_bytecopy_deadline;
		return 0;
	}
	iterations = std::min(iterations, event_iterations);
	// (AI-assisted) v0.86: clamp to first-page tail; the emitter re-enters
	// the helper on the next event if more remains. Previous logic already
	// bounded by page tail; keep that but also allow vectorized memcpy for
	// non-overlapping ranges up to 256 below. Needs proper testing.
	iterations = std::min<u64>(iterations, vtlb_private::VTLB_PAGE_SIZE - (source_address & vtlb_private::VTLB_PAGE_MASK));
	iterations = std::min<u64>(iterations, vtlb_private::VTLB_PAGE_SIZE - (destination_address & vtlb_private::VTLB_PAGE_MASK));
	if (iterations == 0)
	{
		++g_ps4_bytecopy_short;
		return 0;
	}

	u8* source = nullptr;
	u8* destination = nullptr;
	bool source_scratch = false;
	bool destination_scratch = false;
	if (!PS4ResolveCopyRAM(source_address, static_cast<u32>(iterations), &source, &source_scratch) ||
		!PS4ResolveCopyRAM(destination_address, static_cast<u32>(iterations), &destination, &destination_scratch))
	{
		++g_ps4_bytecopy_mapping;
		g_ps4_bytecopy_last_source = source_address;
		g_ps4_bytecopy_last_destination = destination_address;
		return 0;
	}

	// (AI-assisted) Fast path for small non-overlapping copies: use memcpy which
	// the compiler vectorizes. Preserves overlapping semantics via byte loop fallback.
	// v0.87: raise to 512 to batch larger contiguous RAM copies in one fused run.
	// Needs proper testing on the PS4.
	const bool non_overlapping = (source + iterations <= destination) || (destination + iterations <= source);
	if (!source_scratch && !destination_scratch && non_overlapping && iterations <= 512)
	{
		memcpy(destination, source, static_cast<size_t>(iterations));
		u8 value = source[iterations - 1];

		const u32 next_source = source_address + static_cast<u32>(iterations);
		const u32 next_destination = destination_address + static_cast<u32>(iterations);
		const u32 next_count = count - static_cast<u32>(iterations);
		cpuRegs.GPR.r[value_reg].UD[0] = value;
		cpuRegs.GPR.r[source_reg].SD[0] = static_cast<s32>(next_source);
		cpuRegs.GPR.r[destination_reg].SD[0] = static_cast<s32>(next_destination);
		cpuRegs.GPR.r[count_reg].SD[0] = static_cast<s32>(next_count);
		cpuRegs.cycle += iterations * loop_cycles;
		cpuRegs.pc = (static_cast<s64>(static_cast<s32>(next_count)) == limit) ? (start_pc + 24) : start_pc;
		++g_ps4_bytecopy_runs;
		g_ps4_bytecopy_bytes += iterations;
		return 1;
	}

	u8 value = 0;
	// (AI-assisted) A forward loop preserves byte propagation through overlapping
	// ranges; memmove does not. This path still needs proper testing on the PS4.
	for (u64 index = 0; index < iterations; index++)
	{
		value = source[index];
		destination[index] = value;
	}
	cpuRegs.GPR.r[value_reg].UD[0] = value;

	const u32 next_source = source_address + static_cast<u32>(iterations);
	const u32 next_destination = destination_address + static_cast<u32>(iterations);
	const u32 next_count = count - static_cast<u32>(iterations);
	cpuRegs.GPR.r[source_reg].SD[0] = static_cast<s32>(next_source);
	cpuRegs.GPR.r[destination_reg].SD[0] = static_cast<s32>(next_destination);
	cpuRegs.GPR.r[count_reg].SD[0] = static_cast<s32>(next_count);
	cpuRegs.cycle += iterations * loop_cycles;
	cpuRegs.pc = (static_cast<s64>(static_cast<s32>(next_count)) == limit) ? (start_pc + 24) : start_pc;
	++g_ps4_bytecopy_runs;
	g_ps4_bytecopy_bytes += iterations;
	g_ps4_bytecopy_scratch += source_scratch || destination_scratch;
	return 1;
}
#endif

u32 scaleblockcycles_clear()
{
	u32 scaled = scaleblockcycles_calculation();

#if 0 // Enable this to get some runtime statistics about the scaling result in practice
	static u32 scaled_overall = 0, unscaled_overall = 0;
	if (g_resetEeScalingStats)
	{
		scaled_overall = unscaled_overall = 0;
		g_resetEeScalingStats = false;
	}
	u32 unscaled = DEFAULT_SCALED_BLOCKS();
	if (!unscaled) unscaled = 1;

	scaled_overall += scaled;
	unscaled_overall += unscaled;
	float ratio = static_cast<float>(unscaled_overall) / scaled_overall;

	DevCon.WriteLn(L"Unscaled overall: %d,  scaled overall: %d,  relative EE clock speed: %d %%",
		unscaled_overall, scaled_overall, static_cast<int>(100 * ratio));
#endif
	const s8 cyclerate = EmuConfig.Speedhacks.EECycleRate;
	const bool lowcycles = (s_nBlockCycles <= 40);

	if (!lowcycles && cyclerate > 1)
	{
		s_nBlockCycles &= (0x1 << (cyclerate + 2)) - 1;
	}
	else
	{
		s_nBlockCycles &= 0x7;
	}

	return scaled;
}

// Generates dynarec code for Event tests followed by a block dispatch (branch).
// Parameters:
//   newpc - address to jump to at the end of the block.  If newpc == 0xffffffff then
//   the jump is assumed to be to a register (dynamic).  For any other value the
//   jump is assumed to be static, in which case the block will be "hardlinked" after
//   the first time it's dispatched.
//
//   noDispatch - When set true, then jump to Dispatcher.  Used by the recs
//   for blocks which perform exception checks without branching (it's enabled by
//   setting "g_branch = 2";
// 423 in the app, "Salidas cortas": the jump to the next block, taken as cc says; the two after it for when it isn't (an event is due)
// or that block isn't made yet.
static void ForjaShortLink(u32 newpc, JccComparisonType cc)
{
	recBlocks.Link(HWADDR(newpc), xJcc32(cc));
	xMOV(eax, newpc);
	xJMP(cc == Jcc_Unconditional ? DispatcherGo : DispatcherTest);
}

// The exits of iBranchTest below, one for one, with the counter in r11 past nextEventCycle.
static void ForjaShortBranchTest(u32 newpc)
{
	const bool espera = s_forja_espera && newpc == s_branchTo;
	ForjaEsperasExactas::Lugar* const exacta = espera ? nullptr : ForjaExactaDe(newpc);
	if (EmuConfig.Speedhacks.WaitLoop && (espera || exacta)) // the 407's and the 600's
	{
		ForjaCycleAdd(x86Emitter::r11);
		xSUB(ptr32[espera ? &s_forja_espera_lugar->faltan : &exacta->faltan], 1); // 535 in the app: a place that said no rests some rounds
		xForwardJNS32 descansa;
		if (espera)
			xFastCall((void*)ForjaEsperaSigue, s_forja_espera_lugar);
		else
			xFastCall((void*)ForjaExactaSigue, exacta);
		descansa.SetTarget();
		xTEST(x86Emitter::r11, x86Emitter::r11);
		ForjaShortLink(newpc, Jcc_Signed);
	}
	else if (EmuConfig.Speedhacks.WaitLoop && s_ps4_multiblock_wait && newpc == s_branchTo)
	{
		ForjaCycleAdd(x86Emitter::r11);
		xFastCall((void*)PS4FastForwardMultiBlockWait, s_ps4_multiblock_wait_config);
		xMOV(ptr32[&cpuRegs.pc], newpc);
		xJMP(DispatcherEvent);
	}
	else if (EmuConfig.Speedhacks.WaitLoop && s_nBlockFF && newpc == s_branchTo)
	{
		if (s_orbis_ff_ext)
			xADD(ptr64[&g_orbis_waitloop_ext_runs], 1);
		ForjaCycleAdd(x86Emitter::r11);
		xMOV(ptr32[&cpuRegs.pc], newpc);
		xMOV(rcx, x86Emitter::r11); // 491 in the app: what it goes over, counted
		xSAR(rcx, 63);
		xAND(rcx, x86Emitter::r11);
		xSUB(ptr64[&g_forja_ee_saltados], rcx);
		xXOR(eax, eax);
		xTEST(x86Emitter::r11, x86Emitter::r11);
		xCMOVS(x86Emitter::r11, rax); // the counter up to the event if it wasn't there yet
		xJMP(DispatcherEvent);
	}
	else
	{
		ForjaCycleAdd(x86Emitter::r11);
		if (newpc == 0xffffffff) // the PC is in memory
		{
			xJS(DispatcherReg);
			xJMP(DispatcherEvent);
		}
#if defined(PCSX2_PS4_VM_BOOT) && !defined(PCSX2_PS4_VM_EE_BLOCK_PROFILE) && !defined(TRACE_BLOCKS)
		else if (s_ps4_bytecopy_native && newpc == s_branchTo && g_ps4_skip_smc_checks)
		{
			xJS(s_ps4_bytecopy_native);
			xMOV(eax, newpc);
			xJMP(DispatcherTest);
		}
#endif
		else if (s_forja_return_stack && g_forja_call_ra) // 493 in the app
			ForjaCallLink(newpc, g_forja_call_ra);
		else
			ForjaShortLink(newpc, Jcc_Signed);
	}
}

static void iBranchTest(u32 newpc)
{
	if (g_forja_short_exits_active) // 423 in the app
	{
		ForjaShortBranchTest(newpc);
		return;
	}

	// Check the Event scheduler if our "cycle target" has been reached.
	// Equiv code to:
	//    cpuRegs.cycle += blockcycles;
	//    if ( cpuRegs.cycle > g_nextEventCycle ) { DoEvents(); }

	const bool espera = s_forja_espera && newpc == s_branchTo;
	ForjaEsperasExactas::Lugar* const exacta = espera ? nullptr : ForjaExactaDe(newpc);
	if (EmuConfig.Speedhacks.WaitLoop && (espera || exacta)) // 407 and 600 in the app
	{
		ForjaCycleAdd(ptr64[&cpuRegs.cycle]);
		xSUB(ptr32[espera ? &s_forja_espera_lugar->faltan : &exacta->faltan], 1); // 535 in the app, as above
		xForwardJNS32 descansa;
		if (espera)
			xFastCall((void*)ForjaEsperaSigue, s_forja_espera_lugar);
		else
			xFastCall((void*)ForjaExactaSigue, exacta);
		descansa.SetTarget();
		if (g_forja_cycle_reg_active)
		{
			xMOV(r11, ptr64[&cpuRegs.cycle]); // the loop's first block is linked below: it takes the counter from r11
			xCMP(r11, ptr64[&cpuRegs.nextEventCycle]);
		}
		else
		{
			xMOV(rax, ptr64[&cpuRegs.cycle]);
			xCMP(rax, ptr64[&cpuRegs.nextEventCycle]);
		}
		recBlocks.Link(HWADDR(newpc), xJcc32(Jcc_Signed));
		xJMP((void*)DispatcherEvent);
	}
	else if (EmuConfig.Speedhacks.WaitLoop && s_ps4_multiblock_wait && newpc == s_branchTo)
	{
		ForjaCycleAdd(ptr64[&cpuRegs.cycle]); // compilation 128 (was xADD with scaleblockcycles())
		xFastCall((void*)PS4FastForwardMultiBlockWait, s_ps4_multiblock_wait_config);
		xJMP((void*)DispatcherEvent);
	}
	else if (EmuConfig.Speedhacks.WaitLoop && s_nBlockFF && newpc == s_branchTo)
	{
		if (s_orbis_ff_ext) // vk-285-126: counted for the [eefast] line
			xADD(ptr64[&g_orbis_waitloop_ext_runs], 1);
		xMOV(rax, ptr64[&cpuRegs.nextEventCycle]);
		ForjaCycleAdd(ptr64[&cpuRegs.cycle]); // compilation 128
		xCMP(rax, ptr64[&cpuRegs.cycle]);
		xCMOVS(rax, ptr64[&cpuRegs.cycle]);
		xMOV(ptr64[&cpuRegs.cycle], rax);

		xJMP((void*)DispatcherEvent);
	}
	else
	{
		if (g_forja_cycle_reg_active) // 215 in the app: the same sum and test, the counter in r11
		{
			ForjaCycleRegSync();
			ForjaCycleAdd(r11);
			xMOV(ptr64[&cpuRegs.cycle], r11);
			xCMP(r11, ptr64[&cpuRegs.nextEventCycle]); // the flags of the SUB below
		}
		else
		{
		xMOV(rax, ptr64[&cpuRegs.cycle]);
		ForjaCycleAdd(rax); // compilation 128
		xMOV(ptr64[&cpuRegs.cycle], rax); // update cycles
		xSUB(rax, ptr64[&cpuRegs.nextEventCycle]);
		}

		if (newpc == 0xffffffff)
			xJS(DispatcherReg);
#if defined(PCSX2_PS4_VM_BOOT) && !defined(PCSX2_PS4_VM_EE_BLOCK_PROFILE) && !defined(TRACE_BLOCKS)
		else if (s_ps4_bytecopy_native && newpc == s_branchTo && g_ps4_skip_smc_checks)
			// (AI-assisted) Keep a declined copy in the native loop until its next
			// event/exit. Re-enter the helper on the next dispatcher entry. Exact
			// SMC mode must instead keep the normal link through the block prologue.
			xJS(s_ps4_bytecopy_native);
#endif
		else
			recBlocks.Link(HWADDR(newpc), xJcc32(Jcc_Signed));

		xJMP((void*)DispatcherEvent);
	}
}

// opcode 'code' modifies:
// 1: status
// 2: MAC
// 4: clip
int cop2flags(u32 code)
{
	if (code >> 26 != 022)
		return 0; // not COP2
	if ((code >> 25 & 1) == 0)
		return 0; // a branch or transfer instruction

	switch (code >> 2 & 15)
	{
		case 15:
			switch (code >> 6 & 0x1f)
			{
				case 4: // ITOF*
				case 5: // FTOI*
				case 12: // MOVE MR32
				case 13: // LQI SQI LQD SQD
				case 15: // MTIR MFIR ILWR ISWR
				case 16: // RNEXT RGET RINIT RXOR
					return 0;
				case 7: // MULAq, ABS, MULAi, CLIP
					if ((code & 3) == 1) // ABS
						return 0;
					if ((code & 3) == 3) // CLIP
						return 4;
					return 3;
				case 11: // SUBA, MSUBA, OPMULA, NOP
					if ((code & 3) == 3) // NOP
						return 0;
					return 3;
				case 14: // DIV, SQRT, RSQRT, WAITQ
					if ((code & 3) == 3) // WAITQ
						return 0;
					return 1; // but different timing, ugh
				default:
					break;
			}
			break;
		case 4: // MAXbc
		case 5: // MINbc
		case 12: // IADD, ISUB, IADDI
		case 13: // IAND, IOR
		case 14: // VCALLMS, VCALLMSR
			return 0;
		case 7:
			if ((code & 1) == 1) // MAXi, MINIi
				return 0;
			return 3;
		case 10:
			if ((code & 3) == 3) // MAX
				return 0;
			return 3;
		case 11:
			if ((code & 3) == 3) // MINI
				return 0;
			return 3;
		default:
			break;
	}
	return 3;
}

int COP2DivUnitTimings(u32 code)
{
	// Note: Cycles are off by 1 since the check ignores the actual op, so they are off by 1
	switch (code & 0x3FF)
	{
		case 0x3BC: // DIV
		case 0x3BD: // SQRT
			return 6;
		case 0x3BE: // RSQRT
			return 12;
		default:
			return 0; // Used mainly for WAITQ
	}
}

bool COP2IsQOP(u32 code)
{
	if (_Opcode_ != 022) // Not COP2 operation
		return false;

	if ((code & 0x3f) == 0x20) // VADDq
		return true;
	if ((code & 0x3f) == 0x21) // VMADDq
		return true;
	if ((code & 0x3f) == 0x24) // VSUBq
		return true;
	if ((code & 0x3f) == 0x25) // VMSUBq
		return true;
	if ((code & 0x3f) == 0x1C) // VMULq
		return true;
	if ((code & 0x7FF) == 0x1FC) // VMULAq
		return true;
	if ((code & 0x7FF) == 0x23C) // VADDAq
		return true;
	if ((code & 0x7FF) == 0x23D) // VMADDAq
		return true;
	if ((code & 0x7FF) == 0x27C) // VSUBAq
		return true;
	if ((code & 0x7FF) == 0x27D) // VMSUBAq
		return true;

	return false;
}


void dynarecCheckBreakpoint()
{
	u32 pc = cpuRegs.pc;
	if (CBreakPoints::CheckSkipFirst(BREAKPOINT_EE, pc) != 0)
	{
		CBreakPoints::ClearSkipFirst(BREAKPOINT_EE);
		return;
	}

	const int bpFlags = isBreakpointNeeded(pc);
	bool hit = false;
	//check breakpoint at current pc
	if (bpFlags & 1)
	{
		auto cond = CBreakPoints::GetBreakPointCondition(BREAKPOINT_EE, pc);
		if (cond == NULL || cond->Evaluate())
		{
			hit = true;
		}
	}
	//check breakpoint in delay slot
	if (bpFlags & 2)
	{
		auto cond = CBreakPoints::GetBreakPointCondition(BREAKPOINT_EE, pc + 4);
		if (cond == NULL || cond->Evaluate())
			hit = true;
	}

	if (!hit)
		return;

	CBreakPoints::SetBreakpointTriggered(true, BREAKPOINT_EE);
	VMManager::SetPaused(true);
	recExitExecution();
}

void dynarecMemcheck(size_t i)
{
	const u32 op = memRead32(cpuRegs.pc);
	const OPCODE& opcode = GetInstruction(op);
	if (CBreakPoints::CheckSkipFirst(BREAKPOINT_EE, pc) != 0)
	{
		CBreakPoints::ClearSkipFirst(BREAKPOINT_EE);
		return;
	}

	auto mc = CBreakPoints::GetMemChecks(BREAKPOINT_EE)[i];

	if (mc.hasCond)
	{
		if (!mc.cond.Evaluate())
			return;
	}

	if (mc.result & MEMCHECK_LOG)
	{
		if (opcode.flags & IS_STORE)
			DevCon.WriteLn("Hit store breakpoint @0x%x", cpuRegs.pc);
		else
			DevCon.WriteLn("Hit load breakpoint @0x%x", cpuRegs.pc);
	}

	CBreakPoints::SetBreakpointTriggered(true, BREAKPOINT_EE);
	VMManager::SetPaused(true);
	recExitExecution();
}

void recMemcheck(u32 op, u32 bits, bool store)
{
	iFlushCall(FLUSH_EVERYTHING | FLUSH_PC);

	// compute accessed address
	// Do not cache reg, we'll call outside jit here
	_eeMoveGPRtoR(ecx, (op >> 21) & 0x1F, false);
	if (static_cast<s16>(op) != 0)
		xADD(ecx, static_cast<s16>(op));
	if (bits == 128)
		xAND(ecx, ~0x0F);

	xFastCall((void*)standardizeBreakpointAddress, ecx);
	xMOV(ecx, eax);
	xMOV(edx, eax);
	xADD(edx, bits / 8);

	// ecx = access address
	// edx = access address+size

	auto checks = CBreakPoints::GetMemChecks(BREAKPOINT_EE);
	for (size_t i = 0; i < checks.size(); i++)
	{
		if (checks[i].result == 0)
			continue;
		if ((checks[i].memCond & MEMCHECK_WRITE) == 0 && store)
			continue;
		if ((checks[i].memCond & MEMCHECK_READ) == 0 && !store)
			continue;

		// logic: memAddress < bpEnd && bpStart < memAddress+memSize

		xMOV(eax, standardizeBreakpointAddress(checks[i].end));
		xCMP(ecx, eax); // address < end
		xForwardJGE8 next1; // if address >= end then goto next1

		xMOV(eax, standardizeBreakpointAddress(checks[i].start));
		xCMP(eax, edx); // start < address+size
		xForwardJGE8 next2; // if start >= address+size then goto next2

		// hit the breakpoint
		if (checks[i].result & MEMCHECK_BREAK)
		{
			xMOV(eax, i);
			xFastCall((void*)dynarecMemcheck, eax);
		}

		next1.SetTarget();
		next2.SetTarget();
	}
}

bool encodeBreakpoint()
{
	if (isBreakpointNeeded(pc) != 0)
	{
		iFlushCall(FLUSH_EVERYTHING | FLUSH_PC);
		xFastCall((void*)dynarecCheckBreakpoint);
		return true;
	}
	return false;
}

bool encodeMemcheck()
{
	const int needed = isMemcheckNeeded(pc);
	if (needed == 0)
		return false;

	const u32 op = memRead32(needed == 2 ? pc + 4 : pc);
	const OPCODE& opcode = GetInstruction(op);

	const bool store = (opcode.flags & IS_STORE) != 0;
	switch (opcode.flags & MEMTYPE_MASK)
	{
		case MEMTYPE_BYTE:
			recMemcheck(op, 8, store);
			break;
		case MEMTYPE_HALF:
			recMemcheck(op, 16, store);
			break;
		case MEMTYPE_WORD:
			recMemcheck(op, 32, store);
			break;
		case MEMTYPE_DWORD:
			recMemcheck(op, 64, store);
			break;
		case MEMTYPE_QWORD:
			recMemcheck(op, 128, store);
			break;
	}
	return true;
}

void recompileNextInstruction(bool delayslot, bool swapped_delay_slot)
{
	if (EmuConfig.EnablePatches)
		Patch::ApplyDynamicPatches(pc);

	// add breakpoint
	if (!delayslot)
	{
		if (encodeBreakpoint() || encodeMemcheck())
			xFastCall((void*)CBreakPoints::CommitClearSkipFirst, BREAKPOINT_EE);
	}
	else
	{
#ifdef DUMP_BLOCKS
		std::string disasm;
		disR5900Fasm(disasm, *(u32*)PSM(pc), pc, false);
		fprintf(stderr, "Compiling delay slot %08X %s\n", pc, disasm.c_str());
#endif

		_clearNeededX86regs();
		_clearNeededXMMregs();
	}

	s_pCode = (int*)PSM(pc);
	pxAssert(s_pCode);

#if 0
	// acts as a tag for delimiting recompiled instructions when viewing x86 disasm.
	if (IsDevBuild)
		xNOP();
	if (IsDebugBuild)
		xMOV(eax, pc);
#endif

	const int old_code = cpuRegs.code;
	EEINST* old_inst_info = g_pCurInstInfo;

	cpuRegs.code = *(int*)s_pCode;

	if (!delayslot)
	{
		pc += 4;
		g_cpuFlushedPC = false;
		g_cpuFlushedCode = false;
	}
	else
	{
		// increment after recompiling so that pc points to the branch during recompilation
		g_recompilingDelaySlot = true;
	}

	g_pCurInstInfo++;

	// pc might be past s_nEndBlock if the last instruction in the block is a DI.
	if (pc <= s_nEndBlock && (g_pCurInstInfo + (s_nEndBlock - pc) / 4 + 1) <= s_pInstCache + s_nInstCacheSize)
	{
		int count;
		for (u32 i = 0; i < iREGCNT_GPR; ++i)
		{
			if (x86regs[i].inuse)
			{
				count = _recIsRegReadOrWritten(g_pCurInstInfo, (s_nEndBlock - pc) / 4 + 1, x86regs[i].type, x86regs[i].reg);
				if (count > 0)
					x86regs[i].counter = 1000 - count;
				else
					x86regs[i].counter = 0;
			}
		}

		for (u32 i = 0; i < iREGCNT_XMM; ++i)
		{
			if (xmmregs[i].inuse)
			{
				count = _recIsRegReadOrWritten(g_pCurInstInfo, (s_nEndBlock - pc) / 4 + 1, xmmregs[i].type, xmmregs[i].reg);
				if (count > 0)
					xmmregs[i].counter = 1000 - count;
				else
					xmmregs[i].counter = 0;
			}
		}
	}

	if (g_pCurInstInfo->info & EEINST_COP2_FLUSH_VU0_REGISTERS)
	{
		RALOG("Flushing cop2 registers\n");
		_flushCOP2regs();
	}

	const OPCODE& opcode = GetCurrentInstruction();

	//pxAssert( !(g_pCurInstInfo->info & EEINSTINFO_NOREC) );
	//Console.Warning("opcode name = %s, it's cycles = %d\n",opcode.Name,opcode.cycles);
	// if this instruction is a jump or a branch, exit right away
	if (delayslot)
	{
		bool check_branch_delay = false;
		switch (_Opcode_)
		{
			case 0:
				switch (_Funct_)
				{
					case 8: // jr
					case 9: // jalr
						check_branch_delay = true;
						break;
				}
				break;

			case 1:
				switch (_Rt_)
				{
					case 0:
					case 1:
					case 2:
					case 3:
					case 0x10:
					case 0x11:
					case 0x12:
					case 0x13:
						check_branch_delay = true;
						break;
				}
				break;

			case 2:
			case 3:
			case 4:
			case 5:
			case 6:
			case 7:
			case 0x14:
			case 0x15:
			case 0x16:
			case 0x17:
				check_branch_delay = true;
				break;
		}
		// Check for branch in delay slot, new code by FlatOut.
		// Gregory tested this in 2017 using the ps2autotests suite and remarked "So far we return 1 (even with this PR), and the HW 2.
		// Original PR and discussion at https://github.com/PCSX2/pcsx2/pull/1783 so we don't forget this information.
		if (check_branch_delay)
		{
			DevCon.Warning("Branch %x in delay slot!", cpuRegs.code);
			_clearNeededX86regs();
			_clearNeededXMMregs();
			pc += 4;
			g_cpuFlushedPC = false;
			g_cpuFlushedCode = false;
			if (g_maySignalException)
				xAND(ptr32[&cpuRegs.CP0.n.Cause], ~(1 << 31)); // BD

			g_recompilingDelaySlot = false;
			return;
		}
	}
	// Check for NOP
	if (cpuRegs.code == 0x00000000)
	{
		// Note: Tests on a ps2 suggested more like 5 cycles for a NOP. But there's many factors in this..
		s_nBlockCycles += 9 * (2 - ((cpuRegs.CP0.n.Config >> 18) & 0x1));
	}
	else
	{
		//If the COP0 DIE bit is disabled, cycles should be doubled.
		s_nBlockCycles += opcode.cycles * (2 - ((cpuRegs.CP0.n.Config >> 18) & 0x1));
		const u32 forja_code = cpuRegs.code; // 425 in the app
		u32 forja_dest = 0; // 494 in the app
		const int forja_keeps = s_forja_same_active ? ForjaKeepsAddress(forja_code, &forja_dest) : 0;
		if (forja_keeps == 0 || s_forja_addr_calls != xCallsEmitted || (g_pCurInstInfo->info & EEINST_COP2_FLUSH_VU0_REGISTERS))
			s_forja_addr_rs = 0;
		s_forja_addr_used = false;
		opcode.recompile();
		ForjaSignExtended(forja_code);
		if (forja_keeps == 0 || (forja_keeps == 2 && !s_forja_addr_used) || s_forja_addr_calls != xCallsEmitted ||
			(forja_dest != 0 && static_cast<int>(forja_dest) == s_forja_addr_rs))
			s_forja_addr_rs = 0; // 494 in the app
	}

	if (!swapped_delay_slot)
	{
		_clearNeededX86regs();
		_clearNeededXMMregs();
	}
	_validateRegs();

	if (delayslot)
	{
		pc += 4;
		g_cpuFlushedPC = false;
		g_cpuFlushedCode = false;
		if (g_maySignalException)
			xAND(ptr32[&cpuRegs.CP0.n.Cause], ~(1 << 31)); // BD
		g_recompilingDelaySlot = false;
	}

	g_maySignalException = false;

	// Stalls normally occur as necessary on the R5900, but when using COP2 (VU0 macro mode),
	// there are some exceptions to this.  We probably don't even know all of them.
	// We emulate the R5900 as if it was fully interlocked (which is mostly true), and
	// in fact we don't have good enough cycle counting to do otherwise.  So for now,
	// we'll try to identify problematic code in games create patches.
	// Look ahead is probably the most reasonable way to do this given the deficiency
	// of our cycle counting.  Real cycle counting is complicated and will have to wait.
	// Instead of counting the cycles I'm going to count instructions.  There are a lot of
	// classes of instructions which use different resources and specific restrictions on
	// coissuing but this is just for printing a warning so I'll simplify.
	// Even when simplified this is not simple and it is very very wrong.

	// CFC2 flag register after arithmetic operation: 5 cycles
	// CTC2 flag register after arithmetic operation... um.  TODO.
	// CFC2 address register after increment/decrement load/store: 5 cycles TODO
	// CTC2 CMSAR0, VCALLMSR CMSAR0: 3 cycles but I want to do some tests.
	// Don't even want to think about DIV, SQRT, RSQRT now.

	if (_Opcode_ == 022) // COP2
	{
		if ((cpuRegs.code >> 25 & 1) == 1 && (cpuRegs.code >> 2 & 0x1ff) == 0xdf) // [LS]Q[DI]
			; // TODO
		else if (_Rs_ == 6) // CTC2
			; // TODO
		else if ((cpuRegs.code & 0x7FC) == 0x3BC) // DIV/RSQRT/SQRT/WAITQ
		{
			int cycles = COP2DivUnitTimings(cpuRegs.code);
			for (u32 p = pc; cycles > 0 && p < s_nEndBlock; p += 4, cycles--)
			{
				cpuRegs.code = memRead32(p);

				if ((_Opcode_ == 022) && (cpuRegs.code & 0x7FC) == 0x3BC) // WaitQ or another DIV op hit (stalled), we're safe
					break;

				else if (COP2IsQOP(cpuRegs.code))
				{
					Console.Warning("Possible incorrect Q value used in COP2. If the game is broken, please report to https://github.com/pcsx2/pcsx2.");
					for (u32 i = s_pCurBlockEx->startpc; i < s_nEndBlock; i += 4)
					{
						std::string disasm = "";
						disR5900Fasm(disasm, memRead32(i), i, false);
						Console.Warning("%x %s%08X %s", i, i == pc - 4 ? "*" : i == p ? "=" :
																						" ",
							memRead32(i), disasm.c_str());
					}
					break;
				}
			}
		}
		else
		{
			int s = cop2flags(cpuRegs.code);
			int all_count = 0, cop2o_count = 0, cop2m_count = 0;
			for (u32 p = pc; s != 0 && p < s_nEndBlock && all_count < 10 && cop2m_count < 5 && cop2o_count < 4; p += 4)
			{
				// I am so sorry.
				cpuRegs.code = memRead32(p);
				if (_Opcode_ == 022 && _Rs_ == 2) // CFC2
					// rd is fs
					if ((_Rd_ == 16 && s & 1) || (_Rd_ == 17 && s & 2) || (_Rd_ == 18 && s & 4))
					{
						std::string disasm;
						Console.Warning("Possible old value used in COP2 code. If the game is broken, please report to https://github.com/pcsx2/pcsx2.");
						for (u32 i = s_pCurBlockEx->startpc; i < s_nEndBlock; i += 4)
						{
							disasm = "";
							disR5900Fasm(disasm, memRead32(i), i, false);
							Console.Warning("%x %s%08X %s", i, i == pc - 4 ? "*" : i == p ? "=" :
																							" ",
								memRead32(i), disasm.c_str());
						}
						break;
					}
				s &= ~cop2flags(cpuRegs.code);
				all_count++;
				if (_Opcode_ == 022 && _Rs_ == 8) // COP2 branch, handled incorrectly like most things
					;
				else if (_Opcode_ == 022 && (cpuRegs.code >> 25 & 1) == 0)
					cop2m_count++;
				else if (_Opcode_ == 022)
					cop2o_count++;
			}
		}
	}
	cpuRegs.code = *s_pCode;

	if (swapped_delay_slot)
	{
		cpuRegs.code = old_code;
		g_pCurInstInfo = old_inst_info;
	}
}

// (Called from recompiled code)]
// This function is called from the recompiler prior to starting execution of *every* recompiled block.
// Calling of this function can be enabled or disabled through the use of EmuConfig.Recompiler.PreBlockChecks
#ifdef TRACE_BLOCKS
static void PreBlockCheck(u32 blockpc)
{
#if 0
	static FILE* fp = nullptr;
	static bool fp_opened = false;
	if (!fp_opened && cpuRegs.cycle >= 0)
	{
		fp = std::fopen("C:\\Dumps\\comp\\reglog.txt", "wb");
		fp_opened = true;
	}
	if (fp)
	{
		u32 hash = crc32(0, (Bytef*)&cpuRegs, offsetof(cpuRegisters, pc));
		u32 hashf = crc32(0, (Bytef*)&fpuRegs, sizeof(fpuRegisters));
		u32 hashi = crc32(0, (Bytef*)&VU0, offsetof(VURegs, idx));

#if 1
		std::fprintf(fp, "%08X (%u; %08X; %08X; %08X):", cpuRegs.pc, cpuRegs.cycle, hash, hashf, hashi);
		for (int i = 0; i < 34; i++)
		{
			std::fprintf(fp, " %s: %08X%08X%08X%08X", R3000A::disRNameGPR[i], cpuRegs.GPR.r[i].UL[3], cpuRegs.GPR.r[i].UL[2], cpuRegs.GPR.r[i].UL[1], cpuRegs.GPR.r[i].UL[0]);
		}
#if 1
		std::fprintf(fp, "\nFPR: CR: %08X ACC: %08X", fpuRegs.fprc[31], fpuRegs.ACC.UL);
		for (int i = 0; i < 32; i++)
			std::fprintf(fp, " %08X", fpuRegs.fpr[i].UL);
#endif
#if 1
		std::fprintf(fp, "\nVF: ");
		for (int i = 0; i < 32; i++)
			std::fprintf(fp, " %u: %08X %08X %08X %08X", i, VU0.VF[i].UL[0], VU0.VF[i].UL[1], VU0.VF[i].UL[2], VU0.VF[i].UL[3]);
		std::fprintf(fp, "\nVI: ");
		for (int i = 0; i < 32; i++)
			std::fprintf(fp, " %u: %08X", i, VU0.VI[i].UL);
		std::fprintf(fp, "\nACC: %08X %08X %08X %08X Q: %08X P: %08X", VU0.ACC.UL[0], VU0.ACC.UL[1], VU0.ACC.UL[2], VU0.ACC.UL[3], VU0.q.UL, VU0.p.UL);
		std::fprintf(fp, " MAC %08X %08X %08X %08X", VU0.micro_macflags[3], VU0.micro_macflags[2], VU0.micro_macflags[1], VU0.micro_macflags[0]);
		std::fprintf(fp, " CLIP %08X %08X %08X %08X", VU0.micro_clipflags[3], VU0.micro_clipflags[2], VU0.micro_clipflags[1], VU0.micro_clipflags[0]);
		std::fprintf(fp, " STATUS %08X %08X %08X %08X", VU0.micro_statusflags[3], VU0.micro_statusflags[2], VU0.micro_statusflags[1], VU0.micro_statusflags[0]);
#endif
		std::fprintf(fp, "\n");
#else
		std::fprintf(fp, "%08X (%u): %08X %08X %08X\n", cpuRegs.pc, cpuRegs.cycle, hash, hashf, hashi);
#endif
		// std::fflush(fp);
	}
#endif
#if 0
	if (cpuRegs.cycle == 0)
		pauseAAA();
#endif
}
#endif

// Called when a block under manual protection fails it's pre-execution integrity check.
// (meaning the actual code area has been modified -- ie dynamic modules being loaded or,
//  less likely, self-modifying code)
void dyna_block_discard(u32 start, u32 sz)
{
	g_orbis_rec_discards.fetch_add(1, std::memory_order_relaxed); // vk-285-27
	eeRecPerfLog.Write(Color_StrongGray, "Clearing Manual Block @ 0x%08X  [size=%d]", start, sz * 4);
	recClear(start, sz);
}

// called when a page under manual protection has been run enough times to be a candidate
// for being reset under the faster vtlb write protection.  All blocks in the page are cleared
// and the block is re-assigned for write protection.
void dyna_page_reset(u32 start, u32 sz)
{
	g_orbis_rec_page_resets.fetch_add(1, std::memory_order_relaxed); // vk-285-27
	recClear(start & ~0xfffUL, 0x400);
	manual_counter[start >> 12]++;
	mmap_MarkCountedRamPage(start);
}

static void memory_protect_recompiled_code(u32 startpc, u32 size)
{
	// Orbis bring-up: the manual-protection prologue it emits addresses host
	// RAM with a truncated 32-bit displacement (same disease as the vmap LEA),
	// so every RAM block takes the discard path (or faults) and dies. The BIOS
	// boot here is write-then-execute (no in-place SMC), so skip it for now.
	// TODO: re-enable with a movabs-based prologue once boot is stable.
	// eerec-231 smc: manual integrity checks only (see patch_smc.py).
	u32 inpage_ptr = HWADDR(startpc);
	const u32 inpage_sz = size * 4;

	// The kernel context register is stored @ 0x800010C0-0x80001300
	// The EENULL thread context register is stored @ 0x81000-....
	const bool contains_thread_stack = ((startpc >> 12) == 0x81) || ((startpc >> 12) == 0x80001);

	// note: blocks are guaranteed to reside within the confines of a single page.
	const vtlb_ProtectionMode PageType = (mmap_GetRamPageInfo(inpage_ptr) == ProtMode_NotRequired) ? ProtMode_NotRequired : ProtMode_Manual;
	(void)contains_thread_stack;

	switch (PageType)
	{
		case ProtMode_NotRequired:
			break;

		case ProtMode_None:
		case ProtMode_Write:
			mmap_MarkCountedRamPage(inpage_ptr);
			manual_page[inpage_ptr >> 12] = 0;
			break;

		case ProtMode_Manual:
#if defined(PCSX2_PS4_VM_BOOT)
			if (!g_ps4_skip_smc_checks)
			{
				if (g_forja_short_exits_active) // 423 in the app: a discarded block is made again from cpuRegs.pc
					xMOV(ptr32[&cpuRegs.pc], startpc);
				xMOV(arg1regd, inpage_ptr);
				xMOV(arg2regd, inpage_sz / 4);
				// (AI-assisted) All RAM blocks use manual checks in this port. Compare
				// up to eight instructions per branch, preserving every byte check.
				PS4SMCCheck::Emit(reinterpret_cast<const u8*>(PSM(inpage_ptr)), inpage_sz, DispatchBlockDiscard);
			}
			break;
#else
			xMOV(arg1regd, inpage_ptr);
			xMOV(arg2regd, inpage_sz / 4);
			//xMOV( eax, startpc );		// uncomment this to access startpc (as eax) in dyna_block_discard

			u32 lpc = inpage_ptr;
			u32 stg = inpage_sz;

			xMOV64(rax, (s64)(uptr)PSM(lpc));
			{
				s32 disp = 0;
				while (stg > 0)
				{
					xCMP(ptr32[rax + disp], *(u32*)PSM(lpc));
					xJNE(DispatchBlockDiscard);

					stg -= 4;
					lpc += 4;
					disp += 4;
				}
			}
			break;
#endif

			// Tweakpoint!  3 is a 'magic' number representing the number of times a counted block
			// is re-protected before the recompiler gives up and sets it up as an uncounted (permanent)
			// manual block.  Higher thresholds result in more recompilations for blocks that share code
			// and data on the same page.  Side effects of a lower threshold: over extended gameplay
			// with several map changes, a game's overall performance could degrade.

			// (ideally, perhaps, manual_counter should be reset to 0 every few minutes?)

			// vk-285-27: with rec_nocount every manual block is uncounted. The port checks every
			// block's code before it runs (eerec-231), so a counted page's reset buys nothing: it
			// clears and recompiles the page's blocks up to four times after every cache reset and
			// write-protects the page, whose next data write faults and clears it again.
			if (!s_orbis_rec_nocount && !contains_thread_stack && manual_counter[inpage_ptr >> 12] <= 3)
			{
				// Counted blocks add a weighted (by block size) value into manual_page each time they're
				// run.  If the block gets run a lot, it resets and re-protects itself in the hope
				// that whatever forced it to be manually-checked before was a 1-time deal.

				// Counted blocks have a secondary threshold check in manual_counter, which forces a block
				// to 'uncounted' mode if it's recompiled several times.  This protects against excessive
				// recompilation of blocks that reside on the same codepage as data.

				// fixme? Currently this algo is kinda dumb and results in the forced recompilation of a
				// lot of blocks before it decides to mark a 'busy' page as uncounted.  There might be
				// be a more clever approach that could streamline this process, by doing a first-pass
				// test using the vtlb memory protection (without recompilation!) to reprotect a counted
				// block.  But unless a new algo is relatively simple in implementation, it's probably
				// not worth the effort (tests show that we have lots of recompiler memory to spare, and
				// that the current amount of recompilation is fairly cheap).

				xADD(ptr16[&manual_page[inpage_ptr >> 12]], size);
				xJC(DispatchPageReset);

				// note: clearcnt is measured per-page, not per-block!
				eeRecPerfLog.Write("Manual block @ %08X : size =%3d  page/offs = 0x%05X/0x%03X  inpgsz = %d  clearcnt = %d",
					startpc, size, inpage_ptr >> 12, inpage_ptr & 0xfff, inpage_sz, manual_counter[inpage_ptr >> 12]);
			}
			else
			{
				eeRecPerfLog.Write("Uncounted Manual block @ 0x%08X : size =%3d page/offs = 0x%05X/0x%03X  inpgsz = %d",
					startpc, size, inpage_ptr >> 12, inpage_ptr & 0xfff, inpage_sz);
			}
			break;
	}
}

// Skip MPEG Game-Fix
static bool skipMPEG_By_Pattern(u32 sPC)
{

	if (!CHECK_SKIPMPEGHACK)
		return 0;

	// sceMpegIsEnd: lw reg, 0x40(a0); jr ra; lw v0, 0(reg)
	if ((s_nEndBlock == sPC + 12) && (memRead32(sPC + 4) == 0x03e00008))
	{
		const u32 code = memRead32(sPC);
		const u32 p1 = 0x8c800040;
		const u32 p2 = 0x8c020000 | (code & 0x1f0000) << 5;
		if ((code & 0xffe0ffff) != p1)
			return 0;
		if (memRead32(sPC + 8) != p2)
			return 0;
		xMOV(ptr32[&cpuRegs.GPR.n.v0.UL[0]], 1);
		xMOV(ptr32[&cpuRegs.GPR.n.v0.UL[1]], 0);
		xMOV(eax, ptr32[&cpuRegs.GPR.n.ra.UL[0]]);
		xMOV(ptr32[&cpuRegs.pc], eax);
		iBranchTest();
		g_branch = 1;
		pc = s_nEndBlock;
		Console.WriteLn(Color_StrongGreen, "sceMpegIsEnd pattern found! Recompiling skip video fix...");
		return 1;
	}
	return 0;
}

static bool recSkipTimeoutLoop(s32 reg, bool is_timeout_loop)
{
	if (!EmuConfig.Speedhacks.WaitLoop || !is_timeout_loop)
		return false;

	DevCon.WriteLn("[EE] Skipping timeout loop at 0x%08X -> 0x%08X", s_pCurBlockEx->startpc, s_nEndBlock);

	// basically, if the time it takes the loop to run is shorter than the
	// time to the next event, then we want to skip ahead to the event, but
	// update v0 to reflect how long the loop would have run for.

	// if (cycle >= nextEventCycle) { jump to dispatcher, we're running late }
	// new_cycles = min(v0 * 8, nextEventCycle)
	// new_v0 = (new_cycles - cycles) / 8
	// if new_v0 > 0 { jump to dispatcher because loop exited early }
	// else new_v0 is 0, so exit loop

	if (g_forja_short_exits_active) // 423 in the app: the same with the counter in r11 past nextEventCycle
	{
		xMOV(ptr32[&cpuRegs.pc], s_forja_wrap_pc);
		xTEST(x86Emitter::r11, x86Emitter::r11);
		xJcc(Jcc_Unsigned, DispatcherEvent);

		xMOV(edx, ptr32[&cpuRegs.GPR.r[reg].UL[0]]);
		xLEA(rax, ptrNative[rdx * 8 + x86Emitter::r11]);
		xXOR(ecx, ecx);
		xTEST(rax, rax);
		xCMOVG(rax, rcx); // new_cycles = min(v0 * 8, nextEventCycle)
		xMOV(rcx, rax);
		xSUB(rcx, x86Emitter::r11); // the cycles it takes
		xMOV(x86Emitter::r11, rax);
		xADD(ptr64[&g_forja_ee_saltados], rcx); // 491 in the app
		xSHR(rcx, 3);
		xSUB(rdx, rcx);
		xMOV(ptr32[&cpuRegs.GPR.r[reg].UL[0]], edx);
		xJNZ(DispatcherEvent);
		ForjaShortLink(s_nEndBlock, Jcc_Unconditional);

		g_branch = 1;
		pc = s_nEndBlock;
		return true;
	}

	xMOV(r12, ptr64[&cpuRegs.cycle]); // ebx = cycle
	xMOV(rcx, ptr64[&cpuRegs.nextEventCycle]); // ecx = nextEventCycle
	xCMP(r12, rcx);
	xJAE((void*)DispatcherEvent); // jump to dispatcher if event immediately

	xMOV(edx, ptr32[&cpuRegs.GPR.r[reg].UL[0]]); // eax = v0
	xLEA(rax, ptrNative[rdx * 8 + r12]); // edx = v0 * 8 + cycle
	xCMP(rcx, rax);
	xCMOVB(rax, rcx); // eax = new_cycles = min(v8 * 8, nextEventCycle)
	xMOV(ptr64[&cpuRegs.cycle], rax); // writeback new_cycles
	xSUB(rax, r12); // new_cycles -= cycle
	xSHR(rax, 3); // compute new v0 value
	xSUB(rdx, rax); // v0 -= cycle_diff
	xMOV(ptr32[&cpuRegs.GPR.r[reg].UL[0]], edx); // write back new value of v0
	xJNZ((void*)DispatcherEvent); // jump to dispatcher if new v0 is not zero (i.e. an event)
	xMOV(ptr32[&cpuRegs.pc], s_nEndBlock); // otherwise end of loop
	if (g_forja_cycle_reg_active) // 215 in the app: it rewrote cpuRegs.cycle
		xMOV(r11, ptr64[&cpuRegs.cycle]);
	recBlocks.Link(HWADDR(s_nEndBlock), xJcc32());

	g_branch = 1;
	pc = s_nEndBlock;

	return true;
}

static bool ForjaOtherStart(u32 at)
{
	return PC_GETBLOCK(at)->GetFnptr() != (uptr)JITCompile || at == s_forja_trace_limit;
}

// The pre-pass: a branch at k that goes to target.
static void ForjaRegionAdd(u32 startpc, u32 k, u32 target)
{
	if (s_forja_trace_mode < 3 || target <= k + 8 || target - startpc > FORJA_REGION_SPAN || ((target ^ startpc) & ~0xfffu) || s_forja_region_n >= FORJA_REGION_MAX)
		return;
	for (u32 n = 0; n < s_forja_region_n; n++)
		if (s_forja_region[n].target == target)
			return;
	if (ForjaOtherStart(target) || ForjaRegionTransfer(*(u32*)PSM(target - 4)))
		return; // another block's start, or a delay slot
	ForjaRegionState& s = s_forja_region[s_forja_region_n++];
	s.target = target;
	s.ways = 0;
	s.live = false;
}

// The pre-pass: a jump at k that is always taken (to target; 0: a register's). Where the block goes on, or 0 to end it there.
static u32 ForjaRegionOut(u32 startpc, u32 k, u32 target)
{
	if (s_forja_region_n == 0 || s_forja_region_out_n >= FORJA_TRACE_MAX || ((k + 4) ^ k) & ~0xfffu || ForjaTraceUnsafeDelay(*(u32*)PSM(k + 4)))
		return 0;
	if (ForjaRegionFirst(k + 8) == 0)
		return 0;
	if (target != 0)
		ForjaRegionAdd(startpc, k, target);
	const u32 next = ForjaRegionFirst(k + 8);
	if (ForjaOtherStart(next))
		return 0;
	s_forja_region_out_pc[s_forja_region_out_n] = k;
	s_forja_region_out_next[s_forja_region_out_n++] = next;
	s_forja_trace_resume = next;
	return next;
}

// 216 in the app: the pre-pass, at a BEQ/BNE/BLEZ/BGTZ or a REGIMM branch at k (its code in cpuRegs.code). Where the block goes on
// (its delay slot + 4, or a "b"'s target), or 0 to end it there as before. 217: with mode 2, more of them and the likely ones too (the
// side that goes on starts at k + 8 as well: their delay slot only runs on the taken side, which leaves the block).
static u32 ForjaTraceTry(u32 startpc, u32 k)
{
	const bool wide = s_forja_trace_mode >= 2; // 217 in the app
	if (s_forja_trace_n >= (s_forja_trace_mode >= 3 ? 32u : wide ? 16u : 8u) || k + 8 - startpc > (wide ? 1024u : 512u))
		return 0;
	const u32 code = cpuRegs.code;
	const u32 op = code >> 26, rs = (code >> 21) & 31, rt = (code >> 16) & 31;
	bool jump = false; // a "b": always taken
	if (op == 1)
	{
		if (rt > (wide ? 3u : 1u) || rs == 0)
			return 0; // the -AL ones, BLTZL/BGEZL in the 216's mode, or on r0
	}
	else if (op == 4)
		jump = (rs == rt);
	else if (op == 5)
	{
		if (rs == rt)
			return 0; // never taken: left as it was
	}
	else if (op == 6 || op == 7)
	{
		if (rs == 0)
			return 0;
	}
	else if (wide && (op == 20 || op == 21))
	{
		if (rs == rt)
			return 0; // BEQL r,r always taken, BNEL r,r never: left as they were
	}
	else if (wide && (op == 22 || op == 23))
	{
		if (rs == 0)
			return 0;
	}
	else if (s_forja_trace_mode >= 4 && op == 17) // 504 in the app: BC1F, BC1T, BC1FL, BC1TL
	{
		if (rs != 8 || rt > 3)
			return 0;
	}
	else
		return 0; // the likely ones in the 216's mode
	const u32 target = k + 4 + static_cast<u32>(static_cast<s32>(static_cast<s16>(code & 0xffff)) * 4);
	const u32 next = jump ? target : k + 8;
	if (jump && s_forja_region_n) // 502 in the app: not over a place a branch goes to
	{
		if (const u32 first = ForjaRegionFirst(k + 8); first != 0 && first < target)
			return 0;
	}
	if (jump ? (target <= k + 8 || target - (k + 8) > FORJA_TRACE_GAP) : (target >= startpc && target <= k + 8))
		return 0; // a "b" back or too far; a branch back into the block (its loops stay as they were)
	const u32 ds = k + 4;
	if ((ds ^ k) & ~0xfffu || (next ^ k) & ~0xfffu)
		return 0; // its delay slot or where it would go on is on another page: the block ends there anyway
	if (ForjaOtherStart(ds) || ForjaOtherStart(next))
		return 0; // another block starts there
	if (ForjaTraceUnsafeDelay(*(u32*)PSM(ds)))
		return 0;
	s_forja_trace_pc[s_forja_trace_n] = k;
	s_forja_trace_next[s_forja_trace_n] = next;
	s_forja_trace_n++;
	s_forja_trace_resume = next;
	if (!jump)
		ForjaRegionAdd(startpc, k, target); // 502 in the app
	return next;
}

// 502 in the app, "Regiones": the liveness pass. True for the code after a jump in the middle that isn't made (the state goes through it).
static bool ForjaRegionLive(u32 addr, EEINST*& pcur)
{
	for (u32 n = 0; n < s_forja_region_out_n; n++)
	{
		const u32 k = s_forja_region_out_pc[n];
		if (addr >= k + 8 && addr < s_forja_region_out_next[n])
		{
			pcur[-1] = pcur[0];
			pcur--;
			return true;
		}
		if (addr == k + 4) // its delay slot: after it, what the place it goes to needs, or everything
		{
			const u32 code = *(u32*)PSM(k), op = code >> 26;
			const u32 target = op == 2 ? (((code & 0x03ffffff) << 2) | ((k + 4) & 0xf0000000)) :
			                   op == 4 ? k + 4 + static_cast<u32>(static_cast<s32>(static_cast<s16>(code & 0xffff)) * 4) : 0;
			const ForjaRegionState* const s = target ? ForjaRegionAt(target) : nullptr;
			const EEINST after = pcur[0];
			_recClearInst(pcur);
			pcur->info = after.info;
			if (s && s->live)
			{
				std::memcpy(pcur->regs, s->regs, sizeof(s->regs));
				std::memcpy(pcur->fpuregs, s->fpuregs, sizeof(s->fpuregs));
			}
		}
	}
	return false;
}

// After the delay slot of the branch at k, kept in the block: what the other side needs too. False if it leaves the block.
static bool ForjaRegionTakenLive(u32 k, EEINST* pcur)
{
	if (s_forja_region_n == 0)
		return false;
	const u32 target = k + 4 + static_cast<u32>(static_cast<s32>(static_cast<s16>(*(u32*)PSM(k) & 0xffff)) * 4);
	const ForjaRegionState* const s = target > k + 8 ? ForjaRegionAt(target) : nullptr;
	if (!s || !s->live)
		return false;
	constexpr u8 bits = EEINST_LIVE | EEINST_USED | EEINST_XMM;
	for (u32 r = 0; r < std::size(s->regs); r++)
		pcur->regs[r] |= s->regs[r] & bits;
	for (u32 r = 0; r < std::size(s->fpuregs); r++)
		pcur->fpuregs[r] |= s->fpuregs[r] & bits;
	return true;
}

static void ForjaRegionKeepLive(u32 addr, const EEINST* pcur)
{
	if (ForjaRegionState* const s = ForjaRegionAt(addr))
	{
		std::memcpy(s->regs, pcur->regs, sizeof(s->regs));
		std::memcpy(s->fpuregs, pcur->fpuregs, sizeof(s->fpuregs));
		s->live = true;
	}
}

// 504 in the app, "Regiones" writing late (EEBloquesLargos = 4): at a kept branch the registers the game changed stay in host registers and
// aren't written to memory; each side that leaves the block writes them (SetBranchImm does). The first way in to a place inside says what's
// where, dirty ones too; the others write what they have changed and that way hasn't so, and read what it has and they don't.
u32 g_forja_branch_pc = 0;
void ForjaBranchFlush()
{
	const u32 bpc = g_forja_branch_pc;
	g_forja_branch_pc = 0;
	if (s_forja_trace_mode >= 4 && bpc != 0 && ForjaTraceAt(bpc) >= 0)
	{
		for (u32 i = 0; i < iREGCNT_XMM; i++) // what it compares and has in an XMM: BLEZ, BGTZ and the likes read it from memory then
			if (xmmregs[i].inuse && xmmregs[i].type == XMMTYPE_GPRREG && (xmmregs[i].mode & MODE_WRITE) && (xmmregs[i].reg == static_cast<s8>(_Rs_) || xmmregs[i].reg == static_cast<s8>(_Rt_)))
				_flushXMMreg(i);
		// 505 in the app: the constants too, when the taken side leaves the block (that side writes them). To a place inside they go first:
		// each way in needs them in memory.
		if (ForjaRegionAt(bpc + 4 + static_cast<u32>(static_cast<s32>(_Imm_) * 4)))
			_flushConstRegs(false);
		else
		{
			_flushConstReg(_Rs_);
			_flushConstReg(_Rt_);
		}
	}
	else
		_eeFlushAllDirty();
}

static bool ForjaRegionKind(const _x86regs& r)
{
	return r.type == X86TYPE_GPR;
}

static bool ForjaRegionKind(const _xmmregs& r)
{
	return r.type == XMMTYPE_GPRREG || r.type == XMMTYPE_FPREG || r.type == XMMTYPE_FPACC;
}

template <typename T>
static bool ForjaRegionHeld(const T& a, const T& b) // both hold the same register of the game's
{
	return a.inuse && b.inuse && a.type == b.type && a.reg == b.reg;
}

// Nothing to write nor read on the way being made to go on as s says (nullptr: the first way).
static bool ForjaRegionSame(const ForjaRegionState* s)
{
	if (g_cpuHasConstReg & ~g_cpuFlushedConstReg)
		return false;
	const auto differs = [](const auto& now, const auto* was) {
		const bool dirty = now.inuse && (now.mode & MODE_WRITE);
		if (!was)
			return dirty && !ForjaRegionKind(now);
		const bool held = ForjaRegionHeld(now, *was), was_dirty = was->inuse && (was->mode & MODE_WRITE);
		return (dirty && !(held && was_dirty)) || (was_dirty && !held);
	};
	for (u32 i = 0; i < iREGCNT_GPR; i++)
		if (differs(x86regs[i], s ? &s->x86[i] : nullptr))
			return false;
	for (u32 i = 0; i < iREGCNT_XMM; i++)
		if (differs(xmmregs[i], s ? &s->xmm[i] : nullptr))
			return false;
	return true;
}

static void ForjaRegionAdapt(const ForjaRegionState* s)
{
	_flushConstRegs(false);
	for (u32 i = 0; i < iREGCNT_XMM; i++)
	{
		if (xmmregs[i].inuse && (xmmregs[i].mode & MODE_WRITE) && !(s ? ForjaRegionHeld(xmmregs[i], s->xmm[i]) && (s->xmm[i].mode & MODE_WRITE) : ForjaRegionKind(xmmregs[i])))
			_flushXMMreg(i);
	}
	for (u32 i = 0; i < iREGCNT_GPR; i++)
	{
		if (x86regs[i].inuse && (x86regs[i].mode & MODE_WRITE) && !(s ? ForjaRegionHeld(x86regs[i], s->x86[i]) && (s->x86[i].mode & MODE_WRITE) : ForjaRegionKind(x86regs[i])))
		{
			_writebackX86Reg(i);
			x86regs[i].mode = (x86regs[i].mode & ~MODE_WRITE) | MODE_READ;
		}
	}
	if (!s)
		return;
	for (u32 i = 0; i < iREGCNT_XMM; i++)
	{
		if (!s->xmm[i].inuse || !(s->xmm[i].mode & MODE_WRITE) || ForjaRegionHeld(xmmregs[i], s->xmm[i]))
			continue;
		const xRegisterSSE to(i);
		if (s->xmm[i].type == XMMTYPE_GPRREG)
			xMOVAPS(to, ptr128[&cpuRegs.GPR.r[s->xmm[i].reg].UQ]);
		else
			xMOVSSZX(to, ptr32[s->xmm[i].type == XMMTYPE_FPACC ? &fpuRegs.ACC.UL : &fpuRegs.fpr[s->xmm[i].reg].UL]);
		xmmregs[i] = s->xmm[i];
		xmmregs[i].finite = 0;
	}
	for (u32 i = 0; i < iREGCNT_GPR; i++)
	{
		if (!s->x86[i].inuse || !(s->x86[i].mode & MODE_WRITE) || ForjaRegionHeld(x86regs[i], s->x86[i]))
			continue;
		xMOV(xRegister64(i), ptr64[&cpuRegs.GPR.r[s->x86[i].reg].UD[0]]);
		x86regs[i] = s->x86[i];
	}
}

// What is the same in the state kept and where the code is now (all of it in memory already, but for what both have dirty: 504).
static void ForjaRegionMeet(ForjaRegionState& s)
{
	for (u32 i = 0; i < iREGCNT_GPR; i++)
	{
		if (!s.x86[i].inuse || !x86regs[i].inuse || s.x86[i].type != X86TYPE_GPR || x86regs[i].type != X86TYPE_GPR || s.x86[i].reg != x86regs[i].reg)
			s.x86[i] = {};
	}
	for (u32 i = 0; i < iREGCNT_XMM; i++)
	{
		const u8 type = s.xmm[i].type;
		if (!s.xmm[i].inuse || !xmmregs[i].inuse || type != xmmregs[i].type || s.xmm[i].reg != xmmregs[i].reg ||
			(type != XMMTYPE_GPRREG && type != XMMTYPE_FPREG && type != XMMTYPE_FPACC))
			s.xmm[i] = {};
		else
			s.xmm[i].finite &= xmmregs[i].finite;
	}
	s.consts &= g_cpuHasConstReg & g_cpuFlushedConstReg;
	for (u32 r = 1; r < 32; r++)
		if (((s.consts >> r) & 1) && s.value[r].SD[0] != g_cpuConstRegs[r].SD[0])
			s.consts &= ~(1u << r);
	s.consts |= 1;
	s.sx &= s_forja_sx;
}

static void ForjaRegionTake(ForjaRegionState& s)
{
	std::memcpy(s.x86, x86regs, sizeof(s.x86));
	std::memcpy(s.xmm, xmmregs, sizeof(s.xmm));
	std::memcpy(s.value, g_cpuConstRegs, sizeof(s.value));
	s.consts = g_cpuHasConstReg & g_cpuFlushedConstReg;
	s.sx = s_forja_sx;
	s.cycles = s_nBlockCycles;
	for (_x86regs& r : s.x86)
	{
		r.mode = MODE_READ | (s_forja_trace_mode >= 4 ? r.mode & MODE_WRITE : 0);
		r.needed = 0;
	}
	for (_xmmregs& r : s.xmm)
	{
		r.mode = MODE_READ | (s_forja_trace_mode >= 4 ? r.mode & MODE_WRITE : 0);
		r.needed = 0;
	}
	ForjaRegionMeet(s); // only the kinds of register that go on
}

// The cycles one way in ran over another, to the counter: a part of a block, scaled as the rest of a long one.
static s32 ForjaRegionScaled(u32 raw, const s8 cyclerate)
{
	const u32 cycles = raw & 0xffff;
	const u32 base = (cyclerate == 1 && s_forja_ee_percent) ? s_forja_ee_percent * 8 : 8192; // nothing left over by the division
	const s32 scaled = static_cast<s32>(ForjaScaledCycles(base + cycles, cyclerate) - ForjaScaledCycles(base, cyclerate));
	if (raw & FORJA_CYCLE_MINUS) // 503 in the app: never more than a short block's cycles, which aren't scaled
		return -std::min(scaled, static_cast<s32>(cycles >> 3));
	return scaled;
}

static void ForjaRegionCycles(s32 cycles)
{
	const u32 raw = static_cast<u32>(std::abs(cycles)) | (cycles < 0 ? FORJA_CYCLE_MINUS : 0) | FORJA_CYCLE_PART;
	const s32 scaled = ForjaRegionScaled(raw, EmuConfig.Speedhacks.EECycleRate);
	const xRegister64& reg = x86Emitter::r11;
	if (!s_forja_cycle_patchable)
	{
		if (scaled != 0)
			xADD(reg, scaled);
	}
	else if ((std::abs(cycles) >> 3) <= static_cast<s32>(FORJA_CYCLE_BYTE_MAX) && std::abs(scaled) <= 127)
	{
		xOpWrite(reg.GetPrefix16(), 0x83, G1Type_ADD, reg); // add r11, imm8
		ForjaCycleNote(xGetPtr(), raw | FORJA_CYCLE_BYTE);
		xWrite8(static_cast<u8>(scaled));
	}
	else
	{
		xOpWrite(reg.GetPrefix16(), 0x81, G1Type_ADD, reg);
		ForjaCycleNote(xGetPtr(), raw);
		xWrite32(static_cast<u32>(scaled));
	}
}

// The side of a branch that goes to branchTo, with its delay slot done: true if that's in this block (the jump there is written; false: the
// caller leaves the block as before). skip: the jump over this side, when the delay slot went before the branch.
bool ForjaRegionTaken(u32 branchTo, u32* skip)
{
	ForjaRegionState* const s = branchTo > pc ? ForjaRegionAt(branchTo) : nullptr;
	if (!s || s->ways >= FORJA_REGION_WAYS)
		return false;
	if (g_branch == 2)
		return false; // 503 in the app: its delay slot read a hardware register: the events are looked at now, so it leaves the block
	u8* jump;
	const bool late = s_forja_trace_mode >= 4; // 504 in the app
	if (skip && x86Ptr == reinterpret_cast<u8*>(skip + 1) && (s->ways == 0 || s->cycles == s_nBlockCycles) &&
		(!late || ForjaRegionSame(s->ways ? s : nullptr)))
	{
		// Nothing on this side, and everything went to memory before the comparison: the same jump, the other way round.
		jump = reinterpret_cast<u8*>(skip);
		jump[-1] ^= 1;
	}
	else
	{
		if (late)
			ForjaRegionAdapt(s->ways ? s : nullptr);
		else
			_eeFlushAllDirty();
		if (s->ways != 0 && s->cycles != s_nBlockCycles)
			ForjaRegionCycles(static_cast<s32>(s_nBlockCycles) - static_cast<s32>(s->cycles));
		xWrite8(0xe9);
		xWrite32(0);
		jump = x86Ptr - 4;
	}
	if (s->ways == 0)
		ForjaRegionTake(*s);
	else
		ForjaRegionMeet(*s);
	s->jumps[s->ways++] = jump;
	g_branch = 1;
	g_forja_region_jumps.fetch_add(1, std::memory_order_relaxed);
	return true;
}

static void ForjaRegionJumpsHere(ForjaRegionState& s)
{
	for (u32 n = 0; n < s.ways; n++)
	{
		const s32 distance = static_cast<s32>(x86Ptr - (s.jumps[n] + 4));
		std::memcpy(s.jumps[n], &distance, sizeof(distance));
	}
	s.ways = 0;
}

// Before each instruction of the block, and once a side has left it: false when the block is done.
static bool ForjaRegionStep(u32 startpc)
{
	ForjaRegionState* s = nullptr;
	if (g_branch == 1)
	{
		for (u32 n = 0; n < s_forja_region_n; n++) // the next place some branch goes to
			if (s_forja_region[n].ways && s_forja_region[n].target >= pc && (!s || s_forja_region[n].target < s->target))
				s = &s_forja_region[n];
		if (!s)
			return false;
		if (s->jumps[s->ways - 1] == x86Ptr - 4 && x86Ptr[-5] == 0xe9) // a jump to what comes right after it
		{
			x86Ptr -= 5;
			s->ways--;
		}
		pc = s->target;
		g_pCurInstInfo = s_pInstCache + (pc - startpc) / 4;
		g_branch = 0;
	}
	else
	{
		if (g_branch || pc >= s_nEndBlock)
			return false;
		s = ForjaRegionAt(pc);
		if (!s || s->ways == 0)
			return true;
		if (s_forja_trace_mode >= 4)
			ForjaRegionAdapt(s); // 504 in the app
		else
			_eeFlushAllDirty();
		if (s_nBlockCycles != s->cycles)
			ForjaRegionCycles(static_cast<s32>(s_nBlockCycles) - static_cast<s32>(s->cycles));
		ForjaRegionMeet(*s);
	}
	std::memcpy(x86regs, s->x86, sizeof(s->x86));
	std::memcpy(xmmregs, s->xmm, sizeof(s->xmm));
	std::memcpy(g_cpuConstRegs, s->value, sizeof(s->value));
	g_cpuHasConstReg = g_cpuFlushedConstReg = s->consts;
	s_forja_sx = s->sx;
	s_nBlockCycles = s->cycles;
	g_cpuFlushedPC = g_cpuFlushedCode = false;
	s_forja_addr_rs = 0; // 494 in the app
	ForjaFpuBlockStart(); // 496
	ForjaRegionJumpsHere(*s);
	return true;
}

// The places the block didn't get to (none is expected): each leaves it as an exit would.
static void ForjaRegionRest()
{
	for (u32 n = 0; n < s_forja_region_n; n++)
	{
		ForjaRegionState& s = s_forja_region[n];
		if (s.ways == 0)
			continue;
		ForjaRegionJumpsHere(s);
		std::memcpy(x86regs, s.x86, sizeof(s.x86));
		std::memcpy(xmmregs, s.xmm, sizeof(s.xmm));
		_flushXMMregs(); // 504 in the app: what's still only in host registers
		_flushX86regs();
		s_nBlockCycles = s.cycles;
		ForjaCycleAdd(x86Emitter::r11);
		ForjaShortLink(s.target, Jcc_Signed);
		g_forja_region_rest.fetch_add(1, std::memory_order_relaxed);
	}
}

// 216 in the app: where a block ends when a branch at its end jumps back to T inside it (upstream ends it at T, so T starts a block of
// its own). Before the place a long block last went on from, the code is not straight in this block: it ends there instead.
static u32 ForjaTraceLoopEnd(u32 target)
{
	return (s_forja_trace_n && target < s_forja_trace_resume) ? s_forja_trace_resume : target;
}

static void recRecompile(const u32 startpc)
{
	ForjaIop::Juntar(ForjaIop::kTraducir); // 336 in the app: both recompilers share iCore.cpp's registers
	if (0)
		printf("[dbg] rec: recRecompile pc=%08x\n", startpc); // Orbis: no fflush (hot path; ticker flushes 1/s)
	{
		void* rsp_now = nullptr;
#if defined(__x86_64__)
		asm volatile("mov %%rsp, %0" : "=r"(rsp_now));
#endif
		static unsigned rec_probe = 0;
		static void* lowest_rsp = nullptr;
		const unsigned n = rec_probe++;
		if (!lowest_rsp || rsp_now < lowest_rsp)
			lowest_rsp = rsp_now;
		// Forja SX2: only the first blocks (boot diagnosis). The old "every 100th block" line did a
		// printf + fflush to the console's disk from the EE thread all through play, more often in new areas.
		if (n < 8)
		{
			printf("[dbg] rec: recompile[%u] pc=%08x rsp=%p lowest=%p\n", n, startpc, rsp_now, lowest_rsp);
			fflush(stdout);
		}
		{
			ps4::debug::set_line(4, "rec[%u] pc=%08x", n, startpc);
			ps4::debug::set_line(5, "pc=%08x cy=%u", cpuRegs.pc, (unsigned)cpuRegs.cycle);
		}
	}
	u32 i = 0;
	u32 willbranch3 = 0;

	pxAssert(startpc);

	// if recPtr reached the mem limit reset whole mem
	if (recPtr >= recPtrEnd)
		eeRecNeedsReset = true;
	// vk-285-27: a switch of rec_nocount recompiles everything under the new rule.
	g_orbis_rec_compiles.fetch_add(1, std::memory_order_relaxed);
	{
		const int nocount = g_orbis_rec_nocount.load(std::memory_order_relaxed);
		if (nocount != s_orbis_rec_nocount)
		{
			s_orbis_rec_nocount = nocount;
			eeRecNeedsReset = true;
			printf("[rec] manual blocks %s from now on (cache reset)\n", nocount ? "uncounted" : "counted");
			fflush(stdout);
		}
	}

	if (HWADDR(startpc) == VMManager::Internal::GetCurrentELFEntryPoint())
		VMManager::Internal::EntryPointCompilingOnCPUThread();

	if (eeRecNeedsReset)
	{
		eeRecNeedsReset = false;
		recResetRaw();
	}

	xSetTextPtr(R5900_TEXTPTR);
	xSetPtr(recPtr);
	recPtr = xGetAlignedCallTarget();

	s_pCurBlock = PC_GETBLOCK(startpc);

	pxAssert(s_pCurBlock->GetFnptr() == (uptr)JITCompile);

	s_pCurBlockEx = recBlocks.Get(HWADDR(startpc));
	pxAssert(!s_pCurBlockEx || s_pCurBlockEx->startpc != HWADDR(startpc));

	s_pCurBlockEx = recBlocks.New(HWADDR(startpc), (uptr)recPtr);

	pxAssert(s_pCurBlockEx);
	s_forja_block_calls0 = xCallsEmitted; // 215 in the app
	s_forja_block_cycle_written = false;
	s_forja_sx = s_forja_sx_saved = 1; // 425 in the app
	s_forja_direct_base = startpc < 0x80000000u;
	s_forja_addr_rs = 0; // 494 in the app
	ForjaFpuBlockStart(); // 496 in the app
	if (g_forja_short_exits_active) // 423 in the app: until this block's last byte (below)
	{
		s_forja_wrap_pc = startpc;
		g_cpuFlushedPC = false;
		xCallWrap = ForjaCallWrap;
	}

	if (HWADDR(startpc) == EELOAD_START)
	{
		// The EELOAD _start function is the same across all BIOS versions
		const u32 mainjump = memRead32(EELOAD_START + 0x9c);
		if (mainjump >> 26 == 3) // JAL
			g_eeloadMain = ((EELOAD_START + 0xa0) & 0xf0000000U) | (mainjump << 2 & 0x0fffffffU);
	}

	if (g_eeloadMain && HWADDR(startpc) == HWADDR(g_eeloadMain))
	{
		xFastCall((void*)eeloadHook);
		if (VMManager::Internal::IsFastBootInProgress())
		{
			// There are four known versions of EELOAD, identifiable by the location of the 'jal' to the EELOAD function which
			// calls ExecPS2(). The function itself is at the same address in all BIOSs after v1.00-v1.10.
			const u32 typeAexecjump = memRead32(EELOAD_START + 0x470); // v1.00, v1.01?, v1.10?
			const u32 typeBexecjump = memRead32(EELOAD_START + 0x5B0); // v1.20, v1.50, v1.60 (3000x models)
			const u32 typeCexecjump = memRead32(EELOAD_START + 0x618); // v1.60 (3900x models)
			const u32 typeDexecjump = memRead32(EELOAD_START + 0x600); // v1.70, v1.90, v2.00, v2.20, v2.30
			if ((typeBexecjump >> 26 == 3) || (typeCexecjump >> 26 == 3) || (typeDexecjump >> 26 == 3)) // JAL to 0x822B8
				g_eeloadExec = EELOAD_START + 0x2B8;
			else if (typeAexecjump >> 26 == 3) // JAL to 0x82170
				g_eeloadExec = EELOAD_START + 0x170;
			else // There might be other types of EELOAD, because these models' BIOSs have not been examined: 18000, 3500x, 3700x, 5500x, and 7900x. However, all BIOS versions have been examined except for v1.01 and v1.10.
				Console.WriteLn("recRecompile: Could not enable launch arguments for fast boot mode; unidentified BIOS version! Please report this to the PCSX2 developers.");
		}
	}

	if (g_eeloadExec && HWADDR(startpc) == HWADDR(g_eeloadExec))
		xFastCall((void*)eeloadHook2);

	g_branch = 0;

	// reset recomp state variables
	s_nBlockCycles = 0;
	s_nBlockInterlocked = false;
	pc = startpc;
	g_cpuHasConstReg = g_cpuFlushedConstReg = 1;
	pxAssert(g_cpuConstRegs[0].UD[0] == 0);

	_initX86regs();
	_initXMMregs();

#if defined(PCSX2_PS4_VM_BOOT)
	if (g_forja_ee_counts)
		ForjaCountPass(startpc);
#endif
#if defined(PCSX2_PS4_VM_EE_BLOCK_PROFILE)
	// (AI-assisted) One subtract/branch per guest block and one helper call per
	// roughly 2K-4K blocks. Keep this diagnostic out of normal release builds.
	xSUB(ptr32[&PS4EEHotspots::block_sample_countdown], 1);
	xForwardJNZ8 skip_block_sample;
	xFastCall((void*)PS4EEHotspots::RecordBlock, startpc);
	skip_block_sample.SetTarget();
#endif

#ifdef TRACE_BLOCKS
	xFastCall((void*)PreBlockCheck, pc);
#endif

	if (EmuConfig.Gamefixes.GoemonTlbHack)
	{
		if (pc == 0x33ad48 || pc == 0x35060c)
		{
			// 0x33ad48 and 0x35060c are the return address of the function (0x356250) that populate the TLB cache
			xFastCall((void*)GoemonPreloadTlb);
		}
		else if (pc == 0x3563b8)
		{
			// Game will unmap some virtual addresses. If a constant address were hardcoded in the block, we would be in a bad situation.
			eeRecNeedsReset = true;
			// 0x3563b8 is the start address of the function that invalidate entry in TLB cache
			xFastCall((void*)GoemonUnloadTlb, ptr32[&cpuRegs.GPR.n.a0.UL[0]]);
		}
	}

	// 216 in the app: long blocks if the buffer's mode says; made again without them if one would hold COP2 code (below).
	bool forja_trace_allowed = s_forja_trace_active;
	// 407 in the app: a block of a wait of several blocks is not made long: its jump back has to be the end of a block of its own.
	if (s_forja_esperas_active && forja_trace_allowed)
	{
		ForjaEsperas::Bucle loop;
		if (ForjaEsperas::Contiene(startpc, ForjaEsperaLee, loop))
			forja_trace_allowed = false;
	}
	s_forja_trace_limit = 0;
forja_trace_retry:
	s_forja_trace_n = 0;
	s_forja_region_n = s_forja_region_out_n = 0; // 502 in the app
	s_forja_trace_resume = 0;
	s_forja_trace_start = startpc;
	willbranch3 = 0;

	// go until the next branch
	i = startpc;
	s_nEndBlock = 0xffffffff;
	s_branchTo = -1;

	// Timeout loop speedhack.
	// God of War 2 and other games (e.g. NFS series) have these timeout loops which just spin for a few thousand
	// iterations, usually after kicking something which results in an IRQ, but instead of cancelling the loop,
	// they just let it finish anyway. Such loops look like:
	//
	//   00186D6C addiu  v0,v0, -0x1
	//   00186D70 nop
	//   00186D74 nop
	//   00186D78 nop
	//   00186D7C nop
	//   00186D80 bne    v0, zero, ->$0x00186D6C
	//   00186D84 nop
	//
	// Skipping them entirely seems to have no negative effects, but we skip cycles based on the incoming value
	// if the register being decremented, which appears to vary. So far I haven't seen any which increment instead
	// of decrementing, so we'll limit the test to that to be safe.
	//
	s32 timeout_reg = -1;
	bool is_timeout_loop = true;

	// compile breakpoints as individual blocks
	const int n1 = isBreakpointNeeded(i);
	const int n2 = isMemcheckNeeded(i);
	const int n = std::max<int>(n1, n2);
	if (n != 0)
	{
		s_nEndBlock = i + n * 4;
		goto StartRecomp;
	}

	while (1)
	{
		BASEBLOCK* pblock = PC_GETBLOCK(i);

		// stop before breakpoints
		if (isBreakpointNeeded(i) != 0 || isMemcheckNeeded(i) != 0)
		{
			s_nEndBlock = i;
			break;
		}

		if (i != startpc) // Block size truncation checks.
		{
			if ((i & 0xffc) == 0x0) // breaks blocks at 4k page boundaries
			{
				willbranch3 = 1;
				s_nEndBlock = i;

				eeRecPerfLog.Write("Pagesplit @ %08X : size=%d insts", startpc, (i - startpc) / 4);
				break;
			}

			if (pblock->GetFnptr() != (uptr)JITCompile || i == s_forja_trace_limit)
			{
				willbranch3 = 1;
				s_nEndBlock = i;
				break;
			}
		}

		//HUH ? PSM ? whut ? THIS IS VIRTUAL ACCESS GOD DAMMIT
		cpuRegs.code = *(int*)PSM(i);

		if (is_timeout_loop)
		{
			if ((cpuRegs.code >> 26) == 8 || (cpuRegs.code >> 26) == 9)
			{
				// addi/addiu
				if (timeout_reg >= 0 || _Rs_ != _Rt_ || _Imm_ >= 0)
					is_timeout_loop = false;
				else
					timeout_reg = _Rs_;
			}
			else if ((cpuRegs.code >> 26) == 5)
			{
				// bne
				if (timeout_reg != static_cast<s32>(_Rs_) || _Rt_ != 0 || memRead32(i + 4) != 0)
					is_timeout_loop = false;
			}
			else if (cpuRegs.code != 0)
			{
				is_timeout_loop = false;
			}
		}

		switch (cpuRegs.code >> 26)
		{
			case 0: // special
				if (_Funct_ == 8 || _Funct_ == 9) // JR, JALR
				{
					if (const u32 next = ForjaRegionOut(startpc, i, 0)) // 502 in the app
					{
						i = next;
						continue;
					}
					s_nEndBlock = i + 8;
					goto StartRecomp;
				}
				else if (_Funct_ == 12 || _Funct_ == 13) // SYSCALL, BREAK
				{
					s_nEndBlock = i + 4; // No delay slot.
					goto StartRecomp;
				}
				break;

			case 1: // regimm

				if (_Rt_ < 4 || (_Rt_ >= 16 && _Rt_ < 20))
				{
					if (forja_trace_allowed) // 216 in the app: the block goes on past it
					{
						if (const u32 next = ForjaTraceTry(startpc, i))
						{
							is_timeout_loop = false;
							i = next;
							continue;
						}
					}
					// branches
					s_branchTo = _Imm_ * 4 + i + 4;
					if (s_branchTo > startpc && s_branchTo < i)
						s_nEndBlock = ForjaTraceLoopEnd(s_branchTo); // 216 in the app (was s_branchTo)
					else
						s_nEndBlock = i + 8;

					goto StartRecomp;
				}
				break;

			case 2: // J
			case 3: // JAL
				s_branchTo = (_InstrucTarget_ << 2) | ((i + 4) & 0xf0000000);
				if (const u32 next = ForjaRegionOut(startpc, i, (cpuRegs.code >> 26) == 2 ? s_branchTo : 0)) // 502 in the app
				{
					s_branchTo = -1;
					i = next;
					continue;
				}
				s_nEndBlock = i + 8;
				goto StartRecomp;

			// branches
			case 4:
			case 5:
			case 6:
			case 7:
			case 20:
			case 21:
			case 22:
			case 23:
				if (forja_trace_allowed) // 216 in the app: the block goes on past it (not the likely ones: ForjaTraceTry)
				{
					if (const u32 next = ForjaTraceTry(startpc, i))
					{
						is_timeout_loop = false;
						i = next;
						continue;
					}
				}
				if ((cpuRegs.code >> 26) == 4 && _Rs_ == _Rt_) // 502 in the app: a "b"
				{
					if (const u32 next = ForjaRegionOut(startpc, i, _Imm_ * 4 + i + 4))
					{
						i = next;
						continue;
					}
				}
				s_branchTo = _Imm_ * 4 + i + 4;
				if (s_branchTo > startpc && s_branchTo < i)
					s_nEndBlock = ForjaTraceLoopEnd(s_branchTo); // 216 in the app (was s_branchTo)
				else
					s_nEndBlock = i + 8;

				goto StartRecomp;

			case 16: // cp0
				if (_Rs_ == 16)
				{
					if (_Funct_ == 24) // eret
					{
						s_nEndBlock = i + 4;
						goto StartRecomp;
					}
				}
				// Fall through!
				// COP0's branch opcodes line up with COP1 and COP2's

			case 17: // cp1
			case 18: // cp2
				if (_Rs_ == 8)
				{
					// BC1F, BC1T, BC1FL, BC1TL
					// BC2F, BC2T, BC2FL, BC2TL
					if (forja_trace_allowed && s_forja_trace_mode >= 4) // 504 in the app: BC1's
					{
						if (const u32 next = ForjaTraceTry(startpc, i))
						{
							is_timeout_loop = false;
							i = next;
							continue;
						}
					}
					s_branchTo = _Imm_ * 4 + i + 4;
					if (s_branchTo > startpc && s_branchTo < i)
						s_nEndBlock = ForjaTraceLoopEnd(s_branchTo); // 216 in the app (was s_branchTo)
					else
						s_nEndBlock = i + 8;

					goto StartRecomp;
				}
				break;
		}

		i += 4;
	}

StartRecomp:

	// 216 in the app: a long block with COP2 code in it is made again the old way (COP2MicroFinishPass and the flag pass look along the
	// block as if it ran straight through).
	if (s_forja_trace_n)
	{
		bool cop2 = false;
		u32 p = startpc;
		for (; p < s_nEndBlock && !cop2; p += 4)
		{
			const u32 op = *(u32*)PSM(p) >> 26;
			cop2 = op == 022 || op == 066 || op == 076;
		}
		if (cop2)
		{
			// 503 in the app, with "Regiones": the block ends at the first of them if some branch is kept before it (once: a "b" may go over it).
			if (s_forja_trace_mode >= 3 && s_forja_trace_limit == 0 && p - 4 >= s_forja_trace_pc[0] + 8)
				s_forja_trace_limit = p - 4;
			else
			{
				s_forja_trace_limit = 0;
				forja_trace_allowed = false;
			}
			goto forja_trace_retry;
		}
	}

	// The idea here is that as long as a loop doesn't write to a register it's already read
	// (excepting registers initialised with constants or memory loads) or use any instructions
	// which alter the machine state apart from registers, it will do the same thing on every
	// iteration.
	s_nBlockFF = false;
	s_orbis_ff_ext = false;
	s_ps4_multiblock_wait = false;
	s_ps4_multiblock_wait_config = 0;
	s_forja_espera = false; // 407 in the app
	s_ps4_bytecopy_loop = false;
	s_ps4_bytecopy_config = 0;
	s_ps4_bytecopy_native = nullptr;
	if (s_branchTo == startpc)
	{
		// PS5 port (vk-285-126, AI-assisted): the rule below, as a function of `wider`. Upstream only treats a
		// loaded register as "initialised by a memory load" when the load's base register was itself set in the
		// loop, so a loop like GTA Vice City's frame wait with its 60 FPS patch,
		//     lw v0, -4836(gp); slti v0, v0, 1; bnez v0, <the lw>
		// fails at the slti (it reads and writes v0) and runs every iteration: at EE Cycle Rate 3 it was ~2 ms of
		// each 16.7 ms frame on the EE thread at a busy spot (EE thread at 99-100%). The same shape polls DMA and
		// other status registers through a base set before the loop (lw v0, 0(v1); andi v0, v0, 0x100; bnez v0).
		// The wider rule (only tried on a block upstream's rule turned down) also marks a full load's destination
		// as loaded when its base register is not written anywhere in the loop: not before the load (`writes`),
		// and not after it, since every write is then checked against `reads` -- also on the paths that upstream
		// lets through without the check, so a list walk like
		//     lw v0, 0(a2); lw v1, 8(v0); bne v1, a1, <the first lw>; addiu a2, v0, 8
		// stays a normal loop. The address is then the same every iteration and the loop's registers are a
		// function of memory, as upstream's rule requires. Partial loads (LWL/LWR/LDL/LDR) keep part of the old
		// value and are left as upstream. flags/waitloop_upstream switches the wider rule off for blocks compiled
		// after it (a savestate load recompiles everything).
		const auto detect = [startpc](bool wider) -> bool {
			u32 reads = 0, loads = 1, writes = 0;
			for (u32 pc = startpc; pc < s_nEndBlock; pc += 4)
			{
				if (pc == s_nEndBlock - 8)
					continue;
				cpuRegs.code = *(u32*)PSM(pc);
				// nop
				if (cpuRegs.code == 0)
					continue;
				// cache, sync
				else if (_Opcode_ == 057 || (_Opcode_ == 0 && _Funct_ == 017))
					continue;
				// imm arithmetic
				else if ((_Opcode_ & 070) == 010 || (_Opcode_ & 076) == 030)
				{
					if (loads & 1 << _Rs_)
					{
						if (wider && (reads & 1 << _Rt_))
							return false;
						writes |= 1 << _Rt_;
						loads |= 1 << _Rt_;
						continue;
					}
					writes |= 1 << _Rt_;
					reads |= 1 << _Rs_;
					if (reads & 1 << _Rt_)
						return false;
				}
				// common register arithmetic instructions
				else if (_Opcode_ == 0 && (_Funct_ & 060) == 040 && (_Funct_ & 076) != 050)
				{
					if (loads & 1 << _Rs_ && loads & 1 << _Rt_)
					{
						if (wider && (reads & 1 << _Rd_))
							return false;
						writes |= 1 << _Rd_;
						loads |= 1 << _Rd_;
						continue;
					}
					writes |= 1 << _Rd_;
					reads |= 1 << _Rs_ | 1 << _Rt_;
					if (reads & 1 << _Rd_)
						return false;
				}
				// loads
				else if ((_Opcode_ & 070) == 040 || (_Opcode_ & 076) == 032 || _Opcode_ == 067)
				{
					const bool base_unwritten = !(writes & 1 << _Rs_);
					if (loads & 1 << _Rs_)
					{
						if (wider && (reads & 1 << _Rt_))
							return false;
						writes |= 1 << _Rt_;
						loads |= 1 << _Rt_;
						continue;
					}
					writes |= 1 << _Rt_;
					reads |= 1 << _Rs_;
					if (reads & 1 << _Rt_)
						return false;
					// vk-285-126: LB LH LW LBU LHU LWU LD (not LWL 042, LWR 046, LDL/LDR 032/033)
					if (wider && base_unwritten && _Opcode_ != 042 && _Opcode_ != 046 && (_Opcode_ & 076) != 032)
						loads |= 1 << _Rt_;
				}
				// mfc*, cfc*
				else if ((_Opcode_ & 074) == 020 && _Rs_ < 4)
				{
					if (wider && (reads & 1 << _Rt_))
						return false;
					writes |= 1 << _Rt_;
					loads |= 1 << _Rt_;
				}
				else
					return false;
			}
			return true;
		};

		s_nBlockFF = detect(false);
		if (!s_nBlockFF && g_orbis_waitloop_ext.load(std::memory_order_relaxed) && detect(true))
		{
			s_nBlockFF = true;
			s_orbis_ff_ext = true;
			g_orbis_waitloop_ext_blocks++;
		}
	}
	else
	{
		is_timeout_loop = false;
	}

#if defined(PCSX2_PS4_VM_BOOT)
	// (AI-assisted) Recognize a two-block DMA wait used by PS2 software video
	// decoders. Its first block checks/increments a timeout counter and its
	// second block polls one EE hardware register. The ordinary wait-loop rule
	// only sees the second block because its back edge targets the first block.
	if (s_branchTo + 12 == startpc && s_nEndBlock == startpc + 16 && s_branchTo >= 24)
	{
		const u32 compare = memRead32(s_branchTo);
		const u32 exit_branch = memRead32(s_branchTo + 4);
		const u32 increment = memRead32(s_branchTo + 8);
		const u32 load = memRead32(startpc);
		const u32 mask = memRead32(startpc + 4);
		const u32 back_branch = memRead32(startpc + 8);
		const u32 delay = memRead32(startpc + 12);
		const auto opcode = [](u32 instruction) { return instruction >> 26; };
		const auto rs = [](u32 instruction) { return (instruction >> 21) & 31; };
		const auto rt = [](u32 instruction) { return (instruction >> 16) & 31; };
		const auto rd = [](u32 instruction) { return (instruction >> 11) & 31; };
		const auto funct = [](u32 instruction) { return instruction & 63; };
		const auto branch_target = [](u32 address, u32 instruction) {
			return address + 4 + static_cast<s32>(static_cast<s16>(instruction & 0xffff)) * 4;
		};

		const u32 value_reg = rt(compare);
		const u32 temp_reg = rd(compare);
		const u32 limit_reg = rs(compare);
		const u32 counter_reg = rt(increment);
		const u32 base_reg = rs(load);
		const u32 status_reg = rt(load);
		const bool delay_copies_counter = opcode(delay) == 0 && rd(delay) == temp_reg &&
		                                  (funct(delay) == 0x21 || funct(delay) == 0x25 || funct(delay) == 0x2d) &&
		                                  ((rs(delay) == counter_reg && rt(delay) == 0) || (rt(delay) == counter_reg && rs(delay) == 0));
		const bool shape_matches = opcode(compare) == 0 && funct(compare) == 0x2b && value_reg == temp_reg &&
		                           temp_reg != 0 && limit_reg != 0 && opcode(exit_branch) == 5 && rs(exit_branch) == temp_reg &&
		                           rt(exit_branch) == 0 && branch_target(s_branchTo + 4, exit_branch) >= s_nEndBlock &&
		                           opcode(increment) == 9 && rs(increment) == counter_reg && counter_reg != 0 &&
		                           static_cast<s16>(increment & 0xffff) == 1 && opcode(load) == 0x23 && base_reg != 0 &&
		                           status_reg != 0 && opcode(mask) == 0x0c && rs(mask) == status_reg && rt(mask) == status_reg &&
		                           (mask & 0xffff) != 0 && opcode(back_branch) == 5 && rs(back_branch) == status_reg &&
		                           rt(back_branch) == 0 && branch_target(startpc + 8, back_branch) == s_branchTo && delay_copies_counter;

		bool hardware_base = false;
		bool limit_initialized = false;
		bool base_lui_seen = false;
		if (shape_matches)
		{
			for (u32 address = s_branchTo - 24; address < s_branchTo; address += 4)
			{
				const u32 instruction = memRead32(address);
				if (opcode(instruction) == 0x0f && rt(instruction) == base_reg && (instruction & 0xffff) == 0x1000)
					base_lui_seen = true;
				else if (base_lui_seen && opcode(instruction) == 0x0d && rs(instruction) == base_reg && rt(instruction) == base_reg)
				{
					const u32 hardware_address = 0x10000000U | (instruction & 0xffff);
					const s32 load_offset = static_cast<s16>(load & 0xffff);
					hardware_base = hardware_address + load_offset >= 0x10000000U &&
					                hardware_address + load_offset < 0x10010000U;
				}
				if (opcode(instruction) == 0x0f && rt(instruction) == limit_reg)
					limit_initialized = true;
			}
		}

		if (shape_matches && hardware_base && limit_initialized)
		{
			const u32 loop_cycles = (s_nEndBlock - s_branchTo) / 4 + 1;
			s_ps4_multiblock_wait = true;
			s_ps4_multiblock_wait_config = counter_reg | (limit_reg << 5) | (loop_cycles << 10);
			++g_ps4_multiblock_wait_blocks;
		}
	}
#endif

	// 407 in the app: the end of this block jumps back to a block before it, and what is in between is a wait (ForjaEsperas.h).
	if (s_forja_esperas_active && !s_nBlockFF && !s_ps4_multiblock_wait && s_branchTo < startpc && s_nEndBlock >= startpc + 8 &&
		ForjaEsperas::Analiza(s_branchTo, s_nEndBlock - 8, ForjaEsperaLee, s_forja_espera_bucle))
	{
		// 535 in the app: its place, the same one when the block is translated again. No room left: the loop goes as the game's.
		u32 k = 0;
		while (k < s_forja_espera_usados &&
			   (s_forja_espera_lugares[k].salto != s_forja_espera_bucle.salto || s_forja_espera_lugares[k].inicio != s_forja_espera_bucle.inicio))
			k++;
		if (k < std::size(s_forja_espera_lugares))
		{
			s_forja_espera = true;
			s_forja_espera_lugar = &s_forja_espera_lugares[k];
			*s_forja_espera_lugar = {0, 0, s_forja_espera_bucle.inicio, s_forja_espera_bucle.salto};
			s_forja_espera_usados = std::max(s_forja_espera_usados, k + 1);
		}
		if (g_forja_espera_bloques.fetch_add(1, std::memory_order_relaxed) < 24)
			Console.WriteLn("Wait loop (407 in the app): 0x%08x-0x%08x, %u instructions%s", s_forja_espera_bucle.inicio, s_forja_espera_bucle.salto,
				s_forja_espera_bucle.n, s_forja_espera_bucle.llamada ? ", some rounds call" : "");
	}

#if defined(PCSX2_PS4_VM_BOOT)
	// (AI-assisted) Match an exact forward copy; keep the original instructions
	// as a fallback for short runs, unusual mappings and noncanonical limits.
	if (g_ps4_bytecopy_fusion && g_ps4_skip_smc_checks && s_branchTo == startpc && s_nEndBlock == startpc + 24)
	{
		const u32 load = memRead32(startpc);
		const u32 decrement = memRead32(startpc + 4);
		const u32 source_increment = memRead32(startpc + 8);
		const u32 store = memRead32(startpc + 12);
		const u32 branch = memRead32(startpc + 16);
		const u32 destination_increment = memRead32(startpc + 20);
		const auto opcode = [](u32 instruction) { return instruction >> 26; };
		const auto rs = [](u32 instruction) { return (instruction >> 21) & 31; };
		const auto rt = [](u32 instruction) { return (instruction >> 16) & 31; };
		const auto branch_target = [](u32 address, u32 instruction) {
			return address + 4 + static_cast<s32>(static_cast<s16>(instruction & 0xffff)) * 4;
		};

		const u32 value_reg = rt(load);
		const u32 source_reg = rs(load);
		const u32 count_reg = rt(decrement);
		const u32 destination_reg = rs(store);
		const u32 limit_reg = rt(branch);
		const bool distinct_nonzero_registers = value_reg != 0 && source_reg != 0 && count_reg != 0 &&
		                                        destination_reg != 0 && limit_reg != 0 && value_reg != source_reg &&
		                                        value_reg != count_reg && value_reg != destination_reg && value_reg != limit_reg &&
		                                        source_reg != count_reg && source_reg != destination_reg && source_reg != limit_reg &&
		                                        count_reg != destination_reg && count_reg != limit_reg && destination_reg != limit_reg;
		const bool shape_matches = opcode(load) == 0x24 && static_cast<s16>(load & 0xffff) == 0 &&
		                           opcode(decrement) == 9 && rs(decrement) == count_reg &&
		                           static_cast<s16>(decrement & 0xffff) == -1 &&
		                           opcode(source_increment) == 9 && rs(source_increment) == source_reg &&
		                           rt(source_increment) == source_reg && static_cast<s16>(source_increment & 0xffff) == 1 &&
		                           opcode(store) == 0x28 && rt(store) == value_reg &&
		                           static_cast<s16>(store & 0xffff) == 0 && opcode(branch) == 5 &&
		                           rs(branch) == count_reg && branch_target(startpc + 16, branch) == startpc &&
		                           opcode(destination_increment) == 9 && rs(destination_increment) == destination_reg &&
		                           rt(destination_increment) == destination_reg &&
		                           static_cast<s16>(destination_increment & 0xffff) == 1;

		if (distinct_nonzero_registers && shape_matches && !s_forja_cycle_patchable) // compilation 128: its cycles are fixed in its word
		{
			// (AI-assisted) Match the opcode table and normal JIT scaling, including
			// load/store and branch costs (66 fixed-point units, not six cycles).
			u32 fixed_cycles = 0;
			for (const u32 instruction : {load, decrement, source_increment, store, branch, destination_increment})
				fixed_cycles += R5900::GetInstruction(instruction).cycles;
			fixed_cycles *= 2 - ((cpuRegs.CP0.n.Config >> 18) & 1);
			const u32 saved_cycles = s_nBlockCycles;
			s_nBlockCycles = fixed_cycles;
			const u32 loop_cycles = scaleblockcycles_calculation();
			s_nBlockCycles = saved_cycles;
			if (loop_cycles < 128)
			{
				s_ps4_bytecopy_loop = true;
				s_ps4_bytecopy_config = value_reg | (count_reg << 5) | (source_reg << 10) |
				                        (destination_reg << 15) | (limit_reg << 20) | (loop_cycles << 25);
				++g_ps4_bytecopy_blocks;
			}
		}
	}
#endif

	// 216 in the app: a long block is none of the special loops above (their rules look at the block's last branch and its size as if it
	// were the only one); it stays a normal block.
	if (s_forja_trace_n)
	{
		s_nBlockFF = false;
		s_orbis_ff_ext = false;
		s_ps4_multiblock_wait = false;
		s_forja_espera = false;
		s_ps4_bytecopy_loop = false;
		is_timeout_loop = false;
		g_forja_trace_blocks.fetch_add(1, std::memory_order_relaxed);
		g_forja_trace_kept.fetch_add(s_forja_trace_n, std::memory_order_relaxed);
	}

	// 600 in the app: any other jump back that may be a wait's, of a long block too. The blocks are the same ones with it or without.
	s_forja_exactas_codigo++;
	s_forja_exacta_lugar = nullptr;
	if (s_forja_exactas_active && !s_nBlockFF && !s_ps4_multiblock_wait && !s_forja_espera && !s_ps4_bytecopy_loop && !is_timeout_loop &&
		s_branchTo != 0xffffffffu && s_branchTo <= startpc && s_nEndBlock >= startpc + 8)
		s_forja_exacta_lugar = ForjaExactaLugar(s_branchTo, s_nEndBlock - 8);

	// rec info //
	bool has_cop2_instructions = false;
	{
		if (s_nInstCacheSize < (s_nEndBlock - startpc) / 4 + 1)
		{
			free(s_pInstCache);
			s_nInstCacheSize = (s_nEndBlock - startpc) / 4 + 10;
			s_pInstCache = (EEINST*)malloc(sizeof(EEINST) * s_nInstCacheSize);
			pxAssert(s_pInstCache != NULL);
		}

		EEINST* pcur = s_pInstCache + (s_nEndBlock - startpc) / 4;
		_recClearInst(pcur);
		pcur->info = 0;

		for (i = s_nEndBlock; i > startpc; i -= 4)
		{
			if (s_forja_region_n && ForjaRegionLive(i - 4, pcur)) // 502 in the app
				continue;
			if (s_forja_trace_n) // 216 in the app
			{
				const int what = ForjaTraceWhat(i - 4);
				if (what == 1)
				{
					// code a kept "b" goes over: not run on this path, the state passes through it
					pcur[-1] = pcur[0];
					pcur--;
					continue;
				}
				if (what == 2 && !ForjaRegionTakenLive(i - 8, pcur)) // 502 in the app
					ForjaTraceAllLive(pcur); // after this delay slot the taken side leaves the block: everything is live there
			}
			cpuRegs.code = *(int*)PSM(i - 4);
			pcur[-1] = pcur[0];
			recBackpropBSC(cpuRegs.code, pcur - 1, pcur);
			pcur--;

			if (s_forja_region_n) // 502 in the app: for the branches to it
				ForjaRegionKeepLive(i - 4, pcur);

			has_cop2_instructions |= (_Opcode_ == 022 || _Opcode_ == 066 || _Opcode_ == 076);
		}
	}

	// eventually we'll want to have a vector of passes or something.
	if (has_cop2_instructions)
	{
		// 425 in the app: this block reads flags from before it: every block again, with them. Made ahead of the game (ForjaCodeAhead), the
		// reset waits for that to end (428: and then the EE leaves the recompiled code for it).
		if (!s_forja_vu0_needed && ForjaVu0ReadsEarlierFlags(startpc, s_nEndBlock))
		{
			ForjaVu0FlagsNeeded("EE block", startpc);
			if (g_forja_vu0_lazy_active && !s_fca.compiling)
			{
				xCallWrap = nullptr;
				recRecompile(startpc);
				return;
			}
		}

		COP2MicroFinishPass().Run(startpc, s_nEndBlock, s_pInstCache + 1);

		if (EmuConfig.Speedhacks.vuFlagHack)
			COP2FlagHackPass().Run(startpc, s_nEndBlock, s_pInstCache + 1);
	}

#ifdef DUMP_BLOCKS
	ZydisDecoder disas_decoder;
	ZydisDecoderInit(&disas_decoder, ZYDIS_MACHINE_MODE_LONG_64, ZYDIS_STACK_WIDTH_64);

	ZydisFormatter disas_formatter;
	ZydisFormatterInit(&disas_formatter, ZYDIS_FORMATTER_STYLE_INTEL);

	s_old_print_address = (ZydisFormatterFunc)&ZydisFormatterPrintAddressAbsolute;
	ZydisFormatterSetHook(&disas_formatter, ZYDIS_FORMATTER_FUNC_PRINT_ADDRESS_ABS, (const void**)&s_old_print_address);
	s_old_print_disp = (ZydisFormatterFunc)&ZydisFormatterPrintDisplacement;
	ZydisFormatterSetHook(&disas_formatter, ZYDIS_FORMATTER_FUNC_PRINT_DISP, (const void**)&s_old_print_disp);

#if 0
	const bool dump_block = (startpc == 0x00000000);
#elif 1
	const bool dump_block = true;
#else
	const bool dump_block = false;
#endif
#endif

	// Detect and handle self-modified code
	memory_protect_recompiled_code(startpc, (s_nEndBlock - startpc) >> 2);

	// Skip Recompilation if sceMpegIsEnd Pattern detected
	const bool doRecompilation = s_ps4_bytecopy_loop ||
	                             ((s_forja_trace_n || !skipMPEG_By_Pattern(startpc)) && // 216 in the app: a long block is not that pattern
	                                 !recSkipTimeoutLoop(timeout_reg, is_timeout_loop));

#if defined(PCSX2_PS4_VM_BOOT)
	if (s_ps4_bytecopy_loop)
	{
		iFlushCall(FLUSH_EVERYTHING | FLUSH_PC);
		// (AI-assisted) Let the helper consume the final short batch before the
		// event check; this avoids re-entering C++ once per remaining byte.
		if (g_forja_short_exits_active) // 423 in the app
			xTEST(x86Emitter::r11, x86Emitter::r11);
		else
		{
		xMOV(rax, ptr64[&cpuRegs.cycle]);
		xSUB(rax, ptr64[&cpuRegs.nextEventCycle]);
		}
		xForwardJump32 short_deadline(Jcc_Unsigned);
		xFastCall((void*)PS4FastByteCopyLoop, s_ps4_bytecopy_config);
		xTEST(eax, eax);
		xForwardJump32 native_copy(Jcc_Zero);
		// (AI-assisted) The helper already accounted for executed cycles. Do not
		// process events early just because a copy ended or reached a page edge.
		if (g_forja_short_exits_active) // 423 in the app
			xTEST(x86Emitter::r11, x86Emitter::r11);
		else
		{
		xMOV(rax, ptr64[&cpuRegs.cycle]);
		xSUB(rax, ptr64[&cpuRegs.nextEventCycle]);
		}
		xJS(DispatcherReg);
		xJMP((void*)DispatcherEvent);
		short_deadline.SetTarget();
		xADD(ptr64[&g_ps4_bytecopy_deadline], 1);
		native_copy.SetTarget();
		s_ps4_bytecopy_native = xGetPtr();
	}
#endif
#if defined(PCSX2_PS4_VM_BOOT)
	if (const int key = ForjaIsNameKey(startpc); key >= 0) // 437 in the app
	{
		xFastCall((void*)ForjaNameKey, static_cast<u32>(key));
		xTEST(eax, eax);
		xForwardJump32 left(Jcc_Zero);
		// back to the caller, as SetBranchReg
		xMOV(edx, ptr32[&cpuRegs.GPR.n.ra.UL[0]]);
		xTEST(x86Emitter::r11, x86Emitter::r11);
		if (s_forja_return_stack) // 493 in the app
			ForjaReturn();
		else
		{
		xForwardJump32 event(Jcc_Unsigned);
		xMOV(eax, edx);
		xSHR(eax, 16);
		xMOV(rcx, ptrNative[xComplexAddress(rcx, recLUT, rax * wordsize)]);
		xJMP(ptrNative[rdx * (wordsize / 4) + rcx]);
		event.SetTarget();
		xMOV(ptr32[&cpuRegs.pc], edx);
		xJMP(DispatcherEvent);
		}
		left.SetTarget();
		ProbeLog("Hand-written function (437 in the app): the key of a name, at 0x%08x\n", startpc);
	}
	else if (const int mine = ForjaManoBusca(startpc); mine >= 0) // 507 in the app
	{
		const auto through_table = [] { // to the PC in edx, with the counter's flags just taken
			xForwardJump32 event(Jcc_Unsigned);
			xMOV(eax, edx);
			xSHR(eax, 16);
			xMOV(rcx, ptrNative[xComplexAddress(rcx, recLUT, rax * wordsize)]);
			xJMP(ptrNative[rdx * (wordsize / 4) + rcx]);
			event.SetTarget();
			xMOV(ptr32[&cpuRegs.pc], edx);
			xJMP(DispatcherEvent);
		};
		xFastCall((void*)ForjaManoHaz, mine);
		xCMP(eax, 1);
		xForwardJump32 left(Jcc_Below);
		xForwardJump32 inside(Jcc_Above);
		xMOV(edx, ptr32[&cpuRegs.GPR.n.ra.UL[0]]);
		xTEST(x86Emitter::r11, x86Emitter::r11);
		if (s_forja_return_stack)
			ForjaReturn();
		else
			through_table();
		inside.SetTarget(); // it went part of the way
		xMOV(edx, eax);
		xTEST(x86Emitter::r11, x86Emitter::r11);
		through_table();
		left.SetTarget();
		ProbeLog("Hand-written function (507 in the app): %s, at 0x%08x\n", s_forja_mano[mine].f->nombre, startpc);
	}
#endif
	if (doRecompilation)
	{
		// Finally: Generate x86 recompiled code!
		g_pCurInstInfo = s_pInstCache;
		while (s_forja_region_n ? ForjaRegionStep(startpc) : (!g_branch && pc < s_nEndBlock)) // 502 in the app: the first side
		{
#if defined(PCSX2_PS4_VM_BOOT)
			if (g_forja_ee_counts && std::find(s_forja_trace_next, s_forja_trace_next + s_forja_trace_n, pc) != s_forja_trace_next + s_forja_trace_n)
				ForjaCountPass(pc);
#endif
#ifdef DUMP_BLOCKS
			if (dump_block)
			{
				std::string disasm;
				disR5900Fasm(disasm, *(u32*)PSM(pc), pc, false);
				fprintf(stderr, "Compiling %08X %s\n", pc, disasm.c_str());

				const u8* inst_start = x86Ptr;
				recompileNextInstruction(false, false);

				const u8* inst_ptr = inst_start;
				ZyanUSize inst_length = static_cast<ZyanUSize>(x86Ptr - inst_start);

				ZydisDecodedInstruction instruction;
				ZydisDecodedOperand operands[ZYDIS_MAX_OPERAND_COUNT];

				while (ZYAN_SUCCESS(ZydisDecoderDecodeFull(&disas_decoder, inst_ptr, inst_length, &instruction, operands)))
				{
					char buffer[256];
					ZyanStatus status = ZydisFormatterFormatInstruction(
						&disas_formatter,
						&instruction,
						operands,
						instruction.operand_count,
						buffer,
						sizeof(buffer),
						reinterpret_cast<ZyanU64>(inst_ptr),
						nullptr);

					if (ZYAN_SUCCESS(status))
						std::fprintf(stderr, "    %016" PRIX64 "    %s\n", reinterpret_cast<u64>(inst_ptr), buffer);

					inst_ptr += instruction.length;
					inst_length -= instruction.length;
				}
			}
			else
			{
				recompileNextInstruction(false, false);
			}
#else
			recompileNextInstruction(false, false); // For the love of recursion, batman!
#endif
		}
	}

	pxAssert((pc - startpc) >> 2 <= 0xffff);
	s_pCurBlockEx->size = (pc - startpc) >> 2;
	s_forja_longest_block = std::max(s_forja_longest_block, pc - startpc); // 421 in the app
	ForjaCodeAheadRecord(startpc, (pc - startpc) >> 2); // compilation 132

	if (HWADDR(pc) <= Ps2MemSize::ExposedRam)
	{
		BASEBLOCKEX* oldBlock;
		int i;

		i = recBlocks.LastIndex(HWADDR(pc) - 4);
		while ((oldBlock = recBlocks[i--]))
		{
			if (oldBlock == s_pCurBlockEx)
				continue;
			if (oldBlock->startpc >= HWADDR(pc))
				continue;
			// 421 in the app: as in recClear, a long block further back may still reach this one, but none further than the longest (the 216
			// went over every block of the game before this one, for each block made).
			if (oldBlock->startpc + s_forja_longest_block <= HWADDR(startpc))
				break;
			if ((oldBlock->startpc + oldBlock->size * 4) <= HWADDR(startpc))
				continue;

			if (memcmp(&recRAMCopy[oldBlock->startpc], PSM(oldBlock->startpc),
					oldBlock->size * 4))
			{
				recClear(startpc, (pc - startpc) / 4);
				s_pCurBlockEx = recBlocks.Get(HWADDR(startpc));
				pxAssert(s_pCurBlockEx->startpc == HWADDR(startpc));
				break;
			}
		}

		memcpy(&recRAMCopy[HWADDR(startpc)], PSM(startpc), pc - startpc);
		ForjaNoteLoose(HWADDR(startpc), pc - startpc); // 559
	}

	s_pCurBlock->SetFnptr((uptr)recPtr);
	if (0)
		printf("[dbg] rec: block store fnptr=%p (entry@%p)\n", (void*)recPtr, (void*)s_pCurBlock); // Orbis: no fflush (hot path)

	if (!(pc & 0x10000000))
		maxrecmem = std::max((pc & ~0xa0000000), maxrecmem);

	if (g_branch == 2)
	{
		// Branch type 2 - This is how I "think" this works (air):
		// Performs a branch/event test but does not actually "break" the block.
		// This allows exceptions to be raised, and is thus sufficient for
		// certain types of things like SYSCALL, EI, etc.  but it is not sufficient
		// for actual branching instructions.

		iFlushCall(FLUSH_EVERYTHING);
		iBranchTest();
	}
	else
	{
		if (g_branch)
			pxAssert(!willbranch3);

		if (willbranch3 || !g_branch)
		{

			iFlushCall(FLUSH_EVERYTHING);

			// Split Block concatenation mode.
			// This code is run when blocks are split either to keep block sizes manageable
			// or because we're crossing a 4k page protection boundary in ps2 mem.  The latter
			// case can result in very short blocks which should not issue branch tests for
			// performance reasons.

			const int numinsts = (pc - startpc) / 4;
			if (numinsts > 6)
				SetBranchImm(pc);
			else if (g_forja_short_exits_active) // 423 in the app
			{
				ForjaCycleAdd(x86Emitter::r11);
				ForjaShortLink(pc, Jcc_Unconditional);
			}
			else
			{
				xMOV(ptr32[&cpuRegs.pc], pc);
				if (g_forja_cycle_reg_active) // 215 in the app
				{
					ForjaCycleRegSync();
					ForjaCycleAdd(r11);
					xMOV(ptr64[&cpuRegs.cycle], r11);
				}
				else
				ForjaCycleAdd(ptr64[&cpuRegs.cycle]); // compilation 128
				recBlocks.Link(HWADDR(pc), xJcc32());
			}
		}
	}

	if (s_forja_region_n) // 502 in the app
		ForjaRegionRest();

	xCallWrap = nullptr; // 423 in the app
	pxAssert(xGetPtr() < SysMemory::GetEERecEnd());

	s_pCurBlockEx->x86size = static_cast<u32>(xGetPtr() - recPtr);

#if defined(PCSX2_PS4_VM_EE_BLOCK_PROFILE)
	// (AI-assisted) Registration runs while compiling, outside the generated
	// guest hot path. The sampled helper can then weight entries by block size.
	PS4EEHotspots::RegisterBlock(s_pCurBlockEx->startpc, s_pCurBlockEx->size, s_pCurBlockEx->x86size);
#endif

#if 0
	// Example: Dump both x86/EE code
	if (startpc == 0x456630) {
		iDumpBlock(s_pCurBlockEx->startpc, s_pCurBlockEx->size*4, s_pCurBlockEx->fnptr, s_pCurBlockEx->x86size);
	}
#endif
	Perf::ee.RegisterPC((void*)s_pCurBlockEx->fnptr, s_pCurBlockEx->x86size, s_pCurBlockEx->startpc);

	if (0)
		printf("[dbg] blk: pc=%08x fnptr=%p x86size=%u insns=%u\n", s_pCurBlockEx->startpc, (void*)s_pCurBlockEx->fnptr, s_pCurBlockEx->x86size, s_pCurBlockEx->size);
	// 321 in the app: out, two leftover diagnostics: a printf of four fixed blocks (it copied the system's low-address code words
	// to the log) and the "Survey: vmap LEA" (it walked each new block's x86 and flushed stdout on every translation).
	recPtr = xGetPtr();

	pxAssert((g_cpuHasConstReg & g_cpuFlushedConstReg) == g_cpuHasConstReg);

	s_pCurBlock = nullptr;
	s_pCurBlockEx = nullptr;
}

R5900cpu recCpu = {
	recReserve,
	recShutdown,

	recResetEE,
	recStep,
	recExecute,

	recSafeExitExecution,
	recCancelInstruction,
	recClear};
