// SPDX-License-Identifier: GPL-3.0-or-later
// Forja SX2 (229 in the app): "Generación v2", Forja's own interpolation of a generated frame, in four short compute passes that take the
// place of FSR3's vector field and the PS4 pass of compilation 136 (GSDeviceVK.cpp, FORJA_FG_INTERPOLATE_SHADER). FSR3's optical flow
// (ps5_framegen.cpp) is kept: its 8x8 blocks' vectors are where the motion comes from.
//
// Why (informes/INVESTIGACION_GENERADORES_CUADROS_2026-11-29.md, informes/GENERACION_V2_229_2026-11-30.md): the 136 pass chose, for each
// 2x2 quad of the frame being made, the best of the 9 block vectors around it (a search at the destination). At 15-20 game frames a second
// the edge of something that moves has gone further than a block by the middle frame, the right vector is not among the 9, and the quad
// falls back to the new frame unmoved: the "pieces of the buildings that are missing" Joseph saw in Bully, the pixelated hair and smoke of
// Shadow of the Colossus (a hard choice per quad), the blur when turning (50/50 blend without knowing which side sees the pixel). Every
// mature interpolator (FSR3, MVTools/SVP, FRUC, RIFE) carries each vector from where it starts to where it is at t instead. Here:
//
//  1. Blocks   one thread per 8x8 block of the new frame: the best motion among the flow's own and its 4 neighbours' (both ways, the
//              flow's sign is not assumed), still, and this block's motion in the frame before (the 3DRS temporal candidate), refined to
//              half a pixel with a parabola on each axis; and how unlike its two ends are (16 points, the sum of the channels).
//              v: C(q) ~ P(q + v). A histogram of the errors goes to the CPU (a few frames later, never waiting): its lower quarter is the
//              game's "noise" (dithering, bloom, film grain), learned over the frames, from which "explained" is judged.
//  2. Project  each block goes to where it is at t (its centre + v(1 - t)) and claims the cells of 4x4 pixels it covers there, one pixel
//              bigger so nothing cracks open: imageAtomicMax of a key, its priority in the high bits (the lowest error first: what both
//              frames show is in front; then the fastest) and the block's number in the low 17.
//  3. Cells    a cell nobody claimed is what is covered in the new frame: it takes the vector of a neighbouring cell that the frame
//              before's own field confirms where that content was in the old frame (what was behind), from the old frame only; without
//              that, the neighbour with the lowest priority (the one behind). A claimed cell whose block's two ends don't match is what
//              comes out from behind: from the new frame only.
//  4. Colour   one thread per 2x2 pixels: each pixel's vector, the mean of its 4 nearest cells that move like the nearest one (smooth on
//              a surface, sharp at an edge, no blocks); the two ends blended by t, or the one side where the other doesn't exist; against
//              "still" (the HUD, flat areas); and when most blocks are unexplained (a cut, a turn the flow can't reach) the game's own
//              frame instead of a broken one (AMD's "Repeat Frame" of AFMF 2.1: the cadence stays, the content degrades).
//
// herramientas/simulaciones/simular_generacion_v2.py copies these passes in numpy and measures them against the true middle frame in 12
// scenes like Joseph's (a sharp turn, a camera following the character, parallax, accelerating, smoke, a thin fast spear, a HUD, a cut, a
// flash): mean error 2.91 -> 1.87 %, pixels visibly wrong 10.2 -> 5.4 %, the blocky look 0.38 -> 0.17. herramientas/banco_vulkan runs
// THIS code (ps5_framegen.cpp with FSR3's real optical flow, these GLSL passes) on Mesa's lavapipe with Khronos' validation layer, 12
// scenes of 16 frames at 640x360: mean error 4.32 -> 3.58 %, visibly wrong 14.9 -> 11.6 %, blocky 0.16 -> 0.08; it wins in 11 of 12 (a
// tie with the spear: an object thinner than a block has no vector of its own in the flow), and the layer finds nothing in these passes.
//
// Registers: each pass is short (the 136's lesson: PS5SX2's single pass of 256 VGPRs hung the GPU under radv/ps4). All four go in the
// same command buffer as the optical flow, one submission per generated frame as before.
#pragma once

#include <cstdint>
#include <string_view>

namespace forja_fg_v2
{
	// The push constants of the four passes (std430: as the GLSL block below lays them out).
	struct PushConstants
	{
		std::int32_t size[2];      // the frame, in pixels
		std::int32_t flow_size[2]; // the optical flow's blocks of 8x8
		std::int32_t grid_size[2]; // the cells of 4x4
		float rcp[2];              // 1 / size
		float t;                   // the moment made, 0..1 (0.5: halfway)
		float noise;               // the game's noise floor (the sum of the channels' differences of a block well explained)
		float hi;                  // over this a block is unexplained (noise x 4 + 0.2)
		float flow_scale;          // pixels per unit of the flow (1: the flow at the frame's size)
		std::uint32_t flags;       // 1: the frame before's blocks are valid; 2: show the decisions in colour
		std::uint32_t pad[3];
	};
	static_assert(sizeof(PushConstants) == 64);

	constexpr std::uint32_t kFlagPrevious = 1u;
	constexpr std::uint32_t kFlagDebug = 2u;
	constexpr std::uint32_t kCell = 4;          // the cells' size in pixels
	constexpr std::uint32_t kMaxBlocks = 1u << 17; // the block's number in the key's low bits
	constexpr std::uint32_t kStatsWords = 64;   // the statistics buffer (256 bytes)
	// The statistics buffer's words (the GLSL block Stats).
	enum StatsWord : std::uint32_t
	{
		kHist = 0, // 32 bins of a block's error, 1/64 wide (the last one holds everything from 31/64 up)
		kBlocks = 32,
		kUnexplained = 33,
		kHoles = 34,
		kOnlyNew = 35,
		kOnlyOld = 36,
		kRepeated = 37,
		kHolesUnconfirmed = 38,
	};

#define FORJA_FG_V2_COMMON \
	"#version 460 core\n" \
	"layout(local_size_x = 8, local_size_y = 8, local_size_z = 1) in;\n" \
	"layout(push_constant) uniform FgV2\n" \
	"{\n" \
	"	ivec2 size;\n" \
	"	ivec2 flow_size;\n" \
	"	ivec2 grid_size;\n" \
	"	vec2 rcp;\n" \
	"	float t;\n" \
	"	float noise;\n" \
	"	float hi;\n" \
	"	float flow_scale;\n" \
	"	uint flags;\n" \
	"	uint pad0;\n" \
	"	uint pad1;\n" \
	"	uint pad2;\n" \
	"} pc;\n"

#define FORJA_FG_V2_STATS(binding) \
	"layout(set = 0, binding = " #binding ", std430) buffer Stats\n" \
	"{\n" \
	"	uint hist[32];\n" \
	"	uint blocks;\n" \
	"	uint unexplained;\n" \
	"	uint holes;\n" \
	"	uint only_new;\n" \
	"	uint only_old;\n" \
	"	uint repeated;\n" \
	"	uint holes_unconfirmed;\n" \
	"	uint spare[25];\n" \
	"} st;\n"

	// Pass 1: the blocks.
	static constexpr std::string_view kBlocksShader = FORJA_FG_V2_COMMON
		"layout(set = 0, binding = 0, rg16i) uniform readonly iimage2D r_flow;\n"
		"layout(set = 0, binding = 1) uniform texture2D r_previous;\n"
		"layout(set = 0, binding = 2) uniform texture2D r_current;\n"
		"layout(set = 0, binding = 3) uniform sampler s_linear;\n"
		"layout(set = 0, binding = 4, rgba16f) uniform writeonly image2D w_blocks;\n"
		"layout(set = 0, binding = 5, rgba16f) uniform readonly image2D r_blocks_previous;\n"
		FORJA_FG_V2_STATS(6)
		R"(
vec3 Current(ivec2 px) { return texelFetch(sampler2D(r_current, s_linear), px, 0).rgb; }
vec3 Previous(vec2 p) { return textureLod(sampler2D(r_previous, s_linear), p * pc.rcp, 0.0).rgb; }

// How unlike this frame's block is to the previous frame moved by v (C(q) ~ P(q + v), in pixels): 16 points, the sum of the channels.
float BlockError(ivec2 origin, vec2 v)
{
	float e = 0.0;
	for (int j = 0; j < 4; j++)
	{
		for (int i = 0; i < 4; i++)
		{
			ivec2 q = min(origin + ivec2(i * 2 + 1, j * 2 + 1), pc.size - 1);
			vec3 d = Current(q) - Previous(vec2(q) + 0.5 + v);
			e += abs(d.r) + abs(d.g) + abs(d.b);
		}
	}
	return e * 0.0625;
}

void main()
{
	ivec2 b = ivec2(gl_GlobalInvocationID.xy);
	if (b.x >= pc.flow_size.x || b.y >= pc.flow_size.y)
		return;
	ivec2 origin = b * 8;
	float e0 = BlockError(origin, vec2(0.0));
	vec2 best = vec2(0.0);
	float best_e = e0 * 0.97; // still, slightly favoured (the HUD, flat areas)
	for (int k = 0; k < 5; k++)
	{
		ivec2 around = k == 0 ? ivec2(0, 0) : k == 1 ? ivec2(-1, 0) : k == 2 ? ivec2(1, 0) : k == 3 ? ivec2(0, -1) : ivec2(0, 1);
		ivec2 at = clamp(b + around, ivec2(0), pc.flow_size - 1);
		vec2 f = vec2(imageLoad(r_flow, at).xy) * pc.flow_scale;
		if (f.x == 0.0 && f.y == 0.0)
			continue;
		for (int way = 0; way < 2; way++)
		{
			vec2 v = way == 0 ? f : -f;
			float e = BlockError(origin, v);
			if (e < best_e)
			{
				best_e = e;
				best = v;
			}
		}
	}
	if ((pc.flags & 1u) != 0u)
	{
		vec2 v = imageLoad(r_blocks_previous, b).xy;
		float e = BlockError(origin, v);
		if (e < best_e)
		{
			best_e = e;
			best = v;
		}
	}
	// Half a pixel: a parabola on each axis through the errors at -0.5, 0 and +0.5 (the flow's vectors are whole pixels).
	vec2 fine = best;
	for (int axis = 0; axis < 2; axis++)
	{
		vec2 d = axis == 0 ? vec2(0.5, 0.0) : vec2(0.0, 0.5);
		float em = BlockError(origin, best - d);
		float ep = BlockError(origin, best + d);
		float den = em - 2.0 * best_e + ep;
		float off = den > 1e-6 ? 0.25 * (em - ep) / den : 0.0;
		fine[axis] += clamp(off, -0.5, 0.5);
	}
	float ef = BlockError(origin, fine);
	if (ef < best_e)
	{
		best_e = ef;
		best = fine;
	}
	imageStore(w_blocks, b, vec4(best, best_e, e0));
	atomicAdd(st.hist[min(int(best_e * 64.0), 31)], 1u);
	atomicAdd(st.blocks, 1u);
	if (best_e > pc.hi)
		atomicAdd(st.unexplained, 1u);
}
)";

	// Pass 2: each block to where it is at t.
	static constexpr std::string_view kSplatShader = FORJA_FG_V2_COMMON
		"layout(set = 0, binding = 0, rgba16f) uniform readonly image2D r_blocks;\n"
		"layout(set = 0, binding = 1, r32ui) uniform coherent uimage2D g_grid;\n"
		R"(
void main()
{
	ivec2 b = ivec2(gl_GlobalInvocationID.xy);
	if (b.x >= pc.flow_size.x || b.y >= pc.flow_size.y)
		return;
	vec4 block = imageLoad(r_blocks, b);
	vec2 v = block.xy;
	vec2 pos = vec2(b * 8) + 4.0 + v * (1.0 - pc.t);
	// The priority: the lowest error first (9 bits: what both frames show is what is in front), then the fastest (5 bits, FSR3's rule,
	// saturating at 5 % of the picture's diagonal); the block's number in the low 17 bits. +1: a claimed cell is never 0.
	uint q_err = uint(clamp(1.0 - block.z / (pc.hi * 2.0), 0.0, 1.0) * 511.0 + 0.5);
	uint q_mag = uint(clamp(length(v) / (0.05 * length(vec2(pc.size))), 0.0, 1.0) * 31.0 + 0.5);
	uint key = ((((q_err << 5) | q_mag) + 1u) << 17) | uint(b.y * pc.flow_size.x + b.x);
	const float h = 5.0; // half the block, and a pixel more
	ivec2 k0 = ivec2(ceil((pos - h - 2.0) * 0.25));
	for (int oy = 0; oy < 3; oy++)
	{
		for (int ox = 0; ox < 3; ox++)
		{
			ivec2 k = k0 + ivec2(ox, oy);
			vec2 centre = vec2(k * 4) + 2.0;
			if (k.x < 0 || k.y < 0 || k.x >= pc.grid_size.x || k.y >= pc.grid_size.y || centre.x >= pos.x + h || centre.y >= pos.y + h)
				continue;
			imageAtomicMax(g_grid, k, key);
		}
	}
}
)";

	// Pass 3: each cell's vector and side.
	static constexpr std::string_view kCellsShader = FORJA_FG_V2_COMMON
		"layout(set = 0, binding = 0, r32ui) uniform readonly uimage2D r_grid;\n"
		"layout(set = 0, binding = 1, rgba16f) uniform readonly image2D r_blocks;\n"
		"layout(set = 0, binding = 2, rgba16f) uniform readonly image2D r_blocks_previous;\n"
		"layout(set = 0, binding = 3, rgba16f) uniform writeonly image2D w_cells;\n"
		FORJA_FG_V2_STATS(4)
		R"(
vec2 VectorOf(uint key)
{
	uint index = key & 0x1FFFFu;
	return imageLoad(r_blocks, ivec2(int(index % uint(pc.flow_size.x)), int(index / uint(pc.flow_size.x)))).xy;
}

void main()
{
	ivec2 k = ivec2(gl_GlobalInvocationID.xy);
	if (k.x >= pc.grid_size.x || k.y >= pc.grid_size.y)
		return;
	uint key = imageLoad(r_grid, k).x;
	vec4 cell;
	if (key != 0u)
	{
		uint index = key & 0x1FFFFu;
		vec4 block = imageLoad(r_blocks, ivec2(int(index % uint(pc.flow_size.x)), int(index / uint(pc.flow_size.x))));
		bool only_new = block.z > pc.hi; // its two ends don't match: it comes out from behind, the old frame doesn't have it
		if (only_new)
			atomicAdd(st.only_new, 1u);
		cell = vec4(block.xy, only_new ? 1.0 : 0.0, block.z);
	}
	else
	{
		// Covered in the new frame: a neighbour's vector, the one the frame before's field confirms in the old frame (what was behind).
		bool have_previous = (pc.flags & 1u) != 0u;
		bool found = false;
		uint low_key = 0xFFFFFFFFu;
		vec2 low_v = vec2(0.0);
		vec2 best = vec2(0.0);
		float best_s = 1e9;
		for (int r = 1; r <= 3 && !found; r++)
		{
			for (int dy = -r; dy <= r; dy++)
			{
				for (int dx = -r; dx <= r; dx++)
				{
					ivec2 n = k + ivec2(dx, dy);
					if (n.x < 0 || n.y < 0 || n.x >= pc.grid_size.x || n.y >= pc.grid_size.y)
						continue;
					uint nk = imageLoad(r_grid, n).x;
					if (nk == 0u)
						continue;
					found = true;
					vec2 v = VectorOf(nk);
					if (nk < low_key)
					{
						low_key = nk;
						low_v = v;
					}
					if (have_previous)
					{
						vec2 old_pos = vec2(k * 4) + 2.0 + v * pc.t; // where that content was in the old frame
						ivec2 ob = clamp(ivec2(floor(old_pos * 0.125)), ivec2(0), pc.flow_size - 1);
						vec2 u = imageLoad(r_blocks_previous, ob).xy; // how it moved there, one frame before
						float s = length(u - v);
						if (s < best_s)
						{
							best_s = s;
							best = v;
						}
					}
				}
			}
		}
		bool confirmed = have_previous && best_s < 1.5 + 0.2 * length(best);
		atomicAdd(st.holes, 1u);
		if (!confirmed)
			atomicAdd(st.holes_unconfirmed, 1u);
		if (found)
			atomicAdd(st.only_old, 1u);
		cell = vec4(confirmed ? best : low_v, found ? 2.0 : 0.0, 0.0);
	}
	imageStore(w_cells, k, cell);
}
)";

	// Pass 4: the colour, 2x2 pixels a thread.
	static constexpr std::string_view kColorShader = FORJA_FG_V2_COMMON
		"layout(set = 0, binding = 0, rgba16f) uniform readonly image2D r_cells;\n"
		"layout(set = 0, binding = 1) uniform texture2D r_previous;\n"
		"layout(set = 0, binding = 2) uniform texture2D r_current;\n"
		"layout(set = 0, binding = 3) uniform sampler s_linear;\n"
		"layout(set = 0, binding = 4, rgba8) uniform writeonly image2D rw_output;\n"
		FORJA_FG_V2_STATS(5)
		R"(
vec3 Previous(vec2 p) { return textureLod(sampler2D(r_previous, s_linear), p * pc.rcp, 0.0).rgb; }
vec3 Current(vec2 p) { return textureLod(sampler2D(r_current, s_linear), p * pc.rcp, 0.0).rgb; }

void main()
{
	ivec2 base = ivec2(gl_GlobalInvocationID.xy) * 2;
	if (base.x >= pc.size.x || base.y >= pc.size.y)
		return;
	float t = pc.t;
	// Most blocks unexplained (a cut: ~70 %; a scene of motion: 14 % at most in the bench): the game's own frame, never a broken one.
	float unexplained = float(st.unexplained) / float(max(st.blocks, 1u));
	float repeat = clamp((unexplained - 0.35) / 0.2, 0.0, 1.0);
	if (repeat > 0.0 && gl_GlobalInvocationID.x == 0u && gl_GlobalInvocationID.y == 0u)
		atomicAdd(st.repeated, 1u);
	bool debug = (pc.flags & 2u) != 0u;
	for (int i = 0; i < 4; i++)
	{
		ivec2 px = base + ivec2(i & 1, i >> 1);
		if (px.x >= pc.size.x || px.y >= pc.size.y)
			continue;
		vec2 p = vec2(px) + 0.5;
		vec2 g = (p - 2.0) * 0.25; // the cells' centres are at 4k + 2
		ivec2 g0 = clamp(ivec2(floor(g)), ivec2(0), pc.grid_size - 1);
		ivec2 g1 = min(g0 + 1, pc.grid_size - 1);
		vec2 f = clamp(g - vec2(g0), 0.0, 1.0);
		ivec2 gn = ivec2(f.x < 0.5 ? g0.x : g1.x, f.y < 0.5 ? g0.y : g1.y);
		vec4 cn = imageLoad(r_cells, gn);
		// The vector: the 4 nearest cells, each by its bilinear weight, if it moves like the nearest one and takes the same side.
		vec2 sum = vec2(0.0);
		float weight = 0.0;
		for (int c = 0; c < 4; c++)
		{
			ivec2 at = ivec2((c & 1) != 0 ? g1.x : g0.x, (c & 2) != 0 ? g1.y : g0.y);
			float wb = ((c & 1) != 0 ? f.x : 1.0 - f.x) * ((c & 2) != 0 ? f.y : 1.0 - f.y);
			vec4 ci = imageLoad(r_cells, at);
			vec2 dv = ci.xy - cn.xy;
			float ws = abs(ci.z - cn.z) < 0.5 ? wb * exp(-dot(dv, dv) * (1.0 / 4.5)) : 0.0;
			sum += ci.xy * ws;
			weight += ws;
		}
		vec2 v = weight > 1e-6 ? sum / weight : cn.xy;
		vec3 a = Previous(p + v * t);
		vec3 b = Current(p - v * (1.0 - t));
		vec3 color;
		if (cn.z < 0.5)
		{
			// Both frames see it: the two ends blended by t; where they don't agree, the new frame's end (moved, never the unmoved frame);
			// and "still" where it explains the pixel better (the HUD, flat areas).
			vec3 dd = abs(a - b);
			float d = dd.r + dd.g + dd.b;
			vec3 a0 = Previous(p);
			vec3 b0 = Current(p);
			vec3 dz = abs(a0 - b0);
			float z = dz.r + dz.g + dz.b;
			float trust = clamp((pc.hi * 2.2 - d) / (pc.hi * 1.4), 0.0, 1.0);
			vec3 moved = mix(b, mix(a, b, t), trust);
			float w0 = clamp((d - z - pc.noise * 2.0) / (pc.noise * 4.0 + 0.1), 0.0, 1.0);
			color = mix(moved, mix(a0, b0, t), w0);
			if (debug)
				color = mix(vec3(dot(color, vec3(0.3, 0.59, 0.11))), vec3(0.1, 0.9, 0.2), 0.35 * (1.0 - w0));
		}
		else if (cn.z < 1.5)
		{
			color = b; // comes out from behind: only the new frame has it
			if (debug)
				color = mix(vec3(dot(color, vec3(0.3, 0.59, 0.11))), vec3(1.0, 0.15, 0.1), 0.5);
		}
		else
		{
			color = a; // covered in the new frame: only the old one has it
			if (debug)
				color = mix(vec3(dot(color, vec3(0.3, 0.59, 0.11))), vec3(0.15, 0.3, 1.0), 0.5);
		}
		color = mix(color, Current(p), repeat);
		if (debug && repeat > 0.0)
			color = mix(color, vec3(0.9, 0.1, 0.9), 0.3 * repeat);
		imageStore(rw_output, px, vec4(color, 1.0));
	}
}
)";

	// 231 in the app: "Mezcla", the generated frame as the two frames mixed by t, without optical flow (AMD's "Blended Frame" in AFMF 2.1).
	// The 230 on the console and 12 of its frames on the bench (herramientas/banco_vulkan/volcados.py): moving the picture's pieces with
	// FSR3's 8x8 vectors broke Wander and Agro in Shadow of the Colossus with either pass, and the plain mix measured as well (3.90 % against
	// 3.93 % the 136 pass and 3.97 % v2) with nothing broken: a soft double picture, in a game that blurs its own motion.
	static constexpr std::string_view kBlendShader = FORJA_FG_V2_COMMON
		"layout(set = 0, binding = 0) uniform texture2D r_previous;\n"
		"layout(set = 0, binding = 1) uniform texture2D r_current;\n"
		"layout(set = 0, binding = 2) uniform sampler s_linear;\n"
		"layout(set = 0, binding = 3, rgba8) uniform writeonly image2D rw_output;\n"
		R"(
void main()
{
	ivec2 base = ivec2(gl_GlobalInvocationID.xy) * 2;
	for (int i = 0; i < 4; i++)
	{
		ivec2 px = base + ivec2(i & 1, i >> 1);
		if (px.x >= pc.size.x || px.y >= pc.size.y)
			continue;
		vec3 a = texelFetch(sampler2D(r_previous, s_linear), px, 0).rgb;
		vec3 b = texelFetch(sampler2D(r_current, s_linear), px, 0).rgb;
		imageStore(rw_output, px, vec4(mix(a, b, pc.t), 1.0));
	}
}
)";

#undef FORJA_FG_V2_COMMON
#undef FORJA_FG_V2_STATS
} // namespace forja_fg_v2
