// Forja SX2 (235/236, "VU1 a mano"): the code of Shadow of the Colossus's (SCES-53326) VU1 program 0x05b0 that is done by hand
// (all but the clipping routine), checked by its FNV-1a hash: the game's bytes stay on the PC (the dumps of 2026-12-04,
// herramientas/de-las-sesiones/2026-12-04/vu1_a_mano). Version 1.09: hashes in place of the bytes the 235 compared.
#pragma once

struct ForjaVU1ManoTrozo { u32 addr; u32 size; u64 hash; };

static const ForjaVU1ManoTrozo s_forja_05b0_code[] = {
	{0x0598, 24, 0x1abe2809b71a14cdull},
	{0x05b0, 16, 0x4ac08738ef2229caull},
	{0x05c0, 16, 0xe290a7ac1abd4547ull},
	{0x1140, 720, 0x0556637ae6eea6c4ull},
};
