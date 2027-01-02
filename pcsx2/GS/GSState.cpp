// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#include "GS/ForjaClearOnce.h"
#include "GS/GSState.h"
#include <atomic> // 178 in the app
#include "GS/GSDump.h"
#include "GS/GSGL.h"
#include "GS/GSPerfMon.h"
#include "GS/GSUtil.h"
#include "ForjaGsTime.h" // "GS en la grafica" meter
#include "ForjaGsPhase.h" // 716 in the app
#include "ForjaGsPares.h" // 333 in the app (test version)
#include "ForjaGsRepeat.h" // 340 in the app: "Dibujo repetido" (ForjaAbFlush)
#include "ForjaParejo.h" // 569 in the app
#include "GS/ForjaGsFunde.h" // 579 in the app: "Juntar siempre"
#include "ForjaVerticesHechos.h" // 585 in the app

#include "common/Console.h"
#include "common/BitUtils.h"
#include "common/Path.h"
#include "common/StringUtil.h"

#include <algorithm>
#include <cfloat>
#include <fstream>
#include <sstream>
#include <iomanip>
#include <bit>

u64 GSState::s_n = 0;
u64 GSState::s_last_transfer_draw_n = 0;
u64 GSState::s_transfer_n = 0;
#if defined(PCSX2_PS4)
std::atomic<u32> g_forja_downloads{0}; // 481 in the app: the downloads the game has asked for (Gif_Unit.cpp), and the states loaded
#endif

static __fi bool IsAutoFlushEnabled()
{
	return GSIsHardwareRenderer() ? (GSConfig.UserHacks_AutoFlush != GSHWAutoFlushLevel::Disabled) : GSConfig.AutoFlushSW;
}

constexpr int GSState::GetSaveStateSize(int version)
{
	int size = 0;

	size += sizeof(STATE_VERSION);
	size += sizeof(m_env.PRIM);
	size += sizeof(m_env.PRMODECONT);
	size += sizeof(m_env.TEXCLUT);
	size += sizeof(m_env.SCANMSK);
	size += sizeof(m_env.TEXA);
	size += sizeof(m_env.FOGCOL);
	size += sizeof(m_env.DIMX);
	size += sizeof(m_env.DTHE);
	size += sizeof(m_env.COLCLAMP);
	size += sizeof(m_env.PABE);
	size += sizeof(m_env.BITBLTBUF);
	size += sizeof(m_env.TRXDIR);
	size += sizeof(m_env.TRXPOS);
	size += sizeof(m_env.TRXREG);
	size += sizeof(m_env.TRXREG); // obsolete

	for (int i = 0; i < 2; i++)
	{
		size += sizeof(m_env.CTXT[i].XYOFFSET);
		size += sizeof(m_env.CTXT[i].TEX0);
		size += sizeof(m_env.CTXT[i].TEX1);
		size += sizeof(m_env.CTXT[i].CLAMP);
		size += sizeof(m_env.CTXT[i].MIPTBP1);
		size += sizeof(m_env.CTXT[i].MIPTBP2);
		size += sizeof(m_env.CTXT[i].SCISSOR);
		size += sizeof(m_env.CTXT[i].ALPHA);
		size += sizeof(m_env.CTXT[i].TEST);
		size += sizeof(m_env.CTXT[i].FBA);
		size += sizeof(m_env.CTXT[i].FRAME);
		size += sizeof(m_env.CTXT[i].ZBUF);
	}

	size += sizeof(m_v.RGBAQ);
	size += sizeof(m_v.ST);
	size += sizeof(m_v.UV);
	size += sizeof(m_v.FOG);
	size += sizeof(m_v.XYZ);
	size += sizeof(GIFReg); // obsolete

	size += sizeof(m_tr.x);
	size += sizeof(m_tr.y);
	if (version >= 9)
	{
		size += sizeof(m_tr.w);
		size += sizeof(m_tr.h);
		size += sizeof(m_tr.m_blit);
		size += sizeof(m_tr.m_pos);
		size += sizeof(m_tr.m_reg);
		size += sizeof(m_tr.rect);
		size += sizeof(m_tr.total);
		size += sizeof(m_tr.start);
		size += sizeof(m_tr.end);
		size += sizeof(m_tr.write);
	}
	size += GSLocalMemory::m_vmsize;
	size += (sizeof(GIFPath::tag) + sizeof(GIFPath::reg)) * 4 /* std::size(GSState::m_path) */; // std::size won't work without an instance.
	size += sizeof(m_q);

	return size;
}

std::atomic<int> ForjaClearOnce::g_mode{0}; // 378 in the app, "Borrado una vez" (ps4/vm/main.cpp sets it)
std::atomic<int> ForjaSubidas::g_on{1}; // 579 in the app, "Subidas por contenido"
std::atomic<int> ForjaSubidas::g_lazy{1}; // 590 in the app, "Subidas perezosas"

GSState::GSState()
	: m_vt(this)
{
	// m_nativeres seems to be a hack. Unfortunately it impacts draw call number which make debug painful in the replayer.
	// Let's keep it disabled to ease debug.
	m_nativeres = GSConfig.UpscaleMultiplier == 1.0f;
	m_mipmap = GSConfig.Mipmap;

	s_n = 0;
	s_transfer_n = 0;


	memset(&m_v, 0, sizeof(m_v));
	memset(m_mem.m_vm8, 0, m_mem.m_vmsize);
	ForjaClearOnce::Reset(); // 378 in the app

	m_v.RGBAQ.Q = 1.0f;

	PRIM = &m_env.PRIM;
	//CSR->rREV = 0x20;
	m_env.PRMODECONT.AC = 1;

	ResetDrawBuffers();

	Reset(false);

	ResetHandlers();
}

#if defined(PCSX2_PS4)
// 335 in the app, "GS en dos hilos": the front. The draw counters are the renderer's.
GSState::GSState(ForjaNoMemory)
	: m_vt(this)
	, m_mem(GSLocalMemory::ForjaNoMemory())
{
	m_nativeres = GSConfig.UpscaleMultiplier == 1.0f;
	m_mipmap = GSConfig.Mipmap;
	_aligned_free(m_tr.buff); // an upload's bytes go in its packets
	m_tr.buff = nullptr;
	std::memset(&m_v, 0, sizeof(m_v));
	m_v.RGBAQ.Q = 1.0f;
	PRIM = &m_env.PRIM;
	m_env.PRMODECONT.AC = 1;
	ResetDrawBuffers();
	// Reset makes the draw buffers again without freeing these: the front is made once per game, 2.3 MB each time.
	void* const first[] = {m_vertex_buffers[0].buff, m_vertex_buffers[0].buff_copy, m_index_buffers[0].buff, m_vertex_buffers[1].buff,
		m_vertex_buffers[1].buff_copy, m_index_buffers[1].buff, m_vertex_buffers[2].buff, m_vertex_buffers[2].buff_copy, m_index_buffers[2].buff};
	static_assert(std::size(first) == MAX_DRAW_BUFFERS * 3);
	Reset(false);
	for (void* const p : first)
		_aligned_free(p);
	ForjaSyncHandlers();
}

void GSState::ForjaSyncHandlers()
{
	const u32 now = (IsAutoFlushEnabled() ? 1u : 0u) | (GSConfig.UserHacks_ForceEvenSpritePosition ? 2u : 0u);
	if (now == m_forja_handlers)
		return;
	m_forja_handlers = now;
	ResetHandlers();
}
#endif

GSState::~GSState()
{
	for (int i = 0; i < MAX_DRAW_BUFFERS; i++)
	{
		if (m_index_buffers[i].buff)
			_aligned_free(m_index_buffers[i].buff);
		if (m_vertex_buffers[i].buff)
			_aligned_free(m_vertex_buffers[i].buff);
		if (m_vertex_buffers[i].buff_copy)
			_aligned_free(m_vertex_buffers[i].buff_copy);
	}
	if (m_draw_vertex.buff)
		_aligned_free(m_draw_vertex.buff);
	if (m_draw_index.buff)
		_aligned_free(m_draw_index.buff);
}

std::string GSState::GetDrawDumpPath(const char* format, ...)
{
	std::va_list ap;
	va_start(ap, format);
	const std::string& base = GSIsHardwareRenderer() ? GSConfig.HWDumpDirectory : GSConfig.SWDumpDirectory;
	std::string ret(Path::Combine(base, StringUtil::StdStringFromFormatV(format, ap)));
	va_end(ap);
	return ret;
}

// 569 in the app, "Parejo": which blocks of the GS memory have something that the game drew. What a console has there depends on its resolution
// and on what its GPU could do (the CPU's own draws, the clears), so a game that reads it (Dragon Ball does, in a fight) goes on by other cycles in
// each one. What the game itself sent, or copied from that, is the same everywhere. So a read with any drawn block gives zeros in all of them.
namespace ForjaDibujado
{
	static u32 s_bloques[GS_MAX_PAGES]; // a bit a block
	static u32 s_lecturas = 0, s_dibujadas = 0;

	static void Cero() { std::memset(s_bloques, 0, sizeof(s_bloques)); }

	static bool Hay(const GSOffset& off, const GSVector4i& r)
	{
		bool hay = false;
		off.loopBlocks(r, [&hay](u32 bloque) { hay |= ((s_bloques[(bloque % GS_MAX_BLOCKS) >> 5] >> (bloque & 31)) & 1) != 0; });
		return hay;
	}

	// By pages: more than what it draws, but quick and the same everywhere.
	static void Dibujo(const GSOffset& off, const GSVector4i& r)
	{
		off.loopPages(r, [](u32 pagina) { s_bloques[pagina % GS_MAX_PAGES] = ~0u; });
	}

	// The game sent (or copied) a picture: only the blocks that it fills are its own now.
	static void Entero(const GSOffset& off, u32 psm, const GSVector4i& r, bool dibujado)
	{
		if (dibujado)
		{
			off.loopBlocks(r, [](u32 bloque) { s_bloques[(bloque % GS_MAX_BLOCKS) >> 5] |= 1u << (bloque & 31); });
			return;
		}
		const GSLocalMemory::psm_t& p = GSLocalMemory::m_psm[psm];
		if (p.trbpp != p.bpp) // 24 bits, or the 4 or 8 of above: the rest of each block stays
			return;
		const GSVector4i dentro((r.x + p.bs.x - 1) & ~(p.bs.x - 1), (r.y + p.bs.y - 1) & ~(p.bs.y - 1), r.z & ~(p.bs.x - 1), r.w & ~(p.bs.y - 1));
		if (dentro.x < dentro.z && dentro.y < dentro.w)
			off.loopBlocks(dentro, [](u32 bloque) { s_bloques[(bloque % GS_MAX_BLOCKS) >> 5] &= ~(1u << (bloque & 31)); });
	}
} // namespace ForjaDibujado

void GSState::Reset(bool hardware_reset)
{
	if (hardware_reset)
		ForjaDibujado::Cero();
	Flush(GSFlushReason::RESET);

	// FIXME: bios logo not shown cut in half after reset, missing graphics in GoW after first FMV
	memset(&m_path, 0, sizeof(m_path));
	memset(&m_v, 0, sizeof(m_v));

	m_env.Reset();
	m_mem.m_clut.Reset();

	PRIM = &m_env.PRIM;

	UpdateContext();

	UpdateVertexKick();

	for (u32 i = 0; i < 2; i++)
	{
		m_env.CTXT[i].UpdateScissor();

		// What is this nonsense? Basically, GOW does a 32x448 draw after resetting the GS, thinking the PSM for the framebuffer is going
		// to be set to C24, therefore the alpha bits get left alone. Because of the reset, in PCSX2, it ends up as C32, and the TC gets
		// confused, leading to a later texture load using this render target instead of local memory. It's a problem because the game
		// uploads texture data on startup to the beginning of VRAM, and never overwrites it.
		//
		// In the software renderer, if we let the draw happen, it gets scissored to 1x1 (because the scissor is inclusive of the
		// upper bounds). This doesn't seem to destroy the chest texture, presumably it's further out in memory.
		//
		// Hardware test show that VRAM gets corrupted on CSR reset, but the first page remains intact. We're guessing this has something
		// to do with DRAM refresh, and perhaps the internal counters used for refresh also getting reset. We're obviously not going
		// to emulate this, but to work around the aforementioned issue, in the hardware renderers, we set the scissor to an out of
		// bounds value. This means that draws get skipped until the game sets a proper scissor up, which is definitely going to happen
		// after reset (otherwise it'd only ever render 1x1).
		//
		if (!hardware_reset && GSIsHardwareRenderer())
			m_env.CTXT[i].scissor.cull = GSVector4i::xffffffff();

		m_env.CTXT[i].offset.fb = m_mem.GetOffset(m_env.CTXT[i].FRAME.Block(), m_env.CTXT[i].FRAME.FBW, m_env.CTXT[i].FRAME.PSM);
		m_env.CTXT[i].offset.zb = m_mem.GetOffset(m_env.CTXT[i].ZBUF.Block(), m_env.CTXT[i].FRAME.FBW, m_env.CTXT[i].ZBUF.PSM);
		m_env.CTXT[i].offset.fzb4 = m_mem.GetPixelOffset4(m_env.CTXT[i].FRAME, m_env.CTXT[i].ZBUF);
	}

	UpdateScissor();

	m_vertex->head = 0;
	m_vertex->tail = 0;
	m_vertex->next = 0;
	m_index->tail = 0;
	m_scanmask_used = 0;
#if defined(PCSX2_PS4)
	ForjaAbReset();
	ForjaParesReset();
	m_forja_pares_written = true; // (a state loaded: the memory is another)
#endif
	m_texflush_flag = false;
	m_channel_shuffle = false;
	m_dirty_gs_regs = 0;
	m_backed_up_ctx = -1;

	memcpy(&m_prev_env, &m_env, sizeof(m_prev_env));

	ResetDrawBuffers();

	m_perfmon_draw.Reset();
	m_perfmon_frame.Reset();
}

template<bool auto_flush>
void GSState::SetPrimHandlers()
{
	m_forja_auto_flush = auto_flush; // 585
#define SetHandlerXYZ(P, auto_flush) \
	m_fpGIFPackedRegHandlerXYZ[P][0] = &GSState::GIFPackedRegHandlerXYZF2<P, 0, auto_flush>; \
	m_fpGIFPackedRegHandlerXYZ[P][1] = &GSState::GIFPackedRegHandlerXYZF2<P, 1, auto_flush>; \
	m_fpGIFPackedRegHandlerXYZ[P][2] = &GSState::GIFPackedRegHandlerXYZ2<P, 0, auto_flush>; \
	m_fpGIFPackedRegHandlerXYZ[P][3] = &GSState::GIFPackedRegHandlerXYZ2<P, 1, auto_flush>; \
	m_fpGIFRegHandlerXYZ[P][0] = &GSState::GIFRegHandlerXYZF2<P, 0, auto_flush>; \
	m_fpGIFRegHandlerXYZ[P][1] = &GSState::GIFRegHandlerXYZF2<P, 1, auto_flush>; \
	m_fpGIFRegHandlerXYZ[P][2] = &GSState::GIFRegHandlerXYZ2<P, 0, auto_flush>; \
	m_fpGIFRegHandlerXYZ[P][3] = &GSState::GIFRegHandlerXYZ2<P, 1, auto_flush>; \
	m_fpGIFPackedRegHandlerSTQRGBAXYZF2[P] = &GSState::GIFPackedRegHandlerSTQRGBAXYZF2<P, auto_flush>; \
	m_fpGIFPackedRegHandlerSTQRGBAXYZ2[P] = &GSState::GIFPackedRegHandlerSTQRGBAXYZ2<P, auto_flush>; \
	m_fpForjaVertices[P][0] = &GSState::ForjaVertices<P, auto_flush, false>; \
	m_fpForjaVertices[P][1] = &GSState::ForjaVertices<P, auto_flush, true>;

	SetHandlerXYZ(GS_POINTLIST, true);
	SetHandlerXYZ(GS_LINELIST, auto_flush);
	SetHandlerXYZ(GS_LINESTRIP, auto_flush);
	SetHandlerXYZ(GS_TRIANGLELIST, auto_flush);
	SetHandlerXYZ(GS_TRIANGLESTRIP, auto_flush);
	SetHandlerXYZ(GS_TRIANGLEFAN, auto_flush);
	SetHandlerXYZ(GS_SPRITE, auto_flush);
	SetHandlerXYZ(GS_INVALID, auto_flush);

#undef SetHandlerXYZ
}

static constexpr u32 NumIndicesForPrim(u32 prim)
{
	switch (prim)
	{
		case GS_POINTLIST:
		case GS_INVALID:
			return 1;
		case GS_LINELIST:
		case GS_SPRITE:
		case GS_LINESTRIP:
			return 2;
		case GS_TRIANGLELIST:
		case GS_TRIANGLESTRIP:
		case GS_TRIANGLEFAN:
			return 3;
		default:
			return 0;
	}
}

static constexpr u32 MaxVerticesForPrim(u32 prim)
{
	switch (prim)
	{
		// Four indices per 1 vertex.
		case GS_POINTLIST:
		case GS_INVALID:

		// Indices are shifted left by 2 to form quads.
		case GS_LINELIST:
		case GS_LINESTRIP:
			return (std::numeric_limits<u16>::max() / 4) - 4;

		// Four indices per two vertices.
		case GS_SPRITE:
			return (std::numeric_limits<u16>::max() / 2) - 2;

		case GS_TRIANGLELIST:
		case GS_TRIANGLESTRIP:
		case GS_TRIANGLEFAN:
		default:
			return (std::numeric_limits<u16>::max() - 3);
	}
}


void GSState::ResetDrawBufferIdx()
{
	int entry_ptr = 0;

	if (GSConfig.UserHacks_DrawBuffering && m_used_buffers_idx > 1)
	{
		for (int i = 0; i < m_used_buffers_idx; i++)
		{
			// There can be situations like VSync where it won't purge the draws, this is bad for us!
			if (m_index_buffers[i].tail > 0 || i == m_current_buffer_idx)
			{
				if (m_index_buffers[i].tail == 0)
					m_env_buffers[i].draw_rect = GSVector4i::zero();

				if (entry_ptr == i && (m_index_buffers[i].tail > 0 || i == m_current_buffer_idx))
				{
					entry_ptr++;
					continue;
				}

				memcpy(m_vertex_buffers[entry_ptr].buff, m_vertex_buffers[i].buff, sizeof(GSVertex) * m_vertex_buffers[i].tail);

				m_vertex_buffers[entry_ptr].head = m_vertex_buffers[i].head;
				m_vertex_buffers[entry_ptr].tail = m_vertex_buffers[i].tail;
				m_vertex_buffers[entry_ptr].next = m_vertex_buffers[i].next;

				memcpy(m_index_buffers[entry_ptr].buff, m_index_buffers[i].buff, sizeof(u16) * m_index_buffers[i].tail);
				m_index_buffers[entry_ptr].tail = m_index_buffers[i].tail;

				if (m_vertex_buffers[entry_ptr].tail != 0)
				{
					memcpy(m_vertex_buffers[entry_ptr].xy, m_vertex_buffers[i].xy, sizeof(m_vertex_buffers[i].xy));
					m_vertex_buffers[entry_ptr].xyhead = m_vertex_buffers[i].xyhead;
					m_vertex_buffers[entry_ptr].xy_tail = m_vertex_buffers[i].xy_tail;
				}
				else
				{
					m_vertex_buffers[entry_ptr].xy_tail = 0;
				}

				memcpy(&m_env_buffers[entry_ptr], &m_env_buffers[i], sizeof(m_env_buffers[i]));


				if (i == m_current_buffer_idx)
					m_current_buffer_idx = entry_ptr;

				entry_ptr++;
			}

			if (i != (entry_ptr - 1))
			{
				m_index_buffers[i].tail = 0;
				memset(&m_env_buffers[i], 0, sizeof(GSDrawBufferEnv));
				m_vertex_buffers[i].head = m_vertex_buffers[i].tail = m_vertex_buffers[i].next = 0;
				m_vertex_buffers[i].xy_tail = 0;
			}
		}
	}
		
	if (entry_ptr == 0)
	{
		m_used_buffers_idx = 1;
		m_current_buffer_idx = 0;
	}
	else
	{
		m_used_buffers_idx = std::max(1, entry_ptr);
	}

	m_index = &m_index_buffers[m_current_buffer_idx];
	m_vertex = &m_vertex_buffers[m_current_buffer_idx];

	if (m_index->tail == 0)
	{
		m_backed_up_ctx = -1;
		m_dirty_gs_regs = 0;
	}
	else
	{
		m_dirty_gs_regs = m_env_buffers[m_current_buffer_idx].m_dirty_regs;
		temp_draw_rect = m_env_buffers[m_current_buffer_idx].draw_rect;
	}
}


void GSState::ResetDrawBuffers()
{
	m_used_buffers_idx = 1;
	m_max_vertex_count = 0;

	for (int i = 0; i < MAX_DRAW_BUFFERS; i++)
	{
		memset(&m_index_buffers[i], 0, sizeof(GSIndexBuff));
		memset(&m_vertex_buffers[i], 0, sizeof(GSVertexBuff));
		memset(&m_env_buffers[i], 0, sizeof(GSDrawBufferEnv));
		m_env_buffers[i].m_dirty_regs = 0xffff;
		m_index = &m_index_buffers[i];
		m_vertex = &m_vertex_buffers[i];
		m_vertex_buffers[i].head = m_vertex_buffers[i].tail = m_vertex_buffers[i].next = 0;
	}

	GrowVertexBuffer();
	ResetDrawBufferIdx();
}

// exclude_current is used if there is a flush for a reason other than the normal context change.
void GSState::FlushBuffers(bool flush_base_only, bool use_flush_reason, GSFlushReason flush_reason)
{
	if (m_used_buffers_idx > 1)
	{
		const int current_idx = m_current_buffer_idx;
		bool restore_env = true;
		memcpy(&m_temp_env, &m_env, sizeof(m_env));

		const int max_flushes = flush_base_only ? 1 : m_used_buffers_idx;
		for (int i = 0; i < max_flushes; i++)
		{
			m_current_buffer_idx = i;
			
			m_index = &m_index_buffers[m_current_buffer_idx];
			m_vertex = &m_vertex_buffers[m_current_buffer_idx];
			m_backed_up_ctx = m_env_buffers[m_current_buffer_idx].m_backed_up_ctx;
			m_dirty_gs_regs = m_env_buffers[m_current_buffer_idx].m_dirty_regs;
			temp_draw_rect = m_env_buffers[m_current_buffer_idx].draw_rect;

			std::memcpy(&m_prev_env, &m_env_buffers[m_current_buffer_idx].m_env, 88);
			std::memcpy(&m_prev_env.CTXT[0], &m_env_buffers[m_current_buffer_idx].m_env.CTXT[0], 96);
			std::memcpy(&m_prev_env.CTXT[1], &m_env_buffers[m_current_buffer_idx].m_env.CTXT[1], 96);

			const int ctx = m_env_buffers[m_current_buffer_idx].m_backed_up_ctx;
			std::memcpy(&m_prev_env.CTXT[ctx].offset, &m_env_buffers[i].m_env.CTXT[ctx].offset, sizeof(m_env_buffers[i].m_env.CTXT[ctx].offset));
			std::memcpy(&m_prev_env.CTXT[ctx].scissor, &m_env_buffers[i].m_env.CTXT[ctx].scissor, sizeof(m_env_buffers[i].m_env.CTXT[ctx].scissor));
			
			if ((i + 1) < m_used_buffers_idx)
			{
				const int next_backed_ctx = m_env_buffers[m_current_buffer_idx + 1].m_backed_up_ctx;

				if (next_backed_ctx < 0)
					continue;

				std::memcpy(&m_env, &m_env_buffers[m_current_buffer_idx + 1].m_env, 88);
				std::memcpy(&m_env.CTXT[0], &m_env_buffers[m_current_buffer_idx + 1].m_env.CTXT[0], 96);
				std::memcpy(&m_env.CTXT[1], &m_env_buffers[m_current_buffer_idx + 1].m_env.CTXT[1], 96);
			}
			else if (restore_env)
				memcpy(&m_env, &m_temp_env, sizeof(m_env));

			if (use_flush_reason && (i == current_idx || flush_reason == VSYNC))
				FlushDraw(flush_reason);
			else
				FlushDraw(GSFlushReason::CONTEXTCHANGE);
		}

		// Restore the environment
		m_current_buffer_idx = current_idx;
		m_index = &m_index_buffers[m_current_buffer_idx];
		m_vertex = &m_vertex_buffers[m_current_buffer_idx];

		const int ctx = m_env_buffers[m_current_buffer_idx].m_backed_up_ctx;
		std::memcpy(&m_prev_env, &m_env_buffers[m_current_buffer_idx].m_env, 88);
		std::memcpy(&m_prev_env.CTXT[0], &m_env_buffers[m_current_buffer_idx].m_env.CTXT[0], 96);
		std::memcpy(&m_prev_env.CTXT[1], &m_env_buffers[m_current_buffer_idx].m_env.CTXT[1], 96);
		std::memcpy(&m_prev_env.CTXT[ctx].offset, &m_env_buffers[m_current_buffer_idx].m_env.CTXT[ctx].offset, sizeof(m_env_buffers[m_current_buffer_idx].m_env.CTXT[ctx].offset));
		std::memcpy(&m_prev_env.CTXT[ctx].scissor, &m_env_buffers[m_current_buffer_idx].m_env.CTXT[ctx].scissor, sizeof(m_env_buffers[m_current_buffer_idx].m_env.CTXT[ctx].scissor));
	}
	else
	{
		if (use_flush_reason || flush_reason == VSYNC)
			FlushDraw(flush_reason);
		else
			FlushDraw(GSFlushReason::CONTEXTCHANGE);
	}
}

void GSState::PushBuffer()
{
	// Just in case it tries to overflow.
	if (m_used_buffers_idx >= MAX_DRAW_BUFFERS)
	{
		FlushBuffers(false, false);
		ResetDrawBufferIdx();
		return;
	}

	if (m_used_buffers_idx < MAX_DRAW_BUFFERS)
	{
		m_index = &m_index_buffers[m_used_buffers_idx];
		m_vertex = &m_vertex_buffers[m_used_buffers_idx];
		GSVertexBuff& vtx_buff = *m_vertex;

		const u32 base = m_vertex_buffers[m_current_buffer_idx].head;
		u32 copy_amt = m_vertex_buffers[m_current_buffer_idx].tail - base;

		m_vertex->tail = 0;

		if (copy_amt && m_env.PRIM.PRIM == m_env_buffers[m_current_buffer_idx].m_env.PRIM.PRIM)
			memcpy(vtx_buff.buff, &m_vertex_buffers[m_current_buffer_idx].buff[base], sizeof(GSVertex) * copy_amt);
		else
			copy_amt = 0;

		vtx_buff.head = 0;
		vtx_buff.next = 0;
		vtx_buff.tail += copy_amt;

		if (copy_amt)
		{
			for (u32 i = 0; i < copy_amt; i++)
			{
				vtx_buff.xy[i & 3] = m_vertex_buffers[m_current_buffer_idx].xy[((m_vertex_buffers[m_current_buffer_idx].xy_tail - copy_amt) + i) & 3];
				vtx_buff.xy_tail++;

				if (i == 0)
					vtx_buff.xyhead = m_vertex_buffers[m_current_buffer_idx].xyhead;
			}
		}
		else
			vtx_buff.xy_tail = 0;

		m_current_buffer_idx = m_used_buffers_idx;
		temp_draw_rect = GSVector4i::zero();
		m_dirty_gs_regs = 0;
		m_used_buffers_idx++;
		m_recent_buffer_switch = true;
	}
}

void GSState::SetDrawBufferEnv()
{
	memcpy(&m_env_buffers[m_current_buffer_idx].m_env, &m_env, sizeof(GSDrawingEnvironment));
	m_env_buffers[m_current_buffer_idx].m_backed_up_ctx = m_backed_up_ctx;
}

void GSState::SetDrawBuffDirty()
{
	m_env_buffers[m_current_buffer_idx].m_dirty_regs = m_dirty_gs_regs;
	m_env_buffers[m_current_buffer_idx].draw_rect = temp_draw_rect;
}

bool GSState::CanBufferNewDraw()
{
	if (!GSConfig.UserHacks_DrawBuffering)
		return false;

	GSDrawingContext& cur_context = m_env.CTXT[m_env.PRIM.CTXT];
	GSDrawingContext& base_context = m_env_buffers[0].m_env.CTXT[m_env_buffers[0].m_env.PRIM.CTXT];

	// If the base draw isn't writing to the Z buffer, but following draws do, we can't use it.
	// Also the base draw needs to be solid, not an alpha blend.
	if (base_context.ZBUF.ZMSK || cur_context.FRAME.FBP != base_context.FRAME.FBP || cur_context.ZBUF.ZBP != base_context.ZBUF.ZBP || (m_env_buffers[0].m_env.PRIM.TME && 
		(base_context.TEX0.TFX > TFX_DECAL || (m_env_buffers[0].m_env.PRIM.ABE && !base_context.TEX0.TCC && m_v.RGBAQ.A != 128))) || 
		((base_context.TEST.ATE && base_context.TEST.ATST > ATST_ALWAYS && base_context.TEST.AREF != 0) && (base_context.TEST.AFAIL & AFAIL_FB_ONLY) == AFAIL_KEEP))
	{
		// Incompatible base.
		return false;
	}

	// If the base ends up blending with Ad, we might have draws in the wrong order, as it could be relying on the new data.
	// Let it reorient. (Jak water)
	if (m_env_buffers[0].m_env.PRIM.ABE && base_context.ALPHA.C == 1)
		return false;

	// Find any previous context which matches.
	for (int i = 0; i < m_used_buffers_idx; i++)
	{
		const int ctx = m_env.PRIM.CTXT;
		if (ctx != m_env_buffers[i].m_env.PRIM.CTXT)
			continue;

		if (!std::memcmp(&m_env_buffers[i].m_env, &m_env, 88))
		{
			GSDrawingEnvironment& buffered_ctx = m_env_buffers[i].m_env;
			if (m_index_buffers[i].tail > m_index_buffers[0].tail)
				return false;

			if (buffered_ctx.CTXT[ctx].SCISSOR.U64 ^ cur_context.SCISSOR.U64)
				continue;

			if (m_env.PRIM.FGE && buffered_ctx.FOGCOL != m_env.FOGCOL)
				continue;

			if (m_env.PRIM.TME)
			{
				u64 mask = 0x1fffffffffull; // TBP0 TBW PSM TW TH TCC TFX
				if ((cur_context.TEX0.PSM & 0x7) >= 3)
					mask |= 0x1f78000000000000ull; // CPSM CSA

				if ((buffered_ctx.CTXT[ctx].TEX0.U64 ^ cur_context.TEX0.U64) & mask)
					continue;

				const u64 clamp_mask = 0xFULL | (buffered_ctx.CTXT[ctx].CLAMP.WMS > 1 ? (0xFFFFFULL << 4) : 0) | (buffered_ctx.CTXT[ctx].CLAMP.WMT > 1 ? (0xFFFFFULL << 24) : 0); 
				if ((buffered_ctx.CTXT[ctx].CLAMP.U64 ^ cur_context.CLAMP.U64) & clamp_mask)
					continue;
				if (GSLocalMemory::m_psm[cur_context.TEX0.PSM].trbpp != 32 && buffered_ctx.TEXA.U64 ^ m_env.TEXA.U64)
					continue;
				if (buffered_ctx.CTXT[ctx].TEX1.U32[0] ^ cur_context.TEX1.U32[0])
					continue;
				if (buffered_ctx.CTXT[ctx].TEX1.MXL != cur_context.TEX1.MXL)
					continue;

				if (cur_context.TEX1.MXL)
				{
					if (buffered_ctx.CTXT[ctx].TEX1.U32[1] ^ cur_context.TEX1.U32[1])
						continue;
					if (buffered_ctx.CTXT[ctx].MIPTBP1.U64 ^ cur_context.MIPTBP1.U64)
						continue;
					if (cur_context.TEX1.MXL > 3 && buffered_ctx.CTXT[ctx].MIPTBP2.U64 ^ cur_context.MIPTBP2.U64)
						continue;
				}
			}
			if (buffered_ctx.CTXT[ctx].FRAME.U64 ^ cur_context.FRAME.U64)
				continue;
			if (buffered_ctx.CTXT[ctx].XYOFFSET.U64 ^ cur_context.XYOFFSET.U64)
				continue;
			if (buffered_ctx.CTXT[ctx].ZBUF.U64 ^ cur_context.ZBUF.U64)
				continue;
			if (buffered_ctx.PRIM.ABE && buffered_ctx.CTXT[ctx].ALPHA.U64 ^ cur_context.ALPHA.U64)
				continue;
			if (buffered_ctx.CTXT[ctx].FBA.FBA != cur_context.FBA.FBA)
				continue;
			if (buffered_ctx.CTXT[ctx].TEST.U32[0] ^ cur_context.TEST.U32[0])
				continue;

			if (buffered_ctx.DTHE.DTHE != m_env.DTHE.DTHE || (m_env.DTHE.DTHE && buffered_ctx.DIMX.U64 ^ m_env.DIMX.U64))
				continue;
			if (buffered_ctx.COLCLAMP.CLAMP != m_env.COLCLAMP.CLAMP)
				continue;

			if (i != m_current_buffer_idx)
			{
				if (i != ((m_current_buffer_idx + 1) % m_used_buffers_idx))
				{
					if (i == 1 && !m_env_buffers[i].draw_rect.eq(m_env_buffers[0].draw_rect))
					{
						FlushWrite();
						const bool base_only = m_env_buffers[i].draw_rect.rintersect(m_env_buffers[0].draw_rect).rempty();
						FlushBuffers(base_only, false);
						ResetDrawBufferIdx();
						if (!base_only)
							break;
						else
						{
							i = -1;
							continue;
						}
					}
					else
						return false;
				}

				// We found a matching draw
				m_index = &m_index_buffers[i];
				m_vertex = &m_vertex_buffers[i];
				GSVertexBuff& vtx_buff = *m_vertex;
				GSIndexBuff& idx_buff = *m_index;

				if (idx_buff.tail)
					vtx_buff.tail = std::max(idx_buff.buff[idx_buff.tail - 1], idx_buff.buff[std::max(static_cast<int>(idx_buff.tail) - 2, 0)]) + 1;
				else
					vtx_buff.tail = 0;

				vtx_buff.head = vtx_buff.tail;
				vtx_buff.next = vtx_buff.head;

				u32 copy_amt = m_vertex_buffers[m_current_buffer_idx].tail - m_vertex_buffers[m_current_buffer_idx].head;

				if (copy_amt && m_env_buffers[i].m_env.PRIM.PRIM == m_env_buffers[m_current_buffer_idx].m_env.PRIM.PRIM)
				{
					memcpy(&vtx_buff.buff[vtx_buff.tail], &m_vertex_buffers[m_current_buffer_idx].buff[m_vertex_buffers[m_current_buffer_idx].head], sizeof(GSVertex) * copy_amt);

					vtx_buff.tail += copy_amt;
				}
				else
					copy_amt = 0;

				m_recent_buffer_switch = vtx_buff.tail == vtx_buff.head;

				m_backed_up_ctx = m_env_buffers[i].m_backed_up_ctx;
				temp_draw_rect = m_env_buffers[i].draw_rect;
				m_env_buffers[i].m_dirty_regs = 0;
				std::memcpy(&m_prev_env, &m_env_buffers[i].m_env, 88);
				std::memcpy(&m_prev_env.CTXT[0], &m_env_buffers[i].m_env.CTXT[0], 96);
				std::memcpy(&m_prev_env.CTXT[1], &m_env_buffers[i].m_env.CTXT[1], 96);
				std::memcpy(&m_prev_env.CTXT[ctx].offset, &m_env_buffers[i].m_env.CTXT[ctx].offset, sizeof(m_env_buffers[i].m_env.CTXT[ctx].offset));
				std::memcpy(&m_prev_env.CTXT[ctx].scissor, &m_env_buffers[i].m_env.CTXT[ctx].scissor, sizeof(m_env_buffers[i].m_env.CTXT[ctx].scissor));

				UpdateContext();

				if (copy_amt)
				{
					for (u32 i = 0; i < copy_amt; i++)
					{
						vtx_buff.xy[vtx_buff.xy_tail & 3] = m_vertex_buffers[m_current_buffer_idx].xy[((m_vertex_buffers[m_current_buffer_idx].xy_tail - copy_amt) + i) & 3];
						vtx_buff.xy_tail++;

						if (i == 0)
							vtx_buff.xyhead = m_vertex_buffers[m_current_buffer_idx].xyhead;
					}
				}
				else
					vtx_buff.xy_tail = 0;

				m_current_buffer_idx = i;
			}

			m_dirty_gs_regs = 0;
			
			return true;
		}
	}

	// If we didn't find an existing one and we have no room, we need to flush.
	if (m_used_buffers_idx >= MAX_DRAW_BUFFERS)
		return false;

	if (m_env.PRIM.PRIM != m_env_buffers[0].m_env.PRIM.PRIM || GSUtil::GetPrimClass(m_env.PRIM.PRIM) != GS_TRIANGLE_CLASS) return false;

	// We've gone out of order.
	if (m_used_buffers_idx > 1 && m_current_buffer_idx != m_used_buffers_idx - 1)
		return false;

	if (m_env.PRIM.TME && m_env_buffers[0].m_env.PRIM.TME && cur_context.TEX0.TBP0 == base_context.TEX0.TBP0)
		return false;

	// This is really gross looking, I'm sorry.Trying to catch cases where Z testing isn't on an appropriate settting, or the draw is too opaque to be a buffered blend.
	if (!cur_context.TEST.ZTE || cur_context.TEST.ZTST != ZTST_GEQUAL || !m_env.PRIM.ABE ||
		(m_env.PRIM.ABE && ((cur_context.ALPHA.A == 0 && cur_context.ALPHA.B == 1 && cur_context.ALPHA.C == 0 && cur_context.ALPHA.D == 1 && (cur_context.TEX0.TFX != TFX_MODULATE || m_v.RGBAQ.A > 120)) ||
							 cur_context.ALPHA.IsOpaque() || (cur_context.ALPHA.C == 2 && cur_context.ALPHA.FIX > 120))))
		return false;

	PushBuffer();

	return true;
}

void GSState::ResetHandlers()
	{
	std::fill(std::begin(m_fpGIFPackedRegHandlers), std::end(m_fpGIFPackedRegHandlers), &GSState::GIFPackedRegHandlerNull);
	std::fill(std::begin(m_fpForjaVerticesNow), std::end(m_fpForjaVerticesNow), nullptr); // 574 in the app

	m_fpGIFPackedRegHandlers[GIF_REG_PRIM] = (GIFPackedRegHandler)(GIFRegHandler)&GSState::GIFRegHandlerPRIM;
	m_fpGIFPackedRegHandlers[GIF_REG_RGBA] = &GSState::GIFPackedRegHandlerRGBA;
	m_fpGIFPackedRegHandlers[GIF_REG_STQ] = &GSState::GIFPackedRegHandlerSTQ;
	m_fpGIFPackedRegHandlers[GIF_REG_UV] = GSConfig.UserHacks_ForceEvenSpritePosition ? &GSState::GIFPackedRegHandlerUV_Hack : &GSState::GIFPackedRegHandlerUV;
	m_fpGIFPackedRegHandlers[GIF_REG_TEX0_1] = (GIFPackedRegHandler)(GIFRegHandler)&GSState::GIFRegHandlerTEX0<0>;
	m_fpGIFPackedRegHandlers[GIF_REG_TEX0_2] = (GIFPackedRegHandler)(GIFRegHandler)&GSState::GIFRegHandlerTEX0<1>;
	m_fpGIFPackedRegHandlers[GIF_REG_CLAMP_1] = (GIFPackedRegHandler)(GIFRegHandler)&GSState::GIFRegHandlerCLAMP<0>;
	m_fpGIFPackedRegHandlers[GIF_REG_CLAMP_2] = (GIFPackedRegHandler)(GIFRegHandler)&GSState::GIFRegHandlerCLAMP<1>;
	m_fpGIFPackedRegHandlers[GIF_REG_FOG] = &GSState::GIFPackedRegHandlerFOG;
	m_fpGIFPackedRegHandlers[GIF_REG_A_D] = &GSState::GIFPackedRegHandlerA_D;
	m_fpGIFPackedRegHandlers[GIF_REG_NOP] = &GSState::GIFPackedRegHandlerNOP;

	if (IsAutoFlushEnabled())
		SetPrimHandlers<true>();
	else
		SetPrimHandlers<false>();
	m_forja_kick = ~0u;

	std::fill(std::begin(m_fpGIFRegHandlers), std::end(m_fpGIFRegHandlers), &GSState::GIFRegHandlerNull);

	m_fpGIFRegHandlers[GIF_A_D_REG_PRIM] = &GSState::GIFRegHandlerPRIM;
	m_fpGIFRegHandlers[GIF_A_D_REG_RGBAQ] = &GSState::GIFRegHandlerRGBAQ;
	m_fpGIFRegHandlers[GIF_A_D_REG_RGBAQ + 0x10] = &GSState::GIFRegHandlerRGBAQ;
	m_fpGIFRegHandlers[GIF_A_D_REG_ST] = &GSState::GIFRegHandlerST;
	m_fpGIFRegHandlers[GIF_A_D_REG_UV] = GSConfig.UserHacks_ForceEvenSpritePosition ? &GSState::GIFRegHandlerUV_Hack : &GSState::GIFRegHandlerUV;
	m_fpGIFRegHandlers[GIF_A_D_REG_TEX0_1] = &GSState::GIFRegHandlerTEX0<0>;
	m_fpGIFRegHandlers[GIF_A_D_REG_TEX0_2] = &GSState::GIFRegHandlerTEX0<1>;
	m_fpGIFRegHandlers[GIF_A_D_REG_CLAMP_1] = &GSState::GIFRegHandlerCLAMP<0>;
	m_fpGIFRegHandlers[GIF_A_D_REG_CLAMP_2] = &GSState::GIFRegHandlerCLAMP<1>;
	m_fpGIFRegHandlers[GIF_A_D_REG_FOG] = &GSState::GIFRegHandlerFOG;
	m_fpGIFRegHandlers[GIF_A_D_REG_NOP] = &GSState::GIFRegHandlerNOP;
	m_fpGIFRegHandlers[GIF_A_D_REG_TEX1_1] = &GSState::GIFRegHandlerTEX1<0>;
	m_fpGIFRegHandlers[GIF_A_D_REG_TEX1_2] = &GSState::GIFRegHandlerTEX1<1>;
	m_fpGIFRegHandlers[GIF_A_D_REG_TEX2_1] = &GSState::GIFRegHandlerTEX2<0>;
	m_fpGIFRegHandlers[GIF_A_D_REG_TEX2_2] = &GSState::GIFRegHandlerTEX2<1>;
	m_fpGIFRegHandlers[GIF_A_D_REG_XYOFFSET_1] = &GSState::GIFRegHandlerXYOFFSET<0>;
	m_fpGIFRegHandlers[GIF_A_D_REG_XYOFFSET_2] = &GSState::GIFRegHandlerXYOFFSET<1>;
	m_fpGIFRegHandlers[GIF_A_D_REG_PRMODECONT] = &GSState::GIFRegHandlerPRMODECONT;
	m_fpGIFRegHandlers[GIF_A_D_REG_PRMODE] = &GSState::GIFRegHandlerPRMODE;
	m_fpGIFRegHandlers[GIF_A_D_REG_TEXCLUT] = &GSState::GIFRegHandlerTEXCLUT;
	m_fpGIFRegHandlers[GIF_A_D_REG_SCANMSK] = &GSState::GIFRegHandlerSCANMSK;
	m_fpGIFRegHandlers[GIF_A_D_REG_MIPTBP1_1] = &GSState::GIFRegHandlerMIPTBP1<0>;
	m_fpGIFRegHandlers[GIF_A_D_REG_MIPTBP1_2] = &GSState::GIFRegHandlerMIPTBP1<1>;
	m_fpGIFRegHandlers[GIF_A_D_REG_MIPTBP2_1] = &GSState::GIFRegHandlerMIPTBP2<0>;
	m_fpGIFRegHandlers[GIF_A_D_REG_MIPTBP2_2] = &GSState::GIFRegHandlerMIPTBP2<1>;
	m_fpGIFRegHandlers[GIF_A_D_REG_TEXA] = &GSState::GIFRegHandlerTEXA;
	m_fpGIFRegHandlers[GIF_A_D_REG_FOGCOL] = &GSState::GIFRegHandlerFOGCOL;
	m_fpGIFRegHandlers[GIF_A_D_REG_TEXFLUSH] = &GSState::GIFRegHandlerTEXFLUSH;
	m_fpGIFRegHandlers[GIF_A_D_REG_SCISSOR_1] = &GSState::GIFRegHandlerSCISSOR<0>;
	m_fpGIFRegHandlers[GIF_A_D_REG_SCISSOR_2] = &GSState::GIFRegHandlerSCISSOR<1>;
	m_fpGIFRegHandlers[GIF_A_D_REG_ALPHA_1] = &GSState::GIFRegHandlerALPHA<0>;
	m_fpGIFRegHandlers[GIF_A_D_REG_ALPHA_2] = &GSState::GIFRegHandlerALPHA<1>;
	m_fpGIFRegHandlers[GIF_A_D_REG_DIMX] = &GSState::GIFRegHandlerDIMX;
	m_fpGIFRegHandlers[GIF_A_D_REG_DTHE] = &GSState::GIFRegHandlerDTHE;
	m_fpGIFRegHandlers[GIF_A_D_REG_COLCLAMP] = &GSState::GIFRegHandlerCOLCLAMP;
	m_fpGIFRegHandlers[GIF_A_D_REG_TEST_1] = &GSState::GIFRegHandlerTEST<0>;
	m_fpGIFRegHandlers[GIF_A_D_REG_TEST_2] = &GSState::GIFRegHandlerTEST<1>;
	m_fpGIFRegHandlers[GIF_A_D_REG_PABE] = &GSState::GIFRegHandlerPABE;
	m_fpGIFRegHandlers[GIF_A_D_REG_FBA_1] = &GSState::GIFRegHandlerFBA<0>;
	m_fpGIFRegHandlers[GIF_A_D_REG_FBA_2] = &GSState::GIFRegHandlerFBA<1>;
	m_fpGIFRegHandlers[GIF_A_D_REG_FRAME_1] = &GSState::GIFRegHandlerFRAME<0>;
	m_fpGIFRegHandlers[GIF_A_D_REG_FRAME_2] = &GSState::GIFRegHandlerFRAME<1>;
	m_fpGIFRegHandlers[GIF_A_D_REG_ZBUF_1] = &GSState::GIFRegHandlerZBUF<0>;
	m_fpGIFRegHandlers[GIF_A_D_REG_ZBUF_2] = &GSState::GIFRegHandlerZBUF<1>;
	m_fpGIFRegHandlers[GIF_A_D_REG_BITBLTBUF] = &GSState::GIFRegHandlerBITBLTBUF;
	m_fpGIFRegHandlers[GIF_A_D_REG_TRXPOS] = &GSState::GIFRegHandlerTRXPOS;
	m_fpGIFRegHandlers[GIF_A_D_REG_TRXREG] = &GSState::GIFRegHandlerTRXREG;
	m_fpGIFRegHandlers[GIF_A_D_REG_TRXDIR] = &GSState::GIFRegHandlerTRXDIR;
	m_fpGIFRegHandlers[GIF_A_D_REG_HWREG] = &GSState::GIFRegHandlerHWREG;

	m_fpGIFRegHandlers[GIF_A_D_REG_SIGNAL] = &GSState::GIFRegHandlerNull;
	m_fpGIFRegHandlers[GIF_A_D_REG_FINISH] = &GSState::GIFRegHandlerNull;
	m_fpGIFRegHandlers[GIF_A_D_REG_LABEL] = &GSState::GIFRegHandlerNull;
}

void GSState::ResetPCRTC()
{
	PCRTCDisplays.SetVideoMode(GetVideoMode());
	PCRTCDisplays.EnableDisplays(m_regs->PMODE, m_regs->SMODE2, isReallyInterlaced());
	PCRTCDisplays.SetRects(0, m_regs->DISP[0].DISPLAY, m_regs->DISP[0].DISPFB);
	PCRTCDisplays.SetRects(1, m_regs->DISP[1].DISPLAY, m_regs->DISP[1].DISPFB);
}

void GSState::UpdateSettings(const Pcsx2Config::GSOptions& old_config)
{
	m_mipmap = GSConfig.Mipmap;

	if (
		GSConfig.AutoFlushSW != old_config.AutoFlushSW ||
		GSConfig.UserHacks_AutoFlush != old_config.UserHacks_AutoFlush ||
		GSConfig.UserHacks_ForceEvenSpritePosition != old_config.UserHacks_ForceEvenSpritePosition)
	{
		ResetHandlers();
	}
}

bool GSState::isinterlaced()
{
	return !!m_regs->SMODE2.INT;
}

bool GSState::isReallyInterlaced()
{
	// The FIELD register only flips if the CMOD field in SMODE1 is set to anything but 0 and Front Porch bottom bit in SYNCV is set.
	return (m_regs->SYNCV.VFP & 0x1) && m_regs->SMODE1.CMOD;
}

GSVideoMode GSState::GetVideoMode()
{
	// TODO: Get confirmation of videomode from SYSCALL ? not necessary but would be nice.
	// Other videomodes can't be detected on our side without the help of the data from core
	// You can only identify a limited number of video modes based on the info from CRTC registers.

	const u8 Colorburst = m_regs->SMODE1.CMOD; // Subcarrier frequency
	const u8 PLL_Divider = m_regs->SMODE1.LC;  // Phased lock loop divider

	switch (Colorburst)
	{
		case 0:
			if (isinterlaced() && PLL_Divider == 22)
				return GSVideoMode::HDTV_1080I;
			else if (!isinterlaced() && PLL_Divider == 22)
				return GSVideoMode::HDTV_720P;
			else if (!isinterlaced() && PLL_Divider == 32)
				return GSVideoMode::SDTV_480P; // TODO: 576P will also be reported as 480P, find some way to differeniate.
			else
				return GSVideoMode::VESA;
		case 2:
			return GSVideoMode::NTSC;
		case 3:
			return GSVideoMode::PAL;
		default:
			return GSVideoMode::Unknown;
	}

	ASSUME(0); // unreachable
}

float GSState::GetTvRefreshRate()
{
	const GSVideoMode videomode = GetVideoMode();

	//TODO: Check vertical frequencies for VESA video modes, old ones were untested.

	switch (videomode)
	{
		case GSVideoMode::NTSC:
		case GSVideoMode::SDTV_480P:
			return (60 / 1.001f);
		case GSVideoMode::PAL:
			return 50;
		case GSVideoMode::HDTV_720P:
		case GSVideoMode::HDTV_1080I:
			return 60;
		default:
			Console.Error("GS: Unknown video mode. Please report: https://github.com/PCSX2/pcsx2/issues");
			return 0;
	}

	ASSUME(0); // unreachable
}

const char* GSState::GetFlushReasonString(GSFlushReason reason)
{
	switch (reason)
	{
		case GSFlushReason::RESET:
			return "RESET";
		case GSFlushReason::CONTEXTCHANGE:
			return "CONTEXT CHANGE";
		case GSFlushReason::CLUTCHANGE:
			return "CLUT CHANGE (RELOAD REQ)";
		case GSFlushReason::GSTRANSFER:
			return "GS TRANSFER";
		case GSFlushReason::UPLOADDIRTYTEX:
			return "GS UPLOAD OVERWRITES CURRENT TEXTURE OR CLUT";
		case GSFlushReason::UPLOADDIRTYFRAME:
			return "GS UPLOAD OVERWRITES CURRENT FRAME BUFFER";
		case GSFlushReason::UPLOADDIRTYZBUF:
			return "GS UPLOAD OVERWRITES CURRENT ZBUFFER";
		case GSFlushReason::LOCALTOLOCALMOVE:
			return "GS LOCAL TO LOCAL OVERWRITES CURRENT TEXTURE OR CLUT";
		case GSFlushReason::DOWNLOADFIFO:
			return "DOWNLOAD FIFO";
		case GSFlushReason::SAVESTATE:
			return "SAVESTATE";
		case GSFlushReason::LOADSTATE:
			return "LOAD SAVESTATE";
		case GSFlushReason::AUTOFLUSH:
			return "AUTOFLUSH OVERLAP DETECTED";
		case GSFlushReason::VSYNC:
			return "VSYNC";
		case GSFlushReason::GSREOPEN:
			return "GS REOPEN";
		case GSFlushReason::VERTEXCOUNT:
			return "VERTEX COUNT";
		case GSFlushReason::UNKNOWN:
		default:
			return "UNKNOWN";
	}
}

void GSState::DumpDrawInfo(bool dump_regs, bool dump_verts, bool dump_transfers)
{
	std::string s;

	// Dump Register state
	if (dump_regs)
	{
		s = GetDrawDumpPath("%05lld_context.txt", s_n);

		m_draw_env->Dump(s);
		m_context->Dump(s);
	}

	// Dump vertices
	if (dump_verts)
	{
		s = GetDrawDumpPath("%05lld_vertex.txt", s_n);
		DumpVertices(s);
	}

	// Dump transfers
	if (dump_transfers)
	{
		s = GetDrawDumpPath("%05lld_transfers.txt", s_n);
		DumpTransferList(s);
	}
}

void GSState::DumpVertices(const std::string& filename)
{
	std::ofstream file(filename);

	if (!file.is_open())
		return;

	file.imbue(std::locale::classic()); // Disable integer separators.

	constexpr const char* DEL = ", ";
	constexpr const char* INDENT = "  ";
	constexpr const char* LIST_ITEM = "- ";
	constexpr const char* OPEN_MAP = "{";
	constexpr const char* CLOSE_MAP = "}";
	
	constexpr int TRACE_INDEX_WIDTH = 10;
	constexpr int XYUV_WIDTH = 10;
	constexpr int Z_WIDTH = 10;
	constexpr int RGBA_WIDTH = 3;
	constexpr int SCI_FLOAT_WIDTH = 15;
	constexpr int STQ_BITS_WIDTH = 10;

	const int n = GSUtil::GetClassVertexCount(m_vt.m_primclass);

	auto WriteVertexIndex = [&file](int index) {
		file << std::left << std::dec << " # " << index;
	};

	auto WriteTraceIndex = [&file](const char* index) {
		file << std::left << std::dec << std::setw(TRACE_INDEX_WIDTH) << std::setfill(' ') << index;
	};

	auto WriteXYZ_vec = [&file](const GSVector4& v) {
		file << std::dec << std::right << std::fixed;
		file << "X: " << std::setprecision(4) << std::setw(XYUV_WIDTH) << std::setfill(' ') << v.x << DEL;
		file << "Y: " << std::setprecision(4) << std::setw(XYUV_WIDTH) << std::setfill(' ') << v.y << DEL;
		file << "Z: " << std::setw(Z_WIDTH) << std::setfill(' ') << static_cast<u32>(v.z);
	};

	// Different handler because we have full precision on Z
	auto WriteXYZ_vert = [this, &file](const GSVertex& v) {
		const float x = (static_cast<int>(v.XYZ.X) - static_cast<int>(m_context->XYOFFSET.OFX)) / 16.0f;
		const float y = (static_cast<int>(v.XYZ.Y) - static_cast<int>(m_context->XYOFFSET.OFY)) / 16.0f;
		file << std::dec << std::right << std::fixed;
		file << "X: " << std::setprecision(4) << std::setw(XYUV_WIDTH) << std::setfill(' ') << x << DEL;
		file << "Y: " << std::setprecision(4) << std::setw(XYUV_WIDTH) << std::setfill(' ') << y << DEL;
		file << "Z: " << std::setw(Z_WIDTH) << std::setfill(' ') << v.XYZ.Z;
	};

	auto WriteUV_vec = [this, &file](const GSVector4& v) {
		file << std::right;
		if (PRIM->FST)
		{
			file << std::fixed;
			file << "U: " << std::setprecision(4) << std::setw(XYUV_WIDTH) << std::setfill(' ') << v.x << DEL;
			file << "V: " << std::setprecision(4) << std::setw(XYUV_WIDTH) << std::setfill(' ') << v.y;
		}
		else
		{
			file << std::defaultfloat;
			file << "U: " << std::setw(SCI_FLOAT_WIDTH) << std::setfill(' ') << v.x << DEL;
			file << "V: " << std::setw(SCI_FLOAT_WIDTH) << std::setfill(' ') << v.y;
		}
	};

	auto WriteUV_vert = [this, WriteUV_vec](const GSVertex& v) {
		GSVector4 vec;
		if (PRIM->FST)
			vec = GSVector4(v.U / 16.0f, v.V / 16.0f);
		else
			vec = GSVector4(
				(v.ST.S / v.RGBAQ.Q) * (1 << m_context->TEX0.TW),
				(v.ST.T / v.RGBAQ.Q) * (1 << m_context->TEX0.TH)
			);
		WriteUV_vec(vec);
	};

	auto WriteRGBA_vec = [&file](const GSVector4i& v) {
		file << std::dec << std::right;
		file << "R: " << std::setw(RGBA_WIDTH) << std::setfill(' ') << v.r << DEL;
		file << "G: " << std::setw(RGBA_WIDTH) << std::setfill(' ') << v.g << DEL;
		file << "B: " << std::setw(RGBA_WIDTH) << std::setfill(' ') << v.b << DEL;
		file << "A: " << std::setw(RGBA_WIDTH) << std::setfill(' ') << v.a;
	};

	auto WriteRGBA_vert = [WriteRGBA_vec](const GSVertex& v) {
		GSVector4i vec = GSVector4i(v.RGBAQ.R, v.RGBAQ.G, v.RGBAQ.B, v.RGBAQ.A);
		WriteRGBA_vec(vec);
	};

	auto WriteF = [&file](const int f) {
		file << "F: " << std::setw(RGBA_WIDTH) << std::setfill(' ') << f;
	};

	auto WriteSTQ_vec = [&file](const GSVector4& v) {
		file << std::defaultfloat << std::right;
		file << "S: " << std::setw(SCI_FLOAT_WIDTH) << std::setfill(' ') << v.x << DEL;
		file << "T: " << std::setw(SCI_FLOAT_WIDTH) << std::setfill(' ') << v.y << DEL;
		file << "Q: " << std::setw(SCI_FLOAT_WIDTH) << std::setfill(' ') << v.z;
	};

	auto WriteSTQ_bits = [&file](const GSVector4& v) {
		file << std::hex << std::showbase << std::right;
		file << "Si: " << std::setw(STQ_BITS_WIDTH) << std::setfill('0') << std::bit_cast<u32>(v.x) << DEL;
		file << "Ti: " << std::setw(STQ_BITS_WIDTH) << std::setfill('0') << std::bit_cast<u32>(v.y) << DEL;
		file << "Qi: " << std::setw(STQ_BITS_WIDTH) << std::setfill('0') << std::bit_cast<u32>(v.z);
	};

	auto WriteSTQ_vert = [&file, WriteSTQ_vec, WriteSTQ_bits](const GSVertex& v) {
		GSVector4 vec = GSVector4(v.ST.S, v.ST.T, v.RGBAQ.Q, v.RGBAQ.Q);
		WriteSTQ_vec(vec);
		file << DEL;
		WriteSTQ_bits(vec);
	};

	auto WriteBools = [&file](std::vector<const char*> names, std::vector<u32> values) {
		for (int i = 0; i < static_cast<int>(names.size()); i++)
		{
			if (i > 0)
				file << DEL;
			file << names[i] << ": " << static_cast<bool>(values[i]);
		}
	};

	// Dump flush reason
	file << "flush_reason: \"" << GetFlushReasonString(m_state_flush_reason);
	if (m_state_flush_reason != GSFlushReason::CONTEXTCHANGE && m_dirty_gs_regs)
		file << " AND POSSIBLE CONTEXT CHANGE";
	file << "\"" << std::endl;

	file << std::endl;

	// Dump vertices
	file << "vertex: # " << GSUtil::GetPrimClassName(m_vt.m_primclass) << std::endl;
	const u32 count = m_index->tail;
	GSVertex* buffer = &m_vertex->buff[0];
	for (u32 i = 0; i < count; ++i)
	{
		GSVertex v = buffer[m_index->buff[i]];

		if ((n > 1) && (i > 0) && ((i % n) == 0))
			file << std::endl;
		
		file << INDENT << LIST_ITEM << OPEN_MAP;
		WriteXYZ_vert(v);
		if (PRIM->TME)
		{
			file << DEL;
			WriteUV_vert(v);
		}
		file << DEL;
		WriteRGBA_vert(v);
		if (PRIM->FGE)
		{
			file << DEL;
			WriteF(v.FOG);
		}
		file << CLOSE_MAP;

		WriteVertexIndex(i);

		file << std::endl;
	}

	file << std::endl;

	// Dump extra info for STQ
	if (PRIM->TME && !PRIM->FST)
	{
		file << "vertex_stq: # " << GSUtil::GetPrimClassName(m_vt.m_primclass) << std::endl;
		for (u32 i = 0; i < count; ++i)
		{
			if ((n > 1) && (i > 0) && ((i % n) == 0))
				file << std::endl;

			file << INDENT << LIST_ITEM << OPEN_MAP;
			WriteSTQ_vert(buffer[m_index->buff[i]]);
			file << CLOSE_MAP;

			WriteVertexIndex(i);

			file << std::endl;
		}
		
		file << std::endl;
	}

	// Dump vertex trace
	file << "vertex_trace:" << std::endl;

	file << INDENT;
	WriteTraceIndex("min_xyz: ");
	file << OPEN_MAP;
	WriteXYZ_vec(m_vt.m_min.p);
	file << CLOSE_MAP << std::endl;

	file << INDENT;
	WriteTraceIndex("max_xyz: ");
	file << OPEN_MAP;
	WriteXYZ_vec(m_vt.m_max.p);
	file << CLOSE_MAP << std::endl;

	if (PRIM->TME)
	{
		if (PRIM->FST)
		{
			file << INDENT;
			WriteTraceIndex("min_uv: ");
			file << OPEN_MAP;
			WriteUV_vec(m_vt.m_min.t);
			file << CLOSE_MAP << std::endl;

			file << INDENT;
			WriteTraceIndex("max_uv: ");
			file << OPEN_MAP;
			WriteUV_vec(m_vt.m_max.t);
			file << CLOSE_MAP << std::endl;
		}
		else
		{
			// Note: The vertex trace does not actually track the min/max of raw ST values
			// hence the labels "min_uvq" and "max_uvq" are used instead of "min_stq" and "max_stq".
			file << INDENT;
			WriteTraceIndex("min_uvq: ");
			file << OPEN_MAP;
			WriteSTQ_vec(m_vt.m_min.t);
			file << CLOSE_MAP << std::endl;

			file << INDENT;
			WriteTraceIndex("max_uvq: ");
			file << OPEN_MAP;
			WriteSTQ_vec(m_vt.m_max.t);
			file << CLOSE_MAP << std::endl;
		}
	}
	
	file << INDENT;
	WriteTraceIndex("min_rgba: ");
	file << OPEN_MAP;
	WriteRGBA_vec(m_vt.m_min.c);
	file << CLOSE_MAP << std::endl;

	file << INDENT;
	WriteTraceIndex("max_rgba: ");
	file << OPEN_MAP;
	WriteRGBA_vec(m_vt.m_max.c);
	file << CLOSE_MAP << std::endl;

	if (PRIM->FGE)
	{
		file << INDENT;
		WriteTraceIndex("min_f: ");
		file << OPEN_MAP;
		WriteF(m_vt.m_min.p.w);
		file << CLOSE_MAP << std::endl;

		file << INDENT;
		WriteTraceIndex("max_f: ");
		file << OPEN_MAP;
		WriteF(m_vt.m_max.p.w);
		file << CLOSE_MAP << std::endl;
	}

	file << std::endl;

	file << INDENT;
	WriteTraceIndex("eq_xyz: ");
	file << OPEN_MAP;
	WriteBools({"X", "Y", "Z"}, {m_vt.m_eq.x, m_vt.m_eq.y, m_vt.m_eq.z});
	file << CLOSE_MAP << std::endl;

	if (PRIM->TME)
	{
		if (PRIM->FST)
		{
			file << INDENT;
			WriteTraceIndex("eq_uv: ");
			file << OPEN_MAP;
			WriteBools({"U", "V"}, {m_vt.m_eq.s, m_vt.m_eq.t});
			file << CLOSE_MAP << std::endl;
		}
		else
		{
			// Note: The vertex trace does not actually track the min/max of raw ST values
			// hence the labels "eq_uvq" is used instead of "eq_stq".
			file << INDENT;
			WriteTraceIndex("eq_uvq: ");
			file << OPEN_MAP;
			WriteBools({"U", "V", "Q"}, {m_vt.m_eq.s, m_vt.m_eq.t, m_vt.m_eq.q});
			file << CLOSE_MAP << std::endl;
		}
	}

	file << INDENT;
	WriteTraceIndex("eq_rgba: ");
	file << OPEN_MAP;
	WriteBools({"R", "G", "B", "A"}, {m_vt.m_eq.r, m_vt.m_eq.g, m_vt.m_eq.b, m_vt.m_eq.a});
	file << CLOSE_MAP << std::endl;

	if (PRIM->FGE)
	{
		file << INDENT;
		WriteTraceIndex("eq_f: ");
		file << OPEN_MAP;
		WriteBools({"F"}, {m_vt.m_eq.f});
		file << CLOSE_MAP << std::endl;
	}
}

void GSState::DumpTransferList(const std::string& filename)
{
	// Only create the file if there are transfers to dump
	std::optional<std::ofstream> file;

	constexpr const char* LIST_ITEM = "- ";
	constexpr const char* DEL = ", ";
	constexpr const char* INDENT = "  ";
	constexpr const char* OPEN_MAP = "{";
	constexpr const char* CLOSE_MAP = "}";
	constexpr const char* COMMENT = " # ";

	int n_dumped = 0; // Number of transfers dumped for this draw.
	for (int i = 0; i < static_cast<int>(m_draw_transfers.size()); ++i)
	{
		if (m_draw_transfers[i].draw != s_n - 1)
			continue; // skip transfers that did not start in the previous draw

		if (!file.has_value())
		{
			file.emplace(filename);
			if (!file->is_open())
				return; // failed to open file
			file->imbue(std::locale::classic()); // Disable integer separators.
		}

		const GSUploadQueue& transfer = m_draw_transfers[i];

		if (n_dumped > 0)
			(*file) << std::endl;

		// clear, EE->GS, or GS->GS
		(*file) << LIST_ITEM << "type: " << ((transfer.transfer_type == EEGS_TransferType::Clear) ? "clear" : ((transfer.transfer_type == EEGS_TransferType::EE_to_GS) ? "EE_to_GS" : "GS_to_GS")) << std::endl;

		// Dump BITBLTBUF
		(*file) << INDENT << "BITBLTBUF: " << OPEN_MAP;

		const bool gs_to_gs = (transfer.transfer_type == EEGS_TransferType::GS_to_GS) && transfer.transfer_type != EEGS_TransferType::Clear;

		if (gs_to_gs)
		{
			// Transferring GS->GS so the source info is relevant
			(*file) << "SBP: " << std::hex << std::showbase << transfer.blit.SBP << DEL <<
				"SBW: " << std::dec << transfer.blit.SBW << DEL <<
				"SPSM: " << std::hex << std::showbase << transfer.blit.SPSM << DEL;
		}

		(*file) << "DBP: " << std::hex << std::showbase << transfer.blit.DBP << DEL <<
			"DBW: " << std::dec << transfer.blit.DBW << DEL <<
			"DPSM: " << std::hex << std::showbase << transfer.blit.DPSM << CLOSE_MAP;

		(*file) << COMMENT; // Write the human-readable PSM in comments

		if (gs_to_gs)
		{
			// Transferring GS->GS so the source info is relevant
			(*file) << GSUtil::GetPSMName(transfer.blit.SPSM) << " -> ";
		}

		(*file) << GSUtil::GetPSMName(transfer.blit.DPSM) << std::endl;

		// Dump rectangle
		(*file) << INDENT << "rect: [" << std::dec << transfer.rect.x << DEL << transfer.rect.y << DEL <<
			transfer.rect.z << DEL << transfer.rect.w << "]" << std::endl;

		n_dumped++;
	}
}

void GSState::DumpTransferImages()
{
	// Only create the file if there are transfers to dump
	std::optional<std::ofstream> file;

	int transfer_n = 0;
	for (int i = 0; i < static_cast<int>(m_draw_transfers.size()); ++i)
	{
		if (m_draw_transfers[i].draw != s_n - 1)
			continue; // skip transfers that did not start in the previous draw

		const GSUploadQueue& transfer = m_draw_transfers[i];

		std::string filename;
		if ((transfer.transfer_type == EEGS_TransferType::EE_to_GS) || transfer.transfer_type == EEGS_TransferType::Clear)
		{
			// clear or EE->GS: only the destination info is relevant.
			filename = GetDrawDumpPath("%05lld_transfer%02d_%s_%04x_%d_%s_%d_%d_%d_%d.png",
				s_n, transfer_n++, ((transfer.transfer_type == EEGS_TransferType::Clear) ? "clear" : "EE_to_GS"), transfer.blit.DBP, transfer.blit.DBW,
				GSUtil::GetPSMName(transfer.blit.DPSM), transfer.rect.x, transfer.rect.y, transfer.rect.z, transfer.rect.w);
		}
		else
		{
			// GS->GS: the source and destination info are both relevant.
			filename = GetDrawDumpPath("%05lld_transfer%02d_GS_to_GS_%04x_%d_%s_%04x_%d_%s_%d_%d_%d_%d.bmp",
				s_n, transfer_n++, transfer.blit.SBP, transfer.blit.SBW, GSUtil::GetPSMName(transfer.blit.SPSM),
				transfer.blit.DBP, transfer.blit.DBW, GSUtil::GetPSMName(transfer.blit.DPSM),
				transfer.rect.x, transfer.rect.y, transfer.rect.z, transfer.rect.w);
		}

		m_mem.SaveBMP(filename, transfer.blit.DBP, transfer.blit.DBW, transfer.blit.DPSM,
			transfer.rect.width(), transfer.rect.height(), transfer.rect.x, transfer.rect.y);
	}
}

#if defined(PCSX2_PS4)
// 573 in the app: with "GS en dos hilos" these run on the front thread, and the counters of the back's draws were on the same cache lines: each
// one written took the line from the other thread, several times per draw. Two groups, on lines of their own.
#define FORJA_FRONT_S __attribute__((section(".data.forja_front")))
#define FORJA_BACK_S __attribute__((section(".data.forja_back")))
alignas(64) __attribute__((used)) FORJA_FRONT_S static u64 s_forja_front_begins[8] = {};
alignas(64) __attribute__((used)) FORJA_BACK_S static u64 s_forja_back_begins[8] = {};
// Forja SX2 (compilation 128): why the game's draws are split. In Shadow of the Colossus' heavy view (2026-11-08) the game sends twice
// the draws a frame (3,726 against 1,831) and each costs the GS thread ~17 us: these say, per draw cut, which registers changed
// (GSRendererHW.cpp's "GS draw splits" line), and the other reasons a draw was flushed. GS thread only.
// 576: GIF packets that came in two pieces, cut inside a loop of their tag: all, of the two formats with their own handler, and the pieces that
// ended in there too (GSState::Transfer; the log's "GIF packets cut" line).
FORJA_FRONT_S u64 g_forja_gif_cut[3] = {};
FORJA_FRONT_S u32 g_forja_split_regs[32] = {}, g_forja_split_reasons[16] = {}, g_forja_split_count = 0;
static inline void ForjaNoteDrawSplit(u32 dirty)
{
	g_forja_split_count++;
	for (u32 d = dirty; d != 0; d &= d - 1)
		g_forja_split_regs[__builtin_ctz(d) & 31]++;
}

// Forja SX2 (compilation 138): "Tramos de paleta", a meter only. The 1.07 and the 136 (2026-11-14): the draws flushed by a palette change
// (CLUTCHANGE, ApplyTEX0) were 26,000 a second in Shadow of the Colossus against 4,700 cut by their registers, and 39,000 (61,000 in the
// heaviest fifth) in Dragon Ball Z BT4 against 1,900, the two games the GS holds back. Joining the draws that only change palette into one
// ("Paletas unidas": a table of palettes and a row per vertex) is the change that could cut most of them; this says how many could be
// joined before it is written. A palette cut with a draw pending is joinable when the new TEX0 is the pending draw's (same context, same
// texture: TBP0, TBW, PSM, TW, TH, TCC, TFX), the texture is T8 or T4, CPSM and CSM do not change, no other register is waiting to cut the
// draw, and no primitive is half sent. Each draw flushed then either goes on into the next (joinable) or ends a run; a run of N draws
// would be one draw (or one a 16 palettes, the table's first size). GS thread only; printed with "GS draw splits" (GSRendererHW.cpp).
// Compilation 139: "another texture" split in three (the 138's sessions: 0 % joinable in God of War II, Shadow and Need for Speed, every
// palette cut a texture change too) and an example of the first palette cuts of each game, to check the comparison: [0] another context,
// [1] only TBP0 moves (the same size and format at another address), [2] size or format, [3] format the table would not cover, [4] other
// registers, [5] half a primitive.
u32 g_forja_pal_cuts = 0, g_forja_pal_join_cuts = 0, g_forja_pal_blocked[6] = {}, g_forja_pal_runs[5] = {};
static u32 s_forja_pal_examples = 0;
// 178 in the app, "Detalle de los cortes" (/data/ForjaSX2/vm-gs-cortes-detalle; ps4/vm/main.cpp re-arms it every 30 s): the next
// palette cuts, each with both draws' texture, target, depth buffer, blending and test, to tell whether the draws a palette load cuts
// could go together. Shadow of the Colossus' heavy view (the 177, 2026-11-22): ~3,300 draws a frame, 88 % cut by a palette, most "another
// context" (the next draw's palette loaded through the other context: the CLUT is one for both, so the pending draw must go first).
std::atomic<u32> g_forja_pal_detail{0};
// 180 in the app, "A/B en un dibujo", first step: only counting, nothing drawn changes. Shadow of the Colossus' heavy view (the 178's
// details, 2026-11-22): draws of 1-7 triangles that take turns between two T4 textures, one per context, with FRAME, ZBUF, ALPHA, TEST and
// CLAMP the same; each one loads its own palette (CLD = 1) over the other's, so the pending draw has to go. A draw with both textures
// bound (and a mark per triangle) could take the whole run. The count: a palette cut is "joinable" when the new TEX0 is for the other
// context, every register a draw reads from its context is the same in both (FRAME, ZBUF, TEST, ALPHA, CLAMP, TEX1, FBA, SCISSOR,
// XYOFFSET), the texture is T4/T8, and it is one of the run's two (A, or B the first time another shows up: TEX0 without its CLD bits,
// the palette's address, format and offset included; the palettes' memory can't change inside a run: a GS write flushes and ends it).
// Any other flush in between ends the run.
FORJA_FRONT_S u64 g_forja_ab_joinable = 0, g_forja_ab_runs = 0;
// 181 in the app, the count's second version (the 180 found ~3,200 joinable cuts a second of ~30,000, though 125 of the 216 cuts in its
// details looked joinable): why each palette cut can't join (g_forja_ab_block[reason]), the cuts that would join if the scissor were
// done per pixel (two scissor rectangles in the shader: g_forja_ab_joinable_sc), runs broken by another flush, and how long the runs are
// (draws in a run: 1, 2, 3-4, 5-8, 9-16, 17+). A run goes on through exact joins and scissor-only ones. g_forja_draws_total counts
// every draw (a flush with something pending), for the meter's draws a second.
FORJA_FRONT_S u64 g_forja_ab_joinable_sc = 0, g_forja_ab_broken = 0, g_forja_ab_block[12] = {}, g_forja_ab_len[6] = {};
FORJA_FRONT_S u64 g_forja_draws_total = 0;
FORJA_FRONT_S static u64 s_forja_ab_mark = ~0ull, s_forja_ab_draws = 0;
// 183 in the app, "A/B en un dibujo": 0 off, 1 the joined draw always drawn back in its pieces (a check that the joining is right),
// 2 one draw when the two configurations match. ps4/vm/main.cpp sets it from the profile ([Forja] GSDibujoAB) and the escapes.
std::atomic<int> g_forja_gs_ab{0};
// 393 in the app (test version), "Pares de dos formatos" ([Forja] GSABDosFormatos): on Shadow of the Colossus's stairs nearly every draw of
// the frame (about 800 of 940) is a stone texture of 256 colours and a layer of 16 over it, one in each context, taking turns, and the 183
// only joined two of the same format. The slots' palettes are kept whole, and the shader reads both formats the same way (an index and its
// palette, or the colours already looked up), so nothing else changes: the configurations are still compared byte by byte, and any
// difference draws piece by piece. 1: that, and a slot goes on when its PRIM only changes from strip to fan or list (TestDrawChanged's
// rule). 2: "Dibujo repetido" also follows antialiased draws (AA1) that blend: this renderer doesn't draw the antialiasing (GSRendererHW).
std::atomic<int> g_forja_gs_ab_mix{0};
FORJA_FRONT_S u64 g_forja_ab_mix_switches = 0; // switches between slots of different formats
// 545 in the app, "A/B por pasadas" ([Forja] GSABPorPasadas): a run of the 183's whose two slots blend differently can never be one draw (Black:
// the wall and its light, 0 of 3,079 runs a second, 46,000 pieces). When the first slot leaves the same whatever was there, tests Z with "greater
// or equal" and writes it, and the other goes over the same triangles, the run is every piece of the first and then every piece of the
// second, for "Pares juntos"'s reasons (333, below): a pixel ends with its nearest first pass and that piece's own second. Its rules are wider
// (ForjaAbPassRules), and this goes with "GS en dos hilos" too.
std::atomic<int> g_forja_gs_ab_passes{0};
std::atomic<bool> g_forja_gs_ab_passes_auto{false};
std::atomic<bool> g_forja_gs_ab_passes_ceiling{false};
FORJA_BACK_S u64 g_forja_ab_pass_n[ForjaAbPassCount] = {};
std::atomic<bool> g_forja_gs_ab_regs{true};
std::atomic<int> g_forja_gs_lotes{1}; // 574 in the app: ForjaLotes.inl, ForjaStripInOrder.h
std::atomic<int> g_forja_gs_strip8{1}; // 579 in the app, "Tiras de a ocho": ForjaLotes.inl, ForjaStrip8; 0: vertex by vertex
std::atomic<int> g_forja_gs_funde{1}; // 579 in the app, "Material y luz en un dibujo"
std::atomic<int> g_forja_gs_funde_level{1};
// 579 in the app, "A/B ligero": a run's palettes aren't copied to be looked at, and a kept pass doesn't go through the beginning of every draw. 0: as before.
std::atomic<int> g_forja_gs_ab_light{1};
FORJA_BACK_S u64 g_forja_funde_n[ForjaFundeCount] = {};
FORJA_BACK_S u64 g_forja_funde_why[24] = {};
std::atomic<int> g_forja_gs_in_place{1}; // 579 in the app, "Vertices en su sitio": ForjaGsDosHilos.cpp; 0: each draw's are copied into its packet
std::atomic<int> g_forja_gs_nap{1}; // 587 in the app, "Siesta sin llamada": GS/ForjaGsDosHilos.cpp; 0: the back wakes the front with a call
std::atomic<int> g_forja_gs_lead{0}; // 587, "Ventaja corta": how many draws the front may be ahead (0: as many as fit in the queues)
std::atomic<int> g_forja_gs_run_brief{1}; // 592 in the app, "Corrida corta": GSState::ForjaFundeKnownPairs; 0: each segment by its cases
std::atomic<int> g_forja_gs_fetch{1}; // 592 in the app, "Paquetes a tiempo": the same file; 0: the next packet's first 1024 bytes, for each one
std::atomic<int> g_forja_gs_tell{1}; // 593 in the app, "Avisos por tanda": the same file; 0: the back is told at the end of each GIF packet
std::atomic<int> g_forja_gs_whole{1}; // 593 in the app, "Subida entera": GSState::ForjaUploads; 0: register by register, and two packets for each upload
std::atomic<int> g_forja_gs_hot{1}; // 579 in the app, "Anillo caliente": the same file; 0: its queues go round whole
std::atomic<int> g_forja_gs_pal_once{1}; // 579 in the app, "Paletas repetidas": GSState::ForjaOweClut; 0: every load goes to the back
std::atomic<int> g_forja_gs_run_trace{1}; // 579 in the app, "Traza en la tira": GSState::ForjaRunAdd; 0: FindMinMax when the draw goes
std::atomic<int> g_forja_gs_same_known{1}; // 588 in the app, "Misma malla sabida": the same function; 0: the back reads both pieces again to know it
FORJA_BACK_S u64 g_forja_gs_same_n[2] = {}; // the pairs that the front knew, and those that were compared
std::atomic<int> g_forja_gs_again{1}; // 579 in the app, "Vuelta de pareja": GSState::ForjaAbAgain and ForjaAbSwitchAgain; 0: every cut the long way
std::atomic<int> g_forja_gs_regs{1}; // 585 in the app, "Registros de una vez": GSState::Transfer; 0: every tag the usual way
std::atomic<int> g_forja_gs_sprites{1}; // 585, "Sprites de una vez": ForjaLotes.inl, ForjaSprites; 0: register by register, as before
std::atomic<int> g_forja_gs_copy_trace{1}; // 585, "Traza en la copia": ForjaLotes.inl, ForjaStrip8 with the made ones; 0: ForjaRunAdd after it
std::atomic<int> g_forja_gs_far{1}; // 594 in the app, "Subida lejos": GSState::ForjaUploadFar; 0: CheckWriteOverlap for every piece of an upload
std::atomic<int> g_forja_gs_cut_meter{0}; // 579: the counters of ApplyTEX0's cuts (138 to 182: "Tramos de paleta", "A/B en un dibujo"), only with vm-gs-cortes-medidor
// 579 in the app, "Juntar siempre": what the registers say can be one draw (ForjaGsFunde.h, a material and its light) is joined always: also when the
// pair is at rest because its two configurations differed (the 189's 15 runs: ~3,400 draws a frame of Battlefield 2 went one by one for it), and
// also when both use the same context (the terrain). 0: as before.
std::atomic<int> g_forja_gs_ab_always{1};
FORJA_FRONT_S u64 g_forja_ab_by_rule = 0, g_forja_ab_same_ctx = 0, g_forja_ab_no_mesh = 0; // runs of each kind; pairs that weren't the same mesh
FORJA_FRONT_S u64 g_forja_ab_switches = 0;
FORJA_BACK_S u64 g_forja_ab_flushes = 0, g_forja_ab_one_draws = 0, g_forja_ab_one_segs = 0, g_forja_ab_replays = 0,
	g_forja_ab_replay_segs = 0, g_forja_ab_capture_fail = 0, g_forja_ab_mismatch = 0;
FORJA_BACK_S u64 g_forja_ab_alpha_retries = 0, g_forja_ab_alpha_retry_ok = 0; // 188: second tries with the union of the alpha ranges
FORJA_FRONT_S u64 g_forja_ab_skipped = 0; // 189: runs drawn piece by piece without trying, their pair having failed lately
FORJA_FRONT_S static u64 s_forja_ab_tex[2] = {};
FORJA_FRONT_S static u32 s_forja_ab_ctx[2] = {};
FORJA_FRONT_S static bool s_forja_ab_two = false;
extern void ProbeLog(const char* format, ...); // ps4/core/ProbeLoggerPS4.cpp (compilation 139: the examples)
FORJA_FRONT_S u64 g_forja_pal_draws = 0, g_forja_pal_saved = 0, g_forja_pal_saved16 = 0;
FORJA_FRONT_S static bool s_forja_pal_join = false; // the draw this palette cut flushes could have gone on
FORJA_FRONT_S static u32 s_forja_pal_joins = 0, s_forja_pal_seen[16] = {}, s_forja_pal_seen_n = 0, s_forja_pal_over = 0;

static inline void ForjaPalSeen(u32 key)
{
	for (u32 k = 0; k < s_forja_pal_seen_n; k++)
	{
		if (s_forja_pal_seen[k] == key)
			return;
	}
	if (s_forja_pal_seen_n < 16)
		s_forja_pal_seen[s_forja_pal_seen_n++] = key;
	else
		s_forja_pal_over++; // palettes beyond the first 16 of the run (they could repeat: a high estimate of the extra draws)
}

static inline void ForjaPalRunFlush(bool joinable)
{
	g_forja_pal_draws++;
	if (joinable)
	{
		s_forja_pal_joins++;
		return;
	}
	if (s_forja_pal_joins > 0)
	{
		const u32 len = s_forja_pal_joins + 1;
		g_forja_pal_runs[len <= 2 ? 0 : len <= 4 ? 1 : len <= 8 ? 2 : len <= 16 ? 3 : 4]++;
		g_forja_pal_saved += s_forja_pal_joins;
		const u32 palettes = s_forja_pal_seen_n + s_forja_pal_over;
		const u32 extra = palettes > 16 ? (palettes - 1) / 16 : 0;
		g_forja_pal_saved16 += s_forja_pal_joins > extra ? s_forja_pal_joins - extra : 0;
	}
	s_forja_pal_joins = s_forja_pal_seen_n = s_forja_pal_over = 0;
}
// Forja SX2 (349 in the app, test version): "Franjas juntas" ([Forja] GSFranjas). Shadow of the Colossus paints every full-screen pass
// (bloom, haze, the copies to smaller targets) in strips 64 pixels wide, a PS2 trick for the GS's page buffer: the same sprite, byte by
// byte, eight times, with only the scissor moving to the next strip. Each one was a draw: 121 of the ~480 a refresh in its heavy view
// (the PC's count of the 348's GS dump), all of them exact tilings. Here the cut waits for the sprite: if it is the pending one again and
// its strip follows the last, the pending sprite only grows its scissor. No pixel is in two strips, so each is still painted once by the
// same sprite. Not when the texture reads what the sprite writes: a strip could read the one before.
std::atomic<int> g_forja_gs_franjas{0};
u32 g_forja_franjas_n[3] = {}; // strips joined; cut by other vertices; cut because they read what they write

// The pending sprite and the vertex to come differ in the scissor only, and it is the strip to the right or below.
bool GSState::ForjaFranjaWaits() const
{
	if (g_forja_gs_franjas.load(std::memory_order_relaxed) == 0 || m_env.PRIM.PRIM != GS_SPRITE || m_prev_env.PRIM.PRIM != GS_SPRITE ||
		m_env.PRIM.AA1 || m_index->tail != 2 || m_vertex->head != 2 || m_vertex->tail > 3 || m_forja_ab.used || m_forja_pares.used ||
		GSConfig.UserHacks_DrawBuffering || GSConfig.SkipDrawEnd > 0 || GSConfig.GetSkipCountFunctionId >= 0) // those count draws
		return false;
	const u32 ctx = m_env.PRIM.CTXT;
	const GIFRegSCISSOR& a = m_prev_env.CTXT[ctx].SCISSOR;
	const GIFRegSCISSOR& b = m_env.CTXT[ctx].SCISSOR;
	if (b.SCAX1 < b.SCAX0 || b.SCAY1 < b.SCAY0)
		return false;
	return (b.SCAY0 == a.SCAY0 && b.SCAY1 == a.SCAY1 && b.SCAX0 == a.SCAX1 + 1) ||
		   (b.SCAX0 == a.SCAX0 && b.SCAX1 == a.SCAX1 && b.SCAY0 == a.SCAY1 + 1);
}

// Whether the sprite's texture can touch the colour or depth it writes in `drawn` (whole pages, wrapping around the GS's memory).
bool GSState::ForjaFranjaReadsItself(const GSDrawingContext& c, const GSVector4i& drawn) const
{
	if (!m_prev_env.PRIM.TME && c.ZBUF.ZMSK && (!c.TEST.ZTE || c.TEST.ZTST <= ZTST_ALWAYS))
		return false;
	if (m_prev_env.PRIM.TME && ((c.TEX1.MXL > 0 && c.TEX1.MMIN >= 2) || c.CLAMP.WMS > CLAMP_CLAMP || c.CLAMP.WMT > CLAMP_CLAMP || c.TEX0.TBW == 0 ||
		c.TEX0.TW > 10 || c.TEX0.TH > 10 || c.TEX0.TBW * 64u < static_cast<u32>(GSLocalMemory::m_psm[c.TEX0.PSM].pgs.x))) // (less than a page wide)
		return true;
	// [start, end) in blocks of the pages of rows y0-y1 up to column x1.
	const auto range = [](u32 bp, u32 bw, u32 psm, int x1, int y0, int y1, u32* start, u32* end) {
		const GSVector2i& pgs = GSLocalMemory::m_psm[psm].pgs;
		const u32 across = std::max<u32>(1, (bw * 64) / pgs.x);
		*start = (bp & ~31u) + static_cast<u32>(y0 / pgs.y) * across * 32;
		const u32 last = (static_cast<u32>((y1 + pgs.y - 1) / pgs.y) - 1) * across + std::max<u32>(across, (x1 + pgs.x - 1) / pgs.x);
		*end = (bp & ~31u) + last * 32 + ((bp & 31u) ? 32 : 0);
	};
	// The depth it tests or writes over the colour it writes: a strip could test the one before.
	u32 w0, w1, z0, z1;
	range(c.FRAME.Block(), c.FRAME.FBW, c.FRAME.PSM, drawn.z, drawn.y, drawn.w, &w0, &w1);
	range(c.ZBUF.Block(), c.FRAME.FBW, c.ZBUF.PSM, drawn.z, drawn.y, drawn.w, &z0, &z1);
	const auto meet = [](u32 a0, u32 a1, u32 b0, u32 b1) {
		return (a0 < b1 && b0 < a1) || (a0 + GS_MAX_BLOCKS < b1 && b0 < a1 + GS_MAX_BLOCKS) || (a0 < b1 + GS_MAX_BLOCKS && b0 + GS_MAX_BLOCKS < a1);
	};
	if ((!c.ZBUF.ZMSK || (c.TEST.ZTE && c.TEST.ZTST > ZTST_ALWAYS)) && meet(z0, z1, w0, w1))
		return true;
	if (!m_prev_env.PRIM.TME)
		return false;
	// The rows of the texture it reads, two texels more for the filter; all of them if it goes past an edge.
	const int th = 1 << c.TEX0.TH;
	float v[2];
	for (u32 i = 0; i < 2; i++)
	{
		const GSVertex& vt = m_vertex->buff[i];
		v[i] = m_prev_env.PRIM.FST ? static_cast<float>(vt.V) / 16.0f : (vt.ST.T / vt.RGBAQ.Q) * static_cast<float>(th);
	}
	int v0 = 0, v1 = th;
	if (std::min(v[0], v[1]) >= 0.0f && std::max(v[0], v[1]) <= static_cast<float>(th)) // (false with a NaN)
	{
		const bool repeats = std::min(v[0], v[1]) < 2.0f || std::max(v[0], v[1]) > static_cast<float>(th) - 2.0f;
		if (c.CLAMP.WMT == CLAMP_CLAMP || !repeats)
		{
			v0 = std::max(0, static_cast<int>(std::min(v[0], v[1])) - 2);
			v1 = std::min(th, static_cast<int>(std::max(v[0], v[1])) + 3);
		}
	}
	u32 t0, t1;
	range(c.TEX0.TBP0, c.TEX0.TBW, c.TEX0.PSM, 1 << c.TEX0.TW, v0, v1, &t0, &t1);
	return meet(t0, t1, w0, w1) || (!c.ZBUF.ZMSK && meet(t0, t1, z0, z1));
}

// A sprite's vertex while a cut waits. True: it was the strip's second one, and the strip is in the pending sprite. False: the usual way
// (after the cut, if this sprite isn't the pending one's next strip).
bool GSState::ForjaFranjaKick(u32 skip)
{
	GSVertexBuff& vb = *m_vertex;
	if (m_index->tail == 0) // flushed by something else in between
	{
		m_forja_franja = 0;
		return false;
	}
	if (vb.tail == vb.head || skip != 0) // its first vertex, or a sprite that isn't drawn
		return false;
	if (m_forja_franja == 1 && m_index->tail == 2 && vb.head == 2 && vb.tail == 3)
	{
		// The first vertex's Q is the second's (VertexKick), or not used.
		const GSVertex& old0 = vb.buff[0];
		const GSVertex& new0 = vb.buff[2];
		const bool same = std::memcmp(&old0.m[1], &new0.m[1], 16) == 0 && old0.ST.U64 == new0.ST.U64 &&
						  old0.RGBAQ.U32[0] == new0.RGBAQ.U32[0] && std::memcmp(&vb.buff[1], &m_v, sizeof(GSVertex)) == 0;
		if (same)
		{
			const u32 ctx = m_env.PRIM.CTXT;
			GSDrawingContext& pc = m_prev_env.CTXT[ctx];
			const GIFRegSCISSOR one = pc.SCISSOR;
			pc.SCISSOR.SCAX1 = std::max<u32>(one.SCAX1, m_env.CTXT[ctx].SCISSOR.SCAX1);
			pc.SCISSOR.SCAY1 = std::max<u32>(one.SCAY1, m_env.CTXT[ctx].SCISSOR.SCAY1);
			pc.UpdateScissor();
			// The sprite's rectangle as VertexKick has it.
			const GSVector4i p0 = GSVector4i(vb.buff[0].m[1]).xxxx().u16to32().sub32(m_xyof);
			const GSVector4i p1 = GSVector4i(vb.buff[1].m[1]).xxxx().u16to32().sub32(m_xyof);
			GSVector4i bbox = p0.runion(p1);
			if (m_nativeres)
				bbox = ((bbox + GSVector4i(0xF, 0xF, -1, -1)) & GSVector4i(~0xF)) + GSVector4i(0, 0, 1, 1);
			else
				bbox -= ((bbox & GSVector4i(0xF)) == GSVector4i(0)) & GSVector4i(0, 0, 1, 1);
			const GSVector4i drawn = (bbox.sra32<4>() + GSVector4i(0, 0, 1, 1)).rintersect(pc.scissor.in);
			if (!drawn.rempty() && !ForjaFranjaReadsItself(pc, drawn))
			{
				temp_draw_rect = drawn;
				vb.tail = vb.head;
				m_forja_franja = 2; // the scissor stays marked: the game's is this strip, the pending sprite's is them all
				if (!m_forja_quiet) [[likely]]
					g_forja_franjas_n[0]++;
				return true;
			}
			pc.SCISSOR = one;
			pc.UpdateScissor();
			if (!m_forja_quiet) [[likely]]
				g_forja_franjas_n[2]++;
		}
		else if (!m_forja_quiet) [[likely]]
			g_forja_franjas_n[1]++;
	}
	// The cut CheckFlushes left waiting; the sprite's first vertex goes with the next draw.
	m_forja_franja = 0;
	if (!m_forja_quiet) [[likely]]
		ForjaNoteDrawSplit(m_dirty_gs_regs);
	SetDrawBuffDirty();
	// 354: the draw goes without that vertex, as when the cut comes with the register (the renderer looks at how many there are).
	const GSVertex first = vb.buff[vb.head];
	vb.tail = vb.head;
	FlushBuffers(false, false);
	ResetDrawBufferIdx();
	m_vertex->buff[m_vertex->head] = first;
	m_vertex->tail = m_vertex->head + 1;
	return false;
}
#endif

__inline void GSState::CheckFlushes()
{
#if defined(PCSX2_PS4)
	m_forja_franja = 0;
	if (m_forja_ab.expect && (ForjaAbSwitchAgain() || ForjaAbSwitch())) // 183 in the app, "A/B en un dibujo" (579: "Vuelta de pareja")
		return;
	if (m_forja_pares.expect && ForjaParesSwitch()) // 333 in the app (test version), "Pares juntos"
		return;
#endif
	if (m_dirty_gs_regs && m_index->tail > 0)
	{
#if defined(PCSX2_PS4)
		if (m_dirty_gs_regs == (1u << DIRTY_REG_SCISSOR) && ForjaFranjaWaits()) // 349 in the app (test version), "Franjas juntas"
		{
			m_forja_franja = 1;
			return;
		}
#endif
		if (TestDrawChanged())
		{
#if defined(PCSX2_PS4)
			if (!m_forja_quiet) [[likely]]
				ForjaNoteDrawSplit(m_dirty_gs_regs);
#endif
			SetDrawBuffDirty();
			if (!CanBufferNewDraw())
			{
				FlushBuffers(false, false);
				ResetDrawBufferIdx();
			}
		}
	}
}

void GSState::GIFPackedRegHandlerNull(const GIFPackedReg* RESTRICT r)
{
}

void GSState::GIFPackedRegHandlerRGBA(const GIFPackedReg* RESTRICT r)
{
	const GSVector4i mask = GSVector4i::load(0x0c080400);
	const GSVector4i v = GSVector4i::load<false>(r).shuffle8(mask);

	m_v.RGBAQ.U32[0] = (u32)GSVector4i::store(v);

	m_v.RGBAQ.Q = m_q;
}

void GSState::GIFPackedRegHandlerSTQ(const GIFPackedReg* RESTRICT r)
{
	const GSVector4i st = GSVector4i::loadl(&r->U64[0]);

	GSVector4i q = GSVector4i::loadl(&r->U64[1]);
	GSVector4i::storel(&m_v.ST, st);

	// Vexx (character shadow)
	// q = 0 (st also 0 on the first 16 vertices), setting it to 1.0f to avoid div by zero later
	q = q.blend8(GSVector4i::cast(GSVector4(FLT_MIN)), q == GSVector4i::zero());

	// Suikoden 4
	// creates some nan for Q. Let's avoid undefined behavior (See GIFRegHandlerRGBAQ)
	q = GSVector4i::cast(GSVector4::cast(q).replace_nan(GSVector4::m_max));

	GSVector4::store(&m_q, GSVector4::cast(q));

	// hide behind a define for now to avoid spam in the above cases for users
#if defined(PCSX2_DEVBUILD) || defined(_DEBUG)
	if (std::isnan(m_v.ST.S) || std::isnan(m_v.ST.T))
		Console.Warning("S or T is nan");
#endif
}

void GSState::GIFPackedRegHandlerUV(const GIFPackedReg* RESTRICT r)
{
	const GSVector4i v = GSVector4i::loadl(r) & GSVector4i::x00003fff();

	m_v.UV = (u32)GSVector4i::store(v.ps32(v));
}

void GSState::GIFPackedRegHandlerUV_Hack(const GIFPackedReg* RESTRICT r)
{
	const GSVector4i v = GSVector4i::loadl(r) & GSVector4i::x00003fff();

	m_v.UV = (u32)GSVector4i::store(v.ps32(v));

	m_isPackedUV_HackFlag = true;
}

template <u32 prim, u32 adc, bool auto_flush>
void GSState::GIFPackedRegHandlerXYZF2(const GIFPackedReg* RESTRICT r)
{
	const bool skip = adc || r->XYZF2.Skip();

	if (!skip || GSUtil::GetPrimClass(m_prev_env.PRIM.PRIM) != GSUtil::GetPrimClass(m_env.PRIM.PRIM) || (m_dirty_gs_regs & (1 << DIRTY_REG_XYOFFSET)))
		CheckFlushes();

	GSVector4i xy = GSVector4i::loadnt(r);
	GSVector4i zf = xy.zwzw();

	xy = xy.upl16(xy.srl<4>()).upl32(GSVector4i::load((int)m_v.UV));
	zf = zf.srl32<4>() & GSVector4i::x00ffffff().upl32(GSVector4i::x000000ff());

	m_v.m[1] = xy.upl32(zf);

	VertexKick<prim, auto_flush>(skip);
}

template <u32 prim, u32 adc, bool auto_flush>
void GSState::GIFPackedRegHandlerXYZ2(const GIFPackedReg* RESTRICT r)
{
	const bool skip = adc || r->XYZ2.Skip();

	if (!skip || GSUtil::GetPrimClass(m_prev_env.PRIM.PRIM) != GSUtil::GetPrimClass(m_env.PRIM.PRIM) || (m_dirty_gs_regs & (1 << DIRTY_REG_XYOFFSET)))
		CheckFlushes();

	const GSVector4i xy = GSVector4i::loadnt(r);
	const GSVector4i z = xy.zzzz();
	const GSVector4i xyz = xy.upl16(xy.srl<4>()).upl32(z);

	m_v.m[1] = xyz.upl64(GSVector4i::loadl(&m_v.UV));

	VertexKick<prim, auto_flush>(skip);
}

void GSState::GIFPackedRegHandlerFOG(const GIFPackedReg* RESTRICT r)
{
	m_v.FOG = r->FOG.F;
}

void GSState::GIFPackedRegHandlerA_D(const GIFPackedReg* RESTRICT r)
{
	(this->*m_fpGIFRegHandlers[r->A_D.ADDR & 0x7F])(&r->r);
}

void GSState::GIFPackedRegHandlerNOP(const GIFPackedReg* RESTRICT r)
{
}

template <u32 prim, bool auto_flush>
void GSState::GIFPackedRegHandlerSTQRGBAXYZF2(const GIFPackedReg* RESTRICT r, u32 size)
{
	pxAssert(size > 0 && size % 3 == 0);

	CheckFlushes();

	if constexpr (prim == GS_TRIANGLESTRIP || prim == GS_TRIANGLELIST) // 574 in the app
	{
		static constexpr ForjaFormat f = {0, 3, 3, 1, 0, 1, 0, 0, 2, true, true, false, false, true, true, true};
		if ((!auto_flush || ForjaNoAutoFlush(prim)) && ForjaBatch<prim, false>(r, size / 3, f, false)) [[likely]]
		{
			m_q = (r + size)[-3].STQ.Q; // size can be 0, after a packet that came cut
			return;
		}
	}

	const GIFPackedReg* RESTRICT r_end = r + size;

	while (r < r_end)
	{
		const GSVector4i st = GSVector4i::loadl(&r[0].U64[0]);
		GSVector4i q = GSVector4i::loadl(&r[0].U64[1]);
		const GSVector4i rgba = (GSVector4i::load<false>(&r[1]) & GSVector4i::x000000ff()).ps32().pu16();

		q = q.blend8(GSVector4i::cast(GSVector4(FLT_MIN)), q == GSVector4i::zero()); // see GIFPackedRegHandlerSTQ

		m_v.m[0] = st.upl64(rgba.upl32(q)); // TODO: only store the last one

		GSVector4i xy = GSVector4i::loadl(&r[2].U64[0]);
		GSVector4i zf = GSVector4i::loadl(&r[2].U64[1]);
		xy = xy.upl16(xy.srl<4>()).upl32(GSVector4i::load((int)m_v.UV));
		zf = zf.srl32<4>() & GSVector4i::x00ffffff().upl32(GSVector4i::x000000ff());

		m_v.m[1] = xy.upl32(zf); // TODO: only store the last one

		VertexKick<prim, auto_flush>(r[2].XYZF2.Skip());

		r += 3;
	}

	m_q = r[-3].STQ.Q; // remember the last one, STQ outputs this to the temp Q each time
}

template <u32 prim, bool auto_flush>
void GSState::GIFPackedRegHandlerSTQRGBAXYZ2(const GIFPackedReg* RESTRICT r, u32 size)
{
	pxAssert(size > 0 && size % 3 == 0);

	CheckFlushes();

	if constexpr (prim == GS_TRIANGLESTRIP || prim == GS_TRIANGLELIST) // 574 in the app
	{
		static constexpr ForjaFormat f = {0, 3, 3, 1, 0, 1, 0, 0, 2, true, true, false, false, false, true, true};
		if ((!auto_flush || ForjaNoAutoFlush(prim)) && ForjaBatch<prim, false>(r, size / 3, f, false)) [[likely]]
		{
			m_q = (r + size)[-3].STQ.Q; // size can be 0, after a packet that came cut
			return;
		}
	}

	const GIFPackedReg* RESTRICT r_end = r + size;

	while (r < r_end)
	{
		const GSVector4i st = GSVector4i::loadl(&r[0].U64[0]);
		GSVector4i q = GSVector4i::loadl(&r[0].U64[1]);
		const GSVector4i rgba = (GSVector4i::load<false>(&r[1]) & GSVector4i::x000000ff()).ps32().pu16();

		q = q.blend8(GSVector4i::cast(GSVector4(FLT_MIN)), q == GSVector4i::zero()); // see GIFPackedRegHandlerSTQ

		m_v.m[0] = st.upl64(rgba.upl32(q)); // TODO: only store the last one

		const GSVector4i xy = GSVector4i::loadl(&r[2].U64[0]);
		const GSVector4i z = GSVector4i::loadl(&r[2].U64[1]);
		const GSVector4i xyz = xy.upl16(xy.srl<4>()).upl32(z);

		m_v.m[1] = xyz.upl64(GSVector4i::loadl(&m_v.UV)); // TODO: only store the last one

		VertexKick<prim, auto_flush>(r[2].XYZ2.Skip());

		r += 3;
	}

	m_q = r[-3].STQ.Q; // remember the last one, STQ outputs this to the temp Q each time
}

void GSState::GIFPackedRegHandlerNOP(const GIFPackedReg* RESTRICT r, u32 size)
{
}

void GSState::GIFRegHandlerNull(const GIFReg* RESTRICT r)
{
}

__forceinline void GSState::ApplyPRIM(u32 prim)
{
	if (m_env.PRMODECONT.AC == 1)
	{
		m_env.PRIM.U32[0] = prim;

		UpdateContext();
	}
	else
		m_env.PRIM.PRIM = prim & 0x7;

	if ((m_prev_env.PRIM.U32[0] ^ m_env.PRIM.U32[0]) & PRIM_REG_MASK)
		m_dirty_gs_regs |= (1 << DIRTY_REG_PRIM);
	else
		m_dirty_gs_regs &= ~(1<< DIRTY_REG_PRIM);

	UpdateVertexKick();

	pxAssert(m_index->tail == 0 || m_index->buff[m_index->tail - 1] + 1 == m_vertex->next);

	if (m_index->tail == 0)
		m_vertex->next = 0;

	m_vertex->head = m_vertex->tail = m_vertex->next; // remove unused vertices from the end of the vertex buffer
}

void GSState::GIFRegHandlerPRIM(const GIFReg* RESTRICT r)
{
	ALIGN_STACK(32);

	ApplyPRIM(r->PRIM.U32[0]);
}

void GSState::GIFRegHandlerRGBAQ(const GIFReg* RESTRICT r)
{
	const GSVector4i rgbaq = (GSVector4i)r->RGBAQ;

	GSVector4i q = rgbaq.blend8(GSVector4i::cast(GSVector4::m_one), rgbaq == GSVector4i::zero()).yyyy(); // see GIFPackedRegHandlerSTQ

	// Silent Hill output a nan in Q to emulate the flash light. Unfortunately it
	// breaks GSVertexTrace code that rely on min/max.

	q = GSVector4i::cast(GSVector4::cast(q).replace_nan(GSVector4::m_max));

	m_v.RGBAQ = rgbaq.upl32(q);
}

void GSState::GIFRegHandlerST(const GIFReg* RESTRICT r)
{
	m_v.ST = r->ST;

#if defined(PCSX2_DEVBUILD) || defined(_DEBUG)
	if (std::isnan(m_v.ST.S) || std::isnan(m_v.ST.T))
		Console.Warning("S or T is nan");
#endif
}

void GSState::GIFRegHandlerUV(const GIFReg* RESTRICT r)
{
	m_v.UV = r->UV.U32[0] & 0x3fff3fff;
}

void GSState::GIFRegHandlerUV_Hack(const GIFReg* RESTRICT r)
{
	m_v.UV = r->UV.U32[0] & 0x3fff3fff;

	m_isPackedUV_HackFlag = false;
}

template <u32 prim, u32 adc, bool auto_flush>
void GSState::GIFRegHandlerXYZF2(const GIFReg* RESTRICT r)
{
	if (!adc || GSUtil::GetPrimClass(m_prev_env.PRIM.PRIM) != GSUtil::GetPrimClass(m_env.PRIM.PRIM) || (m_dirty_gs_regs & (1 << DIRTY_REG_XYOFFSET)))
		CheckFlushes();

	const GSVector4i xyzf = GSVector4i::loadl(&r->XYZF);
	const GSVector4i xyz = xyzf & (GSVector4i::xffffffff().upl32(GSVector4i::x00ffffff()));
	const GSVector4i uvf = GSVector4i::load((int)m_v.UV).upl32(xyzf.srl32<24>().srl<4>());

	m_v.m[1] = xyz.upl64(uvf);

	VertexKick<prim, auto_flush>(adc);
}

template <u32 prim, u32 adc, bool auto_flush>
void GSState::GIFRegHandlerXYZ2(const GIFReg* RESTRICT r)
{
	if (!adc || GSUtil::GetPrimClass(m_prev_env.PRIM.PRIM) != GSUtil::GetPrimClass(m_env.PRIM.PRIM) || (m_dirty_gs_regs & (1 << DIRTY_REG_XYOFFSET)))
		CheckFlushes();

	m_v.m[1] = GSVector4i::load(&r->XYZ, &m_v.UV);

	VertexKick<prim, auto_flush>(adc);
}

template <int i>
void GSState::ApplyTEX0(GIFRegTEX0& TEX0)
{
	// TODO: Paletted Formats
	// 8-bit and 4 bit formats need to be addressed with a buffer width divisible 2.
	// However, not doing so is possible and does have a behavior on the GS.
	// When implementing such code care must be taken not to apply it unless it is
	// used for a draw. Galaxy Angel will send TEX0 with a PSM of T8 and a TBW of 7
	// only to immediately update it to CT32 with TEX2. The old code used to apply a
	// correction on the TEX0 setting which caused the game to draw the CT32 texture
	// with an incorrect buffer width.
	//
	// Bouken Jidai Katsugeki Goemon apparently uses a TBW of 1 but this game is currently
	// extremely broken for the same reasons as MLB Power Pros in that it spams TEX0 with
	// complete garbage making for a nice 1G heap of GSOffset.

	GL_REG("Apply TEX0_%d = 0x%x_%x", i, TEX0.U32[1], TEX0.U32[0]);

#if defined(PCSX2_PS4)
	const u64 forja_raw = TEX0.U64; // 579
#endif

	if ((TEX0.PSM & 0x7) >= 3 && m_mem.m_clut.CanLoadCLUT(TEX0))
	{
		m_mem.m_clut.ClearDrawInvalidity();
		m_mem.m_clut.SetNextCLUTTEX0(TEX0.U64);
		CheckCLUTValidity(m_prev_env.PRIM.PRIM);
	}

	// Even if TEX0 did not change, a new palette may have been uploaded and will overwrite the currently queued for drawing.
	const bool wt = m_mem.m_clut.WriteTest(TEX0, m_env.TEXCLUT);

	// No need to flush on CLUT if we aren't texture mapping.
	if (wt)
	{
#if defined(PCSX2_PS4)
		m_forja_clut_note = 0; // 335
		// Compilation 138: "Tramos de paleta" (above), only counting; the flush below is as it was.
		if (!m_forja_quiet) [[likely]]
			s_forja_pal_join = false;
		// (579: several thousand times a frame in Battlefield 2, so only when asked for.)
		if ((g_forja_gs_cut_meter.load(std::memory_order_relaxed) | g_forja_pal_detail.load(std::memory_order_relaxed)) != 0 && !m_forja_quiet &&
			m_index->tail > 0 && m_prev_env.PRIM.TME && (m_prev_env.CTXT[m_prev_env.PRIM.CTXT].TEX0.PSM & 0x7) >= 3) [[unlikely]]
		{
			const GIFRegTEX0& pending = m_prev_env.CTXT[m_prev_env.PRIM.CTXT].TEX0;
			const u64 diff = (pending.U64 ^ TEX0.U64) & 0x1fffffffffull;
			int why = -1;
			if (m_prev_env.PRIM.CTXT != static_cast<u32>(i))
				why = 0; // another context
			else if (diff != 0 && (diff & ~0x3fffull) == 0)
				why = 1; // the same size and format at another address (TBP0)
			else if (diff != 0)
				why = 2; // another size or format
			else if ((TEX0.PSM != PSMT8 && TEX0.PSM != PSMT4) || pending.CPSM != (TEX0.CPSM & 0xa) || pending.CSM != TEX0.CSM)
				why = 3; // a format the table would not cover yet
			else if ((m_dirty_gs_regs & ~(1u << DIRTY_REG_TEX0)) != 0)
				why = 4; // another register cuts the draw anyway
			else if (m_vertex->tail != m_vertex->next)
				why = 5; // half a primitive sent
			// 180 in the app, "A/B en un dibujo" (counting only).
			{
				constexpr u64 kNoCld = (1ull << 61) - 1;
				const u32 a = m_prev_env.PRIM.CTXT;
				if (s_forja_ab_mark + 1 != g_forja_draws_total) // another flush since the last joinable cut: a new run starts with this draw
				{
					if (s_forja_ab_mark < ~0ull - 1) // 181: the last cut was joinable, so something else flushed in between
						g_forja_ab_broken++;
					if (s_forja_ab_draws > 0) // 181: how long the run that ends was
					{
						const u64 n = s_forja_ab_draws;
						g_forja_ab_len[n <= 1 ? 0 : n == 2 ? 1 : n <= 4 ? 2 : n <= 8 ? 3 : n <= 16 ? 4 : 5]++;
					}
					s_forja_ab_draws = 1;
					s_forja_ab_tex[0] = pending.U64 & kNoCld;
					s_forja_ab_ctx[0] = a;
					s_forja_ab_two = false;
					g_forja_ab_runs++;
				}
				const GSDrawingContext& pc = m_prev_env.CTXT[a];
				const GSDrawingContext& nc = m_env.CTXT[i];
				// 181: the first reason found, in this order; 11 = joinable but for the scissor; 0 = joinable as it is.
				int block = 0;
				if (why != 0)
					block = 1; // not "another context" (the same context: another address, size or format)
				else if (TEX0.PSM != PSMT4 && TEX0.PSM != PSMT8)
					block = 2;
				else if (pc.FRAME.U64 != nc.FRAME.U64 || pc.ZBUF.U64 != nc.ZBUF.U64)
					block = 3;
				else if (pc.TEST.U64 != nc.TEST.U64)
					block = 4;
				else if (pc.ALPHA.U64 != nc.ALPHA.U64 || pc.FBA.U64 != nc.FBA.U64)
					block = 5;
				else if (pc.CLAMP.U64 != nc.CLAMP.U64)
					block = 6;
				else if (pc.XYOFFSET.U64 != nc.XYOFFSET.U64)
					block = 8;
				if (block == 0)
				{
					const u64 t = TEX0.U64 & kNoCld;
					const u32 b = static_cast<u32>(i);
					if (t == s_forja_ab_tex[0] && b == s_forja_ab_ctx[0])
						block = 0;
					else if (s_forja_ab_two)
						block = (t == s_forja_ab_tex[1] && b == s_forja_ab_ctx[1]) ? 0 : 9; // a third texture in the run
					else
					{
						s_forja_ab_tex[1] = t;
						s_forja_ab_ctx[1] = b;
						s_forja_ab_two = true;
					}
				}
				// 182 in the app: TEX1 checked last too (the 181: one texture of the pair has mipmaps (MXL 3) and the other none, so TEX1
				// differs in ~24,000 of ~33,000 cuts a second); 7 = joinable but for TEX1 (each texture would keep its own in the shader).
				// Runs go on through 0, 7 and 11: the lengths are those of the full design.
				if (block == 0 && pc.TEX1.U64 != nc.TEX1.U64)
					block = 7;
				else if (block == 0 && pc.SCISSOR.U64 != nc.SCISSOR.U64)
					block = 11;
				g_forja_ab_block[block]++;
				if (block == 0 || block == 7 || block == 11)
				{
					if (block == 0)
						g_forja_ab_joinable++;
					else if (block == 11)
						g_forja_ab_joinable_sc++;
					s_forja_ab_draws++;
					s_forja_ab_mark = g_forja_draws_total; // the flush this cut makes below is the only one allowed before the next cut
				}
				else
					s_forja_ab_mark = ~0ull - 1;
			}
			if (g_forja_pal_detail.load(std::memory_order_relaxed) > 0) // 178 in the app
			{
				g_forja_pal_detail.fetch_sub(1, std::memory_order_relaxed);
				const GSDrawingContext& pc = m_prev_env.CTXT[m_prev_env.PRIM.CTXT];
				const GSDrawingContext& nc = m_env.CTXT[i];
				ProbeLog("GS cut detail (178): why %d, context %u -> %d, pending %u indices prim %u; pending TEX0 %016llx FRAME %016llx ZBUF %016llx "
						 "ALPHA %016llx TEST %016llx CLAMP %016llx; new TEX0 %016llx FRAME %016llx ZBUF %016llx ALPHA %016llx TEST %016llx CLAMP %016llx\n",
					why, static_cast<unsigned>(m_prev_env.PRIM.CTXT), i, m_index->tail, static_cast<unsigned>(m_prev_env.PRIM.PRIM),
					static_cast<unsigned long long>(pending.U64), static_cast<unsigned long long>(pc.FRAME.U64),
					static_cast<unsigned long long>(pc.ZBUF.U64), static_cast<unsigned long long>(pc.ALPHA.U64),
					static_cast<unsigned long long>(pc.TEST.U64), static_cast<unsigned long long>(pc.CLAMP.U64),
					static_cast<unsigned long long>(TEX0.U64), static_cast<unsigned long long>(nc.FRAME.U64),
					static_cast<unsigned long long>(nc.ZBUF.U64), static_cast<unsigned long long>(nc.ALPHA.U64),
					static_cast<unsigned long long>(nc.TEST.U64), static_cast<unsigned long long>(nc.CLAMP.U64));
				ProbeLog("GS cut detail+ (181): pending SCISSOR %016llx XYOFFSET %016llx TEX1 %016llx FBA %llx; new SCISSOR %016llx XYOFFSET %016llx "
						 "TEX1 %016llx FBA %llx\n",
					static_cast<unsigned long long>(pc.SCISSOR.U64), static_cast<unsigned long long>(pc.XYOFFSET.U64),
					static_cast<unsigned long long>(pc.TEX1.U64), static_cast<unsigned long long>(pc.FBA.U64),
					static_cast<unsigned long long>(nc.SCISSOR.U64), static_cast<unsigned long long>(nc.XYOFFSET.U64),
					static_cast<unsigned long long>(nc.TEX1.U64), static_cast<unsigned long long>(nc.FBA.U64));
			}
			if (s_forja_pal_examples < 6)
			{
				s_forja_pal_examples++;
				ProbeLog("GS palette cut example (139): pending TEX0 %016llx (context %u), new %016llx (context %d), why %d\n",
					static_cast<unsigned long long>(pending.U64), static_cast<unsigned>(m_prev_env.PRIM.CTXT),
					static_cast<unsigned long long>(TEX0.U64), i, why);
			}
			g_forja_pal_cuts++;
			if (why < 0)
			{
				g_forja_pal_join_cuts++;
				s_forja_pal_join = true;
				if (s_forja_pal_joins == 0)
					ForjaPalSeen(pending.CBP | (pending.CSA << 14));
				ForjaPalSeen(TEX0.CBP | (TEX0.CSA << 14));
			}
			else
				g_forja_pal_blocked[why]++;
		}
#endif
#if defined(PCSX2_PS4)
		// 183 in the app, "A/B en un dibujo"; 333 (test version), "Pares juntos": never both at once.
		const bool forja_ab_join = (!m_forja_pares.used && ForjaAbJoinCut(i, TEX0)) || ForjaParesCut(i, TEX0);
		if (!forja_ab_join)
#endif
		for (int b = 0; b < m_used_buffers_idx; b++)
		{
			GSDrawingEnvironment& buffered_env = (m_current_buffer_idx == b) ? m_prev_env : m_env_buffers[b].m_env;
			if ((buffered_env.PRIM.TME && (buffered_env.CTXT[buffered_env.PRIM.CTXT].TEX0.PSM & 0x7) >= 3) || (m_mem.m_clut.IsInvalid() & 2))
				Flush(GSFlushReason::CLUTCHANGE);
		}
		FlushWrite();
		// Abort any channel shuffle skipping, since this is likely part of a new shuffle.
		// Test case: Tomb Raider series. This is gated by the CBP actually changing, because
		// Urban Chaos writes to the memory backing the CLUT in the middle of a shuffle, and
		// it's unclear whether the CLUT would actually get reloaded in that case.
		if (TEX0.CBP != m_mem.m_clut.GetCLUTCBP())
		{
			m_channel_shuffle_finish = true;
#if defined(PCSX2_PS4)
			m_forja_clut_note |= ForjaClutNewAddress;
#endif
		}
	}

	TEX0.CPSM &= 0xa; // 1010b

	m_env.CTXT[i].TEX0 = TEX0;

	if (wt)
	{
		GIFRegBITBLTBUF BITBLTBUF = {};
		GSVector4i r;

		if (TEX0.CSM == 0)
		{
			BITBLTBUF.SBP = TEX0.CBP;
			BITBLTBUF.SBW = 1;
			BITBLTBUF.SPSM = TEX0.CPSM;

			r.left = 0;
			r.top = 0;
			r.right = GSLocalMemory::m_psm[TEX0.CPSM].bs.x;
			r.bottom = GSLocalMemory::m_psm[TEX0.CPSM].bs.y;

			int blocks = 4;

			if (GSLocalMemory::m_psm[TEX0.CPSM].trbpp == 16)
				blocks >>= 1;

			if (GSLocalMemory::m_psm[TEX0.PSM].trbpp == 4)
				blocks >>= 1;

			// Invalidating videomem is slow, so *only* do it when it's definitely a CLUT draw in HW mode.
			for (int j = 0; j < blocks; j++, BITBLTBUF.SBP++)
				InvalidateLocalMem(BITBLTBUF, r, true);
		}
		else
		{
			BITBLTBUF.SBP = TEX0.CBP;
			BITBLTBUF.SBW = m_env.TEXCLUT.CBW;
			BITBLTBUF.SPSM = TEX0.CPSM;

			r.left = m_env.TEXCLUT.COU;
			r.top = m_env.TEXCLUT.COV;
			r.right = r.left + GSLocalMemory::m_psm[TEX0.CPSM].pal;
			r.bottom = r.top + 1;

			InvalidateLocalMem(BITBLTBUF, r, true);
		}

#if defined(PCSX2_PS4)
		if (m_forja_role != ForjaNone) [[unlikely]] // 335: "GS en dos hilos"
		{
			ForjaAbState& ab = m_forja_ab;
			if (ab.expect && m_forja_role == ForjaFront && g_forja_gs_pal_once.load(std::memory_order_relaxed) != 0) // 579, "Vuelta de pareja"
			{
				ForjaAbState::Again& again = ab.again[ab.expect_slot];
				again.raw = forja_raw;
				again.tex0 = m_env.CTXT[i].TEX0.U64;
				again.texclut = m_env.TEXCLUT.U64;
				m_mem.m_clut.ForjaGetMeta(again.before);
				again.flags = m_forja_clut_note & ~static_cast<u32>(ForjaClutKeepBefore); // (only the run's first)
				again.on = TEX0.CLD == 1 && again.before.dirty == 0 && g_forja_gs_again.load(std::memory_order_relaxed) != 0 &&
						   g_forja_gs_cut_meter.load(std::memory_order_relaxed) == 0;
			}
			if (ab.expect && ab.clut_sent[ab.expect_slot] && ab.clut_ok[ab.expect_slot] && g_forja_gs_pal_once.load(std::memory_order_relaxed) != 0)
				ForjaOweClut(i); // 579
			else
			{
				ForjaNoteClut(i);
				ab.clut_sent[ab.expect_slot] = ab.expect;
			}
		}
		if (m_forja_role == ForjaFront) [[unlikely]]
			m_mem.m_clut.ForjaWriteMeta(m_env.CTXT[i].TEX0, m_env.TEXCLUT);
		else
#endif
		m_mem.m_clut.Write(m_env.CTXT[i].TEX0, m_env.TEXCLUT);
#if defined(PCSX2_PS4)
		ForjaAbAfterClutWrite(); // 183 in the app: the other slot's palette, kept
		ForjaParesAfterClutWrite(); // 333 in the app (test version)
#endif
	}

	u64 mask = 0x1fffffffffull; // TBP0 TBW PSM TW TH TCC TFX
	if ((TEX0.PSM & 0x7) >= 3)
		mask |= 0x1f78000000000000ull; // CPSM CSA

	if (i == m_prev_env.PRIM.CTXT)
	{
		if (m_prev_env.CTXT[i].TEX0.TBP0 != m_env.CTXT[i].TEX0.TBP0)
			m_texflush_flag = false;

		if ((m_prev_env.CTXT[i].TEX0.U64 ^ m_env.CTXT[i].TEX0.U64) & mask)
			m_dirty_gs_regs |= (1 << DIRTY_REG_TEX0);
		else
			m_dirty_gs_regs &= ~(1 << DIRTY_REG_TEX0);
	}
}

template <int i>
void GSState::GIFRegHandlerTEX0(const GIFReg* RESTRICT r)
{
	GL_REG("TEX0_%d = 0x%x_%x", i, r->U32[1], r->U32[0]);

	GIFRegTEX0 TEX0 = r->TEX0;
	// Max allowed MTBA size for 32bit swizzled textures (including 8H 4HL etc) is 512, 16bit and normal 8/4bit formats can be 1024
	const u32 maxTex = (GSLocalMemory::m_psm[TEX0.PSM].bpp < 32) ? 10 : 9;

	// Spec max is 10, but bitfield allows for up to 15
	// However STQ calculations expect the written size to be used for denormalization (Simple 2000 Series Vol 105 The Maid)
	// This is clamped to 10 in the FixedTEX0 functions so texture sizes don't exceed 1024x1024, but STQ can calculate properly (with invalid_tex0)
	//
	// Yakuza (minimap)
	// Sets TW/TH to 0
	// Drawn using solid colors, the texture is really a 1x1 white texel,
	// modulated by the vertex color. Cannot change the dimension because S/T are normalized.
	//
	// Tokyo Xtreme Racer Drift 2 (text)
	// Sets TW/TH to 0
	// there used to be a case to force this to 10
	// but GetSizeFixedTEX0 sorts this now
	TEX0.TW = std::clamp<u32>(TEX0.TW, 0, 15);
	TEX0.TH = std::clamp<u32>(TEX0.TH, 0, 15);

	// MTBA loads are triggered by writes to TEX0 (but not TEX2!)
	// Textures MUST be a minimum width of 32 pixels
	// Format must be a color, Z formats do not trigger MTBA (but are valid for Mipmapping)
	if (m_env.CTXT[i].TEX1.MTBA && TEX0.TW >= 5 && TEX0.TW <= maxTex && (TEX0.PSM & 0x30) != 0x30)
	{
		GIFRegMIPTBP1& mip_tbp1 = m_env.CTXT[i].MIPTBP1;
		// NOTE 1: TEX1.MXL must not be automatically set to 3 here and it has no effect on MTBA.
		// NOTE 2: Mipmap levels are packed with a minimum distance between them of 1 block, even down at 4bit textures under 16x16.
		// NOTE 3: Everything is derrived from the width of the texture, TBW and TH are completely ignored (useful for handling non-rectangular ones)
		// NOTE 4: Cartoon Network Racing's menu is VERY sensitive to this as it uses 4bit sized textures for the sky.
		u32 bp = TEX0.TBP0;
		u32 bw = std::max(1u, (1u << TEX0.TW) >> 6);

		// Address is calculated as a 4bit address space, then converted (/8) to 32bit address space
		// ((w * w * bpp) / 8) / 64. No the 'w' is not a typo ;)
		const u32 bpp = GSLocalMemory::m_psm[TEX0.PSM].bpp >> 2;
		u32 tex_size = ((1u << TEX0.TW) * (1u << TEX0.TW) * bpp) >> 9;

		bp += tex_size;
		bw = std::max<u32>(bw >> 1, 1);
		tex_size = std::max<u32>(tex_size >> 2, 1);

		mip_tbp1.TBP1 = bp;
		mip_tbp1.TBW1 = bw;

		bp += tex_size;
		bw = std::max<u32>(bw >> 1, 1);
		tex_size = std::max<u32>(tex_size >> 2, 1);

		mip_tbp1.TBP2 = bp;
		mip_tbp1.TBW2 = bw;

		bp += tex_size;
		bw = std::max<u32>(bw >> 1, 1);

		mip_tbp1.TBP3 = bp;
		mip_tbp1.TBW3 = bw;

		if (i == m_prev_env.PRIM.CTXT)
		{
			if ((m_prev_env.CTXT[i].MIPTBP1.U64 ^ mip_tbp1.U64) & MIPTBP_REG_MASK)
				m_dirty_gs_regs |= (1 << DIRTY_REG_MIPTBP1);
			else
				m_dirty_gs_regs &= ~(1 << DIRTY_REG_MIPTBP1);
		}
	}

#if defined(PCSX2_PS4)
	if (ForjaAbAgain<i>(TEX0)) // 579 in the app
		return;
#endif
	ApplyTEX0<i>(TEX0);
}

template <int i>
void GSState::GIFRegHandlerCLAMP(const GIFReg* RESTRICT r)
{
	GL_REG("CLAMP_%d = 0x%x_%x", i, r->U32[1], r->U32[0]);

	m_env.CTXT[i].CLAMP = r->CLAMP;

	if (i == m_prev_env.PRIM.CTXT)
	{
		if ((m_prev_env.CTXT[i].CLAMP.U64 ^ m_env.CTXT[i].CLAMP.U64) & CLAMP_REG_MASK)
			m_dirty_gs_regs |= (1 << DIRTY_REG_CLAMP);
		else
			m_dirty_gs_regs &= ~(1 << DIRTY_REG_CLAMP);
	}
}

void GSState::GIFRegHandlerFOG(const GIFReg* RESTRICT r)
{
	m_v.FOG = r->FOG.F;
}

void GSState::GIFRegHandlerNOP(const GIFReg* RESTRICT r)
{
}

template <int i>
void GSState::GIFRegHandlerTEX1(const GIFReg* RESTRICT r)
{
	GL_REG("TEX1_%d = 0x%x_%x", i, r->U32[1], r->U32[0]);

	m_env.CTXT[i].TEX1 = r->TEX1;

	if (i == m_prev_env.PRIM.CTXT)
	{
		if ((m_prev_env.CTXT[i].TEX1.U64 ^ m_env.CTXT[i].TEX1.U64) & TEX1_REG_MASK)
			m_dirty_gs_regs |= (1 << DIRTY_REG_TEX1);
		else
			m_dirty_gs_regs &= ~(1 << DIRTY_REG_TEX1);
	}
}

template <int i>
void GSState::GIFRegHandlerTEX2(const GIFReg* RESTRICT r)
{
	GL_REG("TEX2_%d = 0x%x_%x", i, r->U32[1], r->U32[0]);

	// TEX2 is a masked write to TEX0, for performing CLUT swaps (palette swaps).
	// It only applies the following fields:
	//    CLD, CSA, CSM, CPSM, CBP, PSM.
	// It ignores these fields (uses existing values in the context):
	//    TFX, TCC, TH, TW, TBW, and TBP0

	constexpr u64 mask = 0xFFFFFFE003F00000ull; // TEX2 bits

	GIFRegTEX0 TEX0{};

	TEX0.U64 = (m_env.CTXT[i].TEX0.U64 & ~mask) | (r->U64 & mask);

	ApplyTEX0<i>(TEX0);
}

template <int i>
void GSState::GIFRegHandlerXYOFFSET(const GIFReg* RESTRICT r)
{
	GL_REG("XYOFFSET_%d = 0x%x_%x", i, r->U32[1], r->U32[0]);

	const u64 r_masked = r->U64 & XYOFFSET_REG_MASK;

	if (i == m_prev_env.PRIM.CTXT)
	{
		if ((m_prev_env.CTXT[i].XYOFFSET.U64 ^ r_masked) & XYOFFSET_REG_MASK)
			m_dirty_gs_regs |= (1 << DIRTY_REG_XYOFFSET);
		else
			m_dirty_gs_regs &= ~(1 << DIRTY_REG_XYOFFSET);
	}

	if (m_env.CTXT[i].XYOFFSET.U64 == r_masked)
		return;

	m_env.CTXT[i].XYOFFSET.U64 = r_masked;

	m_env.CTXT[i].UpdateScissor();

	UpdateScissor();
}

void GSState::GIFRegHandlerPRMODECONT(const GIFReg* RESTRICT r)
{
	GL_REG("PRMODECONT = 0x%x_%x", r->U32[1], r->U32[0]);

	m_env.PRMODECONT.AC = r->PRMODECONT.AC;
}

void GSState::GIFRegHandlerPRMODE(const GIFReg* RESTRICT r)
{
	GL_REG("PRMODE = 0x%x_%x", r->U32[1], r->U32[0]);

	// We're in PRIM mode, need to ignore any writes
	if (m_env.PRMODECONT.AC)
		return;

	const u32 _PRIM = m_env.PRIM.PRIM;
	m_env.PRIM = r->PRMODE;
	m_env.PRIM.PRIM = _PRIM;

	if ((m_prev_env.PRIM.U32[0] ^ m_env.PRIM.U32[0]) & PRIM_REG_MASK)
		m_dirty_gs_regs |= (1 << DIRTY_REG_PRIM);
	else
		m_dirty_gs_regs &= ~(1 << DIRTY_REG_PRIM);

	UpdateContext();
}

void GSState::GIFRegHandlerTEXCLUT(const GIFReg* RESTRICT r)
{
	GL_REG("TEXCLUT = 0x%x_%x", r->U32[1], r->U32[0]);

	m_env.TEXCLUT = r->TEXCLUT;
}

void GSState::GIFRegHandlerSCANMSK(const GIFReg* RESTRICT r)
{
	m_env.SCANMSK = r->SCANMSK;

	if (m_env.SCANMSK.MSK & 2)
		m_scanmask_used = 2;

	if (m_prev_env.SCANMSK.MSK != m_env.SCANMSK.MSK)
		m_dirty_gs_regs |= (1 << DIRTY_REG_SCANMSK);
	else
		m_dirty_gs_regs &= ~(1 << DIRTY_REG_SCANMSK);
}

template <int i>
void GSState::GIFRegHandlerMIPTBP1(const GIFReg* RESTRICT r)
{
	GL_REG("MIPTBP1_%d = 0x%x_%x", i, r->U32[1], r->U32[0]);

	m_env.CTXT[i].MIPTBP1 = r->MIPTBP1;

	if (i == m_prev_env.PRIM.CTXT)
	{
		if ((m_prev_env.CTXT[i].MIPTBP1.U64 ^ m_env.CTXT[i].MIPTBP1.U64) & MIPTBP_REG_MASK)
			m_dirty_gs_regs |= (1 << DIRTY_REG_MIPTBP1);
		else
			m_dirty_gs_regs &= ~(1 << DIRTY_REG_MIPTBP1);
	}
}

template <int i>
void GSState::GIFRegHandlerMIPTBP2(const GIFReg* RESTRICT r)
{
	GL_REG("MIPTBP2_%d = 0x%x_%x", i, r->U32[1], r->U32[0]);

	m_env.CTXT[i].MIPTBP2 = r->MIPTBP2;

	if (i == m_prev_env.PRIM.CTXT)
	{
		if ((m_prev_env.CTXT[i].MIPTBP2.U64 ^ m_env.CTXT[i].MIPTBP2.U64) & MIPTBP_REG_MASK)
			m_dirty_gs_regs |= (1 << DIRTY_REG_MIPTBP2);
		else
			m_dirty_gs_regs &= ~(1 << DIRTY_REG_MIPTBP2);
	}
}

void GSState::GIFRegHandlerTEXA(const GIFReg* RESTRICT r)
{
	GL_REG("TEXA = 0x%x_%x", r->U32[1], r->U32[0]);

	m_env.TEXA = r->TEXA;

	if ((m_prev_env.TEXA.U64 ^ m_env.TEXA.U64) & TEXA_REG_MASK)
		m_dirty_gs_regs |= (1 << DIRTY_REG_TEXA);
	else
		m_dirty_gs_regs &= ~(1 << DIRTY_REG_TEXA);
}

void GSState::GIFRegHandlerFOGCOL(const GIFReg* RESTRICT r)
{
	GL_REG("FOGCOL = 0x%x_%x", r->U32[1], r->U32[0]);

	m_env.FOGCOL = r->FOGCOL;

	if ((m_prev_env.FOGCOL.U32[0] ^ m_env.FOGCOL.U32[0]) & FOGCOL_REG_MASK)
		m_dirty_gs_regs |= (1 << DIRTY_REG_FOGCOL);
	else
		m_dirty_gs_regs &= ~(1 << DIRTY_REG_FOGCOL);
}

void GSState::GIFRegHandlerTEXFLUSH(const GIFReg* RESTRICT r)
{
	GL_REG("TEXFLUSH = 0x%x_%x PRIM TME %x", r->U32[1], r->U32[0], PRIM->TME);

	// No need to do a flush if TEX0 has changed
	if (!(m_dirty_gs_regs & (1 << DIRTY_REG_TEX0)))
		m_texflush_flag = true;
}

template <int i>
void GSState::GIFRegHandlerSCISSOR(const GIFReg* RESTRICT r)
{
	if (i == m_prev_env.PRIM.CTXT)
	{
		if ((m_prev_env.CTXT[i].SCISSOR.U64 ^ r->SCISSOR.U64) & SCISSOR_REG_MASK)
			m_dirty_gs_regs |= (1 << DIRTY_REG_SCISSOR);
		else
			m_dirty_gs_regs &= ~(1 << DIRTY_REG_SCISSOR);
	}

	if (m_env.CTXT[i].SCISSOR.U64 == r->SCISSOR.U64)
		return;

	m_env.CTXT[i].SCISSOR = r->SCISSOR;
	m_env.CTXT[i].UpdateScissor();

	UpdateScissor();
}

template <int i>
void GSState::GIFRegHandlerALPHA(const GIFReg* RESTRICT r)
{
	GL_REG("ALPHA = 0x%x_%x", r->U32[1], r->U32[0]);

	m_env.CTXT[i].ALPHA = r->ALPHA;

	// value of 3 is not allowed by the spec
	// acts like 2 on real hw, so just clamp it
	m_env.CTXT[i].ALPHA.A = std::clamp<u32>(r->ALPHA.A, 0, 2);
	m_env.CTXT[i].ALPHA.B = std::clamp<u32>(r->ALPHA.B, 0, 2);
	m_env.CTXT[i].ALPHA.C = std::clamp<u32>(r->ALPHA.C, 0, 2);
	m_env.CTXT[i].ALPHA.D = std::clamp<u32>(r->ALPHA.D, 0, 2);

	if (i == m_prev_env.PRIM.CTXT)
	{
		if ((m_prev_env.CTXT[i].ALPHA.U64 ^ m_env.CTXT[i].ALPHA.U64) & ALPHA_REG_MASK)
			m_dirty_gs_regs |= (1 << DIRTY_REG_ALPHA);
		else
			m_dirty_gs_regs &= ~(1 << DIRTY_REG_ALPHA);
	}
}

void GSState::GIFRegHandlerDIMX(const GIFReg* RESTRICT r)
{
	m_env.DIMX = r->DIMX;

	if ((m_prev_env.DIMX.U64 ^ m_env.DIMX.U64) & DIMX_REG_MASK)
		m_dirty_gs_regs |= (1 << DIRTY_REG_DIMX);
	else
		m_dirty_gs_regs &= ~(1 << DIRTY_REG_DIMX);
}

void GSState::GIFRegHandlerDTHE(const GIFReg* RESTRICT r)
{
	m_env.DTHE = r->DTHE;

	if (m_prev_env.DTHE.DTHE != m_env.DTHE.DTHE)
		m_dirty_gs_regs |= (1 << DIRTY_REG_DTHE);
	else
		m_dirty_gs_regs &= ~(1 << DIRTY_REG_DTHE);
}

void GSState::GIFRegHandlerCOLCLAMP(const GIFReg* RESTRICT r)
{
	m_env.COLCLAMP = r->COLCLAMP;

	if (m_prev_env.COLCLAMP.CLAMP != m_env.COLCLAMP.CLAMP)
		m_dirty_gs_regs |= (1 << DIRTY_REG_COLCLAMP);
	else
		m_dirty_gs_regs &= ~(1 << DIRTY_REG_COLCLAMP);
}

template <int i>
void GSState::GIFRegHandlerTEST(const GIFReg* RESTRICT r)
{
	m_env.CTXT[i].TEST = r->TEST;

	if (i == m_prev_env.PRIM.CTXT)
	{
		if ((m_prev_env.CTXT[i].TEST.U32[0] ^ m_env.CTXT[i].TEST.U32[0]) & TEST_REG_MASK)
			m_dirty_gs_regs |= (1 << DIRTY_REG_TEST);
		else
			m_dirty_gs_regs &= ~(1 << DIRTY_REG_TEST);
	}
}

void GSState::GIFRegHandlerPABE(const GIFReg* RESTRICT r)
{
	m_env.PABE = r->PABE;

	if (m_prev_env.PABE.PABE != m_env.PABE.PABE)
		m_dirty_gs_regs |= (1 << DIRTY_REG_PABE);
	else
		m_dirty_gs_regs &= ~(1 << DIRTY_REG_PABE);
}

template <int i>
void GSState::GIFRegHandlerFBA(const GIFReg* RESTRICT r)
{
	m_env.CTXT[i].FBA = r->FBA;

	if (i == m_prev_env.PRIM.CTXT)
	{
		if (m_prev_env.CTXT[i].FBA.FBA != m_env.CTXT[i].FBA.FBA)
			m_dirty_gs_regs |= (1 << DIRTY_REG_FBA);
		else
			m_dirty_gs_regs &= ~(1 << DIRTY_REG_FBA);
	}
}

template <int i>
void GSState::GIFRegHandlerFRAME(const GIFReg* RESTRICT r)
{
	GL_REG("FRAME_%d = 0x%x_%x", i, r->U32[1], r->U32[0]);

	GIFRegFRAME NewFrame = r->FRAME;
	// FBW is clamped to 32
	NewFrame.FBW = std::min(NewFrame.FBW, 32U);

	if ((NewFrame.PSM & 0x30) == 0x30)
		m_env.CTXT[i].ZBUF.PSM &= ~0x30;
	else
		m_env.CTXT[i].ZBUF.PSM |= 0x30;

	if ((m_env.CTXT[i].FRAME.U32[0] ^ NewFrame.U32[0]) & 0x3f3f01ff) // FBP FBW PSM
	{
		m_env.CTXT[i].offset.fb = m_mem.GetOffset(NewFrame.Block(), NewFrame.FBW, NewFrame.PSM);
		m_env.CTXT[i].offset.zb = m_mem.GetOffset(m_env.CTXT[i].ZBUF.Block(), NewFrame.FBW, m_env.CTXT[i].ZBUF.PSM);
#if defined(PCSX2_PS4)
		if (m_forja_role != ForjaFront) [[likely]] // 335: the renderer looks its own up (ForjaFzb4)
#endif
		m_env.CTXT[i].offset.fzb4 = m_mem.GetPixelOffset4(NewFrame, m_env.CTXT[i].ZBUF);
	}

	m_env.CTXT[i].FRAME = NewFrame;

	switch (m_env.CTXT[i].FRAME.PSM)
	{
		case PSMT8H:
			// Berserk uses the format to only update the alpha channel
			GL_INS("CORRECT FRAME FORMAT replaces PSMT8H by PSMCT32/0x00FF_FFFF");
			m_env.CTXT[i].FRAME.PSM = PSMCT32;
			m_env.CTXT[i].FRAME.FBMSK = 0x00FFFFFF;
			break;
		case PSMT4HH: // Not tested. Based on PSMT8H behavior
			GL_INS("CORRECT FRAME FORMAT replaces PSMT4HH by PSMCT32/0x0FFF_FFFF");
			m_env.CTXT[i].FRAME.PSM = PSMCT32;
			m_env.CTXT[i].FRAME.FBMSK = 0x0FFFFFFF;
			break;
		case PSMT4HL: // Not tested. Based on PSMT8H behavior
			GL_INS("CORRECT FRAME FORMAT replaces PSMT4HL by PSMCT32/0xF0FF_FFFF");
			m_env.CTXT[i].FRAME.PSM = PSMCT32;
			m_env.CTXT[i].FRAME.FBMSK = 0xF0FFFFFF;
			break;
		default:
			break;
	}

	if (i == m_prev_env.PRIM.CTXT)
	{
		if ((m_prev_env.CTXT[i].FRAME.U64 ^ m_env.CTXT[i].FRAME.U64) & FRAME_REG_MASK)
			m_dirty_gs_regs |= (1 << DIRTY_REG_FRAME);
		else
			m_dirty_gs_regs &= ~(1 << DIRTY_REG_FRAME);
	}
}

template <int i>
void GSState::GIFRegHandlerZBUF(const GIFReg* RESTRICT r)
{
	GL_REG("ZBUF_%d = 0x%x_%x", i, r->U32[1], r->U32[0]);

	GIFRegZBUF ZBUF = r->ZBUF;

	// We tested this on the PS2 and it seems to be that when the FRAME is a Z format,
	// the Z buffer is forced to use color swizzling.
	// Powerdrome relies on this behavior to clear the z buffer by drawing 32 pixel wide strips, skipping 32,
	// causing the FRAME to do one strip and the Z to do the other 32 due to the block arrangement.
	// Other games listed here also hit this Color/Z swap behaviour without masking Z so could be problematic:
	// Black, Driver Parallel Lines, Driv3r, Dropship, DT Racer, Scarface, The Simpsons, THP8
	if ((m_env.CTXT[i].FRAME.PSM & 0x30) == 0x30)
		ZBUF.PSM &= ~0x30;
	else
		ZBUF.PSM |= 0x30;

	if ((m_env.CTXT[i].ZBUF.U32[0] ^ ZBUF.U32[0]) & 0x3f0001ff) // ZBP PSM
	{
		m_env.CTXT[i].offset.zb = m_mem.GetOffset(ZBUF.Block(), m_env.CTXT[i].FRAME.FBW, ZBUF.PSM);
#if defined(PCSX2_PS4)
		if (m_forja_role != ForjaFront) [[likely]] // 335: the renderer looks its own up (ForjaFzb4)
#endif
		m_env.CTXT[i].offset.fzb4 = m_mem.GetPixelOffset4(m_env.CTXT[i].FRAME, ZBUF);
	}

	m_env.CTXT[i].ZBUF = ZBUF;

	if (i == m_prev_env.PRIM.CTXT)
	{
		if ((m_prev_env.CTXT[i].ZBUF.U64 ^ m_env.CTXT[i].ZBUF.U64) & ZBUF_REG_MASK)
			m_dirty_gs_regs |= (1 << DIRTY_REG_ZBUF);
		else
			m_dirty_gs_regs &= ~(1 << DIRTY_REG_ZBUF);
	}
}

void GSState::GIFRegHandlerBITBLTBUF(const GIFReg* RESTRICT r)
{
	// TODO: Paletted formats
	// There is a memory bug on the GS as it relates to the transfering of
	// 8-bit and 4-bit formats needing an even buffer width due to the
	// second half of the page being addressed by TBW/2
	//
	// namcoXcapcom: Apparently uses DBW of 5 and 11 (and refers to them
	// in TEX0 later as 4 and 10 respectively). However I can find no
	// documentation on this problem, nothing in the game to suggest
	// it is broken and the code here for it was likely incorrect to begin with.

	GL_REG("BITBLTBUF = 0x%x_%x", r->U32[1], r->U32[0]);

	if (r->BITBLTBUF != m_env.BITBLTBUF)
		FlushWrite();

	m_env.BITBLTBUF = r->BITBLTBUF;
}

void GSState::GIFRegHandlerTRXPOS(const GIFReg* RESTRICT r)
{
	GL_REG("TRXPOS = 0x%x_%x", r->U32[1], r->U32[0]);

	if (r->TRXPOS != m_env.TRXPOS)
		FlushWrite();

	m_env.TRXPOS = r->TRXPOS;
}

void GSState::GIFRegHandlerTRXREG(const GIFReg* RESTRICT r)
{
	GL_REG("TRXREG = 0x%x_%x", r->U32[1], r->U32[0]);
	if (r->TRXREG != m_env.TRXREG)
		FlushWrite();

	m_env.TRXREG = r->TRXREG;
}

void GSState::GIFRegHandlerTRXDIR(const GIFReg* RESTRICT r)
{
	GL_REG("TRXDIR = 0x%x_%x", r->U32[1], r->U32[0]);

	FlushWrite();
#if defined(PCSX2_PS4)
	m_forja_pares_written = true; // 333 in the app (test version)
	if (m_forja_ab.used || m_forja_pares.used) // 183 in the app: a transfer could change a slot's texture or palette while the joined draw waits
		Flush(GSFlushReason::GSTRANSFER);
#endif

	m_env.TRXDIR = r->TRXDIR;

#if defined(PCSX2_PS4)
	// Forja SX2 (compilation 92): the transfers into the GS's memory while Guitar Hero's crowd is being traced (GSHwHack.cpp).
	{
		extern u32 g_forja_crowd_trace;
		extern void ProbeLog(const char* format, ...);
		if (g_forja_crowd_trace > 0 && !m_forja_quiet && (m_env.TRXDIR.XDIR == 0 || m_env.TRXDIR.XDIR == 2)) [[unlikely]]
		{
			g_forja_crowd_trace--;
			ProbeLog("Crowd trace send: %s dbp=%05x dbw=%u dpsm=%02x at %u,%u size %ux%u\n",
				m_env.TRXDIR.XDIR == 0 ? "from the EE" : "inside the GS", static_cast<unsigned>(m_env.BITBLTBUF.DBP),
				static_cast<unsigned>(m_env.BITBLTBUF.DBW), static_cast<unsigned>(m_env.BITBLTBUF.DPSM),
				static_cast<unsigned>(m_env.TRXPOS.DSAX), static_cast<unsigned>(m_env.TRXPOS.DSAY),
				static_cast<unsigned>(m_env.TRXREG.RRW), static_cast<unsigned>(m_env.TRXREG.RRH));
		}
	}
#endif

	switch (m_env.TRXDIR.XDIR)
	{
		case 0: // host -> local
			m_tr.Init(m_env.TRXPOS, m_env.TRXREG, m_env.BITBLTBUF, true);
#if defined(PCSX2_PS4)
			if (m_forja_role != ForjaNone) [[unlikely]] // 335: "GS en dos hilos"
				ForjaNoteTrxInit();
#endif
			break;
		case 1: // local -> host
			m_tr.Init(m_env.TRXPOS, m_env.TRXREG, m_env.BITBLTBUF, false);
#if defined(PCSX2_PS4)
			if (m_forja_role != ForjaNone) [[unlikely]]
				ForjaNoteTrxInit();
#endif
			break;
		case 2: // local -> local
		{
			// "GS en la grafica" meter: GS memory -> GS memory, in bytes
			ForjaGsTime::AmountScope forja_move(ForjaGsTime::MoveMem, ForjaGsTime::st.move,
				static_cast<uint64_t>(m_env.TRXREG.RRW) * m_env.TRXREG.RRH * GSLocalMemory::m_psm[m_env.BITBLTBUF.DPSM].trbpp / 8);
			CheckWriteOverlap(true, true);
#if defined(PCSX2_PS4)
			if (m_forja_role != ForjaNone) [[unlikely]] // 335: "GS en dos hilos"
				ForjaNoteMove();
#endif
			Move();
		}
			break;
		default: // 3 deactivated as stated by manual. Tested on hardware and no transfers happen.
			break;
	}
}

void GSState::GIFRegHandlerHWREG(const GIFReg* RESTRICT r)
{
	GL_REG("HWREG = 0x%x_%x", r->U32[1], r->U32[0]);

	// don't bother if not host -> local
	// real hw ignores
	if (m_env.TRXDIR.XDIR != 0)
		return;

	Write(reinterpret_cast<const u8*>(r), 8); // haunting ground
}

void GSState::Flush(GSFlushReason reason)
{
	SetDrawBuffDirty();

	FlushWrite();

	FlushBuffers(false, true, reason);
	ResetDrawBufferIdx();
}

void GSState::FlushDraw(GSFlushReason reason)
{
	FlushWrite();

	if (m_index->tail > 0)
	{
#if defined(PCSX2_PS4)
		if (!m_forja_quiet) [[likely]]
			g_forja_draws_total++; // 180 in the app: "A/B en un dibujo" tells its runs apart by the flushes between them
#endif
		// Unless Vsync really needs the pending draw, don't do it when VSync happens as it can really screw up our heuristics when looking ahead.
		if (reason == VSYNC)
		{
			GSDrawingContext* draw_ctx = &m_prev_env.CTXT[m_prev_env.PRIM.CTXT];
			const u32 start_bp = GSLocalMemory::GetStartBlockAddress(draw_ctx->FRAME.Block(), draw_ctx->FRAME.FBW, draw_ctx->FRAME.PSM, temp_draw_rect);
			const u32 end_bp = GSLocalMemory::GetEndBlockAddress(draw_ctx->FRAME.Block(), draw_ctx->FRAME.FBW, draw_ctx->FRAME.PSM, temp_draw_rect);
			bool needs_flush[2] = {PCRTCDisplays.PCRTCDisplays[0].enabled, PCRTCDisplays.PCRTCDisplays[1].enabled};

			if (PCRTCDisplays.PCRTCDisplays[1].enabled)
			{
				const u32 out_start_bp = GSLocalMemory::GetStartBlockAddress(PCRTCDisplays.PCRTCDisplays[1].Block(), PCRTCDisplays.PCRTCDisplays[1].FBW, PCRTCDisplays.PCRTCDisplays[1].PSM, PCRTCDisplays.PCRTCDisplays[1].framebufferRect);
				const u32 out_end_bp = GSLocalMemory::GetEndBlockAddress(PCRTCDisplays.PCRTCDisplays[1].Block(), PCRTCDisplays.PCRTCDisplays[1].FBW, PCRTCDisplays.PCRTCDisplays[1].PSM, PCRTCDisplays.PCRTCDisplays[1].framebufferRect);

				if (out_start_bp > end_bp || out_end_bp < start_bp)
					needs_flush[1] = false;
			}
			
			if (PCRTCDisplays.PCRTCDisplays[0].enabled)
			{
				const u32 out_start_bp = GSLocalMemory::GetStartBlockAddress(PCRTCDisplays.PCRTCDisplays[0].Block(), PCRTCDisplays.PCRTCDisplays[0].FBW, PCRTCDisplays.PCRTCDisplays[0].PSM, PCRTCDisplays.PCRTCDisplays[0].framebufferRect);
				const u32 out_end_bp = GSLocalMemory::GetEndBlockAddress(PCRTCDisplays.PCRTCDisplays[0].Block(), PCRTCDisplays.PCRTCDisplays[0].FBW, PCRTCDisplays.PCRTCDisplays[0].PSM, PCRTCDisplays.PCRTCDisplays[0].framebufferRect);

				if (out_start_bp > end_bp || out_end_bp < start_bp)
					needs_flush[0] = false;
			}

			if (!needs_flush[0] && !needs_flush[1])
				return;
		}
		m_state_flush_reason = reason;
#if defined(PCSX2_PS4)
		if (!m_forja_quiet) [[likely]]
		{
			ForjaPalRunFlush(reason == GSFlushReason::CLUTCHANGE && s_forja_pal_join); // compilation 138
			s_forja_pal_join = false;
			if (reason != GSFlushReason::UNKNOWN) // compilation 128: a draw flushed for something other than its registers
				g_forja_split_reasons[__builtin_ctz(static_cast<u32>(reason)) & 15]++;
		}
#endif

		// Used to prompt the current draw that it's modifying its own CLUT.
		CheckCLUTValidity(m_prev_env.PRIM.PRIM);

		m_draw_env = &m_prev_env;
		PRIM = &m_prev_env.PRIM;
		UpdateContext();

		FlushPrim();

		m_draw_env = &m_env;
		PRIM = &m_env.PRIM;
		UpdateContext();

		m_backed_up_ctx = -1;

		m_dirty_gs_regs = 0;
		temp_draw_rect = GSVector4i::zero();
	}

	m_state_flush_reason = GSFlushReason::UNKNOWN;
}

void GSState::FlushWrite()
{
#if defined(PCSX2_PS4)
	if (m_forja_role != ForjaNone && ForjaNoteFlushWrite()) [[unlikely]] // 335: "GS en dos hilos"
		return;
#endif
	FlushWriteData();
}

// 335 in the app, "GS en dos hilos": FlushWrite's part that needs the GS memory and the texture cache.
void GSState::FlushWriteData()
{
	if (!m_tr.write)
		return;

	const int len = m_tr.end - m_tr.start;

	if (len <= 0)
		return;

	GSVector4i r;

	r = m_tr.rect;

	// If the end isn't where it said it would be, we need to calculate the end point.
	// Star Wars - The Clone Wars just sets the rect to 16x4095 then YOLO's about half a page, then kills the transfer.
	// If we just nuke the whole lot, even though nothing has been transferred, we risk killing data we don't mean to.
	if (m_tr.end < m_tr.total && GSIsHardwareRenderer())
	{
		const GSLocalMemory::psm_t& psm_s = GSLocalMemory::m_psm[m_tr.m_blit.DPSM];
		// Convert to nibbles then back to bytes after, in case trbpp is 4.
		const u32 in_data_pixel_count = (((len * 2) + ((psm_s.trbpp / 4) - 1)) / (psm_s.trbpp / 4));
		const u32 rect_pixel_count = r.width() * r.height();

		if (rect_pixel_count > in_data_pixel_count)
		{
			const int calculated_height = ((in_data_pixel_count + (r.width() - 1)) / r.width());
			
			// Just setting the height should be okay...
			r.w = std::max(r.y + calculated_height, psm_s.bs.y);

			if (m_draw_transfers.size() > 0 && m_tr.m_blit.DBP == m_draw_transfers.back().blit.DBP)
			{
				m_draw_transfers.back().rect = m_draw_transfers.back().rect.runion(r);
			}
		}
	}

	InvalidateVideoMem(m_env.BITBLTBUF, r);
	if (m_env.BITBLTBUF.U64 != m_tr.m_blit.U64) // 579: they changed the register halfway
		ForjaClearOnce::Forget(m_mem.GetOffset(m_tr.m_blit.DBP, m_tr.m_blit.DBW, m_tr.m_blit.DPSM), r);

	const GSLocalMemory::writeImage wi = GSLocalMemory::m_psm[m_env.BITBLTBUF.DPSM].wi;

	{
		ForjaGsTime::AmountScope forja_write(ForjaGsTime::WriteMem, ForjaGsTime::st.write_format[m_tr.m_blit.DPSM & 63], len); // the meter
		wi(m_mem, m_tr.x, m_tr.y, &m_tr.buff[m_tr.start], len, m_tr.m_blit, m_tr.m_pos, m_tr.m_reg);
	}

	m_tr.start += len;
	if (ForjaParejo::On() && m_tr.start >= m_tr.total) [[unlikely]]
		ForjaDibujado::Entero(m_mem.GetOffset(m_tr.m_blit.DBP, m_tr.m_blit.DBW, m_tr.m_blit.DPSM), m_tr.m_blit.DPSM, m_tr.rect, false);

	g_perfmon.Put(GSPerfMon::Swizzle, len);
	s_transfer_n++;
	if (m_tr.start >= m_tr.total)
		m_env.TRXDIR.XDIR = 3;
}

// This function decides if the context has changed in a way which warrants flushing the draw.
inline bool GSState::TestDrawChanged()
{
	// Check if PRIM has changed we need to check if it's just a different triangle or the context is changing.
	if (m_dirty_gs_regs & (1 << DIRTY_REG_PRIM))
	{
		u32 prim_mask = PRIM_REG_MASK;

		if (GSUtil::GetPrimClass(m_prev_env.PRIM.PRIM) == GSUtil::GetPrimClass(m_env.PRIM.PRIM))
			prim_mask &= ~0x7;
		else
			return true;

		if ((m_env.PRIM.U32[0] ^ m_prev_env.PRIM.U32[0]) & prim_mask)
			return true;

		m_dirty_gs_regs &= ~(1 << DIRTY_REG_PRIM);

		// Shortcut, a bunch of games just change the prim reg
		if (!m_dirty_gs_regs)
			return false;
	}

	if ((m_dirty_gs_regs & ((1 << DIRTY_REG_TEST) | (1 << DIRTY_REG_SCISSOR) | (1 << DIRTY_REG_XYOFFSET) | (1 << DIRTY_REG_SCANMSK) | (1 << DIRTY_REG_DTHE))) || ((m_dirty_gs_regs & (1 << DIRTY_REG_DIMX)) && m_prev_env.DTHE.DTHE))
		return true;

	if (m_prev_env.PRIM.ABE && (m_dirty_gs_regs & ((1 << DIRTY_REG_ALPHA) | (1 << DIRTY_REG_PABE))))
		return true;

	if (m_prev_env.PRIM.FGE && (m_dirty_gs_regs & (1 << DIRTY_REG_FOGCOL)))
		return true;

	const int context = m_prev_env.PRIM.CTXT;
	const GSDrawingContext& ctx = m_prev_env.CTXT[context];
	// If the frame is getting updated check the FRAME, otherwise, we can ignore it
	if ((ctx.TEST.ATST != ATST_NEVER) || !ctx.TEST.ATE || (ctx.TEST.AFAIL & 1) || ctx.TEST.DATE)
	{
		if ((m_dirty_gs_regs & ((1 << DIRTY_REG_FRAME) | (1 << DIRTY_REG_COLCLAMP) | (1 << DIRTY_REG_FBA))))
			return true;
	}

	if ((ctx.TEST.ATST != ATST_NEVER) || !ctx.TEST.ATE || ctx.TEST.AFAIL == AFAIL_ZB_ONLY)
	{
		if (m_dirty_gs_regs & (1 << DIRTY_REG_ZBUF))
			return true;
	}

	if (m_prev_env.PRIM.TME)
	{
		if (m_dirty_gs_regs & ((1 << DIRTY_REG_TEX0) | (1 << DIRTY_REG_TEX1) | (1 << DIRTY_REG_CLAMP) | (1 << DIRTY_REG_TEXA)))
			return true;

		if(ctx.TEX1.MXL > 0 && (m_dirty_gs_regs & ((1 << DIRTY_REG_MIPTBP1) | (1 << DIRTY_REG_MIPTBP2))))
			return true;
	}

	m_dirty_gs_regs = 0;

	return false;
}

u32 GSState::CalcMask(int exp, int max_exp)
{
	const int amount = 9 + (max_exp - exp);

	return (1 << std::min(amount, 23)) - 1;
}

// Forja 1.06: the vertex trace's cost (one draw in 8 of those that run it, timed with the TSC) and the draws left out before
// it (ForjaLeaveOutEarly); GSRendererHW.cpp writes them in its "GS groups" line and starts them over. Measured on the PS4 only.
FORJA_BACK_S u64 g_forja_trace_ticks = 0;
FORJA_BACK_S u32 g_forja_trace_samples = 0;
u32 g_forja_early_left_out = 0;
#if defined(PCSX2_PS4)
static u32 s_forja_trace_number = 0;
#endif

#if defined(PCSX2_PS4)
// ---------------------------------------------------------------------------------------------------------------------------------
// 183 in the app, "A/B en un dibujo" (informes/AB_EN_UN_DIBUJO_PLAN_2026-11-22.md).
// Shadow of the Colossus' heavy view: ~37,400 draws a second, almost all of 1-7 triangles taking turns between two T4 textures, one
// per context, each loading its own palette (CLD = 1). The CLUT is one for both contexts, so each load used to flush the pending draw.
// Here the draw goes on through those loads and switches ("slots" A and B), and FlushPrim prepares it once per slot.

void GSState::ForjaAbScratch::Reserve(u32 nv, u32 ni, u32 nmap)
{
	if (nv > vcap)
	{
		_aligned_free(v);
		_aligned_free(vc);
		vcap = std::max(nv, vcap * 2);
		v = static_cast<GSVertex*>(_aligned_malloc(sizeof(GSVertex) * vcap, 32));
		vc = static_cast<GSVertex*>(_aligned_malloc(sizeof(GSVertex) * vcap, 32));
		_aligned_free(orig);
		orig = static_cast<u32*>(_aligned_malloc(sizeof(u32) * vcap, 32));
	}
	if (ni > icap)
	{
		_aligned_free(i);
		icap = std::max(ni, icap * 2);
		i = static_cast<u16*>(_aligned_malloc(sizeof(u16) * icap, 32));
	}
	if (nmap > mapcap)
	{
		_aligned_free(map);
		mapcap = std::max(nmap, mapcap * 2);
		map = static_cast<u16*>(_aligned_malloc(sizeof(u16) * mapcap, 32));
		std::memset(map, 0xff, sizeof(u16) * mapcap);
	}
}

// What both slots must share: the same targets and the same scissor (the joined draw takes one). The 185 (the 183's test: not one
// switch taken) leaves the rest to the configurations' comparison in GSRendererHW::ForjaAbSubmit (the test, the blending, FBA, the
// clamp and XYOFFSET all end up in the draw's configuration); drawn piece by piece, each slot uses its own context anyway.
static bool ForjaAbSameDraw(const GSDrawingContext& a, const GSDrawingContext& b)
{
	return a.FRAME.U64 == b.FRAME.U64 && a.ZBUF.U64 == b.ZBUF.U64 && a.SCISSOR.U64 == b.SCISSOR.U64;
}

// A slot's context, unchanged since its first piece (every register; TEX0 without the CLD bits).
static bool ForjaAbSameSlot(const GSDrawingContext& a, const GSDrawingContext& b)
{
	constexpr u64 kNoCld = (1ull << 61) - 1;
	return a.FRAME.U64 == b.FRAME.U64 && a.ZBUF.U64 == b.ZBUF.U64 && a.TEST.U64 == b.TEST.U64 && a.ALPHA.U64 == b.ALPHA.U64 &&
		   a.FBA.U64 == b.FBA.U64 && a.CLAMP.U64 == b.CLAMP.U64 && a.XYOFFSET.U64 == b.XYOFFSET.U64 && a.SCISSOR.U64 == b.SCISSOR.U64 &&
		   ((a.TEX0.U64 ^ b.TEX0.U64) & kNoCld) == 0 && a.TEX1.U64 == b.TEX1.U64 && a.MIPTBP1.U64 == b.MIPTBP1.U64 &&
		   a.MIPTBP2.U64 == b.MIPTBP2.U64;
}

// 189/190 in the app: pairs of textures whose joined draw failed lately (the order of the two doesn't matter).
// 335 ("GS en dos hilos"): the pair's key with the runs left to skip in its lowest 8 bits, in one atomic: the renderer writes it and the front
// reads it. Either answer is right for what is drawn.
static std::atomic<u64> s_forja_ab_skip[256] = {};
namespace ForjaGsDos
{
	bool SkipAnswer(bool renderer, bool skip); // ForjaGsDosHilos.cpp
	extern std::atomic<bool> g_ee_reads;
}
static u64 ForjaAbPairKey(u64 t0, u64 t1)
{
	const u64 lo = std::min(t0, t1), hi = std::max(t0, t1);
	return (lo * 0x9E3779B97F4A7C15ull) ^ (hi + 0x632BE59BD9B4E019ull) ^ (hi >> 17);
}
static std::atomic<u64>& ForjaAbSkipSlot(u64 key)
{
	return s_forja_ab_skip[(key ^ (key >> 29) ^ (key >> 47)) & 255];
}
extern u64 g_forja_ab_skipped;

// 579: the pairs that "Juntar siempre" shouldn't have joined (the rules said no, or their triangles weren't the same): left alone for 63 tries. Only
// who reads the packets touches it.
struct alignas(64) ForjaAbNoRule
{
	struct
	{
		u64 key;
		u64 left;
	} at[1024];
};
FORJA_FRONT_S static ForjaAbNoRule s_forja_ab_no_rule = {};
// 1.15: and a game whose pieces are never the same triangles twice (GTA San Andreas, Bully: a hundred thousand tries and not one) hardly tries. The
// table can't learn it, as their textures change places all the time: 65 tries a frame, 3 ms of the GS thread. kMost tries in a row in vain and the
// next kRest go without, then kFew more; one that works and all of them count again.
struct alignas(64) ForjaAbVain
{
	static constexpr u32 kMost = 512, kFew = 32, kRest = 4096;
	u32 tries, rest;
};
FORJA_FRONT_S static ForjaAbVain s_forja_ab_vain = {};
static __fi auto& ForjaAbNoRuleAt(u64 key)
{
	return s_forja_ab_no_rule.at[(key ^ (key >> 29) ^ (key >> 47)) & 1023];
}

// And the ones that the renderer couldn't draw in one after all, of the pairs that are one configuration when they aren't at rest: left as they were
// before. The key with the cuts left in its lowest 12 bits: the renderer writes it, who reads the packets counts them.
static std::atomic<u64> s_forja_ab_no_fuse[256] = {};
static u64 s_forja_ab_one[256] = {}; // the renderer's: the pairs that were one configuration the last time that was tried
static std::atomic<u64>& ForjaAbNoFuseSlot(u64 key)
{
	return s_forja_ab_no_fuse[(key ^ (key >> 29) ^ (key >> 47)) & 255];
}
static bool ForjaAbNoFuse(u64 key, bool count)
{
	std::atomic<u64>& at = ForjaAbNoFuseSlot(key);
	const u64 entry = at.load(std::memory_order_relaxed);
	if (((entry ^ key) & ~0xfffull) != 0 || (entry & 0xfff) == 0)
		return false;
	if (count)
		at.store(entry - 1, std::memory_order_relaxed);
	return true;
}

// 340 in the app, "Dibujo repetido": the union of the alpha ranges a pair of textures was last joined with.
struct ForjaAbUnionEntry
{
	u64 key;
	int range[2];
	u32 wait; // it did not work: not tried for this many joined draws of the pair
};
static ForjaAbUnionEntry s_forja_ab_union[256] = {};

// 185 in the app: why a switch wasn't taken (the meter writes it) and the first few cases in full.
FORJA_FRONT_S u64 g_forja_ab_switch_fail[8] = {}; // 0 nothing pending, 1 another context, 2 a global register, 3 PRIM, 4 TEX0, 5 palette, 6 shared, 7 slot
FORJA_FRONT_S static u32 s_forja_ab_fail_examples = 0;

void GSState::ForjaAbReset()
{
	m_forja_ab.used = false;
	m_forja_ab.expect = false;
	m_forja_ab.has_b = false;
	m_forja_ab.slot = 0;
	m_forja_ab.need_rule = m_forja_ab.by_rule = m_forja_ab.other_mesh = false;
	m_forja_ab.segs.clear();
	m_forja_ab.first = {};
	m_forja_ab_tag = 0;
}

// 579: before a run joined by the rules goes: were its first two pieces the same triangles? (Asked from their count, ends and middle: it only
// decides whether to join the pair the next times.)
void GSState::ForjaAbLearnMesh()
{
	ForjaAbState& ab = m_forja_ab;
	if (!ab.has_b || ab.segs.size() < 2)
		return;
	const u16* const ib = m_index->buff;
	// (The first pass can have more triangles in front, and the second behind: ForjaFundeRun.)
	const u32 b = ab.segs[1].start, end = ab.segs.size() > 2 ? ab.segs[2].start : m_index->tail, n = std::min(b - ab.segs[0].start, end - b);
	bool same = n != 0;
	for (const u32 k : {0u, n / 2, n - 1})
		same = same && m_vertex->buff[ib[b - n + k]].XYZ.U64 == m_vertex->buff[ib[b + k]].XYZ.U64;
	ab.other_mesh = !same && ab.segs.size() == 2;
	if (m_forja_quiet)
		return;
	if (same)
		s_forja_ab_vain.tries = 0;
	else if (++s_forja_ab_vain.tries >= ForjaAbVain::kMost)
		s_forja_ab_vain = {ForjaAbVain::kMost - ForjaAbVain::kFew, ForjaAbVain::kRest};
	if (!same)
	{
		const u64 key = ForjaAbPairKey(ab.tex[0], ab.tex[1]);
		ForjaAbNoRuleAt(key) = {key, 63};
		g_forja_ab_no_mesh++;
	}
}

// A palette load for the other context while a draw waits (ApplyTEX0, before the flush): true to go on instead of flushing.
bool GSState::ForjaAbJoinCut(int i, const GIFRegTEX0& TEX0)
{
	if (g_forja_gs_ab.load(std::memory_order_relaxed) == 0 || m_index->tail == 0 || GSConfig.UserHacks_DrawBuffering ||
		m_used_buffers_idx != 1 || GSConfig.UserHacks_GPUTargetCLUTMode != GSGPUTargetCLUTMode::Disabled ||
		(m_mem.m_clut.IsInvalid() & 2)) // a draw wrote over the palette's memory: PCSX2 flushes then whatever the draw
		return false;
	const u32 a = m_prev_env.PRIM.CTXT;
	// (186: fog allowed. The vertex trace reads FOG whole, slot B's mark included, but the renderer only looks at the fog range for
	// untextured clears; the shaders take the fog from bits 0-7.)
	const int always = g_forja_gs_ab_always.load(std::memory_order_relaxed); // 579
	const bool same_ctx = static_cast<u32>(i) == a;
	if ((same_ctx && always <= 0) || !m_prev_env.PRIM.TME || (m_index->tail % 3) != 0 ||
		GSUtil::GetPrimClass(m_prev_env.PRIM.PRIM) != GS_PRIM_CLASS::GS_TRIANGLE_CLASS)
		return false;
	const GSDrawingContext& pc = m_prev_env.CTXT[a];
	const GSDrawingContext& nc = m_env.CTXT[i];
	const bool mix = g_forja_gs_ab_mix.load(std::memory_order_relaxed) > 0 && (pc.TEX0.PSM == PSMT4 || pc.TEX0.PSM == PSMT8); // 393
	if ((TEX0.PSM != PSMT4 && TEX0.PSM != PSMT8) || (pc.TEX0.PSM != TEX0.PSM && !mix) || TEX0.CSM != 0 || pc.TEX0.CSM != 0 ||
		(pc.TEX0.CPSM & 0xa) != (TEX0.CPSM & 0xa) || !ForjaAbSameDraw(pc, nc))
		return false;
	constexpr u64 kNoCld = (1ull << 61) - 1;
	GIFRegTEX0 stored = TEX0;
	stored.CPSM &= 0xa; // as ApplyTEX0 stores it
	const u64 t = stored.U64 & kNoCld;
	ForjaAbState& ab = m_forja_ab;
	if (ab.expect)
		return false; // two loads without a switch between them
	if (same_ctx && t == (pc.TEX0.U64 & kNoCld))
		return false; // the same texture: its palette changed
	if (ab.used)
	{
		if (ab.ctx[ab.slot] != a)
			return false;
		const u32 other = ab.slot ^ 1;
		if (ab.has_b ? (ab.tex[other] != t || ab.ctx[other] != static_cast<u32>(i)) : other != 1)
			return false;
		if (ab.segs.size() >= 4096)
			return false;
		if (other == 0 && !ab.a_fresh && always > 0)
			return false; // 579: back to A its palette is loaded again, and the one it began with was half another's
	}
	else
	{
		// 190: a pair of textures that couldn't be joined lately isn't joined at all for its next 15 runs (drawn as before, no
		// cost: in the other games, where A/B is now on too, a pair that never joins mustn't pay for trying).
		const u64 pair_key = ForjaAbPairKey(pc.TEX0.U64 & kNoCld, t);
		std::atomic<u64>& sk = ForjaAbSkipSlot(pair_key);
		const u64 entry = sk.load(std::memory_order_relaxed);
		bool skip = ((entry ^ pair_key) & ~0xffull) == 0 && (entry & 0xff) != 0;
		if (m_forja_role == ForjaNotes || m_forja_quiet) [[unlikely]] // 335: comparing, the front does what the renderer did
			skip = ForjaGsDos::SkipAnswer(m_forja_role == ForjaNotes, skip);
		// 579: a pair at rest, or of one context, only if the rules let it (ForjaAbSwitch: now B's registers aren't all here).
		bool rule = (skip || same_ctx) && always > 0;
		if (rule)
		{
			auto& no = ForjaAbNoRuleAt(pair_key);
			if (no.key == pair_key && no.left > 0)
			{
				rule = false;
				no.left -= !m_forja_quiet;
			}
			else if (ForjaAbNoFuse(pair_key, !m_forja_quiet))
				rule = false;
			else if (s_forja_ab_vain.rest > 0) // 1.15
			{
				rule = false;
				s_forja_ab_vain.rest -= !m_forja_quiet;
			}
			if (m_forja_role == ForjaNotes || m_forja_quiet) [[unlikely]]
				rule = ForjaGsDos::SkipAnswer(m_forja_role == ForjaNotes, rule);
		}
		if (skip && !m_forja_quiet)
		{
			sk.store(entry - 1, std::memory_order_relaxed);
			g_forja_ab_skipped += !rule;
		}
		if ((skip || same_ctx) && !rule)
			return false;
		if (!m_forja_ab_clut && m_forja_role != ForjaFront)
			m_forja_ab_clut = static_cast<GSClut::ForjaSaved*>(_aligned_malloc(sizeof(GSClut::ForjaSaved) * 3, 32));
		if (!m_forja_ab_clut && m_forja_role != ForjaFront)
			return false;
		ab.need_rule = rule;
		ab.by_rule = rule && skip;
		ab.other_mesh = false;
		ab.a_fresh = m_mem.m_clut.ForjaHolds(pc.TEX0);
		ab.used = true;
		ab.has_b = false;
		ab.slot = 0;
		ab.ctx[0] = a;
		ab.tex[0] = pc.TEX0.U64 & kNoCld;
		ab.prim[0] = m_prev_env.PRIM;
		ab.env[0] = pc;
		ab.fogcol[0] = ab.fogcol[1] = m_prev_env.FOGCOL.U32[0];
		if (m_forja_role != ForjaFront) [[likely]]
			m_mem.m_clut.ForjaSave(m_forja_ab_clut[0]); // the pending draw's palette, before the load overwrites it
		m_forja_clut_note |= ForjaClutKeepBefore; // 335: with the front, the renderer keeps it when it runs the load
		ab.clut_ok[0] = true;
		ab.clut_ok[1] = false;
		ab.clut_sent[0] = ab.clut_sent[1] = false;
		ab.again[0].on = ab.again[1].on = false;
		ab.segs.clear();
		ab.segs.push_back(ab.first);
	}
	ab.expect = true;
	ab.expect_slot = ab.slot ^ 1;
	ab.expect_ctx = static_cast<u32>(i);
	ab.expect_tex = t;
	return true;
}

// 579 in the app, "Vuelta de pareja": in a run (A1 B1 A2 B2 ...) with both palettes loaded, the next load of the other slot is the one of two pieces
// ago to the bit, and nothing between them changed what decides it: everything ApplyTEX0 does with it is known (the first time went the long way:
// WriteTest, ForjaAbJoinCut, ForjaOweClut). Only the front: nothing of this looks at the GS's memory.
template <int i>
__fi bool GSState::ForjaAbAgain(GIFRegTEX0& TEX0)
{
	ForjaAbState& ab = m_forja_ab;
	const u32 s = ab.slot ^ 1;
	const ForjaAbState::Again& again = ab.again[s];
	if (again.raw != TEX0.U64 || !again.on || m_forja_role != ForjaFront || !ab.used || !ab.has_b || ab.expect || ab.ctx[s] != static_cast<u32>(i) || ab.ctx[s] == ab.ctx[s ^ 1] ||
		!ab.clut_sent[0] || !ab.clut_sent[1] || m_index->tail == 0 || ab.segs.size() >= 4096)
		return false;
	GSClut& clut = m_mem.m_clut;
	if (!clut.ForjaIsMeta(again.before) || m_env.TEXCLUT.U64 != again.texclut || (m_tr.write && m_tr.end > m_tr.start))
		return false;
	const GSDrawingContext& pc = m_prev_env.CTXT[ab.ctx[ab.slot]];
	GSDrawingContext& nc = m_env.CTXT[i];
	if (m_prev_env.PRIM.CTXT != ab.ctx[ab.slot] || ((pc.FRAME.U64 ^ nc.FRAME.U64) | (pc.ZBUF.U64 ^ nc.ZBUF.U64) | (pc.SCISSOR.U64 ^ nc.SCISSOR.U64)) != 0)
		return false;
	clut.SetNextCLUTTEX0(TEX0.U64);
	m_forja_clut_note = again.flags;
	if (again.flags & ForjaClutNewAddress)
		m_channel_shuffle_finish = true;
	TEX0.U64 = again.tex0;
	nc.TEX0.U64 = again.tex0;
	ForjaOwedClut& o = m_forja_owed_clut;
	o.flags = (o.on ? o.flags : 0) | again.flags;
	o.on = true;
	o.tex0 = again.tex0;
	o.texclut = again.texclut;
	o.before = again.before;
	clut.ForjaWriteMeta(nc.TEX0, m_env.TEXCLUT);
	ab.expect = true;
	ab.expect_slot = s;
	ab.expect_ctx = static_cast<u32>(i);
	ab.expect_tex = ab.tex[s];
	return true;
}

// And the first vertex after it (ForjaAbSwitch): m_prev_env still has the slot's context as its last piece left it. If the game's is the same to the
// bit, there's nothing to compare or to copy but the registers that aren't a context's.
__fi bool GSState::ForjaAbSwitchAgain()
{
	ForjaAbState& ab = m_forja_ab;
	const u32 s = ab.expect_slot, ctx = m_env.PRIM.CTXT;
	// FOGCOL isn't one of these: each slot may have its own (ForjaAbSwitch), and it has to be this one's.
	constexpr u32 kGlobal = (1u << DIRTY_REG_COLCLAMP) | (1u << DIRTY_REG_DIMX) | (1u << DIRTY_REG_DTHE) |
							(1u << DIRTY_REG_PABE) | (1u << DIRTY_REG_SCANMSK) | (1u << DIRTY_REG_TEXA);
	if (!ab.again[s].on || !ab.has_b || ctx != ab.expect_ctx || ab.ctx[s] != ctx || m_index->tail == 0 || !ab.clut_ok[s] || (m_dirty_gs_regs & kGlobal) != 0 ||
		((m_env.PRIM.U32[0] ^ ab.prim[s].U32[0]) & PRIM_REG_MASK) != 0 || ((m_env.FOGCOL.U32[0] ^ ab.fogcol[s]) & FOGCOL_REG_MASK) != 0)
		return false;
	{
		const u8* const now = reinterpret_cast<const u8*>(&m_env.CTXT[ctx]);
		const u8* const was = reinterpret_cast<const u8*>(&m_prev_env.CTXT[ctx]);
		__m128i differ = _mm_setzero_si128();
		for (u32 k = 0; k < 96; k += 16)
			differ = _mm_or_si128(differ, _mm_xor_si128(_mm_loadu_si128(reinterpret_cast<const __m128i*>(now + k)), _mm_loadu_si128(reinterpret_cast<const __m128i*>(was + k))));
		if (!_mm_testz_si128(differ, differ))
			return false;
	}
	ab.expect = false;
	ab.Add(m_index->tail, s);
	ab.slot = s;
	m_forja_ab_tag = s ? 0x100u : 0u;
	for (u32 k = m_vertex->head; k < m_vertex->tail; k++)
	{
		m_vertex->buff[k].FOG = (m_vertex->buff[k].FOG & ~0x100u) | m_forja_ab_tag;
		m_forja_running[s ^ 1].indices |= 1u << 31; // 579: the other slot may have it too, as it was
	}
	std::memcpy(&m_prev_env, &m_env, 88);
	m_dirty_gs_regs = 0;
	m_backed_up_ctx = ctx;
	if (!m_forja_quiet) [[likely]]
	{
		g_forja_ab_switches++;
		g_forja_ab_mix_switches += ab.env[0].TEX0.PSM != ab.env[1].TEX0.PSM;
	}
	return true;
}

// Right after the CLUT load that ForjaAbJoinCut let through: the other slot's palette, kept the first time.
void GSState::ForjaAbAfterClutWrite()
{
	ForjaAbState& ab = m_forja_ab;
	if (ab.expect && !ab.clut_ok[ab.expect_slot])
	{
		if (m_forja_role != ForjaFront) [[likely]]
			m_mem.m_clut.ForjaSave(m_forja_ab_clut[ab.expect_slot]);
		ab.clut_ok[ab.expect_slot] = true;
	}
}

// CheckFlushes, the first vertex after a joined palette load: true when the draw goes on in the other slot (no flush).
bool GSState::ForjaAbSwitch()
{
	ForjaAbState& ab = m_forja_ab;
	ab.expect = false;
	const u32 ctx = m_env.PRIM.CTXT;
	const GSDrawingContext& nc = m_env.CTXT[ctx];
	const u32 s = ab.expect_slot;
	constexpr u64 kNoCld = (1ull << 61) - 1;
	const bool same_ctx = ab.expect_ctx == ab.ctx[ab.slot]; // 579
	auto fail = [&](int why) {
		// 579: with another context PRIM changes and CheckFlushes cuts right after this. With the same one nothing may have changed that it looks at
		// (two palettes for one texture): the pending draw goes now, as it would have at the load.
		if (same_ctx)
			Flush(GSFlushReason::CLUTCHANGE);
		if (m_forja_quiet) // 335
			return false;
		g_forja_ab_switch_fail[why]++;
		if (s_forja_ab_fail_examples < 8)
		{
			s_forja_ab_fail_examples++;
			const GSDrawingContext& ref = ab.env[(s == 1 && !ab.has_b) ? 0 : s];
			ProbeLog("GS A/B switch refused (185): why %d slot %u ctx %u (expected %u) PRIM %03x (slot A %03x) TEX0 %016llx (expected %016llx) "
					 "dirty %08x; FRAME %llx/%llx ZBUF %llx/%llx SCISSOR %llx/%llx TEST %llx/%llx ALPHA %llx/%llx CLAMP %llx/%llx XYOFFSET %llx/%llx\n",
				why, s, ctx, ab.expect_ctx, m_env.PRIM.U32[0] & PRIM_REG_MASK, ab.prim[0].U32[0] & PRIM_REG_MASK,
				static_cast<unsigned long long>(nc.TEX0.U64 & kNoCld), static_cast<unsigned long long>(ab.expect_tex), m_dirty_gs_regs,
				static_cast<unsigned long long>(nc.FRAME.U64), static_cast<unsigned long long>(ref.FRAME.U64),
				static_cast<unsigned long long>(nc.ZBUF.U64), static_cast<unsigned long long>(ref.ZBUF.U64),
				static_cast<unsigned long long>(nc.SCISSOR.U64), static_cast<unsigned long long>(ref.SCISSOR.U64),
				static_cast<unsigned long long>(nc.TEST.U64), static_cast<unsigned long long>(ref.TEST.U64),
				static_cast<unsigned long long>(nc.ALPHA.U64), static_cast<unsigned long long>(ref.ALPHA.U64),
				static_cast<unsigned long long>(nc.CLAMP.U64), static_cast<unsigned long long>(ref.CLAMP.U64),
				static_cast<unsigned long long>(nc.XYOFFSET.U64), static_cast<unsigned long long>(ref.XYOFFSET.U64));
		}
		return false;
	};
	if (m_index->tail == 0)
		return fail(0);
	if (ctx != ab.expect_ctx)
	{
		// The game drew on in the same context after loading the other slot's palette: the pending draw goes now with its own
		// palette, and what comes next starts a new draw with the loaded one.
		fail(1);
		Flush(GSFlushReason::CLUTCHANGE);
		return false;
	}
	constexpr u32 kGlobal = (1u << DIRTY_REG_COLCLAMP) | (1u << DIRTY_REG_DIMX) | (1u << DIRTY_REG_DTHE) |
							(1u << DIRTY_REG_PABE) | (1u << DIRTY_REG_SCANMSK) | (1u << DIRTY_REG_TEXA);
	if ((m_dirty_gs_regs & kGlobal) != 0)
		return fail(2);
	// 579: the fog's colour can be each slot's own (a second pass that adds or multiplies has a black fog: the first one put it already), when both go
	// in one draw (ForjaGsFunde.h). No other way of joining takes it.
	const bool first_b = s == 1 && !ab.has_b;
	bool two_fogs = false;
	if (((m_env.FOGCOL.U32[0] ^ ab.fogcol[s]) & FOGCOL_REG_MASK) != 0)
	{
		if (!first_b || g_forja_gs_ab_always.load(std::memory_order_relaxed) <= 0 || g_forja_gs_funde.load(std::memory_order_relaxed) == 0)
			return fail(2);
		auto& no = ForjaAbNoRuleAt(ForjaAbPairKey(ab.tex[0], ab.expect_tex));
		if (no.left > 0 && no.key == ForjaAbPairKey(ab.tex[0], ab.expect_tex))
		{
			no.left -= !m_forja_quiet;
			return fail(2);
		}
		two_fogs = true;
	}
	// PRIM: the first time in slot B, any triangles with a texture and no fog (the rest is compared in the draw's configuration);
	// back in a slot, its PRIM exactly as it was.
	if (s == 1 && !ab.has_b)
	{
		// 186: with or without fog (the 185's test: every switch refused for that, A without fog and B with it).
		if (GSUtil::GetPrimClass(m_env.PRIM.PRIM) != GS_PRIM_CLASS::GS_TRIANGLE_CLASS || !m_env.PRIM.TME)
			return fail(3);
	}
	else if (const u32 differ = (m_env.PRIM.U32[0] ^ ab.prim[s].U32[0]) & PRIM_REG_MASK; differ != 0 &&
			 // 393: another kind of triangles is the same draw (the indices are of loose triangles by now)
			 ((differ & ~7u) != 0 || g_forja_gs_ab_mix.load(std::memory_order_relaxed) == 0 ||
				 GSUtil::GetPrimClass(m_env.PRIM.PRIM) != GS_PRIM_CLASS::GS_TRIANGLE_CLASS))
		return fail(3);
	if ((nc.TEX0.U64 & kNoCld) != ab.expect_tex)
		return fail(4);
	if (!ab.clut_ok[s])
		return fail(5);
	if (s == 1 && !ab.has_b)
	{
		if (!ForjaAbSameDraw(ab.env[0], nc))
			return fail(6);
		if (two_fogs)
			ab.need_rule = ab.by_rule = true;
		if (ab.need_rule && !ForjaFunde::Rules(ab.prim[0], ab.env[0], m_env.PRIM, nc)) // 579
		{
			const u64 key = ForjaAbPairKey(ab.tex[0], ab.expect_tex);
			if (!m_forja_quiet)
				ForjaAbNoRuleAt(key) = {key, 63};
			return fail(7);
		}
		if (!m_forja_quiet)
		{
			g_forja_ab_by_rule += ab.by_rule;
			g_forja_ab_same_ctx += same_ctx;
		}
		ab.env[1] = nc;
		ab.fogcol[1] = m_env.FOGCOL.U32[0];
		ab.tex[1] = ab.expect_tex;
		ab.ctx[1] = ctx;
		ab.prim[1] = m_env.PRIM;
		ab.has_b = true;
	}
	else if (!ForjaAbSameSlot(ab.env[s], nc))
		return fail(7);
	ab.Add(m_index->tail, s);
	ab.slot = s;
	m_forja_ab_tag = s ? 0x100u : 0u;
	// Vertices of the new strip already sent (with ADC) took the old mark.
	for (u32 k = m_vertex->head; k < m_vertex->tail; k++)
	{
		m_vertex->buff[k].FOG = (m_vertex->buff[k].FOG & ~0x100u) | m_forja_ab_tag;
		m_forja_running[s ^ 1].indices |= 1u << 31; // 579: the other slot may have it too, as it was
	}
	// The pending draw's environment follows the slot, as when a draw starts (VertexKick): the dirty checks then watch this context.
	std::memcpy(&m_prev_env, &m_env, 88);
	std::memcpy(&m_prev_env.CTXT[ctx], &m_env.CTXT[ctx], 96);
	std::memcpy(&m_prev_env.CTXT[ctx].offset, &m_env.CTXT[ctx].offset, sizeof(m_env.CTXT[ctx].offset));
	std::memcpy(&m_prev_env.CTXT[ctx].scissor, &m_env.CTXT[ctx].scissor, sizeof(m_env.CTXT[ctx].scissor));
	m_dirty_gs_regs = 0;
	m_backed_up_ctx = ctx;
	if (!m_forja_quiet) [[likely]]
	{
		g_forja_ab_switches++;
		g_forja_ab_mix_switches += ab.env[0].TEX0.PSM != ab.env[1].TEX0.PSM; // 393
	}
	return true;
}

// The loaded palette while a run is drawn with its slots', and back.
void GSState::ForjaAbClutHold()
{
	m_forja_ab_point = g_forja_gs_ab_light.load(std::memory_order_relaxed) != 0;
	if (m_forja_ab_point)
		m_mem.m_clut.ForjaHold(m_forja_ab_held);
	else
		m_mem.m_clut.ForjaSave(m_forja_ab_clut[2]);
}

void GSState::ForjaAbClutSlot(u32 s)
{
	if (m_forja_ab_point)
		m_mem.m_clut.ForjaLook(m_forja_ab_clut[s]);
	else
		m_mem.m_clut.ForjaRestore(m_forja_ab_clut[s]);
}

void GSState::ForjaAbClutBack()
{
	if (m_forja_ab_point)
		m_mem.m_clut.ForjaBack(m_forja_ab_held);
	else
		m_mem.m_clut.ForjaRestore(m_forja_ab_clut[2]);
}

// A slot's context and palette for its piece (FlushPrim runs with m_draw_env and PRIM on m_prev_env).
void GSState::ForjaAbSetSlot(u32 s)
{
	const ForjaAbState& ab = m_forja_ab;
	const u32 ctx = ab.ctx[s];
	m_prev_env.PRIM = ab.prim[s];
	m_prev_env.FOGCOL.U32[0] = ab.fogcol[s];
	m_prev_env.CTXT[ctx] = ab.env[s];
	UpdateContext();
	ForjaAbClutSlot(s);
}

// Copies the indices of one slot's segments (slot >= 0) or of one segment (seg >= 0) into the scratch buffers, with their own copy of
// the vertices they use (renumbered from 0). Returns the number of indices; the vertices are m_forja_ab_scratch's count.
u32 GSState::ForjaAbCompact(const GSVertexBuff& vb, const GSIndexBuff& ib, u32 total, int slot, int seg, u32 from, u32 to)
{
	ForjaGsPhase::CopyScope copying; // 716: the meter
	ForjaAbScratch& sc = m_forja_ab_scratch;
	const ForjaAbState& ab = m_forja_ab;
	const u32 nsegs = static_cast<u32>(ab.segs.size());
	sc.Reserve(total * 2 + 16, total + 16, std::max(vb.tail, vb.next) + 16);
	u32 ni = 0, nv = 0;
	// 573: a piece's vertices are nearly always its own, one after another. Its indices are copied eight at a time and looked at on the way: they
	// begin at the lowest, end at the highest, never leave those two and never go up by more than one, so none is left out (a clipped fan
	// does) and they come in the order the map gives; and after the piece before's. Then the vertices are one block, and what comes out is the same.
	{
		bool tight = g_forja_gs_ab_regs.load(std::memory_order_relaxed);
		u32 past = 0;
		for (u32 k = from; tight && k < std::min(nsegs, to); k++)
		{
			if ((slot >= 0 && ab.segs[k].slot != static_cast<u32>(slot)) || (seg >= 0 && k != static_cast<u32>(seg)))
				continue;
			const u32 begin = ab.segs[k].start;
			const u32 end = (k + 1 < nsegs) ? ab.segs[k + 1].start : total;
			if (begin >= end)
				continue;
			const u16* RESTRICT in = ib.buff + begin;
			u16* RESTRICT out = sc.i + ni;
			const u32 n = end - begin, lo = in[0], hi = in[n - 1];
			if (hi < lo || hi - lo > 32766 || lo < past)
			{
				tight = false;
				break;
			}
			const u32 top = hi - lo;
			const __m128i vlo = _mm_set1_epi16(static_cast<s16>(lo)), vadd = _mm_set1_epi16(static_cast<s16>(nv));
			const __m128i vtop = _mm_set1_epi16(static_cast<s16>(top)), one = _mm_set1_epi16(1);
			__m128i bad = _mm_setzero_si128();
			u32 sbad = 0, j = 0;
			const auto single = [&](u32 i) {
				const u32 r = static_cast<u32>(in[i]) - lo;
				sbad |= static_cast<u32>(r > top) | static_cast<u32>(i != 0 && static_cast<s32>(in[i]) - static_cast<s32>(in[i - 1]) > 1);
				out[i] = static_cast<u16>(r + nv);
			};
			for (; j < n && j < 8; j++)
				single(j);
			for (; j + 8 <= n; j += 8)
			{
				const __m128i x = _mm_loadu_si128(reinterpret_cast<const __m128i*>(in + j));
				const __m128i before = _mm_loadu_si128(reinterpret_cast<const __m128i*>(in + j - 1));
				const __m128i r = _mm_sub_epi16(x, vlo);
				bad = _mm_or_si128(bad, _mm_or_si128(_mm_cmpgt_epi16(_mm_sub_epi16(x, before), one), _mm_subs_epu16(r, vtop)));
				_mm_storeu_si128(reinterpret_cast<__m128i*>(out + j), _mm_add_epi16(r, vadd));
			}
			for (; j < n; j++)
				single(j);
			if (sbad != 0 || !_mm_testz_si128(bad, bad))
			{
				tight = false;
				break;
			}
			std::memcpy(&sc.v[nv], &vb.buff[lo], (top + 1) * sizeof(GSVertex));
			ni += n;
			nv += top + 1;
			past = hi + 1;
		}
		if (tight)
		{
			m_forja_ab_scratch_nv = nv;
			return ni;
		}
		ni = nv = 0; // the map, as always
	}
	for (u32 k = from; k < std::min(nsegs, to); k++) // 545: from, to
	{
		if ((slot >= 0 && ab.segs[k].slot != static_cast<u32>(slot)) || (seg >= 0 && k != static_cast<u32>(seg)))
			continue;
		const u32 begin = ab.segs[k].start;
		const u32 end = (k + 1 < nsegs) ? ab.segs[k + 1].start : total;
		for (u32 j = begin; j < end; j++)
		{
			const u32 idx = ib.buff[j];
			u16& m = sc.map[idx];
			if (m == 0xffff)
			{
				m = static_cast<u16>(nv);
				sc.v[nv] = vb.buff[idx];
				sc.orig[nv] = idx;
				nv++;
			}
			sc.i[ni++] = m;
		}
	}
	for (u32 k = 0; k < nv; k++)
		sc.map[sc.orig[k]] = 0xffff;
	m_forja_ab_scratch_nv = nv;
	return ni;
}

// 573: whether a piece that waited alone draws the same from its own buffers as from a copy of what it uses (ForjaAbCompact): no vertex left
// out, from the first of the buffer to the last one used. Some of what a draw decides (whether it covers itself, a flat piece's Z) counts them
// all. (The ones sent after it, of a strip that goes on, are left out by who asks: ForjaAbFlush, ForjaNoteDraw.)
bool GSState::ForjaAbAloneAsIs() const
{
	const u32 total = m_index->tail;
	if (total == 0 || m_forja_ab.segs[0].start != 0)
		return false;
	const u16* RESTRICT ib = m_index->buff;
	u32 next = 0, bad = 0;
	for (u32 j = 0; j < total; j++)
	{
		const u32 x = ib[j];
		bad |= x > next;
		next += x == next;
	}
	return bad == 0 && next == m_vertex->next;
}

// 545 in the app, "A/B por pasadas". Slot a is a pass whose result doesn't depend on what was there, but for its Z test, and that leaves its
// own Z: no destination colour or alpha in its blend (Black: Cs * FIX), an alpha test that nothing fails. Slot b goes over it with the same
// Z test; what it writes and how it blends is its own business, as every pixel gets it once, over its a. (Their target, depth buffer
// and scissor are the same: ForjaAbSameDraw.) Mipmaps are fine: the shader works out each pixel's level, and the draw's base level only
// says which are loaded; the filter must not depend on the level, as it is one for the whole draw.
static bool ForjaAbPassRules(const GIFRegPRIM& pa, const GSDrawingContext& a, const GIFRegPRIM& pb, const GSDrawingContext& b)
{
	const GIFRegALPHA& f = a.ALPHA;
	return pa.TME && pb.TME && !pa.AA1 && !pb.AA1 && (!pa.ABE || f.IsOpaque() || (f.A != 1 && f.B != 1 && f.C != 1 && f.D != 1)) &&
		   (!a.TEST.ATE || a.TEST.ATST == ATST_ALWAYS) && !a.TEST.DATE && !b.TEST.DATE && a.TEST.ZTE && b.TEST.ZTE &&
		   a.TEST.ZTST == ZTST_GEQUAL && b.TEST.ZTST == ZTST_GEQUAL && !a.ZBUF.ZMSK && a.XYOFFSET.U64 == b.XYOFFSET.U64 &&
		   a.TEX1.IsMinLinear() == a.TEX1.IsMagLinear() && b.TEX1.IsMinLinear() == b.TEX1.IsMagLinear();
}
static bool ForjaAbReadsTarget(const GSDrawingContext& c, const u64 (&tex)[2], const GSDrawingContext (&env)[2]);
static bool ForjaParesSameMesh(const GSVertex* RESTRICT v, const u16* RESTRICT a, const u16* RESTRICT b, u32 n);

// The pairs whose run can't be one draw: straight to the passes for their next 255 runs.
struct ForjaAbPassEntry
{
	u64 key;
	u32 left;
};
static ForjaAbPassEntry s_forja_ab_pass[256] = {};

// 573 in the app: whether a run's two slots can be one draw is up to their registers far more than to their textures, and a game has few sets of
// registers: Battlefield 2 prepared 11,000 draws a second to find out, again and again, that a material and its light blend differently (the
// table above has 256 places and a frame has 182 pairs, so they push each other out). Three failed tries in a row set the registers aside for
// 255 runs, then twice as many each time, up to 4,095; the try after that is a whole one, so a set that starts to join is found. Registers
// that ever joined need 32 failures. It only picks between ways of drawing that were already there.
struct ForjaAbRegsEntry
{
	u64 key;
	u16 fails, top, left, joined;
};
static ForjaAbRegsEntry s_forja_ab_regs[1024] = {};
// And only a pair that was refused itself is taken for known: one that would join (an object of two materials) always gets its try.
// Two to a place: with one, 13 of the 330 pairs of a frame of Battlefield 2 threw each other out, and each was tried again.
static u64 s_forja_ab_refused[2048][2] = {};
static __fi u64* ForjaAbRefusedAt(u64 pair)
{
	return s_forja_ab_refused[(pair ^ (pair >> 29) ^ (pair >> 47)) & 2047];
}
static __fi bool ForjaAbWasRefused(u64 pair)
{
	const u64* const at = ForjaAbRefusedAt(pair);
	return at[0] == pair || at[1] == pair;
}
static __fi void ForjaAbNoteRefused(u64 pair, bool refused)
{
	u64* const at = ForjaAbRefusedAt(pair);
	if (!refused)
	{
		at[0] = at[0] == pair ? 0 : at[0];
		at[1] = at[1] == pair ? 0 : at[1];
	}
	else if (at[0] != pair)
	{
		at[1] = at[0];
		at[0] = pair;
	}
}

// The pairs whose runs went by passes: taken apart, each piece would be a draw of its own again, so they don't get the 189's 15 runs of rest.
struct ForjaAbWentEntry
{
	u64 key;
	u32 left;
};
static ForjaAbWentEntry s_forja_ab_went[1024] = {};

// What the configurations of the two slots take from their registers. 0 when both are the same: nothing says they won't join.
// (Without TEX1's K, each object's own bias of the level: with it Battlefield 2 has 220 sets instead of 22. Only whether both have the same.)
u64 GSState::ForjaAbRegsKey() const
{
	const auto mix = [](u64 h, u64 k) {
		h = (h ^ k) * 0x9E3779B97F4A7C15ull;
		return h ^ (h >> 32);
	};
	u64 k[2];
	for (u32 s = 0; s < 2; s++)
	{
		const GIFRegPRIM& p = m_forja_ab.prim[s];
		const GSDrawingContext& c = m_forja_ab.env[s];
		u64 h = mix(0, p.U32[0] & PRIM_REG_MASK & ~(7u | (1u << 9))); // but the kind of triangle and the context's number
		h = mix(h, p.ABE ? c.ALPHA.U64 : 0);
		h = mix(h, c.TEST.U64);
		h = mix(h, c.TEX1.U32[0]);
		k[s] = mix(h, u64(c.FBA.FBA) | (u64(c.CLAMP.WMS) << 1) | (u64(c.CLAMP.WMT) << 3) | (u64(c.TEX0.PSM) << 5) | (u64(c.TEX0.TFX) << 11) |
					  (u64(c.TEX0.TCC) << 13) | (u64(c.ZBUF.ZMSK) << 14));
	}
	const u64 same_k = m_forja_ab.env[0].TEX1.K == m_forja_ab.env[1].TEX1.K;
	return k[0] == k[1] && same_k ? 0 : (mix(mix(k[0], k[1]), u64(m_prev_env.COLCLAMP.CLAMP) | (u64(m_prev_env.PABE.PABE) << 1) | (same_k << 2)) | 1);
}

// 573: by the registers alone (the front asks too, for the runs' vertex traces).
bool GSState::ForjaAbGoesByPasses() const
{
	const ForjaAbState& ab = m_forja_ab;
	return ForjaAbPassRules(ab.prim[0], ab.env[0], ab.prim[1], ab.env[1]) || ForjaAbPassRules(ab.prim[1], ab.env[1], ab.prim[0], ab.env[0]);
}

// The slot that goes first in the run in hand, or -1 when its two slots aren't a pass and another over it.
int GSState::ForjaAbFirstPass() const
{
	const ForjaAbState& ab = m_forja_ab;
	int first = -1;
	for (int f = 0; f < 2 && first < 0; f++)
	{
		if (ForjaAbPassRules(ab.prim[f], ab.env[f], ab.prim[f ^ 1], ab.env[f ^ 1]))
			first = f;
	}
	if (first < 0)
	{
		if ((g_forja_ab_pass_n[ForjaAbPassRule]++ & 4095) == 0 && g_forja_ab_pass_n[ForjaAbPassRule] < 8 * 4096)
			ProbeLog("GS A/B by passes refused (545): PRIM %03x/%03x TEST %llx/%llx ALPHA %llx/%llx ZBUF %llx TEX0 %llx/%llx TEX1 %llx/%llx XYOFFSET "
					 "%llx/%llx\n",
				ab.prim[0].U32[0] & PRIM_REG_MASK, ab.prim[1].U32[0] & PRIM_REG_MASK, static_cast<unsigned long long>(ab.env[0].TEST.U64),
				static_cast<unsigned long long>(ab.env[1].TEST.U64), static_cast<unsigned long long>(ab.env[0].ALPHA.U64),
				static_cast<unsigned long long>(ab.env[1].ALPHA.U64), static_cast<unsigned long long>(ab.env[0].ZBUF.U64),
				static_cast<unsigned long long>(ab.tex[0]), static_cast<unsigned long long>(ab.tex[1]),
				static_cast<unsigned long long>(ab.env[0].TEX1.U64), static_cast<unsigned long long>(ab.env[1].TEX1.U64),
				static_cast<unsigned long long>(ab.env[0].XYOFFSET.U64), static_cast<unsigned long long>(ab.env[1].XYOFFSET.U64));
		return -1;
	}
	if (ForjaAbReadsTarget(ab.env[first], ab.tex, ab.env))
	{
		g_forja_ab_pass_n[ForjaAbPassReads]++;
		return -1;
	}
	return first;
}

// 579 in the app, "Material y luz en un dibujo" (GS/ForjaGsFunde.h). The slot whose pieces go first when each one of the other's is a second pass
// over its very triangles that the same draw can do, or -1. By the registers, and by the first pieces when they say yes both ways. (front: the other
// thread, without the textures that read the target, whose table is this one's.)
int GSState::ForjaFundeFirst(bool front) const
{
	const ForjaAbState& ab = m_forja_ab;
	const GSDrawingContext& c = ab.env[0];
	if (!m_prev_env.COLCLAMP.CLAMP || m_prev_env.PABE.PABE || (m_prev_env.SCANMSK.MSK & 2) || (c.FRAME.PSM != PSMCT32 && c.FRAME.PSM != PSMCT24) ||
		ab.prim[0].FST || ab.segs.size() < 2)
		return -1;
	const bool ways[2] = {ForjaFunde::Rules(ab.prim[0], ab.env[0], ab.prim[1], ab.env[1]), ForjaFunde::Rules(ab.prim[1], ab.env[1], ab.prim[0], ab.env[0])};
	if (!ways[0] && !ways[1])
		return -1;
	int first = ways[0] ? 0 : 1;
	if (ways[0] && ways[1])
	{
		const auto same = [&](u32 k) { // (the piece before may have more triangles in front, and the one after more behind: ForjaFundeRun)
			const u32 a = ab.segs[k].start, b = ab.segs[k + 1].start, end = k + 2 < ab.segs.size() ? ab.segs[k + 2].start : m_index->tail;
			const u32 n = std::min(b - a, end - b);
			return b > a && end > b && (ab.Known(k + 1, n) || ForjaParesSameMesh(m_vertex->buff, m_index->buff + b - n, m_index->buff + b, n));
		};
		if (same(0))
			first = static_cast<int>(ab.segs[0].slot);
		else if (ab.segs.size() > 2 && same(1))
			first = static_cast<int>(ab.segs[1].slot);
		else
			return -1;
	}
	if (front)
		return first;
	return ForjaAbReadsTarget(ab.env[first], ab.tex, ab.env) ? -1 : first;
}

// The pairs that couldn't be: not tried again for their next run, then 3, 7, 15 and 31 while they go on so (it can be only for the alpha of that
// time's colours).
struct ForjaFundeSkip
{
	u64 key;
	u16 left, step;
};
static ForjaFundeSkip s_forja_funde_skip[256] = {};

// 589 in the app: whether a piece can have a triangle over another with the very same Z, so that GEQUAL lets both draw: it is all at one Z and isn't
// one triangle or two that only share a side. Then the second pass goes over what the whole first one left, as in the PS2. (Nearly every piece says no
// at its second vertex. What isn't asked: two triangles in the very same place of a piece that isn't flat, whose second light is lost. Looking for them
// takes 0.3 ms a frame of Battlefield 2, some 20 cycles a triangle, and there 6 pieces in 4,866 have one, of a pixel.)
static __fi bool ForjaFundeStacks(const GSVertex* RESTRICT v, const u16* RESTRICT ix, u32 n)
{
	const u32 z = v[ix[0]].XYZ.Z;
	for (u32 j = 1; j < n; j++)
	{
		if (v[ix[j]].XYZ.Z != z) [[likely]]
			return false;
	}
	if (n != 6)
		return n > 3;
	// The corner of each one that isn't the other's, at the two sides of the side they share?
	const auto xy = [&](u32 j) { return v[ix[j]].XYZ.U32[0]; };
	for (u32 j = 0; j < 3; j++)
	{
		const u32 p = xy(j), q = xy((j + 1) % 3);
		for (u32 k = 3; k < 6; k++)
		{
			const u32 r = xy(k), s = xy(3 + (k - 2) % 3);
			if (!((p == r && q == s) || (p == s && q == r)))
				continue;
			const auto side = [&](u32 c) {
				const s64 px = p & 0xffff, py = p >> 16, qx = q & 0xffff, qy = q >> 16, cx = c & 0xffff, cy = c >> 16;
				const s64 cross = (qx - px) * (cy - py) - (qy - py) * (cx - px);
				return (cross > 0) - (cross < 0);
			};
			return side(xy((j + 2) % 3)) * side(xy(3 + (k - 1) % 3)) > 0;
		}
	}
	return true;
}

// 592 in the app: what a part of a run (at most 65,535 vertices) is drawn from, and where it left off.
struct ForjaFundeGathered
{
	enum Kind : u8 { Both, First, Second, Apart }; // (Apart: 589, both, but one pass after the other)
	u32 at = 0; // the segment, and what of it is already in
	u32 from = 0;
	u32 npieces = 0, nv = 0, ni = 0, pairs = 0;
	bool lone = false;
	bool level = true; // 589: some piece may be all at one Z (ForjaFundeStacks)
};
static std::vector<ForjaFunde::Piece> s_forja_funde_pieces;
static std::vector<ForjaFunde::Part> s_forja_funde_parts;
static std::vector<u8> s_forja_funde_what;

// 592 in the app, "Corrida corta": the usual run is nothing but pairs whose meshes the front told to be the same (588, ForjaRunAdd), all of them with
// their vertices told: its pieces are those segments. False: any other, and nothing was done (ForjaFundeGather).
__fi bool GSState::ForjaFundeKnownPairs(u32 total, u32 first, bool fog, ForjaFundeGathered& g) const
{
	const ForjaAbSeg* const segs = m_forja_ab.segs.data();
	const u32 nsegs = static_cast<u32>(m_forja_ab.segs.size());
	ForjaFunde::Piece* const pieces = s_forja_funde_pieces.data();
	if ((nsegs & 1) != 0 || segs[0].start != 0)
		return false;
	u32 nv = 0, np = 0, steep = 1;
	for (u32 k = 0; k < nsegs; k += 2)
	{
		const ForjaAbSeg &a = segs[k], &b = segs[k + 1];
		const u32 start = a.start, second = b.start, n = second - start, end = k + 2 < nsegs ? segs[k + 2].start : total;
		if (((a.slot ^ first) | (b.slot ^ first ^ 1) | (a.traced ^ n) | (b.traced ^ n) | (b.same ^ n) | ((end - second) ^ n)) != 0 || n == 0 ||
			(fog && b.same_fog == 0))
			return false;
		pieces[np++] = {start, n, a.first, b.first, a.vertices, static_cast<u16>(k), static_cast<u16>(k + 1)};
		nv += a.vertices;
		steep &= a.steep;
	}
	if (nv > 65535)
		return false;
	g.at = nsegs;
	g.from = total;
	g.npieces = g.pairs = np;
	g.nv = nv;
	g.ni = total / 2;
	g.level = steep == 0;
	g_forja_gs_same_n[0] += np;
	return true;
}

// Any run: each piece, from where it was left. A pair is a piece of the first slot and, over its last triangles, the next one of the second: what the
// first has in front or the second behind goes with that pass alone, and so does everything of two pieces that aren't the same mesh.
__noinline void GSState::ForjaFundeGather(const GSVertex* RESTRICT v, const u16* RESTRICT ix, u32 total, u32 first, bool fog, ForjaFundeGathered& g) const
{
	using enum ForjaFundeGathered::Kind;
	const ForjaAbState& ab = m_forja_ab;
	const u32 nsegs = static_cast<u32>(ab.segs.size());
	const auto start = [&](u32 k) { return k < nsegs ? ab.segs[k].start : total; };
	u32 at = g.at, from = g.from, np = 0, nv = 0, ni = 0, pairs = 0;
	bool lone = false, full = false;
	const auto add = [&](ForjaFundeGathered::Kind what, u32 begin, u32 n, u32 second) {
		// 588: what the front noted of a whole segment (ForjaRunAdd): neither its vertices nor its indices are read here.
		const ForjaAbSeg& seg_a = ab.segs[at];
		const bool told = seg_a.traced == n && begin == seg_a.start;
		const u32 a = told ? seg_a.first : ix[begin], count = told ? seg_a.vertices : ix[begin + n - 1] + 1u - a;
		if (what != Both && !told) // (the pairs' indices were looked at)
		{
			u32 out = ix[begin + n - 1] < a;
			for (u32 j = 0; j < n; j++)
				out |= static_cast<u16>(ix[begin + j] - a) >= count;
			if (out)
				return false;
		}
		if (nv + count > 65535)
			return false;
		const u16 seg = told ? static_cast<u16>(at) : ForjaFunde::kNoSegment;
		if (what == Both)
		{
			const ForjaAbSeg& h = ab.segs[at + 1];
			s_forja_funde_pieces[np] = {begin, n, a, h.traced != 0 ? h.first : ix[second], count, seg,
				h.traced == n ? static_cast<u16>(at + 1) : ForjaFunde::kNoSegment};
		}
		else
			s_forja_funde_pieces[np] = {begin, n, a, what == First ? ForjaFunde::kNoSecond : a, count, seg, seg};
		s_forja_funde_what[np++] = static_cast<u8>(what);
		nv += count;
		ni += n;
		return true;
	};
	while (at < nsegs && !full)
	{
		const u32 end = start(at + 1);
		if (from >= end)
		{
			at++;
			continue;
		}
		if (ab.segs[at].slot != first)
		{
			if (add(Second, from, end - from, 0))
			{
				lone = true;
				from = end;
			}
			else
				full = true;
			continue;
		}
		const u32 n = at + 1 < nsegs && ab.segs[at + 1].slot != first ? std::min(end - from, start(at + 2) - end) : 0;
		const bool known = n != 0 && ab.Known(at + 1, n); // 588
		bool both = known || (n != 0 && ForjaParesSameMesh(v, ix + end - n, ix + end, n));
		if (n != 0)
			g_forja_gs_same_n[known ? 0 : 1]++;
		if (known && fog)
			both = ab.segs[at + 1].same_fog != 0;
		else if (both && fog) // the vertex goes with the first pass's
		{
			const u32 a = ix[end - n], b = ix[end], count = ix[end - 1] + 1u - a;
			u32 diff = 0;
			for (u32 j = 0; j < count; j++)
				diff |= v[a + j].FOG ^ v[b + j].FOG;
			both = (diff & 0xff) == 0;
		}
		const u32 before = end - from - (both ? n : 0);
		if (before != 0 && !add(First, from, before, 0))
		{
			full = true;
			continue;
		}
		from += before;
		if (!both)
			continue;
		if (!add(Both, from, n, end))
		{
			full = true;
			continue;
		}
		pairs++;
		from = end + n;
		at++;
	}
	g = {at, from, np, nv, ni, pairs, lone, true};
}

// What is drawn: all the pairs at once when the first pass covers what was there, or each one's two passes. known: they are all pairs.
__noinline u32 GSState::ForjaFundeSplit(const ForjaFundeGathered& g, bool covers, bool known) const
{
	using Funde = GSHWDrawConfig::Funde;
	ForjaFunde::Part* const parts = s_forja_funde_parts.data();
	u32 np = 0, begin = 0;
	const auto part = [&](u32 k, u32 n) {
		if (np != 0 && parts[np - 1].kind == k && parts[np - 1].first + parts[np - 1].count == begin)
			parts[np - 1].count += n;
		else
			parts[np++] = {k, begin, n};
	};
	for (u32 k = 0; k < g.npieces; k++)
	{
		const u32 n = s_forja_funde_pieces[k].nindex, what = known ? static_cast<u32>(ForjaFundeGathered::Both) : s_forja_funde_what[k];
		const bool one = covers && what != ForjaFundeGathered::Apart;
		if (what != ForjaFundeGathered::Second)
			part(one ? Funde::Opaque : Funde::OnlyA, n);
		if (what == ForjaFundeGathered::Second || (what != ForjaFundeGathered::First && !one))
			part(Funde::OnlyB, n);
		begin += n;
	}
	return np;
}

// The run in hand, its pairs in one draw (or one after another in the same setup, when a piece's triangles may lie on each other and the first pass
// blends). piece: draws one as always. pass: prepares a slot. False: nothing was drawn, it goes the other ways.
template <typename Piece, typename Pass>
bool GSState::ForjaFundeRun(const GSVertexBuff& vb, const GSIndexBuff& ib, u32 total, u64 pair_key, Piece&& piece, Pass&& pass)
{
	using Funde = GSHWDrawConfig::Funde;
	const ForjaAbState& ab = m_forja_ab;
	const int f = ForjaFundeFirst();
	if (f < 0)
		return false;
	ForjaGsPhase::FundeScope merging; // 716: the meter
	ForjaFundeSkip& skip = s_forja_funde_skip[(pair_key ^ (pair_key >> 29) ^ (pair_key >> 47)) & 255];
	if (skip.key == pair_key && skip.left > 0)
	{
		skip.left--;
		g_forja_funde_n[ForjaFundeKnown]++;
		return false;
	}
	const u32 first = static_cast<u32>(f), nsegs = static_cast<u32>(ab.segs.size());
	const bool fog = ab.prim[0].FGE || ab.prim[1].FGE;
	const auto start = [&](u32 k) { return k < nsegs ? ab.segs[k].start : total; };
	// (A segment gives two pieces at most, and a piece two parts.)
	if (const size_t most = nsegs * 2 + 2; s_forja_funde_what.size() < most) [[unlikely]]
	{
		s_forja_funde_pieces.resize(most + 256);
		s_forja_funde_parts.resize((most + 256) * 2);
		s_forja_funde_what.resize(most + 256);
	}
	bool drawn = false, numbered = false;
	const auto next = [&]() { // each preparation and each piece with a number of its own, as when all were draws: the texture cache goes by it
		if (numbered)
			s_n++;
		numbered = true;
	};
	ForjaFundeGathered g;
	while (g.from < total)
	{
		const u32 at0 = g.at, from0 = g.from;
		const bool known = (at0 | from0) == 0 && g_forja_gs_run_brief.load(std::memory_order_relaxed) != 0 && ForjaFundeKnownPairs(total, first, fog, g); // 592
		if (!known)
			ForjaFundeGather(vb.buff, ib.buff, total, first, fog, g);
		if (g.pairs == 0 && !drawn)
			return false;
		// Both preparations: with the kept draws' configurations and the front's traces, or else the whole way with each slot's own vertices.
		int why = g.npieces == 0 ? 2 : 0;
		const bool whole = at0 == 0 && from0 == 0 && g.at >= nsegs;
		bool light = ForjaFundeTraces();
		for (u32 s = 0; s < 2 && why == 0; s++)
		{
			next();
			if (light)
			{
				ForjaFundeBegin(s, true);
				pass(s, 0u, 0u);
				why = ForjaFundeEnd(s);
				if (why != 1)
					continue;
				light = false;
			}
			ForjaFundeBegin(s, false);
			pass(s, whole ? 0u : at0, whole ? nsegs : std::min(g.at + 1, nsegs));
			why = ForjaFundeEnd(s);
		}
		u32 kind = 0;
		bool each = false;
		if (why != 0)
			g_forja_funde_n[ForjaFundeNoCapture]++;
		else if ((why = ForjaFundeMake(first, kind, each, g.lone)) != 0)
		{
			g_forja_funde_n[ForjaFundeNoConf]++;
			g_forja_funde_why[why & 7]++;
			why = 2;
		}
		if (why == 0 && kind != Funde::Opaque && !each)
			why = 2;
		bool pairs = known; // all of them are
		for (u32 k = 0; why == 0 && kind == Funde::Opaque && g.level && k < g.npieces; k++) // 589
		{
			// (595: the front saw two Z in nearly every piece, and then its vertices aren't read here.)
			const ForjaFunde::Piece& p = s_forja_funde_pieces[k];
			if ((!known && s_forja_funde_what[k] != ForjaFundeGathered::Both) || (p.seg_a != ForjaFunde::kNoSegment && ab.segs[p.seg_a].steep) ||
				!ForjaFundeStacks(vb.buff, ib.buff + p.index, p.nindex))
				continue;
			if (pairs)
				std::fill_n(s_forja_funde_what.data(), g.npieces, static_cast<u8>(ForjaFundeGathered::Both));
			pairs = false;
			s_forja_funde_what[k] = ForjaFundeGathered::Apart;
			why = each ? 0 : 2;
		}
		if (why != 0)
		{
			if (why == 2)
			{
				const u16 step = skip.key == pair_key ? static_cast<u16>(std::min(31, skip.step * 2 + 1)) : u16(1);
				skip = {pair_key, step, step};
			}
			if (!drawn)
			{
				s_n++;
				return false;
			}
			// Some of it is already there: the rest, piece by piece.
			for (u32 at = at0, from = from0; at < nsegs; at++)
			{
				if (from < start(at + 1))
				{
					next();
					piece(at, from);
					g_forja_funde_n[ForjaFundeLeft]++;
				}
				from = std::max(from, start(at + 1));
			}
			break;
		}
		u32 nparts = 1;
		if (pairs && kind == Funde::Opaque) [[likely]]
			s_forja_funde_parts[0] = {Funde::Opaque, 0, g.ni};
		else
			nparts = ForjaFundeSplit(g, kind == Funde::Opaque, pairs);
		g_forja_funde_n[ForjaFundeRuns]++;
		g_forja_funde_n[ForjaFundePairs] += g.pairs;
		g_forja_funde_n[ForjaFundeParts] += nparts;
		g_forja_funde_n[ForjaFundeLights] += light;
		g_forja_funde_n[ForjaFundeLeft] += g.npieces - g.pairs;
		ForjaFundeDraw(vb.buff, ib.buff, s_forja_funde_pieces.data(), g.npieces, s_forja_funde_parts.data(), nparts, g.nv, g.ni);
		if (skip.key == pair_key)
			skip.step = 0;
		drawn = true;
	}
	return drawn;
}

template <typename F>
void GSState::ForjaAbFlush(F&& draw_now)
{
	ForjaAbState& ab = m_forja_ab;
	const bool use_regs = g_forja_gs_ab_regs.load(std::memory_order_relaxed);
	if (!ab.has_b && ab.segs.size() == 1 && (m_forja_trace || (use_regs && ForjaAbAloneAsIs())))
	{
		// 573: a piece that waited for another that never came is a plain draw: its own buffers as they are (and the front's vertex trace
		// with them, ForjaNoteDraw), with the palette it had.
		const u64 t0 = g_forja_gs_rep_mode.load(std::memory_order_relaxed) > 0 ? __builtin_ia32_rdtsc() : 0;
		g_forja_ab_flushes++;
		g_forja_ab_replays++;
		g_forja_ab_replay_segs++;
		g_forja_ab_pass_n[ForjaAbPassAlone]++;
		ForjaAbClutHold();
		ForjaAbClutSlot(0);
		m_vertex->tail = m_vertex->next; // FlushPrimRestart sets both again
		draw_now();
		ForjaAbClutBack();
		ForjaAbReset();
		if (t0 != 0)
		{
			g_forja_rep_ticks[12] += __builtin_ia32_rdtsc() - t0;
			g_forja_rep_ticks[13]++;
		}
		return;
	}
	GSVertexBuff& vb = *m_vertex;
	GSIndexBuff& ib = *m_index;
	// (As in ForjaParesFlush: a draw that takes its indices apart would grow the buffers while the pieces' copy is in m_vertex.)
	while (m_max_vertex_count < ib.tail)
		GrowVertexBuffer();
	const GSVertexBuff vb_keep = vb;
	const GSIndexBuff ib_keep = ib;
	const GIFRegPRIM prim_keep = m_prev_env.PRIM;
	const u32 fogcol_keep = m_prev_env.FOGCOL.U32[0];
	const GSDrawingContext ctx_keep[2] = {m_prev_env.CTXT[0], m_prev_env.CTXT[1]};
	ForjaAbClutHold();
	g_forja_ab_flushes++;
	const u32 nsegs = static_cast<u32>(ab.segs.size());
	const u32 total = ib_keep.tail;
	const int mode = g_forja_gs_ab.load(std::memory_order_relaxed);
	const int rep_mode = g_forja_gs_rep_mode.load(std::memory_order_relaxed);
	const u64 rep_t0 = rep_mode > 0 ? __builtin_ia32_rdtsc() : 0;

	// One piece: its own vertex and index buffers (whatever Draw changes in place stays in the copy, as when each piece was its own
	// draw), then the usual drawing.
	auto run = [&](u32 slot, u32 ni) {
		ForjaAbSetSlot(slot);
		vb.buff = m_forja_ab_scratch.v;
		vb.buff_copy = m_forja_ab_scratch.vc;
		vb.head = vb.tail = vb.next = m_forja_ab_scratch_nv;
		ib.buff = m_forja_ab_scratch.i;
		ib.tail = ni;
		draw_now();
		vb = vb_keep;
		ib = ib_keep;
	};

	bool done = false;
	// 189: a pair of textures (with their PRIMs) that couldn't be joined isn't tried again for the next 15 runs: a failed try costs
	// two extra preparations on top of drawing the pieces (the 188's test: the heavy view lost more than it gained while most failed).
	// (190: the pair's result goes to the table ForjaAbJoinCut reads; a pair that failed isn't joined at all for its next 15 runs.)
	const u64 pair_key = ForjaAbPairKey(ab.tex[0], ab.tex[1]);
	std::atomic<u64>& sk = ForjaAbSkipSlot(pair_key);
	// 545, "A/B por pasadas": every piece of the first pass and then every piece of the second, in batches: a piece whose triangles are
	// already in the batch starts another, and a pair with different triangles goes as always.
	const auto by_passes = [&](bool after_capture) {
		if (nsegs < 2) // 551: a lone pair too, for its light to have the blend it has in a long run
			return false;
		const int f = ForjaAbFirstPass();
		if (f < 0)
			return false;
		const u32 first = static_cast<u32>(f);
		const auto start = [&](u32 k) { return k < nsegs ? ab.segs[k].start : total; };
		u32 draws = 0;
		if (after_capture)
			s_n++; // 547: the captured preparations marked the target with this number
		const auto draw = [&](u32 slot, u32 ni) {
			if (ni == 0)
				return;
			if (draws++ != 0)
				s_n++; // as when each was its own draw: the texture cache tells draws apart by it
			run(slot, ni);
		};
		const auto piece = [&](u32 k) {
			if (k < nsegs && start(k + 1) > start(k))
				draw(ab.segs[k].slot, ForjaAbCompact(vb_keep, ib_keep, total, -1, static_cast<int>(k), k, k + 1));
		};
		// The pieces of the batch by their first vertex (X, Y and Z).
		struct Seen
		{
			u32 batch, seg;
		};
		static Seen s_seen[1024] = {};
		static u32 s_batch = 0;
		static std::vector<u32> s_next;
		if (s_next.size() < nsegs)
			s_next.resize(nsegs + 256);
		u32 from = ab.segs[0].slot != first ? 1 : 0; // a second pass whose first went before the run
		if (from != 0)
			piece(0);
		const auto new_batch = [&]() {
			if (++s_batch == 0)
			{
				std::memset(s_seen, 0, sizeof(s_seen));
				s_batch = 1;
			}
		};
		const auto end_batch = [&](u32 to) {
			// 573: the whole run in one batch: the front has already traced each slot's part of it.
			const bool whole = from == 0 && to == nsegs;
			const auto traced = [&](u32 slot) { m_forja_trace = whole ? m_forja_ab_trace[slot] : nullptr; };
			if (to - from <= 2)
			{
				if (to > from)
				{
					traced(ab.segs[from].slot);
					piece(from);
					m_forja_trace = nullptr;
				}
				if (to == from + 2)
				{
					traced(ab.segs[from + 1].slot);
					// 551: a second pass alone right after its first (the same triangles, not flat) too, or its look would depend on its neighbours.
					m_forja_ab_no_overlap = g_forja_gs_ab_passes.load(std::memory_order_relaxed) != 2;
					piece(from + 1);
					m_forja_ab_no_overlap = false;
					m_forja_trace = nullptr;
				}
				return;
			}
			traced(first);
			draw(first, ForjaAbCompact(vb_keep, ib_keep, total, f, -1, from, to));
			// 547: over the final Z a pixel gets one second pass at most, as in a draw whose triangles don't overlap; a piece of one or
			// two triangles on its own says so, and its blend is then the exact one.
			m_forja_ab_no_overlap = g_forja_gs_ab_passes.load(std::memory_order_relaxed) != 2;
			traced(first ^ 1);
			draw(first ^ 1, ForjaAbCompact(vb_keep, ib_keep, total, f ^ 1, -1, from, to));
			m_forja_ab_no_overlap = false;
			m_forja_trace = nullptr;
		};
		new_batch();
		for (u32 k = from; k < nsegs; k += 2)
		{
			const u32 sa = start(k), n = start(k + 1) - sa;
			if (k + 1 < nsegs)
			{
				const u32 sb = start(k + 1);
				if (start(k + 2) - sb != n || (n != 0 && !ab.Known(k + 1, n) && !ForjaParesSameMesh(vb_keep.buff, ib_keep.buff + sa, ib_keep.buff + sb, n)))
				{
					g_forja_ab_pass_n[ForjaAbPassMesh]++;
					end_batch(k);
					piece(k);
					piece(k + 1);
					from = k + 2;
					new_batch();
					continue;
				}
			}
			if (n == 0)
				continue;
			// 547: a flat piece (one Z) can lie on another of the same Z: in order, as always.
			const u32 z0 = vb_keep.buff[ib_keep.buff[sa]].XYZ.Z;
			bool flat = true;
			for (u32 i = 1; i < n && flat; i++)
				flat = vb_keep.buff[ib_keep.buff[sa + i]].XYZ.Z == z0;
			if (flat)
			{
				g_forja_ab_pass_n[ForjaAbPassMesh]++;
				end_batch(k);
				piece(k);
				piece(k + 1);
				from = k + 2;
				new_batch();
				continue;
			}
			const u64 xyz = vb_keep.buff[ib_keep.buff[sa]].XYZ.U64;
			Seen& seen = s_seen[((xyz * 0x9E3779B97F4A7C15ull) >> 54) & 1023];
			for (u32 j = seen.batch == s_batch ? seen.seg : ~0u; j != ~0u; j = s_next[j])
			{
				if (start(j + 1) - start(j) == n && ForjaParesSameMesh(vb_keep.buff, ib_keep.buff + start(j), ib_keep.buff + sa, n))
				{
					g_forja_ab_pass_n[ForjaAbPassRepeated]++;
					end_batch(k);
					from = k;
					new_batch();
					break;
				}
			}
			s_next[k] = seen.batch == s_batch ? seen.seg : ~0u;
			seen = {s_batch, k};
		}
		if (from < nsegs)
			end_batch(nsegs);
		g_forja_ab_pass_n[ForjaAbPassRuns]++;
		g_forja_ab_pass_n[ForjaAbPassPieces] += nsegs;
		g_forja_ab_pass_n[ForjaAbPassDraws] += draws;
		s_forja_ab_went[(pair_key ^ (pair_key >> 29) ^ (pair_key >> 47)) & 1023] = {pair_key, 64}; // 573
		return true;
	};
	const bool passes_on = ab.has_b && g_forja_gs_ab_passes.load(std::memory_order_relaxed) > 0;
	ForjaAbPassEntry& pe = s_forja_ab_pass[(pair_key ^ (pair_key >> 29) ^ (pair_key >> 47)) & 255];
	bool one_first = false;
	// 1.15: two pieces that aren't the same triangles have nothing to win here: the two preparations that tell whether they can be one draw cost more
	// than drawing them (GTA San Andreas: 195 a frame).
	const bool apart = ab.other_mesh && nsegs == 2;
	if (ab.has_b && !apart && g_forja_gs_funde.load(std::memory_order_relaxed) != 0 && ForjaFundeCan()) // 579 in the app, "Material y luz en un dibujo"
	{
		// Two passes that blend alike with what is there can be one draw already, their triangles in order (the 185's way), with exactly the colours of
		// two: that one first (Shadow of the Colossus: 2 runs in 3). A pair that turns out not to be comes here from its next run on, and so do the
		// new ones with registers known not to (the 573's table).
		ForjaFunde::Blend blend;
		one_first = !ab.by_rule && mode >= 2 && nsegs >= 2 && ab.prim[0].ABE && ForjaFunde::Classify(ab.prim[0], ab.env[0], blend) && blend.ReadsTarget() &&
					!ForjaAbWasRefused(pair_key) && !(passes_on && pe.key == pair_key && pe.left > 0) && ForjaAbCanCapture();
		if (one_first && use_regs)
		{
			const u64 key = ForjaAbRegsKey();
			ForjaAbRegsEntry& known = s_forja_ab_regs[(key >> 40) & 1023];
			if (key != 0 && known.key == key && known.left > 0)
			{
				known.left--;
				one_first = false;
			}
		}
	}
	if (ab.has_b && !apart && !one_first && g_forja_gs_funde.load(std::memory_order_relaxed) != 0 && ForjaFundeCan())
	{
		done = ForjaFundeRun(
			vb_keep, ib_keep, total, pair_key,
			[&](u32 k, u32 from) { // what is left of a piece
				const u32 was = ab.segs[k].start;
				m_forja_ab.segs[k].start = from;
				const u32 ni = ForjaAbCompact(vb_keep, ib_keep, total, -1, static_cast<int>(k), k, k + 1);
				m_forja_ab.segs[k].start = was;
				if (ni > 0)
					run(ab.segs[k].slot, ni);
			},
			[&](u32 slot, u32 from, u32 to) {
				if (from == to) // with the packet's own buffers: nothing here reads them
				{
					ForjaAbSetSlot(slot);
					m_forja_trace = m_forja_ab_trace[slot];
					m_forja_trace_sure = true;
					if (!ForjaFundeLook())
						draw_now();
				}
				else
				{
					m_forja_trace = from == 0 && to == nsegs ? m_forja_ab_trace[slot] : nullptr;
					run(slot, ForjaAbCompact(vb_keep, ib_keep, total, static_cast<int>(slot), -1, from, to));
				}
				m_forja_trace = nullptr;
				m_forja_trace_sure = false;
			});
	}
	const auto close = [&]() {
		m_prev_env.PRIM = prim_keep;
		m_prev_env.FOGCOL.U32[0] = fogcol_keep;
		m_prev_env.CTXT[0] = ctx_keep[0];
		m_prev_env.CTXT[1] = ctx_keep[1];
		UpdateContext();
		ForjaAbClutBack();
		ForjaAbReset();
		if (rep_t0 != 0) // 340: a joined draw, whole
		{
			g_forja_rep_ticks[12] += __builtin_ia32_rdtsc() - rep_t0;
			g_forja_rep_ticks[13]++;
		}
	};
	if (done) [[likely]] // 592: drawn as pairs, and what follows is for the runs that were not
	{
		sk.store(pair_key & ~0xffull, std::memory_order_relaxed);
		close();
		return;
	}
	const bool passes = passes_on;
	bool tried_passes = false;
	if (apart)
		tried_passes = true;
	else if (ab.by_rule && !done) // 579: joined for its registers while the pair rests: its two configurations differ, that's known
	{
		tried_passes = true;
		done = passes && by_passes(false);
	}
	else if (passes && pe.key == pair_key && pe.left > 0)
	{
		pe.left--;
		tried_passes = true;
		done = by_passes(false);
	}
	ForjaAbUnionEntry& un = s_forja_ab_union[(pair_key ^ (pair_key >> 29) ^ (pair_key >> 47)) & 255];
	const u64 regs = passes && use_regs && !tried_passes && mode >= 2 && nsegs >= 2 ? ForjaAbRegsKey() : 0;
	ForjaAbRegsEntry& re = s_forja_ab_regs[(regs >> 40) & 1023];
	if (regs != 0 && re.key == regs && re.left > 0 && ForjaAbWasRefused(pair_key) && !(un.key == pair_key && un.wait == 0) && ForjaAbCanCapture()) // 573
	{
		re.left--;
		g_forja_ab_pass_n[ForjaAbPassKnown]++;
		tried_passes = true;
		done = by_passes(false);
	}
	ForjaAbWentEntry& went = s_forja_ab_went[(pair_key ^ (pair_key >> 29) ^ (pair_key >> 47)) & 1023];
	const auto rest = [&]() -> u32 { // 189's 15 runs, but for the pairs that go by passes (573)
		if (done || nsegs < 2)
			return 0;
		if (!passes || !use_regs || went.key != pair_key || went.left == 0)
			return 15;
		went.left--;
		return 0;
	};
	if (!done && !tried_passes && mode >= 2 && ab.has_b && nsegs >= 2 && ForjaAbCanCapture())
	{
		m_forja_ab_submit_why = 0;
		bool captured = true; // 573
		m_forja_ab_both_iip = ab.prim[0].IIP && ab.prim[1].IIP;
		// Both passes captured; ovr: with the union of the slots' texture alpha (188).
		auto capture_both = [&](bool ovr) {
			m_forja_ab_alpha_rec = true; // 340: always, each slot's own range (taken before the union replaces it)
			m_forja_ab_alpha_ovr = ovr;
			m_forja_ab_talpha_ok[0] = m_forja_ab_talpha_ok[1] = false;
			bool ok = true;
			for (u32 pass = 0; pass < 2 && ok; pass++)
			{
				m_forja_ab_alpha_pass = pass;
				const u32 ni = ForjaAbCompact(vb_keep, ib_keep, total, static_cast<int>(pass), -1);
				if (ni == 0) // 1.15: a slot with no triangles has no draw to capture, and the look it left halfway counted as a lost one
				{
					ok = false;
					break;
				}
				ForjaAbCaptureBegin(pass);
				run(pass, ni);
				ok = ForjaAbCaptureEnd(pass);
			}
			m_forja_ab_alpha_rec = m_forja_ab_alpha_ovr = false;
			return ok;
		};
		// 340, "Dibujo repetido" with its short way on: nearly every pair of Shadow the Hedgehog needs the second try, four preparations a
		// joined draw. The union of the last time goes first; each slot's own range is noted all the same, and only if their union is
		// that one is it the second try's result. If it is another, those two preparations were the first try, and the second follows.
		const bool remember = rep_mode >= 2 && !g_forja_rep_off && (rep_mode == 2 || g_forja_gs_rep_side.load(std::memory_order_relaxed) != 0);
		if (remember && un.key == pair_key && un.wait == 0)
		{
			const int(&t)[2][2] = m_forja_ab_talpha;
			m_forja_ab_ovr[0] = un.range[0];
			m_forja_ab_ovr[1] = un.range[1];
			bool ready = capture_both(true) && m_forja_ab_talpha_ok[0] && m_forja_ab_talpha_ok[1];
			const int lo = std::min(t[0][0], t[1][0]), hi = std::max(t[0][1], t[1][1]);
			const bool same = lo == un.range[0] && hi == un.range[1];
			if (ready && !same)
			{
				m_forja_ab_ovr[0] = un.range[0] = lo;
				m_forja_ab_ovr[1] = un.range[1] = hi;
				ready = capture_both(true);
			}
			done = ready && ForjaAbSubmit(ab.segs.data(), nsegs, total);
			g_forja_rep_n[ForjaGsRepeat::AbRemembered] += done && same;
			if (!done)
			{
				un.wait = 32;
				g_forja_rep_n[ForjaGsRepeat::AbForgotten]++;
			}
		}
		if (done)
			; // as remembered
		else if (!capture_both(false))
		{
			g_forja_ab_capture_fail++;
			captured = false;
			ForjaAbNoteRefused(pair_key, true); // 573
		}
		else if (ForjaAbSubmit(ab.segs.data(), nsegs, total))
			done = true;
		else
		{
			// 188: the configurations differed. When the two textures' alpha ranges differ, prepare both again with their union.
			const int(&t)[2][2] = m_forja_ab_talpha;
			if (m_forja_ab_submit_why == 3 && m_forja_ab_talpha_ok[0] && m_forja_ab_talpha_ok[1] && (t[0][0] != t[1][0] || t[0][1] != t[1][1]))
			{
				m_forja_ab_ovr[0] = std::min(t[0][0], t[1][0]);
				m_forja_ab_ovr[1] = std::max(t[0][1], t[1][1]);
				g_forja_ab_alpha_retries++;
				captured = capture_both(true);
				if (captured && ForjaAbSubmit(ab.segs.data(), nsegs, total))
				{
					done = true;
					g_forja_ab_alpha_retry_ok++;
					if (un.key != pair_key) // 340
					{
						un.key = pair_key;
						un.wait = 0;
					}
					else if (un.wait > 0)
						un.wait--;
					un.range[0] = m_forja_ab_ovr[0];
					un.range[1] = m_forja_ab_ovr[1];
				}
			}
			if (!done)
				g_forja_ab_mismatch++;
		}
		if (done)
		{
			g_forja_ab_one_draws++;
			g_forja_ab_one_segs += nsegs;
			s_forja_ab_one[(pair_key ^ (pair_key >> 29) ^ (pair_key >> 47)) & 255] = pair_key; // 579
		}
		if (regs != 0 && done) // 573
		{
			g_forja_ab_pass_n[ForjaAbPassWrong] += re.key == regs && re.top != 0;
			ForjaAbNoteRefused(pair_key, false);
			re = {regs, 0, 0, 0, 1};
		}
		else if (regs != 0 && captured && m_forja_ab_submit_why == 3) // refused for their configurations, not for a capture or a mesh
		{
			ForjaAbNoteRefused(pair_key, true);
			if (re.key != regs)
				re = {regs, 0, 0, 0, 0};
			re.fails = static_cast<u16>(std::min<u32>(re.fails + 1u, 1000));
			if (re.fails >= (re.joined ? 32 : 3))
			{
				re.top = static_cast<u16>(re.top ? std::min<u32>(re.top * 2u + 1u, 4095) : 255);
				re.left = re.top;
				g_forja_ab_pass_n[ForjaAbPassLearned]++;
			}
		}
		if (one_first && !done)
			ForjaAbNoteRefused(pair_key, true); // 579
		if (!done && passes) // 545
		{
			done = by_passes(true);
			if (done)
				pe = {pair_key, 255};
		}
		sk.store((pair_key & ~0xffull) | rest(), std::memory_order_relaxed); // 189
	}
	else if (done || (tried_passes && !ab.by_rule && !apart)) // (579: at rest, whoever joins counts its runs)
		sk.store((pair_key & ~0xffull) | rest(), std::memory_order_relaxed);
	if (!done)
	{
		for (u32 k = 0; k < nsegs; k++)
		{
			const u32 ni = ForjaAbCompact(vb_keep, ib_keep, total, -1, static_cast<int>(k), k, k + 1);
			if (ni > 0)
				run(ab.segs[k].slot, ni);
		}
		g_forja_ab_replays++;
		g_forja_ab_replay_segs += nsegs;
		// 579: a pair at rest that went by its registers and couldn't be drawn in one: its cuts count as rests, as when each one was asked for and
		// refused. Without it they were 15 whole runs piece by piece: Shadow of the Colossus went from 2,528 draws in 8 refreshes to 3,883.
		if (const u64 entry = sk.load(std::memory_order_relaxed); ab.by_rule && ((entry ^ pair_key) & ~0xffull) == 0)
			sk.store(entry - std::min<u64>(entry & 0xff, nsegs - 1), std::memory_order_relaxed);
		if (ab.by_rule && nsegs > 16 && s_forja_ab_one[(pair_key ^ (pair_key >> 29) ^ (pair_key >> 47)) & 255] == pair_key)
			ForjaAbNoFuseSlot(pair_key).store((pair_key & ~0xfffull) | 1023, std::memory_order_relaxed);
	}

	close();
}

// 333 in the app (test version), "Pares juntos" ([Forja] GSParesJuntos; pcsx2/ForjaGsPares.h).
// Dragon Ball Z Budokai Tenkaichi 4's fights (the 325 and 326's registers): ~36,000 of its ~41,000 draws a second are a fighter's
// pieces (~19 indices each) sent twice, A1 B1 A2 B2 ...: A opaque with context 0 and its own T4 palette, B the same mesh with context 1,
// a T8 palette and a blend that subtracts. Each one loads its palette over the other's, so each was a draw of its own.
// The run goes on through those loads and FlushPrim draws every A and then every B. The picture is the same: A is opaque, tests Z with
// "greater or equal" and writes it, and B has A's mesh, so a pixel ends with its nearest A minus that A's own B whatever the order (a B
// farther than the final Z fails its test, as it was painted over before). The one case that differs is two pieces of a run on a pixel at
// exactly the same Z (both B would pass): a mesh sent twice ends the run (Repeated); meshes that only touch along an edge don't cover the
// same pixels.
// (The 312's try joined the B only, each A was still a draw, and paid a hash of every vertex for it. Here a B's vertices are compared
// with its A's straight in the buffer, once.)

std::atomic<int> g_forja_gs_pares{0};
std::atomic<int> g_forja_gs_pares_side{0};
FORJA_BACK_S u64 g_forja_pares_n[ForjaPares::Count] = {};
bool g_forja_pares_off = false;
struct ForjaAbSkipEntry // (183's own table is of atomics now, 335 in the app; this one is only the GS thread's)
{
	u64 key;
	u8 skip;
};
static ForjaAbSkipEntry s_forja_pares_skip[64] = {};
FORJA_FRONT_S static u32 s_forja_pares_run = 0, s_forja_pares_examples = 0;
static constexpr u64 kForjaNoCld = (1ull << 61) - 1; // TEX0 without its CLD bits

static ForjaAbSkipEntry& ForjaParesSkipSlot(u64 key)
{
	return s_forja_pares_skip[(key ^ (key >> 29) ^ (key >> 47)) & 63];
}

// A pass whose result doesn't depend on what was there, but for its Z test, and that leaves its own Z.
static bool ForjaParesIsFirst(const GIFRegPRIM& prim, const GSDrawingContext& c)
{
	return prim.TME && !prim.AA1 && (!prim.ABE || c.ALPHA.IsOpaque()) && c.TEST.ZTE && c.TEST.ZTST == ZTST_GEQUAL && !c.TEST.ATE &&
		   !c.TEST.DATE && !c.ZBUF.ZMSK && (c.TEX0.PSM == PSMT4 || c.TEX0.PSM == PSMT8) && c.TEX0.CSM == 0 && c.TEX1.MXL == 0 &&
		   c.TEX1.IsMinLinear() == c.TEX1.IsMagLinear() && GSUtil::GetPrimClass(prim.PRIM) == GS_PRIM_CLASS::GS_TRIANGLE_CLASS;
}

// A second pass over it, by its context's registers: the same target, depth buffer, scissor, offset and test, and nothing written that A
// didn't write first.
static bool ForjaParesIsSecond(const GSDrawingContext& a, const GSDrawingContext& b)
{
	constexpr u32 kFrame = 0x3F3F01FF; // FBP, FBW, PSM
	return ((a.FRAME.U32[0] ^ b.FRAME.U32[0]) & kFrame) == 0 && (a.FRAME.FBMSK & ~b.FRAME.FBMSK) == 0 && a.ZBUF.U64 == b.ZBUF.U64 &&
		   a.SCISSOR.U64 == b.SCISSOR.U64 && a.XYOFFSET.U64 == b.XYOFFSET.U64 && a.TEST.U64 == b.TEST.U64 && b.TEX1.MXL == 0 &&
		   b.TEX1.IsMinLinear() == b.TEX1.IsMagLinear();
}

// A texture, or its palette, in the pages the draw writes (colour or Z): A2 could need what A1 or B1 drew. Kept per texture and target.
static bool ForjaParesIsRegion(const GIFRegCLAMP& clamp)
{
	return clamp.WMS >= CLAMP_REGION_CLAMP || clamp.WMT >= CLAMP_REGION_CLAMP; // its texels can be anywhere, whatever TW and TH say
}

// (tex0: with whether it is a region in CLD's place, which is 0 here.)
static __attribute__((noinline, cold)) bool ForjaParesOverlaps(const GSDrawingContext& c, u64 tex0)
{
	const bool region = ((tex0 >> 61) & 1) != 0;
	GIFRegTEX0 T;
	T.U64 = tex0;
	const GSVector4i drawn(static_cast<int>(c.SCISSOR.SCAX0), static_cast<int>(c.SCISSOR.SCAY0),
		static_cast<int>(c.SCISSOR.SCAX1) + 1, static_cast<int>(c.SCISSOR.SCAY1) + 1);
	const GSVector4i tex_rect(0, 0, 1 << (region ? 10u : std::min<u32>(T.TW, 10)), 1 << (region ? 10u : std::min<u32>(T.TH, 10)));
	const GSVector4i pal_rect(0, 0, 16, 16);
	const u32 fbw = std::max<u32>(c.FRAME.FBW, 1);
	bool reads = drawn.rempty();
	for (int k = 0; k < 2 && !reads; k++)
	{
		const u32 bp = k ? c.ZBUF.Block() : c.FRAME.Block();
		const u32 psm = k ? c.ZBUF.PSM : c.FRAME.PSM;
		reads = GSLocalMemory::HasOverlap(T.TBP0, std::max<u32>(T.TBW, 1), T.PSM, tex_rect, bp, fbw, psm, drawn) ||
				GSLocalMemory::HasOverlap(T.CBP, 1, PSMCT32, pal_rect, bp, fbw, psm, drawn);
	}
	return reads;
}

static bool ForjaParesReadsTarget(const GSDrawingContext& c, u64 tex0, const GIFRegCLAMP& clamp)
{
	tex0 |= static_cast<u64>(ForjaParesIsRegion(clamp)) << 61;
	struct Entry
	{
		u64 tex, target, scissor;
		bool valid, reads;
	};
	static Entry s_seen[64] = {};
	const u64 target = static_cast<u64>(c.FRAME.U32[0]) | (static_cast<u64>(c.ZBUF.U32[0]) << 32);
	Entry& e = s_seen[(tex0 ^ (tex0 >> 14) ^ (tex0 >> 37) ^ (tex0 >> 45) ^ target) & 63];
	if (e.valid && e.tex == tex0 && e.target == target && e.scissor == c.SCISSOR.U64)
		return e.reads;
	const bool reads = ForjaParesOverlaps(c, tex0);
	e = {tex0, target, c.SCISSOR.U64, true, reads};
	return reads;
}

// 592 in the app: a run's two textures at once, on the thread that draws it (the table above is the front's, and with "GS en dos hilos" both wrote
// it). A frame of Battlefield 2 has 330 pairs, and with 64 places for their 660 textures nearly each run worked it out again: 1,200 cycles.
static __fi bool ForjaAbReadsTarget(const GSDrawingContext& c, const u64 (&tex)[2], const GSDrawingContext (&env)[2])
{
	struct alignas(32) Entry
	{
		u64 tex[2], target, scissor; // the scissor's spare bits: 62, the answer; 63, there is one
	};
	static Entry s_seen[512][2] = {}; // (two to a place: one in four had to share)
	constexpr u64 kScissor = 0x07ff07ff07ff07ffull, kReads = 1ull << 62, kKnown = 1ull << 63;
	const u64 a = tex[0] | (static_cast<u64>(ForjaParesIsRegion(env[0].CLAMP)) << 61), b = tex[1] | (static_cast<u64>(ForjaParesIsRegion(env[1].CLAMP)) << 61);
	const u64 target = static_cast<u64>(c.FRAME.U32[0]) | (static_cast<u64>(c.ZBUF.U32[0]) << 32), scissor = (c.SCISSOR.U64 & kScissor) | kKnown;
	const u64 h = (a ^ (b << 7 | b >> 57) ^ target) * 0x9e3779b97f4a7c15ull;
	Entry* const at = s_seen[h >> 55];
	const auto is = [&](const Entry& e) {
		return ((e.tex[0] ^ a) | (e.tex[1] ^ b) | (e.target ^ target) | ((e.scissor ^ scissor) & ~kReads)) == 0;
	};
	if (is(at[0])) [[likely]]
		return (at[0].scissor & kReads) != 0;
	if (is(at[1]))
		return (at[1].scissor & kReads) != 0;
	at[1] = at[0];
	at[0] = {{a, b}, target, scissor | (ForjaParesOverlaps(c, a) || ForjaParesOverlaps(c, b) ? kReads : 0)};
	return (at[0].scissor & kReads) != 0;
}

// Two pieces of the vertex buffer with the same triangles: the same indices counted from their first, and X, Y and Z the same in every
// vertex (the texture's coordinates and the colour are each pass's own).
static bool ForjaParesSameMesh(const GSVertex* RESTRICT v, const u16* RESTRICT a, const u16* RESTRICT b, u32 n)
{
	const u32 a0 = a[0], b0 = b[0], a1 = a[n - 1];
	if (a1 < a0)
		return false;
	const u16 delta = static_cast<u16>(b0 - a0);
	u16 diff = 0;
	for (u32 j = 0; j < n; j++)
		diff |= static_cast<u16>(static_cast<u16>(b[j] - a[j]) ^ delta);
	if (diff != 0)
		return false;
	const GSVertex* RESTRICT va = v + a0;
	const GSVertex* RESTRICT vb = v + b0;
	const u32 nv = a1 - a0 + 1;
	u32 j = 0;
	for (; j + 2 <= nv; j += 2) // 579 in the app: a line of each (they come from the other thread's cache, and what follows a piece is the next one)
	{
		__builtin_prefetch(va + j + 10);
		__builtin_prefetch(vb + j + 10);
		if (((va[j].XYZ.U64 ^ vb[j].XYZ.U64) | (va[j + 1].XYZ.U64 ^ vb[j + 1].XYZ.U64)) != 0)
			return false;
	}
	return j == nv || va[j].XYZ.U64 == vb[j].XYZ.U64;
}

void GSState::ForjaParesReset()
{
	ForjaParesState& ps = m_forja_pares;
	ps.used = ps.expect = ps.has_b = ps.bad = ps.timed = false;
	ps.slot = ps.nseg = ps.good = ps.full = 0;
	ps.why = ForjaPares::CutRegister;
	ps.ticks = 0;
}

// The pair's mesh already in the run (only its 32 last pairs are looked at).
bool GSState::ForjaParesIsRepeated(u32 pair, u32 begin, u32 count) const
{
	const ForjaParesState& ps = m_forja_pares;
	const u16* ib = m_index->buff;
	const u64 first = m_vertex->buff[ib[begin]].XYZ.U64;
	for (u32 k = pair, left = 32; k-- > 0 && left-- > 0;)
	{
		if (ps.first[k] == first && ps.start[k * 2 + 1] - ps.start[k * 2] == count &&
			ForjaParesSameMesh(m_vertex->buff, ib + ps.start[k * 2], ib + begin, count))
			return true;
	}
	return false;
}

// The run's last pair, its B complete (it ends at index `end`): true when it can go with the others.
bool GSState::ForjaParesCheckPair(u32 end)
{
	ForjaParesState& ps = m_forja_pares;
	const u32 k = ps.good;
	const u32 sa = ps.start[k * 2], sb = ps.start[k * 2 + 1];
	const u32 n = sb - sa;
	const u16* ib = m_index->buff;
	if (end - sb != n || (n != 0 && !ForjaParesSameMesh(m_vertex->buff, ib + sa, ib + sb, n)))
	{
		g_forja_pares_n[ForjaPares::MeshDiff]++;
		ps.bad = true;
		return false;
	}
	if (n != 0 && ForjaParesIsRepeated(k, sa, n))
	{
		g_forja_pares_n[ForjaPares::Repeated]++;
		ps.bad = true;
		return false;
	}
	ps.first[k] = n != 0 ? m_vertex->buff[ib[sa]].XYZ.U64 : ~0ull; // (a pair with nothing on screen: no index)
	ps.good++;
	ps.full += n != 0 ? 1 : 0;
	return true;
}

// The palettes both kinds of pass use, as ForjaParesIsFirst asks of A.
static bool ForjaParesIsPalette(const GIFRegTEX0& TEX0)
{
	return TEX0.CSM == 0 && (TEX0.PSM == PSMT4 || TEX0.PSM == PSMT8);
}

// A palette load while a draw waits (ApplyTEX0, before the flush): true to go on instead of flushing.
bool GSState::ForjaParesCut(int i, const GIFRegTEX0& TEX0)
{
	ForjaParesState& ps = m_forja_pares;
	const u32 next = static_cast<u32>(i);
	if (ps.used)
	{
		const u64 t0 = ps.timed ? __builtin_ia32_rdtsc() : 0;
		GIFRegTEX0 stored = TEX0;
		stored.CPSM &= 0xa; // as ApplyTEX0 stores it
		const u64 t = stored.U64 & kForjaNoCld;
		const u32 other = ps.slot ^ 1;
		ps.why = ForjaPares::CutRegister;
		// (IsInvalid: a draw wrote over the palette's memory; PCSX2 flushes then whatever the draw.)
		bool ok = !ps.expect && next == ps.ctx[other] && m_prev_env.PRIM.CTXT == ps.ctx[ps.slot] && !(m_mem.m_clut.IsInvalid() & 2);
		if (!ps.expect && next == ps.ctx[ps.slot]) // the same pass again (an A without its B): another texture or palette
		{
			g_forja_pares_n[ps.slot ? ForjaPares::PalB : ForjaPares::TexA]++;
			ps.why = ForjaPares::CutPalette;
		}
		if (other == 1)
		{
			// A pair by the same rule as out of a run (below), or the two sides of the A/B would count differently.
			if (!ps.expect && next == ps.ctx[1] && m_index->tail > ps.start[ps.nseg - 1] && ForjaParesIsPalette(TEX0) &&
				ForjaParesIsSecond(m_prev_env.CTXT[ps.ctx[0]], m_env.CTXT[i]))
				g_forja_pares_n[ForjaPares::Pairs]++;
		}
		else if (ok && !ForjaParesCheckPair(m_index->tail))
		{
			ps.why = ForjaPares::CutMesh;
			ok = false;
		}
		if (ok && ps.tex[other] != t)
		{
			g_forja_pares_n[other ? ForjaPares::PalB : ForjaPares::TexA]++;
			ps.why = ForjaPares::CutPalette;
			ok = false;
		}
		// Far from the 16 bits of an index, and from making the vertex buffer grow.
		if (ok && (ps.nseg >= ForjaParesState::kMaxSegs || m_vertex->tail >= 8000))
		{
			ps.why = ForjaPares::CutLimit;
			ok = false;
		}
		if (ok)
		{
			ps.expect = true;
			ps.expect_slot = other;
			ps.expect_ctx = next;
			ps.expect_tex = t;
		}
		if (t0)
			ps.ticks += __builtin_ia32_rdtsc() - t0;
		return ok;
	}

	int mode = g_forja_gs_pares.load(std::memory_order_relaxed);
	if (mode == 0) [[likely]]
		return false;
	if (g_forja_pares_off || (mode >= 3 && g_forja_gs_pares_side.load(std::memory_order_relaxed) == 0))
		mode = -1; // only counts the pairs
	const u32 a = m_prev_env.PRIM.CTXT;
	const GSDrawingContext& pc = m_prev_env.CTXT[a];
	if (m_forja_ab.used || next == a || m_index->tail == 0 || (m_index->tail % 3) != 0 || !ForjaParesIsPalette(TEX0) ||
		!ForjaParesIsFirst(m_prev_env.PRIM, pc))
		return false;
	const GSDrawingContext& nc = m_env.CTXT[i];
	if (!ForjaParesIsSecond(pc, nc))
	{
		g_forja_pares_n[ForjaPares::NoRule]++;
		return false;
	}
	g_forja_pares_n[ForjaPares::Pairs]++;
	if (mode < 0 || GSConfig.UserHacks_DrawBuffering || m_used_buffers_idx != 1 ||
		GSConfig.UserHacks_GPUTargetCLUTMode != GSGPUTargetCLUTMode::Disabled)
		return false;
	// The run keeps the pending draw's palette and uses it for every A: it must be the one A's TEX0 loads (a game can load another and
	// draw with it), and the memory it came from the same since.
	if (m_forja_pares_written || !m_mem.m_clut.ForjaHolds(pc.TEX0))
	{
		g_forja_pares_n[ForjaPares::NoMemory]++;
		return false;
	}
	const bool timed = (++s_forja_pares_run & 7) == 0;
	const u64 t0 = timed ? __builtin_ia32_rdtsc() : 0;
	GIFRegTEX0 stored = TEX0;
	stored.CPSM &= 0xa;
	const u64 ta = pc.TEX0.U64 & kForjaNoCld, tb = stored.U64 & kForjaNoCld;
	const u64 key = ForjaAbPairKey(ta, tb);
	ForjaAbSkipEntry& sk = ForjaParesSkipSlot(key);
	if (sk.key == key && sk.skip > 0)
	{
		sk.skip--;
		g_forja_pares_n[ForjaPares::NoSkipped]++;
		return false;
	}
	if (ForjaParesReadsTarget(pc, ta, pc.CLAMP) || ForjaParesReadsTarget(pc, tb, nc.CLAMP))
	{
		g_forja_pares_n[ForjaPares::NoOverlap]++;
		return false;
	}
	if (!m_forja_ab_clut)
		m_forja_ab_clut = static_cast<GSClut::ForjaSaved*>(_aligned_malloc(sizeof(GSClut::ForjaSaved) * 3, 32));
	if (!m_forja_ab_clut)
		return false;
	ForjaParesReset();
	ps.used = true;
	ps.mode = mode >= 3 ? 2 : mode;
	ps.timed = timed;
	ps.ctx[0] = a;
	ps.ctx[1] = next;
	ps.tex[0] = ta;
	ps.tex[1] = tb;
	ps.prim[0] = m_prev_env.PRIM;
	ps.env[0] = pc;
	m_mem.m_clut.ForjaSave(m_forja_ab_clut[0]); // the pending draw's palette, before the load overwrites it
	ps.clut_ok[0] = true;
	ps.clut_ok[1] = false;
	ps.start[0] = 0;
	ps.nseg = 1;
	ps.expect = true;
	ps.expect_slot = 1;
	ps.expect_ctx = next;
	ps.expect_tex = tb;
	if (t0)
		ps.ticks = __builtin_ia32_rdtsc() - t0;
	return true;
}

// Right after the palette load that ForjaParesCut let through: B's palette, kept the first time.
void GSState::ForjaParesAfterClutWrite()
{
	ForjaParesState& ps = m_forja_pares;
	m_forja_pares_written = false;
	if (ps.expect && !ps.clut_ok[ps.expect_slot])
	{
		m_mem.m_clut.ForjaSave(m_forja_ab_clut[ps.expect_slot]);
		ps.clut_ok[ps.expect_slot] = true;
	}
}

// CheckFlushes, the first vertex after that load: true when the run goes on with the other pass (no flush). If not, the run is drawn and
// what comes starts a draw of its own.
bool GSState::ForjaParesSwitch()
{
	ForjaParesState& ps = m_forja_pares;
	const u64 t0 = ps.timed ? __builtin_ia32_rdtsc() : 0;
	ps.expect = false;
	const u32 ctx = m_env.PRIM.CTXT;
	const u32 s = ps.expect_slot;
	const GSDrawingContext& nc = m_env.CTXT[ctx];
	// The registers both contexts share, against the pending draw's (their dirty bits could have been cleared by a check in which the
	// pass didn't use them): SCANMSK, TEXA, FOGCOL, DIMX, DTHE, COLCLAMP and PABE, one after the other.
	static_assert(offsetof(GSDrawingEnvironment, PABE) - offsetof(GSDrawingEnvironment, SCANMSK) == 6 * sizeof(u64));
	bool ok = m_index->tail > 0 && ctx == ps.expect_ctx && (nc.TEX0.U64 & kForjaNoCld) == ps.expect_tex && ps.clut_ok[s] &&
			  std::memcmp(&m_env.SCANMSK, &m_prev_env.SCANMSK, 7 * sizeof(u64)) == 0;
	if (ok && s == 1 && !ps.has_b)
	{
		const GIFRegPRIM& p = m_env.PRIM;
		ok = p.TME && p.ABE && !p.AA1 && GSUtil::GetPrimClass(p.PRIM) == GS_PRIM_CLASS::GS_TRIANGLE_CLASS && ForjaParesIsSecond(ps.env[0], nc) &&
			 !(ForjaParesIsRegion(nc.CLAMP) && ForjaParesReadsTarget(ps.env[0], ps.tex[1], nc.CLAMP)); // (CLAMP can come after the palette)
		if (ok)
		{
			ps.env[1] = nc;
			ps.prim[1] = p;
			ps.has_b = true;
		}
		else
		{
			g_forja_pares_n[ForjaPares::NoRule]++;
			if (s_forja_pares_examples < 4)
			{
				s_forja_pares_examples++;
				const GSDrawingContext& ac = ps.env[0];
				ProbeLog("GS pares refused (333): PRIM %03x after %03x; FRAME %llx/%llx ZBUF %llx/%llx SCISSOR %llx/%llx XYOFFSET %llx/%llx "
						 "TEST %llx/%llx ALPHA %llx/%llx TEX1 %llx/%llx\n",
					p.U32[0] & PRIM_REG_MASK, ps.prim[0].U32[0] & PRIM_REG_MASK, static_cast<unsigned long long>(nc.FRAME.U64),
					static_cast<unsigned long long>(ac.FRAME.U64), static_cast<unsigned long long>(nc.ZBUF.U64),
					static_cast<unsigned long long>(ac.ZBUF.U64), static_cast<unsigned long long>(nc.SCISSOR.U64),
					static_cast<unsigned long long>(ac.SCISSOR.U64), static_cast<unsigned long long>(nc.XYOFFSET.U64),
					static_cast<unsigned long long>(ac.XYOFFSET.U64), static_cast<unsigned long long>(nc.TEST.U64),
					static_cast<unsigned long long>(ac.TEST.U64), static_cast<unsigned long long>(nc.ALPHA.U64),
					static_cast<unsigned long long>(ac.ALPHA.U64), static_cast<unsigned long long>(nc.TEX1.U64),
					static_cast<unsigned long long>(ac.TEX1.U64));
			}
		}
	}
	else if (ok)
	{
		// Strips, fans and lists of triangles are the same here (TestDrawChanged): the indices are already triangles.
		ok = ((m_env.PRIM.U32[0] ^ ps.prim[s].U32[0]) & (PRIM_REG_MASK & ~7u)) == 0 &&
			 GSUtil::GetPrimClass(m_env.PRIM.PRIM) == GS_PRIM_CLASS::GS_TRIANGLE_CLASS && ForjaAbSameSlot(ps.env[s], nc);
	}
	if (!ok)
	{
		ps.why = ForjaPares::CutRegister;
		if (t0)
			ps.ticks += __builtin_ia32_rdtsc() - t0;
		Flush(GSFlushReason::CLUTCHANGE); // the reason it would have had at the palette load
		return false;
	}
	ps.start[ps.nseg++] = m_index->tail;
	ps.slot = s;
	// The pending draw's environment follows the pass, as when a draw starts (VertexKick): the dirty checks then watch this context.
	std::memcpy(&m_prev_env, &m_env, 88);
	std::memcpy(&m_prev_env.CTXT[ctx], &m_env.CTXT[ctx], 96);
	std::memcpy(&m_prev_env.CTXT[ctx].offset, &m_env.CTXT[ctx].offset, sizeof(m_env.CTXT[ctx].offset));
	std::memcpy(&m_prev_env.CTXT[ctx].scissor, &m_env.CTXT[ctx].scissor, sizeof(m_env.CTXT[ctx].scissor));
	m_dirty_gs_regs = 0;
	m_backed_up_ctx = ctx;
	if (t0)
		ps.ticks += __builtin_ia32_rdtsc() - t0;
	return true;
}

// Copies `count` pieces of one pass (from piece `first`, every other one) into the scratch buffers, one after the other: each piece's
// vertices are together in the buffer (its PRIM started it), from its first index to its last. whole: every vertex, whatever the indices.
// False, with nothing to draw from it, when an index falls outside its piece.
bool GSState::ForjaParesCompact(const GSVertexBuff& vb, const GSIndexBuff& ib, u32 first, u32 count, bool whole, u32* nv, u32* ni)
{
	const ForjaParesState& ps = m_forja_pares;
	const u32 have = std::max(vb.tail, vb.next);
	u32 vertices = 0, indices = 0;
	for (u32 k = first, c = 0; c < count; c++, k += 2)
	{
		const u32 begin = ps.start[k], end = ps.start[k + 1];
		if (begin >= end)
			continue;
		const u32 lo = whole ? 0 : ib.buff[begin], hi = whole ? have - 1 : ib.buff[end - 1];
		if (hi < lo || hi >= have)
			return false;
		vertices += hi - lo + 1;
		indices += end - begin;
	}
	if (vertices > 0xffff)
		return false;
	ForjaAbScratch& sc = m_forja_ab_scratch;
	// (Draw can take the vertices apart into the copy, one an index: HandleFlatShadedVertices, RewriteVerticesIfLargeST.)
	sc.Reserve(std::max(vertices * 2, indices) + 64, indices * 2 + 64, 0);
	u32 v = 0, n = 0;
	bool inside = true;
	for (u32 k = first, c = 0; c < count; c++, k += 2)
	{
		const u32 begin = ps.start[k], end = ps.start[k + 1];
		if (begin >= end)
			continue;
		const u32 lo = whole ? 0 : ib.buff[begin], hi = whole ? have - 1 : ib.buff[end - 1];
		std::memcpy(sc.v + v, vb.buff + lo, sizeof(GSVertex) * (hi - lo + 1));
		const u16* RESTRICT src = ib.buff + begin;
		u16* RESTRICT dst = sc.i + n;
		const u16 from = static_cast<u16>(lo), to = static_cast<u16>(v), span = static_cast<u16>(hi - lo);
		const u32 len = end - begin;
		u16 out = 0;
		for (u32 j = 0; j < len; j++)
		{
			const u16 r = static_cast<u16>(src[j] - from);
			out |= static_cast<u16>(r > span ? 1 : 0);
			dst[j] = static_cast<u16>(r + to);
		}
		inside &= out == 0;
		v += hi - lo + 1;
		n += len;
	}
	*nv = v;
	*ni = n;
	return inside;
}

template <typename F>
void GSState::ForjaParesFlush(F&& draw_now)
{
	using namespace ForjaPares;
	ForjaParesState& ps = m_forja_pares;
	u64 t0 = ps.timed ? __builtin_ia32_rdtsc() : 0;
	GSVertexBuff& vb = *m_vertex;
	GSIndexBuff& ib = *m_index;
	const u32 total = ib.tail;
	// Those two make the buffers grow first when m_max_vertex_count is less than the indices, and GrowVertexBuffer frees whatever is in
	// m_vertex: here, with its own buffers in it, never later with the scratch ones.
	while (m_max_vertex_count < total)
		GrowVertexBuffer();
	ps.start[ps.nseg] = total;
	if (m_state_flush_reason == GSFlushReason::GSTRANSFER)
		ps.why = CutUpload;
	// The last pair, when nothing has looked at it yet (the run ended with its B drawn).
	if (!ps.bad && (ps.nseg & 1) == 0 && ps.good * 2 < ps.nseg && !ForjaParesCheckPair(total) && ps.why != CutUpload)
		ps.why = CutMesh;
	// Or an A still without its B: with the other A (its B comes later, over it, as always).
	const bool last_a = !ps.bad && (ps.nseg & 1) != 0 && total > ps.start[ps.nseg - 1] &&
						!ForjaParesIsRepeated(ps.good, ps.start[ps.nseg - 1], total - ps.start[ps.nseg - 1]);
	const u32 in_a = ps.good + (last_a ? 1 : 0);
	// The pieces that go together (with two A or more to draw); the rest, one by one after them.
	const u32 joined = ps.full + (last_a ? 1 : 0) >= 2 ? ps.good * 2 + (last_a ? 1 : 0) : 0;
	const bool merge = ps.mode >= 2 && joined != 0;

	const GSVertexBuff vb_keep = vb;
	const GSIndexBuff ib_keep = ib;
	const GIFRegPRIM prim_keep = m_prev_env.PRIM;
	const GSDrawingContext ctx_keep[2] = {m_prev_env.CTXT[0], m_prev_env.CTXT[1]};
	m_mem.m_clut.ForjaSave(m_forja_ab_clut[2]);

	u32 pieces = 0, drawn = 0, draws = 0;
	for (u32 k = 0; k < ps.nseg; k++)
		pieces += ps.start[k + 1] > ps.start[k] ? 1 : 0;

	// The scratch buffers' triangles with a pass's context and palette (FlushPrim runs with m_draw_env and PRIM on m_prev_env).
	const auto run = [&](u32 slot, u32 nv, u32 ni) {
		if (draws++ != 0)
			s_n++; // as when each was its own draw: the texture cache tells draws apart by it
		m_prev_env.PRIM = ps.prim[slot];
		m_prev_env.CTXT[ps.ctx[slot]] = ps.env[slot];
		UpdateContext();
		m_mem.m_clut.ForjaRestore(m_forja_ab_clut[slot]);
		vb.buff = m_forja_ab_scratch.v;
		vb.buff_copy = m_forja_ab_scratch.vc;
		vb.head = vb.tail = vb.next = nv;
		ib.buff = m_forja_ab_scratch.i;
		ib.tail = ni;
		drawn += ni;
		if (t0)
			ps.ticks += __builtin_ia32_rdtsc() - t0;
		draw_now();
		if (t0)
			t0 = __builtin_ia32_rdtsc();
		vb = vb_keep;
		ib = ib_keep;
	};
	bool wrong = false;
	const auto piece = [&](u32 k) {
		if (ps.start[k + 1] <= ps.start[k])
			return;
		u32 nv = 0, ni = 0;
		if (!ForjaParesCompact(vb_keep, ib_keep, k, 1, false, &nv, &ni))
		{
			wrong = true;
			if (!ForjaParesCompact(vb_keep, ib_keep, k, 1, true, &nv, &ni))
				return;
		}
		run(k & 1, nv, ni);
	};
	if (merge)
	{
		for (u32 pass = 0; pass < 2; pass++)
		{
			const u32 count = pass ? ps.good : in_a;
			u32 nv = 0, ni = 0;
			if (ForjaParesCompact(vb_keep, ib_keep, pass, count, false, &nv, &ni))
			{
				if (ni != 0)
					run(pass, nv, ni);
			}
			else
			{
				for (u32 c = 0; c < count; c++)
					piece(pass + c * 2);
			}
		}
	}
	for (u32 k = merge ? joined : 0; k < ps.nseg; k++)
		piece(k);

	m_prev_env.PRIM = prim_keep;
	m_prev_env.CTXT[0] = ctx_keep[0];
	m_prev_env.CTXT[1] = ctx_keep[1];
	UpdateContext();
	m_mem.m_clut.ForjaRestore(m_forja_ab_clut[2]);

	if ((wrong || drawn != total) && !g_forja_pares_off)
	{
		g_forja_pares_off = true;
		ProbeLog("GS pares (333): off until the app is opened again: %u of %u indices drawn in %u draws, %u pieces, %u pairs checked%s\n", drawn, total,
			draws, ps.nseg, ps.good, wrong ? ", an index outside its piece" : "");
	}
	g_forja_pares_n[Runs]++;
	g_forja_pares_n[ps.why]++;
	if (joined != 0)
		g_forja_pares_n[Joined] += ps.full;
	else
		g_forja_pares_n[Lone]++;
	g_forja_pares_n[Saved] += pieces > draws ? pieces - draws : 0;
	const u64 key = ForjaAbPairKey(ps.tex[0], ps.tex[1]);
	ForjaAbSkipEntry& sk = ForjaParesSkipSlot(key);
	if (ps.bad || sk.key != key)
	{
		sk.key = key;
		sk.skip = ps.bad ? 15 : 0;
	}
	if (t0)
	{
		g_forja_pares_n[OwnTicks] += ps.ticks + (__builtin_ia32_rdtsc() - t0);
		g_forja_pares_n[OwnPairs] += (ps.nseg + 1) / 2;
	}
	ForjaParesReset();
}
#endif

// 335 in the app, "GS en dos hilos" (pcsx2/GS/ForjaGsDosHilos.h): FlushPrim in three steps. Closing the draw (the vertices the next one
// goes on with) and starting the next one only need the state the GIF packets leave; drawing it needs the renderer.
void GSState::FlushPrim()
{
	if (m_index->tail > 0)
	{
		GL_REG("FlushPrim ctxt %d", PRIM->CTXT);

		ForjaPrimClose close;
		FlushPrimClose(close);
#if defined(PCSX2_PS4)
		if (m_forja_ab.need_rule) // 579
			ForjaAbLearnMesh();
		if (m_forja_role != ForjaNone) [[unlikely]] // 335: "GS en dos hilos"
		{
			ForjaNoteDraw();
			if (m_forja_role == ForjaFront)
			{
				ForjaFrontDrew();
				FlushPrimRestart(close);
				return;
			}
		}
#endif
		FlushPrimDraw();
		FlushPrimRestart(close);
	}
}

// The vertices sent but not used yet, kept before the draw changes the buffer.
__fi void GSState::FlushPrimClose(ForjaPrimClose& close)
{
	{
		// clear texture cache flushed flag, since we're reading from it
		m_texflush_flag = PRIM->TME ? false : m_texflush_flag;

		GSVertex* const buff = close.buff;
		GSVertexBuff& vtx_buff = *m_vertex;

		const u32 head = vtx_buff.head;
		const u32 tail = vtx_buff.tail;
		u32 unused = 0;

		if (tail > head)
		{
			// NOTE: Do not use PRIM->PRIM as the previous environment may have been restored and it may have changed from strip to fan, which messes up the backup.
			switch (m_env.PRIM.PRIM)
			{
				case GS_POINTLIST:
					pxAssert(0);
					break;
				case GS_LINELIST:
				case GS_LINESTRIP:
				case GS_SPRITE:
					unused = 1;
					buff[0] = vtx_buff.buff[tail - 1];
					break;
				case GS_TRIANGLELIST:
				case GS_TRIANGLESTRIP:
					unused = std::min<u32>(tail - head, 2);
					memcpy(buff, &vtx_buff.buff[tail - unused], sizeof(GSVertex) * 2);
					break;
				case GS_TRIANGLEFAN:
					buff[0] = vtx_buff.buff[head];
					unused = 1;
					if (tail - 1 > head)
					{
						buff[1] = vtx_buff.buff[tail - 1];
						unused = 2;
					}
					break;
				case GS_INVALID:
					break;
				default:
					ASSUME(0);
			}

			pxAssert((int)unused < GSUtil::GetVertexCount(PRIM->PRIM));
		}

#if defined(PCSX2_PS4)
		if (m_forja_ab.used) // the strip's last vertices, kept for the next draw: without slot B's mark
		{
			buff[0].FOG &= ~0x100u;
			buff[1].FOG &= ~0x100u;
		}
#endif
		close.head = head;
		close.next = vtx_buff.next;
		close.unused = unused;
	}
}

// The draw itself: the renderer's part.
void GSState::FlushPrimDraw()
{
	{
		// internal frame rate detection based on sprite blits to the display framebuffer
		{
			const u32 FRAME_FBP = m_context->FRAME.FBP;
			if ((m_regs->DISP[0].DISPFB.FBP == FRAME_FBP && m_regs->PMODE.EN1) ||
				(m_regs->DISP[1].DISPFB.FBP == FRAME_FBP && m_regs->PMODE.EN2))
			{
				g_perfmon.AddDisplayFramebufferSpriteBlit();
			}
		}

		GSVertexBuff& vtx_buff = *m_vertex;
		GSIndexBuff& idx_buff = *m_index;
		s_n++;

		// If the PSM format of Z is invalid, but it is masked (no write) and ZTST is set to ALWAYS pass (no test, just allow)
		// we can ignore the Z format, since it won't be used in the draw (Star Ocean 3 transitions)
#ifdef PCSX2_DEVBUILD
		const bool ignoreZ = m_context->ZBUF.ZMSK && m_context->TEST.ZTST == 1;
		if (GSLocalMemory::m_psm[m_context->FRAME.PSM].fmt >= 3 || (GSLocalMemory::m_psm[m_context->ZBUF.PSM].fmt >= 3 && !ignoreZ))
		{
			Console.Warning("GS: Possible invalid draw, Frame PSM %x ZPSM %x", m_context->FRAME.PSM, m_context->ZBUF.PSM);
		}
#endif
		// Update scissor, it may have been modified by a previous draw
		auto forja_draw_now = [&]() { // 183 in the app: "A/B en un dibujo" runs this once per piece
		m_env.CTXT[PRIM->CTXT].UpdateScissor();
		// Skip draw if Z test is enabled, but set to fail all pixels.
		const bool ztst_never = (m_context->TEST.ZTE && m_context->TEST.ZTST == ZTST_NEVER);
		// Forja 1.06: a draw that Saltar cuadros or a huella leaves out goes before its vertex trace and texel rounding
		// (GSRendererHW::ForjaLeaveOutEarly; only the draw itself reads them). A draw that fails every pixel never got to those
		// steps of Draw, and still doesn't.
		const bool forja_left_out = !ztst_never && ForjaLeaveOutEarly();
#if defined(PCSX2_PS4)
		const u64 forja_trace_t0 = !forja_left_out && (++s_forja_trace_number & 7) == 0 ? __builtin_ia32_rdtsc() : 0;
#endif
		{ // "GS en la grafica" meter: the vertex trace (min/max) and the texel rounding
		ForjaGsTime::Scope forja_minmax(ForjaGsTime::MinMax);
#if defined(PCSX2_PS4)
		if (m_forja_trace && !forja_left_out && ForjaTraceTake()) // 378 in the app, "Traza delante"
			;
		else
#endif
		if (!forja_left_out || ForjaParejo::On())
			m_vt.Update(vtx_buff.buff, idx_buff.buff, vtx_buff.tail, idx_buff.tail, GSUtil::GetPrimClass(PRIM->PRIM));

		if (ForjaParejo::On() && !ztst_never) [[unlikely]]
		{
			const GSVector4i r = (GSVector4i(m_vt.m_min.p.upld(m_vt.m_max.p)) + GSVector4i(-1, -1, 2, 2)).rintersect(m_context->scissor.in);
			const u32 color = GSLocalMemory::m_psm[m_context->FRAME.PSM].fmsk;
			if (!r.rempty() && (m_context->FRAME.FBMSK & color) != color)
				ForjaDibujado::Dibujo(m_mem.GetOffset(m_context->FRAME.Block(), m_context->FRAME.FBW, m_context->FRAME.PSM), r);
			if (!r.rempty() && !m_context->ZBUF.ZMSK)
				ForjaDibujado::Dibujo(m_mem.GetOffset(m_context->ZBUF.Block(), m_context->FRAME.FBW, m_context->ZBUF.PSM), r);
		}

		// Texel coordinate rounding
		// Helps Manhunt (lights shining through objects).
		// Can help with some alignment issues when upscaling too, and is for both Software and Hardware renderers.
		// Sometimes hardware doesn't get affected, likely due to the difference in how GPU's handle textures (Persona minimap).
		if (!forja_left_out && PRIM->TME && (GSUtil::GetPrimClass(PRIM->PRIM) == GS_PRIM_CLASS::GS_SPRITE_CLASS || m_vt.m_eq.z))
		{
			if (!PRIM->FST) // STQ's
			{
				const bool is_sprite = GSUtil::GetPrimClass(PRIM->PRIM) == GS_PRIM_CLASS::GS_SPRITE_CLASS;
				// ST's have the lowest 9 bits (or greater depending on exponent difference) rounding down (from hardware tests).
				for (int i = idx_buff.tail - 1; i >= 0; i--)
				{
					GSVertex* v = &vtx_buff.buff[idx_buff.buff[i]];

					// Only Q on the second vertex is valid
					if (!(i & 1) && is_sprite)
						v->RGBAQ.Q = vtx_buff.buff[idx_buff.buff[i + 1]].RGBAQ.Q;

					int T = std::bit_cast<int>(v->ST.T);
					int Q = std::bit_cast<int>(v->RGBAQ.Q);
					int S = std::bit_cast<int>(v->ST.S);
					const int expS = (S >> 23) & 0xff;
					const int expT = (T >> 23) & 0xff;
					const int expQ = (Q >> 23) & 0xff;
					int max_exp = std::max(expS, expQ);

					u32 mask = CalcMask(expS, max_exp);
					S &= ~mask;
					v->ST.S = std::bit_cast<float>(S);
					max_exp = std::max(expT, expQ);
					mask = CalcMask(expT, max_exp);
					T &= ~mask;
					v->ST.T = std::bit_cast<float>(T);
					Q &= ~0xff;

					if (!is_sprite || (i & 1))
						v->RGBAQ.Q = std::bit_cast<float>(Q);

					m_vt.m_min.t.x = std::min(m_vt.m_min.t.x, (v->ST.S / v->RGBAQ.Q) * (1 << m_context->TEX0.TW));
					m_vt.m_min.t.y = std::min(m_vt.m_min.t.y, (v->ST.T / v->RGBAQ.Q) * (1 << m_context->TEX0.TH));
				}
			}
		}

		} // the meter's MinMax
#if defined(PCSX2_PS4)
		if (forja_trace_t0)
		{
			g_forja_trace_ticks += __builtin_ia32_rdtsc() - forja_trace_t0;
			g_forja_trace_samples++;
		}
		if (forja_left_out)
			g_forja_early_left_out++;
#endif
		const bool skip_draw = ztst_never || forja_left_out;
		m_quad_check_valid = false;
		m_quad_check_valid_shuffle = false;
		m_drawlist.clear();
		m_drawlist_bbox.clear();

		if (GSConfig.ShouldDump(s_n, g_perfmon.GetFrame()))
		{
			if (GSConfig.SaveInfo)
			{
				// Only dump registers/vertices if we are drawing.
				// Always dump the transfers since these are relevant for debugging regardless of
				// whether the draw is skipped or not.
				DumpDrawInfo(!skip_draw, !skip_draw, true);
			}

			if (GSConfig.SaveTransferImages)
				DumpTransferImages();
		}

		if (!skip_draw && !ForjaDrawAgain())
			Draw();
		};
#if defined(PCSX2_PS4)
		if (m_forja_ab.used)
			ForjaAbFlush(forja_draw_now);
		else if (m_forja_pares.used) // 333 in the app (test version), "Pares juntos"
			ForjaParesFlush(forja_draw_now);
		else
#endif
			forja_draw_now();

		g_perfmon.Put(GSPerfMon::Draw, 1);
		g_perfmon.Put(GSPerfMon::Prim, idx_buff.tail / GSUtil::GetVertexCount(PRIM->PRIM));

		if (GSConfig.ShouldDump(s_n, g_perfmon.GetFrame()))
		{
			if (GSConfig.SaveDrawStats)
			{
				m_perfmon_draw = g_perfmon - m_perfmon_draw;
				m_perfmon_draw.Dump(GetDrawDumpPath("%05lld_draw_stats.txt", s_n), GSIsHardwareRenderer());
				m_perfmon_draw = g_perfmon;
			}
		}
	}
}

// The next draw starts with the vertices kept by FlushPrimClose.
__fi void GSState::FlushPrimRestart(const ForjaPrimClose& close)
{
	{
		GSVertexBuff& vtx_buff = *m_vertex;
		const u32 head = close.head;
		const u32 next = close.next;
		const u32 unused = close.unused;

		m_index->tail = 0;
#if defined(PCSX2_PS4)
		m_forja_running[0].indices = m_forja_running[1].indices = 0; // 579
		m_forja_ab.first = {}; // 588
		m_forja_made_seen.run_indices = 0; // 585
#endif
		vtx_buff.head = 0;

		if (unused > 0)
		{
			memcpy(vtx_buff.buff, close.buff, sizeof(GSVertex) * unused);

			vtx_buff.tail = unused;
			vtx_buff.next = next > head ? next - head : 0;

			// If it's a Triangle fan the XY buffer needs to be updated to point to the correct head vert
			// Jak 3 shadows get spikey (with autoflush) if you don't.
			if (m_env.PRIM.PRIM == GS_TRIANGLEFAN)
			{
				for (u32 i = 0; i < unused; i++)
				{
					GSVector4i* RESTRICT vert_ptr = (GSVector4i*)&vtx_buff.buff[i];
					GSVector4i v = vert_ptr[1];
					v = v.xxxx().u16to32().sub32(m_xyof);
					vtx_buff.xy[i & 3] = v;
					vtx_buff.xy_tail = unused;
				}
			}
		}
		else
		{
			vtx_buff.tail = 0;
			vtx_buff.next = 0;
		}
	}
}
GSVector4i GSState::GetTEX0Rect(const GSDrawingContext& prev_ctx)
{
	GSVector4i ret = GSVector4i::zero();

	if (prev_ctx.CLAMP.WMS <= 1) // CLAMP/REPEAT
	{
		ret.x = 0;
		ret.z = 1 << prev_ctx.TEX0.TW;
	}
	else if (prev_ctx.CLAMP.WMS == 3) // REGION_REPEAT
	{
		ret.x = prev_ctx.CLAMP.MAXU;
		ret.z = prev_ctx.CLAMP.MAXU | prev_ctx.CLAMP.MINU;
	}
	else // 2 REGION_CLAMP
	{
		ret.x = prev_ctx.CLAMP.MINU;
		ret.z = prev_ctx.CLAMP.MAXU;
	}

	if (prev_ctx.CLAMP.WMT <= 1) // CLAMP/REPEAT
	{
		ret.y = 0;
		ret.w = 1 << prev_ctx.TEX0.TH;
	}
	else if (prev_ctx.CLAMP.WMT == 3) // REGION_REPEAT
	{
		ret.y = prev_ctx.CLAMP.MAXV;
		ret.w = prev_ctx.CLAMP.MAXV | prev_ctx.CLAMP.MINV;
	}
	else // 2 REGION_CLAMP
	{
		ret.y = prev_ctx.CLAMP.MINV;
		ret.w = prev_ctx.CLAMP.MAXV;
	}

	return ret;
}

#if defined(PCSX2_PS4)
// 594 in the app, "Subida lejos". Battlefield 2 sends ~2,500 little uploads a frame (a texture and its mipmaps, one by one) and CheckWriteOverlap compared
// each with everything the waiting draw touches, one by one, though they are nearly always pages away. What the draw touches is kept in whole pages.
__noinline void GSState::ForjaTakenOf(const GSDrawingContext& ctx, bool tme)
{
	ForjaTaken& t = m_forja_taken;
	std::memcpy(t.regs, &ctx, sizeof(t.regs));
	t.rect = temp_draw_rect;
	t.tme = tme;
	t.plain = true;
	for (u32 k = 0; k < 3; k++)
	{
		t.from[k] = ~0u;
		t.to[k] = 0;
	}
	t.fbp = t.zbp = ~0u;
	// The same pages that CheckWriteOverlap's overlap() compares.
	const auto add = [&t](u32 k, u32 bp, u32 bw, u32 psm, const GSVector4i& rect) {
		constexpr u32 page = GS_BLOCKS_PER_PAGE - 1;
		const u32 start = GSLocalMemory::GetStartBlockAddress(bp, bw, psm, rect), end = GSLocalMemory::GetEndBlockAddress(bp, bw, psm, rect);
		t.plain = t.plain && end >= bp; // (else it goes round the end of the memory)
		t.from[k] = std::min(t.from[k], start & ~page);
		t.to[k] = std::max(t.to[k], (end + 1 + page) & ~page);
	};
	if (tme)
	{
		const GSVector4i r = GetTEX0Rect(ctx);
		if (ctx.FRAME.FBW == 1 && static_cast<u32>(r.width()) > (ctx.TEX0.TBW * 64)) // that one looks at the vertices
			t.plain = false;
		const u32 psm = ctx.TEX0.PSM;
		add(0, ctx.TEX0.TBP0, ctx.TEX0.TBW, psm, r);
		if (ctx.TEX1.MXL > 0 && ctx.TEX1.MXL <= 6 && ctx.TEX1.MMIN >= 2 && ctx.TEX1.MMIN <= 5)
		{
			const u32 bp[6] = {static_cast<u32>(ctx.MIPTBP1.TBP1), static_cast<u32>(ctx.MIPTBP1.TBP2), static_cast<u32>(ctx.MIPTBP1.TBP3),
				static_cast<u32>(ctx.MIPTBP2.TBP4), static_cast<u32>(ctx.MIPTBP2.TBP5), static_cast<u32>(ctx.MIPTBP2.TBP6)};
			const u32 bw[6] = {static_cast<u32>(ctx.MIPTBP1.TBW1), static_cast<u32>(ctx.MIPTBP1.TBW2), static_cast<u32>(ctx.MIPTBP1.TBW3),
				static_cast<u32>(ctx.MIPTBP2.TBW4), static_cast<u32>(ctx.MIPTBP2.TBW5), static_cast<u32>(ctx.MIPTBP2.TBW6)};
			for (u32 l = 1; l <= ctx.TEX1.MXL; l++)
				add(0, bp[l - 1], bw[l - 1], psm, GSVector4i(r.x >> l, r.y >> l, r.z >> l, r.w >> l));
		}
	}
	const u32 frame_mask = GSLocalMemory::m_psm[ctx.FRAME.PSM].fmsk;
	if ((!(ctx.TEST.ATE && ctx.TEST.ATST == 0 && (ctx.TEST.AFAIL == 2 || ctx.TEST.AFAIL == 0)) && ((ctx.FRAME.FBMSK & frame_mask) != frame_mask)) || ctx.TEST.DATE)
	{
		t.fbp = ctx.FRAME.Block();
		add(1, t.fbp, ctx.FRAME.FBW, ctx.FRAME.PSM, temp_draw_rect);
	}
	if ((!(ctx.TEST.ATE && ctx.TEST.ATST == 0 && ctx.TEST.AFAIL != 2) && !ctx.ZBUF.ZMSK) || (ctx.TEST.ZTE && ctx.TEST.ZTST > ZTST_ALWAYS))
	{
		t.zbp = ctx.ZBUF.Block();
		add(2, t.zbp, ctx.FRAME.FBW, ctx.ZBUF.PSM, temp_draw_rect);
	}
}

// true: CheckWriteOverlap(true, false) would change nothing. false: it has to look.
__fi bool GSState::ForjaUploadFar()
{
	if (m_used_buffers_idx != 1 || m_current_buffer_idx != 0)
		return false;
	// The pages of its first and last pixel. Where the blocks of a page go doesn't matter: if the address isn't a page's beginning, a page more at the end.
	const GSSwizzleInfo& info = GSLocalMemory::m_psm[m_env.BITBLTBUF.DPSM].info;
	const u32 bp = m_env.BITBLTBUF.DBP, x = m_env.TRXPOS.DSAX, y = m_env.TRXPOS.DSAY;
	const u32 x1 = x + m_env.TRXREG.RRW - 1, y1 = y + m_env.TRXREG.RRH - 1;
	const u32 px = x1 >> info.pageShiftX(), py = y1 >> info.pageShiftY();
	u32 from = bp, to = bp + 63;
	if ((px | py) != 0)
	{
		if (px > 2048 || py > 2048) // nothing wide or nothing high
			return false;
		const u32 across = m_env.BITBLTBUF.DBW >> (info.pageShiftX() - 6);
		from += ((y >> info.pageShiftY()) * across + (x >> info.pageShiftX())) * 32;
		to += (py * across + px) * 32;
	}
	from &= ~31u;
	to &= ~31u;
	// (Depth formats turn the blocks of a page around: from an address in the middle of one they can end before they begin, and overlap() takes that for
	// going round the end of the memory.)
	if (to > GS_MAX_BLOCKS || ((bp & 31) != 0 && (m_env.BITBLTBUF.DPSM & 0x30) == 0x30))
		return false;
	if (m_index->tail > 0)
	{
		const GSDrawingContext& ctx = m_prev_env.CTXT[m_backed_up_ctx];
		ForjaTaken& t = m_forja_taken;
		const __m128i* const now = reinterpret_cast<const __m128i*>(&ctx);
		const __m128i* const was = reinterpret_cast<const __m128i*>(t.regs);
		__m128i differ = _mm_xor_si128(temp_draw_rect.m, t.rect.m);
		for (u32 k = 0; k < 6; k++)
			differ = _mm_or_si128(differ, _mm_xor_si128(_mm_loadu_si128(now + k), _mm_load_si128(was + k)));
		if (!_mm_testz_si128(differ, differ) || t.tme != m_prev_env.PRIM.TME) [[unlikely]]
			ForjaTakenOf(ctx, m_prev_env.PRIM.TME != 0);
		if (!t.plain || bp == t.fbp || bp == t.zbp || (from < t.to[0] && t.from[0] < to) || (from < t.to[1] && t.from[1] < to) || (from < t.to[2] && t.from[2] < to))
			return false;
	}
	return m_mem.m_clut.ForjaRangeFar(from, to);
}

// CheckWriteOverlap for an upload, from its registers (Write, and 593's ForjaUploads).
void GSState::ForjaUploadCut()
{
	if (g_forja_gs_far.load(std::memory_order_relaxed) == 0 || !ForjaUploadFar())
		CheckWriteOverlap(true, false);
}
#endif

void GSState::CheckWriteOverlap(bool req_write, bool req_read)
{
	// A rectangle's first and last block come only from these numbers, and they are nearly always the last time's: the same upload (TRXDIR and
	// then its data) against the same waiting draw.
	const auto span = [this](u32 slot, u32 bp, u32 bw, u32 psm, const GSVector4i& rect) -> const ForjaSpan& {
		ForjaSpan& t = m_forja_spans[slot];
		const u64 key = bp | (static_cast<u64>(bw) << 20) | (static_cast<u64>(psm) << 40) | (1ull << 63);
		if (t.key != key || !t.rect.eq(rect)) [[unlikely]]
		{
			t.key = key;
			t.rect = rect;
			t.start = GSLocalMemory::GetStartBlockAddress(bp, bw, psm, rect);
			t.end = GSLocalMemory::GetEndBlockAddress(bp, bw, psm, rect);
		}
		return t;
	};
	// GSLocalMemory::HasOverlap, with those.
	const auto overlap = [&span](u32 a, u32 abp, u32 abw, u32 apsm, const GSVector4i& arect, u32 b, u32 bbp, u32 bbw, u32 bpsm, const GSVector4i& brect) {
		const ForjaSpan &s = span(a, abp, abw, apsm, arect), &d = span(b, bbp, bbw, bpsm, brect);
		constexpr u32 page = GS_BLOCKS_PER_PAGE - 1;
		u32 s0 = s.start & ~page, d0 = d.start & ~page;
		u32 s1 = (s.end + (s.end < abp ? GS_MAX_BLOCKS : 0) + 1 + page) & ~page, d1 = (d.end + (d.end < bbp ? GS_MAX_BLOCKS : 0) + 1 + page) & ~page;
		if (d1 > GS_MAX_BLOCKS && s1 < d0)
			s0 += GS_MAX_BLOCKS, s1 += GS_MAX_BLOCKS;
		else if (s1 > GS_MAX_BLOCKS && d1 < s0)
			d0 += GS_MAX_BLOCKS, d1 += GS_MAX_BLOCKS;
		return s0 < d1 && d0 < s1;
	};
	const int w = m_env.TRXREG.RRW;
	const int h = m_env.TRXREG.RRH;
	const GIFRegBITBLTBUF& blit = m_env.BITBLTBUF;

	const GSVector4i write_rect = GSVector4i(m_env.TRXPOS.DSAX, m_env.TRXPOS.DSAY, m_env.TRXPOS.DSAX + w, m_env.TRXPOS.DSAY + h);

	for (int i = 0; i < m_used_buffers_idx; i++)
	{
		GSIndexBuff* cur_index_buff = &m_index_buffers[i];
		GSVertexBuff* cur_vertex_buff = &m_vertex_buffers[i];
		const GSDrawingContext& prev_ctx = m_current_buffer_idx == i ? m_prev_env.CTXT[m_backed_up_ctx] :m_env_buffers[i].m_env.CTXT[m_env_buffers[i].m_backed_up_ctx];
		const GSDrawingEnvironment& prev_env = m_current_buffer_idx == i ? m_prev_env : m_env_buffers[i].m_env;

		if (cur_index_buff->tail > 0)
		{
			if (req_write && prev_env.PRIM.TME)
			{
				GSVector4i tex_rect = prev_env.PRIM.TME ? GetTEX0Rect(prev_ctx) : GSVector4i::zero();
				// Tex rect could be invalid showing 1024x1024 when it isn't. If the frame is only 1 page wide, it's either a big strip or a single page draw.
				// This large texture causes misdetection of overlapping writes, causing our heuristics in the hardware renderer for future draws to be missing.
				// Either way if we check the queued up coordinates, it should give us a fair idea. (Cabela's Trophy Bucks)
				if (prev_ctx.FRAME.FBW == 1 && static_cast<u32>(tex_rect.width()) > (prev_ctx.TEX0.TBW * 64))
				{
					GSVector4i tex_draw_rect = GSVector4i::zero();
					for (u32 i = 0; i < cur_index_buff->tail; i++)
					{
						const GSVertex* v = &cur_vertex_buff->buff[cur_index_buff->buff[i]];
						GSVector2i tex_coord;
						if (PRIM->FST)
						{
							tex_coord.x = v->U >> 4;
							tex_coord.y = v->V >> 4;
						}
						else
						{
							const float s = std::min((v->ST.S / v->RGBAQ.Q), 1.0f);
							const float t = std::min((v->ST.T / v->RGBAQ.Q), 1.0f);

							tex_coord.x = static_cast<int>(std::round((1 << prev_ctx.TEX0.TW) * s));
							tex_coord.y = static_cast<int>(std::round((1 << prev_ctx.TEX0.TH) * t));
						}

						if (i == 0)
						{
							tex_draw_rect.x = tex_coord.x;
							tex_draw_rect.y = tex_coord.y;
							tex_draw_rect.z = tex_coord.x;
							tex_draw_rect.w = tex_coord.y;

							continue;
						}

						tex_draw_rect.x = std::min(tex_draw_rect.x, tex_coord.x);
						tex_draw_rect.z = std::max(tex_draw_rect.z, tex_coord.x);
						tex_draw_rect.y = std::min(tex_draw_rect.y, tex_coord.y);
						tex_draw_rect.w = std::max(tex_draw_rect.w, tex_coord.y);
					}

					tex_rect = tex_rect.rintersect(tex_draw_rect);
				}

				if (overlap(0, blit.DBP, blit.DBW, blit.DPSM, write_rect, 2, prev_ctx.TEX0.TBP0, prev_ctx.TEX0.TBW, prev_ctx.TEX0.PSM, tex_rect))
				{
					Flush(GSFlushReason::UPLOADDIRTYTEX);
					continue;
				}
				if (prev_ctx.TEX1.MXL > 0 && prev_ctx.TEX1.MMIN >= 2 && prev_ctx.TEX1.MMIN <= 5)
				{
					switch (prev_ctx.TEX1.MXL)
					{
						case 6:
							if (overlap(0, blit.DBP, blit.DBW, blit.DPSM, write_rect, 3, prev_ctx.MIPTBP2.TBP6, prev_ctx.MIPTBP2.TBW6, prev_ctx.TEX0.PSM, GSVector4i(tex_rect.x >> 6, tex_rect.y >> 6, tex_rect.z >> 6, tex_rect.w >> 6)))
							{
								Flush(GSFlushReason::UPLOADDIRTYTEX);
								continue;
							}
							[[fallthrough]];
						case 5:
							if (overlap(0, blit.DBP, blit.DBW, blit.DPSM, write_rect, 4, prev_ctx.MIPTBP2.TBP5, prev_ctx.MIPTBP2.TBW5, prev_ctx.TEX0.PSM, GSVector4i(tex_rect.x >> 5, tex_rect.y >> 5, tex_rect.z >> 5, tex_rect.w >> 5)))
							{
								Flush(GSFlushReason::UPLOADDIRTYTEX);
								continue;
							}
							[[fallthrough]];
						case 4:
							if (overlap(0, blit.DBP, blit.DBW, blit.DPSM, write_rect, 5, prev_ctx.MIPTBP2.TBP4, prev_ctx.MIPTBP2.TBW4, prev_ctx.TEX0.PSM, GSVector4i(tex_rect.x >> 4, tex_rect.y >> 4, tex_rect.z >> 4, tex_rect.w >> 4)))
							{
								Flush(GSFlushReason::UPLOADDIRTYTEX);
								continue;
							}
							[[fallthrough]];
						case 3:
							if (overlap(0, blit.DBP, blit.DBW, blit.DPSM, write_rect, 6, prev_ctx.MIPTBP1.TBP3, prev_ctx.MIPTBP1.TBW3, prev_ctx.TEX0.PSM, GSVector4i(tex_rect.x >> 3, tex_rect.y >> 3, tex_rect.z >> 3, tex_rect.w >> 3)))
							{
								Flush(GSFlushReason::UPLOADDIRTYTEX);
								continue;
							}
							[[fallthrough]];
						case 2:
							if (overlap(0, blit.DBP, blit.DBW, blit.DPSM, write_rect, 7, prev_ctx.MIPTBP1.TBP2, prev_ctx.MIPTBP1.TBW2, prev_ctx.TEX0.PSM, GSVector4i(tex_rect.x >> 2, tex_rect.y >> 2, tex_rect.z >> 2, tex_rect.w >> 2)))
							{
								Flush(GSFlushReason::UPLOADDIRTYTEX);
								continue;
							}
							[[fallthrough]];
						case 1:
							if (overlap(0, blit.DBP, blit.DBW, blit.DPSM, write_rect, 8, prev_ctx.MIPTBP1.TBP1, prev_ctx.MIPTBP1.TBW1, prev_ctx.TEX0.PSM, GSVector4i(tex_rect.x >> 1, tex_rect.y >> 1, tex_rect.z >> 1, tex_rect.w >> 1)))
							{
								Flush(GSFlushReason::UPLOADDIRTYTEX);
								continue;
							}
							break;
					}
				}
			}

			// Only flush on a NEW transfer if a pending one is using the same address or overlap.
			// Check Fast & Furious (Hardare mode) and Assault Suits Valken (either renderer) and Tomb Raider - Angel of Darkness menu (TBP != DBP but overlaps).
			// Cartoon Network overwrites its own Z buffer in the middle of a draw.
			// Alias wraps its transfers, so be careful
			const GSVector4i read_rect = GSVector4i(m_env.TRXPOS.SSAX, m_env.TRXPOS.SSAY, m_env.TRXPOS.SSAX + w, m_env.TRXPOS.SSAY + h);
			const u32 frame_mask = GSLocalMemory::m_psm[prev_ctx.FRAME.PSM].fmsk;
			const bool frame_required = (!(prev_ctx.TEST.ATE && prev_ctx.TEST.ATST == 0 && (prev_ctx.TEST.AFAIL == 2 || prev_ctx.TEST.AFAIL == 0)) && ((prev_ctx.FRAME.FBMSK & frame_mask) != frame_mask)) || prev_ctx.TEST.DATE;
			const GSVector4i draw_rect = (m_current_buffer_idx == i) ? temp_draw_rect : m_env_buffers[i].draw_rect;
			if (frame_required)
			{
				const GSFlushReason reason = req_write ? (req_read ? GSFlushReason::LOCALTOLOCALMOVE : GSFlushReason::UPLOADDIRTYFRAME) : GSFlushReason::DOWNLOADFIFO;

				if ((req_write && (blit.DBP == prev_ctx.FRAME.Block() || overlap(0, blit.DBP, blit.DBW, blit.DPSM, write_rect, 9, prev_ctx.FRAME.Block(), prev_ctx.FRAME.FBW, prev_ctx.FRAME.PSM, draw_rect))) ||
					(req_read && (blit.DBP == prev_ctx.FRAME.Block() || overlap(1, blit.SBP, blit.SBW, blit.SPSM, read_rect, 10, prev_ctx.FRAME.Block(), prev_ctx.FRAME.FBW, prev_ctx.FRAME.PSM, draw_rect))))
				{
					Flush(reason);
					continue;
				}
			}

			const bool zbuf_required = (!(prev_ctx.TEST.ATE && prev_ctx.TEST.ATST == 0 && prev_ctx.TEST.AFAIL != 2) && !prev_ctx.ZBUF.ZMSK) || (prev_ctx.TEST.ZTE && prev_ctx.TEST.ZTST > ZTST_ALWAYS);
			if (zbuf_required)
			{
				const GSFlushReason reason = req_write ? (req_read ? GSFlushReason::LOCALTOLOCALMOVE : GSFlushReason::UPLOADDIRTYZBUF) : GSFlushReason::DOWNLOADFIFO;

				if ((req_write && (blit.DBP == prev_ctx.ZBUF.Block() || overlap(0, blit.DBP, blit.DBW, blit.DPSM, write_rect, 11, prev_ctx.ZBUF.Block(), prev_ctx.FRAME.FBW, prev_ctx.ZBUF.PSM, draw_rect))) ||
					(req_read && (blit.DBP == prev_ctx.ZBUF.Block() || overlap(1, blit.SBP, blit.SBW, blit.SPSM, read_rect, 12, prev_ctx.ZBUF.Block(), prev_ctx.FRAME.FBW, prev_ctx.ZBUF.PSM, draw_rect))))
				{
					Flush(reason);
					continue;
				}
			}
		}
	}

	if (req_write)
	{
		const ForjaSpan& mine = span(0, blit.DBP, blit.DBW, blit.DPSM, write_rect);
		const u32 write_start_bp = mine.start;
		const u32 write_end_bp = ((mine.end + 1) + (GS_BLOCKS_PER_PAGE - 1)) & ~(GS_BLOCKS_PER_PAGE - 1);

		// Invalid the CLUT if it crosses paths.
		m_mem.m_clut.InvalidateRange(write_start_bp, write_end_bp);
	}
}

void GSState::Write(const u8* mem, int len)
{
	if (m_env.TRXDIR.XDIR == 3)
		return;

#if defined(PCSX2_PS4)
	m_forja_pares_written = true; // 333 in the app (test version)
	if (m_forja_pares.used || m_forja_ab.used) // the rest of a transfer that began before the run (and A/B's: 579 in the app)
		Flush(GSFlushReason::GSTRANSFER);
	ForjaUploadCut(); // 594 in the app
#else
	CheckWriteOverlap(true, false);
#endif

	if (!m_tr.Update(m_tr.w, m_tr.h, GSLocalMemory::m_psm[m_tr.m_blit.DPSM].trbpp, len))
	{
		m_env.TRXDIR.XDIR = 3;
		return;
	}

#if defined(PCSX2_PS4)
	if (m_forja_role != ForjaNone && ForjaNoteData(mem, len)) [[unlikely]] // 335: "GS en dos hilos"
		return;
#endif
	WriteData(mem, len);
}

// 335 in the app, "GS en dos hilos": Write's part that needs the GS memory and the texture cache (len already cut by m_tr.Update).
void GSState::WriteData(const u8* mem, int len, u64 hash)
{
	GIFRegBITBLTBUF& blit = m_tr.m_blit;
	const GSLocalMemory::psm_t& psm = GSLocalMemory::m_psm[blit.DPSM];

	if (m_tr.end == 0)
	{
		GSVector4i r;

		r = m_tr.rect;

		s_last_transfer_draw_n = s_n;
		// Store the transfer for preloading new RT's.
		if ((m_draw_transfers.size() > 0 && blit.DBP == m_draw_transfers.back().blit.DBP && m_draw_transfers.back().transfer_type == EEGS_TransferType::EE_to_GS))
		{
			// Same BP, let's update the rect.
			GSUploadQueue transfer = m_draw_transfers.back();
			m_draw_transfers.pop_back();
			transfer.rect = transfer.rect.runion(r);
			transfer.draw = s_n;
			m_draw_transfers.push_back(transfer);
		}
		else
		{
			const GSUploadQueue new_transfer = {blit, s_n, r, EEGS_TransferType::EE_to_GS};
			m_draw_transfers.push_back(new_transfer);
		}

		GL_CACHE("Write! %u ...  => 0x%x W:%d F:%s (DIR %d%d), dPos(%d %d) size(%d %d) draw %lld", s_transfer_n,
				blit.DBP, blit.DBW, GSUtil::GetPSMName(blit.DPSM),
				m_tr.m_pos.DIRX, m_tr.m_pos.DIRY,
				m_tr.x, m_tr.y, m_tr.w, m_tr.h, s_n);

		if (len >= m_tr.total)
		{
			// received all data in one piece, no need to buffer it
			const bool known = ForjaSubidas::On() && ForjaSubidas::Plain(blit, m_tr.x, m_tr.y, m_tr.w, m_tr.h);
			ForjaSubidas::s_own = known; // 579: its blocks get their names below; without it, InvalidateVideoMem leaves its pages unknown
			ForjaGsPhase::StepIs(ForjaGsPhase::StepCache); // 716: the meter
			InvalidateVideoMem(blit, r);
			ForjaGsPhase::StepIs(ForjaGsPhase::StepNoted);
			ForjaSubidas::s_own = false;

			if (ForjaParejo::On()) [[unlikely]]
				ForjaDibujado::Entero(m_mem.GetOffset(blit.DBP, blit.DBW, blit.DPSM), blit.DPSM, r, false);
			const bool late = known && ForjaSubidas::s_late_now && ForjaSubidas::CanBeLate(blit, m_tr.x, m_tr.y, m_tr.w, m_tr.h, m_tr.total); // 590
			if (known)
				ForjaSubidas::Uploaded(blit, m_tr.x, m_tr.y, m_tr.w, m_tr.h, hash != 0 ? hash : ForjaSubidas::Hash<false>(nullptr, mem, m_tr.total),
					late ? mem : nullptr, m_mem.m_vm8);
			if (late)
				m_tr.y += m_tr.h; // as wi
			else
			{
				ForjaGsTime::AmountScope forja_write(ForjaGsTime::WriteMem, ForjaGsTime::st.write_format[blit.DPSM & 63], m_tr.total); // the meter
				ForjaGsPhase::StepIs(ForjaGsPhase::StepWritten);
				psm.wi(m_mem, m_tr.x, m_tr.y, mem, m_tr.total, blit, m_tr.m_pos, m_tr.m_reg);
			}

			m_tr.start = m_tr.end = m_tr.total;

			g_perfmon.Put(GSPerfMon::Swizzle, len);
			s_transfer_n++;
			m_env.TRXDIR.XDIR = 3;
			return;
		}
	}

	memcpy(&m_tr.buff[m_tr.end], mem, len);

	m_tr.end += len;

	if (m_tr.end >= m_tr.total)
		FlushWriteData();
}

void GSState::InitReadFIFO(u8* mem, int len)
{
	// No size or already a transfer in progress.
	if (len <= 0 || m_tr.total != 0)
		return;

	if (m_env.TRXDIR.XDIR == 3)
		return;

	const int w = m_env.TRXREG.RRW;
	const int h = m_env.TRXREG.RRH;

	const u16 bpp = GSLocalMemory::m_psm[m_env.BITBLTBUF.SPSM].trbpp;

	// "GS en la grafica" meter: GS memory -> EE (its readbacks of the GPU's copy say read_mem as their cause)
	ForjaGsTime::AmountScope forja_read(ForjaGsTime::ReadMem, ForjaGsTime::st.read_mem, static_cast<uint64_t>(w) * h * bpp / 8);

	CheckWriteOverlap(false, true);

	if (!m_tr.Update(w, h, bpp, len))
		return;

	const int sx = m_env.TRXPOS.SSAX;
	const int sy = m_env.TRXPOS.SSAY;
	const GSVector4i r(sx, sy, sx + w, sy + h);

	if (m_tr.x == sx && m_tr.y == sy)
		InvalidateLocalMem(m_env.BITBLTBUF, r);

	// Read the image all in one go.
	ForjaSubidas::Need(m_mem.GetOffset(m_env.BITBLTBUF.SBP, m_env.BITBLTBUF.SBW, m_env.BITBLTBUF.SPSM), r); // 590
	m_mem.ReadImageX(m_tr.x, m_tr.y, m_tr.buff, m_tr.total, m_env.BITBLTBUF, m_env.TRXPOS, m_env.TRXREG);

	if (ForjaParejo::On()) [[unlikely]]
	{
		const bool dibujado = ForjaDibujado::Hay(m_mem.GetOffset(m_env.BITBLTBUF.SBP, m_env.BITBLTBUF.SBW, m_env.BITBLTBUF.SPSM), r);
		if (dibujado)
			std::memset(m_tr.buff, 0, m_tr.total);
		ForjaDibujado::s_dibujadas += dibujado;
		if (std::has_single_bit(++ForjaDibujado::s_lecturas))
			Console.WriteLn("Parejo (569): the game reads the GS memory: %u times, %u of them something drawn (zeros). Now %05x w %d f %s, %dx%d", ForjaDibujado::s_lecturas,
				ForjaDibujado::s_dibujadas, static_cast<u32>(m_env.BITBLTBUF.SBP), static_cast<int>(m_env.BITBLTBUF.SBW), GSUtil::GetPSMName(m_env.BITBLTBUF.SPSM), w, h);
	}

	// 417 in the app: with LecturasGrandes a game's small reads (ReadLocalMemoryUnsync, the EE's thread) may come before this thread has the
	// next TRXDIR: with start at 0 they took this one for a picture still to be read and copied all of it over the next upload's buffer.
	m_tr.start = m_tr.total;

	if (GSConfig.SaveTransferImages && GSConfig.ShouldDump(s_n, g_perfmon.GetFrame()))
	{
		const std::string s(GetDrawDumpPath(
			"%05lld_read_%05x_%d_%s_%d_%d_%d_%d.bmp",
			s_n, (int)m_env.BITBLTBUF.SBP, (int)m_env.BITBLTBUF.SBW, GSUtil::GetPSMName(m_env.BITBLTBUF.SPSM),
			r.left, r.top, r.right, r.bottom));

		m_mem.SaveBMP(s, m_env.BITBLTBUF.SBP, m_env.BITBLTBUF.SBW, m_env.BITBLTBUF.SPSM, r.right, r.bottom);
	}
}

// NOTE: called from outside MTGS
void GSState::Read(u8* mem, int len)
{
	if (len <= 0 || m_tr.total == 0)
		return;

	if (m_env.TRXDIR.XDIR == 3)
		return;

	const int w = m_env.TRXREG.RRW;
	const int h = m_env.TRXREG.RRH;
	const u16 bpp = GSLocalMemory::m_psm[m_env.BITBLTBUF.SPSM].trbpp;

	CheckWriteOverlap(false, true);

	if (!m_tr.Update(w, h, bpp, len))
		return;

	const u64 draw = s_n;

	if (draw != s_n)
		DevCon.Warning("Warning! Possible incorrect data download");

	// If it wraps memory, we need to break it up so we don't read out of bounds.
	if ((m_tr.end + len) > m_mem.m_vmsize)
	{
		const int first_transfer = m_mem.m_vmsize - m_tr.end;
		const int second_transfer = len - first_transfer;
		memcpy(mem, &m_tr.buff[m_tr.end], first_transfer);
		m_tr.end = 0;
		memcpy(&mem[first_transfer], &m_tr.buff, second_transfer);
		m_tr.end = second_transfer;
	}
	else
	{
		memcpy(mem, &m_tr.buff[m_tr.end], len);
		m_tr.end += len;
	}

	if(m_tr.end >= m_tr.total)
		m_env.TRXDIR.XDIR = 3;
}

void GSState::Move()
{
	// ffxii uses this to move the top/bottom of the scrolling menus offscreen and then blends them back over the text to create a shading effect
	// guitar hero copies the far end of the board to do a similar blend too
	s_transfer_n++;

	if (m_env.TRXDIR.XDIR == 3)
		return;

	int sx = m_env.TRXPOS.SSAX;
	int sy = m_env.TRXPOS.SSAY;
	int dx = m_env.TRXPOS.DSAX;
	int dy = m_env.TRXPOS.DSAY;

	const int w = m_env.TRXREG.RRW;
	const int h = m_env.TRXREG.RRH;

	GL_CACHE("Move! 0x%x W:%d F:%s => 0x%x W:%d F:%s (DIR %d%d), sPos(%d %d) dPos(%d %d) size(%d %d)",
			 m_env.BITBLTBUF.SBP, m_env.BITBLTBUF.SBW, GSUtil::GetPSMName(m_env.BITBLTBUF.SPSM),
			 m_env.BITBLTBUF.DBP, m_env.BITBLTBUF.DBW, GSUtil::GetPSMName(m_env.BITBLTBUF.DPSM),
			 m_env.TRXPOS.DIRX, m_env.TRXPOS.DIRY,
			 sx, sy, dx, dy, w, h);

	if (ForjaParejo::On()) [[unlikely]]
	{
		const bool dibujado = ForjaDibujado::Hay(m_mem.GetOffset(m_env.BITBLTBUF.SBP, m_env.BITBLTBUF.SBW, m_env.BITBLTBUF.SPSM), GSVector4i(sx, sy, sx + w, sy + h));
		ForjaDibujado::Entero(m_mem.GetOffset(m_env.BITBLTBUF.DBP, m_env.BITBLTBUF.DBW, m_env.BITBLTBUF.DPSM), m_env.BITBLTBUF.DPSM,
			GSVector4i(dx, dy, dx + w, dy + h), dibujado);
	}
	if (!m_forja_move_memory_only)
	{
		InvalidateLocalMem(m_env.BITBLTBUF, GSVector4i(sx, sy, sx + w, sy + h));
		InvalidateVideoMem(m_env.BITBLTBUF, GSVector4i(dx, dy, dx + w, dy + h));
	}
	ForjaSubidas::Need(m_mem.GetOffset(m_env.BITBLTBUF.SBP, m_env.BITBLTBUF.SBW, m_env.BITBLTBUF.SPSM), GSVector4i(sx, sy, sx + w, sy + h)); // 590
	const bool overlaps = m_env.BITBLTBUF.SBP == m_env.BITBLTBUF.DBP;
	const bool intersect = overlaps && !(GSVector4i(sx, sy, sx + w, sy + h).rintersect(GSVector4i(dx, dy, dx + w, dy + h)).rempty());

	int xinc = 1;
	int yinc = 1;

	if (m_env.TRXPOS.DIRX)
	{
		// Only allow it to reverse if the destination is behind the source.
		if (!intersect || sx < dx)
		{
			sx += w - 1;
			dx += w - 1;
			xinc = -1;
		}
	}
	if (m_env.TRXPOS.DIRY)
	{
		// Only allow it to reverse if the destination is behind the source.
		if (!intersect || sy < dy)
		{
			sy += h - 1;
			dy += h - 1;
			yinc = -1;
		}
	}

	const GSLocalMemory::psm_t& spsm = GSLocalMemory::m_psm[m_env.BITBLTBUF.SPSM];
	const GSLocalMemory::psm_t& dpsm = GSLocalMemory::m_psm[m_env.BITBLTBUF.DPSM];

	// TODO: unroll inner loops (width has special size requirement, must be multiples of 1 << n, depending on the format)

	const int sbp = m_env.BITBLTBUF.SBP;
	const int sbw = m_env.BITBLTBUF.SBW;
	const int dbp = m_env.BITBLTBUF.DBP;
	const int dbw = m_env.BITBLTBUF.DBW;
	const GSOffset spo = m_mem.GetOffset(sbp, sbw, m_env.BITBLTBUF.SPSM);
	const GSOffset dpo = m_mem.GetOffset(dbp, dbw, m_env.BITBLTBUF.DPSM);

	GSVector4i r;
	r.left = m_env.TRXPOS.DSAX;
	r.top = m_env.TRXPOS.DSAY;
	r.right = r.left + m_env.TRXREG.RRW;
	r.bottom = r.top + m_env.TRXREG.RRH;

	if (!m_forja_move_memory_only) // 569 in the app: the cache did it already, and its copy is the good one
		s_last_transfer_draw_n = s_n;
	// Store the transfer for preloading new RT's.
	if (m_forja_move_memory_only)
	{
	}
	else if ((m_draw_transfers.size() > 0 && m_env.BITBLTBUF.DBP == m_draw_transfers.back().blit.DBP && m_draw_transfers.back().transfer_type == EEGS_TransferType::GS_to_GS))
	{
		// Same BP, let's update the rect.
		GSUploadQueue transfer = m_draw_transfers.back();
		m_draw_transfers.pop_back();
		transfer.rect = transfer.rect.runion(r);
		transfer.draw = s_n;
		m_draw_transfers.push_back(transfer);
	}
	else
	{
		const GSUploadQueue new_transfer = {m_env.BITBLTBUF, s_n, r, EEGS_TransferType::GS_to_GS};
		m_draw_transfers.push_back(new_transfer);
	}

	auto copy = [this, sbp, dbp, sx, sy, dx, dy, w, h, yinc, xinc, intersect](const GSOffset& dpo, const GSOffset& spo, auto&& pxCopyFn)
	{
		int _sy = sy, _dy = dy; // Faster with local copied variables, compiler optimizations are dumb
		if (xinc > 0)
		{
			const int page_width = GSLocalMemory::m_psm[m_env.BITBLTBUF.DPSM].pgs.x;
			const int page_height = GSLocalMemory::m_psm[m_env.BITBLTBUF.DPSM].pgs.y;
			const int xpage = sx & ~(page_width - 1);
			const int ypage = _sy & ~(page_height - 1);
			// Copying from itself to itself (rotating textures) used in Gitaroo Man stage 8
			// What probably happens is because the copy is buffered, the source stays just ahead of the destination.
			// No need to do all this if the copy source/destination don't intersect, however.
			if (intersect && sbp == dbp && (((_sy < _dy) && ((ypage + page_height) > _dy)) || ((sx < dx) && ((xpage + page_width) > dx))))
			{
				int starty = (yinc > 0) ? 0 : h-1;
				int endy = (yinc > 0) ? h : -1;
				int y_inc = yinc;

				if (((_sy < _dy) && ((ypage + page_height) > _dy)) && yinc > 0)
				{
					_sy += h-1;
					_dy += h-1;
					starty = h-1;
					endy = -1;
					y_inc = -y_inc;
				}

				for (int y = starty; y != endy; y+= y_inc, _sy += y_inc, _dy += y_inc)
				{
					GSOffset::PAHelper s = spo.paMulti(0, _sy);
					GSOffset::PAHelper d = dpo.paMulti(0, _dy);

					if (((sx < dx) && ((xpage + page_width) > dx)))
					{
						for (int x = w - 1; x >= 0; x--)
						{
							pxCopyFn(d.value((dx + x) & 2047), s.value((sx + x) & 2047));
						}
					}
					else
					{
						for (int x = 0; x < w; x++)
						{
							pxCopyFn(d.value((dx + x) & 2047), s.value((sx + x) & 2047));
						}
					}
				}
			}
			else
			{
				for (int y = 0; y < h; y++, _sy += yinc, _dy += yinc)
				{
					GSOffset::PAHelper s = spo.paMulti(0, _sy);
					GSOffset::PAHelper d = dpo.paMulti(0, _dy);

					for (int x = 0; x < w; x++)
					{
						pxCopyFn(d.value((dx + x) & 2047), s.value((sx + x) & 2047));
					}
				}
			}
		}
		else
		{
			for (int y = 0; y < h; y++, _sy += yinc, _dy += yinc)
			{
				GSOffset::PAHelper s = spo.paMulti(0, _sy);
				GSOffset::PAHelper d = dpo.paMulti(0, _dy);

				for (int x = 0; x < w; x++)
				{
					pxCopyFn(d.value((dx - x) & 2047), s.value((sx - x) & 2047));
				}
			}
		}
	};

	if (spsm.trbpp == dpsm.trbpp && spsm.trbpp >= 16)
	{
		if (spsm.trbpp == 32)
		{
			u32* vm = m_mem.vm32();
			copy(dpo.assertSizesMatch(GSLocalMemory::swizzle32), spo.assertSizesMatch(GSLocalMemory::swizzle32), [vm](u32 doff, u32 soff)
			{
				vm[doff] = vm[soff];
			});
		}
		else if (spsm.trbpp == 24)
		{
			u32* vm = m_mem.vm32();
			copy(dpo.assertSizesMatch(GSLocalMemory::swizzle32), spo.assertSizesMatch(GSLocalMemory::swizzle32), [vm](u32 doff, u32 soff)
			{
				vm[doff] = (vm[doff] & 0xff000000) | (vm[soff] & 0x00ffffff);
			});
		}
		else // if (spsm.trbpp == 16)
		{
			u16* vm = m_mem.vm16();
			copy(dpo.assertSizesMatch(GSLocalMemory::swizzle16), spo.assertSizesMatch(GSLocalMemory::swizzle16), [vm](u32 doff, u32 soff)
			{
				vm[doff] = vm[soff];
			});
		}
	}
	else if (m_env.BITBLTBUF.SPSM == PSMT8 && m_env.BITBLTBUF.DPSM == PSMT8)
	{
		u8* vm = m_mem.m_vm8;
		copy(GSOffset::fromKnownPSM(dbp, dbw, PSMT8), GSOffset::fromKnownPSM(sbp, sbw, PSMT8), [vm](u32 doff, u32 soff)
		{
			vm[doff] = vm[soff];
		});
	}
	else if (m_env.BITBLTBUF.SPSM == PSMT4 && m_env.BITBLTBUF.DPSM == PSMT4)
	{
		copy(GSOffset::fromKnownPSM(dbp, dbw, PSMT4), GSOffset::fromKnownPSM(sbp, sbw, PSMT4), [&](u32 doff, u32 soff)
		{
			m_mem.WritePixel4(doff, m_mem.ReadPixel4(soff));
		});
	}
	else
	{
		copy(dpo, spo, [&](u32 doff, u32 soff)
		{
			(m_mem.*dpsm.wpa)(doff, (m_mem.*spsm.rpa)(soff));
		});
	}

	m_env.TRXDIR.XDIR = 3;
}

void GSState::SoftReset(u32 mask)
{
	if (mask & 1)
	{
		memset(&m_path[0], 0, sizeof(GIFPath));
		memset(&m_path[3], 0, sizeof(GIFPath));
	}

	if (mask & 2)
		memset(&m_path[1], 0, sizeof(GIFPath));

	if (mask & 4)
		memset(&m_path[2], 0, sizeof(GIFPath));

	m_env.TRXDIR.XDIR = 3; //-1 ; set it to invalid value

	m_q = 1.0f;
}

void GSState::ReadFIFO(u8* mem, int size)
{
	size *= 16;

	Read(mem, size);

#if !defined(PCSX2_GS_RENDERER_PROBE)
	// (AI-assisted) GS dump recording is not included in the isolated renderer probe.
	if (m_dump)
		m_dump->ReadFIFO(size / 16);
#endif
}

#if defined(PCSX2_PS4)
std::atomic<u32> g_forja_reads_apart{0}; // the "GS dos hilos" line (ee_apart)

// 458 in the app: the picture from the GS memory as it is now, whole at its first piece, in a buffer of the EE's own. 481: and again at each
// TRXDIR of a download (g_forja_downloads, Gif_Unit.cpp): what a game left of the one before (a rectangle that isn't a whole number of
// qwords, a DMA shorter than it, a state loaded halfway) was given as the start of the next one.
void GSState::ForjaReadApart(u8* mem, int len, GIFRegBITBLTBUF BITBLTBUF, GIFRegTRXPOS TRXPOS, GIFRegTRXREG TRXREG)
{
	static u8* s_buff = nullptr; // only the EE's thread reads
	static int s_room = 0, s_at = 0, s_total = 0;
	static u64 s_key[4] = {};

	const u64 key[4] = {BITBLTBUF.U64, TRXPOS.U64, TRXREG.U64, g_forja_downloads.load(std::memory_order_relaxed)};
	if (s_at >= s_total || std::memcmp(key, s_key, sizeof(key)) != 0)
	{
		const int bits = static_cast<int>(TRXREG.RRW) * static_cast<int>(TRXREG.RRH) * GSLocalMemory::m_psm[BITBLTBUF.SPSM].trbpp;
		const int total = std::min((bits + 7) >> 3, 1024 * 1024 * 4);
		const int room = (total + 15) & ~15;
		if (total <= 0)
			return;
		if (room > s_room)
		{
			u8* const buff = static_cast<u8*>(_aligned_malloc(room, 32));
			if (!buff)
				return;
			_aligned_free(s_buff);
			s_buff = buff;
			s_room = room;
		}
		int x = TRXPOS.SSAX, y = TRXPOS.SSAY;
		m_mem.ReadImageX(x, y, s_buff, total, BITBLTBUF, TRXPOS, TRXREG);
		std::memcpy(s_key, key, sizeof(key));
		s_total = total;
		s_at = 0;
		g_forja_reads_apart.fetch_add(1, std::memory_order_relaxed);
	}
	len = std::min(len, s_total - s_at);
	std::memcpy(mem, s_buff + s_at, len);
	s_at += len;
}
#endif

void GSState::ReadLocalMemoryUnsync(u8* mem, int qwc, GIFRegBITBLTBUF BITBLTBUF, GIFRegTRXPOS TRXPOS, GIFRegTRXREG TRXREG)
{
#if defined(PCSX2_PS4)
	ForjaGsDos::g_ee_reads.store(true, std::memory_order_relaxed); // 335
#endif
	const int w = TRXREG.RRW;
	const int h = TRXREG.RRH;

	const u16 bpp = GSLocalMemory::m_psm[BITBLTBUF.SPSM].trbpp;

#if defined(PCSX2_PS4)
	// 458 in the app: m_tr belongs to the GS thread, which is behind: usually it isn't at this read's TRXDIR yet, and m_tr is some upload's.
	// Moving its counters from here (the EE's thread) made that upload start late, end early, be dropped (start past a total of 0: XDIR 3)
	// or get the GS memory's bytes over its own. Guitar Hero III: some 20 a second ("GS en dos hilos" comparing, 2026-12-23).
	// 481: always, not only with the GS thread behind (m_tr.write): once it's past the TRXDIR, m_tr is empty (total 0), nothing was read
	// and the game got the bytes of the last upload that went through m_tr.buff.
	ForjaReadApart(mem, qwc * 16, BITBLTBUF, TRXPOS, TRXREG);
	return;
#endif

	GSTransferBuffer tb;

	if(m_tr.end >= m_tr.total || m_tr.write == true)
		tb.Init(TRXPOS, TRXREG, BITBLTBUF, false);

	int len = qwc * 16;
	if (!tb.Update(w, h, bpp, len))
		return;

	if (m_tr.start == 0)
	{
		m_mem.ReadImageX(tb.x, tb.y, m_tr.buff, m_tr.total, BITBLTBUF, TRXPOS, TRXREG);
		m_tr.start += m_tr.total;
	}

	if ((m_tr.end + len) > m_mem.m_vmsize)
	{
		const int masked_end = m_tr.end & 0x3FFFFF; // 4mb.
		const int first_transfer = m_mem.m_vmsize - masked_end;
		const int second_transfer = len - first_transfer;
		memcpy(mem, &m_tr.buff[masked_end], first_transfer);
		memcpy(&mem[first_transfer], &m_tr.buff, second_transfer);
		m_tr.end += len;
	}
	else
	{
		memcpy(mem, &m_tr.buff[m_tr.end], len);
		m_tr.end += len;
	}
}

void GSState::PurgeTextureCache(bool sources, bool targets, bool hash_cache)
{
}

void GSState::ReadbackTextureCache()
{
}

template void GSState::Transfer<0>(const u8* mem, u32 size);
template void GSState::Transfer<1>(const u8* mem, u32 size);
template void GSState::Transfer<2>(const u8* mem, u32 size);
template void GSState::Transfer<3>(const u8* mem, u32 size);

template <int index>
void GSState::Transfer(const u8* mem, u32 size)
{
	const u8* start = mem;

	GIFPath& path = m_path[index];
#if defined(PCSX2_PS4)
	const bool regs_at_once = g_forja_gs_regs.load(std::memory_order_relaxed) != 0;
#endif

	while (size > 0)
	{
		if (path.nloop == 0)
		{
#if defined(PCSX2_PS4)
			if constexpr (index == 3) // 585 in the app
			{
				if (ForjaHechos::Is(mem))
				{
#if !defined(PCSX2_GS_RENDERER_PROBE)
					if (m_dump && mem > start) [[unlikely]]
						m_dump->Transfer(index, start, mem - start);
#endif
					const u32 qwc = ForjaMade(mem, size);
					mem += qwc * sizeof(GIFPackedReg);
					size -= qwc;
					start = mem;
					continue;
				}
				// "Registros de una vez": a tag of registers by their address alone, all of them there (one before each strip, with its texture: half
				// of the tags): straight to them. The tag stays as SetTag and the loop below would leave it.
				u64 tag;
				std::memcpy(&tag, mem, 8);
				const u32 loops = static_cast<u32>(tag & 0x7fff);
				if ((tag & (0xfull << 60 | 3ull << 58 | 1ull << 46)) == 1ull << 60 && (mem[8] & 15) == GIF_REG_A_D && loops != 0 && size > loops && regs_at_once)
				{
					if ((loops == 3 ? (mem[24] & 0x7F) == GIF_A_D_REG_TRXPOS : loops == 4 && (mem[24] & 0x7F) == GIF_A_D_REG_BITBLTBUF) &&
						g_forja_gs_whole.load(std::memory_order_relaxed) != 0) // 593
					{
						if (const u32 qwc = ForjaUploads(mem, size, path); qwc != 0) [[likely]]
						{
							mem += qwc * sizeof(GIFPackedReg);
							size -= qwc;
							continue;
						}
					}
					path.tag.U64[0] = tag;
					path.nreg = 1;
					path.reg = 0;
					path.type = GIFPath::TYPE_ADONLY;
					path.regs = GSVector4i::cxpr8(GIF_REG_A_D, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0);
					m_q = 1.0f;
					size -= 1 + loops;
					const u8* const end = mem + (1 + loops) * sizeof(GIFPackedReg);
					do
					{
						mem += sizeof(GIFPackedReg);
						const GIFPackedReg* const r = reinterpret_cast<const GIFPackedReg*>(mem);
						(this->*m_fpGIFRegHandlers[r->A_D.ADDR & 0x7F])(&r->r);
					} while (mem + sizeof(GIFPackedReg) != end);
					mem = end;
					continue;
				}
			}
#endif
			path.SetTag(mem);

			mem += sizeof(GIFTag);
			size--;

			// eeuser 7.2.2. GIFtag:
			// "... when NLOOP is 0, the GIF does not output anything, and values other than the EOP field are disregarded."
			if (path.nloop > 0)
			{
				m_q = 1.0f;

				// ASSERT(!(path.tag.PRE && path.tag.FLG == GIF_FLG_REGLIST)); // kingdom hearts

				if (path.tag.PRE && path.tag.FLG == GIF_FLG_PACKED)
					ApplyPRIM(path.tag.PRIM);
			}
		}
		else
		{
			u32 total;

			switch (path.tag.FLG)
			{
				case GIF_FLG_PACKED:
					// get to the start of the loop
					if (path.reg != 0) [[unlikely]]
					{
#if defined(PCSX2_PS4)
						g_forja_gif_cut[0]++;
						g_forja_gif_cut[1] += path.type == GIFPath::TYPE_STQRGBAXYZF2 || path.type == GIFPath::TYPE_STQRGBAXYZ2;
#endif
						do
						{
							(this->*m_fpGIFPackedRegHandlers[path.GetReg()])((GIFPackedReg*)mem);

							mem += sizeof(GIFPackedReg);
							size--;
						} while (path.StepReg() && size > 0 && path.reg != 0);
						// The tag or the piece ended in there (a DIRECT comes cut wherever the chain's tags are, 344 in the app): below, a count
						// of 0 would go round all of them, out of the packet.
						if (path.nloop == 0 || size == 0) [[unlikely]]
						{
#if defined(PCSX2_PS4)
							g_forja_gif_cut[2]++;
#endif
							break;
						}
					}

					// all data available? usually is

					total = path.nloop * path.nreg;

					if (size >= total)
					{
						size -= total;

						switch (path.type)
						{
							case GIFPath::TYPE_UNKNOWN:
							{
								if (path.nreg <= 8 && g_forja_gs_lotes.load(std::memory_order_relaxed)) // 574 in the app (ForjaLotes.inl)
								{
									const u64 regs = path.regs.U64[0];
									if (m_forja_format.regs != regs || m_forja_format.of != path.nreg) [[unlikely]]
										ForjaFormatOf(regs, path.nreg, m_forja_format);
									if (m_forja_format.sprites != 0 && ForjaSprites(reinterpret_cast<const GIFPackedReg*>(mem), path.nloop, m_forja_format.sprites)) // 585
									{
										mem += total * sizeof(GIFPackedReg);
										break;
									}
									if (m_forja_format.good && m_fpForjaVerticesNow[0]) [[likely]]
									{
										const ForjaFormat f = m_forja_format;
										(this->*m_fpForjaVerticesNow[f.f2])(reinterpret_cast<const GIFPackedReg*>(mem), path.nloop * f.times, f);
										mem += total * sizeof(GIFPackedReg);
										break;
									}
								}
								u32 reg = 0;

								do
								{
									(this->*m_fpGIFPackedRegHandlers[path.GetReg(reg++)])((GIFPackedReg*)mem);

									mem += sizeof(GIFPackedReg);

									reg = reg & ((int)(reg - path.nreg) >> 31); // resets reg back to 0 when it becomes equal to path.nreg
								} while (--total > 0);
							}
							break;
							case GIFPath::TYPE_ADONLY: // very common
								do
								{
									(this->*m_fpGIFRegHandlers[((GIFPackedReg*)mem)->A_D.ADDR & 0x7F])(&((GIFPackedReg*)mem)->r);

									mem += sizeof(GIFPackedReg);
								} while (--total > 0);

								break;
							case GIFPath::TYPE_STQRGBAXYZF2: // majority of the vertices are formatted like this
								(this->*m_fpGIFPackedRegHandlersC[GIF_REG_STQRGBAXYZF2])((GIFPackedReg*)mem, total);

								mem += total * sizeof(GIFPackedReg);

								break;
							case GIFPath::TYPE_STQRGBAXYZ2:
								(this->*m_fpGIFPackedRegHandlersC[GIF_REG_STQRGBAXYZ2])((GIFPackedReg*)mem, total);

								mem += total * sizeof(GIFPackedReg);

								break;
							default:
								ASSUME(0);
						}

						path.nloop = 0;
					}
					else
					{
						do
						{
							(this->*m_fpGIFPackedRegHandlers[path.GetReg()])((GIFPackedReg*)mem);

							mem += sizeof(GIFPackedReg);
							size--;
						} while (path.StepReg() && size > 0);
					}

					break;
				case GIF_FLG_REGLIST:
					// TODO: do it similar to packed operation

					size *= 2;

					do
					{
						(this->*m_fpGIFRegHandlers[path.GetReg() & 0x7F])((GIFReg*)mem);

						mem += sizeof(GIFReg);
						size--;
					} while (path.StepReg() && size > 0);

					if (size & 1)
						mem += sizeof(GIFReg);

					size /= 2;

					break;
				case GIF_FLG_IMAGE2:
					// hmmm
					// Fall through here fixes a crash in Wallace and Gromit Project Zoo
					// and according to Pseudonym we shouldn't even land in this code. So hmm indeed. (rama)
				case GIF_FLG_IMAGE:
				{
					const int len = (int)std::min(size, path.nloop);

					switch (m_env.TRXDIR.XDIR)
					{
					case 0:
						Write(mem, len * 16);
						break;
					case 2:
#if defined(PCSX2_PS4)
						if (m_forja_role != ForjaNone) [[unlikely]] // 335: "GS en dos hilos"
							ForjaNoteMove();
#endif
						Move();
						break;
					default: // 1 and 3
						// 1 is invalid because downloads can only be done
						// with a reverse fifo operation (vif)
						// 3 is spec prohibited, it's behavior is not known
						// lets do nothing for now
						break;
					}

					mem += len * 16;
					path.nloop -= len;
					size -= len;

					break;
				}
				default:
					ASSUME(0);
			}
		}

		if (index == 0)
		{
			if (path.tag.EOP && path.nloop == 0)
				break;
		}
	}

#if !defined(PCSX2_GS_RENDERER_PROBE)
	if (m_dump && mem > start)
		m_dump->Transfer(index, start, mem - start);
#endif

	if (index == 0)
	{
		if (size == 0 && path.nloop > 0)
		{
			// Hackfix for BIOS, which sends an incomplete packet when it does an XGKICK without
			// having an EOP specified anywhere in VU1 memory.  Needed until PCSX2 is fixed to
			// handle it more properly (ie, without looping infinitely).

			path.nloop = 0;
		}
	}
}

template <class T>
static void WriteState(u8*& dst, T* src, size_t len = sizeof(T))
{
	memcpy(dst, src, len);
	dst += len;
}

template <class T>
static void ReadState(T* dst, u8*& src, size_t len = sizeof(T))
{
	memcpy(dst, src, len);
	src += len;
}

int GSState::Freeze(freezeData* fd, bool sizeonly)
{
	const u32 version = STATE_VERSION;
	if (sizeonly)
	{
		fd->size = GetSaveStateSize(version);
		return 0;
	}

	if (!fd->data || fd->size < GetSaveStateSize(version))
		return -1;

	Flush(GSFlushReason::SAVESTATE);

	// 413 in the app: always (upstream only with the option): what the graphics card drew goes into the state too (GSTextureCache::ReadbackAll).
	ReadbackTextureCache();

	u8* data = fd->data;

	WriteState(data, &version);
	WriteState(data, &m_env.PRIM);
	WriteState(data, &m_env.PRMODECONT);
	WriteState(data, &m_env.TEXCLUT);
	WriteState(data, &m_env.SCANMSK);
	WriteState(data, &m_env.TEXA);
	WriteState(data, &m_env.FOGCOL);
	WriteState(data, &m_env.DIMX);
	WriteState(data, &m_env.DTHE);
	WriteState(data, &m_env.COLCLAMP);
	WriteState(data, &m_env.PABE);
	WriteState(data, &m_env.BITBLTBUF);
	WriteState(data, &m_env.TRXDIR);
	WriteState(data, &m_env.TRXPOS);
	WriteState(data, &m_env.TRXREG);
	WriteState(data, &m_env.TRXREG); // obsolete

	for (int i = 0; i < 2; i++)
	{
		WriteState(data, &m_env.CTXT[i].XYOFFSET);
		WriteState(data, &m_env.CTXT[i].TEX0);
		WriteState(data, &m_env.CTXT[i].TEX1);
		WriteState(data, &m_env.CTXT[i].CLAMP);
		WriteState(data, &m_env.CTXT[i].MIPTBP1);
		WriteState(data, &m_env.CTXT[i].MIPTBP2);
		WriteState(data, &m_env.CTXT[i].SCISSOR);
		WriteState(data, &m_env.CTXT[i].ALPHA);
		WriteState(data, &m_env.CTXT[i].TEST);
		WriteState(data, &m_env.CTXT[i].FBA);
		WriteState(data, &m_env.CTXT[i].FRAME);
		WriteState(data, &m_env.CTXT[i].ZBUF);
	}

	WriteState(data, &m_v.RGBAQ);
	WriteState(data, &m_v.ST);
	WriteState(data, &m_v.UV);
	WriteState(data, &m_v.FOG);
	WriteState(data, &m_v.XYZ);
	data += sizeof(GIFReg); // obsolite
	WriteState(data, &m_tr.x);
	WriteState(data, &m_tr.y);
	// Version 9 up.
	WriteState(data, &m_tr.w);
	WriteState(data, &m_tr.h);
	WriteState(data, &m_tr.m_blit);
	WriteState(data, &m_tr.m_pos);
	WriteState(data, &m_tr.m_reg);
	WriteState(data, &m_tr.rect);
	WriteState(data, &m_tr.total);
	WriteState(data, &m_tr.start);
	WriteState(data, &m_tr.end);
	WriteState(data, &m_tr.write);
	// End of version 9 changes.
	ForjaSubidas::NeedAll(); // 590
	WriteState(data, m_mem.m_vm8, m_mem.m_vmsize);

	for (GIFPath& path : m_path)
	{
		path.tag.NREG = path.nreg;
		path.tag.NLOOP = path.nloop;
		path.tag.REGS = 0;

		for (size_t j = 0; j < std::size(path.regs.U8); j++)
		{
			path.tag.U32[2 + (j >> 3)] |= path.regs.U8[j] << ((j & 7) << 2);
		}

		WriteState(data, &path.tag);
		WriteState(data, &path.reg);
	}

	WriteState(data, &m_q);

	return 0;
}

int GSState::Defrost(const freezeData* fd)
{
#if defined(PCSX2_PS4)
	g_forja_downloads.fetch_add(1, std::memory_order_relaxed); // 481 in the app: a read halfway when it was saved starts again
#endif
	if (!fd || !fd->data || fd->size == 0)
		return -1;

	u8* data = fd->data;

	u32 version;

	ReadState(&version, data);

	if (fd->size < GetSaveStateSize(version))
		return -1;

	if (version > STATE_VERSION)
	{
		Console.Error("GS: Savestate version is incompatible.  Load aborted.");
		return -1;
	}

	Flush(GSFlushReason::LOADSTATE);

	Reset(true);

	ReadState(&m_env.PRIM, data);

	if (version <= 6)
		data += sizeof(GIFRegPRMODE);

	ReadState(&m_env.PRMODECONT, data);
	ReadState(&m_env.TEXCLUT, data);
	ReadState(&m_env.SCANMSK, data);
	ReadState(&m_env.TEXA, data);
	ReadState(&m_env.FOGCOL, data);
	ReadState(&m_env.DIMX, data);
	ReadState(&m_env.DTHE, data);
	ReadState(&m_env.COLCLAMP, data);
	ReadState(&m_env.PABE, data);
	ReadState(&m_env.BITBLTBUF, data);
	ReadState(&m_env.TRXDIR, data);
	ReadState(&m_env.TRXPOS, data);
	ReadState(&m_env.TRXREG, data);
	ReadState(&m_env.TRXREG, data); // obsolete

	for (int i = 0; i < 2; i++)
	{
		ReadState(&m_env.CTXT[i].XYOFFSET, data);
		ReadState(&m_env.CTXT[i].TEX0, data);
		ReadState(&m_env.CTXT[i].TEX1, data);

		if (version <= 6)
			data += sizeof(GIFRegTEX2);

		ReadState(&m_env.CTXT[i].CLAMP, data);
		ReadState(&m_env.CTXT[i].MIPTBP1, data);
		ReadState(&m_env.CTXT[i].MIPTBP2, data);
		ReadState(&m_env.CTXT[i].SCISSOR, data);
		ReadState(&m_env.CTXT[i].ALPHA, data);
		ReadState(&m_env.CTXT[i].TEST, data);
		ReadState(&m_env.CTXT[i].FBA, data);
		ReadState(&m_env.CTXT[i].FRAME, data);
		ReadState(&m_env.CTXT[i].ZBUF, data);

		m_env.CTXT[i].XYOFFSET.OFX &= 0xffff;
		m_env.CTXT[i].XYOFFSET.OFY &= 0xffff;

		if (version <= 4)
			data += sizeof(u32) * 7; // skip
	}

	ReadState(&m_v.RGBAQ, data);
	ReadState(&m_v.ST, data);
	ReadState(&m_v.UV, data);
	ReadState(&m_v.FOG, data);
	ReadState(&m_v.XYZ, data);
	data += sizeof(GIFReg); // obsolite
	ReadState(&m_tr.x, data);
	ReadState(&m_tr.y, data);

	if (version >= 9)
	{
		ReadState(&m_tr.w, data);
		ReadState(&m_tr.h, data);
		ReadState(&m_tr.m_blit, data);
		ReadState(&m_tr.m_pos, data);
		ReadState(&m_tr.m_reg, data);
		ReadState(&m_tr.rect, data);
		ReadState(&m_tr.total, data);
		ReadState(&m_tr.start, data);
		ReadState(&m_tr.end, data);
		ReadState(&m_tr.write, data);
		// 671 in the app: places in its buffer, of 4 MB. Out of it, a damaged state: that transfer isn't there.
		constexpr int fits = 1024 * 1024 * 4;
		if (m_tr.total < 0 || m_tr.total > fits || m_tr.end < 0 || m_tr.end > m_tr.total || m_tr.start < 0 || m_tr.start > m_tr.end || m_tr.w < 0 ||
			m_tr.w > 4096 || m_tr.h < 0 || m_tr.h > 4096)
			m_tr.total = m_tr.start = m_tr.end = m_tr.w = m_tr.h = 0;
	}
	else
	{
		m_tr.w = m_env.TRXREG.RRW;
		m_tr.h = m_env.TRXREG.RRH;
		m_tr.m_blit = m_env.BITBLTBUF;
		m_tr.m_pos = m_env.TRXPOS;
		m_tr.m_reg = m_env.TRXREG;
		// Assume the last transfer was a write (but nuke it).
		m_tr.rect = GSVector4i(m_env.TRXPOS.DSAX, m_env.TRXPOS.DSAY, m_env.TRXPOS.DSAX + m_tr.w, m_env.TRXPOS.DSAY + m_tr.h);
		m_tr.total = 0;
		m_tr.start = 0;
		m_tr.end = 0;
		m_tr.write = true;
	}

	ForjaSubidas::NeedAll(); // 590: nothing of before on top of the state's
	ReadState(m_mem.m_vm8, data, m_mem.m_vmsize);
	ForjaDibujado::Cero(); // the state's is the same for all
	ForjaClearOnce::Reset(); // 378 in the app

	for (GIFPath& path : m_path)
	{
		ReadState(&path.tag, data);
		ReadState(&path.reg, data);

		path.SetTag(&path.tag); // expand regs
	}

	ReadState(&m_q, data);

	m_prev_env = m_env;
	PRIM = &m_env.PRIM;

	UpdateContext();

	UpdateVertexKick();

	for (u32 i = 0; i < 2; i++)
	{
		m_env.CTXT[i].UpdateScissor();

		m_env.CTXT[i].offset.fb = m_mem.GetOffset(m_env.CTXT[i].FRAME.Block(), m_env.CTXT[i].FRAME.FBW, m_env.CTXT[i].FRAME.PSM);
		m_env.CTXT[i].offset.zb = m_mem.GetOffset(m_env.CTXT[i].ZBUF.Block(), m_env.CTXT[i].FRAME.FBW, m_env.CTXT[i].ZBUF.PSM);
		m_env.CTXT[i].offset.fzb4 = m_mem.GetPixelOffset4(m_env.CTXT[i].FRAME, m_env.CTXT[i].ZBUF);
	}

	UpdateScissor();

	// Force CLUT to be reloaded.
	m_mem.m_clut.Reset();
	(PRIM->CTXT == 0) ? ApplyTEX0<0>(m_context->TEX0) : ApplyTEX0<1>(m_context->TEX0);

	g_perfmon.SetFrame(0);

	ResetPCRTC();

	return 0;
}

//

void GSState::UpdateContext()
{
	const bool ctx_switch = (m_context != &m_draw_env->CTXT[PRIM->CTXT]);

	if (ctx_switch)
		GL_REG("Context Switch %d", PRIM->CTXT);

	m_context = const_cast<GSDrawingContext*>(&m_draw_env->CTXT[PRIM->CTXT]);

	UpdateScissor();
}

void GSState::UpdateScissor()
{
	m_xyof = m_context->scissor.xyof;
	m_scissor_invalid = m_context->scissor.in.rempty();
}

void GSState::UpdateVertexKick()
{
	const u32 prim = PRIM->PRIM;
	if (prim == m_forja_kick) // 585 in the app: they're there (each strip says its PRIM, and it's always a strip)
		return;
	m_forja_kick = prim;

	m_fpGIFPackedRegHandlers[GIF_REG_XYZF2] = m_fpGIFPackedRegHandlerXYZ[prim][0];
	m_fpGIFPackedRegHandlers[GIF_REG_XYZF3] = m_fpGIFPackedRegHandlerXYZ[prim][1];
	m_fpGIFPackedRegHandlers[GIF_REG_XYZ2] = m_fpGIFPackedRegHandlerXYZ[prim][2];
	m_fpGIFPackedRegHandlers[GIF_REG_XYZ3] = m_fpGIFPackedRegHandlerXYZ[prim][3];

	m_fpGIFRegHandlers[GIF_A_D_REG_XYZF2] = m_fpGIFRegHandlerXYZ[prim][0];
	m_fpGIFRegHandlers[GIF_A_D_REG_XYZF3] = m_fpGIFRegHandlerXYZ[prim][1];
	m_fpGIFRegHandlers[GIF_A_D_REG_XYZ2] = m_fpGIFRegHandlerXYZ[prim][2];
	m_fpGIFRegHandlers[GIF_A_D_REG_XYZ3] = m_fpGIFRegHandlerXYZ[prim][3];

	m_fpGIFPackedRegHandlersC[GIF_REG_STQRGBAXYZF2] = m_fpGIFPackedRegHandlerSTQRGBAXYZF2[prim];
	m_fpGIFPackedRegHandlersC[GIF_REG_STQRGBAXYZ2] = m_fpGIFPackedRegHandlerSTQRGBAXYZ2[prim];
	m_fpForjaVerticesNow[0] = m_fpForjaVertices[prim][0]; // 574 in the app
	m_fpForjaVerticesNow[1] = m_fpForjaVertices[prim][1];
}

static void GrowBuffer(void** pbuff, size_t old_size, size_t new_size, bool vertices)
{
	void* new_buff = _aligned_malloc(new_size, 32);
	if (!new_buff)
	{
		Console.Error("GS: failed to allocate %zu bytes for %s.", new_size, vertices ? "vertices" : "indices");
		pxFailRel("Memory allocation failed");
	}
	if (*pbuff)
	{
		if (old_size)
		{
			std::memcpy(new_buff, *pbuff, old_size);
		}
		_aligned_free(*pbuff);
	}
	*pbuff = new_buff;
}

template <typename T>
static void GrowBuffer(T** pbuff, size_t old_count, size_t new_count)
{
	static_assert(std::is_same_v<T, GSVertex> || std::is_same_v<T, u16>, "For use with indices or vertices");
	GrowBuffer(reinterpret_cast<void**>(pbuff), old_count * sizeof(T), new_count * sizeof(T), std::is_same_v<T, GSVertex>);
}

void GSState::GrowVertexBuffer()
{
#if defined(PCSX2_PS4)
	if (m_forja_in_place && ForjaVerticesGrow()) // 579
		return;
	ForjaOwnVertices(); // 588
#endif
	const u32 maxcount = std::max<u32>(m_max_vertex_count * 3 / 2, 10000);
	const u32 new_vertex_count = maxcount;
	const u32 new_index_count = maxcount * 6; // Worst case index list is a list of points with vs expansion, 6 indices per point

	for (GSVertexBuff& buf : m_vertex_buffers)
	{
		GrowBuffer(&buf.buff, buf.tail, new_vertex_count);
		GrowBuffer(&buf.buff_copy, 0, new_vertex_count);
	}
	for (GSIndexBuff& buf : m_index_buffers)
		GrowBuffer(&buf.buff, buf.tail, new_index_count);
	GrowBuffer(&m_draw_vertex.buff, m_vertex->tail, new_vertex_count);
	GrowBuffer(&m_draw_index.buff, m_index->tail, new_index_count);

	m_max_vertex_count = maxcount - 3; // -3 to have some space at the end of the buffer before DrawingKick can grow it
}

// For returning order of vertices to form a right triangle
struct TriangleOrdering
{
	// Describes a right triangle laid out in one of the following orientations
	// b   c | c  b | a     |     a
	// a     |    a | b   c | c   b
	u32 a; // Same x as b
	u32 b; // Same x as a, same y as c
	u32 c; // Same y as b
};

struct alignas(2) TriangleOrderingBC
{
	u8 b;
	u8 c;
};

alignas(16) static constexpr TriangleOrderingBC triangle_order_lut[6] =
{
		TriangleOrderingBC{/*a=0,*/ 1, 2},
		TriangleOrderingBC{/*a=0,*/ 2, 1},
		TriangleOrderingBC{/*a=1,*/ 0, 2},
		TriangleOrderingBC{/*a=1,*/ 2, 0},
		TriangleOrderingBC{/*a=2,*/ 0, 1},
		TriangleOrderingBC{/*a=2,*/ 1, 0},
};

// Helper struct for IsTriangleRight and AreTrianglesRight
static constexpr u8 TriangleFinalCmp(u8 value) { return value & 3; }

static constexpr TriangleOrdering TriangleFinalOrder(u8 value)
{
	u32 order = static_cast<u32>(value) >> 2;
	TriangleOrderingBC bc = triangle_order_lut[order];
	return {order >> 1, bc.b, bc.c};
}

// Helper table for IsTriangleRight/AreTrianglesRight functions
static constexpr u8 triangle_comparison_lut[16] =
	{
		0 | (0 << 2), // 0000 => None equal, no sprite possible
		2 | (0 << 2), // 0001 => x0 = x1, requires y1 = y2
		1 | (5 << 2), // 0010 => y0 = y1, requires x1 = x2
		2 | (0 << 2), // 0011 => x0 = x1, y0 = y1, (no area) requires x1 = x2 or y1 = y2
		2 | (1 << 2), // 0100 => x0 = x2, requires y1 = y2
		2 | (0 << 2), // 0101 => x0 = x1, x0 = x2, (no area) requires y1 = y2
		0 | (4 << 2), // 0110 => y0 = y1, x0 = x2, requires nothing
		0 | (4 << 2), // 0111 => x0 = y1, y0 = y1, x0 = x2, (no area) requires nothing
		1 | (3 << 2), // 1000 => y0 = y2, requires x1 = x2
		0 | (2 << 2), // 1001 => x0 = x1, y0 = y2, requires nothing
		1 | (3 << 2), // 1010 => y0 = y1, y0 = y2, (no area) requires x1 = x2
		0 | (2 << 2), // 1011 => x0 = x1, y0 = y1, y0 = y2, (unlikely) requires nothing
		2 | (1 << 2), // 1100 => x0 = x2, y0 = y2, (no area) requires x1 = x2 or y1 = y2
		0 | (2 << 2), // 1101 => x0 = x1, x0 = x2, y0 = y2, (no area) requires nothing
		0 | (4 << 2), // 1110 => y0 = y1, x0 = x2, y0 = y2, (no area) requires nothing
		0 | (2 << 2), // 1111 => x0 = x1, y0 = y1, x0 = x2, y0 = y2, (no area) requires nothing
};

// Determines ordering of two triangles in parallel if both are right.
// More efficient than calling IsTriangleRight twice.
template <u32 tme, u32 fst>
__forceinline bool AreTrianglesRight(const GSVertex* RESTRICT vin, const u16* RESTRICT index0, const u16* RESTRICT index1,
	TriangleOrdering* out_triangle0, TriangleOrdering* out_triangle1)
{
	GSVector4i mask;
	if (tme && fst)
	{
		// Compare xy and uv together
		mask = GSVector4i::cxpr8(
			(s8)0, (s8)1, (s8)8, (s8)9,
			(s8)2, (s8)3, (s8)10, (s8)11,
			(s8)0, (s8)1, (s8)8, (s8)9,
			(s8)2, (s8)3, (s8)10, (s8)11);
	}
	else
	{
		// ignore uv, compare st instead later
		mask = GSVector4i::cxpr8(
			(s8)0, (s8)1, (s8)0x80, (s8)0x80,
			(s8)2, (s8)3, (s8)0x80, (s8)0x80,
			(s8)0, (s8)1, (s8)0x80, (s8)0x80,
			(s8)2, (s8)3, (s8)0x80, (s8)0x80);
	}
	GSVector4i xy0 = GSVector4i(vin[index0[0]].m[1]).shuffle8(mask); // Triangle 0 vertex 0
	GSVector4i xy1 = GSVector4i(vin[index0[1]].m[1]).shuffle8(mask); // Triangle 0 vertex 1
	GSVector4i xy2 = GSVector4i(vin[index0[2]].m[1]).shuffle8(mask); // Triangle 0 vertex 2
	GSVector4i xy3 = GSVector4i(vin[index1[0]].m[1]).shuffle8(mask); // Triangle 1 vertex 0
	GSVector4i xy4 = GSVector4i(vin[index1[1]].m[1]).shuffle8(mask); // Triangle 1 vertex 1
	GSVector4i xy5 = GSVector4i(vin[index1[2]].m[1]).shuffle8(mask); // Triangle 1 vertex 2
	GSVector4i vcmp0 = xy0.eq32(xy1.upl64(xy2));
	GSVector4i vcmp1 = xy3.eq32(xy4.upl64(xy5));
	GSVector4i vcmp2 = xy1.upl64(xy4).eq32(xy2.upl64(xy5));
	if (tme && !fst)
	{
		// do the st comparisons
		GSVector4 st0 = GSVector4::cast(GSVector4i(vin[index0[0]].m[0]));
		GSVector4 st1 = GSVector4::cast(GSVector4i(vin[index0[1]].m[0]));
		GSVector4 st2 = GSVector4::cast(GSVector4i(vin[index0[2]].m[0]));
		GSVector4 st3 = GSVector4::cast(GSVector4i(vin[index1[0]].m[0]));
		GSVector4 st4 = GSVector4::cast(GSVector4i(vin[index1[1]].m[0]));
		GSVector4 st5 = GSVector4::cast(GSVector4i(vin[index1[2]].m[0]));

		vcmp0 = vcmp0 & GSVector4i::cast(st0.xyxy() == st1.upld(st2));
		vcmp1 = vcmp1 & GSVector4i::cast(st3.xyxy() == st4.upld(st5));
		vcmp2 = vcmp2 & GSVector4i::cast(st1.upld(st4) == st2.upld(st5));
	}
	int cmp0 = GSVector4::cast(vcmp0).mask();
	int cmp1 = GSVector4::cast(vcmp1).mask();
	int cmp2 = GSVector4::cast(vcmp2).mask();
	if (!cmp0 || !cmp1) // Either triangle 0 or triangle 1 isn't a right triangle
		return false;
	u8 triangle0cmp = triangle_comparison_lut[cmp0];
	u8 triangle1cmp = triangle_comparison_lut[cmp1];
	int required_cmp2 = TriangleFinalCmp(triangle0cmp) | (TriangleFinalCmp(triangle1cmp) << 2);
	if ((cmp2 & required_cmp2) != required_cmp2)
		return false;
	// Both t0 and t1 are right triangles!
	*out_triangle0 = TriangleFinalOrder(triangle0cmp);
	*out_triangle1 = TriangleFinalOrder(triangle1cmp);
	return true;
}

template <u32 tme, u32 fst>
__forceinline bool IsTriangleRight(const GSVertex* RESTRICT vin, const u16* RESTRICT index, TriangleOrdering* out_triangle)
{
	GSVector4i mask;
	if (tme && fst)
	{
		// Compare xy and uv together
		mask = GSVector4i::cxpr8(
			(s8)0, (s8)1, (s8)8, (s8)9,
			(s8)2, (s8)3, (s8)10, (s8)11,
			(s8)0, (s8)1, (s8)8, (s8)9,
			(s8)2, (s8)3, (s8)10, (s8)11);
	}
	else
	{
		// ignore uv, compare st instead later
		mask = GSVector4i::cxpr8(
			(s8)0, (s8)1, (s8)0x80, (s8)0x80,
			(s8)2, (s8)3, (s8)0x80, (s8)0x80,
			(s8)0, (s8)1, (s8)0x80, (s8)0x80,
			(s8)2, (s8)3, (s8)0x80, (s8)0x80);
	}
	GSVector4i xy0 = GSVector4i(vin[index[0]].m[1]).shuffle8(mask); // Triangle 0 vertex 0
	GSVector4i xy1 = GSVector4i(vin[index[1]].m[1]).shuffle8(mask); // Triangle 0 vertex 1
	GSVector4i xy2 = GSVector4i(vin[index[2]].m[1]).shuffle8(mask); // Triangle 0 vertex 2
	GSVector4i vcmp0 = xy0.eq32(xy1.upl64(xy2));
	GSVector4i vcmp1 = xy1.eq32(xy2); // ignore top 64 bits
	if (tme && !fst)
	{
		// do the st comparisons
		GSVector4 st0 = GSVector4::cast(GSVector4i(vin[index[0]].m[0]));
		GSVector4 st1 = GSVector4::cast(GSVector4i(vin[index[1]].m[0]));
		GSVector4 st2 = GSVector4::cast(GSVector4i(vin[index[2]].m[0]));

		vcmp0 = vcmp0 & GSVector4i::cast(st0.xyxy() == st1.upld(st2));
		vcmp1 = vcmp1 & GSVector4i::cast(st1 == st2); // ignore top 64 bits
	}
	int cmp0 = GSVector4::cast(vcmp0).mask();
	int cmp1 = GSVector4::cast(vcmp1).mask() & 0x3;
	if (!cmp0) // Either triangle 0 or triangle 1 isn't a right triangle
		return false;
	u8 trianglecmp = triangle_comparison_lut[cmp0];
	int required_cmp1 = TriangleFinalCmp(trianglecmp);
	if (cmp1 != required_cmp1)
		return false;
	// Both t0 and t1 are right triangles!
	*out_triangle = TriangleFinalOrder(trianglecmp);
	return true;
}

// Determines whether the triangle are right and form a quad
template <u32 tme, u32 fst>
__forceinline bool AreTrianglesQuad(const GSVertex* RESTRICT vin, const u16* RESTRICT index0, const u16* RESTRICT index1,
	TriangleOrdering* out_triangle0, TriangleOrdering* out_triangle1)
{
	if (!AreTrianglesRight<tme, fst>(vin, index0, index1, out_triangle0, out_triangle1))
		return false;

	// The two triangles are now laid out in one of these four orderings:
	// b   c | c  b | a     |     a
	// a     |    a | b   c | c   b
	// To form a quad we must have a0 == c1 and a1 == c0
	bool are_quad = vin[index0[out_triangle0->a]].XYZ.U32[0] == vin[index1[out_triangle1->c]].XYZ.U32[0] &&
	                vin[index0[out_triangle0->c]].XYZ.U32[0] == vin[index1[out_triangle1->a]].XYZ.U32[0];

	if (tme)
	{
		if (fst)
		{
			const u32 uv_a0 = vin[index0[out_triangle0->a]].UV;
			const u32 uv_c0 = vin[index0[out_triangle0->c]].UV;
			const u32 uv_a1 = vin[index1[out_triangle1->a]].UV;
			const u32 uv_c1 = vin[index1[out_triangle1->c]].UV;
			are_quad = are_quad && uv_a0 == uv_c1 && uv_c0 == uv_a1;
		}
		else
		{
			const u64 st_a0 = vin[index0[out_triangle0->a]].ST.U64;
			const u64 st_c0 = vin[index0[out_triangle0->c]].ST.U64;
			const u64 st_a1 = vin[index1[out_triangle1->a]].ST.U64;
			const u64 st_c1 = vin[index1[out_triangle1->c]].ST.U64;
			are_quad = are_quad && st_a0 == st_c1 && st_c0 == st_a1;
		}
	}
	return are_quad;
}

__forceinline bool AreTrianglesQuadNonAA(const GSVertex* RESTRICT vin, const u16* RESTRICT index0, const u16* RESTRICT index1)
{
	u32 v0[3] = {
		vin[index0[0]].XYZ.U32[0],
		vin[index0[1]].XYZ.U32[0],
		vin[index0[2]].XYZ.U32[0],
	};

	u32 v1[3] = {
		vin[index1[0]].XYZ.U32[0],
		vin[index1[1]].XYZ.U32[0],
		vin[index1[2]].XYZ.U32[0],
	};

	// Pack vertices to represent edges XY are stored in a single u32. Reverse the order
	// for some of the fields to allow checking for different vertex order in the same instruction.
	GSVector4i e0[3] = {
		GSVector4i(v0[0], v0[1]).xyxy(),
		GSVector4i(v0[1], v0[2]).xyxy(),
		GSVector4i(v0[2], v0[0]).xyxy(),
	};
	GSVector4i e1[3] = {
		GSVector4i(v1[0], v1[1]).xyyx(),
		GSVector4i(v1[1], v1[2]).xyyx(),
		GSVector4i(v1[2], v1[0]).xyyx(),
	};

	// Hope this is unrolled.
	for (int i = 0; i < 3; i++)
	{
		for (int j = 0; j < 3; j++)
		{
			const int m = (e0[i] == e1[j]).mask();
			if (m == 0x00FF || m == 0xFF00)
			{
				// Shared vertices
				const int xs0 = static_cast<int>((v0[(i + 0) % 3] >> 0) & 0xFFFF);
				const int ys0 = static_cast<int>((v0[(i + 0) % 3] >> 16) & 0xFFFF);
				const int xs1 = static_cast<int>((v0[(i + 1) % 3] >> 0) & 0xFFFF);
				const int ys1 = static_cast<int>((v0[(i + 1) % 3] >> 16) & 0xFFFF);

				// Non-shared vertices
				const int xn0 = static_cast<int>((v0[(i + 2) % 3] >> 0) & 0xFFFF);
				const int yn0 = static_cast<int>((v0[(i + 2) % 3] >> 16) & 0xFFFF);
				const int xn1 = static_cast<int>((v1[(j + 2) % 3] >> 0) & 0xFFFF);
				const int yn1 = static_cast<int>((v1[(j + 2) % 3] >> 16) & 0xFFFF);

				// Deltas of the edges
				const int dxs = xs1 - xs0;
				const int dys = ys1 - ys0;

				const int dx0 = xn0 - xs0;
				const int dy0 = yn0 - ys0;

				const int dx1 = xn1 - xs0;
				const int dy1 = yn1 - ys0;

				// Cross products
				const int cross0 = dx0 * dys - dy0 * dxs;
				const int cross1 = dx1 * dys - dy1 * dxs;

				// Check if opposite sides of the shared edge
				return (cross0 < 0) != (cross1 < 0);
			}
		}
	}

	return false;
}

template<bool shuffle_check>
bool GSState::TrianglesAreQuadsImpl()
{
	// are_quads: triangles form axis-aligned quads and they line up end-to-end.
	// In a shuffle check we want the bboxes
	// to line up end-to-end when we shift the coordinates by 8 pixels horizontally.
	// Special case: when only 2 triangles, the quad need not be axis aligned.
	
	bool& quad_check_valid = shuffle_check ? m_quad_check_valid_shuffle : m_quad_check_valid;
	bool& are_quads = shuffle_check ? m_are_quads_shuffle : m_are_quads;

	// Check if the result is cached.
	if (quad_check_valid)
		return are_quads;

	quad_check_valid = true;
	are_quads = true;

	if (m_index->tail % 6 != 0)
	{
		are_quads = false;
		return false;
	}

	constexpr GSVector4i offset = shuffle_check ? GSVector4i::cxpr(8 << 4, 0, 8 << 4, 0) : GSVector4i::cxpr(0);

	const GSVertex* RESTRICT v = m_vertex->buff;
	const u16* RESTRICT index = m_index->buff;
	const size_t count = m_index->tail;

	if (m_index->tail == 6)
	{
		// Non-axis aligned check when only two triangles
		are_quads = AreTrianglesQuadNonAA(v, &index[0], &index[3]);
	}
	else
	{
		GSVector4i prev_bbox;

		for (u32 i = 0; i < count; i += 6)
		{
			const u16* RESTRICT idx0 = &index[i + 0];
			const u16* RESTRICT idx1 = &index[i + 3];
			TriangleOrdering tri0;
			TriangleOrdering tri1;

			if (!AreTrianglesQuad<0, 0>(v, idx0, idx1, &tri0, &tri1))
			{
				are_quads = false;
				break;
			}

			// tri.b is right angle corner
			GSVector4i corner0 = GSVector4i(v[idx0[tri0.b]].m[1]).upl16().xyxy();
			GSVector4i corner1 = GSVector4i(v[idx1[tri1.b]].m[1]).upl16().xyxy();
			GSVector4i bbox = corner0.runion(corner1);

			if (are_quads && i > 0)
			{
				GSVector4i bbox_offset = bbox - offset;

				// Check that the two bboxes have exactly 1 edge in common.
				int m = GSVector4::cast(bbox_offset == prev_bbox).mask();
				bool valign = (m & 0b0101) == 0b0101; // X-range identical.
				bool halign = (m & 0b1010) == 0b1010; // Y-range identical.
				int vadj = GSVector4::cast(bbox_offset.ywyw() == prev_bbox.wywy()).mask() & 3;
				int hadj = GSVector4::cast(bbox_offset.xzxz() == prev_bbox.zxzx()).mask() & 3;

				bool adjacent =
					(halign && (hadj == 0b01 || hadj == 0b10)) || // Quads share vertical edge.
					(valign && (vadj == 0b01 || vadj == 0b10)); // Quads share horizontal edge.

				if (!adjacent)
				{
					are_quads = false;
				}
			}

			if (!are_quads)
				break;

			prev_bbox = bbox;
		}
	}

	return are_quads;
}

bool GSState::TrianglesAreQuads(bool shuffle_check)
{
	return shuffle_check ? TrianglesAreQuadsImpl<true>() : TrianglesAreQuadsImpl<false>();
}

template<u32 primclass>
GSState::PRIM_OVERLAP GSState::GetPrimitiveOverlapDrawlistImpl(bool save_drawlist, bool save_bbox, float bbox_scale, u32* max_size)
{
	const GSVector4i xyof = m_context->scissor.xyof.xyxy();

	// Process the bbox to be in window coordinates and scaled appropriately.
	const auto ProcessBBox = [&xyof, bbox_scale](GSVector4i bbox) {
		bbox -= xyof;
		if (bbox_scale != 1.0f)
		{
			GSVector4 bboxf = GSVector4(bbox) * bbox_scale;
			bboxf = bboxf.floor().xyzw(bboxf.ceil());
			bbox = GSVector4i(bboxf);
		}
		// floor min, ceil max, and +1 on all sides for bilinear.
		bbox = (bbox + GSVector4i(-0x10, -0x10, 0x1F, 0x1F)).sra32<4>();
		return bbox;
	};

	constexpr int n = GSUtil::GetClassVertexCount(primclass);

	// We should should only have to compute the drawlist/bboxes once per draw.
	pxAssert(!save_drawlist || m_drawlist.empty());
	pxAssert(!save_bbox || m_drawlist_bbox.empty());
	
	pxAssert(!save_bbox || save_drawlist); // We should only save bboxes when saving drawlist.

	const GSVertex* RESTRICT v = m_vertex->buff;
	const u16* RESTRICT index = m_index->buff;
	const u32 count = m_index->tail;

	// Since adjacent triangles overlap at the edges with AA1, we cannot combine
	// such triangles, so disable some barrier optimizations.
	const bool using_aa1 = IsCoverageAlphaSupported();

	const auto GetPoint = [&](int i) -> GSVector4i {
		if constexpr (primclass == GS_SPRITE_CLASS || primclass == GS_POINT_CLASS)
			return GSVector4i(v[i].m[1]).upl16(); // Optimize out using the indices.
		else
			return GSVector4i(v[index[i]].m[1]).upl16();
	};

	// Batch prim into groups so that within each group the cumulative bboxes are non-overlapping.
	// Allows faster comparison than using O(n^2) for full pairwise intersections.
	// Check Virtua Fighter for example.

	if (primclass == GS_TRIANGLE_CLASS && m_quad_check_valid && m_are_quads && !using_aa1)
	{
		// The triangles-are-quads check already ensures that there is no overlap.
		if (save_drawlist)
		{
			m_drawlist.push_back(m_index->tail / n);
		}
		else if (max_size)
		{
			*max_size = 1;
		}
		if (save_bbox)
		{
			const GSVector4i draw_area = GSVector4i(m_vt.m_min.p.upld(m_vt.m_max.p) * GSVector4(16.0f)) + xyof;
			m_drawlist_bbox.push_back(ProcessBBox(draw_area));
		}
		return PRIM_OVERLAP_NO;
	}

	PRIM_OVERLAP overlap = PRIM_OVERLAP_NO;
	bool check_quads = (primclass == GS_TRIANGLE_CLASS) && !using_aa1;

	u32 drawlist_size = 0;
	u32 i = 0;
	u32 skip = 0; // Number of indices to skip if we have the bbox from the previous iteration.
	
	// To cache a tristrip for the next iteration if we cannot use it in this iteration.
	struct SavedTristrip {
		bool saved = false;
		u32 skip;
		BoundingOct bbox;
	} saved_tristrip;

	BoundingOct all;

	while (i < count)
	{
		u32 j = i + skip;

		skip = 0;

		BoundingOct bbox;

		while (j < count)
		{
			bool got_bbox = false;

			// Test overlap of two adjacent triangles give the indices of the
			// shared edge and two unshared points.
			const auto TrianglesOverlap = [GetPoint]
				(u32 s0, u32 s1, u32 u0, u32 u1, bool& sign_out) -> bool {

				const GSVector4i shared0 = GetPoint(s0);
				const GSVector4i shared1 = GetPoint(s1) - shared0;
				const GSVector4i unshared0 = GetPoint(u0) - shared0;
				const GSVector4i unshared1 = GetPoint(u1) - shared0;

				// Determine which side of the shared edge each triangle is on.
				const bool sign0 = unshared0.x * shared1.y - unshared0.y * shared1.x >= 0;
				const bool sign1 = unshared1.x * shared1.y - unshared1.y * shared1.x >= 0;

				sign_out = sign0; // Output side of the first triangle with respect to the shared edge.

				// Cross product signs comparison. If true, triangles are on same side of the shared edge.
				return sign0 == sign1;
			};

			// Helper to detect triangles strips/fans (template 0 for strips, 1 for fans).
			const auto CheckTriangleQuads = [index, count, TrianglesOverlap, GetPoint]
				<int type>(u32 i, u32& skip, BoundingOct& bbox) -> bool {

				// Assuming that indices 0-5 represent two triangles:
				// Triangle strips: indices 1, 2 are identical to indices 3, 4. Indices 0, 5 are different.
				// Triangles fans: indices 0, 2 are identical to indices 3, 4. Indices 1, 5 are different.
				// Warning: this depends on how the vertices are arranged in the vertex kick.
				// if that changes this detection will break.
				constexpr std::array<std::array<std::array<int, 3>, 2>, 2> tri_order({
					// Triangle strip expected indices.
					std::array{ std::array<int, 3>{ 1, 2, 0 }, std::array<int, 3>{ 3, 4, 5 } },

					// Triangle fan expected indices.
					std::array{ std::array<int, 3>{ 0, 2, 1 }, std::array<int, 3>{ 3, 4, 5 } },
				});

				constexpr std::array<int, 3> tri0 = tri_order[type][0];
				constexpr std::array<int, 3> tri1 = tri_order[type][1];

				// Check that the initial two triangles form a strip.
				if (!(primclass == GS_TRIANGLE_CLASS && i + 6 <= count &&
					index[i + tri0[0]] == index[i + tri1[0]] &&
					index[i + tri0[1]] == index[i + tri1[1]]))
				{
					return false;
				}

				u32 j = i;

				// Get the initial triangle bbox.
				bbox = BoundingOct::FromPoint(GetPoint(j + 0));
				bbox = bbox.Union(GetPoint(j + 1));
				bbox = bbox.Union(GetPoint(j + 2));

				while (true)
				{
					// Check if the two triangles overlap.
					[[maybe_unused]] bool sign;// ignore
					if (TrianglesOverlap(j + tri1[0], j + tri1[1], j + tri0[2], j + tri1[2], sign))
					{
						break;
					}

					// Corners are on opposite sides so we can assume a non-axis-aligned quad.
					// Take union with the single unshared point.
					bbox = bbox.Union(GetPoint(j + tri1[2]));
					j += 3;

					if (!(j + 6 <= count &&
						index[j + tri0[0]] == index[j + tri1[0]] &&
						index[j + tri0[1]] == index[j + tri1[1]]))
					{
						// Cannot continue the strip/fan.
						break;
					}
				}

				if (j == i)
				{
					return false; // Only a single triangle in the strip.
				}

				skip = j - i + 3; // Number of vertices in the loop + first triangle.

				return true;
			};

			// Helper functions to find a common edge between two triangles and check if they overlap.
			// Template parameter indicates if the triangle is at the end of the strip or beginning.
			const auto MatchTriangles = [v, index, TrianglesOverlap]<bool end0, bool end1>
				(u32 tri0, u32 tri1, bool& sign) -> bool {

				// For the end triangle only consider the last edge of the triangle.
				// For the start triangle only consider the first edge of the triangle.
				constexpr int base0 = end0 ? 1 : 0;
				constexpr int base1 = end1 ? 1 : 0;

				for (int i0 = base0; i0 < base0 + 2; i0++)
				{
					for (int i1 = base1; i1 < base1 + 2; i1++)
					{
						if (v[index[tri0 + i0]].XYZ.U32[0] == v[index[tri1 + i1]].XYZ.U32[0])
						{
							// Get the index that should be shared between the adjacent triangles.
							const int j0 = end0 ? (i0 == 2 ? 0 : i0 - 4) : (i0 == 0 ? 2 : i0 + 4);
							const int j1 = end1 ? (i1 == 2 ? 0 : i1 - 4) : (i1 == 0 ? 2 : i1 + 4);

							if (v[index[tri0 + j0]].XYZ.U32[0] != v[index[tri1 + j1]].XYZ.U32[0])
							{
								return false; // Edge is not shared.
							}

							// Get the indices that should be unshared.
							const int k0 = end0 ? 3 - i0 : 1 - i0;
							const int k1 = end1 ? 3 - i1 : 1 - i1;

							// Get the shared edge in the order of the first strip's increasing indices.
							// Consistency is important for the sign check to work correctly.
							const int s0 = std::min(i0, j0);
							const int t0 = std::max(i0, j0);

							return !TrianglesOverlap(tri0 + s0, tri0 + t0, tri0 + k0, tri1 + k1, sign);
						}
					}
				}

				return false;
			};

			// Helper function to detect triangles strips and merge them together into
			// a grid of triangles strips.
			const auto CheckTriangleStrips = [count, CheckTriangleQuads, MatchTriangles, GetPoint]
				(u32 i, u32& skip, BoundingOct& bbox_all, SavedTristrip& saved_tristrip) -> bool {

				if (!(primclass == GS_TRIANGLE_CLASS && i + 6 <= count))
				{
					return false;
				}

				u32 j = i;

				u32 prev_tri0; // First triangle of previous tristrip.
				u32 prev_tri1; // Last triangle of previous tristrip.
				
				bool all_small; // Whether all strips so far have 2 triangles only.
				
				u32 n_tristrips = 0; // Number of tristrips merged so far.

				// Used to make sure the tristrips are adjacent in the same direction so there's not overlap.
				bool expected_sign;

				// For another heuristic to determine if the tristrips are overlapping themselves.
				// Stores the maximum difference in X/Y from the starting point.
				GSVector4i start_pt;
				GSVector4i max_delta(0, 0);

				// Whether the current tristrip is oriented in the same direction as the first.
				bool orientation = true;

				BoundingOct bbox; // BBox of current strip.

				// Check for the first tristrip in the chain.
				if (saved_tristrip.saved)
				{
					// Have a tristrip saved from a previous iteration.
					skip = saved_tristrip.skip;
					bbox = saved_tristrip.bbox;
					saved_tristrip.saved = false;
				}
				else if (!CheckTriangleQuads.template operator()<0>(j, skip, bbox))
				{
					return false;// Could not find a new tristrip.
				}

				// Initialize loop variables.
				prev_tri0 = j;
				prev_tri1 = j + skip - 3;
				all_small = (skip <= 6);
				bbox_all = bbox;
				start_pt = GetPoint(prev_tri0);
				n_tristrips++;
				j += skip;

				while (j < count)
				{
					if (!CheckTriangleQuads.template operator()<0>(j, skip, bbox))
					{
						break; // Cannot continue tristrip grid.
					}

					// Save the tristrip in case it can be used on the next iteration.
					saved_tristrip.saved = true;
					saved_tristrip.skip = skip;
					saved_tristrip.bbox = bbox;

					// Get first/last triangle of current tristrip.
					const u32 tri0 = j;
					const u32 tri1 = j + skip - 3;
					
					all_small = all_small && (skip <= 6);

					// First heuristic: check if the previous and this tristrip are part of a grid by
					// checking if the first/last triangles in each strip have a common edge and do not overlap.
					bool sign0, sign1; // Orientation of how the first and last triangles are adjacent.
					bool flip; // Whether to flip the expected orientation because the two strips are in opposite directions.

					// Check the first two vertices of first triangles and last two vertices of last triangles.
					if (MatchTriangles.template operator()<false, false>(prev_tri0, tri0, sign0) &&
						MatchTriangles.template operator()<true, true>(prev_tri1, tri1, sign1))
					{
						flip = false; // Tristrips are in the same directions.
					}
					else if (MatchTriangles.template operator()<false, true>(prev_tri0, tri1, sign0) &&
						MatchTriangles.template operator()<true, false>(prev_tri1, tri0, sign1))
					{
						flip = true; // Tristrips are in opposite directions.
					}
					else
					{
						break; // Cannot continue the tristrip chain.
					}

					// Second heuristic: make sure the new tristrip is always on the same side as the previous one.
					if (n_tristrips >= 2)
					{
						if (!(sign0 == expected_sign && sign1 == expected_sign))
						{
							break; // New tristrip is on the wrong side.
						}
					}
					else
					{
						if (sign0 != sign1)
						{
							break; // First/last triangles are on different sides.
						}
						expected_sign = sign0;
					}

					if (flip)
					{
						expected_sign = !expected_sign;
						orientation = !orientation;
					}

					// Third heuristic: for small tristrips make sure that we never move closer to
					// the first tristrip in the grid. Small tristrips appears to be more likely to
					// overlap themself.
					const GSVector4i curr_pt = GetPoint(orientation ? tri0 : tri1 + 2);
					const GSVector4i curr_delta = (curr_pt - start_pt).abs32();

					// Check if we moved closer.
					if (n_tristrips >= 2 && all_small)
					{
						if (((curr_delta <= max_delta).mask() & 0xFF) == 0xFF)
						{
							break; // We moved closer to the start point in both X/Y so end the merging.
						}
					}

					// Update maximum displacement from start.
					max_delta = max_delta.max_i32(curr_delta);

					prev_tri0 = tri0;
					prev_tri1 = tri1;
					bbox_all = bbox_all.Union(bbox);
					j += skip;
					saved_tristrip.saved = false; // We consumed the new tristrip.
					n_tristrips++;
				}

				skip = j - i;

				return true;
			};

			// Helper functions to detect when two triangles form an axis-aligned quad.
			const auto GetBBoxAxisAlignedTriangles = [v, index, count, GetPoint]
				(u32 i, u32& skip, BoundingOct& bbox) -> bool {

				if (!(primclass == GS_TRIANGLE_CLASS && i + 6 <= count))
				{
					return false;
				}

				const u32 off0 = i + 0;
				const u32 off1 = i + 3;
				TriangleOrdering tri0;
				TriangleOrdering tri1;

				if (!AreTrianglesQuad<0, 0>(v, index + off0, index + off1, &tri0, &tri1))
				{
					return false;
				}

				// tri.b is right angle corner
				const GSVector4i pt0 = GetPoint(off0 + tri0.b);
				const GSVector4i pt1 = GetPoint(off1 + tri1.b);
				bbox = BoundingOct::FromSprite(pt0, pt1);
				skip = 6;

				return true;
			};

			// Helper functions to just get the individual prim bbox.
			const auto GetBBox = [GetPoint](u32 i, u32& skip, BoundingOct& bbox) -> bool {
				if constexpr (primclass == GS_SPRITE_CLASS)
				{
					bbox = BoundingOct::FromSprite(GetPoint(i + 0), GetPoint(i + 1));
				}
				else
				{
					bbox = BoundingOct::FromPoint(GetPoint(i + 0));
					for (u32 j = 1; j < n; j++) // Unroll
					{
						bbox = bbox.Union(GetPoint(i + j));
					}
				}
				skip = n;
				return true;
			};

			// First check: see if the triangles are part of a triangle strip.
			if (!got_bbox && !using_aa1 && !GSConfig.UseDebugBlend)
			{
				got_bbox = CheckTriangleStrips(j, skip, bbox, saved_tristrip);
			}

			// Second check: see if the triangles are part of triangle fan.
			if (!got_bbox && !using_aa1 && !GSConfig.UseDebugBlend)
			{
				got_bbox = CheckTriangleQuads.template operator()<1>(j, skip, bbox);
			}

			// Third check: see if a pair of triangles are an axis-aligned quad.
			// This doesn't require indices to match like the tristrip check.
			if (!got_bbox && check_quads && !using_aa1)
			{
				got_bbox = GetBBoxAxisAlignedTriangles(j, skip, bbox);

				// If we fail a quad check assume the rest are not quads since the check is relatively expensive.
				check_quads = got_bbox;
			}
			
			// Default case: just take the bbox of the prim vertices.
			if (!got_bbox)
			{
				got_bbox = GetBBox(j, skip, bbox);
			}

			// Expand for AA1 edges overlapping.
			if (using_aa1)
				bbox = bbox.ExpandOne();

			// Avoid degenerate bbox.
			bbox = bbox.FixDegenerate();

			if (all.Intersects(bbox))
			{
				overlap = PRIM_OVERLAP_YES;
				break;
			}

			all = all.Union(bbox);
			j += skip;
			skip = 0;
		}

		if (save_drawlist)
		{
			m_drawlist.push_back((j - i) / n); // Prim count
		}
		else if (max_size)
		{
			// If the max size pointer is passed it means we just want to peek at
			// the drawlist size up to the given limit to avoid unecessary work.
			drawlist_size++;
			if (drawlist_size >= *max_size)
			{
				*max_size = drawlist_size;
				return drawlist_size > 0 ? PRIM_OVERLAP_YES : PRIM_OVERLAP_UNKNOW;
			}
		}
		else if (j < count)
		{
			return PRIM_OVERLAP_YES; // Early exit if not saving drawlist.
		}

		if (save_bbox)
		{
			m_drawlist_bbox.push_back(ProcessBBox(all.ToBBox()));
		}

		all = bbox;
		i = j;
	}

	if (max_size)
	{
		*max_size = drawlist_size;
	}

	return overlap;
}

GSState::PRIM_OVERLAP GSState::GetPrimitiveOverlapDrawlist(bool save_drawlist, bool save_bbox, float bbox_scale, u32* max_size)
{
	switch (m_vt.m_primclass)
	{
		case GS_POINT_CLASS:
			return GetPrimitiveOverlapDrawlistImpl<GS_POINT_CLASS>(save_drawlist, save_bbox, bbox_scale, max_size);
		case GS_LINE_CLASS:
			return GetPrimitiveOverlapDrawlistImpl<GS_LINE_CLASS>(save_drawlist, save_bbox, bbox_scale, max_size);
		case GS_TRIANGLE_CLASS:
			return GetPrimitiveOverlapDrawlistImpl<GS_TRIANGLE_CLASS>(save_drawlist, save_bbox, bbox_scale, max_size);
		case GS_SPRITE_CLASS:
			return GetPrimitiveOverlapDrawlistImpl<GS_SPRITE_CLASS>(save_drawlist, save_bbox, bbox_scale, max_size);
		default:
			pxFail("Invalid primclass."); // Impossible.
			return PRIM_OVERLAP_UNKNOW;
	}
}

GSState::PRIM_OVERLAP GSState::PrimitiveOverlap(bool save_drawlist)
{
	// Assume that 1 triangle, 1 sprite, 1 line, or 3 points can't overlap.
	// Not fully accurate for points but low probability that they overlap.
	if (m_vertex->next < 4 || m_forja_ab_no_overlap) // 547: ForjaAbFlush, a joined second pass
		return PRIM_OVERLAP_NO;

	if (m_vt.m_primclass == GS_TRIANGLE_CLASS && !IsCoverageAlphaSupported())
		return (m_index->tail == 6 && TrianglesAreQuads()) ? PRIM_OVERLAP_NO : PRIM_OVERLAP_UNKNOW;
	else if (m_vt.m_primclass != GS_SPRITE_CLASS)
		return PRIM_OVERLAP_UNKNOW; // maybe, maybe not

	return GetPrimitiveOverlapDrawlist(save_drawlist);
}

bool GSState::SpriteDrawWithoutGaps()
{
	// Check that the height matches. Xenosaga 3 draws a letterbox around
	// the FMV with a sprite at the top and bottom of the framebuffer.
	const GSVertex* v = &m_vertex->buff[0];
	const int first_dpY = v[1].XYZ.Y - v[0].XYZ.Y;
	const int first_dpX = v[1].XYZ.X - v[0].XYZ.X;
	const u32 next_count = m_vertex->next;
	// Horizontal Match.
	if (((first_dpX + 8) >> 4) == m_r_no_scissor.z)
	{
		// Borrowed from MergeSprite() modified to calculate heights.
		for (u32 i = 2; i < next_count; i += 2)
		{
			const int last_pY = v[i - 1].XYZ.Y;
			const int dpY = v[i + 1].XYZ.Y - v[i].XYZ.Y;

			if (std::abs(dpY - first_dpY) >= 16 || std::abs(static_cast<int>(v[i].XYZ.Y) - last_pY) >= 16)
				return false;
		}

		return true;
	}

	// Vertical Match.
	if (((first_dpY + 8) >> 4) == m_r_no_scissor.w)
	{
		// Borrowed from MergeSprite().
		const int offset_X = m_context->XYOFFSET.OFX;
		for (u32 i = 2; i < next_count; i += 2)
		{
			const int last_pX = v[i - 1].XYZ.X;
			const int this_start_X = v[i].XYZ.X;
			const int last_start_X = v[i - 2].XYZ.X;

			const int dpX = v[i + 1].XYZ.X - v[i].XYZ.X;

			if (this_start_X < last_start_X)
			{
				const int prev_X = last_start_X - offset_X;
				if (std::abs(dpX - prev_X) >= 16 || std::abs(this_start_X - offset_X) >= 16)
					return false;
			}
			else
			{
				const int dpY = v[i + 1].XYZ.Y - v[i].XYZ.Y;
				if ((std::abs(dpY - first_dpY) >= 16 && (i + 2) < next_count) || std::abs(this_start_X - last_pX) >= 16)
					return false;
			}
		}

		return true;
	}

	// Assume it's small sprites. NFSMW and a few other games draw 32x32 sprites in rows to fill the screen.
	if (((first_dpY + 8) >> 4) == GSLocalMemory::m_psm[m_context->FRAME.PSM].pgs.y)
	{
		int lastXEdge = std::max(v[1].XYZ.X, v[0].XYZ.X);
		int lastYEdge = std::max(v[1].XYZ.Y, v[0].XYZ.Y);
		for (u32 i = 2; i < next_count; i += 2)
		{
			const int dpY = v[i + 1].XYZ.Y - v[i].XYZ.Y;
			
			if (first_dpY != dpY)
				return false;

			const int newYStart = std::min(v[i + 1].XYZ.Y, v[i].XYZ.Y);
			const int newXEdge = std::max(v[i + 1].XYZ.X, v[i].XYZ.X);
			if (lastYEdge != newYStart)
			{
				if (newYStart != static_cast<int>(m_context->XYOFFSET.OFY))
					return false;

				const int newXStart = std::min(v[i + 1].XYZ.X, v[i].XYZ.X);

				if (newXStart != lastXEdge)
					return false;
			}
			else
			{
				const int dpX = v[i + 1].XYZ.X - v[i].XYZ.X;
				if (first_dpX != dpX || lastXEdge != newXEdge)
					return false;
			}

			lastXEdge = newXEdge;
			lastYEdge = std::max(v[i + 1].XYZ.Y, v[i].XYZ.Y);
		}

		m_prim_overlap = PRIM_OVERLAP_NO;

		return true;
	}

	return false;
}

void GSState::CalculatePrimitiveCoversWithoutGaps()
{
	m_primitive_covers_without_gaps = FullCover;

	// Draw shouldn't be offset.
	if (((m_r.eq32(GSVector4i::zero())).mask() & 0xff) != 0xff)
		m_primitive_covers_without_gaps = GapsFound;

	if (m_vt.m_primclass == GS_POINT_CLASS)
	{
		m_primitive_covers_without_gaps = (m_vertex->next < 2) ? m_primitive_covers_without_gaps : GapsFound;
		return;
	}
	else if (m_vt.m_primclass == GS_TRIANGLE_CLASS)
	{
		m_primitive_covers_without_gaps = ((m_index->tail == 6 || ((m_index->tail % 6) == 0 && m_primitive_covers_without_gaps == FullCover)) && TrianglesAreQuads()) ? m_primitive_covers_without_gaps : GapsFound;
		return;
	}
	else if (m_vt.m_primclass != GS_SPRITE_CLASS)
	{
		m_primitive_covers_without_gaps = GapsFound;
		return;
	}

	// Simple case: one sprite.
	if (m_primitive_covers_without_gaps != GapsFound && m_index->tail == 2)
		return;

	m_primitive_covers_without_gaps = SpriteDrawWithoutGaps() ? (m_primitive_covers_without_gaps == GapsFound ? SpriteNoGaps : m_primitive_covers_without_gaps) : GapsFound;
}

__forceinline bool GSState::EarlyDetectShuffle(u32 prim)
{
	// We only handle sprites here and need one sprite in the queue.
	// Texture mapping must be enabled for a shuffle.
	if (m_index->tail < 2 || prim != GS_SPRITE || !PRIM->TME)
		return false;

	const GSVertex* RESTRICT vertex = &m_vertex->buff[0];
	const u16* RESTRICT index = &m_index->buff[0];

	if (GSLocalMemory::m_psm[m_context->FRAME.PSM].bpp == 16 && GSLocalMemory::m_psm[m_context->TEX0.PSM].bpp == 16)
	{
		// Handle shuffles where the source and destination are both 16 bits.

		const int x0 = static_cast<int>(vertex[index[0]].XYZ.X) - static_cast<int>(m_context->XYOFFSET.OFX);
		const int x1 = static_cast<int>(vertex[index[0]].XYZ.X) - static_cast<int>(m_context->XYOFFSET.OFX);
		const int xn = static_cast<int>(m_v.XYZ.X) - static_cast<int>(static_cast<int>(m_context->XYOFFSET.OFX));

		int u0, un;
		if (PRIM->FST)
		{
			u0 = static_cast<int>(vertex[index[0]].U);
			un = static_cast<int>(m_v.U);
		}
		else
		{
			const float q0 = vertex[index[0]].RGBAQ.Q == 0.0f ? FLT_MIN : vertex[index[0]].RGBAQ.Q;
			u0 = static_cast<int>((1 << m_context->TEX0.TW) * (vertex[index[0]].ST.S / q0) * 16.0f);

			const float qn = m_v.RGBAQ.Q == 0.0f ? FLT_MIN : m_v.RGBAQ.Q;
			un = static_cast<int>((1 << m_context->TEX0.TW) * (m_v.ST.S / qn) * 16.0f);
		}
		
		// Check that the X-U offsets are the same for the first and current vertex and
		// that the width of the first sprite is at most 16 pixels.
		return std::abs(u0 - x0) == std::abs(un - xn) && std::abs(x1 - x0) <= 0x100;
	}

	if (GSLocalMemory::m_psm[m_context->FRAME.PSM].bpp == 16 && GSLocalMemory::m_psm[m_context->TEX0.PSM].bpp == 32)
	{
		// Handle shuffles where the source is 32/24 bits and destination is 16 bits.
		// Example: The Godfather.

		// These shuffles usually mask R and G (lower 10 bits in 16 bit format) so that they
		// write only to B and A (top 6 bits in 16 bit format).
		if (GSUtil::GetChannelMask(m_context->FRAME.PSM, m_context->FRAME.FBMSK) != 0xC)
			return false;

		const int x0 = static_cast<int>(vertex[index[0]].XYZ.X) - static_cast<int>(m_context->XYOFFSET.OFX);
		const int y0 = static_cast<int>(vertex[index[0]].XYZ.Y) - static_cast<int>(m_context->XYOFFSET.OFY);

		const int x1 = static_cast<int>(vertex[index[1]].XYZ.X) - static_cast<int>(m_context->XYOFFSET.OFX);
		const int y1 = static_cast<int>(vertex[index[1]].XYZ.Y) - static_cast<int>(m_context->XYOFFSET.OFY);

		int u0, v0, u1, v1;

		if (PRIM->FST)
		{
			u0 = static_cast<int>(vertex[index[0]].U);
			v0 = static_cast<int>(vertex[index[0]].V);

			u1 = static_cast<int>(vertex[index[1]].U);
			v1 = static_cast<int>(vertex[index[1]].V);
		}
		else
		{
			// Sprites have constant Q so use the second.
			const float q1 = vertex[index[1]].RGBAQ.Q == 0.0f ? FLT_MIN : vertex[index[1]].RGBAQ.Q;

			u0 = static_cast<int>((1 << m_context->TEX0.TW) * (vertex[index[0]].ST.S / q1) * 16.0f);
			v0 = static_cast<int>((1 << m_context->TEX0.TH) * (vertex[index[0]].ST.T / q1) * 16.0f);

			u1 = static_cast<int>((1 << m_context->TEX0.TW) * (vertex[index[1]].ST.S / q1) * 16.0f);
			v1 = static_cast<int>((1 << m_context->TEX0.TH) * (vertex[index[1]].ST.T / q1) * 16.0f);
		}

		// Check that the source and destination sprite are exactly 8 pixel squares.
		// We do not use the current vertex in this check because it doesn't have a
		// clean correspondence with the first shuffle for 32->16 bit shuffles
		// (the coordinates manually swizzle between 32 and 16 bits).
		const bool const_spacing =
			(std::abs(x1 - x0) == 0x80) && (std::abs(y1 - y0) == 0x80) &&
			(std::abs(u1 - u0) == 0x80) && (std::abs(v1 - v0) == 0x80);

		// The purpose of these shuffles is to write the alpha channel,
		// so the coordinates should write to upper 16 bits regions only.
		const bool write_ba = (std::min(x0, x1) & 0x80) != 0;

		return const_spacing && write_ba;
	}

	if (GSLocalMemory::m_psm[m_context->FRAME.PSM].bpp == 32 && GSLocalMemory::m_psm[m_context->TEX0.PSM].bpp == 16)
	{
		// Handle shuffles where the source is 16 bits and destination is 32/16 bits.
		// Example: DT Racer.

		// These shuffles usually mask RGB (lower 24 bits in 32 bit format) so that they
		// write only to A.
		if (GSUtil::GetChannelMask(m_context->FRAME.PSM, m_context->FRAME.FBMSK) != 8)
			return false;

		const int x0 = static_cast<int>(vertex[index[0]].XYZ.X) - static_cast<int>(m_context->XYOFFSET.OFX);
		const int y0 = static_cast<int>(vertex[index[0]].XYZ.Y) - static_cast<int>(m_context->XYOFFSET.OFY);

		const int x1 = static_cast<int>(vertex[index[1]].XYZ.X) - static_cast<int>(m_context->XYOFFSET.OFX);
		const int y1 = static_cast<int>(vertex[index[1]].XYZ.Y) - static_cast<int>(m_context->XYOFFSET.OFY);

		int u0, v0, u1, v1;

		if (PRIM->FST)
		{
			u0 = static_cast<int>(vertex[index[0]].U);
			v0 = static_cast<int>(vertex[index[0]].V);

			u1 = static_cast<int>(vertex[index[1]].U);
			v1 = static_cast<int>(vertex[index[1]].V);
		}
		else
		{
			// Sprites have constant Q so use the second.
			const float q1 = vertex[index[1]].RGBAQ.Q == 0.0f ? FLT_MIN : vertex[index[1]].RGBAQ.Q;
			
			u0 = static_cast<int>((1 << m_context->TEX0.TW) * (vertex[index[0]].ST.S / q1) * 16.0f);
			v0 = static_cast<int>((1 << m_context->TEX0.TH) * (vertex[index[0]].ST.T / q1) * 16.0f);

			u1 = static_cast<int>((1 << m_context->TEX0.TW) * (vertex[index[1]].ST.S / q1) * 16.0f);
			v1 = static_cast<int>((1 << m_context->TEX0.TH) * (vertex[index[1]].ST.T / q1) * 16.0f);
		}

		// Check that the source and destination sprite are exactly 8 pixel squares.
		// We do not use the current vertex in this check because it doesn't have a
		// clean correspondence with the first shuffle for 32->16 bit shuffles
		// (the coordinates manually swizzle between 32 and 16 bits).
		const bool const_spacing =
			(std::abs(x1 - x0) == 0x80) && (std::abs(y1 - y0) == 0x80) &&
			(std::abs(u1 - u0) == 0x80) && (std::abs(v1 - v0) == 0x80);

		// The purpose of these shuffles is to read the green channel,
		// so the coordinates should read the lower 16 bits only.
		const bool read_rg = (std::min(u0, u1) & 0x80) == 0;

		return const_spacing && read_rg;
	}

	if (m_context->TEX0.PSM == PSMT8)
	{
		// Handle channel shuffles.

		// Heuristics to detect channel shuffle based on first sprite and clamp mode.
		const auto CheckWidthOrClampMode = [this]() -> bool {
			const GSVertex* v = &m_vertex->buff[0];

			const int draw_width = std::abs(v[1].XYZ.X - v[0].XYZ.X) >> 4;
			const int draw_height = std::abs(v[1].XYZ.Y - v[0].XYZ.Y) >> 4;

			// Checks if using region clamp or region repeat for U or V.
			// Might used used when the sprites are 16 pixels wide.
			const bool clamp_region = ((m_context->CLAMP.WMS | m_context->CLAMP.WMT) & 0x2) != 0;

			// Channel shuffles usually draw 8 x 2 sprites.
			const bool draw_match = (draw_height == 2) || (draw_width == 8);

			return draw_match || clamp_region;
		};

		const bool single_page_x = temp_draw_rect.width() <= 64;
		const bool single_page_y = temp_draw_rect.height() <= 64;
		if (single_page_x && single_page_y)
		{
			return CheckWidthOrClampMode();
		}
		else if (!single_page_x)
		{
			// Not a single page in width.
			return false;
		}

		// WRC 4 does channel shuffles in vertical strips. So check for page alignment.
		// Texture TBW should also be twice the framebuffer FBW, because the page is twice as wide.
		if (m_context->TEX0.TBW == (m_context->FRAME.FBW * 2) &&
			GSLocalMemory::IsPageAligned(m_context->FRAME.PSM, temp_draw_rect))
		{
			return CheckWidthOrClampMode();
		}
	}

	return false;
}

__fi GSVector4 GSState::GetXYWindow(const GSVertex& v)
{
	return GSVector4(GetVertexXY(v) - m_context->scissor.xyof.xyxy()) / 16.0f;
}

template<bool fst>
__fi GSVector4 GSState::GetTexCoordsImpl(const GSVertex& v, float q)
{
	if constexpr (fst)
	{
		return GSVector4(GetVertexUV(v)) / 16.0f;
	}
	else
	{
		const float tw = static_cast<float>(1 << m_context->TEX0.TW);
		const float th = static_cast<float>(1 << m_context->TEX0.TH);
		const GSVector4 tex_size(tw, th, tw, th);
		return GSVector4(GetVertexST(v) / q * tex_size);
	}
}

template<bool fst>
__fi GSVector4 GSState::GetTexCoordsImpl(const GSVertex& v)
{
	return GetTexCoordsImpl<fst>(v, v.RGBAQ.Q);
}

__fi GSVector4 GSState::GetTexCoords(const GSVertex& v, float q)
{
	if (PRIM->FST)
	{
		return GetTexCoordsImpl<true>(v, q);
	}
	else
	{
		return GetTexCoordsImpl<false>(v, q);
	}
}

__fi GSVector4 GSState::GetTexCoords(const GSVertex& v)
{
	return GetTexCoords(v, v.RGBAQ.Q);
}

template<u32 primclass, bool tme, bool fst>
bool GSState::GetQuadCornersImpl(const GSVertex* v, const u16* i, GSVertex& vout0, GSVertex& vout1)
{
	static_assert(primclass == GS_SPRITE_CLASS || primclass == GS_TRIANGLE_CLASS);

	if constexpr (primclass == GS_TRIANGLE_CLASS)
	{
		TriangleOrdering tri0;
		TriangleOrdering tri1;

		const u16* i0 = i + 0;
		const u16* i1 = i + 3;

		if (!AreTrianglesQuad<tme, fst>(v, i0, i1, &tri0, &tri1))
			return false;

		vout0 = v[i0[tri0.b]];
		vout1 = v[i1[tri1.b]];
	}
	else
	{
		// primclass == GS_SPRITE_CLASS
		vout0 = v[i[0]];
		vout1 = v[i[1]];
	}

	return true;
}

template<u32 primclass>
void GSState::GetQuadBBoxWindowImpl(const GSVertex& v0, const GSVertex& v1, GSVector4& xyout)
{
	const GSVector4 xy0 = GetXYWindow(v0);
	const GSVector4 xy1 = GetXYWindow(v1);

	xyout = xy0.min(xy1).xyzw(xy0.max(xy1));
}

template<u32 primclass, bool tme, bool fst>
void GSState::GetQuadBBoxWindowImpl(const GSVertex& v0, const GSVertex& v1, GSVector4& xyout, GSVector4& texout, bool keep_tex_order)
{
	if constexpr (!tme)
	{
		GetQuadBBoxWindowImpl<primclass>(v0, v1, xyout);
		return;
	}

	GSVector4 xy0 = GetXYWindow(v0);
	GSVector4 xy1 = GetXYWindow(v1);
	GSVector4 tex0 = GetTexCoordsImpl<fst>(v0, primclass == GS_SPRITE_CLASS ? v1.RGBAQ.Q : v0.RGBAQ.Q);
	GSVector4 tex1 = GetTexCoordsImpl<fst>(v1, v1.RGBAQ.Q);

	if (!keep_tex_order)
	{
		xyout = xy0.min(xy1).xyzw(xy0.max(xy1));
		texout = tex0.min(tex1).xyzw(tex0.max(tex1));
	}
	else
	{
		xyout = xy0.xyzw(xy1);
		texout = tex0.xyzw(tex1);

		const int swap = (xy0 > xy1).mask();

		if (swap & 1)
		{
			xyout = xyout.zyxw();
			texout = texout.zyxw();
		}

		if (swap & 2)
		{
			xyout = xyout.xwzy();
			texout = texout.xwzy();
		}
	}
}

#define GEN_TMPL_SELECT_1(func, ...) \
if (m_vt.m_primclass == GS_TRIANGLE_CLASS) \
{ \
	func<GS_TRIANGLE_CLASS>(__VA_ARGS__); \
} \
else if (m_vt.m_primclass == GS_SPRITE_CLASS) \
{ \
	func<GS_SPRITE_CLASS>(__VA_ARGS__); \
} \
else \
{ \
	pxFail("Wrong prim class."); \
}


#define GEN_TMPL_SELECT_2(func, ...) \
if (m_vt.m_primclass == GS_TRIANGLE_CLASS) \
{ \
	if (PRIM->TME) \
	{ \
		if (PRIM->FST) \
		{ \
			return func<GS_TRIANGLE_CLASS, true, true>(__VA_ARGS__); \
		} \
		else \
		{ \
			return func<GS_TRIANGLE_CLASS, true, false>(__VA_ARGS__); \
		} \
	} \
	else \
	{ \
		return func<GS_TRIANGLE_CLASS>(__VA_ARGS__); \
	} \
} \
else if (m_vt.m_primclass == GS_SPRITE_CLASS) \
{ \
	if (PRIM->TME) \
	{ \
		if (PRIM->FST) \
		{ \
			return func<GS_SPRITE_CLASS, true, true>(__VA_ARGS__); \
		} \
		else \
		{ \
			return func<GS_SPRITE_CLASS, true, false>(__VA_ARGS__); \
		} \
	} \
	else \
	{ \
		return func<GS_SPRITE_CLASS>(__VA_ARGS__); \
	} \
} \
else \
{ \
	pxFail("Wrong prim class."); \
}

bool GSState::GetQuadCorners(const GSVertex* v, const u16* i, GSVertex& vout0, GSVertex& vout1)
{
	GEN_TMPL_SELECT_2(GetQuadCornersImpl, v, i, vout0, vout1);
	return false;
}

void GSState::GetQuadBBoxWindow(const GSVertex& v0, const GSVertex& v1, GSVector4& xyout)
{
	GEN_TMPL_SELECT_1(GetQuadBBoxWindowImpl, v0, v1, xyout);
}

void GSState::GetQuadBBoxWindow(const GSVertex& v0, const GSVertex& v1, GSVector4& xyout, GSVector4& texout, bool keep_tex_order)
{
	GEN_TMPL_SELECT_2(GetQuadBBoxWindowImpl, v0, v1, xyout, texout, keep_tex_order);
}

#undef GEN_TMPL_SELECT_2
#undef GEN_TMPL_SELECT_1

void GSState::GetQuadRasterizedPoints(GSVector4& xy, GSVector4& tex, bool keep_order)
{
	// Swap so that coordinates are top-left and bottom-right.
	const int swap = (xy.xyxy() > xy.zwzw()).mask();

	if (swap & 1)
	{
		xy = xy.zyxw();
		tex = tex.zyxw();
	}

	if (swap & 2)
	{
		xy = xy.xwzy();
		tex = tex.xwzy();
	}

	const GSVector4 grad = (tex.zwzw() - tex.xyxy()) / (xy.zwzw() - xy.xyxy());

	// Round XY to contained pixels. Omit bottom-right pixels on the edge.
	GSVector4 xy_round = xy.ceil().xyzw(xy.floor());
	const GSVector4 bottom_right = GSVector4::zero().xyzw(xy == xy_round);
	xy_round = xy_round.blend32(xy_round - GSVector4(1.0f), bottom_right);

	// Interpolate texture coords.
	tex += grad * (xy_round - xy);

	xy = xy_round;

	// Swap back to original order if needed.
	if (keep_order)
	{
		if (swap & 1)
		{
			xy = xy.zyxw();
			tex = tex.zyxw();
		}

		if (swap & 2)
		{
			xy = xy.xwzy();
			tex = tex.xwzy();
		}
	}
}

void GSState::GetQuadRasterizedPoints(GSVector4& xy, bool keep_order)
{
	GSVector4 tex_ignore;
	GetQuadRasterizedPoints(xy, tex_ignore, keep_order);
}

__forceinline bool GSState::IsAutoFlushDraw(u32 prim, int& tex_layer, bool by_registers)
{
	if (!PRIM->TME || (GSConfig.UserHacks_AutoFlush == GSHWAutoFlushLevel::SpritesOnly && prim != GS_SPRITE))
		return false;

	// Not using the same channels.
	if (!(GSUtil::GetChannelMask(m_context->TEX0.PSM) & GSUtil::GetChannelMask(m_context->FRAME.PSM, m_context->FRAME.FBMSK | ~(GSLocalMemory::m_psm[m_context->FRAME.PSM].fmsk))))
		return false;

	// Try to detect shuffles, because these will not autoflush, they by design clash.
	if (!by_registers && EarlyDetectShuffle(prim)) // (by_registers, 585 in the app: that one looks at the vertices)
		return false;

	// Check if one of the texture being used is the same as the FRAME or ZBUF.
	// In the case of possible mip-mapping, we need to check all possible layers.
	bool frame_addr_hit = false;
	bool zbuf_addr_hit = false;
	const bool possible_mip_map = m_context->TEX1.MXL > 0 && m_context->TEX1.MMIN >= 2 && m_context->TEX1.MMIN <= 5;
	int min_possible_layer = 0;
	int max_possible_layer = 0;
	if (possible_mip_map)
	{
		if (m_context->TEX1.LCM)
		{
			// Fixed LOD.
			min_possible_layer = std::clamp(m_context->TEX1.K >> 4, 0, static_cast<int>(m_context->TEX1.MXL));
			max_possible_layer = std::clamp((m_context->TEX1.K + 0xF) >> 4, 0, static_cast<int>(m_context->TEX1.MXL));
		}
		else
		{
			// Variable LOD based on vertex Q.
			max_possible_layer = static_cast<int>(m_context->TEX1.MXL);
		}
	}
	
	GIFRegTEX0 TEX0_hit;
	for (tex_layer = min_possible_layer; tex_layer <= max_possible_layer; tex_layer++)
	{
		TEX0_hit = GetTex0Layer(tex_layer);
		if (TEX0_hit.TBP0 == m_context->FRAME.Block())
		{
			frame_addr_hit = true;
			break;
		}
		if (TEX0_hit.TBP0 == m_context->ZBUF.Block())
		{
			zbuf_addr_hit = true;
			break;
		}
	}

	const u32 frame_mask = GSLocalMemory::m_psm[m_context->FRAME.PSM].fmsk;
	const bool frame_hit = frame_addr_hit && !(m_context->TEST.ATE && m_context->TEST.ATST == 0 && m_context->TEST.AFAIL == 2) && ((m_context->FRAME.FBMSK & frame_mask) != frame_mask);
	// There's a strange behaviour we need to test on a PS2 here, if the FRAME is a Z format, like Powerdrome something swaps over, and it seems Alpha Fail of "FB Only" writes to the Z.. it's odd.
	const bool z_needed = !(m_context->TEST.ATE && m_context->TEST.ATST == 0 && m_context->TEST.AFAIL != 2) && !m_context->ZBUF.ZMSK;
	const bool zbuf_hit = zbuf_addr_hit && z_needed;
	const u32 frame_z_psm = frame_hit ? m_context->FRAME.PSM : m_context->ZBUF.PSM;
	const u32 frame_z_bp = frame_hit ? m_context->FRAME.Block() : m_context->ZBUF.Block();

	if ((frame_hit || zbuf_hit) && GSUtil::HasSharedBits(frame_z_bp, frame_z_psm, TEX0_hit.TBP0, TEX0_hit.PSM))
		return true;

	return false;
}

__forceinline void GSState::CheckCLUTValidity(u32 prim)
{
	if (m_mem.m_clut.IsInvalid() & 2)
		return;

	u32 n = NumIndicesForPrim(prim);

	for (int i = 0; i < m_used_buffers_idx; i++)
	{
		GSDrawingEnvironment& buffered_env = (m_current_buffer_idx == i) ? m_prev_env : m_env_buffers[i].m_env;
		const GSDrawingContext& ctx = buffered_env.CTXT[buffered_env.PRIM.CTXT];
		if ((m_index_buffers[i].tail > 0 || (m_vertex_buffers[i].tail == n - 1)) && (GSLocalMemory::m_psm[ctx.TEX0.PSM].pal == 0 || !buffered_env.PRIM.TME))
		{
			const GSLocalMemory::psm_t& fpsm = GSLocalMemory::m_psm[ctx.FRAME.PSM];
			const bool frame_needed = !(ctx.TEST.ATE && ctx.TEST.ATST == 0 && ctx.TEST.AFAIL == 2) && ((ctx.FRAME.FBMSK & fpsm.fmsk) != fpsm.fmsk);
			if (frame_needed && GSLocalMemory::m_psm[m_mem.m_clut.GetCLUTCPSM()].bpp == fpsm.bpp)
			{
				const u32 startbp = fpsm.info.bn(temp_draw_rect.x, temp_draw_rect.y, ctx.FRAME.Block(), ctx.FRAME.FBW);

				// If it's a point, then we only have one coord, so the address for start and end will be the same, which is bad for the following check.
				u32 endbp = startbp;
				// otherwise calculate the end.
				if (prim != GS_POINTLIST || (m_index_buffers[i].tail > 1))
					endbp = fpsm.info.bn(temp_draw_rect.z - 1, temp_draw_rect.w - 1, ctx.FRAME.Block(), ctx.FRAME.FBW);

				if (m_mem.m_clut.InvalidateRange(startbp, endbp, true))
					break;
			}
		}
	}
}

template<u32 prim>
__forceinline void GSState::HandleAutoFlush()
{
	// Kind of a cheat, making the assumption that 2 consecutive fan/strip triangles won't overlap each other (*should* be safe)
	if ((m_index->tail & 1) && (prim == GS_TRIANGLESTRIP || prim == GS_TRIANGLEFAN) && !m_texflush_flag)
		return;

	GSVertexBuff& vtx_buff = *m_vertex;
	GSIndexBuff& idx_buff = *m_index;
	// To briefly explain what's going on here, what we are checking for is draws over a texture when the source and destination are themselves.
	// Because one page of the texture gets buffered in the Texture Cache (the PS2's one) if any of those pixels are overwritten, you still read the old data.
	// So we need to calculate if a page boundary is being crossed for the format it is in and if the same part of the texture being written and read inside the draw.
	int tex_layer = 0;
	if (IsAutoFlushDraw(prim, tex_layer))
	{
		int  n = 1;
		u32 buff[3];
		const u32 head = vtx_buff.head;
		const u32 tail = vtx_buff.tail;

		switch (prim)
		{
			case GS_POINTLIST:
				buff[0] = tail - 1;
				n = 1;
				break;
			case GS_LINELIST:
			case GS_LINESTRIP:
			case GS_SPRITE:
				buff[0] = tail - 1;
				n = 2;
				break;
			case GS_TRIANGLELIST:
			case GS_TRIANGLESTRIP:
				buff[0] = tail - 2;
				buff[1] = tail - 1;
				n = 3;
				break;
			case GS_TRIANGLEFAN:
				buff[0] = head;
				buff[1] = tail - 1;
				n = 3;
				break;
			case GS_INVALID:
			default:
				break;
		}

		const bool possible_mipmap = m_context->TEX1.MXL > 0 && m_context->TEX1.MMIN >= 2 && m_context->TEX1.MMIN <= 5;
		const float K = static_cast<float>(m_context->TEX1.K) / 16;
		const float powL = static_cast<float>(1 << m_context->TEX1.L);

		GSVector4i xy_coord;
		GSVector4i tex_coord;
		float vert_lod = K;
		
		// Prepare the currently processed vertex.
		xy_coord.x = (static_cast<int>(m_v.XYZ.X) - static_cast<int>(m_context->XYOFFSET.OFX)) >> 4;
		xy_coord.y = (static_cast<int>(m_v.XYZ.Y) - static_cast<int>(m_context->XYOFFSET.OFY)) >> 4;
		if (PRIM->FST)
		{
			tex_coord.x = (m_v.U >> 4) >> tex_layer;
			tex_coord.y = (m_v.V >> 4) >> tex_layer;
		}
		else
		{
			const float s = std::min((m_v.ST.S / m_v.RGBAQ.Q), 1.0f);
			const float t = std::min((m_v.ST.T / m_v.RGBAQ.Q), 1.0f);

			tex_coord.x = static_cast<int>((1 << m_context->TEX0.TW) * s) >> tex_layer;
			tex_coord.y = static_cast<int>((1 << m_context->TEX0.TH) * t) >> tex_layer;

			if (possible_mipmap && !m_context->TEX1.LCM)
				vert_lod = -std::log2(std::abs(m_v.RGBAQ.Q)) * powL + K;
		}

		GSVector4i xy_rect = xy_coord.xyxy();
		GSVector4i tex_rect = tex_coord.xyxy();
		GSVector2i lod_range = GSVector2i(static_cast<int>(std::floor(vert_lod)), static_cast<int>(std::ceil(vert_lod)));

		const GSLocalMemory::psm_t tex_psm = GSLocalMemory::m_psm[m_context->TEX0.PSM];
		const GSLocalMemory::psm_t frame_psm = GSLocalMemory::m_psm[m_context->FRAME.PSM];
		// Get the rest of the rect.
		for (int i = 0; i < (n - 1); i++)
		{
			const GSVertex* v = &vtx_buff.buff[buff[i]];

			xy_coord.x = (static_cast<int>(v->XYZ.X) - static_cast<int>(m_context->XYOFFSET.OFX)) >> 4;
			xy_coord.y = (static_cast<int>(v->XYZ.Y) - static_cast<int>(m_context->XYOFFSET.OFY)) >> 4;
			if (PRIM->FST)
			{
				tex_coord.x = (v->U >> 4) >> tex_layer;
				tex_coord.y = (v->V >> 4) >> tex_layer;
			}
			else
			{
				const float s = std::min((v->ST.S / v->RGBAQ.Q), 1.0f);
				const float t = std::min((v->ST.T / v->RGBAQ.Q), 1.0f);

				tex_coord.x = static_cast<int>(std::round((1 << m_context->TEX0.TW) * s)) >> tex_layer;
				tex_coord.y = static_cast<int>(std::round((1 << m_context->TEX0.TH) * t)) >> tex_layer;

				if (possible_mipmap && !m_context->TEX1.LCM)
					vert_lod = -std::log2(std::abs(v->RGBAQ.Q)) * powL + K;
			}

			xy_rect.x = std::min(xy_rect.x, xy_coord.x);
			xy_rect.z = std::max(xy_rect.z, xy_coord.x);
			xy_rect.y = std::min(xy_rect.y, xy_coord.y);
			xy_rect.w = std::max(xy_rect.w, xy_coord.y);
			tex_rect.x = std::min(tex_rect.x, tex_coord.x);
			tex_rect.z = std::max(tex_rect.z, tex_coord.x);
			tex_rect.y = std::min(tex_rect.y, tex_coord.y);
			tex_rect.w = std::max(tex_rect.w, tex_coord.y);
			lod_range.x = std::min(lod_range.x, static_cast<int>(std::floor(vert_lod)));
			lod_range.y = std::max(lod_range.y, static_cast<int>(std::ceil(vert_lod)));
		}

		// If the current prim does not use the correct mipmap layer then we don't need to flush.
		if (possible_mipmap && !(lod_range.x <= tex_layer && tex_layer <= lod_range.y))
			return;

		// If the draw was 1 line thick, make it larger as rects are exclusive of ends.
		if (xy_rect.x == xy_rect.z)
			xy_rect += GSVector4i::cxpr(0, 0, 1, 0);
		if (xy_rect.y == xy_rect.w)
			xy_rect += GSVector4i::cxpr(0, 0, 0, 1);
		if (tex_rect.x == tex_rect.z)
			tex_rect += GSVector4i::cxpr(0, 0, 1, 0);
		if (tex_rect.y == tex_rect.w)
			tex_rect += GSVector4i::cxpr(0, 0, 0, 1);

		// If the current prim fails the scissor test then we don't need to flush.
		if (xy_rect.rintersect(m_context->scissor.in).rempty())
			return;

		// Get the last texture position from the last draw.
		const GSVertex* v = &vtx_buff.buff[idx_buff.buff[idx_buff.tail - 1]];

		if (PRIM->FST)
		{
			tex_coord.x = (v->U >> 4) >> tex_layer;
			tex_coord.y = (v->V >> 4) >> tex_layer;
		}
		else
		{
			const float s = std::min((v->ST.S / v->RGBAQ.Q), 1.0f);
			const float t = std::min((v->ST.T / v->RGBAQ.Q), 1.0f);

			tex_coord.x = static_cast<int>(std::round((1 << m_context->TEX0.TW) * s)) >> tex_layer;
			tex_coord.y = static_cast<int>(std::round((1 << m_context->TEX0.TH) * t)) >> tex_layer;
		}

		const int clamp_minu = m_context->CLAMP.MINU >> tex_layer;
		const int clamp_maxu = m_context->CLAMP.MAXU >> tex_layer;
		const int clamp_minv = m_context->CLAMP.MINV >> tex_layer;
		const int clamp_maxv = m_context->CLAMP.MAXV >> tex_layer;

		switch (m_context->CLAMP.WMS)
		{
			case CLAMP_REGION_CLAMP:
				tex_rect.x = std::max(tex_rect.x, clamp_minu);
				tex_rect.z = std::max(tex_rect.z, clamp_minu);
				tex_coord.x = std::max(tex_coord.x, clamp_minu);
				tex_rect.x = std::min(tex_rect.x, clamp_maxu);
				tex_rect.z = std::min(tex_rect.z, clamp_maxu);
				tex_coord.x = std::min(tex_coord.x, clamp_maxu);
				break;

			case CLAMP_REGION_REPEAT:
				tex_rect.x = std::max(tex_rect.x, clamp_maxu);
				tex_rect.z = std::max(tex_rect.z, clamp_maxu);
				tex_coord.x = std::max(tex_coord.x, clamp_maxu);
				tex_rect.x = std::min(tex_rect.x, (clamp_maxu | clamp_minu));
				tex_rect.z = std::min(tex_rect.z, (clamp_maxu | clamp_minu));
				tex_coord.x = std::min(tex_coord.x, (clamp_maxu | clamp_minu));
				break;
			default:
				break;
		}

		switch (m_context->CLAMP.WMT)
		{
			case CLAMP_REGION_CLAMP:
				tex_rect.y = std::max(tex_rect.y, clamp_minv);
				tex_rect.w = std::max(tex_rect.w, clamp_minv);
				tex_coord.y = std::max(tex_coord.y, clamp_minv);
				tex_rect.y = std::min(tex_rect.y, clamp_maxv);
				tex_rect.w = std::min(tex_rect.w, clamp_maxv);
				tex_coord.y = std::min(tex_coord.y, clamp_maxv);
				break;
			case CLAMP_REGION_REPEAT:
				tex_rect.y = std::max(tex_rect.y, clamp_maxv);
				tex_rect.w = std::max(tex_rect.w, clamp_maxv);
				tex_coord.y = std::max(tex_coord.y, clamp_maxv);
				tex_rect.y = std::min(tex_rect.y, (clamp_maxv | clamp_minv));
				tex_rect.w = std::min(tex_rect.w, (clamp_maxv | clamp_minv));
				tex_coord.y = std::min(tex_coord.y, (clamp_maxv | clamp_minv));
				break;
			default:
				break;
		}

		// Nothing being drawn intersect with the new texture, so no point in checking further.
		if (tex_psm.depth == frame_psm.depth && tex_rect.rintersect(temp_draw_rect).rempty())
			return;
		else if (m_texflush_flag)
		{
			Flush(GSFlushReason::AUTOFLUSH);
			return;
		}

		const int tex_page_mask_x = ~(tex_psm.pgs.x - 1);
		const int tex_page_mask_y = ~(tex_psm.pgs.y - 1);
		const GSVector4i tex_page_mask = { tex_page_mask_x, tex_page_mask_y, tex_page_mask_x, tex_page_mask_y };
		const GSVector4i last_tex_page = tex_coord.xyxy() & tex_page_mask;
		const GSVector4i tex_page = tex_rect.xyxy() & tex_page_mask;

		// Crossed page since last draw end
		if (!tex_page.eq(last_tex_page))
		{
			// Make sure the format matches, otherwise the coordinates aren't gonna match, so the draws won't intersect.
			if (tex_psm.bpp == frame_psm.bpp && (m_context->FRAME.FBW == m_context->TEX0.TBW))
			{
				const GSVector2i offset = GSVector2i(m_context->XYOFFSET.OFX, m_context->XYOFFSET.OFY);
				const GSVector4i scissor = m_context->scissor.in;
				GSVector4i old_draw_rect = GSVector4i::zero();
				int current_draw_end = idx_buff.tail;

				while (current_draw_end >= n)
				{
					for (int i = current_draw_end - 1; i >= current_draw_end - n; i--)
					{
						const GSVertex* v = &vtx_buff.buff[idx_buff.buff[i]];

						if (prim == GS_SPRITE && (i & 1))
						{
							tex_coord.x = ((static_cast<int>(v->XYZ.X) - offset.x) >> 4) - 1;
							tex_coord.y = ((static_cast<int>(v->XYZ.Y) - offset.y) >> 4) - 1;
						}
						else
						{
							tex_coord.x = (static_cast<int>(v->XYZ.X) - offset.x) >> 4;
							tex_coord.y = (static_cast<int>(v->XYZ.Y) - offset.y) >> 4;
						}

						if (tex_psm.depth != frame_psm.depth)
						{
							tex_coord.x ^= (frame_psm.pgs.x / 2);
							tex_coord.y ^= (frame_psm.pgs.y / 2);
						}

						if (prim == GS_SPRITE && (i & 1))
						{
							tex_coord.x += 1;
							tex_coord.y += 1;
						}

						if (i == (current_draw_end - 1))
						{
							old_draw_rect = tex_coord.xyxy();
						}
						else
						{
							old_draw_rect.x = std::min(old_draw_rect.x, tex_coord.x);
							old_draw_rect.z = std::max(old_draw_rect.z, tex_coord.x);
							old_draw_rect.y = std::min(old_draw_rect.y, tex_coord.y);
							old_draw_rect.w = std::max(old_draw_rect.w, tex_coord.y);
						}
					}

					if (old_draw_rect.x == old_draw_rect.z)
						old_draw_rect += GSVector4i::cxpr(0, 0, 1, 0);
					if (old_draw_rect.y == old_draw_rect.w)
						old_draw_rect += GSVector4i::cxpr(0, 0, 0, 1);

					old_draw_rect = tex_rect.rintersect(old_draw_rect);
					if (!old_draw_rect.rintersect(scissor).rempty())
					{
						Flush(GSFlushReason::AUTOFLUSH);
						return;
					}

					current_draw_end -= n;
				}
			}
			else // Storage of the TEX and FRAME/Z is different, so uhh, just fall back to flushing each page. It's slower, sorry.
			{
				const int frame_width = (m_context->FRAME.FBW * 64) / frame_psm.pgs.x;
				const int tex_width = (m_context->TEX0.TBW * 64) / tex_psm.pgs.x;
				if ((frame_width == tex_width) || ((tex_rect.w / tex_psm.pgs.y) <= 1 && frame_width >= tex_width))
				{
					tex_rect += GSVector4i(0, 0, tex_psm.pgs.x - 1, tex_psm.pgs.y - 1); // round up to the next page as we will be comparing by page.
					//We know we've changed page, so let's set the dimension to cover the page they're in (for different pixel orders)
					tex_rect &= tex_page_mask;
					tex_rect = GSVector4i(tex_rect.x / tex_psm.pgs.x, tex_rect.y / tex_psm.pgs.y, tex_rect.z / tex_psm.pgs.x, tex_rect.w / tex_psm.pgs.y);
					
					const int frame_page_mask_x = ~(frame_psm.pgs.x - 1);
					const int frame_page_mask_y = ~(frame_psm.pgs.y - 1);
					const GSVector4i frame_page_mask = { frame_page_mask_x, frame_page_mask_y, frame_page_mask_x, frame_page_mask_y };
					GSVector4i area_out = temp_draw_rect;
					area_out += GSVector4i(0, 0, frame_psm.pgs.x - 1, frame_psm.pgs.y - 1); // round up to the next page as we will be comparing by page.
					area_out &= frame_page_mask;
					area_out = GSVector4i(area_out.x / frame_psm.pgs.x, area_out.y / frame_psm.pgs.y, area_out.z / frame_psm.pgs.x, area_out.w / frame_psm.pgs.y);

					if (!area_out.rintersect(tex_rect).rempty())
						Flush(GSFlushReason::AUTOFLUSH);
				}
				else // Formats are too different so just flush it.
					Flush(GSFlushReason::AUTOFLUSH);
			}
		}
	}
}

__inline bool GSState::CheckOverlapVerts(u32 n)
{
	GSVertexBuff& vtx_buff = *m_vertex;
	GSIndexBuff& idx_buff = *m_index;

	if (m_recent_buffer_switch && ((vtx_buff.tail + 1) - vtx_buff.head) == n)
	{
		m_recent_buffer_switch = false;

		if (m_used_buffers_idx > 1)
		{
			const GSVertex* RESTRICT v = &vtx_buff.buff[0];
			const GSVector2i off_xy = GSVector2i(m_context->XYOFFSET.OFX, m_context->XYOFFSET.OFY);
			GSVector2i cur_verts[3];

			GSVector4i new_area = GSVector4i(m_v.XYZ.X - off_xy.x, m_v.XYZ.Y - off_xy.y).xyxy();
			cur_verts[0] = GSVector2i(new_area.x, new_area.y);

			for (u32 i = 0; i < (n - 1); i++)
			{
				const int pos = (vtx_buff.tail - 1) - i;
				
				GSVector2i prev_vert;
				if (m_env.PRIM.PRIM == GS_TRIANGLEFAN && i == (n - 2))
					prev_vert = GSVector2i(v[vtx_buff.head].XYZ.X - off_xy.y, v[vtx_buff.head].XYZ.X - off_xy.y);
				else
					prev_vert = GSVector2i(v[pos].XYZ.X - off_xy.x, v[pos].XYZ.Y - off_xy.y);

				cur_verts[i + 1] = prev_vert;

				new_area.x = std::min(new_area.x, prev_vert.x);
				new_area.z = std::max(new_area.z, prev_vert.x);
				new_area.y = std::min(new_area.y, prev_vert.y);
				new_area.w = std::max(new_area.w, prev_vert.y);
			}

			if (idx_buff.tail > 0)
			{
				u32 matching_verts = 0;
				for (u32 i = 0; i < n; i++)
				{
					const u32 pos = idx_buff.buff[(idx_buff.tail - n) + i];
					const GSVector2i prev_vert = GSVector2i(v[pos].XYZ.X - off_xy.x, v[pos].XYZ.Y - off_xy.y);

					for (u32 j = 0; j < n; j++)
					{
						if (cur_verts[j] == prev_vert)
						{
							matching_verts++;
							continue;
						}
					}
				}

				if (matching_verts == n - 1)
					return false;
			}

			new_area = new_area.sra32<4>();
			new_area = new_area.rintersect(m_context->scissor.in);

			if (new_area.rintersect(m_env_buffers[m_current_buffer_idx].draw_rect).eq(new_area))
				return true;
				
			if (m_current_buffer_idx < (m_used_buffers_idx - 1))
			{
				GSDrawingEnvironment& next_env = m_env_buffers[m_current_buffer_idx + 1].m_env;
				if (next_env.CTXT[next_env.PRIM.CTXT].TEST.ATE && next_env.CTXT[next_env.PRIM.CTXT].TEST.ATST > ATST_ALWAYS && !new_area.rintersect(m_env_buffers[m_current_buffer_idx + 1].draw_rect).rempty())
					return true;
			}
		}
	}
	return false;
}

template <u32 prim, bool auto_flush>
__forceinline void GSState::VertexKick(u32 skip)
{
	constexpr u32 n = NumIndicesForPrim(prim);
	constexpr int primclass = GSUtil::GetPrimClass(prim);
#if defined(PCSX2_PS4)
	if constexpr (prim == GS_SPRITE)
	{
		if (m_forja_franja != 0 && ForjaFranjaKick(skip)) [[unlikely]] // 349 in the app (test version), "Franjas juntas"
			return;
	}
#endif
	GSVertexBuff& vtx_buff = *m_vertex;
	GSIndexBuff& idx_buff = *m_index;
	static_assert(n > 0);
	pxAssert(vtx_buff.tail < m_max_vertex_count + 3);

	if constexpr (prim == GS_INVALID)
	{
		vtx_buff.tail = vtx_buff.head;
		return;
	}

	if (GSConfig.UserHacks_DrawBuffering)
		if (CheckOverlapVerts(n))
			Flush(CONTEXTCHANGE);
	
	if (auto_flush && skip == 0 && idx_buff.tail > 0 && ((vtx_buff.tail + 1) - vtx_buff.head) >= n)
	{
		HandleAutoFlush<prim>();
	}

	u32 head = vtx_buff.head;
	u32 tail = vtx_buff.tail;
	u32 next = vtx_buff.next;
	u32 xy_tail = vtx_buff.xy_tail;

	// PS5 port (vk-285-90): the setting first. It's almost always off, and then this skips a call and a
	// table lookup per vertex (the call's line was ~2.5% of the GS thread in vk-285-89's Shadow of the
	// Colossus profile). Same result: the body does nothing unless the setting is on.
	if (GSConfig.UserHacks_Limit24BitDepth != GSLimit24BitDepth::Disabled && GSIsHardwareRenderer() &&
		GSLocalMemory::m_psm[m_context->ZBUF.PSM].bpp == 32)
	{
		if (GSConfig.UserHacks_Limit24BitDepth == GSLimit24BitDepth::PrioritizeUpper)
			m_v.XYZ.Z = ((m_v.XYZ.Z >> 8) & ~0xFF) | (m_v.XYZ.Z & 0xFF);
		else if (GSConfig.UserHacks_Limit24BitDepth == GSLimit24BitDepth::PrioritizeLower)
			m_v.XYZ.Z &= 0x00FFFFFF;
	}

	// callers should write XYZUVF to m_v.m[1] in one piece to have this load store-forwarded, either by the cpu or the compiler when this function is inlined

	const GSVector4i new_v0(m_v.m[0]);
	const GSVector4i new_v1(m_v.m[1]);

	GSVector4i* RESTRICT tailptr = (GSVector4i*)&vtx_buff.buff[tail];

	tailptr[0] = new_v0;
	tailptr[1] = new_v1;
#if defined(PCSX2_PS4)
	if (m_forja_ab_tag) // 183 in the app: slot B's vertices
		vtx_buff.buff[tail].FOG |= m_forja_ab_tag;
#endif

	// We maintain the X/Y coordinates for the last 4 vertices, as well as the head for triangle fans, so we can compute
	// the min/max, and cull degenerate triangles, which saves draws in some cases. Why 4? Mod 4 is cheaper than Mod 3.
	const GSVector4i xy = new_v1.xxxx().u16to32().sub32(m_xyof);
	vtx_buff.xy[xy_tail & 3] = xy;

	// Backup head for triangle fans so we can read it later, otherwise it'll get lost after the 4th vertex.
	if (prim == GS_TRIANGLEFAN && tail == head)
		vtx_buff.xyhead = xy;

	vtx_buff.tail = ++tail;
	vtx_buff.xy_tail = ++xy_tail;

	const u32 m = tail - head;

	if (m < n)
		return;

	// Skip draws when scissor is out of range (i.e. bottom-right is less than top-left), since everything will get clipped.
	skip |= static_cast<u32>(m_scissor_invalid);

	GSVector4i bbox;
	if (skip == 0)
	{
		const GSVector4i v0 = vtx_buff.xy[(xy_tail - 1) & 3];
		const GSVector4i v1 = vtx_buff.xy[(xy_tail - 2) & 3];
		const GSVector4i v2 = (prim == GS_TRIANGLEFAN) ? vtx_buff.xyhead : vtx_buff.xy[(xy_tail - 3) & 3];

		if constexpr (n == 1)
		{
			bbox = v0;
		}
		else if constexpr (n == 2)
		{
			bbox = v0.runion(v1);
		}
		else if constexpr (n == 3)
		{
			bbox = v0.runion(v1).runion(v2);
		}

		if constexpr (primclass == GS_TRIANGLE_CLASS || primclass == GS_SPRITE_CLASS)
		{
			if (m_nativeres)
			{
				// For triangles and sprites at native res take the interior pixel centers.
				const GSVector4i interior = (bbox + GSVector4i(0xF, 0xF, -1, -1)) & GSVector4i(~0xF);
				bbox = interior + GSVector4i(0, 0, 1, 1); // +1 to bottom/right so empty test works correctly.
			}
			else
			{
				// For upscaling, remove bottom/right subtexels.
				bbox -= ((bbox & GSVector4i(0xF)) == GSVector4i(0)) & GSVector4i(0, 0, 1, 1);
			}

			// For AA1 triangles and lines, expand the bounds by 1 pixel on all sides.
			// Note: redundant check for the AA1 flag to avoid calling a function if not needed.
			if (PRIM->AA1 && IsCoverageAlphaSupported())
			{
				bbox += GSVector4i(-0x10, -0x10, 0x10, 0x10);
			}
		}

		// Do scissor test.
		const GSVector4i bbox_ex = bbox + GSVector4i(0, 0, 1, 1); // Exclusive coords for the scissor test.
		const GSVector4i& scissor = m_context->scissor.cull;
		u32 test = static_cast<u32>(!bbox_ex.rintersects(scissor));

		// Test for empty bbox.
		if constexpr (primclass == GS_TRIANGLE_CLASS || primclass == GS_SPRITE_CLASS)
		{
			test |= static_cast<u32>(bbox.rempty());
		}

		// Test for degenerate triangle.
		if constexpr (primclass == GS_TRIANGLE_CLASS)
		{
			test |= static_cast<u32>(v0.eq(v1)) | static_cast<u32>(v1.eq(v2)) | static_cast<u32>(v0.eq(v2));
		}

		skip |= test;
	}

	if (skip != 0)
	{
		switch (prim)
		{
			case GS_POINTLIST:
			case GS_LINELIST:
			case GS_TRIANGLELIST:
			case GS_SPRITE:
				vtx_buff.tail = head; // no need to check or grow the buffer length
				break;
			case GS_LINESTRIP:
			case GS_TRIANGLESTRIP:
				vtx_buff.head = head + 1;
				[[fallthrough]];
			case GS_TRIANGLEFAN:
				if (tail >= m_max_vertex_count)
					GrowVertexBuffer(); // in case too many vertices were skipped
				break;
			default:
				ASSUME(0);
		}

		return;
	}

	if (idx_buff.tail == 0 /* && ((m_backed_up_ctx != m_env.PRIM.CTXT) || m_dirty_gs_regs)*/)
	{
		const int ctx = m_env.PRIM.CTXT;
		std::memcpy(&m_prev_env, &m_env, 88);
		std::memcpy(&m_prev_env.CTXT[ctx], &m_env.CTXT[ctx], 96);
		std::memcpy(&m_prev_env.CTXT[ctx].offset, &m_env.CTXT[ctx].offset, sizeof(m_env.CTXT[ctx].offset));
		std::memcpy(&m_prev_env.CTXT[ctx].scissor, &m_env.CTXT[ctx].scissor, sizeof(m_env.CTXT[ctx].scissor));
		m_dirty_gs_regs = 0;
		m_backed_up_ctx = m_env.PRIM.CTXT;

		if (GSConfig.UserHacks_DrawBuffering)
			SetDrawBufferEnv();
	}

	if (tail >= m_max_vertex_count)
		GrowVertexBuffer();

	u16* RESTRICT buff = &idx_buff.buff[idx_buff.tail];

	switch (prim)
	{
		case GS_POINTLIST:
			buff[0] = static_cast<u16>(head + 0);
			vtx_buff.head = head + 1;
			vtx_buff.next = head + 1;
			idx_buff.tail += 1;
			break;
		case GS_LINELIST:
			buff[0] = static_cast<u16>(head + 0);
			buff[1] = static_cast<u16>(head + 1);
			vtx_buff.head = head + 2;
			vtx_buff.next = head + 2;
			idx_buff.tail += 2;
			break;
		case GS_LINESTRIP:
			if (next < head)
			{
				vtx_buff.buff[next + 0] = vtx_buff.buff[head + 0];
				vtx_buff.buff[next + 1] = vtx_buff.buff[head + 1];
				head = next;
				vtx_buff.tail = next + 2;
			}
			buff[0] = static_cast<u16>(head + 0);
			buff[1] = static_cast<u16>(head + 1);
			vtx_buff.head = head + 1;
			vtx_buff.next = head + 2;
			idx_buff.tail += 2;
			break;
		case GS_TRIANGLELIST:
			buff[0] = static_cast<u16>(head + 0);
			buff[1] = static_cast<u16>(head + 1);
			buff[2] = static_cast<u16>(head + 2);
			vtx_buff.head = head + 3;
			vtx_buff.next = head + 3;
			idx_buff.tail += 3;
			break;
		case GS_TRIANGLESTRIP:
			if (next < head)
			{
				vtx_buff.buff[next + 0] = vtx_buff.buff[head + 0];
				vtx_buff.buff[next + 1] = vtx_buff.buff[head + 1];
				vtx_buff.buff[next + 2] = vtx_buff.buff[head + 2];
				head = next;
				vtx_buff.tail = next + 3;
			}
			buff[0] = static_cast<u16>(head + 0);
			buff[1] = static_cast<u16>(head + 1);
			buff[2] = static_cast<u16>(head + 2);
			vtx_buff.head = head + 1;
			vtx_buff.next = head + 3;
			idx_buff.tail += 3;
			break;
		case GS_TRIANGLEFAN:
			// TODO: remove gaps, next == head && head < tail - 3 || next > head && next < tail - 2 (very rare)
			buff[0] = static_cast<u16>(head + 0);
			buff[1] = static_cast<u16>(tail - 2);
			buff[2] = static_cast<u16>(tail - 1);
			vtx_buff.next = tail;
			idx_buff.tail += 3;
			break;
		case GS_SPRITE:
			buff[0] = static_cast<u16>(head + 0);
			buff[1] = static_cast<u16>(head + 1);

			// Update the first vert's Q for ease of doing Autoflush
			if (!m_env.PRIM.FST)
				vtx_buff.buff[buff[0]].RGBAQ.Q = vtx_buff.buff[buff[1]].RGBAQ.Q;

			vtx_buff.head = head + 2;
			vtx_buff.next = head + 2;
			idx_buff.tail += 2;
			break;
		default:
			ASSUME(0);
	}

	// Update rectangle for the current draw. Needs exclusive endpoints.
	const GSVector4i draw_rect = bbox.sra32<4>() + GSVector4i(0, 0, 1, 1);
	if (idx_buff.tail != n)
		temp_draw_rect = temp_draw_rect.runion(draw_rect);
	else
		temp_draw_rect = draw_rect;
	temp_draw_rect = temp_draw_rect.rintersect(m_context->scissor.in);

	constexpr u32 max_vertices = MaxVerticesForPrim(prim);
	if (max_vertices != 0 && vtx_buff.tail >= max_vertices)
		Flush(VERTEXCOUNT);
}

/// Checks if region repeat is used (applying it does something to at least one of the values in min...max)
/// Also calculates the real min and max values seen after applying the region repeat to all values in min...max
static bool UsesRegionRepeat(int fix, int msk, int min, int max, int* min_out, int* max_out)
{
	if ((min < 0) != (max < 0))
	{
		// Algorithm doesn't work properly if bits overflow when incrementing (happens on the -1 → 0 crossing)
		// Conveniently, crossing zero guarantees you use the full range
		*min_out = fix;
		*max_out = (fix | msk) + 1;
		return true;
	}

	const int cleared_bits = ~msk & ~fix; // Bits that are always cleared by applying msk and fix
	const int set_bits = fix; // Bits that are always set by applying msk and fix
	unsigned long msb;
	int variable_bits = min ^ max;
	if (_BitScanReverse(&msb, variable_bits))
		variable_bits |= (1 << msb) - 1; // Fill in all lower bits

	const int always_set = min & ~variable_bits;   // Bits that are set in every value in min...max
	const int sometimes_set = min | variable_bits; // Bits that are set in at least one value in min...max

	const bool sets_bits = (set_bits | always_set) != always_set; // At least one bit in min...max is set by applying msk and fix
	const bool clears_bits = (cleared_bits & sometimes_set) != 0; // At least one bit in min...max is cleared by applying msk and fix

	const int overwritten_variable_bits = (cleared_bits | set_bits) & variable_bits;
	// A variable bit that's `0` in `min` will at some point switch to a `1` (because it's variable)
	// When it does, all bits below it will switch to a `0` (that's how incrementing works)
	// If the 0 to 1 switch is reflected in the final output (not masked and not replaced by a fixed value),
	// the final value would be larger than the previous.  Otherwise, the final value will be less.
	// The true minimum value is `min` with all bits below the most significant replaced variable `0` bit cleared
	const int min_overwritten_variable_zeros = ~min & overwritten_variable_bits;
	if (_BitScanReverse(&msb, min_overwritten_variable_zeros))
		min &= (~0u << msb);
	// Similar thing for max, but the first masked `1` bit
	const int max_overwritten_variable_ones = max & overwritten_variable_bits;
	if (_BitScanReverse(&msb, max_overwritten_variable_ones))
		max |= (1 << msb) - 1;

	*min_out = (msk & min) | fix;
	*max_out = ((msk & max) | fix) + 1;

	return sets_bits || clears_bits;
}

GSState::TextureMinMaxResult GSState::GetTextureMinMax(GIFRegTEX0 TEX0, GIFRegCLAMP CLAMP, bool linear, bool clamp_to_tsize)
{
	// TODO: some of the +1s can be removed if linear == false

	const int tw = TEX0.TW;
	const int th = TEX0.TH;

	const int w = 1 << tw;
	const int h = 1 << th;
	const int tw_mask = (1 << tw) - 1;
	const int th_mask = (1 << th) - 1;

	GSVector4i tr(0, 0, w, h);

	const int wms = CLAMP.WMS;
	const int wmt = CLAMP.WMT;

	const int minu = (int)CLAMP.MINU;
	const int minv = (int)CLAMP.MINV;
	const int maxu = (int)CLAMP.MAXU;
	const int maxv = (int)CLAMP.MAXV;

	GSVector4i vr = tr;

	switch (wms)
	{
		case CLAMP_REPEAT:
			break;
		case CLAMP_CLAMP:
			break;
		case CLAMP_REGION_CLAMP:
			vr.x = minu;
			vr.z = maxu + 1;
			break;
		case CLAMP_REGION_REPEAT:
			vr.x = maxu;
			vr.z = (maxu | minu) + 1;
			break;
		default:
			ASSUME(0);
	}

	switch (wmt)
	{
		case CLAMP_REPEAT:
			break;
		case CLAMP_CLAMP:
			break;
		case CLAMP_REGION_CLAMP:
			vr.y = minv;
			vr.w = maxv + 1;
			break;
		case CLAMP_REGION_REPEAT:
			vr.y = maxv;
			vr.w = (maxv | minv) + 1;
			break;
		default:
			ASSUME(0);
	}

	// Software renderer fixes TEX0 so that TW/TH contain MAXU/MAXV.
	// Hardware renderer doesn't, and handles it in the texture cache, so don't clamp here.
	if (clamp_to_tsize)
		vr = vr.rintersect(tr);
	else
		tr = tr.runion(vr);

	u8 uses_border = 0;

	if (m_vt.m_max.t.x >= FLT_MAX || m_vt.m_min.t.x <= -FLT_MAX ||
		m_vt.m_max.t.y >= FLT_MAX || m_vt.m_min.t.y <= -FLT_MAX)
	{
		// If any of the min/max values are +-FLT_MAX we can't rely on them
		// so just assume full texture.
		uses_border = 0xF;
	}
	else
	{
		// Optimisation aims to reduce the amount of texture loaded to only the bit which will be read
		GSVector4 st = m_vt.m_min.t.xyxy(m_vt.m_max.t);
		if (linear)
		{
			st += GSVector4(-0.5f, 0.5f).xxyy();
			
			// If it's the start of the texture and our little adjustment is all that pushed it over, clamp it to 0.
			// This stops the border check failing when using repeat but needed less than the full texture
			// since this was making it take the full texture even though it wasn't needed.
			if (!clamp_to_tsize)
			{
				const u32 mask = (m_vt.m_min.t.floor() == GSVector4::zero()).mask();
				if (mask & 1) // X == 0
					st.x = st.max(GSVector4::zero()).x;
				if (mask & 2) // Y == 0
					st.y = st.max(GSVector4::zero()).y;
			}
		}

		// draw will get scissored, adjust UVs to suit
		const GSVector2 pos_range(std::max(m_vt.m_max.p.x - m_vt.m_min.p.x, 1.0f), std::max(m_vt.m_max.p.y - m_vt.m_min.p.y, 1.0f));
		const GSVector2 uv_range(m_vt.m_max.t.x - m_vt.m_min.t.x, m_vt.m_max.t.y - m_vt.m_min.t.y);
		const GSVector2 grad(uv_range / pos_range);
		// Adjust texture range when sprites get scissor clipped. Since we linearly interpolate, this
		// optimization doesn't work when perspective correction is enabled.
		// Allowing for quads when the gradiant is 1. It's not guaranteed (would need to check the grandient on each vector), but should be close enough.
		if (m_primitive_covers_without_gaps != NoGapsType::GapsFound && (m_vt.m_primclass == GS_SPRITE_CLASS || (m_vt.m_primclass == GS_TRIANGLE_CLASS && grad.x == 1.0f && grad.y == 1.0f && TrianglesAreQuads(false))))
		{
			// When coordinates are fractional, GS appears to draw to the right/bottom (effectively
			// taking the ceiling), not to the top/left (taking the floor).
			const GSVector4i int_rc(m_vt.m_min.p.ceil().xyxy(m_vt.m_max.p.floor()));
			const GSVector4i scissored_rc(int_rc.rintersect(m_context->scissor.in));
			if (!int_rc.eq(scissored_rc))
			{
				const GSVertex* vert_first = &m_vertex->buff[m_index->buff[0]];
				const GSVertex* vert_second = &m_vertex->buff[m_index->buff[1]];
				const GSVertex* vert_third = &m_vertex->buff[m_index->buff[2]];

				GSVector4 new_st = st;
				bool u_forward_check = PRIM->FST ? (vert_first->U < vert_second->U) : ((vert_first->ST.S / vert_first->RGBAQ.Q) < (vert_second->ST.S / vert_first->RGBAQ.Q));
				bool x_forward_check = vert_first->XYZ.X < vert_second->XYZ.X;

				if (m_vt.m_primclass == GS_TRIANGLE_CLASS)
				{
					u_forward_check |= PRIM->FST ? (vert_first->U < vert_third->U) : ((vert_first->ST.S / vert_first->RGBAQ.Q) < (vert_third->ST.S / vert_third->RGBAQ.Q));
					x_forward_check |= vert_first->XYZ.X < vert_third->XYZ.X;
				}

				// Check if the UV coords are going in a different direction to the verts, if they match direction, no need to swap
				const bool swap_x = u_forward_check != x_forward_check;

				if (int_rc.left < scissored_rc.left)
				{
					if (!swap_x)
						new_st.x += floor(static_cast<float>(scissored_rc.left - int_rc.left) * grad.x);
					else
						new_st.z -= floor(static_cast<float>(scissored_rc.left - int_rc.left) * grad.x);
				}
				if (int_rc.right > scissored_rc.right)
				{
					if (!swap_x)
						new_st.z -= floor(static_cast<float>(int_rc.right - scissored_rc.right) * grad.x);
					else
						new_st.x += floor(static_cast<float>(int_rc.right - scissored_rc.right) * grad.x);
				}
				// we need to check that it's not going to repeat over the non-clipped part
				if (wms != CLAMP_REGION_REPEAT && (wms != CLAMP_REPEAT || (static_cast<int>(new_st.x) & ~tw_mask) == (static_cast<int>(new_st.z - 1) & ~tw_mask)))
				{
					st.x = new_st.x;
					st.z = new_st.z;
				}
				bool v_forward_check = PRIM->FST ? (vert_first->V < vert_second->V) : ((vert_first->ST.T / vert_first->RGBAQ.Q) < (vert_second->ST.T / vert_first->RGBAQ.Q));
				bool y_forward_check = vert_first->XYZ.Y < vert_second->XYZ.Y;

				if (m_vt.m_primclass == GS_TRIANGLE_CLASS)
				{
					v_forward_check |= PRIM->FST ? (vert_first->V < vert_third->V) : ((vert_first->ST.T / vert_first->RGBAQ.Q) < (vert_third->ST.T / vert_third->RGBAQ.Q));
					y_forward_check |= vert_first->XYZ.Y < vert_third->XYZ.Y;
				}

				const bool swap_y = v_forward_check != y_forward_check;

				if (int_rc.top < scissored_rc.top)
				{
					if (!swap_y)
						new_st.y += floor(static_cast<float>(scissored_rc.top - int_rc.top) * grad.y);
					else
						new_st.w -= floor(static_cast<float>(scissored_rc.top - int_rc.top) * grad.y);
				}
				if (int_rc.bottom > scissored_rc.bottom)
				{
					if (!swap_y)
						new_st.w -= floor(static_cast<float>(int_rc.bottom - scissored_rc.bottom) * grad.y);
					else
						new_st.y += floor(static_cast<float>(int_rc.bottom - scissored_rc.bottom) * grad.y);
				}
				if (wmt != CLAMP_REGION_REPEAT && (wmt != CLAMP_REPEAT || (static_cast<int>(new_st.y) & ~th_mask) == (static_cast<int>(new_st.w - 1) & ~th_mask)))
				{
					st.y = new_st.y;
					st.w = new_st.w;
				}
			}
		}

		const GSVector4i uv = GSVector4i(st.floor());
		uses_border = GSVector4::cast((uv < vr).blend32<0xc>(uv >= vr)).mask();

		// Need to make sure we don't oversample, this can cause trouble in grabbing textures.
		// This may be inaccurate depending on the draw, but adding 1 all the time is wrong too.
		// FIXME: It breaks sw renderer so let's still use 1 for SW mode for now.
		const int inclusive_x_req = GSIsHardwareRenderer() ? (((m_vt.m_primclass < GS_TRIANGLE_CLASS) || (grad.x < 1.0f || (grad.x == 1.0f && m_vt.m_max.p.x != floor(m_vt.m_max.p.x)))) ? 1 : 0) : 1;
		const int inclusive_y_req = GSIsHardwareRenderer() ? (((m_vt.m_primclass < GS_TRIANGLE_CLASS) || (grad.y < 1.0f || (grad.y == 1.0f && m_vt.m_max.p.y != floor(m_vt.m_max.p.y)))) ? 1 : 0) : 1;
	
		// Roughly cut out the min/max of the read (Clamp)
		switch (wms)
		{
			case CLAMP_REPEAT:
				if ((uv.x & ~tw_mask) == (uv.z & ~tw_mask))
				{
					vr.x = std::max(vr.x, uv.x & tw_mask);
					vr.z = std::min(vr.z, (uv.z & tw_mask) + inclusive_x_req);
				}
				break;
			case CLAMP_CLAMP:
			case CLAMP_REGION_CLAMP:
				if (vr.x < uv.x)
					vr.x = std::min(uv.x, vr.z - 1);
				if (vr.z > (uv.z + 1))
					vr.z = std::max(uv.z, vr.x) + inclusive_x_req;
				break;
			case CLAMP_REGION_REPEAT:
				if (UsesRegionRepeat(maxu, minu, uv.x, uv.z, &vr.x, &vr.z) || maxu >= tw)
					uses_border |= TextureMinMaxResult::USES_BOUNDARY_U;
				break;
		}

		switch (wmt)
		{
			case CLAMP_REPEAT:
				if ((uv.y & ~th_mask) == (uv.w & ~th_mask))
				{
					vr.y = std::max(vr.y, uv.y & th_mask);
					vr.w = std::min(vr.w, (uv.w & th_mask) + inclusive_y_req);
				}
				break;
			case CLAMP_CLAMP:
			case CLAMP_REGION_CLAMP:
				if (vr.y < uv.y)
					vr.y = std::min(uv.y, vr.w - 1);
				if (vr.w > (uv.w + 1))
					vr.w = std::max(uv.w, vr.y) + inclusive_y_req;
				break;
			case CLAMP_REGION_REPEAT:
				if (UsesRegionRepeat(maxv, minv, uv.y, uv.w, &vr.y, &vr.w) || maxv >= th)
					uses_border |= TextureMinMaxResult::USES_BOUNDARY_V;
				break;
		}
	}

	vr = vr.rintersect(tr);

	// This really shouldn't happen now except with the clamping region set entirely outside the texture,
	// special handling should be written for that case.
	if (vr.rempty())
	{
		// NOTE: this can happen when texcoords are all outside the texture or clamping area is zero, but we can't
		// let the texture cache update nothing, the sampler will still need a single texel from the border somewhere
		// examples:
		// - THPS (no visible problems)
		// - NFSMW (strange rectangles on screen, might be unrelated)
		// - Lupin 3rd (huge problems, textures sizes seem to be randomly specified)

		const bool inc_x = vr.x < tr.z;
		const bool inc_y = vr.y < tr.w;
		vr = (vr + GSVector4i(inc_x ? 0 : -1, inc_y ? 0 : -1, inc_x ? 1 : 0, inc_y ? 1 : 0)).rintersect(tr);
	}
	else if (vr.xxzz().rempty())
	{
		const bool inc_x = vr.x < tr.z;
		vr = (vr + GSVector4i(inc_x ? 0 : -1, 0, inc_x ? 1 : 0, 0)).rintersect(tr);
	}
	else if (vr.yyww().rempty())
	{
		const bool inc_y = vr.y < tr.w;
		vr = (vr + GSVector4i(0, inc_y ? 0 : -1, 0, inc_y ? 1 : 0)).rintersect(tr);
	}

	return { vr, uses_border };
}

void GSState::CalcAlphaMinMax(const int tex_alpha_min, const int tex_alpha_max)
{
	if (m_vt.m_alpha.valid && tex_alpha_min == 0 && tex_alpha_max == 255)
		return;

	// We wanted to force an update as we now know the alpha of the non-indexed texture.
	// Limit max to 255 as we send 500 when we don't know, makes calculating 24/16bit easier.
	int min = tex_alpha_min, max = std::min(tex_alpha_max, 255);

	if (IsCoverageAlphaFixedOne())
	{
		// HW renderer doesn't support AA1, assume alpha is constant 128.
		min = 128;
		max = 128;
	}
	else
	{
		const GSDrawingContext* context = m_context;
		GSVector4i a = m_vt.m_min.c.uph32(m_vt.m_max.c).zzww();
		if (PRIM->TME && context->TEX0.TCC)
		{
			const GSDrawingEnvironment& env = *m_draw_env;

			switch (GSLocalMemory::m_psm[context->TEX0.PSM].fmt)
			{
				case 0:
					a.y = min;
					a.w = max;
					break;
				case 1:
					// If we're using the alpha from the texture, not the whole range, we can just use tex_alpha_min/max.
					// AEM and TA0 re precomputed with GSBlock::ReadAndExpandBlock24, so already worked out for tex_alpha.
					a.y = (tex_alpha_max < INVALID_ALPHA_MINMAX) ? min : (env.TEXA.AEM ? 0 : env.TEXA.TA0);
					a.w = (tex_alpha_max < INVALID_ALPHA_MINMAX) ? max : env.TEXA.TA0;
					break;
				case 2:
					// If we're using the alpha from the texture, not the whole range, we can just use tex_alpha_min/max.
					// AEM, TA0 and TA1 are precomputed with GSBlock::ReadAndExpandBlock16, so already worked out for tex_alpha.
					a.y = (tex_alpha_max < INVALID_ALPHA_MINMAX) ? min : (env.TEXA.AEM ? 0 : std::min(env.TEXA.TA0, env.TEXA.TA1));
					a.w = (tex_alpha_max < INVALID_ALPHA_MINMAX) ? max : std::max(env.TEXA.TA0, env.TEXA.TA1);
					break;
				case 3:
					if (tex_alpha_max < INVALID_ALPHA_MINMAX)
					{
						a.y = min;
						a.w = max;
					}
					else
					{
						m_mem.m_clut.GetAlphaMinMax32(a.y, a.w);
					}
					break;
				default:
					ASSUME(0);
			}

			switch (context->TEX0.TFX)
			{
				case TFX_MODULATE:
					a.x = (a.x * a.y) >> 7;
					a.z = (a.z * a.w) >> 7;
					if (a.x > 0xff)
						a.x = 0xff;
					if (a.z > 0xff)
						a.z = 0xff;
					break;
				case TFX_DECAL:
					a.x = a.y;
					a.z = a.w;
					break;
				case TFX_HIGHLIGHT:
					a.x = a.x + a.y;
					a.z = a.z + a.w;
					if (a.x > 0xff)
						a.x = 0xff;
					if (a.z > 0xff)
						a.z = 0xff;
					break;
				case TFX_HIGHLIGHT2:
					a.x = a.y;
					a.z = a.w;
					break;
				default:
					ASSUME(0);
			}
		}
		min = a.x;
		max = a.z;
	}

#if defined(PCSX2_PS4)
	// 188/189 in the app, "A/B en un dibujo": each slot's final alpha range (texture and vertex colours: the 188's test showed the
	// texture's alone isn't enough) on the first try, then both slots with the union on the second: a wider range only leads to
	// more careful choices, right for both.
	if (m_forja_ab_alpha_rec)
	{
		m_forja_ab_talpha[m_forja_ab_alpha_pass][0] = min;
		m_forja_ab_talpha[m_forja_ab_alpha_pass][1] = max;
		m_forja_ab_talpha_ok[m_forja_ab_alpha_pass] = true;
	}
	if (m_forja_ab_alpha_ovr)
	{
		min = m_forja_ab_ovr[0];
		max = m_forja_ab_ovr[1];
	}
#endif
	m_vt.m_alpha.min = min;
	m_vt.m_alpha.max = max;
	m_vt.m_alpha.depth_min = min;
	m_vt.m_alpha.depth_max = max;
	m_vt.m_alpha.valid = true;

	if (IsCoverageAlphaSupported())
	{
		// Expand the alpha range depending on what the AA1 can do to the alpha.
		
		if (PRIM->ABE)
		{
			// ABE==1: Coverage is used for alpha only used when incoming alpha is exactly 128.
			// If 128 is in the incoming range, expand it down to 0, since edges could be 0-127.
			// Don't change depth min, since depth isn't written on the edges.
			if (min <= 128 && 128 <= max)
			{
				m_vt.m_alpha.min = std::min(0, min);
			}
		}
		else
		{
			// ABE==0: Coverage is always used for alpha, so assume exactly 0-128.
			// Assume exactly 128 for depth, since depth isn't written on the edges.
			m_vt.m_alpha.min = 0;
			m_vt.m_alpha.max = 128;
			m_vt.m_alpha.depth_min = 128;
			m_vt.m_alpha.depth_max = 128;
		}
	}
}

void GSState::CorrectATEAlphaMinMax(const u32 atst, const int aref)
{
	const GSVertexTrace::VertexAlpha& aminmax = GetAlphaMinMax();
	int amin = aminmax.min;
	int amax = aminmax.max;
	switch (atst)
	{
		case ATST_LESS:
			amin = std::min(amin, std::max(aref - 1, amin));
			amax = std::min(amax, std::max(aref - 1, amin));
			break;
		case ATST_LEQUAL:
			amin = std::min(amin, std::max(aref, amin));
			amax = std::min(amax, std::max(aref, amin));
			break;
		case ATST_EQUAL:
			amax = aref;
			amin = aref;
			break;
		case ATST_GEQUAL:
			amax = std::max(amax, std::min(aref, amax));
			amin = std::max(amin, std::min(aref, amax));
			break;
		case ATST_GREATER:
			amax = std::max(amax, std::min(aref + 1, amax));
			amin = std::max(amin, std::min(aref + 1, amax));
			break;
		default:
			break;
	}

	m_vt.m_alpha.min = amin;
	m_vt.m_alpha.max = amax;
}

bool GSState::TryAlphaTest(u32& fm, u32& zm)
{
	// Shortcut for the easy case
	if (m_context->TEST.ATST == ATST_ALWAYS)
		return true;

	const u32 framemask = GSLocalMemory::m_psm[m_context->FRAME.PSM].fmsk;
	const u32 framemaskalpha = GSLocalMemory::m_psm[m_context->FRAME.PSM].fmsk & 0xFF000000;
	const u32 fail_type = m_context->TEST.GetAFAIL(m_context->FRAME.PSM);
	// Alpha test can only control the write of some channels. If channels are already masked
	// the alpha test is therefore a nop.
	switch (fail_type)
	{
		case AFAIL_KEEP:
			break;
		case AFAIL_FB_ONLY:
			if (zm == 0xFFFFFFFF)
				return true;
			break;
		case AFAIL_ZB_ONLY:
			if ((fm & framemask) == framemask)
				return true;
			break;
		case AFAIL_RGB_ONLY:
			if (zm == 0xFFFFFFFF && (fm & framemaskalpha) == framemaskalpha)
				return true;
			break;
		default:
			pxFailRel("Impossible.");
			break;
	}

	enum AlphaTestResult
	{
		UNKNOWN,
		ALL_PASS,
		ALL_FAIL,
	};

	AlphaTestResult result, depth_result;

	if (m_context->TEST.ATST == ATST_NEVER)
	{
		// Shortcut for NEVER to avoid GetAlphaMinMax below.
		result = ALL_FAIL;
		depth_result = ALL_FAIL;
	}
	else
	{
		const GSVertexTrace::VertexAlpha& aminmax = GetAlphaMinMax();

		const int aref = m_context->TEST.AREF;

		const auto GetResult = [&](int amin, int amax) {
			switch (m_context->TEST.ATST)
			{
				case ATST_NEVER:
					return ALL_FAIL;
				case ATST_ALWAYS:
					return ALL_PASS;
				case ATST_LESS:
				{
					if (amax < aref)
						return ALL_PASS;
					else if (amin >= aref)
						return ALL_FAIL;
					else
						return UNKNOWN;
				}
				case ATST_LEQUAL:
				{
					if (amax <= aref)
						return ALL_PASS;
					else if (amin > aref)
						return ALL_FAIL;
					else
						return UNKNOWN;
				}
				case ATST_EQUAL:
				{
					if (amin == aref && amax == aref)
						return ALL_PASS;
					else if (amin > aref || amax < aref)
						return ALL_FAIL;
					else
						return UNKNOWN;
				}
				case ATST_GEQUAL:
				{
					if (amin >= aref)
						return ALL_PASS;
					else if (amax < aref)
						return ALL_FAIL;
					else
						return UNKNOWN;
				}
				case ATST_GREATER:
				{
					if (amin > aref)
						return ALL_PASS;
					else if (amax <= aref)
						return ALL_FAIL;
					else
						return UNKNOWN;
				}
				case ATST_NOTEQUAL:
				{
					if (amin == aref && amax == aref)
						return ALL_FAIL;
					else if (amin > aref || amax < aref)
						return ALL_PASS;
					else
						return UNKNOWN;
				}
				default:
					pxFailRel("Impossible");
					return UNKNOWN;
			}
		};

		result = GetResult(aminmax.min, aminmax.max);
		depth_result = (result != UNKNOWN) ? result : GetResult(aminmax.depth_min, aminmax.depth_max);
	}

	const u32 fail_fm = (result == ALL_FAIL) ? 0xffffffff : 0x0;
	const u32 fail_zm = (depth_result == ALL_FAIL) ? 0xffffffff : 0x0;

	switch (fail_type)
	{
		case AFAIL_KEEP:
			fm |= fail_fm;
			zm |= fail_zm;
			break;
		case AFAIL_FB_ONLY:
			zm |= fail_zm;
			break;
		case AFAIL_ZB_ONLY:
			fm |= fail_fm;
			break;
		case AFAIL_RGB_ONLY:
			fm |= (fail_fm & 0xff000000);
			zm |= fail_zm;
			break;
		default:
			pxFailRel("Impossible.");
			break;
	}

	return result != UNKNOWN;
}

bool GSState::IsFlatShaded()
{
	return m_vt.m_eq.rgba == 0xFFFF || m_vt.m_primclass == GS_SPRITE_CLASS ||
	       m_vt.m_primclass == GS_POINT_CLASS || !PRIM->IIP;
}

bool GSState::IsOpaque()
{
	if (PRIM->AA1)
		return false;

	if (!PRIM->ABE)
		return true;

	const GSDrawingContext* context = m_context;
	const u32 fmsk = GSLocalMemory::m_psm[context->FRAME.PSM].fmsk;

	// If we aren't drawing color, it's equivilant to opaque.
	if ((context->FRAME.FBMSK & fmsk) == (fmsk & 0x00FFFFFF))
		return true;

	int amin = 0;
	int amax = 0xff;

	if (context->ALPHA.A != context->ALPHA.B)
	{
		if (context->ALPHA.C == 0)
		{
			amin = GetAlphaMinMax().min;
			amax = GetAlphaMinMax().max;
		}
		else if (context->ALPHA.C == 1)
		{
			if (context->FRAME.PSM == PSMCT24 || context->FRAME.PSM == PSMZ24)
				amin = amax = 0x80;
		}
		else if (context->ALPHA.C == 2)
		{
			amin = amax = context->ALPHA.FIX;
		}
	}

	return context->ALPHA.IsOpaque(amin, amax);
}

bool GSState::IsMipMapDraw()
{
	return m_context->TEX1.MXL > 0 && m_context->TEX1.MMIN >= 2 && m_context->TEX1.MMIN <= 5 && m_vt.m_lod.y > 0;
}

bool GSState::IsMipMapActive()
{
	return m_mipmap && IsMipMapDraw();
}

bool GSState::IsCoverageAlpha()
{
	return PRIM->AA1 && (m_vt.m_primclass == GS_LINE_CLASS || m_vt.m_primclass == GS_TRIANGLE_CLASS);
}

bool GSState::IsCoverageAlphaFixedOne()
{
	return IsCoverageAlpha() && !PRIM->ABE && !IsCoverageAlphaSupported();
}

bool GSState::IsCoverageAlphaSupported()
{
	pxFailRel("Not implemented");
	return false;
}

GIFRegTEX0 GSState::GetTex0Layer(u32 lod)
{
	// Shortcut
	if (lod == 0)
		return m_context->TEX0;

	GIFRegTEX0 TEX0 = m_context->TEX0;

	switch (lod)
	{
		case 1:
			TEX0.TBP0 = m_context->MIPTBP1.TBP1;
			TEX0.TBW = m_context->MIPTBP1.TBW1;
			break;
		case 2:
			TEX0.TBP0 = m_context->MIPTBP1.TBP2;
			TEX0.TBW = m_context->MIPTBP1.TBW2;
			break;
		case 3:
			TEX0.TBP0 = m_context->MIPTBP1.TBP3;
			TEX0.TBW = m_context->MIPTBP1.TBW3;
			break;
		case 4:
			TEX0.TBP0 = m_context->MIPTBP2.TBP4;
			TEX0.TBW = m_context->MIPTBP2.TBW4;
			break;
		case 5:
			TEX0.TBP0 = m_context->MIPTBP2.TBP5;
			TEX0.TBW = m_context->MIPTBP2.TBW5;
			break;
		case 6:
			TEX0.TBP0 = m_context->MIPTBP2.TBP6;
			TEX0.TBW = m_context->MIPTBP2.TBW6;
			break;
		default:
			Console.Error("GS: Invalid guest lod setting. Please report: https://github.com/PCSX2/pcsx2/issues");
	}

	// Correct the texture size
	if (TEX0.TH <= lod)
		TEX0.TH = 0;
	else
		TEX0.TH -= lod;

	if (TEX0.TW <= lod)
		TEX0.TW = 0;
	else
		TEX0.TW -= lod;

	return TEX0;
}

// Fix large ST coorindates that may cause graphical glitches.
template <u32 primclass>
void GSState::RewriteVerticesIfLargeSTImpl(const GSVector4& large_val, bool check_clamp_mode)
{
	// Need to be texture mapping with ST and not have so many vertices that rewritten indices will overflow.
	if (PRIM->TME && PRIM->FST == 0)
	{
		const float tw = static_cast<float>(1 << m_context->TEX0.TW);
		const float th = static_cast<float>(1 << m_context->TEX0.TH);
		const GSVector4 tsize = GSVector4(tw, th, 1.0f, 1.0f);

		// Only rewrite big/small S or T when the clamping mode is CLAMP or REGION_CLAMP (if requested).
		const GIFRegCLAMP& clamp = m_context->CLAMP;
		const GSVector4 clamp_mask =
			check_clamp_mode ?
				GSVector4::cast(GSVector4i(
					(clamp.WMS == CLAMP_CLAMP || clamp.WMS == CLAMP_REGION_CLAMP) ? 0xFFFFFFFF : 0,
					(clamp.WMT == CLAMP_CLAMP || clamp.WMT == CLAMP_REGION_CLAMP) ? 0xFFFFFFFF : 0,
					0,
					0)) :
				GSVector4::cast(GSVector4i::cxpr(0xFFFFFFFF));

		const GSVector4 tex_bbox = m_vt.m_min.t.xyxy(m_vt.m_max.t) / tsize.xyxy();
		const bool large_st = ((tex_bbox.abs() >= large_val) & clamp_mask).mask() || m_vt.nan.value;

		if (large_st)
		{
			GL_PUSH("Large ST detected, rewriting vertices.");
			if (m_index->tail > UINT16_MAX)
			{
				GL_INS("Too many vertices to rewrite safely, exiting.");
				DevCon.Warning("Large ST detected but too many vertices to rewrite safely.");
				return;
			}

			constexpr int n = GSUtil::GetClassVertexCount(primclass);

			// Make sure the copy buffer is large enough.
			while (m_max_vertex_count < m_index->tail)
				GrowVertexBuffer();

			GSVertex* RESTRICT vertex = m_vertex->buff;
			GSVertex* RESTRICT vertex_copy = m_vertex->buff_copy;
			u16* RESTRICT index = m_index->buff;
			const int count = static_cast<int>(m_index->tail);

			for (int i = 0; i < count; i += n)
			{
				GSVector4 stcq[n];

				// Load STQ for this primitive.
				for (int j = 0; j < n; j++)
					stcq[j] = GSVector4::cast(GSVector4i(vertex[index[i + j]].m[0]));

				// Perform Q division and see which values need to be rewritten.
				GSVector4 uv[n];
				GSVector4 small{}, big{}, nan{};
				for (int j = 0; j < n; j++)
				{
					// For sprites always use Q of second vertex.
					const GSVector4 q = primclass == GS_SPRITE_CLASS ? stcq[1].wwww() : stcq[j].wwww();
					uv[j] = (stcq[j] / q).xyzw(GSVector4::zero());
					small |= (uv[j] <= -large_val);
					big |= (uv[j] >= large_val);
					nan |= (uv[j] != uv[j]);
				}

				// Get the new values for fields that will be rewritten.
				// The follows rules are used:
				// 1. If there are small values but not big or nans, make all vertices small.
				// 2. If there are big values but not small or nans, make all vertices big.
				// 3. If there are both big and small values, or nans, make all vertices zero.
				GSVector4 uv_new = GSVector4::zero();
				uv_new = uv_new.blend32(-large_val, small);
				uv_new = uv_new.blend32(large_val, big);
				uv_new = uv_new.blend32(GSVector4::zero(), (small & big) | nan);

				const GSVector4 rewrite = (((small | big) & clamp_mask) | nan).xyxy(GSVector4::zero());

				// If both S and T are rewritten, no point in keeping Q. Just set it to 1.0f;
				if ((rewrite.mask() & 3) == 3)
				{
					for (int j = 0; j < n; j++)
						stcq[j] = stcq[j].template insert32<0, 3>(GSVector4::m_one);
				}

				// Rewrite the fields that require it and write to the copy buffer.
				for (int j = 0; j < n; j++)
				{
					// For sprites always use Q of second vertex.
					const GSVector4 q = (primclass == GS_SPRITE_CLASS) ? stcq[1].wwww() : stcq[j].wwww();
					stcq[j] = stcq[j].blend32(uv_new * q, rewrite);

					vertex_copy[i + j].m[0] = GSVector4i::cast(stcq[j]);
					vertex_copy[i + j].m[1] = vertex[index[i + j]].m[1];
					index[i + j] = i + j;
				}
			}

			// Swap the buffers and fix the counts.
			std::swap(m_vertex->buff, m_vertex->buff_copy);
			m_vertex->head = m_vertex->next = m_vertex->tail = m_index->tail;

			// Recalculate ST min/max/eq in the vertex trace.
			GSVector4 tmin = GSVector4::cxpr(FLT_MAX);
			GSVector4 tmax = GSVector4::cxpr(-FLT_MAX);
			for (int i = 0; i < count; i += n)
			{
				for (int j = 0; j < n; j++)
				{
					GSVector4 stcq = GSVector4::cast(GSVector4i(m_vertex->buff[i + j].m[0]));
					const float q = (primclass == GS_SPRITE_CLASS) ? m_vertex->buff[i + 1].RGBAQ.Q : stcq.w;
					stcq = (stcq / q).xyzw(stcq);

					tmin = tmin.min(stcq);
					tmax = tmax.max(stcq);
				}
			}
			m_vt.m_min.t = tmin.xyww() * tsize;
			m_vt.m_max.t = tmax.xyww() * tsize;
			m_vt.m_eq.stq = (m_vt.m_min.t == m_vt.m_max.t).mask();

			// Dump vertices if needed.
			if (GSConfig.ShouldDump(s_n, g_perfmon.GetFrame()) && GSConfig.SaveInfo)
			{
				DumpVertices(GetDrawDumpPath("%05d_vertices_st_rewrite.txt", s_n));
			}
		}
	}
}

void GSState::RewriteVerticesIfLargeST(const GSVector4& large_val, bool check_clamp_mode)
{
	switch (m_vt.m_primclass)
	{
		case GS_POINT_CLASS:
			RewriteVerticesIfLargeSTImpl<GS_POINT_CLASS>(large_val, check_clamp_mode);
			break;
		case GS_LINE_CLASS:
			RewriteVerticesIfLargeSTImpl<GS_LINE_CLASS>(large_val, check_clamp_mode);
			break;
		case GS_SPRITE_CLASS:
			RewriteVerticesIfLargeSTImpl<GS_SPRITE_CLASS>(large_val, check_clamp_mode);
			break;
		case GS_TRIANGLE_CLASS:
			RewriteVerticesIfLargeSTImpl<GS_TRIANGLE_CLASS>(large_val, check_clamp_mode);
			break;
		default:
			pxFail("Invalid primclass"); // Impossible
			break;
	}
}

// GSTransferBuffer

GSState::GSTransferBuffer::GSTransferBuffer()
{
	constexpr size_t alloc_size = 1024 * 1024 * 4;
	buff = reinterpret_cast<u8*>(_aligned_malloc(alloc_size, 32));
}

GSState::GSTransferBuffer::~GSTransferBuffer()
{
	_aligned_free(buff);
}

void GSState::GSTransferBuffer::Init(GIFRegTRXPOS& TRXPOS, GIFRegTRXREG& TRXREG, const GIFRegBITBLTBUF& blit, bool is_write)
{
	x = is_write ? TRXPOS.DSAX : TRXPOS.SSAX;
	y = is_write ? TRXPOS.DSAY : TRXPOS.SSAY;
	w = TRXREG.RRW;
	h = TRXREG.RRH;
	rect = GSVector4i(x, y, x + w, y + h);
	total = 0;
	start = 0;
	end = 0;
	m_blit = blit;
	m_pos = TRXPOS;
	m_reg = TRXREG;
	write = is_write;
}

bool GSState::GSTransferBuffer::Update(int tw, int th, int bpp, int& len)
{
	int tex_size = (((tw * th * bpp) + 7) >> 3); // Round to nearest byte
	int packet_size = (tex_size + 15) & ~0xF; // Round up to the nearest quadword

	if (total == 0)
		total = std::min<int>(tex_size, 1024 * 1024 * 4);

	const int remaining = total - end;

	if (len > remaining)
	{
		if (len > packet_size)
		{
#if defined(_DEBUG)
			Console.Warning("GS transfer buffer overflow len %d remaining %d, tex_size %d tw %d th %d bpp %d", len, remaining, tex_size, tw, th, bpp);
#endif
		}

		len = remaining;
	}

	return len > 0;
}

// The horizontal offset values (under z) for PAL and NTSC have been tweaked
// they should be apparently 632 and 652 respectively, but that causes a thick black line on the left
// these values leave a small black line on the right in a bunch of games, but it's not so bad.
// The only conclusion I can come to is there is horizontal overscan expected so there would normally
// be black borders either side anyway, or both sides slightly covered.
static inline constexpr GSVector4i VideoModeOffsets[6] = {
	GSVector4i::cxpr(640, 224, 642, 25),
	GSVector4i::cxpr(640, 256, 676, 36),
	GSVector4i::cxpr(640, 480, 276, 34),
	GSVector4i::cxpr(720, 480, 232, 35),
	GSVector4i::cxpr(1280, 720, 302, 24),
	GSVector4i::cxpr(1920, 540, 238, 40)
};

static inline constexpr GSVector4i VideoModeOffsetsOverscan[6] = {
	GSVector4i::cxpr(711, 240, 498, 17),
	GSVector4i::cxpr(711, 288, 532, 21),
	GSVector4i::cxpr(640, 480, 276, 34),
	GSVector4i::cxpr(720, 480, 232, 35),
	GSVector4i::cxpr(1280, 720, 302, 24),
	GSVector4i::cxpr(1920, 540, 238, 40)
};

static inline constexpr GSVector4i VideoModeDividers[6] = {
	GSVector4i::cxpr(3, 0, 2559, 239),
	GSVector4i::cxpr(3, 0, 2559, 287),
	GSVector4i::cxpr(1, 0, 1279, 479),
	GSVector4i::cxpr(1, 0, 1439, 479),
	GSVector4i::cxpr(0, 0, 1279, 719),
	GSVector4i::cxpr(0, 0, 1919, 1079)
};

bool GSState::GSPCRTCRegs::IsAnalogue()
{
	const GSVideoMode video = static_cast<GSVideoMode>(videomode + 1);
	return video == GSVideoMode::NTSC || video == GSVideoMode::PAL || video == GSVideoMode::HDTV_1080I;
}

// Calculates which display is closest to matching zero offsets in either direction.
GSVector2i GSState::GSPCRTCRegs::NearestToZeroOffset()
{
	GSVector2i returnValue = { 1, 1 };

	if (!PCRTCDisplays[0].enabled && !PCRTCDisplays[1].enabled)
		return returnValue;

	for (int i = 0; i < 2; i++)
	{
		if (!PCRTCDisplays[i].enabled)
		{
			returnValue.x = 1 - i;
			returnValue.y = 1 - i;
			return returnValue;
		}
	}

	if (abs(PCRTCDisplays[0].displayOffset.x - VideoModeOffsets[videomode].z) <
		abs(PCRTCDisplays[1].displayOffset.x - VideoModeOffsets[videomode].z))
		returnValue.x = 0;

	// When interlaced, the vertical base offset is doubled
	const int verticalOffset = VideoModeOffsets[videomode].w * (1 << interlaced);

	if (abs(PCRTCDisplays[0].displayOffset.y - verticalOffset) <
		abs(PCRTCDisplays[1].displayOffset.y - verticalOffset))
		returnValue.y = 0;

	return returnValue;
}

void GSState::GSPCRTCRegs::SetVideoMode(GSVideoMode videoModeIn)
{
	videomode = static_cast<int>(videoModeIn) - 1;
}

// Enable each of the displays.
void GSState::GSPCRTCRegs::EnableDisplays(GSRegPMODE pmode, GSRegSMODE2 smode2, bool smodetoggle)
{
	PCRTCDisplays[0].enabled = pmode.EN1;
	PCRTCDisplays[1].enabled = pmode.EN2;

	interlaced = smode2.INT && IsAnalogue();
	FFMD = smode2.FFMD;
	toggling_field = smodetoggle && IsAnalogue();
}

void GSState::GSPCRTCRegs::CheckSameSource()
{
	if (PCRTCDisplays[0].enabled != PCRTCDisplays[1].enabled || (PCRTCDisplays[0].enabled | PCRTCDisplays[1].enabled) == false)
	{
		PCRTCSameSrc = false;
		return;
	}

	PCRTCSameSrc = PCRTCDisplays[0].FBP == PCRTCDisplays[1].FBP &&
	PCRTCDisplays[0].FBW == PCRTCDisplays[1].FBW &&
	GSUtil::HasCompatibleBits(PCRTCDisplays[0].PSM, PCRTCDisplays[1].PSM);
}
		
bool GSState::GSPCRTCRegs::FrameWrap()
{
	const GSVector4i combined_rect = GSVector4i(PCRTCDisplays[0].framebufferRect.runion(PCRTCDisplays[1].framebufferRect));
	return combined_rect.w >= 2048 || combined_rect.z >= 2048;
}

// If the start point of both frames match, we can do a single read
bool GSState::GSPCRTCRegs::FrameRectMatch()
{
	return PCRTCSameSrc;
}

GSVector2i GSState::GSPCRTCRegs::GetResolution()
{
	GSVector2i resolution;

	const GSVector4i offsets = !GSConfig.PCRTCOverscan ? VideoModeOffsets[videomode] : VideoModeOffsetsOverscan[videomode];
	const bool is_full_height = interlaced || (toggling_field && GSConfig.InterlaceMode != GSInterlaceMode::Off) || GSConfig.InterlaceMode == GSInterlaceMode::Off;

	if (!GSConfig.PCRTCOffsets)
	{
		if (!PCRTCDisplays[0].enabled && !PCRTCDisplays[1].enabled)
		{
			const int shift = is_full_height ? 1 : 0;
			resolution = {offsets.x, offsets.y << shift};
		}
		else if (PCRTCDisplays[0].enabled && PCRTCDisplays[1].enabled)
		{
			const GSVector4i combined_size = PCRTCDisplays[0].displayRect.runion(PCRTCDisplays[1].displayRect);
			resolution = { combined_size.width(), combined_size.height() };
		}
		else if (PCRTCDisplays[0].enabled)
		{
			resolution = { PCRTCDisplays[0].displayRect.width(), PCRTCDisplays[0].displayRect.height() };
		}
		else
		{
			resolution = { PCRTCDisplays[1].displayRect.width(), PCRTCDisplays[1].displayRect.height() };
		}
	}
	else
	{
		const int shift = is_full_height ? 1 : 0;
		resolution = { offsets.x, offsets.y << shift };
	}

	resolution.x = std::min(resolution.x, offsets.x);
	resolution.y = std::min(resolution.y, is_full_height ? offsets.y << 1 : offsets.y);

	return resolution;
}

GSVector4i GSState::GSPCRTCRegs::GetFramebufferRect(int display)
{
	if (display == -1)
	{
		return GSVector4i(PCRTCDisplays[0].framebufferRect.runion(PCRTCDisplays[1].framebufferRect));
	}
	else
	{
		return PCRTCDisplays[display].framebufferRect;
	}
}

int GSState::GSPCRTCRegs::GetFramebufferBitDepth()
{
	if (PCRTCDisplays[0].enabled)
		return GSLocalMemory::m_psm[PCRTCDisplays[0].PSM].bpp;
	else if (PCRTCDisplays[1].enabled)
		return GSLocalMemory::m_psm[PCRTCDisplays[1].PSM].bpp;

	return 32;
}

GSVector2i GSState::GSPCRTCRegs::GetFramebufferSize(int display)
{
	int max_height = !GSConfig.PCRTCOverscan ? VideoModeOffsets[videomode].y : VideoModeOffsetsOverscan[videomode].y;

	if (!(FFMD && interlaced))
	{
		max_height *= 2;
	}

	if (display == -1)
	{
		GSVector4i combined_rect = PCRTCDisplays[0].framebufferRect.runion(PCRTCDisplays[1].framebufferRect);

		if (combined_rect.z >= 2048)
		{
			const int high_x = (PCRTCDisplays[0].framebufferRect.x > PCRTCDisplays[1].framebufferRect.x) ? PCRTCDisplays[0].framebufferRect.x : PCRTCDisplays[1].framebufferRect.x;
			combined_rect.z -= GSIsHardwareRenderer() ? 2048 : high_x;
			combined_rect.x = 0;
		}

		if (combined_rect.w >= 2048)
		{
			const int high_y = (PCRTCDisplays[0].framebufferRect.y > PCRTCDisplays[1].framebufferRect.y) ? PCRTCDisplays[0].framebufferRect.y : PCRTCDisplays[1].framebufferRect.y;
			combined_rect.w -= GSIsHardwareRenderer() ? 2048 : high_y;
			combined_rect.y = 0;
		}

		// Cap the framebuffer read to the maximum display height, otherwise the hardware renderer gets messy.
		const int min_mag = std::max(1, std::min(PCRTCDisplays[0].magnification.y, PCRTCDisplays[1].magnification.y));
		int offset = PCRTCDisplays[0].displayRect.runion(PCRTCDisplays[1].displayRect).y;

		if (FFMD && interlaced)
		{
			offset = (offset - 1) / 2;
		}

		// Hardware mode needs a wider framebuffer as it can't offset the read.
		if (GSIsHardwareRenderer())
		{
			combined_rect.z += std::max(PCRTCDisplays[0].framebufferOffsets.x, PCRTCDisplays[1].framebufferOffsets.x);
			combined_rect.w += std::max(PCRTCDisplays[0].framebufferOffsets.y, PCRTCDisplays[1].framebufferOffsets.y);
		}

		max_height += combined_rect.y;

		offset = (max_height / min_mag) - offset;
		combined_rect.w = std::min(combined_rect.w, offset);
		return GSVector2i(combined_rect.z, combined_rect.w);
	}
	else
	{
		GSVector4i out_rect = PCRTCDisplays[display].framebufferRect;

		if (out_rect.z >= 2048)
			out_rect.z -= out_rect.x;

		if (out_rect.w >= 2048)
			out_rect.w -= out_rect.y;

		// Cap the framebuffer read to the maximum display height, otherwise the hardware renderer gets messy.
		const int min_mag = std::max(1, PCRTCDisplays[display].magnification.y);
		int offset = PCRTCDisplays[display].displayRect.y;

		if (FFMD && interlaced)
		{
			offset = (offset - 1) / 2;
		}

		max_height += out_rect.y;

		offset = (max_height / min_mag) - offset;
		out_rect.w = std::min(out_rect.w, offset);

		return GSVector2i(out_rect.z, out_rect.w);
	}
}

// Sets up the rectangles for both the framebuffer read and the displays for the merge circuit.
void GSState::GSPCRTCRegs::SetRects(int display, GSRegDISPLAY displayReg, GSRegDISPFB framebufferReg)
{
	// Save framebuffer information first, while we're here.
	PCRTCDisplays[display].prevFramebufferReg.FBP = PCRTCDisplays[display].FBP;
	PCRTCDisplays[display].prevFramebufferReg.FBW = PCRTCDisplays[display].FBW;
	PCRTCDisplays[display].prevFramebufferReg.PSM = PCRTCDisplays[display].PSM;
	PCRTCDisplays[display].prevFramebufferReg.DBX = PCRTCDisplays[display].DBX;
	PCRTCDisplays[display].prevFramebufferReg.DBY = PCRTCDisplays[display].DBY;
	PCRTCDisplays[display].FBP = framebufferReg.FBP;
	PCRTCDisplays[display].FBW = framebufferReg.FBW;
	PCRTCDisplays[display].PSM = framebufferReg.PSM;
	PCRTCDisplays[display].DBX = framebufferReg.DBX;
	PCRTCDisplays[display].DBY = framebufferReg.DBY;
	// Probably not really enabled but will cause a mess.
	// Q-Ball Billiards enables both circuits but doesn't set one of them up.
	if (PCRTCDisplays[display].FBW == 0 && displayReg.DW == 0 && displayReg.DH == 0 && displayReg.MAGH == 0)
	{
		PCRTCDisplays[display].enabled = false;
		return;
	}
	PCRTCDisplays[display].magnification = GSVector2i(displayReg.MAGH + 1, displayReg.MAGV + 1);
	const u32 DW = displayReg.DW + 1;
	const u32 DH = displayReg.DH + 1;

	const int renderWidth = DW / PCRTCDisplays[display].magnification.x;
	const int renderHeight = DH / PCRTCDisplays[display].magnification.y;

	u32 finalDisplayWidth = renderWidth;
	u32 finalDisplayHeight = renderHeight;
	// When using screen offsets the screen gets squashed/resized in to the actual screen size.
	if (GSConfig.PCRTCOffsets)
	{
		finalDisplayWidth = DW / (VideoModeDividers[videomode].x + 1);
		finalDisplayHeight = DH / (VideoModeDividers[videomode].y + 1);
	}
	else
	{
		finalDisplayWidth = std::min(finalDisplayWidth ,DW / (VideoModeDividers[videomode].x + 1));
		finalDisplayHeight = std::min(finalDisplayHeight, DH / (VideoModeDividers[videomode].y + 1));
	}

	// Framebuffer size and offsets.
	PCRTCDisplays[display].prevFramebufferOffsets = PCRTCDisplays[display].framebufferOffsets;
	PCRTCDisplays[display].framebufferRect.x = 0;
	PCRTCDisplays[display].framebufferRect.y = 0;
	PCRTCDisplays[display].framebufferRect.z = renderWidth;

	if(FFMD && interlaced) // Round up the height as if it's an odd value, this will cause havok with the merge circuit.
		PCRTCDisplays[display].framebufferRect.w = (renderHeight + 1) >> (FFMD * interlaced); // Half height read if FFMD + INT enabled.
	else
		PCRTCDisplays[display].framebufferRect.w = renderHeight;
	PCRTCDisplays[display].framebufferOffsets.x = framebufferReg.DBX;
	PCRTCDisplays[display].framebufferOffsets.y = framebufferReg.DBY;

	const bool is_interlaced_resolution = interlaced || (toggling_field && GSConfig.InterlaceMode != GSInterlaceMode::Off);

	// If the interlace flag isn't set, but it's still interlacing, the height is likely reported wrong.
	// Q-Ball Billiards.
	if (is_interlaced_resolution && !interlaced)
		finalDisplayHeight *= 2;

	// Display size and offsets.
	PCRTCDisplays[display].displayRect.x = 0;
	PCRTCDisplays[display].displayRect.y = 0;
	PCRTCDisplays[display].displayRect.z = finalDisplayWidth;
	PCRTCDisplays[display].displayRect.w = finalDisplayHeight;
	PCRTCDisplays[display].prevDisplayOffset = PCRTCDisplays[display].displayOffset;
	PCRTCDisplays[display].displayOffset.x = displayReg.DX;
	PCRTCDisplays[display].displayOffset.y = displayReg.DY;
}

// Calculate framebuffer read offsets, should be considered if only one circuit is enabled, or difference is more than 1 line.
// Only considered if "Anti-blur" is enabled.
void GSState::GSPCRTCRegs::CalculateFramebufferOffset(bool scanmask, GSRegDISPFB framebuffer0Reg, GSRegDISPFB framebuffer1Reg)
{
	GSVector2i fb0 = GSVector2i(PCRTCDisplays[0].framebufferOffsets.x, PCRTCDisplays[0].framebufferOffsets.y);
	GSVector2i fb1 = GSVector2i(PCRTCDisplays[1].framebufferOffsets.x, PCRTCDisplays[1].framebufferOffsets.y);

	if (fb0.x + PCRTCDisplays[0].displayRect.z > 2048)
	{
		fb0.x -= 2048;
		PCRTCDisplays[0].framebufferOffsets.x = fb0.x;
	}
	if (fb0.y + PCRTCDisplays[0].displayRect.w > 2048)
	{
		fb0.y -= 2048;
		PCRTCDisplays[0].framebufferOffsets.y = fb0.y;
	}
	if (fb1.x + PCRTCDisplays[1].displayRect.z > 2048)
	{
		fb1.x -= 2048;
		PCRTCDisplays[1].framebufferOffsets.x = fb1.x;
	}
	if (fb1.y + PCRTCDisplays[1].displayRect.w > 2048)
	{
		fb1.y -= 2048;
		PCRTCDisplays[1].framebufferOffsets.y = fb1.y;
	}

	if (GSConfig.PCRTCAntiBlur && PCRTCSameSrc && !scanmask)
	{
		
		if (abs(fb1.x - fb0.x) == 1 && PCRTCDisplays[0].displayRect.x == PCRTCDisplays[1].displayRect.x)
		{
			if (fb1.x < fb0.x)
				PCRTCDisplays[0].framebufferOffsets.x = fb1.x;
			else
				PCRTCDisplays[1].framebufferOffsets.x = fb0.x;
		}
	}
	PCRTCDisplays[0].framebufferRect.x += PCRTCDisplays[0].framebufferOffsets.x;
	PCRTCDisplays[0].framebufferRect.z += PCRTCDisplays[0].framebufferOffsets.x;
	PCRTCDisplays[0].framebufferRect.y += PCRTCDisplays[0].framebufferOffsets.y;
	PCRTCDisplays[0].framebufferRect.w += PCRTCDisplays[0].framebufferOffsets.y;

	PCRTCDisplays[1].framebufferRect.x += PCRTCDisplays[1].framebufferOffsets.x;
	PCRTCDisplays[1].framebufferRect.z += PCRTCDisplays[1].framebufferOffsets.x;
	PCRTCDisplays[1].framebufferRect.y += PCRTCDisplays[1].framebufferOffsets.y;
	PCRTCDisplays[1].framebufferRect.w += PCRTCDisplays[1].framebufferOffsets.y;

	if (GSConfig.PCRTCAntiBlur && PCRTCSameSrc && !scanmask && abs(fb1.y - fb0.y) <= 1)
	{
		const bool alternating_0 = framebuffer0Reg.DBY != PCRTCDisplays[0].prevFramebufferReg.DBY;
		const bool alternating_1 = framebuffer1Reg.DBY != PCRTCDisplays[1].prevFramebufferReg.DBY;

		if (alternating_0 && alternating_1)
		{
			const int index = (static_cast<u32>(PCRTCDisplays[1].framebufferRect.y) < static_cast<u32>(PCRTCDisplays[0].framebufferRect.y)) ? 0 : 1;
			const int offset = PCRTCDisplays[1 - index].framebufferRect.y - PCRTCDisplays[index].framebufferRect.y;

			if (std::abs(offset) <= 4)
			{
				PCRTCDisplays[index].framebufferRect.y += offset;
				PCRTCDisplays[index].framebufferRect.w += offset;
			}
		}
		else // Only one rect is alternating
		{
			// A lot of ternary operating going on here.
			// Basically if display 1 is alternating, use that, otherwise use 0 if display 0 is alternating
			// if neither are alternating, pick the one with the lowest offset.
			const int index = alternating_1 ? 1 : (alternating_0 ? 0 : ((static_cast<u32>(PCRTCDisplays[1].framebufferRect.y) < static_cast<u32>(PCRTCDisplays[0].framebufferRect.y)) ? 0 : 1));
			const int offset = PCRTCDisplays[1 - index].framebufferRect.y - PCRTCDisplays[index].framebufferRect.y;

			if (std::abs(offset) <= 4)
			{
				PCRTCDisplays[index].framebufferRect.y += offset;
				PCRTCDisplays[index].framebufferRect.w += offset;
			}
		}
	}
}

// Used in software mode to align the buffer when reading. Offset is accounted for (block aligned) by GetOutput.
void GSState::GSPCRTCRegs::RemoveFramebufferOffset(int display)
{
	if (display >= 0)
	{
		// Hardware needs nothing but handling for wrapped framebuffers.
		if (GSIsHardwareRenderer())
		{
			if (PCRTCDisplays[display].framebufferRect.z >= 2048)
			{
				PCRTCDisplays[display].displayRect.x += 2048 - PCRTCDisplays[display].framebufferRect.x;
				PCRTCDisplays[display].displayRect.z += 2048 - PCRTCDisplays[display].framebufferRect.x;
				PCRTCDisplays[display].framebufferRect.x = 0;
				PCRTCDisplays[display].framebufferRect.z -= 2048;
			}
			if (PCRTCDisplays[display].framebufferRect.w >= 2048)
			{
				PCRTCDisplays[display].displayRect.y += 2048 - PCRTCDisplays[display].framebufferRect.y;
				PCRTCDisplays[display].displayRect.w += 2048 - PCRTCDisplays[display].framebufferRect.y;
				PCRTCDisplays[display].framebufferRect.y = 0;
				PCRTCDisplays[display].framebufferRect.w -= 2048;
			}
		}
		else
		{
			const GSLocalMemory::psm_t& psm = GSLocalMemory::m_psm[PCRTCDisplays[display].PSM];

			// Software mode - See note below.
			GSVector4i r = PCRTCDisplays[display].framebufferRect;
			r = r.ralign<Align_Outside>(psm.bs);

			PCRTCDisplays[display].framebufferRect.z -= r.x;
			PCRTCDisplays[display].framebufferRect.w -= r.y;
			PCRTCDisplays[display].framebufferRect.x -= r.x;
			PCRTCDisplays[display].framebufferRect.y -= r.y;
		}
	}
	else
	{
		// Software Mode Note:
		// This code is to read the framebuffer nicely block aligned in software, then leave the remaining offset in to the block.
		// In hardware mode this doesn't happen, it reads the whole framebuffer, so we need to keep the offset.
		if (!GSIsHardwareRenderer())
		{
			const GSLocalMemory::psm_t& psm = GSLocalMemory::m_psm[PCRTCDisplays[1].PSM];

			GSVector4i r = PCRTCDisplays[0].framebufferRect.runion(PCRTCDisplays[1].framebufferRect);
			r = r.ralign<Align_Outside>(psm.bs);

			PCRTCDisplays[0].framebufferRect.x -= r.x;
			PCRTCDisplays[0].framebufferRect.y -= r.y;
			PCRTCDisplays[0].framebufferRect.z -= r.x;
			PCRTCDisplays[0].framebufferRect.w -= r.y;
			PCRTCDisplays[1].framebufferRect.x -= r.x;
			PCRTCDisplays[1].framebufferRect.y -= r.y;
			PCRTCDisplays[1].framebufferRect.z -= r.x;
			PCRTCDisplays[1].framebufferRect.w -= r.y;
		}
	}
}

// If the two displays are offset from each other, move them to the correct offsets.
// If using screen offsets, calculate the positions here.
void GSState::GSPCRTCRegs::CalculateDisplayOffset(bool scanmask)
{
	const bool both_enabled = PCRTCDisplays[0].enabled && PCRTCDisplays[1].enabled;
	// Offsets are generally ignored, the "hacky" way of doing the displays, but direct to framebuffers.
	if (!GSConfig.PCRTCOffsets)
	{
		const GSVector4i offsets = !GSConfig.PCRTCOverscan ? VideoModeOffsets[videomode] : VideoModeOffsetsOverscan[videomode];
		int int_off[2] = { 0, 0 };
		GSVector2i zeroDisplay = NearestToZeroOffset();
		GSVector2i baseOffset = PCRTCDisplays[zeroDisplay.y].displayOffset;

		if (both_enabled)
		{
			int blurOffset = abs(PCRTCDisplays[1].displayOffset.y - PCRTCDisplays[0].displayOffset.y);
			if (GSConfig.PCRTCAntiBlur && !scanmask && blurOffset < 4)
			{
				if (PCRTCDisplays[1].displayOffset.y > PCRTCDisplays[0].displayOffset.y)
					PCRTCDisplays[1].displayOffset.y -= blurOffset;
				else
					PCRTCDisplays[0].displayOffset.y -= blurOffset;
			}
		}

		// If there's a single pixel offset, account for it else it can throw interlacing out.
		for (int i = 0; i < 2; i++)
		{
			if (!PCRTCDisplays[i].enabled)
				continue;

			// Should this be MAGV/H in the DISPLAY register rather than the "default" magnification?
			const int offset = (PCRTCDisplays[i].displayOffset.y - (offsets.w * (interlaced + 1))) / (VideoModeDividers[videomode].y + 1);

			if (offset > 4)
				continue;

			int_off[i] = offset & 1;
			if (offset < 0)
				int_off[i] = -int_off[i];

			PCRTCDisplays[i].displayRect.y += int_off[i];
			PCRTCDisplays[i].displayRect.w += int_off[i];
		}

		// Handle difference in offset between the two displays, used in games like DmC and Time Crisis 2 (for split screen).
		// Offset is not screen based, but relative to each other.
		if (both_enabled)
		{
			GSVector2i offset = {
				(PCRTCDisplays[1 - zeroDisplay.x].displayOffset.x - PCRTCDisplays[zeroDisplay.x].displayOffset.x) / (VideoModeDividers[videomode].x + 1),
				(PCRTCDisplays[1 - zeroDisplay.y].displayOffset.y - PCRTCDisplays[zeroDisplay.y].displayOffset.y) / (VideoModeDividers[videomode].y + 1)
			};

			if (offset.x >= 4 || !GSConfig.PCRTCAntiBlur || scanmask)
			{
				PCRTCDisplays[1 - zeroDisplay.x].displayRect.x += offset.x;
				PCRTCDisplays[1 - zeroDisplay.x].displayRect.z += offset.x;
			}
			if (offset.y >= 4 || !GSConfig.PCRTCAntiBlur || scanmask)
			{
				PCRTCDisplays[1 - zeroDisplay.y].displayRect.y += offset.y - int_off[1 - zeroDisplay.y];
				PCRTCDisplays[1 - zeroDisplay.y].displayRect.w += offset.y - int_off[1 - zeroDisplay.y];
			}

			baseOffset = PCRTCDisplays[zeroDisplay.y].displayOffset;
		}

		// Handle any large vertical offset from the zero position on the screen.
		// Example: Hokuto no Ken, does a rougly -14 offset to bring the screen up.
		// Ignore the lowest bit, we've already accounted for this
		int vOffset = ((static_cast<int>(baseOffset.y) - (offsets.w * (interlaced + 1))) / (VideoModeDividers[videomode].y + 1));

		if(vOffset <= 4 && vOffset != 0)
		{
			PCRTCDisplays[0].displayRect.y += vOffset - int_off[0];
			PCRTCDisplays[0].displayRect.w += vOffset - int_off[0];
			PCRTCDisplays[1].displayRect.y += vOffset - int_off[1];
			PCRTCDisplays[1].displayRect.w += vOffset - int_off[1];
		}
	}
	else // We're using screen offsets, so just calculate the entire offset.
	{
		const GSVector4i offsets = !GSConfig.PCRTCOverscan ? VideoModeOffsets[videomode] : VideoModeOffsetsOverscan[videomode];
		GSVector2i zeroDisplay = NearestToZeroOffset();

		if (both_enabled)
		{
			int blurOffset = abs(PCRTCDisplays[1].displayOffset.y - PCRTCDisplays[0].displayOffset.y);
			if (GSConfig.PCRTCAntiBlur && !scanmask && blurOffset < 4)
			{
				if (PCRTCDisplays[1].displayOffset.y > PCRTCDisplays[0].displayOffset.y)
					PCRTCDisplays[1].displayOffset.y -= blurOffset;
				else
					PCRTCDisplays[0].displayOffset.y -= blurOffset;
			}
		}

		for (int i = 0; i < 2; i++)
		{
			// Should this be MAGV/H in the DISPLAY register rather than the "default" magnification?
			const GSVector2i offset = {
				(static_cast<int>(PCRTCDisplays[i].displayOffset.x) - offsets.z) / (VideoModeDividers[videomode].x + 1),
				(static_cast<int>(PCRTCDisplays[i].displayOffset.y) - (offsets.w * (interlaced + 1))) / (VideoModeDividers[videomode].y + 1)
			};

			PCRTCDisplays[i].displayRect.x += offset.x;
			PCRTCDisplays[i].displayRect.z += offset.x;
			PCRTCDisplays[i].displayRect.y += offset.y;
			PCRTCDisplays[i].displayRect.w += offset.y;
		}

		if (both_enabled)
		{
			const GSVector2i offset = {
				(PCRTCDisplays[1 - zeroDisplay.x].displayRect.x - PCRTCDisplays[zeroDisplay.x].displayRect.x),
				(PCRTCDisplays[1 - zeroDisplay.y].displayRect.y - PCRTCDisplays[zeroDisplay.y].displayRect.y)
			};

			if (offset.x > 0 && offset.x < 4 && GSConfig.PCRTCAntiBlur)
			{
				PCRTCDisplays[1 - zeroDisplay.x].displayRect.x -= offset.x;
				PCRTCDisplays[1 - zeroDisplay.x].displayRect.z -= offset.x;
			}
			if (offset.y > 0 && offset.y < 4 && GSConfig.PCRTCAntiBlur)
			{
				PCRTCDisplays[1 - zeroDisplay.y].displayRect.y -= offset.y;
				PCRTCDisplays[1 - zeroDisplay.y].displayRect.w -= offset.y;
			}
		}
	}
}

#include "GS/ForjaLotes.inl"
std::atomic<u64> ForjaHechos::g_unmade{0}; // 585 in the app
ForjaHechos::Published ForjaHechos::g_published[ForjaHechos::kPublished] = {};
std::atomic<u32> ForjaHechos::g_limits{0};

#if defined(PCSX2_PS4)
// The other end of the two groups of lines (FORJA_FRONT_S, FORJA_BACK_S): what the linker puts next is somebody else's.
alignas(64) __attribute__((used)) FORJA_FRONT_S static u64 s_forja_front_ends[8] = {};
alignas(64) __attribute__((used)) FORJA_BACK_S static u64 s_forja_back_ends[8] = {};
#endif
