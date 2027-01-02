// SPDX-License-Identifier: GPL-3.0+
// (AI-assisted) PS4 CAM discovery follows Al-Azif/ps-disc-detect (see DISC_SUPPORT.md).
#include "PhysicalDisc.h"
#include "DiscCamABI.h"
#include "ForjaLang.h"
#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <mutex>
#include <sys/ioctl.h>
#include <thread>
#include <unistd.h>
#include <vector>

extern void ProbeLog(const char* format, ...);

namespace PS4Disc
{
	namespace
	{
		uint32_t BE32(const uint8_t* p) { return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3]; }
		uint32_t LE32(const uint8_t* p) { return uint32_t(p[3]) << 24 | uint32_t(p[2]) << 16 | uint32_t(p[1]) << 8 | p[0]; }
		void PutBE32(uint8_t* p, uint32_t n)
		{
			p[0] = n >> 24;
			p[1] = n >> 16;
			p[2] = n >> 8;
			p[3] = n;
		}
		bool DVDProfile(uint16_t profile)
		{
			switch (profile)
			{
				case 0xff61:
				case 0x10:
				case 0x11:
				case 0x12:
				case 0x13:
				case 0x14:
				case 0x15:
				case 0x16:
				case 0x1a:
				case 0x1b:
				case 0x2a:
				case 0x2b:
					return true;
				default:
					return false;
			}
		}
	} // namespace

	struct Reader::Impl
	{
		int fd = -1;
		uint32_t path = 0, target = 0, lun = 0, sense = 0;
		uint32_t cam_status = 0;
		uint64_t sectors_read = 0, read_retries = 0;
		Info info;
		std::string error;
		std::mutex mutex;
		bool failed = false;
		std::array<uint8_t, 2048> volume{}; // its volume description (703 in the app)
		bool silent = false; // the log already has this order's answer (703 in the app)
		int system_error = 0; // of the last order, where the system didn't take it (703 in the app)
		// 703 in the app: what a game read last, in pieces of up to 64 KiB, the least used one goes. Before, each 2 KiB were two orders to the
		// drive (is the disc there?, one sector): ~1.1 ms each in every PS4 whose log has them, so a game could load at ~0.9 MB/s at most, where
		// the PS2's drive gives 5.
		static constexpr uint32_t CacheRun = 32;
		struct Piece
		{
			uint32_t start = 0, count = 0;
			uint64_t used = 0;
			bool ahead = false; // ReadAhead's, not asked for yet
			std::vector<uint8_t> data;
		};
		std::array<Piece, 8> cache;
		uint64_t cache_turn = 0;
		uint32_t cache_run = CacheRun, next_piece = 0;
		bool cache_proven = false;
		// Around a scratch: a DVD corrects 16 sectors together, and one of them that won't read takes the others. A game that goes over it would wait for
		// the drive's tries (seconds) at each one.
		uint32_t rough_from = 0, rough_to = 0;
		struct BadGroup
		{
			uint32_t group = UINT32_MAX;
			std::chrono::steady_clock::time_point at{};
		};
		std::array<BadGroup, 16> bad_groups;
		unsigned bad_next = 0;
		std::chrono::steady_clock::time_point answered{}; // the drive's last good answer
		~Impl()
		{
			if (fd >= 0)
			{
				ProbeLog("Physical disc: closing handle sectors_read=%llu read_retries=%llu failed=%d\n",
					static_cast<unsigned long long>(sectors_read), static_cast<unsigned long long>(read_retries), failed);
				close(fd);
			}
		}

		bool SystemError(const char* operation)
		{
			const int code = errno;
			// 2026-10-19: the player reads these in the Disc panel, in the library's language (ForjaLang.h).
			error = code == EACCES || code == EPERM  ? ForjaLang::T("El sistema no deja usar la unidad de disco.") :
			        code == ENOENT || code == ENODEV ? ForjaLang::T("La unidad de disco no está disponible.") :
			                                           ForjaLang::T("Falló la lectura de la unidad. Mira el registro.");
			ProbeLog("Physical disc: %s errno=%d (%s)\n", operation, code, std::strerror(code));
			return false;
		}

		bool Connect()
		{
			const int xpt = open("/dev/xpt0", O_RDWR);
			if (xpt < 0)
				return SystemError("open /dev/xpt0");
			CAM::CCB ccb;
			ccb.Set<uint32_t>(CAM::Function, 3); // XPT_GDEVLIST
			std::memcpy(ccb.bytes + CAM::PeriphName, "cd", 3);
			const int result = ioctl(xpt, CAM::GetPassthrough, &ccb);
			const int saved_errno = errno;
			close(xpt);
			errno = saved_errno;
			if (result < 0)
				return SystemError("CAMGETPASSTHRU cd0");
			if (ccb.Get<uint32_t>(CAM::DeviceStatus) == 3 ||
				std::memcmp(ccb.bytes + CAM::PeriphName, "pass\0", 5) != 0)
			{
				error = ForjaLang::T("La unidad de disco no tiene dispositivo CAM pass.");
				return false;
			}
			char device[64];
			std::snprintf(device, sizeof(device), "/dev/pass%u", ccb.Get<uint32_t>(CAM::Unit));
			fd = open(device, O_RDWR);
			if (fd < 0)
				return SystemError(device);
			ccb = {};
			ccb.Set<uint32_t>(CAM::Function, 3);
			if (ioctl(fd, CAM::GetPassthrough, &ccb) < 0)
				return SystemError("CAMGETPASSTHRU pass");
			if (ccb.Get<uint32_t>(CAM::DeviceStatus) == 3)
			{
				error = ForjaLang::T("No se encontró la dirección de la unidad de disco.");
				return false;
			}
			path = ccb.Get<uint32_t>(CAM::Path);
			target = ccb.Get<uint32_t>(CAM::Target);
			lun = ccb.Get<uint32_t>(CAM::Lun);
			ProbeLog("Physical disc: cd0 -> %s path=%u target=%u lun=%u\n", device, path, target, lun);
			return true;
		}

		bool Command(const uint8_t* cdb, uint8_t length, void* data, uint32_t bytes, bool exact = true, uint32_t minimum = 0, uint32_t timeout_ms = 2000)
		{
			CAM::CCB ccb;
			ccb.Set<uint32_t>(CAM::Retry, 0);
			ccb.Set<uint32_t>(CAM::Function, 0x901); // XPT_SCSI_IO
			ccb.Set<uint32_t>(CAM::Path, path);
			ccb.Set<uint32_t>(CAM::Target, target);
			ccb.Set<uint32_t>(CAM::Lun, lun);
			// CAM_DEV_QFRZDIS: a failed request must not intentionally leave the device queue frozen.
			ccb.Set<uint32_t>(CAM::Flags, (bytes ? 0x40 : 0xc0) | 0x400); // DATA IN / no data; never DATA OUT
			ccb.Set<uint32_t>(CAM::Timeout, timeout_ms);
			ccb.Set<void*>(CAM::Data, data);
			ccb.Set<uint32_t>(CAM::DataSize, bytes);
			ccb.bytes[CAM::SenseSize] = 252;
			ccb.bytes[CAM::CdbSize] = length;
			ccb.bytes[CAM::Tag] = 0x20;
			std::memcpy(ccb.bytes + CAM::Cdb, cdb, length);
			sense = 0;
			cam_status = 0;
			system_error = 0;
			const auto begin = std::chrono::steady_clock::now();
			const int result = ioctl(fd, CAM::Command, &ccb);
			const int saved_errno = errno;
			const double elapsed_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - begin).count();
			if (result < 0)
			{
				ProbeLog("Physical disc: ioctl failed opcode=%02x bytes=%u timeout_ms=%u elapsed_ms=%.2f\n", cdb[0], bytes, timeout_ms, elapsed_ms);
				errno = system_error = saved_errno;
				return SystemError("CAMIOCOMMAND");
			}
			const uint32_t status = cam_status = ccb.Get<uint32_t>(CAM::Status);
			const uint32_t residual = ccb.Get<uint32_t>(CAM::Residual);
			if ((status & 0x3f) == 1 && residual <= bytes && bytes - residual >= minimum && (!exact || residual == 0))
			{
				error.clear();
				answered = std::chrono::steady_clock::now();
				return true;
			}
			if ((status & 0xbf) == 0x8c && ccb.bytes[CAM::ScsiStatus] == 2)
			{
				const uint8_t* s = ccb.bytes + CAM::Sense;
				if ((s[0] & 0x7e) == 0x72)
					sense = (s[1] & 15) << 16 | s[2] << 8 | s[3];
				else
					sense = (s[2] & 15) << 16 | (s[7] >= 5 ? s[12] << 8 : 0) | (s[7] >= 6 ? s[13] : 0);
			}
			error = (status & 0x3f) == 0x0b        ? ForjaLang::T("La unidad tardó demasiado. Espera y actualiza Disco.") :
			        (sense & 0xffff00) == 0x023a00 ? ForjaLang::T("No hay disco. Mete un DVD de PS2 y actualiza.") :
			        (sense >> 16) == 6             ? ForjaLang::T("Cambió el disco. Actualiza el panel Disco.") :
			        (sense & 0xffff00) == 0x020400 ? ForjaLang::T("La unidad se está preparando. Actualiza en unos segundos.") :
			        (sense & 0xffff00) == 0x023000 ? ForjaLang::T("La unidad no puede leer este tipo de disco.") :
			                                         ForjaLang::T("Falló una orden al disco. Mira el registro y actualiza.");
			if (!silent)
				ProbeLog("Physical disc: opcode=%02x CAM=%08x SCSI=%02x sense=%06x residual=%u/%u timeout_ms=%u elapsed_ms=%.2f queue_frozen=%d (%s)\n",
				cdb[0], status, ccb.bytes[CAM::ScsiStatus], sense, residual, bytes, timeout_ms, elapsed_ms, (status & 0x40) != 0, error.c_str());
			return false;
		}

		bool Ready()
		{
			const uint8_t cdb[6]{}; // TEST UNIT READY; do not swallow media changes during play.
			return Command(cdb, sizeof(cdb), nullptr, 0, true, 0, 5000);
		}

		bool Read(uint32_t sector, uint32_t count, uint8_t* data)
		{
			if (!count || count > 16 || sector >= info.sectors || count > info.sectors - sector)
				return false;
			// v0.95 identified Iron Man with 2 KiB reads, then timed out prefetching
			// 32 KiB at LBA 16. Use the same single-sector transfer for probe and VM.
			// The fallback still needs proper testing on the physical PS4 drive.
			std::array<uint8_t, 2048> buffer{};
			for (uint32_t i = 0; i < count; ++i)
			{
				uint8_t cdb[12]{0xa8};
				PutBE32(cdb + 2, sector + i);
				PutBE32(cdb + 6, 1);
				if (!Command(cdb, sizeof(cdb), buffer.data(), buffer.size(), true, 0, 5000))
				{
					ProbeLog("Physical disc: single-sector read failed LBA=%u\n", sector + i);
					// Only retry a transport timeout once, after confirming that the same
					// media is still ready. Never swallow Unit Attention or retry removal.
					if ((cam_status & 0x3f) != 0x0b || !Ready())
						return false;
					++read_retries;
					ProbeLog("Physical disc: retry LBA=%u count=1 timeout_ms=8000\n", sector + i);
					if (!Command(cdb, sizeof(cdb), buffer.data(), buffer.size(), true, 0, 8000))
						return false;
					ProbeLog("Physical disc: recovered read LBA=%u\n", sector + i);
				}
				std::memcpy(data + i * 2048, buffer.data(), buffer.size());
				++sectors_read;
				if (sectors_read <= 8 || sectors_read % 1024 == 0)
					ProbeLog("Physical disc: read OK LBA=%u count=1 total_sectors=%llu\n", sector + i, static_cast<unsigned long long>(sectors_read));
			}
			return true;
		}

		// 703 in the app: what the last order that failed means.
		Fault Classify() const
		{
			if (system_error != 0)
				return system_error == ENXIO || system_error == ENODEV || system_error == ENOENT || system_error == EBADF ? Fault::Gone : Fault::Refused;
			switch (cam_status & 0x3f)
			{
				case 0x06: // the request isn't valid
				case 0x12: // more data than asked
				case 0x15: // the order's length
				case 0x1a: // too big
					return Fault::Refused;
				case 0x07: // no such path
				case 0x08: // no such device
				case 0x0a: // it doesn't answer to its address
				case 0x11: // no adapter
					return Fault::Gone;
				case 0x0c: // the drive says why
					break;
				default: // the time ran out, the queue was emptied...
					return Fault::Slow;
			}
			if ((sense & 0xffff00) == 0x023a00 || (sense & 0xffff00) == 0x062800)
				return Fault::Gone; // no disc, or it may be another one
			if ((sense >> 16) == 2 || (sense >> 16) == 6)
				return Fault::Slow; // not ready: it spins up again; or it started over after an order that ran out of time
			return (sense >> 16) == 5 ? Fault::Refused : Fault::Unreadable;
		}

		// One READ(12), once.
		Fault Run(uint32_t sector, uint32_t count, uint8_t* data, uint32_t timeout_ms)
		{
			if (!count || sector >= info.sectors || count > info.sectors - sector)
				return Fault::Refused;
			uint8_t cdb[12]{0xa8};
			PutBE32(cdb + 2, sector);
			PutBE32(cdb + 6, count);
			if (!Command(cdb, sizeof(cdb), data, count * 2048, true, 0, timeout_ms))
				return Classify();
			sectors_read += count;
			return Fault::None;
		}

		// The drive says "it changed" also after it starts over by itself: the same size and the same volume description is the same disc.
		bool StillSame(uint32_t wait_ms)
		{
			const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(wait_ms);
			while (!Ready())
			{
				if (system_error != 0 || (sense & 0xffff00) == 0x023a00 || std::chrono::steady_clock::now() >= end)
					return false;
				Pause((sense >> 16) == 6 ? 50 : 500, nullptr);
			}
			std::array<uint8_t, 8> size{};
			const uint8_t capacity[10]{0x25};
			if (!Command(capacity, sizeof(capacity), size.data(), 8) || BE32(size.data()) + 1 != info.sectors)
				return false;
			std::array<uint8_t, 2048> now{};
			bool same = false;
			for (int tries = 0; tries < 2 && !same; tries++)
				same = Run(16, 1, now.data(), 8000) == Fault::None && now == volume;
			ProbeLog("Physical disc: the drive started over: %s\n", same ? "the same disc" : "another disc, or it can't be read");
			return same;
		}

		static void Pause(uint32_t ms, const std::atomic<bool>* stop)
		{
			for (uint32_t slept = 0; slept < ms && !(stop && stop->load(std::memory_order_relaxed)); slept += 50)
				std::this_thread::sleep_for(std::chrono::milliseconds(50));
		}

		// What a game reads (703 in the app). Null, with `fault`: that sector can't be read.
		const uint8_t* Cached(uint32_t sector, Fault& fault)
		{
			fault = Fault::None;
			for (Piece& piece : cache)
				if (piece.count != 0 && sector >= piece.start && sector - piece.start < piece.count)
				{
					piece.used = ++cache_turn;
					if (piece.ahead) // the game came to what was read ahead of it: what follows, too
					{
						piece.ahead = false;
						next_piece = piece.start + piece.count;
					}
					return piece.data.data() + static_cast<size_t>(sector - piece.start) * 2048;
				}
			Piece* piece = &cache[0];
			for (Piece& one : cache)
				if (one.used < piece->used)
					piece = &one;
			piece->count = 0;
			piece->ahead = false;
			piece->data.resize(static_cast<size_t>(CacheRun) * 2048);
			// The disc may have been taken out while the game read nothing: the drive says it once, and its next order would be this read.
			if (std::chrono::steady_clock::now() - answered > std::chrono::seconds(2) && !Ready())
			{
				fault = StillSame(20000) ? Fault::None : Fault::Gone;
				if (fault != Fault::None)
					return nullptr;
			}
			const uint32_t to_group_end = 16 - sector % 16;
			BadGroup* known = nullptr;
			for (BadGroup& bad : bad_groups)
				if (bad.group == sector / 16)
					known = &bad;
			if (known && std::chrono::steady_clock::now() - known->at < std::chrono::seconds(10))
			{
				fault = Fault::Unreadable;
				return nullptr;
			}
			for (unsigned tries = known ? 1 : 0;;)
			{
				const bool rough = sector >= rough_from && sector < rough_to;
				const uint32_t count = std::min(std::min(cache_run, rough ? to_group_end : cache_run), info.sectors - sector);
				fault = Run(sector, count, piece->data.data(), 8000);
				if (fault == Fault::None)
				{
					cache_proven = true;
					piece->start = sector;
					piece->count = count;
					piece->used = ++cache_turn;
					next_piece = sector + count;
					return piece->data.data();
				}
				if ((fault == Fault::Gone || fault == Fault::Slow) && !StillSame(20000))
				{
					fault = Fault::Gone;
					return nullptr;
				}
				if (count > 1 && !cache_proven && (sense >> 16) != 3) // 706 in the app: 3 is the disc's fault, not the length's
				{
					cache_run = count / 2; // no read this long has worked yet: it may be the drive, not the disc
					ProbeLog("Physical disc: reads of %u sectors from now on (LBA=%u)\n", cache_run, sector);
					continue;
				}
				if (count > to_group_end) // what doesn't read is further on, maybe: a group at a time as far as this one went
				{
					rough_from = sector;
					rough_to = sector + count;
					continue;
				}
				// A scratch: only that sector, twice.
				fault = Run(sector, 1, piece->data.data(), 8000);
				if (fault == Fault::None)
				{
					piece->start = sector;
					piece->count = 1;
					piece->used = ++cache_turn;
					++read_retries;
					return piece->data.data();
				}
				if ((fault == Fault::Gone || fault == Fault::Slow) && !StillSame(20000))
				{
					fault = Fault::Gone;
					return nullptr;
				}
				if (++tries >= 2)
				{
					if (!known)
					{
						known = &bad_groups[bad_next++ % bad_groups.size()];
						known->group = sector / 16;
					}
					known->at = std::chrono::steady_clock::now();
					fault = Fault::Unreadable;
					return nullptr;
				}
			}
		}

		// 705 in the app: a disc that's no use (another console's, a film, one that can't be read) is in the drive. True when it's taken out.
		bool WaitForAnother(const std::atomic<bool>* stop, std::atomic<Waiting>* waiting)
		{
			waiting->store(Waiting::Another, std::memory_order_relaxed);
			while (!(stop && stop->load(std::memory_order_relaxed)))
			{
				silent = true;
				const bool same = Ready();
				silent = false;
				if (!same && (sense & 0xffff00) != 0x023000) // 706 in the app: 02/30, "this kind of disc isn't for me", is the same one still
				{
					ProbeLog("Physical disc: the one that was no use is out (sense=%06x)\n", sense);
					return true;
				}
				Pause(1500, stop);
			}
			return false;
		}

		// 703 in the app: a disc just put in isn't ready for 10 to 30 seconds, and the first answers are "no disc", "it changed" or "getting ready".
		// Before, two orders were tried, and the panel stayed in "the drive is getting ready" until Triangle was pressed at the right time.
		// With `waiting` it also waits for a disc to be put in.
		bool WaitForDisc(const std::atomic<bool>* stop, std::atomic<Waiting>* waiting)
		{
			using Clock = std::chrono::steady_clock;
			const auto stopped = [&]() { return stop && stop->load(std::memory_order_relaxed); };
			Clock::time_point since{}; // it spins up, or answers nothing
			bool quiet = false;
			for (unsigned changes = 0; !stopped();)
			{
				silent = quiet;
				const bool ready = Ready();
				silent = false;
				if (ready)
					return true;
				const Fault fault = Classify();
				if (system_error != 0 || (fault == Fault::Gone && (cam_status & 0x3f) != 0x0c))
					return false; // the drive itself
				if ((sense & 0xffff00) == 0x023000) // 706 in the app: it can't read this kind of disc. It was taken for one that is getting ready, for a minute
				{
					error = ForjaLang::T("Disco no compatible. Esta versión solo lee DVD de PS2.");
					return false;
				}
				if ((sense >> 16) == 6)
				{
					quiet = false;
					if (++changes < 20)
						continue; // it says once that the disc changed, and then how it is
				}
				else if (fault == Fault::Slow)
				{
					quiet = false;
					if (since == Clock::time_point{})
						since = Clock::now();
					else if (Clock::now() - since > std::chrono::seconds(60))
						return false;
					if (waiting)
						waiting->store(Waiting::SpinningUp, std::memory_order_relaxed);
					Pause(1000, stop);
					continue;
				}
				else if ((sense & 0xffff00) != 0x023a00)
					return false;
				if (!waiting)
					return false; // no disc, and nobody waits for one
				quiet = true; // the same answer each second and a half: once in the log is enough
				changes = 0;
				since = {};
				waiting->store(Waiting::NoDisc, std::memory_order_relaxed);
				Pause(1500, stop);
			}
			error.clear();
			return false;
		}

		bool Identify(const std::atomic<bool>* stop, std::atomic<Waiting>* waiting, bool another)
		{
			if (!Connect())
				return false;
			if (another && waiting && !WaitForAnother(stop, waiting))
				return false;
			if (!WaitForDisc(stop, waiting))
				return false;
			if (waiting)
				waiting->store(Waiting::Reading, std::memory_order_relaxed);
			ProbeLog("Physical disc: drive ready; querying DVD profile\n");
			std::array<uint8_t, 2052> response{};
			const uint8_t config[10]{0x46, 0, 0, 0, 0, 0, 0, 8, 4, 0};
			if (!Command(config, sizeof(config), response.data(), response.size(), false, 8))
				return false;
			const uint16_t profile = uint16_t(response[6]) << 8 | response[7];
			ProbeLog("Physical disc: current profile=%04x\n", profile);
			if (!DVDProfile(profile))
			{
				error = profile == 0 ? ForjaLang::T("No hay disco.") : ForjaLang::T("Disco no compatible. Esta versión solo lee DVD de PS2.");
				return false;
			}
			response.fill(0);
			const uint8_t capacity[10]{0x25};
			if (!Command(capacity, sizeof(capacity), response.data(), 8))
				return false;
			const uint32_t last = BE32(response.data());
			if (BE32(response.data() + 4) != 2048 || last < 16 || last >= 0x800000)
			{
				error = ForjaLang::T("Tamaño de sector o capacidad del DVD no compatible.");
				return false;
			}
			info.sectors = last + 1;
			response.fill(0);
			const uint8_t physical[12]{0xad, 0, 0, 0, 0, 0, 0, 0, 8, 4, 0, 0};
			if (!Command(physical, sizeof(physical), response.data(), response.size(), false, 20))
				return false;
			if ((unsigned(response[0]) << 8 | response[1]) < 18)
			{
				error = ForjaLang::T("El DVD no dio su descripción completa.");
				return false;
			}
			const unsigned layers = (response[6] >> 5) & 3;
			if (layers > 1)
			{
				error = ForjaLang::T("Capas del DVD no compatibles.");
				return false;
			}
			if (layers)
			{
				info.dual_type = (response[6] & 0x10) ? 2 : 1;
				const uint32_t first = BE32(response.data() + 8) & 0xffffff;
				const uint32_t end = BE32(response.data() + (info.dual_type == 2 ? 16 : 12)) & 0xffffff;
				if (end < first || end - first + 1 >= info.sectors)
				{
					error = ForjaLang::T("El cambio de capa del DVD no es válido.");
					return false;
				}
				info.layer1_start = end - first + 1;
			}
			// Bounded ISO9660 root traversal. No dependency on the running VM's global CDVD.
			std::array<uint8_t, 2048> pvd{};
			if (!Read(16, 1, pvd.data()))
				return false;
			if (pvd[0] != 1 || std::memcmp(pvd.data() + 1, "CD001\1", 6) != 0 ||
				pvd[128] != 0 || pvd[129] != 8 || pvd[156] < 34)
			{
				error = ForjaLang::T("Este DVD no tiene un sistema de archivos ISO9660 compatible.");
				return false;
			}
			volume = pvd;
			const uint32_t root = LE32(pvd.data() + 158), root_size = LE32(pvd.data() + 166);
			if (!root_size || root_size > 65536 || root != BE32(pvd.data() + 162) || root_size != BE32(pvd.data() + 170))
			{
				error = ForjaLang::T("La carpeta raíz del DVD no es compatible.");
				return false;
			}
			const uint32_t blocks = (root_size + 2047) / 2048;
			if (root >= info.sectors || blocks > info.sectors - root)
				return false;
			std::vector<uint8_t> directory(blocks * 2048);
			for (uint32_t i = 0; i < blocks; i += 16)
				if (!Read(root + i, std::min(16u, blocks - i), directory.data() + i * 2048))
					return false;
			for (size_t offset = 0; offset < root_size;)
			{
				const uint8_t* record = directory.data() + offset;
				const unsigned length = record[0];
				if (!length)
				{
					offset = (offset / 2048 + 1) * 2048;
					continue;
				}
				if (length < 34 || length > root_size - offset || length > 2048 - offset % 2048 || record[32] > length - 33)
					break;
				std::string name(reinterpret_cast<const char*>(record + 33), record[32]);
				for (char& c : name)
					c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
				if ((name == "SYSTEM.CNF;1" || name == "SYSTEM.CNF") && !(record[25] & 0x82))
				{
					const uint32_t extent = LE32(record + 2), size = LE32(record + 10);
					if (!size || size > 32768 || extent != BE32(record + 6) || size != BE32(record + 14))
						break;
					std::vector<uint8_t> cnf(((size + 2047) / 2048) * 2048);
					if (!Read(extent, static_cast<uint32_t>(cnf.size() / 2048), cnf.data()))
						return false;
					std::string text(reinterpret_cast<const char*>(cnf.data()), size);
					for (char& c : text)
						c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
					size_t pos = 0;
					while (pos < text.size())
					{
						const size_t end = text.find_first_of("\r\n", pos);
						std::string line = text.substr(pos, end == std::string::npos ? end : end - pos);
						line.erase(0, line.find_first_not_of(" \t"));
						if (line.compare(0, 5, "BOOT2") == 0)
						{
							const size_t eq = line.find_first_not_of(" \t", 5);
							const size_t colon = line.find(':', eq);
							if (eq != std::string::npos && line[eq] == '=' && colon != std::string::npos && line.find("CDROM", eq) < colon)
							{
								const size_t first = line.find_first_not_of("\\/ \t", colon + 1);
								if (first != std::string::npos)
								{
									std::string serial = line.substr(first, line.find_first_of("; \t", first) - first);
									const size_t slash = serial.find_last_of("\\/");
									if (slash != std::string::npos)
										serial.erase(0, slash + 1);
									serial.erase(std::remove(serial.begin(), serial.end(), '.'), serial.end());
									std::replace(serial.begin(), serial.end(), '_', '-');
									if (!serial.empty() && serial.size() <= 64)
									{
										info.serial = serial;
										ProbeLog("Physical disc: PS2 DVD %s sectors=%u dual=%d layer1=%u\n", serial.c_str(), info.sectors, info.dual_type, info.layer1_start);
										return true;
									}
								}
							}
						}
						if (end == std::string::npos)
							break;
						pos = end + 1;
					}
					break;
				}
				offset += length;
			}
			error = ForjaLang::T("SYSTEM.CNF no tiene la línea BOOT2 de la PS2.");
			return false;
		}
	};

	Reader::Reader()
		: m_impl(std::make_unique<Impl>())
	{
	}
	Reader::~Reader() = default;
	std::unique_ptr<Reader> Reader::Open(std::string& error, const std::atomic<bool>* stop, std::atomic<Waiting>* waiting, bool another)
	{
		ProbeLog("Physical disc: detection started (703 in the app: %s)\n", another ? "waits for another disc" : waiting ? "waits for a disc" : "once");
		if (waiting)
			waiting->store(another ? Waiting::Another : Waiting::Reading, std::memory_order_relaxed);
		auto reader = std::unique_ptr<Reader>(new Reader());
		if (!reader->m_impl->Identify(stop, waiting, another))
		{
			if (stop && stop->load(std::memory_order_relaxed))
			{
				error.clear();
				return {};
			}
			error = reader->m_impl->error.empty() ? std::string(ForjaLang::T("Los datos del disco no son válidos.")) : reader->m_impl->error;
			ProbeLog("Physical disc: probe failed: %s\n", error.c_str());
			return {};
		}
		error.clear();
		return reader;
	}
	const Info& Reader::GetInfo() const { return m_impl->info; }
	bool Reader::CheckMedia()
	{
		std::lock_guard<std::mutex> lock(m_impl->mutex);
		if (m_impl->failed)
			return false;
		if (!m_impl->Ready() && !m_impl->StillSame(20000))
			m_impl->failed = true;
		return !m_impl->failed;
	}
	Fault Reader::ReadRun(uint32_t sector, uint32_t count, uint8_t* buffer, uint32_t timeout_ms)
	{
		auto& r = *m_impl;
		std::lock_guard<std::mutex> lock(r.mutex);
		return r.failed ? Fault::Gone : r.Run(sector, count, buffer, timeout_ms);
	}
	bool Reader::StillSame(uint32_t wait_ms)
	{
		auto& r = *m_impl;
		std::lock_guard<std::mutex> lock(r.mutex);
		return !r.failed && r.StillSame(wait_ms);
	}
	void Reader::FullSpeed()
	{
		auto& r = *m_impl;
		std::lock_guard<std::mutex> lock(r.mutex);
		const uint8_t cdb[12]{0xbb, 0, 0xff, 0xff, 0xff, 0xff}; // SET CD SPEED: the most it can, for reading. It carries no data.
		const bool taken = r.Command(cdb, sizeof(cdb), nullptr, 0, true, 0, 5000);
		ProbeLog("Physical disc: full speed %s\n", taken ? "asked for" : "not taken by the drive: it stays as it was");
		r.error.clear();
	}
	bool Reader::ReadSector(uint32_t sector, uint8_t* buffer)
	{
		auto& r = *m_impl;
		std::lock_guard<std::mutex> lock(r.mutex);
		if (r.failed || sector >= r.info.sectors)
			return false;
		Fault fault;
		const uint8_t* const data = r.Cached(sector, fault);
		if (!data)
		{
			// Never return stale sectors or silently switch media after removal. A scratch stops only its sector (703 in the app): the game asks for it
			// again or does without it; before, it was the end of every read, and the game stayed there.
			r.failed = fault == Fault::Gone;
			ProbeLog("Physical disc: LBA=%u can't be read (%s)\n", sector, r.failed ? "the disc isn't there: leave the game and refresh Disc" : "the disc");
			return false;
		}
		std::memcpy(buffer, data, 2048);
		return true;
	}
	void Reader::ReadAhead()
	{
		auto& r = *m_impl;
		std::lock_guard<std::mutex> lock(r.mutex);
		if (r.failed || !r.cache_proven || r.next_piece == 0 || r.next_piece >= r.info.sectors)
			return;
		const uint32_t from = r.next_piece;
		r.next_piece = 0;
		for (const auto& piece : r.cache)
			if (piece.count != 0 && from >= piece.start && from - piece.start < piece.count)
				return;
		if (from >= r.rough_from && from < r.rough_to)
			return;
		auto* piece = &r.cache[0];
		for (auto& one : r.cache)
			if (one.used < piece->used)
				piece = &one;
		piece->count = 0;
		piece->data.resize(static_cast<size_t>(Impl::CacheRun) * 2048);
		const uint32_t count = std::min(r.cache_run, r.info.sectors - from);
		const Fault fault = r.Run(from, count, piece->data.data(), 4000);
		if (fault == Fault::None)
		{
			piece->start = from;
			piece->count = count;
			piece->used = ++r.cache_turn;
			piece->ahead = true;
		}
		else if (fault != Fault::Unreadable && fault != Fault::Refused && !r.StillSame(20000))
			r.failed = true;
		else
		{
			r.rough_from = from;
			r.rough_to = from + count;
		}
	}
} // namespace PS4Disc
