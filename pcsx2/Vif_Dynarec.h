// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#pragma once

#include "Vif.h"
#include "Vif_HashBucket.h"
#include "VU.h"

typedef u32 (*nVifCall)(void*, const void*);
typedef void (*nVifrecCall)(uptr dest, uptr src);

// 379 in the app (test version), "VU1 ligero": the VU1 UNPACK routines used last, by what they are translated for (nVifBlock's hash_key, key0
// and key1), so that a step of "Cadena sin el EE" (MTVU.cpp) calls its routine without writing the VIF's registers and reading them back.
// The VU thread's: each UNPACK's routine by its number (ForjaCadenaTramos.h, Numeros), from g_forja_upk_base; 0: not known yet. Emptied with
// the routines (dVifReset). 380 and 395 looked them up by a hash of the step, CYCLE and MASK: a cache line for each and ~60 instructions.
static constexpr u32 FORJA_UPK_NUMEROS = 8192;
extern u32 g_forja_upk_code[FORJA_UPK_NUMEROS];
extern uptr g_forja_upk_base;
extern void ForjaUpkLearn(u32 n, u32 a, u32 cl, u32 wl, u32 mask); // after the usual way ran it once
extern bool ForjaUpkCheck(u32 a, u32 cl, u32 wl, u32 mask, u32 code); // the same routine as nVifBlock's keys give

extern void _nVifUnpack(int idx, const u8* data, uint mode, bool isFill);
extern void dVifReset(int idx);
extern void dVifRelease(int idx);
extern void VifUnpackSSE_Init();

_vifT extern void dVifUnpack(const u8* data, bool isFill);

struct nVifStruct
{
	// Buffer for partial transfers (should always be first to ensure alignment)
	// Maximum buffer size is 256 (vifRegs.Num max range) * 16 (quadword)
	alignas(16) u8 buffer[256*16];
	u32            bSize; // Size of 'buffer'

	// VIF0 or VIF1 - provided for debugging helpfulness only, and is generally unused.
	// (templates are used for most or all VIF indexing)
	u32                     idx;

	u8*                     recWritePtr; // current write pos into the reserve
	u8*                     recEndPtr;

	HashBucket              vifBlocks;   // Vif Blocks


	nVifStruct() = default;
};

extern void resetNewVif(int idx);

alignas(16) extern nVifStruct nVif[2];
alignas(16) extern nVifCall nVifUpk[(2 * 2 * 16) * 4]; // ([USN][Masking][Unpack Type]) [curCycle]
alignas(16) extern u32      nVifMask[3][4][4];         // [MaskNumber][CycleNumber][Vector]

// Forja SX2: the VIF unpack recompiler was turned off for the PS4 bring-up ("avoid the native VIF code cache"), so every
// VIF1 unpack ran the generic loop: ~22 % of the VU1 thread in God of War II's heavy scenes (the sampler, 2026-10-15), with
// that thread the one holding the game back. The code cache is in the same RWX code map the EE and microVU recompilers use.
// Chosen when the CPU providers start (VMManager.cpp): on with /data/ForjaSX2/vm-vif-rapido while it is tested.
extern bool newVifDynaRec;
