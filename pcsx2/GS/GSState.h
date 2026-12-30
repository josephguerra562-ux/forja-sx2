// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#pragma once

#include "GS/GS.h"
#include "GS/GSPerfMon.h"
#include "GS/GSLocalMemory.h"
#include "GS/ForjaGsFunde.h" // 579 in the app
#include "GS/GSDrawingContext.h"
#include "GS/GSDrawingEnvironment.h"
#include "GS/Renderers/Common/GSVertex.h"
#include "GS/Renderers/Common/GSVertexTrace.h"
#include "GS/Renderers/Common/GSDevice.h"
#include "GS/GSVector.h"
#include "ForjaVerticesHechos.h" // 585 in the app
#include "GSAlignedClass.h"

class GSDumpBase;
struct ForjaFundeGathered;

class GSState : public GSAlignedClass<32>
{
public:
	GSState();
	virtual ~GSState();

	static constexpr int GetSaveStateSize(int version);

#if defined(PCSX2_PS4)
	// 335 in the app, "GS en dos hilos" (pcsx2/GS/ForjaGsDosHilos.h, .cpp). The front reads the GIF packets and leaves packets of its own
	// instead of drawing; while comparing, the renderer notes the packets it would leave too. ForjaNone: as always.
	enum : u8
	{
		ForjaNone = 0,
		ForjaFront = 1,
		ForjaNotes = 2
	};
	// m_forja_clut_note and a palette packet's flags.
	enum : u32
	{
		ForjaClutKeepBefore = 1, // "A/B en un dibujo" keeps slot A's palette before the load
		ForjaClutNewAddress = 2, // the renderer's m_channel_shuffle_finish
		ForjaClutKeepAfter = 4, // and the slot loaded, after it (bit 3: which)
		ForjaClutSlotShift = 3
	};
	u8 m_forja_role = ForjaNone;
	const GSVertexTrace::ForjaResult* m_forja_ab_trace[2] = {}; // 573: and of each slot of a run drawn whole by passes (ForjaAbFlush)
	const GSVertexTrace::ForjaResult* m_forja_trace = nullptr; // 378 in the app, "Traza delante": the front's vertex trace of this draw
	bool m_forja_quiet = false; // the front while comparing: the renderer already counted for the meters
	u32 m_forja_clut_note = 0;

	void ForjaNoteDraw();
	void ForjaNoteClut(int i);
	// 579 in the app, "Paletas repetidas": the last load that was left out of the queue; it goes if anything but another one like it comes.
	struct ForjaOwedClut
	{
		u64 tex0, texclut;
		GSClut::ForjaMeta before;
		u32 flags;
		bool on = false;
	};
	ForjaOwedClut m_forja_owed_clut = {};
	void ForjaOweClut(int i);
	void ForjaSendOwedClut();
	void ForjaNoteTrxInit();
	void ForjaNoteMove();
	bool ForjaNoteData(const u8* mem, int len); // true: the front, nothing else to do
	bool ForjaNoteFlushWrite(); // the same
	u32 ForjaUploads(const u8* mem, u32 size, GIFPath& path); // 593 in the app, "Subida entera"
	void ForjaReadApart(u8* mem, int len, GIFRegBITBLTBUF BITBLTBUF, GIFRegTRXPOS TRXPOS, GIFRegTRXREG TRXREG); // 458: GSState.cpp
	void ForjaNoteTransferPacket(u32 op, const u8* mem, u32 len);
	void ForjaFrontDrew();
	// 579 in the app, "Vertices en su sitio" (ForjaGsDosHilos.cpp): the front's vertices are written where the back reads them.
	bool m_forja_in_place = false;
	void ForjaVerticesInPlace(bool on); // (nothing in the queue)
	bool ForjaVerticesGrow(); // GrowVertexBuffer; false: they are this state's own again
	void ForjaVerticesNext(u32 count, u64 from, u64& at, u64& end); // the draw's go out; the next one's go after them
	void ForjaVerticesTake(u64 at, u32 count, u32 room);

	void ForjaRunDraw(const void* packet);
	bool ForjaTraceTake(); // 378 in the app
	void ForjaRunClut(const void* packet);
	bool ForjaSkipClut(const void* packet, const void* next); // 573

	// 574 in the app, "Vértices por lotes" (ForjaLotes.inl): what each turn of a PACKED packet of vertices brings.
	struct ForjaFormat
	{
		u64 regs;
		u8 of; // the registers of the list
		u8 nreg, times; // and the turn that repeats in it
		s8 st, rgba, uv, fog, xyz; // where each one is
		bool has_st, has_rgba, has_uv, has_fog, f2, good, fast;
		u8 sprites; // 585: a list with a whole sprite in it (ForjaSprites): 1, 2 or 3; 0, another
	};
	typedef void (GSState::*ForjaVerticesFn)(const GIFPackedReg* RESTRICT r, u32 n, const ForjaFormat& f);
	static bool ForjaFormatOf(u64 regs, u32 nreg, ForjaFormat& f);
	bool ForjaNothingToCut() const;
	bool ForjaNoAutoFlush(u32 prim); // 575 in the app
	void ForjaDrawBegins();
	template <u32 prim, bool native, bool f2, bool has_uv, bool has_fog, bool nan, u32 step>
	const GIFPackedReg* ForjaTriangles(const GIFPackedReg* RESTRICT r, const GIFPackedReg* r_end);
	template <bool native, bool f2, bool has_uv, bool has_fog, bool nan, u32 step>
	const GIFPackedReg* ForjaStrip(const GIFPackedReg* RESTRICT r, const GIFPackedReg* r_end);
	// 579 in the app: ForjaStrip8's limits, for the scissor and XYOFFSET they were worked out with.
	struct alignas(16) ForjaStripLimits
	{
		__m128i cull, xyof;
		__m128i add_x, add_y; // to round up to a pixel
		__m128i low_x, low_y, high_x, high_y; // a triangle isn't drawn if it begins past low, or doesn't end past high
		s32 off_x, off_y;
		int kind = 0; // 1 and 2 (native or not) can be used, -1 and -2 can't
		u32 published = 0; // 585: their number for the VU thread (ForjaHechos::Limits)
		ForjaHechos::Limits all; // and what it gets
	};
	ForjaStripLimits m_forja_strip_limits = {};
	template <bool native>
	bool ForjaStripLimitsFor();
	template <bool native, bool f2, bool has_uv, bool has_fog, bool nan, u32 step>
	const GIFPackedReg* ForjaStrip8(const GIFPackedReg* RESTRICT r, const GIFPackedReg* r_end);
	template <u32 prim, bool native, bool f2, bool has_uv, bool has_fog, bool nan, u32 step>
	static constexpr auto ForjaLoop()
	{
		if constexpr (prim == GS_TRIANGLESTRIP)
			return &GSState::ForjaStrip8<native, f2, has_uv, has_fog, nan, step>;
		else
			return &GSState::ForjaTriangles<prim, native, f2, has_uv, has_fog, nan, step>;
	}
	template <u32 prim, bool nan>
	bool ForjaBatch(const GIFPackedReg* RESTRICT r, u32 n, const ForjaFormat& f, bool checks);
	template <u32 prim, bool auto_flush, bool f2>
	void ForjaVertices(const GIFPackedReg* RESTRICT r, u32 n, const ForjaFormat& f);
	// 585 in the app, "Sprites de una vez": the same with sprites.
	template <bool native, u32 kind>
	const GIFPackedReg* ForjaSpriteLoop(const GIFPackedReg* RESTRICT r, const GIFPackedReg* r_end);
	bool ForjaSprites(const GIFPackedReg* RESTRICT r, u32 n, u32 kind);
	// 585 in the app, "Vertices ya hechos" (ForjaVerticesHechos.h, ForjaLotes.inl): a piece whose vertices the VU1 left made.
	bool m_forja_auto_flush = false; // the handlers' (SetPrimHandlers)
	u32 ForjaMade(const u8* mem, u32 size);
	bool ForjaMadeStrip(const u8* piece);
	template <bool pair>
	bool ForjaKnownStrip(const u8* piece); // "Tiras sabidas"; false: nothing done
	ForjaHechos::Known m_forja_known; // what this thread worked out of a piece, for the second one of its pair too
	const void* m_forja_known_of = nullptr; // that piece's mark; null: nothing
	template <u32 step>
	const GIFPackedReg* ForjaLookAtStrip(const GIFPackedReg* r, const GIFPackedReg* r_end);
	u32 m_forja_kick = ~0u; // the primitive that UpdateVertexKick left its functions for
	// What ForjaStrip8 found of the last piece's triangles, for the second one of its pair.
	struct ForjaMadeSeen
	{
		const void* piece = nullptr; // its mark; null: nothing
		__m128i xyof, cull, box[4]; // with these; the box, of the ones that are drawn
		u64 drawn;
		s32 kind;
		// "Traza en la copia": where its triangles went in the draw's indices (how many; 0: nowhere, or that draw has gone), its first vertex there,
		// the FOG that all of its vertices got besides their own, and the least and the most of their positions (ForjaRunning's), if they were taken.
		u32 run_at, run_indices, run_first, fog;
		bool own_fog, boxed;
		__m128i run_box[4];
		const void* known; // its mark, if it went by ForjaKnownStrip (which leaves only run_at, run_indices and run_first)
	};
	ForjaMadeSeen m_forja_made_seen = {};
	const ForjaHechos::Head* m_forja_made_head = nullptr; // ForjaStrip8's piece
	// CheckWriteOverlap: the blocks that a rectangle takes, for the last ones asked (0 and 1 the transfer's, the rest the waiting draw's).
	struct ForjaSpan
	{
		u64 key;
		u32 start, end;
		GSVector4i rect;
	};
	ForjaSpan m_forja_spans[16] = {};
	// 594 in the app, "Subida lejos": what the waiting draw reads and writes in the GS's memory, in whole pages (blocks, [from, to)): its texture with its
	// mipmaps, its picture and its depth. Good while the registers and the rectangle that say so are the same to the bit.
	struct alignas(16) ForjaTaken
	{
		u8 regs[96] = {};
		GSVector4i rect = GSVector4i::zero();
		u32 tme = 0;
		bool plain = false; // false: they can't be told so simply (CheckWriteOverlap looks for itself)
		u32 from[3], to[3];
		u32 fbp, zbp;
	};
	ForjaTaken m_forja_taken;
	bool ForjaUploadFar();
	void ForjaUploadCut();
	void ForjaTakenOf(const GSDrawingContext& ctx, bool tme);
	ForjaFormat m_forja_format = {}; // the last one, nearly always the same
	ForjaVerticesFn m_fpForjaVertices[8][2] = {};
	ForjaVerticesFn m_fpForjaVerticesNow[2] = {}; // the current primitive's, by UpdateVertexKick; none, as the handlers, from ResetHandlers to the next PRIM
	void ForjaRunTransfer(const void* packet);
	GSPixelOffset4* ForjaFzb4(const GSDrawingContext& ctx);

	void ForjaOneBuffer(); // 457 in the app
	static void ForjaHandOver(GSState& to, const GSState& from);
	static bool ForjaSameTransfer(const GSState& renderer, const GSState& front);
	static bool ForjaSameState(const GSState& renderer, const GSState& front);
	bool ForjaCanSplit();
	void ForjaSyncHandlers();

protected:
	struct ForjaNoMemory
	{
	};
	explicit GSState(ForjaNoMemory); // the front: no GS memory

private:
	u32 m_forja_handlers = ~0u; // the settings the register handlers were chosen with
#endif

private:
	// RESTRICT prevents multiple loads of the same part of the register when accessing its bitfields (the compiler is happy to know that memory writes in-between will not go there)

	typedef void (GSState::*GIFPackedRegHandler)(const GIFPackedReg* RESTRICT r);

	GIFPackedRegHandler m_fpGIFPackedRegHandlers[16] = {};
	GIFPackedRegHandler m_fpGIFPackedRegHandlerXYZ[8][4] = {};

	void CheckFlushes();

	void GIFPackedRegHandlerNull(const GIFPackedReg* RESTRICT r);
	void GIFPackedRegHandlerRGBA(const GIFPackedReg* RESTRICT r);
	void GIFPackedRegHandlerSTQ(const GIFPackedReg* RESTRICT r);
	void GIFPackedRegHandlerUV(const GIFPackedReg* RESTRICT r);
	void GIFPackedRegHandlerUV_Hack(const GIFPackedReg* RESTRICT r);
	template<u32 prim, u32 adc, bool auto_flush> void GIFPackedRegHandlerXYZF2(const GIFPackedReg* RESTRICT r);
	template<u32 prim, u32 adc, bool auto_flush> void GIFPackedRegHandlerXYZ2(const GIFPackedReg* RESTRICT r);
	void GIFPackedRegHandlerFOG(const GIFPackedReg* RESTRICT r);
	void GIFPackedRegHandlerA_D(const GIFPackedReg* RESTRICT r);
	void GIFPackedRegHandlerNOP(const GIFPackedReg* RESTRICT r);

	typedef void (GSState::*GIFRegHandler)(const GIFReg* RESTRICT r);

	GIFRegHandler m_fpGIFRegHandlers[256] = {};
	GIFRegHandler m_fpGIFRegHandlerXYZ[8][4] = {};

	typedef void (GSState::*GIFPackedRegHandlerC)(const GIFPackedReg* RESTRICT r, u32 size);

	GIFPackedRegHandlerC m_fpGIFPackedRegHandlersC[2] = {};
	GIFPackedRegHandlerC m_fpGIFPackedRegHandlerSTQRGBAXYZF2[8] = {};
	GIFPackedRegHandlerC m_fpGIFPackedRegHandlerSTQRGBAXYZ2[8] = {};

	template<u32 prim, bool auto_flush> void GIFPackedRegHandlerSTQRGBAXYZF2(const GIFPackedReg* RESTRICT r, u32 size);
	template<u32 prim, bool auto_flush> void GIFPackedRegHandlerSTQRGBAXYZ2(const GIFPackedReg* RESTRICT r, u32 size);
	void GIFPackedRegHandlerNOP(const GIFPackedReg* RESTRICT r, u32 size);

	template<int i> void ApplyTEX0(GIFRegTEX0& TEX0);
	void ApplyPRIM(u32 prim);

	void GIFRegHandlerNull(const GIFReg* RESTRICT r);
	void GIFRegHandlerPRIM(const GIFReg* RESTRICT r);
	void GIFRegHandlerRGBAQ(const GIFReg* RESTRICT r);
	void GIFRegHandlerST(const GIFReg* RESTRICT r);
	void GIFRegHandlerUV(const GIFReg* RESTRICT r);
	void GIFRegHandlerUV_Hack(const GIFReg* RESTRICT r);
	template<u32 prim, u32 adc, bool auto_flush> void GIFRegHandlerXYZF2(const GIFReg* RESTRICT r);
	template<u32 prim, u32 adc, bool auto_flush> void GIFRegHandlerXYZ2(const GIFReg* RESTRICT r);
	template<int i> void GIFRegHandlerTEX0(const GIFReg* RESTRICT r);
	template<int i> void GIFRegHandlerCLAMP(const GIFReg* RESTRICT r);
	void GIFRegHandlerFOG(const GIFReg* RESTRICT r);
	void GIFRegHandlerNOP(const GIFReg* RESTRICT r);
	template<int i> void GIFRegHandlerTEX1(const GIFReg* RESTRICT r);
	template<int i> void GIFRegHandlerTEX2(const GIFReg* RESTRICT r);
	template<int i> void GIFRegHandlerXYOFFSET(const GIFReg* RESTRICT r);
	void GIFRegHandlerPRMODECONT(const GIFReg* RESTRICT r);
	void GIFRegHandlerPRMODE(const GIFReg* RESTRICT r);
	void GIFRegHandlerTEXCLUT(const GIFReg* RESTRICT r);
	void GIFRegHandlerSCANMSK(const GIFReg* RESTRICT r);
	template<int i> void GIFRegHandlerMIPTBP1(const GIFReg* RESTRICT r);
	template<int i> void GIFRegHandlerMIPTBP2(const GIFReg* RESTRICT r);
	void GIFRegHandlerTEXA(const GIFReg* RESTRICT r);
	void GIFRegHandlerFOGCOL(const GIFReg* RESTRICT r);
	void GIFRegHandlerTEXFLUSH(const GIFReg* RESTRICT r);
	template<int i> void GIFRegHandlerSCISSOR(const GIFReg* RESTRICT r);
	template<int i> void GIFRegHandlerALPHA(const GIFReg* RESTRICT r);
	void GIFRegHandlerDIMX(const GIFReg* RESTRICT r);
	void GIFRegHandlerDTHE(const GIFReg* RESTRICT r);
	void GIFRegHandlerCOLCLAMP(const GIFReg* RESTRICT r);
	template<int i> void GIFRegHandlerTEST(const GIFReg* RESTRICT r);
	void GIFRegHandlerPABE(const GIFReg* RESTRICT r);
	template<int i> void GIFRegHandlerFBA(const GIFReg* RESTRICT r);
	template<int i> void GIFRegHandlerFRAME(const GIFReg* RESTRICT r);
	template<int i> void GIFRegHandlerZBUF(const GIFReg* RESTRICT r);
	void GIFRegHandlerBITBLTBUF(const GIFReg* RESTRICT r);
	void GIFRegHandlerTRXPOS(const GIFReg* RESTRICT r);
	void GIFRegHandlerTRXREG(const GIFReg* RESTRICT r);
	void GIFRegHandlerTRXDIR(const GIFReg* RESTRICT r);
	void GIFRegHandlerHWREG(const GIFReg* RESTRICT r);

	template<bool auto_flush> void SetPrimHandlers();

	struct GSTransferBuffer
	{
		int x = 0, y = 0;
		int w = 0, h = 0;
		int start = 0, end = 0, total = 0;
		u8* buff = nullptr;
		GSVector4i rect = GSVector4i::zero();
		GIFRegBITBLTBUF m_blit = {};
		GIFRegTRXPOS m_pos = {};
		GIFRegTRXREG m_reg = {};
		bool write = false;

		GSTransferBuffer();
		~GSTransferBuffer();

		void Init(GIFRegTRXPOS& TRXPOS, GIFRegTRXREG& TRXREG, const GIFRegBITBLTBUF& blit, bool is_write);
		bool Update(int tw, int th, int bpp, int& len);

	} m_tr;

protected:
	static constexpr int INVALID_ALPHA_MINMAX = 500;
	static constexpr int MAX_DRAW_BUFFERS = 3;

	GSVertex m_v = {};
	float m_q = 1.0f;
	GSVector4i m_xyof = {};
	int  m_used_buffers_idx = 0;
	int m_current_buffer_idx = 0;
	bool m_recent_buffer_switch = false;
	u32 m_max_vertex_count;

	struct GSVertexBuff
	{
		GSVertex* buff;
		GSVertex* buff_copy; // same size buffer to copy/modify the original buffer
		u32 head, tail, next; // head: first vertex, tail: last vertex + 1, next: last indexed + 1
		u32 xy_tail;
		GSVector4i xy[4];
		GSVector4i xyhead;
	};

	GSVertexBuff m_vertex_buffers[MAX_DRAW_BUFFERS];
	GSVertexBuff* m_vertex;

	struct GSIndexBuff
	{
		u16* buff;
		u32 tail;
	};

	GSIndexBuff m_index_buffers[MAX_DRAW_BUFFERS];

	GSIndexBuff* m_index;

	GSVertexBuff m_draw_vertex = {};

	struct
	{
		u16* buff;
		u32 tail;
	} m_draw_index = {};

	struct GSDrawBufferEnv
	{
		GSDrawingEnvironment m_env;
		int m_backed_up_ctx = 0;
		u32 m_dirty_regs = 0;
		GSVector4i draw_rect = GSVector4i::zero();
		bool related_draw = false;
	};

	GSDrawBufferEnv m_env_buffers[MAX_DRAW_BUFFERS] = {};

	void UpdateContext();
	void UpdateScissor();

	void UpdateVertexKick();

	void GrowVertexBuffer();
	bool IsAutoFlushDraw(u32 prim, int& tex_layer, bool by_registers = false);
	template<u32 prim> void HandleAutoFlush();
	bool EarlyDetectShuffle(u32 prim);
	void CheckCLUTValidity(u32 prim);
	bool CheckOverlapVerts(u32 n);

	template <u32 prim, bool auto_flush> void VertexKick(u32 skip);

	// following functions need m_vt to be initialized

	GSVertexTrace m_vt;
	GSVertexTrace::VertexAlpha& GetAlphaMinMax()
	{
		if (!m_vt.m_alpha.valid)
			CalcAlphaMinMax(0, INVALID_ALPHA_MINMAX);
		return m_vt.m_alpha;
	}
	struct TextureMinMaxResult
	{
		enum UsesBoundary
		{
			USES_BOUNDARY_LEFT   = 1 << 0,
			USES_BOUNDARY_TOP    = 1 << 1,
			USES_BOUNDARY_RIGHT  = 1 << 2,
			USES_BOUNDARY_BOTTOM = 1 << 3,
			USES_BOUNDARY_U = USES_BOUNDARY_LEFT | USES_BOUNDARY_RIGHT,
			USES_BOUNDARY_V = USES_BOUNDARY_TOP | USES_BOUNDARY_BOTTOM,
		};
		GSVector4i coverage; ///< Part of the texture used
		u8 uses_boundary;    ///< Whether or not the usage touches the left, top, right, or bottom edge (and therefore needs wrap modes preserved)
	};
	TextureMinMaxResult GetTextureMinMax(GIFRegTEX0 TEX0, GIFRegCLAMP CLAMP, bool linear, bool clamp_to_tsize);
	bool TryAlphaTest(u32& fm, u32& zm);
	bool IsFlatShaded();
	bool IsOpaque();
	bool IsMipMapDraw();
	bool IsMipMapActive();
	bool IsCoverageAlpha();
	bool IsCoverageAlphaFixedOne();
	virtual bool IsCoverageAlphaSupported();
	void CalcAlphaMinMax(const int tex_min, const int tex_max);
	void CorrectATEAlphaMinMax(const u32 atst, const int aref);

	// Utility functions for getting position/texture coordinates.
	GSVector4 GetXYWindow(const GSVertex& v);
	template<bool fst>
	GSVector4 GetTexCoordsImpl(const GSVertex& v, float q);
	template<bool fst>
	GSVector4 GetTexCoordsImpl(const GSVertex& v);
	GSVector4 GetTexCoords(const GSVertex& v, float q);
	GSVector4 GetTexCoords(const GSVertex& v);

	// Utility functions to detect and get corners of quads.
	template<u32 primclass, bool tme = false, bool fst = false>
	static bool GetQuadCornersImpl(const GSVertex* v, const u16* i, GSVertex& vout0, GSVertex& vout1);
	bool GetQuadCorners(const GSVertex* v, const u16* i, GSVertex& vout0, GSVertex& vout1);

	// Utility functions to get window/texture coordinates of a quad.
	template<u32 primclass>
	void GetQuadBBoxWindowImpl(const GSVertex& v0, const GSVertex& v1, GSVector4& xyout);
	template<u32 primclass, bool tme = false, bool fst = false>
	void GetQuadBBoxWindowImpl(const GSVertex& v0, const GSVertex& v1, GSVector4& xyout, GSVector4& texout, bool keep_tex_order = true);
	void GetQuadBBoxWindow(const GSVertex& v0, const GSVertex& v1, GSVector4& xyout);
	void GetQuadBBoxWindow(const GSVertex& v0, const GSVertex& v1, GSVector4& xyout, GSVector4& texout, bool keep_tex_order = true);

	// Adjusts a quad so that it contains exactly the centers of the pixels that the GS would rasterize.
	static void GetQuadRasterizedPoints(GSVector4& xy, bool keep_order = true);
	static void GetQuadRasterizedPoints(GSVector4& xy, GSVector4& tex, bool keep_order = true);

public:
	enum EEGS_TransferType
	{
		EE_to_GS,
		GS_to_GS,
		GS_to_EE,
		Clear
	};

	struct GSUploadQueue
	{
		GIFRegBITBLTBUF blit;
		u64 draw;
		GSVector4i rect;
		EEGS_TransferType transfer_type;
	};

	enum NoGapsType
	{
		Uninitialized = 0,
		GapsFound,
		SpriteNoGaps,
		FullCover,
	};

	GIFPath m_path[4] = {};
	const GIFRegPRIM* PRIM = nullptr;
	GSPrivRegSet* m_regs = nullptr;
	GSLocalMemory m_mem;
	GSDrawingEnvironment m_env = {};
	GSDrawingEnvironment m_prev_env = {};
	GSDrawingEnvironment m_temp_env = {};
	const GSDrawingEnvironment* m_draw_env = &m_env;
	GSDrawingContext* m_context = nullptr;
	GSVector4i temp_draw_rect;
	std::unique_ptr<GSDumpBase> m_dump;
	bool m_scissor_invalid = false;
	bool m_quad_check_valid = false;
	bool m_quad_check_valid_shuffle = false;
	bool m_are_quads = false;
	bool m_are_quads_shuffle = false;
	bool m_nativeres = false;
	bool m_mipmap = false;
	bool m_texflush_flag = false;
	bool m_isPackedUV_HackFlag = false;
	bool m_channel_shuffle = false;
	bool m_using_temp_z = false;
	bool m_temp_z_full_copy = false;
	bool m_in_target_draw = false;
	bool m_channel_shuffle_finish = false;

	u32 m_target_offset = 0;
	u8 m_scanmask_used = 0;
	u32 m_dirty_gs_regs = 0;
	int m_backed_up_ctx = 0;
	std::vector<GSUploadQueue> m_draw_transfers;
	NoGapsType m_primitive_covers_without_gaps;
	GSVector4i m_r = {};
	GSVector4i m_r_no_scissor = {};

	static u64 s_n;
	static u64 s_last_transfer_draw_n;
	static u64 s_transfer_n;

	GSPerfMon m_perfmon_frame; // Track stat across a frame.
	GSPerfMon m_perfmon_draw;  // Track stat across a draw.

	static constexpr u32 STATE_VERSION = 9;

	#define PRIM_REG_MASK 0x7FF
	#define MIPTBP_REG_MASK ((1ULL << 60) - 1ULL)
	#define CLAMP_REG_MASK ((1ULL << 44) - 1ULL)
	#define TEX1_REG_MASK 0xFFF001803FDULL
	#define XYOFFSET_REG_MASK 0x0000FFFF0000FFFFULL
	#define TEXA_REG_MASK 0xFF000080FFULL
	#define FOGCOL_REG_MASK 0xFFFFFF
	#define SCISSOR_REG_MASK 0x7FF07FF07FF07FFULL
	#define ALPHA_REG_MASK 0xFF000000FFULL
	#define DIMX_REG_MASK 0x7777777777777777ULL
	#define FRAME_REG_MASK 0xFFFFFFFF3F3F01FFULL
	#define ZBUF_REG_MASK 0x10F0001FFULL
	#define TEST_REG_MASK 0x7FFFF

	enum REG_DIRTY
	{
		DIRTY_REG_ALPHA,
		DIRTY_REG_CLAMP,
		DIRTY_REG_COLCLAMP,
		DIRTY_REG_DIMX,
		DIRTY_REG_DTHE,
		DIRTY_REG_FBA,
		DIRTY_REG_FOGCOL,
		DIRTY_REG_FRAME,
		DIRTY_REG_MIPTBP1,
		DIRTY_REG_MIPTBP2,
		DIRTY_REG_PABE,
		DIRTY_REG_PRIM,
		DIRTY_REG_SCANMSK,
		DIRTY_REG_SCISSOR,
		DIRTY_REG_TEST,
		DIRTY_REG_TEX0,
		DIRTY_REG_TEX1,
		DIRTY_REG_TEXA,
		DIRTY_REG_XYOFFSET,
		DIRTY_REG_ZBUF
	};

	enum GSFlushReason
	{
		UNKNOWN = 1 << 0,
		RESET = 1 << 1,
		CONTEXTCHANGE = 1 << 2,
		CLUTCHANGE = 1 << 3,
		GSTRANSFER = 1 << 4,
		UPLOADDIRTYTEX = 1 << 5,
		UPLOADDIRTYFRAME = 1 << 6,
		UPLOADDIRTYZBUF = 1 << 7,
		LOCALTOLOCALMOVE = 1 << 8,
		DOWNLOADFIFO = 1 << 9,
		SAVESTATE = 1 << 10,
		LOADSTATE = 1 << 11,
		AUTOFLUSH = 1 << 12,
		VSYNC  = 1 << 13,
		GSREOPEN = 1 << 14,
		VERTEXCOUNT = 1 << 15,
	};

	GSFlushReason m_state_flush_reason = UNKNOWN;

	enum PRIM_OVERLAP
	{
		PRIM_OVERLAP_UNKNOW,
		PRIM_OVERLAP_YES,
		PRIM_OVERLAP_NO
	};

	PRIM_OVERLAP m_prim_overlap = PRIM_OVERLAP_UNKNOW;
	std::vector<size_t> m_drawlist;
	std::vector<GSVector4i> m_drawlist_bbox;

	struct GSPCRTCRegs
	{
		struct PCRTCDisplay
		{
			bool enabled;
			int FBP;
			int FBW;
			int PSM;
			int DBY;
			int DBX;
			GSRegDISPFB prevFramebufferReg;
			GSVector2i prevDisplayOffset;
			GSVector2i displayOffset;
			GSVector4i displayRect;
			GSVector2i magnification;
			GSVector2i prevFramebufferOffsets;
			GSVector2i framebufferOffsets;
			GSVector4i framebufferRect;

			__fi int Block() const { return FBP << 5; }
		};

		int videomode = 0;
		int interlaced = 0;
		int FFMD = 0;
		bool PCRTCSameSrc = false;
		bool toggling_field = false;
		PCRTCDisplay PCRTCDisplays[2] = {};

		bool IsAnalogue();

		// Calculates which display is closest to matching zero offsets in either direction.
		GSVector2i NearestToZeroOffset();

		void SetVideoMode(GSVideoMode videoModeIn);

		// Enable each of the displays.
		void EnableDisplays(GSRegPMODE pmode, GSRegSMODE2 smode2, bool smodetoggle);

		void CheckSameSource();
		
		bool FrameWrap();

		// If the start point of both frames match, we can do a single read
		bool FrameRectMatch();

		GSVector2i GetResolution();

		GSVector4i GetFramebufferRect(int display);

		int GetFramebufferBitDepth();

		GSVector2i GetFramebufferSize(int display);

		// Sets up the rectangles for both the framebuffer read and the displays for the merge circuit.
		void SetRects(int display, GSRegDISPLAY displayReg, GSRegDISPFB framebufferReg);

		// Calculate framebuffer read offsets, should be considered if only one circuit is enabled, or difference is more than 1 line.
		// Only considered if "Anti-blur" is enabled.
		void CalculateFramebufferOffset(bool scanmask, GSRegDISPFB framebuffer0Reg, GSRegDISPFB framebuffer1Reg);

		// Used in software mode to align the buffer when reading. Offset is accounted for (block aligned) by GetOutput.
		void RemoveFramebufferOffset(int display);

		// If the two displays are offset from each other, move them to the correct offsets.
		// If using screen offsets, calculate the positions here.
		void CalculateDisplayOffset(bool scanmask);
	} PCRTCDisplays;

public:
	/// Returns the appropriate directory for draw dumping.
	static std::string GetDrawDumpPath(const char* format, ...);

	/// Expands dither matrix, suitable for software renderer.
	static void ExpandDIMX(GSVector4i* dimx, const GIFRegDIMX DIMX);

	/// Returns a string representing the flush reason.
	static const char* GetFlushReasonString(GSFlushReason reason);

	void ResetHandlers();
	void ResetPCRTC();

	GSVideoMode GetVideoMode();

	bool isinterlaced();
	bool isReallyInterlaced();

	float GetTvRefreshRate();

	virtual void Reset(bool hardware_reset);
	virtual void UpdateSettings(const Pcsx2Config::GSOptions& old_config);

	void ResetDrawBuffers();
	void ResetDrawBufferIdx();
	void FlushBuffers(bool flush_base_only = false, bool use_flush_reason = false, GSFlushReason flush_reason = GSFlushReason::CONTEXTCHANGE);
	void PushBuffer();
	void SetDrawBufferEnv();
	void SetDrawBuffDirty();
	bool CanBufferNewDraw();
	void Flush(GSFlushReason reason);
	void FlushDraw(GSFlushReason reason);
	u32 CalcMask(int exp, int max_exp);
	void FlushPrim();
	// 335 in the app, "GS en dos hilos": FlushPrim's three steps.
	struct ForjaPrimClose
	{
		GSVertex buff[2]; // the vertices the next draw goes on with
		u32 head, next, unused;
	};
	void FlushPrimClose(ForjaPrimClose& close);
	void FlushPrimDraw();
	void FlushPrimRestart(const ForjaPrimClose& close);
	bool TestDrawChanged();
	void FlushWrite();
	void FlushWriteData();
	void WriteData(const u8* mem, int len, u64 hash = 0); // 579: hash, the bytes' (ForjaSubidas::Hash) when the front took it
	virtual void Draw() = 0;
	// Forja 1.06: true to leave the draw out before its vertex trace (GSRendererHW: Saltar cuadros and the huellas' rules).
	virtual bool ForjaLeaveOutEarly() { return false; }
#if defined(PCSX2_PS4)
	// 183 in the app, "A/B en un dibujo" (informes/AB_EN_UN_DIBUJO_PLAN_2026-11-22.md): one draw goes on through the palette loads and
	// context switches of two textures that take turns, one per context ("slots" A and B). FlushPrim then prepares it twice (each slot
	// with its own context, palette and copy of its vertices) and, when both configurations match but for the texture, sends one draw
	// with both textures; otherwise it draws the pieces one by one, as before.
	struct ForjaAbSeg
	{
		u32 start : 24; // the segment's first index
		u32 slot : 4;
		// 588 in the app, "Misma malla sabida" (ForjaRunAdd): how many of its first indices are the very mesh of the segment before, counted from that
		// one's first, and whether their fog is the same too.
		u32 same_fog : 1;
		u32 steep : 3; // 595: two of its vertices have different Z (what `traced` counts; 0: not known)
		u16 same;
		// And how many of its first indices use these vertices, all of them, one after another; with the least and the most of their Q.
		u16 traced;
		u16 first, vertices;
		float q_min, q_max;
	};
	struct ForjaAbState
	{
		bool used = false; // the pending draw joined: its palette may no longer be the loaded one
		bool expect = false; // the other slot's palette was just loaded: its context should come next
		bool has_b = false;
		u32 slot = 0;
		u32 expect_slot = 0;
		u32 expect_ctx = 0;
		u64 expect_tex = 0;
		u32 ctx[2] = {};
		u64 tex[2] = {}; // TEX0 without its CLD bits
		GIFRegPRIM prim[2] = {};
		GSDrawingContext env[2];
		bool clut_ok[2] = {};
		bool clut_sent[2] = {}; // 579: loaded in this run, with nothing written in the GS's memory since (ForjaOweClut)
		u32 fogcol[2] = {}; // 579: FOGCOL, that each slot may have its own
		// 579, "Vuelta de pareja": each slot's load as it was the last time (its TEX0 as the game wrote it, and the load for the queue).
		struct Again
		{
			u64 raw = 0;
			u64 tex0, texclut;
			GSClut::ForjaMeta before;
			u32 flags;
			bool on = false;
		} again[2];
		bool a_fresh = false; // 579: slot A's palette was its last load whole (ForjaHolds): loading it again gives the same
		bool need_rule = false; // 579: joined only if ForjaFunde::Rules says so (the same context, or a pair at rest)
		bool by_rule = false; // 579: a pair at rest: nobody tries to make its run one configuration
		bool other_mesh = false; // 1.15: two pieces joined for their registers that aren't the same triangles: drawn as they came
		std::vector<ForjaAbSeg> segs;
		// 588: the n indices behind segment k's start are the n before it (ForjaParesSameMesh would say yes). false: nobody knows.
		bool Known(u32 k, u32 n) const { return segs[k].same == n && segs[k].start - segs[k - 1].start == n; }
		ForjaAbSeg first = {}; // 588: the first segment's while the draw isn't a run yet
		void Add(u32 start, u32 slot)
		{
			segs.push_back({});
			segs.back().start = start;
			segs.back().slot = slot;
		}
	};
	struct ForjaAbScratch
	{
		GSVertex* v = nullptr;
		GSVertex* vc = nullptr;
		u16* i = nullptr;
		u16* map = nullptr;
		u32* orig = nullptr;
		u32 vcap = 0, icap = 0, mapcap = 0;
		void Reserve(u32 nv, u32 ni, u32 nmap);
	};
	ForjaAbState m_forja_ab;
	ForjaAbScratch m_forja_ab_scratch;
	u32 m_forja_ab_scratch_nv = 0;
	GSClut::ForjaSaved* m_forja_ab_clut = nullptr; // [3]: slot A, slot B, and the loaded one while flushing
	u32 m_forja_ab_tag = 0; // ORed into each vertex's FOG (bit 8: slot B; the shaders read the fog from bits 0-7)
	// 188 in the app: what ForjaAbFlush and the renderer share. Both slots' PRIM with IIP (then flat shading only means equal colours,
	// and Gouraud gives the same); why ForjaAbSubmit refused (0 sent); each slot's texture alpha as CalcAlphaMinMax found it, and the
	// union both passes use on the second try.
	bool m_forja_ab_both_iip = false;
	bool m_forja_ab_no_overlap = false; // 547: a joined second pass, one fragment a pixel (ForjaAbFlush, PrimitiveOverlap)
	int m_forja_ab_submit_why = 0;
	u64 ForjaAbRegsKey() const; // 573
	bool ForjaAbGoesByPasses() const; // 573
	bool ForjaAbAloneAsIs() const; // 573
	bool m_forja_ab_alpha_rec = false, m_forja_ab_alpha_ovr = false;
	u32 m_forja_ab_alpha_pass = 0;
	int m_forja_ab_talpha[2][2] = {};
	bool m_forja_ab_talpha_ok[2] = {};
	int m_forja_ab_ovr[2] = {};
	bool ForjaAbJoinCut(int i, const GIFRegTEX0& TEX0);
	void ForjaAbAfterClutWrite();
	bool ForjaAbSwitch();
	GSVertexTrace::ForjaRunning m_forja_running[2]; // 579 in the app, "Traza en la tira": of each slot
	void ForjaRunAdd(u32 first, u32 vertices, u32 indices);
	ForjaAbSeg* ForjaRunMate(u32 first, u32 indices, u32& before);
	void ForjaRunJoin(const GSVertexTrace::ForjaRunning& own, u32 first);
	void ForjaRunMerge(const GSVertexTrace::ForjaRunning& own, u32 first);
	// 588 in the app, "El grabador copia" (ForjaRunDraw): the draw's vertices and indices are the front's, and these are the buffers they aren't in.
	GSVertex* m_forja_own_vertices = nullptr;
	u16* m_forja_own_indices = nullptr;
	void ForjaTakeVertices();
	void ForjaOwnVertices()
	{
		if (m_forja_own_vertices)
			ForjaTakeVertices();
	}
	template <int i>
	bool ForjaAbAgain(GIFRegTEX0& TEX0);
	bool ForjaAbSwitchAgain();
	void ForjaAbReset();
	void ForjaAbLearnMesh();
	void ForjaAbSetSlot(u32 slot);
	bool m_forja_ab_point = false; // 579 in the app, "A/B ligero": this flush looks at the slots' palettes in their place
	GSClut::ForjaHeld m_forja_ab_held;
	void ForjaAbClutHold();
	void ForjaAbClutSlot(u32 slot);
	void ForjaAbClutBack();
	u32 ForjaAbCompact(const GSVertexBuff& vb, const GSIndexBuff& ib, u32 total, int slot, int seg, u32 from = 0, u32 to = ~0u);
	int ForjaAbFirstPass() const; // 545 in the app, "A/B por pasadas"
	template <typename F>
	void ForjaAbFlush(F&& draw_now);
	// 333 in the app (test version), "Pares juntos" (pcsx2/ForjaGsPares.h): the draw goes on through A1 B1 A2 B2 ... (A opaque with one
	// context, B the same mesh over it with the other) and FlushPrim sends every A and then every B. Never at the same time as
	// "A/B en un dibujo", whose scratch buffers and palettes it borrows.
	struct ForjaParesState
	{
		static constexpr u32 kMaxSegs = 512;
		bool used = false; // the pending draw is a run
		bool expect = false; // the other pass's palette was just loaded: its context should come next
		bool has_b = false;
		bool bad = false; // the last pair can't go with the others
		bool timed = false;
		int mode = 0; // as it was when the run began
		int why = 0; // ForjaPares::Cut*
		u32 slot = 0;
		u32 expect_slot = 0;
		u32 expect_ctx = 0;
		u64 expect_tex = 0;
		u32 ctx[2] = {};
		u64 tex[2] = {}; // TEX0 without its CLD bits
		GIFRegPRIM prim[2] = {};
		GSDrawingContext env[2];
		bool clut_ok[2] = {};
		u32 nseg = 0; // pieces: the even ones A, the odd ones B
		u32 good = 0; // pairs checked
		u32 full = 0; // of them, those with something on screen
		u64 ticks = 0;
		u32 start[kMaxSegs + 1] = {}; // each piece's first index
		u64 first[kMaxSegs / 2 + 1] = {}; // each pair's first vertex (X, Y and Z)
	};
	ForjaParesState m_forja_pares;
	bool m_forja_pares_written = true; // the GS's memory changed since the last palette load
	// 349 in the app (test version), "Franjas juntas" ([Forja] GSFranjas; GSState.cpp): the same sprite sent again for the next strip of the
	// scissor. 1: the pending sprite's cut waits for this one's second vertex; 2: that strip is in, and more vertices need their cut.
	u8 m_forja_franja = 0;
	bool ForjaFranjaWaits() const;
	bool ForjaFranjaReadsItself(const GSDrawingContext& c, const GSVector4i& drawn) const;
	bool ForjaFranjaKick(u32 skip);
	void ForjaParesReset();
	bool ForjaParesCut(int i, const GIFRegTEX0& TEX0);
	void ForjaParesAfterClutWrite();
	bool ForjaParesSwitch();
	bool ForjaParesCheckPair(u32 end);
	bool ForjaParesIsRepeated(u32 pair, u32 begin, u32 count) const;
	bool ForjaParesCompact(const GSVertexBuff& vb, const GSIndexBuff& ib, u32 first, u32 count, bool whole, u32* nv, u32* ni);
	template <typename F>
	void ForjaParesFlush(F&& draw_now);
	// The renderer: capture (keep the draw's configuration instead of sending it) and the joined draw.
	virtual bool ForjaAbCanCapture() { return false; }
	virtual void ForjaAbCaptureBegin(u32 pass) {}
	virtual bool ForjaAbCaptureEnd(u32 pass) { return false; }
	virtual bool ForjaAbSubmit(const ForjaAbSeg* segs, u32 nsegs, u32 total) { return false; }
	// 579 in the app, "Material y luz en un dibujo" ([Forja] GSFunde): the run's two passes in one draw (GS/ForjaGsFunde.h).
	bool m_forja_trace_sure = false; // ForjaTraceTake: not this time (ForjaFundeTraces already looked)
	bool ForjaFundeTraces(); // GS/ForjaGsDosHilos.cpp
	int ForjaFundeFirst(bool front = false) const;
	bool ForjaFundeKnownPairs(u32 total, u32 first, bool fog, ForjaFundeGathered& g) const; // 592
	void ForjaFundeGather(const GSVertex* v, const u16* ix, u32 total, u32 first, bool fog, ForjaFundeGathered& g) const;
	u32 ForjaFundeSplit(const ForjaFundeGathered& g, bool covers, bool known) const;
	template <typename Piece, typename Pass>
	bool ForjaFundeRun(const GSVertexBuff& vb, const GSIndexBuff& ib, u32 total, u64 pair_key, Piece&& piece, Pass&& pass);
	virtual bool ForjaFundeCan() { return false; }
	virtual void ForjaFundeBegin(u32 pass, bool light) {}
	virtual int ForjaFundeEnd(u32 pass) { return 2; }
	virtual bool ForjaFundeLook() { return false; } // the light preparation, straight to the kept draws; false: as any draw
	virtual bool ForjaDrawAgain() { return false; } // 592 in the app: a draw as one before, without Draw's beginning; false: nothing was done
	virtual int ForjaFundeMake(u32 first, u32& kind, bool& alone, bool lone) { return 1; }
	virtual void ForjaFundeDraw(const GSVertex* verts, const u16* indices, const ForjaFunde::Piece* pieces, u32 npieces, const ForjaFunde::Part* parts,
		u32 nparts, u32 nverts, u32 nindices) {}
#endif
	virtual void PurgeTextureCache(bool sources, bool targets, bool hash_cache);
	virtual void ReadbackTextureCache();
	virtual void InvalidateVideoMem(const GIFRegBITBLTBUF& BITBLTBUF, const GSVector4i& r) {}
	virtual void InvalidateLocalMem(const GIFRegBITBLTBUF& BITBLTBUF, const GSVector4i& r, bool clut = false) {}

	virtual void Move();
	bool m_forja_move_memory_only = false; // 569 in the app: Move() writes the GS's memory and nothing else hears of it

	GSVector4i GetTEX0Rect(const GSDrawingContext& prev_ctx);
	void CheckWriteOverlap(bool req_write, bool req_read);
	void Write(const u8* mem, int len);
	void Read(u8* mem, int len);
	void InitReadFIFO(u8* mem, int len);

	void SoftReset(u32 mask);
	void WriteCSR(u32 csr) { m_regs->CSR.U32[1] = csr; }
	void ReadFIFO(u8* mem, int size);
	void ReadLocalMemoryUnsync(u8* mem, int qwc, GIFRegBITBLTBUF BITBLTBUF, GIFRegTRXPOS TRXPOS, GIFRegTRXREG TRXREG);
	template<int index> void Transfer(const u8* mem, u32 size);
	int Freeze(freezeData* fd, bool sizeonly);
	int Defrost(const freezeData* fd);

	u8* GetRegsMem() const { return reinterpret_cast<u8*>(m_regs); }
	void SetRegsMem(u8* basemem) { m_regs = reinterpret_cast<GSPrivRegSet*>(basemem); }

	void DumpDrawInfo(bool dump_regs, bool dump_verts, bool dump_transfers);
	void DumpVertices(const std::string& filename);
	void DumpTransferList(const std::string& filename);
	void DumpTransferImages();
	
	template<bool shuffle_check>
	bool TrianglesAreQuadsImpl();
	bool TrianglesAreQuads(bool shuffle_check = false);
	template <u32 primclass>
	PRIM_OVERLAP GetPrimitiveOverlapDrawlistImpl(bool save_drawlist = false, bool save_bbox = false,
		float bbox_scale = 1.0f, u32* max_size = nullptr);
	PRIM_OVERLAP GetPrimitiveOverlapDrawlist(bool save_drawlist = false, bool save_bbox = false,
		float bbox_scale = 1.0f, u32* max_size = nullptr);
	PRIM_OVERLAP PrimitiveOverlap(bool save_drawlist = false);
	bool SpriteDrawWithoutGaps();
	void CalculatePrimitiveCoversWithoutGaps();
	GIFRegTEX0 GetTex0Layer(u32 lod);
	template <u32 primclass>
	void RewriteVerticesIfLargeSTImpl(const GSVector4& large_val, bool check_clamp_mode);
	void RewriteVerticesIfLargeST(const GSVector4& large_val, bool check_clamp_mode);
};

// We put this in the header because of Multi-ISA.
inline void GSState::ExpandDIMX(GSVector4i* dimx, const GIFRegDIMX DIMX)
{
	dimx[1] = GSVector4i(DIMX.DM00, 0, DIMX.DM01, 0, DIMX.DM02, 0, DIMX.DM03, 0);
	dimx[0] = dimx[1].xxzzlh();
	dimx[3] = GSVector4i(DIMX.DM10, 0, DIMX.DM11, 0, DIMX.DM12, 0, DIMX.DM13, 0);
	dimx[2] = dimx[3].xxzzlh();
	dimx[5] = GSVector4i(DIMX.DM20, 0, DIMX.DM21, 0, DIMX.DM22, 0, DIMX.DM23, 0);
	dimx[4] = dimx[5].xxzzlh();
	dimx[7] = GSVector4i(DIMX.DM30, 0, DIMX.DM31, 0, DIMX.DM32, 0, DIMX.DM33, 0);
	dimx[6] = dimx[7].xxzzlh();
}
