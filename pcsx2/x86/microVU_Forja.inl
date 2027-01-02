// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#pragma once

// Forja SX2, 610-614 in the app: the VU1's programs in fewer x86 instructions, with the same results bit for bit. The Jaguar decodes two
// instructions a cycle and the VU1 of a full-speed game runs about 8 per VU cycle, so what these pieces leave out is time. Measured on
// 4,096 real runs of three games (the "counts" of the bench): a fifth of what ran was turning VI registers into addresses, an eighth
// shuffles that take one lane out of a register and put it back. Only the VU1's microprograms, only with AVX. Each has its marker, read
// at the game's start (ps4/vm/main.cpp), before the first compile.
extern std::atomic<bool> g_forja_vu1_addr2; // 610, vm-vu1-direcciones-no
extern std::atomic<bool> g_forja_vu1_minmax_int; // 611, vm-vu1-maxmin-no
extern std::atomic<bool> g_forja_vu1_block_end; // 613, vm-vu1-bloques-cortos-no
extern std::atomic<bool> g_forja_vu1_clip; // 614, vm-vu1-clip-corto-no

static __fi bool ForjaLanesOn(const microVU& mVU)
{
	return mVU.index != 0 && x86Emitter::use_avx && g_forja_vu1_lanes.load(std::memory_order_relaxed);
}

static __fi bool ForjaMinMaxInt(const microVU& mVU)
{
	return mVU.index != 0 && x86Emitter::use_avx && g_forja_vu1_minmax_int.load(std::memory_order_relaxed) &&
	       !g_orbis_vu_fast_minmax.load(std::memory_order_relaxed);
}

//------------------------------------------------------------------
// 610, "Direcciones en dos pasos"
//------------------------------------------------------------------

// The address of the quadword (VI + imm) & 0x3ff was movzx, add, and, shl, and the access [rax + base]. (VI + imm) * 2 in one LEA, masked
// with 0x3ff * 2, and the access as [base + rax * 8]: the mask drops whatever the VI's register has above its bits, so no movzx. With
// vi00 the address is known here and nothing is computed. `base` is the 158's register with VU memory's address.
static __fi bool ForjaAddrShort(const microVU& mVU)
{
	return mVU.index != 0 && g_forja_vu1_addr2.load(std::memory_order_relaxed) && g_forja_vu1_mem_reg.load(std::memory_order_relaxed) &&
	       !EmuConfig.Gamefixes.IbitHack;
}

static xAddressVoid ForjaMemQuad(microVU& mVU, sptr byte_offset, bool constant)
{
	bool reused = false;
	const xAddressReg base = mVU.regAlloc->ForjaMemBase(mVU.regs().Mem, reused);
	(reused ? g_forja_vu1_mem_reg_reuses : g_forja_vu1_mem_reg_loads).fetch_add(1, std::memory_order_relaxed);
	return constant ? xAddressVoid(base, byte_offset) : xAddressVoid(base, gprT1q, 8, byte_offset);
}

// gprT1 = ((vi_reg + imm) & 0x3ff) * 2. Only the low 10 bits of vi_reg count.
static __fi void ForjaAddrFromReg(const xRegister32& vi_reg, s32 imm)
{
	const xAddressReg r(vi_reg.GetId());
	xLEA(gprT1, ptr[xAddressVoid(r, r, 1, imm * 2)], true);
	xAND(gprT1, 0x7fe);
}

// The operand of an LQ/SQ/ILW/ISW, or nothing when the old code has to make it.
static std::optional<xAddressVoid> ForjaVUAddr(microVU& mVU, int vi, s32 imm, s32 byte_offset)
{
	if (EmuConfig.Gamefixes.IbitHack)
		return std::nullopt;
	if (!ForjaAddrShort(mVU))
		return mVUoptimizeConstantAddr(mVU, vi, imm, byte_offset);
	if (vi == 0)
		return ForjaMemQuad(mVU, ((imm & 0x3ff) << 4) + byte_offset, true);
	const xRegister32& src = mVU.regAlloc->allocGPR(vi);
	ForjaAddrFromReg(src, imm);
	mVU.regAlloc->clearNeeded(src);
	return ForjaMemQuad(mVU, byte_offset, false);
}

//------------------------------------------------------------------
// 611, "MAX y MINI con enteros"
//------------------------------------------------------------------

// MAX and MINI compare as sign and magnitude: floats as integers, except that two negatives compare the other way round. It was ten
// instructions (both operands turned into two's complement, a compare and a select by hand). The SSE4.1 integer MAX is already right in
// every lane where one of the two isn't negative; where both are, the right one is the integer MIN (and the reverse for MINI). When one
// operand is known not to be negative (vf00, or an I value that isn't: the clamps to 0, 1 or 255 the games do) one instruction is all.
// Equal operands are equal bit for bit, so which one is taken doesn't matter.
static void ForjaMinMaxOp(microVU& mVU, const xmm& dst, const xmm& a, const xmm& b, bool known_positive, bool min)
{
	if (known_positive)
	{
		if (min) xPMIN.SD(dst, a, b);
		else     xPMAX.SD(dst, a, b);
		return;
	}
	const xmm& t1 = mVU.regAlloc->allocReg();
	const xmm& t2 = mVU.regAlloc->allocReg();
	if (min) { xPMIN.SD(t1, a, b); xPMAX.SD(t2, a, b); }
	else     { xPMAX.SD(t1, a, b); xPMIN.SD(t2, a, b); }
	xPAND(dst, a, b); // the sign bit: both negative
	xBLEND.VPS(dst, t1, t2, dst);
	*(xGetPtr() - 1) = static_cast<u8>(dst.Id << 4); // the mask's register goes in the high half of the last byte; the emitter leaves it in the low one
	mVU.regAlloc->clearNeeded(t1);
	mVU.regAlloc->clearNeeded(t2);
}

//------------------------------------------------------------------
// 612, "Carriles en su sitio"
//------------------------------------------------------------------

// An instruction that writes one lane shuffled that lane of each source down to lane 0, worked there with the scalar form, and shuffled
// it back up (an ACC twice). Here it works with the packed form on the cached registers as they are and a blend keeps the lane it writes:
// the same operation on the same bits in that lane (the others are thrown away). The same for what loads, moves or converts some lanes.
// ADD and MUL without the emitter's "commutative" mark, which swaps the operands of the packed forms when that saves a byte: with two
// NaN the first one is the result.
static const xImplSimd_3Arg s_forja_add_ps = {SIMDInstructionInfo(0x58)};
static const xImplSimd_3Arg s_forja_sub_ps = {SIMDInstructionInfo(0x5c)};
static const xImplSimd_3Arg s_forja_mul_ps = {SIMDInstructionInfo(0x59)};

static __fi int ForjaBlendMask(int xyzw)
{
	return ((xyzw & 1) << 3) | ((xyzw & 2) << 1) | ((xyzw & 4) >> 1) | ((xyzw & 8) >> 3);
}

static __fi int ForjaLane(int xyzw) // of a single one
{
	return xyzw == 8 ? 0 : xyzw == 4 ? 1 : xyzw == 2 ? 2 : 3;
}

// An FMAC of one lane can go this way: nothing clamps its operands or its result, and no gamefix changes the addition or the flags.
static bool ForjaLaneFmac(const microVU& mVU)
{
	return ForjaLanesOn(mVU) && !clampE && !CHECK_VU_OVERFLOW(mVU.index) && !CHECK_VU_SIGN_OVERFLOW(mVU.index) && !CHECK_VUADDSUBHACK &&
	       !CHECK_VUOVERFLOWHACK && !ForjaMacEnd(mVU);
}

// The second operand of an FMAC with every lane in its place, not to be written. `known_positive`: no lane of it has its sign set.
static xmm ForjaOperandFt(microVU& mVU, int opCase, bool& known_positive)
{
	known_positive = false;
	if (opCase == 1)
	{
		known_positive = _Ft_ == 0;
		return mVU.regAlloc->allocReg(_Ft_);
	}
	if (opCase == 2)
	{
		known_positive = _Ft_ == 0;
		if (_XYZW_SS && ForjaLane(_X_Y_Z_W) == static_cast<int>(_bc_))
			return mVU.regAlloc->allocReg(_Ft_);
		if (_Ft_ == 0) // 0, 0, 0, 1
		{
			const xmm t = mVU.regAlloc->allocReg();
			if (_bc_ == 3)
				xMOVAPS(t, ptr128[mVUglob.one]);
			else
				xPXOR(t, t);
			return t;
		}
		const xmm src = mVU.regAlloc->allocReg(_Ft_);
		const xmm t = mVU.regAlloc->allocReg();
		mVUunpack_xyzw(t, src, _bc_);
		mVU.regAlloc->clearNeeded(src);
		return t;
	}
	if (opCase == 3)
	{
		known_positive = mVU.forjaIKnown && !(mVU.forjaIValue & 0x80000000);
		return mVU.regAlloc->allocReg(33); // stays cached, all lanes the same, until the next I
	}
	if (_XYZW_SS && ForjaLane(_X_Y_Z_W) == static_cast<int>(mVUinfo.readQ))
		return xmmPQ;
	const xmm t = mVU.regAlloc->allocReg();
	getQreg(t, mVUinfo.readQ);
	return t;
}

// mVUupdateFlags for one lane that is in its place. The status flag's instance gets the bits where it had them: lane 0's when the MAC flag
// isn't computed too, the MAC flag's when it is.
static void ForjaLaneFlags(microVU& mVU, const xmm& reg)
{
	if (!sFLAG.doFlag && !mFLAG.doFlag)
		return;
	const x32& mReg = gprT1;
	const x32& sReg = getFlagReg(sFLAG.write);
	const int lane = ForjaLane(_X_Y_Z_W);
	const xmm& t = mVU.regAlloc->allocReg();
	if (sFLAG.doFlag)
	{
		mVUallocSFLAGa(sReg, sFLAG.lastWrite);
		if (sFLAG.doNonSticky)
			xAND(sReg, 0xfffc00ff);
	}
	xMOVMSKPS(mReg, reg);
	xXOR.PS(t, t);
	xCMPEQ.PS(t, reg);
	xMOVMSKPS(gprT2, t);
	xSHL(mReg, 4);
	xOR(mReg, gprT2);
	xAND(mReg, 0x11 << lane);
	const int shift = (mFLAG.doFlag ? 3 - lane : 0) - lane;
	if (shift > 0)
		xSHL(mReg, shift);
	else if (shift < 0)
		xSHR(mReg, -shift);
	if (mFLAG.doFlag)
		mVUallocMFLAGb(mVU, mReg, mFLAG.write);
	if (sFLAG.doFlag)
	{
		xOR(sReg, mReg);
		if (sFLAG.doNonSticky)
		{
			xSHL(mReg, 8);
			xOR(sReg, mReg);
		}
	}
	mVU.regAlloc->clearNeeded(t);
}

// One lane of any FMAC. `kind`: 0, Fs op Ft (op 0 and 5 ADD, 1 SUB, 2 MUL, 3 MAX, 4 MINI); 1, ACC op Fs * Ft into the ACC; 2, Fs * Ft + ACC;
// 3, ACC - Fs * Ft.
static void ForjaLaneOp(microVU& mVU, int opCase, int kind, int opType, bool isACC)
{
	bool known_positive = false;
	const xmm Ft = ForjaOperandFt(mVU, opCase, known_positive);
	const xmm Fs = mVU.regAlloc->allocReg(_Fs_);
	const xmm T = mVU.regAlloc->allocReg();
	if (kind == 0)
	{
		if (opType == 3 || opType == 4)
			ForjaMinMaxOp(mVU, T, Fs, Ft, known_positive || _Fs_ == 0, opType == 4);
		else
			(opType == 2 ? s_forja_mul_ps : opType == 1 ? s_forja_sub_ps : s_forja_add_ps)(T, Fs, Ft);
	}
	else
	{
		const xmm ACC = mVU.regAlloc->allocReg(32);
		s_forja_mul_ps(T, Fs, Ft);
		if (kind == 2)
			s_forja_add_ps(T, T, ACC);
		else if (kind == 3 || opType == 1)
			s_forja_sub_ps(T, ACC, T);
		else
			s_forja_add_ps(T, ACC, T);
		mVU.regAlloc->clearNeeded(ACC);
	}
	if (opType != 3 && opType != 4)
		ForjaLaneFlags(mVU, T);
	mVU.regAlloc->ForjaMerge(isACC ? 32 : _Fd_, T, ForjaBlendMask(_X_Y_Z_W), true);
	mVU.regAlloc->clearNeeded(Fs);
	mVU.regAlloc->clearNeeded(Ft);
}

// mVUsaveReg without touching the register: some lanes of a cached one to memory.
static void ForjaStoreLanes(microVU& mVU, const xmm& reg, const xAddressVoid& ptr, int xyzw)
{
	switch (xyzw)
	{
		case 4: xEXTRACTPS(ptr32[ptr + 4], reg, 1); break;
		case 2: xEXTRACTPS(ptr32[ptr + 8], reg, 2); break;
		case 1: xEXTRACTPS(ptr32[ptr + 12], reg, 3); break;
		case 6: // YZ
		{
			const xmm& t = mVU.regAlloc->allocReg();
			xPSHUF.D(t, reg, 0xc9);
			xMOVL.PS(ptr64[ptr + 4], t);
			mVU.regAlloc->clearNeeded(t);
			break;
		}
		default: mVUsaveReg(reg, ptr, xyzw, true); break; // the rest don't change it
	}
}

// LQI and LQD: the lanes into VF `vf` (not 0), as LQ does.
static void ForjaLoadLanes(microVU& mVU, int vf, const xAddressVoid& from, int xyzw)
{
	if (ForjaLanesOn(mVU) && xyzw != 0xf && vf)
	{
		mVU.regAlloc->ForjaMergeMem(vf, from, ForjaBlendMask(xyzw));
		return;
	}
	const xmm& Ft = mVU.regAlloc->allocReg(-1, vf, xyzw);
	mVUloadReg(Ft, from, xyzw);
	mVU.regAlloc->clearNeeded(Ft);
}

// SQI and SQD: Fs's lanes to memory, as SQ does.
static void ForjaStoreFs(microVU& mVU, const xAddressVoid& to)
{
	if (ForjaLanesOn(mVU))
	{
		const xmm& src = mVU.regAlloc->allocReg(_Fs_);
		ForjaStoreLanes(mVU, src, to, _X_Y_Z_W);
		mVU.regAlloc->clearNeeded(src);
		return;
	}
	const xmm& Fs = mVU.regAlloc->allocReg(_Fs_, _XYZW_PS ? -1 : 0, _X_Y_Z_W);
	mVUsaveReg(Fs, to, _X_Y_Z_W, 1);
	mVU.regAlloc->clearNeeded(Fs);
}

//------------------------------------------------------------------
// 613, "Bloques mas cortos"
//------------------------------------------------------------------

static __fi bool ForjaBlockEnd(const microVU& mVU)
{
	return mVU.index != 0 && x86Emitter::use_avx && g_forja_vu1_block_end.load(std::memory_order_relaxed);
}

// Every block starts by looking whether the VU has cycles left, and carried in its middle the ~300 bytes that save the VU's state when it
// hasn't: hardly ever run, and in the way of the instruction cache on every pass. Now those are here once, and the block says which state
// is its own, its PC and its latest flag instances. The same as mVUendProgram(mVU, &mFC, 0) with nothing cached.
static void ForjaEarlyExit(const microRegInfo* pState, u32 pc, u32 instances)
{
	microVU& mVU = microVU1;
	VURegs& r = mVU.regs();
	std::memcpy(&mVU.prog.lpState, pState, sizeof(microRegInfo));
	const u32* const pq = mVU.xmmBackup[xmmPQ.Id];
	r.VI[REG_Q].UL = pq[0];
	r.pending_q = pq[1];
	r.VI[REG_P].UL = pq[2];
	r.pending_p = pq[3];
	const u32 s = r.micro_statusflags[instances & 3]; // mVUallocSFLAGc
	r.VI[REG_STATUS_FLAG].UL = ((s & 0x0f00) ? 0x01 : 0) | ((s & 0xf000) ? 0x02 : 0) | ((s & 0x000f) ? 0x40 : 0) | ((s & 0x00f0) ? 0x80 : 0) | ((s & 0xffff0000) >> 14);
	r.VI[REG_MAC_FLAG].UL = static_cast<u16>(mVU.macFlag[(instances >> 2) & 3]);
	r.VI[REG_CLIP_FLAG].UL = mVU.clipFlag[(instances >> 4) & 3];
	std::memcpy(r.micro_macflags, mVU.macFlag, 16);
	std::memcpy(r.micro_clipflags, mVU.clipFlag, 16);
	r.VI[REG_TPC].UL = pc;
	if (THREAD_VU1)
		mVUEBit();
}

static void ForjaGenerateEarlyExit(microVU& mVU)
{
	mVU.forjaEarlyExit = xGetAlignedCallTarget();
	xMOVAPS(ptr128[&mVU.xmmBackup[xmmPQ.Id][0]], xmmPQ);
	xMOV(ptr32[&mVU.regs().micro_statusflags[0]], gprF0);
	xMOV(ptr32[&mVU.regs().micro_statusflags[1]], gprF1);
	xMOV(ptr32[&mVU.regs().micro_statusflags[2]], gprF2);
	xMOV(ptr32[&mVU.regs().micro_statusflags[3]], gprF3);
	xFastCall((void*)ForjaEarlyExit); // its arguments are already in their registers
	xJMP(mVU.exitFunct);
}

// The block's start: `cycles` above 0, or out. `instances`: getLastFlagInst's for the status (bits 0-1), MAC (2-3) and clip flag (4-5).
static void ForjaTestCycles(microVU& mVU, u32 instances)
{
	xCMP(ptr32[&mVU.cycles], 0);
	xForwardJump8 has_cycles(Jcc_Greater);
	xLoadFarAddr(arg1reg, &mVUpBlock->pState);
	xMOV(arg2regd, xPC);
	xMOV(xRegister32(arg3reg), instances);
	xJMP(mVU.forjaEarlyExit);
	has_cycles.SetTarget();
	xSUB(ptr32[&mVU.cycles], mVUcycles);
}

// The four instances of the MAC or clip flag put in order at a block's end, in two instructions: the load goes with the shuffle. When the
// four end as the same one, only that one is loaded: whoever has just written it did it with a 4-byte store, and a 16-byte load would
// have to wait until it reached the cache.
static void ForjaShuffleFlags(u32* flags, u32 order, const xmm& t)
{
	static constexpr xImplSimd_2Arg broadcast{SIMDInstructionInfo(0x18).p66().m0f38()}; // vbroadcastss
	if (order == 0xe4)
		return; // each in its place
	if (order == (order & 3) * 0x55)
		broadcast(t, ptr32[&flags[order & 3]]);
	else
		xPSHUF.D(t, ptr128[flags], static_cast<u8>(order));
	xMOVAPS(ptr128[flags], t);
}

// A conditional branch's VI, kept for the block's end. Only its low 16 bits are compared there, so no movzx.
static bool ForjaBranchVI(microVU& mVU, int vi)
{
	if (!ForjaBlockEnd(mVU) || isBadOrEvil)
		return false;
	const xRegister32& reg = mVU.regAlloc->allocGPR(vi);
	xMOV(ptr32[&mVU.branch], reg);
	mVU.regAlloc->clearNeeded(reg);
	return true;
}

//------------------------------------------------------------------
// 614, "CLIP y producto vectorial cortos"
//------------------------------------------------------------------

static __fi bool ForjaShortClip(const microVU& mVU)
{
	return mVU.index != 0 && x86Emitter::use_avx && g_forja_vu1_clip.load(std::memory_order_relaxed);
}

alignas(16) static const u32 s_forja_denormal_top[4] = {0x007fffff, 0x007fffff, 0x007fffff, 0x007fffff};

// CLIP's six bits in gprT2: x, y and z of `vs` above |w| of `vt`, or below -|w|, as integers. A denormal of vs counts as zero, which is
// never above: instead of flushing it, |w| goes up to the largest denormal, and whatever isn't one compares the same with both.
static void ForjaClipBits(microVU& mVU, int vs, int vt)
{
	const xmm fs = mVU.regAlloc->allocReg(vs);
	const xmm ft = mVU.regAlloc->allocReg(vt);
	const xmm w = mVU.regAlloc->allocReg();
	const xmm above = mVU.regAlloc->allocReg();
	const xmm below = mVU.regAlloc->allocReg();
	xPSHUF.D(w, ft, 0xff);
	xPAND(w, w, ptr128[mVUglob.absclip]);
	xPMAX.SD(w, w, ptr128[s_forja_denormal_top]);
	xPXOR(below, fs, ptr128[mVUglob.signbit]);
	xPCMP.GTD(above, fs, w);
	xPCMP.GTD(below, below, w);
	xPBLEND.W(below, above, 0x55);
	xPACK.SSWB(below, below);
	xPMOVMSKB(gprT2, below);
	xAND(gprT2, 0x3f);
	mVU.regAlloc->clearNeeded(fs);
	mVU.regAlloc->clearNeeded(ft);
	mVU.regAlloc->clearNeeded(w);
	mVU.regAlloc->clearNeeded(above);
	mVU.regAlloc->clearNeeded(below);
}
