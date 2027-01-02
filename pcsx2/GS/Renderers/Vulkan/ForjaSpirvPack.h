// SPDX-FileCopyrightText: 2026 Forja SX2
// SPDX-License-Identifier: GPL-3.0+

#pragma once

// Forja SX2 (639 in the app, "Efectos ya traducidos", AI-assisted): the effects the project knows, already in SPIR-V, in the package
// (resources/efectos/traducidos.fjsp). Making an effect is two jobs: glslang turns its text into SPIR-V, always the same for the same text, and
// RADV turns that into the console's code. The first one is more than half of the time (7.6 of 13.5 ms on a PC) and needs nothing of the
// console, so it goes done.
//
// Each one goes by the MD5 and length of its whole text, as in the cache on disk: a text that differs in a letter isn't found, and it is made as
// ever. So a pack of another tfx.glsl does nothing, and it can never give the wrong effect. Its text's code is in the header for
// tools/ci/forja_revisiones.py, which asks for a new pack when tfx.glsl changes (the lab's herramientas/efectos_pc/hacer_paquete.sh).
// 729: the app's own ones too (convert, present, interlace, merge, ImGui..., some 90), which every game's start read one by one from the disk. Their
// entries have `reserved` at 1, and the header has the code of those texts in its own `reserved`.
//
// The file stays in memory as it is (about 1 MB); each search undoes one block of a few effects. All its numbers are looked at in Open.

#include "GS/Renderers/Vulkan/ForjaSpirv.h"

#include <zstd.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <tuple>
#include <vector>

class ForjaSpirvPack
{
public:
	static constexpr uint32_t MAGIC = 0x50534A46u; // 'FJSP'
	static constexpr uint32_t VERSION = 1;
	static constexpr uint32_t MAX_FILE = 16u << 20, MAX_BLOCK_WORDS = 1u << 20;

	struct Header
	{
		uint32_t magic, version;
		uint64_t code; // FNV-1a of tfx.glsl, as in the lists of effects
		uint32_t entries, blocks, dictionary, reserved; // then: the entries, the blocks, the dictionary and the blocks' bytes
	};
	struct Entry // in order of (high, low)
	{
		uint64_t low, high; // the text's MD5
		uint32_t length; // the text's
		uint32_t type_sum; // shaderc's kind | ForjaSpirvSuma << 8
		uint32_t block, at, words;
		uint32_t reserved;
	};
	struct Block
	{
		uint32_t offset, bytes, words; // from the first block's byte
	};
	static_assert(sizeof(Header) == 32 && sizeof(Entry) == 40 && sizeof(Block) == 12);

	ForjaSpirvPack() = default;
	ForjaSpirvPack(const ForjaSpirvPack&) = delete;
	ForjaSpirvPack& operator=(const ForjaSpirvPack&) = delete;
	~ForjaSpirvPack() { Close(); }

	void Close()
	{
		ZSTD_freeDDict(m_dictionary);
		ZSTD_freeDCtx(m_context);
		m_dictionary = nullptr;
		m_context = nullptr;
		m_entries = {};
		m_blocks = {};
		m_file = {};
		m_data = 0;
	}

	size_t Count() const { return m_entries.size(); }
	uint64_t Code() const { return m_code; }

	bool Open(const char* path)
	{
		Close();
		std::FILE* const f = std::fopen(path, "rb");
		if (!f)
			return false;
		std::fseek(f, 0, SEEK_END);
		const long size = std::ftell(f);
		std::fseek(f, 0, SEEK_SET);
		bool ok = size > static_cast<long>(sizeof(Header)) && size <= static_cast<long>(MAX_FILE);
		if (ok)
		{
			m_file.resize(static_cast<size_t>(size));
			ok = std::fread(m_file.data(), m_file.size(), 1, f) == 1;
		}
		std::fclose(f);
		if (!ok || !Look())
		{
			Close();
			return false;
		}
		return true;
	}

	bool Find(uint64_t low, uint64_t high, uint32_t length, uint32_t type, std::vector<uint32_t>& out)
	{
		auto it = std::lower_bound(m_entries.begin(), m_entries.end(), std::tie(high, low),
			[](const Entry& e, const std::tuple<const uint64_t&, const uint64_t&>& key) { return std::tie(e.high, e.low) < key; });
		for (; it != m_entries.end() && it->high == high && it->low == low; ++it)
		{
			if (it->length != length || (it->type_sum & 0xffu) != type)
				continue;
			const Block& block = m_blocks[it->block];
			m_words.resize(block.words);
			const size_t got = ZSTD_decompress_usingDDict(m_context, m_words.data(), m_words.size() * sizeof(uint32_t),
				m_file.data() + m_data + block.offset, block.bytes, m_dictionary);
			if (ZSTD_isError(got) || got != m_words.size() * sizeof(uint32_t))
				return false;
			out.assign(m_words.begin() + it->at, m_words.begin() + it->at + it->words);
			if (ForjaSpirvSuma(out.data(), out.size()) == it->type_sum >> 8)
				return true;
			out.clear();
			return false;
		}
		return false;
	}

private:
	std::vector<uint8_t> m_file;
	std::vector<Entry> m_entries;
	std::vector<Block> m_blocks;
	std::vector<uint32_t> m_words; // the last block undone
	size_t m_data = 0;
	uint64_t m_code = 0;
	ZSTD_DDict* m_dictionary = nullptr;
	ZSTD_DCtx* m_context = nullptr;

	bool Look()
	{
		Header header;
		std::memcpy(&header, m_file.data(), sizeof(header));
		if (header.magic != MAGIC || header.version != VERSION || header.entries == 0 || header.entries > 65536 || header.blocks == 0 ||
			header.blocks > header.entries || header.dictionary == 0 || header.dictionary > MAX_FILE)
			return false;
		const uint64_t entries = sizeof(Header), blocks = entries + uint64_t(header.entries) * sizeof(Entry),
			dictionary = blocks + uint64_t(header.blocks) * sizeof(Block), data = dictionary + header.dictionary;
		if (data >= m_file.size())
			return false;
		m_entries.resize(header.entries);
		std::memcpy(m_entries.data(), m_file.data() + entries, m_entries.size() * sizeof(Entry));
		m_blocks.resize(header.blocks);
		std::memcpy(m_blocks.data(), m_file.data() + blocks, m_blocks.size() * sizeof(Block));
		m_data = static_cast<size_t>(data);
		for (const Block& b : m_blocks)
		{
			if (b.bytes == 0 || uint64_t(b.offset) + b.bytes > m_file.size() - m_data || b.words == 0 || b.words > MAX_BLOCK_WORDS)
				return false;
		}
		for (size_t i = 0; i < m_entries.size(); i++)
		{
			const Entry& e = m_entries[i];
			if (e.block >= m_blocks.size() || e.words == 0 || uint64_t(e.at) + e.words > m_blocks[e.block].words)
				return false;
			if (i != 0 && std::tie(e.high, e.low) < std::tie(m_entries[i - 1].high, m_entries[i - 1].low))
				return false;
		}
		m_code = header.code;
		m_dictionary = ZSTD_createDDict(m_file.data() + dictionary, header.dictionary);
		m_context = ZSTD_createDCtx();
		return m_dictionary && m_context;
	}
};
