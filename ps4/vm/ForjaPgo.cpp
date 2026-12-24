// Forja SX2 (458 in the app), only in the build that counts (FORJA_PGO=generate, CMakeLists.txt): when a game closes, the counters of
// every branch go to /data/ForjaSX2/pgo/, in LLVM's raw profile format (version 10, llvm/ProfileData/InstrProfData.inc), so
// llvm-profdata reads them. The compiler's own runtime is built for Linux.
#include <cstdint>
#include <cstdio>
#include <ctime>
#include <string>
#include <sys/stat.h>

extern void ProbeLog(const char* format, ...);

extern "C" {
int __llvm_profile_runtime = 0; // every object that counts asks for it
extern const uint64_t __llvm_profile_raw_version; // from the compiler, with its variant bits
extern char __forja_prf_data_begin[], __forja_prf_data_end[]; // ps4-love-style.cmake's link script
extern char __forja_prf_cnts_begin[], __forja_prf_cnts_end[];
extern char __forja_prf_names_begin[], __forja_prf_names_end[];
}

void ForjaPgoWrite(const std::string& serial, int build)
{
	const size_t data = __forja_prf_data_end - __forja_prf_data_begin;
	const size_t counters = __forja_prf_cnts_end - __forja_prf_cnts_begin;
	const size_t names = __forja_prf_names_end - __forja_prf_names_begin;
	const uint64_t data_at = reinterpret_cast<uint64_t>(__forja_prf_data_begin);
	const uint64_t header[16] = {
		0xff6c70726f667281ull, // magic, 64 bits
		__llvm_profile_raw_version,
		0, // binary ids
		data / 64, // functions
		0, // padding before the counters
		counters / 8,
		0, // padding after them
		0, 0, // bitmaps
		names,
		reinterpret_cast<uint64_t>(__forja_prf_cnts_begin) - data_at,
		0 - data_at, // bitmaps
		reinterpret_cast<uint64_t>(__forja_prf_names_begin),
		0, 0, // vtables
		2, // the last kind of value (IPVK_Last)
	};
	mkdir("/data/ForjaSX2/pgo", 0777);
	char path[192];
	std::snprintf(path, sizeof(path), "/data/ForjaSX2/pgo/c%d_%s_%lld.profraw", build, serial.empty() ? "sin-juego" : serial.c_str(),
		static_cast<long long>(std::time(nullptr)));
	std::FILE* const file = std::fopen(path, "wb");
	if (!file)
	{
		ProbeLog("PGO: %s could not be opened\n", path);
		return;
	}
	static const char zeros[8] = {};
	bool ok = std::fwrite(header, sizeof(header), 1, file) == 1;
	ok = ok && std::fwrite(__forja_prf_data_begin, 1, data, file) == data;
	ok = ok && std::fwrite(__forja_prf_cnts_begin, 1, counters, file) == counters;
	ok = ok && std::fwrite(__forja_prf_names_begin, 1, names, file) == names;
	const size_t pad = (8 - names % 8) % 8;
	ok = ok && std::fwrite(zeros, 1, pad, file) == pad;
	ok = std::fclose(file) == 0 && ok;
	ProbeLog("PGO: %s: %s, %zu functions, %zu counters, %zu bytes of names\n", path, ok ? "written" : "FAILED", data / 64, counters / 8, names);
}
