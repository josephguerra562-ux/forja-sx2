// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#pragma once

#include "GS/Renderers/Common/GSDevice.h"
#include "GS/GSVector.h"
#include "GS/Renderers/Vulkan/GSTextureVK.h"
#include "GS/Renderers/Vulkan/VKLoader.h"
#include "GS/Renderers/Vulkan/VKStreamBuffer.h"
#include "GS/Renderers/Common/ForjaKeptDraw.h" // 579 in the app

#include "common/HashCombine.h"
#include "common/ReadbackSpinManager.h"

#include <array>
#include <atomic>
#include <condition_variable>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set> // Forja SX2 (compilation 138): m_forja_fx_used
#include <vector>

class VKSwapChain;

#if defined(PCSX2_PS4_VM_BOOT)
// Forja SX2 (compilation 116): the GS recorder, "Grabar dibujos en otro hilo" (ForjaVkRecorder.h, in GSDeviceVK.cpp).
namespace ForjaVkRec
{
	extern bool g_on;
	void Drain();
	// 383 in the app (test version), "Grabador completo" ([Forja] GSGrabadorCompleto, main.cpp): also what isn't a hardware draw goes through
	// the queue: the passes' beginnings and ends, the images' transitions and the utility draws. The GS thread made those itself, after waiting
	// for the queue to empty. Whoever else writes the command buffer still goes through GetCurrentCommandBuffer, which drains: asked again after
	// any of these (a handle kept from before doesn't wait for what they queue).
	extern std::atomic<bool> g_more;
	extern u32 g_direct; // DirectScope: not while somebody keeps the handle
	inline bool More() { return g_on && !g_direct && g_more.load(std::memory_order_relaxed); }
	struct DirectScope
	{
		DirectScope() { g_direct++; }
		~DirectScope() { g_direct--; }
	};
	void QueueImageBarrier(VkCommandBuffer cmd, VkPipelineStageFlags src_stages, VkPipelineStageFlags dst_stages, const VkImageMemoryBarrier& barrier);
	// 616 in the app, "Copias a la cola": the images' copies, clears and uploads into the draws' command buffer go through the queue too, with
	// "Grabador completo". vm-gs-copias-cola-no: the GS thread waits for the queue to empty and makes them itself, as before.
	extern std::atomic<bool> g_copies;
	inline bool Copies() { return More() && g_copies.load(std::memory_order_relaxed); }
	void QueueCopyImage(VkCommandBuffer cmd, VkImage src, VkImageLayout src_layout, VkImage dst, VkImageLayout dst_layout, const VkImageCopy& region);
	void QueueUploadImage(VkCommandBuffer cmd, VkBuffer src, VkImage dst, VkImageLayout dst_layout, const VkBufferImageCopy& region);
	void QueueClearImage(VkCommandBuffer cmd, VkImage image, VkImageLayout layout, const VkClearValue& value, const VkImageSubresourceRange& range);
	void FrameBoundary();
	void Shutdown();
	void DeviceCreated();
} // namespace ForjaVkRec
#endif

class GSDeviceVK final : public GSDevice
{
public:
	enum : u32
	{
		// Forja SX2 (232 in the app): room for 5; m_num_command_buffers says how many go round (3, as PCSX2, or 5 while frames are
		// generated: GSDeviceVK.cpp, ForjaMoreCommandBuffers).
		NUM_COMMAND_BUFFERS = 5,
	};

	struct OptionalExtensions
	{
		bool vk_ext_provoking_vertex : 1;
		bool vk_ext_memory_budget : 1;
		bool vk_ext_calibrated_timestamps : 1;
		bool vk_ext_rasterization_order_attachment_access : 1;
		bool vk_ext_full_screen_exclusive : 1;
		bool vk_ext_line_rasterization : 1;
		bool vk_swapchain_maintenance1 : 1;
		bool vk_swapchain_maintenance1_is_khr : 1;
		bool vk_khr_driver_properties : 1;
		bool vk_khr_shader_non_semantic_info : 1;
		bool vk_ext_attachment_feedback_loop_layout : 1;
		bool vk_ext_fragment_shader_interlock : 1;
	};

	// Global state accessors
	__fi VkInstance GetVulkanInstance() const { return m_instance; }
	__fi VkPhysicalDevice GetPhysicalDevice() const { return m_physical_device; }
	__fi VkDevice GetDevice() const { return m_device; }
	__fi VmaAllocator GetAllocator() const { return m_allocator; }
	__fi u32 GetGraphicsQueueFamilyIndex() const { return m_graphics_queue_family_index; }
	__fi bool ForjaIsRadv() const { return m_device_driver_properties.driverID == VK_DRIVER_ID_MESA_RADV; } // 617 in the app
	__fi u32 GetPresentQueueFamilyIndex() const { return m_present_queue_family_index; }
	__fi const VkPhysicalDeviceProperties& GetDeviceProperties() const { return m_device_properties; }
	__fi const OptionalExtensions& GetOptionalExtensions() const { return m_optional_extensions; }

	// The interaction between raster order attachment access and fbfetch is unclear.
	__fi bool UseFeedbackLoopLayout() const
	{
		return m_optional_extensions.vk_ext_attachment_feedback_loop_layout &&
		       !m_optional_extensions.vk_ext_rasterization_order_attachment_access;
	}

	// Helpers for getting constants
	__fi u32 GetBufferCopyOffsetAlignment() const
	{
		return static_cast<u32>(m_device_properties.limits.optimalBufferCopyOffsetAlignment);
	}
	__fi u32 GetBufferCopyRowPitchAlignment() const
	{
		return static_cast<u32>(m_device_properties.limits.optimalBufferCopyRowPitchAlignment);
	}

	/// Returns true if running on an NVIDIA GPU.
	__fi bool IsDeviceNVIDIA() const { return (m_device_properties.vendorID == 0x10DE); }

	/// Returns true if running on an AMD GPU.
	__fi bool IsDeviceAMD() const { return (m_device_properties.vendorID == 0x1002); }

	// Creates a simple render pass.
	VkRenderPass GetRenderPass(VkFormat color_format, VkFormat depth_format,
		VkAttachmentLoadOp color_load_op = VK_ATTACHMENT_LOAD_OP_LOAD,
		VkAttachmentStoreOp color_store_op = VK_ATTACHMENT_STORE_OP_STORE,
		VkAttachmentLoadOp depth_load_op = VK_ATTACHMENT_LOAD_OP_LOAD,
		VkAttachmentStoreOp depth_store_op = VK_ATTACHMENT_STORE_OP_STORE,
		VkAttachmentLoadOp stencil_load_op = VK_ATTACHMENT_LOAD_OP_DONT_CARE,
		VkAttachmentStoreOp stencil_store_op = VK_ATTACHMENT_STORE_OP_DONT_CARE, bool color_feedback_loop = false,
		bool depth_sampling = false);

	// Gets a non-clearing version of the specified render pass. Slow, don't call in hot path.
	VkRenderPass GetRenderPassForRestarting(VkRenderPass pass);

	// These command buffers are allocated per-frame. They are valid until the command buffer
	// is submitted, after that you should call these functions again.
	__fi VkCommandBuffer GetCurrentCommandBuffer() const
	{
#if defined(PCSX2_PS4_VM_BOOT)
		// Forja SX2 (compilation 116): while the GS recorder makes the draws' commands on its thread (ForjaVkRecorder.h),
		// whoever writes the command buffer directly waits for its queue to empty first.
		if (ForjaVkRec::g_on)
			ForjaVkRec::Drain();
#endif
		return m_current_command_buffer;
	}
	__fi VkCommandBuffer ForjaCommandBufferNoWait() const { return m_current_command_buffer; } // 383: only for what goes to the queue
	__fi VKStreamBuffer& GetTextureUploadBuffer() { return m_texture_stream_buffer; }
	VkCommandBuffer GetCurrentInitCommandBuffer();

	/// Allocates a descriptor set from the pool reserved for the current frame.
	VkDescriptorSet AllocatePersistentDescriptorSet(VkDescriptorSetLayout set_layout);

	/// Frees a descriptor set allocated from the global pool.
	void FreePersistentDescriptorSet(VkDescriptorSet set);

	// Gets the fence that will be signaled when the currently executing command buffer is
	// queued and executed. Do not wait for this fence before the buffer is executed.
	__fi VkFence GetCurrentCommandBufferFence() const { return m_frame_resources[m_current_frame].fence; }

	// Fence "counters" are used to track which commands have been completed by the GPU.
	// If the last completed fence counter is greater or equal to N, it means that the work
	// associated counter N has been completed by the GPU. The value of N to associate with
	// commands can be retreived by calling GetCurrentFenceCounter().
	u64 GetCompletedFenceCounter() const { return m_completed_fence_counter; }

	// Gets the fence that will be signaled when the currently executing command buffer is
	// queued and executed. Do not wait for this fence before the buffer is executed.
	u64 GetCurrentFenceCounter() const { return m_frame_resources[m_current_frame].fence_counter; }

	// Schedule a vulkan resource for destruction later on. This will occur when the command buffer
	// is next re-used, and the GPU has finished working with the specified resource.
	void DeferBufferDestruction(VkBuffer object, VmaAllocation allocation);
	void DeferFramebufferDestruction(VkFramebuffer object);
	void DeferImageDestruction(VkImage object, VmaAllocation allocation);
	void DeferImageViewDestruction(VkImageView object);

	// Wait for a fence to be completed.
	// Also invokes callbacks for completion.
	void WaitForFenceCounter(u64 fence_counter);

	void WaitForGPUIdle();

private:
	// Helper method to create a Vulkan instance.
	static VkInstance CreateVulkanInstance(const WindowInfo& wi, OptionalExtensions* oe, bool enable_debug_utils,
		bool enable_validation_layer);

	// Enable/disable debug message runtime.
	bool EnableDebugUtils();
	void DisableDebugUtils();

	void SubmitCommandBuffer(VKSwapChain* present_swap_chain);
	void MoveToNextCommandBuffer();

	enum class WaitType
	{
		None,
		Sleep,
		Spin,
	};

	static WaitType GetWaitType(bool wait, bool spin);
	void ExecuteCommandBuffer(WaitType wait_for_completion);

	// Allocates a temporary CPU staging buffer, fires the callback with it to populate, then copies to a GPU buffer.
	bool AllocatePreinitializedGPUBuffer(u32 size, VkBuffer* gpu_buffer, VmaAllocation* gpu_allocation,
		VkBufferUsageFlags gpu_usage, const std::function<void(void*)>& fill_callback);
	
	// Helper function for uploading indices.
	void UploadIndices(VKStreamBuffer& buffer, const void* index, size_t count);

	union RenderPassCacheKey
	{
		struct
		{
			u32 color_format : 8;
			u32 depth_format : 8;
			u32 color_load_op : 2;
			u32 color_store_op : 1;
			u32 depth_load_op : 2;
			u32 depth_store_op : 1;
			u32 stencil_load_op : 2;
			u32 stencil_store_op : 1;
			u32 color_feedback_loop : 1;
			u32 depth_sampling : 1;
		};

		u32 key;
	};

	using ExtensionList = std::vector<const char*>;
	static bool SelectInstanceExtensions(ExtensionList* extension_list, const WindowInfo& wi, OptionalExtensions* oe,
		bool enable_debug_utils);
	bool SelectDeviceExtensions(ExtensionList* extension_list, bool enable_surface);
	bool SelectDeviceFeatures();
	bool CreateDevice(VkSurfaceKHR surface, bool enable_validation_layer);
	bool ProcessDeviceExtensions();

	bool CreateAllocator();
	bool CreateCommandBuffers();
	bool CreateGlobalDescriptorPool();

	VkRenderPass CreateCachedRenderPass(RenderPassCacheKey key);

	void CommandBufferCompleted(u32 index);
	void ActivateCommandBuffer(u32 index);
	void ScanForCommandBufferCompletion();
	void WaitForCommandBufferCompletion(u32 index);

	bool InitSpinResources();
	void DestroySpinResources();
	void WaitForSpinCompletion(u32 index);
	void SpinCommandCompleted(u32 index);
	void SubmitSpinCommand(u32 index, u32 cycles);
	void CalibrateSpinTimestamp();
	u64 GetCPUTimestamp();

	// For pipeline statistics
	enum class QueryState
	{
		None,
		Querying,
		Ready,
	};

	struct FrameResources
	{
		// [0] - Init (upload) command buffer, [1] - draw command buffer
		VkCommandPool command_pool = VK_NULL_HANDLE;
		VkCommandPool init_command_pool = VK_NULL_HANDLE; // 615 in the app: [0]'s own (a pool is one thread's at a time)
		std::array<VkCommandBuffer, 2> command_buffers{VK_NULL_HANDLE, VK_NULL_HANDLE};
		VkFence fence = VK_NULL_HANDLE;
		u64 fence_counter = 0;
		s32 spin_id = -1;
		u32 submit_timestamp = 0;
		bool init_buffer_used = false;
		bool needs_fence_wait = false;
		bool timestamp_written = false;
		QueryState pipeline_statistics_query = QueryState::None;

		std::vector<std::function<void()>> cleanup_resources;
	};

	struct SpinResources
	{
		VkCommandPool command_pool = VK_NULL_HANDLE;
		VkCommandBuffer command_buffer = VK_NULL_HANDLE;
		VkSemaphore semaphore = VK_NULL_HANDLE;
		VkFence fence = VK_NULL_HANDLE;
		u32 cycles = 0;
		bool in_progress = false;
	};

	VkInstance m_instance = VK_NULL_HANDLE;
	VkPhysicalDevice m_physical_device = VK_NULL_HANDLE;
	VkDevice m_device = VK_NULL_HANDLE;
	VmaAllocator m_allocator = VK_NULL_HANDLE;

	VkCommandBuffer m_current_command_buffer = VK_NULL_HANDLE;

	VkDescriptorPool m_global_descriptor_pool = VK_NULL_HANDLE;

	VkQueue m_graphics_queue = VK_NULL_HANDLE;
	VkQueue m_present_queue = VK_NULL_HANDLE;
	u32 m_graphics_queue_family_index = 0;
	u32 m_present_queue_family_index = 0;

	ReadbackSpinManager m_spin_manager;
	VkQueue m_spin_queue = VK_NULL_HANDLE;
	VkDescriptorSetLayout m_spin_descriptor_set_layout = VK_NULL_HANDLE;
	VkPipelineLayout m_spin_pipeline_layout = VK_NULL_HANDLE;
	VkPipeline m_spin_pipeline = VK_NULL_HANDLE;
	VkBuffer m_spin_buffer = VK_NULL_HANDLE;
	VmaAllocation m_spin_buffer_allocation = VK_NULL_HANDLE;
	VkDescriptorSet m_spin_descriptor_set = VK_NULL_HANDLE;
	std::array<SpinResources, NUM_COMMAND_BUFFERS> m_spin_resources;
#ifdef _WIN32
	double m_queryperfcounter_to_ns = 0;
#endif
	double m_spin_timestamp_scale = 0;
	double m_spin_timestamp_offset = 0;
	u32 m_spin_queue_family_index = 0;
	u32 m_command_buffer_render_passes = 0;
	u32 m_spin_timer = 0;
	bool m_spinning_supported = false;
	bool m_spin_queue_is_graphics_queue = false;
	bool m_spin_buffer_initialized = false;

	VkQueryPool m_timestamp_query_pool = VK_NULL_HANDLE;
	float m_accumulated_gpu_time = 0.0f;
	bool m_gpu_timing_enabled = false;
	bool m_gpu_timing_supported = false;
	bool m_wants_new_timestamp_calibration = false;
	VkTimeDomainEXT m_calibrated_timestamp_type = VK_TIME_DOMAIN_DEVICE_EXT;

	VkQueryPool m_pipeline_statistics_query_pool = VK_NULL_HANDLE;
	GPUPipelineStatistics m_accumulated_gpu_pipeline_statistics{};
	bool m_gpu_pipeline_statistics_enabled = false;
	bool m_gpu_pipeline_statistics_supported = false;

	std::array<FrameResources, NUM_COMMAND_BUFFERS> m_frame_resources;
	u64 m_next_fence_counter = 1;
	u64 m_completed_fence_counter = 0;
	u32 m_current_frame = 0;
	u32 m_num_command_buffers = 3; // 232 in the app: the command buffers in the round (NUM_COMMAND_BUFFERS at most); only ever goes up
#if defined(PCSX2_PS4)
	// (AI-assisted) A presented frame's VideoOut flip, submitted once its command buffer completes.
	// GS thread only. Disabled by /data/ForjaSX2/vm-sync-flip.
	u64 m_ps4_flip_fence_counter = 0;
	u32 m_ps4_flip_index = 0;
	u32 m_ps4_flip_polls = 0;
	bool m_ps4_async_flip = true;
	bool m_ps4_defer_next_flip = false;
	bool m_ps4_flip_deferred = false;
	// Forja SX2: GPU-side flip, queued behind the frame's GPU work (VulkanVideoOut::PresentFromGpu, as DolphinPS4 presents).
	// The default; /data/ForjaSX2/vm-cpu-flip (or vm-sync-flip) keeps the CPU flip above. GS thread only.
	bool m_ps4_gpu_flip = true;
	bool m_ps4_gpu_flip_next = false;
	bool m_ps4_flip_thread_only = false; // 377: the hang guard was found: no GPU-side flips this session, only the flip thread's (or the CPU flip)
	bool m_ps4_gpu_flip_guard = false; // flip-gpu-en-prueba written, until 300 GPU flips got through
	u32 m_ps4_gpu_flips_ok = 0;
#endif

	bool m_last_submit_failed = false;
	// vk-285-113 (AI-assisted): draws recorded into the current command buffer (PS5 port: RenderHW submits early past a budget, the
	// driver's 2 MiB submission stream holds ~8-10k draws). Reset when a command buffer becomes current.
	u32 m_orbis_submit_draws = 0;

	std::map<u32, VkRenderPass> m_render_pass_cache;

	VkDebugUtilsMessengerEXT m_debug_messenger_callback = VK_NULL_HANDLE;

	VkPhysicalDeviceFeatures m_device_features = {};
	VkPhysicalDeviceProperties m_device_properties = {};
	VkPhysicalDeviceDriverPropertiesKHR m_device_driver_properties = {};
	OptionalExtensions m_optional_extensions = {};

	u32 m_max_framebuffer_width = 0;
	u32 m_max_framebuffer_height = 0;
public:
	enum FeedbackLoopFlag : u8
	{
		FeedbackLoopFlag_None = 0,
		FeedbackLoopFlag_ReadAndWriteRT = 1,
		FeedbackLoopFlag_ReadDepth = 2,
		FeedbackLoopFlag_ReadAndWriteDepth = 4,
	};

	enum class ResourceType
	{
		SRV, // Shader resource view (read only)
		UAV, // Unordered access (read/write)
	};

	static constexpr GSTextureVK::Layout GetResourceLayout(ResourceType type)
	{
		switch (type)
		{
			default:
				pxFailRel("Impossible.");
			case ResourceType::SRV:
				return GSTextureVK::Layout::ShaderReadOnly;
			case ResourceType::UAV:
				return GSTextureVK::Layout::ReadWriteImage;
		}
	}

	struct alignas(8) PipelineSelector
	{
		GSHWDrawConfig::PSSelector ps;

		union
		{
			struct
			{
				u32 topology : 2;
				u32 rt : 1;
				u32 ds : 1;
				u32 line_width : 1;
				u32 feedback_loop_flags : 3;
			};

			u32 key;
		};

		GSHWDrawConfig::BlendState bs;
		GSHWDrawConfig::VSSelector vs;
		GSHWDrawConfig::DepthStencilSelector dss;
		GSHWDrawConfig::ColorMaskSelector cms;
		u8 pad;
		u32 pad2;

		GSHWDrawConfig::PSSelector ps2; // 579 in the app: the second pass's (ps.funde), else zeros. Last: the effects' lists on disk keep the 32 bytes before

		__fi bool operator==(const PipelineSelector& p) const { return BitEqual(*this, p); }
		__fi bool operator!=(const PipelineSelector& p) const { return !BitEqual(*this, p); }

		__fi PipelineSelector() { std::memset(this, 0, sizeof(*this)); }

		__fi bool IsRTFeedbackLoop() const { return ((feedback_loop_flags & FeedbackLoopFlag_ReadAndWriteRT) != 0); }
		__fi bool IsDepthFeedbackLoop() const { return ((feedback_loop_flags & FeedbackLoopFlag_ReadAndWriteDepth) != 0); }
		__fi bool IsTestingAndSamplingDepth() const { return ((feedback_loop_flags & (FeedbackLoopFlag_ReadDepth | FeedbackLoopFlag_ReadAndWriteDepth)) != 0); }
	};
	static_assert(sizeof(PipelineSelector) == 48, "Pipeline selector is 48 bytes");
	static_assert(offsetof(PipelineSelector, ps2) == 32, "The second pass's selector goes after the 32 bytes of the lists on disk");

	struct PipelineSelectorHash
	{
		std::size_t operator()(const PipelineSelector& e) const noexcept
		{
			std::size_t hash = 0;
			HashCombine(hash, e.vs.key, e.ps.key_hi, e.ps.key_lo, e.dss.key, e.cms.key, e.bs.key, e.key);
			if (e.ps.funde != 0)
				HashCombine(hash, e.ps2.key_hi, e.ps2.key_lo);
			return hash;
		}
	};

	enum : u32
	{
		NUM_TFX_DYNAMIC_OFFSETS = 2,
		NUM_UTILITY_SAMPLERS = 1,
		CONVERT_PUSH_CONSTANTS_SIZE = 96,

		NUM_CAS_PIPELINES = 2,
	};
	enum TFX_DESCRIPTOR_SET : u32
	{
		TFX_DESCRIPTOR_SET_UBO,
		TFX_DESCRIPTOR_SET_TEXTURES,

		NUM_TFX_DESCRIPTOR_SETS,
	};
	enum TFX_TEXTURES : u32
	{
		TFX_TEXTURE_TEXTURE = 0,
		TFX_TEXTURE_PALETTE,
		TFX_TEXTURE_RT,
		TFX_TEXTURE_PRIMID,
		TFX_TEXTURE_DEPTH,
		TFX_TEXTURE_RT_ROV,
		TFX_TEXTURE_DEPTH_ROV,
		TFX_TEXTURE_TEXTURE2, // 183 in the app, "A/B en un dibujo": slot B's texture
		TFX_TEXTURE_PALETTE2, // and its palette

		NUM_TFX_TEXTURES
	};

private:
	std::unique_ptr<VKSwapChain> m_swap_chain;
	bool m_resize_requested = false;
	bool m_is_presenting = false;

	VkDescriptorSetLayout m_utility_ds_layout = VK_NULL_HANDLE;
	VkPipelineLayout m_utility_pipeline_layout = VK_NULL_HANDLE;

	VkDescriptorSetLayout m_tfx_ubo_ds_layout = VK_NULL_HANDLE;
	VkDescriptorSetLayout m_tfx_texture_ds_layout = VK_NULL_HANDLE;
	VkPipelineLayout m_tfx_pipeline_layout = VK_NULL_HANDLE;

	VKStreamBuffer m_vertex_stream_buffer;
	VKStreamBuffer m_index_stream_buffer;
	VKStreamBuffer m_expand_index_stream_buffer;
	VKStreamBuffer m_vertex_uniform_stream_buffer;
	VKStreamBuffer m_fragment_uniform_stream_buffer;
	VKStreamBuffer m_texture_stream_buffer;
	VkBuffer m_expand_index_buffer = VK_NULL_HANDLE;
	VmaAllocation m_expand_index_buffer_allocation = VK_NULL_HANDLE;

	VkSampler m_point_sampler = VK_NULL_HANDLE;
	VkSampler m_linear_sampler = VK_NULL_HANDLE;

	std::unordered_map<u32, VkSampler> m_samplers;

	std::vector<VkPipeline> m_convert;
	std::array<VkPipeline, static_cast<int>(PresentShader::Count)> m_present{};
	std::array<VkPipeline, 2> m_merge{};
	std::array<VkPipeline, NUM_INTERLACE_SHADERS> m_interlace{};
	VkPipeline m_colclip_setup_pipelines[2][2] = {}; // [depth][feedback_loop]
	VkPipeline m_colclip_finish_pipelines[2][2] = {}; // [depth][feedback_loop]
	VkRenderPass m_primid_image_setup_render_passes[2][2] = {}; // [depth][clear]
	VkPipeline m_primid_image_setup_pipelines[2][4] = {}; // [depth][datm]
	VkPipeline m_fxaa_pipeline = {};
	VkPipeline m_shadeboost_pipeline = {};

	VkPipeline GetConvertPipeline(ShaderConvertSelector shader) const
	{
		return m_convert[shader.Index()];
	}

	VkPipeline GetConvertPipeline(ShaderConvert shader) const
	{
		return m_convert[ShaderConvertSelector(shader).Index()];
	}

	std::unordered_map<u32, VkShaderModule> m_tfx_vertex_shaders;
	std::unordered_map<GSHWDrawConfig::PSSelector, VkShaderModule, GSHWDrawConfig::PSSelectorHash>
		m_tfx_fragment_shaders;
	std::map<std::array<u64, 4>, VkShaderModule> m_forja_funde_shaders; // 579 in the app: by both passes' selectors
	std::unordered_map<PipelineSelector, VkPipeline, PipelineSelectorHash> m_tfx_pipelines;
#if defined(ORBIS_VULKAN) || defined(PCSX2_PS4) // Forja SX2 (compilation 138): on the PS4 too
	// vk-285-90: GetTFXPipeline's direct-mapped cache in front of m_tfx_pipelines (was the last lookup alone).
	struct OrbisPipeSlot
	{
		PipelineSelector sel;
		VkPipeline pipeline = VK_NULL_HANDLE;
	};
	std::array<OrbisPipeSlot, 64> m_orbis_pipe_cache{};
#endif

	VkRenderPass m_utility_color_render_pass_load = VK_NULL_HANDLE;
	VkRenderPass m_utility_color_render_pass_clear = VK_NULL_HANDLE;
	VkRenderPass m_utility_color_render_pass_discard = VK_NULL_HANDLE;
	VkRenderPass m_utility_depth_render_pass_load = VK_NULL_HANDLE;
	VkRenderPass m_utility_depth_render_pass_clear = VK_NULL_HANDLE;
	VkRenderPass m_utility_depth_render_pass_discard = VK_NULL_HANDLE;
	VkRenderPass m_date_setup_render_pass = VK_NULL_HANDLE;
	VkRenderPass m_swap_chain_render_pass = VK_NULL_HANDLE;

	VkRenderPass m_tfx_render_pass[2][2][2][3][2][2][3][3] = {}; // [rt][ds][colclip][date][fbl][dsp][rt_op][ds_op]

	VkDescriptorSetLayout m_cas_ds_layout = VK_NULL_HANDLE;
	VkPipelineLayout m_cas_pipeline_layout = VK_NULL_HANDLE;
	std::array<VkPipeline, NUM_CAS_PIPELINES> m_cas_pipelines = {};
	VkPipeline m_imgui_pipeline = VK_NULL_HANDLE;

	GSHWDrawConfig::VSConstantBuffer m_vs_cb_cache;
	GSHWDrawConfig::PSConstantBuffer m_ps_cb_cache;
	GSHWDrawConfig::VSPushConstants m_vs_pc_cache;

	std::string m_tfx_source;

	GSTexture* CreateSurface(GSTexture::Usage usage, int width, int height, int levels, GSTexture::Format format) override;

	void DoMerge(GSTexture* sTex[3], GSVector4* sRect, GSTexture* dTex, GSVector4* dRect, const GSRegPMODE& PMODE,
		const GSRegEXTBUF& EXTBUF, u32 c, const Filter filter) final;
	void DoInterlace(GSTexture* sTex, const GSVector4& sRect, GSTexture* dTex, const GSVector4& dRect,
		ShaderInterlace shader, Filter filter, const InterlaceConstantBuffer& cb) final;
	void DoShadeBoost(GSTexture* sTex, GSTexture* dTex, const float params[4]) final;
	void DoFXAA(GSTexture* sTex, GSTexture* dTex) final;

	bool DoCAS(
		GSTexture* sTex, GSTexture* dTex, bool sharpen_only, const std::array<u32, NUM_CAS_CONSTANTS>& constants) final;

	VkSampler GetSampler(GSHWDrawConfig::SamplerSelector ss);
	void ClearSamplerCache() final;

	VkShaderModule GetTFXVertexShader(GSHWDrawConfig::VSSelector sel, u32 funde = 0);
	VkShaderModule GetTFXFragmentShader(const GSHWDrawConfig::PSSelector& sel);
	VkShaderModule ForjaFundeFragmentShader(const GSHWDrawConfig::PSSelector& sel, const GSHWDrawConfig::PSSelector& sel2); // 579 in the app
	VkPipeline CreateTFXPipeline(const PipelineSelector& p);
	VkPipeline GetTFXPipeline(const PipelineSelector& p);

	VkShaderModule GetUtilityVertexShader(const std::string& source, const char* replace_main);
	VkShaderModule GetUtilityFragmentShader(const std::string& source, const char* replace_main);

	bool CreateDeviceAndSwapChain();
	bool CheckFeatures();
	bool CreateNullTexture();
	bool CreateBuffers();
	bool CreatePipelineLayouts();
	bool CreateRenderPasses();

	bool CompileConvertPipelines();
	bool CompilePresentPipelines();
	bool CompileInterlacePipelines();
	bool CompileMergePipelines();
	bool CompilePostProcessingPipelines();
	bool CompileCASPipelines();

	bool CompileImGuiPipeline();
	void RenderImGui();
	void RenderBlankFrame();

	void DestroyResources();

protected:
	using GSDevice::DoStretchRect; // Suppress overloaded virtual function warning
	virtual void DoStretchRect(GSTexture* sTex, const GSVector4& sRect, GSTexture* dTex, const GSVector4& dRect,
		ShaderConvertSelector shader, Filter filter) override;
	virtual void DoStretchRect(GSTexture* sTex, const GSVector4& sRect, const GSVector4& dRect,
		PresentShader shader, Filter filter) override;
public:
	GSDeviceVK();
	~GSDeviceVK() override;

	__fi static GSDeviceVK* GetInstance() { return static_cast<GSDeviceVK*>(g_gs_device.get()); }

	// Returns a list of Vulkan-compatible GPUs.
	using GPUList = std::vector<std::pair<VkPhysicalDevice, GSAdapterInfo>>;
	static GPUList EnumerateGPUs();
	static GPUList EnumerateGPUs(VkInstance instance);
	static std::vector<GSAdapterInfo> GetAdapterInfo();

	/// Returns true if Vulkan is suitable as a default for the devices in the system.
	static bool IsSuitableDefaultRenderer();

	__fi VkRenderPass GetTFXRenderPass(bool rt, bool ds, bool colclip, bool stencil, bool fbl, bool dsp,
		VkAttachmentLoadOp rt_op, VkAttachmentLoadOp ds_op) const
	{
		return m_tfx_render_pass[rt][ds][colclip][stencil][fbl][dsp][rt_op][ds_op];
	}
	__fi VkSampler GetPointSampler() const { return m_point_sampler; }
	__fi VkSampler GetLinearSampler() const { return m_linear_sampler; }

	RenderAPI GetRenderAPI() const override;
	bool HasSurface() const override;

	bool Create(GSVSyncMode vsync_mode, bool allow_present_throttle) override;
	void Destroy() override;

	bool UpdateWindow() override;
	void ResizeWindow(u32 new_window_width, u32 new_window_height, float new_window_scale) override;
	bool SupportsExclusiveFullscreen() const override;
	void DestroySurface() override;
	std::string GetDriverInfo() const override;

	void SetVSyncMode(GSVSyncMode mode, bool allow_present_throttle) override;

	PresentResult BeginPresent(bool frame_skip) override;
	void EndPresent() override;
	bool IsPresenting() const;
#if defined(PCSX2_PS4)
	// (AI-assisted) Submits the deferred VideoOut flip when its frame has finished on the GPU.
	// timeout_ns: 0 polls, UINT64_MAX blocks. Returns true when no flip remains deferred.
	bool PS4CompleteDeferredFlip(u64 timeout_ns);
	bool PS4HasDeferredFlip() const { return m_ps4_flip_deferred; }
	// Forja SX2: frame generation (AMD FSR3 frame interpolation, ported from PS5SX2; ps4/core/framegen). Record, at a
	// present, for a new frame of the game: draws it as the present would into the interpolator's frame and makes the frame
	// between it and the last one; returns how many presents of the generated frame should go before the game's (0: none).
	// Draw: between BeginPresent and EndPresent, the generated frame over the whole screen. Release: before the device goes.
	u32 OrbisFrameGenRecord(GSTexture* current, const GSVector4& src_uv, const GSVector4& draw_rect, PresentShader shader,
		float shader_time, Filter filter, u32 vsyncs, u32 already, double ps2_hz, float speed, bool nominal);
	void OrbisFrameGenDraw();
	void OrbisFrameGenRelease();
	bool OrbisFrameGenEnsure(u32 w, u32 h, VkFormat format); // Forja SX2 (compilation 137)
	void OrbisFrameGenPrepare(); // compilation 137: the resources ahead, with the menu open
	// Forja SX2 (compilation 127): "Efectos listos al arrancar". Called at every vsync (ps4/core/GSRendererPS4.cpp, through
	// ForjaEffectsAheadTick): keeps each game's list of effects (TFX pipelines) in /data/ForjaSX2/cache/efectos/<serial>.bin and,
	// with the row on, makes the list's effects at the game's start, ~4 ms a vsync, before the game asks for them. Save: the list
	// now (also when the device goes, from Destroy). 724 in the app: on a helper thread in the middle of a game; `last`, the game's or
	// the device's end: here, after the one under way.
	void ForjaEffectsTick();
	void ForjaEffectsSave(bool last);
	void ForjaEffectsDeviceGone(); // compilation 138: Destroy, so the next device makes its effects ahead again
	// Compilation 138: the effects in the order the game first used them in this game (GetTFXPipeline), the list's order when saved.
	std::vector<PipelineSelector> m_forja_fx_order;
	std::unordered_set<PipelineSelector, PipelineSelectorHash> m_forja_fx_used;
#endif

	bool SetGPUTimingEnabled(bool enabled) override;
	float GetAndResetAccumulatedGPUTime() override;

	bool SetGPUPipelineStatisticsEnabled(bool enabled) override;
	GPUPipelineStatistics GetAndResetAccumulatedGPUPipelineStatistics() override;

	void PushDebugGroup(const char* fmt, ...) override;
	void PopDebugGroup() override;
	void InsertDebugMessage(DebugMessageCategory category, const char* fmt, ...) override;

	// Helpers and utility draws.
	void DrawPrimitive();
	void DrawIndexedPrimitive();
	void DrawIndexedPrimitive(int offset, int count);
	void DrawIndexedPrimitiveVSExpand(int offset, int count, bool vs_indexing, int vs_indexing_expansion);

	// Main GS primitive draws.
	void Draw(const GSHWDrawConfig& config);
	void Draw(const GSHWDrawConfig& config, int offset, int count);

	std::unique_ptr<GSDownloadTexture> CreateDownloadTexture(u32 width, u32 height, GSTexture::Format format) override;

	void CopyRect(GSTexture* sTex, GSTexture* dTex, const GSVector4i& r, u32 destX, u32 destY) override;

	void PresentRect(GSTexture* sTex, const GSVector4& sRect, GSTexture* dTex, const GSVector4& dRect,
		PresentShader shader, float shaderTime, Filter filter) override;
#ifdef ORBIS_VULKAN
	// Test build 1 (vk-285-55): draws sTex over the frame being presented, blended by its alpha
	// (the testing watermark). Only between BeginPresent and EndPresent.
	void OrbisPresentBlend(GSTexture* sTex, const GSVector4& sRect, const GSVector4& dRect);
	// vk-285-94: the GPU profiler (flags/gpuprof; GSDeviceVK.cpp). OrbisGpSecond once a second on the GS thread.
	void OrbisGpSecond();
	void OrbisGpDestroy();
	void OrbisGpBegin(u32 index);
	void OrbisGpWrite(const void* meta);
	void OrbisGpStampDraw(const GSHWDrawConfig& config);
	void OrbisGpStampOp(u8 kind, const GSTexture* dst, u32 w, u32 h, u64 pipe, u32 prims, u8 flags);
	void OrbisGpStampPass(bool clear);
	void OrbisGpCollect(u32 index);
	void OrbisGpDescribe(const void* meta, char* out, size_t n) const;
	// vk-285-95: DOWNSAMPLE_COPY with its factor and step compiled in (FilteredDownsampleTexture).
	VkPipeline OrbisDownsamplePipeline(u32 factor, u32 step);
#endif
	void DrawMultiStretchRects(
		const MultiStretchRect* rects, u32 num_rects, GSTexture* dTex, ShaderConvertSelector shader) override;
	void DoMultiStretchRects(const MultiStretchRect* rects, u32 num_rects, GSTextureVK* dTex, ShaderConvertSelector shader);

	void BeginRenderPassForStretchRect(
		GSTextureVK* dTex, const GSVector4i& dtex_rc, const GSVector4i& dst_rc, bool allow_discard = true);
	void DoStretchRect(GSTextureVK* sTex, const GSVector4& sRect, GSTextureVK* dTex, const GSVector4& dRect,
		VkPipeline pipeline, Filter filter, bool allow_discard);
	void DrawStretchRect(const GSVector4& sRect, const GSVector4& dRect, const GSVector2i& ds);

	void BlitRect(GSTexture* sTex, const GSVector4i& sRect, u32 sLevel, GSTexture* dTex, const GSVector4i& dRect,
		u32 dLevel, Filter filter);

	void UpdateCLUTTexture(
		GSTexture* sTex, float sScale, u32 offsetX, u32 offsetY, GSTexture* dTex, u32 dOffset, u32 dSize) override;
	void ConvertToIndexedTexture(GSTexture* sTex, float sScale, u32 offsetX, u32 offsetY, u32 SBW, u32 SPSM,
		GSTexture* dTex, u32 DBW, u32 DPSM) override;
	void FilteredDownsampleTexture(GSTexture* sTex, GSTexture* dTex, u32 downsample_factor, const GSVector2i& clamp_min, const GSVector4& dRect) override;

	void SetupDATE(GSTexture* rt, GSTexture* ds, SetDATM datm, const GSVector4i& bbox);
	GSTextureVK* SetupPrimitiveTrackingDATE(GSHWDrawConfig& config);

	void IASetVertexBuffer(const void* vertex, size_t stride, size_t count, size_t align_multiplier = 1);
	void IASetIndexBuffer(const void* index, size_t count);
	void VSSetIndexBuffer(const void* index, size_t count);

	void PSSetROVs(GSTexture* rt, GSTexture* ds, bool write_rt, bool write_ds);
	void PSSetShaderResource(int i, GSTexture* sr, bool check_state, ResourceType type = ResourceType::SRV);
	void PSSetSampler(GSHWDrawConfig::SamplerSelector sel);
	void PSSetSampler2(GSHWDrawConfig::SamplerSelector sel); // 183 in the app

	void OMSetRenderTargets(GSTexture* rt, GSTexture* ds, const GSVector4i& scissor,
		FeedbackLoopFlag feedback_loop = FeedbackLoopFlag_None, const GSVector2i& viewport_size = {});

	void SetVSConstantBuffer(const GSHWDrawConfig::VSConstantBuffer& cb);
	void SetPSConstantBuffer(const GSHWDrawConfig::PSConstantBuffer& cb);
	void SetVSPushConstants(u32 base_vertex, u32 base_index = 0, bool force_update = false);
	bool BindDrawPipeline(const PipelineSelector& p);

	void RenderHW(GSHWDrawConfig& config) override;
#if defined(PCSX2_PS4_VM_BOOT)
	bool ForjaDrawKept(GSHWDrawConfig& config, const ForjaKeptDraw& draw) override; // 579 in the app
#endif
	bool ForjaCanFunde() override; // 579 in the app
	void ForjaRenderFunde(GSHWDrawConfig& config, const GSHWDrawConfig::Funde& funde) override;
	bool ForjaRenderFundeKept(const ForjaFundeKeptDraw& draw, const GSHWDrawConfig::Funde& funde) override;
	void ForjaUploadFunde(const GSHWDrawConfig::Funde& funde);
	bool m_forja_can_funde = false;
	void UpdateHWPipelineSelector(GSHWDrawConfig& config, PipelineSelector& pipe);
	void UploadHWDrawVerticesAndIndices(GSHWDrawConfig& config);
	VkImageMemoryBarrier GetColorBufferFeedbackBarrier(GSTextureVK* rt) const;
	VkImageMemoryBarrier GetDepthStencilBufferFeedbackBarrier(GSTextureVK* ds) const;
	VkDependencyFlags GetFeedbackBarrierDependencyFlags() const;
	void SendHWDraw(const GSHWDrawConfig& config, GSTextureVK* draw_rt, GSTextureVK* draw_ds,
		bool one_barrier, bool full_barrier);

	//////////////////////////////////////////////////////////////////////////
	// Vulkan State
	//////////////////////////////////////////////////////////////////////////

public:
	VkFormat LookupNativeFormat(GSTexture::Format format) const;

	__fi VkFramebuffer GetCurrentFramebuffer() const { return m_current_framebuffer; }

	/// Ends any render pass, executes the command buffer, and invalidates cached state.
	void ExecuteCommandBuffer(bool wait_for_completion);
	void ExecuteCommandBuffer(bool wait_for_completion, const char* reason, ...);
	void ExecuteCommandBufferAndRestartRenderPass(bool wait_for_completion, const char* reason);
	void ExecuteCommandBufferAndRestartPresent(bool wait_for_completion, const char* reason, ...);
	void ExecuteCommandBufferForReadback();

	/// Set dirty flags on everything to force re-bind at next draw time.
	void InvalidateCachedState();

	/// Binds all dirty state to the command buffer.
	bool ApplyUtilityState(bool already_execed = false);
	bool ApplyTFXState(bool already_execed = false);

	void SetIndexBuffer(VkBuffer buffer);
	void SetBlendConstants(u8 color);
	void SetLineWidth(float width);

	void SetUtilityTexture(GSTexture* tex, VkSampler sampler);
	void SetUtilityPushConstants(const void* data, u32 size);
	void UnbindTexture(GSTextureVK* tex);

	// Ends a render pass if we're currently in one.
	// When Bind() is next called, the pass will be restarted.
	// Calling this function is allowed even if a pass has not begun.
	bool InRenderPass();
	void BeginRenderPass(VkRenderPass rp, const GSVector4i& rect);
	void BeginClearRenderPass(VkRenderPass rp, const GSVector4i& rect, const VkClearValue* cv, u32 cv_count);
	void BeginClearRenderPass(VkRenderPass rp, const GSVector4i& rect, u32 clear_color);
	void BeginClearRenderPass(VkRenderPass rp, const GSVector4i& rect, float depth, u8 stencil);
	void EndRenderPass();

	void SetViewport(const VkViewport& viewport);
	void SetScissor(const GSVector4i& scissor);
	void SetPipeline(VkPipeline pipeline);

private:
	enum DIRTY_FLAG : u32
	{
		DIRTY_FLAG_TFX_TEXTURE_0 = (1 << 0), // 0, 1, 2, 3, 4, 5, 6
		DIRTY_FLAG_TFX_UBO = (1 << 7),
		DIRTY_FLAG_UTILITY_TEXTURE = (1 << 8),
		DIRTY_FLAG_BLEND_CONSTANTS = (1 << 9),
		DIRTY_FLAG_LINE_WIDTH = (1 << 10),
		DIRTY_FLAG_INDEX_BUFFER = (1 << 11),
		DIRTY_FLAG_VIEWPORT = (1 << 12),
		DIRTY_FLAG_SCISSOR = (1 << 13),
		DIRTY_FLAG_PIPELINE = (1 << 14),
		DIRTY_FLAG_VS_CONSTANT_BUFFER = (1 << 15),
		DIRTY_FLAG_PS_CONSTANT_BUFFER = (1 << 16),
		DIRTY_FLAG_VS_PUSH_CONSTANTS = (1 << 17),
		DIRTY_FLAG_TFX_TEXTURE_TEX2 = (1 << 18), // 183 in the app (bits 7-17 were taken)
		DIRTY_FLAG_TFX_TEXTURE_PALETTE2 = (1 << 19),

		DIRTY_FLAG_TFX_TEXTURE_TEX = (DIRTY_FLAG_TFX_TEXTURE_0 << 0),
		DIRTY_FLAG_TFX_TEXTURE_PALETTE = (DIRTY_FLAG_TFX_TEXTURE_0 << 1),
		DIRTY_FLAG_TFX_TEXTURE_RT = (DIRTY_FLAG_TFX_TEXTURE_0 << 2),
		DIRTY_FLAG_TFX_TEXTURE_PRIMID = (DIRTY_FLAG_TFX_TEXTURE_0 << 3),
		DIRTY_FLAG_TFX_TEXTURE_DEPTH = (DIRTY_FLAG_TFX_TEXTURE_0 << 4),
		DIRTY_FLAG_TFX_TEXTURE_RT_ROV = (DIRTY_FLAG_TFX_TEXTURE_0 << 5),
		DIRTY_FLAG_TFX_TEXTURE_DEPTH_ROV = (DIRTY_FLAG_TFX_TEXTURE_0 << 6),

		DIRTY_FLAG_TFX_TEXTURES = DIRTY_FLAG_TFX_TEXTURE_TEX | DIRTY_FLAG_TFX_TEXTURE_PALETTE |
		                          DIRTY_FLAG_TFX_TEXTURE_RT | DIRTY_FLAG_TFX_TEXTURE_PRIMID |
		                          DIRTY_FLAG_TFX_TEXTURE_DEPTH | DIRTY_FLAG_TFX_TEXTURE_RT_ROV |
		                          DIRTY_FLAG_TFX_TEXTURE_DEPTH_ROV | DIRTY_FLAG_TFX_TEXTURE_TEX2 | DIRTY_FLAG_TFX_TEXTURE_PALETTE2,

		DIRTY_BASE_STATE = DIRTY_FLAG_INDEX_BUFFER | DIRTY_FLAG_PIPELINE | DIRTY_FLAG_VIEWPORT | DIRTY_FLAG_SCISSOR |
		                   DIRTY_FLAG_BLEND_CONSTANTS | DIRTY_FLAG_LINE_WIDTH,
		DIRTY_TFX_STATE = DIRTY_BASE_STATE | DIRTY_FLAG_TFX_TEXTURES,
		DIRTY_UTILITY_STATE = DIRTY_BASE_STATE | DIRTY_FLAG_UTILITY_TEXTURE,
		DIRTY_CONSTANT_BUFFER_STATE = DIRTY_FLAG_VS_CONSTANT_BUFFER | DIRTY_FLAG_PS_CONSTANT_BUFFER | DIRTY_FLAG_VS_PUSH_CONSTANTS,
		ALL_DIRTY_STATE = DIRTY_BASE_STATE | DIRTY_TFX_STATE | DIRTY_UTILITY_STATE | DIRTY_CONSTANT_BUFFER_STATE,
	};

	// 183 in the app: a TFX texture slot's dirty flag (0-6 follow DIRTY_FLAG_TFX_TEXTURE_0, 7-8 are bits 18-19).
	static constexpr u32 TfxTextureDirtyFlag(u32 i)
	{
		return (i < TFX_TEXTURE_TEXTURE2) ? (DIRTY_FLAG_TFX_TEXTURE_0 << i) : (DIRTY_FLAG_TFX_TEXTURE_TEX2 << (i - TFX_TEXTURE_TEXTURE2));
	}

	enum class PipelineLayout
	{
		Undefined,
		TFX,
		Utility
	};

	void InitializeState();
	bool CreatePersistentDescriptorSets();

	void SetInitialState(VkCommandBuffer cmdbuf);
	// queue (Forja SX2, compilation 116): from ApplyTFXState, through the GS recorder's queue when it is on.
	void ApplyBaseState(u32 flags, VkCommandBuffer cmdbuf, bool queue = false);

	// Which bindings/state has to be updated before the next draw.
	// PS5 port (vk-285-102): always stored as a whole word. LLVM narrows "flags |= constant" to a byte OR on
	// the byte the constant touches, and the next 32-bit load (ApplyTFXState's first test, every draw) can't
	// take its value from a narrower store: it waits until the store reaches the cache, behind every older
	// store in the queue (the stream buffers' fills). vk-285-101's GS profile: 3.8% of the thread on that load.
	struct OrbisWholeWord
	{
		u32 value = 0;
		__fi operator u32() const { return value; }
		__fi OrbisWholeWord& operator=(u32 v)
		{
			*reinterpret_cast<volatile u32*>(&value) = v;
			return *this;
		}
		__fi OrbisWholeWord& operator|=(u32 v)
		{
			*reinterpret_cast<volatile u32*>(&value) = value | v;
			return *this;
		}
		__fi OrbisWholeWord& operator&=(u32 v)
		{
			*reinterpret_cast<volatile u32*>(&value) = value & v;
			return *this;
		}
	};
	OrbisWholeWord m_dirty_flags;
	FeedbackLoopFlag m_current_framebuffer_feedback_loop = FeedbackLoopFlag_None;
	bool m_warned_slow_spin = false;

	VkBuffer m_index_buffer = VK_NULL_HANDLE;

	GSTextureVK* m_current_render_target = nullptr;
	GSTextureVK* m_current_depth_target = nullptr;
	VkFramebuffer m_current_framebuffer = VK_NULL_HANDLE;
	VkRenderPass m_current_render_pass = VK_NULL_HANDLE;
	GSVector4i m_current_render_pass_area = GSVector4i::zero();

	GSVector4i m_scissor = GSVector4i::zero();
	VkViewport m_viewport = {0.0f, 0.0f, 1.0f, 1.0f, 0.0f, 1.0f};
	float m_current_line_width = 1.0f;
	u8 m_blend_constant_color = 0;

	std::array<GSTextureVK*, NUM_TFX_TEXTURES> m_tfx_textures{};
	VkSampler m_tfx_sampler = VK_NULL_HANDLE;
	VkSampler m_tfx_sampler2 = VK_NULL_HANDLE; // 183 in the app, "A/B en un dibujo"
	u32 m_tfx_sampler_sel2 = 0;
	u32 m_tfx_sampler_sel = 0;
	VkDescriptorSet m_tfx_ubo_descriptor_set = VK_NULL_HANDLE;
	VkDescriptorSet m_tfx_texture_descriptor_set = VK_NULL_HANDLE;
	VkDescriptorSet m_tfx_rt_descriptor_set = VK_NULL_HANDLE;
	std::array<u32, NUM_TFX_DYNAMIC_OFFSETS> m_tfx_dynamic_offsets{};
#if defined(PCSX2_PS4_VM_BOOT)
	// 579 in the app, "Juegos de texturas" (ForjaVkSets.h): the set bound where the textures are pushed, VK_NULL_HANDLE when they were pushed.
	VkDescriptorSet m_forja_tex_set = VK_NULL_HANDLE;
	void ForjaCreateTextureSets();
	VkDescriptorSet ForjaTextureSet(GSTextureVK* tex, VkSampler sampler, GSTextureVK* pal, GSTextureVK* tex2, VkSampler sampler2, GSTextureVK* pal2,
		GSTextureVK* target = nullptr);
	bool ForjaBindTextureSet(VkCommandBuffer cmdbuf);
	// 579, "Camino recto" (ForjaVkDirecto.inl). The uniform offsets bound now, whoever bound them.
	std::array<u32, NUM_TFX_DYNAMIC_OFFSETS> m_forja_bound_uniforms{};
	static inline u64 s_forja_kept_gens = 0;
	u64 m_forja_kept_gen = ++s_forja_kept_gens; // what the kept draws hold of this device (pipelines, samplers) goes with this number
	const u64 m_forja_kept_device = m_forja_kept_gen << 40;
	__fi u64 ForjaKeptToken() const { return m_forja_kept_device | GetCurrentFenceCounter(); } // this command buffer, of this device
	template <typename T>
	u32 ForjaKeptPlace(VKStreamBuffer& buffer, const T& cb, ForjaKeptUniform& up, u32 place, const float* last_level);
	bool ForjaKeptPipeline(GSHWDrawConfig& config, ForjaKeptConf& kept, u8 variant, bool with_depth);
	void ForjaFundeKeep(const GSHWDrawConfig& config, const GSHWDrawConfig::Funde& funde, ForjaFundeKept& kept);
#endif

	const GSTextureVK* m_utility_texture = nullptr;
	VkSampler m_utility_sampler = VK_NULL_HANDLE;
	VkDescriptorSet m_utility_descriptor_set = VK_NULL_HANDLE;

	PipelineLayout m_current_pipeline_layout = PipelineLayout::Undefined;
	VkPipeline m_current_pipeline = VK_NULL_HANDLE;

	std::unique_ptr<GSTextureVK> m_null_texture;
	VkFramebuffer m_null_framebuffer;

	// current pipeline selector - we save this in the struct to avoid re-zeroing it every draw
	PipelineSelector m_pipeline_selector = {};
};
