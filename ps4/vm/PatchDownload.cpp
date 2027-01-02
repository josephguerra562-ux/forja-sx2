// SPDX-License-Identifier: GPL-3.0+
// (AI-assisted) Forja SX2: what the console fetches for the game that starts, in the background, into /data/ForjaSX2.
//
// Compilation 42: the PCSX2 community's patches (github.com/PCSX2/pcsx2_patches: widescreen, no-interlacing, skip-the-movies
// and the like, one file per <SERIAL>_<CRC>). That repository declares no license, so Forja doesn't ship its files in the
// package: the console fetches the one for the game being played from its official source, as the player's own download,
// into patches/<SERIAL>_<CRC>_comunidad.pnach. PCSX2's patch loader finds it there next to the player's own file and the
// package's (Patch.cpp, FindPatchFilesOnDisk) and only for that exact disc: another region or version has another CRC. None
// of them is on until the player turns it on (L3+R3 > Parches). Fetched again after 7 days.
//
// Compilation 44: the settings center, as Dolphin for PS4's (its "Game settings center", v04.06+): the game's factory profile
// and Forja's own patches, from this project's GitHub (ps4/vm/assets/perfiles/<SERIAL>.ini and
// ps4/vm/assets/parches/<SERIAL>_<CRC>_forja.pnach), into centro/perfiles and centro/parches, which win over the package's
// copies (ForjaGameProfile::FactoryPath, Patch.cpp). A game's tested settings then reach every player without a new
// package. Fetched again after a day; /data/ForjaSX2/vm-sin-centro turns it off. A profile that arrives is used from the
// game's next start; patches are read again at once.
// Compilation 54: fetched again at every game start (after 10 minutes). With a day, a profile fetched in the morning held
// all day: Dragon Ball's from build 47 (SaltarCuadros = 1) kept coming back after GitHub's said 0 since build 49, and once
// the player's own profile was reset the frame skip went on by itself in the fights (the picture white and pixelated,
// 2026-10-18).
// Compilation 61: X on L3+R3 > Extras > Ajustes recomendados fetches the profile and main.cpp uses it as soon as the download
// ends (ForjaPatches::Busy), the player's own file set aside, instead of from the next start under the player's settings.
// Forja 1.06: each version fetches its own center. The stable channel reads the branch centro-v<version> (centro-v1.06),
// made from the approved build by .github/workflows/aprobar.yml: a public version gets the fixes made for it, not main's,
// which follow the code being tested (the PDF of 2026-10-20: 1.04 was already fetching 1.05's profiles). Until that branch
// exists, the build's own tag (compilacion-N): the files it was built with, which also replace older copies left in centro/.
// The testing channel (/data/ForjaSX2/canal-pruebas, as ReleaseCheck.cpp's) and local builds keep main.
#include "PatchDownload.h"
#include "CoverDownload.h"
#include "ForjaTrucosColeccion.h"

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <memory>
#include <mutex>
#include <pthread.h>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

extern void ProbeLog(const char* format, ...);
// Forja SX2: GitHub Actions' run number and the VERSION file (CMakeLists.txt); 0 for a local build.
#ifndef FORJA_BUILD_NUMBER
#define FORJA_BUILD_NUMBER 0
#endif
#ifndef FORJA_VERSION_MAJOR
#define FORJA_VERSION_MAJOR 1
#define FORJA_VERSION_MINOR 0
#endif
// Forja SX2 (159 in the app): 1 for a build made on the lab's PC (CMakeLists.txt). It goes to the console by FTP, before GitHub has
// its profiles and patches: the settings center would bring main's older copies back (the 158, 2026-11-21: from the second game on,
// God of War II ran with the 157's profile). So it fetches no center, and ForjaGameProfile.h and Patch.cpp read the package's first.
#ifndef FORJA_BUILD_CASA
#define FORJA_BUILD_CASA 0
#endif
bool g_forja_build_casa = FORJA_BUILD_CASA != 0;

namespace
{
	constexpr const char* Root = "/data/ForjaSX2";
	constexpr const char* CommunitySource = "https://raw.githubusercontent.com/PCSX2/pcsx2_patches/main/patches/";
	// Forja 1.06: the center's files are <ProjectRaw><branch or tag><AssetsPath><file> (CenterBase).
	constexpr const char* ProjectRaw = "https://raw.githubusercontent.com/josephguerra562-ux/forja-sx2/";
	constexpr const char* AssetsPath = "/ps4/vm/assets/";
	constexpr const char* BranchApi = "https://api.github.com/repos/josephguerra562-ux/forja-sx2/branches/";
	constexpr const char* TestingMarker = "/data/ForjaSX2/canal-pruebas";
	constexpr const char* CommunityOff = "/data/ForjaSX2/vm-sin-parches-comunidad";
	constexpr const char* CenterOff = "/data/ForjaSX2/vm-sin-centro";
	constexpr size_t MaxBytes = 1024 * 1024;

	enum class Kind
	{
		CommunityPatches,
		CenterProfile,
		CenterPatches,
		CenterRules, // compilation 55: huellas.ini, the draw fingerprints for every game
		CenterCheats, // 556 in the app: trucos.ini, the games' button codes (ForjaTrucos.h)
		CenterEffects, // compilation 129: efectos/<SERIAL>.bin, the game's list for "Efectos listos al arrancar" (binary)
	};

	struct Job
	{
		Kind kind;
		std::string url; // the center's: the file under its assets (Fetch puts CenterBase in front)
		std::string path;
	};

	// 557 in the app: the memory cheats' collection (FetchCheats). A game's file is <SERIAL>_<CRC>.pnach, and some only <CRC>.pnach. 661: which
	// ones are this game's, in ForjaTrucosColeccion.h.
	constexpr const char* CheatsSource = "https://raw.githubusercontent.com/xs1l3n7x/pcsx2_cheats_collection/main/";
	constexpr const char* CheatsList = "https://api.github.com/repos/xs1l3n7x/pcsx2_cheats_collection/git/trees/main?recursive=1"; // 661: its files' names
	constexpr const char* CheatsOff = "/data/ForjaSX2/vm-trucos-version-no"; // 661: as until the 1.15, by the file's name only
	constexpr const char* CheatsChecked = "// Revisado: 661"; // in the files' first lines
	std::atomic<int> s_cheats_status{0};
	std::mutex s_cheats_mutex;
	ForjaPatches::CheatsFound s_cheats_found; // under the mutex
	struct CheatsJob
	{
		std::string serial;
		uint32_t crc;
		ForjaPatches::ReadWord read;
		std::function<bool(const std::string&)> same_title;
	};

	std::atomic<bool> s_busy{false};
	std::atomic<bool> s_arrived{false};
	std::mutex s_mutex;
	std::string s_asked; // the game this launch already asked for ("SERIAL_CRC")

	const char* KindName(Kind kind)
	{
		return kind == Kind::CommunityPatches ? "Community patches" : kind == Kind::CenterProfile ? "Settings center profile" :
		       kind == Kind::CenterRules ? "Settings center fingerprints" : kind == Kind::CenterCheats ? "Settings center cheats" :
		       kind == Kind::CenterEffects ? "Settings center effects" :
		                                                                                        "Settings center patches";
	}

	bool Fresh(const std::string& path, time_t max_age)
	{
		struct stat info{};
		return stat(path.c_str(), &info) == 0 && time(nullptr) - info.st_mtime < max_age;
	}

	std::string Today()
	{
		const time_t now = time(nullptr);
		char date[32] = "?";
		if (const std::tm* utc = gmtime(&now))
			std::strftime(date, sizeof(date), "%Y-%m-%d", utc);
		return date;
	}

	bool Save(const Job& job, const std::string& text)
	{
		const std::string part = job.path + ".tmp";
		bool written = false;
		if (std::FILE* file = std::fopen(part.c_str(), "wb"))
		{
			std::string header;
			if (job.kind == Kind::CommunityPatches)
				header = "// The PCSX2 community's patches (github.com/PCSX2/pcsx2_patches), fetched by Forja SX2 on " + Today() +
				         ".\n// Turn them on in L3+R3 > Parches. Forja fetches this file again after 7 days.\n\n";
			else if (job.kind == Kind::CenterRules)
				header = "; Forja SX2's draw fingerprints (huellas), from its settings center (the project's GitHub), fetched on " +
				         Today() + ".\n\n";
			else if (job.kind == Kind::CenterCheats)
				header = "; Forja SX2's cheats (trucos), from its settings center (the project's GitHub), fetched on " + Today() + ".\n\n";
			else if (job.kind == Kind::CenterPatches)
				header = "// Forja SX2's patches for this game, from its settings center (the project's GitHub), fetched on " +
				         Today() + ".\n\n";
			else if (job.kind == Kind::CenterEffects)
				header.clear(); // compilation 129: a binary list, kept byte for byte
			else
				header = "; Forja SX2's factory profile for this game, from its settings center (the project's GitHub), fetched on " +
				         Today() + ".\n\n";
			written = std::fputs(header.c_str(), file) >= 0 && std::fwrite(text.data(), 1, text.size(), file) == text.size();
			written = std::fclose(file) == 0 && written;
		}
		if (!written || std::rename(part.c_str(), job.path.c_str()) != 0)
		{
			unlink(part.c_str());
			return false;
		}
		return true;
	}

	// Forja 1.06: the base URL of this version's settings center (see the top of the file). Only the download thread calls it,
	// one at a time (s_busy). A branch found is kept for the app's run; without one the next download asks again, in case it
	// was only the network.
	std::string CenterBase()
	{
		static std::string s_branch_base;
		char branch[32];
		std::snprintf(branch, sizeof(branch), "centro-v%d.%02d", FORJA_VERSION_MAJOR, FORJA_VERSION_MINOR);
		std::string ref, why;
		if (FORJA_BUILD_NUMBER <= 0 || access(TestingMarker, F_OK) == 0)
		{
			ref = "main";
			why = FORJA_BUILD_NUMBER <= 0 ? "a local build" : "the testing channel";
		}
		else if (!s_branch_base.empty())
			return s_branch_base;
		else
		{
			std::vector<unsigned char> bytes;
			if (PS4CoverHttp::Get(std::string(BranchApi) + branch, "ForjaSX2 downloads", bytes, 256 * 1024))
			{
				ref = branch;
				why = "this version's branch";
			}
			else
			{
				ref = "compilacion-" + std::to_string(FORJA_BUILD_NUMBER);
				why = std::string("this build's own files: no branch ") + branch + " yet, or offline";
			}
		}
		const std::string base = std::string(ProjectRaw) + ref + AssetsPath;
		ProbeLog("Settings center: %s (%s)\n", ref.c_str(), why.c_str());
		if (ref == branch)
			s_branch_base = base;
		return base;
	}

	void* Fetch(void* argument)
	{
		pthread_setname_np(pthread_self(), "Forja downloads");
		const std::unique_ptr<std::vector<Job>> jobs(static_cast<std::vector<Job>*>(argument));
		std::string center_base;
		for (const Job& job : *jobs)
		{
			std::string url = job.url;
			if (job.kind != Kind::CommunityPatches)
			{
				if (center_base.empty())
					center_base = CenterBase();
				url = center_base + job.url;
			}
			std::vector<unsigned char> bytes;
			const bool got = PS4CoverHttp::Get(url, "ForjaSX2 downloads", bytes, MaxBytes);
			const std::string text(bytes.begin(), bytes.end());
			// Compilation 129: a list of effects is 'FJEF', a version, its effects' code, a count and 32 bytes per effect.
			bool looks_right;
			if (job.kind == Kind::CenterEffects)
			{
				uint32_t magic = 0, count = 0;
				if (bytes.size() >= 24)
				{
					std::memcpy(&magic, bytes.data(), 4);
					std::memcpy(&count, bytes.data() + 16, 4);
				}
				looks_right = magic == 0x46454A46u && count <= 2048 && bytes.size() == 24 + static_cast<size_t>(count) * 32;
			}
			else
				looks_right = job.kind == Kind::CenterProfile || job.kind == Kind::CenterRules || job.kind == Kind::CenterCheats ? text.find('[') != std::string::npos :
				                                                                     text.find("patch=") != std::string::npos;
			if (!got || !looks_right)
			{
				ProbeLog("%s: none at %s (%s)\n", KindName(job.kind), url.c_str(), got ? "not the expected format" : "not there, or offline");
				continue;
			}
			if (!Save(job, text))
			{
				ProbeLog("%s: could not save %s\n", KindName(job.kind), job.path.c_str());
				continue;
			}
			ProbeLog("%s: %s saved (%zu bytes)%s\n", KindName(job.kind), job.path.c_str(), text.size(),
				job.kind == Kind::CenterRules || job.kind == Kind::CenterEffects ? "; used from the game's next start" :
				job.kind == Kind::CenterCheats ? "; used from the menu's next opening" :
				job.kind == Kind::CenterProfile ? "; used from the game's next start, or at once by Ajustes recomendados" : "");
			if (job.kind != Kind::CenterProfile && job.kind != Kind::CenterRules && job.kind != Kind::CenterCheats && job.kind != Kind::CenterEffects)
				s_arrived.store(true, std::memory_order_release);
		}
		s_busy.store(false, std::memory_order_release);
		return nullptr;
	}

	// Compilation 59: a stack of its own size, as the app's other threads. With the default one it could not start once a game
	// had started (every God of War II session of 2026-10-19 said "the thread could not start").
	int StartThread(void* (*function)(void*), void* argument)
	{
		pthread_t thread{};
		pthread_attr_t attr;
		int result = pthread_attr_init(&attr);
		if (result == 0)
		{
			pthread_attr_setstacksize(&attr, 256 * 1024);
			pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
			result = pthread_create(&thread, &attr, function, argument);
			pthread_attr_destroy(&attr);
		}
		return result;
	}

	void* FetchCheatsThread(void* argument)
	{
		pthread_setname_np(pthread_self(), "Forja cheats");
		const std::unique_ptr<CheatsJob> job(static_cast<CheatsJob*>(argument));
		using ForjaPatches::CheatsStatus;
		CheatsStatus status = CheatsStatus::Failed;
		std::vector<unsigned char> bytes;
		const bool by_name = access(CheatsOff, F_OK) == 0;
		static std::vector<std::string> s_names; // the collection's list, once for the app's run: only this thread, and there is one at a time
		if (!by_name && s_names.empty() && PS4CoverHttp::Get(CheatsList, "ForjaSX2 downloads", bytes, 4 * MaxBytes))
			s_names = ForjaTrucos::CollectionNames(std::string(bytes.begin(), bytes.end()));
		const auto get = [](const std::string& name, std::string& text) {
			std::string url = std::string(CheatsSource) + "cheats/";
			for (const char c : name)
				url += c == '+' ? std::string("%2B") : std::string(1, c);
			std::vector<unsigned char> file;
			const bool got = PS4CoverHttp::Get(url + ".pnach", "ForjaSX2 downloads", file, MaxBytes);
			if (got)
				text.assign(file.begin(), file.end());
			ProbeLog("Cheats: %s %s\n", name.c_str(), got ? "is there" : "didn't come");
			return got;
		};
		ForjaTrucos::Collected all = ForjaTrucos::Collect(by_name ? std::vector<std::string>{} : s_names, job->serial, job->crc,
			by_name ? ForjaPatches::ReadWord([](uint32_t, uint32_t&) { return false; }) : job->read, get, job->same_title);
		const std::string header = "// From xs1l3n7x's collection (github.com/xs1l3n7x/pcsx2_cheats_collection), fetched by Forja SX2 on " + Today() +
		                           ".\n// Turn them on in L3+R3 > Extras > Trucos.\n" + (by_name ? "" : std::string(CheatsChecked) + "\n") + "\n";
		mkdir((std::string(Root) + "/cheats").c_str(), 0777);
		const std::string mine = ForjaPatches::CheatsPath(job->serial, job->crc, false), other = ForjaPatches::CheatsPath(job->serial, job->crc, true);
		if (all.cheats + all.others > 0)
		{
			// The first file is written even with nothing in it: the one from before may be there, with the other version's.
			bool saved = ForjaTrucos::WriteFile(mine, header + all.mine);
			if (all.others > 0)
				saved = ForjaTrucos::WriteFile(other, header + all.other) && saved;
			else
				unlink(other.c_str());
			status = saved ? CheatsStatus::Done : CheatsStatus::Failed;
		}
		else if (!all.failed)
		{
			// Not there, or no network: with the list the answer is known; without it the collection's own page says which.
			const bool online = !s_names.empty() || PS4CoverHttp::Get(std::string(CheatsSource) + "README.md", "ForjaSX2 downloads", bytes, MaxBytes);
			status = online ? CheatsStatus::NotThere : CheatsStatus::Failed;
		}
		ProbeLog("Cheats: %s_%08X: %u of this version, %u of another, the list has %zu files%s%s; %s\n", job->serial.c_str(), job->crc, all.cheats, all.others,
			s_names.size(), all.elsewhere.empty() ? "" : ", another version: ", all.elsewhere.c_str(),
			status == CheatsStatus::Done ? "saved" : status == CheatsStatus::NotThere ? "none" : "could not be asked for, or saved");
		{
			std::lock_guard lock(s_cheats_mutex);
			s_cheats_found = {all.cheats, all.others, all.elsewhere};
		}
		s_cheats_status.store(static_cast<int>(status), std::memory_order_release);
		return nullptr;
	}
} // namespace

namespace ForjaPatches
{
	void FetchCommunity(const std::string& serial, uint32_t crc, bool force)
	{
		if (serial.empty() || crc == 0)
			return;
		char name[96];
		std::snprintf(name, sizeof(name), "%s_%08X", serial.c_str(), crc);
		{
			std::lock_guard lock(s_mutex);
			if (s_asked == name && !force)
				return;
			s_asked = name;
		}
		auto jobs = std::make_unique<std::vector<Job>>();
		const std::string root(Root);
		if (access(CommunityOff, F_OK) != 0)
		{
			const std::string path = root + "/patches/" + name + "_comunidad.pnach";
			if (!force && Fresh(path, 7 * 24 * 3600))
				ProbeLog("Community patches: %s fetched less than 7 days ago\n", name);
			else
				jobs->push_back({Kind::CommunityPatches, std::string(CommunitySource) + name + ".pnach", path});
		}
		static bool s_casa_logged = false; // 159 in the app
		if (g_forja_build_casa && !s_casa_logged)
		{
			s_casa_logged = true;
			ProbeLog("Settings center: off (a build made on the PC: its package's own profiles and patches)\n");
		}
		if (access(CenterOff, F_OK) != 0 && !g_forja_build_casa)
		{
			const std::string profile = root + "/centro/perfiles/" + serial + ".ini";
			const std::string patches = root + "/centro/parches/" + name + "_forja.pnach";
			constexpr time_t center_age = 10 * 60;
			if (force || !Fresh(profile, center_age))
				jobs->push_back({Kind::CenterProfile, "perfiles/" + serial + ".ini", profile});
			if (force || !Fresh(patches, center_age))
				jobs->push_back({Kind::CenterPatches, std::string("parches/") + name + "_forja.pnach", patches});
			const std::string rules = root + "/centro/huellas.ini"; // compilation 55
			if (force || !Fresh(rules, center_age))
				jobs->push_back({Kind::CenterRules, "huellas.ini", rules});
			const std::string cheats = root + "/centro/trucos.ini"; // 556 in the app
			if (force || !Fresh(cheats, center_age))
				jobs->push_back({Kind::CenterCheats, "trucos.ini", cheats});
			// Compilation 129: the game's list of effects measured on the console (GSDeviceVK.cpp reads it after the player's own).
			const std::string effects = root + "/centro/efectos/" + serial + ".bin";
			if (force || !Fresh(effects, center_age))
				jobs->push_back({Kind::CenterEffects, "efectos/" + serial + ".bin", effects});
		}
		if (jobs->empty() || s_busy.exchange(true, std::memory_order_acq_rel))
			return;
		mkdir((root + "/patches").c_str(), 0777);
		mkdir((root + "/centro").c_str(), 0777);
		mkdir((root + "/centro/perfiles").c_str(), 0777);
		mkdir((root + "/centro/parches").c_str(), 0777);
		mkdir((root + "/centro/efectos").c_str(), 0777); // compilation 129
		std::vector<Job>* argument = jobs.release();
		const int result = StartThread(Fetch, argument);
		if (result != 0)
		{
			delete argument;
			s_busy.store(false, std::memory_order_release);
			ProbeLog("Downloads: the thread could not start (error %d)\n", result);
			return;
		}
	}

	std::string CheatsPath(const std::string& serial, uint32_t crc, bool other)
	{
		char name[96];
		std::snprintf(name, sizeof(name), "%s_%08X_%s.pnach", serial.c_str(), crc, other ? "otra" : "coleccion");
		return std::string(Root) + "/cheats/" + name;
	}

	bool CheatsAreOld(const std::string& serial, uint32_t crc)
	{
		const std::string start = ForjaTrucos::ReadFile(CheatsPath(serial, crc, false), 1024);
		return !start.empty() && start.find(CheatsChecked) == std::string::npos && access(CheatsOff, F_OK) != 0;
	}

	void FetchCheats(const std::string& serial, uint32_t crc, ReadWord read, std::function<bool(const std::string& serial)> same_title)
	{
		int status = s_cheats_status.load(std::memory_order_acquire);
		if (serial.empty() || crc == 0 || status == static_cast<int>(CheatsStatus::Downloading) ||
			!s_cheats_status.compare_exchange_strong(status, static_cast<int>(CheatsStatus::Downloading)))
			return;
		CheatsJob* argument = new CheatsJob{serial, crc, std::move(read), std::move(same_title)};
		if (const int result = StartThread(FetchCheatsThread, argument))
		{
			delete argument;
			ProbeLog("Cheats: the thread could not start (error %d)\n", result);
			s_cheats_status.store(static_cast<int>(CheatsStatus::Failed), std::memory_order_release);
		}
	}

	CheatsStatus GetCheatsStatus(CheatsFound& found)
	{
		const CheatsStatus status = static_cast<CheatsStatus>(s_cheats_status.load(std::memory_order_acquire));
		std::lock_guard lock(s_cheats_mutex);
		found = s_cheats_found;
		return status;
	}

	void ForgetCheatsStatus()
	{
		int status = s_cheats_status.load(std::memory_order_acquire);
		if (status != static_cast<int>(CheatsStatus::Downloading))
			s_cheats_status.compare_exchange_strong(status, static_cast<int>(CheatsStatus::None));
	}

	bool TakeArrived()
	{
		return s_arrived.exchange(false, std::memory_order_acq_rel);
	}

	bool Busy()
	{
		return s_busy.load(std::memory_order_acquire);
	}
} // namespace ForjaPatches
