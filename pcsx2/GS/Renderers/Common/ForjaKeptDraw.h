// SPDX-License-Identifier: GPL-3.0+
// Forja SX2 (579 in the app, AI-assisted): "Camino recto". What a repeated draw ("Dibujo repetido", GSRendererHW::ForjaRep*) hands the device
// instead of a whole GSHWDrawConfig: its kept parts, each one stored once whatever number of draws share it (Battlefield 2: Modern Combat's 1,266
// kept draws have 617 configurations made of 49 states, 23 vertex constants and 358 pixel constants), with a place for what the device made of
// them: the pipelines, the sampler, and where the constants already are in this command buffer's uniform memory.
// Why: a kept draw was ~1 KB of its own, read whole for every draw (16 cache lines, more than the L2 has for them), copied to m_conf, compared
// with the last draw's constants and copied again to the uniform memory, though the same constants had gone there a moment before.
// Nothing here is compared by the device: the renderer has shown the draw to be the kept one.
#pragma once

#include "GS/Renderers/Common/GSDevice.h"

#include <cstddef>
#include <cstring>

// Where a kept constant buffer is, for whoever has token (a device's command buffer): one place for each last mipmap level (LODParams.w is the only
// constant that changes between two draws with the same state). The device's.
struct ForjaKeptUniform
{
	static constexpr u32 kPlaces = 8;
	u64 token; // 0 none
	u32 have; // bit per place
	u32 offset[kPlaces];
};

// GSHWDrawConfig from the topology to the constant buffers: shaders, blend, sampler, depth, second pass.
struct alignas(64) ForjaKeptConf
{
	static constexpr size_t kFrom = offsetof(GSHWDrawConfig, topology);
	static constexpr size_t kBytes = offsetof(GSHWDrawConfig, cb_vs) - kFrom;
	static constexpr u32 kPipes = 4;
	u8 conf[kBytes];
	// The device's: valid while gen is its generation.
	u64 gen;
	u64 sampler;
	u8 variant[kPipes]; // with which targets and feedback flags each pipeline goes; 0 none
	u32 next_pipe;
	u64 pipeline[kPipes];
	u64 pipeline2[kPipes]; // the second alpha pass's
};

struct alignas(64) ForjaKeptVS
{
	static constexpr size_t kBytes = sizeof(GSHWDrawConfig::VSConstantBuffer);
	GSHWDrawConfig::VSConstantBuffer cb;
	alignas(64) ForjaKeptUniform up; // all of it that a draw reads, once there
};

struct alignas(64) ForjaKeptPS
{
	static constexpr size_t kBytes = sizeof(GSHWDrawConfig::PSConstantBuffer);
	GSHWDrawConfig::PSConstantBuffer cb; // LODParams.w 0 when the draw's own goes there (ps.manual_lod)
	alignas(64) ForjaKeptUniform up; // all of it that a draw reads, once there
};

// config (GSDevice::ForjaDrawKept) has everything but the two constant buffers.
struct ForjaKeptDraw
{
	ForjaKeptConf* conf;
	ForjaKeptVS* vs;
	ForjaKeptPS* ps;
	ForjaKeptPS* ps2; // the second alpha pass's: the same ones but for the reference. nullptr: there is no second pass
	u32 last_level; // LODParams.w, with ps.manual_lod
};

// "Material y luz en un dibujo" (ForjaGsFunde.h): a run of two kept draws, made one from the two's parts the first time they come together
// (GSRendererHW::ForjaFundeMake) and found by their numbers after that.
struct alignas(64) ForjaFundeKept
{
	static constexpr u32 kKeys = 8;
	static constexpr u32 kVariants = 2, kPlaces = 8;
	u64 key[kKeys]; // all zeros: free
	// The device's: valid while gen is its generation.
	u64 gen;
	u64 sampler[2];
	u32 sampler_key[2];
	u8 variant[kVariants]; // with which targets and feedback flags the pipelines go; 0 none
	u8 next_variant;
	bool own_level[2]; // each pass's last mipmap level is the draw's (LODParams.w, LODParams2.w)
	u8 level[kPlaces]; // the two levels of each place of ps_up
	u64 pipeline[kVariants][GSHWDrawConfig::Funde::KindCount];
	ForjaKeptUniform vs_up, ps_up;
	alignas(64) GSHWDrawConfig::VSConstantBuffer cb_vs;
	alignas(64) GSHWDrawConfig::PSConstantBuffer cb_ps;
};

// What changes from a run to another with the same ForjaFundeKept (its pieces and parts, in GSHWDrawConfig::Funde).
struct ForjaFundeKeptDraw
{
	ForjaFundeKept* kept;
	GSTexture *rt, *ds, *tex[2], *pal[2];
	GSVector4i scissor;
	u32 level[2];
};

// Equal parts stored once, counted by the kept draws that use them. T starts with the kBytes that make it; what follows is zeroed for a new one.
template <typename T, u32 N>
class ForjaKeptPool
{
	static constexpr u32 kLists = 1024;
	struct Node
	{
		u32 hash;
		u16 next; // number + 1 of the next one in its list (or in the free ones), 0 the last
		u16 uses;
	};
	T m_items[N];
	Node m_nodes[N];
	u32 m_made[N]; // a number of its own for whatever part is there: never the same for two of them
	u16 m_first[kLists];
	u16 m_free;
	u32 m_new;
	u32 m_last_made = 0;
	static_assert(N < 0xffff);

public:
	ForjaKeptPool() { Clear(); }
	void Clear()
	{
		std::memset(m_first, 0, sizeof(m_first));
		m_free = 0;
		m_new = 0;
	}
	T& At(u32 i) { return m_items[i]; }
	const T& At(u32 i) const { return m_items[i]; }
	u32 Made(u32 i) const { return m_made[i]; }
	// The number of the part with these bytes, one use more. -1: no room (it can go to Drop too).
	int Take(const void* bytes)
	{
		u64 h = 0x9E3779B97F4A7C15ull;
		for (size_t i = 0; i + 8 <= T::kBytes; i += 8)
		{
			u64 v;
			std::memcpy(&v, static_cast<const u8*>(bytes) + i, sizeof(v));
			h = (h ^ v) * 0xD6E8FEB86659FD93ull;
			h ^= h >> 32;
		}
		static_assert(T::kBytes % 8 == 0);
		const u32 hash = static_cast<u32>(h);
		u16& first = m_first[hash & (kLists - 1)];
		for (u32 i = first; i != 0; i = m_nodes[i - 1].next)
		{
			if (m_nodes[i - 1].hash == hash && std::memcmp(static_cast<const void*>(&m_items[i - 1]), bytes, T::kBytes) == 0)
			{
				m_nodes[i - 1].uses++;
				return static_cast<int>(i - 1);
			}
		}
		u32 at;
		if (m_free != 0)
		{
			at = m_free - 1;
			m_free = m_nodes[at].next;
		}
		else if (m_new < N)
			at = m_new++;
		else
			return -1;
		std::memset(static_cast<void*>(&m_items[at]), 0, sizeof(T));
		std::memcpy(static_cast<void*>(&m_items[at]), bytes, T::kBytes);
		m_nodes[at] = {hash, first, 1};
		m_made[at] = ++m_last_made;
		first = static_cast<u16>(at + 1);
		return static_cast<int>(at);
	}
	void Drop(int at)
	{
		if (at < 0)
			return;
		Node& node = m_nodes[at];
		if (--node.uses != 0)
			return;
		u16* p = &m_first[node.hash & (kLists - 1)];
		while (*p != at + 1)
			p = &m_nodes[*p - 1].next;
		*p = node.next;
		node.next = m_free;
		m_free = static_cast<u16>(at + 1);
	}
};
