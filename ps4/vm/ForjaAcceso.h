// SPDX-License-Identifier: GPL-3.0+
// Forja SX2 1.16 (665 to 667): "Crear acceso directo", an icon of its own on the PS4's home screen for one game.
//
// Creating one: Forja makes a package on the console (ForjaAccesoPkg.cpp) with the cover, the name and a small program
// (acceso_directo/main.c) and leaves it in /data/pkg, where GoldHEN's Package Installer sees it; before that it asks the system to
// install it by itself. The icon is then an app as any other: Options > Delete takes it away, and Forja knows nothing of it.
// Opening one: the small program leaves which game it is in acceso-pendiente.txt and opens Forja, which starts it without the library.
//
// Not proven on a console yet: the button is only there with /data/ForjaSX2/vm-accesos.
#pragma once

#include "GamePlatform.h"

#include <string>
#include <vector>

namespace ForjaAcceso
{
	bool Disponible(); // the mark, and the template in this package
	// Any thread; false when one is being made. rgba: the cover, width x height (none: an icon with Forja's colours).
	bool Crear(const std::string& path, const std::string& serial, const std::string& title, std::vector<unsigned char> rgba, unsigned width,
		unsigned height);
	bool Listo(std::string& message); // true once when it ended, with what to tell the player

	// RunVM, before the library: the game a shortcut asked for. True with it found and opened once. Its request is deleted always.
	bool Elegir(std::string& path, GamePlatform& platform, std::string& status);
} // namespace ForjaAcceso
