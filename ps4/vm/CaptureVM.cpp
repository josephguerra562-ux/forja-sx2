// SPDX-License-Identifier: GPL-3.0+
// (AI-assisted) Optional video capture/dump features are unavailable in BIOS Boot.
#include "GS/GSCapture.h"
#include "GS/GSDump.h"
#include "GS/GSLzma.h"
#include "common/Error.h"
#include "common/Threading.h"
#include "GS/GSState.h" // GSState::STATE_VERSION, for the GS dump's header
#include "common/Console.h"
#include <cstdio>
// Video capture needs ffmpeg (absent); bring-up never captures.
bool GSCapture::IsCapturing()
{
	return false;
}
const Threading::ThreadHandle& GSCapture::GetEncoderThreadHandle()
{
	static const Threading::ThreadHandle handle;
	return handle;
}
void GSCapture::DeliverAudioPacket(const float* frames)
{
	(void)frames;
}
void GSCapture::EndCapture()
{
}
bool GSCapture::IsCapturingVideo()
{
	return false;
}
GSVector2i GSCapture::GetSize()
{
	return GSVector2i(0);
}
std::string GSCapture::GetNextCaptureFileName()
{
	return std::string();
}
void GSCapture::Flush()
{
}
bool GSCapture::DeliverVideoFrame(GSTexture* stex)
{
	(void)stex;
	return false;
}
bool GSCapture::BeginCapture(float fps, GSVector2i recommendedResolution, float aspect, std::string filename)
{
	(void)fps;
	(void)recommendedResolution;
	(void)aspect;
	(void)filename;
	return false;
}

// Forja SX2, "GS en la grafica": GS dumps, uncompressed (zlib/lzma/zstd are absent, so the LZMA and Zstandard choices write the same
// uncompressed file). PCSX2's own writer (pcsx2/GS/GSDump.cpp, upstream, GPL-3.0+), its uncompressed half. A dump is the GS memory and
// registers at the start plus every GIF packet and refresh after it: the PC can replay exactly the frames the PS4 drew (a bench of a
// compute GS, paraLLEl-GS's replayer, or counting primitives and pages). It is only made when something queues one (GSQueueSnapshot
// with frames: ps4/vm/HostVM.cpp's marker vm-gs-volcado), never on its own. Written on the GS thread with a 1 MiB stdio buffer.
GSDumpBase::GSDumpBase(std::string fn)
	: m_filename(std::move(fn))
	, m_frames(0)
	, m_extra_frames(2)
{
	m_gs = std::fopen(m_filename.c_str(), "wb");
	if (!m_gs)
		Console.Error("GSDump: Error failed to open %s", m_filename.c_str());
	else
		std::setvbuf(m_gs, nullptr, _IOFBF, 1u << 20);
}

GSDumpBase::~GSDumpBase()
{
	if (m_gs)
		std::fclose(m_gs);
}

void GSDumpBase::AddHeader(const std::string& serial, u32 crc,
	u32 screenshot_width, u32 screenshot_height, const u32* screenshot_pixels,
	const freezeData& fd, const GSPrivRegSet* regs)
{
	// New header: CRC of FFFFFFFF, secondary header, full header follows.
	const u32 fake_crc = 0xFFFFFFFFu;
	AppendRawData(&fake_crc, 4);

	// Compute full header size (with serial). This acts as the state size for loading older dumps.
	const u32 screenshot_size = screenshot_pixels ? screenshot_width * screenshot_height * sizeof(screenshot_pixels[0]) : 0;
	const u32 header_size = sizeof(GSDumpHeader) + static_cast<u32>(serial.size()) + screenshot_size;
	AppendRawData(&header_size, 4);

	GSDumpHeader header = {};
	header.state_version = GSState::STATE_VERSION;
	header.state_size = fd.size;
	header.crc = crc;
	header.serial_offset = sizeof(header);
	header.serial_size = static_cast<u32>(serial.size());
	header.screenshot_width = screenshot_pixels ? screenshot_width : 0;
	header.screenshot_height = screenshot_pixels ? screenshot_height : 0;
	header.screenshot_offset = header.serial_offset + header.serial_size;
	header.screenshot_size = screenshot_size;
	AppendRawData(&header, sizeof(header));
	if (!serial.empty())
		AppendRawData(serial.data(), serial.size());
	if (screenshot_pixels)
		AppendRawData(screenshot_pixels, screenshot_size);

	// Then the real state data.
	AppendRawData(fd.data, fd.size);
	AppendRawData(regs, sizeof(*regs));
}

void GSDumpBase::Transfer(int index, const u8* mem, size_t size)
{
	if (size == 0)
		return;

	AppendRawData(0);
	AppendRawData(static_cast<u8>(index));
	AppendRawData(&size, 4);
	AppendRawData(mem, size);
}

void GSDumpBase::ReadFIFO(u32 size)
{
	if (size == 0)
		return;

	AppendRawData(2);
	AppendRawData(&size, 4);
}

bool GSDumpBase::VSync(int field, bool last, const GSPrivRegSet* regs)
{
	// dump file is bad, return done to delete the object
	if (!m_gs)
		return true;

	AppendRawData(3);
	AppendRawData(regs, sizeof(*regs));

	AppendRawData(1);
	AppendRawData(static_cast<u8>(field));

	if (last)
		m_extra_frames--;

	return (++m_frames & 1) == 0 && last && (m_extra_frames < 0);
}

void GSDumpBase::Write(const void* data, size_t size)
{
	if (!m_gs || size == 0)
		return;

	const size_t written = std::fwrite(data, 1, size, m_gs);
	if (written != size)
		Console.Error("GSDump: Error failed to write data");
}

namespace
{
	class GSDumpUncompressed final : public GSDumpBase
	{
		void AppendRawData(const void* data, size_t size) final { Write(data, size); }
		void AppendRawData(u8 c) final { Write(&c, 1); }

	public:
		GSDumpUncompressed(const std::string& fn, const std::string& serial, u32 crc,
			u32 screenshot_width, u32 screenshot_height, const u32* screenshot_pixels,
			const freezeData& fd, const GSPrivRegSet* regs)
			: GSDumpBase(fn + ".gs")
		{
			AddHeader(serial, crc, screenshot_width, screenshot_height, screenshot_pixels, fd, regs);
		}
	};
} // namespace

std::unique_ptr<GSDumpBase> GSDumpBase::CreateUncompressedDump(const std::string& fn, const std::string& serial,
	unsigned int crc, unsigned int screenshot_width, unsigned int screenshot_height, const unsigned int* screenshot_pixels,
	const freezeData& fd, const GSPrivRegSet* regs)
{
	return std::make_unique<GSDumpUncompressed>(fn, serial, crc, screenshot_width, screenshot_height, screenshot_pixels, fd, regs);
}
std::unique_ptr<GSDumpBase> GSDumpBase::CreateXzDump(const std::string& fn, const std::string& serial,
	unsigned int crc, unsigned int screenshot_width, unsigned int screenshot_height, const unsigned int* screenshot_pixels,
	const freezeData& fd, const GSPrivRegSet* regs)
{
	return CreateUncompressedDump(fn, serial, crc, screenshot_width, screenshot_height, screenshot_pixels, fd, regs); // no lzma here
}
std::unique_ptr<GSDumpBase> GSDumpBase::CreateZstDump(const std::string& fn, const std::string& serial,
	unsigned int crc, unsigned int screenshot_width, unsigned int screenshot_height, const unsigned int* screenshot_pixels,
	const freezeData& fd, const GSPrivRegSet* regs)
{
	return CreateUncompressedDump(fn, serial, crc, screenshot_width, screenshot_height, screenshot_pixels, fd, regs); // no zstd here
}
std::unique_ptr<GSDumpFile> GSDumpFile::OpenGSDump(const char*, Error* error)
{
	Error::SetString(error, "GS dump playback is unavailable in BIOS Boot.");
	return nullptr;
}
bool GSDumpFile::ReadFile(Error* error)
{
	Error::SetString(error, "GS dump playback is unavailable in BIOS Boot.");
	return false;
}
