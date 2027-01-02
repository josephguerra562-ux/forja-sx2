// SPDX-FileCopyrightText: 2026 Forja SX2
// SPDX-License-Identifier: GPL-3.0+

// Forja SX2 (636 in the app, "Efecto de reserva", AI-assisted): Mesa's spirv_to_nir returns NULL for a shader it can't read, and RADV
// writes through that NULL (radv_shader.c, radv_shader_spirv_to_nir: "nir->info.internal |= is_internal"), so the game closes. The
// linker sends the driver's calls here (--wrap=spirv_to_nir, ps4/vm/CMakeLists.txt): when a shader is refused, the driver gets one that
// draws nothing, the log says so, and the game goes on without that effect.

#include "GS/Renderers/Vulkan/ForjaSpirv.h"

#include <cstddef>
#include <cstdint>
#include <initializer_list>

extern void ProbeLog(const char* format, ...);

unsigned g_forja_spirv_refused = 0; // GSDeviceVK::CreateTFXPipeline names the effect

extern "C" {

struct nir_shader;
struct nir_spirv_specialization;
struct spirv_to_nir_options;
struct nir_shader_compiler_options;

nir_shader* __real_spirv_to_nir(const uint32_t* words, size_t word_count, nir_spirv_specialization* spec, unsigned num_spec, int stage,
	const char* entry_point_name, const spirv_to_nir_options* options, const nir_shader_compiler_options* nir_options);

nir_shader* __wrap_spirv_to_nir(const uint32_t* words, size_t word_count, nir_spirv_specialization* spec, unsigned num_spec, int stage,
	const char* entry_point_name, const spirv_to_nir_options* options, const nir_shader_compiler_options* nir_options)
{
	nir_shader* const nir = __real_spirv_to_nir(words, word_count, spec, num_spec, stage, entry_point_name, options, nir_options);
	if (nir)
		return nir;

	++g_forja_spirv_refused;
	ProbeLog("Spare effect (636 in the app): the driver can't read a shader of stage %d (%u words, sum %06x, whole=%d): drawing nothing with it",
		stage, static_cast<unsigned>(word_count), word_count != 0 ? ForjaSpirvSuma(words, word_count) : 0u,
		ForjaSpirvEntero(words, word_count, static_cast<uint32_t>(stage)) ? 1 : 0);

	// "void main() {}", or "void main() { discard; }" in a pixel shader. Mesa's stages 0, 4 and 5 are SPIR-V's Vertex, Fragment and GLCompute.
	if (stage != 0 && stage != 4 && stage != 5)
		return nullptr;
	uint32_t spare[48];
	unsigned n = 0;
	const auto op = [&](uint32_t code, std::initializer_list<uint32_t> operands) {
		spare[n++] = (static_cast<uint32_t>(operands.size() + 1) << 16) | code;
		for (const uint32_t o : operands)
			spare[n++] = o;
	};
	for (const uint32_t w : {0x07230203u, 0x00010000u, 0u, 6u, 0u})
		spare[n++] = w;
	op(17, {1}); // OpCapability Shader
	op(14, {0, 1}); // OpMemoryModel Logical GLSL450
	op(15, {static_cast<uint32_t>(stage), 4, 0x6e69616du, 0}); // OpEntryPoint %4 "main"
	if (stage == 4)
		op(16, {4, 7}); // OpExecutionMode OriginUpperLeft
	else if (stage == 5)
		op(16, {4, 17, 1, 1, 1}); // LocalSize 1 1 1
	op(19, {2}); // %2 = OpTypeVoid
	op(33, {3, 2}); // %3 = OpTypeFunction %2
	op(54, {2, 4, 0, 3}); // %4 = OpFunction
	op(248, {5}); // %5 = OpLabel
	op(stage == 4 ? 252 : 253, {}); // OpKill, OpReturn
	op(56, {}); // OpFunctionEnd
	return __real_spirv_to_nir(spare, n, nullptr, 0, stage, "main", options, nir_options);
}

} // extern "C"
