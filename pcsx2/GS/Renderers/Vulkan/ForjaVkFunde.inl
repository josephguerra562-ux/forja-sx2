// SPDX-License-Identifier: GPL-3.0+
// Forja SX2 (579 in the app, AI-assisted): "Material y luz en un dibujo", part of GSDeviceVK.cpp. A run whose two draws were seen together before
// (ForjaFundeKept, ForjaKeptDraw.h) from the renderer to the recorder's queue, as ForjaVkDirecto.inl does with a repeated draw and under the same
// conditions. Anything else returns false before touching anything: ForjaRenderFunde does it, and leaves here what is needed (ForjaFundeKeep).

// ForjaRenderFunde's end: the run's samplers and its parts' pipelines, for the pass that is going on now.
__noinline void GSDeviceVK::ForjaFundeKeep(const GSHWDrawConfig& config, const GSHWDrawConfig::Funde& funde, ForjaFundeKept& kept)
{
	if (kept.gen != m_forja_kept_gen)
	{
		kept.gen = m_forja_kept_gen;
		kept.sampler[0] = reinterpret_cast<u64>(GetSampler(config.sampler));
		kept.sampler[1] = reinterpret_cast<u64>(GetSampler(config.sampler2));
		kept.sampler_key[0] = config.sampler.key;
		kept.sampler_key[1] = config.sampler2.key;
		std::memset(kept.variant, 0, sizeof(kept.variant));
		std::memset(kept.pipeline, 0, sizeof(kept.pipeline));
	}
	const u8 variant = static_cast<u8>(1 | (m_current_depth_target ? 2 : 0) | (m_current_framebuffer_feedback_loop << 2));
	u32 at = 0;
	while (at < ForjaFundeKept::kVariants && kept.variant[at] != variant)
		at++;
	if (at == ForjaFundeKept::kVariants)
	{
		at = kept.next_variant++ % ForjaFundeKept::kVariants;
		kept.variant[at] = variant;
		std::memset(kept.pipeline[at], 0, sizeof(kept.pipeline[at]));
	}
	PipelineSelector pipe = m_pipeline_selector;
	for (u32 k = 0; k < funde.nparts; k++)
	{
		const u32 kind = funde.parts[k].kind;
		if (kept.pipeline[at][kind] != 0)
			continue;
		pipe.ps = funde.ps[kind];
		pipe.ps2 = funde.ps2[kind];
		pipe.bs = funde.blend[kind];
		pipe.dss = funde.depth[kind];
		kept.pipeline[at][kind] = reinterpret_cast<u64>(GetTFXPipeline(pipe));
	}
}

bool GSDeviceVK::ForjaRenderFundeKept(const ForjaFundeKeptDraw& draw, const GSHWDrawConfig::Funde& funde)
{
	if (m_ps4_flip_deferred && (++m_ps4_flip_polls & 7) == 0) // as RenderHW
		PS4CompleteDeferredFlip(0);
	ForjaFundeKept& kept = *draw.kept;
	GSTextureVK* const rt = static_cast<GSTextureVK*>(draw.rt);
	GSTextureVK* const ds = m_current_depth_target;
	GSTextureVK* const none = m_null_texture.get();
	GSTextureVK* const tex = static_cast<GSTextureVK*>(draw.tex[0]);
	GSTextureVK* const tex2 = static_cast<GSTextureVK*>(draw.tex[1]);
	GSTextureVK* const pal = draw.pal[0] ? static_cast<GSTextureVK*>(draw.pal[0]) : none;
	GSTextureVK* const pal2 = draw.pal[1] ? static_cast<GSTextureVK*>(draw.pal[1]) : none;
	const u32 feedback = m_current_framebuffer_feedback_loop;
	const auto ready = [none](const GSTextureVK* t) {
		return t == none || (t->GetLayout() == GSTextureVK::Layout::ShaderReadOnly && t->GetState() != GSTexture::State::Cleared);
	};
	// (ForjaDrawKept's.)
	if (kept.gen != m_forja_kept_gen || !ForjaVkRec::HwOne() || g_forja_vk_sets.load(std::memory_order_relaxed) == 0 || !ForjaVkSets::Ready() ||
		ForjaGsTime::st.on || m_current_render_pass == VK_NULL_HANDLE || m_current_pipeline_layout != PipelineLayout::TFX ||
		m_current_framebuffer == VK_NULL_HANDLE || m_current_render_target != rt || rt->GetState() != GSTexture::State::Dirty || !ds ||
		draw.ds != ds || ds->GetState() != GSTexture::State::Dirty ||
		(m_dirty_flags & (DIRTY_FLAG_INDEX_BUFFER | DIRTY_FLAG_VIEWPORT | DIRTY_FLAG_LINE_WIDTH)) != 0 ||
		m_tfx_textures[TFX_TEXTURE_RT] != ((feedback & FeedbackLoopFlag_ReadAndWriteRT) ? rt : none) ||
		m_tfx_textures[TFX_TEXTURE_DEPTH] != ((feedback & FeedbackLoopFlag_ReadAndWriteDepth) ? ds : none) ||
		m_tfx_textures[TFX_TEXTURE_RT_ROV] != none || m_tfx_textures[TFX_TEXTURE_DEPTH_ROV] != none ||
		m_index_buffer != m_index_stream_buffer.GetBuffer() || !ready(tex) || !ready(pal) || !ready(tex2) || !ready(pal2) ||
		m_viewport.width != static_cast<float>(rt->GetWidth()) || m_viewport.height != static_cast<float>(rt->GetHeight()))
		return false;
	const u8 variant = static_cast<u8>(1 | 2 | (feedback << 2));
	u32 at = 0;
	while (at < ForjaFundeKept::kVariants && kept.variant[at] != variant)
		at++;
	if (at == ForjaFundeKept::kVariants)
		return false;
	const u64* const pipelines = kept.pipeline[at];
	for (u32 k = 0; k < funde.nparts; k++)
	{
		if (pipelines[funde.parts[k].kind] == 0)
			return false;
	}
	// Everything that can fail, before anything is changed.
	const VkSampler sampler = reinterpret_cast<VkSampler>(kept.sampler[0]), sampler2 = reinterpret_cast<VkSampler>(kept.sampler[1]);
	const VkDescriptorSet set = ForjaTextureSet(tex, sampler, pal, tex2, sampler2, pal2);
	if (set == VK_NULL_HANDLE)
		return false;
	const u32 levels = (kept.own_level[0] ? draw.level[0] : 0) | ((kept.own_level[1] ? draw.level[1] : 0) << 4);
	const u32 place = (draw.level[0] + draw.level[1] * 3) & (ForjaFundeKept::kPlaces - 1);
	const u64 token = ForjaKeptToken();
	u32 uniforms[2] = {ForjaKeptPlace(m_vertex_uniform_stream_buffer, kept.cb_vs, kept.vs_up, 0, nullptr), 0};
	if (kept.ps_up.token != token)
	{
		kept.ps_up.token = token;
		kept.ps_up.have = 0;
	}
	if (levels > 0xff || uniforms[0] == ~0u)
		return false;
	if ((kept.ps_up.have & (1u << place)) == 0 || kept.level[place] != levels)
	{
		VKStreamBuffer& buffer = m_fragment_uniform_stream_buffer;
		if (!buffer.ReserveMemory(sizeof(kept.cb_ps), static_cast<u32>(m_device_properties.limits.minUniformBufferOffsetAlignment)))
			return false;
		GSHWDrawConfig::PSConstantBuffer cb = kept.cb_ps;
		if (kept.own_level[0])
			cb.LODParams.w = static_cast<float>(draw.level[0]);
		if (kept.own_level[1])
			cb.LODParams2.w = static_cast<float>(draw.level[1]);
		std::memcpy(buffer.GetCurrentHostPointer(), &cb, sizeof(cb));
		kept.ps_up.offset[place] = buffer.GetCurrentOffset();
		buffer.CommitMemory(sizeof(cb));
		kept.ps_up.have |= 1u << place;
		kept.level[place] = static_cast<u8>(levels);
	}
	uniforms[1] = kept.ps_up.offset[place];
	if (!m_vertex_stream_buffer.ReserveMemory(GSHWDrawConfig::Funde::VertexSize * funde.nverts, GSHWDrawConfig::Funde::VertexSize) ||
		!m_index_stream_buffer.ReserveMemory(static_cast<u32>(sizeof(u16)) * funde.nindices, 16))
		return false;
	ForjaUploadFunde(funde);

	// What changed, and the mirrors, as in ForjaDrawKept.
	const u64 fence = GetCurrentFenceCounter();
	u32 dirty = m_dirty_flags;
	u32 what = 0;
	tex->SetUseFenceCounter(fence);
	pal->SetUseFenceCounter(fence);
	tex2->SetUseFenceCounter(fence);
	pal2->SetUseFenceCounter(fence);
	m_tfx_textures[TFX_TEXTURE_TEXTURE] = tex;
	m_tfx_textures[TFX_TEXTURE_PALETTE] = pal;
	m_tfx_textures[TFX_TEXTURE_TEXTURE2] = tex2;
	m_tfx_textures[TFX_TEXTURE_PALETTE2] = pal2;
	m_tfx_sampler = sampler;
	m_tfx_sampler_sel = kept.sampler_key[0];
	m_tfx_sampler2 = sampler2;
	m_tfx_sampler_sel2 = kept.sampler_key[1];
	dirty = (dirty & ~static_cast<u32>(DIRTY_FLAG_TFX_TEXTURES)) | DIRTY_FLAG_TFX_UBO;
	if (feedback != 0 || m_tfx_textures[TFX_TEXTURE_PRIMID] != none)
		dirty |= DIRTY_FLAG_TFX_TEXTURE_RT | DIRTY_FLAG_TFX_TEXTURE_DEPTH | DIRTY_FLAG_TFX_TEXTURE_PRIMID;
	if (set != m_forja_tex_set)
	{
		m_forja_tex_set = set;
		what |= ForjaVkRec::HW_TEXTURES;
	}
	if (uniforms[0] != m_forja_bound_uniforms[0] || uniforms[1] != m_forja_bound_uniforms[1])
		what |= ForjaVkRec::HW_UNIFORMS;
	m_forja_bound_uniforms[0] = uniforms[0];
	m_forja_bound_uniforms[1] = uniforms[1];
	if (dirty & DIRTY_FLAG_PIPELINE)
		what |= ForjaVkRec::HW_PIPELINE;
	if (!m_scissor.eq(draw.scissor) || (dirty & DIRTY_FLAG_SCISSOR))
	{
		m_scissor = draw.scissor;
		what |= ForjaVkRec::HW_SCISSOR;
	}
	if (dirty & DIRTY_FLAG_BLEND_CONSTANTS)
		what |= ForjaVkRec::HW_BLEND;
	m_dirty_flags = dirty & ~static_cast<u32>(DIRTY_FLAG_PIPELINE | DIRTY_FLAG_SCISSOR | DIRTY_FLAG_BLEND_CONSTANTS);
	const VkRect2D scissor = {{m_scissor.x, m_scissor.y}, {static_cast<u32>(m_scissor.width()), static_cast<u32>(m_scissor.height())}};
	const float blend = static_cast<float>(m_blend_constant_color) / 128.0f;
	g_perfmon.Put(GSPerfMon::DrawCalls, funde.nparts);
	for (u32 k = 0; k < funde.nparts; k++)
	{
		const VkPipeline pipeline = reinterpret_cast<VkPipeline>(pipelines[funde.parts[k].kind]);
		if (pipeline != m_current_pipeline)
			what |= ForjaVkRec::HW_PIPELINE;
		m_current_pipeline = pipeline;
		ForjaVkRec::QueueHwDraw(m_current_command_buffer, what, pipeline, set, uniforms, scissor, blend, funde.parts[k].count,
			m_index.start + funde.parts[k].first, static_cast<s32>(m_vertex.start));
		what = 0;
	}
	return true;
}
