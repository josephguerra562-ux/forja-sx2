// SPDX-License-Identifier: GPL-3.0+
#include "ForjaImportar.h"

#include <zlib.h>

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <dirent.h>
#include <fcntl.h>
#include <map>
#include <sys/stat.h>
#include <unistd.h>
#include <utility>

extern void ProbeLog(const char* format, ...);

namespace ForjaImportar
{
	namespace
	{
		using ForjaPartidas::Bytes;
		using ForjaPartidas::Fallo;

		std::string Extension(const std::string& name)
		{
			const size_t dot = name.find_last_of('.');
			std::string extension = dot == std::string::npos || dot == 0 ? std::string() : name.substr(dot + 1);
			std::transform(extension.begin(), extension.end(), extension.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
			return extension;
		}

		bool Inflate(const uint8_t* data, size_t size, Bytes& out)
		{
			uLongf length = static_cast<uLongf>(out.size());
			return uncompress(out.data(), &length, data, static_cast<uLong>(size)) == Z_OK && length == out.size();
		}

		// Nothing (and true) when there is no such file.
		bool ReadWhole(const std::string& path, size_t limit, Bytes& data)
		{
			data.clear();
			struct stat info{};
			if (stat(path.c_str(), &info) != 0)
				return errno == ENOENT;
			if (!S_ISREG(info.st_mode) || info.st_size < 0 || static_cast<unsigned long long>(info.st_size) > limit)
				return false;
			std::FILE* const file = std::fopen(path.c_str(), "rb");
			if (!file)
				return false;
			data.resize(static_cast<size_t>(info.st_size));
			const bool good = data.empty() || std::fread(data.data(), data.size(), 1, file) == 1;
			std::fclose(file);
			return good;
		}

		// To the disk, and read again.
		bool WriteWhole(const std::string& path, const Bytes& data)
		{
			std::FILE* const file = std::fopen(path.c_str(), "wb");
			if (!file)
				return false;
			bool good = std::fwrite(data.data(), data.size(), 1, file) == 1 && std::fflush(file) == 0 && fsync(fileno(file)) == 0;
			good = std::fclose(file) == 0 && good;
			Bytes again;
			good = good && ReadWhole(path, data.size(), again) && again == data;
			if (!good)
			{
				ProbeLog("Import save: writing %s failed (errno %d)\n", path.c_str(), errno);
				unlink(path.c_str());
			}
			return good;
		}

		void SyncCards()
		{
			const int folder = open(CardsFolder, O_RDONLY);
			if (folder >= 0)
			{
				fsync(folder);
				close(folder);
			}
		}

		// The card's copies that this made, the oldest first: by the number in their names (<prefix>000007-20261228-171203.bak), as the
		// console's clock can go back.
		std::vector<std::pair<unsigned, std::string>> Backups(const std::string& prefix)
		{
			std::vector<std::pair<unsigned, std::string>> mine;
			if (DIR* const dir = opendir(CardsFolder))
			{
				while (const dirent* const entry = readdir(dir))
				{
					const std::string name(entry->d_name);
					if (name.size() != prefix.size() + 26 || name.compare(0, prefix.size(), prefix) != 0 || !name.ends_with(".bak"))
						continue;
					const std::string number = name.substr(prefix.size(), 6);
					if (std::all_of(number.begin(), number.end(), [](unsigned char c) { return c >= '0' && c <= '9'; }) && name[prefix.size() + 6] == '-')
						mine.emplace_back(static_cast<unsigned>(std::strtoul(number.c_str(), nullptr, 10)), name);
				}
				closedir(dir);
			}
			std::sort(mine.begin(), mine.end());
			return mine;
		}

		// Of each card, since Forja was opened: how the last import left it, and the copies of it with something that didn't come from here (what
		// the player had, or what they played after an import). Many saves in a row never push those out.
		struct Session
		{
			bool imported = false;
			uLong left_as = 0;
			std::vector<std::string> played;
		};
		std::map<std::string, Session> s_sessions;

		uLong Sum(const Bytes& data) { return crc32(0, data.data(), static_cast<uInt>(data.size())); }
	} // namespace

	bool IsSaveName(const std::string& name)
	{
		static constexpr const char* known[] = {"psu", "max", "cbs", "sps", "xps", "psv", "ps2", "mc2", "vmc"};
		const std::string extension = Extension(name);
		return std::any_of(std::begin(known), std::end(known), [&extension](const char* k) { return extension == k; });
	}

	bool IsArchiveName(const std::string& name)
	{
		const std::string extension = Extension(name);
		return extension == "zip" || extension == "rar" || extension == "7z";
	}

	bool IsBackupName(const std::string& name, int& slot, unsigned& number, std::string& when)
	{
		int read = 0;
		unsigned card = 0, date = 0, hour = 0;
		if (std::sscanf(name.c_str(), "Mcd%3u.ps2.antes-de-importar-%6u-%8u-%6u.bak%n", &card, &number, &date, &hour, &read) != 4 ||
			read != static_cast<int>(name.size()) || card < 1 || card > 2)
			return false;
		slot = static_cast<int>(card) - 1;
		char text[32];
		std::snprintf(text, sizeof(text), "%04u-%02u-%02u  %02u:%02u", date / 10000, date / 100 % 100, date % 100, hour / 10000, hour / 100 % 100);
		when = text;
		return true;
	}

	Fallo Read(const std::string& path, std::vector<ForjaPartidas::Partida>& saves, bool& is_card)
	{
		saves.clear();
		is_card = false;
		Bytes data;
		if (!ReadWhole(path, ForjaPartidas::MaxFuente, data) || data.empty())
		{
			ProbeLog("Import save: cannot read %s (errno %d)\n", path.c_str(), errno);
			return Fallo::NoSeLee;
		}
		const size_t size = data.size();
		const Fallo result = ForjaPartidas::Leer(std::move(data), saves, is_card, Inflate);
		ProbeLog("Import save: %s, %zu bytes: result %d, %zu saves%s\n", path.c_str(), size, static_cast<int>(result), saves.size(),
			is_card ? " (a whole card)" : "");
		return result;
	}

	Card Look(const std::string& card, const std::string& folder)
	{
		Card seen;
		Bytes data;
		if (!ReadWhole(std::string(CardsFolder) + "/" + card, ForjaPartidas::MaxFuente, data))
			return seen;
		if (data.empty() || (data.size() == ForjaMcdFormat::Tamano8 && ForjaMcdFormat::EnBlanco(data)))
			data = ForjaMcdFormat::Ps2();
		if (!ForjaMcdRepair::Repair(data.data(), data.size(), [](uint32_t, uint32_t) {}).looked)
			return seen;
		if (ForjaPartidas::AMedias(data))
		{
			seen.fault = Fallo::AMedias;
			return seen;
		}
		ForjaPartidas::Tarjeta file_system;
		seen.good = file_system.Abrir(std::move(data));
		if (seen.good)
		{
			seen.free = file_system.Libre();
			seen.has = file_system.Tiene(folder);
		}
		return seen;
	}

	Fallo Import(const std::string& card, const ForjaPartidas::Partida& save, bool replace, const std::string& from, std::string& backup)
	{
		backup.clear();
		mkdir(CardsFolder, 0777);
		Bytes before, after;
		if (!ReadWhole(std::string(CardsFolder) + "/" + card, ForjaPartidas::MaxFuente, before))
			return Fallo::NoSeLee;
		// The PS2's dates are Japan's.
		const std::time_t now = std::time(nullptr), japan = now + 9 * 60 * 60;
		std::tm parts{};
		gmtime_r(&japan, &parts);
		const unsigned year = static_cast<unsigned>(parts.tm_year + 1900);
		const ForjaPartidas::Fecha today{0, static_cast<uint8_t>(std::min(parts.tm_sec, 59)), static_cast<uint8_t>(parts.tm_min),
			static_cast<uint8_t>(parts.tm_hour), static_cast<uint8_t>(parts.tm_mday), static_cast<uint8_t>(parts.tm_mon + 1),
			static_cast<uint8_t>(year), static_cast<uint8_t>(year >> 8)};
		const Fallo result = ForjaPartidas::Importar(before, save, replace, today, after);
		if (result != Fallo::Ninguno)
		{
			ProbeLog("Import save: %s into %s refused, result %d\n", save.carpeta.c_str(), card.c_str(), static_cast<int>(result));
			return result;
		}
		if (const Fallo put = Replace(card, before, after, from, backup); put != Fallo::Ninguno)
			return put;
		ProbeLog("Import save: %s (%zu files, %zu bytes) is in %s%s; the card of before: %s\n", save.carpeta.c_str(), save.archivos.size(),
			save.Tamano(), card.c_str(), replace ? ", replaced" : "", backup.empty() ? "there was none" : backup.c_str());
		return Fallo::Ninguno;
	}

	Fallo Replace(const std::string& card, const Bytes& before, const Bytes& after, const std::string& from, std::string& backup)
	{
		backup.clear();
		const std::string path = std::string(CardsFolder) + "/" + card;
		const std::time_t now = std::time(nullptr);
		// The card as it was, first; then the new one whole under another name, and it takes the card's in one step: switched off at any
		// moment, the player has either the card of before or the new one.
		const std::string prefix = card + ".antes-de-importar-";
		if (!before.empty())
		{
			std::tm local{};
			localtime_r(&now, &local);
			const std::vector<std::pair<unsigned, std::string>> older = Backups(prefix);
			char number[16], date[32];
			std::snprintf(number, sizeof(number), "%06u-", older.empty() ? 1u : std::min(older.back().first + 1, 999999u));
			std::strftime(date, sizeof(date), "%Y%m%d-%H%M%S", &local);
			backup = prefix + number + date + ".bak";
			if (!WriteWhole(std::string(CardsFolder) + "/" + backup, before))
			{
				backup.clear();
				return Fallo::NoSeEscribe;
			}
		}
		const std::string fresh = path + ".nuevo";
		bool done = WriteWhole(fresh, after);
		if (done && std::rename(fresh.c_str(), path.c_str()) != 0)
		{
			ProbeLog("Import save: renaming %s failed (errno %d)\n", fresh.c_str(), errno);
			unlink(fresh.c_str());
			done = false;
		}
		if (!done)
		{
			// The card is still the one of before: its copy would only take up the room that was missing.
			if (!backup.empty())
				unlink((std::string(CardsFolder) + "/" + backup).c_str());
			backup.clear();
			return Fallo::NoSeEscribe;
		}
		SyncCards();
		Session& session = s_sessions[card];
		if (!backup.empty() && (!session.imported || Sum(before) != session.left_as))
		{
			session.played.push_back(backup);
			if (session.played.size() > PlayedKept)
				session.played.erase(session.played.begin());
		}
		session.imported = true;
		session.left_as = Sum(after);
		std::vector<std::pair<unsigned, std::string>> kept = Backups(prefix);
		std::erase_if(kept, [&](const auto& copy) {
			return copy.second == backup || copy.second == from || std::find(session.played.begin(), session.played.end(), copy.second) != session.played.end();
		});
		for (size_t i = 0; i + (BackupsKept - 1) < kept.size(); i++)
			unlink((std::string(CardsFolder) + "/" + kept[i].second).c_str());
		return Fallo::Ninguno;
	}
} // namespace ForjaImportar
