// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#pragma once

#include "GSRegs.h"
#include "GSVector.h"
#include "GSTables.h"
#include "GSAlignedClass.h"
#include "GSXXH.h"

class GSLocalMemory;
class GSTexture;

class alignas(32) GSClut final : public GSAlignedClass<32>
{
	static constexpr u32 CLUT_ALLOC_SIZE = 4096 * 2;

	static const GSVector4i m_bm;
	static const GSVector4i m_gm;
	static const GSVector4i m_rm;

	GSLocalMemory* m_mem;

	u32 m_CBP[2] = {};
	u16* m_clut = nullptr;
	u32* m_buff32 = nullptr;
	u64 m_forja_hash = 0; // 579
	u32 m_forja_hashed = 0; // of how many colours; 0: the table changed
	u64* m_buff64 = nullptr;

	struct alignas(32) WriteState
	{
		GIFRegTEX0 TEX0;
		GIFRegTEXCLUT TEXCLUT;
		u8 dirty;
		u64 next_tex0;
		bool IsDirty(const GIFRegTEX0& TEX0, const GIFRegTEXCLUT& TEXCLUT);
	} m_write = {};

	struct alignas(32) ReadState
	{
		GIFRegTEX0 TEX0;
		GIFRegTEXA TEXA;
		bool dirty;
		bool adirty;
		int amin, amax;
		bool IsDirty(const GIFRegTEX0& TEX0);
		bool IsDirty(const GIFRegTEX0& TEX0, const GIFRegTEXA& TEXA);
	} m_read = {};

	GSTexture* m_gpu_clut4 = nullptr;
	GSTexture* m_gpu_clut8 = nullptr;
	GSTexture* m_current_gpu_clut = nullptr;
	GSTexture* m_last_gpu_clut = nullptr;
	GSVector2i m_gpu_clut_last_offset = 0;
	u64 m_gpu_clut_draw = 0;
	bool m_gpu_clut_dirty = true;

	typedef void (GSClut::*writeCLUT)(const GIFRegTEX0& TEX0, const GIFRegTEXCLUT& TEXCLUT);

	writeCLUT m_wc[2][16][64];

	void WriteCLUT32_I8_CSM1(const GIFRegTEX0& TEX0, const GIFRegTEXCLUT& TEXCLUT);
	void WriteCLUT32_I4_CSM1(const GIFRegTEX0& TEX0, const GIFRegTEXCLUT& TEXCLUT);
	void WriteCLUT16_I8_CSM1(const GIFRegTEX0& TEX0, const GIFRegTEXCLUT& TEXCLUT);
	void WriteCLUT16_I4_CSM1(const GIFRegTEX0& TEX0, const GIFRegTEXCLUT& TEXCLUT);
	void WriteCLUT16S_I8_CSM1(const GIFRegTEX0& TEX0, const GIFRegTEXCLUT& TEXCLUT);
	void WriteCLUT16S_I4_CSM1(const GIFRegTEX0& TEX0, const GIFRegTEXCLUT& TEXCLUT);

	template <int n>
	void WriteCLUT32_CSM2(const GIFRegTEX0& TEX0, const GIFRegTEXCLUT& TEXCLUT);
	template <int n>
	void WriteCLUT16_CSM2(const GIFRegTEX0& TEX0, const GIFRegTEXCLUT& TEXCLUT);
	template <int n>
	void WriteCLUT16S_CSM2(const GIFRegTEX0& TEX0, const GIFRegTEXCLUT& TEXCLUT);

	void WriteCLUT_NULL(const GIFRegTEX0& TEX0, const GIFRegTEXCLUT& TEXCLUT);

	static void WriteCLUT_T32_I8_CSM1(const u32* RESTRICT src, u16* RESTRICT clut, u16 offset);
	static void WriteCLUT_T32_I4_CSM1(const u32* RESTRICT src, u16* RESTRICT clut);
	static void WriteCLUT_T16_I8_CSM1(const u16* RESTRICT src, u16* RESTRICT clut);
	static void WriteCLUT_T16_I4_CSM1(const u16* RESTRICT src, u16* RESTRICT clut);
	static void ReadCLUT_T32_I4_Swizzled(const u16* RESTRICT clut, u32* RESTRICT dst);
	static void ReadCLUT_T32_I8(const u16* RESTRICT clut, u32* RESTRICT dst, int offset);
	static void ReadCLUT_T32_I4(const u16* RESTRICT clut, u32* RESTRICT dst);
	//static void ReadCLUT_T32_I4(const u16* RESTRICT clut, u32* RESTRICT dst32, u64* RESTRICT dst64);
	//static void ReadCLUT_T16_I8(const u16* RESTRICT clut, u32* RESTRICT dst);
	//static void ReadCLUT_T16_I4(const u16* RESTRICT clut, u32* RESTRICT dst);
	//static void ReadCLUT_T16_I4(const u16* RESTRICT clut, u32* RESTRICT dst32, u64* RESTRICT dst64);
public:
	static void ExpandCLUT64_T32_I8(const u32* RESTRICT src, u64* RESTRICT dst);

private:
	static void ExpandCLUT64_T32(const GSVector4i& hi, const GSVector4i& lo0, const GSVector4i& lo1, const GSVector4i& lo2, const GSVector4i& lo3, GSVector4i* dst);
	static void ExpandCLUT64_T32(const GSVector4i& hi, const GSVector4i& lo, GSVector4i* dst);
	//static void ExpandCLUT64_T16_I8(const u32* RESTRICT src, u64* RESTRICT dst);
	static void ExpandCLUT64_T16(const GSVector4i& hi, const GSVector4i& lo0, const GSVector4i& lo1, const GSVector4i& lo2, const GSVector4i& lo3, GSVector4i* dst);
	static void ExpandCLUT64_T16(const GSVector4i& hi, const GSVector4i& lo, GSVector4i* dst);

	static void Expand16(const u16* RESTRICT src, u32* RESTRICT dst, int w, const GIFRegTEXA& TEXA);

public:
	GSClut(GSLocalMemory* mem);
	~GSClut();

	__fi GSTexture* GetGPUTexture() const { return m_current_gpu_clut; }
	__fi void SetGPUTextureDirty(u64 draw, GSTexture* texture)
	{
		if (texture == m_last_gpu_clut && draw > m_gpu_clut_draw)
		{
			m_gpu_clut_draw = draw;
			m_gpu_clut_dirty = true;
		}
	}
	void Reset();
	bool InvalidateRange(u32 start_block, u32 end_block, bool is_draw = false);
	u8 IsInvalid();
	void ClearDrawInvalidity();
	u32 GetCLUTCBP();
	u32 GetCLUTCPSM();
	void SetNextCLUTTEX0(u64 CBP);
	bool CanLoadCLUT(const GIFRegTEX0& TEX0, const bool update_CBP = false);
	bool WriteTest(const GIFRegTEX0& TEX0, const GIFRegTEXCLUT& TEXCLUT);
	void Write(const GIFRegTEX0& TEX0, const GIFRegTEXCLUT& TEXCLUT);
	//void Read(const GIFRegTEX0& TEX0);
	void Read32(const GIFRegTEX0& TEX0, const GIFRegTEXA& TEXA);
	void GetAlphaMinMax32(int& amin, int& amax);
#if defined(PCSX2_PS4)
	// 183 in the app, "A/B en un dibujo": a slot's CLUT kept aside and put back (the table with its mirror, the last load and the base
	// addresses; Read32 expands it again).
	struct ForjaSaved
	{
		alignas(32) u16 clut[1024];
		WriteState write;
		u32 cbp[2];
	};
	void ForjaSave(ForjaSaved& s) const
	{
		std::memcpy(s.clut, m_clut, sizeof(s.clut));
		s.write = m_write;
		s.cbp[0] = m_CBP[0];
		s.cbp[1] = m_CBP[1];
	}
	// 333 in the app (test version), "Pares juntos": the last load is that TEX0's palette and nothing has written over it since, so
	// loading it again would give the same table.
	bool ForjaHolds(const GIFRegTEX0& TEX0) const
	{
		constexpr u64 mask = 0x1FFFFFE000000000ull; // CSA CSM CPSM CBP, as IsDirty
		return m_write.dirty == 0 && ((m_write.TEX0.U64 ^ TEX0.U64) & mask) == 0 && m_write.TEX0.PSM == TEX0.PSM;
	}
	void ForjaRestore(const ForjaSaved& s)
	{
		std::memcpy(m_clut, s.clut, sizeof(s.clut));
		m_write = s.write;
		m_CBP[0] = s.cbp[0];
		m_CBP[1] = s.cbp[1];
		m_read.dirty = true;
	}
	// 579 in the app, "A/B ligero": a joined draw's slots looked at where they are kept, and the loaded table left where it is meanwhile: four
	// copies of 2 KB less a run. Nothing loads a palette between ForjaHold and ForjaBack (a slot's table is only read).
	struct ForjaHeld
	{
		WriteState write;
		u32 cbp[2];
	};
	void ForjaHold(ForjaHeld& h) const
	{
		h.write = m_write;
		h.cbp[0] = m_CBP[0];
		h.cbp[1] = m_CBP[1];
	}
	void ForjaLook(ForjaSaved& s)
	{
		m_clut = s.clut;
		m_write = s.write;
		m_CBP[0] = s.cbp[0];
		m_CBP[1] = s.cbp[1];
		m_read.dirty = true;
	}
	void ForjaBack(const ForjaHeld& h)
	{
		m_clut = ForjaOwn();
		m_write = h.write;
		m_CBP[0] = h.cbp[0];
		m_CBP[1] = h.cbp[1];
		m_read.dirty = true;
	}
	u16* ForjaOwn() const { return reinterpret_cast<u16*>(reinterpret_cast<u8*>(m_buff32) - 2048); } // as the constructor lays them
	// 335 in the app, "GS en dos hilos" (pcsx2/GS/ForjaGsDosHilos.h): what decides whether a palette loads, without its colours.
	struct ForjaMeta
	{
		u64 tex0, texclut, next_tex0;
		u32 cbp[2];
		u32 dirty, zero;
	};
	void ForjaGetMeta(ForjaMeta& m) const
	{
		m.tex0 = m_write.TEX0.U64;
		m.texclut = m_write.TEXCLUT.U64;
		m.next_tex0 = m_write.next_tex0;
		m.cbp[0] = m_CBP[0];
		m.cbp[1] = m_CBP[1];
		m.dirty = m_write.dirty;
		m.zero = 0;
	}
	void ForjaPutMeta(const ForjaMeta& m)
	{
		m_write.TEX0.U64 = m.tex0;
		m_write.TEXCLUT.U64 = m.texclut;
		m_write.next_tex0 = m.next_tex0;
		m_CBP[0] = m.cbp[0];
		m_CBP[1] = m.cbp[1];
		m_write.dirty = static_cast<u8>(m.dirty);
	}
	// 579 in the app: the last load and what came with it are those of m.
	bool ForjaIsMeta(const ForjaMeta& m) const
	{
		return ((m_write.TEX0.U64 ^ m.tex0) | (m_write.TEXCLUT.U64 ^ m.texclut) | (m_CBP[0] ^ m.cbp[0]) | (m_CBP[1] ^ m.cbp[1]) | (m_write.dirty ^ m.dirty)) == 0;
	}
	// 594 in the app: InvalidateRange with these would leave everything as it is (false: ask it).
	bool ForjaRangeFar(u32 start_block, u32 end_block) const
	{
		const u32 cbp = static_cast<u32>(m_write.next_tex0 >> 37) & 0x3fff;
		return end_block >= start_block && (cbp + 3 < start_block || end_block < cbp);
	}
	// Write in the front, which has no GS memory to load the colours from.
	void ForjaWriteMeta(const GIFRegTEX0& TEX0, const GIFRegTEXCLUT& TEXCLUT)
	{
		m_write.TEX0 = TEX0;
		m_write.TEXCLUT = TEXCLUT;
		m_write.dirty = 0;
	}
#endif

	u32 operator[](size_t i) const { return m_buff32[i]; }

	operator const u32*() const { return m_buff32; }
	// 579 in the app: the hash of the palette Read32 left (GSTextureCache::PaletteKeyHash's), taken once for all who look for a texture with it.
	u64 ForjaHash(u32 pal)
	{
		if (m_forja_hashed != pal)
		{
			m_forja_hash = GSXXH3_64bits(m_buff32, pal * sizeof(u32));
			m_forja_hashed = pal;
		}
		return m_forja_hash;
	}
	operator const u64*() const { return m_buff64; }
};
