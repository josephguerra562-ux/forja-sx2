// SPDX-License-Identifier: GPL-3.0+
// (AI-assisted) Forja SX2: how much room the console's disk has (640 in the app, main.cpp's until the 703). The kernel's _fstatfs, looked up when
// it's needed: a system without it only loses the answer.
#pragma once

#include <cstdint>
#include <fcntl.h>
#include <orbis/libkernel.h>
#include <unistd.h>
#include <vector>

namespace ForjaDisco
{
	struct Espacio
	{
		double free_gb = 0.0, total_gb = 0.0;
	};

	// False: not known.
	inline bool Mira(Espacio& out)
	{
		using Fstatfs = int (*)(int, void*);
		static const Fstatfs fstatfs = []() -> Fstatfs {
			for (const int libkernel : {0x2001, 0x1, 0x2})
			{
				void* at = nullptr;
				if (sceKernelDlsym(libkernel, "_fstatfs", &at) == 0 && at)
					return reinterpret_cast<Fstatfs>(at);
			}
			return nullptr;
		}();
		if (!fstatfs)
			return false;
		const int dir = open("/data", O_RDONLY | O_DIRECTORY);
		if (dir < 0)
			return false;
		std::vector<uint64_t> raw(1024); // the kernel's struct statfs (FreeBSD 9) is 472 bytes: with room to spare
		const int rc = fstatfs(dir, raw.data());
		close(dir);
		const uint64_t block = raw[2], blocks = raw[4];
		const int64_t free_blocks = static_cast<int64_t>(raw[6]);
		if (rc != 0 || block < 512 || block > (uint64_t{1} << 24) || blocks == 0 || free_blocks > static_cast<int64_t>(blocks))
			return false;
		const double gb = static_cast<double>(block) / 1e9;
		out.free_gb = free_blocks > 0 ? free_blocks * gb : 0.0;
		out.total_gb = blocks * gb;
		return true;
	}
} // namespace ForjaDisco
