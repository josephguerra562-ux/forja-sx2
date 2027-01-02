// SPDX-License-Identifier: GPL-3.0+
// Forja SX2 (661 in the app): the cheats' files on the PC, without a console or a game: which ones of the collection are a game's
// (ps4/vm/ForjaTrucosColeccion.h) and what is left of them (ps4/vm/ForjaTrucos.h). All the codes here are made up.
//   clang++ -std=c++20 -O1 -g -fsanitize=address,undefined -Ips4/vm tools/trucos/prueba.cpp -o prueba && ./prueba
// With a folder of .pnach files it says how many of them have cheats that can be used:  ./prueba <folder>
// And with a game's serial, its CRC and its 32 MB of memory, what the console would keep:  ./prueba <folder> <serial> <crc> <memory> [same title's serials]
#include "ForjaTrucosColeccion.h"

#include <cstring>
#include <filesystem>
#include <random>

using namespace ForjaTrucos;

static unsigned s_done = 0, s_bad = 0;
static void Check(bool good, const char* what)
{
	s_done++;
	if (!good)
	{
		s_bad++;
		std::printf("MAL: %s\n", what);
	}
}

static std::vector<uint8_t> s_memory;
static bool ReadMemory(uint32_t address, uint32_t& word)
{
	if (address + 4 > s_memory.size())
		return false;
	std::memcpy(&word, &s_memory[address], 4);
	return true;
}
static void Put(uint32_t address, uint32_t word) { std::memcpy(&s_memory[address], &word, 4); }

static std::string File(const char* hook, const char* name, const char* code)
{
	std::string text = "gametitle=Un juego\n\n";
	if (*hook)
		text += std::string("[Master]\nauthor=x\npatch=1,EE,") + hook + "\n\n";
	return text + "[" + name + "]\nauthor=x\n// nota\npatch=1,EE," + code + "\n";
}

static Collected Run(const std::map<std::string, std::string>& files, const std::string& serial, uint32_t crc, bool with_list, const std::string& same = {})
{
	std::vector<std::string> names;
	if (with_list)
		for (const auto& [name, text] : files)
			names.push_back(name);
	return Collect(names, serial, crc, ReadMemory,
		[&files](const std::string& name, std::string& text) {
			const auto it = files.find(name);
			if (it == files.end())
				return false;
			text = it->second;
			return true;
		},
		[&same](const std::string& of) { return same.find(of) != std::string::npos; });
}

static void Own()
{
	s_memory.assign(0x02000000, 0);
	Put(0x00200100, 0x0C0D1234); // the game's instructions
	Put(0x00200200, 0x00832021);
	const char* const good = "90200100,extended,0C0D1234";
	const char* const wrong = "90200200,extended,0C0D9999";
	const char* const far = "90300000,extended,0C0D1234"; // nothing in the memory there

	// The list of names
	const std::vector<std::string> names = CollectionNames("{\"tree\":[{\"path\":\"README.md\"},{\"path\": \"cheats/SLUS-00001_0A0B0C0D.pnach\"},{\"path\":\"cheats/12345678.pnach\"},"
		"{\"path\":\"cheats/../../x.pnach\"},{\"path\":\"cheats/a b.pnach\"},{\"path\":\"cheats/SLUS-00002_9.83E+90.pnach\"},{\"path\":\"cheats/.pnach\"},{\"path\":\"cheats/sub/AAAA.pnach\"},{\"path\":\"cheats/x.txt\"},{\"path\":\"cheats/");
	Check(names == std::vector<std::string>{"SLUS-00001_0A0B0C0D", "12345678", "SLUS-00002_9.83E+90"}, "the list's names");
	Check(CollectionNames("\"cheats/" + std::string(100000, 'A') + ".pnach\"").empty() && CollectionNames("").empty(), "the list: too long, empty");

	Check(NameHasCrc("SLUS-00001_0A0B0C0D", 0x0A0B0C0D) && !NameHasCrc("SLUS-00001_0A0B0C0D", 0x0A0B0C0E), "a CRC");
	Check(NameHasCrc("SLUS-00001_A0B0C0D", 0x0A0B0C0D) && NameHasCrc("12345678", 0x12345678), "a CRC without its zero, and one alone");
	Check(NameHasCrc("SLUS-00001_9.83E+90", 0x9830E087) && NameHasCrc("SLUS-00001_9.83E+90", 0x0983E088) && !NameHasCrc("SLUS-00001_9.83E+90", 0x9840E087), "a CRC as a number");
	Check(!NameHasCrc("SLUS-00001_", 0) && !NameHasCrc("", 0) && !NameHasCrc("SLUS-00001_123", 0x123), "a CRC that isn't one");
	Check(NameSerial("SLUS-00001_0A0B0C0D") == "SLUS-00001" && NameSerial("0A0B0C0D").empty() && NameSerial("_").empty(), "a serial");

	Check(Fits(File(good, "a", "20300000,extended,00000001"), ReadMemory) == Fit::Yes, "the hook fits");
	Check(Fits(File(wrong, "a", "20300000,extended,00000001"), ReadMemory) == Fit::No, "the hook is another version's");
	Check(Fits(File(far, "a", "20300000,extended,00000001"), ReadMemory) == Fit::Unknown, "the hook's place isn't loaded");
	Check(Fits(File("", "a", "20300000,extended,00000001"), ReadMemory) == Fit::Unknown, "no hook");
	Check(Fits(File("90200102,extended,0C0D9999", "a", "9FFFFFFC,extended,0C0D9999"), ReadMemory) == Fit::Unknown, "a hook out of its place");
	Check(Fits(File("90200100,extended,12345678", "a", "20300000,extended,00000001"), ReadMemory) == Fit::Unknown, "an encrypted code isn't a hook");

	// Resident Evil 4's case: the first file is another version's and the second, named by the CRC, is this one's
	const std::string a = File(wrong, "Vida", "20300000,extended,00000001"), b = File("", "Vida", "20300100,extended,00000002");
	Collected all = Run({{"SLES-00001_11223344", a}, {"11223344", b}}, "SLES-00001", 0x11223344, true);
	Check(all.cheats == 1 && all.others == 1 && all.mine.find("20300100") != std::string::npos && all.other.find("[Vida (2)]") != std::string::npos, "two files, one of another version");
	all = Run({{"SLES-00001_11223344", a}, {"11223344", b}}, "SLES-00001", 0x11223344, false);
	Check(all.cheats == 1 && all.others == 1 && !all.failed, "the same without the list");
	// The file that fits goes first
	all = Run({{"11223344", File("", "Vida", "20300100,extended,00000002")}, {"SLES-00001_11223344", File(good, "Vida", "20300000,extended,00000001")}}, "SLES-00001", 0x11223344, true);
	Check(all.cheats == 2 && all.mine.find("20300000") < all.mine.find("20300100") && all.mine.find("[Vida (2)]") != std::string::npos, "two of this version");
	// The other country's file has this version's codes; and when it doesn't, it isn't used
	all = Run({{"SLES-00001_11223344", File(good, "Vida", "20300000,extended,00000001")}}, "SLUS-00001", 0x55667788, true, "SLES-00001");
	Check(all.cheats == 1 && all.others == 0 && all.elsewhere.empty(), "the other country's file fits");
	all = Run({{"SLES-00001_11223344", a}}, "SLUS-00001", 0x55667788, true, "SLES-00001");
	Check(all.cheats == 0 && all.others == 0 && all.elsewhere == "SLES-00001" && !all.failed, "the other country's file doesn't");
	all = Run({{"SLES-00001_11223344", b}}, "SLUS-00001", 0x55667788, true, "SLES-00001");
	Check(all.cheats == 0 && all.others == 0 && all.elsewhere == "SLES-00001", "the other country's file, not known");
	// A translated disc: its serial with another CRC
	all = Run({{"SLUS-00001_11223344", File(good, "Vida", "20300000,extended,00000001")}}, "SLUS-00001", 0x55667788, true);
	Check(all.cheats == 1 && all.others == 0, "a modified disc, and it fits");
	all = Run({{"SLUS-00001_11223344", b}}, "SLUS-00001", 0x55667788, true);
	Check(all.cheats == 0 && all.others == 1, "a modified disc, not known: apart");
	// Another serial with the same CRC, and none at all
	all = Run({{"SLES-00009_11223344", b}}, "SLES-00001", 0x11223344, true);
	Check(all.cheats == 1, "the same program with another serial");
	all = Run({{"SLES-00009_AABBCCDD", b}}, "SLES-00001", 0x11223344, true);
	Check(all.cheats + all.others == 0 && !all.failed && all.elsewhere.empty(), "none");
	Check(Run({}, "SLES-00001", 0x11223344, false).cheats == 0, "nothing came");

	// What is left of a file
	unsigned cheats = 0;
	std::string out = CleanCollection("patch=1,EE,00300000,word,00000005\npatch=0,EE,20300004,short,00000006\n[A]\npatch=1,EE,D0300000,extended,00000001\n[A]\npatch=1,EE,20300004,extended,00000007\n[B]\npatch=1,EE,A0200000,extended,03E00008\n", cheats);
	Check(cheats == 3 && out.find("[(sin nombre)]\npatch=1,EE,20300000,extended,00000005\npatch=1,EE,10300004,extended,00000006\n") != std::string::npos &&
			  out.find("[A]\npatch=1,EE,D0300000,extended,00000001\npatch=1,EE,20300004,extended,00000007\n") != std::string::npos && out.find("[B]\npatch=1,EE,20200000") != std::string::npos,
		"simple lines, a cheat in two groups, and A");
	CleanCollection("[A]\npatch=1,EE,02300000,word,00000005\n[B]\npatch=1,IOP,00300000,word,00000005\n[C]\npatch=1,EE,D0300000,extended,00000001\n[D]\npatch=1,EE,2A300000,extended,00000001\n[E]\npatch=1,EE,00300000,bytes,00\n", cheats);
	Check(cheats == 0, "out of the memory, the IOP, half a condition, encrypted, bytes");
	Check(PlainTitle("Resident Evil 4 [Disc 1] (Demo)") == "residentevil4" && PlainTitle("The Warriors") == PlainTitle("the warriors") && PlainTitle("]))[[((").empty(), "a title");
}

// Anything at all: none of it may read out of place, and what comes out has to go in again as it is.
static void Hostile()
{
	std::mt19937 random(661);
	const std::string pieces[] = {"[", "]", "patch=", "1,EE,", "extended,", "word,", "\n", "\r", "//", "=", ",", "\"cheats/", ".pnach\"", "SLUS-00001_", "9.83E+90", "D0000000", "60000000", "4FFFFFFF", "FFFFFFFF",
		"00000000", "20300000", "90200100", "0C0D1234", "{", "}", "\\", "|", std::string(1, '\0'), "\xC3\xA9", "\xFF"};
	for (int i = 0; i < 60000; i++)
	{
		std::string text;
		for (unsigned n = random() % 60; n > 0; n--)
			text += random() % 8 ? pieces[random() % std::size(pieces)] : std::string(1, static_cast<char>(random()));
		unsigned cheats = 0, again = 0;
		const std::string out = CleanCollection(text, cheats);
		CleanCollection(out, again);
		if (cheats != again)
		{
			Check(false, "what comes out goes in again");
			return;
		}
		Fits(text, ReadMemory);
		CollectionNames(text);
		NameHasCrc(text, random());
		NameSerial(text);
		PlainTitle(text);
	}
	Check(true, "60000 files of anything");
}

int main(int count, char** args)
{
	if (count < 2)
	{
		Own();
		Hostile();
		std::printf("%u pruebas, %u mal\n", s_done, s_bad);
		return s_bad != 0;
	}
	std::vector<std::string> names;
	for (const auto& entry : std::filesystem::directory_iterator(args[1]))
		if (entry.path().extension() == ".pnach")
			names.push_back(entry.path().stem().string());
	std::sort(names.begin(), names.end());
	const auto get = [args](const std::string& name, std::string& text) {
		text = ReadFile(std::string(args[1]) + "/" + name + ".pnach");
		return !text.empty();
	};
	if (count < 5)
	{
		unsigned with = 0, all = 0, cheats = 0;
		for (const std::string& name : names)
		{
			std::string text;
			get(name, text);
			CleanCollection(text, cheats);
			with += cheats > 0;
			all += cheats;
			if (cheats == 0)
				std::printf("ninguno: %s\n", name.c_str());
		}
		std::printf("%zu archivos, %u con trucos, %u trucos\n", names.size(), with, all);
		return 0;
	}
	const std::string memory = ReadFile(args[4]), same = count > 5 ? args[5] : "";
	s_memory.assign(memory.begin(), memory.end());
	const Collected all = Collect(names, args[2], static_cast<uint32_t>(std::strtoul(args[3], nullptr, 16)), ReadMemory, get, [&same](const std::string& of) { return same.find(of) != std::string::npos; });
	std::printf("%s %s: %u de esta version, %u de otra, otra version en \"%s\"\n", args[2], args[3], all.cheats, all.others, all.elsewhere.c_str());
	return 0;
}
