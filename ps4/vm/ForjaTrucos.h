// SPDX-License-Identifier: GPL-3.0+
// Forja SX2 (556 in the app; Joseph, 2026-12-28: "vuelvas a agregar el tema de los trucos"): the button codes a game already has, from
// resources/trucos.ini (or the settings center's copy), by groups. main.cpp offers them in L3+R3 > Extras > Trucos and presses the chosen
// one's buttons for the player. The file's format is at its top. Nothing of the console here: herramientas can compile it on the PC.
// 557 (Joseph: "se puede descargar para todos los juegos y que puedan poner sus propios trucos"): and the memory codes, what a collection's
// .pnach needs before PCSX2 reads it (CleanCollection), and what the player writes with the console's keyboard (ParseOwn, AddOwn, RemoveOwn).
#pragma once
#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace ForjaTrucos
{
	struct Cheat
	{
		std::string name, english;
		std::vector<const char*> buttons; // as AutotestSetButton's names
		bool stays = false; // "fijo": it may stay in the saved game
	};
	struct Group
	{
		std::string name, english;
		std::vector<Cheat> cheats;
	};

	inline std::string Trim(const std::string& text)
	{
		const size_t start = text.find_first_not_of(" \t\r\n");
		return start == std::string::npos ? std::string() : text.substr(start, text.find_last_not_of(" \t\r\n") - start + 1);
	}

	inline std::vector<std::string> Split(const std::string& text, char separator)
	{
		std::vector<std::string> parts;
		size_t start = 0;
		for (size_t end; (end = text.find(separator, start)) != std::string::npos; start = end + 1)
			parts.push_back(Trim(text.substr(start, end - start)));
		parts.push_back(Trim(text.substr(start)));
		return parts;
	}

	// "R1 R2 L1 X" into the buttons' names; false with one it does not know, none, or more than 40.
	inline bool ParseButtons(const std::string& text, std::vector<const char*>& buttons)
	{
		static constexpr const char* names[][2] = {{"U", "up"}, {"D", "down"}, {"L", "left"}, {"R", "right"}, {"X", "cross"}, {"O", "circle"},
			{"S", "square"}, {"T", "triangle"}, {"L1", "l1"}, {"L2", "l2"}, {"R1", "r1"}, {"R2", "r2"}};
		buttons.clear();
		for (const std::string& part : Split(text, ' '))
		{
			if (part.empty())
				continue;
			const char* found = nullptr;
			for (const auto& name : names)
				if (part == name[0])
					found = name[1];
			if (!found || buttons.size() >= 40)
				return false;
			buttons.push_back(found);
		}
		return !buttons.empty();
	}

	// The groups of the game with this serial, empty without any. A line it does not understand is left out.
	inline std::vector<Group> Read(const char* path, const std::string& serial)
	{
		std::vector<Group> groups;
		std::FILE* file = serial.empty() ? nullptr : std::fopen(path, "r");
		if (!file)
			return groups;
		bool mine = false;
		size_t current = 0; // the group the next cheats go to, plus one; one named again goes on (the player's file, 557)
		char buffer[512];
		while (std::fgets(buffer, sizeof(buffer), file))
		{
			const std::string line = Trim(buffer);
			if (line.empty() || line[0] == ';' || line[0] == '#')
				continue;
			if (line[0] == '[')
			{
				mine = false;
				continue;
			}
			const size_t equals = line.find('=');
			if (equals == std::string::npos)
				continue;
			const std::string key = Trim(line.substr(0, equals)), value = Trim(line.substr(equals + 1));
			if (key == "juegos")
			{
				for (const std::string& game : Split(value, ','))
					mine |= game == serial;
				continue;
			}
			const std::vector<std::string> parts = Split(value, '|');
			if (!mine || parts.size() < 2 || parts[0].empty() || parts[1].empty())
				continue;
			if (key == "grupo")
			{
				for (current = 1; current <= groups.size() && groups[current - 1].name != parts[0]; current++)
					;
				if (current > groups.size() && groups.size() < 32)
					groups.push_back({parts[0], parts[1], {}});
				else if (current > groups.size())
					current = 0;
			}
			else if (key == "truco" && parts.size() >= 3 && current > 0 && groups[current - 1].cheats.size() < 64)
			{
				Cheat cheat{parts[0], parts[1], {}, parts.size() > 3 && parts[3] == "fijo"};
				if (ParseButtons(parts[2], cheat.buttons))
					groups[current - 1].cheats.push_back(std::move(cheat));
			}
		}
		std::fclose(file);
		std::erase_if(groups, [](const Group& group) { return group.cheats.empty(); });
		return groups;
	}

	// 557: a memory code's lines, PS2rd's and CodeBreaker's unencrypted ("RAW") format, PCSX2's "extended" patches.
	struct Line
	{
		uint32_t address, value;
	};

	// Whether PCSX2 can run these lines (Patch.cpp, handle_extended_t) without touching anything but the PS2's 32 MB, and whether they end
	// where the code ends: one that stops half way (a condition with nothing after it, a fill without its second line) would take the next
	// cheat's lines for its own. An encrypted code, which looks the same, almost never passes.
	inline bool Sound(const std::vector<Line>& lines)
	{
		const auto in_ram = [](uint32_t address) { return (address & 0x0FFFFFFFu) < 0x02000000u; };
		for (size_t i = 0; i < lines.size(); i++)
		{
			const uint32_t address = lines[i].address, value = lines[i].value;
			const size_t left = lines.size() - i - 1;
			switch (address >> 28)
			{
				case 0x0:
				case 0x1:
				case 0x2:
				case 0x7:
					if (!in_ram(address))
						return false;
					break;
				case 0x3:
					if (value >= 0x02000000u || (address >> 20) > 0x305u)
						return false;
					if ((address >> 20) >= 0x304u && (left < 1 || ++i == 0))
						return false;
					break;
				case 0x4: // a fill: count and step here, the first value and what it grows by in the next line
					if (left < 1 || !in_ram(address) || (address & 0x0FFFFFFFu) + static_cast<uint64_t>(value >> 16) * (value & 0xFFFFu) * 4 > 0x02000000u)
						return false;
					i++;
					break;
				case 0x5: // a copy: the destination in the next line
					if (left < 1 || !in_ram(address) || value > 0x100000u || lines[i + 1].address >= 0x02000000u)
						return false;
					i++;
					break;
				case 0x6: // through pointers: how many in the next line, with the first one's offset, and two more in each line after it
				{
					if (left < 1 || !in_ram(address))
						return false;
					const size_t pointers = std::max<size_t>(lines[i + 1].address & 0xFFFFu, 1), more = pointers / 2;
					if (pointers > 16 || left < 1 + more)
						return false;
					i += 1 + more;
					break;
				}
				case 0xD: // conditions: how many lines they skip
				case 0xE:
				{
					const uint32_t where = (address >> 28) == 0xD ? address : value;
					const uint32_t skip = std::max<uint32_t>((address >> 28) == 0xD ? value >> 24 : (address >> 16) & 0xFFu, 1);
					if (!in_ram(where) || skip > left)
						return false;
					break;
				}
				default:
					return false;
			}
		}
		return !lines.empty();
	}

	// A name that a .pnach's [group] and the player's profile can hold.
	inline std::string CleanName(const std::string& text)
	{
		std::string name;
		for (const char c : text)
		{
			if (c == '{' || c == '}' || static_cast<unsigned char>(c) < 0x20)
				continue;
			name += c == '[' ? '(' : c == ']' ? ')' : c == '\\' || c == '|' ? '/' : c;
			if (name.size() >= 2 && name.compare(name.size() - 2, 2, "//") == 0) // "//" is a comment there
				name.pop_back();
		}
		name = Trim(name);
		if (name.size() > 90)
		{
			size_t cut = 90;
			while (cut > 0 && (static_cast<unsigned char>(name[cut]) & 0xC0) == 0x80) // not in the middle of a letter
				cut--;
			name = Trim(name.substr(0, cut));
		}
		return name;
	}

	inline bool ParseHex(const std::string& text, uint32_t& value)
	{
		if (text.empty() || text.size() > 8)
			return false;
		for (const char c : text)
			if (!std::isxdigit(static_cast<unsigned char>(c)))
				return false;
		value = static_cast<uint32_t>(std::strtoul(text.c_str(), nullptr, 16));
		return true;
	}

	inline std::string PatchLines(const std::vector<Line>& lines)
	{
		std::string text;
		char buffer[64];
		for (const Line& line : lines)
		{
			std::snprintf(buffer, sizeof(buffer), "patch=1,EE,%08X,extended,%08X\n", line.address, line.value);
			text += buffer;
		}
		return text;
	}

	// A collection's .pnach as PCSX2 needs it. xs1l3n7x's (measured 2026-12-28 on 144 of its games) has one [group] for each line of a code:
	// 11897 groups for 9226 cheats, and PCSX2 keeps only the first group of each name, so half a cheat was left. Here the groups in a row with
	// one name are one cheat again; one that comes back later is another ("Name (2)"); the lines that hook a cheat device in, which an
	// emulator doesn't need, go; and a cheat PCSX2 can't run (Sound) goes whole. `cheats` gets how many there are.
	// 661: the lines written the simple way (byte, short, word) too, and A, CodeBreaker's 32 bits written once, which is how two games choose
	// their language. `seen`: the names already taken by the game's other files, since PCSX2 keeps one cheat of each name.
	constexpr const char* NoName = "(sin nombre)"; // the lines before any [group], as Patch.cpp calls them
	inline std::string CleanCollection(const std::string& text, unsigned& cheats, std::set<std::string>& seen)
	{
		cheats = 0;
		std::string out, name = NoName, author;
		std::vector<Line> lines;
		std::map<std::string, unsigned> repeated;
		bool bad = false;
		const auto finish = [&]() {
			if (!name.empty() && !bad && Sound(lines) && cheats < 3000)
			{
				std::string unique = name;
				unsigned& times = repeated[name];
				while (!seen.insert(unique).second)
					unique = name + " (" + std::to_string(++times + 1) + ")";
				out += "[" + unique + "]\n" + (author.empty() ? "" : "author=" + author + "\n") + PatchLines(lines) + "\n";
				cheats++;
			}
			lines.clear();
			bad = false;
		};
		for (size_t start = 0; start < text.size();)
		{
			const size_t end = std::min(text.find('\n', start), text.size());
			std::string line = Trim(text.substr(start, end - start));
			start = end + 1;
			line = Trim(line.substr(0, line.find("//")));
			if (line.empty())
				continue;
			if (line.front() == '[' && line.back() == ']')
			{
				const std::string next = CleanName(line.substr(1, line.size() - 2));
				if (next != name)
				{
					finish();
					name = next;
					author.clear();
				}
				continue;
			}
			const size_t equals = line.find('=');
			if (equals == std::string::npos)
				continue;
			const std::string key = Trim(line.substr(0, equals)), value = Trim(line.substr(equals + 1));
			if (key == "author")
				author = value.substr(0, 80);
			else if (key == "patch")
			{
				const std::vector<std::string> parts = Split(value, ',');
				Line code{};
				if (parts.size() != 5 || parts[1] != "EE" || !ParseHex(parts[2], code.address) || !ParseHex(parts[4], code.value))
				{
					bad = true;
					continue;
				}
				if (const int size = parts[3] == "byte" ? 0 : parts[3] == "short" ? 1 : parts[3] == "word" ? 2 : -1; size >= 0)
				{
					bad |= (code.address & 0x1FFFFFFFu) >= 0x02000000u;
					code.address = (code.address & 0x01FFFFFFu) | static_cast<uint32_t>(size) << 28;
				}
				else if (parts[3] != "extended")
					bad = true;
				else if (lines.empty() && ((code.address >> 28) == 0x9 || (code.address >> 28) == 0xF))
					continue; // the hook
				else if ((code.address >> 28) == 0xA && (code.address & 0x0FFFFFFFu) < 0x02000000u)
					code.address = (code.address & 0x01FFFFFFu) | 0x20000000u;
				lines.push_back(code);
			}
		}
		finish();
		return out;
	}
	inline std::string CleanCollection(const std::string& text, unsigned& cheats)
	{
		std::set<std::string> seen;
		return CleanCollection(text, cheats, seen);
	}

	// What the player wrote with the keyboard: a code's buttons, or a memory code's pairs of eight digits. False if it is neither.
	inline bool ParseOwn(const std::string& text, std::vector<const char*>& buttons, std::vector<Line>& lines)
	{
		std::string plain;
		for (const char c : text)
			plain += c == ',' || c == '+' || c == ';' || c == '-' || c == '\n' || c == '\r' || c == '\t' ? ' ' : static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
		std::vector<std::string> words;
		for (const std::string& word : Split(plain, ' '))
			if (!word.empty() && word != "PATCH=1" && word != "PATCH=0" && word != "EE" && word != "EXTENDED") // a .pnach's line, whole
				words.push_back(word);
		buttons.clear();
		lines.clear();
		uint32_t number = 0;
		if (!words.empty() && words[0].size() == 8 && ParseHex(words[0], number))
		{
			for (size_t i = 0; i + 1 < words.size(); i += 2)
			{
				Line line{};
				if (words[i].size() != 8 || words[i + 1].size() != 8 || !ParseHex(words[i], line.address) || !ParseHex(words[i + 1], line.value))
					return false;
				lines.push_back(line);
			}
			return words.size() % 2 == 0 && Sound(lines);
		}
		static constexpr const char* also[][2] = {{"ARRIBA", "U"}, {"ABAJO", "D"}, {"IZQUIERDA", "L"}, {"DERECHA", "R"}, {"UP", "U"}, {"DOWN", "D"},
			{"LEFT", "L"}, {"RIGHT", "R"}, {"EQUIS", "X"}, {"CROSS", "X"}, {"CIRCULO", "O"}, {"CIRCLE", "O"}, {"C", "O"}, {"0", "O"},
			{"CUADRADO", "S"}, {"SQUARE", "S"}, {"TRIANGULO", "T"}, {"TRIANGLE", "T"}};
		std::string codes;
		for (const std::string& word : words)
		{
			std::string code = word;
			for (const auto& name : also)
				if (word == name[0])
					code = name[1];
			codes += code + " ";
		}
		return ParseButtons(codes, buttons);
	}

	inline std::string ReadFile(const std::string& path, size_t most = ~size_t{0})
	{
		std::string text;
		if (std::FILE* file = std::fopen(path.c_str(), "rb"))
		{
			char buffer[4096];
			for (size_t got; text.size() < most && (got = std::fread(buffer, 1, sizeof(buffer), file)) > 0;)
				text.append(buffer, got);
			std::fclose(file);
		}
		return text;
	}

	inline bool WriteFile(const std::string& path, const std::string& text)
	{
		const std::string part = path + ".tmp";
		std::FILE* file = std::fopen(part.c_str(), "wb");
		bool written = file && std::fwrite(text.data(), 1, text.size(), file) == text.size();
		written = file && std::fclose(file) == 0 && written;
		if (written && std::rename(part.c_str(), path.c_str()) == 0)
			return true;
		std::remove(part.c_str());
		return false;
	}

	// The names of the [groups] of a .pnach.
	inline std::vector<std::string> GroupNames(const std::string& text)
	{
		std::vector<std::string> names;
		for (const std::string& line : Split(text, '\n'))
			if (line.size() > 2 && line.front() == '[' && line.back() == ']')
				names.push_back(line.substr(1, line.size() - 2));
		return names;
	}

	// The player's own: button codes as trucos.ini's (a block each, by serial), memory codes as a .pnach.
	inline bool AddOwnButtons(const std::string& path, const std::string& serial, const std::string& name, const std::vector<const char*>& buttons)
	{
		static constexpr const char* names[][2] = {{"U", "up"}, {"D", "down"}, {"L", "left"}, {"R", "right"}, {"X", "cross"}, {"O", "circle"},
			{"S", "square"}, {"T", "triangle"}, {"L1", "l1"}, {"L2", "l2"}, {"R1", "r1"}, {"R2", "r2"}};
		std::string codes;
		for (const char* button : buttons)
			for (const auto& known : names)
				if (std::string(button) == known[1])
					codes += std::string(" ") + known[0];
		return WriteFile(path, ReadFile(path) + "\n[" + serial + "]\njuegos = " + serial + "\ngrupo = Míos, de botones | Mine, buttons\ntruco = " + name +
		                           " | " + name + " |" + codes + "\n");
	}

	inline bool RemoveOwnButtons(const std::string& path, const std::string& serial, const std::string& name)
	{
		std::string out;
		bool mine = false, removed = false;
		for (const std::string& line : Split(Trim(ReadFile(path)), '\n'))
		{
			const size_t equals = line.find('=');
			const std::string key = Trim(line.substr(0, equals)), value = equals == std::string::npos ? "" : Trim(line.substr(equals + 1));
			if (key == "juegos")
				mine = value == serial;
			if (!removed && mine && key == "truco" && Split(value, '|')[0] == name)
				removed = true;
			else
				out += line + "\n";
		}
		return removed && WriteFile(path, out);
	}

	inline bool RemoveOwnMemory(const std::string& path, const std::string& name)
	{
		std::string out;
		bool inside = false, removed = false;
		for (const std::string& line : Split(Trim(ReadFile(path)), '\n'))
		{
			if (line.size() > 2 && line.front() == '[' && line.back() == ']')
				inside = line.substr(1, line.size() - 2) == name;
			removed |= inside;
			if (!inside)
				out += line + "\n";
		}
		return removed && WriteFile(path, out);
	}
} // namespace ForjaTrucos
