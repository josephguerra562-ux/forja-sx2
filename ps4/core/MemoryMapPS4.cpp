// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

// (AI-assisted) POSIX memory-map backend shared by PCSX2 startup and PS4 probes.

#include "MemoryMapPS4.h"

#include "pcsx2/Memory.h"
#include "common/HostSys.h"
#include "common/Assertions.h"

#include <cstdio>
#include <fcntl.h>
#include <sys/mman.h>
#include <unistd.h>
#include <algorithm>
#include <cstdint>
#include <cstring>

// 304 in the app, "Código en páginas grandes": the kernel's direct memory (ps4/runtime/ps4_runtime.cpp declares the same calls).
extern "C" {
size_t sceKernelGetDirectMemorySize(void);
int32_t sceKernelAllocateDirectMemory(off_t start, off_t end, size_t len, size_t align, int32_t type, off_t* physOut);
int32_t sceKernelMapDirectMemory(void** addr, size_t len, int32_t prot, int32_t flags, off_t phys, size_t align);
int32_t sceKernelReleaseDirectMemory(off_t start, size_t len);
int32_t sceKernelMunmap(void* addr, size_t len);
int32_t sceKernelMprotect(const void* addr, size_t len, int32_t prot);
int32_t sceKernelEnableDmemAliasing(void); // 420 in the app
}
extern "C" uint64_t ps4_monotonic_ns(void); // ps4/runtime/ps4_runtime.cpp

namespace SysMemory
{
	u8* s_data_memory = nullptr;
	void* s_data_memory_file_handle = nullptr;
	u8* s_code_memory = nullptr;
} // namespace SysMemory

namespace HostMemoryMap
{
	extern "C" {
	__attribute__((visibility("default"), used)) uptr EEmem, IOPmem, VUmem;
	}
} // namespace HostMemoryMap

// ps4/vm/PlatformVM.cpp: a "STAGE:" line with the PS4's free flexible memory (weak: the probes link without it).
extern "C" void orbis_stage(const char* stage) __attribute__((weak));

// 304 in the app, "Código en páginas grandes" (test version). The recompilers' code (EE, IOP, both VUs, the VIF unpacks: 105 MiB)
// lived in an anonymous mapping of system flexible memory, in 16 KiB pages at 0x1020004000, ~64 GiB from the program: each call from
// translated code into C was "lea rax, [f]; call rax", and the code of a game like Bully (whose EE work is spread so thin that its 25
// busiest places make ~10 % of it) walks over many megabytes of it, a TLB entry every 4 KiB. Now, first: direct memory, 2 MiB aligned
// in both the physical and the virtual address so the kernel can use 2 MiB pages, mapped RW and made executable with sceKernelMprotect
// (as vk-285-62/64 ran code from it on FW 4.03), and asked for near the program (within 2 GiB: direct calls and rip-relative globals).
// A file written before the first run from it and deleted after: if that start died there, the next ones keep the old mapping.
// /data/ForjaSX2/vm-paginas-chicas keeps the old mapping too.
namespace
{
	off_t s_code_phys = -1; // the direct memory behind the code block, -1 in flexible memory (the old way)
	size_t s_code_bytes = 0;
	constexpr const char* kForjaLargeTrying = "/data/ForjaSX2/vm-paginas-grandes-probando";

	// 418 in the app: one read in each 4 KiB page over 32 MiB in a scattered order, each waiting for the one before, in a different line of
	// its page (the 304 read the first one of all: all in the same few sets of the caches, so it measured those misses and not the TLB's). The
	// 8,192 lines fit in the L2 (512 KiB) and the first pass brings them: what is left is the L2 and the walk of the page tables. ns a read.
	double ForjaPageWalk(const volatile u8* base, size_t bytes)
	{
		constexpr size_t page = 0x1000;
		const size_t pages = std::min<size_t>(bytes, 32u << 20) / page;
		if (pages < 1024)
			return 0.0;
		unsigned sum = 0;
		for (size_t i = 0; i < pages; i++)
			sum += base[i * page + (i % 63) * 64];
		const size_t step = 7919; // a prime: no two reads in a row near each other
		const uint64_t t0 = ps4_monotonic_ns();
		size_t k = 0;
		for (size_t i = 0; i < pages; i++)
		{
			size_t got = base[k * page + (k % 63) * 64];
			__asm__ volatile("" : "+r"(got)); // the compiler must not know that a byte never has bit 8: the next address waits for this read
			sum += static_cast<unsigned>(got);
			k += step + (got & 0x100);
			if (k >= pages)
				k -= pages;
		}
		const uint64_t t1 = ps4_monotonic_ns();
		static volatile unsigned s_sink;
		s_sink = sum;
		return static_cast<double>(t1 - t0) / static_cast<double>(pages);
	}

	// 418 in the app, "Memoria en páginas grandes": the PS2's memory (EE, IOP, VUs and the VTLB's map, ~93 MiB) was shared memory in pages of
	// 4 KiB for the processor, and the EE's code, the DMA, the VIF and the GIF read it all over: a walk of the page tables for each page that
	// is not among the 512 of the second TLB (2 MiB of the 32). Now direct memory, 2 MiB aligned in both addresses, so the kernel uses its
	// 2 MiB pages; the views of the fast memory (vtlb.cpp, vtlb_ForjaLargeViews) are made of the same. vm-ram-chica keeps the old one.
	off_t s_data_phys = -1;
	size_t s_data_bytes = 0;

	void* ForjaDataInLargePages(size_t size)
	{
		if (access("/data/ForjaSX2/vm-ram-chica", F_OK) == 0)
		{
			std::printf("[PS4] PS2 memory in large pages (418): off (vm-ram-chica)\n");
			return nullptr;
		}
		// 420 in the app: the kernel maps each piece of direct memory once (the 418: 0x80020010, busy, for every view and the game at 1 %)
		// unless the program asks for this first.
		const int alias = sceKernelEnableDmemAliasing();
		constexpr size_t big = 0x200000;
		const size_t bytes = (size + big - 1) & ~(big - 1);
		off_t phys = -1;
		const int ra = sceKernelAllocateDirectMemory(0, static_cast<off_t>(sceKernelGetDirectMemorySize()), bytes, big, 0, &phys);
		if (ra != 0)
		{
			std::printf("[PS4] PS2 memory in large pages (418): no direct memory (0x%x)\n", static_cast<unsigned>(ra));
			return nullptr;
		}
		void* at = reinterpret_cast<void*>(0x1100000000ull); // far from the kernel's own objects (ps4_runtime.cpp, reserveAwayFromKernel)
		const int rm = sceKernelMapDirectMemory(&at, bytes, 0x03, 0, phys, big);
		if (rm != 0)
		{
			std::printf("[PS4] PS2 memory in large pages (418): mapping failed (0x%x)\n", static_cast<unsigned>(rm));
			sceKernelReleaseDirectMemory(phys, bytes);
			return nullptr;
		}
		// Its second view, tried here with one page: what is written in one has to be read in the other. If not, the memory of before.
		void* view = reinterpret_cast<void*>(0x1300000000ull);
		const int rv = sceKernelMapDirectMemory(&view, 0x4000, 0x03, 0, phys, 0);
		bool same = false;
		if (rv == 0)
		{
			static_cast<volatile u32*>(at)[5] = 0x420A11A5u;
			same = static_cast<volatile u32*>(view)[5] == 0x420A11A5u;
			sceKernelMunmap(view, 0x4000);
		}
		if (!same)
		{
			std::printf("[PS4] PS2 memory in large pages (418): no second view (aliasing 0x%x, map 0x%x), it stays as it was\n", static_cast<unsigned>(alias),
				static_cast<unsigned>(rv));
			sceKernelMunmap(at, bytes);
			sceKernelReleaseDirectMemory(phys, bytes);
			return nullptr;
		}
		std::memset(at, 0, bytes); // direct memory keeps what the last program left in it
		s_data_phys = phys;
		s_data_bytes = bytes;
		std::printf("[PS4] PS2 memory in large pages (418): on, %zu MiB of direct memory at %p\n", bytes >> 20, at);
		return at;
	}

	void* ForjaCodeInLargePages(size_t size)
	{
		if (access("/data/ForjaSX2/vm-paginas-chicas", F_OK) == 0)
		{
			std::printf("[PS4] Code in large pages (304): off (vm-paginas-chicas)\n");
			return nullptr;
		}
		if (access(kForjaLargeTrying, F_OK) == 0)
		{
			std::printf("[PS4] Code in large pages (304): off, the last start died in its test (vm-paginas-grandes-probando is still there)\n");
			return nullptr;
		}
		constexpr size_t big = 0x200000;
		const size_t bytes = (size + big - 1) & ~(big - 1);
		off_t phys = -1;
		const int ra = sceKernelAllocateDirectMemory(0, static_cast<off_t>(sceKernelGetDirectMemorySize()), bytes, big, 0, &phys);
		if (ra != 0)
		{
			std::printf("[PS4] Code in large pages (304): no direct memory (0x%x)\n", static_cast<unsigned>(ra));
			return nullptr;
		}
		const uintptr_t program = reinterpret_cast<uintptr_t>(&SysMemory::AllocateMemoryMap);
		const auto near_program = [program](uintptr_t a, size_t n) {
			const uintptr_t lo = std::min(a, program), hi = std::max(a + n, program);
			return hi - lo < 0x78000000u;
		};
		static const uintptr_t hints[] = {0x10000000u, 0x40000000u, 0x60000000u, 0};
		void* got = nullptr;
		int rm = -1;
		for (const uintptr_t hint : hints)
		{
			void* want = reinterpret_cast<void*>(hint);
			rm = sceKernelMapDirectMemory(&want, bytes, 0x03, 0, phys, big);
			if (rm != 0)
				continue;
			if (hint == 0 || near_program(reinterpret_cast<uintptr_t>(want), bytes))
			{
				got = want;
				break;
			}
			sceKernelMunmap(want, bytes); // mapped, but far: the next hint
		}
		if (!got)
		{
			std::printf("[PS4] Code in large pages (304): mapping failed (0x%x)\n", static_cast<unsigned>(rm));
			sceKernelReleaseDirectMemory(phys, bytes);
			return nullptr;
		}
		const int rp = sceKernelMprotect(got, bytes, 0x07);
		if (rp != 0)
		{
			std::printf("[PS4] Code in large pages (304): not executable (0x%x) at %p\n", static_cast<unsigned>(rp), got);
			sceKernelMunmap(got, bytes);
			sceKernelReleaseDirectMemory(phys, bytes);
			return nullptr;
		}
		// The test: "mov eax, 0x5a5a1234; ret" run from it. The file first, so a start that dies here is not repeated.
		if (FILE* f = std::fopen(kForjaLargeTrying, "w"))
		{
			std::fputs("304: if this file is here, the last start died running code from direct memory\n", f);
			std::fclose(f);
		}
		static const u8 stub[] = {0xb8, 0x34, 0x12, 0x5a, 0x5a, 0xc3};
		std::memcpy(got, stub, sizeof(stub));
		const unsigned answer = reinterpret_cast<unsigned (*)()>(got)();
		std::memset(got, 0, sizeof(stub));
		unlink(kForjaLargeTrying);
		if (answer != 0x5a5a1234u)
		{
			std::printf("[PS4] Code in large pages (304): the test answered 0x%x\n", answer);
			sceKernelMunmap(got, bytes);
			sceKernelReleaseDirectMemory(phys, bytes);
			return nullptr;
		}
		s_code_phys = phys;
		s_code_bytes = bytes;
		std::printf("[PS4] Code in large pages (304): on, %zu MiB of direct memory at %p (2 MiB aligned, %s the program at %p), run test ok\n",
			bytes >> 20, got, near_program(reinterpret_cast<uintptr_t>(got), bytes) ? "within 2 GiB of" : "far from",
			reinterpret_cast<void*>(program));
		return got;
	}
} // namespace

// 418 in the app: a view of the PS2's memory from its direct memory. ps4/core/HostSysPS4.cpp (SharedMemoryMappingArea::Map) and vtlb.cpp.
bool ForjaMapDirectView(void* at, size_t offset, size_t bytes, int prot)
{
	if (s_data_phys < 0 || offset + bytes > s_data_bytes)
		return false;
	void* mapped = at;
	const int rc = sceKernelMapDirectMemory(&mapped, bytes, prot, 0x10 /* MAP_FIXED */, s_data_phys + static_cast<off_t>(offset), 0);
	if (rc != 0 || mapped != at)
	{
		static int s_logged = 0;
		if (s_logged++ < 8)
			std::printf("[PS4] PS2 memory in large pages (418): view of %zu KiB at %p failed (0x%x)\n", bytes >> 10, at, static_cast<unsigned>(rc));
		return false;
	}
	return true;
}

bool ForjaDataIsDirect()
{
	return s_data_phys >= 0;
}

double ForjaPageWalkAt(const void* at, size_t bytes)
{
	return ForjaPageWalk(static_cast<const volatile u8*>(at), bytes);
}

static void ForjaReleaseData(void* data)
{
	if (s_data_phys >= 0)
	{
		pxAssertRel(sceKernelMunmap(data, s_data_bytes) == 0, "Cannot release PS4 core data map (direct)");
		sceKernelReleaseDirectMemory(s_data_phys, s_data_bytes);
		s_data_phys = -1;
	}
	else
	{
		pxAssertRel(munmap(data, HostMemoryMap::MainSize) == 0, "Cannot release PS4 core data map");
		if (SysMemory::s_data_memory_file_handle)
			HostSys::DestroySharedMemory(SysMemory::s_data_memory_file_handle);
	}
	SysMemory::s_data_memory_file_handle = nullptr;
}

bool SysMemory::AllocateMemoryMap()
{
	if (s_data_memory && s_code_memory)
		return true;

	std::printf("[PS4] memmap: MainSize=%u CodeSize=%u\n", HostMemoryMap::MainSize, HostMemoryMap::CodeSize);
	if (orbis_stage)
		orbis_stage("PS2 memory: before its block");
	void* data = ForjaDataInLargePages(HostMemoryMap::MainSize); // 418 in the app
	if (data)
		s_data_memory_file_handle = FORJA_DIRECT_MEMORY_HANDLE; // the views come from s_data_phys (ForjaMapDirectView)
	else
	{
		s_data_memory_file_handle = HostSys::CreateSharedMemory(
			HostSys::GetFileMappingName("pcsx2").c_str(), HostMemoryMap::MainSize);
		if (!s_data_memory_file_handle)
			return false;

		const int data_fd = static_cast<int>(reinterpret_cast<intptr_t>(s_data_memory_file_handle));
		data = mmap(nullptr, HostMemoryMap::MainSize, PROT_READ | PROT_WRITE, MAP_SHARED, data_fd, 0);
		if (data == MAP_FAILED)
		{
			HostSys::DestroySharedMemory(s_data_memory_file_handle);
			s_data_memory_file_handle = nullptr;
			return false;
		}
	}
	if (orbis_stage)
		orbis_stage("PS2 memory block mapped (shared memory, not written yet)");

	void* code = ForjaCodeInLargePages(HostMemoryMap::CodeSize); // 304 in the app
	if (!code)
		code = mmap(nullptr, HostMemoryMap::CodeSize, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	if (code == MAP_FAILED)
	{
		ForjaReleaseData(data); // 418 in the app
		return false;
	}

	s_data_memory = static_cast<u8*>(data);
	s_code_memory = static_cast<u8*>(code);
	HostMemoryMap::EEmem = reinterpret_cast<uptr>(s_data_memory + HostMemoryMap::EEmemOffset);
	HostMemoryMap::IOPmem = reinterpret_cast<uptr>(s_data_memory + HostMemoryMap::IOPmemOffset);
	HostMemoryMap::VUmem = reinterpret_cast<uptr>(s_data_memory + HostMemoryMap::VUmemOffset);
	std::printf("[PS4] memmap: data=%p code=%p\n", static_cast<void*>(s_data_memory), static_cast<void*>(s_code_memory));
	// 304 in the app: what the TLB costs in each, the code block in direct memory (2 MiB pages) and the PS2's memory block (16 KiB
	// pages, flexible; written whole when the game starts anyway). Not the code block in flexible memory: reading it would take pages of
	// the system pool that translated code may never use.
	std::printf("[PS4] Page walk (418): PS2 memory block %.1f ns a read (%s), code block %.1f (%s)\n", ForjaPageWalk(s_data_memory, HostMemoryMap::MainSize),
		s_data_phys >= 0 ? "large pages" : "small", s_code_phys >= 0 ? ForjaPageWalk(s_code_memory, HostMemoryMap::CodeSize) : 0.0,
		s_code_phys >= 0 ? "large pages" : "small, not read");
	if (orbis_stage)
		orbis_stage("JIT code block mapped (system flexible memory)");
	return true;
}

void SysMemory::ReleaseMemoryMap()
{
	// (AI-assisted) Require successful teardown before clearing mapping ownership.
	if (s_code_memory)
	{
		if (s_code_phys >= 0) // 304 in the app
		{
			pxAssertRel(sceKernelMunmap(s_code_memory, s_code_bytes) == 0, "Cannot release PS4 core code map (direct)");
			sceKernelReleaseDirectMemory(s_code_phys, s_code_bytes);
			s_code_phys = -1;
		}
		else
			pxAssertRel(munmap(s_code_memory, HostMemoryMap::CodeSize) == 0, "Cannot release PS4 core code map");
		s_code_memory = nullptr;
	}
	if (s_data_memory)
	{
		ForjaReleaseData(s_data_memory); // 418 in the app
		s_data_memory = nullptr;
	}
	HostMemoryMap::EEmem = HostMemoryMap::IOPmem = HostMemoryMap::VUmem = 0;
}

u8* SysMemory::GetDataPtr(size_t offset)
{
	return (s_data_memory && offset <= HostMemoryMap::MainSize) ? s_data_memory + offset : nullptr;
}

u8* SysMemory::GetCodePtr(size_t offset)
{
	return (s_code_memory && offset <= HostMemoryMap::CodeSize) ? s_code_memory + offset : nullptr;
}

void* SysMemory::GetDataFileHandle()
{
	return s_data_memory_file_handle;
}
