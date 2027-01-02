// SPDX-License-Identifier: GPL-3.0+
// Forja SX2 (592 in the app, AI-assisted): "Mirada corta". Included by GSRendererHW.cpp.
// A repeated draw ("Dibujo repetido") was found by working its state out again: 18 words and a hash, the palette, the alpha test, the texture, the
// targets and what the vertices decide, over ~400 cache lines of code for a processor that holds 512. But a game draws the same things in the same
// order every frame, so the draw that comes is nearly always the one that came after the last one the time before. Here each of them keeps what that
// long look took from the registers, the vertices, the texture and the targets (three cache lines, already on their way while the draw before is made),
// and it is only compared: with all of it the same, the look would end in the same kept draw. Anything else, and every case out of the ordinary,
// goes the long way, which is also who compares the kept draws with the whole way now and then (m_forja_rep_check_left).

// The registers' words of a kept draw's key.
__fi void GSRendererHW::ForjaRepRegs(u64* k, bool mip_draw) const
{
	const GSDrawingContext* const c = m_context;
	const GSDrawingEnvironment* const e = m_draw_env;
	k[KeyTex0] = c->TEX0.U64 & ~kForjaRepTex0Live;
	k[KeyTex1] = mip_draw ? c->TEX1.U64 : (c->TEX1.U64 & 0x1ff); // K and L only count with mipmaps
	k[KeyClamp] = c->CLAMP.U64;
	k[KeyFrame] = c->FRAME.U64;
	k[KeyDimx] = e->DIMX.U64;
	k[KeyTestPrim] = static_cast<u64>(c->TEST.U32[0]) | (static_cast<u64>(PRIM->U32[0] & ~(1u << 9)) << 32); // without the context
	k[KeyAlphaMisc] = static_cast<u64>(c->ALPHA.U32[0] & 0xff) | (static_cast<u64>(c->FBA.FBA) << 8) | (static_cast<u64>(e->DTHE.DTHE) << 9) |
		(static_cast<u64>(e->COLCLAMP.CLAMP) << 10) | (static_cast<u64>(e->PABE.PABE) << 11) | (static_cast<u64>(e->SCANMSK.MSK) << 12) |
		(static_cast<u64>(c->ALPHA.FIX) << 16) | (static_cast<u64>(c->XYOFFSET.OFX & 0xffff) << 32) |
		(static_cast<u64>(c->XYOFFSET.OFY & 0xffff) << 48);
	k[KeyZbufTexa] = static_cast<u64>(c->ZBUF.U32[0]) | (static_cast<u64>(c->ZBUF.ZMSK) << 32) | (static_cast<u64>(e->TEXA.TA0) << 40) |
		(static_cast<u64>(e->TEXA.AEM) << 48) | (static_cast<u64>(e->TEXA.TA1) << 49);
	k[KeyFog] = PRIM->FGE ? (static_cast<u64>(e->FOGCOL.U32[0]) | (1ull << 32)) : 0;
}

namespace
{
	enum ForjaRepBriefFlag : u32
	{
		BriefSide = 1u << 0, // a pass of "Material y luz en un dibujo"; otherwise a draw of its own
		BriefDs = 1u << 3, // there is a depth target
		BriefDrawRt = 1u << 4, // writes the colour target
		BriefDrawDs = 1u << 5, // writes the depth target
		BriefDepthWrite = 1u << 6, // HWCachedCtx::DepthWrite, before the draw
		BriefRtUpdate = 1u << 7, // the drawn area counts for the colour target
		BriefDsUpdate = 1u << 8,
		BriefRtAlpha = 1u << 9, // the configuration depends on the target's alpha range (rt_alpha)
		BriefRtScaled = 1u << 10,
		BriefOverlap = 1u << 11, // ... or on how the triangles lie
		BriefNoOverlap = 1u << 12,
		BriefAlphaIn = 1u << 13, // what it writes changes the target's alpha range
		BriefAlphaOut = 1u << 14, // ... and it can leave it as a range
		BriefZTop = 1u << 15, // the depth test may be dropped with the Z buffer's top bits
		BriefZ16 = 1u << 16,
		BriefAte = 1u << 17, // m_cached_ctx after the draw
		BriefZmsk = 1u << 18,
		BriefOwnLevel = 1u << 19,
		BriefMipGen = 1u << 20, // the texture's mipmaps are generated
		BriefFlat = 1u << 21, // HandleFlatShadedVertices looks at it
		BriefSecond = 1u << 22, // a second alpha pass
		BriefSameDraw = 1u << 23, // the target was already drawn with this number
		BriefSrcPal = 1u << 24, // the texture's palette is for the shader
		BriefLow = 1u << 25, // Target::UpdateValidChannels
		BriefHigh = 1u << 26,
		BriefReads = 1u << 27, // 685 in the app: the shader reads the target
	};
	constexpr u32 kForjaPlaceFrame = 0x3f3f01ffu, kForjaPlaceZ = 0x3f0001ffu;
} // namespace

// What the look takes from the vertices, but for how the triangles lie (PrimitiveOverlap), and which kind of draw it is.
__fi u64 GSRendererHW::ForjaRepBriefVtx(bool mip_draw, int lod) const
{
	const GSVector4i lo = m_vt.m_min.c, hi = m_vt.m_max.c;
	const u32 over = static_cast<u32>(_mm_movemask_ps(_mm_castsi128_ps((hi > GSVector4i::zero()).m)));
	const u32 same = m_vt.m_eq.rgba == 0xffff;
	const u32 all128 = same & static_cast<u32>(lo.eq(GSVector4i::cxpr(128)));
	const u32 max_z = 0xffffffffu >> (GSLocalMemory::m_psm[m_context->ZBUF.PSM].fmt * 8);
	const u32 one_z = m_vt.m_eq.z, top_z = one_z && m_vertex->buff[0].XYZ.Z >= max_z; // IsDepthAlwaysPassing
	return static_cast<u64>(m_vt.m_filter.mmag | (m_vt.m_filter.mmin << 1) | (m_vt.m_filter.linear << 2) | (m_vt.m_filter.opt_linear << 3) | (over << 4) |
							(same << 8) | (all128 << 9) | (static_cast<u32>(static_cast<u32>(GSVector4i(m_vt.m_max.p).z) > max_z) << 10) |
							(static_cast<u32>(mip_draw) << 11) | (static_cast<u32>(lod) << 12) | (one_z << 29) | (top_z << 30) |
							(static_cast<u32>(m_forja_funde_light) << 31)) |
		(static_cast<u64>(static_cast<u32>(lo.extract32<3>()) & 0xffff) << 32) | (static_cast<u64>(static_cast<u32>(hi.extract32<3>()) & 0xffff) << 48);
}

__fi u64 GSRendererHW::ForjaRepBriefHash(const u64* k)
{
	u64 h = 0x2545f4914f6cdd1dull;
	for (u32 i = 0; i < kForjaRepRegKeys + 2; i++)
		h = ForjaRepMix(h, k[i]);
	return h;
}

__fi u32 GSRendererHW::ForjaRepBriefSrcAlpha(const GSTextureCache::Source* src)
{
	return src->m_valid_alpha_minmax ? ((1u << 16) | src->m_alpha_minmax.first | (static_cast<u32>(src->m_alpha_minmax.second) << 8)) : 0;
}

// The targets of the registers in hand and whether nothing else has to be done under them after a draw: the same for draw after draw.
__noinline bool GSRendererHW::ForjaRepPlaceFind(u64 regs, bool ds)
{
	ForjaRepPlace& p = m_forja_rep_place;
	const GSDrawingContext* const c = m_context;
	p.epoch = ~0ull;
	p.rt_seen = &g_texture_cache->ForjaRepFindTarget(GSTextureCache::RenderTarget, c->FRAME.Block());
	p.ds_seen = ds ? &g_texture_cache->ForjaRepFindTarget(GSTextureCache::DepthStencil, c->ZBUF.Block()) : nullptr;
	p.rt = p.rt_seen->target;
	p.ds = ds ? p.ds_seen->target : nullptr;
	if (!p.rt || (ds && !p.ds) || !ForjaRepNothingUnder(c->offset.fb) || (ds && !ForjaRepNothingUnder(c->offset.zb)) ||
		g_texture_cache->ForjaRepFindTarget(GSTextureCache::DepthStencil, c->FRAME.Block()).count != 0 ||
		(ds && g_texture_cache->ForjaRepFindTarget(GSTextureCache::RenderTarget, c->ZBUF.Block()).count != 0))
		return false;
	p.regs = regs;
	p.scissor = c->scissor.in;
	p.gen = GSTextureCache::s_forja_rep_page_gen;
	p.epoch = GSTextureCache::s_forja_rep_epoch;
	return true;
}

// By what they are: the first from way on with these registers, vertices and texture. -1: none.
__noinline int GSRendererHW::ForjaRepBriefFind(const u64* k, int way) const
{
	const ForjaRepTable& table = *m_forja_rep_table;
	const u64 h = ForjaRepBriefHash(k);
	const u32 set = (static_cast<u32>(h) & (ForjaRepTable::kBriefs / kForjaBriefWays - 1)) * kForjaBriefWays;
	for (; way < static_cast<int>(kForjaBriefWays); way++)
	{
		if (table.brief_tag[set + way] == (static_cast<u32>(h >> 32) | 1) && std::memcmp(table.briefs[set + way].regs, k, (kForjaRepRegKeys + 2) * 8) == 0)
			return static_cast<int>(set) + way;
	}
	return -1;
}

// After a draw that went the whole way: whether something of it is still there that only another of those looks at (ForjaRepSpecial's, but for the
// registers' and the settings').
__noinline bool GSRendererHW::ForjaRepWholeLeft() const
{
	return m_forja_rep_check || m_skip != 0 || IsSplitClearActive() || m_split_texture_shuffle_pages != 0 || g_gs_device->GetColorClipTexture() ||
		m_conf.colclip_mode != GSHWDrawConfig::ColClipMode::NoModify || g_texture_cache->GetTemporaryZ();
}

// ... and what ForjaRepBegin and ForjaRepFast put back before a draw of theirs.
__noinline void GSRendererHW::ForjaRepBriefMarks()
{
	m_forja_rep_follow = m_forja_rep_pend = false;
	m_forja_rep_t0 = 0;
	ForjaRepMarks();
	ResetStates();
	m_orbis_decal_fix = 0;
}

// The draw in hand is one that was drawn before, most likely the expected one: drawn here (or left for ForjaFundeMake). False: nothing was done,
// the long look comes next.
__noinline bool GSRendererHW::ForjaRepBriefTry()
{
	using namespace ForjaGsRepeat;
	const bool side = m_forja_funde_light;
	ForjaRepTable& table = *m_forja_rep_table;
	u32& check_left = m_forja_rep_check_left[side ? 1 : 0];
	const auto miss = [](int why) {
		g_forja_rep_brief_miss[why]++;
		return false;
	};
	if (check_left == 0 || m_forja_ab_capture != side || !PRIM->TME || m_channel_shuffle || m_vt.m_primclass != GS_TRIANGLE_CLASS ||
		(m_vt.m_accurate_stq && m_vt.m_eq.stq) || (side && g_gs_device->IsDSInRTActive()) || (!m_forja_rep_clean && ForjaRepWholeLeft())) [[unlikely]]
		return miss(0);
	// Games whose textures go by the lists have none of these: from 64 misses on, 1 draw in 16 asks, until one is there.
	if (table.brief_cold >= 64 && (++table.brief_cold & 15) != 0)
		return miss(0);
	const GSDrawingContext* const c = m_context;
	const GSDrawingEnvironment* const e = m_draw_env;
	// 1.15: the same with the targets that always have something else to do under them (GTA San Andreas: 400 draws a frame for nothing).
	const u64 place_now = (c->FRAME.U32[0] & kForjaPlaceFrame) | (static_cast<u64>(c->ZBUF.U32[0] & kForjaPlaceZ) << 32);
	if (m_forja_rep_place.failed == place_now && m_forja_rep_place.failures >= 8 && (++m_forja_rep_place.failures & 15) != 0)
		return miss(2);
	// The registers, what the vertices decide, and the texture's key, palette included.
	const bool mip_draw = IsMipMapDraw();
	GIFRegTEX0 TEX0 = c->TEX0;
	GSVector2i lod(0, 0), find_lod(0, 0);
	if (mip_draw && m_mipmap)
		ForjaRepLevels(lod, find_lod, TEX0);
	u64 k[kForjaRepRegKeys + 2];
	ForjaRepRegs(k, mip_draw);
	k[kForjaRepRegKeys] = ForjaRepBriefVtx(mip_draw, lod.x);
	if (GSLocalMemory::m_psm[TEX0.PSM].pal > 0)
		m_mem.m_clut.Read32(c->TEX0, e->TEXA);
	k[kForjaRepRegKeys + 1] = g_texture_cache->ForjaTagKeyNow(TEX0, find_lod);
	static_assert(offsetof(ForjaRepBrief, vtx) == kForjaRepRegKeys * 8 && offsetof(ForjaRepBrief, tex) == kForjaRepRegKeys * 8 + 8);
	const auto same = [&k](const ForjaRepBrief& b) {
		u64 diff = 0;
		for (u32 i = 0; i < std::size(k); i++)
			diff |= k[i] ^ b.regs[i];
		return diff == 0;
	};
	int at = table.brief_ahead;
	if (at < 0 || !same(table.briefs[at]))
	{
		at = ForjaRepBriefFind(k, 0);
		if (at < 0) [[unlikely]]
		{
			table.brief_cold = std::max(table.brief_cold, std::min(table.brief_cold + 1, 64u));
			return miss(1);
		}
		table.brief_cold = 0;
	}
	// The targets.
	const bool has_ds = (table.briefs[at].flags & BriefDs) != 0; // the same for all with these registers and vertices
	const u64 place_regs = (c->FRAME.U32[0] & kForjaPlaceFrame) | (static_cast<u64>((c->ZBUF.U32[0] & kForjaPlaceZ) | (static_cast<u32>(has_ds) << 31)) << 32);
	ForjaRepPlace& p = m_forja_rep_place;
	if ((p.regs != place_regs || p.epoch != GSTextureCache::s_forja_rep_epoch || p.gen != GSTextureCache::s_forja_rep_page_gen || !p.scissor.eq(c->scissor.in)) &&
		!ForjaRepPlaceFind(place_regs, has_ds)) [[unlikely]]
	{
		p.failures = p.failed == place_now ? p.failures + 1 : 1;
		p.failed = place_now;
		return miss(2);
	}
	if (p.failed == place_now) [[unlikely]]
		p.failed = ~0ull;
	GSTextureCache::Target* const rt = p.rt;
	GSTextureCache::Target* const ds = p.ds;
	const bool same_draw = rt->m_last_draw >= s_n;
	if (!rt->m_valid_rgb || !rt->m_dirty.empty() ||
		(ds && (!ds->m_valid_rgb || !ds->m_dirty.empty() || ds->GetScale() != rt->GetScale() || !(ds->m_unscaled_size == rt->m_unscaled_size))) ||
		(!m_forja_ab.used && (same_draw || (ds && ds->m_last_draw >= s_n)))) [[unlikely]]
		return miss(3);
	// The area.
	GSVector4i r = GSVector4i((m_vt.m_min.p.upld(m_vt.m_max.p) + GSVector4::cxpr(0.4f)).round<Round_NearestInt>());
	r = r.blend8(r + GSVector4i::cxpr(0, 0, 1, 1), (r.xyxy() == r.zwzw()));
	const GSVector4i r_whole = r;
	r = r.rintersect(p.scissor);
	const int fbw_pixels = std::max<int>(c->FRAME.FBW, 1) * 64;
	const GSVector2i pgs = GSLocalMemory::m_psm[c->FRAME.PSM].pgs;
	const GSDrawingContext& next = m_env.CTXT[m_state_flush_reason == CONTEXTCHANGE ? m_env.PRIM.CTXT : m_backed_up_ctx];
	if (r.rempty() || !rt->m_valid.rintersect(r).eq(r) || rt->m_valid.eq(r) || (ds && (!ds->m_valid.rintersect(r).eq(r) || ds->m_valid.eq(r))) ||
		r.z > fbw_pixels ||
		!g_texture_cache->ForjaRepSizeFront(c->FRAME.Block(), c->FRAME.FBW, c->FRAME.PSM,
			GSVector2i(Common::AlignUpPow2(std::min(fbw_pixels, p.scissor.z), pgs.x), Common::AlignUpPow2(p.scissor.w, pgs.y)), rt->m_unscaled_size) ||
		(next.TEX0.TBP0 == c->TEX0.TBP0 + 0x20 && next.FRAME.FBP == c->FRAME.FBP + 1)) // IsPageCopy, the most of it
		return miss(4);
	// The texture itself: as the last time if nothing was written on it since, or by its uploads.
	GSTextureCache::Source* const src = g_texture_cache->ForjaTagAgain(TEX0, e->TEXA, c->CLAMP, find_lod, k[kForjaRepRegKeys + 1]);
	if (!src || !src->m_from_hash_cache || src->m_target || src->m_from_target || src->m_region.bits != 0) [[unlikely]]
		return miss(5);
	// Those with the same registers can still be told apart by what the targets and the texture have now.
	const u32 rt_alpha = static_cast<u32>(ForjaRepRtAlpha(rt) >> 20);
	const u32 src_alpha = ForjaRepBriefSrcAlpha(src);
	const u32 state = (same_draw ? BriefSameDraw : 0u) | (rt->m_rt_alpha_scale ? BriefRtScaled : 0u) | (src->m_palette ? BriefSrcPal : 0u);
	const u64 rt_sizes = ForjaRepPair(rt->m_texture->GetSize()) | (ForjaRepPair(rt->m_unscaled_size) << 32);
	const u64 scales = ForjaRepPair(rt->GetScale(), src->GetScale());
	const u64 src_size = ForjaRepPair(src->GetUnscaledSize()) | (static_cast<u64>(std::bit_cast<u32>(rt->OffsetHack_modxy)) << 32);
	for (int way = 0;;)
	{
		const ForjaRepBrief& b = table.briefs[at];
		if (((rt->m_TEX0.U64 ^ b.rt_tex0) | (rt_sizes ^ b.rt_sizes) | (ds ? ds->m_TEX0.U64 ^ b.ds_tex0 : 0) | (scales ^ b.scales) | (src_size ^ b.src_size) |
				(src_alpha ^ b.src_alpha) | ((b.flags & BriefRtAlpha) ? rt_alpha ^ b.rt_alpha : 0) |
				((b.flags & (BriefSameDraw | BriefRtScaled | BriefSrcPal)) ^ state)) == 0 &&
			(!(b.flags & BriefOverlap) || (PrimitiveOverlap(false) == PRIM_OVERLAP_NO) == ((b.flags & BriefNoOverlap) != 0)))
			break;
		at = ForjaRepBriefFind(k, way);
		if (at < 0) [[unlikely]]
			return miss(6);
		way = at % kForjaBriefWays + 1;
	}
	ForjaRepBrief& b = table.briefs[at];
	const u32 flags = b.flags;
	if ((flags & BriefZTop) && ds->m_alpha_max != 0) // ForjaRepProbe's end
	{
		const u32 max_z = (static_cast<u64>(ds->m_alpha_max + 1) << 24) - 1;
		if (max_z <= m_vt.m_min.p.z) [[unlikely]]
			return miss(7);
	}

	// It is: what ForjaRepTry counts and ForjaRepFast does, for this draw.
	if (!m_forja_rep_clean)
		ForjaRepBriefMarks();
	check_left--;
	u64 t0 = 0;
	if (m_forja_rep_time_left == 0) // 1 draw in 17 is timed
	{
		m_forja_rep_time_left = 17;
		t0 = __builtin_ia32_rdtsc();
	}
	m_forja_rep_time_left--;
	m_forja_rep_clock++;
	m_forja_rep_ab_zero = side;
	{
		ForjaRepTable::Set& set = table.sets[b.slot / kForjaRepWays];
		set.used[b.slot % kForjaRepWays] = m_forja_rep_clock;
	}
	b.seen_src = src;
	b.seen_tex = src->m_texture;
	ForjaRepBriefNext(at);
	const ForjaRepSlot& s = table.slots[b.slot]; // (nothing of it is read here)
	const int ctx = PRIM->CTXT;
	const u32 writes = ((flags / BriefDrawRt) & 1) + ((flags / BriefDrawDs) & 1);
	for (u64* const n : {g_forja_rep_n, side ? g_forja_rep_ab_n : nullptr})
	{
		if (!n)
			break;
		n[Draws]++;
		n[Hits]++;
		n[Fast]++;
	}
	g_forja_rep_n[Total]++;
	g_forja_rep_n[ClassAbCapture] += side;
	g_forja_rep_n[ClassAbPiece] += m_forja_ab.used && !side;
	g_forja_rep_n[DrawsCtx0 + ctx]++;
	g_forja_rep_n[HitsCtx0 + ctx]++;
	g_forja_rep_n[HitsMip] += mip_draw;
	g_forja_rep_n[HitsReads] += (flags & BriefReads) != 0;
	g_forja_rep_n[SkippedInval] += writes;
	g_forja_rep_n[Brief]++;
	ForjaGsTime::NoteArea(r.width(), r.height(), true);
	m_r = r;
	m_r_no_scissor = r_whole;
	m_lod = lod;
	m_primitive_covers_without_gaps = NoGapsType::GapsFound;
	src->m_age = 0;
	g_texture_cache->ForjaRepTouch(rt, ds, (flags & BriefDepthWrite) != 0);
	rt->m_used = true;
	rt->readbacks_since_draw = 0;
	rt->m_32_bits_fmt = true;
	rt->m_age = 0;
	rt->m_valid_alpha_low |= (flags & BriefLow) != 0;
	rt->m_valid_alpha_high |= (flags & BriefHigh) != 0;
	rt->m_last_draw = s_n;
	if (!ForjaRepValiditySame(rt, *p.rt_seen, (flags & BriefRtUpdate) != 0))
		ForjaRepValidity(rt, *p.rt_seen, true, (flags & BriefRtUpdate) != 0);
	m_vt.m_alpha = {b.alpha[0], b.alpha[1], b.alpha[2], b.alpha[3], true};
	if (flags & BriefAlphaIn) // CalculateAlphaRange, for a draw that doesn't cover the target
	{
		const int fba = c->FBA.FBA * 128;
		rt->m_alpha_max = std::max(b.alpha[1] | fba, rt->m_alpha_max);
		rt->m_alpha_min = std::min(b.alpha[0] | fba, rt->m_alpha_min);
		rt->m_alpha_range |= (flags & BriefAlphaOut) && (b.alpha[1] | fba) != (b.alpha[0] | fba);
	}
	if (ds)
	{
		ds->m_used |= (flags & BriefDepthWrite) != 0;
		ds->readbacks_since_draw = 0;
		ds->m_32_bits_fmt = !(flags & BriefZ16);
		ds->m_age = 0;
		ds->UpdateValidChannels(c->ZBUF.PSM, (flags & BriefDrawDs) ? 0 : 0xffffffffu);
		ds->m_last_draw = s_n;
		if (!ForjaRepValiditySame(ds, *p.ds_seen, (flags & BriefDsUpdate) != 0))
			ForjaRepValidity(ds, *p.ds_seen, false, (flags & BriefDsUpdate) != 0);
		ds->m_alpha_max = std::max(static_cast<u32>(ds->m_alpha_max), static_cast<u32>(m_vt.m_max.p.z) >> 24);
		ds->m_alpha_min = std::min(static_cast<u32>(ds->m_alpha_min), static_cast<u32>(m_vt.m_min.p.z) >> 24);
		if (flags & BriefZ16)
		{
			ds->m_alpha_max &= 128;
			ds->m_alpha_min &= 128;
		}
	}
	if (flags & BriefMipGen)
		src->m_texture->GenerateMipmapsIfNeeded();
	// m_cached_ctx as the kept draw leaves it.
	m_cached_ctx.TEX0 = c->TEX0;
	m_cached_ctx.TEXA = e->TEXA;
	m_cached_ctx.CLAMP = c->CLAMP;
	m_cached_ctx.TEST = c->TEST;
	m_cached_ctx.TEST.ATE = (flags / BriefAte) & 1;
	m_cached_ctx.FRAME = c->FRAME;
	m_cached_ctx.FRAME.FBMSK = b.fbmsk;
	m_cached_ctx.ZBUF = c->ZBUF;
	m_cached_ctx.ZBUF.ZMSK = (flags / BriefZmsk) & 1;
	const u32 level = static_cast<u32>(lod.y);
	GSVector4i scissor, area;
	ForjaRepAreas(rt->GetScale(), rt->m_texture->GetSize(), scissor, area);
	if (side)
	{
		const u32 pass = m_forja_ab_pass;
		ForjaFundeSide& to = m_forja_funde_side[pass];
		to.slot = &s;
		to.level = level;
		to.own_level = (flags & BriefOwnLevel) != 0;
		to.made[0] = b.made[0];
		to.made[1] = b.made[1];
		to.made[2] = b.made[2];
		to.rt = rt->m_texture;
		to.ds = ds->m_texture;
		to.tex = src->m_texture;
		to.pal = src->m_palette;
		to.scissor = scissor;
		to.area = area;
		m_forja_ab_got[pass]++;
		m_forja_funde_alpha[pass] = m_vt.m_alpha;
		m_forja_funde_lod[pass] = m_vt.m_lod;
		m_forja_rep_owed = &s;
		m_forja_rep_owed_level = level;
	}
	else
		ForjaRepBriefDraw(b, level, rt, ds, src, scissor, area);
	if (t0 != 0)
	{
		g_forja_rep_ticks[side ? 6 : 0] += __builtin_ia32_rdtsc() - t0;
		g_forja_rep_ticks[side ? 7 : 1]++;
	}
	ForjaRepBriefAhead();
	return true;
}

// Draw's beginning is timers, filters, hacks and logs, ~35 cache lines of code before it asks whether the draw is a kept one. When none of them is on,
// a draw of its own is looked at here first; 1 in 8 goes the usual way, for the groups' list (ForjaGsDrawTimer).
bool GSRendererHW::ForjaDrawAgain()
{
	const u32 number = s_forja_gs_draw_number + 1;
	if (g_forja_draw_again.load(std::memory_order_relaxed) == 0 || g_forja_rep_brief.load(std::memory_order_relaxed) == 0 ||
		g_forja_gs_rep_mode.load(std::memory_order_relaxed) != 2 || !m_forja_rep_table || g_forja_rep_off || m_forja_ab_capture ||
		m_forja_rep_table->brief_ahead < 0 || number % FORJA_GS_SAMPLE == 0 || g_forja_gs_filter_count.load(std::memory_order_relaxed) != 0 ||
		m_forja_rules != 0 || ForjaGsTime::st.on || s_orbis_drawprof || m_gsc || m_skip != 0 || GSConfig.SkipDrawEnd > 0)
		return false;
	const ForjaGsPhase::Scope phase(ForjaGsPhase::Draw);
	const GSDrawingContext* const context = m_context;
	m_cached_ctx.FRAME = context->FRAME; // what ForjaTagFind looks at
	m_cached_ctx.ZBUF = context->ZBUF;
	if (!ForjaRepBriefTry())
	{
		m_forja_rep_tried = true;
		return false;
	}
	s_forja_gs_draw_number = number;
	s_forja_gs_draws++;
	g_forja_gs_draws_total.store(g_forja_gs_draws_total.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
	return true;
}

// A draw of its own: to the device, as ForjaRepFast's end.
__fi void GSRendererHW::ForjaRepBriefDraw(const ForjaRepBrief& b, u32 level, GSTextureCache::Target* rt, GSTextureCache::Target* ds,
	GSTextureCache::Source* src, const GSVector4i& scissor, const GSVector4i& area)
{
	ForjaRepTable& table = *m_forja_rep_table;
	ForjaKeptConf& kept = table.confs.At(b.conf);
	const ForjaRepSlot& s = table.slots[b.slot];
	m_prim_overlap = (b.flags & BriefNoOverlap) ? PRIM_OVERLAP_NO : PRIM_OVERLAP_UNKNOW;
	std::memcpy(reinterpret_cast<char*>(&m_conf) + ForjaKeptConf::kFrom, kept.conf, ForjaKeptConf::kBytes);
	m_conf.rt = rt->m_texture;
	m_conf.ds = ds ? ds->m_texture : nullptr;
	m_conf.tex = src->m_texture;
	m_conf.pal = src->m_palette;
	m_conf.tex2 = m_conf.pal2 = nullptr;
	m_conf.drawlist = nullptr;
	m_conf.drawlist_bbox = nullptr;
	m_conf.scissor = scissor;
	m_conf.drawarea = area;
	m_conf.samplearea = GSVector4i::loadh(src->m_texture->GetSize());
	if (b.flags & BriefFlat)
		HandleFlatShadedVertices();
	m_conf.verts = m_vertex->buff;
	m_conf.nverts = m_vertex->next;
	m_conf.indices = m_index->buff;
	m_conf.nindices = m_index->tail;
	m_conf.indices_per_prim = 3;
	m_forja_rep_owed = nullptr;
	if (g_gs_device->ForjaDrawKept(m_conf, {&kept, &table.vs.At(b.vs), &table.ps.At(b.ps), (b.flags & BriefSecond) ? &table.ps.At(b.ps2) : nullptr, level})) [[likely]]
	{
		m_forja_rep_owed = &s;
		m_forja_rep_owed_level = level;
		g_forja_rep_n[ForjaGsRepeat::Straight]++;
	}
	else
	{
		ForjaRepConstants(s, level, s.ps);
		g_forja_rep_n[ForjaGsRepeat::StraightBack]++;
		g_gs_device->RenderHW(m_conf);
	}
}

// The long look ended in slot s, and the short way drew it: what of it the next frame's can be told by. -1: not one of these.
__noinline int GSRendererHW::ForjaRepBriefMake(int slot, const ForjaRepNow& n, u64 tex)
{
	ForjaRepTable& table = *m_forja_rep_table;
	const ForjaRepSlot& s = table.slots[slot];
	const GSDrawingContext* const c = m_context;
	const bool side = m_forja_funde_light;
	const GSTextureCache::Source* const src = n.src;
	const GSTextureCache::Target* const rt = n.rt;
	const GSTextureCache::Target* const ds = n.ds;
	const u64 v = n.key[KeyVtx];
	const auto has = [v](int bit) { return ((v >> bit) & 1) != 0; };
	GSHWDrawConfig conf;
	const ForjaKeptConf& kept = table.confs.At(s.conf);
	std::memcpy(reinterpret_cast<char*>(&conf) + ForjaKeptConf::kFrom, kept.conf, ForjaKeptConf::kBytes);
	const u32 rt_alpha_bits = GSLocalMemory::m_psm[rt->m_TEX0.PSM].fmsk >> 24;
	const bool alpha_channel = (GSUtil::GetChannelMask(s.ctx_pre.FRAME.PSM) & 0x8) != 0;
	if (tex == 0 || m_oi || GSConfig.UserHacks_CPUCLUTRender > 0 || GSConfig.UserHacks_GPUTargetCLUTMode != GSGPUTargetCLUTMode::Disabled ||
		GSConfig.UserHacks_NativeScaling != GSNativeScaling::Off || GSConfig.UserHacks_ForceEvenSpritePosition || GSConfig.DumpGSData ||
		conf.ps.fbmask || s.decal_fix != 0 || OrbisDecalAsModulate() || s.rtscale != rt->GetScale() || !src->m_from_hash_cache || src->m_region.bits != 0 ||
		n.key[KeyLod] != static_cast<u64>(n.lod.x) || (alpha_channel && rt_alpha_bits != 0xff) || (ds && ds->GetScale() != rt->GetScale()) ||
		(!side && s.key[KeyVtx] >> RepFunde & 1) || (conf.topology != GSHWDrawConfig::Topology::Triangle) || conf.vs.expand != GSHWDrawConfig::VSExpand::None ||
		(side && (!ds || conf.line_expand || conf.destination_alpha != GSHWDrawConfig::DestinationAlphaMode::Off)) || (PRIM->AA1 && g_gs_device->Features().aa1))
		return -1;
	ForjaRepBrief b;
	std::memset(static_cast<void*>(&b), 0, sizeof(b));
	std::memcpy(b.regs, n.key, sizeof(b.regs));
	b.tex = tex;
	b.vtx = ForjaRepBriefVtx(has(RepMip), n.lod.x);
	b.rt_tex0 = n.key[KeyRtTex0];
	b.ds_tex0 = n.key[KeyDsTex0];
	b.rt_sizes = n.key[KeyRtSizes];
	b.scales = n.key[KeyScales];
	b.src_size = n.key[KeySrcSize];
	b.src_alpha = ForjaRepBriefSrcAlpha(src);
	const bool rt_alpha = has(RepAlphaCfg) && (c->ALPHA.C == 1 || has(RepRtScaled) || has(RepSameDraw));
	b.rt_alpha = rt_alpha ? static_cast<u32>((n.key[KeyAlpha] & kForjaRepRtAlpha) >> 20) : 0;
	const GSVertexTrace::VertexAlpha& alpha = GetAlphaMinMax(); // as ForjaRepAlphas left it
	b.alpha[0] = static_cast<s16>(alpha.min);
	b.alpha[1] = static_cast<s16>(alpha.max);
	b.alpha[2] = static_cast<s16>(alpha.depth_min);
	b.alpha[3] = static_cast<s16>(alpha.depth_max);
	const GSLocalMemory::psm_t& frame_psm = GSLocalMemory::m_psm[s.ctx_pre.FRAME.PSM];
	const GSLocalMemory::psm_t& z_psm = GSLocalMemory::m_psm[s.ctx_pre.ZBUF.PSM];
	const bool frame_masked = ((s.ctx_pre.FRAME.FBMSK & frame_psm.fmsk) == frame_psm.fmsk) ||
		(s.ctx_pre.TEST.ATE && s.ctx_pre.TEST.ATST == ATST_NEVER && !(s.ctx_pre.TEST.AFAIL & AFAIL_FB_ONLY));
	const bool abe = PRIM->ABE;
	const GSDrawingEnvironment* const e = m_draw_env;
	const bool overlap = has(RepAlphaCfg) || c->TEST.ATE || (abe && !(c->ALPHA.C == 2 && c->ALPHA.FIX <= 128 && c->ALPHA.A != c->ALPHA.D && e->COLCLAMP.CLAMP));
	const u32 rt_trbpp = GSLocalMemory::m_psm[rt->m_TEX0.PSM].trbpp; // UpdateValidChannels
	const auto flag = [](bool on, u32 bit) { return on ? bit : 0u; };
	b.flags = flag(side, BriefSide) | flag(ds != nullptr, BriefDs) |
		flag((s.fm & frame_psm.fmsk) != frame_psm.fmsk && !s.no_rt, BriefDrawRt) | flag(s.zm != 0xffffffffu && ds, BriefDrawDs) |
		flag(s.ctx_pre.DepthWrite(), BriefDepthWrite) | flag(!frame_masked, BriefRtUpdate) | flag(!s.ctx_pre.ZBUF.ZMSK, BriefDsUpdate) |
		flag(rt_alpha, BriefRtAlpha) | flag(has(RepRtScaled), BriefRtScaled) | flag(overlap, BriefOverlap) | flag(has(RepNoOverlap), BriefNoOverlap) |
		flag(alpha_channel && conf.colormask.wa, BriefAlphaIn | BriefAlphaOut) |
		flag(ds && ((s.zm != 0 && s.ctx_pre.TEST.ZTST > ZTST_ALWAYS) || (has(RepEqZ) && s.ctx_pre.TEST.ZTST == ZTST_GEQUAL)) && z_psm.trbpp == 32, BriefZTop) | flag(ds && z_psm.bpp == 16, BriefZ16) |
		flag(s.ctx_post.TEST.ATE, BriefAte) | flag(s.ctx_post.ZBUF.ZMSK, BriefZmsk) | flag(s.own_level, BriefOwnLevel) |
		flag(conf.ps.automatic_lod && !conf.sampler.lodclamp, BriefMipGen) | flag(!conf.vs.iip, BriefFlat) | flag(conf.alpha_second_pass.enable, BriefSecond) |
		flag(has(RepSameDraw), BriefSameDraw) | flag(src->m_palette != nullptr, BriefSrcPal) |
		flag((rt_trbpp == 32 && (s.fm & 0x0F000000) != 0x0F000000) || rt_trbpp == 16, BriefLow) |
		flag((rt_trbpp == 32 && (s.fm & 0xF0000000) != 0xF0000000) || rt_trbpp == 16, BriefHigh) | flag(s.reads_target, BriefReads);
	b.fbmsk = s.ctx_post.FRAME.FBMSK;
	b.slot = static_cast<u16>(slot);
	if (side)
		std::memcpy(b.made, s.made, sizeof(b.made));
	else
	{
		b.conf = s.conf;
		b.vs = s.vs;
		b.ps = s.ps;
		b.ps2 = s.ps2;
	}
	// The registers as the kept draw left them have to be these with the changes above.
	{
		const HWCachedCtx& q = s.ctx_post;
		GIFRegTEST test = c->TEST;
		test.ATE = q.TEST.ATE;
		if (q.TEST.U32[0] != test.U32[0] || q.CLAMP.U64 != c->CLAMP.U64 || q.FRAME.U32[0] != c->FRAME.U32[0] || q.ZBUF.U32[0] != c->ZBUF.U32[0] ||
			q.TEXA.TA0 != e->TEXA.TA0 || q.TEXA.TA1 != e->TEXA.TA1 || q.TEXA.AEM != e->TEXA.AEM || ((q.TEX0.U64 ^ c->TEX0.U64) & ~kForjaRepTex0Live) != 0)
			return -1;
	}
	b.seen_src = src;
	b.seen_tex = src->m_texture;
	const u64 h = ForjaRepBriefHash(b.regs);
	const u32 tag = static_cast<u32>(h >> 32) | 1;
	const u32 set = (static_cast<u32>(h) & (ForjaRepTable::kBriefs / kForjaBriefWays - 1)) * kForjaBriefWays;
	u32 to = set;
	for (u32 i = set; i < set + kForjaBriefWays; i++)
	{
		if (table.brief_tag[i] == tag && std::memcmp(static_cast<const void*>(&table.briefs[i]), static_cast<const void*>(&b), offsetof(ForjaRepBrief, order_at)) == 0)
			return static_cast<int>(i); // it was there: something else kept it from the short look
		if (table.brief_tag[to] != 0 && (table.brief_tag[i] == 0 || table.briefs[to].order_at > table.briefs[i].order_at))
			to = i;
	}
	std::memcpy(static_cast<void*>(&table.briefs[to]), static_cast<const void*>(&b), sizeof(b));
	table.brief_tag[to] = tag;
	table.brief_slot[to] = static_cast<u16>(slot + 1);
	table.has_brief[slot] = true;
	g_forja_rep_n[ForjaGsRepeat::BriefMade]++;
	return static_cast<int>(to);
}

// "El que viene" (579) by briefs: what came after the draw in hand the last time, on its way to the cache. at: its brief, or -1.
__fi void GSRendererHW::ForjaRepBriefNext(int brief)
{
	ForjaRepTable& table = *m_forja_rep_table;
	constexpr u32 mask = ForjaRepTable::kOrder - 1;
	u32 at = table.border_now + 1; // the one that was expected, or where it was the last time
	if (brief >= 0)
	{
		ForjaRepBrief& b = table.briefs[brief];
		if ((table.border[at & mask] != brief || at >= table.border_n) && b.order_at != 0)
			at = b.order_at;
		b.order_at = table.border_n;
	}
	if (at >= table.border_n)
		at = 0;
	table.border[table.border_n & mask] = static_cast<s16>(brief);
	table.border_n++;
	table.border_now = at;
	table.brief_ahead = at == 0 || table.border_n - at >= ForjaRepTable::kOrder ? -1 : table.border[(at + 1) & mask];
	if (table.brief_ahead < 0)
		return;
	const char* const next = reinterpret_cast<const char*>(&table.briefs[table.brief_ahead]);
	for (size_t i = 0; i < sizeof(ForjaRepBrief); i += 64)
		__builtin_prefetch(next + i);
}

// ... and with it here, what it points to.
__fi void GSRendererHW::ForjaRepBriefAhead()
{
	ForjaRepTable& table = *m_forja_rep_table;
	if (table.brief_ahead < 0)
		return;
	const ForjaRepBrief& b = table.briefs[table.brief_ahead];
	const auto fetch = [](const void* p, size_t at = 0) { __builtin_prefetch(static_cast<const char*>(p) + at); };
	fetch(&table.sets[b.slot / kForjaRepWays]);
	g_texture_cache->ForjaTagAhead(b.tex);
	fetch(b.seen_src);
	fetch(&b.seen_src->m_palette);
	fetch(&b.seen_src->m_complete_layers);
	fetch(b.seen_tex);
	fetch(b.seen_tex, 64);
	fetch(b.seen_tex, 128);
	if (!(b.flags & BriefSide))
	{
		fetch(&table.confs.At(b.conf));
		fetch(&table.confs.At(b.conf), 64);
		fetch(&table.confs.At(b.conf), 128);
		fetch(&table.vs.At(b.vs).up);
		fetch(&table.ps.At(b.ps).up);
	}
}

void GSRendererHW::ForjaRepBriefClear()
{
	ForjaRepTable& table = *m_forja_rep_table;
	std::memset(static_cast<void*>(table.briefs), 0, sizeof(table.briefs));
	std::memset(table.brief_tag, 0, sizeof(table.brief_tag));
	std::memset(table.brief_slot, 0, sizeof(table.brief_slot));
	std::memset(table.has_brief, 0, sizeof(table.has_brief));
	table.border_n = 1;
	table.border_now = 0;
	table.brief_ahead = -1;
	table.brief_cold = 0;
	m_forja_rep_place.epoch = ~0ull;
}

// A kept draw goes away: whoever was told by it is no more.
void GSRendererHW::ForjaRepBriefDrop(u32 slot)
{
	ForjaRepTable& table = *m_forja_rep_table;
	if (!table.has_brief[slot])
		return;
	table.has_brief[slot] = false;
	for (u32 i = 0; i < ForjaRepTable::kBriefs; i++)
	{
		if (table.brief_slot[i] == slot + 1)
		{
			table.brief_slot[i] = 0;
			table.brief_tag[i] = 0;
			table.briefs[i].tex = 0;
		}
	}
}
