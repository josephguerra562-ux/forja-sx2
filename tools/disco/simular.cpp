// SPDX-License-Identifier: GPL-3.0+
// (AI-assisted) Forja SX2 (703 in the app): the disc's detection and copy (ps4/vm/PhysicalDisc.cpp, DiscCopy.cpp: the same files as the app's)
// with a made-up drive and a made-up disc, on the PC. simular.sh builds and runs it.
//
// The clock is made up too: an order costs what the drive of the script takes, and a copy of an hour is a few seconds here. The drive's own numbers
// are guesses, except the cost of an order (~1.1 ms in the logs of five PS4s): the times compare one version with another, they don't promise any.
#include "DiscCamABI.h"
#include "DiscCopy.h"

#include <zlib.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>
#include <vector>

// ---- the clock
static std::atomic<int64_t> s_now{1'000'000'000'000};
static void Pass(double ms) { s_now.fetch_add(static_cast<int64_t>(ms * 1e6)); }
extern "C" int clock_gettime(clockid_t, struct timespec* t)
{
	const int64_t now = s_now.load();
	t->tv_sec = now / 1'000'000'000;
	t->tv_nsec = now % 1'000'000'000;
	return 0;
}
extern "C" int nanosleep(const struct timespec* t, struct timespec*)
{
	s_now.fetch_add(t->tv_sec * 1'000'000'000LL + t->tv_nsec);
	return 0;
}
extern "C" int clock_nanosleep(clockid_t, int, const struct timespec* t, struct timespec* r) { return nanosleep(t, r); }

// ---- the log
static std::mutex s_log_mutex;
static bool s_show = false;
static std::string s_log;
void ProbeLog(const char* format, ...)
{
	char line[1024];
	va_list args;
	va_start(args, format);
	std::vsnprintf(line, sizeof(line), format, args);
	va_end(args);
	std::lock_guard lock(s_log_mutex);
	s_log += line;
	if (s_show)
		std::printf("    [%8.1f] %s", (s_now.load() - 1'000'000'000'000) / 1e9, line);
}

// ---- the disc and the drive
struct Drive
{
	uint32_t sectors = 200'000;
	uint32_t seed = 1;
	std::function<bool(uint32_t)> bad = [](uint32_t) { return false; }; // it doesn't read, ever
	std::map<uint32_t, int> tired; // it reads after so many tries
	double bad_ms = 3000; // what the drive tries before it says no
	uint32_t most = 1u << 20; // sectors an order: more, and it answers with `most_errno` or the system's "too big"
	int most_errno = 0;
	uint32_t multi_hangs_over = 1u << 20; // more than these never answer
	int64_t ready_at = 0; // spinning up until then
	int64_t out_from = INT64_MAX, out_until = INT64_MAX; // no disc
	uint32_t other_seed = 0; // what is put in at out_until
	uint32_t profile = 0x10, other_profile = 0; // 0x10: a DVD
	bool not_mine = false; // "this kind of disc isn't for me", until it's changed
	uint32_t die_at = UINT32_MAX; // the app is closed when this one is read
	uint32_t pull_at = UINT32_MAX; // the disc is taken out when this one is read, for 60 s
	double inner = 4.5, outer = 11.0; // MB/s
	uint32_t attention = 0; // the next order says that something changed
	// state
	uint32_t head = 0;
	int64_t ahead_from = 0; // the time since which the drive reads on by itself
	uint64_t orders = 0;
} s_drive;

static uint32_t Mix(uint32_t x)
{
	x ^= x >> 16;
	x *= 0x7feb352d;
	x ^= x >> 15;
	x *= 0x846ca68b;
	return x ^ x >> 16;
}
static void Both32(uint8_t* p, uint32_t v)
{
	for (int i = 0; i < 4; i++)
	{
		p[i] = v >> (8 * i);
		p[7 - i] = v >> (8 * i);
	}
}
static void Sector(uint32_t sector, uint8_t* out)
{
	uint32_t words[512];
	for (uint32_t i = 0; i < 512; i++)
		words[i] = Mix(sector * 512 + i + s_drive.seed * 977);
	std::memcpy(out, words, 2048);
	if (sector == 16)
	{
		std::memset(out, 0, 2048);
		std::memcpy(out, "\1CD001\1", 7);
		out[40] = 'A' + s_drive.seed;
		out[129] = 8;
		out[156] = 34;
		Both32(out + 158, 20);
		Both32(out + 166, 2048);
	}
	else if (sector == 20)
	{
		std::memset(out, 0, 2048);
		const std::string name = "SYSTEM.CNF;1", text = "BOOT2 = cdrom0:\\SLUS_999.99;1\r\nVER = 1.00\r\n";
		out[0] = 46;
		Both32(out + 2, 21);
		Both32(out + 10, static_cast<uint32_t>(text.size()));
		out[32] = static_cast<uint8_t>(name.size());
		std::memcpy(out + 33, name.data(), name.size());
	}
	else if (sector == 21)
	{
		std::memset(out, 0, 2048);
		std::strcpy(reinterpret_cast<char*>(out), "BOOT2 = cdrom0:\\SLUS_999.99;1\r\nVER = 1.00\r\n");
	}
}
static double Rate(uint32_t sector) { return s_drive.inner + (s_drive.outer - s_drive.inner) * sector / s_drive.sectors; }

static void Sense(PS4Disc::CAM::CCB& ccb, uint32_t sense, uint32_t bytes)
{
	using namespace PS4Disc;
	ccb.Set<uint32_t>(CAM::Status, 0x8c);
	ccb.bytes[CAM::ScsiStatus] = 2;
	uint8_t* const s = ccb.bytes + CAM::Sense;
	s[0] = 0x70;
	s[2] = sense >> 16;
	s[7] = 10;
	s[12] = sense >> 8;
	s[13] = sense;
	ccb.Set<uint32_t>(CAM::Residual, bytes);
}

extern "C" int __wrap_ioctl(int, unsigned long request, void* data)
{
	using namespace PS4Disc;
	auto& ccb = *static_cast<CAM::CCB*>(data);
	if (request == CAM::GetPassthrough)
	{
		std::memcpy(ccb.bytes + CAM::PeriphName, "pass\0", 5);
		ccb.Set<uint32_t>(CAM::DeviceStatus, 0);
		return 0;
	}
	Drive& d = s_drive;
	d.orders++;
	Pass(1.1);
	const uint8_t* const cdb = ccb.bytes + CAM::Cdb;
	uint8_t* const out = ccb.Get<uint8_t*>(CAM::Data);
	const uint32_t bytes = ccb.Get<uint32_t>(CAM::DataSize), timeout = ccb.Get<uint32_t>(CAM::Timeout);
	const int64_t now = s_now.load();
	const auto good = [&](uint32_t left) {
		ccb.Set<uint32_t>(CAM::Status, 1);
		ccb.Set<uint32_t>(CAM::Residual, left);
		return 0;
	};
	if (now >= d.out_from && now < d.out_until)
	{
		Sense(ccb, 0x023a00, bytes);
		return 0;
	}
	if (now >= d.out_until && d.out_until != INT64_MAX)
	{
		if (d.other_seed)
			d.seed = d.other_seed;
		if (d.other_profile)
			d.profile = d.other_profile;
		d.not_mine = false;
		d.ready_at = d.out_until + 18'000'000'000;
		d.out_from = d.out_until = INT64_MAX;
		d.attention = 0x062800;
	}
	if (now < d.ready_at)
	{
		Sense(ccb, 0x020401, bytes);
		d.attention = 0x062800;
		return 0;
	}
	if (d.not_mine)
	{
		Sense(ccb, 0x023002, bytes);
		return 0;
	}
	if (d.attention)
	{
		Sense(ccb, d.attention, bytes);
		d.attention = 0;
		return 0;
	}
	switch (cdb[0])
	{
		case 0x00:
			return good(0);
		case 0xbb:
			Sense(ccb, 0x052000, 0);
			return 0;
		case 0x46:
			std::memset(out, 0, bytes);
			out[6] = d.profile >> 8;
			out[7] = d.profile & 0xff;
			return good(bytes - 8);
		case 0x25:
			for (int i = 0; i < 4; i++)
				out[i] = (d.sectors - 1) >> (24 - 8 * i);
			out[4] = out[5] = out[7] = 0;
			out[6] = 8;
			return good(0);
		case 0xad:
			std::memset(out, 0, bytes);
			out[0] = 8;
			out[1] = 2;
			return good(0);
		case 0xa8:
			break;
		default:
			Sense(ccb, 0x052000, bytes);
			return 0;
	}
	const uint32_t sector = cdb[2] << 24 | cdb[3] << 16 | cdb[4] << 8 | cdb[5], count = cdb[6] << 24 | cdb[7] << 16 | cdb[8] << 8 | cdb[9];
	if (sector + count > d.sectors || count * 2048 != bytes)
	{
		std::printf("    !! an order out of place: %u + %u\n", sector, count);
		std::exit(3);
	}
	if (count > d.most)
	{
		if (d.most_errno)
		{
			errno = d.most_errno;
			return -1;
		}
		ccb.Set<uint32_t>(CAM::Status, 0x06);
		ccb.Set<uint32_t>(CAM::Residual, bytes);
		return 0;
	}
	if (d.die_at >= sector && d.die_at < sector + count)
		_exit(9);
	if (d.pull_at >= sector && d.pull_at < sector + count)
	{
		d.pull_at = UINT32_MAX;
		d.out_from = now;
		d.out_until = now + 60'000'000'000;
		Sense(ccb, 0x023a00, bytes);
		return 0;
	}
	const auto late = [&]() {
		Pass(timeout);
		ccb.Set<uint32_t>(CAM::Status, 0x0b);
		ccb.Set<uint32_t>(CAM::Residual, bytes);
		d.attention = 0x062900; // the system starts the drive over
		d.head = UINT32_MAX;
		return 0;
	};
	if (count > d.multi_hangs_over)
		return late();
	// What the drive read on by itself since the last order is there already.
	double ms = count * 2048.0 / 1e3 / Rate(sector);
	if (sector == d.head)
		ms = std::max(0.0, ms - (now - d.ahead_from) / 1e6);
	else
		ms += sector > d.head && sector - d.head < 4096 ? 60 : 180;
	for (uint32_t i = 0; i < count; i++)
	{
		bool no = d.bad(sector + i);
		if (const auto it = d.tired.find(sector + i); it != d.tired.end() && it->second > 0)
		{
			it->second--;
			no = true;
		}
		if (!no)
			continue;
		if (ms + d.bad_ms > timeout)
			return late();
		Pass(ms + d.bad_ms);
		d.head = UINT32_MAX;
		Sense(ccb, 0x031100, bytes);
		return 0;
	}
	Pass(ms);
	for (uint32_t i = 0; i < count; i++)
		Sector(sector + i, out + i * 2048);
	d.head = sector + count;
	d.ahead_from = s_now.load();
	return good(0);
}

// ---- the console's disk
static int64_t s_room = INT64_MAX; // bytes that can be written yet
static double s_free_gb = 100;
extern "C" int __real_open(const char* path, int flags, ...);
extern "C" int __wrap_open(const char* path, int flags, ...)
{
	if (std::strncmp(path, "/dev/xpt0", 9) == 0 || std::strncmp(path, "/dev/pass", 9) == 0)
		return __real_open("/dev/null", O_RDWR);
	return __real_open(path, flags, 0666);
}
extern "C" ssize_t __real_write(int fd, const void* data, size_t bytes);
extern "C" ssize_t __wrap_write(int fd, const void* data, size_t bytes)
{
	if (bytes >= 2048)
	{
		if (s_room < static_cast<int64_t>(bytes))
		{
			errno = ENOSPC;
			return -1;
		}
		s_room -= bytes;
	}
	return __real_write(fd, data, bytes);
}
static int Fstatfs(int, void* out)
{
	uint64_t* const raw = static_cast<uint64_t*>(out);
	raw[2] = 65536;
	raw[4] = static_cast<uint64_t>(500e9 / 65536);
	raw[6] = static_cast<uint64_t>(s_free_gb * 1e9 / 65536);
	return 0;
}
extern "C" int sceKernelDlsym(int, const char*, void** address)
{
	*address = reinterpret_cast<void*>(&Fstatfs);
	return 0;
}
static std::atomic<int> s_ticks{0};
extern "C" int sceSystemServicePowerTick() { return s_ticks++, 0; }

// ---- the tests
static const char* const Title = "Juego de prueba: disco";
static const std::string Iso = "/data/ForjaSX2/roms/Juego de prueba - disco (SLUS-99999).iso";
static int s_wrong = 0;
static void Check(bool good, const char* what)
{
	if (!good)
	{
		s_wrong++;
		std::printf("    MAL: %s\n", what);
	}
}
static double Now() { return s_now.load() / 1e9; }

// Waits for the copy with the panel's own question, twice a second of the made-up clock.
static std::string Wait(std::function<void(double)> each = {})
{
	const double begin = Now();
	double asked = 0.0;
	std::string last;
	while (PS4DiscCopy::Busy())
	{
		if (each)
			each(Now() - begin);
		if (Now() - asked >= 0.5)
		{
			asked = Now();
			const std::string text = PS4DiscCopy::StatusText();
			if (s_show && text.substr(0, 40) != last)
				std::printf("    %s\n", text.c_str()), last = text.substr(0, 40);
		}
		sched_yield();
	}
	return PS4DiscCopy::StatusText();
}

struct Result
{
	std::string text;
	double minutes = 0.0;
	uint32_t zeros = 0, wrong = 0;
	bool whole = false;
};
static Result Copy(std::function<void(double)> each = {})
{
	Result r;
	std::string error;
	const double begin = Now();
	auto reader = PS4Disc::Reader::Open(error);
	if (!reader)
	{
		r.text = "no abre: " + error;
		r.minutes = (Now() - begin) / 60;
		return r;
	}
	if (!PS4DiscCopy::Start(std::move(reader), Title, error))
	{
		r.text = "no empieza: " + error;
		return r;
	}
	r.text = Wait(each);
	r.minutes = (Now() - begin) / 60;
	PS4DiscCopy::TakeFinished();
	struct stat info{};
	r.whole = stat(Iso.c_str(), &info) == 0 && static_cast<uint64_t>(info.st_size) == s_drive.sectors * 2048ull;
	if (r.whole)
	{
		std::FILE* const f = std::fopen(Iso.c_str(), "rb");
		std::vector<uint8_t> got(2048), want(2048), zero(2048);
		uLong crc = crc32(0, nullptr, 0);
		for (uint32_t s = 0; s < s_drive.sectors; s++)
		{
			if (std::fread(got.data(), 2048, 1, f) != 1)
				break;
			crc = crc32(crc, got.data(), 2048);
			Sector(s, want.data());
			if (got == zero)
				r.zeros++;
			else if (got != want)
				r.wrong++;
		}
		std::fclose(f);
		char text[32];
		std::snprintf(text, sizeof(text), "crc32 %08x", static_cast<unsigned>(crc));
		Check(s_log.find(text) != std::string::npos, "the CRC-32 of the log isn't the file's");
	}
	return r;
}
static void Clean()
{
	unlink(Iso.c_str());
	unlink((Iso + ".part").c_str());
	unlink((Iso + ".part.nota").c_str());
	{
		std::lock_guard lock(s_log_mutex); // the last copy's thread may be saying goodbye
		s_log.clear();
	}
	s_drive = {};
	s_room = INT64_MAX;
	s_free_gb = 100;
}
static bool Left() { return access((Iso + ".part").c_str(), F_OK) == 0 || access((Iso + ".part.nota").c_str(), F_OK) == 0; }
static uint32_t Bad()
{
	uint32_t n = 0;
	for (uint32_t s = 0; s < s_drive.sectors; s++)
		n += s_drive.bad(s);
	return n;
}
static void Say(const char* name, const Result& r)
{
	std::printf("%-46s %7.1f min  %6u en ceros  %u mal  | %s\n", name, r.minutes, r.zeros, r.wrong, r.text.c_str());
	Check(r.wrong == 0, "sectors that are neither the disc's nor zeros");
}

int main(int argc, char** argv)
{
	setvbuf(stdout, nullptr, _IOLBF, 0);
	const std::string only = argc > 1 ? argv[1] : "";
	s_show = argc > 2;
	const auto wanted = [&](const char* name) { return only.empty() || only == name; };
	mkdir("/data/ForjaSX2", 0777);
	mkdir("/data/ForjaSX2/roms", 0777);

#ifndef VIEJO
	// 706 in the app: what happens to the disc between the panel looking at it and Square.
	const auto with = [&](std::unique_ptr<PS4Disc::Reader> reader) {
		Result r;
		std::string error;
		const double begin = Now();
		if (!PS4DiscCopy::Start(std::move(reader), Title, error))
		{
			r.text = "no empieza: " + error;
			return r;
		}
		r.text = Wait();
		r.minutes = (Now() - begin) / 60;
		PS4DiscCopy::TakeFinished();
		struct stat info{};
		r.whole = stat(Iso.c_str(), &info) == 0;
		return r;
	};
	for (const bool slow : {false, true})
		if (wanted(slow ? "dormida" : "limpio"))
		{
			Clean();
			s_drive.pull_at = 150'000;
			Copy();
			Pass(90'000);
			std::string error;
			auto reader = PS4Disc::Reader::Open(error);
			Check(reader && PS4DiscCopy::Unfinished(reader->GetInfo(), Title) >= 74, "there is one to go on with");
			if (slow)
				s_drive.ready_at = s_now.load() + 5'000'000'000; // the drive had stopped the disc
			else
				s_drive.attention = 0x062800; // taken out, cleaned and put in again
			const Result r = with(std::move(reader));
			std::printf("%s: %.1f min | %s\n", slow ? "la unidad dormia al seguir la copia" : "se saca, se limpia y se sigue", r.minutes, r.text.c_str());
			Check(r.whole && r.minutes < 0.5, "the same disc: it goes on");
		}
	if (wanted("cambiado"))
	{
		Clean();
		std::string error;
		auto reader = PS4Disc::Reader::Open(error);
		s_drive.seed = 7;
		s_drive.attention = 0x062800;
		const Result r = with(std::move(reader));
		std::printf("otro disco del mismo tamaño tras mirarlo: %s\n", r.text.c_str());
		Check(!r.whole && !Left(), "another disc under the first one's name");
	}
	if (wanted("segunda"))
	{
		Clean();
		s_drive.bad = [](uint32_t s) { return s >= 150'000 && s < 165'000; };
		Result r = Copy();
		Say("7,5 % ilegible", r);
		s_drive.bad = [](uint32_t s) { return s >= 155'000 && s < 155'200; };
		r = Copy();
		Say("  se limpia y se sigue", r);
		Check(r.whole && r.zeros == Bad() && r.minutes < 10, "the second look on its own");
	}
	if (wanted("sinsitio"))
	{
		Clean();
		s_drive.pull_at = 100'000;
		Copy();
		Pass(90'000);
		s_free_gb = 0.15; // it needs 0.2 more
		Result r = Copy();
		Say("se llena la PS4 y se quiere seguir", r);
		Check(!r.whole && Left(), "what there was stays");
		s_free_gb = 100;
		r = Copy();
		Say("  con sitio otra vez", r);
		Check(r.whole && r.zeros == 0 && r.minutes < 0.7, "and it goes on");
		// Another disc's unfinished copy only goes if that is enough.
		Clean();
		const std::string other = "/data/ForjaSX2/roms/Otro (SLES-00001).iso.part";
		for (const bool enough : {false, true})
		{
			for (const std::string& path : {other, other + ".nota"})
			{
				const int fd = ::open(path.c_str(), O_RDWR | O_CREAT | O_TRUNC, 0666);
				if (ftruncate(fd, path == other ? (enough ? 500'000'000 : 100'000'000) : 64) != 0)
					std::exit(4);
				close(fd);
			}
			s_free_gb = 0.1;
			Copy();
			Check((access(other.c_str(), F_OK) == 0) == !enough, enough ? "the other one's goes" : "the other one's stays");
			unlink(other.c_str());
			unlink((other + ".nota").c_str());
		}
	}
	if (wanted("noesparami"))
	{
		Clean();
		s_drive.not_mine = true;
		std::string error;
		std::atomic<bool> stop{false};
		std::atomic<PS4Disc::Waiting> waiting{PS4Disc::Waiting::Reading};
		const double begin = Now();
		auto reader = PS4Disc::Reader::Open(error, &stop, &waiting);
		std::printf("la unidad no lee esa clase de disco: %.0f s | %s\n", Now() - begin, error.c_str());
		Check(!reader && Now() - begin < 3, "it says so at once");
		s_drive.out_from = s_now.load() + 40'000'000'000;
		s_drive.out_until = s_drive.out_from + 15'000'000'000;
		const double again = Now();
		reader = PS4Disc::Reader::Open(error, &stop, &waiting, true);
		Check(reader && Now() - again > 70, "and the next one is looked at by itself");
	}
#endif
	if (wanted("bueno"))
	{
		Clean();
		const Result r = Copy();
		Say("disco bueno", r);
		Check(r.whole && r.zeros == 0 && !Left(), "a good disc");
		std::printf("    %.1f MB/s de media\n", s_drive.sectors * 2048.0 / 1e6 / (r.minutes * 60));
	}
#ifndef VIEJO
	if (wanted("cambio"))
	{
		// A disc that's no use (a PS4 game's) is in the drive: the panel says so, and looks at the next one by itself.
		Clean();
		s_drive.profile = 0xff80;
		std::string error;
		std::atomic<bool> stop{false};
		std::atomic<PS4Disc::Waiting> waiting{PS4Disc::Waiting::Reading};
		auto reader = PS4Disc::Reader::Open(error, &stop, &waiting);
		Check(!reader && !error.empty() && waiting.load() == PS4Disc::Waiting::Reading, "another console's disc");
		std::printf("    %s\n", error.c_str());
		const double begin = Now();
		s_drive.out_from = s_now.load() + 40'000'000'000;
		s_drive.out_until = s_drive.out_from + 15'000'000'000;
		s_drive.other_profile = 0x10;
		s_drive.other_seed = 7;
		reader = PS4Disc::Reader::Open(error, &stop, &waiting, true);
		Check(reader && error.empty() && Now() - begin > 70 && Now() - begin < 90, "the disc after it, by itself");
		std::printf("    el siguiente, leido a los %.0f s (sale a los 40, entra a los 55, lista a los 73)\n", Now() - begin);
		// The same one stays in: it waits without an end, until it's told to stop.
		s_drive.profile = 0xff80;
		const uint64_t orders = s_drive.orders;
		const double from = Now();
		std::thread quits([&]() {
			while (Now() - from < 600)
				std::this_thread::yield();
			stop.store(true);
		});
		reader = PS4Disc::Reader::Open(error, &stop, &waiting, true);
		quits.join();
		Check(!reader && error.empty() && waiting.load() == PS4Disc::Waiting::Another && Now() - from >= 600, "nobody changes it");
		std::printf("    en 10 minutos con el mismo: %llu ordenes\n", static_cast<unsigned long long>(s_drive.orders - orders));
	}
#endif
	if (wanted("raya"))
	{
		Clean();
		s_drive.bad = [](uint32_t s) { return s >= 5000 && s < 5016; };
		const Result r = Copy();
		Say("una raya de un grupo al principio", r);
		Check(r.whole && r.zeros == 16 && !Left(), "a scratch");
	}
	if (wanted("zona"))
	{
		Clean();
		s_drive.bad = [](uint32_t s) { return s >= 60'000 && s < 80'000 && Mix(s / 16) % 10 < 3; };
		const Result r = Copy();
		Say("zona de 40 MB rayada en un 30 %", r);
		std::printf("    de verdad ilegibles: %u\n", Bad());
		Check(r.whole && r.zeros >= Bad(), "a scratched place");
	}
	if (wanted("lenta"))
	{
		Clean();
		s_drive.bad = [](uint32_t s) { return s >= 60'000 && s < 62'000; };
		s_drive.bad_ms = 60'000; // it never says no: the order's time runs out
		const Result r = Copy();
		Say("4 MB que la unidad no contesta", r);
		Check(r.whole && r.zeros >= 2000 && r.zeros < 2600, "a place where the drive doesn't answer");
	}
	if (wanted("cansada"))
	{
		Clean();
		for (uint32_t s = 30'000; s < 90'000; s += 3'001)
			s_drive.tired[s] = 2;
		const Result r = Copy();
		Say("20 sitios que leen al tercer intento", r);
		Check(r.whole && r.zeros == 0, "places that read later");
	}
	if (wanted("tope64"))
	{
		for (const int how : {0, EINVAL, EFBIG, ENOMEM})
		{
			Clean();
			s_drive.most = 32;
			s_drive.most_errno = how;
			const Result r = Copy();
			Say(("la unidad no acepta 128 KiB, error " + std::to_string(how)).c_str(), r);
			Check(r.whole && r.zeros == 0, "reads of 64 KiB at most");
		}
	}
	if (wanted("tope32"))
	{
		Clean();
		s_drive.most = 16;
		const Result r = Copy();
		Say("no acepta más de 32 KiB", r);
		Check(r.whole && r.zeros == 0, "reads of 32 KiB at most");
	}
	if (wanted("uno"))
	{
		Clean();
		s_drive.multi_hangs_over = 1;
		const Result r = Copy();
		Say("se cuelga con más de un sector", r);
		Check(r.whole && r.zeros == 0, "one sector an order");
	}
	if (wanted("arranque"))
	{
		Clean();
		s_drive.ready_at = s_now.load() + 23'000'000'000;
		const Result r = Copy();
		Say("disco recién metido (23 s)", r);
		Check(r.whole, "a disc just put in");
	}
	if (wanted("sacado"))
	{
		Clean();
		s_drive.pull_at = 100'000;
		Result r = Copy();
		Say("se saca el disco a la mitad", r);
		const double first = r.minutes;
		Pass(90'000);
		r = Copy();
		Say("  y se vuelve a meter", r);
		Check(r.whole && r.zeros == 0 && !Left(), "the disc taken out and put in again");
		Check(r.minutes < first * 1.3, "it didn't go on from where it was");
	}
	if (wanted("otro"))
	{
		Clean();
		s_drive.pull_at = 100'000;
		s_drive.other_seed = 7;
		Result r = Copy();
		Pass(90'000);
		r = Copy();
		Say("se cambia por otra edición del mismo juego", r);
		Check(r.whole && r.zeros == 0, "another disc with the same serial");
	}
	if (wanted("cerrado"))
	{
		for (const uint32_t at : {100'000u, 190'000u})
		{
			Clean();
			fflush(stdout);
			if (const pid_t child = fork(); child == 0)
			{
				s_drive.die_at = at;
				Copy();
				_exit(0);
			}
			else
			{
				int how = 0;
				waitpid(child, &how, 0);
				Check(WIFEXITED(how) && WEXITSTATUS(how) == 9, "it should have died");
			}
			if (at == 190'000u) // and the last of the file didn't reach the disk
				Check(truncate((Iso + ".part").c_str(), 170'000ll * 2048) == 0, "truncate");
			const Result r = Copy();
			Say("la app se cierra y se sigue", r);
			Check(r.whole && r.zeros == 0 && !Left(), "the app closed");
			std::printf("    %s", s_log.substr(s_log.find("Disc copy: goes on") == std::string::npos ? s_log.size() : s_log.find("Disc copy: goes on")).substr(0, s_log.size()).substr(0, 90).c_str());
			std::printf("\n");
		}
	}
	if (wanted("lleno"))
	{
		Clean();
		s_room = 100'000'000;
		Result r = Copy();
		Say("el disco de la PS4 se llena", r);
		Check(!r.whole && !Left(), "no room while it copies");
		Clean();
		s_free_gb = 0.2;
		r = Copy();
		Say("no hay espacio desde el principio", r);
		Check(!r.whole && !Left() && r.minutes < 0.2, "no room from the start");
	}
	if (wanted("muerta"))
	{
		Clean();
		s_drive.bad = [](uint32_t s) { return s >= 100'000; };
		Result r = Copy();
		Say("la segunda mitad no se lee", r);
		const bool kept = Left();
		s_drive.bad = [](uint32_t) { return false; };
		r = Copy();
		Say("  y se limpia", r);
		Check(kept && r.whole && r.zeros == 0, "half a disc");
	}
	if (wanted("yaesta"))
	{
		Clean();
		s_drive.bad = [](uint32_t s) { return s >= 60'000 && s < 64'000; };
		const Result r = Copy([](double) {
			if (PS4DiscCopy::StatusText().find("repasando") != std::string::npos)
				PS4DiscCopy::Cancel();
		});
		Say("□ en el repaso: termina ya", r);
		Check(r.whole && r.zeros >= 4000 && !Left(), "Square in the second look");
	}
	if (wanted("juego"))
	{
		// Played from the disc: 50 MB in a row, then jumps, then over a scratch. What the game's thread waits for.
		Clean();
		std::string error;
		const auto reader = PS4Disc::Reader::Open(error);
		uint8_t got[2048], want[2048];
		uint32_t wrong = 0, lost = 0;
		const auto read = [&](uint32_t sector) {
			Sector(sector, want);
			if (!reader->ReadSector(sector, got))
				lost++;
			else if (std::memcmp(got, want, 2048) != 0)
				wrong++;
			else
#ifdef VIEJO
				(void)0;
#else
				reader->ReadAhead();
#endif
		};
		double at = Now();
		for (uint32_t s = 50'000; s < 75'000; s++)
			read(s);
		std::printf("%-46s %7.2f MB/s\n", "jugar: 50 MB seguidos", 25'000 * 2048 / 1e6 / (Now() - at));
		at = Now();
		for (uint32_t i = 0; i < 300; i++)
			for (uint32_t k = 0, from = Mix(i) % 190'000; k < 40; k++)
				read(from + k);
		std::printf("%-46s %7.1f ms cada uno\n", "jugar: 300 saltos de 80 KB", (Now() - at) * 1000 / 300);
		Check(wrong == 0 && lost == 0, "a game's reads");
		s_drive.bad = [](uint32_t s) { return s >= 100'000 && s < 100'016; };
		at = Now();
		for (uint32_t s = 99'000; s < 101'000; s++)
			read(s);
		std::printf("%-46s %7.1f s, %u sectores perdidos de 2000 (16 rayados)\n", "jugar: pasar por una raya", Now() - at, lost);
		Check(wrong == 0 && lost == 16, "a game over a scratch");
		s_drive.out_from = s_now.load() + 1;
		Pass(5000);
		Check(!reader->ReadSector(7, got), "the disc is out");
	}
	if (wanted("final"))
	{
		Clean();
		s_drive.bad = [](uint32_t s) { return s >= 196'000; };
		const Result r = Copy();
		Say("los últimos 8 MB no se leen", r);
		Check(r.whole || Left(), "the end of the disc");
	}
	if (wanted("cancelar"))
	{
		Clean();
		const Result r = Copy([](double seconds) {
			if (seconds > 20)
				PS4DiscCopy::Cancel();
		});
		Say("se cancela", r);
		Check(!r.whole && !Left(), "cancelled");
	}
	Clean();
	std::printf("%s: %d mal; avisos de energía %d\n", only.empty() ? "todo" : only.c_str(), s_wrong, s_ticks.load());
	return s_wrong != 0;
}
