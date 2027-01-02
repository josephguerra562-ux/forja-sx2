// SPDX-License-Identifier: GPL-3.0+
// (AI-assisted) Forja SX2 (compilation 41): a PS2 DVD in the PS4's drive copied to /data/ForjaSX2/roms as an .iso, so a player
// with the disc keeps a copy of it on the console, and the disc in the drive then starts that copy (GameMenu.cpp).
//
// As PS5SX2 does it on the PS5 (swordpdf's ps5/coreorbis/orbis-shims/ProsperoDiscDump.cpp, GPL-3.0-or-later): the copy goes to
// a .part file renamed to .iso at the end, a sector that won't read is written as zeros and counted, and the log gives the speed
// every 5 %, as a DVD multiple (1x = 1.385 MB/s). Nothing is ever written to the disc. The reads go through Forja's own CAM transport
// (PhysicalDisc.cpp, after Al-Azif's ps-disc-detect), not PS5SX2's device nodes. The CRC-32 of the whole image is logged, to compare
// with redump.org. The PS4's drive reads DVDs only: PS2 CD games can't be copied.
//
// 703 in the app: players said that a copy stays at one place. The first read that failed left the rest of the disc at one sector an order
// (~1.1 ms each in the logs: 1.8 MB/s at most), and each sector of a scratch took up to 18 seconds before the next one. Now:
// - one thread reads and another one writes, so the drive doesn't stop while the console's disk does;
// - the reads are as long as the drive takes them (found as it goes: 64 KiB, then 128);
// - a place that won't read is left for the end and the copy goes on, further each time while nothing reads (as GNU ddrescue does); what was left
//   is tried again at the end, for a limited time;
// - what is copied stays when the disc is taken out, the drive gives up or the app closes: the next copy of the same disc goes on from there.
#include "DiscCopy.h"
#include "ForjaDisco.h"
#include "ForjaLang.h"

#include <zlib.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <deque>
#include <dirent.h>
#include <fcntl.h>
#include <mutex>
#include <orbis/SystemService.h>
#include <pthread.h>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

extern void ProbeLog(const char* format, ...);

namespace
{
	constexpr const char* RomsDirectory = "/data/ForjaSX2/roms";
	constexpr uint32_t SectorBytes = 2048;
	constexpr uint32_t BlockSectors = 512; // 1 MiB a write
	constexpr uint32_t BlockBytes = BlockSectors * SectorBytes;
	constexpr uint32_t Blocks = 16; // read and not written yet, at most
	constexpr uint32_t Group = 16; // what a DVD corrects together: one of its sectors that won't read takes them all
	constexpr uint32_t FarthestJump = 8192; // sectors: 16 MiB
	constexpr uint32_t NoteEvery = 128; // blocks
	constexpr double DvdSpeed = 1.385; // MB/s at 1x

	using Clock = std::chrono::steady_clock;
	using PS4Disc::Fault;

	double Seconds(Clock::time_point from) { return std::chrono::duration<double>(Clock::now() - from).count(); }

	std::atomic<PS4DiscCopy::State> s_state{PS4DiscCopy::State::Idle};
	std::atomic<bool> s_cancel{false};
	std::atomic<bool> s_finished{false};
	std::atomic<uint32_t> s_done{0};
	std::atomic<uint32_t> s_total{0};
	std::atomic<uint32_t> s_left{0}; // sectors left for the end
	std::atomic<bool> s_rough{false}; // in a place that doesn't read well
	std::atomic<bool> s_second_look{false};
	std::mutex s_mutex; // guards the ones below
	std::string s_title, s_path, s_message;
	std::unique_ptr<PS4Disc::Reader> s_reader;
	struct Moment
	{
		Clock::time_point at;
		uint32_t done;
	};
	std::deque<Moment> s_moments; // the last seconds, for the speed
	pthread_t s_thread{};
	bool s_thread_live = false;

	// A file name from the game's title: no path or reserved characters (": " becomes " - ", as PS5SX2 does).
	std::string SafeName(const std::string& title)
	{
		std::string name;
		for (size_t i = 0; i < title.size(); i++)
		{
			const char c = title[i];
			if (c == ':' && i + 1 < title.size() && title[i + 1] == ' ')
				name += " -";
			else if (c == '/' || c == '\\' || c == ':' || c == '*' || c == '?' || c == '"' || c == '<' || c == '>' || c == '|')
				name += ' ';
			else if (static_cast<unsigned char>(c) >= 32)
				name += c;
		}
		while (!name.empty() && (name.back() == ' ' || name.back() == '.'))
			name.pop_back();
		while (!name.empty() && name.front() == ' ')
			name.erase(0, 1);
		return name.empty() ? "Disco PS2" : name;
	}

	void Finish(PS4DiscCopy::State state, const std::string& message)
	{
		{
			std::lock_guard lock(s_mutex);
			s_message = message;
		}
		s_state.store(state, std::memory_order_release);
		s_finished.store(true, std::memory_order_release);
		ProbeLog("Disc copy: %s\n", message.c_str());
	}

	struct Range
	{
		uint32_t from, count;
	};

	// What is known of a .part file, next to it: whose it is, how far it goes, each MiB's CRC-32 and what was left for the end.
	struct Notes
	{
		std::vector<uint32_t> crcs; // one a block: its size is how far the copy goes
		std::vector<Range> holes;
	};
	struct NotesHead
	{
		char magic[8];
		char serial[64];
		uint32_t sectors, blocks, holes, reserved;
	};
	constexpr char NotesMagic[8] = {'F', 'J', 'C', 'O', 'P', 'I', 'A', '1'};

	bool SaveNotes(const std::string& path, const PS4Disc::Info& info, const Notes& notes)
	{
		NotesHead head{};
		std::memcpy(head.magic, NotesMagic, sizeof(head.magic));
		std::strncpy(head.serial, info.serial.c_str(), sizeof(head.serial) - 1);
		head.sectors = info.sectors;
		head.blocks = static_cast<uint32_t>(notes.crcs.size());
		const uint64_t end = static_cast<uint64_t>(head.blocks) * BlockSectors;
		std::vector<Range> holes; // the reader may be further on than the writer
		for (const Range& hole : notes.holes)
			if (hole.from < end)
				holes.push_back({hole.from, static_cast<uint32_t>(std::min<uint64_t>(hole.count, end - hole.from))});
		head.holes = static_cast<uint32_t>(holes.size());
		uLong check = crc32(0L, reinterpret_cast<const Bytef*>(&head), sizeof(head));
		check = crc32(check, reinterpret_cast<const Bytef*>(notes.crcs.data()), static_cast<uInt>(notes.crcs.size() * sizeof(uint32_t)));
		check = crc32(check, reinterpret_cast<const Bytef*>(holes.data()), static_cast<uInt>(holes.size() * sizeof(Range)));
		const uint32_t check32 = static_cast<uint32_t>(check);
		const std::string apart = path + ".new";
		std::FILE* const file = std::fopen(apart.c_str(), "wb");
		if (!file)
			return false;
		bool good = std::fwrite(&head, sizeof(head), 1, file) == 1;
		good = (notes.crcs.empty() || std::fwrite(notes.crcs.data(), sizeof(uint32_t), notes.crcs.size(), file) == notes.crcs.size()) && good;
		good = (holes.empty() || std::fwrite(holes.data(), sizeof(Range), holes.size(), file) == holes.size()) && good;
		good = std::fwrite(&check32, sizeof(check32), 1, file) == 1 && good;
		good = std::fclose(file) == 0 && good;
		if (good && std::rename(apart.c_str(), path.c_str()) == 0)
			return true;
		unlink(apart.c_str());
		return false;
	}

	bool LoadNotes(const std::string& path, const PS4Disc::Info& info, Notes& notes)
	{
		std::FILE* const file = std::fopen(path.c_str(), "rb");
		if (!file)
			return false;
		NotesHead head{};
		const uint32_t most = (info.sectors + BlockSectors - 1) / BlockSectors;
		bool good = std::fread(&head, sizeof(head), 1, file) == 1 && std::memcmp(head.magic, NotesMagic, sizeof(head.magic)) == 0 &&
		            std::strncmp(head.serial, info.serial.c_str(), sizeof(head.serial) - 1) == 0 && head.sectors == info.sectors && head.blocks > 0 &&
		            head.blocks <= most && head.holes <= 1u << 20;
		if (good)
		{
			notes.crcs.resize(head.blocks);
			notes.holes.resize(head.holes);
			uint32_t check32 = 0;
			good = std::fread(notes.crcs.data(), sizeof(uint32_t), head.blocks, file) == head.blocks &&
			       std::fread(notes.holes.data(), sizeof(Range), head.holes, file) == head.holes && std::fread(&check32, sizeof(check32), 1, file) == 1;
			uLong check = crc32(0L, reinterpret_cast<const Bytef*>(&head), sizeof(head));
			check = crc32(check, reinterpret_cast<const Bytef*>(notes.crcs.data()), static_cast<uInt>(head.blocks * sizeof(uint32_t)));
			check = crc32(check, reinterpret_cast<const Bytef*>(notes.holes.data()), static_cast<uInt>(head.holes * sizeof(Range)));
			good = good && static_cast<uint32_t>(check) == check32;
			for (const Range& hole : notes.holes)
				good = good && hole.count > 0 && hole.from < info.sectors && hole.count <= info.sectors - hole.from;
		}
		std::fclose(file);
		if (!good)
			notes = {};
		return good;
	}

	// The copies that were cut, of other discs: their room is for this one when there isn't enough.
	// needed_gb (706 in the app): what is missing. They only go if with them there is enough room.
	void RemoveOtherParts(const std::string& mine, double needed_gb)
	{
		DIR* const folder = opendir(RomsDirectory);
		if (!folder)
			return;
		const std::string ending = ".part.nota";
		std::vector<std::string> notes;
		while (const dirent* const entry = readdir(folder))
		{
			const std::string path = std::string(RomsDirectory) + "/" + entry->d_name;
			if (path.size() > ending.size() && path.compare(path.size() - ending.size(), ending.size(), ending) == 0 && path != mine)
				notes.push_back(path);
		}
		closedir(folder);
		double theirs_gb = 0;
		for (const std::string& path : notes)
			if (struct stat info{}; stat(path.substr(0, path.size() - 5).c_str(), &info) == 0)
				theirs_gb += info.st_size / 1e9;
		if (theirs_gb < needed_gb)
			return;
		for (const std::string& path : notes)
		{
			ProbeLog("Disc copy: not enough room: the unfinished %s goes\n", path.c_str());
			unlink(path.substr(0, path.size() - 5).c_str()); // without ".nota"
			unlink(path.c_str());
		}
	}

	enum class Stop
	{
		None,
		Cancelled,
		Media, // the disc isn't there
		Stuck, // it is, and nothing of it reads
		Write,
	};

	class Copier
	{
	public:
		Copier(std::unique_ptr<PS4Disc::Reader> reader, std::string title, std::string path)
			: m_reader(std::move(reader))
			, m_info(m_reader->GetInfo())
			, m_title(std::move(title))
			, m_path(std::move(path))
			, m_part(m_path + ".part")
			, m_notes_path(m_path + ".part.nota")
		{
		}
		~Copier()
		{
			if (m_fd >= 0)
				close(m_fd);
		}
		void Run();

	private:
		struct Block
		{
			std::vector<uint8_t> data;
			uint32_t index = 0, sectors = 0;
		};

		// The order waits at most this long. The drive itself gives up before, after its own tries.
		static constexpr uint32_t ReadMs = 10000, GroupMs = 6000, SectorMs = 4000;

		uint32_t BlockCount() const { return (m_info.sectors + BlockSectors - 1) / BlockSectors; }
		uint32_t SectorsOf(uint32_t block) const { return std::min(BlockSectors, m_info.sectors - block * BlockSectors); }
		bool OpenPart();
		bool WriteAt(uint32_t sector, const uint8_t* data, size_t bytes);
		bool ReadAt(uint32_t sector, uint8_t* data, size_t bytes) const;
		static void* WriterThread(void* self)
		{
			pthread_setname_np(pthread_self(), "PS4 disc write");
			static_cast<Copier*>(self)->Writes();
			return nullptr;
		}
		void Writes();
		Stop Reads();
		Stop Fill(uint32_t sector, uint32_t count, uint8_t* out);
		Stop SecondLook();
		Stop Again(uint32_t sector, uint32_t count, uint8_t* data, uint32_t timeout_ms, bool& good);
		Stop After(Fault fault);
		Fault Order(uint32_t sector, uint32_t count, uint8_t* out, uint32_t timeout_ms);
		void AddHole(uint32_t sector, uint32_t count);
		void Report(uint32_t sector);
		void FreshCrcs();
		uint32_t WholeCrc();
		void End(Stop stop);
		bool OutOfTries() const { return m_failing > m_failing_most; }

		std::unique_ptr<PS4Disc::Reader> m_reader;
		const PS4Disc::Info m_info;
		const std::string m_title, m_path, m_part, m_notes_path;
		int m_fd = -1;
		int m_write_error = 0; // the writer's until it ends
		std::mutex m_mutex; // guards the next ones
		std::condition_variable m_changed;
		std::deque<Block*> m_free, m_full;
		bool m_no_more = false, m_broken = false;
		Notes m_notes;

		// the reader's
		uint32_t m_run = 32, m_longest = PS4Disc::Reader::MaxRun; // sectors an order, and the most there is no proof against
		uint32_t m_proven = 0; // the longest one that has worked
		uint32_t m_shrunk_at = UINT32_MAX, m_shrunk_from = 0; // looking for the length that the drive takes
		uint32_t m_too_long = 0; // times that only a shorter one worked in the same place
		uint32_t m_good_in_a_row = 0;
		uint32_t m_jump = 0, m_skip_to = 0;
		Clock::time_point m_last_good{}, m_order_end{}, m_start{}, m_mark{}, m_tick{};
		uint32_t m_first = 0, m_first_block = 0, m_mark_sector = 0, m_next_percent = 5;
		double m_failing = 0.0, m_failing_most = 1e30; // seconds spent in orders that failed
		std::vector<uint32_t> m_again; // blocks written again: their CRC is another
	};

	// One order, and what it teaches.
	Fault Copier::Order(uint32_t sector, uint32_t count, uint8_t* out, uint32_t timeout_ms)
	{
		const Clock::time_point begin = Clock::now();
		if (std::chrono::duration<double>(begin - m_order_end).count() > 60.0) // 706 in the app: the console rested in between. That time says nothing of the disc
			m_last_good = begin;
		const Fault fault = m_reader->ReadRun(sector, count, out, timeout_ms);
		if (std::chrono::duration<double>(begin - m_tick).count() > 15.0)
		{
			m_tick = begin;
			sceSystemServicePowerTick(); // the console doesn't go to rest in the middle of it
		}
		if (fault == Fault::None)
			m_last_good = Clock::now();
		else
			m_failing += Seconds(begin);
		m_order_end = Clock::now();
		return fault;
	}

	// The drive after an order that ran out of time or said that the disc changed.
	Stop Copier::After(Fault fault)
	{
		if (fault != Fault::Slow && fault != Fault::Gone)
			return Stop::None;
		const Clock::time_point begin = Clock::now();
		const bool same = m_reader->StillSame(30000);
		m_failing += Seconds(begin);
		return same ? Stop::None : Stop::Media;
	}

	void Copier::AddHole(uint32_t sector, uint32_t count)
	{
		std::lock_guard lock(m_mutex);
		if (!m_notes.holes.empty() && m_notes.holes.back().from + m_notes.holes.back().count == sector)
			m_notes.holes.back().count += count;
		else
			m_notes.holes.push_back({sector, count});
		s_left.fetch_add(count, std::memory_order_relaxed);
	}

	Stop Copier::Fill(uint32_t sector, uint32_t fill, uint8_t* const block)
	{
		for (uint32_t i = 0; i < fill;)
		{
			if (s_cancel.load(std::memory_order_relaxed))
				return Stop::Cancelled;
			const uint32_t at = sector + i;
			uint8_t* const out = block + static_cast<size_t>(i) * SectorBytes;
			if (at < m_skip_to)
			{
				const uint32_t count = std::min(fill - i, m_skip_to - at);
				std::memset(out, 0, static_cast<size_t>(count) * SectorBytes);
				AddHole(at, count);
				i += count;
				s_done.store(at + count, std::memory_order_relaxed);
				continue;
			}
			const uint32_t count = std::min(m_run, fill - i);
			const Fault fault = Order(at, count, out, ReadMs);
			if (fault == Fault::None)
			{
				if (m_shrunk_at == at)
				{
					// A longer one didn't work in this same place: the drive doesn't take it, or what it can't read is further on. Twice, and it's the drive.
					if (++m_too_long >= 2)
						m_longest = m_run;
					ProbeLog("Disc copy: %u sectors an order %s (LBA %u)\n", m_run, m_longest == m_run ? "from now on" : "for now", at);
				}
				m_shrunk_at = UINT32_MAX;
				m_proven = std::max(m_proven, count);
				m_jump = 0;
				s_rough.store(false, std::memory_order_relaxed);
				m_good_in_a_row += count;
				if (m_good_in_a_row >= 1024 && m_run < m_longest)
				{
					m_run = std::min(m_run * 2, m_longest);
					m_good_in_a_row = 0;
				}
				i += count;
				s_done.store(at + count, std::memory_order_relaxed);
				continue;
			}
			m_good_in_a_row = 0;
			if (const Stop stop = After(fault); stop != Stop::None)
				return stop;
			if (count > std::max(m_proven, 1u))
			{
				if (m_shrunk_at != at)
				{
					m_shrunk_at = at;
					m_shrunk_from = m_run;
				}
				m_run = count / 2;
				continue;
			}
			if (m_shrunk_at == at) // not even as short as the ones that work: it is the disc, and the length wasn't to blame
			{
				if (m_proven == 0)
					m_run = std::max(m_shrunk_from, 1u);
				m_shrunk_at = UINT32_MAX;
			}
			s_rough.store(true, std::memory_order_relaxed);
			if (Seconds(m_last_good) > 180.0)
				return Stop::Stuck;
			// The groups of this piece one by one, and on. What doesn't read stays for the end. In the middle of a bad place, not even that: each order
			// that fails takes seconds.
			const bool first = m_jump == 0;
			bool any = false;
			for (uint32_t k = 0; k < count;)
			{
				const uint32_t from = at + k, n = std::min(Group - from % Group, count - k);
				Fault one = Fault::Unreadable;
				if (first && n < count)
				{
					if (s_cancel.load(std::memory_order_relaxed))
						return Stop::Cancelled;
					one = Order(from, n, out + static_cast<size_t>(k) * SectorBytes, GroupMs);
					if (const Stop stop = After(one); stop != Stop::None)
						return stop;
				}
				if (one == Fault::None)
					any = true;
				else
				{
					std::memset(out + static_cast<size_t>(k) * SectorBytes, 0, static_cast<size_t>(n) * SectorBytes);
					AddHole(from, n);
				}
				k += n;
				s_done.store(from + n, std::memory_order_relaxed);
			}
			i += count;
			m_jump = any ? 0 : m_jump == 0 ? 64 : std::min(m_jump * 2, FarthestJump);
			m_skip_to = at + count + m_jump;
			ProbeLog("Disc copy: LBA %u to %u %s; on to %u\n", at, at + count - 1, any ? "read in part" : "unreadable, left for the end", m_skip_to);
		}
		return Stop::None;
	}

	void Copier::Report(uint32_t sector)
	{
		const uint32_t percent = static_cast<uint32_t>(static_cast<uint64_t>(sector) * 100 / m_info.sectors);
		if (percent < m_next_percent && sector != m_info.sectors)
			return;
		const double span = Seconds(m_mark), all = Seconds(m_start);
		const double now_mbs = span > 0.0 ? (sector - m_mark_sector) * double(SectorBytes) / 1e6 / span : 0.0;
		const double avg_mbs = all > 0.0 ? (sector - m_first) * double(SectorBytes) / 1e6 / all : 0.0;
		ProbeLog("Disc copy: %u %% (%u of %u sectors): %.2f MB/s (%.1fx DVD) now, %.2f MB/s (%.1fx) on average, %u sectors an order, %u left for the end\n",
			percent, sector, m_info.sectors, now_mbs, now_mbs / DvdSpeed, avg_mbs, avg_mbs / DvdSpeed, m_run, s_left.load(std::memory_order_relaxed));
		m_mark = Clock::now();
		m_mark_sector = sector;
		m_next_percent = percent / 5 * 5 + 5;
	}

	// The whole disc once, from where it was left.
	Stop Copier::Reads()
	{
		for (uint32_t index = m_first_block; index < BlockCount(); index++)
		{
			Block* block = nullptr;
			{
				std::unique_lock lock(m_mutex);
				m_changed.wait(lock, [this] { return m_broken || !m_free.empty(); });
				if (m_broken)
					return Stop::Write;
				block = m_free.front();
				m_free.pop_front();
			}
			block->index = index;
			block->sectors = SectorsOf(index);
			const Stop stop = Fill(index * BlockSectors, block->sectors, block->data.data());
			if (stop != Stop::None)
				return stop;
			{
				std::lock_guard lock(m_mutex);
				m_full.push_back(block);
			}
			m_changed.notify_all();
			Report(index * BlockSectors + block->sectors);
		}
		return Stop::None;
	}

	void Copier::Writes()
	{
		for (;;)
		{
			Block* block = nullptr;
			{
				std::unique_lock lock(m_mutex);
				m_changed.wait(lock, [this] { return m_no_more || !m_full.empty(); });
				if (m_full.empty())
					return;
				block = m_full.front();
				m_full.pop_front();
			}
			const size_t bytes = static_cast<size_t>(block->sectors) * SectorBytes;
			const uint32_t crc = static_cast<uint32_t>(crc32(crc32(0L, Z_NULL, 0), block->data.data(), static_cast<uInt>(bytes)));
			const bool good = WriteAt(block->index * BlockSectors, block->data.data(), bytes);
			Notes notes;
			{
				std::lock_guard lock(m_mutex);
				if (good)
					m_notes.crcs.push_back(crc);
				else
					m_broken = true;
				m_free.push_back(block);
				if (good && m_notes.crcs.size() % NoteEvery == 0)
					notes = m_notes;
			}
			m_changed.notify_all();
			if (!good)
				return;
			if (!notes.crcs.empty())
			{
				fsync(m_fd); // the notes never say more than what the disk has
				SaveNotes(m_notes_path, m_info, notes);
			}
		}
	}

	bool Copier::WriteAt(uint32_t sector, const uint8_t* data, size_t bytes)
	{
		if (lseek(m_fd, static_cast<off_t>(sector) * SectorBytes, SEEK_SET) < 0)
		{
			m_write_error = errno;
			return false;
		}
		while (bytes > 0)
		{
			const ssize_t written = write(m_fd, data, bytes);
			if (written < 0 && errno == EINTR)
				continue;
			if (written <= 0)
			{
				m_write_error = written < 0 ? errno : ENOSPC;
				return false;
			}
			data += written;
			bytes -= static_cast<size_t>(written);
		}
		return true;
	}

	bool Copier::ReadAt(uint32_t sector, uint8_t* data, size_t bytes) const
	{
		if (lseek(m_fd, static_cast<off_t>(sector) * SectorBytes, SEEK_SET) < 0)
			return false;
		while (bytes > 0)
		{
			const ssize_t got = read(m_fd, data, bytes);
			if (got < 0 && errno == EINTR)
				continue;
			if (got <= 0)
				return false;
			data += got;
			bytes -= static_cast<size_t>(got);
		}
		return true;
	}

	// The .part file: the one of a copy of this disc that was cut, or a new one. False: it can't be made (m_write_error).
	bool Copier::OpenPart()
	{
		Notes notes;
		if (LoadNotes(m_notes_path, m_info, notes) && (m_fd = open(m_part.c_str(), O_RDWR)) >= 0)
		{
			// The same disc, and its last pieces as the notes say: the console may have been switched off in the middle of a write.
			std::vector<uint8_t> data(BlockBytes);
			uint32_t good = static_cast<uint32_t>(notes.crcs.size());
			std::vector<uint8_t> disc(SectorBytes);
			bool same = ReadAt(Group, data.data(), SectorBytes) && m_reader->ReadRun(Group, 1, disc.data(), ReadMs) == Fault::None &&
			            std::memcmp(data.data(), disc.data(), SectorBytes) == 0;
			for (uint32_t i = same && good > NoteEvery ? good - NoteEvery : 0; same && i < good; i++)
			{
				const size_t bytes = static_cast<size_t>(SectorsOf(i)) * SectorBytes;
				if (!ReadAt(i * BlockSectors, data.data(), bytes) || static_cast<uint32_t>(crc32(crc32(0L, Z_NULL, 0), data.data(), static_cast<uInt>(bytes))) != notes.crcs[i])
					good = i;
			}
			if (same && good > 0)
			{
				notes.crcs.resize(good);
				const uint32_t end = std::min(good * BlockSectors, m_info.sectors);
				// 706 in the app: the console may have filled up since. Without room for the rest, what there is stays for later.
				ForjaDisco::Espacio disk;
				const double rest_gb = (m_info.sectors - end) * double(SectorBytes) / 1e9;
				if (rest_gb > 0 && ForjaDisco::Mira(disk) && disk.free_gb < rest_gb + 0.1)
					RemoveOtherParts(m_notes_path, rest_gb + 0.1 - disk.free_gb);
				if (rest_gb > 0 && ForjaDisco::Mira(disk) && disk.free_gb < rest_gb + 0.1)
				{
					close(m_fd);
					m_fd = -1;
					Finish(PS4DiscCopy::State::Failed, ForjaLang::F(ForjaLang::TF("No hay espacio: este disco ocupa %.1f GB y la PS4 tiene %.1f GB libres."),
						m_info.sectors * double(SectorBytes) / 1e9, disk.free_gb));
					return false;
				}
				for (const Range& hole : notes.holes)
					if (hole.from < end)
						AddHole(hole.from, std::min(hole.count, end - hole.from));
				m_notes.crcs = std::move(notes.crcs);
				m_first = end;
				m_first_block = good;
				s_done.store(end, std::memory_order_relaxed);
				ProbeLog("Disc copy: goes on from %u of %u sectors, %u left for the end\n", end, m_info.sectors, s_left.load(std::memory_order_relaxed));
				return true;
			}
			ProbeLog("Disc copy: what there was of it is no good (%s): from the start\n", same ? "the file" : "another disc");
			close(m_fd);
			m_fd = -1;
		}
		unlink(m_notes_path.c_str());
		unlink(m_part.c_str()); // its room counts as free below
		ForjaDisco::Espacio disk;
		const double size_gb = m_info.sectors * double(SectorBytes) / 1e9;
		if (ForjaDisco::Mira(disk) && disk.free_gb < size_gb + 0.1)
			RemoveOtherParts(m_notes_path, size_gb + 0.1 - disk.free_gb);
		if (ForjaDisco::Mira(disk) && disk.free_gb < size_gb + 0.1)
		{
			Finish(PS4DiscCopy::State::Failed, ForjaLang::F(ForjaLang::TF("No hay espacio: este disco ocupa %.1f GB y la PS4 tiene %.1f GB libres."), size_gb, disk.free_gb));
			return false;
		}
		m_fd = open(m_part.c_str(), O_RDWR | O_CREAT | O_TRUNC, 0666);
		if (m_fd >= 0)
			return true;
		Finish(PS4DiscCopy::State::Failed, ForjaLang::F(ForjaLang::TF("No se pudo crear la copia en /data/ForjaSX2/roms (error %d)."), errno));
		return false;
	}

	// One order of the second look, and its place in the file.
	Stop Copier::Again(uint32_t sector, uint32_t count, uint8_t* data, uint32_t timeout_ms, bool& good)
	{
		good = false;
		if (OutOfTries() || s_cancel.load(std::memory_order_relaxed)) // here Square doesn't throw the copy away: it ends with what there is
			return Stop::None;
		const Fault fault = Order(sector, count, data, timeout_ms);
		if (fault != Fault::None)
			return After(fault);
		if (!WriteAt(sector, data, static_cast<size_t>(count) * SectorBytes))
			return Stop::Write;
		for (uint32_t block = sector / BlockSectors; block <= (sector + count - 1) / BlockSectors; block++)
			if (m_again.empty() || m_again.back() != block)
				m_again.push_back(block);
		s_left.fetch_sub(count, std::memory_order_relaxed);
		good = true;
		return Stop::None;
	}

	// What was left for the end (as GNU ddrescue does it): each place from both of its ends up to what doesn't read, what stays of them in groups, and
	// what stays of those one sector at a time. Only the time lost in orders that fail counts, and there is a limit to it.
	Stop Copier::SecondLook()
	{
		if (m_notes.holes.empty())
			return Stop::None;
		s_second_look.store(true, std::memory_order_relaxed);
		s_rough.store(false, std::memory_order_relaxed);
		ProbeLog("Disc copy: %u sectors were left in %zu places: again\n", s_left.load(std::memory_order_relaxed), m_notes.holes.size());
		const uint32_t run = m_proven ? m_proven : Group; // 706 in the app: a copy that goes on from here has read nothing yet. It was one sector an order
		std::vector<uint8_t> data(static_cast<size_t>(std::max(run, Group)) * SectorBytes);
		bool good = false;
		const auto by_size = [](const Range& a, const Range& b) { return a.count < b.count; };

		const auto add = [](std::vector<Range>& to, uint32_t from, uint32_t count) {
			if (!to.empty() && to.back().from + to.back().count == from)
				to.back().count += count;
			else
				to.push_back({from, count});
		};
		std::vector<Range> places = m_notes.holes, middles, hopeless, groups;
		std::stable_sort(places.begin(), places.end(), by_size); // the short ones are the likeliest to read
		m_failing = 0.0;
		m_failing_most = 1200.0;
		for (const Range& place : places)
		{
			uint32_t from = place.from, end = place.from + place.count;
			for (good = true; good && from < end;)
			{
				const uint32_t n = std::min(run, end - from);
				if (const Stop stop = Again(from, n, data.data(), ReadMs, good); stop != Stop::None)
					return stop;
				if (good)
					from += n;
			}
			for (good = true; good && from < end;)
			{
				const uint32_t n = std::min(run, end - from);
				if (const Stop stop = Again(end - n, n, data.data(), ReadMs, good); stop != Stop::None)
					return stop;
				if (good)
					end -= n;
			}
			if (from < end)
				middles.push_back({from, end - from});
		}
		// 40 MB with a third of them unreadable take 17 minutes here. Where a dozen groups in a row don't read from either end, the rest waits its turn.
		const uint32_t piece = std::min(Group, run);
		constexpr uint32_t Dozen = 12;
		std::stable_sort(middles.begin(), middles.end(), by_size);
		m_failing = 0.0;
		for (const Range& middle : middles)
		{
			uint32_t from = middle.from, end = middle.from + middle.count;
			for (uint32_t in_a_row = 0; from < end && in_a_row < Dozen;)
			{
				const uint32_t n = std::min(piece - from % piece, end - from);
				if (const Stop stop = Again(from, n, data.data(), GroupMs, good); stop != Stop::None)
					return stop;
				in_a_row = good ? 0 : in_a_row + 1;
				if (!good)
					add(groups, from, n);
				from += n;
			}
			for (uint32_t in_a_row = 0; from < end && in_a_row < Dozen;)
			{
				const uint32_t n = std::min(end % piece ? end % piece : piece, end - from);
				if (const Stop stop = Again(end - n, n, data.data(), GroupMs, good); stop != Stop::None)
					return stop;
				in_a_row = good ? 0 : in_a_row + 1;
				if (!good)
					groups.push_back({end - n, n});
				end -= n;
			}
			if (from < end)
				hopeless.push_back({from, end - from});
		}
		m_failing = 0.0;
		m_failing_most = 120.0;
		for (const Range& middle : hopeless)
			for (uint32_t from = middle.from, end = middle.from + middle.count; from < end;)
			{
				const uint32_t n = std::min(piece - from % piece, end - from);
				if (const Stop stop = Again(from, n, data.data(), GroupMs, good); stop != Stop::None)
					return stop;
				if (!good)
					add(groups, from, n);
				from += n;
			}
		ProbeLog("Disc copy: %u sectors are left in %zu places: one at a time\n", s_left.load(std::memory_order_relaxed), groups.size());
		std::stable_sort(groups.begin(), groups.end(), by_size);
		m_failing = 0.0;
		m_failing_most = 180.0;
		std::vector<Range> lost;
		for (const Range& group : groups)
			for (uint32_t sector = group.from; sector < group.from + group.count; sector++)
			{
				if (const Stop stop = Again(sector, 1, data.data(), SectorMs, good); stop != Stop::None)
					return stop;
				if (good)
					continue;
				add(lost, sector, 1);
			}
		for (size_t i = 0; i < std::min<size_t>(lost.size(), 64); i++)
			ProbeLog("Disc copy: LBA %u to %u can't be read: zeros\n", lost[i].from, lost[i].from + lost[i].count - 1);
		m_notes.holes = std::move(lost);
		// With more than a twentieth of it missing it isn't a copy: it stays unfinished, for when the disc is clean. Square keeps it as it is.
		if (s_left.load(std::memory_order_relaxed) > m_info.sectors / 20 && !s_cancel.load(std::memory_order_relaxed))
			return Stop::Stuck;
		return Stop::None;
	}

	// The ones of the pieces that the second look wrote again.
	void Copier::FreshCrcs()
	{
		std::sort(m_again.begin(), m_again.end());
		m_again.erase(std::unique(m_again.begin(), m_again.end()), m_again.end());
		std::vector<uint8_t> data(m_again.empty() ? 0 : BlockBytes);
		for (const uint32_t index : m_again)
		{
			const size_t bytes = static_cast<size_t>(SectorsOf(index)) * SectorBytes;
			if (ReadAt(index * BlockSectors, data.data(), bytes))
				m_notes.crcs[index] = static_cast<uint32_t>(crc32(crc32(0L, Z_NULL, 0), data.data(), static_cast<uInt>(bytes)));
		}
		m_again.clear();
	}

	// Of the whole file, from its pieces'.
	uint32_t Copier::WholeCrc()
	{
		FreshCrcs();
		uLong whole = crc32(0L, Z_NULL, 0);
		for (uint32_t i = 0; i < m_notes.crcs.size(); i++)
			whole = crc32_combine(whole, m_notes.crcs[i], static_cast<z_off_t>(SectorsOf(i)) * SectorBytes);
		return static_cast<uint32_t>(whole);
	}

	void Copier::End(Stop stop)
	{
		const uint64_t copied = std::min<uint64_t>(static_cast<uint64_t>(m_notes.crcs.size()) * BlockSectors, m_info.sectors);
		const uint32_t percent = static_cast<uint32_t>((copied - std::min<uint64_t>(copied, s_left.load(std::memory_order_relaxed))) * 100 / m_info.sectors);
		const bool keep = (stop == Stop::Media || stop == Stop::Stuck) && !m_notes.crcs.empty() && m_notes.crcs.size() <= BlockCount();
		if (keep)
		{
			FreshCrcs();
			fsync(m_fd);
			SaveNotes(m_notes_path, m_info, m_notes);
		}
		close(m_fd);
		m_fd = -1;
		if (!keep)
		{
			unlink(m_part.c_str());
			unlink(m_notes_path.c_str());
		}
		switch (stop)
		{
			case Stop::Cancelled:
				Finish(PS4DiscCopy::State::Cancelled, ForjaLang::T("Copia cancelada. No quedó nada a medias."));
				break;
			case Stop::Media:
				Finish(PS4DiscCopy::State::Failed, ForjaLang::F(ForjaLang::TF("Se sacó el disco. Mételo otra vez y pulsa □: la copia sigue desde el %u %%."), std::min(percent, 99u)));
				break;
			case Stop::Stuck:
				Finish(PS4DiscCopy::State::Failed, ForjaLang::F(ForjaLang::TF("La unidad no puede leer más este disco. Límpialo y pulsa □: la copia sigue desde el %u %%."), std::min(percent, 99u)));
				break;
			default:
				if (m_write_error == ENOSPC)
					Finish(PS4DiscCopy::State::Failed, ForjaLang::F(ForjaLang::TF("No hay espacio en la PS4: hacen falta %llu GB libres. La copia a medias se borró."),
						static_cast<unsigned long long>((static_cast<uint64_t>(m_info.sectors) * SectorBytes) >> 30)));
				else
					Finish(PS4DiscCopy::State::Failed, ForjaLang::F(ForjaLang::TF("No se pudo escribir la copia (error %d). La copia a medias se borró."), m_write_error));
				break;
		}
	}

	void Copier::Run()
	{
		m_start = m_mark = m_last_good = m_order_end = m_tick = Clock::now();
		// 706 in the app: the disc may have been taken out since the panel looked at it. Another one in its place went into the file with the first one's
		// name; and with the same one, cleaned, the drive's first answer ("it changed") threw away the copy to go on with.
		if (!m_reader->StillSame(30000))
		{
			ProbeLog("Disc copy: the disc isn't the one the panel looked at\n");
			Finish(PS4DiscCopy::State::Failed, ForjaLang::T("Cambió el disco. Actualiza el panel Disco."));
			return;
		}
		if (!OpenPart())
			return;
		m_mark_sector = m_first;
		m_next_percent = static_cast<uint32_t>(static_cast<uint64_t>(m_first) * 100 / m_info.sectors) / 5 * 5 + 5;
		m_start = m_mark = m_last_good = Clock::now();
		m_reader->FullSpeed();

		std::vector<Block> blocks(Blocks);
		for (Block& block : blocks)
		{
			block.data.resize(BlockBytes);
			m_free.push_back(&block);
		}
		pthread_t writer{};
		if (const int error = pthread_create(&writer, nullptr, WriterThread, this); error != 0)
		{
			m_write_error = error;
			End(Stop::Write);
			return;
		}
		Stop stop = Reads();
		{
			std::lock_guard lock(m_mutex);
			m_no_more = true;
		}
		m_changed.notify_all();
		pthread_join(writer, nullptr); // what was read is written, also when it stopped
		if (stop == Stop::None && m_broken)
			stop = Stop::Write;
		if (stop == Stop::None && s_cancel.load(std::memory_order_relaxed)) // 706 in the app: Square in the last order of this part is "Cancel" too
			stop = Stop::Cancelled;
		if (stop == Stop::None)
			stop = SecondLook();
		if (stop != Stop::None)
		{
			End(stop);
			return;
		}
		const uint32_t crc = WholeCrc();
		const bool closed = fsync(m_fd) == 0;
		close(m_fd);
		m_fd = -1;
		if (!closed || std::rename(m_part.c_str(), m_path.c_str()) != 0)
		{
			const int error = errno;
			unlink(m_part.c_str());
			unlink(m_notes_path.c_str());
			Finish(PS4DiscCopy::State::Failed, ForjaLang::F(ForjaLang::TF("No se pudo terminar la copia (error %d)."), error));
			return;
		}
		unlink(m_notes_path.c_str());
		const uint32_t bad = s_left.load(std::memory_order_relaxed);
		const double seconds = Seconds(m_start);
		ProbeLog("Disc copy: done %s: %u sectors, %u unreadable, crc32 %08x, %.0f s (%.2f MB/s)\n", m_path.c_str(), m_info.sectors, bad, crc, seconds,
			(m_info.sectors - m_first) * double(SectorBytes) / 1e6 / std::max(seconds, 0.001));
		Finish(PS4DiscCopy::State::Done, bad > 0 ?
			ForjaLang::F(ForjaLang::TF("Copia lista: %s. %u sectores no se pudieron leer (van en ceros). X para jugar."), m_title.c_str(), bad) :
			ForjaLang::F(ForjaLang::TF("Copia lista: %s. Desde ahora, con el disco puesto, X juega la copia."), m_title.c_str()));
	}

	std::string PathOf(const std::string& title, const PS4Disc::Info& info)
	{
		return std::string(RomsDirectory) + "/" + SafeName(title) + " (" + info.serial + ").iso";
	}

	void* Copy(void*)
	{
		pthread_setname_np(pthread_self(), "PS4 disc copy");
		std::unique_ptr<PS4Disc::Reader> reader;
		std::string title, path;
		{
			std::lock_guard lock(s_mutex);
			reader = std::move(s_reader);
			title = s_title;
			path = s_path;
		}
		Copier(std::move(reader), std::move(title), std::move(path)).Run();
		return nullptr;
	}
} // namespace

namespace PS4DiscCopy
{
	bool Start(std::unique_ptr<PS4Disc::Reader> reader, const std::string& title, std::string& error)
	{
		if (Busy())
		{
			error = ForjaLang::T("Ya hay una copia en curso.");
			return false;
		}
		if (!reader)
		{
			error = ForjaLang::T("Pulsa Triángulo para leer el disco primero.");
			return false;
		}
		if (s_thread_live)
		{
			pthread_join(s_thread, nullptr); // the last copy's thread, finished
			s_thread_live = false;
		}
		const PS4Disc::Info& info = reader->GetInfo();
		const std::string path = PathOf(title, info);
		{
			std::lock_guard lock(s_mutex);
			s_title = title;
			s_path = path;
			s_moments.clear();
		}
		s_done.store(0, std::memory_order_relaxed);
		s_total.store(info.sectors, std::memory_order_relaxed);
		s_left.store(0, std::memory_order_relaxed);
		s_rough.store(false, std::memory_order_relaxed);
		s_second_look.store(false, std::memory_order_relaxed);
		s_cancel.store(false, std::memory_order_relaxed);
		s_finished.store(false, std::memory_order_relaxed);
		struct stat existing{};
		if (stat(path.c_str(), &existing) == 0 && static_cast<uint64_t>(existing.st_size) == static_cast<uint64_t>(info.sectors) * SectorBytes)
		{
			Finish(State::Done, ForjaLang::F(ForjaLang::TF("Ya estaba copiado: %s."), title.c_str()));
			return true;
		}
		mkdir(RomsDirectory, 0777);
		ProbeLog("Disc copy: started %s (%s) -> %s, %u sectors (%.2f GB)\n", title.c_str(), info.serial.c_str(), path.c_str(), info.sectors,
			info.sectors * double(SectorBytes) / 1e9);
		{
			std::lock_guard lock(s_mutex);
			s_reader = std::move(reader);
		}
		s_state.store(State::Copying, std::memory_order_release);
		if (pthread_create(&s_thread, nullptr, Copy, nullptr) != 0)
		{
			{
				std::lock_guard lock(s_mutex);
				s_reader.reset();
			}
			s_state.store(State::Failed, std::memory_order_release);
			error = ForjaLang::T("No se pudo iniciar la copia.");
			return false;
		}
		s_thread_live = true;
		return true;
	}

	unsigned Unfinished(const PS4Disc::Info& info, const std::string& title)
	{
		Notes notes;
		if (Busy() || !LoadNotes(PathOf(title, info) + ".part.nota", info, notes))
			return 0;
		uint64_t copied = std::min<uint64_t>(static_cast<uint64_t>(notes.crcs.size()) * BlockSectors, info.sectors);
		for (const Range& hole : notes.holes)
			copied -= std::min<uint64_t>(copied, hole.count);
		return std::clamp<unsigned>(static_cast<unsigned>(copied * 100 / info.sectors), 1, 99);
	}

	bool Busy()
	{
		return s_state.load(std::memory_order_acquire) == State::Copying;
	}

	void Cancel()
	{
		s_cancel.store(true, std::memory_order_relaxed);
	}

	State GetState()
	{
		return s_state.load(std::memory_order_acquire);
	}

	bool TakeFinished()
	{
		return s_finished.exchange(false, std::memory_order_acq_rel);
	}

	std::string ResultPath()
	{
		std::lock_guard lock(s_mutex);
		return GetState() == State::Done ? s_path : std::string();
	}

	std::string StatusText()
	{
		std::lock_guard lock(s_mutex);
		if (!Busy())
			return s_message;
		const uint32_t done = s_done.load(std::memory_order_relaxed);
		const uint32_t total = std::max(s_total.load(std::memory_order_relaxed), 1u);
		const unsigned percent = static_cast<unsigned>(static_cast<uint64_t>(done) * 100 / total);
		if (s_second_look.load(std::memory_order_relaxed))
			return ForjaLang::F(ForjaLang::TF("Copiando %s: repasando lo que no se dejó leer, quedan %u sectores · □ para terminar ya"), s_title.c_str(),
				s_left.load(std::memory_order_relaxed));
		// The speed of the last ten seconds: of the whole copy, it didn't show that it had got slower, nor that it went on.
		const Clock::time_point now = Clock::now();
		if (s_moments.empty() || now - s_moments.back().at >= std::chrono::milliseconds(900))
			s_moments.push_back({now, done});
		while (s_moments.size() > 2 && now - s_moments.front().at > std::chrono::seconds(10))
			s_moments.pop_front();
		if (s_rough.load(std::memory_order_relaxed))
			return ForjaLang::F(ForjaLang::TF("Copiando %s: %u %% · aquí el disco está rayado: lo salto y vuelvo al final · □ para cancelar"), s_title.c_str(), percent);
		const double seconds = std::chrono::duration<double>(now - s_moments.front().at).count();
		const double mbs = seconds > 1.0 && done > s_moments.front().done ? (done - s_moments.front().done) * double(SectorBytes) / 1e6 / seconds : 0.0;
		if (mbs > 0.05)
			return ForjaLang::F(ForjaLang::TF("Copiando %s: %u %% · %.1f MB/s · faltan %.0f min · □ para cancelar"), s_title.c_str(), percent, mbs,
				std::max((total - done) * double(SectorBytes) / 1e6 / mbs / 60.0, 1.0));
		return ForjaLang::F(ForjaLang::TF("Copiando %s: empezando... · □ para cancelar"), s_title.c_str());
	}
} // namespace PS4DiscCopy
