// Forja SX2 (235/236, "VU1 a mano"): the code of Shadow of the Colossus's (SCES-53326) VU1 program 0x05b0 that is done by hand
// (331: with the clipping routine), checked by its FNV-1a hash: the game's bytes stay on the PC (the dumps of 2026-12-04,
// herramientas/de-las-sesiones/2026-12-04/vu1_a_mano). Version 1.09: hashes in place of the bytes the 235 compared.
#pragma once

struct ForjaVU1ManoTrozo { u32 addr; u32 size; u64 hash; };

static constexpr ForjaVU1ManoTrozo s_forja_05b0_code[] = {
	{0x0598, 24, 0x1abe2809b71a14cdull},
	{0x05b0, 16, 0x4ac08738ef2229caull},
	{0x05c0, 16, 0xe290a7ac1abd4547ull},
	{0x1140, 720, 0x0556637ae6eea6c4ull},
};
// 266, "Recorte a mano": the second pass (0x1410) and its check of a marked triangle (0x16e8).
static constexpr ForjaVU1ManoTrozo s_forja_05b0_recorte[] = {
	{0x1410, 224, 0x4bf3a96a8767e122ull},
	{0x16e8, 304, 0x6c1a339f482a6796ull},
};
// 331, "Recortador a mano": the real clipper, the triangle's copy (0x14f0) and the planes and the output (0x2688). The same in the 219
// dumps of Shadow that have the program (2026-11-21 to 2026-12-22).
static constexpr ForjaVU1ManoTrozo s_forja_05b0_recortador[] = {
	{0x14f0, 504, 0x8019c766b6909645ull},
	{0x2688, 1848, 0xeef9c743554e877aull},
};
