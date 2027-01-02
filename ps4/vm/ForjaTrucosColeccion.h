// SPDX-License-Identifier: GPL-3.0+
// Forja SX2 (661 in the app; Joseph, 2026-12-31: "los trucos no se detectan en Resident Evil, no funciona, y otros"): which files of the
// cheats' collection (PatchDownload.cpp, FetchCheats) are this game's, and which are not though their name says so.
//
// A memory cheat only works in the version it was made for: another country's has everything somewhere else. In xs1l3n7x's collection each
// game has one file, named after one of its versions, and most codes are the American one's whatever the name says. Measured 2026-12-31 against
// the games themselves: Bully's, The Warriors' and Tales of the Abyss' are right, and the ones of Black (Europe) are not: in its place of the
// code the game has another instruction. Resident Evil 4 (Europe) has two files, the first with the other version's addresses and the second,
// named only by the CRC, with its own; Forja fetched the first and stopped.
//
// Three of each four files say it themselves. They start with the hook of the cheat devices of the PS2, "9aaaaaaa vvvvvvvv": the instruction
// the game has at that address. If the game that is running has another one, those codes are not for it (Fits). So here:
//  - the files with the game's CRC, whatever serial is in their name, and also the ones whose CRC a spreadsheet spoiled;
//  - those of its serial with another CRC (a translated or modified disc), and those of the same title in another country, if they fit.
// Nothing of the console here: tools/trucos/prueba.cpp runs it on the PC.
#pragma once
#include "ForjaTrucos.h"

#include <functional>

namespace ForjaTrucos
{
	// The names of the collection's files in GitHub's list of them. It comes from the network: only names a game's file can have.
	inline std::vector<std::string> CollectionNames(const std::string& list)
	{
		std::vector<std::string> names;
		constexpr const char* start = "\"cheats/";
		for (size_t at = 0; (at = list.find(start, at)) != std::string::npos && names.size() < 20000;)
		{
			at += 8;
			const size_t end = list.find('"', at);
			if (end == std::string::npos)
				break;
			const size_t size = end - at;
			if (size < 8 || size > 64 || list.compare(end - 6, 6, ".pnach") != 0)
				continue;
			const std::string name = list.substr(at, size - 6);
			if (std::all_of(name.begin(), name.end(), [](char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '-' || c == '_' || c == '+' || c == '.'; }) &&
				name.find("..") == std::string::npos)
				names.push_back(name);
		}
		return names;
	}

	inline std::string NameSerial(const std::string& name)
	{
		const size_t split = name.find('_');
		return split == 10 && name[4] == '-' ? name.substr(0, split) : std::string();
	}

	// Whether a file's name has this CRC: written without its zeros in front, or as a number with an exponent ("9.83E+90" for 9830E087).
	inline bool NameHasCrc(const std::string& name, uint32_t crc)
	{
		const std::string text = name.substr(name.find('_') == std::string::npos ? 0 : name.find('_') + 1);
		uint32_t value = 0;
		if (text.size() >= 6 && ParseHex(text, value))
			return value == crc;
		if (text.find("E+") == std::string::npos)
			return false;
		char hex[16], number[32];
		std::snprintf(hex, sizeof(hex), "%08X", crc);
		const size_t e = std::string(hex).find('E');
		if (e == std::string::npos || e == 0 || e == 7 || std::string(hex).find_first_not_of("0123456789E") != std::string::npos || std::string(hex).find('E', e + 1) != std::string::npos)
			return false;
		std::snprintf(number, sizeof(number), "%.2E", std::strtod(hex, nullptr));
		return text == number;
	}

	enum class Fit { Yes, No, Unknown };
	using ReadWord = std::function<bool(uint32_t address, uint32_t& word)>;

	// Whether a file's codes are for the program that is running, by the hook it starts with.
	inline Fit Fits(const std::string& text, const ReadWord& read)
	{
		Fit fit = Fit::Unknown;
		unsigned lines = 0;
		for (size_t at = 0; (at = text.find("patch=", at)) != std::string::npos && lines < 8; lines++)
		{
			at += 6;
			const std::vector<std::string> parts = Split(text.substr(at, std::min(text.find('\n', at), text.size()) - at), ',');
			Line code{};
			uint32_t word = 0;
			if (parts.size() != 5 || parts[3] != "extended" || !ParseHex(parts[2], code.address) || !ParseHex(parts[4].substr(0, parts[4].find_first_of(" /")), code.value))
				continue;
			const uint32_t address = code.address & 0x0FFFFFFFu;
			// A call or a sum of two registers: what the hooks use. Zero in the memory: that part of the game is not there now.
			if ((code.address >> 28) != 0x9 || (address & 3) != 0 || address >= 0x02000000u || ((code.value >> 26) != 3 && code.value != 0x00832021u) ||
				!read(address, word) || word == 0)
				continue;
			if (word == code.value)
				return Fit::Yes;
			fit = Fit::No;
		}
		return fit;
	}

	struct Collected
	{
		std::string mine, other; // two .pnach: this game's, and the ones that say they are but are another version's
		unsigned cheats = 0, others = 0;
		std::string elsewhere; // the serial of another version of the game, whose codes aren't for this one
		bool failed = false; // a file that is there didn't come
	};

	// names: the collection's (CollectionNames), empty if the list didn't come. get: a file's text by its name. same_title: whether that
	// serial is the same game.
	inline Collected Collect(const std::vector<std::string>& names, const std::string& serial, uint32_t crc, const ReadWord& read,
		const std::function<bool(const std::string& name, std::string& text)>& get, const std::function<bool(const std::string& serial)>& same_title)
	{
		char hex[16];
		std::snprintf(hex, sizeof(hex), "%08X", crc);
		const std::string own = serial + "_" + hex;
		std::vector<std::string> exact, disc, title;
		if (names.empty())
			exact = {own, hex};
		for (const std::string& name : names)
		{
			const std::string its = NameSerial(name);
			if (NameHasCrc(name, crc))
				exact.insert(name == own ? exact.begin() : exact.end(), name);
			else if (!its.empty() && its == serial)
				disc.push_back(name);
			else if (!its.empty() && title.size() < 4 && same_title(its))
				title.push_back(name);
		}
		exact.resize(std::min<size_t>(exact.size(), 4));
		disc.resize(std::min<size_t>(disc.size(), 3));

		Collected all;
		struct Text
		{
			std::string text;
			Fit fit;
		};
		std::vector<Text> good, doubtful;
		const auto fetch = [&](const std::vector<std::string>& list, bool sure) {
			for (const std::string& name : list)
			{
				Text one{{}, Fit::Unknown};
				if (!get(name, one.text))
				{
					all.failed |= !names.empty();
					continue;
				}
				one.fit = Fits(one.text, read);
				if (one.fit == Fit::Yes || (sure && one.fit == Fit::Unknown))
					good.push_back(std::move(one));
				else if (sure || one.fit == Fit::Unknown)
					doubtful.push_back(std::move(one));
				else
					all.elsewhere = NameSerial(name);
			}
		};
		fetch(exact, true);
		fetch(disc, false);
		if (good.empty() || good[0].fit != Fit::Yes) // a file that fits is enough: the other countries' are another version's
			for (const std::string& name : title)
			{
				Text one{{}, Fit::Unknown};
				if (!get(name, one.text))
					all.failed = true;
				else if ((one.fit = Fits(one.text, read)) == Fit::Yes)
					good.push_back(std::move(one));
				else
					all.elsewhere = NameSerial(name);
			}
		std::stable_sort(good.begin(), good.end(), [](const Text& a, const Text& b) { return a.fit == Fit::Yes && b.fit != Fit::Yes; });
		std::set<std::string> seen;
		unsigned cheats = 0;
		for (const Text& one : good)
		{
			all.mine += CleanCollection(one.text, cheats, seen);
			all.cheats += cheats;
		}
		for (const Text& one : doubtful)
		{
			all.other += CleanCollection(one.text, cheats, seen);
			all.others += cheats;
		}
		return all;
	}

	// A game's name without what changes from one country's list to another's: only letters and numbers, lower case.
	inline std::string PlainTitle(const std::string& title)
	{
		std::string plain;
		int inside = 0;
		for (const char c : title)
		{
			inside += c == '[' || c == '(' ? 1 : 0;
			if (inside == 0 && std::isalnum(static_cast<unsigned char>(c)))
				plain += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
			inside -= (c == ']' || c == ')') && inside > 0 ? 1 : 0;
		}
		return plain;
	}
} // namespace ForjaTrucos
