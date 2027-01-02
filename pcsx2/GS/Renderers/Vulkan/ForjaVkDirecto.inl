// SPDX-License-Identifier: GPL-3.0+
// Forja SX2 (579 in the app, AI-assisted): "Camino recto", part of GSDeviceVK.cpp. A repeated draw (ForjaKeptDraw.h) from the shortcut's hit to the
// recorder's queue without RenderHW: nothing to prepare or to find out, only what changed since the draw before. It does what RenderHW does for a
// draw without barriers, feedback, blending in two passes or DATE, on the targets of the render pass that is already going, with its texture ready to be read.
// Anything else returns false before touching anything, and RenderHW does it.
// 685 in the app: also one whose shader reads the target it draws on, in a pass that already lets it: its set has the target, and the barrier goes before it.
// 686 in the app: also one without a texture: the set bound stays (its shader reads none), or the empty one goes.
// For a draw with two textures ("Material y luz en un dibujo"): ForjaTextureSet gives the set of up to two (the last three arguments, here none),
// ForjaKeptPlace the place of a kept constant buffer, and ForjaVkRec::QueueHwDraw puts the draw in the queue, the state left as here.

// Where a kept constant buffer is in this command buffer's uniform memory, writing it if it isn't there yet. ~0u: no room (RenderHW makes it).
template <typename T>
__fi u32 GSDeviceVK::ForjaKeptPlace(VKStreamBuffer& buffer, const T& cb, ForjaKeptUniform& up, u32 place, const float* last_level)
{
	const u64 token = ForjaKeptToken();
	if (up.token != token)
	{
		up.token = token;
		up.have = 0;
	}
	if (up.have & (1u << place)) [[likely]]
		return up.offset[place];
	if (!buffer.ReserveMemory(sizeof(T), static_cast<u32>(m_device_properties.limits.minUniformBufferOffsetAlignment)))
		return ~0u;
	u8* const to = buffer.GetCurrentHostPointer();
	std::memcpy(to, &cb, sizeof(T));
	if (last_level)
		std::memcpy(to + offsetof(GSHWDrawConfig::PSConstantBuffer, LODParams) + sizeof(float) * 3, last_level, sizeof(float));
	const u32 offset = buffer.GetCurrentOffset();
	buffer.CommitMemory(sizeof(T));
	up.have |= 1u << place;
	up.offset[place] = offset;
	return offset;
}

// A kept state's pipeline (two with a second alpha pass) for the targets and feedback flags of the pass going on, as RenderHW comes to them.
__noinline bool GSDeviceVK::ForjaKeptPipeline(GSHWDrawConfig& config, ForjaKeptConf& kept, u8 variant, bool with_depth)
{
	PipelineSelector pipe;
	UpdateHWPipelineSelector(config, pipe);
	pipe.ds = with_depth;
	pipe.feedback_loop_flags |= m_current_framebuffer_feedback_loop;
	const VkPipeline pipeline = GetTFXPipeline(pipe);
	VkPipeline pipeline2 = VK_NULL_HANDLE;
	if (config.alpha_second_pass.enable)
	{
		pipe.ps = config.alpha_second_pass.ps;
		pipe.cms = config.alpha_second_pass.colormask;
		pipe.dss = config.alpha_second_pass.depth;
		pipe.bs = config.blend;
		pipeline2 = GetTFXPipeline(pipe);
		if (pipeline2 == VK_NULL_HANDLE)
			return false;
	}
	if (pipeline == VK_NULL_HANDLE)
		return false;
	const u32 at = kept.next_pipe++ % ForjaKeptConf::kPipes;
	kept.variant[at] = variant;
	kept.pipeline[at] = reinterpret_cast<u64>(pipeline);
	kept.pipeline2[at] = reinterpret_cast<u64>(pipeline2);
	return true;
}

bool GSDeviceVK::ForjaDrawKept(GSHWDrawConfig& config, const ForjaKeptDraw& draw)
{
	if (m_ps4_flip_deferred && (++m_ps4_flip_polls & 7) == 0) // as RenderHW
		PS4CompleteDeferredFlip(0);
	GSTextureVK* const rt = static_cast<GSTextureVK*>(config.rt);
	GSTextureVK* const ds = m_current_depth_target; // the pass's: a draw without depth goes on in a pass with it, if it's of the same size
	GSTextureVK* const none = m_null_texture.get();
	GSTextureVK* tex = static_cast<GSTextureVK*>(config.tex);
	GSTextureVK* pal = config.pal ? static_cast<GSTextureVK*>(config.pal) : none;
	const u32 feedback = m_current_framebuffer_feedback_loop;
	const bool reads = config.require_one_barrier; // 685
	const auto ready = [none](const GSTextureVK* t) {
		return t == none || (t->GetLayout() == GSTextureVK::Layout::ShaderReadOnly && t->GetState() != GSTexture::State::Cleared);
	};
	const bool bare = !tex; // 686
	if (bare)
	{
		tex = m_tfx_textures[TFX_TEXTURE_TEXTURE];
		pal = m_tfx_textures[TFX_TEXTURE_PALETTE];
		const auto stays = [&](const GSTextureVK* t) { return t && t != rt && t != ds && ready(t); };
		if (!stays(tex) || !stays(pal))
			tex = pal = none;
	}
	// The queue, the sets and the hardware draws' layout in place; the same targets, nothing of theirs to clear; what RenderHW leaves bound for them.
	if (!ForjaVkRec::HwOne() || g_forja_vk_sets.load(std::memory_order_relaxed) == 0 || !ForjaVkSets::Ready() || ForjaGsTime::st.on ||
		m_current_render_pass == VK_NULL_HANDLE || m_current_pipeline_layout != PipelineLayout::TFX || m_current_framebuffer == VK_NULL_HANDLE ||
		m_current_render_target != rt || rt->GetState() != GSTexture::State::Dirty || (ds && ds->GetState() != GSTexture::State::Dirty) ||
		(config.ds != ds && (config.ds || ds->GetSize() != rt->GetSize())) ||
		(m_dirty_flags & (DIRTY_FLAG_INDEX_BUFFER | DIRTY_FLAG_VIEWPORT | DIRTY_FLAG_LINE_WIDTH)) != 0 ||
		draw.last_level >= ForjaKeptUniform::kPlaces || (reads && !(feedback & FeedbackLoopFlag_ReadAndWriteRT)) || config.require_full_barrier ||
		m_tfx_textures[TFX_TEXTURE_RT] != ((feedback & FeedbackLoopFlag_ReadAndWriteRT) ? rt : none) ||
		m_tfx_textures[TFX_TEXTURE_DEPTH] != ((feedback & FeedbackLoopFlag_ReadAndWriteDepth) ? ds : none) ||
		m_tfx_textures[TFX_TEXTURE_RT_ROV] != none || m_tfx_textures[TFX_TEXTURE_DEPTH_ROV] != none ||
		m_index_buffer != m_index_stream_buffer.GetBuffer() || !ready(tex) || !ready(pal) ||
		m_viewport.width != static_cast<float>(rt->GetWidth()) || m_viewport.height != static_cast<float>(rt->GetHeight()))
		return false;
	// The pipeline and the sampler.
	ForjaKeptConf& kept = *draw.conf;
	if (kept.gen != m_forja_kept_gen) [[unlikely]]
	{
		kept.sampler = reinterpret_cast<u64>(GetSampler(config.sampler));
		std::memset(kept.variant, 0, sizeof(kept.variant));
		kept.next_pipe = 0;
		kept.gen = m_forja_kept_gen;
	}
	const VkSampler sampler = bare ? m_tfx_sampler : reinterpret_cast<VkSampler>(kept.sampler);
	const u8 variant = static_cast<u8>(1 | (ds ? 2 : 0) | (feedback << 2));
	const auto which = [&]() {
		u32 i = 0;
		while (i < ForjaKeptConf::kPipes && kept.variant[i] != variant)
			i++;
		return i;
	};
	u32 at = which();
	if (at == ForjaKeptConf::kPipes) [[unlikely]]
	{
		if (!ForjaKeptPipeline(config, kept, variant, ds != nullptr))
			return false;
		at = which();
	}
	const VkPipeline pipeline = reinterpret_cast<VkPipeline>(kept.pipeline[at]);
	// Everything that can fail, before anything is changed: the textures' set, the constants and the room for the vertices.
	GSTextureVK::ForjaLastSet& last = tex->m_forja_last_set;
	const u32 target = reads ? rt->ForjaId() : 0;
	if (last.gen == ForjaVkSets::s_gen && last.pal == pal->ForjaId() && last.sampler == sampler && last.target == target) [[likely]]
		ForjaVkSets::Used(GetCurrentFenceCounter());
	else
	{
		const VkDescriptorSet made = ForjaTextureSet(tex, sampler, pal, none, m_point_sampler, none, reads ? rt : nullptr);
		if (made == VK_NULL_HANDLE)
			return false;
		last = {made, sampler, pal->ForjaId(), ForjaVkSets::s_gen, target};
	}
	const VkDescriptorSet set = last.set;
	const bool own_level = config.ps.manual_lod;
	const float last_level = static_cast<float>(draw.last_level);
	const auto pixel = [&](ForjaKeptPS& ps) {
		return ForjaKeptPlace(m_fragment_uniform_stream_buffer, ps.cb, ps.up, own_level ? draw.last_level : 0, own_level ? &last_level : nullptr);
	};
	const u32 uniforms[2] = {ForjaKeptPlace(m_vertex_uniform_stream_buffer, draw.vs->cb, draw.vs->up, 0, nullptr), pixel(*draw.ps)};
	const u32 uniforms2[2] = {uniforms[0], draw.ps2 ? pixel(*draw.ps2) : uniforms[1]};
	const u32 vertices_size = config.nverts * static_cast<u32>(sizeof(GSVertex));
	const u32 indices_size = config.nindices * static_cast<u32>(sizeof(u16));
	if (uniforms[0] == ~0u || uniforms[1] == ~0u || uniforms2[1] == ~0u || !m_vertex_stream_buffer.ReserveMemory(vertices_size, sizeof(GSVertex)) ||
		!m_index_stream_buffer.ReserveMemory(indices_size, sizeof(u16)))
		return false;

	m_vertex.start = m_vertex_stream_buffer.GetCurrentOffset() / sizeof(GSVertex);
	m_vertex.count = config.nverts;
	m_index.start = m_index_stream_buffer.GetCurrentOffset() / sizeof(u16);
	m_index.count = config.nindices;
	if (u8 *const vout = m_vertex_stream_buffer.GetCurrentHostPointer(), *const iout = m_index_stream_buffer.GetCurrentHostPointer();
		!ForjaCopias::Lent(config.verts, config.indices) || !ForjaVkRec::CopyWhole(vout, iout, config.verts, config.indices, config.nverts, config.nindices)) // 588
	{
		GSVector4i::storent(vout, config.verts, vertices_size);
		std::memcpy(iout, config.indices, indices_size);
	}
	m_vertex_stream_buffer.CommitMemory(vertices_size);
	m_index_stream_buffer.CommitMemory(indices_size);

	// What changed. The mirrors stay as RenderHW would leave them, and what this way binds apart from them (the constants, which the general way
	// finds by comparing with the last ones it uploaded; the feedback targets, which this draw doesn't read) stays marked for it to bind again.
	const u64 fence = GetCurrentFenceCounter();
	u32 dirty = m_dirty_flags;
	u32 what = 0;
	tex->SetUseFenceCounter(fence);
	pal->SetUseFenceCounter(fence);
	m_tfx_textures[TFX_TEXTURE_TEXTURE] = tex;
	m_tfx_textures[TFX_TEXTURE_PALETTE] = pal;
	m_tfx_textures[TFX_TEXTURE_TEXTURE2] = none;
	m_tfx_textures[TFX_TEXTURE_PALETTE2] = none;
	m_tfx_sampler = sampler;
	if (!bare)
		m_tfx_sampler_sel = config.sampler.key;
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
	m_forja_bound_uniforms[1] = uniforms2[1];
	if (pipeline != m_current_pipeline || (dirty & DIRTY_FLAG_PIPELINE))
		what |= ForjaVkRec::HW_PIPELINE;
	m_current_pipeline = pipeline;
	if (!m_scissor.eq(config.scissor) || (dirty & DIRTY_FLAG_SCISSOR))
	{
		m_scissor = config.scissor;
		what |= ForjaVkRec::HW_SCISSOR;
	}
	if (config.blend.constant_enable && m_blend_constant_color != config.blend.constant)
	{
		m_blend_constant_color = config.blend.constant;
		dirty |= DIRTY_FLAG_BLEND_CONSTANTS;
	}
	if (dirty & DIRTY_FLAG_BLEND_CONSTANTS)
		what |= ForjaVkRec::HW_BLEND;
	m_dirty_flags = dirty & ~static_cast<u32>(DIRTY_FLAG_PIPELINE | DIRTY_FLAG_SCISSOR | DIRTY_FLAG_BLEND_CONSTANTS);
	const VkRect2D scissor = {{m_scissor.x, m_scissor.y}, {static_cast<u32>(m_scissor.width()), static_cast<u32>(m_scissor.height())}};
	const float blend = static_cast<float>(m_blend_constant_color) / 128.0f;
	const s32 vertex_offset = static_cast<s32>(m_vertex.start);
	// banco: dibujo directo
	g_perfmon.Put(GSPerfMon::DrawCalls, draw.ps2 ? 2 : 1);
	const auto barrier = [&]() { // 685: SendHWDraw's
		g_perfmon.Put(GSPerfMon::Barriers, 1);
		ForjaVkRec::CmdImageBarrier(m_current_command_buffer, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
			GetFeedbackBarrierDependencyFlags(), GetColorBufferFeedbackBarrier(rt), true);
	};
	if (reads)
		barrier();
	ForjaVkRec::QueueHwDraw(m_current_command_buffer, what, pipeline, set, uniforms, scissor, blend, config.nindices, m_index.start, vertex_offset);
	if (draw.ps2) // the second alpha pass: the same vertices with its own pipeline and reference
	{
		const VkPipeline pipeline2 = reinterpret_cast<VkPipeline>(kept.pipeline2[at]);
		m_current_pipeline = pipeline2;
		if (config.alpha_second_pass.require_one_barrier)
			barrier();
		ForjaVkRec::QueueHwDraw(m_current_command_buffer, (pipeline2 != pipeline ? ForjaVkRec::HW_PIPELINE : 0) | (uniforms2[1] != uniforms[1] ? ForjaVkRec::HW_UNIFORMS : 0),
			pipeline2, set, uniforms2, scissor, blend, config.nindices, m_index.start, vertex_offset);
	}
	return true;
}
