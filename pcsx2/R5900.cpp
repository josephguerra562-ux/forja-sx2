// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#include "Common.h"
#if defined(PCSX2_PS4)
#include "ForjaVifThread.h" // 195 in the app, "VIF en su hilo"
#endif
#include "OrbisEEDiag.h" // vk-285-100
#include "OrbisEEHle.h" // vk-285-102
#include "OrbisEESema.h" // 241 in the app

#include "common/Path.h"
#include "common/StringUtil.h"
#include "ps2/BiosTools.h"
#include "R5900.h"
#include "R3000A.h"
#include "ps2/pgif.h" // pgif init
#include "VUmicro.h"
#include "COP0.h"
#include "MTVU.h"
#include "VMManager.h"
#if defined(PCSX2_PS4_VM_BOOT)
#include "ps4/core/EEEventProfilePS4.h"
#include "ps4/core/EEHotspotsPS4.h"
#endif

#include "Hardware.h"
#include "IPU/IPUdma.h"

#include "Elfheader.h"
#include "CDVD/CDVD.h"
#include "Patch.h"
#include "GameDatabase.h"
#include "GSDumpReplayer.h"

#include "DebugTools/Breakpoints.h"
#include "DebugTools/MIPSAnalyst.h"
#include "DebugTools/SymbolGuardian.h"
#include "R5900OpcodeTables.h"

// Orbis: stdout is 1MB-buffered; neuter hot-path fflush in this TU (see
// iR5900.cpp). Crash handler flushes first thing (separate TU).
#undef fflush
#define fflush(f) ((void)0)

#include "ForjaIopThread.h" // 336 in the app, "IOP en paralelo"
#include "ForjaParejo.h" // 541 in the app

#include "fmt/format.h"

using namespace R5900;	// for R5900 disasm tools

s32 EEsCycle;		// used to sync the IOP to the EE
u64 EEoCycle;

alignas(16) cpuRegistersPack _cpuRegistersPack;
alignas(16) tlbs tlb[48];
cachedTlbs_t cachedTlbs;

R5900cpu *Cpu = NULL;

static constexpr uint eeWaitCycles = 3072;
// 303 in the app, "Eventos a la larga" (A/B by windows, ps4/vm/main.cpp and HostVM.cpp): with nothing due sooner, the next event test
// 6144 EE cycles on instead of 3072 (and the IOP's own wait 768 IOP cycles instead of 384, R3000A.cpp), but only while the EE sees
// neither VU running (VPU_STAT): a VU1 thread at work raises its flags (FINISH, SIGNAL, LABEL, E/T bit) at any moment and the EE takes
// them at its event tests (the 2026-11-26 worry in informes/SHADOW_RUTA_50_FPS). Bully's EE (the 300/301, at 100 %): ~230,000 event
// tests a second, ~10 % of its thread in them. mode: 0 off, 1 on, 2 A/B; on: this window's side.
int g_forja_ev_long_mode = 0;
u8 g_forja_ev_long_on = 0;
u64 g_forja_ev_long_used = 0, g_forja_ev_long_short = 0;
// 410 in the app (test version), [Forja] EventosHilo: with the IOP in its own thread, the EE's look every 6144 cycles only hands it its cycles
// and takes its notices (~300 a second). GTA San Andreas, Bully and God of War II: 40,000-46,000 of their ~60,000-100,000 event tests a second
// came for nothing else. How many times 3072 then (2: as the 303's).
u32 g_forja_ev_hilo = 2;
// 410 in the app (test version), [Forja] SprSinAviso: the scratchpad's DMA (channels 8 and 9) has its data across at once, as always, and its
// end asked for an event test of its own (GTA 19,000 a second, Bully 11,000-14,000). With this, when nobody takes its interrupt, the end is
// left for whoever looks: the game reads the channel's CHCR (the clock goes to the end: at most 2048 cycles, what its round of waiting
// would have taken), D_STAT or CPCOND0 (its end if it is due, else its event as before), or any event test after its time.
bool g_forja_spr_libre = false;
u32 g_forja_spr_pend = 0; // the channels left so, by bit
u64 g_forja_spr_n[4] = {}; // left without an event, ended by the game's look, its event asked for after all, with an event as before

bool eeEventTestIsActive = false;
EE_intProcessStatus eeRunInterruptScan = INT_NOT_RUNNING;
// PS5 port (vk-285-100): true inside _cpuEventTest_Shared's Instant DMA loop (see Vif1_Dma.cpp OrbisVif1Fuse).
bool g_orbis_instant_dma_loop = false;

u32 g_eeloadMain = 0, g_eeloadExec = 0, g_osdsys_str = 0;

/* I don't know how much space for args there is in the memory block used for args in full boot mode,
but in fast boot mode, the block we use can fit at least 16 argv pointers (varies with BIOS version).
The second EELOAD call during full boot has three built-in arguments ("EELOAD rom0:PS2LOGO <ELF>"),
meaning that only the first 13 game arguments supplied by the user can be added on and passed through.
In fast boot mode, 15 arguments can fit because the only call to EELOAD is "<ELF> <<args>>". */
const int kMaxArgs = 16;
uptr g_argPtrs[kMaxArgs];
#define DEBUG_LAUNCHARG 0 // show lots of helpful console messages as the launch arguments are passed to the game

#if defined(PCSX2_PS4_VM_BOOT_JIT)
void ForjaFpuC(bool to_byte); // x86/iFPU.cpp (496 in the app)
void ForjaFpuLoaded(); // ditto
#endif

extern void ForjaVU1AvisoOtraVez(); // MTVU.cpp
void cpuReset()
{
	ForjaIop::Reinicio(true); // 336 in the app
	ForjaParejo::Reinicio(); // 541 in the app
	std::memset(&cpuRegs, 0, sizeof(cpuRegs));
	std::memset(&fpuRegs, 0, sizeof(fpuRegs));
	std::memset(&tlb, 0, sizeof(tlb));
	cachedTlbs.count = 0;

	cpuRegs.pc				= 0xbfc00000; //set pc reg to stack
	cpuRegs.CP0.n.Config	= 0x440;
	cpuRegs.CP0.n.Status.val= 0x70400004; //0x10900000 <-- wrong; // COP0 enabled | BEV = 1 | TS = 1
	cpuRegs.CP0.n.PRid		= 0x00002e20; // PRevID = Revision ID, same as R5900
	fpuRegs.fprc[0]			= 0x00002e30; // fpu Revision..
	fpuRegs.fprc[31]		= 0x01000001; // fpu Status/Control
#if defined(PCSX2_PS4_VM_BOOT_JIT)
	ForjaFpuLoaded(); // 508 in the app: that is as the PS2 has it (496)
	ForjaFpuC(true);
#endif

	cpuRegs.nextEventCycle = cpuRegs.cycle + 4;
	g_forja_spr_pend = 0; // 412 in the app
	ForjaVU1AvisoOtraVez(); // 707 in the app
	EEsCycle = 0;
	EEoCycle = cpuRegs.cycle;

	psxReset();
	pgifInit();

	extern void Deci2Reset();		// lazy, no good header for it yet.
	Deci2Reset();

	AllowParams1 = !VMManager::Internal::IsFastBootInProgress();
	AllowParams2 = !VMManager::Internal::IsFastBootInProgress();
	ParamsRead = false;

	g_eeloadMain = 0;
	g_eeloadExec = 0;
	g_osdsys_str = 0;

	CBreakPoints::ClearSkipFirst();
}

__ri void cpuException(u32 code, u32 bd)
{
#if !defined(PCSX2_PS4_CORE_PROBE)
	OrbisTidException(bd); // PS5 port (vk-285-102/103): every exception entry (OrbisEEHle.h)
	ForjaSemaException(code); // 241 in the app: an interrupt sends the next WaitSema/SignalSema to the kernel (OrbisEESema.h)
#endif
	bool errLevel2, checkStatus;
	u32 offset = 0;

    cpuRegs.branch = 0;		// Tells the interpreter that an exception occurred during a branch.
	cpuRegs.CP0.n.Cause = code & 0xffff;

	if(cpuRegs.CP0.n.Status.b.ERL == 0)
	{
		//Error Level 0-1
		errLevel2 = false;
		checkStatus = (cpuRegs.CP0.n.Status.b.BEV == 0); //  for TLB/general exceptions

		if (((code & 0x7C) >= 0x8) && ((code & 0x7C) <= 0xC))
			offset = 0x0; //TLB Refill
		else if ((code & 0x7C) == 0x0)
			offset = 0x200; //Interrupt
		else
			offset = 0x180; // Everything else
	}
	else
	{
		//Error Level 2
		errLevel2 = true;
		checkStatus = (cpuRegs.CP0.n.Status.b.DEV == 0); // for perf/debug exceptions

		Console.Error("*PCSX2* FIX ME: Level 2 cpuException");
		if ((code & 0x38000) <= 0x8000 )
		{
			//Reset / NMI
			cpuRegs.pc = 0xBFC00000;
			Console.Warning("Reset request");
			cpuUpdateOperationMode();
			return;
		}
		else if ((code & 0x38000) == 0x10000)
			offset = 0x80; //Performance Counter
		else if ((code & 0x38000) == 0x18000)
			offset = 0x100; //Debug
		else
			Console.Error("Unknown Level 2 Exception!! Cause %x", code);
	}

	if (cpuRegs.CP0.n.Status.b.EXL == 0)
	{
		cpuRegs.CP0.n.Status.b.EXL = 1;
		if (bd)
		{
			Console.Warning("branch delay!!");
			cpuRegs.CP0.n.EPC = cpuRegs.pc - 4;
			cpuRegs.CP0.n.Cause |= 0x80000000;
		}
		else
		{
			cpuRegs.CP0.n.EPC = cpuRegs.pc;
			cpuRegs.CP0.n.Cause &= ~0x80000000;
		}
	}
	else
	{
		offset = 0x180; //Override the cause
		if (errLevel2) Console.Warning("cpuException: Status.EXL = 1 cause %x", code);
	}

	if (checkStatus)
		cpuRegs.pc = 0x80000000 + offset;
	else
		cpuRegs.pc = 0xBFC00200 + offset;

	cpuUpdateOperationMode();
}

void cpuTlbMiss(u32 addr, u32 bd, u32 excode)
{
	// Avoid too much spamming on the interpreter
	if (Cpu != &intCpu || IsDebugBuild) {
		Console.Error("cpuTlbMiss pc:%x, cycl:%llx, addr: %x, status=%x, code=%x",
				cpuRegs.pc, cpuRegs.cycle, addr, cpuRegs.CP0.n.Status.val, excode);
	}

	cpuRegs.CP0.n.BadVAddr = addr;
	cpuRegs.CP0.n.Context &= 0xFF80000F;
	cpuRegs.CP0.n.Context |= (addr >> 9) & 0x007FFFF0;
	cpuRegs.CP0.n.EntryHi = (addr & 0xFFFFE000) | (cpuRegs.CP0.n.EntryHi & 0x1FFF);

	cpuRegs.pc -= 4;
	cpuException(excode, bd);
}

void cpuTlbMissR(u32 addr, u32 bd) {
	cpuTlbMiss(addr, bd, EXC_CODE_TLBL);
}

void cpuTlbMissW(u32 addr, u32 bd) {
	cpuTlbMiss(addr, bd, EXC_CODE_TLBS);
}

// PS5 port (vk-285-90): the bring-up event-rate counters (a modulo and five stores per event test, and a
// counter in CPU_INT, cpuSetEvent and cpuSetNextEventDelta, all printed only under if (0)) are gone; event
// tests are counted once for the [eestat] line (GSRenderer.cpp reads it once a second).
std::atomic<u64> g_orbis_ee_evtests{0};

// 151 in the app, "VIF1 en menos turnos" ([Forja] VifMenosTurnos, set at the game's start by ps4/vm/main.cpp): below this many cycles,
// the VIF1 DMA's next step runs in the same pass of the event scan (CPU_INT). 4 is PCSX2's own rule, for every channel. The steps it
// joined (EE thread), for the heartbeat's line.
std::atomic<s32> g_forja_vif1_fuse{4};
u64 g_forja_vif1_fused = 0;
// Set by vif1Interrupt (Vif1_Dma.cpp) only around the CPU_INT of a step that moved data on. Never around a wait (for PATH2/3, a FLUSH,
// the VU, a stall): a wait joined into the scan would come straight back with nothing changed, and the scan would never end.
bool g_forja_vif1_step = false;
u32 s_forja_vif1_run = 0; // (605: ForjaVifRacha.inl too) joined in a row: past 4096 one step goes back to the scheduler (a safety net)
// 152 in the app: the VIF1 steps of 4 cycles or more not joined, by why: 0 over the limit, 1 a counter due, 2 the IOP owed an event,
// 3 the 4096 in a row, 4 a wait (not a step that moved data). Only with the limit on (EE thread, for the heartbeat).
u64 g_forja_vif1_not_joined[5] = {};

// 206 in the app: what set the deadline the next event test comes at (the caller of the last cpuSetNextEvent that moved it), and that
// deadline: if nextEventCycle no longer matches it, something stored it directly (the recompiler's recBranchCall, cpuSetEvent).
static const char* s_forja_ev_why_file = "EE start";
static int s_forja_ev_why_line = 0;
static u64 s_forja_ev_why_cycle = 0;
std::atomic<int> g_forja_ev_why_on{0};
namespace
{
	constexpr int FORJA_EV_WHY_SLOTS = 256;
	ForjaEvWhyRow s_forja_ev_why[FORJA_EV_WHY_SLOTS] = {};
	u64 s_forja_ev_why_full = 0;
}

// At each event test with the meter on (vm-eventos-razones): one more for what asked for it.
static void ForjaEvWhyCount()
{
	const char* file = s_forja_ev_why_file;
	int line = s_forja_ev_why_line;
	if (cpuRegs.nextEventCycle != s_forja_ev_why_cycle)
	{
		file = "stored directly (recBranchCall: ERET, EI, traps; cpuSetEvent)";
		line = 0;
	}
	u32 h = (static_cast<u32>(reinterpret_cast<uptr>(file) >> 2) * 2654435761u) ^ (static_cast<u32>(line) * 40503u);
	for (int i = 0; i < FORJA_EV_WHY_SLOTS; i++)
	{
		ForjaEvWhyRow& row = s_forja_ev_why[(h + i) & (FORJA_EV_WHY_SLOTS - 1)];
		if (row.file == file && row.line == line)
		{
			row.count++;
			return;
		}
		if (!row.file)
		{
			row.file = file;
			row.line = line;
			row.count = 1;
			return;
		}
	}
	s_forja_ev_why_full++;
}

int ForjaEvWhyTake(ForjaEvWhyRow* rows, int max_rows, u64* counted)
{
	u64 total = s_forja_ev_why_full;
	int n = 0;
	for (ForjaEvWhyRow& row : s_forja_ev_why)
	{
		if (!row.file || !row.count)
			continue;
		total += row.count;
		// keep the busiest max_rows (insertion into the short list, busiest first)
		int at = n < max_rows ? n++ : max_rows;
		while (at > 0 && rows[at - 1].count < row.count)
		{
			if (at < max_rows)
				rows[at] = rows[at - 1];
			at--;
		}
		if (at < max_rows)
			rows[at] = row;
	}
	for (ForjaEvWhyRow& row : s_forja_ev_why)
		row = ForjaEvWhyRow{};
	s_forja_ev_why_full = 0;
	*counted = total;
	return n;
}

// sets a branch test to occur some time from an arbitrary starting point.
__fi void cpuSetNextEvent( u64 startCycle, s32 delta, const char* why_file, int why_line )
{
	// typecast the conditional to signed so that things don't blow up
	// if startCycle is greater than our next branch cycle.

	if( (int)(cpuRegs.nextEventCycle - startCycle) > delta )
	{
		cpuRegs.nextEventCycle = startCycle + delta;
		s_forja_ev_why_file = why_file; // 206 in the app
		s_forja_ev_why_line = why_line;
		s_forja_ev_why_cycle = cpuRegs.nextEventCycle;
	}
}

// sets a branch to occur some time from the current cycle
__fi void cpuSetNextEventDelta( s32 delta, const char* why_file, int why_line )
{
	cpuSetNextEvent( cpuRegs.cycle, delta, why_file, why_line );
}

__fi int cpuGetCycles(int interrupt)
{
	if(interrupt == VU_MTVU_BUSY && (!THREAD_VU1 || INSTANT_VU1))
		return 1;
	else
	{
		const int cycles = (cpuRegs.sCycle[interrupt] + cpuRegs.eCycle[interrupt]) - cpuRegs.cycle;
		return std::max(1, cycles);
	}

}

// tests the cpu cycle against the given start and delta values.
// Returns true if the delta time has passed.
__fi int cpuTestCycle( u64 startCycle, s32 delta )
{
	// typecast the conditional to signed so that things don't explode
	// if the startCycle is ahead of our current cpu cycle.

	return (int)(cpuRegs.cycle - startCycle) >= delta;
}

// tells the EE to run the branch test the next time it gets a chance.
__fi void cpuSetEvent()
{
	cpuRegs.nextEventCycle = cpuRegs.cycle;
}

// PS5 port (vk-285-99): dmastall changed with whole-word stores. With a constant bit the compiler narrowed
// these to byte ANDs/ORs, and CPU_INT's 32-bit load of the word right after (vif1Interrupt's CPU_INT follows
// TESTINT's clear) couldn't take its value from the byte store: it waited for the store to reach the cache,
// behind every older store in the queue. Same bits.
static __fi void OrbisDmaStallStore(u32 value)
{
	*reinterpret_cast<volatile u32*>(&cpuRegs.dmastall) = value;
}

__fi void cpuClearInt( uint i )
{
	pxAssume( i < 32 );
	cpuRegs.interrupt &= ~(1 << i);
	OrbisDmaStallStore(cpuRegs.dmastall & ~(1u << i)); // vk-285-99
}

// 305 in the app: an interrupt still waiting for its time names itself to the meter of what asks for each event test (206; up to the
// 304 all of them were this file's line, Bully ~25,000 event tests a second).
static const char* const s_forja_int_why[32] = {"waiting VIF0", "waiting VIF1", "waiting GIF", "waiting fromIPU", "waiting toIPU",
	"waiting SIF0", "waiting SIF1", "waiting SIF2", "waiting fromSPR", "waiting toSPR", "waiting MFIFO VIF", "waiting MFIFO GIF",
	"waiting 12", "waiting SIS", "waiting MEIS", "waiting BEIS", "waiting GIF unit", "waiting VU0 finish", "waiting VU1 finish",
	"waiting IPU", "waiting MTVU", "waiting 21", "waiting 22", "waiting 23", "waiting 24", "waiting 25", "waiting 26", "waiting 27",
	"waiting 28", "waiting 29", "waiting 30", "waiting 31"};

static __fi void TESTINT( u8 n, void (*callback)() )
{
	if( !(cpuRegs.interrupt & (1 << n)) ) return;

	if(CHECK_INSTANTDMAHACK || cpuTestCycle( cpuRegs.sCycle[n], cpuRegs.eCycle[n] ) )
	{
		cpuClearInt( n );
		callback();
	}
	else
		cpuSetNextEvent( cpuRegs.sCycle[n], cpuRegs.eCycle[n], s_forja_int_why[n & 31], 0 );
}

// 410 in the app: TESTINT for the scratchpad's channels. One left without an event asks for none.
static __fi void ForjaTestSpr(u8 n, void (*callback)())
{
	const u32 bit = 1u << n;
	if (!(cpuRegs.interrupt & bit))
		return;
	if (CHECK_INSTANTDMAHACK || cpuTestCycle(cpuRegs.sCycle[n], cpuRegs.eCycle[n]))
	{
		cpuClearInt(n);
		g_forja_spr_pend &= ~bit;
		callback();
	}
	else if (!(g_forja_spr_pend & bit))
		cpuSetNextEvent(cpuRegs.sCycle[n], cpuRegs.eCycle[n], s_forja_int_why[n & 31], 0);
}

// The end of a copy whose data is all across (SPR.cpp). Its event only when something else hangs from it.
void ForjaSprFin(EE_EventType n, s32 ecycle)
{
	const bool aviso = !g_forja_spr_libre || CHECK_INSTANTDMAHACK || CHECK_EETIMINGHACK || ecycle < 4 ||
					   (psHu32(DMAC_STAT) & (0x10000u << n)) != 0 || // its interrupt goes to the game
					   dmacRegs.ctrl.MFD != NO_MFD || dmacRegs.ctrl.STS == STS_fromSPR || (cpuRegs.dmastall & (1u << n));
	if (aviso)
	{
		g_forja_spr_n[3]++;
		g_forja_spr_pend &= ~(1u << n);
		CPU_INT(n, ecycle);
		return;
	}
	g_forja_spr_n[0]++;
	g_forja_spr_pend |= 1u << n;
	cpuRegs.interrupt |= 1u << n;
	cpuRegs.sCycle[n] = cpuRegs.cycle;
	cpuRegs.eCycle[n] = ecycle;
}

// The game looks at the DMAC with a copy left so. `canal`: the one whose CHCR it reads, or 0.
void ForjaSprMira(u32 canal)
{
	for (const u32 n : {static_cast<u32>(DMAC_FROM_SPR), static_cast<u32>(DMAC_TO_SPR)})
	{
		const u32 bit = 1u << n;
		if (!(g_forja_spr_pend & bit))
			continue;
		if (!(cpuRegs.interrupt & bit)) // a state loaded, or the game stopped the channel
		{
			g_forja_spr_pend &= ~bit;
			continue;
		}
		if (!dmacRegs.ctrl.DMAE || (psHu8(DMAC_ENABLER + 2) & 1)) // the DMAC still: as _cpuTestInterrupts
			continue;
		const u64 fin = cpuRegs.sCycle[n] + cpuRegs.eCycle[n];
		if (static_cast<s64>(fin - cpuRegs.cycle) > 0)
		{
			if (canal != n)
			{
				g_forja_spr_pend &= ~bit;
				g_forja_spr_n[2]++;
				cpuSetNextEvent(cpuRegs.sCycle[n], cpuRegs.eCycle[n], s_forja_int_why[n], 0);
				continue;
			}
			cpuRegs.cycle = fin;
		}
		g_forja_spr_pend &= ~bit;
		g_forja_spr_n[1]++;
		cpuClearInt(n);
		if (n == DMAC_FROM_SPR)
			SPRFROMinterrupt();
		else
			SPRTOinterrupt();
	}
}

// [TODO] move this function to Dmac.cpp, and remove most of the DMAC-related headers from
// being included into R5900.cpp.
static __fi bool _cpuTestInterrupts()
{

	if (!dmacRegs.ctrl.DMAE || (psHu8(DMAC_ENABLER+2) & 1))
	{
		//Console.Write("DMAC Disabled or suspended");
		return false;
	}

	eeRunInterruptScan = INT_RUNNING;

	while (eeRunInterruptScan == INT_RUNNING)
	{
		/* These are 'pcsx2 interrupts', they handle asynchronous stuff
		   that depends on the cycle timings */
		TESTINT(VU_MTVU_BUSY, MTVUInterrupt);
		TESTINT(DMAC_VIF1, vif1Interrupt);
		TESTINT(DMAC_GIF, gifInterrupt);
		TESTINT(DMAC_SIF0, EEsif0Interrupt);
		TESTINT(DMAC_SIF1, EEsif1Interrupt);
		// Profile-guided Optimization (sorta)
		// The following ints are rarely called.  Encasing them in a conditional
		// as follows helps speed up most games.

		if (cpuRegs.interrupt & ((1 << DMAC_VIF0) | (1 << DMAC_FROM_IPU) | (1 << DMAC_TO_IPU)
			| (1 << DMAC_FROM_SPR) | (1 << DMAC_TO_SPR) | (1 << DMAC_MFIFO_VIF) | (1 << DMAC_MFIFO_GIF)
			| (1 << VIF_VU0_FINISH) | (1 << VIF_VU1_FINISH) | (1 << IPU_PROCESS)))
		{
			TESTINT(DMAC_VIF0, vif0Interrupt);

			TESTINT(DMAC_FROM_IPU, ipu0Interrupt);
			TESTINT(DMAC_TO_IPU, ipu1Interrupt);
			TESTINT(IPU_PROCESS, ipuCMDProcess);

			ForjaTestSpr(DMAC_FROM_SPR, SPRFROMinterrupt); // 410
			ForjaTestSpr(DMAC_TO_SPR, SPRTOinterrupt);

			TESTINT(DMAC_MFIFO_VIF, vifMFIFOInterrupt);
			TESTINT(DMAC_MFIFO_GIF, gifMFIFOInterrupt);

			TESTINT(VIF_VU0_FINISH, vif0VUFinish);
			TESTINT(VIF_VU1_FINISH, vif1VUFinish);
		}

		if (eeRunInterruptScan == INT_REQ_LOOP)
			eeRunInterruptScan = INT_RUNNING;
		else
			break;
	}

	eeRunInterruptScan = INT_NOT_RUNNING;

	if ((cpuRegs.interrupt & 0x1FFFF) & ~cpuRegs.dmastall)
		return true;
	else
		return false;
}

static __fi void _cpuTestTIMR()
{
	cpuRegs.CP0.n.Count += cpuRegs.cycle - cpuRegs.lastCOP0Cycle;
	cpuRegs.lastCOP0Cycle = cpuRegs.cycle;

	// fixme: this looks like a hack to make up for the fact that the TIMR
	// doesn't yet have a proper mechanism for setting itself up on a nextEventCycle.
	// A proper fix would schedule the TIMR to trigger at a specific cycle anytime
	// the Count or Compare registers are modified.

	if ( (cpuRegs.CP0.n.Status.val & 0x8000) &&
		cpuRegs.CP0.n.Count >= cpuRegs.CP0.n.Compare && cpuRegs.CP0.n.Count < cpuRegs.CP0.n.Compare+1000 )
	{
		Console.WriteLn( Color_Magenta, "timr intr: %x, %x", cpuRegs.CP0.n.Count, cpuRegs.CP0.n.Compare);
		cpuException(0x808000, cpuRegs.branch);
	}
	// 412 in the app: an event test where Count reaches Compare. Left to the others', it had to fall within the 1000 cycles after it.
	else if (cpuRegs.CP0.n.Status.val & 0x8000)
	{
		const s32 falta = static_cast<s32>(cpuRegs.CP0.n.Compare - cpuRegs.CP0.n.Count);
		if (falta > 0)
			cpuSetNextEventDelta(falta);
	}
}

static __fi void _cpuTestPERF()
{
	// Perfs are updated when read by games (COP0's MFC0/MTC0 instructions), so we need
	// only update them at semi-regular intervals to keep cpuRegs.cycle from wrapping
	// around twice on us btween updates.  Hence this function is called from the cpu's
	// Counters update.

	COP0_UpdatePCCR();
}

// Checks the COP0.Status for exception enablings.
// Exception handling for certain modes is *not* currently supported, this function filters
// them out.  Exceptions while the exception handler is active (EIE), or exceptions of any
// level other than 0 are ignored here.

static bool cpuIntsEnabled(int Interrupt)
{
	bool IntType = !!(cpuRegs.CP0.n.Status.val & Interrupt); //Choose either INTC or DMAC, depending on what called it

	return IntType && cpuRegs.CP0.n.Status.b.EIE && cpuRegs.CP0.n.Status.b.IE &&
		!cpuRegs.CP0.n.Status.b.EXL && (cpuRegs.CP0.n.Status.b.ERL == 0);
}

// PS5 port (vk-285-98): the lines an event test's VIF1, GIF and DMA handlers read, asked for at its start,
// so their misses overlap each other and the IOP's block instead of queueing one behind the other.
// vk-285-97's Shadow of the Colossus EE profile had ~3% of the thread right after loads of these (VIF1_STAT,
// GIF_STAT, D1_CHCR, the VIF1 state) at ~0.7 million event tests and ~2.3 million VIF1 interrupts a
// second. Only with a DMA or MTVU interrupt pending. Needs proper testing.
static __fi void OrbisPrefetchEventLines()
{
	if (!(cpuRegs.interrupt & ((1u << DMAC_VIF1) | (1u << DMAC_GIF) | (1u << VU_MTVU_BUSY))))
		return;
	const char* const hw = reinterpret_cast<const char*>(eeHw);
	_mm_prefetch(hw + 0x3c00, _MM_HINT_T0); // VIF1 STAT, FBRST, ERR, MARK
	_mm_prefetch(hw + 0x3c40, _MM_HINT_T0); // VIF1 CYCLE, MODE, NUM, MASK
	_mm_prefetch(hw + 0x3c80, _MM_HINT_T0); // VIF1 CODE, ITOPS, BASE, OFST
	_mm_prefetch(hw + 0x3cc0, _MM_HINT_T0); // VIF1 TOPS, ITOP, TOP
	_mm_prefetch(hw + 0x9000, _MM_HINT_T0); // D1 CHCR, MADR, QWC, TADR
	_mm_prefetch(hw + 0x3000, _MM_HINT_T0); // GIF CTRL, MODE, STAT
	_mm_prefetch(hw + 0xe000, _MM_HINT_T0); // D_CTRL, D_STAT, D_PCR, D_SQWC
	_mm_prefetch(hw + 0xf500, _MM_HINT_T0); // D_ENABLER (0xf520)
	const char* const v = reinterpret_cast<const char*>(&vif1);
	_mm_prefetch(v, _MM_HINT_T0);
	_mm_prefetch(v + 64, _MM_HINT_T0);
	_mm_prefetch(v + 128, _MM_HINT_T0);
}

// PS5 port (vk-285-98): the EE-to-IOP clock ratio below, divided once per PSXCLK (it changes only with the
// PS1 mode) instead of once per event test.
static u32 s_orbis_ratio_psxclk = 0;
static float s_orbis_ratio = 8.0f;

extern int g_forja_hlines_mode; // Counters.cpp (307 in the app, "Líneas sin parar")
extern void ForjaHlinesCatchUp();

// Shared portion of the branch test, called from both the Interpreter
// and the recompiler.  (moved here to help alleviate redundant code)
__fi void _cpuEventTest_Shared()
{
#if defined(PCSX2_PS4)
	// 202 in the app: all of it under the mode (one load per event while the VIF thread is off; the 195-199 did three).
	if (ForjaVifT::g_mode.load(std::memory_order_relaxed))
	{
	if (ForjaVifT::g_stopped.load(std::memory_order_relaxed) | ForjaVifT::g_mtvu_gif_pending.load(std::memory_order_relaxed)) // 195 in the app
		ForjaVifT::EventHook();
	// 199 in the app: the VU thread's flags (GS FINISH/SIGNAL/LABEL, VU1 end and T bit) at every event while the VIF thread starts the
	// VU1's programs. ExecuteVU took them twice per program on the EE; with the programs on the VIF thread almost nothing took them,
	// and the game waited for its FINISH: the 198 ran at full speed with the EE half idle and 10 refreshes a frame (6 FPS).
	if (THREAD_VU1)
	{
		const u32 flags = vu1Thread.mtvuInterrupts.load(std::memory_order_relaxed);
		if (flags && (flags != VU_Thread::InterruptFlagVUEBit || (VU0.VI[REG_VPU_STAT].UL & 0xFF00)))
		{
			ForjaVifT::g_mtvu_polls.fetch_add(1, std::memory_order_relaxed);
			vu1Thread.Get_MTVUChanges();
		}
	}
	}
#endif
#if defined(PCSX2_PS4_VM_BOOT)
	PS4EEEventProfile::EventScope event_profile(&cpuRegs.pc);
	if (PS4EEHotspots::enabled)
		PS4EEHotspots::SampleEvent(cpuRegs.pc, cpuRegs.interrupt);
#endif
	OrbisPrefetchEventLines(); // vk-285-98
	eeEventTestIsActive = true;
	if (ForjaParejo::g_anota) [[unlikely]]
		ForjaParejo::Anota(0);
	if (ForjaIop::EnHilo()) [[unlikely]] // 336 in the app
		ForjaIop::EmpezarRevision();
	if (g_forja_ev_why_on.load(std::memory_order_relaxed)) // 206 in the app: what asked for this one
		ForjaEvWhyCount();
	if (g_forja_ev_long_on && !(VU0.VI[REG_VPU_STAT].UL & 0x101)) // 303 in the app
	{
		// 410 in the app: longer with the IOP's thread. 412: not while the VU1's thread has work: its FINISH and SIGNAL reach the game in these
		// tests, and with the VU1's bit off (Instant VU1) nothing else says that it runs.
		const bool largo = g_forja_ev_hilo > 2 && ForjaIop::EnHilo() && (!THREAD_VU1 || vu1Thread.IsDone());
		cpuRegs.nextEventCycle = cpuRegs.cycle + eeWaitCycles * (largo ? g_forja_ev_hilo : 2u);
		s_forja_ev_why_file = "EE wait 6144 (303, nothing sooner)";
		g_forja_ev_long_used++;
	}
	else
	{
		cpuRegs.nextEventCycle = cpuRegs.cycle + eeWaitCycles;
		s_forja_ev_why_file = "EE wait 3072 (nothing sooner)";
		g_forja_ev_long_short += g_forja_ev_long_on;
	}
	s_forja_ev_why_line = 0;
	s_forja_ev_why_cycle = cpuRegs.nextEventCycle;
	cpuRegs.lastEventCycle = cpuRegs.cycle;
	// ---- INTC / DMAC (CPU-level Exceptions) -----------------
	// Done first because exceptions raised during event tests need to be postponed a few
	// cycles (fixes Grandia II [PAL], which does a spin loop on a vsync and expects to
	// be able to read the value before the exception handler clears it).

	uint mask = intcInterrupt() | dmacInterrupt();
	ORBIS_EEDIAG(if (cpuRegs.interrupt & ((1u << DMAC_VIF1) | (1u << DMAC_GIF) | (1u << VU_MTVU_BUSY))) OrbisEEDiag::ev_dma++); // vk-285-100
	if (cpuIntsEnabled(mask))
	{
		ORBIS_EEDIAG(OrbisEEDiag::exc_intc += (mask & 0x400) != 0; OrbisEEDiag::exc_dmac += (mask & 0x800) != 0); // vk-285-100
		cpuException(mask, cpuRegs.branch);
	}

	// ---- IOP -------------
#if defined(PCSX2_PS4_VM_BOOT)
	event_profile.Checkpoint(PS4EEEventProfile::Phase::Exceptions);
#endif
	// * It's important to run a iopEventTest before calling ExecuteBlock. This
	//   is because the IOP does not always perform branch tests before returning
	//   (during the prev branch) and also so it can act on the state the EE has
	//   given it before executing any code.
	//
	// * The IOP cannot always be run.  If we run IOP code every time through the
	//   cpuEventTest, the IOP generally starts to run way ahead of the EE.

	// It's also important to sync up the IOP before updating the timers, since gates will depend on starting/stopping in the right place!
	// 336 in the app, "IOP en paralelo": with its thread, the EE only does here what the IOP asked for; the cycles go to it at the end.
	if (ForjaIop::EnHilo()) [[unlikely]]
		ForjaIop::AtenderAvisos();
	else
	{
	EEsCycle += cpuRegs.cycle - EEoCycle;
	EEoCycle = cpuRegs.cycle;

#if defined(PCSX2_PS4_VM_BOOT)
	// Forja SX2 (compilation 67): set before this event by the EE (an interrupt or an event for the IOP) or by the IOP's last turn.
	const bool forja_iop_called = iopEventAction;
	const u8 forja_iop_par = ForjaIop::g_activo; // 336 in the app, "IOP en paralelo" (0 from the factory)
	const u64 forja_iop_since = forja_iop_par ? ForjaIop::EmpezarTurno() : 0;
	bool forja_iop_ran = false;
#endif
	if (EEsCycle > 0)
		iopEventAction = true;

#if defined(PCSX2_PS4_VM_BOOT)
	// Compilation 67: the IOP waits in its idle loop with nothing due before the EE's time: it stays asleep, its turn and its event
	// test at the event it needs (R3000A.cpp, ForjaIopMaySleep). EEsCycle keeps what it owes, and the next event below is set
	// from it, as always.
	const bool forja_iop_sleeps = !forja_iop_called && iopEventAction && ForjaIopMaySleep(EEsCycle);
	// 245 in the app, "IOP en tandas" (R3000A.cpp, ForjaIopMayWait): awake, but owing little with nothing due: left behind the same way.
	const bool forja_iop_waits = !forja_iop_sleeps && !forja_iop_called && iopEventAction && ForjaIopMayWait(EEsCycle);
	if (forja_iop_sleeps || forja_iop_waits)
	{
		iopEventAction = false;
		g_forja_iop_sleep_lag = static_cast<u32>((EEsCycle + 7) / 8);
		if (forja_iop_sleeps)
			g_forja_iop_sleeps++;
		else
			g_forja_iop_batched++;
	}
	else
	{
		g_forja_iop_sleep_lag = 0;
		g_forja_iop_runs++;
	}
	if (!forja_iop_sleeps && !forja_iop_waits)
#endif
	{
		if (iopEventAction)
		{
			//if( EEsCycle < -450 )
			//	Console.WriteLn( " IOP ahead by: %d cycles", -EEsCycle );

			EEsCycle = psxCpu->ExecuteBlock(EEsCycle);

			iopEventAction = false;
#if defined(PCSX2_PS4_VM_BOOT)
			forja_iop_ran = true;
#endif
		}

		iopEventTest();
	}
#if defined(PCSX2_PS4_VM_BOOT)
	if (forja_iop_par) [[unlikely]] // 336 in the app
		ForjaIop::TerminarTurno(forja_iop_since, forja_iop_ran);
#endif
	}
#if defined(PCSX2_PS4_VM_BOOT)
	event_profile.Checkpoint(PS4EEEventProfile::Phase::IOP);
#endif

	// 307/309 in the app (Counters.cpp): on both sides of its A/B, the edges left behind; before the counters' update, so the vsync's
	// rounding error lands on the edge it belongs to.
	if (g_forja_hlines_mode)
		ForjaHlinesCatchUp();

	if (cpuTestCycle(nextStartCounter, nextDeltaCounter))
	{
		ORBIS_EEDIAG(OrbisEEDiag::rcnt++); // vk-285-100
		rcntUpdate();
		_cpuTestPERF();
	}

	_cpuTestTIMR();
#if defined(PCSX2_PS4_VM_BOOT)
	event_profile.Checkpoint(PS4EEEventProfile::Phase::Timers);
#endif

	// ---- Interrupts -------------
	// These are basically just DMAC-related events, which also piggy-back the same bits as
	// the PS2's own DMA channel IRQs and IRQ Masks.

	if (cpuRegs.interrupt)
	{
		// This is a BIOS hack because the coding in the BIOS is terrible but the bug is masked by Data Cache
		// where a DMA buffer is overwritten without waiting for the transfer to end, which causes the fonts to get all messed up
		// so to fix it, we run all the DMA's instantly when in the BIOS.
		// Only use the lower 17 bits of the cpuRegs.interrupt as the upper bits are for VU0/1 sync which can't be done in a tight loop
		if (CHECK_INSTANTDMAHACK && dmacRegs.ctrl.DMAE && !(psHu8(DMAC_ENABLER + 2) & 1) && (cpuRegs.interrupt & 0x1FFFF))
		{
			g_orbis_instant_dma_loop = true; // vk-285-100 (Vif1_Dma.cpp OrbisVif1Fuse)
			while ((cpuRegs.interrupt & 0x1FFFF) && _cpuTestInterrupts())
				;
			g_orbis_instant_dma_loop = false;
		}
		else
			_cpuTestInterrupts();
	}

	// ---- VU Sync -------------
#if defined(PCSX2_PS4_VM_BOOT)
	event_profile.Checkpoint(PS4EEEventProfile::Phase::DMA);
#endif
	// We're in a EventTest.  All dynarec registers are flushed
	// so there is no need to freeze registers here.
#if defined(PCSX2_PS4)
	// 296 in the app: what BaseVUmicroCPU::ExecuteBlock does, without calling it when it would return at once (Bully, the 294: 0,5 % of
	// the EE thread in those calls). VU0 only while it runs; VU1 on its thread: its changes; otherwise only while it runs.
	if (VU0.VI[REG_VPU_STAT].UL & 1)
		CpuVU0->ExecuteBlock();
	if (THREAD_VU1)
		vu1Thread.Get_MTVUChanges();
	else if (VU0.VI[REG_VPU_STAT].UL & 0x100)
		CpuVU1->ExecuteBlock();
#else
	CpuVU0->ExecuteBlock();
	CpuVU1->ExecuteBlock();
#endif
#if defined(PCSX2_PS4_VM_BOOT)
	event_profile.Checkpoint(PS4EEEventProfile::Phase::VU);
#endif

	// ---- Schedule Next Event Test --------------
	if (s_orbis_ratio_psxclk != PSXCLK) // vk-285-98
	{
		s_orbis_ratio_psxclk = PSXCLK;
		s_orbis_ratio = static_cast<float>(PS2CLK) / static_cast<float>(PSXCLK);
	}
	const float mutiplier = s_orbis_ratio;
	g_orbis_ee_evtests.store(g_orbis_ee_evtests.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed); // vk-285-90
	const bool forja_iop_thread = ForjaIop::EnHilo(); // 336 in the app: it runs its events by itself; the wait above (3072 or 6144) is the most
	const int nextIopEventDeta = forja_iop_thread ? 0 : ((psxRegs.iopNextEventCycle - psxRegs.cycle) * mutiplier);
	// 8 or more cycles behind and there's an event scheduled
	if (forja_iop_thread) [[unlikely]]
		;
	else if (EEsCycle >= nextIopEventDeta)
	{
		// EE's running way ahead of the IOP still, so we should branch quickly to give the
		// IOP extra timeslices in short order.

		ORBIS_EEDIAG(OrbisEEDiag::iop_rapid++); // vk-285-100
		cpuSetNextEventDelta(48);
		//Console.Warning( "EE ahead of the IOP -- Rapid Event!  %d", EEsCycle );
	}
	else
	{
		// Otherwise IOP is caught up/not doing anything so we can wait for the next event.
		// 206 in the app: the reason is what set the IOP's next event (R3000A.cpp g_forja_iop_why_*), marked with bit 30.
		cpuSetNextEventDelta(((psxRegs.iopNextEventCycle - psxRegs.cycle) * mutiplier) - EEsCycle, g_forja_iop_why_file,
			g_forja_iop_why_line | 0x40000000);
	}

	// Apply vsync and other counter nextCycles
	cpuSetNextEvent(nextStartCounter, nextDeltaCounter);

	/* Ratchet & Clank SCES-50916 has a pure guest-side wait at 0x00118cc0:
	 * lw v0,0(sp); beq v0,zero,loop. Fast-forward only while the flag is
	 * zero; the next scheduled event still runs before checking it again. */
	if (EmuConfig.Speedhacks.WaitLoop &&
		(cpuRegs.pc == 0x00118cc0 || cpuRegs.pc == 0x00118cb0) &&
		cpuRegs.GPR.r[2].UL[0] == 0 && cpuRegs.nextEventCycle > cpuRegs.cycle)
	{
		cpuRegs.cycle = cpuRegs.nextEventCycle;
	}

	if (ForjaIop::g_activo) [[unlikely]] // 336 in the app
	{
		if (ForjaIop::EnHilo())
			ForjaIop::TerminarRevision();
		else
			ForjaIop::FinMedida();
	}

	eeEventTestIsActive = false;
}

__ri void cpuTestINTCInts()
{
	// Check the COP0's Status register for general interrupt disables, and the 0x400
	// bit (which is INTC master toggle).
	if (!cpuIntsEnabled(0x400))
		return;

	if ((psHu32(INTC_STAT) & psHu32(INTC_MASK)) == 0)
		return;

	cpuSetNextEventDelta(4);
	if (eeEventTestIsActive && !ForjaIop::EnHilo() && (psxRegs.iopCycleEE > 0)) // 336: with its thread, this slice is not the EE's to cut
	{
		psxRegs.iopBreak += psxRegs.iopCycleEE; // record the number of cycles the IOP didn't run.
		psxRegs.iopCycleEE = 0;
	}
}

__fi void cpuTestDMACInts()
{
	// Check the COP0's Status register for general interrupt disables, and the 0x800
	// bit (which is the DMAC master toggle).
	if (!cpuIntsEnabled(0x800))
		return;

	if (((psHu16(0xe012) & psHu16(0xe010)) == 0) &&
		((psHu16(0xe010) & 0x8000) == 0))
		return;

	cpuSetNextEventDelta(4);
	if (eeEventTestIsActive && !ForjaIop::EnHilo() && (psxRegs.iopCycleEE > 0)) // 336: with its thread, this slice is not the EE's to cut
	{
		psxRegs.iopBreak += psxRegs.iopCycleEE; // record the number of cycles the IOP didn't run.
		psxRegs.iopCycleEE = 0;
	}
}

__fi void cpuTestTIMRInts()
{
	if ((cpuRegs.CP0.n.Status.val & 0x10007) == 0x10001)
	{
		_cpuTestPERF();
		_cpuTestTIMR();
	}
}

__fi void cpuTestHwInts()
{
	cpuTestINTCInts();
	cpuTestDMACInts();
	cpuTestTIMRInts();
}

__fi void CPU_SET_DMASTALL(EE_EventType n, bool set)
{
	// vk-285-99: whole-word stores (see OrbisDmaStallStore).
	if (set)
		OrbisDmaStallStore(cpuRegs.dmastall | (1u << n));
	else
		OrbisDmaStallStore(cpuRegs.dmastall & ~(1u << n));
}

// 310 in the app, "Uniones sin la espera del IOP": the 306's log (Bully, the zone with the most load): the VIF1's steps under 1024
// cycles not joined because the IOP's next event test came first, ~10,500 a second, as many as those stopped by a counter; and most of
// those IOP event tests are only its wait ("IOP wait 384" in the reasons: 384/768 IOP cycles with nothing due), not an event. A step
// refused there costs an event test of its own ("waiting VIF1", ~15,000 a second). Now a VIF1 or GIF step may join though the IOP's
// next event test comes first, when that test is only its wait and its real next event comes later (R3000A.cpp ForjaIopOnlyItsWait):
// no IOP event is later than before; the IOP's wait still gets its event test. Mode 2: A/B by windows (HostVM.cpp); main.cpp sets it.
int g_forja_join_iopwait_mode = 0;
u8 g_forja_join_iopwait_on = 0;
u64 g_forja_join_iopwait_vif1 = 0; // VIF1 steps joined that the IOP's wait would have stopped
u64 g_forja_join_iopwait_gif = 0; // GIF steps, the same
u64 g_forja_join_iopwait_real = 0; // stopped all the same: a real IOP event, an interrupt for it, or left behind too far
extern bool ForjaIopOnlyItsWait(s64 ee_owed); // R3000A.cpp

static __fi bool ForjaJoinPastIopWait(s64 ee_owed, u64* joined)
{
	if (!g_forja_join_iopwait_on)
		return false;
	if (!ForjaIopOnlyItsWait(ee_owed))
	{
		g_forja_join_iopwait_real++;
		return false;
	}
	(*joined)++;
	return true;
}

// 306 in the app, "GIF en menos turnos": a GIF DMA step that moved data to the GS (Gif.cpp sets g_forja_gif_step around its GifDMAInt:
// a chain's piece sent, or the chain's end) and is due in under 1024 cycles runs in the same pass of the event scan, as the VIF1's do
// (151), when that event test would have had nothing else to do by then: the counters (vsync, hblank, the EE's timers) not due, the IOP
// not owed an event, and no other DMA or VU interrupt due by the step's time, so the GIF never goes ahead of another channel (PATH3
// keeps its order against the VIF1's PATH1/PATH2 and its masks). Never a wait (PATH3 blocked, the FIFO full, a stall): those would come
// straight back with nothing changed. The EE runs those cycles after it. Bully (305): ~58,000 GIF events a second, a third of them all.
int g_forja_gif_join_mode = 0; // 0 off, 1 on, 2 A/B (HostVM.cpp, a side each Performance window; main.cpp sets it)
u8 g_forja_gif_join_on = 0;
bool g_forja_gif_step = false;
u64 g_forja_gif_joined = 0;
// Not joined, by why: 0 due in 1024 cycles or more, 1 a counter due, 2 the IOP owed an event, 3 another channel due first, 4 4096 in a
// row (a safety net), 5 outside the scan (the EE started the DMA) or the GIF stalled.
u64 g_forja_gif_not_joined[6] = {};
static u32 s_forja_gif_run = 0;

static bool ForjaGifMayJoin(s32 ecycle)
{
	if (eeRunInterruptScan == INT_NOT_RUNNING || (cpuRegs.dmastall & (1u << DMAC_GIF)))
	{
		g_forja_gif_not_joined[5]++;
		return false;
	}
	if (ecycle >= 1024)
	{
		g_forja_gif_not_joined[0]++;
		return false;
	}
	const u64 due = cpuRegs.cycle + static_cast<u64>(ecycle);
	if (static_cast<s64>(due - nextStartCounter) >= nextDeltaCounter)
	{
		g_forja_gif_not_joined[1]++;
		return false;
	}
	if (!ForjaIop::EnHilo()) [[likely]] // 336 in the app: with its thread the EE owes the IOP no event
	{
	const double iop_left = static_cast<double>(static_cast<s64>(psxRegs.iopNextEventCycle - psxRegs.cycle)) * s_orbis_ratio;
	const s64 owed = static_cast<s64>(EEsCycle) + static_cast<s64>(due - EEoCycle);
	if (static_cast<double>(owed) >= iop_left && !ForjaJoinPastIopWait(owed, &g_forja_join_iopwait_gif)) // 310 in the app
	{
		g_forja_gif_not_joined[2]++;
		return false;
	}
	}
	u32 others = cpuRegs.interrupt & ~(1u << DMAC_GIF);
	while (others)
	{
		const int k = __builtin_ctz(others);
		others &= others - 1;
		if (static_cast<s64>(cpuRegs.sCycle[k] + cpuRegs.eCycle[k] - due) <= 0)
		{
			g_forja_gif_not_joined[3]++;
			return false;
		}
	}
	if (++s_forja_gif_run > 4096)
	{
		g_forja_gif_not_joined[4]++;
		return false;
	}
	return true;
}

// 492 in the app: what takes less of the EE thread and gives the same (the GIF's registers, its pieces together, the VIF1's runs of NOPs,
// the hblank edges, the poll, the IOP's lag). 0 leaves them out: only for measuring ([Forja] AhorroAB = 2, a side each window, HostVM.cpp).
u8 g_forja_ahorro_on = 1;
int g_forja_gif_piezas = 0; // Gif.cpp

// The IOP not owed an event by `due`. 336 in the app: never with its own thread ("IOP en paralelo").
static __fi bool ForjaIopNotOwed(u64 due)
{
	if (ForjaIop::EnHilo()) [[unlikely]]
		return true;
	const double iop_left = static_cast<double>(static_cast<s64>(psxRegs.iopNextEventCycle - psxRegs.cycle)) * s_orbis_ratio;
	return static_cast<double>(static_cast<s64>(EEsCycle) + static_cast<s64>(due - EEoCycle)) < iop_left;
}

// 492 in the app: whether a GIF step due in `ecycle` would join the scan now: ForjaGifMayJoin's tests, without its counts.
bool ForjaGifStepWouldJoin(s32 ecycle)
{
	if (!g_forja_gif_join_on || eeRunInterruptScan == INT_NOT_RUNNING || (cpuRegs.dmastall & (1u << DMAC_GIF)) || s_forja_gif_run > 4000 ||
		CHECK_INSTANTDMAHACK) // 497 in the app: there, any other channel waiting runs between two pieces
		return false;
	const u64 due = cpuRegs.cycle + static_cast<u64>(ecycle);
	if (static_cast<s64>(due - nextStartCounter) >= nextDeltaCounter || !ForjaIopNotOwed(due))
		return false;
	u32 others = cpuRegs.interrupt & ~(1u << DMAC_GIF);
	while (others)
	{
		const int k = __builtin_ctz(others);
		others &= others - 1;
		if (static_cast<s64>(cpuRegs.sCycle[k] + cpuRegs.eCycle[k] - due) <= 0)
			return false;
	}
	return true;
}

void ForjaGifStepsJoined(u32 pieces) // 497 in the app: they count for the limit of a run, one each
{
	s_forja_gif_run += pieces;
}

__fi void CPU_INT( EE_EventType n, s32 ecycle, const char* why_file, int why_line )
{
	ORBIS_EEDIAG(OrbisEEDiag::cpu_int[n & 31]++); // vk-285-100
	// If it's retunning too quick, just rerun the DMA, there's no point in running the EE for < 4 cycles.
	// This causes a huge uplift in performance for ONI FMV's.
	// 151 in the app ("VIF1 en menos turnos"): for the VIF1 the limit comes from the game's profile. God of War II (2026-11-20): ~284,000
	// VIF1 steps a second, ~20-120 cycles apart, and each one a whole event test (the IOP, the counters, the VU sync): ~3 ms of the EE's
	// ~25 a heavy frame. Joined, the chain runs to its end (or a stall, or a longer wait) in one scan; the EE runs those cycles after it,
	// as PCSX2 already does under 4. Only from inside the scan, and only a step that moved data (g_forja_vif1_step), never a wait or the
	// EE starting a transfer.
	bool forja_join = ecycle < 4;
	if (n == DMAC_VIF1 && !forja_join && g_forja_vif1_fuse.load(std::memory_order_relaxed) > 4 &&
		(!g_forja_vif1_step || ecycle >= g_forja_vif1_fuse.load(std::memory_order_relaxed)))
		g_forja_vif1_not_joined[g_forja_vif1_step ? 0 : 4]++; // 152 in the app
	else if (n == DMAC_VIF1 && !forja_join && g_forja_vif1_step && ecycle < g_forja_vif1_fuse.load(std::memory_order_relaxed))
	{
		// And only while that event test would have had nothing else to do: the counters (vsync, hblank, the EE's timers) not due by the
		// step's time, and the IOP not owed an event by then (the scan's end gives the IOP its time, as each event test does). So a
		// vsync or an IOP event is never later than it would be without this (the VIF1 cycle skip's jumps included: past a counter's
		// time the next step goes back to the scheduler and that event test runs it).
		const u64 due = cpuRegs.cycle + static_cast<u64>(ecycle);
		const bool counters_ok = static_cast<s64>(due - nextStartCounter) < nextDeltaCounter;
		const s64 owed = static_cast<s64>(EEsCycle) + static_cast<s64>(due - EEoCycle);
		const bool iop_ok = counters_ok &&
			(ForjaIopNotOwed(due) || ForjaJoinPastIopWait(owed, &g_forja_join_iopwait_vif1)); // 336 and 310 in the app
		forja_join = iop_ok && ++s_forja_vif1_run <= 4096;
		if (!forja_join)
			g_forja_vif1_not_joined[!counters_ok ? 1 : !iop_ok ? 2 : 3]++; // 152 in the app
	}
	if (n == DMAC_VIF1 && !forja_join)
		s_forja_vif1_run = 0;
	if (n == DMAC_GIF && !forja_join && g_forja_gif_step && g_forja_gif_join_on) // 306 in the app
		forja_join = ForjaGifMayJoin(ecycle);
	if (n == DMAC_GIF && !forja_join)
		s_forja_gif_run = 0;
	if (forja_join && !(cpuRegs.dmastall & (1 << n)) && eeRunInterruptScan != INT_NOT_RUNNING)
	{
		if (ecycle >= 4)
		{
			if (n == DMAC_GIF)
				g_forja_gif_joined++; // 306 in the app
			else
				g_forja_vif1_fused++;
		}
		eeRunInterruptScan = INT_REQ_LOOP;
		cpuRegs.interrupt |= 1 << n;
		cpuRegs.sCycle[n] = cpuRegs.cycle;
		cpuRegs.eCycle[n] = 0;
		return;
	}

	// EE events happen 8 cycles in the future instead of whatever was requested.
	// This can be used on games with PATH3 masking issues for example, or when
	// some FMV look bad.
	if (CHECK_EETIMINGHACK && n < VIF_VU0_FINISH)
		ecycle = 8;

	cpuRegs.interrupt |= 1 << n;
	cpuRegs.sCycle[n] = cpuRegs.cycle;
	cpuRegs.eCycle[n] = ecycle;

	// Interrupt is happening soon: make sure both EE and IOP are aware.

	if (ecycle <= 28 && !ForjaIop::EnHilo() && psxRegs.iopCycleEE > 0) // 336: with its thread, its slice is not the EE's
	{
		// If running in the IOP, force it to break immediately into the EE.
		// the EE's branch test is due to run.

		psxRegs.iopBreak += psxRegs.iopCycleEE; // record the number of cycles the IOP didn't run.
		psxRegs.iopCycleEE = 0;
	}

	cpuSetNextEventDelta(cpuRegs.eCycle[n], why_file, why_line); // 206 in the app: the reason is CPU_INT's caller
}

// 239 in the app, "VIF1 de una pasada" (Vif1_Dma.cpp ForjaUnaPasadaInPlace). 240: Vif1_Dma.cpp's ForjaVif1JoinWouldHere does the rest
// in line (the VIF1's state, every other pending event not due, PCSX2's under-4 rule); this is the 151's part, for a step of 4 cycles or
// more that moved data (the limit above 4, g_forja_vif1_step set, both tested there): CPU_INT's own test, the same values. 2 it would
// join, 0 not. Nothing is changed here: ForjaVif1JoinTake does what CPU_INT's join would have.
int ForjaVif1JoinWould151(s32 ecycle)
{
	if (ecycle >= g_forja_vif1_fuse.load(std::memory_order_relaxed))
		return 0;
	const u64 due = cpuRegs.cycle + static_cast<u64>(ecycle);
	const bool counters_ok = static_cast<s64>(due - nextStartCounter) < nextDeltaCounter;
	const bool iop_ok = counters_ok && ForjaIopNotOwed(due);
	if (!iop_ok || s_forja_vif1_run + 1 > 4096)
		return 0;
	return 2;
}

// What CPU_INT's join leaves (its counters, the VIF1's start and delta), and what TESTINT's cpuClearInt leaves before calling vif1Interrupt
// again (the bit clear; the stall bit was clear already).
void ForjaVif1JoinTake(int would)
{
	ORBIS_EEDIAG(OrbisEEDiag::cpu_int[DMAC_VIF1]++);
	if (would == 2)
	{
		++s_forja_vif1_run;
		g_forja_vif1_fused++;
	}
	cpuRegs.sCycle[DMAC_VIF1] = cpuRegs.cycle;
	cpuRegs.eCycle[DMAC_VIF1] = 0;
}

// For the check: right after CPU_INT(DMAC_VIF1, ...), whether it joined the scan.
bool ForjaVif1JoinedNow()
{
	return eeRunInterruptScan == INT_REQ_LOOP && (cpuRegs.interrupt & (1u << DMAC_VIF1)) && cpuRegs.sCycle[DMAC_VIF1] == cpuRegs.cycle &&
		   cpuRegs.eCycle[DMAC_VIF1] == 0;
}

// Count arguments, save their starting locations, and replace the space separators with null terminators so they're separate strings
int ParseArgumentString(u32 arg_block)
{
	if (!arg_block)
		return 0;

	int argc = 0;
	bool wasSpace = true; // status of last char. scanned
	int args_len = strlen((char *)PSM(arg_block));
	for (int i = 0; i < args_len; i++)
	{
		char curchar = *(char *)PSM(arg_block + i);
		if (curchar == '\0')
			break; // should never reach this

		bool isSpace = (curchar == ' ');
		if (isSpace)
			memset(PSM(arg_block + i), 0, 1);
		else if (wasSpace) // then we're at a new arg
		{
			if (argc < kMaxArgs)
			{
				g_argPtrs[argc] = arg_block + i;
				argc++;
			}
			else
			{
				Console.WriteLn("ParseArgumentString: Discarded additional arguments beyond the maximum of %d.", kMaxArgs);
				break;
			}
		}
		wasSpace = isSpace;
	}
#if DEBUG_LAUNCHARG
	// Check our args block
	Console.WriteLn("ParseArgumentString: Saving these strings:");
	for (int a = 0; a < argc; a++)
		Console.WriteLn("%p -> '%s'.", g_argPtrs[a], (char *)PSM(g_argPtrs[a]));
#endif
	return argc;
}

// Called from recompilers; define is mandatory.
void eeloadHook()
{
	// 336 in the app, "IOP en paralelo": called from the recompiled code, between event tests, so the IOP may be running. What follows reads
	// the disc with the reader the IOP uses (cdvdGetDiscInfo; ELFLoadingOnCPUThread's cdvdLoadElf) and may change EmuConfig.
	ForjaIop::Juntar(ForjaIop::kOtros);
	std::string elfname;
	int argc = cpuRegs.GPR.n.a0.SD[0];
	if (argc) // calls to EELOAD *after* the first one during the startup process will come here
	{
#if DEBUG_LAUNCHARG
		Console.WriteLn("eeloadHook: EELOAD was called with %d arguments according to $a0 and %d according to vargs block:",
			argc, memRead32(cpuRegs.GPR.n.a1.UD[0] - 4));
		for (int a = 0; a < argc; a++)
			Console.WriteLn("argv[%d]: %p -> %p -> '%s'", a, cpuRegs.GPR.n.a1.UL[0] + (a * 4),
				memRead32(cpuRegs.GPR.n.a1.UD[0] + (a * 4)), (char *)PSM(memRead32(cpuRegs.GPR.n.a1.UD[0] + (a * 4))));
#endif
		if (argc > 1)
			elfname = (char*)PSM(memRead32(cpuRegs.GPR.n.a1.UD[0] + 4)); // argv[1] in OSDSYS's invocation "EELOAD <game ELF>"

		// This code fires if the user chooses "full boot". First the Sony Computer Entertainment screen appears. This is the result
		// of an EELOAD call that does not want to accept launch arguments (but we patch it to do so in eeloadHook2() in fast boot
		// mode). Then EELOAD is called with the argument "rom0:PS2LOGO". At this point, we do not need any additional tricks
		// because EELOAD is now ready to accept launch arguments. So in full-boot mode, we simply wait for PS2LOGO to be called,
		// then we add the desired launch arguments. PS2LOGO passes those on to the game itself as it calls EELOAD a third time.
		if (!EmuConfig.CurrentGameArgs.empty() && elfname == "rom0:PS2LOGO")
		{
			const char *argString = EmuConfig.CurrentGameArgs.c_str();
			Console.WriteLn("eeloadHook: Supplying launch argument(s) '%s' to module '%s'...", argString, elfname.c_str());

			// Join all arguments by space characters so they can be processed as one string by ParseArgumentString(), then add the
			// user's launch arguments onto the end
			u32 arg_ptr = 0;
			int arg_len = 0;
			for (int a = 0; a < argc; a++)
			{
				arg_ptr = memRead32(cpuRegs.GPR.n.a1.UD[0] + (a * 4));
				arg_len = strlen((char *)PSM(arg_ptr));
				memset(PSM(arg_ptr + arg_len), 0x20, 1);
			}
			strcpy((char *)PSM(arg_ptr + arg_len + 1), EmuConfig.CurrentGameArgs.c_str());
			u32 first_arg_ptr = memRead32(cpuRegs.GPR.n.a1.UD[0]);
#if DEBUG_LAUNCHARG
			Console.WriteLn("eeloadHook: arg block is '%s'.", (char *)PSM(first_arg_ptr));
#endif
			argc = ParseArgumentString(first_arg_ptr);

			// Write pointer to next slot in $a1
			for (int a = 0; a < argc; a++)
				memWrite32(cpuRegs.GPR.n.a1.UD[0] + (a * 4), g_argPtrs[a]);
			cpuRegs.GPR.n.a0.SD[0] = argc;
#if DEBUG_LAUNCHARG
			// Check our work
			Console.WriteLn("eeloadHook: New arguments are:");
			for (int a = 0; a < argc; a++)
				Console.WriteLn("argv[%d]: %p -> '%s'", a, memRead32(cpuRegs.GPR.n.a1.UD[0] + (a * 4)),
				(char *)PSM(memRead32(cpuRegs.GPR.n.a1.UD[0] + (a * 4))));
#endif
		}
		// else it's presumed that the invocation is "EELOAD <game ELF> <<launch args>>", coming from PS2LOGO, and we needn't do
		// anything more
	}
#if DEBUG_LAUNCHARG
	// This code fires in full/fast boot mode when EELOAD is called the first/only time. When EELOAD is not given any arguments,
	// it calls rom0:OSDSYS by default, which displays the Sony Computer Entertainment screen. OSDSYS then calls "EELOAD
	// rom0:PS2LOGO" and we end up above.
	else
		Console.WriteLn("eeloadHook: EELOAD was called with no arguments.");
#endif

	// If "fast boot" was chosen, then on EELOAD's first call we won't yet know what the game's ELF is. Find the name and write it
	// into EELOAD's memory.
	if (VMManager::Internal::IsFastBootInProgress() && elfname.empty())
	{
		const std::string& elf_override = VMManager::Internal::GetELFOverride();
		if (!elf_override.empty())
		{
			// The host: root should be directory containg the elf, so get only the filename part
			elfname = fmt::format("host:{}", Path::GetFileName(elf_override));
		}
		else
		{
			CDVDDiscType disc_type;
			std::string disc_elf;
			cdvdGetDiscInfo(nullptr, &disc_elf, nullptr, nullptr, nullptr, &disc_type);
			if (disc_type == CDVDDiscType::PS2Disc)
			{
				// only allow fast boot for PS2 games
				elfname = std::move(disc_elf);
			}
			else
			{
				Console.Warning(fmt::format("Not allowing fast boot for non-PS2 ELF {}", disc_elf));
			}
		}

		// When fast-booting, we insert the game's ELF name into EELOAD so that the game is called instead of the default call of
		// "rom0:OSDSYS"; any launch arguments supplied by the user will be inserted into EELOAD later by eeloadHook2()
		if (!elfname.empty())
		{
			// Find and save location of default/fallback call "rom0:OSDSYS"; to be used later by eeloadHook2()
			for (g_osdsys_str = EELOAD_START; g_osdsys_str < EELOAD_START + EELOAD_SIZE; g_osdsys_str += 8) // strings are 64-bit aligned
			{
				if (!strcmp((char*)PSM(g_osdsys_str), "rom0:OSDSYS"))
				{
					// Overwrite OSDSYS with game's ELF name
					strcpy((char*)PSM(g_osdsys_str), elfname.c_str());
					break;
				}
			}
		}
		else
		{
			// Stop fast forwarding if we're doing that for boot.
			VMManager::Internal::DisableFastBoot();
			AllowParams1 = true;
			AllowParams2 = true;
		}
	}

	VMManager::Internal::ELFLoadingOnCPUThread(std::move(elfname));

	if (CHECK_EXTRAMEM)
	{
		// Map extra memory.
		vtlb_VMap(Ps2MemSize::MainRam, Ps2MemSize::MainRam, Ps2MemSize::ExtraRam);

		// Map RAM mirrors for extra memory.
		vtlb_VMap(0x20000000 | Ps2MemSize::MainRam, Ps2MemSize::MainRam, Ps2MemSize::ExtraRam);
		vtlb_VMap(0x30000000 | Ps2MemSize::MainRam, Ps2MemSize::MainRam, Ps2MemSize::ExtraRam);
	}
}

// Called from recompilers; define is mandatory.
// Only called if g_SkipBiosHack is true
void eeloadHook2()
{
	if (EmuConfig.CurrentGameArgs.empty())
		return;

	if (!g_osdsys_str)
	{
		Console.WriteLn("eeloadHook2: Called before \"rom0:OSDSYS\" was found by eeloadHook()!");
		return;
	}

	const char *argString = EmuConfig.CurrentGameArgs.c_str();
	Console.WriteLn("eeloadHook2: Supplying launch argument(s) '%s' to ELF '%s'.", argString, (char *)PSM(g_osdsys_str));

	// Add args string after game's ELF name that was written over "rom0:OSDSYS" by eeloadHook(). In between the ELF name and args
	// string we insert a space character so that ParseArgumentString() has one continuous string to process.
	int game_len = strlen((char *)PSM(g_osdsys_str));
	memset(PSM(g_osdsys_str + game_len), 0x20, 1);
	strcpy((char *)PSM(g_osdsys_str + game_len + 1), EmuConfig.CurrentGameArgs.c_str());
#if DEBUG_LAUNCHARG
	Console.WriteLn("eeloadHook2: arg block is '%s'.", (char *)PSM(g_osdsys_str));
#endif
	int argc = ParseArgumentString(g_osdsys_str);

	// Back up 4 bytes from start of args block for every arg + 4 bytes for start of argv pointer block, write pointers
	uptr block_start = g_osdsys_str - (argc * 4);
	for (int a = 0; a < argc; a++)
	{
#if DEBUG_LAUNCHARG
		Console.WriteLn("eeloadHook2: Writing address %p to location %p.", g_argPtrs[a], block_start + (a * 4));
#endif
		memWrite32(block_start + (a * 4), g_argPtrs[a]);
	}

	// Save argc and argv as incoming arguments for EELOAD function which calls ExecPS2()
#if DEBUG_LAUNCHARG
	Console.WriteLn("eeloadHook2: Saving %d and %p in $a0 and $a1.", argc, block_start);
#endif
	cpuRegs.GPR.n.a0.SD[0] = argc;
	cpuRegs.GPR.n.a1.UD[0] = block_start;
}

inline bool isBranchOrJump(u32 addr)
{
	u32 op = memRead32(addr);
	const OPCODE& opcode = GetInstruction(op);

	// Return false for eret & syscall as they are branch type in pcsx2 debugging tools,
	// but shouldn't have delay slot in isBreakpointNeeded/isMemcheckNeeded.
	if ((opcode.flags == (IS_BRANCH | BRANCHTYPE_SYSCALL)) || (opcode.flags == (IS_BRANCH | BRANCHTYPE_ERET)))
		return false;

	return (opcode.flags & IS_BRANCH) != 0;
}

// The next two functions return 0 if no breakpoint is needed,
// 1 if it's needed on the current pc, 2 if it's needed in the delay slot
// 3 if needed in both

int isBreakpointNeeded(u32 addr)
{
	int bpFlags = 0;
	if (CBreakPoints::IsAddressBreakPoint(BREAKPOINT_EE, addr))
		bpFlags += 1;

	// there may be a breakpoint in the delay slot
	if (isBranchOrJump(addr) && CBreakPoints::IsAddressBreakPoint(BREAKPOINT_EE, addr+4))
		bpFlags += 2;

	return bpFlags;
}

int isMemcheckNeeded(u32 pc)
{
	if (CBreakPoints::GetNumMemchecks() == 0)
		return 0;

	u32 addr = pc;
	if (isBranchOrJump(addr))
		addr += 4;

	u32 op = memRead32(addr);
	const OPCODE& opcode = GetInstruction(op);

	if (opcode.flags & IS_MEMORY)
		return addr == pc ? 1 : 2;

	return 0;
}
