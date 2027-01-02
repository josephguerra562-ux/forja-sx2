// SPDX-FileCopyrightText: 2026 Forja SX2
// SPDX-License-Identifier: GPL-3.0+

#pragma once

// Forja SX2 (635 in the app, "Efectos revisados", AI-assisted): whether a stored blob is a whole SPIR-V module with an entry point of the
// stage asked for. The check it replaces (vk-285-115) stopped at the entry point, some 30 words into the module, and Mesa's
// spirv_to_nir returns NULL for a module that is broken further on: RADV reads through it, and the game closes (signal 11, fault
// address 0x40, in radv_shader_spirv_to_nir). A player's Resident Evil 4 closed so each time they took a grenade, from the app's
// 163 to its 170: the shaders' files outlive the updates, so one bad blob is there for good. A console that loses power, or a game
// that closes, right after a write leaves whole blocks of a file in zeros, and a zero is no instruction: walking every one finds it.
//
// It has to have: SPIR-V's header, every instruction whole, an entry point of the stage, functions opened and closed one at a time, each with
// its label, the ones it calls, and nothing left open at the end.

#include <cstddef>
#include <cstdint>
#include <vector>

inline bool ForjaSpirvEntero(const uint32_t* spv, size_t words, uint32_t execution_model)
{
	constexpr uint32_t kMagic = 0x07230203u, kOpEntryPoint = 15, kOpFunction = 54, kOpFunctionEnd = 56, kOpFunctionCall = 57, kOpLabel = 248;
	if (words < 8 || spv[0] != kMagic || (spv[1] & 0xff0000ffu) != 0 || spv[3] == 0 || spv[3] > 0x100000u || spv[4] != 0)
		return false;
	const uint32_t bound = spv[3];
	std::vector<bool> defined(bound, false); // functions and labels
	std::vector<uint32_t> called;
	bool entry = false, in_function = false, label = false;
	uint32_t functions = 0;
	for (size_t i = 5; i < words;)
	{
		const uint32_t count = spv[i] >> 16, op = spv[i] & 0xffffu;
		if (count == 0 || count > words - i)
			return false;
		switch (op)
		{
			case kOpEntryPoint:
				if (count < 4 || functions != 0)
					return false;
				entry |= (spv[i + 1] == execution_model);
				break;
			case kOpFunction:
				if (count != 5 || in_function || spv[i + 2] >= bound || defined[spv[i + 2]])
					return false;
				defined[spv[i + 2]] = true;
				in_function = true;
				label = false;
				functions++;
				break;
			case kOpFunctionEnd:
				if (count != 1 || !in_function || !label)
					return false;
				in_function = false;
				break;
			case kOpFunctionCall:
				if (count < 4 || !in_function || spv[i + 3] >= bound)
					return false;
				called.push_back(spv[i + 3]);
				break;
			case kOpLabel:
				if (count != 2 || !in_function || spv[i + 1] == 0 || spv[i + 1] >= bound || defined[spv[i + 1]])
					return false;
				defined[spv[i + 1]] = true;
				label = true;
				break;
			default:
				break;
		}
		i += count;
	}
	for (const uint32_t id : called)
	{
		if (!defined[id])
			return false; // cut between two functions
	}
	return entry && functions != 0 && !in_function;
}

// The blob's checksum in 24 bits, never 0 (0 is an entry of an app before the 635, that has none). The cache's index keeps it over the
// shader's type, so the files made before are still good and nobody compiles everything again.
inline uint32_t ForjaSpirvSuma(const uint32_t* spv, size_t words)
{
	uint64_t h = 1469598103934665603ull;
	for (size_t i = 0; i < words; i++)
		h = (h ^ spv[i]) * 1099511628211ull;
	h ^= h >> 32;
	const uint32_t sum = static_cast<uint32_t>(h ^ (h >> 24)) & 0xffffffu;
	return sum != 0 ? sum : 1u;
}
