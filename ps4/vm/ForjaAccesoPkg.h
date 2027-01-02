// SPDX-License-Identifier: GPL-3.0+
// Forja SX2 1.16 (665): the package of a game's shortcut on the PS4's home screen, made on the console.
// Nothing of the PS4 here, so tools/acceso_directo checks it on the PC against PkgTool.
//
// The template (resources/acceso/plantilla.bin, ps4/vm/build-package.ps1) is an ordinary package PkgTool made with the launcher
// (ps4/acceso_directo) and cut after its last block with something in it. What changes from one game to another is its
// content id, and with it every key, the title, the icon and the page the launcher reads (acceso.txt); the file system's
// signatures, its encryption and the package's digests follow. The result is, byte by byte, what PkgTool makes from the same
// files (tools/acceso_directo/probar.sh).
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace ForjaAccesoPkg
{
	inline constexpr std::size_t PaginaBytes = 4096; // acceso.txt inside the package, always this size
	inline constexpr const char* PaginaMarca = "#FORJA-ACCESO-1\n";
	inline constexpr std::size_t IconoMaximo = 0x80000 - 0x8000; // what fits before the file system

	struct Pedido
	{
		std::string title_id; // "FRJC12345"
		std::string content_id; // 36 characters
		std::string titulo; // UTF-8; cut to what param.sfo takes
		std::string version = "01.00";
		std::string pagina; // what comes after PaginaMarca
		std::vector<std::uint8_t> icono; // a 512x512 PNG
	};

	// False with the reason in `error` (for the log); `pkg` is then empty.
	bool Crear(const std::vector<std::uint8_t>& plantilla, const Pedido& pedido, std::vector<std::uint8_t>& pkg, std::string& error);

	// An RGB picture as a PNG.
	std::vector<std::uint8_t> Png(const std::vector<std::uint8_t>& rgb, unsigned ancho, unsigned alto);

	// The game's cover (RGBA) as the 512x512 icon: whole, in the middle, over itself out of focus. Never above IconoMaximo.
	std::vector<std::uint8_t> Icono(const std::uint8_t* rgba, unsigned ancho, unsigned alto);

	// Text that fits in `bytes` without cutting a character in two, and without control characters.
	std::string Recortar(const std::string& texto, std::size_t bytes);
} // namespace ForjaAccesoPkg
