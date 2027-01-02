// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#include "GS/GSShaderCompileIndicator.h"
#include "GS/GS.h"
#include "GS/Renderers/Vulkan/GSDeviceVK.h"
#include "GS/Renderers/Vulkan/VKBuilders.h"
#include "GS/Renderers/Vulkan/VKShaderCache.h"
#include "GS/Renderers/Vulkan/ForjaSpirv.h" // 635 in the app
#include "GS/Renderers/Vulkan/VKOrbisTiming.h" // vk-285-38: [shaders]
#if defined(PCSX2_PS4_VM_BOOT)
#include "ps4/core/ThreadAffinityPS4.h"
#include <pthread.h>
#endif

#include "Config.h"
#include "ShaderCacheVersion.h"

#include "common/Assertions.h"
#include "common/Console.h"
#include "common/DynamicLibrary.h"
#include "common/Error.h"
#include "common/FileSystem.h"
#include "common/MD5Digest.h"
#include "common/Path.h"

#include "fmt/format.h"
#include "shaderc/shaderc.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <memory>
#include <thread>
#if defined(PCSX2_PS4)
#include <unistd.h> // 727 in the app
#endif

// TODO: store the driver version and stuff in the shader header

std::unique_ptr<VKShaderCache> g_vulkan_shader_cache;

static u32 s_next_bad_shader_id = 0;

namespace
{
#pragma pack(push, 4)
	struct VK_PIPELINE_CACHE_HEADER
	{
		u32 header_length;
		u32 header_version;
		u32 vendor_id;
		u32 device_id;
		u8 uuid[VK_UUID_SIZE];
	};

	struct CacheIndexEntry
	{
		u64 source_hash_low;
		u64 source_hash_high;
		u32 source_length;
		u32 shader_type;
		u32 file_offset;
		u32 blob_size;
	};
#pragma pack(pop)
} // namespace

static bool ValidatePipelineCacheHeader(const VK_PIPELINE_CACHE_HEADER& header)
{
	if (header.header_length < sizeof(VK_PIPELINE_CACHE_HEADER))
	{
		Console.Error("Pipeline cache failed validation: Invalid header length");
		return false;
	}

	if (header.header_version != VK_PIPELINE_CACHE_HEADER_VERSION_ONE)
	{
		Console.Error("Pipeline cache failed validation: Invalid header version");
		return false;
	}

	if (header.vendor_id != GSDeviceVK::GetInstance()->GetDeviceProperties().vendorID)
	{
		Console.Error("Pipeline cache failed validation: Incorrect vendor ID (file: 0x%X, device: 0x%X)",
			header.vendor_id, GSDeviceVK::GetInstance()->GetDeviceProperties().vendorID);
		return false;
	}

	if (header.device_id != GSDeviceVK::GetInstance()->GetDeviceProperties().deviceID)
	{
		Console.Error("Pipeline cache failed validation: Incorrect device ID (file: 0x%X, device: 0x%X)",
			header.device_id, GSDeviceVK::GetInstance()->GetDeviceProperties().deviceID);
		return false;
	}

	if (std::memcmp(header.uuid, GSDeviceVK::GetInstance()->GetDeviceProperties().pipelineCacheUUID, VK_UUID_SIZE) != 0)
	{
		Console.Error("Pipeline cache failed validation: Incorrect UUID");
		return false;
	}

	return true;
}

static void FillPipelineCacheHeader(VK_PIPELINE_CACHE_HEADER* header)
{
	header->header_length = sizeof(VK_PIPELINE_CACHE_HEADER);
	header->header_version = VK_PIPELINE_CACHE_HEADER_VERSION_ONE;
	header->vendor_id = GSDeviceVK::GetInstance()->GetDeviceProperties().vendorID;
	header->device_id = GSDeviceVK::GetInstance()->GetDeviceProperties().deviceID;
	std::memcpy(header->uuid, GSDeviceVK::GetInstance()->GetDeviceProperties().pipelineCacheUUID, VK_UUID_SIZE);
}

#define SHADERC_FUNCTIONS(X) \
	X(shaderc_compiler_initialize) \
	X(shaderc_compiler_release) \
	X(shaderc_compile_options_initialize) \
	X(shaderc_compile_options_release) \
	X(shaderc_compile_options_set_source_language) \
	X(shaderc_compile_options_set_generate_debug_info) \
	X(shaderc_compile_options_set_optimization_level) \
	X(shaderc_compile_options_set_target_env) \
	X(shaderc_compile_into_spv) \
	X(shaderc_result_release) \
	X(shaderc_result_get_length) \
	X(shaderc_result_get_num_warnings) \
	X(shaderc_result_get_bytes) \
	X(shaderc_result_get_error_message) \
	X(shaderc_result_get_compilation_status)

// TODO: NOT thread safe, yet.
namespace dyn_shaderc
{
	static bool Open();
	static void Close();

#if !defined(ORBIS_VULKAN) && !defined(PCSX2_PS4)
	static DynamicLibrary s_library;
#endif
	static shaderc_compiler_t s_compiler = nullptr;

#define ADD_FUNC(F) static decltype(&::F) F;
	SHADERC_FUNCTIONS(ADD_FUNC)
#undef ADD_FUNC

} // namespace dyn_shaderc

#if defined(ORBIS_VULKAN) || defined(PCSX2_PS4)
// (AI-assisted) Console builds link the glslang-backed shaderc adapter into the executable.
bool dyn_shaderc::Open()
{
	if (s_compiler)
		return true;

#define LOAD_FUNC(F) F = &::F;
	SHADERC_FUNCTIONS(LOAD_FUNC)
#undef LOAD_FUNC

#if defined(PCSX2_PS4)
	Console.WriteLn("PS4 shaderc: initializing compiler");
#endif
	s_compiler = shaderc_compiler_initialize();
#if defined(PCSX2_PS4)
	Console.WriteLn("PS4 shaderc: compiler initialization returned %s", s_compiler ? "valid" : "null");
#endif
	if (!s_compiler)
	{
		ERROR_LOG("shaderc_compiler_initialize() failed");
		Close();
		return false;
	}
	return true;
}

void dyn_shaderc::Close()
{
	if (s_compiler)
	{
		shaderc_compiler_release(s_compiler);
		s_compiler = nullptr;
	}

#define UNLOAD_FUNC(F) F = nullptr;
	SHADERC_FUNCTIONS(UNLOAD_FUNC)
#undef UNLOAD_FUNC
}
#else
bool dyn_shaderc::Open()
{
	if (s_library.IsOpen())
		return true;

	Error error;

#ifdef _WIN32
	const std::string libname = DynamicLibrary::GetVersionedFilename("shaderc_shared");
#else
	// Use versioned, bundle post-processing adds it..
	const std::string libname = DynamicLibrary::GetVersionedFilename("shaderc_shared", 1);
#endif
	if (!s_library.Open(libname.c_str(), &error))
	{
		ERROR_LOG("Failed to load shaderc: {}", error.GetDescription());
		return false;
	}

#define LOAD_FUNC(F) \
	if (!s_library.GetSymbol(#F, &F)) \
	{ \
		ERROR_LOG("Failed to find function {}", #F); \
		Close(); \
		return false; \
	}

	SHADERC_FUNCTIONS(LOAD_FUNC)
#undef LOAD_FUNC

	s_compiler = shaderc_compiler_initialize();
	if (!s_compiler)
	{
		ERROR_LOG("shaderc_compiler_initialize() failed");
		Close();
		return false;
	}

	std::atexit(&dyn_shaderc::Close);
	return true;
}

void dyn_shaderc::Close()
{
	if (s_compiler)
	{
		shaderc_compiler_release(s_compiler);
		s_compiler = nullptr;
	}

#define UNLOAD_FUNC(F) F = nullptr;
	SHADERC_FUNCTIONS(UNLOAD_FUNC)
#undef UNLOAD_FUNC

	s_library.Close();
}
#endif

#undef SHADERC_FUNCTIONS
#undef SHADERC_INIT_FUNCTIONS

static void DumpBadShader(std::string_view code, std::string_view errors)
{
	const std::string filename = Path::Combine(EmuFolders::Logs, fmt::format("pcsx2_bad_shader_{}.txt", ++s_next_bad_shader_id));
	auto fp = FileSystem::OpenManagedCFile(filename.c_str(), "wb");
	if (fp)
	{
		if (!code.empty())
			std::fwrite(code.data(), code.size(), 1, fp.get());
		std::fputs("\n\n**** ERRORS ****\n", fp.get());
		if (!errors.empty())
			std::fwrite(errors.data(), errors.size(), 1, fp.get());
	}
}

static const char* compilation_status_to_string(shaderc_compilation_status status)
{
	switch (status)
	{
#define CASE(x) case shaderc_compilation_status_##x: return #x
		CASE(success);
		CASE(invalid_stage);
		CASE(compilation_error);
		CASE(internal_error);
		CASE(null_result_object);
		CASE(invalid_assembly);
		CASE(validation_error);
		CASE(transformation_error);
		CASE(configuration_error);
#undef CASE
	}
	return "unknown_error";
}

std::optional<VKShaderCache::SPIRVCodeVector> VKShaderCache::CompileShaderToSPV(u32 stage, std::string_view source, bool debug)
{
	std::optional<VKShaderCache::SPIRVCodeVector> ret;
#if defined(PCSX2_PS4)
	Console.WriteLn("PS4 shaderc: opening compiler for stage=%u source=%zu bytes", stage, source.size());
#endif
	if (!dyn_shaderc::Open())
		return ret;
#if defined(PCSX2_PS4)
	Console.WriteLn("PS4 shaderc: compiler open; preparing options for stage=%u", stage);
#endif

	const GSShaderCompileIndicator::CompileTimer compile_timer;
	ORBIS_VKW(8); // vk-285-38: the [shaders] line's GLSL time (VKOrbisTiming.h)

	shaderc_compile_options_t options = dyn_shaderc::shaderc_compile_options_initialize();
#if defined(PCSX2_PS4)
	Console.WriteLn("PS4 shaderc: compile options returned %s", options ? "valid" : "null");
#endif
	pxAssertRel(options, "shaderc_compile_options_initialize() failed");

	dyn_shaderc::shaderc_compile_options_set_source_language(options, shaderc_source_language_glsl);
	dyn_shaderc::shaderc_compile_options_set_target_env(options, shaderc_target_env_vulkan, 0);
#ifdef SHADERC_PCSX2_CUSTOM
	dyn_shaderc::shaderc_compile_options_set_generate_debug_info(options, debug,
		debug && GSDeviceVK::GetInstance()->GetOptionalExtensions().vk_khr_shader_non_semantic_info);
#else
	if (debug)
		dyn_shaderc::shaderc_compile_options_set_generate_debug_info(options);
#endif
	dyn_shaderc::shaderc_compile_options_set_optimization_level(
		options, debug ? shaderc_optimization_level_zero : shaderc_optimization_level_performance);

#if defined(PCSX2_PS4)
	Console.WriteLn("PS4 shaderc: compiling stage=%u source=%zu bytes", stage, source.size());
#endif
	const shaderc_compilation_result_t result = dyn_shaderc::shaderc_compile_into_spv(
		dyn_shaderc::s_compiler, source.data(), source.length(), static_cast<shaderc_shader_kind>(stage), "source",
		"main", options);
#if defined(PCSX2_PS4)
	Console.WriteLn("PS4 shaderc: stage=%u compile call returned result=%s", stage, result ? "valid" : "null");
#endif

	shaderc_compilation_status status = shaderc_compilation_status_null_result_object;
	if (!result || (status = dyn_shaderc::shaderc_result_get_compilation_status(result)) != shaderc_compilation_status_success)
	{
		const std::string_view errors(result ? dyn_shaderc::shaderc_result_get_error_message(result)
		                                     : "null result object");
		ERROR_LOG("Failed to compile shader to SPIR-V: {}\n{}", compilation_status_to_string(status), errors);
		DumpBadShader(source, errors);
	}
	else
	{
		const size_t num_warnings = dyn_shaderc::shaderc_result_get_num_warnings(result);
		if (num_warnings > 0)
			WARNING_LOG("Shader compiled with warnings:\n{}", dyn_shaderc::shaderc_result_get_error_message(result));

		const size_t spirv_size = dyn_shaderc::shaderc_result_get_length(result);
		const char* bytes = dyn_shaderc::shaderc_result_get_bytes(result);
		pxAssert(spirv_size > 0 && ((spirv_size % sizeof(u32)) == 0));
		ret = VKShaderCache::SPIRVCodeVector(reinterpret_cast<const u32*>(bytes),
			reinterpret_cast<const u32*>(bytes + spirv_size));
	}

	dyn_shaderc::shaderc_result_release(result);
	dyn_shaderc::shaderc_compile_options_release(options);
	return ret;
}

VKShaderCache::VKShaderCache() = default;

VKShaderCache::~VKShaderCache()
{
	CloseShaderCache();
	FlushPipelineCache();
	ClosePipelineCache();
}

bool VKShaderCache::CacheIndexKey::operator==(const CacheIndexKey& key) const
{
	return (source_hash_low == key.source_hash_low && source_hash_high == key.source_hash_high &&
			source_length == key.source_length && shader_type == key.shader_type);
}

bool VKShaderCache::CacheIndexKey::operator!=(const CacheIndexKey& key) const
{
	return (source_hash_low != key.source_hash_low || source_hash_high != key.source_hash_high ||
			source_length != key.source_length || shader_type != key.shader_type);
}

void VKShaderCache::Create()
{
	pxAssert(!g_vulkan_shader_cache);
	g_vulkan_shader_cache.reset(new VKShaderCache());
	g_vulkan_shader_cache->Open();
}

void VKShaderCache::Destroy()
{
	g_vulkan_shader_cache.reset();
}

#if defined(PCSX2_PS4)
extern void ProbeLog(const char* format, ...);
// 639 in the app, "Efectos ya traducidos": where the effects' SPIR-V came from, for the log (GS thread).
static u32 s_forja_spv_packed = 0, s_forja_spv_stored = 0, s_forja_spv_translated = 0;
static u32 s_forja_spv_memory = 0; // 727 in the app: of the stored ones, the ones that came with another
static double s_forja_spv_disk_ms = 0.0, s_forja_spv_disk_worst = 0.0;

void ForjaSpirvCounts()
{
	ProbeLog("Translated effects (639 in the app): %u from the package, %u from the console's cache, %u translated here\n", s_forja_spv_packed,
		s_forja_spv_stored, s_forja_spv_translated);
	if (s_forja_spv_stored != 0)
		ProbeLog("Stored effects (727): %u were in a piece already read; %u readings of the disk in %.1f ms, the slowest %.1f ms\n", s_forja_spv_memory,
			s_forja_spv_stored - s_forja_spv_memory, s_forja_spv_disk_ms, s_forja_spv_disk_worst);
}

// 727 in the app, "Efectos guardados de un tirón". An effect that this console had translated before was read from the disk on its own when it was asked
// for, on the GS thread and with the picture stopped: 2 to 13 ms the mean on a PS4 Pro and 258 the worst (2027-01-01), nearly all of it the disk's head
// going there. A game's effects were added to the file together, so now the first one brings the piece that follows it, and the next ones are in it.
bool VKShaderCache::ForjaReadStored(u32 offset, void* to, size_t size, bool* from_disk)
{
	static constexpr size_t PIECE = 256 * 1024;
	*from_disk = false;
	if (offset < m_forja_piece_at || offset - m_forja_piece_at + static_cast<u64>(size) > m_forja_piece.size())
	{
		*from_disk = true;
		static const bool s_alone = access("/data/ForjaSX2/vm-efectos-del-disco", F_OK) == 0; // to compare: only the one asked for, as before
		m_forja_piece.resize(s_alone ? size : std::max(size, PIECE));
		m_forja_piece_at = offset;
		const size_t got = std::fseek(m_blob_file, offset, SEEK_SET) == 0 ? std::fread(m_forja_piece.data(), 1, m_forja_piece.size(), m_blob_file) : 0;
		m_forja_piece.resize(got); // the file's end, or nothing. What is added later isn't here: m_spv_memory_cache has it
		if (got < size)
			return false;
	}
	std::memcpy(to, m_forja_piece.data() + (offset - m_forja_piece_at), size);
	return true;
}
#endif

void VKShaderCache::Open()
{
	if (!GSConfig.DisableShaderCache)
	{
#if defined(PCSX2_PS4)
		const std::string pack = Path::Combine(EmuFolders::Resources, "efectos/traducidos.fjsp");
		if (m_forja_pack.Open(pack.c_str()))
			ProbeLog("Translated effects (639 in the app): %zu in the package (code %016llx)\n", m_forja_pack.Count(),
				static_cast<unsigned long long>(m_forja_pack.Code()));
		else
			ProbeLog("Translated effects (639 in the app): the package has none that can be read, each new effect is translated here\n");
#endif
		m_pipeline_cache_filename = GetPipelineCacheBaseFileName(GSConfig.UseDebugDevice);

		const std::string base_filename = GetShaderCacheBaseFileName(GSConfig.UseDebugDevice);
		const std::string index_filename = base_filename + ".idx";
		const std::string blob_filename = base_filename + ".bin";

		if (!ReadExistingShaderCache(index_filename, blob_filename))
			CreateNewShaderCache(index_filename, blob_filename);

		if (!ReadExistingPipelineCache())
			CreateNewPipelineCache();
	}
	else
	{
		CreateNewPipelineCache();
	}
}

VkPipelineCache VKShaderCache::GetPipelineCache(bool set_dirty /*= true*/)
{
	if (m_pipeline_cache == VK_NULL_HANDLE)
		return VK_NULL_HANDLE;

	m_pipeline_cache_dirty |= set_dirty;
	return m_pipeline_cache;
}

bool VKShaderCache::CreateNewShaderCache(const std::string& index_filename, const std::string& blob_filename)
{
	if (FileSystem::FileExists(index_filename.c_str()))
	{
		Console.Warning("Removing existing index file '%s'", index_filename.c_str());
		FileSystem::DeleteFilePath(index_filename.c_str());
	}
	if (FileSystem::FileExists(blob_filename.c_str()))
	{
		Console.Warning("Removing existing blob file '%s'", blob_filename.c_str());
		FileSystem::DeleteFilePath(blob_filename.c_str());
	}

	m_index_file = FileSystem::OpenCFile(index_filename.c_str(), "wb");
	if (!m_index_file)
	{
		Console.Error("Failed to open index file '%s' for writing", index_filename.c_str());
		return false;
	}

	const u32 file_version = SHADER_CACHE_VERSION;
	VK_PIPELINE_CACHE_HEADER header;
	FillPipelineCacheHeader(&header);

	if (std::fwrite(&file_version, sizeof(file_version), 1, m_index_file) != 1 ||
		std::fwrite(&header, sizeof(header), 1, m_index_file) != 1)
	{
		Console.Error("Failed to write header to index file '%s'", index_filename.c_str());
		std::fclose(m_index_file);
		m_index_file = nullptr;
		FileSystem::DeleteFilePath(index_filename.c_str());
		return false;
	}

	m_blob_file = FileSystem::OpenCFile(blob_filename.c_str(), "w+b");
	if (!m_blob_file)
	{
		Console.Error("Failed to open blob file '%s' for writing", blob_filename.c_str());
		std::fclose(m_index_file);
		m_index_file = nullptr;
		FileSystem::DeleteFilePath(index_filename.c_str());
		return false;
	}

	return true;
}

bool VKShaderCache::ReadExistingShaderCache(const std::string& index_filename, const std::string& blob_filename)
{
	m_index_file = FileSystem::OpenCFile(index_filename.c_str(), "r+b");
	if (!m_index_file)
	{
		// special case here: when there's a sharing violation (i.e. two instances running),
		// we don't want to blow away the cache. so just continue without a cache.
		if (errno == EACCES)
		{
			Console.WriteLn("Failed to open shader cache index with EACCES, are you running two instances?");
			return true;
		}

		return false;
	}

	u32 file_version = 0;
	if (std::fread(&file_version, sizeof(file_version), 1, m_index_file) != 1 || file_version != SHADER_CACHE_VERSION)
	{
		Console.Error("Bad file/data version in '%s'", index_filename.c_str());
		std::fclose(m_index_file);
		m_index_file = nullptr;
		return false;
	}

	VK_PIPELINE_CACHE_HEADER header;
	if (std::fread(&header, sizeof(header), 1, m_index_file) != 1 || !ValidatePipelineCacheHeader(header))
	{
		Console.Error("Mismatched pipeline cache header in '%s' (GPU/driver changed?)", index_filename.c_str());
		std::fclose(m_index_file);
		m_index_file = nullptr;
		return false;
	}

	m_blob_file = FileSystem::OpenCFile(blob_filename.c_str(), "a+b");
	if (!m_blob_file)
	{
		Console.Error("Blob file '%s' is missing", blob_filename.c_str());
		std::fclose(m_index_file);
		m_index_file = nullptr;
		return false;
	}

	std::fseek(m_blob_file, 0, SEEK_END);
	const u32 blob_file_size = static_cast<u32>(std::ftell(m_blob_file));
	u32 past_end = 0;

	for (;;)
	{
		CacheIndexEntry entry;
		// vk-285-115 (AI-assisted): blob_size counts SPIR-V words, file_offset bytes; compare bytes (in 64 bits), so an
		// entry past the end of a shortened blob file is noticed. 635 in the app: here too (the PS4's build had the check of
		// before, and an entry past the end later pointed at another shader's bytes), and only that entry is left out.
		if (std::fread(&entry, sizeof(entry), 1, m_index_file) != 1)
		{
			if (std::feof(m_index_file))
				break;

			Console.Error("Failed to read entry from '%s', corrupt file?", index_filename.c_str());
			m_index.clear();
			std::fclose(m_blob_file);
			m_blob_file = nullptr;
			std::fclose(m_index_file);
			m_index_file = nullptr;
			return false;
		}

		if (static_cast<u64>(entry.file_offset) + static_cast<u64>(entry.blob_size) * sizeof(SPIRVCodeType) > blob_file_size)
		{
			past_end++;
			continue;
		}

		// 635 in the app: the blob's checksum goes over the shader's type, and a shader's last entry is the good one.
		const CacheIndexKey key{entry.source_hash_low, entry.source_hash_high, entry.source_length, entry.shader_type & 0xffu};
		const CacheIndexData data{entry.file_offset, entry.blob_size, entry.shader_type >> 8};
		m_index.insert_or_assign(key, data);
	}

	// ensure we don't write before seeking
	// 635 in the app: at the end of the last whole entry. An index cut in the middle of one (the power went) left the new ones after that piece, out of
	// step: none of them could be read at the next start, and each start translated them and added them again. Now the first one goes over it.
	std::fseek(m_index_file, 0, SEEK_END);
	const long index_start = static_cast<long>(sizeof(file_version) + sizeof(header));
	const long cut = (std::ftell(m_index_file) - index_start) % static_cast<long>(sizeof(CacheIndexEntry));
	if (cut > 0)
	{
		Console.Warning("Checked effects (635 in the app): the last entry was cut, %ld bytes", cut);
		std::fseek(m_index_file, -cut, SEEK_END);
	}

	Console.WriteLn("Read %zu entries from '%s'", m_index.size(), index_filename.c_str());
#if defined(PCSX2_PS4)
	m_forja_piece.clear();
#endif
	if (past_end != 0)
		Console.Warning("Checked effects (635 in the app): %u entries past the end of the file, left out", past_end);
	return true;
}

void VKShaderCache::CloseShaderCache()
{
	m_spv_memory_cache.clear();
#if defined(PCSX2_PS4)
	if (s_forja_spv_packed + s_forja_spv_stored + s_forja_spv_translated != 0)
		ForjaSpirvCounts();
	m_forja_pack.Close();
	m_forja_piece = {};
#endif
	if (m_index_file)
	{
		std::fclose(m_index_file);
		m_index_file = nullptr;
	}
	if (m_blob_file)
	{
		std::fclose(m_blob_file);
		m_blob_file = nullptr;
	}
}

bool VKShaderCache::CreateNewPipelineCache()
{
	if (!m_pipeline_cache_filename.empty() && FileSystem::FileExists(m_pipeline_cache_filename.c_str()))
	{
		Console.Warning("Removing existing pipeline cache '%s'", m_pipeline_cache_filename.c_str());
		FileSystem::DeleteFilePath(m_pipeline_cache_filename.c_str());
	}

	const VkPipelineCacheCreateInfo ci{VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO, nullptr, 0, 0, nullptr};
	VkResult res = vkCreatePipelineCache(GSDeviceVK::GetInstance()->GetDevice(), &ci, nullptr, &m_pipeline_cache);
	if (res != VK_SUCCESS)
	{
		LOG_VULKAN_ERROR(res, "vkCreatePipelineCache() failed: ");
		return false;
	}

	m_pipeline_cache_dirty = true;
	return true;
}

bool VKShaderCache::ReadExistingPipelineCache()
{
	std::optional<std::vector<u8>> data = FileSystem::ReadBinaryFile(m_pipeline_cache_filename.c_str());
	if (!data.has_value())
		return false;

	if (data->size() < sizeof(VK_PIPELINE_CACHE_HEADER))
	{
		Console.Error("Pipeline cache at '%s' is too small", m_pipeline_cache_filename.c_str());
		return false;
	}

	VK_PIPELINE_CACHE_HEADER header;
	std::memcpy(&header, data->data(), sizeof(header));
	if (!ValidatePipelineCacheHeader(header))
		return false;

	const VkPipelineCacheCreateInfo ci{
		VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO, nullptr, 0, data->size(), data->data()};
	VkResult res = vkCreatePipelineCache(GSDeviceVK::GetInstance()->GetDevice(), &ci, nullptr, &m_pipeline_cache);
	if (res != VK_SUCCESS)
	{
		LOG_VULKAN_ERROR(res, "vkCreatePipelineCache() failed: ");
		return false;
	}

	return true;
}

bool VKShaderCache::FlushPipelineCache()
{
	if (m_pipeline_cache == VK_NULL_HANDLE || !m_pipeline_cache_dirty || m_pipeline_cache_filename.empty())
		return false;

	size_t data_size;
	VkResult res =
		vkGetPipelineCacheData(GSDeviceVK::GetInstance()->GetDevice(), m_pipeline_cache, &data_size, nullptr);
	if (res != VK_SUCCESS)
	{
		LOG_VULKAN_ERROR(res, "vkGetPipelineCacheData() failed: ");
		return false;
	}

	std::vector<u8> data(data_size);
	res = vkGetPipelineCacheData(GSDeviceVK::GetInstance()->GetDevice(), m_pipeline_cache, &data_size, data.data());
	if (res != VK_SUCCESS)
	{
		LOG_VULKAN_ERROR(res, "vkGetPipelineCacheData() (2) failed: ");
		return false;
	}

	data.resize(data_size);

	// Save disk writes if it hasn't changed, think of the poor SSDs.
	FILESYSTEM_STAT_DATA sd;
	if (!FileSystem::StatFile(m_pipeline_cache_filename.c_str(), &sd) || sd.Size != static_cast<s64>(data_size))
	{
		Console.WriteLn("Writing %zu bytes to '%s'", data_size, m_pipeline_cache_filename.c_str());
		if (!FileSystem::WriteBinaryFile(m_pipeline_cache_filename.c_str(), data.data(), data.size()))
		{
			Console.Error("Failed to write pipeline cache to '%s'", m_pipeline_cache_filename.c_str());
			return false;
		}
	}
	else
	{
		Console.WriteLn("Skipping updating pipeline cache '%s' due to no changes.", m_pipeline_cache_filename.c_str());
	}

	m_pipeline_cache_dirty = false;
	return true;
}

bool VKShaderCache::FlushPipelineCacheInBackground()
{
	// One write at a time; a cache that changes meanwhile is picked up by the next call.
	static std::atomic<bool> s_writing{false};
	if (m_pipeline_cache == VK_NULL_HANDLE || !m_pipeline_cache_dirty || m_pipeline_cache_filename.empty() ||
		s_writing.load(std::memory_order_acquire))
	{
		return false;
	}

	size_t data_size = 0;
	VkResult res = vkGetPipelineCacheData(GSDeviceVK::GetInstance()->GetDevice(), m_pipeline_cache, &data_size, nullptr);
	if (res != VK_SUCCESS || data_size == 0)
		return false;
	std::vector<u8> data(data_size);
	res = vkGetPipelineCacheData(GSDeviceVK::GetInstance()->GetDevice(), m_pipeline_cache, &data_size, data.data());
	if (res != VK_SUCCESS)
		return false;
	data.resize(data_size);
	m_pipeline_cache_dirty = false;

	s_writing.store(true, std::memory_order_release);
#if defined(PCSX2_PS4_VM_BOOT)
	// Forja SX2 (compilation 59): this writer, every 30 s of play when the cache changed (HostVM.cpp), was a std::thread with the
	// default stack. When the system couldn't give that thread, std::thread threw std::system_error on the GS thread and nothing
	// caught it: "uncaught exception std::__1::system_error" in crash.log, God of War II on 2026-10-19 (after the menu changed
	// patches, sharpness or loaded a state, which compile new effects) and Dragon Ball on 2026-10-18. Now a thread of 256 KB;
	// if it can't start either, the cache waits for the next flush.
	struct Job
	{
		std::vector<u8> data;
		std::string filename;
	};
	auto* job = new Job{std::move(data), m_pipeline_cache_filename};
	pthread_t thread{};
	pthread_attr_t attr;
	int result = pthread_attr_init(&attr);
	if (result == 0)
	{
		pthread_attr_setstacksize(&attr, 256 * 1024);
		pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
		result = pthread_create(&thread, &attr, [](void* argument) -> void* {
			const std::unique_ptr<Job> job(static_cast<Job*>(argument));
			PS4ThreadAffinity::PinCurrentThreadToHelpers("pipeline cache writer");
			const std::string temporary = job->filename + ".tmp";
			const bool ok = FileSystem::WriteBinaryFile(temporary.c_str(), job->data.data(), job->data.size()) &&
							FileSystem::RenamePath(temporary.c_str(), job->filename.c_str());
			Console.WriteLn("Forja SX2: pipeline cache %s in the background (%zu bytes)", ok ? "saved" : "NOT saved",
				job->data.size());
			s_writing.store(false, std::memory_order_release);
			return nullptr;
		}, job);
		pthread_attr_destroy(&attr);
	}
	if (result != 0)
	{
		delete job;
		s_writing.store(false, std::memory_order_release);
		m_pipeline_cache_dirty = true;
		Console.Error("Forja SX2: the pipeline cache writer could not start (error %d); kept for the next flush", result);
		return false;
	}
	return true;
#endif
	// A thread the system can't give throws std::system_error; then the cache is just written by the next flush.
	try
	{
		std::thread([data = std::move(data), filename = m_pipeline_cache_filename]() {
#if defined(PCSX2_PS4_VM_BOOT)
			PS4ThreadAffinity::PinCurrentThreadToHelpers("pipeline cache writer");
#endif
			const std::string temporary = filename + ".tmp";
			const bool ok = FileSystem::WriteBinaryFile(temporary.c_str(), data.data(), data.size()) &&
							FileSystem::RenamePath(temporary.c_str(), filename.c_str());
			Console.WriteLn("Forja SX2: pipeline cache %s in the background (%zu bytes)", ok ? "saved" : "NOT saved",
				data.size());
			s_writing.store(false, std::memory_order_release);
		}).detach();
	}
	catch (const std::exception& e)
	{
		s_writing.store(false, std::memory_order_release);
		m_pipeline_cache_dirty = true;
		Console.Error("Forja SX2: the pipeline cache writer could not start (%s); kept for the next flush", e.what());
		return false;
	}
	return true;
}

#if defined(PCSX2_PS4_VM_BOOT)
// 696 in the app, "Traductor listo": the first effect glslang translates in a session also pays for its tables of GLSL's built-in names,
// once: 195 ms against 0.6 for the next ones on the PC, 530 to 590 ms on a PS4 Slim (reports F-8341, F-885C and F-DF2C, 2026-12-31), on
// the GS thread and with the game stopped. With the effects that come translated (639) it was left for the first unknown one, in the
// middle of the game. A helper pays it while the game starts. glslang has its own lock for those tables: an effect that comes before
// they are ready waits for what's left, about what it paid before. 18 MB of heap, the same as with the first effect.
void ForjaWarmTranslator()
{
	static bool s_started = false; // GS thread only
	if (s_started)
		return;
	s_started = true;
	pthread_t thread{};
	pthread_attr_t attr;
	int result = pthread_attr_init(&attr);
	if (result == 0)
	{
		pthread_attr_setstacksize(&attr, 1024 * 1024);
		pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
		result = pthread_create(&thread, &attr, [](void*) -> void* {
			PS4ThreadAffinity::PinCurrentThreadToHelpers("effects translator");
			// The same version line as the effects': the tables are kept per version.
			static constexpr std::string_view source = "#version 460 core\nvoid main() { gl_Position = vec4(0.0); }\n";
			const auto started = std::chrono::steady_clock::now();
			bool ok = false;
			// This compiler is never released: the tables go with the last one.
			if (const shaderc_compiler_t compiler = ::shaderc_compiler_initialize())
			{
				const shaderc_compile_options_t options = ::shaderc_compile_options_initialize();
				const shaderc_compilation_result_t made = ::shaderc_compile_into_spv(
					compiler, source.data(), source.size(), shaderc_vertex_shader, "source", "main", options);
				ok = made && ::shaderc_result_get_compilation_status(made) == shaderc_compilation_status_success;
				::shaderc_result_release(made);
				::shaderc_compile_options_release(options);
			}
			Console.WriteLn("Forja SX2: effects translator (696) %s in %.0f ms, off the GS thread", ok ? "ready" : "NOT ready",
				std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count());
			return nullptr;
		}, nullptr);
		pthread_attr_destroy(&attr);
	}
	if (result != 0)
		Console.Error("Forja SX2: the effects translator's helper could not start (error %d); the first effect sets it up", result);
}
#endif

void VKShaderCache::ClosePipelineCache()
{
	if (m_pipeline_cache == VK_NULL_HANDLE)
		return;

	vkDestroyPipelineCache(GSDeviceVK::GetInstance()->GetDevice(), m_pipeline_cache, nullptr);
	m_pipeline_cache = VK_NULL_HANDLE;
}

std::string VKShaderCache::GetShaderCacheBaseFileName(bool debug)
{
	std::string base_filename = "vulkan_shaders";

	if (debug)
		base_filename += "_debug";

	return Path::Combine(EmuFolders::Cache, base_filename);
}

std::string VKShaderCache::GetPipelineCacheBaseFileName(bool debug)
{
	std::string base_filename = "vulkan_pipelines";

	if (debug)
		base_filename += "_debug";

	base_filename += ".bin";

	return Path::Combine(EmuFolders::Cache, base_filename);
}

void VKShaderCache::GetCacheKey(u32 type, std::string_view shader_code, CacheIndexKey& key)
{
	union HashParts
	{
		struct
		{
			u64 hash_low;
			u64 hash_high;
		};
		u8 hash[16];
	};
	HashParts h;

	MD5Digest digest;
	digest.Update(shader_code.data(), static_cast<u32>(shader_code.length()));
	digest.Final(h.hash);
	key.source_hash_low = h.hash_low;
	key.source_hash_high = h.hash_high;
	key.source_length = static_cast<u32>(shader_code.length());
	key.shader_type = type;
}

// 635 in the app, "Efectos revisados": a stored blob has to be whole and of the stage asked for (ForjaSpirv.h).
static bool ForjaBlobIsWhole(const std::vector<u32>& spv, u32 type, u32 checksum)
{
	if (checksum != 0)
		return !spv.empty() && ForjaSpirvSuma(spv.data(), spv.size()) == checksum;
	switch (type)
	{
		case shaderc_glsl_vertex_shader: return ForjaSpirvEntero(spv.data(), spv.size(), 0);   // ExecutionModel Vertex
		case shaderc_glsl_fragment_shader: return ForjaSpirvEntero(spv.data(), spv.size(), 4); // Fragment
		case shaderc_glsl_compute_shader: return ForjaSpirvEntero(spv.data(), spv.size(), 5);  // GLCompute
		default: return true;
	}
}

std::optional<VKShaderCache::SPIRVCodeVector> VKShaderCache::GetShaderSPV(u32 type, std::string_view shader_code)
{
	// (AI-assisted) A disabled cache has no index/blob files; compile directly instead of hashing and probing an empty map.
	if (GSConfig.DisableShaderCache)
		return CompileShaderToSPV(type, shader_code, GSConfig.UseDebugDevice);

	CacheIndexKey key{};
	GetCacheKey(type, shader_code, key);

	// (AI-assisted) Fast in-memory lookup prevents disk seek/read overhead during gameplay.
	// Needs proper testing across scene transitions.
	const auto mem_iter = m_spv_memory_cache.find(key);
	if (mem_iter != m_spv_memory_cache.end())
		return mem_iter->second;

#if defined(PCSX2_PS4)
	// 639 in the app: the package's goes before the console's own cache, which a power cut can damage. It isn't copied to that one: each game's
	// start finds it here again, and there is no writing to the disk in the middle of a game.
	if (SPIRVCodeVector packed; m_forja_pack.Find(key.source_hash_low, key.source_hash_high, key.source_length, type, packed))
	{
		s_forja_spv_packed++;
		m_spv_memory_cache.emplace(key, packed);
		return packed;
	}
#endif

	auto iter = m_index.find(key);
	if (iter == m_index.end())
		return CompileAndAddShaderSPV(key, shader_code);

	std::optional<SPIRVCodeVector> spv = SPIRVCodeVector(iter->second.blob_size);

#if defined(PCSX2_PS4)
	const auto began = std::chrono::steady_clock::now();
	bool from_disk; // 727 in the app
	if (!ForjaReadStored(iter->second.file_offset, spv->data(), spv->size() * sizeof(SPIRVCodeType), &from_disk))
#else
	if (std::fseek(m_blob_file, iter->second.file_offset, SEEK_SET) != 0 ||
		std::fread(spv->data(), sizeof(SPIRVCodeType), iter->second.blob_size, m_blob_file) != iter->second.blob_size)
#endif
	{
		Console.Error("Read blob from file failed, recompiling");
		return CompileAndAddShaderSPV(key, shader_code); // 635 in the app: kept, instead of failing at every start
	}
	else if (!ForjaBlobIsWhole(*spv, type, iter->second.checksum))
	{
		// Only this one is made again; its new entry goes after the bad one, and the last one counts.
		Console.Error("Checked effects (635 in the app): the stored effect of %u words at %u is damaged, making it again",
			iter->second.blob_size, iter->second.file_offset);
		return CompileAndAddShaderSPV(key, shader_code);
	}

	if (spv.has_value())
		m_spv_memory_cache.emplace(key, *spv);
#if defined(PCSX2_PS4)
	s_forja_spv_stored++;
	if (!from_disk)
		s_forja_spv_memory++;
	else
	{
		const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - began).count();
		s_forja_spv_disk_ms += ms;
		s_forja_spv_disk_worst = std::max(s_forja_spv_disk_worst, ms);
	}
#endif

	return spv;
}

VkShaderModule VKShaderCache::GetShaderModule(u32 type, std::string_view shader_code)
{
	std::optional<SPIRVCodeVector> spv = GetShaderSPV(type, shader_code);
	if (!spv.has_value())
		return VK_NULL_HANDLE;

	const VkShaderModuleCreateInfo ci{
		VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, nullptr, 0, spv->size() * sizeof(SPIRVCodeType), spv->data()};

	VkShaderModule mod;
	VkResult res = vkCreateShaderModule(GSDeviceVK::GetInstance()->GetDevice(), &ci, nullptr, &mod);
	if (res != VK_SUCCESS)
	{
		LOG_VULKAN_ERROR(res, "vkCreateShaderModule() failed: ");
		return VK_NULL_HANDLE;
	}

	return mod;
}

VkShaderModule VKShaderCache::GetVertexShader(std::string_view shader_code)
{
	return GetShaderModule(shaderc_glsl_vertex_shader, std::move(shader_code));
}

VkShaderModule VKShaderCache::GetFragmentShader(std::string_view shader_code)
{
	return GetShaderModule(shaderc_glsl_fragment_shader, std::move(shader_code));
}

VkShaderModule VKShaderCache::GetComputeShader(std::string_view shader_code)
{
	return GetShaderModule(shaderc_glsl_compute_shader, std::move(shader_code));
}

std::optional<VKShaderCache::SPIRVCodeVector> VKShaderCache::CompileAndAddShaderSPV(
	const CacheIndexKey& key, std::string_view shader_code)
{
	std::optional<SPIRVCodeVector> spv = CompileShaderToSPV(key.shader_type, shader_code, GSConfig.UseDebugDevice);
	if (!spv.has_value())
		return {};
#if defined(PCSX2_PS4)
	s_forja_spv_translated++; // 639 in the app
#endif

	if (!m_blob_file || std::fseek(m_blob_file, 0, SEEK_END) != 0)
		return spv;

	m_spv_memory_cache.emplace(key, *spv);

	CacheIndexData data;
	data.file_offset = static_cast<u32>(std::ftell(m_blob_file));
	data.blob_size = static_cast<u32>(spv->size());
	data.checksum = ForjaSpirvSuma(spv->data(), spv->size());

	CacheIndexEntry entry = {};
	entry.source_hash_low = key.source_hash_low;
	entry.source_hash_high = key.source_hash_high;
	entry.source_length = key.source_length;
	entry.shader_type = static_cast<u32>(key.shader_type) | (data.checksum << 8); // 635 in the app
	entry.blob_size = data.blob_size;
	entry.file_offset = data.file_offset;

	if (std::fwrite(spv->data(), sizeof(SPIRVCodeType), entry.blob_size, m_blob_file) != entry.blob_size ||
		std::fflush(m_blob_file) != 0 || std::fwrite(&entry, sizeof(entry), 1, m_index_file) != 1 ||
		std::fflush(m_index_file) != 0)
	{
		Console.Error("Failed to write shader blob to file");
		return spv;
	}

	m_index.insert_or_assign(key, data);
	return spv;
}
