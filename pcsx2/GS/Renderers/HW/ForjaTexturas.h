// SPDX-License-Identifier: GPL-3.0+
// Forja SX2, 625 in the app (asked for by the players, 2026-12-31): PCSX2's texture packs, with their own row in L3+R3 > Imagen. Where a game's pack is, whatever
// the case of its folders' names; how much of it may be in memory at once; and what the menu says of it.
// PCSX2 keeps every replacement it reads in memory until the game changes: on the PS4 the app's memory for that is what is left of 512 MB (the
// players' games reach 354-488), and a 2048x2048 one is 16 MB. Here a copy goes away as soon as the GPU has it, what doesn't fit waits for its
// turn, and with the GPU's share full the rest of the game keeps its own textures. Nothing of this may close the app.
#pragma once

#include "common/FileSystem.h"
#include "common/Path.h"
#include "common/Pcsx2Types.h"

#include <atomic>
#include <string>
#include <string_view>

namespace ForjaTexturas
{
	constexpr u64 MB = 1024 * 1024;
	constexpr u64 kCopies = 48 * MB; // read from the files and not on the GPU yet, all together
	constexpr u64 kOne = 64 * MB; // the biggest single one (4096x4096)
	constexpr u32 kMostSide = 8192;
	constexpr u64 kPerFrame = 24 * MB; // handed to the GPU in one frame: the rest in the next ones
	constexpr u64 kGpu = 1024 * MB; // all the ones on the GPU
	constexpr u64 kKeepFree = 384 * MB; // and always this much left to the console, for the game's own picture

	struct State
	{
		std::atomic<u32> found{0}; // usable files of the running game's pack, while it is on
		std::atomic<u32> shown{0}; // the ones that got to the GPU
		std::atomic<u32> failed{0}; // broken, or not a kind of PNG or DDS it reads
		std::atomic<u32> too_big{0};
		std::atomic<u32> no_room{0}; // left out because the GPU's share was full, or the memory ran out
		std::atomic<u64> gpu_bytes{0};
		void Clear()
		{
			for (std::atomic<u32>* const n : {&found, &shown, &failed, &too_big, &no_room})
				n->store(0, std::memory_order_relaxed);
			gpu_bytes.store(0, std::memory_order_relaxed);
		}
	};
	inline State g_state;

	inline char Low(char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c; }
	inline bool SameName(std::string_view a, std::string_view b)
	{
		if (a.size() != b.size())
			return false;
		for (size_t i = 0; i < a.size(); i++)
			if (Low(a[i]) != Low(b[i]))
				return false;
		return true;
	}

	// The folder `name` in `dir`: as it is written, or in another case ("slus-20946", "Replacements"). Empty: there isn't one.
	inline std::string Folder(const std::string& dir, std::string_view name)
	{
		std::string exact = Path::Combine(dir, name);
		if (FileSystem::DirectoryExists(exact.c_str()))
			return exact;
		FileSystem::FindResultsArray all;
		if (FileSystem::FindFiles(dir.c_str(), "*", FILESYSTEM_FIND_FOLDERS | FILESYSTEM_FIND_HIDDEN_FILES, &all))
			for (const FILESYSTEM_FIND_DATA& fd : all)
				if (SameName(Path::GetFileName(fd.FileName), name))
					return fd.FileName;
		return {};
	}

	// The running game's pack: textures/<SERIAL>/replacements, or textures/<SERIAL> itself when the images were copied without that folder, or with
	// one more around it. Empty: this game has none.
	inline std::string PackFolder(const std::string& textures, const std::string& serial)
	{
		if (serial.empty())
			return {};
		const std::string game = Folder(textures, serial);
		if (game.empty())
			return {};
		std::string pack = Folder(game, "replacements");
		return pack.empty() ? game : pack;
	}

	// What PCSX2 saved of the game itself ("dumps") isn't part of the pack.
	inline bool IsDump(std::string_view file, std::string_view pack)
	{
		file.remove_prefix(file.size() < pack.size() ? file.size() : pack.size());
		for (size_t at = 0; at < file.size();)
		{
			const size_t start = file.find_first_not_of("/\\", at);
			if (start == std::string_view::npos)
				return false;
			const size_t end = file.find_first_of("/\\", start);
			if (end == std::string_view::npos)
				return false; // the file's own name
			if (SameName(file.substr(start, end - start), "dumps"))
				return true;
			at = end;
		}
		return false;
	}

	struct Count
	{
		u32 files = 0, usable = 0;
	};
	Count CountPack(const std::string& pack); // GSTextureReplacements.cpp: its files, and the ones with the name of a texture

	// How much memory a file needs once read, from its first bytes: 0, it isn't a PNG or a DDS (its reader says so).
	inline u64 BytesNeeded(const u8* head, size_t head_size, u64 file_size, u32* width, u32* height)
	{
		*width = *height = 0;
		const auto big = [&](size_t at) { return (u32{head[at]} << 24) | (u32{head[at + 1]} << 16) | (u32{head[at + 2]} << 8) | head[at + 3]; };
		const auto little = [&](size_t at) { return (u32{head[at + 3]} << 24) | (u32{head[at + 2]} << 16) | (u32{head[at + 1]} << 8) | head[at]; };
		if (head_size >= 24 && head[0] == 0x89 && head[1] == 'P' && head[2] == 'N' && head[3] == 'G')
		{
			*width = big(16);
			*height = big(20);
			return u64{*width} * *height * 4;
		}
		if (head_size >= 20 && head[0] == 'D' && head[1] == 'D' && head[2] == 'S' && head[3] == ' ')
		{
			*height = little(12);
			*width = little(16);
			return file_size + file_size / 3; // as it is in the file; one without alpha gets it
		}
		return 0;
	}
} // namespace ForjaTexturas
