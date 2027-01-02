// SPDX-License-Identifier: GPL-3.0+
// Forja SX2 (579 in the app, AI-assisted): "Juegos de texturas". A hardware draw's textures (its texture and sampler, its palette, and slot B's
// in a joined draw) as a descriptor set made once and bound again, instead of pushed with every draw.
// Why: RADV keeps a pushed set in the command buffer and copies all nine descriptors (576 bytes) to the upload buffer for each push, whatever
// changed: a third of the recorder's time in Battlefield 2: Modern Combat (71,000 draws a second, nearly each one with other textures than the
// one before it, out of a few hundred different ones).
// A set is only bound when what the other bindings would hold is the null texture, so the draw finds in every binding what a push would have left.
// The sets come from a layout like the pipelines' own without the push flag. The pipelines' layout stays as it was (the flag is part of the
// driver's cache key: with another one, every effect of every game would be made again once), so this is only for RADV, where both have the same
// bindings at the same places and the flag means nothing once the set is bound.
// Only GSDeviceVK.cpp includes this file; GS thread only.
#pragma once

#if defined(PCSX2_PS4_VM_BOOT)

#include <atomic>
#include <cstring>
#include <memory>
#include <new>

extern void ProbeLog(const char* format, ...);

std::atomic<int> g_forja_vk_sets{1}; // 0 pushes them, as before

namespace ForjaVkSets
{
	struct Key
	{
		u32 tex, pal, tex2, pal2; // GSTextureVK::ForjaId: never the same for two textures, though one takes the other's memory
		VkSampler sampler, sampler2;
		u32 target = 0; // 685 in the app: the target the shader reads while it draws on it; 0 for none
		__fi bool operator==(const Key& k) const
		{
			return ((tex ^ k.tex) | (pal ^ k.pal) | (tex2 ^ k.tex2) | (pal2 ^ k.pal2) | (target ^ k.target)) == 0 && sampler == k.sampler && sampler2 == k.sampler2;
		}
		__fi u32 Hash() const
		{
			const u64 a = (tex | (static_cast<u64>(pal) << 32)) ^ (static_cast<u64>(target) << 16);
			const u64 b = (tex2 | (static_cast<u64>(pal2) << 32)) * 3 + reinterpret_cast<uintptr_t>(sampler) + reinterpret_cast<uintptr_t>(sampler2) * 5;
			const u64 h = (a ^ (b * 0x9E3779B97F4A7C15ull)) * 0xD6E8FEB86659FD93ull;
			return static_cast<u32>(h >> 40);
		}
	};
	struct Entry
	{
		Key key; // tex 0: free (no texture has that number)
		VkDescriptorSet set;
	};

	// Two pools, and only one gives sets: when it has none left, the other one takes over and the table starts again. By then the graphics must
	// be done with everything the other one gave: until that, the draws push as before.
	static constexpr u32 POOL_SETS = 4096;
	static constexpr u32 ENTRIES = 16384;
	struct Pool
	{
		VkDescriptorPool pool = VK_NULL_HANDLE;
		std::unique_ptr<VkDescriptorSet[]> sets;
		u32 used = 0;
		u64 last_fence = 0; // the last command buffer that bound one of them
	};
	static Pool s_pools[2];
	static u32 s_pool = 0;
	static std::unique_ptr<Entry[]> s_table;
	static VkDescriptorSetLayout s_layout = VK_NULL_HANDLE;
	static u32 s_gen = 1; // another one when the sets made before are not to be found any more
	static u64 s_made = 0, s_turns = 0, s_busy = 0; // sets written, changes of pool, draws pushed for want of one

	static bool Ready() { return s_table != nullptr; }

	// The sets already made are not found again: a sampler or the settings they were made with are gone.
	static void Forget()
	{
		s_gen++;
		if (s_table)
			std::memset(static_cast<void*>(s_table.get()), 0, sizeof(Entry) * ENTRIES);
	}

	static void Destroy(VkDevice device)
	{
		s_gen++;
		for (Pool& p : s_pools)
		{
			if (p.pool != VK_NULL_HANDLE)
				vkDestroyDescriptorPool(device, p.pool, nullptr);
			p = {};
		}
		if (s_layout != VK_NULL_HANDLE)
			vkDestroyDescriptorSetLayout(device, s_layout, nullptr);
		s_layout = VK_NULL_HANDLE;
		s_table.reset();
		s_pool = 0;
	}

	// layout: the pipelines' texture set without the push flag. It is this file's from here on.
	static bool Create(VkDevice device, VkDescriptorSetLayout layout, bool input_attachments)
	{
		s_layout = layout;
		const VkDescriptorPoolSize sizes[] = {
			{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, POOL_SETS * 2},
			{VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, POOL_SETS * (input_attachments ? 3u : 5u)},
			{VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, POOL_SETS * 2},
			{VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT, POOL_SETS * 2},
		};
		const VkDescriptorPoolCreateInfo info = {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, nullptr, 0, POOL_SETS,
			input_attachments ? 4u : 3u, sizes};
		const std::unique_ptr<VkDescriptorSetLayout[]> layouts(new (std::nothrow) VkDescriptorSetLayout[POOL_SETS]);
		bool ok = layouts != nullptr;
		for (u32 i = 0; ok && i < POOL_SETS; i++)
			layouts[i] = layout;
		for (Pool& p : s_pools)
		{
			if (!ok)
				break;
			p.sets.reset(new (std::nothrow) VkDescriptorSet[POOL_SETS]);
			ok = p.sets && vkCreateDescriptorPool(device, &info, nullptr, &p.pool) == VK_SUCCESS;
			if (!ok)
				break;
			const VkDescriptorSetAllocateInfo alloc = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, nullptr, p.pool, POOL_SETS, layouts.get()};
			ok = vkAllocateDescriptorSets(device, &alloc, p.sets.get()) == VK_SUCCESS;
		}
		if (ok)
			s_table.reset(new (std::nothrow) Entry[ENTRIES]);
		if (!s_table)
		{
			Destroy(device);
			ProbeLog("GS texture sets (579 in the app): no memory for them, pushed as before\n");
			return false;
		}
		Forget();
		return true;
	}

	// The key's set, or the place for it (its set VK_NULL_HANDLE: Give fills it).
	__fi static Entry& Find(const Key& key)
	{
		u32 at = key.Hash() & (ENTRIES - 1);
		while (s_table[at].key.tex != 0 && !(s_table[at].key == key))
			at = (at + 1) & (ENTRIES - 1);
		return s_table[at];
	}

	// A set to write for key, or VK_NULL_HANDLE when the other pool's are still being drawn with.
	static VkDescriptorSet Give(const Key& key, u64 completed_fence)
	{
		if (s_pools[s_pool].used == POOL_SETS)
		{
			Pool& next = s_pools[s_pool ^ 1];
			if (next.last_fence > completed_fence)
			{
				s_busy++;
				return VK_NULL_HANDLE;
			}
			s_pool ^= 1;
			next.used = 0;
			s_turns++;
			ProbeLog("GS texture sets (579 in the app): turn %llu, %llu made, %llu draws pushed while waiting\n", static_cast<unsigned long long>(s_turns),
				static_cast<unsigned long long>(s_made), static_cast<unsigned long long>(s_busy));
			Forget();
		}
		Pool& p = s_pools[s_pool];
		Entry& e = Find(key);
		e.key = key;
		e.set = p.sets[p.used++];
		s_made++;
		return e.set;
	}
	__fi static void Used(u64 fence) { s_pools[s_pool].last_fence = fence; }
} // namespace ForjaVkSets

#endif // PCSX2_PS4_VM_BOOT
