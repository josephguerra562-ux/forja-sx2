// SPDX-License-Identifier: GPL-3.0+
// (AI-assisted) Read-only PS4 DVD transport. CD/raw audio media are not supported.
#pragma once
#include <atomic>
#include <cstdint>
#include <memory>
#include <string>

namespace PS4Disc
{
	inline constexpr const char* DevicePath = "/dev/cd0";
	struct Info
	{
		std::string serial;
		uint32_t sectors = 0;
		uint32_t layer1_start = 0;
		int dual_type = 0;
	};

	// 703 in the app: what became of one read.
	enum class Fault
	{
		None,
		Gone, // the disc was taken out or changed, or the drive isn't there
		Refused, // the system or the drive doesn't take that order (too long a read)
		Unreadable, // the disc doesn't let itself be read there
		Slow, // the drive didn't answer in time
	};
	// What the detection is at, for the panel (703 in the app).
	enum class Waiting
	{
		Reading,
		NoDisc,
		SpinningUp,
		Another, // 705 in the app: the one in there can't be used, and it waits for a different one
	};

	class Reader
	{
	public:
		static constexpr uint32_t MaxRun = 64; // sectors in one read: 128 KiB, the most FreeBSD's CAM lets through
		~Reader();
		// 703 in the app: it waits for the drive to be ready (a disc just put in takes 10 to 30 seconds) and, with `waiting`, for a disc to be put in:
		// it says there what it waits for. Until `stop`, and then `error` is empty.
		// another (705 in the app): the disc in the drive was already looked at and is no use, so first it waits for it to be taken out.
		static std::unique_ptr<Reader> Open(std::string& error, const std::atomic<bool>* stop = nullptr, std::atomic<Waiting>* waiting = nullptr,
			bool another = false);
		const Info& GetInfo() const;
		bool ReadSector(uint32_t sector, uint8_t* buffer);
		// 703 in the app: what comes after what ReadSector read last, kept for its next calls. For a moment with nothing asked.
		void ReadAhead();
		// Forja SX2 (703 in the app; compilation 41 before): the disc copy's reads (DiscCopy.cpp): one command, once. Nothing here stops the handle.
		Fault ReadRun(uint32_t sector, uint32_t count, uint8_t* buffer, uint32_t timeout_ms);
		// After a read that failed: waits up to `wait_ms` for the drive to answer again, and says if it has the same disc.
		bool StillSame(uint32_t wait_ms);
		// Asks the drive for its full speed. One that doesn't know the order stays as it was.
		void FullSpeed();
		bool CheckMedia();

	private:
		Reader();
		struct Impl;
		std::unique_ptr<Impl> m_impl;
	};

	// CPU thread only: transfer the menu's freshly probed handle into CDVD open.
	void Prepare(std::unique_ptr<Reader> reader);
} // namespace PS4Disc
