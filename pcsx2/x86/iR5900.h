// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#pragma once

#include "Config.h"
#include "R5900.h"
#include "R5900_Profiler.h"
#include "VU.h"
#include "iCore.h"

#include "common/emitter/x86emitter.h"

// Register containing a pointer to our fastmem (4GB) area
#define RFASTMEMBASE x86Emitter::rbp

extern u32 maxrecmem;
extern u32 pc;             // recompiler pc
extern int g_branch;       // set for branch
extern u32 target;         // branch target
extern u32 s_nBlockCycles; // cycles of current block recompiling
extern bool s_nBlockInterlocked; // Current block has VU0 interlocking

// FPU clamping constants
alignas(16) extern const u32 g_minvals[4];
alignas(16) extern const u32 g_maxvals[4];

// x86 can use shorter displacement if it fits in an s8, so offset 144 bytes into the cpuRegs
// This will allow us to reach r1-r16 with a shorter encoding
// TODO: Actually figure out what things are used most often, maybe rearrange the cpuRegs struct, and point at that
#define R5900_TEXTPTR (&cpuRegs.GPR.r[9])

//////////////////////////////////////////////////////////////////////////////////////////
//

#define REC_FUNC(f) \
	void rec##f() \
	{ \
		recCall(Interp::f); \
	}

#define REC_FUNC_DEL(f, delreg) \
	void rec##f() \
	{ \
		if ((delreg) > 0) \
			_deleteEEreg(delreg, 1); \
		recCall(Interp::f); \
	}

#define REC_SYS(f) \
	void rec##f() \
	{ \
		recBranchCall(Interp::f); \
	}

#define REC_SYS_DEL(f, delreg) \
	void rec##f() \
	{ \
		if ((delreg) > 0) \
			_deleteEEreg(delreg, 1); \
		recBranchCall(Interp::f); \
	}

extern bool g_recompilingDelaySlot;

// Used for generating backpatch thunks for fastmem.
u8* recBeginThunk(u32 guest_pc); // 423 in the app: the instruction the thunk is for
u8* recEndThunk();

// used when processing branches
bool TrySwapDelaySlot(u32 rs, u32 rt, u32 rd, bool allow_loadstore);
void SaveBranchState();
void LoadBranchState();
// 216 in the app, "Bloques largos" (iR5900.cpp): a conditional branch the block goes on past, and a short "b" it goes over.
bool ForjaTraceKept(u32 bpc); // 217 in the app: BNEL lays out its sides the other way round when the block goes on past it
void ForjaTraceSnapshot(u32 bpc);
void ForjaTraceRestore(u32 bpc, bool xmm_too);
bool ForjaTraceGoOn(u32 bpc, u32 dest);
bool ForjaRegionTaken(u32 branchTo, u32* skip);
extern u32 g_forja_branch_pc; // 504 in the app: the branch being made, for ForjaBranchFlush (once)
extern u32 g_forja_salto_pc; // 600 in the app: the last one, not taken away by the flush
void ForjaBranchFlush(); // the registers to memory before a branch; with EEBloquesLargos = 4, only what a kept one needs // iR5900.cpp (502 in the app, "Regiones")

void recompileNextInstruction(bool delayslot, bool swapped_delay_slot);
void SetBranchReg();
extern u32 g_forja_call_ra; // 493 in the app: set around the two above for a call, and for a jr ra
extern bool g_forja_is_return;
void SetBranchImm(u32 imm);

void iFlushCall(int flushtype);
void recBranchCall(void (*func)());
void recCall(void (*func)());
u32 scaleblockcycles_clear();
// Forja SX2 (compilation 128): "CPU sin tirones": the add of the block's cycles so far, rewritable when only the CPU speed changes.
void ForjaCycleAddClear(const x86Emitter::xIndirect64orLess& mem);
void ForjaCycleAddClear(const x86Emitter::xRegister64& reg);
// 423 in the app, "Salidas cortas" (iR5900.cpp): the EE's clock for the code of an instruction, in memory or in r11.
void ForjaCycleLoad(const x86Emitter::xRegister64& reg);
void ForjaCycleStore(const x86Emitter::xRegister64& reg);
void ForjaCycleAddClearMem();
void ForjaEventNow(); // an event test at the block's end

namespace R5900
{
	namespace Dynarec
	{
		extern void recDoBranchImm(u32 branchTo, u32* jmpSkip, bool isLikely = false, bool swappedDelaySlot = false, u32 bpc = 0); // bpc, 504 in the app: the branch, if a long block may keep it
	} // namespace Dynarec
} // namespace R5900

////////////////////////////////////////////////////////////////////
// Constant Propagation - From here to the end of the header!

#define GPR_IS_CONST1(reg) (EE_CONST_PROP && (reg) < 32 && (g_cpuHasConstReg & (1 << (reg))))
#define GPR_IS_CONST2(reg1, reg2) (EE_CONST_PROP && (g_cpuHasConstReg & (1 << (reg1))) && (g_cpuHasConstReg & (1 << (reg2))))
#define GPR_IS_DIRTY_CONST(reg) (EE_CONST_PROP && (reg) < 32 && (g_cpuHasConstReg & (1 << (reg))) && (!(g_cpuFlushedConstReg & (1 << (reg)))))
#define GPR_SET_CONST(reg) \
	{ \
		if ((reg) < 32) \
		{ \
			g_cpuHasConstReg |= (1 << (reg)); \
			g_cpuFlushedConstReg &= ~(1 << (reg)); \
		} \
	}

#define GPR_DEL_CONST(reg) \
	{ \
		if ((reg) < 32) \
			g_cpuHasConstReg &= ~(1 << (reg)); \
	}

alignas(16) extern GPR_reg64 g_cpuConstRegs[32];
extern u32 g_cpuHasConstReg, g_cpuFlushedConstReg;

// finds where the GPR is stored and moves lower 32 bits to EAX
void _eeMoveGPRtoR(const x86Emitter::xRegister32& to, int fromgpr, bool allow_preload = true);
// 425 in the app, "Direcciones directas" (iR5900.cpp): to = the register + imm; the register with a load's or store's address.
void ForjaMoveGPRtoRAdd(const x86Emitter::xRegister32& to, int fromgpr, s32 imm);
int ForjaDirectAddress(int rs, s32 imm, s16* disp);
int ForjaDirectAddressQuad(int rs, s32 imm, s16* disp); // 494 in the app
bool ForjaAddressLive();
void ForjaFpuBlockStart(); // iFPU.cpp (496 in the app)
bool ForjaFlushKeepsFlags(); // iR5900.cpp (499 in the app): whether _eeFlushAllDirty would leave the flags as they are now
void ForjaFpuC(bool to_byte); // ditto
extern bool g_forja_fpu_chop; // 515 in the app
extern bool g_forja_full_short_active; // 515 in the app: "Decimales exactos cortos" (iFPUd.cpp), for the code of this recompiler buffer
extern int g_forja_fast_add_active; // 426 in the app: "Sumas sin saltos", for the code of this recompiler buffer; 427: 2 also without the clamps that change nothing
void _eeMoveGPRtoR(const x86Emitter::xRegister64& to, int fromgpr, bool allow_preload = true);
void _eeMoveGPRtoM(uptr to, int fromgpr); // 32-bit only

void _eeFlushAllDirty();
void _eeOnWriteReg(int reg, int signext);

// totally deletes from const, xmm, and mmx entries
// if flush is 1, also flushes to memory
// if 0, only flushes if not an xmm reg (used when overwriting lower 64bits of reg)
void _deleteEEreg(int reg, int flush);
void _deleteEEreg128(int reg);

void _flushEEreg(int reg, bool clear = false);

int _eeTryRenameReg(int to, int from, int fromx86, int other, int xmminfo);

//////////////////////////////////////
// Templates for code recompilation //
//////////////////////////////////////

typedef void (*R5900FNPTR)();
typedef void (*R5900FNPTR_INFO)(int info);

#define EERECOMPILE_CODE0(fn, xmminfo) \
	void rec##fn(void) \
	{ \
		EE::Profiler.EmitOp(eeOpcode::fn); \
		eeRecompileCode0(rec##fn##_const, rec##fn##_consts, rec##fn##_constt, rec##fn##_, (xmminfo)); \
	}
#define EERECOMPILE_CODERC0(fn, xmminfo) \
	void rec##fn(void) \
	{ \
		EE::Profiler.EmitOp(eeOpcode::fn); \
		eeRecompileCodeRC0(rec##fn##_const, rec##fn##_consts, rec##fn##_constt, rec##fn##_, (xmminfo)); \
	}

#define EERECOMPILE_CODEX(codename, fn, xmminfo) \
	void rec##fn(void) \
	{ \
		EE::Profiler.EmitOp(eeOpcode::fn); \
		codename(rec##fn##_const, rec##fn##_, (xmminfo)); \
	}

#define EERECOMPILE_CODEI(codename, fn, xmminfo) \
	void rec##fn(void) \
	{ \
		EE::Profiler.EmitOp(eeOpcode::fn); \
		codename(rec##fn##_const, rec##fn##_, (xmminfo)); \
	}

//
// MMX/XMM caching helpers
//

// rd = rs op rt
void eeRecompileCodeRC0(R5900FNPTR constcode, R5900FNPTR_INFO constscode, R5900FNPTR_INFO consttcode, R5900FNPTR_INFO noconstcode, int xmminfo);
// rt = rs op imm16
void eeRecompileCodeRC1(R5900FNPTR constcode, R5900FNPTR_INFO noconstcode, int xmminfo);
// rd = rt op sa
void eeRecompileCodeRC2(R5900FNPTR constcode, R5900FNPTR_INFO noconstcode, int xmminfo);

#define FPURECOMPILE_CONSTCODE(fn, xmminfo) \
	void rec##fn(void) \
	{ \
		if (CHECK_FPU_FULL) \
			eeFPURecompileCode(DOUBLE::rec##fn##_xmm, R5900::Interpreter::OpcodeImpl::COP1::fn, xmminfo); \
		else \
			eeFPURecompileCode(rec##fn##_xmm, R5900::Interpreter::OpcodeImpl::COP1::fn, xmminfo); \
	}

// rd = rs op rt (all regs need to be in xmm)
int eeRecompileCodeXMM(int xmminfo);
void eeFPURecompileCode(R5900FNPTR_INFO xmmcode, R5900FNPTR fpucode, int xmminfo);
