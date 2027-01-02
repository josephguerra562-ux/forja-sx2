// PS4 static adapter (derived from the earlier console port): the part of shaderc's C API that PCSX2's Vulkan renderer calls
// (GS/Renderers/Vulkan/VKShaderCache.cpp, dyn_shaderc), implemented statically
// over glslang's C++ interface. This PS4 target does not load shaderc_shared at run time,
// and the port links glslang (PCSX2's own pin, 275822a / 16.3.0) instead.
//
// What differs from shaderc: no SPIRV-Tools, so optimization levels are accepted
// and ignored (the driver's compiler, ACO, optimizes the SPIR-V it receives), and
// no #include callbacks (PCSX2's Vulkan shaders include nothing). GLSL in, SPIR-V
// 1.0 for Vulkan 1.0 out -- the target PCSX2 asks for (shaderc_target_env_vulkan,
// version 0).
//
// 638 in the app, "Efectos en una pasada": the text goes to TShader::parse as it is, without glslang_shader_preprocess first. The C interface
// asks for both, and each one sets up GLSL's built-in names and reads the text whole: half of what an effect cost. The SPIR-V is the
// same, byte for byte (the lab's herramientas/efectos_pc, 2,263 effects of 44 games).
//
// Copyright (C) 2026 Spyros
// SPDX-License-Identifier: GPL-3.0-or-later

#include <shaderc/shaderc.h>

#include "GlslActive.h"

#include <glslang/Public/ResourceLimits.h>
#include <glslang/Public/ShaderLang.h>
#include <SPIRV/GlslangToSpv.h>

#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

struct shaderc_compiler
{
	int initialized;
};

struct shaderc_compile_options
{
	bool generate_debug_info = false;
	shaderc_source_language language = shaderc_source_language_glsl;
	shaderc_target_env target_env = shaderc_target_env_vulkan;
	uint32_t target_version = 0;
};

struct shaderc_compilation_result
{
	shaderc_compilation_status status = shaderc_compilation_status_null_result_object;
	std::vector<char> bytes;
	std::string messages;
	size_t warnings = 0;
	size_t errors = 0;
};

namespace
{
	std::mutex s_glslang_lock;
	int s_glslang_users = 0;

	bool StageFor(shaderc_shader_kind kind, EShLanguage* stage)
	{
		switch (kind)
		{
			case shaderc_vertex_shader: *stage = EShLangVertex; return true;
			case shaderc_fragment_shader: *stage = EShLangFragment; return true;
			case shaderc_compute_shader: *stage = EShLangCompute; return true;
			case shaderc_geometry_shader: *stage = EShLangGeometry; return true;
			case shaderc_tess_control_shader: *stage = EShLangTessControl; return true;
			case shaderc_tess_evaluation_shader: *stage = EShLangTessEvaluation; return true;
			default: return false;
		}
	}

	// A log's lines that glslang marks "WARNING:" (shaderc counts them the same way).
	size_t CountPrefixed(const std::string& log, const char* prefix)
	{
		size_t count = 0;
		const size_t length = std::strlen(prefix);
		for (size_t at = 0; at < log.size();)
		{
			if (log.compare(at, length, prefix) == 0)
				count++;
			const size_t end = log.find('\n', at);
			if (end == std::string::npos)
				break;
			at = end + 1;
		}
		return count;
	}

	void Append(std::string* messages, const char* log)
	{
		if (log && *log)
			messages->append(log);
	}
} // namespace

extern "C" {

shaderc_compiler_t shaderc_compiler_initialize(void)
{
	std::lock_guard<std::mutex> guard(s_glslang_lock);
	if (s_glslang_users == 0 && !glslang::InitializeProcess())
		return nullptr;
	s_glslang_users++;
	return new shaderc_compiler{1};
}

void shaderc_compiler_release(shaderc_compiler_t compiler)
{
	if (!compiler)
		return;
	delete compiler;
	std::lock_guard<std::mutex> guard(s_glslang_lock);
	if (--s_glslang_users == 0)
		glslang::FinalizeProcess();
}

shaderc_compile_options_t shaderc_compile_options_initialize(void)
{
	return new shaderc_compile_options();
}

void shaderc_compile_options_release(shaderc_compile_options_t options)
{
	delete options;
}

void shaderc_compile_options_set_source_language(shaderc_compile_options_t options, shaderc_source_language lang)
{
	if (options)
		options->language = lang;
}

void shaderc_compile_options_set_generate_debug_info(shaderc_compile_options_t options)
{
	if (options)
		options->generate_debug_info = true;
}

void shaderc_compile_options_set_optimization_level(shaderc_compile_options_t options, shaderc_optimization_level level)
{
	(void)options;
	(void)level;
}

void shaderc_compile_options_set_target_env(shaderc_compile_options_t options, shaderc_target_env target, uint32_t version)
{
	if (!options)
		return;
	options->target_env = target;
	options->target_version = version;
}

shaderc_compilation_result_t shaderc_compile_into_spv(const shaderc_compiler_t compiler, const char* source_text,
	size_t source_text_size, shaderc_shader_kind shader_kind, const char* input_file_name, const char* entry_point_name,
	const shaderc_compile_options_t additional_options)
{
	(void)input_file_name;
	shaderc_compilation_result* const result = new shaderc_compilation_result();
	if (!compiler)
		return result;

	EShLanguage stage;
	if (!StageFor(shader_kind, &stage))
	{
		result->status = shaderc_compilation_status_invalid_stage;
		result->messages = "ps4_shaderc: unsupported shader kind\n";
		result->errors = 1;
		return result;
	}
	if (additional_options && (additional_options->language != shaderc_source_language_glsl ||
								  additional_options->target_env != shaderc_target_env_vulkan))
	{
		result->status = shaderc_compilation_status_configuration_error;
		result->messages = "ps4_shaderc: only GLSL for Vulkan is built in\n";
		result->errors = 1;
		return result;
	}

	// 638 in the app: only the part of the text its #if leave in.
	const std::string source = ForjaGlslActive::Get(std::string_view(source_text, source_text_size));
	const char* const strings = source.c_str();
	constexpr EShMessages messages = static_cast<EShMessages>(EShMsgSpvRules | EShMsgVulkanRules);
	constexpr int default_version = 110; // shaderc's default version when the source names none

	glslang::TShader shader(stage);
	shader.setStrings(&strings, 1);
	shader.setEnvInput(glslang::EShSourceGlsl, stage, glslang::EShClientVulkan, default_version);
	shader.setEnvClient(glslang::EShClientVulkan, glslang::EShTargetVulkan_1_0);
	shader.setEnvTarget(glslang::EShTargetSpv, glslang::EShTargetSpv_1_0);
	if (entry_point_name && std::strcmp(entry_point_name, "main") != 0)
		shader.setEntryPoint(entry_point_name);

	if (!shader.parse(GetDefaultResources(), default_version, ENoProfile, false, false, messages))
	{
		Append(&result->messages, shader.getInfoLog());
		Append(&result->messages, shader.getInfoDebugLog());
		result->status = shaderc_compilation_status_compilation_error;
		result->errors = CountPrefixed(result->messages, "ERROR:");
		result->warnings = CountPrefixed(result->messages, "WARNING:");
		return result;
	}

	glslang::TProgram program; // goes before the shader, as glslang asks
	program.addShader(&shader);
	if (!program.link(messages))
	{
		Append(&result->messages, shader.getInfoLog());
		Append(&result->messages, program.getInfoLog());
		result->status = shaderc_compilation_status_compilation_error;
		result->errors = CountPrefixed(result->messages, "ERROR:");
		return result;
	}

	glslang::SpvOptions spv_options;
	spv_options.generateDebugInfo = additional_options && additional_options->generate_debug_info;
	spv_options.disableOptimizer = true;
	spv_options.validate = false;
	spv::SpvBuildLogger logger;
	std::vector<unsigned int> spirv;
	glslang::GlslangToSpv(*program.getIntermediate(stage), spirv, &logger, &spv_options);

	const size_t words = spirv.size();
	result->bytes.resize(words * sizeof(unsigned int));
	if (words != 0)
		std::memcpy(result->bytes.data(), spirv.data(), result->bytes.size());
	Append(&result->messages, shader.getInfoLog());
	Append(&result->messages, logger.getAllMessages().c_str());
	result->warnings = CountPrefixed(result->messages, "WARNING:");
	result->status = words != 0 ? shaderc_compilation_status_success : shaderc_compilation_status_internal_error;
	return result;
}

void shaderc_result_release(shaderc_compilation_result_t result)
{
	delete result;
}

size_t shaderc_result_get_length(const shaderc_compilation_result_t result)
{
	return result ? result->bytes.size() : 0;
}

size_t shaderc_result_get_num_warnings(const shaderc_compilation_result_t result)
{
	return result ? result->warnings : 0;
}

size_t shaderc_result_get_num_errors(const shaderc_compilation_result_t result)
{
	return result ? result->errors : 0;
}

shaderc_compilation_status shaderc_result_get_compilation_status(const shaderc_compilation_result_t result)
{
	return result ? result->status : shaderc_compilation_status_null_result_object;
}

const char* shaderc_result_get_bytes(const shaderc_compilation_result_t result)
{
	return result ? result->bytes.data() : nullptr;
}

const char* shaderc_result_get_error_message(const shaderc_compilation_result_t result)
{
	return result ? result->messages.c_str() : "";
}

} // extern "C"
