// SPDX-License-Identifier: GPL-3.0+
// (AI-assisted) Boot the full PCSX2 VM on PS4, bypassing the incremental probe methodology.
#include "Config.h"
#include "PhysicalDisc.h"
#include "VMManager.h"
#include "Host.h"
#include "MTGS.h"
#include "ForjaLecturas.h" // 415 in the app
#include "GS/GS.h"
#include "GS/Renderers/Vulkan/GSDeviceVK.h"
#include "GS/Renderers/Vulkan/VKShaderCache.h"
#include "GS/Renderers/HW/ForjaTexturas.h" // 625 in the app
#include "common/Console.h"
#include "common/Threading.h"
#include "common/HostSys.h"
#include "common/Error.h"
#include "common/FileSystem.h"
#include "Memory.h"
#include "common/MemorySettingsInterface.h"
#include "INISettingsInterface.h"
#include "ForjaAcceso.h" // 667 in the app
#include "ForjaGameProfile.h"
#include "ForjaParejo.h" // 541 in the app
#include "ForjaPunto.h" // 672 in the app
#include "ForjaVibracion.h" // 695 in the app
#include "ForjaCrono.h" // 723 in the app
#include "ForjaGsRules.h"
#include "GS/ForjaStripInOrder.h" // 574 in the app: g_forja_gs_lotes
#include "Gif_Unit.h" // 606 in the app: g_forja_gif_quieto
#include "ForjaVerticesHechos.h" // 585 in the app
#include "GS/ForjaGsDosCuentas.h" // 573 in the app: what the back GS thread counts
#include "ForjaGsPares.h" // 545 in the app: "A/B por pasadas"'s counters
#include "Counters.h" // compilation 58: g_FrameCount, for the hang watch
#include "Patch.h"
#include "PatchDownload.h"
#include "ForjaReport.h"
#include "GameList.h"
#include "ForjaFunciones.h" // 1.10: the fingerprints of the frame limits (ForjaFreeFrameFind)
#include "GameDatabase.h" // compilation 139: FPU exacto says when the game does not ask for it
#include "PerformanceMetrics.h"
#include "common/Timer.h"
#include "ps2/BiosTools.h"
#include "R5900.h"
#include "OrbisEEDiag.h" // 150 in the app: vm-eediag
#include "R3000A.h"
#include "Vif.h" // 540 in the app: vif1Regs, for the silent stop
#include "IPU/IPU.h"
#include "IPU/IPU_MultiISA.h"
#include "SIO/Memcard/MemoryCardFile.h"
#include "ForjaImportar.h" // 565 in the app
#include "ForjaCpuPs2.h" // 628 in the app
#include "ForjaDisco.h" // 703 in the app
#include "ForjaJugadores.h" // 568 in the app
#include "ForjaSala.h" // 569 in the app
#include "ForjaReabrir.h" // 657 in the app
#include "SIO/Pad/Pad.h"
#include "SIO/Pad/PadBase.h"
#include "SIO/Pad/PadDualshock2.h"
#include "SIO/Multitap/MultitapProtocol.h"
#include "common/SettingsWrapper.h"
#include <sys/stat.h>
#include "CDVD/CDVD.h"
#include "ps4/core/VulkanVideoOut.h"
#include "ps4/core/ForjaFlipThread.h" // 154 in the app
#include "ps4/core/ForjaPantalla.h" // 643 in the app
#include "ps4/core/ThreadCPUMetricsPS4.h"
#include "ps4/core/ThreadAffinityPS4.h"
#include "ps4/core/AudioStreamPS4.h"
#include "ps4/core/ProbeLoggerPS4.h"
#include "ps4/core/TelemetryPS4.h"
#include "ps4/core/IPUProfilePS4.h"
#include "ps4/core/EEEventProfilePS4.h"
#include "ps4/core/EEHotspotsPS4.h"
#include "ps4/core/GSProfilePS4.h"
#include "HostPollGate.h"
#include "GameMenu.h"
#include "ForjaLogros.h" // 570 in the app
#include "Achievements.h"
#include "ForjaLang.h"
#include "ForjaSettings.h"
#include "ForjaTrucosColeccion.h" // 556 in the app; 661
#include "ForjaAutoprueba.h" // 2026-12-22: the automatic test
#include "ForjaLaboratorio.h" // 2026-12-22: the lab channel, only in a build made on the PC
#include "ForjaTeclado.h" // 630 in the app
#include "ForjaVozPS4.h" // 682 in the app
#include "ForjaVolverSala.h" // 675 in the app
#include "UPnPPS4.h"
#include "SessionLogs.h"
#include "SessionStats.h"
#include "ps4/core/WorkerProfilePS4.h"

#include <orbis/Pad.h>
#include <orbis/Sysmodule.h>
#include <orbis/SystemService.h>
#include <orbis/UserService.h>
#include <orbis/VideoOut.h>
#include <orbis/libkernel.h>
#include <string>
#include <string_view>
#include <cstdio>
#include <ctime>
#include <cstring>
#include <cerrno>
#include <fcntl.h>
#include <unistd.h>
#include <pthread.h>
#include <atomic>
#include <mutex>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <tuple>
#include <utility>
#include <dirent.h>
#include <vector>

static int s_log = -1;

#if defined(PCSX2_PS4_VM_BOOT_JIT)
extern std::atomic<u32> g_orbis_rec_compiles, g_orbis_rec_discards, g_orbis_rec_page_resets, g_orbis_rec_full_resets;
extern std::atomic<u32> g_forja_clear_calls, g_forja_clear_blocks; // pcsx2/x86/ix86-32/iR5900.cpp (421 in the app)
extern bool g_ps4_vtlb_register_cache;
extern bool g_ps4_vtlb_bulk_register_cache;
extern bool g_ps4_skip_smc_checks;
#if defined(PCSX2_PS4_VM_BOOT_JIT)
// Compilation 141: "Código al día" (x86/ix86-32/iR5900.cpp).
extern std::atomic<u32> g_forja_fresh_loads, g_forja_fresh_load_blocks, g_forja_fresh_flushes, g_forja_fresh_scans;
extern std::atomic<u32> g_forja_fresh_flush_blocks, g_forja_fresh_scan_us;
extern std::atomic<int> g_forja_loose_code; // 559, "Código suelto al día" (x86/ix86-32/iR5900.cpp)
extern std::atomic<u32> g_forja_loose_flushes, g_forja_loose_scans, g_forja_loose_changed, g_forja_loose_us, g_forja_loose_blocks, g_forja_loose_late, g_forja_loose_longest_us, g_forja_loose_no_time;
#endif
extern bool g_ps4_bytecopy_fusion;
extern std::atomic<int> g_orbis_waitloop_ext;
extern std::atomic<u32> g_forja_resumes; // ps4/core/GSRendererPS4.cpp: the hitch detector skips the L3+R3 menu's gap
extern u64 g_ps4_vtlb_cached_quad_reads, g_ps4_vtlb_cached_writes;
extern u64 g_ps4_multiblock_wait_blocks, g_ps4_multiblock_wait_runs, g_ps4_multiblock_wait_iterations;
extern u64 g_ps4_bytecopy_blocks, g_ps4_bytecopy_runs, g_ps4_bytecopy_bytes;
extern u64 g_ps4_bytecopy_short, g_ps4_bytecopy_deadline, g_ps4_bytecopy_mapping, g_ps4_bytecopy_state, g_ps4_bytecopy_scratch;
extern u32 g_ps4_bytecopy_last_source, g_ps4_bytecopy_last_destination;
#endif

void ProbeLog(const char* format, ...)
{
	char text[4096];
	va_list args;
	va_start(args, format);
	const int length = std::vsnprintf(text, sizeof(text), format, args);
	va_end(args);
	if (length <= 0)
		return;
	const auto bytes = std::min(static_cast<std::size_t>(length), sizeof(text) - 1);
	PS4ProbeLogger::Write(text, bytes);
}

static int MigrateLegacyLogs()
{
	static constexpr const char* names[] = {
		"PCSX2-vm-boot.log", "PCSX2-vm-stdout.log", "PCSX2-vm-stderr.log",
		"emulog.txt", "xmb-trace.log", "crash.log"};
	int migrated = 0;
	mkdir("/data/ForjaSX2/logs", 0777);
	for (const char* name : names)
	{
		char old_path[128];
		char new_path[128];
		snprintf(old_path, sizeof(old_path), "/data/ForjaSX2/%s", name);
		snprintf(new_path, sizeof(new_path), "/data/ForjaSX2/logs/%s", name);
		if (access(old_path, F_OK) != 0)
			continue;
		if (access(new_path, F_OK) == 0)
			snprintf(new_path, sizeof(new_path), "/data/ForjaSX2/logs/legacy-%s", name);
		if (rename(old_path, new_path) == 0)
		{
			migrated++;
			if (s_log >= 0)
				ProbeLog("Log migration: %s -> %s\n", old_path, new_path);
		}
	}
	return migrated;
}

static void ConsoleMessage(LOGLEVEL level, ConsoleColors, std::string_view message)
{
	// (AI-assisted) Preserve errors and lifecycle logs; omit successful shader plumbing.
	if (level > LOGLEVEL_WARNING &&
		(message.starts_with("PS4 shaderc:") || message.starts_with("PS4 shader cache:") ||
			message.starts_with("PS4 Vulkan shader module:")))
		return;
	ProbeLog("%.*s\n", static_cast<int>(message.size()), message.data());
}

// (AI-assisted) All control callbacks execute on the CPU thread, including interpreter polling.
extern void VMHostSetCPUThread();
extern void VMHostDrainCPUQueue();
extern u64 VMHostGetCPUQueueLockCount();
// PlatformVM.cpp: a "STAGE:" line with the PS4's free flexible memory; ps4/runtime/ps4_runtime.cpp: the heap's numbers
// and its lines (the overflow heap, a large mmap) since the last stage.
extern "C" void orbis_stage(const char* stage);
extern "C" size_t ps4rt_heap_high_water(void);
extern "C" int ps4rt_heap_log_next(char* out, size_t size);
static int s_pad = -1;
static std::string s_selected_game;
static bool s_use_vulkan_selector = false;
static u32 s_previous_host_buttons = 0;
// Forja SX2 (compilation 43; 563 in the app: up to four). The PS4 ties each controller to a signed-in user: another controller works
// once someone signs in with it (any user, or the PS4's temporary one: New User > Play, which isn't kept). UpdateOtherPads opens those
// users' pads and GiveControllers gives each player's to the PS2: the second in port 2, as always, and with a multitap (s_multitap) the
// others in its places. A player keeps the number while signed in; NextPlayerIntoPort2 has the exception.
struct OtherPad
{
	int pad = -1;
	OrbisUserServiceUserId user = ORBIS_USER_SERVICE_USER_ID_INVALID;
	int player = 0; // 1 to 3 (the second to the fourth); 0: not on yet
	bool connected = false;
	OrbisPadData data{};
};
static OtherPad s_other_pads[ORBIS_USER_SERVICE_MAX_LOGIN_USERS - 1];
static OrbisUserServiceUserId s_pad1_user = ORBIS_USER_SERVICE_USER_ID_INVALID;
static u32 s_previous_pad_buttons[Pad::NUM_CONTROLLER_PORTS] = {}; // by the PS2's place, Pad::GetPad's order
static double s_pads_last_check = -10.0;
static int s_multitap = 0; // this game started with one in: bit 0 the PS2's port 1, bit 1 its port 2
static int s_multitap_read = 0; // the port (1, 2) whose places B-D the game reads: it's in a mode for more than two; 0 none
static u32 s_multitap_asked = 0; // bit i: this game has asked for a multitap in port i + 1
static bool s_multitap_told = false;
static int s_players_listed = 0; // 569 in the app: how many can play this game, by the package's list (ForjaJugadores.h); 0 it isn't there
static bool s_players_four = false; // or because it asked for a multitap with controllers, now or another time

static int GamePlayers() { return s_players_listed ? s_players_listed : s_players_four ? 4 : 0; }

// 569 in the app, "Jugar en línea" (ForjaEnLinea.h): this game came from a room.
extern bool g_from_room; // GameMenu.cpp
static bool s_online = false, s_online_playing = false, s_online_ended = false, s_online_apart = false;
// 655 in the app: in a match the panel (L3+R3) goes over the running game, that doesn't stop for anybody; only this player's controller rests.
static bool s_panel_live = false;
static bool s_panel_pauses = false; // /data/ForjaSX2/vm-linea-panel-pausa: the panel stops the game for everybody, as in the 1.15
static bool s_online_still = false; // inside OnlineWaiting: the game stands, and the panel works from there
static bool s_leave_asked = false, s_go_on_without = false; // its two rows
static std::atomic<int> s_stop_asked{0}; // 1 to the library, 2 out of the app: with the EE out of the game (VMHostPoll)
static bool s_room_begins = false; // 657 in the app: this game's room starts the match, and Forja opens again for it
static int s_online_wait_told = -1; // the place that OnlineWaiting's notice named
// 675 in the app, coming back to a match (ForjaVolver.h). Each of these takes the EE out of its loop: OnlineStops.
static bool s_online_point = false; // everybody stands after this frame, for somebody who comes back
static bool s_online_keeps = false; // the host is left alone in its room: the match is kept as it is
static bool s_online_port_new = false; // from the frame that everybody goes on from, OnlinePort begins again, as from the first one
static bool s_online_back = false; // this console went on alone, and it's calling the room of before with the game open
static std::string s_room_serial, s_room_name;
static u32 s_room_crc = 0;
static u8 s_online_players = 0; // bit i: the room's place i plays
static int OnlineCount() { return std::popcount(s_online_players); }
static int s_autotest_players = 0; // the lab's own controllers: the highest player with something to do up to now
static OrbisPadData s_autotest_pads[4] = {};
// SIO/Sio2.cpp
extern std::atomic<u32> g_forja_mtap_seen[2];
extern u32 g_forja_mtap_red[2];
// Compilation 80: the controllers playing (1 to 4), for the session's summary (HostVM.cpp).
std::atomic<int> g_forja_pads{1};
static u32 s_blocked_pad_buttons = 0;
static bool s_menu_chord_latched = false;
// Forja SX2 (compilation 53): what opens this menu (ajustes.ini menu_boton): 0 L3+R3, 1 the touchpad's right half, 2 both. The
// touchpad is the PS2's Select (VMHostUpdateController), so only a click on its right half is the menu's and its left half
// stays Select; a press that opened the menu never reaches the game.
static int s_menu_button = 0;
static bool s_menu_touch_held = false;
static bool s_game_menu_open = false;
static unsigned s_game_menu_selection = 0;
static double s_open_rooms_told = -1.0; // 646 in the app: TellOpenRooms, PublishOpenRoomsText
static bool s_open_rooms_sure = false;
static int s_open_rooms_count = 0;
static ForjaAbiertas::Sala s_open_room; // the only one, to go straight into it (ForjaIrASala); its id empty: to the list
static std::string s_open_room_game;
// Forja SX2: the L3+R3 menu's save state slot (0-4, shown as 1-5), whether it holds a state, and the last action's result
// (PS4GameMenu::StateAction).
static unsigned s_state_slot = 0;
static bool s_state_slot_used = false;
static unsigned s_state_action = 0;
static unsigned s_game_upscale = 1;
static unsigned s_max_game_upscale = 1;
static unsigned s_res_gave_from = 0; // 464 in the app: the player's own resolution when it gave way (UpdateResolutionGives), 0 when it didn't
static bool s_res_by_hand = false; // 464 in the app: the player moved the menu's row in this session
static bool s_res_up_by_hand = false; // 543 in the app: ...and up: only that stops the resolution from giving way when the graphics are full
static unsigned s_res_for_rate = 0; // 481 in the app: the resolution before the step given for a frame in each refresh, to give it back
static unsigned s_res_rate_kept = 0; // 542: the same once it was worth it, for "30 fijos" to give it back
static unsigned s_game_aspect = 1;
static unsigned s_game_sharpness = 0; // Forja SX2 (compilation 44): the Nitidez row (SharpnessFromConfig)
static unsigned s_game_textures = 0; // Forja SX2 (compilation 44): the row of the texture packs (0 off, 1 on; 625: no "preloaded", it doesn't fit)
static bool s_game_show_performance_overlay = true;
static int s_game_ee_rate = -1;
static int s_game_ee_fixed = 0; // 628 in the app: the player's 150, 180, 200 or 300 %, with s_game_ee_rate at 1 (ForjaCpuPs2.h); 0: none
static bool s_dpad_stick = false, s_dpad_stick_all = false; // 627 in the app: the d-pad and the left stick in each other's place, in this game and in all
static int s_vibration = ForjaVibracion::DeFabrica, s_vibration_all = ForjaVibracion::DeFabrica; // 695 in the app: in this game and in all
static int s_online_index = 0, s_online_place = 0; // 695 in the app: which of the room's players is this console's, and its place in the PS2
// Forja SX2: console detection. The PS4's CPU runs at 1.6 GHz; a PS4 Pro runs it at ~2.13 GHz in Pro
// mode or with Boost Mode ("Modo optimizado") on. No system call tells an app which one it got, so the
// clock is measured: a chain of dependent adds takes one cycle each on Jaguar, so adds per second is the
// clock. ~40 ms, once, on the EE's own core before the VM starts.
static double s_console_cpu_ghz = 0.0;
static std::string s_console_system; // Forja 1.06: the system software's version (main), for the session's summary
static int s_console_neo = 0;        // ...and the Pro mode
static bool s_console_fast_cpu = false;
// Compilation 87: whether the console itself is a Pro, Boost Mode or not. The first report from another player (F-3420,
// FIFA Street 2, 2026-10-25) said "PS4 normal o Slim (o una Pro sin el Modo Boost)": the clock alone can't tell a Pro
// without Boost Mode from a Slim. The system says it: sceKernelHasNeoMode and sceKernelIsAuthenticNeo (both in the report,
// to check them against Joseph's Pro).
static int s_console_has_neo = 0, s_console_authentic_neo = 0;

// The console's name for the report and the channel's line.
static const char* ConsoleName()
{
	if (s_console_fast_cpu)
		return "PS4 Pro con el Modo Boost";
	if (s_console_has_neo > 0 || s_console_authentic_neo > 0)
		return "PS4 Pro sin el Modo Boost";
	return "PS4 normal o Slim";
}
// For GameMenu.cpp. True until measured.
bool g_forja_console_fast_cpu = true;

static void MeasureConsoleCpu()
{
	constexpr u64 iterations = 20000000; // x4 dependent adds
	u64 value = 0;
	const auto start = Common::Timer::GetCurrentValue();
	for (u64 i = 0; i < iterations; ++i)
		asm volatile("add $1, %0\n\tadd $1, %0\n\tadd $1, %0\n\tadd $1, %0" : "+r"(value));
	const double seconds = Common::Timer::ConvertValueToSeconds(Common::Timer::GetCurrentValue() - start);
	s_console_cpu_ghz = seconds > 0.0 ? (static_cast<double>(iterations) * 4.0) / seconds / 1e9 : 0.0;
	s_console_fast_cpu = s_console_cpu_ghz >= 1.9;
	g_forja_console_fast_cpu = s_console_fast_cpu;
	ProbeLog("Console CPU: ~%.2f GHz (%s)\n", s_console_cpu_ghz,
		s_console_fast_cpu ? "PS4 Pro with Pro mode or Boost Mode" : "base PS4/Slim, or a Pro without Boost Mode");
}

// Forja SX2: automatic video mode state (see UpdateVideoMode).
extern u64 g_forja_ipu_decodes; // pcsx2/IPU/IPU.cpp: IDEC/BDEC commands since boot
static bool s_video_mode_enabled = true;
static bool s_video_active = false;
static int s_video_saved_rate = 0;
static u64 s_video_last_decodes = 0;
static double s_video_last_check = 0.0;
static double s_video_last_busy = -100.0;
static double s_video_since = 0.0;
// Compilation 87: when the last movie ended, and whether movies come and go (menus with movies behind them).
static double s_video_last_off = -100.0;
static bool s_video_flapping = false;
static unsigned s_video_busy_checks = 0;
static constexpr int VIDEO_EE_RATE = -3;
// Compilation 49: Modo video "Auto" ([Forja] VideoMode = 2, and the global "Sí" for a game whose profile does not set it).
// Compilation 51: it looks for the EE rate that shows the most movie pictures a second, from 31 to 100 %. The pictures come
// from the game's decoder, which needs EE cycles (too low a rate: fewer pictures, at full speed), while the PS4 runs the EE
// more slowly the higher the rate (too high: the whole movie slows down). Tales of the Abyss (2026-10-18): 17-20 pictures a
// second at 36 % (99 % speed), 21 at 50 % (94 %), 23 at 60 % (85 %) and 14 at 100 % (38 %); God of War II: 17-21 at 27 %,
// 23 at 60 % (92 %). The best rate differs by game and by movie, so it measures. Builds 51-64 compared the pictures a second
// between windows, which change with each scene; compilation 65 keeps the highest rate that plays the movie in real time
// (UpdateVideoMode). Builds 49-50 stepped on the speed alone, between 31 and 60 %: never above 60 %, and down for movies whose
// decoder was short of EE cycles; 65 also goes up, a step a movie, while the speed holds. The rate in use is where the game's
// next movie starts.
enum class VideoProbe
{
	Measure, // the rate in place
	Up,      // one step up, kept only if the movie still plays in real time
	Down,    // compilation 76: one step down, kept only if the movie keeps its pictures and runs faster
};
static bool s_video_auto = false;
static int s_video_auto_rate = VIDEO_EE_RATE; // where the game's next movie starts
// Compilation 65: the highest rate the game's movies may use: a rate found too slow (under 92 %, 90 since 66) lowers it for the rest of the
// game, so no movie tries it again (each change resets the EE recompiler, a stop of 100-250 ms: Crash Nitro Kart's intro had
// 8 to 12 in two minutes, 2026-10-20). And one step up a movie at most (compilation 68: a step a window while the movie is short of
// pictures, up to the ceiling).
static int s_video_auto_ceiling = 0;
// Compilation 68: the movie's pictures (in the PS2's seconds) before a step up, to see whether the step gave it more, and the
// windows in a row under the speed floor.
static double s_video_probe_pictures_before = 0.0;
static unsigned s_video_slow_windows = 0;
// Compilation 76: the other way. A movie with pictures to spare (30 % more than one every two PS2 vsyncs) that runs under 95 % tries
// a step down, and keeps it if it still has all its pictures and runs 4 points faster; otherwise that rate is the game's floor.
// Resident Evil 4 (2026-10-23): its movies showed 50 pictures a PS2 second, twice the 25 they need, at 85 % speed with the EE
// over its time, and the old Auto held -3 since it only went down under 78 %. The speed before the step, to compare.
static int s_video_auto_floor = -5; // VIDEO_AUTO_LOWEST
static double s_video_probe_speed_before = 0.0;
// Compilation 65: the video meter. The IPU's sampled profile (PS4IPUProfile: one worker call in 128, one register access in
// 1024; the GS thread writes "IPU profile" and "Video meter:" lines every 5 s) is on while a movie plays, to see how much of
// the EE thread the decoding takes; vm-profile-ipu keeps it on all the time and vm-no-ipu-profile off.
static bool s_ipu_profile_marker = false;
static bool s_ipu_profile_off = false;
// Compilation 65: the window's samples taken while the IPU decoded at a movie's pace. A window mostly without (a load, the gap
// between two movies) decides nothing: its speed says nothing about the movie, and a low one would lower the game's ceiling.
static unsigned s_video_probe_busy_samples = 0;

// Compilation 66: the EE thread's split as well (PS4EEEventProfile: one event in 1024, its phases and the game's code after it),
// in one line, "Video meter: EE thread"; vm-profile-ee / vm-profile-perf keep the full profile on all the time.
static bool s_ee_profile_marker = false;

static void ForjaVideoMeter(bool movie)
{
	const bool on = !s_ipu_profile_off && (s_ipu_profile_marker || movie);
	PS4IPUProfile::s_sampling.enabled = on;
	PS4IPUProfile::s_access_sampling.enabled = on;
	if (!s_ee_profile_marker)
	{
		PS4EEEventProfile::s_sampling.enabled = on;
		PS4EEEventProfile::s_sampling.gap_pending = false; // no gap from before the switch
		PS4EEEventProfile::s_sampling.gap_observer = nullptr; // no table of gaps, only the split
		PS4EEEventProfile::s_compact.store(on, std::memory_order_relaxed);
	}
}

// 560 in the app, "Video sin estorbar" ([Forja] VideoSinEstorbar). The Auto lowered the PS2's CPU to 50 % at the start of every movie, a rate at
// which some players drop pictures with the PS4's core half free (the same slot of Guitar Hero III: 130 even pictures and none uneven at 60 %, 107
// and 15 at 50 %), and climbed back a step each 4.5 s. It also took any movie for one at half the PS2's refresh: Crash Nitro Kart's, 30 pictures a
// second at 50 Hz, stayed at 24.7 for "having them all". Now a movie starts at the game's own rate, or at 75 % if that is lower (60 % on a PS4 without
// Boost Mode, not measured above it), and the steps are measured (562).
static bool s_video_gentle = false, s_video_smooth = false;
// 562: it goes down only if the movie runs slow, keeps the step only if it gave speed and the movie still has its pictures, and goes up if it is
// at full speed and short of them. Never over 100 %: a game at 130-300 % (GameDB, "CPU si hace falta") has its own rate back afterwards.
static constexpr int VIDEO_GENTLE_UNSET = 99;
static int s_video_gentle_learnt = VIDEO_GENTLE_UNSET; // where the game's next movie starts
static int s_video_gentle_rate = 0, s_video_gentle_floor = -4, s_video_gentle_ceiling = 0; // this movie's
static int s_video_gentle_try = 0, s_video_gentle_before = 0; // the step being measured (-1 down, 1 up) and the rate before it
static bool s_video_resting = false;
static int GentleVideoStart();
static unsigned s_video_gentle_slow = 0;
static double s_video_gentle_speed_before = 0.0, s_video_gentle_pictures_before = 0.0;
extern std::atomic<bool> g_forja_movie_smooth; // GSRendererHW.cpp
extern void ForjaPaceTotals(u32 out[6]); // GSRendererPS4.cpp
// A movie's count, for the log (either Auto).
struct ForjaMovieCount
{
	double since = 0.0, last_line = 0.0, speed_sum = 0.0, speed_min = 1000.0;
	u32 samples = 0, pace[6] = {}, breaks = 0, holes = 0, changes = 0;
	int first_rate = 0;
};
static ForjaMovieCount s_movie_count;

static void ForjaMovieCountLine(double elapsed, const char* when)
{
	u32 pace[6];
	ForjaPaceTotals(pace);
	unsigned breaks = 0;
	unsigned long long limited = 0;
	PS4Audio::Totals(breaks, limited);
	const ForjaMovieCount& m = s_movie_count;
	const u32 n[6] = {pace[0] - m.pace[0], pace[1] - m.pace[1], pace[2] - m.pace[2], pace[3] - m.pace[3], pace[4] - m.pace[4], pace[5] - m.pace[5]};
	const double seconds = std::max(0.1, elapsed - m.since);
	ProbeLog("Movie (560): %s, %.1f s; pictures of 1/2/3/4/5/6+ vsyncs: %u %u %u %u %u %u (%.1f a second); speed %.1f %% (lowest %.0f); sound: %u breaks, %u holes; "
			 "EE rate %d -> %d, %u changes; %s%s\n", when, seconds, n[0], n[1], n[2], n[3], n[4], n[5], (n[0] + n[1] + n[2] + n[3] + n[4] + n[5]) / seconds,
		m.samples ? m.speed_sum / m.samples : 0.0, m.samples ? m.speed_min : 0.0, breaks - m.breaks,
		g_forja_sound_holes.load(std::memory_order_relaxed) - m.holes, m.first_rate, static_cast<int>(EmuConfig.Speedhacks.EECycleRate), m.changes,
		!s_video_auto ? "fixed" : s_video_gentle ? "gentle" : "the old Auto", s_video_smooth ? ", smooth" : "");
}

static VideoProbe s_video_probe = VideoProbe::Measure;
static double s_video_probe_since = 0.0; // when the rate being measured was put in place
static double s_video_probe_fps_sum = 0.0;
static double s_video_probe_speed_sum = 0.0; // compilation 64: the speed over the same window
static unsigned s_video_probe_samples = 0;
static constexpr int VIDEO_AUTO_LOWEST = -5; // 31 %
static constexpr int VIDEO_AUTO_HIGHEST = 0; // 100 %
static constexpr double VIDEO_PROBE_SETTLE = 1.5;
static constexpr double VIDEO_PROBE_WINDOW = 3.0;
static constexpr double VIDEO_DECODES_PER_SECOND = 2000.0; // a movie: tens of thousands; gameplay: ~0
// Compilation 66: the Auto's speed floor, and "short of pictures": under 92 % of a picture every two PS2 vsyncs (30 at 60 Hz,
// 25 at 50 Hz, what PS2 movies use), counted in the PS2's own seconds (pictures a second over the speed).
// Compilation 68: 78 % and 95 %. A movie short of pictures is short of sound too: its player, short of EE cycles, leaves
// silences (Joseph's recordings of Tales of the Abyss, 2026-10-20: ~1.9 cuts a second at 36 %, ~1.2 at 44 %, "el audio
// sigue distorsionado"; at 57 % it had all its 30 pictures, and on 2026-10-15 no silences). So the movie gets the EE rate that
// gives it all its pictures, down to 78 % speed: the time stretching keeps its sound whole at that speed, a little slower.
static constexpr double VIDEO_SPEED_FLOOR = 78.0;
static constexpr double VIDEO_SHORT_OF_PICTURES = 0.95;
static constexpr double VIDEO_SPARE_PICTURES = 1.3; // compilation 76: s_video_auto_floor
static constexpr double VIDEO_SPARE_SLOW = 95.0;
static constexpr double VIDEO_DOWN_GAIN = 4.0;
extern double GetVerticalFrequency(); // pcsx2/GS.h (Counters.cpp): the PS2's refresh now
// Forja SX2: the running game's profile (pcsx2/ForjaGameProfile.h): its factory profile under the player's own. Read before
// the VM boots, from the library's scan of the image, and again if PCSX2 identifies another disc.
extern bool g_orbis_fg_wanted; // pcsx2/GS/Renderers/Vulkan/GSDeviceVK.cpp: frame generation, read by the GS at every frame
extern bool g_orbis_fg_fluid;  // ...and its fluid mode (compilation 40: [Forja] FrameGen = 2)
extern std::atomic<bool> g_forja_fg_cap; // 540 in the app, "30 fijos" ([Forja] FrameGen = 3): GSRendererPS4.cpp, ps4/core/framegen/ForjaFgCap.h
static bool s_fg_cap = false; // ...the same, for what takes a game over 30 here: "60 FPS donde quepa" and the frame in each refresh
extern bool g_orbis_fg_movie;  // ...and a movie playing (compilation 66: no pauses for the speed, OrbisFrameGenPacing.h)
extern bool g_orbis_fg_held;   // ...and held for a PAL game's movie on a 59.94 Hz TV (Forja 1.06, ForjaMovieSettings)
extern bool g_orbis_fg_gave_up; // ...off for this game, where it cost speed (Forja 1.06, OrbisFrameGenPacing.h GaveUp)
extern bool g_forja_fg_free_flip; // 221 in the app, "Cuadros generados sin candado" (GSDeviceVK.cpp)
extern std::atomic<bool> g_forja_fg_one_notice; // 549 in the app, "Un aviso por cuadro" (GSRendererPS4.cpp)
extern bool g_forja_fg_deep; // 222 in the app: six display images ahead with it (GSDeviceVK.cpp, VulkanVideoOut.h)
extern std::atomic<bool> g_forja_fg_cpu_can_lower, g_forja_fg_lower_request; // 228 in the app, "Generación primero" (GSDeviceVK.cpp)
extern std::atomic<int> g_forja_fg_pass; // 229/231 in the app: 1 the 136 pass, 2 v2, 3 "Mezcla" (GSDeviceVK.cpp; [Forja] FGPase, vm-fg-pase-viejo)
static bool s_fg_pass_old_marker = false; // 229 in the app: vm-fg-pase-viejo, the 136 pass for every game
static bool s_fg_cpu_first = true; // ditto: off with vm-fg-cpu-libre
extern std::atomic<unsigned> g_orbis_fg_restart; // ...its "off for this game" starts over when this changes (Forja 1.06)
static ForjaGameProfile::Values s_profile;
static bool s_global_video_mode = true; // ajustes.ini
static bool s_global_frame_gen = false; // ajustes.ini
static int s_global_cpu_auto = ForjaSettings::Values{}.cpu_auto; // ajustes.ini (compilation 45)
static int s_global_ee_rate = 0; // 523 in the app: the player's choice for every game too: nothing raises it by itself then
static bool s_frame_gen_blocked = false; // the last try hung the GPU (fg-en-prueba): off for this launch
static int s_video_ee_rate = VIDEO_EE_RATE;
// Forja SX2 (compilation 35): the automatic PS2 CPU speed (UpdateCpuAuto). floor: 0 off, -1..-6 the lowest EE rate it may use;
// base: the game's own rate while it is lowered; steps: how many steps below base it runs now.
static int s_cpu_auto_floor = 0;
static int s_cpu_auto_base = 0;
static int s_cpu_auto_steps = 0;
static double s_cpu_auto_last_check = 0.0;
static double s_cpu_auto_last_change = -100.0;
static unsigned s_cpu_auto_slow_checks = 0;
static unsigned s_cpu_auto_room_checks = 0;
// 732 in the app, "La CPU no baja por calentar": with a console at 1.6 GHz (a PS4, a Slim, a Pro without Boost) each game's start and each saved state took
// the PS2 CPU from 100 to 75 %: for some seconds half of the EE's thread is the app making the game's code again ("Código listo"), the speed is
// under 95 %, and that was taken for the game being too much. And once down, 60 s with no way up: Shadow of the Colossus at 20 frames a second
// and 100 % of speed with its EE at 53 % (2027-01-02, four sessions of four). So: what is slow while the app makes code doesn't count (30 s in a
// row at most, a game that changes its code all the time is slow for good), and a step that left plenty of room is given back at once. If it
// comes down again within a minute, it was the game: five minutes with the calm of always. /data/ForjaSX2/vm-cpu-auto-antes: as before.
static u32 s_cpu_auto_seen_blocks = 0;
static double s_cpu_auto_making_since = -1.0, s_cpu_auto_last_making = 0.0, s_cpu_auto_quick_at = -1000.0, s_cpu_auto_no_quick_until = 0.0;
static unsigned s_cpu_auto_quick_checks = 0;
static double s_cpu_auto_quick_sum = 0.0; // 732: of the busiest thread, one step up, in those looks
static bool s_cpu_auto_before = false;
// Compilation 122: "CPU automático vuelve a subir" ([Forja] CpuAutoSube) and "Salto Auto afinado" ([Forja] SaltoAutoAfinado), both off until
// measured (herramientas/simulaciones/simular_automaticos_escenas.py). What the cycle skip's Auto tells UpdateCpuAuto: whether it can still
// help (a step up left and not blocked) and whether it is at the game's factory value. The CPU's tries up: when the last one was, how long
// until the next may be, and the wait after a failed one.
static bool s_cpu_auto_up = false, s_skip_auto_fine = false;
static bool s_skip_keeps_frames = false; // 146 in the app: [Forja] SaltoCuidaCuadros, "Al vuelo cuida los cuadros"
static int s_skip_techo16 = 48; // 154 in the app: [Forja] SaltoTecho, "Techo del salto" (48: none)
static bool s_techo_by_itself = false; // 573 in the app: it came with "A/B por pasadas" (ForjaSkipInstantVsync)
static u32 s_techo_gone_crc = 0; // ... and this game was slower with it
static unsigned long long s_techo_block_n = 0, s_techo_block_lost = 0;
static unsigned s_techo_block_bad = 0;
static int s_skip_probe_mode = 0; // 272 in the app: [Forja] SaltoBajaSolo, "Salto que baja solo" (1 on, 2 A/B; 0 off; 274: 3 A/B of its pace)
// 579 in the app, "Salto con el tope suelto": with a game's own frame limit off (CuadroLibre) its frames are what the slowest thread can make, and
// a skip the EE doesn't need only takes them away. Battlefield 2, the EE at 0.55 of a vsync: up to 16/16 after a hitch, 22 frames a second instead of
// 30 for the 5 s it took to come down. So then, with the mean use under SI_LOOSE_FULL, one vsync lost alone doesn't send it up, and it comes down
// after one second with one lost at most (3 s with none). Off (only with /data/ForjaSX2/vm-salto-suelto): not tried on the console. On its traces
// of 11 other games it loses the same vsyncs in ten, 110 of 1000 instead of 97 in the other.
static std::atomic<int> s_skip_loose{0};
// 586 in the app, "Salto fino": in that same case (a game's own limit off) what loses the vsyncs is the GS thread, full with the frames the game makes, and
// the EE's use, which counts its waits for that thread, sent the skip up 8 sixteenths or more at a time: Battlefield 2 went 1 -> 13 -> 1 every 5 s, at
// 33.6 frames a second and the threads idle half of the time, when they can make over 40. So: up 2 at a time, and down 1 after 0.8 s with none lost.
// Measured in its heavy view, playing as anyone would (2026-12-29): 29.4 frames a second without it, 42.2 and 43.7 with it, at 98-100 % of speed.
// 589: only with its kind of limit (s_free_frame.object) until it's measured in others: in GTA San Andreas the thread that is full is the EE's.
// /data/ForjaSX2/vm-salto-fino-no: as before.
static std::atomic<int> s_skip_fine{1};
static int s_skip_hitch_free = 0; // 277 in the app: [Forja] SaltoSinTirones, "Salto sin tirones"
// Compilation 124: "Revisión rápida del código" for this game ([Forja] RevisionRapida), and the FTP marker vm-skip-smc (for every game).
static bool s_fast_code_game = false, s_fast_code_marker = false;
// Compilation 127: "Efectos listos al arrancar" for this game ([Forja] EfectosListos); the GS thread reads the atomic at every vsync.
static bool s_effects_ahead_game = false;
extern std::atomic<bool> g_forja_effects_ahead; // ps4/core/GSRendererPS4.cpp
// Compilation 128: "CPU sin tirones" for this game ([Forja] CpuSinTirones). The EE recompiler takes the mode at its next reset
// (x86/ix86-32/iR5900.cpp: g_forja_cpu_seamless is what is wanted, g_forja_cpu_seamless_active what its blocks were made with).
static bool s_cpu_seamless_game = false;
// Compilation 130: "Disco sin esperas" for this game ([Forja] DiscoSinEsperas); pcsx2/CDVD/CDVD.cpp reads the atomic at each read.
static bool s_disc_no_wait_game = false;
static int s_safe_mode = 0; // compilation 131: [Forja] ModoSeguro, 0 no, 1 partial, 2 total
static bool s_ps1_game = false; // compilation 131: the game chosen in the library is a PS1 one
// Compilation 132: the three new rows, and "Empujón de cuadros" while it has the PS2 CPU raised (the rate to go back to).
static bool s_code_ahead_game = false, s_vu_jumps_game = false, s_frame_push = false, s_push_active = false;
static int s_push_saved_rate = 0;
static std::string s_code_ahead_path;
#if defined(PCSX2_PS4_VM_BOOT_JIT)
extern std::atomic<bool> g_forja_code_ahead; // pcsx2/x86/ix86-32/iR5900.cpp
extern std::atomic<u32> g_forja_code_ahead_known, g_forja_code_ahead_done, g_forja_code_ahead_left;
extern std::atomic<u32> g_forja_code_ahead_started, g_forja_code_ahead_passes; // compilation 133
extern std::atomic<u32> g_forja_code_ahead_caught; // compilation 134
extern void ForjaCodeAheadBegin(const char* path, bool running);
extern bool ForjaCodeAheadSave(const char* path, bool force);
extern bool ForjaCodeAheadSlotSave(); // 417 in the app
extern std::atomic<bool> g_forja_vu_jump_inline; // pcsx2/x86/microVU.cpp
#endif
static bool s_skip_fast_running = false; // compilation 131: "Salto de ciclo: Al vuelo" has the game's skip (UpdateCycleSkipFast)
extern std::atomic<int> g_forja_skip16; // pcsx2/MTVU.cpp (compilation 135)
extern std::atomic<s32> g_forja_vif1_fuse; // pcsx2/R5900.cpp (151 in the app, "VIF1 en menos turnos")
extern u64 g_forja_vif1_fused;
extern u64 g_forja_vif1_not_joined[5]; // pcsx2/R5900.cpp (152 in the app)
extern std::atomic<bool> g_forja_vu1_ahorro; // pcsx2/MTVU.cpp (152 in the app, "Ahorro del VU1")
extern std::atomic<int> g_orbis_vu1_dump_request; // pcsx2/MTVU.cpp: the VU thread runs OrbisVU1Dump (microVU.cpp) between two programs
static bool s_vu1_map_wanted = false; // 152 in the app: /data/ForjaSX2/vm-vu1-mapa at the game's start
static unsigned s_vu1_map_beats = 0;
static bool s_vu1_runs_wanted = false; // 478 in the app: /data/ForjaSX2/vm-vu1-corridas at the game's start (MTVU.cpp, ForjaVU1RecordRun)
// 214 in the app: /data/ForjaSX2/vm-ee-jit-volcado at the game's start (its two hex numbers: the range; empty, 0x00100000-0x02000000).
void ForjaEEJitDump(u32 lo, u32 hi); // pcsx2/x86/ix86-32/iR5900.cpp
extern bool g_forja_ee_counts; // ditto (429 in the app: /data/ForjaSX2/vm-ee-cuentas)
void ForjaEECountsZero();
static bool s_ee_jit_dump_wanted = false;
static u32 s_ee_jit_dump_lo = 0, s_ee_jit_dump_hi = 0;
static unsigned s_ee_jit_dump_beats = 0;
// 220 in the app, "Volcado del VIF1" (pcsx2/Vif_Transfer.cpp): /data/ForjaSX2/vm-vif1-volcado at the game's start.
extern u64* g_forja_vifrec_buf;
extern u32 g_forja_vifrec_n, g_forja_vifrec_cap;
static bool s_vif1_rec_wanted = false;
static unsigned s_vif1_rec_beats = 0;
extern u64 g_forja_mpg_total, g_forja_mpg_same;
extern std::atomic<int> g_forja_vu1_dead_flags; // pcsx2/MTVU.cpp (153 in the app, "Banderas muertas del VU1")
extern std::atomic<bool> g_forja_vu1_status_one_copy; // pcsx2/MTVU.cpp (283 in the app, "Estado en una sola copia")
extern std::atomic<u64> g_forja_vu1_status_one_copy_jumps, g_forja_vu1_status_one_copy_branches; // 283/284 in the app
extern std::atomic<bool> g_forja_vu1_mac_one_copy; // pcsx2/MTVU.cpp (286 in the app, "MAC en una sola copia")
extern std::atomic<u64> g_forja_vu1_mac_one_copy_moves;
extern std::atomic<bool> g_forja_vu1_keep_regs; // pcsx2/MTVU.cpp (157 in the app, "Registros entre bloques")
extern std::atomic<u64> g_forja_vu1_kept_blocks, g_forja_vu1_kept_links;
extern std::atomic<bool> g_forja_vu1_three_op, g_forja_vu1_mem_reg; // pcsx2/MTVU.cpp (158 in the app)
extern std::atomic<u64> g_forja_vu1_three_op_copies, g_forja_vu1_mem_reg_loads, g_forja_vu1_mem_reg_reuses;
extern std::atomic<bool> g_forja_vu1_mac_just; // pcsx2/MTVU.cpp (159 in the app)
extern std::atomic<u64> g_forja_vu1_mac_left_out;
extern std::atomic<u64> g_forja_vu1_flag_risk_progs, g_forja_vu1_flag_missed; // pcsx2/MTVU.cpp (160 in the app)
extern std::atomic<bool> g_forja_vu1_one_count; // pcsx2/MTVU.cpp (161 in the app)
extern std::atomic<bool> g_forja_vu1_mac_jump; // pcsx2/MTVU.cpp (162 in the app)
extern std::atomic<bool> g_forja_vu1_mac_end; // pcsx2/MTVU.cpp (163 in the app)
extern std::atomic<bool> g_forja_vu1_addr2, g_forja_vu1_minmax_int, g_forja_vu1_lanes, g_forja_vu1_block_end, g_forja_vu1_clip; // pcsx2/x86/microVU.cpp (610-614 in the app)
extern std::atomic<int> g_forja_vif_tramos_mode; // pcsx2/Vif_Transfer.cpp (167 in the app, "VIF en tramos")
extern std::atomic<bool> g_forja_vif_tramos_check_only;
extern std::atomic<u64> g_forja_vif_tramos_runs, g_forja_vif_tramos_unpacks, g_forja_vif_tramos_words;
extern std::atomic<u64> g_forja_vif_tramos_checked, g_forja_vif_tramos_wrong;
extern u32 g_forja_vif_tramos_first_wrong[2][10];
extern std::atomic<u32> g_orbis_mtvu_ring_kb; // pcsx2/MTVU.cpp (169 in the app, "Cola corta del VU1")
extern std::atomic<int> g_orbis_mtvu_batch; // pcsx2/MTVU.cpp (194 in the app, "Aviso al VU1 por pedazo")
#include "ForjaVifThread.h" // pcsx2 (195 in the app, "VIF en su hilo")
#include "ForjaIopThread.h" // pcsx2 (336 in the app, "IOP en paralelo")
#include "ForjaSinEE.h" // pcsx2 (344 in the app, "Cadena sin el EE")
#include "ForjaGuiones.h" // pcsx2 (527 in the app, "RecogerGuiones")
extern std::atomic<bool> g_forja_vif_adelanto; // pcsx2/Vif1_Dma.cpp (170 in the app, "VIF1 por adelantado")
extern u64 g_orbis_vif1_tag_ids[8]; // pcsx2/Vif1_Dma.cpp (the VIF1 DMA tags read, per ID)
extern u64 g_forja_chain_n, g_forja_chain_tags, g_forja_chain_cycles, g_forja_chain_cut, g_forja_chain_normal; // pcsx2/Vif1_Dma.cpp (247)
extern u64 g_forja_chain_mfifo, g_forja_chain_reads[3];
extern std::atomic<int> g_forja_cadena_mode; // pcsx2/MTVU.cpp (249 in the app, "Cadena en bruto")
extern std::atomic<int> g_forja_copia_ab; // pcsx2/MTVU.cpp (258 in the app, "Copia A/B")
extern std::atomic<int> g_forja_rapido; // pcsx2/MTVU.cpp (264 in the app, "Recorrido rápido")
extern std::atomic<int> g_forja_tandas; // pcsx2/MTVU.cpp (290 in the app, "Recorrido en tandas")
extern u64 g_forja_tandas_ahead; // pcsx2/MTVU.cpp (290 in the app)
extern u64 g_forja_rapido_codes, g_forja_rapido_upk, g_forja_rapido_exec; // pcsx2/MTVU.cpp (264 in the app)
extern "C" void ps4_clock_count_reads(int on); // ps4/runtime/ps4_runtime.cpp (258 in the app, "Reloj sin choques")
extern u64 g_forja_cad_begin, g_forja_cad_ok, g_forja_cad_skip[8], g_forja_cad_bad[8], g_forja_cad_upk, g_forja_cad_exec, g_forja_cad_mpg;
extern u64 g_forja_cad_lag_sum[2], g_forja_cad_lag_n[2], g_forja_cad_lag_max[2]; // pcsx2/MTVU.cpp (250 in the app, "Cadena copiada")
extern u64 g_forja_cad_copy_n, g_forja_cad_copy_bytes, g_forja_cad_copy_max, g_forja_cad_copy_ticks, g_forja_cad_copy_tags; // Vif1_Dma.cpp
extern u64 g_forja_cad_tag_changed[4];
extern u64 g_forja_cad_kind_n[2], g_forja_cad_kind_ticks[2], g_forja_cad_sum_n, g_forja_cad_sum_ok, g_forja_cad_sum_bad[4]; // (251)
extern u64 g_forja_cad_sum_tot[9], g_forja_cad_sum_odd[4], g_forja_cad_samples[8][10];
extern std::atomic<u32> g_forja_cad_sample_n;
extern u64 g_forja_cad_ee_waits, g_forja_cad_ee_wait_ticks, g_forja_cad_lost; // pcsx2/Vif1_Dma.cpp (252 in the app, "Copia en otro núcleo")
extern u64 g_forja_cad_vu_waits, g_forja_cad_vu_wait_ticks; // pcsx2/MTVU.cpp (252)
extern u64 g_forja_cad_hurries; // pcsx2/Vif1_Dma.cpp (356)
extern u64 g_forja_cad_late, g_forja_cad_start_us; // pcsx2/Vif1_Dma.cpp (253: chains whose copy came late; the thread's start)
extern u64 g_forja_cad_vu_late; // pcsx2/MTVU.cpp (253)
extern u64 g_forja_upk_copia, g_forja_upk_ring, g_forja_upk_split, g_forja_upk_good, g_forja_upk_after_bad[2], g_forja_upk_run,
	g_forja_upk_lost; // pcsx2/MTVU.cpp (254 in the app, "UNPACK desde la copia")
extern std::atomic<int> g_forja_upk_go; // pcsx2/MTVU.cpp (254)
extern u64 g_forja_upk_marks, g_forja_upk_flush; // pcsx2/MTVU.cpp (255 in the app, "Marcas juntas")
extern u64 g_forja_prog_copia, g_forja_prog_run, g_forja_prog_lost, g_forja_prog_checked; // pcsx2/MTVU.cpp (256 in the app)
extern u64 g_forja_mpg_copia, g_forja_mpg_run, g_forja_mpg_lost; // pcsx2/MTVU.cpp (257 in the app, "MPG desde la copia")
extern u64 g_forja_direct_copia, g_forja_direct_entero, g_forja_direct_run, g_forja_direct_skip, g_forja_direct_lost, g_forja_direct_partial,
	g_forja_direct_ad, g_forja_direct_bytes; // pcsx2/MTVU.cpp (259 in the app, "DIRECT desde la copia")
extern u64 g_forja_direct_why[8], g_forja_direct_mixed; // pcsx2/MTVU.cpp (260/261 in the app: why a DIRECT went whole; programs in an open one)
extern u64 g_forja_cad_rows, g_forja_cad_codes, g_forja_cad_tags, g_forja_cad_data_diff[2], g_forja_cad_spr_bytes, g_forja_cad_ram_bytes;
extern u64 g_forja_cad_other, g_forja_cad_late_exec;
extern u64 g_forja_chain_gaps, g_forja_chain_gap_cycles, g_forja_chain_p3[3], g_forja_chain_vgw, g_forja_after_reads[4]; // (248)
extern u64 g_forja_first_look_n, g_forja_first_look_cycles;
extern void OrbisEEStats(u64 out[8]); // pcsx2/MTVU.cpp ([2] and [3]: the VU1 programs' GS notices, Gif_Unit's fast and slow way)
extern std::atomic<int> g_forja_gs_vt_once; // pcsx2/GS/Renderers/Common/GSVertexTrace.cpp (171 in the app, "Vértices una vez")
extern std::atomic<bool> g_forja_gs_vt_once_check_only;
extern std::atomic<u64> g_forja_gs_vt_once_checked, g_forja_gs_vt_once_wrong, g_forja_gs_vt_once_draws, g_forja_gs_vt_once_saved;
extern u32 g_forja_gs_vt_once_first_wrong[4];
extern std::atomic<int> g_forja_gs_ab; // pcsx2/GS/GSState.cpp (183 in the app, "A/B en un dibujo")
extern std::atomic<int> g_forja_gs_full; // pcsx2/GS/Renderers/HW/GSRendererHW.cpp (575 in the app, "Texturas por contenido"): 0 no, 1 yes, 2 it gave up
extern std::atomic<int> g_forja_gs_ab_mix; // pcsx2/GS/GSState.cpp (393 in the app, test version, "Pares de dos formatos")
extern u64 g_forja_ab_mix_switches;
// 322 in the app (test version), "Dibujo repetido" (pcsx2/ForjaGsRepeat.h, GS/Renderers/HW/GSRendererHW.cpp): 0-3, and mode 3's side.
extern std::atomic<int> g_forja_gs_rep_mode, g_forja_gs_rep_side;
extern std::atomic<int> g_forja_gs_franjas; // pcsx2/GS/GSState.cpp (349 in the app, test version, "Franjas juntas")
extern std::atomic<int> g_forja_gs_pares, g_forja_gs_pares_side; // pcsx2/GS/GSState.cpp (333 in the app, test version, "Pares juntos")
namespace ForjaVkRec { extern std::atomic<bool> g_more, g_copies; } // pcsx2/GS/Renderers/Vulkan/ForjaVkRecorder.h (383 in the app, "Grabador completo"; 616, "Copias a la cola")
namespace ForjaClearOnce { extern std::atomic<int> g_mode; } // pcsx2/GS/ForjaClearOnce.h (378 in the app, "Borrado una vez")
namespace ForjaSubidas { extern std::atomic<int> g_on, g_lazy; } // pcsx2/GS/ForjaSubidas.h (579 in the app, "Subidas por contenido"; 590, "Subidas perezosas")
namespace ForjaGsDos { extern std::atomic<int> g_key, g_want, g_core, g_trace, g_refresh_apart; extern int g_mode; } // pcsx2/GS/ForjaGsDosHilos.h (335 in the app, "GS en dos hilos")
// 315 in the app, "Grabador despierto" (pcsx2/GS/Renderers/Vulkan/ForjaVkRecorder.h). 321: off (0) for everyone. The 318 A/B tied
// (Shadow +0.06 FPS in 108 pairs, Bully +0.02 in 202, median ~0): no thread that limits the game waits for the recorder, and spinning
// costs a core. vm-grabador-despierto-si keeps it on, mode 2 (the A/B) stays in the code to measure it again.
extern std::atomic<int> g_forja_rec_awake_mode, g_forja_rec_awake_side;
extern std::atomic<int> g_forja_vk_sets, g_forja_rec_one, g_forja_rep_direct, g_forja_rep_ahead; // 579 in the app: ForjaVkSets.h, ForjaVkRecorder.h, ForjaKeptDraw.h
extern std::atomic<int> g_forja_rep_brief; // 592 in the app, "Mirada corta": ForjaRepBrief.inl
extern std::atomic<int> g_forja_rep_reads, g_forja_rep_bare, g_forja_rep_nothing, g_forja_rep_palette; // 685-688 in the app: GSRendererHW.cpp
extern std::atomic<int> g_forja_draw_again; // the same (592: a draw of its own without Draw's beginning)
extern std::atomic<u64> g_forja_rec_naps, g_forja_rec_waits;
static constexpr int kForjaRecAwakeDefault = 0;
extern u64 g_forja_ab_switches, g_forja_ab_flushes, g_forja_ab_one_draws, g_forja_ab_one_segs, g_forja_ab_replays, g_forja_ab_replay_segs,
	g_forja_ab_capture_fail, g_forja_ab_mismatch;
extern u32 g_forja_ab_diff_offset[8], g_forja_ab_diff_n; // pcsx2/GS/Renderers/HW/GSRendererHW.cpp (183)
extern u64 g_forja_ab_switch_fail[8]; // pcsx2/GS/GSState.cpp (185)
extern u64 g_forja_gif_cut[3]; // the same (576)
extern u32 g_forja_ab_diff_bytes[1024], g_forja_ab_conf_size; // pcsx2/GS/Renderers/HW/GSRendererHW.cpp (187)
extern u64 g_forja_ab_capfail[16];
extern u64 g_forja_ab_submit_why[8]; // GSRendererHW.cpp (188)
extern u64 g_forja_ab_alpha_retries, g_forja_ab_alpha_retry_ok; // GSState.cpp (188)
extern u64 g_forja_ab_skipped; // GSState.cpp (189)
extern std::atomic<int> g_forja_gs_ab_always; // GSState.cpp (579 in the app, "Juntar siempre")
extern u64 g_forja_ab_by_rule, g_forja_ab_same_ctx, g_forja_ab_no_mesh;
extern std::atomic<int> g_forja_gs_strip8; // GSState.cpp (579 in the app, "Tiras de a ocho")
extern std::atomic<int> g_forja_gs_in_place, g_forja_gs_hot; // the same ("Vertices en su sitio", "Anillo caliente")
extern std::atomic<int> g_forja_gs_nap, g_forja_gs_lead; // the same (587: "Siesta sin llamada", "Ventaja corta")
extern std::atomic<int> g_forja_gs_fetch; // the same (592: "Paquetes a tiempo")
extern std::atomic<int> g_forja_gs_run_brief; // the same (592: "Corrida corta")
extern std::atomic<int> g_forja_gs_tell, g_forja_gs_whole; // the same (593: "Avisos por tanda", "Subida entera")
extern std::atomic<int> g_forja_gs_pal_once, g_forja_gs_cut_meter; // the same ("Paletas repetidas", and the meter of the cuts)
extern std::atomic<int> g_forja_gs_again, g_forja_gs_run_trace; // the same ("Vuelta de pareja", "Traza en la tira")
extern std::atomic<int> g_forja_gs_same_known; // the same (588: "Misma malla sabida")
extern std::atomic<int> g_forja_gs_regs, g_forja_gs_copy_trace, g_forja_gs_sprites; // the same (585 in the app, "Registros de una vez", "Traza en la copia", "Sprites de una vez")
extern std::atomic<int> g_forja_gs_far; // the same (594 in the app, "Subida lejos")
extern std::atomic<bool> g_forja_gs_init_apart; // pcsx2/GS/Renderers/Vulkan/GSDeviceVK.cpp (615 in the app, "Subidas sin esperar")
namespace ForjaCopias { extern std::atomic<int> g_on; } // GS/ForjaGsDosHilos.cpp (588: "El grabador copia")
extern u64 g_forja_vifm_pieces[2], g_forja_vifm_codes[2], g_forja_vifm_ticks[2], g_forja_vifm_hardcodes, g_forja_vifm_prefix,
	g_forja_vifm_hard_by[8]; // pcsx2/Vif_Transfer.cpp (193, "VIF en su hilo" step 2)
extern bool g_forja_vifm_on; // pcsx2/Vif_Transfer.cpp (202 in the app: the 193's meter only with vm-vif-medidor)
extern std::atomic<int> g_forja_ev_calm; // pcsx2/COP0.cpp (205 in the app, "Eventos sin prisa")
extern std::atomic<bool> g_forja_vif_breaks_join; // pcsx2/Vif1_Dma.cpp (208 in the app, "Cortes del VIF1 juntos")
extern std::atomic<int> g_forja_spu2_batch; // pcsx2/IopCounters.cpp (211 in the app, "Sonido en tandas")
extern u64 g_forja_ev_calm_ei_skips, g_forja_ev_calm_eret_skips, g_forja_ev_calm_timer;
extern u64 g_forja_ev_calm_status_skips; // pcsx2/COP0.cpp (207 in the app)
extern std::atomic<u64> g_orbis_ee_evtests; // pcsx2/R5900.cpp
extern std::atomic<u64> g_forja_upk_whole; // pcsx2/Vif_Transfer.cpp (203 in the app: UNPACKs taken whole)
extern std::atomic<int> g_forja_vif_inner; // pcsx2/Vif_Transfer.cpp (212 in the app, "Bucle rápido del VIF1")
extern std::atomic<bool> g_forja_ee_cycle_reg; // pcsx2/x86/ix86-32/iR5900.cpp (215 in the app, "Reloj en registro")
extern std::atomic<bool> g_forja_direct_quads; // ditto (495 in the app, "Cuádruples directos")
extern std::atomic<bool> g_forja_same_addr; // ditto (494 in the app, "Dirección repetida")
extern std::atomic<bool> g_forja_ee_return_stack; // ditto (493 in the app, "Pila de retornos")
extern std::atomic<bool> g_forja_ee_short_exits; // ditto (423 in the app, "Salidas cortas")
extern std::atomic<int> g_forja_vu0_lazy; // ditto (425 in the app, "Banderas del VU0 a pedido"; 428: 1 watches the game first, 2 at once)
extern void ForjaVu0Beat(unsigned seconds);
extern std::atomic<bool> g_forja_direct_addr; // ditto (425 in the app, "Direcciones directas")
extern std::atomic<int> g_forja_hand_functions; // ditto (437 in the app, "Funciones a mano")
extern std::atomic<u32> g_forja_hand_calls, g_forja_hand_left;
extern std::atomic<u32> g_forja_hand_which; // ditto (507 in the app)
extern std::atomic<u32> g_forja_hand_cost; // ditto (529 in the app)
static void ForjaHandCostStart(int least); // 531 in the app
extern u64 g_forja_mano_cycles[2];
extern bool ForjaManoCuenta(char* text, size_t size); // ditto: the calls of each one since the last time
extern std::atomic<int> g_forja_full_short; // ditto (515 in the app, "Decimales exactos cortos")
extern std::atomic<int> g_forja_fast_add; // ditto (426 in the app, "Sumas sin saltos"; 427: 2)
extern std::atomic<u32> g_forja_ee_percent; // pcsx2/x86/ix86-32/iR5900.cpp (389 in the app, test version)
extern bool ForjaEERecRepatchPercent(u32 percent) __attribute__((weak)); // ditto (406)
extern std::atomic<int> g_forja_ee_trace; // pcsx2/x86/ix86-32/iR5900.cpp (216/217 in the app, "Bloques largos"): 0 off, 1 the 216's, 2 the 217's
extern std::atomic<bool> g_forja_vtlb_pushpop; // pcsx2/x86/ix86-32/recVTLB.cpp (222 in the app, "Sin push/pop en el EE"): true keeps them
extern std::atomic<u64> g_forja_trace_blocks, g_forja_trace_kept; // ditto: blocks made long, branches kept inside them
extern std::atomic<u64> g_forja_region_jumps; // ditto (502 in the app): the ones whose other side stays inside too
extern std::atomic<u32> g_forja_region_rest;
extern std::atomic<bool> g_forja_xgkick_one; // pcsx2/Gif_Unit.cpp (218 in the app, "XGKICK en una pasada")
extern std::atomic<int> g_forja_vu1_ligero; // pcsx2/Gif_Unit.cpp (379 in the app, "VU1 ligero")
extern std::atomic<bool> g_forja_ee_esperas; // pcsx2/x86/ix86-32/iR5900.cpp (407 in the app, "Esperas sin vueltas")
extern std::atomic<bool> g_forja_gif_rescate; // pcsx2/Gif.cpp (620 in the app)
extern std::atomic<u32> g_forja_espera_bloques;
extern u64 g_forja_espera_vueltas, g_forja_espera_saltos, g_forja_espera_recordadas, g_forja_espera_distintas; // 720: the last two
extern std::atomic<bool> g_forja_exactas; // (600 in the app, "Esperas exactas")
extern std::atomic<bool> g_forja_iop_corto; // pcsx2/x86/iR3000A.cpp (690 and 691 in the app, "IOP más corto")
extern u64 g_forja_exactas_miradas, g_forja_exactas_saltos, g_forja_exactas_vueltas, g_forja_exactas_ciclos;
extern std::atomic<bool> g_forja_exactas_vu1; // (707 in the app)
extern u64 g_forja_exactas_vu1_no, g_forja_exactas_vu1_saltos, g_forja_exactas_vu1_ciclos, g_forja_vu1_avisos;
extern std::atomic<int> g_forja_vu1_mano; // pcsx2/ForjaVU1Mano.cpp (235 in the app, "VU1 a mano")
extern std::atomic<int> g_forja_vu1_mano_recorte; // pcsx2/ForjaVU1Mano.cpp (266 in the app, "Recorte a mano")
extern std::atomic<int> g_forja_vu1_recorte_real; // ditto (331 in the app, "Recortador a mano"): 0 off, 1 compares, 2 on, 3 on side B
extern std::atomic<int> g_forja_vu1_mano_bully; // pcsx2/ForjaVU1Mano2120.cpp (347 in the app, "VU1 a mano (Bully)"): the same four
extern std::atomic<bool> g_forja_vu1_save_bad; // pcsx2/ForjaVU1ManoShadow.cpp (574 in the app, the lab's)
extern std::atomic<int> g_forja_vu1_mano_shadow; // pcsx2/ForjaVU1ManoShadow.cpp (362 in the app, "VU1 a mano (Shadow)"): the same four
extern std::atomic<u64> g_forja_xgk_packets, g_forja_xgk_ad, g_forja_xgk_handler; // ditto: packets, with A+D, through the handler
extern std::atomic<u32> g_forja_vu1_hot; // pcsx2/Gif_Unit.cpp (581 in the app, "Anillo caliente")
extern u32 g_forja_vu1_hot_turns;
extern std::atomic<int> g_forja_vu1_pide; // 582 in the app, "Pasos del VU1 pedidos antes"
namespace ForjaShadow // pcsx2/ForjaVU1ManoShadow.cpp (580 in the app, "VU1 directo")
{
	extern std::atomic<int> g_directo;
	extern std::atomic<int> g_columnas;
	extern std::atomic<u64> g_directo_bytes, g_directo_packets;
} // namespace ForjaShadow
extern u64 g_forja_vif_inner_codes;
extern std::atomic<int> g_forja_vif_racha; // pcsx2/ForjaVifRacha.inl (605 in the app, "Racha de etiquetas"): 0 off, 1 on
extern u64 g_forja_racha[8]; // ditto: runs, tag passes, data passes, UNPACKs, codes by the handlers, usual ends, by the usual loop
extern std::atomic<int> g_forja_vif_una_pasada; // pcsx2/Vif1_Dma.cpp (239 in the app, "VIF1 de una pasada"): 0 off, 1 checks, 2 checks then goes on
#include "OrbisEESema.h" // 241 in the app, "Semáforos sin el núcleo" (pcsx2/R5900OpcodeImpl.cpp)
extern u64 g_forja_up_inplace_used, g_forja_up_inplace_checked, g_forja_up_inplace_bad; // ditto: passes in place
extern u64 g_forja_up_tag_used, g_forja_up_tag_checked, g_forja_up_tag_bad; // ditto: DMA tags of two NOPs
extern std::atomic<bool> g_forja_ee_lzcnt; // pcsx2/x86/iMMI.cpp (173 in the app, "PLZCW rápido")
extern int g_orbis_ps2_language; // pcsx2/CDVD/CDVD.cpp (557 in the app, "Idioma del juego")
extern int g_forja_iop_inline_mode; // pcsx2/x86/iR3000A.cpp (296 in the app, "Escrituras del IOP en línea")
extern u8 g_forja_iop_inline_on;
extern int g_forja_ev_long_mode; // pcsx2/R5900.cpp (303 in the app, "Eventos a la larga")
extern u8 g_forja_ev_long_on;
extern bool g_forja_ahorro_ab; // HostVM.cpp (492 in the app)
extern int g_forja_rec_ab; // ditto (498 in the app)
extern std::atomic<int> g_forja_rec_ab_side; // ditto
static int s_rec_ab_done = 1; // the side the EE's recompiler has
extern u8 g_forja_ahorro_on; // pcsx2/R5900.cpp (492 in the app)
extern int g_forja_gif_piezas; // ditto; 1: "GIF por piezas" (pcsx2/Gif.cpp)
extern int g_forja_gif_join_mode; // pcsx2/R5900.cpp (306 in the app, "GIF en menos turnos")
extern u8 g_forja_gif_join_on;
extern int g_forja_hlines_mode; // pcsx2/Counters.cpp (307 in the app, "Líneas sin parar")
extern u8 g_forja_hlines_on;
extern int g_forja_join_iopwait_mode; // pcsx2/R5900.cpp (310 in the app, "Uniones sin la espera del IOP")
extern u8 g_forja_join_iopwait_on;
// 174 in the app, "Animación a medias" ([Forja] AnimMediasDir/AnimMediasFuncion/AnimMediasVacia). God of War II's map (the 171-173,
// herramientas/mapa_ee.py): the EE's busiest code in the Colossus is decoding animations (0x112380, ~13 %: each bone channel's keys for
// the current time). It is a virtual function: the scene's update walks its tree of objects and calls each one's slot 132; for the
// animation controllers that slot (the word at 0x2f57dc of their class's table) is 0x112380, and no code calls it any other way. At
// every vsync this puts that word to the game's own empty function (0x27b310, used by 79 entries of its tables) or back, by turns:
// the controllers decode one vsync out of two (their pose stays the last one in between). Only data changes: the recompiled code
// reads the word at each call. The word is only touched while it holds one of the two (anything else: not this program, left alone),
// and goes back to the function before every state save, so a saved state never keeps the animation off.
extern std::atomic<int> g_forja_vif_nocopy_mode; // pcsx2/MTVU.cpp (175 in the app, "VIF sin copia")
extern std::atomic<bool> g_forja_vif_nocopy_check_only;
extern std::atomic<u64> g_forja_vif_nocopy_checked, g_forja_vif_nocopy_wrong, g_forja_vif_nocopy_ptr, g_forja_vif_nocopy_late;
extern std::atomic<u64> g_forja_vif_nocopy_bytes_ram, g_forja_vif_nocopy_bytes_copied; // pcsx2/Vif_Unpack.cpp (176 in the app)
extern std::atomic<u16> g_forja_vif_page_good[];
extern std::atomic<u8> g_forja_vif_page_dynamic[];
extern u32 g_forja_vif_nocopy_first_wrong[2];
extern std::atomic<u32> g_forja_pal_detail; // pcsx2/GS/GSState.cpp (178 in the app, "Detalle de los cortes")
extern u64 g_forja_ab_joinable, g_forja_ab_runs, g_forja_pal_draws; // pcsx2/GS/GSState.cpp (180 in the app, "A/B en un dibujo")
extern u64 g_forja_ab_joinable_sc, g_forja_ab_broken, g_forja_ab_block[12], g_forja_ab_len[6], g_forja_draws_total; // the same (181)
static bool s_gs_cut_detail = false;
static bool s_anim_half_on = false;
static u32 s_anim_half_addr = 0, s_anim_half_fn = 0, s_anim_half_empty = 0;
static unsigned s_anim_half_n = 0;
static u64 s_anim_half_swaps = 0, s_anim_half_foreign = 0, s_anim_half_skipped = 0;

static void ForjaAnimHalfVsync()
{
	if (!s_anim_half_on)
		return;
	const u32 now = memRead32(s_anim_half_addr);
	if (now != s_anim_half_fn && now != s_anim_half_empty)
	{
		s_anim_half_foreign++;
		return;
	}
	const bool skip = (++s_anim_half_n & 1) != 0;
	const u32 want = skip ? s_anim_half_empty : s_anim_half_fn;
	if (now != want)
	{
		memWrite32(s_anim_half_addr, want);
		s_anim_half_swaps++;
	}
	s_anim_half_skipped += skip ? 1u : 0u;
}

// 404 in the app: "60 FPS donde quepa" ([Forja] CuadroLibre). Bully waits at the end of each frame until its own count of vsyncs reaches 2
// (30 FPS at most) and moves by the time that passed, so with the wait at one vsync it draws up to 60 at the same speed (the community's
// 60 FPS patch does that in its code). On the console (2026-12-22, the PS2 CPU at 130 %): at the school's gate 60.0 FPS at 100 % instead of
// 30, but in its heavy places the frames don't fit in one vsync, the PS2 CPU never rests any more and the speed goes from 99 to 91-93 % for
// the same frames. So here the wait is shortened only while there is room, and through the game's data, not its code: at a vsync with the
// count at 0 (its frame began since the last one) one more is added, and the game's own interrupt makes it 2. Nothing to put back: the game
// sets the count to 0 at each frame.
// Room: the mean of the EE's work in each vsync (without the limiter's sleep) in the last 2 s, under `limit`. Out, when the EE doesn't
// keep up (mean over 1) or draws under 40 frames a second; each try that fails lowers `limit` and waits longer for the next.
// 434 in the app: where "PS2 CPU where it can" may pass 130 % ([Forja] EEPorcientoSiPuede), that one keeps the speed, and the shorter wait
// stays in the heavy places too: with it a frame that takes 27 ms of the PS4 doesn't wait for the 33 (Bully on the console, 2026-12-23, its
// heavy slots 2, 3 and 4: 37.8, 36.5 and 32.9 FPS at 100 % instead of 30, 30 and 27). Out only when the speed is lost with the PS2 CPU
// already down at 130 % or less.
// 435 in the app: and RenderWare's own limit (GTA San Andreas): its vsync interrupt counts vsyncs since the last flip in a byte and doesn't
// look for a finished frame until the count reaches its limit, 2. The count goes to 1 at each flip, so here one more is added right then; the
// game has the same thing in its own menu ("frame limiter"). CuadroLibreDir is where that interrupt compares the two.
static bool s_ee_50_any = false; // 403 in the app, EEPorcientoSiPuede: at any refresh rate
static int s_ee_can_now = 100; // 406 in the app: the PS2 CPU's percent, from UpdateEERateCan
static int s_ee_50_state = -1; // 394 in the app, EEPorcientoA50Hz: -1 not asked for, 0 waiting for 50 Hz, 1 on, 2 resting (395)

// 512 in the app: [Forja] EESiHaceFalta (UpdateEERateNeeded). `top` is what a game without that line in its profile got for this session: from
// then on it goes as if its profile had EEPorcientoSiPuede = top (and EEPorcientoDeGolpe = 1 with `whole`).
struct EENeeded
{
	int top = 0;
	bool whole = false, refused = false;
	int phase = 0; // 1: trying it
	bool cut = false; // 522 in the app: the settings were read again in the middle of a try: it ends at the next look
	bool by_frames = false, drop = false; // 522: given by "60 FPS donde quepa", and that row is off now: back to 100 %
	int score = 0, tries = 0, percent = 0;
	double wait_until = 0.0, began = 0.0, before = 0.0, sum_fps = 0.0, sum_speed = 0.0;
	unsigned n = 0, looks = 0;
	double fps[5] = {};
};
static EENeeded s_ee_needed;
static int ForjaSkipOverFloor(); // below, with the cycle skip on the fly
static u64 ForjaGameFrames();

static bool EENeededMay()
{
	const auto global = ForjaGameProfile::Origin::Global;
	return s_global_ee_rate == 0 && s_profile.ee_needed > 0 && s_profile.safe_mode < 1 && !s_ps1_game && s_profile.crc != 0 && !s_profile.player_ee_rate &&
		s_profile.ee_percent_can_origin == global && s_profile.ee_percent_50_origin == global && s_profile.ee_percent_origin == global &&
		s_profile.ee_can_whole_origin == global;
}
struct ForjaFreeFrame
{
	int mode = 0;
	u32 count_addr = 0, code_addr = 0;
	bool on = false;
	unsigned n = 0, began = 0, warm = 0;
	double work = 0.0, limit = 0.66, tried_at_use = 0.0;
	unsigned held = 0, rest = 0, next_rest = 600, slow = 0;
	u64 shortened = 0, tries = 0, failed = 0, foreign = 0, vsyncs_on = 0, vsyncs = 0;
	double last_use = 0.0, last_fps = 0.0;
	unsigned seen = 0, looks = 0; // 436
	unsigned foreign_run = 0; // 439
	// 578 in the app: the limit of Battlefield 2: Modern Combat. The count and the last frame's are in an object: count_addr has its address, and
	// the game waits until the count reaches the last one plus 2. `lag`: the vsyncs of the PS4 that the EE's thread owes.
	bool object = false;
	double lag = 0.0;
	u64 kept = 0; // frames that kept their two vsyncs, to pay what was owed
	double most_lag = 0.0; // the frame ends at the next vsync with less than this owed; 0, MostLag's own; the lab's vm-60fps-deuda (hundredths) tries others
	// 734 in the app: 0.25 left a third of a vsync unused at each long frame on a console at 1.6 GHz (Battlefield 2's heavy place, 2027-01-02, without
	// Boost: 37.6 to 48.2 frames a second by the start, six runs, and 45.4 to 48.3 with 0.45, four, both at 100 % speed). With Boost it goes at 60 already: as it was.
	double MostLag() const
	{
		return most_lag > 0.0 ? most_lag : s_console_fast_cpu ? 0.25 : 0.45;
	}
	unsigned few = 0; // windows in a row with too few frames to be worth it
};
static ForjaFreeFrame s_free_frame;
// 725 in the app, only a meter: without Boost Battlefield 2 goes at 47 frames a second in some starts and at 38-41 in others, with the same work of the
// VU1 and the GPU for each frame and the same speed of the EE (2027-01-01). What changes is how many frames keep their two vsyncs. It may be that the
// game steps by the time passed and works more in the frame after a long one, which doesn't fit either: not shown yet. So: the EE's use by what the
// vsync was (the first of a frame after one of 1, after a longer one, and the ones a frame goes on in), and what was owed by the frames that kept two.
// Since the last line of the log.
struct ForjaFreeFrameMeter
{
	double use[3] = {}, kept_lag = 0.0;
	unsigned n[3] = {}, kept[3] = {}, kept_after[2] = {}; // kept: owing under 0.5, under 1 and more; kept_after: by the frame before, as use
	unsigned length = 0; // the vsyncs of the frame that is going on
	char map[440] = {}; // the automatic test's: a letter a vsync, a-z by 0.08 of use; capital, a frame began in it; '+' after it, it kept its two
	unsigned map_n = 0;
};
static ForjaFreeFrameMeter s_free_meter;

// 436 in the app: a game without the two addresses in its profile. The same code is in other games and other regions' discs: RenderWare's
// vsync interrupt and Bully's wait, each known by the fingerprint of its few instructions with the addresses left out (ForjaFunciones.h), as
// the functions done by hand. Looked for in the game's code a few times once it draws, 15 s and more after the boot; only a count
// that is at 2 vsyncs now is taken. Found, the row "60 FPS donde quepa" shows in the menu for that game.
// 439 in the app: and where the profile's addresses hold other code for 20 s (another edition of the disc with the same serial); up to 12 looks,
// the first four 15 s apart, the others a minute.
static u32 s_free_frame_found[3] = {}; // the disc's CRC, the count and the code: the profile is read again when the player changes a row
static constexpr u64 FREE_FRAME_FLIP = 0x9149f7efa18f1d72ull, FREE_FRAME_FLIP_TEST = 0x0e73a64d2789c0caull, FREE_FRAME_WAIT = 0xdcc3fab620e0669dull;
// 543 in the app: Criterion's Black has RenderWare's limit too, but it counts its time in frames (1/25 or 1/30 of a second each, from the function that
// this fingerprint knows): with the limit loose it drew up to 42 a second on the console and went that much faster. Never offered there.
static constexpr u64 FREE_FRAME_FIXED_STEP = 0x71bcf5f46c80aacdull;
// 578 in the app: Battlefield 2: Modern Combat's wait (its loop from the second word, and the function it calls for the count). Its clocks are of
// time, not of frames: in the bench, 10 s of a battle with the limit loose gave twice the frames and the same 64 clocks (2026-12-29).
static constexpr u64 FREE_FRAME_OBJECT_WAIT = 0x88d41bd94b091aadull;
static bool ForjaFreeFrameObjectWait(const u32* ram, u32 code)
{
	if (code < 0x00100008u || code >= 0x00900000u || (code & 3) != 0)
		return false;
	const u32* const w = ram + code / 4 - 2; // code: the load of the last frame's count
	const u32 to = (w[0] & 0x03ffffffu) << 2;
	if ((w[0] >> 26) != 3 || to < 0x00100000u || to >= 0x00900000u)
		return false;
	const u32 look[7] = {w[1], w[2] & 0xffff0000u, w[3], w[4], w[5], ram[to / 4], ram[to / 4 + 1] & 0xffff0000u};
	return ForjaFunciones::Huella(look, 7) == FREE_FRAME_OBJECT_WAIT;
}

static bool ForjaFreeFrameFixedStep(const u32* ram)
{
	for (u32 i = 0x00100000u / 4; i < 0x00900000u / 4; i++)
	{
		if (ram[i] == 0x240303e8u && ForjaFunciones::Huella(ram + i, 7) == FREE_FRAME_FIXED_STEP)
			return true;
	}
	return false;
}

static bool ForjaFreeFrameFind(ForjaFreeFrame& f)
{
	const u32 gp = cpuRegs.GPR.n.gp.UL[0];
	if (!eeMem || (gp & 3) != 0 || gp < 0x00100000u || gp >= 0x02000000u)
		return false;
	const u32* const ram = reinterpret_cast<const u32*>(eeMem->Main);
	const auto from_gp = [gp](u32 op) { return gp + static_cast<u32>(static_cast<s32>(static_cast<s16>(op & 0xffff))); };
	for (u32 i = 0x00100000u / 4; i < 0x00900000u / 4; i++)
	{
		const u32* const w = ram + i;
		if (w[0] == 0x24630002u && ForjaFreeFrameObjectWait(ram, (i - 1) * 4)) // 578 in the app
		{
			// The object is what the only call gives to the function: lui, jal, and the load in its delay slot.
			u32 start = i;
			while (start > i - 64 && (ram[start] & 0xffff8000u) != 0x27bd8000u)
				start--;
			const u32 call = 0x0c000000u | start;
			for (u32 j = 0x00100000u / 4 + 1; j < 0x00900000u / 4; j++)
			{
				if (ram[j] != call || (ram[j - 1] & 0xffe00000u) != 0x3c000000u || (ram[j + 1] & 0xfc1f0000u) != 0x8c040000u ||
					((ram[j + 1] >> 21) & 31) != ((ram[j - 1] >> 16) & 31))
					continue;
				const u32 where = (ram[j - 1] << 16) + static_cast<u32>(static_cast<s32>(static_cast<s16>(ram[j + 1] & 0xffff)));
				if (where >= 0x02000000u || (where & 3) != 0)
					continue;
				f.count_addr = where;
				f.code_addr = (i - 1) * 4;
				return true;
			}
			continue;
		}
		if (((w[0] >> 21) & 31) != 28) // both begin with a load from the game's own data (through gp)
			continue;
		const u32 flip[3] = {w[0] & 0xffff0000u, w[1] & 0xffff0000u, w[2]};
		if (ForjaFunciones::Huella(flip, 3) == FREE_FRAME_FLIP)
		{
			const u32 count = from_gp(w[0]), limit = from_gp(w[1]);
			if (count >= 0x02000000u || limit >= 0x02000000u || memRead8(limit) != 2 || memRead8(count) == 0 || memRead8(count) > 8)
				continue;
			if (ForjaFreeFrameFixedStep(ram))
			{
				f.looks = 12;
				ProbeLog("60 FPS where they fit (543): the limit is at %08x, but this game counts its time in frames: not offered\n", (i + 2) * 4);
				return false;
			}
			f.count_addr = count;
			f.code_addr = (i + 2) * 4;
			return true;
		}
		const u32 wait[8] = {w[0] & 0xffff0000u, w[1], w[2], w[3], w[4], w[5], w[6], w[7] & 0xffff0000u};
		if (ForjaFunciones::Huella(wait, 8) == FREE_FRAME_WAIT && ((w[0] ^ w[7]) & 0xffffu) == 0)
		{
			const u32 count = from_gp(w[0]);
			if (count >= 0x02000000u || (count & 3) != 0 || memRead32(count) > 8)
				continue;
			f.count_addr = count;
			f.code_addr = (i + 1) * 4;
			return true;
		}
	}
	return false;
}

// 1 GTA San Andreas, 2 Bully, 3 Battlefield 2: Modern Combat (578, by its own code), 0 another game: by the addresses of the discs measured, or by the file's name (the PS4 build has no title from the
// GameDB before the boot, and every edition the GameDB knows of those two has a profile).
static int ForjaFreeFrameKnown(u32 count, u32 code)
{
	if (count == 0x0066c971u && code == 0x0034d750u)
		return 1;
	if (count == 0x005e4f74u && code == 0x001f3ac8u)
		return 2;
	if ((count == 0x006448a0u && code == 0x0022dd78u) || (eeMem && ForjaFreeFrameObjectWait(reinterpret_cast<const u32*>(eeMem->Main), code)))
		return 3;
	std::string title(Path::GetFileTitle(s_selected_game));
	std::transform(title.begin(), title.end(), title.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
	const auto has = [&title](const char* text) { return title.find(text) != std::string::npos; };
	return has("san andreas") ? 1 : has("canis canem") || (has("bully") && !has("ant bully")) ? 2 : 0;
}

// 512 in the app: found by itself, on by itself, only where it was measured: GTA San Andreas and Bully, in any edition or mod without a profile,
// by its name or by the very addresses of the discs measured. In another game with the same limit it is the row of the menu: some count their
// time in frames and would run at double speed, which can't be seen from here.
static bool ForjaFreeFrameOwn(u32 count, u32 code)
{
	if (s_profile.free_frame_origin != ForjaGameProfile::Origin::Global || s_profile.safe_mode >= 1 ||
		ForjaGameProfile::GuardListHas(s_profile.guard_off, "CuadroLibre"))
		return false;
	return ForjaFreeFrameKnown(count, code) != 0;
}

// How far the PS2's CPU may go in a game without a profile that has it: as in the profiles of those two; in another, what UpdateEERateNeeded gives.
static int ForjaFreeFrameTop(u32 count, u32 code)
{
	const int known = ForjaFreeFrameKnown(count, code);
	return known == 2 ? 300 : known == 1 ? 140 : known == 3 ? 130 : 200; // 588: 3 fits by a hair (96 % of a refresh in its heavy places): 46.8 -> 47.3
}

// 527 in the app: [Forja] RecogerGuiones (pcsx2/ForjaGuiones.h). On the EE's thread, at each vsync.
static int s_scripts_gc = 0; // 1 on; 2 only measures what the heap has left (the lab)
static ForjaGuiones::State s_scripts;
static u32 s_scripts_loads = 0;
extern std::atomic<u32> g_forja_state_loads; // PlatformVM.cpp
static void ForjaScriptsVsync()
{
	static unsigned wait = 0, looks = 0;
	static u32 crc = 0;
	if (s_scripts_gc == 0 || !eeMem)
		return;
	const u32 now_crc = VMManager::GetDiscCRC(), loads = g_forja_state_loads.load(std::memory_order_relaxed);
	if (now_crc != crc || loads != s_scripts_loads) // another memory: what was asked of the one before is not in it
	{
		wait = loads != s_scripts_loads ? 60 : 0; // a state: right now
		looks = 0;
		crc = now_crc;
		s_scripts_loads = loads;
		s_scripts = {};
	}
	if (s_scripts.lua == 0)
	{
		// Four looks a second apart (a state), then every 5 s, then every 30.
		if (++wait < (looks < 4 ? 60u : looks < 40 ? 300u : 1800u))
			return;
		wait = 0;
		looks++;
		if (ForjaGuiones::Find(s_scripts))
		{
			ProbeLog("Scripts' garbage (527): state %08x, global %08x, heap %08x with %u KB left of %u, scripts %u KB, collector at %u KB\n",
				s_scripts.lua, s_scripts.global, s_scripts.heap, (memRead32(s_scripts.heap + 68) - memRead32(s_scripts.heap + 64)) >> 10,
				memRead32(s_scripts.heap + 68) >> 10, memRead32(s_scripts.global + 36) >> 10, memRead32(s_scripts.global + 32) >> 10);
			looks = 0;
		}
		return;
	}
	const u32 before = s_scripts.collections;
	if (!ForjaGuiones::Vsync(s_scripts, s_scripts_gc == 2))
	{
		ProbeLog("Scripts' garbage (527): the scripts' state is gone (%u collections, %llu KB, least left %u KB)\n", s_scripts.collections,
			static_cast<unsigned long long>(s_scripts.collected >> 10), s_scripts.least_left >> 10);
		s_scripts = {};
		return;
	}
	if (s_scripts.collections != before && (s_scripts.collections <= 8 || s_scripts.collections % 16 == 0))
		ProbeLog("Scripts' garbage (527): collection %u, %u KB, %u vsyncs after asking; %u KB left now; the game's threshold was %u KB\n",
			s_scripts.collections, (s_scripts.asked_blocks - std::min(s_scripts.asked_blocks, s_scripts.live)) >> 10, s_scripts.asked_vsyncs,
			(memRead32(s_scripts.heap + 68) - memRead32(s_scripts.heap + 64)) >> 10, s_scripts.saved >> 10);
}

// 578 in the app: that limit, frame by frame. A frame that began since the last vsync may end at the next one if the EE's thread owes nothing to
// the clock; when it does (the GS's threads or the VU1's are full and it waited for them) that frame keeps its two vsyncs, as the game made it, and
// the debt is paid there. So the frames are the ones that fit, and the speed stays. Out for a while only if the speed is lost all the same.
// And only where they are worth it: with the GS's thread at 87 % at 30 frames it gave 33 uneven ones and left that thread at 98 % (2026-12-29). So it
// goes in where the fullest thread has room for 42 a second, and out after 6 s under 38: the heavy places keep their 30 even ones.
static constexpr double FREE_FRAME_OBJECT_ROOM = 0.70, FREE_FRAME_OBJECT_LEAST = 0.63; // frames a vsync
static void ForjaFreeFrameObjectVsync(ForjaFreeFrame& f, u32 code, double use)
{
	const u32* const ram = reinterpret_cast<const u32*>(eeMem->Main);
	const u32 object = memRead32(f.count_addr), of_count = ram[(ram[f.code_addr / 4 - 2] & 0x03ffffffu) + 1] & 0xffffu, of_last = code & 0xffffu;
	f.foreign_run = 0;
	if (object < 0x00100000u || object >= 0x01ff0000u || (object & 3) != 0 || of_count >= 0x8000u || of_last >= 0x8000u || ((of_count | of_last) & 3) != 0)
	{
		f.foreign++;
		return;
	}
	const u32 count = memRead32(object + of_count), last = memRead32(object + of_last);
	const bool begun = count == last;
	f.vsyncs++;
	f.n++;
	f.work += use;
	f.began += begun ? 1u : 0u;
	f.vsyncs_on += f.on ? 1u : 0u;
	f.lag = std::clamp(f.lag + use - 1.0, 0.0, 4.0);
	ForjaFreeFrameMeter& m = s_free_meter;
	const unsigned what = !begun ? 2 : m.length > 1 ? 1 : 0;
	m.length = begun ? 1 : m.length + 1;
	if (f.on)
	{
		m.use[what] += use;
		m.n[what]++;
		if (m.map_n < sizeof(m.map) - 3)
			m.map[m.map_n++] = static_cast<char>((begun ? 'A' : 'a') + std::clamp(static_cast<int>(use / 0.08), 0, 25));
	}
	if ((f.on || f.mode == 2) && begun && last != 0)
	{
		if (f.lag < f.MostLag() || f.mode == 2)
		{
			memWrite32(object + of_last, last - 1);
			f.shortened++;
		}
		else
		{
			f.kept++;
			m.kept[f.lag < 0.5 ? 0 : f.lag < 1.0 ? 1 : 2]++;
			m.kept_after[what & 1]++;
			m.kept_lag += f.lag;
			if (f.on && m.map_n < sizeof(m.map) - 3)
				m.map[m.map_n++] = '+';
		}
	}
	if (f.warm > 0)
	{
		f.warm--;
		f.n = f.began = 0;
		f.work = 0.0;
		return;
	}
	f.rest -= f.rest > 0 ? 1u : 0u;
	if (f.n < 90)
		return;
	const double frames = static_cast<double>(f.began) / f.n;
	f.last_use = f.work / f.n;
	f.last_fps = frames * 59.94;
	f.n = f.began = 0;
	f.work = 0.0;
	if (f.mode == 2)
		return;
	if (!f.on)
	{
		const double fullest = std::max({static_cast<double>(PerformanceMetrics::GetVUThreadUsage()), static_cast<double>(PerformanceMetrics::GetGSThreadUsage()), 20.0}) / 100.0;
		if (f.rest == 0 && frames > 0.2 && PerformanceMetrics::GetSpeed() > 96.0 && frames / fullest >= FREE_FRAME_OBJECT_ROOM)
		{
			f.on = true;
			f.held = f.slow = f.few = 0;
			f.lag = 0.0;
			f.tries++;
		}
		return;
	}
	f.held += 90;
	f.slow = PerformanceMetrics::GetSpeed() < 95.0 ? f.slow + 1 : 0;
	f.few = frames < FREE_FRAME_OBJECT_LEAST ? f.few + 1 : 0;
	if (f.few >= 4) // the scene grew: not a failure, only no room now
	{
		f.on = false;
		f.slow = f.few = 0;
		f.rest = 300;
	}
	else if (f.slow >= 4)
	{
		f.on = false;
		f.slow = 0;
		f.failed++;
		f.rest = f.next_rest;
		f.next_rest = std::min(f.next_rest * 2, 7200u);
	}
	else if (f.held >= 1800)
		f.next_rest = 600;
}

static void ForjaFreeFrameVsync(double use)
{
	ForjaFreeFrame& f = s_free_frame;
	if (f.count_addr == 0) // 436 in the app
	{
		if (f.looks >= 12 || use > 10.0 || ++f.seen < (f.looks < 4 ? 900u : 3600u))
			return;
		f.seen = 0;
		f.looks++;
		if (!ForjaFreeFrameFind(f))
			return;
		s_free_frame_found[0] = VMManager::GetDiscCRC();
		s_free_frame_found[1] = f.count_addr;
		s_free_frame_found[2] = f.code_addr;
		PS4GameMenu::g_free_frame_offered.store(s_profile.safe_mode < 1 && !s_fg_cap, std::memory_order_relaxed);
		if (!s_fg_cap && ForjaFreeFrameOwn(f.count_addr, f.code_addr)) // 512 in the app; 540: not with "30 fijos"
			f.mode = 1;
		// And turned on by hand too, as in ApplyGameProfile. The game's own rate, not the one a movie or the CPU automático has there now
		// (UpdateEERate50 waits for them): the first looks fall on the logos.
		const int own = s_cpu_auto_steps > 0 ? s_cpu_auto_base : s_video_active ? s_video_saved_rate : static_cast<int>(EmuConfig.Speedhacks.EECycleRate);
		if (ForjaFreeFrameKnown(f.count_addr, f.code_addr) == 3) // 578 in the app
			;
		else if (f.mode == 1 && EENeededMay() && s_ee_needed.top == 0 && s_ee_needed.phase == 0 && own == 0)
		{
			s_ee_needed.top = s_profile.ee_percent_can = ForjaFreeFrameTop(f.count_addr, f.code_addr);
			s_ee_needed.by_frames = true;
			s_ee_50_any = true;
			s_ee_50_state = 0;
			s_ee_can_now = 100;
		}
		else if (f.mode == 1 && EENeededMay() && s_ee_needed.top > 0 && !s_ee_needed.whole && ForjaFreeFrameKnown(f.count_addr, f.code_addr))
			s_ee_needed.top = s_profile.ee_percent_can = ForjaFreeFrameTop(f.count_addr, f.code_addr); // 522: its own instead of the general one
		ProbeLog("60 FPS where they fit (436): this game's limit found, count %08x, code %08x: %s\n", f.count_addr, f.code_addr,
			f.mode == 0 ? "off" : "on");
	}
	if (f.mode == 0)
		return;
	if (use > 10.0) // a pause, a load, the menu
	{
		f.n = f.began = 0;
		f.work = 0.0;
		// 1.15: under a second and a half it is a lone hitch, as an effect made for the first time (half a second on the console): it stays as it
		// was. Before, each one left the game at its half for 5 s (Battlefield 2 looking at the sky, 2026-12-29).
		if (f.on && use < 90.0)
		{
			f.lag = 0.0;
			return;
		}
		f.warm = 180;
		f.on = false;
		return;
	}
	const u32 code = memRead32(f.code_addr);
	f.object = (code >> 16) == 0x8e03u && ForjaFreeFrameObjectWait(reinterpret_cast<const u32*>(eeMem->Main), f.code_addr); // 578 in the app
	if (f.object)
	{
		ForjaFreeFrameObjectVsync(f, code, use);
		return;
	}
	const bool flips = ForjaFunciones::Huella(&code, 1) == FREE_FRAME_FLIP_TEST; // 435 in the app: where RenderWare's vsync interrupt compares the two
	if (!flips && (code & 0xfc00ffffu) != 0x28000002u) // a comparison with 2: this game's wait and no other
	{
		f.foreign++;
		if (++f.foreign_run >= 1200) // 439 in the app: not this disc's addresses
		{
			ProbeLog("60 FPS where they fit (439): the code at %08x is not the game's limit; looking for it\n", f.code_addr);
			f.foreign_run = f.seen = f.looks = 0;
			f.count_addr = f.code_addr = 0;
			f.on = false;
			s_free_frame_found[1] = 0;
			PS4GameMenu::g_free_frame_offered.store(false, std::memory_order_relaxed);
		}
		return;
	}
	f.foreign_run = 0;
	const u32 count = flips ? memRead8(f.count_addr) : memRead32(f.count_addr);
	const bool begun = count == (flips ? 1u : 0u);
	f.vsyncs++;
	f.n++;
	f.work += use;
	f.began += begun ? 1u : 0u;
	if ((f.on || f.mode == 2) && begun)
	{
		if (flips)
			memWrite8(f.count_addr, 2);
		else
			memWrite32(f.count_addr, 1);
		f.shortened++;
	}
	f.vsyncs_on += f.on ? 1u : 0u;
	if (f.warm > 0)
	{
		f.warm--;
		f.n = f.began = 0;
		f.work = 0.0;
		return;
	}
	f.rest -= f.rest > 0 ? 1u : 0u;
	if (f.n < (f.on ? 90u : 120u))
		return;
	const double mean = f.work / f.n, frames = static_cast<double>(f.began) / f.n; // frames begun a vsync
	f.last_use = mean;
	f.last_fps = frames * 59.94;
	f.n = f.began = 0;
	f.work = 0.0;
	if (f.mode == 2)
		return;
	if (s_ee_50_any && s_profile.ee_percent_can > 130) // 434 in the app
	{
		if (f.on)
		{
			f.held += 90;
			f.slow = mean > 1.0 && PerformanceMetrics::GetSpeed() < 95.0 &&
					 (s_ee_can_now <= 130 || EmuConfig.Speedhacks.EECycleRate != 1) ? f.slow + 1 : 0; // 440: or the CPU automático took it down
			if (f.slow >= 4)
			{
				f.on = false;
				f.slow = 0;
				f.failed++;
				f.rest = f.next_rest;
				f.next_rest = std::min(f.next_rest * 2, 7200u);
			}
			else if (f.held >= 1800)
				f.next_rest = 600;
		}
		else if (f.rest == 0 && frames > 0.2 && mean < 1.0)
		{
			f.on = true;
			f.held = f.slow = 0;
			f.tries++;
		}
		return;
	}
	if (f.on)
	{
		f.held += 90;
		if (mean > 1.03 || frames < 0.67) // 406: 1.03; at the school's gate it takes the whole vsync and keeps its 60
		{
			f.on = false;
			f.failed++;
			f.limit = f.held < 900 ? std::max(0.40, f.tried_at_use - 0.03) : f.limit;
			f.rest = f.next_rest;
			f.next_rest = std::min(f.next_rest * 2, 7200u);
		}
		else if (f.held >= 1800) // 30 s well: the next stop is short again
		{
			f.next_rest = 600;
			f.limit = std::max(f.limit, std::min(0.72, f.tried_at_use + 0.02));
		}
	}
	else if (f.rest == 0 && mean < f.limit && frames > 0.45) // at its 30 a second with room
	{
		f.on = true;
		f.held = 0;
		f.tried_at_use = mean;
		f.tries++;
	}
}

// Before a state save (the VM paused): the table's word back to the function.
static void ForjaAnimHalfRestore()
{
	if (s_anim_half_on && memRead32(s_anim_half_addr) == s_anim_half_empty)
		memWrite32(s_anim_half_addr, s_anim_half_fn);
}
static bool s_vu1_ring_alternate = false; // 169 in the app: VU1ColaAlterna (the 5 s meter turns the lap)
static bool s_vu1_ring_logged = false;
extern std::atomic<bool> g_forja_fg_margin; // pcsx2/GS/Renderers/Vulkan/GSDeviceVK.cpp (compilation 136)
extern std::atomic<unsigned> g_forja_vsync_load;
extern std::atomic<int> g_forja_deinterlace_factory; // compilation 137: pcsx2/VMManager.cpp, the game's factory deinterlace mode
extern std::atomic<bool> g_forja_deinterlace_auto;   // and whether the player's Auto was turned into it
static bool s_fg_margin = false; // compilation 136: [Forja] FGConMargen for this game
extern std::atomic<bool> g_forja_disc_no_wait; // pcsx2/CDVD/CDVD.cpp
extern std::atomic<u32> g_forja_disc_deferrals;
extern std::atomic<u64> g_forja_disc_wait_us; // ps4/core/GSRendererPS4.cpp
#if defined(PCSX2_PS4_VM_BOOT_JIT)
extern std::atomic<bool> g_forja_cpu_seamless;
extern bool g_forja_cpu_seamless_active;
#endif
// The video mode and the CPU automático change the rate here, not through the settings: with "CPU sin tirones" on, the EE blocks'
// cycle adds are rewritten in place (x86/ix86-32/iR5900.cpp; weak: the builds without it reset as before); otherwise, or when it
// cannot (rates over 130 %, too many adds), the EE recompiler starts over as before.
extern bool ForjaEERecRepatchCycleRate(int old_rate, int new_rate) __attribute__((weak));
static void ForjaEERateChanged(int old_rate)
{
	const int new_rate = EmuConfig.Speedhacks.EECycleRate;
	if (old_rate != new_rate && ForjaEERecRepatchCycleRate && ForjaEERecRepatchCycleRate(old_rate, new_rate))
		return;
	Cpu->Reset();
}
static bool s_skip_auto_can_help = false, s_skip_auto_at_factory = true;
static unsigned s_cpu_auto_good_checks = 0;
static double s_cpu_auto_probe_at = -1000.0, s_cpu_auto_no_probe_until = 0.0, s_cpu_auto_probe_wait = 60.0;
// Compilation 130: "CPU al vuelo", the CPU automático's fast mode while "CPU sin tirones" is in the EE blocks (a change costs ~0.5 ms
// instead of a recompile). Its guard against going up and down: when a step up has to come down within 3 s, no step up for a while
// (5 s, doubled up to 20 s; back to 5 after 30 s without one).
// Compilation 125: when the CPU last came down (no step up for 60 s after it).
static double s_cpu_auto_last_down = -1000.0;
// Forja SX2 (compilation 47): "Saltar cuadros" (UpdateGsSkip). mode: 0 off, 1 auto, 2 always; the GS reads the atomic.
extern std::atomic<bool> g_forja_gs_skip_active;     // ps4/core/GSRendererPS4.cpp
extern std::atomic<bool> g_forja_gs_skip_director;   // compilation 140: the director's gate (GSRendererPS4.cpp)
extern std::atomic<unsigned> g_forja_gs_skipped_frames;
extern std::atomic<unsigned> g_forja_gs_skip_stats[6]; // compilation 62: GSRendererPS4.cpp, VSync and ForjaGsSkipNote
extern std::atomic<bool> g_forja_gs_skip_paused;      // Forja 1.06: its guard has it paused (ForjaSkipGuard.h)
extern std::atomic<unsigned> g_forja_gs_skip_every;    // compilation 63: one frame in N left out
extern std::atomic<bool> g_forja_gs_skip_guard;       // compilation 82: the guard on (always since 86)
extern std::atomic<bool> g_forja_gs_skip_quick;       // compilation 86: "1 de 2 rápido" (SaltarCuadros 3), short pauses
extern std::atomic<bool> g_forja_gs_skip_two;         // compilation 88: "2 de 3" (SaltarCuadros 4)
extern std::atomic<bool> g_forja_gs_skip_hide_shown;  // compilation 146: [Forja] SaltarCuadrosOcultaPantalla (GSRendererPS4.cpp)
extern std::atomic<bool> g_forja_gs_skip_lag;         // compilation 90: "Al vuelo" (SaltarCuadros 5)
extern std::atomic<unsigned> g_forja_gs_skip_lag_percent; // compilation 105: at most this share of the frames (UpdateGsSkip)
// Compilation 82: the Guitar Hero games' crowd, drawn in software once every N of its passes (GSHwHack.cpp, GSC_GuitarHero;
// [Forja] PublicoCada). Without a value, one in two: every one is PCSX2's, and cost Guitar Hero III ~36 ms a frame.
extern std::atomic<u32> g_forja_crowd_every;
// Compilation 116: "Grabar dibujos en otro hilo" (No tocar; [Forja] GrabarEnOtroHilo): the draws' Vulkan calls on their own
// thread. The GS thread takes it at its next command buffer (GS/Renderers/Vulkan/ForjaVkRecorder.h, FrameBoundary).
extern std::atomic<bool> g_forja_draw_thread_wanted;
static bool s_draw_thread = false;
// 322 in the app (test version): "Dibujo repetido" ([Forja] GSDibujoRepetido) as ApplyGameProfile left it, 0-3 (the row shows it).
static int s_gs_rep = 0;
// Compilation 117: "Dibujo por software con traductor" (No tocar; [Forja] TraductorSoftware): the software draws with the
// generated code (the JIT) instead of the C version (GS/Renderers/SW/GSDrawScanline.cpp, read at each draw's setup).
extern std::atomic<bool> g_forja_sw_jit;
static bool s_sw_jit = false;
// Compilation 120: "Escrituras rápidas del IOP" (No tocar; [Forja] IopRapido, off until measured): an IOP write into its RAM
// clears translated code only where the IOP has some (pcsx2/IopMem.cpp, x86/iR3000A.cpp ForjaIopMayHaveCode). Bully's EE
// spent 1.9 % in recClearIOP and 1.9 % in iopMemWrite32 (the 119's sampler, 2026-11-04), nearly all of it on RAM with no code.
extern std::atomic<bool> g_forja_iop_fast;
static bool s_iop_fast = false;
// Compilation 88: 16 and 32 too (Joseph, 2026-10-25, Guitar Hero III: "el público sigue siendo el problema").
// Compilation 137: "Al vuelo" ([Forja] PublicoCada = 99) after them: ForjaCrowdVsync, below, picks 1, 2 or 4 at each vsync.
static constexpr unsigned CROWD_AUTO = 99u;
static constexpr unsigned CROWD_EVERY_STEPS[] = {1u, 2u, 4u, 8u, 16u, 32u, CROWD_AUTO};
static constexpr unsigned CROWD_EVERY_DEFAULT = 2u;
static unsigned s_crowd_every = CROWD_EVERY_DEFAULT;
static bool s_crowd_auto = false; // compilation 137: Al vuelo chosen and the game draws its crowd in software
static int s_gs_skip_mode = 0;
// Compilation 63: Auto's steps, one frame in N left out (index 0: every frame drawn), and the one it is on.
static constexpr unsigned GS_SKIP_STEPS[] = {0u, 8u, 6u, 5u, 4u, 3u, 2u};
static unsigned s_gs_skip_step = 0;
// Compilation 64: Auto's samples (every 0.5 s) since its last decision.
static double s_gs_skip_speed_sum = 0.0, s_gs_skip_gs_sum = 0.0, s_gs_skip_others_sum = 0.0;
static unsigned s_gs_skip_samples = 0;
static double s_gs_skip_last_check = 0.0;
static double s_gs_skip_last_change = -100.0;
static double s_gs_skip_last_report = 0.0;
static unsigned s_gs_skip_slow_checks = 0;
static unsigned s_gs_skip_room_checks = 0;
// Compilation 76: Auto checks that it really leaves frames out. A game that draws its picture into a buffer of its own and copies
// it to la pantalla at the end leaves the skip nothing to leave out: Shadow of the Colossus (its costliest draws go to 01c00)
// went up to one in 2 with no frame skipped and no change in speed (2026-10-23), as God of War II had. After three of the 5 s
// reports with Auto on, outside a movie, with nothing left out and no pause of the guard, it draws every frame again and stays
// so for this game (until another game, or the row changed by hand).
static double s_gs_skip_on_since = -1.0; // when Auto left step 0 (-1: at step 0)
static unsigned s_gs_skip_reports_on = 0; // the reports since then, outside movies
static bool s_gs_skip_left_any = false;   // anything left out (or the guard paused) since then
static bool s_gs_skip_useless = false;    // this game leaves the skip nothing to leave out
// Compilation 76: when frame generation last generated a frame (g_orbis_fg_engaged), to tell "on and generating" from "on and
// idle": a 50 fps game on a 59.94 Hz TV has no room for generated frames ("Sí"), and in a pause the game runs without them.
extern bool g_orbis_fg_engaged; // pcsx2/GS/Renderers/Vulkan/GSDeviceVK.cpp, written by the GS thread at each frame
extern std::atomic<float> g_orbis_fg_gpu_ms; // ditto, 474 in the app
static double s_fg_engaged_seen = -100.0;

// Compilation 65: what a movie gets besides its EE rate, the game's own settings back when it ends. Both use other parts of the
// PS4 than the EE's core, the one a movie fills:
// - frame generation, when the game has it on ("Sí" or "Fluida"), in its fluid mode: at the rate that plays a movie in real
//   time its decoder drops some pictures, so the movie's frames are of uneven lengths, which "Sí" waits out (Tales of the
//   Abyss, 2026-10-20: "the game's frames aren't of one length" through most of its movies); the fluid mode fills each
//   refresh the TV would repeat, on the GPU and the GS thread, both nearly idle in a movie (GS 7 %).
// - Saltar cuadros paused: a movie's frames are cheap for the GS, and each one left out is a picture of the movie lost. Auto
//   had kept the step the game was on when the movie began (UpdateGsSkip doesn't run in a movie).
static bool s_fg_fluid_profile = false; // the game's own fluid mode (FrameGen = 2), ApplyGameProfile
static bool s_iop_sleep_allowed = true; // compilation 67: vm-no-iop-sleep
static bool s_movie_settings = false;
// Compilation 122: "IOP dormido en el juego" ([Forja] IopDormido, off until measured): the IOP's sleep of compilation 67 in the game too,
// not only in movies. The IOP spends most of its time in its idle loop waiting for the next event, and each of its turns costs the EE
// thread (~60 ms a second in Bully, the 119's sampler, 2026-11-04). Its wake-ups are the same as in a movie (R3000A.cpp, ForjaIopMaySleep).
static bool s_iop_sleep_game = false;
static void ForjaApplyIopSleep()
{
	g_forja_iop_sleep = (s_movie_settings || s_iop_sleep_game) && s_iop_sleep_allowed;
	g_forja_iop_sleep_poll = s_iop_sleep_game && s_iop_sleep_allowed; // compilation 123: the reading loops, with the row only
}

// 485 in the app: with [Forja] EEPorcientoDeGolpe the generated frames wait too, until it's known if the game reaches a frame in each refresh
// or for 45 s of play, and while it has them. In Shadow of the Colossus at 3x they took the game to 49-71 % of its speed for 3 s, twice, right after a state's load
// (2026-12-23), and each time the count to go up to 60 began again: 43 s to get there.
static bool s_fg_held_movie = false, s_fg_held_for_rate = false, s_fg_rate_known = false;
static void ForjaApplyFgHeld()
{
	g_orbis_fg_held = s_fg_held_movie || (s_fg_held_for_rate && !s_movie_settings);
}

static void ForjaApplyFgFluid()
{
	g_orbis_fg_fluid = s_fg_fluid_profile || (s_movie_settings && g_orbis_fg_wanted && !g_orbis_fg_held);
}

static void ForjaMovieSettings(bool movie)
{
	if (movie == s_movie_settings)
		return;
	s_movie_settings = movie;
	g_forja_movie_smooth.store(movie && s_video_smooth, std::memory_order_relaxed); // 560
	const bool fluid_before = g_orbis_fg_fluid;
	// Forja 1.06: no generated frames in a PAL game's movie while the TV is at 59.94 Hz (the PS4 refuses 50 Hz, VulkanVideoOut.h):
	// its 25 pictures a second are 2.4 refreshes each and the in-between frame came by turns (OrbisFrameGenPacing.h, SetHeld).
	// God of War II's movies played whole, 25 pictures of 25 at full speed, and Joseph still saw them fail (2026-10-21): of the
	// games tested, the only one with PAL movies and frame generation on (Crash Nitro Kart's, PAL without it, and the NTSC
	// ones with it were fine). The game's own setting is back after the movie.
	const double ps2_hz = GetVerticalFrequency();
	const int tv_millihz = PS4Port::g_output_millihz.load(std::memory_order_relaxed);
	s_fg_held_movie = movie && ps2_hz > 49.0 && ps2_hz < 51.0 && (tv_millihz < 49000 || tv_millihz > 51000);
	ForjaApplyFgHeld(); // 485 in the app
	ForjaApplyFgFluid();
	// Compilation 66: in a movie the EE's core is the limit and frame generation runs on the GPU and the GS thread, so its
	// safety net (a pause after 3 s under 95 %) only took the generated frames away: Tales of the Abyss's movies at 91-93 %,
	// 2026-10-20 ("about as with them"), 10 s of the game's own uneven frames each time.
	g_orbis_fg_movie = movie;
	// Compilation 67: the IOP asleep in its idle loop between the events it needs (pcsx2/R3000A.cpp, ForjaIopMaySleep).
	ForjaApplyIopSleep(); // compilation 122: in the game too, with its row
	if (movie)
	{
		g_forja_gs_skip_active.store(false, std::memory_order_relaxed);
	}
	else if (s_gs_skip_mode >= 2) // compilation 82: 3 too, without the guard
	{
		g_forja_gs_skip_active.store(true, std::memory_order_relaxed);
	}
	else if (s_gs_skip_mode == 1)
	{
		// Auto starts over from drawing every frame, as after the game's start.
		s_gs_skip_step = 0;
		s_gs_skip_slow_checks = s_gs_skip_room_checks = 0;
		s_gs_skip_speed_sum = s_gs_skip_gs_sum = s_gs_skip_others_sum = 0.0;
		s_gs_skip_samples = 0;
		g_forja_gs_skip_every.store(2u, std::memory_order_relaxed);
		g_forja_gs_skip_active.store(false, std::memory_order_relaxed);
	}
	ProbeLog("Movie settings: %s (frame generation %s%s; Saltar cuadros %s)\n", movie ? "on" : "off",
		!g_orbis_fg_wanted ? "off" : s_fg_held_movie ? "held, a PAL movie on a 59.94 Hz TV" : g_orbis_fg_held ? "held, a frame in each refresh first" : g_orbis_fg_fluid ? "fluid" : "steady",
		fluid_before != g_orbis_fg_fluid ? ", changed" : "",
		movie ? "paused" : s_gs_skip_mode == 5 ? "on the fly again" : s_gs_skip_mode == 4 ? "two in three again" :
		s_gs_skip_mode >= 2 ? "one in two again" :
		s_gs_skip_mode == 1 ? "auto from every frame" : "off");
}

// Compilation 67: a movie cut short by the menu (a state loaded, the game restarted, its settings reset or recommended): what it
// had changed besides its EE rate goes back too. Until now only s_video_active did, and the movie's settings (frame generation
// fluid, Saltar cuadros paused, the meter, the IOP asleep) stayed on in the game until the next movie ended.
static void ForjaEndMovieSettings()
{
	ForjaVideoMeter(false);
	ForjaMovieSettings(false);
}
// Forja SX2 (compilation 37): the TV at 50 Hz for PAL games (UpdateOutputRate); vm-sin-50hz turns it off.
static bool s_output_50hz_enabled = true;
static double s_output_last_check = 0.0;
static double s_output_pal_since = -1.0;
static bool s_ee_50_kept = false; // 440 in the app: 0 because the profile was read again with the faster rate on
static double s_profile_last_check = 0.0;
static u32 s_game_menu_direction = 0;
static double s_game_menu_next_repeat = 0.0;
static std::atomic<bool> s_return_to_main_menu{false};
static Common::Timer s_run_timer;
static double s_last_log = -5.0;
static double s_last_input = -1.0;
static double s_last_pause_log = -5.0;
static u32 s_last_ee_cycle = 0;
static u64 s_host_poll_calls = 0;
static bool s_log_direct_boot = false; // compilation 67: the log line by line while a game starts (PS4ProbeLogger::SetDirect)
static u64 s_last_host_poll_calls = 0;
static HostPollGate s_host_poll_gate;
static u64 s_host_clock_checks = 0;
static u64 s_last_host_clock_checks = 0;
static bool s_verbose_diag = false;

// Forja SX2: analog sensitivity, as PCSX2's "Analog Sensitivity" (133% by default for DualShock 2 pads).
// A real DS2 stick reaches its end values well before the end of its travel, and on the diagonals too; a
// DS4 passed through 1:1 often stays short of them, so games that pick walk or run from how far the stick
// is pushed (Mega Man X Command Mission) walked with the stick held at the edge. Optional override:
// /data/ForjaSX2/sensibilidad.txt with a percentage (100-200).
static float s_stick_scale = 1.33f;

// Compilation 146: the base, once. ajustes.ini written before it gets the new base (ForjaSettings::Load), and the players' per-game
// profiles lose the CPU, cycle skip and Saltar cuadros keys of the old tests, so the base and the factory profiles count again (a copy
// of each file goes to gamesettings/antes-146 first). Resolution, aspect, patches, the crowd, the guardian's list, the learnt skip and
// the rest stay.
// 402 in the app, once (marker /data/ForjaSX2/ajustes-402): the three games measured again get their factory profile's cores and CPU. What
// L3+R3 left in the player's own file for them (the cores plan, the CPU, its automático and the cycle skip) was for the versions before and
// would win over it, key by key. A copy of each file first, in gamesettings/antes-402; everything else in them stays.
static void ForjaApplyPerfiles402()
{
	constexpr const char* marker = "/data/ForjaSX2/ajustes-402";
	if (access(marker, F_OK) == 0)
		return;
	static constexpr const char* games[] = {"SCES-53326_0F0C4A9C", "SLUS-21269_28703748", "SLUS-21978_428113C2"};
	static constexpr const char* drop[][2] = {{"Forja", "Nucleos"}, {"Forja", "CpuAuto"}, {"EmuCore/Speedhacks", "EECycleRate"},
		{"EmuCore/Speedhacks", "EECycleSkip"}, {"EmuCore/Speedhacks", "EECycleSkipQuarters"}, {"EmuCore/Speedhacks", "EECycleSkipAuto"}};
	const std::string dir = "/data/ForjaSX2/gamesettings";
	const std::string backup = dir + "/antes-402";
	unsigned files = 0, keys = 0;
	for (const char* game : games)
	{
		const std::string path = dir + "/" + game + ".ini";
		INISettingsInterface ini(path);
		if (access(path.c_str(), F_OK) != 0 || !ini.Load())
			continue;
		unsigned mine = 0;
		for (const auto& [section, key] : drop)
			mine += ini.ContainsValue(section, key) ? 1 : 0;
		if (!mine)
			continue;
		mkdir(backup.c_str(), 0777);
		const std::string copy = backup + "/" + game + ".ini";
		if (access(copy.c_str(), F_OK) != 0 && !FileSystem::CopyFilePath(path.c_str(), copy.c_str(), false))
			continue; // no copy, no change
		for (const auto& [section, key] : drop)
			ini.DeleteValue(section, key);
		if (ini.Save())
		{
			files++;
			keys += mine;
		}
	}
	if (std::FILE* f = std::fopen(marker, "w"))
	{
		std::fprintf(f, "402: %u perfiles sin sus nucleos ni su CPU de antes (%u claves; copia en gamesettings/antes-402)\n", files, keys);
		std::fclose(f);
	}
	ProbeLog("Profiles 402: %u player profiles had their old cores and CPU keys taken out (%u keys; copies in %s)\n", files, keys, backup.c_str());
}

// 440 in the app, once (marker /data/ForjaSX2/ajustes-440): the same as the 402 for the games that get "PS2 CPU where it can" from their factory
// profile since the 439: GTA San Andreas and Bully's other editions. The PS2 CPU left in the player's file (130 % in GTA, from when it ran at
// 20 FPS) would leave it out. A copy first, in gamesettings/antes-440.
static void ForjaApplyPerfiles440()
{
	constexpr const char* marker = "/data/ForjaSX2/ajustes-440";
	if (access(marker, F_OK) == 0)
		return;
	static constexpr const char* games[] = {"SLUS-20946", "SLES-52541", "SLES-52927", "SLPM-65984", "SLPM-66788", "SLPM-55092", "SLPM-55292",
		"SLES-53561", "SLPS-25879", "SLPS-25950"};
	static constexpr const char* drop[][2] = {{"Forja", "CpuAuto"}, {"EmuCore/Speedhacks", "EECycleRate"}};
	const std::string dir = "/data/ForjaSX2/gamesettings";
	const std::string backup = dir + "/antes-440";
	std::vector<std::string> names;
	if (DIR* d = opendir(dir.c_str()))
	{
		while (const dirent* e = readdir(d))
		{
			const std::string name = e->d_name;
			if (name.size() > 4 && name.compare(name.size() - 4, 4, ".ini") == 0 &&
				std::any_of(std::begin(games), std::end(games), [&name](const char* game) { return name.rfind(game, 0) == 0; }))
				names.push_back(name);
		}
		closedir(d);
	}
	unsigned files = 0;
	for (const std::string& name : names)
	{
		const std::string path = dir + "/" + name;
		INISettingsInterface ini(path);
		if (!ini.Load())
			continue;
		unsigned mine = 0;
		for (const auto& [section, key] : drop)
			mine += ini.ContainsValue(section, key) ? 1 : 0;
		if (!mine)
			continue;
		mkdir(backup.c_str(), 0777);
		const std::string copy = backup + "/" + name;
		if (access(copy.c_str(), F_OK) != 0 && !FileSystem::CopyFilePath(path.c_str(), copy.c_str(), false))
			continue; // no copy, no change
		for (const auto& [section, key] : drop)
			ini.DeleteValue(section, key);
		files += ini.Save() ? 1 : 0;
	}
	if (std::FILE* f = std::fopen(marker, "w"))
	{
		std::fprintf(f, "440: %u perfiles sin su CPU de antes (copia en gamesettings/antes-440)\n", files);
		std::fclose(f);
	}
	ProbeLog("Profiles 440: %u player profiles had their PS2 CPU taken out (copies in %s)\n", files, backup.c_str());
}

// 405 in the app, once (marker /data/ForjaSX2/ajustes-405): "No tocar" is no longer in the menu (InGameMenuState.h, RowHidden), and what it
// left in the players' own files goes: the VU1 and GS filters (characters or scenery not drawn), the light graphics, the exact FPU, the
// repeated draw, the generated frames' margin, the HD textures and the cheats. Each game is as its factory profile has it. A copy of each
// file first, in gamesettings/antes-405; nothing else in them is touched.
static void ForjaApplyNoTocar405()
{
	constexpr const char* marker = "/data/ForjaSX2/ajustes-405";
	if (access(marker, F_OK) == 0)
		return;
	static constexpr const char* drop[][2] = {{"Forja", "VU1Quitar"}, {"Forja", "GSQuitar"}, {"Forja", "GSDibujoRepetido"}, {"Forja", "FGConMargen"},
		{"EmuCore/CPU/Recompiler", "fpuFullMode"}, {"EmuCore/CPU/Recompiler", "fpuOverflow"}, {"EmuCore/CPU/Recompiler", "fpuExtraOverflow"},
		{"EmuCore/GS", "hw_mipmap"}, {"EmuCore/GS", "accurate_blending_unit"}, {"EmuCore/GS", "LoadTextureReplacements"},
		{"EmuCore/GS", "PrecacheTextureReplacements"}, {"EmuCore", "EnableCheats"}, {"Cheats", "Enable"}};
	const std::string dir = "/data/ForjaSX2/gamesettings";
	const std::string backup = dir + "/antes-405";
	std::vector<std::string> names;
	if (DIR* d = opendir(dir.c_str()))
	{
		while (const dirent* e = readdir(d))
		{
			const std::string name = e->d_name;
			if (name.size() > 4 && name.compare(name.size() - 4, 4, ".ini") == 0)
				names.push_back(name);
		}
		closedir(d);
	}
	unsigned files = 0, keys = 0;
	for (const std::string& name : names)
	{
		const std::string path = dir + "/" + name;
		INISettingsInterface ini(path);
		if (!ini.Load())
			continue;
		// 440 in the app: Bully's "FPU exacto" is the player's (a mission needs it; the row is in Rendimiento now).
		const bool bully = name.rfind("SLUS-21269", 0) == 0 || name.rfind("SLES-53561", 0) == 0 || name.rfind("SLPS-25879", 0) == 0 ||
						   name.rfind("SLPS-25950", 0) == 0;
		const auto stays = [bully](const char* key) { return bully && std::strncmp(key, "fpu", 3) == 0; };
		unsigned mine = 0;
		for (const auto& [section, key] : drop)
			mine += !stays(key) && ini.ContainsValue(section, key) ? 1 : 0;
		if (!mine)
			continue;
		mkdir(backup.c_str(), 0777);
		const std::string copy = backup + "/" + name;
		if (access(copy.c_str(), F_OK) != 0 && !FileSystem::CopyFilePath(path.c_str(), copy.c_str(), false))
			continue; // no copy, no change
		for (const auto& [section, key] : drop)
			if (!stays(key))
				ini.DeleteValue(section, key);
		if (ini.Save())
		{
			files++;
			keys += mine;
		}
	}
	if (std::FILE* f = std::fopen(marker, "w"))
	{
		std::fprintf(f, "405: %u perfiles sin lo que quedo prendido en No tocar (%u claves; copia en gamesettings/antes-405)\n", files, keys);
		std::fclose(f);
	}
	ProbeLog("Profiles 405: %u player profiles had their \"No tocar\" keys taken out (%u keys; copies in %s)\n", files, keys, backup.c_str());
}

// 147 in the app, once (marker /data/ForjaSX2/ajustes-147): every game with the PS2 CPU native. Joseph (2026-11-19): "que todos los juegos
// vayan nativos con el 100 % en la CPU del emulador". The players' own CPU and CPU automático for a game ([EmuCore/Speedhacks] EECycleRate,
// [Forja] CpuAuto, from L3+R3 or Options) go, a copy of each file first in gamesettings/antes-147; ajustes.ini's base is 147 (ForjaSettings.h).
// Nothing else of the player's is touched (huellas, resolution, frame generation, patches): Dragon Ball's huella stays as the player left it
// (its fights without it, the 124: 92 % and 28.2 frames, against 94.8 % and 28.4 with it: the same).
// 150 in the app, once (marker /data/ForjaSX2/ajustes-150): a game's own "CPU automático: No" ([Forja] CpuAuto = 0) goes (a copy of
// the file first, in gamesettings/antes-150). The 147 took every game's own CPU out (ForjaApplyNative147); in the 147 and the 148 the
// base had the CPU automático off, and a "No" saved then (God of War II and Need for Speed, 2026-11-19: L3+R3 > CPU automático pressed
// round to "No") is the base of that time, not a choice against the fallback. Joseph chose the fallback for every game (2026-11-19,
// "Sí, nativa con respaldo"); with the "No" those two kept the CPU native even where the EE held them back. A game's own floor (-1 to
// -6) stays: that one the player picked.
static void ForjaApplyRespaldo150()
{
	constexpr const char* marker = "/data/ForjaSX2/ajustes-150";
	if (access(marker, F_OK) == 0)
		return;
	const std::string dir = "/data/ForjaSX2/gamesettings";
	const std::string backup = dir + "/antes-150";
	unsigned files = 0;
	if (DIR* d = opendir(dir.c_str()))
	{
		while (const dirent* e = readdir(d))
		{
			const std::string name = e->d_name;
			if (name.size() < 5 || name.compare(name.size() - 4, 4, ".ini") != 0)
				continue;
			const std::string path = dir + "/" + name;
			std::string text;
			if (std::FILE* f = std::fopen(path.c_str(), "rb"))
			{
				char buffer[4096];
				size_t n;
				while ((n = std::fread(buffer, 1, sizeof(buffer), f)) > 0)
					text.append(buffer, n);
				std::fclose(f);
			}
			else
				continue;
			std::string section, kept;
			bool dropped = false;
			size_t at = 0;
			while (at < text.size())
			{
				size_t end = text.find('\n', at);
				const std::string line = text.substr(at, end == std::string::npos ? std::string::npos : end - at + 1);
				at = end == std::string::npos ? text.size() : end + 1;
				std::string bare = line;
				while (!bare.empty() && (bare.back() == '\n' || bare.back() == '\r' || bare.back() == ' ' || bare.back() == '\t'))
					bare.pop_back();
				const size_t lead = bare.find_first_not_of(" \t");
				bare = lead == std::string::npos ? std::string() : bare.substr(lead);
				if (!bare.empty() && bare.front() == '[' && bare.back() == ']')
					section = bare.substr(1, bare.size() - 2);
				else if (const size_t eq = bare.find('='); section == "Forja" && eq != std::string::npos && bare[0] != ';' && bare[0] != '#')
				{
					std::string key = bare.substr(0, eq), value = bare.substr(eq + 1);
					while (!key.empty() && (key.back() == ' ' || key.back() == '\t'))
						key.pop_back();
					const size_t v = value.find_first_not_of(" \t");
					value = v == std::string::npos ? std::string() : value.substr(v);
					if (key == "CpuAuto" && (value == "0" || value == "-0"))
					{
						dropped = true;
						continue;
					}
				}
				kept += line;
			}
			if (!dropped)
				continue;
			mkdir(backup.c_str(), 0777);
			if (std::FILE* f = std::fopen((backup + "/" + name).c_str(), "wb"))
			{
				std::fwrite(text.data(), 1, text.size(), f);
				std::fclose(f);
			}
			else
				continue; // no copy, no change
			const std::string temporary = path + ".tmp";
			if (std::FILE* f = std::fopen(temporary.c_str(), "wb"))
			{
				const bool written = std::fwrite(kept.data(), 1, kept.size(), f) == kept.size();
				if (std::fclose(f) == 0 && written && std::rename(temporary.c_str(), path.c_str()) == 0)
				{
					files++;
					ProbeLog("Respaldo 150: %s had \"CPU automático: No\" from the 147-148; the fallback is back \n", name.c_str());
				}
			}
		}
		closedir(d);
	}
	if (std::FILE* f = std::fopen(marker, "w"))
	{
		std::fprintf(f, "150: %u perfiles sin su \"CPU automatico: No\" de la 147-148 (copia en gamesettings/antes-150)\n", files);
		std::fclose(f);
	}
}

// 149 in the app, once (marker /data/ForjaSX2/ajustes-149): a player's deinterlace for a game whose factory profile has a measured one
// goes (a copy of the file first, in gamesettings/antes-149). Guitar Hero III (2026-11-19, the 148): its factory Blend (6) was hidden by
// a Bob (4) left from trying the modes in the 145, and Bob makes the thin lines shimmer by itself (it shows each field alone, one line
// up or down every refresh): the neck, the crowd, the grass. With Blend the 148's fix for its flicker applies (GSRendererPS4.cpp).
// L3+R3 > Imagen still changes it for whoever wants another.
static void ForjaApplyDeinterlace149()
{
	constexpr const char* marker = "/data/ForjaSX2/ajustes-149";
	if (access(marker, F_OK) == 0)
		return;
	const std::string dir = "/data/ForjaSX2/gamesettings";
	const std::string backup = dir + "/antes-149";
	unsigned files = 0;
	const auto read_all = [](const std::string& path, std::string& text) {
		std::FILE* f = std::fopen(path.c_str(), "rb");
		if (!f)
			return false;
		char buffer[4096];
		size_t n;
		while ((n = std::fread(buffer, 1, sizeof(buffer), f)) > 0)
			text.append(buffer, n);
		std::fclose(f);
		return true;
	};
	// The text without [EmuCore/GS] deinterlace_mode, and whether it had one.
	const auto without_mode = [](const std::string& text, bool* had) {
		std::string section, kept;
		*had = false;
		size_t at = 0;
		while (at < text.size())
		{
			size_t end = text.find('\n', at);
			const std::string line = text.substr(at, end == std::string::npos ? std::string::npos : end - at + 1);
			at = end == std::string::npos ? text.size() : end + 1;
			std::string bare = line;
			while (!bare.empty() && (bare.back() == '\n' || bare.back() == '\r' || bare.back() == ' ' || bare.back() == '\t'))
				bare.pop_back();
			const size_t lead = bare.find_first_not_of(" \t");
			bare = lead == std::string::npos ? std::string() : bare.substr(lead);
			if (!bare.empty() && bare.front() == '[' && bare.back() == ']')
				section = bare.substr(1, bare.size() - 2);
			else if (const size_t eq = bare.find('='); section == "EmuCore/GS" && eq != std::string::npos && bare[0] != ';')
			{
				std::string key = bare.substr(0, eq);
				while (!key.empty() && (key.back() == ' ' || key.back() == '\t'))
					key.pop_back();
				if (key == "deinterlace_mode")
				{
					*had = true;
					continue;
				}
			}
			kept += line;
		}
		return kept;
	};
	if (DIR* d = opendir(dir.c_str()))
	{
		while (const dirent* e = readdir(d))
		{
			const std::string name = e->d_name;
			const size_t cut = name.find('_');
			if (name.size() < 5 || name.compare(name.size() - 4, 4, ".ini") != 0 || cut == std::string::npos)
				continue;
			const std::string path = dir + "/" + name;
			std::string text, factory;
			bool player_has = false, factory_has = false;
			if (!read_all(path, text))
				continue;
			const std::string kept = without_mode(text, &player_has);
			if (!player_has || !read_all(ForjaGameProfile::FactoryPath(name.substr(0, cut)), factory))
				continue;
			without_mode(factory, &factory_has);
			if (!factory_has)
				continue;
			mkdir(backup.c_str(), 0777);
			if (std::FILE* f = std::fopen((backup + "/" + name).c_str(), "wb"))
			{
				std::fwrite(text.data(), 1, text.size(), f);
				std::fclose(f);
			}
			else
				continue; // no copy, no change
			const std::string temporary = path + ".tmp";
			if (std::FILE* f = std::fopen(temporary.c_str(), "wb"))
			{
				const bool written = std::fwrite(kept.data(), 1, kept.size(), f) == kept.size();
				if (std::fclose(f) == 0 && written && std::rename(temporary.c_str(), path.c_str()) == 0)
				{
					files++;
					ProbeLog("Deinterlace 149: %s had its own mode; the game's measured one comes back \n", name.c_str());
				}
			}
		}
		closedir(d);
	}
	if (std::FILE* f = std::fopen(marker, "w"))
	{
		std::fprintf(f, "149: %u perfiles con el desentrelazado medido de vuelta (copia en gamesettings/antes-149)\n", files);
		std::fclose(f);
	}
}

static void ForjaApplyNative147()
{
	constexpr const char* marker = "/data/ForjaSX2/ajustes-147";
	if (access(marker, F_OK) == 0)
		return;
	static constexpr const char* drop[][2] = {{"EmuCore/Speedhacks", "EECycleRate"}, {"Forja", "CpuAuto"}};
	const std::string dir = "/data/ForjaSX2/gamesettings";
	const std::string backup = dir + "/antes-147";
	unsigned files = 0, keys = 0;
	if (DIR* d = opendir(dir.c_str()))
	{
		while (const dirent* e = readdir(d))
		{
			const std::string name = e->d_name;
			if (name.size() < 5 || name.compare(name.size() - 4, 4, ".ini") != 0)
				continue;
			const std::string path = dir + "/" + name;
			std::string text;
			if (std::FILE* f = std::fopen(path.c_str(), "rb"))
			{
				char buffer[4096];
				size_t n;
				while ((n = std::fread(buffer, 1, sizeof(buffer), f)) > 0)
					text.append(buffer, n);
				std::fclose(f);
			}
			else
				continue;
			std::string section, kept;
			unsigned dropped = 0;
			size_t at = 0;
			while (at < text.size())
			{
				size_t end = text.find('\n', at);
				const std::string line = text.substr(at, end == std::string::npos ? std::string::npos : end - at + 1);
				at = end == std::string::npos ? text.size() : end + 1;
				std::string bare = line;
				while (!bare.empty() && (bare.back() == '\n' || bare.back() == '\r' || bare.back() == ' '))
					bare.pop_back();
				const size_t lead = bare.find_first_not_of(" \t");
				bare = lead == std::string::npos ? std::string() : bare.substr(lead);
				if (!bare.empty() && bare.front() == '[' && bare.back() == ']')
					section = bare.substr(1, bare.size() - 2);
				else if (const size_t eq = bare.find('='); eq != std::string::npos && bare[0] != ';' && bare[0] != '#')
				{
					std::string key = bare.substr(0, eq);
					while (!key.empty() && (key.back() == ' ' || key.back() == '\t'))
						key.pop_back();
					bool remove = false;
					for (const auto& pair : drop)
						remove |= section == pair[0] && key == pair[1];
					if (remove)
					{
						dropped++;
						continue;
					}
				}
				kept += line;
			}
			if (dropped == 0)
				continue;
			mkdir(backup.c_str(), 0777);
			if (std::FILE* f = std::fopen((backup + "/" + name).c_str(), "wb"))
			{
				std::fwrite(text.data(), 1, text.size(), f);
				std::fclose(f);
			}
			else
				continue; // no copy, no change
			const std::string temporary = path + ".tmp";
			if (std::FILE* f = std::fopen(temporary.c_str(), "wb"))
			{
				const bool written = std::fwrite(kept.data(), 1, kept.size(), f) == kept.size();
				if (std::fclose(f) == 0 && written && std::rename(temporary.c_str(), path.c_str()) == 0)
				{
					files++;
					keys += dropped;
				}
			}
		}
		closedir(d);
	}
	if (std::FILE* f = std::fopen(marker, "w"))
	{
		std::fprintf(f, "147: CPU nativa; %u perfiles sin su CPU o CPU automatico propios (%u claves; copia en gamesettings/antes-147)\n", files, keys);
		std::fclose(f);
	}
	ProbeLog("Native 147: %u player profiles had their own CPU or CPU automático taken out (%u keys; copies in %s)\n", files, keys,
		backup.c_str());
}

static void ForjaApplyBase()
{
	ForjaSettings::Values settings = ForjaSettings::Load();
	if (settings.migrated)
		ProbeLog("Base 149: ajustes.ini given the new base (CPU 100 %% native, the CPU automático down to 31 %% as its fallback), saved=%d\n",
			ForjaSettings::Save(settings) ? 1 : 0);
	constexpr const char* marker = "/data/ForjaSX2/ajustes-base-146";
	if (access(marker, F_OK) == 0)
		return;
	static constexpr const char* drop[][2] = {{"EmuCore/Speedhacks", "EECycleRate"}, {"EmuCore/Speedhacks", "EECycleSkip"},
		{"EmuCore/Speedhacks", "EECycleSkipQuarters"}, {"EmuCore/Speedhacks", "EECycleSkipAuto"}, {"EmuCore/Speedhacks", "fastCDVD"},
		{"EmuCore/GS", "HWDownloadMode"}, {"Forja", "CpuAuto"}, {"Forja", "SaltarCuadros"}, {"Forja", "CpuAutoSube"},
		{"Forja", "SaltoAutoAfinado"}, {"Forja", "IopRapido"}, {"Forja", "IopDormido"}, {"Forja", "GrabarEnOtroHilo"},
		{"Forja", "TraductorSoftware"}}; // frame generation stays: each player's own choice for a game
	const std::string dir = "/data/ForjaSX2/gamesettings";
	const std::string backup = dir + "/antes-146";
	mkdir(backup.c_str(), 0777);
	unsigned files = 0, keys = 0;
	if (DIR* d = opendir(dir.c_str()))
	{
		while (const dirent* e = readdir(d))
		{
			const std::string name = e->d_name;
			if (name.size() < 5 || name.compare(name.size() - 4, 4, ".ini") != 0)
				continue;
			const std::string path = dir + "/" + name;
			std::string text;
			if (std::FILE* f = std::fopen(path.c_str(), "rb"))
			{
				char buffer[4096];
				size_t n;
				while ((n = std::fread(buffer, 1, sizeof(buffer), f)) > 0)
					text.append(buffer, n);
				std::fclose(f);
			}
			else
				continue;
			std::string section, kept;
			unsigned dropped = 0;
			size_t at = 0;
			while (at < text.size())
			{
				size_t end = text.find('\n', at);
				const std::string line = text.substr(at, end == std::string::npos ? std::string::npos : end - at + 1);
				at = end == std::string::npos ? text.size() : end + 1;
				std::string bare = line;
				while (!bare.empty() && (bare.back() == '\n' || bare.back() == '\r' || bare.back() == ' '))
					bare.pop_back();
				const size_t lead = bare.find_first_not_of(" \t");
				bare = lead == std::string::npos ? std::string() : bare.substr(lead);
				if (!bare.empty() && bare.front() == '[' && bare.back() == ']')
					section = bare.substr(1, bare.size() - 2);
				else if (const size_t eq = bare.find('='); eq != std::string::npos && bare[0] != ';' && bare[0] != '#')
				{
					std::string key = bare.substr(0, eq);
					while (!key.empty() && (key.back() == ' ' || key.back() == '\t'))
						key.pop_back();
					bool remove = false;
					for (const auto& pair : drop)
						remove |= section == pair[0] && key == pair[1];
					if (remove)
					{
						dropped++;
						continue;
					}
				}
				kept += line;
			}
			if (dropped == 0)
				continue;
			if (std::FILE* f = std::fopen((backup + "/" + name).c_str(), "wb"))
			{
				std::fwrite(text.data(), 1, text.size(), f);
				std::fclose(f);
			}
			else
				continue; // no copy, no change
			const std::string temporary = path + ".tmp";
			if (std::FILE* f = std::fopen(temporary.c_str(), "wb"))
			{
				const bool written = std::fwrite(kept.data(), 1, kept.size(), f) == kept.size();
				if (std::fclose(f) == 0 && written && std::rename(temporary.c_str(), path.c_str()) == 0)
				{
					files++;
					keys += dropped;
				}
			}
		}
		closedir(d);
	}
	if (std::FILE* f = std::fopen(marker, "w"))
	{
		std::fprintf(f, "base 146: %u perfiles, %u claves viejas quitadas (copia en gamesettings/antes-146)\n", files, keys);
		std::fclose(f);
	}
	ProbeLog("Base 146: %u player profiles had their old CPU and skip keys taken out (%u keys; copies in %s)\n", files, keys,
		backup.c_str());
}

static void LoadStickSensitivity()
{
	{
		const ForjaSettings::Values settings = ForjaSettings::Load();
		s_stick_scale = static_cast<float>(settings.stick) / 100.0f;
		s_dpad_stick_all = settings.dpad_stick; // 627 in the app
		s_vibration_all = settings.vibration; // 695 in the app
	}
	if (std::FILE* file = std::fopen("/data/ForjaSX2/sensibilidad.txt", "r"))
	{
		int percent = 0;
		if (std::fscanf(file, "%d", &percent) == 1 && percent >= 100 && percent <= 200)
			s_stick_scale = static_cast<float>(percent) / 100.0f;
		std::fclose(file);
	}
	ProbeLog("Controller: analog sensitivity %.0f%% (/data/ForjaSX2/sensibilidad.txt overrides, 100-200)\n",
		s_stick_scale * 100.0f);
}

// Converts one DS4 stick (0..255 per axis, centre 128) to the DS2's values: a small round deadzone for
// centre noise, then the sensitivity scale on the whole vector, clamped per axis so the diagonals reach the
// corners like a DS2.
static std::pair<u8, u8> MapStick(u8 raw_x, u8 raw_y)
{
	constexpr float deadzone = 8.0f;
	float dx = static_cast<float>(raw_x) - 128.0f;
	float dy = static_cast<float>(raw_y) - 128.0f;
	const float length = std::sqrt(dx * dx + dy * dy);
	if (length <= deadzone)
		return {Pad::ANALOG_NEUTRAL_POSITION, Pad::ANALOG_NEUTRAL_POSITION};
	// Take the deadzone off the length so movement starts at 0 just outside it.
	const float factor = (length - deadzone) / (128.0f - deadzone) * 128.0f / length * s_stick_scale;
	dx *= factor;
	dy *= factor;
	const auto to_u8 = [](float d) {
		return static_cast<u8>(std::clamp(static_cast<int>(std::lround(128.0f + d)), 0, 255));
	};
	return {to_u8(dx), to_u8(dy)};
}

// 579 in the app: what each button does in this game (ForjaBotones.h), for every controller. CPU thread.
static ForjaBotones::Mapa s_buttons = ForjaBotones::Normal();
static OrbisPadData ForjaChangedButtons(const OrbisPadData& data)
{
	static constexpr u32 console[ForjaBotones::Cuantos] = {ORBIS_PAD_BUTTON_CROSS, ORBIS_PAD_BUTTON_CIRCLE, ORBIS_PAD_BUTTON_SQUARE,
		ORBIS_PAD_BUTTON_TRIANGLE, ORBIS_PAD_BUTTON_L1, ORBIS_PAD_BUTTON_R1, ORBIS_PAD_BUTTON_L2, ORBIS_PAD_BUTTON_R2, ORBIS_PAD_BUTTON_L3,
		ORBIS_PAD_BUTTON_R3, ORBIS_PAD_BUTTON_OPTIONS, ORBIS_PAD_BUTTON_TOUCH_PAD, ORBIS_PAD_BUTTON_UP, ORBIS_PAD_BUTTON_DOWN,
		ORBIS_PAD_BUTTON_LEFT, ORBIS_PAD_BUTTON_RIGHT};
	ForjaBotones::Pulsado in{0, data.analogButtons.l2, data.analogButtons.r2};
	OrbisPadData out = data;
	for (unsigned i = 0; i < ForjaBotones::Cuantos; i++)
	{
		if ((data.buttons & console[i]) != 0)
			in.bits |= 1u << i;
		out.buttons &= ~console[i];
	}
	const ForjaBotones::Pulsado now = ForjaBotones::Aplicar(s_buttons, in);
	for (unsigned i = 0; i < ForjaBotones::Cuantos; i++)
		if ((now.bits & (1u << i)) != 0)
			out.buttons |= console[i];
	out.analogButtons.l2 = now.l2;
	out.analogButtons.r2 = now.r2;
	return out;
}

// 627 in the app: the d-pad and the left stick in each other's place, for every controller. CPU thread.
static OrbisPadData ForjaDpadForStick(const OrbisPadData& data)
{
	const ForjaBotones::Direcciones now = ForjaBotones::Intercambiar({(data.buttons & ORBIS_PAD_BUTTON_UP) != 0, (data.buttons & ORBIS_PAD_BUTTON_DOWN) != 0,
		(data.buttons & ORBIS_PAD_BUTTON_LEFT) != 0, (data.buttons & ORBIS_PAD_BUTTON_RIGHT) != 0, data.leftStick.x, data.leftStick.y});
	OrbisPadData out = data;
	out.buttons &= ~(ORBIS_PAD_BUTTON_UP | ORBIS_PAD_BUTTON_DOWN | ORBIS_PAD_BUTTON_LEFT | ORBIS_PAD_BUTTON_RIGHT);
	out.buttons |= (now.arriba ? ORBIS_PAD_BUTTON_UP : 0) | (now.abajo ? ORBIS_PAD_BUTTON_DOWN : 0) | (now.izquierda ? ORBIS_PAD_BUTTON_LEFT : 0) |
				   (now.derecha ? ORBIS_PAD_BUTTON_RIGHT : 0);
	out.leftStick.x = now.x;
	out.leftStick.y = now.y;
	return out;
}

struct ButtonMapping
{
	u32 host_mask;
	u32 ps2_button;
};
static constexpr ButtonMapping s_button_mappings[] = {
	{ORBIS_PAD_BUTTON_UP, PadDualshock2::Inputs::PAD_UP},
	{ORBIS_PAD_BUTTON_RIGHT, PadDualshock2::Inputs::PAD_RIGHT},
	{ORBIS_PAD_BUTTON_DOWN, PadDualshock2::Inputs::PAD_DOWN},
	{ORBIS_PAD_BUTTON_LEFT, PadDualshock2::Inputs::PAD_LEFT},
	{ORBIS_PAD_BUTTON_TRIANGLE, PadDualshock2::Inputs::PAD_TRIANGLE},
	{ORBIS_PAD_BUTTON_CIRCLE, PadDualshock2::Inputs::PAD_CIRCLE},
	{ORBIS_PAD_BUTTON_CROSS, PadDualshock2::Inputs::PAD_CROSS},
	{ORBIS_PAD_BUTTON_SQUARE, PadDualshock2::Inputs::PAD_SQUARE},
	{ORBIS_PAD_BUTTON_L1, PadDualshock2::Inputs::PAD_L1},
	{ORBIS_PAD_BUTTON_R1, PadDualshock2::Inputs::PAD_R1},
	{ORBIS_PAD_BUTTON_L3, PadDualshock2::Inputs::PAD_L3},
	{ORBIS_PAD_BUTTON_R3, PadDualshock2::Inputs::PAD_R3},
	{ORBIS_PAD_BUTTON_OPTIONS, PadDualshock2::Inputs::PAD_START},
	{ORBIS_PAD_BUTTON_TOUCH_PAD, PadDualshock2::Inputs::PAD_SELECT},
};

// What the game gets of what the player presses. as_is (589 in the app): these are already the PS2's buttons (TypeCheat's).
static OrbisPadData ForjaForTheGame(const OrbisPadData& data, bool as_is)
{
	const bool changed = !as_is && !ForjaBotones::EsNormal(s_buttons); // 579 in the app
	const OrbisPadData data_changed = changed ? ForjaChangedButtons(data) : data;
	return !as_is && s_dpad_stick ? ForjaDpadForStick(data_changed) : data_changed; // 627 in the app
}

// 541 in the app: in the DualShock 2's own values. 642: from any thread.
static ForjaParejo::Mando ParejoPad(const OrbisPadData& data)
{
	ForjaParejo::Mando m;
	for (const ButtonMapping& mapping : s_button_mappings)
		if (data.buttons & mapping.host_mask)
			m.botones |= static_cast<u16>(1u << mapping.ps2_button);
	m.l2 = data.analogButtons.l2;
	m.r2 = data.analogButtons.r2;
	m.botones |= static_cast<u16>((m.l2 ? 1u << PadDualshock2::Inputs::PAD_L2 : 0u) | (m.r2 ? 1u << PadDualshock2::Inputs::PAD_R2 : 0u));
	std::tie(m.lx, m.ly) = MapStick(data.leftStick.x, data.leftStick.y);
	std::tie(m.rx, m.ry) = MapStick(data.rightStick.x, data.rightStick.y);
	return m;
}

// (AI-assisted) Forward a PS4 controller to an emulated DualShock 2, by its place (Pad::GetPad's order).
static void VMHostUpdateController(u32 port, const OrbisPadData& data_read, u32& previous_buttons, bool as_is)
{
	const OrbisPadData data = ForjaForTheGame(data_read, as_is);
	if (ForjaParejo::On()) // 541 in the app: kept here, and given to the game at its frame (ForjaParejo::Cuadro)
	{
		ForjaParejo::Local(port, ParejoPad(data));
		previous_buttons = data.buttons;
		return;
	}
	for (const ButtonMapping& mapping : s_button_mappings)
	{
		const bool was_pressed = (previous_buttons & mapping.host_mask) != 0;
		const bool is_pressed = (data.buttons & mapping.host_mask) != 0;
		if (was_pressed != is_pressed)
			Pad::SetControllerState(port, mapping.ps2_button, is_pressed ? 1.0f : 0.0f);
	}
	previous_buttons = data.buttons;

	if (PadBase* pad = Pad::GetPad(static_cast<u8>(port)))
	{
		const auto left = MapStick(data.leftStick.x, data.leftStick.y);
		const auto right = MapStick(data.rightStick.x, data.rightStick.y);
		pad->SetRawAnalogs({left.first, left.second}, {right.first, right.second});
		Pad::SetControllerState(port, PadDualshock2::Inputs::PAD_L2, data.analogButtons.l2 / 255.0f);
		Pad::SetControllerState(port, PadDualshock2::Inputs::PAD_R2, data.analogButtons.r2 / 255.0f);
	}
}

// 563 in the app: where the PS2 finds a player (0 the first). The games for more than two ask for the multitap in one port or in the other, by
// their manuals: Crash Nitro Kart and Downhill Domination want the four in port 1 (1A-1D), Tales of the Abyss the first in port 1 and the rest
// in port 2 (2A-2C). So there is one in each port, and the one whose places the game reads says it. Until then, the second player is in 2A.
static int PlaceOfPlayer(int player, int reads)
{
	static constexpr int places[3][4] = {{0, 1, -1, -1}, {0, 2, 3, 4}, {0, 1, 5, 6}}; // Pad::GetPad's order: 1A 2A 1B-1D 2B-2D
	return places[reads][player];
}

static int PlaceOfPlayer(int player)
{
	return PlaceOfPlayer(player, s_multitap_read);
}

static int ControllersOn()
{
	int on = 1;
	for (const OtherPad& other : s_other_pads)
		on += other.connected ? 1 : 0;
	return std::max({on, s_profile.fake_pads, s_autotest_players + 1});
}

static void ReadOtherPads()
{
	for (OtherPad& other : s_other_pads)
	{
		other.connected = other.pad >= 0 && scePadReadState(other.pad, &other.data) == 0 && other.data.connected;
		if (!other.connected || other.player > 0)
			continue;
		for (int player = 1; other.player == 0; player++) // as many numbers as controllers: there is one free
			if (std::none_of(std::begin(s_other_pads), std::end(s_other_pads), [player](const OtherPad& o) { return o.player == player; }))
				other.player = player;
		ProbeLog("Players (563): a controller is on, player %d\n", other.player + 1);
	}
}

static void OpenOtherPads()
{
	OrbisUserServiceLoginUserIdList list{};
	if (sceUserServiceGetLoginUserIdList(&list) != 0)
		return;
	const auto signed_in = [&list](OrbisUserServiceUserId user) { return std::find(std::begin(list.userId), std::end(list.userId), user) != std::end(list.userId); };
	for (OtherPad& other : s_other_pads)
	{
		if (other.pad < 0 || signed_in(other.user))
			continue;
		const OrbisPadVibeParam still{};
		scePadSetVibration(other.pad, &still); // 695 in the app: it may be shaking, and nobody would stop it after this
		scePadClose(other.pad);
		ProbeLog("Players (563): player %d signed out\n", other.player + 1);
		other = {};
	}
	for (const OrbisUserServiceUserId user : list.userId)
	{
		if (user == ORBIS_USER_SERVICE_USER_ID_INVALID || user == s_pad1_user ||
			std::any_of(std::begin(s_other_pads), std::end(s_other_pads), [user](const OtherPad& o) { return o.pad >= 0 && o.user == user; }))
			continue;
		const auto place = std::find_if(std::begin(s_other_pads), std::end(s_other_pads), [](const OtherPad& o) { return o.pad < 0; });
		if (place == std::end(s_other_pads))
			break;
		const int handle = scePadOpen(user, 0, 0, nullptr);
		if (handle < 0)
			continue; // again in a second
		place->pad = handle;
		place->user = user;
		ProbeLog("Players (563): another user signed in, pad open=%d\n", handle);
	}
}

// 564 in the app: in a game for two (nothing reads a multitap) only the second player has a place. Whoever signs out leaves it to the next
// controller at once, as before the 563 (there the third stayed without a place); a controller that is off, after three seconds.
static void NextPlayerIntoPort2()
{
	static int off = 0;
	static OrbisUserServiceUserId lent = ORBIS_USER_SERVICE_USER_ID_INVALID; // the second player whose controller went off: the place is still theirs
	const auto second = std::find_if(std::begin(s_other_pads), std::end(s_other_pads), [](const OtherPad& o) { return o.player == 1; });
	if (lent != ORBIS_USER_SERVICE_USER_ID_INVALID)
	{
		const auto owner = std::find_if(std::begin(s_other_pads), std::end(s_other_pads), [](const OtherPad& o) { return o.pad >= 0 && o.user == lent; });
		if (owner == std::end(s_other_pads)) // signed out
			lent = ORBIS_USER_SERVICE_USER_ID_INVALID;
		else if (owner->connected)
		{
			// 570 in the app: it's back. In the 1.13 the place was always theirs; since the 564 whoever took it kept it.
			// While the game reads a multitap everybody has a place: nobody changes theirs, neither now nor when it stops reading it.
			if (s_multitap_read == 0 && owner->player > 1)
			{
				ProbeLog("Players (570): player %d is the second again\n", owner->player + 1);
				if (second != std::end(s_other_pads))
					second->player = owner->player;
				owner->player = 1;
			}
			lent = ORBIS_USER_SERVICE_USER_ID_INVALID;
			off = 0;
			return;
		}
	}
	if (s_multitap_read != 0 || (second != std::end(s_other_pads) && second->connected))
	{
		off = 0;
		return;
	}
	OtherPad* next = nullptr;
	for (OtherPad& other : s_other_pads)
		if (other.connected && other.player > 1 && (!next || other.player < next->player))
			next = &other;
	if (!next || (second != std::end(s_other_pads) && ++off < 3))
		return;
	off = 0;
	ProbeLog("Players (564): player %d is now the second\n", next->player + 1);
	if (second != std::end(s_other_pads))
	{
		second->player = next->player;
		if (lent == ORBIS_USER_SERVICE_USER_ID_INVALID)
			lent = second->user;
	}
	next->player = 1;
}

// 568 in the app: how many can play this game (ForjaJugadores.h). A test's steps write apart.
static bool AutotestRunning(); // a step of the automatic test
static const char* PlayersFile()
{
	return AutotestRunning() ? "/data/ForjaSX2/cache/jugadores.prueba.txt" : ForjaJugadores::kVistos;
}

static void LookAtPlayers(bool asks_for_four)
{
	if (!asks_for_four || s_players_four || s_ps1_game || !VMManager::Internal::HasBootedELF()) // the PS2's own start reads everything
		return;
	s_players_four = true;
	mkdir("/data/ForjaSX2/cache", 0777);
	ProbeLog("Players (569): this game asks for a multitap with controllers: three or more can play it; %s\n",
		s_players_listed ? "it's in the list" : s_profile.serial.empty() ? "it has no serial to keep it" :
		ForjaJugadores::Guardar(PlayersFile(), s_profile.serial, 4) ? "kept" : "it could not be written");
}

static int ChooseMultitap();
// Once a second: who is signed in, and what the game asks of the multitap.
static void UpdateOtherPads(double elapsed)
{
	if (elapsed >= s_pads_last_check && elapsed - s_pads_last_check < 1.0)
		return;
	s_pads_last_check = elapsed;
	OpenOtherPads();
	NextPlayerIntoPort2();
	g_forja_pads.store(ControllersOn(), std::memory_order_relaxed);
	static unsigned without = 0;
	int reads = 0;
	u32 any = 0;
	const u32 asked[2] = {g_forja_mtap_seen[0].exchange(0, std::memory_order_relaxed), g_forja_mtap_seen[1].exchange(0, std::memory_order_relaxed)};
	LookAtPlayers(((asked[0] | asked[1]) & 0x100) != 0); // 568 in the app
	for (int port = 1; port >= 0; port--)
	{
		const u32 seen = asked[port];
		any |= seen & 0xF;
		if ((seen & 0xE) && (s_multitap & (1 << port)))
			reads = port + 1; // both: the first
		if ((seen & 0x100) && !(s_multitap_asked & (1u << port)))
		{
			s_multitap_asked |= 1u << port;
			ProbeLog("Players (563): this game asks for a multitap in port %d (%s)\n", port + 1, (s_multitap & (1 << port)) ? "it's there" : "there is none");
		}
	}
	if (s_multitap && any) // nothing read: a load, or paused
	{
		without = reads ? 0 : without + 1;
		if (reads != s_multitap_read && (reads || without >= 3))
		{
			s_multitap_read = reads;
			ProbeLog("Players (563): the game reads %s; players 2 to 4 in the places %d %d %d\n",
				reads == 0 ? "only the first places" : reads == 1 ? "port 1's multitap" : "port 2's multitap", PlaceOfPlayer(1), PlaceOfPlayer(2), PlaceOfPlayer(3));
		}
	}
	if (!s_online && !s_multitap_told && s_multitap == 0 && s_multitap_asked && ControllersOn() >= 3 && ChooseMultitap() != 0)
	{
		s_multitap_told = true;
		ForjaNotify(ForjaLang::T("Hay 3 o más mandos: reinicia el juego (menú > Partida) para jugar todos"));
	}
}

// At each look at the controllers: every player's to its place in the PS2. simulated: the lab's step is pressing (it goes through the player's
// buttons as a hand would); playing: neither the menu nor a pause has them; typed (589 in the app): the first's are a cheat's (TypeCheat).
// 695 in the app: what the game asks of each DualShock 2's motors, to whoever plays there. Online, only this console's player.
static void VibrateControllers(double elapsed, bool playing)
{
	static ForjaVibracion::Mando first, others[std::size(s_other_pads)];
	static bool told = false;
	const auto send = [&](ForjaVibracion::Mando& controller, int handle, int place) {
		const bool there = place >= 0 && place < static_cast<int>(ForjaVibracion::Lugares);
		ForjaVibracion::Motores motors;
		if (handle < 0)
			controller = {};
		else if (controller.Toca(there ? ForjaVibracion::g_pedido[place].load(std::memory_order_relaxed) : 0, s_vibration, playing && there, elapsed, motors))
		{
			OrbisPadVibeParam vibration{};
			vibration.lgMotor = motors.grande;
			vibration.smMotor = motors.chico;
			const int result = scePadSetVibration(handle, &vibration);
			if (!told && motors)
			{
				told = true;
				ProbeLog("Vibration (695): the game's first one, large %u small %u at %d %%, result %#x\n", motors.grande, motors.chico,
					ForjaVibracion::Porciento(s_vibration), result);
			}
		}
	};
	send(first, s_pad, s_online ? s_online_place : 0);
	for (size_t i = 0; i < std::size(s_other_pads); i++)
		send(others[i], s_other_pads[i].pad, !s_online && s_other_pads[i].connected && s_other_pads[i].player > 0 ? PlaceOfPlayer(s_other_pads[i].player) : -1);
}

static void StopVibration()
{
	const OrbisPadVibeParam still{};
	if (s_pad >= 0)
		scePadSetVibration(s_pad, &still);
	for (const OtherPad& other : s_other_pads)
		if (other.pad >= 0)
			scePadSetVibration(other.pad, &still);
}

static void GiveControllers(double elapsed, const OrbisPadData& first, bool simulated, bool playing, bool typed)
{
	ReadOtherPads();
	UpdateOtherPads(elapsed);
	OrbisPadData nobody{};
	nobody.leftStick.x = nobody.leftStick.y = nobody.rightStick.x = nobody.rightStick.y = 128;
	const OrbisPadData* by_place[Pad::NUM_CONTROLLER_PORTS];
	std::fill(std::begin(by_place), std::end(by_place), &nobody);
	by_place[0] = &first;
	if (playing)
	{
		for (const OtherPad& other : s_other_pads)
			if (const int place = other.connected && other.player > 0 ? PlaceOfPlayer(other.player) : -1; place > 0)
				by_place[place] = &other.data;
		for (int player = 1; simulated && player <= s_autotest_players; player++)
			if (const int place = PlaceOfPlayer(player); place > 0)
				by_place[place] = &s_autotest_pads[player];
	}
	for (u32 place = 0; place < Pad::NUM_CONTROLLER_PORTS; place++)
		if (place < 2 || (s_multitap & (place <= 4 ? 1 : 2)))
			VMHostUpdateController(place, *by_place[place], s_previous_pad_buttons[place], typed && place == 0);
	VibrateControllers(elapsed, playing);
}

// Before the game starts, and at "Reiniciar juego": the multitap, for a game with three controllers on or whose row says so. Only then: in
// the middle of a game it takes the first player's controller out for a moment, and most games look for a multitap once.
static int ChooseMultitap()
{
	if (s_ps1_game) // PS1 games read their controllers by another way (SIO/Sio0.cpp), without it
		return 0;
	const int ports = s_profile.multitap_port == 1 || s_profile.multitap_port == 2 ? s_profile.multitap_port : 3;
	if (s_online) // 569 in the app: the room's, the same in every console
		return OnlineCount() >= 3 ? ports : 0;
	if (s_profile.multitap != 0)
		return s_profile.multitap == 1 ? 0 : ports;
	if (s_players_listed == 1 || s_players_listed == 2) // 568 in the app: a fighting game: a third controller waits its turn
		return 0;
	return s_profile.parejo > 0 || ControllersOn() < 3 ? 0 : ports;
}

static void SetMultitap(SettingsInterface& si, int ports)
{
	s_multitap = ports;
	s_multitap_read = 0;
	si.SetBoolValue("Pad", "MultitapPort1", (ports & 1) != 0);
	si.SetBoolValue("Pad", "MultitapPort2", (ports & 2) != 0);
	for (int place = 2; place < static_cast<int>(Pad::NUM_CONTROLLER_PORTS); place++)
		si.SetStringValue(fmt::format("Pad{}", place + 1).c_str(), "Type", (ports & (place <= 4 ? 1 : 2)) ? "DualShock2" : "None");
	ProbeLog("Players (563): %d controllers on, multitap %s (the game's row %d)\n", ControllersOn(),
		ports == 0 ? "none" : ports == 1 ? "in port 1" : ports == 2 ? "in port 2" : "in both ports", s_profile.multitap);
}

// With the game's settings already made (a restart, or a disc whose profile came late).
static void ChangeMultitap(int ports)
{
	auto lock = Host::GetSettingsLock();
	SetMultitap(*Host::Internal::GetBaseSettingsLayer(), ports);
	SettingsInterface& si = *Host::GetSettingsInterface();
	SettingsLoadWrapper wrapper(si);
	EmuConfig.Pad.LoadSave(wrapper);
	Pad::LoadConfig(si);
}

// (AI-assisted) A DS4 has no dedicated analog-mode switch: the emulated DS2 starts in analog mode. 563: every place of the multitap too, and
// again when they are made anew (a restart, a state saved without it).
static void AnalogForOtherPlaces()
{
	for (u32 place = 2; place < Pad::NUM_CONTROLLER_PORTS; place++)
	{
		const PadBase* pad = Pad::GetPad(static_cast<u8>(place));
		if (!pad || pad->GetType() != Pad::ControllerType::DualShock2 || pad->IsAnalogLightEnabled() || pad->IsAnalogLocked())
			continue;
		Pad::SetControllerState(place, PadDualshock2::Inputs::PAD_ANALOG, 1.0f);
		Pad::SetControllerState(place, PadDualshock2::Inputs::PAD_ANALOG, 0.0f);
	}
}

// (AI-assisted) Called only with the VM paused. Device limits and GSConfig belong
// to the GS thread; wait for that snapshot before showing the applied value.
static void ReadGameResolution()
{
	// Compilation 99: the options a player's profile can change that the report's settings line doesn't show (the flicker's tests).
	ProbeLog("GS image options: deinterlace=%d texture_filter=%d cycle_skip=%d\n", static_cast<int>(GSConfig.InterlaceMode),
		static_cast<int>(GSConfig.TextureFiltering), EmuConfig.Speedhacks.EECycleSkip * 4 + EmuConfig.Speedhacks.EECycleSkipQuarters);
	MTGS::RunOnGSThread([]() {
		// 538 in the app: 4x in every console (a PS4, a Slim or a Pro without Boost Mode: 2x since the compilation 59, 3x since the 511; ~25 %
		// less CPU and half the GPU). "The resolution gives way" (464, below) takes it down to 2x, a step at a time, where the GPU is full and
		// the game under its speed.
		s_max_game_upscale = (g_gs_device && GSIsHardwareRenderer()) ?
			std::clamp(GSGetMaxUpscaleMultiplier(g_gs_device->GetMaxTextureSize()), 1u, 4u) : 1u;
		const float configured = GSConfig.UpscaleMultiplier;
		// A corrupted/uninitialized value must never be exposed as a 68x or 20x
		// menu choice. The launcher intentionally exposes only 1x..4x.
		s_game_upscale = (std::isfinite(configured) && configured >= 1.0f && configured <= 4.0f) ?
			static_cast<unsigned>(configured + 0.5f) : 1u;
		s_game_upscale = std::min(s_game_upscale, s_max_game_upscale);
		s_game_aspect = std::clamp(static_cast<unsigned>(GSConfig.AspectRatio), 0u, 4u);
		s_game_textures = GSConfig.LoadTextureReplacements ? 1u : 0u;
		s_game_sharpness = GSConfig.CASMode != GSCASMode::Disabled ? (GSConfig.CAS_Sharpness >= 75 ? 3u : 2u) :
		                   GSConfig.LinearPresent == GSPostBilinearMode::BilinearSharp ? 1u :
		                   GSConfig.LinearPresent == GSPostBilinearMode::Off ? 4u : 0u;
	});
	if (s_verbose_diag)
	{
		if (!MTGS::TimedWaitGS(2000, false, false, false))
			ProbeLog("pause step: ReadGameResolution TIMEOUT vsyncq=%d\n", MTGS::GetCurrentVsyncQueueSize());
	}
	else
		MTGS::WaitGS(false, false, false);
}

// Forja SX2: the L3+R3 menu's values for the game's profile rows (InGameMenuState.h). Video mode: 0 off, else 1 - the EE
// rate while a movie plays (1 = 100 % ... 4 = 50 %).
static unsigned VideoMenuValue()
{
	// 0 off, 1-5 a fixed rate (100, 75, 60, 50 and 36 %), 6 auto (compilation 49).
	if (!s_video_mode_enabled)
		return 0u;
	return s_video_auto ? 6u : static_cast<unsigned>(1 - std::clamp(s_video_ee_rate, -4, 0));
}

// The Núcleos row's choices: global (nucleos.txt), the built-in cores, and plan B (the best one in God of War II).
// 224 in the app (Joseph, 2026-11-29: "el audio y otras cosas en un solo núcleo, y dejar otro para apoyo al tema gráfico"):
// "Apoyo gráfico": the sound and the helpers together on core 4, the GS recorder alone on core 5, and the group of cores 0-3
// (one 2 MB L2 cache) only for the EE, the VU1 and the GS (until now the recorder was the fourth there, on core 0).
static constexpr const char* CORE_PLANS[] = {"global", "EE=2 VU1=3 GS=4 AUDIO=5", "EE=1 VU1=2 GS=3 AUDIO=5 AYUDANTES=4",
	"EE=1 VU1=2 GS=3 AUDIO=4 AYUDANTES=4 GRABAR=5"};
// 234 in the app: the 226's "GS aparte" (the GS and its recorder on cores 4 and 5) left the list: it lost to "Apoyo gráfico" (GS +5.6 %
// a frame in Shadow of the Colossus' heavy view, informes/PRUEBAS_223_224_225_2026-11-29.md and the 226's test). A player's profile
// that saved it gets "Apoyo gráfico" when the game starts (ApplyCoresProfile); choosing in L3+R3 > Núcleos saves the new one.
static constexpr const char* CORE_PLAN_GS_APART_226 = "EE=1 VU1=2 GS=4 GRABAR=5 AUDIO=3 AYUDANTES=3";
// 1.15: Battlefield 2's plan (the 595) for any game that needs what it needs: one whose GS thread filled up and got its second one by itself
// (GsDosHilos = 5). With "Apoyo gráfico" that second thread shares core 4 with the sound and the helpers. Only where nobody chose the cores;
// /data/ForjaSX2/vm-nucleos-dos-hilos-no leaves the usual ones.
static constexpr const char* CORE_PLAN_TWO_GS = "EE=1 VU1=2 GS=4 GSDELANTE=3 GRABAR=5 AUDIO=6 AYUDANTES=0 VIF=0 IOP=0";
static std::atomic<bool> s_cores_by_itself{false};
void ForjaCoresForTwoGs() // HostVM.cpp, when it gets it; and when the game starts, if it needed it the last time
{
	if (!s_cores_by_itself.load(std::memory_order_acquire) || access("/data/ForjaSX2/vm-nucleos-dos-hilos-no", F_OK) == 0)
		return;
	PS4ThreadAffinity::SetGamePlan(CORE_PLAN_TWO_GS);
}

static std::string SquashPlan(std::string_view plan)
{
	std::string squashed;
	for (const char c : plan)
	{
		if (std::isalnum(static_cast<unsigned char>(c)) || c == '=')
			squashed += static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
	}
	return squashed;
}

// 0 global, 1 normal, 2 plan B, 3 another plan written by hand in the profile.
static unsigned CoresMenuValue()
{
	const std::string plan = SquashPlan(s_profile.cores);
	if (plan.empty() || plan == "GLOBAL")
		return 0;
	for (unsigned i = 1; i < std::size(CORE_PLANS); i++)
	{
		if (plan == SquashPlan(CORE_PLANS[i]))
			return i;
	}
	return static_cast<unsigned>(std::size(CORE_PLANS)); // "Propio" (224 in the app: after "Apoyo gráfico")
}

// Forja SX2 (compilation 42): the L3+R3 menu's Parches tab. The game's patch groups (the player's file, the package's and the
// community's, Patch::GetPatchInfo), one at a time: Left/Right pick, X turns it on or off in the player's profile ([Patches]
// Enable, and Disable so a factory profile's can be turned off too).
static std::vector<Patch::PatchInfo> s_patch_infos;
static std::vector<int> s_patch_rule; // compilation 55: for each entry, the fingerprint rule it is (-1: a pnach patch group)
static std::vector<std::string> s_patch_enabled, s_patch_disabled;
static unsigned s_patch_index = 0;
static u32 s_patch_fetch_crc = 0;

// Forja SX2 (compilation 55): draw fingerprints ("huellas", pcsx2/ForjaGsRules.h): Forja's own patches, at the end of the list,
// found by what a game draws and not by addresses, so each one holds for every game drawn the same way, any copy or region
// (Joseph, 2026-10-18: "que todo sea nativo del emulador para aplicar a cualquier juego con los mismos esquemas"). They come
// from huellas.ini: the settings center's copy (fetched from the project's GitHub at every game start) or the package's, so
// an effect found in one game reaches every other game without a new package. A rule is offered where it is named (a
// serial, or a GameDB draw hook such as OI_DBZBTGames, Spike's Budokai Tenkaichi engine: BT2, BT3 and the BT4 mod in every
// region) and in any game where it takes its "ofrecer_desde" share of the GS or more while it plays; the ones the player
// turns on go in [Forja] Huellas (their ids). The descriptor's layout is in GSRendererHW.cpp.
struct ForjaRule
{
	std::string id, name, description;
	ForjaGsRule gs{};
	u32 offer_permille = 150;
	std::vector<std::string> games;
};
static std::vector<ForjaRule> s_rules;
static u32 s_rules_on = 0;              // a bit per rule: on for this game
static u32 s_rule_share_seen[16] = {};  // the largest share of the GS seen in this game, permille

static std::string RuleTrim(std::string text)
{
	while (!text.empty() && (text.back() == '\n' || text.back() == '\r' || text.back() == ' ' || text.back() == '\t'))
		text.pop_back();
	size_t start = 0;
	while (start < text.size() && (text[start] == ' ' || text[start] == '\t'))
		start++;
	return text.substr(start);
}

static std::string RuleLower(std::string text)
{
	for (char& c : text)
		c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
	return text;
}

static std::vector<std::string> RuleSplit(const std::string& text)
{
	std::vector<std::string> parts;
	size_t start = 0;
	while (start <= text.size())
	{
		size_t end = text.find(',', start);
		if (end == std::string::npos)
			end = text.size();
		const std::string part = RuleTrim(text.substr(start, end - start));
		if (!part.empty())
			parts.push_back(part);
		start = end + 1;
	}
	return parts;
}

static int RulePsm(const std::string& name)
{
	static constexpr std::pair<const char*, int> names[] = {{"c32", 0x00}, {"c24", 0x01}, {"c16", 0x02}, {"c16s", 0x0a}, {"t8", 0x13},
		{"t4", 0x14}, {"t8h", 0x1b}, {"t4hl", 0x24}, {"t4hh", 0x2c}, {"z32", 0x30}, {"z24", 0x31}, {"z16", 0x32}, {"z16s", 0x3a}};
	for (const auto& [text, psm] : names)
	{
		if (name == text)
			return psm;
	}
	return -1;
}

static int RuleLog2(int value)
{
	for (int bit = 0; bit < 11; bit++)
	{
		if (value == (1 << bit))
			return bit;
	}
	return -1;
}

static void PublishRules()
{
	g_forja_gs_rule_count.store(0, std::memory_order_release);
	const u32 count = static_cast<u32>(std::min<size_t>(s_rules.size(), 16));
	for (u32 i = 0; i < count; i++)
		g_forja_gs_rules[i] = s_rules[i].gs;
	g_forja_gs_rules_off.store(s_rules_on, std::memory_order_relaxed);
	g_forja_gs_rule_count.store(count, std::memory_order_release);
}

static void ApplyRulesOn(const std::string& list)
{
	s_rules_on = 0;
	for (const std::string& id : RuleSplit(list))
	{
		for (size_t i = 0; i < s_rules.size() && i < 16; i++)
		{
			if (RuleLower(s_rules[i].id) == RuleLower(id))
				s_rules_on |= 1u << i;
		}
	}
	g_forja_gs_rules_off.store(s_rules_on, std::memory_order_relaxed);
}

static std::string RulesOnList()
{
	std::string list;
	for (size_t i = 0; i < s_rules.size() && i < 16; i++)
	{
		if (s_rules_on & (1u << i))
			list += (list.empty() ? "" : ",") + s_rules[i].id;
	}
	return list;
}

// huellas.ini: one [section] a rule (its id), "key = value" lines, ';' comments. Keys: nombre, descripcion, juegos (serials or
// GameDB draw hooks, with commas), ofrecer_desde (percent of the GS), and what the draw looks like, each optional: destino
// (pantalla / fuera), textura (no / si / T4 / T8 / C32 / C16 / Z32...), funcion (modulate / decal / highlight / highlight2),
// mezcla (si / no), ecuacion (up to four "ABCD" blends, digits 0-2, with commas), primitiva (puntos / lineas / triangulos /
// sprites), escribe_z (si / no), tamano (256x256).
static void LoadRules()
{
	s_rules.clear();
	s_rules_on = 0;
	std::fill(std::begin(s_rule_share_seen), std::end(s_rule_share_seen), 0u);
	const std::string center = Path::Combine(EmuFolders::DataRoot, "centro/huellas.ini");
	const std::string package = Path::Combine(EmuFolders::Resources, "huellas.ini");
	const std::string path = FileSystem::FileExists(center.c_str()) ? center : package;
	struct Pending
	{
		ForjaRule rule;
		u64 mask = 0, value = 0;
		std::vector<u32> blends;
		bool ok = true;
	};
	std::vector<Pending> pending;
	if (std::FILE* file = std::fopen(path.c_str(), "r"))
	{
		char buffer[512];
		bool skipping = false;
		while (std::fgets(buffer, sizeof(buffer), file))
		{
			const std::string line = RuleTrim(buffer);
			if (line.empty() || line[0] == ';' || line[0] == '#')
				continue;
			if (line.front() == '[' && line.back() == ']')
			{
				skipping = pending.size() >= 16;
				if (!skipping)
				{
					pending.emplace_back();
					pending.back().rule.id = RuleTrim(line.substr(1, line.size() - 2));
				}
				continue;
			}
			const size_t equals = line.find('=');
			if (skipping || pending.empty() || equals == std::string::npos)
				continue;
			Pending& p = pending.back();
			const std::string key = RuleLower(RuleTrim(line.substr(0, equals)));
			const std::string value = RuleTrim(line.substr(equals + 1));
			const std::string low = RuleLower(value);
			const auto set = [&p](u64 mask, u64 bits) {
				p.mask |= mask;
				p.value = (p.value & ~mask) | bits;
			};
			const auto pick = [&p, &low](std::initializer_list<const char*> names) -> int {
				int index = 0;
				for (const char* name : names)
				{
					if (low == name)
						return index;
					index++;
				}
				p.ok = false;
				return 0;
			};
			if (key == "nombre")
				p.rule.name = value;
			else if (key == "descripcion")
				p.rule.description = value;
			else if (key == "juegos")
				p.rule.games = RuleSplit(value);
			else if (key == "ofrecer_desde")
				p.rule.offer_permille = static_cast<u32>(std::clamp(std::atoi(value.c_str()), 1, 100)) * 10;
			else if (key == "destino")
				set(1, pick({"fuera", "pantalla"}) ? 1 : 0);
			else if (key == "textura")
			{
				if (low == "no" || low == "si")
					set(2, low == "si" ? 2 : 0);
				else if (const int psm = RulePsm(low); psm >= 0)
					set(2 | (u64{0x3f} << 2), 2 | (static_cast<u64>(psm) << 2));
				else
					p.ok = false;
			}
			else if (key == "funcion")
				set(u64{3} << 8, static_cast<u64>(pick({"modulate", "decal", "highlight", "highlight2"})) << 8);
			else if (key == "mezcla")
				set(u64{1} << 11, pick({"no", "si"}) ? (u64{1} << 11) : 0);
			else if (key == "ecuacion")
			{
				for (const std::string& blend : RuleSplit(value))
				{
					if (blend.size() != 4 || blend.find_first_not_of("012") != std::string::npos || p.blends.size() >= 4)
					{
						p.ok = false;
						break;
					}
					p.blends.push_back(static_cast<u32>(blend[0] - '0') | (static_cast<u32>(blend[1] - '0') << 2) |
									   (static_cast<u32>(blend[2] - '0') << 4) | (static_cast<u32>(blend[3] - '0') << 6));
				}
			}
			else if (key == "primitiva")
				set(u64{3} << 20, static_cast<u64>(pick({"puntos", "lineas", "triangulos", "sprites"})) << 20);
			else if (key == "escribe_z")
				set(u64{1} << 22, pick({"no", "si"}) ? (u64{1} << 22) : 0);
			else if (key == "tamano")
			{
				const size_t x = low.find('x');
				const int tw = x == std::string::npos ? -1 : RuleLog2(std::atoi(low.c_str()));
				const int th = x == std::string::npos ? -1 : RuleLog2(std::atoi(low.c_str() + x + 1));
				if (tw < 0 || th < 0)
					p.ok = false;
				else
					set((u64{0xf} << 23) | (u64{0xf} << 27), (static_cast<u64>(tw) << 23) | (static_cast<u64>(th) << 27));
			}
			else
			{
				ProbeLog("Huellas: [%s] unknown key \"%s\", ignored\n", p.rule.id.c_str(), key.c_str());
			}
		}
		std::fclose(file);
	}
	std::string ids;
	for (Pending& p : pending)
	{
		if (!p.ok || p.rule.id.empty() || p.rule.name.empty() || p.mask == 0)
		{
			ProbeLog("Huellas: [%s] left out (a value it doesn't know, or no name or nothing to match)\n", p.rule.id.c_str());
			continue;
		}
		p.rule.gs.mask = p.mask;
		if (p.blends.empty())
		{
			p.rule.gs.values[0] = p.value;
			p.rule.gs.count = 1;
		}
		else
		{
			p.rule.gs.mask |= u64{0xff} << 12;
			for (size_t k = 0; k < p.blends.size(); k++)
				p.rule.gs.values[k] = (p.value & ~(u64{0xff} << 12)) | (static_cast<u64>(p.blends[k]) << 12);
			p.rule.gs.count = static_cast<u32>(p.blends.size());
		}
		ids += (ids.empty() ? "" : ", ") + p.rule.id;
		s_rules.push_back(std::move(p.rule));
	}
	PublishRules();
	ProbeLog("Huellas: %zu from %s (%s)\n", s_rules.size(), path.c_str(), ids.empty() ? "none" : ids.c_str());
}

// Called with the heartbeat: the largest share each rule took in this game (a rule left out takes none while it is out).
static void UpdateRuleShares()
{
	for (size_t i = 0; i < s_rules.size() && i < 16; i++)
		s_rule_share_seen[i] = std::max(s_rule_share_seen[i], g_forja_gs_rule_share[i].load(std::memory_order_relaxed));
}

static bool RuleOffered(size_t i)
{
	if ((s_rules_on & (1u << i)) || s_rule_share_seen[i] >= s_rules[i].offer_permille)
		return true;
	const std::string serial = VMManager::GetDiscSerial();
	for (const std::string& game : s_rules[i].games)
	{
		if (game == serial)
			return true;
		if (game.rfind("OI_", 0) == 0)
		{
			const s16 hook = GSLookupBeforeDrawFunctionId(game);
			if (hook >= 0 && EmuConfig.GS.BeforeDrawFunctionId == hook)
				return true;
		}
	}
	return false;
}

static bool PatchIsOn(size_t index)
{
	if (index < s_patch_rule.size() && s_patch_rule[index] >= 0)
		return (s_rules_on & (1u << s_patch_rule[index])) != 0;
	const std::string& name = s_patch_infos[index].name;
	return std::find(s_patch_enabled.begin(), s_patch_enabled.end(), name) != s_patch_enabled.end() &&
	       std::find(s_patch_disabled.begin(), s_patch_disabled.end(), name) == s_patch_disabled.end();
}

static void PublishPatchMenuText()
{
	// 2026-10-19: the menu's texts in the language picked in the library (ForjaLang.h); the patches' own names and
	// descriptions are their authors'.
	using ForjaLang::T;
	using ForjaLang::TF;
	if (s_patch_infos.empty())
	{
		PS4GameMenu::SetPatchMenuText(T("Parches:  ninguno para este juego"),
			T("Al empezar un juego se bajan los de la comunidad de PCSX2 (con internet). Los tuyos van en /data/ForjaSX2/patches"));
		return;
	}
	const Patch::PatchInfo& patch = s_patch_infos[s_patch_index];
	const bool on = PatchIsOn(s_patch_index);
	char label[512];
	std::snprintf(label, sizeof(label), TF("Parche %u de %zu:  < %s >  %s"), s_patch_index + 1, s_patch_infos.size(), patch.name.c_str(),
		on ? T("Sí") : T("No"));
	std::string description = patch.description.empty() ? std::string(T("Sin descripción")) : patch.description;
	if (!patch.author.empty())
		description += "  ·  " + patch.author;
	description += on ? T("  ·  X: quitar (algunos piden reiniciar el juego)") : T("  ·  X: poner");
	PS4GameMenu::SetPatchMenuText(label, ForjaLang::Cut(description, 600));
}

static void ReloadPatchMenu()
{
	const std::string serial = VMManager::GetDiscSerial();
	const u32 crc = VMManager::GetDiscCRC();
	s_patch_infos = crc != 0 ? Patch::GetPatchInfo(serial, crc, false, false, nullptr) : std::vector<Patch::PatchInfo>{};
	s_patch_rule.assign(s_patch_infos.size(), -1);
	UpdateRuleShares();
	for (size_t i = 0; crc != 0 && i < s_rules.size() && i < 16; i++)
	{
		if (!RuleOffered(i))
			continue;
		// The fingerprints' names and descriptions (huellas.ini) are the settings center's Spanish ones; the language files
		// translate the ones it has (assets/lang/idiomas.py reads assets/huellas.ini too).
		Patch::PatchInfo rule;
		rule.name = ForjaLang::T(s_rules[i].name) + " (Forja)";
		rule.description = ForjaLang::T(s_rules[i].description);
		if (s_rule_share_seen[i] > 0)
		{
			char seen[160];
			std::snprintf(seen, sizeof(seen), ForjaLang::TF("  ·  aquí: %.0f %% del GS"), s_rule_share_seen[i] / 10.0);
			rule.description += seen;
		}
		rule.author = "Forja SX2";
		s_patch_infos.push_back(std::move(rule));
		s_patch_rule.push_back(static_cast<int>(i));
	}
	s_patch_enabled = Host::GetStringListSetting(Patch::PATCHES_CONFIG_SECTION, Patch::PATCH_ENABLE_CONFIG_KEY);
	s_patch_disabled = Host::GetStringListSetting(Patch::PATCHES_CONFIG_SECTION, Patch::PATCH_DISABLE_CONFIG_KEY);
	if (s_patch_index >= s_patch_infos.size())
		s_patch_index = 0;
	PublishPatchMenuText();
}

template <typename Edit>
static void SavePlayerProfile(const char* what, Edit&& edit, bool reload_pcsx2);

static void TogglePatch()
{
	if (s_patch_infos.empty())
		return;
	const std::string name = s_patch_infos[s_patch_index].name;
	const bool turning_on = !PatchIsOn(s_patch_index);
	if (s_patch_rule[s_patch_index] >= 0) // compilation 55: a fingerprint rule, in [Forja] Huellas
	{
		const u32 bit = 1u << s_patch_rule[s_patch_index];
		s_rules_on = turning_on ? (s_rules_on | bit) : (s_rules_on & ~bit);
		const std::string list = RulesOnList();
		SavePlayerProfile("Huellas", [list](INISettingsInterface& ini) { ini.SetStringValue("Forja", "Huellas", list.c_str()); }, false);
		ProbeLog("Patches: \"%s\" %s; huellas on: [%s]\n", name.c_str(), turning_on ? "on" : "off", list.c_str());
		ReloadPatchMenu();
		return;
	}
	std::vector<std::string> enabled = s_patch_enabled, disabled = s_patch_disabled;
	enabled.erase(std::remove(enabled.begin(), enabled.end(), name), enabled.end());
	disabled.erase(std::remove(disabled.begin(), disabled.end(), name), disabled.end());
	(turning_on ? enabled : disabled).push_back(name);
	SavePlayerProfile("Patches", [enabled, disabled](INISettingsInterface& ini) {
		ini.SetStringList(Patch::PATCHES_CONFIG_SECTION, Patch::PATCH_ENABLE_CONFIG_KEY, enabled);
		ini.SetStringList(Patch::PATCHES_CONFIG_SECTION, Patch::PATCH_DISABLE_CONFIG_KEY, disabled);
	}, true);
	VMManager::ReloadPatches(false, true, false, true);
	ProbeLog("Patches: \"%s\" %s\n", name.c_str(), turning_on ? "on" : "off");
	ReloadPatchMenu();
}

// Forja SX2 (compilation 58): "Trucos" (L3+R3 > Extras), an idea from M33's quick menu: the game's cheat groups (PCSX2's cheats
// folder, /data/ForjaSX2/cheats/<SERIAL>_<CRC>.pnach, written as a patch file), one at a time like the patches; X turns one on
// or off in the player's profile ([Cheats] Enable, with [EmuCore] EnableCheats while any is on).
// 556 in the app: and first the button codes the game itself has (ForjaTrucos.h, trucos.ini), by groups, so a player needs no file:
// X closes the menu and VMHostPoll presses the code's buttons (TypeCheat). The .pnach ones, if any, are the last group.
static std::vector<ForjaTrucos::Group> s_code_groups;
static unsigned s_cheat_group = 0; // s_code_groups.size() is the .pnach's
static std::vector<const char*> s_typed_buttons; // the code being pressed; empty: none
static int s_typed_step = -1; // -1 before the first button, then two a button: down, up
static u32 s_typed_since = 0; // g_FrameCount at the step's start
static std::vector<Patch::PatchInfo> s_cheat_infos;
static std::vector<std::string> s_cheats_enabled;
static unsigned s_cheat_index = 0;

// 557 in the app (Joseph, 2026-12-28: "se puede descargar para todos los juegos y que puedan poner sus propios trucos"): the memory cheats
// (.pnach) come by pages, since a collection has up to a thousand for a game: the player's own, then all of them by 40, and the ones that are
// on, last, so the other pages stay where they were when one is turned on.
struct CheatPage
{
	std::string name;
	std::vector<unsigned> items; // in s_cheat_infos
};
static std::vector<CheatPage> s_cheat_pages;
static std::vector<std::string> s_own_cheats; // the names in the player's own .pnach
static std::set<std::string> s_other_cheats; // 661 in the app: the ones of the collection that are another version's of the game
static bool s_old_cheats = false; // 661: fetched before Forja looked at that
static std::string s_own_name, s_own_code; // what the keyboard wrote: kept to write it again when the code isn't understood
static bool s_own_bad = false;
static double s_own_code_at = 0.0; // when the keyboard opens for the code, after the name's closed; 0: not waiting
constexpr const char* OwnButtonsPath = "/data/ForjaSX2/cheats/mis-trucos.ini";

static std::string OwnMemoryPath()
{
	char name[160];
	std::snprintf(name, sizeof(name), "/data/ForjaSX2/cheats/%s_%08X_mios.pnach", VMManager::GetDiscSerial().c_str(), VMManager::GetDiscCRC());
	return name;
}

static size_t CheatGroupCount() { return s_code_groups.size() + s_cheat_pages.size(); }
static bool CheatGroupIsCodes() { return s_cheat_group < s_code_groups.size(); }
static bool CheatGroupIsMemory() { return !CheatGroupIsCodes() && s_cheat_group < CheatGroupCount(); }
static const CheatPage& CurrentCheatPage() { return s_cheat_pages[s_cheat_group - s_code_groups.size()]; }
static size_t CheatCount() { return CheatGroupIsCodes() ? s_code_groups[s_cheat_group].cheats.size() : CheatGroupIsMemory() ? CurrentCheatPage().items.size() : 0; }
static const Patch::PatchInfo& CurrentMemoryCheat() { return s_cheat_infos[CurrentCheatPage().items[s_cheat_index]]; }
static bool CheatIsOwn()
{
	return CheatGroupIsCodes() ? s_code_groups[s_cheat_group].name == "Míos, de botones" :
		CheatGroupIsMemory() && std::find(s_own_cheats.begin(), s_own_cheats.end(), CurrentMemoryCheat().name) != s_own_cheats.end();
}

static bool CheatIsOn(const std::string& name)
{
	return std::find(s_cheats_enabled.begin(), s_cheats_enabled.end(), name) != s_cheats_enabled.end();
}

static void PublishCheatText()
{
	using ForjaLang::T;
	using ForjaLang::TF;
	// The codes' names are in Spanish and in English (trucos.ini); the other languages take the English ones.
	const bool spanish = std::strcmp(ForjaLang::CurrentCode(), "es") == 0;
	PS4GameMenu::g_cheat_groups_offered.store(CheatGroupCount() > 1, std::memory_order_relaxed);
	if (CheatGroupCount() > 0)
	{
		const std::string group = !CheatGroupIsCodes() ? CurrentCheatPage().name :
			spanish ? s_code_groups[s_cheat_group].name : s_code_groups[s_cheat_group].english;
		PS4GameMenu::SetRowText(PS4GameMenu::ROW_CHEAT_GROUP, ForjaLang::F(TF("Trucos:  < %s >"), group.c_str()),
			T("Los trucos de este juego, por grupos: elige aquí el grupo y en la fila de abajo el truco"));
	}
	{
		ForjaPatches::CheatsFound found;
		const ForjaPatches::CheatsStatus status = ForjaPatches::GetCheatsStatus(found);
		using Status = ForjaPatches::CheatsStatus;
		// 661 in the app: a cheat only works in the version of the game it was made for (ForjaTrucosColeccion.h), and the row says when these aren't.
		const bool only_others = status == Status::Done && found.cheats == 0, elsewhere = status == Status::NotThere && !found.elsewhere.empty();
		PS4GameMenu::SetRowText(PS4GameMenu::ROW_CHEAT_FETCH,
			status == Status::Downloading ? std::string(T("Bajando los trucos de este juego...")) :
			only_others ? ForjaLang::F(TF("Trucos bajados:  %u, pero son de otra versión del juego"), found.others) :
			status == Status::Done ? ForjaLang::F(TF("Trucos bajados para este juego:  %u"), found.cheats) :
			elsewhere ? std::string(T("Bajar trucos:  no hay para tu versión de este juego")) :
			status == Status::NotThere ? std::string(T("Bajar trucos:  no hay de este juego en la colección")) :
			status == Status::Failed ? std::string(T("Bajar trucos:  no se pudo, revisa el internet de la PS4")) :
			s_old_cheats ? std::string(T("Bajar otra vez los trucos de este juego")) :
			std::string(T("Bajar los trucos de este juego")),
			only_others ? T("Los que hay son para la versión de otro país: en la tuya no suelen hacer nada y pueden trabar el juego. Si encuentras el código para la tuya, escríbelo en la fila de abajo.") :
			elsewhere ? T("Solo hay para la versión de otro país, y en la tuya no sirven. Si encuentras el código para la tuya, escríbelo en la fila de abajo.") :
			s_old_cheats && status == Status::None ? T("Los que bajaste antes pueden ser de otra versión del juego y no hacer nada. X: Forja busca ahora los de la tuya.") :
			T("X: los busca en la colección de xs1l3n7x en GitHub (más de 500 juegos, nombres en inglés) y los pone arriba, todos en No. Son de aficionados y cambian la memoria del juego: guarda antes en otra ranura."));
		PS4GameMenu::SetRowText(PS4GameMenu::ROW_CHEAT_WRITE,
			s_own_bad ? T("Escribir un truco tuyo:  ese código no se entiende") : T("Escribir un truco tuyo"),
			T("X: primero el nombre y luego el código. De botones, como R1 R2 L1 X U D L R, o de memoria sin cifrar, como 2034ABCD 0000270F. Cuadrado sobre un truco tuyo lo borra."));
	}
	if (CheatGroupIsCodes())
	{
		const ForjaTrucos::Cheat& cheat = s_code_groups[s_cheat_group].cheats[s_cheat_index];
		std::string description = T("X: se cierra el menú y Forja aprieta los botones del truco por ti (unos 2 segundos; no toques los botones).");
		description += std::string(" ") + T("Si el truco se queda puesto, elígelo otra vez para quitarlo.");
		if (cheat.stays)
			description += std::string(" ") + T("Este puede quedarse en tu partida guardada: guarda antes en otra ranura.");
		if (CheatIsOwn())
			description += T("  ·  Cuadrado: borrar");
		PS4GameMenu::SetRowText(PS4GameMenu::ROW_CHEATS,
			ForjaLang::F(TF("Truco %u de %u:  < %s >"), s_cheat_index + 1, static_cast<unsigned>(CheatCount()), (spanish ? cheat.name : cheat.english).c_str()),
			description);
		return;
	}
	if (!CheatGroupIsMemory())
	{
		char description[512];
		std::snprintf(description, sizeof(description),
			TF("Bájalos o escribe el tuyo en las dos filas de abajo. También sirve un archivo de PCSX2 en /data/ForjaSX2/cheats/%s_%08X.pnach"),
			VMManager::GetDiscSerial().c_str(), VMManager::GetDiscCRC());
		PS4GameMenu::SetRowText(PS4GameMenu::ROW_CHEATS, T("Trucos:  ninguno para este juego"), description);
		return;
	}
	const Patch::PatchInfo& cheat = CurrentMemoryCheat();
	const bool on = CheatIsOn(cheat.name);
	const bool unnamed = cheat.name == ForjaTrucos::NoName; // 661
	char label[512];
	std::snprintf(label, sizeof(label), TF("Truco %u de %zu:  < %s >  %s"), s_cheat_index + 1, CheatCount(),
		unnamed ? T("Todos los que no tienen nombre") : cheat.name.c_str(), on ? T("Sí") : T("No"));
	std::string description = s_other_cheats.count(cheat.name) != 0 ? T("Es de la versión de otro país: en la tuya puede no hacer nada o trabar el juego") :
		cheat.description.empty() ? std::string(T("Sin descripción")) : cheat.description;
	if (!cheat.author.empty())
		description += "  ·  " + cheat.author;
	description += on ? T("  ·  X: quitar") : T("  ·  X: poner");
	if (CheatIsOwn())
		description += T("  ·  Cuadrado: borrar");
	PS4GameMenu::SetRowText(PS4GameMenu::ROW_CHEATS, label, ForjaLang::Cut(description, 600));
}

static void ReloadCheats()
{
	const std::string serial = VMManager::GetDiscSerial();
	const u32 crc = VMManager::GetDiscCRC();
	s_cheat_infos = crc != 0 ? Patch::GetPatchInfo(serial, crc, true, false, nullptr) : std::vector<Patch::PatchInfo>{};
	s_cheats_enabled = Host::GetStringListSetting(Patch::CHEATS_CONFIG_SECTION, Patch::PATCH_ENABLE_CONFIG_KEY);
	static std::string s_serial;
	if (s_serial != serial)
	{
		s_cheat_group = s_cheat_index = 0;
		s_own_name.clear();
		s_own_code.clear();
		s_own_bad = false;
		ForjaPatches::ForgetCheatsStatus();
	}
	s_serial = serial;
	s_typed_buttons.clear(); // the menu opened with a code half pressed: it is left there
	s_own_code_at = 0.0;
	const std::string center = Path::Combine(EmuFolders::DataRoot, "centro/trucos.ini");
	s_code_groups = ForjaTrucos::Read((!g_forja_build_casa && FileSystem::FileExists(center.c_str()) ? center :
		Path::Combine(EmuFolders::Resources, "trucos.ini")).c_str(), serial);
	for (ForjaTrucos::Group& group : ForjaTrucos::Read(OwnButtonsPath, serial))
		s_code_groups.push_back(std::move(group));
	s_own_cheats = ForjaTrucos::GroupNames(ForjaTrucos::ReadFile(OwnMemoryPath()));
	s_old_cheats = crc != 0 && ForjaPatches::CheatsAreOld(serial, crc);
	s_other_cheats.clear();
	if (crc != 0)
		for (std::string& name : ForjaTrucos::GroupNames(ForjaTrucos::ReadFile(ForjaPatches::CheatsPath(serial, crc, true))))
			s_other_cheats.insert(std::move(name));
	s_cheat_pages.clear();
	CheatPage own{ForjaLang::T("Míos, de memoria"), {}}, on{ForjaLang::T("Puestos ahora"), {}};
	std::vector<unsigned> rest, others;
	for (unsigned i = 0; i < s_cheat_infos.size(); i++)
	{
		const bool is_own = std::find(s_own_cheats.begin(), s_own_cheats.end(), s_cheat_infos[i].name) != s_own_cheats.end();
		(is_own ? own.items : s_other_cheats.count(s_cheat_infos[i].name) != 0 ? others : rest).push_back(i);
		if (CheatIsOn(s_cheat_infos[i].name))
			on.items.push_back(i);
	}
	if (!own.items.empty())
		s_cheat_pages.push_back(std::move(own));
	constexpr size_t page_size = 40;
	const unsigned pages = static_cast<unsigned>((rest.size() + page_size - 1) / page_size);
	for (unsigned page = 0; page < pages; page++)
		s_cheat_pages.push_back({pages == 1 ? std::string(ForjaLang::T("De memoria")) : ForjaLang::F(ForjaLang::TF("De memoria, parte %u de %u"), page + 1, pages),
			std::vector<unsigned>(rest.begin() + page * page_size, rest.begin() + std::min(rest.size(), (page + 1) * page_size))});
	const unsigned other_pages = static_cast<unsigned>((others.size() + page_size - 1) / page_size); // 661
	for (unsigned page = 0; page < other_pages; page++)
		s_cheat_pages.push_back({other_pages == 1 ? std::string(ForjaLang::T("De otra versión")) : ForjaLang::F(ForjaLang::TF("De otra versión, parte %u de %u"), page + 1, other_pages),
			std::vector<unsigned>(others.begin() + page * page_size, others.begin() + std::min(others.size(), (page + 1) * page_size))});
	if (!on.items.empty())
		s_cheat_pages.push_back(std::move(on));
	if (s_cheat_group >= CheatGroupCount())
		s_cheat_group = 0;
	if (s_cheat_index >= CheatCount())
		s_cheat_index = 0;
	PublishCheatText();
}

// X on one of the game's own codes: true, and its buttons are pressed once the game goes on (TypeCheat).
static bool StartTypingCheat()
{
	if (!CheatGroupIsCodes())
		return false;
	const ForjaTrucos::Cheat& cheat = s_code_groups[s_cheat_group].cheats[s_cheat_index];
	s_typed_buttons = cheat.buttons;
	s_typed_step = -1;
	s_typed_since = g_FrameCount;
	ProbeLog("Cheats: pressing \"%s\" (%zu buttons)\n", cheat.english.c_str(), cheat.buttons.size());
	return true;
}

static void ToggleCheat()
{
	if (!CheatGroupIsMemory())
		return;
	const std::string name = CurrentMemoryCheat().name;
	const bool turning_on = !CheatIsOn(name);
	std::vector<std::string> enabled = s_cheats_enabled;
	enabled.erase(std::remove(enabled.begin(), enabled.end(), name), enabled.end());
	if (turning_on)
		enabled.push_back(name);
	const bool any = !enabled.empty();
	SavePlayerProfile("Cheats", [enabled, any](INISettingsInterface& ini) {
		ini.SetStringList(Patch::CHEATS_CONFIG_SECTION, Patch::PATCH_ENABLE_CONFIG_KEY, enabled);
		ini.SetBoolValue("EmuCore", "EnableCheats", any);
	}, true);
	VMManager::ReloadPatches(false, true, false, true);
	ProbeLog("Cheats: \"%s\" %s (%zu on)\n", name.c_str(), turning_on ? "on" : "off", enabled.size());
	ReloadCheats();
}

// 661 in the app: X on "Bajar los trucos". The download's thread asks whether each file's codes are for the program that is running, and which
// games of the collection are this one in another country.
static void FetchCheats()
{
	const std::string serial = VMManager::GetDiscSerial();
	const u32 crc = VMManager::GetDiscCRC();
	const auto title = [](const std::string& of) {
		const GameDatabaseSchema::GameEntry* const game = GameDatabase::findGame(of);
		return game ? ForjaTrucos::PlainTitle(game->name_en.empty() ? game->name : game->name_en) : std::string();
	};
	const std::string mine = title(serial);
	ForjaPatches::FetchCheats(serial, crc,
		[crc](u32 address, u32& word) {
			const auto* const memory = eeMem;
			if (!memory || address > Ps2MemSize::MainRam - 4 || !VMManager::HasValidVM() || VMManager::GetDiscCRC() != crc)
				return false;
			std::memcpy(&word, memory->Main + address, 4);
			return true;
		},
		[title, mine](const std::string& of) { return !mine.empty() && title(of) == mine; });
}

// 557 in the app: what the player wrote (ROW_CHEAT_WRITE) saved with the game's other cheats, and chosen in the row. False if it can't be read
// as a code: the row says so, and X writes it again from what it was.
static bool SaveOwnCheat()
{
	std::vector<const char*> buttons;
	std::vector<ForjaTrucos::Line> lines;
	const std::string serial = VMManager::GetDiscSerial();
	std::string name = ForjaTrucos::CleanName(s_own_name);
	s_own_bad = name.empty() || serial.empty() || !ForjaTrucos::ParseOwn(s_own_code, buttons, lines);
	mkdir("/data/ForjaSX2/cheats", 0777);
	if (!s_own_bad && !lines.empty())
	{
		const auto taken = [](const std::string& text) {
			return std::any_of(s_cheat_infos.begin(), s_cheat_infos.end(), [&text](const Patch::PatchInfo& info) { return info.name == text; });
		};
		const std::string base = name;
		for (unsigned n = 2; taken(name); n++)
			name = base + " (" + std::to_string(n) + ")";
		s_own_bad = !ForjaTrucos::WriteFile(OwnMemoryPath(), ForjaTrucos::ReadFile(OwnMemoryPath()) + "[" + name + "]\n" + ForjaTrucos::PatchLines(lines) + "\n");
	}
	else if (!s_own_bad)
		s_own_bad = !ForjaTrucos::AddOwnButtons(OwnButtonsPath, serial, name, buttons);
	ProbeLog("Cheats: the player's own, %zu buttons and %zu memory lines, %s\n", buttons.size(), lines.size(), s_own_bad ? "not understood or not saved" : "saved");
	if (s_own_bad)
	{
		PublishCheatText();
		return false;
	}
	s_own_name.clear();
	s_own_code.clear();
	if (!lines.empty())
		VMManager::ReloadPatches(true, true, false, true);
	ReloadCheats();
	for (s_cheat_group = 0; s_cheat_group < CheatGroupCount(); s_cheat_group++)
	{
		for (s_cheat_index = 0; s_cheat_index < CheatCount(); s_cheat_index++)
			if (CheatIsOwn() && CheatGroupIsCodes() == lines.empty() &&
				(CheatGroupIsCodes() ? s_code_groups[s_cheat_group].cheats[s_cheat_index].name : CurrentMemoryCheat().name) == name)
			{
				PublishCheatText();
				return true;
			}
	}
	s_cheat_group = s_cheat_index = 0;
	PublishCheatText();
	return true;
}

// Cuadrado on one of the player's own cheats: off if it was on, and out of its file.
static void DeleteOwnCheat()
{
	if (CheatCount() == 0 || !CheatIsOwn())
		return;
	bool removed;
	if (CheatGroupIsCodes())
		removed = ForjaTrucos::RemoveOwnButtons(OwnButtonsPath, VMManager::GetDiscSerial(), s_code_groups[s_cheat_group].cheats[s_cheat_index].name);
	else
	{
		const std::string name = CurrentMemoryCheat().name;
		if (CheatIsOn(name))
			ToggleCheat();
		removed = ForjaTrucos::RemoveOwnMemory(OwnMemoryPath(), name);
		VMManager::ReloadPatches(true, true, false, true);
	}
	ProbeLog("Cheats: one of the player's own deleted=%d\n", removed ? 1 : 0);
	ReloadCheats();
}


// Forja SX2 (compilation 132): "Código listo al arrancar": the game's list of EE blocks (pcsx2/x86/ix86-32/iR5900.cpp) is read when it
// starts (or when its row is turned on) and written when the menu opens and when the game ends.
static void ForjaCodeAheadStart(const std::string& serial, u32 crc, bool running)
{
#if defined(PCSX2_PS4_VM_BOOT_JIT)
	s_code_ahead_path.clear();
	if (s_code_ahead_game && !serial.empty() && crc != 0)
	{
		mkdir("/data/ForjaSX2/cache", 0777);
		mkdir("/data/ForjaSX2/cache/codigo", 0777);
		char path[200];
		std::snprintf(path, sizeof(path), "/data/ForjaSX2/cache/codigo/%s_%08X.bin", Path::SanitizeFileName(serial).c_str(), crc);
		s_code_ahead_path = path;
		// Compilation 137: "Código listo de fábrica". A player without a list of his own for this game (its first session) starts
		// from the package's (resources/codigo/<SERIAL>_<CRC>.bin, made on Joseph's console), copied to his: the first session of a
		// game is then as ready as the tenth, and from there the list grows and is saved as always. Same serial and CRC (the same
		// disc); each block is checked against the game's memory before it is compiled (ForjaCodeAheadTick), as with his own.
		if (!FileSystem::FileExists(path))
		{
			char factory_name[96];
			std::snprintf(factory_name, sizeof(factory_name), "codigo/%s_%08X.bin", Path::SanitizeFileName(serial).c_str(), crc);
			const std::string factory = Path::Combine(EmuFolders::Resources, factory_name);
			if (FileSystem::FileExists(factory.c_str()))
			{
				const bool copied = FileSystem::CopyFilePath(factory.c_str(), path, false);
				ProbeLog("Code ahead (compilation 137): the package's list for this game %s (%s)\n", copied ? "copied" : "could not be copied",
					factory.c_str());
			}
		}
	}
	ForjaCodeAheadBegin(s_code_ahead_path.c_str(), running);
	if (!s_code_ahead_path.empty())
		ProbeLog("Code ahead (compilation 132): %u blocks known from earlier sessions (%s)\n",
			g_forja_code_ahead_known.load(std::memory_order_relaxed), s_code_ahead_path.c_str());
#else
	(void)serial;
	(void)crc;
	(void)running;
#endif
}

// 428 in the app, "Banderas del VU0 a pedido" (iR5900.cpp): whether a game reads VU0 flags left from before, by its CRC, next to its list
// of blocks. -1: not known yet.
static std::string ForjaVu0File(u32 crc)
{
	char path[96];
	std::snprintf(path, sizeof(path), "/data/ForjaSX2/cache/codigo/banderas-vu0_%08X.txt", crc);
	return path;
}

int ForjaVu0Kept(u32 crc, unsigned* seconds)
{
	std::FILE* const file = std::fopen(ForjaVu0File(crc).c_str(), "rb");
	if (!file)
		return -1;
	const int c = std::fgetc(file);
	if (c == '-' && std::fscanf(file, " %u", seconds) != 1)
		*seconds = 0;
	std::fclose(file);
	return c == '0' ? 0 : c == '1' ? 1 : -1;
}

void ForjaVu0Keep(u32 crc, int known, unsigned seconds)
{
	mkdir("/data/ForjaSX2/cache", 0777);
	mkdir("/data/ForjaSX2/cache/codigo", 0777);
	if (std::FILE* const file = std::fopen(ForjaVu0File(crc).c_str(), "wb"))
	{
		if (known < 0)
			std::fprintf(file, "- %u segundos jugados sin leer banderas de antes\n", seconds);
		else
			std::fputs(known == 0 ? "0 (lee banderas de antes: siempre hechas)\n" : "1 (no lee banderas de antes: a pedido)\n", file);
		std::fclose(file);
	}
	if (known >= 0)
		ProbeLog("VU0 flags on demand (428 in the app): %08X %s\n", crc,
			known == 0 ? "reads flags from before: made always" : "doesn't read flags from before: on demand from the recompiler's next reset");
}

static void ForjaCodeAheadStore(bool force)
{
#if defined(PCSX2_PS4_VM_BOOT_JIT)
	if (!s_code_ahead_path.empty() && ForjaCodeAheadSave(s_code_ahead_path.c_str(), force))
		ProbeLog("Code ahead: list saved, %u blocks\n", g_forja_code_ahead_known.load(std::memory_order_relaxed));
	if (!s_code_ahead_path.empty() && ForjaCodeAheadSlotSave())
		ProbeLog("Code of the slot (417 in the app): list saved\n");
#else
	(void)force;
#endif
}

// Forja SX2 (compilation 132): a new build drops the settings center's downloaded profiles. They win over the package's, and a game's
// profile is fetched when the game starts and used "from its next start": Need for Speed Most Wanted ran its first session with the
// 131 (2026-11-13) on the copy fetched with the 130, without the two keys the 131's package had just turned off for it.
static void ForjaCenterFreshForBuild()
{
#ifdef FORJA_BUILD_NUMBER
	if (FORJA_BUILD_NUMBER == 0)
		return; // a local build
	static constexpr const char* stamp = "/data/ForjaSX2/centro/compilacion.txt";
	int seen = 0;
	if (std::FILE* file = std::fopen(stamp, "r"))
	{
		if (std::fscanf(file, "%d", &seen) != 1)
			seen = 0;
		std::fclose(file);
	}
	if (seen == FORJA_BUILD_NUMBER)
		return;
	unsigned removed = 0;
	unlink("/data/ForjaSX2/centro/trucos.ini"); // 556 in the app: the package's until it is fetched again
	FileSystem::FindResultsArray files;
	if (FileSystem::FindFiles("/data/ForjaSX2/centro/perfiles", "*.ini", FILESYSTEM_FIND_FILES, &files))
	{
		for (const FILESYSTEM_FIND_DATA& found : files)
			removed += FileSystem::DeleteFilePath(found.FileName.c_str()) ? 1u : 0u;
	}
	mkdir("/data/ForjaSX2/centro", 0777);
	if (std::FILE* file = std::fopen(stamp, "w"))
	{
		std::fprintf(file, "%d\n", FORJA_BUILD_NUMBER);
		std::fclose(file);
	}
	ProbeLog("Settings center: build %d runs for the first time (the last one was %d): %u downloaded profiles removed; the package's are "
			 "used until each game's is fetched again\n", FORJA_BUILD_NUMBER, seen, removed);
#endif
}

// Forja SX2 (compilation 131): the guardian. The improvements that were rows of No tocar are on for every game and hidden, so a game
// that cannot take one of them needs a way out that asks nothing of the player. A session that ends badly leaves a mark for its game
// (forja_guard_mark, ps4/runtime/ps4_crashlog.cpp: a signal, an EE exception, a hang); the game's next start finds it and puts "Modo
// seguro" in Parcial (never further by itself), which the player sees in the menu and can put back. Need for Speed Most Wanted
// (2026-11-13, the 130) stopped on an EE exception 80 s after "Disco sin esperas" and "CPU sin tirones" were turned on.
extern "C" char g_forja_guard_mark[160];
extern "C" char g_forja_guard_build[16];
extern "C" char g_forja_guard_note[16]; // 572 in the app: the same file
extern "C" void forja_guard_mark(const char* reason);
// 277 in the app: set by the GS compute shadow (ps4/vm/ForjaPgsSombra.cpp, the risky line) when it starts. A hang then is its GPU test's
// (267, 269, 271 and 273 hung the GPU): the guardian had turned off RevisionRapida, CodigoListo and SaltosVU1 for Shadow and then put it in
// Modo seguro Parcial, and Shadow's field got 500-600 ms hitches (5,000-7,000 EE blocks translated again) with the skip at 36-48.
extern "C" {
int g_forja_gs_shadow_on = 0;
}

// 2026-12-22: what the guardian did at this game's start ("guardian=<improvement>", "guardian=ModoSeguro", "guardian=sin-cambios"),
// for the automatic test's result: a step after a bad end measures another configuration.
// Never emptied: one game per process, and a second call for the same start (UpdateGameProfile, a CRC other than the library's)
// no longer finds the file.
static std::string s_guard_action;
static std::atomic<bool> s_guard_ended_badly{false}; // 731 in the app: the player's last session of this game did; the report brings its end

static bool AutotestRunning(); // a step of the automatic test

static void ForjaGuardStart(const std::string& serial, u32 crc)
{
	g_forja_guard_mark[0] = '\0';
	if (serial.empty() || crc == 0)
		return;
	mkdir("/data/ForjaSX2/guardian", 0777);
	// 369 in the app: an automatic test's mark is its own file. A picture at the end of a step (16 s without frames) was taken for a hang
	// and put "Dibujo repetido" in the player's GuardianApagadas (2026-12-22, r367). A test never edits the player's profile, and the
	// mark of the player's own session waits for the player's next start.
	const bool test = AutotestRunning();
	char path[160];
	// 512 in the app: with the disc's CRC: a mod with the same serial as its game doesn't get the blame for the other. The old name goes away.
	std::snprintf(path, sizeof(path), "/data/ForjaSX2/guardian/%s%s.txt", Path::SanitizeFileName(serial).c_str(), test ? ".prueba" : "");
	std::remove(path);
	std::snprintf(path, sizeof(path), "/data/ForjaSX2/guardian/%s_%08X%s.txt", Path::SanitizeFileName(serial).c_str(), crc, test ? ".prueba" : "");
	std::FILE* file = std::fopen(path, "r");
	if (file) // 522 in the app: what the game learnt is forgotten too: with it the next start would be the same one that ended badly
	{
		char learnt[192];
		std::snprintf(learnt, sizeof(learnt), "/data/ForjaSX2/cache/ritmo/%s_%08X.aprendido%s.txt", Path::SanitizeFileName(serial).c_str(), crc,
			test ? ".prueba" : "");
		std::remove(learnt);
	}
	if (file && test)
	{
		char reason[64] = "";
		if (!std::fgets(reason, sizeof(reason), file))
			reason[0] = '\0';
		std::fclose(file);
		std::remove(path);
		reason[std::strcspn(reason, "\r\n")] = '\0';
		s_guard_action = "guardian=fin-malo-en-prueba";
		ProbeLog("Guardian: the last automatic test of %s ended badly (%s); a test changes nothing in the player's profile\n", serial.c_str(), reason);
	}
	else if (file)
	{
		char reason[64] = "";
		if (!std::fgets(reason, sizeof(reason), file))
			reason[0] = '\0';
		std::fclose(file);
		std::remove(path);
		reason[std::strcspn(reason, "\r\n")] = '\0';
		const ForjaGameProfile::Values before = ForjaGameProfile::Load(serial, crc);
		s_guard_ended_badly = true;
		s_guard_action = "guardian=sin-cambios";
		// 446 in the app: the build that wrote the mark (forja_guard_mark); none = one before the 446.
		const char* const build_at = std::strrchr(reason, ' ');
		const int mark_build = build_at && build_at[1] == 'c' ? std::atoi(build_at + 2) : 0;
		if (std::strstr(reason, "GS compute shadow")) // 277 in the app
			ProbeLog("Guardian: the last session of %s ended badly (%s): the GS compute shadow's GPU test (the risky line), not the game's "
					 "improvements; nothing changed\n", serial.c_str(), reason);
		else if (!before.guard)
			ProbeLog("Guardian: the last session of %s ended badly (%s); off in the lab's file, nothing changed\n", serial.c_str(), reason);
		else if (FORJA_BUILD_NUMBER != 0 && mark_build != FORJA_BUILD_NUMBER)
			ProbeLog("Guardian: the last session of %s ended badly (%s) with another build; nothing changed\n", serial.c_str(), reason);
		else if (before.safe_mode != 0)
			ProbeLog("Guardian: the last session of %s ended badly (%s); Modo seguro was already %d, nothing changed\n", serial.c_str(), reason,
				before.safe_mode);
		else
		{
			// Compilation 140: one suspect at a time, the likeliest for that end first, and the others stay on. Need for Speed (2026-11-18):
			// the Parcial of the 131-139 turned six off at once and its hitches went from 7.5 to 23 a minute (26 of the disc, 27 of code);
			// with "CPU sin tirones" alone off it ran 5:45 with 3.7 a minute and no stop. Parcial only when no suspect is left.
			// 294 in the app: the improvements for every game (ForjaGameProfile.h, for_all) come first, the newest suspects for a game
			// that went well before them; only those the game takes from the base (hidden_on), never its own profile's.
			static constexpr const char* ee_order[] = {"EESiHaceFalta", "EEPilaRetornos", "EESumas", "EEDireccionRepetida", "EECuadruplesDirectos", "EEBanderasVU0", "EEDirecciones", "EESalidasCortas", "EventosHilo", "SprSinAviso", "EsperasSinVueltas", "IopParalelo", "LineasConReloj", "UnionesSinIOP", "GIFMenosTurnos", "EventosALaLarga", "IOPEscriturasEnLinea", "EEBloquesLargos", "EERelojEnRegistro", "EEPlzcwRapido", "EventosSinPrisa",
				"EESemaforos", "CpuSinTirones", "RevisionRapida", "CodigoListo", "DiscoSinEsperas", "SaltosVU1", "EmpujonCuadros",
				"EEFuncionesMano", "EEExactoCorto", "RecogerGuiones", "EEManoCosto"}; // 440: last, only one game is known to have them
			static constexpr const char* hang_order[] = {"FGAvisoUnico", "EESiHaceFalta", "EEPilaRetornos", "GIFPiezas", "EESumas", "EEDireccionRepetida", "EECuadruplesDirectos", "EEDirecciones", "EESalidasCortas", "EEBanderasVU0", "EventosHilo", "SprSinAviso", "EsperasSinVueltas", "IopParalelo", "VifCadenaSinEE", "GsDosHilos", "VU1ManoShadow", "VU1ManoBully", "GSGrabadorCompleto", "VU1Ligero", "GSTexturasPorContenido", "GSABPorPasadas", "GSABDosFormatos", "GSBorradoUnaVez", "GSTrazaDelante", "GSFranjas", "GSParesJuntos", "GSDibujoRepetido", "LineasConReloj", "UnionesSinIOP", "GIFMenosTurnos", "EventosALaLarga", "IOPEscriturasEnLinea", "VU1BanderasMuertas", "VifMenosTurnos", "IOPEnTandas", "SonidoEnTandas", "VU1AvisosTanda",
				"VU1AvisoPorPedazo", "VifCortesJuntos", "VifBucleRapido", "EventosSinPrisa", "EESemaforos", "DiscoSinEsperas", "IopDormido",
				"EEBloquesLargos", "EERelojEnRegistro", // 512 in the app: they were in the EE's list only
				"CpuSinTirones", "RevisionRapida", "CodigoListo", "SaltosVU1", "EEFuncionesMano", "CuadroLibre", "EEExactoCorto", "RecogerGuiones", "EEManoCosto"};
			static constexpr const char* other_order[] = {"FGAvisoUnico", "EEPilaRetornos", "EESumas", "EEDireccionRepetida", "EECuadruplesDirectos", "EEBanderasVU0", "EEDirecciones", "EESalidasCortas", "EventosHilo", "SprSinAviso", "EsperasSinVueltas", "IopParalelo", "VifCadenaSinEE", "GsDosHilos", "VU1ManoShadow", "VU1ManoBully", "GSGrabadorCompleto", "VU1Ligero", "GSTexturasPorContenido", "GSABPorPasadas", "GSABDosFormatos", "GSBorradoUnaVez", "GSTrazaDelante", "GSFranjas", "GSParesJuntos", "GSDibujoRepetido", "LineasConReloj", "UnionesSinIOP", "GIFMenosTurnos", "EventosALaLarga", "IOPEscriturasEnLinea", "VU1BanderasMuertas", "EEBloquesLargos", "EERelojEnRegistro", "VifMenosTurnos", "IOPEnTandas",
				"SonidoEnTandas", "GSVerticesUnaVez", "CpuSinTirones", "RevisionRapida", "CodigoListo", "SaltosVU1", "DiscoSinEsperas",
				"EmpujonCuadros", "TraductorSoftware", "GrabarEnOtroHilo", "GIFPiezas", "EEFuncionesMano", "GSDibujoAB", // 512 in the app: from here on
				"EventosSinPrisa", "EESemaforos", "VifBucleRapido", "VifCortesJuntos", "VU1AvisoPorPedazo", "VU1AvisosTanda",
				"VU1BanderasJustas", "VU1TresOperandos", "VU1MemoriaEnRegistro", "AprenderRitmo", "SaltoCuidaCuadros", "EESiHaceFalta", "CuadroLibre", "ResolucionCede", "EEExactoCorto", "RecogerGuiones", "EEManoCosto"};
			const bool ee = std::strstr(reason, "ee exception") != nullptr;
			const bool hang = std::strstr(reason, "hang") != nullptr;
			// 731 in the app: the game jumped to nowhere. What may run code that is no longer there, and never Modo seguro: a mod's own failure looks
			// the same (GTA IV Brasil, report F-C2E9), and it would lose every improvement for nothing.
			static constexpr const char* wild_order[] = {"RevisionRapida", "CodigoListo", "EEPilaRetornos", "EEDirecciones", "EEBloquesLargos"};
			const bool wild = std::strstr(reason, "wild jump") != nullptr;
			const char* const* order = wild ? wild_order : ee ? ee_order : hang ? hang_order : other_order;
			const size_t count = wild ? std::size(wild_order) : ee ? std::size(ee_order) : hang ? std::size(hang_order) : std::size(other_order);
			const char* next = nullptr;
			// 446 in the app: a game that ends badly with this build too gets back at once the whole list another build had left it.
			bool old_list = false;
			for (size_t i = 0; i < count && !next && !before.guard_old.empty(); i++)
			{
				if (ForjaGameProfile::GuardListHas(before.guard_old, order[i]) && ForjaGameProfile::GuardListHas(before.hidden_on, order[i]))
				{
					next = order[i];
					old_list = true;
				}
			}
			for (size_t i = 0; i < count && !next; i++)
			{
				if (before.gs_ab_passes == 5 && !std::strstr(reason, "(passes)") && std::strcmp(order[i], "GSABPorPasadas") == 0)
					continue; // 571 in the app: every game has it waiting and hardly any uses it: no suspect unless it had come on (572)
				if (!ForjaGameProfile::GuardListHas(before.guard_off, order[i]) && ForjaGameProfile::GuardListHas(before.hidden_on, order[i]))
					next = order[i];
			}
			// 518 in the app: with six of them off and it still ends badly, Modo seguro at once: the list has 48, and a game would end badly
			// that many times, slower each time. For this build only, as the list.
			if (!wild && !old_list && !before.guard_off.empty() && std::count(before.guard_off.begin(), before.guard_off.end(), ',') >= 5)
				next = nullptr;
			if (next)
			{
				const std::string list = old_list ? before.guard_old : before.guard_off.empty() ? std::string(next) : before.guard_off + "," + next;
				const bool saved = ForjaGameProfile::EditPlayer(serial, crc, [&list](INISettingsInterface& ini) {
					ini.SetStringValue("Forja", "GuardianApagadas", list.c_str());
					ini.SetIntValue("Forja", "GuardianVersion", FORJA_BUILD_NUMBER); // 445 in the app: for this build only
				});
				ProbeLog("Guardian: the last session of %s ended badly (%s): %s off for this game, one at a time (off so far: %s; saved=%d)\n",
					serial.c_str(), reason, next, list.c_str(), saved ? 1 : 0);
				s_guard_action = std::string("guardian=") + next;
			}
			else if (wild)
				ProbeLog("Guardian: the last session of %s ended badly (%s), no suspect left: nothing changed, it may be the game's own\n", serial.c_str(), reason);
			else
			{
				const bool saved = ForjaGameProfile::EditPlayer(serial, crc, [](INISettingsInterface& ini) {
					ini.SetIntValue("Forja", "ModoSeguro", 1);
					ini.SetIntValue("Forja", "ModoSeguroGuardian", FORJA_BUILD_NUMBER); // 512 in the app: for this build only
				});
				ProbeLog("Guardian: the last session of %s ended badly (%s), no suspect left: Modo seguro -> Parcial for this game (saved=%d)\n",
					serial.c_str(), reason, saved ? 1 : 0);
				s_guard_action = "guardian=ModoSeguro";
			}
		}
	}
	std::snprintf(g_forja_guard_mark, sizeof(g_forja_guard_mark), "%s", path);
}

// Forja SX2 (compilation 58): the hang log, an idea from M33's hang.log: a thread checks once a second that the game's frames
// still advance (g_FrameCount, the PS2's vsyncs). After 10 s without one while the game runs (not paused, no menu) it writes
// where the EE and the IOP were to logs/hang.log and to the session log, once per stop, so a freeze leaves something to read.
static std::atomic<bool> s_hang_watch_started{false};
static void AutotestHung(unsigned seconds); // 2026-12-22: the automatic test's step, written down as hung
static bool s_lab_channel = false; // 2026-12-22: /data/ForjaSX2/laboratorio exists and the build was made on the PC (main())
static void LabRelaunch(const char* reason);
static constexpr unsigned kAutotestHangSeconds = 60; // without frames, for AutotestHung

// 540 in the app: the silent stop. Need for Speed Most Wanted with "Plan B" (2026-12-26, the 532) stayed on one picture of the sky for 40 s: the PS2's
// clock went on, so the speed said 100 % and the log above saw nothing, and the game made no frame. Only the log: 20 s without a frame of the game
// after having made them, with where the EE was each second and how the VIF1 and the GIF were. A game may do this by itself (a still screen).
// 542 in the app: a game that stopped with the IOP in its own thread and nothing more through the SIF starts without that thread from the next time on, in
// the build that saw it. What the player chose for the thread in the game's profile rules over it.
static bool s_iop_asked = false; // 722 in the app: vm-iop-hace-falta
static std::string s_iop_stopped_path; // written before the game's first frame, by ApplyGameProfile
// 725 in the app: what the 722 found ("the IOP's thread costs this game more than it saves") is kept for its next starts, one small file a game:
// Battlefield 2 without Boost lost ~10 s of each game to find it again. Only for the same build, console speed and place, and for five sessions:
// then it is tried again, in case a light place, a hitch or a loading answered for the whole game. HangWatch writes it, never the game's threads.
struct IopCost
{
	std::mutex lock;
	std::string path; // empty: nothing is kept
	int place = -1, sessions = 0; // PS4ThreadAffinity::IopPlace, and the sessions that went by it
	bool counted = false; // this one is in `sessions` already: "Reiniciar juego" isn't another
};
static IopCost s_iop_cost;
static constexpr int kIopCostSessions = 5;

// At each game's start, after its profile, and when PCSX2 runs another one than the library said: a real disc, or a game's second one.
static void IopCostRead(const std::string& serial, u32 crc)
{
	const std::lock_guard<std::mutex> lock(s_iop_cost.lock);
	ForjaIop::g_coste_recordado.store(-1, std::memory_order_relaxed);
	ForjaIop::g_coste_decidido.store(-1, std::memory_order_relaxed);
	ForjaIop::g_coste_usado.store(false, std::memory_order_relaxed);
	s_iop_cost.path.clear();
	s_iop_cost.place = -1;
	s_iop_cost.sessions = 0;
	s_iop_cost.counted = false;
	// Nothing in "Parejo"; nor with the laboratory's vm-iop-hace-falta, that is to see it being tried.
	if (s_ps1_game || serial.empty() || crc == 0 || s_iop_asked || ForjaParejo::Pedido() || access("/data/ForjaSX2/vm-iop-memoria-no", F_OK) == 0)
		return;
	mkdir("/data/ForjaSX2/cache", 0777);
	mkdir("/data/ForjaSX2/cache/iop-coste", 0777);
	char name[192];
	std::snprintf(name, sizeof(name), "/data/ForjaSX2/cache/iop-coste/%s_%08X%s.txt", Path::SanitizeFileName(serial).c_str(), crc,
		AutotestRunning() ? ".prueba" : ""); // as LearnedRates: a test's steps don't change what the player's session starts with
	s_iop_cost.path = name;
	std::FILE* f = std::fopen(name, "r");
	if (!f)
		return;
	int build = 0, fast = 0, place = -1, sessions = 0;
	const bool read = std::fscanf(f, "iop-coste 2 %d %d %d %d", &build, &fast, &place, &sessions) == 4;
	std::fclose(f);
	if (!read || build != FORJA_BUILD_NUMBER || fast != (s_console_fast_cpu ? 1 : 0) || place < 0 || place > 63 || sessions < 0)
		return;
	if (sessions >= kIopCostSessions)
	{
		ProbeLog("IOP parallel (336): it cost more than it saved here, %d sessions ago (725): it is tried again\n", sessions);
		return;
	}
	s_iop_cost.place = place;
	s_iop_cost.sessions = sessions;
	ForjaIop::g_coste_recordado.store(place, std::memory_order_relaxed);
}

// HangWatch's thread, once a second.
static void IopCostKeep()
{
	const std::lock_guard<std::mutex> lock(s_iop_cost.lock);
	const int found = ForjaIop::g_coste_decidido.exchange(-1, std::memory_order_relaxed);
	const bool used = ForjaIop::g_coste_usado.exchange(false, std::memory_order_relaxed);
	if ((found < 0 && (!used || s_iop_cost.counted)) || s_iop_cost.path.empty())
		return;
	s_iop_cost.counted = true;
	if (found >= 0)
	{
		s_iop_cost.place = found;
		s_iop_cost.sessions = 0;
	}
	else
		s_iop_cost.sessions++;
	std::FILE* f = std::fopen(s_iop_cost.path.c_str(), "w");
	if (!f)
		return;
	std::fprintf(f, "iop-coste 2 %d %d %d %d\n", FORJA_BUILD_NUMBER, s_console_fast_cpu ? 1 : 0, s_iop_cost.place, s_iop_cost.sessions);
	std::fclose(f);
	if (found >= 0) // the game restarted from the menu: not again
		ForjaIop::g_coste_recordado.store(found, std::memory_order_relaxed);
	ProbeLog("IOP parallel (336): kept for the next starts of this game (725): core %d (place %d), %s, %d of %d sessions\n", s_iop_cost.place & 7, s_iop_cost.place,
		s_console_fast_cpu ? "2.1 GHz" : "1.6 GHz", s_iop_cost.sessions, kIopCostSessions);
}

static bool IopStoppedMark(bool write)
{
	if (s_iop_stopped_path.empty())
		return false;
	std::FILE* f = std::fopen(s_iop_stopped_path.c_str(), write ? "w" : "r");
	int build = 0;
	if (!f)
		return false;
	const bool ok = write ? std::fprintf(f, "%d\n", FORJA_BUILD_NUMBER) > 0 : std::fscanf(f, "%d", &build) == 1 && build == FORJA_BUILD_NUMBER;
	std::fclose(f);
	if (write)
		ProbeLog("IOP parallel (336): the game stopped with it: off for this game from its next start (542)\n");
	return ok;
}

extern void ForjaEscribirParada(); // Gif.cpp (621 in the app)
extern std::atomic<u32> g_forja_wild_jumps; // vtlb.cpp (731 in the app)
struct ForjaSilentStop
{
	static constexpr unsigned kSeconds = 20;
	static constexpr unsigned kNever = 45; // 621: a game that hasn't made a frame yet; the longest first load seen in the reports is 10 s
	static constexpr unsigned kNeverWild = 15; // 731: never a frame, and it jumped to where there is no code: it isn't a load
	unsigned still = 0, frames = 0;
	u32 pc[kSeconds] = {}, wild_seen = 0;
	bool made = false, told = false, marked = false, wild_mark = false;

	// 543 in the app: menu, the player has just opened the game's menu. Who sees the game stopped does it before the 20 s, and the count began again with no
	// mark left: 8 s are enough then.
	void Second(bool playing, bool menu)
	{
		if (!playing) // without frames the method is None and the FPS 0: that is what is counted here (542)
		{
			if (menu && !told && still >= 8 && (made || Wild()))
				Tell(made ? 1 : 0);
			still = frames = 0;
			return;
		}
		if (PerformanceMetrics::GetInternalFPS() >= 1.0f)
		{
			if (told)
				ProbeLog("Silent stop (540): the game makes frames again after %u s\n", still);
			if (wild_mark && g_forja_guard_mark[0])
				std::remove(g_forja_guard_mark);
			wild_mark = false;
			// 731: it went on for three seconds after the last jump: a stop of later isn't those jumps'. Counted from the jump: the FPS are those of up to
			// a second ago, and with a minute of play behind they wiped the count of the jump that had just stopped it.
			const u32 wild = g_forja_wild_jumps.load(std::memory_order_relaxed);
			frames = wild != wild_seen ? 0 : frames + 1;
			wild_seen = wild;
			if (frames >= 3 && wild != 0)
			{
				g_forja_wild_jumps.fetch_sub(wild, std::memory_order_relaxed); // not one that comes right now
				wild_seen = 0;
			}
			made = true;
			told = marked = false;
			still = 0;
			return;
		}
		frames = 0;
		if (!made) // 621 in the app: never a frame. Only the log: no mark for the IOP's thread
		{
			pc[still % kSeconds] = cpuRegs.pc;
			if (++still >= (Wild() ? kNeverWild : kNever) && !told && VMManager::GetDiscCRC() != 0)
				Tell(0);
			return;
		}
		if (still < kSeconds)
			pc[still] = cpuRegs.pc;
		if (++still == kSeconds && !told)
			Tell(2);
		else if (told && !marked && still % 5 == 0) // 543: the IOP may go quiet later
			Mark(2);
	}

	static bool Wild() { return g_forja_wild_jumps.load(std::memory_order_relaxed) >= 10; }

	void Mark(u32 windows)
	{
		if (ForjaIop::VentanasSinSif() < windows)
			return;
		marked = true;
		ForjaIop::g_dejar_marca.store(true, std::memory_order_relaxed);
	}

	void Tell(u32 windows)
	{
		told = true;
		// 731 in the app: the game jumped to nowhere and its CPU goes round in the BIOS for good (Jak X, report F-5E58: old code run again). No
		// signal nor hang: the refreshes go on. The guardian looks at what keeps translated code, at the next start.
		if (const u32 wild = g_forja_wild_jumps.load(std::memory_order_relaxed); wild >= 10 && g_forja_guard_mark[0])
		{
			wild_mark = true;
			forja_guard_mark("ee wild jump");
			ProbeLog("Silent stop (540): %u jumps of the game to where there is no code; the guardian knows (731)\n", wild);
		}
		char pcs[kSeconds * 9 + 1] = {};
		int n = 0;
		for (unsigned i = 0; i < std::min(still, kSeconds); i++)
			n += std::snprintf(pcs + n, sizeof(pcs) - n, " %07x", pc[i] & 0xfffffffu);
		ProbeLog("Silent stop (540): %s %08X, %u s without a frame of the game at %.0f %% of the speed; EE each second:%s\n", VMManager::GetDiscSerial().c_str(),
			VMManager::GetDiscCRC(), still, PerformanceMetrics::GetSpeed(), pcs);
		ProbeLog("Silent stop (540): VIF1 stat=%08x err=%08x code=%08x chcr=%08x madr=%08x qwc=%x tadr=%08x; GIF stat=%08x chcr=%08x; IOP pc=%08x\n", vif1Regs.stat._u32,
			vif1Regs.err._u32, vif1Regs.code, vif1ch.chcr._u32, vif1ch.madr, vif1ch.qwc, vif1ch.tadr, gifRegs.stat._u32, gifch.chcr._u32, psxRegs.pc);
		ForjaIop::EscribirParada(); // 542 in the app
		ForjaEscribirParada(); // 621 in the app
		if (windows)
			Mark(windows);
	}
};

static void* HangWatch(void*)
{
	pthread_setname_np(pthread_self(), "Forja hang watch");
	unsigned last_frame = 0, still = 0;
	bool reported = false;
	ForjaSilentStop silent;
	for (;;)
	{
		sleep(1);
		const bool running = VMManager::GetState() == VMState::Running && (!s_game_menu_open || s_panel_live) &&
		                     !ForjaParejo::g_esperando_red.load(std::memory_order_relaxed); // 569 in the app: it waits for another console
		const unsigned frame = g_FrameCount;
		silent.Second(running && frame != last_frame, s_game_menu_open && !s_panel_live); // 540 in the app
		if (ForjaIop::g_dejar_marca.exchange(false, std::memory_order_relaxed)) // 542 in the app
			IopStoppedMark(true);
		IopCostKeep(); // 725 in the app
		if (!running || frame != last_frame)
		{
			if (reported && running)
			{
				ProbeLog("Hang watch: frames again after %u s without one\n", still);
				// Compilation 131: the game came back (the PS4's own menu over it, a long stall): the guardian's mark goes away.
				if (g_forja_guard_mark[0])
					std::remove(g_forja_guard_mark);
			}
			last_frame = frame;
			still = 0;
			reported = false;
			continue;
		}
		if (++still < 10 || reported)
		{
			if (reported && still == kAutotestHangSeconds) // 2026-12-22: a step of the automatic test that froze
				AutotestHung(still);
			continue;
		}
		reported = true;
		forja_guard_mark(g_forja_gs_shadow_on ? "hang (GS compute shadow)" : "hang"); // compilation 131; 277: the shadow's
		ForjaSession::AddHang(); // compilation 80: the summary's "Cuelgues"
		char when[32] = "?";
		const std::time_t now = std::time(nullptr);
		std::tm local{};
		if (localtime_r(&now, &local)) // the reentrant one: the CPU thread uses localtime too
			std::strftime(when, sizeof(when), "%Y-%m-%d %H:%M:%S", &local);
		char line[400];
		std::snprintf(line, sizeof(line),
			"%s: %u s sin cuadros nuevos en %s %08X: cuadro %u, EE_PC=%08x IOP_PC=%08x EE_cycle=%llu vsyncq=%d\n",
			when, still, VMManager::GetDiscSerial().c_str(), VMManager::GetDiscCRC(), frame, cpuRegs.pc,
			psxRegs.pc, static_cast<unsigned long long>(cpuRegs.cycle), MTGS::GetCurrentVsyncQueueSize());
		ProbeLog("Hang watch: %s", line);
		char state[400];
		MTGS::ForjaHangState(state, sizeof(state)); // 356: what the GS, its front and the VU1 were waiting for
		ProbeLog("Hang watch: %s\n", state);
		if (std::FILE* file = std::fopen("/data/ForjaSX2/logs/hang.log", "a"))
		{
			std::fprintf(file, "%s%s\n", line, state); // 731: only the second one got there, without the game nor where its CPUs were
			std::fclose(file);
		}
	}
	return nullptr;
}

static void StartHangWatch()
{
	if (s_hang_watch_started.exchange(true))
		return;
	// Compilation 59: a stack of its own (it only reads a few numbers), so it does not take the default one's memory.
	pthread_t thread{};
	pthread_attr_t attr;
	int result = pthread_attr_init(&attr);
	if (result == 0)
	{
		pthread_attr_setstacksize(&attr, 128 * 1024);
		pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
		result = pthread_create(&thread, &attr, HangWatch, nullptr);
		pthread_attr_destroy(&attr);
	}
	if (result != 0)
	{
		s_hang_watch_started.store(false);
		ProbeLog("Hang watch: the thread could not start (error %d)\n", result);
	}
}


// Forja SX2 (compilation 44): the VU1 filter (MTVU.cpp), an effects lab for any game. The menu offers the VU1's costliest programs
// of the last seconds (and those already left out); X leaves one out or brings it back, and the list goes in the player's profile
// ([Forja] VU1Quitar, start addresses in hex). A program that draws an effect, a shadow or the far scenery can be left out to
// save its VU1 time: what it drew isn't drawn. One the game needs (its main 3D) leaves the screen empty: X again brings it back.
extern std::atomic<u32> g_forja_vu1_skip[64];
extern std::atomic<u32> g_forja_vu1_top[8];
extern std::atomic<u32> g_forja_vu1_top_count;
static std::vector<u32> s_vu1_candidates; // programs (start address / 8)
static std::vector<u32> s_vu1_shares;     // their share of the VU1's time, in permille (0 for one already left out)
static unsigned s_vu1_index = 0;

static bool Vu1Skipped(u32 program)
{
	return ((g_forja_vu1_skip[(program & 2047) >> 5].load(std::memory_order_relaxed) >> (program & 31)) & 1) != 0;
}

static void SetVu1Skipped(u32 program, bool skip)
{
	const u32 bit = 1u << (program & 31);
	if (skip)
		g_forja_vu1_skip[(program & 2047) >> 5].fetch_or(bit, std::memory_order_relaxed);
	else
		g_forja_vu1_skip[(program & 2047) >> 5].fetch_and(~bit, std::memory_order_relaxed);
}

static std::string Vu1SkipList()
{
	std::string list;
	for (u32 program = 0; program < 2048; program++)
	{
		if (!Vu1Skipped(program))
			continue;
		char text[16];
		std::snprintf(text, sizeof(text), "%s%04x", list.empty() ? "" : ",", program * 8);
		list += text;
	}
	return list;
}

static void ApplyVu1SkipList(const std::string& list)
{
	for (auto& word : g_forja_vu1_skip)
		word.store(0, std::memory_order_relaxed);
	const char* p = list.c_str();
	while (*p)
	{
		char* end = nullptr;
		const unsigned long start = std::strtoul(p, &end, 16);
		if (end == p)
		{
			++p;
			continue;
		}
		if (start < 0x4000 && (start & 7) == 0)
			SetVu1Skipped(static_cast<u32>(start / 8), true);
		p = end;
	}
}

static void PublishVu1FilterText()
{
	using ForjaLang::T;
	if (s_vu1_candidates.empty())
	{
		PS4GameMenu::SetRowText(PS4GameMenu::ROW_VU1_FILTER, T("Filtro VU1:  sin datos todavía"),
			T("Juega unos segundos: el medidor del VU1 lista sus programas más costosos y aquí los apagas uno por uno (experimental)"));
		return;
	}
	const u32 program = s_vu1_candidates[s_vu1_index];
	const bool skipped = Vu1Skipped(program);
	char label[512];
	std::snprintf(label, sizeof(label), ForjaLang::TF("Filtro VU1 %u de %zu:  < programa %04x · %.1f %% >  %s"), s_vu1_index + 1,
		s_vu1_candidates.size(), program * 8, s_vu1_shares[s_vu1_index] / 10.0, skipped ? T("QUITADO") : T("Activo"));
	PS4GameMenu::SetRowText(PS4GameMenu::ROW_VU1_FILTER, label,
		skipped ? T("No se dibuja lo que hace este programa. X lo devuelve; Cuadrado devuelve todos. Se guarda para este juego") :
				  T("X lo apaga: mira qué deja de verse y cuánto sube la velocidad (experimental). Se guarda para este juego"));
}

static void ReloadVu1Filter()
{
	const u32 previous = s_vu1_candidates.empty() ? ~0u : s_vu1_candidates[s_vu1_index];
	s_vu1_candidates.clear();
	s_vu1_shares.clear();
	const u32 count = std::min(g_forja_vu1_top_count.load(std::memory_order_acquire), 8u);
	for (u32 k = 0; k < count; k++)
	{
		const u32 entry = g_forja_vu1_top[k].load(std::memory_order_relaxed);
		s_vu1_candidates.push_back(entry >> 16);
		s_vu1_shares.push_back(entry & 0xffff);
	}
	for (u32 program = 0; program < 2048; program++)
	{
		if (Vu1Skipped(program) && std::find(s_vu1_candidates.begin(), s_vu1_candidates.end(), program) == s_vu1_candidates.end())
		{
			s_vu1_candidates.push_back(program);
			s_vu1_shares.push_back(0);
		}
	}
	const auto again = std::find(s_vu1_candidates.begin(), s_vu1_candidates.end(), previous);
	s_vu1_index = again != s_vu1_candidates.end() ? static_cast<unsigned>(again - s_vu1_candidates.begin()) : 0u;
	PublishVu1FilterText();
}

static void ToggleVu1Program()
{
	if (s_vu1_candidates.empty())
		return;
	const u32 program = s_vu1_candidates[s_vu1_index];
	const bool skip = !Vu1Skipped(program);
	SetVu1Skipped(program, skip);
	const std::string list = Vu1SkipList();
	SavePlayerProfile("VU1 filter", [list](INISettingsInterface& ini) { ini.SetStringValue("Forja", "VU1Quitar", list.c_str()); }, false);
	ProbeLog("VU1 filter: program %04x %s; left out now: [%s]\n", program * 8, skip ? "left out" : "back", list.c_str());
	PublishVu1FilterText();
}

// Compilation 52: Cuadrado on the row: every program back at once.
static void BringBackVu1Programs()
{
	for (auto& word : g_forja_vu1_skip)
		word.store(0, std::memory_order_relaxed);
	SavePlayerProfile("VU1 filter", [](INISettingsInterface& ini) { ini.SetStringValue("Forja", "VU1Quitar", ""); }, false);
	ProbeLog("VU1 filter: every program back\n");
	ReloadVu1Filter();
}

// Forja SX2 (compilation 51): the GS filter (GSRendererHW.cpp), the VU1 filter's twin for the games the GS holds back. The menu
// offers the GS's eight costliest groups of draws of the last seconds (and those already left out); X leaves one out or brings
// it back, and the list goes in the player's profile ([Forja] GSQuitar, the groups' keys in hex). A group that draws an effect
// (a glow, an aura, a shadow) can be left out to save its GS time; one with the main picture leaves the screen wrong, and X
// brings it back. Dragon Ball Z Budokai Tenkaichi 4 is held back by its ~2,150 draws a frame, not by its VU1.
// Compilation 54: 64-bit keys with the texture's format and size (GSRendererHW.cpp has the layout); keys of builds 51-53 have
// no bit 63 and are dropped when a profile is read.
extern std::atomic<u64> g_forja_gs_filter[16];
extern std::atomic<u32> g_forja_gs_filter_count;
extern std::atomic<u64> g_forja_gs_top[8];
extern std::atomic<u32> g_forja_gs_top_info[8];
extern std::atomic<u32> g_forja_gs_top_count;
static constexpr u64 GS_KEY_MARK = u64{1} << 63;
static std::vector<u64> s_gs_filter_keys; // the groups left out (16 at most)
static std::vector<u64> s_gs_candidates;  // the menu's groups, in their places
static std::vector<u32> s_gs_infos;       // their share in permille << 16 | draws a second
static unsigned s_gs_index = 0;
// Compilation 52: each group's last measure, kept for the ones left out (the GS doesn't time what it doesn't draw).
static std::vector<std::pair<u64, u32>> s_gs_known;

static u32 GsKnownInfo(u64 key)
{
	for (const auto& [known, info] : s_gs_known)
	{
		if (known == key)
			return info;
	}
	return 0;
}

static void GsRemember(u64 key, u32 info)
{
	for (auto& [known, known_info] : s_gs_known)
	{
		if (known == key)
		{
			known_info = info;
			return;
		}
	}
	s_gs_known.emplace_back(key, info);
}

static bool GsFiltered(u64 key)
{
	return std::find(s_gs_filter_keys.begin(), s_gs_filter_keys.end(), key) != s_gs_filter_keys.end();
}

// The GS thread reads the count and then the keys, so the count is 0 while they change.
static void PublishGsFilter()
{
	g_forja_gs_filter_count.store(0, std::memory_order_release);
	const u32 count = static_cast<u32>(std::min<size_t>(s_gs_filter_keys.size(), 16));
	for (u32 i = 0; i < count; i++)
		g_forja_gs_filter[i].store(s_gs_filter_keys[i], std::memory_order_relaxed);
	g_forja_gs_filter_count.store(count, std::memory_order_release);
}

static std::string GsFilterList()
{
	std::string list;
	for (const u64 key : s_gs_filter_keys)
	{
		char text[24];
		std::snprintf(text, sizeof(text), "%s%llx", list.empty() ? "" : ",", static_cast<unsigned long long>(key));
		list += text;
	}
	return list;
}

static void ApplyGsFilterList(const std::string& list)
{
	s_gs_filter_keys.clear();
	const char* p = list.c_str();
	while (*p)
	{
		char* end = nullptr;
		const unsigned long long key = std::strtoull(p, &end, 16);
		if (end == p)
		{
			++p;
			continue;
		}
		if ((key & GS_KEY_MARK) != 0 && s_gs_filter_keys.size() < 16 && !GsFiltered(key))
			s_gs_filter_keys.push_back(key);
		p = end;
	}
	PublishGsFilter();
}

// "En la pantalla con la textura 03d40 (256x256, 256 colores), triángulos transparentes" (GS block addresses).
// 2026-10-19: in the library's language for the menu; the log keeps the Spanish (translated = false).
static std::string GsGroupText(u64 key, bool translated = true)
{
	const auto tr = [translated](const char* text) { return translated ? ForjaLang::T(text) : text; };
	const auto trf = [translated](const char* text) { return translated ? ForjaLang::TF(text) : text; };
	static constexpr const char* prims[] = {N_("puntos"), N_("líneas"), N_("triángulos"), N_("sprites")};
	const u32 fbp = static_cast<u32>(key >> 31) & 0x1ffu;
	const u32 tbp = static_cast<u32>(key >> 17) & 0x3fffu;
	const u32 psm = static_cast<u32>(key >> 11) & 0x3fu;
	const u32 tw = static_cast<u32>(key >> 7) & 0xfu, th = static_cast<u32>(key >> 3) & 0xfu;
	const char* prim = tr(prims[(key >> 1) & 3u]);
	const char* blend = (key & 1u) ? tr(N_(" transparentes")) : "";
	char where[128];
	std::snprintf(where, sizeof(where), "%s", tr(N_("En la pantalla"))); // compilation 52: the framebuffers the TV shows
	if (fbp != 0x1ffu)
		std::snprintf(where, sizeof(where), trf(N_("En %05x")), fbp << 5);
	char text[512];
	if (tbp == 0x3fffu)
	{
		std::snprintf(text, sizeof(text), trf(N_("%s sin textura, %s%s")), where, prim, blend);
		return text;
	}
	// The texture's colours: 4- and 8-bit ones are palettes, the others full colour or a depth buffer read as a texture.
	const char* colours = (psm == 0x14 || psm == 0x24 || psm == 0x2c) ? tr(N_("16 colores")) :
	                      (psm == 0x13 || psm == 0x1b)                ? tr(N_("256 colores")) :
	                      (psm >= 0x30)                               ? tr(N_("profundidad")) : tr(N_("color"));
	std::snprintf(text, sizeof(text), trf(N_("%s con la textura %05x (%ux%u, %s), %s%s")), where, tbp, 1u << tw, 1u << th, colours,
		prim, blend);
	return text;
}

static void PublishGsFilterText()
{
	using ForjaLang::T;
	using ForjaLang::TF;
	if (s_gs_candidates.empty())
	{
		PS4GameMenu::SetRowText(PS4GameMenu::ROW_GS_FILTER, T("Filtro GS:  sin datos todavía"),
			T("Juega unos segundos: el GS lista sus grupos de dibujos más costosos y aquí los apagas uno por uno (experimental)"));
		return;
	}
	const u64 key = s_gs_candidates[s_gs_index];
	const bool skipped = GsFiltered(key);
	const u32 info = s_gs_infos[s_gs_index];
	char label[512];
	if (skipped && info == 0)
		std::snprintf(label, sizeof(label), TF("Filtro GS %u de %zu:  < grupo quitado >  QUITADO"), s_gs_index + 1, s_gs_candidates.size());
	else if (skipped)
		std::snprintf(label, sizeof(label), TF("Filtro GS %u de %zu:  < era el %.1f %% del GS · %u dibujos/s >  QUITADO"), s_gs_index + 1,
			s_gs_candidates.size(), (info >> 16) / 10.0, info & 0xffffu);
	else
		std::snprintf(label, sizeof(label), TF("Filtro GS %u de %zu:  < %.1f %% del GS · %u dibujos/s >  Activo"), s_gs_index + 1,
			s_gs_candidates.size(), (info >> 16) / 10.0, info & 0xffffu);
	PS4GameMenu::SetRowText(PS4GameMenu::ROW_GS_FILTER, label,
		GsGroupText(key) + (skipped ? T(": no se dibuja. X lo devuelve; Cuadrado devuelve todos") :
									  T(". X lo apaga: mira qué deja de verse")));
}

// Compilation 54: the list keeps its places while a game runs. Builds 52-53 sorted it again by the last measure each time the
// menu opened, and two groups that cost about the same swapped places: in God of War II (2026-10-18) "the 2" left out what
// had been "the 1". Now a group stays where it first showed; one that no longer costs much gives its place to the next
// costliest; a group left out keeps its place; new ones go at the end while fewer than 8 are on.
static void ResetGsFilterList()
{
	s_gs_candidates.clear();
	s_gs_infos.clear();
	s_gs_known.clear();
	s_gs_index = 0;
}

static void ReloadGsFilter()
{
	const u64 previous = s_gs_candidates.empty() ? 0 : s_gs_candidates[s_gs_index];
	std::vector<std::pair<u64, u32>> measured; // costliest first, the ones still on
	const u32 count = std::min(g_forja_gs_top_count.load(std::memory_order_acquire), 8u);
	for (u32 k = 0; k < count; k++)
	{
		const u64 key = g_forja_gs_top[k].load(std::memory_order_relaxed);
		const u32 info = g_forja_gs_top_info[k].load(std::memory_order_relaxed);
		if (GsFiltered(key))
			continue; // still measured from before it was left out: its last measure is kept
		GsRemember(key, info);
		measured.emplace_back(key, info);
	}
	const auto take_measured = [&](u64 key) {
		for (auto it = measured.begin(); it != measured.end(); ++it)
		{
			if (it->first == key)
			{
				const u32 info = it->second;
				measured.erase(it);
				return info;
			}
		}
		return u32{0};
	};
	// Places already in the list: a group left out stays, one measured again gets its new measure, the others free their place
	// for the next costliest one measured now.
	std::vector<bool> free_place(s_gs_candidates.size(), false);
	for (size_t i = 0; i < s_gs_candidates.size(); i++)
	{
		const u64 key = s_gs_candidates[i];
		if (GsFiltered(key))
			s_gs_infos[i] = GsKnownInfo(key);
		else if (const u32 info = take_measured(key))
			s_gs_infos[i] = info;
		else
			free_place[i] = true;
	}
	for (size_t i = 0; i < s_gs_candidates.size(); i++)
	{
		if (!free_place[i] || measured.empty())
			continue;
		s_gs_candidates[i] = measured.front().first;
		s_gs_infos[i] = measured.front().second;
		measured.erase(measured.begin());
		free_place[i] = false;
	}
	// Compilation 56: a place nobody new takes keeps its group (with its last measure) instead of closing up: in build 54 the
	// ones after it moved up one, and Dragon Ball's "sin textura" sprites, left out as the 6, came back as the 5 (2026-10-19).
	size_t on = 0;
	for (const u64 key : s_gs_candidates)
		on += GsFiltered(key) ? 0 : 1;
	for (const auto& [key, info] : measured)
	{
		if (on >= 8)
			break;
		s_gs_candidates.push_back(key);
		s_gs_infos.push_back(info);
		on++;
	}
	// Groups left out that aren't listed yet (from the player's profile, at the game's start).
	for (const u64 key : s_gs_filter_keys)
	{
		if (std::find(s_gs_candidates.begin(), s_gs_candidates.end(), key) == s_gs_candidates.end())
		{
			s_gs_candidates.push_back(key);
			s_gs_infos.push_back(GsKnownInfo(key));
		}
	}
	const auto again = std::find(s_gs_candidates.begin(), s_gs_candidates.end(), previous);
	s_gs_index = again != s_gs_candidates.end() ? static_cast<unsigned>(again - s_gs_candidates.begin()) : 0u;
	PublishGsFilterText();
}

// Compilation 52: Cuadrado on the row: every group back at once.
static void BringBackGsGroups()
{
	if (s_gs_filter_keys.empty())
		return;
	s_gs_filter_keys.clear();
	PublishGsFilter();
	SavePlayerProfile("GS filter", [](INISettingsInterface& ini) { ini.SetStringValue("Forja", "GSQuitar", ""); }, false);
	ProbeLog("GS filter: every group back\n");
	ReloadGsFilter();
}

static void ToggleGsGroup()
{
	if (s_gs_candidates.empty())
		return;
	const u64 key = s_gs_candidates[s_gs_index];
	const bool skip = !GsFiltered(key);
	if (skip && s_gs_filter_keys.size() >= 16)
		return;
	if (skip)
		s_gs_filter_keys.push_back(key);
	else
		s_gs_filter_keys.erase(std::remove(s_gs_filter_keys.begin(), s_gs_filter_keys.end(), key), s_gs_filter_keys.end());
	PublishGsFilter();
	const std::string list = GsFilterList();
	SavePlayerProfile("GS filter", [list](INISettingsInterface& ini) { ini.SetStringValue("Forja", "GSQuitar", list.c_str()); }, false);
	ProbeLog("GS filter: group %u %llx (%s) %s; left out now: [%s]\n", s_gs_index + 1, static_cast<unsigned long long>(key),
		GsGroupText(key, false).c_str(), skip ? "left out" : "back", list.c_str());
	PublishGsFilterText();
}

// Forja SX2 (compilation 44): HD texture packs, PCSX2's texture replacements: /data/ForjaSX2/textures/<SERIAL>/replacements.
// 625 in the app (the players, 2026-12-31): in L3+R3 > Imagen, No or Sí, with how many images there are for this game and where they go. What can
// be in memory at once, and what happens with a pack that doesn't fit: pcsx2/GS/Renderers/HW/ForjaTexturas.h.
// (s_game_textures is declared with s_game_sharpness, which ReadGameResolution fills too.)
static ForjaTexturas::Count s_texture_pack; // the running game's, counted when the menu opens
static std::string s_texture_folder; // empty: no folder for this game

static bool TexturePacksOff()
{
	return s_ps1_game || access("/data/ForjaSX2/vm-texturas-no", F_OK) == 0;
}

static void PublishTexturesText()
{
	using ForjaLang::T;
	using ForjaLang::TF;
	const std::string serial = VMManager::GetDiscSerial();
	const std::string where = serial.empty() ? std::string("<SERIAL>") : serial;
	const bool on = s_game_textures != 0;
	std::string text;
	if (TexturePacksOff())
		text = T("Los paquetes de texturas son solo para los juegos de PS2");
	else if (s_texture_folder.empty())
		text = ForjaLang::F(TF("No hay paquete para este juego. Cópialo por FTP a /data/ForjaSX2/textures/%s/replacements y vuelve a abrir este menú"), where.c_str());
	else if (s_texture_pack.usable == 0)
		text = ForjaLang::F(TF("La carpeta de %s está, pero ninguna de sus %u imágenes sirve: tienen que ser las de un paquete para PCSX2, PNG o DDS, con su nombre original"),
			where.c_str(), s_texture_pack.files);
	else if (!on)
		text = ForjaLang::F(TF("%u imágenes encontradas en textures/%s. X para ponerlas. Usan memoria y pueden costar FPS"), s_texture_pack.usable, where.c_str());
	else if (const u32 out = ForjaTexturas::g_state.no_room.load(std::memory_order_relaxed) + ForjaTexturas::g_state.too_big.load(std::memory_order_relaxed); out != 0)
		text = ForjaLang::F(TF("El paquete no cabe entero en la memoria de la PS4: %u imágenes quedaron como en el juego original. Prueba uno más liviano"),
			std::min(out, s_texture_pack.usable)); // one the game lets go and uses again is counted again
	else
		text = ForjaLang::F(TF("%u imágenes encontradas, %u puestas ya. Cada una entra cuando el juego la usa por primera vez"), s_texture_pack.usable,
			std::min(ForjaTexturas::g_state.shown.load(std::memory_order_relaxed), s_texture_pack.usable));
	PS4GameMenu::SetRowText(PS4GameMenu::ROW_TEXTURES, ForjaLang::F(TF("Paquete de texturas:  < %s >"), on ? T("Sí") : T("No")), text);
}

// The menu opened: the pack of the running game, which may have just been copied. A game without a folder costs one look.
// Packs of thousands of files take a while to go over: such a one is counted again only when it is turned on.
static void ReloadTexturePack(bool again)
{
	static double s_took = 0.0;
	std::string folder = TexturePacksOff() ? std::string() : ForjaTexturas::PackFolder(EmuFolders::Textures, VMManager::GetDiscSerial());
	if (again || folder != s_texture_folder || s_took < 0.05)
	{
		const double from = s_run_timer.GetTimeSeconds();
		s_texture_pack = ForjaTexturas::CountPack(folder);
		s_took = s_run_timer.GetTimeSeconds() - from;
	}
	s_texture_folder = std::move(folder);
	if (!s_texture_folder.empty())
		ProbeLog("Texture pack (625): %u usable of %u images (%.0f ms) in %s; on=%u shown=%u failed=%u too_big=%u no_room=%u gpu=%llu MB\n", s_texture_pack.usable,
			s_texture_pack.files, s_took * 1000.0, s_texture_folder.c_str(), s_game_textures, ForjaTexturas::g_state.shown.load(std::memory_order_relaxed),
			ForjaTexturas::g_state.failed.load(std::memory_order_relaxed), ForjaTexturas::g_state.too_big.load(std::memory_order_relaxed),
			ForjaTexturas::g_state.no_room.load(std::memory_order_relaxed),
			static_cast<unsigned long long>(ForjaTexturas::g_state.gpu_bytes.load(std::memory_order_relaxed) / ForjaTexturas::MB));
	PublishTexturesText();
}

static void ApplyGameTextures(bool on)
{
	// Compilation 59: it only turns on with a pack for this game (VMManager.cpp, LoadCoreSettings).
	if (on)
		ReloadTexturePack(true);
	if (on && s_texture_pack.usable == 0)
		return; // the row says why
	s_game_textures = on ? 1 : 0;
	EmuConfig.GS.LoadTextureReplacements = on;
	EmuConfig.GS.LoadTextureReplacementsAsync = true;
	EmuConfig.GS.PrecacheTextureReplacements = false;
	MTGS::ApplySettings();
	MTGS::WaitGS(false, false, false);
	SavePlayerProfile("HD textures", [on](INISettingsInterface& ini) {
		if (on)
			ini.SetBoolValue("EmuCore/GS", "LoadTextureReplacements", true);
		else
			ini.DeleteValue("EmuCore/GS", "LoadTextureReplacements");
		ini.DeleteValue("EmuCore/GS", "PrecacheTextureReplacements");
	}, false);
	ProbeLog("HD textures: %u\n", s_game_textures);
	PublishTexturesText();
}

// Once a session: a pack that doesn't fit is told, instead of leaving the player to wonder why half of the game is new. CPU thread, every poll.
static void TellTexturePackFull()
{
	static bool told = false;
	if (told || !s_game_textures || ForjaTexturas::g_state.no_room.load(std::memory_order_relaxed) == 0)
		return;
	told = true;
	ForjaNotify(ForjaLang::T("El paquete de texturas no cabe entero en la memoria: algunas quedan como en el juego original"));
	ProbeLog("Texture pack (625): full, shown=%u no_room=%u gpu=%llu MB\n", ForjaTexturas::g_state.shown.load(std::memory_order_relaxed),
		ForjaTexturas::g_state.no_room.load(std::memory_order_relaxed),
		static_cast<unsigned long long>(ForjaTexturas::g_state.gpu_bytes.load(std::memory_order_relaxed) / ForjaTexturas::MB));
}

// Compilation 61: X on "Ajustes recomendados" fetches them and uses them at once (Joseph, 2026-10-20: "yo aplasto eso y me
// configuro a la mejor versión que hemos probado"). Until 60 it only fetched them, for the next start, under the player's own
// file, which won key by key: nothing changed. s_recommended_wait_since: when X asked (0 = not waiting); VMHostPoll uses them
// once the download ends. s_recommended_applied: the row says so until the menu opens again.
static double s_recommended_wait_since = 0.0;
static bool s_recommended_applied = false;

// Forja SX2 (compilation 44): where the game's recommended settings come from: the settings center (fetched from GitHub,
// PatchDownload.cpp), the package, or none. X fetches them again now.
static void PublishRecommendedText(bool fetching = false)
{
	const std::string serial = VMManager::GetDiscSerial();
	const std::string center = Path::Combine(EmuFolders::DataRoot, "centro/perfiles/" + serial + ".ini");
	const std::string package = Path::Combine(EmuFolders::Resources, "perfiles/" + serial + ".ini");
	using ForjaLang::T;
	struct stat info{};
	char label[512];
	if (fetching)
		std::snprintf(label, sizeof(label), "%s", T("Ajustes recomendados:  buscando en GitHub..."));
	else if (s_recommended_applied)
		std::snprintf(label, sizeof(label), "%s", T("Ajustes recomendados:  aplicados ahora"));
	else if (!serial.empty() && stat(center.c_str(), &info) == 0)
	{
		char date[32] = "?";
		const std::time_t when = info.st_mtime;
		if (const std::tm* tm = std::localtime(&when))
			std::strftime(date, sizeof(date), "%d/%m %H:%M", tm);
		std::snprintf(label, sizeof(label), ForjaLang::TF("Ajustes recomendados:  del centro (GitHub), %s"), date);
	}
	else if (!serial.empty() && FileSystem::FileExists(package.c_str()))
		std::snprintf(label, sizeof(label), "%s", T("Ajustes recomendados:  del PKG"));
	else
		std::snprintf(label, sizeof(label), "%s", T("Ajustes recomendados:  ninguno para este juego"));
	const std::string mine = ForjaGameProfile::PlayerPath(serial, VMManager::GetDiscCRC());
	PS4GameMenu::SetRowText(PS4GameMenu::ROW_RECOMMENDED, label,
		!mine.empty() && FileSystem::FileExists((mine + ".bak").c_str()) ? // PlayerCopyBack
			T("Cuadrado: volver a los ajustes que tenías antes, si te iba mejor. X: traer otra vez los recomendados de GitHub") :
			T("X: traer de GitHub los mejores ajustes probados y usarlos ya. Los tuyos quedan en una copia; la resolución no cambia"));
}

// Forja SX2 (compilation 44): the other discs of a game of several, as Dolphin for PS4 changes them (v04.13). Its files sit
// together in roms/ named "<game> (Disco 1).iso", "(Disc 2)", "CD 3"...: the same name before the word and another number.
static std::vector<std::string> s_disc_paths;
static unsigned s_disc_index = 0;

static std::pair<std::string, int> DiscKey(std::string name)
{
	std::string lower = name;
	std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
	for (const char* word : {"disco", "disc", "cd", "dvd"})
	{
		const size_t at = lower.rfind(word);
		if (at == std::string::npos)
			continue;
		size_t digit = at + std::strlen(word);
		while (digit < lower.size() && (lower[digit] == ' ' || lower[digit] == '_' || lower[digit] == '-' || lower[digit] == '.'))
			digit++;
		if (digit < lower.size() && lower[digit] >= '1' && lower[digit] <= '9')
		{
			std::string prefix = lower.substr(0, at);
			while (!prefix.empty() && (prefix.back() == ' ' || prefix.back() == '(' || prefix.back() == '[' || prefix.back() == '-' ||
										  prefix.back() == '_'))
				prefix.pop_back();
			return {prefix, lower[digit] - '0'};
		}
	}
	return {std::string(), 0};
}

static void PublishDiscText()
{
	using ForjaLang::T;
	if (s_disc_paths.size() < 2)
	{
		PS4GameMenu::SetRowText(PS4GameMenu::ROW_CHANGE_DISC, T("Cambiar disco:  este juego tiene un solo disco"),
			T("Para juegos de varios discos: ponlos en roms/ como \"Juego (Disco 1).iso\", \"Juego (Disco 2).iso\"..."));
		return;
	}
	const int number = DiscKey(std::string(Path::GetFileName(s_disc_paths[s_disc_index]))).second;
	const bool current = s_disc_paths[s_disc_index] == s_selected_game;
	char label[512];
	std::snprintf(label, sizeof(label), ForjaLang::TF("Cambiar disco:  < Disco %d de %zu >%s"), number, s_disc_paths.size(),
		current ? T("  (puesto)") : "");
	PS4GameMenu::SetRowText(PS4GameMenu::ROW_CHANGE_DISC, label,
		T("X: cambia al disco elegido, como abrir la bandeja de la PS2 y meter otro. Hazlo cuando el juego lo pida"));
}

static void ReloadDiscList()
{
	s_disc_paths.clear();
	s_disc_index = 0;
	const auto key = DiscKey(std::string(Path::GetFileName(s_selected_game)));
	if (key.second != 0)
	{
		FileSystem::FindResultsArray files;
		FileSystem::FindFiles(std::string(Path::GetDirectory(s_selected_game)).c_str(), "*", FILESYSTEM_FIND_FILES, &files);
		std::vector<std::pair<int, std::string>> discs;
		for (const FILESYSTEM_FIND_DATA& file : files)
		{
			const auto other = DiscKey(std::string(Path::GetFileName(file.FileName)));
			if (other.second != 0 && other.first == key.first)
				discs.emplace_back(other.second, file.FileName);
		}
		std::sort(discs.begin(), discs.end());
		for (const auto& disc : discs)
		{
			if (disc.second == s_selected_game)
				s_disc_index = static_cast<unsigned>(s_disc_paths.size());
			s_disc_paths.push_back(disc.second);
		}
	}
	PublishDiscText();
}

static void TimerToDisc(const std::string& path); // 723 in the app
static void ChangeToSelectedDisc()
{
	if (s_disc_paths.size() < 2 || s_disc_paths[s_disc_index] == s_selected_game)
		return;
	const std::string path = s_disc_paths[s_disc_index];
	TimerToDisc(path);
	const bool changed = VMManager::ChangeDisc(CDVD_SourceType::Iso, path);
	ProbeLog("Change disc: %s %s\n", path.c_str(), changed ? "in" : "FAILED");
	if (changed)
		s_selected_game = path;
	PublishDiscText();
}

// Forja SX2 (compilation 44): the settings the game runs with now, for the session's analysis (the log said the EE rate only
// when it changed, so where a session started was a guess).
static bool Vu1FastOn(); // compilation 126
static void LogGameSettings(const char* why)
{
	ProbeLog("Game settings (%s): ee_rate=%d frame_gen=%d upscale=%u sharpness=%u hd_textures=%u vu1_left_out=[%s] gs_skip=%d "
			 "gs_left_out=[%s] huellas=[%s] draw_thread=%d sw_jit=%d fpu_full=%d iop_fast=%d iop_sleep=%d skip_auto_fine=%d cpu_auto_up=%d fast_code=%d vu1_fast=%d effects_ahead=%d skip_repeats=%d cpu_seamless=%d disc_no_wait=%d safe_mode=%d skip_mode=%d code_ahead=%d vu_jumps=%d frame_push=%d fg_margin=%d\n", why,
		static_cast<int>(EmuConfig.Speedhacks.EECycleRate), !g_orbis_fg_wanted ? 0 : s_fg_cap ? 3 : g_orbis_fg_fluid ? 2 : 1, s_game_upscale,
		s_game_sharpness, s_game_textures, Vu1SkipList().c_str(), s_gs_skip_mode, GsFilterList().c_str(), RulesOnList().c_str(),
		s_draw_thread ? 1 : 0, s_sw_jit ? 1 : 0, EmuConfig.Cpu.Recompiler.fpuFullMode ? 1 : 0, s_iop_fast ? 1 : 0, s_iop_sleep_game ? 1 : 0,
		s_skip_auto_fine ? 1 : 0, s_cpu_auto_up ? 1 : 0, g_ps4_skip_smc_checks ? 1 : 0, Vu1FastOn() ? 1 : 0, s_effects_ahead_game ? 1 : 0,
		EmuConfig.GS.SkipDuplicateFrames ? 1 : 0, s_cpu_seamless_game ? 1 : 0, s_disc_no_wait_game ? 1 : 0, s_safe_mode,
		static_cast<int>(EmuConfig.Speedhacks.EECycleSkipAuto), s_code_ahead_game ? 1 : 0, s_vu_jumps_game ? 1 : 0, s_frame_push ? 1 : 0,
		s_fg_margin ? 1 : 0);
}

// Compilation 76: two rows say so when their Auto can do nothing in this game, in place of their usual line (GameMenu.cpp's
// own text comes back when it can again). Saltar cuadros: UpdateGsSkip found nothing to leave out. CPU automático: it only
// lowers the PS2 CPU down to its floor, and the game's own is already there or lower (on 2026-10-23 it did nothing in any of
// five games, all at 27-31 % with floors of 27 % or 50 %, while the row said "Hasta 50 %").
static int EERatePercent(int rate);
static bool HighCpuAllowed() // 628 in the app
{
	return access("/data/ForjaSX2/vm-cpu-alta-no", F_OK) != 0;
}

static bool CpuAutoIdle()
{
	return s_cpu_auto_floor != 0 && s_cpu_auto_steps == 0 && s_game_ee_rate <= s_cpu_auto_floor;
}

static void PublishAutoNotes()
{
	using ForjaLang::T;
	using ForjaLang::TF;
	char label[256];
	if (s_gs_skip_mode == 1 && s_gs_skip_useless)
	{
		std::snprintf(label, sizeof(label), TF("Saltar cuadros (GS):  < %s >"), T("Auto"));
		PS4GameMenu::SetRowText(PS4GameMenu::ROW_GS_SKIP, label,
			T("Auto se apagó: este juego dibuja su imagen aparte y después la copia a la pantalla, así que no hay cuadros que saltar  ·  ahora: dibuja todos"));
	}
	else
		PS4GameMenu::SetRowText(PS4GameMenu::ROW_GS_SKIP, "", "");
	if (CpuAutoIdle())
	{
		// GameMenu.cpp's names for the row's values.
		static constexpr const char* names[] = {N_("No"), N_("Hasta 75 %"), N_("Hasta 60 %"), N_("Hasta 50 %"), N_("Hasta 36 % (exp.)"),
			N_("Hasta 31 % (exp.)"), N_("Hasta 27 % (exp.)")};
		std::snprintf(label, sizeof(label), TF("CPU automático:  < %s >"), T(names[std::clamp(-s_cpu_auto_floor, 0, 6)]));
		char description[512];
		std::snprintf(description, sizeof(description),
			TF("No actúa: el CPU de la PS2 de este juego (%d %%) ya está igual o más bajo. Elige un límite más bajo o sube el CPU de la PS2"),
			EERatePercent(s_game_ee_rate));
		PS4GameMenu::SetRowText(PS4GameMenu::ROW_CPU_AUTO, label, description);
	}
	else
		PS4GameMenu::SetRowText(PS4GameMenu::ROW_CPU_AUTO, "", "");
}

// Compilation 82: whether the running game draws its crowd in software (the GameDB's GSC_GuitarHero, render fixes on).
static bool GameDrawsCrowdInSoftware()
{
	static const s16 guitar_hero = GSLookupGetSkipCountFunctionId("GSC_GuitarHero");
	return guitar_hero >= 0 && EmuConfig.GS.GetSkipCountFunctionId == guitar_hero && !EmuConfig.GS.UserHacks_DisableRenderFixes;
}

// Compilation 100: "Salto de ciclo" (EECycleSkip): each VU1 program's cycles are also taken from the EE (MTVU.cpp), as if it had
// waited for it. Guitar Hero III went from 87 to 99.8 % with 1 (2026-10-31): the EE goes from 23 to 18 ms a frame, and the game
// shows some frames for two refreshes instead of the whole song running slow.
// Compilation 102: in quarters too, up to 1 (ForjaCycleSkipSteps): between 90 % with every frame and 100 % with 18 % of them shown twice.
static constexpr u8 ForjaCycleSkipSteps[] = {0, 1, 2, 3, 4, 8, 12};

// Compilation 103: Auto, after them. Compilation 140: only "Al vuelo" there (the old Auto is gone).
static constexpr unsigned ForjaCycleSkipAutoStep = std::size(ForjaCycleSkipSteps);

static unsigned ForjaCycleSkipStep()
{
	if (EmuConfig.Speedhacks.EECycleSkipAuto)
		return ForjaCycleSkipAutoStep; // "Al vuelo"
	const unsigned quarters = EmuConfig.Speedhacks.EECycleSkip * 4u + EmuConfig.Speedhacks.EECycleSkipQuarters;
	unsigned step = 0;
	while (step + 1 < std::size(ForjaCycleSkipSteps) && ForjaCycleSkipSteps[step] < quarters)
		step++;
	return step;
}

static void PublishCycleSkipText()
{
	char label[256];
	static constexpr const char* names[] = {N_("No"), "1/4", "1/2", "3/4", "1", "2", "3"};
	char value[64];
	if (EmuConfig.Speedhacks.EECycleSkipAuto) // compilation 131: "Al vuelo", in quarters (140: the only automatic one)
	{
		const unsigned quarters = EmuConfig.Speedhacks.EECycleSkip * 4u + EmuConfig.Speedhacks.EECycleSkipQuarters;
		static constexpr const char* parts[] = {"", "1/4", "1/2", "3/4"};
		char amount[32];
		if (quarters == 0)
			std::snprintf(amount, sizeof(amount), "%s", ForjaLang::T("No"));
		else if (quarters % 4 == 0)
			std::snprintf(amount, sizeof(amount), "%u", quarters / 4);
		else if (quarters < 4)
			std::snprintf(amount, sizeof(amount), "%s", parts[quarters]);
		else
			std::snprintf(amount, sizeof(amount), "%u %s", quarters / 4, parts[quarters % 4]);
		std::snprintf(value, sizeof(value), "%s: %s", ForjaLang::T("Al vuelo"), amount);
	}
	else
		std::snprintf(value, sizeof(value), "%s", ForjaLang::T(names[ForjaCycleSkipStep()]));
	std::snprintf(label, sizeof(label), ForjaLang::TF("Salto de ciclo:  < %s >"), value);
	PS4GameMenu::SetRowText(PS4GameMenu::ROW_CYCLE_SKIP, label,
		ForjaLang::T("Quita trabajo a la consola: la velocidad se acerca al 100 %, pero el juego puede repetir cuadros. Al vuelo lo ajusta solo en cada refresco y recuerda lo de la última partida. Se guarda para este juego"));
}

// Compilation 100 (Joseph liked God of War II without the limiter, as a setting and not as "fast forward"): the normal speed of a game
// (PCSX2's NominalScalar, in its profile): 100 %, 130 % or no limit in practice (1000 %). It gives no extra power: where the PS4 has
// some left, the game and its sound run faster. In Guitar Hero's songs the limit changed nothing (87 and 88 %, 2026-10-31).
static void PublishSpeedLimitText()
{
	const float scalar = EmuConfig.EmulationSpeed.NominalScalar;
	char label[256];
	std::snprintf(label, sizeof(label), ForjaLang::TF("Límite de velocidad:  < %s >"),
		scalar > 2.0f ? ForjaLang::T("Sin límite") : scalar > 1.1f ? "130 %" : "100 %");
	PS4GameMenu::SetRowText(PS4GameMenu::ROW_SPEED_LIMIT, label,
		ForjaLang::T("100 % es la velocidad real. Más alto: el juego y su sonido van más rápido si a la PS4 le sobra potencia; no da más rendimiento. Se guarda para este juego"));
}

// Compilation 104: the two options that took a file by FTP until now (Joseph, 2026-10-31, Guitar Hero III: "ya no parpadea casi nada ... pero se ve
// borroso"). The picture of a game that draws by fields: Auto (adaptive) flickers in Guitar Hero III's guitar, a blend of the two fields doesn't and
// it's softer, and without a blend (bob) nothing is mixed. Both take effect at once, without a reload.
static constexpr std::pair<GSInterlaceMode, const char*> ForjaDeinterlaceSteps[] = {{GSInterlaceMode::Automatic, "Auto"},
	{GSInterlaceMode::BlendTFF, N_("Mezcla")}, {GSInterlaceMode::BobTFF, N_("Sin mezcla")}};
static constexpr std::pair<BiFiltering, const char*> ForjaTextureFilterSteps[] = {{BiFiltering::PS2, N_("Normal")}, {BiFiltering::Forced, N_("Suave")}};
// 663 in the app (Joseph, 2026-12-31: "shaders, esos puedes buscar uno para probar"): PCSX2's TV shaders, in the package since always and never in the
// menu. The renderer draws the picture on the screen with one of them (GSRendererPS4.cpp, s_tv_shader_indices), so the game's own doesn't change. At
// 1080p in a PS4 Pro, Need for Speed: Most Wanted (2027-01-01): scanlines and mask cost nothing that can be measured, FSR 0.3 ms a frame and the tube
// (Lottes) 3.7. 728: 3 is Forja's own ("Tele suave", present.glsl) in the place of another mask. Not here: PCSX2's 4, a line for each one of the
// drawn picture, which at 2x or more makes thick bands.
static constexpr std::pair<u8, const char*> ForjaScreenFilterSteps[] = {{0, N_("No")}, {1, N_("Líneas finas")}, {2, N_("Rejilla")}, {3, N_("Tele suave")}, {5, N_("Tubo de tele")},
	{7, N_("Bordes limpios")}};

template <typename Value, size_t N>
static unsigned ForjaImageStep(const std::pair<Value, const char*> (&steps)[N], Value now)
{
	for (unsigned i = 0; i < N; i++)
	{
		if (steps[i].first == now)
			return i;
	}
	return 0;
}

// Compilation 137: whether the row is on "Auto" turned into the game's factory mode (VMManager.cpp, UpdateGameSettingsLayer).
static bool ForjaDeinterlaceAutoFactory()
{
	const int factory = g_forja_deinterlace_factory.load(std::memory_order_relaxed);
	return g_forja_deinterlace_auto.load(std::memory_order_relaxed) && factory > 0 && static_cast<int>(EmuConfig.GS.InterlaceMode) == factory;
}

static void PublishImageOptionsText()
{
	char label[256];
	char value[96];
	const char* name = ForjaLang::T(ForjaDeinterlaceSteps[ForjaImageStep(ForjaDeinterlaceSteps, EmuConfig.GS.InterlaceMode)].second);
	if (ForjaDeinterlaceAutoFactory())
		std::snprintf(value, sizeof(value), "Auto (%s)", name); // compilation 137
	else
		std::snprintf(value, sizeof(value), "%s", name);
	std::snprintf(label, sizeof(label), ForjaLang::TF("Desentrelazado:  < %s >"), value);
	PS4GameMenu::SetRowText(PS4GameMenu::ROW_DEINTERLACE, label,
		ForjaLang::T("Si la imagen parpadea: Mezcla lo quita, pero se ve un poco más suave. Auto usa lo que se midió para este juego, si lo hay. Se guarda para este juego"));
	std::snprintf(label, sizeof(label), ForjaLang::TF("Filtro de texturas:  < %s >"),
		ForjaLang::T(ForjaTextureFilterSteps[ForjaImageStep(ForjaTextureFilterSteps, EmuConfig.GS.TextureFiltering)].second));
	PS4GameMenu::SetRowText(PS4GameMenu::ROW_TEXTURE_FILTER, label,
		ForjaLang::T("Suave alisa lo pixelado, pero puede verse borroso. Normal es como en la PS2. Se guarda para este juego"));
	const size_t filter = ForjaImageStep(ForjaScreenFilterSteps, EmuConfig.GS.TVShader); // 663
	std::snprintf(label, sizeof(label), ForjaLang::TF("Filtro de pantalla:  < %s >"), ForjaLang::T(ForjaScreenFilterSteps[filter].second));
	PS4GameMenu::SetRowText(PS4GameMenu::ROW_SCREEN_FILTER, label,
		filter == 3 ? ForjaLang::T("Como una tele de las de antes, sin oscurecer la imagen y casi sin costo. Se guarda para este juego") :
		filter == 4 ? ForjaLang::T("Como una tele de las de antes, con su trama de colores. Es el que más pide a la PS4: si el juego baja de velocidad, prueba Líneas finas") :
		filter == 5 ? ForjaLang::T("Agranda la imagen con el método de AMD (FSR): contornos más limpios. Pide un poco a la PS4. Se guarda para este juego") :
		ForjaLang::T("Para que la imagen se vea como en una tele antigua. Oscurece un poco: se compensa con el Brillo. Se guarda para este juego"));
}

static void PublishCrowdText()
{
	using ForjaLang::T;
	using ForjaLang::TF;
	if (!GameDrawsCrowdInSoftware())
	{
		PS4GameMenu::SetRowText(PS4GameMenu::ROW_CROWD, T("Público por software:  este juego no lo usa"),
			T("Solo los Guitar Hero dibujan su público por software. En este juego no cambia nada"));
		return;
	}
	char label[256];
	if (s_crowd_every == CROWD_AUTO) // compilation 137
	{
		PS4GameMenu::SetRowText(PS4GameMenu::ROW_CROWD, T("Público por software:  < Al vuelo >"),
			T("Dibuja el público en cada cuadro mientras a la consola le sobra tiempo, y menos veces (hasta 1 de 4) solo cuando le falta. Así se mueve fluido sin quitar velocidad. Se guarda para este juego"));
		return;
	}
	if (s_crowd_every <= 1)
		std::snprintf(label, sizeof(label), "%s", T("Público por software:  < todos los cuadros (lento) >"));
	else
		std::snprintf(label, sizeof(label), TF("Público por software:  < 1 de cada %u cuadros >"), s_crowd_every);
	PS4GameMenu::SetRowText(PS4GameMenu::ROW_CROWD, label,
		T("Este juego dibuja su público con la CPU, lo que más lo frena. Menos veces = más velocidad; el público se mueve menos fluido. Se guarda para este juego"));
}

// Compilation 144: the network rows (Extras). PCSX2's [DEV9/Eth] and Forja's [DEV9/ForjaLAN] for this game, read from the running settings.
static int s_keyboard_target = 0; // what the PS4's keyboard writes: 0 the report's comment, 1 the DNS, 2 the room's host, 3 its key

static int NetMode()
{
	if (!EmuConfig.DEV9.EthEnable)
		return 0;
	return EmuConfig.DEV9.EthApi == Pcsx2Config::DEV9Options::NetApi::ForjaLAN ? 2 : 1;
}

// 563 in the app (Joseph, 2026-12-28: "también funcionaría para varios?"): L3+R3 > Partida, how many play in this console.
static void PublishPlayersText()
{
	using ForjaLang::T;
	const char* const values[] = {s_multitap ? N_("Auto (hasta 4)") : N_("Auto (hasta 2)"), N_("Hasta 2"), N_("Hasta 4")};
	char label[256], own[96];
	const int players = GamePlayers(); // 568 in the app
	std::snprintf(own, sizeof(own), ForjaLang::TF("Auto (este juego: %s)"), players == 4 ? "4" : players == 2 ? "2" : "1");
	std::snprintf(label, sizeof(label), ForjaLang::TF("Jugadores en esta PS4:  < %s >"),
		s_profile.multitap == 0 && players != 0 ? own : T(values[std::clamp(s_profile.multitap, 0, 2)]));
	PS4GameMenu::SetRowText(PS4GameMenu::ROW_PLAYERS, label,
		T("Para jugar 3 o 4 aquí, en los juegos que lo permiten: cada uno entra con su mando y su usuario, o como invitado. Auto lo enciende si hay 3 mandos al abrir el juego. Reinicia el juego para que vea el cambio"));
}

// 579 in the app: L3+R3 > Partida, the controller's buttons, and > Imagen, the brightness.
static unsigned s_button_focus = 0;
static bool s_button_list_open = false;
static ForjaBotones::Mapa s_buttons_base = ForjaBotones::Normal(); // 589: what they did when the player came to the row (ForjaBotones::Cambiar)
static std::string ForjaGameTitle();
extern std::atomic<int> g_forja_brightness; // GSDeviceVK.cpp
static void ShowButtonList(bool open)
{
	if (open && !s_button_list_open)
		s_buttons_base = s_buttons;
	s_button_list_open = open;
	PS4GameMenu::SetButtonList(open, ForjaGameTitle(), s_buttons, s_button_focus);
}
// 626 in the app: the 128 MB of a developers' PS2. It counts from the next start of the game: until then, the row says so.
extern std::atomic<int> g_forja_extra_memory; // pcsx2/Memory.cpp
static void PublishBigMemoryText()
{
	using ForjaLang::T;
	const bool wanted = EmuConfig.Cpu.ExtraMemory;
	const int now = g_forja_extra_memory.load(std::memory_order_relaxed);
	PS4GameMenu::SetRowText(PS4GameMenu::ROW_BIG_MEMORY, ForjaLang::F(ForjaLang::TF("Memoria ampliada (128 MB):  < %s >"), wanted ? T("Sí") : T("No")),
		wanted && now == 2 ? T("La PS4 no tiene ahora memoria libre para esto y el juego sigue con sus 32 MB. Cierra Forja, vuelve a abrirla y prueba otra vez") :
		wanted != (now == 1) ? T("Vale cuando reinicies el juego. Las partidas de la tarjeta de memoria siguen; los estados guardados antes del cambio no se abrirán") :
		wanted ? T("Puesta. Los estados que guardes así solo se abren con ella puesta") :
		T("Solo para mods que la piden: la PS2 pasa de 32 a 128 MB. A un juego normal no le sirve y usa unos 400 MB más de la PS4"));
}

// 723 in the app: the speedrun timer (pcsx2/ForjaCrono.h). Everything on the CPU thread; the screen gets a copy (PS4GameMenu::SetTimer).
static ForjaCrono::Crono s_timer;
static ForjaCrono::Mando s_timer_pad;
static int s_timer_mode = ForjaCrono::No, s_timer_keys = ForjaCrono::R3Cruceta, s_timer_place = ForjaCrono::ArribaDerecha;
static std::atomic<u32> s_timer_buttons{0}; // the one held and the four that go with it, for OnlineReadPad; 0: no timer
static std::atomic<u32> s_timer_games{0}; // the player's buttons that the game already has
static int s_timer_mode_at_start = ForjaCrono::No; // the one the game was opened with; No once it has run out of speedrun mode
static u32 s_timer_loads = 0; // g_forja_state_loads at the game's start
static bool s_timer_typed = false, s_timer_dirty = false, s_timer_erase = false;
static s64 s_timer_look = 0, s_timer_ps2 = 0; // the last look at the speed, and what the PS2 has run since, in picoseconds
static s64 s_timer_retry = 0; // the file couldn't be written: when to try again
static std::string s_timer_game, s_timer_path; // the game that is open, and the file of its best run in this mode

static void TimerShow()
{
	PS4GameMenu::TimerView view;
	view.mode = s_timer_mode;
	view.place = s_timer_place;
	if (view.mode != ForjaCrono::No)
	{
		view.v = s_timer.Mira(PS4GameMenu::TimerClock());
		view.speed = PerformanceMetrics::GetSpeed();
		view.fps = PerformanceMetrics::GetInternalFPS();
		std::snprintf(view.who, sizeof(view.who), "Forja SX2 %d.%02d (%d)  ·  %s  ·  %s", FORJA_VERSION_MAJOR, FORJA_VERSION_MINOR, FORJA_BUILD_NUMBER,
			s_console_fast_cpu ? "PS4 Pro Boost" : s_console_has_neo > 0 || s_console_authentic_neo > 0 ? "PS4 Pro" : "PS4", VMManager::GetDiscSerial().c_str());
	}
	PS4GameMenu::SetTimer(view);
}

// What keeps a run from being as in a PS2. Only what there is now: the timer remembers it.
static void TimerWarnings()
{
	u32 w = 0;
	if (g_forja_state_loads.load(std::memory_order_relaxed) != s_timer_loads)
		w |= ForjaCrono::AvisoEstado;
	if (s_timer_typed || Patch::GetActiveCheatsCount() != 0 || Patch::GetActivePatchesCount() != 0 || EmuConfig.Cpu.ExtraMemory ||
		g_forja_extra_memory.load(std::memory_order_relaxed) == 1)
		w |= ForjaCrono::AvisoTrucos;
	if (EmuConfig.Speedhacks.EECycleRate != ForjaParejo::RitmoDelJuego(VMManager::GetDiscSerial()) || EmuConfig.Speedhacks.EECycleSkip != 0 ||
		g_forja_ee_percent.load(std::memory_order_relaxed) != 0)
		w |= ForjaCrono::AvisoCpu;
	if (s_gs_skip_mode != 0 || g_orbis_fg_wanted || s_profile.free_frame > 0 || (GameDrawsCrowdInSoftware() && s_crowd_every != 1) || s_rules_on != 0 ||
		!s_gs_filter_keys.empty() || !Vu1SkipList().empty())
		w |= ForjaCrono::AvisoCuadros;
	if (EmuConfig.EmulationSpeed.NominalScalar != 1.0f)
		w |= ForjaCrono::AvisoLimite;
	if (s_timer_mode == ForjaCrono::Speedrun && s_timer_mode_at_start != ForjaCrono::Speedrun && !ForjaParejo::On())
		w |= ForjaCrono::AvisoMitad;
	s_timer.Avisa(w);
}

static void TimerSave()
{
	if (!s_timer_dirty || s_timer_path.empty() || (s_timer_retry != 0 && PS4GameMenu::TimerClock() < s_timer_retry))
		return;
	mkdir("/data/ForjaSX2/crono", 0777);
	const std::string text = ForjaCrono::Escribir(s_timer.marca), other = s_timer_path + ".nuevo";
	std::FILE* const f = std::fopen(other.c_str(), "wb");
	bool good = f && std::fwrite(text.data(), 1, text.size(), f) == text.size();
	if (f)
		good = std::fclose(f) == 0 && good;
	good = good && std::rename(other.c_str(), s_timer_path.c_str()) == 0;
	if (!good)
	{
		std::remove(other.c_str());
		if (s_timer_retry == 0)
			ForjaNotify(ForjaLang::T("No se pudo guardar la mejor marca. Libera espacio en la PS4"));
	}
	s_timer_dirty = !good; // tried again with the menu open, or at the end
	s_timer_retry = good ? 0 : PS4GameMenu::TimerClock() + 10000000;
	ProbeLog("Timer (723): %s %s\n", s_timer_path.c_str(), good ? "saved" : "NOT saved");
}

// The next disc of a game is another game for the profiles: the timer goes there with the player.
static void TimerToDisc(const std::string& path)
{
	GameList::Entry entry;
	if (ForjaParejo::On() || !GameList::PopulateEntryFromPath(path, &entry) || entry.crc == 0)
		return;
	if (s_timer_mode == ForjaCrono::No) // it doesn't come back by itself with the disc where it was left on
	{
		INISettingsInterface other(ForjaGameProfile::PlayerPath(entry.serial, entry.crc));
		if (!other.Load() || other.GetIntValue("Forja", "Crono", 0) == ForjaCrono::No)
			return;
		const bool off = ForjaGameProfile::EditPlayer(entry.serial, entry.crc, [](INISettingsInterface& ini) { ini.DeleteValue("Forja", "Crono"); });
		ProbeLog("Timer (723): off with the next disc too, %s %08X%s\n", entry.serial.c_str(), entry.crc, off ? "" : ": NOT saved");
		return;
	}
	const bool saved = ForjaGameProfile::EditPlayer(entry.serial, entry.crc, [](INISettingsInterface& ini) {
		ini.SetIntValue("Forja", "Crono", s_timer_mode);
		ini.SetIntValue("Forja", "CronoBotones", s_timer_keys);
		ini.SetIntValue("Forja", "CronoLugar", s_timer_place);
	});
	ProbeLog("Timer (723): on with the next disc too, %s %08X%s\n", entry.serial.c_str(), entry.crc, saved ? "" : ": NOT saved");
}

// Before what changes the timer's mode: hours of a run aren't lost by the wrong row. One that ended is already kept, and it gives way.
static bool TimerGivesWay()
{
	if (s_timer.EnFase() == ForjaCrono::Fase::Corre)
	{
		ForjaNotify(ForjaLang::T("Reinicia el cronómetro antes de cambiar esto"));
		return false;
	}
	s_timer.Haz(ForjaCrono::Orden::Reinicia, 0);
	return true;
}

// A game's profile is in use: what the player chose for the timer, and the game's best run.
static void TimerChosen()
{
	std::string game;
	if (s_profile.crc != 0) // the serial alone isn't the game: a mod or a translation has the original's
	{
		char crc[16];
		std::snprintf(crc, sizeof(crc), "%08X", s_profile.crc);
		game = s_profile.serial.empty() ? std::string(crc) : Path::SanitizeFileName(s_profile.serial) + "_" + crc;
	}
	if (s_timer.EnFase() != ForjaCrono::Fase::Parado && !s_timer_game.empty() && !game.empty() && game != s_timer_game)
		; // the game's next disc, with a run on: it goes on, and it is the first disc's
	else if (game != s_timer_game || s_profile.timer != s_timer_mode)
	{
		s_timer_retry = 0;
		TimerSave(); // the other one's
		if (s_timer_game.empty() && !game.empty()) // here is where a game begins, before any state is loaded (TimerGameEnds forgets it)
		{
			s_timer_typed = false;
			s_timer_mode_at_start = s_profile.timer;
			s_timer_loads = g_forja_state_loads.load(std::memory_order_relaxed);
		}
		s_timer_game = game; // another disc of it: the PS2 goes on, with what was loaded or changed before
		s_timer_mode = s_profile.timer;
		s_timer = {};
		s_timer.graves = s_timer_mode == ForjaCrono::Speedrun ? ForjaCrono::GravesSpeedrun : ForjaCrono::Graves;
		s_timer_path = game.empty() || s_timer_mode == ForjaCrono::No ? std::string() :
			"/data/ForjaSX2/crono/" + game + (s_timer_mode == ForjaCrono::Speedrun ? "_speedrun.txt" : ".txt");
		s_timer_dirty = s_timer_erase = false;
		s_timer_look = s_timer_retry = 0;
		std::string text;
		if (std::FILE* const f = s_timer_path.empty() ? nullptr : std::fopen(s_timer_path.c_str(), "rb"))
		{
			char part[1024];
			for (size_t n; text.size() < 64 * 1024 && (n = std::fread(part, 1, sizeof(part), f)) > 0;)
				text.append(part, n);
			std::fclose(f);
			if (!ForjaCrono::Leer(text, s_timer.marca))
			{
				std::rename(s_timer_path.c_str(), (s_timer_path + ".malo").c_str());
				ProbeLog("Timer (723): %s can't be read, it is put aside\n", s_timer_path.c_str());
			}
		}
	}
	s_timer_keys = s_profile.timer_buttons;
	s_timer_place = s_profile.timer_place;
	s_timer_buttons.store(s_timer_mode == ForjaCrono::No ? 0 :
							  s_timer_keys == ForjaCrono::L3Figuras ? ORBIS_PAD_BUTTON_L3 | ORBIS_PAD_BUTTON_CROSS | ORBIS_PAD_BUTTON_SQUARE |
																		  ORBIS_PAD_BUTTON_TRIANGLE | ORBIS_PAD_BUTTON_CIRCLE :
																	  ORBIS_PAD_BUTTON_R3 | ORBIS_PAD_BUTTON_RIGHT | ORBIS_PAD_BUTTON_LEFT |
																		  ORBIS_PAD_BUTTON_UP | ORBIS_PAD_BUTTON_DOWN,
		std::memory_order_relaxed);
	TimerShow();
}

static void TimerGameRestarts() // "Reiniciar juego": a run may go on, and it is told
{
	s_timer.Avisa(ForjaCrono::AvisoReinicio);
	s_timer_loads = g_forja_state_loads.load(std::memory_order_relaxed);
	s_timer_typed = false;
	s_timer_mode_at_start = s_timer_mode; // the PS2 starts from nothing, with what this mode leaves on
	s_timer_look = 0;
	TimerShow();
}

static void TimerGameEnds()
{
	s_timer_retry = 0;
	TimerSave();
	s_timer = {};
	s_timer_game.clear();
	s_timer_path.clear();
	s_timer_mode = ForjaCrono::No;
	PS4GameMenu::SetTimer({});
}

// Each of the PS2's refreshes, on the EE's thread (VMManager::Internal::VSyncOnCPUThread).
void ForjaCronoVsync()
{
	if (s_timer_mode != ForjaCrono::Speedrun)
		s_timer_mode_at_start = ForjaCrono::No; // what is changed now is still there if the player goes back to it
	if (s_timer_mode == ForjaCrono::No)
		return;
	const double hz = GetVerticalFrequency();
	s_timer.Refresco(hz);
	s_timer_ps2 += ForjaCrono::Picos(hz);
	const s64 now = PS4GameMenu::TimerClock();
	if (s_timer_look == 0)
	{
		s_timer_look = now;
		s_timer_ps2 = 0;
	}
	else if (now - s_timer_look >= 1000000)
	{
		const double seconds = static_cast<double>(now - s_timer_look) / 1.0e6;
		s_timer.Velocidad(static_cast<double>(s_timer_ps2) / 1.0e10 / seconds, seconds);
		TimerWarnings();
		s_timer_look = now;
		s_timer_ps2 = 0;
	}
	TimerShow();
}

static void PublishTimerText()
{
	using ForjaLang::T;
	const bool best = !s_timer.marca.mejor.empty();
	PS4GameMenu::g_timer_offered.store(s_timer_mode == ForjaCrono::No ? 0u : best ? 7u : 3u, std::memory_order_relaxed);
	PS4GameMenu::SetRowText(PS4GameMenu::ROW_TIMER,
		ForjaLang::F(ForjaLang::TF("Cronómetro:  < %s >"), s_timer_mode == ForjaCrono::No ? T("No") : s_timer_mode == ForjaCrono::Si ? T("Sí") : T("Modo speedrun")),
		s_timer_mode == ForjaCrono::No ? T("Un cronómetro sobre el juego, con tramos y tu mejor marca. Se guarda para este juego") :
		s_timer_mode == ForjaCrono::Si ? T("Mide el tiempo real y el de la PS2. El juego sigue con tus ajustes") :
										 T("El juego va como en una PS2: sin trucos, sin cargar estados y sin acelerar nada. Cierra el juego y ábrelo de nuevo para empezar limpio"));
	PS4GameMenu::SetRowText(PS4GameMenu::ROW_TIMER_BUTTONS,
		ForjaLang::F(ForjaLang::TF("Botones del cronómetro:  < %s >"), s_timer_keys == ForjaCrono::L3Figuras ? T("L3 y figuras") : T("R3 y cruceta")),
		s_timer_keys == ForjaCrono::L3Figuras ? T("Con L3 apretado: X empieza y marca un tramo, triángulo termina, cuadrado deshace y círculo un segundo reinicia") :
												T("Con R3 apretado: derecha empieza y marca un tramo, arriba termina, izquierda deshace y abajo un segundo reinicia"));
	static constexpr const char* places[] = {N_("Arriba a la derecha"), N_("Arriba a la izquierda"), N_("Abajo a la derecha"), N_("Abajo a la izquierda")};
	static_assert(std::size(places) == ForjaCrono::Lugares);
	PS4GameMenu::SetRowText(PS4GameMenu::ROW_TIMER_PLACE, ForjaLang::F(ForjaLang::TF("Lugar del cronómetro:  < %s >"), T(places[s_timer_place])),
		T("Ponlo donde no tape lo que necesitas ver del juego"));
	if (best)
		PS4GameMenu::SetRowText(PS4GameMenu::ROW_TIMER_BEST,
			s_timer_erase ? std::string(T("¿Borrar la mejor marca?")) :
							ForjaLang::F(ForjaLang::TF("Mejor marca:  %s"), ForjaCrono::Texto(s_timer.marca.Total(), true).c_str()),
			s_timer_erase ? std::string(T("X otra vez la borra, con sus tramos. No se puede recuperar")) :
							(s_timer.marca.avisos & s_timer.graves) != 0 ?
								std::string(T("Tuvo avisos: una partida limpia la reemplaza aunque tarde más. X la borra")) :
								ForjaLang::F(ForjaLang::TF("Intentos: %u. X la borra para empezar de cero"), s_timer.marca.intentos));
}

// In speedrun mode, what would take the game away from a PS2's stays as it is.
static bool SpeedrunKeeps(unsigned row)
{
	if (s_timer_mode != ForjaCrono::Speedrun || ForjaParejo::On())
		return false;
	switch (row)
	{
		case PS4GameMenu::ROW_LOAD_STATE:
		case PS4GameMenu::ROW_CHEATS:
		case PS4GameMenu::ROW_CHEAT_GROUP:
		case PS4GameMenu::ROW_CHEAT_FETCH:
		case PS4GameMenu::ROW_CHEAT_WRITE:
		case PS4GameMenu::ROW_PATCH:
		case PS4GameMenu::ROW_EE_RATE:
		case PS4GameMenu::ROW_CPU_AUTO:
		case PS4GameMenu::ROW_CPU_AUTO_UP:
		case PS4GameMenu::ROW_CYCLE_SKIP:
		case PS4GameMenu::ROW_SPEED_LIMIT:
		case PS4GameMenu::ROW_FREE_FRAME:
		case PS4GameMenu::ROW_GS_SKIP:
		case PS4GameMenu::ROW_CROWD:
		case PS4GameMenu::ROW_VIDEO_MODE:
		case PS4GameMenu::ROW_FRAME_GEN:
		case PS4GameMenu::ROW_FRAME_PUSH:
		case PS4GameMenu::ROW_DISC_NO_WAIT:
		case PS4GameMenu::ROW_BIG_MEMORY:
		case PS4GameMenu::ROW_VU1_FILTER:
		case PS4GameMenu::ROW_GS_FILTER:
			return true;
		default:
			return false;
	}
}

static void PublishButtonsAndBrightnessText()
{
	PublishBigMemoryText(); // 626
	PublishTimerText(); // 723
	using ForjaLang::T;
	unsigned moved = 0;
	for (unsigned i = 0; i < ForjaBotones::Cuantos; i++)
		moved += s_buttons[i] != i ? 1 : 0;
	const std::string how = moved ? ForjaLang::F(ForjaLang::TF("%u cambiados"), moved) : std::string(T("los de siempre"));
	PS4GameMenu::SetRowText(PS4GameMenu::ROW_BUTTONS, ForjaLang::F(ForjaLang::TF("Botones del mando:  %s"), how.c_str()),
		T("X: elige qué hace cada botón en este juego, por ejemplo que X sea Círculo"));
	PS4GameMenu::SetRowText(PS4GameMenu::ROW_STICK_DPAD, ForjaLang::F(ForjaLang::TF("Cruceta y palanca cambiadas:  < %s >"), s_dpad_stick ? T("Sí") : T("No")),
		T("Sí: la cruceta mueve como la palanca izquierda y la palanca hace de cruceta. Se guarda para este juego. Para todos: biblioteca > Ajustes del emulador")); // 627
	PS4GameMenu::SetRowText(PS4GameMenu::ROW_VIBRATION, // 695 in the app
		s_vibration == 0 ? ForjaLang::F(ForjaLang::TF("Vibración:  < %s >"), T("No")) :
						   ForjaLang::F(ForjaLang::TF("Vibración:  < %d %% >"), ForjaVibracion::Porciento(s_vibration)),
		T("El mando vibra cuando el juego lo pide. Si no vibra, mira las opciones del juego y los ajustes de mandos de la PS4. Se guarda para este juego"));
	PS4GameMenu::SetRowText(PS4GameMenu::ROW_BRIGHTNESS,
		ForjaLang::F(ForjaLang::TF("Brillo:  < %d %% >"), g_forja_brightness.load(std::memory_order_relaxed)),
		T("Aclara u oscurece la imagen de este juego. 100 % es la del juego. Se guarda para este juego"));
}
static void SaveButtons()
{
	SavePlayerProfile("Buttons", [](INISettingsInterface& ini) {
		if (ForjaBotones::EsNormal(s_buttons))
			ini.DeleteValue("Forja", "Botones");
		else
			ini.SetStringValue("Forja", "Botones", ForjaBotones::Escribir(s_buttons).c_str());
	}, false);
}

// 570 in the app: L3+R3 > Partida, the game's achievements (ForjaLogros.h).
static std::vector<ForjaLogros::Logro> s_achievement_list;
static size_t s_achievement_focus = 0;
static bool s_achievement_list_open = false;
static ForjaLogros::Estado PublishAchievementsText()
{
	using ForjaLang::T;
	using ForjaLogros::Estado;
	ForjaLogros::Resumen r;
	std::string game;
	const Estado state = Achievements::ForjaState(r, game);
	std::string value;
	const char* help = nullptr;
	switch (state)
	{
		case Estado::Listo:
			value = ForjaLang::F(ForjaLang::TF("%u de %u  ·  %u puntos"), r.ganados, r.total, r.puntos);
			help = T("X abre la lista de los logros de este juego, con lo que falta para cada uno. Izquierda o derecha los apaga, sin reiniciar el juego");
			break;
		case Estado::SinCuenta:
			value = T("sin cuenta");
			help = T("Entra con tu cuenta gratis de RetroAchievements en la biblioteca: En línea > Logros");
			break;
		case Estado::Apagado:
			value = T("No");
			help = T("Están apagados y no gastan nada. Izquierda o derecha los enciende, sin reiniciar el juego");
			break;
		case Estado::EnSala:
			value = T("no en esta partida");
			help = T("En las partidas en línea no cuentan. Jugando solo, sí");
			break;
		case Estado::Conectando:
			value = T("conectando...");
			help = T("Forja está buscando los logros de este juego");
			break;
		case Estado::SinRed:
			value = T("sin conexión");
			help = T("RetroAchievements no respondió. Forja lo intenta de nuevo mientras juegas");
			break;
		case Estado::Vencida:
			value = T("tu sesión venció");
			help = T("Vuelve a entrar a tu cuenta en la biblioteca: En línea > Logros");
			break;
		case Estado::NoReconocido:
			value = T("copia no reconocida");
			help = T("RetroAchievements no conoce esta copia. Pasa con versiones de otro país, traducciones o discos modificados");
			break;
		default:
			value = T("este juego no tiene");
			help = T("Nadie ha hecho todavía logros para este juego en RetroAchievements");
			break;
	}
	const bool unsent = Achievements::ForjaUnsent(); // ToggleAchievements says no until it is there
	if (unsent)
		help = T("Lo que ganes se manda cuando vuelva. No cierres el juego todavía");
	const bool fixed = unsent || state == Estado::SinCuenta || state == Estado::EnSala || state == Estado::Vencida; // nothing to turn off
	PS4GameMenu::SetRowText(PS4GameMenu::ROW_ACHIEVEMENTS,
		ForjaLang::F(fixed ? ForjaLang::TF("Logros:  %s") : ForjaLang::TF("Logros:  < %s >"), value.c_str()), help);
	return state;
}

static void ShowAchievementList(bool open)
{
	s_achievement_list_open = open;
	ForjaLogros::Resumen r;
	std::string game;
	Achievements::ForjaState(r, game);
	PS4GameMenu::SetAchievementList(open, game, ForjaLogros::TextoResumen(r), s_achievement_list, s_achievement_focus);
}

// Before the game opens (CPU thread): with an account, PCSX2's client begins here and asks for the game's achievements while it starts.
static void StartAchievements(SettingsInterface& si, bool ps2, std::optional<bool> wanted = {})
{
	using ForjaLogros::Estado;
	ForjaLogros::Cuenta account = ForjaLogros::Leer();
	account.activo = wanted.value_or(account.activo);
	const bool apart = s_online || ForjaParejo::Pedido() != 0; // a room's game, or a measured one: nothing that depends on the network
	const bool on = ps2 && !apart && account.activo && !account.token.empty() && !account.usuario.empty();
	ForjaLogros::g_apagado = apart ? Estado::EnSala : account.token.empty() ? Estado::SinCuenta : Estado::Apagado;
	{
		auto lock = Host::GetSettingsLock();
		si.SetBoolValue("Achievements", "Enabled", on);
		si.SetBoolValue("Achievements", "ChallengeMode", false); // Hardcore is for the emulators RetroAchievements has approved
		si.SetBoolValue("Achievements", "EncoreMode", false);
		si.SetBoolValue("Achievements", "SpectatorMode", false);
		si.SetBoolValue("Achievements", "UnofficialTestMode", false);
		si.SetBoolValue("Achievements", "Notifications", true);
		si.SetBoolValue("Achievements", "LeaderboardNotifications", false);
		si.SetBoolValue("Achievements", "SoundEffects", account.sonido);
		si.SetBoolValue("Achievements", "InfoSound", false);
		si.SetBoolValue("Achievements", "UnlockSound", true);
		si.SetBoolValue("Achievements", "LBSubmitSound", false);
		si.SetBoolValue("Achievements", "Overlays", false);
		si.SetBoolValue("Achievements", "LBOverlays", false);
		si.SetStringValue("Achievements", "Username", on ? account.usuario.c_str() : "");
		si.SetStringValue("Achievements", "Host", account.servidor.c_str());
	}
	if (on)
	{
		auto lock = Host::GetSecretsSettingsLock();
		Host::Internal::GetSecretsSettingsLayer()->SetStringValue("Achievements", "Token", account.token.c_str());
	}
	{
		auto lock = Host::GetSettingsLock();
		SettingsLoadWrapper wrapper(*Host::GetSettingsInterface());
		EmuConfig.Achievements.LoadSave(wrapper);
	}
	ProbeLog("RetroAchievements: %s\n", on ? "on" : apart ? "off in this game" : account.token.empty() ? "no account" : "off");
	if (on && EmuConfig.Achievements.Enabled && !Achievements::IsActive()) // a game's own file (gamesettings) may say no
		Achievements::Initialize();
	else if (!on && Achievements::IsActive())
		Achievements::Shutdown(false);
}

// Joseph, 2026-12-28 ("igual se debe desactivar y activar"): the row's Left/Right, in the middle of the game (CPU thread, with the menu open).
// Off, there is no client: nothing is looked at in the game's memory and nothing is asked of the network. The same Sí/No as in the library.
static void ToggleAchievements()
{
	ForjaLogros::Cuenta account = ForjaLogros::Leer();
	if (s_online || ForjaParejo::Pedido() != 0 || account.token.empty() || account.usuario.empty())
		return;
	if (Achievements::ForjaUnsent()) // without its client, what was won and hasn't got there would be lost
	{
		MTGS::RunOnGSThread([]() {
			ForjaLogros::Avisar({"achievements_network", "RetroAchievements", ForjaLogros::TextoConexion(false, true), ForjaLogros::TextoConexion(false, false), {}, 7.0f, 0});
		});
		return;
	}
	account.activo = !Achievements::IsActive();
	if (!ForjaLogros::Guardar(account))
		ProbeLog("RetroAchievements: the account's file couldn't be written\n"); // it holds for this game
	StartAchievements(*Host::Internal::GetBaseSettingsLayer(), true, account.activo);
}

static void PublishNetText()
{
	using ForjaLang::T;
	using ForjaLang::TF;
	static constexpr const char* modes[] = {N_("No"), N_("Internet"), N_("Sala LAN")};
	char label[320];
	std::snprintf(label, sizeof(label), TF("Juego en línea:  < %s >"), T(modes[NetMode()]));
	PS4GameMenu::SetRowText(PS4GameMenu::ROW_NET_MODE, label,
		T("Internet: el online original del juego, en los servidores de fans que lo revivieron (pon abajo su DNS). Sala LAN: el modo LAN del juego con amigos por internet; una PS4 crea la sala y las demás entran. Reinicia el juego para que lo vea. Se guarda para este juego"));
	char dns[32] = {};
	const u8* d = EmuConfig.DEV9.DNS1;
	if (EmuConfig.DEV9.ModeDNS1 == Pcsx2Config::DEV9Options::DnsMode::Manual)
		std::snprintf(dns, sizeof(dns), "%u.%u.%u.%u", d[0], d[1], d[2], d[3]);
	std::snprintf(label, sizeof(label), TF("DNS del servidor:  < %s >"), dns[0] ? dns : T("Auto (PS2Online)"));
	PS4GameMenu::SetRowText(PS4GameMenu::ROW_NET_DNS, label,
		T("Solo para Internet. Auto usa el de PS2Online, la comunidad que revivió el online de muchos juegos (Mortal Kombat Armageddon ya entra). Si a tu juego lo revivió otro grupo, escribe su DNS con X; Cuadrado vuelve a Auto"));
	std::snprintf(label, sizeof(label), TF("Sala LAN, anfitrión:  < %s >"),
		EmuConfig.DEV9.LanHost.empty() ? T("esta PS4 crea la sala") : EmuConfig.DEV9.LanHost.c_str());
	PS4GameMenu::SetRowText(PS4GameMenu::ROW_NET_HOST, label,
		T("Vacío: esta PS4 crea la sala. Para entrar a la de un amigo, escribe su IP o su dominio. X lo escribe, Cuadrado lo borra"));
	const std::string stars(std::min<size_t>(EmuConfig.DEV9.LanKey.size(), 12), '*');
	std::snprintf(label, sizeof(label), TF("Sala LAN, clave:  < %s >"), stars.empty() ? T("ninguna (hace falta una)") : stars.c_str());
	PS4GameMenu::SetRowText(PS4GameMenu::ROW_NET_KEY, label,
		T("La misma clave para todos los de la sala; sin clave la sala no se abre. X la escribe, Cuadrado la borra"));
	std::snprintf(label, sizeof(label), TF("Abrir el puerto del router (UPnP):  < %s >"), T(EmuConfig.DEV9.LanUPnP ? N_("Sí") : N_("No")));
	PS4GameMenu::SetRowText(PS4GameMenu::ROW_NET_UPNP, label,
		T("Solo para quien crea la sala: Forja le pide al router que abra el puerto UDP 41020 mientras la sala está abierta. Con No, ábrelo tú en el router"));
}

// A dotted IPv4 address (four numbers up to 255), for the DNS row.
static bool NetIsIPv4(const std::string& text)
{
	unsigned a, b, c, d;
	char extra;
	return std::sscanf(text.c_str(), "%u.%u.%u.%u%c", &a, &b, &c, &d, &extra) == 4 && a < 256 && b < 256 && c < 256 && d < 256;
}

// What the keyboard wrote for a network row (target 1-3), or its Cuadrado (an empty text): saved for this game.
static void SaveNetText(int target, std::string text)
{
	while (!text.empty() && (text.back() == ' ' || text.back() == '\n' || text.back() == '\r'))
		text.pop_back();
	while (!text.empty() && text.front() == ' ')
		text.erase(text.begin());
	if (target == 1)
	{
		if (!text.empty() && !NetIsIPv4(text))
		{
			ProbeLog("Network: \"%s\" is not an IPv4 address; the DNS stays as it was\n", text.c_str());
			return;
		}
		SavePlayerProfile("Network DNS", [text](INISettingsInterface& ini) {
			ini.SetStringValue("DEV9/Eth", "ModeDNS1", text.empty() ? "Auto" : "Manual");
			if (!text.empty())
				ini.SetStringValue("DEV9/Eth", "DNS1", text.c_str());
		}, true);
	}
	else if (target == 2)
	{
		text = text.substr(0, 120);
		SavePlayerProfile("Network room host", [text](INISettingsInterface& ini) { ini.SetStringValue("DEV9/ForjaLAN", "Host", text.c_str()); }, true);
	}
	else if (target == 3)
	{
		text = text.substr(0, 64);
		SavePlayerProfile("Network room key", [text](INISettingsInterface& ini) { ini.SetStringValue("DEV9/ForjaLAN", "Key", text.c_str()); }, true);
	}
}


// Compilation 116: the GS recorder's row, in No tocar until it is measured in the six test games.
// Compilation 117: the software draws' JIT row, in No tocar until it is measured.
static void PublishSwJitText()
{
	using ForjaLang::T;
	using ForjaLang::TF;
	char label[256];
	std::snprintf(label, sizeof(label), TF("Dibujo por software con traductor:  < %s >"), T(s_sw_jit ? N_("Sí") : N_("No")));
	PS4GameMenu::SetRowText(PS4GameMenu::ROW_SW_JIT, label,
		T("Prueba: los dibujos que el juego hace con la CPU (el público de Guitar Hero, las paletas de Dragon Ball) usan código traducido en vez del lento. Si el juego se cierra o se ve mal, ponlo en No. Se guarda para este juego"));
}

// Compilation 120: "FPU exacto" (PCSX2's fpuFullMode, from the GameDB's eeClampMode 3 or the player's profile) and "Escrituras
// rápidas del IOP", both in No tocar until they are measured.
static void PublishFpuExactText()
{
	using ForjaLang::T;
	using ForjaLang::TF;
	char label[256];
	// Compilation 139: on in a game whose GameDB entry does not ask for it (eeClampMode 3), the row says so. God of War II and Shadow
	// of the Colossus (2026-11-14/17): it was left on from the 136 in the player's profile, costing work for nothing.
	const GameDatabaseSchema::GameEntry* entry = GameDatabase::findGame(VMManager::GetDiscSerial());
	const bool asked = entry && entry->eeClampMode == GameDatabaseSchema::ClampMode::Full;
	const bool here = s_game_menu_open && s_game_menu_selection == PS4GameMenu::ROW_FPU_EXACT; // not from under the cursor
	PS4GameMenu::g_fpu_exact_offered.store(asked || EmuConfig.Cpu.Recompiler.fpuFullMode || here, std::memory_order_relaxed); // 439 in the app
	const char* value = !EmuConfig.Cpu.Recompiler.fpuFullMode ? N_("No") : asked ? N_("Sí") : N_("Sí (más lento: este juego no lo pide)");
	std::snprintf(label, sizeof(label), TF("FPU exacto:  < %s >"), T(value));
	PS4GameMenu::SetRowText(PS4GameMenu::ROW_FPU_EXACT, label,
		T("Las cuentas con decimales del juego, exactas pero más lentas. Algunos juegos las necesitan en un momento puntual: en Bully, ponlo en Sí para tomar la botella de la vitrina de trofeos (capítulo 2, Hattrick contra Galloway) y después vuelve a No. Se guarda para este juego"));
}

static void PublishIopFastText()
{
	using ForjaLang::T;
	using ForjaLang::TF;
	char label[256];
	std::snprintf(label, sizeof(label), TF("Escrituras rápidas del IOP:  < %s >"), T(s_iop_fast ? N_("Sí") : N_("No")));
	PS4GameMenu::SetRowText(PS4GameMenu::ROW_IOP_FAST, label,
		T("Prueba: cuando el IOP (el procesador del disco y del sonido) escribe en su memoria, solo borra código traducido donde de verdad lo hay. Debería verse y sonar igual. Si el juego se cierra o falla, ponlo en No. Se guarda para este juego"));
}

// Compilation 122: the three rows of No tocar for Shadow of the Colossus's "aumentan los FPS pero disminuye la velocidad" (Joseph, 2026-11-07).
static void PublishIopSleepText()
{
	using ForjaLang::T;
	using ForjaLang::TF;
	char label[256];
	std::snprintf(label, sizeof(label), TF("IOP dormido en el juego:  < %s >"), T(s_iop_sleep_game ? N_("Sí") : N_("No")));
	PS4GameMenu::SetRowText(PS4GameMenu::ROW_IOP_SLEEP, label,
		T("Prueba: el IOP (el procesador del disco y del sonido) duerme mientras espera, como ya hace en los videos, y deja más tiempo al juego. Si el sonido se corta o el juego se traba, ponlo en No. Se guarda para este juego"));
}

static void PublishCpuAutoUpText()
{
	using ForjaLang::T;
	using ForjaLang::TF;
	char label[256];
	std::snprintf(label, sizeof(label), TF("CPU automático vuelve a subir:  < %s >"), T(s_cpu_auto_up ? N_("Sí") : N_("No")));
	PS4GameMenu::SetRowText(PS4GameMenu::ROW_CPU_AUTO_UP, label,
		T("Prueba, con el CPU automático: cuando el juego va bien, vuelve a subir la CPU de la PS2 hasta la que elegiste. Con el Salto en Auto, primero salta y la CPU baja solo si el salto no alcanza. Cada cambio de CPU es un tirón corto. Se guarda para este juego"));
}

// Compilation 126: "VU1 rápido", read from the running settings (the profile's keys win over the GameDB's).
static bool Vu1FastOn()
{
	return EmuConfig.Speedhacks.vuFlagHack && !EmuConfig.Cpu.Recompiler.vu1Overflow;
}

static void PublishVu1FastText()
{
	using ForjaLang::T;
	using ForjaLang::TF;
	char label[256];
	std::snprintf(label, sizeof(label), TF("VU1 rápido:  < %s >"), T(Vu1FastOn() ? N_("Sí") : N_("No")));
	PS4GameMenu::SetRowText(PS4GameMenu::ROW_VU1_FAST, label,
		T("El VU1 deja de calcular datos que casi ningún programa usa y de recortar números, y trabaja menos. Viene en Sí, salvo en los juegos que la base de datos marca como delicados. Si aparecen polígonos estirados o formas raras, ponlo en No. Se guarda para este juego"));
}

// Compilation 127: "Efectos listos al arrancar".
static void PublishEffectsAheadText()
{
	using ForjaLang::T;
	using ForjaLang::TF;
	char label[256];
	std::snprintf(label, sizeof(label), TF("Efectos listos al arrancar:  < %s >"), T(s_effects_ahead_game ? N_("Sí") : N_("No")));
	PS4GameMenu::SetRowText(PS4GameMenu::ROW_EFFECTS_AHEAD, label,
		T("Al arrancar el juego, la gráfica prepara los efectos que usó en las partidas anteriores, para que no se armen en pleno juego y den tirones. Viene en Sí; la primera partida de cada juego arma la lista. Se guarda para este juego"));
}

// Compilation 128: "Refrescos sin repetir" (PCSX2's SkipDuplicateFrames, read from the running settings).
static void PublishSkipRepeatsText()
{
	using ForjaLang::T;
	using ForjaLang::TF;
	char label[256];
	std::snprintf(label, sizeof(label), TF("Refrescos sin repetir:  < %s >"), T(EmuConfig.GS.SkipDuplicateFrames ? N_("Sí") : N_("No")));
	PS4GameMenu::SetRowText(PS4GameMenu::ROW_SKIP_REPEATS, label,
		T("Prueba: cuando el juego no hizo un cuadro nuevo, el emulador no vuelve a mostrar el mismo y el GS se ahorra ese trabajo. Sirve en los juegos lentos que frena el GS (Shadow of the Colossus). Si la imagen da saltos raros, ponlo en No. Se guarda para este juego"));
}

// 229 in the app: "Cuadros generados" ([Forja] FGPase): the generated frame's interpolation, the new one ("Generación v2") or the 136's.
static void PublishFgPassText()
{
	using ForjaLang::T;
	using ForjaLang::TF;
	char label[256];
	const int pass = g_forja_fg_pass.load(std::memory_order_relaxed);
	std::snprintf(label, sizeof(label), TF("Cuadros generados:  < %s >"),
		T(pass == 3 ? N_("Mezcla") : pass == 2 ? N_("Nuevos") : N_("Clásicos")));
	PS4GameMenu::SetRowText(PS4GameMenu::ROW_FG_PASS, label,
		s_fg_pass_old_marker ?
			T("Clásicos: el archivo vm-fg-pase-viejo los pide para todos los juegos") :
			T("Cómo arma la generación de cuadros el cuadro del medio. Mezcla: mezcla los dos cuadros (sin pedazos rotos, con algo de imagen doble; casi no gasta). Nuevos y Clásicos: mueven cada parte de la imagen (más nítido, pero en lo rápido pueden romper al personaje). Cámbialo jugando para comparar. Se guarda para este juego"));
}

// 224 in the app: "Gráficos ligeros", the GS without mipmaps and with the minimum blending (PCSX2's [EmuCore/GS] hw_mipmap and
// accurate_blending_unit for this game, read from the running settings).
static bool LightGraphicsOn()
{
	return !EmuConfig.GS.HWMipmap && EmuConfig.GS.AccurateBlendingUnit == AccBlendLevel::Minimum;
}

static void PublishLightGraphicsText()
{
	using ForjaLang::T;
	using ForjaLang::TF;
	char label[256];
	std::snprintf(label, sizeof(label), TF("Gráficos ligeros:  < %s >"), T(LightGraphicsOn() ? N_("Sí") : N_("No")));
	PS4GameMenu::SetRowText(PS4GameMenu::ROW_LIGHT_GFX, label,
		T("Prueba: las texturas sin niveles de lejos (mipmaps) y la mezcla de colores mínima, para que el GS tenga menos trabajo. Lo lejano se ve más granulado y el agua puede cambiar de color. Se guarda para este juego"));
}

// 322 in the app (test version): "Dibujo repetido" ([Forja] GSDibujoRepetido): No / Medir / Sí / A/B.
static void PublishFreeFrameText() // 404 in the app
{
	using ForjaLang::T;
	using ForjaLang::TF;
	char label[256];
	std::snprintf(label, sizeof(label), TF("60 FPS donde quepa:  < %s >"), T(s_free_frame.mode != 0 ? N_("Sí") : N_("No")));
	PS4GameMenu::SetRowText(PS4GameMenu::ROW_FREE_FRAME, label,
		T("El juego arma como mucho 30 cuadros por segundo. Con Sí, donde a la consola le alcanza pasa de 30, hasta 60, a la misma velocidad. Si algo del juego se porta raro, o prefieres los 30 parejos, ponlo en No. Se guarda para este juego"));
}

static void PublishGsRepeatText()
{
	using ForjaLang::T;
	using ForjaLang::TF;
	static constexpr const char* names[] = {N_("No"), N_("Medir"), N_("Sí"), N_("A/B")};
	char label[256];
	std::snprintf(label, sizeof(label), TF("Dibujo repetido:  < %s >"), T(names[std::clamp(s_gs_rep, 0, 3)]));
	PS4GameMenu::SetRowText(PS4GameMenu::ROW_GS_REPEAT, label,
		T("Prueba (322): cuando el juego repite un dibujo con el mismo estado que el anterior (Dragon Ball), el GS puede saltarse la búsqueda de texturas y el armado del dibujo. Medir solo cuenta y compara, sin cambiar nada; Sí lo usa; A/B lo alterna cada dos ventanas para medirlo. Si encuentra una diferencia, se apaga solo hasta reiniciar el juego. Se guarda para este juego"));
}

// Compilation 132: the three new rows of No tocar.
static void PublishTestRowsText()
{
	using ForjaLang::T;
	using ForjaLang::TF;
	char label[256];
	std::snprintf(label, sizeof(label), TF("Código listo al arrancar:  < %s >"), T(s_code_ahead_game ? N_("Sí") : N_("No")));
	PS4GameMenu::SetRowText(PS4GameMenu::ROW_CODE_AHEAD, label,
		T("Prueba: Forja recuerda qué partes del juego tradujo en partidas anteriores y las traduce de antemano en los ratos libres, para que no den tirones al llegar a ellas. La primera partida solo aprende; se nota desde la segunda. Si el juego falla, ponlo en No. Se guarda para este juego"));
	std::snprintf(label, sizeof(label), TF("Saltos rápidos del VU1:  < %s >"), T(s_vu_jumps_game ? N_("Sí") : N_("No")));
	PS4GameMenu::SetRowText(PS4GameMenu::ROW_VU_JUMPS, label,
		T("Prueba: los saltos de los programas del VU1 se resuelven sin salir del código traducido. Alivia el VU1 en los juegos que lo llenan (God of War). Si la imagen se rompe o el juego falla, ponlo en No. Se guarda para este juego"));
	std::snprintf(label, sizeof(label), TF("Cuadros generados con margen:  < %s >"), T(s_fg_margin ? N_("Sí") : N_("No"))); // compilation 136
	PS4GameMenu::SetRowText(PS4GameMenu::ROW_FG_MARGIN, label,
		T("Prueba: con la generación de cuadros prendida, solo arma un cuadro cuando a la consola le sobra tiempo. Así generar nunca le quita velocidad al juego y no se apaga sola. Se guarda para este juego"));
	std::snprintf(label, sizeof(label), TF("Empujón de cuadros:  < %s >"), T(s_frame_push ? N_("Sí") : N_("No")));
	PS4GameMenu::SetRowText(PS4GameMenu::ROW_FRAME_PUSH, label,
		T("Prueba: cuando el juego queda dando menos cuadros que hace un momento aunque a la consola le sobre fuerza, sube la CPU de la PS2 dos segundos y la devuelve. Sirve con la CPU de la PS2 por debajo de 100 %. Se guarda para este juego"));
}

// Compilation 131: "Modo seguro".
static void PublishSafeModeText()
{
	using ForjaLang::T;
	using ForjaLang::TF;
	static constexpr const char* names[] = {N_("No"), N_("Parcial"), N_("Total")};
	char label[256];
	std::snprintf(label, sizeof(label), TF("Modo seguro:  < %s >"), T(names[std::clamp(s_safe_mode, 0, 2)]));
	// Compilation 140: the guardian goes one suspect at a time; the row says which it turned off (changing the row clears them).
	std::string description = T("Si este juego se cierra, se traba o se ve mal, prueba Parcial y después Total: apagan mejoras internas de velocidad, y el juego puede ir más lento. Si una partida termina mal, Forja apaga por su cuenta una mejora sospechosa por vez. Se guarda para este juego");
	if (!s_profile.guard_off.empty())
	{
		char off[256];
		std::snprintf(off, sizeof(off), TF("Forja ya apagó en este juego: %s"), s_profile.guard_off.c_str());
		description += std::string(". ") + off;
	}
	PS4GameMenu::SetRowText(PS4GameMenu::ROW_SAFE_MODE, label, description.c_str());
}

// Compilation 130: "Disco sin esperas".
static void PublishDiscNoWaitText()
{
	using ForjaLang::T;
	using ForjaLang::TF;
	char label[256];
	std::snprintf(label, sizeof(label), TF("Disco sin esperas:  < %s >"), T(s_disc_no_wait_game ? N_("Sí") : N_("No")));
	PS4GameMenu::SetRowText(PS4GameMenu::ROW_DISC_NO_WAIT, label,
		T("Prueba: cuando el juego pide algo del disco y la PS4 todavía no lo leyó, el emulador sigue andando en vez de congelarse a esperarlo. Sirve con las cargas rápidas del disco (Bully). Si una carga se traba o un video se corta, ponlo en No. Se guarda para este juego"));
}

// Compilation 128: "CPU sin tirones".
static void PublishCpuSeamlessText()
{
	using ForjaLang::T;
	using ForjaLang::TF;
	char label[256];
	std::snprintf(label, sizeof(label), TF("CPU sin tirones:  < %s >"), T(s_cpu_seamless_game ? N_("Sí") : N_("No")));
	PS4GameMenu::SetRowText(PS4GameMenu::ROW_CPU_SEAMLESS, label,
		T("Prueba: al cambiar la velocidad de la CPU de la PS2, el emulador ya no borra el código traducido del juego y cambia sin dar tirones. Con el CPU automático prendido, este sigue la escena en un segundo: baja en lo pesado y sube al salir. Si el juego se cierra o se traba, ponlo en No. Se guarda para este juego"));
}

// Compilation 124: "Revisión rápida del código".
static void PublishFastCodeText()
{
	using ForjaLang::T;
	using ForjaLang::TF;
	char label[256];
	std::snprintf(label, sizeof(label), TF("Revisión rápida del código:  < %s >"), T(s_fast_code_game ? N_("Sí") : N_("No")));
	PS4GameMenu::SetRowText(PS4GameMenu::ROW_FAST_CODE_CHECK, label,
		T("Prueba: el EE deja de revisar el código del juego antes de cada bloque y trabaja menos. Algunos juegos que cambian su propio código (GTA San Andreas) no arrancan así: si el juego se cierra o se traba, ponlo en No. Se guarda para este juego"));
}

static void PublishDrawThreadText()
{
	using ForjaLang::T;
	using ForjaLang::TF;
	char label[256];
	std::snprintf(label, sizeof(label), TF("Grabar dibujos en otro hilo:  < %s >"), T(s_draw_thread ? N_("Sí") : N_("No")));
	PS4GameMenu::SetRowText(PS4GameMenu::ROW_DRAW_THREAD, label,
		T("Prueba: la gráfica se graba en un núcleo libre y el GS sigue. Si el juego se cierra o se ve mal, ponlo en No. Se guarda para este juego"));
}

// Compilation 77: "Reportar este juego" (SendReport, PublishReportText): the player's word for it, and when the last one went.
// Compilation 79 (Joseph, 2026-10-23: "también tienen que poner mal, bien, bueno ... perfecto"): five words, worst to best, starting
// in the middle so the word is the player's, not ours.
static constexpr const char* REPORT_RATINGS[] = {N_("Pésimo"), N_("Mal"), N_("Regular"), N_("Bien"), N_("Perfecto")};
static constexpr int REPORT_RATING_COUNT = static_cast<int>(std::size(REPORT_RATINGS));
static int s_report_rating = 2; // "Regular"
// Compilation 110: whether the player ever moved the word. The 19 reports from Joseph's PS4 of 2026-11-02/03 all said "Regular", the word
// the row starts on: X sends at once, so an untouched word said nothing. It now goes as "Regular (sin elegir)".
static bool s_report_rating_chosen = false;
// Compilation 80: what went wrong, the half of "compatible" no meter sees (the picture, the sound, the controls).
static constexpr const char* REPORT_ISSUES[] = {N_("Nada en especial"), N_("Va lento"), N_("Fallos de imagen"),
	N_("Fallos de sonido"), N_("Los controles"), N_("Se cuelga o se cierra")};
static constexpr int REPORT_ISSUE_COUNT = static_cast<int>(std::size(REPORT_ISSUES));
static int s_report_issue = 0;
// Compilation 86: the player's own words for the report (Joseph, 2026-10-24: "para agregar comentarios, un comentario
// adicional"), UTF-8, 200 characters at most; it goes with the next report and is cleared after it.
static std::string s_report_comment;
// Compilation 87: ready phrases for the comment, with Left/Right on its row, for when the keyboard doesn't open (in the 86
// it never did) or for a quick one. In the player's language.
static constexpr const char* REPORT_PHRASES[] = {N_("Se ve pixelado"), N_("La imagen parpadea"), N_("Faltan cosas en la pantalla"),
	N_("Colores raros"), N_("Va lento en las peleas o en el juego"), N_("Va lento en los menús o en los videos"), N_("Da tirones"),
	N_("Se corta el sonido")};
static constexpr int REPORT_PHRASE_COUNT = static_cast<int>(std::size(REPORT_PHRASES));
static int s_report_phrase = -1;
// Compilation 88: where it shows, the part only the player sees (Joseph, 2026-10-25: "queremos comentarios específicos...
// lo que nosotros no podemos ver"). Left/Right on its row; it goes in Spanish in the report, as these lists are written.
static constexpr const char* REPORT_WHERE[] = {N_("En los personajes"), N_("En el fondo o el escenario"), N_("En el público"),
	N_("En los textos o los menús"), N_("En las luces, los brillos o las sombras"), N_("En toda la pantalla"),
	N_("Al empezar o al terminar una pelea o canción"), N_("En los videos")};
static constexpr int REPORT_WHERE_COUNT = static_cast<int>(std::size(REPORT_WHERE));
// 697 in the app: with "Los controles" that row asks what the controller does instead. The report F-DF2C (2026-12-31) said the controls
// failed and nothing else, and no meter sees it.
static constexpr int REPORT_ISSUE_CONTROLS = 4; // in REPORT_ISSUES
static constexpr const char* REPORT_PAD[] = {N_("No responde"), N_("Se mueve solo"), N_("Los botones están cambiados"),
	N_("Responde tarde"), N_("No vibra"), N_("El segundo mando no funciona")};
static constexpr int REPORT_PAD_COUNT = static_cast<int>(std::size(REPORT_PAD));
static int s_report_where = -1; // in REPORT_WHERE, or in REPORT_PAD with "Los controles"
static bool ReportAsksPad()
{
	return s_report_issue == REPORT_ISSUE_CONTROLS;
}

// Compilation 86: the PS4's own keyboard (the system's IME dialog) for the comment. The SDK has no stub library for it
// (libSceImeDialog), so its module and the common dialogs' are loaded and their functions found by name the first time; if
// anything fails the row says so, and the report goes without a comment. While it is open the menu reads no buttons.
namespace ForjaKeyboard
{
	// OrbisImeDialogSetting (orbis/_types/ime_dialog.h) with the PS4's 16-bit characters: the header's wchar_t is 32-bit here.
	struct Setting
	{
		uint32_t user_id;
		int32_t type;
		uint64_t supported_languages;
		int32_t enter_label;
		int32_t input_method;
		void* filter;
		uint32_t option;
		uint32_t max_text_length;
		char16_t* input_text_buffer;
		float posx, posy;
		int32_t horizontal_alignment, vertical_alignment;
		const char16_t* placeholder;
		const char16_t* title;
		int8_t reserved[16];
	};
	static_assert(sizeof(Setting) == 96, "the IME dialog's setting");
	struct Result
	{
		int32_t end_status; // 0 OK, 1 cancelled, 2 aborted
		int8_t reserved[12];
	};

	static constexpr uint32_t MaxLength = 200;
	static int32_t (*s_init)(const Setting*, void*) = nullptr;
	static int32_t (*s_status)() = nullptr; // 0 none, 1 running, 2 finished
	static int32_t (*s_result)(Result*) = nullptr;
	static int32_t (*s_term)() = nullptr;
	static bool s_loaded = false, s_failed = false, s_open = false;
	static char16_t s_buffer[MaxLength + 1];
	static char16_t s_title[64];
	static std::string s_opened_with; // compilation 88: the text it opened with
	static bool s_secret = false; // 570 in the app: a password. It shows dots, and nothing of it is left behind

	using ForjaTeclado::ToUtf16;
	using ForjaTeclado::ToUtf8;

	// Compilation 87: a loaded module's handle, found among the app's modules by its name ("libSceImeDialog" is
	// "libSceImeDialog.sprx" there). -1 if it isn't loaded.
	static int FindModule(const char* name)
	{
		OrbisKernelModule handles[256];
		size_t count = 0;
		if (sceKernelGetModuleList(handles, std::size(handles), &count) != 0)
			return -1;
		const size_t length = std::strlen(name);
		for (size_t i = 0; i < std::min(count, std::size(handles)); i++)
		{
			OrbisKernelModuleInfo info{};
			info.size = sizeof(info);
			if (sceKernelGetModuleInfo(handles[i], &info) == 0 && std::strncmp(info.name, name, length) == 0 &&
				(info.name[length] == '.' || info.name[length] == '\0'))
				return static_cast<int>(handles[i]);
		}
		return -1;
	}

	static bool Load()
	{
		if (s_loaded || s_failed)
			return s_loaded;
		// Compilation 87: through the system's module loader, as the PS4's own apps load them, and then found by name. The 86
		// loaded them from /system/common/lib, and that path isn't there for this app (0x80020002, "no such file", both;
		// Joseph, 2026-10-25): the keyboard never opened. That way stays as the last try.
		const int common_load = sceSysmoduleLoadModuleInternal(ORBIS_SYSMODULE_INTERNAL_COMMON_DIALOG);
		const int ime_load = sceSysmoduleLoadModule(ORBIS_SYSMODULE_IME_DIALOG);
		int common = FindModule("libSceCommonDialog");
		int ime = FindModule("libSceImeDialog");
		if (common < 0)
			common = static_cast<int>(sceKernelLoadStartModule("/system/common/lib/libSceCommonDialog.sprx", 0, nullptr, 0, nullptr, nullptr));
		if (ime < 0)
			ime = static_cast<int>(sceKernelLoadStartModule("/system/common/lib/libSceImeDialog.sprx", 0, nullptr, 0, nullptr, nullptr));
		ProbeLog("Keyboard: system loader %#x (common dialogs) and %#x (keyboard)\n", static_cast<unsigned>(common_load),
			static_cast<unsigned>(ime_load));
		void* common_init = nullptr;
		if (common >= 0)
			sceKernelDlsym(common, "sceCommonDialogInitialize", &common_init);
		if (ime >= 0)
		{
			sceKernelDlsym(ime, "sceImeDialogInit", reinterpret_cast<void**>(&s_init));
			sceKernelDlsym(ime, "sceImeDialogGetStatus", reinterpret_cast<void**>(&s_status));
			sceKernelDlsym(ime, "sceImeDialogGetResult", reinterpret_cast<void**>(&s_result));
			sceKernelDlsym(ime, "sceImeDialogTerm", reinterpret_cast<void**>(&s_term));
		}
		const bool found = common_init && s_init && s_status && s_result && s_term;
		const int32_t common_result = found ? reinterpret_cast<int32_t (*)()>(common_init)() : -1;
		ProbeLog("Keyboard: common dialog module %#x, keyboard module %#x, functions %s, common dialogs %#x\n",
			static_cast<unsigned>(common), static_cast<unsigned>(ime), found ? "found" : "missing", static_cast<unsigned>(common_result));
		s_loaded = found;
		s_failed = !found;
		return s_loaded;
	}

	// Opens the keyboard over the menu with `current` in it. False if it can't. kind (570 in the app): ForjaTeclado::Clase.
	static bool Open(OrbisUserServiceUserId user, const char* title, const std::string& current, int kind = 0)
	{
		if (s_open || !Load())
			return false;
		std::fill(std::begin(s_buffer), std::end(s_buffer), char16_t{0}); // 630 in the app: nothing of the one before
		ToUtf16(current, s_buffer, MaxLength + 1);
		s_opened_with = current; // compilation 88
		ToUtf16(title, s_title, std::size(s_title));
		Setting setting{};
		setting.user_id = static_cast<uint32_t>(user);
		setting.max_text_length = MaxLength;
		setting.input_text_buffer = s_buffer;
		setting.posx = 960.0f;
		setting.posy = 540.0f;
		setting.horizontal_alignment = 1; // centre
		setting.vertical_alignment = 1;
		setting.title = s_title;
		s_secret = ForjaTeclado::EsClave(kind);
		int32_t result = -1;
		int ways = 0;
		const ForjaTeclado::Intento* const way = ForjaTeclado::Intentos(kind, ways); // 630 in the app
		for (int i = 0; i < ways && result != 0; i++)
		{
			setting.type = way[i].tipo;
			setting.option = way[i].opcion;
			result = s_init(&setting, nullptr);
			if (result != 0 && kind != 0)
				ProbeLog("Keyboard: refused (%#x) kind %d, type %d, options %#x\n", static_cast<unsigned>(result), kind, setting.type, setting.option);
		}
		OrbisUserServiceUserId initial = ORBIS_USER_SERVICE_USER_ID_INVALID;
		sceUserServiceGetInitialUser(&initial);
		ProbeLog("Keyboard: open %#x (%s%s)\n", static_cast<unsigned>(result), user == initial ? "the console's first user" : "another user",
			kind == ForjaTeclado::Clave ? ", a password" : kind == ForjaTeclado::ClaveVisible ? ", a password that shows" : ""); // compilation 88
		s_open = result == 0;
		return s_open;
	}

	// While open, and on the poll it closes on: true. When it closes with OK, `text` gets what was written (`done` true).
	static bool Busy(std::string& text, bool& done)
	{
		done = false;
		if (!s_open)
			return false;
		if (s_status() == 1)
			return true;
		Result result{};
		const int32_t got = s_result(&result);
		s_term();
		s_open = false;
		done = got == 0 && result.end_status == 0;
		// Compilation 88: closed with Circle ("cancel"), what was written stays if the system left it in the buffer. Joseph's
		// test of the 87 (2026-10-25): the keyboard opened, and 9 of its 10 closes were cancels with nothing kept; on the PS4's
		// keyboard Circle closes it as a cancel, and only R2 or its "Listo" key closes it with the text.
		const std::string buffer = ToUtf8(s_buffer);
		if (s_secret) // 570 in the app
		{
			std::fill(std::begin(s_buffer), std::end(s_buffer), char16_t{0});
			done = done || (got == 0 && result.end_status == 1 && !buffer.empty()); // closed with Circle, as below
			if (done)
				text = buffer;
			ProbeLog("Keyboard: closed (result %#x, end %d, a password)\n", static_cast<unsigned>(got), result.end_status);
			return true;
		}
		const bool kept = !done && got == 0 && result.end_status == 1 && !buffer.empty() && buffer != s_opened_with;
		if (done || kept)
			text = buffer;
		done = done || kept;
		ProbeLog("Keyboard: closed (result %#x, end %d, %zu bytes%s)\n", static_cast<unsigned>(got), result.end_status,
			done ? text.size() : buffer.size(), kept ? ", closed with Circle: kept" : done ? "" : " in the buffer, not kept");
		return true; // the button that closed it is not the menu's
	}

	static bool Failed() { return s_failed; }
} // namespace ForjaKeyboard

// 682 in the app: the room's voice, in "En línea". Without a room there are no rows.
static ForjaVoz::Vista s_voice_shown;
static void PublishVoiceText()
{
	using ForjaLang::T;
	const ForjaVoz::Vista v = s_voice_shown = ForjaVoz::Ver();
	unsigned offered = v.hay ? 1 : 0;
	if (v.hay)
	{
		const ForjaEnLinea::Vista room = ForjaEnLinea::Ver();
		PS4GameMenu::SetRowText(PS4GameMenu::ROW_VOICE_MIC, std::string(T("Micrófono")) + ": " + ForjaVoz::TextoMicro(v), ForjaVoz::AyudaMicro(v));
		PS4GameMenu::SetRowText(PS4GameMenu::ROW_VOICE_VOLUME, ForjaLang::F("%s: %d %%", T("Volumen de las voces"), v.volumen), ForjaVoz::AyudaVolumen());
		for (int i = 0; i < 4; i++)
			if (i < room.lugares && i != room.yo && room.persona[i].esta)
			{
				const auto& one = v.persona[i];
				offered |= 2u << i;
				PS4GameMenu::SetRowText(PS4GameMenu::ROW_VOICE_P1 + static_cast<unsigned>(i), ForjaSala::Nombre(room, i) + ": " +
					(one.callado ? T("Silenciado") : one.habla ? T("Hablando") : one.micro ? T("Con micrófono") : T("Sin micrófono")),
					one.callado ? T("X para volver a oír su voz") : T("X para no oír su voz"));
			}
	}
	PS4GameMenu::g_voice_offered.store(offered, std::memory_order_relaxed);
	// Whoever left, or the end of the room: not on a row that isn't there any more, whoever asked for the texts.
	if (s_game_menu_selection >= PS4GameMenu::ROW_VOICE_MIC && s_game_menu_selection <= PS4GameMenu::ROW_VOICE_P4 &&
		PS4GameMenu::RowHidden(s_game_menu_selection))
		s_game_menu_selection = PS4GameMenu::FirstShownRow(PS4GameMenu::TabOfRow(s_game_menu_selection));
}

static double s_report_last_sent = -1000.0;
static bool s_report_too_soon = false;
static ForjaReport::Status s_report_shown = ForjaReport::Status::Idle;
static void PublishReportText();

// 655 in the app: what the panel has in a match; 656: and the room made from a game.
static void PublishOnlineRows()
{
	using ForjaLang::T;
	using ForjaLang::TF;
	const bool on = s_online && s_online_playing && !s_online_ended;
	PS4GameMenu::g_match.store(!s_online ? PS4GameMenu::Match::None : on ? PS4GameMenu::Match::On : PS4GameMenu::Match::Alone, std::memory_order_relaxed);
	bool without = false;
	if (on)
	{
		if (s_game_menu_selection != PS4GameMenu::ROW_LEAVE_ROOM)
			s_leave_asked = false;
		const ForjaEnLinea::Vista v = ForjaEnLinea::Ver();
		const int who = s_online_still ? s_online_wait_told : -1;
		int others = 0;
		for (int i = 0; i < ForjaEnLinea::kLugares; i++)
			others += i != v.yo && i != who && v.persona[i].esta;
		without = who >= 0 && v.anfitrion && (others > 0 || v.vuelven);
		if (without)
			PS4GameMenu::SetRowText(PS4GameMenu::ROW_GO_ON_WITHOUT, ForjaLang::F(TF("Seguir sin %s"), ForjaSala::Nombre(v, who).c_str()),
				v.vuelven ? T("X: sigues jugando, y esa persona puede volver cuando quiera") : T("X: esa persona sale de la sala y los demás siguen jugando"));
		PS4GameMenu::SetRowText(PS4GameMenu::ROW_LEAVE_ROOM, T("Dejar la sala y seguir solo"),
			s_leave_asked ? std::string(T("X otra vez para salir de la sala")) :
							std::string(v.anfitrion ? T("Tú creaste la sala: si sales, se acaba para todos.") : T("Los demás siguen sin ti.")) + " " +
								ForjaSala::AlQuedarSolo(v));
	}
	else if (!s_online)
		PS4GameMenu::RoomHereText();
	const bool back = s_online && !on && (s_online_back || ForjaVolver::HayVuelta()); // 675 in the app
	if (back)
		PS4GameMenu::SetRowText(PS4GameMenu::ROW_COME_BACK, s_online_back ? T("Llamando a la sala...") : T("Volver a la partida"),
			s_online_back ? T("Puedes cerrar el menú: el juego sigue, y en cuanto contesten vuelves con ellos") :
							T("X: entras otra vez en la sala, justo por donde van los demás"));
	PS4GameMenu::g_come_back_offered.store(back, std::memory_order_relaxed);
	PS4GameMenu::g_go_on_offered.store(without, std::memory_order_relaxed);
	if (PS4GameMenu::RowHidden(s_game_menu_selection))
		s_game_menu_selection = PS4GameMenu::ROW_RESUME;
}

static void PublishGameMenu()
{
	PublishOnlineRows(); // 655 in the app
	PublishAutoNotes(); // compilation 76
	PublishCrowdText(); // compilation 82
	PublishNetText(); // compilation 144
	PublishVoiceText(); // 682 in the app
	PublishPlayersText(); // 563 in the app
	PublishAchievementsText(); // 570 in the app
	PublishButtonsAndBrightnessText(); // 579 in the app
	PublishDrawThreadText(); // compilation 116
	PublishSwJitText(); // compilation 117
	PublishFpuExactText(); // compilation 120
	PublishIopFastText(); // compilation 120
	PublishIopSleepText(); // compilation 122
	PublishCpuAutoUpText();
	PublishFastCodeText(); // compilation 124
	PublishVu1FastText(); // compilation 126
	PublishEffectsAheadText(); // compilation 127
	PublishSkipRepeatsText(); // compilation 128
	PublishLightGraphicsText(); // 224 in the app
	PublishGsRepeatText(); // 322 in the app (test version)
	PublishFreeFrameText(); // 404 in the app
	PublishFgPassText(); // 229 in the app
	PublishCpuSeamlessText(); // compilation 128
	PublishDiscNoWaitText(); // compilation 130
	PublishSafeModeText(); // compilation 131
	PublishTestRowsText(); // compilation 132
	PublishCycleSkipText(); // compilation 100
	PublishSpeedLimitText();
	PublishImageOptionsText(); // compilation 104
	PublishReportText();
	PS4GameMenu::InGameMenuState state;
	state.visible = s_game_menu_open;
	state.selected = s_game_menu_selection;
	state.upscale = s_game_upscale;
	state.upscale_from = s_res_gave_from; // 464 in the app
	state.max_upscale = s_max_game_upscale;
	state.aspect = s_game_aspect;
	state.sharpness = s_game_sharpness;
	state.show_overlay = s_game_show_performance_overlay;
	state.ee_rate = ForjaCpuPs2::Paso(s_game_ee_rate, s_game_ee_fixed); // 628 in the app
	state.video = VideoMenuValue();
	state.video_origin = static_cast<unsigned>(std::max(s_profile.video_mode_origin, s_profile.video_ee_rate_origin));
	state.frame_gen = !g_orbis_fg_wanted ? 0u : s_fg_cap ? 3u : g_orbis_fg_fluid ? 2u : 1u;
	state.frame_gen_origin = static_cast<unsigned>(s_profile.frame_gen_origin);
	state.cores = CoresMenuValue();
	state.cores_origin = static_cast<unsigned>(s_profile.cores_origin);
	state.has_factory = s_profile.has_factory;
	state.has_player = s_profile.has_player;
	state.slot = s_state_slot;
	state.slot_used = s_state_slot_used;
	state.action = s_state_action;
	state.cpu_auto = static_cast<unsigned>(-s_cpu_auto_floor);
	// 628 in the app: counted in the row's steps, that has more of them over 130 % than EECycleRate.
	state.cpu_auto_steps = s_cpu_auto_steps <= 0 ? 0u :
		static_cast<unsigned>(std::max(state.ee_rate - ForjaCpuPs2::Paso(s_game_ee_rate - static_cast<int>(s_cpu_auto_steps), s_game_ee_fixed), 0));
	state.cpu_auto_origin = static_cast<unsigned>(s_profile.cpu_auto_origin);
	state.gs_skip = static_cast<unsigned>(s_gs_skip_mode);
	state.gs_skip_active = g_forja_gs_skip_active.load(std::memory_order_relaxed);
	state.gs_skip_origin = static_cast<unsigned>(s_profile.gs_skip_origin);
	if (s_panel_live)
		return PS4GameMenu::SetInGameMenuLive(state, s_online_still);
	PS4GameMenu::SetInGameMenu(state);
}

namespace ImGuiManager
{
	void SetPerformanceHUDVisible(bool visible);
}

static void ApplyPerformanceOverlay()
{
	const bool visible = s_game_show_performance_overlay;
	MTGS::RunOnGSThread([visible]() { ImGuiManager::SetPerformanceHUDVisible(visible); });
	MTGS::WaitGS(false, false, false);
	ProbeLog("Performance overlay: %s (session only)\n", visible ? "shown" : "hidden");
}

// Forja SX2 (compilation 44): the picture's sharpness, PCSX2's own presentation options. 0 smooth: the scaled picture blended
// (PCSX2's default); 1 sharp bilinear; 2 and 3 AMD's FidelityFX CAS, sharpening while it scales to the TV (Dolphin for PS4
// got sharper pictures from AMD's FSR 1 in v04.14; CAS is the same family and PCSX2 has it), at 50 and 90; 4 no filter.
// Joseph, 2026-10-18: the picture looked "blurry, like old TVs".
static void ApplyGameSharpness(unsigned sharpness, bool save)
{
	const unsigned value = std::min(sharpness, 4u);
	const GSPostBilinearMode present = value == 1 ? GSPostBilinearMode::BilinearSharp :
	                                   value == 4 ? GSPostBilinearMode::Off : GSPostBilinearMode::BilinearSmooth;
	const GSCASMode cas = (value == 2 || value == 3) ? GSCASMode::SharpenAndResize : GSCASMode::Disabled;
	const u8 amount = value == 3 ? 90 : 50;
	EmuConfig.GS.LinearPresent = present;
	EmuConfig.GS.CASMode = cas;
	EmuConfig.GS.CAS_Sharpness = amount;
	MTGS::ApplySettings();
	MTGS::WaitGS(false, false, false);
	ProbeLog("Sharpness applied: %u (present=%d cas=%d amount=%u)\n", value, static_cast<int>(present), static_cast<int>(cas), amount);
	if (save)
	{
		SavePlayerProfile("Sharpness", [present, cas, amount](INISettingsInterface& ini) {
			ini.SetIntValue("EmuCore/GS", "linear_present_mode", static_cast<int>(present));
			ini.SetIntValue("EmuCore/GS", "CASMode", static_cast<int>(cas));
			ini.SetIntValue("EmuCore/GS", "CASSharpness", amount);
		}, false);
	}
}

static void ApplyGameAspect(unsigned aspect)
{
	const auto value = static_cast<AspectRatioType>(std::clamp(aspect, 0u, 4u));
	// ApplySettings copies the CPU-side EmuConfig into GSConfig on the GS
	// thread. Calling ApplySettings from inside a GS callback queues a nested
	// callback and leaves the displayed aspect unchanged.
	EmuConfig.GS.AspectRatio = value;
	EmuConfig.CurrentAspectRatio = value;
	MTGS::ApplySettings();
	MTGS::WaitGS(false, false, false);
	ProbeLog("Aspect ratio applied: index=%u\n", aspect);
}

static const char* ProfileOriginName(ForjaGameProfile::Origin origin)
{
	return origin == ForjaGameProfile::Origin::Player ? "player" : origin == ForjaGameProfile::Origin::Factory ? "factory" :
	       origin == ForjaGameProfile::Origin::Lab ? "pruebas.ini" : origin == ForjaGameProfile::Origin::Safe ? "modo seguro" : "global";
}

// Forja SX2: makes the game's profile current: video mode, frame generation and cores. Its PCSX2 keys are not here: PCSX2
// reads them itself, as the game settings layer (VMManager::UpdateGameSettingsLayer).
// 512 in the app: what a game needed the last time, from its start this time. Each start learnt it again: Need for Speed Most Wanted ran 15 s at
// 33-35 frames a second until its GS thread was seen full and got its second thread, and Bully 20 s until its PS2 CPU was as high as it fits
// (2026-12-23, 21 starts). One small file a game, next to the 488's (cache/ritmo), only for the build that wrote it: a new one learns again.
// What holds a game back is still watched: the PS2 CPU comes down as always where it doesn't fit.
struct LearnedRates
{
	std::string path;
	bool two_threads = false; // GsDosHilos = 5 went to two
	int ee_percent = 0; // where EEPorcientoSiPuede was, on average (0: it isn't known)
	int needed = 0; // UpdateEERateNeeded's answer: 1 yes, 2 yes and all at once, 3 no; 522 in the app: 4 and 5, yes in one session only so far
	u32 count = 0, code = 0; // where the game's own limit of frames is (436)
	double ee_mean = 0.0, ee_time = 0.0, two_time = 0.0, last = 0.0, saved_at = -1000.0;
};
static LearnedRates s_learned;

static void ReadLearnedRates()
{
	s_learned = {};
	// In speedrun mode (723) only if the game needs its GS in two threads, which is how the PS4 works and not how the PS2 does, and nothing is written.
	const bool speedrun = s_profile.timer == ForjaCrono::Speedrun && !ForjaParejo::On();
	if (s_profile.serial.empty() || s_profile.crc == 0 || (s_profile.learn_rates <= 0 && !speedrun) || s_ps1_game)
		return;
	char name[192];
	std::snprintf(name, sizeof(name), "/data/ForjaSX2/cache/ritmo/%s_%08X.aprendido%s.txt", Path::SanitizeFileName(s_profile.serial).c_str(),
		s_profile.crc, AutotestRunning() ? ".prueba" : ""); // a test's steps don't change what the player's session starts with
	s_learned.path = speedrun ? "" : name;
	std::FILE* f = std::fopen(name, "r");
	if (!f)
		return;
	int build = 0, two = 0, percent = 0, needed = 0;
	unsigned count = 0, code = 0;
	const bool read = std::fscanf(f, "aprendido 2 %d %d %d %d %x %x", &build, &two, &percent, &needed, &count, &code) == 6;
	std::fclose(f);
	if (!read || build != FORJA_BUILD_NUMBER)
		return;
	s_learned.two_threads = two == 1;
	if (speedrun)
		return;
	s_learned.ee_percent = percent >= 100 && percent <= 300 ? percent : 0;
	s_learned.needed = needed >= 1 && needed <= 5 ? needed : 0;
	if (count >= 0x1000 && count < 0x02000000 && code >= 0x1000 && code < 0x02000000 && (code & 3) == 0)
	{
		s_free_frame_found[0] = s_profile.crc;
		s_free_frame_found[1] = s_learned.count = count;
		s_free_frame_found[2] = s_learned.code = code;
	}
	ProbeLog("Learnt the last time (512): GS threads %d, PS2 CPU %d %%, over 100 %% without a profile %s, its limit of frames %08x %08x\n",
		two == 1 ? 2 : 1, s_learned.ee_percent, needed == 1 ? "yes" : needed == 2 ? "yes, at once" : needed == 3 ? "no" :
			needed >= 4 ? "yes, once" : "not known", count, code);
}

static bool SaveLearnedRates()
{
	if (s_learned.path.empty())
		return false;
	mkdir("/data/ForjaSX2/cache", 0777);
	mkdir("/data/ForjaSX2/cache/ritmo", 0777);
	std::FILE* f = std::fopen(s_learned.path.c_str(), "w");
	if (!f)
		return false;
	std::fprintf(f, "aprendido 2 %d %d %d %d %x %x\n", FORJA_BUILD_NUMBER, s_learned.two_threads ? 1 : 0, s_learned.ee_percent, s_learned.needed,
		s_learned.count, s_learned.code);
	std::fclose(f);
	return true;
}

static void ApplyGameProfile(ForjaGameProfile::Values profile)
{
	const bool new_game = profile.serial != s_profile.serial || profile.crc != s_profile.crc; // compilation 76
	const int learnt_before = s_profile.learn_rates;
	s_profile = std::move(profile);
	s_buttons = s_profile.buttons.empty() ? ForjaBotones::Normal() : ForjaBotones::Leer(s_profile.buttons); // 579 in the app
	g_forja_brightness.store(std::clamp(s_profile.brightness, 50, 200), std::memory_order_relaxed);
	// 627 in the app: the game's own choice over the one for all. /data/ForjaSX2/vm-cruceta-no leaves both where they are.
	s_dpad_stick = (s_profile.dpad_stick < 0 ? s_dpad_stick_all : s_profile.dpad_stick != 0) && access("/data/ForjaSX2/vm-cruceta-no", F_OK) != 0;
	// 695 in the app: ditto. /data/ForjaSX2/vm-vibracion-no: no controller vibrates.
	s_vibration = access("/data/ForjaSX2/vm-vibracion-no", F_OK) == 0 ? 0 :
																		std::clamp(s_profile.vibration < 0 ? s_vibration_all : s_profile.vibration, 0, ForjaVibracion::Niveles - 1);
	TimerChosen(); // 723 in the app
	if (new_game || learnt_before != s_profile.learn_rates)
		ReadLearnedRates(); // 512 in the app
	// 512 in the app: EESiHaceFalta. What this session gave the game stays when a row of the menu is saved, unless the player now chose the
	// CPU's speed; one being tried counts as given, and is watched from there.
	if (new_game || !EENeededMay())
		s_ee_needed = {};
	if (EENeededMay())
	{
		EENeeded& e = s_ee_needed;
		if (new_game && (s_learned.needed == 1 || s_learned.needed == 2))
		{
			e.whole = s_learned.needed == 2;
			e.top = e.whole ? 150 : 200;
		}
		else if (new_game && s_learned.needed == 3)
		{
			e.tries = 2; // one more try this session, not none: the three could all have been in the same light place
			e.wait_until = 300.0; // and well into the game, not at its menu
		}
		// 522 in the app: up to the 521 a try in the middle counted as given: 200 % for the rest of the session in a game that gains nothing with it.
		e.cut = e.phase == 1;
		e.drop = e.top > 0 && e.by_frames && std::clamp(s_profile.free_frame, 0, 2) == 0 &&
				 !(s_free_frame_found[1] != 0 && s_free_frame_found[0] == s_profile.crc && ForjaFreeFrameOwn(s_free_frame_found[1], s_free_frame_found[2]));
		if (e.top > 0)
		{
			s_profile.ee_percent_can = e.top;
			if (e.whole)
				s_profile.ee_can_whole = 1;
		}
	}
	if (new_game && s_profile.safe_mode_expired)
		ProbeLog("Guardian: this game's Modo seguro was put by another build's guardian: every improvement is tried again (512)\n");
	// Compilation 131: a PS1 game keeps what it had until the 130. Of the improvements that are now on for every game, only the GS's
	// three stay on for it (the recorder, the software draws' JIT, the effects ready: the same renderer, on since the 118 and the 128).
	// The others change how the EE's code, the IOP and the disc are emulated, which PS1DRV uses in its own way, and none was tried
	// with a PS1 game (its start asks for the exact code validation, below in this file).
	if (s_ps1_game)
		s_profile.iop_fast = s_profile.iop_sleep = s_profile.skip_auto_fine = s_profile.cpu_auto_up = s_profile.fast_code =
			s_profile.cpu_seamless = s_profile.disc_no_wait = s_profile.hlines = s_profile.join_iopwait = // the last two: 346
			s_profile.iop_par = s_profile.vif_sinee = 0; // 405 in the app: on for every PS2 game since
	// 228 in the app: "Apoyo gráfico" (the 224) for every PS2 game whose profiles pick no cores plan: the sound and the helpers on
	// core 4, the GS recorder alone on core 5, the group 0-3 only for the EE, the VU1 and the GS. Shadow of the Colossus (224, 226, 227):
	// the EE -2.5 % a frame, 95 -> 98 % speed at CPU 60 %. L3+R3 > Núcleos takes another (Global: nucleos.txt); vm-nucleos-archivo
	// keeps nucleos.txt for every game.
	const bool cores_by_itself = !s_ps1_game && s_profile.cores.empty() && s_profile.cores_origin == ForjaGameProfile::Origin::Global &&
		access("/data/ForjaSX2/vm-nucleos-archivo", F_OK) != 0;
	s_cores_by_itself.store(cores_by_itself, std::memory_order_release);
	if (cores_by_itself)
	{
		s_profile.cores = CORE_PLANS[3];
		s_profile.cores_origin = ForjaGameProfile::Origin::Factory;
	}
	// 234 in the app: "GS aparte" (226) lost and left the menu; a profile that saved it runs "Apoyo gráfico" (same origin).
	if (SquashPlan(s_profile.cores) == SquashPlan(CORE_PLAN_GS_APART_226))
	{
		ProbeLog("Cores plan: \"GS aparte\" (226, lost) saved in this game's profile -> \"Apoyo gráfico\" (234 in the app)\n");
		s_profile.cores = CORE_PLANS[3];
	}
	s_fg_cpu_first = access("/data/ForjaSX2/vm-fg-cpu-libre", F_OK) != 0; // 228 in the app, "Generación primero"
	const int previous_video_ee_rate = s_video_ee_rate;
	s_video_mode_enabled = s_profile.video_mode >= 0 ? s_profile.video_mode != 0 : s_global_video_mode;
	s_video_ee_rate = s_profile.video_ee_rate <= 0 ? s_profile.video_ee_rate : VIDEO_EE_RATE;
	// Compilation 49: auto when the profile says 2, or when it leaves the video mode to the Settings page's "Sí".
	{
		const bool video_auto = s_video_mode_enabled && (s_profile.video_mode == 2 || s_profile.video_mode < 0);
		// Compilation 51: it starts from the fixed rate last chosen for the game (its VideoEECycleRate), 31 to 100 %.
		// Compilation 65: also when a new profile brings another one. Until 64 a game already on auto kept the old start:
		// Crash Nitro Kart's Ajustes recomendados left its movies starting at the player's 100 % (2026-10-20).
		if (video_auto && (!s_video_auto || s_video_ee_rate != previous_video_ee_rate))
		{
			s_video_auto_rate = std::clamp(s_video_ee_rate, VIDEO_AUTO_LOWEST, VIDEO_AUTO_HIGHEST);
			s_video_auto_ceiling = VIDEO_AUTO_HIGHEST;
			s_video_auto_floor = VIDEO_AUTO_LOWEST; // compilation 76
		}
		s_video_auto = video_auto;
		const bool was_gentle = s_video_gentle;
		s_video_gentle = video_auto && s_profile.video_gentle != 0; // 560; on for all since the 561
		if (s_video_gentle && !was_gentle && s_video_active) // changed from the menu while a movie plays
		{
			s_video_gentle_learnt = VIDEO_GENTLE_UNSET;
			GentleVideoStart();
		}
		s_video_smooth = s_profile.video_smooth != 0; // 560; on for all since the 561
		if (s_video_gentle)
			ProbeLog("Gentle video mode (560): on (%s); movies start at the game's own rate%s\n", ProfileOriginName(s_profile.video_gentle_origin),
				s_console_fast_cpu ? "" : ", 60 % at most");
	}
	const int frame_gen = s_profile.frame_gen >= 0 ? s_profile.frame_gen : (s_global_frame_gen ? 1 : 0);
	g_orbis_fg_wanted = !s_frame_gen_blocked && frame_gen != 0;
	s_fg_fluid_profile = frame_gen == 2;
	s_fg_cap = g_orbis_fg_wanted && frame_gen == 3; // 540 in the app, "30 fijos"
	g_forja_fg_cap.store(s_fg_cap, std::memory_order_relaxed);
	ForjaApplyFgFluid(); // compilation 65: fluid in a movie too
	// Compilation 45: a game without its own CpuAuto (player or factory) takes the Settings page's.
	// 440 in the app: a factory profile that turns it off was measured on a Pro with Boost, where something else regulates; a base PS4 or a Slim
	// keeps it, or it would have no way to keep the game's speed in the heavy places.
	const bool cpu_auto_of_the_pro = s_profile.cpu_auto_origin == ForjaGameProfile::Origin::Factory && s_profile.cpu_auto == 0 && !s_console_fast_cpu;
	s_cpu_auto_floor = s_profile.cpu_auto_origin == ForjaGameProfile::Origin::Global || cpu_auto_of_the_pro ? s_global_cpu_auto : s_profile.cpu_auto;
	// Compilation 47: "Saltar cuadros". Always on at 2; auto (1) starts off and UpdateGsSkip turns it on when the GS holds the game back.
	{
		// Compilation 140: the old Auto (1) is gone: a profile's Auto runs as "Al vuelo" (5), which the director lets act only with the
		// cycle skip at its top. The old one left out nothing in God of War II, Shadow and Need for Speed (2026-11-17/18).
		// Compilation 146: with nothing said, Al vuelo, the base for every game (the director lets it act only with the cycle skip
		// 3 s at its top; God of War II, Need for Speed and Guitar Hero never got there).
		const int gs_skip = s_profile.gs_skip == 1 ? 5 : s_profile.gs_skip >= 0 ? s_profile.gs_skip : 5;
		// Compilation 76: and for another game, which starts drawing every frame; "no use in this game" (UpdateGsSkip) lasts until
		// then, or until the row is changed by hand.
		if (gs_skip != s_gs_skip_mode || new_game)
		{
			s_gs_skip_useless = false;
			s_gs_skip_on_since = -1.0;
			s_gs_skip_mode = gs_skip;
			s_gs_skip_slow_checks = s_gs_skip_room_checks = 0;
			s_gs_skip_step = 0; // compilation 63: Auto starts drawing every frame; "1 de 2" is one frame in two
			s_gs_skip_speed_sum = s_gs_skip_gs_sum = s_gs_skip_others_sum = 0.0;
			s_gs_skip_samples = 0;
			g_forja_gs_skip_every.store(2u, std::memory_order_relaxed);
			g_forja_gs_skip_active.store(gs_skip >= 2 && !s_movie_settings, std::memory_order_relaxed); // compilation 65
		}
		// Compilation 86: 3 is "1 de 2 rápido", the guard with its short pauses (until 85 it had none: flicker in menus).
		g_forja_gs_skip_guard.store(true, std::memory_order_relaxed);
		g_forja_gs_skip_hide_shown.store(s_profile.gs_skip_hide_shown == 1, std::memory_order_relaxed); // compilation 146
		// Compilation 88: 4 is "2 de 3", two frames left out of every three, with the same short pauses.
		// Compilation 140: 3, 4 and Al vuelo (5) again, as until the 136. The 137 gave Al vuelo the normal pauses (to 30 s) for fewer
		// flickers, and Dragon Ball Z BT4 with the 139 (2026-11-18) spent more than half its time paused (120, 480, 1800, 1800 vsyncs),
		// left out 23 frames in 2 minutes against 1,548 in 6 with the 1.07, and ran at 67 % against 89 %.
		g_forja_gs_skip_quick.store(gs_skip >= 3, std::memory_order_relaxed);
		g_forja_gs_skip_two.store(gs_skip == 4, std::memory_order_relaxed);
		// Compilation 90: 5 is "Al vuelo", a frame left out only while the GS is behind (GSRendererPS4.cpp).
		g_forja_gs_skip_lag.store(gs_skip == 5, std::memory_order_relaxed);
	}
	// Compilation 82: the Guitar Hero games' crowd (GSC_GuitarHero reads the atomic on the GS thread).
	s_crowd_every = s_profile.crowd_every > 0 ? static_cast<unsigned>(s_profile.crowd_every) : CROWD_EVERY_DEFAULT;
	// Compilation 137: Al vuelo starts at one in two and ForjaCrowdVsync moves it.
	const bool crowd_auto = s_crowd_every == CROWD_AUTO && GameDrawsCrowdInSoftware();
	if (crowd_auto != s_crowd_auto || !crowd_auto)
		g_forja_crowd_every.store(s_crowd_every == CROWD_AUTO ? 2u : s_crowd_every, std::memory_order_relaxed);
	s_crowd_auto = crowd_auto;
	if (GameDrawsCrowdInSoftware() && s_crowd_every == CROWD_AUTO)
		ProbeLog("Crowd: drawn in software al vuelo (compilation 137), one pass in 1, 2 or 4 by the last vsyncs' load (%s)\n",
			ProfileOriginName(s_profile.crowd_every_origin));
	else if (GameDrawsCrowdInSoftware())
		ProbeLog("Crowd: drawn in software one pass in %u (%s)\n", s_crowd_every, ProfileOriginName(s_profile.crowd_every_origin));
	// Compilation 116: the GS recorder. Compilation 118 (Joseph, 2026-11-04, after the 116 in the six test games: Shadow -27 %,
	// Most Wanted -22 %, God of War II -17 % a draw on the GS): on unless the profile says 0.
	s_draw_thread = s_profile.draw_thread != 0;
	g_forja_draw_thread_wanted.store(s_draw_thread, std::memory_order_relaxed);
	if (s_draw_thread || s_profile.draw_thread_origin != ForjaGameProfile::Origin::Global)
		ProbeLog("GS recorder wanted: %s (%s)\n", s_draw_thread ? "on" : "off", ProfileOriginName(s_profile.draw_thread_origin));
	// Compilation 117: the software draws' JIT. Compilation 118 (Joseph, 2026-11-04, after the 117: a software draw -52 % in
	// Dragon Ball and -38 % in Guitar Hero III, both drawn the same): on unless the profile says 0.
	s_sw_jit = s_profile.sw_jit != 0;
	g_forja_sw_jit.store(s_sw_jit, std::memory_order_relaxed);
	if (s_sw_jit || s_profile.sw_jit_origin != ForjaGameProfile::Origin::Global)
		ProbeLog("Software draws JIT: %s (%s)\n", s_sw_jit ? "on" : "off", ProfileOriginName(s_profile.sw_jit_origin));
	// Compilation 120: the IOP's writes, off unless the profile says 1.
	s_iop_fast = s_profile.iop_fast == 1;
	g_forja_iop_fast.store(s_iop_fast, std::memory_order_relaxed);
	if (s_iop_fast || s_profile.iop_fast_origin != ForjaGameProfile::Origin::Global)
		ProbeLog("IOP fast writes: %s (%s)\n", s_iop_fast ? "on" : "off", ProfileOriginName(s_profile.iop_fast_origin));
	// Compilation 122: the three rows, each off unless the profile says 1.
	s_iop_sleep_game = s_profile.iop_sleep == 1;
	ForjaApplyIopSleep();
	s_skip_auto_fine = s_profile.skip_auto_fine == 1;
	s_cpu_auto_up = s_profile.cpu_auto_up == 1;
	s_fast_code_game = s_profile.fast_code == 1; // compilation 124: the recompiler takes it at the game's start (or from the row, with a reset)
	if (s_fast_code_game || s_profile.fast_code_origin != ForjaGameProfile::Origin::Global)
		ProbeLog("Fast code check (compilation 124): %s (%s)\n", s_fast_code_game ? "on" : "off", ProfileOriginName(s_profile.fast_code_origin));
	s_skip_keeps_frames = s_profile.skip_keeps_frames == 1; // 146 in the app
	if (s_skip_keeps_frames || s_profile.skip_keeps_frames_origin != ForjaGameProfile::Origin::Global)
		ProbeLog("Cycle skip keeps the frames (146 in the app): %s (%s)\n", s_skip_keeps_frames ? "on" : "off",
			ProfileOriginName(s_profile.skip_keeps_frames_origin));
	{
		// 154 in the app, "Techo del salto" ([Forja] SaltoTecho; /data/ForjaSX2/vm-salto-sin-techo turns it off). The cycle skip adds each
		// VU1 program's cycles times the skip to the EE's clock (MTVU.cpp, ExecuteVU): in God of War II that is ~85 % of each frame's PS2
		// time at 2.3 skips, and the frame lasts 1.5 vsyncs (33 FPS) with no thread full (the 153, 2026-11-20: EE 70 % and asleep 24 %,
		// VU1 70 %, GS 61 %). Al vuelo goes up at each vsync lost, but this game loses ~1 % of them at any skip (940 stretches of 44
		// sessions: 0.8-1.3 % from 1 to 2.5 skips), so it only goes up: 3 s without one lost is rare. Its geometry a second (VU1 cycles)
		// was 146 millions at 1.5 skips and 107 at 2.5, at the same speed. herramientas/simulaciones/simular_techo_salto.py: the 153's
		// heavy stretches 33.5 -> 42 frames a second with 24 sixteenths. 10 of 50 vsyncs lost at the ceiling (real slow motion) lift it 10 s.
		const bool no_ceiling = access("/data/ForjaSX2/vm-salto-sin-techo", F_OK) == 0;
		s_skip_techo16 = (no_ceiling || s_profile.skip_ceiling16 < 0) ? 48 : std::clamp(s_profile.skip_ceiling16, 0, 48);
		s_techo_by_itself = false; // 573
		if (s_skip_techo16 < 48 || no_ceiling || s_profile.skip_ceiling16_origin != ForjaGameProfile::Origin::Global)
			ProbeLog("Cycle skip ceiling (154 in the app): %d/16 (%s)%s\n", s_skip_techo16, ProfileOriginName(s_profile.skip_ceiling16_origin),
				no_ceiling ? ", vm-salto-sin-techo" : "");
	}
	{
		// 272 in the app, "Salto que baja solo" ([Forja] SaltoBajaSolo; /data/ForjaSX2/vm-salto-baja-no turns it off): ForjaSkipInstantVsync.
		// 274: on from the factory for every game (the 272's A/B in Shadow: +0.37 FPS by pairs, B better in 96 of 154); 0 in a profile
		// turns it off; 3 is the A/B of its pace.
		const bool probe_no = access("/data/ForjaSX2/vm-salto-baja-no", F_OK) == 0;
		s_skip_probe_mode = probe_no ? 0 : s_profile.skip_probe < 0 ? 1 : std::clamp(s_profile.skip_probe, 0, 3);
		ProbeLog("Cycle skip goes down by itself (272-274 in the app, \"Salto que baja solo\"): %s (%s)%s\n",
			s_skip_probe_mode == 3 ? "on, A/B of its pace (each Performance window: B every 300 vsyncs, A every 600; each side its own skip)" :
			s_skip_probe_mode == 2 ? "A/B (each Performance window, B with it; each side keeps its own skip)" :
			s_skip_probe_mode ? "on (276: a probe every 300 vsyncs)" : "off",
			s_profile.skip_probe < 0 ? "factory" : ProfileOriginName(s_profile.skip_probe_origin), probe_no ? ", vm-salto-baja-no" : "");
	}
	{
		// 277 in the app, "Salto sin tirones" ([Forja] SaltoSinTirones; /data/ForjaSX2/vm-salto-sin-tirones-no turns it off):
		// ForjaSkipInstantVsync. Off unless the profile says.
		const bool no = access("/data/ForjaSX2/vm-salto-sin-tirones-no", F_OK) == 0;
		s_skip_loose.store(access("/data/ForjaSX2/vm-salto-suelto", F_OK) == 0, std::memory_order_relaxed); // 579 in the app
		s_skip_fine.store(access("/data/ForjaSX2/vm-salto-fino-no", F_OK) != 0, std::memory_order_relaxed); // 586
		s_cpu_auto_before = access("/data/ForjaSX2/vm-cpu-auto-antes", F_OK) == 0; // 732
		s_skip_hitch_free = no ? 0 : std::clamp(s_profile.skip_hitch_free, 0, 1);
		if (s_skip_hitch_free || no || s_profile.skip_hitch_free_origin != ForjaGameProfile::Origin::Global)
			ProbeLog("Cycle skip without hitches (277 in the app, \"Salto sin tirones\"): %s (%s)%s\n",
				s_skip_hitch_free ? "on (a vsync in which the EE translated 32 blocks or more or waited for the disc a quarter of it is out of "
				"the skip's count)" : "off", ProfileOriginName(s_profile.skip_hitch_free_origin), no ? ", vm-salto-sin-tirones-no" : "");
	}
	{
		// 154 in the app, "Flip en su propio hilo" ([Forja] FlipEnHilo; /data/ForjaSX2/vm-flip-hilo turns it on for any game and
		// vm-flip-sin-hilo off): ps4/core/ForjaFlipThread.h. The VideoOut lives across games, so this only says which way each flip goes.
		// 155 in the app: 2, "Flip sin candado" (the flip thread waits for the frame's fence and flips from the CPU); vm-flip-hilo now
		// means 2 for any game, vm-flip-hilo-gpu the 154's way (1).
		const bool force_on = access("/data/ForjaSX2/vm-flip-hilo", F_OK) == 0;
		const bool force_gpu = access("/data/ForjaSX2/vm-flip-hilo-gpu", F_OK) == 0;
		const bool force_off = access("/data/ForjaSX2/vm-flip-sin-hilo", F_OK) == 0;
		// 156 in the app: 2 for every game unless its profile says otherwise ([Forja] FlipEnHilo = 0 turns it off for a game). The 155 on
		// the console (2026-11-20, God of War II at 2x): the GS's end of frame 22 -> 2-3 %, ~39.5 -> ~43 frames a second, the picture
		// right; and every other game's GS still spent 7-16 % of its time in the GPU-side flip (Dragon Ball BT4 12 %, Downhill 16 %,
		// Guitar Hero 10 %, Need for Speed 8 %, Shadow 7 %). While it is generating frames, GSDeviceVK keeps the GPU-side flip (445).
		const int mode = force_off ? 0 : force_gpu ? 1 : force_on ? 2 : (s_profile.flip_thread >= 0 ? s_profile.flip_thread : 2);
		ForjaFlipThread::wanted.store(mode, std::memory_order_relaxed);
		// 229 in the app, "Generación v2" ([Forja] FGPase; GSDeviceVK.cpp, ps4/core/framegen/ForjaFrameGenV2.h): the new interpolation of the
		// generated frame for every game unless its profile says 1; vm-fg-pase-viejo keeps the 136 pass everywhere.
		{
			s_fg_pass_old_marker = access("/data/ForjaSX2/vm-fg-pase-viejo", F_OK) == 0;
			// 231 in the app: "Mezcla" (3) unless the profile says otherwise (the 230: neither moving pass beat the plain mix on Shadow of the
			// Colossus' frames, and both broke Wander and Agro).
			const int pass = s_fg_pass_old_marker ? 1 : s_profile.fg_pass >= 1 ? s_profile.fg_pass : 3;
			g_forja_fg_pass.store(pass, std::memory_order_relaxed);
			ProbeLog("Frame generation pass (229 in the app): %s (FGPase %d, %s)%s\n", pass == 3 ? "blend (231)" : pass == 2 ? "v2" : "the 136's",
				s_profile.fg_pass, ProfileOriginName(s_profile.fg_pass_origin), s_fg_pass_old_marker ? ", vm-fg-pase-viejo" : "");
			PublishFgPassText();
		}
		// 221 in the app, "Cuadros generados sin candado" ([Forja] FGSinCandado): frame generation flips from the flip thread too, in
		// the 155's mode (2). vm-fg-con-candado turns it off (frame generation keeps the GPU-side flip, as before).
		{
			const bool locked = access("/data/ForjaSX2/vm-fg-con-candado", F_OK) == 0;
			// 543 in the app: "30 fijos" too unless the profile says otherwise. With the GPU-side flip the GS thread stood still 30 % of its time at the end of
			// each frame (2026-12-27, seven games): Need for Speed, which draws its 50 and shows 25, fell to 92 % of its speed.
			g_forja_fg_free_flip = !locked && mode == 2 && (s_profile.fg_free_flip == 1 || (s_profile.fg_free_flip < 0 && s_fg_cap));
			// 222 in the app: with it, six display images ahead while generating; vm-fg-4-imagenes keeps four.
			const bool four = access("/data/ForjaSX2/vm-fg-4-imagenes", F_OK) == 0;
			g_forja_fg_deep = g_forja_fg_free_flip && !four;
			// 223 in the app, "Generado de una vez": with it, each generated frame presented once and held by the flip thread;
			// vm-fg-varias-veces presents it once per refresh, as before.
			const bool several = access("/data/ForjaSX2/vm-fg-varias-veces", F_OK) == 0;
			ForjaFlipThread::hold_mode.store(g_forja_fg_free_flip && !several, std::memory_order_relaxed);
			if (g_forja_fg_free_flip || locked || s_profile.fg_free_flip_origin != ForjaGameProfile::Origin::Global)
				ProbeLog("Frame generation without the flip lock (221 in the app): %s (%s)%s; %u display images ahead while it runs (222)%s; "
					"each generated frame presented %s (223)%s\n",
					g_forja_fg_free_flip ? "on" : "off", ProfileOriginName(s_profile.fg_free_flip_origin), locked ? ", vm-fg-con-candado" : "",
					g_forja_fg_deep ? PS4Port::VulkanVideoOut::ImageCount : PS4Port::VulkanVideoOut::BaseDepth, four ? ", vm-fg-4-imagenes" : "",
					ForjaFlipThread::hold_mode.load(std::memory_order_relaxed) ? "once and held by the flip thread" : "once per refresh",
					several ? ", vm-fg-varias-veces" : "");
		}
		// 549 in the app, "Un aviso por cuadro" ([Forja] FGAvisoUnico); vm-fg-aviso-siempre turns it off.
		{
			const bool always = access("/data/ForjaSX2/vm-fg-aviso-siempre", F_OK) == 0;
			// Only with the generated frames flipped from the flip thread: the GPU-side flip gives its own notice from there.
			g_forja_fg_one_notice.store(!always && s_profile.fg_one_notice == 1 && g_forja_fg_free_flip, std::memory_order_relaxed);
			if (always || g_forja_fg_free_flip || s_profile.fg_one_notice_origin != ForjaGameProfile::Origin::Global)
				ProbeLog("Frame generation, one notice a frame (549 in the app): %s (%s)%s%s\n",
					g_forja_fg_one_notice.load(std::memory_order_relaxed) ? "on" : "off",
					s_profile.fg_one_notice_origin == ForjaGameProfile::Origin::Global ? "factory for every game, 550" :
						ProfileOriginName(s_profile.fg_one_notice_origin),
					always ? ", vm-fg-aviso-siempre" : "", g_forja_fg_free_flip ? "" : ", needs FGSinCandado");
		}
		ProbeLog("GS flip in its own thread (154-156 in the app): %s (%s)%s%s%s\n",
			mode == 2 ? "on, from the CPU once the frame is done" : mode == 1 ? "on, GPU-side (154)" : "off",
			s_profile.flip_thread >= 0 ? ProfileOriginName(s_profile.flip_thread_origin) : "factory for every game, 156",
			force_on ? ", vm-flip-hilo" : "", force_gpu ? ", vm-flip-hilo-gpu" : "", force_off ? ", vm-flip-sin-hilo" : "");
	}
	{
		// 151 in the app, "VIF1 en menos turnos" ([Forja] VifMenosTurnos, cycles; pcsx2/R5900.cpp, CPU_INT). With it, the PS5 port's simple
		// VIF codes in the transfer loop too (STCYCL, STMOD, BASE, OFFSET, ITOP without the handler table's call: Vif_Transfer.cpp,
		// vk-285-102; God of War II sends ~260,000 of them a second). /data/ForjaSX2/vm-vif-turnos-exactos turns both off.
		const bool exact = ForjaParejo::Marca("/data/ForjaSX2/vm-vif-turnos-exactos");
		const int cycles = exact ? 0 : s_profile.vif1_fuse;
		g_forja_vif1_fuse.store(cycles > 4 ? cycles : 4, std::memory_order_relaxed);
		g_orbis_vif_fast.store(cycles > 4 ? 1 : 0, std::memory_order_relaxed);
		if (cycles > 4 || exact || s_profile.vif1_fuse_origin != ForjaGameProfile::Origin::Global)
			ProbeLog("VIF1 in fewer turns (151 in the app): %s, steps due in under %d cycles join the scan (%s)%s\n",
				cycles > 4 ? "on" : "off", cycles > 4 ? cycles : 4, ProfileOriginName(s_profile.vif1_fuse_origin),
				exact ? ", vm-vif-turnos-exactos" : "");
	}
	{
		// 167 in the app, "VIF en tramos" ([Forja] VifEnTramos; pcsx2/Vif_Transfer.cpp, MTVU.cpp). 1 starts it checking (the EE predicts
		// each run's UNPACKs and the normal path compares them; it goes on by itself after 100,000 right and off at the first wrong).
		// /data/ForjaSX2/vm-vif-tramos-no turns it off, vm-vif-tramos-comprobar only checks, vm-vif-tramos-directo goes on without it.
		const bool no = ForjaParejo::Marca("/data/ForjaSX2/vm-vif-tramos-no");
		const bool check_only = !no && ForjaParejo::Marca("/data/ForjaSX2/vm-vif-tramos-comprobar");
		const bool direct = !no && !check_only && ForjaParejo::Marca("/data/ForjaSX2/vm-vif-tramos-directo");
		const bool want = !no && (s_profile.vif_tramos == 1 || check_only || direct);
		g_forja_vif_tramos_checked.store(0, std::memory_order_relaxed);
		g_forja_vif_tramos_wrong.store(0, std::memory_order_relaxed);
		g_forja_vif_tramos_check_only.store(check_only, std::memory_order_relaxed);
		g_forja_vif_tramos_mode.store(want ? (direct ? 2 : 1) : 0, std::memory_order_relaxed);
		if (want || no || s_profile.vif_tramos_origin != ForjaGameProfile::Origin::Global)
			ProbeLog("VIF in runs (167 in the app): %s (%s)%s%s%s\n", want ? (direct ? "on" : "checking first") : "off",
				ProfileOriginName(s_profile.vif_tramos_origin), no ? ", vm-vif-tramos-no" : "",
				check_only ? ", vm-vif-tramos-comprobar" : "", direct ? ", vm-vif-tramos-directo" : "");
	}
	{
		// 169 in the app, "Cola corta del VU1" ([Forja] VU1ColaKB, VU1ColaAlterna; pcsx2/MTVU.cpp). The ring lap the EE writes and the
		// VU thread reads, in KB: shorter, it stays in the L2 the EE, VU1 and GS cores share; too short, the EE waits for room when the
		// VU thread falls behind ("EE-VU1 waits: EE_writes_ring_pct"). Taken at the ring's next wrap. /data/ForjaSX2/vm-vu1-cola-larga
		// keeps the whole 16 MB and no turning.
		const bool longq = access("/data/ForjaSX2/vm-vu1-cola-larga", F_OK) == 0;
		const int kb = (!longq && s_profile.vu1_ring_kb > 0) ? s_profile.vu1_ring_kb : 16384;
		g_orbis_mtvu_ring_kb.store(static_cast<u32>(kb), std::memory_order_relaxed);
		s_vu1_ring_alternate = !longq && s_profile.vu1_ring_alt == 1;
		s_vu1_ring_logged = s_vu1_ring_alternate || kb != 16384;
		if (s_vu1_ring_logged || longq || s_profile.vu1_ring_kb_origin != ForjaGameProfile::Origin::Global)
			ProbeLog("VU1 ring lap (169 in the app): %d KB%s (%s)%s\n", kb, s_vu1_ring_alternate ? ", turning 16384/2048/1024/512 every 20 s" : "",
				ProfileOriginName(s_profile.vu1_ring_kb_origin), longq ? ", vm-vu1-cola-larga" : "");
	}
	{
		// 170 in the app, "VIF1 por adelantado" ([Forja] VifAdelanto; pcsx2/Vif1_Dma.cpp, MTVU.cpp): the whole VIF1 packet and the VU
		// ring's next lines asked from memory early. /data/ForjaSX2/vm-vif-adelanto-no turns it off.
		const bool no = access("/data/ForjaSX2/vm-vif-adelanto-no", F_OK) == 0;
		const bool on = !no && s_profile.vif_adelanto == 1;
		g_forja_vif_adelanto.store(on, std::memory_order_relaxed);
		if (on || no || s_profile.vif_adelanto_origin != ForjaGameProfile::Origin::Global)
			ProbeLog("VIF1 early (170 in the app): %s (%s)%s\n", on ? "on" : "off", ProfileOriginName(s_profile.vif_adelanto_origin),
				no ? ", vm-vif-adelanto-no" : "");
	}
	// 178 in the app, "Detalle de los cortes": /data/ForjaSX2/vm-gs-cortes-detalle, read at the game's start; the 5 s meter re-arms it.
	s_gs_cut_detail = access("/data/ForjaSX2/vm-gs-cortes-detalle", F_OK) == 0;
	g_forja_pal_detail.store(0, std::memory_order_relaxed);
	if (s_gs_cut_detail)
		ProbeLog("GS cut detail (178 in the app): on, the next 12 palette cuts every 30 s (vm-gs-cortes-detalle)\n");
	{
		// 175 in the app, "VIF sin copia" ([Forja] VifSinCopia; pcsx2/MTVU.cpp). 1 starts checking (the copy against the game's RAM when
		// the VU thread would read it; on by itself after 200,000 the same, off at the first different). /data/ForjaSX2/vm-vif-sincopia-no
		// turns it off, vm-vif-sincopia-comprobar only checks, vm-vif-sincopia-directo goes on without checking.
		const bool no = ForjaParejo::Marca("/data/ForjaSX2/vm-vif-sincopia-no");
		const bool check_only = !no && ForjaParejo::Marca("/data/ForjaSX2/vm-vif-sincopia-comprobar");
		const bool direct = !no && !check_only && ForjaParejo::Marca("/data/ForjaSX2/vm-vif-sincopia-directo");
		const bool want = !no && (s_profile.vif_nocopy == 1 || check_only || direct);
		g_forja_vif_nocopy_checked.store(0, std::memory_order_relaxed);
		g_forja_vif_nocopy_wrong.store(0, std::memory_order_relaxed);
		g_forja_vif_nocopy_check_only.store(check_only, std::memory_order_relaxed);
		// 176 in the app: per page now; 2 learns and uses, 1 (vm-vif-sincopia-comprobar) only learns. vm-vif-sincopia-directo is the same as 2.
		g_forja_vif_nocopy_late.store(0, std::memory_order_relaxed);
		for (u32 p = 0; p < (Ps2MemSize::MainRam >> 12); p++)
		{
			g_forja_vif_page_good[p].store(0, std::memory_order_relaxed);
			g_forja_vif_page_dynamic[p].store(0, std::memory_order_relaxed);
		}
		g_forja_vif_nocopy_mode.store(want ? (check_only ? 1 : 2) : 0, std::memory_order_relaxed);
		if (want || no || s_profile.vif_nocopy_origin != ForjaGameProfile::Origin::Global)
			ProbeLog("VIF without copy (175-176 in the app): %s (%s)%s%s%s\n", want ? (check_only ? "learning pages only" : "learning pages and using them") : "off",
				ProfileOriginName(s_profile.vif_nocopy_origin), no ? ", vm-vif-sincopia-no" : "", check_only ? ", vm-vif-sincopia-comprobar" : "",
				direct ? ", vm-vif-sincopia-directo" : "");
	}
	{
		// 174 in the app, "Animación a medias" ([Forja] AnimMediasDir/AnimMediasFuncion/AnimMediasVacia). /data/ForjaSX2/vm-anim-completa
		// turns it off.
		const bool full = access("/data/ForjaSX2/vm-anim-completa", F_OK) == 0;
		const bool set = s_profile.anim_half_addr > 0 && s_profile.anim_half_fn > 0 && s_profile.anim_half_empty > 0;
		s_anim_half_on = set && !full;
		s_anim_half_addr = set ? static_cast<u32>(s_profile.anim_half_addr) : 0;
		s_anim_half_fn = set ? static_cast<u32>(s_profile.anim_half_fn) : 0;
		s_anim_half_empty = set ? static_cast<u32>(s_profile.anim_half_empty) : 0;
		s_anim_half_n = 0;
		s_anim_half_swaps = s_anim_half_foreign = s_anim_half_skipped = 0;
		if (set || full)
			ProbeLog("Animation at half rate (174 in the app): %s, table word %08x: %08x / empty %08x (%s)%s\n", s_anim_half_on ? "on" : "off",
				s_anim_half_addr, s_anim_half_fn, s_anim_half_empty, ProfileOriginName(s_profile.anim_half_origin),
				full ? ", vm-anim-completa" : "");
	}
	{
		const int gc = s_profile.safe_mode >= 1 ? 0 : std::clamp(s_profile.scripts_gc, 0, 2); // 527 in the app
		if (gc != s_scripts_gc)
			ProbeLog("Scripts' garbage (527): %s (%s)\n", gc == 0 ? "off" : gc == 1 ? "on" : "only measuring",
				ProfileOriginName(s_profile.scripts_gc_origin));
		s_scripts_gc = gc;
	}
	{
		// 404 in the app, "60 FPS donde quepa" ([Forja] CuadroLibre, CuadroLibreContador, CuadroLibreDir).
		const bool found = s_free_frame_found[1] != 0 && s_free_frame_found[0] == s_profile.crc; // 436 in the app; 512: before the boot GetDiscCRC() is 0
		const bool offered = (s_profile.free_frame_count > 0 && s_profile.free_frame_code > 0) || found;
		s_free_frame = ForjaFreeFrame{};
		s_free_meter = {}; // 725: the other game's
		s_free_frame.warm = 180;
		s_free_frame.mode = s_profile.safe_mode >= 1 || s_fg_cap ? 0 : std::clamp(s_profile.free_frame, 0, 2); // 540: not with "30 fijos"
		if (found && !s_fg_cap && ForjaFreeFrameOwn(s_free_frame_found[1], s_free_frame_found[2])) // 512 in the app
			s_free_frame.mode = 1;
		if (std::FILE* const lab = ForjaParejo::Marca("/data/ForjaSX2/vm-60fps-deuda") ? std::fopen("/data/ForjaSX2/vm-60fps-deuda", "r") : nullptr) // 725
		{
			int hundredths = 0;
			if (std::fscanf(lab, "%d", &hundredths) == 1)
				s_free_frame.most_lag = std::clamp(hundredths, 5, 200) / 100.0;
			std::fclose(lab);
			ProbeLog("60 FPS where they fit (725): a frame ends at the next vsync with less than %.2f owed (vm-60fps-deuda)\n", s_free_frame.most_lag);
		}
		// 512: and turned on by hand in a game without a profile too: with the PS2's own CPU it found no room, and went by the older rule.
		const u32 at_count = found ? s_free_frame_found[1] : static_cast<u32>(s_profile.free_frame_count);
		const u32 at_code = found ? s_free_frame_found[2] : static_cast<u32>(s_profile.free_frame_code);
		if (offered && s_free_frame.mode == 1 && EENeededMay() &&
			(s_ee_needed.top == 0 || (!s_ee_needed.whole && ForjaFreeFrameKnown(at_count, at_code) != 0))) // 522: its own over the general one
		{
			s_ee_needed.by_frames = s_ee_needed.by_frames || s_ee_needed.top == 0;
			s_ee_needed.top = s_profile.ee_percent_can = ForjaFreeFrameTop(at_count, at_code);
		}
		if (offered)
		{
			s_free_frame.count_addr = found ? s_free_frame_found[1] : static_cast<u32>(s_profile.free_frame_count);
			s_free_frame.code_addr = found ? s_free_frame_found[2] : static_cast<u32>(s_profile.free_frame_code);
			ProbeLog("60 FPS where they fit (404): %s (%s)\n", s_free_frame.mode == 0 ? "off" : s_free_frame.mode == 1 ? "on" : "always",
				ProfileOriginName(s_profile.free_frame_origin));
		}
		PS4GameMenu::g_free_frame_offered.store(offered && s_profile.safe_mode < 1 && !s_fg_cap, std::memory_order_relaxed); // 440: Modo seguro holds it off; 540: "30 fijos" too
	}
	{
		// 296 in the app, "Escrituras del IOP en línea" ([Forja] IOPEscriturasEnLinea; pcsx2/x86/iR3000Atables.cpp): the IOP's SW writes
		// its RAM itself where no translated code may be. Not set: the call (0); its A/B (2: side B inline, A the call, a side each
		// Performance window, HostVM.cpp) tied in Bully's heavy area (2026-12-15). /data/ForjaSX2/vm-iop-escrituras-llamada keeps the call.
		const bool call = ForjaParejo::Marca("/data/ForjaSX2/vm-iop-escrituras-llamada");
		// 302 in the app: on for every game from the factory (ForjaGameProfile.h, for_all), the stores without flushing the registers
		// (the 297/301). Bully (the 301, A/B by windows, the EE at 100 %): +0,32 +- 0,11 FPS in 81 pairs. -1 (safe mode): the call.
		const int mode = call ? 0 : s_profile.iop_inline < 0 ? 0 : std::clamp(s_profile.iop_inline, 0, 2);
		g_forja_iop_inline_mode = mode;
		g_forja_iop_inline_on = 1;
		ProbeLog("IOP stores inline (296 in the app; 302: registers kept, as the 297): %s (%s)%s\n", mode == 0 ? "off, the call" : mode == 1 ? "on" : "A/B, a side each window",
			ProfileOriginName(s_profile.iop_inline_origin), call ? ", vm-iop-escrituras-llamada" : "");
	}
	{
		// 173 in the app, "PLZCW rápido" ([Forja] EEPlzcwRapido; pcsx2/x86/iMMI.cpp): before the EE's first block is compiled.
		// /data/ForjaSX2/vm-ee-plzcw-viejo keeps the old code.
		const bool old = ForjaParejo::Marca("/data/ForjaSX2/vm-ee-plzcw-viejo");
		const bool on = !old && s_profile.ee_lzcnt == 1;
		g_forja_ee_lzcnt.store(on, std::memory_order_relaxed);
		if (on || old || s_profile.ee_lzcnt_origin != ForjaGameProfile::Origin::Global)
			ProbeLog("EE PLZCW with LZCNT (173 in the app): %s (%s)%s\n", on ? "on" : "off", ProfileOriginName(s_profile.ee_lzcnt_origin),
				old ? ", vm-ee-plzcw-viejo" : "");
	}
	{
		// 620 in the app, "Espera sin fin del VIF1" (pcsx2/Gif.cpp): on for every game; it only acts in one that has stopped. vm-gif-rescate-no: off.
		{
			const bool no = ForjaParejo::Marca("/data/ForjaSX2/vm-gif-rescate-no");
			g_forja_gif_rescate.store(!no, std::memory_order_relaxed);
			if (no)
				ProbeLog("GIF waits without end (620 in the app): left as they are, vm-gif-rescate-no\n");
		}
		// 205 in the app, "Eventos sin prisa" ([Forja] EventosSinPrisa; pcsx2/COP0.cpp). /data/ForjaSX2/vm-eventos-con-prisa turns it off.
		{
			const bool hurry = ForjaParejo::Marca("/data/ForjaSX2/vm-eventos-con-prisa");
			const bool on = !hurry && s_profile.ev_calm == 1;
			g_forja_ev_calm.store(on ? 1 : 0, std::memory_order_relaxed);
			if (on || hurry || s_profile.ev_calm_origin != ForjaGameProfile::Origin::Global)
				ProbeLog("Event tests without hurry (205 in the app): %s (%s)%s\n", on ? "on" : "off", ProfileOriginName(s_profile.ev_calm_origin),
					hurry ? ", vm-eventos-con-prisa" : "");
		}
		// 208 in the app, "Cortes del VIF1 juntos" ([Forja] VifCortesJuntos; pcsx2/Vif1_Dma.cpp). vm-vif-cortes-separados turns it off.
		{
			const bool apart = ForjaParejo::Marca("/data/ForjaSX2/vm-vif-cortes-separados");
			const bool on = !apart && s_profile.vif_breaks == 1;
			g_forja_vif_breaks_join.store(on, std::memory_order_relaxed);
			if (on || apart || s_profile.vif_breaks_origin != ForjaGameProfile::Origin::Global)
				ProbeLog("VIF1 timing breaks joined (208 in the app): %s (%s)%s\n", on ? "on" : "off", ProfileOriginName(s_profile.vif_breaks_origin),
					apart ? ", vm-vif-cortes-separados" : "");
		}
		// 215 in the app, "Reloj en registro" ([Forja] EERelojEnRegistro; iR5900.cpp, taken at its next reset). vm-ee-reloj-memoria: off.
		{
			const bool mem = ForjaParejo::Marca("/data/ForjaSX2/vm-ee-reloj-memoria");
			const bool on = !mem && s_profile.ee_cycle_reg == 1;
			g_forja_ee_cycle_reg.store(on, std::memory_order_relaxed);
			if (on || mem || s_profile.ee_cycle_reg_origin != ForjaGameProfile::Origin::Global)
				ProbeLog("EE clock in a register (215 in the app): %s (%s)%s; from the EE recompiler's next reset\n", on ? "on" : "off",
					ProfileOriginName(s_profile.ee_cycle_reg_origin), mem ? ", vm-ee-reloj-memoria" : "");
		}
		// 423 in the app, "Salidas cortas" ([Forja] EESalidasCortas; iR5900.cpp, taken at its next reset, only with the one above).
		{
			const bool on = s_profile.ee_short_exits == 1;
			g_forja_ee_short_exits.store(on, std::memory_order_relaxed);
			g_forja_direct_quads.store(s_profile.ee_direct_quads == 1, std::memory_order_relaxed); // 495 in the app
			g_forja_same_addr.store(s_profile.ee_same_addr == 1, std::memory_order_relaxed); // 494 in the app
			g_forja_ee_return_stack.store(on && s_profile.ee_return_stack == 1, std::memory_order_relaxed); // 493 in the app
			if (on || s_profile.ee_short_exits_origin != ForjaGameProfile::Origin::Global)
				ProbeLog("EE short exits (423 in the app): %s (%s); from the EE recompiler's next reset\n", on ? "on" : "off",
					ProfileOriginName(s_profile.ee_short_exits_origin));
		}
		// 425 in the app ([Forja] EEBanderasVU0 and EEDirecciones; iR5900.cpp, taken at its next reset).
		g_forja_vu0_lazy.store(std::max(s_profile.ee_vu0_lazy, 0), std::memory_order_relaxed);
		g_forja_direct_addr.store(s_profile.ee_direct == 1, std::memory_order_relaxed);
		g_forja_hand_functions.store(std::max(s_profile.ee_hand_functions, 0), std::memory_order_relaxed); // 437 in the app
		g_forja_hand_which.store(static_cast<u32>(s_profile.ee_hand_which), std::memory_order_relaxed); // 507 in the app; -1 all of them
		// 529 in the app; 532: only with the hand-written functions on, as iR5900.cpp decides it (safe mode or the guardian take them away)
		const bool hand_on = g_forja_ee_cycle_reg.load(std::memory_order_relaxed) && s_profile.ee_short_exits == 1 && s_profile.ee_hand_functions >= 2;
		ForjaHandCostStart(hand_on && s_profile.ee_hand_cost > 0 ? std::clamp(s_profile.ee_hand_cost, 5, 100) : 100);
		g_forja_fast_add.store(std::max(s_profile.ee_fast_add, 0), std::memory_order_relaxed); // 426, 427 in the app
		g_forja_full_short.store(s_profile.ee_short_full == 1 ? 1 : 0, std::memory_order_relaxed); // 515 in the app
		g_forja_rec_ab = std::max(s_profile.rec_ab, 0); // 498 in the app
		g_forja_rec_ab_side.store(1, std::memory_order_relaxed);
		s_rec_ab_done = 1;
		if (g_forja_rec_ab)
			ProbeLog("EE recompiler, a side each window (498 in the app): %d (B: with its keys)\n", g_forja_rec_ab);
		// 218 in the app, "XGKICK en una pasada" ([Forja] VU1XgkickUnaPasada; microVU_Lower.inl). vm-vu1-xgkick-dos-pasadas turns it off.
		// 219: on for every game unless its profile says 0 (the 218 in Shadow of the Colossus: 26 min without a hang, no packet needed
		// the handler, the XGKICK path 9.7 -> 6.2 % of the VU thread; the PC test bench agrees on 100,000 random packets).
		{
			const bool two = access("/data/ForjaSX2/vm-vu1-xgkick-dos-pasadas", F_OK) == 0;
			const bool on = !two && s_profile.vu1_xgkick_one != 0;
			g_forja_xgkick_one.store(on, std::memory_order_relaxed);
			if (on || two || s_profile.vu1_xgkick_one_origin != ForjaGameProfile::Origin::Global)
				ProbeLog("VU1 XGKICK in one pass (218 in the app): %s (%s)%s\n", on ? "on" : "off",
					ProfileOriginName(s_profile.vu1_xgkick_one_origin), two ? ", vm-vu1-xgkick-dos-pasadas" : "");
		}
		// 235 in the app, "VU1 a mano" ([Forja] VU1AMano; pcsx2/ForjaVU1Mano.cpp, called by MTVU.cpp): Shadow of the Colossus's
		// program 0x05b0 by hand. 1 compared with microVU one run in 64 (microVU's result kept; the tallies every ~9 s in [vu1amano]),
		// 2 by hand once 256 comparisons came out clean, one in 256 still compared, off for the session at the first mismatch that
		// matters. vm-vu1-a-mano-no turns it off.
		{
			const bool no = access("/data/ForjaSX2/vm-vu1-a-mano-no", F_OK) == 0;
			const int mode = no ? 0 : std::max(0, s_profile.vu1_mano);
			g_forja_vu1_mano.store(mode, std::memory_order_relaxed);
			if (mode || no || s_profile.vu1_mano_origin != ForjaGameProfile::Origin::Global)
				ProbeLog("VU1 by hand (235 in the app): %s (%s)%s\n", mode == 2 ? "use" : mode == 1 ? "compare" : "off",
					ProfileOriginName(s_profile.vu1_mano_origin), no ? ", vm-vu1-a-mano-no" : "");
		}
		// 266 in the app, "Recorte a mano" ([Forja] VU1AManoRecorte; pcsx2/ForjaVU1Mano.cpp): with "VU1 a mano" in 2, the runs with a triangle
		// for the clip routine by hand too (none needing the real clipper). 2: A/B through "Copia A/B" (B with it, set with the VIF1's chain
		// below). vm-vu1-recorte-mano-no turns it off.
		{
			const bool no = access("/data/ForjaSX2/vm-vu1-recorte-mano-no", F_OK) == 0;
			const int mode = (no || g_forja_vu1_mano.load(std::memory_order_relaxed) != 2) ? 0 : std::max(0, s_profile.vu1_mano_recorte);
			g_forja_vu1_mano_recorte.store(mode, std::memory_order_relaxed);
			if (mode || no || s_profile.vu1_mano_recorte_origin != ForjaGameProfile::Origin::Global)
				ProbeLog("VU1 clip pass by hand (266 in the app, \"Recorte a mano\"): %s (%s)%s\n",
					mode == 2 ? "A/B (each Performance window, B with it first)" : mode ? "on" : "off",
					ProfileOriginName(s_profile.vu1_mano_recorte_origin), no ? ", vm-vu1-recorte-mano-no" : "");
		}
		// 331 in the app, "Recortador a mano" ([Forja] VU1RecorteMano; pcsx2/ForjaVU1Mano.cpp): with "VU1 a mano" in 2 and "Recorte a mano" on,
		// the runs with a triangle that needs the real clipper by hand too (the tallies every ~5 s in [vu1amano], "recortador a mano (331)").
		// 3: A/B through "Copia A/B" (B with it, set with the VIF1's chain below). vm-vu1-recortador-mano-no turns it off.
		{
			const bool no = access("/data/ForjaSX2/vm-vu1-recortador-mano-no", F_OK) == 0;
			const bool over = g_forja_vu1_mano.load(std::memory_order_relaxed) == 2 && g_forja_vu1_mano_recorte.load(std::memory_order_relaxed) != 0;
			const int mode = (no || !over) ? 0 : std::max(0, s_profile.vu1_recorte_real);
			g_forja_vu1_recorte_real.store(mode, std::memory_order_relaxed);
			if (mode || no || s_profile.vu1_recorte_real_origin != ForjaGameProfile::Origin::Global)
				ProbeLog("VU1 clipper by hand (331 in the app, \"Recortador a mano\"): %s (%s)%s%s\n",
					mode == 3 ? "A/B (each Performance window, B with it first)" : mode == 2 ? "use" : mode == 1 ? "compare" : "off",
					ProfileOriginName(s_profile.vu1_recorte_real_origin), no ? ", vm-vu1-recortador-mano-no" : "",
					(!over && s_profile.vu1_recorte_real > 0) ? ", needs VU1AMano 2 and VU1AManoRecorte" : "");
		}
		// 347 in the app, "VU1 a mano (Bully)" ([Forja] VU1ManoBully; pcsx2/ForjaVU1Mano2120.cpp, called by MTVU.cpp): Bully's hottest VU1
		// microcode (the draws that start at 0x2120 and at its own 0x0000) by hand. 1 one run in 64 compared with microVU, whose result is
		// kept; 2 by hand once 256 comparisons came out the same in everything, one in 256 still compared (1024 after 4096), off at the first
		// difference; 3 A/B through "Copia A/B" (B with it, set with the VIF1's chain below). The tallies every ~5 s in [vu1bully].
		// vm-vu1-mano-bully-no turns it off.
		{
			const bool no = access("/data/ForjaSX2/vm-vu1-mano-bully-no", F_OK) == 0;
			const int mode = no ? 0 : std::max(0, s_profile.vu1_mano_bully);
			g_forja_vu1_mano_bully.store(mode, std::memory_order_relaxed);
			if (mode || no || s_profile.vu1_mano_bully_origin != ForjaGameProfile::Origin::Global)
				ProbeLog("VU1 by hand, Bully (347 in the app): %s (%s)%s\n",
					mode == 3 ? "A/B (each Performance window, B with it first)" : mode == 2 ? "use" : mode == 1 ? "compare" : "off",
					ProfileOriginName(s_profile.vu1_mano_bully_origin), no ? ", vm-vu1-mano-bully-no" : "");
		}
		// 362 in the app, "VU1 a mano (Shadow)" ([Forja] VU1ManoShadow; pcsx2/ForjaVU1ManoShadow.cpp, called by MTVU.cpp): Shadow of the
		// Colossus's VU1 programs other than 0x05b0 by hand, each on its own. 1 one run in 64 compared with microVU, whose result is kept; 2
		// by hand once 256 of the program's comparisons came out the same in everything, one in 256 still compared, that program off for the
		// session at its first difference; 3 A/B through "Copia A/B" (B with it, set with the VIF1's chain below). The tallies every ~5 s in
		// [vu1shadow], a line for each program. vm-vu1-mano-shadow-no turns it off.
		{
			const bool no = access("/data/ForjaSX2/vm-vu1-mano-shadow-no", F_OK) == 0;
			const int mode = no ? 0 : std::max(0, s_profile.vu1_mano_shadow);
			g_forja_vu1_mano_shadow.store(mode, std::memory_order_relaxed);
			if (mode || no || s_profile.vu1_mano_shadow_origin != ForjaGameProfile::Origin::Global)
				ProbeLog("VU1 by hand, Shadow (362 in the app): %s (%s)%s\n",
					mode == 3 ? "A/B (each Performance window, B with it first)" : mode == 2 ? "use" : mode == 1 ? "compare" : "off",
					ProfileOriginName(s_profile.vu1_mano_shadow_origin), no ? ", vm-vu1-mano-shadow-no" : "");
		}
		// 379 in the app (test version), "VU1 ligero" ([Forja] VU1Ligero; pcsx2/Gif_Unit.h): what the VU thread does around each program.
		g_forja_vu1_ligero.store(std::max(s_profile.vu1_ligero, 0) ? 1 : 0, std::memory_order_relaxed);
		if (s_profile.vu1_ligero_origin != ForjaGameProfile::Origin::Global)
			ProbeLog("VU1 light (379 in the app): %s (%s)\n", s_profile.vu1_ligero > 0 ? "on" : "off", ProfileOriginName(s_profile.vu1_ligero_origin));
		// 580 in the app, "VU1 directo": the programs by hand write their packets where they go to the GS from, besides in the VU1's memory.
		// vm-vu1-directo-no: as before. vm-vu1-directo-sin-pedir: without asking for the lines early.
		{
			const bool no = access("/data/ForjaSX2/vm-vu1-directo-no", F_OK) == 0, plain = access("/data/ForjaSX2/vm-vu1-directo-sin-pedir", F_OK) == 0;
			ForjaShadow::g_directo.store(no ? 0 : plain ? 1 : 2, std::memory_order_relaxed);
			if (no || plain)
				ProbeLog("VU1 packets in place (580 in the app): %s\n", no ? "off, vm-vu1-directo-no" : "without prefetches, vm-vu1-directo-sin-pedir");
		}
		// 585 in the app, "Vertices ya hechos" (ForjaVerticesHechos.h): in those packets, the vertices as the GS's front wants them. vm-vu1-vertices-no:
		// the usual packets.
		{
			const bool no = access("/data/ForjaSX2/vm-vu1-vertices-no", F_OK) == 0;
			ForjaHechos::g_on.store(no ? 0 : 1, std::memory_order_relaxed);
			// vm-vu1-parejas-no: the second strip of each pair whole.
			const bool whole = access("/data/ForjaSX2/vm-vu1-parejas-no", F_OK) == 0;
			ForjaHechos::g_pairs.store(whole ? 0 : 1, std::memory_order_relaxed);
			// "Tiras sabidas": the GS's front looks at their triangles all at once, before it copies them. vm-vu1-sabidas-no: as it copies them, as
			// before. vm-vu1-sabidas-vu1: the VU thread does it.
			const bool unknown = access("/data/ForjaSX2/vm-vu1-sabidas-no", F_OK) == 0, by_vu = access("/data/ForjaSX2/vm-vu1-sabidas-vu1", F_OK) == 0;
			ForjaHechos::g_known.store(unknown ? 0 : by_vu ? 2 : 1, std::memory_order_relaxed);
			if (no || whole || unknown || by_vu)
				ProbeLog("VU1 vertices made for the GS (585 in the app): %s\n",
					no ? "off, vm-vu1-vertices-no" : whole ? "without pairs, vm-vu1-parejas-no" :
					unknown ? "their triangles as before, vm-vu1-sabidas-no" : "their triangles by the VU thread, vm-vu1-sabidas-vu1");
		}
		// 581 in the app, "Anillo caliente" (Gif_Unit.h, ForjaBackMTVU): PATH1's packets in the first KB of its buffer while the GS thread keeps
		// up. vm-vu1-anillo-no: all of it, as before. vm-vu1-anillo: with a number inside, its KB.
		{
			int kb = 512;
			const bool no = access("/data/ForjaSX2/vm-vu1-anillo-no", F_OK) == 0;
			if (FILE* const f = no ? nullptr : fopen("/data/ForjaSX2/vm-vu1-anillo", "r"))
			{
				if (fscanf(f, "%d", &kb) != 1 || kb < 64 || kb > 4096)
					kb = 512;
				fclose(f);
			}
			g_forja_vu1_hot.store(no ? 0 : static_cast<u32>(kb) * 1024, std::memory_order_relaxed);
			if (no || kb != 512)
				ProbeLog("VU1 hot packets (581 in the app): %d KB%s\n", no ? 0 : kb, no ? ", vm-vu1-anillo-no" : "");
		}
		// 582 in the app, "Pasos del VU1 pedidos antes" (Gif_Unit.h): a list's steps and all of their data asked for in time. Only with vm-vu1-pide: measured, it saves nothing.
		{
			const bool pide = access("/data/ForjaSX2/vm-vu1-pide", F_OK) == 0;
			g_forja_vu1_pide.store(pide ? 1 : 0, std::memory_order_relaxed);
			if (pide)
				ProbeLog("VU1 steps asked for early (582 in the app): on, vm-vu1-pide\n");
		}
		// 583 in the app: Battlefield 2's three programs that draw the screen in columns, by hand too (ForjaVU1ManoBf.cpp). vm-vu1-columnas-no: microVU's.
		{
			const bool no = access("/data/ForjaSX2/vm-vu1-columnas-no", F_OK) == 0;
			ForjaShadow::g_columnas.store(no ? 0 : 1, std::memory_order_relaxed);
			if (no)
				ProbeLog("VU1 screen columns by hand (583 in the app): off, vm-vu1-columnas-no\n");
		}
		// 216/217 in the app, "Bloques largos" ([Forja] EEBloquesLargos: 1 the 216's, 2 the 217's with more branches and the likely ones;
		// iR5900.cpp, taken at its next reset). vm-ee-bloques-cortos: off; vm-ee-bloques-216: the 216's mode.
		{
			const bool shortb = ForjaParejo::Marca("/data/ForjaSX2/vm-ee-bloques-cortos");
			const bool m216 = ForjaParejo::Marca("/data/ForjaSX2/vm-ee-bloques-216");
			int mode = shortb ? 0 : std::clamp(s_profile.ee_trace, 0, 4); // 3: the 502's; 4: the 504's
			if (mode > 1 && m216)
				mode = 1;
			g_forja_ee_trace.store(mode, std::memory_order_relaxed);
			if (mode || shortb || s_profile.ee_trace_origin != ForjaGameProfile::Origin::Global)
				ProbeLog("EE long blocks (216/217 in the app): mode %d (%s)%s%s; from the EE recompiler's next reset\n", mode,
					ProfileOriginName(s_profile.ee_trace_origin), shortb ? ", vm-ee-bloques-cortos" : "", m216 ? ", vm-ee-bloques-216" : "");
		}
		// 407 in the app (test version), "Esperas sin vueltas" ([Forja] EsperasSinVueltas; iR5900.cpp, taken at its next reset). vm-ee-esperas-no: off.
		{
			const bool no = ForjaParejo::Marca("/data/ForjaSX2/vm-ee-esperas-no");
			g_forja_ee_esperas.store(!no && s_profile.ee_esperas > 0, std::memory_order_relaxed);
			if (no || s_profile.ee_esperas >= 0)
				ProbeLog("EE waits without their rounds (407 in the app): %s (%s)%s\n", !no && s_profile.ee_esperas > 0 ? "on" : "off",
					ProfileOriginName(s_profile.ee_esperas_origin), no ? ", vm-ee-esperas-no" : "");
		}
		// 600 in the app, "Esperas exactas": the waits those rules don't know, without their rounds and with the same result to the cycle
		// (iR5900.cpp, taken at its next reset). vm-esperas-exactas-no: they go round, as up to the 1.15.
		{
			const bool no = ForjaParejo::Marca("/data/ForjaSX2/vm-esperas-exactas-no");
			g_forja_exactas.store(!no, std::memory_order_relaxed);
			if (no)
				ProbeLog("EE exact waits (600 in the app): off, vm-esperas-exactas-no\n");
			// 707 in the app: with the VU1's thread at work too, up to where a PS2 on time would be (this console's clock: never in "Parejo").
			// vm-esperas-vu1-no: as up to the 1.15.
			const bool vu1 = !no && !ForjaParejo::Pedido() && !ForjaParejo::Marca("/data/ForjaSX2/vm-esperas-vu1-no");
			g_forja_exactas_vu1.store(vu1, std::memory_order_relaxed);
			ProbeLog("EE exact waits with the VU1 at work (707 in the app): %s\n", vu1 ? "on" : "off");
		}
		// 690 and 691 in the app, "IOP más corto": the IOP's loads, stores and ends of block in less x86, with the same result to the cycle
		// (pcsx2/x86/iR3000A.h, taken at its next reset). vm-iop-corto-no: as up to the 1.15.
		{
			const bool no = ForjaParejo::Marca("/data/ForjaSX2/vm-iop-corto-no");
			g_forja_iop_corto.store(!no, std::memory_order_relaxed);
			if (no)
				ProbeLog("IOP in less x86 (690 and 691 in the app): off, vm-iop-corto-no\n");
		}
		// 222 in the app, "Sin push/pop en el EE" ([Forja] EESinPushPop; pcsx2/x86/ix86-32/recVTLB.cpp, from PS5SX2 cd3da52): the EE's
		// constant-address loads and stores without the push/pop around their movabs, in the blocks made from now on.
		// vm-ee-vtlb-pushpop brings them back.
		{
			const bool keep = access("/data/ForjaSX2/vm-ee-vtlb-pushpop", F_OK) == 0;
			// 223 in the app: on for every game unless its profile says 0 (the 222 in Shadow: none left in the dumped blocks, 9 min
			// without a hang, the EE -3 % at CPU 60 %).
			const bool on = !keep && s_profile.ee_no_pushpop != 0;
			g_forja_vtlb_pushpop.store(!on, std::memory_order_relaxed);
			if (on || keep || s_profile.ee_no_pushpop_origin != ForjaGameProfile::Origin::Global)
				ProbeLog("EE without the push/pop on constant addresses (222 in the app): %s (%s)%s\n", on ? "on" : "off",
					ProfileOriginName(s_profile.ee_no_pushpop_origin), keep ? ", vm-ee-vtlb-pushpop" : "");
		}
		// 224 in the app, "Modo experimento": what the Núcleos plan and "Gráficos ligeros" are for this game (L3+R3 > No tocar).
		// 226: the light graphics' state is logged once the game runs (the 5 s meter): the game's settings are not loaded yet here.
		ProbeLog("Experiment mode (224 in the app): cores plan \"%s\" (%s)%s\n",
			s_profile.cores.empty() ? "global" : s_profile.cores.c_str(), ProfileOriginName(s_profile.cores_origin),
			SquashPlan(s_profile.cores) == SquashPlan(CORE_PLANS[3]) ? ", Apoyo gráfico" : "");
		// 212 in the app, "Bucle rápido del VIF1" ([Forja] VifBucleRapido; pcsx2/Vif_Transfer.cpp). vm-vif-bucle-viejo turns it off.
		{
			const bool old = ForjaParejo::Marca("/data/ForjaSX2/vm-vif-bucle-viejo");
			const bool on = !old && s_profile.vif_inner == 1;
			g_forja_vif_inner.store(on ? 1 : 0, std::memory_order_relaxed);
			if (on || old || s_profile.vif_inner_origin != ForjaGameProfile::Origin::Global)
				ProbeLog("VIF1 fast loop (212 in the app): %s (%s)%s\n", on ? "on" : "off", ProfileOriginName(s_profile.vif_inner_origin),
					old ? ", vm-vif-bucle-viejo" : "");
		}
		// 239 in the app, "VIF1 de una pasada" ([Forja] VifUnaPasada; pcsx2/Vif1_Dma.cpp). vm-vif-una-pasada-no turns it off.
		// 240: mode 2 for every game unless its profile says 0 or 1 (the 239 in Shadow of the Colossus: the EE -3.9 %, both shortcuts
		// checked 65,536 times with no difference and never one after; each one still checks itself first in every game).
		{
			const bool no = ForjaParejo::Marca("/data/ForjaSX2/vm-vif-una-pasada-no");
			const int mode = no ? 0 : s_profile.vif_una_pasada >= 0 ? s_profile.vif_una_pasada : 2;
			g_forja_vif_una_pasada.store(mode, std::memory_order_relaxed);
			if (mode || no || s_profile.vif_una_pasada_origin != ForjaGameProfile::Origin::Global)
				ProbeLog("VIF1 in one pass (239 in the app): %s (%s)%s\n", mode == 2 ? "check, then on" : mode == 1 ? "check only" : "off",
					ProfileOriginName(s_profile.vif_una_pasada_origin), no ? ", vm-vif-una-pasada-no" : "");
		}
		// 605 in the app, "Racha de etiquetas": the VIF1 passes the EE does in a row go in one loop (pcsx2/ForjaVifRacha.inl). For every
		// game; vm-vif-racha-no turns it off.
		{
			const bool no = ForjaParejo::Marca("/data/ForjaSX2/vm-vif-racha-no");
			g_forja_vif_racha.store(no ? 0 : 1, std::memory_order_relaxed);
			ProbeLog("VIF1 runs of tags (605 in the app): %s\n", no ? "off, vm-vif-racha-no" : "on");
		}
		// 606 in the app, "GIF quieto": the programs' packets while PATH3 has half a texture in, without the arbitration (pcsx2/Gif_Unit.h).
		// For every game; vm-gif-quieto-no turns it off.
		{
			const bool no = ForjaParejo::Marca("/data/ForjaSX2/vm-gif-quieto-no");
			g_forja_gif_quieto.on.store(no ? 0 : 1, std::memory_order_relaxed);
			ProbeLog("GIF unmoved (606 in the app): %s\n", no ? "off, vm-gif-quieto-no" : "on");
		}
		// 241 in the app, "Semáforos sin el núcleo" ([Forja] EESemaforos; pcsx2/OrbisEESema.h). 243: on for every game from the factory
		// (2: checks first, then answers; the 241 and the 242 in Shadow of the Colossus: not one difference, the EE's own work -10 %);
		// 3 also the calls right after an interrupt ("Semáforos tras interrupción", Shadow's profile; vm-ee-semaforos-interrupcion-no
		// leaves it at 2). vm-ee-semaforos-nucleo turns it all off.
		{
			const bool kern = ForjaParejo::Marca("/data/ForjaSX2/vm-ee-semaforos-nucleo");
			const bool no_irq = ForjaParejo::Marca("/data/ForjaSX2/vm-ee-semaforos-interrupcion-no");
			int mode = kern ? 0 : s_profile.ee_semaforos < 0 ? 2 : s_profile.ee_semaforos;
			if (no_irq && mode > 2)
				mode = 2;
			g_forja_sema_mode.store(mode, std::memory_order_relaxed);
			ProbeLog("Semaphores without the kernel (241 in the app): %s (%s)%s%s\n",
				mode == 3 ? "check, then on, also right after an interrupt (243)" : mode == 2 ? "check, then on" : mode == 1 ? "check only" : "off",
				s_profile.ee_semaforos < 0 ? "factory for every game, 243" : ProfileOriginName(s_profile.ee_semaforos_origin),
				kern ? ", vm-ee-semaforos-nucleo" : "", no_irq ? ", vm-ee-semaforos-interrupcion-no" : "");
		}
		// 244 in the app, "Hilo sin el núcleo" ([Forja] EEHiloCache; pcsx2/OrbisEEHle.h): the PS5 port's GetThreadId cache, off in this
		// port until now. 2: checks first, answers after 65,536 the same as the kernel. Unset: 2 for every game (245); vm-ee-hilo-nucleo
		// turns it off.
		{
			const bool kern = ForjaParejo::Marca("/data/ForjaSX2/vm-ee-hilo-nucleo");
			// 245 in the app: unset is 2, for every game (the 244 in Shadow of the Colossus: 65,536 checks the same, ~61,000 answers a
			// second without a difference, the EE's work -4 % at the same cycle skip).
			const int mode = kern ? 0 : s_profile.ee_hilo_cache < 0 ? 2 : s_profile.ee_hilo_cache;
			g_forja_tid_mode.store(mode, std::memory_order_relaxed);
			if (mode < 2)
				g_orbis_hle_tid.store(0, std::memory_order_relaxed);
			ProbeLog("GetThreadId cache (244 in the app): %s (%s)%s\n", mode == 2 ? "check, then on" : mode == 1 ? "check only" : "off",
				s_profile.ee_hilo_cache < 0 ? "factory for every game, 245" : ProfileOriginName(s_profile.ee_hilo_cache_origin),
				kern ? ", vm-ee-hilo-nucleo" : "");
		}
		// 245 in the app, "IOP en tandas" ([Forja] IOPEnTandas, in EE cycles; pcsx2/R3000A.cpp ForjaIopMayWait). vm-iop-cada-evento turns
		// it off.
		{
			const bool each = ForjaParejo::Marca("/data/ForjaSX2/vm-iop-cada-evento");
			const int batch = (!each && s_profile.iop_tandas > 0) ? s_profile.iop_tandas : 0;
			g_forja_iop_batch = batch;
			if (batch || each || s_profile.iop_tandas_origin != ForjaGameProfile::Origin::Global)
				ProbeLog("IOP in batches (245 in the app): %s%d EE cycles (%s)%s\n", batch ? "left behind while it owes under " : "off, ", batch,
					ProfileOriginName(s_profile.iop_tandas_origin), each ? ", vm-iop-cada-evento" : "");
		}
		// 211 in the app, "Sonido en tandas" ([Forja] SonidoEnTandas; pcsx2/IopCounters.cpp). vm-sonido-cada-muestra turns it off.
		{
			const bool each = ForjaParejo::Marca("/data/ForjaSX2/vm-sonido-cada-muestra");
			const int batch = (!each && s_profile.spu2_batch >= 2) ? s_profile.spu2_batch : 1;
			g_forja_spu2_batch.store(batch, std::memory_order_relaxed);
			if (batch > 1 || each || s_profile.spu2_batch_origin != ForjaGameProfile::Origin::Global)
				ProbeLog("Sound in batches (211 in the app): the SPU2's tick every %d samples, one while an SPU2 IRQ is armed (294) (%s)%s\n", batch,
					ProfileOriginName(s_profile.spu2_batch_origin), each ? ", vm-sonido-cada-muestra" : "");
		}
		// 206 in the app: the meter of what asks for each event test (/data/ForjaSX2/vm-eventos-razones; R5900.cpp ForjaEvWhyTake).
		{
			// 303 in the app: on by itself (305: in this round's three versions too, for the GIF's lines and the interrupts that wait,
			// R5900.cpp and Gif.cpp); /data/ForjaSX2/vm-eventos-razones-no turns it off. 1.10: by itself only in the lab's builds; in the
			// published ones it is work at each event test that no player needs, and only the file turns it on.
			const bool why = access("/data/ForjaSX2/vm-eventos-razones", F_OK) == 0 ||
							 (FORJA_BUILD_CASA != 0 && access("/data/ForjaSX2/vm-eventos-razones-no", F_OK) != 0);
			g_forja_ev_why_on.store(why && !(g_forja_rec_ab & 256) ? 1 : 0, std::memory_order_relaxed); // 510 in the app: TraductorAB begins at its side B
			if (why)
				ProbeLog("Event reasons (206 in the app): on\n");
		}
		// 303 in the app, "Eventos a la larga" (pcsx2/R5900.cpp): with nothing due sooner and no VU running, 6144/768 cycles to the next
		// look (3072/384). 305: on for every game from the factory (ForjaGameProfile.h, for_all); 2 in a profile is its A/B (a side each
		// Performance window, HostVM.cpp); -1 (safe mode, the guardian's list): off. /data/ForjaSX2/vm-eventos-cortos turns it off.
		{
			const bool off = ForjaParejo::Marca("/data/ForjaSX2/vm-eventos-cortos");
			const int mode = off ? 0 : s_profile.ev_long < 0 ? 0 : std::clamp(s_profile.ev_long, 0, 2);
			g_forja_ev_long_mode = mode;
			g_forja_ev_long_on = mode == 1 ? 1 : 0;
			ProbeLog("Long event waits (303 in the app; 305 for every game): %s (%s)%s\n",
				mode == 0 ? "off, 3072/384" : mode == 1 ? "on, 6144/768" : "A/B, a side each window (B: 6144/768)",
				ProfileOriginName(s_profile.ev_long_origin), off ? ", vm-eventos-cortos" : "");
			// 410 in the app: [Forja] EventosHilo (test version) and SprSinAviso (every game since the 412; pcsx2/R5900.cpp). Under the same marker.
			g_forja_ev_hilo = off || s_profile.ev_hilo <= 0 ? 2u : static_cast<u32>(std::clamp(s_profile.ev_hilo, 6144, 49152) / 3072);
			g_forja_spr_libre = !off && s_profile.spr_libre > 0;
			if (s_profile.ev_hilo >= 0 || s_profile.spr_libre >= 0)
				ProbeLog("EE events (410 in the app): with the IOP's thread, every %u cycles (%s); the scratchpad's copies %s (%s)\n", g_forja_ev_hilo * 3072u,
					ProfileOriginName(s_profile.ev_hilo_origin), g_forja_spr_libre ? "without their own event" : "with an event each",
					ProfileOriginName(s_profile.spr_libre_origin));
		}
		// 306 in the app, "GIF en menos turnos" (pcsx2/R5900.cpp ForjaGifMayJoin, Gif.cpp): the GIF's steps under 1024 cycles join the
		// event scan. 308: on for every game from the factory (ForjaGameProfile.h, for_all); 2 in a profile is its A/B (a side each
		// Performance window, HostVM.cpp); -1 (safe mode, the guardian's list): off. /data/ForjaSX2/vm-gif-turnos-no turns it off.
		{
			const bool off = ForjaParejo::Marca("/data/ForjaSX2/vm-gif-turnos-no");
			const int mode = off ? 0 : s_profile.gif_join < 0 ? 0 : std::clamp(s_profile.gif_join, 0, 2);
			g_forja_gif_join_mode = mode;
			g_forja_gif_piezas = off ? 0 : std::clamp(s_profile.gif_pieces, 0, 1); // 492 in the app
			g_forja_ahorro_ab = s_profile.saving_ab == 2;
			g_forja_ahorro_on = s_profile.saving_ab != 0;
			ProbeLog("EE thread, less work for the same (492): %s; GIF pieces together: %s (%s)\n",
				g_forja_ahorro_ab ? "A/B by windows (B: on)" : g_forja_ahorro_on ? "on" : "off", g_forja_gif_piezas ? "on" : "off",
				ProfileOriginName(s_profile.gif_pieces_origin));
			g_forja_gif_join_on = mode == 1 ? 1 : 0;
			ProbeLog("GIF in fewer turns (306 in the app; 308 for every game): %s (%s)%s\n",
				mode == 0 ? "off" : mode == 1 ? "on, steps under 1024 cycles join the scan" : "A/B, a side each window",
				ProfileOriginName(s_profile.gif_join_origin), off ? ", vm-gif-turnos-no" : "");
		}
		// 346 in the app, "Líneas con reloj" (307 + 309; pcsx2/Counters.cpp): with nobody listening, the hblank edges without an event test of
		// their own. On for every game from the factory (ForjaGameProfile.h, for_all); 2 is its A/B (a side each Performance window,
		// HostVM.cpp); -1 (safe mode, the guardian's list): off. /data/ForjaSX2/vm-lineas-con-parada turns it off.
		{
			const bool off = ForjaParejo::Marca("/data/ForjaSX2/vm-lineas-con-parada");
			const int mode = off ? 0 : s_profile.hlines < 0 ? 0 : std::clamp(s_profile.hlines, 0, 2);
			g_forja_hlines_mode = mode;
			g_forja_hlines_on = mode == 1 ? 1 : 0;
			ProbeLog("Lines with a clock (307+309 in the app; 346 for every game): %s (%s)%s\n", mode == 0 ? "off" : mode == 1 ? "on" :
				"A/B, a side each window (B: hblank edges run late when nobody listens, or only up to a hblank-clocked counter's target)",
				ProfileOriginName(s_profile.hlines_origin), off ? ", vm-lineas-con-parada" : "");
		}
		// 346 in the app, "Uniones sin la espera del IOP" (310; pcsx2/R5900.cpp ForjaJoinPastIopWait): VIF1/GIF steps join though the IOP's
		// wait comes first. The same values and the same A/B. /data/ForjaSX2/vm-uniones-con-iop turns it off.
		{
			const bool off = ForjaParejo::Marca("/data/ForjaSX2/vm-uniones-con-iop");
			const int mode = off ? 0 : s_profile.join_iopwait < 0 ? 0 : std::clamp(s_profile.join_iopwait, 0, 2);
			g_forja_join_iopwait_mode = mode;
			g_forja_join_iopwait_on = mode == 1 ? 1 : 0;
			ProbeLog("Joins past the IOP's wait (310 in the app; 346 for every game): %s (%s)%s\n", mode == 0 ? "off" : mode == 1 ? "on" :
				"A/B, a side each window (B: VIF1/GIF steps join though only the IOP's wait comes first)",
				ProfileOriginName(s_profile.join_iopwait_origin), off ? ", vm-uniones-con-iop" : "");
		}
		// 389 in the app (test version): [Forja] EEPorciento, a finer step than EECycleRate = 1's 130 %.
		{
			// 394 in the app (test version): EEPorcientoA50Hz (UpdateEERate50) uses the same step, from 100 %.
			// 403 in the app: EEPorcientoSiPuede, the same at any refresh rate.
			s_ee_50_any = s_profile.ee_percent_can > 100;
			// 406: the same game's profile read again (a row of the menu) with the rate this put: it goes on.
			// 440: the game's own rate while a movie or the CPU automático has another there, and a second row of the same menu too (the state is
			// 0 until the game runs again). Before, either left the PS2 CPU at a fixed rate for the rest of the session.
			const int own_rate = s_cpu_auto_steps > 0 ? s_cpu_auto_base : s_video_active ? s_video_saved_rate :
								 static_cast<int>(EmuConfig.Speedhacks.EECycleRate);
			const bool ours = !new_game && own_rate == 1 && (s_ee_50_state >= 1 || s_ee_50_kept);
			// 628 in the app: 150, 180, 200 or 300 % chosen by the player in the row: fixed there, nothing of the below moves it (only the CPU
			// automático, if it is on). /data/ForjaSX2/vm-cpu-alta-no leaves it in 130.
			const bool high = !s_ee_50_any && s_profile.ee_percent > 130 && HighCpuAllowed();
			const bool was_high = s_game_ee_fixed != 0;
			s_game_ee_fixed = high ? std::min(s_profile.ee_percent, 300) : 0;
			s_ee_50_state = !high && (s_ee_50_any || s_profile.ee_percent_50 > 100) && (own_rate == 0 || ours || (s_ee_50_any && own_rate == 1)) ? 0 : -1;
			s_ee_50_kept = s_ee_50_state == 0 && ours;
			if (s_ee_50_state < 0 || new_game)
				s_ee_can_now = 100;
			const int asked = s_ee_50_state != 0 ? s_profile.ee_percent : s_ee_50_any ? s_profile.ee_percent_can : s_profile.ee_percent_50;
			int percent = high ? s_game_ee_fixed : asked > 100 && asked < 130 ? asked : 0; // 422: over 130 % UpdateEERateCan goes up from it
			if (s_ee_50_kept && s_ee_50_any && s_ee_can_now > 100) // 440: the EE's code still runs at this one
				percent = s_ee_can_now == 130 ? 0 : s_ee_can_now;
			if (s_ee_50_state == 0)
				ProbeLog("PS2 CPU %s: %d %% (%s)\n", s_ee_50_any ? "where it can (403)" : "at 50 Hz (394)", percent ? percent : std::clamp(asked, 130, 300),
					ProfileOriginName(s_ee_50_any ? s_profile.ee_percent_can_origin : s_profile.ee_percent_50_origin));
			const u32 percent_before = g_forja_ee_percent.exchange(static_cast<u32>(percent), std::memory_order_relaxed);
			// 628: from the row, between two steps with EECycleRate at 1 in both, nothing else tells the EE's code (at a game's start it isn't made yet).
			if (!new_game && (high || was_high) && percent_before != static_cast<u32>(percent) && EmuConfig.Speedhacks.EECycleRate == 1 &&
				VMManager::HasValidVM() && (!ForjaEERecRepatchPercent || !ForjaEERecRepatchPercent(static_cast<u32>(percent))))
				Cpu->Reset();
			if (percent)
				ProbeLog("PS2 CPU (389): %d %% where EECycleRate is 1 (%s)\n", percent, ProfileOriginName(s_profile.ee_percent_origin));
		}
		// 336 in the app, "IOP en paralelo" ([Forja] IopParalelo; pcsx2/ForjaIopThread.h). It starts 10 s into the game, never at its boot.
		// In /data/ForjaSX2/: vm-iop-paralelo-no turns it off; vm-iop-paralelo-serie and vm-iop-paralelo-estricto are modes 4 and 5.
		{
			static constexpr const char* modes[] = {"off", "1, measure and simulate", "2, its own thread", "3, A/B by windows (A the EE's thread, B its own)",
				"4, its own thread, the EE waiting for each turn", "5, its own thread, the EE waiting at each event test",
				"6, its own thread once the EE needs it (542)"};
			const bool no = ForjaParejo::Marca("/data/ForjaSX2/vm-iop-paralelo-no");
			const char* marker = no ? ", vm-iop-paralelo-no" : "";
			int mode = (no || s_ps1_game) ? 0 : std::clamp(s_profile.iop_par, 0, 6);
			if (!no && !s_ps1_game && ForjaParejo::Marca("/data/ForjaSX2/vm-iop-paralelo-serie"))
				mode = 4, marker = ", vm-iop-paralelo-serie";
			else if (!no && !s_ps1_game && ForjaParejo::Marca("/data/ForjaSX2/vm-iop-paralelo-estricto"))
				mode = 5, marker = ", vm-iop-paralelo-estricto";
			// 542 in the app: IopStoppedMark. Not in the automatic test: its steps compare settings.
			if (new_game)
			{
				s_iop_stopped_path.clear();
				if (!s_ps1_game && !s_profile.serial.empty() && s_profile.crc != 0 && !AutotestRunning())
				{
					mkdir("/data/ForjaSX2/cache", 0777);
					mkdir("/data/ForjaSX2/cache/ritmo", 0777);
					char name[192];
					std::snprintf(name, sizeof(name), "/data/ForjaSX2/cache/ritmo/%s_%08X.iop.txt", Path::SanitizeFileName(s_profile.serial).c_str(),
						s_profile.crc);
					s_iop_stopped_path = name;
				}
			}
			// (543: nor over what the laboratory asks for)
			if (mode && !*marker && s_profile.iop_par_origin != ForjaGameProfile::Origin::Player && s_profile.iop_par_origin != ForjaGameProfile::Origin::Lab &&
				IopStoppedMark(false))
				mode = 0, marker = ", the game stopped with it the last time (542)";
			ForjaIop::g_modo.store(mode, std::memory_order_relaxed);
			ForjaIop::g_mirar_coste.store(!ForjaParejo::Marca("/data/ForjaSX2/vm-iop-coste-no"), std::memory_order_relaxed); // 722
			s_iop_asked = ForjaParejo::Marca("/data/ForjaSX2/vm-iop-hace-falta"); // 722: to try it in a game that doesn't ask for it
			if (mode || no || s_profile.iop_par_origin != ForjaGameProfile::Origin::Global)
				ProbeLog("IOP parallel (336): %s (%s)%s\n", modes[mode], ProfileOriginName(s_profile.iop_par_origin), marker);
			// 360 in the app: how far behind it may be. A quarter of a frame at the most.
			const int tope = s_profile.iop_tope > 0 ? std::clamp(s_profile.iop_tope, 2048, 1228800) : 0;
			ForjaIop::g_tope.store(static_cast<u32>(tope), std::memory_order_relaxed);
			if (tope)
				ProbeLog("IOP parallel (336): up to %d EE cycles behind (%s) (360)\n", tope, ProfileOriginName(s_profile.iop_tope_origin));
		}
		// 202 in the app: the 193's meter of VIF1 pieces (two TSC reads a piece and a jump table a code: ~2-5 % of the EE in Shadow of the
		// Colossus) only with /data/ForjaSX2/vm-vif-medidor.
		g_forja_vifm_on = access("/data/ForjaSX2/vm-vif-medidor", F_OK) == 0;
		if (g_forja_vifm_on)
			ProbeLog("VIF1 pieces meter (193 in the app): on (vm-vif-medidor)\n");
		// 195 in the app, "VIF en su hilo" ([Forja] VifHilo; informes/VIF_HILO_PROPIO_PLAN_2026-11-22.md). /data/ForjaSX2/vm-vif-hilo-no
		// turns it off.
		{
			const bool no = access("/data/ForjaSX2/vm-vif-hilo-no", F_OK) == 0;
			const bool on = !no && s_profile.vif_hilo == 1;
			ForjaVifT::g_mode.store(on ? 1 : 0, std::memory_order_relaxed);
			if (on || no || s_profile.vif_hilo_origin != ForjaGameProfile::Origin::Global)
				ProbeLog("VIF thread (195 in the app): %s (%s)%s\n", on ? "on" : "off", ProfileOriginName(s_profile.vif_hilo_origin),
					no ? ", vm-vif-hilo-no" : "");
		}
		// 248 in the app, "Avisos del VU1 en tandas" ([Forja] VU1AvisosTanda; pcsx2/MTGS.cpp). vm-vu1-avisos-uno turns it off; off with "VIF
		// en su hilo" too (its thread writes the VU1's ring as well).
		{
			const bool one = access("/data/ForjaSX2/vm-vu1-avisos-uno", F_OK) == 0;
			const int cap = (!one && s_profile.vu1_avisos_tanda > 1 && ForjaVifT::g_mode.load(std::memory_order_relaxed) == 0) ?
								s_profile.vu1_avisos_tanda : 0;
			MTGS::s_forja_mtvu_cap = static_cast<u32>(cap);
			if (cap || one || s_profile.vu1_avisos_tanda_origin != ForjaGameProfile::Origin::Global)
				ProbeLog("VU1 notices in batches (248 in the app): %s%d (%s)%s\n", cap ? "up to " : "off, ", cap,
					ProfileOriginName(s_profile.vu1_avisos_tanda_origin), one ? ", vm-vu1-avisos-uno" : "");
		}
		// 249 in the app, "Cadena en bruto, modo comprobación" ([Forja] VifCadenaEnBruto; pcsx2/MTVU.cpp, Vif1_Dma.cpp). vm-vif-cadena-no
		// turns it off; off with "VIF en su hilo", "VIF en tramos" or "VIF sin copia" too (their own commands in the VU1's ring).
		{
			const bool no = access("/data/ForjaSX2/vm-vif-cadena-no", F_OK) == 0;
			const bool others = ForjaVifT::g_mode.load(std::memory_order_relaxed) != 0 ||
								g_forja_vif_tramos_mode.load(std::memory_order_relaxed) != 0 ||
								g_forja_vif_nocopy_mode.load(std::memory_order_relaxed) != 0;
			// 250 in the app: 2 "Cadena copiada" (the EE copies each chain at its start, the VU thread reads the copy).
			int mode = (!no && !others && s_profile.vif_cadena > 0) ? s_profile.vif_cadena : 0;
			// 254 in the app: 3 "UNPACK desde la copia" (the VU thread unpacks from the copy after checking 65.536); vm-vif-unpack-copia-no: 2.
			const bool upk_no = access("/data/ForjaSX2/vm-vif-unpack-copia-no", F_OK) == 0;
			if (mode > 2 && upk_no)
				mode = 2;
			// 256 in the app: 4 "Programas desde la copia" (the VU1's programs started by the chain from the copy too); vm-vif-programa-copia-no: 3.
			const bool prog_no = access("/data/ForjaSX2/vm-vif-programa-copia-no", F_OK) == 0;
			if (mode > 3 && prog_no)
				mode = 3;
			// 257 in the app: 5 "MPG desde la copia" (the chain's MPG pieces from the copy too); vm-vif-mpg-copia-no: 4.
			const bool mpg_no = access("/data/ForjaSX2/vm-vif-mpg-copia-no", F_OK) == 0;
			if (mode > 4 && mpg_no)
				mode = 4;
			// 259 in the app: 6 "DIRECT desde la copia" (the chain's DIRECTs go to the GS through the VU thread, from the copy);
			// vm-vif-direct-copia-no: 5.
			const bool direct_no = access("/data/ForjaSX2/vm-vif-direct-copia-no", F_OK) == 0;
			if (mode > 5 && direct_no)
				mode = 5;
			g_forja_cadena_mode.store(mode, std::memory_order_relaxed);
			// 258 in the app, "Copia A/B" (261: the DIRECTs again, with "Avisos a tiempo"): with 6, each Performance window switches between
			// the DIRECTs from the copy (B) and sent whole (A); vm-vif-copia-ab-no leaves B.
			const bool ab_no = access("/data/ForjaSX2/vm-vif-copia-ab-no", F_OK) == 0;
			g_forja_copia_ab.store((mode >= 6 && !ab_no) ? 1 : -1, std::memory_order_relaxed);
			// 264 in the app, "Recorrido rápido" ([Forja] VifRecorridoRapido; pcsx2/MTVU.cpp): the VU thread's walk of the chain (1 and up)
			// takes the codes that come most in one loop. 2: A/B through "Copia A/B" (B with it) when the DIRECTs' A/B isn't on.
			// vm-vif-rapido-no turns it off. (The 262's "Recorrido con anticipo" lost 1,5 FPS by pairs and is gone.)
			{
				const bool fr_no = access("/data/ForjaSX2/vm-vif-rapido-no", F_OK) == 0;
				const int fr = (mode >= 1 && !fr_no && s_profile.vif_rapido > 0) ? s_profile.vif_rapido : 0;
				const bool fr_ab = fr == 2 && mode < 6 && !ab_no;
				g_forja_rapido.store(fr == 0 ? 0 : fr_ab ? 2 : 1, std::memory_order_relaxed);
				if (fr_ab)
					g_forja_copia_ab.store(1, std::memory_order_relaxed);
				// 290 in the app, "Recorrido en tandas" (VifRecorridoRapido 3; 4: A/B through "Copia A/B", B with it): the fast loop goes on
				// through the piece once it has what the VU thread asked for. vm-vif-tandas-no turns it off.
				{
					const bool tb_no = access("/data/ForjaSX2/vm-vif-tandas-no", F_OK) == 0;
					const bool tb_ab = fr == 4 && mode < 6 && !ab_no;
					g_forja_tandas.store((fr >= 3 && !tb_no) ? (tb_ab ? 2 : 1) : 0, std::memory_order_relaxed);
					if (fr >= 3 && tb_ab && !tb_no)
						g_forja_copia_ab.store(1, std::memory_order_relaxed);
					if (fr >= 3 || tb_no)
						ProbeLog("VIF1 walk in batches (290 in the app, \"Recorrido en tandas\"): %s%s\n",
							(fr < 3 || tb_no) ? "off" : tb_ab ? "A/B (each Performance window, B with it first)" : "on",
							tb_no ? " (vm-vif-tandas-no)" : "");
				}
				if (fr || fr_no || s_profile.vif_rapido_origin != ForjaGameProfile::Origin::Global)
					ProbeLog("VIF1 fast walk (264 in the app, \"Recorrido rápido\"): %s (%s)%s\n",
						fr_ab ? "A/B (each Performance window, B with it first)" : fr ? "on" : "off",
						ProfileOriginName(s_profile.vif_rapido_origin), fr_no ? ", vm-vif-rapido-no" : "");
			}
			// 266 in the app: "Recorte a mano"'s A/B (VU1AManoRecorte = 2) through "Copia A/B" too (B with it). Another A/B on the same switch
			// would mix the two: said in the log. vm-vif-copia-ab-no leaves it on.
			if (g_forja_vu1_mano_recorte.load(std::memory_order_relaxed) == 2)
			{
				const bool shared = g_forja_copia_ab.load(std::memory_order_relaxed) >= 0;
				if (ab_no)
					g_forja_vu1_mano_recorte.store(1, std::memory_order_relaxed);
				else
				{
					g_forja_copia_ab.store(1, std::memory_order_relaxed);
					if (shared)
						ProbeLog("VU1 clip pass by hand (266): its A/B shares \"Copia A/B\" with another A/B (the sides mix both)\n");
				}
			}
			// 331 in the app: "Recortador a mano"'s A/B (VU1RecorteMano = 3), the same way.
			if (g_forja_vu1_recorte_real.load(std::memory_order_relaxed) == 3)
			{
				const bool shared = g_forja_copia_ab.load(std::memory_order_relaxed) >= 0;
				if (ab_no)
					g_forja_vu1_recorte_real.store(2, std::memory_order_relaxed);
				else
				{
					g_forja_copia_ab.store(1, std::memory_order_relaxed);
					if (shared)
						ProbeLog("VU1 clipper by hand (331): its A/B shares \"Copia A/B\" with another A/B (the sides mix both)\n");
				}
			}
			// 347 in the app: "VU1 a mano (Bully)"'s A/B (VU1ManoBully = 3), the same way.
			if (g_forja_vu1_mano_bully.load(std::memory_order_relaxed) == 3)
			{
				const bool shared = g_forja_copia_ab.load(std::memory_order_relaxed) >= 0;
				if (ab_no)
					g_forja_vu1_mano_bully.store(2, std::memory_order_relaxed);
				else
				{
					g_forja_copia_ab.store(1, std::memory_order_relaxed);
					if (shared)
						ProbeLog("VU1 by hand, Bully (347): its A/B shares \"Copia A/B\" with another A/B (the sides mix both)\n");
				}
			}
			// 362 in the app: "VU1 a mano (Shadow)"'s A/B (VU1ManoShadow = 3), the same way.
			if (g_forja_vu1_mano_shadow.load(std::memory_order_relaxed) == 3)
			{
				const bool shared = g_forja_copia_ab.load(std::memory_order_relaxed) >= 0;
				if (ab_no)
					g_forja_vu1_mano_shadow.store(2, std::memory_order_relaxed);
				else
				{
					g_forja_copia_ab.store(1, std::memory_order_relaxed);
					if (shared)
						ProbeLog("VU1 by hand, Shadow (362): its A/B shares \"Copia A/B\" with another A/B (the sides mix both)\n");
				}
			}
			// 272 in the app: "Salto que baja solo"'s A/B (SaltoBajaSolo = 2) through "Copia A/B" too (B with it). Another A/B on the same
			// switch would mix the two: said in the log. vm-vif-copia-ab-no leaves it on.
			if (s_skip_probe_mode >= 2) // 274: 3 too
			{
				const bool shared = g_forja_copia_ab.load(std::memory_order_relaxed) >= 0;
				if (ab_no)
					s_skip_probe_mode = 1;
				else
				{
					g_forja_copia_ab.store(1, std::memory_order_relaxed);
					if (shared)
						ProbeLog("Cycle skip goes down by itself (272): its A/B shares \"Copia A/B\" with another A/B (the sides mix both)\n");
				}
			}
			{
				// 258 in the app, "Reloj sin choques" (ps4/runtime/ps4_runtime.cpp): vm-reloj-contador counts the clock's reads again.
				static bool s_clock_said = false;
				const bool count = access("/data/ForjaSX2/vm-reloj-contador", F_OK) == 0;
				ps4_clock_count_reads(count ? 1 : 0);
				if (!s_clock_said)
				{
					s_clock_said = true;
					ProbeLog("Clock without clashes (258 in the app): %s\n", count ? "off, vm-reloj-contador" : "on (factory)");
				}
			}
			if (mode >= 6)
				ProbeLog("VIF1 copy A/B (261 in the app, the DIRECTs with the GS notices on time): %s\n", ab_no ? "off, vm-vif-copia-ab-no" : "on (each Performance window, B first)");
			if (mode || no || s_profile.vif_cadena_origin != ForjaGameProfile::Origin::Global)
				ProbeLog("VIF1 raw chain (249/250 in the app): %s (%s)%s%s%s%s\n",
					mode >= 6 ? "copy check + unpacks, programs, MPG and DIRECTs from the copy" :
					mode >= 5 ? "copy check + unpacks, programs and MPG from the copy" :
					mode >= 4 ? "copy check + unpacks and programs from the copy" : mode >= 3 ? "copy check + unpacks from the copy" :
					mode >= 2 ? "copy check" : mode ? "check" : "off",
					ProfileOriginName(s_profile.vif_cadena_origin), no ? ", vm-vif-cadena-no" : "", upk_no ? ", vm-vif-unpack-copia-no" : "",
					prog_no ? ", vm-vif-programa-copia-no" : mpg_no ? ", vm-vif-mpg-copia-no" : direct_no ? ", vm-vif-direct-copia-no" : "",
					others ? ", another VIF1 way is on" : "");
		}
		// 344 in the app (test version), "Cadena sin el EE" ([Forja] VifCadenaSinEE; pcsx2/ForjaSinEE.cpp). Only with the VIF1 the EE's own way
		// (as "Cadena en bruto"); vm-vif-sinee-no turns it off.
		{
			const bool no = access("/data/ForjaSX2/vm-vif-sinee-no", F_OK) == 0;
			const bool others = ForjaVifT::g_mode.load(std::memory_order_relaxed) != 0 ||
								g_forja_vif_tramos_mode.load(std::memory_order_relaxed) != 0 ||
								g_forja_vif_nocopy_mode.load(std::memory_order_relaxed) != 0;
			const int mode = (!no && !others && s_profile.vif_sinee > 0) ? s_profile.vif_sinee : 0;
			ForjaSinEE::Enciende(mode, s_profile.crc);
			// 366 in the app: under a frame.
			const int espera = mode ? std::clamp(s_profile.vif_sinee_espera, 0, 8000) : 0;
			ForjaSinEE::g_espera.store(static_cast<u32>(espera) * 1000u, std::memory_order_relaxed);
			// 721 in the app: a game whose profile says nothing is only left to go on while its list is being copied (ForjaSinEE.h).
			const bool tope_auto = espera && s_profile.vif_sinee_espera_origin == ForjaGameProfile::Origin::Global &&
								   access("/data/ForjaSX2/vm-vif-tope-no", F_OK) != 0;
			ForjaSinEE::g_tope_auto.store(tope_auto, std::memory_order_relaxed);
			// 408 in the app (test version): [Forja] VifSinEEGif.
			ForjaSinEE::g_gif.store(mode && s_profile.vif_sinee_gif > 0, std::memory_order_relaxed);
			ForjaSinEE::g_bits_dt.store(mode && s_profile.vif_sinee_dt > 0, std::memory_order_relaxed); // 448 in the app
			ForjaSinEE::g_seguidas.store(access("/data/ForjaSX2/vm-vif-seguidas-no", F_OK) != 0, std::memory_order_relaxed); // 579 in the app
			ForjaSinEE::g_chicas.store(access("/data/ForjaSX2/vm-vif-chicas-no", F_OK) == 0 ? 0 : 16, std::memory_order_relaxed); // 579 in the app
			if (mode && s_profile.vif_sinee_dt >= 0)
				ProbeLog("VIF1 chain without the EE (344 in the app): with the VU1's D or T bit set too (448): %s (%s)\n", s_profile.vif_sinee_dt > 0 ? "yes" : "no",
					ProfileOriginName(s_profile.vif_sinee_dt_origin));
			if (mode && s_profile.vif_sinee_gif >= 0)
				ProbeLog("VIF1 chain without the EE (344 in the app): its programs while PATH3 sends (408): %s (%s)\n", s_profile.vif_sinee_gif > 0 ? "on" : "off",
					ProfileOriginName(s_profile.vif_sinee_gif_origin));
			if (espera)
				ProbeLog("VIF1 chain without the EE (344 in the app): the game goes on up to %d thousand cycles a chain while its lists come (%s) (366)%s\n",
					espera, ProfileOriginName(s_profile.vif_sinee_espera_origin), tope_auto ? ", and only while they are being copied (721)" : "");
			if (mode || no || s_profile.vif_sinee_origin != ForjaGameProfile::Origin::Global)
				ProbeLog("VIF1 chain without the EE (344 in the app): %s (%s)%s%s\n",
					mode == 1 ? "check (one chain in two)" : mode == 2 ? "on (120 chains checked first, then 1 in 64)" :
					mode == 3 ? "A/B by two windows (120 chains checked first)" : "off",
					ProfileOriginName(s_profile.vif_sinee_origin), no ? ", vm-vif-sinee-no" : "", others ? ", another VIF1 way is on" : "");
		}
		// 194 in the app, "Aviso al VU1 por pedazo" ([Forja] VU1AvisoPorPedazo): the EE tells the VU thread once per VIF1 piece (the PS5
		// port's kick batching, vk-285-84; WaitVU and the other waits flush a deferred kick first). Shadow of the Colossus' heavy view sends
		// the VU thread over a million packets a second in ~440,000 pieces (the 193). /data/ForjaSX2/vm-vu1-aviso-cada-paquete turns it off.
		{
			const bool every = access("/data/ForjaSX2/vm-vu1-aviso-cada-paquete", F_OK) == 0;
			const bool on = !every && s_profile.mtvu_batch == 1;
			g_orbis_mtvu_batch.store(on ? 1 : 0, std::memory_order_relaxed);
			if (on || every || s_profile.mtvu_batch_origin != ForjaGameProfile::Origin::Global)
				ProbeLog("VU1 kick per piece (194 in the app): %s (%s)%s\n", on ? "on" : "off", ProfileOriginName(s_profile.mtvu_batch_origin),
					every ? ", vm-vu1-aviso-cada-paquete" : "");
		}
		// 183 in the app, "A/B en un dibujo" ([Forja] GSDibujoAB; pcsx2/GS/GSState.cpp, informes/AB_EN_UN_DIBUJO_PLAN_2026-11-22.md).
		// /data/ForjaSX2/vm-gs-ab-no turns it off; vm-gs-ab-ensayo only joins and draws the pieces back one by one (the check).
		const bool no = access("/data/ForjaSX2/vm-gs-ab-no", F_OK) == 0;
		const bool trial = !no && access("/data/ForjaSX2/vm-gs-ab-ensayo", F_OK) == 0;
		// 190: on for every game (mode 2, exact: the second alpha pass draws piece by piece), the profile can say otherwise (Shadow
		// of the Colossus 3); confirmed in Shadow's heavy view with the 189 (10-12 -> 14-16 frames, the picture right).
		// 512: and "Modo seguro" Total turns it off (it stayed at 2).
		const int mode = no ? 0 : (trial ? 1 : (s_profile.gs_ab < 0 ? (s_profile.safe_mode >= 2 ? 0 : 2) : s_profile.gs_ab));
		g_forja_gs_ab.store(mode, std::memory_order_relaxed);
		if (mode != 0 || no || s_profile.gs_ab_origin != ForjaGameProfile::Origin::Global)
			ProbeLog("GS A/B in one draw (183 in the app): mode %d (%s)%s%s\n", mode, ProfileOriginName(s_profile.gs_ab_origin),
				no ? ", vm-gs-ab-no" : "", trial ? ", vm-gs-ab-ensayo" : "");
	}
	{
		// 349 in the app (test version), "Franjas juntas" ([Forja] GSFranjas; pcsx2/GS/GSState.cpp). vm-gs-franjas-no turns it off.
		const bool no_strips = access("/data/ForjaSX2/vm-gs-franjas-no", F_OK) == 0;
		const int strips = no_strips ? 0 : std::max(s_profile.gs_franjas, 0);
		g_forja_gs_franjas.store(strips, std::memory_order_relaxed);
		if (strips != 0 || no_strips || s_profile.gs_franjas_origin != ForjaGameProfile::Origin::Global)
			ProbeLog("GS strips (349 in the app): %s (%s)%s\n", strips ? "on" : "off", ProfileOriginName(s_profile.gs_franjas_origin),
				no_strips ? ", vm-gs-franjas-no" : "");
		// 393 in the app (test version), "Pares de dos formatos" ([Forja] GSABDosFormatos; pcsx2/GS/GSState.cpp).
		g_forja_gs_ab_mix.store(std::max(s_profile.gs_ab_mix, 0), std::memory_order_relaxed);
		if (s_profile.gs_ab_mix_origin != ForjaGameProfile::Origin::Global)
			ProbeLog("GS A/B with two formats (393 in the app): mode %d (%s)\n", std::max(s_profile.gs_ab_mix, 0),
				ProfileOriginName(s_profile.gs_ab_mix_origin));
		// 545 in the app, "A/B por pasadas" ([Forja] GSABPorPasadas; pcsx2/GS/GSState.cpp). vm-gs-pasadas-no turns it off. 571: 5 starts without
		// it (HostVM.cpp turns it on); a row of the menu saved comes through here too, and it stays on.
		const bool no_passes = access("/data/ForjaSX2/vm-gs-pasadas-no", F_OK) == 0;
		static u32 s_passes_crc = 0;
		const bool passes_auto = !no_passes && s_profile.gs_ab_passes == 5;
		const bool passes_go_on = passes_auto && !new_game && s_passes_crc == s_profile.crc &&
			g_forja_gs_ab_passes_auto.load(std::memory_order_relaxed) && g_forja_gs_ab_passes.load(std::memory_order_relaxed) == 1;
		s_passes_crc = s_profile.crc;
		g_forja_gs_ab_regs.store(access("/data/ForjaSX2/vm-gs-firma-no", F_OK) != 0, std::memory_order_relaxed); // 573
		g_forja_gs_lotes.store(access("/data/ForjaSX2/vm-gs-lotes-no", F_OK) != 0, std::memory_order_relaxed); // 574
		g_forja_gs_funde.store(access("/data/ForjaSX2/vm-gs-funde-no", F_OK) != 0, std::memory_order_relaxed); // 579
		g_forja_gs_ab_light.store(access("/data/ForjaSX2/vm-gs-ab-ligero-no", F_OK) != 0, std::memory_order_relaxed); // 579
		g_forja_gs_ab_always.store(access("/data/ForjaSX2/vm-gs-juntar-no", F_OK) != 0, std::memory_order_relaxed); // 579
		g_forja_vk_sets.store(access("/data/ForjaSX2/vm-gs-juegos-no", F_OK) != 0, std::memory_order_relaxed); // 579
		g_forja_rec_one.store(access("/data/ForjaSX2/vm-gs-registro-no", F_OK) != 0, std::memory_order_relaxed); // 579
		g_forja_gs_strip8.store(access("/data/ForjaSX2/vm-gs-tiras-no", F_OK) != 0, std::memory_order_relaxed); // 579
		g_forja_rep_direct.store(access("/data/ForjaSX2/vm-gs-recto-no", F_OK) != 0, std::memory_order_relaxed); // 579
		g_forja_gs_in_place.store(access("/data/ForjaSX2/vm-gs-sitio-no", F_OK) != 0, std::memory_order_relaxed); // 579
		ForjaGsDos::g_refresh_apart.store(access("/data/ForjaSX2/vm-gs-refresco-no", F_OK) != 0, std::memory_order_relaxed); // 580
		g_forja_gs_hot.store(access("/data/ForjaSX2/vm-gs-caliente-no", F_OK) != 0, std::memory_order_relaxed); // 579
		g_forja_gs_nap.store(access("/data/ForjaSX2/vm-gs-siesta-no", F_OK) != 0, std::memory_order_relaxed); // 587
		g_forja_gs_lead.store(access("/data/ForjaSX2/vm-gs-ventaja-32", F_OK) == 0 ? 32 : access("/data/ForjaSX2/vm-gs-ventaja-128", F_OK) == 0 ? 128 : 0,
			std::memory_order_relaxed); // 587
		g_forja_rep_ahead.store(access("/data/ForjaSX2/vm-gs-adelanto-no", F_OK) != 0, std::memory_order_relaxed); // 579
		g_forja_rep_brief.store(access("/data/ForjaSX2/vm-gs-mirada-no", F_OK) != 0, std::memory_order_relaxed); // 592
		g_forja_rep_reads.store(access("/data/ForjaSX2/vm-gs-lee-destino-no", F_OK) != 0, std::memory_order_relaxed); // 685
		g_forja_rep_bare.store(access("/data/ForjaSX2/vm-gs-sin-textura-no", F_OK) != 0, std::memory_order_relaxed); // 686
		g_forja_rep_nothing.store(access("/data/ForjaSX2/vm-gs-sin-efecto-no", F_OK) != 0, std::memory_order_relaxed); // 687
		g_forja_rep_palette.store(access("/data/ForjaSX2/vm-gs-pregunta-paleta-no", F_OK) != 0, std::memory_order_relaxed); // 688
		g_forja_draw_again.store(access("/data/ForjaSX2/vm-gs-suelto-no", F_OK) != 0, std::memory_order_relaxed); // 592
		g_forja_gs_fetch.store(access("/data/ForjaSX2/vm-gs-pedido-no", F_OK) != 0, std::memory_order_relaxed); // 592
		g_forja_gs_run_brief.store(access("/data/ForjaSX2/vm-gs-corrida-no", F_OK) != 0, std::memory_order_relaxed); // 592
		g_forja_gs_tell.store(access("/data/ForjaSX2/vm-gs-avisos-no", F_OK) != 0, std::memory_order_relaxed); // 593
		g_forja_gs_whole.store(access("/data/ForjaSX2/vm-gs-entera-no", F_OK) != 0, std::memory_order_relaxed); // 593
		g_forja_gs_pal_once.store(access("/data/ForjaSX2/vm-gs-paletas-no", F_OK) != 0, std::memory_order_relaxed); // 579
		g_forja_gs_again.store(access("/data/ForjaSX2/vm-gs-pareja-no", F_OK) != 0, std::memory_order_relaxed); // 579
		g_forja_gs_run_trace.store(access("/data/ForjaSX2/vm-gs-traza-tira-no", F_OK) != 0, std::memory_order_relaxed); // 579
		ForjaCopias::g_on.store(access("/data/ForjaSX2/vm-gs-grabador-copia-no", F_OK) != 0, std::memory_order_relaxed); // 588
		g_forja_gs_same_known.store(access("/data/ForjaSX2/vm-gs-malla-no", F_OK) != 0, std::memory_order_relaxed); // 588
		g_forja_gs_regs.store(access("/data/ForjaSX2/vm-gs-registros-no", F_OK) != 0, std::memory_order_relaxed); // 585
		g_forja_gs_copy_trace.store(access("/data/ForjaSX2/vm-gs-traza-copia-no", F_OK) != 0, std::memory_order_relaxed); // 585
		g_forja_gs_sprites.store(access("/data/ForjaSX2/vm-gs-sprites-no", F_OK) != 0, std::memory_order_relaxed); // 585
		g_forja_gs_far.store(access("/data/ForjaSX2/vm-gs-lejos-no", F_OK) != 0, std::memory_order_relaxed); // 594
		g_forja_gs_init_apart.store(access("/data/ForjaSX2/vm-gs-espera-no", F_OK) != 0, std::memory_order_relaxed); // 615
		ForjaVkRec::g_copies.store(access("/data/ForjaSX2/vm-gs-copias-cola-no", F_OK) != 0, std::memory_order_relaxed); // 616
		ProbeLog("GS recorder without waits: uploads (615) %s, copies (616) %s\n", g_forja_gs_init_apart.load(std::memory_order_relaxed) ? "on" : "off, vm-gs-espera-no",
			ForjaVkRec::g_copies.load(std::memory_order_relaxed) ? "on" : "off, vm-gs-copias-cola-no");
		g_forja_gs_cut_meter.store(access("/data/ForjaSX2/vm-gs-cortes-medidor", F_OK) == 0, std::memory_order_relaxed); // 579
		if (new_game || ForjaSubidas::g_on.load(std::memory_order_relaxed) != 2)
			ForjaSubidas::g_on.store(access("/data/ForjaSX2/vm-gs-subidas-no", F_OK) != 0 ? 1 : 0, std::memory_order_relaxed); // 579
		ForjaSubidas::g_lazy.store(access("/data/ForjaSX2/vm-gs-perezosa-no", F_OK) != 0 ? 1 : 0, std::memory_order_relaxed); // 590
		// 575: a game where it gave up stays without it until the next start (a row of the menu saved comes through here too).
		if (const bool full = s_profile.gs_full_textures == 1 && access("/data/ForjaSX2/vm-gs-texturas-no", F_OK) != 0;
			new_game || !full || g_forja_gs_full.load(std::memory_order_relaxed) != 2)
			g_forja_gs_full.store(full ? 1 : 0, std::memory_order_relaxed);
		if (s_profile.gs_full_textures_origin != ForjaGameProfile::Origin::Global)
			ProbeLog("GS textures by content (575 in the app): %d (%s)\n", g_forja_gs_full.load(std::memory_order_relaxed),
				ProfileOriginName(s_profile.gs_full_textures_origin));
		g_forja_gs_ab_passes_auto.store(passes_auto, std::memory_order_relaxed);
		g_forja_gs_ab_passes.store(no_passes ? 0 : passes_auto ? (passes_go_on ? 1 : 0) : std::max(s_profile.gs_ab_passes, 0), std::memory_order_relaxed);
		if (new_game)
			s_techo_gone_crc = 0;
		g_forja_gs_ab_passes_ceiling.store(passes_go_on && s_techo_gone_crc != s_profile.crc, std::memory_order_relaxed); // and its ceiling, that the profile has just taken away
		if (!passes_go_on)
			g_forja_guard_note[0] = '\0'; // 573: another game, or without them: a hang isn't theirs
		if (no_passes || s_profile.gs_ab_passes_origin != ForjaGameProfile::Origin::Global)
			ProbeLog("GS A/B by passes (545 in the app): mode %d (%s)%s\n", g_forja_gs_ab_passes.load(std::memory_order_relaxed),
				ProfileOriginName(s_profile.gs_ab_passes_origin), no_passes ? ", vm-gs-pasadas-no" : "");
		// 378 in the app (test version): "Borrado una vez" (pcsx2/GS/ForjaClearOnce.h) and "Traza delante" (pcsx2/GS/ForjaGsDosHilos.h).
		ForjaClearOnce::g_mode.store(std::max(s_profile.gs_clear_once, 0), std::memory_order_relaxed);
		ForjaLecturas::g_modo.store(std::max(s_profile.lecturas, 0), std::memory_order_relaxed); // 415 in the app
		ProbeLog("Picture reads (415 in the app): %s\n", s_profile.lecturas > 0 ? "wait for the graphics card" : "without waiting");
		ForjaVkRec::g_more.store(s_profile.gs_rec_more > 0, std::memory_order_relaxed);
		if (s_profile.gs_rec_more_origin != ForjaGameProfile::Origin::Global)
			ProbeLog("GS recorder, everything (383 in the app): %s (%s)\n", s_profile.gs_rec_more > 0 ? "on" : "off", ProfileOriginName(s_profile.gs_rec_more_origin));
		ForjaGsDos::g_trace.store(std::max(s_profile.gs_trace_front, 0), std::memory_order_relaxed);
		if (s_profile.gs_clear_once_origin != ForjaGameProfile::Origin::Global || s_profile.gs_trace_front_origin != ForjaGameProfile::Origin::Global)
			ProbeLog("GS clears once (378 in the app): mode %d (%s); vertex trace in the front thread: mode %d (%s)\n",
				std::max(s_profile.gs_clear_once, 0), ProfileOriginName(s_profile.gs_clear_once_origin), std::max(s_profile.gs_trace_front, 0),
				ProfileOriginName(s_profile.gs_trace_front_origin));
		// 333 in the app (test version), "Pares juntos" ([Forja] GSParesJuntos; pcsx2/ForjaGsPares.h). /data/ForjaSX2/vm-gs-pares-no
		// turns it off. The A/B begins with side A (HostVM.cpp changes it every two windows).
		const bool no = access("/data/ForjaSX2/vm-gs-pares-no", F_OK) == 0;
		const int mode = no ? 0 : std::max(s_profile.gs_pares, 0);
		g_forja_gs_pares_side.store(0, std::memory_order_relaxed);
		g_forja_gs_pares.store(mode, std::memory_order_relaxed);
		if (mode != 0 || no || s_profile.gs_pares_origin != ForjaGameProfile::Origin::Global)
			ProbeLog("GS pares (333 in the app): mode %d (%s)%s\n", mode, ProfileOriginName(s_profile.gs_pares_origin),
				no ? ", vm-gs-pares-no" : "");
	}
	{
		// 335 in the app, "GS en dos hilos" ([Forja] GsDosHilos; pcsx2/GS/ForjaGsDosHilos.h): off unless the profile says. 1 compares, 2 two
		// threads, 3 its A/B by windows (HostVM.cpp), 4 the packets in the same thread. /data/ForjaSX2/vm-gs-dos-hilos-no turns it off.
		// It starts at the next refresh, and turns itself off (the log says why) with what its packets can't carry.
		const bool no = access("/data/ForjaSX2/vm-gs-dos-hilos-no", F_OK) == 0;
		int key = (no || s_profile.gs_two < 0) ? 0 : std::clamp(s_profile.gs_two, 0, 5);
		if (key == 5 && g_forja_gs_pares.load(std::memory_order_relaxed) != 0)
			key = 0; // 460: "Pares juntos" is what that game's profile chose, and they don't go together
		const int core = s_profile.gs_two_core >= 0 && s_profile.gs_two_core <= 5 ? s_profile.gs_two_core : 4; // 355: any of the game's
		ForjaGsDos::g_core.store(core, std::memory_order_relaxed);
		if (key != 0 && g_forja_gs_pares.exchange(0, std::memory_order_relaxed) != 0)
			ProbeLog("GS pares (333 in the app): off, its runs don't go in the packets of the 335 yet\n");
		// 512 in the app: a row of the menu saved comes through here too, and the game went back to one thread until it was seen full again.
		static u32 s_two_crc = 0;
		const bool goes_on = key == 5 && !new_game && s_two_crc == s_profile.crc && ForjaGsDos::g_key.load(std::memory_order_relaxed) == 5 &&
			ForjaGsDos::g_want.load(std::memory_order_relaxed) == 2;
		const bool learnt = key == 5 && s_learned.two_threads;
		s_two_crc = s_profile.crc;
		ForjaGsDos::g_key.store(key, std::memory_order_relaxed);
		ForjaGsDos::g_want.store(goes_on || learnt ? 2 : (key == 3 || key == 5) ? 0 : key, std::memory_order_relaxed);
		if (learnt && !goes_on)
			ProbeLog("GS dos hilos (335): two threads from the start, this game needed them the last time (512)\n");
		if (key != 0 || no || s_profile.gs_two_origin != ForjaGameProfile::Origin::Global)
			ProbeLog("GS dos hilos (335 in the app): key %d (%s), front on core %d%s\n", key, ProfileOriginName(s_profile.gs_two_origin), core,
				no ? ", vm-gs-dos-hilos-no" : "");
	}
	{
		// 315 in the app, "Grabador despierto": /data/ForjaSX2/vm-grabador-despierto-no turns it off, vm-grabador-despierto-si keeps it
		// on (no A/B).
		const bool no = access("/data/ForjaSX2/vm-grabador-despierto-no", F_OK) == 0;
		const bool yes = !no && access("/data/ForjaSX2/vm-grabador-despierto-si", F_OK) == 0;
		const int mode = no ? 0 : yes ? 1 : kForjaRecAwakeDefault;
		g_forja_rec_awake_side.store(0, std::memory_order_relaxed);
		g_forja_rec_awake_mode.store(mode, std::memory_order_relaxed);
		ProbeLog("GS recorder awake (315 in the app): mode %d%s\n", mode,
			no ? ", vm-grabador-despierto-no" : yes ? ", vm-grabador-despierto-si" : "");
	}
	{
		// 322 in the app (test version), "Dibujo repetido" ([Forja] GSDibujoRepetido, pcsx2/ForjaGsRepeat.h): 1 only measures and
		// compares, 2 the short way, 3 A/B (the short way on side B, two Performance windows each). Dragon Ball's profile says 3 (330), the
		// other games nothing (0). /data/ForjaSX2/vm-gs-repetido-no turns it off; vm-gs-repetido-medir, -si and -ab choose 1, 2 and 3
		// whatever the profile says. "Modo seguro" Total and the guardian's list win over those three (ForjaGameProfile.h).
		const bool safe = s_profile.gs_rep_blocked; // also in the games whose profile says nothing (ForjaGameProfile.h)
		const bool no = access("/data/ForjaSX2/vm-gs-repetido-no", F_OK) == 0;
		const bool ab = !no && access("/data/ForjaSX2/vm-gs-repetido-ab", F_OK) == 0;
		const bool yes = !no && !ab && access("/data/ForjaSX2/vm-gs-repetido-si", F_OK) == 0;
		const bool measure = !no && !ab && !yes && access("/data/ForjaSX2/vm-gs-repetido-medir", F_OK) == 0;
		const int mode = (no || safe) ? 0 : ab ? 3 : yes ? 2 : measure ? 1 : std::max(s_profile.gs_rep, 0);
		s_gs_rep = mode;
		g_forja_gs_rep_side.store(0, std::memory_order_relaxed);
		g_forja_gs_rep_mode.store(mode, std::memory_order_relaxed);
		if (mode != 0 || no || ab || yes || measure || s_profile.gs_rep_origin != ForjaGameProfile::Origin::Global)
			ProbeLog("GS repeated draw (322 in the app): mode %d (%s)%s%s\n", mode, ProfileOriginName(s_profile.gs_rep_origin),
				no ? ", vm-gs-repetido-no" : ab ? ", vm-gs-repetido-ab" : yes ? ", vm-gs-repetido-si" : measure ? ", vm-gs-repetido-medir" : "",
				safe && (ab || yes || measure) ? " (off by Modo seguro or the guardian: the marker does not count)" : "");
	}
	{
		// 171 in the app, "Vértices una vez" ([Forja] GSVerticesUnaVez; GSVertexTrace.cpp). 1 starts checking (both ways on each draw, the
		// old one kept; on by itself after 20,000 draws the same, off at the first different). /data/ForjaSX2/vm-gs-vertices-no turns it
		// off, vm-gs-vertices-comprobar only checks, vm-gs-vertices-directo goes on without checking.
		const bool no = access("/data/ForjaSX2/vm-gs-vertices-no", F_OK) == 0;
		const bool check_only = !no && access("/data/ForjaSX2/vm-gs-vertices-comprobar", F_OK) == 0;
		const bool direct = !no && !check_only && access("/data/ForjaSX2/vm-gs-vertices-directo", F_OK) == 0;
		const bool want = !no && (s_profile.gs_vt_once == 1 || check_only || direct);
		g_forja_gs_vt_once_checked.store(0, std::memory_order_relaxed);
		g_forja_gs_vt_once_wrong.store(0, std::memory_order_relaxed);
		g_forja_gs_vt_once_check_only.store(check_only, std::memory_order_relaxed);
		g_forja_gs_vt_once.store(want ? (direct ? 2 : 1) : 0, std::memory_order_relaxed);
		if (want || no || s_profile.gs_vt_once_origin != ForjaGameProfile::Origin::Global)
			ProbeLog("GS vertices once (171 in the app): %s (%s)%s%s%s\n", want ? (direct ? "on" : "checking first") : "off",
				ProfileOriginName(s_profile.gs_vt_once_origin), no ? ", vm-gs-vertices-no" : "", check_only ? ", vm-gs-vertices-comprobar" : "",
				direct ? ", vm-gs-vertices-directo" : "");
	}
	{
		// 152 in the app, "Ahorro del VU1" ([Forja] VU1Ahorro; /data/ForjaSX2/vm-vu1-ahorro-no turns it off). Set before the game's
		// first VU1 program: the VU thread reads it at every run.
		// The VU1's map (vm-vu1-mapa): its programs, their blocks and their x86 entries, after ~60 and ~120 s of play, to tell which VU1
		// microcode the samples' JIT addresses are (OrbisVU1Dump, the PS5 port's vk-285-74).
		s_vu1_map_wanted = access("/data/ForjaSX2/vm-vu1-mapa", F_OK) == 0;
		s_vu1_map_beats = 0;
		s_vu1_runs_wanted = access("/data/ForjaSX2/vm-vu1-corridas", F_OK) == 0;
		if (s_vu1_runs_wanted)
			ProbeLog("VU1 runs (478 in the app): on (vm-vu1-corridas), 256 runs' inputs every ~15 s of play to logs/vu1corridas-<n>.bin\n");
		g_forja_vu1_save_bad.store(access("/data/ForjaSX2/vm-vu1-corridas-mal", F_OK) == 0, std::memory_order_relaxed); // 574, the lab's
		// 220 in the app: the VIF1's codes (vm-vif1-volcado), from ~60 s of play until 1,048,576 codes (~0.4 s of Shadow's heavy view).
		s_vif1_rec_wanted = access("/data/ForjaSX2/vm-vif1-volcado", F_OK) == 0;
		s_vif1_rec_beats = 0;
		if (s_vif1_rec_wanted)
			ProbeLog("VIF1 dump (220 in the app): on (vm-vif1-volcado), from ~60 s of play to logs/vif1-0.bin\n");
		// 214 in the app: the EE recompiler's dump (vm-ee-jit-volcado), at ~60 and ~120 s of play.
		{
			s_ee_jit_dump_beats = 0;
			s_ee_jit_dump_lo = 0x00100000u;
			s_ee_jit_dump_hi = 0x02000000u;
			FILE* m = std::fopen("/data/ForjaSX2/vm-ee-jit-volcado", "rb");
			s_ee_jit_dump_wanted = m != nullptr;
			g_forja_ee_counts = m && access("/data/ForjaSX2/vm-ee-cuentas", F_OK) == 0; // before any block of the game is made
			if (m)
			{
				unsigned lo = 0, hi = 0;
				if (std::fscanf(m, "%x %x", &lo, &hi) == 2 && lo < hi)
				{
					s_ee_jit_dump_lo = lo;
					s_ee_jit_dump_hi = hi;
				}
				std::fclose(m);
				ProbeLog("EE JIT dump (214 in the app): on (vm-ee-jit-volcado), blocks in %08x-%08x at ~60 and ~120 s of play\n",
					s_ee_jit_dump_lo, s_ee_jit_dump_hi);
			}
		}
		if (s_vu1_map_wanted)
			ProbeLog("VU1 map (152 in the app): on (vm-vu1-mapa), dumps at ~60 and ~120 s of play to logs/vu1dump-0.bin and -1.bin\n");
		const bool no = access("/data/ForjaSX2/vm-vu1-ahorro-no", F_OK) == 0;
		const bool on = !no && s_profile.vu1_ahorro == 1;
		g_forja_vu1_ahorro.store(on, std::memory_order_relaxed);
		// 153 in the app, "Banderas muertas del VU1" ([Forja] VU1BanderasMuertas; /data/ForjaSX2/vm-vu1-banderas-exactas turns it off).
		// Before the game's first VU1 compile: microVU reads it as it compiles.
		const bool exact_flags = access("/data/ForjaSX2/vm-vu1-banderas-exactas", F_OK) == 0;
		const int dead = (exact_flags || s_profile.vu1_dead_flags < 0) ? 0 : (s_profile.vu1_dead_flags & 3);
		g_forja_vu1_dead_flags.store(dead, std::memory_order_relaxed);
		// 283 in the app, "Estado en una sola copia" (microVU_Branch.inl): on whenever the status flag is dead; /data/ForjaSX2/
		// vm-vu1-estado-copias turns it off (one state per status instance at each JR/JALR, as up to the 282).
		const bool status_copies = access("/data/ForjaSX2/vm-vu1-estado-copias", F_OK) == 0;
		g_forja_vu1_status_one_copy.store((dead & 1) && !status_copies, std::memory_order_relaxed);
		if (dead & 1)
			ProbeLog("VU1 status in one copy (283/284 in the app, every branch): %s\n", status_copies ? "off (vm-vu1-estado-copias)" : "on");
		// 286 in the app, "MAC en una sola copia": with the dead MAC flag and the status one in one copy; /data/ForjaSX2/vm-vu1-mac-copias turns it off.
		const bool mac_copies = access("/data/ForjaSX2/vm-vu1-mac-copias", F_OK) == 0;
		g_forja_vu1_mac_one_copy.store((dead & 2) && (dead & 1) && !status_copies && !mac_copies, std::memory_order_relaxed);
		if (dead & 2)
			ProbeLog("VU1 MAC in one copy (286 in the app): %s\n", g_forja_vu1_mac_one_copy.load(std::memory_order_relaxed) ? "on" : mac_copies ? "off (vm-vu1-mac-copias)" : "off (needs the status one)");
		if (dead || exact_flags || s_profile.vu1_dead_flags_origin != ForjaGameProfile::Origin::Global)
			ProbeLog("VU1 dead flags (153 in the app): %s%s (%s)%s\n", dead & 1 ? "status " : "", dead & 2 ? "MAC" : (dead ? "" : "none"),
				ProfileOriginName(s_profile.vu1_dead_flags_origin), exact_flags ? ", vm-vu1-banderas-exactas" : "");
		if (on || no || s_profile.vu1_ahorro_origin != ForjaGameProfile::Origin::Global)
			ProbeLog("VU1 savings (152 in the app): %s (%s)%s\n", on ? "on" : "off", ProfileOriginName(s_profile.vu1_ahorro_origin),
				no ? ", vm-vu1-ahorro-no" : "");
		// 157 in the app, "Registros entre bloques" ([Forja] VU1RegistrosEntreBloques; /data/ForjaSX2/vm-vu1-regs-no turns it off). Before the
		// game's first VU1 compile: microVU reads it as it compiles.
		const bool regs_no = access("/data/ForjaSX2/vm-vu1-regs-no", F_OK) == 0;
		const bool keep_regs = !regs_no && s_profile.vu1_keep_regs == 1;
		g_forja_vu1_keep_regs.store(keep_regs, std::memory_order_relaxed);
		if (keep_regs || regs_no || s_profile.vu1_keep_regs_origin != ForjaGameProfile::Origin::Global)
			ProbeLog("VU1 registers between blocks (157 in the app): %s (%s)%s\n", keep_regs ? "on" : "off",
				ProfileOriginName(s_profile.vu1_keep_regs_origin), regs_no ? ", vm-vu1-regs-no" : "");
		// 158 in the app, "Tres operandos" ([Forja] VU1TresOperandos; /data/ForjaSX2/vm-vu1-3op-no turns it off) and "Memoria del VU1
		// en un registro" ([Forja] VU1MemoriaEnRegistro; /data/ForjaSX2/vm-vu1-memreg-no). Before the game's first VU1 compile.
		const bool three_no = access("/data/ForjaSX2/vm-vu1-3op-no", F_OK) == 0;
		const bool three_op = !three_no && s_profile.vu1_three_op == 1;
		g_forja_vu1_three_op.store(three_op, std::memory_order_relaxed);
		if (three_op || three_no || s_profile.vu1_three_op_origin != ForjaGameProfile::Origin::Global)
			ProbeLog("VU1 three operands (158 in the app): %s (%s)%s\n", three_op ? "on" : "off",
				ProfileOriginName(s_profile.vu1_three_op_origin), three_no ? ", vm-vu1-3op-no" : "");
		const bool memreg_no = access("/data/ForjaSX2/vm-vu1-memreg-no", F_OK) == 0;
		const bool mem_reg = !memreg_no && s_profile.vu1_mem_reg == 1;
		g_forja_vu1_mem_reg.store(mem_reg, std::memory_order_relaxed);
		if (mem_reg || memreg_no || s_profile.vu1_mem_reg_origin != ForjaGameProfile::Origin::Global)
			ProbeLog("VU1 memory register (158 in the app): %s (%s)%s\n", mem_reg ? "on" : "off",
				ProfileOriginName(s_profile.vu1_mem_reg_origin), memreg_no ? ", vm-vu1-memreg-no" : "");
		// 159 in the app, "Banderas justas" ([Forja] VU1BanderasJustas; /data/ForjaSX2/vm-vu1-banderas-justas-no turns it off). Before the
		// game's first VU1 compile.
		const bool just_no = access("/data/ForjaSX2/vm-vu1-banderas-justas-no", F_OK) == 0;
		const bool mac_just = !just_no && s_profile.vu1_mac_just == 1;
		g_forja_vu1_mac_just.store(mac_just, std::memory_order_relaxed);
		if (mac_just || just_no || s_profile.vu1_mac_just_origin != ForjaGameProfile::Origin::Global)
			ProbeLog("VU1 just MAC flags (159 in the app): %s (%s)%s\n", mac_just ? "on" : "off",
				ProfileOriginName(s_profile.vu1_mac_just_origin), just_no ? ", vm-vu1-banderas-justas-no" : "");
		// 161 in the app, "Ciclos en una sola cuenta" ([Forja] VU1CuentaCiclos; /data/ForjaSX2/vm-vu1-cuenta-ciclos-no turns it off).
		const bool count_no = access("/data/ForjaSX2/vm-vu1-cuenta-ciclos-no", F_OK) == 0;
		const bool one_count = !count_no && s_profile.vu1_one_count == 1;
		g_forja_vu1_one_count.store(one_count, std::memory_order_relaxed);
		if (one_count || count_no || s_profile.vu1_one_count_origin != ForjaGameProfile::Origin::Global)
			ProbeLog("VU1 one cycle count (161 in the app): %s (%s)%s\n", one_count ? "on" : "off",
				ProfileOriginName(s_profile.vu1_one_count_origin), count_no ? ", vm-vu1-cuenta-ciclos-no" : "");
		// 162 in the app, "MAC justa en los saltos" ([Forja] VU1MacEnSaltos; /data/ForjaSX2/vm-vu1-mac-saltos-no turns it off).
		const bool macj_no = access("/data/ForjaSX2/vm-vu1-mac-saltos-no", F_OK) == 0;
		const bool mac_jump = !macj_no && s_profile.vu1_mac_jump == 1;
		g_forja_vu1_mac_jump.store(mac_jump, std::memory_order_relaxed);
		if (mac_jump || macj_no || s_profile.vu1_mac_jump_origin != ForjaGameProfile::Origin::Global)
			ProbeLog("VU1 just MAC at jumps (162 in the app): %s (%s)%s\n", mac_jump ? "on" : "off",
				ProfileOriginName(s_profile.vu1_mac_jump_origin), macj_no ? ", vm-vu1-mac-saltos-no" : "");
		// 163 in the app, "MAC al final" ([Forja] VU1MacAlFinal; /data/ForjaSX2/vm-vu1-mac-final-no turns it off). Before the first compile.
		const bool mace_no = access("/data/ForjaSX2/vm-vu1-mac-final-no", F_OK) == 0;
		const bool mac_end = !mace_no && s_profile.vu1_mac_end == 1;
		g_forja_vu1_mac_end.store(mac_end, std::memory_order_relaxed);
		if (mac_end || mace_no || s_profile.vu1_mac_end_origin != ForjaGameProfile::Origin::Global)
			ProbeLog("VU1 MAC at the end (163 in the app): %s (%s)%s\n", mac_end ? "on" : "off",
				ProfileOriginName(s_profile.vu1_mac_end_origin), mace_no ? ", vm-vu1-mac-final-no" : "");
		// 610-614 in the app (pcsx2/x86/microVU_Forja.inl): the VU1's programs in fewer instructions, the same results. On for every game;
		// each has its marker, read here, before the first compile.
		const bool addr_no = ForjaParejo::Marca("/data/ForjaSX2/vm-vu1-direcciones-no");
		const bool minmax_no = ForjaParejo::Marca("/data/ForjaSX2/vm-vu1-maxmin-no");
		const bool lanes_no = ForjaParejo::Marca("/data/ForjaSX2/vm-vu1-carriles-no");
		const bool blocks_no = ForjaParejo::Marca("/data/ForjaSX2/vm-vu1-bloques-cortos-no");
		const bool clip_no = ForjaParejo::Marca("/data/ForjaSX2/vm-vu1-clip-corto-no");
		g_forja_vu1_addr2.store(!addr_no, std::memory_order_relaxed);
		g_forja_vu1_minmax_int.store(!minmax_no, std::memory_order_relaxed);
		g_forja_vu1_lanes.store(!lanes_no, std::memory_order_relaxed);
		g_forja_vu1_block_end.store(!blocks_no, std::memory_order_relaxed);
		g_forja_vu1_clip.store(!clip_no, std::memory_order_relaxed);
		if (addr_no || minmax_no || lanes_no || blocks_no || clip_no)
			ProbeLog("VU1 shorter code (610-614 in the app): off:%s%s%s%s%s\n", addr_no ? " vm-vu1-direcciones-no" : "",
				minmax_no ? " vm-vu1-maxmin-no" : "", lanes_no ? " vm-vu1-carriles-no" : "", blocks_no ? " vm-vu1-bloques-cortos-no" : "",
				clip_no ? " vm-vu1-clip-corto-no" : "");
	}
	// Compilation 128: on unless the profile says 0 (measured on 2026-11-08: Bully's effect hitches 6 -> 1, Shadow's 14 -> 2).
	s_effects_ahead_game = s_profile.effects_ahead != 0; // compilation 127
	g_forja_effects_ahead.store(s_effects_ahead_game, std::memory_order_relaxed);
	if (s_effects_ahead_game || s_profile.effects_ahead_origin != ForjaGameProfile::Origin::Global)
		ProbeLog("Effects ready ahead (compilation 127): %s (%s)\n", s_effects_ahead_game ? "on" : "off",
			ProfileOriginName(s_profile.effects_ahead_origin));
	// Compilation 128: "CPU sin tirones". When the mode the EE blocks were made with is not the one wanted, the recompiler starts over
	// (at the game's start it does anyway; from the row, once).
	s_cpu_seamless_game = s_profile.cpu_seamless == 1;
	s_disc_no_wait_game = s_profile.disc_no_wait == 1; // compilation 130
	g_forja_disc_no_wait.store(s_disc_no_wait_game, std::memory_order_relaxed);
	if (s_disc_no_wait_game || s_profile.disc_no_wait_origin != ForjaGameProfile::Origin::Global)
		ProbeLog("Disc without waits (compilation 130): %s (%s)\n", s_disc_no_wait_game ? "on" : "off",
			ProfileOriginName(s_profile.disc_no_wait_origin));
#if defined(PCSX2_PS4_VM_BOOT_JIT)
	g_forja_cpu_seamless.store(s_cpu_seamless_game, std::memory_order_relaxed);
	if (s_cpu_seamless_game != g_forja_cpu_seamless_active && VMManager::GetDiscCRC() != 0)
	{
		Cpu->Reset();
		ProbeLog("CPU seamless (compilation 128): %s (%s); EE recompiler reset for the new mode\n", s_cpu_seamless_game ? "on" : "off",
			ProfileOriginName(s_profile.cpu_seamless_origin));
	}
#endif
	if (s_iop_sleep_game || s_skip_auto_fine || s_cpu_auto_up || s_profile.iop_sleep_origin != ForjaGameProfile::Origin::Global ||
		s_profile.skip_auto_fine_origin != ForjaGameProfile::Origin::Global || s_profile.cpu_auto_up_origin != ForjaGameProfile::Origin::Global)
		ProbeLog("Compilation 122 rows: IOP asleep in the game %s (%s), cycle skip auto fine %s (%s), CPU auto back up %s (%s)\n",
			s_iop_sleep_game ? "on" : "off", ProfileOriginName(s_profile.iop_sleep_origin), s_skip_auto_fine ? "on" : "off",
			ProfileOriginName(s_profile.skip_auto_fine_origin), s_cpu_auto_up ? "on" : "off", ProfileOriginName(s_profile.cpu_auto_up_origin));
	// Compilation 131 (Joseph, 2026-11-13: "siempre en sí, de fábrica ... y que no esté al ojo público"): the ten improvements read above
	// are on for every game unless its factory profile, "Modo seguro" or the lab's file (/data/ForjaSX2/pruebas.ini) says otherwise
	// (ForjaGameProfile::Load gives each as 0 or 1), and their rows show only when that file asks for them.
	s_safe_mode = s_profile.safe_mode;
	PS4GameMenu::g_lab_rows_shown.store(s_profile.lab_rows, std::memory_order_relaxed);
	// Compilation 132: the three new rows; compilation 134, on unless the game's profile says 0 (and never for a PS1 game).
	{
		const bool code_ahead = s_profile.code_ahead == 1 && !s_ps1_game;
		const bool turned_on = code_ahead && !s_code_ahead_game;
		s_code_ahead_game = code_ahead;
		s_vu_jumps_game = s_profile.vu_jumps == 1 && !s_ps1_game;
		s_frame_push = s_profile.frame_push == 1 && !s_ps1_game;
		s_fg_margin = s_profile.fg_margin == 1; // compilation 136
		g_forja_fg_margin.store(s_fg_margin, std::memory_order_relaxed);
#if defined(PCSX2_PS4_VM_BOOT_JIT)
		g_forja_code_ahead.store(code_ahead, std::memory_order_relaxed);
		g_forja_vu_jump_inline.store(s_vu_jumps_game, std::memory_order_relaxed);
		if (turned_on && !new_game && VMManager::GetDiscCRC() != 0)
			ForjaCodeAheadStart(s_profile.serial, s_profile.crc, true); // from its row, the game already going: the list is read now
#endif
		if (code_ahead || s_vu_jumps_game || s_frame_push)
			ProbeLog("Compilation 132 rows: code ahead %s (%s), VU1 inline jumps %s (%s), frame push %s (%s)\n", code_ahead ? "on" : "off",
				ProfileOriginName(s_profile.code_ahead_origin), s_vu_jumps_game ? "on" : "off", ProfileOriginName(s_profile.vu_jumps_origin),
				s_frame_push ? "on" : "off", ProfileOriginName(s_profile.frame_push_origin));
	}
	if (s_safe_mode != 0 || s_profile.has_lab)
		ProbeLog("Safe mode (compilation 131): %d (%s); lab file pruebas.ini: %s, hidden rows %s, guardian %s\n", s_safe_mode,
			ProfileOriginName(s_profile.safe_mode_origin), s_profile.has_lab ? "read" : "none", s_profile.lab_rows ? "shown" : "hidden",
			s_profile.guard ? "on" : "off");
#if defined(PCSX2_PS4_VM_BOOT_JIT)
	// "Revisión rápida del código" changed under the running game ("Modo seguro", its row, or the profile of the game that really
	// runs): the recompiler starts over in the new mode. Until the 130 only its row did this.
	{
		const bool skip = s_fast_code_marker || s_fast_code_game;
		if (skip != g_ps4_skip_smc_checks && VMManager::GetDiscCRC() != 0)
		{
			g_ps4_skip_smc_checks = skip;
			g_ps4_bytecopy_fusion = skip && !ForjaParejo::Marca("/data/ForjaSX2/vm-no-bytecopy-fusion");
			Cpu->Reset();
			ProbeLog("EE JIT manual SMC validation: %s (%s; recompiler reset)\n", skip ? "relaxed" : "exact",
				ProfileOriginName(s_profile.fast_code_origin));
		}
	}
#endif
	if (s_cores_by_itself.load(std::memory_order_relaxed) && ForjaGsDos::g_key.load(std::memory_order_relaxed) == 5 &&
		ForjaGsDos::g_want.load(std::memory_order_relaxed) == 2 && access("/data/ForjaSX2/vm-nucleos-dos-hilos-no", F_OK) != 0)
		ForjaCoresForTwoGs(); // 1.15
	else
		PS4ThreadAffinity::SetGamePlan(s_profile.cores.c_str());
	ApplyVu1SkipList(s_profile.vu1_skip); // compilation 44: the VU1 filter
	ApplyGsFilterList(s_profile.gs_filter); // compilation 51: the GS filter
	// 512 in the app: a factory profile's rule takes something from the picture for speed. Dragon Ball's (the shading of the clothes, since the
	// 63, when its fights went at 45 %) has given nothing on a PS4 Pro since the 333: 30 frames at 100 % without it. A slower PS4 keeps it.
	const bool rules_for_slow = s_profile.rules_on_origin == ForjaGameProfile::Origin::Factory && s_console_fast_cpu && !s_profile.rules_on.empty();
	if (rules_for_slow)
		ProbeLog("Fingerprint rules (512): the profile's \"%s\" is not needed on this console: the whole picture\n", s_profile.rules_on.c_str());
	ApplyRulesOn(rules_for_slow ? std::string() : s_profile.rules_on); // compilation 55: the fingerprint rules the player turned on
	ProbeLog("Game profile: %s %08X factory=%d player=%d video_mode=%d (%s) video_ee_rate=%d (%s) frame_gen=%d (%s) "
			 "cores=\"%s\" (%s) cpu_auto=%d (%s)\n",
		s_profile.serial.empty() ? "(no serial)" : s_profile.serial.c_str(), s_profile.crc, s_profile.has_factory ? 1 : 0,
		s_profile.has_player ? 1 : 0, s_video_mode_enabled ? 1 : 0, ProfileOriginName(s_profile.video_mode_origin), s_video_ee_rate,
		ProfileOriginName(s_profile.video_ee_rate_origin), !g_orbis_fg_wanted ? 0 : s_fg_cap ? 3 : g_orbis_fg_fluid ? 2 : 1,
		ProfileOriginName(s_profile.frame_gen_origin),
		s_profile.cores.c_str(), ProfileOriginName(s_profile.cores_origin), s_cpu_auto_floor, ProfileOriginName(s_profile.cpu_auto_origin));
	LogGameSettings("profile");
}

// The EE is the thread that calls this; the GS moves on its own thread (or pins itself with the plan when it starts). The VU1
// and the audio thread move from their loops.
static void RepinWorkersForProfile()
{
	PS4ThreadAffinity::RepinIfPlanChanged("EE", 2);
	if (MTGS::IsOpen())
		MTGS::RunOnGSThread([]() { PS4ThreadAffinity::RepinIfPlanChanged("GS", 4); });
}

// Forja SX2: the L3+R3 menu's per-game rows save into the player's profile of the running game (PCSX2's own
// gamesettings/<serial>_<crc>.ini). With reload_pcsx2 the game layer is reloaded so PCSX2's keys take effect at once:
// ReloadGameSettings rebuilds EmuConfig from the settings layers, which drops the video mode's movie rate (it re-arms if a
// movie is still on), so the resolution and aspect shown in the menu are put back afterwards.
template <typename Edit>
static void SavePlayerProfile(const char* what, Edit&& edit, bool reload_pcsx2)
{
	const std::string serial = VMManager::GetDiscSerial();
	const u32 crc = VMManager::GetDiscCRC();
	if (crc == 0)
	{
		ProbeLog("%s: no disc CRC yet, not saved\n", what);
		return;
	}
	const bool saved = ForjaGameProfile::EditPlayer(serial, crc, std::forward<Edit>(edit));
	bool reloaded = false;
	if (reload_pcsx2)
	{
		reloaded = VMManager::ReloadGameSettings();
		EmuConfig.GS.UpscaleMultiplier = static_cast<float>(s_game_upscale);
		EmuConfig.GS.AspectRatio = static_cast<AspectRatioType>(std::clamp(s_game_aspect, 0u, 4u));
		EmuConfig.CurrentAspectRatio = EmuConfig.GS.AspectRatio;
		MTGS::ApplySettings();
		MTGS::WaitGS(false, false, false);
		s_video_active = false;
		ForjaEndMovieSettings(); // compilation 67
		s_cpu_auto_steps = 0;
		s_game_ee_rate = EmuConfig.Speedhacks.EECycleRate;
	}
	ApplyGameProfile(ForjaGameProfile::Load(serial, crc));
	ProbeLog("%s: saved=%d reloaded=%d file=%s\n", what, saved ? 1 : 0, reloaded ? 1 : 0,
		ForjaGameProfile::PlayerPath(serial, crc).c_str());
}

// Forja SX2: the pause menu's "PS2 CPU speed" row (EECycleRate, a PCSX2 key: the recompilers need the reload).
// 219 in the app: up to 130 % (Joseph, 2026-11-27: lowered Shadow's 130 to 100 and could not go back). 628: up to 300 (ForjaCpuPs2.h).
static void ApplyGameEEStep(int step)
{
	step = ForjaCpuPs2::Limitar(step, HighCpuAllowed());
	SavePlayerProfile("EE cycle rate", [step](INISettingsInterface& ini) {
		ini.SetIntValue("EmuCore/Speedhacks", "EECycleRate", ForjaCpuPs2::CycleRate(step));
		if (const int fixed = ForjaCpuPs2::Fijo(step); fixed != 0)
			ini.SetIntValue("Forja", "EEPorciento", fixed);
		else
			ini.DeleteValue("Forja", "EEPorciento");
	}, true);
	ProbeLog("EE cycle rate: requested=%d (%d %%) active=%d (%d %%)\n", step, ForjaCpuPs2::Porciento(step), s_game_ee_rate, EERatePercent(s_game_ee_rate));
}

// Forja SX2: after the player's profile changed under the running game (Restablecer, Ajustes recomendados): PCSX2's layers
// and Forja's profile are read again, and the menu's values with them.
static void ReloadResetGameProfile(const std::string& serial, u32 crc, bool reset)
{
	const bool reloaded = VMManager::ReloadGameSettings();
	MTGS::ApplySettings();
	MTGS::WaitGS(false, false, false);
	ReadGameResolution();
	s_video_active = false;
	ForjaEndMovieSettings(); // compilation 67
	s_cpu_auto_steps = 0;
	s_res_gave_from = s_res_for_rate = s_res_rate_kept = 0; // 481 in the app
	s_res_by_hand = s_res_up_by_hand = false;
	s_game_ee_rate = EmuConfig.Speedhacks.EECycleRate;
	ApplyGameProfile(ForjaGameProfile::Load(serial, crc));
	RepinWorkersForProfile();
	ProbeLog("Game profile: reset=%d reloaded=%d upscale=%ux aspect=%u ee_rate=%d\n", reset ? 1 : 0, reloaded ? 1 : 0,
		s_game_upscale, s_game_aspect, s_game_ee_rate);
}

// 730 in the app: what goes along when a game's settings are changed for others ("Ajustes recomendados", "Restablecer", Cuadrado): the player's taste
// (the picture's two since the compilation 61; the buttons and the brightness, 589; 627, 695 and 723), and what the guardian turned off for this game
// on this console. In one place: each of the three had its own list, and what wasn't in it was lost.
struct PlayerKept
{
	struct Key
	{
		const char* section;
		const char* name;
		bool picture;
	};
	static constexpr Key KEYS[] = {{"EmuCore/GS", "upscale_multiplier", true}, {"EmuCore/GS", "AspectRatio", true}, {"Forja", "Botones", false},
		{"Forja", "Brillo", false}, {"Forja", "CrucetaPalanca", false}, {"Forja", "Vibracion", false}, {"Forja", "Crono", false},
		{"Forja", "CronoBotones", false}, {"Forja", "CronoLugar", false}};
	std::string taste[std::size(KEYS)], guard;
	int guard_build = 0, guard_safe = 0;
	bool frames_off = false; // the app turned the frame generation off for this game: it stopped the graphics

	void Read(const std::string& path)
	{
		INISettingsInterface ini(path);
		if (!ini.Load())
			return;
		for (size_t i = 0; i < std::size(KEYS); i++)
			ini.GetStringValue(KEYS[i].section, KEYS[i].name, &taste[i]);
		ini.GetStringValue("Forja", "GuardianApagadas", &guard);
		ini.GetIntValue("Forja", "GuardianVersion", &guard_build);
		ini.GetIntValue("Forja", "ModoSeguroGuardian", &guard_safe);
		int frames = -1;
		frames_off = ini.ContainsValue("Forja", "FrameGenApp") && ini.GetIntValue("Forja", "FrameGen", &frames) && frames == 0;
	}
	bool Any() const
	{
		return !guard.empty() || guard_safe != 0 || frames_off || std::any_of(std::begin(taste), std::end(taste), [](const std::string& t) { return !t.empty(); });
	}
	void Put(INISettingsInterface& ini, bool picture) const
	{
		for (size_t i = 0; i < std::size(KEYS); i++)
			if (!taste[i].empty() && (picture || !KEYS[i].picture))
				ini.SetStringValue(KEYS[i].section, KEYS[i].name, taste[i].c_str());
		if (frames_off && (ini.ContainsValue("Forja", "FrameGenApp") || !ini.ContainsValue("Forja", "FrameGen"))) // not over one that the player chose
		{
			ini.SetIntValue("Forja", "FrameGen", 0);
			ini.SetIntValue("Forja", "FrameGenApp", 1);
		}
		// A Modo seguro that the player chose does what the guardian's list would, and with the list next to it ForjaGameProfile::Load takes it for
		// one of the guardian's from before the 512, and turns it off.
		int safe = 0;
		if (ini.GetIntValue("Forja", "ModoSeguro", &safe) && safe >= 1 && !ini.ContainsValue("Forja", "ModoSeguroGuardian") &&
			!ini.ContainsValue("Forja", "GuardianApagadas"))
			return;
		if (!guard.empty())
		{
			std::string list = guard, old;
			int old_build = 0;
			if (ini.GetStringValue("Forja", "GuardianApagadas", &old) && ini.GetIntValue("Forja", "GuardianVersion", &old_build) && old_build == guard_build)
			{
				for (size_t at = 0; at < old.size();)
				{
					const size_t end = std::min(old.find(',', at), old.size());
					const std::string name(ForjaGameProfile::Trim(std::string_view(old).substr(at, end - at)));
					if (!name.empty() && !ForjaGameProfile::GuardListHas(list, name.c_str()))
						list += "," + name;
					at = end + 1;
				}
			}
			ini.SetStringValue("Forja", "GuardianApagadas", list.c_str());
			ini.SetIntValue("Forja", "GuardianVersion", guard_build);
		}
		if (guard_safe != 0)
		{
			ini.SetIntValue("Forja", "ModoSeguro", 1);
			ini.SetIntValue("Forja", "ModoSeguroGuardian", guard_safe);
		}
	}
};

// Compilation 61: true when the player's file sets something besides what PlayerKept takes along and what the app itself writes there.
static bool PlayerFileHasOwnSettings(const std::string& path)
{
	std::FILE* file = path.empty() ? nullptr : std::fopen(path.c_str(), "r");
	if (!file)
		return false;
	char line[512];
	bool own = false, safe = false, safe_of_the_guardian = false, frames = false, frames_of_the_app = false;
	while (!own && std::fgets(line, sizeof(line), file))
	{
		const std::string_view text = ForjaGameProfile::Trim(line);
		if (text.empty() || text.front() == ';' || text.front() == '#' || text.front() == '[')
			continue;
		const std::string_view key = ForjaGameProfile::Trim(text.substr(0, text.find('=')));
		own = key != "GuardianApagadas" && key != "GuardianVersion" && key != "SaltoAprendido" && key != "ModoSeguro" && key != "ModoSeguroGuardian" &&
			  key != "FrameGen" && key != "FrameGenApp" &&
			  std::none_of(std::begin(PlayerKept::KEYS), std::end(PlayerKept::KEYS), [key](const PlayerKept::Key& k) { return key == k.name; });
		safe = safe || key == "ModoSeguro";
		safe_of_the_guardian = safe_of_the_guardian || key == "ModoSeguroGuardian";
		frames = frames || key == "FrameGen"; // the app's after the graphics stopped with it on, unless the player chose it
		frames_of_the_app = frames_of_the_app || key == "FrameGenApp";
	}
	std::fclose(file);
	return own || (safe && !safe_of_the_guardian) || (frames && !frames_of_the_app);
}

// Forja SX2: "Restablecer este juego". The player's profile becomes a .bak; the factory profile and the global settings stay.
static void ResetGameProfile()
{
	const std::string serial = VMManager::GetDiscSerial();
	const u32 crc = VMManager::GetDiscCRC();
	const std::string path = ForjaGameProfile::PlayerPath(serial, crc), copy = path + ".bak";
	bool reset = false, done = false;
	// 730: with only the player's taste in the file, the copy with the player's own settings isn't given up for it: it takes the taste in, without
	// the picture's two (they had their own there). If it can't be saved (the disk full) it stays as it was.
	if (!path.empty() && !ForjaGameProfile::LabWithoutPlayer() && FileSystem::FileExists(path.c_str()) && PlayerFileHasOwnSettings(copy) &&
		!PlayerFileHasOwnSettings(path))
	{
		PlayerKept kept;
		kept.Read(path);
		INISettingsInterface ini(copy);
		if (ini.Load())
		{
			kept.Put(ini, false);
			ini.Save();
			reset = std::remove(path.c_str()) == 0;
			done = true;
		}
	}
	if (!done)
		reset = ForjaGameProfile::ResetPlayer(serial, crc);
	ReloadResetGameProfile(serial, crc, reset);
}

// 730 in the app: what the player had before "Ajustes recomendados" or "Restablecer", with Cuadrado on the first one's row (the game went worse, and the
// copy could only be brought back by FTP). The ones in use now become the copy: it goes both ways.
static bool PlayerCopyBack()
{
	const std::string serial = VMManager::GetDiscSerial();
	const u32 crc = VMManager::GetDiscCRC();
	const std::string path = ForjaGameProfile::PlayerPath(serial, crc), copy = path + ".bak", hold = path + ".tmp";
	if (path.empty() || ForjaGameProfile::LabWithoutPlayer() || !FileSystem::FileExists(copy.c_str()) || !TimerGivesWay())
		return false;
	PlayerKept kept;
	kept.Read(path);
	// A swap that was cut in the middle (the console switched off) left the file that was in use in .tmp; the app may have written a new one since.
	if (!FileSystem::FileExists(path.c_str()) || (PlayerFileHasOwnSettings(hold) && !PlayerFileHasOwnSettings(path)))
	{
		if (FileSystem::FileExists(hold.c_str()))
		{
			std::remove(path.c_str());
			std::rename(hold.c_str(), path.c_str());
		}
	}
	else
		std::remove(hold.c_str());
	const bool had = FileSystem::FileExists(path.c_str());
	bool good = !had || std::rename(path.c_str(), hold.c_str()) == 0;
	if (good && std::rename(copy.c_str(), path.c_str()) != 0)
	{
		good = false;
		if (had)
			std::rename(hold.c_str(), path.c_str());
	}
	else if (good && had)
		std::rename(hold.c_str(), copy.c_str());
	else if (std::FILE* empty = good ? std::fopen(copy.c_str(), "w") : nullptr) // nothing was in use: pressed again, the recommended ones
		std::fclose(empty);
	ProbeLog("Recommended settings: the player's own of before %s for %s\n", good ? "are back" : "could NOT be brought back", serial.c_str());
	if (good)
	{
		const bool lab_rows = s_profile.lab_rows;
		ForjaGameProfile::EditPlayer(serial, crc, [&kept, lab_rows](INISettingsInterface& ini) {
			kept.Put(ini, false); // not the picture's two: a resolution tried in between may be why the player goes back
			// A copy of before the 1.10: ForjaApplyNoTocar405 cleaned the files, not their copies, and these have no row to turn them off any more.
			if (!lab_rows)
			{
				for (const char* key : {"VU1Quitar", "GSQuitar", "GSDibujoRepetido", "FGConMargen"})
					ini.DeleteValue("Forja", key);
				ini.DeleteValue("EmuCore/GS", "hw_mipmap");
				ini.DeleteValue("EmuCore/GS", "accurate_blending_unit");
			}
		});
		ReloadResetGameProfile(serial, crc, true);
	}
	return good;
}

// Compilation 61: "Ajustes recomendados" used at once, with the VM paused (the L3+R3 menu). As Restablecer, but what PlayerKept says stays
// (resolution and aspect: the profiles leave them to the console, up to 4x).
// False when the game has no recommended settings: then the player's own stay as they are.
static bool ApplyRecommendedProfile()
{
	const std::string serial = VMManager::GetDiscSerial();
	const u32 crc = VMManager::GetDiscCRC();
	if (serial.empty() || crc == 0 || !FileSystem::FileExists(ForjaGameProfile::FactoryPath(serial).c_str()))
	{
		ProbeLog("Recommended settings: none for %s, the player's stay\n", serial.empty() ? "(no serial)" : serial.c_str());
		return false;
	}
	const std::string path = ForjaGameProfile::PlayerPath(serial, crc);
	PlayerKept kept;
	kept.Read(path);
	// Pressed a second time the file holds only what was kept: it does not go over the .bak with the player's own settings.
	const bool reset = PlayerFileHasOwnSettings(path) && ForjaGameProfile::ResetPlayer(serial, crc);
	if (kept.Any() && !ForjaGameProfile::EditPlayer(serial, crc, [&kept](INISettingsInterface& ini) { kept.Put(ini, true); }) && reset)
	{
		// The disk full: without what was kept, the game would lose its buttons and get back what the app had turned off for it. As it was.
		const bool back = std::rename((path + ".bak").c_str(), path.c_str()) == 0;
		ProbeLog("Recommended settings: what stays could not be saved for %s (the disk full?): %s\n", serial.c_str(), back ? "nothing changed" : "the player's are in the .bak");
		if (back)
			return false;
	}
	ProbeLog("Recommended settings: %s from %s; the player's file %s (kept: upscale '%s', aspect '%s', buttons '%s', brightness '%s')\n", serial.c_str(),
		ForjaGameProfile::FactoryPath(serial).c_str(), reset ? "is now its .bak" : "had nothing of the player's own", kept.taste[0].c_str(),
		kept.taste[1].c_str(), kept.taste[2].c_str(), kept.taste[3].c_str());
	ReloadResetGameProfile(serial, crc, reset);
	return true;
}

// Forja SX2: automatic video mode. Measured on a PS4 Pro with Mega Man X Command Mission: during a movie
// the EE thread was the limit (game code polling the IPU ~130k times a second, plus IOP/SPU2, DMA and IPU
// work), and the intro ran at 55 % speed with EECycleRate 0, 66-72 % with -1 and ~83 % with -3, while
// gameplay ran fine at any of them. So while the game decodes pictures at a movie's pace the EE runs at
// 50 %, and the game's own rate comes back when the movie ends. The rate is baked into recompiled EE
// blocks, so each switch resets the EE recompiler (recResetEE defers that to a safe point).

// Forja SX2: the EE rate for movies can be set per game, in its profile ([Forja] VideoEECycleRate = -2; s_video_ee_rate). Tales
// of the Abyss at -3 (50 %) dropped about a sixth of its movie's pictures and left ~5 short silences a second in the music, as
// its player could not feed the sound in time; at -2 (60 %) it showed as many pictures a second and the silences were gone
// (PS4 Pro, 2026-10-15). God of War II and Mega Man X Command Mission play their movies cleanly at -3, the default.
static void ForjaVideoRate(int rate)
{
	const int before = EmuConfig.Speedhacks.EECycleRate;
	rate = std::clamp(rate, -6, 3);
	if (before == rate)
		return;
	EmuConfig.Speedhacks.EECycleRate = static_cast<decltype(EmuConfig.Speedhacks.EECycleRate)>(rate);
	ForjaEERateChanged(before);
	s_movie_count.changes++;
}

static void GentleVideoWindow(double elapsed)
{
	s_video_probe_since = elapsed;
	s_video_probe_samples = s_video_probe_busy_samples = 0;
	s_video_probe_speed_sum = s_video_probe_fps_sum = 0.0;
}

// The rate a movie starts at: the game's own between 75 and 100 %, 60 % on a PS4 without Boost Mode, or what the game's movies already needed.
static int GentleVideoStart()
{
	const int first = s_console_fast_cpu ? std::clamp(s_video_saved_rate, -1, 0) : -2;
	s_video_gentle_rate = s_video_gentle_learnt == VIDEO_GENTLE_UNSET ? first : s_video_gentle_learnt;
	s_video_gentle_floor = -4;
	s_video_gentle_ceiling = 0;
	s_video_gentle_try = 0;
	s_video_gentle_slow = 0;
	s_video_resting = false;
	return s_video_gentle_rate;
}

// 560: every 0.5 s of a movie, instead of the old Auto's windows.
static void GentleVideoStep(double elapsed, bool decoding)
{
	// The game has its own CPU back 1 s after the last picture; the rest of the movie's settings wait (4 s, or 12 where movies come and go). Not
	// where the change is a reset of the recompiler: without "CPU sin tirones", or over 130 %.
	const bool rest = g_forja_cpu_seamless_active && s_video_saved_rate <= 1 && elapsed - s_video_last_busy >= 1.0;
	if (rest != s_video_resting)
	{
		s_video_resting = rest;
		ForjaVideoRate(rest ? s_video_saved_rate : s_video_gentle_rate);
		GentleVideoWindow(elapsed);
		return;
	}
	if (!rest)
		ForjaVideoRate(s_video_gentle_rate); // nothing to do but when it was turned on from the menu
	if (rest || elapsed - s_video_probe_since < 1.0)
		return;
	s_video_probe_speed_sum += PerformanceMetrics::GetSpeed();
	s_video_probe_fps_sum += PerformanceMetrics::GetInternalFPS();
	s_video_probe_samples++;
	s_video_probe_busy_samples += decoding ? 1 : 0;
	if (elapsed - s_video_probe_since < 2.4)
		return;
	const double speed = s_video_probe_speed_sum / s_video_probe_samples;
	const double fps = s_video_probe_fps_sum / s_video_probe_samples;
	const bool enough = s_video_probe_busy_samples == s_video_probe_samples; // a gap between two movies says nothing of either
	GentleVideoWindow(elapsed);
	if (!enough)
		return;
	const double hz = GetVerticalFrequency();
	const double full = (hz > 40.0 && hz < 70.0 ? hz : 59.94) / 2.0;
	const double pictures = speed > 1.0 ? fps * 100.0 / speed : fps; // in the PS2's seconds
	const bool short_of_pictures = pictures < full * VIDEO_SHORT_OF_PICTURES;
	const int rate = s_video_gentle_rate;
	int next = rate;
	const char* what = nullptr;
	if (s_video_gentle_try < 0)
	{
		const bool lost = pictures < s_video_gentle_pictures_before * 0.95 && short_of_pictures && s_video_gentle_speed_before >= VIDEO_SPEED_FLOOR;
		if (lost || (speed < s_video_gentle_speed_before + 3.0 && speed < 97.0))
		{
			next = s_video_gentle_floor = s_video_gentle_before;
			what = lost ? "the step down lost pictures, back" : "the step down gave no speed, back";
		}
		s_video_gentle_try = 0;
		s_video_gentle_slow = 0;
	}
	else if (s_video_gentle_try > 0)
	{
		if (pictures < s_video_gentle_pictures_before * 1.04 || speed < 90.0)
		{
			next = s_video_gentle_ceiling = s_video_gentle_before;
			what = "the step up gave no more pictures, back";
		}
		s_video_gentle_try = 0;
	}
	else
	{
		s_video_gentle_slow = speed < 95.0 ? s_video_gentle_slow + 1 : 0;
		// Two windows in a row: its first seconds are slow by themselves (code and effects made then).
		if (s_video_gentle_slow >= 2 && rate > s_video_gentle_floor)
		{
			next = std::max(s_video_gentle_floor, rate - (speed < 70.0 ? 2 : 1));
			s_video_gentle_try = -1;
			what = "slow, a step down";
		}
		else if (speed >= 98.0 && short_of_pictures && rate < s_video_gentle_ceiling)
		{
			next = rate + 1;
			s_video_gentle_try = 1;
			what = "short of pictures at full speed, a step up";
		}
		else if (elapsed - s_video_since >= 8.0)
			s_video_gentle_learnt = rate; // what it holds past its first seconds
		s_video_gentle_before = rate;
		s_video_gentle_speed_before = speed;
		s_video_gentle_pictures_before = pictures;
	}
	if (next == rate)
		return;
	s_video_gentle_rate = next;
	ProbeLog("Gentle video mode (560): speed %.0f %%, %.1f pictures a PS2 second (of %.0f) at %d: %s -> %d\n", speed, pictures, full, rate, what, next);
	ForjaVideoRate(next);
}

static void UpdateVideoMode(double elapsed)
{
	if (!s_video_mode_enabled)
	{
		// Turned off for this game from the L3+R3 menu while a movie played: the game's own rate comes back now.
		if (s_video_active)
		{
			s_video_active = false;
			s_video_busy_checks = 0;
			if (EmuConfig.Speedhacks.EECycleRate != s_video_saved_rate)
			{
				const int rate_before = EmuConfig.Speedhacks.EECycleRate;
				EmuConfig.Speedhacks.EECycleRate = static_cast<decltype(EmuConfig.Speedhacks.EECycleRate)>(s_video_saved_rate);
				ForjaEERateChanged(rate_before); // compilation 128 (was Cpu->Reset())
			}
			ProbeLog("Video mode: turned off for this game, EE rate back to %d\n", s_video_saved_rate);
			ForjaVideoMeter(false); // compilation 65
			ForjaMovieSettings(false); // compilation 65
		}
		return;
	}
	if (elapsed - s_video_last_check < 0.5)
		return;
	const double interval = elapsed - s_video_last_check;
	s_video_last_check = elapsed;
	const u64 decodes = g_forja_ipu_decodes;
	const double per_second = static_cast<double>(decodes - s_video_last_decodes) / interval;
	s_video_last_decodes = decodes;
	if (per_second >= VIDEO_DECODES_PER_SECOND)
	{
		s_video_last_busy = elapsed;
		++s_video_busy_checks;
	}
	else
	{
		s_video_busy_checks = 0;
	}

	if (s_video_active) // 560: the movie's count
	{
		g_forja_movie_smooth.store(s_video_smooth && elapsed - s_video_last_busy < 1.0, std::memory_order_relaxed); // 562: with its pictures only
		if (per_second >= VIDEO_DECODES_PER_SECOND)
		{
			const double speed = PerformanceMetrics::GetSpeed();
			s_movie_count.speed_sum += speed;
			s_movie_count.speed_min = std::min(s_movie_count.speed_min, speed);
			s_movie_count.samples++;
			if (elapsed - s_movie_count.last_line >= 10.0)
			{
				s_movie_count.last_line = elapsed;
				ForjaMovieCountLine(elapsed, "so far");
			}
		}
		if (s_video_gentle)
			GentleVideoStep(elapsed, per_second >= VIDEO_DECODES_PER_SECOND);
	}

	// Compilation 51: the auto mode's measuring, while a movie plays. Compilation 65: guided by the speed, the steady sign of
	// whether the movie plays in real time; its pictures a second change with each scene (Crash Nitro Kart's intro: 29 at
	// 100 % in a light scene, 21 in a heavy one), so comparing them across windows chased the scenes. Each window (3 s, after
	// 1.5 s to settle a change): under 92 % the rate goes a step down (two under 80 %) and that rate becomes the game's
	// ceiling; at 98 % or more it tries a step up, once a movie and never to the ceiling, and keeps it only at 95 % or more.
	// Tales of the Abyss (2026-10-20): 98-104 % at 36 %, 89-93 % at 50 %, 77-85 % at 60 %, 81 % at 100 %.
	// Compilation 66: real time alone was not enough. At 36 % Tales's movies played at 100 % with 19-22 pictures a second of
	// their 30, and the player heard its sound fail with them ("se va el audio, se va el video"): its player, short of EE
	// cycles, drops pictures and leaves silences (as at 50 % on 2026-10-15); God of War II's at 25 of their 25 were fine. Now
	// the pictures count too, in the PS2's seconds (over the speed): a movie short of them (under 92 % of one every two
	// vsyncs) at 96 % speed or more tries a step up, once a movie and never to the ceiling, and keeps it down to 90 %; the
	// floor is 90 % (it was 92) whatever the pictures, and the step up that falls under it goes back one step. A movie with
	// all its pictures never tries more, so God of War II stays where it is without a trial and its stop.
	if (s_video_active && s_video_auto && !s_video_gentle && elapsed - s_video_probe_since >= VIDEO_PROBE_SETTLE)
	{
		s_video_probe_fps_sum += PerformanceMetrics::GetInternalFPS();
		s_video_probe_speed_sum += PerformanceMetrics::GetSpeed();
		s_video_probe_samples++;
		if (per_second >= VIDEO_DECODES_PER_SECOND)
			s_video_probe_busy_samples++;
		if (elapsed - s_video_probe_since >= VIDEO_PROBE_SETTLE + VIDEO_PROBE_WINDOW &&
			s_video_probe_busy_samples * 2 < s_video_probe_samples)
		{
			ProbeLog("Video mode: auto window with %u of %u samples decoding a movie: no decision" "\n", s_video_probe_busy_samples,
				s_video_probe_samples);
			s_video_probe_since = elapsed;
			s_video_probe_fps_sum = 0.0;
			s_video_probe_speed_sum = 0.0;
			s_video_probe_samples = 0;
			s_video_probe_busy_samples = 0;
		}
		else if (elapsed - s_video_probe_since >= VIDEO_PROBE_SETTLE + VIDEO_PROBE_WINDOW)
		{
			const int rate = EmuConfig.Speedhacks.EECycleRate;
			const double fps = s_video_probe_fps_sum / s_video_probe_samples;
			const double speed = s_video_probe_speed_sum / s_video_probe_samples;
			// Compilation 66: the movie's pictures in the PS2's seconds, against one every two of its vsyncs.
			const double hz = GetVerticalFrequency();
			const double full = (hz > 40.0 && hz < 70.0 ? hz : 59.94) / 2.0;
			const double pictures = speed > 1.0 ? fps * 100.0 / speed : fps;
			const bool short_of_pictures = pictures < full * VIDEO_SHORT_OF_PICTURES;
			const char* what = short_of_pictures ? "holds, short of pictures" : "holds";
			int next = rate;
			// Compilation 68: pictures first (and the sound with them), within the speed floor. A step up stays if the movie
			// still runs at 78 % or more and got more pictures from it (4 % or more); one that gave none goes back, for good in
			// this game: the movie had them all (one of 24 or 15 a second) or the EE was not what held it. Out of a step up, a
			// rate goes down only after two windows in a row under the floor, so one heavy scene does not undo it.
			const bool probing_up = s_video_probe == VideoProbe::Up;
			VideoProbe probe = VideoProbe::Measure;
			s_video_slow_windows = speed < VIDEO_SPEED_FLOOR ? s_video_slow_windows + 1 : 0;
			if (s_video_probe == VideoProbe::Down) // compilation 76
			{
				if (short_of_pictures || speed < s_video_probe_speed_before + VIDEO_DOWN_GAIN)
				{
					next = rate + 1;
					s_video_auto_floor = std::max(s_video_auto_floor, rate + 1);
					what = short_of_pictures ? "the step down lost pictures, back" : "the step down gave no speed, back";
				}
				else
					what = "the step down kept: all its pictures, and faster";
			}
			else if (speed < VIDEO_SPEED_FLOOR && rate > VIDEO_AUTO_LOWEST && (probing_up || s_video_slow_windows >= 2))
			{
				next = probing_up ? rate - 1 : std::max(rate - (speed < 70.0 ? 2 : 1), VIDEO_AUTO_LOWEST);
				s_video_auto_ceiling = std::min(s_video_auto_ceiling, rate - 1);
				s_video_slow_windows = 0;
				what = probing_up ? "the step up was too slow, back" : "slowed down, lower";
			}
			else if (probing_up && pictures < s_video_probe_pictures_before * 1.04)
			{
				next = rate - 1;
				s_video_auto_ceiling = std::min(s_video_auto_ceiling, rate - 1);
				what = "the step up gave no more pictures, back";
			}
			else if (short_of_pictures && speed >= VIDEO_SPEED_FLOOR && rate < std::min(s_video_auto_ceiling, VIDEO_AUTO_HIGHEST))
			{
				next = rate + 1;
				s_video_probe_pictures_before = pictures;
				probe = VideoProbe::Up;
				what = "short of pictures (and of sound), a step up";
			}
			else if (!probing_up && pictures >= full * VIDEO_SPARE_PICTURES && speed < VIDEO_SPARE_SLOW &&
					 rate > std::max(s_video_auto_floor, VIDEO_AUTO_LOWEST)) // compilation 76
			{
				next = rate - 1;
				s_video_probe_speed_before = speed;
				probe = VideoProbe::Down;
				what = "pictures to spare and under full speed, a step down";
			}
			s_video_probe = probe;
			ProbeLog("Video mode: auto at %d: %.1f pictures/s (%.1f a PS2 second, of %.0f), speed %.0f %% (ceiling %d, floor %d): %s -> %d\n",
				rate, fps, pictures, full, speed, s_video_auto_ceiling, std::max(s_video_auto_floor, VIDEO_AUTO_LOWEST), what, next);
			s_video_auto_rate = next;
			s_video_probe_since = elapsed;
			s_video_probe_fps_sum = 0.0;
			s_video_probe_speed_sum = 0.0;
			s_video_probe_samples = 0;
			s_video_probe_busy_samples = 0;
			if (next != rate)
			{
				s_movie_count.changes++; // 560
				const int rate_before = EmuConfig.Speedhacks.EECycleRate;
				EmuConfig.Speedhacks.EECycleRate = static_cast<decltype(EmuConfig.Speedhacks.EECycleRate)>(next);
				ForjaEERateChanged(rate_before); // compilation 128
			}
		}
	}

	// On after two busy checks in a row (~1 s of movie); off 4 s after the last busy check (2 s until compilation 62), and never
	// sooner than 3 s after switching on, so short decode bursts (loading screens) and the gaps between the short movies of an
	// intro (Crash Nitro Kart's) don't flip it back and forth, each flip a reset of the EE recompiler.
	// Compilation 87: a movie that comes back within 20 s of the last one's end makes the next end wait 12 s. FIFA Street 2
	// (report F-3420, 2026-10-25): its menus play movies with gaps of a few seconds, and the mode went on and off 4 times in
	// a minute, each one a reset of the EE recompiler and a hitch.
	bool want = s_video_active;
	if (!s_video_active && s_video_busy_checks >= 2)
		want = true;
	else if (s_video_active && elapsed - s_video_last_busy >= (s_video_flapping ? 12.0 : 4.0) && elapsed - s_video_since >= 3.0)
		want = false;
	if (want == s_video_active)
		return;
	if (want)
		s_video_flapping = elapsed - s_video_last_off < 20.0;
	else
		s_video_last_off = elapsed;
	if (!want)
		ForjaMovieCountLine(elapsed, "ended"); // 560
	ForjaVideoMeter(want); // compilation 65
	ForjaMovieSettings(want); // compilation 65
	const int rate_before = EmuConfig.Speedhacks.EECycleRate; // compilation 128

	if (want)
	{
		s_video_saved_rate = EmuConfig.Speedhacks.EECycleRate;
		const int video_rate = s_video_gentle ? GentleVideoStart() : s_video_auto ? s_video_auto_rate : s_video_ee_rate;
		{
			s_movie_count = {};
			s_movie_count.since = s_movie_count.last_line = elapsed;
			s_movie_count.first_rate = video_rate;
			ForjaPaceTotals(s_movie_count.pace);
			unsigned long long limited = 0;
			PS4Audio::Totals(s_movie_count.breaks, limited);
			s_movie_count.holes = g_forja_sound_holes.load(std::memory_order_relaxed);
		}
		s_video_since = elapsed;
		s_video_probe = VideoProbe::Measure;
		s_video_slow_windows = 0; // compilation 68
		s_video_probe_since = elapsed;
		s_video_probe_fps_sum = 0.0;
		s_video_probe_speed_sum = 0.0;
		s_video_probe_samples = 0;
		s_video_probe_busy_samples = 0;
		s_video_active = true;
		// Compilation 48: up as well as down. It was made to lower a game at 100 % to 50-60 % during its movies; since the
		// games start at 27 % (compilation 45) the movie's rate is above theirs, and "already lower" left God of War II's
		// movies at 27 %: 17-21 frames a second instead of 25, at full speed, the decoder short of EE cycles (2026-10-18).
		if (s_video_saved_rate == video_rate)
		{
			ProbeLog("Video mode: movie detected (%.0f decodes/s), EE rate already %d\n", per_second, s_video_saved_rate);
			return;
		}
		EmuConfig.Speedhacks.EECycleRate = static_cast<decltype(EmuConfig.Speedhacks.EECycleRate)>(video_rate);
	}
	else
	{
		s_video_active = false;
		if (EmuConfig.Speedhacks.EECycleRate == s_video_saved_rate)
		{
			ProbeLog("Video mode: movie ended, EE rate unchanged (%d)\n", s_video_saved_rate);
			return;
		}
		EmuConfig.Speedhacks.EECycleRate = static_cast<decltype(EmuConfig.Speedhacks.EECycleRate)>(s_video_saved_rate);
	}
	ForjaEERateChanged(rate_before); // compilation 128
	ProbeLog("Video mode: %s (%.0f decodes/s), EE rate now %d (game's own %d)\n", want ? "ON" : "OFF", per_second,
		static_cast<int>(EmuConfig.Speedhacks.EECycleRate), s_video_saved_rate);
}

// Forja SX2 (compilation 37): the TV at 50 Hz while a PAL game runs (VulkanVideoOut.h has why). The PS2's own rate is checked
// once a second, and it takes 3 s at ~50 Hz, so the BIOS's NTSC logo or a game's own 50/60 Hz question don't switch the TV
// back and forth. The GS thread does the switch before its next frame.
static void UpdateOutputRate(double elapsed)
{
	if (elapsed - s_output_last_check < 1.0)
		return;
	s_output_last_check = elapsed;
	const double ps2_hz = GetVerticalFrequency();
	const bool pal = s_output_50hz_enabled && ps2_hz > 49.0 && ps2_hz < 51.0;
	if (!pal)
		s_output_pal_since = -1.0;
	else if (s_output_pal_since < 0.0)
		s_output_pal_since = elapsed;
	const int wanted = pal && elapsed - s_output_pal_since >= 3.0 ? 50 : 0;
	if (PS4Port::g_output_hz_request.exchange(wanted, std::memory_order_relaxed) != wanted)
		ProbeLog("Output rate: %s (the PS2 at %.2f Hz)\n", wanted == 50 ? "50 Hz for this PAL game" : "the system's rate", ps2_hz);
}

// Forja SX2 (compilation 35): automatic PS2 CPU speed, as DolphinPS4's cpu_clock=auto. In God of War II's heaviest fights
// the VU1 is the limit (2026-10-16: 28-33 ms a frame, with the GS and the EE waiting for it) and the whole game slows down,
// its music and its moves too. A lower EE rate gives the game fewer cycles a second: it draws fewer frames, so the VU1 and
// the GS have less to do each second, and the game keeps its real speed with fewer frames, as a PS2 does when it cannot keep
// up. One step down, to the floor of [Forja] CpuAuto at most, after ~3 s below 92 % speed; one step back up after ~8 s at
// full speed in which the busiest of the EE, VU1 and GS threads would still have room at the faster rate. At most one change
// every 6 s: each one resets the EE recompiler (a short hitch). Movies are the video mode's (UpdateVideoMode).
// EECycleRate -6..3. -1..-3 as PCSX2 names them; -4..-6 (compilation 36) as the recompiler scales them (11, 13, 15 / 32).
static constexpr int EE_RATE_PERCENT[] = {27, 31, 36, 50, 60, 75, 100, 130, 180, 300};

static int EERatePercent(int rate)
{
	if (rate == 1 && s_game_ee_fixed != 0) // 628 in the app
		return s_game_ee_fixed;
	return EE_RATE_PERCENT[std::clamp(rate, -6, 3) + 6];
}

// 394 in the app (test version): [Forja] EEPorcientoA50Hz. In its own 50 Hz mode Shadow of the Colossus draws at each refresh its PS2 CPU
// makes in time and at every other one when it doesn't (the stairs: 50 or 25 FPS, both at 100 % speed); at 60 Hz a faster CPU gives it
// more frames than it was made for and slow motion.
// 395 in the app: where the PS4 can't keep the faster CPU at full speed (under 90 % for 6 s, 10 s after it came on), it rests at 100 %
// (25 FPS at the game's own speed rather than 40 in slow motion) and tries again 20 s later, then 40, up to 160; back to 20 once it held 60 s.
// 403 in the app: [Forja] EEPorcientoSiPuede, the same at any refresh rate, for a game whose own code can't keep its frames on a PS2 (Bully's
// heavy place: 24 FPS on the real one, 29 with 130 %).
static void SetEERate50(int state, const char* why, double hz)
{
	s_ee_50_state = state;
	const int rate = state == 1 ? 1 : 0, before = EmuConfig.Speedhacks.EECycleRate;
	if (before != 1 - rate)
		return; // the video mode or the CPU automático has it elsewhere
	EmuConfig.Speedhacks.EECycleRate = static_cast<decltype(EmuConfig.Speedhacks.EECycleRate)>(rate);
	ForjaEERateChanged(before);
	ProbeLog("PS2 CPU %s: %s, %s (the PS2 at %.2f Hz, speed %.0f %%)\n", s_ee_50_any ? "where it can (403)" : "at 50 Hz (394)", rate ? "on" : "off",
		why, hz, PerformanceMetrics::GetSpeed());
}

// 406 in the app: "PS2 CPU where it can", by steps of 5 % instead of the 403's all or nothing (130 %, and 100 % for 20 s and more when the
// speed stayed under 90 %). Bully's heavy places (2026-12-22): at 130 % 27-29 frames a second at 91 % speed, at 100 % 24.5 at full speed:
// what fits is in between. Every 2 s, by the EE's own work in each vsync (without the limiter's sleep): over a vsync, down (two steps when
// far over); with room and at full speed, up. A step up that has to come back within 8 s waits 10 s for the next, then 20, 40, 80.
// 408 in the app: it starts at the top and comes down only when the game really goes slow, under 95 % in two looks in a row. The 406 came
// down for a vsync that was full, with the speed still at 99 %, and lost 1-2 frames a second for nothing (26.1 against 27.5 of the 403).
extern bool ForjaEERecRepatchPercent(u32 percent) __attribute__((weak));
static double s_ee_can_work = 0.0;
// 531 in the app: [Forja] EEManoCosto is the least that the hand-written functions are charged, and g_forja_hand_cost what they are now: it goes
// up while the last 12 vsyncs' work is over the target (more PS2 time for the same work: fewer of the game's frames), and down while there is
// room. The rate's own looks are 2 s apart: the 529 made Bully 49 frames instead of 41, with stretches at 88-94 % of the speed.
static int s_hand_cost_least = 100;
static double s_hand_cost_now = 100.0;
static void ForjaHandCostVsync(double mean)
{
	if (s_hand_cost_least >= 100)
		return;
	const double over = mean - 0.95;
	s_hand_cost_now = std::clamp(s_hand_cost_now + over * (over > 0.0 ? 14.0 : 7.0), static_cast<double>(s_hand_cost_least), 100.0);
	g_forja_hand_cost.store(static_cast<u32>(s_hand_cost_now + 0.5), std::memory_order_relaxed);
}

static void ForjaHandCostStart(int least) // a profile, or the rate went up: from the whole cost
{
	s_hand_cost_least = least;
	s_hand_cost_now = 100.0;
	g_forja_hand_cost.store(100, std::memory_order_relaxed);
}
static unsigned s_ee_can_n = 0;

static bool SetEERateCan(int percent, const char* why, double use, double speed)
{
	const int rate = percent > 100 ? 1 : 0, before = EmuConfig.Speedhacks.EECycleRate;
	const u32 code = percent > 100 && percent != 130 ? static_cast<u32>(percent) : 0; // 422 in the app: over 130 % too
	if (rate != before)
	{
		g_forja_ee_percent.store(code, std::memory_order_relaxed);
		EmuConfig.Speedhacks.EECycleRate = static_cast<decltype(EmuConfig.Speedhacks.EECycleRate)>(rate);
		ForjaEERateChanged(before);
	}
	else if (!ForjaEERecRepatchPercent || !ForjaEERecRepatchPercent(code))
	{
		g_forja_ee_percent.store(code, std::memory_order_relaxed);
		Cpu->Reset();
	}
	ProbeLog("PS2 CPU where it can (406): %d -> %d %%, %s (work %.2f of a vsync, speed %.0f %%)\n", s_ee_can_now, percent, why, use, speed);
	if (percent > s_ee_can_now && s_hand_cost_least < 100) // 531 in the app
		ForjaHandCostStart(s_hand_cost_least);
	s_ee_can_now = percent;
	return true;
}

static void GiveWayResolution(double elapsed, const char* why); // 464 in the app
static void GiveBackResolution(const char* why); // 481 in the app

// 481 in the app: the share of the time the GPU works for the game (1: all of it), without the frames we generate, which are only for 30
// a second and step aside on their own.
static double GameGPUUse()
{
	const double made_ms = g_orbis_fg_gpu_ms.load(std::memory_order_relaxed);
	// 485: and only with it on: the flag stays as it was when the player turns it off while it generates.
	const double made = g_orbis_fg_wanted && g_orbis_fg_engaged ? (made_ms > 0.0 ? made_ms : 9.0) * PerformanceMetrics::GetInternalFPS() / 1000.0 : 0.0;
	return std::max(PerformanceMetrics::GetGPUUsage() / 100.0 - made, 0.0);
}

// 467 in the app: [Forja] EEPorcientoDeGolpe. Shadow of the Colossus draws at each refresh when its PS2 CPU makes it in time and at every
// other one when it doesn't: at 100 % and 60 Hz, 30 frames a second and half of the PS4 asleep; at 130 %, 60 of them at full speed on the
// stairs (2026-12-23, with the resolution at 2x: EE 97, VU1 99, GS 93 % of each refresh). Where they don't fit the steps of the 406 stay in
// between, slow (33 a second at 89 % speed). So: all or nothing, and up only when the work of a frame, as it is now, fits in one refresh.
// When only the GPU doesn't fit, the resolution gives way first. A try that has to come back within 20 s asks for 2 % more room next time.
// 481: and if in three minutes of play no try lasts 20 s, the resolution goes back up, and isn't asked for again for five (485: twice at most).
// 488 in the app: what the last session found is kept, one small file a game (cache/ritmo): it held a frame in each refresh for a minute, and
// the resolution the player had when it gave way for that. The next time that step is given while the game loads, and the first look that fits
// is enough: Shadow of the Colossus took 33 to 72 s to get there at every start (2026-12-23). A try that doesn't last leaves the rest of the
// session as it always was; three minutes without it, and the file goes away.
// 733 in the app, "De golpe, a la medida": all of it from a console at 2.1 GHz. At 1.6 (a PS4, a Slim, a Pro without Boost) the profile's 180 % doesn't
// fit, and it came back to 100 % and 30 frames a second, where 145-155 % holds 59.7 at 99.6 % of speed (Shadow of the Colossus, slot 1, 2027-01-02).
// So there, and only there: a try the EE alone can't hold goes to what fits instead of all the way back; what fits is the first thing tried from then
// on, and kept apart for the next start; where the count says it's short by a third at most and it's the EE alone, it is tried (three times a
// session: the count says twice the work for twice the frames, and it was 1.24 where it held 0.97); and a rate that gives no more frames doesn't
// stay. /data/ForjaSX2/vm-golpe-antes: as before.
struct RateMemory
{
	unsigned from = 0, to = 0; // the player's resolution and the one it gave way to (0: it didn't)
	unsigned percent = 0; // 733: the rate that held it on a console at 1.6 GHz (0: the profile's own)
	bool good = false, used = false, saved = false;
	std::string path;
};
static RateMemory s_rate_memory;
static bool s_whole_slow = false; // 733: a console at 1.6 GHz, and not vm-golpe-antes
static int s_whole_fits = 0; // 733: the rate that fits here, 0: the profile's own

static std::string RateMemoryPath()
{
	const std::string serial = VMManager::GetDiscSerial();
	if (serial.empty())
		return {};
	char name[160];
	std::snprintf(name, sizeof(name), "/data/ForjaSX2/cache/ritmo/%s_%08X%s.txt", Path::SanitizeFileName(serial).c_str(), VMManager::GetDiscCRC(),
		s_whole_slow ? ".sinboost" : "");
	return name;
}

static void ReadRateMemory()
{
	s_rate_memory = {};
	s_rate_memory.path = RateMemoryPath();
	if (s_rate_memory.path.empty())
		return;
	mkdir("/data/ForjaSX2/cache", 0777);
	mkdir("/data/ForjaSX2/cache/ritmo", 0777);
	std::FILE* f = std::fopen(s_rate_memory.path.c_str(), "r");
	if (!f)
		return;
	unsigned from = 0, to = 0, percent = 0;
	const bool read = std::fscanf(f, "ritmo 1 %u %u %u", &from, &to, &percent) >= 2;
	std::fclose(f);
	if (!read || from > 4 || to > 4 || (from != 0 && (to < 2 || to >= from)))
		return;
	s_rate_memory.from = from;
	s_rate_memory.to = to;
	s_rate_memory.percent = s_whole_slow && percent > 100 && percent <= 300 ? percent : 0;
	s_rate_memory.good = true;
}

static void SaveRateMemory()
{
	const unsigned from = s_res_gave_from, to = from ? static_cast<unsigned>(EmuConfig.GS.UpscaleMultiplier + 0.5f) : 0;
	const unsigned percent = s_whole_slow ? static_cast<unsigned>(s_whole_fits) : 0;
	s_rate_memory.saved = true;
	if (s_rate_memory.path.empty() || (s_rate_memory.good && s_rate_memory.from == from && s_rate_memory.to == to && s_rate_memory.percent == percent))
		return;
	std::FILE* f = std::fopen(s_rate_memory.path.c_str(), "w");
	if (!f)
		return;
	std::fprintf(f, "ritmo 1 %u %u %u\n", from, to, percent);
	std::fclose(f);
	ProbeLog("Frame in each refresh (488): kept for the next time, resolution %ux -> %ux, PS2 CPU %u %% (0: the profile's)\n", from, to, percent);
}

static void ForgetRateMemory()
{
	if (!s_rate_memory.path.empty())
		std::remove(s_rate_memory.path.c_str());
	s_rate_memory.good = false;
}

// 490: also at each look until it is used: the settings are applied again at the end of the boot, with the player's resolution.
static void GiveRememberedResolution(double elapsed)
{
	const unsigned now = static_cast<unsigned>(EmuConfig.GS.UpscaleMultiplier + 0.5f);
	if (!s_rate_memory.good || s_rate_memory.used || s_res_by_hand || s_rate_memory.from == 0 || s_rate_memory.from != now)
		return;
	for (unsigned step = now; step > s_rate_memory.to; step--)
		GiveWayResolution(elapsed, "as the last time, for a frame in each refresh (488)");
	if (EmuConfig.GS.UpscaleMultiplier < static_cast<float>(now))
		s_res_for_rate = now;
}

static void UpdateEERateWhole(double elapsed, double use, double speed, bool new_game)
{
	static double changed = -100.0, no_up_until = 0.0, up_wait = 10.0, room = 1.04, work = 0.0, gpu = 0.0;
	static double lent = 0.0, no_lend_until = 0.0, last = 0.0; // 481: seconds played since the resolution gave way for this
	static unsigned slow = 0, fits = 0, returned = 0;
	static unsigned flat = 0, tries = 0; // 733
	static double others = 0.0; // 733: what of `work` isn't the EE's
	if (new_game)
	{
		s_whole_slow = !s_console_fast_cpu && access("/data/ForjaSX2/vm-golpe-antes", F_OK) != 0; // 733
		// 485: every row of the menu that is saved comes through here too: what the resolution gave is still on loan.
		if (elapsed < last || s_rate_memory.path != RateMemoryPath()) // 488: another game, however long its first movie was
		{
			lent = no_lend_until = 0.0;
			returned = 0;
			s_res_for_rate = s_res_rate_kept = 0;
			if (s_profile.ee_can_whole == 1) // 488 in the app
			{
				ReadRateMemory();
				if (!s_fg_cap)
					GiveRememberedResolution(elapsed);
			}
			// 733: what the last time fitted, and at least 150 %: what doesn't fit is found out in four seconds, and a lower one wouldn't ever go up again
			// (with 120 % in the file, Shadow's slot 1 stays at 30 frames at each start).
			s_whole_fits = static_cast<int>(s_rate_memory.percent);
			if (s_whole_fits)
				s_whole_fits = std::max(s_whole_fits, std::min(150, std::clamp(s_profile.ee_percent_can, 100, 300)));
			tries = 0;
		}
		last = elapsed;
		changed = s_ee_can_now > 100 ? elapsed : -100.0;
		no_up_until = 0.0;
		up_wait = 10.0;
		room = 1.04;
		work = gpu = 0.0;
		slow = fits = flat = 0;
		return;
	}
	const double hz = GetVerticalFrequency(), fps = PerformanceMetrics::GetInternalFPS();
	const double vu_gs = std::max(PerformanceMetrics::GetVUThreadUsage(), PerformanceMetrics::GetGSThreadUsage()) / 100.0; // 733
	const double busiest = std::max({use, PerformanceMetrics::GetVUThreadUsage() / 100.0, PerformanceMetrics::GetGSThreadUsage() / 100.0});
	if (s_fg_cap) // 540 in the app: "30 fijos" wants one in every other refresh, what the game does with the PS2's own CPU
	{
		last = elapsed;
		if (s_res_for_rate == 0)
			s_res_for_rate = s_res_rate_kept;
		s_res_rate_kept = 0;
		if (s_res_for_rate)
			GiveBackResolution("30 fijos");
		if (s_ee_can_now > 100)
			SetEERateCan(100, "30 fijos", busiest, speed);
		return;
	}
	// 474: without the frames we generate, that are only for 30 a second (Shadow at 2x: 27 % of the GPU for the game and 33 % for them; with
	// both, "it doesn't fit" for the whole game).
	const double gpu_now = GameGPUUse();
	lent = s_res_for_rate ? lent + std::clamp(elapsed - last, 0.0, 4.0) : 0.0;
	last = elapsed;
	if (s_ee_can_now > 100 && elapsed - changed >= 20.0)
	{
		if (s_res_for_rate)
			s_res_rate_kept = s_res_for_rate;
		s_res_for_rate = 0; // it was worth it
		tries = 0;
		s_fg_rate_known = true;
	}
	else if (s_ee_can_now <= 100 && lent > 180.0)
	{
		ForgetRateMemory(); // 488 in the app
		GiveBackResolution("no frame in each refresh with it");
		no_lend_until = elapsed + (++returned < 2 ? 300.0 : 1.0e9); // 485: the second time it's for the rest of the session
		work = gpu = 0.0;
		fits = 0;
		return;
	}
	if (s_ee_can_now > 100)
	{
		work = gpu = 0.0;
		// 512 in the app: without a profile the cycle skip on the fly hides the loss: it counts when there aren't more frames than at 100 % either.
		const bool hidden = s_ee_needed.top > 0 && ForjaSkipOverFloor() > 4 && PerformanceMetrics::GetInternalFPS() < GetVerticalFrequency() * 0.6f;
		slow = (speed < 95.0 && std::max(busiest, gpu_now) > 0.95) || hidden ? slow + 1 : 0;
		if (elapsed - changed > 60.0)
		{
			up_wait = 10.0;
			room = std::min(room + 0.0005, 1.04);
			if (!s_rate_memory.saved)
				SaveRateMemory(); // 488 in the app
		}
		// 733: what fits here is for the frames: 6 s at full speed without them, and it isn't.
		flat = s_whole_slow && s_whole_fits > 0 && elapsed - changed >= 4.0 && speed >= 97.0 && fps < hz * 0.7 ? flat + 1 : 0;
		if (slow < 2 && flat < 3)
			return;
		const int less = static_cast<int>(s_ee_can_now * 0.95 / std::max(use, 0.3)) / 5 * 5;
		if (s_whole_slow && flat < 3 && !hidden && use >= vu_gs && vu_gs < 0.85 && gpu_now < 0.95 && less >= 115 && less <= s_ee_can_now - 10)
		{
			slow = 0;
			changed = elapsed;
			s_whole_fits = less;
			s_rate_memory.saved = false;
			SetEERateCan(less, "what fits on this console (733)", busiest, speed);
			return;
		}
		// Back to 100 %: the next try is the whole one again. A slow moment (a new zone, a load) isn't what fits here for the rest of the session.
		if (s_whole_slow && s_whole_fits > 0 && s_whole_fits < 150)
		{
			s_whole_fits = std::min(150, std::clamp(s_profile.ee_percent_can, 100, 300));
			s_rate_memory.saved = false;
		}
		slow = fits = flat = 0;
		if (elapsed - changed < 20.0)
		{
			room = std::max(room - 0.02, 0.80);
			up_wait = std::min(up_wait * 2.0, 80.0);
		}
		no_up_until = elapsed + (s_whole_slow ? std::max(up_wait, 45.0) : up_wait);
		changed = elapsed;
		s_fg_rate_known = true;
		SetEERateCan(100, "not every refresh", busiest, speed);
		return;
	}
	const double times = hz / std::max(fps, 10.0); // how much more of it there would be with a frame in each refresh
	// 473: from 1.06, not 1.6: a game that goes from one to the other and back (Shadow, slot 4: 29-48 of its 50 for 50 s) is as good to ask.
	if (times > 3.4 || elapsed < no_up_until)
	{
		work = gpu = 0.0;
		fits = 0;
		return;
	}
	// 477: the looks that fit add up, not only in a row: a slow one takes one away, one with a frame in each refresh already says nothing.
	if (speed < 97.0)
	{
		fits = fits > 0 ? fits - 1 : 0;
		return;
	}
	const bool known = s_rate_memory.good && !s_rate_memory.used; // 488: once a session
	// 512 in the app: with the last time's, at the first look at full speed. Its count was at the edge (1.03 of 1.04) and waited 5-10 s for a
	// look that fit; the two slow ones that take it back stay as they were.
	if (known && gpu_now < 0.97)
	{
		changed = elapsed;
		s_rate_memory.used = true;
		const double asked = busiest * times;
		work = gpu = 0.0;
		fits = 0;
		SetEERateCan(s_whole_fits ? s_whole_fits : std::clamp(s_profile.ee_percent_can, 100, 300), "a frame in each refresh, as the last time", asked, speed);
		return;
	}
	if (times < 1.06)
		return;
	others = work > 0.0 ? (others + vu_gs * times) * 0.5 : vu_gs * times;
	work = work > 0.0 ? (work + busiest * times) * 0.5 : busiest * times;
	gpu = gpu > 0.0 ? (gpu + gpu_now * times) * 0.5 : gpu_now * times;
	const bool worth = s_whole_slow && work > room && work <= 1.35 && others <= 1.0 && gpu <= 0.95 &&
					   (tries < 3 || elapsed - changed >= 300.0); // 733: three that fail in a row, and then one in five minutes
	fits = work <= room || worth ? fits + 1 : 0;
	if (fits < (known ? 1u : 3u))
		return;
	fits = 0;
	const double asked = work;
	const bool gpu_full = gpu > 0.97;
	work = gpu = 0.0;
	if (gpu_full)
	{
		no_up_until = elapsed + 4.0;
		if (elapsed < no_lend_until)
			return;
		const float before = EmuConfig.GS.UpscaleMultiplier; // 485: not the menu's s_game_upscale, 1x until the menu opens
		GiveWayResolution(elapsed, "for a frame in each refresh");
		if (s_res_for_rate == 0 && EmuConfig.GS.UpscaleMultiplier < before)
			s_res_for_rate = static_cast<unsigned>(before + 0.5f);
		return;
	}
	changed = elapsed;
	s_rate_memory.used = true;
	if (worth) // 733: over the count
	{
		tries++;
		if (s_whole_fits == 0)
			s_whole_fits = std::min(150, std::clamp(s_profile.ee_percent_can, 100, 300));
	}
	SetEERateCan(s_whole_fits ? s_whole_fits : std::clamp(s_profile.ee_percent_can, 100, 300), known ? "a frame in each refresh, as the last time" :
		worth ? "a frame in each refresh, a try (733)" : "a frame in each refresh", asked, speed);
}

static void UpdateEERateCan(double elapsed)
{
	static double last_check = 0.0, ready_since = -1.0, went_up = -100.0, no_up_until = 0.0, up_wait = 10.0;
	static unsigned lost = 0, slow = 0;
	if (elapsed < last_check || s_ee_50_state == 0) // a new game, or its profile read again
	{
		s_ee_50_state = 1;
		const u32 code = g_forja_ee_percent.load(std::memory_order_relaxed);
		s_ee_can_now = EmuConfig.Speedhacks.EECycleRate != 1 ? 100 : code ? static_cast<int>(code) : 130;
		slow = 0;
		s_ee_can_n = 0;
		s_ee_can_work = 0.0;
		last_check = ready_since = elapsed;
		went_up = -100.0;
		no_up_until = 0.0;
		up_wait = 10.0;
		lost = 0;
		UpdateEERateWhole(elapsed, 0.0, 100.0, true); // 467 in the app
		return;
	}
	if (elapsed - last_check < 2.0)
		return;
	const double use = s_ee_can_n ? s_ee_can_work / s_ee_can_n : 0.0, speed = PerformanceMetrics::GetSpeed();
	const unsigned vsyncs = s_ee_can_n;
	s_ee_can_n = 0;
	s_ee_can_work = 0.0;
	last_check = elapsed;
	if (s_profile.ee_can_whole == 1 && !s_fg_cap) // 490 in the app
		GiveRememberedResolution(elapsed);
	// The settings read again after it (the game's profile over the GameDB at the boot) or a movie left the other rate: it starts from there.
	// The 403 went on as if it had the 130 % and stayed at 100 % for the whole game (404, 2 of 6 starts).
	const int rate = EmuConfig.Speedhacks.EECycleRate;
	if (rate != (s_ee_can_now > 100 ? 1 : 0))
	{
		if ((rate != 0 && rate != 1) || s_cpu_auto_steps > 0)
			return; // the video mode or the CPU automático has it elsewhere
		lost++;
		ProbeLog("PS2 CPU where it can (406): it was at %d %% and the settings say EE rate %d: from there (%u)\n", s_ee_can_now, rate, lost);
		s_ee_can_now = rate ? 130 : 100;
		if (rate)
			g_forja_ee_percent.store(0, std::memory_order_relaxed);
		return;
	}
	const bool drawing_3d = PerformanceMetrics::GetVUThreadUsage() >= 8.0f && PerformanceMetrics::GetInternalFPS() >= 5.0f;
	if (!drawing_3d || vsyncs < 40) // a load, a menu, a pause: as it is
	{
		slow = 0;
		return;
	}
	if (elapsed - ready_since < 4.0)
		return;
	if (s_profile.ee_can_whole == 1) // 467 in the app
	{
		UpdateEERateWhole(elapsed, use, speed, false);
		return;
	}
	// 422 in the app: up to 200 % where the profile asks for it. Since the 421 the EE's thread has room again in Bully's heavy place (86 % of a
	// refresh at 130 %) with the game still short of CPU: 20 frames a second. Over 130 % it goes up only with real room, by what the last two
	// seconds say would fit (the work grows with the rate while the game never waits), and comes down at the first real loss of speed.
	const int top = std::clamp(s_profile.ee_percent_can, 100, 300); // 489: Bully's slot 4 stayed at 200 % with the EE at 84 % of each refresh
	const bool high = s_ee_can_now > 130;
	// 512 in the app: without a profile the VU1 or the GS can be what doesn't keep up, and the cycle skip on the fly hides the loss: its rise
	// counts as one, and what fits is by the busiest of the three. In a game with a profile, by the EE's alone as it was.
	const bool given = s_ee_needed.top > 0;
	if (given && s_ee_can_now > top) // 522 in the app: this game's own top was found after the general one
	{
		SetEERateCan(top, "this game's own top", use, speed);
		return;
	}
	const double others = given ? std::max(PerformanceMetrics::GetVUThreadUsage(), PerformanceMetrics::GetGSThreadUsage()) / 100.0 : 0.0;
	const double load = std::max(use, others);
	// 530 in the app: over 200 % with the hand-written functions charged less (EEManoCosto) the game's work grows faster than the rate: half the change.
	const bool cheap = s_ee_can_now > 200 && s_hand_cost_least < 100;
	const bool half = cheap && s_hand_cost_now < 90.0; // 532: coming down, the whole cost is charged already: the whole change
	const auto fits = [load, half](double share) {
		const double q = share / std::max(load, 0.3);
		return static_cast<int>(s_ee_can_now * (half ? (1.0 + q) * 0.5 : q)) / 5 * 5;
	};
	const bool skipping = given && ForjaSkipOverFloor() > 4;
	slow = ((std::max(use, others) > 0.95 && speed < (high ? 97.0 : 95.0)) || skipping) && (!cheap || s_hand_cost_now >= 90.0) ? slow + 1 : 0; // 531: the cost gives way first
	if (s_ee_can_now > 100 && slow >= 2)
	{
		slow = 0;
		if (elapsed - went_up < 8.0)
		{
			no_up_until = elapsed + up_wait;
			up_wait = std::min(up_wait * 2.0, 80.0);
		}
		const int step = s_ee_can_now - (speed < 88.0 ? 10 : 5);
		SetEERateCan(std::max(100, high ? std::max(std::min(step, fits(0.97)), 120) : step), "it doesn't keep up", use, speed);
	}
	else if (s_ee_can_now < top && use < (s_ee_can_now >= 130 ? 0.91 : 0.99) && speed >= 98.0 && elapsed >= no_up_until && others < 0.88 && !skipping &&
			 (!cheap || s_hand_cost_now < s_hand_cost_least + 10)) // 531: with the cost held up there is no room
	{
		if (elapsed - went_up > 60.0)
			up_wait = 10.0;
		const bool first = went_up < 0.0; // 408: the game starts at its top
		went_up = elapsed;
		const int step = s_ee_can_now + (load < 0.85 && !cheap ? 10 : 5);
		// 512 in the app: straight to what fits, and at the start to where it was the last time. By 20 points a look Bully took 20 s from 130 to
		// 290 %, with room at every one of its nine looks. The work grows less than the rate, so what fits by this count does (530: but for "cheap").
		const int learnt = first ? s_learned.ee_percent : 0;
		const int next = first && s_ee_can_now < 130 ? std::max({130, learnt, fits(0.90)}) :
						 s_ee_can_now < 130 ? std::min(step, 130) :
						 load < 0.85 ? std::max(step, fits(0.92)) : std::clamp(fits(0.95), step, s_ee_can_now + 20);
		SetEERateCan(std::min(top, next), learnt >= 130 ? "there is room, as the last time" : "there is room", use, speed);
	}
}

// 464 in the app: "the resolution gives way". The GPU of a PS4 Pro takes 22-26 ms for a frame of Shadow of the Colossus at 3x: at 50 Hz the
// game had 36-44 of its 50 frames a second with the GPU at 97-99 % and every thread of the CPU with room (2026-12-23). With the GPU full and
// the game under its speed for 8 s (a second without it takes a quarter of one away), one step less until the game is closed; what the
// player chose stays in the profile, and the menu's row says it. A step the player gives by hand afterwards is final for this game. Never
// under 2x.
static void GiveWayResolution(double, const char* why)
{
	if (s_profile.res_gives != 1 || s_res_up_by_hand || EmuConfig.GS.UpscaleMultiplier <= 2.0f) // 470: 2x is as low as it goes (Joseph)
		return;
	ReadGameResolution(); // the menu's own is read when it opens: 1x until then, whatever the game has
	if (s_game_upscale <= 2)
		return;
	const unsigned before = s_game_upscale;
	const float gpu = PerformanceMetrics::GetGPUUsage(), speed = PerformanceMetrics::GetSpeed();
	const u64 start = Common::Timer::GetCurrentValue();
	EmuConfig.GS.UpscaleMultiplier = static_cast<float>(before - 1);
	MTGS::ApplySettings();
	ReadGameResolution();
	EmuConfig.GS.UpscaleMultiplier = static_cast<float>(s_game_upscale);
	if (s_game_upscale < before && s_res_gave_from == 0)
		s_res_gave_from = before;
	ProbeLog("Internal resolution gives way (464): %ux -> %ux %s, the GPU at %.0f %% and the speed at %.0f %% (%.0f ms to change)\n", before,
		s_game_upscale, why, gpu, speed, Common::Timer::ConvertValueToMilliseconds(Common::Timer::GetCurrentValue() - start));
}

static void GiveBackResolution(const char* why)
{
	const unsigned to = s_res_for_rate;
	s_res_for_rate = 0;
	if (to == 0 || s_res_up_by_hand || s_game_upscale >= to) // 555 in the app: as GiveWayResolution (543); lowered by hand, it stayed at the step lent
		return;
	const unsigned before = s_game_upscale;
	EmuConfig.GS.UpscaleMultiplier = static_cast<float>(to);
	MTGS::ApplySettings();
	ReadGameResolution();
	EmuConfig.GS.UpscaleMultiplier = static_cast<float>(s_game_upscale);
	if (s_game_upscale >= s_res_gave_from)
		s_res_gave_from = 0;
	ProbeLog("Internal resolution back (481): %ux -> %ux, %s\n", before, s_game_upscale, why);
}

static void UpdateResolutionGives(double elapsed)
{
	static double last = 0.0, full = 0.0;
	if (elapsed < last) // a new game
	{
		full = 0.0;
		s_res_gave_from = 0;
		s_res_by_hand = s_res_up_by_hand = false;
	}
	else if (elapsed - last < 1.0)
		return;
	const double passed = std::min(elapsed - last, 2.0);
	last = elapsed;
	if (s_profile.res_gives != 1 || s_res_up_by_hand || s_video_active || EmuConfig.GS.UpscaleMultiplier <= 2.0f || elapsed < 20.0)
	{
		full = 0.0;
		return;
	}
	const float gpu = static_cast<float>(GameGPUUse() * 100.0), speed = PerformanceMetrics::GetSpeed(); // 481: without the generated frames
	// 471: not 8 s in a row: a game that goes from a frame in each refresh to one in every other and back (Shadow, slot 4) never had them.
	if (gpu < 95.0f || speed >= 97.0f || speed < 20.0f)
	{
		full = std::max(full - passed * 0.25, 0.0);
		return;
	}
	full += passed;
	if (full < 8.0)
		return;
	full = 0.0;
	GiveWayResolution(elapsed, "with the game under its speed");
}

// 485 in the app: see s_fg_held_for_rate.
static void UpdateFgHeldForRate(double elapsed)
{
	static double last = 0.0, waited = 0.0;
	const double passed = elapsed - last;
	last = elapsed;
	if (passed < 0.0)
		waited = 0.0;
	const bool asks = !s_fg_cap && s_profile.ee_can_whole == 1 && s_ee_50_any && s_ee_50_state >= 0; // 540: "30 fijos" waits for nothing
	if (asks && !s_fg_rate_known && !s_video_active && PerformanceMetrics::GetVUThreadUsage() >= 8.0f)
		waited += std::clamp(passed, 0.0, 1.0);
	// 486: and while it has them: a stumble of an instant started them (0.5 s to get ready), and the game stayed at 30 of its 60 (slot 2).
	const bool held = asks && (s_ee_can_now > 100 || (!s_fg_rate_known && waited < 45.0));
	if (held == s_fg_held_for_rate)
	{
		ForjaApplyFgHeld();
		return;
	}
	s_fg_held_for_rate = held;
	ForjaApplyFgHeld();
	if (g_orbis_fg_wanted)
		ProbeLog("Frame generation %s (485): %s, %.0f s of play\n", held ? "waits" : "may start", s_ee_can_now > 100 ? "the game has a frame in each refresh" :
			held ? "first, if the game reaches a frame in each refresh" : s_fg_rate_known ? "it doesn't reach them here" : "it was long enough", waited);
}

// 512 in the app: see LearnedRates. Only what lasted: 30 s with two threads, and the PS2 CPU's mean of the last minute of play.
static void UpdateLearnedRates(double elapsed)
{
	LearnedRates& l = s_learned;
	const double passed = elapsed - l.last;
	if (l.path.empty() || (passed >= 0.0 && passed < 2.0))
		return;
	l.last = elapsed;
	if (passed < 0.0 || passed > 4.0 || s_video_active || s_push_active || s_cpu_auto_steps > 0 ||
		PerformanceMetrics::GetVUThreadUsage() < 8.0f || PerformanceMetrics::GetInternalFPS() < 5.0f)
		return;
	if (ForjaGsDos::g_key.load(std::memory_order_relaxed) == 5 && ForjaGsDos::g_want.load(std::memory_order_relaxed) == 2 && ForjaGsDos::g_mode != 0)
		l.two_time += passed;
	if (s_ee_50_any && s_ee_50_state >= 0 && s_profile.ee_can_whole != 1 && PerformanceMetrics::GetSpeed() >= 97.0f)
	{
		l.ee_mean = l.ee_time <= 0.0 ? s_ee_can_now : l.ee_mean + (s_ee_can_now - l.ee_mean) * std::min(passed / 60.0, 1.0);
		l.ee_time += passed;
	}
	const bool two = l.two_threads || l.two_time >= 30.0;
	const int percent = l.ee_time >= 40.0 ? std::clamp(static_cast<int>(l.ee_mean / 10.0) * 10, 100, 300) : l.ee_percent;
	const bool found = s_free_frame_found[1] != 0 && s_free_frame_found[0] == s_profile.crc && s_free_frame_found[1] != l.count;
	if ((two == l.two_threads && std::abs(percent - l.ee_percent) < 20 && !found) || elapsed - l.saved_at < 30.0)
		return;
	l.saved_at = elapsed;
	l.two_threads = two;
	l.ee_percent = percent;
	if (found)
	{
		l.count = s_free_frame_found[1];
		l.code = s_free_frame_found[2];
	}
	if (SaveLearnedRates())
		ProbeLog("Learnt for the next time (512): GS threads %d, PS2 CPU %d %%\n", two ? 2 : 1, percent);
}

// 512 in the app: [Forja] EESiHaceFalta. Joseph, 2026-12-23: "que Forja igual detecte juegos así para que vayan los FPS altos". The PS2's CPU
// over 100 % was only for the 18 editions whose profile asks for it; any other game short of it stayed at half of its frames with the PS4
// half asleep (Shadow of the Colossus without its profile: 30 at 60 Hz, 25 at 50). What tells a game that lacks CPU from one at its own
// limit is how much of the PS2's CPU goes in waits: Shadow 4 %, Bully 3-10 %, against Dragon Ball 77 %, Resident Evil 4 72 %, God of War II
// 63 %, GTA at its limit 47 %. So: with less than 12 % of waits, fewer frames than refreshes, full speed and room in every thread and the GPU
// for five looks (they add up, a bad one takes one away), it is tried for 9 s, and stays only with 8 % more frames at full speed; if not, 100 %
// again and another try 45 s later, three in all. The answer is kept for the next start (LearnedRates).
static double s_ee_need_work = 0.0;
static unsigned s_ee_need_n = 0;
extern u64 g_forja_ee_saltados;

static void EndEERateTry(EENeeded& e, double elapsed, const char* why, double wait, double use, double speed)
{
	SetEERateCan(100, why, use, speed);
	if (s_video_active && s_video_saved_rate == 1)
		s_video_saved_rate = 0; // 562: a movie that began during the try took its rate as the game's own
	s_ee_50_state = -1;
	e.cut = false;
	e.phase = e.score = 0;
	e.looks = 0;
	e.wait_until = elapsed + wait;
}

// 542 in the app: IopParalelo = 6, for every game whose profile says nothing: the IOP goes to its own thread once the EE has been the one that holds the
// game back for some seconds, and stays there for the session (each change of thread is a risk of its own).
static void UpdateIopNeeded(double elapsed)
{
	static double last = 0.0, full = 0.0;
	const double passed = elapsed - last;
	if (passed >= 0.0 && passed < 1.0)
		return;
	last = elapsed;
	if (passed < 0.0 || passed > 4.0)
	{
		full = 0.0;
		return;
	}
	if (ForjaIop::g_modo.load(std::memory_order_relaxed) != 6 || ForjaIop::g_hace_falta.load(std::memory_order_relaxed) || s_video_active || s_push_active)
		return;
	if (s_iop_asked)
	{
		ForjaIop::g_hace_falta.store(true, std::memory_order_relaxed);
		return;
	}
	const double use = PerformanceMetrics::GetCPUThreadUsage(), speed = PerformanceMetrics::GetSpeed();
	const bool rate_waits = s_ee_50_any && s_ee_50_state >= 0 && s_ee_can_now < s_profile.ee_percent_can; // "60 FPS donde quepa" would go higher
	// 543: a frame in each refresh (467) waits far below that: twice or three times the work it has now must fit, and with the IOP in it it didn't.
	const double fps = PerformanceMetrics::GetInternalFPS(), times = fps > 15.0 ? GetVerticalFrequency() / fps : 1.0;
	const bool whole_waits = rate_waits && s_profile.ee_can_whole == 1 && times > 1.9 && times < 3.1 && use * times > 104.0 && use * times <= 125.0;
	const bool needs = speed >= 10.0 && ((use >= 88.0 && (speed < 98.5 || ForjaSkipOverFloor() > 0 || rate_waits)) || whole_waits);
	full = std::max(full + (needs ? passed : passed * -0.5), 0.0);
	if (full < 6.0)
		return;
	full = 0.0;
	ForjaIop::g_hace_falta.store(true, std::memory_order_relaxed);
	ProbeLog("IOP parallel (336): the EE needs it (542): EE %.0f %%, speed %.0f %%, skip %d over its floor, PS2 CPU %d %%\n", use, speed, ForjaSkipOverFloor(),
		s_ee_can_now);
}

static void UpdateEERateNeeded(double elapsed)
{
	static double last = 0.0;
	static u64 last_cycle = 0, last_over = 0, last_frames = 0;
	const double passed = elapsed - last;
	if (passed >= 0.0 && passed < 2.0)
		return;
	last = elapsed;
	const double use = s_ee_need_n ? s_ee_need_work / s_ee_need_n : 0.0, speed = PerformanceMetrics::GetSpeed(), hz = GetVerticalFrequency();
	const unsigned vsyncs = s_ee_need_n;
	s_ee_need_n = 0;
	s_ee_need_work = 0.0;
	const u64 cycle = cpuRegs.cycle, over = g_forja_ee_saltados, frames = ForjaGameFrames();
	const double all = cycle > last_cycle ? static_cast<double>(cycle - last_cycle) : 0.0;
	const double waits = all > 0.0 && over >= last_over ? static_cast<double>(over - last_over) / all : 1.0;
	const double fps = frames >= last_frames && vsyncs ? static_cast<double>(frames - last_frames) / vsyncs * hz : 0.0; // at the PS2's own speed
	last_cycle = cycle;
	last_over = over;
	last_frames = frames;
	EENeeded& e = s_ee_needed;
	if (e.drop && !s_video_active && !s_push_active && s_cpu_auto_steps == 0) // 522 in the app; a movie or the CPU automático gives the rate back first
	{
		if (EmuConfig.Speedhacks.EECycleRate == 1)
			s_ee_can_now = std::max(s_ee_can_now, 130);
		EndEERateTry(e, elapsed, "\"60 FPS donde quepa\" is off", 45.0, use, speed);
		e.drop = e.by_frames = false;
		e.top = s_profile.ee_percent_can = 0;
		s_ee_50_any = false;
		return;
	}
	if (e.phase == 1 && EmuConfig.Speedhacks.EECycleRate == 1 && (e.cut || passed < 0.0 || passed > 4.0 || all <= 0.0 || all > passed * 294912000.0 * 1.5))
	{
		EndEERateTry(e, elapsed, "a pause or a state loaded, another try later", 15.0, use, speed); // another scene than the one before the try
		if (e.top > 0) // 523 in the app: the row saved in between was "60 FPS donde quepa", which gives it: UpdateEERateCan goes on from here
			s_ee_50_state = 0;
		return;
	}
	if (passed < 0.0 || passed > 4.0 || all > passed * 294912000.0 * 1.5 || e.top > 0 || e.refused || !EENeededMay()) // a state loaded moves the PS2's clock
		return;
	const double vu = PerformanceMetrics::GetVUThreadUsage() / 100.0, gs = PerformanceMetrics::GetGSThreadUsage() / 100.0, gpu = GameGPUUse();
	const bool playing = !s_video_active && !s_push_active && s_cpu_auto_steps == 0 && !(g_orbis_fg_wanted && g_orbis_fg_engaged && !s_fg_cap) && vsyncs >= 60 &&
						 vu >= 0.08 && fps >= 5.0; // 542: "30 fijos" generates at 20-28 too, and its grid keeps them even
	const int rate = EmuConfig.Speedhacks.EECycleRate;
	if (e.phase == 1)
	{
		if (!playing || rate != 1)
		{
			if (rate == 1)
				EndEERateTry(e, elapsed, "the game stopped drawing, another try later", 15.0, use, speed);
			else // a movie or the settings read again have it elsewhere
			{
				e.cut = false;
				e.phase = e.score = 0;
				e.looks = 0;
				e.wait_until = elapsed + 15.0;
				if (s_video_active && s_video_saved_rate == 1)
					s_video_saved_rate = 0; // the movie took the try's rate as the game's own
				g_forja_ee_percent.store(0, std::memory_order_relaxed);
				s_ee_50_state = -1;
				s_ee_can_now = 100;
			}
			return;
		}
		if (elapsed - e.began < 3.5) // the code made again
			return;
		e.sum_fps += fps;
		e.sum_speed += speed;
		if (++e.n < 3)
			return;
		const double after = e.sum_fps / e.n, held = e.sum_speed / e.n;
		const bool good = after >= e.before * 1.08 && held >= 96.0 && ForjaSkipOverFloor() <= 4;
		ProbeLog("PS2 CPU over 100 %% (512): at %d %% %.1f frames a second against %.1f, speed %.0f %%, skip %d over its floor: %s\n", e.percent, after,
			e.before, held, ForjaSkipOverFloor(), good ? "it stays" : "no");
		if (good)
		{
			e.phase = 0;
			const bool known = s_free_frame.mode == 1 && s_free_frame.count_addr != 0 && ForjaFreeFrameKnown(s_free_frame.count_addr, s_free_frame.code_addr) != 0;
			e.top = e.whole ? 150 : known ? ForjaFreeFrameTop(s_free_frame.count_addr, s_free_frame.code_addr) : 200; // 522: its own if it is known
			s_profile.ee_percent_can = e.top;
			if (e.whole)
				s_profile.ee_can_whole = 1;
			s_ee_50_any = true;
			s_ee_50_state = 0; // UpdateEERateCan goes on from the rate it has
			// 522 in the app: one good try can be luck (the game's own menu, or a small room, in those seconds), and it was kept for good: from the
			// next start without a try only once a second session says the same.
			s_learned.needed = s_learned.needed >= 4 ? (e.whole ? 2 : 1) : (e.whole ? 5 : 4);
			SaveLearnedRates();
			return;
		}
		EndEERateTry(e, elapsed, "it doesn't give more frames", 45.0, use, speed);
		if (++e.tries >= 3)
		{
			e.refused = true;
			s_learned.needed = 3;
			SaveLearnedRates();
		}
		return;
	}
	const bool lacks = playing && rate == 0 && speed >= 98.0 && fps < hz * (s_fg_cap ? 0.47 : 0.94) && // 540: "30 fijos" has enough with half
					   waits < 0.12 && use < 0.95 && vu < 0.85 && gs < 0.85 && gpu < 0.92 &&
					   ForjaSkipOverFloor() <= 4;
	if (!lacks)
	{
		e.score = std::max(e.score - 1, 0);
		if (e.score == 0)
			e.looks = 0;
		return;
	}
	e.fps[e.looks++ % 5] = fps;
	e.score = std::min(e.score + 1, 5);
	if (e.score < 5 || e.looks < 5 || elapsed < e.wait_until)
		return;
	e.before = std::max((e.fps[0] + e.fps[1] + e.fps[2] + e.fps[3] + e.fps[4]) / 5.0,
		(e.fps[(e.looks - 1) % 5] + e.fps[(e.looks - 2) % 5]) / 2.0); // the last two: the place may have changed
	const double times = hz / std::max(e.before, 1.0), most = std::max({use, vu, gs});
	// A frame each two or three refreshes, and nothing in between: all at once, if all of it fits in one (467).
	const bool exact = std::abs(times - 2.0) < 0.06 || std::abs(times - 3.0) < 0.09;
	// 543 in the app: when it is the EE alone that has no room for it, by what the IOP takes there: the IOP to its own thread first, and another look.
	if (!s_fg_cap && exact && e.tries == 0 && use * times > 1.04 && use * times <= 1.25 && std::max(vu, gs) * times <= 1.04 && gpu * times <= 0.97 &&
		ForjaIop::g_modo.load(std::memory_order_relaxed) == 6 && !ForjaIop::g_hace_falta.load(std::memory_order_relaxed))
	{
		ForjaIop::g_hace_falta.store(true, std::memory_order_relaxed);
		ProbeLog("IOP parallel (336): the EE needs it (543): %.1f frames a second of %.0f, EE %.2f: a frame in each refresh may fit without it\n", e.before, hz, use);
		e.score = 0;
		e.looks = 0;
		e.wait_until = elapsed + 8.0;
		return;
	}
	e.whole = !s_fg_cap && exact && e.tries == 0 && most * times <= 1.04 && gpu * times <= 0.97;
	e.percent = e.whole ? 150 : std::clamp(static_cast<int>(100.0 * 0.90 / std::max(most, 0.3)) / 5 * 5, 130, e.tries == 0 ? 180 : 130);
	e.phase = 1;
	e.began = elapsed;
	e.sum_fps = e.sum_speed = 0.0;
	e.n = 0;
	ProbeLog("PS2 CPU over 100 %% (512): the game lacks it (waits %.0f %%, %.1f frames a second of %.0f; EE %.2f, VU1 %.2f, GS %.2f, GPU %.2f): trying %d %%%s\n",
		waits * 100.0, e.before, hz, use, vu, gs, gpu, e.percent, e.whole ? ", a frame in each refresh" : "");
	s_ee_50_state = 1;
	s_ee_can_now = 100;
	SetEERateCan(e.percent, "the game lacks it", use, speed);
}

static void UpdateEERate50(double elapsed)
{
	UpdateFgHeldForRate(elapsed);
	// 441 in the app: nor while the CPU automático has the rate down: it gives the steps back one by one from there, so a step up from here
	// in between would leave the PS2 CPU over what the game asked for (180 %) for the rest of the session.
	if (s_ee_50_state < 0 || s_video_active || s_push_active || s_cpu_auto_steps > 0 || s_ee_needed.phase == 1) // 512: or being tried
	{
		s_ee_can_n = 0; // 406 in the app: a movie's vsyncs don't count
		s_ee_can_work = 0.0;
		return;
	}
	if (s_ee_50_any) // 406 in the app
	{
		UpdateEERateCan(elapsed);
		return;
	}
	static double last_check = 0.0, since = -1.0, changed = 0.0, slow_since = -1.0, rest = 20.0;
	if (elapsed < last_check) // a new game
	{
		since = slow_since = -1.0;
		rest = 20.0;
		changed = elapsed;
	}
	else if (elapsed - last_check < 0.5)
		return;
	last_check = elapsed;
	const double hz = GetVerticalFrequency();
	const bool fifty = s_ee_50_any || (hz > 49.0 && hz < 51.0);
	// 442 in the app: what the rate really is, when a restart put the game's own back or the profile was read again with the faster one on
	// (443: only then, "kept": a player's own 130 % is not ours to turn off).
	if (s_ee_50_state == 1 && EmuConfig.Speedhacks.EECycleRate == 0)
		s_ee_50_state = 0;
	else if (s_ee_50_state == 0 && s_ee_50_kept && EmuConfig.Speedhacks.EECycleRate == 1)
		s_ee_50_state = 1;
	if (fifty != (s_ee_50_state >= 1))
	{
		if (since < 0.0)
			since = elapsed;
		if (elapsed - since < 2.0)
			return;
		since = slow_since = -1.0;
		changed = elapsed;
		SetEERate50(fifty ? 1 : 0, s_ee_50_any ? "the game runs" : "the game's video mode", hz);
		return;
	}
	since = -1.0;
	if (!fifty)
		return;
	const double speed = PerformanceMetrics::GetSpeed();
	const bool drawing_3d = PerformanceMetrics::GetVUThreadUsage() >= 8.0f && PerformanceMetrics::GetInternalFPS() >= 5.0f;
	if (s_ee_50_state == 1)
	{
		if (elapsed - changed >= 60.0)
			rest = 20.0;
		if (speed >= 90.0 || !drawing_3d || elapsed - changed < 10.0)
			slow_since = -1.0;
		else if (slow_since < 0.0)
			slow_since = elapsed;
		else if (elapsed - slow_since >= 6.0)
		{
			slow_since = -1.0;
			changed = elapsed;
			SetEERate50(2, "slow, a rest", hz);
		}
	}
	else if (elapsed - changed >= rest && speed >= 98.0 && drawing_3d)
	{
		rest = std::min(rest * 2.0, 160.0);
		changed = elapsed;
		SetEERate50(1, "another try", hz);
	}
}

static void SetCpuAutoRate(int rate, const char* why, double speed, double busiest)
{
	const int before = EmuConfig.Speedhacks.EECycleRate;
	EmuConfig.Speedhacks.EECycleRate = static_cast<decltype(EmuConfig.Speedhacks.EECycleRate)>(rate);
	ForjaEERateChanged(before); // compilation 128
	ProbeLog("CPU auto: %s at %.0f %% speed (busiest thread %.0f %%): EE rate %d -> %d (game's own %d, floor %d)\n", why, speed,
		busiest, before, rate, s_cpu_auto_base, s_cpu_auto_floor);
}

// Forja SX2 (compilation 47): "Saltar cuadros" on auto. When the GS thread is what holds the game back, the GS leaves frames of
// the game out (GSRendererPS4.cpp, VSync): the game keeps its speed, its music and its moves, with less GS work. Dragon Ball Z
// Budokai Tenkaichi 4 (2026-10-18): ~2,100 draws a frame in its fights, 25 us each for the PS4's CPU, 31 ms a vsync for the GS,
// 48 % speed. Compilation 63: Auto goes through GS_SKIP_STEPS.
static void UpdateGsSkip(double elapsed)
{
	if (s_gs_skip_mode == 0)
		return;
	if (elapsed - s_gs_skip_last_report >= 5.0)
	{
		// Compilation 62: with what VSync did with them: the draws into la pantalla left out, the TV's pictures hidden (a
		// framebuffer holding a frame left out) and shown, and the frames drawn whole because two in a row were all hidden.
		const unsigned skipped = g_forja_gs_skipped_frames.exchange(0, std::memory_order_relaxed);
		const unsigned draws = g_forja_gs_skip_stats[0].exchange(0, std::memory_order_relaxed);
		const unsigned hidden = g_forja_gs_skip_stats[1].exchange(0, std::memory_order_relaxed);
		const unsigned shown = g_forja_gs_skip_stats[2].exchange(0, std::memory_order_relaxed);
		const unsigned forced = g_forja_gs_skip_stats[3].exchange(0, std::memory_order_relaxed);
		// Forja 1.06: and its guard's (ForjaSkipGuard.h): frames left out that showed on the TV, and the vsyncs it kept it paused.
		const unsigned unmasked = g_forja_gs_skip_stats[4].exchange(0, std::memory_order_relaxed);
		const unsigned paused = g_forja_gs_skip_stats[5].exchange(0, std::memory_order_relaxed);
		ForjaSession::AddSkip(skipped, unmasked); // Forja 1.06
		if (skipped || draws || hidden || paused)
			ProbeLog("GS skip: %u frames of the game not drawn in the last %.0f s (%u draws into la pantalla left out; TV "
					 "pictures %u hidden, %u shown; %u frames drawn whole by force; %u shown though left out, paused %u vsyncs)\n",
				skipped, elapsed - s_gs_skip_last_report, draws, hidden, shown, forced, unmasked, paused);
		s_gs_skip_last_report = elapsed;
		// Compilation 76: Auto on, a report outside a movie (Saltar cuadros is paused in one) while the game draws and the GS
		// works (a loading screen, black or still, has nothing to leave out either).
		if (s_gs_skip_on_since >= 0.0 && !s_video_active && PerformanceMetrics::GetInternalFPS() >= 5.0f &&
			PerformanceMetrics::GetGSThreadUsage() >= 50.0)
		{
			s_gs_skip_reports_on++;
			if (skipped || draws || hidden || paused)
				s_gs_skip_left_any = true;
		}
	}
	// Compilation 105: "Al vuelo" leaves out as few frames as the speed needs. "Behind" alone was true in nearly every frame of a game at 30 FPS, where
	// a frame is two vsyncs: Dragon Ball Z BT4 left out 45 % of its frames with the GS at 76 %, ~17 new pictures a second and holes of 70-80 ms, where
	// without it it ran at 84 % with 25 and holes of 42 (Joseph, 2026-11-01: "el saltar cuadros fallaba demasiado").
	if (s_gs_skip_mode == 5 && !s_video_active)
	{
		static double s_lag_last = 0.0, s_lag_logged = 0.0;
		if (elapsed - s_lag_last >= 1.0)
		{
			s_lag_last = elapsed;
			const double speed = PerformanceMetrics::GetSpeed();
			const unsigned before = g_forja_gs_skip_lag_percent.load(std::memory_order_relaxed);
			// Compilation 140: nothing while the director holds it (it would climb to 66 % meanwhile and leave many frames out at once)
			// or while frame generation makes frames (frames left out make the game's frames uneven, which it waits out: the old Auto's
			// rule, from Forja 1.06 and compilation 76).
			if (g_orbis_fg_engaged)
				s_fg_engaged_seen = elapsed;
			const bool held = !g_forja_gs_skip_director.load(std::memory_order_relaxed) ||
							  (g_orbis_fg_wanted && !g_orbis_fg_gave_up && elapsed - s_fg_engaged_seen < 2.0);
			const unsigned percent = held ? 0u : speed < 97.0 ? std::min(before + 5u, 66u) : speed >= 99.5 ? (before >= 5u ? before - 5u : 0u) : before;
			g_forja_gs_skip_lag_percent.store(percent, std::memory_order_relaxed);
			if (percent != before && elapsed - s_lag_logged >= 5.0)
			{
				s_lag_logged = elapsed;
				ProbeLog("GS skip on the fly: at most %u %% of the frames (speed %.0f %%)\n", percent, speed);
			}
		}
	}
	// Compilation 140: the old Auto (47-76, one in 8 up to one in 2 on 2 s averages) removed; Al vuelo above.
}

static void UpdateCpuAuto(double elapsed)
{
	if (s_video_active || s_push_active) // compilation 132: "Empujón de cuadros" has the rate for two seconds
	{
		s_cpu_auto_slow_checks = s_cpu_auto_room_checks = s_cpu_auto_quick_checks = 0;
		s_cpu_auto_making_since = -1.0;
		return;
	}
	const int rate = EmuConfig.Speedhacks.EECycleRate;
	// 442 in the app: the settings were read again under it ("Reiniciar juego", another program of the same game) and the rate is the game's own
	// one again: the steps it had taken down are gone. Giving them back from there ended over what the game asked for (130 or 180 %).
	if (s_cpu_auto_steps > 0 && rate != s_cpu_auto_base - s_cpu_auto_steps)
		s_cpu_auto_steps = 0;
	// 228 in the app, "Generación primero" (Joseph, 2026-11-29: "probemos los 30 con generados"). The 227 in Shadow of the Colossus'
	// heavy view: with the PS2 CPU at 36 % frame generation held 88 % of the time (14.7 + 14.7 pictures a second, 95-99 % speed), and
	// at 50 % it cost 11 points and gave itself up (the 226). With frame generation on: no step up (it would bring back the CPU where
	// generating costs speed), and when the generated frames pause because the game slowed, a step down at once; that pause then
	// doesn't count towards giving up (OrbisFrameGenPacing.h). With frame generation off, the CPU automático as before (Shadow: 60 %, 19.6
	// real frames a second). vm-fg-cpu-libre turns it off.
	// Only where the generated frames have room (a 60 fps game at 60 Hz never gets one): they had it in the last 60 s, pauses included.
	if (g_orbis_fg_engaged)
		s_fg_engaged_seen = elapsed;
	const bool fg_hold = s_fg_cpu_first && g_orbis_fg_wanted && !g_orbis_fg_gave_up && elapsed - s_fg_engaged_seen < 60.0;
	// 229 in the app: a step down for the generated frames only with a thread at its limit (88 % or more). The 228 on the console: God of
	// War II went 100 -> 75 -> 60 -> 50 % at each pause with its busiest thread at 65-72 % (and Need for Speed at 64-83 %), so a lower CPU
	// only took cycles from the game (70-100 % speed); with Shadow's heavy view (CPU 36 %) the threads were at the top, as the rule meant.
	const double fg_busiest = std::max({PerformanceMetrics::GetCPUThreadUsage(), static_cast<double>(PerformanceMetrics::GetVUThreadUsage()),
		static_cast<double>(PerformanceMetrics::GetGSThreadUsage())});
	// 231 in the app: or once the CPU automático has taken this game's CPU down already (Shadow of the Colossus: 130 -> 31-50 %, where the
	// 227 and the 228 held the generated frames at 31-36 %, with its threads at 44-68 %); a game still at its own rate (God of War II at
	// 100 %) only with a thread at its limit.
	const bool fg_at_limit = fg_busiest >= 88.0 || s_cpu_auto_steps > 0;
	g_forja_fg_cpu_can_lower.store(fg_hold && fg_at_limit && s_cpu_auto_floor != 0 && rate > s_cpu_auto_floor && !s_video_active &&
		!s_push_active, std::memory_order_relaxed);
	// Turned off, or a higher floor picked in the menu: back to the game's rate, or to the new floor.
	if (s_cpu_auto_steps > 0 && (s_cpu_auto_floor == 0 || rate < s_cpu_auto_floor))
	{
		const int target = s_cpu_auto_floor == 0 ? s_cpu_auto_base : std::min(s_cpu_auto_floor, s_cpu_auto_base);
		s_cpu_auto_steps = s_cpu_auto_base - target;
		SetCpuAutoRate(target, s_cpu_auto_floor == 0 ? "turned off" : "new floor", PerformanceMetrics::GetSpeed(), 0.0);
		s_cpu_auto_last_change = elapsed;
		return;
	}
	if (s_cpu_auto_floor == 0)
		return;
	if (elapsed - s_cpu_auto_last_check < 0.5)
		return;
	s_cpu_auto_last_check = elapsed;
	if (s_cpu_auto_steps == 0)
		s_cpu_auto_base = rate;
	// 512 in the app: what UpdateEERateNeeded gave comes down first, by its own rule (UpdateEERateCan): one hand at a time.
	// 733: and what "de golpe" gave, on a console at 1.6 GHz (with the other the profiles that ask for it have the CPU automático off).
	if (s_cpu_auto_steps == 0 && (s_ee_needed.phase == 1 || ((s_ee_needed.top > 0 || (s_whole_slow && s_profile.ee_can_whole == 1 && s_ee_50_any)) &&
									 s_ee_50_state >= 0 && s_ee_can_now > 100)))
	{
		s_cpu_auto_making_since = -1.0;
		s_cpu_auto_slow_checks = s_cpu_auto_room_checks = s_cpu_auto_good_checks = s_cpu_auto_quick_checks = 0;
		return;
	}
	// Compilation 130: "CPU al vuelo". Shadow of the Colossus' heavy view (2026-11-09, the 129): turning the camera to "that place"
	// doubles the draws a frame (3,581 against 1,358) and the GS holds it back at 89 %; there a lower PS2 CPU keeps the frames (the GS
	// decides them) and brings the speed back, while in the light view it would take frames away. So with every change free, the CPU
	// automático follows the view: down after 1 s slow, up after 1 s with room, one change a second at most, no 60 s calm, no tries up.
	// The audit (2026-11-09) against Shadow's session: in its heaviest view the game makes its frames at a nearly fixed pace (3-4
	// refreshes), so a lower CPU barely helps there (44 -> 36 % with the cycle skip at 4: 39-57 -> 49-71 % speed); it helps where the frames
	// follow the CPU (Bully, whose frames barely grow with it: a lower CPU is speed for free). herramientas/simulaciones/simular_tres_juegos.py.
	// Compilation 140: the fast mode of the compilation 130 ("CPU al vuelo": a change a second with "CPU sin tirones") removed. "Salto de
	// ciclo: Al vuelo" does that work without changing the CPU, and every change of the CPU rewrites the translated code (the suspect of
	// Need for Speed's stops). The CPU automático is the last resort: 6 s between changes, and with Al vuelo only at its top (139).
	const double speed = PerformanceMetrics::GetSpeed();
	const double busiest = std::max({PerformanceMetrics::GetCPUThreadUsage(), static_cast<double>(PerformanceMetrics::GetVUThreadUsage()),
		static_cast<double>(PerformanceMetrics::GetGSThreadUsage())});
	// Compilation 122 ("CPU automático vuelve a subir", [Forja] CpuAutoSube; Joseph, 2026-11-07, Shadow of the Colossus: 57 -> 44 % in a
	// cave and never back up in the open air). The room below assumes the whole busiest thread grows with the rate, and with the EE at
	// 85-92 % that never happens (in Bully ~75-80 % of it doesn't grow, simular_techos_cpu.py). With the row on:
	// - slow is under 95 % (92 until now): with tries up and 92, the speed stayed lower (Bully 12.5 FPS but 69 % of the time at 95 % or more);
	// - with the cycle skip's Auto on, the CPU comes down only when the skip can't help (at its top or blocked): a skip changes with no hitch;
	// - a try up: 20 s at 97 % or more, with the skip's Auto (if on) at the game's factory value, one step up, to the rate the player chose at
	//   most. Down again within 30 s: no try for 60 s, doubled with each failed try up to 300; a try that held 120 s brings the wait back to 60.
	// herramientas/simulaciones/simular_automaticos_escenas.py, 57 % chosen, with "Salto Auto afinado": Bully 11.4 -> 12.2 FPS (74 -> 73 % of
	// the time at 95 % or more), Shadow 13.1 -> 13.5 FPS (79 -> 74 %); a hitch every ~2 minutes in Bully.
	// Compilation 139: slow counts only with the game drawing in 3D. Shadow of the Colossus (2026-11-17, the 138) went 100 -> 80 % in its
	// loading screen at 73 % speed with every thread at 9 %: a load is not a reason to take the CPU down, and the game then ran with less.
	const bool drawing_3d = PerformanceMetrics::GetVUThreadUsage() >= 8.0f && PerformanceMetrics::GetInternalFPS() >= 5.0f;
	// 732: and not while the app makes the game's code (a start, a saved state, a new zone)
#if defined(PCSX2_PS4_VM_BOOT_JIT)
	const u32 blocks = g_orbis_rec_compiles.load(std::memory_order_relaxed);
#else
	const u32 blocks = 0;
#endif
	const bool making = blocks - s_cpu_auto_seen_blocks >= 200u && !s_cpu_auto_before;
	s_cpu_auto_seen_blocks = blocks;
	// The 30 s go on through a breath: a game that makes code in bursts is slow for good too. Ten seconds without, or the menu open, and they start again.
	if (elapsed < s_cpu_auto_last_making || elapsed - s_cpu_auto_last_making >= 10.0)
		s_cpu_auto_making_since = -1.0;
	if (making)
	{
		if (s_cpu_auto_making_since < 0.0)
			s_cpu_auto_making_since = elapsed;
		s_cpu_auto_last_making = elapsed;
	}
	// And the 6 s after it: with a saved state loaded, the memory cards go back in and the IOP is in the EE's thread until the game has read them (Shadow
	// of the Colossus, 2027-01-02, without Boost: a step down 4 s after each load, and up to 25 s to give it back).
	const bool ours = s_cpu_auto_making_since >= 0.0 && elapsed - s_cpu_auto_last_making < 6.0 && elapsed - s_cpu_auto_making_since < 30.0;
	// 733: a game of "de golpe" with a frame in (almost) each refresh at 90 % of speed or more stays so: 46.6 frames a second at 93 % with the VU1
	// full, against 25 at 100 % one step down (Shadow of the Colossus, slot 4, 2027-01-02, without Boost).
	const bool most_frames = s_whole_slow && s_profile.ee_can_whole == 1 && speed >= 90.0 && PerformanceMetrics::GetInternalFPS() >= GetVerticalFrequency() * 0.8;
	s_cpu_auto_slow_checks = (speed < (s_cpu_auto_up ? 95.0 : 92.0) && drawing_3d && !ours && !most_frames) ? s_cpu_auto_slow_checks + 1 : 0;
	// Compilation 125 (Downhill Domination, 2026-11-08: 38 changes of the CPU in an hour, between 44 and 100 %, each one a reset of the EE
	// recompiler and a hitch): a loading screen or a menu has every thread nearly idle (busiest 20-42 %), the room looked enormous, the CPU went
	// up and the race brought it down again. Room counts only with the game drawing in 3D (the VU1 at work) and not within 60 s of a step down.
	const bool in_game_3d = PerformanceMetrics::GetVUThreadUsage() >= 8.0f && PerformanceMetrics::GetInternalFPS() >= 5.0f;
	const bool calm = elapsed - s_cpu_auto_last_down >= 60.0;
	// 231 in the app: no room while generating, as in the 228. The 229 let it count, and in the 230 Shadow of the Colossus went 31 -> 36 %
	// with room (busiest thread 68 %) and twenty seconds later, in the heavy place, ran at 53 % with the generated frames, which then
	// gave themselves up for the game. God of War II no longer goes down for them at its own rate (above), so it isn't kept down either.
	const bool room = s_cpu_auto_steps > 0 && speed >= 98.0 && in_game_3d && calm && !fg_hold &&
					  (EmuConfig.Speedhacks.EECycleSkipAuto < 2 || s_skip_auto_at_factory) && // compilation 131: "Salto al vuelo" comes down first
					  busiest * EERatePercent(rate + 1) / EERatePercent(rate) < 90.0;
	s_cpu_auto_room_checks = room ? s_cpu_auto_room_checks + 1 : 0;
	// 732: a step down that wasn't needed (4 s at full speed, and the whole busiest thread would still fit) doesn't wait for the calm. It is the mean
	// of the 4 s that has to fit: look by look the use goes from 50 to 67 % with the same scene (Shadow of the Colossus, slot 1, without Boost,
	// 2027-01-02: eight in a row under the line never came, and the CPU stayed a step down at 30 frames a second with half of it free).
	const bool quick = !s_cpu_auto_before && s_cpu_auto_steps > 0 && speed >= 98.0 && in_game_3d && !fg_hold && elapsed >= s_cpu_auto_no_quick_until &&
	                   (EmuConfig.Speedhacks.EECycleSkipAuto < 2 || s_skip_auto_at_factory);
	s_cpu_auto_quick_sum = (quick && s_cpu_auto_quick_checks ? s_cpu_auto_quick_sum : 0.0) + busiest * EERatePercent(rate + 1) / EERatePercent(rate);
	s_cpu_auto_quick_checks = quick ? s_cpu_auto_quick_checks + 1 : 0;
	if (s_cpu_auto_quick_checks >= 8 && s_cpu_auto_quick_sum >= 88.0 * s_cpu_auto_quick_checks) // not yet: the older half goes
	{
		s_cpu_auto_quick_sum *= 4.0 / s_cpu_auto_quick_checks;
		s_cpu_auto_quick_checks = 4;
	}
	s_cpu_auto_good_checks = speed >= 97.0 ? s_cpu_auto_good_checks + 1 : 0;
	const bool skip_auto = EmuConfig.Speedhacks.EECycleSkipAuto;
	if (s_cpu_auto_probe_at > 0.0 && elapsed - s_cpu_auto_probe_at >= 120.0)
	{
		s_cpu_auto_probe_wait = 60.0;
		s_cpu_auto_probe_at = -1000.0;
	}
	// Compilation 125: one try at a time (Downhill went 57 -> 80 -> 100 % in 56 s, three tries before the first was judged): the next try waits
	// until the last one held 120 s, and none in a loading screen or a menu, nor within 60 s of a step down.
	const bool probe = !fg_hold && s_cpu_auto_up && s_cpu_auto_steps > 0 && s_cpu_auto_good_checks >= 40 && elapsed >= s_cpu_auto_no_probe_until &&
					   (!skip_auto || s_skip_auto_at_factory) && s_cpu_auto_probe_at < 0.0 && in_game_3d && calm;
	// 228 in the app: the generated frames paused because the game slowed: a step down now (2 s after the last change at least).
	if (g_forja_fg_lower_request.exchange(false, std::memory_order_relaxed) && !ours && fg_hold && (busiest >= 88.0 || s_cpu_auto_steps > 0) &&
		rate > s_cpu_auto_floor && elapsed - s_cpu_auto_last_change >= 2.0) // 229/231 in the app: a thread at its limit or the CPU down already
	{
		s_cpu_auto_probe_at = -1000.0;
		s_cpu_auto_last_down = elapsed;
		s_cpu_auto_steps += 1;
		SetCpuAutoRate(rate - 1, "frame generation was costing speed (228: generation first)", speed, busiest);
		s_cpu_auto_last_change = elapsed;
		s_cpu_auto_slow_checks = s_cpu_auto_room_checks = s_cpu_auto_good_checks = s_cpu_auto_quick_checks = 0;
		return;
	}
	if (elapsed - s_cpu_auto_last_change < 6.0)
		return;
	if (s_cpu_auto_slow_checks >= 6u && rate > s_cpu_auto_floor && (!s_cpu_auto_up || !skip_auto || !s_skip_auto_can_help))
	{
		if (s_cpu_auto_up && elapsed - s_cpu_auto_probe_at < 30.0)
		{
			s_cpu_auto_no_probe_until = elapsed + s_cpu_auto_probe_wait;
			ProbeLog("CPU auto: the try up didn't hold; no other for %.0f s\n", s_cpu_auto_probe_wait);
			s_cpu_auto_probe_wait = std::min(s_cpu_auto_probe_wait * 2.0, 300.0);
		}
		s_cpu_auto_probe_at = -1000.0;
		s_cpu_auto_last_down = elapsed; // compilation 125: no step up for 60 s
		if (elapsed - s_cpu_auto_quick_at < 60.0) // 732: it was the game after all
			s_cpu_auto_no_quick_until = elapsed + 300.0;
		// Compilation 87: as far down as the speed says, up to 4 steps at once. Each change resets the EE's recompiler: a
		// hitch of 100-600 ms, and then every block of the game compiled again. FIFA Street 2 (report F-3420, another
		// player's PS4, 2026-10-25) started at 300 % (its PCSX2 database entry) and 13 % speed; one step every 6-10 s took 11
		// changes and 2 minutes to get to 31 %, with 105 hitches. Less work a second goes with fewer cycles, so the rate that
		// would reach ~95 % is about this one times the speed.
		const double wanted = EERatePercent(rate) * std::max(speed, 1.0) / 95.0;
		int next = rate - 1;
		// Compilation 132: with "Salto al vuelo" one step at a time. Shadow of the Colossus (2026-11-13, the 131): in the same second
		// the skip went 5 -> 8 and the CPU 36 -> 27 %, both on one slow reading, and the CPU took a minute to come back (8-15 FPS with
		// every thread under 65 %).
		while (next > s_cpu_auto_floor && rate - next < (EmuConfig.Speedhacks.EECycleSkipAuto >= 2 ? 1 : 4) && EERatePercent(next) > wanted)
			next--;
		s_cpu_auto_steps += rate - next;
		SetCpuAutoRate(next, rate - next > 1 ? "slow, several steps at once" : "slow", speed, busiest);
	}
	else if (s_cpu_auto_room_checks >= 16u || s_cpu_auto_quick_checks >= 8u || probe)
	{
		const bool at_once = s_cpu_auto_room_checks < 16 && s_cpu_auto_quick_checks >= 8;
		s_cpu_auto_steps--;
		if (at_once)
			s_cpu_auto_quick_at = elapsed;
		else if (probe && s_cpu_auto_room_checks < 16)
			s_cpu_auto_probe_at = elapsed;
		SetCpuAutoRate(rate + 1, at_once ? "the step down wasn't needed (732)" : s_cpu_auto_room_checks >= 16 ? "room" : "a try up (20 s at full speed)", speed,
			busiest);
	}
	else
		return;
	s_cpu_auto_last_change = elapsed;
	s_cpu_auto_slow_checks = s_cpu_auto_room_checks = s_cpu_auto_good_checks = s_cpu_auto_quick_checks = 0;
}

// Compilation 131: "Salto de ciclo: Al vuelo" (EECycleSkipAuto = 2), the row's value after Auto, chosen by hand. A change of the skip
// costs nothing (MTVU.cpp reads it at every VU1 program). The 131 and the 132 decided every half second, on PerformanceMetrics' speed
// (itself a mean of the last half second), after two slow readings and with a second between changes: 1 to 2.5 s to react, and as much
// again to finish a climb (Joseph, 2026-11-14: "tarda bastante ... quiero que sea directo").
// Compilation 135: it decides at every vsync (ForjaSkipInstantVsync, called by VMManager::Internal::Throttle on the EE thread, the same
// thread as this file's loop). The idea, from herramientas/simulaciones/simular_salto_inmediato.py: when one part of the emulator is at its
// limit (God of War II's VU1, Shadow's GS in its heavy view, Bully's EE), the frames that reach the screen are what that part can make. The
// skip only decides whether the game wants more than that and runs in slow motion, or wants just that and runs at full speed with the same
// frames, or less and loses frames. So the right skip, at once, gives full speed with the same frames. Each vsync:
//   u = the EE's work since the last vsync (without the limiter's sleep) / the vsync's time (20 ms PAL). Over 1, that vsync ran late.
//   With the median of the last 7 (a lone hitch doesn't count):
//   - over 1.00: up at once to what the model asks for u = 0.97 (16 sixteenths at once at most), then 3 vsyncs to see it;
//   - under 0.91 for 12 vsyncs (0.24 s): down to what the model allows for u = 0.94 (8 sixteenths at most); a step down that is over 1
//     again within 10 vsyncs goes back, and no step down for 0.5 s (doubled up to 4 s, back to 0.5 after 10 s without one);
//   - the model: u changes with the load (1 + 0.177 quarters) to the power -e, and e is learnt from each change (6 vsyncs after it).
//   In sixteenths (g_forja_skip16), from the game's factory value to 12 quarters. Nothing in a movie or during "Empujón de cuadros"; a
//   vsync of more than 10 times its time (a pause, a load) starts over.
// Simulated (10 minutes of scenes that change at once, with dips of ~1 s and the hitches of the 133's sessions), against the 132's rules:
// slow motion God of War II 15.5 -> 4.3 %, Shadow 17.4 -> 4.9 %, Bully 8.4 -> 3.6 %, back to full speed in 0.2-0.4 s, with the frames 1 to
// 5 % under the best this console can give (the right skip known at once: slow motion 3.7, 4.7, 3.6 %). What is left are the hitches,
// which no skip can fix. afinar_salto_inmediato.py chose the thresholds.
// Compilation 137: "Al vuelo por atraso". The 136 on the console (2026-11-14: God of War II, Shadow and Need for Speed, CPU 57-100 %) kept
// the skip at ~2 whole skips on average (1.81-2.08) with the EE's mean use at 0.79-0.89 (room to spare), 15-22 % of the vsyncs late and
// ~60 changes a minute; God of War II at CPU 100 % went from 98.7 % and 37.0 FPS (the 1.07) to 100 % and 32.2 FPS, nothing at its limit
// (Joseph: "ya va más rápido, pero los FPS cayeron bastante, en casi todos los juegos"). The 136 went up when the MEDIAN of the last 7
// vsyncs was over 1. But a late vsync is not slow motion: the limiter (VMManager::Internal::Throttle) carries the delay into the next
// vsync and only loses time when the delay adds up to a whole vsync. With frames of 1-2 vsyncs, half the vsyncs of a stretch can be late
// without losing anything. So this file keeps the limiter's own delay, vsync by vsync:
//   delay = max(0, delay + u - 1); over 1, those whole vsyncs are lost (real slow motion) and the fraction stays.
//   - up only when vsyncs were lost to the added-up delay (not to a lone hitch, u > 2.5) in the last half second, or the delay stayed over
//     0.6 of a vsync for 6 vsyncs: to what the model asks for a mean use (of the last 25 vsyncs) of 0.95, 1 to 8 sixteenths; then 6 vsyncs;
//   - down when nothing was lost for a second, the delay is under 0.3 and the mean use under 0.88: to what the model allows for
//     0.94, 4 sixteenths at most; a step down that loses vsyncs within half a second goes back, and the next waits 0.5 s
//     (doubled up to 4 s, 0.5 again after 10 s without one). The model's exponent is 0.35 (the 136's learnt one swung 0.37-1.00).
// Simulated (herramientas/simulaciones/simular_al_vuelo_atraso.py, 10 minutes, the 136's per-vsync spread): God of War II 99.6 % and 32.6 FPS (136: 99.7 %, 30.8; no skip: 98.8 %, 33.1), Shadow 99.3 % and 17.8 (136: 99.6 %, 16.7), Need for Speed 99.4 % and 22.4 (136: 99.7 %, 20.8); 17-32 changes a minute (136: 76-87).
static bool s_skip_instant_on = false;
static int s_skip16_floor = 0;
// Compilation 139 (the 138 on the console, 2026-11-17: ~20 ups and 35-49 downs a minute, 8-11 of them back, where the simulation said
// 17-32 changes): down only under a mean use of 0.85 (was 0.88) and after 2 s without a vsync lost (was 1 s).
// Compilation 140 (herramientas/simulaciones/simular_con_traza.py, the console's own traces of the 139: Guitar Hero III and Need for
// Speed replayed to the console's own skip and changes): down under 0.82 after 3 s without a vsync lost. Guitar Hero 41 -> 31 changes a
// minute, Need for Speed 44 -> 39, the same speed and fewer vsyncs lost, -0.1 to -0.3 % frames.
// Compilation 141 (the 140's traces too, 8 in all): the 3 s are what calm it; the 0.82 only held the skip higher (God of War II -1.2 %
// frames). Down under 0.85 again after the 3 s: the 139's frames with 7 % fewer changes.
static constexpr double SI_UP_TARGET = 0.95, SI_DOWN_BELOW = 0.85, SI_DOWN_TARGET = 0.94, SI_DEBT_HIGH = 0.6, SI_E = 0.35, SI_LOOSE_FULL = 0.80;
static constexpr int SI_MAX_UP = 8, SI_MAX_DOWN = 4;
static struct
{
	int value = 0;
	double us[25] = {};
	unsigned count = 0, next = 0, wait = 0, highs = 0;
	double debt = 0.0;
	u64 n = 0, lost_at[16] = {}; // vsyncs (n) when vsyncs were lost to the added-up delay, the last 16 (140: 3 s of them)
	unsigned lost_next = 0;
	int down_from = -1;
	u64 last_down = 0, no_down_until = 0, down_wait = 50; // compilation 139: 0.5 -> 1 s after a step down that did not hold
	u64 last_long = 0; // compilation 139: the last vsync over 2.5 (a hitch alone, or the scene's pace when they come close together)
	u32 time_at[49] = {}; // compilation 139: vsyncs at each value, for "Al vuelo con memoria"
	// for the 5 s line
	unsigned ups = 0, downs = 0, backs = 0, vsyncs = 0, late = 0, lost = 0, hitches = 0;
	int low_seen = 1000, high_seen = -1;
	double u_sum = 0.0;
	// 146 in the app, "Al vuelo cuida los cuadros": the game's frames and the lost vsyncs, added up, at each of the last 64 vsyncs; the
	// step up being watched (from what value, at which vsync, frames and lost vsyncs in the 50 before); and the ceiling it left.
	u64 frames_at[64] = {}, lost_at_n[64] = {}, lost_total = 0;
	int watch_from = -1, ceiling = 48;
	u64 watch_n = 0, watch_frames = 0, watch_lost = 0, ceiling_until = 0;
	unsigned guards = 0;
	// 154 in the app, "Techo del salto": until which vsync the ceiling is lifted (0: not lifted); for the 5 s line, the vsyncs at it
	// and the lifts.
	u64 techo_lifted_until = 0;
	unsigned techo_at = 0, techo_lifts = 0;
	unsigned techo_lift_count = 0; // in this game (each lift twice as long; the sixth turns the ceiling off)
	// 164 in the app: until which vsync lost vsyncs don't lift the ceiling (after a state load, after it comes back down), and the vsync of
	// the last lift (a minute without one starts the count again).
	u64 techo_grace_until = 0, techo_last_lift_n = 0;
	// 272 in the app, "Salto que baja solo": the probe being watched (from what value, at which vsync), when the next may come and how
	// long it waits after one that lost vsyncs; each A/B side's own skip (-1: none yet) and the side now; for the 5 s line.
	int probe_from = -1;
	u64 probe_n = 0, probe_next = 0, probe_wait = 300; // 276 in the app: 300 (was 600)
	int side_value[2] = {-1, -1}, side = -1;
	u64 side_n[2] = {}, side_wait[2] = {300, 300}, side_next[2] = {}; // 274 in the app: each side's own clock (its vsyncs), wait and next probe
	unsigned probes = 0, probe_held = 0, probe_backs = 0;
	unsigned out_count = 0, out_comp = 0, out_disc = 0; // 277 in the app: vsyncs out of the count, for the 5 s line
} s_si;
// 164 in the app: a state was loaded (the menu's load, or its undo); the vsync handler starts the ceiling's grace from it.
static std::atomic<bool> s_forja_techo_load_grace{false};

// 154 in the app: the most Al vuelo may go up to now (48: no ceiling, or lifted).
static int ForjaSkipTecho()
{
	return (s_skip_techo16 < 48 && s_si.techo_lifted_until == 0) ? s_skip_techo16 : 48;
}

extern std::atomic<u64> g_forja_frames_reg, g_forja_frames_blit; // pcsx2/PerformanceMetrics.cpp (GS thread)

static void ForjaSkipInstantSet(int value16)
{
	s_si.value = std::clamp(value16, s_skip16_floor, 48);
	g_forja_skip16.store(s_si.value, std::memory_order_relaxed);
	const int quarters = (s_si.value + 2) / 4; // what the row shows and the CPU automático reads
	EmuConfig.Speedhacks.EECycleSkip = static_cast<u8>(quarters / 4);
	EmuConfig.Speedhacks.EECycleSkipQuarters = static_cast<u8>(quarters % 4);
	s_si.low_seen = std::min(s_si.low_seen, s_si.value);
	s_si.high_seen = std::max(s_si.high_seen, s_si.value);
}

static void ForjaSkipInstantReset()
{
	s_si.count = s_si.next = s_si.wait = s_si.highs = 0;
	s_si.debt = 0.0;
	s_si.down_from = -1;
	std::fill(std::begin(s_si.lost_at), std::end(s_si.lost_at), 0);
	s_si.watch_from = -1; // 146 in the app: a pause or a load in the middle is not the step's doing
	s_si.probe_from = -1; // 272 in the app: nor the probe's
}

// Compilation 139: the trace of the last minute's vsyncs (the use, the limiter's delay, the skip), written when the menu opens to
// /data/ForjaSX2/logs/traza-al-vuelo-<SERIAL>.csv: herramientas/simulaciones/simular_al_vuelo_atraso.py takes the console's own spread from
// it (the 138's churn was 55-70 changes a minute where the simulation said 17-32: its spread was made up).
static struct
{
	u16 use[3000] = {}, debt[3000] = {};
	u8 skip[3000] = {};
	unsigned next = 0, count = 0;
} s_trace;

static void ForjaSkipTraceNote(double u, double debt, int skip16)
{
	s_trace.use[s_trace.next] = static_cast<u16>(std::clamp(u * 1000.0, 0.0, 65535.0));
	s_trace.debt[s_trace.next] = static_cast<u16>(std::clamp(debt * 1000.0, 0.0, 65535.0));
	s_trace.skip[s_trace.next] = static_cast<u8>(std::clamp(skip16, 0, 255));
	s_trace.next = (s_trace.next + 1) % 3000;
	s_trace.count = std::min(s_trace.count + 1, 3000u);
}

static void ForjaSkipTraceDump()
{
	const std::string serial = VMManager::GetDiscSerial();
	if (s_trace.count < 500 || serial.empty())
		return;
	char path[200];
	std::snprintf(path, sizeof(path), "/data/ForjaSX2/logs/traza-al-vuelo-%s.csv", Path::SanitizeFileName(serial).c_str());
	const std::string tmp = std::string(path) + ".tmp";
	std::FILE* f = std::fopen(tmp.c_str(), "w");
	if (!f)
		return;
	std::fprintf(f, "uso,atraso,salto16\n");
	const unsigned first = (s_trace.next + 3000 - s_trace.count) % 3000;
	for (unsigned k = 0; k < s_trace.count; k++)
	{
		const unsigned i = (first + k) % 3000;
		std::fprintf(f, "%.3f,%.3f,%u\n", s_trace.use[i] / 1000.0, s_trace.debt[i] / 1000.0, static_cast<unsigned>(s_trace.skip[i]));
	}
	const bool ok = std::fclose(f) == 0;
	if (ok && std::rename(tmp.c_str(), path) == 0)
		ProbeLog("Cycle skip al vuelo: the last %u vsyncs written to %s\n", s_trace.count, path);
	else
		std::remove(tmp.c_str());
	s_trace.count = s_trace.next = 0;
}

// Vsyncs lost to the added-up delay within the last `window` vsyncs.
static unsigned ForjaSkipInstantLostWithin(u64 window)
{
	unsigned count = 0;
	for (const u64 at : s_si.lost_at)
		count += (at != 0 && s_si.n - at < window) ? 1u : 0u;
	return count;
}

// Compilation 137: "Público al vuelo" ([Forja] PublicoCada = 99), for every game whose crowd is drawn in software (the GameDB's
// GSC_GuitarHero: the Guitar Hero games). One in 8 fixed (Guitar Hero III's factory value) keeps the speed but the crowd moves 6 times
// a second (Joseph, 2026-11-14: "se atoran los miembros del fondo"); every pass costs the GS 21.5 ms a frame against 19.8 (the 1.07's
// session) and slows the song where the GS is at its limit. With the median of the last 7 vsyncs' load (u, the same g_forja_vsync_load):
//   over 0.98: half as often (down to one in 4, never 8), before "Al vuelo" of the cycle skip has to step in at 1.00;
//   under 0.93 for 8 vsyncs: twice as often (up to every pass); 3 vsyncs to see each change;
//   a step to more passes that is over 0.98 again within 0.3 s goes back, and the next waits 0.5 s (doubled up to 4 s, 0.5 again
//   after 10 s without one).
// Simulated (simular_sin_parpadeo.py, 10-minute songs, with the 136's cycle skip al vuelo on the same measure): the crowd up to date
// in 87-89 % of the passes (one in 8: 12.5 %), 48.5 game frames a second (one in 8: 48.6; every pass: 48.1), no slow motion.
static struct
{
	unsigned wait = 0, low = 0, down_from = 0;
	double clock = 0.0, no_down_until = 0.0, down_wait = 0.5, last_down = -100.0, last_line = 0.0;
	unsigned vsyncs = 0, passes[3] = {}, ups = 0, downs = 0, backs = 0; // for the 5 s line: vsyncs at 1, 2 and 4
} s_ca;

static void ForjaCrowdVsync(double m, double budget_ms, unsigned filled) // compilation 137: m is the mean of the last 12 vsyncs
{
	if (!s_crowd_auto || s_video_active || budget_ms < 1.0)
		return;
	unsigned every = std::clamp(g_forja_crowd_every.load(std::memory_order_relaxed), 1u, 4u);
	const auto set = [&every](unsigned next) {
		every = next;
		g_forja_crowd_every.store(next, std::memory_order_relaxed);
	};
	s_ca.clock += budget_ms / 1000.0;
	s_ca.vsyncs++;
	s_ca.passes[every >= 4 ? 2 : every >= 2 ? 1 : 0]++;
	if (s_ca.clock - s_ca.last_line >= 5.0)
	{
		s_ca.last_line = s_ca.clock;
		const double n = std::max(s_ca.vsyncs, 1u);
		ProbeLog("Crowd al vuelo: 5 s: now 1 in %u; vsyncs at 1 in 1 %.0f %%, 1 in 2 %.0f %%, 1 in 4 %.0f %%; fewer %u, more %u, back %u; "
				 "load %.2f\n", every, 100.0 * s_ca.passes[0] / n, 100.0 * s_ca.passes[1] / n, 100.0 * s_ca.passes[2] / n, s_ca.ups,
			s_ca.downs, s_ca.backs, m);
		s_ca.vsyncs = s_ca.passes[0] = s_ca.passes[1] = s_ca.passes[2] = s_ca.ups = s_ca.downs = s_ca.backs = 0;
	}
	if (filled < 5)
		return;
	if (s_ca.wait > 0)
	{
		s_ca.wait--;
		return;
	}
	if (s_ca.down_from != 0 && m > 0.98)
	{
		set(s_ca.down_from);
		s_ca.down_from = 0;
		s_ca.no_down_until = s_ca.clock + s_ca.down_wait;
		s_ca.down_wait = std::min(s_ca.down_wait * 2.0, 4.0);
		s_ca.wait = 3;
		s_ca.backs++;
		return;
	}
	if (s_ca.down_from != 0 && s_ca.clock - s_ca.last_down > 0.3)
		s_ca.down_from = 0; // it held
	if (m > 0.98 && every < 4)
	{
		set(every * 2);
		s_ca.wait = 3;
		s_ca.low = 0;
		s_ca.ups++;
		return;
	}
	s_ca.low = m < 0.93 ? s_ca.low + 1 : 0;
	if (s_ca.low >= 8 && every > 1 && s_ca.clock >= s_ca.no_down_until)
	{
		if (s_ca.clock - s_ca.last_down > 10.0)
			s_ca.down_wait = 0.5;
		s_ca.down_from = every;
		s_ca.last_down = s_ca.clock;
		set(every / 2);
		s_ca.wait = 3;
		s_ca.low = 0;
		s_ca.downs++;
	}
}

// Compilation 137: what the others read (GSDeviceVK.cpp's "Cuadros generados con margen", ForjaCrowdVsync's "Público al vuelo"): the MEAN
// use of the last 12 vsyncs and the limiter's delay, for the same reason (the 136 gave them the median of 7).
extern std::atomic<unsigned> g_forja_vsync_debt;

// 512 in the app, for UpdateEERateNeeded: how far the cycle skip on the fly is over the game's floor, in sixteenths; and the game's frames so far.
static int ForjaSkipOverFloor()
{
	return s_skip_fast_running ? std::max(s_si.value - s_skip16_floor, 0) : 0;
}

static u64 ForjaGameFrames()
{
	const u64 reg = g_forja_frames_reg.load(std::memory_order_relaxed), fb = g_forja_frames_blit.load(std::memory_order_relaxed);
	return EmuConfig.Gamefixes.BlitInternalFPSHack ? fb : (reg != 0 ? reg : fb);
}

// 274 in the app: "Salto que baja solo"'s clock (with an A/B, the side's own vsyncs) and pace (with the A/B of its pace, B every 300).
static u64 ForjaProbeClock()
{
	return (s_skip_probe_mode >= 2 && s_si.side >= 0) ? s_si.side_n[s_si.side] : s_si.n;
}

// 276: every 300 vsyncs from the factory (the 274's A/B: +0.27 FPS by pairs, B better in 63 of 95); with the A/B of its pace (3), A at 600.
static u64 ForjaProbeEvery()
{
	return (s_skip_probe_mode == 3 && s_si.side == 0) ? 600 : 300;
}

void ForjaSkipInstantVsync(double work_ms, double budget_ms)
{
	ForjaAnimHalfVsync(); // 174 in the app
	ForjaScriptsVsync(); // 527 in the app
	if (budget_ms < 1.0)
		return;
	const double u_now = work_ms / budget_ms;
	ForjaFreeFrameVsync(u_now); // 404 in the app
	if (u_now <= 10.0) // 406 in the app: UpdateEERateCan
	{
		s_ee_can_work += u_now;
		s_ee_can_n++;
		s_ee_need_work += u_now; // 512 in the app: UpdateEERateNeeded
		s_ee_need_n++;
	}
	{
		static double s_ring[12] = {};
		static unsigned s_filled = 0, s_at = 0;
		static double s_debt = 0.0;
		if (u_now > 10.0)
		{
			s_filled = s_at = 0; // a pause, a load, the menu
			s_debt = 0.0;
		}
		else
		{
			s_ring[s_at] = u_now;
			s_at = (s_at + 1) % 12;
			s_filled = std::min(s_filled + 1, 12u);
			double sum = 0.0;
			for (unsigned i = 0; i < s_filled; i++)
				sum += s_ring[i];
			const double mean = sum / s_filled;
			s_debt = std::max(0.0, s_debt + u_now - 1.0);
			if (s_debt >= 1.0)
				s_debt -= std::floor(s_debt);
			g_forja_vsync_load.store(static_cast<unsigned>(std::lround(mean * 1000.0)), std::memory_order_relaxed);
			g_forja_vsync_debt.store(static_cast<unsigned>(std::lround(s_debt * 1000.0)), std::memory_order_relaxed);
			ForjaCrowdVsync(mean, budget_ms, s_filled);
			ForjaHandCostVsync(mean); // 531 in the app
		}
	}
	if (!s_skip_instant_on || s_video_active || s_push_active)
		return;
	static constexpr double K = 0.177;
	// 272 in the app: with "Salto que baja solo" A/B, each side of "Copia A/B" keeps its own skip. The 268's "Techo A/B" shared one: its
	// side without the ceiling just kept the 12 the other side left (a use of 0.99 never sends it up), and both sides ran the same.
	// 274: and with the A/B of its pace (3) each side keeps its own wait and next probe, on a clock of its own vsyncs (the sides take
	// turns each Performance window, ~300 vsyncs: on the shared clock both would find their next probe due at every turn).
	if (s_skip_probe_mode >= 2)
	{
		const int side = g_forja_copia_ab.load(std::memory_order_relaxed) == 1 ? 1 : 0;
		if (side != s_si.side)
		{
			if (s_si.side >= 0)
			{
				s_si.side_value[s_si.side] = s_si.value;
				s_si.side_wait[s_si.side] = s_si.probe_wait;
				s_si.side_next[s_si.side] = s_si.probe_next;
			}
			s_si.side = side;
			if (s_si.side_value[side] >= 0)
				ForjaSkipInstantSet(s_si.side_value[side]);
			s_si.probe_wait = s_si.side_wait[side];
			s_si.probe_next = s_si.side_next[side];
			s_si.probe_from = -1;
			s_si.down_from = -1;
			s_si.wait = std::max(s_si.wait, 6u);
		}
		s_si.side_n[side]++;
	}
	if (u_now > 10.0)
	{
		ForjaSkipInstantReset();
		return;
	}
	// 277 in the app, "Salto sin tirones": the 276 in Shadow's field (2026-12-12) lost vsyncs every 1-2 s to the EE translating code
	// (hundreds to 7,000 blocks: Código listo was off) and waiting for the disc. Spread over a few vsyncs, they failed the "lone hitch" test
	// (139: alone in 2 s) and counted as slow motion: up 8/16 at a time to 48, and no step down for 3 s after each, with the mean use at
	// ~0.7 (frames of 3 vsyncs instead of 2: ~20 FPS instead of 30). No skip fixes those vsyncs, so they are out of the skip's count: no
	// vsyncs lost, no long vsync, 1.0 in the mean use. herramientas/simulaciones/simular_campo_tirones.py, the 274's field trace: 26 ->
	// ~30 FPS estimated (the skip 31 -> 19/16).
	bool out_of_count = false;
	{
		static u32 s_comp_seen = 0;
		static u64 s_disc_seen = 0;
		const u32 comp = g_orbis_rec_compiles.load(std::memory_order_relaxed);
		const u64 disc = g_forja_disc_wait_us.load(std::memory_order_relaxed);
		const u32 comp_now = comp - s_comp_seen;
		const double disc_ms = static_cast<double>(disc - s_disc_seen) / 1000.0;
		s_comp_seen = comp;
		s_disc_seen = disc;
		if (s_skip_hitch_free && u_now > 1.0 && (comp_now >= 32 || disc_ms >= 0.25 * budget_ms))
		{
			out_of_count = true;
			s_si.out_count++;
			s_si.out_comp += comp_now >= 32 ? 1u : 0u;
			s_si.out_disc += disc_ms >= 0.25 * budget_ms ? 1u : 0u;
		}
	}
	const double u_skip = out_of_count ? 1.0 : u_now; // 277 in the app
	s_si.n++;
	s_si.vsyncs++;
	s_si.late += u_now > 1.0 ? 1u : 0u;
	s_si.u_sum += u_now;
	// The limiter's delay. 277: a vsync out of the count adds nothing to it.
	s_si.debt = std::max(0.0, s_si.debt + u_skip - 1.0);
	if (s_si.debt >= 1.0)
	{
		const double whole = std::floor(s_si.debt);
		s_si.debt -= whole;
		// Compilation 139: a vsync over 2.5 is a lone hitch (no skip fixes it) only when it is alone; another one within 2 s means the
		// scene's own pace (a GS-bound view whose frames take 3 vsyncs), and that is real slow motion the skip can help. Shadow's loading
		// and heavy view (2026-11-17): 10-13 "lone hitches" in some 5 s.
		const bool alone = u_skip >= 2.5 && s_si.n - s_si.last_long > 100;
		if (!alone)
		{
			s_si.lost_at[s_si.lost_next] = s_si.n;
			s_si.lost_next = (s_si.lost_next + 1) % 16;
			s_si.lost += static_cast<unsigned>(whole);
			s_si.lost_total += static_cast<u64>(whole); // 146 in the app
		}
		else
			s_si.hitches++; // a lone hitch: no skip fixes it
	}
	if (u_skip >= 2.5)
		s_si.last_long = s_si.n;
	// Compilation 141: what is learnt is where the game works (a use of 0.7 or more): in menus the skip goes to 0 and Dragon Ball learnt
	// 0 from a session whose fights wanted 48.
	if (u_now >= 0.7)
		s_si.time_at[std::clamp(s_si.value, 0, 48)]++;
	// 146 in the app, "Al vuelo cuida los cuadros" ([Forja] SaltoCuidaCuadros). Al vuelo (140) goes up when a vsync is lost and does not
	// look at the game's frames. Downhill Domination at 1x (the 145, 2026-11-19; Joseph: "muchos tirones"): every step to 40-48
	// sixteenths cut its frames from 50 to 25-36, to save 1-6 vsyncs of 250 (under 2 % of speed); the old Auto (102-122) compared
	// the frames and went back. Here: 50 vsyncs after a step up, if the game's frames fell over 20 % and no more than 5 of the 50 vsyncs
	// before it were lost, the skip goes back and that value is its ceiling for 20 s; 10 of 50 lost under the ceiling (real slow
	// motion) lift it. herramientas/simulaciones/simular_cuadros_salto.py, the console's traces calibrated to its own frames: God of
	// War II 38.9 -> 44.0 frames a second (99.1 -> 98.9 %), Downhill 48.3 -> 48.7 (99.3 -> 98.5 %) without the 50/25 swings; Need for
	// Speed, GTA, Dragon Ball, Guitar Hero and Resident Evil 4 the same (it never acts in them).
	{
		const bool blit = EmuConfig.Gamefixes.BlitInternalFPSHack;
		const u64 reg = g_forja_frames_reg.load(std::memory_order_relaxed), fb = g_forja_frames_blit.load(std::memory_order_relaxed);
		const unsigned at = static_cast<unsigned>(s_si.n % 64);
		s_si.frames_at[at] = blit ? fb : (reg != 0 ? reg : fb);
		s_si.lost_at_n[at] = s_si.lost_total;
	}
	// 154 in the app, "Techo del salto" ([Forja] SaltoTecho): 10 of the last 50 vsyncs lost at the ceiling (real slow motion, not the ~1 %
	// God of War II loses at any skip) lift it for 10 s; then the skip goes back under it.
	// 164 in the app: the ceiling's grace. The 161-163 at the Colossus (2026-11-21/22) spent most of their time over it, at 28-31
	// sixteenths, ~36 frames instead of ~42: every state load is a stall (everything translated again) that lost 10 of 50 vsyncs and
	// lifted it, each lift twice as long (10, 20, 40, 80, 160 s); and each time it came back down the game caught up on the time it had
	// fallen behind and lost vsyncs again at once. So no lift for 15 s after a state load or 10 s after it comes back, the lift no
	// longer doubles past 20 s, and a minute without a lift starts the count again.
	if (s_forja_techo_load_grace.exchange(false, std::memory_order_relaxed))
		s_si.techo_grace_until = s_si.n + 750;

	// 571 in the app: a game that got "A/B por pasadas" by itself (HostVM.cpp) gets the ceiling of Battlefield 2's profile too, unless it has
	// its own. Its GS thread was the brake and the skip had only made each frame longer: 15.5 frames a second at 13-31 sixteenths, 19.4 at 16,
	// both at 99 % of speed. Real slow motion lifts it, as below.
	if (g_forja_gs_ab_passes_ceiling.load(std::memory_order_relaxed))
	{
		g_forja_gs_ab_passes_ceiling.store(false, std::memory_order_relaxed);
		if (s_skip_techo16 == 48 && s_profile.skip_ceiling16 < 0 && access("/data/ForjaSX2/vm-salto-sin-techo", F_OK) != 0)
		{
			s_skip_techo16 = 16;
			s_techo_by_itself = true;
			s_techo_block_n = s_si.n;
			s_techo_block_lost = s_si.lost_total;
			s_techo_block_bad = 0;
			s_si.techo_grace_until = std::max(s_si.techo_grace_until, s_si.n + 500);
			ProbeLog("Cycle skip ceiling (571): 16/16 with the A/B by passes that came on by itself\n");
		}
	}
	// 573 in the app: the one that came by itself goes away sooner than a profile's: at it, a game whose EE needed more skip stays at 83-98 % of
	// speed, which the lifts below (10 of 50 vsyncs) never see. Two blocks in a row of 250 vsyncs with 10 lost or more, and this game goes on
	// without it, also after a row of the menu is saved. (Battlefield 2, the worst at 16: 6 of 250.)
	if (s_skip_techo16 < 48 && s_techo_by_itself)
	{
		if (s_si.n < s_techo_block_n || s_si.lost_total < s_techo_block_lost || s_si.n < s_si.techo_grace_until || s_si.value < s_skip_techo16)
		{
			s_techo_block_n = s_si.n;
			s_techo_block_lost = s_si.lost_total;
		}
		else if (s_si.n - s_techo_block_n >= 250)
		{
			const unsigned long long lost = s_si.lost_total - s_techo_block_lost;
			s_techo_block_bad = lost >= 10 ? s_techo_block_bad + 1 : 0;
			s_techo_block_n = s_si.n;
			s_techo_block_lost = s_si.lost_total;
			if (s_techo_block_bad >= 2)
			{
				ProbeLog("Cycle skip ceiling (573): off for the rest of this game, it was losing speed at it (%llu of 250 vsyncs)\n", lost);
				s_skip_techo16 = 48;
				s_si.techo_lifted_until = 0;
				s_techo_by_itself = false;
				s_techo_gone_crc = s_profile.crc;
			}
		}
	}
	if (s_skip_techo16 < 48)
	{
		if (s_si.techo_lifted_until != 0 && s_si.n >= s_si.techo_lifted_until)
		{
			s_si.techo_lifted_until = 0;
			s_si.techo_grace_until = std::max(s_si.techo_grace_until, s_si.n + 500); // 164 in the app
		}
		if (s_si.techo_lift_count && s_si.n - s_si.techo_last_lift_n > 3000) // 164 in the app: a minute without a lift
			s_si.techo_lift_count = 0;
		// Over the ceiling and not lifted (the lift's 10 s ended, or the profile came in after Al vuelo had started): back under it at
		// once. Never under the game's floor (ForjaSkipInstantSet keeps it), so a floor over the ceiling does not loop here.
		if (s_si.techo_lifted_until == 0 && s_si.value > std::max(s_skip_techo16, s_skip16_floor))
		{
			ProbeLog("Cycle skip ceiling (154 in the app): back to %d/16 (from %d)\n", s_skip_techo16, s_si.value);
			ForjaSkipInstantSet(s_skip_techo16);
			s_si.down_from = -1;
			s_si.wait = 25;
			return;
		}
		if (s_si.value >= s_skip_techo16)
			s_si.techo_at++;
		if (s_si.techo_lifted_until == 0 && s_si.n >= 50 && s_si.value >= s_skip_techo16 && s_si.n >= s_si.techo_grace_until &&
			s_si.lost_at_n[s_si.n % 64] - s_si.lost_at_n[(s_si.n - 50) % 64] >= 10)
		{
			// Each lift in the same game twice as long (10, 20, 40, 80, 160 s); the sixth leaves the game without a ceiling: a place
			// where the PS4 cannot hold it (at 2x before the flip in its own thread, the GS was full at ~34 frames) would otherwise
			// come back to slow motion after every lift.
			const unsigned k = std::min(s_si.techo_lift_count, 1u); // 164 in the app: 10 s, then 20 s at most
			s_si.techo_lifted_until = s_si.n + (500ull << k);
			s_si.techo_lifts++;
			s_si.techo_lift_count++;
			s_si.techo_last_lift_n = s_si.n; // 164 in the app
			ProbeLog("Cycle skip ceiling (154 in the app): %d/16 lifted for %u s (%llu of 50 vsyncs lost; lift %u of 6 in this game)\n",
				s_skip_techo16, 10u << k, static_cast<unsigned long long>(s_si.lost_at_n[s_si.n % 64] - s_si.lost_at_n[(s_si.n - 50) % 64]),
				s_si.techo_lift_count);
			if (s_si.techo_lift_count >= 6)
			{
				ProbeLog("Cycle skip ceiling (154 in the app): off for the rest of this game (6 lifts)\n");
				s_skip_techo16 = 48;
				s_si.techo_lifted_until = 0;
				if (s_techo_by_itself) // 573
					s_techo_gone_crc = s_profile.crc;
				s_techo_by_itself = false;
			}
		}
	}
	if (s_si.ceiling < 48 && s_si.n >= s_si.ceiling_until)
		s_si.ceiling = 48;
	if (s_skip_keeps_frames && s_si.n >= 50)
	{
		const auto frames_in = [](u64 end, u64 span) { return s_si.frames_at[end % 64] - s_si.frames_at[(end - span) % 64]; };
		const auto lost_in = [](u64 end, u64 span) { return s_si.lost_at_n[end % 64] - s_si.lost_at_n[(end - span) % 64]; };
		if (s_si.ceiling < 48 && lost_in(s_si.n, 50) >= 10)
		{
			ProbeLog("Cycle skip keeps the frames: ceiling %d/16 lifted (%llu of 50 vsyncs lost)\n", s_si.ceiling,
				static_cast<unsigned long long>(lost_in(s_si.n, 50)));
			s_si.ceiling = 48;
		}
		if (s_si.watch_from >= 0 && s_si.n - s_si.watch_n >= 50)
		{
			const u64 after = frames_in(s_si.n, 50);
			const int from = s_si.watch_from;
			s_si.watch_from = -1;
			// 512 in the app: only down: in 17 of 304 the skip had come down on its own meanwhile, and this put it up again (36 -> 28, "back to 36").
			if (s_si.watch_frames >= 10 && after * 10 < s_si.watch_frames * 8 && s_si.watch_lost <= 5 && s_si.value > from)
			{
				ProbeLog("Cycle skip keeps the frames: %d -> %d/16 cut the frames %llu -> %llu in 50 vsyncs (%llu lost before); back to %d, "
						 "its ceiling for 20 s\n", from, s_si.value, static_cast<unsigned long long>(s_si.watch_frames),
					static_cast<unsigned long long>(after), static_cast<unsigned long long>(s_si.watch_lost), from);
				s_si.ceiling = from;
				s_si.ceiling_until = s_si.n + 1000;
				s_si.guards++;
				ForjaSkipInstantSet(from);
				s_si.down_from = -1;
				s_si.wait = 25;
				return;
			}
		}
	}
	ForjaSkipTraceNote(u_now, s_si.debt, s_si.value);
	s_si.highs = s_si.debt > SI_DEBT_HIGH ? s_si.highs + 1 : 0;
	s_si.us[s_si.next] = u_skip; // 277 in the app
	s_si.next = (s_si.next + 1) % 25;
	s_si.count = std::min(s_si.count + 1, 25u);
	if (s_si.count < 12)
		return;
	double sum = 0.0;
	for (unsigned i = 0; i < s_si.count; i++)
		sum += s_si.us[i];
	const double mean = sum / s_si.count;
	const bool roomy = mean < SI_LOOSE_FULL && s_skip_loose.load(std::memory_order_relaxed) != 0 && s_free_frame.count_addr != 0 &&
		(s_free_frame.mode == 2 || s_free_frame.on); // 579 in the app
	const double q = s_si.value / 4.0;
	const auto quarters_for = [&](double target) {
		const double load = (1.0 + K * q) * std::pow(mean / target, 1.0 / SI_E);
		return (load - 1.0) / K;
	};
	if (s_si.wait > 0)
	{
		s_si.wait--;
		return;
	}
	if (s_skip_fine.load(std::memory_order_relaxed) != 0 && s_free_frame.count_addr != 0 && s_free_frame.object && // 586; 589: .object
		(s_free_frame.mode == 2 || s_free_frame.on))
	{
		s_si.down_from = s_si.probe_from = -1;
		const int most = std::min(s_skip_keeps_frames ? s_si.ceiling : 48, ForjaSkipTecho());
		if ((ForjaSkipInstantLostWithin(25) > 0 || s_si.highs >= 6) && s_si.value < most)
		{
			ForjaSkipInstantSet(std::min(most, s_si.value + 2));
			std::fill(std::begin(s_si.lost_at), std::end(s_si.lost_at), 0);
			s_si.wait = 10;
			s_si.highs = 0;
			s_si.ups++;
			s_si.last_down = s_si.n;
		}
		else if (s_si.value > s_skip16_floor && s_si.debt < 0.5 && s_si.n - s_si.last_down >= 48 && ForjaSkipInstantLostWithin(48) == 0)
		{
			ForjaSkipInstantSet(s_si.value - 1);
			s_si.last_down = s_si.n;
			s_si.downs++;
		}
		return;
	}
	const bool losing = ForjaSkipInstantLostWithin(25) > (roomy ? 1u : 0u) || s_si.highs >= 6;
	// A step down that lost vsyncs.
	if (s_si.down_from >= 0 && losing)
	{
		ForjaSkipInstantSet(s_si.down_from);
		s_si.down_from = -1;
		s_si.no_down_until = s_si.n + s_si.down_wait;
		s_si.down_wait = std::min<u64>(s_si.down_wait * 2, 400); // compilation 139: up to 8 s (was 4)
		s_si.wait = 6;
		s_si.backs++;
		return;
	}
	// 272 in the app: a probe that loses vsyncs within 3 s goes back where it was, and the next one waits twice as long (up to a minute);
	// one that held makes the wait shorter again.
	if (s_si.probe_from >= 0)
	{
		if (losing)
		{
			ForjaSkipInstantSet(s_si.probe_from);
			s_si.probe_from = -1;
			s_si.probe_wait = std::min<u64>(s_si.probe_wait * 2, 3600);
			s_si.probe_next = ForjaProbeClock() + s_si.probe_wait;
			s_si.wait = 6;
			s_si.probe_backs++;
			return;
		}
		if (s_si.n - s_si.probe_n > 150)
		{
			s_si.probe_from = -1;
			s_si.probe_wait = std::max<u64>(s_si.probe_wait / 2, ForjaProbeEvery());
			s_si.probe_held++;
		}
	}
	if (s_si.down_from >= 0 && s_si.n - s_si.last_down > 25)
		s_si.down_from = -1; // it held
	const int top = std::min(s_skip_keeps_frames ? s_si.ceiling : 48, ForjaSkipTecho()); // 146 in the app; 154: the ceiling
	if (losing && s_si.value < top)
	{
		const int wanted = static_cast<int>(std::ceil(quarters_for(SI_UP_TARGET) * 4.0));
		if (s_skip_keeps_frames && s_si.watch_from < 0 && s_si.n >= 50) // 146 in the app: watch this step's next 50 vsyncs
		{
			s_si.watch_from = s_si.value;
			s_si.watch_n = s_si.n;
			s_si.watch_frames = s_si.frames_at[s_si.n % 64] - s_si.frames_at[(s_si.n - 50) % 64];
			s_si.watch_lost = s_si.lost_at_n[s_si.n % 64] - s_si.lost_at_n[(s_si.n - 50) % 64];
		}
		ForjaSkipInstantSet(std::min({top, s_si.value + SI_MAX_UP, std::max(s_si.value + 1, wanted)}));
		std::fill(std::begin(s_si.lost_at), std::end(s_si.lost_at), 0);
		s_si.wait = 6;
		s_si.highs = 0;
		s_si.ups++;
		return;
	}
	if ((roomy ? ForjaSkipInstantLostWithin(50) <= 1 : ForjaSkipInstantLostWithin(150) == 0) && s_si.debt < 0.3 && mean < SI_DOWN_BELOW && s_si.value > s_skip16_floor && // 140: 3 s
		s_si.n >= s_si.no_down_until)
	{
		const int allowed = static_cast<int>(std::floor(quarters_for(SI_DOWN_TARGET) * 4.0));
		const int next = std::max({s_skip16_floor, s_si.value - SI_MAX_DOWN, std::min(s_si.value - 1, allowed)});
		if (s_si.n - s_si.last_down > 500)
			s_si.down_wait = 50;
		s_si.down_from = s_si.value;
		s_si.last_down = s_si.n;
		ForjaSkipInstantSet(next);
		s_si.wait = 10;
		s_si.downs++;
	}
	// 272 in the app, "Salto que baja solo" ([Forja] SaltoBajaSolo). Al vuelo goes up at once when vsyncs are lost, and down only under a
	// mean use of 0.85: in Shadow's heavy view (the 270, 2026-12-12) it stayed at 19-23 sixteenths with a use of 0.95-0.99, where 12 had
	// kept full speed with no vsync lost (the 268), and its frames took 4 vsyncs more often (19.35 FPS against 19.97: each VU1 program adds
	// its cycles times the skip to the EE's clock, so a higher skip makes each game frame span more PS2 time). Here: after 10 s (600
	// vsyncs) since the last probe, none lost in the last 5 s, a delay under 0.5 and a mean use under 1.00, one step down (2 sixteenths; 1
	// while the wait is longer after a probe that went back), watched 3 s (above). With the A/B, only on side B.
	// 274: with the A/B of its pace (3), both sides; B every 300 vsyncs of its own and A every 600.
	if (s_skip_probe_mode && (s_skip_probe_mode != 2 || s_si.side == 1) && s_si.probe_from < 0 && s_si.down_from < 0 &&
		ForjaProbeClock() >= s_si.probe_next && s_si.value > s_skip16_floor && ForjaSkipInstantLostWithin(300) == 0 && s_si.debt < 0.5 &&
		mean < 1.0)
	{
		const int step = s_si.probe_wait <= ForjaProbeEvery() ? 2 : 1;
		s_si.probe_from = s_si.value;
		s_si.probe_n = s_si.n;
		s_si.probe_next = ForjaProbeClock() + ForjaProbeEvery();
		ForjaSkipInstantSet(std::max(s_skip16_floor, s_si.value - step));
		s_si.wait = 10;
		s_si.probes++;
	}
}

// This file's loop, each vsync: Al vuelo on or off, the game's floor, the 5 s line, the row's text, and what UpdateCpuAuto reads.
static void UpdateCycleSkipFast(double elapsed)
{
	static double s_last_line = 0.0;
	static int s_published = -1;
	static u32 s_crc = 0;
	const u32 crc = VMManager::GetDiscCRC();
	const int floor16 = (s_profile.crc == crc ? std::min(s_profile.cycle_skip_factory, 12) : 0) * 4;
	if (!s_skip_fast_running || crc != s_crc)
	{
		s_skip_fast_running = true;
		s_crc = crc;
		s_skip16_floor = floor16;
		s_si.no_down_until = 0;
		s_si.down_wait = 50;
		ForjaSkipInstantReset();
		// Compilation 139: "Al vuelo con memoria": where the game spent most of its last session (God of War II, 2026-11-17: it started
		// at 0 and spent its first minutes climbing to ~1.4 skips, losing vsyncs on the way).
		const int learned = s_profile.crc == crc ? s_profile.learned_skip16 : -1;
		// 146 in the app: with "cuida los cuadros", at most 2 whole skips to start (Downhill learnt 48, the top, from a session that
		// swung 0-48, and its first 8 s ran at 24 frames a second).
		const int start_learned = learned >= 0 ? std::max(floor16, s_skip_keeps_frames ? std::min(learned, 32) : learned) : floor16;
		s_si.techo_lifted_until = 0; // 154 in the app: and never over the ceiling
		s_si.techo_lift_count = 0;
		s_si.techo_grace_until = s_si.techo_last_lift_n = 0; // 164 in the app
		s_si.probe_from = s_si.side = -1; // 272 in the app
		s_si.side_value[0] = s_si.side_value[1] = -1;
		s_si.probe_wait = 300; // 276 in the app: 300 (was 600); the first probe still 10 s after the game starts
		s_si.probe_next = s_si.n + 600;
		s_si.side_n[0] = s_si.side_n[1] = 0; // 274 in the app
		s_si.side_wait[0] = s_si.side_wait[1] = 300;
		s_si.side_next[0] = s_si.side_next[1] = 600;
		const int start = std::max(floor16, std::min(start_learned, s_skip_techo16));
		ForjaSkipInstantSet(start);
		std::fill(std::begin(s_si.time_at), std::end(s_si.time_at), 0u);
		s_skip_auto_can_help = true; // compilation 139: not "at the top" before it has measured anything
		s_last_line = elapsed;
		ProbeLog("Cycle skip al vuelo (compilation 139, by the limiter's delay): starts at %d sixteenths (%s; factory %d)%s\n", start,
			learned >= 0 ? "where the last session spent most of its time" : "the game's factory value", floor16,
			s_skip_keeps_frames ? "; keeps the frames (146 in the app)" : "");
	}
	s_skip16_floor = floor16;
	s_skip_instant_on = true;
	if (s_si.value < floor16)
		ForjaSkipInstantSet(floor16);
	// A reload of the game's settings brought the profile's quarters back: the controller's value rules.
	g_forja_skip16.store(s_si.value, std::memory_order_relaxed);
	const int quarters = (s_si.value + 2) / 4;
	EmuConfig.Speedhacks.EECycleSkip = static_cast<u8>(quarters / 4);
	EmuConfig.Speedhacks.EECycleSkipQuarters = static_cast<u8>(quarters % 4);
	s_skip_auto_at_factory = s_si.value <= floor16 + 8;
	// Compilation 139: the CPU automático comes down only after Al vuelo has been at its top for 3 s and the game is still slow (until
	// the 138, one vsync at the top was enough). Need for Speed (2026-11-17): the CPU went 100 -> 80 % and the race lost frames (20.3 FPS
	// at 80 % against 23.1 at 100 %), and every change of the CPU rewrites the translated code ("CPU sin tirones").
	static double s_top_since = -1.0;
	if (s_si.value >= 48)
	{
		if (s_top_since < 0.0)
			s_top_since = elapsed;
	}
	else
		s_top_since = -1.0;
	s_skip_auto_can_help = s_si.value < 48 || elapsed - s_top_since < 3.0;
	// Compilation 140: the director. Each knob that takes frames away to get the speed back has its turn: the extras give way first (the
	// crowd, generated frames: they read the same load), then this skip (no hitch, no flicker), and only after 3 s at its top Saltar
	// cuadros (the GS) and the CPU automático (the EE). Dragon Ball's fights keep the skip at its top: Saltar cuadros works there as before.
	const bool at_top = s_si.value >= 48 && s_top_since >= 0.0 && elapsed - s_top_since >= 3.0;
	g_forja_gs_skip_director.store(at_top, std::memory_order_relaxed);
	if (quarters != s_published)
	{
		s_published = quarters;
		PublishCycleSkipText();
	}
	if (elapsed - s_last_line >= 5.0)
	{
		if (s_si.vsyncs > 0)
			ProbeLog("Cycle skip al vuelo: 5 s: now %d/16 (from %d to %d), up %u, down %u, back %u; EE late in %u of %u vsyncs, mean use %.2f; "
					 "vsyncs lost to the delay %u, to lone hitches %u times\n", s_si.value, s_si.low_seen, s_si.high_seen, s_si.ups, s_si.downs,
				s_si.backs, s_si.late, s_si.vsyncs, s_si.u_sum / s_si.vsyncs, s_si.lost, s_si.hitches);
		if (s_skip_techo16 < 48 && s_si.vsyncs > 0) // 154 in the app
			ProbeLog("Cycle skip ceiling (154 in the app): %d/16, at it in %u of %u vsyncs, lifted %u times%s\n", s_skip_techo16,
				s_si.techo_at, s_si.vsyncs, s_si.techo_lifts, s_si.techo_lifted_until ? " (lifted now)" : "");
		// Compilation 140: who had which knob in these 5 s.
		ProbeLog("Director (140): speed %.0f %%; cycle skip %d/16 (%s); CPU %d %% (automático %d steps down); Saltar cuadros %s (mode %d, "
				 "at most %u %%); crowd 1 in %u; frame generation %s\n",
			PerformanceMetrics::GetSpeed(), s_si.value, at_top ? "at its top 3 s" : "working", EERatePercent(EmuConfig.Speedhacks.EECycleRate),
			s_cpu_auto_steps, at_top ? "allowed" : "held", s_gs_skip_mode, g_forja_gs_skip_lag_percent.load(std::memory_order_relaxed),
			g_forja_crowd_every.load(std::memory_order_relaxed), !g_orbis_fg_wanted ? "off" : g_orbis_fg_engaged ? "making frames" : "on, idle");
		s_last_line = elapsed;
		if (s_skip_hitch_free) // 277 in the app
			ProbeLog("Cycle skip without hitches (277): 5 s: %u vsyncs out of the count (the EE translating %u, waiting for the disc %u)\n",
				s_si.out_count, s_si.out_comp, s_si.out_disc);
		s_si.out_count = s_si.out_comp = s_si.out_disc = 0;
		s_si.ups = s_si.downs = s_si.backs = s_si.vsyncs = s_si.late = s_si.lost = s_si.hitches = 0;
		s_si.techo_at = s_si.techo_lifts = 0; // 154 in the app
		if (s_skip_probe_mode && s_si.probes + s_si.probe_held + s_si.probe_backs > 0) // 272 in the app
			ProbeLog("Cycle skip goes down by itself (272): %s%d/16 now; probes %u, held %u, back %u; wait %llu vsyncs\n",
				s_skip_probe_mode >= 2 ? (s_si.side == 1 ? "side B, " : "side A, ") : "", s_si.value, s_si.probes, s_si.probe_held,
				s_si.probe_backs, static_cast<unsigned long long>(s_si.probe_wait));
		s_si.probes = s_si.probe_held = s_si.probe_backs = 0;
		s_si.u_sum = 0.0;
		// 321 in the app: from the value now, so a window without changes says "from N to N" instead of "from 1000 to -1".
		s_si.low_seen = s_si.high_seen = s_si.value;
	}
}

// Compilation 139: "Al vuelo con memoria". The value Al vuelo spent most vsyncs at (30 s of game at least) goes to the player's profile
// ([Forja] SaltoAprendido) when the menu opens and when the game ends; UpdateCycleSkipFast starts the next session there. Written
// straight into the file (no settings reload), only when it moved 2 sixteenths or more.
static void ForjaSkipRemember()
{
	// Compilation 140: not in Modo seguro or with the guardian's list: Need for Speed learnt 48 (the top) in a Parcial session where the
	// skip could not help, and its next session started there.
	if (!s_skip_fast_running || s_safe_mode != 0 || !s_profile.guard_off.empty())
		return;
	u64 total = 0;
	int best = 0;
	for (int v = 0; v <= 48; v++)
	{
		total += s_si.time_at[v];
		if (s_si.time_at[v] > s_si.time_at[best])
			best = v;
	}
	const std::string serial = VMManager::GetDiscSerial();
	const u32 crc = VMManager::GetDiscCRC();
	if (total < 1500 || serial.empty() || crc == 0 || (s_profile.learned_skip16 >= 0 && std::abs(best - s_profile.learned_skip16) < 2))
		return;
	const bool saved = ForjaGameProfile::EditPlayer(serial, crc, [best](INISettingsInterface& ini) {
		ini.SetIntValue("Forja", "SaltoAprendido", best);
	});
	if (saved)
		s_profile.learned_skip16 = best;
	ProbeLog("Cycle skip al vuelo: learnt %d sixteenths for %s (%llu vsyncs measured), saved=%d\n", best, serial.c_str(),
		static_cast<unsigned long long>(total), saved ? 1 : 0);
}

// Compilation 132: "Empujón de cuadros" ([Forja] EmpujonCuadros; a row of No tocar, off). Bully (2026-11-13, the 130): 15-18 FPS before
// its pause menu and 8-12 after it, with the same PS2 CPU, the same speed and the EE as busy; the game decides how many refreshes each
// frame takes and stayed at the slow pace. Joseph, by hand, in Shadow of the Colossus: the CPU up to 100 % and back, and the frames
// came back. With "CPU sin tirones" a change of the CPU is free, so: at full speed (98 % or more), every thread under 80 %, the game
// drawing in 3D, and the frames of the last 3 s at 80 % or less of the best 3 s of the last two minutes, for 3 s in a row, the PS2 CPU
// goes up one or two steps (while the busiest thread would stay under ~110 %) for 2 s and comes back. Four seconds later it is judged:
// 15 % more frames than before, it worked (another only after 15 s); if not, none for 30 s, doubled with each one that fails, up to
// 300. The CPU automático and "Salto al vuelo" stand still meanwhile; a movie or the menu end it at once.
static void ForjaFramePushEnd(const char* why)
{
	if (!s_push_active)
		return;
	s_push_active = false;
	if (s_video_active)
	{
		// The movie began during the push and took the raised rate as the game's own.
		ProbeLog("Frame push: ends (%s); the movie goes back to EE rate %d afterwards, not %d\n", why, s_push_saved_rate, s_video_saved_rate);
		s_video_saved_rate = s_push_saved_rate;
		return;
	}
	const int before = EmuConfig.Speedhacks.EECycleRate;
	if (before != s_push_saved_rate)
	{
		EmuConfig.Speedhacks.EECycleRate = static_cast<decltype(EmuConfig.Speedhacks.EECycleRate)>(s_push_saved_rate);
		ForjaEERateChanged(before);
	}
	ProbeLog("Frame push: EE rate %d -> %d (%s)\n", before, s_push_saved_rate, why);
}

static void UpdateFramePush(double elapsed)
{
	static double s_last_check = 0.0, s_settle_until = 0.0, s_until = 0.0, s_judge_at = -1.0, s_next = 0.0, s_wait = 30.0;
	static double s_before_fps = 0.0, s_best = 0.0, s_best_at = -1000.0;
	static double s_recent[6];
	static unsigned s_recent_count = 0, s_stuck = 0;
	static u32 s_crc = 0;
#if defined(PCSX2_PS4_VM_BOOT_JIT)
	const bool can = s_frame_push && g_forja_cpu_seamless_active && !s_video_active;
#else
	const bool can = false;
#endif
	const u32 crc = VMManager::GetDiscCRC();
	if (!can || crc != s_crc)
	{
		ForjaFramePushEnd(s_video_active ? "a movie" : "off or another game");
		s_crc = crc;
		s_judge_at = -1.0;
		s_recent_count = s_stuck = 0;
		s_best = 0.0;
		s_next = 0.0;
		s_wait = 30.0;
		return;
	}
	if (s_push_active)
	{
		if (elapsed >= s_until)
		{
			ForjaFramePushEnd("the two seconds are over");
			s_judge_at = elapsed + 4.0;
			s_recent_count = 0;
			s_last_check = elapsed;
		}
		return;
	}
	if (elapsed - s_last_check < 0.5)
		return;
	// The menu paused the game: the first numbers after it count that pause, and what was being judged is forgotten.
	if (elapsed - s_last_check > 1.0)
	{
		s_settle_until = elapsed + 2.0;
		s_recent_count = s_stuck = 0;
		s_judge_at = -1.0;
	}
	s_last_check = elapsed;
	if (elapsed < s_settle_until)
		return;
	const double speed = PerformanceMetrics::GetSpeed();
	const double fps = PerformanceMetrics::GetInternalFPS();
	const double busiest = std::max({PerformanceMetrics::GetCPUThreadUsage(), static_cast<double>(PerformanceMetrics::GetVUThreadUsage()),
		static_cast<double>(PerformanceMetrics::GetGSThreadUsage())});
	const bool in_game_3d = PerformanceMetrics::GetVUThreadUsage() >= 8.0f && fps >= 5.0;
	for (unsigned i = 5; i > 0; i--)
		s_recent[i] = s_recent[i - 1];
	s_recent[0] = fps;
	s_recent_count = std::min(s_recent_count + 1, 6u);
	if (s_recent_count < 6)
		return;
	double mean = 0.0;
	for (const double value : s_recent)
		mean += value / 6.0;
	if (s_judge_at >= 0.0)
	{
		if (elapsed < s_judge_at)
			return;
		s_judge_at = -1.0;
		if (mean >= s_before_fps * 1.15)
		{
			ProbeLog("Frame push: it worked, %.1f -> %.1f FPS\n", s_before_fps, mean);
			s_wait = 30.0;
			s_next = elapsed + 15.0;
		}
		else
		{
			ProbeLog("Frame push: no change, %.1f -> %.1f FPS; no other for %.0f s\n", s_before_fps, mean, s_wait);
			s_next = elapsed + s_wait;
			s_wait = std::min(s_wait * 2.0, 300.0);
		}
		return;
	}
	// The best three seconds the game gave lately at full speed.
	if (speed >= 97.0 && in_game_3d && (mean > s_best || elapsed - s_best_at > 120.0))
	{
		s_best = mean;
		s_best_at = elapsed;
	}
	const int rate = EmuConfig.Speedhacks.EECycleRate;
	const bool stuck = in_game_3d && speed >= 98.0 && busiest < 80.0 && rate < 0 && s_best > 0.0 && mean <= s_best * 0.8;
	s_stuck = stuck ? s_stuck + 1 : 0;
	if (s_stuck < 6 || elapsed < s_next)
		return;
	s_stuck = 0;
	int target = rate;
	while (target < 0 && target - rate < 2 && busiest * EERatePercent(target + 1) / EERatePercent(rate) <= 110.0)
		target++;
	if (target == rate)
	{
		s_next = elapsed + 10.0;
		return;
	}
	s_push_saved_rate = rate;
	s_push_active = true;
	s_until = elapsed + 2.0;
	s_before_fps = mean;
	EmuConfig.Speedhacks.EECycleRate = static_cast<decltype(EmuConfig.Speedhacks.EECycleRate)>(target);
	ForjaEERateChanged(rate);
	ProbeLog("Frame push: %.1f FPS at %.0f %% speed with room (busiest thread %.0f %%), %.1f lately: EE rate %d -> %d for 2 s\n", mean, speed,
		busiest, s_best, rate, target);
}

// Compilation 103: "Salto de ciclo: Auto". The least that holds the game's speed: each frame repeated is a frame less, and the best
// value is different in each game and scene (Guitar Hero III 1/2, God of War II less or none).
// Compilation 104 (Joseph, 2026-10-31: "cuando pongo en automático, la verdad que es peor"): it started from the last value, 3 after going
// through the row, and in God of War II it never came down: 14-17 FPS against 31 with 1/2. It asked for 10 s in a row at 99 % or more, and
// the speed jumps around when a game repeats frames. Now by the means of a window, along the row's steps, down only when the game is really
// repeating frames (a menu at 50 FPS stays where it is), and up only with a part at its limit: this lightens no hitch.
// Compilation 105 (2026-11-01): it starts at no skip in every game, and it judges each step up. Its top of 1 left Guitar Hero III's heaviest stage at
// 83-88 %. A step that doesn't raise the speed, or that costs more than 30 % of the frames, goes back, with no more steps up for 5 minutes.
// Measured on the street in GTA San Andreas (2026-11-02, the 105): no skip 91 % at 13.5 FPS, skip 1 99.9 % at 11.8 FPS. An earlier note here blamed the skip for
// "27.7 to 12.8 FPS": those 27.7 were the game's opening scenes.
// Compilation 107 (Joseph, 2026-11-02, the menu of Need for Speed Most Wanted): skip 0 gives 28 % at 14.2 FPS, skip 2 gives 98 % at 13.6 FPS, and Auto stayed at 0.
// It judged the frames as a share of the refreshes, and a faster game has more refreshes: 14.2 -> 13.9 FPS read as "100 -> 69 %" and the step went back. It now
// judges the game's own FPS. Its 5 minutes without steps up also held in the next scene, so a new scene (another share of frames) frees them,
// after 30 s; each failed step in a row doubles that wait, up to 4 minutes, so a game whose scenes keep changing doesn't pay for a try every 30 s.
// A window that goes from one scene to another (30 points of speed or more between its readings) starts no step: its mean is neither scene, and the step would be judged against it.
// Compilation 108 (Joseph, 2026-11-02: "reacciona lento"): the menu took 18 s to reach skip 2, 6 s a step, and a race kept the menu's skip for 100 s, at 12-14 FPS instead of 18.
// A step that holds decides the next one from the same window, far below full speed it takes 3 steps, a failed step waits 10 s for a new scene, downs take 5 s, a video or a load frees
// the waits, and a step that held isn't taken back for 60 s.
// Compilation 109 (the 108 on Joseph's PS4 Pro, 2026-11-02): the menu of Most Wanted reached 8 in ~5 s, but a race still came down a step at a time, 52 s at ~12 FPS
// instead of ~17. Guitar Hero III stayed at 1 (94 %): Auto started at 0 though its factory value is 2 (97 %), and 2 failed on one window of a game whose speed jumps
// 82-110 %. Dragon Ball Z BT4 went from 4 to 8 at full speed and kept 20 FPS instead of 25-30. Now it starts at the game's factory value and never goes below it,
// the first scene with frames after a video or a load goes straight back to it, and a step taken near full speed (90 % or more) that costs 15 % of the FPS goes back.
// Compilation 111 (the 110 on Joseph's PS4 Pro, 2026-11-03, its "holds:" lines): Dragon Ball Z BT4 at 2 ran at 99.4 % and 25.8 FPS, and dips of ~3 s took it to 3, 4
// and 8, fixed at 20 FPS. Each step was judged against the dip that set it off (4 -> 8: 23.7 -> 21.2 FPS, -11 %), so each passed, while the step's normal FPS were 26.2
// (-24 %). Now a step's FPS are judged against the value's normal ones, the median of its last windows in the same scene, and a mild dip (85-96 %) has to last three
// windows (~9 s): a dip of 3 s that falls across two windows leaves both slow. Under 85 % it still reacts at once (the menu of Most Wanted, at 28 %).
// herramientas/simulaciones/simular_automaticos.py, with dips of 3 s, saw the 110's climb to 8 and sees none with these rules.
// Compilation 112 (the 111 on Joseph's PS4 Pro, 2026-11-03): Dragon Ball went from 23 to 28 FPS, but the rule for steps down (the busiest part under 91 %) took it
// from 2 to 1 (100 -> 95.5 %) and from 1 to 0 (28.2 -> 20.1 FPS), unjudged; at 95.5 % its dips never made three slow windows, so it stayed. In God of War II the
// same scene's share of frames moves more than 0.15 (30-44 FPS), so the normal was again the dip. Now a step down is judged against the value's normal from
// before (back up after 3 points of speed without 5 % more FPS, or 15 % of the FPS); a scene's windows are those within 0.25, the margin the Auto already uses
// for "another scene"; a strong dip takes two windows (70-85 %; under 70 % at once, the menu of Most Wanted), and a step is undone after two bad windows in a
// row, as one window sometimes fell in a dip (Dragon Ball's 1 -> 2 judged at 89.8 % was refused, then 5 minutes at 1).
// Compilation 113 (the 112 on Joseph's PS4 Pro, 2026-11-03): God of War II went from 0 to 2 in a heavy moment (79 -> 95 % with the same FPS), and then
// a step that held wasn't taken back for 60 s, while 2 costs it FPS in the normal scene (going down: 25.2 -> 30.6 and 34 -> 49.7 FPS). Guitar Hero III,
// at 2x, went down from 8 to 4 for 17 % more FPS and the music ran at 86-92 %. Now after five windows in a row at 97 % or more (~15 s) a step down is
// tried whatever the busiest part says (the step down is judged and comes back if it costs), a step that held isn't taken back for 20 s, and a step
// down that leaves the game under 95 % comes back even with more FPS.
// Compilation 114 (the 113 on Joseph's PS4 Pro, 2026-11-03): in the menu of Most Wanted the step to 8 took the speed from 60 to 100 %, and 20 s later the early
// step down tried 4: the menu ran at ~61-72 % for ~11 s ("va lento"). Guitar Hero III at 2x stayed 71 s at 4 and 87 %, untried: no part reached 85 %, its
// GS waiting on the GPU. Now a step that gained 25 points or more isn't taken back for 120 s, and under 90 % a step is tried whatever the busiest part says.
// Compilation 115 (the 114 on Joseph's PS4 Pro, 2026-11-03): a failed step blocked steps up for 5 minutes, a rule from the 105, when one window judged a step.
// Guitar Hero III went from 1x to 2x in the menu, the step after it was judged against the 1x normal, and it stayed 5 minutes at 2 and 84 %; Shadow of the
// Colossus tried 4 in a dip to 49 %, judged against the normal FPS, and later stayed 111 s at 1 and 76 %. Now the block starts at 60 s and doubles with each
// failed step in a row, up to 300; a pause or the menu (its settings may have changed) gives back the step being judged and forgets the normal and the
// blocks; a step set off under 70 % is judged against its own window; a step up is judged on the mean of two windows (~6 s), as with shorter blocks noise
// kept steps that cost FPS (GTA at 88 %: 0 -> 1, 24 % fewer FPS, and a game at 88 % never steps down); after a bad window, a step down is judged on the mean
// of the two; and a step up that gains too little without costing FPS, with the game under 90 %, goes one step more instead of back (Guitar Hero III at 2x:
// 2 at 85 %, 3 at 85 %, 4 at 87 %, 8 at 98 %).
// Compilation 140: the old "Salto de ciclo Auto" (102-122: every half second, on 2 s averages and windows of "normal" speed) removed.
// "Al vuelo" does its work at every vsync and better (God of War II with the 139, 2026-11-18: 36.7 FPS at 99.7 % against the 136's 30.4),
// so a profile's Auto (EECycleSkipAuto 1) runs as Al vuelo (2), and the row has Al vuelo only. "Salto Auto afinado" (122), its tuning,
// has nothing left to tune. In the lab: contexto/MEJORAS_CATALOGO.md.
static void UpdateCycleSkipAuto(double elapsed)
{
	if (EmuConfig.Speedhacks.EECycleSkipAuto)
	{
		EmuConfig.Speedhacks.EECycleSkipAuto = 2;
		UpdateCycleSkipFast(elapsed);
		return;
	}
	s_skip_fast_running = false;
	g_forja_gs_skip_director.store(true, std::memory_order_relaxed); // no Al vuelo: Saltar cuadros is the player's choice alone
	if (s_skip_instant_on) // "Al vuelo" left; the row's quarters rule again
	{
		s_skip_instant_on = false;
		g_forja_skip16.store(-1, std::memory_order_relaxed);
	}
}

// Forja SX2: the profile was read before boot from the library's scan of the image. If PCSX2 ends up with another serial or
// CRC (a disc whose scan failed, a changed disc), the profile is read again for the game that is really running.
static void UpdateGameProfile(double elapsed)
{
	if (elapsed - s_profile_last_check < 1.0)
		return;
	s_profile_last_check = elapsed;
	const u32 crc = VMManager::GetDiscCRC();
	// Forja SX2 (compilation 42): the community's patches for this disc, fetched in the background; once they arrive, the
	// patches are read again (they stay off until the player turns them on in L3+R3 > Parches).
	if (crc != 0 && crc != s_patch_fetch_crc)
	{
		s_patch_fetch_crc = crc;
		ForjaPatches::FetchCommunity(VMManager::GetDiscSerial(), crc);
	}
	if (ForjaPatches::TakeArrived())
	{
		VMManager::ReloadPatches(true, true, false, true);
		ProbeLog("Community patches: reloaded\n");
	}
	// Compilation 122: the game's settings once PCSX2 runs it, the GameDB's fixes in. The first "Game settings" line comes from
	// ApplyGameProfile, before the GameDB (Bully's said fpu_full=0 while it ran with it, 2026-11-07).
	static u32 s_settings_logged_crc = 0;
	if (crc != 0 && crc != s_settings_logged_crc)
	{
		s_settings_logged_crc = crc;
		LogGameSettings("running, after the GameDB");
	}
	if (crc == 0 || crc == s_profile.crc)
		return;
	const std::string serial = VMManager::GetDiscSerial();
	ProbeLog("Game profile: PCSX2 runs %s %08X, the library's scan gave %s %08X; reading its profile\n", serial.c_str(), crc,
		s_profile.serial.c_str(), s_profile.crc);
	ForjaGuardStart(serial, crc); // compilation 131: the mark goes to the game that really runs
	ApplyGameProfile(ForjaGameProfile::Load(serial, crc));
	IopCostRead(serial, crc); // 725 in the app
	RepinWorkersForProfile();
}

// Forja SX2: Left/Right (delta -1/+1), or X (+1) on the switch-like rows, on a row of the L3+R3 menu. Everything but the
// performance overlay is saved in the game's profile (the player's file), like Dolphin's per-game properties.
// 568 in the app: in "Parejo" nothing in this menu may change the game in one console only: another state, a new start, another disc or
// another way to round (those start the recompilers over too).
static bool ParejoKeeps(unsigned row)
{
	return ForjaParejo::On() && !PS4GameMenu::RowStaysInMatch(row); // 569; 655: the list, where the panel hides them too
}

static void TellParejoKeeps()
{
	ForjaNotify(s_online_ended ? ForjaLang::T("La sala terminó. Para guardar o cambiar ajustes, abre el juego de nuevo desde la biblioteca.") :
								 ForjaLang::T("Esto no se cambia durante una partida en línea"));
}

static void ChangeGameMenuRow(unsigned row, int delta)
{
	if (ParejoKeeps(row))
	{
		if (s_online)
			TellParejoKeeps();
		return;
	}
	if (SpeedrunKeeps(row)) // 723 in the app
	{
		ForjaNotify(ForjaLang::T("En modo speedrun esto no se cambia. Está en Cronómetro, más arriba"));
		return;
	}
	if (row != PS4GameMenu::ROW_TIMER_BEST)
		s_timer_erase = false;
	switch (row)
	{
		case PS4GameMenu::ROW_VU1_FILTER:
			if (!s_vu1_candidates.empty())
			{
				const int count = static_cast<int>(s_vu1_candidates.size());
				s_vu1_index = static_cast<unsigned>((static_cast<int>(s_vu1_index) + delta % count + count) % count);
				PublishVu1FilterText();
			}
			break;
		case PS4GameMenu::ROW_GS_FILTER:
			if (!s_gs_candidates.empty())
			{
				const int count = static_cast<int>(s_gs_candidates.size());
				s_gs_index = static_cast<unsigned>((static_cast<int>(s_gs_index) + delta % count + count) % count);
				PublishGsFilterText();
			}
			break;
		case PS4GameMenu::ROW_TEXTURES:
			ApplyGameTextures(s_game_textures == 0);
			break;
		case PS4GameMenu::ROW_CHANGE_DISC:
			if (s_disc_paths.size() >= 2)
			{
				const int count = static_cast<int>(s_disc_paths.size());
				s_disc_index = static_cast<unsigned>((static_cast<int>(s_disc_index) + delta % count + count) % count);
				PublishDiscText();
			}
			break;
		case PS4GameMenu::ROW_PATCH:
		{
			if (!s_patch_infos.empty())
			{
				const int count = static_cast<int>(s_patch_infos.size());
				s_patch_index = static_cast<unsigned>((static_cast<int>(s_patch_index) + delta % count + count) % count);
				PublishPatchMenuText();
			}
			break;
		}
		case PS4GameMenu::ROW_CHEAT_GROUP: // 556 in the app
		{
			if (CheatGroupCount() > 1)
			{
				const int count = static_cast<int>(CheatGroupCount());
				s_cheat_group = static_cast<unsigned>((static_cast<int>(s_cheat_group) + delta % count + count) % count);
				s_cheat_index = 0;
				PublishCheatText();
			}
			break;
		}
		case PS4GameMenu::ROW_CHEATS: // compilation 58
		{
			if (CheatCount() > 0)
			{
				const int count = static_cast<int>(CheatCount());
				s_cheat_index = static_cast<unsigned>((static_cast<int>(s_cheat_index) + delta % count + count) % count);
				PublishCheatText();
			}
			break;
		}
		case PS4GameMenu::ROW_RESOLUTION:
		{
			const unsigned requested = static_cast<unsigned>(std::clamp(static_cast<int>(s_game_upscale) + delta,
				1, static_cast<int>(s_max_game_upscale)));
			if (requested == s_game_upscale)
				break;
			s_res_by_hand = true; // 464 in the app
			s_res_up_by_hand = requested > s_game_upscale; // 543
			const bool undone = s_res_gave_from != 0 && requested > s_game_upscale; // 481: they want the picture: for the next times too
			s_res_gave_from = s_res_for_rate = s_res_rate_kept = 0;
			EmuConfig.GS.UpscaleMultiplier = static_cast<float>(requested);
			MTGS::ApplySettings();
			ReadGameResolution();
			EmuConfig.GS.UpscaleMultiplier = static_cast<float>(s_game_upscale);
			// Applied above already; the file is for the next time the game starts, so PCSX2's layers need no reload.
			SavePlayerProfile("Internal resolution", [undone](INISettingsInterface& ini) {
				ini.SetFloatValue("EmuCore/GS", "upscale_multiplier", static_cast<float>(s_game_upscale));
				if (undone)
					ini.SetIntValue("Forja", "ResolucionCede", 0);
			}, false);
			ProbeLog("Internal resolution: requested=%ux applied=%ux menu_limit=%ux\n", requested, s_game_upscale, s_max_game_upscale);
			break;
		}
		case PS4GameMenu::ROW_ASPECT:
			s_game_aspect = static_cast<unsigned>((static_cast<int>(s_game_aspect) + delta + 5) % 5);
			ApplyGameAspect(s_game_aspect);
			SavePlayerProfile("Aspect ratio", [](INISettingsInterface& ini) {
				ini.SetStringValue("EmuCore/GS", "AspectRatio", Pcsx2Config::GSOptions::AspectRatioNames[std::min(s_game_aspect, 4u)]);
			}, false);
			break;
		case PS4GameMenu::ROW_STICK_DPAD: // 627 in the app
		{
			const int next = s_dpad_stick ? 0 : 1;
			SavePlayerProfile("D-pad and stick", [next](INISettingsInterface& ini) {
				if (next == (s_dpad_stick_all ? 1 : 0))
					ini.DeleteValue("Forja", "CrucetaPalanca"); // as in all the games
				else
					ini.SetIntValue("Forja", "CrucetaPalanca", next);
			}, false);
			ProbeLog("D-pad and left stick (627): %s in this game, %s in all\n", s_dpad_stick ? "changed" : "as they are", s_dpad_stick_all ? "changed" : "as they are");
			break;
		}
		case PS4GameMenu::ROW_VIBRATION: // 695 in the app
		{
			const int next = (s_vibration + delta + ForjaVibracion::Niveles) % ForjaVibracion::Niveles; // around: X only goes up
			SavePlayerProfile("Vibration", [next](INISettingsInterface& ini) {
				if (next == s_vibration_all)
					ini.DeleteValue("Forja", "Vibracion"); // as in all the games
				else
					ini.SetIntValue("Forja", "Vibracion", next);
			}, false);
			ProbeLog("Vibration (695): %d %% in this game, %d %% in all\n", ForjaVibracion::Porciento(s_vibration), ForjaVibracion::Porciento(s_vibration_all));
			break;
		}
		case PS4GameMenu::ROW_TIMER: // 723 in the app
		{
			if (!TimerGivesWay())
				break;
			const int before = s_timer_mode, next = (s_timer_mode + delta + ForjaCrono::Modos) % ForjaCrono::Modos;
			// Into and out of speedrun mode PCSX2's own keys change too (ForjaParejo::AjustesSpeedrun).
			SavePlayerProfile("Timer", [next](INISettingsInterface& ini) {
				if (next == ForjaCrono::No)
					ini.DeleteValue("Forja", "Crono");
				else
					ini.SetIntValue("Forja", "Crono", next);
			}, before == ForjaCrono::Speedrun || next == ForjaCrono::Speedrun);
			if (before == ForjaCrono::Speedrun || next == ForjaCrono::Speedrun)
			{
				VMManager::ReloadPatches(false, true, false, false);
				ReloadPatchMenu(); // what the menu has of them is what it writes when one is changed
				ReloadCheats();
			}
			ProbeLog("Timer (723): mode %d -> %d\n", before, s_timer_mode);
			break;
		}
		case PS4GameMenu::ROW_TIMER_BUTTONS:
			SavePlayerProfile("Timer's buttons", [next = (s_timer_keys + 1) % ForjaCrono::Formas](INISettingsInterface& ini) { ini.SetIntValue("Forja", "CronoBotones", next); }, false);
			break;
		case PS4GameMenu::ROW_TIMER_PLACE:
			SavePlayerProfile("Timer's corner", [next = (s_timer_place + delta + ForjaCrono::Lugares) % ForjaCrono::Lugares](INISettingsInterface& ini) { ini.SetIntValue("Forja", "CronoLugar", next); }, false);
			break;
		case PS4GameMenu::ROW_TIMER_BEST: // twice
			if (s_timer_erase)
			{
				s_timer.BorraMarca();
				s_timer_dirty = true;
				s_timer_retry = 0;
				s_game_menu_selection = PS4GameMenu::ROW_TIMER; // this one goes away
				TimerSave();
				TimerShow();
			}
			s_timer_erase = !s_timer_erase;
			break;
		case PS4GameMenu::ROW_BRIGHTNESS: // 579 in the app
		{
			const int now = g_forja_brightness.load(std::memory_order_relaxed), next = std::clamp(now + delta * 10, 50, 200);
			if (next != now)
				SavePlayerProfile("Brightness", [next](INISettingsInterface& ini) { ini.SetIntValue("Forja", "Brillo", next); }, false);
			break;
		}
		case PS4GameMenu::ROW_SHARPNESS:
			s_game_sharpness = static_cast<unsigned>((static_cast<int>(s_game_sharpness) + delta + 5) % 5);
			ApplyGameSharpness(s_game_sharpness, true);
			break;
		case PS4GameMenu::ROW_DEINTERLACE: // compilation 104
		{
			// Compilation 137: Auto, in a game with a factory mode, is that mode (the file keeps Auto: VMManager.cpp turns it again).
			constexpr int steps = static_cast<int>(std::size(ForjaDeinterlaceSteps));
			const int now = ForjaDeinterlaceAutoFactory() ? 0 : static_cast<int>(ForjaImageStep(ForjaDeinterlaceSteps, EmuConfig.GS.InterlaceMode));
			const int step = (now + delta + steps) % steps;
			const int factory = g_forja_deinterlace_factory.load(std::memory_order_relaxed);
			const bool auto_factory = ForjaDeinterlaceSteps[step].first == GSInterlaceMode::Automatic && factory > 0;
			EmuConfig.GS.InterlaceMode = auto_factory ? static_cast<GSInterlaceMode>(factory) : ForjaDeinterlaceSteps[step].first;
			g_forja_deinterlace_auto.store(auto_factory, std::memory_order_relaxed);
			MTGS::ApplySettings();
			MTGS::WaitGS(false, false, false);
			const int saved = static_cast<int>(ForjaDeinterlaceSteps[step].first);
			SavePlayerProfile("Deinterlace", [saved](INISettingsInterface& ini) {
				ini.SetIntValue("EmuCore/GS", "deinterlace_mode", saved);
			}, false);
			ProbeLog("Deinterlace applied: %d%s\n", static_cast<int>(EmuConfig.GS.InterlaceMode),
				auto_factory ? " (Auto: the game's factory mode)" : "");
			break;
		}
		case PS4GameMenu::ROW_TEXTURE_FILTER: // compilation 104
		{
			constexpr int steps = static_cast<int>(std::size(ForjaTextureFilterSteps));
			const int step = (static_cast<int>(ForjaImageStep(ForjaTextureFilterSteps, EmuConfig.GS.TextureFiltering)) + delta + steps) % steps;
			EmuConfig.GS.TextureFiltering = ForjaTextureFilterSteps[step].first;
			MTGS::ApplySettings();
			MTGS::WaitGS(false, false, false);
			SavePlayerProfile("Texture filter", [](INISettingsInterface& ini) {
				ini.SetIntValue("EmuCore/GS", "filter", static_cast<int>(EmuConfig.GS.TextureFiltering));
			}, false);
			ProbeLog("Texture filter applied: %d\n", static_cast<int>(EmuConfig.GS.TextureFiltering));
			break;
		}
		case PS4GameMenu::ROW_SCREEN_FILTER: // 663 in the app
		{
			constexpr int steps = static_cast<int>(std::size(ForjaScreenFilterSteps));
			const int step = (static_cast<int>(ForjaImageStep(ForjaScreenFilterSteps, EmuConfig.GS.TVShader)) + delta + steps) % steps;
			EmuConfig.GS.TVShader = ForjaScreenFilterSteps[step].first;
			MTGS::ApplySettings();
			MTGS::WaitGS(false, false, false);
			SavePlayerProfile("Screen filter", [](INISettingsInterface& ini) {
				ini.SetIntValue("EmuCore/GS", "TVShader", EmuConfig.GS.TVShader);
			}, false);
			ProbeLog("Screen filter applied: %d\n", static_cast<int>(EmuConfig.GS.TVShader));
			break;
		}
		case PS4GameMenu::ROW_OVERLAY:
			s_game_show_performance_overlay = !s_game_show_performance_overlay;
			ApplyPerformanceOverlay();
			break;
		case PS4GameMenu::ROW_EE_RATE:
		{
			const int now = ForjaCpuPs2::Paso(s_game_ee_rate, s_game_ee_fixed); // 628 in the app: over 130 % too
			const int requested = ForjaCpuPs2::Limitar(now + delta, HighCpuAllowed());
			if (requested != now)
				ApplyGameEEStep(requested);
			break;
		}
		case PS4GameMenu::ROW_VIDEO_MODE:
		{
			// Off, auto, 100, 75, 60, 50 and 36 % (VideoMenuValue's 0, 6, 1, 2, 3, 4 and 5; 100 and 75 % since compilation 51).
			// 562 in the app: Auto starts at 60 % (75 to 100 % with Boost Mode, GentleVideoStart) and finds its own, whatever was fixed before.
			static constexpr unsigned steps[] = {0, 6, 1, 2, 3, 4, 5};
			constexpr int count = static_cast<int>(std::size(steps));
			const unsigned current = VideoMenuValue();
			int position = 0;
			for (int i = 0; i < count; i++)
			{
				if (steps[i] == current)
					position = i;
			}
			const unsigned next = steps[(position + delta + count) % count];
			// A movie playing now keeps its rate until it ends; turned off, UpdateVideoMode gives the game's rate back.
			SavePlayerProfile("Video mode", [next](INISettingsInterface& ini) {
				ini.SetIntValue("Forja", "VideoMode", next == 0 ? 0 : next == 6 ? 2 : 1);
				if (next != 0 && next != 6)
					ini.SetIntValue("Forja", "VideoEECycleRate", 1 - static_cast<int>(next));
			}, false);
			break;
		}
		case PS4GameMenu::ROW_FRAME_GEN:
		{
			// No, yes, fluid ([Forja] FrameGen 0, 1, 2; compilation 40), "30 fijos" (3; 540 in the app).
			const int current = !g_orbis_fg_wanted ? 0 : s_fg_cap ? 3 : g_orbis_fg_fluid ? 2 : 1;
			const int next = (current + delta + 4) % 4;
			if (next != 0)
				s_frame_gen_blocked = false; // turned back on by hand after a hang guard
			g_orbis_fg_restart.fetch_add(1, std::memory_order_relaxed); // Forja 1.06: a change by hand undoes "off for this game"
			SavePlayerProfile("Frame generation", [next](INISettingsInterface& ini) { ini.SetIntValue("Forja", "FrameGen", next); ini.DeleteValue("Forja", "FrameGenApp"); },
				false);
			break;
		}
		case PS4GameMenu::ROW_FG_PASS: // 229 in the app: Nuevos / Clásicos ([Forja] FGPase 2 / 1); ApplyGameProfile takes it
		{
			if (s_fg_pass_old_marker)
				break;
			// 231 in the app: Mezcla, Nuevos, Clásicos (3, 2, 1), Left/Right through the three.
			static constexpr int order[3] = {3, 2, 1};
			const int current = g_forja_fg_pass.load(std::memory_order_relaxed);
			int at = 0;
			for (int i = 0; i < 3; i++)
				if (order[i] == current)
					at = i;
			const int next = order[(at + (delta < 0 ? 2 : 1)) % 3];
			SavePlayerProfile("Frame generation pass", [next](INISettingsInterface& ini) { ini.SetIntValue("Forja", "FGPase", next); }, false);
			ProbeLog("Frame generation pass (231 in the app): %s chosen in the menu\n", next == 3 ? "blend" : next == 2 ? "v2" : "the 136's");
			break;
		}
		case PS4GameMenu::ROW_CODE_AHEAD: // compilation 132: No / Sí ([Forja] CodigoListo); ApplyGameProfile takes it
		{
			const int next = s_code_ahead_game ? 0 : 1;
			SavePlayerProfile("Code ahead", [next](INISettingsInterface& ini) { ini.SetIntValue("Forja", "CodigoListo", next); }, false);
			break;
		}
		case PS4GameMenu::ROW_VU_JUMPS: // compilation 132: No / Sí ([Forja] SaltosVU1); the VU1's next blocks take it
		{
			const int next = s_vu_jumps_game ? 0 : 1;
			SavePlayerProfile("VU1 inline jumps", [next](INISettingsInterface& ini) { ini.SetIntValue("Forja", "SaltosVU1", next); }, false);
			break;
		}
		case PS4GameMenu::ROW_FG_MARGIN: // compilation 136: No / Sí ([Forja] FGConMargen); ApplyGameProfile takes it
		{
			const int next = s_fg_margin ? 0 : 1;
			SavePlayerProfile("Frame generation with room", [next](INISettingsInterface& ini) { ini.SetIntValue("Forja", "FGConMargen", next); }, false);
			break;
		}
		case PS4GameMenu::ROW_FRAME_PUSH: // compilation 132: No / Sí ([Forja] EmpujonCuadros); UpdateFramePush takes it
		{
			const int next = s_frame_push ? 0 : 1;
			SavePlayerProfile("Frame push", [next](INISettingsInterface& ini) { ini.SetIntValue("Forja", "EmpujonCuadros", next); }, false);
			break;
		}
		case PS4GameMenu::ROW_SAFE_MODE: // compilation 131: No / Parcial / Total ([Forja] ModoSeguro); ApplyGameProfile takes it
		{
			const int next = (s_safe_mode + delta + 3) % 3;
			// Total also changes two PCSX2 keys (VMManager.cpp), so the game's layer is read again going into it or out of it.
			SavePlayerProfile("Safe mode", [next](INISettingsInterface& ini) {
				ini.SetIntValue("Forja", "ModoSeguro", next);
				ini.DeleteValue("Forja", "GuardianApagadas"); // compilation 140: the player decides again
				ini.DeleteValue("Forja", "GuardianVersion");
				ini.DeleteValue("Forja", "ModoSeguroGuardian"); // 512 in the app
			}, next == 2 || s_safe_mode == 2 || s_ee_needed.top > 0 || s_ee_needed.phase == 1); // 512: what UpdateEERateNeeded gave goes back
			break;
		}
		case PS4GameMenu::ROW_CYCLE_SKIP: // compilation 100
		{
			// Compilation 103: no reload: only MTVU.cpp reads these, at every program. Reloading the game's settings reset the recompilers
			// for nothing: 5-15 s at ~10 % speed with each press (God of War II, 2026-10-31).
			constexpr int steps = static_cast<int>(std::size(ForjaCycleSkipSteps)) + 1; // compilation 140: and "Al vuelo" (no Auto)
			const int step = (static_cast<int>(ForjaCycleSkipStep()) + delta + steps) % steps;
			const int automatic = step < static_cast<int>(ForjaCycleSkipAutoStep) ? 0 : 2;
			// Compilation 105: Auto starts at no skip, what's best where the game can do without it. Compilation 109: UpdateCycleSkipAuto starts
			// it at the game's factory value instead (Guitar Hero III: 2).
			const int next = automatic ? 0 : ForjaCycleSkipSteps[step];
			SavePlayerProfile("EE cycle skip", [next, automatic](INISettingsInterface& ini) {
				ini.SetIntValue("EmuCore/Speedhacks", "EECycleSkip", next / 4);
				ini.SetIntValue("EmuCore/Speedhacks", "EECycleSkipQuarters", next % 4);
				ini.SetIntValue("EmuCore/Speedhacks", "EECycleSkipAuto", automatic);
			}, false);
			EmuConfig.Speedhacks.EECycleSkip = static_cast<u8>(next / 4);
			EmuConfig.Speedhacks.EECycleSkipQuarters = static_cast<u8>(next % 4);
			EmuConfig.Speedhacks.EECycleSkipAuto = static_cast<u8>(automatic);
			ProbeLog("EE cycle skip: requested=%d quarters, auto=%d\n", next, automatic);
			PublishCycleSkipText();
			break;
		}
		case PS4GameMenu::ROW_SPEED_LIMIT: // compilation 100
		{
			static constexpr float scalars[3] = {1.0f, 1.3f, 10.0f};
			const float now = EmuConfig.EmulationSpeed.NominalScalar;
			const int current = now > 2.0f ? 2 : now > 1.1f ? 1 : 0;
			const float next = scalars[(current + delta + 3) % 3];
			// Compilation 104: no reload, as Salto de ciclo in the 103: each press cost ~5 s at 8-15 % speed (God of War II, 2026-10-31).
			SavePlayerProfile("Speed limit", [next](INISettingsInterface& ini) { ini.SetFloatValue("Framerate", "NominalScalar", next); }, false);
			EmuConfig.EmulationSpeed.NominalScalar = next;
			VMManager::UpdateTargetSpeed();
			ProbeLog("Speed limit: requested=%.1f active=%.1f\n", next, EmuConfig.EmulationSpeed.NominalScalar);
			PublishSpeedLimitText();
			break;
		}
		case PS4GameMenu::ROW_CPU_AUTO:
		{
			// No, down to 75 %, 60 %, 50 %, 36 %, 31 % or 27 % ([Forja] CpuAuto 0, -1 ... -6). UpdateCpuAuto takes the change from here.
			const int next = (-s_cpu_auto_floor + delta + 7) % 7;
			SavePlayerProfile("CPU auto", [next](INISettingsInterface& ini) { ini.SetIntValue("Forja", "CpuAuto", -next); }, false);
			break;
		}
		case PS4GameMenu::ROW_REPORT: // compilation 77: the player's word for the report, not saved
			s_report_rating = (s_report_rating + REPORT_RATING_COUNT + delta) % REPORT_RATING_COUNT;
			s_report_rating_chosen = true;
			break;
		case PS4GameMenu::ROW_REPORT_ISSUE: // compilation 80: what went wrong, not saved either
		{
			const bool pad = ReportAsksPad();
			s_report_issue = (s_report_issue + REPORT_ISSUE_COUNT + delta) % REPORT_ISSUE_COUNT;
			if (pad != ReportAsksPad())
				s_report_where = -1; // 697 in the app: the row below changes its list
			break;
		}
		case PS4GameMenu::ROW_REPORT_WHERE: // compilation 88: where it shows
		{
			const int count = ReportAsksPad() ? REPORT_PAD_COUNT : REPORT_WHERE_COUNT; // 697 in the app
			s_report_where = s_report_where < 0 ? (delta > 0 ? 0 : count - 1) : (s_report_where + count + delta) % count;
			break;
		}
		case PS4GameMenu::ROW_REPORT_COMMENT: // compilation 87: a ready phrase as the comment
			s_report_phrase = s_report_phrase < 0 ? (delta > 0 ? 0 : REPORT_PHRASE_COUNT - 1) :
			                                        (s_report_phrase + REPORT_PHRASE_COUNT + delta) % REPORT_PHRASE_COUNT;
			s_report_comment = ForjaLang::T(REPORT_PHRASES[s_report_phrase]);
			break;
		case PS4GameMenu::ROW_PLAYERS: // 563 in the app: Auto / 2 / 4; ChooseMultitap takes it when the game starts over
		{
			const int next = (std::clamp(s_profile.multitap, 0, 2) + delta + 3) % 3;
			SavePlayerProfile("Players", [next](INISettingsInterface& ini) { ini.SetIntValue("Forja", "Multitap", next); }, false);
			break;
		}
		case PS4GameMenu::ROW_ACHIEVEMENTS: // 570 in the app
			ToggleAchievements();
			break;
		case PS4GameMenu::ROW_VOICE_MIC: // 682 in the app
			ForjaVoz::Micro(!ForjaVoz::Ver().micro);
			break;
		case PS4GameMenu::ROW_VOICE_VOLUME:
			ForjaVoz::Volumen(delta);
			break;
		case PS4GameMenu::ROW_VOICE_P1:
		case PS4GameMenu::ROW_VOICE_P2:
		case PS4GameMenu::ROW_VOICE_P3:
		case PS4GameMenu::ROW_VOICE_P4:
			ForjaVoz::Callar(static_cast<int>(row - PS4GameMenu::ROW_VOICE_P1));
			break;
		case PS4GameMenu::ROW_NET_MODE: // compilation 144: No / Internet / Sala LAN
		{
			const int next = (NetMode() + delta + 3) % 3;
			SavePlayerProfile("Network mode", [next](INISettingsInterface& ini) {
				ini.SetBoolValue("DEV9/Eth", "EthEnable", next != 0);
				if (next != 0)
					ini.SetStringValue("DEV9/Eth", "EthApi", next == 1 ? "Sockets" : "Forja LAN");
			}, true);
			ProbeLog("Network: mode %d (0 off, 1 internet, 2 room)\n", next);
			break;
		}
		case PS4GameMenu::ROW_NET_UPNP: // compilation 144: the router's port, only with the player's Sí
		{
			const bool next = !EmuConfig.DEV9.LanUPnP;
			SavePlayerProfile("Network UPnP", [next](INISettingsInterface& ini) { ini.SetBoolValue("DEV9/ForjaLAN", "UPnP", next); }, true);
			break;
		}
		case PS4GameMenu::ROW_CROWD: // compilation 82: the crowd in software every 1, 2, 4 or 8 passes ([Forja] PublicoCada); 137: Al vuelo
		{
			if (!GameDrawsCrowdInSoftware())
				break;
			constexpr int count = static_cast<int>(std::size(CROWD_EVERY_STEPS));
			int position = 0;
			for (int i = 0; i < count; i++)
			{
				if (CROWD_EVERY_STEPS[i] == s_crowd_every)
					position = i;
			}
			const int next = static_cast<int>(CROWD_EVERY_STEPS[(position + delta + count) % count]);
			SavePlayerProfile("Crowd", [next](INISettingsInterface& ini) { ini.SetIntValue("Forja", "PublicoCada", next); }, false);
			break;
		}
		case PS4GameMenu::ROW_BIG_MEMORY: // 626 in the app: PCSX2's key; memSetExtraMemMode reads it when the game starts
		{
			const bool next = !EmuConfig.Cpu.ExtraMemory;
			SavePlayerProfile("Extra memory", [next](INISettingsInterface& ini) {
				if (next)
					ini.SetBoolValue("EmuCore/CPU", "ExtraMemory", true);
				else
					ini.DeleteValue("EmuCore/CPU", "ExtraMemory");
			}, true);
			ProbeLog("Extra PS2 memory (626): asked for=%d, state now=%d\n", next ? 1 : 0, g_forja_extra_memory.load(std::memory_order_relaxed));
			break;
		}
		case PS4GameMenu::ROW_FPU_EXACT: // compilation 120: PCSX2's key, so the game layer is reloaded (the recompilers start over)
		{
			// Turning it on needs the two lighter modes too (Pcsx2Config::RecompilerOptions::ApplySanityCheck resets all three
			// otherwise); turning it off keeps them as the GameDB left them (Bully: 3 -> 2, the extra overflow stays).
			const bool next = !EmuConfig.Cpu.Recompiler.fpuFullMode;
			SavePlayerProfile("FPU exact", [next](INISettingsInterface& ini) {
				if (next)
				{
					ini.SetBoolValue("EmuCore/CPU/Recompiler", "fpuOverflow", true);
					ini.SetBoolValue("EmuCore/CPU/Recompiler", "fpuExtraOverflow", true);
				}
				ini.SetBoolValue("EmuCore/CPU/Recompiler", "fpuFullMode", next);
			}, true);
			ProbeLog("FPU exact: requested=%d active=%d overflow=%d extra=%d\n", next ? 1 : 0, EmuConfig.Cpu.Recompiler.fpuFullMode ? 1 : 0,
				EmuConfig.Cpu.Recompiler.fpuOverflow ? 1 : 0, EmuConfig.Cpu.Recompiler.fpuExtraOverflow ? 1 : 0);
			break;
		}
		case PS4GameMenu::ROW_IOP_FAST: // compilation 120: No / Sí ([Forja] IopRapido); ApplyGameProfile takes it
		{
			const int next = s_iop_fast ? 0 : 1;
			SavePlayerProfile("IOP fast writes", [next](INISettingsInterface& ini) { ini.SetIntValue("Forja", "IopRapido", next); }, false);
			break;
		}
		case PS4GameMenu::ROW_IOP_SLEEP: // compilation 122: No / Sí ([Forja] IopDormido); ApplyGameProfile takes it
		{
			const int next = s_iop_sleep_game ? 0 : 1;
			SavePlayerProfile("IOP asleep in the game", [next](INISettingsInterface& ini) { ini.SetIntValue("Forja", "IopDormido", next); }, false);
			break;
		}
		case PS4GameMenu::ROW_VU1_FAST: // compilation 126: PCSX2's keys, so the game layer is reloaded (the VU recompilers start over)
		{
			// On: the flag hack and no clamping. Off (compilation 127, when the global is already without clamping): the clamp back, and the
			// flag hack and the extra clamps from the GameDB or the global values.
			const bool next = !Vu1FastOn();
			SavePlayerProfile("VU1 fast", [next](INISettingsInterface& ini) {
				if (next)
				{
					ini.SetBoolValue("EmuCore/Speedhacks", "vuFlagHack", true);
					ini.SetBoolValue("EmuCore/CPU/Recompiler", "vu1Overflow", false);
					ini.SetBoolValue("EmuCore/CPU/Recompiler", "vu1ExtraOverflow", false);
					ini.SetBoolValue("EmuCore/CPU/Recompiler", "vu1SignOverflow", false);
				}
				else
				{
					ini.DeleteValue("EmuCore/Speedhacks", "vuFlagHack");
					ini.SetBoolValue("EmuCore/CPU/Recompiler", "vu1Overflow", true);
					ini.DeleteValue("EmuCore/CPU/Recompiler", "vu1ExtraOverflow");
					ini.DeleteValue("EmuCore/CPU/Recompiler", "vu1SignOverflow");
				}
			}, true);
			ProbeLog("VU1 fast: requested=%d active=%d flag_hack=%d vu1_clamp=%d\n", next ? 1 : 0, Vu1FastOn() ? 1 : 0,
				EmuConfig.Speedhacks.vuFlagHack ? 1 : 0, EmuConfig.Cpu.Recompiler.vu1Overflow ? 1 : 0);
			break;
		}
		case PS4GameMenu::ROW_LIGHT_GFX: // 224 in the app: [EmuCore/GS] hw_mipmap and accurate_blending_unit for this game (the settings reload)
		{
			const bool next = !LightGraphicsOn();
			SavePlayerProfile("Light graphics", [next](INISettingsInterface& ini) {
				ini.SetBoolValue("EmuCore/GS", "hw_mipmap", !next);
				ini.SetIntValue("EmuCore/GS", "accurate_blending_unit", static_cast<int>(next ? AccBlendLevel::Minimum : AccBlendLevel::Basic));
			}, true);
			ProbeLog("Light graphics (224 in the app): requested=%d mipmaps=%d blending=%d\n", next ? 1 : 0, EmuConfig.GS.HWMipmap ? 1 : 0,
				static_cast<int>(EmuConfig.GS.AccurateBlendingUnit));
			break;
		}
		case PS4GameMenu::ROW_FREE_FRAME: // 404 in the app: No / Sí ([Forja] CuadroLibre); ApplyGameProfile takes it
		{
			const int next = s_free_frame.mode != 0 ? 0 : 1;
			SavePlayerProfile("60 FPS where they fit", [next](INISettingsInterface& ini) { ini.SetIntValue("Forja", "CuadroLibre", next); }, false);
			break;
		}
		case PS4GameMenu::ROW_GS_REPEAT: // 322 in the app (test version): No / Medir / Sí / A/B ([Forja] GSDibujoRepetido); ApplyGameProfile takes it
		{
			const int next = (s_gs_rep + (delta < 0 ? 3 : 1)) % 4;
			SavePlayerProfile("GS repeated draw", [next](INISettingsInterface& ini) { ini.SetIntValue("Forja", "GSDibujoRepetido", next); }, false);
			ProbeLog("GS repeated draw (322 in the app): requested=%d active=%d\n", next, s_gs_rep);
			break;
		}
		case PS4GameMenu::ROW_SKIP_REPEATS: // compilation 128: PCSX2's [EmuCore/GS] SkipDuplicateFrames for this game (the settings reload)
		{
			const bool next = !EmuConfig.GS.SkipDuplicateFrames;
			SavePlayerProfile("Skip repeats", [next](INISettingsInterface& ini) { ini.SetBoolValue("EmuCore/GS", "SkipDuplicateFrames", next); }, true);
			ProbeLog("Skip repeated presents: requested=%d active=%d\n", next ? 1 : 0, EmuConfig.GS.SkipDuplicateFrames ? 1 : 0);
			break;
		}
		case PS4GameMenu::ROW_DISC_NO_WAIT: // compilation 130: No / Sí ([Forja] DiscoSinEsperas); CDVD.cpp reads it at the next read
		{
			const int next = s_disc_no_wait_game ? 0 : 1;
			SavePlayerProfile("Disc without waits", [next](INISettingsInterface& ini) { ini.SetIntValue("Forja", "DiscoSinEsperas", next); }, false);
			break;
		}
		case PS4GameMenu::ROW_CPU_SEAMLESS: // compilation 128: No / Sí ([Forja] CpuSinTirones); the profile's apply resets the EE recompiler
		{
			const int next = s_cpu_seamless_game ? 0 : 1;
			SavePlayerProfile("CPU seamless", [next](INISettingsInterface& ini) { ini.SetIntValue("Forja", "CpuSinTirones", next); }, false);
			break;
		}
		case PS4GameMenu::ROW_EFFECTS_AHEAD: // compilation 127: No / Sí ([Forja] EfectosListos); the GS thread makes the list's next start
		{
			const int next = s_effects_ahead_game ? 0 : 1;
			SavePlayerProfile("Effects ahead", [next](INISettingsInterface& ini) { ini.SetIntValue("Forja", "EfectosListos", next); }, false);
			break;
		}
		case PS4GameMenu::ROW_FAST_CODE_CHECK: // compilation 124: No / Sí ([Forja] RevisionRapida); the recompiler starts over in the new mode
		{
			const int next = s_fast_code_game ? 0 : 1;
			SavePlayerProfile("Fast code check", [next](INISettingsInterface& ini) { ini.SetIntValue("Forja", "RevisionRapida", next); }, false);
#if defined(PCSX2_PS4_VM_BOOT_JIT)
			const bool skip = s_fast_code_marker || s_fast_code_game;
			if (skip != g_ps4_skip_smc_checks && VMManager::GetDiscCRC() != 0)
			{
				g_ps4_skip_smc_checks = skip;
				g_ps4_bytecopy_fusion = skip && !ForjaParejo::Marca("/data/ForjaSX2/vm-no-bytecopy-fusion");
				Cpu->Reset();
				ProbeLog("EE JIT manual SMC validation: %s (the game's row; recompiler reset)\n", skip ? "relaxed" : "exact");
			}
#endif
			break;
		}
		case PS4GameMenu::ROW_CPU_AUTO_UP: // compilation 122: No / Sí ([Forja] CpuAutoSube)
		{
			const int next = s_cpu_auto_up ? 0 : 1;
			SavePlayerProfile("CPU auto back up", [next](INISettingsInterface& ini) { ini.SetIntValue("Forja", "CpuAutoSube", next); }, false);
			break;
		}
		case PS4GameMenu::ROW_SW_JIT: // compilation 117: No / Sí ([Forja] TraductorSoftware); ApplyGameProfile takes it
		{
			const int next = s_sw_jit ? 0 : 1;
			SavePlayerProfile("Software draws JIT", [next](INISettingsInterface& ini) { ini.SetIntValue("Forja", "TraductorSoftware", next); }, false);
			break;
		}
		case PS4GameMenu::ROW_DRAW_THREAD: // compilation 116: No / Sí ([Forja] GrabarEnOtroHilo); ApplyGameProfile takes it
		{
			const int next = s_draw_thread ? 0 : 1;
			SavePlayerProfile("Draw thread", [next](INISettingsInterface& ini) { ini.SetIntValue("Forja", "GrabarEnOtroHilo", next); }, false);
			break;
		}
		case PS4GameMenu::ROW_GS_SKIP:
		{
			// No, auto, one frame in two ([Forja] SaltarCuadros 0, 1, 2; compilation 47), and without the guard (3, compilation 82).
			// ApplyGameProfile takes it from the file.
			int next = (s_gs_skip_mode + delta + 6) % 6; // compilation 88: "2 de 3" too; 90: "Al vuelo"
			if (next == 1) // compilation 140: no old Auto any more
				next = delta > 0 ? 2 : 0;
			SavePlayerProfile("GS skip", [next](INISettingsInterface& ini) { ini.SetIntValue("Forja", "SaltarCuadros", next); }, false);
			break;
		}
		case PS4GameMenu::ROW_CORES:
		{
			constexpr int count = static_cast<int>(std::size(CORE_PLANS));
			const int current = static_cast<int>(CoresMenuValue());
			const int next = current < count ? (current + delta + count) % count : 0;
			const char* plan = CORE_PLANS[next];
			SavePlayerProfile("Cores", [plan](INISettingsInterface& ini) { ini.SetStringValue("Forja", "Nucleos", plan); }, false);
			RepinWorkersForProfile();
			break;
		}
		default:
			break;
	}
}

static void RefreshStateSlot()
{
	const std::string serial = VMManager::GetDiscSerial();
	const u32 crc = VMManager::GetDiscCRC();
	s_state_slot_used = VMManager::HasSaveStateInSlot(serial.c_str(), crc, static_cast<s32>(s_state_slot + 1));
	// Compilation 58: when the slot was saved, for the Guardar and Cargar rows (as M33's slot card; its picture comes later).
	std::string date;
	struct stat info{};
	if (s_state_slot_used &&
		stat(VMManager::GetSaveStateFileName(serial.c_str(), crc, static_cast<s32>(s_state_slot + 1)).c_str(), &info) == 0)
	{
		char text[40] = "";
		const std::time_t when = info.st_mtime;
		if (const std::tm* tm = std::localtime(&when))
			std::strftime(text, sizeof(text), ForjaLang::T("%d/%m a las %H:%M"), tm); // strftime: any translation is safe
		date = text;
	}
	PS4GameMenu::SetStateSlotDate(date);
}

// A movie's lowered EE rate is not part of a save state: put the game's own rate back before a load or a restart, which
// both clear the recompilers, so the new blocks get it.
static void EndVideoModeForStateChange()
{
	if (!s_video_active)
		return;
	EmuConfig.Speedhacks.EECycleRate = static_cast<decltype(EmuConfig.Speedhacks.EECycleRate)>(s_video_saved_rate);
	s_video_active = false;
	s_video_busy_checks = 0;
	ForjaEndMovieSettings(); // compilation 67
}

// Forja SX2: "Guardar estado". The menu has the VM paused, outside VMManager::Execute, so the state is consistent; it is
// zipped on this thread (about a second) so the row can say at once how it went.
static void SaveGameState()
{
	const s32 slot = static_cast<s32>(s_state_slot + 1);
	bool failed = false;
	std::string failure;
	const auto t0 = Common::Timer::GetCurrentValue();
	ForjaAnimHalfRestore(); // 174 in the app
	VMManager::SaveStateToSlot(slot, false, [&failed, &failure](const std::string& error) {
		failed = true;
		failure = error;
	});
	s_state_action = failed ? PS4GameMenu::STATE_SAVE_FAILED : PS4GameMenu::STATE_SAVED;
	RefreshStateSlot();
	ProbeLog("Save state: slot %d %s in %.0f ms %s\n", slot, failed ? "FAILED" : "saved",
		Common::Timer::ConvertValueToMilliseconds(Common::Timer::GetCurrentValue() - t0), failure.c_str());
}

// Compilation 61: a save state that does not load well (Crash Nitro Kart's slot 1, saved with build 46, 2026-10-20: the VU1
// sent the GS broken packets and the game hung, every try). Before a load the moment the player is in goes to
// sstates/<serial> (<crc>).deshacer.p2s; CheckLoadedState watches the first 20 s and RevertLoadedState goes back there.
extern std::atomic<u32> g_forja_gif_exceeded;
static std::string s_state_undo_path;
static double s_state_check_since = 0.0; // 0: no load being watched
static u32 s_state_check_gif = 0;
static s32 s_state_check_slot = 0;
static bool s_state_revert_pending = false;

// Forja SX2: "Cargar estado". True when the game goes on from the loaded moment (the menu then closes).
static bool LoadGameState()
{
	const s32 slot = static_cast<s32>(s_state_slot + 1);
	if (!s_state_slot_used)
	{
		s_state_action = PS4GameMenu::STATE_EMPTY;
		return false;
	}
	EndVideoModeForStateChange();
	const auto t0 = Common::Timer::GetCurrentValue();
	// Compilation 61: the moment the player is in, kept in case the slot does not load well (CheckLoadedState).
	s_state_undo_path = Path::Combine(EmuFolders::Savestates,
		fmt::format("{} ({:08X}).deshacer.p2s", VMManager::GetDiscSerial(), VMManager::GetDiscCRC()));
	bool undo = true;
	ForjaAnimHalfRestore(); // 174 in the app
	VMManager::SaveState(s_state_undo_path.c_str(), false, false, [&undo](const std::string& why) {
		undo = false;
		ProbeLog("Save state: the moment before the load could not be kept (%s)\n", why.c_str());
	});
	const double undo_ms = Common::Timer::ConvertValueToMilliseconds(Common::Timer::GetCurrentValue() - t0);
	Error error;
	const bool loaded = VMManager::LoadStateFromSlot(slot, false, &error);
	// Compilation 146 had a notice here for a state older than the memory card; Joseph (2026-11-18): "no quiero que esté ahí molestando
	// a los jugadores". Gone.
	if (!loaded)
		s_state_action = PS4GameMenu::STATE_LOAD_FAILED;
	if (loaded)
	{
		AnalogForOtherPlaces(); // 563 in the app: a state saved without the multitap has made them anew
		ForjaSession::NoteStateLoad(); // compilation 130: the summary's memory growth leaves the load's own jump out
		s_forja_techo_load_grace.store(true, std::memory_order_relaxed); // 164 in the app: the load's stall doesn't lift the ceiling
	}
	ProbeLog("Save state: slot %d %s in %.0f ms (the moment before kept in %.0f ms: %d) %s\n", slot, loaded ? "loaded" : "LOAD FAILED",
		Common::Timer::ConvertValueToMilliseconds(Common::Timer::GetCurrentValue() - t0), undo_ms, undo ? 1 : 0,
		loaded ? "" : error.GetDescription().c_str());
	if (loaded && undo)
	{
		s_state_check_since = s_run_timer.GetTimeSeconds();
		s_state_check_gif = g_forja_gif_exceeded.load(std::memory_order_relaxed);
		s_state_check_slot = slot;
	}
	else
	{
		s_state_check_since = 0.0;
		unlink(s_state_undo_path.c_str());
	}
	return loaded;
}

// Compilation 61: with the game running, after a load. Over 3000 broken PATH1 packets in its first 20 s mean the state does not
// load well (Crash Nitro Kart's slot 1 said it 25,000 times in ten seconds, then hung); the VM pauses and VMHostPoll goes
// back to the moment before (RevertLoadedState). After 20 s the kept moment is deleted. A game that plays well can say it
// too: God of War II, 911 times in two minutes of play (2026-10-18), ~150 in 20 s, far under 3000.
static void CheckLoadedState(double elapsed)
{
	if (s_state_check_since <= 0.0)
		return;
	const u32 broken = g_forja_gif_exceeded.load(std::memory_order_relaxed) - s_state_check_gif;
	if (broken > 3000)
	{
		ProbeLog("Save state: slot %d does not load well (%u broken GS packets in %.1f s); going back to the moment before\n",
			s_state_check_slot, broken, elapsed - s_state_check_since);
		s_state_check_since = 0.0;
		s_state_revert_pending = true;
		VMManager::SetPaused(true);
	}
	else if (elapsed - s_state_check_since > 20.0)
	{
		ProbeLog("Save state: slot %d loaded well (%u broken GS packets in 20 s)\n", s_state_check_slot, broken);
		s_state_check_since = 0.0;
		unlink(s_state_undo_path.c_str());
	}
}

// Compilation 61: with the VM paused by CheckLoadedState. The game goes on from where the player was before the load, and the
// Cargar estado row says the slot is damaged (the file stays: nothing of the player's is deleted).
static void RevertLoadedState()
{
	s_state_revert_pending = false;
	EndVideoModeForStateChange();
	Error error;
	const bool back = VMManager::LoadState(s_state_undo_path.c_str(), &error);
	if (back)
		AnalogForOtherPlaces(); // 564 in the app: as LoadGameState
	s_forja_techo_load_grace.store(true, std::memory_order_relaxed); // 164 in the app
	unlink(s_state_undo_path.c_str());
	s_state_action = PS4GameMenu::STATE_LOAD_DAMAGED;
	ProbeLog("Save state: back to the moment before slot %d: %s %s\n", s_state_check_slot, back ? "done" : "FAILED",
		back ? "" : error.GetDescription().c_str());
	if (!s_game_menu_open)
		VMManager::SetPaused(false);
}

// Forja SX2 (2026-12-22): the automatic test (ForjaAutoprueba.h). AutotestPick chooses the step at the app's start, AutotestTick
// (VMHostPoll) loads the step's slot after the game's start, counts its seconds and stops the VM; RunVM's exit starts the app
// again for the next step (s_return_to_main_menu, as the menu's Biblioteca). The slot is loaded the way the menu loads one
// (LoadGameState: the moment before kept, CheckLoadedState watching 20 s), and only from the paused loop, outside the EE's run.
// Every way a step can end writes its line once (s_autotest_closer): its time up, a pause nobody of ours asked for (an EE or
// IOP error pauses the VM and nothing resumes it), the VM that never started, the player's Biblioteca or Salir, or a frozen game
// (HangWatch, from its own thread, after kAutotestHangSeconds without frames).
enum AutotestPhase
{
	AUTOTEST_NONE,
	AUTOTEST_BOOTING, // the game starts; the slot loads once its ELF runs (kAutotestBootSeconds at least)
	AUTOTEST_LOADING, // paused by AutotestTick; the paused loop loads the slot
	AUTOTEST_MEASURING,
	AUTOTEST_SAVING, // paused by the step's guardar@; the paused loop saves the slot and the measure goes on
	AUTOTEST_STOPPING, // paused by AutotestTick; the paused loop stops the VM (as the menu's Biblioteca)
	AUTOTEST_ENDED,
};
static constexpr double kAutotestBootSeconds = 8.0;
static constexpr double kAutotestBootGiveUp = 90.0; // an ELF never seen: the load is tried anyway
static constexpr double kAutotestForeignPause = 3.0;
static constexpr double kAutotestSlack = 180.0; // boot + the step's seconds + this: the step ends whatever happens
static ForjaAutotest::Plan s_autotest_plan; // written before the VM starts, read-only afterwards (HangWatch reads it)
static int s_autotest_step = -1; // the same
static AutotestPhase s_autotest_phase = AUTOTEST_NONE;
static double s_autotest_since = 0.0;
static double s_autotest_measured = 0.0;
static const char* s_autotest_result = "ok";
static double s_autotest_paused_since = -1.0;
static bool s_autotest_touched = false; // the player opened the menu before or while it measured
static bool s_autotest_close_app = false; // al_terminar=salir and the plan ended inside AutotestPick
static std::string s_autotest_label; // the loading screen's "Prueba automática: paso X de Y"
// Who wrote the step's end: 0 nobody yet, 1 the CPU thread, 2 HangWatch (the game froze; the CPU thread may never come back).
static std::atomic<int> s_autotest_closer{0};
static std::mutex s_autotest_files; // the same two threads writing the step's line and the progress
// True only while RunVM's paused loop calls VMHostPoll: a VM just paused can still poll once from inside the EE's run.
static bool s_host_poll_outside_ee = false;

// The step's boton@, palo@, foto@ and guardar@ (the lab channel's options). The pad is what VMHostPoll adds to the controller's.
static size_t s_autotest_done = 0; // bit i: the step's action i (foto, guardar) was done
static int s_autotest_save_slot = 0;
static int s_autotest_load_slot = 0; // 526 in the app, cargar@: the slot to load in the middle of the step
static bool s_autotest_stuck = false; // 526: the game stopped drawing (AutotestStuck); nothing is loaded over it
static std::string s_autotest_save_file; // 524 in the app: the state of a game that stopped drawing (AutotestStuck)
static bool s_autotest_pad_on = false;

static void AutotestSetButton(OrbisPadData& pad, const std::string& name)
{
	struct Named
	{
		const char* name;
		u32 mask;
	};
	static constexpr Named buttons[] = {{"cross", ORBIS_PAD_BUTTON_CROSS}, {"circle", ORBIS_PAD_BUTTON_CIRCLE},
		{"square", ORBIS_PAD_BUTTON_SQUARE}, {"triangle", ORBIS_PAD_BUTTON_TRIANGLE}, {"up", ORBIS_PAD_BUTTON_UP},
		{"down", ORBIS_PAD_BUTTON_DOWN}, {"left", ORBIS_PAD_BUTTON_LEFT}, {"right", ORBIS_PAD_BUTTON_RIGHT}, {"l1", ORBIS_PAD_BUTTON_L1},
		{"r1", ORBIS_PAD_BUTTON_R1}, {"l3", ORBIS_PAD_BUTTON_L3}, {"r3", ORBIS_PAD_BUTTON_R3}, {"start", ORBIS_PAD_BUTTON_OPTIONS},
		{"select", ORBIS_PAD_BUTTON_TOUCH_PAD},
		{"l3r3", ORBIS_PAD_BUTTON_L3 | ORBIS_PAD_BUTTON_R3}};
	if (name == "l2")
		pad.analogButtons.l2 = 255;
	else if (name == "r2")
		pad.analogButtons.r2 = 255;
	for (const Named& button : buttons)
		if (name == button.name)
			pad.buttons |= button.mask;
}

// 556 in the app: while a game's button code is being pressed (StartTypingCheat), what the pad gives the game: the code's button in place of
// the player's, whose sticks go on. Each button is down for 5 of the PS2's vsyncs and up for 5 more, counted from when the poll gave it, so a
// game at 15 frames a second or more sees every one of them; half a second first, for the picture to come back from the menu.
static bool TypeCheat(OrbisPadData& pad, bool pad_read)
{
	if (s_typed_buttons.empty())
		return false;
	s_timer_typed = true; // 723 in the app
	if (g_FrameCount - s_typed_since >= (s_typed_step < 0 ? 30u : 5u))
	{
		s_typed_step++;
		s_typed_since = g_FrameCount;
	}
	const size_t button = static_cast<size_t>(std::max(s_typed_step, 0)) / 2;
	if (button >= s_typed_buttons.size())
	{
		ProbeLog("Cheats: the %zu buttons were pressed\n", s_typed_buttons.size());
		s_typed_buttons.clear();
		return false;
	}
	pad.buttons = 0;
	pad.analogButtons.l2 = pad.analogButtons.r2 = 0;
	if (!pad_read)
		pad.leftStick.x = pad.leftStick.y = pad.rightStick.x = pad.rightStick.y = 128;
	if (s_typed_step >= 0 && s_typed_step % 2 == 0)
		AutotestSetButton(pad, s_typed_buttons[button]);
	return true;
}

static const ForjaAutotest::Step* AutotestCurrentStep()
{
	if (s_autotest_step < 0 || s_autotest_step >= static_cast<int>(s_autotest_plan.steps.size()))
		return nullptr;
	return &s_autotest_plan.steps[static_cast<size_t>(s_autotest_step)];
}

// 569 in the app, the lab's hands over the library: [Forja] EnLinea=3 and EnLineaBotones="4:down,5:cross,7:foto,9:texto=ABCD": seconds since the
// library opened and what to press, a picture of the whole screen, or what the PS4's keyboard gives next.
struct LibraryAct
{
	double at;
	std::string what;
	bool done;
};
static std::vector<LibraryAct> s_library_acts;
static std::string s_library_text;
static double s_library_since = 0;
extern std::string g_forja_screen_photo; // GSDeviceVK.cpp

static void ScreenPhoto(const std::string& name)
{
	mkdir(ForjaLab::PhotoFolder, 0777);
	const std::string path = fmt::format("{}/{}.png", ForjaLab::PhotoFolder, Path::SanitizeFileName(name));
	ProbeLog("Autotest: a picture of the screen into %s\n", path.c_str());
	MTGS::RunOnGSThread([path]() { g_forja_screen_photo = path; });
}

// name: what the pictures are called ("biblioteca"; 570 in the app: "menu", the hands over the game's).
static unsigned LabButtons(const char* name)
{
	if (s_library_acts.empty())
		return 0;
	const double now = Common::Timer::ConvertValueToSeconds(Common::Timer::GetCurrentValue());
	if (s_library_since == 0)
		s_library_since = now;
	OrbisPadData pad{};
	for (LibraryAct& act : s_library_acts)
	{
		const double since = now - s_library_since - act.at;
		if (since < 0 || act.done)
			continue;
		if (act.what == "foto")
			ScreenPhoto(fmt::format("{}-{}-{:.1f}s", s_autotest_plan.id, name, act.at));
		else if (act.what.starts_with("texto="))
			s_library_text = act.what.substr(6);
		else if (act.what.starts_with("red="))
			ForjaLogros::ProbarRed(act.what.substr(4));
		else if (since < 0.15)
		{
			AutotestSetButton(pad, act.what);
			continue;
		}
		act.done = true;
	}
	return pad.buttons;
}
unsigned ForjaLibraryButtons() { return LabButtons("biblioteca"); }

static void LabScript(const std::string& script)
{
	s_library_acts.clear();
	s_library_since = 0;
	for (const std::string_view act : StringUtil::SplitString(script, ',', true))
		if (const size_t colon = act.find(':'); colon != std::string_view::npos)
			s_library_acts.push_back({StringUtil::FromChars<double>(act.substr(0, colon)).value_or(0), std::string(act.substr(colon + 1)), false});
}

static void PublishGameMenu();
// 570 in the app, the lab's hands over the game's menu: [Forja] MenuBotones, written as EnLineaBotones; seconds since the step is measured.
static unsigned MenuLabButtons(bool measuring)
{
	static int s_read = -1;
	if (!s_lab_channel || !measuring)
		return 0;
	if (s_read != s_autotest_step)
	{
		s_read = s_autotest_step;
		MemorySettingsInterface lab;
		std::string script;
		if (ForjaGameProfile::MergeLab(lab))
			lab.GetStringValue("Forja", "MenuBotones", &script);
		LabScript(script);
	}
	const auto photos = [] { return std::count_if(s_library_acts.begin(), s_library_acts.end(), [](const LibraryAct& a) { return a.done && a.what == "foto"; }); };
	const auto before = photos();
	const unsigned buttons = LabButtons("menu");
	if (s_game_menu_open && photos() != before) // paused, the picture needs one more frame
		PublishGameMenu();
	return buttons;
}

static bool AutotestLibrary()
{
	MemorySettingsInterface lab;
	int mode = 0, secret = 0;
	std::string script;
	if (!s_lab_channel || !AutotestCurrentStep() || !ForjaGameProfile::MergeLab(lab) || !lab.GetIntValue("Forja", "EnLinea", &mode) || mode != 3 ||
		!lab.GetStringValue("Forja", "EnLineaBotones", &script))
		return false;
	lab.GetIntValue("Forja", "EnLineaSecreto", &secret);
	ForjaEnLinea::g_secreto_de_prueba = static_cast<u32>(secret);
	LabScript(script);
	ProbeLog("Autotest: the library opens with %zu things to press\n", s_library_acts.size());
	return !s_library_acts.empty();
}

// 569 in the app: for the library (GameMenu.h).
bool ForjaKeyboardOpen(const char* title, const std::string& current, int kind)
{
	if (!s_library_text.empty())
		return true;
	OrbisUserServiceUserId user = s_pad1_user;
	if (user == ORBIS_USER_SERVICE_USER_ID_INVALID)
		sceUserServiceGetInitialUser(&user);
	return ForjaKeyboard::Open(user, title, current, kind);
}
bool ForjaKeyboardBusy(std::string& text, bool& done)
{
	if (s_library_text.empty())
		return ForjaKeyboard::Busy(text, done);
	text = std::exchange(s_library_text, {});
	return done = true;
}

// 563 in the app: a player's place there, the same from the first frame to the last: with a multitap, always in it.
static u8 ParejoPlace(int player)
{
	static constexpr u8 places[3][4] = {{0, 1, 1, 1}, {0, 2, 3, 4}, {0, 1, 5, 6}};
	return places[s_multitap == 0 ? 0 : s_multitap == 2 || s_profile.multitap_port == 2 ? 2 : 1][std::clamp(player, 0, 3)];
}

// 568 in the app: whether this start will be in "Parejo", before the game's profile is read.
static bool ParejoAsked()
{
	MemorySettingsInterface lab;
	int mode = 0;
	return s_lab_channel && AutotestCurrentStep() && ForjaGameProfile::MergeLab(lab) && lab.GetIntValue("Forja", "Parejo", &mode) && mode > 0;
}

static const char* AutotestLoadingText(const char* normal);
static bool AutotestBootFailed(const std::string& why);

// 569 in the app, "Jugar en línea": the game's thread, once a frame of the PS2: this console's controller goes, and everybody's come.
// What PumpOtherPads finds by the clock, by the PS2's frames: the port whose places B-D the game reads is the same one, from the same frame,
// in every console.
static int OnlinePort(u32 frame)
{
	static u32 seen[2];
	static int port = 0, without = 0;
	if (std::exchange(s_online_port_new, false) || frame == 0)
		seen[0] = seen[1] = 0, port = without = 0;
	for (int i = 0; i < 2; i++)
		seen[i] |= std::exchange(g_forja_mtap_red[i], 0);
	if (s_multitap == 0 || frame % 60 != 59)
		return port;
	const int reads = (seen[0] & 0xE) && (s_multitap & 1) ? 1 : (seen[1] & 0xE) && (s_multitap & 2) ? 2 : 0; // both: the first
	if ((seen[0] | seen[1]) & 0xF) // nothing read: a load
	{
		without = reads ? 0 : without + 1;
		if (reads != port && (reads || without >= 3))
		{
			port = reads;
			ProbeLog("En linea: from frame %u the game reads %s; players 2 to 4 in the places %d %d %d\n", frame,
				reads == 0 ? "only the first places" : reads == 1 ? "port 1's multitap" : "port 2's multitap", PlaceOfPlayer(1, port),
				PlaceOfPlayer(2, port), PlaceOfPlayer(3, port));
		}
	}
	seen[0] = seen[1] = 0;
	return port;
}

// 642 in the app: the game has the player's controller as it is, but for the buttons of the low half: bit 32. Off with the menu open, a cheat's
// buttons or the test's: what VMHostPoll gave is what there is.
static std::atomic<u64> s_pad_direct{0};

// The network's thread: the controller at the moment it goes to the others, in the middle of a frame. VMHostPoll reads it a hundred times a
// second at most and only while the EE works: it would be the one of when the frame began, or older.
static bool OnlineReadPad(ForjaEnLinea::Mando& out)
{
	const u64 direct = s_pad_direct.load(std::memory_order_acquire);
	OrbisPadData data{};
	if ((direct >> 32) == 0 || s_pad < 0 || scePadReadState(s_pad, &data) != 0 || !data.connected)
		return false;
	constexpr u32 chord = ORBIS_PAD_BUTTON_L3 | ORBIS_PAD_BUTTON_R3;
	if (s_menu_button != 1 && (data.buttons & chord) == chord) // the menu is about to open
		return false;
	data.buttons &= ~static_cast<u32>(direct);
	if (const u32 timer = s_timer_buttons.load(std::memory_order_relaxed); timer != 0 && (data.buttons & chord) == (timer & chord))
		data.buttons &= ~(timer & ~chord & ~s_timer_games.load(std::memory_order_relaxed)); // 723 in the app: they are the timer's
	if (s_menu_button != 0 && (data.buttons & ORBIS_PAD_BUTTON_TOUCH_PAD) && data.touch.fingers > 0 && data.touch.touch[0].x >= 960) // the same
		return false;
	const ForjaParejo::Mando m = ParejoPad(ForjaForTheGame(data, false));
	std::memcpy(static_cast<void*>(&out), &m, sizeof(out));
	return true;
}

// 643 in the app, "Pantalla al día" (ForjaPantalla.h): in a room, and in any game with vm-pantalla-al-dia. Not with frame generation, that has its
// own pace.
static bool s_screen_wanted = false;
static u32 OnlineScreen()
{
	return ForjaPantalla::pedida.load(std::memory_order_relaxed) ? ForjaPantalla::freno.Cuadro() : 0;
}

// 675 in the app: who fell, who is back, and this console's own call to the room of before. Twice a second.
static void OnlinePeople(u32 frame, const ForjaEnLinea::Vista& v)
{
	static u8 in = 0;
	static u32 last = 0;
	const bool first = frame - last > 60; // or back from another place of the match
	last = frame;
	u8 now = 0;
	for (int i = 0; i < ForjaEnLinea::kLugares; i++)
		now |= static_cast<u8>(v.persona[i].esta << i);
	if (s_online_back)
	{
		if (v.estado == ForjaEnLinea::Estado::Dentro && !v.vuelvo) // whoever made it opened it again, and the match hasn't begun: with the game closed
		{
			s_online_back = false;
			ForjaEnLinea::Salir();
			ForjaNotify(ForjaLang::T("La sala empezó de nuevo: sal a la biblioteca y entra en En línea > Volver a la partida"), "the room of before is waiting for its players");
		}
		else if (v.estado == ForjaEnLinea::Estado::Cerrado || (v.estado == ForjaEnLinea::Estado::Llamando && v.llamando_s >= 45))
		{
			s_online_back = false;
			ForjaNotify(v.estado == ForjaEnLinea::Estado::Cerrado ? ForjaSala::PorQue(v) :
																	std::string(ForjaLang::T("La sala no contesta. Si tus amigos siguen jugando, prueba otra vez en un momento")),
				"the room of before doesn't take this console back");
			if (v.estado != ForjaEnLinea::Estado::Cerrado)
				ForjaEnLinea::Salir();
		}
		return;
	}
	if (v.estado != ForjaEnLinea::Estado::Jugando || frame < 30 || first)
	{
		in = now;
		return;
	}
	for (int i = 0; i < ForjaEnLinea::kLugares && v.vuelven; i++)
		if (i != v.yo && ((in ^ now) >> i & 1))
			ForjaNotify(ForjaLang::F((now >> i & 1) ? ForjaLang::TF("%s volvió a la partida") : ForjaLang::TF("%s se desconectó. Puede volver a entrar"),
							ForjaSala::Nombre(v, i).c_str()),
				(now >> i & 1) ? "a player is back in the match" : "a player fell, and can come back");
	if (v.anfitrion && v.vuelven && v.personas == 1 && (in & ~1) != 0 && !s_online_point)
	{
		s_online_keeps = true;
		VMManager::SetPaused(true);
	}
	in = now;
}

static void OnlineFrame(u32 frame, const ForjaParejo::Mando& mine, ForjaParejo::Mando* places)
{
	static_assert(sizeof(ForjaParejo::Mando) == sizeof(ForjaEnLinea::Mando));
	ForjaEnLinea::Mando own, all[ForjaEnLinea::kLugares];
	std::memcpy(static_cast<void*>(&own), &mine, sizeof(own));
	const bool together = ForjaEnLinea::Cuadro(frame, own, all);
	ForjaParejo::g_esperando_red.store(false, std::memory_order_relaxed);
	s_online_wait_told = -1;
	if (std::exchange(s_online_still, false) && s_panel_live) // the panel was open meanwhile: without that player's row
		PublishGameMenu();
	const int port = OnlinePort(frame);
	s_online_place = together ? PlaceOfPlayer(s_online_index, port) : 0; // 695 in the app
	for (int place = 0, player = 0; place < ForjaEnLinea::kLugares; place++)
		if ((s_online_players >> place) & 1)
			if (const int at = PlaceOfPlayer(player++, port); at >= 0)
				std::memcpy(static_cast<void*>(&places[at]), &all[place], sizeof(own));
	if (!together) // alone: the first player's too, who is the one that many games let go on, pause or choose
		std::memcpy(static_cast<void*>(&places[0]), &own, sizeof(own));
	if (ForjaEnLinea::Para(frame)) // 676 in the app: the same frame in every console
	{
		s_online_point = true;
		VMManager::SetPaused(true);
		return;
	}
	if (frame % 30 == 0) // 675, 677 in the app
	{
		const ForjaEnLinea::Vista people = ForjaEnLinea::Ver();
		OnlinePeople(frame, people);
		if (frame % 120 == 0 || !together)
			ForjaVolver::Cuida(people);
		ForjaVolver::AseguraTarjeta();
	}
	if (s_online_ended || (together && frame % 300 != 0))
		return;
	const ForjaEnLinea::Vista v = ForjaEnLinea::Ver();
	if (!together || frame % 1800 == 0)
		ProbeLog("En linea: frame %u, %d frames of delay (%.1f ms), waited %u times (%u ms), held back %u ms, ping %d ms, a picture waits %.1f ms for the TV "
				 "at least (643 in the app: held back %u ms)%s\n", frame, v.retraso, v.retraso_ms, v.esperas, v.esperado_ms, v.frenado_ms,
			v.persona[v.anfitrion ? 1 : 0].ping, ForjaPantalla::menor.load(std::memory_order_relaxed) / 1000.0,
			ForjaPantalla::frenado_ms.load(std::memory_order_relaxed), v.separadas ? ", not the same any more" : "");
	if (v.separadas && !s_online_apart)
	{
		s_online_apart = true;
		ForjaNotify(ForjaSala::PorQue(v), "the games aren't the same any more"); // the log goes in the reports: no names of players in it
	}
	if (!together)
	{
		s_online_ended = true;
		PS4GameMenu::g_match.store(PS4GameMenu::Match::Alone, std::memory_order_relaxed);
		ForjaVolver::Cuida(v); // 675 in the app: whether there's a room to come back to
		if (s_stop_asked.load(std::memory_order_relaxed) == 0) // 655: otherwise the game is closing
			ForjaNotify(ForjaSala::PorQue(v) + " " + ForjaLang::T("El juego sigue solo contigo.") + " " +
							(ForjaVolver::HayVuelta() ? std::string(ForjaLang::T("Para volver con ellos: L3+R3 > Volver a la partida")) : ForjaSala::AlQuedarSolo(v)),
				"the room ended, the game goes on alone");
	}
}

static void HostPadAndMenu(double elapsed, const VMState vm_state);

// While another console's controller doesn't come. False: the player doesn't want to wait more. Until the 1.15 L3+R3 was that here, and whoever
// wanted the panel at the same time as another one, or to know why the game stood, was out of the match (the players: "cuando se abre el panel
// dentro del online se desconecta"). 655 in the app: L3+R3 is always the panel, and leaving is a row of it.
static bool OnlineWaiting(uint32_t ms, int place)
{
	ForjaParejo::g_esperando_red.store(true, std::memory_order_relaxed);
	if (!s_online_playing)
	{
		OrbisPadData data{};
		const bool pad = s_pad >= 0 && scePadReadState(s_pad, &data) == 0 && data.connected;
		static u32 shown = 0;
		if (ms / 1000 != shown || ms < 60)
		{
			shown = ms / 1000;
			const ForjaEnLinea::Vista v = ForjaEnLinea::Ver();
			PS4GameMenu::ShowLoading(96, AutotestLoadingText(ForjaLang::F(v.reabre && place == 0 ? // 657: whoever made the room began from a game
																			  ForjaLang::TF("%s está abriendo la partida... Círculo para salir") :
																			  ForjaLang::TF("Esperando a %s... Círculo para salir"),
											 ForjaSala::Nombre(v, place).c_str()).c_str()));
		}
		return !pad || !(data.buttons & ORBIS_PAD_BUTTON_CIRCLE);
	}
	if (s_stop_asked.load(std::memory_order_relaxed) != 0) // out of this game (ForjaIrASala): it doesn't wait for anybody
	{
		ForjaEnLinea::Salir();
		return true;
	}
	if (ms >= 250)
		VibrateControllers(s_run_timer.GetTimeSeconds(), false); // 695 in the app: not for as long as the other one takes
	if (ms < 1000 && !s_game_menu_open)
		return true;
	s_online_still = true;
	if (ms >= 1000 && s_online_wait_told != place) // two of them can be missing in the same frame: one after the other
	{
		s_online_wait_told = place;
		const ForjaEnLinea::Vista v = ForjaEnLinea::Ver();
		ForjaNotify(ForjaLang::F(v.persona[place].en_menu ? ForjaLang::TF("%s abrió el menú. La partida sigue cuando lo cierre") :
														   ForjaLang::TF("Esperando a %s. Si no vuelve, en el menú (L3+R3) puedes seguir sin esperar"),
						ForjaSala::Nombre(v, place).c_str()),
			v.persona[place].en_menu ? "waiting for a player who opened the menu" : "waiting for a player");
		if (s_panel_live)
			PublishGameMenu();
	}
	const double elapsed = s_run_timer.GetTimeSeconds();
	if (elapsed - s_last_input >= 0.01)
	{
		s_last_input = elapsed;
		HostPadAndMenu(elapsed, VMManager::GetState());
	}
	return !std::exchange(s_go_on_without, false);
}

// With the game open and still: until everybody has it. False: back to the library, that says why.
static bool OnlineToGame(const ForjaParejo::Acuerdo& a)
{
	const ForjaEnLinea::Acuerdo mine = {FORJA_BUILD_NUMBER, a.procesador, a.bios, a.disco, a.traductor, a.idioma, a.tarjeta};
	s_online_playing = ForjaEnLinea::AlJuego(mine);
	ForjaParejo::g_esperando_red.store(false, std::memory_order_relaxed);
	if (s_online_playing)
	{
		ReadGameResolution(); // 655 in the app: for the panel, that doesn't stop the game to ask the GS
		s_game_ee_rate = EmuConfig.Speedhacks.EECycleRate;
		PS4GameMenu::g_match.store(PS4GameMenu::Match::On, std::memory_order_relaxed);
		return true;
	}
	const std::string why = ForjaSala::PorQue(ForjaEnLinea::Ver());
	if (std::FILE* const reason = std::fopen("/data/ForjaSX2/ultimo-error.txt", "w"))
	{
		std::fprintf(reason, "forja-en-linea:%s\n", why.c_str());
		std::fclose(reason);
	}
	return false;
}

// 656, 657 in the app: the end of a game with a room of its own.
static void WriteRoomReason(const std::string& why) // the library says it
{
	if (std::FILE* const reason = std::fopen("/data/ForjaSX2/ultimo-error.txt", "w"))
	{
		std::fprintf(reason, "forja-en-linea:%s\n", why.c_str());
		std::fclose(reason);
	}
}

// 672 in the app, "seguir donde vas" (ForjaReabrir.h, pcsx2/ForjaPunto.h). The file stays: if the match doesn't get to begin, the place isn't lost.
static constexpr const char* kMyPoint = "/data/ForjaSX2/sala-punto.p2s";

bool ForjaHayPunto()
{
	return access(ForjaPunto::kApagado, F_OK) != 0;
}

std::string ForjaGuardaPunto()
{
	if (EmuConfig.Cpu.ExtraMemory)
		return ForjaLang::T("Con la memoria ampliada (128 MB) no se puede seguir desde donde vas: elige desde el principio");
	std::string why = "the game isn't still";
	const auto t0 = Common::Timer::GetCurrentValue();
	if (s_host_poll_outside_ee && VMManager::GetState() == VMState::Paused)
	{
		ForjaAnimHalfRestore(); // 174 in the app
		why = ForjaPunto::Hacer(kMyPoint, FORJA_BUILD_NUMBER, 0);
	}
	ProbeLog("En linea: the place of this game for the match: %s, %.0f ms\n", why.empty() ? "kept" : why.c_str(),
		Common::Timer::ConvertValueToMilliseconds(Common::Timer::GetCurrentValue() - t0));
	return why.empty() ? std::string() :
		std::string(why == ForjaPunto::kAMedias ? ForjaLang::T("Justo en este momento no se puede: sigue jugando un segundo y prueba otra vez") :
												  ForjaLang::T("No se pudo guardar: revisa el espacio libre"));
}

// With the match's game just opened, before its first instruction: everybody to the same place. False: there's no match.
static bool OnlineToPoint(ForjaParejo::Acuerdo& agreement)
{
	if (!ForjaEnLinea::Ver().con_punto)
		return true;
	const std::string why = ForjaSala::Punto().empty() ? "it isn't here" : ForjaPunto::Cargar(ForjaSala::Punto(), FORJA_BUILD_NUMBER, 0);
	ForjaSala::OlvidaPunto();
	if (why.empty())
	{
		AnalogForOtherPlaces(); // 563 in the app: made anew if they aren't the ones of the state
		agreement.procesador = ForjaParejo::Procesador(true); // with the game's program already in
		return true;
	}
	ProbeLog("En linea: the place where the match begins doesn't load: %s\n", why.c_str());
	ForjaEnLinea::Salir(ForjaEnLinea::Motivo::SinPunto);
	ForjaParejo::g_esperando_red.store(false, std::memory_order_relaxed);
	WriteRoomReason(ForjaSala::PorQue(ForjaEnLinea::Ver()));
	return false;
}

// 676 in the app: the match's common point (ForjaVolver.h), with the EE out of its loop.
static uint32_t OnlineMakesPoint()
{
	uint32_t sum = 0;
	ForjaAnimHalfRestore(); // 174 in the app
	const bool mine = ForjaEnLinea::Ver().anfitrion; // a guest's goes apart: kPunto may be the match that this console left another day (679 in the app)
	const char* const file = mine ? ForjaVolver::kPunto : "/data/ForjaSX2/sala-punto-recibido.p2s";
	if (ForjaVolver::HacePunto(file, FORJA_BUILD_NUMBER, true, sum).empty())
	{
		AnalogForOtherPlaces(); // 563 in the app, as OnlineToPoint
		ForjaVolver::DejaPartida();
	}
	if (!mine)
		unlink(file);
	return sum;
}

static uint32_t OnlineTakesPoint(ForjaEnvio::Paquete&& package)
{
	ForjaAnimHalfRestore();
	const uint32_t sum = ForjaVolver::TraePunto(std::move(package), "/data/ForjaSX2/sala-punto-recibido.p2s", FORJA_BUILD_NUMBER, ForjaSala::TarjetaDeVuelta);
	if (sum != 0)
		AnalogForOtherPlaces();
	return sum;
}

static void OnlineStands(const ForjaEnLinea::Vista& v)
{
	using ForjaLang::T;
	using ForjaLang::TF;
	static bool free = false; // the button that the player had down in the game isn't an answer
	static int shown = -1;
	static double last = 0.0;
	const double now = s_run_timer.GetTimeSeconds();
	if (now - last > 0.5 || now < last)
		free = false, shown = -1;
	last = now;
	OrbisPadData data{};
	const bool circle = s_pad >= 0 && scePadReadState(s_pad, &data) == 0 && data.connected && (data.buttons & ORBIS_PAD_BUTTON_CIRCLE);
	int who = -1, least = 101;
	for (int i = 0; i < ForjaEnLinea::kLugares; i++)
		if (i != v.yo && v.persona[i].vuelve && v.persona[i].reparto < least)
			who = i, least = v.persona[i].reparto;
	const bool may_go_on = !v.vuelvo && v.anfitrion && who >= 0;
	if (circle && std::exchange(free, false))
	{
		if (may_go_on)
			ForjaEnLinea::SigueSinEsperar();
		else
			ForjaEnLinea::Salir();
	}
	free |= !circle;
	const int done = v.vuelvo ? v.persona[v.yo].reparto : who >= 0 ? least : 0;
	if (const int turn = done * 2 + (who >= 0); turn != shown)
	{
		shown = turn;
		const std::string what = v.vuelvo  ? ForjaLang::F(TF("Volviendo a la partida: %d %%"), done) :
		                         who >= 0  ? ForjaLang::F(TF("%s está volviendo a la partida: %d %%"), ForjaSala::Nombre(v, who).c_str(), done) :
		                                     std::string(T("Poniendo la partida igual en todas las consolas"));
		PS4GameMenu::ShowLoading(static_cast<unsigned>(std::clamp(done, 1, 100)),
			(what + ". " + (may_go_on ? T("Círculo para seguir sin esperar") : T("Círculo para salir"))).c_str());
	}
	usleep(10000);
}

// With the EE out of its loop: everybody at the same place. False: the room ended meanwhile.
static bool OnlineToTheRest()
{
	if (s_panel_live)
	{
		s_game_menu_open = s_panel_live = false;
		PS4GameMenu::SetInGameMenuLive({}, false);
	}
	s_blocked_pad_buttons = ~u32{0};
	ForjaParejo::g_esperando_red.store(true, std::memory_order_relaxed);
	const auto t0 = Common::Timer::GetCurrentValue();
	u32 from = 0;
	const bool together = ForjaVolver::EnElPunto({OnlineMakesPoint, OnlineTakesPoint, OnlineStands}, from);
	ForjaParejo::g_esperando_red.store(false, std::memory_order_relaxed);
	PS4GameMenu::HideLoading();
	ProbeLog("En linea: %s at frame %u, %.0f ms with the game still (676 in the app)\n", together ? "everybody goes on" : "the room ended", from,
		Common::Timer::ConvertValueToMilliseconds(Common::Timer::GetCurrentValue() - t0));
	if (!together)
		return false;
	ForjaParejo::Desde(from);
	g_forja_mtap_red[0] = g_forja_mtap_red[1] = 0;
	s_online_port_new = s_online_playing = true;
	s_online_ended = s_online_apart = false;
	s_online_players = ForjaEnLinea::Ver().en_partida;
	PS4GameMenu::g_match.store(PS4GameMenu::Match::On, std::memory_order_relaxed);
	return true;
}

// The game's loop, paused: whether it's the match's own stop, that ends here, and not the player's.
static bool OnlineStops(const ForjaParejo::Acuerdo& a)
{
	if (std::exchange(s_online_keeps, false))
	{
		u32 sum = 0;
		ForjaAnimHalfRestore();
		if (ForjaVolver::HacePunto(ForjaVolver::kPunto, FORJA_BUILD_NUMBER, false, sum).empty()) // 679 in the app
			ForjaVolver::DejaPartida();
	}
	else if (!std::exchange(s_online_point, false))
		return false;
	else
	{
		const bool coming = ForjaEnLinea::Ver().vuelvo;
		if (coming)
			ForjaEnLinea::AlJuego({FORJA_BUILD_NUMBER, a.procesador, a.bios, a.disco, a.traductor, a.idioma, a.tarjeta});
		s_online_back = false;
		if (!OnlineToTheRest() && coming)
			s_online_ended = false; // OnlineFrame says why, in the next frame
	}
	g_forja_resumes.fetch_add(1, std::memory_order_relaxed); // it isn't a hitch of the game's
	if ((!s_game_menu_open || s_panel_live) && VMManager::GetState() == VMState::Paused)
		VMManager::SetPaused(false);
	return true;
}

// The process is about to end, and the next one goes on with the room (RoomGoesOn).
static void RoomSuspend()
{
	ForjaReabrir::Partida match;
	const bool people = ForjaEnLinea::Suspender(match.pase);
	match.juego = s_selected_game;
	match.estado = match.pase.con_punto ? kMyPoint : ""; // 672 in the app
	if (people && ForjaReabrir::Guarda(ForjaReabrir::kPase, match, FORJA_BUILD_NUMBER, std::time(nullptr)))
	{
		ProbeLog("En linea: the room goes to the next process\n");
		return;
	}
	ProbeLog("En linea: the room can't go to the next process (%s)\n", people ? "the file" : "nobody is left");
	WriteRoomReason(people ? std::string(ForjaLang::T("No se pudo guardar: revisa el espacio libre")) : ForjaSala::PorQue(ForjaEnLinea::Ver()));
	ForjaEnLinea::Salir();
}

// Instead of the library: the match that the last game's room began. False: there's none.
static bool RoomGoesOn(std::string& path, GamePlatform& platform, std::string& status)
{
	ForjaReabrir::Partida match;
	if (!ForjaReabrir::Toma(ForjaReabrir::kPase, match, FORJA_BUILD_NUMBER, std::time(nullptr)))
		return false;
	ForjaLang::Use(ForjaLang::IndexOf(ForjaSettings::Load().language));
	ForjaEnLinea::Casa house;
	struct stat info{};
	ForjaSala::MiPunto(match.estado); // 672 in the app
	if (stat(match.juego.c_str(), &info) != 0 || !S_ISREG(info.st_mode) || !ForjaSala::MiCasa(s_pad1_user, house) ||
		!ForjaEnLinea::Reanudar(match.pase, house))
	{
		ProbeLog("En linea: the room of the last process can't go on\n");
		WriteRoomReason(ForjaLang::T("No se pudo abrir la partida de tu sala. Créala otra vez"));
		return false;
	}
	path = match.juego;
	platform = GamePlatform::PS2;
	g_from_room = true;
	status = ForjaLang::T("Abriendo la partida en línea...");
	return true;
}

// With the screen already open: what the others need of this console before the match (ForjaEnLinea::Reanudar: its memory card) is on its way.
// False: there's no match any more.
static bool RoomDelivers()
{
	for (int turn = 0;; turn++)
	{
		const ForjaEnLinea::Vista v = ForjaEnLinea::Ver();
		if (v.estado != ForjaEnLinea::Estado::Repartiendo)
		{
			if (v.estado == ForjaEnLinea::Estado::Empezando)
				return true;
			ForjaEnLinea::Salir();
			WriteRoomReason(v.estado == ForjaEnLinea::Estado::Cerrado ? ForjaSala::PorQue(v) : std::string(ForjaLang::T("No queda nadie en la sala")));
			return false;
		}
		OrbisPadData data{};
		if (s_pad >= 0 && scePadReadState(s_pad, &data) == 0 && data.connected && (data.buttons & ORBIS_PAD_BUTTON_CIRCLE))
		{
			ForjaEnLinea::Salir();
			return false;
		}
		if (turn % 10 == 0)
		{
			int least = 100;
			for (int i = 1; i < ForjaEnLinea::kLugares; i++)
				if (v.persona[i].esta)
					least = std::min(least, v.persona[i].reparto);
			PS4GameMenu::ShowLoading(10 + least / 8, ForjaLang::F(ForjaLang::TF("Pasando tu partida a los demás: %d %%. Círculo para salir"), least).c_str());
		}
		usleep(20000);
	}
}

bool ForjaIrASala(const std::string& code, const std::string& id) // 658 in the app: ForjaReabrir.h
{
	if (!ForjaReabrir::GuardaDestino(ForjaReabrir::kDestino, {code, id}, std::time(nullptr)))
		return false;
	s_stop_asked.store(1, std::memory_order_relaxed);
	return true;
}

// 646 in the app: somebody opened a room of a game that this player has. CPU thread, every poll of a game that isn't in a match; once a second it
// looks, and with a movie on the screen (as UpdateVideoMode counts it, that can be off) it waits for its end.
static void TellOpenRooms(double elapsed)
{
	static double last_look = 0.0, last_movie = 0.0;
	static u64 last_decodes = 0;
	const double passed = elapsed - last_look;
	if (passed >= 0.0 && passed < 1.0)
		return;
	const u64 decodes = g_forja_ipu_decodes;
	if (static_cast<double>(decodes - last_decodes) >= VIDEO_DECODES_PER_SECOND * passed)
		last_movie = elapsed;
	last_look = elapsed;
	last_decodes = decodes;
	ForjaAbiertas::AvisosQuietos(s_online || PS4GameMenu::RoomHereMade()); // 656: with a room of their own neither
	if (!s_online && elapsed - last_movie >= 5.0 && ForjaSala::DiAviso(true))
		s_open_rooms_told = elapsed;
}

// 646: the pause panel's row, only when there's a room for them. just_open: the panel opens now; right after the notice, on that row.
static void PublishOpenRoomsText(bool just_open, double elapsed)
{
	using ForjaLang::T;
	if (just_open)
	{
		const int rooms = s_online ? 0 : ForjaAbiertas::ParaMi();
		PS4GameMenu::g_open_rooms_offered.store(rooms > 0, std::memory_order_relaxed);
		if (rooms > 0 && s_open_rooms_told >= 0.0 && elapsed - s_open_rooms_told < 180.0)
			s_game_menu_selection = PS4GameMenu::ROW_OPEN_ROOMS;
		s_open_rooms_told = -1.0;
		s_open_rooms_sure = false;
		s_open_rooms_count = rooms;
		if (rooms != 1 || !ForjaAbiertas::LaUnica(s_open_room, s_open_room_game))
			s_open_room = {};
	}
	if (!s_open_room.id.empty())
	{
		const std::string name = ForjaSala::EnPantalla(s_open_room.nombre);
		PS4GameMenu::SetRowText(PS4GameMenu::ROW_OPEN_ROOMS, ForjaLang::F(ForjaLang::TF("Entrar en la sala de %s"), name.empty() ? "?" : name.c_str()),
			s_open_rooms_sure ? std::string(T("El juego se cierra y lo no guardado se pierde. X otra vez para entrar")) :
								s_open_room_game + "  ·  " + ForjaLang::F(ForjaLang::TF("%d de %d"), s_open_room.personas, s_open_room.lugares));
		return;
	}
	PS4GameMenu::SetRowText(PS4GameMenu::ROW_OPEN_ROOMS, ForjaLang::F(ForjaLang::TF("Salas abiertas para ti:  %d"), s_open_rooms_count),
		s_open_rooms_sure ? T("El juego se cierra y lo no guardado se pierde. X otra vez para ir a la lista") : T("X: verlas en la biblioteca y entrar"));
}

static void OnlineLeave()
{
	PS4GameMenu::RoomHereEnd(); // 656 in the app
	if (!s_online)
		return;
	const ForjaEnLinea::Vista v = ForjaEnLinea::Ver();
	ProbeLog("En linea: the game ends: %.0f ms of delay, waited %u times (%u ms), held back %u ms, %s\n", v.retraso_ms, v.esperas, v.esperado_ms,
		v.frenado_ms, v.separadas ? "not the same any more" : "the same to the end");
	ForjaEnLinea::Salir();
	ForjaAbiertas::Retirar(); // out of the list, if there's time: the app opens again for the library. Otherwise it goes by itself
	ForjaAbiertas::Invitar({}, false); // 645 in the app: and its short code
	if (!ForjaAbiertas::Despedir(1500))
		ProbeLog("Salas abiertas: the server didn't answer in time; the room leaves the list by itself\n");
	ForjaParejo::g_red = nullptr;
	ForjaParejo::g_red_huella = nullptr;
}

// The lab's [Forja] EnLinea=1 (this console makes the room) or 2 (it goes into the one at EnLineaIP:EnLineaPuerto), with EnLineaSecreto and
// EnLineaLugares: a match of a step's game against another console or the PC (tools/en_linea/otro.cpp), without the library.
static void AutotestOnline(const std::string& path)
{
	MemorySettingsInterface lab;
	int mode = 0, places = 2, secret = 1, port = ForjaEnLinea::kPuerto;
	if (!s_lab_channel || !AutotestCurrentStep() || !ForjaGameProfile::MergeLab(lab) || !lab.GetIntValue("Forja", "EnLinea", &mode) || (mode != 1 && mode != 2))
		return;
	lab.GetIntValue("Forja", "EnLineaLugares", &places);
	lab.GetIntValue("Forja", "EnLineaSecreto", &secret);
	lab.GetIntValue("Forja", "EnLineaPuerto", &port);
	GameList::Entry entry;
	ForjaEnLinea::Casa house;
	if (!GameList::PopulateEntryFromPath(path, &entry) || !ForjaSala::MiCasa(s_pad1_user, house))
		return;
	const ForjaEnLinea::Juego game = ForjaSala::Ficha(entry.serial, entry.crc, entry.title, path);
	if (mode == 1)
	{
		ForjaEnLinea::g_secreto_de_prueba = static_cast<u32>(secret);
		ForjaEnLinea::Crear(game, places, 3, house);
	}
	else
	{
		std::string address;
		lab.GetStringValue("Forja", "EnLineaIP", &address);
		unsigned ip[4] = {};
		std::sscanf(address.c_str(), "%u.%u.%u.%u", &ip[0], &ip[1], &ip[2], &ip[3]);
		const u8 bytes[4] = {static_cast<u8>(ip[0]), static_cast<u8>(ip[1]), static_cast<u8>(ip[2]), static_cast<u8>(ip[3])};
		ForjaEnLinea::EntrarA(bytes, static_cast<u16>(port), static_cast<u32>(secret), house);
	}
	for (int i = 0; i < 450; i++) // 45 s
	{
		const ForjaEnLinea::Vista v = ForjaEnLinea::Ver();
		if (v.estado == ForjaEnLinea::Estado::Empezando || v.estado == ForjaEnLinea::Estado::Cerrado)
		{
			ProbeLog("Autotest: the room %s after %d ms (reason %d)\n", v.estado == ForjaEnLinea::Estado::Cerrado ? "ended" : "starts the game", i * 100,
				static_cast<int>(v.motivo));
			return;
		}
		if (v.estado == ForjaEnLinea::Estado::Dentro)
			ForjaEnLinea::TengoElJuego(v.juego.crc == game.crc);
		else if (v.estado == ForjaEnLinea::Estado::Sala && v.personas == places)
			ForjaEnLinea::Empezar();
		Threading::Sleep(100);
	}
	ProbeLog("Autotest: nobody came to the room: the game starts alone\n");
	ForjaEnLinea::Salir();
}

// 541 in the app: "Parejo" for this start (ForjaParejo.h): the step's buttons in frames of the PS2 instead of seconds of the clock, and its
// checksums in laboratorio/parejo-<plan>-p<step>.fpj. Before VMManager::Initialize, so its settings are in from the first instruction.
static void AutotestParejo()
{
	ForjaParejo::Cerrar();
	const ForjaAutotest::Step* const step = s_lab_channel ? AutotestCurrentStep() : nullptr;
	if (s_profile.parejo <= 0 || (!step && !s_online))
		return;
	char path[256];
	if (step)
		std::snprintf(path, sizeof(path), "/data/ForjaSX2/laboratorio/parejo-%s-p%d.fpj", s_autotest_plan.id.c_str(), s_autotest_step + 1);
	MemorySettingsInterface detail;
	int on = 0;
	ForjaParejo::g_detalle = step && ForjaGameProfile::MergeLab(detail) && detail.GetIntValue("Forja", "ParejoDetalle", &on) && on > 0;
	ForjaParejo::g_eventos_desde = ForjaParejo::g_detalle ? static_cast<u32>(on) : 0;
	ForjaParejo::Preparar(s_online ? ForjaParejo::kEnLinea : s_profile.parejo, step ? path : nullptr, s_profile.crc, FORJA_BUILD_NUMBER);
	ForjaParejo::g_red = s_online ? OnlineFrame : nullptr; // 569 in the app
	ForjaParejo::g_red_huella = s_online ? ForjaEnLinea::Huella : nullptr;
	if (!step)
		return;
	static constexpr const char* names[16] = {"up", "right", "down", "left", "triangle", "circle", "cross", "square", "select", "start", "l1", "l2",
		"r1", "r2", "l3", "r3"}; // PadDualshock2::Inputs' order
	unsigned touches = 0;
	for (const ForjaAutotest::Action& action : step->actions)
	{
		using ForjaAutotest::Action;
		if (action.kind != Action::Button && action.kind != Action::Stick && action.kind != Action::Camera)
			continue;
		ForjaParejo::Toque touch = {};
		touch.puerto = ParejoPlace(action.player); // 563 in the app
		touch.desde = static_cast<u32>(std::lround(action.at * 60.0));
		touch.hasta = touch.desde + static_cast<u32>(std::max(2L, std::lround(action.length * 60.0)));
		touch.tipo = action.kind == Action::Button ? ForjaParejo::Toque::kBoton :
		             action.kind == Action::Stick  ? ForjaParejo::Toque::kIzquierda :
		                                             ForjaParejo::Toque::kDerecha;
		if (action.kind == Action::Button)
		{
			const auto it = std::find_if(std::begin(names), std::end(names), [&](const char* name) { return action.button == name; });
			if (it == std::end(names))
				continue;
			touch.boton = static_cast<u8>(it - std::begin(names));
		}
		touch.x = static_cast<u8>(std::clamp(127 + action.x * 128 / 100, 0, 255));
		touch.y = static_cast<u8>(std::clamp(127 + action.y * 128 / 100, 0, 255));
		ForjaParejo::Guion(touch);
		touches++;
	}
	MemorySettingsInterface lab;
	int seed = 0, from = 0;
	const bool has_lab = ForjaGameProfile::MergeLab(lab);
	int delay = 300000; // 567 in the app: the EE's cycles from a VU1 program to its notices (pcsx2/MTVU.cpp)
	if (has_lab)
		lab.GetIntValue("Forja", "ParejoPlazoVU1", &delay);
	extern u32 g_forja_parejo_plazo;
	g_forja_parejo_plazo = static_cast<u32>(std::clamp(delay, 0, 5000000));
	if (has_lab && lab.GetIntValue("Forja", "ParejoAzar", &seed) && seed > 0)
	{
		lab.GetIntValue("Forja", "ParejoAzarDesde", &from);
		int players = 1; // 563 in the app: that many at random
		lab.GetIntValue("Forja", "ParejoAzarJugadores", &players);
		u32 places = 0;
		for (int player = 0; player < std::clamp(players, 1, 4); player++)
			places |= 1u << ParejoPlace(player);
		ForjaParejo::Azar(static_cast<u32>(seed), static_cast<u32>(std::max(from, 0)), places);
	}
	if (s_online) // 569 in the app: this console's place of the step's script and of the random ones, by the frame each is for
	{
		static u32 own_place = 0;
		own_place = ParejoPlace(std::popcount(static_cast<u8>(s_online_players & ((1u << ForjaEnLinea::Ver().yo) - 1))));
		ForjaEnLinea::g_guion = [](uint32_t frame) {
			const ForjaParejo::Mando m = ForjaParejo::Escrito(own_place, frame);
			ForjaEnLinea::Mando out;
			std::memcpy(static_cast<void*>(&out), &m, sizeof(out));
			return out;
		};
	}
	ProbeLog("Parejo (541): %u touches from the step, at random with seed %d from frame %d\n", touches, seed, from);
}

// The step's line in autoprueba-resultado.txt; what the guardian did at this start goes with it (it changes what is measured).
static void AutotestNote(int index, const char* result, double seconds, const std::string& extra = {}, int build = FORJA_BUILD_NUMBER)
{
	if (index < 0 || index >= static_cast<int>(s_autotest_plan.steps.size()))
		return;
	std::string notes = extra;
	if (index == s_autotest_step && !s_guard_action.empty())
		notes += (notes.empty() ? "" : " ") + s_guard_action;
	ForjaAutotest::AppendResult(ForjaAutotest::ResultPath, s_autotest_plan.id, build,
		ForjaAutotest::OrdinalForBuild(s_autotest_plan, build, index), ForjaAutotest::StepsForBuild(s_autotest_plan, build),
		s_autotest_plan.steps[static_cast<size_t>(index)].game, result, seconds, notes);
}

// This build goes on from the step after index (the other builds' lines stay).
static bool AutotestSaveAfter(int index)
{
	using namespace ForjaAutotest;
	return SaveProgress(ProgressPath, AfterStep(LoadProgress(ProgressPath), s_autotest_plan.id, FORJA_BUILD_NUMBER, index));
}

static bool AutotestMoreSteps()
{
	return ForjaAutotest::NextStep(s_autotest_plan, FORJA_BUILD_NUMBER, s_autotest_step + 1) >= 0;
}

// The plan file moves aside (autoprueba.cancelada, .vencida, .no-valida, .fallo): it is never read again and the PC sees why.
static void AutotestSetAside(const char* suffix)
{
	const std::string to = std::string("/data/ForjaSX2/autoprueba.") + suffix;
	if (std::rename(ForjaAutotest::PlanPath, to.c_str()) != 0)
		unlink(ForjaAutotest::PlanPath);
	ForjaAutotest::SyncFolder(ForjaAutotest::Folder);
}

// One line of free text for the result (no line breaks, not too long).
static std::string AutotestReason(const std::string& text)
{
	std::string reason = "motivo=";
	for (const char c : text.substr(0, 160))
		reason += (c == '\n' || c == '\r') ? ' ' : c;
	return reason;
}

// At the app's start, before the library: true with the step's game found and opened once (path, platform) and the loading
// screen's text. False: no plan, nothing left for this build, or the plan set aside; the library opens as always.
static bool AutotestPick(std::string& path, GamePlatform& platform, std::string& status)
{
	using namespace ForjaAutotest;
	if (access(PlanPath, F_OK) != 0)
		return false;
	Plan plan;
	std::string why;
	if (!LoadPlan(PlanPath, plan, why))
	{
		ProbeLog("Autotest: %s not used: %s (renamed autoprueba.no-valida)\n", PlanPath, why.c_str());
		AutotestSetAside("no-valida");
		return false;
	}
	const long long now = static_cast<long long>(std::time(nullptr));
	if (plan.expires > 0 && now > plan.expires)
	{
		ProbeLog("Autotest: plan %s expired %lld s ago (renamed autoprueba.vencida)\n", plan.id.c_str(), now - plan.expires);
		AutotestSetAside("vencida");
		return false;
	}
	s_autotest_plan = plan;
	s_autotest_closer.store(0, std::memory_order_relaxed);
	const int build = FORJA_BUILD_NUMBER;
	const int count = StepsForBuild(plan, build);
	StartDecision decision = DecideStart(plan, build, LoadProgress(ProgressPath));
	bool skipped = false;
	for (;;)
	{
		for (const StartDecision::Cut& cut : decision.cuts)
		{
			ProbeLog("Autotest: step %d of build %d in plan %s never ended (the app closed, crashed or hung); written down as cut\n",
				OrdinalForBuild(plan, cut.build, cut.index), cut.build, plan.id.c_str());
			AutotestNote(cut.index, "cortada", 0.0, {}, cut.build);
		}
		if (!SaveProgress(ProgressPath, decision.progress))
		{
			// Without its progress a step could run again at every start: nothing runs.
			ProbeLog("Autotest: %s could not be written; plan %s not used (renamed autoprueba.fallo)\n", ProgressPath, plan.id.c_str());
			AutotestSetAside("fallo");
			s_autotest_plan = {};
			return false;
		}
		if (decision.step < 0)
		{
			// The plan's last steps had no game (skipped in this same start): al_terminar=salir closes the app here too. Opened by
			// the player with the plan already over, the library opens as always.
			s_autotest_close_app = skipped && plan.exit_at_end;
			ProbeLog("Autotest: plan %s has no step left for build %d (%d of its %zu steps are this build's); %s\n",
				plan.id.c_str(), build, count, plan.steps.size(), s_autotest_close_app ? "the app closes" : "the library opens");
			s_autotest_plan = {};
			return false;
		}
		const Step& step = plan.steps[static_cast<size_t>(decision.step)];
		const int ordinal = OrdinalForBuild(plan, build, decision.step);
		std::string resolve_why;
		if (PS4GameMenu::ResolveGame(step.game, path, platform, resolve_why))
		{
			s_autotest_step = decision.step;
			s_autotest_phase = AUTOTEST_BOOTING;
			// The player's language (StartDirect sets it too; the text is made before it). TF: a translation whose %d are not
			// the Spanish ones falls back to the Spanish.
			ForjaLang::Use(ForjaLang::IndexOf(ForjaSettings::Load().language));
			status = ForjaLang::F(ForjaLang::TF("Prueba automática: paso %d de %d"), ordinal, count);
			s_autotest_label = status;
			if (s_lab_channel)
			{
				ForjaLab::WriteStep(step.keys);
				for (const IniKey& key : step.keys)
				{
					ProbeLog("Autotest: this step's key: [%s] %s = %s\n", key.section.c_str(), key.key.c_str(), key.value.c_str());
					// 565 in the app: Laboratorio/Importar=<file> puts its saves into the lab's own card before the game starts, as the library's
					// "Importar una partida" does. Never into a card of the player's.
					if (key.section == "Laboratorio" && key.key == "Importar")
					{
						std::vector<ForjaPartidas::Partida> saves;
						bool is_card = false;
						ForjaImportar::Read(key.value, saves, is_card);
						for (const ForjaPartidas::Partida& save : saves)
						{
							std::string backup;
							const auto since = std::chrono::steady_clock::now();
							const ForjaPartidas::Fallo result = ForjaImportar::Import("LabPrueba.ps2", save,
								ForjaImportar::Look("LabPrueba.ps2", save.carpeta).has, "", backup);
							ProbeLog("Autotest: importing %s: result %d in %lld ms\n", save.carpeta.c_str(), static_cast<int>(result),
								static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - since).count()));
						}
					}
				}
			}
			else if (!step.keys.empty() || !step.actions.empty())
				ProbeLog("Autotest: the step has options and this build does not follow them (only with the lab's folder)\n");
			ProbeLog("Autotest: plan %s, build %d, step %d of %d: %s -> %s (%s), slot %d, %d s\n", plan.id.c_str(), build, ordinal,
				count, step.game.c_str(), path.c_str(), platform == GamePlatform::PS1 ? "PS1" : platform == GamePlatform::PS2 ? "PS2" : "unknown",
				step.slot, step.seconds);
			return true;
		}
		ProbeLog("Autotest: step %d of %d (%s) not started: %s; next step\n", ordinal, count, step.game.c_str(), resolve_why.c_str());
		AutotestNote(decision.step, "juego-no-encontrado", 0.0, AutotestReason(resolve_why));
		skipped = true;
		decision = DecideStart(plan, build, AfterStep(decision.progress, plan.id, build, decision.step));
	}
}

static bool AutotestRunning() // 369 in the app, for ForjaGuardStart
{
	return AutotestCurrentStep() != nullptr;
}

// The loading screen while a step starts says which test it is (RunVM's own texts otherwise).
static const char* AutotestLoadingText(const char* normal)
{
	return s_autotest_label.empty() ? normal : s_autotest_label.c_str();
}

// From the paused loop only (s_host_poll_outside_ee): the step's line, its progress, and the VM stopped the way the menu's
// Biblioteca stops it; RunVM's exit starts the app again (next step, or the library) or closes it.
#if FORJA_PGO_ON == 2
void ForjaPgoWrite(const std::string& serial, int build); // ForjaPgo.cpp
#endif

static void AutotestEnd(const char* result, double measured)
{
	const std::lock_guard<std::mutex> lock(s_autotest_files);
	int expected = 0;
	const bool first = s_autotest_closer.compare_exchange_strong(expected, 1);
	std::string written = (s_autotest_touched && std::strcmp(result, "ok") == 0) ? "tocada-por-el-jugador" : result;
	if (!first)
		written += "-tras-colgarse"; // HangWatch wrote "colgada" first and the game came back
	AutotestNote(s_autotest_step, written.c_str(), measured);
	// fg-en-prueba stays until 600 frames after the first generated one; a normal stop before that is not a GPU hang (the next
	// start would turn frame generation off for the game and for every game).
	unlink("/data/ForjaSX2/fg-en-prueba");
	if (s_lab_channel)
		unlink(ForjaLab::TriesPath); // a step that got to its end is a start that worked, even under a minute
	if (first && g_forja_guard_mark[0])
		std::remove(g_forja_guard_mark); // 369: it got here, so the frames came back; HangWatch looks once a second and may not have seen it
	const bool saved = AutotestSaveAfter(s_autotest_step);
	if (!saved)
		AutotestSetAside("fallo");
	const bool more = saved && AutotestMoreSteps();
	const bool relaunch = more || !s_autotest_plan.exit_at_end;
	s_autotest_phase = AUTOTEST_ENDED;
	ProbeLog("Autotest: step %d of %d ended: %s, %.0f s measured; %s\n",
		ForjaAutotest::OrdinalForBuild(s_autotest_plan, FORJA_BUILD_NUMBER, s_autotest_step),
		ForjaAutotest::StepsForBuild(s_autotest_plan, FORJA_BUILD_NUMBER), written.c_str(), measured,
		more ? "the app starts again for the next step" : relaunch ? "the plan is over for this build, back to the library" :
		"the plan is over for this build, the app closes");
	if (relaunch)
		s_return_to_main_menu.store(true, std::memory_order_release);
	ProbeLog("VM stop request: automatic test\n");
	VMManager::SetState(VMState::Stopping);
}

// RunVM, when VMManager::Initialize failed (no BIOS, a damaged image): the step's line says why, the library's "the game could
// not start" notice is not left for later, and the plan goes on (or ends) as after any step. Returns whether to start again.
static bool AutotestBootFailed(const std::string& why)
{
	if (!AutotestCurrentStep())
		return true;
	const std::lock_guard<std::mutex> lock(s_autotest_files);
	int expected = 0;
	if (s_autotest_closer.compare_exchange_strong(expected, 1))
		AutotestNote(s_autotest_step, "no-inicio", 0.0, AutotestReason(why));
	unlink("/data/ForjaSX2/ultimo-error.txt");
	const bool saved = AutotestSaveAfter(s_autotest_step);
	if (!saved)
		AutotestSetAside("fallo");
	s_autotest_phase = AUTOTEST_ENDED;
	const bool more = saved && AutotestMoreSteps();
	ProbeLog("Autotest: the VM did not start (%s); %s\n", why.c_str(), more ? "next step" : "the plan is over for this build");
	return more || !s_autotest_plan.exit_at_end;
}

// RunVM, when the GS did not open for the step (StartDirect false): the app closes as Select's failure closes it.
static void AutotestScreenFailed()
{
	if (!AutotestCurrentStep())
		return;
	int expected = 0;
	if (s_autotest_closer.compare_exchange_strong(expected, 1))
		AutotestNote(s_autotest_step, "gs-no-abrio", 0.0);
	if (!AutotestSaveAfter(s_autotest_step))
		AutotestSetAside("fallo");
	s_autotest_phase = AUTOTEST_ENDED;
}

// The menu's Biblioteca or Salir while a step runs: the player took the controller; the plan stops there.
static void AutotestCancelByPlayer(double elapsed)
{
	if (!AutotestCurrentStep() || s_autotest_phase == AUTOTEST_ENDED || s_autotest_phase == AUTOTEST_NONE)
		return;
	const std::lock_guard<std::mutex> lock(s_autotest_files);
	int expected = 0;
	if (s_autotest_closer.compare_exchange_strong(expected, 1))
	{
		if (s_autotest_phase == AUTOTEST_STOPPING) // its time was up already: what it measured stays
			AutotestNote(s_autotest_step, s_autotest_touched && std::strcmp(s_autotest_result, "ok") == 0 ? "tocada-por-el-jugador" :
				s_autotest_result, s_autotest_measured);
		else
			AutotestNote(s_autotest_step, "cancelada-por-el-jugador", s_autotest_phase == AUTOTEST_MEASURING ? elapsed - s_autotest_since : 0.0);
	}
	AutotestSaveAfter(s_autotest_step);
	AutotestSetAside("cancelada");
	unlink("/data/ForjaSX2/fg-en-prueba");
	s_autotest_phase = AUTOTEST_ENDED;
	ProbeLog("Autotest: the player left the game from the menu; the plan stops (renamed autoprueba.cancelada)\n");
}

// HangWatch's thread, once the game has had no frames for kAutotestHangSeconds while running: the step is written down as hung
// and the progress moves on, so the PS4 switched off (or the app closed) does not run it again. The VM is left as it is.
static void AutotestHung(unsigned seconds)
{
	if (!AutotestCurrentStep())
		return;
	const std::lock_guard<std::mutex> lock(s_autotest_files);
	int expected = 0;
	if (!s_autotest_closer.compare_exchange_strong(expected, 2))
		return;
	AutotestNote(s_autotest_step, "colgada", 0.0, "sin_cuadros=" + std::to_string(seconds));
	AutotestSaveAfter(s_autotest_step);
	char waits[400];
	MTGS::ForjaHangState(waits, sizeof(waits)); // 356
	ProbeLog("Autotest: hung with %s\n", waits);
	ProbeLog("Autotest: no frames for %u s; the step is written down as hung and the next start goes on with the next one\n", seconds);
	if (s_lab_channel)
		LabRelaunch("un paso se quedo sin cuadros");
}

// The step's guardar@ can also be asked for before its second, by leaving this file from the PC: driving the game live, the
// right moment is not known beforehand. Looked for twice a second, and only while a guardar@ is still to be done.
static bool AutotestSaveAsked(double measured)
{
	static double s_next = 0.0;
	if (measured < s_next && measured > s_next - 1.0)
		return false;
	s_next = measured + 0.5;
	return unlink("/data/ForjaSX2/autoprueba-guardar.txt") == 0;
}

// While the step is measured, with the lab's folder: what its options ask for at this second.
static void AutotestActions(const ForjaAutotest::Step& step, double measured)
{
	using ForjaAutotest::Action;
	s_autotest_pad_on = false;
	for (OrbisPadData& pad : s_autotest_pads)
	{
		pad = {};
		pad.leftStick.x = pad.leftStick.y = pad.rightStick.x = pad.rightStick.y = 128;
	}
	for (size_t i = 0; i < step.actions.size() && i < sizeof(s_autotest_done) * 8; ++i)
	{
		const Action& action = step.actions[i];
		const size_t bit = size_t{1} << i;
		if (measured < action.at && !(action.kind == Action::Save && !(s_autotest_done & bit) && AutotestSaveAsked(measured)))
			continue;
		if (action.kind == Action::Button || action.kind == Action::Stick || action.kind == Action::Camera)
		{
			if (measured > action.at + action.length)
				continue;
			s_autotest_pad_on = true;
			OrbisPadData& pad = s_autotest_pads[std::clamp(action.player, 0, 3)];
			s_autotest_players = std::max(s_autotest_players, std::clamp(action.player, 0, 3));
			if (action.kind == Action::Button)
				AutotestSetButton(pad, action.button);
			else
			{
				auto& stick = action.kind == Action::Stick ? pad.leftStick : pad.rightStick;
				stick.x = static_cast<u8>(std::clamp(128 + action.x * 127 / 100, 0, 255));
				stick.y = static_cast<u8>(std::clamp(128 + action.y * 127 / 100, 0, 255));
			}
			if (!(s_autotest_done & bit))
				ProbeLog("Autotest: at %.1f s, player %d, %s %s (%d,%d) for %.1f s\n", measured, action.player + 1,
					action.kind == Action::Button ? "button" : action.kind == Action::Stick ? "stick" : "camera stick",
					action.button.c_str(), action.x, action.y, action.length);
			s_autotest_done |= bit;
			continue;
		}
		if (s_autotest_done & bit)
			continue;
		s_autotest_done |= bit;
		if (action.kind == Action::Photo)
		{
			mkdir(ForjaLab::PhotoFolder, 0777);
			const std::string path = fmt::format("{}/{}-c{}-p{}-{:.0f}s.png", ForjaLab::PhotoFolder,
				Path::SanitizeFileName(s_autotest_plan.id), static_cast<int>(FORJA_BUILD_NUMBER), s_autotest_step + 1, action.at);
			ProbeLog("Autotest: at %.1f s, a picture into %s\n", measured, path.c_str());
			MTGS::RunOnGSThread([path]() { GSQueueSnapshot(path, 0); });
		}
		else if (action.kind == Action::Save)
		{
			s_autotest_save_slot = action.slot;
			s_autotest_phase = AUTOTEST_SAVING;
			VMManager::SetPaused(true);
			return;
		}
		else if (action.kind == Action::Load) // 526 in the app
		{
			if (s_autotest_stuck)
				continue;
			s_autotest_load_slot = action.slot > 0 ? action.slot : -1; // 563 in the app: cargar@s=0, "Reiniciar juego"
			s_autotest_phase = AUTOTEST_LOADING;
			VMManager::SetPaused(true);
			return;
		}
	}
}

// 524 in the app, lab only: a game that was drawing and has made no frame for 12 s at full speed (Bully, slot 4, 2026-12-24: its main
// thread asleep, the sound going on). Its state is kept once, in the lab's folder, to look at it in the PC; the step goes on.
static bool AutotestStuck(double measured)
{
	static double s_since = -1.0;
	static bool s_drew = false, s_kept = false;
	const float fps = PerformanceMetrics::GetInternalFPS();
	s_drew |= fps >= 5.0f;
	if (s_kept || !s_drew || fps >= 0.5f || PerformanceMetrics::GetSpeed() < 80.0f)
	{
		s_since = -1.0;
		return false;
	}
	if (s_since < 0.0)
		s_since = measured;
	if (measured - s_since < 12.0)
		return false;
	s_kept = s_autotest_stuck = true;
	s_autotest_save_file = fmt::format("{}/parada-{}-c{}-p{}.p2s", ForjaLab::Folder, Path::SanitizeFileName(s_autotest_plan.id),
		static_cast<int>(FORJA_BUILD_NUMBER), s_autotest_step + 1);
	ProbeLog("Autotest: the game has drawn nothing since %.1f s; its state goes to %s\n", s_since, s_autotest_save_file.c_str());
	return true;
}

static void AutotestStop(const char* result, double measured)
{
	s_autotest_pad_on = false;
	s_autotest_result = result;
	s_autotest_measured = measured;
	s_autotest_phase = AUTOTEST_STOPPING;
	VMManager::SetPaused(true);
}

// VMHostPoll, at most 100 times a second, running or paused.
static void RestartGame();
static void AutotestTick(double elapsed, VMState vm_state)
{
	const ForjaAutotest::Step* step = AutotestCurrentStep();
	if (!step || s_autotest_phase == AUTOTEST_NONE || s_autotest_phase == AUTOTEST_ENDED)
		return;
	// A pause nobody of ours asked for while the game boots or is measured: an EE or IOP error pauses the VM (ReportErrorAsync)
	// and nothing resumes it, and the menu does not open on a paused VM. The step ends after kAutotestForeignPause.
	if ((s_autotest_phase == AUTOTEST_BOOTING || s_autotest_phase == AUTOTEST_MEASURING) && vm_state == VMState::Paused &&
		!s_game_menu_open && !s_state_revert_pending)
	{
		if (s_autotest_paused_since < 0.0)
			s_autotest_paused_since = elapsed;
		else if (s_host_poll_outside_ee && elapsed - s_autotest_paused_since >= kAutotestForeignPause)
		{
			ProbeLog("Autotest: the VM has been paused %.1f s by something else (an EE or IOP error?); the step ends\n",
				elapsed - s_autotest_paused_since);
			if (s_lab_channel) // 526 in the app: what the game had in memory when it failed, to look at it in the PC
			{
				const std::string file = fmt::format("{}/parada-{}-c{}-p{}.p2s", ForjaLab::Folder, Path::SanitizeFileName(s_autotest_plan.id),
					static_cast<int>(FORJA_BUILD_NUMBER), s_autotest_step + 1);
				ProbeLog("Autotest: pc=%08x ra=%08x sp=%08x cause=%08x; the state goes to %s\n", cpuRegs.pc, cpuRegs.GPR.n.ra.UL[0], cpuRegs.GPR.n.sp.UL[0],
					cpuRegs.CP0.n.Cause, file.c_str());
				ForjaAnimHalfRestore();
				VMManager::SaveState(file.c_str(), false, false, [](const std::string& error) {
					ProbeLog("Autotest: the state could not be kept: %s\n", error.c_str());
				});
			}
			AutotestEnd("vm-en-pausa", s_autotest_phase == AUTOTEST_MEASURING ? s_autotest_paused_since - s_autotest_since : 0.0);
		}
		return;
	}
	s_autotest_paused_since = -1.0;
	// The menu opened before or while it measures: a setting changed there stays for what is measured (loading a slot does not
	// undo it).
	if (s_game_menu_open && s_autotest_phase != AUTOTEST_STOPPING && !s_autotest_touched)
	{
		s_autotest_touched = true;
		ProbeLog("Autotest: the player opened the menu during the step; it will say tocada-por-el-jugador\n");
	}
	// A step does not run for ever. Only the player's menu left open holds it: they are using the PS4, and closing it goes on.
	if (s_autotest_phase != AUTOTEST_STOPPING && vm_state == VMState::Running && !s_game_menu_open &&
		elapsed > kAutotestBootGiveUp + step->seconds + kAutotestSlack)
	{
		ProbeLog("Autotest: the step has run %.0f s, over its limit; it ends\n", elapsed);
		AutotestStop("tiempo-maximo", s_autotest_phase == AUTOTEST_MEASURING ? elapsed - s_autotest_since : 0.0);
		return;
	}
	switch (s_autotest_phase)
	{
		case AUTOTEST_BOOTING:
			if (vm_state != VMState::Running || s_game_menu_open)
				return;
			if (step->slot <= 0)
			{
				s_autotest_since = elapsed;
				s_autotest_phase = AUTOTEST_MEASURING;
				ProbeLog("Autotest: measuring from here, %d s (no save state)\n", step->seconds);
				return;
			}
			if (elapsed < kAutotestBootSeconds || (!VMManager::Internal::HasBootedELF() && elapsed < kAutotestBootGiveUp))
				return;
			ProbeLog("Autotest: the game runs (%.1f s, ELF %s, CRC %08X); pausing to load slot %d\n", elapsed,
				VMManager::Internal::HasBootedELF() ? "booted" : "NOT seen", VMManager::GetDiscCRC(), step->slot);
			s_autotest_phase = AUTOTEST_LOADING;
			VMManager::SetPaused(true);
			return;
		case AUTOTEST_LOADING:
			if (s_game_menu_open)
				return;
			if (vm_state == VMState::Running) // the menu opened and closed in between and resumed the game
			{
				VMManager::SetPaused(true);
				return;
			}
			if (vm_state != VMState::Paused || !s_host_poll_outside_ee)
				return;
			if (s_autotest_load_slot < 0) // 563 in the app
			{
				RestartGame();
				ProbeLog("Autotest: at %.1f s, the game restarted\n", elapsed - s_autotest_since);
				g_forja_resumes.fetch_add(1, std::memory_order_relaxed);
				s_autotest_load_slot = 0;
				s_autotest_phase = AUTOTEST_MEASURING;
				VMManager::SetPaused(false);
				return;
			}
			s_state_slot = static_cast<unsigned>((s_autotest_load_slot > 0 ? s_autotest_load_slot : step->slot) - 1);
			RefreshStateSlot();
			if (!s_state_slot_used)
			{
				ProbeLog("Autotest: slot %u of %s %08X is empty\n", s_state_slot + 1, VMManager::GetDiscSerial().c_str(), VMManager::GetDiscCRC());
				AutotestEnd("ranura-vacia", 0.0);
				return;
			}
			s_state_action = PS4GameMenu::STATE_NONE; // a damaged load of the player's before this one is not this one's
			if (!LoadGameState())
			{
				AutotestEnd("no-cargo-el-estado", 0.0);
				return;
			}
			g_forja_resumes.fetch_add(1, std::memory_order_relaxed); // the paused gap is not a hitch (as the menu's resume)
			if (s_autotest_load_slot > 0) // 526 in the app: cargar@
			{
				ProbeLog("Autotest: at %.1f s, slot %d loaded again\n", elapsed - s_autotest_since, s_autotest_load_slot);
				s_autotest_load_slot = 0;
				s_autotest_phase = AUTOTEST_MEASURING;
				VMManager::SetPaused(false);
				return;
			}
			s_autotest_since = s_run_timer.GetTimeSeconds(); // after the load, which takes 1-3 s
			s_autotest_phase = AUTOTEST_MEASURING;
			ProbeLog("Autotest: slot %d loaded; measuring from here, %d s\n", step->slot, step->seconds);
			VMManager::SetPaused(false);
			return;
		case AUTOTEST_MEASURING:
			if (s_state_action == PS4GameMenu::STATE_LOAD_DAMAGED) // CheckLoadedState went back to the moment before the load
			{
				ProbeLog("Autotest: slot %d did not load well; the step stops\n", step->slot);
				AutotestStop("estado-danado", elapsed - s_autotest_since);
				return;
			}
			if (s_game_menu_open || vm_state != VMState::Running)
				return;
			if (elapsed - s_autotest_since < step->seconds)
			{
				if (s_lab_channel && !step->actions.empty())
					AutotestActions(*step, elapsed - s_autotest_since);
				if (s_lab_channel && s_autotest_phase == AUTOTEST_MEASURING && AutotestStuck(elapsed - s_autotest_since))
				{
					s_autotest_phase = AUTOTEST_SAVING;
					VMManager::SetPaused(true);
				}
				return;
			}
			AutotestStop("ok", elapsed - s_autotest_since);
			return;
		case AUTOTEST_SAVING:
			if (vm_state == VMState::Running)
			{
				VMManager::SetPaused(true);
				return;
			}
			if (vm_state != VMState::Paused || !s_host_poll_outside_ee)
				return;
			if (!s_autotest_save_file.empty())
			{
				ForjaAnimHalfRestore();
				VMManager::SaveState(s_autotest_save_file.c_str(), false, false, [](const std::string& error) {
					ProbeLog("Autotest: the state could not be kept: %s\n", error.c_str());
				});
				s_autotest_save_file.clear();
				g_forja_resumes.fetch_add(1, std::memory_order_relaxed);
				s_autotest_phase = AUTOTEST_MEASURING;
				VMManager::SetPaused(false);
				return;
			}
			s_state_slot = static_cast<unsigned>(s_autotest_save_slot - 1);
			RefreshStateSlot();
			if (s_state_slot_used)
				ProbeLog("Autotest: slot %d already has a state; not written over\n", s_autotest_save_slot);
			else
				SaveGameState();
			s_state_action = PS4GameMenu::STATE_NONE;
			g_forja_resumes.fetch_add(1, std::memory_order_relaxed);
			s_autotest_phase = AUTOTEST_MEASURING;
			VMManager::SetPaused(false);
			return;
		case AUTOTEST_STOPPING:
			if (s_game_menu_open)
				return;
			if (vm_state == VMState::Running)
			{
				VMManager::SetPaused(true);
				return;
			}
			if (vm_state == VMState::Paused && s_host_poll_outside_ee)
				AutotestEnd(s_autotest_result, s_autotest_measured);
			return;
		default:
			return;
	}
}

// Forja SX2: "Reiniciar juego". Paused, VMManager::Reset is immediate (outside a running VM it never has to wait for a
// safe point), and the game boots again without leaving Forja.
static void RestartGame()
{
	TimerGameRestarts(); // 723 in the app
	EndVideoModeForStateChange();
	if (const int multitap = ChooseMultitap(); multitap != s_multitap) // 563 in the app: more or fewer players than at the start, or the row
		ChangeMultitap(multitap);
	VMManager::Reset();
	for (MultitapProtocol& tap : g_MultitapArr) // the PS2's BIOS looks for its cards in the place A
		tap.FullReset();
	for (u32 place = 0; place < 2; place++) // made anew when the multitap changes
		if (PadBase* pad = Pad::GetPad(static_cast<u8>(place)); pad && !pad->IsAnalogLightEnabled() && !pad->IsAnalogLocked())
		{
			Pad::SetControllerState(place, PadDualshock2::Inputs::PAD_ANALOG, 1.0f);
			Pad::SetControllerState(place, PadDualshock2::Inputs::PAD_ANALOG, 0.0f);
		}
	AnalogForOtherPlaces();
	s_cpu_auto_steps = 0; // 442 in the app: the rate is the game's own again
	ProbeLog("Emulator menu: game restarted\n");
}

// Compilation 137: frame generation's resources, made on the GS thread before the game goes on (GSDeviceVK.cpp).
extern void ForjaFrameGenPrepare();
static void ForjaFrameGenReadyBeforeResume()
{
	if (!g_orbis_fg_wanted)
		return;
	MTGS::RunOnGSThread([]() { ForjaFrameGenPrepare(); });
	MTGS::WaitGS(false, false, false);
}

static void ResumeFromGameMenu(u32 raw)
{
	ForjaFrameGenReadyBeforeResume(); // compilation 137
	s_game_menu_open = false;
	s_blocked_pad_buttons |= raw;
	PS4GameMenu::SetInGameMenu({});
	ProbeLog("Emulator menu: resume\n");
	// Compilation 61: recommended settings still downloading are not used with the game running (VMHostPoll uses them only
	// with the menu open); the downloaded copy stays for X next time.
	if (s_recommended_wait_since > 0.0)
	{
		s_recommended_wait_since = 0.0;
		ProbeLog("Recommended settings: the menu closed before the download ended, not used\n");
	}
	// Forja SX2: the GS's hitch detector (GSRendererPS4.cpp) does not count the time the menu was open as a hitch.
	g_forja_resumes.fetch_add(1, std::memory_order_relaxed);
	VMManager::SetPaused(false);
}

// Forja 1.06: the session's summary, logs/resumen.txt (SessionStats.h): who, what console, what settings, and the figures.
// Every minute of play (VMHostPoll's heartbeat) and when the game ends (RunVM).
static unsigned s_session_beats = 0;
// Compilation 76: PCSX2's title is "<serial> [?]" for a game the PS4's GameDB reading leaves without a name (every one of the
// five new games on 2026-10-23): the library's file name says which game it is.
static std::string ForjaGameTitle()
{
	std::string title = VMManager::GetTitle(false);
	if ((title.empty() || title.ends_with(" [?]")) && !s_selected_game.empty())
		title = std::string(Path::GetFileTitle(s_selected_game));
	return title;
}

// 640 in the app: how much room the console's disk has. A player's Resident Evil 4 closed on a damaged file of made effects (2026-12-31), and
// nothing in the reports told whether the disk was full (ForjaDisco.h).
static std::string ForjaDiskLine()
{
	ForjaDisco::Espacio disk;
	if (!ForjaDisco::Mira(disk))
		return {};
	char line[160];
	std::snprintf(line, sizeof(line), "Disco de la PS4: %.1f GB libres de %.0f%s\n", disk.free_gb, disk.total_gb, disk.free_gb < 1.0 ? " (casi lleno: lo que Forja guarda puede quedar a medias)" : "");
	return line;
}

// The summary's first lines: who, what console, what settings (compilation 77: the player's report starts with them too).
static void ForjaSessionLines(std::string& header_text, std::string& settings_text)
{
	const std::string title = ForjaGameTitle();
	char header[640];
	std::snprintf(header, sizeof(header),
		"Forja SX2 %d.%02d (compilación %d): resumen de la partida\n"
		"Juego: %s (%s, CRC %08X)\n"
		"Consola: %s (CPU ~%.2f GHz, modo Pro %d, aparato Pro %d/%d), sistema %s\n",
		FORJA_VERSION_MAJOR, FORJA_VERSION_MINOR, FORJA_BUILD_NUMBER, title.c_str(),
		VMManager::GetDiscSerial().c_str(), VMManager::GetDiscCRC(), ConsoleName(), s_console_cpu_ghz, s_console_neo,
		s_console_has_neo, s_console_authentic_neo, s_console_system.empty() ? "?" : s_console_system.c_str());
	const int rate = s_video_active ? s_video_saved_rate : static_cast<int>(EmuConfig.Speedhacks.EECycleRate);
	char cpu_auto[256] = "apagado";
	if (s_cpu_auto_floor != 0)
		std::snprintf(cpu_auto, sizeof(cpu_auto), "hasta %d %%%s", EERatePercent(s_cpu_auto_floor),
			CpuAutoIdle() ? ", no actúa: la CPU del juego ya está igual o más baja" : ""); // compilation 76
	const char* frame_gen = !g_orbis_fg_wanted ? "No" : s_fg_cap ? "30 fijos" : s_fg_fluid_profile ? "Fluida" : "Sí";
	const char* gs_skip = s_gs_skip_mode == 5 ? "al vuelo" : s_gs_skip_mode == 4 ? "2 de 3" : s_gs_skip_mode == 3 ? "1 de 2 rápido" : s_gs_skip_mode == 2 ? "1 de 2" :
	                      s_gs_skip_mode == 1 ? (s_gs_skip_useless ? "Auto (se apagó: el juego dibuja fuera de la pantalla y no hay cuadros que saltar)" :
	                                                                 "Auto") :
	                                            "No";
	// Compilation 87: where the CPU started when the automatic one moved it (F-3420: "31 %" was the end; it began at 300 %).
	if (s_cpu_auto_steps > 0 && s_cpu_auto_base != rate)
	{
		const size_t used = std::strlen(cpu_auto);
		std::snprintf(cpu_auto + used, sizeof(cpu_auto) - used, "; empezó en %d %%%s", EERatePercent(s_cpu_auto_base),
			s_cpu_auto_base > 0 ? ", lo que pide la base de datos de PCSX2 para este juego: si se ve raro, súbela" : "");
	}
	char settings[768];
	std::snprintf(settings, sizeof(settings),
		"Ajustes: CPU de la PS2 %d %% (CPU automático %s), resolución %ux, generación de cuadros %s%s, Saltar cuadros %s, "
		"huellas [%s], núcleos %s, Modo video %s\n",
		EERatePercent(rate), cpu_auto, s_game_upscale, frame_gen, g_orbis_fg_wanted && g_orbis_fg_gave_up ? " (se apagó sola: costaba velocidad)" : "",
		gs_skip, RulesOnList().c_str(), s_profile.cores.empty() ? "global" : s_profile.cores.c_str(),
		!s_video_mode_enabled ? "No" : s_video_auto ? "Auto" : "fijo");
	header_text = header + ForjaDiskLine(); // 640
	settings_text = settings;
	// Compilation 82: the crowd of the Guitar Hero games, drawn in software once every N passes.
	if (GameDrawsCrowdInSoftware())
	{
		char crowd[96];
		if (s_crowd_every == CROWD_AUTO) // compilation 137
			std::snprintf(crowd, sizeof(crowd), "Público por software: al vuelo (1 de cada 1, 2 o 4 cuadros)\n");
		else
			std::snprintf(crowd, sizeof(crowd), "Público por software: 1 de cada %u cuadros\n", s_crowd_every);
		settings_text += crowd;
	}
}

static void ForjaSessionWrite(bool final)
{
	std::string header, settings;
	ForjaSessionLines(header, settings);
	ForjaSession::Write(header, settings, final);
}

// Forja SX2 (compilation 77): "Reportar este juego" (L3+R3 > Sistema; ForjaReport.cpp). Joseph (2026-10-23), after M33's reports:
// the players send how a game runs, with the logs and the meters, so the emulator can get better from them. The report is the
// session's summary, the player's word for it, the game's profile and settings lines and the last ~2 minutes of the meters, plus
// a crash or hang log if one is there; nothing of the PSN account. Left/Right picks the word, X sends; one a minute at most.
// The lines of a log worth sending, the last `max_bytes` of them.
static std::string ReportLogLines(const char* path, size_t read_bytes, size_t max_bytes)
{
	static constexpr const char* kept[] = {"Performance:", "GS groups:", "Frame pacing:", "Video mode:", "Movie settings:", "GS skip:",
		"CPU auto:", "[fg]", "VM heartbeat:", "Game settings", "Game profile:", "Render configuration:", "Hitch:", "Audio SPU2 split:",
		"PS4 audio queue:", "EE JIT cumulative:", "Patches:", "VU1 programs:", "Recommended settings:", "Emulator menu:",
		"EE guest PC:", "Vulkan compute GS:", "Cycle skip auto:", "GS skip on the fly:", "Speed limit:", "Frame limiter:", "EE cycle skip:", // compilation 106
		"GS thread split:", "GS back transfer (716", "GS front split (716", "EE-VU1 waits:", "Compilation 122 rows:", "Threads:", // compilation 110; 122; 123
		// 621 in the app: what a stopped game waited for, and a movie's count (its sound's breaks and holes): they were only in the whole log.
		"Silent stop (540):", "IOP stopped (542):", "Stopped (621):", "GIF wait without end (620):", "Movie (560):", "Hang watch:", "Guardian:", "Loose code (559):", "TLB Miss,"};
	unsigned misses = 0; // a game may write thousands of them: the first 12 say where it began
	std::string text;
	std::FILE* file = std::fopen(path, "rb");
	if (!file)
		return text;
	std::fseek(file, 0, SEEK_END);
	const long size = std::ftell(file);
	std::fseek(file, size > static_cast<long>(read_bytes) ? size - static_cast<long>(read_bytes) : 0, SEEK_SET);
	std::string raw(read_bytes, '\0');
	raw.resize(std::fread(raw.data(), 1, raw.size(), file));
	std::fclose(file);
	size_t start = size > static_cast<long>(read_bytes) ? raw.find('\n') + 1 : 0; // a cut first line is dropped
	while (start < raw.size())
	{
		size_t end = raw.find('\n', start);
		if (end == std::string::npos)
			end = raw.size();
		const std::string_view line(raw.data() + start, end - start);
		for (const char* prefix : kept)
		{
			if (line.starts_with(prefix))
			{
				if (prefix == kept[std::size(kept) - 1] && ++misses > 12)
					break;
				text.append(line);
				text += '\n';
				break;
			}
		}
		start = end + 1;
	}
	if (text.size() > max_bytes)
		text.erase(0, text.find('\n', text.size() - max_bytes) + 1);
	return text;
}

// A whole small file (a crash or hang log), with its date. Compilation 79: only one from the last two hours (this session, or the one
// that just closed): the 77's first report carried a crash.log from three days before, of another game.
static std::string ReportSmallFile(const char* path, size_t max_bytes)
{
	struct stat st{};
	if (stat(path, &st) != 0 || st.st_size <= 0 || std::time(nullptr) - st.st_mtime > 2 * 3600)
		return {};
	std::FILE* file = std::fopen(path, "rb");
	if (!file)
		return {};
	std::string text(std::min<size_t>(static_cast<size_t>(st.st_size), max_bytes), '\0');
	if (static_cast<size_t>(st.st_size) > max_bytes) // 731: its end: hang.log only grows, and the first ones aren't this player's problem of today
		std::fseek(file, -static_cast<long>(max_bytes), SEEK_END);
	text.resize(std::fread(text.data(), 1, text.size(), file));
	std::fclose(file);
	char date[64];
	std::strftime(date, sizeof(date), "%Y-%m-%d %H:%M", std::localtime(&st.st_mtime));
	return std::string("--- ") + path + " (" + date + ")\n" + text + "\n";
}

// 731 in the app: the end of the session before this one, when it ended badly. Report F-2519 (WRC: Rally Evolved, 2027-01-01): the player sent it after
// three hangs, from a session with nothing wrong in it, and its log was the only one that came.
static std::string ReportBadSession(const std::string& serial)
{
	if (serial.empty() || !s_guard_ended_badly)
		return {};
	std::string newest;
	if (DIR* dir = opendir(PS4SessionLogs::HISTORY))
	{
		while (const dirent* entry = readdir(dir))
		{
			const std::string_view name = entry->d_name; // "<date>_<serial>"
			if (name.size() > serial.size() && name.ends_with(serial) && name[name.size() - serial.size() - 1] == '_' && name > newest)
				newest = name;
		}
		closedir(dir);
	}
	if (newest.empty())
		return {};
	const std::string lines = ReportLogLines((std::string(PS4SessionLogs::HISTORY) + "/" + newest + "/PCSX2-vm-boot.log").c_str(), 128 * 1024, 16 * 1024);
	return lines.empty() ? lines : "\n--- La sesión anterior, que terminó mal (" + newest + ")\n" + lines;
}

// Compilation 146 (app): the console's list of effects for this game (/data/ForjaSX2/cache/efectos/<serial>.bin, made by
// GSDeviceVK.cpp: 'FJEF', 24 bytes of header and 32 per effect, at most 2048), in hexadecimal at the end of the report. In the lab,
// herramientas/efectos_de_reportes.py joins the reports' lists with the project's (ps4/vm/assets/efectos), and the settings center
// brings them to every player: a game nobody on the project has gets its effects made at the start from its players' sessions.
static std::string ReportEffectsList(const std::string& serial)
{
	if (serial.empty())
		return {};
	std::string name;
	for (const char c : serial)
		name += (std::isalnum(static_cast<unsigned char>(c)) || c == '-' || c == '_') ? c : '_';
	const std::string path = "/data/ForjaSX2/cache/efectos/" + name + ".bin";
	std::FILE* file = std::fopen(path.c_str(), "rb");
	if (!file)
		return {};
	std::string raw(24 + 32 * 2048, '\0');
	raw.resize(std::fread(raw.data(), 1, raw.size(), file));
	std::fclose(file);
	u32 magic = 0, count = 0;
	if (raw.size() < 24)
		return {};
	std::memcpy(&magic, raw.data(), 4);
	std::memcpy(&count, raw.data() + 16, 4);
	if (magic != 0x46454A46u || count > 2048 || raw.size() != 24 + 32 * static_cast<size_t>(count))
		return {};
	static constexpr char digits[] = "0123456789abcdef";
	std::string out = "\n--- Efectos " + name + " (" + std::to_string(count) + ", FJEF en hexadecimal)\n";
	for (size_t i = 0; i < raw.size(); i++)
	{
		const unsigned char b = static_cast<unsigned char>(raw[i]);
		out += digits[b >> 4];
		out += digits[b & 15];
		if (i % 64 == 63)
			out += '\n';
	}
	return out + "\n--- Fin de los efectos\n";
}

static void SendReport(double elapsed)
{
	s_report_too_soon = elapsed - s_report_last_sent < 60.0;
	if (s_report_too_soon || ForjaReport::GetStatus() == ForjaReport::Status::Sending)
		return;
	const std::string serial = VMManager::GetDiscSerial();
	const std::time_t now = std::time(nullptr);
	char stamp[32];
	std::strftime(stamp, sizeof(stamp), "%Y%m%d-%H%M%S", std::localtime(&now));
	char name[128];
	std::snprintf(name, sizeof(name), "%s_%s_c%d", serial.empty() ? "sin-serial" : serial.c_str(), stamp, FORJA_BUILD_NUMBER);
	// A short number the player can quote: four hexadecimal digits from the report's name.
	unsigned hash = 2166136261u;
	for (const char* c = name; *c; c++)
		hash = (hash ^ static_cast<unsigned char>(*c)) * 16777619u;
	char id[16];
	std::snprintf(id, sizeof(id), "F-%04X", hash & 0xffffu);
	const std::string rating_text = std::string(REPORT_RATINGS[std::clamp(s_report_rating, 0, REPORT_RATING_COUNT - 1)]) +
		(s_report_rating_chosen ? "" : " (sin elegir)"); // compilation 110
	const char* rating = rating_text.c_str();
	const char* issue = REPORT_ISSUES[std::clamp(s_report_issue, 0, REPORT_ISSUE_COUNT - 1)]; // compilation 80
	const std::string measured = ForjaSession::Verdict();

	std::string header, settings;
	ForjaSessionLines(header, settings);
	std::string text = "Reporte " + std::string(id) + " de un jugador: " + rating + "; qué falló: " + issue + "\n";
	if (!s_report_comment.empty()) // compilation 86
		text += "Comentario del jugador: " + s_report_comment + "\n";
	if (s_report_where >= 0) // compilation 88
		text += ReportAsksPad() ? std::string("Qué le pasa al mando: ") + REPORT_PAD[s_report_where] + "\n" : // 697 in the app
		                          std::string("Dónde se ve: ") + REPORT_WHERE[s_report_where] + "\n";
	text += "Medido: " + measured + "\n";
	text += ForjaSession::Text(header, settings, false);
	text += "\n--- Ahora\n";
	{
		char line[512];
		std::snprintf(line, sizeof(line), "Velocidad %.0f %%, %.1f cuadros/s, EE %.0f %%, GS %.0f %%, VU1 %.0f %%, gráfica %.0f %%; video %s\n",
			PerformanceMetrics::GetSpeed(), PerformanceMetrics::GetInternalFPS(), PerformanceMetrics::GetCPUThreadUsage(),
			PerformanceMetrics::GetGSThreadUsage(), PerformanceMetrics::GetVUThreadUsage(), PerformanceMetrics::GetGPUUsage(),
			s_video_active ? "sí" : "no");
		text += line;
	}
	text += "\n--- El registro (líneas de medidores, los últimos minutos)\n";
	text += ReportLogLines("/data/ForjaSX2/logs/PCSX2-vm-boot.log", 384 * 1024, 48 * 1024);
	text += ReportSmallFile("/data/ForjaSX2/crash.log", 4096);
	text += ReportSmallFile("/data/ForjaSX2/logs/crash.log", 4096);
	text += ReportSmallFile("/data/ForjaSX2/logs/hang.log", 2048);
	text += ReportBadSession(serial); // 731
	text += ReportEffectsList(serial); // compilation 146 (app)

	// Compilation 80: with what went wrong and what the meters measured, so the channel's line says it without the file.
	char summary[768];
	std::snprintf(summary, sizeof(summary), "Reporte %s · %s · %s · %s · falló: %s · Forja %d.%02d (%d) · %s · al abrir el menú %.0f %% · " // 731: the last half second only; "velocidad 58 %" was read as the whole game's
		"medido: %s", id, ForjaGameTitle().c_str(), serial.empty() ? "?" : serial.c_str(), rating, issue, FORJA_VERSION_MAJOR,
		FORJA_VERSION_MINOR, FORJA_BUILD_NUMBER, ConsoleName(),
		PerformanceMetrics::GetSpeed(), measured.c_str());
	// Compilation 86: and the player's comment, its first 300 bytes in the line (Discord's message takes 2,000).
	std::string line = summary;
	if (!s_report_comment.empty())
		line += " · comentario: " + ForjaLang::Cut(s_report_comment, 300);
	if (s_report_where >= 0) // compilation 88
		line += ReportAsksPad() ? std::string(" · mando: ") + REPORT_PAD[s_report_where] : // 697 in the app
		                          std::string(" · dónde: ") + REPORT_WHERE[s_report_where];
	if (ForjaReport::Send(std::string(id) + "_" + name, line, text))
	{
		s_report_last_sent = elapsed;
		ProbeLog("Report: %s (%s, %s, %zu bytes, comment %zu bytes) %s\n", id, rating, issue, text.size(), s_report_comment.size(),
			ForjaReport::HasChannel() ? "sending to the reports channel" : "kept in reportes/ (no channel in this build)");
		s_report_comment.clear(); // it went with this one
		s_report_phrase = -1; // compilation 87
		s_report_where = -1; // compilation 88
	}
}

static void PublishReportText()
{
	using ForjaLang::T;
	using ForjaLang::TF;
	char label[256];
	std::snprintf(label, sizeof(label), TF("Reportar este juego:  < %s >"),
		T(REPORT_RATINGS[std::clamp(s_report_rating, 0, REPORT_RATING_COUNT - 1)]));
	const std::string last = ForjaReport::LastName();
	const std::string id = last.substr(0, last.find('_'));
	const bool channel = ForjaReport::HasChannel();
	char description[512];
	switch (ForjaReport::GetStatus())
	{
		case ForjaReport::Status::Sending:
			// Compilation 86: with its seconds. Joseph (2026-10-24) didn't know whether it had gone: one took ~7 s, another
			// hadn't answered after 35 s when he closed the game.
			std::snprintf(description, sizeof(description),
				TF("Mandando el reporte... %d s. Con internet lento puede tardar hasta un minuto; puedes seguir jugando"),
				ForjaReport::SendingSeconds());
			break;
		case ForjaReport::Status::Sent:
			std::snprintf(description, sizeof(description), TF("Mandado: reporte %s. Gracias. Si quieres, cuéntanos más en el Discord de Forja"),
				id.c_str());
			break;
		case ForjaReport::Status::Kept:
			std::snprintf(description, sizeof(description),
				channel ? TF("No se pudo mandar (¿sin internet?): el reporte %s quedó guardado y se vuelve a mandar solo al abrir otro juego") :
						  TF("Esta versión no tiene el canal de reportes: el reporte %s quedó en /data/ForjaSX2/reportes"),
				id.c_str());
			break;
		default:
			std::snprintf(description, sizeof(description), "%s",
				channel ? T("X: manda al Discord de Forja cómo va este juego, con el resumen de la partida y sus medidores (nada de tu cuenta)") :
						  T("X: guarda en /data/ForjaSX2/reportes cómo va este juego (esta versión no tiene el canal de reportes)"));
			break;
	}
	if (s_report_too_soon && s_run_timer.GetTimeSeconds() - s_report_last_sent < 60.0)
		std::snprintf(description, sizeof(description), "%s", T("Ya mandaste uno hace poco: espera un minuto para mandar otro"));
	PS4GameMenu::SetRowText(PS4GameMenu::ROW_REPORT, label, description);
	// Compilation 80: what went wrong, sent with the report.
	std::snprintf(label, sizeof(label), TF("Qué falló:  < %s >"),
		T(REPORT_ISSUES[std::clamp(s_report_issue, 0, REPORT_ISSUE_COUNT - 1)]));
	PS4GameMenu::SetRowText(PS4GameMenu::ROW_REPORT_ISSUE, label,
		T("Elige lo que notaste y manda el reporte. La velocidad la miden los medidores; la imagen, el sonido y los controles solo los ves tú"));
	// Compilation 86: the comment, written with the PS4's keyboard.
	if (s_report_comment.empty())
		std::snprintf(label, sizeof(label), "%s", T("Comentario:  ninguno"));
	else
		std::snprintf(label, sizeof(label), TF("Comentario:  %s"), ForjaLang::Cut(s_report_comment, 70).c_str());
	{
		char where[256];
		const bool pad = ReportAsksPad(); // 697 in the app
		if (pad && s_report_where < 0)
			std::snprintf(where, sizeof(where), "%s", T("Qué le pasa al mando:  < sin elegir >"));
		else if (pad)
			std::snprintf(where, sizeof(where), TF("Qué le pasa al mando:  < %s >"), T(REPORT_PAD[s_report_where]));
		else if (s_report_where < 0)
			std::snprintf(where, sizeof(where), "%s", T("Dónde se ve:  < sin elegir >"));
		else
			std::snprintf(where, sizeof(where), TF("Dónde se ve:  < %s >"), T(REPORT_WHERE[s_report_where]));
		PS4GameMenu::SetRowText(PS4GameMenu::ROW_REPORT_WHERE, where,
			pad ? T("Izquierda/Derecha: qué notas en el mando. Los medidores no lo ven: va con el reporte") :
			T("Izquierda/Derecha: en qué parte de la pantalla o en qué momento se ve lo que falla. Es lo que solo tú ves: va con el reporte"));
	}
	PS4GameMenu::SetRowText(PS4GameMenu::ROW_REPORT_COMMENT, label,
		ForjaKeyboard::Failed() ? T("El teclado de la PS4 no abrió: elige una frase con Izquierda/Derecha. Cuadrado la borra") :
		s_report_comment.empty() ? T("X: escribe con el teclado de la PS4 qué pasó (R2 lo guarda). Izquierda/Derecha: una frase lista. Se manda con el reporte") :
		                           T("X: cambiarlo  ·  Izquierda/Derecha: otra frase  ·  Cuadrado: borrarlo. Se manda con el próximo reporte"));
}

// Compilation 141: what "Código al día" did, every 5 s when something happened.
static void LogFreshCode(double elapsed)
{
#if defined(PCSX2_PS4_VM_BOOT_JIT)
	static double last = 0.0;
	static u32 seen_loads = 0, seen_flushes = 0;
	if (elapsed - last < 5.0)
		return;
	// 559: the loose code, when a block changed or once a minute.
	static double loose_last = -60.0;
	static u32 seen_changed = 0, seen_us = 0, seen_loose = 0;
	if (const u32 changed = g_forja_loose_changed.load(std::memory_order_relaxed), notices = g_forja_loose_flushes.load(std::memory_order_relaxed);
		notices != seen_loose && (changed != seen_changed || elapsed - loose_last >= 60.0))
	{
		const u32 us = g_forja_loose_us.load(std::memory_order_relaxed);
		ProbeLog("Loose code (559): %u blocks outside the game's executable; data cache flushes %u, passes %u, %u blocks changed and made again, "
				 "%u left for a refresh, %u without time; %.2f ms in all, %.3f %% of the time since the last line, the longest pass %.2f ms\n", g_forja_loose_blocks.load(std::memory_order_relaxed),
			notices, g_forja_loose_scans.load(std::memory_order_relaxed), changed, g_forja_loose_late.load(std::memory_order_relaxed), g_forja_loose_no_time.load(std::memory_order_relaxed), us / 1000.0,
			loose_last < 0.0 ? 0.0 : (us - seen_us) / (elapsed - loose_last) / 10000.0, g_forja_loose_longest_us.exchange(0, std::memory_order_relaxed) / 1000.0);
		loose_last = elapsed;
		seen_changed = changed;
		seen_us = us;
		seen_loose = notices;
	}
	last = elapsed;
	const u32 loads = g_forja_fresh_loads.load(std::memory_order_relaxed), flushes = g_forja_fresh_flushes.load(std::memory_order_relaxed);
	if (loads == seen_loads && flushes == seen_flushes)
		return;
	seen_loads = loads;
	seen_flushes = flushes;
	ProbeLog("Fresh code (141): fast code check %s; disc loads over changed code %u (%u blocks made again); instruction cache flushes %u, "
			 "passes %u (%u blocks changed, %.2f ms in all)\n", g_ps4_skip_smc_checks ? "on" : "off", loads,
		g_forja_fresh_load_blocks.load(std::memory_order_relaxed), flushes, g_forja_fresh_scans.load(std::memory_order_relaxed),
		g_forja_fresh_flush_blocks.load(std::memory_order_relaxed), g_forja_fresh_scan_us.load(std::memory_order_relaxed) / 1000.0);
#else
	(void)elapsed;
#endif
}

void VMHostPoll()
{
	++s_host_poll_calls;
	// (AI-assisted) Paused/menu input must not be gated by EE cycles - otherwise
	// the 16 ms paused loop (62 Hz) is throttled to one pad poll per 1024 calls
	// ~16 seconds, appearing as a hang on L3+R3. Needs proper testing.
	const VMState vm_state_early = VMManager::GetState();
	const bool is_paused_menu = (vm_state_early == VMState::Paused) || (s_game_menu_open && !s_panel_live);
	if (!is_paused_menu)
	{
		// Fast path: gate clock query and CPU queue draining first to avoid
		// atomic memory fences and state queries on ~600k events/s during FMV/DMA.
		// Needs proper testing across games.
		if (!s_host_poll_gate.ShouldCheckClock(cpuRegs.cycle))
			return;
	}
	// 492 in the app: the clock before the wait for the IOP's thread: of ~280 looks a second at most 100 do something (Bully: ~1 %).
	if (!is_paused_menu && g_forja_ahorro_on && vm_state_early == VMState::Running && s_run_timer.GetTimeSeconds() - s_last_input < 0.01)
		return;
	ForjaIop::JuntarYAtender(ForjaIop::kSondeo); // 336 in the app: from here on, menus, states, the pause, settings: the IOP still
	VMHostDrainCPUQueue();
	const VMState vm_state = VMManager::GetState();
	if (vm_state != VMState::Running && vm_state != VMState::Paused)
		return;
	++s_host_clock_checks;
	if (const int side = g_forja_rec_ab_side.load(std::memory_order_relaxed); g_forja_rec_ab && side != s_rec_ab_done && vm_state == VMState::Running)
	{
		s_rec_ab_done = side; // 498 in the app
		const int with = side ? g_forja_rec_ab : 0, keys = g_forja_rec_ab;
		if (keys & 1)
			g_forja_fast_add.store((with & 1) ? std::max(s_profile.ee_fast_add, 0) : 2, std::memory_order_relaxed);
		if (keys & 2)
			g_forja_same_addr.store((with & 2) && s_profile.ee_same_addr == 1, std::memory_order_relaxed);
		if (keys & 4)
			g_forja_direct_quads.store((with & 4) && s_profile.ee_direct_quads == 1, std::memory_order_relaxed);
		if (keys & 8)
			g_forja_ee_return_stack.store((with & 8) && s_profile.ee_short_exits == 1 && s_profile.ee_return_stack == 1, std::memory_order_relaxed);
		if (keys & 16) // 507 in the app: A with the 437's only
			g_forja_hand_functions.store((with & 16) ? std::max(s_profile.ee_hand_functions, 0) : std::min(std::max(s_profile.ee_hand_functions, 0), 1), std::memory_order_relaxed);
		if (keys & 64) // 502 in the app: A with the 217's long blocks
			g_forja_ee_trace.store((with & 64) ? std::clamp(s_profile.ee_trace, 0, 4) : 2, std::memory_order_relaxed);
		if (keys & 128) // 510 in the app: A looks every 6144 cycles, as without the key
			g_forja_ev_hilo = (with & 128) && s_profile.ev_hilo > 0 ? static_cast<u32>(std::clamp(s_profile.ev_hilo, 6144, 49152) / 3072) : 2u;
		if (keys & 256) // 510 in the app: A with the meter of the event reasons, that the published builds don't have; B without it
			g_forja_ev_why_on.store((with & 256) ? 0 : 1, std::memory_order_relaxed);
		if (keys & 512) // 515 in the app
			g_forja_full_short.store((with & 512) && s_profile.ee_short_full == 1 ? 1 : 0, std::memory_order_relaxed);
		if (keys & (127 | 512)) // 128 and 256 don't touch the code
			Cpu->Reset();
	}
	const double elapsed = s_run_timer.GetTimeSeconds();
	// (AI-assisted) Avoid a Pad syscall on every EE event; poll at most 100 times/s.
	// While paused/menu we still respect this 10 ms throttle for 100 Hz pad polling.
	if (elapsed - s_last_input < 0.01)
		return;
	s_last_input = elapsed;
	PS4ThreadCPUMetrics::Sample(PS4ThreadCPUMetrics::Role::EE);
	// Compilation 61: a load that broke the game goes back once the VM has paused (the paused loop, outside the EE's run).
	if (s_state_revert_pending && vm_state == VMState::Paused)
		RevertLoadedState();
	AutotestTick(elapsed, vm_state); // 2026-12-22
	ForjaIop::Sondeo(elapsed, vm_state == VMState::Running && !is_paused_menu); // 336 in the app
	if (!is_paused_menu && ForjaParejo::On()) // 541 in the app: nothing below may change the game by how fast this console goes
		CheckLoadedState(elapsed);
	else if (!is_paused_menu)
	{
		UpdateGameProfile(elapsed);
		UpdateVideoMode(elapsed);
		UpdateRuleShares(); // compilation 55
		UpdateCpuAuto(elapsed);
		UpdateCycleSkipAuto(elapsed);
		UpdateFramePush(elapsed); // compilation 132
		UpdateGsSkip(elapsed);
		UpdateOutputRate(elapsed);
		UpdateResolutionGives(elapsed); // 464 in the app; 488: before the next one, that may give the last session's step in a new game
		UpdateEERateNeeded(elapsed); // 512 in the app
		UpdateIopNeeded(elapsed); // 542 in the app
		UpdateEERate50(elapsed);
		UpdateLearnedRates(elapsed); // 512 in the app
		LogFreshCode(elapsed); // compilation 141
		CheckLoadedState(elapsed); // compilation 61
		TellTexturePackFull(); // 625 in the app
		TellOpenRooms(elapsed); // 646 in the app
	}
	// (AI-assisted) Verbose 1s heartbeat when paused/menu open, 5s otherwise. Needs proper testing.
	const bool should_log_heartbeat = s_verbose_diag ?
		(s_game_menu_open || vm_state == VMState::Paused ? (elapsed - s_last_log >= 1.0) : (elapsed - s_last_log >= 2.0)) :
		(elapsed - s_last_log >= 5.0);
	if (should_log_heartbeat)
	{
		// Late loader logs still need migration, but never at EE event frequency.
		// Filesystem calls here are bounded by the heartbeat (normally 5 seconds).
		MigrateLegacyLogs();
		if (s_log_direct_boot) // compilation 67: the game is running; the log goes back to its queue
		{
			s_log_direct_boot = false;
			PS4ProbeLogger::SetDirect(false);
			ProbeLog("PS4 log: back to its queue (the game started)\n");
		}
		const double interval = elapsed - s_last_log;
		const double ee_mcycles = static_cast<u32>(cpuRegs.cycle - s_last_ee_cycle) / (interval * 1000000.0);
		const double host_polls_per_second = (s_host_poll_calls - s_last_host_poll_calls) / interval;
		const double host_clock_checks_per_second = (s_host_clock_checks - s_last_host_clock_checks) / interval;
		s_last_host_clock_checks = s_host_clock_checks;
		s_last_host_poll_calls = s_host_poll_calls;
		s_last_log = elapsed;
		s_last_ee_cycle = cpuRegs.cycle;
			// Compilation 59: the flexible memory left (threads' stacks, system modules and shared memory come from it; malloc
			// comes from the system pool, heap_high_water_mb): threads that could not start on 2026-10-19 point to it running out.
			{
				char heap_line[256];
				while (ps4rt_heap_log_next(heap_line, sizeof(heap_line)))
					ProbeLog("PS4 runtime: %s", heap_line);
			}
			const u64 flexible_free = GetAvailablePhysicalMemory();
			{
				// Forja 1.06: the session's summary (SessionStats.h).
				unsigned underruns = 0;
				unsigned long long limited = 0;
				PS4Audio::Totals(underruns, limited);
				ForjaSession::AddHeartbeat(flexible_free, ps4rt_heap_high_water(), underruns, limited, s_video_active);
				// Compilation 130: how long the emulator stood waiting for the console's disc in these 5 s, and the reads "Disco sin
				// esperas" let come back later.
				{
					static u64 s_disc_wait_seen = 0;
					static u32 s_disc_defer_seen = 0;
					const u64 waited = g_forja_disc_wait_us.load(std::memory_order_relaxed);
					const u32 deferred = g_forja_disc_deferrals.load(std::memory_order_relaxed);
					if (waited - s_disc_wait_seen >= 1000 || deferred != s_disc_defer_seen)
						ProbeLog("Disc waits: stood_still_ms=%.0f reads_deferred=%u (5 s; Disco sin esperas %s)\n",
							(waited - s_disc_wait_seen) / 1000.0, deferred - s_disc_defer_seen, s_disc_no_wait_game ? "on" : "off");
					s_disc_wait_seen = waited;
					s_disc_defer_seen = deferred;
				}
#if defined(PCSX2_PS4_VM_BOOT_JIT)
				if (s_code_ahead_game) // compilation 132
				{
					// Compilation 133: also every 30 s with nothing made, with whether the game was seen started and how many calls looked at
					// the list: in the 132 this line never came out, and nothing said why (the entry point's block, gone after a load).
					static u32 s_ahead_seen = 0, s_ahead_beats = 0;
					const u32 ahead = g_forja_code_ahead_done.load(std::memory_order_relaxed);
					if (ahead != s_ahead_seen || ++s_ahead_beats % 6 == 0)
						ProbeLog("Code ahead: known=%u made_ahead=%u (%u in 5 s) left=%u started=%u passes=%u caught_up=%u\n",
							g_forja_code_ahead_known.load(std::memory_order_relaxed), ahead, ahead - s_ahead_seen,
							g_forja_code_ahead_left.load(std::memory_order_relaxed), g_forja_code_ahead_started.load(std::memory_order_relaxed),
							g_forja_code_ahead_passes.load(std::memory_order_relaxed), g_forja_code_ahead_caught.load(std::memory_order_relaxed));
					s_ahead_seen = ahead;
				}
#endif
				if (vm_state == VMState::Running && ++s_session_beats % 12 == 0)
					ForjaSessionWrite(false);
			}
			ProbeLog("VM heartbeat: seconds=%.1f EE_PC=%08x IOP_PC=%08x EE_cycles=%u EE_Mcycles_per_second=%.2f "
				 "Host_polls_per_second=%.0f Host_clock_checks_per_second=%.0f CPU_queue_drain_locks=%llu verbose=%d paused=%d menu=%d vsyncq=%d "
				 "flexible_free_mb=%llu flexible_free_kb=%llu heap_high_water_mb=%zu\n",
			elapsed, cpuRegs.pc, psxRegs.pc,
			cpuRegs.cycle, ee_mcycles, host_polls_per_second, host_clock_checks_per_second,
			static_cast<unsigned long long>(VMHostGetCPUQueueLockCount()), s_verbose_diag ? 1 : 0,
			vm_state == VMState::Paused ? 1 : 0, s_game_menu_open ? 1 : 0, MTGS::GetCurrentVsyncQueueSize(),
			static_cast<unsigned long long>(flexible_free / (1024 * 1024)), static_cast<unsigned long long>(flexible_free / 1024),
			ps4rt_heap_high_water() >> 20);
		// Live telemetry heartbeat (PC debug server). Needs proper testing.
		{
			const double boot_s = PS4Telemetry::GetBootSeconds();
			const char* game = s_selected_game.empty() ? "" : s_selected_game.c_str();
			PS4Telemetry::Heartbeat(boot_s, elapsed, cpuRegs.pc, psxRegs.pc,
				ee_mcycles, host_polls_per_second, host_clock_checks_per_second,
				static_cast<int>(vm_state), s_game_menu_open, MTGS::GetCurrentVsyncQueueSize(), game);
		}
		if (s_verbose_diag && g_gs_device)
		{
			if (auto* vkdev = dynamic_cast<GSDeviceVK*>(g_gs_device.get()))
				ProbeLog("GS verbose: completed_fence=%llu current_fence=%llu deferred_flip=%d\n",
					(unsigned long long)vkdev->GetCompletedFenceCounter(), (unsigned long long)vkdev->GetCurrentFenceCounter(),
					vkdev->PS4HasDeferredFlip() ? 1 : 0);
		}
		PS4EEHotspots::LogInterval(interval);
		{
			// Forja SX2 (compilation 122): how long the EE waits for the VU1, writes into its ring, and how long the VU1 has no work, as a share
			// of the interval's time. MTVU.cpp counts the three in TSC ticks (eerec-281) and nothing wrote them. God of War II (2026-11-07,
			// the 121's sampler): the EE and the VU1 each waiting ~35 % and the GS waiting for the VU1 20 %: is the brake that they wait for
			// each other? This says how much of the EE's wait is for the VU1 (the VU1's idle time is counted when it wakes up, so an idle
			// spell across two intervals lands in the second).
			extern unsigned long long g_orbis_vu_idle_ticks, g_orbis_ee_waitvu_ticks, g_orbis_ee_vuring_ticks;
			static unsigned long long s_last_tsc = 0, s_last_waitvu = 0, s_last_vu_idle = 0, s_last_vuring = 0;
			const unsigned long long tsc = __builtin_ia32_rdtsc();
			const unsigned long long waitvu = g_orbis_ee_waitvu_ticks, vu_idle = g_orbis_vu_idle_ticks, vuring = g_orbis_ee_vuring_ticks;
			if (s_last_tsc != 0 && tsc > s_last_tsc && vm_state == VMState::Running)
			{
				const double span = static_cast<double>(tsc - s_last_tsc);
				ProbeLog("EE-VU1 waits: EE_waits_VU1_pct=%.1f EE_writes_ring_pct=%.1f VU1_idle_pct=%.1f vu_thread=%d\n",
					100.0 * static_cast<double>(waitvu - s_last_waitvu) / span, 100.0 * static_cast<double>(vuring - s_last_vuring) / span,
					100.0 * static_cast<double>(vu_idle - s_last_vu_idle) / span, EmuConfig.Speedhacks.vuThread ? 1 : 0);
			}
			s_last_tsc = tsc;
			s_last_waitvu = waitvu;
			s_last_vu_idle = vu_idle;
			s_last_vuring = vuring;
		}
		{
			// Forja SX2 (compilation 123, Joseph: "ataca los hilos, los núcleos"): the threads besides the EE, the VU1 and the GS. The audio
			// mix thread's CPU time (ThreadCPUMetricsPS4, sampled by the thread itself every 100 ms) and the core plan; the GS recorder writes
			// its own line ("GS recorder: ... worker_busy_ms").
			static u64 s_last_audio_us = 0;
			const u64 audio_us = PS4ThreadCPUMetrics::Read(PS4ThreadCPUMetrics::Role::Audio);
			if (s_last_audio_us != 0 && audio_us >= s_last_audio_us && vm_state == VMState::Running)
				ProbeLog("Threads: audio_mix_pct=%.1f plan=\"%s\"\n", 100.0 * static_cast<double>(audio_us - s_last_audio_us) / (interval * 1000000.0),
					s_profile.cores.empty() ? "global" : s_profile.cores.c_str());
			s_last_audio_us = audio_us;
		}
		{
			// 195 in the app, "VIF en su hilo": pieces a second run by the thread and by the EE, the thread's stops before a hard code,
			// the EE's waits for the queue (and those that actually waited), and the stops that stalled again.
			{
				static u64 s_vt[6] = {};
				const u64 now[6] = {ForjaVifT::g_pieces_thread.load(std::memory_order_relaxed), ForjaVifT::g_pieces_inline.load(std::memory_order_relaxed),
					ForjaVifT::g_stops.load(std::memory_order_relaxed), ForjaVifT::g_drains.load(std::memory_order_relaxed),
					ForjaVifT::g_full_waits.load(std::memory_order_relaxed), ForjaVifT::g_stalls_left.load(std::memory_order_relaxed)};
				if (ForjaVifT::g_mode.load(std::memory_order_relaxed) && interval > 0.0 && vm_state == VMState::Running)
					ProbeLog("VIF thread (195): thread_pieces_per_second=%.0f ee_pieces_per_second=%.0f stops_per_second=%.0f drains_per_second=%.0f "
						"drains_that_waited=%.0f stalled_again=%.0f\n", (now[0] - s_vt[0]) / interval, (now[1] - s_vt[1]) / interval, (now[2] - s_vt[2]) / interval,
						(now[3] - s_vt[3]) / interval, (now[4] - s_vt[4]) / interval, (now[5] - s_vt[5]) / interval);
				std::copy(std::begin(now), std::end(now), s_vt);
			}
			// 196 in the app: why pieces stayed on the EE (the DMA not running, an interrupt offset, a stall, the queue full), the timing
			// breaks the EE went through, and, since the start, the queues dropped (reset, state load) and the EE's waits of over ~2 s.
			{
				static u64 s_vw[7] = {};
				const u64 now[7] = {ForjaVifT::g_inline_why[0].load(std::memory_order_relaxed), ForjaVifT::g_inline_why[1].load(std::memory_order_relaxed),
					ForjaVifT::g_inline_why[2].load(std::memory_order_relaxed), ForjaVifT::g_inline_why[3].load(std::memory_order_relaxed),
					ForjaVifT::g_breaks_through.load(std::memory_order_relaxed), ForjaVifT::g_direct_left.load(std::memory_order_relaxed),
					ForjaVifT::g_offset_pieces.load(std::memory_order_relaxed)};
				if (ForjaVifT::g_mode.load(std::memory_order_relaxed) && interval > 0.0 && vm_state == VMState::Running)
					ProbeLog("VIF thread (196-197): on_the_ee_because not_running=%.0f empty=%.0f stalled=%.0f queue_full=%.0f breaks_gone_through=%.0f "
						"direct_left_to_the_ee=%.0f tag_pieces_to_the_thread=%.0f (per second) dropped_queues=%llu long_waits=%llu\n",
						(now[0] - s_vw[0]) / interval, (now[1] - s_vw[1]) / interval, (now[2] - s_vw[2]) / interval, (now[3] - s_vw[3]) / interval,
						(now[4] - s_vw[4]) / interval, (now[5] - s_vw[5]) / interval, (now[6] - s_vw[6]) / interval,
						(unsigned long long)ForjaVifT::g_discards.load(std::memory_order_relaxed),
						(unsigned long long)ForjaVifT::g_long_waits.load(std::memory_order_relaxed));
				std::copy(std::begin(now), std::end(now), s_vw);
			}
			// 205 in the app, "Eventos sin prisa": the event tests a second, and the EI and ERET tests left out and the COP0 timer's own.
			{
				static u64 s_ec[5] = {};
				const u64 now[5] = {g_orbis_ee_evtests.load(std::memory_order_relaxed), g_forja_ev_calm_ei_skips, g_forja_ev_calm_eret_skips,
					g_forja_ev_calm_timer, g_forja_ev_calm_status_skips};
				if (g_forja_ev_calm.load(std::memory_order_relaxed) && interval > 0.0 && vm_state == VMState::Running)
					ProbeLog("Event tests without hurry (205): event_tests_per_second=%.0f ei_left_out=%.0f eret_left_out=%.0f timer_scheduled=%.0f "
						"status_left_out=%.0f\n",
						(now[0] - s_ec[0]) / interval, (now[1] - s_ec[1]) / interval, (now[2] - s_ec[2]) / interval, (now[3] - s_ec[3]) / interval,
						(now[4] - s_ec[4]) / interval);
				std::copy(std::begin(now), std::end(now), s_ec);
				// 410 in the app (test version).
				static u64 s_spr[4] = {};
				if (g_forja_spr_libre && interval > 0.0 && vm_state == VMState::Running)
					ProbeLog("Scratchpad copies (410): without_event=%.0f ended_by_a_look=%.0f event_after_all=%.0f with_event=%.0f per second\n",
						(g_forja_spr_n[0] - s_spr[0]) / interval, (g_forja_spr_n[1] - s_spr[1]) / interval, (g_forja_spr_n[2] - s_spr[2]) / interval,
						(g_forja_spr_n[3] - s_spr[3]) / interval);
				std::copy(std::begin(g_forja_spr_n), std::end(g_forja_spr_n), s_spr);
			}
			// 206 in the app: what asked for the event tests (vm-eventos-razones): the busiest 16, a second each; "IOP<-" the IOP's next
			// event (set there), "PSX_INT<-" an IOP event that woke the EE; and the IOP's sleeps and runs at the event tests.
			{
				static u64 s_why_sleeps = 0, s_why_runs = 0;
				if (g_forja_ev_why_on.load(std::memory_order_relaxed) && interval > 0.0 && vm_state == VMState::Running)
				{
					ForjaEvWhyRow rows[16];
					u64 counted = 0;
					const int n = ForjaEvWhyTake(rows, 16, &counted);
					std::string list;
					for (int i = 0; i < n; i++)
					{
						const char* base = std::strrchr(rows[i].file, '/');
						base = base ? base + 1 : rows[i].file;
						char item[192];
						std::snprintf(item, sizeof(item), " %s%s:%d=%.0f", (rows[i].line & 0x40000000) ? "IOP<-" : (rows[i].line & 0x20000000) ? "PSX_INT<-" : "",
							base, rows[i].line & 0x1fffffff, rows[i].count / interval);
						list += item;
					}
					ProbeLog("Event reasons (206): counted_per_second=%.0f iop_sleeps=%.0f iop_runs=%.0f;%s\n", counted / interval,
						(g_forja_iop_sleeps - s_why_sleeps) / interval, (g_forja_iop_runs - s_why_runs) / interval, list.c_str());
				}
				s_why_sleeps = g_forja_iop_sleeps;
				s_why_runs = g_forja_iop_runs;
			}
			// 203 in the app: UNPACKs taken whole in one go a second (the rest: split across pieces, or the path off).
			{
				static u64 s_upk = 0;
				const u64 upk = g_forja_upk_whole.load(std::memory_order_relaxed);
				if (upk != s_upk && interval > 0.0 && vm_state == VMState::Running)
					ProbeLog("VIF1 whole UNPACKs (203): per_second=%.0f\n", static_cast<double>(upk - s_upk) / interval);
				s_upk = upk;
			}
			// 212 in the app: the VIF1 codes the fast loop took a second.
			{
				static u64 s_in = 0;
				if (g_forja_vif_inner.load(std::memory_order_relaxed) && interval > 0.0 && vm_state == VMState::Running)
					ProbeLog("VIF1 fast loop (212): codes_per_second=%.0f\n", static_cast<double>(g_forja_vif_inner_codes - s_in) / interval);
				s_in = g_forja_vif_inner_codes;
			}
			// 239 in the app: passes in place and two-NOP tags a second, used and checked (and any difference, which turns that one off).
			{
				static u64 s_iu = 0, s_ic = 0, s_tu = 0, s_tc = 0;
				if (g_forja_vif_una_pasada.load(std::memory_order_relaxed) && interval > 0.0 && vm_state == VMState::Running)
					ProbeLog("VIF1 in one pass (239): in_place used=%.0f checked=%.0f bad=%llu | two_nop_tags used=%.0f checked=%.0f bad=%llu\n",
						static_cast<double>(g_forja_up_inplace_used - s_iu) / interval, static_cast<double>(g_forja_up_inplace_checked - s_ic) / interval,
						static_cast<unsigned long long>(g_forja_up_inplace_bad), static_cast<double>(g_forja_up_tag_used - s_tu) / interval,
						static_cast<double>(g_forja_up_tag_checked - s_tc) / interval, static_cast<unsigned long long>(g_forja_up_tag_bad));
				s_iu = g_forja_up_inplace_used;
				s_ic = g_forja_up_inplace_checked;
				s_tu = g_forja_up_tag_used;
				s_tc = g_forja_up_tag_checked;
			}
			// 605 in the app: the runs of VIF1 passes a second, what they did, and what they left to the usual ways.
			{
				static u64 s_ra[7] = {};
				if (g_forja_racha[0] != s_ra[0] && interval > 0.0 && vm_state == VMState::Running)
					ProbeLog("VIF1 runs of tags (605): per_second=%.0f tags=%.0f data=%.0f unpacks=%.0f handler_codes=%.0f usual_ends=%.0f usual_loops=%.0f\n",
						(g_forja_racha[0] - s_ra[0]) / interval, (g_forja_racha[1] - s_ra[1]) / interval, (g_forja_racha[2] - s_ra[2]) / interval,
						(g_forja_racha[3] - s_ra[3]) / interval, (g_forja_racha[4] - s_ra[4]) / interval, (g_forja_racha[5] - s_ra[5]) / interval,
						(g_forja_racha[6] - s_ra[6]) / interval);
				for (int i = 0; i < 7; i++)
					s_ra[i] = g_forja_racha[i];
				static u32 s_gq = 0; // 606 in the app: the programs' packets without Execute
				const u32 gq = g_forja_gif_quieto.n;
				if (gq != s_gq && interval > 0.0 && vm_state == VMState::Running)
					ProbeLog("GIF unmoved (606): packets_per_second=%.0f\n", (gq - s_gq) / interval);
				s_gq = gq;
			}
			// 247 in the app, the "Cadena del VIF1" meter: chains a second, their tags and EE cycles each, the cut ones, normal mode and MFIFO
			// starts, and the game's reads while a VIF1 DMA runs (D1 registers, VIF1 registers, D_STAT), a second.
			{
				static u64 s_n = 0, s_t = 0, s_c = 0, s_cut = 0, s_nor = 0, s_mf = 0, s_r[3] = {};
				const u64 n = g_forja_chain_n - s_n;
				if (interval > 0.0 && vm_state == VMState::Running && (n || g_forja_chain_mfifo != s_mf))
					ProbeLog("VIF1 chains (247): per_second=%.0f tags_each=%.1f ee_cycles_each=%.0f cut=%.0f normal=%.0f mfifo=%.0f | "
						"game reads while running a second: D1=%.0f VIF1=%.0f D_STAT=%.0f\n",
						n / interval, n ? static_cast<double>(g_forja_chain_tags - s_t) / n : 0.0,
						n ? static_cast<double>(g_forja_chain_cycles - s_c) / n : 0.0, (g_forja_chain_cut - s_cut) / interval,
						(g_forja_chain_normal - s_nor) / interval, (g_forja_chain_mfifo - s_mf) / interval,
						(g_forja_chain_reads[0] - s_r[0]) / interval, (g_forja_chain_reads[1] - s_r[1]) / interval,
						(g_forja_chain_reads[2] - s_r[2]) / interval);
				s_n = g_forja_chain_n;
				s_t = g_forja_chain_tags;
				s_c = g_forja_chain_cycles;
				s_cut = g_forja_chain_cut;
				s_nor = g_forja_chain_normal;
				s_mf = g_forja_chain_mfifo;
				for (int i = 0; i < 3; i++)
					s_r[i] = g_forja_chain_reads[i];
			}
			// 248 in the app: around the VIF1 chain (pcsx2/Vif1_Dma.cpp, g_forja_chain_on), a second.
			{
				static u64 s_g = 0, s_gc = 0, s_fl = 0, s_flc = 0, s_p3[3] = {}, s_vgw = 0, s_ar[4] = {};
				const u64 g = g_forja_chain_gaps - s_g, fl = g_forja_first_look_n - s_fl;
				if (interval > 0.0 && vm_state == VMState::Running && g)
					ProbeLog("VIF1 around the chain (248): gap_each=%.0f EE cycles | first look after the end: %.0f a second, %.0f EE cycles "
						"after | after the chain a second: VIF1_STAT=%.0f VIF1_other=%.0f GIF_STAT=%.0f D1=%.0f | PATH3 starts a second: "
						"in_chain=%.0f outside=%.0f chains_starting_with_one=%.0f | VIF1 waits for the GIF=%.0f a second\n",
						static_cast<double>(g_forja_chain_gap_cycles - s_gc) / g, fl / interval,
						fl ? static_cast<double>(g_forja_first_look_cycles - s_flc) / fl : 0.0, (g_forja_after_reads[0] - s_ar[0]) / interval,
						(g_forja_after_reads[1] - s_ar[1]) / interval, (g_forja_after_reads[2] - s_ar[2]) / interval,
						(g_forja_after_reads[3] - s_ar[3]) / interval, (g_forja_chain_p3[0] - s_p3[0]) / interval,
						(g_forja_chain_p3[1] - s_p3[1]) / interval, (g_forja_chain_p3[2] - s_p3[2]) / interval,
						(g_forja_chain_vgw - s_vgw) / interval);
				s_g = g_forja_chain_gaps;
				s_gc = g_forja_chain_gap_cycles;
				s_fl = g_forja_first_look_n;
				s_flc = g_forja_first_look_cycles;
				for (int i = 0; i < 3; i++)
					s_p3[i] = g_forja_chain_p3[i];
				s_vgw = g_forja_chain_vgw;
				for (int i = 0; i < 4; i++)
					s_ar[i] = g_forja_after_reads[i];
			}
			// 248 in the app, "Avisos del VU1 en tandas": the VU1 programs' GS notices a second (Gif_Unit's fast and slow way), how many were
			// held, as how many commands, and what sent them (the cap, another send, a wait, a chain's end).
			{
				static u64 s_fast = 0, s_slow = 0, s_held = 0, s_sends = 0, s_why[4] = {};
				u64 st[8];
				OrbisEEStats(st);
				const u64 fast = st[2] - s_fast, slow = st[3] - s_slow;
				if (interval > 0.0 && vm_state == VMState::Running && (fast || slow))
					ProbeLog("VU1 GS notices (248): fast=%.0f slow=%.0f a second | held=%.0f sent_as=%.0f commands a second (up to %u) | sent for: "
						"cap=%.0f other=%.0f wait=%.0f chain_end=%.0f\n",
						fast / interval, slow / interval, (MTGS::s_forja_mtvu_held - s_held) / interval,
						(MTGS::s_forja_mtvu_sends - s_sends) / interval, MTGS::s_forja_mtvu_cap, (MTGS::s_forja_mtvu_why[0] - s_why[0]) / interval,
						(MTGS::s_forja_mtvu_why[1] - s_why[1]) / interval, (MTGS::s_forja_mtvu_why[2] - s_why[2]) / interval,
						(MTGS::s_forja_mtvu_why[3] - s_why[3]) / interval);
				s_fast = st[2];
				s_slow = st[3];
				s_held = MTGS::s_forja_mtvu_held;
				s_sends = MTGS::s_forja_mtvu_sends;
				for (int i = 0; i < 4; i++)
					s_why[i] = MTGS::s_forja_mtvu_why[i];
			}
			// 249 in the app, "Cadena en bruto" (check): this interval's chains (begun, checked whole, skipped and dropped by why), what
			// matched, the data the game wrote again before the VU thread read it, and the walk's size.
			{
				static u64 s_b = 0, s_ok = 0, s_sk[8] = {}, s_bad[8] = {}, s_u = 0, s_e = 0, s_le = 0, s_m = 0, s_r = 0, s_dd[2] = {};
				static u64 s_cn = 0, s_cb = 0, s_ct = 0, s_ctg = 0, s_tc[4] = {}, s_ls[2] = {}, s_ln[2] = {}; // 250 in the app
				static u64 s_kn[2] = {}, s_kt[2] = {}, s_sn = 0, s_sok = 0, s_sbad[4] = {}, s_stot[9] = {}, s_sodd[4] = {}; // 251 in the app
				static u64 s_ew = 0, s_ewt = 0, s_vw = 0, s_vwt = 0; // 252 in the app
				static u64 s_sb = 0, s_rb = 0, s_co = 0, s_tg = 0, s_ot = 0;
				auto d = [](u64 now, u64& before) { const u64 v = now - before; before = now; return static_cast<unsigned long long>(v); };
				if (g_forja_cadena_mode.load(std::memory_order_relaxed) && interval > 0.0 && vm_state == VMState::Running &&
					g_forja_cad_begin != s_b)
				{
					const unsigned long long b = d(g_forja_cad_begin, s_b), ok = d(g_forja_cad_ok, s_ok);
					unsigned long long sk[8], bad[8];
					for (int i = 0; i < 8; i++)
						sk[i] = d(g_forja_cad_skip[i], s_sk[i]);
					for (int i = 0; i < 8; i++)
						bad[i] = d(g_forja_cad_bad[i], s_bad[i]);
					const unsigned long long u = d(g_forja_cad_upk, s_u), e = d(g_forja_cad_exec, s_e), le = d(g_forja_cad_late_exec, s_le);
					const unsigned long long m = d(g_forja_cad_mpg, s_m), r = d(g_forja_cad_rows, s_r);
					const unsigned long long dd0 = d(g_forja_cad_data_diff[0], s_dd[0]), dd1 = d(g_forja_cad_data_diff[1], s_dd[1]);
					const unsigned long long sb = d(g_forja_cad_spr_bytes, s_sb), rb = d(g_forja_cad_ram_bytes, s_rb);
					const unsigned long long co = d(g_forja_cad_codes, s_co), tg = d(g_forja_cad_tags, s_tg), ot = d(g_forja_cad_other, s_ot);
					ProbeLog("VIF1 raw chain check (249): chains=%llu ok=%llu skipped=%llu/%llu/%llu/%llu (mid_code/with_data/other_way/other) "
						"bad=%llu/%llu/%llu/%llu/%llu/%llu/%llu/%llu (unpack/program/mpg/row/walk/left_over/end_state/order) | matched: unpack=%llu "
						"program=%llu (queued_past_end=%llu) mpg=%llu row=%llu | data_changed ram=%llu spr=%llu | unpack_bytes ram=%llu spr=%llu | "
						"walked codes=%llu tags=%llu | other_cmds=%llu\n",
						b, ok, sk[0], sk[1], sk[2], sk[3], bad[0], bad[1], bad[2], bad[3], bad[4], bad[5], bad[6], bad[7], u, e, le, m, r, dd0, dd1,
						rb, sb, co, tg, ot);
					// 250 in the app, "Cadena copiada": the EE's copies (each one's bytes and tags, the biggest, the EE's time on them a second
					// and each), the chains not copied, the tags the game changed or added while its chain ran, and how late the VU thread got
					// each chain's start and end (average and most this interval).
					if (g_forja_cadena_mode.load(std::memory_order_relaxed) >= 2)
					{
						const double tf = static_cast<double>(GetTickFrequency());
						const unsigned long long cn = d(g_forja_cad_copy_n, s_cn), cb = d(g_forja_cad_copy_bytes, s_cb);
						const unsigned long long ct = d(g_forja_cad_copy_ticks, s_ct), ctg = d(g_forja_cad_copy_tags, s_ctg);
						unsigned long long tc[4];
						for (int i = 0; i < 4; i++)
							tc[i] = d(g_forja_cad_tag_changed[i], s_tc[i]);
						double lag[2], lagmax[2];
						for (int k = 0; k < 2; k++)
						{
							const unsigned long long ls = d(g_forja_cad_lag_sum[k], s_ls[k]), ln = d(g_forja_cad_lag_n[k], s_ln[k]);
							lag[k] = (ln && tf > 0.0) ? 1000.0 * static_cast<double>(ls) / static_cast<double>(ln) / tf : 0.0;
							lagmax[k] = tf > 0.0 ? 1000.0 * static_cast<double>(g_forja_cad_lag_max[k]) / tf : 0.0;
							g_forja_cad_lag_max[k] = 0;
						}
						const double ms = tf > 0.0 ? 1000.0 * static_cast<double>(ct) / tf : 0.0;
						ProbeLog("VIF1 chain copy (250): copied=%llu bytes_each=%.0f tags_each=%.0f max_bytes=%llu ee_ms_a_second=%.2f each=%.3f | "
							"not_copied too_big=%llu too_many_tags=%llu outside=%llu busy=%llu | tags_changed dma=%llu tte=%llu more=%llu fewer=%llu | "
							"vu_thread_late start=%.2f ms (max %.2f) end=%.2f ms (max %.2f)\n",
							cn, cn ? static_cast<double>(cb) / cn : 0.0, cn ? static_cast<double>(ctg) / cn : 0.0,
							static_cast<unsigned long long>(g_forja_cad_copy_max), ms / interval, cn ? ms / cn : 0.0, sk[4], sk[5], sk[6], sk[7],
							tc[0], tc[1], tc[2], tc[3], lag[0], lagmax[0], lag[1], lagmax[1]);
						g_forja_cad_copy_max = 0;
						// 251 in the app: the copy alone and the copy with the summary ("Resumen del EE"), each one's ms; the summary checked
						// against the real end (bad: registers, a code half done, tags, DIRECTs), each chain's counts and EE cycles, the codes
						// phase 2b can't leave to the VU thread; and up to 8 chains' samples for the end-of-chain timing.
						double kms[2];
						unsigned long long kn[2];
						for (int i = 0; i < 2; i++)
						{
							kn[i] = d(g_forja_cad_kind_n[i], s_kn[i]);
							const unsigned long long kt = d(g_forja_cad_kind_ticks[i], s_kt[i]);
							kms[i] = (kn[i] && tf > 0.0) ? 1000.0 * static_cast<double>(kt) / static_cast<double>(kn[i]) / tf : 0.0;
						}
						const unsigned long long sn = d(g_forja_cad_sum_n, s_sn), sok = d(g_forja_cad_sum_ok, s_sok);
						unsigned long long sbad[4], sodd[4];
						double each[9];
						for (int i = 0; i < 4; i++)
						{
							sbad[i] = d(g_forja_cad_sum_bad[i], s_sbad[i]);
							sodd[i] = d(g_forja_cad_sum_odd[i], s_sodd[i]);
						}
						for (int i = 0; i < 9; i++)
							each[i] = sn ? static_cast<double>(d(g_forja_cad_sum_tot[i], s_stot[i])) / static_cast<double>(sn) : 0.0;
						ProbeLog("VIF1 EE summary (251): copy_alone=%llu ms_each=%.3f with_summary=%llu ms_each=%.3f | summary checked=%llu ok=%llu "
							"bad=%llu/%llu/%llu/%llu (registers/code_left/tags/directs) | each: programs=%.0f flushes=%.0f unpack_kb=%.0f direct_kb=%.0f "
							"mpg_kb=%.1f rows=%.0f qwc=%.0f ee_cycles=%.0f vu_busy=%.0f | odd: mark=%llu mskpath3=%llu irq=%llu unknown=%llu\n",
							kn[0], kms[0], kn[1], kms[1], sn, sok, sbad[0], sbad[1], sbad[2], sbad[3], each[0], each[1], each[2] * 4.0 / 1024.0,
							each[3] * 4.0 / 1024.0, each[4] * 4.0 / 1024.0, each[5], each[6], each[7], each[8], sodd[0], sodd[1], sodd[2], sodd[3]);
						// 252 in the app, "Copia en otro núcleo": the copy thread's ms above; the EE waiting for a job at a chain's end and the VU
						// thread waiting for the copy (each: times and ms a second), jobs given up.
						{
							const unsigned long long ew = d(g_forja_cad_ee_waits, s_ew), ewt = d(g_forja_cad_ee_wait_ticks, s_ewt);
							const unsigned long long vw = d(g_forja_cad_vu_waits, s_vw), vwt = d(g_forja_cad_vu_wait_ticks, s_vwt);
							ProbeLog("VIF1 copy thread (252): ee_waits=%llu ee_wait_ms_a_second=%.3f | vu_waits=%llu vu_wait_ms_a_second=%.3f | lost=%llu "
								"| late=%llu vu_late=%llu start_us=%llu (253) hurried=%llu (356)\n",
								ew, tf > 0.0 ? 1000.0 * static_cast<double>(ewt) / tf / interval : 0.0, vw,
								tf > 0.0 ? 1000.0 * static_cast<double>(vwt) / tf / interval : 0.0, static_cast<unsigned long long>(g_forja_cad_lost),
								static_cast<unsigned long long>(g_forja_cad_late), static_cast<unsigned long long>(g_forja_cad_vu_late),
								static_cast<unsigned long long>(g_forja_cad_start_us), static_cast<unsigned long long>(g_forja_cad_hurries));
						}
						// 264 in the app, "Recorrido rápido": the codes the fast loop took a second (and of them the UNPACKs and the programs'
						// starts), against all the codes the walk took (g_forja_cad_codes is added at each chain's end check).
						if (g_forja_rapido.load(std::memory_order_relaxed) != 0)
						{
							static u64 s_rc = 0, s_ru = 0, s_re = 0, s_ta = 0;
							const double iv = interval > 0.0 ? interval : 1.0;
							const u64 rc = g_forja_rapido_codes, ru = g_forja_rapido_upk, re = g_forja_rapido_exec, ta = g_forja_tandas_ahead;
							ProbeLog("VIF1 fast walk (264): codes_a_second=%.0f unpacks_a_second=%.0f programs_a_second=%.0f ahead_a_second=%.0f (290)\n",
								static_cast<double>(rc - s_rc) / iv, static_cast<double>(ru - s_ru) / iv, static_cast<double>(re - s_re) / iv,
								static_cast<double>(ta - s_ta) / iv);
							s_rc = rc, s_ru = ru, s_re = re, s_ta = ta;
						}
						// 254 in the app, "UNPACK desde la copia": go (0 checking, 1 on, 2 off), unpacks checked with the word after them and those
						// whose word differed (inside a piece / at its end); a second: the EE's markers, unpacks it still sent in chains that could
						// (before the copy was done; split ones), this thread's from the copy; markers it couldn't serve (in all).
						if (g_forja_cadena_mode.load(std::memory_order_relaxed) >= 3)
						{
							static u64 s_uc = 0, s_ur = 0, s_us = 0, s_un = 0, s_um = 0, s_uf = 0, s_pc = 0, s_pr = 0, s_mc = 0, s_mr = 0;
							static u64 s_dc = 0, s_de = 0, s_dr = 0, s_ds = 0, s_db = 0; // 259 in the app
							static u64 s_w[6] = {}; // 260/261 in the app
							const double iv = interval > 0.0 ? interval : 1.0;
							ProbeLog("VIF1 unpacks from the copy (254): go=%d checked_ok=%llu after_bad=%llu/%llu (inside/at_end) | a second: "
								"from_copy=%.0f ring=%.0f split=%.0f run=%.0f | lost=%llu | marks=%.0f alone=%.0f (255) | programs a second: "
								"from_copy=%.0f run=%.0f | checked=%llu lost=%llu (256) | MPG a second: from_copy=%.0f run=%.0f lost=%llu (257) | "
								"DIRECT a second: from_copy=%.0f whole=%.0f run=%.0f skipped=%.0f kb=%.0f | lost=%llu partial=%llu ad=%llu (259) | "
								"whole a second: hl=%.0f data=%.0f gif=%.0f off=%.0f notice=%.0f side_a=%.0f | rest_whole=%llu odd=%llu mixed=%llu (261)\n",
								g_forja_upk_go.load(std::memory_order_relaxed),
								static_cast<unsigned long long>(g_forja_upk_good), static_cast<unsigned long long>(g_forja_upk_after_bad[0]),
								static_cast<unsigned long long>(g_forja_upk_after_bad[1]), static_cast<double>(d(g_forja_upk_copia, s_uc)) / iv,
								static_cast<double>(d(g_forja_upk_ring, s_ur)) / iv, static_cast<double>(d(g_forja_upk_split, s_us)) / iv,
								static_cast<double>(d(g_forja_upk_run, s_un)) / iv, static_cast<unsigned long long>(g_forja_upk_lost),
								static_cast<double>(d(g_forja_upk_marks, s_um)) / iv, static_cast<double>(d(g_forja_upk_flush, s_uf)) / iv,
								static_cast<double>(d(g_forja_prog_copia, s_pc)) / iv, static_cast<double>(d(g_forja_prog_run, s_pr)) / iv,
								static_cast<unsigned long long>(g_forja_prog_checked), static_cast<unsigned long long>(g_forja_prog_lost),
								static_cast<double>(d(g_forja_mpg_copia, s_mc)) / iv, static_cast<double>(d(g_forja_mpg_run, s_mr)) / iv,
								static_cast<unsigned long long>(g_forja_mpg_lost), static_cast<double>(d(g_forja_direct_copia, s_dc)) / iv,
								static_cast<double>(d(g_forja_direct_entero, s_de)) / iv, static_cast<double>(d(g_forja_direct_run, s_dr)) / iv,
								static_cast<double>(d(g_forja_direct_skip, s_ds)) / iv, static_cast<double>(d(g_forja_direct_bytes, s_db)) / iv / 1024.0,
								static_cast<unsigned long long>(g_forja_direct_lost), static_cast<unsigned long long>(g_forja_direct_partial),
								static_cast<unsigned long long>(g_forja_direct_ad), static_cast<double>(d(g_forja_direct_why[0], s_w[0])) / iv,
								static_cast<double>(d(g_forja_direct_why[1], s_w[1])) / iv, static_cast<double>(d(g_forja_direct_why[2], s_w[2])) / iv,
								static_cast<double>(d(g_forja_direct_why[3], s_w[3])) / iv, static_cast<double>(d(g_forja_direct_why[4], s_w[4])) / iv,
								static_cast<double>(d(g_forja_direct_why[5], s_w[5])) / iv, static_cast<unsigned long long>(g_forja_direct_why[6]),
								static_cast<unsigned long long>(g_forja_direct_why[7]), static_cast<unsigned long long>(g_forja_direct_mixed));
						}
						const u32 ns = std::min<u32>(g_forja_cad_sample_n.load(std::memory_order_acquire), 8u);
						for (u32 k = 0; k < ns; k++)
						{
							const u64* v = g_forja_cad_samples[k];
							ProbeLog("VIF1 chain sample (251): ee_cycles=%llu qwc=%llu tags=%llu programs=%llu flushes=%llu unpack_w=%llu direct_w=%llu "
								"mpg_w=%llu vu_busy_start=%llu vu_busy_end=%llu\n",
								static_cast<unsigned long long>(v[0]), static_cast<unsigned long long>(v[1]), static_cast<unsigned long long>(v[2]),
								static_cast<unsigned long long>(v[3]), static_cast<unsigned long long>(v[4]), static_cast<unsigned long long>(v[5]),
								static_cast<unsigned long long>(v[6]), static_cast<unsigned long long>(v[7]), static_cast<unsigned long long>(v[8]),
								static_cast<unsigned long long>(v[9]));
						}
						g_forja_cad_sample_n.store(0, std::memory_order_release);
					}
				}
			}
			// 344 in the app (test version), "Cadena sin el EE" (pcsx2/ForjaSinEE.cpp, Linea).
			if (ForjaSinEE::g_modo.load(std::memory_order_relaxed) && interval > 0.0 && vm_state == VMState::Running)
			{
				static char s_line[1400];
				for (u32 n = 0; ForjaSinEE::Linea(n, s_line, sizeof(s_line), interval); n++)
					ProbeLog("%s", s_line);
			}
			// 241 in the app: WaitSema/SignalSema answered without the kernel and checked a second (any difference turns that one off),
			// what the kernel's way costs (guest cycles and host rdtsc ticks a call, on the checked calls), and why the rest went to it.
			{
				static u64 s_u[2] = {}, s_c[2] = {}, s_np[2] = {}, s_d = 0, s_un = 0;
				static u64 s_ic = 0, s_iu = 0; // 243 in the app
				if (g_forja_sema_mode.load(std::memory_order_relaxed) && interval > 0.0 && vm_state == VMState::Running)
				{
					auto rate = [interval](u64 now, u64 before) { return static_cast<double>(now - before) / interval; };
					auto avg = [](u64 sum, u64 n) { return n ? static_cast<double>(sum) / static_cast<double>(n) : 0.0; };
					ProbeLog("Semaphores without the kernel (241): learned=%u learn_calls=%llu | wait used=%.0f checked=%.0f bad=%llu | "
							 "signal used=%.0f checked=%.0f bad=%llu | kernel_cycles wait=%.0f signal=%.0f | kernel_ticks wait=%.0f signal=%.0f | "
							 "to_kernel: not_plain wait=%.0f signal=%.0f after_interrupt=%.0f unknown=%.0f | regs_differ=%llu mask=%08llx\n",
						g_forja_sema_learned_ids, static_cast<unsigned long long>(g_forja_sema_learn_shots),
						rate(g_forja_sema_used[0], s_u[0]), rate(g_forja_sema_checked[0], s_c[0]), static_cast<unsigned long long>(g_forja_sema_bad[0]),
						rate(g_forja_sema_used[1], s_u[1]), rate(g_forja_sema_checked[1], s_c[1]), static_cast<unsigned long long>(g_forja_sema_bad[1]),
						avg(g_forja_sema_kcycles_sum[0], g_forja_sema_kcycles_n[0]), avg(g_forja_sema_kcycles_sum[1], g_forja_sema_kcycles_n[1]),
						avg(g_forja_sema_kticks_sum[0], g_forja_sema_kticks_n[0]), avg(g_forja_sema_kticks_sum[1], g_forja_sema_kticks_n[1]),
						rate(g_forja_sema_not_plain[0], s_np[0]), rate(g_forja_sema_not_plain[1], s_np[1]), rate(g_forja_sema_dirty_calls, s_d),
						rate(g_forja_sema_unknown_calls, s_un), static_cast<unsigned long long>(g_forja_sema_regs_differ),
						static_cast<unsigned long long>(g_forja_sema_regs_mask));
					// 243 in the app: the calls right after an interrupt (mode 3), and the GetThreadId calls the cache answered or sent on.
					ProbeLog("Semaphores right after an interrupt (243): checked=%.0f bad=%llu used=%.0f (%s)\n",
						rate(g_forja_sema_irq_checked, s_ic), static_cast<unsigned long long>(g_forja_sema_irq_bad), rate(g_forja_sema_irq_used, s_iu),
						g_forja_sema.irq_armed ? "answered here" : g_forja_sema.irq_off ? "off for the session" :
						g_forja_sema_mode.load(std::memory_order_relaxed) >= 3 ? "checking" : "to the kernel");
				}
				for (int k = 0; k < 2; k++)
				{
					s_u[k] = g_forja_sema_used[k];
					s_c[k] = g_forja_sema_checked[k];
					s_np[k] = g_forja_sema_not_plain[k];
				}
				s_d = g_forja_sema_dirty_calls;
				s_un = g_forja_sema_unknown_calls;
				s_ic = g_forja_sema_irq_checked;
				s_iu = g_forja_sema_irq_used;
			}
			// 244 in the app: GetThreadId ("Hilo sin el núcleo"): answered by the cache, checked against the kernel, sent to the kernel,
			// and the kernel's guest cycles a call on the checks.
			{
				static u64 s_h = 0, s_c = 0, s_k = 0;
				if (interval > 0.0 && vm_state == VMState::Running)
				{
					const int tm = g_forja_tid_mode.load(std::memory_order_relaxed);
					ProbeLog("GetThreadId cache (244): answered=%.0f checked=%.0f mismatches=%llu to_kernel=%.0f kernel_cycles=%.0f (%s)\n",
						static_cast<double>(g_orbis_tid_hits - s_h) / interval, static_cast<double>(g_orbis_tid_checks - s_c) / interval,
						static_cast<unsigned long long>(g_orbis_tid_mismatches), static_cast<double>(g_forja_tid_kernel - s_k) / interval,
						g_forja_tid_kcycles_n ? static_cast<double>(g_forja_tid_kcycles_sum) / static_cast<double>(g_forja_tid_kcycles_n) : 0.0,
						g_orbis_hle_tid.load(std::memory_order_relaxed) ? "answers" : g_orbis_tid.off ? "off for the session" :
						tm == 2 ? "checking" : tm == 1 ? "check only" : "off");
				}
				s_h = g_orbis_tid_hits;
				s_c = g_orbis_tid_checks;
				s_k = g_forja_tid_kernel;
			}
			// 226 in the app: "Gráficos ligeros" as the running settings have it, when it changes (the 224's line came too early).
			{
				static int s_light = -1;
				const int light = LightGraphicsOn() ? 1 : 0;
				if (light != s_light && vm_state == VMState::Running)
				{
					ProbeLog("Light graphics (224 in the app): %s (mipmaps %s, blending %d)\n", light ? "on" : "off",
						EmuConfig.GS.HWMipmap ? "on" : "off", static_cast<int>(EmuConfig.GS.AccurateBlendingUnit));
					s_light = light;
				}
			}
			// 218 in the app: XGKICK packets a second in one pass, and how many had an A+D write / went through the handler.
			{
				static u64 s_xp = 0, s_xa = 0, s_xh = 0;
				const u64 xp = g_forja_xgk_packets.load(std::memory_order_relaxed), xa = g_forja_xgk_ad.load(std::memory_order_relaxed),
				          xh = g_forja_xgk_handler.load(std::memory_order_relaxed);
				if (g_forja_xgkick_one.load(std::memory_order_relaxed) && xp != s_xp && interval > 0.0 && vm_state == VMState::Running)
					ProbeLog("VU1 XGKICK one pass (218): per_second=%.0f with_ad=%.1f%% handler=%.1f%%\n",
						static_cast<double>(xp - s_xp) / interval, 100.0 * static_cast<double>(xa - s_xa) / static_cast<double>(xp - s_xp),
						100.0 * static_cast<double>(xh - s_xh) / static_cast<double>(xp - s_xp));
				static u64 s_dp = 0, s_db = 0; // 580 in the app
				static u32 s_turns = 0; // 581
				const u64 dp = ForjaShadow::g_directo_packets.load(std::memory_order_relaxed), db = ForjaShadow::g_directo_bytes.load(std::memory_order_relaxed);
				if (dp != s_dp && xp != s_xp && interval > 0.0 && vm_state == VMState::Running)
					ProbeLog("VU1 packets in place (580): per_second=%.0f of_all=%.1f%% mb_s=%.1f; back to the start (581) per_second=%.1f\n",
						static_cast<double>(dp - s_dp) / interval, 100.0 * static_cast<double>(dp - s_dp) / static_cast<double>(xp - s_xp),
						static_cast<double>(db - s_db) / 1048576.0 / interval, static_cast<double>(g_forja_vu1_hot_turns - s_turns) / interval);
				static u64 s_made = 0, s_unmade = 0; // 585
				const u64 made = ForjaHechos::g_pieces.load(std::memory_order_relaxed), unmade = ForjaHechos::g_unmade.load(std::memory_order_relaxed);
				if (made != s_made && interval > 0.0 && vm_state == VMState::Running)
					ProbeLog("VU1 vertices made for the GS (585): strips per_second=%.0f put_back=%.1f%%\n", static_cast<double>(made - s_made) / interval,
						100.0 * static_cast<double>(unmade - s_unmade) / static_cast<double>(made - s_made));
				s_made = made;
				s_unmade = unmade;
				s_turns = g_forja_vu1_hot_turns;
				s_dp = dp;
				s_db = db;
				s_xp = xp;
				s_xa = xa;
				s_xh = xh;
			}
			if (vm_state == VMState::Running)
				ForjaVu0Beat(static_cast<unsigned>(interval + 0.5)); // 428 in the app
			// 216 in the app: EE blocks made long and the branches kept inside them, since the start (a reset makes them again).
			{
				static u64 s_tb = 0;
				const u64 tb = g_forja_trace_blocks.load(std::memory_order_relaxed);
				if (tb != s_tb && vm_state == VMState::Running)
					ProbeLog("EE long blocks (216): blocks=%llu branches_kept=%llu inside=%llu unreached=%u\n", static_cast<unsigned long long>(tb),
						static_cast<unsigned long long>(g_forja_trace_kept.load(std::memory_order_relaxed)),
						static_cast<unsigned long long>(g_forja_region_jumps.load(std::memory_order_relaxed)), g_forja_region_rest.load(std::memory_order_relaxed)); // the last two: 502
				s_tb = tb;
			}
			// 198 in the app: the EE's waits for the VIF thread by where they came from (share of the EE's time: TSC ticks against the TSC's
			// own rate over the interval), and the thread's sleeps a second.
			{
				static u64 s_wt[13] = {}, s_wtsc = 0;
				const u64 tsc = __builtin_ia32_rdtsc();
				u64 now[13];
				for (int k = 0; k < 10; k++)
					now[k] = ForjaVifT::g_wait_ticks[k].load(std::memory_order_relaxed);
				now[10] = ForjaVifT::g_sleeps.load(std::memory_order_relaxed);
				now[11] = ForjaVifT::g_thread_busy_ticks.load(std::memory_order_relaxed); // 199 in the app
				now[12] = ForjaVifT::g_mtvu_polls.load(std::memory_order_relaxed);
				if (s_wtsc && tsc > s_wtsc && ForjaVifT::g_mode.load(std::memory_order_relaxed) && interval > 0.0 && vm_state == VMState::Running)
				{
					const double t = static_cast<double>(tsc - s_wtsc);
					double p[10];
					for (int k = 0; k < 10; k++)
						p[k] = 100.0 * static_cast<double>(now[k] - s_wt[k]) / t;
					ProbeLog("VIF thread (198): ee_wait_pct reg_read=%.1f reg_write=%.1f gif_dma=%.1f vif1_dma=%.1f fifo=%.1f state=%.1f vu_ring=%.1f "
						"wait_vu=%.1f vif_transfer=%.1f other=%.1f thread_sleeps_per_second=%.0f\n", p[0], p[1], p[2], p[3], p[4], p[5], p[6], p[7], p[8],
						p[9], static_cast<double>(now[10] - s_wt[10]) / interval);
					ProbeLog("VIF thread (199): thread_busy_pct=%.1f vu_flag_polls_per_second=%.0f\n",
						100.0 * static_cast<double>(now[11] - s_wt[11]) / t, static_cast<double>(now[12] - s_wt[12]) / interval);
				}
				std::copy(std::begin(now), std::end(now), s_wt);
				s_wtsc = tsc;
			}
			// 193 in the app, "VIF en su hilo" step 2: the VIF1 pieces a second without and with a hard code, their codes, the share of the
			// EE's time each took (TSC ticks against the TSC's own rate over the interval), the codes before the first hard one, and the
			// hard codes by kind.
			{
				static u64 s_vm[12] = {}, s_tsc = 0;
				const u64 tsc = __builtin_ia32_rdtsc();
				const u64 now[12] = {g_forja_vifm_pieces[0], g_forja_vifm_pieces[1], g_forja_vifm_codes[0], g_forja_vifm_codes[1], g_forja_vifm_ticks[0],
					g_forja_vifm_ticks[1], g_forja_vifm_hardcodes, g_forja_vifm_prefix, g_forja_vifm_hard_by[0], g_forja_vifm_hard_by[2] + g_forja_vifm_hard_by[3],
					g_forja_vifm_hard_by[4], g_forja_vifm_hard_by[1] + g_forja_vifm_hard_by[5] + g_forja_vifm_hard_by[6] + g_forja_vifm_hard_by[7]};
				if (s_tsc && tsc > s_tsc && now[0] + now[1] > s_vm[0] + s_vm[1] && interval > 0.0 && vm_state == VMState::Running)
				{
					const double ticks = static_cast<double>(tsc - s_tsc);
					double d[12];
					for (int k = 0; k < 12; k++)
						d[k] = static_cast<double>(now[k] - s_vm[k]);
					ProbeLog("VIF1 pieces (193): easy_per_second=%.0f hard_per_second=%.0f codes_easy=%.0f codes_hard=%.0f codes_before_first_hard=%.0f "
						"ee_pct_easy=%.1f ee_pct_hard=%.1f hard_codes_per_second=%.0f (direct=%.0f flush=%.0f mscalf=%.0f other=%.0f)\n",
						d[0] / interval, d[1] / interval, d[2] / interval, d[3] / interval, d[7] / interval, 100.0 * d[4] / ticks, 100.0 * d[5] / ticks,
						d[6] / interval, d[8] / interval, d[9] / interval, d[10] / interval, d[11] / interval);
				}
				std::copy(std::begin(now), std::end(now), s_vm);
				s_tsc = tsc;
			}
			// 151 in the app, "VIF1 en menos turnos": the VIF1 steps joined into the scan (EE thread, like this heartbeat).
			static u64 s_last_vif1_fused = 0, s_last_not[5] = {};
			const s32 limit = g_forja_vif1_fuse.load(std::memory_order_relaxed);
			if (limit > 4 && interval > 0.0 && vm_state == VMState::Running)
			{
				double why[5];
				for (int i = 0; i < 5; i++)
					why[i] = static_cast<double>(g_forja_vif1_not_joined[i] - s_last_not[i]) / interval;
				ProbeLog("VIF1 in fewer turns: steps_joined_per_second=%.0f (under %d cycles); not joined per second: over_limit=%.0f "
						 "counter_due=%.0f iop_owed=%.0f run_cap=%.0f waits=%.0f\n",
					static_cast<double>(g_forja_vif1_fused - s_last_vif1_fused) / interval, limit, why[0], why[1], why[2], why[3], why[4]);
			}
			s_last_vif1_fused = g_forja_vif1_fused;
			std::copy(std::begin(g_forja_vif1_not_joined), std::end(g_forja_vif1_not_joined), s_last_not);
			// 214 in the app: the EE recompiler's dump at the 12th and the 24th heartbeat of play (this is the EE thread, between blocks).
			if (s_ee_jit_dump_wanted && vm_state == VMState::Running && PerformanceMetrics::GetInternalFPS() >= 5.0f)
			{
				s_ee_jit_dump_beats++;
				if (g_forja_ee_counts && (s_ee_jit_dump_beats == 8 || s_ee_jit_dump_beats == 20))
					ForjaEECountsZero();
				if (s_ee_jit_dump_beats == 12 || s_ee_jit_dump_beats == 24)
					ForjaEEJitDump(s_ee_jit_dump_lo, s_ee_jit_dump_hi);
			}
			// 220 in the app: the VIF1's codes, given a buffer at the 12th heartbeat of play (this is the EE thread, as the VIF1 loop), written
			// when full (or after the 18th, with what it has).
			if (s_vif1_rec_wanted && vm_state == VMState::Running && PerformanceMetrics::GetInternalFPS() >= 5.0f)
			{
				s_vif1_rec_beats++;
				if (s_vif1_rec_beats == 12 && !g_forja_vifrec_buf)
				{
					constexpr u32 cap = 1u << 20; // 8 MB
					g_forja_vifrec_buf = static_cast<u64*>(malloc(cap * sizeof(u64)));
					g_forja_vifrec_n = 0;
					g_forja_vifrec_cap = g_forja_vifrec_buf ? cap : 0;
					ProbeLog("VIF1 dump (220): %s\n", g_forja_vifrec_buf ? "recording" : "no memory for it");
					if (!g_forja_vifrec_buf)
						s_vif1_rec_wanted = false;
				}
				else if (g_forja_vifrec_buf && (g_forja_vifrec_n >= g_forja_vifrec_cap || s_vif1_rec_beats >= 18))
				{
					const double secs = 5.0 * (s_vif1_rec_beats - 12); // at most: the heartbeats are ~5 s apart
					const u32 n = g_forja_vifrec_n;
					FILE* f = std::fopen("/data/ForjaSX2/logs/vif1-0.bin", "wb");
					if (f)
					{
						const u32 head[4] = {0x31464956u /* VIF1 */, 0x31303052u /* R001 */, n, static_cast<u32>(secs * 1000.0)};
						std::fwrite(head, sizeof(head), 1, f);
						std::fwrite(g_forja_vifrec_buf, sizeof(u64), n, f);
						std::fclose(f);
					}
					ProbeLog("VIF1 dump (220): %u entries in %.2f s to logs/vif1-0.bin%s\n", n, secs, f ? "" : " (could not write it)");
					free(g_forja_vifrec_buf);
					g_forja_vifrec_buf = nullptr;
					g_forja_vifrec_cap = 0;
					s_vif1_rec_wanted = false;
				}
			}
			// 152 in the app, the VU1's map: a dump at the 12th and the 24th heartbeat of play (~60 and ~120 s).
			if ((s_vu1_map_wanted || s_vu1_runs_wanted) && vm_state == VMState::Running && PerformanceMetrics::GetInternalFPS() >= 5.0f)
			{
				s_vu1_map_beats++;
				if (s_vu1_runs_wanted && s_vu1_map_beats % 3 == 0) // 478 in the app
				{
					g_orbis_vu1_dump_request.store(2, std::memory_order_relaxed);
					ProbeLog("VU1 runs: asked for after %u heartbeats of play\n", s_vu1_map_beats);
				}
				else if (s_vu1_map_wanted && (s_vu1_map_beats == 12 || s_vu1_map_beats == 24))
				{
					g_orbis_vu1_dump_request.store(1, std::memory_order_relaxed);
					ProbeLog("VU1 map: dump requested after %u heartbeats of play\n", s_vu1_map_beats);
				}
			}
			// 152 in the app, "Ahorro del VU1": the microcode uploads and the ones kept (their bytes already there).
			static u64 s_last_mpg = 0, s_last_mpg_same = 0;
			const u64 mpg = g_forja_mpg_total, mpg_same = g_forja_mpg_same; // VU thread's counters (read whole, 64-bit)
			if (g_forja_vu1_ahorro.load(std::memory_order_relaxed) && interval > 0.0 && vm_state == VMState::Running)
				ProbeLog("VU1 savings: microcode_uploads_per_second=%.0f kept_same=%.0f\n", static_cast<double>(mpg - s_last_mpg) / interval,
					static_cast<double>(mpg_same - s_last_mpg_same) / interval);
			s_last_mpg = mpg;
			s_last_mpg_same = mpg_same;
			// 157 in the app, "Registros entre bloques": blocks compiled for a handed-on map and branches that handed registers on, so far.
			// 160 in the app, "Banderas muertas seguras": programs that keep a flag at their jumps, and readers the scan missed, so far.
			if (g_forja_vu1_dead_flags.load(std::memory_order_relaxed) && vm_state == VMState::Running)
				ProbeLog("VU1 dead flags: programs_keeping_flags=%llu missed_readers=%llu status_one_copy_jumps=%llu branches=%llu mac_moves=%llu\n",
					static_cast<unsigned long long>(g_forja_vu1_flag_risk_progs.load(std::memory_order_relaxed)),
					static_cast<unsigned long long>(g_forja_vu1_flag_missed.load(std::memory_order_relaxed)),
					static_cast<unsigned long long>(g_forja_vu1_status_one_copy_jumps.load(std::memory_order_relaxed)),
					static_cast<unsigned long long>(g_forja_vu1_status_one_copy_branches.load(std::memory_order_relaxed)),
					static_cast<unsigned long long>(g_forja_vu1_mac_one_copy_moves.load(std::memory_order_relaxed)));
			if (g_forja_vu1_keep_regs.load(std::memory_order_relaxed) && vm_state == VMState::Running)
				ProbeLog("VU1 registers between blocks: kept_blocks=%llu handing_branches=%llu\n",
					static_cast<unsigned long long>(g_forja_vu1_kept_blocks.load(std::memory_order_relaxed)),
					static_cast<unsigned long long>(g_forja_vu1_kept_links.load(std::memory_order_relaxed)));
			// 158 in the app: the copies "Tres operandos" left out, and the VU memory addresses that loaded the base or reused it, so far.
			if ((g_forja_vu1_three_op.load(std::memory_order_relaxed) || g_forja_vu1_mem_reg.load(std::memory_order_relaxed) ||
				    g_forja_vu1_mac_just.load(std::memory_order_relaxed)) &&
				vm_state == VMState::Running)
				ProbeLog("VU1 compile savings: copies_left_out=%llu mem_base_loads=%llu mem_base_reuses=%llu mac_flags_left_out=%llu\n",
					static_cast<unsigned long long>(g_forja_vu1_three_op_copies.load(std::memory_order_relaxed)),
					static_cast<unsigned long long>(g_forja_vu1_mem_reg_loads.load(std::memory_order_relaxed)),
					static_cast<unsigned long long>(g_forja_vu1_mem_reg_reuses.load(std::memory_order_relaxed)),
					static_cast<unsigned long long>(g_forja_vu1_mac_left_out.load(std::memory_order_relaxed)));
			// 167 in the app, "VIF en tramos": its mode (0 off, 1 checking, 2 on), the runs sent so far and what they carried, and the
			// check (UNPACKs predicted right, wrong; the first wrong one: prediction / what the normal path sent).
			{
				const int tm = g_forja_vif_tramos_mode.load(std::memory_order_relaxed);
				const u64 wrong = g_forja_vif_tramos_wrong.load(std::memory_order_acquire);
				if ((tm != 0 || wrong != 0) && vm_state == VMState::Running)
				{
					char first[200] = "";
					if (wrong)
					{
						const u32(&w)[2][10] = g_forja_vif_tramos_first_wrong;
						snprintf(first, sizeof(first),
							" first_wrong=[same_data=%u addr=%x/%x size=%u/%u cmd=%x/%x usn=%u/%u aligned=%u/%u num=%u/%u cycle=%x/%x mode=%u/%u mask=%x/%x]",
							w[1][0], w[0][1], w[1][1], w[0][2], w[1][2], w[0][3], w[1][3], w[0][4], w[1][4], w[0][5], w[1][5], w[0][6], w[1][6],
							w[0][7], w[1][7], w[0][8], w[1][8], w[0][9], w[1][9]);
					}
					ProbeLog("VIF in runs: mode=%d runs=%llu unpacks=%llu words=%llu checked=%llu wrong=%llu%s\n", tm,
						static_cast<unsigned long long>(g_forja_vif_tramos_runs.load(std::memory_order_relaxed)),
						static_cast<unsigned long long>(g_forja_vif_tramos_unpacks.load(std::memory_order_relaxed)),
						static_cast<unsigned long long>(g_forja_vif_tramos_words.load(std::memory_order_relaxed)),
						static_cast<unsigned long long>(g_forja_vif_tramos_checked.load(std::memory_order_relaxed)),
						static_cast<unsigned long long>(wrong), first);
				}
			}
			// 169 in the app, "Cola corta del VU1": the lap that ran these 5 s, then (VU1ColaAlterna) the next one: 16384, 2048, 1024,
			// 512 KB, 20 s each (4 meters), so each size gets turns in the same scenes.
			// 170 in the app: the VIF1 DMA tags read per second, per kind (which ones a game's chains use, and how many steps they make).
			if (g_forja_vif_adelanto.load(std::memory_order_relaxed) && vm_state == VMState::Running && interval > 0.0)
			{
				static u64 s_tags[8] = {};
				double r[8];
				for (int i = 0; i < 8; i++)
				{
					const u64 now = g_orbis_vif1_tag_ids[i];
					r[i] = static_cast<double>(now - s_tags[i]) / interval;
					s_tags[i] = now;
				}
				ProbeLog("VIF1 tags per second: refe=%.0f cnt=%.0f next=%.0f ref=%.0f refs=%.0f call=%.0f ret=%.0f end=%.0f\n", r[0], r[1], r[2],
					r[3], r[4], r[5], r[6], r[7]);
			}
			// 180 in the app, "A/B en un dibujo" (counting only): draws a second, the palette cuts a run of two textures could skip, and
			// the draws there would be with them joined (written whenever something was joinable).
			// 181: draws a second from every flush (the 180 took a counter the 139 meter resets), the scissor-only joins, why the other
			// cuts can't join, runs broken by another flush, and the runs' lengths.
			if (vm_state == VMState::Running && interval > 0.0)
			{
				static u64 s_ab_draws = 0, s_ab_join = 0, s_ab_runs = 0, s_ab_sc = 0, s_ab_broken = 0, s_ab_block[12] = {}, s_ab_len[6] = {};
				const u64 draws = g_forja_draws_total, join = g_forja_ab_joinable, runs = g_forja_ab_runs, sc = g_forja_ab_joinable_sc;
				const double d = static_cast<double>(draws - s_ab_draws) / interval, j = static_cast<double>(join - s_ab_join) / interval;
				const double js = static_cast<double>(sc - s_ab_sc) / interval;
				if (join != s_ab_join || sc != s_ab_sc)
				{
					double bl[12], ln[6];
					for (int k = 0; k < 12; k++)
					{
						const u64 v = g_forja_ab_block[k];
						bl[k] = static_cast<double>(v - s_ab_block[k]) / interval;
						s_ab_block[k] = v;
					}
					for (int k = 0; k < 6; k++)
					{
						const u64 v = g_forja_ab_len[k];
						ln[k] = static_cast<double>(v - s_ab_len[k]) / interval;
						s_ab_len[k] = v;
					}
					ProbeLog("GS A/B joins (182): draws_per_second=%.0f joinable_per_second=%.0f scissor_only_per_second=%.0f draws_after_exact=%.0f "
							 "draws_after_with_scissor=%.0f draws_after_with_tex1=%.0f (%.2fx fewer) runs_per_second=%.0f broken_per_second=%.0f\n",
						d, j, js, d - j, d - j - js, d - j - js - bl[7], (d - j - js - bl[7]) > 0.0 ? d / (d - j - js - bl[7]) : 0.0,
						static_cast<double>(runs - s_ab_runs) / interval, static_cast<double>(g_forja_ab_broken - s_ab_broken) / interval);
					ProbeLog("GS A/B blocks (182): joinable=%.0f not_other_context=%.0f format=%.0f frame_or_zbuf=%.0f test=%.0f alpha_or_fba=%.0f clamp=%.0f "
							 "tex1_only=%.0f xyoffset=%.0f third_texture=%.0f scissor_only=%.0f; runs of 1/2/3-4/5-8/9-16/17+ draws a second: %.0f %.0f %.0f %.0f %.0f %.0f\n",
						bl[0], bl[1], bl[2], bl[3], bl[4], bl[5], bl[6], bl[7], bl[8], bl[9], bl[11], ln[0], ln[1], ln[2], ln[3], ln[4], ln[5]);
				}
				s_ab_draws = draws;
				s_ab_join = join;
				s_ab_runs = runs;
				s_ab_sc = sc;
				s_ab_broken = g_forja_ab_broken;
			}
			// 178 in the app, "Detalle de los cortes": every 30 s (6 meters), the next 12 palette cuts.
			if (s_gs_cut_detail && vm_state == VMState::Running)
			{
				static unsigned s_cut_meters = 0;
				if (++s_cut_meters % 6 == 0)
					g_forja_pal_detail.store(12, std::memory_order_relaxed);
			}
			// 175 in the app, "VIF sin copia": its mode, the unpacks read from the game's RAM, and the check (the first different: bytes, where).
			{
				const int nm = g_forja_vif_nocopy_mode.load(std::memory_order_relaxed);
				const u64 nwrong = g_forja_vif_nocopy_wrong.load(std::memory_order_acquire);
				if ((nm != 0 || nwrong != 0) && vm_state == VMState::Running)
				{
					// 176 in the app: the pages it reads without the copy, the per-frame ones, and the bytes each way so far.
					u32 safe_pages = 0, dynamic_pages = 0;
					for (u32 p = 0; p < (Ps2MemSize::MainRam >> 12); p++)
					{
						const bool dyn = g_forja_vif_page_dynamic[p].load(std::memory_order_relaxed) != 0;
						dynamic_pages += dyn ? 1u : 0u;
						safe_pages += (!dyn && g_forja_vif_page_good[p].load(std::memory_order_relaxed) >= 256) ? 1u : 0u;
					}
					const u64 bram = g_forja_vif_nocopy_bytes_ram.load(std::memory_order_relaxed);
					const u64 bcopy = g_forja_vif_nocopy_bytes_copied.load(std::memory_order_relaxed);
					ProbeLog("VIF without copy: mode=%d from_ram=%llu checked=%llu wrong=%llu late_wrong=%llu safe_pages=%u per_frame_pages=%u "
							 "bytes_from_ram_pct=%.1f first_wrong=[bytes=%u at=%u]\n",
						nm, static_cast<unsigned long long>(g_forja_vif_nocopy_ptr.load(std::memory_order_relaxed)),
						static_cast<unsigned long long>(g_forja_vif_nocopy_checked.load(std::memory_order_relaxed)),
						static_cast<unsigned long long>(nwrong), static_cast<unsigned long long>(g_forja_vif_nocopy_late.load(std::memory_order_relaxed)),
						safe_pages, dynamic_pages, (bram + bcopy) ? 100.0 * static_cast<double>(bram) / static_cast<double>(bram + bcopy) : 0.0,
						g_forja_vif_nocopy_first_wrong[0], g_forja_vif_nocopy_first_wrong[1]);
				}
			}
			// 174 in the app, "Animación a medias": the vsyncs it skipped the decoding, the word's changes, and the vsyncs the word held
			// something else (not this program, or still loading).
			if (s_scripts_gc != 0 && s_scripts.lua != 0 && vm_state == VMState::Running) // 527 in the app
				ProbeLog("Scripts' garbage (527): %u collections, %llu KB, longest wait %u vsyncs%s, least left %d KB, %u KB left now\n", s_scripts.collections,
					static_cast<unsigned long long>(s_scripts.collected >> 10), s_scripts.longest_wait, s_scripts.asked ? " (asked for one now)" : "",
					s_scripts.least_left == ~0u ? -1 : static_cast<int>(s_scripts.least_left >> 10),
					(memRead32(s_scripts.heap + 68) - memRead32(s_scripts.heap + 64)) >> 10);
			if (s_free_frame.mode != 0 && s_free_frame.count_addr != 0 && vm_state == VMState::Running)
				ProbeLog("60 FPS where they fit (404): %s now; use=%.2f of a vsync, %.1f frames/s begun; limit=%.2f rest=%u; tries=%llu failed=%llu "
						 "shortened=%llu on=%llu of %llu vsyncs foreign=%llu kept=%llu\n", s_free_frame.on ? "on" : "off", s_free_frame.last_use,
					s_free_frame.last_fps, s_free_frame.limit, s_free_frame.rest, static_cast<unsigned long long>(s_free_frame.tries),
					static_cast<unsigned long long>(s_free_frame.failed), static_cast<unsigned long long>(s_free_frame.shortened),
					static_cast<unsigned long long>(s_free_frame.vsyncs_on), static_cast<unsigned long long>(s_free_frame.vsyncs),
					static_cast<unsigned long long>(s_free_frame.foreign), static_cast<unsigned long long>(s_free_frame.kept));
			if (ForjaFreeFrameMeter& m = s_free_meter; m.n[0] + m.n[1] + m.n[2] != 0 && vm_state == VMState::Running) // 725 in the app
			{
				const auto mean = [&m](int i) { return m.n[i] ? m.use[i] / m.n[i] : 0.0; };
				const unsigned kept = m.kept[0] + m.kept[1] + m.kept[2];
				ProbeLog("60 FPS where they fit (725): use of a frame's first vsync after one of 1: %.3f (%u), after a longer one: %.3f (%u); of its others: %.3f (%u); "
						 "kept two: %u after one of 1, %u after a longer one, owing %.2f on average (under 0.5: %u, under 1: %u, more: %u); ends with less than %.2f owed\n",
					mean(0), m.n[0], mean(1), m.n[1], mean(2), m.n[2], m.kept_after[0], m.kept_after[1], kept ? m.kept_lag / kept : 0.0, m.kept[0], m.kept[1], m.kept[2],
					s_free_frame.MostLag());
				if (AutotestRunning())
				{
					m.map[m.map_n] = '\0';
					ProbeLog("60 FPS where they fit (725), each vsync: %s\n", m.map);
				}
				const unsigned length = m.length;
				m = {};
				m.length = length;
			}
			if (const u32 hand = g_forja_hand_calls.load(std::memory_order_relaxed); hand && vm_state == VMState::Running) // 437 in the app
			{
				static u32 hand_before = 0;
				ProbeLog("Hand-written functions (437 in the app): %u calls since the last line, %u left to the game's code in all\n",
					hand - hand_before, g_forja_hand_left.load(std::memory_order_relaxed));
				hand_before = hand;
			}
			if (char mano[512]; vm_state == VMState::Running && ForjaManoCuenta(mano, sizeof(mano))) // 507 in the app
				ProbeLog("Hand-written functions (507 in the app), calls since the last line (+left to the game's code):%s\n", mano);
			if (static u64 mano_cycles[2] = {}; vm_state == VMState::Running && g_forja_mano_cycles[0] != mano_cycles[0]) // 529 in the app
			{
				const u64 took = g_forja_mano_cycles[0] - mano_cycles[0], charged = g_forja_mano_cycles[1] - mano_cycles[1];
				mano_cycles[0] += took;
				mano_cycles[1] += charged;
				ProbeLog("Hand-written functions' cost (529 in the app): %.1f M of the PS2's cycles since the last line, %.1f M charged (%.0f %%)\n",
					static_cast<double>(took) / 1e6, static_cast<double>(charged) / 1e6, 100.0 * static_cast<double>(charged) / static_cast<double>(took));
			}
			if (s_anim_half_on && vm_state == VMState::Running)
				ProbeLog("Animation at half rate: skipped_vsyncs=%llu swaps=%llu foreign=%llu\n", static_cast<unsigned long long>(s_anim_half_skipped),
					static_cast<unsigned long long>(s_anim_half_swaps), static_cast<unsigned long long>(s_anim_half_foreign));
			// 315 in the app, "Grabador despierto": its A/B line and side change are in ps4/vm/HostVM.cpp since the 318, with the
			// Performance line's window (here they went by the EE's clock and each Performance window mixed both sides).
			// 183 in the app, "A/B en un dibujo": switches between the slots, joined draws flushed, those sent as one draw (and their
			// pieces), those drawn back piece by piece, why (a pass that couldn't be kept, the configurations differing), and where the
			// first differences were (bytes of GSHWDrawConfig; 0xFFFF000x = LOD both ways, filters, too many vertices, index counts).
			{
				static u64 s_ab[8] = {};
				const u64 now[8] = {g_forja_ab_switches, g_forja_ab_flushes, g_forja_ab_one_draws, g_forja_ab_one_segs, g_forja_ab_replays,
					g_forja_ab_replay_segs, g_forja_ab_capture_fail, g_forja_ab_mismatch};
				const int abm = g_forja_gs_ab.load(std::memory_order_relaxed);
				if (abm != 0 && vm_state == VMState::Running && interval > 0.0)
				{
					double d[8];
					for (int k = 0; k < 8; k++)
						d[k] = static_cast<double>(now[k] - s_ab[k]) / interval;
					ProbeLog("GS A/B draw (183): mode=%d switches_per_second=%.0f joined_per_second=%.0f one_draw_per_second=%.0f (pieces %.0f) "
						"piece_by_piece_per_second=%.0f (pieces %.0f) capture_fail=%.0f mismatch=%.0f first_diffs=%x,%x,%x,%x,%x,%x,%x,%x\n",
						abm, d[0], d[1], d[2], d[3], d[4], d[5], d[6], d[7], g_forja_ab_diff_offset[0], g_forja_ab_diff_offset[1],
						g_forja_ab_diff_offset[2], g_forja_ab_diff_offset[3], g_forja_ab_diff_offset[4], g_forja_ab_diff_offset[5],
						g_forja_ab_diff_offset[6], g_forja_ab_diff_offset[7]);
					// 185: why the switches weren't taken so far (nothing pending, another context, a global register, PRIM, TEX0,
					// palette, shared registers, the slot's registers).
					static u64 s_mix = 0;
					if (g_forja_gs_ab_mix.load(std::memory_order_relaxed) != 0) // 393
						ProbeLog("GS A/B with two formats (393): switches_per_second=%.0f\n", static_cast<double>(g_forja_ab_mix_switches - s_mix) / interval);
					s_mix = g_forja_ab_mix_switches;
					// 545, "A/B por pasadas": runs drawn as two passes, their pieces, the draws they took, and why others weren't.
					static u64 s_pass[ForjaAbPassCount] = {};
					if (g_forja_gs_ab_passes.load(std::memory_order_relaxed) != 0)
					{
						double p[ForjaAbPassCount];
						for (int k = 0; k < ForjaAbPassCount; k++)
							p[k] = static_cast<double>(g_forja_ab_pass_n[k] - s_pass[k]) / interval;
						ProbeLog("GS A/B by passes (545): runs_per_second=%.0f pieces=%.0f draws=%.0f; refused: rule=%.0f reads=%.0f mesh=%.0f "
								 "repeated=%.0f\n",
							p[ForjaAbPassRuns], p[ForjaAbPassPieces], p[ForjaAbPassDraws], p[ForjaAbPassRule], p[ForjaAbPassReads], p[ForjaAbPassMesh],
							p[ForjaAbPassRepeated]);
						ProbeLog("GS A/B by registers (573): per second: known=%.0f learned=%.1f joined_after=%.1f alone=%.0f; the runs' traces at the front: "
								 "taken=%llu checked=%llu wrong=%llu; palettes covered by the next: skipped=%llu checked=%llu wrong=%llu\n",
							p[ForjaAbPassKnown], p[ForjaAbPassLearned], p[ForjaAbPassWrong], p[ForjaAbPassAlone], ForjaGsDos::g_back.run_taken,
							ForjaGsDos::g_back.run_checked, ForjaGsDos::g_back.run_wrong, ForjaGsDos::g_back.clut_skipped, ForjaGsDos::g_back.clut_checked, ForjaGsDos::g_back.clut_wrong);
					}
					std::memcpy(s_pass, g_forja_ab_pass_n, sizeof(s_pass));
					ProbeLog("GS A/B switches refused (185): pending=%llu context=%llu global=%llu prim=%llu tex0=%llu palette=%llu shared=%llu slot=%llu\n",
						static_cast<unsigned long long>(g_forja_ab_switch_fail[0]), static_cast<unsigned long long>(g_forja_ab_switch_fail[1]),
						static_cast<unsigned long long>(g_forja_ab_switch_fail[2]), static_cast<unsigned long long>(g_forja_ab_switch_fail[3]),
						static_cast<unsigned long long>(g_forja_ab_switch_fail[4]), static_cast<unsigned long long>(g_forja_ab_switch_fail[5]),
						static_cast<unsigned long long>(g_forja_ab_switch_fail[6]), static_cast<unsigned long long>(g_forja_ab_switch_fail[7]));
					if (g_forja_gif_cut[0] != 0) // 576: only if the game had any
						ProbeLog("GIF packets cut (576): in_a_loop=%llu own_handler=%llu ended_there=%llu\n", static_cast<unsigned long long>(g_forja_gif_cut[0]),
							static_cast<unsigned long long>(g_forja_gif_cut[1]), static_cast<unsigned long long>(g_forja_gif_cut[2]));
					// 187: why the captures failed so far (0 twice, 1 depth as target, 2 expansion, 3 not triangles, 4 second alpha pass,
					// 5 multi-pass blend, 6 full barrier, 7 draw list, 8 no texture, 9 already A/B, 10 one barrier, 11 reads the target,
					// 12 destination alpha, 13 left out, 14 sent elsewhere), and the 12 configuration bytes that differed most often.
					{
						char cf[256];
						int n = 0;
						for (int k = 0; k < 15 && n < static_cast<int>(sizeof(cf)) - 24; k++)
							n += std::snprintf(cf + n, sizeof(cf) - n, "%s%llu", k ? "," : "", static_cast<unsigned long long>(g_forja_ab_capfail[k]));
						u32 top[12] = {}, idx[12] = {};
						const u32 sz = std::min<u32>(g_forja_ab_conf_size, 1024);
						for (u32 k = 0; k < sz; k++)
						{
							u32 v = g_forja_ab_diff_bytes[k], i = k;
							for (int t = 0; t < 12 && v; t++)
							{
								if (v > top[t])
								{
									std::swap(v, top[t]);
									std::swap(i, idx[t]);
								}
							}
						}
						char db[256];
						int m = 0;
						for (int t = 0; t < 12 && top[t] && m < static_cast<int>(sizeof(db)) - 24; t++)
							m += std::snprintf(db + m, sizeof(db) - m, "%s%x:%u", t ? "," : "", idx[t], top[t]);
						db[m] = 0;
						ProbeLog("GS A/B captures and differences (187): capture_fail_why=%s differing_bytes=%s\n", cf, m ? db : "-");
						ProbeLog("GS A/B refusals (188): lod=%llu filters=%llu bytes=%llu vertices=%llu index_len=%llu index_total=%llu alpha_retries=%llu "
							"alpha_retry_ok=%llu skipped=%llu\n", static_cast<unsigned long long>(g_forja_ab_submit_why[1]),
							static_cast<unsigned long long>(g_forja_ab_submit_why[2]), static_cast<unsigned long long>(g_forja_ab_submit_why[3]),
							static_cast<unsigned long long>(g_forja_ab_submit_why[4]), static_cast<unsigned long long>(g_forja_ab_submit_why[5]),
							static_cast<unsigned long long>(g_forja_ab_submit_why[6]), static_cast<unsigned long long>(g_forja_ab_alpha_retries),
							static_cast<unsigned long long>(g_forja_ab_alpha_retry_ok), static_cast<unsigned long long>(g_forja_ab_skipped));
						ProbeLog("GS A/B always (579): on=%d resting=%llu same_context=%llu other_mesh=%llu\n",
							g_forja_gs_ab_always.load(std::memory_order_relaxed), static_cast<unsigned long long>(g_forja_ab_by_rule),
							static_cast<unsigned long long>(g_forja_ab_same_ctx), static_cast<unsigned long long>(g_forja_ab_no_mesh));
					}
				}
				for (int k = 0; k < 8; k++)
					s_ab[k] = now[k];
			}
			// 171 in the app, "Vértices una vez": its mode, the draws read once and the vertex reads left out so far, and the check.
			{
				const int vo = g_forja_gs_vt_once.load(std::memory_order_relaxed);
				const u64 vwrong = g_forja_gs_vt_once_wrong.load(std::memory_order_acquire);
				if ((vo != 0 || vwrong != 0) && vm_state == VMState::Running)
					ProbeLog("GS vertices once: mode=%d draws=%llu reads_left_out=%llu checked=%llu wrong=%llu first_wrong=[indices=%u vertices=%u part=%u prim=%u]\n",
						vo, static_cast<unsigned long long>(g_forja_gs_vt_once_draws.load(std::memory_order_relaxed)),
						static_cast<unsigned long long>(g_forja_gs_vt_once_saved.load(std::memory_order_relaxed)),
						static_cast<unsigned long long>(g_forja_gs_vt_once_checked.load(std::memory_order_relaxed)),
						static_cast<unsigned long long>(vwrong), g_forja_gs_vt_once_first_wrong[0], g_forja_gs_vt_once_first_wrong[1],
						g_forja_gs_vt_once_first_wrong[2], g_forja_gs_vt_once_first_wrong[3]);
			}
			if (s_vu1_ring_logged && vm_state == VMState::Running)
			{
				ProbeLog("VU1 ring lap: kb=%u\n", g_orbis_mtvu_ring_kb.load(std::memory_order_relaxed));
				if (s_vu1_ring_alternate)
				{
					static const u32 kLaps[4] = {16384, 2048, 1024, 512};
					static unsigned s_ring_meters = 0;
					s_ring_meters++;
					g_orbis_mtvu_ring_kb.store(kLaps[(s_ring_meters / 4) % 4], std::memory_order_relaxed);
				}
			}
		}
		if (OrbisEEDiag::on.load(std::memory_order_relaxed) && interval > 0.0)
		{
			// 150 in the app (/data/ForjaSX2/vm-eediag): God of War II's heavy scenes (the 148, 2026-11-19) need the EE ~20 ms a frame and
			// a quarter of it is handing work to the VU1 (VIF1 DMA, ~2,100 VU1 programs a frame). Before taking that off the EE: which VIF
			// codes each game sends (the ones that need the EE's own state: MARK, FLUSH*, DIRECT*, the interrupt bit), which interrupts it
			// takes (the GS and VU1 ones handed over by the VU thread) and which system calls it makes.
			static u64 s_vif[128] = {}, s_vif_irq = 0, s_intc[16] = {}, s_dmac[16] = {}, s_sys[256] = {}, s_cpu_int[32] = {};
			static u64 s_mtvu[4] = {}, s_ev[5] = {};
			static bool s_diag_first = true;
			const auto rate = [interval](u64 now, u64 before) { return now >= before ? static_cast<double>(now - before) / interval : 0.0; };
			if (!s_diag_first)
			{
				double v[128];
				for (int i = 0; i < 128; i++)
					v[i] = rate(OrbisEEDiag::vif1_codes[i], s_vif[i]);
				double unpack = 0.0, known = 0.0;
				for (int i = 0x60; i < 0x80; i++)
					unpack += v[i];
				static constexpr int named[] = {0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x10, 0x11, 0x13, 0x14, 0x15, 0x17, 0x20, 0x30,
					0x31, 0x4a, 0x50, 0x51};
				for (const int i : named)
					known += v[i];
				double all = 0.0;
				for (int i = 0; i < 128; i++)
					all += v[i];
				if (OrbisEEDiag::on.load(std::memory_order_relaxed) == 1) // 240: not counted by the kernel meter (vm-ee-nucleo)
				ProbeLog("EE diag (150): vif1_codes_per_second unpack=%.0f mscal=%.0f mscalf=%.0f mscnt=%.0f mpg=%.0f direct=%.0f directhl=%.0f "
						 "flush=%.0f flusha=%.0f flushe=%.0f mark=%.0f mskpath3=%.0f stmask=%.0f strow=%.0f stcol=%.0f stcycl=%.0f stmod=%.0f "
						 "base=%.0f offset=%.0f itop=%.0f nop=%.0f other=%.0f with_irq_bit=%.0f\n",
					unpack, v[0x14], v[0x15], v[0x17], v[0x4a], v[0x50], v[0x51], v[0x11], v[0x13], v[0x10], v[0x07], v[0x06], v[0x20], v[0x30],
					v[0x31], v[0x01], v[0x05], v[0x03], v[0x02], v[0x04], v[0x00], all - unpack - known, rate(OrbisEEDiag::vif1_irq_codes, s_vif_irq));
				double i_[16], d_[16];
				for (int i = 0; i < 16; i++)
				{
					i_[i] = rate(OrbisEEDiag::intc_irq[i], s_intc[i]);
					d_[i] = rate(OrbisEEDiag::dmac_irq[i], s_dmac[i]);
				}
				ProbeLog("EE diag (150): intc_per_second gs=%.0f sbus=%.0f vblank_s=%.0f vblank_e=%.0f vif0=%.0f vif1=%.0f vu0=%.0f vu1=%.0f ipu=%.0f "
						 "tim0=%.0f tim1=%.0f tim2=%.0f tim3=%.0f sfifo=%.0f vu0wd=%.0f; from_vu1_thread finish=%.0f signal=%.0f label=%.0f tbit=%.0f; "
						 "dmac_per_second vif0=%.0f vif1=%.0f gif=%.0f ipu_from=%.0f ipu_to=%.0f sif0=%.0f sif1=%.0f sif2=%.0f spr_from=%.0f spr_to=%.0f\n",
					i_[0], i_[1], i_[2], i_[3], i_[4], i_[5], i_[6], i_[7], i_[8], i_[9], i_[10], i_[11], i_[12], i_[13], i_[14],
					rate(OrbisEEDiag::mtvu_finish, s_mtvu[0]), rate(OrbisEEDiag::mtvu_signal, s_mtvu[1]), rate(OrbisEEDiag::mtvu_label, s_mtvu[2]),
					rate(OrbisEEDiag::mtvu_tbit, s_mtvu[3]), d_[0], d_[1], d_[2], d_[3], d_[4], d_[5], d_[6], d_[7], d_[8], d_[9]);
				// The 10 system calls made most often, and the 8 kinds of event scheduled most often.
				std::pair<double, int> top[256];
				int count = 0;
				for (int call = 0; call < 256; call++)
				{
					const double r = rate(OrbisEEDiag::syscalls[call], s_sys[call]);
					if (r > 0.0)
						top[count++] = {r, call};
				}
				std::sort(top, top + count, [](const std::pair<double, int>& a, const std::pair<double, int>& b) { return a.first > b.first; });
				count = std::min(count, 10);
				char calls[256] = {};
				size_t used = 0;
				for (int i = 0; i < count && used + 24 < sizeof(calls); i++)
					used += std::snprintf(calls + used, sizeof(calls) - used, "%s%02x=%.0f", i ? "," : "", top[i].second, top[i].first);
				char events[256] = {};
				used = 0;
				for (int n = 0; n < 32 && used + 24 < sizeof(events); n++)
				{
					const double r = rate(OrbisEEDiag::cpu_int[n], s_cpu_int[n]);
					if (r >= 1.0)
						used += std::snprintf(events + used, sizeof(events) - used, "%s%d=%.0f", used ? "," : "", n, r);
				}
				ProbeLog("EE diag (150): syscalls_per_second %s; events_per_second %s; event_tests_with_dma=%.0f counters=%.0f iop_rapid=%.0f "
						 "intc_taken=%.0f dmac_taken=%.0f (per second)\n",
					count ? calls : "none", used ? events : "none", rate(OrbisEEDiag::ev_dma, s_ev[0]), rate(OrbisEEDiag::rcnt, s_ev[1]),
					rate(OrbisEEDiag::iop_rapid, s_ev[2]), rate(OrbisEEDiag::exc_intc, s_ev[3]), rate(OrbisEEDiag::exc_dmac, s_ev[4]));
			}
			s_diag_first = false;
			std::copy(std::begin(OrbisEEDiag::vif1_codes), std::end(OrbisEEDiag::vif1_codes), s_vif);
			std::copy(std::begin(OrbisEEDiag::intc_irq), std::end(OrbisEEDiag::intc_irq), s_intc);
			std::copy(std::begin(OrbisEEDiag::dmac_irq), std::end(OrbisEEDiag::dmac_irq), s_dmac);
			std::copy(std::begin(OrbisEEDiag::syscalls), std::end(OrbisEEDiag::syscalls), s_sys);
			std::copy(std::begin(OrbisEEDiag::cpu_int), std::end(OrbisEEDiag::cpu_int), s_cpu_int);
			s_vif_irq = OrbisEEDiag::vif1_irq_codes;
			s_mtvu[0] = OrbisEEDiag::mtvu_finish;
			s_mtvu[1] = OrbisEEDiag::mtvu_signal;
			s_mtvu[2] = OrbisEEDiag::mtvu_label;
			s_mtvu[3] = OrbisEEDiag::mtvu_tbit;
			s_ev[0] = OrbisEEDiag::ev_dma;
			s_ev[1] = OrbisEEDiag::rcnt;
			s_ev[2] = OrbisEEDiag::iop_rapid;
			s_ev[3] = OrbisEEDiag::exc_intc;
			s_ev[4] = OrbisEEDiag::exc_dmac;
		}
		{
			// Forja SX2: the SPU2 mixing cost measured in IopCounters.cpp (EE thread, like this heartbeat).
			extern u64 g_forja_spu2_calls, g_forja_spu2_sampled_ticks;
			const double spu2_ms = Common::Timer::ConvertValueToMilliseconds(g_forja_spu2_sampled_ticks);
			ProbeLog("Audio SPU2: ms_per_second=%.1f share_of_EE_thread_pct=%.1f calls_per_second=%.0f\n",
				spu2_ms / interval, spu2_ms / interval / 10.0, g_forja_spu2_calls / interval);
			g_forja_spu2_calls = 0;
			g_forja_spu2_sampled_ticks = 0;
			// The split of one sample in 16 (pcsx2/SPU2/Mixer.cpp): voices, the cores' mix and reverb, the output and its stretching.
			extern u64 g_forja_spu2_split_voices, g_forja_spu2_split_mix, g_forja_spu2_split_output;
			extern u64 g_forja_spu2_split_samples, g_forja_spu2_split_active, g_forja_spu2_split_irq;
			if (g_forja_spu2_split_samples > 0)
			{
				const double n = static_cast<double>(g_forja_spu2_split_samples);
				extern u64 g_forja_spu2_deferred_samples, g_forja_spu2_catch_ups; // Mixer.cpp: stopped voices in batches
				extern u64 g_forja_spu2_split_fx_on, g_forja_spu2_split_fx_heard, g_forja_spu2_split_fx_area; // the reverb in use?
				ProbeLog("Audio SPU2 split: voices_ms=%.1f mix_reverb_ms=%.1f output_stretch_ms=%.1f (per second) active_voices=%.1f of 48 irq_cores=%.2f "
						 "deferred_voice_samples_per_second=%.0f catch_ups_per_second=%.0f reverb_cores: area=%.2f on=%.2f heard=%.2f\n",
					Common::Timer::ConvertValueToMilliseconds(g_forja_spu2_split_voices) * 16.0 / interval,
					Common::Timer::ConvertValueToMilliseconds(g_forja_spu2_split_mix) * 16.0 / interval,
					Common::Timer::ConvertValueToMilliseconds(g_forja_spu2_split_output) * 16.0 / interval,
					g_forja_spu2_split_active / n, g_forja_spu2_split_irq / n, g_forja_spu2_deferred_samples / interval,
					g_forja_spu2_catch_ups / interval, g_forja_spu2_split_fx_area / n, g_forja_spu2_split_fx_on / n,
					g_forja_spu2_split_fx_heard / n);
				g_forja_spu2_deferred_samples = g_forja_spu2_catch_ups = 0;
				g_forja_spu2_split_fx_on = g_forja_spu2_split_fx_heard = g_forja_spu2_split_fx_area = 0;
				// pcsx2/SPU2/spu2.cpp: the EE thread waiting for the audio write thread (a full ring).
				extern u64 g_forja_audio_wait_ticks, g_forja_audio_waits, g_forja_audio_chunks;
				ProbeLog("Audio write thread: chunks_per_second=%.0f waits_per_second=%.1f EE_wait_ms_per_second=%.1f\n",
					g_forja_audio_chunks / interval, g_forja_audio_waits / interval,
					Common::Timer::ConvertValueToMilliseconds(g_forja_audio_wait_ticks) / interval);
				g_forja_audio_wait_ticks = g_forja_audio_waits = g_forja_audio_chunks = 0;
				// pcsx2/IPU/IPU.cpp: the EE polling the IPU (the shortcut moves the clock on while it is busy; vm-ipu-exacto turns it off).
				extern u64 g_forja_ipu_polls, g_forja_ipu_busy_polls, g_forja_ipu_spin_polls;
				ProbeLog("IPU polls: per_second=%.0f busy_per_second=%.0f spin_per_second=%.0f shortcut=%d\n", g_forja_ipu_polls / interval,
					g_forja_ipu_busy_polls / interval, g_forja_ipu_spin_polls / interval,
					!ForjaParejo::Marca("/data/ForjaSX2/vm-ipu-exacto") ? 1 : 0);
				g_forja_ipu_polls = g_forja_ipu_busy_polls = g_forja_ipu_spin_polls = 0;
			}
			// Compilation 66: the EE's events a second while a movie plays, the IPU's among them (pcsx2/IPU/IPUdma.cpp), and the
			// FIFO fills moved at once by the burst and the feed instead of an event each.
			{
				static u64 s_last_ipu_events[3] = {}, s_last_ipu_fills[2] = {};
				static u64 s_last_iop_sleeps = 0, s_last_iop_runs = 0; // compilation 67
				const u64 iop_sleeps = g_forja_iop_sleeps - s_last_iop_sleeps, iop_runs = g_forja_iop_runs - s_last_iop_runs;
				s_last_iop_sleeps = g_forja_iop_sleeps;
				s_last_iop_runs = g_forja_iop_runs;
				static u64 s_last_iop_batched = 0, s_last_iop_cap_moved = 0; // 245 in the app (246: the cap moved on)
				const u64 iop_batched = g_forja_iop_batched - s_last_iop_batched, iop_cap_moved = g_forja_iop_cap_moved - s_last_iop_cap_moved;
				s_last_iop_batched = g_forja_iop_batched;
				s_last_iop_cap_moved = g_forja_iop_cap_moved;
				if (g_forja_iop_batch > 0)
					ProbeLog("IOP in batches (246): left_waiting=%.0f (cap_moved=%.0f) run=%.0f asleep=%.0f a second (under %d EE cycles)\n",
						iop_batched / interval, iop_cap_moved / interval, iop_runs / interval, iop_sleeps / interval, g_forja_iop_batch);
				u64 events[3], fills[2];
				for (unsigned i = 0; i < 3; i++)
				{
					events[i] = g_forja_ipu_events[i] - s_last_ipu_events[i];
					s_last_ipu_events[i] = g_forja_ipu_events[i];
				}
				for (unsigned i = 0; i < 2; i++)
				{
					fills[i] = g_forja_ipu_inline_fills[i] - s_last_ipu_fills[i];
					s_last_ipu_fills[i] = g_forja_ipu_inline_fills[i];
				}
				if (s_video_active)
					ProbeLog("Video meter: EE events %.0f a second, the IPU's %.0f (decoder %.0f, toIPU %.0f, fromIPU %.0f); FIFO "
							 "fills moved at once %.0f out, %.0f in (the feed %s); the IOP asleep at %.0f, run at %.0f (%s)\n",
						host_polls_per_second, (events[0] + events[1] + events[2]) / interval, events[0] / interval,
						events[1] / interval, events[2] / interval, fills[0] / interval, fills[1] / interval,
						g_ps4_ipu_feed ? "on" : "off", iop_sleeps / interval, iop_runs / interval,
						g_forja_iop_sleep ? "sleep on" : "sleep off");
				else if (s_iop_sleep_game) // compilation 122
				{
					// Compilation 123: and the reading loops it knows (R3000A.cpp, ForjaNoteIopPollLoop).
					ProbeLog("IOP asleep in the game: asleep at %.0f, run at %.0f a second (%s), reading loops known %u\n", iop_sleeps / interval,
						iop_runs / interval, g_forja_iop_sleep ? "sleep on" : "sleep off", g_forja_iop_poll_loops);
					// Compilation 125: the 123 copied the IOP's code where it waited awake; at such low addresses that is the BIOS's code,
					// which the house rule keeps out of the analysis. The heartbeat's IOP_PC says where it waits, without its code.
				}
			}
			g_forja_spu2_split_voices = g_forja_spu2_split_mix = g_forja_spu2_split_output = 0;
			g_forja_spu2_split_samples = g_forja_spu2_split_active = g_forja_spu2_split_irq = 0;
		}
		// Read on the owning EE thread, once per heartbeat. No MMIO reads or
		// worker calls here: observing a stalled IPU must not advance it.
		ProbeLog("IPU state: ctrl=%08x cmd=%08x index=%d pos=%d,%d,%d,%d,%d,%d "
			"IFC=%u OFC=%u BP=%u FP=%u wait_to=%d wait_from=%d requested=%d "
			"dma_to_qwc=%u dma_to_str=%u dma_from_qwc=%u dma_from_str=%u\n",
			ipuRegs.ctrl._u32, ipu_cmd.current, ipu_cmd.index,
			ipu_cmd.pos[0], ipu_cmd.pos[1], ipu_cmd.pos[2], ipu_cmd.pos[3], ipu_cmd.pos[4], ipu_cmd.pos[5],
			g_BP.IFC, static_cast<u32>(ipuRegs.ctrl.OFC), g_BP.BP, g_BP.FP,
			IPUCoreStatus.WaitingOnIPUTo, IPUCoreStatus.WaitingOnIPUFrom, IPUCoreStatus.DataRequested,
			ipu1ch.qwc, static_cast<u32>(ipu1ch.chcr.STR), ipu0ch.qwc, static_cast<u32>(ipu0ch.chcr.STR));
		PS4Audio::LogStatus();
		PS4ProbeLogger::LogStatus();
		// Do not attribute host logging/control work to the following guest gap.
		PS4EEEventProfile::s_sampling.gap_pending = false;
		PS4EEEventProfile::LogGaps(interval);
#if defined(PCSX2_PS4_VM_BOOT_JIT)
		ProbeLog("EE JIT cumulative: compiles=%u discards=%u page_resets=%u full_resets=%u\n",
			g_orbis_rec_compiles.load(std::memory_order_relaxed), g_orbis_rec_discards.load(std::memory_order_relaxed),
			g_orbis_rec_page_resets.load(std::memory_order_relaxed), g_orbis_rec_full_resets.load(std::memory_order_relaxed));
		ProbeLog("EE blocks cleared (421 in the app): calls=%u blocks=%u\n", g_forja_clear_calls.exchange(0, std::memory_order_relaxed),
			g_forja_clear_blocks.exchange(0, std::memory_order_relaxed));
		ProbeLog("VTLB cached access sites compiled: quad_reads=%llu writes=%llu (not runtime calls)\n",
			static_cast<unsigned long long>(g_ps4_vtlb_cached_quad_reads),
			static_cast<unsigned long long>(g_ps4_vtlb_cached_writes));
		ProbeLog("EE multi-block wait cumulative: blocks=%llu fast_forwards=%llu skipped_iterations=%llu\n",
			static_cast<unsigned long long>(g_ps4_multiblock_wait_blocks),
			static_cast<unsigned long long>(g_ps4_multiblock_wait_runs),
			static_cast<unsigned long long>(g_ps4_multiblock_wait_iterations));
		if (g_forja_espera_bloques.load(std::memory_order_relaxed)) // 407 in the app
			ProbeLog("EE waits (407 in the app) cumulative: loops=%u rounds=%llu to the next event=%llu remembered (720)=%llu different=%llu\n", g_forja_espera_bloques.load(std::memory_order_relaxed),
				static_cast<unsigned long long>(g_forja_espera_vueltas), static_cast<unsigned long long>(g_forja_espera_saltos),
				static_cast<unsigned long long>(g_forja_espera_recordadas), static_cast<unsigned long long>(g_forja_espera_distintas));
		if (g_forja_exactas_miradas) // 600 in the app
			ProbeLog("EE exact waits (600 in the app) cumulative: looks=%llu skips=%llu rounds=%llu cycles=%.1fM; VU1 at work (707): stopped=%llu skips=%llu cycles=%.1fM notices=%llu\n",
				static_cast<unsigned long long>(g_forja_exactas_miradas), static_cast<unsigned long long>(g_forja_exactas_saltos),
				static_cast<unsigned long long>(g_forja_exactas_vueltas), static_cast<double>(g_forja_exactas_ciclos) / 1e6,
				static_cast<unsigned long long>(g_forja_exactas_vu1_no), static_cast<unsigned long long>(g_forja_exactas_vu1_saltos),
				static_cast<double>(g_forja_exactas_vu1_ciclos) / 1e6, static_cast<unsigned long long>(g_forja_vu1_avisos));
		ProbeLog("EE byte-copy fusion cumulative: blocks=%llu runs=%llu bytes=%llu\n",
			static_cast<unsigned long long>(g_ps4_bytecopy_blocks),
			static_cast<unsigned long long>(g_ps4_bytecopy_runs),
			static_cast<unsigned long long>(g_ps4_bytecopy_bytes));
		ProbeLog("EE byte-copy native fallback: short=%llu deadline=%llu mapping=%llu state=%llu scratch_batches=%llu last_declined_source=%08x last_declined_destination=%08x\n",
			static_cast<unsigned long long>(g_ps4_bytecopy_short),
			static_cast<unsigned long long>(g_ps4_bytecopy_deadline),
			static_cast<unsigned long long>(g_ps4_bytecopy_mapping),
			static_cast<unsigned long long>(g_ps4_bytecopy_state),
			static_cast<unsigned long long>(g_ps4_bytecopy_scratch),
			g_ps4_bytecopy_last_source, g_ps4_bytecopy_last_destination);
#endif
	}
	// (AI-assisted) Even when heartbeat throttled, keep a 1s paused tick visible. Needs proper testing.
	if (s_verbose_diag && (s_game_menu_open || vm_state == VMState::Paused) && elapsed - s_last_pause_log >= 1.0)
	{
		s_last_pause_log = elapsed;
		ProbeLog("VM paused heartbeat: seconds=%.1f EE_PC=%08x IOP_PC=%08x vsyncq=%d\n",
			elapsed, cpuRegs.pc, psxRegs.pc, MTGS::GetCurrentVsyncQueueSize());
		PS4ProbeLogger::LogStatus();
	}
	// 655 in the app: out of a game that doesn't stop for the panel. First the EE out of it, as when the panel pauses.
	if (const int stop = s_stop_asked.load(std::memory_order_relaxed); stop != 0)
	{
		if (vm_state == VMState::Running)
		{
			VMManager::SetPaused(true);
			ForjaIop::Juntar(ForjaIop::kOtros); // as below: a game saved just before
			FileMcd_FlushNow("menu");
		}
		else if (s_host_poll_outside_ee)
		{
			s_stop_asked.store(0, std::memory_order_relaxed);
			AutotestCancelByPlayer(elapsed); // 2026-12-22
			s_return_to_main_menu.store(stop == 1, std::memory_order_release);
			ProbeLog("VM stop request: %s\n", stop == 1 ? "return to main menu" : "exit application");
			VMManager::SetState(VMState::Stopping);
		}
		return;
	}
	HostPadAndMenu(elapsed, vm_state);
}

// 655 in the app: the panel closes over a game that went on.
static void ClosePanelLive(u32 raw)
{
	s_game_menu_open = s_panel_live = false;
	s_blocked_pad_buttons |= raw;
	PS4GameMenu::SetInGameMenuLive({}, s_online_still);
}

// 656 in the app: the room of the game that is open, with its panel or without it. True: this look at the controller was the dialog's.
static bool RoomHereWork(double elapsed, u32 raw, u32 pressed, bool up, bool down, bool chord)
{
	static double s_looked = 0.0;
	if (s_online)
		return false;
	PS4GameMenu::RoomHere what = PS4GameMenu::RoomHere::Nothing;
	const bool dialog = s_game_menu_open && PS4GameMenu::RoomHereVisible();
	if (elapsed - s_looked >= (dialog ? 0.1 : 0.5) || elapsed < s_looked)
	{
		s_looked = elapsed;
		what = PS4GameMenu::RoomHereTick();
	}
	if (dialog && what != PS4GameMenu::RoomHere::GoTo)
	{
		const u32 way = (raw & ORBIS_PAD_BUTTON_UP) || up ? ORBIS_PAD_BUTTON_UP : (raw & ORBIS_PAD_BUTTON_DOWN) || down ? ORBIS_PAD_BUTTON_DOWN : 0;
		const bool moves = way && (way != s_game_menu_direction || elapsed >= s_game_menu_next_repeat);
		if (moves)
			s_game_menu_next_repeat = elapsed + (way == s_game_menu_direction ? 0.12 : 0.35);
		s_game_menu_direction = way;
		const u32 chosen = chord ? static_cast<u32>(ORBIS_PAD_BUTTON_CIRCLE) : pressed & (ORBIS_PAD_BUTTON_CROSS | ORBIS_PAD_BUTTON_CIRCLE);
		if (moves || chosen)
			what = PS4GameMenu::RoomHerePress(moves ? way : 0, chosen);
	}
	if (what == PS4GameMenu::RoomHere::Start || what == PS4GameMenu::RoomHere::GoTo)
	{
		// As "Volver a la biblioteca", with the VM already paused by the panel.
		s_room_begins = what == PS4GameMenu::RoomHere::Start;
		ProbeLog("VM stop request: %s\n", s_room_begins ? "this game's room begins" : "into another one's room");
		s_game_menu_open = false;
		s_blocked_pad_buttons |= raw;
		PS4GameMenu::SetInGameMenu({});
		s_stop_asked.store(1, std::memory_order_relaxed);
		return true;
	}
	if (what == PS4GameMenu::RoomHere::Changed && s_game_menu_open)
		PublishGameMenu();
	return dialog;
}

// 723 in the app: the speedrun timer's buttons (pcsx2/ForjaCrono.h). What it takes, the game doesn't get until it is let go.
static void TimerPad(u32 raw, double elapsed, bool playing)
{
	if (s_timer_mode == ForjaCrono::No)
		return;
	if (s_timer_erase && (!s_game_menu_open || s_game_menu_selection != PS4GameMenu::ROW_TIMER_BEST)) // the question is for now
	{
		s_timer_erase = false;
		PublishTimerText();
	}
	using M = ForjaCrono::Mando;
	static constexpr std::pair<u32, u32> all[] = {{ORBIS_PAD_BUTTON_R3, M::R3}, {ORBIS_PAD_BUTTON_L3, M::L3}, {ORBIS_PAD_BUTTON_RIGHT, M::Derecha},
		{ORBIS_PAD_BUTTON_LEFT, M::Izquierda}, {ORBIS_PAD_BUTTON_UP, M::Arriba}, {ORBIS_PAD_BUTTON_DOWN, M::Abajo}, {ORBIS_PAD_BUTTON_CROSS, M::Cruz},
		{ORBIS_PAD_BUTTON_SQUARE, M::Cuadrado}, {ORBIS_PAD_BUTTON_TRIANGLE, M::Triangulo}, {ORBIS_PAD_BUTTON_CIRCLE, M::Circulo}};
	u32 held = 0;
	for (const auto& [button, bit] : all)
		held |= raw & button ? bit : 0u;
	if (!playing)
	{
		s_timer_pad.Olvida(held);
		s_timer_look = 0; // the time the game stands still isn't slowness
		if (s_game_menu_open)
			TimerSave();
		return;
	}
	const ForjaCrono::Orden order = s_timer_pad.Mira(held, s_timer_keys, elapsed);
	for (const auto& [button, bit] : all)
		if (s_timer_pad.quita & bit)
			s_blocked_pad_buttons |= button;
	if (order == ForjaCrono::Orden::Nada)
		return;
	const s64 now = PS4GameMenu::TimerClock();
	if (order == ForjaCrono::Orden::Marca && s_timer.EnFase() != ForjaCrono::Fase::Corre)
		s_timer_look = 0;
	TimerWarnings(); // what happened in the last second counts in a run that ends now
	s_timer_dirty |= s_timer.Haz(order, now);
	TimerWarnings(); // and what there is already, in one that starts
	TimerShow();
	const ForjaCrono::Vista v = s_timer.Mira(now);
	ProbeLog("Timer (723): order %u, phase %u, %s real, %s of the PS2, split %u, warnings %x, attempt %u%s\n", static_cast<unsigned>(order),
		static_cast<unsigned>(v.fase), ForjaCrono::Texto(v.ahora.real, true).c_str(), ForjaCrono::Texto(v.ahora.juego, true).c_str(), v.tramo, v.avisos,
		v.intentos, v.record ? ", the best run" : "");
	if (v.fase != ForjaCrono::Fase::Corre || order == ForjaCrono::Orden::Deshace) // nothing else is written to the disk in the middle of a run
		TimerSave();
}

// This console's controller, and the panel: a hundred times a second with the game running or paused, and from OnlineWaiting while it stands.
static void HostPadAndMenu(double elapsed, const VMState vm_state)
{
	OrbisPadData buttons{};
	const bool pad_read = s_pad >= 0 && scePadReadState(s_pad, &buttons) == 0 && buttons.connected;
	if (!pad_read)
		buttons = {};
	// 2026-12-22: the automatic test's own buttons (only its step's options, with the lab's folder); not for Forja's menu.
	const bool autotest_pad = s_autotest_pad_on && s_autotest_phase == AUTOTEST_MEASURING;
	const u32 lab_menu = MenuLabButtons(s_autotest_phase == AUTOTEST_MEASURING); // 570 in the app: only the lab's
	const u32 raw = buttons.buttons | lab_menu;
	const u32 pressed = raw & ~s_previous_host_buttons;
	s_previous_host_buttons = raw;
	s_blocked_pad_buttons &= raw;
	constexpr u32 menu_chord = ORBIS_PAD_BUTTON_L3 | ORBIS_PAD_BUTTON_R3;
	// Compilation 53: the touchpad's right half (x from 960 of its 1920) as the menu's button.
	bool touch_edge = false;
	if (s_menu_button != 0 && (pressed & ORBIS_PAD_BUTTON_TOUCH_PAD) != 0)
	{
		s_menu_touch_held = buttons.touch.fingers > 0 && buttons.touch.touch[0].x >= 960;
		touch_edge = s_menu_touch_held;
	}
	else if ((raw & ORBIS_PAD_BUTTON_TOUCH_PAD) == 0)
		s_menu_touch_held = false;
	const bool chord_edge = ((s_menu_button != 1 || lab_menu) && (raw & menu_chord) == menu_chord && !s_menu_chord_latched) || touch_edge;
	const bool analog_left = pad_read && buttons.leftStick.x < 72;
	const bool analog_right = pad_read && buttons.leftStick.x > 184;
	const bool analog_up = pad_read && buttons.leftStick.y < 72;
	const bool analog_down = pad_read && buttons.leftStick.y > 184;
	if ((raw & menu_chord) == 0)
		s_menu_chord_latched = false;
	else if (chord_edge)
		s_menu_chord_latched = true;

	TimerPad(raw, elapsed, (pad_read || (s_lab_channel && s_autotest_phase == AUTOTEST_MEASURING)) && !chord_edge && !s_game_menu_open && vm_state == VMState::Running); // 723 in the app
	s_timer_games.store(raw & ~s_blocked_pad_buttons, std::memory_order_relaxed);

	// (AI-assisted) Keep raw edges separate from guest buttons. Release all guest
	// controls on pause; consume held menu buttons until released on resume.
	const bool menu_was_open = s_game_menu_open;
	if (chord_edge && !s_game_menu_open && vm_state == VMState::Running && s_online && s_online_playing && !s_online_ended &&
		(s_online_still || !s_panel_pauses))
	{
		// 655 in the app: over the game, that goes on. Nothing of the below: no pause, and nothing read from the disk nor asked to the GS, because
		// every console would stand for it. The rows that would change the game aren't there (PS4GameMenu::RowStaysInMatch).
		s_game_menu_open = s_panel_live = true;
		s_leave_asked = false;
		s_game_menu_selection = 0;
		s_state_action = PS4GameMenu::STATE_NONE;
		s_game_menu_direction = 0;
		s_game_menu_next_repeat = elapsed;
	}
	else if (chord_edge && !s_game_menu_open && vm_state == VMState::Running)
	{
		s_game_menu_open = true;
		if (s_online)
			ForjaEnLinea::EnMenu(true); // 569 in the app: the others wait, and they are told
		s_game_menu_selection = 0;
		PublishOpenRoomsText(true, elapsed); // 646 in the app
		s_state_action = PS4GameMenu::STATE_NONE;
		RefreshStateSlot();
		ReloadPatchMenu(); // Forja SX2 (compilation 42): the Parches tab
		ReloadCheats(); // compilation 58
		// Compilation 44: the Extras tab's other rows and Partida's discs.
		ReloadVu1Filter();
		ReloadGsFilter(); // compilation 51
		ReloadTexturePack(false); // 625 in the app
		s_recommended_applied = false; // compilation 61
		PublishRecommendedText();
		ReloadDiscList();
		ForjaFramePushEnd("the menu"); // compilation 132: before the game's rate is read
		ForjaCodeAheadStore(false); // compilation 132: the game is paused, a good moment for the disk
		ForjaSkipRemember(); // compilation 139
		ForjaSkipTraceDump(); // compilation 139
		// The game's own rate, not the one a movie (video mode) or the automatic speed lowered it to.
		s_game_ee_rate = s_cpu_auto_steps > 0 ? s_cpu_auto_base : s_video_active ? s_video_saved_rate : EmuConfig.Speedhacks.EECycleRate;
		s_game_menu_direction = 0;
		s_game_menu_next_repeat = elapsed;
	}
	bool typed = false;
	u64 direct = 0; // 642 in the app
	if (autotest_pad && !s_game_menu_open && vm_state != VMState::Paused)
		buttons = s_autotest_pads[0];
	else if (!s_game_menu_open && vm_state == VMState::Running && TypeCheat(buttons, pad_read))
		typed = true; // 556 in the app: buttons are the cheat's; 589: and the PS2's, not to be changed as the player's
	else if (!pad_read || s_game_menu_open || vm_state == VMState::Paused)
	{
		buttons = {};
		buttons.leftStick.x = buttons.leftStick.y = 128;
		buttons.rightStick.x = buttons.rightStick.y = 128;
	}
	else
	{
		const u32 not_the_games = s_blocked_pad_buttons | (s_menu_touch_held ? static_cast<u32>(ORBIS_PAD_BUTTON_TOUCH_PAD) : 0u);
		buttons.buttons &= ~not_the_games;
		direct = 1ull << 32 | not_the_games;
	}
	s_pad_direct.store(direct, std::memory_order_release);
	ForjaPantalla::pedida.store(s_screen_wanted && !g_orbis_fg_wanted, std::memory_order_relaxed); // 643 in the app
	GiveControllers(elapsed, buttons, autotest_pad, !s_game_menu_open && vm_state != VMState::Paused, typed);
	if (!menu_was_open && s_panel_live)
	{
		PublishGameMenu();
		ProbeLog("Emulator menu: opened over the match, that goes on%s\n", s_online_still ? " (it was waiting for a player)" : "");
		return;
	}
	if (!menu_was_open && s_game_menu_open)
	{
		// (AI-assisted) Verbose bracket to isolate which pause step hangs. Needs proper testing.
		const auto pause_t0 = Common::Timer::GetCurrentValue();
		ProbeLog("pause chord: raw=%08x pressed=%08x vm_state=%d EE_PC=%08x IOP_PC=%08x vsyncq=%d\n",
			raw, pressed, static_cast<int>(vm_state), cpuRegs.pc, psxRegs.pc, MTGS::GetCurrentVsyncQueueSize());
		ProbeLog("pause step: SetPaused(true) begin\n");
		const auto setpause_t0 = Common::Timer::GetCurrentValue();
		if (s_verbose_diag)
		{
			// Diagnostic: try timed VU+GS drain, log on timeout instead of infinite hang.
			const bool vu_ok = true; // VMManager::SetPaused does vu1Thread.WaitVU internally; we bracket around full SetPaused
			if (!MTGS::TimedWaitGS(0, false, false, false))
			{
				// Probe: GS not idle before pause - this is informational, real drain is inside SetPaused
			}
			VMManager::SetPaused(true);
			(void)vu_ok;
		}
		else
		{
			VMManager::SetPaused(true);
		}
		ForjaIop::Juntar(ForjaIop::kOtros); // 536 in the app: a game saved just before the menu, and the app closed from it, lost that save
		FileMcd_FlushNow("menu");
		ProbeLog("pause step: SetPaused done dur_ms=%.2f state=%d\n",
			Common::Timer::ConvertValueToMilliseconds(Common::Timer::GetCurrentValue() - setpause_t0),
			static_cast<int>(VMManager::GetState()));
		ProbeLog("pause step: FlushPipelineCache queue begin vsyncq=%d\n", MTGS::GetCurrentVsyncQueueSize());
		MTGS::RunOnGSThread([]() {
			ProbeLog("GS: FlushPipelineCache begin\n");
			if (g_vulkan_shader_cache)
				g_vulkan_shader_cache->FlushPipelineCache();
			ProbeLog("GS: FlushPipelineCache end\n");
		});
		ProbeLog("pause step: ReadGameResolution begin\n");
		const auto readres_t0 = Common::Timer::GetCurrentValue();
		ReadGameResolution();
		ProbeLog("pause step: ReadGameResolution done dur_ms=%.2f vsyncq=%d\n",
			Common::Timer::ConvertValueToMilliseconds(Common::Timer::GetCurrentValue() - readres_t0),
			MTGS::GetCurrentVsyncQueueSize());
		ProbeLog("pause step: PublishGameMenu begin\n");
		PublishGameMenu();
		ProbeLog("Emulator menu: opened with L3+R3 total_ms=%.2f verbose=%d\n",
			Common::Timer::ConvertValueToMilliseconds(Common::Timer::GetCurrentValue() - pause_t0), s_verbose_diag ? 1 : 0);
		return;
	}
	if (RoomHereWork(elapsed, raw, pressed, analog_up, analog_down, chord_edge) || !s_game_menu_open) // 656 in the app
		return;
	if (s_panel_live && s_online_ended && !s_online_still && vm_state == VMState::Running)
	{
		s_panel_live = false; // the room ended with the panel open: from here on nobody else waits, and it pauses as always
		VMManager::SetPaused(true);
		PublishGameMenu();
		return;
	}

	// Compilation 61: the recommended settings X asked for, used as soon as their download ends (or after 20 s, offline or a
	// slow line: then with the copy already on the console). Here, with the VM paused, as Restablecer.
	if (s_recommended_wait_since > 0.0 && (!ForjaPatches::Busy() || elapsed - s_recommended_wait_since > 20.0))
	{
		ProbeLog("Recommended settings: download %s after %.1f s\n", ForjaPatches::Busy() ? "still running" : "done",
			elapsed - s_recommended_wait_since);
		s_recommended_wait_since = 0.0;
		s_recommended_applied = ApplyRecommendedProfile();
		ReloadPatchMenu();
		ReloadCheats();
		ReloadVu1Filter();
		ReloadGsFilter();
		PublishTexturesText();
		PublishRecommendedText();
		PublishGameMenu();
	}
	// Compilation 77: the report's row follows its sending (ForjaReport.cpp's thread); compilation 86: every second of it.
	{
		static int s_report_shown_seconds = -1;
		const ForjaReport::Status status = ForjaReport::GetStatus();
		const int seconds = status == ForjaReport::Status::Sending ? ForjaReport::SendingSeconds() : -1;
		if (status != s_report_shown || seconds != s_report_shown_seconds)
		{
			s_report_shown = status;
			s_report_shown_seconds = seconds;
			PublishGameMenu();
		}
	}

	// 682 in the app: the rows of the voice follow who talks and who left.
	if (ForjaVoz::Ver() != s_voice_shown)
	{
		PublishVoiceText();
		if (PS4GameMenu::RowHidden(s_game_menu_selection))
			s_game_menu_selection = PS4GameMenu::FirstShownRow(PS4GameMenu::TabOfRow(s_game_menu_selection));
		PublishGameMenu();
	}

	// Compilation 86: the PS4's keyboard open over the menu: the menu reads no buttons until it closes.
	{
		std::string written;
		bool done = false;
		if (ForjaKeyboard::Busy(written, done))
		{
			if (done)
			{
				if (s_keyboard_target == 0)
					s_report_comment = written.substr(0, 600); // 200 characters at most, up to 3 bytes each
				else if (s_keyboard_target == 4) // 557: a cheat's name, and now its code
				{
					s_own_name = written;
					s_own_code_at = ForjaTrucos::CleanName(written).empty() ? 0.0 : elapsed + 0.5;
				}
				else if (s_keyboard_target == 5)
				{
					s_own_code = written;
					SaveOwnCheat();
				}
				else
					SaveNetText(s_keyboard_target, written); // compilation 144
				s_keyboard_target = 0;
				PublishGameMenu();
			}
			return;
		}
		if (s_own_code_at > 0.0) // 557: the keyboard again, for the cheat's code
		{
			if (elapsed < s_own_code_at)
				return;
			s_own_code_at = 0.0;
			OrbisUserServiceUserId user = s_pad1_user;
			if (user == ORBIS_USER_SERVICE_USER_ID_INVALID)
				sceUserServiceGetInitialUser(&user);
			s_keyboard_target = 5;
			if (!ForjaKeyboard::Open(user, ForjaLang::T("Código: botones o memoria"), s_own_code))
			{
				s_keyboard_target = 0;
				ProbeLog("Keyboard: could not open it\n");
			}
			return;
		}
	}
	// 557 in the app: the game's cheats arrived, or not.
	{
		static ForjaPatches::CheatsStatus s_shown = ForjaPatches::CheatsStatus::None;
		ForjaPatches::CheatsFound found;
		const ForjaPatches::CheatsStatus status = ForjaPatches::GetCheatsStatus(found);
		if (status != s_shown)
		{
			s_shown = status;
			if (status == ForjaPatches::CheatsStatus::Done && !ForjaParejo::On()) // 655: a match has none, and it doesn't stop for the disk
			{
				VMManager::ReloadPatches(true, true, false, true);
				ReloadCheats();
			}
			PublishCheatText();
			PublishGameMenu();
		}
	}

	// 570 in the app: its achievements arrived, or one was won, with the menu open.
	{
		static unsigned s_shown = 0;
		if (const unsigned changes = ForjaLogros::g_cambios.load(std::memory_order_relaxed); changes != s_shown)
		{
			s_shown = changes;
			PublishGameMenu();
		}
	}
	if (s_achievement_list_open)
	{
		if ((pressed & (ORBIS_PAD_BUTTON_CIRCLE | ORBIS_PAD_BUTTON_CROSS)) != 0 || chord_edge)
		{
			ShowAchievementList(false);
			PublishGameMenu();
			return;
		}
		const u32 way = (raw & ORBIS_PAD_BUTTON_UP) || analog_up ? ORBIS_PAD_BUTTON_UP : (raw & ORBIS_PAD_BUTTON_DOWN) || analog_down ? ORBIS_PAD_BUTTON_DOWN :
						(raw & ORBIS_PAD_BUTTON_L1) ? ORBIS_PAD_BUTTON_L1 : (raw & ORBIS_PAD_BUTTON_R1) ? ORBIS_PAD_BUTTON_R1 : 0;
		if (way && !s_achievement_list.empty() && (way != s_game_menu_direction || elapsed >= s_game_menu_next_repeat))
		{
			s_game_menu_next_repeat = elapsed + (way == s_game_menu_direction ? 0.10 : 0.35);
			const size_t last = s_achievement_list.size() - 1;
			s_achievement_focus = way == ORBIS_PAD_BUTTON_UP ? (s_achievement_focus ? s_achievement_focus - 1 : last) :
								  way == ORBIS_PAD_BUTTON_DOWN ? (s_achievement_focus < last ? s_achievement_focus + 1 : 0) :
								  way == ORBIS_PAD_BUTTON_L1 ? (s_achievement_focus > 8 ? s_achievement_focus - 8 : 0) :
															   std::min(s_achievement_focus + 8, last);
			ShowAchievementList(true);
		}
		s_game_menu_direction = way;
		// Drawn again a few times a second: the badges come one by one.
		static double s_drawn = 0.0;
		if (elapsed - s_drawn > 0.2 || elapsed < s_drawn || way)
		{
			s_drawn = elapsed;
			PublishGameMenu();
		}
		return;
	}

	if (s_button_list_open) // 579 in the app
	{
		if ((pressed & (ORBIS_PAD_BUTTON_CIRCLE | ORBIS_PAD_BUTTON_CROSS)) != 0 || chord_edge)
		{
			ShowButtonList(false);
			PublishGameMenu();
			return;
		}
		const u32 way = (raw & ORBIS_PAD_BUTTON_UP) || analog_up ? ORBIS_PAD_BUTTON_UP : (raw & ORBIS_PAD_BUTTON_DOWN) || analog_down ? ORBIS_PAD_BUTTON_DOWN :
						(raw & ORBIS_PAD_BUTTON_LEFT) || analog_left ? ORBIS_PAD_BUTTON_LEFT : (raw & ORBIS_PAD_BUTTON_RIGHT) || analog_right ? ORBIS_PAD_BUTTON_RIGHT : 0;
		const bool all_back = (pressed & ORBIS_PAD_BUTTON_SQUARE) != 0 && !ForjaBotones::EsNormal(s_buttons);
		if (all_back || (way && (way != s_game_menu_direction || elapsed >= s_game_menu_next_repeat)))
		{
			s_game_menu_next_repeat = elapsed + (way == s_game_menu_direction ? 0.12 : 0.35);
			constexpr unsigned count = ForjaBotones::Cuantos;
			if (all_back)
				s_buttons_base = s_buttons = ForjaBotones::Normal();
			else if (way == ORBIS_PAD_BUTTON_UP || way == ORBIS_PAD_BUTTON_DOWN)
			{
				s_button_focus = (s_button_focus + (way == ORBIS_PAD_BUTTON_UP ? count - 1 : 1)) % count;
				s_buttons_base = s_buttons; // 589: another row, one swap from here
			}
			else
				ForjaBotones::Cambiar(s_buttons, s_buttons_base, s_button_focus, way == ORBIS_PAD_BUTTON_LEFT ? -1 : 1);
			if (all_back || way == ORBIS_PAD_BUTTON_LEFT || way == ORBIS_PAD_BUTTON_RIGHT)
				SaveButtons();
			ShowButtonList(true);
			PublishGameMenu();
		}
		s_game_menu_direction = way;
		return;
	}

	const bool cancel = (pressed & ORBIS_PAD_BUTTON_CIRCLE) != 0 || chord_edge;
	const bool confirm = (pressed & ORBIS_PAD_BUTTON_CROSS) != 0;
	const unsigned row = s_game_menu_selection;
	const bool to_rooms = !cancel && confirm && row == PS4GameMenu::ROW_OPEN_ROOMS && s_open_rooms_sure; // 646 in the app
	if (cancel || to_rooms || (confirm && (row == PS4GameMenu::ROW_RESUME || row == PS4GameMenu::ROW_LIBRARY || row == PS4GameMenu::ROW_EXIT)))
	{
		if (s_panel_live) // 655 in the app
		{
			ClosePanelLive(raw);
			if (cancel || row == PS4GameMenu::ROW_RESUME)
				return;
			ForjaEnLinea::Salir(); // now: the others don't wait for this console to close the game
			s_stop_asked.store(row == PS4GameMenu::ROW_LIBRARY ? 1 : 2, std::memory_order_relaxed);
			return;
		}
		s_game_menu_open = false;
		if (s_online)
			ForjaEnLinea::EnMenu(false);
		s_blocked_pad_buttons |= raw;
		PS4GameMenu::SetInGameMenu({});
		if (to_rooms && !s_open_room.id.empty() && ForjaIrASala({}, s_open_room.id)) // 658 in the app: straight into it
		{
			ProbeLog("VM stop request: into an open room\n");
			AutotestCancelByPlayer(elapsed);
			return;
		}
		if (to_rooms)
			if (std::FILE* const marker = std::fopen(ForjaSala::kVolver, "w"))
				std::fclose(marker);
		if (to_rooms || (!cancel && row == PS4GameMenu::ROW_LIBRARY))
		{
			AutotestCancelByPlayer(elapsed); // 2026-12-22
			s_return_to_main_menu.store(true, std::memory_order_release);
			ProbeLog("VM stop request: return to main menu\n");
			VMManager::SetState(VMState::Stopping);
		}
		else if (!cancel && row == PS4GameMenu::ROW_EXIT)
		{
			AutotestCancelByPlayer(elapsed); // 2026-12-22
			ProbeLog("VM stop request: exit application\n");
			VMManager::SetState(VMState::Stopping);
		}
		else
		{
			ProbeLog("Emulator menu: resume\n");
			ForjaFrameGenReadyBeforeResume(); // compilation 137: frame generation's resources with the menu still open
			// Forja SX2: the GS's hitch detector (GSRendererPS4.cpp) does not count the time the menu was open as a hitch.
			g_forja_resumes.fetch_add(1, std::memory_order_relaxed);
			VMManager::SetPaused(false);
		}
	}
	else
	{
		// X changes the switch-like rows one step, saves, loads or restarts on the save state rows, and resets the game's
		// profile on its row.
		if (confirm && (row == PS4GameMenu::ROW_OVERLAY || row == PS4GameMenu::ROW_VIDEO_MODE || row == PS4GameMenu::ROW_FRAME_GEN || row == PS4GameMenu::ROW_FG_PASS ||
						   row == PS4GameMenu::ROW_SHARPNESS || row == PS4GameMenu::ROW_DEINTERLACE || row == PS4GameMenu::ROW_TEXTURE_FILTER ||
						   row == PS4GameMenu::ROW_CORES || row == PS4GameMenu::ROW_CPU_AUTO || row == PS4GameMenu::ROW_CYCLE_SKIP || row == PS4GameMenu::ROW_SPEED_LIMIT || row == PS4GameMenu::ROW_RESET_PROFILE ||
						   row == PS4GameMenu::ROW_GS_SKIP || row == PS4GameMenu::ROW_SAFE_MODE || row == PS4GameMenu::ROW_CROWD ||
						   row == PS4GameMenu::ROW_SAVE_STATE || row == PS4GameMenu::ROW_LOAD_STATE || row == PS4GameMenu::ROW_RESTART ||
						   row == PS4GameMenu::ROW_CHEATS || row == PS4GameMenu::ROW_CHEAT_FETCH || row == PS4GameMenu::ROW_CHEAT_WRITE ||
						   row == PS4GameMenu::ROW_PATCH || row == PS4GameMenu::ROW_VU1_FILTER || row == PS4GameMenu::ROW_GS_FILTER ||
						   row == PS4GameMenu::ROW_TEXTURES || row == PS4GameMenu::ROW_DRAW_THREAD || row == PS4GameMenu::ROW_SW_JIT ||
						   row == PS4GameMenu::ROW_FPU_EXACT || row == PS4GameMenu::ROW_IOP_FAST || row == PS4GameMenu::ROW_IOP_SLEEP ||
						   row == PS4GameMenu::ROW_CPU_AUTO_UP || row == PS4GameMenu::ROW_FAST_CODE_CHECK || row == PS4GameMenu::ROW_VU1_FAST || row == PS4GameMenu::ROW_EFFECTS_AHEAD || row == PS4GameMenu::ROW_SKIP_REPEATS || row == PS4GameMenu::ROW_CPU_SEAMLESS || row == PS4GameMenu::ROW_DISC_NO_WAIT ||
						   row == PS4GameMenu::ROW_CODE_AHEAD || row == PS4GameMenu::ROW_VU_JUMPS || row == PS4GameMenu::ROW_FRAME_PUSH ||
						   row == PS4GameMenu::ROW_FG_MARGIN || row == PS4GameMenu::ROW_LIGHT_GFX || row == PS4GameMenu::ROW_GS_REPEAT ||
						   row == PS4GameMenu::ROW_FREE_FRAME || row == PS4GameMenu::ROW_PLAYERS || row == PS4GameMenu::ROW_ACHIEVEMENTS || row == PS4GameMenu::ROW_BUTTONS ||
						   row == PS4GameMenu::ROW_STICK_DPAD || row == PS4GameMenu::ROW_VIBRATION || row == PS4GameMenu::ROW_BIG_MEMORY || row == PS4GameMenu::ROW_SCREEN_FILTER ||
						   (row >= PS4GameMenu::ROW_TIMER && row <= PS4GameMenu::ROW_TIMER_BEST) || // 723 in the app
						   row == PS4GameMenu::ROW_RECOMMENDED || row == PS4GameMenu::ROW_CHANGE_DISC || row == PS4GameMenu::ROW_REPORT ||
						   row == PS4GameMenu::ROW_REPORT_ISSUE || row == PS4GameMenu::ROW_REPORT_COMMENT || row == PS4GameMenu::ROW_REPORT_WHERE ||
						   row == PS4GameMenu::ROW_NET_DNS || row == PS4GameMenu::ROW_NET_HOST || row == PS4GameMenu::ROW_NET_KEY ||
						   row == PS4GameMenu::ROW_ROOM || row == PS4GameMenu::ROW_LEAVE_ROOM || row == PS4GameMenu::ROW_GO_ON_WITHOUT ||
						   row == PS4GameMenu::ROW_COME_BACK || row == PS4GameMenu::ROW_OPEN_ROOMS ||
						   (row >= PS4GameMenu::ROW_VOICE_MIC && row <= PS4GameMenu::ROW_VOICE_P4))) // 682 in the app
		{
			if (ParejoKeeps(row)) // 568 in the app; 569: a state too, it lacks what the GPU drew
			{
				ProbeLog("Parejo: the menu's row %u stays as it is\n", row);
				if (s_online)
					TellParejoKeeps();
			}
			else if (SpeedrunKeeps(row)) // 723 in the app: says why
				ChangeGameMenuRow(row, 1);
			else if (row == PS4GameMenu::ROW_LEAVE_ROOM && !s_leave_asked) // 655 in the app
				s_leave_asked = true;
			else if (row == PS4GameMenu::ROW_LEAVE_ROOM || row == PS4GameMenu::ROW_GO_ON_WITHOUT)
			{
				if (row == PS4GameMenu::ROW_GO_ON_WITHOUT)
					s_go_on_without = s_online_still;
				else
				{
					ForjaEnLinea::Salir(); // OnlineFrame says it, in the next frame
					ForjaAbiertas::Retirar();
				}
				if (s_panel_live)
					ClosePanelLive(raw);
				else
					ResumeFromGameMenu(raw);
				return;
			}
			else if (row == PS4GameMenu::ROW_COME_BACK) // 675 in the app: the game goes on alone until the room answers
			{
				if (!s_online_back)
				{
					ForjaVolver::Recuerdo match;
					const std::string why = ForjaVolver::Billete(match) ? ForjaVolver::Vuelve(match, s_pad1_user, true) : std::string(ForjaLang::T("Esa partida ya terminó"));
					s_online_back = why.empty();
					if (!why.empty())
						ForjaNotify(why, "the room of before can't be called");
				}
				ResumeFromGameMenu(raw);
				return;
			}
			else if (row == PS4GameMenu::ROW_ROOM) // 656 in the app
				PS4GameMenu::RoomHereOpen(s_selected_game, s_room_serial, s_room_crc, s_room_name);
			else if (row == PS4GameMenu::ROW_ACHIEVEMENTS) // 570 in the app
			{
				const ForjaLogros::Estado state = PublishAchievementsText();
				if (state == ForjaLogros::Estado::Apagado)
					ToggleAchievements();
				else if (state == ForjaLogros::Estado::Listo)
				{
					s_achievement_list = Achievements::ForjaList();
					s_achievement_focus = 0;
					ShowAchievementList(!s_achievement_list.empty());
				}
			}
			else if (row == PS4GameMenu::ROW_BUTTONS) // 579 in the app
				ShowButtonList(true);
			else if (row == PS4GameMenu::ROW_OPEN_ROOMS) // 646 in the app
			{
				s_open_rooms_sure = true;
				PublishOpenRoomsText(false, elapsed);
			}
			else if (row == PS4GameMenu::ROW_SAVE_STATE)
				SaveGameState();
			else if (row == PS4GameMenu::ROW_NET_DNS || row == PS4GameMenu::ROW_NET_HOST || row == PS4GameMenu::ROW_NET_KEY) // compilation 144
			{
				OrbisUserServiceUserId user = s_pad1_user;
				if (user == ORBIS_USER_SERVICE_USER_ID_INVALID)
					sceUserServiceGetInitialUser(&user);
				s_keyboard_target = row == PS4GameMenu::ROW_NET_DNS ? 1 : row == PS4GameMenu::ROW_NET_HOST ? 2 : 3;
				const char* title = s_keyboard_target == 1 ? ForjaLang::T("DNS del servidor del juego") :
				                    s_keyboard_target == 2 ? ForjaLang::T("IP o dominio del anfitrión de la sala") :
				                                             ForjaLang::T("Clave de la sala");
				const std::string current = s_keyboard_target == 2 ? EmuConfig.DEV9.LanHost : s_keyboard_target == 3 ? EmuConfig.DEV9.LanKey : "";
				if (!ForjaKeyboard::Open(user, title, current))
				{
					s_keyboard_target = 0;
					ProbeLog("Keyboard: could not open it\n");
				}
			}
			else if (row == PS4GameMenu::ROW_CHEAT_FETCH) // 557 in the app
				FetchCheats();
			else if (row == PS4GameMenu::ROW_CHEAT_WRITE)
			{
				OrbisUserServiceUserId user = s_pad1_user;
				if (user == ORBIS_USER_SERVICE_USER_ID_INVALID)
					sceUserServiceGetInitialUser(&user);
				s_keyboard_target = 4;
				if (!ForjaKeyboard::Open(user, ForjaLang::T("Nombre del truco"), s_own_name))
				{
					s_keyboard_target = 0;
					ProbeLog("Keyboard: could not open it\n");
				}
			}
			else if (row == PS4GameMenu::ROW_REPORT_COMMENT) // compilation 86: the PS4's keyboard
			{
				OrbisUserServiceUserId user = s_pad1_user;
				if (user == ORBIS_USER_SERVICE_USER_ID_INVALID)
					sceUserServiceGetInitialUser(&user);
				s_keyboard_target = 0; // 557: one of the other rows' keyboards may have been closed without writing
				if (!ForjaKeyboard::Open(user, ForjaLang::T("Comentario para el reporte"), s_report_comment))
					ProbeLog("Keyboard: could not open it\n");
			}
			// Compilation 77; 82: from "Qué falló" too. Joseph chose what went wrong in Guitar Hero (2026-10-24) and pressed X there,
			// on the row below the one that sent, and nothing went. Compilation 98: from "Dónde se ve", the last one, too (the same, 2026-10-30).
			else if (row == PS4GameMenu::ROW_REPORT || row == PS4GameMenu::ROW_REPORT_ISSUE || row == PS4GameMenu::ROW_REPORT_WHERE)
				SendReport(elapsed);
			else if (row == PS4GameMenu::ROW_LOAD_STATE)
			{
				if (LoadGameState())
				{
					ResumeFromGameMenu(raw);
					return;
				}
			}
			else if (row == PS4GameMenu::ROW_RESTART)
			{
				RestartGame();
				ResumeFromGameMenu(raw);
				return;
			}
			else if (row == PS4GameMenu::ROW_RESET_PROFILE)
			{
				if (s_profile.has_player && TimerGivesWay()) // 723: the timer's rows are in that file too
				{
					ResetGameProfile();
					s_recommended_applied = false;
					PublishRecommendedText(); // 730: Cuadrado brings them back
				}
			}
			else if (row == PS4GameMenu::ROW_PATCH)
				TogglePatch();
			else if (row == PS4GameMenu::ROW_CHEATS) // compilation 58
			{
				if (StartTypingCheat()) // 556 in the app
				{
					ResumeFromGameMenu(raw);
					return;
				}
				ToggleCheat();
			}
			else if (row == PS4GameMenu::ROW_VU1_FILTER)
				ToggleVu1Program();
			else if (row == PS4GameMenu::ROW_GS_FILTER)
				ToggleGsGroup();
			else if (row == PS4GameMenu::ROW_RECOMMENDED)
			{
				if (s_recommended_wait_since <= 0.0) // compilation 61: used once the download ends (above)
				{
					s_recommended_applied = false;
					PublishRecommendedText(true);
					ForjaPatches::FetchCommunity(VMManager::GetDiscSerial(), VMManager::GetDiscCRC(), true);
					s_recommended_wait_since = std::max(elapsed, 0.001);
				}
			}
			else if (row == PS4GameMenu::ROW_CHANGE_DISC)
				ChangeToSelectedDisc();
			else
				ChangeGameMenuRow(row, 1);
			PublishGameMenu();
			s_game_menu_direction = 0;
			return;
		}
		if ((pressed & ORBIS_PAD_BUTTON_SQUARE) != 0 && row == PS4GameMenu::ROW_RECOMMENDED && !ParejoKeeps(row) && !SpeedrunKeeps(row) &&
			s_recommended_wait_since <= 0.0)
		{
			if (PlayerCopyBack()) // 730 in the app
			{
				s_recommended_applied = false;
				ReloadPatchMenu();
				ReloadCheats();
				ReloadVu1Filter();
				ReloadGsFilter();
				PublishTexturesText();
				PublishRecommendedText();
				ForjaNotify(ForjaLang::T("Vuelven los ajustes que tenías antes"));
			}
			PublishGameMenu();
			s_game_menu_direction = 0;
			return;
		}
		// Forja SX2 (compilation 52): Cuadrado on a filter's row brings everything it left out back. Compilation 86: on the
		// comment's, it clears it.
		if ((pressed & ORBIS_PAD_BUTTON_SQUARE) != 0 && !ParejoKeeps(row) && !SpeedrunKeeps(row) &&
			(row == PS4GameMenu::ROW_GS_FILTER || row == PS4GameMenu::ROW_VU1_FILTER || row == PS4GameMenu::ROW_REPORT_COMMENT ||
				row == PS4GameMenu::ROW_REPORT_WHERE || row == PS4GameMenu::ROW_NET_DNS || row == PS4GameMenu::ROW_NET_HOST ||
				row == PS4GameMenu::ROW_NET_KEY || row == PS4GameMenu::ROW_CHEATS))
		{
			if (row == PS4GameMenu::ROW_GS_FILTER)
				BringBackGsGroups();
			else if (row == PS4GameMenu::ROW_CHEATS) // 557 in the app
				DeleteOwnCheat();
			else if (row == PS4GameMenu::ROW_NET_DNS || row == PS4GameMenu::ROW_NET_HOST || row == PS4GameMenu::ROW_NET_KEY) // compilation 144
				SaveNetText(row == PS4GameMenu::ROW_NET_DNS ? 1 : row == PS4GameMenu::ROW_NET_HOST ? 2 : 3, std::string());
			else if (row == PS4GameMenu::ROW_REPORT_COMMENT)
			{
				s_report_comment.clear();
				s_report_phrase = -1; // compilation 87
			}
			else if (row == PS4GameMenu::ROW_REPORT_WHERE)
				s_report_where = -1; // compilation 88
			else
				BringBackVu1Programs();
			PublishGameMenu();
			s_game_menu_direction = 0;
			return;
		}
		// Forja SX2 (compilation 35): L1 and R1 move between the menu's tabs, onto the first row of the next one.
		const bool tab_left = (pressed & ORBIS_PAD_BUTTON_L1) != 0, tab_right = (pressed & ORBIS_PAD_BUTTON_R1) != 0;
		if (tab_left != tab_right)
		{
			const unsigned tab = PS4GameMenu::TabOfRow(row);
			unsigned next = tab;
			do // 405 in the app: over a hidden section ("No tocar")
				next = (next + (tab_left ? PS4GameMenu::TAB_COUNT - 1 : 1)) % PS4GameMenu::TAB_COUNT;
			while (next != tab && PS4GameMenu::TabHidden(next));
			s_game_menu_selection = PS4GameMenu::FirstShownRow(next);
			PublishGameMenu();
			s_game_menu_direction = 0;
			return;
		}
		u32 navigation = 0;
		if (raw & ORBIS_PAD_BUTTON_UP || analog_up)
			navigation = ORBIS_PAD_BUTTON_UP;
		else if (raw & ORBIS_PAD_BUTTON_DOWN || analog_down)
			navigation = ORBIS_PAD_BUTTON_DOWN;
		else if (raw & ORBIS_PAD_BUTTON_LEFT || analog_left)
			navigation = ORBIS_PAD_BUTTON_LEFT;
		else if (raw & ORBIS_PAD_BUTTON_RIGHT || analog_right)
			navigation = ORBIS_PAD_BUTTON_RIGHT;
		if (navigation && (navigation != s_game_menu_direction || elapsed >= s_game_menu_next_repeat))
		{
			s_game_menu_next_repeat = elapsed + (navigation == s_game_menu_direction ? 0.12 : 0.35);
			// Compilation 124: Up and Down go along the whole list (one list since this compilation, GameMenu.cpp), wrapping around it;
			// L1/R1 still jump between its sections.
			const unsigned first = 0, count = PS4GameMenu::TAB_FIRST_ROW[PS4GameMenu::TAB_COUNT];
			if (navigation == ORBIS_PAD_BUTTON_UP || navigation == ORBIS_PAD_BUTTON_DOWN)
			{
				// Compilation 131: over the hidden rows (PS4GameMenu::RowHidden).
				const unsigned move = navigation == ORBIS_PAD_BUTTON_UP ? count - 1 : 1;
				unsigned next = first + (row - first + move) % count;
				for (unsigned tries = 0; tries < count && PS4GameMenu::RowHidden(next); tries++)
					next = first + (next - first + move) % count;
				s_game_menu_selection = next;
			}
			// Compilation 79: and the report's word, the one row of Sistema with values (in the 77 Left/Right did nothing there, so
			// every report said "Perfecto").
			else if (row == PS4GameMenu::ROW_ACHIEVEMENTS) // held, once: each change opens or closes the session
			{
				if (navigation != s_game_menu_direction)
					ChangeGameMenuRow(row, 1);
			}
			else if (row == PS4GameMenu::ROW_CHANGE_DISC || row == PS4GameMenu::ROW_PLAYERS || row == PS4GameMenu::ROW_REPORT ||
					 row == PS4GameMenu::ROW_REPORT_ISSUE || row == PS4GameMenu::ROW_REPORT_COMMENT ||
					 row == PS4GameMenu::ROW_REPORT_WHERE || row == PS4GameMenu::ROW_STICK_DPAD ||
					 row == PS4GameMenu::ROW_VIBRATION || row == PS4GameMenu::ROW_TIMER || row == PS4GameMenu::ROW_TIMER_BUTTONS || row == PS4GameMenu::ROW_TIMER_PLACE) // 44; 80: what went wrong; 87; 88; 627; 695; 723
				ChangeGameMenuRow(row, navigation == ORBIS_PAD_BUTTON_LEFT ? -1 : 1);
			else if (row == PS4GameMenu::ROW_SAVE_STATE || row == PS4GameMenu::ROW_LOAD_STATE)
			{
				s_state_slot = (s_state_slot + (navigation == ORBIS_PAD_BUTTON_LEFT ? 4u : 1u)) % 5u;
				s_state_action = PS4GameMenu::STATE_NONE;
				RefreshStateSlot();
			}
			else if (PS4GameMenu::TabOfRow(row) == 1 || PS4GameMenu::TabOfRow(row) == 2 ||
					 PS4GameMenu::TabOfRow(row) == PS4GameMenu::TAB_PATCHES || PS4GameMenu::TabOfRow(row) == PS4GameMenu::TAB_ONLINE ||
					 PS4GameMenu::TabOfRow(row) == PS4GameMenu::TAB_LAB) // Imagen, Rendimiento, Extras, En línea and No tocar
				ChangeGameMenuRow(row, navigation == ORBIS_PAD_BUTTON_LEFT ? -1 : 1);
			PublishGameMenu();
		}
		s_game_menu_direction = navigation;
	}
}

static void PrepareEmulatorFolders(SettingsInterface& settings)
{
	// (AI-assisted) Initialize the same paths before the launcher and the VM.
	// Settings must be absolute before LoadConfig derives its debugger paths.
	EmuFolders::AppRoot = "/app0";
	EmuFolders::DataRoot = "/data/ForjaSX2";
	ForjaCenterFreshForBuild(); // compilation 132
	EmuFolders::Resources = "/app0/resources";
	EmuFolders::Settings = "/data/ForjaSX2/inis";
	EmuFolders::LoadConfig(settings);
	EmuFolders::Bios = "/data/ForjaSX2/bios";
	EmuFolders::Logs = "/data/ForjaSX2/logs";
	EmuFolders::Cache = "/data/ForjaSX2/cache/vm-boot";
	const char* paths[] = {
		EmuFolders::DataRoot.c_str(), EmuFolders::Settings.c_str(),
		EmuFolders::Bios.c_str(), "/data/ForjaSX2/roms",
		EmuFolders::MemoryCards.c_str(), EmuFolders::Savestates.c_str(),
		EmuFolders::Snapshots.c_str(), EmuFolders::Logs.c_str(),
		EmuFolders::Cheats.c_str(), EmuFolders::Patches.c_str(),
		EmuFolders::Covers.c_str(), EmuFolders::GameSettings.c_str(),
		EmuFolders::UserResources.c_str(), EmuFolders::Cache.c_str(),
		EmuFolders::Textures.c_str(), EmuFolders::InputProfiles.c_str(),
		EmuFolders::Videos.c_str(), EmuFolders::DebuggerLayouts.c_str(),
		EmuFolders::DebuggerSettings.c_str()};
	for (const char* path : paths)
	{
		Error error;
		if (FileSystem::CreateDirectoryPath(path, true, &error))
			ProbeLog("Emulator directory ready: %s\n", path);
		else
			ProbeLog("Emulator directory FAILED: %s: %s\n", path, error.GetDescription().c_str());
	}
}

// 1.11, once each (copies first, in gamesettings/antes-111; a file that can't be copied stays as it is). After the console is measured and before the
// library reads anything.
//  - ajustes-111: Shadow of the Colossus gets "PS2 CPU where it can" from its factory profiles since this version. The PS2 CPU or the CPU automatico
//    left in the player's file (100 % written by moving the row and back) would leave it out, as in the 440 for GTA.
//  - ajustes-111-res, only in a slow console (a PS4, a Slim, a Pro without Boost Mode): 3x is allowed there since the 511, and until the 1.10 a 3x or 4x
//    saved ran at 2x. That game would go to 3x by itself, slower, so what was saved goes to what it ran at; 3x chosen from now on stays. A Pro
//    that starts this version with Boost Mode is never touched, not even if it's opened without it another day.
static void ForjaApplyPerfiles111()
{
	constexpr const char* marker = "/data/ForjaSX2/ajustes-111";
	constexpr const char* marker_res = "/data/ForjaSX2/ajustes-111-res";
	const bool cpu = access(marker, F_OK) != 0;
	const bool res_pending = access(marker_res, F_OK) != 0;
	bool res = res_pending && !s_console_fast_cpu;
	if (res)
	{
		// The files change for good, so a measure slowed down by something else must not count: the best of three.
		const double first = s_console_cpu_ghz;
		double best = first;
		for (int i = 0; i < 2 && best < 1.9; i++)
		{
			MeasureConsoleCpu();
			best = std::max(best, s_console_cpu_ghz);
		}
		res = !s_console_fast_cpu && best < 1.9;
	}
	if (res_pending && !res)
	{
		if (std::FILE* f = std::fopen(marker_res, "w"))
		{
			std::fprintf(f, "1.11: PS4 Pro con el Modo Boost; la resolucion guardada no se toca\n");
			std::fclose(f);
		}
	}
	if (!cpu && !res)
		return;
	static constexpr const char* shadow[] = {"SCES-53326", "SCKA-20061", "SCKA-20106", "SCPS-15097", "SCPS-19320", "SCPS-19335", "SCUS-97472"};
	const std::string dir = "/data/ForjaSX2/gamesettings";
	const std::string backup = dir + "/antes-111";
	std::vector<std::string> names;
	if (DIR* d = opendir(dir.c_str()))
	{
		while (const dirent* e = readdir(d))
		{
			const std::string name = e->d_name;
			if (name.size() > 4 && name.compare(name.size() - 4, 4, ".ini") == 0)
				names.push_back(name);
		}
		closedir(d);
	}
	unsigned files_cpu = 0, files_res = 0;
	for (const std::string& name : names)
	{
		const std::string path = dir + "/" + name;
		INISettingsInterface ini(path);
		if (!ini.Load())
			continue;
		const bool is_shadow = std::any_of(std::begin(shadow), std::end(shadow), [&name](const char* game) { return name.rfind(game, 0) == 0; });
		const bool drop_cpu =
			cpu && is_shadow && (ini.ContainsValue("Forja", "CpuAuto") || ini.ContainsValue("EmuCore/Speedhacks", "EECycleRate"));
		float upscale = 0.0f;
		const bool lower = res && ini.GetFloatValue("EmuCore/GS", "upscale_multiplier", &upscale) && upscale > 2.0f;
		if (!drop_cpu && !lower)
			continue;
		mkdir(backup.c_str(), 0777);
		const std::string copy = backup + "/" + name;
		if (access(copy.c_str(), F_OK) != 0 && !FileSystem::CopyFilePath(path.c_str(), copy.c_str(), false))
			continue; // no copy, no change
		if (drop_cpu)
		{
			ini.DeleteValue("Forja", "CpuAuto");
			ini.DeleteValue("EmuCore/Speedhacks", "EECycleRate");
		}
		if (lower)
			ini.SetFloatValue("EmuCore/GS", "upscale_multiplier", 2.0f);
		if (ini.Save())
		{
			files_cpu += drop_cpu ? 1 : 0;
			files_res += lower ? 1 : 0;
		}
	}
	int all_from = 0;
	if (res)
	{
		ForjaSettings::Values settings = ForjaSettings::Load();
		if (settings.from_file && settings.upscale > 2)
		{
			all_from = settings.upscale;
			settings.upscale = 2;
			ForjaSettings::Save(settings);
		}
		if (std::FILE* f = std::fopen(marker_res, "w"))
		{
			std::fprintf(f, "1.11: consola lenta; lo guardado en 3x o 4x queda en 2x, como corria en la 1.10: %u juegos (copia en gamesettings/antes-111)", files_res);
			if (all_from)
				std::fprintf(f, " y los ajustes para todos (tenian %dx)", all_from);
			std::fputc('\n', f);
			std::fclose(f);
		}
	}
	if (cpu)
	{
		if (std::FILE* f = std::fopen(marker, "w"))
		{
			std::fprintf(f, "1.11: %u perfiles de Shadow of the Colossus sin su CPU de antes (copia en gamesettings/antes-111)\n", files_cpu);
			std::fclose(f);
		}
	}
	ProbeLog("Profiles 1.11: %u Shadow of the Colossus files had their PS2 CPU taken out; slow console's saved resolution: %s, %u games to 2x, all games' %dx\n",
		files_cpu, res ? "looked at" : "not touched", files_res, all_from ? 2 : 0);
}

static void* RunVM(void*)
{
	PS4ThreadAffinity::PinCurrentThread("EE", 2);
	MeasureConsoleCpu();
	ForjaApplyPerfiles111();
	VMHostSetCPUThread();
	PS4ThreadCPUMetrics::Sample(PS4ThreadCPUMetrics::Role::EE);
	PS4IPUProfile::s_sampling.enabled = access("/data/ForjaSX2/vm-profile-ipu", F_OK) == 0 &&
	                                    access("/data/ForjaSX2/vm-no-ipu-profile", F_OK) != 0;
	PS4IPUProfile::s_access_sampling.enabled = PS4IPUProfile::s_sampling.enabled;
	s_ipu_profile_marker = PS4IPUProfile::s_sampling.enabled; // compilation 65: ForjaVideoMeter
	s_ipu_profile_off = access("/data/ForjaSX2/vm-no-ipu-profile", F_OK) == 0;
	ProbeLog("IPU profiling: %s (sampled duration, nominal ratio 1/%u)\n",
		PS4IPUProfile::s_sampling.enabled ? "enabled by opt-in marker with inclusive access sampling 1/1024" :
		s_ipu_profile_off ? "off (vm-no-ipu-profile)" : "on while a movie plays (the video meter)",
		PS4IPUProfile::SAMPLE_WEIGHT);
	static MemorySettingsInterface settings_storage;
	static MemorySettingsInterface secrets_storage;
	auto* settings = &settings_storage;
	Host::Internal::SetBaseSettingsLayer(settings);
	Host::Internal::SetSecretsSettingsLayer(&secrets_storage);
	VMManager::SetDefaultSettings(*settings, true, true, false, false, false);
	// (AI-assisted) Fase 1: EE is 30-38ms bottleneck on Jaguar (Speed 48-55% in GTA/GoW FMV, GPU 1-2ms).
	// Exact cycle accuracy costs ~25% EE time on this CPU. Compilation 45: with no ajustes.ini yet, every game starts at
	// ForjaSettings' default (27 %), the lowest; the markers below and L3+R3 raise it.
	int ee_cycle_rate = ForjaSettings::Values{}.ee_rate;
	if (access("/data/ForjaSX2/vm-ee-cycle-normal", F_OK) == 0)
		ee_cycle_rate = 0;
	else if (access("/data/ForjaSX2/vm-ee-cycle-underclock", F_OK) == 0)
		ee_cycle_rate = -2;
	else if (access("/data/ForjaSX2/vm-ee-cycle-mild", F_OK) == 0)
		ee_cycle_rate = -1;
	// Forja SX2: the launcher's Settings page (ajustes.ini) sets the default for every game once it has
	// been saved; a game's own gamesettings ini still overrides it.
	const ForjaSettings::Values forja = ForjaSettings::Load();
	if (forja.from_file)
		ee_cycle_rate = forja.ee_rate;
	settings->SetStringValue("Filenames", "BIOS", forja.bios_play); // 702 in the app; here too, for what looks at it before a game
	EmuConfig.BaseFilenames.Bios = forja.bios_play;
	s_game_show_performance_overlay = forja.overlay && access("/data/ForjaSX2/vm-hide-stats", F_OK) != 0;
	ProbeLog("Forja settings: file=%d ee_rate=%d upscale=%dx aspect=%d overlay=%d stick=%d fast_cdvd=%d fast_boot=%d readback=%d\n",
		forja.from_file ? 1 : 0, forja.ee_rate, forja.upscale, forja.aspect, forja.overlay ? 1 : 0, forja.stick,
		forja.fast_cdvd ? 1 : 0, forja.fast_boot ? 1 : 0, forja.readback);
	settings->SetIntValue("EmuCore/Speedhacks", "EECycleRate", ee_cycle_rate);
	// (AI-assisted) Fase 3-A reverted: EECycleSkip=1 gave -1.2pp on GoW FMV (32.8ms vs 31.4ms) and no gain on GTA.
	// Reverted to 0 (opt-in via /data/ForjaSX2/vm-ee-cycle-skip only). Needs proper testing.
	int ee_cycle_skip = 0;
	if (access("/data/ForjaSX2/vm-ee-cycle-skip", F_OK) == 0)
		ee_cycle_skip = 1;
	settings->SetIntValue("EmuCore/Speedhacks", "EECycleSkip", ee_cycle_skip);
	// Compilation 146: the base for every game, the cycle skip "Al vuelo" (God of War II 30 -> 36 FPS at full speed, the 139); a
	// game's own profile still wins.
	settings->SetIntValue("EmuCore/Speedhacks", "EECycleSkipAuto", 2);
	ProbeLog("EE cycle profile requested: rate=%d skip=%d (underclock marker=%s, mild marker=%s, normal marker=%s, skip marker=%s)\n",
		ee_cycle_rate, ee_cycle_skip,
		access("/data/ForjaSX2/vm-ee-cycle-underclock", F_OK) == 0 ? "present" : "absent",
		access("/data/ForjaSX2/vm-ee-cycle-mild", F_OK) == 0 ? "present" : "absent",
		access("/data/ForjaSX2/vm-ee-cycle-normal", F_OK) == 0 ? "present" : "absent",
		access("/data/ForjaSX2/vm-ee-cycle-skip", F_OK) == 0 ? "present" : "absent");

	// (AI-assisted) Recommended speedhacks: vuFlagHack eliminates VU1 status flag overhead,
	// IntcStat and WaitLoop bypass guest idle loops. Keep normal disc timing by default.
	// Needs proper testing per game.
	settings->SetBoolValue("EmuCore/Speedhacks", "vuFlagHack", true);
	// Compilation 127 (Joseph, 2026-11-08: "VU1 rápido" on for every game, polished for all): the VU1 without clamping. With the
	// flag hack it gave God of War II 33.4 -> 37.1 FPS at full speed (126). The GameDB's vuClampMode still wins (110 games that need
	// a clamp), and its mvuFlag: 0 (77); a game's profile wins over both (the row's No writes the clamp back for that game).
	settings->SetBoolValue("EmuCore/CPU/Recompiler", "vu1Overflow", false);
	settings->SetBoolValue("EmuCore/CPU/Recompiler", "vu1ExtraOverflow", false);
	settings->SetBoolValue("EmuCore/CPU/Recompiler", "vu1SignOverflow", false);
	settings->SetBoolValue("EmuCore/Speedhacks", "IntcStat", true);
	settings->SetBoolValue("EmuCore/Speedhacks", "WaitLoop", true);
	// Compilation 131 (Joseph, 2026-11-13: the improvements on from the factory): "Refrescos sin repetir" for every game, the row of the
	// 128 (hidden now). A game's profile still wins, and "Modo seguro: Total" turns it off (VMManager.cpp).
	settings->SetBoolValue("EmuCore/GS", "SkipDuplicateFrames", true);
	const bool fast_cdvd = (access("/data/ForjaSX2/vm-fast-cdvd", F_OK) == 0 || forja.fast_cdvd) &&
	                       access("/data/ForjaSX2/vm-no-fast-cdvd", F_OK) != 0;
	settings->SetBoolValue("EmuCore/Speedhacks", "fastCDVD", fast_cdvd);
	ProbeLog("CDVD timing: %s\n", fast_cdvd ? "accelerated by opt-in marker" : "normal (compatibility default)");
	// (AI-assisted) Let the backend choose the compiled renderer; on this PS4 build that is Vulkan.
	settings->SetIntValue("EmuCore/GS", "Renderer", static_cast<int>(GSRendererType::VK));
	settings->SetFloatValue("EmuCore/GS", "upscale_multiplier", static_cast<float>(forja.upscale));
	settings->SetStringValue("EmuCore/GS", "AspectRatio", Pcsx2Config::GSOptions::AspectRatioNames[forja.aspect]);
	// Forja SX2: GPU readbacks. "Don't wait" keeps the GS thread from stalling until the GPU has finished,
	// the stall that showed on the console as slow scenes with no thread near 100%.
	settings->SetIntValue("EmuCore/GS", "HWDownloadMode", ForjaSettings::ReadbackModes[forja.readback]);
	const bool disable_shader_cache = access("/data/ForjaSX2/vm-no-shader-cache", F_OK) == 0;
	settings->SetBoolValue("EmuCore/GS", "DisableShaderCache", disable_shader_cache);
	settings->SetBoolValue("EmuCore/GS", "HWSpinGPUForReadbacks", false);
	settings->SetBoolValue("EmuCore/GS", "HWSpinCPUForReadbacks", false);
	// (AI-assisted) Hardware palette conversion, frame preloading, and partial invalidation bypass
	// reduce CPU stalls in 1x/2x upscale; needs proper testing.
	settings->SetBoolValue("EmuCore/GS", "paltex", true);
	settings->SetBoolValue("EmuCore/GS", "preload_frame_with_gs_data", true);
	// (AI-assisted) Let per-game GameDB HW fixes apply (autoFlush, halfPixelOffset, etc) to fix
	// shadows/post-processing without forcing manual overrides. GTA SA (SLUS-20946) needs
	// autoFlush=1 + halfPixelOffset=5. DisablePartialInvalidation=true stays as PS4 perf
	// default when GameDB has no entry. Needs proper testing across titles.
	settings->SetBoolValue("EmuCore/GS", "UserHacks", false);
	settings->SetBoolValue("EmuCore/GS", "UserHacks_DisablePartialInvalidation", true);
	// (AI-assisted) Triple VideoOut (ImageCount=3) with VsyncQueueSize=3 queues 2 extra frames
	// and can show stale buffers as ghosting. Use 2 (upstream default) to reduce latency
	// and present stalls; vsyncq was 0..1 in baseline. Needs proper testing.
	settings->SetIntValue("EmuCore/GS", "VsyncQueueSize", 2);
	// Forja SX2 (compilation 43): a DualShock 2 in the PS2's second port too, for the second player (GiveControllers).
	settings->SetStringValue("Pad2", "Type", "DualShock2");
	// (AI-assisted) Skip the PS2 BIOS animation and fast-forward only the
	// emulator's boot phase. The game's own logos and loading still run normally.
	bool fast_boot = access("/data/ForjaSX2/vm-no-fast-boot", F_OK) != 0 && forja.fast_boot;
	settings->SetBoolValue("EmuCore", "EnableFastBoot", fast_boot);
	settings->SetBoolValue("EmuCore", "EnableFastBootFastForward", fast_boot);
	settings->SetBoolValue("EmuCore", "EnablePINE", false);
	settings->SetBoolValue("EmuCore", "EnableThreadPinning", false);
	// (AI-assisted) Respect the PS4 build option; release scripts enable MTVU.
#if defined(PCSX2_PS4_VM_BOOT_MTVU)
	settings->SetBoolValue("EmuCore/Speedhacks", "vuThread", true);
#else
	settings->SetBoolValue("EmuCore/Speedhacks", "vuThread", false);
#endif
#if defined(PCSX2_PS4_VM_BOOT_JIT)
	settings->SetBoolValue("EmuCore/CPU/Recompiler", "EnableEE", true);
	settings->SetBoolValue("EmuCore/CPU/Recompiler", "EnableIOP", true);
	settings->SetBoolValue("EmuCore/CPU/Recompiler", "EnableVU0", true);
	settings->SetBoolValue("EmuCore/CPU/Recompiler", "EnableVU1", true);
#if defined(PCSX2_PS4_VM_BOOT_FASTMEM)
	// (AI-assisted) Fastmem is compiled in for performance, but keep a
	// console-side escape hatch for page-fault diagnosis. The marker must be
	// checked before CPUThreadInitialize creates the VTLB mappings.
	const bool fastmem_disabled_by_marker = access("/data/ForjaSX2/vm-no-fastmem", F_OK) == 0;
	settings->SetBoolValue("EmuCore/CPU/Recompiler", "EnableFastmem", !fastmem_disabled_by_marker);
	ProbeLog("Fastmem runtime override: %s\n",
		fastmem_disabled_by_marker ? "disabled by /data/ForjaSX2/vm-no-fastmem" : "enabled");
#else
	settings->SetBoolValue("EmuCore/CPU/Recompiler", "EnableFastmem", false);
#endif
#endif
	settings->SetBoolValue("Achievements", "Enabled", false);
	// (AI-assisted) Both library and VM poll scePad directly on PS4.
	settings->SetBoolValue("InputSources", "SDL", false);
	// (AI-assisted) The Orbis Cubeb slot routes to native PS4 AudioOut.
	extern int ForjaAudioMode(); // compilation 67: ps4/core/AudioStreamPS4.cpp; 2 after two deaths opening the sound
	const bool audio_enabled = access("/data/ForjaSX2/vm-no-audio", F_OK) != 0 && ForjaAudioMode() < 2;
	settings->SetStringValue("SPU2/Output", "Backend", audio_enabled ? "Cubeb" : "Null");
	settings->SetStringValue("SPU2/Output", "SyncMode", "TimeStretch");
	// (AI-assisted) Longer sequences suit slowed audio and need fewer overlap
	// searches. Leave enough queued audio for the resulting larger bursts.
	// Needs proper testing with speech, transitions and pause on the console.
	// (AI-assisted) Optimize audio buffer and time-stretching window for PS4.
	// 70 ms buffer with 35 ms sequences avoids audio buffer underruns (input_short)
	// while keeping speech and sound effects responsive and glitch-free.
	// Needs proper testing across games on the console.
	const bool legacy_audio = access("/data/ForjaSX2/vm-audio-legacy-stretch", F_OK) == 0;
	// Forja SX2 (compilation 26): the stretching for music. Movies run at 85-90 % of full speed, so their music is stretched
	// the whole time, and 35 ms sequences with a 15 ms search and 8 ms overlaps (plus the quick seek below) made it sound
	// choppy, like a damaged song (Tales of the Abyss, God of War II, 2026-10-15), while the queue never ran dry. Longer
	// sequences with wider searches and overlaps join music smoothly; the cost is on the audio write thread (spu2.cpp,
	// the audio core), not the EE thread, since compilation 23. vm-audio-legacy-stretch keeps the old values.
	settings->SetIntValue("SPU2/Output", "BufferMS", legacy_audio ? 50 : 80);
	settings->SetIntValue("SPU2/Output", "StretchSequenceLengthMS", legacy_audio ? 30 : 60);
	settings->SetIntValue("SPU2/Output", "StretchSeekWindowMS", legacy_audio ? 20 : 25);
	settings->SetIntValue("SPU2/Output", "StretchOverlapMS", legacy_audio ? 10 : 12);
	// SoundTouch's full search, for the same reason (it ran on the EE thread until compilation 23, hence the quick seek then).
	// /data/ForjaSX2/vm-audio-quick-seek brings the quick seek back.
	settings->SetBoolValue("SPU2/Output", "StretchUseQuickSeek", access("/data/ForjaSX2/vm-audio-quick-seek", F_OK) == 0);
	settings->SetIntValue("SPU2/Output", "StandardVolume", 100);
	settings->SetBoolValue("SPU2/Output", "OutputMuted", false);
	ProbeLog("PS4 audio configuration: %s (stereo PCM16 48 kHz, main port, explicit 0 dB; disable with /data/ForjaSX2/vm-no-audio)\n",
		audio_enabled ? "native AudioOut with TimeStretch" : "Null by marker");
	PrepareEmulatorFolders(*settings);
	PS4GSProfile::enabled = access("/data/ForjaSX2/vm-profile-gs", F_OK) == 0 &&
	                        access("/data/ForjaSX2/vm-no-gs-profile", F_OK) != 0;
	ProbeLog("GS profiling: %s (hot calls sampled 1/64; inclusive wall time)\n",
		PS4GSProfile::enabled ? "enabled by opt-in marker" : "disabled for performance");
	ProbeLog("VM configuration: observation=unlimited renderer=vulkan mtvu=%s fastmem-build=%s shader_cache=%s directory=%s\n",
#if defined(PCSX2_PS4_VM_BOOT_MTVU)
		"on",
#else
		"off",
#endif
#if defined(PCSX2_PS4_VM_BOOT_FASTMEM)
		"on",
#else
		"off",
#endif
		disable_shader_cache ? "disabled by marker" : "enabled", EmuFolders::Cache.c_str());
	ProbeLog("STAGE: CPUThreadInitialize (real VM, JIT, optional user disc)\n");
	PS4Telemetry::Stage("cpu-init");
	if (!VMManager::Internal::CPUThreadInitialize())
	{
		ProbeLog("CPUThreadInitialize FAILED\n");
		PS4Telemetry::Stage("cpu-init-failed");
		return nullptr;
	}
	ProbeLog("VM settings loaded: MTVU=%s Fastmem=%s; awaiting initial VTLB mappings\n",
		EmuConfig.Speedhacks.vuThread ? "on" : "off",
		EmuConfig.Cpu.Recompiler.EnableFastmem ? "on" : "off");
	ProbeLog("VM runtime EE cycle profile: rate=%d skip=%u\n",
		static_cast<int>(EmuConfig.Speedhacks.EECycleRate),
		static_cast<unsigned>(EmuConfig.Speedhacks.EECycleSkip));
	VMBootParameters boot{};
	GamePlatform platform = GamePlatform::Unknown;
	g_ps4_ipu_csc_reuse = access("/data/ForjaSX2/vm-no-ipu-csc-reuse", F_OK) != 0;
	ProbeLog("IPU CSC output reuse: %s (partial FIFO drain; timing unchanged)\n",
		g_ps4_ipu_csc_reuse ? "enabled" : "disabled by marker");
	g_ps4_ipu0_burst = access("/data/ForjaSX2/vm-no-ipu-burst", F_OK) != 0;
	ProbeLog("IPU output burst: %s (up to 64 FIFO fills per DMA event, cycles preserved; disable with /data/ForjaSX2/vm-no-ipu-burst)\n",
		g_ps4_ipu0_burst ? "enabled" : "disabled by marker");
	g_ps4_ipu_feed = access("/data/ForjaSX2/vm-no-ipu-feed", F_OK) != 0; // compilation 66
	s_iop_sleep_allowed = access("/data/ForjaSX2/vm-no-iop-sleep", F_OK) != 0; // compilation 67
	ProbeLog("IOP sleep in movies: %s (the IOP waits in its idle loop between the events it needs; disable with "
			 "/data/ForjaSX2/vm-no-iop-sleep)\n", s_iop_sleep_allowed ? "enabled" : "disabled by marker");
	ProbeLog("IPU input feed: %s (the decoder fed from its toIPU DMA while that is all it waits for; disable with "
			 "/data/ForjaSX2/vm-no-ipu-feed)\n", g_ps4_ipu_feed ? "enabled" : "disabled by marker");
#if defined(PCSX2_PS4_VM_BOOT_JIT)
	g_ps4_vtlb_register_cache = access("/data/ForjaSX2/vm-no-vtlb-register-cache", F_OK) != 0;
	ProbeLog("VTLB scalar read register cache: %s (device handlers retained; Fastmem unchanged)\n",
		g_ps4_vtlb_register_cache ? "enabled" : "disabled by marker");
	g_ps4_vtlb_bulk_register_cache = g_ps4_vtlb_register_cache &&
	                                 access("/data/ForjaSX2/vm-no-vtlb-bulk-cache", F_OK) != 0;
	g_ps4_vtlb_cached_quad_reads = g_ps4_vtlb_cached_writes = 0;
	ProbeLog("VTLB quad read/store register cache: %s (disable with /data/ForjaSX2/vm-no-vtlb-bulk-cache)\n",
		g_ps4_vtlb_bulk_register_cache ? "enabled (default since v0.87)" : "disabled by marker");
	// (AI-assisted) Fase 3-B REVERTED 2026-10-12: SMC skip default ON broke GTA SLUS-20946
	// (Unknown SPECIAL 00000001 at 00eaa1c4, Trap 00eaa1d4, stuck at 8000fe74 100% unavailable).
	// GoW gained +18pp but GTA unbootable -> revert to exact SMC. Opt-in via /data/ForjaSX2/vm-skip-smc. Needs proper testing.
	// Compilation 124: or the game's row ("Revisión rápida del código"), read by ApplyGameProfile before this.
	s_fast_code_marker = access("/data/ForjaSX2/vm-skip-smc", F_OK) == 0;
	g_ps4_skip_smc_checks = s_fast_code_marker || s_fast_code_game;
	g_forja_loose_code.store(access("/data/ForjaSX2/vm-no-loose-code", F_OK) != 0 ? 1 : 0, std::memory_order_relaxed); // 559; the file: as until the 558
	ProbeLog("EE JIT manual SMC validation: %s (%s)\n",
		g_ps4_skip_smc_checks ? "relaxed (skip per-block checks, manual protection only)" : "enabled for all games (exact block checks)",
		s_fast_code_marker ? "enabled by /data/ForjaSX2/vm-skip-smc" : s_fast_code_game ? "the game's row, Revisión rápida del código" : "exact (reverted Fase 3-B)");
	// (AI-assisted) Exact SMC mode must inspect code on every loop iteration.
	g_ps4_bytecopy_fusion = g_ps4_skip_smc_checks && !ForjaParejo::Marca("/data/ForjaSX2/vm-no-bytecopy-fusion");
	g_ps4_bytecopy_blocks = g_ps4_bytecopy_runs = g_ps4_bytecopy_bytes = 0;
	g_ps4_bytecopy_short = g_ps4_bytecopy_deadline = g_ps4_bytecopy_mapping = g_ps4_bytecopy_state = g_ps4_bytecopy_scratch = 0;
	g_ps4_bytecopy_last_source = g_ps4_bytecopy_last_destination = 0;
	ProbeLog("EE byte-copy fusion: %s (disable with /data/ForjaSX2/vm-no-bytecopy-fusion)\n",
		g_ps4_bytecopy_fusion ? "enabled with inline deadline gate, mapped RAM batches and native fallback" : "disabled by marker or exact SMC checks");
#endif
	// (AI-assisted) This process has never initialized Piglet. The recovery
	// selector and the VM share only the Vulkan backend on the GS thread.
	bool shortcut = false; // 667 in the app
	if (s_use_vulkan_selector)
	{
		ProbeLog("STAGE: Vulkan game library\n");
		// 2026-12-22: with /data/ForjaSX2/autoprueba.ini the step's game starts without the library (ForjaAutoprueba.h).
		ForjaVoz::Preparar(); // 680 in the app: the rooms' voice
		ForjaEnLinea::g_volver = access(ForjaVolver::kApagado, F_OK) != 0 && ForjaHayPunto(); // 675 in the app
		ForjaSala::Preparar(VMManager::ForjaFrenar, OnlineWaiting); // 569 in the app: the library makes the rooms
		std::string autotest_status;
		const bool autotest = AutotestPick(s_selected_game, platform, autotest_status);
		// The plan ended without a game to start and asks to close the app: the screen opens and closes as the library's exit.
		if (s_autotest_close_app)
			PS4GameMenu::StartDirect({});
		// 667 in the app: opened by a game's shortcut on the home screen, the library stays out as with a test. A room that the others wait in goes
		// first; and the shortcut's request is read here in any case, so it doesn't come back later.
		shortcut = !autotest && !s_autotest_close_app && ForjaAcceso::Elegir(s_selected_game, platform, autotest_status);
		const bool room = !autotest && !s_autotest_close_app && RoomGoesOn(s_selected_game, platform, autotest_status); // 657 in the app
		const bool by_hand = !room && !shortcut && (!autotest || AutotestLibrary()); // 569 in the app
		if (s_autotest_close_app ||
			(!by_hand ? !PS4GameMenu::StartDirect(autotest_status) : !PS4GameMenu::Select(s_pad, s_selected_game, platform)))
		{
			if (autotest)
				AutotestScreenFailed();
			ProbeLog("Vulkan selector ended without a selection\n");
			VMManager::Internal::CPUThreadShutdown();
			return nullptr;
		}
		if (room && !RoomDelivers())
		{
			ProbeLog("En linea: the room of the last process ended before its match\n");
			PS4GameMenu::HideLoading();
			g_from_room = false;
			s_return_to_main_menu.store(true, std::memory_order_release);
			VMManager::Internal::CPUThreadShutdown();
			return nullptr;
		}
	}
	if (AutotestCurrentStep())
		AutotestOnline(s_selected_game); // 569 in the app
	// Forja SX2: the settings above were read when the app started, before the library opened, so a change
	// made on the Settings page only reached the next launch of the app. Read ajustes.ini again now that a
	// game has been chosen and apply it to the base layer before the VM boots (the PS1 profile below can
	// still override it; a game's own gamesettings ini still wins over all of this).
	{
		ForjaSettings::Values chosen = ForjaSettings::Load();
		// Forja SX2: GSRendererPS4.cpp leaves fg-en-prueba while frame generation's first seconds run; if it is still
		// here, the last try never got through them (the PS4's GPU hung on it once), so it is turned off and saved off.
		if (std::FILE* guard = std::fopen("/data/ForjaSX2/fg-en-prueba", "r"))
		{
			// Since the per-game profiles the file names the game ("<serial> <crc>"): its profile gets FrameGen = 0 too.
			char guard_serial[32] = {};
			unsigned guard_crc = 0;
			const bool named = std::fscanf(guard, "%31s %x", guard_serial, &guard_crc) == 2 && std::strcmp(guard_serial, "-") != 0;
			std::fclose(guard);
			unlink("/data/ForjaSX2/fg-en-prueba");
			s_frame_gen_blocked = true;
			if (named)
				ForjaGameProfile::EditPlayer(guard_serial, guard_crc, [](INISettingsInterface& ini) {
					ini.SetIntValue("Forja", "FrameGen", 0);
					ini.SetIntValue("Forja", "FrameGenApp", 1); // 730: not one that the player chose (PlayerFileHasOwnSettings)
				});
			if (chosen.frame_gen)
			{
				chosen.frame_gen = false;
				ForjaSettings::Save(chosen);
			}
			ProbeLog("Frame generation: turned off, the last try did not finish its first seconds (GPU hang?) in %s %08X\n",
				named ? guard_serial : "(unnamed)", guard_crc);
		}
		if (chosen.from_file)
			settings->SetIntValue("EmuCore/Speedhacks", "EECycleRate", chosen.ee_rate);
		settings->SetStringValue("Filenames", "BIOS", chosen.bios_play); // 702 in the app
		settings->SetIntValue("EmuCore/Speedhacks", "EECycleSkipAuto", 2); // compilation 146: the base
		// Compilation 45: every console starts at the native 1x (before, a PS4 Pro with Boost Mode started at 2x until the
		// Settings page was saved); the player raises it per game in L3+R3, or for all games on the Settings page.
		const int upscale = chosen.upscale;
		settings->SetFloatValue("EmuCore/GS", "upscale_multiplier", static_cast<float>(upscale));
		settings->SetStringValue("EmuCore/GS", "AspectRatio", Pcsx2Config::GSOptions::AspectRatioNames[chosen.aspect]);
		settings->SetIntValue("EmuCore/GS", "HWDownloadMode", ForjaSettings::ReadbackModes[chosen.readback]);
		const bool chosen_fast_cdvd = (access("/data/ForjaSX2/vm-fast-cdvd", F_OK) == 0 || chosen.fast_cdvd) &&
		                              access("/data/ForjaSX2/vm-no-fast-cdvd", F_OK) != 0;
		settings->SetBoolValue("EmuCore/Speedhacks", "fastCDVD", chosen_fast_cdvd);
		fast_boot = access("/data/ForjaSX2/vm-no-fast-boot", F_OK) != 0 && chosen.fast_boot;
		settings->SetBoolValue("EmuCore", "EnableFastBoot", fast_boot);
		settings->SetBoolValue("EmuCore", "EnableFastBootFastForward", fast_boot);
		s_game_show_performance_overlay = chosen.overlay && access("/data/ForjaSX2/vm-hide-stats", F_OK) != 0;
		ApplyPerformanceOverlay();
		// Video mode and frame generation (pcsx2/GS/Renderers/Vulkan/GSDeviceVK.cpp, from PS5SX2; read by the GS at every
		// new frame): ajustes.ini gives the default, the game's profile can change it.
		s_global_video_mode = chosen.video_mode;
		s_global_frame_gen = chosen.frame_gen;
		s_global_cpu_auto = chosen.cpu_auto;
		s_global_ee_rate = chosen.ee_rate;
		s_menu_button = chosen.menu_button; // compilation 53
		s_dpad_stick_all = chosen.dpad_stick; // 627 in the app
		s_vibration_all = chosen.vibration; // 695 in the app
		// Forja SX2: the game's profile, before the VM boots, so its cores and video settings are in place from the first frame.
		// The library already scanned the image for its serial; GameList reads its boot ELF's CRC too (the ini's name).
		{
			const auto scan_start = Common::Timer::GetCurrentValue();
			GameList::Entry entry;
			std::string serial;
			u32 crc = 0;
			if (!s_selected_game.empty() && GameList::PopulateEntryFromPath(s_selected_game, &entry))
			{
				serial = entry.serial;
				std::transform(serial.begin(), serial.end(), serial.begin(), [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
				crc = entry.crc;
			}
			// 569 in the app. A room that has just ended counts too: the game doesn't start (OnlineToGame), instead of starting alone.
			s_online = platform == GamePlatform::PS2 && (ForjaEnLinea::Activa() || g_from_room);
			g_from_room = false;
			s_online_playing = s_online_ended = s_online_apart = false;
			s_panel_live = s_online_still = s_go_on_without = s_room_begins = false; // 655, 657
			s_online_point = s_online_keeps = s_online_back = s_online_port_new = false; // 675
			ForjaVolver::Empieza(s_online ? s_selected_game : std::string());
			s_stop_asked.store(0, std::memory_order_relaxed);
			s_panel_pauses = s_online && access("/data/ForjaSX2/vm-linea-panel-pausa", F_OK) == 0;
			PS4GameMenu::g_match.store(PS4GameMenu::Match::None, std::memory_order_relaxed);
			{
				// 656 in the app: a PS2 game in a file, that its people can have too. /data/ForjaSX2/vm-sala-en-juego-no: without that row.
				struct stat info{};
				s_room_serial = serial;
				s_room_crc = crc;
				s_room_name = entry.title.empty() ? serial : entry.title;
				PS4GameMenu::g_room_offered.store(!s_online && platform == GamePlatform::PS2 && !serial.empty() && crc != 0 &&
						stat(s_selected_game.c_str(), &info) == 0 && S_ISREG(info.st_mode) && access("/data/ForjaSX2/vm-sala-en-juego-no", F_OK) != 0,
					std::memory_order_relaxed);
			}
			ForjaAbiertas::AvisosQuietos(s_online); // 646 in the app
			if (shortcut && !s_online && platform == GamePlatform::PS2 && crc != 0) // the library didn't open and nobody said which games there are: this one
				ForjaSala::Avisar({{s_room_serial, s_room_name, crc, 0, {}}});
			s_online_players = s_online ? ForjaEnLinea::Ver().en_partida : 0;
			s_online_index = s_online ? std::popcount(static_cast<u8>(s_online_players & ((1u << ForjaEnLinea::Ver().yo) - 1))) : 0; // 695 in the app
			s_online_place = 0;
			if (s_online) // 631 in the app: the delay by the milliseconds left over; before the first frame
			{
				ForjaEnLinea::g_retraso_fino = access("/data/ForjaSX2/vm-linea-retraso-no", F_OK) != 0;
				ForjaEnLinea::g_vecinos = access("/data/ForjaSX2/vm-linea-vecinos-no", F_OK) != 0; // 644 in the app
				const bool fresh = ForjaEnLinea::g_retraso_fino && access("/data/ForjaSX2/vm-linea-mando-no", F_OK) != 0; // 642 in the app
				ForjaEnLinea::g_leer = fresh ? OnlineReadPad : nullptr;
				ProbeLog("En linea: the delay %s; the controller %s\n", ForjaEnLinea::g_retraso_fino ? "in milliseconds" : "as the 1.15, vm-linea-retraso-no",
					fresh ? "read when it goes" : "as the game's thread read it");
			}
			// 643 in the app
			s_screen_wanted = platform == GamePlatform::PS2 && access("/data/ForjaSX2/vm-pantalla-al-dia-no", F_OK) != 0 &&
							  (s_online || access("/data/ForjaSX2/vm-pantalla-al-dia", F_OK) == 0);
			ForjaPantalla::Empieza(s_screen_wanted && !g_orbis_fg_wanted);
			ForjaEnLinea::g_pantalla = s_online && s_screen_wanted ? OnlineScreen : nullptr;
			if (s_screen_wanted)
				ProbeLog("Pantalla al dia (643 in the app): on\n");
			// 568 in the app: before anything of this console's own is read
			ForjaParejo::g_pedido = s_online ? ForjaParejo::kEnLinea : platform == GamePlatform::PS2 && ParejoAsked() ? ForjaParejo::kHuellas : 0;
			if (s_online)
			{
				fast_boot = true; // the same start in every console, and at the PS2's own pace: nobody can send its controller faster
				settings->SetBoolValue("EmuCore", "EnableFastBoot", true);
				settings->SetBoolValue("EmuCore", "EnableFastBootFastForward", false);
			}
			ForjaParejo::g_tarjeta = s_online ? ForjaSala::Tarjeta(serial, crc, entry.title) : std::string(); // 653 in the app: this console's copy of the host's card
			ForjaParejo::g_fecha = s_online ? ForjaEnLinea::Ver().fecha : 0;
			if (ForjaParejo::Pedido())
			{
				g_ps4_ipu0_burst = g_ps4_ipu_csc_reuse = true; // 569 in the app: two more of those files
				g_ps4_ipu_feed = s_iop_sleep_allowed = true; // the files read above, before the game was chosen
				s_fast_code_marker = false;
				g_forja_loose_code.store(1, std::memory_order_relaxed);
			}
			StartAchievements(*settings, platform == GamePlatform::PS2 && !s_selected_game.empty()); // 570 in the app
			ProbeLog("Game profile: scanned %s -> %s %08X in %.0f ms\n", s_selected_game.c_str(), serial.empty() ? "(no serial)" : serial.c_str(),
				crc, Common::Timer::ConvertValueToMilliseconds(Common::Timer::GetCurrentValue() - scan_start));
			s_cpu_auto_steps = 0;
			s_gs_skip_mode = -1; // compilation 47: a new game starts drawing every frame (ApplyGameProfile sets it again)
			s_video_auto_ceiling = VIDEO_AUTO_HIGHEST; // compilation 65: a new game's movies find their own ceiling
			s_movie_settings = false; // compilation 65
			g_forja_movie_smooth.store(false, std::memory_order_relaxed); // 560
			s_video_gentle_learnt = VIDEO_GENTLE_UNSET; // 560
			g_orbis_fg_movie = false; // compilation 66
			g_orbis_fg_held = s_fg_held_movie = s_fg_held_for_rate = s_fg_rate_known = false; // Forja 1.06
			g_orbis_fg_gave_up = false; // Forja 1.06: a new game gets its frame generation back (OrbisFrameGenPacing.h, NewGame)
			ForjaSession::Begin(); // Forja 1.06: and its own summary
			ForjaReport::ResendPending(); // compilation 86: a report that didn't reach the channel goes again
			s_session_beats = 0;
			g_orbis_fg_restart.fetch_add(1, std::memory_order_relaxed);
			g_forja_iop_sleep = false; // compilation 67
			ResetGsFilterList(); // compilation 54: a new game's list starts empty
			LoadRules(); // compilation 55: huellas.ini, before the profile turns its rules on
			s_typed_buttons.clear(); // 556 in the app: no cheat from the last game
			// 557 in the app: the PS2's language, as the player wants it for this game or for all of them (GameMenu.cpp, GameLanguages).
			// 568 in the app: not in "Parejo" (until the 567 this asked On(), which isn't true yet): the two games must read the same one.
			g_orbis_ps2_language = -1;
			if (platform == GamePlatform::PS2 && !ForjaParejo::Pedido())
			{
				int language = chosen.game_language;
				if (!serial.empty())
				{
					INISettingsInterface player(ForjaGameProfile::PlayerPath(serial, crc)), factory(ForjaGameProfile::FactoryPath(serial));
					player.Load();
					factory.Load();
					if (!player.GetIntValue("Forja", "IdiomaJuego", &language))
						factory.GetIntValue("Forja", "IdiomaJuego", &language);
				}
				g_orbis_ps2_language = std::clamp(language, -1, 7);
			}
			ProbeLog("Game language: the PS2 says %d (-1 the BIOS's own; 1 English, 2 French, 3 Spanish, 4 German, 5 Italian)\n", g_orbis_ps2_language);
			StartHangWatch();
			s_ps1_game = platform == GamePlatform::PS1; // compilation 131
			ForjaGuardStart(serial, crc); // compilation 131: before the profile is read
			s_push_active = false; // compilation 132
			TimerGameEnds(); // 723 in the app: nothing of the game before, even if it didn't end well
			ApplyGameProfile(ForjaGameProfile::Load(serial, crc));
			IopCostRead(serial, crc); // 725 in the app
			PS4GameMenu::g_players_offered.store(!s_ps1_game, std::memory_order_relaxed); // 563 in the app
			s_players_listed = s_ps1_game || serial.empty() ? 0 : ForjaJugadores::Leer(ForjaJugadores::kLista, serial); // 569 in the app
			s_players_four = !s_ps1_game && !serial.empty() && ForjaJugadores::Leer(PlayersFile(), serial) == 4;
			ProbeLog("Players (569): the list says %d for this game (0 it isn't there); it asked for a multitap other times: %s\n", s_players_listed,
				s_players_four ? "yes" : "no");
			OpenOtherPads();
			ReadOtherPads();
			for (int wait = 0; wait < 10 && std::any_of(std::begin(s_other_pads), std::end(s_other_pads), [](const OtherPad& o) { return o.pad >= 0 && !o.connected; }); wait++)
			{
				usleep(20000); // a pad just opened takes a moment to say it's on
				ReadOtherPads();
			}
			SetMultitap(*settings, ChooseMultitap());
			ForjaCodeAheadStart(serial, crc, false); // compilation 132: the game's list, or none
			RepinWorkersForProfile();
#if defined(PCSX2_PS4_VM_BOOT_JIT)
			// Compilation 125: "Revisión rápida del código" from the game's start. In the 124 it was read only when the row changed: Bully
			// (2026-11-08) had it on in its profile and ran its whole session with the exact checks (EE at 101 % at 44 %), and a game after one
			// that had it on kept the relaxed mode (GTA San Andreas doesn't start with it). Before the game's first block is compiled.
			g_ps4_skip_smc_checks = s_fast_code_marker || s_fast_code_game;
			g_ps4_bytecopy_fusion = g_ps4_skip_smc_checks && !ForjaParejo::Marca("/data/ForjaSX2/vm-no-bytecopy-fusion");
			ProbeLog("EE JIT manual SMC validation: %s (at the game's start: %s)\n", g_ps4_skip_smc_checks ? "relaxed" : "exact",
				s_fast_code_marker ? "the vm-skip-smc marker" : s_fast_code_game ? "the game's row, Revisión rápida del código" : "the row is off");
#endif
		}
		VMManager::ApplySettings();
		ProbeLog("Forja settings at game start: file=%d ee_rate=%d upscale=%dx aspect=%d overlay=%d stick=%d fast_cdvd=%d "
				 "fast_boot=%d readback=%d video_mode=%d frame_gen=%d\n",
			chosen.from_file ? 1 : 0, chosen.ee_rate, upscale, chosen.aspect, chosen.overlay ? 1 : 0, chosen.stick,
			chosen_fast_cdvd ? 1 : 0, fast_boot ? 1 : 0, chosen.readback, chosen.video_mode ? 1 : 0, chosen.frame_gen ? 1 : 0);
	}
	if (platform == GamePlatform::PS1)
	{
		// (AI-assisted) PS1DRV takes over the EE after the BIOS. Do not carry the
		// experimental PS2 FMV shortcuts into its boot/code replacement sequence.
		// This compatibility profile needs proper testing on the console.
		fast_boot = false;
		settings->SetBoolValue("EmuCore", "EnableFastBoot", false);
		settings->SetBoolValue("EmuCore", "EnableFastBootFastForward", false);
		settings->SetBoolValue("EmuCore/Speedhacks", "fastCDVD", false);
		// Restore the core's conservative idle-loop detection. Keep the port's
		// wider loop rule disabled for PS1, and retain exact code validation.
		settings->SetBoolValue("EmuCore/Speedhacks", "WaitLoop", true);
		settings->SetBoolValue("EmuCore/Speedhacks", "IntcStat", false);
		settings->SetBoolValue("EmuCore/Speedhacks", "vuThread", false);
		settings->SetIntValue("EmuCore/Speedhacks", "EECycleRate", 0);
		settings->SetIntValue("EmuCore/Speedhacks", "EECycleSkip", 0);
		// 536 in the app: PS1 games only see PS1 cards (128 KB), and both slots always had a PS2 one.
		settings->SetStringValue("MemoryCards", "Slot1_Filename", "Mcd001-PS1.mcd");
		settings->SetStringValue("MemoryCards", "Slot2_Filename", "Mcd002-PS1.mcd");
#if defined(PCSX2_PS4_VM_BOOT_JIT)
		g_ps4_skip_smc_checks = false;
		g_ps4_bytecopy_fusion = false;
		g_ps4_vtlb_register_cache = false;
		g_ps4_vtlb_bulk_register_cache = false;
		g_orbis_waitloop_ext.store(0, std::memory_order_relaxed);
#endif
		// Still before VM reset and the first guest instruction. Updating the base
		// layer also preserves the profile when menu settings are reapplied later.
		VMManager::ApplySettings();
		ProbeLog("PS1 compatibility profile: full BIOS boot; exact SMC checks; byte-copy fusion and VTLB register caches OFF; WaitLoop=upstream; IntcStat/fastCDVD/MTVU OFF; EE rate=0 skip=0\n");
	}
	boot.filename = s_selected_game;
	ProbeLog("Session archive: platform marker saved=%d platform=%s\n",
		PS4SessionLogs::MarkGame(platform, s_profile.serial) ? 1 : 0,
		platform == GamePlatform::PS1 ? "PS1" : platform == GamePlatform::PS2 ? "PS2" : "Other");
	PS4Telemetry::GameSelect(boot.filename.c_str(),
		platform == GamePlatform::PS1 ? "PS1" : platform == GamePlatform::PS2 ? "PS2" : "Other");
	PS4Telemetry::Stage(boot.filename.empty() ? "game-bios" : "game-selected");
	if (s_use_vulkan_selector)
		PS4GameMenu::ShowLoading(24, AutotestLoadingText(boot.filename.empty() ? ForjaLang::T("Preparando la BIOS de la PS2...") :
			boot.filename == PS4Disc::DevicePath ? ForjaLang::T("Abriendo el DVD...") : ForjaLang::T("Abriendo la imagen del juego...")));
	ProbeLog("Disc selection: library returned %s\n", boot.filename.empty() ? "BIOS (no disc)" : boot.filename.c_str());
	if (boot.filename.empty())
	{
		boot.source_type = CDVD_SourceType::NoDisc;
		ProbeLog("Disc selection: BIOS without a disc selected in menu.\n");
	}
	else
	{
		boot.source_type = boot.filename == PS4Disc::DevicePath ? CDVD_SourceType::Disc : CDVD_SourceType::Iso;
		ProbeLog("Disc selection: mounting %s\n", boot.filename.c_str());
	}
	boot.fast_boot = fast_boot || s_profile.parejo > 0; // 541 in the app: every console the same
	AutotestParejo(); // ditto
	ProbeLog("Fast boot: %s (PS1 always uses full BIOS boot; PS2 override: /data/ForjaSX2/vm-no-fast-boot)\n", fast_boot ? "enabled" : "disabled");
	Error error;
	if (s_use_vulkan_selector)
		PS4GameMenu::ShowLoading(45, AutotestLoadingText(ForjaLang::T("Iniciando la máquina virtual...")));
	// Compilation 67: line by line until the game's first heartbeat, so a start that dies keeps its last step (a friend's PS4:
	// the lines of its audio's opening stayed in the queue).
	PS4ProbeLogger::SetDirect(true);
	s_log_direct_boot = true;
	ProbeLog("PS4 log: line by line while the game starts\n");
	ProbeLog("STAGE: VMManager::Initialize\n");
	PS4Telemetry::Stage("vm-init");
	const auto result = VMManager::Initialize(boot, &error);
	if (result == VMBootResult::StartupSuccess)
	{
		if (s_use_vulkan_selector)
			PS4GameMenu::ShowLoading(92, AutotestLoadingText(ForjaLang::T("Encendiendo la PlayStation 2...")));
		ProbeLog("VM runtime Fastmem=%s (after initial VTLB mappings)\n",
			EmuConfig.Cpu.Recompiler.EnableFastmem ? "on" : "off");
		ProbeLog("VM initialized: executing BIOS; no probe MMIO shadows\n");
		PS4Telemetry::Stage("vm-running");
		// 564 in the app: the library doesn't read a DVD's serial, so its profile comes later (UpdateGameProfile); the multitap has to be in
		// before the game looks for it.
		if (const u32 crc = VMManager::GetDiscCRC(); !s_ps1_game && crc != 0 && crc != s_profile.crc)
		{
			const auto profile = ForjaGameProfile::Load(VMManager::GetDiscSerial(), crc);
			if (ForjaParejo::On()) // 568 in the app: UpdateGameProfile doesn't come in "Parejo": a DVD would play without what an ISO of it has
			{
				ApplyGameProfile(profile);
				VMManager::Internal::ClearCPUExecutionCaches(); // 569: the BIOS's first blocks were made without it
				RepinWorkersForProfile();
			}
			s_profile.multitap = profile.multitap;
			s_profile.multitap_port = profile.multitap_port;
			if (const int multitap = ChooseMultitap(); multitap != s_multitap)
				ChangeMultitap(multitap);
		}
		ForjaParejo::Acuerdo agreement = ForjaParejo::Empezar(); // 568 in the app: with this console's settings, BIOS and disc already the game's
		// (AI-assisted) A DS4 has no dedicated analog-mode switch; start the emulated DS2 in analog mode.
		Pad::SetControllerState(0, PadDualshock2::Inputs::PAD_ANALOG, 1.0f);
		Pad::SetControllerState(0, PadDualshock2::Inputs::PAD_ANALOG, 0.0f);
		Pad::SetControllerState(1, PadDualshock2::Inputs::PAD_ANALOG, 1.0f); // the second player's too (compilation 43)
		Pad::SetControllerState(1, PadDualshock2::Inputs::PAD_ANALOG, 0.0f);
		s_multitap = (EmuConfig.Pad.MultitapPort0_Enabled ? 1 : 0) | (EmuConfig.Pad.MultitapPort1_Enabled ? 2 : 0); // 563: the lab's keys too
		AnalogForOtherPlaces();
		ProbeLog("Controller: DualShock 2 analog mode enabled; both sticks and analog triggers forwarded.\n");
		LoadStickSensitivity();
		s_verbose_diag = access("/data/ForjaSX2/vm-verbose-log", F_OK) == 0;
		// 150 in the app: the EE counters (OrbisEEDiag.h) while /data/ForjaSX2/vm-eediag is there, read at each game's start.
		// 240 in the app: /data/ForjaSX2/vm-ee-nucleo, the light one: the PS2 kernel's calls (by number), the interrupts and the events,
		// without counting the VIF1's codes (that turns the VIF1's fast paths off: vm-eediag's EE is not the EE that runs).
		OrbisEEDiag::on.store(ForjaParejo::Marca("/data/ForjaSX2/vm-eediag") ? 1 : ForjaParejo::Marca("/data/ForjaSX2/vm-ee-nucleo") ? 2 : 0,
			std::memory_order_relaxed);
		ProbeLog("EE diag (150): %s\n", OrbisEEDiag::on.load(std::memory_order_relaxed) == 1 ? "on (vm-eediag): the EE diag lines every 5 s" :
			OrbisEEDiag::on.load(std::memory_order_relaxed) == 2 ? "light (vm-ee-nucleo, 240): kernel calls, interrupts and events every 5 s" : "off");
		ProbeLog("Verbose diagnostics: %s (single marker /data/ForjaSX2/vm-verbose-log forces 1s heartbeat, TimedWaitGS, and GS/EE hotspot sampling)\n",
			s_verbose_diag ? "ENABLED" : "disabled");
		s_run_timer.Reset();
		// Forja SX2: the video mode's and the profile's clocks count from this game's start too. Kept from the previous
		// game, a movie in the next one went unnoticed for as long as the previous one had run.
		s_video_active = false;
		s_video_busy_checks = 0;
		s_video_last_check = 0.0;
		s_video_last_busy = -100.0;
		s_video_since = 0.0;
		s_video_last_off = -100.0; // compilation 87
		s_video_flapping = false;
		s_video_last_decodes = g_forja_ipu_decodes;
		s_profile_last_check = 0.0;
		// Forja SX2 (compilation 37): the 50 Hz output's guard still here means a game at 50 Hz never closed normally in its
		// first 90 s (a TV that showed nothing, the app closed from the PS button): this console keeps the system's rate.
		if (access("/data/ForjaSX2/salida-50hz-en-prueba", F_OK) == 0)
		{
			unlink("/data/ForjaSX2/salida-50hz-en-prueba");
			if (std::FILE* marker = std::fopen("/data/ForjaSX2/vm-sin-50hz", "w"))
				std::fclose(marker);
			ProbeLog("Output rate: the last game at 50 Hz did not close normally; vm-sin-50hz written\n");
		}
		s_output_50hz_enabled = access("/data/ForjaSX2/vm-sin-50hz", F_OK) != 0;
		s_output_last_check = 0.0;
		s_output_pal_since = -1.0;
		PS4Port::g_output_hz_request.store(0, std::memory_order_relaxed);
		ProbeLog("Output rate: 50 Hz for PAL games %s (/data/ForjaSX2/vm-sin-50hz turns it off)\n", s_output_50hz_enabled ? "on" : "off");
		const bool hotspot_marker = access("/data/ForjaSX2/vm-ee-hotspots", F_OK) == 0 && access("/data/ForjaSX2/vm-no-ee-hotspots", F_OK) != 0;
		PS4EEHotspots::Reset(hotspot_marker || s_verbose_diag);
		ProbeLog("EE hotspots: %s; event and IPU-call frequencies, not CPU-time shares (disable with /data/ForjaSX2/vm-no-ee-hotspots)\n",
			PS4EEHotspots::enabled ? "enabled" : "disabled");
#if defined(PCSX2_PS4_VM_EE_BLOCK_PROFILE)
		PS4EEHotspots::ResetBlockSampling(true);
		ProbeLog("EE JIT block sampling: enabled by diagnostic build; randomized interval 2048-4095 block entries\n");
#else
		PS4EEHotspots::ResetBlockSampling(hotspot_marker || s_verbose_diag);
		ProbeLog("EE JIT block sampling: %s\n", (hotspot_marker || s_verbose_diag) ? "enabled (verbose forces on)" : "disabled in performance build");
#endif
		PS4EEEventProfile::s_sampling = {};
		// (AI-assisted) Keep deep profiling opt-in: PS1 can reach over a million
		// event polls per second. Normal FPS/CPU metrics and heartbeat stay active.
		const bool performance_profile = access("/data/ForjaSX2/vm-profile-perf", F_OK) == 0 &&
		                                 access("/data/ForjaSX2/vm-no-perf-profile", F_OK) != 0;
		PS4WorkerProfile::enabled.store(performance_profile, std::memory_order_relaxed);
		PS4EEEventProfile::s_sampling.enabled = ((performance_profile || access("/data/ForjaSX2/vm-profile-ee", F_OK) == 0) && access("/data/ForjaSX2/vm-no-ee-profile", F_OK) != 0) || s_verbose_diag;
		s_ee_profile_marker = PS4EEEventProfile::s_sampling.enabled; // compilation 66: otherwise on only in movies (ForjaVideoMeter)
		PS4EEEventProfile::s_compact.store(false, std::memory_order_relaxed);
		PS4EEEventProfile::s_sampling.gaps_only = false;
		PS4EEEventProfile::s_sampling.gap_observer = PS4EEEventProfile::RecordGap;
		ProbeLog("Performance diagnosis: workers=%d EE_phases=%d sample_ratio=1/1024; opt-in with /data/ForjaSX2/vm-profile-perf\n",
			performance_profile ? 1 : 0, PS4EEEventProfile::s_sampling.enabled ? 1 : 0);
		// (AI-assisted) Verbose also forces GS profiling on. Needs proper testing on console overhead.
		PS4GSProfile::enabled = (access("/data/ForjaSX2/vm-profile-gs", F_OK) == 0 && access("/data/ForjaSX2/vm-no-gs-profile", F_OK) != 0) || s_verbose_diag;
		ProbeLog("GS profiling: %s (verbose forces 1/64 sampling when vm-verbose-log present)\n",
			PS4GSProfile::enabled ? "enabled" : "disabled");
		s_host_poll_gate.Reset();
		ProbeLog("Host clock gate runtime: max_calls=%u cycle_interval=%u input_interval_ms=10\n",
			s_host_poll_gate.GetMaxCalls(), s_host_poll_gate.GetCycleInterval());
		s_host_poll_calls = s_last_host_poll_calls = 0;
		s_host_clock_checks = s_last_host_clock_checks = 0;
		s_last_log = 0.0;
		s_last_pause_log = 0.0;
		s_last_input = -1.0;
		s_last_ee_cycle = cpuRegs.cycle;
		s_previous_host_buttons = 0;
		std::fill(std::begin(s_previous_pad_buttons), std::end(s_previous_pad_buttons), 0u);
		s_blocked_pad_buttons = ~u32{0}; // Consume any launcher button still held.
		s_menu_chord_latched = s_game_menu_open = false;
		s_game_menu_selection = 0;
		s_menu_touch_held = false;
		ProbeLog("Controller: OPTIONS=PS2 Start, touchpad=PS2 Select%s, emulator menu=%s\n",
			s_menu_button != 0 ? " (left half)" : "", s_menu_button == 0 ? "L3+R3" : s_menu_button == 1 ? "touchpad right half" :
			"L3+R3 or touchpad right half");
		bool start = !s_online || ((ForjaEnLinea::Ver().vuelvo || OnlineToPoint(agreement)) && OnlineToGame(agreement)); // 569 in the app: everybody has it open, and it's the same one
		if (start && s_online && ForjaEnLinea::Ver().vuelvo && !OnlineToTheRest()) // 676 in the app: into a match that is going on
		{
			start = false;
			WriteRoomReason(ForjaSala::PorQue(ForjaEnLinea::Ver()));
		}
		if (s_use_vulkan_selector)
		{
			PS4GameMenu::ShowLoading(100, ForjaLang::T("Listo"));
			if (!s_online)
				Threading::Sleep(50);
			PS4GameMenu::HideLoading();
		}
		if (start)
			VMManager::SetPaused(false);
		else
		{
			s_return_to_main_menu.store(!AutotestCurrentStep() || AutotestBootFailed("the room ended before the game"), std::memory_order_release);
			VMManager::SetState(VMState::Stopping);
		}
		while (VMManager::GetState() != VMState::Stopping && VMManager::GetState() != VMState::Shutdown)
		{
			if (VMManager::GetState() == VMState::Paused)
			{
				if (s_online && OnlineStops(agreement)) // 675 in the app
					continue;
				// Keep reading menu controls while the EE is paused.
				s_host_poll_outside_ee = true; // 2026-12-22: the automatic test loads and stops only from here
				Achievements::IdleUpdate(); // 570 in the app: what was asked before the pause still arrives
				VMHostPoll();
				s_host_poll_outside_ee = false;
				Threading::Sleep(16);
			}
			else
			{
				VMManager::Execute();
			}
		}
		PS4EEEventProfile::s_sampling.enabled = false;
		PS4EEHotspots::Reset(false);
		PS4EEHotspots::ResetBlockSampling(false);
		PS4EEEventProfile::s_sampling.gap_pending = false;
		ForjaSessionWrite(true); // Forja 1.06: the summary's last version, before the VM goes
		TimerGameEnds(); // 723 in the app
		const bool keeps = s_online && s_online_playing && ForjaVolver::Propia() && VMManager::GetState() != VMState::Shutdown; // 679 in the app; here it's Stopping, and for HasValidVM that is no game
		OnlineLeave(); // 569 in the app
		if (keeps) // the others are already told; the match stays as it is, for another day
		{
			PS4GameMenu::ShowLoading(50, ForjaLang::T("Guardando la partida en línea..."));
			ForjaAnimHalfRestore();
			if (u32 sum = 0; ForjaVolver::HacePunto(ForjaVolver::kPunto, FORJA_BUILD_NUMBER, false, sum).empty())
				ForjaVolver::DejaPartida();
			PS4GameMenu::HideLoading();
		}
		ForjaParejo::Cerrar(); // 541 in the app
		ProbeLog("STAGE: VMManager::Shutdown\n");
		PS4Telemetry::Stage("vm-shutdown");
		if (s_log_direct_boot) // compilation 67: a game closed before its first heartbeat
		{
			s_log_direct_boot = false;
			PS4ProbeLogger::SetDirect(false);
		}
		ForjaCodeAheadStore(true); // compilation 132
		ForjaSkipRemember(); // compilation 139
		g_forja_guard_mark[0] = '\0'; // compilation 131: the game is over; what happens from here on is not its fault
		ForjaIop::Salir("the game ends"); // 336 in the app
#if FORJA_PGO_ON == 2
		ForjaPgoWrite(VMManager::GetDiscSerial(), FORJA_BUILD_NUMBER); // 458 in the app, the build that counts (ForjaPgo.cpp)
#endif
		VMManager::Shutdown(false);
		ForjaVolver::EsperaTarjeta(); // 677 in the app
		if (!ForjaParejo::g_tarjeta.empty()) // 653 in the app: the host's copy is closed: what was saved goes to its card
			ForjaSala::DevuelveTarjeta();
		// Forja SX2 (compilation 37): a normal end: the 50 Hz output worked or was never asked for.
		PS4Port::g_output_hz_request.store(0, std::memory_order_relaxed);
		unlink("/data/ForjaSX2/salida-50hz-en-prueba");
	}
	else
	{
		if (s_use_vulkan_selector)
			PS4GameMenu::HideLoading();
		ProbeLog("VM initialization failed: %s\n", error.GetDescription().c_str());
		OnlineLeave(); // 569 in the app
		s_log_direct_boot = false; // compilation 67
		PS4ProbeLogger::SetDirect(false);
		PS4Telemetry::Stage("vm-init-failed");
		// Compilation 59: the library that opens again (a new process) says why, from this file (GameMenu.cpp). Until now a game
		// that could not start, most often for want of a PS2 BIOS, just went back to the library without a word.
		if (std::FILE* reason = std::fopen("/data/ForjaSX2/ultimo-error.txt", "w"))
		{
			std::fprintf(reason, "%s\n", error.GetDescription().c_str());
			std::fclose(reason);
		}
		// A failed mount is not an exit request. Reuse the clean-process return
		// path, since Initialize may already have shut down the shared GS device.
		s_return_to_main_menu.store(true, std::memory_order_release);
		// 2026-12-22: a step of the automatic test writes why and goes on (or the app closes after the plan's last one).
		if (AutotestCurrentStep())
			s_return_to_main_menu.store(AutotestBootFailed(error.GetDescription()), std::memory_order_release);
	}
	VMManager::Internal::CPUThreadShutdown();
	ProbeLog("VM lifecycle finished\n");
	return nullptr;
}

// Forja SX2: watchdog. Joseph once got a black screen on the way back to the library and the log just
// stopped, with nothing to say what was stuck. This low-priority helper looks every 2 s at two heartbeats:
// the library loop (GameMenu.cpp) while it is open, and GS vsyncs while a game runs. If one stands still
// for 8 s it logs once where the EE and IOP are and how the GS queue looks, so the next hang names itself.
std::atomic<u64> g_forja_menu_ticks{0};
std::atomic<bool> g_forja_menu_active{false};
// Forja SX2: GitHub Actions' run number (CMakeLists.txt); 0 for a local build.
#ifndef FORJA_BUILD_NUMBER
#define FORJA_BUILD_NUMBER 0
#endif
#ifndef FORJA_BUILD_CASA
#define FORJA_BUILD_CASA 0 // 2026-12-22: the lab channel is only in a build made on the PC (CMakeLists.txt)
#endif
#ifndef FORJA_VERSION_MAJOR
#define FORJA_VERSION_MAJOR 1
#define FORJA_VERSION_MINOR 0
#endif
extern std::atomic<u64> g_forja_gs_vsyncs; // ps4/core/GSRendererPS4.cpp

// Forja SX2 (compilation 69): the library is up (GameMenu.cpp): the log goes back to its queue, unless a game is starting.
void ForjaStartupLogDone()
{
	static bool s_done = false;
	if (s_done || s_log_direct_boot)
		return;
	s_done = true;
	PS4ProbeLogger::SetDirect(false);
	ProbeLog("PS4 log: back to its queue (the library is up)\n");
}

// Forja SX2 (compilation 67): the last game's start died while its sound opened (ps4/core/AudioStreamPS4.cpp,
// FORJA_AUDIO_TRIAL): the next mode, and the library says so (GameMenu.cpp reads ultimo-error.txt).
static void ForjaCheckAudioTrial()
{
	std::FILE* trial = std::fopen("/data/ForjaSX2/audio-en-prueba", "r");
	if (!trial)
		return;
	int mode = 0;
	if (std::fscanf(trial, "%d", &mode) != 1)
		mode = 0;
	std::fclose(trial);
	unlink("/data/ForjaSX2/audio-en-prueba");
	const int next = std::clamp(mode + 1, 1, 2);
	if (std::FILE* file = std::fopen("/data/ForjaSX2/audio-modo", "w"))
	{
		std::fprintf(file, "%d\n", next);
		std::fclose(file);
	}
	if (std::FILE* reason = std::fopen("/data/ForjaSX2/ultimo-error.txt", "w"))
	{
		std::fprintf(reason, "forja-audio-%d\n", next);
		std::fclose(reason);
	}
	ProbeLog("Audio trial: the last start died opening the sound in mode %d; audio-modo is now %d (%s)\n", mode, next,
		next == 1 ? "the simple opening" : "games without sound");
}

// 2026-12-22, the lab channel (ForjaLaboratorio.h). A clean start of the installed app, whose main() starts the ordered program.
// From any thread, with a game running too: the system ends this process as it does when the player closes the app.
static void LabRelaunch(const char* reason)
{
	ProbeLog("Lab channel: the app starts again (%s)\n", reason);
	ForjaLab::Note("compilacion %d: vuelve a arrancar (%s)", FORJA_BUILD_NUMBER, reason);
	if (g_forja_guard_mark[0])
		std::remove(g_forja_guard_mark); // the end is the lab's, not the game's fault
	if (s_log >= 0)
		fsync(s_log);
	sceSystemServiceLoadExec(ForjaLab::InstalledProgram, nullptr);
}

// ps4_crashlog.cpp, inside the signal's handler, with crash.log already written.
static void LabCrashRelaunch()
{
	sceSystemServiceLoadExec(ForjaLab::InstalledProgram, nullptr);
	sleep(10); // the system ends the process meanwhile; if it does not, the crash goes on as always
}
extern "C" void (*g_forja_crash_relaunch)();

// Every 2 s, on the watchdog's thread.
static void LabTick(unsigned seconds, bool library)
{
	if (!s_lab_channel)
		return;
	std::string text;
	if (access(ForjaLab::RestartPath, F_OK) == 0 && ForjaAutotest::ReadFile(ForjaLab::RestartPath, text, 256))
	{
		const bool now = ForjaAutotest::Trim(text) == "ya";
		if (now || library)
		{
			unlink(ForjaLab::RestartPath);
			LabRelaunch(now ? "reiniciar: ya" : "reiniciar, desde la biblioteca");
		}
	}
	// A step whose time is up but whose game does not get to its end (the EE spinning inside the emulator, 337 with VifHilo=1 in
	// Bully): HangWatch only counts while the game runs, and the step's end had already paused it.
	static unsigned s_ending = 0;
	if (s_autotest_phase == AUTOTEST_STOPPING || s_autotest_phase == AUTOTEST_ENDED)
	{
		s_ending += 2;
		if (s_ending == 46)
		{
			AutotestHung(s_ending); // writes it down and starts the app again, unless the step had its line already
			LabRelaunch("un paso no termina de cerrarse");
		}
	}
	else
		s_ending = 0;
	if (seconds == 60) // it lives: its tries start again
	{
		unlink(ForjaLab::TriesPath);
		ForjaLab::Note("compilacion %d: lleva un minuto viva", FORJA_BUILD_NUMBER);
	}
	if (seconds % 30 == 0)
	{
		ForjaLab::Order order;
		std::string why;
		if (ForjaLab::LoadOrder(order, why) && order.expires > 0 && !ForjaLab::Expired(order))
			sceSystemServicePowerTick();
	}
}

static void* ForjaWatchdog(void*)
{
	PS4ThreadAffinity::PinCurrentThreadToHelpers("watchdog");
	unsigned lab_seconds = 0;
	u64 last_menu = 0, last_vsyncs = 0;
	unsigned menu_still = 0, game_still = 0;
	bool menu_reported = false, game_reported = false;
	for (;;)
	{
		Threading::Sleep(2000);
		lab_seconds += 2;
		LabTick(lab_seconds, g_forja_menu_active.load(std::memory_order_relaxed));
		const u64 menu = g_forja_menu_ticks.load(std::memory_order_relaxed);
		if (g_forja_menu_active.load(std::memory_order_relaxed) && menu == last_menu)
		{
			if (++menu_still >= 4 && !menu_reported)
			{
				menu_reported = true;
				ProbeLog("Watchdog: the library loop has not turned for %u s (ticks=%llu, vsync queue=%d)\n",
					menu_still * 2, static_cast<unsigned long long>(menu), MTGS::GetCurrentVsyncQueueSize());
			}
		}
		else
		{
			menu_still = 0;
			menu_reported = false;
		}
		last_menu = menu;

		const u64 vsyncs = g_forja_gs_vsyncs.load(std::memory_order_relaxed);
		if (VMManager::GetState() == VMState::Running && !s_game_menu_open && vsyncs == last_vsyncs)
		{
			if (++game_still >= 4 && !game_reported)
			{
				game_reported = true;
				ProbeLog("Watchdog: no GS vsync for %u s while running: EE_PC=%08x IOP_PC=%08x EE_cycle=%u vsync queue=%d\n",
					game_still * 2, cpuRegs.pc, psxRegs.pc, static_cast<unsigned>(cpuRegs.cycle),
					MTGS::GetCurrentVsyncQueueSize());
			}
		}
		else
		{
			game_still = 0;
			game_reported = false;
		}
		last_vsyncs = vsyncs;
	}
	return nullptr;
}

static void StartForjaWatchdog()
{
	pthread_attr_t attr;
	if (pthread_attr_init(&attr) != 0)
		return;
	pthread_attr_setstacksize(&attr, 128 * 1024);
	pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
	pthread_t thread;
	const int result = pthread_create(&thread, &attr, ForjaWatchdog, nullptr);
	pthread_attr_destroy(&attr);
	ProbeLog("Watchdog: %s\n", result == 0 ? "started" : "could not start");
}

extern const char* g_forja_lab_shaders; // GSDevice.cpp (579 in the app)

int main()
{
	ForjaGameProfile::this_build = FORJA_BUILD_NUMBER; // 445 in the app
	std::snprintf(g_forja_guard_build, sizeof(g_forja_guard_build), " c%d", static_cast<int>(FORJA_BUILD_NUMBER)); // 446 in the app
	mkdir("/data/ForjaSX2", 0777);
	// 2026-12-22: the lab channel, before the logs: a build made on the PC with the lab's folder on the console starts the program the
	// PC ordered instead of this one (ForjaLaboratorio.h). LoadExec ends this process; still here 15 s later, it did not work.
	if (FORJA_BUILD_CASA != 0 && ForjaLab::FolderExists())
	{
		s_lab_channel = true;
		g_forja_lab_shaders = "/data/ForjaSX2/laboratorio/recursos/sombreadores";
		const std::string program = ForjaLab::ProgramToStart(FORJA_BUILD_NUMBER);
		if (!program.empty())
		{
			sceSysmoduleLoadModuleInternal(ORBIS_SYSMODULE_INTERNAL_SYSTEM_SERVICE);
			const int result = sceSystemServiceLoadExec(program.c_str(), nullptr);
			sleep(15);
			ForjaLab::Note("compilacion %d: LoadExec de %s devolvio %#x y no arranco; sigue esta", FORJA_BUILD_NUMBER, program.c_str(),
				static_cast<unsigned>(result));
		}
		unlink(ForjaLab::StepPath); // the last step's keys; AutotestPick writes the next one's
		g_forja_crash_relaunch = LabCrashRelaunch;
	}
	// (AI-assisted) Keep all runtime diagnostics together for FTP collection.
	mkdir("/data/ForjaSX2/logs", 0777);
	const int migrated_logs = MigrateLegacyLogs();
	const auto archived_logs = PS4SessionLogs::ArchivePrevious();
	// If archiving fails, append rather than destroying the remaining evidence.
	const int log_flags = O_WRONLY | O_CREAT | (archived_logs.error ? O_APPEND : O_TRUNC);
	// (AI-assisted) Redirect descriptors without reopening or altering libc FILE
	// objects. The GS diagnostics use ProbeLog directly; needs proper testing.
	const char* stream_paths[] = {"/data/ForjaSX2/logs/PCSX2-vm-stdout.log", "/data/ForjaSX2/logs/PCSX2-vm-stderr.log"};
	for (int stream = 0; stream < 2; stream++)
	{
		const int fd = open(stream_paths[stream], log_flags, 0666);
		if (fd >= 0)
		{
			if (fd != stream + 1)
			{
				dup2(fd, stream + 1);
				close(fd);
			}
		}
	}
	s_log = open("/data/ForjaSX2/logs/PCSX2-vm-boot.log", log_flags, 0666);
	s_verbose_diag = access("/data/ForjaSX2/vm-verbose-log", F_OK) == 0;
	const bool synchronous_log = access("/data/ForjaSX2/vm-sync-log", F_OK) == 0 || s_verbose_diag;
	const bool kernel_log = access("/data/ForjaSX2/vm-kernel-log", F_OK) == 0 || s_verbose_diag;
	const int log_thread_result = PS4ProbeLogger::Start(s_log, synchronous_log, kernel_log);
	// Compilation 69: line by line until the library is up (GameMenu.cpp, ForjaStartupLogDone): a start that dies before it
	// keeps its last step (the PS4s with firmware 9.00 that close at the loading picture, 2026-10-20).
	PS4ProbeLogger::SetDirect(true);
	// Live telemetry to PC debug server (reads /data/ForjaSX2/telemetry.conf). Needs proper testing.
	PS4Telemetry::SetBuild(FORJA_BUILD_NUMBER); // 233 in the app: in each hello, for a PC server opened late
	const bool telemetry_started = PS4Telemetry::Start();
	// Record entry before module loading, so a stalled re-launch still has a startup marker.
	// Compilation 121: and whether the build went through ThinLTO (ps4/vm/CMakeLists.txt, FORJA_LTO_ON).
#ifndef FORJA_LTO_ON
#define FORJA_LTO_ON 0
#endif
#ifndef FORJA_PGO_ON
#define FORJA_PGO_ON 0
#endif
	ProbeLog("Forja SX2 %d.%02d (base PS4SX2 1.00) BUILD: FORJASX2-%d.%02d compilacion=%d lto=%d pgo=%d\n", FORJA_VERSION_MAJOR,
		FORJA_VERSION_MINOR, FORJA_VERSION_MAJOR, FORJA_VERSION_MINOR, FORJA_BUILD_NUMBER, FORJA_LTO_ON, FORJA_PGO_ON);
	ProbeLog("Telemetry: start=%d\n", telemetry_started ? 1 : 0);
	ForjaApplyBase(); // compilation 146: after the log is up
	ForjaApplyNative147(); // 147 in the app: the PS2 CPU native for every game
	ForjaApplyPerfiles402();
	ForjaApplyNoTocar405();
	ForjaApplyPerfiles440();
	ForjaApplyDeinterlace149(); // 149 in the app: a game's measured deinterlace back
	ForjaApplyRespaldo150(); // 150 in the app: the CPU "native with a fallback" in every game
	// Compilation 78: whether this build sends the players' reports (ForjaReport.cpp), so a log says it without trying one.
	ProbeLog("Reports: %s\n", ForjaReport::HasChannel() ? "the reports channel is set (Reportar este juego sends to Forja's Discord)" :
															  "no reports channel in this build (reports are kept in /data/ForjaSX2/reportes)");
	PS4Telemetry::Stage("boot");
	ProbeLog("Telemetry: PC debug server target from /data/ForjaSX2/telemetry.conf (create with 'host=PC_IP port=19423')\n");
	ProbeLog("Log directory: /data/ForjaSX2/logs migrated=%d\n", migrated_logs);
	ProbeLog("Session archive: directory=%s moved=%d errno=%d history_files=%d (logs/sesiones, last %d sessions)\n",
		archived_logs.directory, archived_logs.moved, archived_logs.error, archived_logs.history, PS4SessionLogs::HISTORY_KEEP);
	ProbeLog("PS4 log startup: fd=%d synchronous_marker=%d kernel_mirror=%d thread_result=%d verbose=%d\n", s_log, synchronous_log, kernel_log, log_thread_result, s_verbose_diag ? 1 : 0);
	PS4ProbeLogger::LogStatus();
	StartForjaWatchdog();
	ForjaCheckAudioTrial(); // compilation 67
	ForjaSala::DevuelveTarjeta(false); // 653 in the app: a match that ended with the app closed
	PS4Telemetry::Stage("loading-modules");
	ProbeLog("STAGE: loading system modules\n");
	const int system_service_result = sceSysmoduleLoadModuleInternal(ORBIS_SYSMODULE_INTERNAL_SYSTEM_SERVICE);
	// (AI-assisted) Load VideoOut before the shared Vulkan menu/game device.
	const int video_out_result = sceSysmoduleLoadModuleInternal(ORBIS_SYSMODULE_INTERNAL_VIDEO_OUT);
	Log::SetHostOutputLevel(LOGLEVEL_DEV, ConsoleMessage);
	// (AI-assisted) v0.72 still queried the host clock 17–19k times/s in GoW FMV.
	// At the measured ~240M EE cycles/s, 131072 cycles span ~0.55 ms. The
	// call limit also allows progress without guest cycles; input latency on
	// much slower titles needs proper console testing. Paused VMs bypass this gate.
	// v0.86: 512/262144 halves that again and reduces per-event overhead in FMV.
	// v0.87: 1024/524288 halves Host_clock_checks again (FMV ~1.2k -> ~0.6k/s)
	// and benefits all games during busy loops. Needs proper testing on input latency and slow titles.
	// (AI-assisted) Fase 2: HostPollGate 1024/524288 -> 2048/1M. FMV loops hit VMHostPoll ~600k/s;
	// doubling the gate halves Host_clock_checks and CPU queue fences; input stays 100 Hz via 10ms throttle. Needs proper testing.
	const bool legacy_host_poll = access("/data/ForjaSX2/vm-legacy-host-poll", F_OK) == 0;
	const u32 host_poll_calls = legacy_host_poll ? 64 : 2048;
	const u32 host_poll_cycles = legacy_host_poll ? 32768 : 1048576;
	s_host_poll_gate = HostPollGate(host_poll_calls, host_poll_cycles);
	ProbeLog("Host clock gate: max_calls=%u cycle_interval=%u input_interval_ms=10 legacy_marker=%d\n",
		host_poll_calls, host_poll_cycles, legacy_host_poll);
	ProbeLog("Launch profile: PAID=0x3800000000000011 APP_TYPE=1 ATTRIBUTE=0 CATEGORY=gd\n");
	{
		// Compilation 69: the console's system software and Pro mode, for the reports from other firmwares (both calls exist in
		// 9.00 and earlier). The CPU mode is the package's: the six cores of every app since this compilation (ATTRIBUTE 0).
		OrbisKernelSwVersion sw{};
		sw.Size = sizeof(sw);
		const int sw_result = sceKernelGetSystemSwVersion(&sw);
		char version[sizeof(sw.VersionString) + 1] = {};
		if (sw_result == 0)
			std::memcpy(version, sw.VersionString, sizeof(sw.VersionString));
		s_console_system = version; // Forja 1.06
		ForjaLogros::Sistema(version); // 570 in the app
		s_console_neo = sceKernelIsNeoMode();
		s_console_has_neo = sceKernelHasNeoMode(); // compilation 87
		s_console_authentic_neo = sceKernelIsAuthenticNeo();
		ProbeLog("Console: system software '%s' (0x%08x, result %#x), Pro mode %d, Pro console %d/%d, CPU mode 6 (ATTRIBUTE 0)\n",
			version, sw_result == 0 ? sw.Version : 0u, static_cast<unsigned>(sw_result), sceKernelIsNeoMode(), s_console_has_neo,
			s_console_authentic_neo);
	}
	ProbeLog("Vulkan preflight: SystemService=%#x VideoOut=%#x\n", system_service_result, video_out_result);
	{
		MemorySettingsInterface folder_settings;
		ProbeLog("STAGE: emulator directories before launcher\n");
		PrepareEmulatorFolders(folder_settings);
	}
	// (AI-assisted) Never initialize RADV under the mini-app memory profile
	// observed in v0.49. This guard runs before CPUThreadInitialize or any GPU map.
	const size_t direct_memory = sceKernelGetDirectMemorySize();
	ProbeLog("Vulkan preflight: direct memory pool=%zu MiB\n", direct_memory / (1024 * 1024));
	if (direct_memory < 1024ULL * 1024 * 1024)
	{
		ProbeLog("Vulkan startup BLOCKED: application memory profile is too small; no GPU initialized\n");
		Log::SetHostOutputLevel(LOGLEVEL_NONE, nullptr);
		PS4ProbeLogger::Stop();
		if (s_log >= 0)
			fsync(s_log);
		sceSystemServiceLoadExec("exit", nullptr);
		return 1;
	}
	// Old one-shot files must not bypass the library after this package update.
	unlink("/data/ForjaSX2/vm-launch-request");
	unlink("/data/ForjaSX2/vm-launch-request.tmp");
	s_use_vulkan_selector = true;
	ProbeLog("STAGE: unified Vulkan library and VM; SDL/Piglet disabled\n");
	{
		// A new process must reopen both services and its own controller handle.
		sceSysmoduleLoadModuleInternal(ORBIS_SYSMODULE_INTERNAL_USER_SERVICE);
		sceSysmoduleLoadModuleInternal(ORBIS_SYSMODULE_INTERNAL_PAD);
		OrbisUserServiceUserId user = 0;
		int user_result = sceUserServiceGetInitialUser(&user);
		if (user_result != 0)
		{
			OrbisUserServiceInitializeParams params{};
			params.priority = ORBIS_KERNEL_PRIO_FIFO_LOWEST;
			const int init_result = sceUserServiceInitialize(&params);
			ProbeLog("Vulkan input: UserService init=%#x\n", init_result);
			user_result = sceUserServiceGetInitialUser(&user);
		}
		if (s_pad < 0)
		{
			const int pad_result = scePadInit();
			if (user_result == 0)
			{
				s_pad = scePadOpen(user, 0, 0, nullptr);
				s_pad1_user = user;
			}
			// user= is sceUserServiceGetInitialUser's result. 1.10: never the user's own number, this log goes with the players' reports.
			ProbeLog("Vulkan input: pad init=%#x user=%#x player1=%s handle=%d\n", pad_result, user_result, user_result == 0 ? "ok" : "none", s_pad);
		}
	}
	int rc = 0;
	s_return_to_main_menu.store(false, std::memory_order_release);
	pthread_attr_t attr;
	pthread_t cpu_thread;
	rc = pthread_attr_init(&attr);
	if (rc == 0)
	{
		// Forja SX2: 8 MiB (was 16), Linux's default and 4x upstream PCSX2's CPU thread (EMU_THREAD_STACK_SIZE). The
		// PS4 takes the whole stack out of its regular flexible memory when the thread starts.
		orbis_stage("before the CPU thread (8 MiB stack)");
		rc = pthread_attr_setstacksize(&attr, 8 * 1024 * 1024);
		if (rc == 0)
			rc = pthread_create(&cpu_thread, &attr, RunVM, nullptr);
		pthread_attr_destroy(&attr);
		if (rc == 0)
			pthread_join(cpu_thread, nullptr);
	}
	if (rc != 0)
		ProbeLog("CPU thread failed: %d\n", rc);
	if (s_room_begins) // 657 in the app: at the last moment, the others hear this console until now
		RoomSuspend();
	StopVibration(); // 695 in the app
	if (s_pad >= 0)
		scePadClose(s_pad);
	for (const OtherPad& other : s_other_pads)
		if (other.pad >= 0)
			scePadClose(other.pad);
	const bool relaunch_main_menu = rc == 0 && s_return_to_main_menu.load(std::memory_order_acquire);
	Log::SetHostOutputLevel(LOGLEVEL_NONE, nullptr);
	PS4Telemetry::Stage(relaunch_main_menu ? "exit-relaunch" : "exit");
	PS4Telemetry::Stop();
	PS4ProbeLogger::Stop();
	if (s_log >= 0)
	{
		fsync(s_log);
		close(s_log);
	}
	if (relaunch_main_menu)
	{
		// VM teardown closes Vulkan/VideoOut resources. Reinitializing them in the
		// same process was the source of the return-to-menu crash; ask the shell to
		// start a clean selector process instead.
		// Forja SX2 (2026-10-19): the library that starts knows it is the same session coming back from a game, so it does
		// not ask for the language again (GameMenu.cpp reads and deletes this).
		if (std::FILE* marker = std::fopen("/data/ForjaSX2/volver-biblioteca", "w"))
		{
			std::fprintf(marker, "%lld\n", static_cast<long long>(std::time(nullptr)));
			std::fclose(marker);
		}
		sceSystemServiceLoadExec("/app0/eboot.bin", nullptr);
	}
	sceSystemServiceLoadExec("exit", nullptr);
	// Forja SX2 (compilation 59): out without the static destructors. Returning from main ran them while the detached threads
	// (audio, SPU2 mix, the watchdogs) could still go on, and a lock on a mutex already destroyed throws std::system_error. The
	// logs are closed above; stdout and stderr (their own logs) are flushed.
	std::fflush(stdout);
	std::fflush(stderr);
	_exit(rc == 0 ? 0 : 1);
}
