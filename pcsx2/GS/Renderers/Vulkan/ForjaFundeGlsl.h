// Forja SX2 (579 in the app), "Material y luz en un dibujo" ([Forja] GSFunde): the shaders that do two passes in one, made from tfx.glsl's text.
//
// They are not in tfx.glsl on purpose. The shader cache keeps each shader by its whole text, and each game's list of effects is only good for the
// text it was made with: one more #if there and every player starts over, with every effect compiled again in the middle of a game. This way the
// shaders of every other draw are the same to the last letter. When tfx.glsl changes and a mark isn't found, Fragment gives nothing back and the
// runs go as before (GSDeviceVK::ForjaCanFunde).
#pragma once

#include <algorithm>
#include <string>
#include <string_view>

namespace ForjaFundeGlsl
{
	// The code from kBegin (the texture, its filter, its alpha, the fog, the alpha test) to kEnd is what a pass does up to its colour: it goes twice.
	static constexpr std::string_view kBegin = "#if NEEDS_TEX\n\n#if (PS_AUTOMATIC_LOD != 1)";
	static constexpr std::string_view kEnd = "void ps_fbmask(inout vec4 C)";
	// The mipmap level by hand (manual_lod). In a run it can't go under its piece's first one, as when the piece was a draw (ForjaFunde::FirstLevel).
	static constexpr std::string_view kLevel = "return min(gs_lod, max_lod) - bias;";
	static constexpr const char* kPieceLevel[2] = {
		"return min(max(gs_lod, float(forja_level.x)), max_lod) - bias;", "return min(max(gs_lod, float(forja_level.y)), max_lod) - bias;"};
	static constexpr const char* kLevelIn = "layout(location = 8) flat in uvec2 forja_level;\n";

	// Before tfx.glsl's vertex shader, whose main becomes another function, and after it.
	static constexpr const char* kVertexHead = "#define main forja_first_pass\n";
	static constexpr const char* kVertexTail = R"(
#undef main
layout(location = 7) in vec2 a_st2; // the same vertex in the second pass
layout(location = 8) in uvec4 a_c2;
layout(location = 9) in float a_q2;
layout(location = 6) out vec4 forja_t2;
#if VS2_IIP
layout(location = 7) out vec4 forja_c2;
#else
layout(location = 7) flat out vec4 forja_c2;
#endif
layout(location = 8) flat out uvec2 forja_level; // the piece's first mipmap level in each pass (ForjaFunde::Levels)

void main()
{
	forja_first_pass();
	forja_level = a_uv;
	forja_t2 = vec4(a_st2 - TextureOffset2, a_f.r, a_q2);
	forja_c2 = vec4(a_c2);
}
)";

	// Between the two copies, after the second pass's macros: its texture, constants and functions under the same names.
	static constexpr const char* kSecondHead = R"(
layout(set = 1, binding = 7) uniform sampler2D Texture2;
layout(set = 1, binding = 8) uniform texture2D Palette2;
layout(location = 6) in vec4 forja_t2;
#if PS_IIP
layout(location = 7) in vec4 forja_c2;
#else
layout(location = 7) flat in vec4 forja_c2;
#endif
#define Texture Texture2
#define Palette Palette2
#define WH WH2
#define HalfTexel HalfTexel2
#define MinMax MinMax2
#define LODParams LODParams2
#define STRange STRange2
#define STScale STScale2
#define TC_OffsetHack TC_OffsetHack2
#define FogColor DitherMatrix[0].rgb
#define manual_lod manual_lod_2
#define sample_c_af sample_c_af_2
#define sample_c sample_c_2
#define sample_p sample_p_2
#define sample_p_norm sample_p_norm_2
#define clamp_wrap_uv clamp_wrap_uv_2
#define sample_4c sample_4c_2
#define sample_4_index sample_4_index_2
#define sample_4p sample_4p_2
#define fetch_raw_depth fetch_raw_depth_2
#define fetch_raw_color fetch_raw_color_2
#define fetch_c fetch_c_2
#define clamp_wrap_uv_depth clamp_wrap_uv_depth_2
#define sample_depth sample_depth_2
#define fetch_red fetch_red_2
#define fetch_green fetch_green_2
#define fetch_blue fetch_blue_2
#define fetch_alpha fetch_alpha_2
#define fetch_rgb fetch_rgb_2
#define fetch_gXbY fetch_gXbY_2
#define sample_color sample_color_2
#define tfx tfx_2
#define atst atst_2
#define fog fog_2
#define ps_color ps_color_2
)";

	// B's test, by the colour it gives and by the first pass's function names: the macros are back to the first pass's after this.
	static constexpr const char* kSecondTail = R"(
#undef atst
#undef ps_color
)";

	// PS_FUNDE: GSHWDrawConfig::Funde::Kind. PS1_BLEND_*, PS2_BLEND_*: each pass's equation, (A - B) * C + D, with the registers' numbers (0 its own
	// colour or alpha, 1 the target's, 2 zero or FIX; the target's alpha never gets here). PS2_AFAIL: the second pass's, 0 to 3 as in TEST.
	//   A leaves Cs1 * ks1 + Cd * kd1, B leaves Cs2 * ks2 + that * kd2 = (Cs2 * ks2 + kd2 * Cs1 * ks1) + Cd * (kd1 * kd2)
	// so the first output is the bracket and the second the target's factor. Nothing is clamped in between (ForjaFunde::Ranges saw to it).
	static constexpr const char* kMain = R"(
#define FORJA_K(a, b, d, col, C) ((a == col ? C : 0.0f) - (b == col ? C : 0.0f) + (d == col ? 1.0f : 0.0f))

void main()
{
	float input_z = gl_FragCoord.z;
	#if PS_ZFLOOR
		input_z = floor(input_z * exp2(32.0f)) * exp2(-32.0f);
	#endif

	#if PS_FUNDE != 4
		vec4 C1 = ps_color();
		#if PS1_BLEND_C == 2
			float K1 = Af;
		#else
			float K1 = C1.a / 128.0f;
		#endif
		#if PS_FBA
			if (C1.a < 128.0f) C1.a += 128.0f;
		#endif
	#endif
	#if PS_FUNDE != 3
		vec4 C2 = ps_color_2();
		#if PS2_BLEND_C == 2
			float K2 = _pad3_cb1;
		#else
			float K2 = C2.a / 128.0f;
		#endif
		// What the second pass's alpha test leaves out of its colour and of its alpha. (Its Z is the first one's.)
		bool pass2 = atst_2(C2);
		bool rgb2 = pass2 || PS2_AFAIL == 1 || PS2_AFAIL == 3;
		bool a2 = pass2 || PS2_AFAIL == 1;
		#if PS_FBA
			if (C2.a < 128.0f) C2.a += 128.0f;
		#endif
	#endif
	#if PS_RTA_CORRECTION
		const float a_one = 128.0f;
	#else
		const float a_one = 255.0f;
	#endif
	const vec3 zero = vec3(0.0f);

	#if PS_FUNDE == 1
		// The first pass doesn't read the target: all of it here, with the GS's own whole numbers.
		if (forja_t2.w == 0.0f) // a piece without its second pass (ForjaFunde::kNoSecond)
			rgb2 = a2 = false;
		vec3 left = clamp(trunc(((PS1_BLEND_A == 0 ? C1.rgb : zero) - (PS1_BLEND_B == 0 ? C1.rgb : zero)) * K1 + (PS1_BLEND_D == 0 ? C1.rgb : zero)), 0.0f, 255.0f);
		if (rgb2)
		{
			vec3 A = PS2_BLEND_A == 0 ? C2.rgb : (PS2_BLEND_A == 1 ? left : zero);
			vec3 B = PS2_BLEND_B == 0 ? C2.rgb : (PS2_BLEND_B == 1 ? left : zero);
			vec3 D = PS2_BLEND_D == 0 ? C2.rgb : (PS2_BLEND_D == 1 ? left : zero);
			left = clamp(trunc((A - B) * K2 + D), 0.0f, 255.0f);
		}
		o_col0 = vec4(left / 255.0f, (a2 ? C2.a : C1.a) / a_one);
	#else
		// The blend rounds and the GS cuts: the usual step for one cut (ps_blend), and the middle of the first pass's own, by the second one's factor
		// (with a factor of 1 a pass cuts nothing). Never more than one step away from the GS, and as often over it as under.
		float cut = 124.0f / 256.0f;
		float alpha, keep = 0.0f;
		#if PS_FUNDE == 4
			if (!rgb2)
				discard;
			vec3 src = zero;
			float dst = 1.0f;
		#else
			vec3 src = C1.rgb * FORJA_K(PS1_BLEND_A, PS1_BLEND_B, PS1_BLEND_D, 0, K1);
			float dst = FORJA_K(PS1_BLEND_A, PS1_BLEND_B, PS1_BLEND_D, 1, K1);
			alpha = C1.a;
		#endif
		#if PS_FUNDE != 3
			#if PS_FUNDE == 2
			if (rgb2)
			#endif
			{
				float ks2 = FORJA_K(PS2_BLEND_A, PS2_BLEND_B, PS2_BLEND_D, 0, K2);
				float kd2 = FORJA_K(PS2_BLEND_A, PS2_BLEND_B, PS2_BLEND_D, 1, K2);
				src = C2.rgb * ks2 + src * kd2;
				dst *= kd2;
				#if PS_FUNDE == 2
					cut += (K1 == 1.0f || K2 == 1.0f) ? 0.0f : 0.5f * kd2;
				#endif
			}
			#if PS_FUNDE == 2
				if (a2)
					alpha = C2.a;
			#else
				alpha = a2 ? C2.a : 0.0f; // left out: the target's own, once
				keep = a2 ? 0.0f : 1.0f;
			#endif
		#endif
		o_col0 = vec4((src - cut) / 255.0f, alpha / a_one);
		o_col1 = vec4(vec3(dst), keep);
	#endif

	#if PS_ZCLAMP
		input_z = min(input_z, MaxDepthPS);
	#endif
	#if PS_RETURN_DEPTH
		gl_FragDepth = input_z;
	#endif
}

#endif
)";

	// source: tfx.glsl. first: the macros of the first pass. second: the second pass's, each one with its #undef before.
	inline std::string Fragment(std::string_view source, std::string_view first, std::string_view second, std::string_view first_again)
	{
		std::string lf; // (a tfx.glsl with the line ends of Windows)
		if (source.find('\r') != std::string_view::npos)
		{
			lf.reserve(source.size());
			for (const char c : source)
			{
				if (c != '\r')
					lf += c;
			}
			source = lf;
		}
		const size_t begin = source.find(kBegin), end = source.find(kEnd);
		if (begin == std::string_view::npos || end == std::string_view::npos || end < begin || source.find(kBegin, begin + 1) != std::string_view::npos)
			return {};
		const std::string_view pass = source.substr(begin, end - begin);
		const size_t level = pass.find(kLevel);
		if (level == std::string_view::npos || pass.find(kLevel, level + 1) != std::string_view::npos)
			return {};
		std::string out;
		out.reserve(source.size() + pass.size() + 16384);
		out.append(first).append(source.substr(0, begin)).append(kLevelIn).append(pass.substr(0, level)).append(kPieceLevel[0]);
		out.append(pass.substr(level + kLevel.size())).append(second).append(kSecondHead);
		for (size_t at = 0; at < pass.size();)
		{
			const size_t next = std::min(pass.find("vsIn.", at), at <= level ? level : std::string_view::npos);
			out.append(pass.substr(at, next - at));
			if (next == level)
			{
				out.append(kPieceLevel[1]), at = level + kLevel.size();
				continue;
			}
			if (next == std::string_view::npos)
				break;
			const std::string_view rest = pass.substr(next + 5);
			if (rest.starts_with("t."))
				out.append("forja_t2."), at = next + 7;
			else if (rest.starts_with("ti."))
				out.append("vec4(0.0f)."), at = next + 8; // only for a depth texture, which never gets here
			else if (rest.starts_with("c)"))
				out.append("forja_c2)"), at = next + 7;
			else
				out.append("vsIn."), at = next + 5; // the 183's slot, under its own #if
		}
		out.append(kSecondTail).append(first_again).append(kMain);
		return out;
	}
} // namespace ForjaFundeGlsl
