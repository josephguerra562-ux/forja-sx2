// SPDX-License-Identifier: GPL-3.0+
// Forja SX2 (565 in the app; players asked for it: "¿se pueden poner save data?"): Memoria o USB > Importar una partida. The files' side of
// it: the saves of a file (ForjaPartidas.h reads them) and the player's card, which is only changed once its copy is on the disk.
// Only with no game open: a game has its cards in its own memory and would write over the new one.
#pragma once

#include "SIO/Memcard/ForjaPartidas.h"

#include <cstddef>
#include <string>
#include <vector>

namespace ForjaImportar
{
	inline constexpr const char* CardsFolder = "/data/ForjaSX2/memcards";
	inline constexpr const char* DropFolder = "/data/ForjaSX2/partidas"; // for those who bring them by FTP
	inline constexpr size_t BackupsKept = 10; // of each card, the last ones (8 MB each); five were few for who replaced a save and wants it back
	constexpr size_t PlayedKept = 3; // and, since Forja was opened, those with what was played between imports

	// By its name, what the folders' list shows: a save, a whole card, or something compressed (that the player has to take out first).
	bool IsSaveName(const std::string& name);
	bool IsArchiveName(const std::string& name);
	// A copy that Import made: of which card (0 or 1), its number (the higher the newer) and when, to show.
	bool IsBackupName(const std::string& name, int& slot, unsigned& number, std::string& when);

	ForjaPartidas::Fallo Read(const std::string& path, std::vector<ForjaPartidas::Partida>& saves, bool& is_card);

	struct Card
	{
		bool good = false; // one that a save can go into; a missing or blank one too
		ForjaPartidas::Fallo fault = ForjaPartidas::Fallo::TarjetaRara; // 566 in the app: why it isn't good
		bool has = false; // a save with the same name
		size_t free = 0; // bytes, without counting the one it has
	};
	Card Look(const std::string& card, const std::string& folder);

	// card: its name in CardsFolder ("Mcd001.ps2"). from: the file the save comes from; if it's one of the copies, it isn't thrown away now.
	// backup: the name of the copy of the card as it was (empty if there was no card).
	ForjaPartidas::Fallo Import(const std::string& card, const ForjaPartidas::Partida& save, bool replace, const std::string& from, std::string& backup);

	// 652 in the app: a whole card in the place of that one, that was "before": with its copy first, the same as Import.
	ForjaPartidas::Fallo Replace(const std::string& card, const ForjaPartidas::Bytes& before, const ForjaPartidas::Bytes& after, const std::string& from,
		std::string& backup);
} // namespace ForjaImportar
