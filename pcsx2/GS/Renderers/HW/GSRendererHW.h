// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#pragma once

#include "GSTextureCache.h"
#include "GS/Renderers/Common/GSFunctionMap.h"
#include "GS/Renderers/Common/GSRenderer.h"
#include "GS/Renderers/Common/ForjaKeptDraw.h" // 579 in the app
#include "GS/Renderers/SW/GSTextureCacheSW.h"
#include "GS/GSState.h"
#include "GS/MultiISA.h"

class GSRendererHW;
MULTI_ISA_DEF(class GSRendererHWFunctions;)
MULTI_ISA_DEF(void GSRendererHWPopulateFunctions(GSRendererHW& renderer);)

class GSHwHack;

enum ClearType
{
	NotClear,
	NormalClear,
	ClearWithDraw
};

class GSRendererHW : public GSRenderer
{
	MULTI_ISA_FRIEND(GSRendererHWFunctions);
	friend GSHwHack;

public:
	static constexpr int MAX_FRAMEBUFFER_HEIGHT = 1280;

private:
	static constexpr float SSR_UV_TOLERANCE = 1.0f;

	using GSC_Ptr = bool(*)(GSRendererHW& r, int& skip);	// GSC - Get Skip Count
	using OI_Ptr = bool(*)(GSRendererHW& r, GSTexture* rt, GSTexture* ds, GSTextureCache::Source* t); // OI - Before draw
	using MV_Ptr = bool(*)(GSRendererHW& r); // MV - Move

	// We modify some of the context registers to optimize away unnecessary operations.
	// Instead of messing with the real context, we copy them and use those instead.
	struct HWCachedCtx
	{
		GIFRegTEX0 TEX0;
		GIFRegTEXA TEXA;
		GIFRegCLAMP CLAMP;
		GIFRegTEST TEST;
		GIFRegFRAME FRAME;
		GIFRegZBUF ZBUF;

		__ri bool DepthRead() const { return TEST.ZTE && (TEST.ZTST == ZTST_GEQUAL || TEST.ZTST == ZTST_GREATER); }

		__ri bool DepthWrite() const
		{
			// Alpha test, all pixels fail, z buffer is not updated.
			if (TEST.ATE && TEST.ATST == ATST_NEVER && TEST.AFAIL != AFAIL_ZB_ONLY)
			{
				return false;
			}

			// Depth test enabled, all pixels fail.
			if (TEST.ZTE && TEST.ZTST == ZTST_NEVER)
			{
				return false;
			}

			return ZBUF.ZMSK == 0 && TEST.ZTE != 0; // ZTE == 0 is bug on the real hardware, write is blocked then
		}
	};

	// Require special argument
	bool OI_BlitFMV(GSTextureCache::Target* _rt, GSTextureCache::Source* t, const GSVector4i& r_draw);
	bool TryGSMemClear(bool no_rt, bool preserve_rt, bool invalidate_rt, u32 rt_end_bp, bool no_ds,
		bool preserve_z, bool invalidate_z, u32 ds_end_bp);
	void ClearGSLocalMemory(const GSOffset& off, const GSVector4i& r, u32 vert_color);
	bool DetectDoubleHalfClear(bool& no_rt, bool& no_ds);
	bool DetectStripedDoubleClear(bool& no_rt, bool& no_ds);
	bool DetectRedundantBufferClear(bool& no_rt, bool& no_ds, u32 fm_mask);
	bool TryTargetClear(GSTextureCache::Target* rt, GSTextureCache::Target* ds, bool preserve_rt_color, bool preserve_depth);
	void SetNewFRAME(u32 bp, u32 bw, u32 psm);
	void SetNewZBUF(u32 bp, u32 psm);

	u16 Interpolate_UV(float alpha, int t0, int t1);
	float alpha0(int L, int X0, int X1);
	float alpha1(int L, int X0, int X1);
	void SwSpriteRender();
	bool CanUseSwSpriteRender();
	int IsScalingDraw(GSTextureCache::Source* src, bool no_gaps);
	ClearType IsConstantDirectWriteMemClear();
	u32 GetConstantDirectWriteMemClearColor() const;
	u32 GetConstantDirectWriteMemClearDepth() const;
	bool IsReallyDithered() const;
	bool AreAnyPixelsDiscarded() const;
	bool IsDiscardingDstColor();
	bool IsDiscardingDstRGB();
	bool IsDiscardingDstAlpha() const;
	bool TextureCoversWithoutGapsNotEqual();

	using PS_ATST  = GSShader::PS_ATST;
	using PS_AFAIL = GSShader::PS_AFAIL;

	enum class CLUTDrawTestResult
	{
		NotCLUTDraw,
		CLUTDrawOnCPU,
		CLUTDrawOnGPU,
	};

	enum ShuffleProcessing
	{
		SHUFFLE_READ = 1,
		SHUFFLE_WRITE,
		SHUFFLE_READWRITE,
	};

	// Intermediate struct for determining DATE config.
	struct DATEOptions
	{
		bool enabled;
		bool barrier;
		bool primid;
		bool stencil_one;
	};

	// Internal enum for classifying texture shuffles.
	enum class TextureShuffleType
	{
		None,
		Copy,
		Offset,
		RegionRepeat8,
		RegionRepeat16,
		Reverse,
		Swizzle,
		SwizzleTex32,
		TwoPixel,
		GappedSwizzle,
		HackShuffle,
	};

	// Enum for determining which channels to read/write in a texture shuffle.
	enum TextureShuffleChannels : u32
	{
		TextureShuffleChannels_None = 0x0,
		TextureShuffleChannels_RedToBlue = 0x1,
		TextureShuffleChannels_BlueToRed = 0x2,
		TextureShuffleChannels_GreenToAlpha = 0x4,
		TextureShuffleChannels_AlphaToGreen = 0x8,
		TextureShuffleChannels_RedCopy = 0x10,
		TextureShuffleChannels_GreenCopy = 0x20,
		TextureShuffleChannels_BlueCopy = 0x40,
		TextureShuffleChannels_AlphaCopy = 0x80,
		TextureShuffleChannels_BlueToAlpha = 0x100,

		TextureShuffleChannels_ReadRed = TextureShuffleChannels_RedToBlue | TextureShuffleChannels_RedCopy,
		TextureShuffleChannels_ReadGreen = TextureShuffleChannels_GreenToAlpha | TextureShuffleChannels_GreenCopy,
		TextureShuffleChannels_ReadBlue = TextureShuffleChannels_BlueToRed | TextureShuffleChannels_BlueCopy |
		                                  TextureShuffleChannels_BlueToAlpha,
		TextureShuffleChannels_ReadAlpha = TextureShuffleChannels_AlphaToGreen | TextureShuffleChannels_AlphaCopy,

		TextureShuffleChannels_WriteRed = TextureShuffleChannels_BlueToRed | TextureShuffleChannels_RedCopy,
		TextureShuffleChannels_WriteGreen = TextureShuffleChannels_AlphaToGreen | TextureShuffleChannels_GreenCopy,
		TextureShuffleChannels_WriteBlue = TextureShuffleChannels_RedToBlue | TextureShuffleChannels_BlueCopy,
		TextureShuffleChannels_WriteAlpha = TextureShuffleChannels_GreenToAlpha | TextureShuffleChannels_AlphaCopy |
		                                    TextureShuffleChannels_BlueToAlpha,

		TextureShuffleChannels_ReadRedGreen = TextureShuffleChannels_ReadRed | TextureShuffleChannels_ReadGreen,
		TextureShuffleChannels_ReadBlueAlpha = TextureShuffleChannels_ReadBlue | TextureShuffleChannels_ReadAlpha,

		TextureShuffleChannels_WriteRedGreen = TextureShuffleChannels_WriteRed | TextureShuffleChannels_WriteGreen,
		TextureShuffleChannels_WriteBlueAlpha = TextureShuffleChannels_WriteBlue | TextureShuffleChannels_WriteAlpha,

		TextureShuffleChannels_ShuffleAcross = TextureShuffleChannels_RedToBlue | TextureShuffleChannels_GreenToAlpha |
		                                       TextureShuffleChannels_BlueToRed | TextureShuffleChannels_AlphaToGreen |
		                                       TextureShuffleChannels_BlueToAlpha,

		// It's not actually possible to do a C16->C16 texture shuffle of B to A as they are the same group
		// However you can do it by using C32 and offsetting the target vertices to point to B A, then mask as appropriate.
		TextureShuffleChannels_SameGroup = TextureShuffleChannels_BlueToAlpha,
	};

	// Intermediate struct for texture shuffle detection.
	struct TextureShuffleInfo
	{
		TextureShuffleType type = TextureShuffleType::None;
		TextureShuffleChannels channels = TextureShuffleChannels_None;
		bool real_16_bit_source = false;

		operator bool() const
		{
			return type != TextureShuffleType::None;
		}

		void Disable()
		{
			type = TextureShuffleType::None;
		}

		bool SameGroupShuffle() const
		{
			return (channels & TextureShuffleChannels_SameGroup) != 0;
		}
	};

	bool HasEEUpload(GSVector4i r);
	CLUTDrawTestResult PossibleCLUTDraw();
	CLUTDrawTestResult PossibleCLUTDrawAggressive();
	bool CanUseSwPrimRender(bool no_rt, bool no_ds, bool draw_sprite_tex);
	bool (*SwPrimRender)(GSRendererHW&, bool invalidate_tc, bool add_ee_transfer);

	template <bool linear>
	void RoundSpriteOffset();

	void DrawPrims(GSTextureCache::Target* rt, GSTextureCache::Target* ds, GSTextureCache::Source* tex, const TextureMinMaxResult& tmm);

	void ResetStates();
	void HandleFlatShadedVertices();
	void SetupIA(float target_scale, float sx, float sy, bool req_vert_backup, const bool no_rt);
	void EmulateTextureShuffleAndFbmask(GSTextureCache::Target* rt, GSTextureCache::Source* tex);
	u32 EmulateChannelShuffle(GSTextureCache::Target* src, bool test_only, GSTextureCache::Target* rt = nullptr);
	void EmulateBlending(int rt_alpha_min, int rt_alpha_max, DATEOptions& date_options, GSTextureCache::Target* rt,
		bool can_scale_rt_alpha, bool& new_rt_alpha_scale);
	void CleanupDraw(bool invalidate_temp_src);

	void EmulateTextureSampler(const GSTextureCache::Target* rt, const GSTextureCache::Target* ds,
		GSTextureCache::Source* tex, const TextureMinMaxResult& tmm, GSDevice::RecycledTexture& src_copy);
	void HandleTextureHazards(const GSTextureCache::Target* rt, const GSTextureCache::Target* ds,
		const GSTextureCache::Source* tex, const TextureMinMaxResult& tmm, GSTextureCache::SourceRegion& source_region,
		bool& target_region, GSVector2i& unscaled_size, float& scale, GSDevice::RecycledTexture& src_copy);
	bool CanUseTexIsFB(const GSTextureCache::Target* rt, const GSTextureCache::Source* tex,
		const TextureMinMaxResult& tmm);

	void EmulateZbuffer(const GSTextureCache::Target* ds);
	void EmulateAA1();
	static void GetAlphaTestConfigPS(const u32 atst, const u8 aref, const bool invert_test, PS_ATST& ps_atst_out, float& aref_out);
	void EmulateAlphaTest(DATEOptions& date_options);
	void EmulateAlphaTestSecondPass();
	void ConfigureDepthFeedback(bool rov_depth = false);

	void CalculateAlphaRange(GSTextureCache::Target* rt, GSTextureCache::Target* ds, DATEOptions& date_options,
		int& blend_alpha_min, int& blend_alpha_max, int& rt_new_alpha_min, int& rt_new_alpha_max);
	void DetermineAlphaScaling(GSTextureCache::Target* rt, GSTextureCache::Source* tex,
		bool req_source_update, int rt_new_alpha_max, bool& can_scale_rt_alpha, bool& new_scale_rt_alpha);

	bool EmulateDATEEarlyFail(DATEOptions& date, GSTextureCache::Target* rt);
	void EmulateDATESelectMethod(DATEOptions& date, GSTextureCache::Target* rt, int& blend_alpha_min, int& blend_alpha_max);
	void EmulateDATEGetConfig(DATEOptions& date, bool scale_rt_alpha, GSDevice::RecycledTexture& temp_ds);

	void EmulateDither();

	void DetermineVSConfig(GSTextureCache::Target* rt, float rtscale, const GSVector2i& rtsize,
		const GSVector2i& unscaled_size, float& vs_scale_x, float& vs_scale_y);
	void DetermineBarriers(GSTextureCache::Target* rt, GSTextureCache::Source* tex);

	void GetForcedROVUsage(bool& color_cov, bool& depth_rov); // Whether having color or depth with the current config forces the other.
	void DetermineROVUsage(GSTextureCache::Target* rt, GSTextureCache::Target* ds); // Heuristics to determine whether to enable/disable ROV
	void ConfigureROV(bool color_rov, bool depth_rov); // Actual config for ROV
	void ConvertTextureTypeROV(GSTextureCache::Target* rt, GSTextureCache::Target* ds); // Convert to RW capable textures if needed.
	void ConvertTextureTypeROVSingle(GSTextureCache::Target* tgt, bool shader_write); // Helper to do the above.

	void SetTCOffset();
	bool NextDrawColClip() const;
	bool IsPossibleChannelShuffle() const;
	bool IsPageCopy() const;
	bool NextDrawMatchesShuffle() const;

	// Texture shuffle functions.
	bool IsSplitTextureShuffle(GIFRegTEX0& rt_TEX0, GSVector4i& valid_area);
	void FixSplitTextureShuffleState();
	GSVector4i GetSplitTextureShuffleDrawRect() const;
	u32 GetEffectiveTextureShuffleFbmsk() const;
	template<u32 primclass, bool fst>
	TextureShuffleInfo DetectTextureShuffleImpl();
	void DetectTextureShuffle();
	void DetectTextureShuffleSecondPass(GSTextureCache::Target* rt, GSTextureCache::Source* tex);
	template<u32 primclass, bool fst>
	void ConvertSpriteTextureShuffleImpl(GSTextureCache::Target* rt, GSTextureCache::Source* tex);
	void ConvertSpriteTextureShuffle(GSTextureCache::Target* rt, GSTextureCache::Source* tex);

	static u32 Convert32BitTo16BitMask(u32 m);

	static GSVector4i GetDrawRectForPages(u32 bw, u32 psm, u32 num_pages);
	bool IsSinglePageDraw() const;
	bool TryToResolveSinglePageFramebuffer(GIFRegFRAME& FRAME, bool only_next_draw);

	bool IsSplitClearActive() const;
	bool CheckNextDrawForSplitClear(const GSVector4i& r, u32* pages_covered_by_this_draw) const;
	bool IsStartingSplitClear();
	bool ContinueSplitClear();
	void FinishSplitClear();

	bool NeedsBlending();
	bool IsRTWritten();
	bool IsDepthAlwaysPassing();
	bool IsUsingCsInBlend();
	bool IsUsingAsInBlend();

	// CRC Hacks
	bool IsBadFrame();
	GSC_Ptr m_gsc = nullptr;
	OI_Ptr m_oi = nullptr;
	MV_Ptr m_mv = nullptr;
	int m_skip = 0;
	int m_skip_offset = 0;

	bool m_process_texture = false;
	bool m_downscale_source = false;

	TextureShuffleInfo m_texture_shuffle;

	u32 m_split_texture_shuffle_pages = 0;
	u32 m_split_texture_shuffle_pages_high = 0;
	u32 m_split_texture_shuffle_start_FBP = 0;
	u32 m_split_texture_shuffle_start_TBP = 0;
	u32 m_split_texture_shuffle_fbw = 0;

	u32 m_last_channel_shuffle_fbmsk = 0;
	u32 m_last_channel_shuffle_fbp = 0;
	u32 m_last_channel_shuffle_tbp = 0;
	u32 m_last_channel_shuffle_end_block = 0;
	u32 m_channel_shuffle_width = 0;
	// vk-285-118 (AI-assisted): a DECAL draw sent as MODULATE (decal_modulate switch): 0 none, 1 RGB to 128, 2 RGBA to 128.
	int m_orbis_decal_fix = 0;
	static bool OrbisDecalAsModulate();
	void OrbisDecalFixVerts();
	GSVector4i m_channel_shuffle_src_valid = GSVector4i::zero();
	bool m_full_screen_shuffle = false;

	GSTextureCache::Target* m_last_rt;

	GIFRegFRAME m_split_clear_start = {};
	GIFRegZBUF m_split_clear_start_Z = {};
	u32 m_split_clear_pages = 0; // if zero, inactive
	u32 m_split_clear_color = 0;

	bool m_userhacks_tcoffset = false;
	float m_userhacks_tcoffset_x = 0.0f;
	float m_userhacks_tcoffset_y = 0.0f;

	GSVector2i m_lod = {}; // Min & Max level of detail

	GIFRegALPHA m_optimized_blend = {}; // Save for ROV setup

	GSHWDrawConfig m_conf = {};
	HWCachedCtx m_cached_ctx;

	// Forja 1.06: what ForjaLeaveOutEarly found for the draw FlushPrim hands to Draw next.
	bool m_forja_shown = false; // into "la pantalla", one of the framebuffers the TV showed last
	u64 m_forja_desc = 0;       // the draw's fingerprint descriptor (the layout is in GSRendererHW.cpp)
	u32 m_forja_rules = 0;      // the fingerprint rules it matches, a bit each

	// software sprite renderer state
	std::vector<GSVertexSW> m_sw_vertex_buffer;
	std::unique_ptr<GSTextureCacheSW::Texture> m_sw_texture[7 + 1];
	std::unique_ptr<GSVirtualAlignedClass<32>> m_sw_rasterizer;

public:
	GSRendererHW();
	virtual ~GSRendererHW() override;

	__fi static GSRendererHW* GetInstance() { return static_cast<GSRendererHW*>(g_gs_renderer.get()); }
	__fi HWCachedCtx* GetCachedCtx() { return &m_cached_ctx; }
	__fi u32 GetLastChannelShuffleFBP() { return m_last_channel_shuffle_fbp; }
	void Destroy() override;

	void UpdateRenderFixes() override;

	bool CanUpscale() override;
	float GetUpscaleMultiplier() override;
	void Lines2Sprites();
	bool VerifyIndices();
	void ExpandLineIndices();
	GSVector4 RealignTargetTextureCoordinate(const GSTextureCache::Source* tex);
	GSVector4i ComputeBoundingBoxRT(const GSVector2i& rtsize, float rtscale);
	GSVector4i ComputeBoundingBoxTex(const GSVector2i& texsize, const GSVector4i& coverage, const GSVector4i& region, float texscale);
	void MergeSprite(GSTextureCache::Source* tex);
	float GetTextureScaleFactor() override;
	GSVector2i GetValidSize(const GSTextureCache::Source* tex = nullptr, const bool is_shuffle = false);
	GSVector2i GetTargetSize(const GSTextureCache::Source* tex = nullptr, const bool can_expand = true, const bool is_shuffle = false);

	void Reset(bool hardware_reset) override;
	void UpdateSettings(const Pcsx2Config::GSOptions& old_config) override;
	void VSync(u32 field, bool registers_written, bool idle_frame) override;

	GSTexture* GetOutput(int i, float& scale, int& y_offset) override;
	GSTexture* GetFeedbackOutput(float& scale) override;
	void InvalidateVideoMem(const GIFRegBITBLTBUF& BITBLTBUF, const GSVector4i& r) override;
	void InvalidateLocalMem(const GIFRegBITBLTBUF& BITBLTBUF, const GSVector4i& r, bool clut = false) override;
	void Move() override;
	void Draw() override;
	bool ForjaLeaveOutEarly() override; // Forja 1.06
#if defined(PCSX2_PS4)
	// 183 in the app, "A/B en un dibujo" (GSState::ForjaAbFlush): each slot's draw configuration kept instead of sent, then one draw.
	bool m_forja_ab_capture = false;
	u32 m_forja_ab_pass = 0;
	u32 m_forja_ab_got[2] = {};
	bool m_forja_ab_bad[2] = {};
	GSHWDrawConfig m_forja_ab_conf[2];
	std::vector<GSVertex> m_forja_ab_v[2];
	std::vector<u16> m_forja_ab_i[2];
	std::vector<GSVertex> m_forja_ab_jv;
	std::vector<u16> m_forja_ab_ji;
	void ForjaAbCaptureNow();
	bool ForjaAbCanCapture() override { return true; }
	void ForjaAbCaptureBegin(u32 pass) override;
	bool ForjaAbCaptureEnd(u32 pass) override;
	bool ForjaAbSubmit(const ForjaAbSeg* segs, u32 nsegs, u32 total) override;

	// 579 in the app, "Material y luz en un dibujo" ([Forja] GSFunde; GSState::ForjaAbFlush, ForjaGsFunde.h): the same preparations, but only for
	// what each pass takes from its texture; its blend and its test come from the registers.
	bool m_forja_funde_on = false; // preparing one
	bool m_forja_funde_light = false; // ... with the kept draw or not at all: the vertices are still the whole run's, as the packet has them
	GSVertexTrace::VertexAlpha m_forja_funde_alpha[2] = {}; // each pass's source alpha
	GSVector2 m_forja_funde_lod[2] = {}; // ... and the least and the most of its LOD
	std::vector<ForjaFunde::Levels> m_forja_funde_level;
	const ForjaFunde::Levels* ForjaFundeLevels(const GSVertex* verts, const u16* indices, const ForjaFunde::Piece* pieces, u32 npieces);
	GSHWDrawConfig::Funde m_forja_funde;
	void ForjaFundeCapture();
	bool ForjaFundeCan() override;
	void ForjaFundeBegin(u32 pass, bool light) override;
	int ForjaFundeEnd(u32 pass) override;
	bool ForjaFundeLook() override;
	bool ForjaDrawAgain() override;
	int ForjaFundeMake(u32 first, u32& kind, bool& alone, bool lone) override;
	void ForjaFundeDraw(const GSVertex* verts, const u16* indices, const ForjaFunde::Piece* pieces, u32 npieces, const ForjaFunde::Part* parts,
		u32 nparts, u32 nverts, u32 nindices) override;

	// 322 in the app (test version), "Dibujo repetido" (pcsx2/ForjaGsRepeat.h): draws that went the whole way, kept so the next draw with
	// the same state can skip the lookups and the configuration (modes 2/3), or only be compared with it (mode 1).
	// 340: a table of 1,024 (it was 8 per context), found by a hash of the key; nothing in it points into the texture cache. 571: 4,096:
	// Battlefield 2: Modern Combat threw out 6,900 a second that came back in its next frame, Need for Speed Most Wanted 650.
	static constexpr u32 kForjaRepSets = 1024, kForjaRepWays = 4;
	static constexpr u32 kForjaRepKeys = 18, kForjaRepRegKeys = 9; // the first ones are the registers
	struct ForjaRepNow // this draw's
	{
		u64 key[kForjaRepKeys]; // ForjaRepLook
		u64 hash;
		u64 reg_hash; // of the registers' part
		GSVector4i r_begin, scissor_begin; // the draw's rectangle and scissor as Draw starts (moved by a target offset: not kept)
		GSTextureCache::Target* rt; // the ones found for this draw; the whole way must come to the same ones
		GSTextureCache::Target* ds;
		GSTextureCache::Source* src;
		GSTextureCache::ForjaRepTarget* rt_seen;
		GSTextureCache::ForjaRepTarget* ds_seen;
		GSVertexTrace::VertexAlpha alpha; // the draw's alpha range, before the alpha test narrows it
		GSVector2i lod; // m_lod
		GSTexture* rt_tex_pre; // the target's texture before DrawPrims
		HWCachedCtx ctx_pre; // m_cached_ctx before DrawPrims
		HWCachedCtx ctx_post; // ... and after it
		float target_scale, rtscale, texscale, sx, sy;
		u32 fm, zm;
		int decal_fix;
		bool no_rt, no_ds, rt_no, can_expand, depth_always, rt_scaled_pre;
		bool overlap; // 685 in the app: the key says whether the triangles overlap
		bool bare; // 686 in the app: without a texture, or it isn't used (687): src is null
		bool by_area; // 688 in the app: it was asked whether it paints a palette, and that depends on where it is: always the long look
		u64 not_kept; // 334 in the app: which conditions keep it from being kept (ForjaGsRepeat::kNotKept)
	};
	struct alignas(64) ForjaRepSlot // a kept draw
	{
		u64 key[kForjaRepKeys];
		HWCachedCtx ctx_pre, ctx_post; // TEX0's addresses and palette load are the live ones (kForjaRepTex0Live)
		float rtscale, texscale, sx, sy;
		u32 fm, zm;
		int decal_fix;
		bool no_rt, no_ds, rt_no, can_expand;
		bool checked; // some hit of it was already compared: the first one always is, whenever it comes
		bool own_level; // 579 in the app: ps.manual_lod: LODParams.w is the draw's
		bool reads_target; // 685 in the app: its shader reads the target: one barrier before it
		bool bare; // 686 in the app: without a texture
		bool nothing; // 687 in the app: DrawPrims left it: neither colour nor depth to write
		u16 conf, vs, ps; // 579: its configuration, from the topology on (ForjaRepTable's pools)
		u16 ps2; // ... and the constants its second alpha pass goes with (ps without one)
		u32 made[3]; // conf's, vs's and ps's own numbers (ForjaKeptPool::Made)
		// 579, "El que viene": its registers' place in regs, where it was in order the last time, and the texture it was drawn with then (only
		// to bring it to the cache: it may be gone).
		u16 reg;
		u32 order_at;
		const GSTextureCache::Source* seen_src;
		const GSTexture* seen_tex;
	};
	// 592 in the app, "Mirada corta" (ForjaRepBrief.inl): a repeated draw as the look found it the last time, by what it looked at. Three cache lines.
	struct alignas(64) ForjaRepBrief
	{
		u64 regs[kForjaRepRegKeys]; // the key's
		u64 vtx; // ForjaRepBriefVtx
		u64 tex; // GSTextureCache::ForjaTagKey; 0: free
		u64 rt_tex0, ds_tex0, rt_sizes, scales, src_size; // the key's: ForjaRepObjects
		// The second line's end.
		u32 src_alpha; // the texture's alpha range
		u32 rt_alpha; // the target's, when the configuration depends on it
		s16 alpha[4]; // what comes of it: the draw's alpha range, its colours' included
		u32 flags; // ForjaRepBriefFlag
		u32 fbmsk; // the mask it is drawn with
		u16 slot, pad;
		union
		{
			struct { u16 conf, vs, ps, ps2; }; // a draw of its own: ForjaRepSlot's
			u32 made[3]; // a pass of "Material y luz en un dibujo"
		};
		u32 order_at; // where it was in order the last time
		const GSTextureCache::Source* seen_src; // only to bring them to the cache: they may be gone
		const GSTexture* seen_tex;
	};
	static_assert(sizeof(ForjaRepBrief) == 192);
	static constexpr u32 kForjaBriefWays = 4;
	struct ForjaRepPlace // the targets of the last ones, with nothing else to do under them
	{
		u64 regs = 0;
		u64 epoch = ~0ull;
		u32 gen = 0;
		GSTextureCache::Target *rt = nullptr, *ds = nullptr;
		GSTextureCache::ForjaRepTarget *rt_seen = nullptr, *ds_seen = nullptr;
		GSVector4i scissor = {};
		u64 failed = ~0ull; // 1.15: the last ones that had something else to do...
		u32 failures = 0; // ... and how many times in a row
	};
	struct ForjaRepTable
	{
		struct Set // what a look touches first: half a cache line
		{
			u32 tag[kForjaRepWays]; // 0 free
			u32 used[kForjaRepWays]; // m_forja_rep_clock when last used
		};
		Set sets[kForjaRepSets] = {};
		u32 seen[8192] = {}; // states seen once: a draw is only kept the second time (most of a moving scene's never come back)
		struct { u32 tag, tries; } no_keep[2048] = {}; // states whose draw could not be kept: tried again 1 in 16
		// Registers seen, the slot + 1 of a draw kept with them, the looks since a hit, and whether their texture was a target's the last
		// time it had to be made (then it is Draw who makes it).
		struct { u32 tag, slot, cold, from_target; } regs[4096] = {};
		u32 kept = 0; // slots in use
		// 579 in the app, "El que viene": the kept draws in the order they came. A game draws nearly the same things in the same order every
		// frame, so where the last draw was the time before says which one comes now (9 in 10 in Battlefield 2: Modern Combat), and what it
		// reads can be on its way to the cache while this one is drawn.
		static constexpr u32 kOrder = 8192;
		u16 order[kOrder] = {}; // slots
		u32 order_n = 1; // how many came (the place 0 is for the ones that never did)
		u32 order_now = 0; // where the last one is in the time before
		int ahead = -1; // the one that should come next
		ForjaRepSlot slots[kForjaRepSets * kForjaRepWays];
		// 579 in the app, "Camino recto" (ForjaKeptDraw.h): the kept draws' configurations in three parts, the equal ones stored once.
		ForjaKeptPool<ForjaKeptConf, 2048> confs;
		ForjaKeptPool<ForjaKeptVS, 1024> vs;
		ForjaKeptPool<ForjaKeptPS, 4096> ps;
		// 579 in the app, "Material y luz en un dibujo": the runs of two of them, by both's parts and what of the registers isn't in those.
		static constexpr u32 kFundeSets = 256;
		ForjaFundeKept funde[kFundeSets][2] = {};
		u8 funde_last[kFundeSets] = {}; // the way used last
		// 592 in the app, "Mirada corta": the briefs, whose kept draw each one tells (its slot + 1), and the order they came in, as order.
		static constexpr u32 kBriefs = 4096;
		ForjaRepBrief briefs[kBriefs] = {};
		u32 brief_tag[kBriefs] = {}; // 0: free
		u16 brief_slot[kBriefs] = {};
		bool has_brief[kForjaRepSets * kForjaRepWays] = {};
		s16 border[kOrder] = {}; // -1: a draw without one
		u32 border_n = 1, border_now = 0;
		int brief_ahead = -1; // the one that should come next
		u32 brief_cold = 0; // looks without finding one
		void Drop(int c, int v, int p, int p2) { confs.Drop(c); vs.Drop(v); ps.Drop(p); ps.Drop(p2); }
		void Drop(const ForjaRepSlot& s) { Drop(s.conf, s.vs, s.ps, s.ps2); }
		static void* operator new(size_t size, const std::nothrow_t&) noexcept { return _aligned_malloc(size, 64); }
		static void operator delete(void* p, const std::nothrow_t&) noexcept { _aligned_free(p); }
		static void operator delete(void* p) noexcept { _aligned_free(p); }
	};
	std::unique_ptr<ForjaRepTable> m_forja_rep_table; // made the first time it is used (about 5 MB)
	struct ForjaFundeSide // "Material y luz en un dibujo": a pass prepared the short way: its kept draw and its objects
	{
		const ForjaRepSlot* slot; // nullptr: all of it is in m_forja_ab_conf
		u32 level; // LODParams.w, when it's the draw's
		bool own_level;
		u32 made[3]; // the slot's
		GSTexture *rt, *ds, *tex, *pal;
		GSVector4i scissor, area;
	};
	ForjaFundeSide m_forja_funde_side[2] = {};
	ForjaFundeKept* m_forja_funde_kept = nullptr; // the run's, or nullptr
	bool m_forja_funde_made = false; // m_forja_ab_conf and m_forja_funde have it whole
	bool m_forja_funde_covers = false, m_forja_funde_lone = false; // ForjaFundeMake's
	void ForjaFundeWhole(u32 pass);
	int ForjaFundeMakeWhole(u32 first, bool covers, bool lone);
	// 579: the last draw's constants, when it went the straight way and they are not in m_conf: the whole way finds there what a draw doesn't
	// write (it keeps the last one's), so it asks for them (ForjaRepPay) as Draw begins.
	const ForjaRepSlot* m_forja_rep_owed = nullptr;
	u32 m_forja_rep_owed_level = 0;
	void ForjaRepConstants(const ForjaRepSlot& s, u32 last_level, u32 ps);
	void ForjaRepNext(u32 slot, const ForjaRepNow& n);
	void ForjaRepAhead();
	__fi void ForjaRepPay()
	{
		if (m_forja_rep_owed)
			ForjaRepConstants(*m_forja_rep_owed, m_forja_rep_owed_level, m_forja_rep_owed->ps2);
	}
	u32 m_forja_rep_clock = 0;
	u64 m_forja_rep_t0 = 0; // a timed draw going the whole way: the clock at its start
	int m_forja_rep_t_at = 2; // ... and where in g_forja_rep_ticks it counts
	// Draws left until the next timed one, and hits until the next compared one. Odd steps (17, 251 and 61): the contexts take turns.
	u32 m_forja_rep_time_left = 0;
	u32 m_forja_rep_check_left[2] = {}; // [1]: the 183's joined draws
	u32 m_forja_rep_hits[2] = {};
	ForjaRepNow m_forja_rep_now;
	u64 m_forja_rep_epoch0 = 0; // the targets' count when this draw began
	int m_forja_rep_slot = -1; // the kept draw a hit repeats
	bool m_forja_rep_follow = false; // a draw going the whole way to be compared or kept
	bool m_forja_rep_check = false; // ... to be compared
	u32 m_forja_rep_left_at = 0; // 377: the line where the whole way left before its comparison, 0 none
	bool m_forja_rep_pend = false; // Draw reached DrawPrims with what it decided noted
	bool m_forja_rep_ab_zero = false; // a preparation of a joined draw: zeroed constant buffers whichever way each slot goes
	bool m_forja_rep_size_settled = false; // this draw's targets are as large as any draw with its scissor asks for
	// A check's targets as the draw began (0 the rt, 1 the ds): their valid and drawn areas, for ForjaRepValidSame, and their alpha ranges
	// (min, max, range), for ForjaRepAlphaSame (a draw to be kept: as DrawPrims began).
	GSVector4i m_forja_rep_chk_valid[2], m_forja_rep_chk_drawn[2];
	int m_forja_rep_chk_alpha[2][3] = {};
	// ... and what the short way would draw: the scissor, the drawn area and the vertices (how many and their positions).
	GSVector4i m_forja_rep_chk_scissor, m_forja_rep_chk_area;
	u64 m_forja_rep_chk_xyz = 0;
	u32 m_forja_rep_chk_next = 0, m_forja_rep_chk_tail = 0;
	// 592 in the app, "Mirada corta" (ForjaRepBrief.inl).
	bool m_forja_rep_tried = false; // ForjaDrawAgain already looked at this draw
	bool m_forja_rep_clean = false; // no draw went the whole way since the last short one: Draw's marks are as that one left them
	ForjaRepPlace m_forja_rep_place;
	void ForjaRepRegs(u64* k, bool mip_draw) const;
	void ForjaRepLevels(GSVector2i& lod, GSVector2i& find, GIFRegTEX0& TEX0);
	bool ForjaRepValiditySame(const GSTextureCache::Target* t, const GSTextureCache::ForjaRepTarget& a, bool update) const;
	void ForjaRepValidity(GSTextureCache::Target* t, GSTextureCache::ForjaRepTarget& a, bool rt_way, bool update);
	u64 ForjaRepBriefVtx(bool mip_draw, int lod) const;
	static u64 ForjaRepBriefHash(const u64* k);
	static u32 ForjaRepBriefSrcAlpha(const GSTextureCache::Source* src);
	bool ForjaRepPlaceFind(u64 regs, bool ds);
	int ForjaRepBriefFind(const u64* k, int way) const;
	bool ForjaRepBriefTry();
	bool ForjaRepWholeLeft() const;
	void ForjaRepMarks();
	void ForjaRepBriefMarks();
	void ForjaRepBriefDraw(const ForjaRepBrief& b, u32 level, GSTextureCache::Target* rt, GSTextureCache::Target* ds, GSTextureCache::Source* src,
		const GSVector4i& scissor, const GSVector4i& area);
	int ForjaRepBriefMake(int slot, const ForjaRepNow& n, u64 tex);
	void ForjaRepBriefNext(int brief);
	void ForjaRepBriefAhead();
	void ForjaRepBriefClear();
	void ForjaRepBriefDrop(u32 slot);
	bool ForjaRepBegin();
	bool ForjaRepTry(int mode);
	int ForjaRepSpecial();
	int ForjaRepLook(ForjaRepNow& n, TextureMinMaxResult& tmm, bool& has_tmm);
	void ForjaRepObjects(u64* k, const GSTextureCache::Target* rt, const GSTextureCache::Target* ds, const GSTextureCache::Source* src) const;
	int ForjaRepProbe(const ForjaRepSlot& s, const ForjaRepNow& n);
	int ForjaRepMissed(const ForjaRepNow& n);
	bool ForjaRepNothingUnder(const GSOffset& off);
	void ForjaRepFast(const ForjaRepSlot& s, const ForjaRepNow& n, const TextureMinMaxResult* tmm);
	void ForjaRepAreas(float rtscale, const GSVector2i& rtsize, GSVector4i& scissor, GSVector4i& area);
	void ForjaRepAlphas(GSTextureCache::Target* rt, GSTextureCache::Target* ds, bool nothing = false);
	u64 ForjaRepXyz() const;
	void ForjaRepTimed();
	void ForjaRepPend(GSTextureCache::Target* rt, GSTextureCache::Target* ds, GSTextureCache::Source* src, u32 fm, u32 zm, bool no_rt,
		bool no_ds, bool can_expand, float target_scale, bool whole_ok);
	void ForjaRepPrims(GSTextureCache::Target* rt, GSTextureCache::Target* ds);
	void ForjaRepAfterSetup(GSTextureCache::Target* rt, GSTextureCache::Target* ds, GSTextureCache::Source* tex, float rtscale,
		float texscale, float sx, float sy, bool no_rt);
	void ForjaRepNothing(GSTextureCache::Target* rt, GSTextureCache::Target* ds, GSTextureCache::Source* tex);
	void ForjaRepKeep(const GSTextureCache::Target* rt, bool reads_target, bool nothing);
	int ForjaRepCompare(const ForjaRepSlot& s, const ForjaRepNow& n, GSTextureCache::Target* rt, GSTextureCache::Target* ds,
		GSTextureCache::Source* tex);
	bool ForjaRepValidSame(const GSTextureCache::Target* rt, const GSTextureCache::Target* ds) const;
	bool ForjaRepAreaSame() const;
	bool ForjaRepAlphaSame(const ForjaRepNow& n, GSTextureCache::Target* rt, GSTextureCache::Target* ds, bool nothing = false);
	void ForjaRepMismatch(int diff, bool lost);
	void ForjaRepForget();
	void ForjaRepCommit();
#endif

	void PurgeTextureCache(bool sources, bool targets, bool hash_cache) override;
	void ReadbackTextureCache() override;

	GSTexture* LookupPaletteSource(u32 CBP, u32 CPSM, u32 CBW, GSVector2i& offset, float* scale, const GSVector2i& size) override;

	/// Called by the texture cache to know for certain whether there is a channel shuffle.
	bool TestChannelShuffle(GSTextureCache::Target* src);

	/// Returns true if the Frame and TEX0 are sharing channels
	bool ChannelsSharedTEX0FRAME();

	/// Returns true if the specified texture address matches the frame or Z buffer.
	bool IsTBPFrameOrZ(u32 tbp, bool frame_only = false);

	/// Returns true if the draws appear to be a manual deswizzle.
	void HandleManualDeswizzle();

	/// Offsets the current draw, used for RT-in-RT. Offsets are relative to the *current* FBP, not the new FBP.
	void OffsetDraw(s32 fbp_offset, s32 zbp_offset, s32 xoffset, s32 yoffset);

	/// Replaces vertices with the specified fullscreen quad.
	void ReplaceVerticesWithSprite(const GSVector4i& unscaled_rect, const GSVector4i& unscaled_uv_rect,
		const GSVector2i& unscaled_size, const GSVector4i& scissor);
	void ReplaceVerticesWithSprite(const GSVector4i& unscaled_rect, const GSVector2i& unscaled_size);

	/// Starts a HLE'ed hardware draw, which can be further customized by the caller.
	GSHWDrawConfig& BeginHLEHardwareDraw(
		GSTexture* rt, GSTexture* ds, float rt_scale, GSTexture* tex, float tex_scale, const GSVector4i& unscaled_rect);

	/// Submits a previously set up HLE hardware draw, copying any textures as needed if there's hazards.
	void EndHLEHardwareDraw(bool force_copy_on_hazard = false);

	/// Compute the drawlist (if not already present) and bounding boxes for the current draw.
	std::size_t ComputeDrawlistGetSize(float scale);

	/// Does the current draw allow using AA1 coverage (if AA1 is enabled).
	bool IsCoverageAlphaSupported() override;
};
