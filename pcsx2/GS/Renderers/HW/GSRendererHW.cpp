// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#include "GS/ForjaClearOnce.h"
#include "GS/Renderers/HW/GSRendererHW.h"
#include "GS/Renderers/HW/GSHwHack.h" // 330 in the app: OI_DBZBTGames (ForjaRepSpecial)
#include "GS/Renderers/HW/GSTextureReplacements.h"
#include "GS/GSGL.h"
#include "GS/GSPerfMon.h"
#include "ps4/core/GSProfilePS4.h"
#include "ForjaGsPares.h" // 579 in the app: "Material y luz en un dibujo"'s counters
#include "ForjaGsPhase.h" // compilation 110
#include "ForjaGsRepeat.h" // 322 in the app (test version)
#include "GS/GSUtil.h"
#include "Host.h"
#include "common/Console.h"
#include "common/BitUtils.h"
#include "common/StringUtil.h"
#include <bit>
#include <unistd.h>
#include <atomic>
#include <cstring>
#include "ForjaGsRules.h"
#include "ForjaParejo.h" // 569 in the app
// PS5 port (vk-285-107): this file's printf/fflush(stdout) go to the deferred log (OrbisDeferredLog.h), which the
// ticker thread writes out: the [gsout] line's printf+fflush every 200 frames left the GS thread asleep ~33 ms in a
// write now and then (vk-285-106's [vsslow], the "output" phase).
#include "OrbisDeferredLog.h"
#define printf OrbisDeferredPrintf
#define fflush OrbisDeferredFlush

#if defined(PCSX2_PS4)
// Forja SX2 (compilation 128): why the draws were split (GSState.cpp, GS thread only); printed with the GS groups line.
extern u32 g_forja_split_regs[32], g_forja_split_reasons[16], g_forja_split_count;
extern std::atomic<int> g_forja_gs_franjas; // GSState.cpp (349 in the app, test version, "Franjas juntas")
extern std::atomic<int> g_forja_gs_ab_mix; // GSState.cpp (393 in the app, test version, "Pares de dos formatos")
extern u32 g_forja_franjas_n[3];
// Compilation 138: "Tramos de paleta" (GSState.cpp, GS thread only).
extern u32 g_forja_pal_cuts, g_forja_pal_join_cuts, g_forja_pal_blocked[6], g_forja_pal_runs[5];
extern u64 g_forja_pal_draws, g_forja_pal_saved, g_forja_pal_saved16;
#endif

using PS_ATST  = GSShader::PS_ATST;
using PS_AFAIL = GSShader::PS_AFAIL;

std::atomic<bool> g_forja_movie_smooth{false}; // 560 in the app (ps4/vm/main.cpp, UpdateVideoMode)

GSRendererHW::GSRendererHW()
	: GSRenderer()
{
	MULTI_ISA_SELECT(GSRendererHWPopulateFunctions)(*this);
	m_mipmap = GSConfig.HWMipmap;
	SetTCOffset();

	pxAssert(!g_texture_cache);
	g_texture_cache = std::make_unique<GSTextureCache>();
	GSTextureReplacements::Initialize();

	// Hope nothing requires too many draw calls.
	m_drawlist.reserve(2048);

	memset(static_cast<void*>(&m_conf), 0, sizeof(m_conf));

	ResetStates();

#if defined(PCSX2_PS4)
	// 330 in the app, "Dibujo repetido" (ForjaGsRepeat.h): a game starts with nothing kept, and a difference found in another game does
	// not count against this one.
	g_forja_rep_off = false;
	g_forja_rep_kept_now = 0;
	g_forja_rep_first_diff = -1;
	std::memset(g_forja_rep_diff_bytes, 0, sizeof(g_forja_rep_diff_bytes));
#endif
}

void GSRendererHW::SetTCOffset()
{
	m_userhacks_tcoffset_x = std::max<s32>(GSConfig.UserHacks_TCOffsetX, 0) / -1000.0f;
	m_userhacks_tcoffset_y = std::max<s32>(GSConfig.UserHacks_TCOffsetY, 0) / -1000.0f;
	m_userhacks_tcoffset = m_userhacks_tcoffset_x < 0.0f || m_userhacks_tcoffset_y < 0.0f;
}

GSRendererHW::~GSRendererHW()
{
	g_texture_cache.reset();
}

void GSRendererHW::Destroy()
{
	g_texture_cache->RemoveAll(true, true, true);
	GSRenderer::Destroy();
}

void GSRendererHW::PurgeTextureCache(bool sources, bool targets, bool hash_cache)
{
	g_texture_cache->RemoveAll(sources, targets, hash_cache);
}

void GSRendererHW::ReadbackTextureCache()
{
	g_texture_cache->ReadbackAll();
}

GSTexture* GSRendererHW::LookupPaletteSource(u32 CBP, u32 CPSM, u32 CBW, GSVector2i& offset, float* scale, const GSVector2i& size)
{
	return g_texture_cache->LookupPaletteSource(CBP, CPSM, CBW, offset, scale, size);
}

bool GSRendererHW::CanUpscale()
{
	return GSConfig.UpscaleMultiplier != 1.0f;
}

float GSRendererHW::GetUpscaleMultiplier()
{
	return GSConfig.UpscaleMultiplier;
}

void GSRendererHW::Reset(bool hardware_reset)
{
	// Read back on CSR Reset, conditional downloading on render swap etc handled elsewhere.
	if (!hardware_reset)
		g_texture_cache->ReadbackAll();

	g_texture_cache->RemoveAll(true, true, true);

	GSRenderer::Reset(hardware_reset);
}

void GSRendererHW::UpdateSettings(const Pcsx2Config::GSOptions& old_config)
{
	GSRenderer::UpdateSettings(old_config);
	m_mipmap = GSConfig.HWMipmap;
	SetTCOffset();
#if defined(PCSX2_PS4)
	// 330 in the app, "Dibujo repetido": the kept configurations were chosen with the old settings (the blending accuracy, the
	// anisotropy, the half pixel offset ... change without emptying the texture cache).
	GSTextureCache::ForjaRepBump(ForjaGsRepeat::BumpConfig);
	ForjaRepForget();
#endif
}

#if defined(PCSX2_PS4)
// 575 in the app, "Texturas por contenido" ([Forja] GSTexturasPorContenido, by ps4/vm/main.cpp). PCSX2's list keeps some games in "Partial": a
// texture the game uploads again is hashed level by level, decoded and uploaded again, though it's the same as the frame before (Battlefield 2
// brings its own from the RAM in every frame). "Full", what the other games run with, finds it by its content. Between two frames; if they take
// too much memory, or most of them are new, it goes back to "Partial" and stays there.
std::atomic<int> g_forja_gs_full{0};
bool g_forja_gs_full_mine = false; // the GS thread's: it's this that put "Full" (GSUpdateConfig keeps it when the settings come again)
static void ForjaFullTextures()
{
	constexpr u32 kFrames = 300, kMostMB = 256;
	static u32 s_frames = 0, s_bad = 0;
	static u64 s_lookups = 0, s_misses = 0;
	const int want = g_forja_gs_full.load(std::memory_order_relaxed);
	const auto change = [](TexturePreloadingLevel to) {
		g_texture_cache->RemoveAll(true, false, true);
		g_gs_device->PurgePool();
		GSConfig.TexturePreloading = to;
	};
	if (want != 1)
	{
		if (g_forja_gs_full_mine && GSConfig.TexturePreloading == TexturePreloadingLevel::Full)
			change(TexturePreloadingLevel::Partial);
		g_forja_gs_full_mine = false;
		return;
	}
	if (GSConfig.TexturePreloading == TexturePreloadingLevel::Partial)
	{
		change(TexturePreloadingLevel::Full);
		g_forja_gs_full_mine = true;
		s_frames = s_bad = 0;
		s_lookups = g_orbis_tcstat.hc_lookup;
		s_misses = g_orbis_tcstat.hc_miss;
		return;
	}
	if (!g_forja_gs_full_mine || ++s_frames < kFrames)
		return;
	const u64 lookups = g_orbis_tcstat.hc_lookup - s_lookups, misses = g_orbis_tcstat.hc_miss - s_misses;
	const u32 mb = static_cast<u32>(g_texture_cache->GetHashCacheMemoryUsage() >> 20);
	s_bad = misses * 2 > lookups && misses > kFrames * 8 ? s_bad + 1 : 0;
	printf("[texturas] por contenido (575): %llu buscadas, %llu nuevas en %u cuadros; %u MB%s\n", static_cast<unsigned long long>(lookups),
		static_cast<unsigned long long>(misses), s_frames, mb, mb > kMostMB || s_bad >= 3 ? ": vuelve a como estaba" : "");
	fflush(stdout);
	s_frames = 0;
	s_lookups = g_orbis_tcstat.hc_lookup;
	s_misses = g_orbis_tcstat.hc_miss;
	if (mb > kMostMB || s_bad >= 3)
		g_forja_gs_full.store(2, std::memory_order_relaxed);
}
#endif

void GSRendererHW::VSync(u32 field, bool registers_written, bool idle_frame)
{
	if (GSConfig.LoadTextureReplacements)
		GSTextureReplacements::ProcessAsyncLoadedTextures();

	if (!idle_frame)
	{
		// If it did draws very recently, we should keep the recent stuff in case it hasn't been preloaded/used yet.
		// Rocky Legend does this with the main menu FMV's.
		if ((s_n - s_last_transfer_draw_n) < 5)
		{
			for (auto iter = m_draw_transfers.rbegin(); iter != m_draw_transfers.rend(); iter++)
			{
				if ((s_n - iter->draw) > 50)
				{
					m_draw_transfers.erase(m_draw_transfers.begin(), std::next(iter).base());
					break;
				}
			}
		}
		else if (m_draw_transfers.size() > 2) // 560 in the app, PCSX2's PR 15265: up to two, a movie's pictures (Dynasty Warriors)
		{
			m_draw_transfers.clear();
		}

		g_texture_cache->IncAge();
	}
	else
	{
		// Don't age the texture cache when no draws or EE writes have occurred.
		// Xenosaga needs its targets kept around while it's loading, because it uses them for a fade transition.
		GL_INS("HW: No draws or transfers, not aging TC");
	}

#if defined(PCSX2_PS4)
	ForjaFullTextures();
#endif
	if (g_texture_cache->GetHashCacheMemoryUsage() > 1024 * 1024 * 1024)
	{
		Host::AddKeyedOSDMessage("HashCacheOverflow",
			fmt::format(TRANSLATE_FS("GS", "Hash cache has used {:.2f} MB of VRAM, disabling."),
				static_cast<float>(g_texture_cache->GetHashCacheMemoryUsage()) / 1048576.0f),
			Host::OSD_ERROR_DURATION);
		g_texture_cache->RemoveAll(true, false, true);
		g_gs_device->PurgePool();
		GSConfig.TexturePreloading = TexturePreloadingLevel::Partial;
#if defined(PCSX2_PS4)
		int full = 1;
		g_forja_gs_full.compare_exchange_strong(full, 2, std::memory_order_relaxed); // or the next frame would ask for it again
#endif
	}

	m_skip = 0;
	m_skip_offset = 0;

	GSRenderer::VSync(field, registers_written, idle_frame);
}

GSTexture* GSRendererHW::GetOutput(int i, float& scale, int& y_offset)
{
	int index = i >= 0 ? i : 1;

	GSPCRTCRegs::PCRTCDisplay& curFramebuffer = PCRTCDisplays.PCRTCDisplays[index];
	const GSVector2i framebufferSize(PCRTCDisplays.GetFramebufferSize(i));

	// Try to avoid broken/incomplete setups which are probably ignored on console, but can cause us problems.
	if (curFramebuffer.framebufferRect.rempty() || curFramebuffer.FBW == 0 || framebufferSize.x < 0 || framebufferSize.y < 0)
		return nullptr;

	PCRTCDisplays.RemoveFramebufferOffset(i);
	// TRACE(_T("[%d] GetOutput %d %05x (%d)\n"), (int)m_perfmon.GetFrame(), i, (int)TEX0.TBP0, (int)TEX0.PSM);

	GSTexture* t = nullptr;

	GIFRegTEX0 TEX0 = {};
	TEX0.TBP0 = curFramebuffer.Block();
	TEX0.TBW = curFramebuffer.FBW;
	TEX0.PSM = curFramebuffer.PSM;

	GSTextureCache::Target* rt = g_texture_cache->LookupDisplayTarget(TEX0, framebufferSize, GetTextureScaleFactor(), false);
	{
		static unsigned long long orbis_go = 0;
		unsigned long long n = orbis_go++;
		if (n < 4 || (n % 200) == 0)
		{
			printf("[gsout] #%llu i=%d block=%05x fbw=%u psm=%u size=%dx%d rt=%p tex=%p\n", n, i,
				(unsigned)TEX0.TBP0, (unsigned)TEX0.TBW, (unsigned)TEX0.PSM,
				framebufferSize.x, framebufferSize.y, (void*)rt, rt ? (void*)rt->m_texture : nullptr);
			fflush(stdout);
		}
	}
	if (rt)
	{
		const u32 bp_adj = (TEX0.TBP0 < rt->m_TEX0.TBP0 && rt->UnwrappedEndBlock() > GS_MAX_BLOCKS) ? (TEX0.TBP0 + GS_MAX_BLOCKS) : TEX0.TBP0;
		rt->Update();
		t = rt->m_texture;
		scale = rt->m_scale;

		const int delta = bp_adj - rt->m_TEX0.TBP0;
		if (delta > 0 && curFramebuffer.FBW != 0)
		{
			const int pages = delta >> 5u;
			int y_pages = pages / curFramebuffer.FBW;
			y_offset = y_pages * GSLocalMemory::m_psm[curFramebuffer.PSM].pgs.y;
			GL_CACHE("HW: Frame y offset %d pixels, unit %d", y_offset, i);
		}

		if (GSConfig.SaveFrame && GSConfig.ShouldDump(s_n, g_perfmon.GetFrame()))
		{
			t->Save(GetDrawDumpPath("%05lld_f%05lld_fr%d_%05x_%s.bmp", s_n, g_perfmon.GetFrame(), i, static_cast<int>(TEX0.TBP0), GSUtil::GetPSMName(TEX0.PSM)));
		}
	}

	return t;
}

GSTexture* GSRendererHW::GetFeedbackOutput(float& scale)
{
	const int index = m_regs->EXTBUF.FBIN & 1;
	const GSVector2i fb_size(PCRTCDisplays.GetFramebufferSize(index));

	GIFRegTEX0 TEX0 = {};
	TEX0.TBP0 = m_regs->EXTBUF.EXBP;
	TEX0.TBW = m_regs->EXTBUF.EXBW;
	TEX0.PSM = PCRTCDisplays.PCRTCDisplays[index].PSM;

	GSTextureCache::Target* rt = g_texture_cache->LookupDisplayTarget(TEX0, fb_size, GetTextureScaleFactor(), true);
	if (!rt)
		return nullptr;

	rt->Update();
	GSTexture* t = rt->m_texture;
	scale = rt->m_scale;

	if (GSConfig.SaveFrame && GSConfig.ShouldDump(s_n, g_perfmon.GetFrame()))
		t->Save(GetDrawDumpPath("%05lld_f%05lld_fr%d_%05x_%s.bmp", s_n, g_perfmon.GetFrame(), 3, static_cast<int>(TEX0.TBP0), GSUtil::GetPSMName(TEX0.PSM)));

	return t;
}

void GSRendererHW::Lines2Sprites()
{
	pxAssert(m_vt.m_primclass == GS_SPRITE_CLASS);

	// each sprite converted to quad needs twice the space

	while (m_vertex->tail * 2 > m_max_vertex_count)
	{
		GrowVertexBuffer();
	}

	// assume vertices are tightly packed and sequentially indexed (it should be the case)
	const bool predivide_q = PRIM->TME && !PRIM->FST && m_vt.m_accurate_stq;

	if (m_vertex->next >= 2)
	{
		const u32 count = m_vertex->next;

		int i = static_cast<int>(count) * 2 - 4;
		GSVertex* s = &m_vertex->buff[count - 2];
		GSVertex* q = &m_vertex->buff[count * 2 - 4];
		u16* RESTRICT index = &m_index->buff[count * 3 - 6];

		// Sprites are flat shaded, so the provoking vertex doesn't matter here.
		constexpr GSVector4i indices = GSVector4i::cxpr16(0, 1, 2, 1, 2, 3, 0, 0);

		for (; i >= 0; i -= 4, s -= 2, q -= 4, index -= 6)
		{
			GSVertex v0 = s[0];
			GSVertex v1 = s[1];

			v0.RGBAQ = v1.RGBAQ;
			v0.XYZ.Z = v1.XYZ.Z;
			v0.FOG = v1.FOG;

			if (predivide_q)
			{
				const GSVector4 st0 = GSVector4::loadl(&v0.ST.U64);
				const GSVector4 st1 = GSVector4::loadl(&v1.ST.U64);
				const GSVector4 Q = GSVector4(v1.RGBAQ.Q, v1.RGBAQ.Q, v1.RGBAQ.Q, v1.RGBAQ.Q);
				const GSVector4 st = st0.upld(st1) / Q;

				GSVector4::storel(&v0.ST.U64, st);
				GSVector4::storeh(&v1.ST.U64, st);

				v0.RGBAQ.Q = 1.0f;
				v1.RGBAQ.Q = 1.0f;
			}

			q[0] = v0;
			q[3] = v1;

			// swap x, s, u

			const u16 x = v0.XYZ.X;
			v0.XYZ.X = v1.XYZ.X;
			v1.XYZ.X = x;

			const float v0_st_s = v0.ST.S;
			v0.ST.S = v1.ST.S;
			v1.ST.S = v0_st_s;

			const u16 u = v0.U;
			v0.U = v1.U;
			v1.U = u;

			q[1] = v0;
			q[2] = v1;

			const GSVector4i this_indices = GSVector4i::broadcast16(i).add16(indices);
			const int high = this_indices.extract32<2>();
			GSVector4i::storel(index, this_indices);
			std::memcpy(&index[4], &high, sizeof(high));
		}

		m_vertex->head = m_vertex->tail = m_vertex->next = count * 2;
		m_index->tail = count * 3;
	}
}

void GSRendererHW::ExpandLineIndices()
{
	GSIndexBuff& idx_buff = *m_index;
	const u32 process_count = (idx_buff.tail + 7) / 8 * 8;
	constexpr u32 expansion_factor = 3;
	idx_buff.tail *= expansion_factor;
	GSVector4i* end = reinterpret_cast<GSVector4i*>(idx_buff.buff);
	GSVector4i* read = reinterpret_cast<GSVector4i*>(idx_buff.buff + process_count);
	GSVector4i* write = reinterpret_cast<GSVector4i*>(idx_buff.buff + process_count * expansion_factor);

	constexpr GSVector4i mask0 = GSVector4i::cxpr8(0, 1, 0, 1, 2, 3, 0, 1, 2, 3, 2, 3, 4, 5, 4, 5);
	constexpr GSVector4i mask1 = GSVector4i::cxpr8(6, 7, 4, 5, 6, 7, 6, 7, 8, 9, 8, 9, 10, 11, 8, 9);
	constexpr GSVector4i mask2 = GSVector4i::cxpr8(10, 11, 10, 11, 12, 13, 12, 13, 14, 15, 12, 13, 14, 15, 14, 15);

	constexpr GSVector4i low0 = GSVector4i::cxpr16(0, 1, 2, 1, 2, 3, 0, 1);
	constexpr GSVector4i low1 = GSVector4i::cxpr16(2, 1, 2, 3, 0, 1, 2, 1);
	constexpr GSVector4i low2 = GSVector4i::cxpr16(2, 3, 0, 1, 2, 1, 2, 3);

	while (read > end)
	{
		read -= 1;
		write -= expansion_factor;

		const GSVector4i in = read->sll16<2>();
		write[0] = in.shuffle8(mask0) | low0;
		write[1] = in.shuffle8(mask1) | low1;
		write[2] = in.shuffle8(mask2) | low2;
	}
}

template<u32 primclass, bool fst>
GSRendererHW::TextureShuffleInfo GSRendererHW::DetectTextureShuffleImpl()
{
	static_assert(primclass == GS_SPRITE_CLASS || primclass == GS_TRIANGLE_CLASS);

	const GIFRegFRAME& frame = m_context->FRAME;
	const GIFRegTEX0& tex0 = m_context->TEX0;
	const GIFRegCLAMP& clamp = m_context->CLAMP;
	const GSLocalMemory::psm_t& frame_psm = GSLocalMemory::m_psm[frame.PSM];
	const GSLocalMemory::psm_t& tex_psm = GSLocalMemory::m_psm[tex0.PSM];
	const GSVertex* RESTRICT verts = m_vertex->buff;
	const u16* RESTRICT index = m_index->buff;
	constexpr u32 verts_per_quad = primclass == GS_SPRITE_CLASS ? 2 : 6;
	const u32 num_quads = m_index->tail / verts_per_quad;

	// Early exit if not texture mapping, not enough vertices to form a quad,
	// or the RT is not a 16 bit format.
	if (!PRIM->TME ||
		(primclass == GS_SPRITE_CLASS && m_index->tail < 2) ||
		(primclass == GS_TRIANGLE_CLASS && m_index->tail < 6) ||
		(m_index->tail % verts_per_quad != 0) ||
		(frame_psm.bpp != 16))
	{
		return { TextureShuffleType::None, TextureShuffleChannels_None };
	}

	const auto GetQuadXYUV = [&](u32 i, GSVector4i& xyout, GSVector4i& uvout) {
		GSVertex v0, v1;
		if (!GetQuadCorners(verts, index + verts_per_quad * i, v0, v1))
			return false;

		GSVector4 xy, uv;
		GetQuadBBoxWindow(v0, v1, xy, uv);

		GetQuadRasterizedPoints(xy, uv);

		const GSVector4i exclusive(0, 0, 1, 1);
		xyout = GSVector4i(xy) + exclusive;

		// Swap order UV coords so that they are top-left and bottom-right before applying
		// exclusive bias, and then swap back.
		const int uvswap = (uv.xyxy() > uv.zwzw()).mask();
		uvout = GSVector4i(uv.floor());
		uvout = uvout.xyxy().runion(uvout.zwzw()) + exclusive;
		if (uvswap & 1)
			uvout = uvout.zyxw();
		if (uvswap & 2)
			uvout = uvout.xwzy();
		
		return true;
	};

	const auto Is8PixelReversal = [](const GSVector4i& xy, const GSVector4i& uv) {
		const int x_pixels = xy.width();
		return x_pixels == 8 && (xy.xxzz() == uv.zzxx()).alltrue();
	};

	GL_PUSH("HW: Texture shuffle detection");

	int first_quad = 0;

	GSVector4i xy;
	GSVector4i uv;
	if (!GetQuadXYUV(first_quad, xy, uv))
		return { TextureShuffleType::None, TextureShuffleChannels_None };

	// In some cases the first quad doesn't do any other than reversing the
	// pixels in a single columns, so ignore such a quad.
	if (Is8PixelReversal(xy, uv))
	{
		if (!GetQuadXYUV(++first_quad, xy, uv))
			return { TextureShuffleType::None, TextureShuffleChannels_None };
	}

	GL_INS("Detecting based on quad: pos={%d, %d, %d, %d}, tex={%d, %d, %d, %d}",
		xy.x, xy.y, xy.z, xy.w, uv.x, uv.y, uv.z, uv.w);

	const int x_pixels = xy.width();
	const int y_pixels = xy.height();
	const int u_pixels = std::abs(uv.width());
	const int v_pixels = std::abs(uv.height());

	const int x_u_offset = std::abs(xy.x - uv.x) % 16;

	// Handle the two pixel Powerdrome shuffle as a one-off, since
	// it doesn't fit nicely into the other detection.
	const bool two_pixel = x_pixels == 2 && y_pixels == 2 && u_pixels == 1 && v_pixels == 1 &&
	                       tex_psm.bpp == 16 && frame_psm.bpp == 16 && num_quads == 1;

	if (x_pixels != u_pixels && !two_pixel)
	{
		GL_INS("Not a shuffle (X pixels != U pixels)");
		return { TextureShuffleType::None, TextureShuffleChannels_None };
	}

	if ((x_pixels % 8) != 0 && !two_pixel)
	{
		GL_INS("Not a shuffle (X width not multiple of 8)");
		return { TextureShuffleType::None, TextureShuffleChannels_None };
	}

	const auto CheckSwizzleShuffle = [&]() {
		// All the quads must be 8 x 8 pixels.
		if (!(x_pixels == 8 && y_pixels == 8 && u_pixels == 8 && v_pixels == 8))
			return false;

		// Position and texture coords must be moving in opposite axes to swizzle.
		GSVector4i xy_1(GSVector4i::zero()), uv_1(GSVector4i::zero());
		if (!GetQuadXYUV(first_quad + 1, xy_1, uv_1))
			return false;

		const GSVector4i dxy = (xy_1.xyxy() - xy.xyxy()).abs32();
		const GSVector4i duv = (uv_1.xyxy() - uv.xyxy()).abs32();

		return (dxy == duv.yxyx()).alltrue();
	};

	const auto CheckQuadOffsetXU = [&](
		int offset, const GSVector4i& xy0, const GSVector4i& uv0,
		const GSVector4i& xy1, const GSVector4i& uv1) {
			// Check whether the two quads are offset by the given number of pixels. 
			return
				((std::abs(xy1.x - xy0.z) == offset) && (std::abs(uv1.x - uv0.z) == offset)) ||
				((std::abs(xy0.x - xy1.z) == offset) && (std::abs(uv0.x - uv1.z) == offset));
	};

	// Checks that the next quad is offset by the specified pixels.
	const auto CheckNextQuadOffsetXU = [&](int offset) {
		GSVector4i xy_1(GSVector4i::zero()), uv_1(GSVector4i::zero());
		if (!GetQuadXYUV(first_quad + 1, xy_1, uv_1))
			return false;

		// Check both left-to-right and right-to-left ordering.
		return CheckQuadOffsetXU(offset, xy, uv, xy_1, uv_1);
	};

	// Checks that the next quad is offset by the specified pixels.
	const auto CheckGappedSwizzleShuffle = [&]() {
		if (!CheckSwizzleShuffle())
			return false;

		GSVector4i xy_1(GSVector4i::zero()), uv_1(GSVector4i::zero()), xy_2(GSVector4i::zero()), uv_2(GSVector4i::zero());
		if (!GetQuadXYUV(first_quad + 1, xy_1, uv_1))
			return false;
		if (!GetQuadXYUV(first_quad + 2, xy_2, uv_2))
			return false;

		// The third quad should be offset 16 pixels vertically from the second.
		return xy_2.y - xy_1.w == 16;
	};

	// Bitmask with lower bits all ones.
	const auto HasLowerOnes = [](int x) { return x != 0 && (x & (x + 1)) == 0; };

	const auto RegionRepeatClears8 = [&]() {
		return !(clamp.MINU & 8) && HasLowerOnes(clamp.MINU | 8);
	};

	const auto RegionRepeatSets8 = [&]() {
		return clamp.MAXU == 8;
	};

	const auto CheckRegionRepeat8 = [&]() {
		// Region repeat mode for selecting specific columns by manipulating bit 3.
		return (clamp.WMS == CLAMP_REGION_REPEAT) && (RegionRepeatClears8() || RegionRepeatSets8());
	};

	const auto CheckRegionRepeat16 = [&]() {
		// Region repeat mode for selecting specific columns by manipulating bit 4.
		return (clamp.WMS == CLAMP_REGION_REPEAT) && clamp.MINU == 0xF && ((clamp.MAXU & 0xF) == 0);
	};

	// Heuristics to determine the type of texture shuffle.
	TextureShuffleType shuffle_type = TextureShuffleType::None;
	if (tex_psm.bpp == 32)
	{
		// 32 bit source format.

		// C32 -> C16 shuffle: usually copying B to A since that cannot be done with a C16 -> C16 shuffle.
		if (CheckSwizzleShuffle() && frame.FBMSK == 0xFFFF)
		{
			shuffle_type = TextureShuffleType::SwizzleTex32;
			GL_INS("SwizzleTex32 shuffle detected.");
		}
	}
	else
	{
		// 16 bit source format.

		if (two_pixel)
		{
			// TwoPixel shuffle: copying 1 source pixel into 4 pixels. Only known to be done by Powerdrome.
			shuffle_type = TextureShuffleType::TwoPixel;
			GL_INS("TwoPixel shuffle detected.");
		}
		else if ((x_u_offset == 0) && (num_quads == 1 || CheckNextQuadOffsetXU(0) || CheckNextQuadOffsetXU(8)) &&
			HasLowerOnes(frame.FBMSK) && tex0.TBP0 != frame.Block() && IsOpaque() && !m_vt.IsRealLinear())
		{
			// Copy shuffle: simply copying the same channel instead of swapping.
			// Usually copying A so should have lower bits masked.
			shuffle_type = TextureShuffleType::Copy;
			GL_INS("Copy shuffle detected.");
		}
		else if (x_u_offset == 8 && (num_quads == 1 || CheckNextQuadOffsetXU(0) || CheckNextQuadOffsetXU(8)) &&
			clamp.WMS != CLAMP_REGION_REPEAT)
		{
			// Offset shuffle: X and U offset, usually to copy G <-> A and/or R <-> B.
			shuffle_type = TextureShuffleType::Offset;
			GL_INS("Offset shuffle detected.");
		}
		else if (CheckRegionRepeat8())
		{
			// Region repeat 8 shuffle: region repeat is used to select the channel to copy by setting/clearing bit 3.
			shuffle_type = TextureShuffleType::RegionRepeat8;
			GL_INS("RegionRepeat8 shuffle detected: UMSK=%x UFIX=%x", clamp.MINU, clamp.MAXU);
		}
		else if (CheckRegionRepeat16() && x_pixels == 16 && clamp.MAXU == xy.x && num_quads == 1)
		{
			// RegionRepeat16 shuffle: region repeat is used to select the channel to copy by setting/clearing bit 4.
			shuffle_type = TextureShuffleType::RegionRepeat16;
			GL_INS("RegionRepeat16 shuffle detected: UMSK=%x UFIX=%x", clamp.MINU, clamp.MAXU);
		}
		else if ((x_u_offset == 0) && (x_pixels == 16) && (u_pixels == 16) &&
			(xy.x < xy.z) != (uv.x < uv.z))
		{
			// Reverse shuffle: order of X and U is reversed so it effectively swaps R <-> B
			// and/or G <-> A depending on the mask.
			shuffle_type = TextureShuffleType::Reverse;
			GL_INS("Reverse shuffle detected.");
		}
		else if (CheckGappedSwizzleShuffle())
		{
			// Gapped swizzle: swizzle but with missing rows in between.
			// Currently handled with a CRC hack for NFS Undercover.
			shuffle_type = TextureShuffleType::GappedSwizzle;
			GL_INS("GappedSwizzle shuffle detected (NFS Undercover).");
		}
		else if (CheckSwizzleShuffle())
		{
			// Swizzles shuffle: swizzles between different formats.
			shuffle_type = TextureShuffleType::Swizzle;
			GL_INS("Swizzle shuffle detected.");
		}
	}

	if (shuffle_type == TextureShuffleType::None)
	{
		GL_INS("No shuffle (none passed detection).");
		return { shuffle_type, TextureShuffleChannels_None };
	}

	const u32 fbmsk16 = GetEffectiveTextureShuffleFbmsk();
	const u32 rb_mask = (((fbmsk16 >> 0) & 0xFF) == 0xFF) ? 0 : 0xFFFFFF;
	const u32 ga_mask = (((fbmsk16 >> 8) & 0xFF) == 0xFF) ? 0 : 0xFFFFFF;

	u32 r_mask = rb_mask;
	u32 g_mask = ga_mask;
	u32 b_mask = rb_mask;
	u32 a_mask = ga_mask;

	// For 8 pixel wide strips, we will be writing to only R, G or B, A.
	if (x_pixels <= 8)
	{
		const int x_offset = std::abs(xy.x) % 16;
		if (x_offset == 0)
		{
			b_mask = 0;
			a_mask = 0;
			GL_INS("Small width (dX = 8): writing to only R, G.");
		}
		else if (x_offset == 8)
		{
			r_mask = 0;
			g_mask = 0;
			GL_INS("Small width (dX = 8): writing to only B, A.");
		}
		else
		{
			pxFail("Impossible.");
		}
	}

	// Indicates that the group with R, G is being swapped with the group B, A.
	const bool swap_columns = x_u_offset != 0 || shuffle_type == TextureShuffleType::Reverse;

	// Determine bitmask of the channels being shuffled.
	u32 shuffle_channels = 0;
	
	switch (shuffle_type)
	{
		case TextureShuffleType::TwoPixel:
		case TextureShuffleType::Copy:
		case TextureShuffleType::Offset:
		case TextureShuffleType::Reverse:
		case TextureShuffleType::GappedSwizzle:
		case TextureShuffleType::Swizzle:
		case TextureShuffleType::RegionRepeat16:
		{
			if (swap_columns)
			{
				shuffle_channels |= TextureShuffleChannels_RedToBlue & b_mask;
				shuffle_channels |= TextureShuffleChannels_BlueToRed & r_mask;
				shuffle_channels |= TextureShuffleChannels_GreenToAlpha & a_mask;
				shuffle_channels |= TextureShuffleChannels_AlphaToGreen & g_mask;
			}
			else
			{
				shuffle_channels |= TextureShuffleChannels_RedCopy & r_mask;
				shuffle_channels |= TextureShuffleChannels_BlueCopy & b_mask;
				shuffle_channels |= TextureShuffleChannels_GreenCopy & g_mask;
				shuffle_channels |= TextureShuffleChannels_AlphaCopy & a_mask;
			}
		}
		break;

		case TextureShuffleType::RegionRepeat8:
		{
			if (RegionRepeatClears8())
			{
				// Only reading from R, G.
				shuffle_channels |= TextureShuffleChannels_RedCopy & r_mask;
				shuffle_channels |= TextureShuffleChannels_RedToBlue & b_mask;
				shuffle_channels |= TextureShuffleChannels_GreenCopy & g_mask;
				shuffle_channels |= TextureShuffleChannels_GreenToAlpha & a_mask;
			}
			else if (RegionRepeatSets8())
			{
				// Only reading from B, A.
				shuffle_channels |= TextureShuffleChannels_BlueCopy & r_mask;
				shuffle_channels |= TextureShuffleChannels_BlueToRed & b_mask;
				shuffle_channels |= TextureShuffleChannels_AlphaCopy & g_mask;
				shuffle_channels |= TextureShuffleChannels_AlphaToGreen & a_mask;
			}
		}
		break;

		case TextureShuffleType::SwizzleTex32:
		{
			shuffle_channels = TextureShuffleChannels_BlueToAlpha;
		}
		break;

		default:
			pxFail("Unhandled shuffle type.");
			break;
	}

	// Remove redundant channel copies in recursive draws.
	if (frame.Block() == tex0.TBP0)
	{
		if (shuffle_channels & TextureShuffleChannels_RedCopy)
		{
			GL_INS("Disable R -> R, recursive draw.");
			shuffle_channels &= ~TextureShuffleChannels_RedCopy;
		}
		if (shuffle_channels & TextureShuffleChannels_GreenCopy)
		{
			GL_INS("Disable G -> G, recursive draw.");
			shuffle_channels &= ~TextureShuffleChannels_GreenCopy;
		}
		if (shuffle_channels & TextureShuffleChannels_BlueCopy)
		{
			GL_INS("Disable B -> B, recursive draw.");
			shuffle_channels &= ~TextureShuffleChannels_BlueCopy;
		}
		if (shuffle_channels & TextureShuffleChannels_AlphaCopy)
		{
			GL_INS("Disable A -> A, recursive draw.");
			shuffle_channels &= ~TextureShuffleChannels_AlphaCopy;
		}
	}

	// Sometimes the game doesn't care about certain channels and draws
	// wide quads that clobber them, so disable such writes for non-recursive draws.
	const bool disable_clobber_write = frame.Block() != tex0.TBP0;

	// Determine if quads are wide enough and X, U are offset so that clobbering happens.
	const bool quad_mixes_16_pixel_groups =
		x_u_offset == 8 && x_pixels >= 16 && shuffle_type != TextureShuffleType::RegionRepeat16;

	if (disable_clobber_write && quad_mixes_16_pixel_groups)
	{
		const auto RoundPage = [](int x) { return (x + 32) & ~63; };

		const int x_page_offset = xy.x - RoundPage(xy.x);
		const int u_page_offset = uv.x - RoundPage(uv.x);

		bool r_clobber = false;
		bool g_clobber = false;
		bool b_clobber = false;
		bool a_clobber = false;

		if ((x_page_offset == 0 && u_page_offset == 8) ||
			(x_page_offset == -8 && u_page_offset == 0))
		{
			b_clobber = (shuffle_channels & TextureShuffleChannels_WriteBlue) != 0;
			a_clobber = (shuffle_channels & TextureShuffleChannels_WriteAlpha) != 0;
		}
		else if ((x_page_offset == 8 && u_page_offset == 0) ||
			(x_page_offset == 0 && u_page_offset == -8))
		{
			r_clobber = (shuffle_channels & TextureShuffleChannels_WriteRed) != 0;
			g_clobber = (shuffle_channels & TextureShuffleChannels_WriteGreen) != 0;
		}

		GL_INS("Non-recursive draw, disable writes to clobbered channels: R: %d, G: %d, B: %d, A: %d.",
			r_clobber, g_clobber, b_clobber, a_clobber);

		if (r_clobber)
			shuffle_channels &= ~TextureShuffleChannels_WriteRed;
		if (g_clobber)
			shuffle_channels &= ~TextureShuffleChannels_WriteGreen;
		if (b_clobber)
			shuffle_channels &= ~TextureShuffleChannels_WriteBlue;
		if (a_clobber)
			shuffle_channels &= ~TextureShuffleChannels_WriteAlpha;
	}

	// Log which channels are read/written.
	if (shuffle_channels & TextureShuffleChannels_RedToBlue)
		GL_INS("Color shuffle: R -> B.");
	if (shuffle_channels & TextureShuffleChannels_BlueToRed)
		GL_INS("Color shuffle: B -> R.");
	if (shuffle_channels & TextureShuffleChannels_GreenToAlpha)
		GL_INS("Color shuffle: G -> A.");
	if (shuffle_channels & TextureShuffleChannels_AlphaToGreen)
		GL_INS("Color shuffle: A -> G.");
	if (shuffle_channels & TextureShuffleChannels_RedCopy)
		GL_INS("Color shuffle: R -> R.");
	if (shuffle_channels & TextureShuffleChannels_GreenCopy)
		GL_INS("Color shuffle: G -> G.");
	if (shuffle_channels & TextureShuffleChannels_BlueCopy)
		GL_INS("Color shuffle: B -> B.");
	if (shuffle_channels & TextureShuffleChannels_AlphaCopy)
		GL_INS("Color shuffle: A -> A.");
	if (shuffle_channels & TextureShuffleChannels_BlueToAlpha)
		GL_INS("Color shuffle: B -> A.");

	return { shuffle_type, static_cast<TextureShuffleChannels>(shuffle_channels) };
}

void GSRendererHW::DetectTextureShuffle()
{
	if (m_vt.m_primclass == GS_SPRITE_CLASS)
	{
		if (PRIM->FST)
			m_texture_shuffle = DetectTextureShuffleImpl<GS_SPRITE_CLASS, true>();
		else
			m_texture_shuffle = DetectTextureShuffleImpl<GS_SPRITE_CLASS, false>();
	}
	else if (m_vt.m_primclass == GS_TRIANGLE_CLASS)
	{
		if (PRIM->FST)
			m_texture_shuffle = DetectTextureShuffleImpl<GS_TRIANGLE_CLASS, true>();
		else
			m_texture_shuffle = DetectTextureShuffleImpl<GS_TRIANGLE_CLASS, false>();
	}
	else
	{
		m_texture_shuffle = TextureShuffleInfo();
	}
}

void GSRendererHW::DetectTextureShuffleSecondPass(GSTextureCache::Target* rt, GSTextureCache::Source* tex)
{
	if (!m_process_texture || !rt)
	{
		GL_INS("HW: Texture shuffle detection (2): Not detected.");
		m_texture_shuffle.Disable();
		return;
	}

	const GSLocalMemory::psm_t& frame_psm = GSLocalMemory::m_psm[m_cached_ctx.FRAME.PSM];
	if (frame_psm.bpp != 16)
	{
		GL_INS("HW: Texture shuffle detection (2): Failed (not 16 bit RT).");
		m_texture_shuffle.Disable();
		return;
	}

	if (m_texture_shuffle)
	{
		if (tex && tex->m_32_bits_fmt)
		{
			GL_INS("HW: Texture shuffle detection (2): Passed.");
		}
		else
		{
			// Detects when the source texture is really a 16 bit texture instead of 32 bit being reinterpreted as 16 bit.
			// Make sure it's opaque and not bilinear to reduce false positives.
			const auto HasLowerOnes = [&](u32 x) { return x != 0 && (x & (x + 1)) == 0; };
			if (m_cached_ctx.TEX0.TBP0 != m_cached_ctx.FRAME.Block() &&
				rt && rt->m_32_bits_fmt == true && IsOpaque() && !m_vt.IsRealLinear() &&
				HasLowerOnes(m_cached_ctx.FRAME.FBMSK))
			{
				GL_INS("HW: Texture shuffle detection (2): Passed (real 16 bit source).");
				m_texture_shuffle.real_16_bit_source = true;
			}
			else
			{
				GL_INS("HW: Texture shuffle detection (2): Failed (not reinterpreting source as 16 bit).");
				m_texture_shuffle.Disable();
			}
		}
	}
	else
	{
		// Last ditch check for reinterpreting a 32 bit source and RT as 16 bits.
		// These "shuffles" appear to not do anything useful for games, but using the texture shuffle
		// path helps to maintain correct sizes in the texture cache. Occurs in NFS Most Wanted.
		const GSLocalMemory::psm_t& tex_psm = GSLocalMemory::m_psm[m_cached_ctx.TEX0.PSM];
		if (PRIM->TME &&
			((m_vt.m_primclass == GS_SPRITE_CLASS || m_vt.m_primclass == GS_TRIANGLE_CLASS) && TrianglesAreQuads(true)) &&
			(tex_psm.bpp == 16) && (frame_psm.bpp == 16) && rt && rt->m_32_bits_fmt && tex && tex->m_32_bits_fmt)
		{
			GL_INS("HW: Texture shuffle detection (2): Passed (HACK: reinterpreting both source/RT as 16 bit).");
			m_texture_shuffle.type = TextureShuffleType::HackShuffle;
		}
		else
		{
			GL_INS("HW: Texture shuffle detection (2): Failed.");
			m_texture_shuffle.Disable();
		}
	}
}

template<u32 primclass, bool fst>
void GSRendererHW::ConvertSpriteTextureShuffleImpl(GSTextureCache::Target* rt, GSTextureCache::Source* tex)
{
	const GSVector4i xyof = m_context->scissor.xyof.xyxy();
	const float tw = static_cast<float>(1 << m_cached_ctx.TEX0.TW);
	const float th = static_cast<float>(1 << m_cached_ctx.TEX0.TH);
	const bool bilinear = m_vt.IsRealLinear();
	
	// Copy the attributes from the provoking vertex.
	GSVertex v_default = primclass == GS_SPRITE_CLASS ? m_vertex->buff[m_index->buff[1]] :
	                                                    m_vertex->buff[m_index->buff[2]];

	const auto SetTexCoords = [&](float u, float v, GSVertex& vtx_out) {
		if constexpr (fst)
		{
			vtx_out.U = static_cast<u32>(u * 16.0f);
			vtx_out.V = static_cast<u32>(v * 16.0f);
		}
		else
		{
			vtx_out.ST.S = u / tw;
			vtx_out.ST.T = v / th;
			vtx_out.RGBAQ.Q = 1.0f;
		}
	};

	const auto SetPosCoords = [&](float x, float y, GSVertex& vtx_out) {
		vtx_out.XYZ.X = xyof.x + static_cast<u32>(x * 16.0f);
		vtx_out.XYZ.Y = xyof.y + static_cast<u32>(y * 16.0f);
	};

	const auto WriteQuad = [&](const GSVector4i& xyi, const GSVector4i& uvi, GSVertex*& vout, u16*& iout) {
		GSVector4 xy(xyi);
		GSVector4 uv(uvi);

		if (bilinear)
		{
			// Translate to texel center for bilinear.
			GL_INS("HW: Translate to texel center for bilinear.");
			uv += GSVector4(0.5f) / rt->GetScale();
		}

		if constexpr (primclass == GS_SPRITE_CLASS)
		{
			vout[0] = v_default;
			vout[1] = v_default;

			SetPosCoords(xy.x, xy.y, vout[0]);
			SetPosCoords(xy.z, xy.w, vout[1]);

			SetTexCoords(uv.x, uv.y, vout[0]);
			SetTexCoords(uv.z, uv.w, vout[1]);

			iout[0] = 0;
			iout[1] = 1;

			vout += 2;
			iout += 2;
		}
		else
		{
			vout[0] = v_default;
			vout[1] = v_default;
			vout[2] = v_default;
			vout[3] = v_default;

			SetPosCoords(xy.x, xy.y, vout[0]);
			SetPosCoords(xy.z, xy.y, vout[1]);
			SetPosCoords(xy.x, xy.w, vout[2]);
			SetPosCoords(xy.z, xy.w, vout[3]);

			SetTexCoords(uv.x, uv.y, vout[0]);
			SetTexCoords(uv.z, uv.y, vout[1]);
			SetTexCoords(uv.x, uv.w, vout[2]);
			SetTexCoords(uv.z, uv.w, vout[3]);

			iout[0] = 0;
			iout[1] = 1;
			iout[2] = 2;
			iout[3] = 1;
			iout[4] = 2;
			iout[5] = 3;

			vout += 4;
			iout += 6;
		}
	};

	// Compensates for the 8 pixel offsetting done by the shuffle to write to specific channels.
	// Some games also add small offsets to compensate for GS rounding errors with nearest.
	const auto ShiftAlignRect = [&](const GSVector4& rf) {
		GSVector4i ri;
		
		const float rf_w = rf.z - rf.x;
		if (m_texture_shuffle.type != TextureShuffleType::TwoPixel || rf_w >= 8.0f)
		{
			// Snap to nearest column.
			const GSVector4 rf_snapped = (rf / 8.0f).round<Round_NearestInt>() * 8.0f;
			ri = GSVector4i(rf_snapped);
			
			// Offset in case there is a vertical shift.
			const GSVector4 rf_offset = (rf - rf_snapped).round<Round_Truncate>();
			ri = ri.blend32<0xA>(ri + GSVector4i(rf_offset));
		}
		else
		{
			// Powerdrome two pixel shuffle: rects are only 1 or 2 pixels so use a different
			// heuristic to adjust the coords. Should not be used for other shuffles.
			ri = GSVector4i(rf.floor()) + GSVector4i(0, 0, 1, 1);
		}

		const int w = ri.width();
		if (w >= 8 && (w & 8))
		{
			ri = ri.ralign<Align_Outside>(GSVector2i(16, 1));
		}
		else if (ri.x & 8)
		{
			ri.x -= 8;
			ri.z -= 8;
		}
		else if (ri.z & 8)
		{
			ri.x += 8;
			ri.z += 8;
		}
		return ri;
	};

	m_r = ShiftAlignRect(m_vt.m_min.p.xyxy(m_vt.m_max.p));
	GSVector4i tex_r = ShiftAlignRect(m_vt.m_min.t.xyxy(m_vt.m_max.t));
	GSVector4i scissor_r = ShiftAlignRect(GSVector4(m_context->scissor.in));

	GL_PUSH("HW: Converting to single quad for texture shuffle.");
	
	GL_INS("HW: Before adjustment: pos={%d, %d, %d, %d}, tex={%d, %d, %d, %d}, scissor={%d, %d, %d, %d}",
		m_r.x ,m_r.y, m_r.z, m_r.w, tex_r.x, tex_r.y, tex_r.z, tex_r.w,
		scissor_r.x, scissor_r.y, scissor_r.z, scissor_r.w);

	// Heuristics for determining the region to use for the shuffle.
	bool half_x = true;
	bool half_y = true;
	bool half_u = true;
	bool half_v = true;

	if (m_texture_shuffle.real_16_bit_source)
	{
		GL_INS("HW: Real 16 bit source: no tex coord change.");
		half_u = false;
		half_v = false;
	}

	if (m_split_texture_shuffle_pages > 0 ||
		m_texture_shuffle.type == TextureShuffleType::TwoPixel ||
		m_texture_shuffle.type == TextureShuffleType::HackShuffle)
	{
		GL_INS("HW: Split shuffle/TwoPixel/HackShuffle: no pos or tex coord change.");
		half_x = false;
		half_y = false;
		half_u = false;
		half_v = false;
	}
	else if (m_texture_shuffle.type == TextureShuffleType::GappedSwizzle)
	{
		// Currently, this shuffle is done with the NFS CRC hack.
		// It is a split texture shuffle, but the draws are skipped with the hack instead of
		// being combined in the usual way, so we need to adjust the draw rect here.
		GL_INS("HW: GappedSwizzle (NFS Undercover): rewriting rects to use full area.");

		half_x = false;
		half_y = false;
		half_u = false;
		half_v = false;

		m_r = rt->GetUnscaledRect();
		tex_r = tex->GetUnscaledRect();
		scissor_r = m_r;
	}
	else if (m_texture_shuffle.type == TextureShuffleType::Swizzle ||
	    m_texture_shuffle.type == TextureShuffleType::SwizzleTex32)
	{
		GL_INS("HW: Swizzle/SwizzleTex32: no tex coord change.");

		if (m_cached_ctx.FRAME.FBW == rt->m_TEX0.TBW * 2)
		{
			half_y = false;
		}
		else
		{
			half_x = false;
		}

		half_u = false;
		half_v = false;
	}
	else if (m_cached_ctx.TEX0.TBP0 != m_cached_ctx.FRAME.Block())
	{
		// Handle non-recursive draws.
		// No super source of truth here, since the width can get batted around, the valid is probably our best bet.
		// Dogs will reuse the Z in a different size format for a completely unrelated draw with an FBW of 2,
		// then go back to using it in full width.
		GL_INS("HW: Non-recursive draw, complex case.");

		const bool tex_tbw_is_wrong =
			tex->m_target &&
			(static_cast<int>(tex->m_from_target_TEX0.TBW * 64) < tex->m_from_target->m_valid.z / 2);

		const u32 draw_bw = std::max(m_r.z / 64, 1);

		const bool single_direction_doubled =
			((m_r.w > rt->m_valid.w) != (m_r.z > rt->m_valid.z)) ||
			(IsSinglePageDraw() && m_r.height() > 32);

		if (tex_tbw_is_wrong || (rt->m_TEX0.TBW % draw_bw) == 0 || single_direction_doubled)
		{
			u32 max_tex_draw_width = std::min(m_r.z, 1 << m_cached_ctx.TEX0.TW);

			const u32 clamp_minu = m_context->CLAMP.MINU;
			const u32 clamp_maxu = m_context->CLAMP.MAXU;

			switch (m_context->CLAMP.WMS)
			{
				case CLAMP_REGION_CLAMP:
					max_tex_draw_width = std::min(max_tex_draw_width, clamp_maxu);
					break;
				case CLAMP_REGION_REPEAT:
					max_tex_draw_width = std::min(max_tex_draw_width, (clamp_maxu | clamp_minu));
					break;
				default:
					break;
			}

			const int width_diff =
				static_cast<int>(m_env.CTXT[m_env.PRIM.CTXT].TEX0.TBW) -
				static_cast<int>((m_cached_ctx.FRAME.FBW + 1) >> 1);
			
			// We can check the future for a clue as this can be more accurate,
			// be careful of different draws like channel shuffles or single page draws.
			if (m_env.PRIM.TME && m_env.CTXT[m_env.PRIM.CTXT].TEX0.TBP0 == m_cached_ctx.FRAME.Block() &&
				GSLocalMemory::m_psm[m_env.CTXT[m_env.PRIM.CTXT].TEX0.PSM].bpp == 32 && width_diff >= 0)
			{
				// width_diff will be zero is both are BW == 1, so be careful of that.
				const bool keep_width = width_diff > 0 || (m_cached_ctx.FRAME.FBW == 1 && width_diff == 0);

				// Draw is double width and the draw is twice the width of the next draws texture.
				if ((!keep_width && max_tex_draw_width >= m_cached_ctx.FRAME.FBW * 64) ||
					(single_direction_doubled && m_r.z >= rt->m_valid.z * 2))
				{
					half_v = false;
					half_y = false;
				}
				else
				{
					half_u = false;
					half_x = false;
				}
			}
			else
			{
				const u32 tex_width =
					tex_tbw_is_wrong ? tex->m_from_target->m_valid.z :
					tex->m_target ? tex->m_from_target_TEX0.TBW * 64 :
					max_tex_draw_width;

				const u32 tex_tbw = tex->m_target ? tex->m_from_target_TEX0.TBW : tex->m_TEX0.TBW;

				if ((m_cached_ctx.TEX0.TBW * 64 >= tex_width * 2) && (tex_tbw != m_cached_ctx.TEX0.TBW))
				{
					half_v = false;
					half_y = false;
				}
				else
				{
					half_u = false;
					half_x = false;
				}
			}
		}
		else
		{
			half_v = false;
			half_y = false;
			half_u = false;
			half_x = false;
		}
	}
	else
	{
		// Handle recursive draws.
		GL_INS("HW: Recursive draw, complex case.");

		const GSVector2i& frame_pgs = GSLocalMemory::m_psm[m_cached_ctx.FRAME.PSM].pgs;

		const u32 draw_page_width = m_r.width() / frame_pgs.x;

		if (draw_page_width != 1 && (m_r.w <= rt->m_valid.w) &&
			((m_r.z > static_cast<int>(m_cached_ctx.FRAME.FBW * 64)) || (rt->m_TEX0.TBW < m_cached_ctx.FRAME.FBW)))
		{
			half_y = false;
			half_v = false;
		}
		else
		{
			half_x = false;
			half_u = false;
		}
	}

	GL_INS("HW: Halving: X: %d, Y: %d, U: %d, V: %d", half_x, half_y, half_u, half_v);

	if (half_x)
	{
		m_r.x /= 2;
		m_r.z /= 2;
		scissor_r.x /= 2;
		scissor_r.z /= 2;
	}

	if (half_y)
	{
		m_r.y /= 2;
		m_r.w /= 2;
		scissor_r.y /= 2;
		scissor_r.w /= 2;
	}

	if (half_u)
	{
		tex_r.x /= 2;
		tex_r.z /= 2;
	}

	if (half_v)
	{
		tex_r.y /= 2;
		tex_r.w /= 2;
	}

	// Special case used in Call of Duty - World at War where it doubles the height and halves the width,
	// but the height is double doubled. Check the height of the original texture,
	// if it's half of the draw height, then make it wide instead.
	if (half_v && tex->m_from_target && m_cached_ctx.TEX0.TBW == m_cached_ctx.FRAME.FBW &&
		tex->m_from_target->m_TEX0.TBW == (m_cached_ctx.TEX0.TBW * 2) &&
		static_cast<int>(m_cached_ctx.TEX0.TBW * 64) == m_r.z &&
		m_r.w > tex->m_from_target->m_valid.w)
	{
		m_r.x *= 2;
		m_r.z *= 2;
		m_r.y /= 2;
		m_r.w /= 2;

		scissor_r.x *= 2;
		scissor_r.z *= 2;
		scissor_r.y /= 2;
		scissor_r.w /= 2;

		tex_r.x *= 2;
		tex_r.z *= 2;
		tex_r.y /= 2;
		tex_r.w /= 2;

		GL_CACHE("HW: Half width/double height shuffle detected, BW changed to %d", m_cached_ctx.FRAME.FBW);
	}

	GL_INS("HW: After adjustment: pos={%d, %d, %d, %d}, tex={%d, %d, %d, %d}, scissor={%d, %d, %d, %d}",
		m_r.x, m_r.y, m_r.z, m_r.w, tex_r.x, tex_r.y, tex_r.z, tex_r.w,
		scissor_r.x, scissor_r.y, scissor_r.z, scissor_r.w);

	m_vt.m_min.p.x = static_cast<float>(m_r.x);
	m_vt.m_min.p.y = static_cast<float>(m_r.y);
	m_vt.m_max.p.x = static_cast<float>(m_r.z);
	m_vt.m_max.p.y = static_cast<float>(m_r.w);

	m_vt.m_min.t.x = static_cast<float>(tex_r.x);
	m_vt.m_min.t.y = static_cast<float>(tex_r.y);
	m_vt.m_max.t.x = static_cast<float>(tex_r.z);
	m_vt.m_max.t.y = static_cast<float>(tex_r.w);

	m_context->scissor.in = scissor_r;

	m_index->tail = 0;
	m_vertex->head = m_vertex->tail = m_vertex->next = 0;

	GSVertex* vout = m_vertex->buff;
	u16* iout = m_index->buff;

	WriteQuad(m_r, tex_r, vout, iout);

	m_index->tail = iout - m_index->buff;
	m_vertex->head = m_vertex->tail = m_vertex->next = vout - m_vertex->buff;
}

void GSRendererHW::ConvertSpriteTextureShuffle(GSTextureCache::Target* rt, GSTextureCache::Source* tex)
{
	if (m_vt.m_primclass == GS_SPRITE_CLASS)
	{
		if (PRIM->FST)
		{
			ConvertSpriteTextureShuffleImpl<GS_SPRITE_CLASS, true>(rt, tex);
		}
		else
		{
			ConvertSpriteTextureShuffleImpl<GS_SPRITE_CLASS, false>(rt, tex);
		}
	}
	else if (m_vt.m_primclass == GS_TRIANGLE_CLASS)
	{
		if (PRIM->FST)
		{
			ConvertSpriteTextureShuffleImpl<GS_TRIANGLE_CLASS, true>(rt, tex);
		}
		else
		{
			ConvertSpriteTextureShuffleImpl<GS_TRIANGLE_CLASS, false>(rt, tex);
		}
	}
	else
	{
		pxFail("Wrong primclass for texture shuffle.");
	}
}

GSVector4 GSRendererHW::RealignTargetTextureCoordinate(const GSTextureCache::Source* tex)
{
	if (GSConfig.UserHacks_HalfPixelOffset <= GSHalfPixelOffset::Normal ||
		GSConfig.UserHacks_HalfPixelOffset >= GSHalfPixelOffset::Native ||
		GetUpscaleMultiplier() == 1.0f || m_downscale_source || tex->GetScale() == 1.0f ||
		m_texture_shuffle) // Do not apply HPO on texture shuffles as it already aligns the coordinates.
	{
		return GSVector4(0.0f);
	}

	const GSVertex* v = &m_vertex->buff[0];
	const float scale = tex->GetScale();
	const bool linear = m_vt.IsRealLinear();
	const int t_position = v[0].U;
	GSVector4 half_offset(0.0f);

	// FIXME Let's start with something wrong same mess on X and Y
	// FIXME Maybe it will be enough to check linear

	if (PRIM->FST)
	{
		if (GSConfig.UserHacks_HalfPixelOffset == GSHalfPixelOffset::SpecialAggressive)
		{
			if (!linear && t_position == 8)
			{
				half_offset.x = 8;
				half_offset.y = 8;
			}
			else if (linear && t_position == 16)
			{
				half_offset.x = 16;
				half_offset.y = 16;
			}
			else if (m_vt.m_min.p.x == -0.5f)
			{
				half_offset.x = 8;
				half_offset.y = 8;
			}
		}
		else
		{
			if (!linear && t_position == 8)
			{
				half_offset.x = 8 - 8 / scale;
				half_offset.y = 8 - 8 / scale;
			}
			else if (linear && t_position == 16)
			{
				half_offset.x = 16 - 16 / scale;
				half_offset.y = 16 - 16 / scale;
			}
			else if (m_vt.m_min.p.x == -0.5f)
			{
				half_offset.x = 8;
				half_offset.y = 8;
			}
		}

		GL_INS("HW: offset detected %f,%f t_pos %d (linear %d, scale %f)",
			half_offset.x, half_offset.y, t_position, linear, scale);
	}
	else if (m_vt.m_eq.q)
	{
		const float tw = static_cast<float>(1 << m_cached_ctx.TEX0.TW);
		const float th = static_cast<float>(1 << m_cached_ctx.TEX0.TH);
		const float q = v[0].RGBAQ.Q;

		// Tales of Abyss
		half_offset.x = 0.5f * q / tw;
		half_offset.y = 0.5f * q / th;

		GL_INS("HW: ST offset detected %f,%f (linear %d, scale %f)",
			half_offset.x, half_offset.y, linear, scale);
	}

	return half_offset;
}

GSVector4i GSRendererHW::ComputeBoundingBoxRT(const GSVector2i& rtsize, float rtscale)
{
	const GSVector4 offset = IsCoverageAlphaSupported() ? GSVector4(-2.0f, 2.0f) : GSVector4(-1.0f, 1.0f); // Round value
	const GSVector4 box = m_vt.m_min.p.upld(m_vt.m_max.p) + offset.xxyy();
	return GSVector4i(box * GSVector4(rtscale)).rintersect(GSVector4i(0, 0, rtsize.x, rtsize.y));
}

GSVector4i GSRendererHW::ComputeBoundingBoxTex(const GSVector2i& texsize, const GSVector4i& coverage, const GSVector4i& region, float texscale)
{
	const GSVector4 offset = GSVector4(region.xyxy()) + (IsCoverageAlphaSupported() ? GSVector4(-2.0f, -2.0f, 2.0f, 2.0f) : GSVector4(-1.0f, -1.0f, 1.0f, 1.0f)); // Region offset + round value
	const GSVector4 box = GSVector4(coverage) + offset;
	return GSVector4i(box * GSVector4(texscale)).rintersect(GSVector4i(0, 0, texsize.x, texsize.y));
}

void GSRendererHW::MergeSprite(GSTextureCache::Source* tex)
{
	// Upscaling hack to avoid various line/grid issues
	if (GSConfig.UserHacks_MergePPSprite && CanUpscale() && tex && tex->m_target && (m_vt.m_primclass == GS_SPRITE_CLASS))
	{
		if (PRIM->FST && GSLocalMemory::m_psm[tex->m_TEX0.PSM].fmt < 2 && ((m_vt.m_eq.value & 0xCFFFF) == 0xCFFFF))
		{
			// Ideally the hack ought to be enabled in a true paving mode only. I don't know how to do it accurately
			// neither in a fast way. So instead let's just take the hypothesis that all sprites must have the same
			// size.
			// Tested on Tekken 5.
			const GSVertex* v = &m_vertex->buff[0];
			bool is_paving = true;
			bool is_paving_h = true;
			bool is_paving_v = true;
			// SSE optimization: shuffle m[1] to have (4*32 bits) X, Y, U, V
			const int first_dpX = v[1].XYZ.X - v[0].XYZ.X;
			const int first_dpU = v[1].U - v[0].U;
			const int first_dpY = v[1].XYZ.Y - v[0].XYZ.Y;
			const int first_dpV = v[1].V - v[0].V;
			for (u32 i = 0; i < m_vertex->next; i += 2)
			{
				const int dpX = v[i + 1].XYZ.X - v[i].XYZ.X;
				const int dpU = v[i + 1].U - v[i].U;

				const int dpY = v[i + 1].XYZ.Y - v[i].XYZ.Y;
				const int dpV = v[i + 1].V - v[i].V;
				if (dpX != first_dpX || dpU != first_dpU)
				{
					is_paving_h = false;
				}

				if (dpY != first_dpY || dpV != first_dpV)
				{
					is_paving_v = false;
				}

				if (!is_paving_h && !is_paving_v)
					break;
			}
			is_paving = is_paving_h || is_paving_v;
#if 0
			const GSVector4 delta_p = m_vt.m_max.p - m_vt.m_min.p;
			const GSVector4 delta_t = m_vt.m_max.t - m_vt.m_min.t;
			const bool is_blit = PrimitiveOverlap() == PRIM_OVERLAP_NO;
			GL_INS("HW: PP SAMPLER: Dp %f %f Dt %f %f. Is blit %d, is paving %d, count %d", delta_p.x, delta_p.y, delta_t.x, delta_t.y, is_blit, is_paving, m_vertex->tail);
#endif

			if (is_paving)
			{
				// Replace all sprite with a single fullscreen sprite.
				u32 unique_verts = 2;
				GSVertex* s = &m_vertex->buff[0];
				if (is_paving_h)
				{
					s[0].XYZ.X = static_cast<u16>((16.0f * m_vt.m_min.p.x) + m_context->XYOFFSET.OFX);
					s[1].XYZ.X = static_cast<u16>((16.0f * m_vt.m_max.p.x) + m_context->XYOFFSET.OFX);

					s[0].U = static_cast<u16>(16.0f * m_vt.m_min.t.x);
					s[1].U = static_cast<u16>(16.0f * m_vt.m_max.t.x);
				}
				else
				{
					const u32 tail = m_vertex->tail & ~1;
					for (u32 i = 2; i < tail; i++)
					{
						bool unique_found = false;

						for (u32 j = i & 1; j < unique_verts; i += 2)
						{
							if (s[i].XYZ.X != s[j].XYZ.X)
							{
								unique_found = true;
								break;
							}
						}
						if (unique_found)
						{
							unique_verts += 2;
							s[unique_verts - 2].XYZ.X = s[i & ~1].XYZ.X;
							s[unique_verts - 1].XYZ.X = s[i | 1].XYZ.X;
							s[unique_verts - 2].U = s[i & ~1].U;
							s[unique_verts - 1].U = s[i | 1].U;

							s[unique_verts - 2].XYZ.Y = static_cast<u16>((16.0f * m_vt.m_min.p.y) + m_context->XYOFFSET.OFY);
							s[unique_verts - 1].XYZ.Y = static_cast<u16>((16.0f * m_vt.m_max.p.y) + m_context->XYOFFSET.OFY);

							s[unique_verts - 2].V = static_cast<u16>(16.0f * m_vt.m_min.t.y);
							s[unique_verts - 1].V = static_cast<u16>(16.0f * m_vt.m_max.t.y);

							i |= 1;
						}
					}
				}

				if (is_paving_v)
				{
					s[0].XYZ.Y = static_cast<u16>((16.0f * m_vt.m_min.p.y) + m_context->XYOFFSET.OFY);
					s[1].XYZ.Y = static_cast<u16>((16.0f * m_vt.m_max.p.y) + m_context->XYOFFSET.OFY);

					s[0].V = static_cast<u16>(16.0f * m_vt.m_min.t.y);
					s[1].V = static_cast<u16>(16.0f * m_vt.m_max.t.y);
				}
				else
				{
					const u32 tail = m_vertex->tail & ~1;
					for (u32 i = 2; i < tail; i++)
					{
						bool unique_found = false;

						for (u32 j = i & 1; j < unique_verts; i+=2)
						{
							if (s[i].XYZ.Y != s[j].XYZ.Y)
							{
								unique_found = true;
								break;
							}
						}
						if (unique_found)
						{
							unique_verts += 2;
							s[unique_verts - 2].XYZ.Y = s[i & ~1].XYZ.Y;
							s[unique_verts - 1].XYZ.Y = s[i | 1].XYZ.Y;
							s[unique_verts - 2].V = s[i & ~1].V;
							s[unique_verts - 1].V = s[i | 1].V;

							s[unique_verts - 2].XYZ.X = static_cast<u16>((16.0f * m_vt.m_min.p.x) + m_context->XYOFFSET.OFX);
							s[unique_verts - 1].XYZ.X = static_cast<u16>((16.0f * m_vt.m_max.p.x) + m_context->XYOFFSET.OFX);

							s[unique_verts - 2].U = static_cast<u16>(16.0f * m_vt.m_min.t.x);
							s[unique_verts - 1].U = static_cast<u16>(16.0f * m_vt.m_max.t.x);

							i |= 1;
						}
					}
				}

				m_vertex->head = m_vertex->tail = m_vertex->next = unique_verts;
				m_index->tail = unique_verts;
			}
		}
	}
}

float GSRendererHW::GetTextureScaleFactor()
{
	return GetUpscaleMultiplier();
}

GSVector2i GSRendererHW::GetValidSize(const GSTextureCache::Source* tex, const bool is_shuffle)
{
	// Don't blindly expand out to the scissor size if we're not drawing to it.
	// e.g. Burnout 3, God of War II, etc.
	int height = std::min<int>(m_context->scissor.in.w, m_r.w);

	const GSLocalMemory::psm_t& frame_psm = GSLocalMemory::m_psm[m_cached_ctx.FRAME.PSM];
	// We can check if the next draw is doing the same from the next page, and assume it's a per line clear.
	// Battlefield 2 does this.
	const int pages = ((GSLocalMemory::GetEndBlockAddress(m_cached_ctx.FRAME.Block(), m_cached_ctx.FRAME.FBW, m_cached_ctx.FRAME.PSM, m_r) + 1) - m_cached_ctx.FRAME.Block()) >> 5;
	if (m_cached_ctx.FRAME.FBW > 1 && m_r.height() == frame_psm.pgs.y && (pages % m_cached_ctx.FRAME.FBW) == 0 && m_env.CTXT[m_backed_up_ctx].FRAME.FBP == (m_cached_ctx.FRAME.FBP + pages) &&
		!IsPossibleChannelShuffle() && NextDrawMatchesShuffle())
		height = std::max<int>(m_context->scissor.in.w, height);

	// If the draw is less than a page high, FBW=0 is the same as FBW=1.
	int width = std::min(std::max<int>(m_cached_ctx.FRAME.FBW, 1) * 64, m_context->scissor.in.z);
	if (m_cached_ctx.FRAME.FBW == 0 && m_r.w > frame_psm.pgs.y)
	{
		GL_INS("HW: FBW=0 when drawing more than 1 page in height (PSM %s, PGS %dx%d).", GSUtil::GetPSMName(m_cached_ctx.FRAME.PSM),
			frame_psm.pgs.x, frame_psm.pgs.y);
	}

	// If it's a channel shuffle, it'll likely be just a single page, so assume full screen.
	if (m_channel_shuffle || (tex && IsPageCopy()))
	{
		const int page_x = frame_psm.pgs.x - 1;
		const int page_y = frame_psm.pgs.y - 1;
		pxAssert(tex);

		// Round up the page as channel shuffles are generally done in pages at a time
		// Keep in mind the source might be an 8bit texture
		int src_width = tex->m_from_target ? tex->m_from_target->m_valid.width() : tex->GetUnscaledWidth();
		int src_height = tex->m_from_target ? tex->m_from_target->m_valid.height() : tex->GetUnscaledHeight();

		if (!tex->m_from_target && GSLocalMemory::m_psm[tex->m_TEX0.PSM].bpp == 8)
		{
			src_width >>= 1;
			src_height >>= 1;
		}

		width = (std::max(src_width, width) + page_x) & ~page_x;
		height = (std::max(src_height, height) + page_y) & ~page_y;
	}

	// Align to page size. Since FRAME/Z has to always start on a page boundary, in theory no two should overlap.
	width = Common::AlignUpPow2(width, frame_psm.pgs.x);
	height = Common::AlignUpPow2(height, frame_psm.pgs.y);

	// Early detection of texture shuffles. These double the input height because they're interpreting 64x32 C32 pages as 64x64 C16.
	// Why? Well, we don't want to be doubling the heights of targets, but also we don't want to align C32 targets to 64 instead of 32.
	// Yumeria's text breaks, and GOW goes to 512x448 instead of 512x416 if we don't.
	const bool possible_texture_shuffle = tex && m_vt.m_primclass == GS_SPRITE_CLASS && frame_psm.bpp == 16 &&
			GSLocalMemory::m_psm[m_cached_ctx.TEX0.PSM].bpp == 16 &&
			(is_shuffle || (tex->m_32_bits_fmt ||
				(m_cached_ctx.TEX0.TBP0 != m_cached_ctx.FRAME.Block() && IsOpaque() && !(m_context->TEX1.MMIN & 1) &&
					m_cached_ctx.FRAME.FBMSK && g_texture_cache->Has32BitTarget(m_cached_ctx.FRAME.Block()))));
	if (possible_texture_shuffle)
	{
		const u32 tex_width_pgs = (tex->m_target ? tex->m_from_target_TEX0.TBW : tex->m_TEX0.TBW);
		const u32 half_draw_width_pgs = ((width + (frame_psm.pgs.x - 1)) / frame_psm.pgs.x) >> 1;

		// Games such as Midnight Club 3 draw headlights with a texture shuffle, but instead of doubling the height, they doubled the width.
		if (tex_width_pgs == half_draw_width_pgs)
		{
			GL_CACHE("HW: Halving width due to texture shuffle with double width, %dx%d -> %dx%d", width, height, width / 2, height);
			const int src_width = tex ? (tex->m_from_target ? tex->m_from_target->m_valid.width() : tex->GetUnscaledWidth()) : (width / 2);
			width = std::min(width / 2, src_width);
		}
		else
		{
			GL_CACHE("HW: Halving height due to texture shuffle, %dx%d -> %dx%d", width, height, width, height / 2);
			const int src_height = tex ? (tex->m_from_target ? tex->m_from_target->m_valid.height() : tex->GetUnscaledHeight()) : (height / 2);
			height = std::min(height / 2, src_height);
		}
	}

	// Make sure sizes are within max limit of 2048,
	// this shouldn't happen but if it does it needs to be addressed,
	// clamp the size so at least it doesn't cause a crash.
	constexpr int valid_max_size = 2047;
	if ((width > valid_max_size) || (height > valid_max_size))
	{
		DevCon.Warning("Warning: GetValidSize out of bounds, X:%d Y:%d", width, height);
		width = std::min(width, valid_max_size);
		height = std::min(height, valid_max_size);
	}

	return GSVector2i(width, height);
}

GSVector2i GSRendererHW::GetTargetSize(const GSTextureCache::Source* tex, const bool can_expand, const bool is_shuffle)
{
	const GSVector2i valid_size = GetValidSize(tex, is_shuffle);

	return g_texture_cache->GetTargetSize(m_cached_ctx.FRAME.Block(), m_cached_ctx.FRAME.FBW, m_cached_ctx.FRAME.PSM, valid_size.x, valid_size.y, can_expand);
}

bool GSRendererHW::NextDrawColClip() const
{
	const int get_next_ctx = (m_state_flush_reason == CONTEXTCHANGE) ? m_env.PRIM.CTXT : m_backed_up_ctx;
	const GSDrawingContext& next_ctx = m_env.CTXT[get_next_ctx];

	// If it wasn't a context change we can't guarantee the next draw is going to be set up
	if (m_state_flush_reason != GSFlushReason::CONTEXTCHANGE || m_env.COLCLAMP.CLAMP != 0 || m_env.PRIM.ABE == 0 ||
		(m_context->FRAME.U64 ^ next_ctx.FRAME.U64) != 0 || (m_env.PRIM.TME && next_ctx.TEX0.TBP0 == m_context->FRAME.Block()))
	{
		return false;
	}

	return true;
}

bool GSRendererHW::IsPossibleChannelShuffle() const
{
	if (!PRIM->TME || m_cached_ctx.TEX0.PSM != PSMT8 || // 8-bit texture draw
		m_vt.m_primclass != GS_SPRITE_CLASS || // draw_sprite_tex
		(m_vertex->tail <= 2 && (((m_vt.m_max.p - m_vt.m_min.p) <= GSVector4(8.0f)).mask() & 0x3) == 0x3)) // Powerdrome does a tiny shuffle on a couple of pixels, can't reliably translate this.
	{
		return false;
	}

	const int mask = (((m_vt.m_max.p - m_vt.m_min.p) <= GSVector4(64.0f)).mask() & 0x3);
	if (mask == 0x3) // single_page
	{
		const GSVertex* v = &m_vertex->buff[0];

		const int draw_width = std::abs(v[1].XYZ.X - v[0].XYZ.X) >> 4;
		const int draw_height = std::abs(v[1].XYZ.Y - v[0].XYZ.Y) >> 4;

		const bool mask_clamp = (m_cached_ctx.CLAMP.WMS | m_cached_ctx.CLAMP.WMT) & 0x2;

		const bool draw_match = (draw_height == 2) || (draw_width == 8);

		if (draw_match || mask_clamp)
			return true;
		else
			return false;
	}
	else if (mask != 0x1) // Not a single page in width.
		return false;

	// WRC 4 does channel shuffles in vertical strips. So check for page alignment.
	// Texture TBW should also be twice the framebuffer FBW, because the page is twice as wide.
	if (m_cached_ctx.TEX0.TBW == (m_cached_ctx.FRAME.FBW * 2) &&
		GSLocalMemory::IsPageAligned(m_cached_ctx.FRAME.PSM, GSVector4i(m_vt.m_min.p.upld(m_vt.m_max.p))))
	{
		const GSVertex* v = &m_vertex->buff[0];

		const int draw_width = std::abs(v[1].XYZ.X - v[0].XYZ.X) >> 4;
		const int draw_height = std::abs(v[1].XYZ.Y - v[0].XYZ.Y) >> 4;

		const bool mask_clamp = (m_cached_ctx.CLAMP.WMS | m_cached_ctx.CLAMP.WMT) & 0x2;
		const bool draw_match = (draw_height == 2) || (draw_width == 8);

		if (draw_match || mask_clamp)
			return true;
		else
			return false;
	}

	return false;
}

bool GSRendererHW::IsPageCopy() const
{
	if (!PRIM->TME)
		return false;

	const int get_next_ctx = (m_state_flush_reason == CONTEXTCHANGE) ? m_env.PRIM.CTXT : m_backed_up_ctx;
	const GSDrawingContext& next_ctx = m_env.CTXT[get_next_ctx];

	if (next_ctx.TEX0.TBP0 != (m_cached_ctx.TEX0.TBP0 + 0x20))
		return false;

	if (next_ctx.FRAME.FBP != (m_cached_ctx.FRAME.FBP + 0x1))
		return false;

	if (!NextDrawMatchesShuffle())
		return false;

	return true;
}

bool GSRendererHW::NextDrawMatchesShuffle() const
{
	// Make sure nothing unexpected has changed.
	// Twinsanity seems to screw with ZBUF here despite it being irrelevant.
	const int get_next_ctx = (m_state_flush_reason == CONTEXTCHANGE) ? m_env.PRIM.CTXT : m_backed_up_ctx;
	const GSDrawingContext& next_ctx = m_env.CTXT[get_next_ctx];
	if (((m_context->TEX0.U64 ^ next_ctx.TEX0.U64) & (~0x3FFF)) != 0 ||
		m_context->TEX1.U64 != next_ctx.TEX1.U64 ||
		m_context->CLAMP.U64 != next_ctx.CLAMP.U64 ||
		m_context->TEST.U64 != next_ctx.TEST.U64 ||
		((m_context->FRAME.U64 ^ next_ctx.FRAME.U64) & (~0x1FF)) != 0 ||
		m_context->ZBUF.ZMSK != next_ctx.ZBUF.ZMSK)
	{
		return false;
	}

	return true;
}

bool GSRendererHW::IsSplitTextureShuffle(GIFRegTEX0& rt_TEX0, GSVector4i& valid_area)
{
	// For this to work, we're peeking into the next draw, therefore we need dirty registers.
	if (m_dirty_gs_regs == 0)
		return false;

	if (!NextDrawMatchesShuffle())
		return false;

	// Different channel being shuffled, so needs to be handled separately (misdetection in 50 Cent)
	if (m_vertex->buff[m_index->buff[0]].U != m_v.U)
		return false;

	// Check that both the position and texture coordinates are page aligned, so we can work in pages instead of coordinates.
	// For texture shuffles, the U will be offset by 8.

	const GSVector4i pos_rc = GSVector4i(m_vt.m_min.p.upld(m_vt.m_max.p + GSVector4::cxpr(0.5f)));
	const GSVector4i tex_rc = GSVector4i(m_vt.m_min.t.upld(m_vt.m_max.t));

	// Width/height should match.
	if (std::abs(pos_rc.width() - tex_rc.width()) > 8 || pos_rc.height() != tex_rc.height())
		return false;

	// X might be offset by up to -8/+8, but either the position or UV should be aligned.
	GSVector4i aligned_rc = pos_rc.min_i32(tex_rc).blend32<12>(pos_rc.max_i32(tex_rc));

	const GSLocalMemory::psm_t& frame_psm = GSLocalMemory::m_psm[m_cached_ctx.FRAME.PSM];
	const GSDrawingContext& next_ctx = m_env.CTXT[m_backed_up_ctx];

	// Also don't allow pag sized shuffles when we have RT inside RT, we handle this manually. See Peter Jackson's - King Kong.
	const bool in_rt_per_page = GSConfig.UserHacks_TextureInsideRt >= GSTextureInRtMode::InsideTargets && (pos_rc.width() <= frame_psm.pgs.x && pos_rc.height() <= frame_psm.pgs.y);

	// Y should be page aligned. X should be too, but if it's doing a copy with a shuffle (which is kinda silly), both the
	// position and coordinates may be offset by +8. See Psi-Ops - The Mindgate Conspiracy.
	if ((aligned_rc.x & 7) != 0 || aligned_rc.x > 8 || (aligned_rc.z & 7) != 0 ||
		aligned_rc.y != 0 || (aligned_rc.w & (frame_psm.pgs.y - 1)) != 0 || in_rt_per_page)
	{
		return false;
	}

	// Matrix Path of Neo draws 512x512 instead of 512x448, then scissors to 512x448.
	aligned_rc = aligned_rc.rintersect(m_context->scissor.in);

	// We should have the same number of pages in both the position and UV.
	const u32 pages_high = static_cast<u32>(aligned_rc.height()) / frame_psm.pgs.y;
	const u32 num_pages = m_context->FRAME.FBW * pages_high;
	// Jurassic - The Hunted will do a split shuffle with a height of 512 (256) when it's supposed to be 448, so it redoes one row of the shuffle.
	const u32 rt_half = (((valid_area.height() / GSLocalMemory::m_psm[rt_TEX0.PSM].pgs.y) / 2) * rt_TEX0.TBW) + (rt_TEX0.TBP0 >> 5);
	// If this is a split texture shuffle, the next draw's FRAME/TEX0 should line up.
	// Re-add the offset we subtracted in Draw() to get the original FBP/TBP0.. this won't handle wrapping. Oh well.
	// "Potential" ones are for Jak3 which does a split shuffle on a 128x128 texture with a width of 256, writing to the lower half then offsetting 2 pages.
	const u32 expected_next_FBP = (m_cached_ctx.FRAME.FBP + m_split_texture_shuffle_pages) + num_pages;
	const u32 potential_expected_next_FBP = m_cached_ctx.FRAME.FBP + ((m_context->FRAME.FBW * 64) / aligned_rc.width());
	const u32 expected_next_TBP0 = (m_cached_ctx.TEX0.TBP0 + (m_split_texture_shuffle_pages + num_pages) * GS_BLOCKS_PER_PAGE);
	const u32 potential_expected_next_TBP0 = m_cached_ctx.TEX0.TBP0 + (GS_BLOCKS_PER_PAGE * ((m_context->TEX0.TBW * 64) / aligned_rc.width()));
	GL_CACHE("HW: IsSplitTextureShuffle: Draw covers %ux%u pages, next FRAME %x TEX %x",
		static_cast<u32>(aligned_rc.width()) / frame_psm.pgs.x, pages_high, expected_next_FBP * GS_BLOCKS_PER_PAGE,
		expected_next_TBP0);

	if (next_ctx.TEX0.TBP0 != expected_next_TBP0 && next_ctx.TEX0.TBP0 != potential_expected_next_TBP0 && next_ctx.TEX0.TBP0 != (rt_half << 5))
	{
		GL_CACHE("HW: IsSplitTextureShuffle: Mismatch on TBP0, expecting %x, got %x", expected_next_TBP0, next_ctx.TEX0.TBP0);
		return false;
	}

	// Some games don't offset the FBP.
	if (next_ctx.FRAME.FBP != expected_next_FBP && next_ctx.FRAME.FBP != m_cached_ctx.FRAME.FBP && next_ctx.FRAME.FBP != potential_expected_next_FBP && next_ctx.FRAME.FBP != rt_half)
	{
		GL_CACHE("HW: IsSplitTextureShuffle: Mismatch on FBP, expecting %x, got %x", expected_next_FBP * GS_BLOCKS_PER_PAGE,
			next_ctx.FRAME.FBP * GS_BLOCKS_PER_PAGE);
		return false;
	}

	// Great, everything lines up, so skip 'em.
	GL_CACHE("HW: IsSplitTextureShuffle: Match, buffering and skipping draw.");

	if (m_split_texture_shuffle_pages == 0)
	{
		m_split_texture_shuffle_start_FBP = m_cached_ctx.FRAME.FBP;
		m_split_texture_shuffle_start_TBP = m_cached_ctx.TEX0.TBP0;

		// If the game has changed the texture width to 1 we need to retanslate it to whatever the rt has so the final rect is correct.
		if (m_cached_ctx.FRAME.FBW == 1)
			m_split_texture_shuffle_fbw = rt_TEX0.TBW;
		else
			m_split_texture_shuffle_fbw = m_cached_ctx.FRAME.FBW;
	}

	u32 vertical_pages = pages_high;
	u32 total_pages = num_pages;

	// If the current draw is further than the half way point and the next draw is the half way point, then we can assume it's just overdrawing.
	if (next_ctx.FRAME.FBP == rt_half && num_pages > (rt_half - (rt_TEX0.TBP0 >> 5)))
	{
		vertical_pages = (valid_area.height() / GSLocalMemory::m_psm[rt_TEX0.PSM].pgs.y) / 2;
		total_pages = vertical_pages * rt_TEX0.TBW;
	}

	if ((m_split_texture_shuffle_pages % m_split_texture_shuffle_fbw) == 0)
		m_split_texture_shuffle_pages_high += vertical_pages;

	m_split_texture_shuffle_pages += total_pages;
	return true;
}

GSVector4i GSRendererHW::GetSplitTextureShuffleDrawRect() const
{
	const GSLocalMemory::psm_t& frame_psm = GSLocalMemory::m_psm[m_cached_ctx.FRAME.PSM];
	GSVector4i r = GSVector4i(m_vt.m_min.p.upld(m_vt.m_max.p + GSVector4::cxpr(0.5f))).rintersect(m_context->scissor.in);

	// Some games (e.g. Crash Twinsanity) adjust both FBP and TBP0, so the rectangle will be half the size
	// of the actual shuffle. Others leave the FBP alone, but only adjust TBP0, and offset the draw rectangle
	// to the second half of the fb. In which case, the rectangle bounds will be correct.
	if (m_context->FRAME.FBP != m_split_texture_shuffle_start_FBP)
	{
		const int pages_high = (r.height() + frame_psm.pgs.y - 1) / frame_psm.pgs.y;
		r.w = (m_split_texture_shuffle_pages_high + pages_high) * frame_psm.pgs.y;
	}

	// But we still need to page align, because of the +/- 8 offset.
	return r.insert64<0>(0).ralign<Align_Outside>(frame_psm.pgs);
}

void GSRendererHW::FixSplitTextureShuffleState()
{
	if (m_split_texture_shuffle_pages == 0)
		return;

	const GSLocalMemory::psm_t& tex_psm = GSLocalMemory::m_psm[m_cached_ctx.TEX0.PSM];
	const GSLocalMemory::psm_t& frame_psm = GSLocalMemory::m_psm[m_cached_ctx.FRAME.PSM];

	// Adjust the draw rectangle to the new page range, so we get the correct fb height.
	const GSVector4i new_r = GetSplitTextureShuffleDrawRect();
	GL_CACHE(
		"Split texture shuffle: FBP %x -> %x, TBP0 %x -> %x, draw %d,%d => %d,%d -> %d,%d => %d,%d",
		m_cached_ctx.FRAME.Block(), m_split_texture_shuffle_start_FBP * GS_BLOCKS_PER_PAGE,
		m_cached_ctx.TEX0.TBP0, m_split_texture_shuffle_start_TBP,
		m_r.x, m_r.y, m_r.z, m_r.w,
		new_r.x, new_r.y, new_r.z, new_r.w);
	m_r = new_r;

	// Adjust the scissor too, if it's in two parts, this will be wrong.
	m_context->scissor.in = new_r;

	// Fudge FRAME and TEX0 to point to the start of the shuffle.
	m_cached_ctx.TEX0.TBP0 = m_split_texture_shuffle_start_TBP;

	// We correct this again at the end of the split
	SetNewFRAME(m_split_texture_shuffle_start_FBP << 5, m_context->FRAME.FBW, m_cached_ctx.FRAME.PSM);

	// TEX0 may also be just using single width with offsets also, so let's deal with that.
	if (m_split_texture_shuffle_pages > 1 && !NextDrawMatchesShuffle())
	{
		if (m_context->FRAME.FBW != m_split_texture_shuffle_fbw && m_cached_ctx.TEX0.TBW == 1)
		{
			// This is the final draw of the shuffle, so let's fudge the numbers
			// Need to update the final rect as it could be wrong.
			if (m_context->FRAME.FBW == 1 && m_split_texture_shuffle_fbw != m_context->FRAME.FBW)
			{
				m_r.x = 0; // Need to keep the X offset to calculate the shuffle.
				m_r.z = m_split_texture_shuffle_fbw * frame_psm.pgs.x;
				m_r.y = 0;
				m_r.w = std::min(1024U, m_split_texture_shuffle_pages_high * frame_psm.pgs.y); // Max we can shuffle is 1024 (512)

				//Fudge the scissor and frame
				m_context->scissor.in = m_r;

				SetNewFRAME(m_split_texture_shuffle_start_FBP << 5, m_split_texture_shuffle_fbw, m_cached_ctx.FRAME.PSM);
			}

			const int pages = m_split_texture_shuffle_pages + 1;
			const int width = m_split_texture_shuffle_fbw;
			const int height = (pages >= width) ? (pages / width) : 1;
			// We must update the texture size! It will likely be 64x64, which is no good, so let's fudge that.
			m_cached_ctx.TEX0.TW = std::ceil(std::log2(std::min(1024, width * tex_psm.pgs.x)));
			m_cached_ctx.TEX0.TH = std::ceil(std::log2(std::min(1024, height * tex_psm.pgs.y)));
			m_cached_ctx.TEX0.TBW = m_split_texture_shuffle_fbw;
		}

		m_vt.m_min.p.x = m_r.x;
		m_vt.m_min.p.y = m_r.y;
		m_vt.m_min.t.x = m_r.x;
		m_vt.m_min.t.y = m_r.y;
		m_vt.m_max.p.x = m_r.z;
		m_vt.m_max.p.y = m_r.w;
		m_vt.m_max.t.x = m_r.z;
		m_vt.m_max.t.y = m_r.w;
	}
}

u32 GSRendererHW::Convert32BitTo16BitMask(u32 m)
{
	return ((m >> 3) & 0x1F) | ((m >> 6) & 0x3E0) | ((m >> 9) & 0x7C00) | ((m >> 16) & 0x8000);
}

u32 GSRendererHW::GetEffectiveTextureShuffleFbmsk() const
{
	const u32 fbmsk16 = Convert32BitTo16BitMask(m_cached_ctx.FRAME.FBMSK);
	return fbmsk16 | (fbmsk16 << 16);
}

GSVector4i GSRendererHW::GetDrawRectForPages(u32 bw, u32 psm, u32 num_pages)
{
	const GSVector2i& pgs = GSLocalMemory::m_psm[psm].pgs;
	const GSVector2i size = GSVector2i(static_cast<int>(bw) * pgs.x, static_cast<int>(num_pages / std::max(1U, bw)) * pgs.y);
	return GSVector4i::loadh(size);
}

bool GSRendererHW::IsSinglePageDraw() const
{
	const GSVector2i& frame_pgs = GSLocalMemory::m_psm[m_cached_ctx.FRAME.PSM].pgs;

	if (m_r.width() <= frame_pgs.x && m_r.height() <= frame_pgs.y)
		return true;

	return false;
}

bool GSRendererHW::TryToResolveSinglePageFramebuffer(GIFRegFRAME& FRAME, bool only_next_draw)
{
	const u32 start_bp = FRAME.Block();
	u32 new_bw = FRAME.FBW;
	u32 new_psm = FRAME.PSM;
	pxAssert(new_bw <= 1);

	if (m_backed_up_ctx >= 0)
	{
		const GSDrawingContext& next_ctx = m_env.CTXT[m_backed_up_ctx];
		if (next_ctx.FRAME.FBW != new_bw)
		{
			// Using it as a target/Z next (Superman Returns).
			if (start_bp == next_ctx.FRAME.Block())
			{
				GL_INS("HW: TryToResolveSinglePageWidth(): Next FBP is split clear, using FBW of %u", next_ctx.FRAME.FBW);
				new_bw = next_ctx.FRAME.FBW;
				new_psm = next_ctx.FRAME.PSM;
			}
			else if (start_bp == next_ctx.ZBUF.Block())
			{
				GL_INS("HW: TryToResolveSinglePageWidth(): Next ZBP is split clear, using FBW of %u", next_ctx.FRAME.FBW);
				new_bw = next_ctx.FRAME.FBW;
			}
		}

		// Might be using it as a texture next (NARC).
		if (new_bw <= 1 && next_ctx.TEX0.TBP0 == start_bp && new_bw != next_ctx.TEX0.TBW)
		{
			GL_INS("HW: TryToResolveSinglePageWidth(): Next texture is using split clear, using FBW of %u", next_ctx.TEX0.TBW);
			new_bw = next_ctx.TEX0.TBW;
			new_psm = next_ctx.TEX0.PSM;
		}
	}

	if (!only_next_draw)
	{
		// Try for an exiting target at the start BP. (Tom & Jerry)
		if (new_bw <= 1)
		{
			GSTextureCache::Target* tgt = g_texture_cache->GetTargetWithSharedBits(start_bp, new_psm);
			if (!tgt)
			{
				// Try with Z or FRAME (whichever we're not using).
				tgt = g_texture_cache->GetTargetWithSharedBits(start_bp, new_psm ^ 0x30);
			}
			if (tgt && ((start_bp + (m_split_clear_pages * GS_BLOCKS_PER_PAGE)) - 1) <= tgt->m_end_block)
			{
				GL_INS("HW: TryToResolveSinglePageWidth(): Using FBW of %u and PSM %s from existing target",
					tgt->m_TEX0.PSM, GSUtil::GetPSMName(tgt->m_TEX0.PSM));
				new_bw = tgt->m_TEX0.TBW;
				new_psm = tgt->m_TEX0.PSM;
			}
		}

		// Still bad FBW? Fall back to the resolution hack (Brave).
		if (new_bw <= 1)
		{
			// Framebuffer is likely to be read as 16bit later, so we will need to double the width if the write is 32bit.
			const bool double_width =
				GSLocalMemory::m_psm[new_psm].bpp == 32 && PCRTCDisplays.GetFramebufferBitDepth() == 16;
			const GSVector2i fb_size = PCRTCDisplays.GetFramebufferSize(-1);
			u32 width =
				std::ceil(static_cast<float>(m_split_clear_pages * GSLocalMemory::m_psm[new_psm].pgs.y) / fb_size.y) *
				64;
			width = std::max((width * (double_width ? 2 : 1)), static_cast<u32>(fb_size.x));
			new_bw = (width + 63) / 64;
			GL_INS("HW: TryToResolveSinglePageWidth(): Fallback guess target FBW of %u", new_bw);
		}
	}

	if (new_bw <= 1)
		return false;

	FRAME.FBW = new_bw;
	FRAME.PSM = new_psm;
	return true;
}

bool GSRendererHW::IsSplitClearActive() const
{
	return (m_split_clear_pages != 0);
}

bool GSRendererHW::IsStartingSplitClear()
{
	// Shouldn't have gaps.
	if (m_vt.m_eq.rgba != 0xFFFF || (!m_cached_ctx.ZBUF.ZMSK && !m_vt.m_eq.z) || m_primitive_covers_without_gaps != NoGapsType::FullCover)
		return false;

	// Limit to only single page wide tall draws for now. Too many false positives otherwise (e.g. NFSU).
	if (m_context->FRAME.FBW > 1 || m_r.height() < 1024)
		return false;

	u32 pages_covered;
	if (!CheckNextDrawForSplitClear(m_r, &pages_covered))
		return false;

	m_split_clear_start = m_cached_ctx.FRAME;
	m_split_clear_start_Z = m_cached_ctx.ZBUF;
	m_split_clear_pages = pages_covered;
	m_split_clear_color = GetConstantDirectWriteMemClearColor();

	GL_INS("HW: Starting split clear at FBP %x FBW %u PSM %s with %dx%d rect covering %u pages",
		m_cached_ctx.FRAME.Block(), m_cached_ctx.FRAME.FBW, GSUtil::GetPSMName(m_cached_ctx.FRAME.PSM),
		m_r.width(), m_r.height(), pages_covered);

	// Remove any targets which are directly at the start.
	if (IsDiscardingDstColor())
	{
		const u32 bp = m_cached_ctx.FRAME.Block();
		g_texture_cache->InvalidateVideoMemType(GSTextureCache::RenderTarget, bp, m_cached_ctx.FRAME.PSM);
		g_texture_cache->InvalidateVideoMemType(GSTextureCache::DepthStencil, bp, m_cached_ctx.FRAME.PSM);
	}

	return true;
}

bool GSRendererHW::ContinueSplitClear()
{
	// Should be a mem clear type draw.
	if (!IsConstantDirectWriteMemClear())
		return false;

	// Shouldn't have gaps.
	if (m_vt.m_eq.rgba != 0xFFFF || (!m_cached_ctx.ZBUF.ZMSK && !m_vt.m_eq.z) || m_primitive_covers_without_gaps != NoGapsType::FullCover)
		return false;

	// Remove any targets which are directly at the start, since we checked this draw in the last.
	if (IsDiscardingDstColor())
	{
		const u32 bp = m_cached_ctx.FRAME.Block();
		g_texture_cache->InvalidateVideoMemType(GSTextureCache::RenderTarget, bp, m_cached_ctx.FRAME.PSM);
		g_texture_cache->InvalidateVideoMemType(GSTextureCache::DepthStencil, bp, m_cached_ctx.FRAME.PSM);
	}

	// Check next draw.
	u32 pages_covered;
	const bool skip = CheckNextDrawForSplitClear(m_r, &pages_covered);

	// We might've found the end, but this draw still counts.
	m_split_clear_pages += pages_covered;
	return skip;
}

bool GSRendererHW::CheckNextDrawForSplitClear(const GSVector4i& r, u32* pages_covered_by_this_draw) const
{
	const u32 end_block = GSLocalMemory::GetEndBlockAddress(m_cached_ctx.FRAME.Block(), m_cached_ctx.FRAME.FBW, m_cached_ctx.FRAME.PSM, r);
	if (pages_covered_by_this_draw)
	{
		if (end_block < m_cached_ctx.FRAME.Block())
			*pages_covered_by_this_draw = (((GS_MAX_BLOCKS - end_block) + m_cached_ctx.FRAME.Block()) + (GS_BLOCKS_PER_PAGE)) / GS_BLOCKS_PER_PAGE;
		else
			*pages_covered_by_this_draw = ((end_block - m_cached_ctx.FRAME.Block()) + (GS_BLOCKS_PER_PAGE)) / GS_BLOCKS_PER_PAGE;
	}

	// must be changing FRAME
	if (m_backed_up_ctx < 0 || (m_dirty_gs_regs & (1u << DIRTY_REG_FRAME)) == 0)
		return false;

	// rect width should match the FBW (page aligned)
	if (r.width() != m_cached_ctx.FRAME.FBW * 64)
		return false;

	// next FBP should point to the end of the rect
	const GSDrawingContext& next_ctx = m_env.CTXT[m_backed_up_ctx];
	if (next_ctx.FRAME.Block() != ((end_block + 1) % GS_MAX_BLOCKS) ||
		m_context->TEX0.U64 != next_ctx.TEX0.U64 ||
		m_context->TEX1.U64 != next_ctx.TEX1.U64 || m_context->CLAMP.U64 != next_ctx.CLAMP.U64 ||
		m_context->TEST.U64 != next_ctx.TEST.U64 || ((m_context->FRAME.U64 ^ next_ctx.FRAME.U64) & (~0x1FF)) != 0 ||
		((m_context->ZBUF.U64 ^ next_ctx.ZBUF.U64) & (~0x1FF)) != 0)
	{
		return false;
	}

	// check ZBP if we're doing Z too
	if (!m_cached_ctx.ZBUF.ZMSK && m_cached_ctx.FRAME.FBP != m_cached_ctx.ZBUF.ZBP)
	{
		const u32 end_z_block = GSLocalMemory::GetEndBlockAddress(
			m_cached_ctx.ZBUF.Block(), m_cached_ctx.FRAME.FBW, m_cached_ctx.ZBUF.PSM, r);
		if (next_ctx.ZBUF.Block() != ((end_z_block + 1) % GS_MAX_BLOCKS))
			return false;
	}

	return true;
}

void GSRendererHW::FinishSplitClear()
{
	GL_INS("HW: FinishSplitClear(): Start %x FBW %u PSM %s, %u pages, %08X color", m_split_clear_start.Block(),
		m_split_clear_start.FBW, GSUtil::GetPSMName(m_split_clear_start.PSM), m_split_clear_pages, m_split_clear_color);

	// If this was a tall single-page draw, try to get a better BW from somewhere.
	if (m_split_clear_start.FBW <= 1 && m_split_clear_pages >= 16) // 1024 high
		TryToResolveSinglePageFramebuffer(m_split_clear_start, false);

	SetNewFRAME(m_split_clear_start.Block(), m_split_clear_start.FBW, m_split_clear_start.PSM);
	SetNewZBUF(m_split_clear_start_Z.Block(), m_split_clear_start_Z.PSM);
	ReplaceVerticesWithSprite(
		GetDrawRectForPages(m_split_clear_start.FBW, m_split_clear_start.PSM, m_split_clear_pages), GSVector2i(1, 1));
	GL_INS("HW: FinishSplitClear(): New draw rect is (%d,%d=>%d,%d) with FBW %u and PSM %s", m_r.x, m_r.y, m_r.z, m_r.w,
		m_split_clear_start.FBW, GSUtil::GetPSMName(m_split_clear_start.PSM));
	m_split_clear_start.U64 = 0;
	m_split_clear_start_Z.U64 = 0;
	m_split_clear_pages = 0;
	m_split_clear_color = 0;
}

bool GSRendererHW::NeedsBlending()
{
	const u32 temp_fbmask = (GSLocalMemory::m_psm[m_cached_ctx.FRAME.PSM].bpp == 16) ? 0x00F8F8F8 : 0x00FFFFFF;
	const bool FBMASK_skip = (m_cached_ctx.FRAME.FBMSK & temp_fbmask) == temp_fbmask;
	return PRIM->ABE && !FBMASK_skip;
}

bool GSRendererHW::IsRTWritten()
{
	const GIFRegTEST TEST = m_cached_ctx.TEST;
	const bool only_z_written = (TEST.ATE && TEST.ATST == ATST_NEVER && TEST.AFAIL == AFAIL_ZB_ONLY);
	if (only_z_written)
		return false;

	const u32 written_bits = (~m_cached_ctx.FRAME.FBMSK & GSLocalMemory::m_psm[m_cached_ctx.FRAME.PSM].fmsk);
	const GIFRegALPHA ALPHA = m_context->ALPHA;
	return (
	        // A not masked
	        (written_bits & 0xFF000000u) != 0) ||
	       (
	        // RGB not entirely masked
	        ((written_bits & 0x00FFFFFFu) != 0) &&
	        // RGB written through no-blending, or blend result being non-zero
	        (!PRIM->ABE || // not blending
	         ALPHA.D != 1 || // additive to Cs
	         (ALPHA.A != ALPHA.B && // left side is not zero
	          (ALPHA.C == 1 || // multiply by Ad
	           (ALPHA.C == 2 && ALPHA.FIX != 0) || // multiply by 0
	           (ALPHA.C == 0 && GetAlphaMinMax().max != 0)))));
}

bool GSRendererHW::IsDepthAlwaysPassing()
{
	const u32 max_z = (0xFFFFFFFF >> (GSLocalMemory::m_psm[m_cached_ctx.ZBUF.PSM].fmt * 8));
	const int check_index = m_vt.m_primclass == GS_SPRITE_CLASS ? 1 : 0;
	// Depth is always pass/fail (no read) and write are discarded.
	return (!m_cached_ctx.TEST.ZTE || m_cached_ctx.TEST.ZTST <= ZTST_ALWAYS) ||
	       // Depth test will always pass
	       (m_cached_ctx.TEST.ZTST == ZTST_GEQUAL && m_vt.m_eq.z && std::min(m_vertex->buff[check_index].XYZ.Z, max_z) == max_z);
}

bool GSRendererHW::IsUsingCsInBlend()
{
	const GIFRegALPHA ALPHA = m_context->ALPHA;
	const bool blend_zero = (ALPHA.A == ALPHA.B || (ALPHA.C == 2 && ALPHA.FIX == 0) || (ALPHA.C == 0 && GetAlphaMinMax().max == 0));
	return (NeedsBlending() && ((ALPHA.IsUsingCs() && !blend_zero) || m_context->ALPHA.D == 0));
}

bool GSRendererHW::IsUsingAsInBlend()
{
	return (NeedsBlending() && m_context->ALPHA.IsUsingAs() && GetAlphaMinMax().max != 0);
}
bool GSRendererHW::ChannelsSharedTEX0FRAME()
{
	if (!m_cached_ctx.TEST.DATE && !IsRTWritten())
		return false;

	return GSUtil::GetChannelMask(m_cached_ctx.FRAME.PSM, m_cached_ctx.FRAME.FBMSK) & GSUtil::GetChannelMask(m_cached_ctx.TEX0.PSM);
}

bool GSRendererHW::IsTBPFrameOrZ(u32 tbp, bool frame_only)
{
	const bool is_frame = (m_cached_ctx.FRAME.Block() == tbp) && (GSUtil::GetChannelMask(m_cached_ctx.FRAME.PSM) & GSUtil::GetChannelMask(m_cached_ctx.TEX0.PSM));
	const bool is_z = (m_cached_ctx.ZBUF.Block() == tbp) && (GSUtil::GetChannelMask(m_cached_ctx.ZBUF.PSM) & GSUtil::GetChannelMask(m_cached_ctx.TEX0.PSM));
	if (!is_frame && !is_z)
		return false;

	const u32 fm = m_cached_ctx.FRAME.FBMSK;
	const u32 zm = m_cached_ctx.ZBUF.ZMSK || m_cached_ctx.TEST.ZTE == 0 ? 0xffffffff : 0;
	const u32 fm_mask = GSLocalMemory::m_psm[m_cached_ctx.FRAME.PSM].fmsk;

	const u32 max_z = (0xFFFFFFFF >> (GSLocalMemory::m_psm[m_cached_ctx.ZBUF.PSM].fmt * 8));
	const bool no_rt = (!m_cached_ctx.TEST.DATE && !IsRTWritten());
	const bool no_ds = (
	                       // Depth is always pass/fail (no read) and write are discarded.
	                       (zm != 0 && m_cached_ctx.TEST.ZTST <= ZTST_ALWAYS) ||
	                       // Depth test will always pass
	                       (zm != 0 && m_cached_ctx.TEST.ZTST == ZTST_GEQUAL && m_vt.m_eq.z && std::min(m_vertex->buff[0].XYZ.Z, max_z) == max_z) ||
	                       // Depth will be written through the RT
	                       (!no_rt && m_cached_ctx.FRAME.FBP == m_cached_ctx.ZBUF.ZBP && !PRIM->TME && zm == 0 && (fm & fm_mask) == 0 && m_cached_ctx.TEST.ZTE)) ||
	                   // No color or Z being written.
	                   (no_rt && zm != 0);

	// Relying a lot on the optimizer here... I don't like it.
	return (is_frame && !no_rt) || (is_z && !no_ds && !frame_only);
}

void GSRendererHW::HandleManualDeswizzle()
{
	if (!m_vt.m_eq.z)
		return;

	// Check if it's doing manual deswizzling first (draws are 32x16), if they are, check if the Z is flat, if not,
	// we're gonna have to get creative and swap around the quandrants, but that's a TODO.
	GSVertex* v = &m_vertex->buff[0];
	GSIndexBuff& idx_buff = *m_index;
	// Check for page quadrant and compare it to the quadrant from the verts, if it does match then we need to do correction.
	const GSVector2i page_quadrant = GSLocalMemory::m_psm[m_cached_ctx.FRAME.PSM].pgs / 2;

	if (PRIM->FST)
	{
		for (u32 i = 0; i < idx_buff.tail; i += 2)
		{
			const u32 index_first = idx_buff.buff[i];
			const u32 index_last = idx_buff.buff[i + 1];

			if ((abs((v[index_last].U) - (v[index_first].U)) >> 4) != page_quadrant.x || (abs((v[index_last].V) - (v[index_first].V)) >> 4) != page_quadrant.y)
				return;
		}
	}
	else
	{
		for (u32 i = 0; i < idx_buff.tail; i += 2)
		{
			const u32 index_first = idx_buff.buff[i];
			const u32 index_last = idx_buff.buff[i + 1];
			const u32 x = abs(((v[index_last].ST.S / v[index_last].RGBAQ.Q) * (1 << m_context->TEX0.TW)) - ((v[index_first].ST.S / v[index_first].RGBAQ.Q) * (1 << m_context->TEX0.TW)));
			const u32 y = abs(((v[index_last].ST.T / v[index_last].RGBAQ.Q) * (1 << m_context->TEX0.TH)) - ((v[index_first].ST.T / v[index_first].RGBAQ.Q) * (1 << m_context->TEX0.TH)));

			if (x != static_cast<u32>(page_quadrant.x) || y != static_cast<u32>(page_quadrant.y))
				return;
		}
	}

	GSVector4i tex_rect = GSVector4i(m_vt.m_min.t.x, m_vt.m_min.t.y, m_vt.m_max.t.x, m_vt.m_max.t.y);
	ReplaceVerticesWithSprite(m_r, tex_rect, GSVector2i(1 << m_cached_ctx.TEX0.TW, 1 << m_cached_ctx.TEX0.TH), m_context->scissor.in);
}

void GSRendererHW::InvalidateVideoMem(const GIFRegBITBLTBUF& BITBLTBUF, const GSVector4i& r)
{
	// printf("HW: [%d] InvalidateVideoMem %d,%d - %d,%d %05x (%d)\n", static_cast<int>(g_perfmon.GetFrame()), r.left, r.top, r.right, r.bottom, static_cast<int>(BITBLTBUF.DBP), static_cast<int>(BITBLTBUF.DPSM));

	ForjaClearOnce::Forget(m_mem.GetOffset(BITBLTBUF.DBP, BITBLTBUF.DBW, BITBLTBUF.DPSM), r); // 378 in the app

	// This is gross, but if the EE write loops, we need to split it on the 2048 border.
	GSVector4i rect = r;
	bool loop_h = false;
	bool loop_w = false;
	if (r.w > 2048)
	{
		rect.w = 2048;
		loop_h = true;
	}
	if (r.z > 2048)
	{
		rect.z = 2048;
		loop_w = true;
	}
	if (loop_h || loop_w)
	{
		g_texture_cache->InvalidateVideoMem(m_mem.GetOffset(BITBLTBUF.DBP, BITBLTBUF.DBW, BITBLTBUF.DPSM), rect);
		if (loop_h)
		{
			rect.y = 0;
			rect.w = r.w - 2048;
		}
		if (loop_w)
		{
			rect.x = 0;
			rect.z = r.z - 2048;
		}
		g_texture_cache->InvalidateVideoMem(m_mem.GetOffset(BITBLTBUF.DBP, BITBLTBUF.DBW, BITBLTBUF.DPSM), rect);
	}
	else
		g_texture_cache->InvalidateVideoMem(m_mem.GetOffset(BITBLTBUF.DBP, BITBLTBUF.DBW, BITBLTBUF.DPSM), r);
}

void GSRendererHW::InvalidateLocalMem(const GIFRegBITBLTBUF& BITBLTBUF, const GSVector4i& r, bool clut)
{
	// printf("HW: [%d] InvalidateLocalMem %d,%d - %d,%d %05x (%d)\n", static_cast<int>(g_perfmon.GetFrame()), r.left, r.top, r.right, r.bottom, static_cast<int>(BITBLTBUF.SBP), static_cast<int>(BITBLTBUF.SPSM));

	if (clut)
		return; // FIXME

	auto iter = m_draw_transfers.end();
	bool skip = false;
	// If the EE write overlaps the readback and was done since the last draw, there's no need to read it back.
	// Dog's life does this.
	while (iter != m_draw_transfers.begin())
	{
		--iter;

		if (!(iter->draw == s_n && BITBLTBUF.SBP == iter->blit.DBP && iter->blit.DPSM == BITBLTBUF.SPSM && r.eq(iter->rect)))
			continue;

		g_texture_cache->InvalidateVideoMem(m_mem.GetOffset(BITBLTBUF.SBP, BITBLTBUF.SBW, BITBLTBUF.SPSM), r);
		skip = true;
		break;
	}

	if (!skip)
	{
		const bool recursive_copy = (BITBLTBUF.SBP == BITBLTBUF.DBP) && (m_env.TRXDIR.XDIR == 2);
		g_texture_cache->InvalidateLocalMem(m_mem.GetOffset(BITBLTBUF.SBP, BITBLTBUF.SBW, BITBLTBUF.SPSM), r, recursive_copy);
	}
}

void GSRendererHW::Move()
{
	if (m_mv && m_mv(*this))
	{
		// Handled by HW hack.
		return;
	}

	if (m_env.TRXDIR.XDIR == 3)
		return;

	const int sx = m_env.TRXPOS.SSAX;
	const int sy = m_env.TRXPOS.SSAY;
	const int dx = m_env.TRXPOS.DSAX;
	const int dy = m_env.TRXPOS.DSAY;

	const int w = m_env.TRXREG.RRW;
	const int h = m_env.TRXREG.RRH;
	GL_CACHE("HW: Starting Move! 0x%x W:%d F:%s => 0x%x W:%d F:%s (DIR %d%d), sPos(%d %d) dPos(%d %d) size(%d %d) draw %lld",
		m_env.BITBLTBUF.SBP, m_env.BITBLTBUF.SBW, GSUtil::GetPSMName(m_env.BITBLTBUF.SPSM),
		m_env.BITBLTBUF.DBP, m_env.BITBLTBUF.DBW, GSUtil::GetPSMName(m_env.BITBLTBUF.DPSM),
		m_env.TRXPOS.DIRX, m_env.TRXPOS.DIRY,
		sx, sy, dx, dy, w, h, s_n);
	if (g_texture_cache->Move(m_env.BITBLTBUF.SBP, m_env.BITBLTBUF.SBW, m_env.BITBLTBUF.SPSM, sx, sy,
			m_env.BITBLTBUF.DBP, m_env.BITBLTBUF.DBW, m_env.BITBLTBUF.DPSM, dx, dy, w, h))
	{
		if (ForjaParejo::On()) // 569 in the app: whether the cache can do it depends on the resolution; what the game reads later can't
		{
			ForjaClearOnce::Forget(m_mem.GetOffset(m_env.BITBLTBUF.DBP, m_env.BITBLTBUF.DBW, m_env.BITBLTBUF.DPSM), GSVector4i(dx, dy, dx + w, dy + h));
			m_forja_move_memory_only = true;
			GSRenderer::Move();
			m_forja_move_memory_only = false;
		}
		m_env.TRXDIR.XDIR = 3;
		// Handled entirely in TC, no need to update local memory.
		return;
	}

	GSRenderer::Move();
}

u16 GSRendererHW::Interpolate_UV(float alpha, int t0, int t1)
{
	const float t = (1.0f - alpha) * t0 + alpha * t1;
	return static_cast<u16>(t) & ~0xF; // cheap rounding
}

float GSRendererHW::alpha0(int L, int X0, int X1)
{
	const int x = (X0 + 15) & ~0xF; // Round up
	return static_cast<float>(x - X0) / static_cast<float>(L);
}

float GSRendererHW::alpha1(int L, int X0, int X1)
{
	const int x = (X1 - 1) & ~0xF; // Round down. Note -1 because right pixel isn't included in primitive so 0x100 must return 0.
	return static_cast<float>(x - X0) / static_cast<float>(L);
}

void GSRendererHW::SwSpriteRender()
{
	PS4_GS_SCOPE(SWSprite);
	// Supported drawing attributes
	pxAssert(PRIM->PRIM == GS_TRIANGLESTRIP || PRIM->PRIM == GS_SPRITE);
	pxAssert(!PRIM->FGE); // No FOG
	pxAssert(!PRIM->AA1); // No antialiasing
	pxAssert(!PRIM->FIX); // Normal fragment value control

	pxAssert(!m_draw_env->DTHE.DTHE); // No dithering

	pxAssert(!m_cached_ctx.TEST.ATE); // No alpha test
	pxAssert(!m_cached_ctx.TEST.DATE); // No destination alpha test
	pxAssert(!m_cached_ctx.DepthRead() && !m_cached_ctx.DepthWrite()); // No depth handling

	pxAssert(!m_cached_ctx.TEX0.CSM); // No CLUT usage

	pxAssert(!m_draw_env->PABE.PABE); // No PABE

	// PSMCT32 pixel format
	pxAssert(!PRIM->TME || m_cached_ctx.TEX0.PSM == PSMCT32);
	pxAssert(m_cached_ctx.FRAME.PSM == PSMCT32);

	// No rasterization required
	pxAssert(PRIM->PRIM == GS_SPRITE
		|| ((PRIM->IIP || m_vt.m_eq.rgba == 0xffff)
			&& m_vt.m_eq.z == 0x1
			&& (!PRIM->TME || PRIM->FST || m_vt.m_eq.q == 0x1)));  // Check Q equality only if texturing enabled and STQ coords used

	const bool texture_mapping_enabled = PRIM->TME;

	const GSVector4i r = m_r;

#ifndef NDEBUG
	const int tw = 1 << m_cached_ctx.TEX0.TW;
	const int th = 1 << m_cached_ctx.TEX0.TH;
	const float meas_tw = m_vt.m_max.t.x - m_vt.m_min.t.x;
	const float meas_th = m_vt.m_max.t.y - m_vt.m_min.t.y;
	pxAssert(!PRIM->TME || (abs(meas_tw - r.width()) <= SSR_UV_TOLERANCE && abs(meas_th - r.height()) <= SSR_UV_TOLERANCE)); // No input texture min/mag, if any.
	pxAssert(!PRIM->TME || (abs(m_vt.m_min.t.x) <= SSR_UV_TOLERANCE && abs(m_vt.m_min.t.y) <= SSR_UV_TOLERANCE && abs(meas_tw - tw) <= SSR_UV_TOLERANCE && abs(meas_th - th) <= SSR_UV_TOLERANCE)); // No texture UV wrap, if any.
#endif

	GIFRegTRXPOS trxpos = {};

	trxpos.DSAX = r.x;
	trxpos.DSAY = r.y;
	trxpos.SSAX = static_cast<int>(m_vt.m_min.t.x / 2) * 2; // Rounded down to closest even integer.
	trxpos.SSAY = static_cast<int>(m_vt.m_min.t.y / 2) * 2;

	pxAssert(r.x % 2 == 0 && r.y % 2 == 0);

	GIFRegTRXREG trxreg = {};

	trxreg.RRW = r.width();
	trxreg.RRH = r.height();

	pxAssert(r.width() % 2 == 0 && r.height() % 2 == 0);

	// SW rendering code, mainly taken from GSState::Move(), TRXPOS.DIR{X,Y} management excluded

	const int sx = trxpos.SSAX;
	int sy = trxpos.SSAY;
	const int dx = trxpos.DSAX;
	int dy = trxpos.DSAY;
	const int w = trxreg.RRW;
	const int h = trxreg.RRH;

	GL_INS("HW: SwSpriteRender: Dest 0x%x W:%d F:%s, size(%d %d)", m_cached_ctx.FRAME.Block(), m_cached_ctx.FRAME.FBW, GSUtil::GetPSMName(m_cached_ctx.FRAME.PSM), w, h);

	const GSOffset spo = m_mem.GetOffset(m_context->TEX0.TBP0, m_context->TEX0.TBW, m_context->TEX0.PSM);
	const GSOffset& dpo = m_context->offset.fb;

	const bool alpha_blending_enabled = NeedsBlending();

	const GSVertex& v = m_index->tail > 0 ? m_vertex->buff[m_index->buff[m_index->tail - 1]] : GSVertex(); // Last vertex if any.
	const GSVector4i vc = GSVector4i(v.RGBAQ.R, v.RGBAQ.G, v.RGBAQ.B, v.RGBAQ.A) // 0x000000AA000000BB000000GG000000RR
	                          .ps32();                                           // 0x00AA00BB00GG00RR00AA00BB00GG00RR

	const GSVector4i a_mask = GSVector4i::xff000000().u8to16();                  // 0x00FF00000000000000FF000000000000

	const bool fb_mask_enabled = m_cached_ctx.FRAME.FBMSK != 0x0;
	const GSVector4i fb_mask = GSVector4i(m_cached_ctx.FRAME.FBMSK).u8to16();    // 0x00AA00BB00GG00RR00AA00BB00GG00RR

	const u8 tex0_tfx = m_cached_ctx.TEX0.TFX;
	const u8 tex0_tcc = m_cached_ctx.TEX0.TCC;
	const u8 alpha_a = m_context->ALPHA.A;
	const u8 alpha_b = m_context->ALPHA.B;
	const u8 alpha_c = m_context->ALPHA.C;
	const u8 alpha_d = m_context->ALPHA.D;
	const u8 alpha_fix = m_context->ALPHA.FIX;

	if (texture_mapping_enabled)
		g_texture_cache->InvalidateLocalMem(spo, GSVector4i(sx, sy, sx + w, sy + h));
	ForjaClearOnce::Reset(); // 378 in the app
	constexpr bool invalidate_local_mem_before_fb_read = false;
	if (invalidate_local_mem_before_fb_read && (alpha_blending_enabled || fb_mask_enabled))
		g_texture_cache->InvalidateLocalMem(dpo, m_r);

	for (int y = 0; y < h; y++, ++sy, ++dy)
	{
		u32* vm = m_mem.vm32();
		const GSOffset::PAHelper spa = spo.paMulti(sx, sy);
		const GSOffset::PAHelper dpa = dpo.paMulti(dx, dy);

		pxAssert(w % 2 == 0);

		for (int x = 0; x < w; x += 2)
		{
			u32* di = &vm[dpa.value(x)];
			pxAssert(di + 1 == &vm[dpa.value(x + 1)]); // Destination pixel pair is adjacent in memory

			GSVector4i sc = {};
			if (texture_mapping_enabled)
			{
				const u32* si = &vm[spa.value(x)];
				// Read 2 source pixel colors
				pxAssert(si + 1 == &vm[spa.value(x + 1)]); // Source pixel pair is adjacent in memory
				sc = GSVector4i::loadl(si).u8to16(); // 0x00AA00BB00GG00RR00aa00bb00gg00rr

				// Apply TFX
				pxAssert(tex0_tfx == 0 || tex0_tfx == 1);
				if (tex0_tfx == 0)
					sc = sc.mul16l(vc).srl16<7>().clamp8(); // clamp((sc * vc) >> 7, 0, 255), srl16 is ok because 16 bit values are unsigned

				if (tex0_tcc == 0)
					sc = sc.blend(vc, a_mask);
			}
			else
				sc = vc;

			// No FOG

			GSVector4i dc0 = {};
			GSVector4i dc = {};

			if (alpha_blending_enabled || fb_mask_enabled)
			{
				// Read 2 destination pixel colors
				dc0 = GSVector4i::loadl(di).u8to16(); // 0x00AA00BB00GG00RR00aa00bb00gg00rr
			}

			if (alpha_blending_enabled)
			{
				// Blending
				const GSVector4i A = alpha_a == 0 ? sc : alpha_a == 1 ? dc0 : GSVector4i::zero();
				const GSVector4i B = alpha_b == 0 ? sc : alpha_b == 1 ? dc0 : GSVector4i::zero();
				const GSVector4i C = alpha_c == 2 ? GSVector4i(alpha_fix).xxxx().ps32()
				                                  : (alpha_c == 0 ? sc : dc0).yyww()      // 0x00AA00BB00AA00BB00aa00bb00aa00bb
				                                                             .srl32<16>() // 0x000000AA000000AA000000aa000000aa
				                                                             .ps32()      // 0x00AA00AA00aa00aa00AA00AA00aa00aa
				                                                             .xxyy();     // 0x00AA00AA00AA00AA00aa00aa00aa00aa
				const GSVector4i D = alpha_d == 0 ? sc : alpha_d == 1 ? dc0 : GSVector4i::zero();
				dc = A.sub16(B).mul16l(C).sra16<7>().add16(D); // (((A - B) * C) >> 7) + D, must use sra16 due to signed 16 bit values.
				// dc alpha channels (dc.u16[3], dc.u16[7]) dirty
			}
			else
				dc = sc;

			// No dithering

			// Clamping
			if (m_draw_env->COLCLAMP.CLAMP)
				dc = dc.clamp8(); // clamp(dc, 0, 255)
			else
				dc = dc.sll16<8>().srl16<8>(); // Mask, lower 8 bits enabled per channel

			// No Alpha Correction
			pxAssert(m_context->FBA.FBA == 0);
			dc = dc.blend(sc, a_mask);
			// dc alpha channels valid

			// Frame buffer mask
			if (fb_mask_enabled)
				dc = dc.blend(dc0, fb_mask);

			// Store 2 pixel colors
			dc = dc.pu16(GSVector4i::zero()); // 0x0000000000000000AABBGGRRaabbggrr
			GSVector4i::storel(di, dc);
		}
	}

	g_texture_cache->InvalidateVideoMem(dpo, m_r);
}

bool GSRendererHW::CanUseSwSpriteRender()
{
	const GSVector4i r = m_r;
	if (r.x % 2 != 0 || r.y % 2 != 0)
		return false; // Even offset.
	const int w = r.width();
	const int h = r.height();
	if (w % 2 != 0 || h % 2 != 0)
		return false; // Even size.
	if (w > 64 || h > 64)
		return false; // Small draw.
	if (PRIM->PRIM != GS_SPRITE
		&& ((PRIM->IIP && m_vt.m_eq.rgba != 0xffff)
			|| (PRIM->TME && !PRIM->FST && m_vt.m_eq.q != 0x1)
			|| m_vt.m_eq.z != 0x1)) // No rasterization
		return false;
	if (m_vt.m_primclass != GS_TRIANGLE_CLASS && m_vt.m_primclass != GS_SPRITE_CLASS) // Triangle or sprite class prims
		return false;
	if (PRIM->PRIM != GS_TRIANGLESTRIP && PRIM->PRIM != GS_SPRITE) // Triangle strip or sprite draw
		return false;
	if (m_vt.m_primclass == GS_TRIANGLE_CLASS && (PRIM->PRIM != GS_TRIANGLESTRIP || m_vertex->tail != 4)) // If triangle class, strip draw with 4 vertices (two prims, emulating single sprite prim)
		return false;
	// TODO If GS_TRIANGLESTRIP draw, check that the draw is axis aligned
	if (m_vt.m_primclass == GS_SPRITE_CLASS && (PRIM->PRIM != GS_SPRITE || m_vertex->tail != 2)) // If sprite class, sprite draw with 2 vertices (one prim)
		return false;
	if (m_cached_ctx.DepthRead() || m_cached_ctx.DepthWrite()) // No depth handling
		return false;
	if (m_cached_ctx.FRAME.PSM != PSMCT32) // Frame buffer format is 32 bit color
		return false;
	if (PRIM->TME)
	{
		// Texture mapping enabled

		if (m_cached_ctx.TEX0.PSM != PSMCT32) // Input texture format is 32 bit color
			return false;
		if (IsMipMapDraw()) // No mipmapping.
			return false;
		const int tw = 1 << m_cached_ctx.TEX0.TW;
		const int th = 1 << m_cached_ctx.TEX0.TH;
		const float meas_tw = m_vt.m_max.t.x - m_vt.m_min.t.x;
		const float meas_th = m_vt.m_max.t.y - m_vt.m_min.t.y;
		if (abs(m_vt.m_min.t.x) > SSR_UV_TOLERANCE ||
			abs(m_vt.m_min.t.y) > SSR_UV_TOLERANCE ||
			abs(meas_tw - tw) > SSR_UV_TOLERANCE ||
			abs(meas_th - th) > SSR_UV_TOLERANCE) // No UV wrapping.
			return false;
		if (abs(meas_tw - w) > SSR_UV_TOLERANCE || abs(meas_th - h) > SSR_UV_TOLERANCE) // No texture width or height mag/min.
			return false;
	}

	// The draw call is a good candidate for using the SwSpriteRender to replace the GPU draw
	// However, some draw attributes might not be supported yet by the SwSpriteRender,
	// so if any bug occurs in using it, enabling debug build would probably
	// make failing some of the assertions used in the SwSpriteRender to highlight its limitations.
	// In that case, either the condition can be added here to discard the draw, or the
	// SwSpriteRender can be improved by adding the missing features.
	return true;
}

template <bool linear>
void GSRendererHW::RoundSpriteOffset()
{
//#define DEBUG_U
//#define DEBUG_V
#if defined(DEBUG_V) || defined(DEBUG_U)
	bool debug = linear;
#endif
	const u32 count = m_vertex->next;
	GSVertex* v = &m_vertex->buff[0];

	for (u32 i = 0; i < count; i += 2)
	{
		// Performance note: if it had any impact on perf, someone would port it to SSE (AKA GSVector)

		// Compute the coordinate of first and last texels (in native with a linear filtering)
		const int ox = m_context->XYOFFSET.OFX;
		const int X0 = v[i].XYZ.X - ox;
		const int X1 = v[i + 1].XYZ.X - ox;
		const int Lx = (v[i + 1].XYZ.X - v[i].XYZ.X);
		const float ax0 = alpha0(Lx, X0, X1);
		const float ax1 = alpha1(Lx, X0, X1);
		const u16 tx0 = Interpolate_UV(ax0, v[i].U, v[i + 1].U);
		const u16 tx1 = Interpolate_UV(ax1, v[i].U, v[i + 1].U);
#ifdef DEBUG_U
		if (debug)
		{
			fprintf(stderr, "HW: u0:%d and u1:%d\n", v[i].U, v[i + 1].U);
			fprintf(stderr, "HW: a0:%f and a1:%f\n", ax0, ax1);
			fprintf(stderr, "HW: :%d and t1:%d\n", tx0, tx1);
		}
#endif

		const int oy = m_context->XYOFFSET.OFY;
		const int Y0 = v[i].XYZ.Y - oy;
		const int Y1 = v[i + 1].XYZ.Y - oy;
		const int Ly = (v[i + 1].XYZ.Y - v[i].XYZ.Y);
		const float ay0 = alpha0(Ly, Y0, Y1);
		const float ay1 = alpha1(Ly, Y0, Y1);
		const u16 ty0 = Interpolate_UV(ay0, v[i].V, v[i + 1].V);
		const u16 ty1 = Interpolate_UV(ay1, v[i].V, v[i + 1].V);
#ifdef DEBUG_V
		if (debug)
		{
			fprintf(stderr, "HW: v0:%d and v1:%d\n", v[i].V, v[i + 1].V);
			fprintf(stderr, "HW: a0:%f and a1:%f\n", ay0, ay1);
			fprintf(stderr, "HW: t0:%d and t1:%d\n", ty0, ty1);
		}
#endif

#ifdef DEBUG_U
		if (debug)
			fprintf(stderr, "HW: GREP_BEFORE %d => %d\n", v[i].U, v[i + 1].U);
#endif
#ifdef DEBUG_V
		if (debug)
			fprintf(stderr, "HW: GREP_BEFORE %d => %d\n", v[i].V, v[i + 1].V);
#endif

#if 1
		// Use rounded value of the newly computed texture coordinate. It ensures
		// that sampling will remains inside texture boundary
		//
		// Note for bilinear: by definition it will never work correctly! A sligh modification
		// of interpolation migth trigger a discard (with alpha testing)
		// Let's use something simple that correct really bad case (for a couple of 2D games).
		// I hope it won't create too much glitches.
		if (linear)
		{
			const int Lu = v[i + 1].U - v[i].U;
			// Note 32 is based on taisho-mononoke
			if ((Lu > 0) && (Lu <= (Lx + 32)))
			{
				v[i + 1].U -= 8;
			}
		}
		else
		{
			if (tx0 <= tx1)
			{
				v[i].U = tx0;
				v[i + 1].U = tx1 + 16;
			}
			else
			{
				v[i].U = tx0 + 15;
				v[i + 1].U = tx1;
			}
		}
#endif
#if 1
		if (linear)
		{
			const int Lv = v[i + 1].V - v[i].V;
			if ((Lv > 0) && (Lv <= (Ly + 32)))
			{
				v[i + 1].V -= 8;
			}
		}
		else
		{
			if (ty0 <= ty1)
			{
				v[i].V = ty0;
				v[i + 1].V = ty1 + 16;
			}
			else
			{
				v[i].V = ty0 + 15;
				v[i + 1].V = ty1;
			}
		}
#endif

#ifdef DEBUG_U
		if (debug)
			fprintf(stderr, "HW: GREP_AFTER %d => %d\n\n", v[i].U, v[i + 1].U);
#endif
#ifdef DEBUG_V
		if (debug)
			fprintf(stderr, "HW: GREP_AFTER %d => %d\n\n", v[i].V, v[i + 1].V);
#endif
	}
}

// Orbis profiling: per-draw CPU time of the whole HW draw vs the GL submission part.
const GSDrawingContext* g_orbis_ctx; unsigned g_orbis_tme, g_orbis_prim, g_orbis_verts;
unsigned long long g_orbis_mark[5], g_orbis_draw_t0, g_orbis_m2[6], g_orbis_d[5], g_orbis_gap[6], g_orbis_gap_n, g_orbis_early_n, g_orbis_early_ticks;
// PS5 port (vk-285-85): the per-draw timing ([hwprof]/[drawsec]/[readprof]/[drawgap], ~20 rdtsc a draw and
// four lines printed and flushed from the GS thread every 20,000 draws: ~1-2% of the GS thread in
// vk-285-84's Shadow of the Colossus profile) only runs with the flag file flags/drawprof, read once.
extern bool OrbisFlag(const char* name);
static bool s_orbis_drawprof = false, s_orbis_drawprof_read = false;
static bool s_orbis_decal_modulate = false; // vk-285-118 (AI-assisted): the switch decal_modulate (EmulateTextureSampler), read with drawprof
static inline void OrbisDrawProfRead()
{
	// Read at the first draw (the game runs, the jailbreak is done), not at static init.
	if (!s_orbis_drawprof_read)
	{
		s_orbis_drawprof_read = true;
		s_orbis_drawprof = OrbisFlag("drawprof") || access("/data/ForjaSX2/vm-drawprof", F_OK) == 0; // Forja SX2 (compilation 47)
		s_orbis_decal_modulate = OrbisFlag("decal_modulate"); // vk-285-118
	}
}
bool GSRendererHW::OrbisDecalAsModulate()
{
	OrbisDrawProfRead();
	return s_orbis_decal_modulate;
}
// A DECAL draw turned into MODULATE: its vertex colours become 128 (and the alpha too when the texture gives it).
void GSRendererHW::OrbisDecalFixVerts()
{
	if (!m_orbis_decal_fix)
		return;
	const bool alpha = m_orbis_decal_fix == 2;
	m_orbis_decal_fix = 0;
	GSVertex* v = const_cast<GSVertex*>(m_conf.verts);
	for (u32 i = 0; i < m_conf.nverts; i++)
	{
		v[i].RGBAQ.R = 128;
		v[i].RGBAQ.G = 128;
		v[i].RGBAQ.B = 128;
		if (alpha)
			v[i].RGBAQ.A = 128;
	}
}
#define ORBIS_TSC() (s_orbis_drawprof ? __builtin_ia32_rdtsc() : 0ull)
// vk-285-90: the section marks store nothing without the drawprof flag (they did ~25 global stores per draw).
#define ORBIS_SEC_BEGIN() do { if (s_orbis_drawprof) [[unlikely]] g_orbis_t0 = __builtin_ia32_rdtsc(); } while (0)
#define ORBIS_SEC_END(n) do { if (s_orbis_drawprof) [[unlikely]] { const unsigned long long orbis_e = __builtin_ia32_rdtsc(); \
	g_orbis_sec[n] += orbis_e - g_orbis_t0; g_orbis_mark[n] = orbis_e; g_orbis_d[n] = orbis_e - g_orbis_t0; } } while (0)
#define ORBIS_M2(n) do { if (s_orbis_drawprof) [[unlikely]] g_orbis_m2[n] = __builtin_ia32_rdtsc(); } while (0)
unsigned long long g_orbis_t0, g_orbis_sec[5], g_orbis_read_ticks, g_orbis_read_n, g_orbis_draw_max, g_orbis_draw_slow;
unsigned long long g_orbis_hwdraw_ticks, g_orbis_hwdraw_n, g_orbis_renderhw_ticks, g_orbis_renderhw_n;
struct OrbisHwDrawTimer
{
	const unsigned long long t0 = OrbisStart(); // vk-285-90: nothing stored without the flag
	static unsigned long long OrbisStart()
	{
		OrbisDrawProfRead();
		if (!s_orbis_drawprof) [[likely]]
			return 0;
		g_orbis_draw_t0 = __builtin_ia32_rdtsc();
		g_orbis_mark[0] = g_orbis_mark[1] = g_orbis_mark[2] = g_orbis_mark[3] = g_orbis_mark[4] = 0;
		g_orbis_m2[0] = g_orbis_m2[1] = g_orbis_m2[2] = g_orbis_m2[3] = g_orbis_m2[4] = g_orbis_m2[5] = 0;
		g_orbis_d[0] = g_orbis_d[1] = g_orbis_d[2] = g_orbis_d[3] = g_orbis_d[4] = 0;
		return g_orbis_draw_t0;
	}
	~OrbisHwDrawTimer()
	{
		if (!s_orbis_drawprof) // vk-285-85
			return;
		{
			const unsigned long long end = ORBIS_TSC();
			if (g_orbis_mark[3] && g_orbis_mark[0] && g_orbis_mark[1] && g_orbis_mark[4])
			{
				g_orbis_gap[0] += g_orbis_mark[3] - g_orbis_d[3] - t0;               // prefix -> texminmax
				g_orbis_gap[1] += g_orbis_mark[0] - g_orbis_d[0] - g_orbis_mark[3];  // texminmax -> lookup src
				g_orbis_gap[2] += g_orbis_mark[1] - g_orbis_d[1] - g_orbis_mark[0];  // src -> rt (incl. ds a)
				g_orbis_gap[3] += g_orbis_mark[4] - g_orbis_d[4] - g_orbis_mark[1];  // rt -> DrawPrims (incl. ds b)
				g_orbis_gap[4] += end - g_orbis_mark[4];                             // after DrawPrims
				++g_orbis_gap_n;
			}
			else
			{
				++g_orbis_early_n;
				g_orbis_early_ticks += end - t0;
				static unsigned printed;
				if (end - t0 > 1596000ull && printed < 24)
				{
					++printed;
					auto rel = [&](unsigned long long m) { return m ? (m - t0) / 1596.0 : -1.0; };
					const GSDrawingContext* dc = g_orbis_ctx;
					printf("[earlydraw] us=%.0f badframe=%.0f old_rt=%.0f/%.0f sprite=%.0f m_r=%.0f texminmax=%.0f src=%.0f ds=%.0f rt=%.0f prims=%.0f | tme=%u prim=%u verts=%u fbp=%05x fbw=%u psm=%u zbp=%05x fbmsk=%08x\n",
						(end - t0) / 1596.0, rel(g_orbis_m2[0]), rel(g_orbis_m2[1]), rel(g_orbis_m2[2]), rel(g_orbis_m2[3]), rel(g_orbis_m2[4]),
						rel(g_orbis_mark[3]), rel(g_orbis_mark[0]), rel(g_orbis_mark[2]), rel(g_orbis_mark[1]), rel(g_orbis_mark[4]),
						g_orbis_tme, g_orbis_prim, g_orbis_verts,
						dc ? (unsigned)dc->FRAME.Block() : 0u, dc ? (unsigned)dc->FRAME.FBW : 0u, dc ? (unsigned)dc->FRAME.PSM : 0u,
						dc ? (unsigned)dc->ZBUF.Block() : 0u, dc ? (unsigned)dc->FRAME.FBMSK : 0u);
					fflush(stdout);
				}
			}
			if (end - t0 > 159600000ull)
			{
				auto rel = [&](unsigned long long m) { return m ? (m - t0) / 1596000.0 : -1.0; };
				printf("[slowdraw] total_ms=%.1f texminmax_end=%.1f src_end=%.1f ds_end=%.1f rt_end=%.1f drawprims_end=%.1f (-1 = not reached)\n",
					(end - t0) / 1596000.0, rel(g_orbis_mark[3]), rel(g_orbis_mark[0]), rel(g_orbis_mark[2]), rel(g_orbis_mark[1]), rel(g_orbis_mark[4]));
				printf("[slowdraw2] badframe_chk=%.1f before_old_rt=%.1f after_old_rt=%.1f sprite_tex=%.1f m_r=%.1f\n",
					rel(g_orbis_m2[0]), rel(g_orbis_m2[1]), rel(g_orbis_m2[2]), rel(g_orbis_m2[3]), rel(g_orbis_m2[4]));
				fflush(stdout);
			}
		}
		const unsigned long long orbis_dt = ORBIS_TSC() - t0;
		g_orbis_hwdraw_ticks += orbis_dt;
		if (orbis_dt > g_orbis_draw_max) g_orbis_draw_max = orbis_dt;
		if (orbis_dt > 1596000ull) ++g_orbis_draw_slow;
		if ((++g_orbis_hwdraw_n % 20000) == 0)
		{
			printf("[hwprof] draws=%llu hwdraw_us=%.1f renderhw_us=%.1f (renderhw calls=%llu) pcsx2_only_us=%.1f\n",
				g_orbis_hwdraw_n, g_orbis_hwdraw_ticks / 1596.0 / 20000.0,
				g_orbis_renderhw_n ? g_orbis_renderhw_ticks / 1596.0 / (double)g_orbis_renderhw_n : 0.0, g_orbis_renderhw_n,
				(g_orbis_hwdraw_ticks - g_orbis_renderhw_ticks) / 1596.0 / 20000.0);
			fflush(stdout);
			printf("[drawsec] us/draw: lookup_src=%.1f lookup_rt=%.1f lookup_ds=%.1f texminmax=%.1f drawprims=%.1f\n",
				g_orbis_sec[0] / 1596.0 / 20000.0, g_orbis_sec[1] / 1596.0 / 20000.0, g_orbis_sec[2] / 1596.0 / 20000.0,
				g_orbis_sec[3] / 1596.0 / 20000.0, g_orbis_sec[4] / 1596.0 / 20000.0);
			printf("[readprof] reads=%llu read_us/draw=%.1f read_avg_us=%.1f | draw_max_ms=%.2f draws_over_1ms=%llu\n",
				g_orbis_read_n, g_orbis_read_ticks / 1596.0 / 20000.0,
				g_orbis_read_n ? g_orbis_read_ticks / 1596.0 / (double)g_orbis_read_n : 0.0,
				g_orbis_draw_max / 1596000.0, g_orbis_draw_slow);
			g_orbis_read_ticks = g_orbis_read_n = g_orbis_draw_max = g_orbis_draw_slow = 0;
			{
				const double gn = g_orbis_gap_n ? (double)g_orbis_gap_n : 1.0;
				printf("[drawgap] full=%llu us: prefix=%.1f pre_src=%.1f src_to_rt=%.1f rt_to_prims=%.1f tail=%.1f | early=%llu early_avg_us=%.1f\n",
					g_orbis_gap_n, g_orbis_gap[0] / 1596.0 / gn, g_orbis_gap[1] / 1596.0 / gn, g_orbis_gap[2] / 1596.0 / gn,
					g_orbis_gap[3] / 1596.0 / gn, g_orbis_gap[4] / 1596.0 / gn, g_orbis_early_n,
					g_orbis_early_n ? g_orbis_early_ticks / 1596.0 / (double)g_orbis_early_n : 0.0);
				for (auto& v : g_orbis_gap) v = 0;
				g_orbis_gap_n = g_orbis_early_n = g_orbis_early_ticks = 0;
			}
			for (auto& v : g_orbis_sec) v = 0;
			g_orbis_hwdraw_ticks = g_orbis_renderhw_ticks = g_orbis_renderhw_n = 0;
		}
	}
};

// Forja SX2 (compilation 47): set while "Saltar cuadros" leaves a frame of the game out (ps4/core/GSRendererPS4.cpp, VSync).
// Compilation 62: g_forja_gs_skip_tracking while VSync follows what each framebuffer holds, through ForjaGsSkipNote.
extern bool g_forja_gs_skip_drawing;
extern bool g_forja_gs_skip_tracking;
// Forja 1.06: pcsx2/GS/GSState.cpp, FlushPrim: the vertex trace's sampled cost and the draws left out before it.
extern u64 g_forja_trace_ticks;
extern u32 g_forja_trace_samples;
extern u32 g_forja_early_left_out;
extern bool ForjaGsSkipDraw(u32 fbp); // compilation 66: notes the draw, and whether it is left out (a frame's first ones never)
extern bool ForjaGsSkipIsDisplayBuffer(u32 fbp);

// Forja SX2 (compilation 51): the GS filter, the VU1 filter's twin for the games the GS holds back (L3+R3 > Extras, main.cpp).
// Draws are grouped by what they draw into and with: the framebuffer, the texture (or none), points, lines, triangles or
// sprites, and whether they blend. A group the player leaves out isn't drawn, and its GS time is saved. Dragon Ball Z Budokai
// Tenkaichi 4 (2026-10-18) sends ~2,150 draws a frame in its fights at ~25 us each on the PS4 (45 % speed), and leaving out
// its VU1 program 0318 did not take a single draw away. The menu offers the last ~5 s's eight costliest groups.
// A group's key: FRAME.FBP << 17 | TEX0.TBP0 (0x3fff without a texture) << 3 | primitive class << 1 | ABE.
// Compilation 52: the framebuffers the TV shows (DISPFB) are one, FBP 0x1ff ("la pantalla"). Dragon Ball draws a frame into
// 00000 and the next into 00e00 (its double buffer), so in build 51 every group showed twice, and leaving one out took it
// away from every other frame only. Its texture 03d40 was ~60 % of the draws: ~8,600 a second into each of the two, and
// leaving out just the half in 00000 took the GS from ~31 to ~20 ms a refresh and the speed from ~47 to ~79 % (2026-10-18).
// Compilation 54: 64-bit keys that also hold the texture's format and size: bit 63 (the mark: builds 51-53 keys in a player's
// GSQuitar have none and are dropped) | FBP << 31 | TBP0 << 17 | PSM << 11 | TW << 7 | TH << 3 | class << 1 | ABE, with TBP0
// 0x3fff, PSM 0x3f and TW = TH = 15 without a texture. God of War II (2026-10-18) puts different textures at one address in
// turn (03300 held a 256x256 8-bit one and a 512x256 4-bit one): one group took away Kratos's body and turned the Colossus
// from yellow to blue.
extern void ProbeLog(const char* format, ...);
std::atomic<u64> g_forja_gs_filter[16];
std::atomic<u32> g_forja_gs_filter_count{0};
std::atomic<u64> g_forja_gs_top[8];
std::atomic<u32> g_forja_gs_top_info[8]; // share of the draw time in permille << 16 | draws a second (65535 at most)
std::atomic<u32> g_forja_gs_top_count{0};
// Forja SX2 (compilation 55): draw fingerprints ("huellas"), effects found by what their draws look like and not by where they
// are, so one rule holds for every game drawn the same way, any copy, region or scene (Joseph, 2026-10-18: "que todo sea
// nativo del emulador para aplicar a cualquier juego con los mismos esquemas"). Each draw gets a descriptor (below, in Draw):
// bit 0 into the picture the TV shows, 1 textured, 2-7 PSM, 8-9 TFX, 10 TCC, 11 ABE, 12-19 ALPHA (A | B << 2 | C << 4 |
// D << 6), 20-21 primitive class, 22 writes depth, 23-26 TW, 27-30 TH. A rule (main.cpp reads them from huellas.ini) is a
// mask and up to four values: a draw matches when its descriptor under the mask is one of them. The menu offers a rule as a
// patch where it is found; the ones the player turns on aren't drawn. The first one: Dragon Ball Z Budokai Tenkaichi's
// characters' shading layer (an 8-bit texture as a decal, blended, triangles, into the picture): ~12,000 draws a second and
// 30-50 % of the GS in the BT4 mod's fights; left out, 80-92 % speed instead of ~45 %, with less detail on the clothes.
ForjaGsRule g_forja_gs_rules[16]; // pcsx2/ForjaGsRules.h
std::atomic<u32> g_forja_gs_rule_count{0};
std::atomic<u32> g_forja_gs_rules_off{0}; // a bit per rule: the player left it out
std::atomic<u32> g_forja_gs_rule_share[16]; // permille of the GS's draw time in the last ~5 s

// Forja SX2 (compilation 80): every draw the GS has made, for the session's scenes: ps4/vm/HostVM.cpp takes what it grew by in
// its 5 s window (SessionStats.h). Written only by the GS thread, so a plain load and store.
std::atomic<u64> g_forja_gs_draws_total{0};
// Forja SX2 (compilation 85): the GameDB's software draws (GSRendererHWMultiISA.cpp, SwPrimRender): how many, and the GS thread's
// TSC ticks in them, for HostVM.cpp's "Software draws" line. Guitar Hero III's crowd: ~28 ms a pass on 3 threads, ~36 on one.
unsigned long long g_forja_sw_draws = 0, g_forja_sw_ticks = 0;

namespace
{
	struct ForjaGsGroup
	{
		u64 key;
		u32 draws;
		u64 ticks;
		// Compilation 52: what its draws look like (from the timed ones), for the session's analysis.
		u32 psm, tw, th, tfx, tcc, alpha;
		u64 desc; // compilation 55: its fingerprint descriptor, to write rules from any game's log
		u32 cbp[4]; // the CLUT addresses seen, + 1 (0 = empty)
		u32 palettes; // how many different ones (5 = more than 4): an 8- or 4-bit texture with other colours
	};
	// Open addressing; a scene has tens of groups. Compilation 53: 2048 slots and 64 probes, and the draws that found no slot
	// are counted: late in a build 52 session the ~14,000 draws a second of Dragon Ball's 03d40 left the list while the speed
	// stayed the same, as if they belonged to no group.
	constexpr u32 FORJA_GS_GROUPS = 2048;
	constexpr u32 FORJA_GS_SAMPLE = 8; // one draw in 8 is timed (two rdtsc) and counts for 8
	ForjaGsGroup s_forja_gs_groups[FORJA_GS_GROUPS];
	u32 s_forja_gs_draw_number = 0;
	u64 s_forja_gs_since = 0;
	u32 s_forja_gs_draws = 0;
	u32 s_forja_gs_left_out = 0;
	u32 s_forja_gs_lost = 0; // draws without a slot (compilation 53)
	u64 s_forja_rule_ticks[16] = {}; // compilation 55: each rule's timed draws
	u32 s_forja_rule_draws[16] = {};
	u32 s_forja_rule_left_out = 0;

	ForjaGsGroup* ForjaGsGroupOf(u64 key)
	{
		u32 slot = static_cast<u32>((key * 0x9E3779B97F4A7C15ull) >> 53);
		for (u32 probe = 0; probe < 64; probe++, slot = (slot + 1) & (FORJA_GS_GROUPS - 1))
		{
			ForjaGsGroup& group = s_forja_gs_groups[slot];
			if (group.draws == 0)
			{
				group.key = key;
				return &group;
			}
			if (group.key == key)
				return &group;
		}
		return nullptr;
	}

	void ForjaGsGroupsLog(u64 now)
	{
		const double seconds = static_cast<double>(now - s_forja_gs_since) / 1600000000.0; // the PS4's TSC runs at ~1.6 GHz
		s_forja_gs_since = now;
		u64 total = 0;
		for (const ForjaGsGroup& group : s_forja_gs_groups)
			total += group.ticks;
		if (total > 0 && seconds > 0.0)
		{
			// The 8 costliest, highest first (insertion into a short sorted list), as the VU1's programs (MTVU.cpp).
			unsigned top[8] = {};
			unsigned found = 0;
			for (unsigned i = 0; i < FORJA_GS_GROUPS; i++)
			{
				const u64 ticks = s_forja_gs_groups[i].ticks;
				if (ticks == 0 || (found == 8 && ticks <= s_forja_gs_groups[top[7]].ticks))
					continue;
				unsigned at = found < 8 ? found : 7;
				while (at > 0 && s_forja_gs_groups[top[at - 1]].ticks < ticks)
				{
					top[at] = top[at - 1];
					at--;
				}
				top[at] = i;
				if (found < 8)
					found++;
			}
			static constexpr char prim_names[] = {'P', 'L', 'T', 'S'};
			const auto psm_name = [](u32 psm) -> const char* {
				switch (psm)
				{
					case 0x00: return "C32";
					case 0x01: return "C24";
					case 0x02: return "C16";
					case 0x0a: return "C16S";
					case 0x13: return "T8";
					case 0x14: return "T4";
					case 0x1b: return "T8H";
					case 0x24: return "T4HL";
					case 0x2c: return "T4HH";
					default: return psm >= 0x30 ? "Z" : "?";
				}
			};
			char line[900];
			u32 groups = 0;
			for (const ForjaGsGroup& group : s_forja_gs_groups)
				groups += group.draws != 0 ? 1u : 0u;
			int len = std::snprintf(line, sizeof(line),
				"GS groups: draws_per_s=%.0f left_out_per_s=%.0f groups=%u lost_per_s=%.0f top8(fb/tex:psm:size/prim=share/draws_per_s):",
				s_forja_gs_draws / seconds, s_forja_gs_left_out / seconds, groups, s_forja_gs_lost / seconds);
			// Compilation 55: each fingerprint rule's share (published for the menu) and the draws they left out.
			const u32 rules = std::min(g_forja_gs_rule_count.load(std::memory_order_acquire), 16u);
			len += std::snprintf(line + len, sizeof(line) - len, " rules_left_out_per_s=%.0f", s_forja_rule_left_out / seconds);
			// Forja 1.06: what a draw's vertex trace costs (FlushPrim, before Draw), and how many draws went before it: their
			// count times that cost is what leaving them out early saves.
			len += std::snprintf(line + len, sizeof(line) - len, " vertex_trace_us=%.2f early_left_out_per_s=%.0f",
				g_forja_trace_samples ? static_cast<double>(g_forja_trace_ticks) / g_forja_trace_samples / 1600.0 : 0.0,
				g_forja_early_left_out / seconds);
			// Forja 1.06: what a drawn draw costs the GS thread on average (the groups' timed draws, one in 8 counting for 8): the
			// figure the "Dibujo rápido" project has to bring down (Dragon Ball: ~26 us, 2026-10-18).
			len += std::snprintf(line + len, sizeof(line) - len, " us_per_draw=%.1f",
				s_forja_gs_draws ? static_cast<double>(total) / s_forja_gs_draws / 1600.0 : 0.0);
			for (u32 i = 0; i < rules && len > 0 && len < static_cast<int>(sizeof(line)); i++)
			{
				const u32 permille = static_cast<u32>(std::min<u64>(s_forja_rule_ticks[i] * 1000 / total, 1000));
				g_forja_gs_rule_share[i].store(permille, std::memory_order_relaxed);
				len += std::snprintf(line + len, sizeof(line) - len, " rule%u=%.1f%%/%.0f", i, permille / 10.0, s_forja_rule_draws[i] / seconds);
			}
			for (unsigned k = 0; k < found && len > 0 && len < static_cast<int>(sizeof(line)); k++)
			{
				const ForjaGsGroup& group = s_forja_gs_groups[top[k]];
				const u32 fbp = static_cast<u32>(group.key >> 31) & 0x1ffu;
				const u32 tbp = static_cast<u32>(group.key >> 17) & 0x3fffu;
				char tex[32] = "-";
				if (tbp != 0x3fffu)
					std::snprintf(tex, sizeof(tex), "%05x:%s:%ux%u", tbp, psm_name(static_cast<u32>(group.key >> 11) & 0x3fu),
						1u << (static_cast<u32>(group.key >> 7) & 0xfu), 1u << (static_cast<u32>(group.key >> 3) & 0xfu));
				char fb[8] = "pant";
				if (fbp != 0x1ffu)
					std::snprintf(fb, sizeof(fb), "%05x", fbp << 5);
				len += std::snprintf(line + len, sizeof(line) - len, " %s/%s/%c%s=%.1f%%/%.0f", fb, tex,
					prim_names[(group.key >> 1) & 3u], (group.key & 1u) ? "+" : "",
					static_cast<double>(group.ticks) * 100.0 / static_cast<double>(total), group.draws / seconds);
			}
			ProbeLog("%s\n", line);
#if defined(PCSX2_PS4)
			// Compilation 128: why the draws were split (GSState.cpp), per second: the cuts by the registers that changed (one cut can
			// count for several), and the draws flushed for another reason.
			{
				static constexpr const char* reg_names[20] = {"alpha", "clamp", "colclamp", "dimx", "dthe", "fba", "fogcol", "frame",
					"miptbp1", "miptbp2", "pabe", "prim", "scanmsk", "scissor", "test", "tex0", "tex1", "texa", "xyoffset", "zbuf"};
				static constexpr const char* reason_names[16] = {"unknown", "reset", "context", "clut", "transfer", "dirty_tex",
					"dirty_frame", "dirty_zbuf", "local_move", "download", "savestate", "loadstate", "autoflush", "vsync", "reopen",
					"vertex_count"};
				int n = std::snprintf(line, sizeof(line), "GS draw splits: cuts_per_s=%.0f regs:", g_forja_split_count / seconds);
				for (unsigned r = 0; r < 20 && n > 0 && n < static_cast<int>(sizeof(line)); r++)
					if (g_forja_split_regs[r] != 0)
						n += std::snprintf(line + n, sizeof(line) - n, " %s=%.0f", reg_names[r], g_forja_split_regs[r] / seconds);
				if (n > 0 && n < static_cast<int>(sizeof(line)))
					n += std::snprintf(line + n, sizeof(line) - n, " other_flushes:");
				for (unsigned r = 0; r < 16 && n > 0 && n < static_cast<int>(sizeof(line)); r++)
					if (g_forja_split_reasons[r] != 0)
						n += std::snprintf(line + n, sizeof(line) - n, " %s=%.0f", reason_names[r], g_forja_split_reasons[r] / seconds);
				ProbeLog("%s\n", line);
				std::memset(g_forja_split_regs, 0, sizeof(g_forja_split_regs));
				std::memset(g_forja_split_reasons, 0, sizeof(g_forja_split_reasons));
				g_forja_split_count = 0;
				if (g_forja_gs_franjas.load(std::memory_order_relaxed) != 0) // 349 in the app (test version)
				{
					ProbeLog("GS strips (349): joined_per_s=%.0f cut_per_s: other_vertices=%.0f reads_itself=%.0f\n", g_forja_franjas_n[0] / seconds,
						g_forja_franjas_n[1] / seconds, g_forja_franjas_n[2] / seconds);
					std::memset(g_forja_franjas_n, 0, sizeof(g_forja_franjas_n));
				}
				// Compilation 138: "Tramos de paleta": how many of the draws a palette change cuts could have been one draw.
				if (g_forja_pal_draws > 0)
				{
					const double draws = static_cast<double>(g_forja_pal_draws);
					ProbeLog("GS palette runs (139): palette cuts %.0f/s, joinable %.0f/s (%.0f %%); blocked: other context %.0f, other address "
							 "%.0f, other size or format %.0f, format %.0f, other registers %.0f, half a primitive %.0f; draws %.0f/s, fewer if joined "
							 "%.1f %% (16 palettes a draw: %.1f %%); runs of 2, 3-4, 5-8, 9-16, 17+ draws a second: %.0f %.0f %.0f %.0f %.0f\n",
						g_forja_pal_cuts / seconds, g_forja_pal_join_cuts / seconds,
						g_forja_pal_cuts ? 100.0 * g_forja_pal_join_cuts / g_forja_pal_cuts : 0.0, g_forja_pal_blocked[0] / seconds,
						g_forja_pal_blocked[1] / seconds, g_forja_pal_blocked[2] / seconds, g_forja_pal_blocked[3] / seconds,
						g_forja_pal_blocked[4] / seconds, g_forja_pal_blocked[5] / seconds, draws / seconds,
						100.0 * g_forja_pal_saved / draws, 100.0 * g_forja_pal_saved16 / draws, g_forja_pal_runs[0] / seconds,
						g_forja_pal_runs[1] / seconds, g_forja_pal_runs[2] / seconds, g_forja_pal_runs[3] / seconds, g_forja_pal_runs[4] / seconds);
				}
				g_forja_pal_cuts = g_forja_pal_join_cuts = 0;
				std::memset(g_forja_pal_blocked, 0, sizeof(g_forja_pal_blocked));
				std::memset(g_forja_pal_runs, 0, sizeof(g_forja_pal_runs));
				g_forja_pal_draws = g_forja_pal_saved = g_forja_pal_saved16 = 0;
				// Compilation 138: "Dentro del dibujo", the PS5 port's draw sections (drawprof: [hwprof], [drawsec] with the source,
				// target and depth lookups, [drawgap]; PCSX2-vm-stdout.log) on their own 5 s a minute, as these lines come every 5 s.
				// Until the 137 only with the marker vm-drawprof (FTP). On, it reads the clock ~10 times a draw (~1 % of the GS
				// thread): a twelfth of the time costs ~0.1 %. Switched here, between draws (before OrbisHwDrawTimer takes its start).
				{
					OrbisDrawProfRead();
					static const bool marker = s_orbis_drawprof;
					static unsigned window = 0;
					window = (window + 1) % 12;
					s_orbis_drawprof = marker || window == 0;
				}
			}
#endif
			// Compilation 52: the four costliest groups' textures, blending and palettes.
			len = std::snprintf(line, sizeof(line), "GS group details:");
			for (unsigned k = 0; k < found && k < 4 && len > 0 && len < static_cast<int>(sizeof(line)); k++)
			{
				const ForjaGsGroup& group = s_forja_gs_groups[top[k]];
				len += std::snprintf(line + len, sizeof(line) - len, " %llx psm=%02x %ux%u tfx=%u tcc=%u alpha=%02x palettes=%u%s desc=%llx;",
					static_cast<unsigned long long>(group.key), group.psm, group.tw, group.th, group.tfx, group.tcc, group.alpha,
					std::min(group.palettes, 4u),
					group.palettes > 4 ? "+" : "", static_cast<unsigned long long>(group.desc));
			}
			ProbeLog("%s\n", line);
			for (unsigned k = 0; k < found; k++)
			{
				const ForjaGsGroup& group = s_forja_gs_groups[top[k]];
				const u32 permille = static_cast<u32>(group.ticks * 1000 / total);
				const u32 per_second = static_cast<u32>(std::min(group.draws / seconds, 65535.0));
				g_forja_gs_top[k].store(group.key, std::memory_order_relaxed);
				g_forja_gs_top_info[k].store((std::min(permille, 1000u) << 16) | per_second, std::memory_order_relaxed);
			}
			g_forja_gs_top_count.store(found, std::memory_order_release);
		}
		std::memset(s_forja_gs_groups, 0, sizeof(s_forja_gs_groups));
		s_forja_gs_draws = s_forja_gs_left_out = s_forja_gs_lost = 0;
		std::memset(s_forja_rule_ticks, 0, sizeof(s_forja_rule_ticks));
		std::memset(s_forja_rule_draws, 0, sizeof(s_forja_rule_draws));
		s_forja_rule_left_out = 0;
		g_forja_trace_ticks = 0; // Forja 1.06
		g_forja_trace_samples = 0;
		g_forja_early_left_out = 0;
	}

	void ForjaGsNote(ForjaGsGroup& group, const GIFRegTEX0& tex0, const GIFRegALPHA& alpha, bool textured, u64 desc)
	{
		group.desc = desc;
		group.alpha = static_cast<u32>(alpha.A) | (static_cast<u32>(alpha.B) << 2) | (static_cast<u32>(alpha.C) << 4) |
			(static_cast<u32>(alpha.D) << 6);
		if (!textured)
			return;
		group.psm = static_cast<u32>(tex0.PSM);
		group.tw = 1u << static_cast<u32>(tex0.TW);
		group.th = 1u << static_cast<u32>(tex0.TH);
		group.tfx = static_cast<u32>(tex0.TFX);
		group.tcc = static_cast<u32>(tex0.TCC);
		const u32 cbp = static_cast<u32>(tex0.CBP) + 1;
		for (u32& seen : group.cbp)
		{
			if (seen == cbp)
				return;
			if (seen == 0)
			{
				seen = cbp;
				group.palettes++;
				return;
			}
		}
		group.palettes = 5;
	}

	// One draw's count, and its time for one draw in FORJA_GS_SAMPLE (every return of Draw ends it).
	struct ForjaGsDrawTimer
	{
		ForjaGsGroup* group = nullptr;
		u64 t0 = 0;
		u32 rules = 0; // compilation 55: the fingerprint rules this draw matches, a bit each
		template <typename Key>
		explicit ForjaGsDrawTimer(const Key& key)
		{
			if ((++s_forja_gs_draw_number % FORJA_GS_SAMPLE) == 0)
			{
				t0 = __builtin_ia32_rdtsc();
				if (s_forja_gs_since == 0)
					s_forja_gs_since = t0;
				else if (t0 - s_forja_gs_since >= 5ull * 1600000000ull)
					ForjaGsGroupsLog(t0);
			}
			s_forja_gs_draws++;
			g_forja_gs_draws_total.store(g_forja_gs_draws_total.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
			if (!t0)
				return;
			// 579 in the app: only the timed ones look for their group, and count for the others as their time does. Each draw did, and it
			// was a wait for memory (the groups take 160 KB).
			group = ForjaGsGroupOf(key());
			if (group)
				group->draws += FORJA_GS_SAMPLE;
			else
				s_forja_gs_lost += FORJA_GS_SAMPLE;
		}
		~ForjaGsDrawTimer()
		{
			if (!t0)
				return;
			const u64 ticks = (__builtin_ia32_rdtsc() - t0) * FORJA_GS_SAMPLE;
			if (group)
				group->ticks += ticks;
			for (u32 bits = rules; bits != 0; bits &= bits - 1)
				s_forja_rule_ticks[__builtin_ctz(bits)] += ticks;
		}
	};
} // namespace

// Forja 1.06: the first steps of the GS filter, from FlushPrim before the draw's vertex trace (m_vt.Update and the texel
// rounding): Saltar cuadros and the huellas' rules, as at the top of Draw until compilation 70. A draw left out here costs no
// vertex trace either: Dragon Ball Z Budokai Tenkaichi 4 sends ~2,200 draws a frame, and "sombreado de personajes" leaves
// out ~1,000 of them (2026-10-21). Only the draw itself reads its vertex trace (Draw and the helpers it calls), so leaving
// it out changes nothing else; FlushPrim's bookkeeping after the draw runs as before. Draw, called only from FlushPrim for a
// draw kept here, takes the descriptor and the rules from m_forja_*.
bool GSRendererHW::ForjaLeaveOutEarly()
{
	// Forja SX2 (compilation 51): the GS filter: a group the player left out isn't drawn. Compilation 52: the last two
	// framebuffers the TV showed (a double buffer) count as one, "la pantalla".
	static u32 s_forja_shown[2] = {0xffffu, 0xffffu};
	{
		const u32 shown = static_cast<u32>(m_regs->PMODE.EN2 ? m_regs->DISP[1].DISPFB.FBP : m_regs->DISP[0].DISPFB.FBP);
		if (shown != s_forja_shown[0])
		{
			s_forja_shown[1] = s_forja_shown[0];
			s_forja_shown[0] = shown;
		}
	}
	const u32 forja_fbp = static_cast<u32>(m_context->FRAME.FBP);
	const bool forja_tex = PRIM->TME != 0;
	const bool forja_shown = forja_fbp == s_forja_shown[0] || forja_fbp == s_forja_shown[1];
	m_forja_shown = forja_shown;
	// Forja SX2 (compilation 62): "Saltar cuadros" leaves out the draws of every other frame into the framebuffers the TV is
	// showing (up to four, shown in the last 12 vsyncs: ForjaGsSkipIsDisplayBuffer), the bulk of a game's picture (Dragon
	// Ball Z Budokai Tenkaichi 4 draws ~100 % of its fights into la pantalla). Draws into anything else (its textures,
	// palettes and other targets) always run, so nothing a later frame reads goes missing: compilation 48 did the opposite
	// and the fights came out white and pixelated. Compilation 47 left out every draw.
	if (g_forja_gs_skip_tracking && ForjaGsSkipIsDisplayBuffer(forja_fbp)) [[unlikely]]
	{
		if (ForjaGsSkipDraw(forja_fbp))
			return true;
	}
	// Compilation 55: the draw's fingerprint descriptor (g_forja_gs_rules has the layout) and the rules it matches.
	const u64 forja_desc = (forja_shown ? u64{1} : u64{0}) | (forja_tex ? u64{2} : u64{0}) |
		(static_cast<u64>(forja_tex ? (static_cast<u32>(m_context->TEX0.PSM) & 0x3fu) : 0x3fu) << 2) |
		(static_cast<u64>(forja_tex ? (static_cast<u32>(m_context->TEX0.TFX) & 3u) : 0u) << 8) |
		(static_cast<u64>(forja_tex ? (static_cast<u32>(m_context->TEX0.TCC) & 1u) : 0u) << 10) |
		(PRIM->ABE ? (u64{1} << 11) : u64{0}) |
		(static_cast<u64>(static_cast<u32>(m_context->ALPHA.A) | (static_cast<u32>(m_context->ALPHA.B) << 2) |
			(static_cast<u32>(m_context->ALPHA.C) << 4) | (static_cast<u32>(m_context->ALPHA.D) << 6)) << 12) |
		(static_cast<u64>(static_cast<u32>(GSUtil::GetPrimClass(PRIM->PRIM)) & 3u) << 20) |
		(m_context->ZBUF.ZMSK ? u64{0} : (u64{1} << 22)) |
		(static_cast<u64>(forja_tex ? (static_cast<u32>(m_context->TEX0.TW) & 0xfu) : 0u) << 23) |
		(static_cast<u64>(forja_tex ? (static_cast<u32>(m_context->TEX0.TH) & 0xfu) : 0u) << 27);
	u32 forja_rules = 0;
	if (const u32 forja_rule_count = g_forja_gs_rule_count.load(std::memory_order_acquire)) [[unlikely]]
	{
		for (u32 i = 0; i < forja_rule_count && i < 16; i++)
		{
			const ForjaGsRule& rule = g_forja_gs_rules[i];
			const u64 masked = forja_desc & rule.mask;
			for (u32 v = 0; v < rule.count && v < 4; v++)
			{
				if (masked == rule.values[v])
				{
					forja_rules |= 1u << i;
					break;
				}
			}
		}
		if (forja_rules & g_forja_gs_rules_off.load(std::memory_order_relaxed))
		{
			s_forja_rule_left_out++;
			return true;
		}
	}
	m_forja_desc = forja_desc;
	m_forja_rules = forja_rules;
	return false;
}

void GSRendererHW::Draw()
{
	// Forja SX2: Saltar cuadros and the huellas' rules ran before the vertex trace (Forja 1.06, ForjaLeaveOutEarly).
	const u32 forja_fbp = static_cast<u32>(m_context->FRAME.FBP);
	const bool forja_tex = PRIM->TME != 0;
	const bool forja_shown = m_forja_shown;
	const u64 forja_desc = m_forja_desc;
	const u32 forja_rules = m_forja_rules;
	const auto forja_gs_key = [&]() -> u64 { // 579 in the app: worked out when something asks for it: 1 draw in 8
		return (u64{1} << 63) |
		(static_cast<u64>(forja_shown ? 0x1ffu : (forja_fbp & 0x1ffu)) << 31) |
		(static_cast<u64>(forja_tex ? (static_cast<u32>(m_context->TEX0.TBP0) & 0x3fffu) : 0x3fffu) << 17) |
		(static_cast<u64>(forja_tex ? (static_cast<u32>(m_context->TEX0.PSM) & 0x3fu) : 0x3fu) << 11) |
		(static_cast<u64>(forja_tex ? (static_cast<u32>(m_context->TEX0.TW) & 0xfu) : 0xfu) << 7) |
		(static_cast<u64>(forja_tex ? (static_cast<u32>(m_context->TEX0.TH) & 0xfu) : 0xfu) << 3) |
		(static_cast<u64>(static_cast<u32>(m_vt.m_primclass) & 3u) << 1) | (PRIM->ABE ? u64{1} : u64{0});
	};
	if (const u32 forja_filters = g_forja_gs_filter_count.load(std::memory_order_acquire)) [[unlikely]]
	{
		const u64 key = forja_gs_key();
		for (u32 i = 0; i < forja_filters && i < 16; i++)
		{
			if (g_forja_gs_filter[i].load(std::memory_order_relaxed) == key)
			{
				s_forja_gs_left_out++;
				return;
			}
		}
	}
	ForjaGsDrawTimer forja_gs_timer(forja_gs_key);
	forja_gs_timer.rules = forja_rules;
	for (u32 bits = forja_rules; bits != 0; bits &= bits - 1)
		s_forja_rule_draws[__builtin_ctz(bits)]++;
	if (forja_gs_timer.t0 && forja_gs_timer.group)
		ForjaGsNote(*forja_gs_timer.group, m_context->TEX0, m_context->ALPHA, PRIM->TME, forja_desc);
	PS4_GS_SCOPE(HWDraw);
	ForjaGsPhase::Scope forja_phase(ForjaGsPhase::Draw);
	ForjaGsTime::NoteDraw(static_cast<unsigned>(m_vt.m_primclass), m_vertex->tail, m_index->tail); // "GS en la grafica" meter
	OrbisHwDrawTimer orbis_hwdraw_timer;
	g_orbis_ctx = m_context; g_orbis_tme = PRIM->TME; g_orbis_prim = (unsigned)m_vt.m_primclass; g_orbis_verts = (unsigned)m_index->tail;
	// Orbis: bring-up draw counter + target info.
	{
		static unsigned long long orbis_draws = 0;
		unsigned long long n = orbis_draws++;
		if (n < 3)
		{
			const GSDrawingContext* dc = m_context;
			printf("[gshw] Draw #%llu fbp=%05x fbw=%u psm=%u zbp=%05x zpsm=%u prim=%u verts=%u tex0=%05x tw=%u th=%u tpsm=%u\n",
				n, (unsigned)dc->FRAME.Block(), (unsigned)dc->FRAME.FBW, (unsigned)dc->FRAME.PSM,
				(unsigned)dc->ZBUF.Block(), (unsigned)dc->ZBUF.PSM,
				(unsigned)m_vt.m_primclass, (unsigned)m_index->tail,
				(unsigned)dc->TEX0.TBP0, (unsigned)dc->TEX0.TW, (unsigned)dc->TEX0.TH, (unsigned)dc->TEX0.PSM);
			fflush(stdout);
		}
	}
	static u32 num_skipped_channel_shuffle_draws = 0;
	GSVertexBuff& vtx_buff = *m_vertex;
	GSIndexBuff& idx_buff = *m_index;
	// We mess with this state as an optimization, so take a copy and use that instead.
	const GSDrawingContext* context = m_context;
	m_cached_ctx.TEX0 = context->TEX0;
	m_cached_ctx.TEXA = m_draw_env->TEXA;
	m_cached_ctx.CLAMP = context->CLAMP;
	m_cached_ctx.TEST = context->TEST;
	m_cached_ctx.FRAME = context->FRAME;
	m_cached_ctx.ZBUF = context->ZBUF;

ORBIS_M2(0);
	if (IsBadFrame())
	{
		GL_INS("HW: Warning skipping a draw call (%lld)", s_n);
		return;
	}

	// Sometimes everything will get reset and it will draw a single black point in the top left corner,
	// which can cause invalid targets to be created, so might as well skip it.
	if (GSVector4i(m_vt.m_min.p.xyxy(m_vt.m_max.p)).eq(GSVector4i::zero()) && m_vt.m_eq.rgba == 0xffff && 
		m_vt.m_max.c.rgba32() == 0 && m_draw_env->PRIM.PRIM == GS_POINTLIST && m_env.PRIM.PRIM != GS_POINTLIST)
		return;

#if defined(PCSX2_PS4)
	// 322 in the app (test version), "Dibujo repetido" (ForjaGsRepeat.h): a draw with the same state as the last whole-way draw of its
	// context goes the short way (modes 2/3) or is only counted and compared (mode 1). Mode 0 only resets its flags.
	if (ForjaRepBegin())
		return;
	ForjaOwnVertices(); // 588 in the app
	ForjaRepPay(); // 579 in the app, "Camino recto"
	m_forja_rep_clean = false; // 592
#endif

	// Channel shuffles repeat lots of draws. Get out early if we can.
	if (m_channel_shuffle)
	{
		// NFSU2 does consecutive channel shuffles with blending, reducing the alpha channel over time.
		// Fortunately, it seems to change the FBMSK along the way, so this check alone is sufficient.
		// Tomb Raider: Underworld does similar, except with R, G, B in separate palettes, therefore
		// we need to split on those too.
		const bool is_hle_skip = m_conf.ps.urban_chaos_hle || m_conf.ps.tales_of_abyss_hle;
		const u32 max_skip = ((m_channel_shuffle_finish || !m_channel_shuffle_width) ? std::max(m_context->FRAME.FBW, 1U) : m_channel_shuffle_width) << 5;
		const bool shuffle_detect = IsPossibleChannelShuffle() && m_last_channel_shuffle_fbmsk == m_context->FRAME.FBMSK &&
		                            m_last_channel_shuffle_fbp <= m_context->FRAME.Block() && (m_last_channel_shuffle_fbp + max_skip) >= m_context->FRAME.Block() && 
									m_last_channel_shuffle_end_block > m_context->FRAME.Block() && m_last_channel_shuffle_tbp <= m_context->TEX0.TBP0
									&& (m_last_channel_shuffle_tbp + max_skip) >= m_context->TEX0.TBP0;

		const bool shuffle_detect_loose = IsPossibleChannelShuffle() && m_last_channel_shuffle_fbmsk == m_context->FRAME.FBMSK &&
		                            m_last_channel_shuffle_fbp <= m_context->FRAME.Block() &&
		                            m_last_channel_shuffle_end_block > m_context->FRAME.Block() && m_last_channel_shuffle_tbp <= m_context->TEX0.TBP0;

		m_channel_shuffle = !m_channel_shuffle_finish && ((!is_hle_skip && shuffle_detect) || (is_hle_skip && shuffle_detect_loose));

		if (m_channel_shuffle)
		{
			// Tombraider does vertical strips 2 pages at a time, then puts them horizontally, it's a mess, so let it do the full screen shuffle.
			m_full_screen_shuffle |= !IsPageCopy() && NextDrawMatchesShuffle();
			// These HLE's skip several channel shuffles in a row which change blends etc. Let's not break the flow, it gets upset.
			if (!m_conf.ps.urban_chaos_hle && !m_conf.ps.tales_of_abyss_hle)
			{
				m_last_channel_shuffle_fbp = m_context->FRAME.Block();
				m_last_channel_shuffle_tbp = m_context->TEX0.TBP0;
			}

			num_skipped_channel_shuffle_draws++;
			m_forja_rep_left_at = __LINE__;
			return;
		}

		if (m_channel_shuffle_width)
		{
			if (m_last_rt)
			{
				//DevCon.Warning("Skipped %d draw %lld was abort %d", num_skipped_channel_shuffle_draws, s_n, (int)m_channel_shuffle_abort);
				// Some games like Tomb raider abort early, we're never going to know the real height, and the system doesn't work right for partials.
				// But it's good enough for games like Hitman Blood Money which only shuffle part of the screen
				const int width = std::max(static_cast<int>(m_last_rt->m_TEX0.TBW) * 64, 64);
				const int shuffle_height = (((num_skipped_channel_shuffle_draws + 1 + (std::max(1, (width / 64) - 1))) * 64) / width) * 32;
				const int shuffle_width = std::min((num_skipped_channel_shuffle_draws + 1) * 64, static_cast<u32>(width));
				GSVector4i valid_area = GSVector4i::loadh(GSVector2i(shuffle_width, shuffle_height));
				const int offset = (((m_last_channel_shuffle_fbp + 0x20) - m_last_rt->m_TEX0.TBP0) >> 5) - (num_skipped_channel_shuffle_draws + 1);

				if (offset)
				{
					int vertical_offset = (offset / std::max(1U, m_channel_shuffle_width)) * 32;
					valid_area.y += vertical_offset;
					valid_area.w += vertical_offset;
				}

				if (!m_full_screen_shuffle)
				{
					m_conf.scissor.w = m_conf.scissor.y + shuffle_height * m_conf.cb_ps.ScaleFactor.z;
					if (shuffle_width)
						m_conf.scissor.z = m_conf.scissor.x + (shuffle_width * m_conf.cb_ps.ScaleFactor.z);
					else
						m_conf.scissor.z = std::min(m_conf.scissor.z, static_cast<int>((m_channel_shuffle_width * 64) * m_conf.cb_ps.ScaleFactor.z));
				}

				m_last_rt->UpdateValidity(valid_area);

				OrbisDecalFixVerts(); // vk-285-118
#if defined(PCSX2_PS4)
				if (m_forja_ab_capture) // 183 in the app: not for the joined draw
					m_forja_ab_bad[m_forja_ab_pass] = true;
				else
#endif
				g_gs_device->RenderHW(m_conf);

				if (GSConfig.DumpGSData)
				{
					if (GSConfig.ShouldDump(s_n - 1, g_perfmon.GetFrame()))
					{
						if (m_last_rt && GSConfig.SaveRT)
						{
							const u64 frame = g_perfmon.GetFrame();

							std::string s = GetDrawDumpPath("%05lld_f%05lld_rt1_%05x_(%05x)_%s.bmp", s_n - 1, frame, m_last_channel_shuffle_fbp, m_last_rt->m_TEX0.TBP0, GSUtil::GetPSMName(m_cached_ctx.FRAME.PSM));

							m_last_rt->m_texture->Save(s);
						}
					}
				}
				g_texture_cache->InvalidateTemporarySource();
				CleanupDraw(false);
			}
		}

		if (!shuffle_detect)
		{
			m_last_channel_shuffle_fbp = 0xffff;
			m_last_channel_shuffle_tbp = 0xffff;
			m_last_channel_shuffle_end_block = 0xffff;
		}
#ifdef ENABLE_OGL_DEBUG
		if (num_skipped_channel_shuffle_draws > 0)
			GL_CACHE("HW: Skipped %d channel shuffle draws ending at %lld", num_skipped_channel_shuffle_draws, s_n);
#endif
		num_skipped_channel_shuffle_draws = 0;
	}
	else
	{
		m_last_channel_shuffle_fbp = 0xffff;
		m_last_channel_shuffle_tbp = 0xffff;
		m_last_channel_shuffle_end_block = 0xffff;
	}

	m_last_rt = nullptr;
	m_channel_shuffle_width = 0;
	m_full_screen_shuffle = false;
	m_channel_shuffle_finish = false;
	m_channel_shuffle_src_valid = GSVector4i::zero();

	GL_PUSH("HW: Draw %lld (Context %u)", s_n, PRIM->CTXT);
	GL_INS("HW: FLUSH REASON: %s%s", GetFlushReasonString(m_state_flush_reason),
		(m_state_flush_reason != GSFlushReason::CONTEXTCHANGE && m_dirty_gs_regs) ? " AND POSSIBLE CONTEXT CHANGE" :
																					"");

	// First pass texture shuffle detection using context/vertices.
	DetectTextureShuffle();
	
	// Ridge Racer V and Destruction Derby Arena have large ST coordinates in reflection map draws that cause
	// speckled artifacts on cars. Detect and rewrite such vertices here.
	if (GSConfig.UserHacks_RewriteLargeST)
	{
		// The threshold is chosen to be low enough to fix the artifacts in Ridge Racer V and Destruction Derby Arena
		// while not breaking anything.
		RewriteVerticesIfLargeST(GSVector4::cxpr(16.0f), false);
	}

	// When the format is 24bit (Z or C), DATE ceases to function.
	// It was believed that in 24bit mode all pixels pass because alpha doesn't exist
	// however after testing this on a PS2 it turns out nothing passes, it ignores the draw.
	if ((m_cached_ctx.FRAME.PSM & 0xF) == PSMCT24 && m_context->TEST.DATE)
	{
		GL_CACHE("HW: DATE on a 24bit format, Frame PSM %x", m_context->FRAME.PSM);
		m_forja_rep_left_at = __LINE__;
		return;
	}

	// skip alpha test if possible
	// Note: do it first so we know if frame/depth writes are masked
	u32 fm = m_cached_ctx.FRAME.FBMSK;
	u32 zm = (m_cached_ctx.ZBUF.ZMSK || m_cached_ctx.TEST.ZTE == 0 ||
	             (m_cached_ctx.TEST.ATE && m_cached_ctx.TEST.ATST == ZTST_NEVER && m_cached_ctx.TEST.AFAIL != AFAIL_ZB_ONLY)) ?
	             0xffffffffu :
	             0;
	const u32 fm_mask = GSLocalMemory::m_psm[m_cached_ctx.FRAME.PSM].fmsk;

	// Note required to compute TryAlphaTest below. So do it now.
	const GSLocalMemory::psm_t& tex_psm = GSLocalMemory::m_psm[m_cached_ctx.TEX0.PSM];
	if (PRIM->TME && tex_psm.pal > 0)
	{
		m_mem.m_clut.Read32(m_cached_ctx.TEX0, m_cached_ctx.TEXA);
		if (m_mem.m_clut.GetGPUTexture())
		{
			CalcAlphaMinMax(0, 255);
		}
	}

	//  Test if we can optimize Alpha Test as a NOP
	m_cached_ctx.TEST.ATE = !!m_cached_ctx.TEST.ATE && !GSRenderer::TryAlphaTest(fm, zm);

	// Need to fix the alpha test, since the alpha will be fixed to 1.0 if ABE is disabled and AA1 is enabled
	// So if it doesn't meet the condition, always fail, if it does, always pass (turn off the test).
	if (IsCoverageAlphaFixedOne() && m_cached_ctx.TEST.ATE && m_cached_ctx.TEST.ATST > 1)
	{
		const float aref = static_cast<float>(m_cached_ctx.TEST.AREF);
		const int old_ATST = m_cached_ctx.TEST.ATST;
		m_cached_ctx.TEST.ATST = 0;

		switch (old_ATST)
		{
			case ATST_LESS:
				if (128.0f < aref)
					m_cached_ctx.TEST.ATE = false;
				break;
			case ATST_LEQUAL:
				if (128.0f <= aref)
					m_cached_ctx.TEST.ATE = false;
				break;
			case ATST_EQUAL:
				if (128.0f == aref)
					m_cached_ctx.TEST.ATE = false;
				break;
			case ATST_GEQUAL:
				if (128.0f >= aref)
					m_cached_ctx.TEST.ATE = false;
				break;
			case ATST_GREATER:
				if (128.0f > aref)
					m_cached_ctx.TEST.ATE = false;
				break;
			case ATST_NOTEQUAL:
				if (128.0f != aref)
					m_cached_ctx.TEST.ATE = false;
				break;
			default:
				break;
		}
	}

	m_cached_ctx.FRAME.FBMSK = fm;
	m_cached_ctx.ZBUF.ZMSK = zm != 0;

	// It is allowed to use the depth and rt at the same location. However at least 1 must
	// be disabled. Or the written value must be the same on both channels.
	// 1/ GoW uses a Cd blending on a 24 bits buffer (no alpha)
	// 2/ SuperMan really draws (0,0,0,0) color and a (0) 32-bits depth
	// 3/ 50cents really draws (0,0,0,128) color and a (0) 24 bits depth
	// Note: FF DoC has both buffer at same location but disable the depth test (write?) with ZTE = 0
	bool no_rt = (!m_cached_ctx.TEST.DATE && !IsRTWritten());
	const bool all_depth_tests_pass = IsDepthAlwaysPassing();
	bool no_ds = (zm != 0 && all_depth_tests_pass) ||
	             // No color or Z being written.
	             (no_rt && zm != 0);

	// No Z test if no z buffer.
	if (no_ds || all_depth_tests_pass)
	{
		if (m_cached_ctx.TEST.ZTST != ZTST_ALWAYS)
			GL_CACHE("HW: Disabling Z tests because all tests will pass.");

		m_cached_ctx.TEST.ZTST = ZTST_ALWAYS;
	}

	if (no_rt && no_ds)
	{
		GL_CACHE("HW: Skipping draw with no color nor depth output.");
		m_forja_rep_left_at = __LINE__;
		return;
	}

	// I hate that I have to do this, but some games (like Pac-Man World Rally) troll us by causing a flush with degenerate triangles, so we don't have all available information about the next draw.
	// So we have to check when the next draw happens if our frame has changed or if it's become recursive.
	const bool has_colclip_texture = g_gs_device->GetColorClipTexture() != nullptr;
	if (!no_rt && has_colclip_texture && (m_conf.colclip_frame.FBP != m_cached_ctx.FRAME.FBP || (PRIM->TME && m_conf.colclip_frame.Block() == m_cached_ctx.TEX0.TBP0)))
	{
		GIFRegTEX0 FRAME;
		FRAME.TBP0 = m_conf.colclip_frame.Block();
		FRAME.TBW = m_conf.colclip_frame.FBW;
		FRAME.PSM = m_conf.colclip_frame.PSM;

		ORBIS_M2(1);
		GSTextureCache::Target* old_rt = g_texture_cache->LookupDrawTarget(FRAME, GSVector2i(1, 1), GetTextureScaleFactor(), GSTextureCache::RenderTarget, true,
			fm, false, true, true, GSVector4i(0, 0, 1, 1), true, false, false);
		ORBIS_M2(2);

		if (old_rt)
		{
			GL_CACHE("HW: Pre-draw resolve of colclip! Address: %x", FRAME.TBP0);
			GSTexture* colclip_texture = g_gs_device->GetColorClipTexture();
			const GSVector4 colclip_texture_dims = GSVector4(GSVector4i(colclip_texture->GetSize()).xyxy());
			g_gs_device->StretchRect(
				colclip_texture, GSVector4(m_conf.colclip_update_area) / colclip_texture_dims,
				old_rt->m_texture, GSVector4(m_conf.colclip_update_area),
				ShaderConvert::COLCLIP_RESOLVE, Nearest);

			g_gs_device->Recycle(colclip_texture);

			g_gs_device->SetColorClipTexture(nullptr);
		}
		else
			DevCon.Warning("HW: Error resolving colclip texture for pre-draw resolve");
	}

	ORBIS_M2(3);
	const bool draw_sprite_tex = PRIM->TME && (m_vt.m_primclass == GS_SPRITE_CLASS);

	// GS doesn't fill the right or bottom edges of sprites/triangles, and for a pixel to be shaded, the vertex
	// must cross the center. In other words, the range is equal to the floor of coordinates +0.5. Except for
	// the case where the minimum equals the maximum, because at least one pixel is filled per line.
	// Test cases for the math:
	//                                --------------------------------------
	//                                | Position range | Draw Range | Size |
	//                                |       -0.5,0.0 |        0-0 |    1 |
	//                                |       -0.5,0.5 |        0-0 |    1 |
	//                                |            0,1 |        0-0 |    1 |
	//                                |          0,1.5 |        0-1 |    2 |
	//                                |        0.5,1.5 |        1-1 |    1 |
	//                                |       0.5,1.75 |        1-1 |    1 |
	//                                |       0.5,2.25 |        1-1 |    1 |
	//                                |        0.5,2.5 |        1-2 |    2 |
	//                                --------------------------------------
	ORBIS_M2(4);
	m_r = GSVector4i((m_vt.m_min.p.upld(m_vt.m_max.p) + GSVector4::cxpr(0.4f)).round<Round_NearestInt>());
	m_r = m_r.blend8(m_r + GSVector4i::cxpr(0, 0, 1, 1), (m_r.xyxy() == m_r.zwzw()));
	m_r_no_scissor = m_r;
	m_r = m_r.rintersect(context->scissor.in);
	ForjaGsTime::NoteArea(m_r.width(), m_r.height(), PRIM->TME); // the meter: the pixels this draw can touch (its box, scissored)

	// Draw is too small, just skip it.
	if (m_r.rempty())
	{
		GL_INS("HW: Draw %lld skipped due to having an empty rect", s_n);
		m_forja_rep_left_at = __LINE__;
		return;
	}

	m_process_texture = PRIM->TME && !(NeedsBlending() && m_context->ALPHA.IsBlack() && !m_cached_ctx.TEX0.TCC) && !(no_rt && (!m_cached_ctx.TEST.ATE || m_cached_ctx.TEST.ATST <= ATST_ALWAYS));

	// We trigger the sw prim render here super early, to avoid creating superfluous render targets.
	if (CanUseSwPrimRender(no_rt, no_ds, draw_sprite_tex && m_process_texture) && SwPrimRender(*this, true, true))
	{
		GL_CACHE("HW: Possible texture decompression, drawn with SwPrimRender() (BP %x BW %u TBP0 %x TBW %u)",
			m_cached_ctx.FRAME.Block(), m_cached_ctx.FRAME.FBMSK, m_cached_ctx.TEX0.TBP0, m_cached_ctx.TEX0.TBW);
		m_forja_rep_left_at = __LINE__;
		return;
	}

	// We want to fix up the context if we're doing a double half clear, regardless of whether we do the CPU fill.
	const ClearType is_possible_mem_clear = IsConstantDirectWriteMemClear();
	if (!GSConfig.UserHacks_DisableSafeFeatures && is_possible_mem_clear)
	{
		if (!DetectStripedDoubleClear(no_rt, no_ds))
			if (!DetectDoubleHalfClear(no_rt, no_ds))
				DetectRedundantBufferClear(no_rt, no_ds, fm_mask);
	}

	CalculatePrimitiveCoversWithoutGaps();

	const bool not_writing_to_all = (m_primitive_covers_without_gaps != NoGapsType::FullCover || AreAnyPixelsDiscarded() || !all_depth_tests_pass);
	bool preserve_depth =
		not_writing_to_all || (!no_ds && (!all_depth_tests_pass || !m_cached_ctx.DepthWrite() || m_cached_ctx.TEST.ATE));

	const u32 frame_end_bp = GSLocalMemory::GetUnwrappedEndBlockAddress(m_cached_ctx.FRAME.Block(), m_cached_ctx.FRAME.FBW, m_cached_ctx.FRAME.PSM, m_r);

	// This is a first pass, but it could be disabled further down.
	bool tex_is_rt = (m_process_texture && m_cached_ctx.TEX0.TBP0 >= m_cached_ctx.FRAME.Block() &&
		m_cached_ctx.TEX0.TBP0 < frame_end_bp);
	bool preserve_rt_rgb = (!no_rt && (!IsDiscardingDstRGB() || not_writing_to_all || tex_is_rt));
	bool preserve_rt_alpha =
		(!no_rt && (!IsDiscardingDstAlpha() || not_writing_to_all ||
					   (tex_is_rt && GSLocalMemory::m_psm[m_cached_ctx.TEX0.PSM].trbpp != 24)));
	bool preserve_rt_color = preserve_rt_rgb || preserve_rt_alpha;


	// SW CLUT Render enable.
	bool force_preload = GSConfig.PreloadFrameWithGSData;
	if (GSConfig.UserHacks_CPUCLUTRender > 0 || GSConfig.UserHacks_GPUTargetCLUTMode != GSGPUTargetCLUTMode::Disabled)
	{
		const CLUTDrawTestResult result = (GSConfig.UserHacks_CPUCLUTRender == 2) ? PossibleCLUTDrawAggressive() : PossibleCLUTDraw();
		m_mem.m_clut.ClearDrawInvalidity();
		if (result == CLUTDrawTestResult::CLUTDrawOnCPU && GSConfig.UserHacks_CPUCLUTRender > 0)
		{
			if (SwPrimRender(*this, true, true))
			{
				GL_CACHE("HW: Possible clut draw, drawn with SwPrimRender()");
				m_forja_rep_left_at = __LINE__;
				return;
			}
		}
		else if (result != CLUTDrawTestResult::NotCLUTDraw)
		{
			// Force enable preloading if any of the existing data is needed.
			// e.g. NFSMW only writes the alpha channel, and needs the RGB preloaded.
			force_preload |= preserve_rt_color;
			if (preserve_rt_color)
				GL_INS("HW: Forcing preload due to partial/blended CLUT draw");
		}
	}

	if (!m_channel_shuffle && m_cached_ctx.FRAME.Block() == m_cached_ctx.TEX0.TBP0 &&
		IsPossibleChannelShuffle())
	{
		// Special post-processing effect
		GL_INS("HW: Possible channel shuffle effect detected");
		m_channel_shuffle = true;
		m_last_channel_shuffle_fbmsk = m_context->FRAME.FBMSK;
	}
	else if (IsSplitClearActive())
	{
		if (ContinueSplitClear())
		{
			GL_INS("HW: Skipping due to continued split clear, FBP %x FBW %u", m_cached_ctx.FRAME.Block(), m_cached_ctx.FRAME.FBW);
			m_forja_rep_left_at = __LINE__;
			return;
		}
		else
		{
			FinishSplitClear();
		}
	}

	m_using_temp_z = false;

	// Fix up the state if we are the middle of a split (multi-draw) texture shuffle.
	FixSplitTextureShuffleState();

	if (!GSConfig.UserHacks_DisableSafeFeatures && is_possible_mem_clear)
	{
		GL_INS("HW: WARNING: Possible mem clear.");

		// We'll finish things off later.
		if (IsStartingSplitClear())
		{
			CleanupDraw(false);
			m_forja_rep_left_at = __LINE__;
			return;
		}

		const int get_next_ctx = m_env.PRIM.CTXT;
		const GSDrawingContext& next_ctx = m_env.CTXT[get_next_ctx];

		// Try to fix large single-page-wide draws.
		bool height_invalid = m_r.w >= 1024;
		const GSVector2i& pgs = GSLocalMemory::m_psm[m_cached_ctx.FRAME.PSM].pgs;
		const bool width_change = next_ctx.FRAME.FBW > m_cached_ctx.FRAME.FBW && next_ctx.FRAME.FBP == m_cached_ctx.FRAME.FBP && next_ctx.FRAME.PSM == m_cached_ctx.FRAME.PSM;
		if (height_invalid && m_cached_ctx.FRAME.FBW <= 1 &&
			TryToResolveSinglePageFramebuffer(m_cached_ctx.FRAME, true))
		{
			ReplaceVerticesWithSprite(
				GetDrawRectForPages(m_cached_ctx.FRAME.FBW, m_cached_ctx.FRAME.PSM, (m_r.w + (pgs.y - 1)) / pgs.y),
				GSVector2i(1, 1));
			height_invalid = false;
		}
		else if (width_change)
		{
			const int num_pages = m_cached_ctx.FRAME.FBW * ((m_r.w + (pgs.y - 1)) / pgs.y);
			m_cached_ctx.FRAME.FBW = next_ctx.FRAME.FBW;

			ReplaceVerticesWithSprite(
				GetDrawRectForPages(m_cached_ctx.FRAME.FBW, m_cached_ctx.FRAME.PSM, num_pages),
				GSVector2i(1, 1));
		}

		const u32 vert_index = (m_vt.m_primclass == GS_TRIANGLE_CLASS) ? 2 : 1;
		u32 const_color = vtx_buff.buff[idx_buff.buff[vert_index]].RGBAQ.U32[0];
		u32 fb_mask = m_cached_ctx.FRAME.FBMSK;

		// If we could just check the colour, it would be great, but Echo Night decided it's going to set the alpha and green to 128, for some reason, and actually be 32bit, so it ruined my day.
		GSTextureCache::Target* rt_tgt = g_texture_cache->GetExactTarget(m_cached_ctx.FRAME.Block(), m_cached_ctx.FRAME.FBW, GSTextureCache::RenderTarget, m_cached_ctx.FRAME.Block() + 1);
		const bool clear_16bit_likely = !(context->FRAME.PSM & 0x2) && ((rt_tgt && (rt_tgt->m_TEX0.PSM & 2)) || (!rt_tgt && ((static_cast<int>(context->FRAME.FBW) * 64) <= (PCRTCDisplays.GetResolution().x >> 1) || m_r.height() <= (PCRTCDisplays.GetResolution().y >> 1))));

		rt_tgt = nullptr;

		if (clear_16bit_likely && ((const_color != 0 && (const_color >> 16) == (const_color & 0xFFFF) && ((const_color >> 8) & 0xFF) != (const_color & 0xFF)) ||
												(fb_mask != 0 && (fb_mask >> 16) == (fb_mask & 0xFFFF) && ((fb_mask >> 8) & 0xFF) != (fb_mask & 0xFF))))
		{

			GL_CACHE("Clear 16bit with 32bit %lld", s_n);

			// May have already been resized through the split draw checks.
			if (!(m_cached_ctx.FRAME.PSM & 2))
			{
				if (next_ctx.FRAME.FBW == (m_cached_ctx.FRAME.FBW * 2))
				{
					m_cached_ctx.FRAME.FBW *= 2;
					m_r.z *= 2;
				}
				else
				{
					m_r.w *= 2;
				}
			}

			// Convert colour and masks to 16bit and set a custom TEXA for this draw.
			const_color = ((const_color & 0x1F) << 3) | ((const_color & 0x3E0) << 6) | ((const_color & 0x7C00) << 9) | ((const_color & 0x8000) << 16);
			m_cached_ctx.FRAME.FBMSK = ((fb_mask & 0x1F) << 3) | ((fb_mask & 0x3E0) << 6) | ((fb_mask & 0x7C00) << 9) | ((fb_mask & 0x8000) << 16);
			m_cached_ctx.TEXA.AEM = 0;
			m_cached_ctx.TEXA.TA0 = 0;
			m_cached_ctx.TEXA.TA1 = 128;
			m_cached_ctx.FRAME.PSM = (m_cached_ctx.FRAME.PSM & 2) ? m_cached_ctx.FRAME.PSM : PSMCT16;
			vtx_buff.buff[idx_buff.buff[1]].RGBAQ.U32[0] = const_color;
			ReplaceVerticesWithSprite(m_r, GSVector2i(m_r.width(), m_r.height()));
		}

		// Be careful of being 1 pixel from filled.
		const bool page_aligned = (m_r.w % pgs.y) == (pgs.y - 1) || (m_r.w % pgs.y) == 0;
		const bool is_full_color_cover = !preserve_rt_color && page_aligned;
		const bool is_full_depth_cover = !preserve_depth && page_aligned;
		const bool is_zero_color_clear = (GetConstantDirectWriteMemClearColor() == 0 && is_full_color_cover);
		const bool is_zero_depth_clear = (GetConstantDirectWriteMemClearDepth() == 0 && is_full_depth_cover);
		bool gs_mem_cleared = false;
		// If it's an invalid-sized draw, do the mem clear on the CPU, we don't want to create huge targets.
		// If clearing to zero, don't bother creating the target. Games tend to clear more than they use, wasting VRAM/bandwidth.
		if (is_zero_color_clear || is_zero_depth_clear || height_invalid)
		{
			u32 rt_end_bp = GSLocalMemory::GetUnwrappedEndBlockAddress(
				m_cached_ctx.FRAME.Block(), m_cached_ctx.FRAME.FBW, m_cached_ctx.FRAME.PSM, m_r);
			const u32 ds_end_bp = GSLocalMemory::GetUnwrappedEndBlockAddress(
				m_cached_ctx.ZBUF.Block(), m_cached_ctx.FRAME.FBW, m_cached_ctx.ZBUF.PSM, m_r);

			// This can get missed by the double half clear, but we can make sure we nuke everything inside if the Z is butted up against the FRAME.
			if (!no_ds && (rt_end_bp + 1) == m_cached_ctx.ZBUF.Block() && GSLocalMemory::m_psm[m_cached_ctx.FRAME.PSM].trbpp == GSLocalMemory::m_psm[m_cached_ctx.ZBUF.PSM].trbpp)
				rt_end_bp = ds_end_bp;

			// If this is a partial clear of a larger buffer, we can't invalidate the target, since we'll be losing data
			// which only existed on the GPU. Assume a BW change is a new target, though. Test case: Persona 3 shadows.
			GSTextureCache::Target* tgt;
			const bool overwriting_whole_rt =
				(no_rt || height_invalid ||
					(tgt = g_texture_cache->GetExactTarget(m_cached_ctx.FRAME.Block(), m_cached_ctx.FRAME.FBW,
						 GSTextureCache::RenderTarget, rt_end_bp)) == nullptr ||
					m_r.rintersect(tgt->m_valid).eq(tgt->m_valid));
			const bool overwriting_whole_ds =
				(no_ds || height_invalid ||
					(tgt = g_texture_cache->GetExactTarget(m_cached_ctx.ZBUF.Block(), m_cached_ctx.FRAME.FBW,
						 GSTextureCache::DepthStencil, ds_end_bp)) == nullptr ||
					m_r.rintersect(tgt->m_valid).eq(tgt->m_valid));

			if (g_texture_cache->GetTemporaryZ() != nullptr && ((m_cached_ctx.FRAME.FBMSK != 0xFFFFFFFF && m_cached_ctx.FRAME.Block() == g_texture_cache->GetTemporaryZInfo().ZBP) || (!m_cached_ctx.ZBUF.ZMSK && m_cached_ctx.ZBUF.Block() == g_texture_cache->GetTemporaryZInfo().ZBP)))
			{
				g_texture_cache->InvalidateTemporaryZ();
			}
			gs_mem_cleared |= overwriting_whole_rt && overwriting_whole_ds && (!no_rt || !no_ds);
			if (overwriting_whole_rt && overwriting_whole_ds &&
				TryGSMemClear(no_rt, preserve_rt_color, is_full_color_cover, rt_end_bp,
					no_ds, preserve_depth, is_full_depth_cover, ds_end_bp))
			{
				GL_INS("HW: Skipping (%d,%d=>%d,%d) draw at FBP %x/ZBP %x due to invalid height or zero clear.", m_r.x, m_r.y,
					m_r.z, m_r.w, m_cached_ctx.FRAME.Block(), m_cached_ctx.ZBUF.Block());

				// Since we're not creating a target here, if this is the first draw to the target, it's not going
				// to be in the height cache, and we might create a smaller size target. We also need to record
				// it for HW moves (e.g. Devil May Cry subtitles).
				if (!height_invalid)
				{
					const GSVector2i target_size = GetValidSize(nullptr);
					if (!no_rt && is_zero_color_clear)
					{
						g_texture_cache->GetTargetSize(m_cached_ctx.FRAME.Block(), m_cached_ctx.FRAME.FBW, m_cached_ctx.FRAME.PSM,
							target_size.x, target_size.y);
					}
					if (!no_ds && is_zero_depth_clear)
					{
						g_texture_cache->GetTargetSize(m_cached_ctx.ZBUF.Block(), m_cached_ctx.FRAME.FBW, m_cached_ctx.ZBUF.PSM,
							target_size.x, target_size.y);
					}
				}

				no_rt |= is_zero_color_clear;
				no_ds |= is_zero_depth_clear;

				if (no_rt && no_ds)
				{
					CleanupDraw(false);
					m_forja_rep_left_at = __LINE__;
					return;
				}
			}
		}

		// If not a zero clear or the RT's aren't fully overwritten, we need to see if this is clearing for a future operation.
		// So if the FBP or Z being cleared isn't getting used next frame, clear the actual GS memory.
		if (!gs_mem_cleared)
		{
			const int get_next_ctx = m_env.PRIM.CTXT;
			const GSDrawingContext& next_ctx = m_env.CTXT[get_next_ctx];
			if ((!no_rt && next_ctx.FRAME.FBP != m_cached_ctx.FRAME.FBP) || (!no_ds && next_ctx.ZBUF.ZBP != m_cached_ctx.ZBUF.ZBP))
			{
				bool frame_masked = no_rt || (m_cached_ctx.FRAME.FBMSK & GSLocalMemory::m_psm[m_cached_ctx.FRAME.PSM].fmsk) || !IsOpaque() || !IsRTWritten();
				const bool z_masked = no_ds || m_cached_ctx.ZBUF.ZMSK;

				if (frame_masked && m_cached_ctx.FRAME.PSM == PSMCT32 && m_cached_ctx.FRAME.FBMSK == 0xFF000000u)
				{
					frame_masked = no_rt || !IsOpaque() || !IsRTWritten();
				}

				// Force clear of memory but don't invalidate anything.
				TryGSMemClear(frame_masked, false, false, 0, z_masked, false, false, 0);
			}
		}
	}

	GIFRegTEX0 TEX0 = {};
	GSTextureCache::Source* src = nullptr;
	TextureMinMaxResult tmm;
	bool possible_shuffle = false;
	bool draw_uses_target = false;
	// Disable texture mapping if the blend is black and using alpha from vertex.
	if (m_process_texture)
	{
		GIFRegCLAMP MIP_CLAMP = m_cached_ctx.CLAMP;
		GSVector2i hash_lod_range(0, 0);
		m_lod = GSVector2i(0, 0);

		// Code from the SW renderer
		if (IsMipMapActive())
		{
			const int interpolation = (context->TEX1.MMIN & 1) + 1; // 1: round, 2: tri

			int k = (m_context->TEX1.K + 8) >> 4;
			int lcm = m_context->TEX1.LCM;
			const int mxl = std::min<int>(static_cast<int>(m_context->TEX1.MXL), 6);

			if (static_cast<int>(m_vt.m_lod.x) >= mxl)
			{
				k = mxl; // set lod to max level
				lcm = 1; // constant lod
			}

			if (PRIM->FST)
			{
				pxAssert(lcm == 1);
				//pxAssert(((m_vt.m_min.t.uph(m_vt.m_max.t) == GSVector4::zero()).mask() & 3) == 3); // ratchet and clank (menu)

				lcm = 1;
			}

			if (lcm == 1)
			{
				m_lod.x = std::max<int>(k, 0);
				m_lod.y = m_lod.x;
			}
			else
			{
				// Not constant but who care !
				if (interpolation == 2)
				{
					// Mipmap Linear. Both layers are sampled, only take the big one
					m_lod.x = std::max<int>(static_cast<int>(floor(m_vt.m_lod.x)), 0);
				}
				else
				{
					// On GS lod is a fixed float number 7:4 (4 bit for the frac part)
#if 0
					m_lod.x = std::max<int>(static_cast<int>(round(m_vt.m_lod.x + 0.0625)), 0);
#else
					// Same as above with a bigger margin on rounding
					// The goal is to avoid 1 undrawn pixels around the edge which trigger the load of the big
					// layer.
					if (ceil(m_vt.m_lod.x) < m_vt.m_lod.y)
						m_lod.x = std::max<int>(static_cast<int>(round(m_vt.m_lod.x + 0.0625 + 0.01)), 0);
					else
						m_lod.x = std::max<int>(static_cast<int>(round(m_vt.m_lod.x + 0.0625)), 0);
#endif
				}

				m_lod.y = std::max<int>(static_cast<int>(ceil(m_vt.m_lod.y)), 0);
			}

			m_lod.x = std::min<int>(m_lod.x, mxl);
			m_lod.y = std::min<int>(m_lod.y, mxl);

			TEX0 = (m_lod.x == 0) ? m_cached_ctx.TEX0 : GetTex0Layer(m_lod.x);

			// upload the full chain (with offset) for the hash cache, in case some other texture uses more levels
			// for basic mipmapping, we can get away with just doing the base image, since all the mips get generated anyway.
			hash_lod_range = GSVector2i(m_lod.x, GSConfig.HWMipmap ? mxl : m_lod.x);

			MIP_CLAMP.MINU >>= m_lod.x;
			MIP_CLAMP.MINV >>= m_lod.x;
			MIP_CLAMP.MAXU >>= m_lod.x;
			MIP_CLAMP.MAXV >>= m_lod.x;

			for (int i = 0; i < m_lod.x; i++)
			{
				m_vt.m_min.t *= 0.5f;
				m_vt.m_max.t *= 0.5f;
			}

			GL_CACHE("HW: Mipmap LOD %d %d (%f %f) new size %dx%d (K %d L %u)", m_lod.x, m_lod.y, m_vt.m_lod.x, m_vt.m_lod.y, 1 << TEX0.TW, 1 << TEX0.TH, m_context->TEX1.K, m_context->TEX1.L);
		}
		else
		{
			TEX0 = m_cached_ctx.TEX0;
		}

		{ ORBIS_SEC_BEGIN(); tmm = GetTextureMinMax(TEX0, MIP_CLAMP, m_vt.IsLinear(), false); ORBIS_SEC_END(3); }

		// Snowblind games set TW/TH to 1024, and use UVs for smaller textures inside that.
		// Such textures usually contain junk in local memory, so try to make them smaller based on UVs.
		// We can only do this for UVs, because ST repeat won't be correct.

		if (GSConfig.UserHacks_EstimateTextureRegion && // enabled
			(PRIM->FST || (MIP_CLAMP.WMS == CLAMP_CLAMP && MIP_CLAMP.WMT == CLAMP_CLAMP)) && // UV or ST with clamp
			TEX0.TW >= 9 && TEX0.TH >= 9 && // 512x512
			MIP_CLAMP.WMS < CLAMP_REGION_CLAMP && MIP_CLAMP.WMT < CLAMP_REGION_CLAMP && // not using custom region
			((m_vt.m_max.t >= GSVector4(512.0f)).mask() & 0x3) == 0) // If the UVs actually are large, don't optimize.
		{
			// Clamp to the UVs of the texture. We could align this to something, but it ends up working better to just duplicate
			// for different sizes in the hash cache, rather than hashing more and duplicating based on local memory.
			const GSVector4i maxt(m_vt.m_max.t + GSVector4(m_vt.IsLinear() ? 0.5f : 0.0f));
			MIP_CLAMP.WMS = CLAMP_REGION_CLAMP;
			MIP_CLAMP.WMT = CLAMP_REGION_CLAMP;
			MIP_CLAMP.MINU = 0;
			MIP_CLAMP.MAXU = maxt.x >> m_lod.x;
			MIP_CLAMP.MINV = 0;
			MIP_CLAMP.MAXV = maxt.y >> m_lod.x;
			GL_CACHE("HW: Estimated texture region: %u,%u -> %u,%u", MIP_CLAMP.MINU, MIP_CLAMP.MINV, MIP_CLAMP.MAXU + 1,
				MIP_CLAMP.MAXV + 1);
		}

		GIFRegTEX0 FRAME_TEX0;
		bool shuffle_target = false;
		const u32 page_alignment = GSLocalMemory::IsPageAlignedMasked(m_cached_ctx.TEX0.PSM, m_r);
		const bool page_aligned = (page_alignment & 0xF0F0) != 0; // Make sure Y is page aligned.
		if (!no_rt && page_aligned && m_cached_ctx.ZBUF.ZMSK && GSLocalMemory::m_psm[m_cached_ctx.FRAME.PSM].bpp == 16 && GSLocalMemory::m_psm[m_cached_ctx.TEX0.PSM].trbpp <= 16 &&
			(m_vt.m_primclass == GS_SPRITE_CLASS || (m_vt.m_primclass == GS_TRIANGLE_CLASS && (idx_buff.tail % 6) == 0 && TrianglesAreQuads(true) && idx_buff.tail > 6)))
		{
			// Tail check is to make sure we have enough strips to go all the way across the page, or if it's using a region clamp could be used to draw strips.
			if (GSLocalMemory::m_psm[m_cached_ctx.TEX0.PSM].bpp == 16 &&
				(idx_buff.tail >= (m_cached_ctx.TEX0.TBW * 2) || m_cached_ctx.TEX0.TBP0 == m_cached_ctx.FRAME.Block() || m_cached_ctx.CLAMP.WMS > CLAMP_CLAMP || m_cached_ctx.CLAMP.WMT > CLAMP_CLAMP))
			{
				const GSVertex* v = &vtx_buff.buff[0];

				const int first_x = std::clamp((static_cast<int>(((v[0].XYZ.X - m_context->XYOFFSET.OFX) + 8))) >> 4, 0, 2048);
				const bool offset_last = PRIM->FST ? (v[1].U > v[0].U) : ((v[1].ST.S / v[1].RGBAQ.Q) > (v[0].ST.S / v[1].RGBAQ.Q));
				const int first_u = PRIM->FST ? ((v[0].U + (offset_last ? 0 : 9)) >> 4) : std::clamp(static_cast<int>(((1 << m_cached_ctx.TEX0.TW) * (v[0].ST.S / v[1].RGBAQ.Q)) + (offset_last ? 0.0f : 0.6f)), 0, 2048);
				const int second_u = PRIM->FST ? ((v[1].U + (offset_last ? 9 : 0)) >> 4) : std::clamp(static_cast<int>(((1 << m_cached_ctx.TEX0.TW) * (v[1].ST.S / v[1].RGBAQ.Q)) + (offset_last ? 0.6f : 0.0f)), 0, 2048);
				// offset coordinates swap around RG/BA. (Ace Combat)
				const u32 minv = m_cached_ctx.CLAMP.MINV;
				const u32 minu = m_cached_ctx.CLAMP.MINU;
				// Make sure minu or minv are actually a mask on some bits, false positives of games setting 512 (0x1ff) are not masks used for shuffles.
				const bool rgba_shuffle = ((m_cached_ctx.CLAMP.WMS == m_cached_ctx.CLAMP.WMT && m_cached_ctx.CLAMP.WMS == CLAMP_REGION_REPEAT) && (minu && minv && ((minu + 1 & minu) || (minv + 1 & minv))));
				const bool shuffle_coords = ((first_x ^ first_u) & 0xF) == 8 || rgba_shuffle;

				// Round up half of second coord, it can sometimes be slightly under.
				const int draw_width = std::abs(v[1].XYZ.X + 9 - v[0].XYZ.X) >> 4;
				const int read_width = std::abs(second_u - first_u);

				// m_skip check is just mainly for NFS Undercover, but should hopefully pick up any other games which rewrite shuffles.
				shuffle_target = shuffle_coords && (((draw_width & 7) == 0 && std::abs(draw_width - read_width) <= 1) || m_skip > 50);
			}

			// It's possible it's writing to an old 32bit target, but is actually just a 16bit copy, so let's make sure it's actually using a mask.
			if (!shuffle_target)
			{
				bool shuffle_channel_reads = !m_cached_ctx.FRAME.FBMSK;
				const u32 increment = (m_vt.m_primclass == GS_TRIANGLE_CLASS) ? 3 : 2;
				const GSVertex* v = &vtx_buff.buff[0];

				if (shuffle_channel_reads)
				{
					for (u32 i = 0; i < idx_buff.tail; i += increment)
					{
						const int first_u = (PRIM->FST ? v[i].U : static_cast<int>(v[i].ST.S / v[(increment == 2) ? i + 1 : i].RGBAQ.Q)) >> 4;
						const int second_u = (PRIM->FST ? v[i + 1].U : static_cast<int>(v[i + 1].ST.S / v[i + 1].RGBAQ.Q)) >> 4;
						const int vector_width = std::abs(v[i + 1].XYZ.X - v[i].XYZ.X) / 16;
						const int tex_width = std::abs(second_u - first_u);
						const int first_vector = (static_cast<int>(v[i].XYZ.X + 8) - static_cast<int>(m_context->XYOFFSET.OFX)) / 16;
						// & 7 just a quicker way of doing % 8
						// If the first vector is the same position as the first_u, then it's not shuffling, it's just copying.
						if ((vector_width & 7) != 0 || (tex_width & 7) != 0 || tex_width != vector_width || first_vector == first_u)
						{
							shuffle_channel_reads = false;
							break;
						}
					}
				}
				if (m_cached_ctx.FRAME.FBMSK || shuffle_channel_reads)
				{
					// FBW is going to be wrong for channel shuffling into a new target, so take it from the source.
					FRAME_TEX0.U64 = 0;
					FRAME_TEX0.TBP0 = m_cached_ctx.FRAME.Block();
					FRAME_TEX0.TBW = m_cached_ctx.FRAME.FBW;
					FRAME_TEX0.PSM = m_cached_ctx.FRAME.PSM;

					GSTextureCache::Target* tgt = g_texture_cache->FindOverlappingTarget(FRAME_TEX0.TBP0, GSLocalMemory::GetEndBlockAddress(FRAME_TEX0.TBP0, FRAME_TEX0.TBW, FRAME_TEX0.PSM, m_r));

					if (tgt)
						shuffle_target = tgt->m_32_bits_fmt;
					else
						shuffle_target = shuffle_channel_reads;

					tgt = nullptr;
				}
			}
		}
		const bool is_possible_channel_shuffle = IsPossibleChannelShuffle();
		possible_shuffle = !no_rt && (((shuffle_target /*&& GSLocalMemory::m_psm[m_cached_ctx.FRAME.PSM].bpp == 16*/) /*|| (m_cached_ctx.FRAME.Block() == m_cached_ctx.TEX0.TBP0 && ((m_cached_ctx.TEX0.PSM & 0x6) || m_cached_ctx.FRAME.PSM != m_cached_ctx.TEX0.PSM))*/) || is_possible_channel_shuffle);
		const u32 channel_shuffle_targets = is_possible_channel_shuffle ? EmulateChannelShuffle(nullptr, true) : ChannelFetch_NONE;
		const bool need_aem_color = GSLocalMemory::m_psm[m_cached_ctx.TEX0.PSM].trbpp <= 24 && GSLocalMemory::m_psm[m_cached_ctx.TEX0.PSM].pal == 0 && ((NeedsBlending() && m_context->ALPHA.C == 0) || IsDiscardingDstAlpha()) && m_cached_ctx.TEXA.AEM;
		const u32 color_mask = (m_vt.m_max.c > GSVector4i::zero()).mask();
		const bool texture_function_color = m_cached_ctx.TEX0.TFX == TFX_DECAL || (color_mask & 0xFFF) || (m_cached_ctx.TEX0.TFX > TFX_DECAL && (color_mask & 0xF000));
		const bool texture_function_alpha = m_cached_ctx.TEX0.TFX != TFX_MODULATE || (color_mask & 0xF000);
		const bool color_used = (is_possible_channel_shuffle && channel_shuffle_targets != ChannelFetch_ALPHA) || (!is_possible_channel_shuffle && ((texture_function_color && (!PRIM->ABE || (NeedsBlending() && IsUsingCsInBlend())) && ((m_cached_ctx.FRAME.FBMSK & (fm_mask & 0x00FFFFFF)) != (fm_mask & 0x00FFFFFF))) || need_aem_color));
		const bool alpha_used = (is_possible_channel_shuffle && channel_shuffle_targets == ChannelFetch_ALPHA) || (!is_possible_channel_shuffle && (m_context->TEX0.TCC && texture_function_alpha) && ((NeedsBlending() && IsUsingAsInBlend()) || (m_cached_ctx.TEST.ATE && m_cached_ctx.TEST.ATST > ATST_ALWAYS) || (m_cached_ctx.FRAME.FBMSK & (fm_mask & 0xFF000000)) != (fm_mask & 0xFF000000)));
		const bool req_color = (GSUtil::GetChannelMask(m_context->TEX0.PSM) & 0x7) && color_used;
		const bool req_alpha = (GSUtil::GetChannelMask(m_context->TEX0.PSM) == 0x8 && (color_used || alpha_used)) || ((GSUtil::GetChannelMask(m_context->TEX0.PSM) & 0x8) && alpha_used);

		// TODO: Be able to send an alpha of 1.0 (blended with vertex alpha maybe?) so we can avoid sending the texture, since we don't always need it.
		// Example games: Evolution Snowboarding, Final Fantasy Dirge of Cerberus, Red Dead Revolver, Stuntman, Tony Hawk's Underground 2, Ultimate Spider-Man.
		if (!req_color && !req_alpha)
		{
			m_process_texture = false;
			possible_shuffle = false;
			m_channel_shuffle = false; // 589: see below
		}
		else
		{
			{ ORBIS_SEC_BEGIN(); src = tex_psm.depth ? g_texture_cache->LookupDepthSource(true, TEX0, m_cached_ctx.TEXA, MIP_CLAMP, tmm.coverage, possible_shuffle, m_vt.IsLinear(), m_cached_ctx.FRAME, req_color, req_alpha)
			                    : g_texture_cache->LookupSource(true, TEX0, m_cached_ctx.TEXA, MIP_CLAMP, tmm.coverage, (GSConfig.HWMipmap || GSConfig.TriFilter == TriFiltering::Forced) ? &hash_lod_range : nullptr,
			                         possible_shuffle, m_vt.IsLinear(), m_cached_ctx.FRAME, req_color, req_alpha); ORBIS_SEC_END(0); }
			ForjaGsTime::NoteSource(src && (src->m_target || src->m_from_target)); // the meter: a texture that is a render target

			if (!src) [[unlikely]]
			{
				GL_INS("HW: ERROR: Source lookup failed, skipping.");
				CleanupDraw(true);
				m_forja_rep_left_at = __LINE__;
				return;
			}



			const u32 draw_end = GSLocalMemory::GetEndBlockAddress(m_cached_ctx.FRAME.Block(), m_cached_ctx.FRAME.FBW, m_cached_ctx.FRAME.PSM, m_r) + 1;
			const u32 draw_start = GSLocalMemory::GetStartBlockAddress(m_cached_ctx.FRAME.Block(), m_cached_ctx.FRAME.FBW, m_cached_ctx.FRAME.PSM, m_r);
			draw_uses_target = src->m_from_target && ((src->m_from_target_TEX0.TBP0 <= draw_start && src->m_from_target->UnwrappedEndBlock() > m_cached_ctx.FRAME.Block()) ||
			                                          (m_cached_ctx.FRAME.Block() < src->m_from_target_TEX0.TBP0 && draw_end > src->m_from_target_TEX0.TBP0));

			if (possible_shuffle && GSLocalMemory::m_psm[m_cached_ctx.TEX0.PSM].bpp != 16)
				possible_shuffle &= draw_uses_target;

			const bool shuffle_source = possible_shuffle && src && ((src->m_from_target != nullptr && GSLocalMemory::m_psm[src->m_from_target->m_TEX0.PSM].bpp != 16) || m_skip);

			if (!shuffle_source && possible_shuffle)
			{
				const bool is_16bit_copy = m_cached_ctx.TEX0.TBP0 != m_cached_ctx.FRAME.Block() && shuffle_target && IsOpaque() && !(context->TEX1.MMIN & 1) && !src->m_32_bits_fmt && m_cached_ctx.FRAME.FBMSK;
				possible_shuffle &= is_16bit_copy || (m_cached_ctx.TEX0.TBP0 == m_cached_ctx.FRAME.Block() && shuffle_target);
			}
			// We don't know the alpha range of direct sources when we first tried to optimize the alpha test.
			// Moving the texture lookup before the ATST optimization complicates things a lot, so instead,
			// recompute it, and everything derived from it again if it changes.
			// No channel shuffle as the alpha of a target used a source is meaningless to us,
			// since it's not really an indexed texture.
			if (!IsPossibleChannelShuffle() && src->m_valid_alpha_minmax)
			{
				CalcAlphaMinMax(src->m_alpha_minmax.first, src->m_alpha_minmax.second);

				u32 new_fm = m_context->FRAME.FBMSK;
				u32 new_zm = (m_cached_ctx.ZBUF.ZMSK || m_cached_ctx.TEST.ZTE == 0 ||
				             (m_cached_ctx.TEST.ATE && m_cached_ctx.TEST.ATST == ZTST_NEVER && m_cached_ctx.TEST.AFAIL != AFAIL_ZB_ONLY)) ?
				             0xffffffffu :
				             0;
				if (m_cached_ctx.TEST.ATE && GSRenderer::TryAlphaTest(new_fm, new_zm))
				{
					m_cached_ctx.TEST.ATE = false;
					m_cached_ctx.FRAME.FBMSK = new_fm;
					m_cached_ctx.ZBUF.ZMSK = (new_zm != 0);
					fm = new_fm;
					zm = new_zm;
					no_rt = no_rt || (!m_cached_ctx.TEST.DATE && !IsRTWritten());
					no_ds = no_ds || (zm != 0 && all_depth_tests_pass) ||
					        // Depth will be written through the RT
					        (!no_rt && m_cached_ctx.FRAME.FBP == m_cached_ctx.ZBUF.ZBP && !PRIM->TME && zm == 0 && (fm & fm_mask) == 0 && m_cached_ctx.TEST.ZTE) ||
					        // No color or Z being written.
					        (no_rt && zm != 0);
				}
				else
				{
					no_rt = no_rt || (!m_cached_ctx.TEST.DATE && !IsRTWritten());
					no_ds = no_ds ||
					        // Depth will be written through the RT
					        (!no_rt && m_cached_ctx.FRAME.FBP == m_cached_ctx.ZBUF.ZBP && !PRIM->TME && zm == 0 && (fm & fm_mask) == 0 && m_cached_ctx.TEST.ZTE) ||
					        // No color or Z being written.
					        (no_rt && zm != 0);
				}

				if (no_rt && no_ds)
				{
					GL_INS("HW: Late draw cancel.");
					CleanupDraw(true);
					m_forja_rep_left_at = __LINE__;
					return;
				}
			}
		}
	}
	else
		m_channel_shuffle = false; // 589 in the app: with no texture there is nothing to shuffle, and GetValidSize asks it for its size

	// Urban Reign trolls by scissoring a draw to a target at 0x0-0x117F to 378x449 which ends up the size being rounded up to 640x480
	// causing the buffer to expand to around 0x1400, which makes a later framebuffer at 0x1180 to fail to be created correctly.
	// We can cheese this by checking if the Z is masked and the resultant colour is going to be black anyway.
	const bool output_black = NeedsBlending() && ((m_context->ALPHA.A == 1 && m_context->ALPHA.D > 1) || (m_context->ALPHA.IsBlack() && m_context->ALPHA.D != 1)) && m_draw_env->COLCLAMP.CLAMP == 1;
	const bool can_expand = !(m_cached_ctx.ZBUF.ZMSK && output_black);

	// Estimate size based on the scissor rectangle and height cache.
	GSVector2i t_size = GetTargetSize(src, can_expand, possible_shuffle);
	const GSVector4i t_size_rect = GSVector4i::loadh(t_size);

	// Ensure draw rect is clamped to framebuffer size. Necessary for updating valid area.
	const GSVector4i unclamped_draw_rect = m_r;

	float target_scale = GetTextureScaleFactor();
	bool scaled_copy = false;
	int scale_draw = IsScalingDraw(src, m_primitive_covers_without_gaps != NoGapsType::GapsFound);
	m_downscale_source = false;

	if (GSConfig.UserHacks_NativeScaling != GSNativeScaling::Off)
	{
		if (target_scale > 1.0f && scale_draw > 0)
		{
			// 1 == Downscale, so we need to reduce the size of the target also.
			// 2 == Upscale, so likely putting it over the top of the render target.
			if (scale_draw == 1)
			{
				m_downscale_source = src->m_from_target ? src->m_from_target->GetScale() > 1.0f : false;
				const bool highlights_only = m_cached_ctx.TEST.ATE || (PRIM->ABE && m_context->ALPHA.C == 2 && m_context->ALPHA.FIX == 255);
				// If it's alpha tested/stenciling for the bloom, we don't want to using the Upscaled versions. Also if the source is already native scale, may as well keep it so.
				// Overlap check is for games such as Tomb Raider, where it recursively downsamples.
				// Also make sure this isn't a blend, just draw (possibly with modulation).
				if (GSConfig.UserHacks_NativeScaling < GSNativeScaling::NormalUpscaled || highlights_only || !PRIM->ABE || (src->m_from_target && src->m_from_target->Overlaps(m_cached_ctx.FRAME.Block(), m_cached_ctx.FRAME.FBW, m_cached_ctx.FRAME.PSM, m_r)))
				{
					target_scale = 1.0f;
				}
			}
			else
				m_downscale_source = ((GSConfig.UserHacks_NativeScaling != GSNativeScaling::Aggressive && GSConfig.UserHacks_NativeScaling != GSNativeScaling::AggressiveUpscaled) || !src->m_from_target) ? false : src->m_from_target->GetScale() > 1.0f; // Bad for GTA + Full Spectrum Warrior, good for Sacred Blaze + Parappa.
		}
		else
		{
			// if it's directly copying keep the scale - Ratchet and clank hits this, stops edge garbage happening.
			// Keep it to small targets of 256 or lower.
			if (scale_draw == -1 && src && (!src->m_from_target || (src->m_from_target && src->m_from_target->m_downscaled)) && ((static_cast<int>(m_cached_ctx.FRAME.FBW * 64) <= (PCRTCDisplays.GetResolution().x >> 1) &&
				(GSVector4i(m_vt.m_min.p).xyxy() == GSVector4i(m_vt.m_min.t).xyxy()).alltrue() && (GSVector4i(m_vt.m_max.p).xyxy() == GSVector4i(m_vt.m_max.t).xyxy()).alltrue()) || possible_shuffle))
			{
				target_scale = src->m_from_target ? src->m_from_target->GetScale() : 1.0f;
				scale_draw = 1;
				scaled_copy = true;
			}
		}
	}

	if (IsPossibleChannelShuffle() && src && src->m_from_target && src->m_from_target->GetScale() != target_scale)
	{
		target_scale = src->m_from_target->GetScale();
	}
	// This upscaling hack is for games which construct P8 textures by drawing a bunch of small sprites in C32,
	// then reinterpreting it as P8. We need to keep the off-screen intermediate textures at native resolution,
	// but not propagate that through to the normal render targets. Test Case: Crash Wrath of Cortex.
	if (no_ds && src && !m_channel_shuffle && src->m_from_target && (GSConfig.UserHacks_NativePaletteDraw || (src->m_target_direct && src->m_from_target->m_downscaled && scale_draw <= 1)) &&
		src->m_scale == 1.0f && (src->m_TEX0.PSM == PSMT8 || src->m_TEX0.TBP0 == m_cached_ctx.FRAME.Block()))
	{
		GL_CACHE("HW: Using native resolution for target based on texture source");
		target_scale = 1.0f;
	}

	if (!m_process_texture && tex_is_rt)
	{
		tex_is_rt = (m_process_texture && m_cached_ctx.TEX0.TBP0 >= m_cached_ctx.FRAME.Block() &&
			m_cached_ctx.TEX0.TBP0 < frame_end_bp);
		preserve_rt_rgb = (!no_rt && (!IsDiscardingDstRGB() || not_writing_to_all || tex_is_rt));
		preserve_rt_alpha =
			(!no_rt && (!IsDiscardingDstAlpha() || not_writing_to_all ||
				(tex_is_rt && GSLocalMemory::m_psm[m_cached_ctx.TEX0.PSM].trbpp != 24)));
		preserve_rt_color = preserve_rt_rgb || preserve_rt_alpha;
	}

	GSTextureCache::Target* rt = nullptr;
	GIFRegTEX0 FRAME_TEX0;
	const GSLocalMemory::psm_t& frame_psm = GSLocalMemory::m_psm[m_cached_ctx.FRAME.PSM];

	m_in_target_draw = false;
	m_target_offset = 0;

	GSTextureCache::Target* ds = nullptr;
	GIFRegTEX0 ZBUF_TEX0;
	ZBUF_TEX0.U64 = 0;

	if (!no_ds)
	{
		ZBUF_TEX0.TBP0 = m_cached_ctx.ZBUF.Block();
		ZBUF_TEX0.TBW = m_cached_ctx.FRAME.FBW;
		ZBUF_TEX0.PSM = m_cached_ctx.ZBUF.PSM;

		{ ORBIS_SEC_BEGIN(); ds = g_texture_cache->LookupDrawTarget(ZBUF_TEX0, t_size, target_scale, GSTextureCache::DepthStencil,
			m_cached_ctx.DepthWrite(), 0, force_preload, preserve_depth, preserve_depth, unclamped_draw_rect, IsPossibleChannelShuffle(), is_possible_mem_clear && ZBUF_TEX0.TBP0 != m_cached_ctx.FRAME.Block(), !no_rt,
			src, nullptr, -1); ORBIS_SEC_END(2); }

		ZBUF_TEX0.TBW = m_channel_shuffle ? src->m_from_target_TEX0.TBW : m_cached_ctx.FRAME.FBW;

		if (!ds && m_cached_ctx.FRAME.FBP != m_cached_ctx.ZBUF.ZBP)
		{
			ds = g_texture_cache->CreateTarget(ZBUF_TEX0, t_size, GetValidSize(src, possible_shuffle), target_scale, GSTextureCache::DepthStencil,
				true, 0, false, force_preload, preserve_depth, m_r, src);
			if (!ds) [[unlikely]]
			{
				GL_INS("HW: ERROR: Failed to create ZBUF target, skipping.");
				CleanupDraw(true);
				m_forja_rep_left_at = __LINE__;
				return;
			}
		}
		else
		{
			// If it failed to check depth test earlier, we can now check the top bits from the alpha to get a bit more accurate picture.
			if (((zm && m_cached_ctx.TEST.ZTST > ZTST_ALWAYS) || (m_vt.m_eq.z && m_cached_ctx.TEST.ZTST == ZTST_GEQUAL)) && GSLocalMemory::m_psm[m_cached_ctx.ZBUF.PSM].trbpp == 32)
			{
				if (ds && ds->m_alpha_max != 0) // 589 in the app: none yet when FBP = ZBP
				{
					const u32 max_z = (static_cast<u64>(ds->m_alpha_max + 1) << 24) - 1;

					switch (m_cached_ctx.TEST.ZTST)
					{
						case ZTST_GEQUAL:
							// Every Z value will pass
							if (max_z <= m_vt.m_min.p.z)
							{
								m_cached_ctx.TEST.ZTST = ZTST_ALWAYS;
								if (zm)
								{
									ds = nullptr;
									no_ds = true;
								}
							}
							break;
						case ZTST_GREATER:
							// Every Z value will pass
							if (max_z < m_vt.m_min.p.z)
							{
								m_cached_ctx.TEST.ZTST = ZTST_ALWAYS;
								if (zm)
								{
									ds = nullptr;
									no_ds = true;
								}
							}
							break;
						default:
							break;
					}
				}
			}
		}

		if (no_rt && ds && ds->m_TEX0.TBP0 != m_cached_ctx.ZBUF.Block())
		{
			const GSLocalMemory::psm_t& zbuf_psm = GSLocalMemory::m_psm[m_cached_ctx.ZBUF.PSM];
			int vertical_offset = ((static_cast<int>(m_cached_ctx.ZBUF.Block() - ds->m_TEX0.TBP0) / 32) / std::max(static_cast<int>(ds->m_TEX0.TBW), 1)) * zbuf_psm.pgs.y; // I know I could just not shift it..
			int texture_offset = 0;
			int horizontal_offset = ((static_cast<int>((m_cached_ctx.ZBUF.Block() - ds->m_TEX0.TBP0)) / 32) % static_cast<int>(std::max(ds->m_TEX0.TBW, 1U))) * zbuf_psm.pgs.x;
			// Used to reduce the offset made later in channel shuffles
			m_target_offset = std::abs(static_cast<int>((m_cached_ctx.ZBUF.Block() - ds->m_TEX0.TBP0)) >> 5);

			if (vertical_offset < 0)
			{
				ds->m_TEX0.TBP0 = m_cached_ctx.ZBUF.Block();
				GSVector2i new_size = ds->m_unscaled_size;
				// Make sure to use the original format for the offset.
				const int new_offset = std::abs((vertical_offset / zbuf_psm.pgs.y) * GSLocalMemory::m_psm[ds->m_TEX0.PSM].pgs.y);
				texture_offset = new_offset;

				new_size.y += new_offset;

				const GSVector4i new_drect = GSVector4i(0, new_offset * ds->m_scale, new_size.x * ds->m_scale, new_size.y * ds->m_scale);
				ds->ResizeTexture(new_size.x, new_size.y, true, true, new_drect);

				if (src && src->m_from_target && src->m_from_target == ds && src->m_target_direct)
				{
					src->m_texture = ds->m_texture;

					// If we've moved it and the source is expecting to be inside this target, we need to update the region to point to it.
					int max_region_y = src->m_region.GetMaxY() + new_offset;
					if (max_region_y == new_offset)
						max_region_y = new_size.y;

					src->m_region.SetY(src->m_region.GetMinY() + new_offset, max_region_y);
				}

				ds->m_valid.y += new_offset;
				ds->m_valid.w += new_offset;
				ds->m_drawn_since_read.y += new_offset;
				ds->m_drawn_since_read.w += new_offset;

				g_texture_cache->CombineAlignedInsideTargets(ds, src);

				if (ds->m_dirty.size())
				{
					for (int i = 0; i < static_cast<int>(ds->m_dirty.size()); i++)
					{
						ds->m_dirty[i].r.y += new_offset;
						ds->m_dirty[i].r.w += new_offset;
					}
				}

				t_size.y += std::abs(vertical_offset);
				vertical_offset = 0;
			}

			if (horizontal_offset < 0)
			{
				// Thankfully this doesn't really happen, but catwoman moves the framebuffer backwards 1 page with a channel shuffle, which is really messy and not easy to deal with.
				// Hopefully the quick channel shuffle will just guess this and run with it.
				ds->m_TEX0.TBP0 += horizontal_offset;
				GSTextureCache::ForjaRepBump(ForjaGsRepeat::BumpResize); // 330 in the app: moved to another address
				horizontal_offset = 0;
			}

			if (vertical_offset || horizontal_offset)
			{
				GSVertex* v = &vtx_buff.buff[0];
				const u32 tail = vtx_buff.tail;

				for (u32 i = 0; i < tail; i++)
				{
					v[i].XYZ.X += horizontal_offset << 4;
					v[i].XYZ.Y += vertical_offset << 4;
				}

				if (texture_offset && src && src->m_from_target && src->m_target_direct && src->m_from_target == ds)
				{
					GSVector4i src_region = src->GetRegionRect();

					if (src_region.rempty())
					{
						src_region = GSVector4i::loadh(ds->m_unscaled_size);
						src_region.y += texture_offset;
					}
					else
					{
						src_region.y += texture_offset;
						src_region.w += texture_offset;
					}
					src->m_region.SetX(src_region.x, src_region.z);
					src->m_region.SetY(src_region.y, src_region.w);
				}

				m_context->scissor.in.x += horizontal_offset;
				m_context->scissor.in.z += horizontal_offset;
				m_context->scissor.in.y += vertical_offset;
				m_context->scissor.in.w += vertical_offset;
				m_r.y += vertical_offset;
				m_r.w += vertical_offset;
				m_r.x += horizontal_offset;
				m_r.z += horizontal_offset;
				m_in_target_draw = ds->m_TEX0.TBP0 != m_cached_ctx.ZBUF.Block();
				m_vt.m_min.p.x += horizontal_offset;
				m_vt.m_max.p.x += horizontal_offset;
				m_vt.m_min.p.y += vertical_offset;
				m_vt.m_max.p.y += vertical_offset;

				t_size.y = ds->m_unscaled_size.y - vertical_offset;
				t_size.x = ds->m_unscaled_size.x - horizontal_offset;
			}

			// Don't resize if the BPP don't match.
			GSVector2i new_size = GetValidSize(src, possible_shuffle);
			if (new_size.x > ds->m_unscaled_size.x || new_size.y > ds->m_unscaled_size.y)
			{
				const u32 new_width = std::max(new_size.x, ds->m_unscaled_size.x);
				const u32 new_height = std::max(new_size.y, ds->m_unscaled_size.y);

				//DevCon.Warning("HW: Resizing texture %d x %d draw %lld", ds->m_unscaled_size.x, new_height, s_n);
				ds->ResizeTexture(new_width, new_height);
			}
			else if ((IsPageCopy() || is_possible_mem_clear) && m_r.width() <= zbuf_psm.pgs.x && m_r.height() <= zbuf_psm.pgs.y)
			{
				const int get_next_ctx = m_env.PRIM.CTXT;
				const GSDrawingContext& next_ctx = m_env.CTXT[get_next_ctx];
				GSVector4i update_valid = GSVector4i::loadh(GSVector2i(horizontal_offset + GSLocalMemory::m_psm[m_cached_ctx.ZBUF.PSM].pgs.x, GSLocalMemory::m_psm[m_cached_ctx.ZBUF.PSM].pgs.y + vertical_offset));
				ds->UpdateValidity(update_valid, true);
				if (is_possible_mem_clear)
				{
					if ((horizontal_offset + GSLocalMemory::m_psm[m_cached_ctx.ZBUF.PSM].pgs.x) >= static_cast<int>(ds->m_TEX0.TBW * 64) && next_ctx.ZBUF.Block() == (m_cached_ctx.ZBUF.Block() + 0x20))
					{
						update_valid.x = 0;
						update_valid.z = GSLocalMemory::m_psm[m_cached_ctx.ZBUF.PSM].pgs.x;
						update_valid.y += GSLocalMemory::m_psm[m_cached_ctx.ZBUF.PSM].pgs.y;
						update_valid.w += GSLocalMemory::m_psm[m_cached_ctx.ZBUF.PSM].pgs.y;
						ds->UpdateValidity(update_valid, true);
					}
				}
			}
		}
	}

	if (!no_rt)
	{
		possible_shuffle |= draw_sprite_tex && m_process_texture && m_primitive_covers_without_gaps != NoGapsType::FullCover &&
		                    (((src && src->m_target && src->m_from_target && src->m_from_target->m_32_bits_fmt) &&
		                      (GSLocalMemory::m_psm[m_cached_ctx.TEX0.PSM].bpp == 16 || draw_uses_target) &&
		                      GSLocalMemory::m_psm[m_cached_ctx.FRAME.PSM].bpp == 16) ||
		                     IsPossibleChannelShuffle());

		const bool possible_horizontal_texture_shuffle = possible_shuffle && src && src->m_from_target && m_r.w <= src->m_from_target->m_valid.w && m_r.z > src->m_from_target->m_valid.z && m_cached_ctx.FRAME.FBW > src->m_from_target_TEX0.TBW;

		// FBW is going to be wrong for channel shuffling into a new target, so take it from the source.
		FRAME_TEX0.U64 = 0;
		FRAME_TEX0.TBP0 = ((m_last_channel_shuffle_end_block + 1) == m_cached_ctx.FRAME.Block() && possible_shuffle) ? m_last_channel_shuffle_fbp : m_cached_ctx.FRAME.Block();
		FRAME_TEX0.TBW = (possible_horizontal_texture_shuffle || (possible_shuffle && src && src->m_from_target && IsPossibleChannelShuffle() && m_cached_ctx.FRAME.FBW <= 2)) ? src->m_from_target_TEX0.TBW : m_cached_ctx.FRAME.FBW;
		FRAME_TEX0.PSM = m_cached_ctx.FRAME.PSM;

		// Don't clamp on shuffle, the height cache may troll us with the REAL height.
		if (!possible_shuffle && m_split_texture_shuffle_pages == 0)
			m_r = m_r.rintersect(t_size_rect);

		GSVector4i lookup_rect = unclamped_draw_rect;
		// Do the lookup with the real format on a shuffle, if possible.
		if (possible_shuffle && GSLocalMemory::m_psm[m_cached_ctx.TEX0.PSM].bpp == 16 && GSLocalMemory ::m_psm[m_cached_ctx.FRAME.PSM].bpp == 16)
		{
			// Creating a new target on a shuffle, possible temp buffer, but let's try to get the real format.
			const int get_next_ctx = (m_state_flush_reason == CONTEXTCHANGE) ? m_env.PRIM.CTXT : m_backed_up_ctx;
			const GSDrawingContext& next_ctx = m_env.CTXT[get_next_ctx];

			if (next_ctx.FRAME.Block() == FRAME_TEX0.TBP0 && next_ctx.FRAME.PSM != FRAME_TEX0.PSM)
				FRAME_TEX0.PSM = next_ctx.FRAME.PSM;
			// Be careful of the next draw being a channel shuffle!
			else if (next_ctx.TEX0.TBP0 == FRAME_TEX0.TBP0 && next_ctx.TEX0.PSM != FRAME_TEX0.PSM && GSLocalMemory::m_psm[next_ctx.TEX0.PSM].trbpp >= 16)
				FRAME_TEX0.PSM = next_ctx.TEX0.PSM;
			else
				FRAME_TEX0.PSM = PSMCT32; // Guess full color if no upcoming hint, it'll fix itself later.

			// This is just for overlap detection, it doesn't matter which direction we do this in
			if (GSLocalMemory::m_psm[FRAME_TEX0.PSM].bpp == 32 && src && src->m_from_target)
			{
				// Shuffling with a double width (Sonic Unleashed for example which does a wierd shuffle/not shuffle green backup/restore).
				if (std::abs((lookup_rect.width() / 2) - src->m_from_target->m_unscaled_size.x) <= 8)
				{
					lookup_rect.x /= 2;
					lookup_rect.z /= 2;
				}
				else
				{
					lookup_rect.y /= 2;
					lookup_rect.w /= 2;
				}
			}
		}

		// Normally we would use 1024 here to match the clear above, but The Godfather does a 1023x1023 draw instead
		// (very close to 1024x1024, but apparently the GS rounds down..). So, catch that here, we don't want to
		// create that target, because the clear isn't black, it'll hang around and never get invalidated.
		const bool is_large_rect = (t_size.y >= t_size.x) && m_r.w >= 1023 && m_primitive_covers_without_gaps == NoGapsType::FullCover;
		const bool is_clear = is_possible_mem_clear && is_large_rect;

		// Preserve downscaled target when copying directly from a downscaled target, or it's a normal draw using a downscaled target. Clears that are drawing to the target can also preserve size.
		// Of course if this size is different (in width) or this is a shuffle happening, this will be bypassed.
		const bool preserve_downscale_draw = (GSConfig.UserHacks_NativeScaling != GSNativeScaling::Off && ((std::abs(scale_draw) == 1 && !scaled_copy) || (scale_draw == 0 && src && src->m_from_target && src->m_from_target->m_downscaled))) || is_possible_mem_clear == ClearType::ClearWithDraw;

		{ ORBIS_SEC_BEGIN(); rt = g_texture_cache->LookupDrawTarget(FRAME_TEX0, t_size, ((src && src->m_scale != 1) && (GSConfig.UserHacks_NativeScaling == GSNativeScaling::Normal || GSConfig.UserHacks_NativeScaling == GSNativeScaling::NormalUpscaled) && !possible_shuffle) ? GetTextureScaleFactor() : target_scale, GSTextureCache::RenderTarget, true,
			fm, force_preload, preserve_rt_rgb, preserve_rt_alpha, lookup_rect, possible_shuffle, is_possible_mem_clear && FRAME_TEX0.TBP0 != m_cached_ctx.ZBUF.Block(),
			GSConfig.UserHacks_NativeScaling != GSNativeScaling::Off && preserve_downscale_draw && is_possible_mem_clear != ClearType::NormalClear, src, ds, (no_ds || !ds) ? -1 : (m_cached_ctx.ZBUF.Block() - ds->m_TEX0.TBP0)); ORBIS_SEC_END(1); }

		// Draw skipped because it was a clear and there was no target.
		if (!rt)
		{
			if (is_clear)
			{
				GL_INS("HW: Clear draw with no target, skipping.");

				const bool is_zero_color_clear = (GetConstantDirectWriteMemClearColor() == 0 && !preserve_rt_color);
				const bool is_zero_depth_clear = (GetConstantDirectWriteMemClearDepth() == 0 && !preserve_depth);
				const u32 rt_end_bp = GSLocalMemory::GetUnwrappedEndBlockAddress(
					m_cached_ctx.FRAME.Block(), m_cached_ctx.FRAME.FBW, m_cached_ctx.FRAME.PSM, m_r);
				const u32 ds_end_bp = GSLocalMemory::GetUnwrappedEndBlockAddress(
					m_cached_ctx.ZBUF.Block(), m_cached_ctx.FRAME.FBW, m_cached_ctx.ZBUF.PSM, m_r);
				TryGSMemClear(no_rt, preserve_rt_color, is_zero_color_clear, rt_end_bp,
					no_ds, preserve_depth, is_zero_depth_clear, ds_end_bp);

				CleanupDraw(true);
				m_forja_rep_left_at = __LINE__;
				return;
			}
			else if (src && IsPageCopy() && src->m_from_target && m_cached_ctx.TEX0.TBP0 >= src->m_from_target->m_TEX0.TBP0 && m_cached_ctx.FRAME.FBW < ((src->m_from_target->m_TEX0.TBW + 1) >> 1))
			{
				FRAME_TEX0.TBW = src->m_from_target->m_TEX0.TBW;
			}

			if (possible_shuffle && IsSplitTextureShuffle(FRAME_TEX0, lookup_rect))
			{
				// If TEX0 == FBP, we're going to have a source left in the TC.
				// That source will get used in the actual draw unsafely, so kick it out.
				if (m_cached_ctx.FRAME.Block() == m_cached_ctx.TEX0.TBP0)
					g_texture_cache->InvalidateVideoMem(context->offset.fb, m_r, false);

				CleanupDraw(true);
				m_forja_rep_left_at = __LINE__;
				return;
			}

			rt = g_texture_cache->CreateTarget(FRAME_TEX0, t_size, GetValidSize(src, possible_shuffle), (GSConfig.UserHacks_NativeScaling != GSNativeScaling::Off && scale_draw < 0 && is_possible_mem_clear != ClearType::NormalClear) ? ((src && src->m_from_target) ? src->m_from_target->GetScale() : (ds ? ds->m_scale : 1.0f)) : target_scale,
			                                   GSTextureCache::RenderTarget, true, fm, false, force_preload, preserve_rt_color || possible_shuffle, lookup_rect, src, ds);

			if (!rt) [[unlikely]]
			{
				GL_INS("HW: ERROR: Failed to create FRAME target, skipping.");
				CleanupDraw(true);
				m_forja_rep_left_at = __LINE__;
				return;
			}

			if (IsPageCopy() && m_cached_ctx.FRAME.FBW == 1)
			{
				rt->UpdateValidity(GSVector4i::loadh(GSVector2i(GSLocalMemory::m_psm[m_cached_ctx.FRAME.PSM].pgs.x, GSLocalMemory::m_psm[m_cached_ctx.FRAME.PSM].pgs.y)), true);
			}

			if (src && !src->m_from_target && GSLocalMemory::m_psm[src->m_TEX0.PSM].bpp == GSLocalMemory::m_psm[m_context->FRAME.PSM].bpp &&
				(GSUtil::GetChannelMask(src->m_TEX0.PSM) & GSUtil::GetChannelMask(m_context->FRAME.PSM)) != 0)
			{
				const u32 draw_end = GSLocalMemory::GetEndBlockAddress(m_cached_ctx.FRAME.Block(), m_cached_ctx.FRAME.FBW, m_cached_ctx.FRAME.PSM, m_r) + 1;
				const u32 draw_start = GSLocalMemory::GetStartBlockAddress(m_cached_ctx.FRAME.Block(), m_cached_ctx.FRAME.FBW, m_cached_ctx.FRAME.PSM, m_r);

				if (draw_start <= src->m_TEX0.TBP0 && draw_end > src->m_TEX0.TBP0)
				{
					g_texture_cache->ReplaceSourceTexture(src, rt->GetTexture(), rt->GetScale(), rt->GetUnscaledSize(), nullptr, true);

					src->m_from_target = rt;
					src->m_from_target_TEX0 = rt->m_TEX0;
					src->m_target_direct = true;
					src->m_shared_texture = true;
					src->m_target = true;
					src->m_texture = rt->m_texture;
					src->m_32_bits_fmt = rt->m_32_bits_fmt;
					src->m_valid_rect = rt->m_valid;
					src->m_alpha_minmax.first = rt->m_alpha_min;
					src->m_alpha_minmax.second = rt->m_alpha_max;

					const int target_width = std::max(FRAME_TEX0.TBW, 1U);
					const int page_offset = (src->m_TEX0.TBP0 - rt->m_TEX0.TBP0) >> 5;
					const int vertical_page_offset = page_offset / target_width;
					const int horizontal_page_offset = page_offset - (vertical_page_offset * target_width);

					if (vertical_page_offset)
					{
						const int height = std::max(rt->m_valid.w, possible_shuffle ? (m_r.w / 2) : m_r.w);
						src->m_region.SetY(vertical_page_offset * GSLocalMemory::m_psm[rt->m_TEX0.PSM].pgs.y, height);
					}
					if (horizontal_page_offset)
						src->m_region.SetX(horizontal_page_offset * GSLocalMemory::m_psm[rt->m_TEX0.PSM].pgs.x, target_width * GSLocalMemory::m_psm[rt->m_TEX0.PSM].pgs.x);

					if (rt->m_dirty.empty())
					{
						RGBAMask rgba_mask;
						rgba_mask._u32 = GSUtil::GetChannelMask(rt->m_TEX0.PSM);
						g_texture_cache->AddDirtyRectTarget(rt, m_r, FRAME_TEX0.PSM, FRAME_TEX0.TBW, rgba_mask, GSLocalMemory::m_psm[FRAME_TEX0.PSM].trbpp >= 16);
					}
				}
			}
		}
		else if (rt->m_TEX0.TBP0 != m_cached_ctx.FRAME.Block())
		{
			int vertical_offset = ((static_cast<int>(m_cached_ctx.FRAME.Block() - rt->m_TEX0.TBP0) / 32) / std::max(static_cast<int>(rt->m_TEX0.TBW), 1)) * frame_psm.pgs.y; // I know I could just not shift it..
			int texture_offset = 0;
			int horizontal_offset = ((static_cast<int>((m_cached_ctx.FRAME.Block() - rt->m_TEX0.TBP0)) / 32) % static_cast<int>(std::max(rt->m_TEX0.TBW, 1U))) * frame_psm.pgs.x;
			// Used to reduce the offset made later in channel shuffles
			m_target_offset = std::abs(static_cast<int>((m_cached_ctx.FRAME.Block() - rt->m_TEX0.TBP0)) >> 5);

			if (vertical_offset < 0)
			{
				rt->m_TEX0.TBP0 = m_cached_ctx.FRAME.Block();
				GSVector2i new_size = rt->m_unscaled_size;
				// Make sure to use the original format for the offset.
				const int new_offset = std::abs((vertical_offset / frame_psm.pgs.y) * GSLocalMemory::m_psm[rt->m_TEX0.PSM].pgs.y);
				texture_offset = new_offset;

				new_size.y += new_offset;

				const GSVector4i new_drect = GSVector4i(0, new_offset * rt->m_scale, new_size.x * rt->m_scale, new_size.y * rt->m_scale);
				rt->ResizeTexture(new_size.x, new_size.y, true, true, new_drect);

				if (src && src->m_from_target && src->m_from_target == rt && src->m_target_direct)
				{
					src->m_texture = rt->m_texture;

					// If we've moved it and the source is expecting to be inside this target, we need to update the region to point to it.
					int max_region_y = src->m_region.GetMaxY() + new_offset;
					if (max_region_y == new_offset)
						max_region_y = new_size.y;

					src->m_region.SetY(src->m_region.GetMinY() + new_offset, max_region_y);
				}

				rt->m_valid.y += new_offset;
				rt->m_valid.w += new_offset;
				rt->m_drawn_since_read.y += new_offset;
				rt->m_drawn_since_read.w += new_offset;

				g_texture_cache->CombineAlignedInsideTargets(rt, src);

				if (rt->m_dirty.size())
				{
					for (int i = 0; i < static_cast<int>(rt->m_dirty.size()); i++)
					{
						rt->m_dirty[i].r.y += new_offset;
						rt->m_dirty[i].r.w += new_offset;
					}
				}

				t_size.y += std::abs(vertical_offset);
				vertical_offset = 0;
			}

			if (horizontal_offset < 0)
			{
				// Thankfully this doesn't really happen, but catwoman moves the framebuffer backwards 1 page with a channel shuffle, which is really messy and not easy to deal with.
				// Hopefully the quick channel shuffle will just guess this and run with it.
				rt->m_TEX0.TBP0 += horizontal_offset;
				GSTextureCache::ForjaRepBump(ForjaGsRepeat::BumpResize); // 330 in the app: moved to another address
				horizontal_offset = 0;
			}

			if (vertical_offset || horizontal_offset)
			{
				GSVertex* v = &vtx_buff.buff[0];
				const u32 tail = vtx_buff.tail;

				for (u32 i = 0; i < tail; i++)
				{
					v[i].XYZ.X += horizontal_offset << 4;
					v[i].XYZ.Y += vertical_offset << 4;
				}

				if (texture_offset && src && src->m_from_target && src->m_target_direct && src->m_from_target == rt)
				{
					GSVector4i src_region = src->GetRegionRect();

					if (src_region.rempty())
					{
						src_region = GSVector4i::loadh(rt->m_unscaled_size);
						src_region.y += texture_offset;
					}
					else
					{
						src_region.y += texture_offset;
						src_region.w += texture_offset;
					}
					src->m_region.SetX(src_region.x, src_region.z);
					src->m_region.SetY(src_region.y, src_region.w);
				}

				m_context->scissor.in.x += horizontal_offset;
				m_context->scissor.in.z += horizontal_offset;
				m_context->scissor.in.y += vertical_offset;
				m_context->scissor.in.w += vertical_offset;
				m_r.y += vertical_offset;
				m_r.w += vertical_offset;
				m_r.x += horizontal_offset;
				m_r.z += horizontal_offset;
				m_in_target_draw = rt->m_TEX0.TBP0 != m_cached_ctx.FRAME.Block();
				m_vt.m_min.p.x += horizontal_offset;
				m_vt.m_max.p.x += horizontal_offset;
				m_vt.m_min.p.y += vertical_offset;
				m_vt.m_max.p.y += vertical_offset;

				t_size.x = rt->m_unscaled_size.x - horizontal_offset;
				t_size.y = rt->m_unscaled_size.y - vertical_offset;
			}

			// Don't resize if the BPP don't match.
			GSVector2i new_size = GetValidSize(src, possible_shuffle);
			if (new_size.x > rt->m_unscaled_size.x || new_size.y > rt->m_unscaled_size.y)
			{
				const u32 new_width = std::max(new_size.x, rt->m_unscaled_size.x);
				const u32 new_height = std::max(new_size.y, rt->m_unscaled_size.y);

				//DevCon.Warning("HW: Resizing texture %d x %d draw %lld", rt->m_unscaled_size.x, new_height, s_n);
				rt->ResizeTexture(new_width, new_height);
			}
			else if ((IsPageCopy() || is_possible_mem_clear) && m_r.width() <= frame_psm.pgs.x && m_r.height() <= frame_psm.pgs.y)
			{
				const int get_next_ctx = m_env.PRIM.CTXT;
				const GSDrawingContext& next_ctx = m_env.CTXT[get_next_ctx];
				GSVector4i update_valid = GSVector4i::loadh(GSVector2i(horizontal_offset + GSLocalMemory::m_psm[m_cached_ctx.FRAME.PSM].pgs.x, GSLocalMemory::m_psm[m_cached_ctx.FRAME.PSM].pgs.y + vertical_offset));
				rt->UpdateValidity(update_valid, true);
				if (is_possible_mem_clear)
				{
					if ((horizontal_offset + GSLocalMemory::m_psm[m_cached_ctx.FRAME.PSM].pgs.x) >= static_cast<int>(rt->m_TEX0.TBW * 64) && next_ctx.FRAME.Block() == (m_cached_ctx.FRAME.Block() + 0x20))
					{
						update_valid.x = 0;
						update_valid.z = GSLocalMemory::m_psm[m_cached_ctx.FRAME.PSM].pgs.x;
						update_valid.y += GSLocalMemory::m_psm[m_cached_ctx.FRAME.PSM].pgs.y;
						update_valid.w += GSLocalMemory::m_psm[m_cached_ctx.FRAME.PSM].pgs.y;
						rt->UpdateValidity(update_valid, true);
					}
				}
			}
		}
		// Z or RT are offset from each other, so we need a temp Z to align it
		if (ds && rt && ((m_cached_ctx.ZBUF.Block() - ds->m_TEX0.TBP0) != (m_cached_ctx.FRAME.Block() - rt->m_TEX0.TBP0) || (g_texture_cache->GetTemporaryZ() != nullptr && g_texture_cache->GetTemporaryZInfo().ZBP == ds->m_TEX0.TBP0)))
		{
			m_using_temp_z = true;
			const int page_offset = static_cast<int>(m_cached_ctx.ZBUF.Block() - ds->m_TEX0.TBP0) / 32;
			const int rt_page_offset = static_cast<int>(m_cached_ctx.FRAME.Block() - rt->m_TEX0.TBP0) / 32;
			const int z_vertical_offset = (page_offset / std::max(static_cast<int>(ds->m_TEX0.TBW), 1)) * GSLocalMemory::m_psm[m_cached_ctx.ZBUF.PSM].pgs.y;
			const int z_horizontal_offset = (page_offset % std::max(static_cast<int>(ds->m_TEX0.TBW), 1)) * GSLocalMemory::m_psm[m_cached_ctx.ZBUF.PSM].pgs.x;

			if (g_texture_cache->GetTemporaryZ() != nullptr)
			{
				GSTextureCache::TempZAddress z_address_info = g_texture_cache->GetTemporaryZInfo();

				const int old_z_vertical_offset = (z_address_info.offset / std::max(static_cast<int>(ds->m_TEX0.TBW), 1)) * GSLocalMemory::m_psm[m_cached_ctx.ZBUF.PSM].pgs.y;
				const int old_z_horizontal_offset = (z_address_info.offset % std::max(static_cast<int>(ds->m_TEX0.TBW), 1)) * GSLocalMemory::m_psm[m_cached_ctx.ZBUF.PSM].pgs.x;

				if (ds->m_TEX0.TBP0 != z_address_info.ZBP || z_address_info.offset != page_offset || z_address_info.rt_offset != rt_page_offset)
				{
					if (m_temp_z_full_copy && z_address_info.ZBP == ds->m_TEX0.TBP0)
					{
						const int vertical_offset = (z_address_info.rt_offset / std::max(static_cast<int>(rt->m_TEX0.TBW), 1)) * frame_psm.pgs.y;
						const int horizontal_offset = (z_address_info.rt_offset % std::max(static_cast<int>(rt->m_TEX0.TBW), 1)) * frame_psm.pgs.x;
						const int old_z_vertical_offset = (z_address_info.offset / std::max(static_cast<int>(ds->m_TEX0.TBW), 1)) * GSLocalMemory::m_psm[m_cached_ctx.ZBUF.PSM].pgs.y;
						const int old_z_horizontal_offset = (z_address_info.offset % std::max(static_cast<int>(ds->m_TEX0.TBW), 1)) * GSLocalMemory::m_psm[m_cached_ctx.ZBUF.PSM].pgs.x;

						const GSVector4i dRect = GSVector4i((ds->m_valid.x + old_z_vertical_offset) * ds->m_scale, (ds->m_valid.y + old_z_horizontal_offset) * ds->m_scale, (ds->m_valid.z + old_z_vertical_offset + (1.0f / ds->m_scale)) * ds->m_scale, (ds->m_valid.w + old_z_horizontal_offset + (1.0f / ds->m_scale)) * ds->m_scale);
						const GSVector4 sRect = GSVector4(((ds->m_valid.x + horizontal_offset) * ds->m_scale) / static_cast<float>(g_texture_cache->GetTemporaryZ()->GetWidth()), static_cast<float>((ds->m_valid.y + vertical_offset) * ds->m_scale) / static_cast<float>(g_texture_cache->GetTemporaryZ()->GetHeight()), (((ds->m_valid.z + horizontal_offset) + (1.0f / ds->m_scale)) * ds->m_scale) / static_cast<float>(g_texture_cache->GetTemporaryZ()->GetWidth()),
							static_cast<float>((ds->m_valid.w + vertical_offset + (1.0f / ds->m_scale)) * ds->m_scale) / static_cast<float>(g_texture_cache->GetTemporaryZ()->GetHeight()));

						GL_CACHE("HW: RT in RT Z copy back draw %lld z_vert_offset %d z_offset %d", s_n, z_vertical_offset, vertical_offset);
						g_gs_device->StretchRectAuto(g_texture_cache->GetTemporaryZ(), sRect, ds->m_texture, GSVector4(dRect), Nearest);
					}

					g_texture_cache->InvalidateTemporaryZ();
					m_temp_z_full_copy = false;
					m_using_temp_z = false;
				}
				else if (!m_r.rintersect(z_address_info.rect_since).rempty() && m_cached_ctx.TEST.ZTST > ZTST_ALWAYS)
				{
					GL_CACHE("HW: RT in RT Updating Z copy on draw %lld z_offset %d", s_n, z_address_info.offset);
					GSVector4 sRect = GSVector4(z_address_info.rect_since.x / static_cast<float>(ds->m_unscaled_size.x), z_address_info.rect_since.y / static_cast<float>(ds->m_unscaled_size.y), (z_address_info.rect_since.z + (1.0f / ds->m_scale)) / static_cast<float>(ds->m_unscaled_size.x), (z_address_info.rect_since.w + (1.0f / ds->m_scale)) / static_cast<float>(ds->m_unscaled_size.y));
					GSVector4i dRect = GSVector4i((old_z_horizontal_offset + z_address_info.rect_since.x) * ds->m_scale, (old_z_vertical_offset + z_address_info.rect_since.y) * ds->m_scale, (old_z_horizontal_offset + z_address_info.rect_since.z + (1.0f / ds->m_scale)) * ds->m_scale, (old_z_vertical_offset + z_address_info.rect_since.w + (1.0f / ds->m_scale)) * ds->m_scale);

					sRect = sRect.min(GSVector4(1.0f));
					dRect = dRect.min_u32(GSVector4i(ds->m_unscaled_size.x * ds->m_scale, ds->m_unscaled_size.y * ds->m_scale).xyxy());

					g_gs_device->StretchRectAuto(ds->m_texture, sRect, g_texture_cache->GetTemporaryZ(), GSVector4(dRect), Nearest);
					z_address_info.rect_since = GSVector4i::zero();
					g_texture_cache->SetTemporaryZInfo(z_address_info);
				}
			}

			if (g_texture_cache->GetTemporaryZ() == nullptr && (m_cached_ctx.ZBUF.Block() - ds->m_TEX0.TBP0) != (m_cached_ctx.FRAME.Block() - rt->m_TEX0.TBP0))
			{
				ds->Update(); // We need to update any dirty bits of Z before the copy
				
				m_using_temp_z = true;
				const int get_next_ctx = m_env.PRIM.CTXT;
				const GSDrawingContext& next_ctx = m_env.CTXT[get_next_ctx];
				const int vertical_page_offset = (rt_page_offset / std::max(static_cast<int>(rt->m_TEX0.TBW), 1));
				const int vertical_offset = vertical_page_offset * frame_psm.pgs.y;
				const int horizontal_offset = (rt_page_offset - (vertical_page_offset * std::max(static_cast<int>(rt->m_TEX0.TBW), 1))) * frame_psm.pgs.x;

				const u32 horizontal_size = std::max(rt->m_unscaled_size.x, ds->m_unscaled_size.x);
				const u32 vertical_size = std::max(rt->m_unscaled_size.y, ds->m_unscaled_size.y);

				GSVector4i dRect = GSVector4i(horizontal_offset * ds->m_scale, vertical_offset * ds->m_scale, (horizontal_offset + (ds->m_unscaled_size.x - z_horizontal_offset)) * ds->m_scale, (vertical_offset + (ds->m_unscaled_size.y - z_vertical_offset)) * ds->m_scale);

				// Size here should match whichever is biggest, since that's probably what's going to happen with it further down.
				const int new_height = std::min(2048, std::max(t_size.y, static_cast<int>(vertical_size))) * ds->m_scale;
				const int new_width = std::min(2048, std::max(t_size.x, static_cast<int>(horizontal_size))) * ds->m_scale;

				if (GSTexture* tex = g_gs_device->CreateDepthStencil(new_width, new_height, true))
				{
					GSVector4 sRect = GSVector4(static_cast<float>(z_horizontal_offset) / static_cast<float>(ds->m_unscaled_size.x), static_cast<float>(z_vertical_offset) / static_cast<float>(ds->m_unscaled_size.y), 1.0f , 1.0f);

					const bool restricted_copy = !(((next_ctx.ZBUF.ZBP == m_context->ZBUF.ZBP && next_ctx.FRAME.FBP == m_context->FRAME.FBP)) && !(IsPossibleChannelShuffle() && src && (!src->m_from_target || EmulateChannelShuffle(src->m_from_target, true)) && !IsPageCopy()));

					if (restricted_copy)
					{
						// m_r already has horizontal_offset (rt offset) applied)
						dRect = GSVector4i(m_r.x * ds->m_scale, m_r.y * ds->m_scale, ((1 + m_r.z) * ds->m_scale), ((1 + m_r.w) * ds->m_scale));
						sRect = GSVector4(static_cast<float>((m_r.x - horizontal_offset) + z_horizontal_offset) / static_cast<float>(ds->m_unscaled_size.x), static_cast<float>((m_r.y - vertical_offset) + z_vertical_offset) / static_cast<float>(ds->m_unscaled_size.y), (static_cast<float>((m_r.z - horizontal_offset) + z_horizontal_offset) + 1.0f) / static_cast<float>(ds->m_unscaled_size.x), (static_cast<float>((m_r.w - vertical_offset) + z_vertical_offset) + 1.0f) / static_cast<float>(ds->m_unscaled_size.y));
					}

					// No point in copying more width than the width of the draw, it's going to be wasted (could still be tall, though).
					sRect.z = std::min(sRect.z, sRect.x + ((1.0f * ds->m_scale) + (static_cast<float>(m_cached_ctx.FRAME.FBW * 64)) / static_cast<float>(ds->m_unscaled_size.x)));
					dRect.z = std::min(dRect.z, dRect.x + static_cast<int>(1 * ds->m_scale) + static_cast<int>(static_cast<float>(m_cached_ctx.FRAME.FBW * 64) * ds->m_scale));

					GL_CACHE("HW: RT in RT Z copy on draw %lld z_vert_offset %d", s_n, page_offset);

					if (m_cached_ctx.TEST.ZTST > ZTST_ALWAYS || !dRect.rintersect(GSVector4i(GSVector4(m_r) * ds->m_scale)).eq(dRect))
					{
						g_gs_device->StretchRectAuto(ds->m_texture, sRect, tex, GSVector4(dRect), Nearest);
					}
					g_texture_cache->SetTemporaryZ(tex);
					g_texture_cache->SetTemporaryZInfo(ds->m_TEX0.TBP0, page_offset, rt_page_offset);
					t_size.y = std::max(static_cast<int>(new_height / ds->m_scale), t_size.y);
				}
				else
				{
					DevCon.Warning("HW: Temporary depth buffer creation failed.");
					m_using_temp_z = false;
				}
			}
		}

		if (src && src->m_from_target && src->m_target_direct && src->m_from_target == rt)
		{
			src->m_texture = rt->m_texture;
			src->m_scale = rt->GetScale();
			src->m_unscaled_size = rt->m_unscaled_size;
		}

		target_scale = rt->GetScale();

		if (ds && ds->m_scale != target_scale)
		{
			const GSVector2i unscaled_size(ds->m_unscaled_size.x, ds->m_unscaled_size.y);
			ds->m_scale = 1;
			ds->ResizeTexture(ds->m_unscaled_size.x * target_scale, ds->m_unscaled_size.y * target_scale, true, true, GSVector4i::loadh(ds->m_unscaled_size * target_scale));
			// Slightly abusing the texture resize.
			ds->m_scale = target_scale;
			ds->m_unscaled_size = unscaled_size;
			ds->m_downscaled = rt->m_downscaled;
		}
		// The target might have previously been a C32 format with valid alpha. If we're switching to C24, we need to preserve it.
		preserve_rt_alpha |= (GSLocalMemory::m_psm[m_cached_ctx.FRAME.PSM].trbpp == 24 && rt->HasValidAlpha());
		preserve_rt_color = preserve_rt_rgb || preserve_rt_alpha;

		if (m_channel_shuffle)
		{
			m_last_channel_shuffle_tbp = src->m_TEX0.TBP0;

			// If it's a new target, we don't know where the end is as it's starting on a shuffle, so just do every shuffle following.
			m_last_channel_shuffle_end_block = (rt->m_last_draw >= s_n) ? (GS_MAX_BLOCKS - 1) : (rt->m_end_block < rt->m_TEX0.TBP0 ? (rt->m_end_block + GS_MAX_BLOCKS) : rt->m_end_block);
		}
		else
			m_last_channel_shuffle_end_block = 0xFFFF;
	}

	// Only run if DS was new and matched the framebuffer.
	if (!no_ds && !ds)
	{
		ZBUF_TEX0.U64 = 0;
		ZBUF_TEX0.TBP0 = m_cached_ctx.ZBUF.Block();
		ZBUF_TEX0.TBW = m_cached_ctx.FRAME.FBW;
		ZBUF_TEX0.PSM = m_cached_ctx.ZBUF.PSM;

		{ ORBIS_SEC_BEGIN(); ds = g_texture_cache->LookupDrawTarget(ZBUF_TEX0, t_size, target_scale, GSTextureCache::DepthStencil,
			m_cached_ctx.DepthWrite(), 0, force_preload, preserve_depth, preserve_depth, unclamped_draw_rect, IsPossibleChannelShuffle(), is_possible_mem_clear && ZBUF_TEX0.TBP0 != m_cached_ctx.FRAME.Block(), false,
			src, rt, -1); ORBIS_SEC_END(2); } // 589 in the app: rt, or it could be deleted for being in the same place

		ZBUF_TEX0.TBW = m_channel_shuffle ? src->m_from_target_TEX0.TBW : m_cached_ctx.FRAME.FBW;

		// This should never happen, but just to be safe..
		if (!ds)
		{
			ds = g_texture_cache->CreateTarget(ZBUF_TEX0, t_size, GetValidSize(src, possible_shuffle), target_scale, GSTextureCache::DepthStencil,
				true, 0, false, force_preload, preserve_depth, m_r, src, rt);
			if (!ds) [[unlikely]]
			{
				GL_INS("HW: ERROR: Failed to create ZBUF target, skipping.");
				CleanupDraw(true);
				m_forja_rep_left_at = __LINE__;
				return;
			}
		}
		else
		{
			// If it failed to check depth test earlier, we can now check the top bits from the alpha to get a bit more accurate picture.
			if (((zm && m_cached_ctx.TEST.ZTST > ZTST_ALWAYS) || (m_vt.m_eq.z && m_cached_ctx.TEST.ZTST == ZTST_GEQUAL)) && GSLocalMemory::m_psm[m_cached_ctx.ZBUF.PSM].trbpp == 32)
			{
				if (ds->m_alpha_max != 0)
				{
					const u32 max_z = (static_cast<u64>(ds->m_alpha_max + 1) << 24) - 1;

					switch (m_cached_ctx.TEST.ZTST)
					{
						case ZTST_GEQUAL:
							// Every Z value will pass
							if (max_z <= m_vt.m_min.p.z)
							{
								m_cached_ctx.TEST.ZTST = ZTST_ALWAYS;
								if (zm)
								{
									ds = nullptr;
									no_ds = true;
								}
							}
							break;
						case ZTST_GREATER:
							// Every Z value will pass
							if (max_z < m_vt.m_min.p.z)
							{
								m_cached_ctx.TEST.ZTST = ZTST_ALWAYS;
								if (zm)
								{
									ds = nullptr;
									no_ds = true;
								}
							}
							break;
						default:
							break;
					}
				}
			}
		}
	}

	// Second pass texture shuffle detection using RT and source.
	DetectTextureShuffleSecondPass(rt, src);

	if (m_process_texture)
	{
		GIFRegCLAMP MIP_CLAMP = m_cached_ctx.CLAMP;

		if (rt)
		{
			if (m_texture_shuffle)
			{
				if (IsSplitTextureShuffle(rt->m_TEX0, rt->m_valid))
				{
					// If TEX0 == FBP, we're going to have a source left in the TC.
					// That source will get used in the actual draw unsafely, so kick it out.
					if (m_cached_ctx.FRAME.Block() == m_cached_ctx.TEX0.TBP0)
						g_texture_cache->InvalidateVideoMem(context->offset.fb, m_r, false);

					CleanupDraw(true);
					m_forja_rep_left_at = __LINE__;
					return;
				}
			}
		}

		if ((src->m_target || (m_cached_ctx.FRAME.Block() == m_cached_ctx.TEX0.TBP0)) && IsPossibleChannelShuffle())
		{
			if (!src->m_target)
			{
				g_texture_cache->ReplaceSourceTexture(src, rt->GetTexture(), rt->GetScale(), rt->GetUnscaledSize(), nullptr, true);
				src->m_from_target = rt;
				src->m_from_target_TEX0 = rt->m_TEX0;
				src->m_target = true;
				src->m_target_direct = true;
				src->m_valid_rect = rt->m_valid;
				src->m_alpha_minmax.first = rt->m_alpha_min;
				src->m_alpha_minmax.second = rt->m_alpha_max;
			}

			GL_INS("HW: Channel shuffle effect detected (2nd shot)");
			m_channel_shuffle = true;
			m_last_channel_shuffle_fbmsk = m_context->FRAME.FBMSK;
			if (rt)
			{
				m_last_channel_shuffle_tbp = src->m_TEX0.TBP0;
				// Urban Chaos goes from Z16 to C32, so let's just use the rt's original end block.
				if (!src->m_from_target || GSLocalMemory::m_psm[src->m_from_target_TEX0.PSM].bpp != GSLocalMemory::m_psm[rt->m_TEX0.PSM].bpp)
					m_last_channel_shuffle_end_block = rt->m_end_block;
				else
					m_last_channel_shuffle_end_block = (rt->m_TEX0.TBP0 + (src->m_from_target->m_end_block - src->m_from_target_TEX0.TBP0));

				if (m_last_channel_shuffle_end_block < rt->m_TEX0.TBP0)
					m_last_channel_shuffle_end_block += GS_MAX_BLOCKS;

				// if the RT is bigger, then use that instead.
				if (m_last_channel_shuffle_end_block < rt->m_end_block)
					m_last_channel_shuffle_end_block = rt->m_end_block;
			}
		}
		else
		{
			m_channel_shuffle = false;
		}
#if 0
		// FIXME: We currently crop off the rightmost and bottommost pixel when upscaling clamps,
		// until the issue is properly solved we should keep this disabled as it breaks many games when upscaling.
		// See #5387, #5853, #5851 on GH for more details.
		// 
		// Texture clamp optimizations (try to move everything to sampler hardware)
		if (m_cached_ctx.CLAMP.WMS == CLAMP_REGION_CLAMP && MIP_CLAMP.MINU == 0 && MIP_CLAMP.MAXU == tw - 1)
			m_cached_ctx.CLAMP.WMS = CLAMP_CLAMP;
		else if (m_cached_ctx.CLAMP.WMS == CLAMP_REGION_REPEAT && MIP_CLAMP.MINU == tw - 1 && MIP_CLAMP.MAXU == 0)
			m_cached_ctx.CLAMP.WMS = CLAMP_REPEAT;
		else if ((m_cached_ctx.CLAMP.WMS & 2) && !(tmm.uses_boundary & TextureMinMaxResult::USES_BOUNDARY_U))
			m_cached_ctx.CLAMP.WMS = CLAMP_CLAMP;
		if (m_cached_ctx.CLAMP.WMT == CLAMP_REGION_CLAMP && MIP_CLAMP.MINV == 0 && MIP_CLAMP.MAXV == th - 1)
			m_cached_ctx.CLAMP.WMT = CLAMP_CLAMP;
		else if (m_cached_ctx.CLAMP.WMT == CLAMP_REGION_REPEAT && MIP_CLAMP.MINV == th - 1 && MIP_CLAMP.MAXV == 0)
			m_cached_ctx.CLAMP.WMT = CLAMP_REPEAT;
		else if ((m_cached_ctx.CLAMP.WMT & 2) && !(tmm.uses_boundary & TextureMinMaxResult::USES_BOUNDARY_V))
			m_cached_ctx.CLAMP.WMT = CLAMP_CLAMP;
#endif
		const int tw = 1 << TEX0.TW;
		const int th = 1 << TEX0.TH;
		const bool is_shuffle = m_channel_shuffle || m_texture_shuffle;

		// If m_src is from a target that isn't the same size as the texture, texture sample edge modes won't work quite the same way
		// If the game actually tries to access stuff outside of the rendered target, it was going to get garbage anyways so whatever
		// But the game could issue reads that wrap to valid areas, so move wrapping to the shader if wrapping is used
		const GSVector2i unscaled_size = src->m_target ? src->GetRegionSize() : src->GetUnscaledSize();

		if (!is_shuffle && m_cached_ctx.CLAMP.WMS == CLAMP_REPEAT && (tmm.uses_boundary & TextureMinMaxResult::USES_BOUNDARY_U) && unscaled_size.x != tw)
		{
			// Our shader-emulated region repeat doesn't upscale :(
			// Try to avoid it if possible
			// TODO: Upscale-supporting shader-emulated region repeat
			if (unscaled_size.x < tw && m_vt.m_min.t.x > -(tw - unscaled_size.x) && m_vt.m_max.t.x < tw)
			{
				// Game only extends into data we don't have (but doesn't wrap around back onto good data), clamp seems like the most reasonable solution
				m_cached_ctx.CLAMP.WMS = CLAMP_CLAMP;
			}
			else
			{
				m_cached_ctx.CLAMP.WMS = CLAMP_REGION_REPEAT;
				m_cached_ctx.CLAMP.MINU = (1 << m_cached_ctx.TEX0.TW) - 1;
				m_cached_ctx.CLAMP.MAXU = 0;
			}
		}
		if (!is_shuffle && m_cached_ctx.CLAMP.WMT == CLAMP_REPEAT && (tmm.uses_boundary & TextureMinMaxResult::USES_BOUNDARY_V) && unscaled_size.y != th)
		{
			if (unscaled_size.y < th && m_vt.m_min.t.y > -(th - unscaled_size.y) && m_vt.m_max.t.y < th)
			{
				m_cached_ctx.CLAMP.WMT = CLAMP_CLAMP;
			}
			else
			{
				m_cached_ctx.CLAMP.WMT = CLAMP_REGION_REPEAT;
				m_cached_ctx.CLAMP.MINV = (1 << m_cached_ctx.TEX0.TH) - 1;
				m_cached_ctx.CLAMP.MAXV = 0;
			}
		}

		// Round 2
		if (IsMipMapActive() && GSConfig.HWMipmap && !tex_psm.depth && !src->m_from_hash_cache)
		{
			// Upload remaining texture layers
			const GSVector4 tmin = m_vt.m_min.t;
			const GSVector4 tmax = m_vt.m_max.t;

			// Backup original coverage.
			const GSVector4i coverage = tmm.coverage;

			for (int layer = m_lod.x + 1; layer <= m_lod.y; layer++)
			{
				const GIFRegTEX0 MIP_TEX0(GetTex0Layer(layer));

				MIP_CLAMP.MINU >>= 1;
				MIP_CLAMP.MINV >>= 1;
				MIP_CLAMP.MAXU >>= 1;
				MIP_CLAMP.MAXV >>= 1;

				m_vt.m_min.t *= 0.5f;
				m_vt.m_max.t *= 0.5f;

				tmm = GetTextureMinMax(MIP_TEX0, MIP_CLAMP, m_vt.IsLinear(), true);

				src->UpdateLayer(MIP_TEX0, tmm.coverage, layer - m_lod.x);
			}

			// we don't need to generate mipmaps since they were provided
			src->m_texture->ClearMipmapGenerationFlag();
			m_vt.m_min.t = tmin;
			m_vt.m_max.t = tmax;

			// Restore original coverage.
			tmm.coverage = coverage;
		}
	}

	if (rt)
	{
		// Be sure texture shuffle detection is properly propagated
		// Otherwise set or clear the flag (Code in texture cache only set the flag)
		// Note: it is important to clear the flag when RT is used as a real 16 bits target.
		rt->m_32_bits_fmt = m_texture_shuffle || (GSLocalMemory::m_psm[m_cached_ctx.FRAME.PSM].bpp != 16);
	}

	// Do the same for the depth target. Jackie Chan Adventures swaps from C32 to Z16 after a clear.
	if (ds)
		ds->m_32_bits_fmt = (GSLocalMemory::m_psm[m_cached_ctx.ZBUF.PSM].bpp != 16);

	// Deferred update of TEX0. We don't want to change it when we're doing a shuffle/clear, because it
	// may increase the buffer width, or change PSM, which breaks P8 conversion amongst other things.
	// Some texture shuffles can be to new targets (or reused ones) so they may need their valid rects adjusting.
	const bool can_update_size = !is_possible_mem_clear && !m_texture_shuffle && !m_channel_shuffle;

	if (!m_texture_shuffle && !m_channel_shuffle)
	{
		// Try to turn blits in to single sprites, saves upscaling problems when striped clears/blits.
		if (m_vt.m_primclass == GS_SPRITE_CLASS && m_primitive_covers_without_gaps == NoGapsType::FullCover && idx_buff.tail > 2 && (!PRIM->TME || TextureCoversWithoutGapsNotEqual()) && m_vt.m_eq.rgba == 0xFFFF)
		{
			// Full final framebuffer only.
			const GSVector2i fb_size = PCRTCDisplays.GetFramebufferSize(-1);
			if (std::abs(fb_size.x - m_r.width()) <= 1 && std::abs(fb_size.y - m_r.height()) <= 1)
			{
				GSVertex* v = vtx_buff.buff;

				v[0].XYZ.Z = v[1].XYZ.Z;
				v[0].RGBAQ = v[1].RGBAQ;
				v[0].FOG = v[1].FOG;
				m_vt.m_eq.rgba = 0xFFFF;
				m_vt.m_eq.z = true;
				m_vt.m_eq.f = true;

				v[1].XYZ.X = v[idx_buff.tail - 1].XYZ.X;
				v[1].XYZ.Y = v[idx_buff.tail - 1].XYZ.Y;

				if (PRIM->FST)
				{
					v[1].U = v[idx_buff.tail - 1].U;
					v[1].V = v[idx_buff.tail - 1].V;
				}
				else
				{
					v[1].ST.S = v[idx_buff.tail - 1].ST.S;
					v[1].ST.T = v[idx_buff.tail - 1].ST.T;
					v[1].RGBAQ.Q = v[idx_buff.tail - 1].RGBAQ.Q;
				}

				vtx_buff.head = vtx_buff.tail = vtx_buff.next = 2;
				idx_buff.tail = 2;
			}
		}

		const bool blending_cd = NeedsBlending() && !m_context->ALPHA.IsOpaque();
		bool valid_width_change = false;
		if (rt && ((!is_possible_mem_clear || blending_cd) || rt->m_TEX0.PSM != FRAME_TEX0.PSM) && !m_in_target_draw)
		{
			const u32 frame_mask = (m_cached_ctx.FRAME.FBMSK & frame_psm.fmsk);
			valid_width_change = rt->m_TEX0.TBW != FRAME_TEX0.TBW && (frame_mask != (frame_psm.fmsk & 0x00FFFFFF) || rt->m_valid_rgb == false);
			if (valid_width_change && !m_cached_ctx.ZBUF.ZMSK && (m_cached_ctx.FRAME.FBMSK & 0xFF000000))
			{
				// Alpha could be a font, and since the width is changing it's no longer valid.
				// Be careful of downsize copies or other effects, checking Z MSK should hopefully be enough.. (Okami).
				if (m_cached_ctx.FRAME.FBMSK & 0x0F000000)
					rt->m_valid_alpha_low = false;
				if (m_cached_ctx.FRAME.FBMSK & 0xF0000000)
					rt->m_valid_alpha_high = false;
			}
			if (FRAME_TEX0.TBW != 1 || (m_r.width() > frame_psm.pgs.x || m_r.height() > frame_psm.pgs.y) || (scale_draw == 1 && !scaled_copy))
			{
				FRAME_TEX0.TBP0 = rt->m_TEX0.TBP0;
				rt->m_TEX0 = FRAME_TEX0;
			}

			if (valid_width_change)
			{
				GSVector4i new_valid_width = rt->m_valid;
				new_valid_width.z = std::min(new_valid_width.z, static_cast<int>(rt->m_TEX0.TBW) * 64);
				rt->ResizeValidity(new_valid_width);
			}
		}

		if (ds && (!is_possible_mem_clear || ds->m_TEX0.PSM != ZBUF_TEX0.PSM || (rt && ds->m_TEX0.TBW != rt->m_TEX0.TBW)) && !m_in_target_draw)
		{
			if (ZBUF_TEX0.TBW != 1 || (m_r.width() > frame_psm.pgs.x || m_r.height() > frame_psm.pgs.y) || (scale_draw == 1 && !scaled_copy))
			{
				ZBUF_TEX0.TBP0 = ds->m_TEX0.TBP0;
				ds->m_TEX0 = ZBUF_TEX0;
			}
			if (valid_width_change)
			{
				GSVector4i new_valid_width = ds->m_valid;
				new_valid_width.z = std::min(new_valid_width.z, static_cast<int>(ds->m_TEX0.TBW) * 64);
				ds->ResizeValidity(new_valid_width);
			}
		}

		if (rt)
			g_texture_cache->CombineAlignedInsideTargets(rt, src);
		if (ds)
			g_texture_cache->CombineAlignedInsideTargets(ds, src);
	}
	else if (!m_texture_shuffle)
	{
		// Allow FB PSM to update on channel shuffle, it should be correct, unlike texture shuffle.
		// The FBW should also be okay, since it's coming from the source.
		if (rt)
		{
			const bool update_fbw = (FRAME_TEX0.TBW != rt->m_TEX0.TBW || rt->m_TEX0.TBW == 1) && !m_in_target_draw && (m_channel_shuffle && src->m_target) && (!NeedsBlending() || IsOpaque() || m_context->ALPHA.IsBlack());
			rt->m_TEX0.TBW = update_fbw ? ((src && src->m_from_target && src->m_from_target->m_32_bits_fmt) ? src->m_from_target->m_TEX0.TBW : FRAME_TEX0.TBW) : std::max(rt->m_TEX0.TBW, FRAME_TEX0.TBW);
			rt->m_TEX0.PSM = FRAME_TEX0.PSM;
		}
		if (ds)
		{
			ds->m_TEX0.TBW = std::max(ds->m_TEX0.TBW, ZBUF_TEX0.TBW);
			ds->m_TEX0.PSM = ZBUF_TEX0.PSM;
		}
	}

	// Figure out which channels we're writing.
	if (rt)
		rt->UpdateValidChannels(rt->m_TEX0.PSM, m_texture_shuffle ? GetEffectiveTextureShuffleFbmsk() : fm);
	if (ds)
		ds->UpdateValidChannels(ZBUF_TEX0.PSM, zm);

	const GSVector2i resolution = PCRTCDisplays.GetResolution();
	GSTextureCache::Target* old_rt = nullptr;
	GSTextureCache::Target* old_ds = nullptr;

	// If the draw is dated, we're going to expand in to black, so it's just a pointless rescale which will mess up our valid rects and end blocks.
	if (!(m_cached_ctx.TEST.DATE && m_cached_ctx.TEST.DATM))
	{
		GSVector2i new_size = t_size;
		GSVector4i update_rect = m_r;
		const GIFRegTEX0& draw_TEX0 = rt ? rt->m_TEX0 : ds->m_TEX0;
		const int buffer_width = std::max(draw_TEX0.TBW, 1U) * 64;
		// We need to adjust the size if it's a texture shuffle as we could end up making the RT twice the size.
		if (src && m_texture_shuffle && !m_texture_shuffle.real_16_bit_source)
		{
			if ((new_size.x > src->m_valid_rect.z && m_vt.m_max.p.x == new_size.x) || (new_size.y > src->m_valid_rect.w && m_vt.m_max.p.y == new_size.y))
			{
				if (new_size.y <= src->m_valid_rect.w && (rt->m_TEX0.TBW != m_cached_ctx.FRAME.FBW))
				{
					new_size.x /= 2;
				}
				else
				{
					new_size.y /= 2;
				}
			}

			if (update_rect.z > src->m_valid_rect.z && (rt->m_TEX0.TBW != m_cached_ctx.FRAME.FBW))
			{
				// This is a case for Superman Shadow of Apokalypse where it is *nearly* double height and slightly wider, but the page count adds up.
				if (update_rect.w > src->m_valid_rect.w)
				{
					update_rect = src->m_valid_rect;
				}
				else
				{
					update_rect.x /= 2;
					update_rect.z /= 2;
				}
			}
			else
			{
				update_rect.y /= 2;
				update_rect.w /= 2;
			}
		}
		// NFS Undercover does a draw with double width of the actual width 1280x240, which functions the same as doubling the height.
		// Ignore single page/0 page stuff, that's just gonna get silly
		else if (m_texture_shuffle && buffer_width > 64 && update_rect.z > buffer_width)
		{
			update_rect.w *= static_cast<float>(update_rect.z) / static_cast<float>(buffer_width);
			update_rect.z = buffer_width;
		}

		/*if (m_in_target_draw && src && m_channel_shuffle && src->m_from_target && src->m_from_target == rt && m_cached_ctx.TEX0.TBP0 == src->m_from_target->m_TEX0.TBP0)
		{
			new_size.y = std::max(new_size.y, static_cast<int>((((m_cached_ctx.FRAME.Block() - rt->m_TEX0.TBP0) >> 5) / rt->m_TEX0.TBW) * frame_psm.pgs.y));
			GSVector4i new_valid = rt->m_valid;
			new_valid.w = std::max(new_valid.w, static_cast<int>((((m_cached_ctx.FRAME.Block() - rt->m_TEX0.TBP0) >> 5) / rt->m_TEX0.TBW) * frame_psm.pgs.y) + frame_psm.pgs.y);
			rt->UpdateValidity(new_valid, true);
		}*/

		// We still need to make sure the dimensions of the targets match.
		// Limit new size to 2048, the GS can't address more than this so may avoid some bugs/crashes.
		GSVector2i ds_size = m_using_temp_z ? GSVector2i(g_texture_cache->GetTemporaryZ()->GetSize() / ds->m_scale) : (ds ? ds->m_unscaled_size : GSVector2i(0,0));

		const int new_w = std::min(2048, std::max(new_size.x, std::max(rt ? rt->m_unscaled_size.x : 0, ds ? ds_size.x : 0)));
		const int new_h = std::min(2048, std::max(new_size.y, std::max(rt ? rt->m_unscaled_size.y : 0, ds ? ds_size.y : 0)));

		const bool full_cover_clear = is_possible_mem_clear && GSLocalMemory::IsPageAligned(m_cached_ctx.FRAME.PSM, m_r) && m_r.x == 0 && m_r.y == 0 && !preserve_rt_rgb &&
									  !IsPageCopy() && m_r.width() == (m_cached_ctx.FRAME.FBW * 64);

		if (rt)
		{
			const u32 old_end_block = rt->m_end_block;
			const bool new_rect = rt->m_valid.rempty();
			const bool new_height = new_h > rt->GetUnscaledHeight();
			const int old_height = rt->m_texture->GetHeight();
			bool merge_targets = false;
			pxAssert(rt->GetScale() == target_scale);
			if (rt->GetUnscaledWidth() != new_w || rt->GetUnscaledHeight() != new_h)
				GL_INS("HW: Resize RT from %dx%d to %dx%d", rt->GetUnscaledWidth(), rt->GetUnscaledHeight(), new_w, new_h);

			// May not be needed/could cause problems with garbage loaded from GS memory
			/*if (preserve_rt_color)
			{
				RGBAMask mask;
				mask._u32 = 0xF;

				if (new_w > rt->m_unscaled_size.x)
				{
					GSVector4i width_dirty_rect = GSVector4i(rt->m_unscaled_size.x, 0, new_w, new_h);
					g_texture_cache->AddDirtyRectTarget(rt, width_dirty_rect, rt->m_TEX0.PSM, rt->m_TEX0.TBW, mask);
				}

				if (new_h > rt->m_unscaled_size.y)
				{
					GSVector4i height_dirty_rect = GSVector4i(0, rt->m_unscaled_size.y, new_w, new_h);
					g_texture_cache->AddDirtyRectTarget(rt, height_dirty_rect, rt->m_TEX0.PSM, rt->m_TEX0.TBW, mask);
				}
			}*/

			if ((new_w > rt->m_unscaled_size.x || new_h > rt->m_unscaled_size.y) && GSConfig.UserHacks_TextureInsideRt >= GSTextureInRtMode::InsideTargets)
				merge_targets = true;

			rt->ResizeTexture(new_w, new_h);

			if (!m_texture_shuffle && !m_channel_shuffle)
			{
				// if the height cache gave a different size to our final size, we need to check if it needs preloading.
				// Pirates - Legend of the Black Kat starts a draw of 416, but Z is 448 and it preloads the background.
				if (rt->m_drawn_since_read.rempty() && rt->m_dirty.size() > 0 && new_height && (preserve_rt_color || preserve_rt_alpha))
				{
					RGBAMask mask;
					mask._u32 = preserve_rt_color ? 0x7 : 0;
					mask.c.a |= preserve_rt_alpha;
					g_texture_cache->AddDirtyRectTarget(rt, GSVector4i(rt->m_valid.x, rt->m_valid.w, rt->m_valid.z, new_h), rt->m_TEX0.PSM, rt->m_TEX0.TBW, mask, false);
					g_texture_cache->GetTargetSize(rt->m_TEX0.TBP0, rt->m_TEX0.TBW, rt->m_TEX0.PSM, 0, new_h);
				}
				const bool rt_cover = full_cover_clear && (m_r.height() + frame_psm.pgs.y) >= rt->m_valid.height();
				rt->ResizeValidity(rt_cover ? update_rect : rt->m_valid.rintersect(rt->GetUnscaledRect()));
				rt->ResizeDrawn(rt_cover ? update_rect : rt->m_drawn_since_read.rintersect(rt->GetUnscaledRect()));
			}

			const bool rt_update = can_update_size || (is_possible_mem_clear && m_vt.m_min.c.a > 0) || (m_texture_shuffle && (src && src->m_from_target != rt));

			// If it's updating from a texture shuffle, limit the size to the source size.
			if (rt_update && !can_update_size)
			{
				if (src && src->m_from_target)
					update_rect = update_rect.rintersect(src->m_from_target->m_valid);

				update_rect = update_rect.rintersect(GSVector4i::loadh(GSVector2i(new_w, new_h)));
			}

			// if frame is masked or afailing always to never write frame, wanna make sure we don't touch it. This might happen if DATE or Alpha Test is being used to write to Z.
			const bool frame_masked = ((m_cached_ctx.FRAME.FBMSK & frame_psm.fmsk) == frame_psm.fmsk) || (m_cached_ctx.TEST.ATE && m_cached_ctx.TEST.ATST == ATST_NEVER && !(m_cached_ctx.TEST.AFAIL & AFAIL_FB_ONLY));
			// Limit to 2x the vertical height of the resolution (for double buffering)
			rt->UpdateValidity(update_rect, !frame_masked && (rt_update || (m_r.w <= (resolution.y * 2) && !m_texture_shuffle)));
			rt->UpdateDrawn(update_rect, !frame_masked && (rt_update || (m_r.w <= (resolution.y * 2) && !m_texture_shuffle)));

			if (merge_targets)
				g_texture_cache->CombineAlignedInsideTargets(rt, src);
			// Probably changing to double buffering, so invalidate any old target that was next to it.
			// This resolves an issue where the PCRTC will find the old target in FMV's causing flashing.
			// Grandia Xtreme, Onimusha Warlord.
			if (!new_rect && new_height && old_end_block != rt->m_end_block)
			{
				old_rt = g_texture_cache->FindTargetOverlap(rt, GSTextureCache::RenderTarget, m_cached_ctx.FRAME.PSM);

				if (old_rt && old_rt != rt && GSUtil::HasSharedBits(old_rt->m_TEX0.PSM, rt->m_TEX0.PSM))
				{
					const int copy_width = (old_rt->m_texture->GetWidth()) > (rt->m_texture->GetWidth()) ? (rt->m_texture->GetWidth()) : old_rt->m_texture->GetWidth();
					const int copy_height = (old_rt->m_texture->GetHeight()) > (rt->m_texture->GetHeight() - old_height) ? (rt->m_texture->GetHeight() - old_height) : old_rt->m_texture->GetHeight();
					GL_INS("HW: RT double buffer copy from FBP 0x%x, %dx%d => %d,%d", old_rt->m_TEX0.TBP0, copy_width, copy_height, 0, old_height);

					// Invalidate has been moved to after DrawPrims(), because we might kill the current sources' backing.
					g_gs_device->CopyRect(old_rt->m_texture, rt->m_texture, GSVector4i(0, 0, copy_width, copy_height), 0, old_height);
					preserve_rt_color = true;
				}
				else
				{
					old_rt = nullptr;
				}
			}
		}
		if (ds)
		{
			const u32 old_end_block = ds->m_end_block;
			const bool new_rect = ds->m_valid.rempty();
			const bool new_height = new_h > ds->GetUnscaledHeight();
			const int old_height = ds->m_texture->GetHeight();

			pxAssert(ds->GetScale() == target_scale);
			if (ds->GetUnscaledWidth() != new_w || ds->GetUnscaledHeight() != new_h)
				GL_INS("HW: Resize DS from %dx%d to %dx%d", ds->GetUnscaledWidth(), ds->GetUnscaledHeight(), new_w, new_h);

			ds->ResizeTexture(new_w, new_h);


			if (m_using_temp_z)
			{
				const int z_width = g_texture_cache->GetTemporaryZ()->GetWidth() / ds->m_scale;
				const int z_height = g_texture_cache->GetTemporaryZ()->GetHeight() / ds->m_scale;

				if (z_width != new_w || z_height != new_h)
				{
					if (GSTexture* tex = g_gs_device->CreateDepthStencil(new_w * ds->m_scale, new_h * ds->m_scale, true))
					{
						g_gs_device->StretchRectAuto(g_texture_cache->GetTemporaryZ(), tex, Nearest);
						g_texture_cache->InvalidateTemporaryZ();
						g_texture_cache->SetTemporaryZ(tex);
					}
					else
						DevCon.Warning("HW: Temporary depth buffer creation failed.");
				}
			}
			const bool z_masked = m_cached_ctx.ZBUF.ZMSK;

			if (!m_texture_shuffle && !m_channel_shuffle)
			{
				const bool z_cover = full_cover_clear && (m_r.height() + GSLocalMemory::m_psm[m_cached_ctx.ZBUF.PSM].pgs.y) >= ds->m_valid.height();
				ds->ResizeValidity(z_cover ? m_r : ds->GetUnscaledRect());
				ds->ResizeDrawn(z_cover ? m_r : ds->GetUnscaledRect());
			}

			// Limit to 2x the vertical height of the resolution (for double buffering)
			// Dark cloud writes to 424 when the buffer is only 416 high, but masks the Z.
			// Updating the valid causes the Z to overlap the framebuffer, which is obviously incorrect.
			const bool z_update = (can_update_size || (is_possible_mem_clear && m_vt.m_min.p.z > 0)) && !z_masked;

			if (rt && m_using_temp_z)
			{
				const GSLocalMemory::psm_t& z_psm = GSLocalMemory::m_psm[m_cached_ctx.ZBUF.PSM];
				const int vertical_offset = ((static_cast<int>(m_cached_ctx.FRAME.Block() - rt->m_TEX0.TBP0) / 32) / std::max(static_cast<int>(rt->m_TEX0.TBW), 1)) * frame_psm.pgs.y;
				const int z_vertical_offset = ((static_cast<int>(m_cached_ctx.ZBUF.Block() - ds->m_TEX0.TBP0) / 32) / std::max(static_cast<int>(ds->m_TEX0.TBW), 1)) * z_psm.pgs.y;
				const int z_horizontal_offset = ((static_cast<int>(m_cached_ctx.ZBUF.Block() - ds->m_TEX0.TBP0) / 32) % std::max(rt->m_TEX0.TBW, 1U)) * z_psm.pgs.x;
				const int horizontal_offset = ((static_cast<int>(m_cached_ctx.FRAME.Block() - rt->m_TEX0.TBP0) / 32) % std::max(static_cast<int>(rt->m_TEX0.TBW), 1)) * frame_psm.pgs.x;
				
				const GSVector4i ds_rect = m_r - GSVector4i(horizontal_offset - z_horizontal_offset, vertical_offset - z_vertical_offset).xyxy();
				ds->UpdateValidity(ds_rect, z_update && (can_update_size || (ds_rect.w <= (resolution.y * 2) && !m_texture_shuffle)));
				ds->UpdateDrawn(ds_rect, z_update && (can_update_size || (ds_rect.w <= (resolution.y * 2) && !m_texture_shuffle)));
			}
			else
			{
				ds->UpdateValidity(m_r, z_update && (can_update_size || m_r.w <= (resolution.y * 2)));
				ds->UpdateDrawn(m_r, z_update && (can_update_size || m_r.w <= (resolution.y * 2)));
			}

			if (!new_rect && new_height && old_end_block != ds->m_end_block)
			{
				old_ds = g_texture_cache->FindTargetOverlap(ds, GSTextureCache::DepthStencil, m_cached_ctx.ZBUF.PSM);

				if (old_ds && old_ds != ds && GSUtil::HasSharedBits(old_ds->m_TEX0.PSM, ds->m_TEX0.PSM))
				{
					const int copy_width = (old_ds->m_texture->GetWidth()) > (ds->m_texture->GetWidth()) ? (ds->m_texture->GetWidth()) : old_ds->m_texture->GetWidth();
					const int copy_height = (old_ds->m_texture->GetHeight()) > (ds->m_texture->GetHeight() - old_height) ? (ds->m_texture->GetHeight() - old_height) : old_ds->m_texture->GetHeight();
					GL_INS("HW: DS double buffer copy from FBP 0x%x, %dx%d => %d,%d", old_ds->m_TEX0.TBP0, copy_width, copy_height, 0, old_height);

					g_gs_device->CopyRect(old_ds->m_texture, ds->m_texture, GSVector4i(0, 0, copy_width, copy_height), 0, old_height);
					preserve_depth = true;
				}
				else
				{
					old_ds = nullptr;
				}
			}
		}
	}
	else
	{
		// RT and DS sizes need to match, even if we're not doing any resizing.
		const int new_w = std::max(rt ? rt->m_unscaled_size.x : 0, ds ? ds->m_unscaled_size.x : 0);
		const int new_h = std::max(rt ? rt->m_unscaled_size.y : 0, ds ? ds->m_unscaled_size.y : 0);
		if (rt)
			rt->ResizeTexture(new_w, new_h);
		if (ds)
			ds->ResizeTexture(new_w, new_h);
	}

	// Hitman Contracts double duties the framebuffer it's messing with and swaps between 16bit and 32bit data, so if it's grabbed the 32bit target, we need to resize it.
	if (!m_texture_shuffle && !m_channel_shuffle && rt && src && src->m_from_target == rt && src->m_target_direct && rt->m_texture == src->m_texture)
	{
		if (GSLocalMemory::m_psm[src->m_from_target_TEX0.PSM].bpp != (GSLocalMemory::m_psm[m_cached_ctx.TEX0.PSM].bpp))
		{
			GSVector2i new_size = src->m_from_target->m_unscaled_size;

			if (GSLocalMemory::m_psm[src->m_from_target->m_TEX0.PSM].bpp == 32)
				new_size.y *= 2;
			else
				new_size.y /= 2;

			const GSVector4i dRect = GSVector4i(GSVector4(GSVector4i(0, 0, new_size.x, new_size.y)) * rt->m_scale);
			const GSVector2i old_unscaled = rt->m_unscaled_size;
			rt->ResizeTexture(new_size.x, new_size.y, false, true, dRect, true);

			if (GSLocalMemory::m_psm[m_cached_ctx.TEX0.PSM].bpp >= 16)
			{
				GSTexture* new_tex = rt->m_texture;
				rt->m_texture = src->m_texture;
				rt->m_unscaled_size = old_unscaled;
				src->m_target_direct = false;
				src->m_shared_texture = false;
				src->m_texture = new_tex;
				src->m_unscaled_size = new_size;
				src->m_TEX0.PSM = m_cached_ctx.TEX0.PSM;
			}
		}
	}
	bool skip_draw = false;
	if (!GSConfig.UserHacks_DisableSafeFeatures && is_possible_mem_clear)
		skip_draw = TryTargetClear(rt, ds, preserve_rt_color, preserve_depth);

	if (rt)
	{
		// Always update the preloaded data (marks s_n to last draw or newer)
		if (rt->m_last_draw >= s_n || m_texture_shuffle || m_channel_shuffle || (!rt->m_dirty.empty() && !rt->m_dirty.GetTotalRect(rt->m_TEX0, rt->m_unscaled_size).rintersect(m_r).rempty()))
		{
			const u32 alpha = m_cached_ctx.FRAME.FBMSK >> 24;
			const u32 alpha_mask = GSLocalMemory::m_psm[m_cached_ctx.FRAME.PSM].fmsk >> 24;
			rt->Update(m_texture_shuffle || (alpha != 0 && (alpha & alpha_mask) != alpha_mask) || (!alpha && (GetAlphaMinMax().max | (m_context->FBA.FBA << 7)) > 128));
		}
		else
			rt->m_age = 0;
	}
	if (ds)
	{
		if (ds->m_last_draw >= s_n || m_texture_shuffle || m_channel_shuffle || (!ds->m_dirty.empty() && !ds->m_dirty.GetTotalRect(ds->m_TEX0, ds->m_unscaled_size).rintersect(m_r).rempty()))
			ds->Update();
		else
			ds->m_age = 0;
	}

	if (src && src->m_shared_texture && src->m_texture != src->m_from_target->m_texture)
	{
		// Target texture changed, update reference.
		src->m_texture = src->m_from_target->m_texture;
	}

	if (GSConfig.ShouldDump(s_n, g_perfmon.GetFrame()))
	{
		const u64 frame = g_perfmon.GetFrame();

		std::string s;

		if (GSConfig.SaveTexture && src)
		{
			s = GetDrawDumpPath("%05lld_f%05lld_itex_%s_%05x(%05x)_%s_%d%d_%02x_%02x_%02x_%02x.dds",
				s_n, frame, (src->m_from_target ? "tgt" : "gs"), static_cast<int>(m_cached_ctx.TEX0.TBP0), (src->m_from_target ? src->m_from_target->m_TEX0.TBP0 : src->m_TEX0.TBP0), GSUtil::GetPSMName(m_cached_ctx.TEX0.PSM),
				static_cast<int>(m_cached_ctx.CLAMP.WMS), static_cast<int>(m_cached_ctx.CLAMP.WMT),
				static_cast<int>(m_cached_ctx.CLAMP.MINU), static_cast<int>(m_cached_ctx.CLAMP.MAXU),
				static_cast<int>(m_cached_ctx.CLAMP.MINV), static_cast<int>(m_cached_ctx.CLAMP.MAXV));

			src->m_texture->Save(s);

			if (src->m_palette)
			{
				s = GetDrawDumpPath("%05lld_f%05lld_itpx_%05x_%s.dds", s_n, frame, m_cached_ctx.TEX0.CBP, GSUtil::GetPSMName(m_cached_ctx.TEX0.CPSM));

				src->m_palette->Save(s);
			}
		}

		if (rt && GSConfig.SaveRT)
		{
			s = GetDrawDumpPath("%05lld_f%05lld_rt0_%05x_(%05x)_%s.bmp", s_n, frame, m_cached_ctx.FRAME.Block(), rt->m_TEX0.TBP0, GSUtil::GetPSMName(m_cached_ctx.FRAME.PSM));

			if (rt->m_texture)
				rt->m_texture->Save(s);
		}

		if (ds && GSConfig.SaveDepth)
		{
			s = GetDrawDumpPath("%05lld_f%05lld_rz0_%05x_(%05x)_%s.bmp", s_n, frame, m_cached_ctx.ZBUF.Block(), ds->m_TEX0.TBP0, GSUtil::GetPSMName(m_cached_ctx.ZBUF.PSM));

			if (m_using_temp_z)
				g_texture_cache->GetTemporaryZ()->Save(s);
			else if (ds->m_texture)
				ds->m_texture->Save(s);
		}
	}

	if (m_oi && !m_oi(*this, rt ? rt->m_texture : nullptr, ds ? ds->m_texture : nullptr, src))
	{
		GL_INS("HW: Warning skipping a draw call (%lld)", s_n);
		CleanupDraw(true);
		m_forja_rep_left_at = __LINE__;
		return;
	}

	if (!OI_BlitFMV(rt, src, m_r))
	{
		GL_INS("HW: Warning skipping a draw call (%lld)", s_n);
		CleanupDraw(true);
		m_forja_rep_left_at = __LINE__;
		return;
	}

	// A couple of hack to avoid upscaling issue. So far it seems to impacts mostly sprite
	// Note: first hack corrects both position and texture coordinate
	// Note: second hack corrects only the texture coordinate
	// Be careful to not correct downscaled targets, this can get messy and break post processing
	// but it still needs to adjust native stuff from memory as it's not been compensated for upscaling (Dragon Quest 8 font for example).
	if (CanUpscale() && (m_vt.m_primclass == GS_SPRITE_CLASS) && rt && rt->GetScale() > 1.0f)
	{
		const u32 count = vtx_buff.next;
		GSVertex* v = &vtx_buff.buff[0];

		// Hack to avoid vertical black line in various games (ace combat/tekken)
		if (GSConfig.UserHacks_AlignSpriteX)
		{
			// Note for performance reason I do the check only once on the first
			// primitive
			const int win_position = v[1].XYZ.X - context->XYOFFSET.OFX;
			const bool unaligned_position = ((win_position & 0xF) == 8);
			const bool unaligned_texture = ((v[1].U & 0xF) == 0) && PRIM->FST; // I'm not sure this check is useful
			const bool hole_in_vertex = (count < 4) || (v[1].XYZ.X != v[2].XYZ.X);
			if (hole_in_vertex && unaligned_position && (unaligned_texture || !PRIM->FST))
			{
				// Normaly vertex are aligned on full pixels and texture in half
				// pixels. Let's extend the coverage of an half-pixel to avoid
				// hole after upscaling
				for (u32 i = 0; i < count; i += 2)
				{
					v[i + 1].XYZ.X += 8;
					// I really don't know if it is a good idea. Neither what to do for !PRIM->FST
					if (unaligned_texture)
						v[i + 1].U += 8;
				}
			}
		}

		// Noting to do if no texture is sampled
		if (PRIM->FST && draw_sprite_tex && m_process_texture)
		{
			if ((GSConfig.UserHacks_RoundSprite > 1) || (GSConfig.UserHacks_RoundSprite == 1 && !m_vt.IsLinear()))
			{
				if (m_vt.IsLinear())
					RoundSpriteOffset<true>();
				else
					RoundSpriteOffset<false>();
			}
		}
		else
		{
			; // vertical line in Yakuza (note check m_userhacks_align_sprite_X behavior)
		}
	}

	//
#if defined(PCSX2_PS4)
	if (m_forja_rep_follow) // 322 in the app: what the whole way decided, to compare it and keep it
		ForjaRepPend(rt, ds, src, fm, zm, no_rt, no_ds, can_expand, target_scale,
			!skip_draw && can_update_size && !possible_shuffle && !old_rt && !old_ds && !m_using_temp_z);
#endif
	const GSVector4i real_rect = m_r;

	if (!skip_draw)
		{ ORBIS_SEC_BEGIN(); DrawPrims(rt, ds, src, tmm); ORBIS_SEC_END(4); }
	else
		m_forja_rep_left_at = __LINE__;


	// Temporary source *must* be invalidated before normal, because otherwise it'll be double freed.
	g_texture_cache->InvalidateTemporarySource();

	// Invalidation of old targets when changing to double-buffering.
	if (old_rt)
		g_texture_cache->InvalidateVideoMemType(GSTextureCache::RenderTarget, old_rt->m_TEX0.TBP0);
	if (old_ds)
		g_texture_cache->InvalidateVideoMemType(GSTextureCache::DepthStencil, old_ds->m_TEX0.TBP0);

	if ((fm & fm_mask) != fm_mask && rt)
	{
		const bool frame_masked = ((m_cached_ctx.FRAME.FBMSK & frame_psm.fmsk) == frame_psm.fmsk) || (m_cached_ctx.TEST.ATE && m_cached_ctx.TEST.ATST == ATST_NEVER && !(m_cached_ctx.TEST.AFAIL & AFAIL_FB_ONLY));
		//rt->m_valid = rt->m_valid.runion(r);
		// Limit to 2x the vertical height of the resolution (for double buffering)
		rt->UpdateValidity(real_rect, !frame_masked && (can_update_size || (real_rect.w <= (resolution.y * 2) && !m_texture_shuffle)));

		if (m_channel_shuffle)
		{
			m_last_channel_shuffle_fbp = rt->m_TEX0.TBP0;
		}
	}

	if (ds)
	{
		const bool z_masked = m_cached_ctx.ZBUF.ZMSK;
		const bool was_written = zm != 0xffffffff && m_cached_ctx.DepthWrite();

		//ds->m_valid = ds->m_valid.runion(r);
		// Limit to 2x the vertical height of the resolution (for double buffering)

		if (m_using_temp_z)
		{
			const int get_next_ctx = m_env.PRIM.CTXT;
			const GSDrawingContext& next_ctx = m_env.CTXT[get_next_ctx];
			const int z_vertical_offset = ((static_cast<int>(m_cached_ctx.ZBUF.Block() - ds->m_TEX0.TBP0) / 32) / std::max(static_cast<int>(rt->m_TEX0.TBW), 1)) * GSLocalMemory::m_psm[m_cached_ctx.ZBUF.PSM].pgs.y;
			const int z_horizontal_offset = ((static_cast<int>(m_cached_ctx.ZBUF.Block() - ds->m_TEX0.TBP0) / 32) % std::max(static_cast<int>(rt->m_TEX0.TBW), 1)) * GSLocalMemory::m_psm[m_cached_ctx.ZBUF.PSM].pgs.x;
			const int vertical_offset = ((static_cast<int>(m_cached_ctx.FRAME.Block() - rt->m_TEX0.TBP0) / 32) / std::max(static_cast<int>(rt->m_TEX0.TBW), 1)) * frame_psm.pgs.y;
			const int horizontal_offset = ((static_cast<int>(m_cached_ctx.FRAME.Block() - rt->m_TEX0.TBP0) / 32) % std::max(static_cast<int>(rt->m_TEX0.TBW), 1)) * frame_psm.pgs.x;

			if (was_written)
			{
				const GSVector4i ds_real_rect = real_rect - GSVector4i(horizontal_offset - z_horizontal_offset, vertical_offset - z_vertical_offset).xyxy();
				ds->UpdateValidity(ds_real_rect, !z_masked && (can_update_size || (ds_real_rect.w <= (resolution.y * 2) && !m_texture_shuffle)));
			}

			if (((m_state_flush_reason != CONTEXTCHANGE) || (next_ctx.ZBUF.ZBP == m_context->ZBUF.ZBP && next_ctx.FRAME.FBP == m_context->FRAME.FBP)) && !(m_channel_shuffle && !IsPageCopy()))
			{
				m_temp_z_full_copy |= was_written;
			}
			else
			{
				if (!m_temp_z_full_copy && was_written)
				{
					GSVector4i dRect = GSVector4i((z_horizontal_offset + (real_rect.x - horizontal_offset)) * ds->m_scale, (z_vertical_offset + (real_rect.y - vertical_offset)) * ds->m_scale, ((z_horizontal_offset + real_rect.z + (1.0f / ds->m_scale)) - horizontal_offset) * ds->m_scale, (z_vertical_offset + (real_rect.w + (1.0f / ds->m_scale) - vertical_offset)) * ds->m_scale);
					GSVector4 sRect = GSVector4(
						(real_rect.x * ds->m_scale) / static_cast<float>(g_texture_cache->GetTemporaryZ()->GetWidth()),
						static_cast<float>(real_rect.y * ds->m_scale) / static_cast<float>(g_texture_cache->GetTemporaryZ()->GetHeight()),
						((real_rect.z + (1.0f / ds->m_scale)) * ds->m_scale) / static_cast<float>(g_texture_cache->GetTemporaryZ()->GetWidth()),
						static_cast<float>((real_rect.w + (1.0f / ds->m_scale)) * ds->m_scale) / static_cast<float>(g_texture_cache->GetTemporaryZ()->GetHeight()));

					GL_CACHE("HW: RT in RT Z copy back draw %lld z_vert_offset %d rt_vert_offset %d z_horz_offset %d rt_horz_offset %d", s_n, z_vertical_offset, vertical_offset, z_horizontal_offset, horizontal_offset);
					g_gs_device->StretchRectAuto(g_texture_cache->GetTemporaryZ(), sRect, ds->m_texture, GSVector4(dRect), Nearest);
				}
				else if (m_temp_z_full_copy)
				{
					GSVector4i dRect = GSVector4i((ds->m_valid.x + z_horizontal_offset) * ds->m_scale, (ds->m_valid.y + z_vertical_offset) * ds->m_scale, (ds->m_valid.z + z_horizontal_offset + (1.0f / ds->m_scale)) * ds->m_scale, (ds->m_valid.w + z_vertical_offset + (1.0f / ds->m_scale)) * ds->m_scale);
					GSVector4 sRect = GSVector4(
						((ds->m_valid.x + horizontal_offset) * ds->m_scale) / static_cast<float>(g_texture_cache->GetTemporaryZ()->GetWidth()),
						static_cast<float>((ds->m_valid.y + vertical_offset) * ds->m_scale) / static_cast<float>(g_texture_cache->GetTemporaryZ()->GetHeight()),
						(((ds->m_valid.z + horizontal_offset) + (1.0f / ds->m_scale)) * ds->m_scale) / static_cast<float>(g_texture_cache->GetTemporaryZ()->GetWidth()),
						static_cast<float>((ds->m_valid.w + vertical_offset + (1.0f / ds->m_scale)) * ds->m_scale) / static_cast<float>(g_texture_cache->GetTemporaryZ()->GetHeight()));

					GL_CACHE("HW: RT in RT Z copy back draw %lld z_vert_offset %d z_offset %d", s_n, z_vertical_offset, vertical_offset);
					g_gs_device->StretchRectAuto(g_texture_cache->GetTemporaryZ(), sRect, ds->m_texture, GSVector4(dRect), Nearest);
				}

				m_temp_z_full_copy = false;
			}
		}
		else if (was_written && g_texture_cache->GetTemporaryZ() != nullptr)
		{
			ds->UpdateValidity(real_rect, !z_masked && (can_update_size || (real_rect.w <= (resolution.y * 2) && !m_texture_shuffle)));
			ds->UpdateDrawn(real_rect, !z_masked && (can_update_size || (real_rect.w <= (resolution.y * 2) && !m_texture_shuffle)));

			GSTextureCache::TempZAddress z_address_info = g_texture_cache->GetTemporaryZInfo();
			if (ds->m_TEX0.TBP0 == z_address_info.ZBP)
			{
				if (z_address_info.rect_since.rempty())
					z_address_info.rect_since = real_rect;
				else
					z_address_info.rect_since = z_address_info.rect_since.runion(real_rect);
				g_texture_cache->SetTemporaryZInfo(z_address_info);
			}
		}
	}

	if (GSConfig.ShouldDump(s_n, g_perfmon.GetFrame()))
	{
		const bool writeback_colclip_texture = g_gs_device->GetColorClipTexture() != nullptr;
		if (writeback_colclip_texture)
		{
			GSTexture* colclip_texture = g_gs_device->GetColorClipTexture();
			const GSVector4 colclip_texture_dims = GSVector4(GSVector4i(colclip_texture->GetSize()).xyxy());
			g_gs_device->StretchRect(
				colclip_texture, GSVector4(m_conf.colclip_update_area) / colclip_texture_dims,
				rt->m_texture, GSVector4(m_conf.colclip_update_area),
				ShaderConvert::COLCLIP_RESOLVE, Nearest);
		}

		const u64 frame = g_perfmon.GetFrame();

		std::string s;

		if (rt && GSConfig.SaveRT && !m_last_rt)
		{
			s = GetDrawDumpPath("%05lld_f%05lld_rt1_%05x_(%05x)_%s.bmp", s_n, frame, m_cached_ctx.FRAME.Block(), rt->m_TEX0.TBP0, GSUtil::GetPSMName(m_cached_ctx.FRAME.PSM));

			rt->m_texture->Save(s);
		}

		if (ds && GSConfig.SaveDepth)
		{
			s = GetDrawDumpPath("%05lld_f%05lld_rz1_%05x_%s.bmp", s_n, frame, m_cached_ctx.ZBUF.Block(), GSUtil::GetPSMName(m_cached_ctx.ZBUF.PSM));

			if (m_using_temp_z)
				g_texture_cache->GetTemporaryZ()->Save(s);
			else
				ds->m_texture->Save(s);
		}
	}

	if (rt)
		rt->m_last_draw = s_n;

	if (ds)
		ds->m_last_draw = s_n;

	if ((fm & fm_mask) != fm_mask && !no_rt)
	{
		if (m_mem.m_clut.GetGPUTexture() && m_mem.m_clut.GetGPUTexture() == rt->m_texture)
			m_mem.m_clut.SetGPUTextureDirty(rt->m_last_draw, rt->m_texture);

		g_texture_cache->InvalidateVideoMem(context->offset.fb, real_rect, false);

		// Remove overwritten Zs at the FBP.
		g_texture_cache->InvalidateVideoMemType(GSTextureCache::DepthStencil, m_cached_ctx.FRAME.Block(),
			m_cached_ctx.FRAME.PSM, m_texture_shuffle ? GetEffectiveTextureShuffleFbmsk() : fm);

		if (rt && !m_using_temp_z && g_texture_cache->GetTemporaryZ() != nullptr)
		{
			GSTextureCache::TempZAddress temp_z_info = g_texture_cache->GetTemporaryZInfo();
			if (GSLocalMemory::GetStartBlockAddress(rt->m_TEX0.TBP0, rt->m_TEX0.TBW, rt->m_TEX0.PSM, real_rect) <= temp_z_info.ZBP && GSLocalMemory::GetEndBlockAddress(rt->m_TEX0.TBP0, rt->m_TEX0.TBW, rt->m_TEX0.PSM, real_rect) > temp_z_info.ZBP)
				g_texture_cache->InvalidateTemporaryZ();
		}
	}

	if (zm != 0xffffffff && !no_ds)
	{
		g_texture_cache->InvalidateVideoMem(context->offset.zb, real_rect, false);

		// Remove overwritten RTs at the ZBP.
		g_texture_cache->InvalidateVideoMemType(
			GSTextureCache::RenderTarget, m_cached_ctx.ZBUF.Block(), m_cached_ctx.ZBUF.PSM, zm);
	}
#ifdef DISABLE_HW_TEXTURE_CACHE
	if (rt)
		g_texture_cache->Read(rt, real_rect);
#endif

	//

#if defined(PCSX2_PS4)
	if (m_forja_rep_follow) // 322 in the app
		ForjaRepCommit();
	if (m_forja_rep_t0 != 0) // 330 in the app: what a hit costs this way
		ForjaRepTimed();
#endif
	CleanupDraw(false);
}

/// Verifies assumptions we expect to hold about indices
bool GSRendererHW::VerifyIndices()
{
	GSIndexBuff& idx_buff = *m_index;

	switch (m_vt.m_primclass)
	{
		case GS_SPRITE_CLASS:
			if (idx_buff.tail % 2 != 0)
				return false;
			[[fallthrough]];
		case GS_POINT_CLASS:
			// Expect indices to be flat increasing
			for (u32 i = 0; i < idx_buff.tail; i++)
			{
				if (idx_buff.buff[i] != i)
					return false;
			}
			break;
		case GS_LINE_CLASS:
			if (idx_buff.tail % 2 != 0)
				return false;
			// Expect each line to be a pair next to each other
			// VS expand relies on this!
			for (u32 i = 0; i < idx_buff.tail; i += 2)
			{
				if (idx_buff.buff[i] + 1 != idx_buff.buff[i + 1])
					return false;
			}
			break;
		case GS_TRIANGLE_CLASS:
			if (idx_buff.tail % 3 != 0)
				return false;
			break;
		case GS_INVALID_CLASS:
			break;
	}
	return true;
}

void GSRendererHW::HandleFlatShadedVertices()
{
	// These cases might need fixing.
	const bool maybe_fix_vertices = !m_conf.vs.iip &&
		(!g_gs_device->Features().provoking_vertex_last || IsCoverageAlphaSupported());

	// These cases definitely don't need fixing.
	const bool dont_fix_vertices = m_vt.m_primclass == GS_POINT_CLASS || m_vt.m_primclass == GS_SPRITE_CLASS;

	if (!maybe_fix_vertices || dont_fix_vertices)
		return;

	const u32 n = GSUtil::GetClassVertexCount(m_vt.m_primclass);
	GSVertexBuff& vtx_buff = *m_vertex;
	GSIndexBuff& idx_buff = *m_index;

	// If all vertices of each prim have the same color there is nothing to do.
	bool prims_flat = true;
	for (u32 i = 0; i < idx_buff.tail; i += n)
	{
		for (u32 j = 0; j < n - 1; j++)
		{
			if (vtx_buff.buff[idx_buff.buff[i + j]].RGBAQ.U32[0] != vtx_buff.buff[idx_buff.buff[i + n - 1]].RGBAQ.U32[0])
			{
				prims_flat = false;
				break;
			}
		}
		if (!prims_flat)
			break;
	}
	if (prims_flat)
		return;

#if defined(PCSX2_PS4)
	ForjaOwnVertices(); // 588 in the app
#endif
	// De-index the vertices using the copy buffer
	while (m_max_vertex_count < idx_buff.tail)
		GrowVertexBuffer();

	for (int i = static_cast<int>(idx_buff.tail) - 1; i >= 0; i--)
	{
		vtx_buff.buff_copy[i] = vtx_buff.buff[idx_buff.buff[i]];
		idx_buff.buff[i] = static_cast<u16>(i);
	}
	std::swap(vtx_buff.buff, vtx_buff.buff_copy);
	vtx_buff.head = vtx_buff.next = vtx_buff.tail = idx_buff.tail;

	// Make all vertices the same color to simplify handling in expand shaders.
	for (u32 i = 0; i < idx_buff.tail; i += n)
	{
		for (u32 j = 0; j < n - 1; j++)
			vtx_buff.buff[i + j].RGBAQ.U32[0] = vtx_buff.buff[i + n - 1].RGBAQ.U32[0];
	}
}

void GSRendererHW::SetupIA(float target_scale, float sx, float sy, bool req_vert_backup, const bool no_rt)
{
	GL_PUSH("HW: IA");

	// Do not force even sprite positive for texture shuffles since the coordinates are already aligned.
	if (GSConfig.UserHacks_ForceEvenSpritePosition && !m_isPackedUV_HackFlag && m_process_texture && PRIM->FST &&
		!m_texture_shuffle)
	{
		for (u32 i = 0; i < m_vertex->next; i++)
			m_vertex->buff[i].UV &= 0x3FEF3FEF;
	}

	const bool unscale_pt_ln = !GSConfig.UserHacks_DisableSafeFeatures && (target_scale != 1.0f);
	const GSDevice::FeatureSupport features = g_gs_device->Features();
	const bool draw_aa1 = !no_rt && PRIM->AA1 && features.aa1;

	pxAssert(VerifyIndices());

	switch (m_vt.m_primclass)
	{
		case GS_POINT_CLASS:
			{
				m_conf.topology = GSHWDrawConfig::Topology::Point;
				m_conf.indices_per_prim = 1;
				if (unscale_pt_ln)
				{
					if (features.point_expand)
					{
						m_conf.vs.point_size = true;
						m_conf.cb_vs.point_size = GSVector2(target_scale);
					}
					else if (features.vs_expand)
					{
						m_conf.vs.expand = GSHWDrawConfig::VSExpand::Point;
						m_conf.cb_vs.point_size = GSVector2(16.0f * sx, 16.0f * sy);
						m_conf.topology = GSHWDrawConfig::Topology::Triangle;
						m_conf.verts = m_vertex->buff;
						m_conf.nverts = m_vertex->next;
						m_conf.nindices = m_index->tail * 6;
						m_conf.indices_per_prim = 6;
						return;
					}
				}
				else
				{
					// Vulkan/GL still need to set point size.
					m_conf.cb_vs.point_size = target_scale;

					// M1 requires point size output on *all* points.
					m_conf.vs.point_size = true;
				}
			}
			break;

		case GS_LINE_CLASS:
			{
				m_conf.topology = GSHWDrawConfig::Topology::Line;
				m_conf.indices_per_prim = 2;
				if (draw_aa1)
				{
					// AA1 expansion uses a similar path as upscale expansion but it is used
					// for both upscaling and native resolution drawing.
					GL_INS("HW: AA1 line expand.");
					m_conf.vs.expand = GSHWDrawConfig::VSExpand::LineAA1;
					m_conf.cb_vs.point_size = GSVector2(16.0f * sx, 16.0f * sy);

					if (target_scale == 1.0f)
					{
						m_conf.cb_vs.line_aa1_width = 1.0f; // 1 native pixel on each side.
						m_conf.cb_ps.LineCovScale = 1.0f; // Linear falloff on both sides.
					}
					else
					{
						// Reduce the amount of blur with upscaling.
						constexpr float half_native_px = 0.5f;
						const float upscaled_px = 1.0f / target_scale;

						// Half a native pixel + 1 upscaled pixel on both sides.
						m_conf.cb_vs.line_aa1_width = half_native_px + upscaled_px;

						// Opaque in middle and linear falloff on last 2 upscaled pixels on each side.
						m_conf.cb_ps.LineCovScale = (half_native_px + upscaled_px) / (2 * upscaled_px); 
					}

					m_conf.topology = GSHWDrawConfig::Topology::Triangle;
					m_conf.indices_per_prim = 6;
					ExpandLineIndices();
				}
				else if (unscale_pt_ln)
				{
					if (features.line_expand)
					{
						m_conf.line_expand = true;
					}
					else if (features.vs_expand)
					{
						m_conf.vs.expand = GSHWDrawConfig::VSExpand::Line;
						m_conf.cb_vs.point_size = GSVector2(16.0f * sx, 16.0f * sy);
						m_conf.topology = GSHWDrawConfig::Topology::Triangle;
						m_conf.indices_per_prim = 6;
						ExpandLineIndices();
					}
				}
			}
			break;

		case GS_SPRITE_CLASS:
			{
				// Need to pre-divide ST by Q if Q is very large, to avoid precision issues on some GPUs.
				// May as well just expand the whole thing out with the CPU path in such a case.
				if (features.vs_expand && !m_vt.m_accurate_stq)
				{
					m_conf.topology = GSHWDrawConfig::Topology::Triangle;
					m_conf.vs.expand = GSHWDrawConfig::VSExpand::Sprite;

					if (req_vert_backup)
					{
						memcpy(m_draw_vertex.buff, m_vertex->buff, sizeof(GSVertex) * m_vertex->next);
						memcpy(m_draw_index.buff, m_index->buff, sizeof(u16) * m_index->tail);

						m_conf.verts = m_draw_vertex.buff;
						m_conf.indices = m_draw_index.buff;
					}
					else
					{
						m_conf.verts = m_vertex->buff;
						m_conf.indices = m_index->buff;
					}
					m_conf.nverts = m_vertex->next;
					m_conf.nindices = m_index->tail * 3;
					m_conf.indices_per_prim = 6;
					return;
				}
				else
				{
					Lines2Sprites();

					m_conf.topology = GSHWDrawConfig::Topology::Triangle;
					m_conf.indices_per_prim = 6;
				}
			}
			break;

		case GS_TRIANGLE_CLASS:
			{
				if (draw_aa1)
				{
					GL_INS("HW: AA1 triangle expand.");
					m_conf.vs.expand = GSHWDrawConfig::VSExpand::TriangleAA1;
					m_conf.cb_vs.point_size = GSVector2(16.0f * sx, 16.0f * sy);
					m_conf.topology = GSHWDrawConfig::Topology::Triangle;
					m_conf.indices_per_prim = 3;
				}
				else
				{
					m_conf.topology = GSHWDrawConfig::Topology::Triangle;
					m_conf.indices_per_prim = 3;
				}

				// See note above in GS_SPRITE_CLASS.
				if (m_vt.m_accurate_stq && m_vt.m_eq.stq) [[unlikely]]
				{
					GSVertex* const v = m_vertex->buff;
					const GSVector4 v_q = GSVector4(v[0].RGBAQ.Q);
					for (u32 i = 0; i < m_vertex->next; i++)
					{
						// v[i].ST.ST /= v[i].RGBAQ.Q; v[i].RGBAQ.Q = 1.0f; (Q / Q = 1)
						GSVector4 v_st = GSVector4::load<true>(&v[i].ST);
						v_st = (v_st / v_q).insert32<2, 2>(v_st);
						GSVector4::store<true>(&v[i].ST, v_st);
					}
				}
			}
			break;

		default:
			ASSUME(0);
	}

	if (req_vert_backup)
	{
		memcpy(m_draw_vertex.buff, m_vertex->buff, sizeof(GSVertex) * m_vertex->next);
		memcpy(m_draw_index.buff, m_index->buff, sizeof(u16) * m_index->tail);

		m_conf.verts = m_draw_vertex.buff;
		m_conf.indices = m_draw_index.buff;
	}
	else
	{
		m_conf.verts = m_vertex->buff;
		m_conf.indices = m_index->buff;
	}
	m_conf.nverts = m_vertex->next;
	m_conf.nindices = m_index->tail;
}

void GSRendererHW::EmulateZbuffer(const GSTextureCache::Target* ds)
{
	if (ds && m_cached_ctx.TEST.ZTE)
	{
		m_conf.depth.ztst = m_cached_ctx.TEST.ZTST;
		// AA1: Z is not written on lines since coverage is always less than 0x80.
		if (m_cached_ctx.ZBUF.ZMSK || (PRIM->AA1 && m_vt.m_primclass == GS_LINE_CLASS))
		{
			m_conf.depth.zwe = false;
			m_cached_ctx.ZBUF.ZMSK = true;
		}
		else
		{
			m_conf.depth.zwe = true;
		}
	}
	else
	{
		m_conf.depth.ztst = ZTST_ALWAYS;
	}

	// On the real GS we appear to do clamping on the max z value the format allows.
	// Clamping is done after rasterization.
	const u32 max_z = 0xFFFFFFFF >> (GSLocalMemory::m_psm[m_cached_ctx.ZBUF.PSM].fmt * 8);
	const bool large_z = static_cast<u32>(GSVector4i(m_vt.m_max.p).z) > max_z;

	// No interpolation for flat Z so we can make some optimizations.
	const bool flat_z = m_vt.m_eq.z || m_vt.m_primclass == GS_POINT_CLASS || m_vt.m_primclass == GS_SPRITE_CLASS;

	m_conf.cb_vs.max_depth = 0xFFFFFFFF;
	m_conf.cb_ps.TA_MaxDepth_Af.z = 0.0f;
	m_conf.ps.zclamp = false;

	// Even when Z is read-only, Z floor must be enabled with ZTST_GREATER since otherwise there
	// can be false passing if the incoming Z is not floored when the buffer value is floored.
	m_conf.ps.zfloor = !flat_z &&
		(m_cached_ctx.DepthWrite() || (m_cached_ctx.DepthRead() && m_cached_ctx.TEST.ZTST == ZTST_GREATER));

	if (m_cached_ctx.DepthWrite() && large_z)
	{
		if (flat_z)
		{
			// Clamp in vertex shader.
			m_conf.cb_vs.max_depth = max_z;
		}
		else
		{
			// Clamp in pixel shader.
			m_conf.cb_ps.TA_MaxDepth_Af.z = static_cast<float>(max_z) * 0x1p-32f;
			m_conf.ps.zclamp = true;
		}
	}
}

void GSRendererHW::CalculateAlphaRange(GSTextureCache::Target* rt, GSTextureCache::Target* ds,
	DATEOptions& date_options, int& blend_alpha_min, int& blend_alpha_max, int& rt_new_alpha_min, int& rt_new_alpha_max)
{
	// Calculate alpha range for RT.
	if (rt)
	{
		GL_INS("HW: RT alpha was %s before draw", rt->m_rt_alpha_scale ? "scaled" : "NOT scaled");

		blend_alpha_min = rt_new_alpha_min = rt->m_alpha_min;
		blend_alpha_max = rt_new_alpha_max = rt->m_alpha_max;

		const int fba_value = m_draw_env->CTXT[m_draw_env->PRIM.CTXT].FBA.FBA * 128;
		const bool is_24_bit = (GSLocalMemory::m_psm[rt->m_TEX0.PSM].trbpp == 24);
		if (is_24_bit)
		{
			// C24/Z24 - alpha is 1.
			blend_alpha_min = 128;
			blend_alpha_max = 128;
		}

		if (GSUtil::GetChannelMask(m_cached_ctx.FRAME.PSM) & 0x8 && !m_texture_shuffle)
		{
			const int s_alpha_max = GetAlphaMinMax().max | fba_value;
			const int s_alpha_min = GetAlphaMinMax().min | fba_value;

			const bool afail_always_fb_alpha = m_cached_ctx.TEST.AFAIL == AFAIL_FB_ONLY || (m_cached_ctx.TEST.AFAIL == AFAIL_RGB_ONLY && GSLocalMemory::m_psm[m_cached_ctx.FRAME.PSM].trbpp != 32);
			const bool always_passing_alpha = !m_cached_ctx.TEST.ATE || afail_always_fb_alpha || (m_cached_ctx.TEST.ATE && m_cached_ctx.TEST.ATST == ATST_ALWAYS);
			const bool full_cover = rt->m_valid.rintersect(m_r).eq(rt->m_valid) && m_primitive_covers_without_gaps == NoGapsType::FullCover &&
				!(date_options.enabled || !always_passing_alpha || !IsDepthAlwaysPassing());

			// On DX FBMask emulation can be missing on lower blend levels, so we'll do whatever the API does.
			const u32 fb_mask = m_conf.colormask.wa ? (m_conf.ps.fbmask ? m_conf.cb_ps.FbMask.a : 0) : 0xFF;
			const u32 alpha_mask = (GSLocalMemory::m_psm[rt->m_TEX0.PSM].fmsk & 0xFF000000) >> 24;
			if ((fb_mask & alpha_mask) == 0)
			{
				if (full_cover)
				{
					rt_new_alpha_max = s_alpha_max;
					rt_new_alpha_min = s_alpha_min;
				}
				else
				{
					rt_new_alpha_max = std::max(s_alpha_max, rt_new_alpha_max);
					rt_new_alpha_min = std::min(s_alpha_min, rt_new_alpha_min);
				}
			}
			else if ((fb_mask & alpha_mask) != alpha_mask) // We can't be sure of the alpha if it's partially masked.
			{
				// Any number of bits could be set, so let's be paranoid about it
				const u32 new_max_alpha = (s_alpha_max != s_alpha_min) ? (std::min(s_alpha_max, ((1 << (32 - std::countl_zero(static_cast<u32>(s_alpha_max)))) - 1)) & ~fb_mask) : (s_alpha_max & ~fb_mask);
				const u32 curr_max = (rt_new_alpha_max != rt_new_alpha_min && rt->m_alpha_range) ? (((1 << (32 - std::countl_zero(static_cast<u32>(rt_new_alpha_max)))) - 1) & fb_mask) : ((rt_new_alpha_max | rt_new_alpha_min) & fb_mask);
				if (full_cover)
					rt_new_alpha_max = new_max_alpha | curr_max;
				else
					rt_new_alpha_max = std::max(static_cast<int>(new_max_alpha | curr_max), rt_new_alpha_max);

				rt_new_alpha_min = std::min(s_alpha_min, rt_new_alpha_min);
			}

			if ((fb_mask & alpha_mask) != alpha_mask)
			{
				if (full_cover && (fb_mask & alpha_mask) == 0)
					rt->m_alpha_range = s_alpha_max != s_alpha_min;
				else
					rt->m_alpha_range |= (s_alpha_max & ~fb_mask) != (s_alpha_min & ~fb_mask);
			}
		}
		else if ((m_texture_shuffle && m_conf.colormask.wa))
		{
			// in shuffles, the alpha top bit values are set according to TEXA
			const GSVector4i shuffle_rect = GSVector4i(m_vt.m_min.p.x, m_vt.m_min.p.y, m_vt.m_max.p.x, m_vt.m_max.p.y);
			if (!rt->m_valid.rintersect(shuffle_rect).eq(rt->m_valid) || (m_cached_ctx.FRAME.FBMSK & 0xFFFC0000))
			{
				rt_new_alpha_max = std::max(static_cast<int>((std::max(m_cached_ctx.TEXA.TA1, m_cached_ctx.TEXA.TA0) & 0x80) + 127), rt_new_alpha_max) | fba_value;
				rt_new_alpha_min = std::min(static_cast<int>(std::min(m_cached_ctx.TEXA.TA1, m_cached_ctx.TEXA.TA0) & 0x80), rt_new_alpha_min);
			}
			else
			{
				rt_new_alpha_max = (std::max(m_cached_ctx.TEXA.TA1, m_cached_ctx.TEXA.TA0) & 0x80) + 127 | fba_value;
				rt_new_alpha_min = (std::min(m_cached_ctx.TEXA.TA1, m_cached_ctx.TEXA.TA0) & 0x80) | fba_value;
			}
			rt->m_alpha_range = true;
		}

		GL_INS("HW: RT Alpha Range: %d-%d => %d-%d", blend_alpha_min, blend_alpha_max, rt_new_alpha_min, rt_new_alpha_max);

		// If there's no overlap, the values in the RT before FB write will be the old values.
		if (m_prim_overlap != PRIM_OVERLAP_NO)
		{
			// Otherwise, it may be a mix of the old/new values.
			blend_alpha_min = std::min(blend_alpha_min, rt_new_alpha_min);
			blend_alpha_max = std::max(blend_alpha_max, rt_new_alpha_max);
		}

		if (!rt->m_32_bits_fmt)
		{
			rt_new_alpha_max &= 128;
			rt_new_alpha_min &= 128;

			if (rt_new_alpha_max == rt_new_alpha_min)
				rt->m_alpha_range = false;
		}
	}

	// Calculate alpha range for DS.
	if (ds)
	{
		ds->m_alpha_max = std::max(static_cast<u32>(ds->m_alpha_max), static_cast<u32>(m_vt.m_max.p.z) >> 24);
		ds->m_alpha_min = std::min(static_cast<u32>(ds->m_alpha_min), static_cast<u32>(m_vt.m_min.p.z) >> 24);
		GL_INS("HW: New DS Alpha Range: %d-%d", ds->m_alpha_min, ds->m_alpha_max);

		if (GSLocalMemory::m_psm[ds->m_TEX0.PSM].bpp == 16)
		{
			ds->m_alpha_max &= 128;
			ds->m_alpha_min &= 128;
		}
	}
}

void GSRendererHW::DetermineAlphaScaling(GSTextureCache::Target* rt, GSTextureCache::Source* tex,
	bool req_src_update, int rt_new_alpha_max, bool& can_scale_rt_alpha, bool& new_scale_rt_alpha)
{
	if (rt)
	{
		const bool needs_ad = rt && m_context->ALPHA.C == 1 && rt->m_alpha_min != rt->m_alpha_max && rt->m_alpha_max > 128;

		can_scale_rt_alpha = !needs_ad && (GSUtil::GetChannelMask(m_cached_ctx.FRAME.PSM) & 0x8) && rt_new_alpha_max <= 128;

		const bool partial_fbmask = (m_conf.ps.fbmask && m_conf.cb_ps.FbMask.a != 0xFF && m_conf.cb_ps.FbMask.a != 0);
		const bool rta_decorrection = m_channel_shuffle || m_texture_shuffle || (m_conf.colormask.wa && (rt_new_alpha_max > 128 || partial_fbmask));

		if (rta_decorrection)
		{
			if (m_texture_shuffle)
			{
				if (m_conf.ps.process_ba & SHUFFLE_READ)
				{
					can_scale_rt_alpha = false;

					rt->UnscaleRTAlpha();
					m_conf.rt = rt->m_texture;

					if (req_src_update)
						tex->m_texture = rt->m_texture;
				}
				else if (m_conf.colormask.wa)
				{
					if (!(m_cached_ctx.FRAME.FBMSK & 0xFFFC0000))
					{
						can_scale_rt_alpha = false;
						rt->m_rt_alpha_scale = false;
					}
					else if (m_cached_ctx.FRAME.FBMSK & 0xFFFC0000)
					{
						can_scale_rt_alpha = false;
						rt->UnscaleRTAlpha();
						m_conf.rt = rt->m_texture;

						if (req_src_update)
							tex->m_texture = rt->m_texture;
					}
				}
			}
			else if (m_channel_shuffle)
			{
				if (m_conf.ps.tales_of_abyss_hle || (tex && tex->m_from_target && tex->m_from_target == rt && m_conf.ps.channel == ChannelFetch_ALPHA) || partial_fbmask || rt_new_alpha_max > 128)
				{
					can_scale_rt_alpha = false;
					rt->UnscaleRTAlpha();
					m_conf.rt = rt->m_texture;

					if (req_src_update)
						tex->m_texture = rt->m_texture;
				}
			}
			else if (rt->m_last_draw == s_n)
			{
				can_scale_rt_alpha = false;
				rt->m_rt_alpha_scale = false;
			}
			else
			{
				can_scale_rt_alpha = false;
				rt->UnscaleRTAlpha();
				m_conf.rt = rt->m_texture;

				if (req_src_update)
					tex->m_texture = rt->m_texture;
			}
		}

		new_scale_rt_alpha = rt->m_rt_alpha_scale;
	}
}

void GSRendererHW::EmulateAA1()
{
	pxAssert(!g_gs_device->Features().aa1 || g_gs_device->Features().feedback_loops());

	if (IsCoverageAlphaSupported())
	{
		m_conf.ps.abe = PRIM->ABE; // ABE flag determines how coverage is used for alpha.

		if (m_vt.m_primclass == GS_LINE_CLASS)
		{
			GL_INS("HW: AA1 lines. No depth write.");

			// AA1: Z is not written on lines since coverage is always less than 0x80.
			m_conf.depth.zwe = false;
			m_cached_ctx.ZBUF.ZMSK = 1;

			m_conf.ps.aa1 = GSHWDrawConfig::PS_AA1::LINE;
		}
		else if (m_vt.m_primclass == GS_TRIANGLE_CLASS)
		{
			// Force SW depth so that Z writes can be prevented for edge pixels.
			if (m_cached_ctx.DepthWrite())
			{
				GL_INS("HW: AA1 triangles with depth feedback.");

				m_conf.ps.aa1 = GSHWDrawConfig::PS_AA1::TRIANGLE_SW_Z; // Allows discarding depth on edge pixels.

				ConfigureDepthFeedback(); // Enable barriers/SW depth test.
			}
			else
			{
				GL_INS("HW: AA1 triangles with no depth write.");

				m_conf.ps.aa1 = GSHWDrawConfig::PS_AA1::TRIANGLE; // No special depth handling.
			}
		}
		else
		{
			pxFail("Unsupported primclass for AA1"); // Impossible
		}
	}
}

bool GSRendererHW::EmulateDATEEarlyFail(DATEOptions& date, GSTextureCache::Target* rt)
{
	if (!date.enabled)
		return false;

	const bool is_overlap_alpha = m_prim_overlap != PRIM_OVERLAP_NO && !(m_cached_ctx.FRAME.FBMSK & 0x80000000);
	if (m_cached_ctx.TEST.DATM == 0)
	{
		// Some pixels are >= 1 so some fail, or some pixels get written but the written alpha matches or exceeds 1 (so overlap doesn't always pass).
		date.enabled = rt->m_alpha_max >= 128 || (is_overlap_alpha && rt->m_alpha_min < 128 && (GetAlphaMinMax().max >= 128 || (m_context->FBA.FBA || IsCoverageAlphaFixedOne())));

		// All pixels fail.
		if (date.enabled && rt->m_alpha_min >= 128)
			return true;
	}
	else
	{
		// Some pixels are < 1 so some fail, or some pixels get written but the written alpha goes below 1 (so overlap doesn't always pass).
		date.enabled = rt->m_alpha_min < 128 || (is_overlap_alpha && rt->m_alpha_max >= 128 && (GetAlphaMinMax().min < 128 && !(m_context->FBA.FBA || IsCoverageAlphaFixedOne())));

		// All pixels fail.
		if (date.enabled && rt->m_alpha_max < 128)
			return true;
	}

	return false;
}

void GSRendererHW::EmulateDATESelectMethod(DATEOptions& date_options, GSTextureCache::Target* rt, int& blend_alpha_min, int& blend_alpha_max)
{
	if (!date_options.enabled)
		return;

	const GSDevice::FeatureSupport& features = g_gs_device->Features();

	// Date one can run with complex alpha test if there's no overlap.
	const bool complex_alpha_test = m_cached_ctx.TEST.ATE &&
	                                m_cached_ctx.TEST.ATST != ATST_ALWAYS &&
	                                m_cached_ctx.TEST.ATST != ATST_NEVER &&
	                                m_cached_ctx.TEST.AFAIL != AFAIL_KEEP &&
	                                m_prim_overlap != PRIM_OVERLAP_NO;
	if (m_cached_ctx.TEST.DATM)
	{
		blend_alpha_min = std::max(blend_alpha_min, 128);
		blend_alpha_max = std::max(blend_alpha_max, 128);
	}
	else
	{
		blend_alpha_min = std::min(blend_alpha_min, 127);
		blend_alpha_max = std::min(blend_alpha_max, 127);
	}

	// It is way too complex to emulate texture shuffle with DATE, so use accurate path.
	// No overlap should be triggered on gl/vk only as they support DATE_BARRIER.
	if (features.framebuffer_fetch)
	{
		// Full DATE is "free" with framebuffer fetch. The barrier gets cleared below.
		GL_PERF("DATE: Accurate with framebuffer fetch");
		date_options.barrier = true;
		m_conf.require_full_barrier = true;
	}
	else if (features.feedback_loops() && IsCoverageAlphaSupported())
	{
		// We're using AA1 for this draw so use only full barrier DATE, to avoid the complications
		// with stencil/primid setup with AA1 vertex shaders. AA1 triangles usually require full barriers anyway.
		GL_PERF("DATE: Accurate with IsCoverageAlphaSupported");
		date_options.barrier = true;
		m_conf.require_full_barrier = true;
	}
	else if ((features.texture_barrier && m_prim_overlap == PRIM_OVERLAP_NO))
	{
		// We only enable this for texture barriers as it's fast, multidraw fb copy might be slower.
		GL_PERF("DATE: Accurate with no overlap");
		m_conf.require_full_barrier = true;
		date_options.barrier = true;
	}
	else if (features.feedback_loops() && m_texture_shuffle)
	{
		// Ensure texture shuffles run with full barrier DATE.
		GL_PERF("DATE: Accurate with texture shuffle");
		m_conf.require_full_barrier = true;
		date_options.barrier = true;
	}
	else if (m_conf.colormask.wa && complex_alpha_test && features.feedback_loops())
	{
		GL_PERF("DATE: Accurate with complex alpha test.");
		m_conf.require_full_barrier = true;
		date_options.barrier = true;
	}
	// When Blending is disabled and Edge Anti Aliasing is enabled,
	// the output alpha is Coverage (which we force to 128) so DATE will fail/pass guaranteed on second pass.
	else if (m_conf.colormask.wa && !complex_alpha_test && (m_context->FBA.FBA || IsCoverageAlphaFixedOne()) && features.stencil_buffer)
	{
		GL_PERF("DATE: Fast with FBA, all pixels will be >= 128");
		date_options.stencil_one = !m_cached_ctx.TEST.DATM;
	}
	else if (m_conf.colormask.wa && !complex_alpha_test && !(m_cached_ctx.FRAME.FBMSK & 0x80000000))
	{
		// Performance note: check alpha range with GetAlphaMinMax()
		// Note: all my dump are already above 120fps, but it seems to reduce GPU load
		// with big upscaling
		if (m_cached_ctx.TEST.DATM && GetAlphaMinMax().max < 128 && features.stencil_buffer)
		{
			// Only first pixel (write 0) will pass (alpha is 1)
			GL_PERF("DATE: Fast with alpha %d-%d", GetAlphaMinMax().min, GetAlphaMinMax().max);
			date_options.stencil_one = true;
		}
		else if (!m_cached_ctx.TEST.DATM && GetAlphaMinMax().min >= 128 && features.stencil_buffer)
		{
			// Only first pixel (write 1) will pass (alpha is 0)
			GL_PERF("DATE: Fast with alpha %d-%d", GetAlphaMinMax().min, GetAlphaMinMax().max);
			date_options.stencil_one = true;
		}
		else if (features.texture_barrier && ((m_vt.m_primclass == GS_SPRITE_CLASS && ComputeDrawlistGetSize(rt->m_scale) < 10) || (m_index->tail < 30)))
		{
			// texture barrier will split the draw call into n draw call. It is very efficient for
			// few primitive draws. Otherwise it sucks.
			GL_PERF("DATE: Accurate with alpha %d-%d", GetAlphaMinMax().min, GetAlphaMinMax().max);
			m_conf.require_full_barrier = true;
			date_options.barrier = true;
		}
		else if (features.feedback_loops() && m_conf.require_full_barrier)
		{
			// Full barrier is enabled (likely sw fbmask), we need to use date barrier.
			GL_PERF("DATE: Accurate with alpha %d-%d", GetAlphaMinMax().min, GetAlphaMinMax().max);
			m_conf.require_full_barrier = true;
			date_options.barrier = true;
		}
		else if (features.primitive_id)
		{
			GL_PERF("DATE: Accurate with alpha %d-%d", GetAlphaMinMax().min, GetAlphaMinMax().max);
			date_options.primid = true;
		}
		else if (features.feedback_loops())
		{
			GL_PERF("DATE: Accurate with alpha %d-%d", GetAlphaMinMax().min, GetAlphaMinMax().max);
			m_conf.require_full_barrier = true;
			date_options.barrier = true;
		}
		else if (features.stencil_buffer)
		{
			// Might be inaccurate in some cases but we shouldn't hit this path.
			GL_PERF("DATE: Fast with alpha %d-%d", GetAlphaMinMax().min, GetAlphaMinMax().max);
			date_options.stencil_one = true;
		}
	}
	else if (features.texture_barrier && !m_conf.colormask.wa)
	{
		GL_PERF("DATE: Accurate with no alpha write");
		m_conf.require_one_barrier = true;
		date_options.barrier = true;
	}

	// Will save my life !
	pxAssert(!(date_options.barrier && date_options.stencil_one));
	pxAssert(!(date_options.primid && date_options.stencil_one));
	pxAssert(!(date_options.primid && date_options.barrier));
}

void GSRendererHW::EmulateDATEGetConfig(DATEOptions& date_options, bool scale_rt_alpha, GSDevice::RecycledTexture& temp_ds)
{
	if (!date_options.enabled)
	{
		m_conf.destination_alpha = GSHWDrawConfig::DestinationAlphaMode::Off;
		return;
	}

	const GSDevice::FeatureSupport& features = g_gs_device->Features();

	// Always swap DATE with DATE_BARRIER if we have barriers on when alpha write is masked.
	// This is always enabled on VK/GL/DX12 but not on DX11 as copies are slow so we can selectively enable it like now.
	if (!m_conf.colormask.wa && (m_conf.require_one_barrier || (m_conf.require_full_barrier && features.feedback_loops())))
		date_options.barrier = true;

	if (m_conf.ps.scanmsk & 2)
		date_options.primid = false; // to have discard in the shader work correctly

	if (date_options.stencil_one)
		m_conf.destination_alpha = GSHWDrawConfig::DestinationAlphaMode::StencilOne;
	else if (date_options.primid)
		m_conf.destination_alpha = GSHWDrawConfig::DestinationAlphaMode::PrimIDTracking;
	else if (date_options.barrier)
		m_conf.destination_alpha = GSHWDrawConfig::DestinationAlphaMode::Full;
	else if (features.stencil_buffer)
		m_conf.destination_alpha = GSHWDrawConfig::DestinationAlphaMode::Stencil;

	if (scale_rt_alpha)
		m_conf.datm = static_cast<SetDATM>(m_cached_ctx.TEST.DATM + 2);
	else
		m_conf.datm = static_cast<SetDATM>(m_cached_ctx.TEST.DATM);

	// DATE Stencil always needs a depth stencil texture.
	const bool date_stencil_needs_ds = !m_conf.ds &&
		(m_conf.destination_alpha == GSHWDrawConfig::DestinationAlphaMode::Stencil || m_conf.destination_alpha == GSHWDrawConfig::DestinationAlphaMode::StencilOne);
	if (date_stencil_needs_ds)
	{
		const bool need_barrier = m_conf.require_one_barrier || (m_conf.require_full_barrier && features.feedback_loops());
		if ((temp_ds.reset(g_gs_device->CreateDepthStencil(m_conf.rt->GetWidth(), m_conf.rt->GetHeight(), false)), temp_ds))
		{
			m_conf.ds = temp_ds.get();
		}
		else if (need_barrier)
		{
			date_options.stencil_one = false;
			date_options.barrier = true;
			m_conf.destination_alpha = GSHWDrawConfig::DestinationAlphaMode::Full;
			DevCon.Warning("HW: Depth buffer creation failed for Stencil Date. Fallback to Full.");
		}
		else if (features.primitive_id && !(m_conf.ps.scanmsk & 2))
		{
			date_options.stencil_one = false;
			date_options.primid = true;
			m_conf.destination_alpha = GSHWDrawConfig::DestinationAlphaMode::PrimIDTracking;
			DevCon.Warning("HW: Depth buffer creation failed for Stencil Date. Fallback to PrimIDTracking.");
		}
		else
		{
			date_options.enabled = false;
			date_options.stencil_one = false;
			m_conf.destination_alpha = GSHWDrawConfig::DestinationAlphaMode::Off;
			DevCon.Warning("HW: Depth buffer creation failed for Stencil Date.");
		}
	}

	if (date_options.barrier)
	{
		m_conf.ps.date = 5 + m_cached_ctx.TEST.DATM;
	}
	else if (date_options.stencil_one)
	{
		const bool multidraw_fb_copy = m_conf.require_one_barrier || (m_conf.require_full_barrier && features.multidraw_fb_copy);
		if (features.texture_barrier || multidraw_fb_copy)
		{
			m_conf.require_one_barrier = true;
			m_conf.ps.date = 5 + m_cached_ctx.TEST.DATM;
		}
		m_conf.depth.date = 1;
		m_conf.depth.date_one = 1;
	}
	else if (date_options.primid)
	{
		m_conf.ps.date = 1 + m_cached_ctx.TEST.DATM;
	}
	else if (date_options.enabled)
	{
		m_conf.depth.date = 1;
	}
}

void GSRendererHW::DetermineVSConfig(GSTextureCache::Target* rt, float rtscale, const GSVector2i& rtsize,
	const GSVector2i& unscaled_size, float& scale_x, float& scale_y)
{
	m_conf.vs.tme = m_process_texture;
	m_conf.vs.fst = PRIM->FST;

	float sx, sy, ox2, oy2;
	const float ox = static_cast<float>(static_cast<int>(m_context->XYOFFSET.OFX));
	const float oy = static_cast<float>(static_cast<int>(m_context->XYOFFSET.OFY));

	// Do not apply HPO on texture shuffle draws, as the coordinates are already aligned.
	if ((GSConfig.UserHacks_HalfPixelOffset < GSHalfPixelOffset::Native || m_texture_shuffle) && rtscale > 1.0f)
	{
		sx = 2.0f * rtscale / (rtsize.x << 4);
		sy = 2.0f * rtscale / (rtsize.y << 4);
		ox2 = -1.0f / rtsize.x;
		oy2 = -1.0f / rtsize.y;
		float mod_xy = 0.0f;

		//This hack subtracts around half a pixel from OFX and OFY.
		//The resulting shifted output aligns better with common blending / corona / blurring effects,
		//but introduces a few bad pixels on the edges.
		if (!rt)
			mod_xy = GetModXYOffset();
		else
			mod_xy = rt->OffsetHack_modxy;

		if (mod_xy > 1.0f)
		{
			ox2 *= mod_xy;
			oy2 *= mod_xy;
		}
	}
	else
	{
		// Align coordinates to native resolution framebuffer, hope for the best.
		const int unscaled_x = unscaled_size.x;
		const int unscaled_y = unscaled_size.y;
		sx = 2.0f / (unscaled_x << 4);
		sy = 2.0f / (unscaled_y << 4);

		if (GSConfig.UserHacks_HalfPixelOffset == GSHalfPixelOffset::NativeWTexOffset)
		{
			ox2 = (-1.0f / (unscaled_x * rtscale));
			oy2 = (-1.0f / (unscaled_y * rtscale));

			// Having the vertex negatively offset is a common thing for copying sprites but this causes problems
			// when upscaling, so we need to further adjust the offset.
			// This kinda screws things up when using ST, so let's not.
			if (m_vt.m_primclass == GS_SPRITE_CLASS && rtscale > 1.0f && (m_process_texture && PRIM->FST))
			{
				const GSVertex* v = &m_vertex->buff[0];
				const int x1_frac = ((v[1].XYZ.X - m_context->XYOFFSET.OFX) & 0xf);
				const int y1_frac = ((v[1].XYZ.Y - m_context->XYOFFSET.OFY) & 0xf);
				if (x1_frac & 8)
					ox2 *= 1.0f + ((static_cast<float>(16 - x1_frac) / 8.0f) * rtscale);

				if (y1_frac & 8)
					oy2 *= 1.0f + ((static_cast<float>(16 - y1_frac) / 8.0f) * rtscale);
			}
		}
		else
		{
			ox2 = -1.0f / unscaled_x;
			oy2 = -1.0f / unscaled_y;
		}
	}

	scale_x = sx;
	scale_y = sy;
	m_conf.cb_vs.vertex_scale = GSVector2(sx, sy);
	m_conf.cb_vs.vertex_offset = GSVector2(ox * sx + ox2 + 1, oy * sy + oy2 + 1);

	m_conf.vs.iip = !IsFlatShaded();
}

void GSRendererHW::DetermineBarriers(GSTextureCache::Target* rt, GSTextureCache::Source* tex)
{
	const GSDevice::FeatureSupport& features = g_gs_device->Features();

	if (features.framebuffer_fetch)
	{
		// Intel GPUs on Metal lock up if you try to use DSB and framebuffer fetch at once
		// We should never need to do that (since using framebuffer fetch means you should be able to do all blending in shader),
		// but sometimes it slips through
		if (m_conf.require_one_barrier || m_conf.require_full_barrier)
			pxAssert(!m_conf.blend.enable);

		// If we use depth feedback directly, we must use barriers for the depth texture.
		// If we use depth-as-color feedback, then FB fetch can be used for depth also.
		const bool need_barriers_for_depth = m_conf.ps.IsFeedbackLoopDepth() && features.depth_feedback;

		if (!need_barriers_for_depth)
		{
			// Barriers aren't needed with fbfetch
			m_conf.require_one_barrier = false;
			m_conf.require_full_barrier = false;
		}
	}
	// Multi-pass algorithms shouldn't be needed with full barrier and backends may not handle this correctly
	pxAssert(!m_conf.require_full_barrier || !m_conf.ps.colclip_hw);

	// Swap full barrier for one barrier when there's no overlap, or a shuffle.
	if (features.feedback_loops() && m_conf.require_full_barrier && (m_prim_overlap == PRIM_OVERLAP_NO || m_conf.ps.shuffle || m_channel_shuffle))
	{
		m_conf.require_full_barrier = false;
		m_conf.require_one_barrier = true;
	}
	else if (!features.feedback_loops())
	{
		// These shouldn't be enabled if texture barriers aren't supported, make sure they are off.
		m_conf.require_full_barrier = false;
	}

	if (m_conf.require_full_barrier && features.feedback_loops())
	{
		ComputeDrawlistGetSize(rt->m_scale);
		m_conf.drawlist = &m_drawlist;
		m_conf.drawlist_bbox = &m_drawlist_bbox;
	}
}

void GSRendererHW::EmulateDither()
{
	if (m_conf.ps.dither || m_conf.blend_multi_pass.dither)
	{
		const GIFRegDIMX& DIMX = m_draw_env->DIMX;
		GL_DBG("DITHERING mode %s (%d)", (GSConfig.Dithering == 3) ? "Force 32bit" : ((GSConfig.Dithering == 0) ? "Disabled" : "Enabled"), GSConfig.Dithering);

		if (m_conf.ps.dither || GSConfig.Dithering == 3)
			m_conf.ps.dither = GSConfig.Dithering;

		m_conf.cb_ps.DitherMatrix[0] = GSVector4(DIMX.DM00, DIMX.DM01, DIMX.DM02, DIMX.DM03);
		m_conf.cb_ps.DitherMatrix[1] = GSVector4(DIMX.DM10, DIMX.DM11, DIMX.DM12, DIMX.DM13);
		m_conf.cb_ps.DitherMatrix[2] = GSVector4(DIMX.DM20, DIMX.DM21, DIMX.DM22, DIMX.DM23);
		m_conf.cb_ps.DitherMatrix[3] = GSVector4(DIMX.DM30, DIMX.DM31, DIMX.DM32, DIMX.DM33);
	}
	else if (GSConfig.Dithering > 2)
	{
		m_conf.ps.dither = GSConfig.Dithering;
		m_conf.blend_multi_pass.dither = GSConfig.Dithering;
	}
}

void GSRendererHW::EmulateTextureShuffleAndFbmask(GSTextureCache::Target* rt, GSTextureCache::Source* tex)
{
	// Uncomment to disable texture shuffle emulation.
	// m_texture_shuffle.Disable();

	const bool enable_fbmask_emulation = GSConfig.AccurateBlendingUnit != AccBlendLevel::Minimum;
	const GSDevice::FeatureSupport features = g_gs_device->Features();

	if (m_texture_shuffle)
	{
		ConvertSpriteTextureShuffle(rt, tex);

		m_conf.ps.shuffle = 1;
		m_conf.ps.dst_fmt = GSLocalMemory::PSM_FMT_32;

		u32 process_rg = 0;
		u32 process_ba = 0;

		if (m_texture_shuffle.channels & TextureShuffleChannels_ReadRedGreen)
		{
			process_rg |= SHUFFLE_READ;
		}

		if (m_texture_shuffle.channels & TextureShuffleChannels_ReadBlueAlpha)
		{
			process_ba |= SHUFFLE_READ;
		}

		if (m_texture_shuffle.channels & TextureShuffleChannels_WriteRedGreen)
		{
			process_rg |= SHUFFLE_WRITE;
		}

		if (m_texture_shuffle.channels & TextureShuffleChannels_WriteBlueAlpha)
		{
			process_ba |= SHUFFLE_WRITE;
		}

		const bool shuffle_across = (m_texture_shuffle.channels & TextureShuffleChannels_ShuffleAcross) != 0;

		// If date is enabled you need to test the green channel instead of the alpha channel.
		// Only enable this code in DATE mode to reduce the number of shaders.
		m_conf.ps.write_rg = !!(process_rg & SHUFFLE_WRITE) && !!m_cached_ctx.TEST.DATE;

		m_conf.ps.real16src = m_texture_shuffle.real_16_bit_source;

		// Shuffle that copies B to A, which are in the same column.
		m_conf.ps.shuffle_same = m_texture_shuffle.SameGroupShuffle();

		// Convert FBMSK to a 16bit version to represent the 32bit channels it's writing to.
		// The lower 8 bits represents the Red/Blue channels, the top 8 bits is Green/Alpha.
		const u32 fbmask = GetEffectiveTextureShuffleFbmsk();
		u32 fbmask_r = (fbmask >> 0) & 0xFF;
		u32 fbmask_g = (fbmask >> 8) & 0xFF;
		u32 fbmask_b = (fbmask >> 16) & 0xFF;
		u32 fbmask_a = (fbmask >> 24) & 0xFF;

		// Asjust the mask for the channels that are selected by the shuffle.
		if (!(m_texture_shuffle.channels & TextureShuffleChannels_WriteRed))
			fbmask_r = 0xFF;
		if (!(m_texture_shuffle.channels & TextureShuffleChannels_WriteGreen))
			fbmask_g = 0xFF;
		if (!(m_texture_shuffle.channels & TextureShuffleChannels_WriteBlue))
			fbmask_b = 0xFF;
		if (!(m_texture_shuffle.channels & TextureShuffleChannels_WriteAlpha))
			fbmask_a = 0xFF;

		m_conf.ps.process_rg = process_rg;
		m_conf.ps.process_ba = process_ba;
		m_conf.ps.shuffle_across = shuffle_across;
		
		m_conf.colormask.wr = fbmask_r != 0xFF;
		m_conf.colormask.wg = fbmask_g != 0xFF;
		m_conf.colormask.wb = fbmask_b != 0xFF;
		m_conf.colormask.wa = fbmask_a != 0xFF;

		m_conf.ps.fbmask =
			(fbmask_r != 0 && fbmask_r != 0xFF) ||
			(fbmask_g != 0 && fbmask_g != 0xFF) ||
			(fbmask_b != 0 && fbmask_b != 0xFF) ||
			(fbmask_a != 0 && fbmask_a != 0xFF);

		if (m_conf.ps.fbmask && enable_fbmask_emulation)
		{
			m_conf.cb_ps.FbMask.r = fbmask_r;
			m_conf.cb_ps.FbMask.g = fbmask_g;
			m_conf.cb_ps.FbMask.b = fbmask_b;
			m_conf.cb_ps.FbMask.a = fbmask_a;

			// No overlap with a texture shuffle, so use one barrier.
			m_conf.require_one_barrier = true;
			GL_INS("HW: FBMASK SW emulated fbmask=%x on tex shuffle", fbmask);
		}
		else
		{
			m_conf.ps.fbmask = 0;
		}

		// Set dirty alpha on target, but only if we're actually writing to it.
		rt->m_valid_alpha_low |= m_conf.colormask.wa;
		rt->m_valid_alpha_high |= m_conf.colormask.wa;

		// Once we draw the shuffle, no more buffering.
		m_split_texture_shuffle_pages = 0;
		m_split_texture_shuffle_pages_high = 0;
		m_split_texture_shuffle_start_FBP = 0;
		m_split_texture_shuffle_start_TBP = 0;

		// Get rid of any clamps, we're basically overriding this.
		if (m_cached_ctx.CLAMP.WMS > CLAMP_CLAMP)
			m_cached_ctx.CLAMP.WMS = m_cached_ctx.CLAMP.WMS == CLAMP_REGION_CLAMP ? CLAMP_CLAMP : CLAMP_REPEAT;
		if (m_cached_ctx.CLAMP.WMT > CLAMP_CLAMP)
			m_cached_ctx.CLAMP.WMT = m_cached_ctx.CLAMP.WMT == CLAMP_REGION_CLAMP ? CLAMP_CLAMP : CLAMP_REPEAT;

		m_primitive_covers_without_gaps = rt->m_valid.rintersect(m_r).eq(rt->m_valid) ? NoGapsType::FullCover : NoGapsType::GapsFound;
	}
	else
	{
		m_conf.ps.dst_fmt = GSLocalMemory::m_psm[m_cached_ctx.FRAME.PSM].fmt;

		// Don't allow only unused bits on 16bit format to enable fbmask,
		// let's set the mask to 0 in such cases.
		int fbmask = static_cast<int>(m_cached_ctx.FRAME.FBMSK);
		const int fbmask_r = GSLocalMemory::m_psm[m_cached_ctx.FRAME.PSM].fmsk;
		fbmask &= fbmask_r;
		const GSVector4i fbmask_v = GSVector4i::load(fbmask);
		const GSVector4i fbmask_vr = GSVector4i::load(fbmask_r);
		const int ff_fbmask = fbmask_v.eq8(fbmask_vr).mask();
		const int zero_fbmask = fbmask_v.eq8(GSVector4i::zero()).mask();

		m_conf.colormask.wrgba = ~ff_fbmask; // Enable channel if at least 1 bit is 0

		m_conf.ps.fbmask = enable_fbmask_emulation && (~ff_fbmask & ~zero_fbmask & 0xF);

		if (m_conf.ps.fbmask)
		{
			m_conf.cb_ps.FbMask = fbmask_v.u8to32();
			// Only alpha is special here, I think we can take a very unsafe shortcut
			// Alpha isn't blended on the GS but directly copyied into the RT.
			//
			// Behavior is clearly undefined however there is a high probability that
			// it will work. Masked bit will be constant and normally the same everywhere
			// RT/FS output/Cached value.
			//
			// Just to be sure let's add a new safe hack for unsafe access :)
			//
			// Here the GL spec quote to emphasize the unexpected behavior.
			/*
			   - If a texel has been written, then in order to safely read the result
			   a texel fetch must be in a subsequent Draw separated by the command

			   void TextureBarrier(void);

			   TextureBarrier() will guarantee that writes have completed and caches
			   have been invalidated before subsequent Draws are executed.
			 */
			// No blending so hit unsafe path.
			if (!PRIM->ABE || !(~ff_fbmask & ~zero_fbmask & 0x7) || !features.feedback_loops())
			{
				GL_INS("HW: FBMASK Unsafe SW emulated fb_mask:%x on %d bits format", m_cached_ctx.FRAME.FBMSK,
					(m_conf.ps.dst_fmt == GSLocalMemory::PSM_FMT_16) ? 16 : 32);
				m_conf.require_one_barrier = true;
			}
			else
			{
				// The safe and accurate path (but slow)
				GL_INS("HW: FBMASK SW emulated fb_mask:%x on %d bits format", m_cached_ctx.FRAME.FBMSK,
					(m_conf.ps.dst_fmt == GSLocalMemory::PSM_FMT_16) ? 16 : 32);
				m_conf.require_full_barrier = true;
			}
		}
	}
}

bool GSRendererHW::TestChannelShuffle(GSTextureCache::Target* src)
{
	// We have to do the second test early here, because it might be a different source.
	const bool shuffle = m_channel_shuffle || IsPossibleChannelShuffle();

	// This is a little redundant since it'll get called twice, but the only way to stop us wasting time on copies.
	m_channel_shuffle = (shuffle && EmulateChannelShuffle(src, true)) != 0;
	return m_channel_shuffle;
}

__ri u32 GSRendererHW::EmulateChannelShuffle(GSTextureCache::Target* src, bool test_only, GSTextureCache::Target* rt)
{
	if (src && src->m_texture->IsDepthLike() && !src->m_32_bits_fmt)
	{
		// So far 2 games hit this code path. Urban Chaos and Tales of Abyss
		// UC: will copy depth to green channel
		// ToA: will copy depth to alpha channel
		if ((m_cached_ctx.FRAME.FBMSK & 0x00FF0000) == 0x00FF0000)
		{
			// Green channel is masked
			GL_INS("HW: HLE Shuffle Tales Of Abyss");
			if (test_only)
				return ChannelFetch_RGB;

			m_conf.ps.tales_of_abyss_hle = 1;
		}
		else
		{
			GL_INS("HW: HLE Shuffle Urban Chaos");
			if (test_only)
				return ChannelFetch_RGB;

			m_conf.ps.urban_chaos_hle = 1;
		}
	}
	else if (m_cached_ctx.CLAMP.WMS == 3 && ((m_cached_ctx.CLAMP.MAXU & 0x8) == 8))
	{
		const ChannelFetch channel_select = ((m_cached_ctx.CLAMP.WMT != 3 && (m_vertex->buff[m_index->buff[0]].V & 0x20) == 0) || (m_cached_ctx.CLAMP.WMT == 3 && ((m_cached_ctx.CLAMP.MAXV & 0x2) == 0))) ? ChannelFetch_BLUE : ChannelFetch_ALPHA;

		// MGS3/Kill Zone
		if (test_only)
			return channel_select;

		GL_INS("HW: %s channel", (channel_select == ChannelFetch_BLUE) ? "blue" : "alpha");

		m_conf.ps.channel = channel_select;
	}
	else if (m_cached_ctx.CLAMP.WMS == 3 && ((m_cached_ctx.CLAMP.MINU & 0x8) == 0))
	{
		// Read either Red or Green. Let's check the V coordinate. 0-1 is likely top so
		// red. 2-3 is likely bottom so green (actually depends on texture base pointer offset)
		const bool green = (m_cached_ctx.CLAMP.WMT == 3 && ((m_cached_ctx.CLAMP.MAXV & 0x2) == 2)) || (PRIM->FST && (m_vertex->buff[0].V & 32));
		if (green && (m_cached_ctx.FRAME.FBMSK & 0x00FFFFFF) == 0x00FFFFFF)
		{
			// Typically used in Terminator 3
			const int blue_mask = m_cached_ctx.FRAME.FBMSK >> 24;
			int blue_shift = -1;

			// Note: potentially we could also check the value of the clut
			switch (blue_mask)
			{
				case 0xFF: pxAssert(0);      break;
				case 0xFE: blue_shift = 1; break;
				case 0xFC: blue_shift = 2; break;
				case 0xF8: blue_shift = 3; break;
				case 0xF0: blue_shift = 4; break;
				case 0xE0: blue_shift = 5; break;
				case 0xC0: blue_shift = 6; break;
				case 0x80: blue_shift = 7; break;
				default:                   break;
			}

			if (blue_shift >= 0)
			{
				const int green_mask = ~blue_mask & 0xFF;
				const int green_shift = 8 - blue_shift;

				GL_INS("HW: Green/Blue channel (%d, %d)", blue_shift, green_shift);
				if (test_only)
					return ChannelFetch_GXBY;

				m_conf.cb_ps.ChannelShuffle = GSVector4i(blue_mask, blue_shift, green_mask, green_shift);
				m_conf.ps.channel = ChannelFetch_GXBY;
				m_cached_ctx.FRAME.FBMSK = 0x00FFFFFF;
			}
			else
			{
				GL_INS("HW: Green channel (wrong mask) (fbmask %x)", blue_mask);
				if (test_only)
					return ChannelFetch_GREEN;

				m_conf.ps.channel = ChannelFetch_GREEN;
			}
		}
		else if (green)
		{
			GL_INS("HW: Green channel");
			if (test_only)
				return ChannelFetch_GREEN;

			m_conf.ps.channel = ChannelFetch_GREEN;
		}
		else
		{
			// Pop
			GL_INS("HW: Red channel");
			if (test_only)
				return ChannelFetch_RED;

			m_conf.ps.channel = ChannelFetch_RED;
		}
	}
	else
	{
		// We can use the minimum UV to work out which channel it's grabbing.
		// Used by Ape Escape 2, Everybody's Tennis/Golf, Okage, and Valkyrie Profile 2.
		// Page align test to limit false detections (there is a few).
		GSVector4i min_uv = GSVector4i(m_vt.m_min.t.upld(GSVector4::zero()));
		ChannelFetch channel = ChannelFetch_NONE;
		const GSLocalMemory::psm_t& t_psm = GSLocalMemory::m_psm[m_cached_ctx.TEX0.PSM];
		const GSLocalMemory::psm_t& f_psm = GSLocalMemory::m_psm[m_cached_ctx.FRAME.PSM];
		GSVector4i block_offset = GSVector4i(min_uv.x / t_psm.bs.x, min_uv.y / t_psm.bs.y).xyxy();
		GSVector4i m_r_block_offset = GSVector4i((m_r.x & (f_psm.pgs.x - 1)) / f_psm.bs.x, (m_r.y & (f_psm.pgs.y - 1)) / f_psm.bs.y);

		// Adjust it back to the page boundary
		min_uv.x -= block_offset.x * t_psm.bs.x;
		min_uv.y -= block_offset.y * t_psm.bs.y;
		// Mask the channel.
		min_uv.y &= 2;
		min_uv.x &= 8;
		//if (/*GSLocalMemory::IsPageAligned(src->m_TEX0.PSM, m_r) &&*/
		//	block_offset.eq(m_r_block_offset))
		{
			if (min_uv.eq(GSVector4i::cxpr(0, 0, 0, 0)))
				channel = ChannelFetch_RED;
			else if (min_uv.eq(GSVector4i::cxpr(0, 2, 0, 0)))
				channel = ChannelFetch_GREEN;
			else if (min_uv.eq(GSVector4i::cxpr(8, 0, 0, 0)))
				channel = ChannelFetch_BLUE;
			else if (min_uv.eq(GSVector4i::cxpr(8, 2, 0, 0)))
				channel = ChannelFetch_ALPHA;
		}

		if (channel != ChannelFetch_NONE)
		{
#ifdef ENABLE_OGL_DEBUG
			static constexpr const char* channel_names[] = { "Red", "Green", "Blue", "Alpha" };
			GL_INS("HW: %s channel from min UV: r={%d,%d=>%d,%d} min uv = %d,%d", channel_names[static_cast<u32>(channel - 1)],
				m_r.x, m_r.y, m_r.z, m_r.w, min_uv.x, min_uv.y);
#endif

			if (test_only)
				return channel;

			m_conf.ps.channel = channel;
		}
		else
		{
			GL_INS("HW: Channel not supported r={%d,%d=>%d,%d} min uv = %d,%d",
				m_r.x, m_r.y, m_r.z, m_r.w, min_uv.x, min_uv.y);

			if (test_only)
				return ChannelFetch_NONE;

			m_channel_shuffle = false;
			return false;
		}
	}

	pxAssert(m_channel_shuffle);

	// Effect is really a channel shuffle effect so let's cheat a little
	m_conf.tex = src->m_texture;

	// Replace current draw with a fullscreen sprite
	//
	// Performance GPU note: it could be wise to reduce the size to
	// the rendered size of the framebuffer

	const GSLocalMemory::psm_t frame_psm = GSLocalMemory::m_psm[m_context->FRAME.PSM];
	m_full_screen_shuffle = (m_r.height() > frame_psm.pgs.y) || (m_r.width() > frame_psm.pgs.x) || GSConfig.UserHacks_TextureInsideRt == GSTextureInRtMode::Disabled;
	m_channel_shuffle_src_valid = src->m_valid;
	if (GSConfig.UserHacks_TextureInsideRt == GSTextureInRtMode::Disabled || ((src->m_TEX0.TBW == rt->m_TEX0.TBW) && (!m_in_target_draw && IsPageCopy())) || m_conf.ps.urban_chaos_hle || m_conf.ps.tales_of_abyss_hle)
	{
		GSVertex* s = &m_vertex->buff[0];
		s[0].XYZ.X = static_cast<u16>(m_context->XYOFFSET.OFX + 0);
		s[1].XYZ.X = static_cast<u16>(m_context->XYOFFSET.OFX + 16384);
		s[0].XYZ.Y = static_cast<u16>(m_context->XYOFFSET.OFY + 0);
		s[1].XYZ.Y = static_cast<u16>(m_context->XYOFFSET.OFY + 16384);

		s[0].U = 0;
		s[1].U = 16384;
		s[0].V = 0;
		s[1].V = 16384;

		m_r = GSVector4i(0, 0, 1024, 1024);
		// We need to count the pages that get shuffled to, some games (like Hitman Blood Money dialogue blur effects) only do half the screen.
		if (!m_full_screen_shuffle && !m_conf.ps.urban_chaos_hle && !m_conf.ps.tales_of_abyss_hle && src)
		{
			// We've probably gotten a fake number, so just reset it, it'll be updated again later.
			if (rt->m_last_draw >= s_n)
				rt->ResizeValidity(GSVector4i::zero());

			m_channel_shuffle_width = src->m_TEX0.TBW;
		}

		m_channel_shuffle_finish = false;

		m_vertex->head = m_vertex->tail = m_vertex->next = 2;
		m_index->tail = 2;
	}
	else
	{
		const u32 frame_page_offset = std::max(static_cast<int>(((m_r.x / frame_psm.pgs.x) + (m_r.y / frame_psm.pgs.y) * rt->m_TEX0.TBW)), 0);
		m_r = GSVector4i(m_r.x & ~(frame_psm.pgs.x - 1), m_r.y & ~(frame_psm.pgs.y - 1), (m_r.z + (frame_psm.pgs.x - 1)) & ~(frame_psm.pgs.x - 1), (m_r.w + (frame_psm.pgs.y - 1)) & ~(frame_psm.pgs.y - 1));

		// This is for offsetting the texture, however if the texture has a region clamp, we don't want to move it.
		// A good two test games for this is Ghost in the Shell (no region clamp) and Tekken 5 (offset clamp on shadows)
		if (rt && rt->m_TEX0.TBP0 == m_cached_ctx.FRAME.Block())
		{
			const bool req_offset = (m_cached_ctx.CLAMP.WMS != 3 || (m_cached_ctx.CLAMP.MAXU & ~0xF) == 0) &&
			                        (m_cached_ctx.CLAMP.WMT != 3 || (m_cached_ctx.CLAMP.MAXV & ~0x3) == 0);
			//DevCon.Warning("HW: Draw %lld offset %d", s_n, frame_page_offset);
			// Offset the frame but clear the draw offset
			if (req_offset)
				m_cached_ctx.FRAME.FBP += frame_page_offset;
		}

		m_in_target_draw |= frame_page_offset > 0;

		if (!(m_index->tail <= 64 && !IsPageCopy() && m_cached_ctx.CLAMP.WMT == 3))
		{
			GSVertex* s = &m_vertex->buff[0];
			s[0].XYZ.X = static_cast<u16>(m_context->XYOFFSET.OFX + (m_r.x << 4));
			s[1].XYZ.X = static_cast<u16>(m_context->XYOFFSET.OFX + (m_r.z << 4));
			s[0].XYZ.Y = static_cast<u16>(m_context->XYOFFSET.OFY + (m_r.y << 4));
			s[1].XYZ.Y = static_cast<u16>(m_context->XYOFFSET.OFY + (m_r.w << 4));

			s[0].U = m_r.x << 4;
			s[1].U = m_r.z << 4;
			s[0].V = m_r.y << 4;
			s[1].V = m_r.w << 4;
			m_vertex->head = m_vertex->tail = m_vertex->next = 2;
			m_index->tail = 2;
		}

		// If we're doing per page copying, then set the valid 1 frame ahead if we're continuing, as this will save the target lookup making a new target for the new row.
		const u32 frame_offset = m_cached_ctx.FRAME.Block() + (IsPageCopy() ? 0x20 : 0);
		GSVector4i new_valid = rt->m_valid;
		int offset_height = static_cast<int>((((frame_offset - rt->m_TEX0.TBP0) >> 5) / rt->m_TEX0.TBW) * frame_psm.pgs.y) + frame_psm.pgs.y;

		const int get_next_ctx = (m_state_flush_reason == CONTEXTCHANGE) ? m_env.PRIM.CTXT : m_backed_up_ctx;
		const GSDrawingContext& next_ctx = m_env.CTXT[get_next_ctx];
		const u32 safe_TBW = std::max(rt->m_TEX0.TBW, 1U);
		// This is an annoying case where the draw is offset to draw on the right hand side of a texture (Hitman Blood Money pause screen).
		if (m_state_flush_reason == GSFlushReason::CONTEXTCHANGE && !IsPageCopy() && NextDrawMatchesShuffle() && next_ctx.FRAME.FBP > m_cached_ctx.FRAME.FBP && (next_ctx.FRAME.FBP < (m_cached_ctx.FRAME.FBP + safe_TBW)) &&
			(next_ctx.FRAME.FBP - m_cached_ctx.FRAME.FBP) < safe_TBW && (next_ctx.FRAME.FBP % safe_TBW) != ((m_cached_ctx.FRAME.FBP % safe_TBW) + 1))
		{
			offset_height += frame_psm.pgs.y;
		}

		new_valid.w = std::max(new_valid.w, offset_height);
		rt->UpdateValidity(new_valid, true);

		m_channel_shuffle_finish = true;
	}


	m_primitive_covers_without_gaps = NoGapsType::FullCover;
	m_conf.cb_ps.ChannelShuffleOffset = GSVector2(0, 0);

	return true;
}

void GSRendererHW::EmulateBlending(int rt_alpha_min, int rt_alpha_max, DATEOptions& date_options,
	GSTextureCache::Target* rt, bool can_scale_rt_alpha, bool& new_rt_alpha_scale)
{
	const GIFRegALPHA& ALPHA = m_context->ALPHA;
	{
		// PABE: Check condition early as an optimization, no blending when As < 128.
		// For Cs*As + Cd*(1 - As) if As is 128 then blending can be disabled as well.
		const bool PABE_skip = m_draw_env->PABE.PABE &&
			((GetAlphaMinMax().max < 128) || (GetAlphaMinMax().max == 128 && ALPHA.A == 0 && ALPHA.B == 1 && ALPHA.C == 0 && ALPHA.D == 1));

		// No blending or coverage anti-aliasing so early exit
		if (PABE_skip || !(NeedsBlending() || IsCoverageAlpha()))
		{
			m_conf.blend = {};

			// TODO: Find games that may benefit from adding full coverage on RTA Scale when we're overwriting the whole target.

			return;
		}
	}

	// Compute the blending equation to detect special case
	const GSDevice::FeatureSupport features(g_gs_device->Features());
	const GIFRegCOLCLAMP& COLCLAMP = m_draw_env->COLCLAMP;
	// AFIX: Afix factor.
	u8 AFIX = ALPHA.FIX;

	// Set blending to shader bits
	m_conf.ps.blend_a = ALPHA.A;
	m_conf.ps.blend_b = ALPHA.B;
	m_conf.ps.blend_c = ALPHA.C;
	m_conf.ps.blend_d = ALPHA.D;

#ifdef ENABLE_OGL_DEBUG
	static constexpr const char* col[3] = {"Cs", "Cd", "0"};
	static constexpr const char* alpha[3] = {"As", "Ad", "Af"};
	GL_INS("HW: EmulateBlending(): (%s - %s) * %s + %s", col[ALPHA.A], col[ALPHA.B], alpha[ALPHA.C], col[ALPHA.D]);
	GL_INS("HW: Draw AlphaMinMax: %d-%d, RT AlphaMinMax: %d-%d, AFIX: %u", GetAlphaMinMax().min, GetAlphaMinMax().max, rt_alpha_min, rt_alpha_max, AFIX);
#endif

	// If the colour is modulated to zero or we're not using a texture and the color is zero, we can replace any Cs with 0
	if ((!PRIM->TME || m_cached_ctx.TEX0.TFX != TFX_DECAL) && (!PRIM->FGE || m_draw_env->FOGCOL.U32[0] == 0) &&
		((m_vt.m_max.c == GSVector4i::zero()).mask() & 0xfff) == 0xfff)
	{
		// If using modulate or is HIGHLIGHT by the vertex alpha is zero, we should be safe to kill it.
		if (!PRIM->TME || m_cached_ctx.TEX0.TFX == TFX_MODULATE || m_vt.m_max.c.a == 0)
		{
			if (m_conf.ps.blend_a == 0)
				m_conf.ps.blend_a = 2;

			if (m_conf.ps.blend_b == 0)
				m_conf.ps.blend_b = 2;

			if (m_conf.ps.blend_d == 0)
				m_conf.ps.blend_d = 2;
		}
	}
	if (m_conf.ps.blend_c == 1)
	{
		// When both rt alpha min and max are equal replace Ad with Af, easier to manage.
		if (rt_alpha_min == rt_alpha_max)
		{
			AFIX = rt_alpha_min;
			m_conf.ps.blend_c = 2;
		}
		// 24 bits doesn't have an alpha channel so use 128 (1.0f) fix factor as equivalent.
		else if (m_conf.ps.dst_fmt == GSLocalMemory::PSM_FMT_24)
		{
			AFIX = 128;
			m_conf.ps.blend_c = 2;
		}
	}
	else if (m_conf.ps.blend_c == 0 && GetAlphaMinMax().min == GetAlphaMinMax().max)
	{
		AFIX = GetAlphaMinMax().max;
		m_conf.ps.blend_c = 2;
	}

	// Get alpha value
	const bool alpha_c0_eq_zero = (m_conf.ps.blend_c == 0 && GetAlphaMinMax().max == 0);
	const bool alpha_c0_eq_one = (m_conf.ps.blend_c == 0 && (GetAlphaMinMax().min == 128) && (GetAlphaMinMax().max == 128));
	const bool alpha_c0_high_min_one = (m_conf.ps.blend_c == 0 && GetAlphaMinMax().min > 128);
	const bool alpha_c0_high_max_one = (m_conf.ps.blend_c == 0 && GetAlphaMinMax().max > 128);
	const bool alpha_c0_eq_less_max_one = (m_conf.ps.blend_c == 0 && GetAlphaMinMax().max <= 128);
	const bool alpha_c1_high_min_one = (m_conf.ps.blend_c == 1 && rt_alpha_min > 128);
	const bool alpha_c1_high_max_one = (m_conf.ps.blend_c == 1 && rt_alpha_max > 128);
	const bool alpha_c1_eq_less_max_one = (m_conf.ps.blend_c == 1 && rt_alpha_max <= 128);
	bool alpha_c1_high_no_rta_correct = m_conf.ps.blend_c == 1 && !(new_rt_alpha_scale || can_scale_rt_alpha);
	const bool alpha_c2_eq_zero = (m_conf.ps.blend_c == 2 && AFIX == 0u);
	const bool alpha_c2_eq_one = (m_conf.ps.blend_c == 2 && AFIX == 128u);
	const bool alpha_c2_eq_less_one = (m_conf.ps.blend_c == 2 && AFIX <= 128u);
	const bool alpha_c2_high_one = (m_conf.ps.blend_c == 2 && AFIX > 128u);
	const bool alpha_eq_one = alpha_c0_eq_one || alpha_c2_eq_one;
	const bool alpha_high_one = alpha_c0_high_min_one || alpha_c2_high_one;
	const bool alpha_eq_less_one = alpha_c0_eq_less_max_one || alpha_c2_eq_less_one;

	// Optimize blending equations, must be done before index calculation
	if ((m_conf.ps.blend_a == m_conf.ps.blend_b) || ((m_conf.ps.blend_b == m_conf.ps.blend_d) && alpha_eq_one))
	{
		// Condition 1:
		// A == B
		// (A - B) * C, result will be 0.0f so set A B to Cs, C to As
		// Condition 2:
		// B == D
		// Swap D with A
		// A == B
		// (A - B) * C, result will be 0.0f so set A B to Cs, C to As
		if (m_conf.ps.blend_a != m_conf.ps.blend_b)
			m_conf.ps.blend_d = m_conf.ps.blend_a;
		m_conf.ps.blend_a = 0;
		m_conf.ps.blend_b = 0;
		m_conf.ps.blend_c = 0;
	}
	else if (alpha_c0_eq_zero || alpha_c2_eq_zero)
	{
		// C == 0.0f
		// (A - B) * C, result will be 0.0f so set A B to Cs
		m_conf.ps.blend_a = 0;
		m_conf.ps.blend_b = 0;
	}
	else if (COLCLAMP.CLAMP && m_conf.ps.blend_a == 2
		&& (m_conf.ps.blend_d == 2 || (m_conf.ps.blend_b == m_conf.ps.blend_d && (alpha_high_one || alpha_c1_high_min_one))))
	{
		// CLAMP 1, negative result will be clamped to 0.
		// Condition 1:
		// (0  - Cs)*Alpha +  0, (0  - Cd)*Alpha +  0
		// Condition 2:
		// Alpha is either As or F higher than 1.0f
		// (0  - Cd)*Alpha  + Cd, (0  - Cs)*F  + Cs
		// Results will be 0.0f, make sure D is set to 2.
		m_conf.ps.blend_a = 0;
		m_conf.ps.blend_b = 0;
		m_conf.ps.blend_c = 0;
		m_conf.ps.blend_d = 2;
	}

	// Save in case needed for ROV setup.
	m_optimized_blend.A = m_conf.ps.blend_a;
	m_optimized_blend.B = m_conf.ps.blend_b;
	m_optimized_blend.C = m_conf.ps.blend_c;
	m_optimized_blend.D = m_conf.ps.blend_d;
	m_optimized_blend.FIX = AFIX;

	// TODO: blend_ad_alpha_masked, as well as other blend cases can be optimized on dx11/dx12/gl to use
	// blend multipass more which might be faster, vk likely won't benefit as barriers are already fast.

	// Ad cases, alpha write is masked, one barrier is enough, for d3d11 read the fb
	// Replace Ad with As, blend flags will be used from As since we are chaging the blend_index value.
	// Must be done before index calculation, after blending equation optimizations
	const bool blend_ad = m_conf.ps.blend_c == 1;
	bool blend_ad_alpha_masked = blend_ad && !m_conf.colormask.wa;
	const bool is_basic_blend = GSConfig.AccurateBlendingUnit != AccBlendLevel::Minimum;
	if (blend_ad_alpha_masked && ((is_basic_blend || (COLCLAMP.CLAMP == 0) || m_conf.require_one_barrier)))
	{
		// Swap Ad with As for hw blend.
		m_conf.ps.a_masked = 1;
		m_conf.ps.blend_c = 0;
		m_conf.require_one_barrier |= true;
	}
	else
		blend_ad_alpha_masked = false;

	const u8 blend_index = static_cast<u8>(((m_conf.ps.blend_a * 3 + m_conf.ps.blend_b) * 3 + m_conf.ps.blend_c) * 3 + m_conf.ps.blend_d);
	HWBlend blend = GSDevice::GetBlend(blend_index);
	const int blend_flag = blend.flags;

	// Re set alpha, it was modified, must be done after index calculation
	if (blend_ad_alpha_masked)
		m_conf.ps.blend_c = ALPHA.C;

	// HW blend can handle Cd output.
	bool color_dest_blend = !!(blend_flag & BLEND_CD);

	// Per pixel alpha blending.
	const bool PABE = m_draw_env->PABE.PABE && GetAlphaMinMax().min < 128;

	// HW blend can handle it, no need for sw or hw colclip, Cd*Alpha or Cd*(1 - Alpha) where Alpha <= 128.
	bool color_dest_blend2 = !PABE && ((m_conf.ps.blend_a == 1 && m_conf.ps.blend_b == 2 && m_conf.ps.blend_d == 2) || (m_conf.ps.blend_a == 2 && m_conf.ps.blend_b == 1 && m_conf.ps.blend_d == 1)) &&
		(alpha_eq_less_one || (alpha_c1_eq_less_max_one && new_rt_alpha_scale));
	// HW blend can handle it, no need for sw or hw colclip, Cs*Alpha + Cd*(1 - Alpha) or Cd*Alpha + Cs*(1 - Alpha) where Alpha <= 128.
	bool blend_zero_to_one_range = !PABE && ((m_conf.ps.blend_a == 0 && m_conf.ps.blend_b == 1 && m_conf.ps.blend_d == 1) || (blend_flag & BLEND_MIX3)) &&
		(alpha_eq_less_one || (alpha_c1_eq_less_max_one && new_rt_alpha_scale));

	// Do the multiplication in shader for blending accumulation: Cs*As + Cd or Cs*Af + Cd
	bool accumulation_blend = !!(blend_flag & BLEND_ACCU);
	// If alpha == 1.0, almost everything is an accumulation blend!
	// Ones that use (1 + Alpha) can't guarante the mixed sw+hw blending this enables will give an identical result to sw due to clamping
	// But enable for everything else that involves dst color
	if (alpha_eq_one && (m_conf.ps.blend_a != m_conf.ps.blend_d) && blend.dst != GSDevice::CONST_ZERO)
		accumulation_blend = true;

	// Blending doesn't require barrier, or sampling of the rt
	const bool blend_non_recursive = !!(blend_flag & BLEND_NO_REC);

	// BLEND MIX selection, use a mix of hw/sw blending
	const bool blend_mix1 = !!(blend_flag & BLEND_MIX1) && !(m_conf.ps.blend_b == m_conf.ps.blend_d && alpha_high_one);
	const bool blend_mix2 = !!(blend_flag & BLEND_MIX2);
	const bool blend_mix3 = !!(blend_flag & BLEND_MIX3);
	bool blend_mix = (blend_mix1 || blend_mix2 || blend_mix3) && COLCLAMP.CLAMP;

	// Primitives don't overlap.
	const bool no_prim_overlap = (m_prim_overlap == PRIM_OVERLAP_NO);

	// HW blend can be done in multiple passes when there's no overlap.
	// Blend multi pass is only useful when texture barriers aren't supported.
	// Speed wise Texture barriers > blend multi pass > texture copies.
	const bool blend_multi_pass_support = !features.texture_barrier && no_prim_overlap && is_basic_blend && COLCLAMP.CLAMP;
	const bool bmix1_multi_pass1 = blend_multi_pass_support && blend_mix1 && (alpha_c0_high_max_one || alpha_c2_high_one) && m_conf.ps.blend_d == 2;
	const bool bmix1_multi_pass2 = blend_multi_pass_support && (blend_flag & BLEND_MIX1) && m_conf.ps.blend_b == m_conf.ps.blend_d && !m_conf.ps.dither && alpha_high_one;
	const bool bmix3_multi_pass = blend_multi_pass_support && blend_mix3 && !m_conf.ps.dither && alpha_high_one;
	// We don't want to enable blend mix if we are doing a multi pass, it's useless.
	blend_mix &= !(bmix1_multi_pass1 || bmix1_multi_pass2 || bmix3_multi_pass);

	const bool one_barrier = m_conf.require_one_barrier || blend_ad_alpha_masked;
	// Condition 1: Require full sw blend for full barrier.
	// Condition 2: One barrier is already enabled, prims don't overlap or is a channel shuffle so let's use sw blend instead.
	// Condition 3: A texture shuffle is unlikely to overlap, so we can prefer full sw blend.
	// Condition 4: If it's tex in fb draw and there's no overlap prefer sw blend, fb is already being read.
	const bool prefer_sw_blend = (features.feedback_loops() && m_conf.require_full_barrier) || (m_conf.require_one_barrier && (no_prim_overlap || m_channel_shuffle)) || m_conf.ps.shuffle || (no_prim_overlap && (m_conf.tex == m_conf.rt));
	const bool free_blend = blend_non_recursive // Free sw blending, doesn't require barriers or reading fb
	                        || accumulation_blend; // Mix of hw/sw blending

	// Warning no break on purpose
	// Note: the [[fallthrough]] attribute tell compilers not to complain about not having breaks.
	bool sw_blending = false;
	// Try to lower sw blend on dx11, try to use blend multipass if possible on basic blend.
	const bool blend_multipass_group = blend_multi_pass_support && !features.texture_barrier &&
		(bmix1_multi_pass1 || bmix1_multi_pass2 || bmix3_multi_pass || (blend_flag & (BLEND_HW3 | BLEND_HW4 | BLEND_HW5 | BLEND_HW6 | BLEND_HW7 | BLEND_HW8 | BLEND_HW9)));

	const bool barriers_supported = features.feedback_loops();
	const bool blend_requires_barrier =
		// We don't want the cases to be enabled if barriers aren't supported so limit it to no overlap.
		(no_prim_overlap || barriers_supported)
		// Impossible blending.
		&& ((blend_flag & BLEND_A_MAX)
		// Blend can be done in a single draw, and we already need a barrier.
		// On fbfetch, one barrier is like full barrier.
		|| (one_barrier && (no_prim_overlap || features.framebuffer_fetch))
		// Blending with alpha > 1 will be wrong, except BLEND_HW2.
		|| (!(blend_flag & BLEND_HW2) && !blend_multipass_group && (alpha_c2_high_one || alpha_c0_high_max_one) && no_prim_overlap)
		// Ad blends are completely wrong without sw blend (Ad is 0.5 not 1 for 128). We can spare a barrier for it.
		|| (blend_ad && !blend_multipass_group && no_prim_overlap && !new_rt_alpha_scale));

	switch (GSConfig.AccurateBlendingUnit)
	{
		case AccBlendLevel::Maximum:
			sw_blending |= true;
			accumulation_blend &= !barriers_supported || (GSLocalMemory::m_psm[m_cached_ctx.FRAME.PSM].bpp == 32);
			[[fallthrough]];
		case AccBlendLevel::Full:
			sw_blending |= m_conf.ps.blend_a != m_conf.ps.blend_b && alpha_c0_high_max_one;
			[[fallthrough]];
		case AccBlendLevel::High:
			sw_blending |= (alpha_c1_high_max_one || alpha_c1_high_no_rta_correct) || (m_conf.ps.blend_a != m_conf.ps.blend_b && alpha_c2_high_one);
			[[fallthrough]];
		case AccBlendLevel::Medium:
			// Initial idea was to enable accurate blending for sprite rendering to handle
			// correctly post-processing effect. Some games (ZoE) use tons of sprites as particles.
			// In order to keep it fast, let's limit it to smaller draw call.
			sw_blending |= barriers_supported && m_vt.m_primclass == GS_SPRITE_CLASS && ComputeDrawlistGetSize(rt->m_scale) < 100;
			// We don't want the cases to be enabled if barriers aren't supported so limit it to no overlap.
			sw_blending &= (no_prim_overlap || barriers_supported);
			[[fallthrough]];
		case AccBlendLevel::Basic:
		default:
			// Prefer sw blend if possible.
			color_dest_blend &= !m_conf.ps.dither;
			color_dest_blend2 &= !(prefer_sw_blend || m_conf.ps.dither);
			blend_zero_to_one_range &= !(prefer_sw_blend || m_conf.ps.dither);
			accumulation_blend &= !prefer_sw_blend;
			// Enable sw blending for barriers.
			sw_blending |= blend_requires_barrier || prefer_sw_blend;
			// Enable sw blending for free blending (non recursive, accumulation).
			sw_blending |= free_blend;
			// Do not run BLEND MIX if sw blending is already present, it's less accurate.
			blend_mix &= !sw_blending;
			sw_blending |= blend_mix;
			[[fallthrough]];
		case AccBlendLevel::Minimum:
			// Enable sw blending for non recursive mode.
			sw_blending |= blend_non_recursive;
			break;
	}

	const bool force_sw_blending =
		// If we have fbfetch, use software blending when we need the fb value for anything else.
		// This saves outputting the second color when it's not needed.
		(features.framebuffer_fetch && (one_barrier || m_conf.require_full_barrier)) ||

		// If we are doing depth feedback with a second RT we must use SW blending to avoid
		// mixing dual source blending with multiple render targets.
		(m_conf.ps.IsFeedbackLoopDepth() && !features.depth_feedback) ||
		
		// Force SW blending with barriers.
		GSConfig.UseDebugBlend;
	
	if (force_sw_blending)
	{
		sw_blending = true;
		color_dest_blend = false;
		accumulation_blend = false;
		blend_mix = false;
		color_dest_blend2 = false;
		blend_zero_to_one_range = false;
	}

	// Color clip
	if (COLCLAMP.CLAMP == 0)
	{
		bool has_colclip_texture = g_gs_device->GetColorClipTexture() != nullptr;

		// Don't know any game that resizes the RT mid colclip, but gotta be careful.
		if (has_colclip_texture)
		{
			GSTexture* colclip_texture = g_gs_device->GetColorClipTexture();

			if (colclip_texture->GetSize() != rt->m_texture->GetSize())
			{
				GL_CACHE("HW: Pre-Blend resolve of colclip due to size change! Address: %x", rt->m_TEX0.TBP0);
				const GSVector4 colclip_texture_dims = GSVector4(GSVector4i(colclip_texture->GetSize()).xyxy());
				g_gs_device->StretchRect(
					colclip_texture, GSVector4(m_conf.colclip_update_area) / colclip_texture_dims,
					rt->m_texture, GSVector4(m_conf.colclip_update_area),
					ShaderConvert::COLCLIP_RESOLVE, Nearest);

				g_gs_device->Recycle(colclip_texture);

				g_gs_device->SetColorClipTexture(nullptr);

				has_colclip_texture = false;
			}
		}

		const bool free_colclip = !has_colclip_texture && (features.framebuffer_fetch || no_prim_overlap || blend_non_recursive);
		if (color_dest_blend || color_dest_blend2 || blend_zero_to_one_range)
		{
			// No overflow, disable colclip.
			GL_INS("HW: COLCLIP mode DISABLED");
			sw_blending = false;
			m_conf.colclip_mode = (has_colclip_texture && !NextDrawColClip()) ? GSHWDrawConfig::ColClipMode::ResolveOnly : GSHWDrawConfig::ColClipMode::NoModify;
		}
		else if (free_colclip)
		{
			// The fastest algo that requires a single pass
			GL_INS("HW: COLCLIP Free mode ENABLED");
			m_conf.ps.colclip  = 1;
			sw_blending        = true;
			// Disable the colclip hw algo
			accumulation_blend = false;
			blend_mix          = false;
			m_conf.colclip_mode = (has_colclip_texture && !NextDrawColClip()) ? GSHWDrawConfig::ColClipMode::ResolveOnly : GSHWDrawConfig::ColClipMode::NoModify;
		}
		else if (accumulation_blend)
		{
			// A fast algo that requires 2 passes
			GL_INS("HW: COLCLIP ACCU HW mode ENABLED");
			m_conf.ps.colclip_hw = 1;
			sw_blending = true; // Enable sw blending for the colclip algo

			m_conf.colclip_mode = has_colclip_texture ? (NextDrawColClip() ? GSHWDrawConfig::ColClipMode::NoModify : GSHWDrawConfig::ColClipMode::ResolveOnly) : (NextDrawColClip() ? GSHWDrawConfig::ColClipMode::ConvertOnly : GSHWDrawConfig::ColClipMode::ConvertAndResolve);
		}
		else if (sw_blending)
		{
			// A slow algo that could requires several passes (barely used)
			GL_INS("HW: COLCLIP SW mode ENABLED");
			m_conf.ps.colclip = 1;
			m_conf.colclip_mode = (has_colclip_texture && !NextDrawColClip()) ? GSHWDrawConfig::ColClipMode::ResolveOnly : GSHWDrawConfig::ColClipMode::NoModify;
		}
		else
		{
			GL_INS("HW: COLCLIP HW mode ENABLED");
			m_conf.ps.colclip_hw = 1;
			m_conf.colclip_mode = has_colclip_texture ? (NextDrawColClip() ? GSHWDrawConfig::ColClipMode::NoModify : GSHWDrawConfig::ColClipMode::ResolveOnly) : (NextDrawColClip() ? GSHWDrawConfig::ColClipMode::ConvertOnly : GSHWDrawConfig::ColClipMode::ConvertAndResolve);
		}

		m_conf.colclip_frame = m_cached_ctx.FRAME;
	}

	// Per pixel alpha blending
	if (PABE)
	{
		// Breath of Fire Dragon Quarter, Strawberry Shortcake, Super Robot Wars, Cartoon Network Racing, Simple 2000 Series Vol.81, SOTC.

		// TODO: We can expand pabe hw to Cd*(1 - Alpha) where alpha is As or Af and replace the formula with Cs + 0 when As < 128,
		// but need to find test cases where it makes a difference,
		// C 12 Final Resistance triggers it but there's no difference and it's a psx game.
		if (sw_blending)
		{
			if (accumulation_blend && (blend.op != GSDevice::OP_REV_SUBTRACT))
			{
				// PABE accumulation blend:
				// Idea is to achieve final output Cs when As < 1, we do this with manipulating Cd using the src1 output.
				// This can't be done with reverse subtraction as we want Cd to be 0 when As < 1.
				// TODO: Blend mix is excluded as no games were found, otherwise it can be added.

				m_conf.ps.pabe = 1;
			}
			else if (features.feedback_loops())
			{
				// PABE sw blend:
				// Disable hw/sw mix and do pure sw blend with reading the framebuffer.
				color_dest_blend   = false;
				accumulation_blend = false;
				blend_mix          = false;
				m_conf.ps.pabe     = 1;

				// hw colclip mode should be disabled when doing sw blend, swap with sw colclip.
				if (m_conf.ps.colclip_hw)
				{
					const bool has_colclip_texture = g_gs_device->GetColorClipTexture() != nullptr;
					m_conf.ps.colclip_hw = 0;
					m_conf.ps.colclip = 1;
					m_conf.colclip_mode = has_colclip_texture ? GSHWDrawConfig::ColClipMode::EarlyResolve : GSHWDrawConfig::ColClipMode::NoModify;
				}
			}
			else
			{
				// PABE sw blend:
				m_conf.ps.pabe = !(accumulation_blend || blend_mix);
			}

			GL_INS("HW: PABE mode %s", m_conf.ps.pabe ? "ENABLED" : "DISABLED");
		}
	}

	if (color_dest_blend)
	{
		// Blend output will be Cd, disable hw/sw blending.
		m_conf.blend = {};
		m_conf.ps.blend_a = m_conf.ps.blend_b = m_conf.ps.blend_c = m_conf.ps.blend_d = 0;
		sw_blending = false; // DATE_PRIMID

		// Output is Cd, set rgb write to 0.
		m_conf.colormask.wrgba &= 0x8;

		// TODO: Find games that may benefit from adding full coverage on RTA Scale when we're overwriting the whole target,
		// then the rest of then conditions can be added.
		if (can_scale_rt_alpha && !new_rt_alpha_scale && m_conf.colormask.wa)
		{
			const bool afail_fb_only = m_cached_ctx.TEST.AFAIL == AFAIL_FB_ONLY;
			const bool full_cover = rt->m_valid.rintersect(m_r).eq(rt->m_valid) && m_primitive_covers_without_gaps == NoGapsType::FullCover &&
				!(date_options.enabled || !afail_fb_only || !IsDepthAlwaysPassing());

			// Restrict this to only when we're overwriting the whole target.
			new_rt_alpha_scale = full_cover;
		}

		return;
	}
	else if (sw_blending)
	{
		// Require the fix alpha vlaue
		if (m_conf.ps.blend_c == 2)
			m_conf.cb_ps.TA_MaxDepth_Af.a = static_cast<float>(AFIX) / 128.0f;

		if (accumulation_blend)
		{
			// Keep HW blending to do the addition/subtraction
			m_conf.blend = {true, GSDevice::CONST_ONE, GSDevice::CONST_ONE, blend.op, GSDevice::CONST_ONE, GSDevice::CONST_ZERO, false, 0};

			// Remove Cd from sw blend, it's handled in hw
			if (m_conf.ps.blend_a == 1)
				m_conf.ps.blend_a = 2;
			if (m_conf.ps.blend_b == 1)
				m_conf.ps.blend_b = 2;
			if (m_conf.ps.blend_d == 1)
				m_conf.ps.blend_d = 2;

			if (m_conf.ps.blend_a == 2)
			{
				// Accumulation blend is only available in (Cs - 0)*Something + Cd, or with alpha == 1
				pxAssert(m_conf.ps.blend_d == 2 || alpha_eq_one);
				// A bit of normalization
				m_conf.ps.blend_a = m_conf.ps.blend_d;
				m_conf.ps.blend_d = 2;
			}

			if (blend.op == GSDevice::OP_REV_SUBTRACT)
			{
				pxAssert(m_conf.ps.blend_a == 2);
				if (m_conf.ps.colclip_hw)
				{
					// HW colclip uses unorm, which is always positive
					// Have the shader do the inversion, then clip to remove the negative
					m_conf.blend.op = GSDevice::OP_ADD;
				}
				else
				{
					// The blend unit does a reverse subtraction so it means
					// the shader must output a positive value.
					// Replace 0 - Cs by Cs - 0
					m_conf.ps.blend_a = m_conf.ps.blend_b;
					m_conf.ps.blend_b = 2;
				}
			}
			else if (m_conf.ps.pabe)
			{
				m_conf.blend.dst_factor = GSDevice::SRC1_COLOR;
			}

			// Dual source output not needed (accumulation blend replaces it with ONE).
			m_conf.ps.no_color1 &= (m_conf.ps.pabe == 0);
		}
		else if (blend_mix)
		{
			// Disable dithering on blend mix if needed.
			if (m_conf.ps.dither)
			{
				// TODO: Either exclude BMIX1_ALPHA_HIGH_ONE case or allow alpha > 1.0 on dither adjust, case is currently disabled.
				const bool can_dither = (m_conf.ps.blend_a == 0 && m_conf.ps.blend_b == 1) || (m_conf.ps.blend_a == 1 && m_conf.ps.blend_b == 0);
				m_conf.ps.dither = can_dither;
				m_conf.ps.dither_adjust = can_dither;
			}

			if (blend_mix1)
			{
				if (m_conf.ps.blend_b == m_conf.ps.blend_d && (alpha_c0_high_min_one || alpha_c1_high_min_one || alpha_c2_high_one))
				{
					// Alpha is guaranteed to be > 128.
					// Replace Cs*Alpha + Cd*(1 - Alpha) with Cs*Alpha - Cd*(Alpha - 1).
					blend.dst = GSDevice::SRC1_COLOR;
					blend.op = GSDevice::OP_SUBTRACT;
					m_conf.ps.blend_hw = static_cast<u8>(HWBlendType::BMIX1_ALPHA_HIGH_ONE);
				}
				else if (m_conf.ps.blend_a == m_conf.ps.blend_d)
				{
					// Cd*(Alpha + 1) - Cs*Alpha will always be wrong.
					// Let's cheat a little and divide blended Cs by Alpha.
					// Result will still be wrong but closer to what we want.
					m_conf.ps.blend_hw = static_cast<u8>(HWBlendType::BMIX1_SRC_HALF);
				}

				m_conf.ps.blend_a = 0;
				m_conf.ps.blend_b = 2;
				m_conf.ps.blend_d = 2;
			}
			else if (blend_mix2)
			{
				// Allow to compensate when Cs*(Alpha + 1) overflows,
				// to compensate we change the alpha output value for Cd*Alpha.
				blend.dst = GSDevice::SRC1_COLOR;
				m_conf.ps.blend_hw = static_cast<u8>(HWBlendType::BMIX2_OVERFLOW);

				m_conf.ps.blend_a = 0;
				m_conf.ps.blend_b = 2;
				m_conf.ps.blend_d = 0;
			}
			else if (blend_mix3)
			{
				m_conf.ps.blend_a = 2;
				m_conf.ps.blend_b = 0;
				m_conf.ps.blend_d = 0;
			}

			// Elide DSB colour output if not used by dest or alpha test.
			m_conf.ps.no_color1 &= !GSDevice::IsDualSourceBlendFactor(blend.dst);

			// For mixed blend, the source blend is done in the shader (so we use CONST_ONE as a factor).
			m_conf.blend = {true, GSDevice::CONST_ONE, blend.dst, blend.op, GSDevice::CONST_ONE, GSDevice::CONST_ZERO, m_conf.ps.blend_c == 2, AFIX};
			m_conf.ps.blend_mix = (blend.op == GSDevice::OP_REV_SUBTRACT) ? 2 : 1;
		}
		else
		{
			// Disable HW blending
			m_conf.blend = {};

			// No need to set a_masked bit for blend_ad_alpha_masked case
			const bool blend_non_recursive_one_barrier = blend_non_recursive && blend_ad_alpha_masked;
			if (blend_non_recursive_one_barrier)
				m_conf.require_one_barrier |= true;
			else if (features.feedback_loops())
				m_conf.require_full_barrier |= !blend_non_recursive;
			else
				m_conf.require_one_barrier |= !blend_non_recursive;
		}
	}
	else
	{
		// No sw blending
		m_conf.ps.blend_a = 0;
		m_conf.ps.blend_b = 0;
		m_conf.ps.blend_d = 0;

		const bool rta_correction = can_scale_rt_alpha && !blend_ad_alpha_masked && m_conf.ps.blend_c == 1 && !(blend_flag & BLEND_A_MAX);
		if (rta_correction)
		{
			const bool afail_always_fb_alpha = m_cached_ctx.TEST.AFAIL == AFAIL_FB_ONLY || (m_cached_ctx.TEST.AFAIL == AFAIL_RGB_ONLY && GSLocalMemory::m_psm[m_cached_ctx.FRAME.PSM].trbpp != 32);
			const bool always_passing_alpha = !m_cached_ctx.TEST.ATE || afail_always_fb_alpha || (m_cached_ctx.TEST.ATE && m_cached_ctx.TEST.ATST == ATST_ALWAYS);
			const bool full_cover = rt->m_valid.rintersect(m_r).eq(rt->m_valid) && m_primitive_covers_without_gaps == NoGapsType::FullCover &&
				!(date_options.primid || date_options.barrier || !always_passing_alpha || !IsDepthAlwaysPassing());

			if (!full_cover)
			{
				rt->ScaleRTAlpha();
				m_conf.rt = rt->m_texture;
			}

			new_rt_alpha_scale = true;
			alpha_c1_high_no_rta_correct = false;

			m_conf.ps.rta_correction = rt->m_rt_alpha_scale;
		}

		if (blend_multi_pass_support)
		{
			const HWBlend blend_multi_pass = GSDevice::GetBlend(blend_index);
			if (bmix1_multi_pass1)
			{
				// Alpha = As or Af.
				// Cs*Alpha - Cd*Alpha, Cd*Alpha - Cs*Alpha.
				// Render pass 1: Do (Cd - Cs) or (Cs - Cd) on first pass.
				blend.src = GSDevice::CONST_ONE;
				blend.dst = GSDevice::CONST_ONE;
				// Render pass 2: Blend the result (Cd) from render pass 1 with alpha range of 0-2.
				m_conf.blend_multi_pass.enable = true;
				m_conf.blend_multi_pass.blend_hw = static_cast<u8>(HWBlendType::SRC_ALPHA_DST_FACTOR);
				m_conf.blend_multi_pass.blend = {true, GSDevice::DST_COLOR, (m_conf.ps.blend_c == 2) ? GSDevice::CONST_COLOR : GSDevice::SRC1_COLOR, GSDevice::OP_ADD, GSDevice::CONST_ONE, GSDevice::CONST_ZERO, m_conf.ps.blend_c == 2, AFIX};
			}
			else if (bmix1_multi_pass2)
			{
				// Alpha = As or Af.
				// Cs*Alpha + Cd*(1 - Alpha).
				// Render pass 1: Do the blend but halve the alpha, subtract instead of add since alpha is higher than 1.
				m_conf.ps.blend_hw = static_cast<u8>(HWBlendType::SRC_INV_DST_BLEND_HALF);
				blend.src = GSDevice::CONST_ONE;
				blend.dst = GSDevice::SRC1_COLOR;
				blend.op = GSDevice::OP_SUBTRACT;
				// Render pass 2: Take result (Cd) from render pass 1 and double it.
				m_conf.blend_multi_pass.enable = true;
				m_conf.blend_multi_pass.blend_hw = static_cast<u8>(HWBlendType::SRC_ONE_DST_FACTOR);
				m_conf.blend_multi_pass.blend = {true, GSDevice::DST_COLOR, GSDevice::CONST_ONE, blend_multi_pass.op, GSDevice::CONST_ONE, GSDevice::CONST_ZERO, false, 0};
			}
			else if (bmix3_multi_pass)
			{
				// Alpha = As or Af.
				// Cd*Alpha + Cs*(1 - Alpha).
				// Render pass 1: Do the blend but halve the alpha, subtract instead of add since alpha is higher than 1.
				m_conf.ps.blend_hw = static_cast<u8>(HWBlendType::INV_SRC_DST_BLEND_HALF);
				blend.src = GSDevice::CONST_ONE;
				blend.dst = GSDevice::SRC1_COLOR;
				blend.op = GSDevice::OP_REV_SUBTRACT;
				// Render pass 2: Take result (Cd) from render pass 1 and double it.
				m_conf.blend_multi_pass.enable = true;
				m_conf.blend_multi_pass.blend_hw = static_cast<u8>(HWBlendType::SRC_ONE_DST_FACTOR);
				m_conf.blend_multi_pass.blend = {true, GSDevice::DST_COLOR, GSDevice::CONST_ONE, blend_multi_pass.op, GSDevice::CONST_ONE, GSDevice::CONST_ZERO, false, 0};
			}
			else if ((alpha_c0_high_max_one || alpha_c1_high_no_rta_correct || alpha_c2_high_one) && (blend_flag & BLEND_HW1))
			{
				// Alpha = As, Ad or Af.
				// Cd*(1 + Alpha).
				// Render pass 1: Do Cd*(1 + Alpha) with a half result in the end.
				m_conf.ps.blend_hw = static_cast<u8>(HWBlendType::SRC_HALF_ONE_DST_FACTOR);
				blend.dst = (m_conf.ps.blend_c == 1) ? GSDevice::DST_ALPHA : GSDevice::SRC1_COLOR;
				// Render pass 2: Take result (Cd) from render pass 1 and double it.
				m_conf.blend_multi_pass.enable = true;
				m_conf.blend_multi_pass.blend_hw = static_cast<u8>(HWBlendType::SRC_ONE_DST_FACTOR);
				m_conf.blend_multi_pass.blend = {true, blend_multi_pass.src, GSDevice::CONST_ONE, blend_multi_pass.op, GSDevice::CONST_ONE, GSDevice::CONST_ZERO, false, 0};
			}
			else if (alpha_c1_high_no_rta_correct && (blend_flag & BLEND_HW3))
			{
				// Alpha = Ad.
				// Cs*Alpha, Cs*Alpha + Cd, Cd - Cs*Alpha.
				// Render pass 1: Do Cs*Alpha, Cs*Alpha + Cd or Cd - Cs*Alpha on first pass.
				// Render pass 2: Take result (Cd) from render pass 1 and either add or rev subtract Cs*Alpha based on the blend operation.
				m_conf.blend_multi_pass.enable = true;
				m_conf.blend_multi_pass.blend = {true, blend_multi_pass.src, GSDevice::CONST_ONE, blend_multi_pass.op, GSDevice::CONST_ONE, GSDevice::CONST_ZERO, false, 0};
			}
			else if ((alpha_c0_high_max_one || alpha_c2_high_one) && (blend_flag & BLEND_HW4))
			{
				// Alpha = As or Af.
				// Cs + Cd*Alpha, Cs - Cd*Alpha.
				const u8 dither = m_conf.ps.dither;
				// Render pass 1: Calculate Cd*Alpha with an alpha range of 0-2.
				m_conf.ps.blend_hw = static_cast<u8>(HWBlendType::SRC_ALPHA_DST_FACTOR);
				m_conf.ps.dither = 0;
				blend.src = GSDevice::DST_COLOR;
				blend.dst = (m_conf.ps.blend_c == 2) ? GSDevice::CONST_COLOR : GSDevice::SRC1_COLOR;
				blend.op = GSDevice::OP_ADD;
				// Render pass 2: Add or subtract result of render pass 1(Cd) from Cs.
				m_conf.blend_multi_pass.enable = true;
				m_conf.blend_multi_pass.dither = dither * GSConfig.Dithering;
				m_conf.blend_multi_pass.blend = {true, blend_multi_pass.src, GSDevice::CONST_ONE, blend_multi_pass.op, GSDevice::CONST_ONE, GSDevice::CONST_ZERO, false, 0};
			}
			else if (alpha_c1_high_no_rta_correct && (blend_flag & BLEND_HW5))
			{
				// Alpha = Ad.
				// Cd*Alpha - Cs*Alpha, Cs*Alpha - Cd*Alpha.
				// Render pass 1: Do (Cd - Cs)*Alpha, (Cs - Cd)*Alpha or Cd*Alpha on first pass.
				// Render pass 2: Take result (Cd) from render pass 1 and double it.
				m_conf.blend_multi_pass.enable = true;
				m_conf.blend_multi_pass.blend_hw = static_cast<u8>(HWBlendType::SRC_ONE_DST_FACTOR);
				m_conf.blend_multi_pass.blend = {true, GSDevice::DST_COLOR, GSDevice::CONST_ONE, GSDevice::OP_ADD, GSDevice::CONST_ONE, GSDevice::CONST_ZERO, false, 0};
			}
			else if (alpha_c1_high_no_rta_correct && (blend_flag & BLEND_HW6))
			{
				// Alpha = Ad.
				// Cs + Cd*Alpha, Cs - Cd*Alpha.
				// Render pass 1: Multiply Cs by 0.5, then do Cs + Cd*Alpha or Cs - Cd*Alpha.
				m_conf.ps.blend_c = 2;
				AFIX = 64;
				blend.src = GSDevice::CONST_COLOR;
				// Render pass 2: Take result (Cd) from render pass 1 and double it.
				m_conf.blend_multi_pass.enable = true;
				m_conf.blend_multi_pass.blend_hw = static_cast<u8>(HWBlendType::SRC_ONE_DST_FACTOR);
				m_conf.blend_multi_pass.blend = {true, GSDevice::DST_COLOR, GSDevice::CONST_ONE, GSDevice::OP_ADD, GSDevice::CONST_ONE, GSDevice::CONST_ZERO, false, 0};
			}
			else if (alpha_c1_high_no_rta_correct && (blend_flag & BLEND_HW7))
			{
				// Alpha = Ad.
				// Cd*(1 - Alpha).
				// Render pass 1: Multiply Cd by 0.5, then do Cd - Cd*Alpha.
				m_conf.ps.blend_hw = static_cast<u8>(HWBlendType::SRC_HALF_ONE_DST_FACTOR);
				blend.src = GSDevice::DST_COLOR;
				blend.dst = GSDevice::DST_ALPHA;
				blend.op = GSDevice::OP_SUBTRACT;
				// Render pass 2: Take result (Cd) from render pass 1 and double it.
				m_conf.blend_multi_pass.enable = true;
				m_conf.blend_multi_pass.blend_hw = static_cast<u8>(HWBlendType::SRC_ONE_DST_FACTOR);
				m_conf.blend_multi_pass.blend = {true, GSDevice::DST_COLOR, GSDevice::CONST_ONE, GSDevice::OP_ADD, GSDevice::CONST_ONE, GSDevice::CONST_ZERO, false, 0};
			}
			else if (blend_flag & BLEND_HW8)
			{
				// Alpha = Ad.
				// Cs*(1 + Alpha).
				// Render pass 1: Do Cs.
				// Render pass 2: Try to double Cs, then take result (Cd) from render pass 1 and add Cs*Alpha to it.
				m_conf.blend_multi_pass.enable = true;
				m_conf.blend_multi_pass.blend_hw = static_cast<u8>(HWBlendType::SRC_DOUBLE);
				m_conf.blend_multi_pass.blend = {true, GSDevice::DST_ALPHA, GSDevice::CONST_ONE, blend_multi_pass.op, GSDevice::CONST_ONE, GSDevice::CONST_ZERO, false, 0};
			}
			else if (alpha_c1_high_no_rta_correct && (blend_flag & BLEND_HW9))
			{
				// Alpha = Ad.
				// Cs*(1 - Alpha).
				// Render pass 1: Do Cs*(1 - Alpha).
				// Render pass 2: Take result (Cd) from render pass 1 and subtract Cs*Alpha from it.
				m_conf.blend_multi_pass.enable = true;
				m_conf.blend_multi_pass.blend = {true, GSDevice::DST_ALPHA, GSDevice::CONST_ONE, GSDevice::OP_REV_SUBTRACT, GSDevice::CONST_ONE, GSDevice::CONST_ZERO, false, 0};
			}

			// Remove second color output when unused. Works around bugs in some drivers (e.g. Intel).
			m_conf.blend_multi_pass.no_color1 = !m_conf.blend_multi_pass.enable ||
			                                    (!GSDevice::IsDualSourceBlendFactor(m_conf.blend_multi_pass.blend.src_factor) &&
			                                     !GSDevice::IsDualSourceBlendFactor(m_conf.blend_multi_pass.blend.dst_factor));
		}

		if (!m_conf.blend_multi_pass.enable && blend_flag & BLEND_HW1)
		{
			m_conf.ps.blend_hw = static_cast<u8>(HWBlendType::SRC_ONE_DST_FACTOR);
		}
		else if (blend_flag & BLEND_HW2)
		{
			m_conf.ps.blend_hw = static_cast<u8>(HWBlendType::SRC_ALPHA_DST_FACTOR);
		}
		else if (!m_conf.blend_multi_pass.enable && alpha_c1_high_no_rta_correct && (blend_flag & BLEND_HW3))
		{
			m_conf.ps.blend_hw = static_cast<u8>(HWBlendType::SRC_DOUBLE);
		}

		if (m_conf.ps.blend_c == 2 && (m_conf.ps.blend_hw == static_cast<u8>(HWBlendType::SRC_ALPHA_DST_FACTOR)
			|| m_conf.ps.blend_hw == static_cast<u8>(HWBlendType::SRC_HALF_ONE_DST_FACTOR)
			|| m_conf.ps.blend_hw == static_cast<u8>(HWBlendType::SRC_INV_DST_BLEND_HALF)
			|| m_conf.ps.blend_hw == static_cast<u8>(HWBlendType::INV_SRC_DST_BLEND_HALF)
			|| m_conf.blend_multi_pass.blend_hw == static_cast<u8>(HWBlendType::SRC_ALPHA_DST_FACTOR)))
		{
			m_conf.cb_ps.TA_MaxDepth_Af.a = static_cast<float>(AFIX) / 128.0f;
		}

		const GSDevice::BlendFactor src_factor_alpha = m_conf.blend_multi_pass.enable ? GSDevice::CONST_ZERO : GSDevice::CONST_ONE;
		const GSDevice::BlendFactor dst_factor_alpha = m_conf.blend_multi_pass.enable ? GSDevice::CONST_ONE : GSDevice::CONST_ZERO;
		m_conf.blend = {true, blend.src, blend.dst, blend.op, src_factor_alpha, dst_factor_alpha, m_conf.ps.blend_c == 2, AFIX};

		// Remove second color output when unused. Works around bugs in some drivers (e.g. Intel).
		m_conf.ps.no_color1 &= !GSDevice::IsDualSourceBlendFactor(m_conf.blend.src_factor) &&
		                       !GSDevice::IsDualSourceBlendFactor(m_conf.blend.dst_factor);
	}

	// Notify the shader that it needs to invert rounding
	if (m_conf.blend.op == GSDevice::OP_REV_SUBTRACT)
		m_conf.ps.round_inv = 1;

	// DATE_PRIMID interact very badly with sw blending. DATE_PRIMID uses the primitiveID to find the primitive
	// that write the bad alpha value. Sw blending will force the draw to run primitive by primitive
	// (therefore primitiveID will be constant to 1).
	// Switch DATE_PRIMID with DATE_BARRIER in such cases to ensure accuracy.
	// No mix of COLCLIP + sw blend + DATE_PRIMID, neither sw fbmask + DATE_PRIMID.
	// Note: Do the swap in the end, saves the expensive draw splitting/barriers when mixed software blending is used.
	if (sw_blending && date_options.primid && m_conf.require_full_barrier &&
		(features.texture_barrier || (features.multidraw_fb_copy && !no_prim_overlap)))
	{
		GL_PERF("DATE: Swap DATE_PRIMID with DATE_BARRIER");
		date_options.primid = false;
		date_options.barrier = true;
	}
}

// In certain cases using a ROV with depth or color will force the other one
// because of how color and depth interact via testing.
__fi void GSRendererHW::GetForcedROVUsage(bool& rov_color, bool& rov_depth)
{
	// Cannot force if both are already enabled or disabled.
	if (rov_color == rov_depth)
		return;

	// Force color ROV if depth ROV is used.
	if (rov_depth)
	{
		GL_INS("ROV: Depth ROV forces color ROV");
		rov_color = true;
		return;
	}

	// If we have a depth feedback loop and color uses ROV, depth must also.
	// We currently don't have a way of using barriers in depth and ROV in color.
	if (m_conf.ps.IsFeedbackLoopDepth() && rov_color)
	{
		GL_INS("ROV: Feedback compatibility forces color and depth ROV");
		rov_depth = true;
		return;
	}

	// If we use color ROV with discard or the pixel shader writes to depth,
	// we cannot use early depth stencil, so must use depth ROV with feedback.
	
	// Separate flag for DATE since they are many methods and the interaction with ROV is not clear.
	const bool date = m_cached_ctx.TEST.DATE;

	// Alpha test might require depth feedback once we configure ROV.
	const bool atst_needs_depth = m_cached_ctx.TEST.ATE &&
		(m_cached_ctx.TEST.AFAIL == AFAIL_FB_ONLY || m_cached_ctx.TEST.AFAIL == AFAIL_RGB_ONLY);

	if (rov_color && (m_conf.ps.HasShaderDiscard() || m_conf.ps.HasDepthOutput() || date || atst_needs_depth))
	{
		GL_INS("ROV: Color ROV with shader discard/depth write forces depth ROV");
		rov_depth = true;
	}
}

void GSRendererHW::DetermineROVUsage(GSTextureCache::Target* rt, GSTextureCache::Target* ds)
{
	const GSDevice::FeatureSupport& features = g_gs_device->Features();

	if (!(GSConfig.HWROV && features.rov))
		return;

	GL_PUSH("HW: ROV Setup");

	if (features.framebuffer_fetch)
	{
		GL_INS("ROV: Disabled because have FB-fetch");
		return;
	}

	if (rt && rt->m_texture == m_conf.tex && !m_conf.ps.tex_is_fb)
	{
		GL_INS("ROV: Disabled because tex is RT and not sampling from current pixel");
		return;
	}

	if (ds && ds->m_texture == m_conf.tex)
	{
		GL_INS("ROV: Disabled because tex is depth");
		return;
	}

	const bool color_write = rt && m_conf.colormask.wrgba != 0;
	const bool depth_write = ds && m_cached_ctx.DepthWrite();

	bool full_barrier = m_conf.require_full_barrier;

	// Heuristically determine what ROVs would be needed to eliminate passes based on the current config.
	bool barriers_color = m_conf.require_full_barrier && m_conf.ps.IsFeedbackLoopRT();
	bool barriers_depth = m_conf.require_full_barrier && m_conf.ps.IsFeedbackLoopDepth();

	if (m_conf.alpha_second_pass.enable)
	{
		full_barrier |= m_conf.alpha_second_pass.require_full_barrier;
		barriers_color |= m_conf.alpha_second_pass.require_full_barrier && m_conf.alpha_second_pass.ps.IsFeedbackLoopRT();
		barriers_depth |= m_conf.alpha_second_pass.require_full_barrier && m_conf.alpha_second_pass.ps.IsFeedbackLoopDepth();
	}

	// If already ROV, just continue the usage.
	const bool color_is_rov = rt && rt->m_texture->IsShaderWriteMode();
	const bool depth_is_rov = ds && ds->m_texture->IsShaderWrite();

	bool use_rov_color = (color_write && barriers_color) || color_is_rov;
	bool use_rov_depth = (depth_write && barriers_depth) || depth_is_rov;

	// In certain cases, ROV in color or depth will force ROV in the other for correctness.
	if (rt && ds)
		GetForcedROVUsage(use_rov_color, use_rov_depth);

	// Get the number of barriers that would be used with the current config.
	u32 barriers = 1; 
	if (full_barrier)
	{
		if (m_drawlist.size() > 0)
		{
			barriers = static_cast<u32>(m_drawlist.size()); // Already computed
		}
		else
		{
#if PCSX2_DEVBUILD
			barriers = INT_MAX; // Compute the full drawlist for logging purposes.
#else
			barriers = 2; // Tells drawlist computation to stop after reaching 2.
#endif
			GetPrimitiveOverlapDrawlist(false, false, 1.0f, &barriers);
		}
	}

	// Heuristic: only activate ROV if we save at least one draw call by doing so.
	const bool activate = (use_rov_color != color_is_rov || use_rov_depth != depth_is_rov) && barriers >= 2;

	if (!color_is_rov && !depth_is_rov && !activate)
	{
		// Not enough barriers or no feedback to activate, and ROV is not already active.
		GL_ROV("No ROV usage: Draw=%05lld | C=%016p | D=%016p | BAR=%d.",
			s_n, rt ? rt->m_texture : nullptr, ds ? ds->m_texture : nullptr, barriers);
		return;
	}
	
	if (activate)
	{
		GL_ROV("ROV activated: Draw=%05lld | C=%016p | D=%016p | BAR=%d | C=[%d=>%d] | D=[%d=>%d].",
			s_n, rt ? rt->m_texture : nullptr, ds ? ds->m_texture : nullptr, barriers,
			color_is_rov, use_rov_color, depth_is_rov, use_rov_depth);
	}
	else
	{
		GL_ROV("ROV continued: Draw=%05lld | C=%016p | D=%016p | BAR=%d | C=%d | D=%d.",
			s_n, rt ? rt->m_texture : nullptr, ds ? ds->m_texture : nullptr, barriers,
			color_is_rov, depth_is_rov);
	}

	GL_INS("ROV: Color ROV %s / depth ROV %s",
		use_rov_color ? "enabled" : "disabled", use_rov_depth ? "enabled" : "disabled");

	// Do the actual pipeline config.
	ConfigureROV(use_rov_color, use_rov_depth);
}

void GSRendererHW::ConfigureROV(bool color_rov, bool depth_rov)
{
	// Do the actual config for depth.
	if (depth_rov)
	{
		m_conf.depth = GSHWDrawConfig::DepthStencilSelector::NoDepth(); // Disable real depth.
		const bool depth_write = m_cached_ctx.DepthWrite();
		GL_INS("ROV: Using %s depth ROV", depth_write ? "read/write" : "read-only");
		ConfigureDepthFeedback(true);
		m_conf.ps.rov_depth = depth_write ? GSHWDrawConfig::PS_ROV_DEPTH::READ_WRITE : GSHWDrawConfig::PS_ROV_DEPTH::READ_ONLY;
	}

	// Do the actual config for color.
	if (color_rov)
	{
		// FbMask setup
		if (m_conf.colormask.wrgba != 0 && m_conf.colormask.wrgba != 0xF)
		{
			if (!m_conf.ps.fbmask)
				m_conf.cb_ps.FbMask = GSVector4i::zero();
			const GSVector4i fbmask = GSVector4i(m_conf.colormask.wr ? 0 : 0xFF, m_conf.colormask.wg ? 0 : 0xFF,
			                                     m_conf.colormask.wb ? 0 : 0xFF, m_conf.colormask.wa ? 0 : 0xFF);
			m_conf.ps.fbmask = true;
			m_conf.cb_ps.FbMask |= fbmask;
			GL_INS("ROV: FbMask={R=%x, G=%x, B=%x, A=%x}",
				m_conf.cb_ps.FbMask.r, m_conf.cb_ps.FbMask.g, m_conf.cb_ps.FbMask.b, m_conf.cb_ps.FbMask.a);
		}

		// Blend setup
		if (m_conf.IsBlending())
		{
			GL_INS("ROV: Using SW blend%s", m_conf.blend.enable ? " and disabling HW" : "");
			m_conf.ps.blend_a = m_optimized_blend.A;
			m_conf.ps.blend_b = m_optimized_blend.B;
			m_conf.ps.blend_c = m_optimized_blend.C;
			m_conf.ps.blend_d = m_optimized_blend.D;

			if (m_conf.ps.blend_c == ALPHA_C_FIX)
				m_conf.cb_ps.TA_MaxDepth_Af.a = m_optimized_blend.FIX / 128.0f;

			// Disable HW or mixed blend or multipass blend
			m_conf.blend = {};
			m_conf.ps.blend_hw = false;
			m_conf.ps.blend_mix = false;
			m_conf.blend_multi_pass = {};

			if (!m_conf.ps.no_color1)
			{
				// We should never need dual source with SW blend
				GL_INS("ROV: Disabling dual source blending");
				m_conf.ps.no_color1 = true;
			}

			// Only needed with HW blend.
			m_conf.ps.round_inv = false;
			m_conf.ps.a_masked = false;
		}

		// Dither setup
		if (m_conf.ps.dither)
		{
			// Only needed with HW blend.
			m_conf.ps.dither_adjust = false;
		}

		// Destination alpha test setup
		if (m_conf.destination_alpha != GSHWDrawConfig::DestinationAlphaMode::Off)
		{
			GL_INS("ROV: Using DATE Full%s",
				(m_conf.destination_alpha != GSHWDrawConfig::DestinationAlphaMode::Full) ? " and replace current method" : "");

			if (m_conf.destination_alpha != GSHWDrawConfig::DestinationAlphaMode::Full)
			{
				m_conf.destination_alpha = GSHWDrawConfig::DestinationAlphaMode::Full;
				m_conf.depth.date = false; // Don't use stencil with ROV
				m_conf.depth.date_one = false; // Don't use stencil with ROV
				m_conf.ps.date = 5 + m_cached_ctx.TEST.DATM; // Shader discard DATM.
				m_conf.datm = static_cast<SetDATM>(0); // Not needed
			}
		}

		// Colclip setup
		if (m_conf.ps.colclip_hw)
		{
			// Remove HW colclip texture if needed
			GL_INS("ROV: Replacing colclip HW with SW");
			const bool has_colclip_texture = g_gs_device->GetColorClipTexture() != nullptr;
			m_conf.ps.colclip_hw = 0;
			m_conf.ps.colclip = true;
			m_conf.colclip_mode = has_colclip_texture ? GSHWDrawConfig::ColClipMode::EarlyResolve : GSHWDrawConfig::ColClipMode::NoModify;
		}

		// PABE setup
		const bool PABE = m_draw_env->PABE.PABE && GetAlphaMinMax().min < 128;
		if (m_conf.IsBlending() && PABE && !m_conf.ps.pabe)
		{
			GL_INS("ROV: Enabling PABE");
			m_conf.ps.pabe = true;
		}

		// Alpha test setup. KEEP will already be fine.
		if (m_cached_ctx.TEST.ATE && m_conf.alpha_test != GSHWDrawConfig::AlphaTestMode::KEEP)
		{
			GL_INS("ROV: Using SW feedback alpha test%s", m_conf.alpha_second_pass.enable ?
				" and disabling alpha second pass" : "");

			m_conf.alpha_test = GSHWDrawConfig::AlphaTestMode::FEEDBACK;

			GSHWDrawConfig::PS_ATST ps_atst;
			float ps_aref;
			GetAlphaTestConfigPS(m_cached_ctx.TEST.ATST, m_cached_ctx.TEST.AREF, false, ps_atst, ps_aref);
			m_conf.ps.atst = ps_atst;
			m_conf.ps.afail = static_cast<GSHWDrawConfig::PS_AFAIL>(m_cached_ctx.TEST.AFAIL);
			if (m_cached_ctx.DepthWrite() && m_cached_ctx.TEST.AFAIL == AFAIL_RGB_ONLY)
			{
				pxAssert(depth_rov); // Should have enabled depth ROV for depth feedback loop.
				m_conf.ps.afail = PS_AFAIL::RGB_ONLY_SW_Z;
			}
			m_conf.cb_ps.FogColor_AREF.a = ps_aref;

			GL_INS("ROV: Using ATST=%d, AFAIL=%d, AREF=%.2f", ps_atst, static_cast<u32>(m_conf.ps.afail), ps_aref);

			if (m_conf.alpha_second_pass.enable)
			{
				m_conf.alpha_second_pass = {};
			}
		}

		m_conf.ps.rov_color = true;
	}

	// Remove regular barriers.
	if (color_rov || depth_rov)
	{
		m_conf.require_full_barrier = false;
		m_conf.require_one_barrier = false;
	}
}

void GSRendererHW::ConvertTextureTypeROVSingle(GSTextureCache::Target* tgt, bool shader_write)
{
	const bool depth = (tgt->m_type == GSTextureCache::DepthStencil);

	GSTexture* old_tex = depth ? m_conf.ds : m_conf.rt;

	const GSTexture::Usage usage = shader_write ? GSTexture::ShaderWriteTarget : GSTexture::FeedbackTarget;
	if (GSTexture* new_tex = depth ?
		(shader_write ?
			g_gs_device->FetchSurface(usage, old_tex->GetSize(), 1, GSTexture::Format::DepthColor, false, true) :
			g_gs_device->CreateDepthStencil(old_tex->GetSize(), false, true)) :
			g_gs_device->FetchSurface(usage, old_tex->GetSize(), 1, GSTexture::Format::Color, false, true))
	{
		switch (old_tex->GetState())
		{
			case GSTexture::State::Cleared:
				if (depth)
					g_gs_device->ClearDepth(new_tex, old_tex->GetClearDepth());
				else
					g_gs_device->ClearRenderTarget(new_tex, old_tex->GetClearColor());
				break;
			case GSTexture::State::Invalidated:
				g_gs_device->InvalidateRenderTarget(new_tex);
				break;
			case GSTexture::State::Dirty:
				g_gs_device->StretchRectAuto(old_tex, new_tex, Nearest);

				// Count stats as part of both standard and ROV.
				g_perfmon.Put(GSPerfMon::TextureCopiesROV, 1.0);
				g_perfmon.Put(GSPerfMon::DrawCallsROV, 1.0);
				break;
			default:
				pxAssert(false);
				break;
		}

#if PCSX2_DEVBUILD
		new_tex->SetDebugName(old_tex->GetDebugName());
#endif

		if (tgt->m_texture == old_tex)
		{
			GL_CACHE("HW: Replaced texture for %s @ 0x%04x", depth ? "DS" : "RT", tgt->m_TEX0.TBP0);
			tgt->m_texture = new_tex;
		}
		else
		{
			// Must be the temporary Z.
			pxAssert(depth && g_texture_cache->GetTemporaryZ() == old_tex);
			GL_CACHE("HW: Replaced texture for temporary Z @ 0x%04x", g_texture_cache->GetTemporaryZInfo().ZBP);
			g_texture_cache->SetTemporaryZ(new_tex);
		}

		// Fixup the backend config.
		if (depth)
			m_conf.ds = new_tex;
		else
			m_conf.rt = new_tex;

		g_gs_device->Recycle(old_tex);
	}
}

void GSRendererHW::ConvertTextureTypeROV(GSTextureCache::Target* rt, GSTextureCache::Target* ds)
{
	// Convert depth to the proper type/format.
	if (ds)
	{
		// Note: we must use m_conf.ds because it might be the temporary Z texture.
		if (m_conf.ps.HasDepthROV() && !m_conf.ds->IsShaderWrite())
		{
			GL_PUSH("HW: Convert DepthStencil -> DepthColor for ROV.");
			ConvertTextureTypeROVSingle(ds, true);
		}
		else if (!m_conf.ps.HasDepthROV() && !m_conf.ds->IsDepthStencil())
		{
			GL_PUSH("HW: Convert DepthColor -> DepthStencil for non-ROV.");
			ConvertTextureTypeROVSingle(ds, false);
		}
	}

	// Convert color to the proper type. This only adds the shader read/write flag and doesn't remove it,
	// since adding the read/write flag doesn't lose any pipeline capabilities.
	if (rt && m_conf.ps.HasColorROV() && !rt->m_texture->IsShaderWrite())
	{
		GL_PUSH("HW: Convert RenderTarget -> RenderTarget (shader write) for ROV.");
		ConvertTextureTypeROVSingle(rt, true);
	}
}

__ri static constexpr bool IsRedundantClamp(u8 clamp, u32 clamp_min, u32 clamp_max, u32 tsize)
{
	// Don't shader sample when the clamp/repeat is configured to the texture size.
	const u32 textent = (1u << tsize) - 1u;
	if (clamp == CLAMP_REGION_CLAMP)
		return (clamp_min == 0 && clamp_max >= textent);
	else if (clamp == CLAMP_REGION_REPEAT)
		return (clamp_max == 0 && clamp_min == textent);
	else
		return false;
}

__ri static constexpr u8 EffectiveClamp(u8 clamp, bool has_region)
{
	// When we have extracted the region in the texture, we can use the hardware sampler for repeat/clamp.
	// (weird flip here because clamp/repeat is inverted for region vs non-region).
	return (clamp >= CLAMP_REGION_CLAMP && has_region) ? (clamp ^ 3) : clamp;
}

__ri void GSRendererHW::EmulateTextureSampler(const GSTextureCache::Target* rt, const GSTextureCache::Target* ds, GSTextureCache::Source* tex,
	const TextureMinMaxResult& tmm, GSDevice::RecycledTexture& src_copy)
{
	// don't overwrite the texture when using channel shuffle, but keep the palette
	if (!m_channel_shuffle)
	{
		m_conf.cb_ps.ChannelShuffleOffset = GSVector2(0, 0);
		m_conf.tex = tex->m_texture;
	}
	m_conf.pal = tex->m_palette;

	// Hazard handling (i.e. reading from the current RT/DS).
	GSTextureCache::SourceRegion source_region = tex->GetRegion();
	bool target_region = tex->IsFromTarget() && source_region.HasEither();
	GSVector2i unscaled_size = target_region ? tex->GetRegionSize() : tex->GetUnscaledSize();
	float scale = tex->GetScale();
	HandleTextureHazards(rt, ds, tex, tmm, source_region, target_region, unscaled_size, scale, src_copy);

	// This is used for reading depth sources, so we should go off the source scale.
	// the Z vector contains line width which will be based on the target draw, where XY are used for source reading.
	const float scale_factor = scale;
	const float scale_rt = rt ? rt->GetScale() : ds->GetScale();

	m_conf.cb_ps.ScaleFactor = GSVector4(scale_factor * (1.0f / 16.0f), 1.0f / scale_factor, scale_rt, 0.0f);

	// Warning fetch the texture PSM format rather than the context format. The latter could have been corrected in the texture cache for depth.
	//const GSLocalMemory::psm_t &psm = GSLocalMemory::m_psm[m_cached_ctx.TEX0.PSM];
	const GSLocalMemory::psm_t& psm = GSLocalMemory::m_psm[tex->m_TEX0.PSM];
	const GSLocalMemory::psm_t& cpsm = psm.pal > 0 ? GSLocalMemory::m_psm[m_cached_ctx.TEX0.CPSM] : psm;

	// Redundant clamp tests are restricted to local memory/1x sources only, if we're from a target,
	// we keep the shader clamp. See #5851 on github, and the note in Draw().
	[[maybe_unused]] static constexpr const char* clamp_modes[] = {"REPEAT", "CLAMP", "REGION_CLAMP", "REGION_REPEAT"};
	const bool redundant_wms = IsRedundantClamp(m_cached_ctx.CLAMP.WMS, m_cached_ctx.CLAMP.MINU,
	                                            m_cached_ctx.CLAMP.MAXU, m_cached_ctx.TEX0.TW);
	const bool redundant_wmt = IsRedundantClamp(m_cached_ctx.CLAMP.WMT, m_cached_ctx.CLAMP.MINV,
	                                            m_cached_ctx.CLAMP.MAXV, m_cached_ctx.TEX0.TH);
	const u8 wms = EffectiveClamp(m_cached_ctx.CLAMP.WMS, !tex->m_target && (source_region.HasX() || redundant_wms));
	const u8 wmt = EffectiveClamp(m_cached_ctx.CLAMP.WMT, !tex->m_target && (source_region.HasY() || redundant_wmt));
	const bool complex_wms_wmt = !!((wms | wmt) & 2) || target_region;
	GL_CACHE("HW: FST: %s WMS: %s [%s%s] WMT: %s [%s%s] Complex: %d TargetRegion: %d MINU: %d MAXU: %d MINV: %d MAXV: %d",
		PRIM->FST ? "UV" : "STQ", clamp_modes[m_cached_ctx.CLAMP.WMS], redundant_wms ? "redundant," : "",
		clamp_modes[wms], clamp_modes[m_cached_ctx.CLAMP.WMT], redundant_wmt ? "redundant," : "", clamp_modes[wmt],
		complex_wms_wmt, target_region, m_cached_ctx.CLAMP.MINU, m_cached_ctx.CLAMP.MAXU, m_cached_ctx.CLAMP.MINV,
		m_cached_ctx.CLAMP.MAXV);

	const bool need_mipmap = IsMipMapDraw();
	const bool shader_emulated_sampler = tex->m_palette || (tex->m_target && !m_conf.ps.shuffle && cpsm.fmt != 0) ||
	                                     complex_wms_wmt || psm.depth || target_region;
	const bool can_trilinear = !tex->m_palette && !tex->m_target && !m_conf.ps.shuffle;
	const bool trilinear_manual = need_mipmap && GSConfig.HWMipmap;

	bool bilinear = m_vt.IsLinear();
	int trilinear = 0;
	bool trilinear_auto = false; // Generate mipmaps if needed (basic).
	switch (GSConfig.TriFilter)
	{
		case TriFiltering::Forced:
		{
			// Force bilinear otherwise we can end up with min/mag nearest and mip linear.
			// We don't need to check for HWMipmapLevel::Off here, because forced trilinear implies forced mipmaps.
			bilinear = true;
			if (can_trilinear)
			{
				trilinear = static_cast<u8>(GS_MIN_FILTER::Linear_Mipmap_Linear);
				trilinear_auto = !tex->m_target && (!need_mipmap || !GSConfig.HWMipmap);
			}
		}
		break;

		case TriFiltering::PS2:
		case TriFiltering::Automatic:
		{
			// Can only use PS2 trilinear when mipmapping is enabled.
			if (need_mipmap && GSConfig.HWMipmap && can_trilinear)
			{
				trilinear = m_context->TEX1.MMIN;
				trilinear_auto = !tex->m_target && !GSConfig.HWMipmap;
			}
		}
		break;

		case TriFiltering::Off:
		default:
			break;
	}

	// 1 and 0 are equivalent
	m_conf.ps.wms = (wms & 2 || target_region) ? wms : 0;
	m_conf.ps.wmt = (wmt & 2 || target_region) ? wmt : 0;

	// Depth + bilinear filtering isn't done yet. But if the game has just set a Z24 swizzle on a colour texture, we can
	// just pretend it's not a depth format, since in the texture cache, it's not.
	// Other games worth testing: Area 51, Burnout
	if (psm.depth && m_vt.IsLinear() && tex->GetTexture()->IsDepthLike())
		GL_INS("HW: WARNING: Depth + bilinear filtering not supported");

	// Performance note:
	// 1/ Don't set 0 as it is the default value
	// 2/ Only keep aem when it is useful (avoid useless shader permutation)
	if (m_conf.ps.shuffle)
	{
		const GIFRegTEXA& TEXA = m_cached_ctx.TEXA;

		// Force a 32 bits access (normally shuffle is done on 16 bits)
		// m_ps_sel.tex_fmt = 0; // removed as an optimization

		//ASSERT(tex->m_target);
		m_conf.ps.aem = TEXA.AEM;

		// Require a float conversion if the texure is a depth otherwise uses Integral scaling
		if (psm.depth)
		{
			m_conf.ps.depth_fmt = !tex->m_texture->IsDepthLike() ? 3 : tex->m_32_bits_fmt ? 1 : 2;
		}

		// Shuffle is a 16 bits format, so aem is always required
		if (m_cached_ctx.TEX0.TCC)
		{
			GSVector4 ta(TEXA & GSVector4i::x000000ff());
			ta /= 255.0f;
			m_conf.cb_ps.TA_MaxDepth_Af.x = ta.x;
			m_conf.cb_ps.TA_MaxDepth_Af.y = ta.y;
		}

		// The purpose of texture shuffle is to move color channel. Extra interpolation is likely a bad idea.
		bilinear &= m_vt.IsLinear();

		const GSVector4 half_pixel = RealignTargetTextureCoordinate(tex);
		m_conf.cb_vs.texture_offset = GSVector2(half_pixel.x, half_pixel.y);

		// Can be seen with the cabin part of the ship in God of War, offsets are required when using FST.
		// ST uses a normalized position so doesn't need an offset here, will break Bionicle Heroes.
		// Do not apply HPO on texture shuffles as it already aligns the coordinates.
		if (GSConfig.UserHacks_HalfPixelOffset == GSHalfPixelOffset::NativeWTexOffset && !m_texture_shuffle)
		{
			const u32 psm = rt ? rt->m_TEX0.PSM : ds->m_TEX0.PSM;
			const bool can_offset = m_r.width() > GSLocalMemory::m_psm[psm].pgs.x || m_r.height() > GSLocalMemory::m_psm[psm].pgs.y;

			if (can_offset && tex->m_scale > 1.0f)
			{
				const GSVertex* v = &m_vertex->buff[0];
				if (PRIM->FST)
				{
					const int x1_frac = ((v[1].XYZ.X - m_context->XYOFFSET.OFX) & 0xf);
					const int y1_frac = ((v[1].XYZ.Y - m_context->XYOFFSET.OFY) & 0xf);

					if (!(x1_frac & 8))
						m_conf.cb_vs.texture_offset.x = (1.0f - ((0.5f / (tex->m_unscaled_size.x * tex->m_scale)) * tex->m_unscaled_size.x)) * 8.0f;
					if (!(y1_frac & 8))
						m_conf.cb_vs.texture_offset.y = (1.0f - ((0.5f / (tex->m_unscaled_size.y * tex->m_scale)) * tex->m_unscaled_size.y)) * 8.0f;
				}
			}
		}
	}
	else if (tex->m_target)
	{
		const GIFRegTEXA& TEXA = m_cached_ctx.TEXA;

		// Use an old target. AEM and index aren't resolved it must be done
		// on the GPU

		// Select the 32/24/16 bits color (AEM)
		m_conf.ps.aem_fmt = cpsm.fmt;
		m_conf.ps.aem = TEXA.AEM;

		// Don't upload AEM if format is 32 bits
		if (cpsm.fmt)
		{
			GSVector4 ta(TEXA & GSVector4i::x000000ff());
			ta /= 255.0f;
			m_conf.cb_ps.TA_MaxDepth_Af.x = ta.x;
			m_conf.cb_ps.TA_MaxDepth_Af.y = ta.y;
		}

		// Select the index format
		if (tex->m_palette)
		{
			// FIXME Potentially improve fmt field in GSLocalMemory
			if (m_cached_ctx.TEX0.PSM == PSMT4HL)
				m_conf.ps.pal_fmt = 1;
			else if (m_cached_ctx.TEX0.PSM == PSMT4HH)
				m_conf.ps.pal_fmt = 2;
			else
				m_conf.ps.pal_fmt = 3;

			// Alpha channel of the RT is reinterpreted as an index. Star
			// Ocean 3 uses it to emulate a stencil buffer.  It is a very
			// bad idea to force bilinear filtering on it.
			bilinear &= m_vt.IsLinear();
		}

		// Depth format
		if (tex->m_texture->IsDepthLike())
		{
			// Require a float conversion if the texure is a depth format
			m_conf.ps.depth_fmt = (psm.bpp == 16) ? 2 : 1;

			// Don't force interpolation on depth format
			bilinear &= m_vt.IsLinear();
		}

		const GSVector4 half_pixel = RealignTargetTextureCoordinate(tex);
		m_conf.cb_vs.texture_offset = GSVector2(half_pixel.x, half_pixel.y);

		if (GSConfig.UserHacks_HalfPixelOffset == GSHalfPixelOffset::NativeWTexOffset)
		{
			const u32 psm = rt ? rt->m_TEX0.PSM : ds->m_TEX0.PSM;
			const bool can_offset = m_r.width() > GSLocalMemory::m_psm[psm].pgs.x || m_r.height() > GSLocalMemory::m_psm[psm].pgs.y;

			if (can_offset && tex->m_scale > 1.0f)
			{
				const GSVertex* v = &m_vertex->buff[0];
				if (PRIM->FST)
				{
					const int x1_frac = ((v[1].XYZ.X - m_context->XYOFFSET.OFX) & 0xf);
					const int y1_frac = ((v[1].XYZ.Y - m_context->XYOFFSET.OFY) & 0xf);

					if (!(x1_frac & 8))
						m_conf.cb_vs.texture_offset.x = (1.0f - ((0.5f / (tex->m_unscaled_size.x * tex->m_scale)) * tex->m_unscaled_size.x)) * 8.0f;
					if (!(y1_frac & 8))
						m_conf.cb_vs.texture_offset.y = (1.0f - ((0.5f / (tex->m_unscaled_size.y * tex->m_scale)) * tex->m_unscaled_size.y)) * 8.0f;
				}
				else if (m_vt.m_eq.q)
				{
					const float tw = static_cast<float>(1 << m_cached_ctx.TEX0.TW);
					const float th = static_cast<float>(1 << m_cached_ctx.TEX0.TH);
					const float q = v[0].RGBAQ.Q;

					m_conf.cb_vs.texture_offset.x = 0.5f * q / tw;
					m_conf.cb_vs.texture_offset.y = 0.5f * q / th;
				}
			}
		}

		if (m_vt.m_primclass == GS_SPRITE_CLASS && m_index->tail >= 4 && GSLocalMemory::m_psm[m_cached_ctx.TEX0.PSM].bpp >= 16 &&
			((tex->m_from_target_TEX0.PSM & 0x30) == 0x30 || GSLocalMemory::m_psm[m_cached_ctx.TEX0.PSM].pal > 0))
		{
			HandleManualDeswizzle();
		}
	}
	else if (tex->m_palette)
	{
		// Use a standard 8 bits texture. AEM is already done on the CLUT
		// Therefore you only need to set the index
		// m_conf.ps.aem     = 0; // removed as an optimization

		// Note 4 bits indexes are converted to 8 bits
		m_conf.ps.pal_fmt = 3;
	}
	else
	{
		// Standard texture. Both index and AEM expansion were already done by the CPU.
		// m_conf.ps.tex_fmt = 0; // removed as an optimization
		// m_conf.ps.aem     = 0; // removed as an optimization
	}

	if (m_cached_ctx.TEX0.TFX == TFX_MODULATE && m_vt.m_eq.rgba == 0xFFFF && m_vt.m_min.c.eq(GSVector4i(128)))
	{
		// Micro optimization that reduces GPU load (removes 5 instructions on the FS program)
		m_conf.ps.tfx = OrbisDecalAsModulate() ? TFX_MODULATE : TFX_DECAL; // vk-285-118: not on the PS5 with decal_modulate
	}
	else
	{
		m_conf.ps.tfx = m_cached_ctx.TEX0.TFX;
		// vk-285-118 (AI-assisted): .hack//Infection (SLES-52237) menu sprites drawn opaque on the PS5, only the DECAL ones (a
		// tester's vktrace: PS keys equal but for TFX). DECAL is MODULATE with every vertex colour 128 (tfx(): trunc(128*T/128)
		// = T; with TCC 0 the alpha stays the vertex's), so with the flag decal_modulate the draw goes through the MODULATE
		// shader and its vertex colours are set to 128 just before it is handed to the device (OrbisDecalFixVerts).
		if (m_conf.ps.tfx == TFX_DECAL && OrbisDecalAsModulate())
		{
			m_conf.ps.tfx = TFX_MODULATE;
			m_orbis_decal_fix = m_cached_ctx.TEX0.TCC ? 2 : 1;
		}
	}

	m_conf.ps.tcc = m_cached_ctx.TEX0.TCC;

	// 560 in the app, [Forja] VideoNitido: a movie's picture is a sprite the game draws at the PS2's size with the nearest texel, so at 2x and more
	// each one was a block of equal pixels. 562: only the picture (a big one the game uploaded, in colour): letters, icons, palettes, the
	// sprites that copy another drawing and those the CPU draws stay as the game asks.
	if (!bilinear && g_forja_movie_smooth.load(std::memory_order_relaxed) && m_vt.m_primclass == GS_SPRITE_CLASS && !tex->m_target &&
		!tex->m_palette && !psm.depth && psm.pal == 0 && !m_conf.ps.shuffle && rt && rt->m_scale > 1.0f &&
		m_vt.m_max.t.x - m_vt.m_min.t.x >= 256.0f && m_vt.m_max.t.y - m_vt.m_min.t.y >= 128.0f)
		bilinear = true;

	m_conf.ps.ltf = bilinear && shader_emulated_sampler;
	m_conf.ps.point_sampler = g_gs_device->Features().broken_point_sampler && GSConfig.GPUPaletteConversion && !target_region && (!bilinear || shader_emulated_sampler);

	const int tw = static_cast<int>(1 << m_cached_ctx.TEX0.TW);
	const int th = static_cast<int>(1 << m_cached_ctx.TEX0.TH);
	const int miptw = 1 << tex->m_TEX0.TW;
	const int mipth = 1 << tex->m_TEX0.TH;

	const GSVector4 WH(static_cast<float>(tw), static_cast<float>(th), miptw * scale, mipth * scale);

	// Reduction factor when source is a target and smaller/larger than TW/TH.
	m_conf.cb_ps.STScale = GSVector2(static_cast<float>(miptw) / static_cast<float>(unscaled_size.x),
		static_cast<float>(mipth) / static_cast<float>(unscaled_size.y));

	if (target_region)
	{
		// Use texelFetch() and clamp. Subtract one because the upper bound is exclusive.
		m_conf.cb_ps.STRange = GSVector4(tex->GetRegionRect() - GSVector4i::cxpr(0, 0, 1, 1)) * GSVector4(scale);
		m_conf.ps.region_rect = true;
	}
	else if (!tex->m_target)
	{
		// Targets aren't currently offset, so STScale takes care of it.
		if (source_region.HasX())
		{
			m_conf.cb_ps.STRange.x = static_cast<float>(source_region.GetMinX()) / static_cast<float>(miptw);
			m_conf.cb_ps.STRange.z = static_cast<float>(miptw) / static_cast<float>(source_region.GetWidth());
			m_conf.ps.adjs = 1;
		}
		if (source_region.HasY())
		{
			m_conf.cb_ps.STRange.y = static_cast<float>(source_region.GetMinY()) / static_cast<float>(mipth);
			m_conf.cb_ps.STRange.w = static_cast<float>(mipth) / static_cast<float>(source_region.GetHeight());
			m_conf.ps.adjt = 1;
		}
	}

	m_conf.ps.fst = !!PRIM->FST;

	m_conf.cb_ps.WH = WH;
	m_conf.cb_ps.HalfTexel = GSVector4(-0.5f, 0.5f).xxyy() / WH.zwzw();
	if (complex_wms_wmt)
	{
		// Add 0.5 to the coordinates because the region clamp is inclusive, size is exclusive. We use 0.5 because we want to clamp
		// to the last texel in the image, not halfway between it and wrapping around. We *should* be doing this when upscaling,
		// but having it off-by-one masks some draw issues in VP2 and Xenosaga. TODO: Fix the underlying draw issues.
		const GSVector4i clamp(m_cached_ctx.CLAMP.MINU, m_cached_ctx.CLAMP.MINV, m_cached_ctx.CLAMP.MAXU, m_cached_ctx.CLAMP.MAXV);
		const GSVector4 region_repeat = GSVector4::cast(clamp);

		// Apply a small offset (based on upscale amount) for edges of textures to avoid reading garbage during a clamp+stscale down
		// Bigger problem when WH is 1024x1024 and the target is only small.
		// This "fixes" a lot of the rainbow garbage in games when upscaling (and xenosaga shadows + VP2 forest seem quite happy).
		// Note that this is done on the original texture scale, during upscales it can mess up otherwise.
		const GSVector4 region_clamp_offset = ((GSConfig.UserHacks_HalfPixelOffset == GSHalfPixelOffset::Native && tex->GetScale() > 1.0f) && !m_channel_shuffle) ? 
												(GSVector4::cxpr(1.0f, 1.0f, 0.1f, 0.1f) + (GSVector4::cxpr(0.1f, 0.1f, 0.0f, 0.0f) * tex->GetScale())) :
		                                         GSVector4::cxpr(0.5f, 0.5f, 0.1f, 0.1f);

		const GSVector4 region_clamp = (GSVector4(clamp) + region_clamp_offset) / WH.xyxy();
		if (wms >= CLAMP_REGION_CLAMP)
		{
			m_conf.cb_ps.MinMax.x = (wms == CLAMP_REGION_CLAMP && !m_conf.ps.depth_fmt) ? region_clamp.x : region_repeat.x;
			m_conf.cb_ps.MinMax.z = (wms == CLAMP_REGION_CLAMP && !m_conf.ps.depth_fmt) ? region_clamp.z : region_repeat.z;
		}
		if (wmt >= CLAMP_REGION_CLAMP)
		{
			m_conf.cb_ps.MinMax.y = (wmt == CLAMP_REGION_CLAMP && !m_conf.ps.depth_fmt) ? region_clamp.y : region_repeat.y;
			m_conf.cb_ps.MinMax.w = (wmt == CLAMP_REGION_CLAMP && !m_conf.ps.depth_fmt) ? region_clamp.w : region_repeat.w;
		}
	}

	if (trilinear_manual)
	{
		m_conf.cb_ps.LODParams.x = static_cast<float>(m_context->TEX1.K) / 16.0f;
		m_conf.cb_ps.LODParams.y = static_cast<float>(1 << m_context->TEX1.L);
		m_conf.cb_ps.LODParams.z = static_cast<float>(m_lod.x); // Offset because first layer is m_lod, dunno if we can do better
		m_conf.cb_ps.LODParams.w = static_cast<float>(m_lod.y);
		m_conf.ps.manual_lod = 1;
	}
	else if (trilinear_auto)
	{
		tex->m_texture->GenerateMipmapsIfNeeded();
		m_conf.ps.automatic_lod = 1;
	}

	// TC Offset Hack
	m_conf.ps.tcoffsethack = m_userhacks_tcoffset;
	const GSVector4 tc_oh_ts = GSVector4(1 / 16.0f, 1 / 16.0f, m_userhacks_tcoffset_x, m_userhacks_tcoffset_y) / WH.xyxy();
	m_conf.cb_ps.TCOffsetHack = GSVector2(tc_oh_ts.z, tc_oh_ts.w);
	m_conf.cb_vs.texture_scale = GSVector2(tc_oh_ts.x, tc_oh_ts.y);

	// Only enable clamping in CLAMP mode. REGION_CLAMP will be done manually in the shader
	m_conf.sampler.tau = (wms == CLAMP_REPEAT && !target_region);
	m_conf.sampler.tav = (wmt == CLAMP_REPEAT && !target_region);
	if (shader_emulated_sampler)
	{
		m_conf.sampler.biln = 0;
		m_conf.ps.sw_aniso = 0;

		// Remove linear from trilinear, since we're doing the bilinear in the shader, and we only want this for mip selection.
		m_conf.sampler.triln = (trilinear >= static_cast<u8>(GS_MIN_FILTER::Linear_Mipmap_Nearest)) ?
		                           (trilinear - static_cast<u8>(GS_MIN_FILTER::Nearest_Mipmap_Nearest)) :
		                           0;
	}
	else
	{
		m_conf.sampler.biln = bilinear;
		// Aniso filtering doesn't work with textureLod so use texture (automatic_lod) instead.
		// Enable aniso only for triangles. Sprites are flat so aniso is likely useless (it would save perf for others primitives).
		const bool anisotropic = m_vt.m_primclass == GS_TRIANGLE_CLASS && !trilinear_manual;
		m_conf.ps.sw_aniso = anisotropic ? GSConfig.MaxAnisotropy : 0;
		m_conf.sampler.triln = trilinear;
		if (anisotropic && !trilinear_manual)
			m_conf.ps.automatic_lod = 1;
	}

	// clamp to base level if we're not providing or generating mipmaps
	// manual trilinear causes the chain to be uploaded, auto causes it to be generated
	m_conf.sampler.lodclamp = !(trilinear_manual || trilinear_auto);
}

__ri void GSRendererHW::HandleTextureHazards(const GSTextureCache::Target* rt, const GSTextureCache::Target* ds,
	const GSTextureCache::Source* tex, const TextureMinMaxResult& tmm, GSTextureCache::SourceRegion& source_region,
	bool& target_region, GSVector2i& unscaled_size, float& scale, GSDevice::RecycledTexture& src_copy)
{

	const int tex_diff = tex->m_from_target ? static_cast<int>(m_cached_ctx.TEX0.TBP0 - tex->m_from_target->m_TEX0.TBP0) : static_cast<int>(m_cached_ctx.TEX0.TBP0 - tex->m_TEX0.TBP0);
	const int frame_diff = rt ? static_cast<int>(m_cached_ctx.FRAME.Block() - rt->m_TEX0.TBP0) : 0;

	// Needs to be called everywhere we return early except tex is fb, or read only depth.
	auto HandleBarrierHazard = [&](bool src_empty) -> bool {
		// Feedback loops conditions explained:
		// RT: If texture barrier/multidraw fb copy is not supported we do an rt copy anyway in device
		// which is why we allow the conditions to pass with one barrier.
		// DS: If texture barrier/multidraw fb copy is not supported then we disable HandleBarrierHazard since DX12/VK
		// aren't setup to handle copies like dx11/gl are.

		if (rt && m_conf.tex == m_conf.rt)
		{
			m_conf.tex_hazard = GSHWDrawConfig::TEX_HAZARD_RT;
			if (m_prim_overlap == PRIM_OVERLAP_NO || src_empty || m_channel_shuffle || !g_gs_device->Features().feedback_loops())
				m_conf.require_one_barrier = true;
			else
				m_conf.require_full_barrier = true;

			return true;
		}
		else if (ds && m_conf.tex == m_conf.ds)
		{
			// Check if we have depth feedback, if we do then we need to make a copy as
			// GL/DX12 has issues with depth feedback and depth as rt will basically do the same.
			const bool no_depth_write = !m_cached_ctx.DepthWrite();
			if (g_gs_device->Features().test_and_sample_depth && no_depth_write)
			{
				return true;
			}
			else if (g_gs_device->Features().feedback_loops() && no_depth_write)
			{
				m_conf.tex_hazard = GSHWDrawConfig::TEX_HAZARD_DEPTH;
				if (m_prim_overlap == PRIM_OVERLAP_NO || src_empty || m_channel_shuffle)
					m_conf.require_one_barrier = true;
				else
					m_conf.require_full_barrier = true;

				return true;
			}
			else
			{
				return false;
			}
		}

		// No hazards detected.
		return true;
	};

	// Detect framebuffer read that will need special handling
	const GSTextureCache::Target* src_target = nullptr;
	if (!m_downscale_source || !tex->m_from_target)
	{
		if (rt && m_conf.tex == m_conf.rt)
		{
			// Can we read the framebuffer directly? (i.e. sample location matches up).
			if (CanUseTexIsFB(rt, tex, tmm) && !(m_channel_shuffle && tex_diff != frame_diff))
			{
				m_conf.tex = nullptr;
				m_conf.ps.tex_is_fb = true;
				if (m_prim_overlap == PRIM_OVERLAP_NO || !g_gs_device->Features().feedback_loops())
					m_conf.require_one_barrier = true;
				else
					m_conf.require_full_barrier = true;

				unscaled_size = rt->GetUnscaledSize();
				scale = rt->GetScale();
				return;
			}

			if (!m_channel_shuffle)
			{
				const GSVector4i src_box_rect = GSVector4i(m_vt.m_min.t.x, m_vt.m_min.t.y, m_vt.m_max.t.x, m_vt.m_max.t.y);
				const GSVector4i src_rect = src_box_rect + source_region.GetRect(rt->GetUnscaledSize().x, rt->GetUnscaledSize().y).xyxy();

				// If the two don't overlap, there's no need to copy.
				if (m_r.rintersect(src_rect).rempty())
				{
					if (HandleBarrierHazard(true))
					{
						unscaled_size = rt->GetUnscaledSize();
						scale = rt->GetScale();
						return;
					}
				}
			}
			GL_CACHE("HW: Source is render target, taking copy.");
			src_target = rt;
		}
		else if (ds && m_conf.tex == m_conf.ds)
		{
			// If this is our current Z buffer, we might not be able to read it directly if it's being written to.
			// Rather than leaving the backend to do it, we'll check it here.
			if ((!m_channel_shuffle || tex_diff == frame_diff) && !m_cached_ctx.DepthWrite())
			{
				// We need to make sure test_and_sample_depth is supported, otherwise we might still need a barrier/copy.
				if (HandleBarrierHazard(true))
				{
					// Safe to read!
					GL_CACHE("HW: Source is depth buffer, not writing, safe to read.");
					unscaled_size = ds->GetUnscaledSize();
					scale = ds->GetScale();
					return;
				}
			}

			if (!m_channel_shuffle)
			{
				const GSVector4i src_box_rect = GSVector4i(m_vt.m_min.t.x, m_vt.m_min.t.y, m_vt.m_max.t.x, m_vt.m_max.t.y);
				const GSVector4i src_rect = src_box_rect + source_region.GetRect(ds->GetUnscaledSize().x, ds->GetUnscaledSize().y).xyxy(); // 589 in the app: it is the depth that is read, and there may be no rt

				// If the two don't overlap, there's no need to copy.
				if (m_r.rintersect(src_rect).rempty())
				{
					if (HandleBarrierHazard(true))
					{
						unscaled_size = ds->GetUnscaledSize();
						scale = ds->GetScale();
						return;
					}
				}
			}

			// Can't safely read the depth buffer, so we need to take a copy of it.
			GL_CACHE("HW: Source is depth buffer, unsafe to read, taking copy.");
			src_target = ds;
		}
		else if (m_channel_shuffle && tex->m_from_target)
		{
			const int tex_page_h = ((m_vt.m_min.t.x + (m_cached_ctx.CLAMP.WMS == CLAMP_REGION_REPEAT ? m_cached_ctx.CLAMP.MAXU : 0)) / GSLocalMemory::m_psm[m_cached_ctx.TEX0.PSM].pgs.x);
			const int tex_page_v = ((m_vt.m_min.t.y + (m_cached_ctx.CLAMP.WMT == CLAMP_REGION_REPEAT ? m_cached_ctx.CLAMP.MAXV : 0)) / GSLocalMemory::m_psm[m_cached_ctx.TEX0.PSM].pgs.y);
			const int frame_page_h = m_r.x / GSLocalMemory::m_psm[m_cached_ctx.FRAME.PSM].pgs.x;
			const int frame_page_v = m_r.y / GSLocalMemory::m_psm[m_cached_ctx.FRAME.PSM].pgs.y;

			if (tex_diff == frame_diff && tex_page_h == frame_page_h && tex_page_v == frame_page_v)
				return;

			src_target = tex->m_from_target;
		}
		else
		{
			// No match.
			return;
		}
	}
	else
		src_target = tex->m_from_target;

	// We need to copy. Try to cut down the source range as much as possible so we don't copy texels we're not reading.
	const GSVector2i& src_unscaled_size = src_target->GetUnscaledSize();
	const GSVector4i src_bounds = src_target->GetUnscaledRect();
	GSVector4i copy_range = GSVector4i::zero();
	GSVector2i copy_size = GSVector2i(0);
	GSVector2i copy_dst_offset = GSVector2i(0);
	// Shuffles take the whole target. This should've already been halved.
	// We can't partially copy depth targets in DirectX, and GL/Vulkan should use the direct read above.
	// Restricting it also breaks Tom and Jerry...
	if (m_downscale_source || m_channel_shuffle || tex->m_texture->IsDepthLike())
	{
		if (m_channel_shuffle)
		{
			// Just make it the size of the RT, since it will be making a new target every draw (most likely) it saves making 130 new targets and drown
			copy_size.x = rt->m_unscaled_size.x;
			copy_size.y = rt->m_unscaled_size.y;
			copy_range.x = copy_range.y = 0;
			copy_range.z = std::min(m_r.width() + 1, copy_size.x);
			copy_range.w = std::min(m_r.height() + 1, copy_size.y);
		}
		else
		{
			copy_range = src_bounds;
			copy_size = src_unscaled_size;
		}

		const int tex_page_h = m_vt.m_min.t.x / GSLocalMemory::m_psm[m_cached_ctx.TEX0.PSM].pgs.x;
		const int tex_page_v = m_vt.m_min.t.y / GSLocalMemory::m_psm[m_cached_ctx.TEX0.PSM].pgs.y;
		const int frame_page_h = m_r.x / GSLocalMemory::m_psm[m_cached_ctx.FRAME.PSM].pgs.x;
		const int frame_page_v = m_r.y / GSLocalMemory::m_psm[m_cached_ctx.FRAME.PSM].pgs.y;
		if (m_channel_shuffle && (tex_diff || frame_diff || tex_page_h != frame_page_h || tex_page_v != frame_page_v))
		{
			const int clamp_horizontal_page_offset = m_cached_ctx.CLAMP.WMS == CLAMP_REGION_REPEAT ? (m_cached_ctx.CLAMP.MAXU / GSLocalMemory::m_psm[m_cached_ctx.TEX0.PSM].pgs.x) : 0;
			const int clamp_vertical_page_offset = m_cached_ctx.CLAMP.WMT == CLAMP_REGION_REPEAT ? (m_cached_ctx.CLAMP.MAXV / GSLocalMemory::m_psm[m_cached_ctx.TEX0.PSM].pgs.y) : 0;
			const int page_offset = ((m_cached_ctx.TEX0.TBP0 - src_target->m_TEX0.TBP0) >> 5) + clamp_horizontal_page_offset + clamp_vertical_page_offset;
			const GSVector2i draw_offset = GSVector2i((static_cast<int>(m_vt.m_min.t.x) / GSLocalMemory::m_psm[m_cached_ctx.TEX0.PSM].pgs.x) * GSLocalMemory::m_psm[m_cached_ctx.FRAME.PSM].pgs.x,
											(static_cast<int>(m_vt.m_min.t.y) / GSLocalMemory::m_psm[m_cached_ctx.TEX0.PSM].pgs.y) * GSLocalMemory::m_psm[m_cached_ctx.FRAME.PSM].pgs.y);
			const int horizontal_offset = ((page_offset % src_target->m_TEX0.TBW) * GSLocalMemory::m_psm[src_target->m_TEX0.PSM].pgs.x) + draw_offset.x;
			const int vertical_offset = ((page_offset / src_target->m_TEX0.TBW) * GSLocalMemory::m_psm[src_target->m_TEX0.PSM].pgs.y) + draw_offset.y;

			if (HandleBarrierHazard(false) || (rt != tex->m_from_target && ds != tex->m_from_target))
			{
				m_conf.cb_ps.ChannelShuffleOffset = GSVector2((horizontal_offset - m_r.x) * tex->GetScale(), (vertical_offset - m_r.y) * tex->GetScale());
				target_region = false;
				source_region.bits = 0;

				unscaled_size = src_target->GetUnscaledSize();
				scale = src_target->GetScale();
				return;
			}
			else
			{
				copy_range.x += horizontal_offset;
				copy_range.y += vertical_offset;
				copy_range.z += horizontal_offset;
				copy_range.w += vertical_offset;

				GSVector4i::storel(&copy_dst_offset, copy_range);

				if (!m_channel_shuffle)
				{
					copy_size.y -= vertical_offset;
					copy_size.x -= horizontal_offset;
				}
				target_region = false;
				source_region.bits = 0;
				//copied_rt = tex->m_from_target != nullptr;
				if (m_in_target_draw && (page_offset || frame_diff))
				{
					copy_range.z = copy_range.x + m_r.width();
					copy_range.w = copy_range.y + m_r.height();

					if (tex_diff != frame_diff)
					{
						GSVector4i::storel(&copy_dst_offset, m_r);
					}
				}

				copy_range.z = std::min(copy_range.z, src_target->m_unscaled_size.x);
				copy_range.w = std::min(copy_range.w, src_target->m_unscaled_size.y);
			}
		}
		else
		{
			GSVector4i::storel(&copy_dst_offset, copy_range);
		}
	}
	else
	{
		// If we're using TW/TH-based sizing, take the size from TEX0, not the target.
		const GSVector2i tex_size = GSVector2i(1 << m_cached_ctx.TEX0.TW, 1 << m_cached_ctx.TEX0.TH);
		copy_size.x = std::min(tex_size.x, src_unscaled_size.x);
		copy_size.y = std::min(tex_size.y, src_unscaled_size.y);

		// Use the texture min/max to get the copy range if not reinterpreted.
		if (m_texture_shuffle || m_channel_shuffle)
			copy_range = GSVector4i::loadh(copy_size);
		else
			copy_range = tmm.coverage;

		// Texture size above might be invalid (Timesplitters 2), extend if needed.
		if (m_cached_ctx.CLAMP.WMS >= CLAMP_REGION_CLAMP && copy_range.z > copy_size.x)
			copy_size.x = src_unscaled_size.x;
		if (m_cached_ctx.CLAMP.WMT >= CLAMP_REGION_CLAMP && copy_range.w > copy_size.y)
			copy_size.y = src_unscaled_size.y;

		// Apply target region offset.
		// TODO: Shrink the output texture to only the copy size.
		// Currently there's precision issues when using point sampling with normalized coordinates.
		// Once we move those over to texelFetch(), we should be able to shrink the size of the copy textures.
		if (target_region)
		{
			// Create a new texture using only the carved out region. Might save a bit of GPU time if we're lucky.
			const GSVector4i src_offset = GSVector4i(source_region.GetMinX(), source_region.GetMinY()).xyxy();
			copy_range += src_offset;
			copy_range = copy_range.rintersect(source_region.GetRect(src_unscaled_size.x, src_unscaled_size.y));
			GL_CACHE("HW: Applying target region at copy: %dx%d @ %d,%d => %d,%d", copy_range.width(), copy_range.height(),
				tmm.coverage.x, tmm.coverage.y, copy_range.x, copy_range.y);

			// Remove target region flag, we don't need to offset the coordinates anymore.
			source_region = {};
			target_region = false;

			// Make sure it's not out of the source's bounds.
			copy_range = copy_range.rintersect(src_bounds);

			// Unapply the region offset for the destination coordinates.
			const GSVector4i dst_range = copy_range - src_offset;
			GSVector4i::storel(&copy_dst_offset, dst_range);

			// We shouldn't need a larger texture because of the TS2 check above, but just in case.
			GSVector4i::storel(&copy_size, GSVector4i(copy_size).max_i32(dst_range.zwzw()));
		}
		else
		{
			// TODO: We also could use source region here to offset the coordinates.
			copy_range = copy_range.rintersect(src_bounds);
			GSVector4i::storel(&copy_dst_offset, copy_range);
		}
	}

	if (copy_range.rempty())
	{
		// Reading outside of the RT range.
		GL_CACHE("HW: ERROR: Reading outside of the RT range, using null texture.");
		unscaled_size = GSVector2i(1, 1);
		scale = 1.0f;
		m_conf.tex = nullptr;
		m_conf.ps.tfx = 4;
		return;
	}

	unscaled_size = copy_size;
	scale = m_downscale_source ? 1.0f : src_target->GetScale();
	GL_CACHE("HW: Copy size: %dx%d, range: %d,%d -> %d,%d (%dx%d) @ %.1f", copy_size.x, copy_size.y, copy_range.x,
		copy_range.y, copy_range.z, copy_range.w, copy_range.width(), copy_range.height(), scale);

	const GSVector2i scaled_copy_size = GSVector2i(static_cast<int>(std::ceil(static_cast<float>(copy_size.x) * scale)),
		static_cast<int>(std::ceil(static_cast<float>(copy_size.y) * scale)));
	const bool clear = src_target->m_texture->IsRenderTarget();
	src_copy.reset(g_gs_device->CreateCompatible(src_target->m_texture, scaled_copy_size, clear));
	if (!src_copy) [[unlikely]]
	{
		Console.Error("HW: Failed to allocate %dx%d texture for hazard copy", scaled_copy_size.x, scaled_copy_size.y);
		m_conf.tex = nullptr;
		m_conf.ps.tfx = 4;
		return;
	}

	if (m_downscale_source)
	{
		// Can't use box filtering on depth (yet), or fractional scales.
		if (src_target->m_texture->IsDepthStencil() || std::floor(src_target->GetScale()) != src_target->GetScale())
		{
			GSVector4 src_rect = GSVector4(tmm.coverage) / GSVector4(GSVector4i::loadh(src_unscaled_size).zwzw());
			const GSVector4 dst_rect = GSVector4(tmm.coverage);
			g_gs_device->StretchRectAuto(src_target->m_texture, src_rect, src_copy.get(), dst_rect, Nearest);
		}
		else
		{
			// When using native HPO, the top-left column/row of pixels are often not drawn. Clamp these away to avoid sampling black,
			// causing bleeding into the edges of the downsampled texture.
			const u32 downsample_factor = static_cast<u32>(src_target->GetScale());
			const GSVector2i clamp_min = (GSConfig.UserHacks_HalfPixelOffset != GSHalfPixelOffset::Native) ?
			                                 GSVector2i(0, 0) :
			                                 GSVector2i(downsample_factor, downsample_factor);
			GSVector4i copy_rect = tmm.coverage;
			if (target_region)
			{
				copy_rect += GSVector4i(source_region.GetMinX(), source_region.GetMinY()).xyxy();
			}
			const GSVector4 dRect = GSVector4((copy_rect + GSVector4i(-1, 1).xxyy()).rintersect(src_target->GetUnscaledRect()));
			g_gs_device->FilteredDownsampleTexture(src_target->m_texture, src_copy.get(), downsample_factor, clamp_min, dRect);
		}
	}
	else
	{
		const GSVector4i offset = copy_range - GSVector4i(copy_dst_offset).xyxy();
		// Adjust for bilinear, must be done after calculating offset.
		copy_range.x -= 1;
		copy_range.y -= 1;
		copy_range.z += 1;
		copy_range.w += 1;
		copy_range = copy_range.rintersect(src_bounds);

		const GSVector4 src_rect = GSVector4(copy_range) / GSVector4(src_unscaled_size).xyxy();
		const GSVector4 dst_rect = (GSVector4(copy_range) - GSVector4(offset).xyxy()) * scale;

		g_gs_device->StretchRectAuto(src_target->m_texture, src_rect, src_copy.get(), dst_rect, Nearest);
	}
	m_conf.tex = src_copy.get();
}

bool GSRendererHW::CanUseTexIsFB(const GSTextureCache::Target* rt, const GSTextureCache::Source* tex,
	const TextureMinMaxResult& tmm)
{
	// Minimum blending -> we can't use tex-is-fb.
	if (GSConfig.AccurateBlendingUnit == AccBlendLevel::Minimum)
	{
		GL_CACHE("HW: Disabling tex-is-fb due to minimum blending.");
		return false;
	}

	// the texture is offset, and the frame isn't also offset, we can't do this.
	if (tex->GetRegion().HasX() || tex->GetRegion().HasY())
	{
		if (m_cached_ctx.FRAME.Block() != m_cached_ctx.TEX0.TBP0)
			return false;
	}

	// If it's a channel shuffle, tex-is-fb should be fine.
	if (m_channel_shuffle)
	{
		GL_CACHE("HW: Enabling tex-is-fb for channel shuffle.");
		return true;
	}

	// If it's a channel shuffle, tex-is-fb is always fine.
	if (m_texture_shuffle)
	{
		// We can't do tex is FB if the source and destination aren't pointing to the same bit of texture.
		if (floor(abs(m_vt.m_min.t.y) + tex->m_region.GetMinY()) != floor(abs(m_vt.m_min.p.y)))
			return false;

		if (abs(floor(abs(m_vt.m_min.t.x) + tex->m_region.GetMinX()) - floor(abs(m_vt.m_min.p.x))) > 16)
			return false;

		GL_CACHE("HW: Enabling tex-is-fb for texture shuffle.");
		return true;
	}

	// No barriers -> we can't use tex-is-fb when there's overlap.
	if (!g_gs_device->Features().feedback_loops() && m_prim_overlap != PRIM_OVERLAP_NO)
	{
		GL_CACHE("HW: Disabling tex-is-fb due to no barriers.");
		return false;
	}

	static constexpr auto check_clamp = [](u32 clamp, u32 min, u32 max, s32 tmin, s32 tmax) {
		if (clamp == CLAMP_REGION_CLAMP)
		{
			if (tmin < static_cast<s32>(min) || tmax > static_cast<s32>(max + 1))
			{
				GL_CACHE("HW: Disabling tex-is-fb due to REGION_CLAMP [%d, %d] with TMM of [%d, %d]", min, max, tmin, tmax);
				return false;
			}
		}
		else if (clamp == CLAMP_REGION_REPEAT)
		{
			const u32 req_tbits = (tmax > 1) ? (std::bit_ceil(static_cast<u32>(tmax - 1)) - 1) : 0x1;
			if ((min & req_tbits) != req_tbits)
			{
				GL_CACHE("HW: Disabling tex-is-fb due to REGION_REPEAT [%d, %d] with TMM of [%d, %d] and tbits of %d",
					min, max, tmin, tmax, req_tbits);
				return false;
			}
		}

		return true;
	};
	if (!check_clamp(
			m_cached_ctx.CLAMP.WMS, m_cached_ctx.CLAMP.MINU, m_cached_ctx.CLAMP.MAXU, tmm.coverage.x, tmm.coverage.z) ||
		!check_clamp(
			m_cached_ctx.CLAMP.WMT, m_cached_ctx.CLAMP.MINV, m_cached_ctx.CLAMP.MAXV, tmm.coverage.y, tmm.coverage.w))
	{
		return false;
	}

	// Texture is actually the frame buffer. Stencil emulation to compute shadow (Jak series/tri-ace game)
	// Will hit the "m_ps_sel.tex_is_fb = 1" path in the draw
	const bool is_quads = (m_vt.m_primclass == GS_SPRITE_CLASS || m_prim_overlap == PRIM_OVERLAP_NO);
	if (is_quads)
	{
		// No bilinear for tex-is-fb.
		if (m_vt.IsLinear())
		{
			GL_CACHE("HW: Disabling tex-is-fb due to bilinear sampling.");
			return false;
		}

		// Can't do tex-is-fb if paletted and we're not a shuffle (C32 -> P8).
		// This one shouldn't happen anymore, because all conversion should be done already.
		const GSLocalMemory::psm_t& tex_psm = GSLocalMemory::m_psm[tex->m_TEX0.PSM];
		const GSLocalMemory::psm_t& rt_psm = GSLocalMemory::m_psm[rt->m_TEX0.PSM];
		if (tex_psm.pal > 0 && tex_psm.bpp < rt_psm.bpp)
		{
			GL_CACHE("HW: Enabling tex-is-fb for palette conversion.");
			return true;
		}

		// Make sure that we're not sampling away from the area we're rendering.
		// We need to take the absolute here, because Beyond Good and Evil undithers itself using a -1,-1 offset.
		const GSVector4 diff(m_vt.m_min.p.upld(m_vt.m_max.p) - m_vt.m_min.t.upld(m_vt.m_max.t));
		GL_CACHE("HW: Coord diff: %f,%f", diff.x, diff.y);
		if ((diff.abs() < GSVector4(1.0f)).alltrue())
		{
			GL_CACHE("HW: Enabling tex-is-fb for sampling from rendered texel.");
			return true;
		}

		GL_CACHE("HW: Disabling tex-is-fb due to coord diff too large.");
		return false;
	}

	if (m_vt.m_primclass == GS_TRIANGLE_CLASS)
	{
		// This pattern is used by several games to emulate a stencil (shadow)
		// Ratchet & Clank, Jak do alpha integer multiplication (tfx) which is mostly equivalent to +1/-1
		// Tri-Ace (Star Ocean 3/RadiataStories/VP2) uses a palette to handle the +1/-1
		// Update: This isn't really needed anymore, if you use autoflush, however there's a reasonable speed impact (about 30%) in not using this.
		// Added the diff check to make sure it's reading the same data seems to be fine for Jak, VP2, Star Ocean, without breaking X2: Wolverine, which broke without that check.
		const GSVector4 diff(m_vt.m_min.p.upld(m_vt.m_max.p) - m_vt.m_min.t.upld(m_vt.m_max.t));
		if (m_cached_ctx.FRAME.FBMSK == 0x00FFFFFF && (diff.abs() < GSVector4(1.0f)).alltrue())
		{
			GL_CACHE("HW: Elabling tex-is-fb hack for Jak.");
			return true;
		}

		GL_CACHE("HW: Disabling tex-is-fb tue to triangle draw.");
		return false;
	}

	return false;
}

void GSRendererHW::GetAlphaTestConfigPS(const u32 atst, const u8 aref, const bool invert_test, PS_ATST& ps_atst_out, float& aref_out)
{
	static const u32 inverted_atst[] = {
		ATST_ALWAYS,
		ATST_NEVER,
		ATST_GEQUAL,
		ATST_GREATER,
		ATST_NOTEQUAL,
		ATST_LESS,
		ATST_LEQUAL,
		ATST_EQUAL
	};

	constexpr float small_val = 0x100p-23f;

	switch (invert_test ? inverted_atst[atst] : atst)
	{
		case ATST_LESS:
			aref_out = static_cast<float>(aref) - small_val;
			ps_atst_out = PS_ATST::LEQUAL;
			break;
		case ATST_LEQUAL:
			aref_out = static_cast<float>(aref) - small_val + 1.0f;
			ps_atst_out = PS_ATST::LEQUAL;
			break;
		case ATST_GEQUAL:
			aref_out = static_cast<float>(aref) - small_val;
			ps_atst_out = PS_ATST::GEQUAL;
			break;
		case ATST_GREATER:
			aref_out = static_cast<float>(aref) - small_val + 1.0f;
			ps_atst_out = PS_ATST::GEQUAL;
			break;
		case ATST_EQUAL:
			aref_out = static_cast<float>(aref);
			ps_atst_out = PS_ATST::EQUAL;
			break;
		case ATST_NOTEQUAL:
			aref_out = static_cast<float>(aref);
			ps_atst_out = PS_ATST::NOTEQUAL;
			break;
		case ATST_NEVER:
		case ATST_ALWAYS:
		default:
			ps_atst_out = PS_ATST::NONE;
			break;
	}
}

void GSRendererHW::EmulateAlphaTest(DATEOptions& date_options)
{
	const GSDevice::FeatureSupport& features = g_gs_device->Features();

	if (!m_cached_ctx.TEST.ATE)
	{
		GL_INS("HW: Alpha test disabled");
		m_conf.alpha_test = GSHWDrawConfig::AlphaTestMode::NONE;
		return;
	}

	GL_PUSH("HW: Alpha test config (1)");

	// Temp pixel shader constants for the setup.
	PS_ATST ps_atst;
	float ps_aref;

	u32 atst = m_cached_ctx.TEST.ATST;
	u32 afail = m_cached_ctx.TEST.GetAFAIL(m_cached_ctx.FRAME.PSM);
	u8 aref = m_cached_ctx.TEST.AREF;
	const bool zwe = m_cached_ctx.DepthWrite();

	// First make some simplifications.
	if (afail == AFAIL_RGB_ONLY && !m_conf.colormask.wa)
		afail = AFAIL_FB_ONLY;

	if (!zwe && !m_conf.colormask.wrgba)
		atst = ATST_NEVER;

	if ((afail == AFAIL_FB_ONLY && !zwe) ||
		(afail == AFAIL_RGB_ONLY && !m_conf.colormask.wa && !zwe) ||
		(afail == AFAIL_ZB_ONLY && !m_conf.colormask.wrgba))
	{
		// Failing alpha test is a NOP.
		atst = ATST_ALWAYS;
	}

	if ((afail == AFAIL_FB_ONLY && !m_conf.colormask.wrgba) ||
		(afail == AFAIL_RGB_ONLY && (!(m_conf.colormask.wrgba & 7))) ||
		(afail == AFAIL_ZB_ONLY && !zwe))
	{
		// Failing alpha test discards both color/depth.
		afail = AFAIL_KEEP;
	}

	m_cached_ctx.TEST.ATST = atst;
	m_cached_ctx.TEST.AFAIL = afail;
	GL_INS("Using: ATST = %s, AFAIL = %s", GSUtil::GetATSTName(atst), GSUtil::GetAFAILName(afail));

	if (atst == ATST_ALWAYS)
	{
		GL_INS("Alpha test: ALWAYS (disable)");
		m_cached_ctx.TEST.ATE = false;
		m_conf.alpha_test = GSHWDrawConfig::AlphaTestMode::NONE;
		return;
	}

	if (atst == ATST_NEVER)
	{
		GL_INS("Alpha test: NEVER single pass (accurate)");
		m_conf.alpha_test = GSHWDrawConfig::AlphaTestMode::NEVER;
		return;
	}

	if (afail == AFAIL_KEEP)
	{
		// Accurate alpha test by discarding failing pixels.
		GL_INS("Alpha test: AFAIL discard (accurate)");
		GetAlphaTestConfigPS(atst, aref, false, ps_atst, ps_aref);
		m_conf.ps.atst = ps_atst;
		m_conf.cb_ps.FogColor_AREF.a = ps_aref;
		m_conf.ps.afail = PS_AFAIL::KEEP;
		m_conf.alpha_test = GSHWDrawConfig::AlphaTestMode::KEEP;
		return;
	}

	// If true, the result of the Z test and output Z does NOT depend on overlapping Z writes to the same pixel.
	const bool independent_z =
		(m_cached_ctx.TEST.ZTST == ZTST_GEQUAL && m_vt.m_eq.z) ||
		(m_cached_ctx.TEST.ZTST == ZTST_ALWAYS) ||
		!zwe ||
		(m_prim_overlap == PRIM_OVERLAP_NO);

	// If true, the written RGB does NOT depend on overlapping alpha writes to the same pixel
	const bool independent_rgb =
		(m_context->ALPHA.C != ALPHA_C_AD) ||
		!m_conf.colormask.wa ||
		(m_prim_overlap == PRIM_OVERLAP_NO);

	// Flags to determine if we can achieve full accuracy with less passes.
	const bool simple_fb_only = (afail == AFAIL_FB_ONLY) && independent_z;
	const bool simple_rgb_only = (afail == AFAIL_RGB_ONLY) && independent_z && independent_rgb;
	const bool simple_zb_only = (afail == AFAIL_ZB_ONLY) && independent_z;

	// Determine where RT and/or depth are needed for the feedback methods.
	const bool afail_needs_rt = (afail == AFAIL_ZB_ONLY) || (afail == AFAIL_RGB_ONLY);
	const bool afail_needs_depth = (afail == AFAIL_FB_ONLY || afail == AFAIL_RGB_ONLY) && zwe;

	// Determine whether the feedback methods require a single pass.
	const bool feedback_one_pass = simple_fb_only || simple_rgb_only || simple_zb_only;
	
	// If we already have the required barriers for the accurate feedback path.
	const bool free_barrier_feedback =
		((m_conf.require_one_barrier && feedback_one_pass) || m_conf.require_full_barrier) &&
		features.feedback_loops() &&
		(!afail_needs_depth || m_conf.ps.IsFeedbackLoopDepth());

	// Determine if we can use FB-fetch for color only feedback.
	const bool free_fbfetch_feedback = features.framebuffer_fetch && !afail_needs_depth;

	// Determine if we have the correct features for depth feedback.
	const bool depth_feedback_supported = features.feedback_loops();

	// We need depth feedback but do not have the correct features.
	const bool avoid_feedback = afail_needs_depth && !depth_feedback_supported;

	// Prefer feedback method only if it's free (color only feedback) or enabled.
	const bool prefer_feedback = free_barrier_feedback || free_fbfetch_feedback ||
	                             GSConfig.HWAccurateAlphaTest;

	// The simple cases can be handle accurately in two passes so no point
	// in requiring barriers if they are not already required.
	const bool prefer_two_pass = !(free_fbfetch_feedback || free_barrier_feedback) &&
	                             (simple_fb_only || simple_rgb_only || simple_zb_only);
	
	if (prefer_feedback && !prefer_two_pass && !avoid_feedback)
	{
		// Use RT and/or depth sampling for accurate AFAIL in the shader.
		GL_INS("Alpha test with RT/depth feedback (accurate)");
		GetAlphaTestConfigPS(atst, aref, false, ps_atst, ps_aref);
		m_conf.ps.atst = ps_atst;
		m_conf.cb_ps.FogColor_AREF.a = ps_aref;
		m_conf.ps.afail = static_cast<PS_AFAIL>(afail);

		if ((afail_needs_rt || afail_needs_depth) && features.feedback_loops())
		{
			m_conf.require_one_barrier |= feedback_one_pass;
			m_conf.require_full_barrier |= !feedback_one_pass;
		}

		if (afail_needs_depth)
		{
			pxAssert(zwe);

			// Let the pipeline know we need depth feedback with RGB_ONLY.
			if (afail == AFAIL_RGB_ONLY)
				m_conf.ps.afail = PS_AFAIL::RGB_ONLY_SW_Z;
		}
		else
		{
			// Should have early exited
			pxAssert(afail != AFAIL_FB_ONLY);
		}

		ConfigureDepthFeedback(); // Enable barriers/SW depth test if needed.

		m_conf.alpha_test = GSHWDrawConfig::AlphaTestMode::FEEDBACK;
	}
	else if (simple_fb_only)
	{
		// First pass is to update color; second pass is to update Z.
		GL_INS("Alpha test: RGBA then Z (accurate)");

		m_conf.alpha_test = GSHWDrawConfig::AlphaTestMode::SIMPLE_FB_ONLY;
	}
	else if (simple_rgb_only)
	{
		// First pass is to update color; second pass is to update Z;
		GL_INS("Alpha test: RGBA (A with dual-source blend), then Z (accurate)");

		// Tells shader to use dual source blending AFAIL on first pass.
		GetAlphaTestConfigPS(atst, aref, false, ps_atst, ps_aref);
		m_conf.ps.atst = ps_atst;
		m_conf.cb_ps.FogColor_AREF.a = ps_aref;
		m_conf.ps.afail = PS_AFAIL::RGB_ONLY_DSB;
		m_conf.ps.no_color1 = false;

		// Swap stencil DATE for PrimID DATE, for both Z on and off cases.
		// Because we're making some pixels pass, but not updating A, the stencil won't be synced.
		if (date_options.enabled && !date_options.barrier && features.primitive_id)
		{
			if (!date_options.primid)
				GL_INS("Alpha test: Swap stencil DATE for PrimID, due to AFAIL");

			date_options.stencil_one = false;
			date_options.primid = true;
		}

		// The actual blend setup will be done later after determining blending.

		m_conf.alpha_test = GSHWDrawConfig::AlphaTestMode::SIMPLE_RGB_ONLY;
	}
	else
	{
		// Use pass/fail method. Accurate for simple ZB_ONLY, otherwise may be inaccurate.
		GL_INS("Alpha test: Two pass with pass/fail");

		// Enable alpha test and discard failing fragments on first pass.
		GetAlphaTestConfigPS(atst, aref, false, ps_atst, ps_aref);
		m_conf.ps.atst = ps_atst;
		m_conf.cb_ps.FogColor_AREF.a = ps_aref;
		m_conf.ps.afail = PS_AFAIL::KEEP;
		m_conf.alpha_test = GSHWDrawConfig::AlphaTestMode::PASS_THEN_FAIL;
	}
}

void GSRendererHW::EmulateAlphaTestSecondPass()
{
	if (!GSHWDrawConfig::HasAlphaTestSecondPass(m_conf.alpha_test))
	{
		return;
	}

	GL_PUSH("HW: Alpha test config (2)");

	const u32 atst = m_cached_ctx.TEST.ATST;
	const u32 afail = m_cached_ctx.TEST.AFAIL;
	const u32 aref = m_cached_ctx.TEST.AREF;

	// Temp variables for PS config.
	PS_ATST ps_atst;
	float ps_aref;

	std::memcpy(&m_conf.alpha_second_pass.ps, &m_conf.ps, sizeof(m_conf.ps));
	std::memcpy(&m_conf.alpha_second_pass.colormask, &m_conf.colormask, sizeof(m_conf.colormask));
	std::memcpy(&m_conf.alpha_second_pass.depth, &m_conf.depth, sizeof(m_conf.depth));

	if (m_conf.alpha_test == GSHWDrawConfig::AlphaTestMode::SIMPLE_FB_ONLY ||
		m_conf.alpha_test == GSHWDrawConfig::AlphaTestMode::SIMPLE_RGB_ONLY)
	{
		// Two pass methods to process RGBA then Z. Always accurate.

		m_conf.depth.zwe = false; // Disable Z write on first pass

		m_conf.alpha_second_pass.colormask.wrgba = false; // Disable color write on second pass

		// Only need a second pass if Z is written.
		if (m_conf.alpha_second_pass.depth.zwe)
		{
			// Enable alpha test on second pass and discard failing fragments.
			GetAlphaTestConfigPS(atst, aref, false, ps_atst, ps_aref);
			m_conf.alpha_second_pass.enable = true;
			m_conf.alpha_second_pass.ps.atst = ps_atst;
			m_conf.alpha_second_pass.ps_aref = ps_aref;
			m_conf.alpha_second_pass.ps.afail = PS_AFAIL::KEEP;
		}

		// Setup for RBG_ONLY dual source blend selection
		if (m_conf.alpha_test == GSHWDrawConfig::AlphaTestMode::SIMPLE_RGB_ONLY)
		{
			pxAssert(!m_conf.ps.no_color1); // Make sure dual source blend didn't accidentally get disabled.
			if (!m_conf.blend.enable)
			{
				m_conf.blend = GSHWDrawConfig::BlendState(true, GSDevice::CONST_ONE, GSDevice::CONST_ZERO,
					GSDevice::OP_ADD, GSDevice::SRC1_ALPHA, GSDevice::INV_SRC1_ALPHA, false, 0);
			}
			else
			{
				if (m_conf.blend_multi_pass.enable)
				{
					m_conf.blend_multi_pass.blend.src_factor_alpha = GSDevice::SRC1_ALPHA;
					m_conf.blend_multi_pass.blend.dst_factor_alpha = GSDevice::INV_SRC1_ALPHA;
				}
				else
				{
					m_conf.blend.src_factor_alpha = GSDevice::SRC1_ALPHA;
					m_conf.blend.dst_factor_alpha = GSDevice::INV_SRC1_ALPHA;
				}
			}
		}
	}
	else
	{
		// Pass-then-fail method or NEVER.

		// Determine the write mask for fragments on each pass.
		if (afail == AFAIL_FB_ONLY)
		{
			// Disable Z write on second pass
			m_conf.alpha_second_pass.depth.zwe = false;
		}
		else if (afail == AFAIL_ZB_ONLY)
		{
			m_conf.alpha_second_pass.colormask.wrgba = 0; // Disable color write on second pass
		}
		else if (afail == AFAIL_RGB_ONLY)
		{
			// Disable Z write on second pass
			m_conf.alpha_second_pass.depth.zwe = false;

			m_conf.alpha_second_pass.colormask.wrgba = m_conf.colormask.wrgba & 7; // Disable A write on second pass
		}

		// Only enable second pass if color or Z is written.
		if (m_conf.alpha_second_pass.colormask.wrgba || m_conf.alpha_second_pass.depth.zwe)
		{
			// Enable alpha test and discard passing fragments on second pass.
			GetAlphaTestConfigPS(atst, aref, true, ps_atst, ps_aref);
			m_conf.alpha_second_pass.enable = true;
			m_conf.alpha_second_pass.ps.atst = ps_atst;
			m_conf.alpha_second_pass.ps_aref = ps_aref;
			m_conf.alpha_second_pass.ps.afail = PS_AFAIL::KEEP;
		}
	}

	if (m_conf.alpha_second_pass.enable)
	{
		pxAssertRel(m_conf.alpha_second_pass.colormask.wrgba || m_conf.alpha_second_pass.depth.zwe,
			"Alpha second pass has no color/depth write.");
	}

	// Some housekeeping for the first pass.
	if (!m_conf.depth.zwe)
	{
		m_conf.ps.DisableDepthOutput();
	}

	// Some housekeeping for the second pass.
	if (m_conf.alpha_second_pass.colormask.wrgba == 0)
	{
		m_conf.alpha_second_pass.ps.DisableColorOutput();
	}
	if (!m_conf.alpha_second_pass.depth.zwe)
	{
		m_conf.alpha_second_pass.ps.DisableDepthOutput();
	}
	if (m_conf.IsFeedbackLoopRT(m_conf.alpha_second_pass.ps) || m_conf.IsFeedbackLoopDepth(m_conf.alpha_second_pass.ps))
	{
		m_conf.alpha_second_pass.require_one_barrier = m_conf.require_one_barrier;
		m_conf.alpha_second_pass.require_full_barrier = m_conf.require_full_barrier;
	}

	// Finally, if the first pass is never used do only the second pass.
	if (!(m_conf.colormask.wrgba || m_conf.depth.zwe))
	{
		std::memcpy(&m_conf.ps, &m_conf.alpha_second_pass.ps, sizeof(m_conf.ps));
		std::memcpy(&m_conf.colormask, &m_conf.alpha_second_pass.colormask, sizeof(m_conf.colormask));
		std::memcpy(&m_conf.depth, &m_conf.alpha_second_pass.depth, sizeof(m_conf.depth));
		m_conf.cb_ps.FogColor_AREF.a = m_conf.alpha_second_pass.ps_aref;
		m_conf.alpha_second_pass.enable = false;
	}

	// If the alpha test prevents all writes, abort the draw.
	if (!(m_conf.colormask.wrgba || m_conf.depth.zwe))
		m_conf.alpha_test = GSHWDrawConfig::AlphaTestMode::ABORT_DRAW;
}

// Setup barriers and/or SW depth testing for depth feedback.
void GSRendererHW::ConfigureDepthFeedback(bool rov_depth)
{
	if (m_conf.ps.IsFeedbackLoopDepth() || rov_depth)
	{
		const GSDevice::FeatureSupport& features = g_gs_device->Features();

		// We need barriers for the feedback (except with ROV).
		if (features.feedback_loops() && !rov_depth)
		{
			m_conf.require_one_barrier |= (m_prim_overlap == PRIM_OVERLAP_NO);
			m_conf.require_full_barrier |= (m_prim_overlap != PRIM_OVERLAP_NO);
		}
		
		// We need to do SW depth testing if it's used.
		if (m_cached_ctx.DepthRead())
		{
			GL_INS("HW: Enable SW depth test and disable HW.");
			m_conf.ps.ztst = m_cached_ctx.TEST.ZTST; // Enable SW Z test.
			m_conf.depth.ztst = ZTST_ALWAYS; // Disable HW Z test.
		}
	}
}

void GSRendererHW::CleanupDraw(bool invalidate_temp_src)
{
	// Remove any RT source.
	if (invalidate_temp_src)
		g_texture_cache->InvalidateTemporarySource();
	// Restore Scissor.
	m_context->UpdateScissor();

	// Restore offsets.
	if ((m_context->FRAME.U32[0] ^ m_cached_ctx.FRAME.U32[0]) & 0x3f3f01ff)
		m_context->offset.fb = m_mem.GetOffset(m_context->FRAME.Block(), m_context->FRAME.FBW, m_context->FRAME.PSM);
	if ((m_context->ZBUF.U32[0] ^ m_cached_ctx.ZBUF.U32[0]) & 0x3f0001ff)
		m_context->offset.zb = m_mem.GetOffset(m_context->ZBUF.Block(), m_context->FRAME.FBW, m_context->ZBUF.PSM);
}

void GSRendererHW::ResetStates()
{
	// We don't want to zero out the constant buffers, since fields used by the current draw could result in redundant uploads.
	// This memset should be pretty efficient - the struct is 16 byte aligned, as is the cb_vs offset.
	memset(static_cast<void*>(&m_conf), 0, reinterpret_cast<const char*>(&m_conf.cb_vs) - reinterpret_cast<const char*>(&m_conf));
}

__ri void GSRendererHW::DrawPrims(GSTextureCache::Target* rt, GSTextureCache::Target* ds, GSTextureCache::Source* tex, const TextureMinMaxResult& tmm)
{
#ifdef ENABLE_OGL_DEBUG
	const GSVector4i area_out = GSVector4i(m_vt.m_min.p.upld(m_vt.m_max.p)).rintersect(m_context->scissor.in);
	const GSVector4i area_in = GSVector4i(m_vt.m_min.t.upld(m_vt.m_max.t));

	GL_PUSH("HW: GL Draw from (area %d,%d => %d,%d) in (area %d,%d => %d,%d)",
		area_in.x, area_in.y, area_in.z, area_in.w,
		area_out.x, area_out.y, area_out.z, area_out.w);
#endif

	const GSDrawingEnvironment& env = *m_draw_env;

	DATEOptions date_options;
	date_options.enabled = rt && m_cached_ctx.TEST.DATE && m_cached_ctx.FRAME.PSM != PSMCT24;
	date_options.primid = false;
	date_options.barrier = false;
	date_options.stencil_one = false;

#if defined(PCSX2_PS4)
	if (m_forja_rep_pend || m_forja_rep_ab_zero) // 322 in the app: a draw compared or kept starts from zeroed constant buffers
		ForjaRepPrims(rt, ds);
#endif
	ResetStates();

	m_conf.cb_vs.texture_offset = {};
	m_conf.ps.scanmsk = env.SCANMSK.MSK;
	m_conf.rt = rt ? rt->m_texture : nullptr;
	m_conf.ds = ds ? (m_using_temp_z ? g_texture_cache->GetTemporaryZ() : ds->m_texture) : nullptr;

	pxAssert(!ds || !rt || (m_conf.ds->GetSize().x == m_conf.rt->GetSize().x && m_conf.ds->GetSize().y == m_conf.rt->GetSize().y));

	// Z setup has to come before channel shuffle
	EmulateZbuffer(ds);

	// HLE implementation of the channel selection effect
	//
	// Warning it must be done at the begining because it will change the
	// vertex list (it will interact with PrimitiveOverlap and accurate
	// blending)
	if (m_channel_shuffle && tex && tex->m_from_target)
		EmulateChannelShuffle(tex->m_from_target, false, rt);

	// Upscaling hack to avoid various line/grid issues
	MergeSprite(tex);

	m_prim_overlap = PrimitiveOverlap(false);

	// Do AA1 setup early so we can mask depth if possible.
	EmulateAA1();

	if (rt)
	{
		EmulateTextureShuffleAndFbmask(rt, tex);
		if (m_index->tail == 0)
		{
			GL_INS("HW: DrawPrims: Texture shuffle emulation culled all vertices; exiting.");
			return;
		}
	}

	if (EmulateDATEEarlyFail(date_options, rt))
		return;

	const int afail_type = m_cached_ctx.TEST.GetAFAIL(m_cached_ctx.FRAME.PSM);
	if (m_cached_ctx.TEST.ATE && ((afail_type != AFAIL_FB_ONLY && afail_type != AFAIL_RGB_ONLY) || !NeedsBlending() || !IsUsingAsInBlend()))
	{
		const int aref = static_cast<int>(m_cached_ctx.TEST.AREF);
		CorrectATEAlphaMinMax(m_cached_ctx.TEST.ATST, aref);
	}

	// Determine alpha range before blending.
	int blend_alpha_min = 0, blend_alpha_max = 255;
	int rt_new_alpha_min = 0, rt_new_alpha_max = 255;
	CalculateAlphaRange(rt, ds, date_options, blend_alpha_min, blend_alpha_max, rt_new_alpha_min, rt_new_alpha_max);

	// DATE: selection of the algorithm.
	EmulateDATESelectMethod(date_options, rt, blend_alpha_min, blend_alpha_max);

	// Before emulateblending, dither will be used
	m_conf.ps.dither = GSConfig.Dithering > 0 && m_conf.ps.dst_fmt == GSLocalMemory::PSM_FMT_16 && !!env.DTHE.DTHE;

	if (m_conf.ps.dst_fmt == GSLocalMemory::PSM_FMT_24)
	{
		// Disable writing of the alpha channel
		m_conf.colormask.wa = 0;
	}

	// If we Correct/Decorrect and tex is rt, we will need to update the texture reference
	const bool req_src_update = tex && rt && tex->m_target && tex->m_target_direct && tex->m_texture == rt->m_texture;

	// We defer updating the alpha scaled flag until after the texture setup if we're scaling as part of the draw,
	// because otherwise we'll treat tex-is-fb as a scaled source, when it's not yet.
	bool can_scale_rt_alpha = false;
	bool new_scale_rt_alpha = false;
	DetermineAlphaScaling(rt, tex, req_src_update, rt_new_alpha_max, can_scale_rt_alpha, new_scale_rt_alpha);

	GSDevice::RecycledTexture tex_copy;
	if (tex)
	{
		EmulateTextureSampler(rt, ds, tex, tmm, tex_copy);
	}
	else
	{
		const float scale_factor = rt ? rt->GetScale() : ds->GetScale();
		m_conf.cb_ps.ScaleFactor = GSVector4(scale_factor * (1.0f / 16.0f), 1.0f / scale_factor, scale_factor, 0.0f);

		m_conf.ps.tfx = 4;
	}

	// Initialize to default assumption that we do not use dual source blend.
	// Other stages may set this to false (enable dual source blend).
	m_conf.ps.no_color1 = true;

	// Perform alpha test first pass setup here as bending depends on it.
	EmulateAlphaTest(date_options);

	// AA1: Set alpha source to coverage 128 when AA1 is not supported.
	m_conf.ps.fixed_one_a = IsCoverageAlphaFixedOne();

	if ((!IsOpaque() || m_context->ALPHA.IsBlack()) && rt && ((m_conf.colormask.wrgba & 0x7) || (m_texture_shuffle && !m_texture_shuffle.real_16_bit_source && !m_texture_shuffle.SameGroupShuffle())))
	{
		EmulateBlending(blend_alpha_min, blend_alpha_max, date_options, rt, can_scale_rt_alpha, new_scale_rt_alpha);
	}
	else
	{
		m_conf.blend = {}; // No blending please

		if (can_scale_rt_alpha && !new_scale_rt_alpha && m_conf.colormask.wa)
		{
			const bool afail_always_fb_alpha = m_cached_ctx.TEST.AFAIL == AFAIL_FB_ONLY || (m_cached_ctx.TEST.AFAIL == AFAIL_RGB_ONLY && GSLocalMemory::m_psm[m_cached_ctx.FRAME.PSM].trbpp != 32);
			const bool always_passing_alpha = !m_cached_ctx.TEST.ATE || afail_always_fb_alpha || (m_cached_ctx.TEST.ATE && m_cached_ctx.TEST.ATST == ATST_ALWAYS);
			const bool full_cover = rt->m_valid.rintersect(m_r).eq(rt->m_valid) && m_primitive_covers_without_gaps == NoGapsType::FullCover &&
				!(date_options.enabled || !always_passing_alpha || !IsDepthAlwaysPassing());

			// Restrict this to only when we're overwriting the whole target.
			new_scale_rt_alpha = full_cover || rt->m_last_draw >= s_n;
		}
	}

	// Similar to IsRTWritten(), check if the rt will change.
	const bool no_rt = !rt || m_conf.colormask.wrgba == 0;
	const bool no_ds = !ds ||
		// Depth will be written through the RT.
		(!no_rt && m_cached_ctx.FRAME.FBP == m_cached_ctx.ZBUF.ZBP && !PRIM->TME && m_cached_ctx.ZBUF.ZMSK == 0 &&
			(m_cached_ctx.FRAME.FBMSK & GSLocalMemory::m_psm[m_cached_ctx.FRAME.PSM].fmsk) == 0 && m_cached_ctx.TEST.ZTE) ||
		// No color or Z being written.
		(no_rt && m_cached_ctx.ZBUF.ZMSK != 0);

	if (no_rt && no_ds)
	{
		GL_INS("HW: Late draw cancel DrawPrims().");
		m_forja_rep_left_at = __LINE__;
#if defined(PCSX2_PS4)
		if (m_forja_rep_pend) // 687 in the app: the next one like this doesn't get here
			ForjaRepNothing(rt, ds, tex);
#endif
		return;
	}

	if ((m_conf.ps.tex_is_fb && rt && rt->m_rt_alpha_scale) || (tex && tex->m_from_target && tex->m_target_direct && tex->m_from_target->m_rt_alpha_scale))
		m_conf.ps.rta_source_correction = 1;

	if (req_src_update && tex->m_texture != rt->m_texture)
		tex->m_texture = rt->m_texture;

	if (rt)
	{
		rt->m_alpha_max = rt_new_alpha_max;
		rt->m_alpha_min = rt_new_alpha_min;
	}

	// No point outputting colours if we're just writing depth.
	// We might still need the framebuffer for DATE, though.
	if (!rt || m_conf.colormask.wrgba == 0)
	{
		m_conf.ps.DisableColorOutput();
		m_conf.colormask.wrgba = 0;
	}

	// DATE backend configuration
	GSDevice::RecycledTexture temp_ds; // If we're doing stencil DATE and we don't have a depth buffer, we need to allocate a temporary one.
	EmulateDATEGetConfig(date_options, new_scale_rt_alpha, temp_ds);

	const GSTextureCache::Target* rt_or_ds = rt ? rt : ds;
	const float rtscale = rt_or_ds->GetScale();
	const GSVector2i rtsize = rt_or_ds->GetTexture()->GetSize();
	const GSVector2i rt_unscaled_size = rt_or_ds->GetUnscaledSize();

	const float texscale = tex ? tex->GetScale() : 0.0f;
	const GSVector2i texsize = tex ? tex->GetTexture()->GetSize() : GSVector2i(0, 0);

	// Vertex shader config
	float vs_scale_x, vs_scale_y;
	DetermineVSConfig(rt, rtscale, rtsize, rt_unscaled_size, vs_scale_x, vs_scale_y);

	m_conf.ps.iip = !IsFlatShaded();

	m_conf.ps.fba = m_context->FBA.FBA;

	// Dither config
	EmulateDither();

	// Fogging config
	if (PRIM->FGE)
	{
		m_conf.ps.fog = 1;

		const GSVector4 fc = GSVector4::rgba32(m_draw_env->FOGCOL.U32[0]);
		// Blend AREF to avoid to load a random value for alpha (dirty cache)
		m_conf.cb_ps.FogColor_AREF = fc.blend32<8>(m_conf.cb_ps.FogColor_AREF);
	}

	// Update RT scaled alpha flag, nothing's going to read it anymore.
	if (rt)
	{
		GL_INS("HW: RT alpha is now %s", rt->m_rt_alpha_scale ? "scaled" : "NOT scaled");
		rt->m_rt_alpha_scale = new_scale_rt_alpha;
		m_conf.ps.rta_correction = rt->m_rt_alpha_scale;
	}

	// Call before computing the full drawlist in case ROV is used and we don't need it.
	DetermineROVUsage(rt, ds);
	ConvertTextureTypeROV(rt, ds);

	// Barriers must be determined before indices are modified via HandleFlatShadedVertices/SetupIA.
	// This also computes the drawlist if needed.
	DetermineBarriers(rt, tex);

	// Perform second pass setup here once barriers are determined.
	EmulateAlphaTestSecondPass();

	if (m_conf.alpha_test == GSHWDrawConfig::AlphaTestMode::ABORT_DRAW)
	{
		GL_INS("HW: Aborting draw %s due to alpha test config.", s_n);
		return;
	}

	// rs
	const GSVector4i hacked_scissor = m_channel_shuffle ? GSVector4i::cxpr(0, 0, 1024, 1024) : m_context->scissor.in;
	const GSVector4i scissor(GSVector4i(GSVector4(rtscale) * GSVector4(hacked_scissor)).rintersect(GSVector4i::loadh(rtsize)));

	m_conf.drawarea = m_channel_shuffle ? scissor : scissor.rintersect(ComputeBoundingBoxRT(rtsize, rtscale));

	const GSVector4i tex_region = tex ? tex->GetRegionRect() : GSVector4i::zero();
	m_conf.samplearea = m_channel_shuffle ? scissor :
		GSVector4i::loadh(texsize).rintersect(ComputeBoundingBoxTex(texsize, tmm.coverage, tex_region, texscale));

	m_conf.scissor = (date_options.enabled && !date_options.barrier) ? m_conf.drawarea : scissor;

	HandleFlatShadedVertices();

	SetupIA(rtscale, vs_scale_x, vs_scale_y, m_channel_shuffle_width != 0, no_rt);

	if (m_conf.ds && m_conf.ps.IsFeedbackLoopDepth() && !g_gs_device->Features().depth_feedback && !m_conf.ps.HasDepthROV())
	{
		GL_PUSH("HW: Creating temporary R32 RT for depth feedback");

		// Should not be hw blending with multiple render targets.
		pxAssert(!m_conf.blend.enable && !m_conf.blend_multi_pass.blend.enable);
		// We should have depth output or feedback doesn't make sense.
		// We will output to both the depth buffer and color clone simultaneously in the shader.
		pxAssert(m_conf.depth.zwe);
		// HW depth test should be disabled in place of SW depth test
		pxAssert(m_conf.depth.ztst == ZTST_ALWAYS);
		// Second pass alpha shouldn't be enabled
		pxAssert(!m_conf.alpha_second_pass.enable);

		g_gs_device->BeginDSAsRT(m_conf.ds, m_conf.drawarea);
	}
	
	if (GSConfig.SaveHWConfig && GSConfig.ShouldDump(s_n, g_perfmon.GetFrame()))
	{
		GSHWDrawConfig::DumpConfig(GetDrawDumpPath("%05d_hwconfig.txt", s_n), m_conf);
	}

#if defined(PCSX2_PS4)
	if (m_forja_rep_pend) // 322 in the app: compare with the kept draw, keep this one
		ForjaRepAfterSetup(rt, ds, tex, rtscale, texscale, vs_scale_x, vs_scale_y, no_rt);
#endif
	OrbisDecalFixVerts(); // vk-285-118
#if defined(PCSX2_PS4)
	if (m_forja_ab_capture) // 183 in the app: kept for the joined draw
	{
		if (!m_channel_shuffle_width)
			ForjaAbCaptureNow();
		else
			m_forja_ab_bad[m_forja_ab_pass] = true;
	}
	else
#endif
	if (!m_channel_shuffle_width)
		g_gs_device->RenderHW(m_conf);
	else
		m_last_rt = rt;

	if (g_gs_device->IsDSInRTActive())
		g_gs_device->EndDSAsRT();
}

// If the EE uploaded a new CLUT since the last draw, use that.
bool GSRendererHW::HasEEUpload(GSVector4i r)
{
	for (auto iter = m_draw_transfers.begin(); iter != m_draw_transfers.end(); ++iter)
	{
		if (iter->draw == (s_n - 1) && iter->blit.DBP == m_cached_ctx.TEX0.TBP0 && GSUtil::HasSharedBits(iter->blit.DPSM, m_cached_ctx.TEX0.PSM))
		{
			GSVector4i rect = r;

			if (!GSUtil::HasCompatibleBits(iter->blit.DPSM, m_cached_ctx.TEX0.PSM))
			{
				GSTextureCache::SurfaceOffsetKey sok;
				sok.elems[0].bp = iter->blit.DBP;
				sok.elems[0].bw = iter->blit.DBW;
				sok.elems[0].psm = iter->blit.DPSM;
				sok.elems[0].rect = iter->rect;
				sok.elems[1].bp = m_cached_ctx.TEX0.TBP0;
				sok.elems[1].bw = m_cached_ctx.TEX0.TBW;
				sok.elems[1].psm = m_cached_ctx.TEX0.PSM;
				sok.elems[1].rect = r;

				rect = g_texture_cache->ComputeSurfaceOffset(sok).b2a_offset;
			}
			if (rect.rintersect(r).eq(r))
				return true;
		}
	}
	return false;
}

GSRendererHW::CLUTDrawTestResult GSRendererHW::PossibleCLUTDraw()
{
	// No shuffles.
	if (m_channel_shuffle || m_texture_shuffle)
		return CLUTDrawTestResult::NotCLUTDraw;

	// Keep the draws simple, no alpha testing, blending, mipmapping, Z writes, and make sure it's flat.
	const bool fb_only = m_cached_ctx.TEST.ATE && m_cached_ctx.TEST.GetAFAIL(m_cached_ctx.FRAME.PSM) == AFAIL_FB_ONLY && m_cached_ctx.TEST.ATST == ATST_NEVER;

	// No Z writes, unless it's points, then it's quite likely to be a palette and they left it on.
	if (!m_cached_ctx.ZBUF.ZMSK && !fb_only && !(m_vt.m_primclass == GS_POINT_CLASS))
		return CLUTDrawTestResult::NotCLUTDraw;

	// Make sure it's flat.
	if (m_vt.m_eq.z != 0x1)
		return CLUTDrawTestResult::NotCLUTDraw;

	// No mipmapping, please never be any mipmapping...
	if (m_context->TEX1.MXL)
		return CLUTDrawTestResult::NotCLUTDraw;

	// Writing to the framebuffer for output. We're not interested. - Note: This stops NFS HP2 Busted screens working, but they're glitchy anyway
	// what NFS HP2 really needs is a kind of shuffle with mask, 32bit target is interpreted as 16bit and masked.
	if ((m_regs->DISP[0].DISPFB.Block() == m_cached_ctx.FRAME.Block()) || (m_regs->DISP[1].DISPFB.Block() == m_cached_ctx.FRAME.Block()) ||
		(m_process_texture && ((m_regs->DISP[0].DISPFB.Block() == m_cached_ctx.TEX0.TBP0) || (m_regs->DISP[1].DISPFB.Block() == m_cached_ctx.TEX0.TBP0)) && !(m_mem.m_clut.IsInvalid() & 2)))
		return CLUTDrawTestResult::NotCLUTDraw;

	// Ignore large render targets, make sure it's staying in page width.
	if (m_process_texture && (m_cached_ctx.FRAME.FBW != 1 && m_cached_ctx.TEX0.TBW == m_cached_ctx.FRAME.FBW))
		return CLUTDrawTestResult::NotCLUTDraw;

	// Hopefully no games draw a CLUT with a CLUT, that would be evil, most likely a channel shuffle.
	if (m_process_texture && GSLocalMemory::m_psm[m_cached_ctx.TEX0.PSM].pal > 0)
		return CLUTDrawTestResult::NotCLUTDraw;

	const GSLocalMemory::psm_t& psm = GSLocalMemory::m_psm[m_cached_ctx.FRAME.PSM];

	// Make sure the CLUT formats are matching.
	if (GSLocalMemory::m_psm[m_mem.m_clut.GetCLUTCPSM()].bpp != psm.bpp)
		return CLUTDrawTestResult::NotCLUTDraw;

	// Max size for a CLUT/Current page size.
	constexpr float min_clut_width = 7.0f;
	constexpr float min_clut_height = 1.0f;
	const float page_width = static_cast<float>(psm.pgs.x);
	const float page_height = static_cast<float>(psm.pgs.y);

	// If the coordinates aren't starting within the page, it's likely not a CLUT draw.
	if (floor(m_vt.m_min.p.x) < 0 || floor(m_vt.m_min.p.y) < 0 || floor(m_vt.m_min.p.x) > page_width || floor(m_vt.m_min.p.y) > page_height)
		return CLUTDrawTestResult::NotCLUTDraw;

	// Make sure it's a division of 8 in width to avoid bad draws. Points will go from 0-7 inclusive, but sprites etc will do 0-16 exclusive.
	int draw_divder_match = false;
	const int valid_sizes[] = {8, 16, 32, 64};

	for (int i = 0; i < 4; i++)
	{
		draw_divder_match = ((m_vt.m_primclass == GS_POINT_CLASS) ? ((static_cast<int>(m_vt.m_max.p.x + 1) & ~1) == valid_sizes[i]) : (static_cast<int>(m_vt.m_max.p.x) == valid_sizes[i]));

		if (draw_divder_match)
			break;
	}
	// Make sure it's kinda CLUT sized, at least. Be wary, it can draw a line at a time (Guitar Hero - Metallica)
	// Driver Parallel Lines draws a bunch of CLUT's at once, ending up as a 64x256 draw, very annoying.
	const float draw_width = (m_vt.m_max.p.x - m_vt.m_min.p.x);
	const float draw_height = (m_vt.m_max.p.y - m_vt.m_min.p.y);
	const bool valid_size = ((draw_width >= min_clut_width || draw_height >= min_clut_height))
		&& (((draw_width < page_width && draw_height <= page_height) || (draw_width == page_width)) && draw_divder_match); // Make sure draw is multiples of 8 wide (AC5 midetection).
	
	// Make sure the draw hits the next CLUT and it's marked as invalid (kind of a sanity check).
	// We can also allow draws which are of a sensible size within the page, as they could also be CLUT draws (or gradients for the CLUT).
	if (!valid_size)
		return CLUTDrawTestResult::NotCLUTDraw;

	if (m_process_texture)
	{
		// If we're using a texture to draw our CLUT/whatever, we need the GPU to write back dirty data we need.
		const GSVector4i r = GetTextureMinMax(m_cached_ctx.TEX0, m_cached_ctx.CLAMP, m_vt.IsLinear(), false).coverage;

		// If we have GPU CLUT enabled, don't do a CPU draw when it would result in a download.
		if (GSConfig.UserHacks_GPUTargetCLUTMode != GSGPUTargetCLUTMode::Disabled)
		{
			if (HasEEUpload(r))
				return CLUTDrawTestResult::CLUTDrawOnCPU;

			GSTextureCache::Target* tgt = g_texture_cache->FindOverlappingTarget(
				m_cached_ctx.TEX0.TBP0, m_cached_ctx.TEX0.TBW, m_cached_ctx.TEX0.PSM, r);
			if (tgt)
			{
				tgt->UnscaleRTAlpha();
				bool is_dirty = false;
				for (const GSDirtyRect& rc : tgt->m_dirty)
				{
					if (!rc.GetDirtyRect(m_cached_ctx.TEX0, false).rintersect(r).rempty())
					{
						is_dirty = true;
						break;
					}
				}
				if (!is_dirty)
				{
					GL_INS("HW: GPU clut is enabled and this draw would readback, leaving on GPU");
					return CLUTDrawTestResult::CLUTDrawOnGPU;
				}
			}
		}
		else
		{
			if (HasEEUpload(r))
				return CLUTDrawTestResult::CLUTDrawOnCPU;
		}

		GIFRegBITBLTBUF BITBLTBUF = {};
		BITBLTBUF.SBP = m_cached_ctx.TEX0.TBP0;
		BITBLTBUF.SBW = m_cached_ctx.TEX0.TBW;
		BITBLTBUF.SPSM = m_cached_ctx.TEX0.PSM;

		InvalidateLocalMem(BITBLTBUF, r);
	}
	// Debugging stuff..
	//const u32 startbp = psm.info.bn(m_vt.m_min.p.x, m_vt.m_min.p.y, m_FRAME.Block(), m_FRAME.FBW);
	//const u32 endbp = psm.info.bn(m_vt.m_max.p.x, m_vt.m_max.p.y, m_FRAME.Block(), m_FRAME.FBW);
	//DevCon.Warning("HW: Draw width %f height %f page width %f height %f TPSM %x TBP0 %x FPSM %x FBP %x CBP %x valid size %d Invalid %d DISPFB0 %x DISPFB1 %x start %x end %x draw %lld", draw_width, draw_height, page_width, page_height, m_cached_ctx.TEX0.PSM, m_cached_ctx.TEX0.TBP0, m_FRAME.PSM, m_FRAME.Block(), m_mem.m_clut.GetCLUTCBP(), valid_size, m_mem.m_clut.IsInvalid(), m_regs->DISP[0].DISPFB.Block(), m_regs->DISP[1].DISPFB.Block(), startbp, endbp, s_n);

	return CLUTDrawTestResult::CLUTDrawOnCPU;
}

// Slight more aggressive version that kinda YOLO's it if the draw is anywhere near the CLUT or is point/line (providing it's not too wide of a draw and a few other parameters.
// This is pretty much tuned for the Sega Model 2 games, which draw a huge gradient, then pick lines out of it to make up CLUT's for about 4000 draws...
GSRendererHW::CLUTDrawTestResult GSRendererHW::PossibleCLUTDrawAggressive()
{
	// Avoid any shuffles.
	if (m_channel_shuffle || m_texture_shuffle)
		return CLUTDrawTestResult::NotCLUTDraw;

	// Keep the draws simple, no alpha testing, blending, mipmapping, Z writes, and make sure it's flat.
	if (m_cached_ctx.TEST.ATE)
		return CLUTDrawTestResult::NotCLUTDraw;

	if (NeedsBlending())
		return CLUTDrawTestResult::NotCLUTDraw;

	if (m_context->TEX1.MXL)
		return CLUTDrawTestResult::NotCLUTDraw;

	if (m_cached_ctx.FRAME.FBW != 1)
		return CLUTDrawTestResult::NotCLUTDraw;

	if (!m_cached_ctx.ZBUF.ZMSK)
		return CLUTDrawTestResult::NotCLUTDraw;

	if (m_vt.m_eq.z != 0x1)
		return CLUTDrawTestResult::NotCLUTDraw;

	if (!((m_vt.m_primclass == GS_POINT_CLASS || m_vt.m_primclass == GS_LINE_CLASS) || ((m_mem.m_clut.GetCLUTCBP() >> 5) >= m_cached_ctx.FRAME.FBP && (m_cached_ctx.FRAME.FBP + 1U) >= (m_mem.m_clut.GetCLUTCBP() >> 5) && m_vt.m_primclass == GS_SPRITE_CLASS)))
		return CLUTDrawTestResult::NotCLUTDraw;

	// Avoid invalidating anything here, we just want to avoid the thing being drawn on the GPU.
	return CLUTDrawTestResult::CLUTDrawOnCPU;
}

bool GSRendererHW::CanUseSwPrimRender(bool no_rt, bool no_ds, bool draw_sprite_tex)
{
	// Master enable.
	const int bw = GSConfig.UserHacks_CPUSpriteRenderBW;
	const int level = GSConfig.UserHacks_CPUSpriteRenderLevel;

	if (bw == 0)
		return false;

	// We don't ever want to do this when we have a depth buffer, and only for textured sprites.
	if (no_rt || !no_ds || (level == 0 && !draw_sprite_tex))
		return false;

	// Check the size threshold. Spider-man 2 uses a FBW of 32 for some silly reason...
	if (m_cached_ctx.FRAME.FBW > static_cast<u32>(bw) && m_cached_ctx.FRAME.FBW != 32)
		return false;

	// We shouldn't be using mipmapping, and this shouldn't be a blended draw.
	if (level < 2 && (IsMipMapActive() || !IsOpaque()))
		return false;

	// Middle of a shuffle, don't SW it.
	if (m_split_texture_shuffle_pages)
		return false;

	// Make sure this isn't something we've actually rendered to (e.g. a texture shuffle).
	if (PRIM->TME)
	{
		GSTextureCache::Target* src_target = g_texture_cache->GetTargetWithSharedBits(m_cached_ctx.TEX0.TBP0, m_cached_ctx.TEX0.PSM);
		if (src_target)
		{
			// If we also have the destination target and it's all valid data and it needs blending, then we can't SW render it as we will nuke valid information.
			if (!IsOpaque())
			{
				GSTextureCache::Target* dst_target = g_texture_cache->GetTargetWithSharedBits(m_cached_ctx.FRAME.Block(), m_cached_ctx.FRAME.PSM);

				if (dst_target && dst_target->m_dirty.empty() && ((!(GSUtil::GetChannelMask(m_cached_ctx.FRAME.PSM) & 0x7)) || dst_target->m_valid_rgb) &&
					((!(GSUtil::GetChannelMask(m_cached_ctx.FRAME.PSM) & 0x8)) || (dst_target->m_valid_alpha_low && dst_target->m_valid_alpha_high)))
					return false;
			}

			const bool need_aem_color = GSLocalMemory::m_psm[m_cached_ctx.TEX0.PSM].trbpp <= 24 && GSLocalMemory::m_psm[m_cached_ctx.TEX0.PSM].pal == 0 && ((NeedsBlending() && m_context->ALPHA.C == 0) || IsDiscardingDstAlpha()) && m_cached_ctx.TEXA.AEM;
			const u32 color_mask = (m_vt.m_max.c > GSVector4i::zero()).mask();
			const bool texture_function_color = m_cached_ctx.TEX0.TFX == TFX_DECAL || (color_mask & 0xFFF) || (m_cached_ctx.TEX0.TFX > TFX_DECAL && (color_mask & 0xF000));
			const bool texture_function_alpha = m_cached_ctx.TEX0.TFX != TFX_MODULATE || (color_mask & 0xF000);
			const u32 fm_mask = GSLocalMemory::m_psm[m_cached_ctx.FRAME.PSM].fmsk;
			const bool req_color = (texture_function_color && (!PRIM->ABE || GSLocalMemory::m_psm[m_cached_ctx.TEX0.PSM].bpp < 16 || (NeedsBlending() && IsUsingCsInBlend())) && (m_cached_ctx.FRAME.FBMSK & (fm_mask & 0x00FFFFFF)) != (fm_mask & 0x00FFFFFF)) || need_aem_color;
			const bool alpha_used = (GSUtil::GetChannelMask(m_context->TEX0.PSM) == 0x8 || (m_context->TEX0.TCC && texture_function_alpha)) && ((NeedsBlending() && IsUsingAsInBlend()) || (m_cached_ctx.TEST.ATE && m_cached_ctx.TEST.ATST > ATST_ALWAYS) || (m_cached_ctx.FRAME.FBMSK & (fm_mask & 0xFF000000)) != (fm_mask & 0xFF000000));
			const bool req_alpha = (GSUtil::GetChannelMask(m_context->TEX0.PSM) & 0x8) && alpha_used;

			if ((req_color && !src_target->m_valid_rgb) || (req_alpha && (!src_target->m_valid_alpha_low || !src_target->m_valid_alpha_high)))
				return true;

			bool req_readback = false;
			// If the EE has written over our sample area, we're fine to do this on the CPU, despite the target.
			if (!src_target->m_dirty.empty())
			{
				const GSVector4i tr(GetTextureMinMax(m_cached_ctx.TEX0, m_cached_ctx.CLAMP, m_vt.IsLinear(), false).coverage);

				const u32 start_bp = GSLocalMemory::GetStartBlockAddress(m_cached_ctx.TEX0.TBP0, m_cached_ctx.TEX0.TBW, m_cached_ctx.TEX0.PSM, tr);
				const u32 end_bp = GSLocalMemory::GetEndBlockAddress(m_cached_ctx.TEX0.TBP0, m_cached_ctx.TEX0.TBW, m_cached_ctx.TEX0.PSM, tr);

				for (GSDirtyRect& rc : src_target->m_dirty)
				{
					const GSVector4i dirty_rect = rc.GetDirtyRect(src_target->m_TEX0, false);
					const u32 dirty_start_bp = GSLocalMemory::GetStartBlockAddress(src_target->m_TEX0.TBP0, src_target->m_TEX0.TBW, src_target->m_TEX0.PSM, dirty_rect);
					const u32 dirty_end_bp = GSLocalMemory::GetEndBlockAddress(src_target->m_TEX0.TBP0, src_target->m_TEX0.TBW, src_target->m_TEX0.PSM, dirty_rect);

					if (start_bp < dirty_end_bp && end_bp > dirty_start_bp)
					{
						if (dirty_start_bp <= start_bp && dirty_end_bp >= end_bp)
						{
							return true;
						}
						else if (GSUtil::HasSameSwizzleBits(m_cached_ctx.TEX0.PSM, src_target->m_TEX0.PSM) || m_primitive_covers_without_gaps == NoGapsType::FullCover)
							return false;
					}
				}
			}
			else
			{
				// If the target isn't dirty we might have valid data, so let's check their areas overlap, if so we need to read it back for SW.
				GSVector4i src_rect = GSVector4i(m_vt.m_min.t.x, m_vt.m_min.t.y, m_vt.m_max.t.x, m_vt.m_max.t.y);
				GSVector4i area = g_texture_cache->TranslateAlignedRectByPage(src_target, m_cached_ctx.TEX0.TBP0, m_cached_ctx.TEX0.PSM, m_cached_ctx.TEX0.TBW, src_rect, false);
				req_readback = !area.rintersect(src_target->m_drawn_since_read).eq(GSVector4i::zero());
			}
			// Make sure it actually makes sense to use this target as a source, given the formats, and it wouldn't just sample as garbage.
			// We can't rely exclusively on the dirty rect check above, because sometimes the targets are from older frames and too large.
			if (!GSUtil::HasSameSwizzleBits(m_cached_ctx.TEX0.PSM, src_target->m_TEX0.PSM) &&
				(!src_target->m_32_bits_fmt || GSLocalMemory::m_psm[m_cached_ctx.TEX0.PSM].bpp != 16))
			{
				if (req_readback)
					g_texture_cache->Read(src_target, src_target->m_drawn_since_read);
				return true;
			}

			return false;
		}
	}
	const u32 frame_mask = GSLocalMemory::m_psm[m_cached_ctx.FRAME.PSM].fmsk;
	const u32 alpha_mask = ((m_cached_ctx.FRAME.FBMSK & frame_mask) & 0xFF000000);
	const u32 rgb_mask = ((m_cached_ctx.FRAME.FBMSK & frame_mask) & 0x00FFFFFF);
	const bool difficult_fbmsk = m_cached_ctx.FRAME.FBMSK != 0 && (GSLocalMemory::m_psm[m_cached_ctx.FRAME.PSM].bpp == 16 || (alpha_mask != 0 && alpha_mask != (GSLocalMemory::m_psm[m_cached_ctx.FRAME.PSM].fmsk & 0xFF000000)) || 
																	(rgb_mask != 0 && rgb_mask != (GSLocalMemory::m_psm[m_cached_ctx.FRAME.PSM].fmsk & 0x00FFFFFF)));
	if (difficult_fbmsk || (PRIM->ABE && m_vt.m_eq.rgba == 0xffff && !m_context->ALPHA.IsOpaque(GetAlphaMinMax().min, GetAlphaMinMax().max)))
	{
		GSTextureCache::Target* rt = g_texture_cache->GetTargetWithSharedBits(m_cached_ctx.FRAME.Block(), m_cached_ctx.FRAME.PSM);

		if (!rt || (!rt->m_dirty.empty() && rt->m_dirty.GetTotalRect(rt->m_TEX0, rt->m_unscaled_size).rintersect(m_r).eq(m_r)))
			return true;

		rt = nullptr;
		return false;
	}

	// We can use the sw prim render path!
	return true;
}

void GSRendererHW::SetNewFRAME(u32 bp, u32 bw, u32 psm)
{
	m_cached_ctx.FRAME.FBP = bp >> 5;
	m_cached_ctx.FRAME.FBW = bw;
	m_cached_ctx.FRAME.PSM = psm;
	m_context->offset.fb = m_mem.GetOffset(bp, bw, psm);
}

void GSRendererHW::SetNewZBUF(u32 bp, u32 psm)
{
	m_cached_ctx.ZBUF.ZBP = bp >> 5;
	m_cached_ctx.ZBUF.PSM = psm;
	m_context->offset.zb = m_mem.GetOffset(bp, m_cached_ctx.FRAME.FBW, psm);
}

bool GSRendererHW::DetectStripedDoubleClear(bool& no_rt, bool& no_ds)
{
	const bool single_page_offset =
		std::abs(static_cast<int>(m_cached_ctx.FRAME.FBP) - static_cast<int>(m_cached_ctx.ZBUF.ZBP)) == 1;
	const bool z_is_frame = (m_cached_ctx.FRAME.FBP == m_cached_ctx.ZBUF.ZBP || (m_cached_ctx.FRAME.FBW > 1 && single_page_offset)) && // GT4O Public Beta
	                        !m_cached_ctx.ZBUF.ZMSK &&
	                        (m_cached_ctx.FRAME.PSM & 0x30) != (m_cached_ctx.ZBUF.PSM & 0x30) &&
	                        (m_cached_ctx.FRAME.PSM & 0xF) == (m_cached_ctx.ZBUF.PSM & 0xF) && m_vt.m_eq.z == 1 &&
	                        m_vertex->buff[1].XYZ.Z == m_vertex->buff[1].RGBAQ.U32[0];

	// Z and color must be constant and the same and must be drawing strips.
	if (!z_is_frame || m_vt.m_eq.rgba != 0xFFFF)
		return false;

	const GSVector2i page_size = GSLocalMemory::m_psm[m_cached_ctx.FRAME.PSM].pgs;
	const int strip_size = ((single_page_offset) ? page_size.x : (page_size.x / 2));

	// Find the biggest gap out of all the verts, most of the time games are nice and do strips,
	// however Lord of the Rings - The Third Age draws the strips 8x8 per sprite, until it makes up 32x8, then does the next 32x8 below.
	// I know, unneccesary, but that's what they did. But this loop should calculate the largest gap, then we can confirm it.
	// LOTR has 4096 verts, so this isn't going to be super fast on that game, most games will be just 16 verts so they should be ok,
	// and I could cheat and stop when we get a size that matches, but that might be a lucky misdetection, I don't wanna risk it.
	int vertex_offset = 0;
	int last_vertex = m_vertex->buff[0].XYZ.X;
	const u32 tail = m_vertex->tail;
	GSVertexBuff& vtx_buff = *m_vertex;

	for (u32 i = 1; i < tail; i++)
	{
		vertex_offset = std::max(static_cast<int>((vtx_buff.buff[i].XYZ.X - last_vertex) >> 4), vertex_offset);
		last_vertex = vtx_buff.buff[i].XYZ.X;

		// Found a gap which is much bigger, no point continuing to scan.
		if (vertex_offset > strip_size)
			break;
	}

	const bool is_strips = vertex_offset == strip_size;

	if (!is_strips)
		return false;

	// Half a page extra width is written through Z.
	// When the FRAME is lower or the same and including offset matches the frame width, it will be set back 64/32 pixels.
	// When the FRAME is higher, that means ZBUF is ahead behind 1 page, so the beginning will be 1 page in
	if (m_cached_ctx.FRAME.FBP < m_cached_ctx.ZBUF.ZBP || m_r.x == 0)
		m_r.z += vertex_offset;
	else
		m_r.x -= vertex_offset;

	GL_INS("HW: DetectStripedDoubleClear(): %d,%d => %d,%d @ FBP %x FBW %u ZBP %x", m_r.x, m_r.y, m_r.z, m_r.w,
		m_cached_ctx.FRAME.Block(), m_cached_ctx.FRAME.FBW, m_cached_ctx.ZBUF.Block());

	// And replace the vertex with a fullscreen quad.
	ReplaceVerticesWithSprite(m_r, GSVector2i(1, 1));

	// Remove Z, we'll write it through colour.
	m_cached_ctx.ZBUF.ZMSK = true;
	no_rt = false;
	no_ds = true;
	return true;
}

bool GSRendererHW::DetectDoubleHalfClear(bool& no_rt, bool& no_ds)
{
	if (m_cached_ctx.TEST.ZTST != ZTST_ALWAYS || m_cached_ctx.ZBUF.ZMSK)
		return false;

	// Block when any bits are masked. Too many false positives if we don't.
	// Siren does a C32+Z24 clear with A masked, GTA:LCS does C32+Z24 but doesn't set FBMSK, leaving half
	// of the alpha channel untouched (no effect because it uses Z24 elsewhere).
	const GSLocalMemory::psm_t& frame_psm = GSLocalMemory::m_psm[m_cached_ctx.FRAME.PSM];
	const GSLocalMemory::psm_t& zbuf_psm = GSLocalMemory::m_psm[m_cached_ctx.ZBUF.PSM];
	if (((m_cached_ctx.FRAME.FBMSK & frame_psm.fmsk) != 0 && (m_cached_ctx.FRAME.FBMSK & zbuf_psm.fmsk) != 0))
	{
		if ((m_cached_ctx.FRAME.FBMSK & frame_psm.fmsk) == (0xFF000000 & frame_psm.fmsk))
		{
			// Alpha is masked, if the alpha is black anyways, and Z is writing to alpha, then just allow it. Tony Hawk Pro Skater 4 doesn't use the alpha channel but does this messy double clear.
			if (frame_psm.trbpp == 32 && zbuf_psm.trbpp == 32 && m_vt.m_max.c.a == 0 && m_vt.m_max.p.z < 0x1000000)
			{
				GSTextureCache::Target* frame = g_texture_cache->GetExactTarget(m_cached_ctx.FRAME.Block(), m_cached_ctx.FRAME.FBW, GSTextureCache::RenderTarget, m_cached_ctx.FRAME.Block());

				if (frame && frame->m_alpha_max > 0)
					return false;
			}
			else
				return false;
		}
		else
			return false;
	}

	// Z and color must be constant and the same and both are enabled.
	if (m_vt.m_eq.rgba != 0xFFFF || !m_vt.m_eq.z || (no_ds != no_rt))
		return false;

	const u32 write_color = GetConstantDirectWriteMemClearColor();
	const u32 write_depth = GetConstantDirectWriteMemClearDepth();
	if (write_color != write_depth)
		return false;

	// Frame and depth pointer can be inverted
	const bool clear_depth = (m_cached_ctx.FRAME.FBP > m_cached_ctx.ZBUF.ZBP);
	const u32 base = clear_depth ? m_cached_ctx.ZBUF.ZBP : m_cached_ctx.FRAME.FBP;
	const u32 half = clear_depth ? m_cached_ctx.FRAME.FBP : m_cached_ctx.ZBUF.ZBP;
	const bool enough_bits = (frame_psm.trbpp == zbuf_psm.trbpp);

	// Size of the current draw
	const u32 w_pages = (m_r.z + (frame_psm.pgs.x - 1)) / frame_psm.pgs.x;
	const u32 h_pages = (m_r.w + (frame_psm.pgs.y - 1)) / frame_psm.pgs.y;
	const u32 written_pages = w_pages * h_pages;

	// If both buffers are side by side we can expect a fast clear in on-going
	if (half > (base + written_pages) || half <= base)
		return false;

	// CoD: World at War draws a shadow map with RGB masked at the same page as the depth buffer, which is
	// double-half cleared. For testing, ignore any targets that don't have the bits we're drawing to.
	const bool req_valid_alpha = ((frame_psm.fmsk & zbuf_psm.fmsk) & 0xFF000000u) != 0;
	GSTextureCache::Target* half_point = g_texture_cache->GetExactTarget(half << 5, m_cached_ctx.FRAME.FBW, clear_depth ? GSTextureCache::RenderTarget : GSTextureCache::DepthStencil, half << 5);
	half_point = (half_point && half_point->m_valid_rgb && half_point->HasValidAlpha() == req_valid_alpha) ? half_point : nullptr;
	if (half_point && half_point->m_age <= 1)
		return false;

	// Don't allow double half clear to go through when the number of bits written through FRAME and Z are different.
	// GTA: LCS does this setup, along with a few other games. Thankfully if it's a zero clear, we'll clear both
	// separately, and the end result is the same because it gets invalidated. That's better than falsely detecting
	// double half clears, and ending up with 1024 high render targets which really shouldn't be.
	if ((!enough_bits && frame_psm.fmt != zbuf_psm.fmt && m_cached_ctx.FRAME.FBMSK != ((zbuf_psm.fmt == 1) ? 0xFF000000u : 0)) ||
		!GSUtil::HasCompatibleBits(m_cached_ctx.FRAME.PSM & ~0x30, m_cached_ctx.ZBUF.PSM & ~0x30)) // Bit depth is not the same (i.e. 32bit + 16bit).
	{
		GL_INS("HW: DetectDoubleHalfClear(): Inconsistent FRAME [%s, %08x] and ZBUF [%s] formats, not using double-half clear.",
			GSUtil::GetPSMName(m_cached_ctx.FRAME.PSM), m_cached_ctx.FRAME.FBMSK, GSUtil::GetPSMName(m_cached_ctx.ZBUF.PSM));

		// Spiderman: Web of Shadows clears its depth buffer with 32-bit FRAME and 24-bit Z. So the upper 8 bits of half
		// the depth buffer are not cleared, yay. We can't turn this into a 32-bit clear, because then it'll zero out
		// those bits, which other games need (e.g. Jak 2). We can't do a 24-bit clear, because something might rely
		// on half those bits actually getting zeroed. So, instead, we toss the depth buffer, and let the mem clear
		// path write out FRAME and Z separately, with their associated masks. Limit it to black to avoid false positives.
		if (write_color == 0)
		{
			// Don't check the *entire* size for the end, as some games (X-Men) decide it's done with Z and starts overwriting
			// the end with other things, which causes a resize, so the end point is no longer in the right place.
			// So let's just check there's at least one page over the half way point, at worst it means 2 targets overlap.
			const GSTextureCache::Target* base_tgt = g_texture_cache->GetExactTarget(base * GS_BLOCKS_PER_PAGE,
				m_cached_ctx.FRAME.FBW, clear_depth ? GSTextureCache::DepthStencil : GSTextureCache::RenderTarget, (half + 1) * GS_BLOCKS_PER_PAGE);
			if (base_tgt)
			{
				GL_INS("HW: DetectDoubleHalfClear(): Invalidating targets at 0x%x/0x%x due to different formats, and clear to black.",
					base * GS_BLOCKS_PER_PAGE, half * GS_BLOCKS_PER_PAGE);
				g_texture_cache->InvalidateVideoMemType(GSTextureCache::RenderTarget, base * GS_BLOCKS_PER_PAGE);
				g_texture_cache->InvalidateVideoMemType(GSTextureCache::RenderTarget, half * GS_BLOCKS_PER_PAGE);
				g_texture_cache->InvalidateVideoMemType(GSTextureCache::DepthStencil, base * GS_BLOCKS_PER_PAGE);
				g_texture_cache->InvalidateVideoMemType(GSTextureCache::DepthStencil, half * GS_BLOCKS_PER_PAGE);
			}
		}

		return false;
	}

	// Shortcut, if it's clearing Z then the clut overlap is not reading Z.
	if (m_state_flush_reason == CLUTCHANGE && clear_depth)
		return false;

	const int next_ctx = (m_state_flush_reason == CONTEXTCHANGE) ? m_env.PRIM.CTXT : (1 - m_env.PRIM.CTXT);

	// This is likely a full screen, can only really tell if this frame is used in the next draw, and we need to check if the height fills the next scissor.
	if (m_env.CTXT[next_ctx].FRAME.FBP == m_cached_ctx.FRAME.FBP && m_env.CTXT[next_ctx].FRAME.FBW == m_cached_ctx.FRAME.FBW && m_r.width() == static_cast<int>(m_cached_ctx.FRAME.FBW * 64) && m_r.height() >= static_cast<int>(m_env.CTXT[next_ctx].SCISSOR.SCAY1 + 1))
		return false;

	// Try peeking ahead to confirm whether this is a "normal" clear, where the two buffers just happen to be
	// bang up next to each other, or a double half clear. The two are really difficult to differentiate.
	// Have to check both contexts, because God of War 2 likes to do this in-between setting TRXDIR, which
	// causes a flush, and we don't have the next context backed up index set.
	bool horizontal = std::abs(static_cast<int>(m_cached_ctx.FRAME.FBP) - static_cast<int>(m_cached_ctx.ZBUF.ZBP)) == (m_cached_ctx.FRAME.FBW >> 1);
	const bool possible_next_clear = !m_env.PRIM.TME && !(m_env.SCANMSK.MSK & 2) && !m_env.CTXT[next_ctx].TEST.ATE && !m_env.CTXT[next_ctx].TEST.DATE &&
		(!m_env.CTXT[next_ctx].TEST.ZTE || m_env.CTXT[next_ctx].TEST.ZTST == ZTST_ALWAYS);

	const bool next_draw_match = m_env.CTXT[next_ctx].FRAME.FBP == m_cached_ctx.FRAME.FBP && m_env.CTXT[next_ctx].ZBUF.ZBP == m_cached_ctx.ZBUF.ZBP;

	// Match either because we got here early or the information is the same on the next draw and the next draw is not a clear.
	// Likely a misdetection.
	if (next_draw_match && !possible_next_clear)
	{
		return false;
	}
	else
	{
		// Check for a target matching the starting point. It might be in Z or FRAME...
		GSTextureCache::Target* tgt = g_texture_cache->GetTargetWithSharedBits(
			base * GS_BLOCKS_PER_PAGE, clear_depth ? m_cached_ctx.ZBUF.PSM : m_cached_ctx.FRAME.PSM);
		tgt = (tgt && tgt->m_valid_rgb && tgt->HasValidAlpha() == req_valid_alpha) ? tgt : nullptr;
		if (!tgt)
		{
			tgt = g_texture_cache->GetTargetWithSharedBits(
				base * GS_BLOCKS_PER_PAGE, clear_depth ? m_cached_ctx.FRAME.PSM : m_cached_ctx.ZBUF.PSM);
			tgt = (tgt && tgt->m_valid_rgb && tgt->HasValidAlpha() == req_valid_alpha) ? tgt : nullptr;
		}

		u32 end_block = ((half + written_pages) * GS_BLOCKS_PER_PAGE) - 1;

		if (tgt && tgt->m_age <= 1)
		{
			// Games generally write full pages when doing half clears, so if the half of the buffer doesn't match, we need to round it up to the page edge.
			// Dropship does this with half buffers of 128 high (32 * 4) when the final buffer is only actually 224 high (112 is half, centre of a page).
			GSVector4i target_rect = tgt->GetUnscaledRect();
			if ((target_rect.w / 2) & (frame_psm.pgs.y - 1))
			{
				target_rect.w = ((target_rect.w / 2) + (frame_psm.pgs.y - 1)) & ~(frame_psm.pgs.y - 1);
				target_rect.w *= 2;
			}
			// If the full size is an odd width and it's trying to do half (in the case of FF7 DoC it goes from 7 to 4), we need to recalculate our end check.
			if ((m_cached_ctx.FRAME.FBW * 2) == (tgt->m_TEX0.TBW + 1))
				end_block = GSLocalMemory::GetUnwrappedEndBlockAddress(tgt->m_TEX0.TBP0, tgt->m_TEX0.TBW + 1, tgt->m_TEX0.PSM, target_rect);
			else
				end_block = GSLocalMemory::GetUnwrappedEndBlockAddress(tgt->m_TEX0.TBP0, (m_cached_ctx.FRAME.FBW == (tgt->m_TEX0.TBW / 2)) ? tgt->m_TEX0.TBW : m_cached_ctx.FRAME.FBW, tgt->m_TEX0.PSM, target_rect);

			// Siren double half clears horizontally with half FBW instead of vertically.
			// We could use the FBW here, but using the rectangle seems a bit safer, because changing FBW
			// from one RT to another isn't uncommon.
			const GSVector4 vr = GSVector4(m_r.rintersect(tgt->m_valid)) / GSVector4(tgt->m_valid);
			horizontal = (vr.z < vr.w);
		}
		else if (((m_env.CTXT[next_ctx].FRAME.FBW + 1) & ~1) == m_cached_ctx.FRAME.FBW * 2)
		{
			horizontal = true;
		}

		// Are we clearing over the middle of this target?
		if ((((half + written_pages) * GS_BLOCKS_PER_PAGE) - 1) > end_block)
		{
			return false;
		}
	}

	GL_INS("HW: DetectDoubleHalfClear(): Clearing %s %s, fbp=%x, zbp=%x, pages=%u, base=%x, half=%x, rect=(%d,%d=>%d,%d)",
		clear_depth ? "depth" : "color", horizontal ? "horizontally" : "vertically", m_cached_ctx.FRAME.Block(),
		m_cached_ctx.ZBUF.Block(), written_pages, base * GS_BLOCKS_PER_PAGE, half * GS_BLOCKS_PER_PAGE, m_r.x, m_r.y, m_r.z,
		m_r.w);

	// Double the clear rect.
	if (horizontal)
	{
		const int width = m_r.width();
		m_r.z = (w_pages * frame_psm.pgs.x);
		m_r.z += m_r.x + width;

		const u32 new_w_pages = (m_r.z + 63) / 64;
		if (new_w_pages > m_cached_ctx.FRAME.FBW)
		{
			GL_INS("HW: DetectDoubleHalfClear(): Doubling FBW because %u pages wide is less than FBW %u", new_w_pages, m_cached_ctx.FRAME.FBW);
			m_cached_ctx.FRAME.FBW *= 2;
		}
	}
	else
	{
		const int height = m_r.height();

		// We don't want to double half clear already full sized targets, making them double the size, this could be very bad.
		// This gets triggered by Monster Lab which clears the Z and FRAME in one go, butted up against each other.
		// It's highly unlikely that it will actually require a > 600 high framebuffer, but check with the display height first.
		const int display_height = PCRTCDisplays.GetResolution().y;
		if ((display_height != 0 && height >= (display_height - 1)) || height > 300)
			return false;

		m_r.w = ((half - base) / m_cached_ctx.FRAME.FBW) * frame_psm.pgs.y;
		m_r.w += m_r.y + height;
	}
	ReplaceVerticesWithSprite(m_r, GSVector2i(1, 1));

	// Prevent wasting time looking up and creating the target which is getting blown away.
	if (frame_psm.trbpp >= zbuf_psm.trbpp)
	{
		SetNewFRAME(base * GS_BLOCKS_PER_PAGE, m_cached_ctx.FRAME.FBW, m_cached_ctx.FRAME.PSM);
		m_cached_ctx.ZBUF.ZMSK = true;
		no_rt = false;
		no_ds = true;
	}
	else
	{
		SetNewZBUF(base * GS_BLOCKS_PER_PAGE, m_cached_ctx.ZBUF.PSM);
		m_cached_ctx.FRAME.FBMSK = 0xFFFFFFFF;
		no_rt = true;
		no_ds = false;
	}

	// Remove any targets at the half-buffer point, they're getting overwritten.
	g_texture_cache->InvalidateVideoMemType(GSTextureCache::RenderTarget, half * GS_BLOCKS_PER_PAGE);
	g_texture_cache->InvalidateVideoMemType(GSTextureCache::DepthStencil, half * GS_BLOCKS_PER_PAGE);
	return true;
}

bool GSRendererHW::DetectRedundantBufferClear(bool& no_rt, bool& no_ds, u32 fm_mask)
{
	// This function handles the case where the game points FRAME and ZBP at the same page, and both FRAME and Z
	// write the same bits. A few games do this, including Flatout 2, DMC3, Ratchet & Clank, Gundam, and Superman.
	if (m_cached_ctx.FRAME.FBP != m_cached_ctx.ZBUF.ZBP || m_cached_ctx.ZBUF.ZMSK)
		return false;

	// Frame and Z aren't writing any overlapping bits.
	// We can't check for exactly the same bitmask, because some games do C32 FRAME with Z24, and no FBMSK.
	if (((~m_cached_ctx.FRAME.FBMSK & fm_mask) & GSLocalMemory::m_psm[m_cached_ctx.ZBUF.PSM].fmsk) == 0)
		return false;

	// Frame and Z have different bit depths and we're doing a zero clear. We don't care about page alignment here.
	// If we don't disable one or the other, the texture cache could get corrupted on target lookup.
	// Only Tokyo Xtreme Racer 3 is know to hit this path, and draws small vertical strips with 32 bit color and 16 bit depth.
	const bool is_zero_color_clear = m_vt.m_eq.rgba == 0xFFFF && GetConstantDirectWriteMemClearColor() == 0;
	const bool is_zero_depth_clear = m_vt.m_eq.z && GetConstantDirectWriteMemClearDepth() == 0;
	if (GSLocalMemory::m_psm[m_cached_ctx.FRAME.PSM].bpp != GSLocalMemory::m_psm[m_cached_ctx.ZBUF.PSM].bpp &&
		is_zero_color_clear && is_zero_depth_clear)
	{
		m_cached_ctx.ZBUF.ZMSK = true;
		no_ds = true;
		no_rt = false;
		return true;
	}

	// Make sure the width is page aligned, so we don't break powerdrome-style clears where Z writes the right side of the page.
	// We can't check page alignment on the size entirely, because Ratchet does 256x127 clears...
	// Test cases: Devil May Cry 3, Tom & Jerry.
	if ((m_r.x & 63) != 0 || (m_r.z & 63) != 0)
		return false;

	// Compute how many bits are actually written through FRAME. Normally we'd use popcnt, but we still have to
	// support SSE4.1. If we somehow don't have a contiguous FBMSK, we're in trouble anyway...
	const u32 frame_bits_written = 32 - std::countl_zero(~m_cached_ctx.FRAME.FBMSK & fm_mask);

	// Keep Z if we have a target at this location already, or if Z is writing more bits than FRAME.
	const u32 z_bits_written = GSLocalMemory::m_psm[m_cached_ctx.ZBUF.PSM].trbpp;
	const GSTextureCache::Target* ztgt = g_texture_cache->GetTargetWithSharedBits(m_cached_ctx.ZBUF.Block(), m_cached_ctx.ZBUF.PSM);
	const bool keep_z = (ztgt && ztgt->m_valid_rgb && z_bits_written >= frame_bits_written) || (z_bits_written > frame_bits_written);
	GL_INS("HW: FRAME and ZBUF writing page-aligned same data, discarding %s", keep_z ? "FRAME" : "ZBUF");
	if (keep_z)
	{
		m_cached_ctx.FRAME.FBMSK = 0xFFFFFFFFu;
		no_rt = true;
		no_ds = false;
	}
	else
	{
		m_cached_ctx.ZBUF.ZMSK = true;
		no_ds = true;
		no_rt = false;
	}

	return true;
}

bool GSRendererHW::TryTargetClear(GSTextureCache::Target* rt, GSTextureCache::Target* ds, bool preserve_rt_color, bool preserve_depth)
{
	if (m_vt.m_eq.rgba != 0xFFFF || !m_vt.m_eq.z)
		return false;

	bool skip = true;
	if (rt)
	{
		if (!preserve_rt_color && !IsReallyDithered() && m_r.rintersect(rt->m_valid).eq(rt->m_valid))
		{
			const u32 c = GetConstantDirectWriteMemClearColor();
			u32 clear_c = c;
			const bool has_alpha = GSLocalMemory::m_psm[rt->m_TEX0.PSM].trbpp != 24;
			const bool alpha_one_or_less = has_alpha && (c >> 24) <= 0x80;
			GL_INS("HW: TryTargetClear(): RT at %x <= %08X", rt->m_TEX0.TBP0, c);

			if (rt->m_rt_alpha_scale || alpha_one_or_less)
			{
				if (alpha_one_or_less)
				{
					const u32 new_alpha = std::min((c >> 24) * 2U, 255U);
					clear_c = (clear_c & 0xFFFFFF) | (new_alpha << 24);
					rt->m_rt_alpha_scale = true;
				}
				else
				{
					rt->m_rt_alpha_scale = false;
				}
			}

			g_gs_device->ClearRenderTarget(rt->m_texture, clear_c);
			rt->m_dirty.clear();

			if (has_alpha)
			{
				rt->m_alpha_max = c >> 24;
				rt->m_alpha_min = c >> 24;
			}

			if (!rt->m_32_bits_fmt)
			{
				rt->m_alpha_max &= 128;
				rt->m_alpha_min &= 128;
			}
			rt->m_alpha_range = false;
		}
		else
		{
			skip = false;
		}
	}

	if (ds)
	{
		if (ds && !preserve_depth && m_r.rintersect(ds->m_valid).eq(ds->m_valid))
		{
			const u32 max_z = 0xFFFFFFFF >> (GSLocalMemory::m_psm[m_cached_ctx.ZBUF.PSM].fmt * 8);
			const u32 z = std::min(max_z, m_vertex->buff[1].XYZ.Z);
			const float d = static_cast<float>(z) * 0x1p-32f;
			GL_INS("HW: TryTargetClear(): DS at %x <= %f", ds->m_TEX0.TBP0, d);
			g_gs_device->ClearDepth(ds->m_texture, d);
			ds->m_dirty.clear();
			ds->m_alpha_max = z >> 24;
			ds->m_alpha_min = z >> 24;

			if (GSLocalMemory::m_psm[ds->m_TEX0.PSM].bpp == 16)
			{
				ds->m_alpha_max &= 128;
				ds->m_alpha_min &= 128;
			}
		}
		else
		{
			skip = false;
		}
	}

	return skip;
}

bool GSRendererHW::TryGSMemClear(bool no_rt, bool preserve_rt, bool invalidate_rt, u32 rt_end_bp,
	bool no_ds, bool preserve_z, bool invalidate_z, u32 ds_end_bp)
{
	if (m_primitive_covers_without_gaps == NoGapsType::GapsFound)
		return false;

	// Limit the hack to a single full buffer clear. Some games might use severals column to clear a screen
	// but hopefully it will be enough.
	if (m_r.width() < ((static_cast<int>(m_cached_ctx.FRAME.FBW) - 1) * 64))
		return false;

	if (!no_rt && (!preserve_rt || (IsOpaque() && m_cached_ctx.FRAME.FBMSK)))
	{
		ClearGSLocalMemory(m_context->offset.fb, m_r, GetConstantDirectWriteMemClearColor());

		if (invalidate_rt && !preserve_rt)
		{
			g_texture_cache->InvalidateVideoMem(m_context->offset.fb, m_r, false);
			g_texture_cache->InvalidateContainedTargets(
				GSLocalMemory::GetStartBlockAddress(
					m_cached_ctx.FRAME.Block(), m_cached_ctx.FRAME.FBW, m_cached_ctx.FRAME.PSM, m_r),
				rt_end_bp, m_cached_ctx.FRAME.PSM, m_cached_ctx.FRAME.FBW, m_cached_ctx.FRAME.FBMSK);

			GSUploadQueue clear_queue;
			clear_queue.transfer_type = EEGS_TransferType::Clear;
			clear_queue.draw = s_n;
			clear_queue.rect = m_r;
			clear_queue.blit.DBP = m_cached_ctx.FRAME.Block();
			clear_queue.blit.DBW = m_cached_ctx.FRAME.FBW;
			clear_queue.blit.DPSM = m_cached_ctx.FRAME.PSM;
			m_draw_transfers.push_back(clear_queue);
		}
		else
		{
			g_texture_cache->InvalidateContainedTargets(
				GSLocalMemory::GetStartBlockAddress(
					m_cached_ctx.FRAME.Block(), m_cached_ctx.FRAME.FBW, m_cached_ctx.FRAME.PSM, m_r),
				rt_end_bp, m_cached_ctx.FRAME.PSM, m_cached_ctx.FRAME.FBW, m_cached_ctx.FRAME.FBMSK, true);
		}
	}

	if (!no_ds && !preserve_z)
	{
		ClearGSLocalMemory(m_context->offset.zb, m_r, m_vertex->buff[1].XYZ.Z);

		if (invalidate_z)
		{
			g_texture_cache->InvalidateVideoMem(m_context->offset.zb, m_r, false);
			g_texture_cache->InvalidateContainedTargets(
				GSLocalMemory::GetStartBlockAddress(
					m_cached_ctx.ZBUF.Block(), m_cached_ctx.FRAME.FBW, m_cached_ctx.ZBUF.PSM, m_r),
				ds_end_bp, m_cached_ctx.ZBUF.PSM, m_cached_ctx.FRAME.FBW);

			GSUploadQueue clear_queue;
			clear_queue.transfer_type = EEGS_TransferType::Clear;
			clear_queue.draw = s_n;
			clear_queue.rect = m_r;
			clear_queue.blit.DBP = m_cached_ctx.ZBUF.Block();
			clear_queue.blit.DBW = m_cached_ctx.FRAME.FBW;
			clear_queue.blit.DPSM = m_cached_ctx.ZBUF.PSM;
			m_draw_transfers.push_back(clear_queue);
		}
	}

	return ((invalidate_rt || no_rt) && (invalidate_z || no_ds));
}

void GSRendererHW::ClearGSLocalMemory(const GSOffset& off, const GSVector4i& r, u32 vert_color)
{
	ForjaGsTime::AmountScope forja_clear(ForjaGsTime::ClearMem, ForjaGsTime::st.clear, static_cast<uint64_t>(std::max(r.width(), 0)) * std::max(r.height(), 0)); // the meter
	GL_INS("HW: ClearGSLocalMemory(): %08X %d,%d => %d,%d @ BP %x BW %u %s", vert_color, r.x, r.y, r.z, r.w, off.bp(),
		off.bw(), GSUtil::GetPSMName(off.psm()));

	const u32 psm = (off.psm() == PSMCT32 && m_cached_ctx.FRAME.FBMSK == 0xFF000000u) ? PSMCT24 : off.psm();
	const int format = GSLocalMemory::m_psm[psm].fmt;

	const int left = r.left;
	const int right = r.right;
	const int bottom = r.bottom;
	int top = r.top;
	u32 drawing_mask = GSLocalMemory::m_psm[psm].depth ? 0x0 : m_cached_ctx.FRAME.FBMSK;

	// Process the page aligned region first, then fall back to anything which is not.
	// Since pages are linear in memory, we can do it basically with a vector memset.
	// If the draw area is greater than the FBW.. I don't want to deal with that here..

	const u32 fbw = m_cached_ctx.FRAME.FBW;
	const u32 pages_wide = r.z / 64u;
	const GSVector2i& pgs = GSLocalMemory::m_psm[psm].pgs;
	if (left == 0 && top == 0 && (right & (pgs.x - 1)) == 0 && pages_wide <= fbw)
	{
		const u32 pixels_per_page = pgs.x * pgs.y;
		const int page_aligned_bottom = (bottom & ~(pgs.y - 1));
		const u64 once_key = ForjaClearOnce::Key(format, drawing_mask, vert_color); // 378 in the app, "Borrado una vez"
		const bool forja_once = ForjaClearOnce::g_mode.load(std::memory_order_relaxed) > 0;

		if (format == GSLocalMemory::PSM_FMT_32)
		{
			const GSVector4i vcolor = GSVector4i(vert_color & ~drawing_mask);
			const u32 iterations_per_page = (pages_wide * pixels_per_page) / 4;
			const GSVector4i mask = GSVector4i(drawing_mask);
			pxAssert((off.bp() & (GS_BLOCKS_PER_PAGE - 1)) == 0);
			for (u32 current_page = off.bp() >> 5; top < page_aligned_bottom; top += pgs.y, current_page += fbw)
			{
				current_page &= (GS_MAX_PAGES - 1);
				GSVector4i* ptr = reinterpret_cast<GSVector4i*>(m_mem.vm8() + current_page * GS_PAGE_SIZE);
				GSVector4i* const ptr_end = ptr + iterations_per_page;
				if (forja_once) // 383 in the app: page by page
				{
					ForjaClearOnce::Pages(current_page, pages_wide, once_key, ptr, mask, vcolor);
					continue;
				}
				for (u32 i = 0; i < pages_wide; i++) // 579
					ForjaSubidas::ForgetPage(current_page + i);
				if (drawing_mask)
				{
					while (ptr != ptr_end)
					{
						*ptr = (*ptr & mask) | vcolor;
						ptr++;
					}
				}
				else
				{
					while (ptr != ptr_end)
						*(ptr++) = vcolor;
				}
			}
		}
		else if (format == GSLocalMemory::PSM_FMT_24)
		{
			const GSVector4i mask = GSVector4i::xff000000() | GSVector4i(drawing_mask);
			const GSVector4i vcolor = GSVector4i((vert_color & 0x00ffffffu) & ~drawing_mask);
			const u32 iterations_per_page = (pages_wide * pixels_per_page) / 4;
			pxAssert((off.bp() & (GS_BLOCKS_PER_PAGE - 1)) == 0);
			for (u32 current_page = off.bp() >> 5; top < page_aligned_bottom; top += pgs.y, current_page += fbw)
			{
				current_page &= (GS_MAX_PAGES - 1);
				GSVector4i* ptr = reinterpret_cast<GSVector4i*>(m_mem.vm8() + current_page * GS_PAGE_SIZE);
				GSVector4i* const ptr_end = ptr + iterations_per_page;
				if (forja_once) // 383 in the app: page by page
				{
					ForjaClearOnce::Pages(current_page, pages_wide, once_key, ptr, mask, vcolor);
					continue;
				}
				for (u32 i = 0; i < pages_wide; i++) // 579
					ForjaSubidas::ForgetPage(current_page + i);
				while (ptr != ptr_end)
				{
					*ptr = (*ptr & mask) | vcolor;
					ptr++;
				}
			}
		}
		else if (format == GSLocalMemory::PSM_FMT_16)
		{
			const u16 converted_color = ((vert_color >> 16) & 0x8000) | ((vert_color >> 9) & 0x7C00) |
			                            ((vert_color >> 6) & 0x7E0) | ((vert_color >> 3) & 0x1F);
			const u16 converted_mask = ((drawing_mask >> 16) & 0x8000) | ((drawing_mask >> 9) & 0x7C00) |
			                           ((drawing_mask >> 6) & 0x7E0) | ((drawing_mask >> 3) & 0x1F);
			const GSVector4i vcolor = GSVector4i::broadcast16(converted_color);
			const GSVector4i mask = GSVector4i::broadcast16(converted_mask);
			const u32 iterations_per_page = (pages_wide * pixels_per_page) / 8;
			pxAssert((off.bp() & (GS_BLOCKS_PER_PAGE - 1)) == 0);
			for (u32 current_page = off.bp() >> 5; top < page_aligned_bottom; top += pgs.y, current_page += fbw)
			{
				current_page &= (GS_MAX_PAGES - 1);
				GSVector4i* ptr = reinterpret_cast<GSVector4i*>(m_mem.vm8() + current_page * GS_PAGE_SIZE);
				GSVector4i* const ptr_end = ptr + iterations_per_page;
				if (forja_once) // 383 in the app: page by page
				{
					ForjaClearOnce::Pages(current_page, pages_wide, once_key, ptr, mask, vcolor);
					continue;
				}
				for (u32 i = 0; i < pages_wide; i++) // 579
					ForjaSubidas::ForgetPage(current_page + i);
				if (converted_mask)
				{
					while (ptr != ptr_end)
					{
						*ptr = (*ptr & mask) | vcolor;
						ptr++;
					}
				}
				else
				{
					while (ptr != ptr_end)
						*(ptr++) = vcolor;
				}
			}
		}
	}

	if (top < bottom && left < right) // the pixels left are written one by one
		ForjaClearOnce::Forget(off, GSVector4i(left, top, right, bottom));

	if (format == GSLocalMemory::PSM_FMT_32)
	{
		const u32 mask = drawing_mask;
		const u32 vcolor = vert_color & ~mask;
		// Based on WritePixel32
		u32* vm = m_mem.vm32();
		for (int y = top; y < bottom; y++)
		{
			GSOffset::PAHelper pa = off.assertSizesMatch(GSLocalMemory::swizzle32).paMulti(0, y);

			for (int x = left; x < right; x++)
				vm[pa.value(x)] = vcolor | (vm[pa.value(x)] & mask);
		}
	}
	else if (format == GSLocalMemory::PSM_FMT_24)
	{
		// Based on WritePixel24
		u32* vm = m_mem.vm32();
		const u32 mask = drawing_mask | 0xff000000u;
		const u32 write_color = (vert_color & 0xffffffu) & ~mask;
		for (int y = top; y < bottom; y++)
		{
			GSOffset::PAHelper pa = off.assertSizesMatch(GSLocalMemory::swizzle32).paMulti(0, y);

			for (int x = left; x < right; x++)
				vm[pa.value(x)] = (vm[pa.value(x)] & mask) | write_color;
		}
	}
	else if (format == GSLocalMemory::PSM_FMT_16)
	{
		const u16 converted_mask = ((drawing_mask >> 16) & 0x8000) | ((drawing_mask >> 9) & 0x7C00) |
		                           ((drawing_mask >> 6) & 0x7E0) | ((drawing_mask >> 3) & 0x1F);
		const u16 converted_color = (((vert_color >> 16) & 0x8000) | ((vert_color >> 9) & 0x7C00) | ((vert_color >> 6) & 0x7E0) | ((vert_color >> 3) & 0x1F)) & ~converted_mask;

		// Based on WritePixel16
		u16* vm = m_mem.vm16();
		for (int y = top; y < bottom; y++)
		{
			GSOffset::PAHelper pa = off.assertSizesMatch(GSLocalMemory::swizzle16).paMulti(0, y);

			for (int x = left; x < right; x++)
				vm[pa.value(x)] = converted_color | (vm[pa.value(x)] & converted_mask);
		}
	}
}

bool GSRendererHW::OI_BlitFMV(GSTextureCache::Target* _rt, GSTextureCache::Source* tex, const GSVector4i& r_draw)
{
	// Not required when using Tex in RT
	if (r_draw.w > 1024 && (m_vt.m_primclass == GS_SPRITE_CLASS) && (m_vertex->next == 2) && m_process_texture && !PRIM->ABE &&
		tex && !tex->m_target && m_cached_ctx.TEX0.TBW > 0 && GSConfig.UserHacks_TextureInsideRt == GSTextureInRtMode::Disabled)
	{
		GL_PUSH("HW: OI_BlitFMV");

		GL_INS("HW: OI_BlitFMV");

		// The draw is done past the RT at the location of the texture. To avoid various upscaling mess
		// We will blit the data from the top to the bottom of the texture manually.

		// Expected memory representation
		// -----------------------------------------------------------------
		// RT (2 half frame)
		// -----------------------------------------------------------------
		// Top of Texture (full height frame)
		//
		// Bottom of Texture (half height frame, will be the copy of Top texture after the draw)
		// -----------------------------------------------------------------

		// Do not use tw and th, if it has been optimized to not be the TEX0 size, it will crash.
		const int tw = tex->m_unscaled_size.x;
		int th = tex->m_unscaled_size.y;

		// Compute the Bottom of texture rectangle
		pxAssert(m_cached_ctx.TEX0.TBP0 > m_cached_ctx.FRAME.Block());
		const int offset = (m_cached_ctx.TEX0.TBP0 - m_cached_ctx.FRAME.Block()) / m_cached_ctx.TEX0.TBW;
		GSVector4i r_texture(r_draw);
		r_texture.y -= offset;
		r_texture.w -= offset;
		const int new_height = std::max(r_texture.w, th);

		if (GSTexture* temp_tex = g_gs_device->CreateTexture(tw, new_height, 1, tex->m_texture->GetFormat(), true))
		{
			if (GSTexture* rt = g_gs_device->CreateFeedbackTarget(tw, new_height, GSTexture::Format::Color))
			{
				// sRect is the top of texture
				// Need to half pixel offset the dest tex coordinates as draw pixels are top left instead of centre for texel reads.
				const GSVector4 dRect = GSVector4(r_texture) + GSVector4(0.5f);
				const GSVector4i r_full(0, 0, tw, th);

				g_gs_device->CopyRect(tex->m_texture, rt, r_full, 0, 0);

				g_texture_cache->ReplaceSourceTexture(tex, temp_tex, tex->m_scale, GSVector2i(tw, new_height), nullptr, false);

				if (tex->m_region.HasY())
				{
					if (tex->m_region.GetMaxY() == th)
					{
						tex->m_region.bits &= ~(0xFFFF0000ULL << 32);
						tex->m_region.SetY(tex->m_region.GetMinY(), new_height);
					}
				}
				th = new_height;
				const GSVector4 sRect(m_vt.m_min.t.x / tw, m_vt.m_min.t.y / th, m_vt.m_max.t.x / tw, m_vt.m_max.t.y / th);
				const GSVector4i r_full_new(0, 0, tw, th);
				g_gs_device->StretchRectAuto(tex->m_texture, sRect, rt, dRect, BilnIf(m_vt.IsRealLinear()));
				g_gs_device->CopyRect(rt, tex->m_texture, r_full_new, 0, 0);
				g_gs_device->Recycle(rt);
			}

			// Copy back the texture into the GS mem. I don't know why but it will be
			// reuploaded again later
			g_texture_cache->Read(tex, r_texture.rintersect(tex->m_texture->GetRect()));

		}
		g_texture_cache->InvalidateVideoMemSubTarget(_rt);

		return false; // skip current draw
	}

	// Nothing to see keep going
	return true;
}

bool GSRendererHW::AreAnyPixelsDiscarded() const
{
	return ((m_draw_env->SCANMSK.MSK & 2) || // skipping rows
	        (m_cached_ctx.TEST.ATE && m_cached_ctx.TEST.AFAIL != AFAIL_FB_ONLY) || // testing alpha (might discard some pixels)
	        m_cached_ctx.TEST.DATE); // reading alpha
}

bool GSRendererHW::IsDiscardingDstColor()
{
	return ((!PRIM->ABE || IsOpaque() || m_context->ALPHA.IsBlack()) && // no blending or writing black
	        !AreAnyPixelsDiscarded() && (m_cached_ctx.FRAME.FBMSK & GSLocalMemory::m_psm[m_cached_ctx.FRAME.PSM].fmsk) == 0); // no channels masked
}

bool GSRendererHW::IsDiscardingDstRGB()
{
	return ((!PRIM->ABE || IsOpaque() || m_context->ALPHA.IsBlack() || !m_context->ALPHA.IsCdInBlend()) && // no blending or writing black
	        ((m_cached_ctx.FRAME.FBMSK & GSLocalMemory::m_psm[m_cached_ctx.FRAME.PSM].fmsk) & 0xFFFFFFu) == 0); // RGB isn't masked
}

bool GSRendererHW::IsDiscardingDstAlpha() const
{
	return ((!PRIM->ABE || m_context->ALPHA.C != 1) && // not using Ad
	        ((m_cached_ctx.FRAME.FBMSK & GSLocalMemory::m_psm[m_cached_ctx.FRAME.PSM].fmsk) & 0xFF000000u) == 0) && // alpha isn't masked
	       (!m_cached_ctx.TEST.ATE || !(m_cached_ctx.TEST.ATST == ATST_NEVER && m_cached_ctx.TEST.AFAIL == AFAIL_RGB_ONLY && m_cached_ctx.FRAME.PSM == PSMCT32)); // No alpha test or no rbg only
}

// Like PrimitiveCoversWithoutGaps but with texture coordinates.
bool GSRendererHW::TextureCoversWithoutGapsNotEqual()
{
	if (m_vt.m_primclass != GS_SPRITE_CLASS)
	{
		return false;
	}

	// Simple case: one sprite.
	if (m_index->tail == 2)
	{
		return true;
	}

	const GSVertex* v = &m_vertex->buff[0];
	const int first_dpY = v[1].XYZ.Y - v[0].XYZ.Y;
	const int first_dpX = v[1].XYZ.X - v[0].XYZ.X;
	const int first_dtV = v[1].V - v[0].V;
	const int first_dtU = v[1].U - v[0].U;
	const u32 next_count = m_vertex->next;

	// Horizontal Match.
	if ((first_dpX >> 4) == m_r.z)
	{
		// Borrowed from MergeSprite() modified to calculate heights.
		for (u32 i = 2; i < next_count; i += 2)
		{
			const int last_tV = v[i - 1].V;
			const int dtV = v[i + 1].V - v[i].V;
			const u32 last_tV_diff = std::abs(static_cast<int>(v[i].XYZ.Y) - last_tV);
			if (std::abs(dtV - first_dtV) >= 16 || last_tV_diff >= 16 || last_tV_diff == 0)
			{
				return false;
			}
		}

		return true;
	}

	// Vertical Match.
	if ((first_dpY >> 4) == m_r.w)
	{
		// Borrowed from MergeSprite().
		for (u32 i = 2; i < next_count; i += 2)
		{
			const int last_tU = v[i - 1].U;
			const int this_start_U = v[i].U;
			const int last_start_U = v[i - 2].U;

			const int dtU = v[i + 1].U - v[i].U;

			if (this_start_U < last_start_U)
			{
				if (std::abs(dtU - last_start_U) >= 16 || std::abs(this_start_U) >= 16)
				{
					return false;
				}
			}
			else
			{
				const u32 last_tU_diff = std::abs(this_start_U - last_tU);
				if (std::abs(dtU - first_dtU) >= 16 || last_tU_diff >= 16 || last_tU_diff == 0)
				{
					return false;
				}
			}
		}

		return true;
	}

	return false;
}

int GSRendererHW::IsScalingDraw(GSTextureCache::Source* src, bool no_gaps)
{
	if (GSConfig.UserHacks_NativeScaling == GSNativeScaling::Off)
		return 0;

	const GSVector2i draw_size = GSVector2i(m_vt.m_max.p.x - m_vt.m_min.p.x, m_vt.m_max.p.y - m_vt.m_min.p.y);
	GSVector2i tex_size = GSVector2i(m_vt.m_max.t.x - m_vt.m_min.t.x, m_vt.m_max.t.y - m_vt.m_min.t.y);

	tex_size.x = std::min(tex_size.x, 1 << m_cached_ctx.TEX0.TW);
	tex_size.y = std::min(tex_size.y, 1 << m_cached_ctx.TEX0.TH);

	const bool is_target_src = src && src->m_from_target;
	const bool is_recursive = m_cached_ctx.FRAME.Block() == m_cached_ctx.TEX0.TBP0;
	// Try to catch cases of stupid draws like Manhunt and Syphon Filter where they sample a single pixel.
	// Also make sure it's grabbing most of the texture.
	if (tex_size.x == 0 || tex_size.y == 0 || draw_size.x == 0 || draw_size.y == 0)
		return 0;

	const bool no_resize = (std::abs(draw_size.x - tex_size.x) <= 1 && std::abs(draw_size.y - tex_size.y) <= 1);
	const bool can_maintain = no_resize || (!is_target_src && m_index->tail == 2);

	if (!src || ((!is_target_src || (src->m_from_target->m_downscaled || GSConfig.UserHacks_NativeScaling > GSNativeScaling::Aggressive)) && can_maintain))
		return -1;

	const GSDrawingContext& next_ctx = m_env.CTXT[m_env.PRIM.CTXT];
	const bool next_tex0_is_draw = m_env.PRIM.TME && next_ctx.TEX0.TBP0 == m_cached_ctx.FRAME.Block() && next_ctx.TEX1.MMAG == 1;
	if (!PRIM->TME || (m_context->TEX1.MMAG != 1 && !next_tex0_is_draw) || m_vt.m_primclass < GS_TRIANGLE_CLASS || 
		(is_recursive && !m_r.rintersect(GSVector4i(m_vt.m_min.t.x, m_vt.m_min.t.y, m_vt.m_max.t.x, m_vt.m_max.t.y)).rempty()) || // Same target with overlap.
		IsMipMapDraw() || GSLocalMemory::m_psm[m_cached_ctx.TEX0.PSM].trbpp <= 8)
		return 0;

	const bool is_smaller = draw_size.x <= (tex_size.x * 0.75f) && draw_size.y <= (tex_size.y * 0.75f);
	const bool is_smaller_and_writing_back = draw_size.x < tex_size.x && draw_size.y < tex_size.y && next_ctx.FRAME.Block() == m_cached_ctx.TEX0.TBP0 && next_ctx.TEX0.TBP0 == m_cached_ctx.FRAME.Block();
	// Should usually be 2x but some games like Monster House goes from 512x448 -> 128x128
	const bool is_downscale = m_cached_ctx.TEX0.TBW >= m_cached_ctx.FRAME.FBW && (is_smaller || is_smaller_and_writing_back);
	// Check we're getting most of the texture and not just stenciling a part of it.
	// Only allow non-bilineared downscales if it's most of the target (misdetections of shadows in Naruto, Transformers etc), otherwise it's fine.
	const GSVector4i src_valid = src->m_from_target ? src->m_from_target->m_valid : src->m_valid_rect;
	const GSVector2i tex_size_half = GSVector2i((src->GetRegion().HasX() ? src->GetRegionSize().x : src_valid.width()) / 2, (src->GetRegion().HasY() ? src->GetRegionSize().y : src_valid.height()) / 2);
	const bool possible_downscale = m_context->TEX1.MMIN == 1 || !src->m_from_target || src->m_from_target->m_downscaled || GSConfig.UserHacks_NativeScaling > GSNativeScaling::Aggressive || tex_size.x >= tex_size_half.x || tex_size.y >= tex_size_half.y;

	if (is_downscale && (draw_size.x >= PCRTCDisplays.GetResolution().x || !possible_downscale || is_recursive))
		return 0;

	const bool is_upscale = m_cached_ctx.TEX0.TBW <= m_cached_ctx.FRAME.FBW && ((draw_size.x / tex_size.x) >= 4 || (draw_size.y / tex_size.y) >= 4);
	// DMC does a blit in strips with the scissor to keep it inside page boundaries, so that's not technically full coverage
	// but good enough for what we want.
	const bool no_gaps_or_single_sprite = (is_downscale || is_upscale) && (no_gaps || (m_vt.m_primclass == GS_SPRITE_CLASS && SpriteDrawWithoutGaps()));

	const bool dst_discarded = IsDiscardingDstRGB() || IsDiscardingDstAlpha();
	if (!is_recursive && no_gaps_or_single_sprite && ((is_upscale && !m_context->ALPHA.IsOpaque()) ||
		(is_downscale && (dst_discarded || (PRIM->ABE && m_context->ALPHA.C == 2 && m_context->ALPHA.FIX == 255)))))
	{
		GL_INS("HW: %s draw detected - from %dx%d to %dx%d draw %lld", is_downscale ? "Downscale" : "Upscale", tex_size.x, tex_size.y, draw_size.x, draw_size.y, s_n);
		return is_upscale ? 2 : 1;
	}

	// Last ditched check if it's doing a lot of small draws exactly the same which could be recursive lighting bloom.
	if (m_vt.m_primclass == GS_SPRITE_CLASS && m_index->tail > 2 && !no_gaps_or_single_sprite && m_context->TEX1.MMAG == 1 && is_target_src && (m_cached_ctx.TEST.ZTST == ZTST_ALWAYS || m_cached_ctx.TEST.ZTE == 0) &&
		!m_context->ALPHA.IsOpaque() && GSLocalMemory::m_psm[m_cached_ctx.FRAME.PSM].bpp == GSLocalMemory::m_psm[m_cached_ctx.TEX0.PSM].bpp)
	{
		GSVertex* v = &m_vertex->buff[0];
		float tw = 1 << src->m_TEX0.TW;
		float th = 1 << src->m_TEX0.TH;

		const int first_u = (PRIM->FST) ? (v[1].U - v[0].U) >> 4 : std::floor(static_cast<int>(tw * v[1].ST.S) - static_cast<int>(tw * v[0].ST.S));
		const int first_v = (PRIM->FST) ? (v[1].V - v[0].V) >> 4 : std::floor(static_cast<int>(th * v[1].ST.T) - static_cast<int>(th * v[0].ST.T));
		const int first_x = (v[1].XYZ.X - v[0].XYZ.X) >> 4;
		const int first_y = (v[1].XYZ.Y - v[0].XYZ.Y) >> 4;

		const u32 half_color_mask = (m_vt.m_min.c == GSVector4i(64, 64, 64, 64)).mask() & 0xfff;
		const bool possible_fake_bilinear = no_resize && PRIM->ABE && m_context->ALPHA.IsAdditive() && m_cached_ctx.TEX0.TFX == TFX_MODULATE && m_vt.m_eq.rgba && half_color_mask == 0xfff;

		if (first_x >= first_u && first_y >= first_v && (!no_resize || possible_fake_bilinear) && ((draw_size.x != first_x && draw_size.y != first_y) || (tex_size.x != first_u && tex_size.y != first_v)) && std::abs(draw_size.x - first_x) <= 4 && std::abs(draw_size.y - first_y) <= 4)
		{
			for (u32 i = 2; i < m_index->tail; i += 2)
			{
				const int next_u = (PRIM->FST) ? (v[i + 1].U - v[i].U) >> 4 : std::floor(static_cast<int>(tw * v[i + 1].ST.S) - static_cast<int>(tw * v[i].ST.S));
				const int next_v = (PRIM->FST) ? (v[i + 1].V - v[i].V) >> 4 : std::floor(static_cast<int>(th * v[i + 1].ST.T) - static_cast<int>(th * v[i].ST.T));
				const int next_x = (v[i + 1].XYZ.X - v[i].XYZ.X) >> 4;
				const int next_y = (v[i + 1].XYZ.Y - v[i].XYZ.Y) >> 4;

				if (std::abs(draw_size.x - next_x) > 4 || std::abs(draw_size.y - next_y) > 4 || (draw_size.x == next_x && tex_size.x == next_u) || (draw_size.y == next_y && tex_size.y == next_v))
					break;

				if (next_u != first_u || next_v != first_v || next_x != first_x || next_y != first_y)
					break;

				if (i + 2 >= m_index->tail)
					return (is_target_src && src->m_from_target->m_downscaled) ? -1 : 2;
			}
		}
	}

	return 0;
}

ClearType GSRendererHW::IsConstantDirectWriteMemClear()
{
	const bool direct_draw = (m_vt.m_primclass == GS_SPRITE_CLASS) || (m_vt.m_primclass == GS_TRIANGLE_CLASS && (m_index->tail % 6) == 0 && TrianglesAreQuads());
	// Constant Direct Write without texture/test/blending (aka a GS mem clear)
	if (direct_draw && !PRIM->TME // Direct write
		&& !(m_draw_env->SCANMSK.MSK & 2) && !m_cached_ctx.TEST.ATE // no alpha test
		&& !m_cached_ctx.TEST.DATE // no destination alpha test
		&& (!m_cached_ctx.TEST.ZTE || m_cached_ctx.TEST.ZTST == ZTST_ALWAYS) // no depth test
		&& (m_vt.m_eq.rgba == 0xFFFF || m_vertex->next == 2) // constant color write
		&& (!PRIM->FGE || m_vt.m_min.p.w == 255.0f)) // No fog effect
	{
		if ((PRIM->ABE && !m_context->ALPHA.IsOpaque()) || (m_cached_ctx.FRAME.FBMSK & GSLocalMemory::m_psm[m_cached_ctx.FRAME.PSM].fmsk))
			return ClearWithDraw;

		return NormalClear;
	}
	return NotClear;
}

u32 GSRendererHW::GetConstantDirectWriteMemClearColor() const
{
	// Take the vertex colour, but check if the blending would make it black.
	const u32 vert_index = (m_vt.m_primclass == GS_TRIANGLE_CLASS) ? 2 : 1;
	u32 vert_color = m_vertex->buff[m_index->buff[vert_index]].RGBAQ.U32[0];
	if (PRIM->ABE && m_context->ALPHA.IsBlack())
		vert_color &= 0xFF000000u;

	// 24-bit format? Otherwise, FBA sets the high bit in alpha.
	const u32 cfmt = GSLocalMemory::m_psm[m_cached_ctx.FRAME.PSM].fmt;
	if (cfmt == 1)
		vert_color &= 0xFFFFFFu;
	else
		vert_color |= m_context->FBA.FBA << 31;

	// Apply mask for 16-bit formats.
	if (cfmt == 2)
		vert_color &= 0x80F8F8F8u;

	return vert_color;
}

u32 GSRendererHW::GetConstantDirectWriteMemClearDepth() const
{
	const u32 max_z = (0xFFFFFFFF >> (GSLocalMemory::m_psm[m_cached_ctx.ZBUF.PSM].fmt * 8));
	return std::min(m_vertex->buff[1].XYZ.Z, max_z);
}

bool GSRendererHW::IsReallyDithered() const
{
	// Must have dither on, not disabled in config, and using 16-bit.
	const GSDrawingEnvironment* env = m_draw_env;
	if (!env->DTHE.DTHE || GSConfig.Dithering == 0 || GSLocalMemory::m_psm[m_cached_ctx.FRAME.PSM].fmt != 2)
		return false;

	// Dithering is still on, but if the matrix is all-zero, it has no effect.
	if ((env->DIMX.U64 & UINT64_C(0x7777777777777777)) == 0)
		return false;

	return true;
}

void GSRendererHW::ReplaceVerticesWithSprite(const GSVector4i& unscaled_rect, const GSVector4i& unscaled_uv_rect,
	const GSVector2i& unscaled_size, const GSVector4i& scissor)
{
	const GSVector4i fpr = unscaled_rect.sll32<4>();
	const GSVector4i fpuv = unscaled_uv_rect.sll32<4>();
	GSVertex* v = m_vertex->buff;

	v[0].XYZ.X = static_cast<u16>(m_context->XYOFFSET.OFX + fpr.x);
	v[0].XYZ.Y = static_cast<u16>(m_context->XYOFFSET.OFY + fpr.y);
	v[0].XYZ.Z = v[1].XYZ.Z;
	v[0].RGBAQ = v[1].RGBAQ;
	v[0].FOG = v[1].FOG;

	v[1].XYZ.X = static_cast<u16>(m_context->XYOFFSET.OFX + fpr.z);
	v[1].XYZ.Y = static_cast<u16>(m_context->XYOFFSET.OFY + fpr.w);

	if (PRIM->FST)
	{
		v[0].U = fpuv.x;
		v[0].V = fpuv.y;
		v[1].U = fpuv.z;
		v[1].V = fpuv.w;
	}
	else
	{
		const GSVector4 st = GSVector4(unscaled_uv_rect) / GSVector4(GSVector4i(unscaled_size).xyxy());
		GSVector4::storel(&v[0].ST.S, st);
		GSVector4::storeh(&v[1].ST.S, st);
	}

	// Fix up vertex trace.
	m_vt.m_min.p.x = unscaled_rect.x;
	m_vt.m_min.p.y = unscaled_rect.y;
	m_vt.m_min.p.z = v[0].XYZ.Z;
	m_vt.m_max.p.x = unscaled_rect.z;
	m_vt.m_max.p.y = unscaled_rect.w;
	m_vt.m_max.p.z = v[0].XYZ.Z;
	m_vt.m_min.t.x = unscaled_uv_rect.x;
	m_vt.m_min.t.y = unscaled_uv_rect.y;
	m_vt.m_max.t.x = unscaled_uv_rect.z;
	m_vt.m_max.t.y = unscaled_uv_rect.w;
	m_vt.m_min.c = GSVector4i(v[0].RGBAQ.U32[0]).u8to32();
	m_vt.m_max.c = m_vt.m_min.c;
	m_vt.m_eq.rgba = 0xFFFF;
	m_vt.m_eq.z = true;
	m_vt.m_eq.f = true;

	m_vertex->head = m_vertex->tail = m_vertex->next = 2;
	m_index->tail = 2;

	m_r = unscaled_rect;
	m_context->scissor.in = scissor;
	m_vt.m_primclass = GS_SPRITE_CLASS;

	m_drawlist.clear();
	m_prim_overlap = PRIM_OVERLAP_NO;
}

void GSRendererHW::ReplaceVerticesWithSprite(const GSVector4i& unscaled_rect, const GSVector2i& unscaled_size)
{
	ReplaceVerticesWithSprite(unscaled_rect, unscaled_rect, unscaled_size, unscaled_rect);
}

void GSRendererHW::OffsetDraw(s32 fbp_offset, s32 zbp_offset, s32 xoffset, s32 yoffset)
{
	GL_INS("HW: Offseting render target by %d pages [%x -> %x], Z by %d pages [%x -> %x]",
		fbp_offset, m_cached_ctx.FRAME.FBP << 5, zbp_offset, (m_cached_ctx.FRAME.FBP + fbp_offset) << 5);
	GL_INS("HW: Offseting vertices by [%d, %d]", xoffset, yoffset);

	m_cached_ctx.FRAME.FBP += fbp_offset;
	m_cached_ctx.ZBUF.ZBP += zbp_offset;

	const s32 fp_xoffset = xoffset << 4;
	const s32 fp_yoffset = yoffset << 4;

	GSVertexBuff& vtx_buff = *m_vertex;

	for (u32 i = 0; i < vtx_buff.next; i++)
	{
		vtx_buff.buff[i].XYZ.X += fp_xoffset;
		vtx_buff.buff[i].XYZ.Y += fp_yoffset;
	}

	m_vt.m_min.p.x += static_cast<float>(xoffset);
	m_vt.m_min.p.y += static_cast<float>(yoffset);
	m_vt.m_max.p.x += static_cast<float>(xoffset);
	m_vt.m_max.p.y += static_cast<float>(yoffset);

	m_r.x += xoffset;
	m_r.y += yoffset;
	m_r.z += xoffset;
	m_r.w += yoffset;
}

GSHWDrawConfig& GSRendererHW::BeginHLEHardwareDraw(
	GSTexture* rt, GSTexture* ds, float rt_scale, GSTexture* tex, float tex_scale, const GSVector4i& unscaled_rect)
{
	ResetStates();

	// Bit gross, but really no other way to ensure there's nothing of the last draw left over.
	GSHWDrawConfig& config = m_conf;
	std::memset(static_cast<void*>(&config.cb_vs), 0, sizeof(config.cb_vs));
	std::memset(static_cast<void*>(&config.cb_ps), 0, sizeof(config.cb_ps));

	// Reused between draws, since the draw config is shared, you can't have multiple draws in flight anyway.
	static GSVertex vertices[4];
	static constexpr u16 indices[6] = {0, 1, 2, 2, 1, 3};

#define V(i, x, y, u, v) \
	do \
	{ \
		vertices[i].XYZ.X = x; \
		vertices[i].XYZ.Y = y; \
		vertices[i].U = u; \
		vertices[i].V = v; \
	} while (0)

	const GSVector4i fp_rect = unscaled_rect.sll32<4>();
	V(0, fp_rect.x, fp_rect.y, fp_rect.x, fp_rect.y); // top-left
	V(1, fp_rect.z, fp_rect.y, fp_rect.z, fp_rect.y); // top-right
	V(2, fp_rect.x, fp_rect.w, fp_rect.x, fp_rect.w); // bottom-left
	V(3, fp_rect.z, fp_rect.w, fp_rect.z, fp_rect.w); // bottom-right

#undef V

	GSTexture* rt_or_ds = rt ? rt : ds;
	config.rt = rt;
	config.ds = ds;
	config.tex = tex;
	config.pal = nullptr;
	config.indices = indices;
	config.verts = vertices;
	config.nverts = static_cast<u32>(std::size(vertices));
	config.nindices = static_cast<u32>(std::size(indices));
	config.indices_per_prim = 3;
	config.drawlist = nullptr;
	config.scissor = rt_or_ds->GetRect();
	config.drawarea = config.scissor;
	config.topology = GSHWDrawConfig::Topology::Triangle;
	config.blend = GSHWDrawConfig::BlendState();
	config.depth = GSHWDrawConfig::DepthStencilSelector::NoDepth();
	config.colormask = GSHWDrawConfig::ColorMaskSelector();
	config.colormask.wrgba = 0xf;
	config.require_one_barrier = false;
	config.require_full_barrier = false;
	config.destination_alpha = GSHWDrawConfig::DestinationAlphaMode::Off;
	config.datm = SetDATM::DATM0;
	config.line_expand = false;
	config.alpha_second_pass.enable = false;
	config.vs.key = 0;
	config.vs.tme = tex != nullptr;
	config.vs.iip = true;
	config.vs.fst = true;
	config.ps.key_lo = 0;
	config.ps.key_hi = 0;
	config.ps.tfx = tex ? TFX_DECAL : TFX_NONE;
	config.ps.iip = true;
	config.ps.fst = true;

	if (tex)
	{
		const GSVector2i texsize = tex->GetSize();
		config.cb_ps.WH = GSVector4(static_cast<float>(texsize.x) / tex_scale,
			static_cast<float>(texsize.y) / tex_scale, static_cast<float>(texsize.x), static_cast<float>(texsize.y));
		config.cb_ps.STScale = GSVector2(1.0f);
		config.cb_vs.texture_scale = GSVector2((1.0f / 16.0f) / config.cb_ps.WH.x, (1.0f / 16.0f) / config.cb_ps.WH.y);
	}

	const GSVector2i rtsize = rt_or_ds->GetSize();
	config.cb_vs.vertex_scale = GSVector2(2.0f * rt_scale / (rtsize.x << 4), 2.0f * rt_scale / (rtsize.y << 4));
	config.cb_vs.vertex_offset = GSVector2(-1.0f / rtsize.x + 1.0f, -1.0f / rtsize.y + 1.0f);

	return config;
}

void GSRendererHW::EndHLEHardwareDraw(bool force_copy_on_hazard /* = false */)
{
	GSHWDrawConfig& config = m_conf;

	GL_PUSH("HW: HLE hardware draw in %d,%d => %d,%d", config.drawarea.left, config.drawarea.top, config.drawarea.right,
		config.drawarea.bottom);

	GSTexture* copy = nullptr;
	if (config.tex && (config.tex == config.rt || config.tex == config.ds))
	{
		const GSDevice::FeatureSupport features = g_gs_device->Features();

		if (!force_copy_on_hazard && config.tex == config.rt)
		{
			// Sample RT 1:1.
			config.tex = nullptr;
			config.ps.tex_is_fb = true;
			config.require_one_barrier = !features.framebuffer_fetch;
		}
		else if (!force_copy_on_hazard && config.tex == config.ds && !config.depth.zwe &&
				 features.test_and_sample_depth)
		{
			// Safe to read depth buffer.
		}
		else
		{
			// Have to copy texture. Assume the whole thing is read, in all the cases this is used, it is.
			GSTexture* src = (config.tex == config.rt) ? config.rt : config.ds;
#ifdef ORBIS_VULKAN
			// vk-285-39: a copy of the target's own kind, so GSDeviceVK::CopyRect makes the copy a convert
			// draw rather than the PS5 driver's CPU image copy.
			copy = g_gs_device->CreateCompatible(src, false, true);
#else
			copy = g_gs_device->CreateTexture(src->GetWidth(), src->GetHeight(), 1, src->GetFormat(), true);
#endif
			if (!copy)
			{
				Console.Error("HW: Texture allocation failure in EndHLEHardwareDraw()");
				return;
			}

			const GSVector4i copy_rect = config.drawarea.rintersect(src->GetRect());
			g_gs_device->CopyRect(src, copy, copy_rect - copy_rect.xyxy(), copy_rect.x, copy_rect.y);
			config.tex = copy;
		}
	}

	// Drop color1 if dual-source is not being used.
	config.ps.no_color = !config.rt;
	config.ps.no_color1 = !config.rt || !config.blend.enable ||
	                      (!GSDevice::IsDualSourceBlendFactor(config.blend.src_factor) &&
	                       !GSDevice::IsDualSourceBlendFactor(config.blend.dst_factor));

#if defined(PCSX2_PS4)
	if (m_forja_ab_capture) // 183 in the app: not for the joined draw
		m_forja_ab_bad[m_forja_ab_pass] = true;
	else
#endif
	g_gs_device->RenderHW(m_conf);

	if (copy)
		g_gs_device->Recycle(copy);
}

std::size_t GSRendererHW::ComputeDrawlistGetSize(float scale)
{
	if (m_drawlist.empty())
	{
		const bool save_bbox = !g_gs_device->Features().texture_barrier && g_gs_device->Features().multidraw_fb_copy;
		GetPrimitiveOverlapDrawlist(true, save_bbox, scale);
	}
	return m_drawlist.size();
}

bool GSRendererHW::IsCoverageAlphaSupported()
{
	return IsCoverageAlpha() && IsRTWritten() && g_gs_device->Features().aa1;
}

#if defined(PCSX2_PS4)
// ---------------------------------------------------------------------------------------------------------------------------------
// 183 in the app, "A/B en un dibujo" (GSState::ForjaAbFlush). Each slot's draw is prepared by the usual Draw() with RenderHW kept
// here instead; when the two configurations are the same but for the texture, ForjaAbSubmit sends one draw with both textures, the
// vertices each pass prepared, and the indices in the order the game sent them. Any difference: the pieces are drawn one by one.
u32 g_forja_ab_diff_offset[8] = {}; // where the first differing byte was, the first few times (the meter writes them)
u32 g_forja_ab_diff_n = 0;
// 187 in the app: every differing byte of GSHWDrawConfig, counted (the 186's test: blend_multi_pass at 0xe5, the PS selector's
// byte 9 at 0xa1), and why each capture failed (the first condition that held).
u32 g_forja_ab_diff_bytes[1024] = {};
u32 g_forja_ab_conf_size = sizeof(GSHWDrawConfig);
u64 g_forja_ab_capfail[16] = {};
// 188: why ForjaAbSubmit refused (1 LOD both ways, 2 filters, 3 configuration bytes, 4 too many vertices, 5-6 index counts).
u64 g_forja_ab_submit_why[8] = {};
extern std::atomic<int> g_forja_gs_ab; // pcsx2/GS/GSState.cpp

void GSRendererHW::ForjaAbCaptureBegin(u32 pass)
{
	// 187: a pass Draw() left out (13) or sent elsewhere (14) is counted in ForjaAbCaptureEnd.
	m_forja_ab_capture = true;
	m_forja_ab_pass = pass;
	m_forja_ab_got[pass] = 0;
	m_forja_ab_bad[pass] = false;
}

bool GSRendererHW::ForjaAbCaptureEnd(u32 pass)
{
	m_forja_ab_capture = false;
	if (m_forja_ab_got[pass] == 0)
		g_forja_ab_capfail[m_forja_ab_bad[pass] ? 14 : 13]++;
	return m_forja_ab_got[pass] == 1 && !m_forja_ab_bad[pass];
}

void GSRendererHW::ForjaAbCaptureNow()
{
	const u32 p = m_forja_ab_pass;
	if (m_forja_funde_on) // 579 in the app
		return ForjaFundeCapture();
	// The first condition that holds (187: counted, 0 a second capture in the same pass ... 13 the destination alpha test).
	// Reading the render target (blending by hand, a barrier) or the destination alpha test: each small draw saw the ones before it,
	// and one draw of overlapping triangles wouldn't. Those go piece by piece.
	int why = -1;
	if (m_forja_ab_got[p]++ != 0) why = 0;
	else if (g_gs_device->IsDSInRTActive()) why = 1;
	else if (m_conf.vs.expand != GSHWDrawConfig::VSExpand::None) why = 2;
	else if (m_conf.topology != GSHWDrawConfig::Topology::Triangle || m_conf.indices_per_prim != 3) why = 3;
	// 188: the second alpha pass (AFAIL FB_ONLY: colour first, then Z) joins in mode 3. PCSX2 already draws all of one draw's
	// triangles in the first pass before the second; joined, that reaches over more triangles that overlap (an approximation).
	else if (m_conf.alpha_second_pass.enable && g_forja_gs_ab.load(std::memory_order_relaxed) < 3) why = 4;
	else if (m_conf.blend_multi_pass.enable) why = 5;
	else if (m_conf.require_full_barrier) why = 6;
	else if (m_conf.drawlist) why = 7;
	else if (!m_conf.tex) why = 8;
	else if (m_conf.ps.ab || m_conf.vs.ab) why = 9;
	else if (m_conf.require_one_barrier) why = 10;
	else if (m_conf.IsFeedbackLoopRT(m_conf.ps)) why = 11;
	else if (m_conf.destination_alpha != GSHWDrawConfig::DestinationAlphaMode::Off) why = 12;
	if (why >= 0)
	{
		g_forja_ab_capfail[why]++;
		m_forja_ab_bad[p] = true;
		return;
	}
	std::memcpy(static_cast<void*>(&m_forja_ab_conf[p]), static_cast<const void*>(&m_conf), sizeof(GSHWDrawConfig)); // 188: padding too
	m_forja_ab_v[p].assign(m_conf.verts, m_conf.verts + m_conf.nverts);
	m_forja_ab_i[p].assign(m_conf.indices, m_conf.indices + m_conf.nindices);
}

bool GSRendererHW::ForjaAbSubmit(const ForjaAbSeg* segs, u32 nsegs, u32 total)
{
	GSHWDrawConfig& a = m_forja_ab_conf[0];
	const GSHWDrawConfig& b = m_forja_ab_conf[1];
	auto note = [this](u32 offset, int why) {
		m_forja_ab_submit_why = why;
		g_forja_ab_submit_why[why]++;
		if (g_forja_ab_diff_n < 8)
			g_forja_ab_diff_offset[g_forja_ab_diff_n++] = offset;
		return false;
	};
	// Level of detail: one texture may have mipmaps and the other not. The shader then takes the one with them, and the other
	// samples its only level (its LOD parameters zero when the LOD is computed by hand).
	// 189: automatic LOD on a texture clamped to its base level (lodclamp: no mipmaps given or made) samples level 0 with the
	// magnification filter, as textureLod(..., 0) does: no LOD at all. PCSX2 asks for it on every triangle draw without manual
	// trilinear (for anisotropic filtering), so the texture without mipmaps had it (the 188's test: "LOD both ways" 148,358 times).
	const bool lod_a = a.ps.manual_lod || (a.ps.automatic_lod && !a.sampler.lodclamp);
	const bool lod_b = b.ps.manual_lod || (b.ps.automatic_lod && !b.sampler.lodclamp);
	GSHWDrawConfig::PSSelector ps = a.ps;
	bool zero_lod[2] = {false, false};
	if (a.ps.automatic_lod != b.ps.automatic_lod || a.ps.manual_lod != b.ps.manual_lod)
	{
		if (lod_a && lod_b)
			return note(0xFFFF0001u, 1);
		const GSHWDrawConfig& with = lod_a ? a : b;
		const GSHWDrawConfig& without = lod_a ? b : a;
		ps.automatic_lod = with.ps.automatic_lod;
		ps.manual_lod = with.ps.manual_lod;
		if (ps.automatic_lod && !without.sampler.lodclamp && without.sampler.IsMinFilterLinear() != without.sampler.IsMagFilterLinear())
			return note(0xFFFF0002u, 2);
		zero_lod[lod_a ? 1 : 0] = ps.manual_lod;
	}
	// Everything else must be the same.
	GSHWDrawConfig bn;
	std::memcpy(static_cast<void*>(&bn), static_cast<const void*>(&b), sizeof(GSHWDrawConfig)); // 188: padding too
	bn.tex = a.tex;
	bn.pal = a.pal;
	bn.sampler = a.sampler;
	bn.verts = a.verts;
	bn.indices = a.indices;
	bn.nverts = a.nverts;
	bn.nindices = a.nindices;
	bn.drawarea = a.drawarea;
	bn.scissor = a.scissor;
	bn.samplearea = a.samplearea;
	bn.ps.automatic_lod = a.ps.automatic_lod;
	bn.ps.manual_lod = a.ps.manual_lod;
	// 186: fog in one slot only (Shadow: A without, B with). The shader then fogs only the slot that has it (AbFog); the fog colour
	// comes from the one with fog (the other pass may have left an old one).
	bn.ps.fog = a.ps.fog;
	// 188: flat or smooth shading (PCSX2 draws flat when all the colours are equal; with IIP in both slots, smooth is the same), and
	// the second alpha pass's selector the same way as the first's.
	if (m_forja_ab_both_iip)
	{
		bn.vs.iip = a.vs.iip;
		bn.ps.iip = a.ps.iip;
		bn.alpha_second_pass.ps.iip = a.alpha_second_pass.ps.iip;
	}
	bn.alpha_second_pass.ps.fog = a.alpha_second_pass.ps.fog;
	bn.alpha_second_pass.ps.automatic_lod = a.alpha_second_pass.ps.automatic_lod;
	bn.alpha_second_pass.ps.manual_lod = a.alpha_second_pass.ps.manual_lod;
	if (a.ps.fog != b.ps.fog)
		bn.cb_ps.FogColor_AREF = a.cb_ps.FogColor_AREF.blend32<8>(b.cb_ps.FogColor_AREF);
	bn.cb_vs.texture_scale = a.cb_vs.texture_scale;
	bn.cb_vs.texture_offset = a.cb_vs.texture_offset;
	bn.cb_ps.WH = a.cb_ps.WH;
	bn.cb_ps.HalfTexel = a.cb_ps.HalfTexel;
	bn.cb_ps.MinMax = a.cb_ps.MinMax;
	bn.cb_ps.LODParams = a.cb_ps.LODParams;
	bn.cb_ps.STRange = a.cb_ps.STRange;
	bn.cb_ps.STScale = a.cb_ps.STScale;
	bn.cb_ps.TCOffsetHack = a.cb_ps.TCOffsetHack;
	// 187: the second multi-pass blend only counts when it's on (its other bits followed each texture's alpha in the 186's test).
	if (!a.blend_multi_pass.enable && !b.blend_multi_pass.enable)
		bn.blend_multi_pass = a.blend_multi_pass;
	const u8* pa = reinterpret_cast<const u8*>(&a);
	const u8* pb = reinterpret_cast<const u8*>(&bn);
	u32 first = ~0u;
	const bool same = std::memcmp(pa, pb, sizeof(GSHWDrawConfig)) == 0; // 340: byte by byte only when there is something to count
	for (u32 k = 0; !same && k < sizeof(GSHWDrawConfig); k++)
	{
		if (pa[k] != pb[k])
		{
			if (first == ~0u)
				first = k;
			if (k < 1024)
				g_forja_ab_diff_bytes[k]++;
		}
	}
	if (first != ~0u)
		return note(first, 3);
	const u32 na = a.nverts, nb = b.nverts;
	if (na + nb > 65535)
		return note(0xFFFF0003u, 4);
	// The vertices: slot A's prepared copy, then slot B's; the indices in the order of the segments.
	m_forja_ab_jv.resize(na + nb);
	std::copy(m_forja_ab_v[0].begin(), m_forja_ab_v[0].end(), m_forja_ab_jv.begin());
	std::copy(m_forja_ab_v[1].begin(), m_forja_ab_v[1].end(), m_forja_ab_jv.begin() + na);
	m_forja_ab_ji.resize(total);
	u32 cur[2] = {0, 0};
	u32 out = 0;
	for (u32 k = 0; k < nsegs; k++)
	{
		const u32 len = ((k + 1 < nsegs) ? segs[k + 1].start : total) - segs[k].start;
		const u32 s = segs[k].slot;
		const u16 base = s ? static_cast<u16>(na) : 0;
		if (cur[s] + len > m_forja_ab_i[s].size() || out + len > total)
			return note(0xFFFF0004u, 5);
		for (u32 j = 0; j < len; j++)
			m_forja_ab_ji[out++] = static_cast<u16>(m_forja_ab_i[s][cur[s]++] + base);
	}
	if (out != total || cur[0] != m_forja_ab_i[0].size() || cur[1] != m_forja_ab_i[1].size())
		return note(0xFFFF0005u, 6);

	GSHWDrawConfig c;
	std::memcpy(static_cast<void*>(&c), static_cast<const void*>(&a), sizeof(GSHWDrawConfig));
	c.ps = ps;
	c.ps.ab = 1;
	c.ps.fog = a.ps.fog || b.ps.fog;
	if (m_forja_ab_both_iip) // 188
	{
		c.vs.iip = a.vs.iip || b.vs.iip;
		c.ps.iip = a.ps.iip || b.ps.iip;
	}
	if (c.alpha_second_pass.enable) // 188: the second alpha pass draws the same triangles: the same choices
	{
		GSHWDrawConfig::PSSelector& p2 = c.alpha_second_pass.ps;
		p2.ab = 1;
		p2.fog = a.alpha_second_pass.ps.fog || b.alpha_second_pass.ps.fog;
		p2.automatic_lod = ps.automatic_lod;
		p2.manual_lod = ps.manual_lod;
		if (m_forja_ab_both_iip)
			p2.iip = a.alpha_second_pass.ps.iip || b.alpha_second_pass.ps.iip;
	}
	c.cb_ps.AbFog = static_cast<float>((a.ps.fog ? 1 : 0) | (b.ps.fog ? 2 : 0));
	if (!a.ps.fog && b.ps.fog)
		c.cb_ps.FogColor_AREF = b.cb_ps.FogColor_AREF.blend32<8>(a.cb_ps.FogColor_AREF); // B's colour, A's AREF
	c.vs.ab = 1;
	c.tex2 = b.tex;
	c.pal2 = b.pal;
	c.sampler2 = b.sampler;
	c.cb_vs.texture_scale2 = b.cb_vs.texture_scale;
	c.cb_vs.texture_offset2 = b.cb_vs.texture_offset;
	c.cb_ps.WH2 = b.cb_ps.WH;
	c.cb_ps.HalfTexel2 = b.cb_ps.HalfTexel;
	c.cb_ps.MinMax2 = b.cb_ps.MinMax;
	c.cb_ps.LODParams2 = zero_lod[1] ? GSVector4::zero() : b.cb_ps.LODParams;
	c.cb_ps.STRange2 = b.cb_ps.STRange;
	c.cb_ps.STScale2 = b.cb_ps.STScale;
	c.cb_ps.TCOffsetHack2 = b.cb_ps.TCOffsetHack;
	if (zero_lod[0])
		c.cb_ps.LODParams = GSVector4::zero();
	c.verts = m_forja_ab_jv.data();
	c.nverts = na + nb;
	c.indices = m_forja_ab_ji.data();
	c.nindices = total;
	c.drawarea = a.drawarea.runion(b.drawarea);
	c.scissor = a.scissor.runion(b.scissor);
	m_forja_ab_submit_why = 0;
	g_gs_device->RenderHW(c);
	return true;
}

// ---------------------------------------------------------------------------------------------------------------------------------
// 579 in the app, "Material y luz en un dibujo" ([Forja] GSFunde): the renderer's part (GSState::ForjaAbFlush has the run's).
bool GSRendererHW::ForjaFundeCan()
{
	const int mode = g_forja_gs_rep_mode.load(std::memory_order_relaxed);
	return (mode == 2 || (mode == 3 && g_forja_gs_rep_side.load(std::memory_order_relaxed) != 0)) && !g_forja_rep_off && !OrbisDecalAsModulate() &&
		   g_gs_device->ForjaCanFunde();
}

void GSRendererHW::ForjaFundeBegin(u32 pass, bool light)
{
	ForjaAbCaptureBegin(pass);
	m_forja_funde_on = true;
	m_forja_funde_light = light;
	if (pass == 1 && !light && m_forja_funde_side[0].slot) // the whole way can put another draw in that place
		ForjaFundeWhole(0);
	m_forja_funde_side[pass].slot = nullptr;
	m_forja_ab_no_overlap = true; // nothing here asks how the triangles lie, and looking for it costs
}

// 0: ready. 1: nothing came (the light way needs the whole one, or the draw was left out). 2: it can't be one of these.
int GSRendererHW::ForjaFundeEnd(u32 pass)
{
	m_forja_ab_capture = m_forja_funde_on = m_forja_funde_light = m_forja_ab_no_overlap = false;
	return m_forja_ab_bad[pass] || m_forja_ab_got[pass] > 1 ? 2 : m_forja_ab_got[pass] == 0 ? 1 : 0;
}

// The light preparation without FlushPrimDraw's and Draw's beginnings, which are most of it: they set timers, look for other cases and take the vertex
// trace apart. Here, what of them a kept draw needs, in their order. Whatever it doesn't find leaves nothing: the whole way comes next. False when
// something looks at every draw (a filter, a rule, a dump, the meter): as any of them.
bool GSRendererHW::ForjaFundeLook()
{
	if (g_forja_gs_ab_light.load(std::memory_order_relaxed) == 0 || g_forja_gs_filter_count.load(std::memory_order_relaxed) != 0 ||
		g_forja_gs_rule_count.load(std::memory_order_relaxed) != 0 || ForjaGsTime::st.on || ForjaParejo::On() || !m_forja_trace ||
		(m_context->TEST.ZTE && m_context->TEST.ZTST == ZTST_NEVER) || GSConfig.ShouldDump(s_n, g_perfmon.GetFrame()))
		return false;
	m_env.CTXT[PRIM->CTXT].UpdateScissor();
	if ((g_forja_gs_skip_tracking || g_forja_rep_brief.load(std::memory_order_relaxed) == 0) && ForjaLeaveOutEarly()) // 592: without rules (above), only Saltar cuadros can
	{
		g_forja_early_left_out++;
		return true;
	}
	if (!ForjaTraceTake() || m_vt.m_eq.z) // (one Z: its coordinates are rounded in place, and these are the packet's)
		return true;
	m_quad_check_valid = false;
	m_quad_check_valid_shuffle = false;
	m_drawlist.clear();
	m_drawlist_bbox.clear();
	g_forja_gs_draws_total.store(g_forja_gs_draws_total.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
	const GSDrawingContext* const context = m_context;
	m_cached_ctx.TEX0 = context->TEX0;
	m_cached_ctx.TEXA = m_draw_env->TEXA;
	m_cached_ctx.CLAMP = context->CLAMP;
	m_cached_ctx.TEST = context->TEST;
	m_cached_ctx.FRAME = context->FRAME;
	m_cached_ctx.ZBUF = context->ZBUF;
	if (!IsBadFrame())
		ForjaRepBegin();
	return true;
}

void GSRendererHW::ForjaFundeCapture()
{
	const u32 p = m_forja_ab_pass;
	int why = -1;
	if (m_forja_ab_got[p]++ != 0) why = 0;
	else if (g_gs_device->IsDSInRTActive()) why = 2;
	else if (m_conf.vs.expand != GSHWDrawConfig::VSExpand::None || m_conf.topology != GSHWDrawConfig::Topology::Triangle || m_conf.line_expand) why = 3;
	else if (!m_conf.rt || !m_conf.ds || !m_conf.tex) why = 4;
	else if (m_conf.colclip_mode != GSHWDrawConfig::ColClipMode::NoModify) why = 5;
	else if (m_conf.destination_alpha != GSHWDrawConfig::DestinationAlphaMode::Off) why = 6;
	else if (m_vt.m_eq.z) why = 7; // the vertices are changed on the way: here and in the next one
	else if (m_vt.m_accurate_stq && m_vt.m_eq.stq) why = 8;
	if (why >= 0)
	{
		g_forja_funde_why[8 + why]++;
		m_forja_ab_bad[p] = true;
		return;
	}
	m_forja_funde_alpha[p] = GetAlphaMinMax();
	m_forja_funde_lod[p] = m_vt.m_lod;
	if (ForjaFundeSide& side = m_forja_funde_side[p]; side.slot) // ForjaRepFast left there where the rest is
	{
		side.rt = m_conf.rt;
		side.ds = m_conf.ds;
		side.tex = m_conf.tex;
		side.pal = m_conf.pal;
		side.scissor = m_conf.scissor;
		side.area = m_conf.drawarea;
		return;
	}
	GSHWDrawConfig& to = m_forja_ab_conf[p];
	const char* const conf = reinterpret_cast<const char*>(&m_conf);
	const size_t from = reinterpret_cast<const char*>(&m_conf.rt) - conf;
	const size_t end = reinterpret_cast<const char*>(&m_conf.colclip_mode) - conf;
	std::memcpy(reinterpret_cast<char*>(&to) + from, conf + from, end - from);
	to.colclip_mode = GSHWDrawConfig::ColClipMode::NoModify;
}

// A pass prepared the short way, as the whole one would have left it.
void GSRendererHW::ForjaFundeWhole(u32 pass)
{
	ForjaFundeSide& side = m_forja_funde_side[pass];
	const ForjaRepSlot& s = *side.slot;
	GSHWDrawConfig& to = m_forja_ab_conf[pass];
	std::memcpy(reinterpret_cast<char*>(&to) + ForjaKeptConf::kFrom, m_forja_rep_table->confs.At(s.conf).conf, ForjaKeptConf::kBytes);
	std::memcpy(static_cast<void*>(&to.cb_vs), &m_forja_rep_table->vs.At(s.vs).cb, sizeof(to.cb_vs));
	std::memcpy(static_cast<void*>(&to.cb_ps), &m_forja_rep_table->ps.At(s.ps).cb, sizeof(to.cb_ps));
	if (s.own_level)
		to.cb_ps.LODParams.w = static_cast<float>(side.level);
	to.rt = side.rt;
	to.ds = side.ds;
	to.tex = side.tex;
	to.pal = side.pal;
	to.tex2 = to.pal2 = nullptr;
	to.verts = nullptr;
	to.indices = nullptr;
	to.nverts = to.nindices = 0;
	to.indices_per_prim = 3;
	to.drawlist = nullptr;
	to.drawlist_bbox = nullptr;
	to.scissor = side.scissor;
	to.drawarea = side.area;
	to.samplearea = GSVector4i::zero();
	to.colclip_mode = GSHWDrawConfig::ColClipMode::NoModify;
	side.slot = nullptr;
}

// What of a pass's selector says how its colour comes out, with the names of its blend (ForjaFunde::Classify's equation: 0 its own colour, 1 the
// target's, 2 nothing). False when there's anything else in it: a target read as a texture, a shuffle, 16 bits, dithering, a mask by bits...
static bool ForjaFundeSelector(const GSHWDrawConfig::PSSelector& ps, const GIFRegPRIM& prim, const GIFRegALPHA& alpha, bool covers,
	GSHWDrawConfig::PSSelector& out)
{
	GSHWDrawConfig::PSSelector rest = ps;
	out = {};
#define FORJA_TAKE(field) \
	out.field = ps.field; \
	rest.field = 0
	FORJA_TAKE(aem_fmt);
	FORJA_TAKE(pal_fmt);
	FORJA_TAKE(aem);
	FORJA_TAKE(fog);
	FORJA_TAKE(iip);
	FORJA_TAKE(tfx);
	FORJA_TAKE(tcc);
	FORJA_TAKE(wms);
	FORJA_TAKE(wmt);
	FORJA_TAKE(adjs);
	FORJA_TAKE(adjt);
	FORJA_TAKE(ltf);
	FORJA_TAKE(tcoffsethack);
	FORJA_TAKE(automatic_lod);
	FORJA_TAKE(manual_lod);
	FORJA_TAKE(region_rect);
	FORJA_TAKE(sw_aniso);
#undef FORJA_TAKE
	// What the registers say again, and what both passes share (ForjaFundeMake).
	if (rest.dst_fmt != 2)
		rest.dst_fmt = 0;
	rest.fba = rest.zclamp = rest.zfloor = rest.rta_correction = rest.point_sampler = 0;
	rest.atst = GSHWDrawConfig::PS_ATST::NONE;
	rest.afail = GSHWDrawConfig::PS_AFAIL::KEEP;
	rest.ztst = rest.blend_a = rest.blend_b = rest.blend_c = rest.blend_d = rest.blend_hw = rest.a_masked = rest.blend_mix = rest.round_inv = 0;
	rest.no_color1 = rest.abe = 0;
	const bool blends = prim.ABE && !covers;
	out.blend_a = blends ? alpha.A : 2;
	out.blend_b = blends ? alpha.B : 2;
	out.blend_c = blends ? alpha.C : 2;
	out.blend_d = blends ? alpha.D : 0;
	return rest.key_lo == 0 && rest.key_hi == 0 && ps.tfx != 4;
}

// Whether the first mipmap level of a slot's draws is the nearest one to its nearest vertex (Draw's cases).
static bool ForjaFundeNearestLevel(const GSDrawingContext& c)
{
	return c.TEX1.MXL != 0 && (c.TEX1.MMIN == 2 || c.TEX1.MMIN == 4) && c.TEX1.LCM == 0;
}

// What a pair is drawn with (kind), and whether its two passes can go one by one with the same (alone). lone: there are second passes without their
// first one, and those leave their own Z. Then the two preparations as one: the kept run, when both came the short way and were together before, or
// made of the two (ForjaFundeMakeWhole). Returns why it can't be, 0 when it can.
int GSRendererHW::ForjaFundeMake(u32 first, u32& kind, bool& alone, bool lone)
{
	using Funde = GSHWDrawConfig::Funde;
	const GIFRegPRIM &pa = m_forja_ab.prim[first], &pb = m_forja_ab.prim[first ^ 1];
	const GSDrawingContext &ca = m_forja_ab.env[first], &cb = m_forja_ab.env[first ^ 1];
	ForjaFunde::Blend xa, xb;
	if (!ForjaFunde::Classify(pa, ca, xa) || !ForjaFunde::Classify(pb, cb, xb))
		return 1;
	const GSVertexTrace::VertexAlpha &ra = m_forja_funde_alpha[first], &rb = m_forja_funde_alpha[first ^ 1];
	const bool covers = ForjaFunde::Covers(xa, ra.min, ra.max);
	if (ca.TEST.ZTST != ZTST_GEQUAL) // 589 in the app: all its triangles draw, one over another, so all of a piece's first pass goes before its second
		kind = Funde::None;
	else if (covers || !xa.ReadsTarget())
		kind = Funde::Opaque;
	else if (ForjaFunde::Ranges(xa, ra.min, ra.max, xb, rb.min, rb.max))
		kind = Funde::Blend;
	else
		kind = Funde::None;
	alone = ForjaFunde::Alone(xa, ra.min, ra.max) && ForjaFunde::Alone(xb, rb.min, rb.max);
	if ((kind == Funde::None || lone) && !alone)
		return 2;
	// The sampler has a near filter and a far one, and a pixel its own; but a draw with both, nearest near and linear far, takes the near one as linear.
	for (u32 s = 0; s < 2; s++)
	{
		const GIFRegTEX1& TEX1 = m_forja_ab.env[s].TEX1;
		if (TEX1.MXL != 0 && !TEX1.IsMagLinear() && TEX1.IsMinLinear() && m_forja_funde_lod[s].x <= 0.0f && m_forja_funde_lod[s].y > 0.0f)
			return 6;
	}

	m_forja_ab_pass = first; // ForjaFundeDraw's
	m_forja_funde_covers = covers;
	m_forja_funde_lone = lone;
	m_forja_funde_kept = nullptr;
	m_forja_funde_made = false;
	const ForjaFundeSide &a = m_forja_funde_side[first], &b = m_forja_funde_side[first ^ 1];
	if (!a.slot || !b.slot)
	{
		for (u32 p = 0; p < 2; p++)
		{
			if (m_forja_funde_side[p].slot)
				ForjaFundeWhole(p);
		}
		return ForjaFundeMakeWhole(first, covers, lone);
	}
	if (a.rt != b.rt || a.ds != b.ds || a.tex == a.rt || b.tex == a.rt || a.tex == a.ds || b.tex == a.ds)
		return 3;
	const auto two = [](u32 x, u32 y) { return static_cast<u64>(x) | (static_cast<u64>(y) << 32); };
	const u64 key[ForjaFundeKept::kKeys] = {
		two(a.made[0], b.made[0]), two(a.made[1], b.made[1]), two(a.made[2], b.made[2]),
		two((ca.ALPHA.U32[0] & 0xff) | (ca.ALPHA.FIX << 8) | ((cb.ALPHA.U32[0] & 0xff) << 16) | (cb.ALPHA.FIX << 24), cb.TEST.U32[0]),
		two(ca.FRAME.PSM | (cb.FRAME.PSM << 8), ca.FRAME.FBMSK),
		1u | (static_cast<u32>(pa.ABE) << 1) | (static_cast<u32>(pb.ABE) << 2) | (static_cast<u32>(covers) << 3) | (static_cast<u32>(lone) << 4) |
			(static_cast<u32>(cb.ZBUF.ZMSK) << 5)};
	u64 h = 0x2545f4914f6cdd1dull;
	for (const u64 k : key)
	{
		h = (h ^ k) * 0x9e3779b97f4a7c15ull;
		h ^= h >> 32;
	}
	ForjaRepTable& table = *m_forja_rep_table;
	const u32 set = static_cast<u32>(h) & (ForjaRepTable::kFundeSets - 1);
	for (u32 way = 0; way < 2; way++)
	{
		ForjaFundeKept& kept = table.funde[set][way];
		u64 diff = 0;
		for (u32 i = 0; i < ForjaFundeKept::kKeys; i++)
			diff |= kept.key[i] ^ key[i];
		if (diff == 0)
		{
			table.funde_last[set] = static_cast<u8>(way);
			m_forja_funde_kept = &kept;
			return 0;
		}
	}
	ForjaFundeWhole(0);
	ForjaFundeWhole(1);
	if (const int why = ForjaFundeMakeWhole(first, covers, lone))
		return why;
	table.funde_last[set] ^= 1;
	ForjaFundeKept& kept = table.funde[set][table.funde_last[set]];
	std::memcpy(kept.key, key, sizeof(key));
	kept.gen = 0;
	kept.vs_up.token = kept.ps_up.token = 0;
	kept.own_level[0] = a.own_level;
	kept.own_level[1] = b.own_level;
	std::memcpy(static_cast<void*>(&kept.cb_vs), &m_forja_ab_conf[first].cb_vs, sizeof(kept.cb_vs));
	std::memcpy(static_cast<void*>(&kept.cb_ps), &m_forja_ab_conf[first].cb_ps, sizeof(kept.cb_ps));
	m_forja_funde_kept = &kept;
	return 0;
}

// m_forja_ab_conf[first] gets what both preparations share and the other's texture, m_forja_funde each kind's selectors.
int GSRendererHW::ForjaFundeMakeWhole(u32 first, bool covers, bool lone)
{
	using Funde = GSHWDrawConfig::Funde;
	GSHWDrawConfig& a = m_forja_ab_conf[first];
	const GSHWDrawConfig& b = m_forja_ab_conf[first ^ 1];
	const GIFRegPRIM &pa = m_forja_ab.prim[first], &pb = m_forja_ab.prim[first ^ 1];
	const GSDrawingContext &ca = m_forja_ab.env[first], &cb = m_forja_ab.env[first ^ 1];
	if (a.ps.atst != GSHWDrawConfig::PS_ATST::NONE || a.alpha_second_pass.enable) // it can leave something out
		return 6;
	if (a.rt != b.rt || a.ds != b.ds || a.tex == a.rt || b.tex == a.rt || a.tex == a.ds || b.tex == a.ds)
		return 3;
	// What both share. (The second pass's Z mask, test and depth clamp don't count: a pixel of it has its first one's very Z.)
	const u32 mask = ca.FRAME.FBMSK | (GSLocalMemory::m_psm[ca.FRAME.PSM].trbpp == 24 ? 0xff000000u : 0u);
	const bool alpha_written = (mask >> 24) == 0;
	if ((mask & 0xffffffu) != 0 || (!alpha_written && (mask >> 24) != 0xff) || a.colormask.wrgba != (alpha_written ? 0xfu : 0x7u) || !a.depth.zwe ||
		a.depth.date || a.ps.rta_correction != b.ps.rta_correction || a.ps.fba != b.ps.fba || a.vs.fst != b.vs.fst || !a.vs.tme || !b.vs.tme ||
		a.ps.fst || a.cb_vs.max_depth != 0xffffffffu)
		return 4;
	GSHWDrawConfig::PSSelector p1, p2;
	if (!ForjaFundeSelector(a.ps, pa, ca.ALPHA, covers, p1) || !ForjaFundeSelector(b.ps, pb, cb.ALPHA, false, p2))
		return 5;
	p1.fba = a.ps.fba;
	p1.zclamp = a.ps.zclamp;
	p1.zfloor = a.ps.zfloor;
	p1.rta_correction = a.ps.rta_correction;
	// The second pass's test.
	float aref = 0.0f;
	if (lone && !cb.ZBUF.ZMSK && (b.ps.atst != GSHWDrawConfig::PS_ATST::NONE || b.alpha_second_pass.enable || !b.depth.zwe))
		return 7; // which pixels leave their Z would be up to its alpha
	if (cb.TEST.ATE && cb.TEST.ATST != ATST_ALWAYS)
	{
		if (cb.TEST.ATST == ATST_NEVER)
			return 6;
		GSHWDrawConfig::PS_ATST atst = GSHWDrawConfig::PS_ATST::NONE;
		GetAlphaTestConfigPS(cb.TEST.ATST, cb.TEST.AREF, false, atst, aref);
		p2.atst = atst;
		p2.afail = static_cast<GSHWDrawConfig::PS_AFAIL>(cb.TEST.GetAFAIL(cb.FRAME.PSM));
	}

	// The constants: the first pass's, and the second's own in their places.
	const auto pick = [](const GSVector4& x, const GSVector4& y) { return x.max(y); };
	a.cb_ps.TA_MaxDepth_Af = pick(a.cb_ps.TA_MaxDepth_Af, b.cb_ps.TA_MaxDepth_Af).insert32<2, 2>(a.cb_ps.TA_MaxDepth_Af); // TA: the same, or not asked for
	a.cb_ps.TA_MaxDepth_Af.a = static_cast<float>(ca.ALPHA.FIX) / 128.0f;
	a.cb_ps.Af2 = static_cast<float>(cb.ALPHA.FIX) / 128.0f;
	a.cb_ps.FogColor_AREF.a = aref;
	a.cb_ps.DitherMatrix[0] = b.ps.fog ? b.cb_ps.FogColor_AREF : GSVector4::zero(); // (there is no dithering here: ForjaFundeSelector)
	a.cb_vs.texture_scale2 = b.cb_vs.texture_scale;
	a.cb_vs.texture_offset2 = b.cb_vs.texture_offset;
	a.cb_ps.WH2 = b.cb_ps.WH;
	a.cb_ps.HalfTexel2 = b.cb_ps.HalfTexel;
	a.cb_ps.MinMax2 = b.cb_ps.MinMax;
	a.cb_ps.LODParams2 = b.cb_ps.LODParams;
	// The nearest mipmap level: each piece brings its own first one (ForjaFundeLevels). What that doesn't settle is a filter done in the shader, which
	// goes by the size of the draw's first level. (Without it, as in the first version: the sixteenth of a level Draw rounds up, to all of them.)
	for (u32 p = 0; p < 2; p++)
	{
		const GSHWDrawConfig& c = p == 0 ? a : b;
		if (!c.ps.manual_lod || !ForjaFundeNearestLevel(p == 0 ? ca : cb))
			continue;
		if (g_forja_gs_funde_level.load(std::memory_order_relaxed) == 0)
			(p == 0 ? a.cb_ps.LODParams : a.cb_ps.LODParams2).x += 0.0625f;
		else if (c.ps.ltf)
			return 6;
	}
	a.cb_ps.STRange2 = b.cb_ps.STRange;
	a.cb_ps.STScale2 = b.cb_ps.STScale;
	a.cb_ps.TCOffsetHack2 = b.cb_ps.TCOffsetHack;
	a.tex2 = b.tex;
	a.pal2 = b.pal;
	a.sampler2 = b.sampler;
	a.drawarea = a.drawarea.runion(b.drawarea);
	a.scissor = a.scissor.runion(b.scissor);
	a.alpha_second_pass.enable = false;
	a.blend_multi_pass.enable = false;
	a.require_one_barrier = a.require_full_barrier = false;
	a.drawlist = nullptr;

	// Each kind's selectors. One pass alone has nothing of the other's in its own, but for what the vertex shader sends.
	Funde& u = m_forja_funde;
	GSHWDrawConfig::PSSelector only1, only2;
	only1.fba = p1.fba;
	only1.zclamp = p1.zclamp;
	only1.zfloor = p1.zfloor;
	only1.rta_correction = p1.rta_correction;
	only1.iip = p1.iip;
	only2.iip = p2.iip;
	const GSHWDrawConfig::BlendState dual(true, GSDevice::CONST_ONE, GSDevice::SRC1_COLOR, GSDevice::OP_ADD, GSDevice::CONST_ONE, GSDevice::SRC1_ALPHA, false, 0);
	for (u32 k = Funde::Opaque; k < Funde::KindCount; k++)
	{
		u.ps[k] = k == Funde::OnlyB ? only1 : p1;
		u.ps[k].funde = k;
		u.ps[k].no_color1 = k == Funde::Opaque;
		u.ps2[k] = k == Funde::OnlyA ? only2 : p2;
		u.blend[k] = k == Funde::Opaque ? GSHWDrawConfig::BlendState() : dual;
		u.depth[k] = a.depth;
	}
	u.depth[Funde::OnlyB].zwe = lone && !cb.ZBUF.ZMSK;
	u.depth[Funde::OnlyB].ztst = cb.TEST.ZTST;
	a.ps = u.ps[Funde::Opaque];
	a.blend = {};
	m_forja_funde_made = true;
	return 0;
}

// The nearest mipmap level: a draw takes none under the one of its nearest vertex, rounded a sixteenth up (Draw), so a small piece alone was mostly one
// level all of it. In a run the level goes by pixel from the first one of the whole run, and each piece brings its own as the least it can take.
// Null when they are all the run's.
const ForjaFunde::Levels* GSRendererHW::ForjaFundeLevels(const GSVertex* verts, const u16* indices, const ForjaFunde::Piece* pieces, u32 npieces)
{
	if (!m_mipmap || g_forja_gs_funde_level.load(std::memory_order_relaxed) == 0)
		return nullptr;
	bool any = false;
	for (u32 p = 0; p < 2; p++)
	{
		const u32 slot = m_forja_ab_pass ^ p;
		const GSVector2& run = m_forja_funde_lod[slot];
		const GIFRegTEX1& TEX1 = m_forja_ab.env[slot].TEX1;
		const u32 last = std::min<u32>(TEX1.MXL, 6);
		// (No piece can begin over the level of the run's farthest vertex.)
		if (!ForjaFundeNearestLevel(m_forja_ab.env[slot]) || !(run.y > 0.0f) || run.y + 0.0725f + 0.5f < ForjaFunde::FirstLevel(run.x, run.y, last) + 1.0f)
			continue;
		if (!any)
			m_forja_funde_level.assign(npieces, 0);
		any = true;
		const float K = static_cast<float>(TEX1.K) / 16, L = static_cast<float>(1 << TEX1.L);
		for (u32 k = 0; k < npieces; k++)
		{
			const ForjaFunde::Piece& piece = pieces[k];
			if (p == 1 && piece.b == ForjaFunde::kNoSecond)
				continue;
			// GSVertexTrace::Update's LOD, of the vertices the piece uses.
			__m128 least, most;
			if (const u32 seg = p == 0 ? piece.seg_a : piece.seg_b; seg != ForjaFunde::kNoSegment) // 588: the front has them
			{
				least = _mm_load_ss(&m_forja_ab.segs[seg].q_min);
				most = _mm_load_ss(&m_forja_ab.segs[seg].q_max);
			}
			else
			{
				const GSVertex* RESTRICT const v = verts + (p == 0 ? 0 : static_cast<s32>(piece.b - piece.a));
				const u16* RESTRICT const ix = indices + piece.index;
				least = most = _mm_load_ss(&v[ix[0]].RGBAQ.Q);
				for (u32 j = 1; j < piece.nindex; j++)
				{
					const __m128 q = _mm_load_ss(&v[ix[j]].RGBAQ.Q);
					least = _mm_min_ss(least, q);
					most = _mm_max_ss(most, q);
				}
			}
			GSVector2 lod;
			GSVector4::storel(&lod, GSVector4(_mm_unpacklo_ps(most, least)).log2(3).neg() * L + K);
			m_forja_funde_level[k] |= ForjaFunde::FirstLevel(std::min(lod.x, lod.y), std::max(lod.x, lod.y), last) << (p * 16);
		}
	}
	return any ? m_forja_funde_level.data() : nullptr;
}

void GSRendererHW::ForjaFundeDraw(const GSVertex* verts, const u16* indices, const ForjaFunde::Piece* pieces, u32 npieces,
	const ForjaFunde::Part* parts, u32 nparts, u32 nverts, u32 nindices)
{
	GSHWDrawConfig::Funde& u = m_forja_funde;
	u.verts = verts;
	u.indices = indices;
	u.pieces = pieces;
	u.parts = parts;
	u.npieces = npieces;
	u.nparts = nparts;
	u.nverts = nverts;
	u.nindices = nindices;
	u.levels = ForjaFundeLevels(verts, indices, pieces, npieces);
	const u32 first = m_forja_ab_pass;
	u.kept = m_forja_funde_kept;
	if (m_forja_funde_kept)
	{
		const ForjaFundeSide &a = m_forja_funde_side[first], &b = m_forja_funde_side[first ^ 1];
		if (g_gs_device->ForjaRenderFundeKept({m_forja_funde_kept, a.rt, a.ds, {a.tex, b.tex}, {a.pal, b.pal}, a.scissor.runion(b.scissor), {a.level, b.level}}, u))
			return;
		if (!m_forja_funde_made)
		{
			ForjaFundeWhole(0);
			ForjaFundeWhole(1);
			ForjaFundeMakeWhole(first, m_forja_funde_covers, m_forja_funde_lone); // (it could be, for these same parts)
		}
	}
	g_gs_device->ForjaRenderFunde(m_forja_ab_conf[first], u);
}

// ---------------------------------------------------------------------------------------------------------------------------------
// 322 in the app (test version), "Dibujo repetido" (pcsx2/ForjaGsRepeat.h). A whole-way draw is kept: its state (the key), m_cached_ctx
// before and after DrawPrims, and the Vulkan configuration (GSHWDrawConfig from the topology on, the constant buffers included: the
// draws that are kept or compared zero them first). A later draw with the same key is a hit. Mode 1 only compares: the first 4,096 hits,
// then 1 in 61, go the whole way and their result is compared byte by byte with the kept one. Modes 2/3 (side B) draw the hits the short
// way (ForjaRepFast), except the first 4,096 and then 1 in 251, which are compared; a difference turns the short way off for the session
// (it keeps measuring). Mode 3's side A is the normal way and nothing else. 340: and the first hit of each kept draw, always.
// 330: the 322 stepped aside for every draw of a game with a draw hack, CPU CLUT rendering or native scaling (all of Dragon Ball's);
// now each draw is asked whether the hack would do something with it (ForjaRepSpecial). The key only holds what the whole way really
// takes from the vertices, a palette loaded in between is fetched again instead of missing, and the short way leaves out the work whose
// answer can't have changed (sizes, valid areas, invalidations).
// 340: Dragon Ball draws A, B, A, B; other games (Shadow the Hedgehog: 21,000 draws a second, textures uploaded and thrown away all the
// time) repeat their draws from one frame to the next, with hundreds in between. So: 1,024 kept draws instead of 8 per context; the
// texture and the targets are found again for each draw, in the cheap way (GSTextureCache::ForjaRepFindSource and ForjaRepFindTarget), so
// nothing kept can point to something that is gone and a texture deleted or a target created drops nothing; the key has what the
// configuration depends on of those objects (their formats, sizes, scales and, when it counts, the alpha ranges) and not which ones they
// are: the same material with another texture of the same size is the same kept draw. A state is only kept the second time it is seen.
// Mipmaps (hash cache), the second alpha pass and a target with its alpha scaled can be kept too.
// And the 183's joined draws ("A/B en un dibujo"): each of the preparations of a joined draw is looked up as any other draw (the short way
// ends in ForjaAbCaptureNow instead of RenderHW), with their own compared ones; ForjaAbFlush also remembers each pair's alpha range, so it
// prepares two times instead of four.
std::atomic<int> g_forja_gs_rep_mode{0};
std::atomic<int> g_forja_gs_rep_side{0};
u64 g_forja_rep_n[ForjaGsRepeat::Count] = {};
u64 g_forja_rep_epoch_by[ForjaGsRepeat::BumpCount] = {};
u64 g_forja_rep_ticks[ForjaGsRepeat::kTicks] = {};
u64 g_forja_rep_ab_n[ForjaGsRepeat::Count] = {};
std::atomic<int> g_forja_rep_ahead{1}; // 579 in the app, "El que viene" (ForjaRepNext). 0: nothing is brought ahead
std::atomic<int> g_forja_rep_brief{1}; // 592 in the app, "Mirada corta" (ForjaRepBrief.inl). 0: every draw is looked up whole
std::atomic<int> g_forja_rep_palette{1}; // 688 in the app: whether a draw paints a palette is asked for each one. 0: by its registers, as before
std::atomic<int> g_forja_rep_nothing{1}; // 687 in the app: draws that end in nothing are known before working them out. 0: as before
static bool s_forja_rep_nothing_off = false; // ... one came out different: the same as below
std::atomic<int> g_forja_rep_bare{1}; // 686 in the app: triangles without a texture are kept too. 0: they go the whole way, as before
static bool s_forja_rep_bare_off = false; // ... one came out different: the same as below
std::atomic<int> g_forja_rep_reads{1}; // 685 in the app: draws whose shader reads the target are kept too. 0: they go the whole way, as before
static bool s_forja_rep_reads_off = false; // ... one came out different: those go the whole way for the rest of the session, the others stay
std::atomic<int> g_forja_draw_again{1}; // 592 in the app: GSRendererHW::ForjaDrawAgain (with the one above); 0: every draw of its own from Draw's beginning
std::atomic<int> g_forja_rep_direct{1}; // 579 in the app, "Camino recto" (GSDeviceVK's ForjaDrawKept). 0: RenderHW, as before
u64 g_forja_rep_ab_not_kept[ForjaGsRepeat::kNotKeptCount] = {};
u64 g_forja_rep_not_kept[ForjaGsRepeat::kNotKeptCount] = {};
u64 g_forja_rep_not_kept_only[ForjaGsRepeat::kNotKeptCount] = {};
u32 g_forja_rep_diff_bytes[ForjaGsRepeat::kDiffSlots] = {};
s32 g_forja_rep_first_diff = -1;
u64 g_forja_rep_brief_miss[8] = {}; // 592: why a draw went to the long look (ForjaRepBriefTry)
bool g_forja_rep_off = false;
u32 g_forja_rep_kept_now = 0;

namespace
{
	// ForjaRepNow::key's words: the registers first.
	enum ForjaRepKeyWord : int
	{
		KeyTex0 = 0, // without the addresses and the palette's load (kForjaRepTex0Live): live
		KeyTex1,
		KeyClamp,
		KeyFrame,
		KeyDimx,
		KeyTestPrim,
		KeyAlphaMisc,
		KeyZbufTexa,
		KeyFog,
		KeyVtx, // what the vertices decide, the filter in the low half (ForjaRepVtxBit)
		KeyAlpha, // the alpha test's first answer, and the draw's and the target's alpha ranges when the configuration depends on them
		KeyLod, // the first mipmap level (the last one is only a constant: live), and whether the coordinates reach the edges when it counts
		KeyRegion, // the source's region
		KeyRtTex0,
		KeyDsTex0,
		KeyRtSizes,
		KeyScales,
		KeySrcSize, // and the target's offset (OffsetHack_modxy)
	};
	// KeyVtx's bits over the filter.
	enum ForjaRepVtxBit : int
	{
		RepEqZ = 32, // every Z the same
		RepDepthAlways, // IsDepthAlwaysPassing
		RepLargeZ, // a Z past the format's largest (DetermineVSConfig clamps it)
		RepFlat, // IsFlatShaded
		Rep128, // MODULATE with every colour 128 (EmulateTextureSampler makes it DECAL)
		RepRgb, // some colour that is not 0
		RepAlpha, // some alpha that is not 0 (EmulateBlending with HIGHLIGHT; with MODULATE, whether Draw needs the texture's alpha)
		RepNoOverlap, // the triangles don't overlap, only when the draw depends on it
		RepAlphaCfg, // the configuration depends on the alpha ranges (KeyAlpha)
		RepRtScaled, // the target's alpha is scaled (m_rt_alpha_scale)
		RepPalette, // the texture has a palette for the shader
		RepMip, // IsMipMapDraw
		RepDs, // there is a depth target
		RepSameDraw, // the target was already drawn in this draw: the joined draws' preparations and pieces share its number (s_n)
		RepFunde, // 579 in the app: a preparation of "Material y luz en un dibujo": how it blends isn't in what is kept
	};
	// TEX0's TBP0, CBP, CSA and CLD: which texture and which palette. The configuration only holds their textures' pointers, read again.
	constexpr u64 kForjaRepTex0Live = 0x3fffull | (0x3fffull << 37) | (0x1full << 56) | (7ull << 61);
	__fi u64 ForjaRepMix(u64 h, u64 k)
	{
		h = (h ^ k) * 0x9e3779b97f4a7c15ull;
		return h ^ (h >> 32);
	}
	__fi u64 ForjaRepPair(float a, float b)
	{
		return static_cast<u64>(std::bit_cast<u32>(a)) | (static_cast<u64>(std::bit_cast<u32>(b)) << 32);
	}
	__fi u64 ForjaRepPair(const GSVector2i& a)
	{
		return static_cast<u64>(static_cast<u16>(a.x)) | (static_cast<u64>(static_cast<u16>(a.y)) << 16);
	}
	// KeyAlpha's parts: the draw's alpha range (bits 0-19) and the target's (20-40).
	constexpr u64 kForjaRepDrawAlpha = (1ull << 20) - 1;
	constexpr u64 kForjaRepRtAlpha = ((1ull << 21) - 1) << 20;
	__fi u64 ForjaRepDrawAlpha(const GSVertexTrace::VertexAlpha& a)
	{
		return static_cast<u64>(a.min & 0x3ff) | (static_cast<u64>(a.max & 0x3ff) << 10);
	}
	__fi u64 ForjaRepRtAlpha(const GSTextureCache::Target* rt)
	{
		return (static_cast<u64>(rt->m_alpha_min & 0x3ff) << 20) | (static_cast<u64>(rt->m_alpha_max & 0x3ff) << 30) |
			(static_cast<u64>(rt->m_alpha_range) << 40);
	}
} // namespace

// The cases the short way never takes, from the registers alone: 0 none, otherwise the counter of which.
int GSRendererHW::ForjaRepSpecial()
{
	using namespace ForjaGsRepeat;
	const GSLocalMemory::psm_t& tex_psm = GSLocalMemory::m_psm[m_cached_ctx.TEX0.PSM];
	const bool bare = !PRIM->TME; // 686 in the app: TEX0 is whatever the last texture left
	if (m_cached_ctx.TEST.DATE)
		return SpecialDate;
	// 393: without antialiasing in hardware, AA1 with a blend is a plain draw that never counts as opaque (IsOpaque), and PRIM is in the key.
	// Without a blend its alpha is taken as 128 and Draw changes the alpha test: that one still goes the whole way.
	if (PRIM->AA1 && !(g_forja_gs_ab_mix.load(std::memory_order_relaxed) >= 2 && PRIM->ABE && !g_gs_device->Features().aa1))
		return SpecialAa1;
	if (GSLocalMemory::m_psm[m_cached_ctx.FRAME.PSM].bpp == 16)
		return SpecialFrame16;
	if (!bare && tex_psm.depth)
		return SpecialDepthTex;
	if (m_cached_ctx.FRAME.Block() == (bare ? m_cached_ctx.ZBUF.Block() : static_cast<u32>(m_cached_ctx.TEX0.TBP0))) // 686: or the depth goes through the colour
		return SpecialSameBase;
	// 445 in the app: some of the game database's settings kept every draw of a game out and only matter to a few of them. Asked draw by draw:
	// - Drawing on the CPU (cpuSpriteRenderBW, 318 editions): CanUseSwPrimRender only says yes to triangles from level 1 up, on a target as
	//   narrow as the setting says.
	const u32 sw_bw = static_cast<u32>(GSConfig.UserHacks_CPUSpriteRenderBW);
	const bool sw_draw = sw_bw != 0 && GSConfig.UserHacks_CPUSpriteRenderLevel > 0 && (m_cached_ctx.FRAME.FBW <= sw_bw || m_cached_ctx.FRAME.FBW == 32);
	// - The texture's size from its coordinates (estimateTextureRegion, 79): Draw only does it for 512x512 and up, without a region.
	const GIFRegCLAMP& clamp = m_cached_ctx.CLAMP;
	const bool sized_by_uv = GSConfig.UserHacks_EstimateTextureRegion && m_cached_ctx.TEX0.TW >= 9 && m_cached_ctx.TEX0.TH >= 9 &&
		clamp.WMS < CLAMP_REGION_CLAMP && clamp.WMT < CLAMP_REGION_CLAMP && (PRIM->FST || (clamp.WMS == CLAMP_CLAMP && clamp.WMT == CLAMP_CLAMP));
	if (m_skip != 0 || GSConfig.UserHacks_RewriteLargeST || sw_draw || sized_by_uv || GSConfig.ShouldDump(s_n, g_perfmon.GetFrame()) ||
		IsSplitClearActive() ||
		// - Textures and targets inside others (textureInsideRT, 593): a texture found in the cache is used whatever is around it, and
		//   ForjaRepWalkTargets gives no target when another of its type shares its memory. Mode 2 (merge, 14 editions) still stays out.
		GSConfig.UserHacks_TextureInsideRt >= GSTextureInRtMode::MergeTargets ||
		m_split_texture_shuffle_pages != 0 || g_gs_device->GetColorClipTexture() != nullptr ||
		m_conf.colclip_mode != GSHWDrawConfig::ColClipMode::NoModify || g_texture_cache->GetTemporaryZ() != nullptr)
		return SpecialOther;
	// The game's draw hack. Dragon Ball Z Budokai Tenkaichi's only acts on draws whose rectangle is exactly 16x16 or 64x64 at 0,0, and
	// Burnout's (445 in the app) on points and on strips of two triangles up to 64x64: ForjaRepTry asks once it has the rectangle. The next
	// four only act on points, on draws without a texture or on 16-bit targets, which never get here (445). Any other is not known here.
	if (m_oi && m_oi != &GSHwHack::OI_DBZBTGames && m_oi != &GSHwHack::OI_BurnoutGames && m_oi != &GSHwHack::OI_PointListPalette &&
		(bare || (m_oi != &GSHwHack::OI_ArTonelico2 && m_oi != &GSHwHack::OI_RozenMaidenGebetGarden && m_oi != &GSHwHack::OI_SonicUnleashed)))
		return SpecialOi;
	// PossibleCLUTDraw (CPU CLUT rendering 1) says no to a draw with an indexed texture or that writes Z.
	// 444 in the app: palettes from a target (gpuTargetCLUT, 98 editions: Need for Speed Most Wanted, the Burnouts...) no longer keep the
	// whole game out, 90 % of Most Wanted's draws (2026-12-23). Draw runs the same PossibleCLUTDraw with them, and a draw whose palette does
	// come from a target goes the whole way anyway: ForjaRepLook asks for it once the palette is read.
	// 445 in the app: CPU CLUT rendering 2 (Sonic Gems Collection) only says yes to points, lines and sprites.
	if ((GSConfig.UserHacks_CPUCLUTRender == 1 || GSConfig.UserHacks_GPUTargetCLUTMode != GSGPUTargetCLUTMode::Disabled) && !bare && tex_psm.pal == 0 &&
		g_forja_rep_palette.load(std::memory_order_relaxed) == 0) // 688: otherwise ForjaRepLook asks
	{
		const bool fb_only = m_cached_ctx.TEST.ATE && m_cached_ctx.TEST.GetAFAIL(m_cached_ctx.FRAME.PSM) == AFAIL_FB_ONLY &&
			m_cached_ctx.TEST.ATST == ATST_NEVER;
		if (m_cached_ctx.ZBUF.ZMSK || fb_only)
			return SpecialClut;
	}
	// Native scaling: at 1x its answer changes nothing but a one-page-wide target's TEX0. Above, it can only change the scale of an
	// 8-bit or smaller texture's draw (triangles) when the target is up to half the screen wide.
	// 717 in the app: nor the scale of a draw without a texture (IsScalingDraw: its coordinates are 0). They were kept out here, after paying for the
	// look, and with them all of 686: Need for Speed draws 8,900 a second like that.
	if (GSConfig.UserHacks_NativeScaling != GSNativeScaling::Off)
	{
		if (m_cached_ctx.FRAME.FBW <= 1)
			return SpecialScale;
		if (GetTextureScaleFactor() != 1.0f &&
			((!bare && tex_psm.trbpp > 8) || static_cast<int>(m_cached_ctx.FRAME.FBW * 64) <= (PCRTCDisplays.GetResolution().x >> 1)))
			return SpecialScale;
	}
	return 0;
}

// The key's words about the objects: what the configuration takes from them.
void GSRendererHW::ForjaRepObjects(u64* k, const GSTextureCache::Target* rt, const GSTextureCache::Target* ds,
	const GSTextureCache::Source* src) const
{
	k[KeyRegion] = src ? src->GetRegion().bits : 0;
	k[KeyRtTex0] = rt->m_TEX0.U64;
	k[KeyDsTex0] = ds ? ds->m_TEX0.U64 : 0;
	k[KeyRtSizes] = ForjaRepPair(rt->m_texture->GetSize()) | (ForjaRepPair(rt->m_unscaled_size) << 32);
	k[KeyScales] = ForjaRepPair(rt->GetScale(), src ? src->GetScale() : 0.0f);
	k[KeySrcSize] = (src ? ForjaRepPair(src->GetUnscaledSize()) : 0) | (static_cast<u64>(std::bit_cast<u32>(rt->OffsetHack_modxy)) << 32);
}

// Draw's validity part for a target, and whether it would leave it as it is (GSTextureCache::ForjaRepTarget has how it was left).
__fi bool GSRendererHW::ForjaRepValiditySame(const GSTextureCache::Target* t, const GSTextureCache::ForjaRepTarget& a, bool update) const
{
	const GSVector4i drawn = t->m_drawn_since_read;
	return t->m_valid.eq(a.valid) && t->m_end_block == a.end_block && t->m_TEX0.U64 == a.tex0 && t->m_unscaled_size == a.unscaled && !drawn.rempty() &&
		   drawn.rintersect(a.valid).eq(drawn) && (!update || drawn.rintersect(m_r).eq(m_r));
}

__noinline void GSRendererHW::ForjaRepValidity(GSTextureCache::Target* t, GSTextureCache::ForjaRepTarget& a, bool rt_way, bool update)
{
	const GSVector4i unscaled = t->GetUnscaledRect();
	t->ResizeValidity(rt_way ? t->m_valid.rintersect(unscaled) : unscaled);
	t->ResizeDrawn(rt_way ? t->m_drawn_since_read.rintersect(unscaled) : unscaled);
	t->UpdateValidity(m_r, update);
	t->UpdateDrawn(m_r, update);
	a.valid = t->m_valid.rintersect(unscaled).eq(t->m_valid) ? t->m_valid : GSVector4i::cxpr(-1);
	a.end_block = t->m_end_block;
	a.tex0 = t->m_TEX0.U64;
	a.unscaled = t->m_unscaled_size;
}

#include "GS/Renderers/HW/ForjaRepBrief.inl" // 592 in the app, "Mirada corta"

// A mipmapped draw's levels (Draw's code, from the SW renderer): the first and the last it reaches, the ones its texture is looked for with, and the
// first one's TEX0.
__noinline void GSRendererHW::ForjaRepLevels(GSVector2i& lod, GSVector2i& find, GIFRegTEX0& TEX0)
{
	const GSDrawingContext* const c = m_context;
	const int interpolation = (c->TEX1.MMIN & 1) + 1; // 1: round, 2: tri
	int lod_k = (c->TEX1.K + 8) >> 4;
	int lcm = c->TEX1.LCM;
	const int mxl = std::min<int>(static_cast<int>(c->TEX1.MXL), 6);
	if (static_cast<int>(m_vt.m_lod.x) >= mxl)
	{
		lod_k = mxl;
		lcm = 1;
	}
	if (PRIM->FST)
		lcm = 1;
	if (lcm == 1)
	{
		lod.x = std::max<int>(lod_k, 0);
		lod.y = lod.x;
	}
	else
	{
		if (interpolation == 2)
			lod.x = std::max<int>(static_cast<int>(floor(m_vt.m_lod.x)), 0);
		else if (ceil(m_vt.m_lod.x) < m_vt.m_lod.y)
			lod.x = std::max<int>(static_cast<int>(round(m_vt.m_lod.x + 0.0625 + 0.01)), 0);
		else
			lod.x = std::max<int>(static_cast<int>(round(m_vt.m_lod.x + 0.0625)), 0);
		lod.y = std::max<int>(static_cast<int>(ceil(m_vt.m_lod.y)), 0);
	}
	lod.x = std::min<int>(lod.x, mxl);
	lod.y = std::min<int>(lod.y, mxl);
	if (lod.x != 0)
		TEX0 = GetTex0Layer(lod.x);
	if (GSConfig.HWMipmap || GSConfig.TriFilter == TriFiltering::Forced)
		find = GSVector2i(lod.x, GSConfig.HWMipmap ? mxl : lod.x);
}

// 340: this draw's state, worked out as Draw does and in its order: the registers, the alpha test's first try, the texture and the
// targets it would find, and what it takes from the vertices. Leaves the key, or returns the counter of why it can't be followed. Moves
// m_cached_ctx and m_vt.m_alpha (ForjaRepTry puts them back). What it does to the cache is what Draw does next anyway: the palette read,
// the source to the front of its list, its palette and its missing pages.
int GSRendererHW::ForjaRepLook(ForjaRepNow& n, TextureMinMaxResult& tmm, bool& has_tmm)
{
	using namespace ForjaGsRepeat;
	const GSDrawingContext* c = m_context;
	const GSDrawingEnvironment* e = m_draw_env;
	const GSLocalMemory::psm_t& tex_psm = GSLocalMemory::m_psm[m_cached_ctx.TEX0.PSM];
	const bool abe = PRIM->ABE;
	const bool bare = n.bare = !PRIM->TME; // 686 in the app
	const bool mip_draw = !bare && IsMipMapDraw();
	const bool mip = m_mipmap && mip_draw;
	u64* const k = n.key;
	ForjaRepRegs(k, mip_draw);
	if (bare) // the texture's registers are whatever the last one left: nothing of the draw comes from them
	{
		k[KeyTex0] = k[KeyTex1] = k[KeyClamp] = 0;
		k[KeyZbufTexa] &= (1ull << 40) - 1;
	}
	u64 h = 0x2545f4914f6cdd1dull;
	for (u32 i = 0; i < kForjaRepRegKeys; i++)
		h = ForjaRepMix(h, k[i]);
	n.reg_hash = h;
	const u32 reg_tag = static_cast<u32>(h >> 32) | 1;
	auto& reg = m_forja_rep_table->regs[h & (std::size(m_forja_rep_table->regs) - 1)];
	const bool known = reg.tag == reg_tag; // these registers were drawn with before
	if (!known)
	{
		reg.tag = reg_tag;
		reg.slot = 0;
		reg.cold = 0;
		reg.from_target = 0;
	}
	else if (reg.cold >= 64 && (++reg.cold & 7) != 0) // 64 looks without a hit: 1 in 8 from then on, until there is one
		return Cold;

	// Draw's first part: the palette, the alpha test as a nop, what is written.
	if (!bare && tex_psm.pal > 0)
	{
		m_mem.m_clut.Read32(m_cached_ctx.TEX0, m_cached_ctx.TEXA);
		if (m_mem.m_clut.GetGPUTexture())
			return SpecialClut;
	}
	const u32 fm_was = m_cached_ctx.FRAME.FBMSK;
	const u32 zm_was = (m_cached_ctx.ZBUF.ZMSK || m_cached_ctx.TEST.ZTE == 0 ||
						   (m_cached_ctx.TEST.ATE && m_cached_ctx.TEST.ATST == ZTST_NEVER && m_cached_ctx.TEST.AFAIL != AFAIL_ZB_ONLY)) ?
		0xffffffffu : 0;
	u32 fm = fm_was, zm = zm_was;
	m_cached_ctx.TEST.ATE = !!m_cached_ctx.TEST.ATE && !GSRenderer::TryAlphaTest(fm, zm);
	m_cached_ctx.FRAME.FBMSK = fm;
	m_cached_ctx.ZBUF.ZMSK = zm != 0;
	if (!IsRTWritten())
		return SpecialNoColor;
	// 686 and 688 in the app: whether it paints a palette, asked as Draw does. As a draw without a texture that only looks at the registers and at the area,
	// and a "no" there is a "no" with one too (the texture only adds reasons for it); a "yes" goes the whole way. It was every draw with the depth masked
	// and a texture without a palette: 33,000 of Most Wanted's 119,000.
	n.by_area = false;
	if ((bare || tex_psm.pal == 0) && GSConfig.UserHacks_CPUCLUTRender != 2 &&
		(GSConfig.UserHacks_CPUCLUTRender == 1 || GSConfig.UserHacks_GPUTargetCLUTMode != GSGPUTargetCLUTMode::Disabled))
	{
		n.by_area = m_cached_ctx.ZBUF.ZMSK || c->TEST.ATE; // without them it is never one, wherever it is
		const bool process_texture = m_process_texture;
		m_process_texture = false;
		const bool palette = m_texture_shuffle || PossibleCLUTDraw() != CLUTDrawTestResult::NotCLUTDraw; // (Draw asks with the last draw's shuffle put away)
		m_process_texture = process_texture;
		if (palette)
			return SpecialClut;
	}
	n.depth_always = IsDepthAlwaysPassing();
	const bool no_ds = zm != 0 && n.depth_always;
	const GSVector4i zero = GSVector4i::zero();
	const u32 color_mask = static_cast<u32>((m_vt.m_max.c > zero).mask()); // 4 bits a channel
	const u32 tfx = bare ? static_cast<u32>(TFX_MODULATE) : static_cast<u32>(m_cached_ctx.TEX0.TFX);
	GSTextureCache::Source* src = nullptr;
	bool edges = false;
	n.lod = m_lod; // 686 in the app: Draw leaves it as it is without a texture
	bool req_color = false, req_alpha = false;
	if (!bare)
	{
		// Whether the texture is used at all, and which of its channels (LookupSource asks for them when it looks in the targets).
		{
			const u32 fm_mask = GSLocalMemory::m_psm[m_cached_ctx.FRAME.PSM].fmsk;
			const bool need_aem_color = tex_psm.trbpp <= 24 && tex_psm.pal == 0 && ((NeedsBlending() && c->ALPHA.C == 0) || IsDiscardingDstAlpha()) &&
				m_cached_ctx.TEXA.AEM;
			const bool function_color = tfx == TFX_DECAL || (color_mask & 0xfff) || (tfx > TFX_DECAL && (color_mask & 0xf000));
			const bool function_alpha = tfx != TFX_MODULATE || (color_mask & 0xf000);
			const bool color_used = (function_color && (!abe || (NeedsBlending() && IsUsingCsInBlend())) &&
										((m_cached_ctx.FRAME.FBMSK & (fm_mask & 0x00ffffff)) != (fm_mask & 0x00ffffff))) ||
				need_aem_color;
			const bool alpha_used = (c->TEX0.TCC && function_alpha) &&
				((NeedsBlending() && IsUsingAsInBlend()) || (m_cached_ctx.TEST.ATE && m_cached_ctx.TEST.ATST > ATST_ALWAYS) ||
					(m_cached_ctx.FRAME.FBMSK & (fm_mask & 0xff000000)) != (fm_mask & 0xff000000));
			const u32 channels = GSUtil::GetChannelMask(c->TEX0.PSM);
			req_color = (channels & 0x7) && color_used;
			req_alpha = (channels == 0x8 && (color_used || alpha_used)) || ((channels & 0x8) && alpha_used);
		}
		if ((NeedsBlending() && c->ALPHA.IsBlack() && !m_cached_ctx.TEX0.TCC) || (!req_color && !req_alpha))
		{
			// 687 in the app: Draw goes on without it then. Not with mipmaps (their levels are worked out before), nor in a joined draw.
			if (req_color || req_alpha || mip || m_forja_ab_capture || m_forja_ab.used || m_forja_funde_light || m_forja_funde_on || s_forja_rep_nothing_off ||
				g_forja_rep_nothing.load(std::memory_order_relaxed) == 0)
				return SpecialNoTexture;
			n.bare = true;
			n.lod = GSVector2i(0, 0);
		}
	}
	if (!n.bare)
	{
		// The mipmap levels (Draw's code, from the SW renderer).
		GIFRegTEX0 TEX0 = m_cached_ctx.TEX0;
		GIFRegCLAMP MIP_CLAMP = m_cached_ctx.CLAMP;
		GSVector2i find_lod(0, 0);
		n.lod = GSVector2i(0, 0);
		if (mip)
		{
			ForjaRepLevels(n.lod, find_lod, TEX0);
			MIP_CLAMP.MINU >>= n.lod.x;
			MIP_CLAMP.MINV >>= n.lod.x;
			MIP_CLAMP.MAXU >>= n.lod.x;
			MIP_CLAMP.MAXV >>= n.lod.x;
		}
		// The area read from the texture, only when something asks for it.
		const auto area = [&]() {
			if (has_tmm)
				return;
			CalculatePrimitiveCoversWithoutGaps();
			const GSVector4 tmin = m_vt.m_min.t;
			const GSVector4 tmax = m_vt.m_max.t;
			for (int i = 0; i < n.lod.x; i++)
			{
				m_vt.m_min.t *= 0.5f;
				m_vt.m_max.t *= 0.5f;
			}
			tmm = GetTextureMinMax(TEX0, MIP_CLAMP, m_vt.IsLinear(), false);
			m_vt.m_min.t = tmin;
			m_vt.m_max.t = tmax;
			has_tmm = true;
		};
		// Whether the coordinates reach the texture's edges only counts when its size is not the one TEX0 says: region modes and sizes
		// past 1024.
		edges = ((m_cached_ctx.CLAMP.WMS | m_cached_ctx.CLAMP.WMT) & 2) != 0 || m_cached_ctx.TEX0.TW > 10 || m_cached_ctx.TEX0.TH > 10;
		if (edges)
			area();

		// The texture.
		const bool lod_asked = GSConfig.HWMipmap || GSConfig.TriFilter == TriFiltering::Forced;
		int found = 0;
		src = g_texture_cache->ForjaRepFindSource(TEX0, m_cached_ctx.TEXA, MIP_CLAMP, find_lod, has_tmm ? &tmm.coverage : nullptr, found);
		if (found == GSTextureCache::ForjaRepNeedsArea)
		{
			area();
			src = g_texture_cache->ForjaRepFindSource(TEX0, m_cached_ctx.TEXA, MIP_CLAMP, find_lod, &tmm.coverage, found);
		}
		if (found == GSTextureCache::ForjaRepFromTarget)
			return MissTargetSource;
		if (!src)
		{
			// Uploaded again, or never used: made here as Draw would, when the registers say this may be a hit. Draw's own lookup finds it.
			// Not when the last one was a target's: that is never a hit, and one made for a single draw (a copy on the GPU) would be made twice.
			if (!known)
				return MissNoSource;
			if (reg.from_target)
				return MissTargetSource;
			area();
			src = g_texture_cache->LookupSource(true, TEX0, m_cached_ctx.TEXA, MIP_CLAMP, tmm.coverage, lod_asked ? &find_lod : nullptr, false,
				m_vt.IsLinear(), m_cached_ctx.FRAME, req_color, req_alpha);
			if (!src)
				return MissNoSource;
			if (g_texture_cache->ForjaRepIsTemporary(src))
			{
				g_texture_cache->InvalidateTemporarySource(); // only for one draw: Draw makes its own
				reg.from_target = 1;
				return MissTargetSource;
			}
			if (src->m_target || src->m_from_target)
			{
				reg.from_target = 1;
				return MissTargetSource;
			}
			g_forja_rep_n[SourceMade]++;
		}
		reg.from_target = 0;
		// 571: a mipmapped texture outside the hash cache too (Battlefield 2: Modern Combat and every game with partial preloading, where each
		// draw was left out: 14,000 looks a second). Its levels are uploaded one by one, by the draw that first reaches them (Draw's "Round 2"),
		// and a level already there is left alone, whatever part of it the draw reads: with all of this draw's there, Draw only clears the
		// texture's mark below. One missing goes the whole way, and so do the region modes, which look at the last level's edges.
		if (mip && !src->m_from_hash_cache)
		{
			if (!GSConfig.HWMipmap || edges)
				return SpecialMip;
			for (int layer = n.lod.x + 1; layer <= n.lod.y; layer++)
			{
				const GIFRegTEX0 level_tex0 = GetTex0Layer(layer);
				if (src->m_layer_TEX0[layer - n.lod.x].U64 != level_tex0.U64)
					return SpecialMip;
			}
		}
		if (!src->m_from_hash_cache && !(src->m_complete_layers & 1)) // LookupSource's end: the pages the game wrote on, read again
		{
			area();
			src->Update(tmm.coverage);
		}
		if (mip && !src->m_from_hash_cache)
			src->m_texture->ClearMipmapGenerationFlag();
	}
	// 686: Draw takes one flat rectangle over the depth for a clear, and looks at a lot more then. As there, with the depth test it is left with.
	else if (bare && (m_vt.m_eq.rgba == 0xffff || m_vertex->next == 2) && (n.depth_always || no_ds))
	{
		const u64 test = m_cached_ctx.TEST.U64;
		m_cached_ctx.TEST.ZTST = ZTST_ALWAYS;
		const bool clear = IsConstantDirectWriteMemClear() != ClearType::NotClear;
		m_cached_ctx.TEST.U64 = test;
		if (clear)
			return SpecialOther;
	}
	n.src = src;

	// The targets.
	n.rt_seen = &g_texture_cache->ForjaRepFindTarget(GSTextureCache::RenderTarget, m_cached_ctx.FRAME.Block());
	n.rt = n.rt_seen->target;
	n.ds_seen = no_ds ? nullptr : &g_texture_cache->ForjaRepFindTarget(GSTextureCache::DepthStencil, m_cached_ctx.ZBUF.Block());
	n.ds = n.ds_seen ? n.ds_seen->target : nullptr;
	if (!n.rt || (n.ds_seen && !n.ds))
		return MissTarget;
	const GSTextureCache::Target* const rt = n.rt;

	// What Draw and DrawPrims take from the vertices for a draw that can be kept. The rest (positions, texture coordinates, the exact
	// colours, gaps, NaNs) goes only to the vertex buffer and to the areas, which the short way works out for each draw.
	static_assert(sizeof(m_vt.m_filter) == sizeof(u32));
	u32 filter = 0;
	if (!bare)
		std::memcpy(&filter, &m_vt.m_filter, sizeof(filter));
	const u32 max_z = 0xFFFFFFFFu >> (GSLocalMemory::m_psm[m_cached_ctx.ZBUF.PSM].fmt * 8);
	const bool alpha_test = c->TEST.ATE && c->TEST.ATST != ATST_ALWAYS;
	// The source's alpha takes part in the test or in the blend's factor (As, Ad), or picks which pixels blend (PABE); a target with its
	// alpha scaled depends on what is written to it.
	// 340: and a target already drawn in this same draw can start to be scaled by its alpha range (EmulateBlending's end in DrawPrims).
	const bool same_draw = rt->m_last_draw >= s_n;
	const bool alpha_cfg = e->PABE.PABE || alpha_test || (abe && c->ALPHA.C != 2) || rt->m_rt_alpha_scale || same_draw;
	// A blend with a fixed factor of up to 128 and a clamped colour needs no overlap to be chosen: it goes to the hardware either way.
	bool overlap_cfg = alpha_cfg || c->TEST.ATE ||
		(abe && !(c->ALPHA.C == 2 && c->ALPHA.FIX <= 128 && c->ALPHA.A != c->ALPHA.D && e->COLCLAMP.CLAMP));
	// 685 in the app: a channel written in part is mixed in the shader with what the target has, and there the overlap picks the barrier.
	if (!overlap_cfg && g_forja_rep_reads.load(std::memory_order_relaxed) != 0)
	{
		const u32 mask = fm & GSLocalMemory::m_psm[m_cached_ctx.FRAME.PSM].fmsk;
		for (u32 left = mask, whole = GSLocalMemory::m_psm[m_cached_ctx.FRAME.PSM].fmsk; left != 0 && !overlap_cfg; left >>= 8, whole >>= 8)
			overlap_cfg = (left & 0xff) != 0 && (left & 0xff) != (whole & 0xff);
	}
	n.overlap = overlap_cfg;
	u64 v = filter;
	v |= static_cast<u64>(m_vt.m_eq.z) << RepEqZ;
	v |= static_cast<u64>(n.depth_always) << RepDepthAlways;
	v |= static_cast<u64>(static_cast<u32>(GSVector4i(m_vt.m_max.p).z) > max_z) << RepLargeZ;
	v |= static_cast<u64>(IsFlatShaded()) << RepFlat;
	v |= static_cast<u64>(!bare && tfx == TFX_MODULATE && m_vt.m_eq.rgba == 0xFFFF && m_vt.m_min.c.eq(GSVector4i::cxpr(128)) && !OrbisDecalAsModulate())
		<< Rep128;
	v |= static_cast<u64>(tfx == TFX_DECAL || (color_mask & 0xfffu) != 0) << RepRgb;
	v |= static_cast<u64>(tfx != TFX_DECAL && (color_mask & 0xf000u) != 0) << RepAlpha;
	v |= static_cast<u64>(overlap_cfg && PrimitiveOverlap(false) == PRIM_OVERLAP_NO) << RepNoOverlap;
	v |= static_cast<u64>(alpha_cfg) << RepAlphaCfg;
	v |= static_cast<u64>(rt->m_rt_alpha_scale) << RepRtScaled;
	v |= static_cast<u64>(src && src->m_palette) << RepPalette;
	v |= static_cast<u64>(mip_draw) << RepMip;
	v |= static_cast<u64>(n.ds != nullptr) << RepDs;
	v |= static_cast<u64>(same_draw) << RepSameDraw;
	v |= static_cast<u64>(m_forja_funde_on) << RepFunde;
	k[KeyVtx] = v;

	// The draw's alpha range once the texture's is known (Draw works it out again after its lookup), and the target's when it counts:
	// with a blend by the destination's alpha or an alpha that is scaled.
	if (src && src->m_valid_alpha_minmax)
		CalcAlphaMinMax(src->m_alpha_minmax.first, src->m_alpha_minmax.second);
	n.alpha = GetAlphaMinMax();
	u64 a = (static_cast<u64>(m_cached_ctx.TEST.ATE) << 41) | (static_cast<u64>(fm != fm_was) << 42) | (static_cast<u64>(zm != zm_was) << 43);
	if (alpha_cfg)
	{
		a |= ForjaRepDrawAlpha(n.alpha);
		if (c->ALPHA.C == 1 || rt->m_rt_alpha_scale || same_draw)
			a |= ForjaRepRtAlpha(rt);
	}
	k[KeyAlpha] = a;
	k[KeyLod] = bare ? 0 : static_cast<u64>(n.lod.x) | (static_cast<u64>(edges ? tmm.uses_boundary : 0) << 16);
	ForjaRepObjects(k, rt, n.ds, src);
	for (u32 i = kForjaRepRegKeys; i < kForjaRepKeys; i++)
		h = ForjaRepMix(h, k[i]);
	n.hash = h;
	return 0;
}

// Called in Draw() before the channel shuffle check. True: the draw was done the short way.
bool GSRendererHW::ForjaRepBegin()
{
	if (m_forja_rep_check) [[unlikely]] // the last compared hit never reached its comparison: the whole way left early
	{
		m_forja_rep_check = false;
		ForjaRepMismatch(-2 - ForjaGsRepeat::StWholeWay, true);
	}
	m_forja_rep_follow = false;
	m_forja_rep_pend = false;
	m_forja_rep_ab_zero = false;
	m_forja_rep_t0 = 0;
	const int mode = g_forja_gs_rep_mode.load(std::memory_order_relaxed);
	if (mode == 2 && m_forja_rep_table && !g_forja_rep_off && !m_forja_rep_tried && g_forja_rep_brief.load(std::memory_order_relaxed) != 0 &&
		ForjaRepBriefTry()) // 592 in the app
		return true;
	m_forja_rep_tried = false;
	if (m_forja_funde_light) // 579 in the app: the short way or nothing (ForjaFundeEnd says which)
	{
		ForjaRepTry(mode);
		return true;
	}
	return mode > 0 && ForjaRepTry(mode);
}

__noinline bool GSRendererHW::ForjaRepTry(int mode)
{
	using namespace ForjaGsRepeat;
	g_forja_rep_n[Total]++;
	// 340: the preparations of a joined draw count apart (g_forja_rep_ab_n), and have their own compared ones and times.
	const bool ab = m_forja_ab_capture;
	const int ab_at = ab ? 6 : 0;
	if (m_forja_ab.used)
		g_forja_rep_n[ab ? ClassAbCapture : ClassAbPiece]++;
	const auto count = [ab](int what) {
		g_forja_rep_n[what]++;
		if (ab)
			g_forja_rep_ab_n[what]++;
	};
	const bool bare = !PRIM->TME; // 686 in the app: without a texture, only as a draw of its own
	if (m_channel_shuffle || m_vt.m_primclass != GS_TRIANGLE_CLASS || (bare && (ab || m_forja_ab.used || m_forja_funde_light || m_forja_funde_on ||
																					s_forja_rep_bare_off || g_forja_rep_bare.load(std::memory_order_relaxed) == 0)))
	{
		g_forja_rep_n[m_channel_shuffle ? ClassShuffle : m_vt.m_primclass == GS_SPRITE_CLASS ? ClassSprite :
			m_vt.m_primclass != GS_TRIANGLE_CLASS ? ClassLine : ClassUntextured]++;
		return false;
	}
	u64 t0 = 0;
	if (m_forja_rep_time_left == 0) // 1 draw in 17 is timed
	{
		m_forja_rep_time_left = 17;
		t0 = __builtin_ia32_rdtsc();
	}
	m_forja_rep_time_left--;
	if (mode == 3 && g_forja_gs_rep_side.load(std::memory_order_relaxed) == 0)
	{
		m_forja_rep_t0 = t0; // side A: the normal way as it is, only timed
		m_forja_rep_t_at = ab_at + 2;
		return false;
	}
	if (!m_forja_rep_table) [[unlikely]]
	{
		m_forja_rep_table.reset(new (std::nothrow) ForjaRepTable);
		if (!m_forja_rep_table)
			return false;
	}
	ForjaRepTable& table = *m_forja_rep_table;
	m_forja_rep_clock++;
	m_forja_rep_ab_zero = ab; // both slots' unused constants must be the same for ForjaAbSubmit, whichever way each one goes
	const int ctx = PRIM->CTXT;
	count(Draws);
	g_forja_rep_n[DrawsCtx0 + ctx]++;
	// What the whole way works out itself goes back as it was unless the short way draws.
	const GSVector4i old_r = m_r;
	const GSVector4i old_r_no_scissor = m_r_no_scissor;
	const NoGapsType old_gaps = m_primitive_covers_without_gaps;
	const HWCachedCtx old_ctx = m_cached_ctx;
	const GSVertexTrace::VertexAlpha old_alpha = m_vt.m_alpha;
	const auto put_back = [&]() {
		m_r = old_r;
		m_r_no_scissor = old_r_no_scissor;
		m_primitive_covers_without_gaps = old_gaps;
		m_cached_ctx = old_ctx;
		m_vt.m_alpha = old_alpha;
	};
	const auto leave = [&](int why) {
		put_back();
		count(why);
		if (why >= SpecialOi && why <= SpecialScale)
			g_forja_rep_n[MissSpecial]++;
		else if (why >= SpecialDate && why <= SpecialOther)
			g_forja_rep_n[MissSpecial]++;
		m_forja_rep_t0 = t0; // what a draw that fails costs: the whole way, the failed try and keeping it
		m_forja_rep_t_at = ab_at + 4;
		return false;
	};
	if (const int special = ForjaRepSpecial())
		return leave(special);
	m_r = GSVector4i((m_vt.m_min.p.upld(m_vt.m_max.p) + GSVector4::cxpr(0.4f)).round<Round_NearestInt>());
	m_r = m_r.blend8(m_r + GSVector4i::cxpr(0, 0, 1, 1), (m_r.xyxy() == m_r.zwzw()));
	m_r_no_scissor = m_r;
	m_r = m_r.rintersect(m_context->scissor.in);
	if (m_oi && (m_r.eq(GSVector4i(0, 0, 16, 16)) || m_r.eq(GSVector4i(0, 0, 64, 64)) ||
					(m_oi == &GSHwHack::OI_BurnoutGames && PRIM->PRIM == GS_TRIANGLESTRIP && m_vertex->tail <= 4 && m_r.width() <= 64 && m_r.height() <= 64)))
		return leave(SpecialOi);
	if (m_r.rempty())
		return leave(SpecialEmpty);
	ForjaRepNow& n = m_forja_rep_now;
	TextureMinMaxResult tmm = {};
	bool has_tmm = false;
	const int why_not = ForjaRepLook(n, tmm, has_tmm);
	u32& cold = table.regs[n.reg_hash & (std::size(table.regs) - 1)].cold;
	if (cold < 64)
		cold++; // a hit puts it back to 0
	if (why_not != 0)
		return leave(why_not);
	n.r_begin = m_r;
	n.scissor_begin = m_context->scissor.in;
	// Its kept draw.
	const u32 set_i = static_cast<u32>(n.hash) & (kForjaRepSets - 1);
	const u32 tag = static_cast<u32>(n.hash >> 32) | 1;
	ForjaRepTable::Set& set = table.sets[set_i];
	int slot = -1;
	for (u32 w = 0; w < kForjaRepWays; w++)
	{
		if (set.tag[w] != tag)
			continue;
		const ForjaRepSlot& s = table.slots[set_i * kForjaRepWays + w];
		for (size_t at = 0; at < sizeof(ForjaRepSlot); at += 64) // all of it is read in a moment
			__builtin_prefetch(reinterpret_cast<const char*>(&s) + at);
		const ForjaKeptConf& conf = table.confs.At(s.conf); // 579: and what the device reads
		__builtin_prefetch(&conf);
		__builtin_prefetch(reinterpret_cast<const char*>(&conf) + 64);
		__builtin_prefetch(&table.vs.At(s.vs).up);
		__builtin_prefetch(&table.ps.At(s.ps).up);
		u64 diff = 0;
		for (u32 i = 0; i < kForjaRepKeys; i++)
			diff |= s.key[i] ^ n.key[i];
		if (diff == 0)
		{
			slot = static_cast<int>(set_i * kForjaRepWays + w);
			set.used[w] = m_forja_rep_clock;
			break;
		}
	}
	if (slot < 0)
	{
		leave(ForjaRepMissed(n));
		if (m_forja_funde_light) // 579 in the app: the whole way comes next, with the pass's own vertices
			return false;
		// Kept the second time it is seen, and when it could not be kept, tried again 1 in 16.
		u32& seen = table.seen[(n.hash >> 8) & (std::size(table.seen) - 1)];
		auto& no = table.no_keep[(n.hash >> 8) & (std::size(table.no_keep) - 1)];
		if (no.tag == tag && (++no.tries & 15) != 0)
			count(KnownNotKept);
		else if (seen != tag)
		{
			seen = tag;
			count(FirstTime);
		}
		else
		{
			if (no.tag != tag)
			{
				no.tag = tag; // ForjaRepAfterSetup takes it out when the draw is kept
				no.tries = 0;
			}
			m_forja_rep_slot = -1;
			m_forja_rep_epoch0 = GSTextureCache::s_forja_rep_epoch;
			m_forja_rep_follow = true;
		}
		return false;
	}
	const ForjaRepSlot& s = table.slots[slot];
	if (s.reads_target && (ab || s_forja_rep_reads_off || g_forja_rep_reads.load(std::memory_order_relaxed) == 0)) [[unlikely]] // 685
		return leave(MissState);
	if (s.nothing && (ab || m_forja_ab.used || m_forja_funde_light || m_forja_funde_on || s_forja_rep_nothing_off ||
						 g_forja_rep_nothing.load(std::memory_order_relaxed) == 0)) [[unlikely]] // 687
		return leave(MissState);
	if (const int why = ForjaRepProbe(s, n))
		return leave(why);
	cold = 0;
	count(Hits);
	g_forja_rep_n[HitsCtx0 + ctx]++;
	g_forja_rep_n[HitsMip] += (n.key[KeyVtx] >> RepMip) & 1;
	g_forja_rep_n[HitsReads] += s.reads_target;
	g_forja_rep_n[HitsBare] += s.bare;
	const bool fast_side = !g_forja_rep_off && mode >= 2;
	u32& hits = m_forja_rep_hits[ab ? 1 : 0];
	u32& check_left = m_forja_rep_check_left[ab ? 1 : 0];
	bool check = hits < 4096;
	if (m_forja_funde_light && (check || !s.checked || check_left == 0 || !fast_side)) // 579 in the app: a comparison is due: the same
	{
		put_back();
		return false;
	}
	if (check)
		hits++;
	else if (!s.checked)
		check = true; // 340: with up to 1,024 kept draws the first 4,096 hits go by in a second: each one's first hit too, whenever it comes
	else
	{
		check = check_left == 0;
		check_left = check ? (fast_side ? 250u : 60u) : check_left - 1;
	}
	if (check)
	{
		// The targets' valid and drawn areas and alpha ranges as the draw begins, and what the short way would draw.
		for (int t = 0; t < 2; t++)
		{
			const GSTextureCache::Target* const target = t == 0 ? n.rt : n.ds;
			m_forja_rep_chk_valid[t] = target ? target->m_valid : GSVector4i::zero();
			m_forja_rep_chk_drawn[t] = target ? target->m_drawn_since_read : GSVector4i::zero();
			m_forja_rep_chk_alpha[t][0] = target ? target->m_alpha_min : 0;
			m_forja_rep_chk_alpha[t][1] = target ? target->m_alpha_max : 0;
			m_forja_rep_chk_alpha[t][2] = target ? static_cast<int>(target->m_alpha_range) : 0;
		}
		ForjaRepAreas(s.rtscale, n.rt->m_texture->GetSize(), m_forja_rep_chk_scissor, m_forja_rep_chk_area);
		m_forja_rep_chk_xyz = ForjaRepXyz();
		m_forja_rep_chk_next = m_vertex->next;
		m_forja_rep_chk_tail = m_index->tail;
		put_back();
		m_forja_rep_slot = slot;
		m_forja_rep_epoch0 = GSTextureCache::s_forja_rep_epoch;
		m_forja_rep_follow = true;
		m_forja_rep_check = true; // the whole way, then ForjaRepAfterSetup compares
		m_forja_rep_left_at = 0;
		return false;
	}
	if (!fast_side)
	{
		put_back(); // only counted, and timed: what a hit costs the whole way (ForjaRepTimed at Draw's end)
		m_forja_rep_t0 = t0;
		m_forja_rep_t_at = ab_at + 2;
		return false;
	}
	const bool brief = mode == 2 && n.src && !s.nothing && !n.by_area && g_forja_rep_brief.load(std::memory_order_relaxed) != 0; // 592 in the app
	const bool ahead = !brief && n.src && g_forja_rep_ahead.load(std::memory_order_relaxed) != 0; // 579 in the app
	if (ahead)
		ForjaRepNext(slot, n);
	const u64 brief_tex = brief && !has_tmm && ab == m_forja_funde_light && g_forja_rep_direct.load(std::memory_order_relaxed) != 0 ?
		g_texture_cache->ForjaTagKeyOf(n.src) : 0; // (a texture with one stays until the frame ends)
	const u64 epoch = GSTextureCache::s_forja_rep_epoch;
	ForjaRepFast(s, n, has_tmm ? &tmm : nullptr);
	if (ahead)
		ForjaRepAhead();
	if (brief)
	{
		ForjaRepBriefNext(brief_tex != 0 && epoch == GSTextureCache::s_forja_rep_epoch ? ForjaRepBriefMake(slot, n, brief_tex) : -1);
		ForjaRepBriefAhead();
	}
	count(Fast);
	if (t0 != 0)
	{
		g_forja_rep_ticks[ab_at] += __builtin_ia32_rdtsc() - t0;
		g_forja_rep_ticks[ab_at + 1]++;
	}
	return true;
}

// 579 in the app, "El que viene" (ForjaRepTable::order): the kept draw that should come after this one, and its place on its way to the cache.
__fi void GSRendererHW::ForjaRepNext(u32 slot, const ForjaRepNow& n)
{
	ForjaRepTable& table = *m_forja_rep_table;
	constexpr u32 mask = ForjaRepTable::kOrder - 1;
	ForjaRepSlot& s = table.slots[slot];
	u32 at = table.order_now + 1; // the one that was expected, or where it was the last time
	if (table.order[at & mask] != slot || at >= table.order_n)
		at = s.order_at;
	table.order[table.order_n & mask] = static_cast<u16>(slot);
	s.order_at = table.order_n++;
	table.order_now = at;
	s.seen_src = n.src;
	s.seen_tex = n.src->m_texture;
	table.ahead = -1;
	if (at == 0 || table.order_n - at >= ForjaRepTable::kOrder)
		return;
	table.ahead = table.order[(at + 1) & mask];
	const char* const next = reinterpret_cast<const char*>(&table.slots[table.ahead]);
	for (size_t i = 0; i < sizeof(ForjaRepSlot); i += 64)
		__builtin_prefetch(next + i);
	__builtin_prefetch(&table.sets[table.ahead / kForjaRepWays]);
}

// ... and with that place here, what it points to: nothing of it is read.
__fi void GSRendererHW::ForjaRepAhead()
{
	ForjaRepTable& table = *m_forja_rep_table;
	if (table.ahead < 0)
		return;
	const ForjaRepSlot& s = table.slots[table.ahead];
	const auto fetch = [](const void* p, size_t at = 0) { __builtin_prefetch(static_cast<const char*>(p) + at); };
	fetch(&table.regs[s.reg]);
	fetch(&table.confs.At(s.conf));
	fetch(&table.confs.At(s.conf), 64);
	fetch(&table.vs.At(s.vs).up);
	fetch(&table.ps.At(s.ps).up);
	fetch(s.seen_src);
	fetch(&s.seen_src->m_palette);
	fetch(&s.seen_src->m_complete_layers);
	fetch(s.seen_tex);
	fetch(s.seen_tex, 64);
	fetch(s.seen_tex, 128);
}

// Nothing kept with this state: whether the registers were never kept, or which part of the rest is another one.
int GSRendererHW::ForjaRepMissed(const ForjaRepNow& n)
{
	using namespace ForjaGsRepeat;
	const ForjaRepTable& table = *m_forja_rep_table;
	const auto& reg = table.regs[n.reg_hash & (std::size(table.regs) - 1)];
	if (table.kept == 0)
		return MissEmpty;
	if (reg.slot == 0)
		return MissKey;
	const ForjaRepSlot& s = table.slots[reg.slot - 1];
	if (std::memcmp(s.key, n.key, sizeof(u64) * kForjaRepRegKeys) != 0)
		return MissKey;
	const u64 d = s.key[KeyVtx] ^ n.key[KeyVtx];
	if (d & 0xffffffffull)
		g_forja_rep_n[VtxFilter]++;
	if (d & ((1ull << RepEqZ) | (1ull << RepDepthAlways) | (1ull << RepLargeZ)))
		g_forja_rep_n[VtxZ]++;
	if (d & (1ull << RepFlat))
		g_forja_rep_n[VtxFlat]++;
	if (d & ((1ull << Rep128) | (1ull << RepRgb) | (1ull << RepAlpha)))
		g_forja_rep_n[VtxColor]++;
	if (s.key[KeyAlpha] != n.key[KeyAlpha])
		g_forja_rep_n[VtxAlpha]++;
	if (d & (1ull << RepNoOverlap))
		g_forja_rep_n[VtxOverlap]++;
	if ((s.key[KeyLod] ^ n.key[KeyLod]) >> 16)
		g_forja_rep_n[VtxBoundary]++;
	if ((s.key[KeyLod] ^ n.key[KeyLod]) & 0xffff)
		g_forja_rep_n[VtxLod]++;
	if (std::memcmp(&s.key[KeyRegion], &n.key[KeyRegion], sizeof(u64) * (kForjaRepKeys - KeyRegion)) != 0 ||
		(d & ((1ull << RepRtScaled) | (1ull << RepPalette) | (1ull << RepDs) | (1ull << RepSameDraw))))
		return MissState; // the texture's or a target's format or size
	return MissVtx;
}

// Draw's end of a timed draw that went the whole way without being compared (mode 1's hits, mode 3's side A; apart, the ones that were
// not a hit): the ticks since ForjaRepBegin.
void GSRendererHW::ForjaRepTimed()
{
	g_forja_rep_ticks[m_forja_rep_t_at] += __builtin_ia32_rdtsc() - m_forja_rep_t0;
	g_forja_rep_ticks[m_forja_rep_t_at + 1]++;
	m_forja_rep_t0 = 0;
}

// The kept draws were chosen with settings that are not the ones now.
void GSRendererHW::ForjaRepForget()
{
	if (!m_forja_rep_table)
		return;
	ForjaRepPay(); // 579 in the app
	ForjaRepTable& table = *m_forja_rep_table;
	table.order_n = 1; // 579: the slots start again
	table.order_now = 0;
	ForjaRepBriefClear(); // 592
	table.confs.Clear();
	table.vs.Clear();
	table.ps.Clear();
	std::memset(static_cast<void*>(table.funde), 0, sizeof(table.funde));
	std::memset(table.sets, 0, sizeof(table.sets));
	std::memset(table.seen, 0, sizeof(table.seen));
	std::memset(table.no_keep, 0, sizeof(table.no_keep));
	std::memset(table.regs, 0, sizeof(table.regs));
	table.kept = 0;
	g_forja_rep_kept_now = 0;
	m_forja_rep_hits[0] = m_forja_rep_hits[1] = 0; // with other settings, the first 4,096 hits are compared again
}

// What is not in the key and has to hold for the short way. 0: a hit. Otherwise the counter of why not.
int GSRendererHW::ForjaRepProbe(const ForjaRepSlot& s, const ForjaRepNow& n)
{
	using namespace ForjaGsRepeat;
	const GSTextureCache::Target* const rt = n.rt;
	const GSTextureCache::Target* const ds = n.ds;
	const float scale = GetTextureScaleFactor();
	if (rt->GetScale() != scale || (ds && ds->GetScale() != scale) || !rt->m_valid_rgb || (ds && !ds->m_valid_rgb) || s.no_ds != (ds == nullptr))
		return MissState;
	// 340: the preparations and pieces of a joined draw share s_n, so all but the first find the targets drawn in "this" draw: with nothing
	// dirty Draw only looks at that to scale the alpha (RepSameDraw).
	if (!rt->m_dirty.empty() || (ds && !ds->m_dirty.empty()) || (!m_forja_ab.used && (rt->m_last_draw >= s_n || (ds && ds->m_last_draw >= s_n))))
		return MissDirty;
	// The draw stays inside the targets' valid areas (outside, the lookup could first load that area from the GS memory) and does not
	// cover a whole one (the lookup would drop its dirty areas or clear it, and the alpha range starts over).
	if (!rt->m_valid.rintersect(m_r).eq(m_r) || (ds && !ds->m_valid.rintersect(m_r).eq(m_r)) || rt->m_valid.eq(m_r) || (ds && ds->m_valid.eq(m_r)))
		return MissRegion;
	// The size Draw would give the targets (GetTargetSize and the "new_w/new_h" of its validity part): the same, or no hit. First with
	// the largest size GetValidSize could answer for this scissor: if the targets are already past it, there is nothing to work out.
	const GSLocalMemory::psm_t& frame_psm = GSLocalMemory::m_psm[m_cached_ctx.FRAME.PSM];
	// A draw past the buffer's width (a scissor wider than FBW) is worked out: Draw cuts it to the size it gets.
	const GSVector4i scissor = m_context->scissor.in;
	const int fbw_pixels = std::max<int>(m_cached_ctx.FRAME.FBW, 1) * 64;
	m_forja_rep_size_settled = m_r.z <= fbw_pixels && !IsPageCopy() && (!ds || rt->m_unscaled_size == ds->m_unscaled_size) &&
		g_texture_cache->ForjaRepSizeSettled(m_cached_ctx.FRAME.Block(), m_cached_ctx.FRAME.FBW, m_cached_ctx.FRAME.PSM,
			GSVector2i(Common::AlignUpPow2(std::min(fbw_pixels, scissor.z), frame_psm.pgs.x),
				Common::AlignUpPow2(scissor.w, frame_psm.pgs.y)),
			rt->m_unscaled_size);
	if (!m_forja_rep_size_settled)
	{
		const GSVector2i valid = GetValidSize(n.src, false);
		const GSVector2i t_size = g_texture_cache->ForjaRepPeekTargetSize(m_cached_ctx.FRAME.Block(), m_cached_ctx.FRAME.FBW,
			m_cached_ctx.FRAME.PSM, valid.x, valid.y, s.can_expand);
		const int new_w = std::min(2048, std::max(t_size.x, std::max(rt->m_unscaled_size.x, ds ? ds->m_unscaled_size.x : 0)));
		const int new_h = std::min(2048, std::max(t_size.y, std::max(rt->m_unscaled_size.y, ds ? ds->m_unscaled_size.y : 0)));
		if (rt->m_unscaled_size.x != new_w || rt->m_unscaled_size.y != new_h || m_r.z > t_size.x || m_r.w > t_size.y ||
			(ds && (ds->m_unscaled_size.x != new_w || ds->m_unscaled_size.y != new_h)))
			return MissResize;
	}
	// Draw drops the depth test when the Z buffer's top bits say it always passes (the kept draw did not).
	if (ds)
	{
		const u32 ztst = s.ctx_pre.TEST.ZTST;
		if (((s.zm && ztst > ZTST_ALWAYS) || (m_vt.m_eq.z && ztst == ZTST_GEQUAL)) && GSLocalMemory::m_psm[m_cached_ctx.ZBUF.PSM].trbpp == 32 &&
			ds->m_alpha_max != 0)
		{
			const u32 max_z = (static_cast<u64>(ds->m_alpha_max + 1) << 24) - 1;
			if ((ztst == ZTST_GEQUAL && max_z <= m_vt.m_min.p.z) || (ztst == ZTST_GREATER && max_z < m_vt.m_min.p.z))
				return MissZtest;
		}
	}
	return 0;
}

// 330: nothing to invalidate under a target (its pages, for the whole scissor, hold no source): true while no source is added there.
// 340: kept by address, not by draw: a draw with a smaller scissor uses the answer of a larger one.
bool GSRendererHW::ForjaRepNothingUnder(const GSOffset& off)
{
	const GSVector4i area = m_context->scissor.in;
	const u32 bp = off.bp();
	const u32 bw = off.bw();
	if (area.rempty() || bw == 0 || bw >= 16 || (bp & 31) != 0) // bw >= 16: InvalidateVideoMem looks in other pages too
		return false;
	const GSSwizzleInfo& info = GSLocalMemory::m_psm[off.psm()].info;
	const u32 rows = (static_cast<u32>(area.w) + (1u << info.pageShiftY()) - 1) >> info.pageShiftY();
	const u32 cols = (static_cast<u32>(area.z) + (1u << info.pageShiftX()) - 1) >> info.pageShiftX();
	const u32 pages = (rows - 1) * bw + std::max(cols, bw) + 1;
	GSTextureCache::ForjaRepUnder& e = g_texture_cache->m_forja_rep_under[((bp >> 5) ^ (bp >> 11)) & 63];
	if (e.bp != bp)
	{
		e = {};
		e.bp = bp;
	}
	if (e.gen == GSTextureCache::s_forja_rep_page_gen && pages <= e.pages)
		return true;
	if (e.wait > 0) // there was one a moment ago
	{
		e.wait--;
		return false;
	}
	if (!g_texture_cache->ForjaRepNoSources(bp >> 5, pages))
	{
		e.wait = 63;
		return false;
	}
	e.gen = GSTextureCache::s_forja_rep_page_gen;
	e.pages = pages;
	return true;
}

// The scissor and the area the draw can touch in its target's texture, as DrawPrims works them out.
void GSRendererHW::ForjaRepAreas(float rtscale, const GSVector2i& rtsize, GSVector4i& scissor, GSVector4i& area)
{
	scissor = GSVector4i(GSVector4(rtscale) * GSVector4(m_context->scissor.in)).rintersect(GSVector4i::loadh(rtsize));
	area = scissor.rintersect(ComputeBoundingBoxRT(rtsize, rtscale));
}

// The targets' alpha ranges after the draw, worked out as DrawPrims does. m_vt.m_alpha: the draw's (ForjaRepNow::alpha); m_conf and
// m_cached_ctx: the kept draw's.
// 687 in the app: nothing: a draw that leaves the colour as it was.
void GSRendererHW::ForjaRepAlphas(GSTextureCache::Target* rt, GSTextureCache::Target* ds, bool nothing)
{
	if (nothing)
		m_conf.colormask.wrgba = 0;
	const int afail_type = m_cached_ctx.TEST.GetAFAIL(m_cached_ctx.FRAME.PSM);
	if (m_cached_ctx.TEST.ATE && ((afail_type != AFAIL_FB_ONLY && afail_type != AFAIL_RGB_ONLY) || !NeedsBlending() || !IsUsingAsInBlend()))
		CorrectATEAlphaMinMax(m_cached_ctx.TEST.ATST, static_cast<int>(m_cached_ctx.TEST.AREF));
	DATEOptions date_options = {};
	int blend_min = 0, blend_max = 255, new_min = 0, new_max = 255;
	CalculateAlphaRange(rt, ds, date_options, blend_min, blend_max, new_min, new_max);
	if (nothing)
		return;
	rt->m_alpha_min = new_min;
	rt->m_alpha_max = new_max;
}

// The vertices' positions in one number: a check looks at whether the whole way moved them (the short way doesn't).
u64 GSRendererHW::ForjaRepXyz() const
{
	u64 sum = 0;
	for (u32 i = 0; i < m_vertex->next; i++)
		sum = sum * 31 + m_vertex->buff[i].XYZ.U64;
	return sum;
}

// 579 in the app: a kept draw's constants, whole, in m_conf.
void GSRendererHW::ForjaRepConstants(const ForjaRepSlot& s, u32 last_level, u32 ps)
{
	std::memcpy(static_cast<void*>(&m_conf.cb_vs), &m_forja_rep_table->vs.At(s.vs).cb, sizeof(m_conf.cb_vs));
	std::memcpy(static_cast<void*>(&m_conf.cb_ps), &m_forja_rep_table->ps.At(ps).cb, sizeof(m_conf.cb_ps));
	if (s.own_level)
		m_conf.cb_ps.LODParams.w = static_cast<float>(last_level);
	m_forja_rep_owed = nullptr;
}

// The short way: what Draw and DrawPrims do to the cache and the targets for this draw, with the kept configuration.
// Draw's resets for a draw that is not a channel shuffle.
__fi void GSRendererHW::ForjaRepMarks()
{
	m_last_channel_shuffle_fbp = 0xffff;
	m_last_channel_shuffle_tbp = 0xffff;
	m_last_channel_shuffle_end_block = 0xffff;
	m_last_rt = nullptr;
	m_channel_shuffle_width = 0;
	m_full_screen_shuffle = false;
	m_channel_shuffle_finish = false;
	m_channel_shuffle_src_valid = GSVector4i::zero();
	m_texture_shuffle = TextureShuffleInfo(); // none: the frame is never 16-bit here
	m_process_texture = true;
	m_using_temp_z = false;
	m_downscale_source = false;
	m_in_target_draw = false;
	m_target_offset = 0;
	m_forja_rep_clean = true; // 592 in the app: so until a draw goes the whole way
}

void GSRendererHW::ForjaRepFast(const ForjaRepSlot& s, const ForjaRepNow& n, const TextureMinMaxResult* tmm)
{
	using namespace ForjaGsRepeat;
	GSTextureCache::Source* const src = n.src;
	GSTextureCache::Target* const rt = n.rt;
	GSTextureCache::Target* const ds = n.ds;
	const GSDrawingContext* context = m_context;
	ForjaRepMarks();
	if (!src) // 686 in the app
		m_process_texture = m_forja_rep_clean = false;
	// The CPU CLUT rendering's part of Draw, for a draw that is not a palette (444: with the palettes from a target too, as in Draw).
	if (GSConfig.UserHacks_CPUCLUTRender > 0 || GSConfig.UserHacks_GPUTargetCLUTMode != GSGPUTargetCLUTMode::Disabled)
		m_mem.m_clut.ClearDrawInvalidity();
	const auto live = [&]() {
		m_cached_ctx.TEX0.U64 = context->TEX0.U64; // its addresses are this draw's (the rest is in the key)
		if (!src) // 686: and without a texture nothing of these is
		{
			m_cached_ctx.TEXA.U64 = m_draw_env->TEXA.U64;
			m_cached_ctx.CLAMP.U64 = context->CLAMP.U64;
		}
	};
	m_cached_ctx = s.ctx_pre;
	live();
	ForjaGsTime::NoteArea(m_r.width(), m_r.height(), PRIM->TME); // m_r: ForjaRepTry worked it out
	m_lod = n.lod;
	// The cache: ForjaRepLook found the texture and brought it up to date; here, the heights' list, the targets' lists and the ages.
	if (src)
		src->m_age = 0;
	if (!tmm)
		m_primitive_covers_without_gaps = NoGapsType::GapsFound; // only counts for a draw over the whole valid area: not a hit
	if (!m_forja_rep_size_settled)
		GetTargetSize(src, s.can_expand, false);
	const bool depth_write = m_cached_ctx.DepthWrite();
	g_texture_cache->ForjaRepTouch(rt, ds, depth_write);
	rt->m_used = true; // LookupDrawTarget's end
	rt->readbacks_since_draw = 0;
	rt->m_32_bits_fmt = true;
	rt->m_age = 0;
	if (ds)
	{
		ds->m_used |= depth_write;
		ds->readbacks_since_draw = 0;
		ds->m_32_bits_fmt = (GSLocalMemory::m_psm[m_cached_ctx.ZBUF.PSM].bpp != 16);
		ds->m_age = 0;
	}
	rt->UpdateValidChannels(rt->m_TEX0.PSM, s.fm);
	if (ds)
		ds->UpdateValidChannels(m_cached_ctx.ZBUF.PSM, s.zm);
	// Draw's validity part (the sizes were checked: nothing to resize). When the areas are as the last time it was worked out here and
	// this draw adds nothing to the drawn one, all of it leaves them the same.
	const GSLocalMemory::psm_t& frame_psm = GSLocalMemory::m_psm[m_cached_ctx.FRAME.PSM];
	const bool frame_masked = ((m_cached_ctx.FRAME.FBMSK & frame_psm.fmsk) == frame_psm.fmsk) ||
		(m_cached_ctx.TEST.ATE && m_cached_ctx.TEST.ATST == ATST_NEVER && !(m_cached_ctx.TEST.AFAIL & AFAIL_FB_ONLY));
	if (!ForjaRepValiditySame(rt, *n.rt_seen, !frame_masked))
		ForjaRepValidity(rt, *n.rt_seen, true, !frame_masked);
	if (ds && !ForjaRepValiditySame(ds, *n.ds_seen, !m_cached_ctx.ZBUF.ZMSK))
		ForjaRepValidity(ds, *n.ds_seen, false, !m_cached_ctx.ZBUF.ZMSK);
	// DrawPrims: the configuration with the textures read again, the alpha ranges, the areas worked out with this draw's box, and the
	// vertices.
	m_prim_overlap = (n.key[KeyVtx] & (1ull << RepNoOverlap)) ? PRIM_OVERLAP_NO : PRIM_OVERLAP_UNKNOW;
	ResetStates();
	if (s.nothing) // 687 in the app: DrawPrims would leave it there
	{
		ForjaRepAlphas(rt, ds, true);
		m_cached_ctx = s.ctx_post;
		live();
		g_forja_rep_n[Nothing]++;
	}
	else
	{
		// 579: the configuration comes in parts (ForjaKeptDraw.h), and the constants stay where they are when the device takes them from there.
		ForjaKeptConf& kept = m_forja_rep_table->confs.At(s.conf);
		const u32 last_level = src ? static_cast<u32>(n.lod.y) : 0; // the last mipmap level the draw reaches: this draw's
		const bool direct = g_forja_rep_direct.load(std::memory_order_relaxed) != 0;
		const bool side = direct && m_forja_funde_light; // half of a run in one draw: what of its is kept, for ForjaFundeMake
		const bool straight = direct && !m_forja_ab_capture;
		std::memcpy(reinterpret_cast<char*>(&m_conf) + ForjaKeptConf::kFrom, kept.conf, ForjaKeptConf::kBytes);
		m_forja_rep_owed = nullptr;
		if (!(straight || side) || m_conf.ps.fbmask) // the mask: ForjaRepAlphas looks at it
			ForjaRepConstants(s, last_level, s.ps);
		ForjaRepAlphas(rt, ds);
		m_conf.rt = rt->m_texture;
		m_conf.ds = ds ? ds->m_texture : nullptr;
		m_conf.tex = src ? src->m_texture : nullptr;
		m_conf.pal = src ? src->m_palette : nullptr;
		if (src && m_conf.ps.automatic_lod && !m_conf.sampler.lodclamp) // 338: as EmulateTextureSampler, when the texture was uploaded again
			src->m_texture->GenerateMipmapsIfNeeded();
		const GSVector2i texsize = src ? src->m_texture->GetSize() : GSVector2i(0, 0);
		ForjaRepAreas(s.rtscale, rt->m_texture->GetSize(), m_conf.scissor, m_conf.drawarea);
		// The area read from the texture only counts when the texture is the target (never here).
		m_conf.samplearea = GSVector4i::loadh(texsize);
		if (tmm)
			m_conf.samplearea = m_conf.samplearea.rintersect(ComputeBoundingBoxTex(texsize, tmm->coverage, src->GetRegionRect(), s.texscale));
		if (!m_forja_funde_on) // 579 in the app: that one takes the vertices from the packet itself
		{
			m_orbis_decal_fix = s.decal_fix;
			HandleFlatShadedVertices();
			SetupIA(s.rtscale, s.sx, s.sy, false, s.rt_no);
		}
		m_cached_ctx = s.ctx_post;
		live();
		OrbisDecalFixVerts(); // vk-285-118
		if (m_forja_ab_capture) // 340: a preparation of a joined draw: kept for ForjaAbSubmit
		{
			if (side)
			{
				m_forja_funde_side[m_forja_ab_pass] = {&s, last_level, s.own_level, {s.made[0], s.made[1], s.made[2]}};
				m_forja_rep_owed = &s;
				m_forja_rep_owed_level = last_level;
			}
			ForjaAbCaptureNow();
		}
		else if (straight && g_gs_device->ForjaDrawKept(m_conf, {&kept, &m_forja_rep_table->vs.At(s.vs), &m_forja_rep_table->ps.At(s.ps),
								m_conf.alpha_second_pass.enable ? &m_forja_rep_table->ps.At(s.ps2) : nullptr, last_level}))
		{
			m_forja_rep_owed = &s;
			m_forja_rep_owed_level = last_level;
			g_forja_rep_n[Straight]++;
		}
		else
		{
			if (straight)
			{
				ForjaRepConstants(s, last_level, s.ps);
				g_forja_rep_n[StraightBack]++;
			}
			g_gs_device->RenderHW(m_conf);
		}
	}
	// Draw's end.
	const GSVector4i real_rect = m_r;
	g_texture_cache->InvalidateTemporarySource();
	const u32 fm = s.fm;
	const u32 zm = s.zm;
	const u32 fm_mask = frame_psm.fmsk;
	if ((fm & fm_mask) != fm_mask && !rt->m_valid.rintersect(real_rect).eq(real_rect))
	{
		const bool masked_now = ((m_cached_ctx.FRAME.FBMSK & frame_psm.fmsk) == frame_psm.fmsk) ||
			(m_cached_ctx.TEST.ATE && m_cached_ctx.TEST.ATST == ATST_NEVER && !(m_cached_ctx.TEST.AFAIL & AFAIL_FB_ONLY));
		rt->UpdateValidity(real_rect, !masked_now);
	}
	rt->m_last_draw = s_n;
	if (ds)
		ds->m_last_draw = s_n;
	// The sources and the targets of the other type under what was drawn (none, nearly always).
	const auto invalidate = [&](const GSOffset& off, int other_type, u32 bp, u32 psm, u32 mask) {
		if (ForjaRepNothingUnder(off))
			g_forja_rep_n[SkippedInval]++;
		else
			g_texture_cache->InvalidateVideoMem(off, real_rect, false);
		if (g_texture_cache->ForjaRepFindTarget(other_type, bp).count != 0)
			g_texture_cache->InvalidateVideoMemType(other_type, bp, psm, mask);
	};
	// Both read before the first call: it can delete the source or a target.
	const bool draw_rt = (fm & fm_mask) != fm_mask && !s.no_rt;
	const bool draw_ds = zm != 0xffffffff && ds;
	if (draw_rt)
	{
		if (m_mem.m_clut.GetGPUTexture() && m_mem.m_clut.GetGPUTexture() == rt->m_texture)
			m_mem.m_clut.SetGPUTextureDirty(rt->m_last_draw, rt->m_texture);
		invalidate(context->offset.fb, GSTextureCache::DepthStencil, m_cached_ctx.FRAME.Block(), m_cached_ctx.FRAME.PSM, fm);
	}
	if (draw_ds)
		invalidate(context->offset.zb, GSTextureCache::RenderTarget, m_cached_ctx.ZBUF.Block(), m_cached_ctx.ZBUF.PSM, zm);
	CleanupDraw(false);
}

// Draw, just before DrawPrims: what the whole way decided.
void GSRendererHW::ForjaRepPend(GSTextureCache::Target* rt, GSTextureCache::Target* ds, GSTextureCache::Source* src, u32 fm, u32 zm,
	bool no_rt, bool no_ds, bool can_expand, float target_scale, bool whole_ok)
{
	ForjaRepNow& n = m_forja_rep_now;
	n.fm = fm;
	n.zm = zm;
	n.no_rt = no_rt;
	n.no_ds = no_ds;
	n.can_expand = can_expand;
	n.target_scale = target_scale;
	n.ctx_pre = m_cached_ctx;
	// The depth test dropped with the Z buffer's top bits (Draw's two places): ZTST went to ALWAYS though the vertices did not say so.
	const bool ztest_dropped = m_cached_ctx.TEST.ZTE && m_context->TEST.ZTST > ZTST_ALWAYS && m_cached_ctx.TEST.ZTST == ZTST_ALWAYS &&
		!n.depth_always;
	const u32 fbw = m_cached_ctx.FRAME.FBW;
	u64 no = 0; // which conditions fail (ForjaGsRepeat::kNotKept names them, in this order)
	no |= static_cast<u64>(!whole_ok) << 0; // not_whole
	no |= static_cast<u64>(!rt) << 1; // no_rt
	no |= static_cast<u64>((src == nullptr) != n.bare) << 2; // no_src
	no |= static_cast<u64>((src && (src->m_from_target || src->m_target))) << 3; // src_target
	no |= static_cast<u64>(ztest_dropped) << 4; // ztest_dropped
	no |= static_cast<u64>(m_in_target_draw) << 5; // in_target
	no |= static_cast<u64>((m_target_offset != 0)) << 6; // target_offset
	no |= static_cast<u64>(m_downscale_source) << 7; // downscale
	no |= static_cast<u64>((m_lod.x != n.lod.x || m_lod.y != n.lod.y)) << 8; // lod (340: other than the one worked out before)
	no |= static_cast<u64>((GSTextureCache::s_forja_rep_epoch != m_forja_rep_epoch0)) << 9; // epoch
	no |= static_cast<u64>((m_cached_ctx.CLAMP.U64 != m_context->CLAMP.U64)) << 10; // clamp
	no |= static_cast<u64>((rt && rt->m_TEX0.TBP0 != m_cached_ctx.FRAME.Block())) << 11; // rt_base
	no |= static_cast<u64>((rt && rt->m_TEX0.TBW != fbw)) << 12; // rt_width
	no |= static_cast<u64>((ds && ds->m_TEX0.TBP0 != m_cached_ctx.ZBUF.Block())) << 13; // ds_base
	no |= static_cast<u64>((ds && ds->m_TEX0.TBW != fbw)) << 14; // ds_width
	no |= static_cast<u64>(((ds != nullptr) != !no_ds)) << 15; // ds_missing
	no |= static_cast<u64>((m_texture_shuffle || m_channel_shuffle)) << 16; // shuffle
	no |= static_cast<u64>((!m_r.eq(n.r_begin))) << 17; // rect
	no |= static_cast<u64>((!m_context->scissor.in.eq(n.scissor_begin))) << 18; // scissor
	no |= static_cast<u64>((m_cached_ctx.TEX0.U64 != m_context->TEX0.U64)) << 45; // tex0
	// The key was taken as Draw began. With dirty areas in the target, Draw has just uploaded them (Target::Update), and that can scale its
	// alpha, put it back or widen its range: the configuration about to be chosen would be kept under a state that is not its own, and a
	// later draw that does have that state would be drawn with it. (A hit's target has nothing dirty: there this never happens.)
	if (rt && rt == n.rt)
	{
		const u64 v = n.key[KeyVtx];
		const bool scaled = (v >> RepRtScaled) & 1;
		no |= static_cast<u64>(rt->m_rt_alpha_scale != scaled) << 35; // rta
		if ((v >> RepAlphaCfg) & 1)
		{
			const bool rt_range = m_context->ALPHA.C == 1 || scaled || ((v >> RepSameDraw) & 1);
			const u64 now = ForjaRepDrawAlpha(GetAlphaMinMax()) | (rt_range ? ForjaRepRtAlpha(rt) : 0);
			no |= static_cast<u64>((n.key[KeyAlpha] & (kForjaRepDrawAlpha | kForjaRepRtAlpha)) != now) << 48; // alpha
		}
	}
	n.not_kept = no;
	m_forja_rep_pend = true;
}

// DrawPrims, before ResetStates: the constant buffers' fields a draw doesn't write keep the last draw's values (the other context's,
// in A, B, A, B); zeroed here, the kept configuration and the compared one start the same. And the targets' alpha ranges before.
void GSRendererHW::ForjaRepPrims(GSTextureCache::Target* rt, GSTextureCache::Target* ds)
{
	m_forja_rep_owed = nullptr; // 579 in the app
	char* const cb = reinterpret_cast<char*>(&m_conf.cb_vs);
	std::memset(static_cast<void*>(cb), 0, reinterpret_cast<char*>(&m_conf.colclip_mode) - cb);
	if (!m_forja_rep_pend)
		return; // a joined draw's preparation that is not followed
	ForjaRepNow& n = m_forja_rep_now;
	n.rt_scaled_pre = rt && rt->m_rt_alpha_scale;
	n.rt_tex_pre = rt ? rt->m_texture : nullptr;
	if (m_forja_rep_check)
		return; // a check has them from Draw's beginning
	for (int t = 0; t < 2; t++)
	{
		const GSTextureCache::Target* const target = t == 0 ? rt : ds;
		m_forja_rep_chk_alpha[t][0] = target ? target->m_alpha_min : 0;
		m_forja_rep_chk_alpha[t][1] = target ? target->m_alpha_max : 0;
		m_forja_rep_chk_alpha[t][2] = target ? static_cast<int>(target->m_alpha_range) : 0;
	}
}

// DrawPrims, just before RenderHW: compare a hit with the kept draw, then keep this one if the short way could repeat it.
void GSRendererHW::ForjaRepAfterSetup(GSTextureCache::Target* rt, GSTextureCache::Target* ds, GSTextureCache::Source* tex, float rtscale,
	float texscale, float sx, float sy, bool no_rt)
{
	using namespace ForjaGsRepeat;
	ForjaRepTable& table = *m_forja_rep_table;
	ForjaRepNow& n = m_forja_rep_now;
	n.ctx_post = m_cached_ctx;
	n.rtscale = rtscale;
	n.texscale = texscale;
	n.sx = sx;
	n.sy = sy;
	n.rt_no = no_rt;
	n.decal_fix = m_orbis_decal_fix;
	// The 183's list (ForjaAbCaptureNow, why 1-12) and what the short way never does.
	const bool objects = rt && rt == n.rt && (tex != nullptr) != n.bare && tex == n.src && ds == n.ds;
	u64 no = n.not_kept;
	no |= static_cast<u64>(static_cast<bool>((tex == nullptr) != n.bare || tex != n.src)) << 19; // tex
	no |= static_cast<u64>(static_cast<bool>(!rt || rt != n.rt)) << 20; // rt_other
	no |= static_cast<u64>(static_cast<bool>(ds != n.ds)) << 21; // ds_other
	no |= static_cast<u64>(static_cast<bool>(g_gs_device->IsDSInRTActive())) << 22; // ds_in_rt
	no |= static_cast<u64>(static_cast<bool>(m_conf.vs.expand != GSHWDrawConfig::VSExpand::None || m_conf.line_expand)) << 23; // expand
	no |= static_cast<u64>(static_cast<bool>(m_conf.topology != GSHWDrawConfig::Topology::Triangle || m_conf.indices_per_prim != 3)) << 24; // topology
	// 340: the second alpha pass is part of the configuration (its selectors, masks and reference, all of them compared): only one with a
	// barrier of its own stays out.
	no |= static_cast<u64>(static_cast<bool>(m_conf.alpha_second_pass.enable && (m_conf.alpha_second_pass.require_one_barrier || m_conf.alpha_second_pass.require_full_barrier))) << 25; // second_pass
	no |= static_cast<u64>(static_cast<bool>(m_conf.blend_multi_pass.enable)) << 26; // multi_pass
	no |= static_cast<u64>(static_cast<bool>(m_conf.require_full_barrier)) << 27; // full_barrier
	no |= static_cast<u64>(static_cast<bool>(m_conf.require_one_barrier)) << 28; // one_barrier
	no |= static_cast<u64>(static_cast<bool>(m_conf.drawlist != nullptr)) << 29; // drawlist
	no |= static_cast<u64>(static_cast<bool>(m_conf.ps.ab || m_conf.vs.ab)) << 30; // ab
	no |= static_cast<u64>(static_cast<bool>(m_conf.IsFeedbackLoopRT(m_conf.ps) || m_conf.ps.tex_is_fb || m_conf.IsFeedbackLoopDepth(m_conf.ps))) << 31; // feedback
	no |= static_cast<u64>(static_cast<bool>(m_conf.destination_alpha != GSHWDrawConfig::DestinationAlphaMode::Off)) << 32; // dest_alpha
	no |= static_cast<u64>(static_cast<bool>(m_conf.ps.HasColorROV() || m_conf.ps.HasDepthROV())) << 33; // rov
	// 338 in the app: automatic_lod is set on every triangle draw without manual mipmaps (EmulateTextureSampler), so it says nothing by
	// itself; the generated chain is brought up to date by the short way too. 340: nor manual_lod when the whole chain was uploaded with
	// the texture (the hash cache's). 571: nor with the game's own levels uploaded one by one: ForjaRepLook asks for each draw's.
	no |= static_cast<u64>(static_cast<bool>(m_conf.ps.manual_lod && !(tex && (tex->m_from_hash_cache || GSConfig.HWMipmap)))) << 34; // auto_lod
	// 340: a target with its alpha scaled can be kept when the draw finds it scaled and leaves it so. One that scales it, or puts it back,
	// draws over the whole target first (rt_swapped: its texture is another one).
	no |= static_cast<u64>(static_cast<bool>(m_conf.ps.rta_source_correction || (rt && rt->m_rt_alpha_scale != n.rt_scaled_pre))) << 35; // rta
	no |= static_cast<u64>(static_cast<bool>(rt && rt->m_valid.rintersect(m_r).eq(rt->m_valid))) << 36; // cover
	no |= static_cast<u64>(static_cast<bool>(m_conf.colclip_mode != GSHWDrawConfig::ColClipMode::NoModify || g_gs_device->GetColorClipTexture())) << 37; // colclip
	no |= static_cast<u64>(static_cast<bool>(m_conf.tex != (tex ? tex->m_texture : nullptr))) << 38; // conf_tex
	no |= static_cast<u64>(static_cast<bool>(m_conf.pal != (tex ? tex->m_palette : nullptr))) << 39; // conf_pal
	no |= static_cast<u64>(static_cast<bool>(m_conf.tex2 || m_conf.pal2)) << 40; // tex2
	no |= static_cast<u64>(static_cast<bool>(!rt || m_conf.rt != rt->m_texture)) << 41; // conf_rt
	no |= static_cast<u64>(static_cast<bool>(m_conf.ds != (ds ? ds->m_texture : nullptr))) << 42; // conf_ds
	no |= static_cast<u64>(static_cast<bool>(m_channel_shuffle_width != 0)) << 43; // shuffle_width
	no |= static_cast<u64>(static_cast<bool>(m_using_temp_z)) << 44; // temp_z
	no |= static_cast<u64>(static_cast<bool>(m_cached_ctx.TEX0.U64 != m_context->TEX0.U64)) << 45; // tex0
	no |= static_cast<u64>(static_cast<bool>(rt && rt->m_texture != n.rt_tex_pre)) << 46; // rt_swapped
	// The objects' part of the key as the whole way leaves them: a draw that changes it (another TEX0 or size) would not find itself again.
	bool moved = false;
	if (objects)
	{
		u64 k[kForjaRepKeys];
		ForjaRepObjects(k, rt, ds, tex);
		moved = std::memcmp(&k[KeyRegion], &n.key[KeyRegion], sizeof(u64) * (kForjaRepKeys - KeyRegion)) != 0;
	}
	no |= static_cast<u64>(moved) << 47; // moved
	no |= static_cast<u64>(objects && !ForjaRepAlphaSame(n, rt, ds)) << 48; // alpha
	// 685 in the app: a blend, or a channel written in part, that the shader works out reading the target it draws on. All of it is in the configuration
	// (the selectors and require_one_barrier, compared with the rest): the device gives the barrier and the target to read from that. What picks it is in the
	// key when the overlap is (n.overlap). Not the ones that read the depth, or the target as a texture, nor a joined draw's preparations.
	const bool reads_target = m_conf.require_one_barrier && !m_conf.require_full_barrier && !m_conf.drawlist && n.overlap && !m_forja_ab_capture &&
		g_forja_rep_reads.load(std::memory_order_relaxed) != 0 && !s_forja_rep_reads_off && m_conf.ps.IsFeedbackLoopRT() && !m_conf.ps.tex_is_fb &&
		m_conf.tex_hazard == GSHWDrawConfig::TEX_HAZARD_NONE && !m_conf.IsFeedbackLoopDepth(m_conf.ps) && !m_conf.alpha_second_pass.require_full_barrier &&
		(!m_conf.alpha_second_pass.enable || !m_conf.IsFeedbackLoopDepth(m_conf.alpha_second_pass.ps)) && g_gs_device->Features().texture_barrier;
	if (reads_target)
		no &= ~((1ull << 25) | (1ull << 28) | (1ull << 31));
	if (m_forja_funde_on) // 579 in the app: how it would have been drawn alone doesn't matter: the second pass, the barriers, the target read
		no &= ~((1ull << 25) | (1ull << 26) | (1ull << 27) | (1ull << 28) | (1ull << 29) | (static_cast<u64>(!m_conf.ps.tex_is_fb) << 31));
	if (m_forja_rep_check)
	{
		m_forja_rep_check = false;
		g_forja_rep_n[Checked]++;
		g_forja_rep_ab_n[Checked] += m_forja_ab_capture;
		ForjaRepSlot& kept = table.slots[m_forja_rep_slot];
		int diff = kept.nothing ? -2 - StWholeWay : ForjaRepCompare(kept, n, rt, ds, tex); // 687: nothing was drawn with it, and now it is
		if (diff == -1 && !ForjaRepValidSame(rt, ds))
			diff = -2 - StValid;
		if (diff == -1 && !ForjaRepAreaSame())
			diff = -2 - StArea;
		if (diff == -1 && (no & (1ull << 48)))
			diff = -2 - StAlpha;
		if (diff == -1 && no != 0)
			diff = -2 - StWholeWay;
		if (diff == -1)
		{
			kept.checked = true;
			g_forja_rep_n[Verified]++; // the same as the kept one: that one stays
			g_forja_rep_ab_n[Verified] += m_forja_ab_capture;
		}
		else
			ForjaRepMismatch(diff, false);
		return;
	}
	if (no != 0)
	{
		g_forja_rep_n[NotSaved]++;
		g_forja_rep_ab_n[NotSaved] += m_forja_ab_capture;
		if ((no & (no - 1)) == 0)
			g_forja_rep_not_kept_only[__builtin_ctzll(no)]++;
		for (u64 left = no; left != 0; left &= left - 1)
		{
			g_forja_rep_not_kept[__builtin_ctzll(left)]++;
			g_forja_rep_ab_not_kept[__builtin_ctzll(left)] += m_forja_ab_capture;
		}
		return;
	}
	ForjaRepKeep(rt, reads_target, false);
}

// 687 in the app: DrawPrims leaves a draw that in the end writes neither colour nor depth (a blend whose result is what was there, with the depth
// masked: 24,000 of Most Wanted's 119,000 draws), after working all of it out. What it left is compared, or kept: the short way then does only what
// Draw does around it, to the cache and to the targets. Which ones are those is in the key, as the rest of the configuration.
__noinline void GSRendererHW::ForjaRepNothing(GSTextureCache::Target* rt, GSTextureCache::Target* ds, GSTextureCache::Source* tex)
{
	using namespace ForjaGsRepeat;
	ForjaRepTable& table = *m_forja_rep_table;
	ForjaRepNow& n = m_forja_rep_now;
	if (m_forja_rep_check ? !table.slots[m_forja_rep_slot].nothing : (s_forja_rep_nothing_off || g_forja_rep_nothing.load(std::memory_order_relaxed) == 0))
		return; // a check of one that does draw: lost (ForjaRepCommit)
	n.ctx_post = m_cached_ctx;
	n.rtscale = n.texscale = n.sx = n.sy = 0.0f;
	n.rt_no = true;
	n.decal_fix = 0;
	bool same = n.not_kept == 0 && rt && rt == n.rt && ds == n.ds && tex == n.src && (tex != nullptr) != n.bare && !m_using_temp_z &&
		rt->m_texture == n.rt_tex_pre && rt->m_rt_alpha_scale == n.rt_scaled_pre && !rt->m_valid.rintersect(m_r).eq(rt->m_valid) && !m_texture_shuffle &&
		!m_channel_shuffle && m_channel_shuffle_width == 0 && m_conf.colclip_mode == GSHWDrawConfig::ColClipMode::NoModify && !g_gs_device->GetColorClipTexture() &&
		!g_gs_device->IsDSInRTActive() && !m_forja_ab_capture && !m_forja_ab.used && !m_forja_funde_light && !m_forja_funde_on;
	if (same)
	{
		u64 k[kForjaRepKeys];
		ForjaRepObjects(k, rt, ds, tex);
		same = std::memcmp(&k[KeyRegion], &n.key[KeyRegion], sizeof(u64) * (kForjaRepKeys - KeyRegion)) == 0 && ForjaRepAlphaSame(n, rt, ds, true);
	}
	if (m_forja_rep_check)
	{
		m_forja_rep_check = false;
		g_forja_rep_n[Checked]++;
		ForjaRepSlot& kept = table.slots[m_forja_rep_slot];
		int diff = same ? ForjaRepCompare(kept, n, rt, ds, tex) : -2 - StWholeWay;
		if (diff == -1 && !ForjaRepValidSame(rt, ds))
			diff = -2 - StValid;
		if (diff == -1)
		{
			kept.checked = true;
			g_forja_rep_n[Verified]++;
		}
		else
			ForjaRepMismatch(diff, false);
	}
	else if (same)
		ForjaRepKeep(rt, false, true);
	else
		g_forja_rep_n[NotSaved]++;
}

// This draw (m_forja_rep_now and m_conf) in the table.
void GSRendererHW::ForjaRepKeep(const GSTextureCache::Target* rt, bool reads_target, bool nothing)
{
	using namespace ForjaGsRepeat;
	ForjaRepTable& table = *m_forja_rep_table;
	const ForjaRepNow& n = m_forja_rep_now;
	// A free place in its set, else the one used longest ago.
	const u32 set_i = static_cast<u32>(n.hash) & (kForjaRepSets - 1);
	const u32 tag = static_cast<u32>(n.hash >> 32) | 1;
	ForjaRepTable::Set& set = table.sets[set_i];
	u32 way = 0;
	for (u32 w = 0; w < kForjaRepWays; w++)
	{
		if (set.tag[w] == 0)
		{
			way = w;
			break;
		}
		if (m_forja_rep_clock - set.used[w] > m_forja_rep_clock - set.used[way])
			way = w;
	}
	const u32 slot = set_i * kForjaRepWays + way;
	ForjaRepSlot& s = table.slots[slot];
	// 579 in the app: the configuration, in parts. RenderHW changes the reference for the second alpha pass.
	const bool own_level = !nothing && m_conf.ps.manual_lod;
	const bool second_pass = !nothing && m_conf.alpha_second_pass.enable;
	alignas(16) static constexpr u8 none[sizeof(GSHWDrawConfig)] = {}; // 687: there is no configuration
	GSHWDrawConfig::PSConstantBuffer cb_ps;
	std::memcpy(static_cast<void*>(&cb_ps), nothing ? static_cast<const void*>(none) : &m_conf.cb_ps, sizeof(cb_ps));
	if (own_level)
		cb_ps.LODParams.w = 0.0f;
	const int conf = table.confs.Take(nothing ? static_cast<const void*>(none) : reinterpret_cast<const char*>(&m_conf) + ForjaKeptConf::kFrom);
	const int vs = table.vs.Take(nothing ? static_cast<const void*>(none) : &m_conf.cb_vs);
	const int ps = table.ps.Take(&cb_ps);
	if (second_pass)
		cb_ps.FogColor_AREF.a = m_conf.alpha_second_pass.ps_aref;
	const int ps2 = table.ps.Take(&cb_ps);
	if ((conf | vs | ps | ps2) < 0) // no room: not kept
	{
		table.Drop(conf, vs, ps, ps2);
		g_forja_rep_n[NotSaved]++;
		return;
	}
	if (set.tag[way] != 0)
	{
		g_forja_rep_n[Evicted]++;
		table.Drop(s);
		ForjaRepBriefDrop(slot); // 592
	}
	else
		table.kept++;
	std::memcpy(s.key, n.key, sizeof(s.key));
	s.ctx_pre = n.ctx_pre;
	s.ctx_post = n.ctx_post;
	s.rtscale = n.rtscale;
	s.texscale = n.texscale;
	s.sx = n.sx;
	s.sy = n.sy;
	s.fm = n.fm;
	s.zm = n.zm;
	s.decal_fix = n.decal_fix;
	s.no_rt = n.no_rt;
	s.no_ds = n.no_ds;
	s.rt_no = n.rt_no;
	s.can_expand = n.can_expand;
	s.checked = false;
	s.own_level = own_level;
	s.reads_target = reads_target;
	g_forja_rep_n[SavedReads] += reads_target;
	s.bare = n.bare;
	s.nothing = nothing;
	g_forja_rep_n[SavedNothing] += nothing;
	g_forja_rep_n[SavedBare] += n.bare;
	s.reg = static_cast<u16>(n.reg_hash & (std::size(table.regs) - 1));
	s.order_at = 0;
	s.seen_src = nullptr;
	s.seen_tex = nullptr;
	s.conf = static_cast<u16>(conf);
	s.vs = static_cast<u16>(vs);
	s.ps = static_cast<u16>(ps);
	s.ps2 = static_cast<u16>(ps2);
	s.made[0] = table.confs.Made(s.conf);
	s.made[1] = table.vs.Made(s.vs);
	s.made[2] = table.ps.Made(s.ps);
	set.tag[way] = tag;
	set.used[way] = m_forja_rep_clock;
	auto& reg = table.regs[n.reg_hash & (std::size(table.regs) - 1)];
	if (reg.tag != (static_cast<u32>(n.reg_hash >> 32) | 1))
		reg.cold = reg.from_target = 0;
	reg.tag = static_cast<u32>(n.reg_hash >> 32) | 1;
	reg.slot = slot + 1;
	auto& no_keep = table.no_keep[(n.hash >> 8) & (std::size(table.no_keep) - 1)];
	if (no_keep.tag == tag)
		no_keep.tag = 0;
	g_forja_rep_n[Saved]++;
	g_forja_rep_ab_n[Saved] += m_forja_ab_capture;
	g_forja_rep_n[SavedSecondPass] += second_pass;
	g_forja_rep_n[SavedRta] += rt->m_rt_alpha_scale ? 1 : 0;
	g_forja_rep_kept_now = table.kept;
}

// -1 the same; >= 0 the first configuration byte that differs; <= -2 the state that differs (ForjaGsRepeat::StateField).
int GSRendererHW::ForjaRepCompare(const ForjaRepSlot& s, const ForjaRepNow& n, GSTextureCache::Target* rt, GSTextureCache::Target* ds,
	GSTextureCache::Source* tex)
{
	using namespace ForjaGsRepeat;
	int first = -1;
	alignas(16) char a[sizeof(GSHWDrawConfig)]; // 579 in the app: its parts together
	std::memcpy(a + ForjaKeptConf::kFrom, m_forja_rep_table->confs.At(s.conf).conf, ForjaKeptConf::kBytes);
	std::memcpy(a + offsetof(GSHWDrawConfig, cb_vs), &m_forja_rep_table->vs.At(s.vs).cb, ForjaKeptVS::kBytes);
	std::memcpy(a + offsetof(GSHWDrawConfig, cb_ps), &m_forja_rep_table->ps.At(s.ps).cb, ForjaKeptPS::kBytes);
	if (s.own_level) // as the short way does
	{
		const float level = static_cast<float>(n.lod.y);
		std::memcpy(a + offsetof(GSHWDrawConfig, cb_ps) + offsetof(GSHWDrawConfig::PSConstantBuffer, LODParams) + sizeof(float) * 3, &level, sizeof(level));
	}
	const char* const b = reinterpret_cast<const char*>(&m_conf);
	const size_t from = reinterpret_cast<const char*>(&m_conf.topology) - b;
	const size_t to = reinterpret_cast<const char*>(&m_conf.colclip_mode) - b;
	for (size_t i = from; i < to && !s.nothing; i++)
	{
		if (a[i] != b[i])
		{
			if (i < static_cast<size_t>(kDiffSlots))
				g_forja_rep_diff_bytes[i]++;
			if (first < 0)
				first = static_cast<int>(i);
		}
	}
	if (first >= 0)
		return first;
	// The objects found in the cheap way are the ones Draw's lookups came to.
	if ((tex == nullptr) != n.bare || n.src != tex || !rt || n.rt != rt || n.ds != ds || m_conf.tex != (tex ? tex->m_texture : nullptr) ||
		m_conf.pal != (tex ? tex->m_palette : nullptr) ||
		m_conf.rt != rt->m_texture || m_conf.ds != (ds ? ds->m_texture : nullptr) || m_conf.tex2 || m_conf.pal2)
		return -2 - StTargets;
	// TEX0's addresses and the palette's load mode are not in the key: they can differ.
	// 543 in the app: nor the bits the GS doesn't have (TEXA, TEST and ZBUF; the key has the others). A game that leaves something else in them had the short
	// way off for the whole session after one draw: Ace Combat (13,000 repeated draws a second the long way), Budokai 3, Over the Hedge (2026-12-26).
	const auto ctx_same = [bare = n.bare](HWCachedCtx x, HWCachedCtx y) {
		u64 raw[6];
		const u64 all[6] = {x.TEX0.U64 ^ y.TEX0.U64, x.TEXA.U64 ^ y.TEXA.U64, x.CLAMP.U64 ^ y.CLAMP.U64, x.TEST.U64 ^ y.TEST.U64, x.FRAME.U64 ^ y.FRAME.U64,
			x.ZBUF.U64 ^ y.ZBUF.U64};
		static_assert(sizeof(HWCachedCtx) == sizeof(all));
		static constexpr u64 counts[6] = {~kForjaRepTex0Live, TEXA_REG_MASK, ~0ull, 0xffffffffull, ~0ull, 0x1ffffffffull};
		u64 any = 0;
		for (u32 i = 0; i < 6; i++)
			any |= raw[i] = bare && i < 3 ? 0 : all[i] & counts[i]; // 686 in the app: the texture's three
		if (any == 0) [[likely]]
			return true;
		static u32 s_told = 0;
		if (s_told < 4)
		{
			s_told++;
			ProbeLog("GS repeated draw (543): the registers differ: tex0=%llx texa=%llx clamp=%llx test=%llx frame=%llx zbuf=%llx\n", static_cast<unsigned long long>(raw[0]),
				static_cast<unsigned long long>(raw[1]), static_cast<unsigned long long>(raw[2]), static_cast<unsigned long long>(raw[3]),
				static_cast<unsigned long long>(raw[4]), static_cast<unsigned long long>(raw[5]));
		}
		return false;
	};
	if (!ctx_same(s.ctx_pre, n.ctx_pre))
		return -2 - StCtxPre;
	if (!ctx_same(s.ctx_post, n.ctx_post))
		return -2 - StCtxPost;
	if (s.fm != n.fm || s.zm != n.zm || s.no_rt != n.no_rt || s.no_ds != n.no_ds || s.can_expand != n.can_expand ||
		n.target_scale != rt->GetScale() || s.rt_no != n.rt_no)
		return -2 - StMasks;
	if (n.key[KeyRtTex0] != rt->m_TEX0.U64 || n.key[KeyDsTex0] != (ds ? ds->m_TEX0.U64 : 0))
		return -2 - StTargetTex0;
	if (s.rtscale != n.rtscale || s.texscale != n.texscale || s.sx != n.sx || s.sy != n.sy)
		return -2 - StSizes;
	if (s.decal_fix != n.decal_fix || m_lod.x != n.lod.x || m_lod.y != n.lod.y)
		return -2 - StOther;
	return -1;
}

// A check that came out the same otherwise: what the short way's validity part (ForjaRepFast) would leave in the targets' valid and
// drawn areas, worked out from what they were as the draw began, against what the whole way left before DrawPrims (Draw's end does
// the same on both ways).
bool GSRendererHW::ForjaRepValidSame(const GSTextureCache::Target* rt, const GSTextureCache::Target* ds) const
{
	const HWCachedCtx& c = m_forja_rep_now.ctx_pre;
	const GSVector4i r = m_forja_rep_now.r_begin;
	const auto same = [&](const GSTextureCache::Target* t, int i, bool rt_way, bool update) {
		GSVector4i v = m_forja_rep_chk_valid[i];
		GSVector4i d = m_forja_rep_chk_drawn[i];
		const GSVector4i unscaled = t->GetUnscaledRect();
		if (!v.eq(GSVector4i::zero())) // ResizeValidity
		{
			const GSVector4i resize = rt_way ? v.rintersect(unscaled) : unscaled;
			v = v.rintersect(resize);
			d = d.rintersect(resize);
		}
		d = d.rintersect(unscaled); // ResizeDrawn
		if (v.eq(GSVector4i::zero())) // UpdateValidity
			v = r;
		else if (update)
			v = v.runion(r);
		if (d.rempty()) // UpdateDrawn
			d = r.rintersect(v);
		else if (update)
			d = d.runion(r);
		return v.eq(t->m_valid) && d.eq(t->m_drawn_since_read);
	};
	if (!rt)
		return false;
	const GSLocalMemory::psm_t& frame_psm = GSLocalMemory::m_psm[c.FRAME.PSM];
	const bool frame_masked = ((c.FRAME.FBMSK & frame_psm.fmsk) == frame_psm.fmsk) ||
		(c.TEST.ATE && c.TEST.ATST == ATST_NEVER && !(c.TEST.AFAIL & AFAIL_FB_ONLY));
	return same(rt, 0, true, !frame_masked) && (!ds || same(ds, 1, false, !c.ZBUF.ZMSK));
}

// 330: the same for what is drawn: the scissor, the area and the vertices. (HandleFlatShadedVertices can write the vertices again, one
// per index, on both ways: then only the indices' count is looked at. The area read from the texture only counts for a target.)
bool GSRendererHW::ForjaRepAreaSame() const
{
	return m_conf.scissor.eq(m_forja_rep_chk_scissor) && m_conf.drawarea.eq(m_forja_rep_chk_area) && m_conf.verts == m_vertex->buff &&
		m_conf.indices == m_index->buff && m_conf.nverts == m_vertex->next && m_conf.nindices == m_index->tail &&
		m_index->tail == m_forja_rep_chk_tail && (m_vertex->next != m_forja_rep_chk_next || ForjaRepXyz() == m_forja_rep_chk_xyz);
}

// 330: the same for the targets' alpha ranges: the short way's, from what they were as the draw began, against the whole way's (put back
// after). The configuration's bytes came out the same, or are the ones about to be kept: m_conf is the kept draw's.
bool GSRendererHW::ForjaRepAlphaSame(const ForjaRepNow& n, GSTextureCache::Target* rt, GSTextureCache::Target* ds, bool nothing)
{
	GSTextureCache::Target* const targets[2] = {rt, ds};
	int whole[2][3] = {};
	for (int t = 0; t < 2; t++)
	{
		if (!targets[t])
			continue;
		whole[t][0] = targets[t]->m_alpha_min;
		whole[t][1] = targets[t]->m_alpha_max;
		whole[t][2] = static_cast<int>(targets[t]->m_alpha_range);
		targets[t]->m_alpha_min = m_forja_rep_chk_alpha[t][0];
		targets[t]->m_alpha_max = m_forja_rep_chk_alpha[t][1];
		targets[t]->m_alpha_range = m_forja_rep_chk_alpha[t][2] != 0;
	}
	const GSVertexTrace::VertexAlpha alpha = m_vt.m_alpha;
	const HWCachedCtx ctx = m_cached_ctx;
	m_cached_ctx = n.ctx_pre;
	m_vt.m_alpha = n.alpha;
	ForjaRepAlphas(rt, ds, nothing);
	m_cached_ctx = ctx;
	m_vt.m_alpha = alpha;
	bool same = true;
	for (int t = 0; t < 2; t++)
	{
		if (!targets[t])
			continue;
		same &= targets[t]->m_alpha_min == whole[t][0] && targets[t]->m_alpha_max == whole[t][1] &&
			static_cast<int>(targets[t]->m_alpha_range) == whole[t][2];
		targets[t]->m_alpha_min = whole[t][0];
		targets[t]->m_alpha_max = whole[t][1];
		targets[t]->m_alpha_range = whole[t][2] != 0;
	}
	return same;
}

// A check that came out different (or never reached its comparison: lost). Modes 2/3 stop using the short way for the session.
void GSRendererHW::ForjaRepMismatch(int diff, bool lost)
{
	using namespace ForjaGsRepeat;
	g_forja_rep_n[lost ? CheckLost : Mismatches]++;
	if (g_forja_rep_first_diff == -1)
		g_forja_rep_first_diff = diff;
	if (!lost && m_forja_rep_table && m_forja_rep_slot >= 0 && m_forja_rep_table->slots[m_forja_rep_slot].reads_target) // 685 in the app: only these stop
	{
		s_forja_rep_reads_off = true;
		m_forja_rep_slot = -1;
		ForjaRepForget();
		ProbeLog("GS repeated draw (685): one that reads its target differs (%d, draw %llu): those go the whole way for this session\n", diff,
			static_cast<unsigned long long>(s_n));
		return;
	}
	if (!lost && m_forja_rep_table && m_forja_rep_slot >= 0 && m_forja_rep_table->slots[m_forja_rep_slot].nothing) // 687 in the app: the same
	{
		s_forja_rep_nothing_off = true;
		m_forja_rep_slot = -1;
		ForjaRepForget();
		ProbeLog("GS repeated draw (687): one that draws nothing differs (%d, draw %llu): those go the whole way for this session\n", diff,
			static_cast<unsigned long long>(s_n));
		return;
	}
	if (!lost && m_forja_rep_table && m_forja_rep_slot >= 0 && m_forja_rep_table->slots[m_forja_rep_slot].bare) // 686 in the app: the same
	{
		s_forja_rep_bare_off = true;
		m_forja_rep_slot = -1;
		ForjaRepForget();
		ProbeLog("GS repeated draw (686): one without a texture differs (%d, draw %llu): those go the whole way for this session\n", diff,
			static_cast<unsigned long long>(s_n));
		return;
	}
	if (m_forja_rep_table && m_forja_rep_slot >= 0) // that one is dropped
	{
		ForjaRepPay(); // 579 in the app
		ForjaRepTable::Set& set = m_forja_rep_table->sets[m_forja_rep_slot / kForjaRepWays];
		if (set.tag[m_forja_rep_slot % kForjaRepWays] != 0)
		{
			set.tag[m_forja_rep_slot % kForjaRepWays] = 0;
			ForjaRepBriefDrop(static_cast<u32>(m_forja_rep_slot)); // 592
			m_forja_rep_table->Drop(m_forja_rep_table->slots[m_forja_rep_slot]); // 579 in the app
			g_forja_rep_kept_now = --m_forja_rep_table->kept;
		}
		m_forja_rep_slot = -1;
	}
	// 377 in the app: a check that never reached its comparison is not a different draw. The whole way found nothing to draw that time; one
	// in 740,000 draws turned the short way off for the whole session (46 to 35 FPS in Shadow of the Colossus). That kept draw goes, as
	// above, the log says where the whole way left, and only many of them turn it off.
	if (lost)
	{
		static u32 s_lost = 0;
		s_lost = std::min<u32>(s_lost + 1, 100000);
		if (s_lost <= 12)
			ProbeLog("GS repeated draw (322): a check never reached its comparison (377): the whole way left at line %u (draw %llu, %u so far, tex %x fb %x "
					 "z %x)\n", m_forja_rep_left_at, static_cast<unsigned long long>(s_n), s_lost, m_cached_ctx.TEX0.TBP0, m_cached_ctx.FRAME.Block(),
				m_cached_ctx.ZBUF.Block());
		if (static_cast<u64>(s_lost) < 16 + g_forja_rep_n[Checked] / 512)
			return;
	}
	if (g_forja_gs_rep_mode.load(std::memory_order_relaxed) >= 2 && !g_forja_rep_off)
	{
		g_forja_rep_off = true;
		if (diff >= 0)
		{
			char field[48];
			ForjaGsRepeatField(static_cast<u32>(diff), field, sizeof(field));
			ProbeLog("GS repeated draw (322): config differs at byte 0x%x (%s, draw %llu): short way off for this session, it keeps measuring\n",
				diff, field, static_cast<unsigned long long>(s_n));
		}
		else
			ProbeLog("GS repeated draw (322): %s differs%s (draw %llu): short way off for this session, it keeps measuring\n",
				kStateNames[-2 - diff], lost ? " (the check never reached its comparison)" : "", static_cast<unsigned long long>(s_n));
	}
}

// The name of the GSHWDrawConfig field a compared byte belongs to (for the log; any thread).
void ForjaGsRepeatField(u32 off, char* out, size_t size)
{
	static const GSHWDrawConfig layout = {};
	const char* const base = reinterpret_cast<const char*>(&layout);
	const struct
	{
		const char* name;
		const void* at;
	} fields[] = {
		{"topology", &layout.topology}, {"ps", &layout.ps}, {"vs", &layout.vs}, {"blend", &layout.blend}, {"sampler", &layout.sampler},
		{"sampler2", &layout.sampler2}, {"colormask", &layout.colormask}, {"depth", &layout.depth},
		{"require_one_barrier", &layout.require_one_barrier}, {"require_full_barrier", &layout.require_full_barrier},
		{"tex_hazard", &layout.tex_hazard}, {"alpha_test", &layout.alpha_test}, {"destination_alpha", &layout.destination_alpha},
		{"datm", &layout.datm}, {"line_expand", &layout.line_expand}, {"alpha_second_pass", &layout.alpha_second_pass},
		{"blend_multi_pass", &layout.blend_multi_pass}, {"cb_vs", &layout.cb_vs}, {"cb_ps", &layout.cb_ps},
		{"colclip_mode", &layout.colclip_mode},
	};
	const char* name = "?";
	u32 start = 0;
	for (const auto& f : fields)
	{
		const u32 at = static_cast<u32>(reinterpret_cast<const char*>(f.at) - base);
		if (at <= off)
		{
			name = f.name;
			start = at;
		}
	}
	std::snprintf(out, size, "%s+0x%x", name, off - start);
}

// The end of a followed Draw.
void GSRendererHW::ForjaRepCommit()
{
	if (m_forja_rep_check)
	{
		m_forja_rep_check = false;
		ForjaRepMismatch(-2 - ForjaGsRepeat::StWholeWay, true);
	}
	m_forja_rep_follow = false;
	m_forja_rep_pend = false;
}
#endif
