// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#pragma once

#include "common/Pcsx2Types.h"

// 418 in the app, "Memoria en páginas grandes" (MemoryMapPS4.cpp).
#define FORJA_DIRECT_MEMORY_HANDLE reinterpret_cast<void*>(static_cast<intptr_t>(0x418D1EC7))
bool ForjaMapDirectView(void* at, size_t offset, size_t bytes, int prot);
bool ForjaDataIsDirect();
double ForjaPageWalkAt(const void* at, size_t bytes);

namespace SysMemory
{
extern u8* s_data_memory;
extern void* s_data_memory_file_handle;
extern u8* s_code_memory;
}
