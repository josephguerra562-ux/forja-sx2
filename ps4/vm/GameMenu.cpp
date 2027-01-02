// SPDX-License-Identifier: GPL-3.0+
// (AI-assisted) Uses the same Vulkan/ImGui presentation as the in-game HUD.
#include "GameMenu.h"
#include "ForjaLang.h"
#include "ForjaSettings.h"
#include "ForjaLibraryStyle.h" // compilation 143
#include "ForjaGameProfile.h" // compilation 146: a game's settings from the library
#include "ForjaImportar.h" // 565 in the app
#include "ForjaAcceso.h" // 665 in the app
#include "ForjaCpuPs2.h" // 628 in the app
#include "ForjaJugadores.h" // 569 in the app
#include "ForjaSala.h" // 569 in the app
#include "ForjaTarjeta.h" // 653 in the app
#include "ForjaReabrir.h" // 657 in the app
#include "UPnPPS4.h" // 656 in the app: ForjaNotify
#include "ForjaTeclado.h" // 630 in the app
#include "ForjaVozPS4.h" // 682 in the app
#include "ForjaVolverSala.h" // 675 in the app
#include "InGameMenuState.h"
#include "PhysicalDisc.h"
#include "DiscCopy.h"
#include "CoverDownload.h"
#include "ReleaseCheck.h"
#include "Config.h"
#include "GameDatabase.h"
#include "GameList.h"
#include "CDVD/IsoFileFormats.h"
#include "common/Error.h"
#include "common/Path.h"
#include "MTGS.h"
#include "GS/GS.h"
#include "GS/Renderers/Common/GSDevice.h"
#include "common/Threading.h"
#include "common/Timer.h"
#include "ps4/core/ThreadAffinityPS4.h"
#include "imgui.h"
#include "imgui_internal.h"
#include "stb_image.h"
#include <orbis/Pad.h>
#include <orbis/AudioOut.h>
#include <orbis/Sysmodule.h>
#include <orbis/SystemService.h>
#include <orbis/UserService.h>
#include <algorithm>
#include <atomic>
#include <bit>
#include <condition_variable>
#include <mutex>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cfloat>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <dirent.h>
#include <memory>
#include <pthread.h>
#include <sys/stat.h>
#include <unistd.h>
#include <utility>
#include <vector>

extern void ProbeLog(const char* format, ...);
extern bool g_forja_console_fast_cpu; // main.cpp: a Pro with Boost
extern void ForjaStartupLogDone(); // main.cpp (compilation 69): the log back to its queue once the library is up
// PlatformVM.cpp: a "STAGE:" line with the PS4's free flexible memory.
extern "C" void orbis_stage(const char* stage);
// Forja SX2 (languages): the fonts UIVM.cpp made, Chinese first and Japanese first.
extern ImFont* g_forja_language_fonts[2];
using ForjaLang::T;
using ForjaLang::TF;
// Forja SX2: the watchdog in main.cpp checks that the library loop keeps turning.
extern std::atomic<u64> g_forja_menu_ticks;
extern std::atomic<bool> g_forja_menu_active;
// Forja SX2: GitHub Actions' run number (CMakeLists.txt); 0 for a local build.
#ifndef FORJA_BUILD_NUMBER
#define FORJA_BUILD_NUMBER 0
#endif
#ifndef FORJA_VERSION_MAJOR
#define FORJA_VERSION_MAJOR 1
#define FORJA_VERSION_MINOR 0
#endif

// main.cpp (569 in the app): the PS4's keyboard over the library. Busy: open, or it has just closed (done: with something written).
bool ForjaKeyboardOpen(const char* title, const std::string& current, int kind = 0); // ForjaTeclado::Clase
bool g_from_room = false; // the game that the library starts now comes from a room
bool ForjaKeyboardBusy(std::string& text, bool& done);
unsigned ForjaLibraryButtons(); // the lab's hands over the library: what its script presses now

namespace PS4GameMenu
{
	// Forja SX2 (compilation 42, 44 for every row): the text of the rows whose values are names (the patches, the VU1 filter,
	// HD textures, the recommended settings, the discs), from the CPU thread (SetRowText) to the GS thread's render.
	namespace
	{
		std::mutex s_patch_text_mutex;
		std::string s_row_labels[ROW_COUNT];
		std::string s_row_descriptions[ROW_COUNT];
		std::string s_state_date; // compilation 58
	} // namespace

	void SetStateSlotDate(const std::string& date)
	{
		std::lock_guard lock(s_patch_text_mutex);
		s_state_date = date;
	}

	void SetRowText(unsigned row, const std::string& label, const std::string& description)
	{
		if (row >= ROW_COUNT)
			return;
		std::lock_guard lock(s_patch_text_mutex);
		s_row_labels[row] = label;
		s_row_descriptions[row] = description;
	}

	void SetPatchMenuText(const std::string& label, const std::string& description)
	{
		SetRowText(ROW_PATCH, label, description);
	}

	namespace
	{
		constexpr const char* Directory = "/data/ForjaSX2/roms";
		constexpr const char* CoversDirectory = "/data/ForjaSX2/covers";
		constexpr const char* FavoritesFile = "/data/ForjaSX2/favorites.txt";
		constexpr const char* RecentFile = "/data/ForjaSX2/recent.txt";
		constexpr const char* UiAssetsDirectory = "/app0/resources/ui";
		constexpr const char* IntroDirectory = "/app0/resources/intro";
		enum class LibraryView : unsigned
		{
			Library,
			Disc,
			Recent,
			Favorites,
			Online, // 569 in the app: a room for the games of two or more in one console
			// Compilation 97 (Joseph: "estamos acumulando muchas configuraciones"): the Settings page became three.
			Storage,
			GameSettings,
			EmulatorSettings,
			Styles, // compilation 143: Clásico / Nuevo and the color
		};
		constexpr unsigned LibraryViewCount = 9;
		constexpr bool IsSettingsView(LibraryView view)
		{
			return view == LibraryView::Storage || view == LibraryView::GameSettings || view == LibraryView::EmulatorSettings ||
			       view == LibraryView::Styles || view == LibraryView::Online;
		}
		struct CoverImage
		{
			std::string path;
			int width = 0;
			int height = 0;
			std::vector<unsigned char> pixels;
		};
		struct Item
		{
			std::string name;
			std::string path;
			std::shared_ptr<CoverImage> cover;
			bool favorite = false;
			std::string serial;
			GamePlatform platform = GamePlatform::Unknown;
			u32 crc = 0; // 569 in the app: its program's
		};
		struct CoverTexture
		{
			std::shared_ptr<CoverImage> source;
			ImTextureData* texture = nullptr;
		};
		struct DiscProbe
		{
			pthread_t thread{};
			bool active = false;
			std::atomic<bool> done{false};
			std::unique_ptr<PS4Disc::Reader> reader;
			std::string error;
			// 703 in the app: it waits for a disc to be put in and for the drive to get ready, until Stop().
			std::atomic<bool> stop{false};
			std::atomic<PS4Disc::Waiting> waiting{PS4Disc::Waiting::Reading};
			bool another = false; // 705 in the app: it waits for the disc that's no use to be changed
			void Stop() { stop.store(true, std::memory_order_relaxed); }
			bool WaitsForAnother() const { return active && waiting.load(std::memory_order_relaxed) == PS4Disc::Waiting::Another; }
			bool Start(bool for_another = false)
			{
				if (active) return false;
				reader.reset();
				error.clear();
				done.store(false, std::memory_order_relaxed);
				stop.store(false, std::memory_order_relaxed);
				another = for_another;
				waiting.store(another ? PS4Disc::Waiting::Another : PS4Disc::Waiting::Reading, std::memory_order_relaxed);
				const int result = pthread_create(&thread, nullptr, [](void* context) -> void* {
					auto* probe = static_cast<DiscProbe*>(context);
					probe->reader = PS4Disc::Reader::Open(probe->error, &probe->stop, &probe->waiting, probe->another);
					probe->done.store(true, std::memory_order_release);
					return nullptr;
				}, this);
				active = result == 0;
				if (!active) error = T("No se pudo iniciar la detección del disco.");
				return active;
			}
			bool Collect()
			{
				if (!active || !done.load(std::memory_order_acquire)) return false;
				pthread_join(thread, nullptr);
				active = false;
				return true;
			}
			~DiscProbe() { Stop(); if (active) pthread_join(thread, nullptr); }
		};
		struct UiImage
		{
			std::string name;
			std::shared_ptr<CoverImage> source;
		};
		// Only accessed by GS callbacks. The CPU owns a separate list for selection.
		std::vector<Item> s_items;
		size_t s_selected = 0;
		bool s_visible = false;
		bool s_connected = false;
		bool s_sidebar_focused = false;
		bool s_exit_dialog_visible = false;
		bool s_exit_confirm = false;
		// Forja SX2: the updater's question (ReleaseCheck.cpp), drawn like the exit dialog. GS thread.
		bool s_update_dialog_visible = false;
		bool s_update_confirm = true;
		// CPU thread: asked once per app run when a newer build shows up; OPTIONS asks again.
		bool s_update_asked = false;
		LibraryView s_library_view = LibraryView::Library;
		// Forja SX2: the Settings page. The CPU thread owns the values; the GS thread draws this copy.
		ForjaSettings::Values s_settings_gs;
		unsigned s_settings_row_gs = 0;
		// The Settings page's rows, in their order on the page (compilation 53: the menu's button; 2026-10-19: the language,
		// first, and whether to ask for it at every start).
		enum SettingRow : unsigned
		{
			SET_LANGUAGE,
			SET_ASK_LANGUAGE,
			SET_GAMES_FOLDER,
			SET_EE_RATE,
			SET_CPU_AUTO,
			SET_UPSCALE,
			SET_ASPECT,
			SET_OVERLAY,
			SET_STICK,
			SET_FAST_CDVD,
			SET_FAST_BOOT,
			SET_READBACK,
			SET_VIDEO_MODE,
			SET_FRAME_GEN,
			SET_MENU_BUTTON,
			SET_GAMES_SOURCE, // compilation 98
			SET_INTERNAL_GAMES, // compilation 97: these three only show a number
			SET_FOLDER_GAMES,
			SET_USB_DRIVES,
			SET_STYLE, // compilation 143
			SET_COLOR,
			SET_GAME_LANGUAGE, // 557 in the app
			SET_IMPORT_SAVE, // 565 in the app
			SET_ONLINE_CREATE, // 569 in the app
			SET_ONLINE_JOIN,
			SET_ACHIEVEMENTS, // 570 in the app
			SET_ONLINE_OPEN, // 2026-12-29
			SET_ONLINE_NAME,
			SET_DPAD_STICK, // 627 in the app
			SET_ONLINE_NOTICE, // 646 in the app
			SET_ONLINE_BACK, // 675 in the app: to the match that was cut
			SET_ONLINE_SAVED, // 679: with the match of another day
			SET_VIBRATION, // 695 in the app
			SET_BIOS_PLAY, // 702 in the app: with more than one BIOS in the folder, the one of the games
			SET_BIOS_ROOMS, // and the one of the rooms that this player makes
			SettingsRows
		};

		// Compilation 97: which settings each of the three pages has, in their order on the page. The ones that apply to the games
		// have a page of their own; a page's cursor (settings_row) is an index into these.
		constexpr SettingRow StorageRows[] = {SET_GAMES_SOURCE, SET_GAMES_FOLDER, SET_INTERNAL_GAMES, SET_FOLDER_GAMES, SET_USB_DRIVES,
			SET_IMPORT_SAVE};
		// Compilation 146: fast disc loads, the GPU's readbacks without waiting and the video mode are fixed for every game, and frame
		// generation is each game's (Options on the library, or L3+R3): off this page.
		constexpr SettingRow GameSettingsRows[] = {SET_EE_RATE, SET_CPU_AUTO, SET_UPSCALE, SET_ASPECT, SET_GAME_LANGUAGE};
		constexpr SettingRow EmulatorSettingsRows[] = {SET_LANGUAGE, SET_ASK_LANGUAGE, SET_FAST_BOOT, SET_MENU_BUTTON, SET_OVERLAY, SET_STICK, SET_DPAD_STICK, SET_VIBRATION};
		constexpr SettingRow StylesRows[] = {SET_STYLE, SET_COLOR}; // compilation 143
		constexpr SettingRow OnlineRows[] = {SET_ONLINE_OPEN, SET_ONLINE_CREATE, SET_ONLINE_JOIN, SET_ONLINE_NOTICE, SET_ONLINE_NAME, SET_ACHIEVEMENTS}; // 569 in the app; 570; 646

		// 675, 679 in the app: these two go first, and only when there's such a match. Bit 0, one to come back to; bit 1, one of this console's.
		std::atomic<unsigned> s_online_more{0};
		std::atomic<unsigned> s_bios_rows{0}; // 702 in the app: 1 with more than one BIOS, and then those two rows are there, the last ones
		SettingRow OnlineRow(unsigned index)
		{
			const unsigned more = s_online_more.load(std::memory_order_relaxed);
			if ((more & 1) && index-- == 0)
				return SET_ONLINE_BACK;
			if ((more & 2) && index-- == 0)
				return SET_ONLINE_SAVED;
			if (index >= std::size(OnlineRows) && s_bios_rows.load(std::memory_order_relaxed))
				return SET_BIOS_ROOMS;
			return OnlineRows[std::min<size_t>(index, std::size(OnlineRows) - 1)];
		}

		unsigned PageRowCount(LibraryView view)
		{
			return view == LibraryView::Storage ? static_cast<unsigned>(std::size(StorageRows)) :
			       view == LibraryView::GameSettings ? static_cast<unsigned>(std::size(GameSettingsRows)) :
			       view == LibraryView::Styles ? static_cast<unsigned>(std::size(StylesRows)) :
			       view == LibraryView::Online ? static_cast<unsigned>(std::size(OnlineRows) + std::popcount(s_online_more.load(std::memory_order_relaxed)) + s_bios_rows.load(std::memory_order_relaxed)) :
			                                     static_cast<unsigned>(std::size(EmulatorSettingsRows) + s_bios_rows.load(std::memory_order_relaxed));
		}

		SettingRow PageRow(LibraryView view, unsigned index)
		{
			if (view == LibraryView::Online)
				return OnlineRow(index);
			if (view == LibraryView::EmulatorSettings && index >= std::size(EmulatorSettingsRows) && s_bios_rows.load(std::memory_order_relaxed))
				return SET_BIOS_PLAY;
			const SettingRow* const rows = view == LibraryView::Storage ? StorageRows : view == LibraryView::GameSettings ? GameSettingsRows :
			                               view == LibraryView::Styles ? StylesRows : EmulatorSettingsRows;
			return rows[std::min(index, PageRowCount(view) - 1)];
		}

		std::string s_account_gs; // 570 in the app: the RetroAchievements user, for its row (GS thread's copy)
		std::string s_online_name_gs; // the same, of the name in the open rooms
		std::string s_back_gs, s_saved_gs, s_saved_help_gs; // 675, 679: who with
		struct BiosFile // 702 in the app
		{
			std::string file, name;
		};
		std::vector<BiosFile> s_bios_gs; // the player's, the first one is the one that is used with nothing chosen
		// Of the GS thread's copies. Null: to be asked when the room is made, or the one of playing.
		const BiosFile* ChosenBios(unsigned row)
		{
			const char* const chosen = row == SET_BIOS_ROOMS ? s_settings_gs.bios_rooms : s_settings_gs.bios_play;
			for (const BiosFile& one : s_bios_gs)
				if (one.file == chosen)
					return &one;
			return row == SET_BIOS_ROOMS || s_bios_gs.empty() ? nullptr : &s_bios_gs[0];
		}

		// What the Storage page shows (GS thread's copy).
		unsigned s_storage_internal_gs = 0, s_storage_folder_gs = 0, s_storage_usb_gs = 0;

		const char* SettingLabel(unsigned row)
		{
			static constexpr const char* labels[SettingsRows] = {N_("Idioma"), N_("Preguntar el idioma al iniciar"),
				N_("Carpeta de juegos"), N_("Velocidad del CPU de la PS2"), N_("CPU automático"), N_("Resolución interna"), N_("Relación de aspecto"),
				N_("Contador de FPS al jugar"), N_("Sensibilidad de la palanca"), N_("Cargas rápidas del disco"),
				N_("Saltar el logo de la PS2"), N_("Lecturas de la gráfica (readbacks)"), N_("Modo video automático"),
				N_("Generación de cuadros (30 a 60 FPS)"), N_("Botón del menú del emulador"), N_("Qué juegos mostrar"), N_("Juegos en la memoria interna"), N_("Juegos en la carpeta elegida"),
				N_("Memorias USB conectadas"), N_("Diseño de la biblioteca"), N_("Color de la biblioteca"), N_("Idioma de los juegos"),
				N_("Importar una partida"), N_("Crear una sala"), N_("Entrar con un código"), N_("Logros (RetroAchievements)"),
				N_("Salas abiertas"), N_("Tu nombre en línea"), N_("Cruceta y palanca cambiadas"), N_("Avisos de salas nuevas"),
				N_("Volver a la partida"), N_("Seguir la partida"), N_("Vibración del mando"),
				N_("BIOS para jugar"), N_("BIOS de tus salas")};
			if (row == SET_ONLINE_SAVED && !s_saved_gs.empty())
				return s_saved_gs.c_str();
			return T(labels[std::min(row, SettingsRows - 1)]);
		}

		const char* SettingHelp(unsigned row)
		{
			static constexpr const char* help[SettingsRows] = {
				N_("El idioma de todo el emulador. X abre la lista de idiomas"),
				N_("Sí: la lista de idiomas sale cada vez que abres Forja SX2"),
				N_("Otra carpeta con juegos, por ejemplo en una memoria USB. X para elegirla"),
				N_("100 % es la PS2 real y lo mejor para casi todos los juegos: el CPU automático lo baja solo en las escenas pesadas"),
				N_("Si subes el CPU de un juego y se pone lento, baja solo en las escenas pesadas, hasta este piso"),
				N_("1x es la de la PS2. En PS4 Pro aguanta 2x-4x en juegos ligeros"),
				N_("Auto respeta lo que pide el juego"),
				N_("Muestra FPS y velocidad arriba a la derecha (se cambia también en L3+R3)"),
				N_("Qué tanto hay que empujar la palanca para llegar al tope. 133 % es como el PCSX2 de PC"),
				N_("Acorta las cargas. Algunos juegos se cuelgan con esto: si pasa, apágalo"),
				N_("Arranca directo el juego, sin la animación de la PS2"),
				N_("Si el juego se traba sin que el CPU esté al 100 %: prueba Sin esperar. Desactivadas puede romper efectos"),
				N_("En los videos del juego busca el CPU de la PS2 que da más cuadros (31 a 100 %) y lo devuelve al terminar"),
				N_("EXPERIMENTAL: un juego estable a 30 FPS se ve a 60 (la gráfica inventa el cuadro intermedio). +1 cuadro de retraso"),
				N_("Panel táctil: aprieta su mitad DERECHA. La izquierda sigue siendo el SELECT de la PS2"),
				N_("Todas: la memoria interna y la carpeta elegida. También puedes ver solo una de las dos"),
				N_("Los que están en /data/ForjaSX2/roms"),
				N_("Se leen desde ahí mismo, sin copiarlos a la PS4. No saques la memoria mientras juegas"),
				N_("Si no sale la tuya, conéctala de nuevo. Para juegos de más de 4 GB la memoria debe estar en exFAT"),
				N_("Original de Forja: cinco portadas por fila con su nombre debajo. Carrusel: el juego elegido grande en el centro y los demás girando a los lados"),
				N_("El color de las secciones y del juego elegido, en los dos diseños"),
				N_("Los juegos con varios idiomas (casi todos los PAL) lo toman de la PS2. Aquí lo eliges con cualquier BIOS"),
				N_("Pasa a la memory card una partida bajada o de otra consola, desde una memoria USB. X para elegirla"),
				N_("Juega con amigos, cada uno en su casa, los juegos de dos o más en una misma consola: pelea, carreras, cooperativo. Tú eliges el juego"),
				N_("Escribe el código que te pasó tu amigo. Todos necesitan esta versión de Forja, la misma BIOS y la misma copia del juego"),
				N_("Gana logros en los juegos de PS2 con tu cuenta gratis de retroachievements.org. X para entrar"),
				N_("Las salas que otros abrieron para todos: qué juego piden, cuántos faltan y si puedes entrar. Con X entras, sin código"),
				N_("Como te ven los que no conoces. Tu usuario de la PS4 no se muestra en las salas abiertas. X para cambiarlo"),
				N_("En todos los juegos, la cruceta mueve como la palanca izquierda y la palanca hace de cruceta. Para uno solo: L3+R3 al jugar"),
				N_("Te avisa cuando alguien abre una sala de un juego que tienes, en la biblioteca o jugando. Con Forja cerrado no llega nada"),
				N_("Te desconectaste de esa partida. X: el juego se abre y entras justo por donde van los demás"),
				N_("X: crea la sala otra vez y todos siguen desde donde la dejaron, con tu memory card. Pásales el código"),
				N_("En todos los juegos, con qué fuerza vibra el mando cuando el juego lo pide. Para uno solo: L3+R3 al jugar"),
				N_("La PS2 con la que abren los juegos. Tus partidas guardadas sirven con cualquiera"),
				N_("La que usan las salas que creas: todos los que entren necesitan esa misma. En la sala de otro, Forja pone sola la que pide")};
			if (row == SET_ONLINE_SAVED && !s_saved_help_gs.empty())
				return s_saved_help_gs.c_str();
			if (row == SET_BIOS_PLAY || row == SET_BIOS_ROOMS) // 702 in the app: the file tells apart two of the same country
			{
				static std::string text;
				const BiosFile* const chosen = ChosenBios(row);
				text = (chosen ? chosen->file + "  ·  " : std::string()) + T(help[row]);
				return text.c_str();
			}
			return T(help[std::min(row, SettingsRows - 1)]);
		}

		// 557 in the app (Joseph, 2026-12-28: "según la BIOS ... que se pueda seleccionar el idioma antes de entrar al juego"): what a game with
		// several languages is told the PS2's is (CDVD.cpp, g_orbis_ps2_language), in the order the rows go through them; -1 is the BIOS's own.
		constexpr int GameLanguages[] = {-1, 3, 1, 2, 4, 5, 7, 6, 0};
		std::string GameLanguageName(int language)
		{
			static constexpr const char* names[] = {"日本語", "English", "Français", "Español", "Deutsch", "Italiano", "Nederlands", "Português"};
			return language >= 0 && language <= 7 ? names[language] : T("El de la BIOS");
		}
		int GameLanguageIndex(int language)
		{
			const int* const found = std::find(std::begin(GameLanguages), std::end(GameLanguages), language);
			return found == std::end(GameLanguages) ? 0 : static_cast<int>(found - std::begin(GameLanguages));
		}

		void SettingValue(const ForjaSettings::Values& v, unsigned row, char* out, size_t size)
		{
			static constexpr const char* ee_names[] = {"27 %", "31 %", "36 %", "50 %", "60 %", "75 %", N_("100 % (PS2 real)"), "130 %",
				"180 %", "300 %"};
			static constexpr const char* cpu_auto_names[] = {N_("No"), N_("Hasta 75 %"), N_("Hasta 60 %"), N_("Hasta 50 %"),
				N_("Hasta 36 %"), N_("Hasta 31 %"), N_("Hasta 27 %")};
			static constexpr const char* aspect_names[] = {N_("Estirar"), N_("Auto"), "4:3", "16:9", "10:7"};
			const auto yes_no = [](bool on) { return on ? T("Sí") : T("No"); };
			switch (row)
			{
				case SET_LANGUAGE: std::snprintf(out, size, "%s", ForjaLang::Languages[ForjaLang::Current()].name); break;
				case SET_ASK_LANGUAGE: std::snprintf(out, size, "%s", yes_no(v.ask_language)); break;
				case SET_GAMES_FOLDER: std::snprintf(out, size, "%s", v.games_folder[0] ? v.games_folder : T("Ninguna")); break;
				case SET_GAMES_SOURCE:
				{
					static constexpr const char* source_names[] = {N_("Todas"), N_("Solo la interna"), N_("Solo la carpeta elegida")};
					std::snprintf(out, size, "%s", T(source_names[std::clamp(v.games_source, 0, 2)]));
					break;
				}
				case SET_EE_RATE: std::snprintf(out, size, "%s", T(ee_names[std::clamp(v.ee_rate, -6, 3) + 6])); break;
				case SET_CPU_AUTO: std::snprintf(out, size, "%s", T(cpu_auto_names[-std::clamp(v.cpu_auto, -6, 0)])); break;
				case SET_UPSCALE: std::snprintf(out, size, v.upscale == 1 ? TF("%dx (nativa)") : "%dx", v.upscale); break;
				case SET_ASPECT: std::snprintf(out, size, "%s", T(aspect_names[std::clamp(v.aspect, 0, 4)])); break;
				case SET_OVERLAY: std::snprintf(out, size, "%s", yes_no(v.overlay)); break;
				case SET_STICK: std::snprintf(out, size, "%d %%", v.stick); break;
				case SET_DPAD_STICK: std::snprintf(out, size, "%s", yes_no(v.dpad_stick)); break; // 627 in the app
				case SET_VIBRATION: // 695 in the app
					if (v.vibration <= 0)
						std::snprintf(out, size, "%s", T("No"));
					else
						std::snprintf(out, size, "%d %%", v.vibration * 50);
					break;
				case SET_BIOS_PLAY: // 702 in the app
				case SET_BIOS_ROOMS:
				{
					const BiosFile* const chosen = ChosenBios(row);
					std::snprintf(out, size, "%s", chosen ? chosen->name.c_str() : std::strcmp(v.bios_rooms, ForjaSettings::SameBios) == 0 ? T("La de jugar") : T("Preguntar"));
					break;
				}
				case SET_FAST_CDVD: std::snprintf(out, size, "%s", yes_no(v.fast_cdvd)); break;
				case SET_FAST_BOOT: std::snprintf(out, size, "%s", yes_no(v.fast_boot)); break;
				case SET_READBACK:
				{
					static constexpr const char* readback_names[] = {N_("Precisas"), N_("Sin esperar (más rápido)"), N_("Desactivadas")};
					std::snprintf(out, size, "%s", T(readback_names[std::clamp(v.readback, 0, 2)]));
					break;
				}
				case SET_VIDEO_MODE: std::snprintf(out, size, "%s", yes_no(v.video_mode)); break;
				case SET_FRAME_GEN: std::snprintf(out, size, "%s", yes_no(v.frame_gen)); break;
				case SET_INTERNAL_GAMES: std::snprintf(out, size, "%u", s_storage_internal_gs); break;
				case SET_FOLDER_GAMES:
					if (v.games_folder[0])
						std::snprintf(out, size, "%u", s_storage_folder_gs);
					else
						std::snprintf(out, size, "%s", T("Ninguna"));
					break;
				case SET_USB_DRIVES: std::snprintf(out, size, "%u", s_storage_usb_gs); break;
				case SET_IMPORT_SAVE: std::snprintf(out, size, "%s", T("Elegir")); break;
				case SET_ONLINE_CREATE: std::snprintf(out, size, "%s", T("Elegir el juego")); break; // 569 in the app
				case SET_ONLINE_JOIN: std::snprintf(out, size, "%s", T("Escribirlo")); break;
				case SET_ACHIEVEMENTS: std::snprintf(out, size, "%s", s_account_gs.empty() ? T("Entrar") : s_account_gs.c_str()); break; // 570
				case SET_ONLINE_OPEN: std::snprintf(out, size, "%s", T("Ver la lista")); break;
				case SET_ONLINE_NAME: std::snprintf(out, size, "%s", s_online_name_gs.c_str()); break;
				case SET_ONLINE_BACK: std::snprintf(out, size, "%s", s_back_gs.c_str()); break; // 675
				case SET_ONLINE_SAVED: std::snprintf(out, size, "%s", T("Seguir")); break; // 679
				case SET_ONLINE_NOTICE: std::snprintf(out, size, "%s", ForjaSala::ConAvisos() ? T("Sí") : T("No")); break; // 646
				case SET_GAME_LANGUAGE: std::snprintf(out, size, "%s", GameLanguageName(v.game_language).c_str()); break;
				case SET_STYLE: // compilation 143
				{
					static constexpr const char* style_names[] = {N_("Original de Forja"), N_("Carrusel")}; // compilation 145
					std::snprintf(out, size, "%s", T(style_names[std::clamp(v.style, 0, 1)]));
					break;
				}
				case SET_COLOR:
				{
					static constexpr const char* color_names[] = {N_("Azul"), N_("Morado"), N_("Rojo"), N_("Verde"), N_("Naranja")};
					std::snprintf(out, size, "%s", T(color_names[std::clamp(v.color, 0, 4)]));
					break;
				}
				default:
				{
					static constexpr const char* menu_names[] = {"L3+R3", N_("Panel táctil (derecha)"), N_("Los dos")};
					std::snprintf(out, size, "%s", T(menu_names[std::clamp(v.menu_button, 0, 2)]));
					break;
				}
			}
		}

		// delta -1/+1 from Left/Right; X passes +1 with wrap so it cycles through the choices. The language row is Select()'s:
		// it loads the new language.
		void ChangeSetting(ForjaSettings::Values& v, unsigned row, int delta, bool wrap)
		{
			const auto step = [&](int value, int lo, int hi) {
				const int next = value + delta;
				if (wrap && next > hi)
					return lo;
				return std::clamp(next, lo, hi);
			};
			switch (row)
			{
				case SET_LANGUAGE: break;
				case SET_GAMES_SOURCE: v.games_source = step(v.games_source, 0, 2); break;
				case SET_GAMES_FOLDER:
				case SET_INTERNAL_GAMES:
				case SET_FOLDER_GAMES:
				case SET_USB_DRIVES:
				case SET_IMPORT_SAVE:
				case SET_ONLINE_CREATE:
				case SET_ONLINE_JOIN:
				case SET_ACHIEVEMENTS:
				case SET_ONLINE_OPEN:
				case SET_ONLINE_NOTICE:
				case SET_BIOS_PLAY: // change_setting's
				case SET_BIOS_ROOMS:
				case SET_ONLINE_NAME: break;
				case SET_ASK_LANGUAGE: v.ask_language = !v.ask_language; break;
				case SET_EE_RATE: v.ee_rate = step(v.ee_rate, -6, 1); break; // 219 in the app: up to 130 % (what PCSX2's database asks for some games)
				case SET_CPU_AUTO: v.cpu_auto = -step(-v.cpu_auto, 0, 6); break; // right: a lower floor
				case SET_UPSCALE: v.upscale = step(v.upscale, 1, 4); break;
				case SET_ASPECT: v.aspect = step(v.aspect, 0, 4); break;
				case SET_OVERLAY: v.overlay = !v.overlay; break;
				case SET_DPAD_STICK: v.dpad_stick = !v.dpad_stick; break; // 627 in the app
				case SET_VIBRATION: v.vibration = step(v.vibration, 0, 3); break; // 695 in the app
				case SET_STICK:
				{
					int index = 0;
					while (index + 1 < ForjaSettings::StickStepCount && ForjaSettings::StickSteps[index] < v.stick)
						++index;
					v.stick = ForjaSettings::StickSteps[step(index, 0, ForjaSettings::StickStepCount - 1)];
					break;
				}
				case SET_FAST_CDVD: v.fast_cdvd = !v.fast_cdvd; break;
				case SET_FAST_BOOT: v.fast_boot = !v.fast_boot; break;
				case SET_READBACK: v.readback = step(v.readback, 0, 2); break;
				case SET_VIDEO_MODE: v.video_mode = !v.video_mode; break;
				case SET_FRAME_GEN: v.frame_gen = !v.frame_gen; break;
				case SET_GAME_LANGUAGE:
					v.game_language = GameLanguages[step(GameLanguageIndex(v.game_language), 0, static_cast<int>(std::size(GameLanguages)) - 1)];
					break;
				case SET_STYLE: v.style = step(v.style, 0, 1); break; // compilation 143
				case SET_COLOR: v.color = step(v.color, 0, 4); break;
				default: v.menu_button = step(v.menu_button, 0, 2); break;
			}
		}

		void PublishSettings(const ForjaSettings::Values& values, unsigned row)
		{
			MTGS::RunOnGSThread([values, row]() {
				s_settings_gs = values;
				s_settings_row_gs = row;
			});
		}

		// Compilation 146 (Joseph, 2026-11-18: "si yo aplasto el botón de opciones, por juego puedo configurarlo antes de siquiera entrar
		// al mismo"): Options on a game opens its own settings, read from and written to its player profile (gamesettings/
		// <serial>_<crc>.ini, the same file L3+R3 writes), over its factory profile and the base. The GS thread draws this copy.
		constexpr unsigned GameDialogRows = 7; // 557: the language, first
		bool s_game_dialog_visible = false;
		bool s_game_dialog_shortcut = false; // 665 in the app
		unsigned s_game_dialog_focus = 0;
		std::string s_game_dialog_title, s_game_dialog_subtitle;
		std::string s_game_dialog_labels[GameDialogRows], s_game_dialog_values[GameDialogRows], s_game_dialog_helps[GameDialogRows];

		struct GameSetup
		{
			std::string name, serial;
			u32 crc = 0;
			bool own = false; // the player has a profile of their own for it
			int ee_rate = 0, cpu_auto = -5, gs_skip = 5, upscale = 1, frame_gen = 0; // 149 in the app: native with the automático as fallback
			int language = -2, language_general = -1; // 557: -2 is Settings', which is the other
			bool shortcut = false; // 665 in the app: it can have an icon on the home screen
			int cpu_auto_own_rate = 1; // 442: the automático once the player sets the PS2 CPU here (ForjaGameProfile.h, 440); 1: no change
		};
		constexpr int GameSkipChoices[] = {0, 5, 3, 4}; // No, Al vuelo, 1 de 2 rápido, 2 de 3
		bool HighCpu() // 628 in the app: main.cpp's HighCpuAllowed
		{
			return access("/data/ForjaSX2/vm-cpu-alta-no", F_OK) != 0;
		}

		GameSetup ReadGameSetup(const std::string& name, const std::string& path, const ForjaSettings::Values& base)
		{
			GameSetup g;
			g.name = name;
			g.ee_rate = base.ee_rate;
			g.cpu_auto = base.cpu_auto;
			g.upscale = base.upscale;
			g.language_general = base.game_language;
			g.shortcut = ForjaAcceso::Disponible();
			GameList::Entry entry;
			if (path.empty() || !GameList::PopulateEntryFromPath(path, &entry) || entry.serial.empty())
				return g;
			g.serial = entry.serial;
			std::transform(g.serial.begin(), g.serial.end(), g.serial.begin(), [](unsigned char ch) { return static_cast<char>(std::toupper(ch)); });
			g.crc = entry.crc;
			INISettingsInterface factory(ForjaGameProfile::FactoryPath(g.serial));
			factory.Load();
			INISettingsInterface player(ForjaGameProfile::PlayerPath(g.serial, g.crc));
			g.own = player.Load();
			const auto get_int = [&](const char* section, const char* key, int* out) {
				return player.GetIntValue(section, key, out) || factory.GetIntValue(section, key, out);
			};
			get_int("EmuCore/Speedhacks", "EECycleRate", &g.ee_rate);
			if (int fixed = 0; player.GetIntValue("Forja", "EEPorciento", &fixed)) // 628 in the app: 150 to 300 %
				g.ee_rate = ForjaCpuPs2::Paso(g.ee_rate, fixed);
			// 441 in the app: a factory "No" counts as main.cpp counts it: not on a slower console, nor with a PS2 CPU of the player's own in a
			// game whose factory profile regulates it another way.
			if (int factory_auto = 0, own_rate = 0, can = 0; !player.GetIntValue("Forja", "CpuAuto", &g.cpu_auto) &&
				factory.GetIntValue("Forja", "CpuAuto", &factory_auto))
			{
				const bool regulated = factory.GetIntValue("Forja", "EEPorcientoSiPuede", &can) &&
									   !player.GetIntValue("EmuCore/Speedhacks", "EECycleRate", &own_rate);
				if (factory_auto != 0 || (g_forja_console_fast_cpu && (regulated || can == 0)))
					g.cpu_auto = factory_auto;
				if (regulated)
					g.cpu_auto_own_rate = std::clamp(base.cpu_auto, -6, 0);
			}
			int skip = 5;
			if (get_int("Forja", "SaltarCuadros", &skip))
				g.gs_skip = skip == 1 ? 5 : skip;
			float upscale = 0.0f;
			if (player.GetFloatValue("EmuCore/GS", "upscale_multiplier", &upscale) || factory.GetFloatValue("EmuCore/GS", "upscale_multiplier", &upscale))
				g.upscale = static_cast<int>(upscale + 0.5f);
			get_int("Forja", "FrameGen", &g.frame_gen);
			if (get_int("Forja", "IdiomaJuego", &g.language))
				g.language = std::clamp(g.language, -1, 7);
			g.ee_rate = ForjaCpuPs2::Limitar(g.ee_rate, HighCpu()); // 219 in the app: 130 % too; 628: up to 300
			g.cpu_auto = std::clamp(g.cpu_auto, -6, 0);
			g.upscale = std::clamp(g.upscale, 1, 4);
			g.frame_gen = std::clamp(g.frame_gen, 0, 3);
			if (std::find(std::begin(GameSkipChoices), std::end(GameSkipChoices), g.gs_skip) == std::end(GameSkipChoices))
				g.gs_skip = 5;
			return g;
		}

		void PublishGameDialog(bool visible, const GameSetup& g, unsigned focus)
		{
			static constexpr const char* ee_names[] = {"27 %", "31 %", "36 %", "50 %", "60 %", "75 %", N_("100 % (PS2 real)"), "130 %", "150 %",
				"180 %", "200 %", "300 %"};
			static constexpr const char* cpu_auto_names[] = {N_("No"), N_("Hasta 75 %"), N_("Hasta 60 %"), N_("Hasta 50 %"), N_("Hasta 36 %"),
				N_("Hasta 31 %"), N_("Hasta 27 %")};
			static constexpr const char* skip_names[] = {N_("No"), N_("Al vuelo"), N_("1 de 2 rápido"), N_("2 de 3")};
			static constexpr const char* frame_gen_names[] = {N_("No"), N_("Sí"), N_("Fluido"), N_("30 fijos")};
			std::string labels[GameDialogRows] = {T("Idioma del juego"), T("Velocidad del CPU de la PS2"), T("CPU automático"), T("Saltar cuadros"),
				T("Resolución interna"), T("Generación de cuadros (30 a 60 FPS)"), T("Volver a lo de fábrica")};
			char upscale[32];
			std::snprintf(upscale, sizeof(upscale), g.upscale == 1 ? TF("%dx (nativa)") : "%dx", g.upscale);
			const int skip_index = static_cast<int>(std::find(std::begin(GameSkipChoices), std::end(GameSkipChoices), g.gs_skip) - std::begin(GameSkipChoices));
			std::string values[GameDialogRows] = {g.language >= -1 ? GameLanguageName(g.language) :
				ForjaLang::F(TF("El general (%s)"), GameLanguageName(g.language_general).c_str()), T(ee_names[g.ee_rate + 6]), T(cpu_auto_names[-g.cpu_auto]), T(skip_names[std::clamp(skip_index, 0, 3)]),
				upscale, T(frame_gen_names[g.frame_gen]), g.own ? T("tienes cambios: X los borra") : T("ya está de fábrica")};
			std::string helps[GameDialogRows] = {
				T("Para los juegos con varios idiomas. Si no cambia, el juego trae uno solo o lo pregunta en su propio menú"),
				g.ee_rate > ForjaCpuPs2::PasoDe130 ? T("Más de 130 % es para mods y programas caseros: la PS4 trabaja mucho más y el juego puede ir más lento") :
				T("100 % es la PS2 real y lo mejor para casi todos los juegos: el CPU automático lo baja solo en las escenas pesadas"),
				T("Hasta dónde puede bajar la CPU de la PS2 en las escenas pesadas de este juego"),
				T("Al vuelo deja fuera cuadros solo cuando la parte gráfica no da abasto. Si algo parpadea, ponlo en No"),
				T("1x da más FPS. En PS4 Pro, 2x suele costar poco: en God of War II dio los mismos FPS"),
				T("Muestra 60 cuadros por segundo en un juego que va a 30, inventando los del medio. Cuesta cuadros del juego"),
				T("Borra lo que cambiaste para este juego (aquí y en L3+R3) y vuelve a su perfil de fábrica")};
			std::string title = g.name;
			std::string subtitle = g.crc ? T("Solo para este juego. Se guarda al cambiar y vale desde la próxima vez que lo abras") :
			                               T("No se pudo leer la imagen de este juego: sus ajustes se cambian dentro, con L3+R3");
			MTGS::RunOnGSThread([visible, focus, title, subtitle, labels, values, helps, shortcut = g.shortcut]() {
				s_game_dialog_visible = visible;
				s_game_dialog_shortcut = shortcut;
				s_game_dialog_focus = focus;
				s_game_dialog_title = title;
				s_game_dialog_subtitle = subtitle;
				for (unsigned i = 0; i < GameDialogRows; i++)
				{
					s_game_dialog_labels[i] = labels[i];
					s_game_dialog_values[i] = values[i];
					s_game_dialog_helps[i] = helps[i];
				}
			});
		}

		// Left/Right on a row (delta -1/+1): the new value, written to the game's player profile at once.
		void ChangeGameSetup(GameSetup& g, unsigned row, int delta)
		{
			if (!g.crc)
				return;
			switch (row)
			{
				case 0:
				{
					// Settings' one, then the BIOS's own and the languages.
					const int count = static_cast<int>(std::size(GameLanguages)) + 1;
					const int index = ((g.language < -1 ? 0 : GameLanguageIndex(g.language) + 1) + delta % count + count) % count;
					g.language = index == 0 ? -2 : GameLanguages[index - 1];
					break;
				}
				case 1: g.ee_rate = ForjaCpuPs2::Limitar(g.ee_rate + delta, HighCpu()); break; // 219: 130 % too; 628: up to 300
				case 2: g.cpu_auto = -std::clamp(-g.cpu_auto + delta, 0, 6); break; // right: a lower floor
				case 3:
				{
					const int count = static_cast<int>(std::size(GameSkipChoices));
					int index = static_cast<int>(std::find(std::begin(GameSkipChoices), std::end(GameSkipChoices), g.gs_skip) - std::begin(GameSkipChoices));
					index = ((index + delta) % count + count) % count;
					g.gs_skip = GameSkipChoices[index];
					break;
				}
				case 4: g.upscale = std::clamp(g.upscale + delta, 1, 4); break;
				case 5: g.frame_gen = ((g.frame_gen + delta) % 4 + 4) % 4; break;
				default: return;
			}
			const GameSetup copy = g;
			const bool saved = ForjaGameProfile::EditPlayer(g.serial, g.crc, [copy, row](INISettingsInterface& ini) {
				switch (row)
				{
					case 0:
						if (copy.language < -1)
							ini.DeleteValue("Forja", "IdiomaJuego");
						else
							ini.SetIntValue("Forja", "IdiomaJuego", copy.language);
						break;
					case 1:
						ini.SetIntValue("EmuCore/Speedhacks", "EECycleRate", ForjaCpuPs2::CycleRate(copy.ee_rate));
						if (ForjaCpuPs2::Fijo(copy.ee_rate) != 0) // 628 in the app
							ini.SetIntValue("Forja", "EEPorciento", ForjaCpuPs2::Fijo(copy.ee_rate));
						else
							ini.DeleteValue("Forja", "EEPorciento");
						break;
					case 2: ini.SetIntValue("Forja", "CpuAuto", copy.cpu_auto); break;
					case 3: ini.SetIntValue("Forja", "SaltarCuadros", copy.gs_skip); break;
					case 4: ini.SetFloatValue("EmuCore/GS", "upscale_multiplier", static_cast<float>(copy.upscale)); break;
					default:
						ini.SetIntValue("Forja", "FrameGen", copy.frame_gen);
						ini.DeleteValue("Forja", "FrameGenApp"); // the player's now, as in the L3+R3 menu
						break;
				}
			});
			g.own = g.own || saved;
			if (saved && row == 1 && g.cpu_auto_own_rate <= 0)
				g.cpu_auto = g.cpu_auto_own_rate;
			if (saved && (row == 1 || row == 2))
				g.cpu_auto_own_rate = 1; // the row is the player's own now, or already right
			ProbeLog("Game menu: %s %08X row %u changed from the library, saved=%d\n", g.serial.c_str(), g.crc, row, saved ? 1 : 0);
		}

		// Forja SX2 (2026-10-19): the language picker, over the library at every start (or from Settings > Idioma). Its texts are
		// in the language under the cursor, so a player who doesn't read Spanish finds their own; the CPU thread picks them.
		constexpr unsigned LanguageRowsPerColumn = 7;
		bool s_language_dialog_visible = false;
		unsigned s_language_focus = 0;
		std::string s_language_texts[4];

		void PublishLanguageDialog(bool visible, unsigned focus)
		{
			ForjaLang::LoadTable(focus);
			std::string texts[4] = {ForjaLang::TIn(focus, N_("Elige el idioma")),
				ForjaLang::TIn(focus, N_("También se cambia en Ajustes, donde puedes apagar esta pregunta.")),
				ForjaLang::TIn(focus, N_("Aceptar")), ForjaLang::TIn(focus, N_("Atrás"))};
			MTGS::RunOnGSThread([visible, focus, texts]() {
				s_language_dialog_visible = visible;
				s_language_focus = focus;
				for (unsigned i = 0; i < 4; i++)
					s_language_texts[i] = texts[i];
			});
		}

		bool HasGameExtension(const std::string& name)
		{
			const size_t dot = name.find_last_of('.');
			if (name.empty() || name[0] == '.' || dot == std::string::npos)
				return false;
			std::string extension = name.substr(dot);
			std::transform(extension.begin(), extension.end(), extension.begin(),
				[](unsigned char c) { return static_cast<char>(std::tolower(c)); });
			return extension == ".iso" || extension == ".bin" || extension == ".chd" || extension == ".cso" ||
			       extension == ".zso" || extension == ".gz";
		}

		// Forja SX2 (compilation 97): the picker of Settings > Carpeta de juegos. The app's sandbox has the USB drives as /usb0../usb7
		// (seen on the console in /mnt/sandbox/FRJA00002_000, 2026-10-30), an empty slot with no entries; /mnt/usb0 is the name
		// outside it. /data too: some players already keep their games there.
		constexpr unsigned FolderRowsVisible = 8;
		bool s_folder_dialog_visible = false;
		std::string s_folder_path;
		std::vector<std::string> s_folder_rows;
		unsigned s_folder_focus = 0;
		unsigned s_folder_games = 0;

		// The folders in a folder, and how many games it has itself.
		std::vector<std::string> ListFolders(const std::string& path, unsigned& games)
		{
			std::vector<std::string> folders;
			games = 0;
			DIR* dir = opendir(path.c_str());
			if (!dir)
			{
				ProbeLog("Game folder picker: cannot open %s (errno %d)\n", path.c_str(), errno);
				return folders;
			}
			while (dirent* entry = readdir(dir))
			{
				const std::string name(entry->d_name);
				if (name.empty() || name[0] == '.' || name[0] == '$' || name == "System Volume Information")
					continue;
				struct stat info{};
				if (stat((path + "/" + name).c_str(), &info) != 0)
					continue;
				if (S_ISDIR(info.st_mode))
					folders.push_back(name);
				else if (S_ISREG(info.st_mode) && info.st_size > 0 && HasGameExtension(name))
					games++;
			}
			closedir(dir);
			std::sort(folders.begin(), folders.end());
			ProbeLog("Game folder picker: %s has %zu folders and %u games\n", path.c_str(), folders.size(), games);
			return folders;
		}

		// The first page: the internal folder alone, /data and the drives plugged in.
		std::vector<std::string> ListFolderRoots()
		{
			std::vector<std::string> roots = {std::string(), "/data"};
			for (unsigned drive = 0; drive < 8; drive++)
			{
				const std::string root = "/usb" + std::to_string(drive);
				DIR* dir = opendir(root.c_str());
				if (!dir)
					continue;
				bool used = false;
				while (dirent* entry = readdir(dir))
					used = used || (std::strcmp(entry->d_name, ".") != 0 && std::strcmp(entry->d_name, "..") != 0);
				closedir(dir);
				if (used)
					roots.push_back(root);
			}
			ProbeLog("Game folder picker: %zu drives plugged in\n", roots.size() - 2);
			return roots;
		}

		void PublishFolderDialog(bool visible, const std::string& path, const std::vector<std::string>& rows, unsigned focus, unsigned games)
		{
			MTGS::RunOnGSThread([visible, path, rows, focus, games]() {
				s_folder_dialog_visible = visible;
				s_folder_path = path;
				s_folder_rows = rows;
				s_folder_focus = focus;
				s_folder_games = games;
			});
		}

		// 565 in the app (players: "¿se pueden poner save data?"): Memoria o USB > Importar una partida. Where it is, the folders, the saves of
		// a whole card, and the last page: into which card. ForjaImportar.h does the work; no game is open here, so nobody has the cards.
		struct ImportRow
		{
			std::string label, value, help;
			bool arrows = false;
		};
		constexpr size_t ImportRowsVisible = 6;
		bool s_import_visible = false; // these six, the GS thread's copy: only the rows on the page
		std::string s_import_title, s_import_subtitle, s_import_action;
		std::vector<ImportRow> s_import_rows;
		unsigned s_import_focus = 0;

		void PublishImportDialog(bool visible, const std::string& title, const std::string& subtitle, const std::string& action,
			const std::vector<ImportRow>& all, size_t focus)
		{
			const size_t first = focus >= ImportRowsVisible ? focus - ImportRowsVisible + 1 : 0;
			std::vector<ImportRow> rows;
			for (size_t i = first; i < all.size() && i < first + ImportRowsVisible; i++)
				rows.push_back(all[i]);
			const unsigned shown = static_cast<unsigned>(focus - first);
			MTGS::RunOnGSThread([visible, title, subtitle, action, rows, shown]() {
				s_import_visible = visible;
				s_import_title = title;
				s_import_subtitle = subtitle;
				s_import_action = action;
				s_import_rows = rows;
				s_import_focus = shown;
			});
		}

		class SaveImport
		{
		public:
			bool Visible() const { return m_page != Page::Closed; }

			void Open()
			{
				mkdir(ForjaImportar::DropFolder, 0777);
				m_message.clear();
				ShowPlaces();
				Publish();
			}

			// direction: Up, Down, Left or Right, or 0. serials: the games of the library. status: what the menu says once it closes.
			void Press(u32 direction, u32 pressed, const std::vector<std::string>& serials, std::string& status)
			{
				if (direction)
					m_message.clear();
				if (direction == ORBIS_PAD_BUTTON_UP && m_focus > 0)
					m_focus--;
				else if (direction == ORBIS_PAD_BUTTON_DOWN && m_focus + 1 < m_rows.size())
					m_focus++;
				else if (m_page == Page::Confirm && m_focus == 0 && (direction == ORBIS_PAD_BUTTON_LEFT || direction == ORBIS_PAD_BUTTON_RIGHT))
				{
					m_slot = direction == ORBIS_PAD_BUTTON_LEFT ? 0 : 1;
					ShowConfirm();
				}
				if (pressed & ORBIS_PAD_BUTTON_CIRCLE)
					Back();
				else if (pressed & ORBIS_PAD_BUTTON_CROSS)
					Accept(serials, status);
				if (direction || pressed)
					Publish();
			}

		private:
			enum class Page
			{
				Closed,
				Places,
				Folder,
				Saves,
				Confirm,
			};

			static const char* Why(ForjaPartidas::Fallo result)
			{
				using ForjaPartidas::Fallo;
				switch (result)
				{
					case Fallo::NoEsPartida: return T("No es una partida de PS2 que Forja conozca.");
					case Fallo::EsDePs1: return T("Es una partida de PS1: por ahora solo se importan las de PS2.");
					case Fallo::Danada: return T("El archivo está dañado o incompleto. Bájalo otra vez.");
					case Fallo::SinArchivos: return T("Está vacío: no trae ninguna partida.");
					case Fallo::TarjetaRara: return T("Esa memory card tiene daños y no se tocó. Prueba con la otra.");
					case Fallo::AMedias: return T("Quedó un guardado a medias en esa memory card. Abre un juego para que lo termine y prueba otra vez."); // 566
					case Fallo::SinSitio: return T("No cabe en esa memory card. Borra algo en ella o usa la otra.");
					case Fallo::NoSeLee: return T("No se pudo leer. Conecta de nuevo la memoria.");
					case Fallo::NoSeEscribe: return T("No se pudo guardar: la memory card quedó como estaba. Revisa el espacio de la PS4.");
					default: return T("La comprobación falló: la memory card quedó como estaba.");
				}
			}

			static std::string Kilobytes(size_t bytes) { return std::to_string((bytes + 1023) / 1024) + " KB"; }
			static std::string CardName(int slot) { return slot == 0 ? "Mcd001.ps2" : "Mcd002.ps2"; }
			static std::string Name(const ForjaPartidas::Partida& save)
			{
				const std::string title = ForjaPartidas::Titulo(save);
				return title.empty() ? save.carpeta : title;
			}

			void ShowPlaces()
			{
				m_page = Page::Places;
				m_path.clear();
				m_rows.clear();
				m_focus = 0;
				m_title = T("Importar una partida");
				const std::vector<std::string> roots = ListFolderRoots(); // the first two aren't drives
				for (size_t i = 2; i < roots.size(); i++)
					m_rows.push_back({ForjaLang::F(TF("Memoria USB %u"), static_cast<unsigned>(i - 1)), roots[i], {}});
				m_subtitle = roots.size() > 2 ? T("Formatos: .max .psu .cbs .sps .xps .psv y memory cards .ps2") :
				                                T("Conecta una memoria USB con la partida y vuelve a entrar");
				m_rows.push_back({T("Carpeta de la PS4"), ForjaImportar::DropFolder, T("Para las que copias por FTP")});
				if (!Backups().empty()) // 570 in the app: the way back that the last page promises
					m_rows.push_back({T("Copias de tu memory card"), ForjaImportar::CardsFolder, T("Las que Forja guardó antes de importar")});
				if (access(ForjaTarjeta::kCarpeta, F_OK) == 0) // 653 in the app
					m_rows.push_back({T("Memory cards de jugar en línea"), ForjaTarjeta::kCarpeta, T("Las de las salas donde entraste: puedes pasar una partida a la tuya")});
				m_places.clear();
				for (const ImportRow& row : m_rows)
					m_places.push_back(row.value);
			}

			struct Backup
			{
				std::string name, when;
				int slot = 0;
				unsigned number = 0;
			};
			// The cards' copies, the newest of each first.
			static std::vector<Backup> Backups()
			{
				std::vector<Backup> all;
				if (DIR* const dir = opendir(ForjaImportar::CardsFolder))
				{
					while (const dirent* const entry = readdir(dir))
						if (Backup one; ForjaImportar::IsBackupName(entry->d_name, one.slot, one.number, one.when))
						{
							one.name = entry->d_name;
							all.push_back(one);
						}
					closedir(dir);
				}
				std::sort(all.begin(), all.end(), [](const Backup& a, const Backup& b) { return a.slot != b.slot ? a.slot < b.slot : a.number > b.number; });
				return all;
			}

			void ShowFolder(const std::string& path)
			{
				m_page = Page::Folder;
				m_path = path;
				m_rows.clear();
				m_names.clear();
				m_focus = 0;
				m_title = path;
				if (path == ForjaImportar::CardsFolder)
				{
					m_title = T("Copias de tu memory card");
					m_subtitle = T("Las que Forja guardó antes de importar");
					for (const Backup& one : Backups())
					{
						m_rows.push_back({ForjaLang::F(TF("Ranura %d"), one.slot + 1) + "  ·  " + one.when, {}, {}});
						m_names.push_back(one.name);
					}
					return;
				}
				unsigned games = 0, saves = 0;
				for (const std::string& folder : ListFolders(path, games))
				{
					m_rows.push_back({folder, T("Carpeta"), {}});
					m_names.push_back(folder + "/");
				}
				std::vector<std::pair<std::string, size_t>> files;
				if (DIR* const dir = opendir(path.c_str()))
				{
					while (const dirent* const entry = readdir(dir))
					{
						const std::string name(entry->d_name);
						struct stat info{};
						if (name[0] != '.' && (ForjaImportar::IsSaveName(name) || ForjaImportar::IsArchiveName(name)) &&
							stat((path + "/" + name).c_str(), &info) == 0 && S_ISREG(info.st_mode))
							files.emplace_back(name, static_cast<size_t>(info.st_size));
					}
					closedir(dir);
				}
				std::sort(files.begin(), files.end());
				for (const auto& [name, size] : files)
				{
					saves += ForjaImportar::IsSaveName(name);
					m_rows.push_back({name, Kilobytes(size), {}});
					m_names.push_back(name);
				}
				m_subtitle = saves ? ForjaLang::F(TF("%u archivos de partidas en esta carpeta"), saves) : std::string(T("Aquí no hay archivos de partidas"));
			}

			void ShowSaves()
			{
				m_page = Page::Saves;
				m_rows.clear();
				m_focus = 0;
				Backup copy;
				m_title = ForjaImportar::IsBackupName(m_file, copy.slot, copy.number, copy.when) ?
				              ForjaLang::F(TF("Ranura %d"), copy.slot + 1) + "  ·  " + copy.when : m_file;
				m_subtitle = ForjaLang::F(TF("Memory card con %u partidas"), static_cast<unsigned>(m_saves.size()));
				for (const ForjaPartidas::Partida& save : m_saves)
					m_rows.push_back({Name(save), Kilobytes(save.Tamano()), save.carpeta});
			}

			// Both cards are looked at once; Left and Right only change which one is shown.
			void EnterConfirm(size_t index, const std::vector<std::string>& serials)
			{
				m_index = index;
				const ForjaPartidas::Partida& save = m_saves[index];
				for (int slot = 0; slot < 2; slot++)
					m_cards[slot] = ForjaImportar::Look(CardName(slot), save.carpeta);
				m_slot = m_cards[0].good || !m_cards[1].good ? 0 : 1;
				if (Backup copy; ForjaImportar::IsBackupName(m_file, copy.slot, copy.number, copy.when) && m_cards[copy.slot].good)
					m_slot = copy.slot; // back to where it was
				const std::string serial = ForjaPartidas::Serie(save.carpeta);
				m_game = serial.empty() ? save.carpeta :
				         std::find(serials.begin(), serials.end(), serial) != serials.end() ?
				                          ForjaLang::F(TF("Es de %s, que está en tu biblioteca"), serial.c_str()) :
				                          ForjaLang::F(TF("Es de %s: solo la ve el juego de esa misma región"), serial.c_str());
				m_focus = m_cards[m_slot].has ? 0 : 1; // pressing X twice in a hurry replaces nothing
				ShowConfirm();
			}

			void ShowConfirm()
			{
				m_page = Page::Confirm;
				const ForjaPartidas::Partida& save = m_saves[m_index];
				const ForjaImportar::Card& card = m_cards[m_slot];
				m_title = Name(save) + "  (" + Kilobytes(save.Tamano()) + ")";
				m_subtitle = m_game;
				m_rows.clear();
				m_rows.push_back({T("Memory card"), ForjaLang::F(TF("Ranura %d"), m_slot + 1),
					card.good ? ForjaLang::F(TF("%u KB libres"), static_cast<unsigned>(card.free / 1024)) : std::string(Why(card.fault)), true});
				m_rows.push_back({card.has ? T("Reemplazar la partida que ya hay") : T("Importar"), {},
					T("Antes se guarda una copia de la memory card, por si la quieres de vuelta")});
			}

			void Back()
			{
				m_message.clear();
				if (m_page == Page::Places)
				{
					m_page = Page::Closed;
					m_saves.clear();
				}
				else if (m_page == Page::Folder)
				{
					const std::string left = m_path;
					if (std::find(m_places.begin(), m_places.end(), left) != m_places.end())
					{
						ShowPlaces();
						return;
					}
					const size_t slash = left.find_last_of('/');
					ShowFolder(left.substr(0, slash));
					FocusOn(left.substr(slash + 1) + "/");
				}
				else if (m_page == Page::Confirm && m_is_card)
				{
					const size_t index = m_index;
					ShowSaves();
					m_focus = index;
				}
				else
				{
					ShowFolder(m_path);
					FocusOn(m_file);
				}
			}

			void FocusOn(const std::string& name)
			{
				const auto found = std::find(m_names.begin(), m_names.end(), name);
				if (found != m_names.end())
					m_focus = static_cast<size_t>(found - m_names.begin());
			}

			void Accept(const std::vector<std::string>& serials, std::string& status)
			{
				m_message.clear();
				if (m_focus >= m_rows.size())
					return;
				if (m_page == Page::Places)
					ShowFolder(m_places[m_focus]);
				else if (m_page == Page::Saves)
					EnterConfirm(m_focus, serials);
				else if (m_page == Page::Folder)
				{
					const std::string name = m_names[m_focus];
					if (name.back() == '/')
					{
						ShowFolder(m_path + "/" + name.substr(0, name.size() - 1));
						return;
					}
					if (ForjaImportar::IsArchiveName(name))
					{
						m_message = T("Está comprimido: ábrelo en la PC y copia la partida que trae dentro.");
						return;
					}
					m_file = name;
					const ForjaPartidas::Fallo result = ForjaImportar::Read(m_path + "/" + name, m_saves, m_is_card);
					Backup copy;
					if (result == ForjaPartidas::Fallo::NoEsPartida && ForjaImportar::IsBackupName(name, copy.slot, copy.number, copy.when))
						m_message = Why(ForjaPartidas::Fallo::SinArchivos); // the copy of a card that nothing had formatted yet
					else if (result != ForjaPartidas::Fallo::Ninguno)
						m_message = Why(result);
					else if (m_is_card)
						ShowSaves();
					else
						EnterConfirm(0, serials);
				}
				else if (m_page == Page::Confirm && m_focus == 0)
				{
					m_slot ^= 1;
					ShowConfirm();
				}
				else if (m_page == Page::Confirm)
				{
					std::string backup;
					const ForjaPartidas::Fallo result = ForjaImportar::Import(CardName(m_slot), m_saves[m_index], m_cards[m_slot].has, m_file, backup);
					if (result != ForjaPartidas::Fallo::Ninguno)
					{
						m_message = Why(result);
						return;
					}
					status = ForjaLang::F(m_cards[m_slot].has ? TF("Partida reemplazada en la memory card %d. La de antes quedó en: Copias de tu memory card.") :
																TF("Partida importada en la memory card %d. Abre el juego y cárgala."), m_slot + 1);
					m_page = Page::Closed;
					m_saves.clear();
				}
			}

			void Publish() const
			{
				PublishImportDialog(Visible(), m_title, m_message.empty() ? m_subtitle : m_message, m_page != Page::Confirm ? T("Entrar") : T("Aceptar"),
					m_rows, m_focus);
			}

			Page m_page = Page::Closed;
			std::string m_title, m_subtitle, m_message, m_path, m_file, m_game;
			std::vector<ImportRow> m_rows;
			std::vector<std::string> m_places, m_names; // what each row is: a folder's name ends in '/'
			size_t m_focus = 0, m_index = 0;
			std::vector<ForjaPartidas::Partida> m_saves;
			bool m_is_card = false;
			ForjaImportar::Card m_cards[2];
			int m_slot = 0;
		};

		// 569 in the app, En línea: a room for the games of two or more players in one console (ForjaEnLinea.h). Who makes it picks the game and
		// gives its code; the others write it. The same dialog as the saves'. And the open ones (ForjaAbiertas.h): the list of the rooms that anybody
		// can go into, without a code.
		class OnlineRoom
		{
		public:
			bool Visible() const { return !m_hidden && (m_page != Page::Closed || m_typing != Typing::No); }

			// 656 in the app: from the game itself (L3+R3). The room of that game, or the one that is there already; the library is empty here. It stays
			// while the game goes on, and Start closes the emulator and opens it again with the same room (ForjaReabrir.h).
			void OpenHere(const Item& item)
			{
				m_hidden = false;
				m_message.clear();
				if (m_page == Page::Closed)
				{
					m_here = true;
					m_from_list = m_starts = m_goes = false;
					Over();
					ForjaAbiertas::Buscar();
					m_mine = item;
					const int listed = ForjaJugadores::Leer(ForjaJugadores::kLista, item.serial);
					m_places = listed ? listed : ForjaJugadores::Leer(ForjaJugadores::kVistos, item.serial) == 4 ? 4 : 2;
					m_page = Page::Who;
					m_focus = 0;
				}
				Refresh({}, true);
				if (const auto start = std::find(m_does.begin(), m_does.end(), Does::Start); start != m_does.end() && ForjaEnLinea::Ver().personas > 1)
				{
					m_focus = static_cast<size_t>(start - m_does.begin()); // somebody is there: that's what the player comes for
					Refresh({}, true);
				}
			}

			bool Room() const { return m_page == Page::Room || m_page == Page::Kick || m_page == Page::Sure || (m_page == Page::Warn && m_then == Then::Open); }

			RoomHere TickHere()
			{
				if (m_page == Page::Closed && m_typing == Typing::No)
					return RoomHere::Nothing;
				const std::string before = m_shown;
				std::string status;
				if (m_typing != Typing::No)
					Typed({}, status);
				if (m_page == Page::Ask) // 645: there's such a room; the short code goes on to the library, that asks again
				{
					std::string code;
					ForjaAbiertas::Fallo why = ForjaAbiertas::Fallo::Ninguno;
					const ForjaAbiertas::Entrada answer = ForjaAbiertas::VerEntrada(code, why);
					if (answer == ForjaAbiertas::Entrada::Codigo || answer == ForjaAbiertas::Entrada::No)
					{
						m_goes = answer == ForjaAbiertas::Entrada::Codigo &&
						         ForjaReabrir::GuardaDestino(ForjaReabrir::kDestino, {m_short, {}}, std::time(nullptr));
						m_message = m_goes                                 ? std::string() :
						            answer == ForjaAbiertas::Entrada::No   ? ForjaSala::PorQueCorto(why) :
						                                                     std::string(T("No se pudo guardar: revisa el espacio libre"));
						m_page = Page::Join;
						Refresh({}, true);
					}
				}
				if (Room())
				{
					const ForjaEnLinea::Vista v = ForjaEnLinea::Ver();
					Announce(v);
					if (v.estado == ForjaEnLinea::Estado::Cerrado || (m_page == Page::Sure && v.personas < 2))
						m_page = Page::Room;
					for (int i = 1; i < v.lugares; i++)
					{
						const ForjaEnLinea::Persona& p = v.persona[i];
						const u32 now = p.esta ? p.quien : 0;
						if (now == m_in[i])
							continue;
						if (m_hidden && now != 0)
							ForjaNotify(ForjaLang::F(v.personas < v.lugares ? TF("%s entró a tu sala. L3+R3 para empezar") : TF("%s entró: tu sala está completa. L3+R3 para empezar"),
											ForjaSala::Nombre(v, i).c_str()),
								"somebody came into this console's room");
						else if (m_hidden && m_in[i] != 0)
							ForjaNotify(ForjaLang::F(TF("%s salió de tu sala"), m_names[i].c_str()), "somebody left this console's room");
						m_in[i] = now;
						m_names[i] = ForjaSala::Nombre(v, i);
					}
				}
				Refresh({}, false);
				if (m_hidden && m_page == Page::Ended)
				{
					ForjaNotify(T("La sala se cerró") + std::string(". ") + m_message, "this console's room ended");
					m_page = Page::Closed;
					m_hidden = false;
					Refresh({}, true);
				}
				return m_goes ? RoomHere::GoTo : m_shown != before ? RoomHere::Changed : RoomHere::Nothing;
			}

			RoomHere PressHere(u32 direction, u32 pressed)
			{
				if (m_typing != Typing::No) // they are the keyboard's
					return RoomHere::Nothing;
				Press(direction, pressed, {});
				return m_starts ? RoomHere::Start : m_goes ? RoomHere::GoTo : RoomHere::Changed;
			}

			void EndHere() // the game ends: without a match, or because of it
			{
				if (!m_here || (m_page == Page::Closed && !m_starts))
					return;
				if (!m_starts)
					ForjaEnLinea::Salir();
				Over();
				m_page = Page::Closed;
				if (!ForjaAbiertas::Despedir(1500))
					ProbeLog("Salas abiertas: the server didn't answer in time; the room leaves the list by itself\n");
			}

			void TextHere() const // the row's
			{
				if (!Room())
				{
					SetRowText(ROW_ROOM, T("Jugar en línea este juego"),
						T("X: crea una sala o entra en la de un amigo, cada quien en su PS4. Puedes seguir jugando mientras llegan"));
					return;
				}
				const ForjaEnLinea::Vista v = ForjaEnLinea::Ver();
				const ForjaAbiertas::Invitacion invites = ForjaAbiertas::VerInvitacion(v.codigo); // 645
				SetRowText(ROW_ROOM, ForjaLang::F(TF("Tu sala en línea:  %d de %d"), v.personas, v.lugares),
					(v.codigo.empty() ? std::string(T("Abriendo la sala...")) :
					 invites.pidiendo ? std::string(T("Pidiendo el código...")) :
					                    ForjaLang::F(TF("Código:  %s"), (invites.corto.empty() ? v.codigo : invites.corto).c_str())) + "  ·  " +
						T("X: ver quién está y empezar"));
			}

			// 658 in the app: the library opens to go into a room that was chosen with a game open.
			void GoIn(const ForjaReabrir::Destino& where, const std::vector<Item>& library)
			{
				if (where.codigo.empty())
				{
					Open(library);
					m_go = where.id;
					return;
				}
				Over();
				m_from_list = false;
				ForjaSala::MirarBios();
				m_tried.clear();
				if (std::string corto; ForjaSala::HayCortos() && ForjaAbiertas::EsCorto(where.codigo, corto)) // 645
				{
					m_message.clear();
					m_short = corto;
					m_page = Page::Ask;
					ForjaAbiertas::PedirCorto(corto);
				}
				else
					Call(where.codigo, nullptr);
				Refresh(library, true);
			}

			void Open(const std::vector<Item>& library) // the list
			{
				m_go.clear();
				Over();
				m_me = {};
				m_me.compilacion = FORJA_BUILD_NUMBER;
				m_paths.clear();
				for (const Item& item : library)
					if (item.platform != GamePlatform::PS1 && !item.path.empty() && item.crc != 0)
					{
						m_me.juegos.push_back({item.serial, item.name, item.crc, 0, BaseName(item.serial)});
						m_paths.push_back(item.path);
					}
				m_has_bios = TakeBios();
				ForjaSala::MirarBios();
				m_from_list = true;
				m_wanted.clear();
				m_message.clear();
				m_page = Page::List;
				m_focus = 0;
				m_rooms.clear();
				m_does.clear();
				m_list = {};
				m_list.vez = ~ForjaAbiertas::VezLista(); // whatever it has, it's news
				Refresh(library, true);
			}

			void Create(const std::vector<Item>& library, bool from_list = false)
			{
				Over();
				m_from_list = from_list;
				ForjaSala::MirarBios(); // 702
				ForjaAbiertas::Buscar(); // by the time the game is chosen it's known whether the list answers
				m_games.clear();
				for (const Item& item : library)
					if (item.platform != GamePlatform::PS1 && !item.path.empty())
					{
						const int listed = ForjaJugadores::Leer(ForjaJugadores::kLista, item.serial);
						m_games.push_back({item, listed ? listed : ForjaJugadores::Leer(ForjaJugadores::kVistos, item.serial) == 4 ? 4 : 2});
					}
				// The ones for one player at the end: the emulator knows them, and nobody has to look for theirs among them.
				std::stable_partition(m_games.begin(), m_games.end(), [](const Game& game) { return game.players > 1; });
				m_page = Page::Games;
				m_focus = 0;
				m_to_last = false;
				m_message.clear();
				Refresh(library, true);
			}

			bool Write(bool back) // the keyboard: the code of a room, or the one that a friend sends back
			{
				if (!ForjaKeyboardOpen(back ? T("Código que te devolvió tu amigo") : T("Código de la sala"), {}))
					return false;
				m_typing = back ? Typing::Back : Typing::Room;
				if (!back)
				{
					Over();
					m_from_list = false;
					ForjaSala::MirarBios(); // in case the room uses another one of theirs
				}
				return true;
			}

			bool Rename()
			{
				if (!ForjaKeyboardOpen(T("Tu nombre en línea"), ForjaSala::EnPantalla(ForjaSala::NombreEnLinea()), 1))
					return false;
				m_typing = Typing::Name;
				return true;
			}

			// 675 in the app: into the match that was cut, with nothing to write. bios: another one of the player's (CallWithAnother).
			void Return(const ForjaVolver::Recuerdo& match, const ForjaAbiertas::MiBios* bios = nullptr)
			{
				if (!bios)
				{
					Over();
					m_tried.clear();
					ForjaSala::MirarBios();
				}
				ForjaAbiertas::MiBios played; // 702 in the app: that match's, whatever is chosen now
				if (!bios && ForjaSala::UnaBios(match.bios, played))
					bios = &played;
				m_from_list = m_as_online = m_saved = false;
				m_return = match;
				m_code.clear();
				m_message.clear();
				m_mine = {};
				m_looked = m_to_last = false;
				m_page = Page::Room;
				m_focus = 0;
				if (const std::string why = ForjaVolver::Vuelve(match, User(), false, bios); !why.empty())
					End(why);
				else
				{
					ForjaEnLinea::Casa house;
					if (bios)
						m_tried.push_back(bios->suma);
					else if (ForjaSala::MiCasa(User(), house))
						m_tried.push_back(house.bios);
					m_name = match.nombres[match.yo & 3];
				}
			}

			// 679 in the app: a room with the match of another day, where it was left. False: its game isn't here.
			bool GoOn(const ForjaVolver::Recuerdo& match, const std::vector<Item>& library)
			{
				const Item* game = nullptr;
				for (const Item& item : library)
					if (item.crc == match.juego.crc && item.serial == match.juego.serie && !item.path.empty() && (!game || item.path == match.archivo))
						game = &item;
				if (!game)
					return false;
				Over();
				m_from_list = false;
				m_message.clear();
				m_mine = *game;
				m_places = match.lugares;
				Make(false, &match);
				m_focus = 0;
				Refresh(library, true);
				return true;
			}

			static void PublishMatches() // their rows
			{
				ForjaVolver::Recuerdo match;
				unsigned more = 0;
				std::string back, saved, help;
				if (ForjaVolver::Billete(match))
					more |= 1, back = ForjaLang::F(TF("Con %s"), ForjaVolver::Quienes(match).c_str());
				if (ForjaVolver::Partida(match))
				{
					more |= 2;
					saved = ForjaLang::F(TF("Seguir la partida del %s con %s"), ForjaVolver::Dia(match.cuando).c_str(), ForjaVolver::Quienes(match).c_str());
					help = ForjaAbiertas::Limpia(match.juego.titulo, sizeof(match.juego.titulo) - 1) + "  ·  " +
					       T("X: crea la sala otra vez y todos siguen desde donde la dejaron, con tu memory card. Pásales el código");
				}
				s_online_more.store(more, std::memory_order_relaxed);
				MTGS::RunOnGSThread([back, saved, help]() {
					s_back_gs = back;
					s_saved_gs = saved;
					s_saved_help_gs = help;
				});
			}

			// 702 in the app: what the player chose, for the rooms and for everything that asks for their BIOS (ps2/BiosTools.cpp, ForjaBiosUsual).
			static void UseBios(const ForjaSettings::Values& settings)
			{
				s_rooms_bios = settings.bios_rooms;
				EmuConfig.BaseFilenames.Bios = settings.bios_play;
			}

			static void PublishName() // the page's row
			{
				MTGS::RunOnGSThread([name = ForjaSala::EnPantalla(ForjaSala::NombreEnLinea())]() { s_online_name_gs = name; });
			}

			// The loop's, before the buttons. True: they are the keyboard's.
			bool Typed(const std::vector<Item>& library, std::string& status)
			{
				if (m_typing == Typing::No)
					return false;
				std::string text;
				bool done = false;
				if (ForjaKeyboardBusy(text, done) && !done)
				{
					// Busy says true once more when it closes; with nothing written, done stays false and the next look says that it isn't open.
					return true;
				}
				const Typing what = m_typing;
				m_typing = Typing::No;
				if (!done)
					return true;
				if (what == Typing::Name)
				{
					status = ForjaSala::PonNombre(text) ?
					             ForjaLang::F(TF("Listo: en línea sales como %s"), ForjaSala::EnPantalla(ForjaSala::NombreEnLinea()).c_str()) :
					             std::string(T("No se pudo guardar: revisa el espacio libre"));
					PublishName();
					return true;
				}
				if (std::string corto; what == Typing::Join && ForjaSala::HayCortos() && ForjaAbiertas::EsCorto(text, corto)) // 645: TickHere has the answer
				{
					m_message.clear();
					m_short = corto;
					m_page = Page::Ask;
					ForjaAbiertas::PedirCorto(corto);
				}
				else if (what == Typing::Join) // 658 in the app: the library calls it, once this game is closed
				{
					uint8_t ip[4];
					uint16_t port;
					uint32_t secret;
					m_goes = ForjaEnLinea::LeerCodigo(text, ip, port, secret) &&
					         ForjaReabrir::GuardaDestino(ForjaReabrir::kDestino, {ForjaEnLinea::HacerCodigo(ip, port, secret), {}}, std::time(nullptr));
					ForjaEnLinea::Vista wrong;
					wrong.motivo = ForjaEnLinea::Motivo::CodigoMal;
					m_message = m_goes ? std::string() : ForjaSala::PorQue(wrong);
				}
				else if (what == Typing::Back)
					m_message = ForjaEnLinea::Vuelta(text) ? T("Llamando a tu amigo...") : T("Ese código no es de esta sala. Revisa las letras.");
				else if (std::string corto; ForjaSala::HayCortos() && ForjaAbiertas::EsCorto(text, corto)) // 645 in the app: the server knows whose it is
				{
					m_message.clear();
					m_short = corto;
					m_page = Page::Ask;
					ForjaAbiertas::PedirCorto(corto);
				}
				else
				{
					m_tried.clear();
					Call(text, nullptr);
				}
				m_focus = 0;
				Refresh(library, true);
				return true;
			}

			void Press(u32 direction, u32 pressed, const std::vector<Item>& library)
			{
				if (direction && m_page != Page::Ended)
					m_message.clear();
				m_go.clear();
				if (direction == ORBIS_PAD_BUTTON_UP && m_focus > 0)
					m_focus--;
				else if (direction == ORBIS_PAD_BUTTON_DOWN && m_focus + 1 < m_rows.size())
					m_focus++;
				if ((pressed & ORBIS_PAD_BUTTON_CIRCLE) && m_here && (m_page == Page::Room || m_page == Page::Who || m_page == Page::Sure || m_page == Page::Join || m_page == Page::Ask))
				{
					if (m_page == Page::Ask)
						ForjaAbiertas::Pedir({}, 0);
					if (m_page == Page::Room) // the room goes on
						m_hidden = true;
					else if (m_page == Page::Sure)
						m_page = Page::Room;
					else
						m_page = m_page == Page::Ask ? Page::Join : m_page == Page::Join ? Page::Who : Page::Closed;
					m_focus = 0;
				}
				else if (pressed & ORBIS_PAD_BUTTON_CIRCLE)
				{
					if (m_page == Page::Room && ForjaEnLinea::Ver().anfitrion && ForjaEnLinea::Ver().estado == ForjaEnLinea::Estado::Repartiendo)
					{
						ForjaEnLinea::NoEmpieces(); // 653 in the app: only that, and the room stays
						Refresh(library, true);
						return;
					}
					if (m_page == Page::Room)
						ForjaEnLinea::Salir();
					if (m_page == Page::List && !m_wanted.empty())
					{
						ForjaAbiertas::Pedir({}, 0); // it doesn't go in any more
						m_wanted.clear();
						m_message.clear();
					}
					else if (m_page == Page::Bios && m_before == Page::Who) // 702
					{
						m_page = Page::Who;
						m_focus = m_to_open ? 1 : 0;
					}
					else if (m_page == Page::Who || m_page == Page::Bios)
					{
						m_page = Page::Games;
						m_focus = m_game;
					}
					else if (m_page == Page::Warn || m_page == Page::Kick)
						Back();
					else
						Leave(library);
				}
				else if (pressed & ORBIS_PAD_BUTTON_CROSS)
					Accept(library);
				if (direction || pressed)
				{
					ForjaAbiertas::Toco(); // 700: somebody is at the list
					Refresh(library, true);
				}
			}

			// The loop's: what changed in the room. True: everybody opens the game, this one.
			bool Starts(const std::vector<Item>& library, std::string& path)
			{
				if (m_page == Page::Ask) // 645
				{
					std::string code;
					ForjaAbiertas::Fallo why = ForjaAbiertas::Fallo::Ninguno;
					const ForjaAbiertas::Entrada answer = ForjaAbiertas::VerEntrada(code, why);
					if (answer == ForjaAbiertas::Entrada::Codigo)
					{
						m_tried.clear();
						Call(code, nullptr);
					}
					else if (answer == ForjaAbiertas::Entrada::No)
						End(ForjaSala::PorQueCorto(why), true);
					Refresh(library, answer != ForjaAbiertas::Entrada::Pidiendo);
				}
				if (m_page == Page::List)
				{
					LookAtTheAnswer(library);
					Refresh(library, false);
					if (!m_go.empty() && m_page == Page::List && !m_list.buscando && m_has_bios) // 658 in the app
					{
						const auto row = std::find_if(m_rooms.begin(), m_rooms.end(), [this](const ForjaAbiertas::Fila& f) { return f.sala.id == m_go; });
						m_go.clear();
						if (row == m_rooms.end())
							m_message = T("Esa sala ya no está en la lista");
						else
						{
							m_focus = static_cast<size_t>(row - m_rooms.begin());
							Accept(library); // as with X: what it can't do, it says
						}
						Refresh(library, true);
					}
				}
				if (m_page == Page::Kick) // the room is there all the same
					Announce(ForjaEnLinea::Ver());
				if (m_page != Page::Room)
					return false;
				const ForjaEnLinea::Vista v = ForjaEnLinea::Ver();
				Announce(v);
				// The PS4's user is only for who gave them the code of a room that was never in the list: what a room says of itself, the one of a
				// stranger can say too.
				const bool strangers = m_from_list || v.estuvo_abierta;
				if (!v.anfitrion && strangers && !m_as_online) // whoever made it has opened it
				{
					m_as_online = true;
					ForjaEnLinea::MiNombre(ForjaSala::NombreEnLinea());
				}
				if (v.estado == ForjaEnLinea::Estado::Dentro && !m_looked)
				{
					m_looked = true;
					if (!strangers) // a friend's: theirs
					{
						m_as_online = false;
						ForjaEnLinea::MiNombre(m_name);
					}
					for (const Item& item : library) // of two copies (one of them translated, say), the one like the room's
						if (item.crc == v.juego.crc && item.serial == v.juego.serie && !item.path.empty() &&
							(m_mine.path.empty() || ForjaSala::Megas(item.path) == v.juego.megas))
							m_mine = item;
					if (m_mine.path.empty())
						for (const Item& item : library)
							if (item.serial == v.juego.serie)
								m_mine.serial = item.serial; // another version of it
					ForjaEnLinea::TengoElJuego(!m_mine.path.empty());
					ProbeLog("En linea: the room's game is %s %08X; %s\n", v.juego.serie, v.juego.crc,
						!m_mine.path.empty() ? "it's here" : m_mine.serial.empty() ? "it isn't in this library" : "there's another version of it here");
				}
				if (v.estado == ForjaEnLinea::Estado::Empezando && !m_mine.path.empty())
				{
					path = m_mine.path;
					m_page = Page::Closed;
					Refresh(library, true);
					return true;
				}
				Refresh(library, false);
				return false;
			}

		private:
			enum class Page
			{
				Closed,
				List, // the open rooms
				Games,
				Who, // can come into the new room
				Warn, // the first time with strangers
				Room,
				Kick, // that player, out of the room?
				Ended,
				Sure, // 656, from the game: what isn't saved is lost
				Join, // 658, from the game: the same, to go into another one's
				Ask, // 645 in the app: whose is that short code?
				Bios, // 702 in the app: which one the new room plays with
			};
			enum class Typing
			{
				No,
				Room,
				Back,
				Name,
				Join, // 658 in the app
			};
			enum class Does
			{
				Nothing,
				Back,
				Start,
				Close,
				Enter, // the list's: that room
				New,
				Code, // Who's
				Everybody,
				Bios, // 702 in the app: that one
				Agree, // Warn's
				Refuse,
				Opened, // the room's: in the list or not
				Card, // 653 in the app: the host's memory card for everybody, or none
				From, // 672 in the app: from the beginning, or from where this game is
				Halt, // while it goes to the others
				Player, // the room's: another one
				Out, // Kick's
				Stay,
				Begin, // these are the game's (656, 658)
				Hide,
				End,
				Another,
				Write,
				Mic, // 682 in the app, the room's voice
				Volume,
				Mute,
			};
			enum class Then // what the warning was for
			{
				Make,
				Open,
				Enter,
			};
			struct Game
			{
				Item item;
				int players = 2;
			};

			static int User()
			{
				OrbisUserServiceUserId user = ORBIS_USER_SERVICE_USER_ID_INVALID;
				sceUserServiceGetInitialUser(&user);
				return user;
			}

			static std::string Players(int count)
			{
				return count == 1 ? T("1 jugador") : count == 4 ? T("Hasta 4 jugadores") : T("2 jugadores");
			}

			static std::string BaseName(const std::string& serial)
			{
				const auto* const game = serial.empty() ? nullptr : GameDatabase::findGame(serial);
				return game ? game->name : std::string();
			}

			// What strangers read of a game: never its file's name, that the player wrote.
			static std::string PublicName(const std::string& serial)
			{
				const std::string name = ForjaAbiertas::Limpia(BaseName(serial), sizeof(ForjaEnLinea::Juego::titulo) - 1);
				return name.empty() ? serial : name;
			}

			static std::string Unknown(const std::string& serial) { return ForjaLang::F(TF("Juego desconocido (%s)"), serial.c_str()); }

			// A stranger's room doesn't choose the words either: its game is called as it is here.
			std::string RoomGame(const ForjaEnLinea::Vista& v) const
			{
				if (v.anfitrion)
					return m_mine.name;
				if (!m_from_list && !v.estuvo_abierta)
					return ForjaSala::Titulo(v);
				if (!m_mine.path.empty())
					return m_mine.name;
				const std::string serial = ForjaAbiertas::Limpia(v.juego.serie, sizeof(v.juego.serie) - 1), name = BaseName(serial);
				return !name.empty() || serial.empty() ? name : Unknown(serial);
			}

			void Over() // the room of before, if there was one: out of the list, and the player's own BIOS again
			{
				ForjaAbiertas::Retirar();
				ForjaAbiertas::Pedir({}, 0);
				ForjaAbiertas::Invitar({}, false); // 645 in the app
				ForjaSala::BiosDeSiempre();
				m_open = m_as_online = false;
				m_short.clear();
			}

			void End(const std::string& why, bool not_found = false)
			{
				Over();
				m_not_found = not_found;
				m_page = Page::Ended;
				m_message = why;
				m_focus = 0;
			}

			void Leave(const std::vector<Item>& library) // back to the list, if that's where it began
			{
				const bool to_list = m_from_list && m_page != Page::List;
				Over();
				m_page = Page::Closed;
				if (to_list)
					Open(library);
			}

			void Back() // from the warning, or from the question about a player
			{
				if (m_page == Page::Kick)
				{
					m_page = Page::Room;
					m_focus = static_cast<size_t>(m_kick);
					return;
				}
				m_page = m_then == Then::Make ? Page::Who : m_then == Then::Open ? Page::Room : Page::List;
				m_focus = 0;
				for (size_t i = 0; i < m_rooms.size() && m_page == Page::List; i++)
					if (m_rooms[i].sala.id == m_chosen.sala.id)
						m_focus = i;
			}

			bool Warned(Then then) // false: they have to read it first
			{
				if (ForjaSala::Avisado(then != Then::Enter))
					return true;
				m_then = then;
				m_page = Page::Warn;
				m_focus = 0;
				return false;
			}

			void Make(bool open, const ForjaVolver::Recuerdo* saved = nullptr, const ForjaAbiertas::MiBios* bios = nullptr)
			{
				// 702 in the app: the BIOS of the room. From the game it's the one that is running; a match of another day goes on with its own.
				ForjaAbiertas::MiBios one;
				if (saved && ForjaSala::UnaBios(saved->bios, one))
					bios = &one;
				else if (!saved && !bios && !m_here && s_rooms_bios != ForjaSettings::SameBios)
				{
					std::vector<ForjaAbiertas::MiBios> all;
					if (ForjaSala::UnaBios(s_rooms_bios, one))
						bios = &one;
					else if (ForjaSala::MisBios(all) && all.size() > 1)
					{
						m_all_bios = std::move(all);
						m_to_open = open;
						m_before = m_page;
						m_page = Page::Bios;
						m_focus = PlayBios(m_all_bios);
						return;
					}
				}
				ForjaEnLinea::Casa house;
				if (!ForjaSala::MiCasa(User(), house, bios))
				{
					m_page = m_here ? Page::Who : Page::Games;
					m_message = T("Falta la BIOS de la PS2: cópiala por FTP a /data/ForjaSX2/bios");
					return;
				}
				m_open = open;
				m_name = house.nombre;
				if (open)
					house.nombre = ForjaSala::NombreEnLinea();
				m_house = house;
				m_looked = m_to_last = true;
				std::fill(std::begin(m_in), std::end(m_in), 0u);
				m_page = Page::Room;
				// Three or four need the multitap; which port, the game's profile says (main.cpp, ChooseMultitap).
				ForjaEnLinea::Crear(ForjaSala::Ficha(m_mine.serial, m_mine.crc, open ? PublicName(m_mine.serial) : m_mine.name, m_mine.path), m_places, 3, house, saved ? saved->billete.secreto : 0);
				ForjaEnLinea::Abierta(open);
				m_saved = saved != nullptr;
				if (saved) // 679 in the app: everybody opens it where it was left
				{
					ForjaSala::MiPunto(ForjaVolver::kPunto);
					ForjaEnLinea::ConTarjeta(saved->con_tarjeta);
					ForjaEnLinea::ConPunto(true, true);
					m_saved_day = ForjaVolver::Dia(saved->cuando);
				}
			}

			static size_t PlayBios(const std::vector<ForjaAbiertas::MiBios>& all) // the one that the games open with
			{
				for (size_t i = 0; i < all.size(); i++)
					if (Path::GetFileName(all[i].archivo) == EmuConfig.BaseFilenames.Bios)
						return i;
				return 0;
			}

			bool TakeBios() // the player's, that one first. False: not yet
			{
				if (!ForjaSala::MisBios(m_me.bios))
					return false;
				if (const size_t play = PlayBios(m_me.bios); play > 0)
					std::rotate(m_me.bios.begin(), m_me.bios.begin() + play, m_me.bios.begin() + play + 1);
				return true;
			}

			void SetOpen(bool open) // the host's, with the room already made
			{
				m_open = open;
				m_message.clear();
				if (open) // and they stay: who came from the list doesn't have to read the other ones afterwards
				{
					ForjaEnLinea::MiNombre(ForjaSala::NombreEnLinea());
					ForjaEnLinea::Titulo(PublicName(m_mine.serial));
				}
				ForjaEnLinea::Abierta(open);
				// Anybody may have the code of a room that was in the list. With nobody inside it can be another one; otherwise the row says it.
				if (const bool had = !ForjaEnLinea::Ver().codigo.empty(); !open && ForjaEnLinea::CodigoNuevo())
				{
					ForjaEnLinea::MiNombre(m_name);
					if (had)
						m_message = T("El código cambió: el de antes ya no sirve");
				}
			}

			void Announce(const ForjaEnLinea::Vista& v) // the host's, at every turn: only what changes goes out
			{
				if (!v.anfitrion)
					return;
				ForjaSala::Invitar(v, m_open); // 645 in the app
				if (!m_open || v.codigo.empty() || v.solo_casa || v.estado == ForjaEnLinea::Estado::Cerrado)
				{
					ForjaAbiertas::Retirar();
					return;
				}
				ForjaAbiertas::Anuncio a;
				a.serie = v.juego.serie;
				a.crc = v.juego.crc;
				a.megas = v.juego.megas;
				a.lugares = v.lugares;
				a.personas = v.personas;
				a.compilacion = m_house.compilacion;
				a.bios = m_house.bios;
				a.bios_nombre = m_house.bios_nombre;
				a.nombre = ForjaSala::NombreEnLinea();
				a.codigo = v.codigo;
				a.jugando = v.estado == ForjaEnLinea::Estado::Empezando || v.estado == ForjaEnLinea::Estado::Jugando;
				ForjaAbiertas::Anunciar(a);
			}

			void Call(const std::string& code, const ForjaAbiertas::MiBios* bios) // into a room
			{
				ForjaEnLinea::Casa house;
				m_message.clear();
				m_mine = {};
				m_return = {};
				m_saved = false;
				m_looked = m_to_last = false;
				m_page = Page::Room;
				m_focus = 0;
				if (!ForjaSala::MiCasa(User(), house, bios))
				{
					End(T("Falta la BIOS de la PS2: cópiala por FTP a /data/ForjaSX2/bios"));
					return;
				}
				m_tried.push_back(house.bios);
				m_code = code;
				m_name = std::exchange(house.nombre, ForjaSala::NombreEnLinea()); // theirs goes once it's known that the room isn't an open one
				m_as_online = true;
				ForjaEnLinea::AceptaPunto(!m_from_list && ForjaHayPunto()); // 672 in the app: only from who gave this player the code
				ForjaEnLinea::Entrar(code, house);
			}

			// The room uses another BIOS: the player may have that one too, and it plays with it, only there.
			bool CallWithAnother(const ForjaEnLinea::Vista& v)
			{
				std::vector<ForjaAbiertas::MiBios> all;
				if (v.anfitrion || v.motivo != ForjaEnLinea::Motivo::OtraBios || (m_code.empty() && !m_return.billete.id) || !ForjaSala::MisBios(all))
					return false;
				for (const ForjaAbiertas::MiBios& one : all)
					if (one.nombre == v.su_bios && std::find(m_tried.begin(), m_tried.end(), one.suma) == m_tried.end())
					{
						ProbeLog("En linea: that room uses the BIOS %s, and it's here too\n", one.nombre.c_str());
						if (m_return.billete.id) // 675 in the app
							Return(ForjaVolver::Recuerdo(m_return), &one);
						else
							Call(std::string(m_code), &one);
						return true;
					}
				return false;
			}

			void LookAtTheAnswer(const std::vector<Item>& library)
			{
				if (m_wanted.empty())
					return;
				std::string code;
				ForjaAbiertas::Fallo why = ForjaAbiertas::Fallo::Ninguno;
				const ForjaAbiertas::Entrada answer = ForjaAbiertas::VerEntrada(code, why);
				if (answer == ForjaAbiertas::Entrada::Codigo)
				{
					m_tried.clear();
					Call(code, m_wanted_bios.archivo.empty() ? nullptr : &m_wanted_bios);
					Refresh(library, true);
				}
				else if (answer == ForjaAbiertas::Entrada::No)
				{
					m_wanted.clear();
					m_message = ForjaSala::PorQue(why);
					Refresh(library, true);
				}
			}

			void Want(const ForjaAbiertas::Fila& row)
			{
				m_wanted = row.sala.id;
				m_wanted_bios = {};
				if (row.bios > 0 && static_cast<size_t>(row.bios) < m_me.bios.size()) // the first one is the one it always plays with
					m_wanted_bios = m_me.bios[static_cast<size_t>(row.bios)];
				m_message.clear();
				ForjaAbiertas::Pedir(m_wanted, FORJA_BUILD_NUMBER);
			}

			void Accept(const std::vector<Item>& library)
			{
				const Does does = m_focus < m_does.size() ? m_does[m_focus] : Does::Nothing;
				if (m_page == Page::Games && m_focus < m_games.size())
				{
					const Game& game = m_games[m_focus];
					m_message.clear();
					struct stat info{};
					if (game.players == 1)
						m_message = T("Ese juego es para un solo jugador: elige otro.");
					else if (game.item.crc == 0 || stat(game.item.path.c_str(), &info) != 0)
						m_message = T("No se pudo leer ese juego: elige otro.");
					else
					{
						m_mine = game.item;
						m_places = game.players;
						m_game = m_focus;
						if (!ForjaAbiertas::HayLista() || !ForjaAbiertas::EsSerie(m_mine.serial)) // nothing to choose; inside it says why, or it can be opened
							Make(false);
						else
						{
							m_page = Page::Who;
							m_focus = m_from_list ? 1 : 0;
						}
					}
				}
				else if (does == Does::Enter && m_wanted.empty() && m_focus < m_rooms.size())
				{
					const ForjaAbiertas::Fila& row = m_rooms[m_focus];
					if (row.puede != ForjaAbiertas::Puede::Si)
						m_message = ForjaSala::PorQueNo(row);
					else if (PS4DiscCopy::Busy())
						m_message = T("Hay una copia del disco en curso: espera a que termine o cancélala con □ en Disco.");
					else
					{
						m_chosen = row;
						if (Warned(Then::Enter))
							Want(row);
					}
				}
				else if (does == Does::New && m_wanted.empty())
				{
					if (PS4DiscCopy::Busy())
						m_message = T("Hay una copia del disco en curso: espera a que termine o cancélala con □ en Disco.");
					else
						Create(library, true);
				}
				else if (does == Does::Code)
					Make(false);
				else if (does == Does::Everybody)
				{
					if (Warned(Then::Make))
						Make(true);
				}
				else if (does == Does::Bios && m_focus < m_all_bios.size()) // 702
					Make(m_to_open, nullptr, &m_all_bios[m_focus]);
				else if (does == Does::Agree)
				{
					ForjaSala::YaAvisado(m_then != Then::Enter);
					Back();
					if (m_then == Then::Make)
						Make(true);
					else if (m_then == Then::Open)
						SetOpen(true);
					else
						Want(m_chosen);
				}
				else if (does == Does::Refuse)
				{
					Back();
					if (m_then == Then::Make)
						Make(false);
				}
				else if (does == Does::Opened)
				{
					if (m_open || Warned(Then::Open))
						SetOpen(!m_open);
				}
				else if (does == Does::Card)
					ForjaEnLinea::ConTarjeta(!ForjaEnLinea::Ver().con_tarjeta);
				else if (does == Does::From)
					ForjaEnLinea::ConPunto(!ForjaEnLinea::Ver().con_punto);
				else if (does == Does::Halt)
					ForjaEnLinea::NoEmpieces();
				else if (does == Does::Player)
				{
					const ForjaEnLinea::Vista v = ForjaEnLinea::Ver();
					if (m_focus < static_cast<size_t>(v.lugares) && v.persona[m_focus].esta)
					{
						m_kick = static_cast<int>(m_focus);
						m_kick_who = v.persona[m_kick].quien;
						m_kick_name = ForjaSala::Nombre(v, m_kick);
						m_page = Page::Kick;
						m_focus = 1; // on "no"
					}
				}
				else if (does == Does::Out || does == Does::Stay)
				{
					Back();
					if (does == Does::Out)
						ForjaEnLinea::Sacar(m_kick, m_kick_who); // false: they had just left
				}
				else if (does == Does::Mic)
					ForjaVoz::Micro(!ForjaVoz::Ver().micro);
				else if (does == Does::Volume)
					ForjaVoz::Volumen(1);
				else if (does == Does::Mute)
				{
					const int who = m_page == Page::Kick ? m_kick : static_cast<int>(m_focus);
					const bool same = m_page != Page::Kick || ForjaEnLinea::Ver().persona[m_kick & 3].quien == m_kick_who; // or somebody else has the place now
					if (m_page == Page::Kick)
						Back();
					if (same)
						ForjaVoz::Callar(who);
				}
				else if (does == Does::Back)
				{
					if (!Write(true))
						m_message = T("El teclado de la PS4 no abrió");
				}
				else if (does == Does::Start && m_here)
				{
					const ForjaEnLinea::Vista v = ForjaEnLinea::Ver();
					bool all = v.personas >= 2;
					for (const ForjaEnLinea::Persona& p : v.persona)
						all &= !p.esta || p.tiene_juego;
					if (all)
						m_page = Page::Sure, m_focus = 0;
					else
						m_message = T("Todavía no: tiene que entrar otro jugador, y todos tener el juego.");
				}
				else if (does == Does::Begin)
				{
					// 672 in the app: first the place of the game, that is still open
					const std::string why = ForjaEnLinea::Ver().con_punto ? ForjaGuardaPunto() : std::string();
					m_starts = why.empty() && ForjaEnLinea::Empezar(true);
					m_page = m_starts ? Page::Closed : Page::Room;
					if (!why.empty())
						m_message = why;
					else if (!m_starts)
						m_message = T("Todavía no: tiene que entrar otro jugador, y todos tener el juego.");
				}
				else if (does == Does::Hide)
				{
					m_hidden = m_page == Page::Room;
					if (m_page != Page::Room)
						m_page = m_page == Page::Join ? Page::Who : Page::Room;
				}
				else if (does == Does::End)
				{
					ForjaEnLinea::Salir();
					Over();
					m_page = Page::Closed;
				}
				else if (does == Does::Another)
					m_page = Page::Join, m_focus = 0;
				else if (does == Does::Write)
				{
					if (ForjaKeyboardOpen(T("Código de la sala"), {}))
						m_typing = Typing::Join;
					else
						m_message = T("El teclado de la PS4 no abrió");
				}
				else if (does == Does::Start)
				{
					if (!ForjaEnLinea::Empezar())
						m_message = T("Todavía no: tiene que entrar otro jugador, y todos tener el juego.");
				}
				else if (m_page == Page::Ended)
					Leave(library);
			}

			// The list, with what this console says of each room. False: nothing new.
			bool LookAtTheList()
			{
				const bool bios = m_has_bios;
				m_has_bios = m_has_bios || TakeBios();
				if (ForjaAbiertas::VezLista() == m_list.vez && bios == m_has_bios)
					return false;
				const std::string on = m_focus < m_rooms.size() ? m_rooms[m_focus].sala.id : std::string();
				const bool on_new = m_focus < m_does.size() && m_does[m_focus] == Does::New;
				m_list = ForjaAbiertas::VerLista();
				m_rooms.clear();
				if (!m_has_bios) // a moment yet
					return true;
				const std::string own = ForjaAbiertas::VerAnuncio().id;
				for (const ForjaAbiertas::Sala& room : m_list.salas)
				{
					if (room.id == own)
						continue;
					for (size_t i = 0; i < m_me.juegos.size(); i++) // the size, only of the ones that a room asks for: they can be in a slow USB disk
						if (ForjaAbiertas::MiJuego& mine = m_me.juegos[i]; mine.megas == 0 && mine.crc == room.crc && mine.serie == room.serie)
							mine.megas = ForjaSala::Megas(m_paths[i]);
					m_rooms.push_back(ForjaAbiertas::Mira(room, m_me, BaseName(room.serie)));
				}
				ForjaAbiertas::Ordena(m_rooms);
				// On the same thing, whether the player moved to it or not, though rooms appear or go above it: X is for what they were looking at.
				size_t at = on_new ? m_rooms.size() : std::min(m_focus, m_rooms.empty() ? 0 : m_rooms.size() - 1);
				for (size_t i = 0; i < m_rooms.size() && !on.empty(); i++)
					if (m_rooms[i].sala.id == on)
						at = i;
				m_focus = at;
				return true;
			}

			std::string InTheList(const ForjaEnLinea::Vista& v) const // the host's row
			{
				if (!m_open)
					return v.estuvo_abierta ? T("Quien ya entró, o pidió entrar, puede volver con el código. X para abrirla a todos") :
					                          T("Solo entra quien tenga el código. X para abrirla a todos");
				if (v.solo_casa)
					return T("Internet no responde: este código solo sirve dentro de tu casa");
				const ForjaAbiertas::EnLista now = ForjaAbiertas::VerAnuncio();
				if (now.esta)
					return T("Está en la lista: cualquiera puede entrar sin código. X para que solo sea con código");
				return now.fallo == ForjaAbiertas::Fallo::Ninguno ? std::string(T("Poniéndola en la lista...")) : ForjaSala::PorQue(now.fallo);
			}

			void Refresh(const std::vector<Item>& library, bool now)
			{
				using ForjaEnLinea::Estado;
				ForjaAbiertas::Mirar(m_page == Page::List);
				std::string title, subtitle, action = T("Aceptar");
				std::vector<ImportRow> rows;
				std::vector<Does> does;
				if (m_page == Page::List)
				{
					if (!LookAtTheList() && !now)
						return;
					const bool looking = m_list.buscando || !m_has_bios;
					const bool any = std::any_of(m_rooms.begin(), m_rooms.end(), [](const ForjaAbiertas::Fila& f) { return f.puede == ForjaAbiertas::Puede::Si; });
					title = T("Salas abiertas");
					subtitle = !m_wanted.empty()                                    ? std::string(T("Pidiendo entrar...")) :
					           looking                                              ? std::string(T("Buscando salas...")) :
					           m_list.fallo != ForjaAbiertas::Fallo::Ninguno        ? ForjaSala::PorQue(m_list.fallo) :
					           m_rooms.empty()                                      ? std::string(T("Ahora no hay ninguna. Crea una y espera a que alguien entre")) :
					           any                                                  ? std::string(T("Elige una y entra con X")) :
					                                                                  std::string(T("Ahora no hay ninguna para ti: mira qué piden, o crea una"));
					for (const ForjaAbiertas::Fila& room : m_rooms)
					{
						ImportRow row;
						row.label = room.titulo.empty() ? Unknown(room.sala.serie) : room.titulo;
						row.value = ForjaLang::F(TF("%d de %d"), room.sala.personas, room.sala.lugares);
						const std::string name = ForjaSala::EnPantalla(room.sala.nombre);
						row.help = ForjaLang::F(TF("De %s"), name.empty() ? "?" : name.c_str());
						if (!room.sala.pais.empty())
							row.help += " (" + room.sala.pais + ")";
						row.help += "  ·  " + ForjaSala::PorQueNo(room);
						if (room.puede == ForjaAbiertas::Puede::Si && room.bios > 0)
							row.help += "  ·  " + ForjaLang::F(TF("con tu otra BIOS, la %s"), room.sala.bios_nombre.c_str());
						rows.push_back(row);
						does.push_back(Does::Enter);
					}
					if (!looking)
					{
						rows.push_back({T("Crear una sala"), {}, T("Eliges el juego y si entra cualquiera o solo quien tenga el código")});
						does.push_back(Does::New);
					}
				}
				else if (m_page == Page::Who)
				{
					if (!now && !m_here) // from the game, the list's answer comes with the page open
						return;
					title = m_here ? T("Jugar en línea este juego") : T("¿Quién puede entrar?");
					subtitle = m_here && m_places == 1 ? std::string(T("Este juego es para un solo jugador")) : m_mine.name;
					if (!m_here || m_places > 1)
					{
						rows.push_back({m_here ? T("Crear una sala con código") : T("Solo con código"), {}, T("Tus amigos: les pasas el código de la sala")});
						does.push_back(Does::Code);
					}
					if (!m_here || (m_places > 1 && ForjaAbiertas::HayLista() && ForjaAbiertas::EsSerie(m_mine.serial)))
					{
						rows.push_back({m_here ? T("Crear una sala abierta para todos") : T("Abierta para todos"), {},
							T("Sale en la lista de salas abiertas y cualquiera con el juego puede entrar. El código sirve igual")});
						does.push_back(Does::Everybody);
					}
					if (m_here)
					{
						rows.push_back({T("Entrar en la sala de un amigo"), {}, T("Escribes su código. Este juego se cierra")});
						does.push_back(Does::Another);
					}
				}
				else if (m_page == Page::Bios) // 702 in the app
				{
					if (!now)
						return;
					title = T("¿Con qué BIOS juegan?");
					subtitle = T("Todos los que entren necesitan esa misma. Para que no pregunte: En línea, BIOS de tus salas");
					const size_t play = PlayBios(m_all_bios);
					for (size_t i = 0; i < m_all_bios.size(); i++)
					{
						rows.push_back({m_all_bios[i].nombre, i == play ? T("La de jugar") : "", std::string(Path::GetFileName(m_all_bios[i].archivo))});
						does.push_back(Does::Bios);
					}
				}
				else if (m_page == Page::Sure || m_page == Page::Join) // 656, 658 in the app
				{
					if (!now)
						return;
					const bool begins = m_page == Page::Sure;
					title = begins ? T("¿Empezar la partida?") : T("Entrar en la sala de un amigo");
					const bool from_here = begins && ForjaEnLinea::Ver().con_punto; // 672 in the app
					subtitle = from_here ? T("El juego se cierra y se abre en todas las consolas justo donde vas. Antes hay que pasarles tu partida: puede tardar un minuto") :
					           begins    ? T("El juego se cierra y empieza desde el principio para todos. Lo que no guardaste se pierde") :
					                    T("Este juego se cierra. Lo que no guardaste se pierde");
					rows.push_back({begins ? T("Empezar") : T("Escribir el código"), {}, begins ? (ForjaEnLinea::Ver().con_tarjeta ? T("Todos juegan con tu memory card") : T("Se juega sin memory card")) : T("El que te pasó quien creó la sala")});
					does.push_back(begins ? Does::Begin : Does::Write);
					rows.push_back({T("Mejor no"), {}, {}});
					does.push_back(Does::Hide);
				}
				else if (m_page == Page::Warn)
				{
					if (!now)
						return;
					title = T("Antes de jugar con gente que no conoces");
					// Whoever asks the list for the room's code has the address inside it, without coming in.
					subtitle = m_then != Then::Enter ? T("Mientras la sala esté abierta, cualquiera puede averiguar la dirección de internet de tu casa") :
					                                   T("Las PS4 se conectan directo: quien esté en la sala puede ver la dirección de internet de tu casa");
					rows.push_back({T("Entendido, seguir"), {},
						ForjaLang::F(TF("Tu usuario de la PS4 no se muestra: sales como %s"), ForjaSala::EnPantalla(ForjaSala::NombreEnLinea()).c_str())});
					does.push_back(Does::Agree);
					rows.push_back({T("Mejor no"), {}, T("Con un código solo entran tus amigos")});
					does.push_back(Does::Refuse);
				}
				else if (m_page == Page::Ask) // 645
				{
					title = T("Buscando la sala...");
					subtitle = ForjaLang::F(TF("Código:  %s"), m_short.c_str());
				}
				else if (m_page == Page::Kick)
				{
					if (!now)
						return;
					title = ForjaLang::F(TF("¿Sacar a %s?"), m_kick_name.c_str());
					subtitle = T("No podrá volver a entrar en esta sala");
					rows.push_back({T("Sacar de la sala"), {}, {}});
					does.push_back(Does::Out);
					rows.push_back({T("Mejor no"), {}, {}});
					does.push_back(Does::Stay);
					if (ForjaVoz::Ver().hay) // 682 in the app
					{
						rows.push_back({ForjaVoz::Ver().persona[m_kick & 3].callado ? T("Volver a oír su voz") : T("No oír su voz"), {}, T("Se queda en la sala. Solo cambia lo que oyes tú")});
						does.push_back(Does::Mute);
					}
				}
				else if (m_page == Page::Games)
				{
					if (!now)
						return;
					title = T("Crear una sala: elige el juego");
					subtitle = m_games.empty() ? T("No hay juegos de PS2 en la biblioteca") : T("Los de pelea son de dos; en los que admiten más, hasta cuatro consolas");
					for (const Game& game : m_games)
						rows.push_back({game.item.name, Players(game.players), game.item.serial});
				}
				else if (m_page == Page::Room)
				{
					const ForjaEnLinea::Vista v = ForjaEnLinea::Ver();
					if (v.estado == Estado::Cerrado)
					{
						if (!CallWithAnother(v))
							End(ForjaSala::PorQue(v));
						Refresh(library, true);
						return;
					}
					const bool stranger = !v.anfitrion && m_from_list;
					if (stranger && v.estado == Estado::Llamando)
					{
						// Its router lets nobody in unless it calls first. A friend dictates a code for that; here the server carries it.
						if (v.llamando_s >= 6 && !v.codigo.empty() && !v.solo_casa)
							ForjaAbiertas::Llamar(m_wanted, v.codigo);
						if (v.llamando_s >= 55)
						{
							ForjaEnLinea::Salir();
							Open(library);
							m_message = T("No se pudo conectar con esa sala: prueba con otra");
							Refresh(library, true);
							return;
						}
					}
					// 645: the same of a friend's room that was found by its short code. The 1.15's way, by hand, only if that doesn't do.
					const bool carried = !v.anfitrion && !m_short.empty() && v.llamando_s < 40;
					if (carried && v.estado == Estado::Llamando && v.llamando_s >= 6 && !v.codigo.empty() && !v.solo_casa)
						ForjaAbiertas::Llamar(m_short, v.codigo, true);
					const std::string game = RoomGame(v);
					if (v.estado == Estado::Abriendo)
					{
						title = T("Abriendo la sala...");
						subtitle = game;
					}
					else if (v.estado == Estado::Llamando)
					{
						title = T("Llamando a la sala...");
						subtitle = stranger || (carried && v.llamando_s >= 8) ? std::string(v.llamando_s >= 8 ? T("Le está costando: su PS4 va a llamar a la tuya. Puede tardar medio minuto") :
						                                                      T("Conectando las dos PS4...")) :
						           v.llamando_s >= 8 && !v.codigo.empty() ?
						               ForjaLang::F(TF("¿No entra? Pásale este código a quien creó la sala: %s"), v.codigo.c_str()) :
						               std::string(T("Quien la creó tiene que tenerla abierta"));
					}
					else
					{
						const ForjaAbiertas::Invitacion invites = ForjaAbiertas::VerInvitacion(v.codigo); // 645: the short code, or why there's none
						title = v.anfitrion && invites.pidiendo ? std::string(T("Pidiendo el código...")) :
						        v.anfitrion ? ForjaLang::F(TF("Código:  %s"), (invites.corto.empty() ? v.codigo : invites.corto).c_str()) : ForjaLang::F(TF("Sala de %s"), ForjaSala::Nombre(v, 0).c_str());
						subtitle = game;
						const std::string serial = ForjaAbiertas::Limpia(v.juego.serie, sizeof(v.juego.serie) - 1);
						const bool wants = v.anfitrion && v.personas < v.lugares;
						if (wants)
							subtitle += std::string("  ·  ") + (v.solo_casa ? T("Internet no responde: este código solo sirve dentro de tu casa") :
							                                          m_open && ForjaAbiertas::VerAnuncio().esta ? T("En la lista de salas abiertas") :
							                                          invites.fallo != ForjaAbiertas::Fallo::Ninguno && invites.corto.empty() ?
							                                              T("Ahora no hay código corto: pásales este, sirve igual") :
							                                                                                       T("Pásales el código a tus amigos"));
						const bool giving = v.estado == Estado::Repartiendo;
						if (giving && v.reabre && !v.anfitrion) // 657: its Forja is opening again; the card comes afterwards
							subtitle = ForjaLang::F(TF("%s está abriendo la partida... Círculo para salir"), ForjaSala::Nombre(v, 0).c_str());
						else if (giving)
							subtitle = v.anfitrion ? ForjaLang::T("Pasando tu memory card a las otras consolas...") :
							           v.con_punto ? ForjaLang::F(TF("Recibiendo la partida de %s: %d %%"), ForjaSala::Nombre(v, 0).c_str(), v.persona[v.yo].reparto) :
							                         ForjaLang::F(TF("Recibiendo la memory card de %s: %d %%"), ForjaSala::Nombre(v, 0).c_str(), v.persona[v.yo].reparto);
						else if (v.estado == Estado::Dentro && m_mine.path.empty())
							subtitle = m_mine.serial.empty() ? ForjaLang::F(TF("No tienes este juego: %s (%s)"), game.c_str(), serial.c_str()) :
							                                   ForjaLang::F(TF("Tu copia de este juego (%s) es otra versión: usen el mismo archivo"), serial.c_str());
						else if (v.estado == Estado::Dentro)
							subtitle += std::string("  ·  ") + ForjaLang::F(TF("%s empieza la partida"), ForjaSala::Nombre(v, 0).c_str());
						if (ForjaVoz::SeAbrio()) // 682 in the app
							m_message = T("Ahora puede entrar cualquiera: tu micrófono se apagó");
						const ForjaVoz::Vista voice = ForjaVoz::Ver();
						for (int i = 0; i < v.lugares; i++)
						{
							const ForjaEnLinea::Persona& p = v.persona[i];
							ImportRow row;
							row.label = p.esta ? ForjaLang::F("%d.  %s", i + 1, ForjaSala::Nombre(v, i).c_str()) : ForjaLang::F("%d.  %s", i + 1, T("Lugar libre"));
							if (p.esta && i == v.yo)
								row.label += std::string("  ") + T("(tú)");
							row.value = !p.esta ? "" : p.tiene_juego ? T("Listo") : T("No tiene el juego");
							if (giving && p.esta && i != 0)
								row.value = ForjaLang::F("%d %%", p.reparto);
							if (i == v.yo && !v.anfitrion) // the host reads it at "Empezar"
								row.help = T("El juego se abre en todas las consolas");
							if (p.esta && i != v.yo && p.ping >= 0 && (v.anfitrion || i == 0))
								row.help = ForjaLang::F(p.ping <= 90 ? TF("Conexión buena: %d ms") : p.ping <= 160 ? TF("Conexión regular: %d ms") :
								                                                                                     TF("Conexión lenta: %d ms, se sentirá tarde"),
									(p.ping + 2) / 5 * 5);
							const bool other = v.estado == Estado::Sala && p.esta && i != v.yo; // the host's
							const auto& heard = voice.persona[i & 3];
							const bool mute = p.esta && i != v.yo && voice.hay && (heard.micro || heard.callado);
							if (other)
								row.help += std::string(row.help.empty() ? "" : "  ·  ") + (mute ? T("X para sacar o silenciar a esta persona") : T("X para sacar a esta persona"));
							else if (mute)
								row.help += std::string(row.help.empty() ? "" : "  ·  ") + (heard.callado ? T("X para volver a oír su voz") : T("X para no oír su voz"));
							if (p.esta && (heard.callado || heard.habla))
								row.value = heard.callado ? T("Silenciado") : T("Hablando");
							rows.push_back(row);
							does.push_back(other ? Does::Player : mute ? Does::Mute : Does::Nothing);
						}
						if (voice.hay)
						{
							rows.push_back({T("Micrófono"), ForjaVoz::TextoMicro(voice), ForjaVoz::AyudaMicro(voice)});
							does.push_back(Does::Mic);
							bool others = false;
							for (int i = 0; i < 4; i++)
								others |= i != v.yo && voice.persona[i].micro;
							if (others)
							{
								rows.push_back({T("Volumen de las voces"), ForjaLang::F("%d %%", voice.volumen), ForjaVoz::AyudaVolumen()});
								does.push_back(Does::Volume);
							}
						}
						// 653 in the app: whose saves they play with
						rows.push_back({T("Memory card"), !v.con_tarjeta ? std::string(T("Sin memory card")) :
						                                  v.anfitrion    ? std::string(T("La tuya")) :
						                                                   ForjaLang::F(TF("La de %s"), ForjaSala::Nombre(v, 0).c_str()),
							v.tarjeta_fallo ? T("No se pudo usar tu memory card: se juega sin ella. X para probar otra vez") :
							!v.anfitrion    ? (v.con_tarjeta ? T("Se juega con sus partidas. La tuya no se toca") : T("Nadie carga ni guarda partidas")) :
							v.con_tarjeta   ? T("Todos juegan con tus partidas y lo que guarden queda en ella. X para jugar sin memory card") :
							                  T("Nadie carga ni guarda partidas. X para usar la tuya")});
						does.push_back(v.estado == Estado::Sala ? Does::Card : Does::Nothing);
						// 672 in the app, "seguir donde vas": of a room made with the game open. In one that strangers can enter, never.
						if (v.anfitrion && m_here && v.estado == Estado::Sala && ForjaHayPunto())
						{
							const bool open = v.abierta || v.estuvo_abierta;
							rows.push_back({T("La partida empieza"), !open && v.con_punto ? T("Desde donde vas") : T("Desde el principio"),
								open        ? T("En una sala abierta para todos siempre es desde el principio") :
								v.con_punto ? T("Todos siguen tu partida justo donde está ahora. X para empezar desde el principio") :
								              T("El juego arranca de cero en todas las consolas. X para seguir desde donde vas")});
							does.push_back(open ? Does::Nothing : Does::From);
						}
						else if (v.anfitrion && m_saved && v.con_punto) // 679 in the app
						{
							rows.push_back({T("La partida empieza"), ForjaLang::F(TF("Donde la dejaron el %s"), m_saved_day.c_str()), T("Todos la cargan y siguen desde ahí")});
							does.push_back(Does::Nothing);
						}
						else if (!v.anfitrion && v.con_punto)
						{
							rows.push_back({T("La partida empieza"), ForjaLang::F(TF("Desde donde va %s"), ForjaSala::Nombre(v, 0).c_str()),
								T("Tu PS4 va a cargar su partida: sigue solo si conoces a quien te dio el código")});
							does.push_back(Does::Nothing);
						}
						if (v.anfitrion && giving)
						{
							rows.push_back({T("Cancelar"), {}, T("El juego se abre en cuanto todos la tengan")});
							does.push_back(Does::Halt);
						}
						else if (v.anfitrion)
						{
							if (wants && !invites.corto.empty()) // 645
							{
								rows.push_back({T("Código largo"), v.codigo, T("Sirve igual: pásales este si el corto no les funciona")});
								does.push_back(Does::Nothing);
							}
							if (wants)
							{
								rows.push_back({T("Mi amigo no logra entrar"), {},
									v.dificil ? T("Tu internet lo complica: escribe el código que le sale a él, o que él cree la sala") :
									            T("A él le sale otro código en su pantalla: escríbelo aquí")});
								does.push_back(Does::Back);
							}
							if (m_open || ForjaAbiertas::Servidor() != ForjaAbiertas::Fallo::SinServidor)
							{
								const bool can = ForjaAbiertas::EsSerie(m_mine.serial);
								rows.push_back({T("Quién puede entrar"), m_open ? T("Abierta para todos") : T("Solo con código"),
									can ? InTheList(v) : T("Este juego no puede salir en la lista: su disco no dice cuál es")});
								does.push_back(can ? Does::Opened : Does::Nothing);
							}
							rows.push_back({T("Empezar"), {}, T("El juego se abre en todas las consolas")});
							does.push_back(Does::Start);
							if (m_here)
							{
								rows.push_back({T("Cerrar la sala"), {}, T("Los que ya entraron salen, y tú sigues en tu juego")});
								does.push_back(Does::End);
								rows.push_back({T("Seguir jugando mientras llegan"), {}, T("La sala sigue abierta. Un aviso te dice quién entra")});
								does.push_back(Does::Hide);
							}
						}
					}
				}
				else if (m_page == Page::Ended)
				{
					title = m_not_found ? T("No se encontró la sala") : T("La sala se cerró");
					subtitle = m_message;
					rows.push_back({T("Volver"), {}, {}});
					does.push_back(Does::Close);
				}
				if (m_page == Page::Room) // somebody came in, left or found the game: what was said before is old
				{
					const ForjaEnLinea::Vista v = ForjaEnLinea::Ver();
					int who = static_cast<int>(v.estado);
					for (const ForjaEnLinea::Persona& p : v.persona)
						who = who * 4 + p.esta * 2 + p.tiene_juego;
					if (std::exchange(m_who, who) != who)
						m_message.clear();
				}
				if (m_page != Page::Ended && !m_message.empty())
					subtitle = m_message;
				std::string all = title + '\n' + subtitle;
				for (const ImportRow& row : rows)
					all += '\n' + row.label + '\t' + row.value + '\t' + row.help;
				// On the same thing, though a row appears or goes above it.
				if ((m_page == Page::Room || (m_page == Page::Who && m_here)) && m_focus < m_does.size() &&
					(m_does[m_focus] == Does::Start || m_does[m_focus] == Does::Back || m_does[m_focus] == Does::Opened || m_does[m_focus] == Does::Hide ||
						m_does[m_focus] == Does::End || m_does[m_focus] == Does::Another || m_does[m_focus] == Does::Card || m_does[m_focus] == Does::Halt || m_does[m_focus] == Does::Mic || m_does[m_focus] == Does::Volume))
				{
					const auto same = std::find(does.begin(), does.end(), m_does[m_focus]);
					m_focus = same != does.end() ? static_cast<size_t>(same - does.begin()) : rows.size();
				}
				if (m_focus >= rows.size() || (m_to_last && !rows.empty())) // a new room: on "Empezar"
				{
					m_focus = rows.empty() ? 0 : rows.size() - 1;
					m_to_last = m_to_last && rows.empty();
				}
				if (!now && all == m_shown)
					return;
				m_shown = std::move(all);
				m_rows = rows;
				m_does = does;
				PublishImportDialog(m_page != Page::Closed && !m_hidden, title, subtitle, action, rows, m_focus);
			}

			// The game's own room (656, 658)
			bool m_here = false, m_hidden = false, m_starts = false, m_goes = false;
			u32 m_in[ForjaEnLinea::kLugares] = {}; // who is in it
			std::string m_names[ForjaEnLinea::kLugares];
			std::string m_go; // the library's: the open room to go into as soon as the list comes
			Page m_page = Page::Closed;
			Typing m_typing = Typing::No;
			std::string m_message, m_shown;
			std::vector<ImportRow> m_rows;
			std::vector<Does> m_does;
			std::vector<Game> m_games;
			Item m_mine; // the game to open
			bool m_looked = false, m_to_last = false;
			int m_places = 2;
			size_t m_game = 0; // its row
			bool m_open = false; // the host wants it in the list
			bool m_saved = false; // 679 in the app: it's the match of another day
			std::string m_saved_day;
			ForjaVolver::Recuerdo m_return; // 675 in the app: the match that it's coming back to
			ForjaEnLinea::Casa m_house; // the host's
			std::string m_short; // 645 in the app: the short code that this guest wrote
			bool m_not_found = false;
			std::string m_code, m_name; // a guest's: the room's; and the player's for their friends
			bool m_as_online = false; // the others read the name for strangers
			std::vector<u32> m_tried; // the BIOS that the room already said no to
			// The list
			ForjaAbiertas::Yo m_me;
			std::vector<std::string> m_paths; // of its games
			ForjaAbiertas::Lista m_list;
			std::vector<ForjaAbiertas::Fila> m_rooms;
			ForjaAbiertas::Fila m_chosen;
			std::string m_wanted; // the room it's going into: its id
			ForjaAbiertas::MiBios m_wanted_bios;
			std::vector<ForjaAbiertas::MiBios> m_all_bios; // 702 in the app: the ones to choose from, whether the room is for everybody, and the page before
			bool m_to_open = false;
			Page m_before = Page::Who;
			inline static std::string s_rooms_bios; // ForjaSettings::bios_rooms
			bool m_from_list = false, m_has_bios = false;
			int m_kick = 0; // the player to take out: their place, their number there and their name
			u32 m_kick_who = 0;
			std::string m_kick_name;
			Then m_then = Then::Make;
			int m_who = 0;
			size_t m_focus = 0;
		};

		// 570 in the app, En línea > Logros: the RetroAchievements account (ForjaLogros.h). The same dialog as the rooms'.
		class AchievementsAccount
		{
		public:
			bool Visible() const { return m_open || m_typing != Typing::No; }

			void Open()
			{
				m_open = true;
				m_focus = 0;
				m_message.clear();
				Refresh();
			}

			// The loop's, with the dialog closed: the answer of an entrance that was left going. True: status is what to say.
			bool Closed(std::string& status)
			{
				m_message.clear();
				Look();
				if (m_message.empty())
					return false;
				status = std::exchange(m_message, {});
				return true;
			}

			// The loop's, before the buttons. True: they are the keyboard's.
			bool Typed(double now)
			{
				if (m_again_at > 0.0) // the keyboard once more, for the password: the first one is still closing
				{
					if (now < m_again_at)
						return true;
					m_again_at = 0.0;
					m_message.clear();
					Write(Typing::Password);
					if (m_typing == Typing::No && ++m_tries < 6) // from the fourth on, the keyboard that shows it
						m_again_at = now + 0.6;
					Refresh();
					return true;
				}
				if (m_typing == Typing::No)
				{
					Look();
					return false;
				}
				std::string text;
				bool done = false;
				if (ForjaKeyboardBusy(text, done) && !done)
					return true;
				const Typing what = std::exchange(m_typing, Typing::No);
				if (done && what == Typing::User)
				{
					while (!text.empty() && text.back() == ' ') // the keyboard's own, after a suggested word
						text.pop_back();
					m_user = text;
					m_tries = 0;
					if (!m_user.empty())
						m_again_at = now + 0.6;
				}
				else if (!done || text.empty())
					m_message = T("No se entró. En el teclado, R2 acepta lo escrito");
				else
				{
					ForjaLogros::Entrar(m_user, text);
					std::fill(text.begin(), text.end(), '\0');
				}
				Refresh();
				return true;
			}

			void Press(u32 direction, u32 pressed)
			{
				ForjaLogros::Cuenta account = ForjaLogros::Leer();
				const Does does = m_focus < m_does.size() ? m_does[m_focus] : Does::Nothing;
				if (direction == ORBIS_PAD_BUTTON_UP && m_focus > 0)
					m_focus--;
				else if (direction == ORBIS_PAD_BUTTON_DOWN && m_focus + 1 < m_does.size())
					m_focus++;
				else if (pressed & ORBIS_PAD_BUTTON_CIRCLE)
					m_open = false;
				else if ((pressed & ORBIS_PAD_BUTTON_CROSS) || direction == ORBIS_PAD_BUTTON_LEFT || direction == ORBIS_PAD_BUTTON_RIGHT)
				{
					const bool cross = (pressed & ORBIS_PAD_BUTTON_CROSS) != 0;
					m_message.clear();
					if (does == Does::Enter && cross)
						Write(Typing::User);
					else if (does == Does::Show)
						m_show = !m_show;
					else if (does == Does::On || does == Does::Sound)
					{
						bool& value = does == Does::On ? account.activo : account.sonido;
						value = !value;
						if (!ForjaLogros::Guardar(account))
							m_message = T("No se pudo guardar: revisa el espacio libre");
					}
					else if (does == Does::Leave && cross)
					{
						account.token.clear(); // the name stays, for the next time
						m_message = ForjaLogros::Guardar(account) ? T("Saliste de la cuenta en esta PS4") : T("No se pudo guardar: revisa el espacio libre");
						m_focus = 0;
					}
				}
				Refresh();
			}

			static void Publish() // the page's row
			{
				const ForjaLogros::Cuenta account = ForjaLogros::Leer();
				MTGS::RunOnGSThread([user = account.token.empty() ? std::string() : account.usuario]() { s_account_gs = user; });
			}

		private:
			enum class Typing
			{
				No,
				User,
				Password,
			};
			enum class Does
			{
				Nothing,
				Enter,
				Show,
				On,
				Sound,
				Leave,
			};

			void Write(Typing what)
			{
				if (m_user.empty())
					m_user = ForjaLogros::Leer().usuario;
				// 630 in the app: if the keyboard with dots doesn't open in three tries, the one that shows what is written.
				const bool shows = what == Typing::Password && (m_show || m_tries >= 3);
				if (ForjaKeyboardOpen(what == Typing::User ? T("Tu usuario de RetroAchievements") :
						              shows                ? T("Tu contraseña (se ve al escribir)") :
						                                     T("Tu contraseña de RetroAchievements"),
						what == Typing::User ? m_user : std::string(),
						what == Typing::User ? ForjaTeclado::Usuario : shows ? ForjaTeclado::ClaveVisible : ForjaTeclado::Clave))
					m_typing = what;
				else
					m_message = T("El teclado de la PS4 no abrió");
			}

			void Look() // how the entrance goes
			{
				std::string said;
				const ForjaLogros::Entrada now = ForjaLogros::ComoVa(said);
				if (now == m_seen)
					return;
				m_seen = now;
				switch (now)
				{
					case ForjaLogros::Entrada::Dentro:
						m_message = T("¡Listo! Abre un juego de PS2 y empieza a ganar logros");
						m_focus = 0;
						break;
					case ForjaLogros::Entrada::ClaveMala:
						m_message = m_user.find('@') != std::string::npos ? T("Escribe tu usuario de RetroAchievements, no tu correo") :
						                                                    T("El usuario o la contraseña no coinciden. Prueba otra vez");
						break;
					case ForjaLogros::Entrada::SinGuardar: m_message = T("No se pudo guardar: revisa el espacio libre"); break;
					case ForjaLogros::Entrada::SinRed:
						m_message = T("No se pudo hablar con RetroAchievements. Revisa el internet de la PS4");
						if (!said.empty())
							m_message += " (" + said + ")";
						break;
					case ForjaLogros::Entrada::Fecha: m_message = T("La fecha de la PS4 está mal. Corrígela en Ajustes > Fecha y hora, y prueba otra vez"); break;
					case ForjaLogros::Entrada::Muchas: m_message = T("Demasiados intentos. Espera un minuto y prueba otra vez"); break;
					case ForjaLogros::Entrada::Fallo:
						m_message = said.empty() ? std::string(T("RetroAchievements no respondió bien. Prueba más tarde")) :
						                           ForjaLang::F(TF("RetroAchievements dice: %s"), said.substr(0, 160).c_str());
						break;
					default: break;
				}
				if (now != ForjaLogros::Entrada::Entrando && now != ForjaLogros::Entrada::Nada)
				{
					Publish();
					ForjaLogros::Olvidar();
					m_seen = ForjaLogros::Entrada::Nada;
				}
				if (m_open)
					Refresh();
			}

			void Refresh()
			{
				const ForjaLogros::Cuenta account = ForjaLogros::Leer();
				std::string said;
				const bool going = ForjaLogros::ComoVa(said) == ForjaLogros::Entrada::Entrando;
				std::vector<ImportRow> rows;
				m_does.clear();
				const auto add = [&](Does does, const char* label, std::string value, const char* help, bool arrows = false) {
					rows.push_back({label, std::move(value), help, arrows});
					m_does.push_back(does);
				};
				const auto yes_no = [](bool on) { return std::string(on ? T("Sí") : T("No")); };
				std::string subtitle;
				if (going)
				{
					subtitle = T("Entrando a tu cuenta...");
					add(Does::Nothing, T("Un momento"), {}, T("La PS4 habla con retroachievements.org"));
				}
				else if (account.token.empty())
				{
					subtitle = T("Es gratis. Crea tu cuenta en retroachievements.org, desde tu celular o tu computadora");
					add(Does::Enter, T("Entrar con mi cuenta"), {}, T("Escribe tu usuario y luego tu contraseña. Forja no guarda la contraseña"));
					add(Does::Show, T("Ver la contraseña al escribirla"), yes_no(m_show), T("En No salen puntos. Ponlo en Sí para revisar mayúsculas y símbolos"), true);
				}
				else
				{
					subtitle = ForjaLang::F(TF("Cuenta: %s"), account.usuario.c_str());
					add(Does::On, T("Logros al jugar"), yes_no(account.activo), T("Al abrir un juego de PS2 busca sus logros. En las partidas en línea no cuentan"), true);
					add(Does::Sound, T("Sonido al ganar uno"), yes_no(account.sonido), T("Dos notas cortas sobre el sonido del juego"), true);
					add(Does::Leave, T("Salir de la cuenta"), {}, T("Borra la sesión de esta PS4. Tus logros siguen en tu cuenta"));
				}
				if (!m_message.empty())
					subtitle = m_message;
				m_focus = std::min(m_focus, rows.size() - 1);
				PublishImportDialog(m_open, T("Logros (RetroAchievements)"), subtitle, T("Aceptar"), rows, m_focus);
			}

			bool m_open = false, m_show = false;
			Typing m_typing = Typing::No;
			ForjaLogros::Entrada m_seen = ForjaLogros::Entrada::Nada;
			double m_again_at = 0.0;
			int m_tries = 0;
			std::string m_user, m_message;
			std::vector<Does> m_does;
			size_t m_focus = 0;
		};

		// Japanese is drawn with the font that has its own shapes first (UIVM.cpp).
		ImFont* MenuFont()
		{
			ImFont* japanese = g_forja_language_fonts[1];
			return ForjaLang::Current() == ForjaLang::Japanese && japanese ? japanese : ImGui::GetFont();
		}

		float TextWidth(ImFont* font, float pixels, const char* text)
		{
			return font->CalcTextSizeA(pixels, FLT_MAX, 0.0f, ForjaLang::Visual(text)).x;
		}

		// Every text the menus draw goes through here: ForjaLang::Visual for Arabic and, given a width, the fit: a translation
		// longer than its place is drawn smaller (down to 80 %, in whole pixels, so the atlas keeps few sizes) and then cut with "…".
		void DrawText(ImDrawList* draw, ImFont* font, float pixels, ImVec2 position, ImU32 color, const char* text, float max_width = 0.0f)
		{
			if (!text || !*text)
				return;
			const char* shown = ForjaLang::Visual(text);
			std::string cut;
			if (max_width > 0.0f)
			{
				float width = font->CalcTextSizeA(pixels, FLT_MAX, 0.0f, shown).x;
				if (width > max_width)
				{
					const float smaller = std::max(std::floor(pixels * std::max(0.8f, max_width / width)), 1.0f);
					position.y += (pixels - smaller) * 0.6f;
					pixels = smaller;
					width = font->CalcTextSizeA(pixels, FLT_MAX, 0.0f, shown).x;
				}
				if (width > max_width)
				{
					// The most characters that fit with the "…", by halves.
					std::vector<size_t> ends;
					const size_t length = std::strlen(text);
					for (size_t i = 1; i <= length; i++)
						if (i == length || (static_cast<unsigned char>(text[i]) & 0xc0) != 0x80)
							ends.push_back(i);
					size_t keep = 0, low = 1, high = ends.size();
					while (low <= high)
					{
						const size_t middle = (low + high) / 2;
						const std::string candidate = std::string(text, ends[middle - 1]) + "…";
						if (font->CalcTextSizeA(pixels, FLT_MAX, 0.0f, ForjaLang::Visual(candidate.c_str())).x <= max_width)
						{
							keep = middle;
							low = middle + 1;
						}
						else
							high = middle - 1;
					}
					cut = std::string(text, keep ? ends[keep - 1] : 0);
					while (!cut.empty() && cut.back() == ' ')
						cut.pop_back();
					cut += "…";
					shown = ForjaLang::Visual(cut.c_str());
				}
			}
			draw->AddText(font, pixels, position, color, shown);
		}
		// 570 in the app: the same in two lines when it doesn't fit in one (what an achievement asks for). How many it took.
		int DrawTwoLines(ImDrawList* draw, ImFont* font, float pixels, ImVec2 position, ImU32 color, const std::string& text, float max_width)
		{
			const char* const end = text.c_str() + text.size();
			if (text.empty() || TextWidth(font, pixels, text.c_str()) <= max_width)
			{
				DrawText(draw, font, pixels, position, color, text.c_str());
				return 1;
			}
			const char* const cut = font->CalcWordWrapPosition(pixels, text.c_str(), end, max_width);
			DrawText(draw, font, pixels, position, color, std::string(text.c_str(), cut).c_str(), max_width);
			const char* rest = cut;
			while (rest < end && (*rest == ' ' || *rest == '\n'))
				rest++;
			DrawText(draw, font, pixels, ImVec2(position.x, position.y + pixels * 1.25f), color, rest, max_width);
			return 2;
		}

		// 570 in the app: the game's achievements, on the right of the pause panel. The GS thread's copy, only the rows on the page.
		constexpr size_t AchievementRows = 8;
		bool s_achievements_visible = false;
		std::string s_achievements_game, s_achievements_summary, s_achievements_place;
		std::vector<ForjaLogros::Logro> s_achievements;
		size_t s_achievements_focus = 0;

		void DrawAchievementList(ImDrawList* draw, ImFont* font, float scale)
		{
			if (!s_achievements_visible)
				return;
			const auto point = [scale](float x, float y) { return ImVec2(x * scale, y * scale); };
			const ImU32 white = IM_COL32(239, 246, 253, 255), muted = IM_COL32(152, 176, 196, 255), accent = IM_COL32(45, 153, 255, 255),
						gold = IM_COL32(255, 200, 87, 255);
			constexpr float X = 884, W = 1000, Y = 34, H = 1012, TOP = 164, PITCH = 104, ROW = 96;
			draw->AddRectFilled(point(X, Y), point(X + W, Y + H), IM_COL32(7, 20, 34, 238), 14.0f * scale);
			draw->AddRect(point(X, Y), point(X + W, Y + H), IM_COL32(36, 127, 204, 200), 14.0f * scale, 1.5f * scale, 0);
			DrawText(draw, font, 30.0f * scale, point(X + 30, Y + 22), white, s_achievements_game.c_str(), (W - 60.0f) * scale);
			DrawText(draw, font, 19.0f * scale, point(X + 30, Y + 70), gold, s_achievements_summary.c_str(), (W - 220.0f) * scale);
			const float place_w = TextWidth(font, 17.0f * scale, s_achievements_place.c_str()) / scale;
			DrawText(draw, font, 17.0f * scale, point(X + W - 30 - place_w, Y + 71), muted, s_achievements_place.c_str());
			draw->AddLine(point(X + 30, Y + 112), point(X + W - 30, Y + 112), IM_COL32(38, 103, 157, 150), 1.0f * scale);
			for (size_t i = 0; i < s_achievements.size(); i++)
			{
				const ForjaLogros::Logro& one = s_achievements[i];
				const float y = TOP + static_cast<float>(i) * PITCH;
				const bool focused = i == s_achievements_focus;
				draw->AddRectFilled(point(X + 18, y), point(X + W - 18, y + ROW), focused ? IM_COL32(20, 77, 125, 235) : IM_COL32(16, 36, 56, 200), 10.0f * scale);
				if (focused)
					draw->AddRect(point(X + 18, y), point(X + W - 18, y + ROW), accent, 10.0f * scale, 2.0f * scale, 0);
				if (ImTextureData* const badge = ForjaLogros::Textura(one.icono))
					draw->AddImage(badge->GetTexRef(), point(X + 30, y + 12), point(X + 102, y + 84));
				else
					draw->AddRectFilled(point(X + 30, y + 12), point(X + 102, y + 84), IM_COL32(38, 60, 82, 255), 6.0f * scale);
				const std::string points = ForjaLang::F(TF("%u puntos"), one.puntos);
				const std::string state = one.ganado ? std::string(T("Ganado")) : one.avance;
				const float side = 150.0f;
				DrawText(draw, font, 22.0f * scale, point(X + 120, y + 9), one.ganado ? gold : white, one.titulo.c_str(), (W - 180.0f - side) * scale);
				DrawTwoLines(draw, font, 16.0f * scale, point(X + 120, y + 44), muted, one.detalle, (W - 180.0f - side) * scale);
				const float points_w = std::min(TextWidth(font, 18.0f * scale, points.c_str()) / scale, side);
				DrawText(draw, font, 18.0f * scale, point(X + W - 34 - points_w, y + 17), white, points.c_str(), side * scale);
				const float state_w = std::min(TextWidth(font, 17.0f * scale, state.c_str()) / scale, side);
				DrawText(draw, font, 17.0f * scale, point(X + W - 34 - state_w, y + 52), one.ganado ? gold : accent, state.c_str(), side * scale);
			}
			DrawText(draw, font, 17.0f * scale, point(X + 30, Y + H - 38), muted, T("Arriba/Abajo: elegir     L1 / R1: otra página     Círculo: volver"), (W - 60.0f) * scale);
		}

		// 579 in the app: what each button of the controller does in the game, on the right of the pause panel. The GS thread's copy.
		bool s_buttons_visible = false;
		std::string s_buttons_game;
		ForjaBotones::Mapa s_buttons_map = ForjaBotones::Normal();
		unsigned s_buttons_focus = 0;

		// A button's name as the console's controller has it, or as the PS2's (its last two are START and SELECT).
		const char* ButtonName(unsigned button, bool ps2)
		{
			static constexpr const char* names[ForjaBotones::Cuantos] = {"X", N_("Círculo"), N_("Cuadrado"), N_("Triángulo"), "L1", "R1", "L2", "R2",
				"L3", "R3", "OPTIONS", N_("Panel táctil"), N_("Cruceta arriba"), N_("Cruceta abajo"), N_("Cruceta izquierda"), N_("Cruceta derecha")};
			if (ps2 && button == ForjaBotones::Opciones)
				return "START";
			if (ps2 && button == ForjaBotones::Panel)
				return "SELECT";
			return button < ForjaBotones::Cuantos ? T(names[button]) : "";
		}

		void DrawButtonList(ImDrawList* draw, ImFont* font, float scale)
		{
			if (!s_buttons_visible)
				return;
			const auto point = [scale](float x, float y) { return ImVec2(x * scale, y * scale); };
			const ImU32 white = IM_COL32(239, 246, 253, 255), muted = IM_COL32(152, 176, 196, 255), accent = IM_COL32(45, 153, 255, 255),
						gold = IM_COL32(255, 200, 87, 255);
			constexpr float X = 884, W = 1000, Y = 34, H = 1012, TOP = 178, PITCH = 48, ROW = 44, MIDDLE = X + 430;
			draw->AddRectFilled(point(X, Y), point(X + W, Y + H), IM_COL32(7, 20, 34, 238), 14.0f * scale);
			draw->AddRect(point(X, Y), point(X + W, Y + H), IM_COL32(36, 127, 204, 200), 14.0f * scale, 1.5f * scale, 0);
			DrawText(draw, font, 30.0f * scale, point(X + 30, Y + 22), white, T("Botones del mando"), (W - 60.0f) * scale);
			DrawText(draw, font, 19.0f * scale, point(X + 30, Y + 68), gold, s_buttons_game.c_str(), (W - 60.0f) * scale);
			DrawText(draw, font, 17.0f * scale, point(X + 34, Y + 110), muted, T("En tu mando"), 380.0f * scale);
			DrawText(draw, font, 17.0f * scale, point(MIDDLE + 60, Y + 110), muted, T("En el juego"), 400.0f * scale);
			for (unsigned i = 0; i < ForjaBotones::Cuantos; i++)
			{
				const float y = TOP + static_cast<float>(i) * PITCH;
				const bool focused = i == s_buttons_focus, changed = s_buttons_map[i] != i;
				draw->AddRectFilled(point(X + 18, y), point(X + W - 18, y + ROW), focused ? IM_COL32(20, 77, 125, 235) : IM_COL32(16, 36, 56, 200), 8.0f * scale);
				if (focused)
					draw->AddRect(point(X + 18, y), point(X + W - 18, y + ROW), accent, 8.0f * scale, 2.0f * scale, 0);
				DrawText(draw, font, 21.0f * scale, point(X + 34, y + 9), white, ButtonName(i, false), 380.0f * scale);
				const std::string name = ButtonName(s_buttons_map[i], true);
				const std::string value = focused ? "<  " + name + "  >" : name;
				DrawText(draw, font, 21.0f * scale, point(MIDDLE + 60, y + 9), changed ? gold : muted, value.c_str(), 480.0f * scale);
			}
			DrawText(draw, font, 17.0f * scale, point(X + 30, Y + H - 72), muted,
				T("Al cambiar un botón, el que hacía eso toma su lugar. Se guarda para este juego"), (W - 60.0f) * scale);
			DrawText(draw, font, 17.0f * scale, point(X + 30, Y + H - 38), muted,
				T("Izquierda/Derecha: cambiar     Cuadrado: todos como antes     Círculo: volver"), (W - 60.0f) * scale);
		}

		bool s_loading_visible = false;
		bool s_loading_carousel = false;
		unsigned s_loading_progress = 0;
		float s_loading_carousel_phase = 0.0f;
		std::string s_loading_status;
		bool s_intro_visible = false;
		std::shared_ptr<CoverImage> s_intro_frame;
		ImTextureData* s_intro_texture = nullptr;
		// One atomic snapshot shared by CPU and GS; field widths are defined
		// in InGameMenuState.h so publication and rendering stay consistent.
		std::atomic<std::uint64_t> s_in_game_state{0};
		std::string s_status;
		std::string s_disc_state; // 705 in the app: what the drive is at, in the Disc panel's big text
		bool s_disc_no_use = false;
		std::vector<CoverTexture> s_cover_textures;
		std::vector<UiImage> s_ui_images;

		std::shared_ptr<CoverImage> LoadImageFile(const std::string& image_path, const char* kind, bool log_success = true)
		{
			int width = 0, height = 0, channels = 0;
			unsigned char* decoded = stbi_load(image_path.c_str(), &width, &height, &channels, 4);
			if (!decoded || width <= 0 || height <= 0 || static_cast<size_t>(width) * static_cast<size_t>(height) > 8 * 1024 * 1024)
			{
				if (decoded)
					stbi_image_free(decoded);
				ProbeLog("Game menu: invalid or oversized %s %s\n", kind, image_path.c_str());
				return {};
			}
			auto cover = std::make_shared<CoverImage>();
			cover->path = image_path;
			cover->width = width;
			cover->height = height;
			cover->pixels.assign(decoded, decoded + static_cast<size_t>(width) * static_cast<size_t>(height) * 4);
			stbi_image_free(decoded);
			if (log_success)
				ProbeLog("Game menu: %s loaded %s (%dx%d)\n", kind, image_path.c_str(), width, height);
			return cover;
		}

		// Forja SX2 (compilation 59): a cover at the size it is drawn. Every game's cover stays decoded while the library is open,
		// and one of 512x736 takes 1.4 MB: 200 games would take ~290 MB, about all the memory the app has free (337 MB when the VM
		// starts). Shrunk to fit 300x424 (the card is 270x382, the Disc panel's 340x480), with each pixel the average of the ones
		// it covers, it takes ~0.5 MB.
		std::shared_ptr<CoverImage> ShrinkCover(std::shared_ptr<CoverImage> cover)
		{
			constexpr int max_w = 300, max_h = 424;
			if (!cover || (cover->width <= max_w && cover->height <= max_h))
				return cover;
			const float fit = std::min(static_cast<float>(max_w) / cover->width, static_cast<float>(max_h) / cover->height);
			const int w = std::max(1, static_cast<int>(cover->width * fit)), h = std::max(1, static_cast<int>(cover->height * fit));
			std::vector<unsigned char> pixels(static_cast<size_t>(w) * h * 4);
			for (int y = 0; y < h; y++)
			{
				const int y0 = y * cover->height / h, y1 = std::max(y0 + 1, (y + 1) * cover->height / h);
				for (int x = 0; x < w; x++)
				{
					const int x0 = x * cover->width / w, x1 = std::max(x0 + 1, (x + 1) * cover->width / w);
					unsigned sum[4] = {};
					for (int sy = y0; sy < y1; sy++)
						for (int sx = x0; sx < x1; sx++)
							for (int c = 0; c < 4; c++)
								sum[c] += cover->pixels[(static_cast<size_t>(sy) * cover->width + sx) * 4 + c];
					const unsigned count = static_cast<unsigned>((y1 - y0) * (x1 - x0));
					for (int c = 0; c < 4; c++)
						pixels[(static_cast<size_t>(y) * w + x) * 4 + c] = static_cast<unsigned char>(sum[c] / count);
				}
			}
			cover->width = w;
			cover->height = h;
			cover->pixels = std::move(pixels);
			return cover;
		}

		std::shared_ptr<CoverImage> LoadCover(const std::string& name)
		{
			const size_t dot = name.find_last_of('.');
			if (dot == std::string::npos)
				return {};
			const std::string stem = name.substr(0, dot);
			const char* const extensions[] = {".png", ".jpg", ".jpeg", ".PNG", ".JPG", ".JPEG"};
			for (const char* extension : extensions)
			{
				const std::string candidate = std::string(CoversDirectory) + "/" + stem + extension;
				struct stat info{};
				if (stat(candidate.c_str(), &info) == 0 && S_ISREG(info.st_mode) && info.st_size > 0)
					return ShrinkCover(LoadImageFile(candidate, "cover"));
			}
			return {};
		}

		// Read the disc serial from the image instead of guessing from its display
		// name. This keeps automatic cover downloads working for ISO, BIN and CHD.
		void ReadImageInfo(Item& item)
		{
			if (item.path.empty())
				return;
			GameList::Entry entry;
			if (!GameList::PopulateEntryFromPath(item.path, &entry))
			{
				ProbeLog("Game menu: metadata unavailable for %s\n", item.path.c_str());
				return;
			}
			item.platform = entry.type == GameList::EntryType::PS1Disc ? GamePlatform::PS1 :
				entry.type == GameList::EntryType::PS2Disc ? GamePlatform::PS2 : GamePlatform::Unknown;
			item.crc = entry.crc;
			item.serial = entry.serial;
			std::transform(item.serial.begin(), item.serial.end(), item.serial.begin(), [](unsigned char c) {
				return static_cast<char>(std::toupper(c));
			});
			ProbeLog("Game menu: image metadata %s -> serial=%s platform=%s\n", item.path.c_str(), item.serial.c_str(),
				item.platform == GamePlatform::PS1 ? "PS1" : item.platform == GamePlatform::PS2 ? "PS2" : "unknown");
		}

		void LoadUiAssets()
		{
			if (!s_ui_images.empty())
				return;
			static constexpr const char* names[] = {
				"menu_logo", "menu_biblioteca", "menu_disc", "menu_recentes", "menu_favoritos", "menu_usb", "menu_juegos", "menu_configuracoes", "status_controle",
				"controle_x", "controle_bola", "controle_options", "controle_quadrado", "controle_triangulo", "controle_l1", "controle_r1",
				"navegacao_esquerda", "navegacao_direita", "loading_carousel_1", "loading_carousel_2",
				"loading_carousel_3", "loading_carousel_4"};
			for (const char* name : names)
			{
				const std::string path = std::string(UiAssetsDirectory) + "/" + name + ".png";
				s_ui_images.push_back({name, LoadImageFile(path, "UI asset")});
			}
			// (AI-assisted) Reuse the package background at runtime so the PS4 tile
			// and emulator loading screen always show the exact same artwork.
			// Forja SX2: sce_sys/pic1.png lives in the package header, not in the app's file system, so
			// /app0/sce_sys/pic1.png never opened ("invalid or oversized loading background" on every boot).
			// The same artwork ships as a UI asset instead.
			s_ui_images.push_back({"loading_background",
				LoadImageFile(std::string(UiAssetsDirectory) + "/loading_background.png", "loading background")});
			ProbeLog("Game menu: loaded %zu UI button assets\n", s_ui_images.size());
		}

		std::shared_ptr<CoverImage> FindUiAsset(const char* name)
		{
			for (const UiImage& image : s_ui_images)
				if (image.name == name)
					return image.source;
			return {};
		}

		void ClearCoverTextures()
		{
			for (CoverTexture& cover : s_cover_textures)
			{
				if (!cover.texture)
					continue;
				if (GSTexture* texture = static_cast<GSTexture*>(cover.texture->BackendUserData); texture && g_gs_device)
					g_gs_device->Recycle(texture);
				if (ImGui::GetCurrentContext())
					ImGui::UnregisterUserTexture(cover.texture);
				delete cover.texture;
			}
			s_cover_textures.clear();
		}

		void ClearIntroTexture()
		{
			if (!s_intro_texture)
				return;
			if (GSTexture* texture = static_cast<GSTexture*>(s_intro_texture->BackendUserData); texture && g_gs_device)
				g_gs_device->Recycle(texture);
			if (ImGui::GetCurrentContext())
				ImGui::UnregisterUserTexture(s_intro_texture);
			delete s_intro_texture;
			s_intro_texture = nullptr;
		}

		ImTextureData* GetIntroTexture()
		{
			if (s_intro_texture || !s_intro_frame)
				return s_intro_texture;
			s_intro_texture = new ImTextureData();
			s_intro_texture->Create(ImTextureFormat_RGBA32, s_intro_frame->width, s_intro_frame->height);
			std::memcpy(s_intro_texture->Pixels, s_intro_frame->pixels.data(), s_intro_frame->pixels.size());
			s_intro_texture->UseColors = true;
			ImGui::RegisterUserTexture(s_intro_texture);
			return s_intro_texture;
		}

		ImTextureData* GetCoverTexture(const std::shared_ptr<CoverImage>& source)
		{
			if (!source)
				return nullptr;
			for (const CoverTexture& cover : s_cover_textures)
			{
				if (cover.source && cover.source->path == source->path)
					return cover.texture;
			}
			auto* texture = new ImTextureData();
			texture->Create(ImTextureFormat_RGBA32, source->width, source->height);
			std::memcpy(texture->Pixels, source->pixels.data(), source->pixels.size());
			texture->UseColors = true;
			ImGui::RegisterUserTexture(texture);
			s_cover_textures.push_back({source, texture});
			return texture;
		}

		void ScanFolder(const char* folder, std::vector<Item>& items)
		{
			const size_t before = items.size();
			if (DIR* dir = opendir(folder))
			{
				while (dirent* entry = readdir(dir))
				{
					const std::string name(entry->d_name);
					if (!HasGameExtension(name))
						continue;
					const size_t dot = name.find_last_of('.');
					const std::string path = std::string(folder) + "/" + name;
					struct stat info{};
					if (stat(path.c_str(), &info) == 0 && S_ISREG(info.st_mode) && info.st_size > 0)
					{
						Item item{name.substr(0, dot), path, LoadCover(name), false, {}};
						ReadImageInfo(item);
						if (!item.cover && !item.serial.empty())
							item.cover = LoadCover(item.serial + ".iso");
						items.push_back(std::move(item));
					}
				}
				closedir(dir);
			}
			else
				ProbeLog("Game menu: cannot open %s (errno %d)\n", folder, errno);
			ProbeLog("Game menu: found %zu .iso/.bin/.chd/.cso/.zso/.gz files in %s\n", items.size() - before, folder);
		}

		std::vector<Item> Scan()
		{
			std::vector<Item> items;
			// Compilation 97: the folder picked in Settings, besides the internal one. A drive not plugged in just lists nothing.
			// Compilation 98: or only one of the two.
			const ForjaSettings::Values settings = ForjaSettings::Load();
			if (settings.games_source != 2)
				ScanFolder(Directory, items);
			if (settings.games_source != 1 && settings.games_folder[0] && std::strcmp(settings.games_folder, Directory) != 0)
				ScanFolder(settings.games_folder, items);
			std::sort(items.begin(), items.end(), [](const Item& a, const Item& b) { return a.name < b.name; });
			orbis_stage("game library listed (covers loaded)");
			return items;
		}

		// Forja SX2 (2026-12-22): the automatic test's game by its serial: every image in the folder that has it (a mod or a
		// translation can keep the original's serial). Without covers: Scan decodes every one.
		void FindSerialInFolder(const char* folder, const std::string& serial, std::vector<Item>& found)
		{
			DIR* dir = opendir(folder);
			if (!dir)
				return;
			while (dirent* entry = readdir(dir))
			{
				const std::string name(entry->d_name);
				if (!HasGameExtension(name))
					continue;
				const std::string path = std::string(folder) + "/" + name;
				struct stat info{};
				if (stat(path.c_str(), &info) != 0 || !S_ISREG(info.st_mode) || info.st_size <= 0)
					continue;
				Item item{name.substr(0, name.find_last_of('.')), path, {}, false, {}};
				ReadImageInfo(item);
				if (item.serial == serial)
					found.push_back(std::move(item));
			}
			closedir(dir);
		}

		bool ContainsPath(const std::vector<std::string>& paths, const std::string& path)
		{
			return std::find(paths.begin(), paths.end(), path) != paths.end();
		}

		std::vector<std::string> LoadPathList(const char* filename)
		{
			std::vector<std::string> paths;
			FILE* file = std::fopen(filename, "rb");
			if (!file)
				return paths;
			char line[1024];
			while (std::fgets(line, sizeof(line), file))
			{
				std::string path(line);
				while (!path.empty() && (path.back() == '\n' || path.back() == '\r'))
					path.pop_back();
				if (!path.empty() && !ContainsPath(paths, path))
					paths.push_back(std::move(path));
			}
			std::fclose(file);
			return paths;
		}

		bool SavePathList(const char* filename, const std::vector<std::string>& paths)
		{
			const std::string temporary = std::string(filename) + ".tmp";
			FILE* file = std::fopen(temporary.c_str(), "wb");
			if (!file)
				return false;
			bool success = true;
			for (const std::string& path : paths)
				success = success && std::fprintf(file, "%s\n", path.c_str()) >= 0;
			success = std::fclose(file) == 0 && success;
			if (success)
				success = std::rename(temporary.c_str(), filename) == 0;
			if (!success)
				std::remove(temporary.c_str());
			return success;
		}

		std::vector<Item> BuildView(const std::vector<Item>& library, LibraryView view,
			const std::vector<std::string>& favorites, const std::vector<std::string>& recent)
		{
			std::vector<Item> items;
			if (view == LibraryView::Disc)
			{
				// Detection is asynchronous; the CPU publishes the result when it is ready.
			}
			else if (view == LibraryView::Recent)
			{
				for (const std::string& path : recent)
				{
					const auto found = std::find_if(library.begin(), library.end(), [&](const Item& item) { return item.path == path; });
					if (found != library.end())
					{
						items.push_back(*found);
						items.back().favorite = ContainsPath(favorites, path);
					}
				}
			}
			else if (view == LibraryView::Library || view == LibraryView::Favorites)
			{
				for (Item item : library)
				{
					item.favorite = ContainsPath(favorites, item.path);
					if (view == LibraryView::Library || item.favorite)
						items.push_back(std::move(item));
				}
			}
			if (items.empty())
			{
				const char* message = view == LibraryView::Disc      ? T("No se detectó ningún disco") :
				                      view == LibraryView::Recent    ? T("No hay juegos recientes") :
				                      view == LibraryView::Favorites ? T("No hay juegos favoritos") :
				                      view == LibraryView::Storage   ? T("Memoria interna o USB") :
				                      view == LibraryView::Online    ? T("En línea") :
				                      view == LibraryView::GameSettings ? T("Ajustes de juegos (valen para todos)") :
				                      view == LibraryView::EmulatorSettings ? T("Ajustes del emulador") :
				                      view == LibraryView::Styles ? T("Estilos del menú") :
				                                                       T("No se encontraron juegos");
				items.push_back({message, {}, {}, false});
			}
			return items;
		}

		void Publish(const std::vector<Item>& items, LibraryView view)
		{
			MTGS::RunOnGSThread([items, view]() {
				// Forja SX2: the textures (covers, icons, the logo, the 1920x1080 loading background) are kept across view changes;
				// clearing them on every change re-uploaded ~16 MB each time. They are let go only once there are many covers.
				if (s_cover_textures.size() > 64)
					ClearCoverTextures();
				if (g_gs_device)
					ProbeLog("Game menu: GPU texture pool %.1f MB, %zu menu textures\n",
						static_cast<double>(g_gs_device->GetPoolMemoryUsage()) / (1024.0 * 1024.0), s_cover_textures.size());
				s_items = items;
				s_library_view = view;
				s_loading_visible = false;
				s_loading_carousel = false;
				s_intro_visible = false;
				s_visible = true;
			});
		}

		void Present(size_t selected, const std::string& status, bool connected, bool sidebar_focused,
			bool exit_dialog_visible, bool exit_confirm, bool update_dialog_visible = false, bool update_confirm = false)
		{
			MTGS::RunOnGSThread([selected, status, connected, sidebar_focused, exit_dialog_visible, exit_confirm, update_dialog_visible,
									update_confirm]() {
				s_connected = connected;
				s_sidebar_focused = sidebar_focused;
				s_exit_dialog_visible = exit_dialog_visible;
				s_exit_confirm = exit_confirm;
				s_update_dialog_visible = update_dialog_visible;
				s_update_confirm = update_confirm;
				s_selected = selected;
				s_status = status;
				GSPresentCurrentFrame();
			});
			// The PS4 window is surfaceless, so MTGS's generic idle loop does not present.
			// Keep at most one menu frame queued. Transition to the VM needs console testing.
			MTGS::WaitGS(false);
		}

		void PresentStartupLoading(unsigned progress, float carousel_phase)
		{
			MTGS::RunOnGSThread([progress, carousel_phase]() {
				s_visible = false;
				s_intro_visible = false;
				s_loading_visible = true;
				s_loading_carousel = true;
				s_loading_progress = std::min(progress, 100u);
				s_loading_carousel_phase = carousel_phase;
				s_loading_status = T("Cargando...");
				GSPresentCurrentFrame();
			});
			MTGS::WaitGS(false);
		}

		void PresentIntroFrame(const std::shared_ptr<CoverImage>& frame)
		{
			MTGS::RunOnGSThread([frame]() {
				ClearIntroTexture();
				s_intro_frame = frame;
				s_loading_visible = false;
				s_loading_carousel = false;
				s_intro_visible = static_cast<bool>(frame);
				GSPresentCurrentFrame();
			});
			MTGS::WaitGS(false);
		}

		void HideIntro()
		{
			MTGS::RunOnGSThread([]() {
				s_intro_visible = false;
				s_intro_frame.reset();
				ClearIntroTexture();
			});
			MTGS::WaitGS(false);
		}

		class IntroAudio
		{
		public:
			bool Start()
			{
				const std::string path = std::string(IntroDirectory) + "/audio_s16le_48k_stereo.pcm";
				FILE* file = std::fopen(path.c_str(), "rb");
				if (!file)
				{
					ProbeLog("Startup intro: audio file unavailable %s\n", path.c_str());
					return false;
				}
				std::fseek(file, 0, SEEK_END);
				const long bytes = std::ftell(file);
				std::rewind(file);
				if (bytes <= 0 || (bytes % sizeof(int16_t)) != 0)
				{
					std::fclose(file);
					ProbeLog("Startup intro: invalid audio size=%ld\n", bytes);
					return false;
				}
				m_samples.resize(static_cast<size_t>(bytes) / sizeof(int16_t));
				const size_t read = std::fread(m_samples.data(), 1, static_cast<size_t>(bytes), file);
				std::fclose(file);
				if (read != static_cast<size_t>(bytes))
				{
					ProbeLog("Startup intro: short audio read=%zu expected=%ld\n", read, bytes);
					m_samples.clear();
					return false;
				}

				const int module = sceSysmoduleLoadModuleInternal(ORBIS_SYSMODULE_INTERNAL_AUDIOOUT);
				const int init = sceAudioOutInit();
				m_handle = sceAudioOutOpen(ORBIS_USER_SERVICE_USER_ID_SYSTEM, ORBIS_AUDIO_OUT_PORT_TYPE_MAIN,
					0, Grain, 48000, ORBIS_AUDIO_OUT_PARAM_FORMAT_S16_STEREO);
				ProbeLog("Startup intro: audio module=%#x init=%#x open=%#x samples=%zu\n",
					module, init, m_handle, m_samples.size());
				if (m_handle < 0)
					return false;
				int32_t levels[2] = {32768, 32768};
				sceAudioOutSetVolume(m_handle, 0x3, levels);
				pthread_attr_t attr;
				int result = pthread_attr_init(&attr);
				if (result == 0)
				{
					result = pthread_attr_setstacksize(&attr, 256 * 1024);
					if (result == 0)
						result = pthread_create(&m_thread, &attr, ThreadEntry, this);
					pthread_attr_destroy(&attr);
				}
				if (result != 0)
				{
					sceAudioOutClose(m_handle);
					m_handle = -1;
					ProbeLog("Startup intro: audio thread failed=%d\n", result);
					return false;
				}
				m_started = true;
				return true;
			}

			// The intro was skipped: the sound fades in ~40 ms instead of playing to its end.
			void Stop() { m_stop.store(true, std::memory_order_relaxed); }

			void Finish()
			{
				if (m_started)
				{
					pthread_join(m_thread, nullptr);
					m_started = false;
				}
				if (m_handle >= 0)
				{
					const int result = sceAudioOutClose(m_handle);
					ProbeLog("Startup intro: audio close=%#x\n", result);
					m_handle = -1;
				}
			}

			~IntroAudio() { Finish(); }

		private:
			static constexpr size_t Grain = 512;
			static constexpr unsigned FadeGrains = 4;
			static void* ThreadEntry(void* context)
			{
				static_cast<IntroAudio*>(context)->Run();
				return nullptr;
			}

			void Run()
			{
				alignas(64) int16_t buffer[Grain * 2]{};
				unsigned fade = FadeGrains;
				for (size_t offset = 0; offset < m_samples.size() && fade > 0; offset += Grain * 2)
				{
					const size_t count = std::min(Grain * 2, m_samples.size() - offset);
					std::memset(buffer, 0, sizeof(buffer));
					std::memcpy(buffer, m_samples.data() + offset, count * sizeof(int16_t));
					if (m_stop.load(std::memory_order_relaxed))
					{
						constexpr float step = 1.0f / static_cast<float>(FadeGrains * Grain);
						const float from = static_cast<float>(fade) / static_cast<float>(FadeGrains);
						for (size_t i = 0; i < Grain * 2; i++)
							buffer[i] = static_cast<int16_t>(static_cast<float>(buffer[i]) * (from - static_cast<float>(i / 2) * step));
						fade--;
					}
					const int result = sceAudioOutOutput(m_handle, buffer);
					if (result < 0)
					{
						ProbeLog("Startup intro: audio output failed=%#x offset=%zu\n", result, offset);
						break;
					}
				}
				sceAudioOutOutput(m_handle, nullptr);
			}

			std::vector<int16_t> m_samples;
			int m_handle = -1;
			pthread_t m_thread{};
			bool m_started = false;
			std::atomic<bool> m_stop{false};
		};

		// Forja SX2 (2026-12-23): the intro's frames, decoded ahead by three threads. They were decoded one by one on this thread, each
		// right before it was shown: a frame that took longer than 33 ms made the video longer and left it behind its sound. Up to
		// Ahead frames wait decoded (3.7 MB each), and every one is let go once shown.
		class IntroFrames
		{
		public:
			explicit IntroFrames(unsigned count)
				: m_count(count)
			{
				pthread_attr_t attr;
				if (pthread_attr_init(&attr) != 0)
					return;
				if (pthread_attr_setstacksize(&attr, 512 * 1024) == 0)
				{
					for (Worker& worker : m_workers)
					{
						worker.owner = this;
						worker.started = pthread_create(&worker.thread, &attr, ThreadEntry, &worker) == 0;
						m_running += worker.started ? 1 : 0;
					}
				}
				pthread_attr_destroy(&attr);
				if (!m_running)
					ProbeLog("Startup intro: no thread to read the frames\n");
			}

			~IntroFrames()
			{
				{
					std::lock_guard lock(m_mutex);
					m_stop = true;
				}
				m_wake.notify_all();
				for (Worker& worker : m_workers)
					if (worker.started)
						pthread_join(worker.thread, nullptr);
			}

			bool Running() const { return m_running > 0; }

			// The newest decoded frame after `shown` and up to `wanted`, or null if none is ready. The ones before it are dropped.
			std::shared_ptr<CoverImage> Newest(unsigned shown, unsigned wanted, unsigned& index)
			{
				std::shared_ptr<CoverImage> found;
				bool moved = false;
				{
					std::lock_guard lock(m_mutex);
					index = 0;
					moved = m_wanted != wanted;
					m_wanted = wanted; // behind the clock, the threads jump to the frame it asks for
					for (const Ready& ready : m_ready)
						if (ready.index > std::max(shown, index) && ready.index <= wanted)
							index = ready.index;
					if (index)
					{
						for (Ready& ready : m_ready)
							if (ready.index == index)
								found = std::move(ready.image);
						m_shown = index;
						m_ready.erase(std::remove_if(m_ready.begin(), m_ready.end(), [&](const Ready& ready) { return ready.index <= m_shown; }),
							m_ready.end());
					}
				}
				if (found || moved)
					m_wake.notify_all();
				return found;
			}

		private:
			static constexpr unsigned Ahead = 6;
			struct Ready
			{
				unsigned index;
				std::shared_ptr<CoverImage> image;
			};
			struct Worker
			{
				IntroFrames* owner = nullptr;
				pthread_t thread{};
				bool started = false;
			};

			static void* ThreadEntry(void* context)
			{
				Worker* worker = static_cast<Worker*>(context);
				// The menu's own thread is on core 2, the GS on 4 and the audio on 5.
				static constexpr int cores[] = {0, 1, 3};
				PS4ThreadAffinity::PinCurrentThread("intro frames", cores[worker - worker->owner->m_workers]);
				worker->owner->Run();
				return nullptr;
			}

			void Run()
			{
				std::unique_lock lock(m_mutex);
				for (;;)
				{
					m_wake.wait(lock, [this]() { return m_stop || m_next > m_count || m_next < std::max(m_shown + 1, m_wanted) + Ahead; });
					if (m_stop || m_next > m_count)
						return;
					const unsigned index = std::max(m_next, m_wanted); // never past the last one: the caller limits it
					m_next = index + 1;
					lock.unlock();
					char path[160];
					std::snprintf(path, sizeof(path), "%s/frame_%03u.jpg", IntroDirectory, index);
					auto image = LoadImageFile(path, "intro frame", false);
					lock.lock();
					if (image && index > m_shown)
						m_ready.push_back({index, std::move(image)});
				}
			}

			const unsigned m_count;
			std::mutex m_mutex; // guards the ones below
			std::condition_variable m_wake;
			std::vector<Ready> m_ready;
			unsigned m_next = 1;
			unsigned m_shown = 0;
			unsigned m_wanted = 1;
			bool m_stop = false;
			unsigned m_running = 0;
			Worker m_workers[3];
		};

		// A button pressed during the startup takes the player straight to the library. One held since before does not count.
		class StartupSkip
		{
		public:
			explicit StartupSkip(int& pad)
				: m_pad(pad)
			{
			}

			bool Pressed()
			{
				if (m_pad < 0 && m_timer.GetTimeSeconds() >= m_next_open)
				{
					m_next_open = m_timer.GetTimeSeconds() + 1.0;
					OrbisUserServiceUserId user = 0;
					if (sceUserServiceGetInitialUser(&user) == 0)
						m_pad = scePadOpen(user, 0, 0, nullptr);
				}
				OrbisPadData data{};
				if (m_pad < 0 || scePadReadState(m_pad, &data) != 0 || !data.connected)
					return m_skipped;
				constexpr u32 any = ORBIS_PAD_BUTTON_CROSS | ORBIS_PAD_BUTTON_CIRCLE | ORBIS_PAD_BUTTON_SQUARE | ORBIS_PAD_BUTTON_TRIANGLE |
				                    ORBIS_PAD_BUTTON_OPTIONS;
				const u32 buttons = data.buttons;
				m_skipped = m_skipped || (buttons & ~m_previous & any) != 0;
				m_previous = buttons;
				return m_skipped;
			}

		private:
			int& m_pad;
			Common::Timer m_timer;
			double m_next_open = 0.0;
			u32 m_previous = ~0u;
			bool m_skipped = false;
		};

		void PlayStartupSequence(int& pad)
		{
			ProbeLog("STAGE: branded startup loading\n");
			unsigned frame_count = 0;
			double fps = 0.0;
			const std::string manifest_path = std::string(IntroDirectory) + "/manifest.txt";
			if (FILE* manifest = std::fopen(manifest_path.c_str(), "r"))
			{
				char line[96];
				while (std::fgets(line, sizeof(line), manifest))
				{
					unsigned value = 0;
					double decimal = 0.0;
					if (std::sscanf(line, "frames=%u", &value) == 1)
						frame_count = value;
					else if (std::sscanf(line, "fps=%lf", &decimal) == 1)
						fps = decimal;
				}
				std::fclose(manifest);
			}
			const bool valid = frame_count > 0 && frame_count <= 300 && fps >= 1.0 && fps <= 60.0;
			if (!valid)
				ProbeLog("Startup intro: invalid manifest frames=%u fps=%.3f\n", frame_count, fps);
			// The first frames are read while the loading bar fills.
			IntroFrames frames(valid ? frame_count : 0);
			StartupSkip skip(pad);
			constexpr double loading_seconds = 2.35;
			Common::Timer loading_timer;
			while (!skip.Pressed())
			{
				const double elapsed = loading_timer.GetTimeSeconds();
				const unsigned progress = static_cast<unsigned>(std::min(elapsed / loading_seconds, 1.0) * 100.0);
				PresentStartupLoading(progress, static_cast<float>(elapsed * 275.0));
				if (elapsed >= loading_seconds)
					break;
				Threading::Sleep(16);
			}

			if (!valid || !frames.Running() || skip.Pressed())
			{
				if (valid)
					ProbeLog("Startup intro: skipped before it started\n");
				HideIntro();
				return;
			}
			ProbeLog("STAGE: startup intro video\n");
			unsigned shown = 0;
			std::shared_ptr<CoverImage> frame;
			for (Common::Timer wait; !(frame = frames.Newest(0, 1, shown)) && wait.GetTimeSeconds() < 1.0;)
				Threading::Sleep(1);
			if (!frame)
			{
				ProbeLog("Startup intro: first frame unavailable; continuing to library\n");
				HideIntro();
				return;
			}
			PresentIntroFrame(frame);
			frame.reset();
			IntroAudio audio;
			audio.Start();
			// The clock is in charge: a late frame is dropped, so the intro never lasts longer than its frames say.
			const double seconds = static_cast<double>(frame_count) / fps;
			unsigned dropped = 0;
			Common::Timer video_timer;
			for (double now = 0.0; now < seconds && !skip.Pressed(); now = video_timer.GetTimeSeconds())
			{
				const unsigned wanted = std::min(static_cast<unsigned>(now * fps) + 1, frame_count);
				unsigned index = 0;
				if (wanted > shown)
					frame = frames.Newest(shown, wanted, index);
				if (!frame)
				{
					Threading::Sleep(1);
					continue;
				}
				dropped += index - shown - 1;
				shown = index;
				PresentIntroFrame(frame);
				frame.reset();
			}
			const double played = video_timer.GetTimeSeconds();
			if (skip.Pressed())
				audio.Stop();
			audio.Finish();
			HideIntro();
			ProbeLog("Startup intro: %s frames=%u fps=%.3f shown=%u dropped=%u seconds=%.2f\n", skip.Pressed() ? "skipped" : "finished",
				frame_count, fps, shown, dropped, played);
		}

		// Compilation 143: the library (ForjaLibraryStyle.h); 145: "Original de Forja" or "Carrusel", the old design gone. GS thread.
		void DrawLibrary(ImDrawList* draw, ImFont* font, ImVec2 size, float scale, ImVec2 origin)
		{
			static constexpr const char* tab_labels[] = {N_("Biblioteca"), N_("Disco"), N_("Recientes"), N_("Favoritos"), N_("En línea"), N_("Memoria o USB"),
				N_("Ajustes de juegos"), N_("Ajustes del emulador"), N_("Estilos")};
			static_assert(std::size(tab_labels) == LibraryViewCount);
			const char* tabs[LibraryViewCount];
			for (unsigned i = 0; i < LibraryViewCount; i++)
				tabs[i] = T(tab_labels[i]);
			char online_tab[64]; // 646 in the app: the open rooms for this player
			if (const int rooms = ForjaAbiertas::ParaMi(); rooms > 0)
			{
				constexpr unsigned online = static_cast<unsigned>(LibraryView::Online);
				std::snprintf(online_tab, sizeof(online_tab), "%s (%d)", tabs[online], rooms);
				tabs[online] = online_tab;
			}
			ForjaStyle::Canvas canvas;
			canvas.draw = draw;
			canvas.font = font;
			canvas.scale = scale;
			canvas.origin = origin;
			canvas.size = size;
			canvas.draw_text = [](ImDrawList* d, ImFont* f, float px, ImVec2 at, ImU32 color, const char* text, float max_width) {
				DrawText(d, f, px, at, color, text, max_width);
			};
			canvas.text_width = [](ImFont* f, float px, const char* text) { return TextWidth(f, px, text); };
			ForjaStyle::Page page;
			page.color = s_settings_gs.color;
			page.tabs = tabs;
			page.tab_count = LibraryViewCount;
			page.active_tab = static_cast<unsigned>(s_library_view);
			page.bar_focused = s_sidebar_focused;
			page.logo = GetCoverTexture(FindUiAsset("menu_logo"));
			page.title = tabs[page.active_tab];
			page.status = s_status.c_str();
			char version[96];
			if (FORJA_BUILD_NUMBER > 0)
				std::snprintf(version, sizeof(version), TF("Versión %d.%02d (%d)"), FORJA_VERSION_MAJOR, FORJA_VERSION_MINOR, FORJA_BUILD_NUMBER);
			else
				std::snprintf(version, sizeof(version), TF("Versión %d.%02d (local)"), FORJA_VERSION_MAJOR, FORJA_VERSION_MINOR);
			page.version = version;
			const std::string update_text = PS4Release::StatusText();
			char count_text[64] = {};
			const size_t selected = std::min(s_selected, s_items.size() - 1);
			const bool settings_view = IsSettingsView(s_library_view), disc_view = s_library_view == LibraryView::Disc;
			const bool no_games = s_items.size() == 1 && s_items[0].path.empty();
			if (!settings_view && !disc_view && !no_games)
				std::snprintf(count_text, sizeof(count_text), TF("%u juegos"), static_cast<unsigned>(s_items.size()));
			page.subtitle = !update_text.empty() ? update_text.c_str() : count_text;
			ForjaStyle::Row rows[8];
			char values[8][128];
			static std::vector<ForjaStyle::Card> cards;
			if (settings_view)
			{
				constexpr unsigned visible_rows = 8;
				const unsigned page_rows = PageRowCount(s_library_view);
				const unsigned focused_row = std::min(s_settings_row_gs, page_rows - 1);
				const unsigned max_first_row = page_rows > visible_rows ? page_rows - visible_rows : 0u;
				const unsigned first_row = std::min(focused_row > 3 ? focused_row - 3 : 0u, max_first_row);
				page.settings = true;
				page.row_first = first_row;
				page.row_total = page_rows;
				page.row_focused = focused_row;
				for (unsigned slot = 0; slot < visible_rows && first_row + slot < page_rows; ++slot)
				{
					const unsigned row = PageRow(s_library_view, first_row + slot);
					SettingValue(s_settings_gs, row, values[slot], sizeof(values[slot]));
					rows[slot].label = SettingLabel(row);
					rows[slot].value = values[slot];
					rows[slot].help = SettingHelp(row);
					rows[slot].focused = first_row + slot == focused_row;
					rows[slot].arrows = (s_library_view != LibraryView::Storage && s_library_view != LibraryView::Online) || row == SET_GAMES_SOURCE;
					page.row_count = slot + 1;
				}
				page.rows = rows;
				page.hints[0] = {'x', s_library_view == LibraryView::Online ? T("Entrar") : T("Cambiar")};
				page.hints[1] = {'o', T("Secciones")};
				page.hints[2] = {'l', T("Secciones")};
				page.hint_count = 3;
			}
			else if (disc_view)
			{
				const Item& current = s_items[selected];
				const bool detected = current.path == PS4Disc::DevicePath;
				page.disc = true;
				page.disc_cover = detected ? GetCoverTexture(current.cover) : nullptr;
				page.disc_lines[0] = T("DVD de PS2");
				if (PS4DiscCopy::Busy())
				{
					page.disc_lines[1] = T("Copiando el disco a la PS4. Puedes seguir en la biblioteca.");
					page.disc_lines[2] = T("No saques el disco hasta que termine. Si se corta, la copia sigue desde donde quedó.");
					page.disc_lines[3] = s_disc_state.c_str();
				}
				else if (detected)
				{
					page.disc_lines[1] = T("Disco detectado. X para jugar · □ para copiarlo a la PS4.");
					page.disc_lines[2] = T("Copiado una vez, el disco abre su copia: más rápida y sin ruido de la unidad.");
				}
				else // 705 in the app: it always said "put a disc in" here, with one in the drive being read or with one that's no use
				{
					if (!current.name.empty())
						page.disc_lines[0] = current.name.c_str();
					page.disc_lines[1] = s_disc_state.empty() ? T("Mete un DVD de PS2: se detecta solo.") : s_disc_state.c_str();
					if (s_disc_no_use)
						page.disc_lines[2] = T("Mete un DVD de PS2: se detecta solo.");
				}
				page.hints[0] = {'x', T("Jugar")};
				page.hints[1] = {'t', T("Revisar disco")};
				page.hints[2] = {'o', T("Salir"), true};
				page.hints[3] = {'l', T("Secciones")};
				page.hint_count = 4;
			}
			else
			{
				const size_t count = s_items.size();
				cards.resize(count);
				// Compilation 145: the Carrusel turns towards the selected game, a quarter of the way at each frame (the short way round);
				// a new list or section starts in place.
				static float spin = 0.0f;
				static size_t spin_count = 0;
				static unsigned spin_view = ~0u;
				const bool carousel = s_settings_gs.style == ForjaStyle::Carousel;
				if (count != spin_count || page.active_tab != spin_view || !carousel)
				{
					spin = static_cast<float>(selected);
					spin_count = count;
					spin_view = page.active_tab;
				}
				else
				{
					const float left = ForjaStyle::CarouselOffset(selected, spin, count);
					spin = std::fabs(left) < 0.002f ? static_cast<float>(selected) : spin + left * 0.25f;
					spin = std::fmod(spin + static_cast<float>(count), static_cast<float>(count));
				}
				const size_t first = ForjaStyle::FirstRow(selected, count, ForjaStyle::GridColumns, ForjaStyle::GridVisibleRows) *
					ForjaStyle::GridColumns;
				const size_t last = first + ForjaStyle::GridColumns * ForjaStyle::GridVisibleRows;
				for (size_t i = 0; i < count; i++)
				{
					cards[i].name = s_items[i].name.c_str();
					cards[i].favorite = s_items[i].favorite;
					const bool shown = carousel ? std::fabs(ForjaStyle::CarouselOffset(i, spin, count)) <= ForjaStyle::CarouselReach + 0.5f :
					                              i >= first && i < last;
					cards[i].cover = shown ? GetCoverTexture(s_items[i].cover) : nullptr;
				}
				page.carousel = carousel;
				page.spin = spin;
				page.cards = cards.data();
				page.card_count = cards.size();
				page.selected = selected;
				const Item& current = s_items[selected];
				page.hints[0] = {'x', T("Jugar")};
				page.hints[1] = {'s', current.favorite ? T("Quitar favorito") : T("Agregar favorito"), current.path.empty()};
				page.hints[2] = {'t', T("Actualizar biblioteca")};
				page.hints[3] = {'o', T("Salir"), true};
				page.hints[4] = {'l', T("Secciones")};
				page.hints[5] = {'p', T("Ajustes del juego"), current.path.empty()}; // compilation 146
				page.hint_count = 6;
			}
			ForjaStyle::Draw(canvas, page);
			if (s_game_dialog_visible) // compilation 146: a game's settings, over the library
			{
				ForjaStyle::DialogRow rows[GameDialogRows];
				for (unsigned i = 0; i < GameDialogRows; i++)
					rows[i] = {s_game_dialog_labels[i].c_str(), s_game_dialog_values[i].c_str(), s_game_dialog_helps[i].c_str(), i + 1 == GameDialogRows};
				const ForjaStyle::Hint hints[] = {{'x', T("Cambiar")}, {'o', T("Cerrar")}, {'s', T("Crear acceso directo")}};
				ForjaStyle::DrawGameDialog(canvas, s_settings_gs.color, s_game_dialog_title.c_str(), s_game_dialog_subtitle.c_str(), rows, GameDialogRows,
					s_game_dialog_focus, hints, s_game_dialog_shortcut ? 3 : 2);
			}
			if (s_import_visible) // 565 in the app: a save's import
			{
				ForjaStyle::DialogRow rows[ImportRowsVisible];
				const unsigned count = static_cast<unsigned>(std::min(s_import_rows.size(), ImportRowsVisible));
				for (unsigned i = 0; i < count; i++)
					rows[i] = {s_import_rows[i].label.c_str(), s_import_rows[i].value.c_str(), s_import_rows[i].help.c_str(), !s_import_rows[i].arrows};
				const ForjaStyle::Hint hints[] = {{'x', s_import_action.c_str()}, {'o', T("Atrás")}};
				ForjaStyle::DrawGameDialog(canvas, s_settings_gs.color, s_import_title.c_str(), s_import_subtitle.c_str(), rows, count, s_import_focus,
					hints, 2);
			}
		}

		// 656 in the app: that dialog over the pause panel. GS thread.
		void DrawRoomHere(ImDrawList* draw, ImFont* font, ImVec2 size, float scale)
		{
			if (!s_import_visible)
				return;
			ForjaStyle::Canvas canvas;
			canvas.draw = draw;
			canvas.font = font;
			canvas.scale = scale;
			canvas.origin = ImVec2((size.x - 1920.0f * scale) * 0.5f, (size.y - 1080.0f * scale) * 0.5f);
			canvas.size = size;
			canvas.draw_text = [](ImDrawList* d, ImFont* f, float px, ImVec2 at, ImU32 color, const char* text, float max_width) {
				DrawText(d, f, px, at, color, text, max_width);
			};
			canvas.text_width = [](ImFont* f, float px, const char* text) { return TextWidth(f, px, text); };
			ForjaStyle::DialogRow rows[ImportRowsVisible];
			const unsigned count = static_cast<unsigned>(std::min(s_import_rows.size(), ImportRowsVisible));
			for (unsigned i = 0; i < count; i++)
				rows[i] = {s_import_rows[i].label.c_str(), s_import_rows[i].value.c_str(), s_import_rows[i].help.c_str(), !s_import_rows[i].arrows};
			const ForjaStyle::Hint hints[] = {{'x', s_import_action.c_str()}, {'o', T("Atrás")}};
			ForjaStyle::DrawGameDialog(canvas, s_settings_gs.color, s_import_title.c_str(), s_import_subtitle.c_str(), rows, count, s_import_focus, hints, 2);
		}

		OnlineRoom& Here()
		{
			static OnlineRoom room;
			return room;
		}
	} // namespace

	void RoomHereOpen(const std::string& path, const std::string& serial, u32 crc, const std::string& name)
	{
		Here().OpenHere({name, path, nullptr, false, serial, GamePlatform::PS2, crc});
	}
	bool RoomHereVisible() { return Here().Visible(); }
	RoomHere RoomHerePress(u32 direction, u32 pressed) { return Here().PressHere(direction, pressed); }
	RoomHere RoomHereTick() { return Here().TickHere(); }
	void RoomHereEnd() { Here().EndHere(); }
	bool RoomHereMade() { return Here().Room(); }
	void RoomHereText() { Here().TextHere(); }

	bool Select(int& pad, std::string& path, GamePlatform& platform)
	{
		platform = GamePlatform::Unknown;
		ProbeLog("STAGE: Game menu\n");
		if (!MTGS::WaitForOpen())
		{
			ProbeLog("Game menu: GS initialization failed\n");
			return false;
		}
		// Forja SX2 (2026-10-19): the saved language, before the first text is drawn. Settings page state too: every change is
		// saved at once (ajustes.ini) and used by the next game.
		ForjaSettings::Values settings = ForjaSettings::Load();
		if (!ForjaLang::Use(ForjaLang::IndexOf(settings.language)))
			ProbeLog("Game menu: the file of language %s is missing; Spanish\n", settings.language);
		ProbeLog("Game menu: language %s%s\n", ForjaLang::CurrentCode(), settings.ask_language ? ", asked at start" : "");
		// Decode the packaged button artwork on the CPU thread; the GS callback
		// only uploads textures and draws them.
		LoadUiAssets();
		PresentStartupLoading(0, 0.0f);
		// Keep the system pic1 visible until the first Vulkan loading frame exists.
		sceSystemServiceHideSplashScreen();
		PlayStartupSequence(pad);
		// (AI-assisted) Query the public release endpoint asynchronously. The
		// launcher remains usable while DNS/HTTPS is in progress.
		PS4Release::Start(FORJA_BUILD_NUMBER);
		auto library = Scan();
		auto favorites = LoadPathList(FavoritesFile);
		auto recent = LoadPathList(RecentFile);
		LibraryView view = LibraryView::Library;
		auto items = BuildView(library, view, favorites, recent);
		Publish(items, view);
		size_t selected = 0;
		OrbisPadData initial{};
		u32 previous = pad >= 0 && scePadReadState(pad, &initial) == 0 ? initial.buttons : 0;
		Common::Timer timer;
		double next_repeat = 0.0, next_pad_open = 0.0;
		u32 held_direction = 0;
		bool start = false;
		bool sidebar_focused = false;
		bool exit_dialog_visible = false;
		bool exit_confirm = false;
		bool update_dialog_visible = false;
		bool update_confirm = true;
		std::string status;
		unsigned settings_row = 0;
		PublishSettings(settings, settings_row);
		bool game_dialog_visible = false; // compilation 146
		unsigned game_dialog_row = 0;
		GameSetup game_setup;
		// The language is saved with the rest, so ajustes.ini always names the one in use.
		const auto save_settings = [&](const char* saved) {
			std::snprintf(settings.language, sizeof(settings.language), "%s", ForjaLang::CurrentCode());
			status = ForjaSettings::Save(settings) ? saved : T("No se pudieron guardar los ajustes.");
			PublishSettings(settings, settings_row);
		};
		bool folder_dialog_visible = false;
		std::string folder_path;
		std::vector<std::string> folder_rows;
		unsigned folder_focus = 0;
		unsigned folder_games = 0;
		const auto open_folder = [&](const std::string& path) {
			folder_dialog_visible = true;
			folder_path = path;
			folder_games = 0;
			folder_rows = path.empty() ? ListFolderRoots() : ListFolders(path, folder_games);
			folder_focus = 0;
			PublishFolderDialog(true, folder_path, folder_rows, folder_focus, folder_games);
		};
		SaveImport save_import; // 565 in the app
		OnlineRoom room; // 569 in the app
		AchievementsAccount account; // 570 in the app
		AchievementsAccount::Publish();
		OnlineRoom::PublishName();
		OnlineRoom::PublishMatches();
		OnlineRoom::UseBios(settings); // 702 in the app
		std::vector<BiosFile> bios_files;
		bool bios_seen = false;
		const auto look_for_bios = [&] { // on those two pages, until it's known: it reads them whole
			std::vector<ForjaAbiertas::MiBios> all;
			ForjaSala::MirarBios();
			if (!(bios_seen = ForjaSala::MisBios(all)))
				return;
			for (const ForjaAbiertas::MiBios& one : all)
				if (std::string file(Path::GetFileName(one.archivo)); file.size() < sizeof(settings.bios_play))
					bios_files.push_back({std::move(file), one.nombre});
			MTGS::RunOnGSThread([files = bios_files]() {
				s_bios_gs = files;
				s_bios_rows.store(files.size() > 1 ? 1 : 0, std::memory_order_relaxed);
			});
		};
		const auto look_for_rooms = [&] { // 646 in the app: of these games
			std::vector<ForjaAbiertas::MiJuego> mine;
			for (const Item& item : library)
				if (item.platform != GamePlatform::PS1 && !item.path.empty() && item.crc != 0)
					mine.push_back({item.serial, item.name, item.crc, 0, {}});
			ForjaSala::Avisar(std::move(mine));
		};
		look_for_rooms();
		const auto change_setting = [&](int delta, bool wrap) {
			const SettingRow row = PageRow(view, settings_row);
			if (row == SET_ONLINE_NOTICE) // 646: the open rooms' file has it
			{
				status = ForjaSala::PonAvisos(!ForjaSala::ConAvisos()) ? "" : T("No se pudieron guardar los ajustes.");
				look_for_rooms();
				return;
			}
			if (row == SET_BIOS_PLAY || row == SET_BIOS_ROOMS) // 702 in the app
			{
				const bool rooms = row == SET_BIOS_ROOMS;
				char(&chosen)[sizeof(settings.bios_play)] = rooms ? settings.bios_rooms : settings.bios_play;
				std::vector<std::string> choices;
				if (rooms)
					choices = {std::string(), ForjaSettings::SameBios};
				for (const BiosFile& one : bios_files)
					choices.push_back(one.file);
				if (choices.empty())
					return;
				const auto at = std::find(choices.begin(), choices.end(), chosen);
				const int last = static_cast<int>(choices.size()) - 1, next = (at == choices.end() ? 0 : static_cast<int>(at - choices.begin())) + delta;
				std::snprintf(chosen, sizeof(chosen), "%s", choices[static_cast<size_t>(wrap && next > last ? 0 : std::clamp(next, 0, last))].c_str());
				ProbeLog("Game menu (702): BIOS %s: \"%s\"\n", rooms ? "of the rooms" : "of the games", chosen);
				save_settings(rooms ? "" : T("Guardado. Se aplica al iniciar el próximo juego."));
				OnlineRoom::UseBios(settings);
				return;
			}
			ChangeSetting(settings, row, delta, wrap);
			ProbeLog("Game menu: setting %u changed\n", static_cast<unsigned>(row));
			// Compilation 143: the style changes the library at once.
			save_settings(row == SET_STYLE || row == SET_COLOR ? T("Estilo guardado.") : T("Guardado. Se aplica al iniciar el próximo juego."));
		};
		// Forja SX2 (2026-10-19): the language picker. At every start while Settings > "Preguntar el idioma al iniciar" says
		// Sí, and the first time (no language saved yet, the cursor on the PS4's own language). Not when the library comes back
		// from a game (main.cpp starts the app again for it and leaves this marker): that is the same session.
		bool returning = false;
		if (std::FILE* marker = std::fopen("/data/ForjaSX2/volver-biblioteca", "r"))
		{
			long long when = 0;
			returning = std::fscanf(marker, "%lld", &when) == 1 && std::llabs(static_cast<long long>(std::time(nullptr)) - when) < 300;
			std::fclose(marker);
			std::remove("/data/ForjaSX2/volver-biblioteca");
		}
		if (std::remove(ForjaSala::kVolver) == 0 && returning) // 646 in the app: they left the game to see the open rooms
			room.Open(library);
		bool language_dialog_visible = !returning && (settings.ask_language || !settings.language[0]);
		if (returning)
			ProbeLog("Game menu: back from a game; the language is not asked again\n");
		unsigned language_focus = ForjaLang::Current();
		if (!settings.language[0])
		{
			int32_t system_language = 1;
			if (sceSystemServiceParamGetInt(ORBIS_SYSTEM_SERVICE_PARAM_ID_LANG, &system_language) == 0)
				language_focus = ForjaLang::FromSystemLanguage(system_language);
			ProbeLog("Game menu: no language saved; the PS4's is %d\n", system_language);
		}
		if (language_dialog_visible)
			PublishLanguageDialog(true, language_focus);
		ForjaStartupLogDone(); // compilation 69
		// Compilation 59: why the last game could not start (main.cpp writes it before the app opens the library again).
		if (std::FILE* reason = std::fopen("/data/ForjaSX2/ultimo-error.txt", "r"))
		{
			char text[512] = {};
			const size_t length = std::fread(text, 1, sizeof(text) - 1, reason);
			std::fclose(reason);
			std::remove("/data/ForjaSX2/ultimo-error.txt");
			std::string why(text, length);
			while (!why.empty() && (why.back() == '\n' || why.back() == '\r'))
				why.pop_back();
			// Compilation 67: main.cpp, ForjaCheckAudioTrial: the last start died opening its sound.
			if (why == "forja-audio-1")
				status = T("Forja se cerró al abrir el sonido del último juego. Ahora el sonido se abrirá en modo sencillo");
			else if (why == "forja-audio-2")
				status = T("Forja se volvió a cerrar al abrir el sonido: en esta consola los juegos irán sin sonido");
			else if (why.starts_with("forja-en-linea:")) // 569 in the app: a room that ended before the game
				status = why.substr(std::strlen("forja-en-linea:"));
			else if (why.starts_with("forja-acceso:")) // 667 in the app: the shortcut's game is gone
				status = why.substr(std::strlen("forja-acceso:"));
			else
				status = why.find("BIOS") != std::string::npos ?
				             T("El juego no pudo iniciar: falta la BIOS de la PS2. Cópiala por FTP a /data/ForjaSX2/bios") :
				             ForjaLang::F(TF("El juego no pudo iniciar: %s"), why.c_str());
			ProbeLog("Game menu: the last game could not start: %s\n",
				why.starts_with("forja-en-linea:") ? "a room ended before the game" : why.c_str()); // that one has the names of players
		}
		if (ForjaVolver::Recuerdo match; status.empty() && ForjaVolver::Billete(match)) // 675 in the app: it was cut, and the room may be there yet
			status = ForjaLang::F(TF("Tu partida con %s se cortó. Para volver: En línea > Volver a la partida"), ForjaVolver::Quienes(match).c_str());
		if (ForjaReabrir::Destino where; ForjaReabrir::TomaDestino(ForjaReabrir::kDestino, where, std::time(nullptr))) // 658 in the app
		{
			ProbeLog("Game menu: into the room chosen with the last game open\n"); // never its code
			room.GoIn(where, library);
		}
		DiscProbe disc_probe;
		DiscCoverDownload disc_cover;
		DiscCoverDownload library_cover;
		size_t library_cover_index = 0;
		std::string disc_status;
		bool boot_disc_when_ready = false;
		// Forja SX2 (compilation 41): the disc in the drive (its title) and its copy in roms/ if there is one: X plays the copy.
		std::string disc_title, disc_copy_path;
		double copy_status_at = 0.0;
		const auto pump_library_cover = [&]() {
			if (library_cover.Active())
				return;
			while (library_cover_index < library.size())
			{
				Item& item = library[library_cover_index++];
				if (item.cover || item.serial.empty())
					continue;
				if (library_cover.Start(item.serial, item.name, item.platform))
				{
					ProbeLog("Game menu: queued cover serial=%s title=%s\n", item.serial.c_str(), item.name.c_str());
					return;
				}
			}
		};
		// Forja SX2: the drive is read once the Disc view has stayed selected for a moment, not on every pass of the
		// sidebar over it. The app once closed in the library right after four reads in a row while scrolling past it.
		double disc_probe_at = 0.0;
		bool copy_disc_when_ready = false; // 703 in the app: Square before the disc was read
		PS4Disc::Waiting disc_waiting = PS4Disc::Waiting::Reading; // what the panel says
		bool disc_no_use = false; // 705 in the app: the disc in the drive can't be used, and its panel says why until it's changed
		std::string shown_disc_state;
		bool shown_disc_no_use = false;
		const auto probe_disc = [&](bool boot) {
			if (disc_probe.active)
			{
				boot_disc_when_ready |= boot; // 703 in the app: it waits for a disc, and X is for when there is one
				return;
			}
			if (PS4DiscCopy::Busy())
			{
				// The drive is the copy's until it ends.
				items = {{disc_title.empty() ? T("Copiando el disco") : disc_title, {}, {}, false}};
				Publish(items, view);
				status = disc_status = PS4DiscCopy::StatusText();
				return;
			}
			disc_probe_at = 0.0;
			boot_disc_when_ready = boot;
			disc_waiting = PS4Disc::Waiting::Reading;
			disc_no_use = false;
			const bool started = disc_probe.Start();
			items = {{started ? T("Revisando el DVD...") : T("Falló la detección del disco"), {}, {}, false}};
			selected = 0;
			Publish(items, view);
			status = started ? T("Leyendo la unidad. Puedes seguir navegando.") : disc_probe.error;
			disc_status = status;
		};
		// Compilation 97: the Storage page's numbers.
		const auto publish_storage = [&]() {
			unsigned internal_games = 0, folder_games = 0;
			ListFolders(Directory, internal_games);
			if (settings.games_folder[0])
				ListFolders(settings.games_folder, folder_games);
			const unsigned usb_drives = static_cast<unsigned>(ListFolderRoots().size()) - 2;
			MTGS::RunOnGSThread([internal_games, folder_games, usb_drives]() {
				s_storage_internal_gs = internal_games;
				s_storage_folder_gs = folder_games;
				s_storage_usb_gs = usb_drives;
			});
		};
		const auto rescan_library = [&]() {
			library = Scan();
			look_for_rooms(); // 646 in the app
			library_cover_index = 0;
			items = BuildView(library, view, favorites, recent);
			pump_library_cover();
			selected = 0;
			Publish(items, view);
			publish_storage();
			save_settings(ForjaLang::F(TF("Guardado. %u juegos en la biblioteca."), static_cast<unsigned>(library.size())).c_str());
		};
		// Compilation 98: "Qué juegos mostrar". With no folder chosen yet, "Solo la carpeta" opens the picker.
		const auto change_source = [&](int delta, bool wrap) {
			ChangeSetting(settings, SET_GAMES_SOURCE, delta, wrap);
			ProbeLog("Game menu: games shown now %d\n", settings.games_source);
			std::snprintf(settings.language, sizeof(settings.language), "%s", ForjaLang::CurrentCode());
			ForjaSettings::Save(settings);
			rescan_library();
			if (settings.games_source == 2 && !settings.games_folder[0])
				open_folder(std::string());
		};
		const auto set_view = [&](LibraryView next) {
			boot_disc_when_ready = copy_disc_when_ready = false;
			if (next != LibraryView::Disc)
				disc_probe.Stop(); // 703 in the app: nobody looks at it
			view = next;
			items = BuildView(library, view, favorites, recent);
			selected = 0;
			Publish(items, view);
			status.clear();
			disc_probe_at = 0.0;
			ProbeLog("Game menu: view %u\n", static_cast<unsigned>(view));
			if (view == LibraryView::Disc)
			{
				if (PS4DiscCopy::Busy())
				{
					items = {{disc_title.empty() ? T("Copiando el disco") : disc_title, {}, {}, false}};
					Publish(items, view);
					status = disc_status = PS4DiscCopy::StatusText();
				}
				else if (!disc_probe.active)
				{
					disc_probe_at = timer.GetTimeSeconds() + 0.7;
					items = {{T("Revisando el DVD..."), {}, {}, false}};
					Publish(items, view);
					disc_status = T("Leyendo la unidad. Puedes seguir navegando.");
				}
				else status = disc_status = T("Revisando el DVD...");
				disc_no_use = false;
			}
			else if (IsSettingsView(view))
			{
				settings = ForjaSettings::Load();
				settings_row = 0;
				if (view == LibraryView::Storage)
					publish_storage();
				PublishSettings(settings, settings_row);
			}
		};
		// A language picked (the picker, or Left/Right on Settings > Idioma): its texts from now on, everywhere.
		const auto apply_language = [&](unsigned index) {
			const bool loaded = ForjaLang::Use(index);
			ProbeLog("Game menu: language %s%s\n", ForjaLang::Languages[index].code, loaded ? "" : " (its file is missing: Spanish)");
			if (view != LibraryView::Disc)
				items = BuildView(library, view, favorites, recent);
			selected = std::min(selected, items.size() - 1);
			Publish(items, view);
			save_settings(loaded ? T("Idioma guardado.") : T("No se encontró el archivo de ese idioma: queda el español."));
		};
		// Library refreshes now begin a serialized cover queue. The UI remains
		// responsive while each native HTTPS request completes in its own thread.
		pump_library_cover();
		g_forja_menu_active.store(true, std::memory_order_relaxed);
		for (;;)
		{
			g_forja_menu_ticks.fetch_add(1, std::memory_order_relaxed); // watchdog heartbeat (main.cpp)
			const double now = timer.GetTimeSeconds();
			if (!bios_seen && (view == LibraryView::Online || view == LibraryView::EmulatorSettings))
				look_for_bios(); // 702 in the app
			if (disc_probe_at > 0.0 && now >= disc_probe_at)
			{
				disc_probe_at = 0.0;
				if (view == LibraryView::Disc && !disc_probe.active)
					probe_disc(boot_disc_when_ready);
			}
			// 703 in the app: what the drive is at, by itself.
			if (disc_probe.active && view == LibraryView::Disc && !PS4DiscCopy::Busy() &&
				disc_probe.waiting.load(std::memory_order_relaxed) != disc_waiting)
			{
				disc_waiting = disc_probe.waiting.load(std::memory_order_relaxed);
				disc_no_use = false;
				items = {{disc_waiting == PS4Disc::Waiting::NoDisc ? T("No hay disco") : T("Revisando el DVD..."), {}, {}, false}};
				selected = 0;
				Publish(items, view);
				status = disc_waiting == PS4Disc::Waiting::NoDisc     ? T("Mete un DVD de PS2: se detecta solo.") :
				         disc_waiting == PS4Disc::Waiting::SpinningUp ? T("La unidad prepara el disco: puede tardar medio minuto.") :
				                                                        T("Leyendo la unidad. Puedes seguir navegando.");
				disc_status = status;
			}
			// Forja SX2 (compilation 41): the disc copy's progress on the status line, and the library again once it ends.
			if (PS4DiscCopy::TakeFinished())
			{
				library = Scan();
				look_for_rooms(); // 646 in the app
				library_cover_index = 0;
				pump_library_cover();
				if (view != LibraryView::Disc)
				{
					items = BuildView(library, view, favorites, recent);
					selected = std::min(selected, items.empty() ? size_t{0} : items.size() - 1);
					Publish(items, view);
				}
				disc_copy_path = PS4DiscCopy::ResultPath();
				status = disc_status = PS4DiscCopy::StatusText();
			}
			else if (PS4DiscCopy::Busy() && now >= copy_status_at)
			{
				copy_status_at = now + 0.5;
				status = disc_status = PS4DiscCopy::StatusText();
			}
			if (library_cover.Collect())
			{
				for (Item& item : library)
				{
					if (item.serial == library_cover.Serial() && !item.cover)
						item.cover = LoadCover(item.name + ".iso");
				}
				items = BuildView(library, view, favorites, recent);
				Publish(items, view);
				pump_library_cover();
			}
			if (disc_cover.Collect() && view == LibraryView::Disc && !disc_probe.active && disc_probe.reader &&
				disc_probe.reader->GetInfo().serial == disc_cover.Serial() && items.size() == 1 && items[0].path == PS4Disc::DevicePath)
			{
				if (disc_cover.Succeeded())
				{
					items[0].cover = LoadCover(disc_cover.Serial() + ".iso");
					Publish(items, view);
				}
				status = disc_status;
				if (!disc_cover.Succeeded())
					status += T(" Portada no disponible. Triángulo para reintentar.");
			}
			if (disc_probe.Collect() && view == LibraryView::Disc)
			{
				bool looks_again = false;
				if (disc_probe.reader)
				{
					const auto& disc = disc_probe.reader->GetInfo();
					const auto* game = GameDatabase::findGame(disc.serial);
					const std::string title = game ? std::string(game->name) : T("DVD de PS2 - ") + disc.serial;
					// Serial identifies the exact disc edition; the database title is a fallback.
					auto cover = LoadCover(disc.serial + ".iso");
					if (!cover && game && title.find_first_of("/\\") == std::string::npos)
						cover = LoadCover(title + ".iso");
					const unsigned unfinished = PS4DiscCopy::Unfinished(disc, title); // 703 in the app
					if (!cover && !boot_disc_when_ready && !disc_cover.Active())
						disc_cover.Start(disc.serial);
					items = {{title, PS4Disc::DevicePath, std::move(cover), false}};
					// Forja SX2 (compilation 41): a copy of this disc in roms/ (the same serial) is what X plays.
					disc_title = title;
					disc_copy_path.clear();
					for (const Item& item : library)
					{
						if (item.serial == disc.serial && item.path != PS4Disc::DevicePath)
						{
							disc_copy_path = item.path;
							break;
						}
					}
					status = disc.serial + (disc.dual_type ? T(" | DVD doble capa") : " | DVD") +
					         (!disc_copy_path.empty() ? std::string(T(" | Ya está copiado en la PS4 · X: jugar la copia")) :
					          unfinished > 0          ? ForjaLang::F(TF(" | X: jugar desde el disco · □: seguir la copia desde el %u %%"), unfinished) :
					                                    std::string(T(" | X: jugar desde el disco · □: copiarlo a la PS4")));
					if (boot_disc_when_ready && !disc_copy_path.empty())
					{
						// The disc is the key: its copy starts, read from the console's storage (faster, and the drive rests).
						path = disc_copy_path;
						platform = GamePlatform::PS2;
						start = true;
						ProbeLog("Game menu: physical DVD %s is copied, starting %s\n", title.c_str(), path.c_str());
						break;
					}
					if (boot_disc_when_ready)
					{
						path = PS4Disc::DevicePath;
						platform = GamePlatform::PS2;
						PS4Disc::Prepare(std::move(disc_probe.reader));
						start = true;
						ProbeLog("Game menu: selected physical DVD %s\n", title.c_str());
						break;
					}
					if (copy_disc_when_ready && !disc_copy_path.empty())
						status = T("Este disco ya está copiado en la PS4. X para jugar la copia.");
					else if (copy_disc_when_ready) // 703 in the app
					{
						std::string error;
						status = PS4DiscCopy::Start(std::move(disc_probe.reader), disc_title, error) ? PS4DiscCopy::StatusText() : error;
					}
				}
				else if (disc_probe.error.empty()) // stopped when its view was left, and the player is back
				{
					disc_probe_at = now + 0.2;
					status = T("Revisando el DVD...");
					looks_again = true;
				}
				else
				{
					items = {{T("DVD no disponible"), {}, {}, false}};
					status = disc_probe.error;
					// 705 in the app: the next disc is looked at by itself too. Before, this stayed here until Triangle was pressed.
					const bool drive_answers = disc_probe.waiting.load(std::memory_order_relaxed) != PS4Disc::Waiting::Another;
					if (drive_answers && disc_probe.Start(true))
					{
						disc_waiting = PS4Disc::Waiting::Another;
						disc_no_use = true;
					}
				}
				if (!looks_again) // 706 in the app: X or Square pressed meanwhile is for the next look. It was lost
					boot_disc_when_ready = copy_disc_when_ready = false;
				disc_status = status;
				if (disc_cover.Active())
					status += T(" Descargando portada...");
				selected = 0;
				Publish(items, view);
			}
			if (pad < 0 && now >= next_pad_open)
			{
				next_pad_open = now + 1.0;
				OrbisUserServiceUserId user = 0;
				if (sceUserServiceGetInitialUser(&user) == 0)
					pad = scePadOpen(user, 0, 0, nullptr);
			}
			OrbisPadData data{};
			const bool connected = pad >= 0 && scePadReadState(pad, &data) == 0 && data.connected;
			const u32 buttons = (connected ? data.buttons : 0) | ForjaLibraryButtons();
			const u32 pressed = buttons & ~previous;
			previous = buttons;
			if (std::string shortcut; ForjaAcceso::Listo(shortcut)) // 665 in the app
				status = shortcut;
			// Forja SX2 (2026-10-19): the language picker, two columns: Up/Down in one, Left/Right to the other. X keeps the
			// language under the cursor; Circle leaves the one there was.
			// Compilation 146: a game's settings (Options on it). Up/Down choose, Left/Right (or X) change and save, X on the last row
			// removes the player's profile; Circle, Options or Triangle close it.
			if (game_dialog_visible)
			{
				static constexpr u32 directions[] = {ORBIS_PAD_BUTTON_UP, ORBIS_PAD_BUTTON_DOWN, ORBIS_PAD_BUTTON_LEFT, ORBIS_PAD_BUTTON_RIGHT};
				u32 dialog_navigation = 0;
				for (const u32 direction : directions)
					if (!dialog_navigation && (buttons & direction))
						dialog_navigation = direction;
				if (connected && !dialog_navigation)
					dialog_navigation = data.leftStick.y < 72 ? ORBIS_PAD_BUTTON_UP : data.leftStick.y > 184 ? ORBIS_PAD_BUTTON_DOWN :
					                    data.leftStick.x < 72 ? ORBIS_PAD_BUTTON_LEFT : data.leftStick.x > 184 ? ORBIS_PAD_BUTTON_RIGHT : 0;
				bool changed = false;
				if (dialog_navigation && (dialog_navigation != held_direction || now >= next_repeat))
				{
					if (dialog_navigation == ORBIS_PAD_BUTTON_UP && game_dialog_row > 0)
						game_dialog_row--;
					else if (dialog_navigation == ORBIS_PAD_BUTTON_DOWN && game_dialog_row + 1 < GameDialogRows)
						game_dialog_row++;
					else if (dialog_navigation == ORBIS_PAD_BUTTON_LEFT || dialog_navigation == ORBIS_PAD_BUTTON_RIGHT)
						ChangeGameSetup(game_setup, game_dialog_row, dialog_navigation == ORBIS_PAD_BUTTON_LEFT ? -1 : 1);
					next_repeat = now + (dialog_navigation == held_direction ? 0.12 : 0.35);
					changed = true;
				}
				held_direction = dialog_navigation;
				if ((pressed & ORBIS_PAD_BUTTON_CROSS) && game_dialog_row + 1 == GameDialogRows && game_setup.crc && game_setup.own)
				{
					const std::string profile = ForjaGameProfile::PlayerPath(game_setup.serial, game_setup.crc);
					ProbeLog("Game menu: %s %08X back to the factory profile (removed %s: %d)\n", game_setup.serial.c_str(), game_setup.crc,
						profile.c_str(), std::remove(profile.c_str()) == 0 ? 1 : 0);
					game_setup = ReadGameSetup(game_setup.name, items[selected].path, settings);
					status = T("Este juego volvió a sus ajustes de fábrica.");
					changed = true;
				}
				else if (pressed & ORBIS_PAD_BUTTON_CROSS)
				{
					ChangeGameSetup(game_setup, game_dialog_row, 1);
					changed = true;
				}
				// 665 in the app: an icon for this game on the PS4's home screen. What came of it is said below, in the library.
				const bool make_shortcut = game_setup.shortcut && (pressed & ORBIS_PAD_BUTTON_SQUARE);
				if (make_shortcut)
				{
					const Item& game = items[selected];
					const std::shared_ptr<CoverImage> cover = game.cover ? LoadImageFile(game.cover->path, "cover") : nullptr; // at its own size
					const bool started = ForjaAcceso::Crear(game.path, game_setup.serial, game.name, cover ? cover->pixels : std::vector<unsigned char>(),
						cover ? cover->width : 0, cover ? cover->height : 0);
					status = started ? T("Creando el acceso directo...") : T("Espera: todavía se está creando el otro acceso directo.");
				}
				if (make_shortcut || (pressed & (ORBIS_PAD_BUTTON_CIRCLE | ORBIS_PAD_BUTTON_OPTIONS | ORBIS_PAD_BUTTON_TRIANGLE)))
				{
					game_dialog_visible = false;
					PublishGameDialog(false, game_setup, game_dialog_row);
				}
				else if (changed)
					PublishGameDialog(true, game_setup, game_dialog_row);
				Present(selected, status, connected, sidebar_focused, false, false);
				Threading::Sleep(16);
				continue;
			}
			if (language_dialog_visible)
			{
				static constexpr u32 directions[] = {ORBIS_PAD_BUTTON_UP, ORBIS_PAD_BUTTON_DOWN, ORBIS_PAD_BUTTON_LEFT, ORBIS_PAD_BUTTON_RIGHT};
				u32 dialog_navigation = 0;
				for (const u32 direction : directions)
					if (!dialog_navigation && (buttons & direction))
						dialog_navigation = direction;
				if (connected && !dialog_navigation)
					dialog_navigation = data.leftStick.y < 72 ? ORBIS_PAD_BUTTON_UP : data.leftStick.y > 184 ? ORBIS_PAD_BUTTON_DOWN :
					                    data.leftStick.x < 72 ? ORBIS_PAD_BUTTON_LEFT : data.leftStick.x > 184 ? ORBIS_PAD_BUTTON_RIGHT : 0;
				if (dialog_navigation && (dialog_navigation != held_direction || now >= next_repeat))
				{
					const unsigned row = language_focus % LanguageRowsPerColumn, column = language_focus / LanguageRowsPerColumn;
					if (dialog_navigation == ORBIS_PAD_BUTTON_UP && row > 0)
						language_focus--;
					else if (dialog_navigation == ORBIS_PAD_BUTTON_DOWN && row + 1 < LanguageRowsPerColumn &&
					         language_focus + 1 < ForjaLang::LanguageCount)
						language_focus++;
					else if (dialog_navigation == ORBIS_PAD_BUTTON_LEFT && column > 0)
						language_focus -= LanguageRowsPerColumn;
					else if (dialog_navigation == ORBIS_PAD_BUTTON_RIGHT && column == 0)
						language_focus = std::min(language_focus + LanguageRowsPerColumn, ForjaLang::LanguageCount - 1);
					next_repeat = now + (dialog_navigation == held_direction ? 0.12 : 0.35);
					PublishLanguageDialog(true, language_focus);
				}
				held_direction = dialog_navigation;
				if (pressed & (ORBIS_PAD_BUTTON_CROSS | ORBIS_PAD_BUTTON_CIRCLE))
				{
					language_dialog_visible = false;
					PublishLanguageDialog(false, language_focus);
					if (pressed & ORBIS_PAD_BUTTON_CROSS)
						apply_language(language_focus);
					else
						status.clear();
				}
				Present(selected, status, connected, sidebar_focused, false, false);
				Threading::Sleep(16);
				continue;
			}
			// Compilation 97: the game folder's picker. X goes into the folder under the cursor, Triangle keeps the one shown,
			// Circle goes up (from the first page, it leaves the choice as it was).
			if (folder_dialog_visible)
			{
				const bool at_roots = folder_path.empty();
				const auto close_picker = [&]() {
					folder_dialog_visible = false;
					PublishFolderDialog(false, folder_path, folder_rows, 0, 0);
				};
				const auto choose_folder = [&](const std::string& folder) {
					close_picker();
					std::snprintf(settings.games_folder, sizeof(settings.games_folder), "%s", folder.c_str());
					// Compilation 98: a folder chosen while only the internal one is shown would not show; no folder, nothing to show.
					if ((settings.games_source == 1 && !folder.empty()) || (settings.games_source == 2 && folder.empty()))
						settings.games_source = 0;
					ProbeLog("Game menu: game folder is now '%s', games shown %d\n", settings.games_folder, settings.games_source);
					std::snprintf(settings.language, sizeof(settings.language), "%s", ForjaLang::CurrentCode());
					ForjaSettings::Save(settings);
					rescan_library();
				};
				u32 dialog_navigation = buttons & ORBIS_PAD_BUTTON_UP ? ORBIS_PAD_BUTTON_UP : buttons & ORBIS_PAD_BUTTON_DOWN ? ORBIS_PAD_BUTTON_DOWN : 0;
				if (connected && !dialog_navigation)
					dialog_navigation = data.leftStick.y < 72 ? ORBIS_PAD_BUTTON_UP : data.leftStick.y > 184 ? ORBIS_PAD_BUTTON_DOWN : 0;
				if (dialog_navigation && (dialog_navigation != held_direction || now >= next_repeat))
				{
					if (dialog_navigation == ORBIS_PAD_BUTTON_UP && folder_focus > 0)
						folder_focus--;
					else if (dialog_navigation == ORBIS_PAD_BUTTON_DOWN && folder_focus + 1 < folder_rows.size())
						folder_focus++;
					next_repeat = now + (dialog_navigation == held_direction ? 0.12 : 0.35);
					PublishFolderDialog(true, folder_path, folder_rows, folder_focus, folder_games);
				}
				held_direction = dialog_navigation;
				if (pressed & ORBIS_PAD_BUTTON_CIRCLE)
				{
					if (at_roots)
						close_picker();
					else
					{
						const size_t slash = folder_path.find_last_of('/');
						const std::string came_from = folder_path.substr(slash + 1);
						open_folder(slash == 0 ? std::string() : folder_path.substr(0, slash));
						const auto back = std::find_if(folder_rows.begin(), folder_rows.end(), [&](const std::string& row) {
							return row == came_from || row == "/" + came_from;
						});
						folder_focus = back == folder_rows.end() ? 0 : static_cast<unsigned>(back - folder_rows.begin());
						PublishFolderDialog(true, folder_path, folder_rows, folder_focus, folder_games);
					}
				}
				else if ((pressed & ORBIS_PAD_BUTTON_TRIANGLE) && !at_roots)
					choose_folder(folder_path);
				else if ((pressed & ORBIS_PAD_BUTTON_CROSS) && folder_focus < folder_rows.size())
				{
					if (at_roots && folder_rows[folder_focus].empty())
						choose_folder(std::string());
					else
						open_folder(at_roots ? folder_rows[folder_focus] : folder_path + "/" + folder_rows[folder_focus]);
				}
				Present(selected, status, connected, sidebar_focused, false, false);
				Threading::Sleep(16);
				continue;
			}
			if (save_import.Visible()) // 565 in the app
			{
				static constexpr u32 directions[] = {ORBIS_PAD_BUTTON_UP, ORBIS_PAD_BUTTON_DOWN, ORBIS_PAD_BUTTON_LEFT, ORBIS_PAD_BUTTON_RIGHT};
				u32 dialog_navigation = 0;
				for (const u32 direction : directions)
					if (!dialog_navigation && (buttons & direction))
						dialog_navigation = direction;
				if (connected && !dialog_navigation)
					dialog_navigation = data.leftStick.y < 72 ? ORBIS_PAD_BUTTON_UP : data.leftStick.y > 184 ? ORBIS_PAD_BUTTON_DOWN :
					                    data.leftStick.x < 72 ? ORBIS_PAD_BUTTON_LEFT : data.leftStick.x > 184 ? ORBIS_PAD_BUTTON_RIGHT : 0;
				const bool moves = dialog_navigation && (dialog_navigation != held_direction || now >= next_repeat);
				if (moves)
					next_repeat = now + (dialog_navigation == held_direction ? 0.12 : 0.35);
				held_direction = dialog_navigation;
				const u32 chosen = pressed & (ORBIS_PAD_BUTTON_CROSS | ORBIS_PAD_BUTTON_CIRCLE);
				if (moves || chosen)
				{
					std::vector<std::string> serials;
					for (const Item& item : library)
						serials.push_back(item.serial);
					save_import.Press(moves ? dialog_navigation : 0, chosen, serials, status);
				}
				Present(selected, status, connected, sidebar_focused, false, false);
				Threading::Sleep(16);
				continue;
			}
			ForjaAbiertas::AvisosQuietos(room.Visible()); // 646 in the app
			ForjaSala::DiAviso(false);
			if (room.Visible()) // 569 in the app
			{
				static constexpr u32 directions[] = {ORBIS_PAD_BUTTON_UP, ORBIS_PAD_BUTTON_DOWN};
				u32 dialog_navigation = 0;
				for (const u32 direction : directions)
					if (!dialog_navigation && (buttons & direction))
						dialog_navigation = direction;
				if (connected && !dialog_navigation)
					dialog_navigation = data.leftStick.y < 72 ? ORBIS_PAD_BUTTON_UP : data.leftStick.y > 184 ? ORBIS_PAD_BUTTON_DOWN : 0;
				if (!room.Typed(library, status))
				{
					const bool moves = dialog_navigation && (dialog_navigation != held_direction || now >= next_repeat);
					if (moves)
						next_repeat = now + (dialog_navigation == held_direction ? 0.12 : 0.35);
					const u32 chosen = pressed & (ORBIS_PAD_BUTTON_CROSS | ORBIS_PAD_BUTTON_CIRCLE);
					if (moves || chosen)
						room.Press(moves ? dialog_navigation : 0, chosen, library);
					if (room.Starts(library, path))
					{
						platform = GamePlatform::PS2;
						start = true;
						g_from_room = true;
						ProbeLog("Game menu: the room starts %s\n", path.c_str());
						break;
					}
				}
				held_direction = dialog_navigation;
				Present(selected, status, connected, sidebar_focused, false, false);
				Threading::Sleep(16);
				continue;
			}
			if (!account.Visible())
				account.Closed(status);
			else // 570 in the app
			{
				static constexpr u32 directions[] = {ORBIS_PAD_BUTTON_UP, ORBIS_PAD_BUTTON_DOWN, ORBIS_PAD_BUTTON_LEFT, ORBIS_PAD_BUTTON_RIGHT};
				u32 dialog_navigation = 0;
				for (const u32 direction : directions)
					if (!dialog_navigation && (buttons & direction))
						dialog_navigation = direction;
				if (connected && !dialog_navigation)
					dialog_navigation = data.leftStick.y < 72 ? ORBIS_PAD_BUTTON_UP : data.leftStick.y > 184 ? ORBIS_PAD_BUTTON_DOWN : 0;
				if (!account.Typed(now))
				{
					const bool moves = dialog_navigation && (dialog_navigation != held_direction || now >= next_repeat);
					if (moves)
						next_repeat = now + (dialog_navigation == held_direction ? 0.12 : 0.35);
					const u32 chosen = pressed & (ORBIS_PAD_BUTTON_CROSS | ORBIS_PAD_BUTTON_CIRCLE);
					if (moves || chosen)
						account.Press(moves ? dialog_navigation : 0, chosen);
					if (!account.Visible())
						AchievementsAccount::Publish();
				}
				held_direction = dialog_navigation;
				Present(selected, status, connected, sidebar_focused, false, false);
				Threading::Sleep(16);
				continue;
			}
			// Forja SX2: the updater. A newer build than this one is offered once per app run; OPTIONS offers it again.
			if (!s_update_asked && !exit_dialog_visible && !language_dialog_visible && PS4Release::HasUpdate())
			{
				s_update_asked = true;
				update_dialog_visible = true;
				update_confirm = true;
			}
			if (update_dialog_visible)
			{
				if (pressed & ORBIS_PAD_BUTTON_LEFT || (connected && data.leftStick.x < 72))
					update_confirm = true;
				else if (pressed & ORBIS_PAD_BUTTON_RIGHT || (connected && data.leftStick.x > 184))
					update_confirm = false;
				if (pressed & ORBIS_PAD_BUTTON_CIRCLE)
					update_dialog_visible = false;
				else if (pressed & ORBIS_PAD_BUTTON_CROSS)
				{
					if (update_confirm)
						PS4Release::StartDownload();
					update_dialog_visible = false;
				}
				Present(selected, status, connected, sidebar_focused, false, false, update_dialog_visible, update_confirm);
				Threading::Sleep(16);
				continue;
			}
			if ((pressed & ORBIS_PAD_BUTTON_OPTIONS) && !sidebar_focused && !items.empty() && !items[selected].path.empty() &&
				(view == LibraryView::Library || view == LibraryView::Recent || view == LibraryView::Favorites))
			{
				game_setup = ReadGameSetup(items[selected].name, items[selected].path, settings);
				game_dialog_row = 0;
				game_dialog_visible = true;
				ProbeLog("Game menu: settings of %s (%s %08X, own profile %d)\n", items[selected].name.c_str(), game_setup.serial.c_str(),
					game_setup.crc, game_setup.own ? 1 : 0);
				PublishGameDialog(true, game_setup, 0);
				Present(selected, status, connected, sidebar_focused, false, false);
				Threading::Sleep(16);
				continue;
			}
			if ((pressed & ORBIS_PAD_BUTTON_OPTIONS) && PS4Release::HasUpdate() &&
				PS4Release::State() != PS4Release::DownloadState::Downloading && PS4Release::State() != PS4Release::DownloadState::Ready)
			{
				update_dialog_visible = true;
				update_confirm = true;
				Present(selected, status, connected, sidebar_focused, false, false, true, true);
				Threading::Sleep(16);
				continue;
			}
			if (exit_dialog_visible)
			{
				u32 dialog_navigation = 0;
				if (buttons & ORBIS_PAD_BUTTON_LEFT)
					dialog_navigation = ORBIS_PAD_BUTTON_LEFT;
				else if (buttons & ORBIS_PAD_BUTTON_RIGHT)
					dialog_navigation = ORBIS_PAD_BUTTON_RIGHT;
				else if (connected && data.leftStick.x < 72)
					dialog_navigation = ORBIS_PAD_BUTTON_LEFT;
				else if (connected && data.leftStick.x > 184)
					dialog_navigation = ORBIS_PAD_BUTTON_RIGHT;
				if (dialog_navigation && (dialog_navigation != held_direction || now >= next_repeat))
				{
					exit_confirm = dialog_navigation == ORBIS_PAD_BUTTON_LEFT;
					next_repeat = now + (dialog_navigation == held_direction ? 0.12 : 0.35);
				}
				held_direction = dialog_navigation;
				if (pressed & ORBIS_PAD_BUTTON_LEFT)
					exit_confirm = true;
				else if (pressed & ORBIS_PAD_BUTTON_RIGHT)
					exit_confirm = false;
				if (pressed & ORBIS_PAD_BUTTON_CIRCLE)
					exit_dialog_visible = false;
				else if (pressed & ORBIS_PAD_BUTTON_CROSS)
				{
					if (exit_confirm)
						break;
					exit_dialog_visible = false;
				}
				Present(selected, status, connected, sidebar_focused, exit_dialog_visible, exit_confirm);
				Threading::Sleep(16);
				continue;
			}
			if ((pressed & ORBIS_PAD_BUTTON_CIRCLE) && IsSettingsView(view) && !sidebar_focused)
			{
				// Forja SX2: Circle leaves the Settings list for the sidebar instead of asking to exit.
				sidebar_focused = true;
				Present(selected, status, connected, sidebar_focused, false, false);
				Threading::Sleep(16);
				continue;
			}
			if (pressed & ORBIS_PAD_BUTTON_CIRCLE)
			{
				boot_disc_when_ready = false;
				exit_dialog_visible = true;
				exit_confirm = false;
				Present(selected, status, connected, sidebar_focused, true, false);
				Threading::Sleep(16);
				continue;
			}
			if ((pressed & ORBIS_PAD_BUTTON_TRIANGLE) && view == LibraryView::Disc)
			{
				if (disc_probe.WaitsForAnother()) // 705 in the app: look at this one again. It starts once the wait ends, above
				{
					disc_probe.Stop();
					disc_no_use = false;
				}
				else
					probe_disc(false);
			}
			else if (pressed & ORBIS_PAD_BUTTON_TRIANGLE)
			{
				const std::string old_path = items[selected].path;
				library = Scan();
				library_cover_index = 0;
				items = BuildView(library, view, favorites, recent);
				pump_library_cover();
				const auto old_item = std::find_if(items.begin(), items.end(), [&](const Item& item) { return item.path == old_path; });
				selected = old_item == items.end() ? 0 : static_cast<size_t>(old_item - items.begin());
				Publish(items, view);
				look_for_rooms(); // 646 in the app
				status.clear();
			}
			if (pressed & (ORBIS_PAD_BUTTON_L1 | ORBIS_PAD_BUTTON_R1))
			{
				constexpr unsigned view_count = LibraryViewCount;
				unsigned next = static_cast<unsigned>(view);
				next = pressed & ORBIS_PAD_BUTTON_L1 ? (next + view_count - 1) % view_count : (next + 1) % view_count;
				set_view(static_cast<LibraryView>(next));
			}
			u32 navigation = 0;
			if (buttons & ORBIS_PAD_BUTTON_LEFT)
				navigation = ORBIS_PAD_BUTTON_LEFT;
			else if (buttons & ORBIS_PAD_BUTTON_RIGHT)
				navigation = ORBIS_PAD_BUTTON_RIGHT;
			else if (buttons & ORBIS_PAD_BUTTON_UP)
				navigation = ORBIS_PAD_BUTTON_UP;
			else if (buttons & ORBIS_PAD_BUTTON_DOWN)
				navigation = ORBIS_PAD_BUTTON_DOWN;
			if (connected && navigation == 0)
			{
				if (data.leftStick.x < 72)
					navigation = ORBIS_PAD_BUTTON_LEFT;
				else if (data.leftStick.x > 184)
					navigation = ORBIS_PAD_BUTTON_RIGHT;
				else if (data.leftStick.y < 72)
					navigation = ORBIS_PAD_BUTTON_UP;
				else if (data.leftStick.y > 184)
					navigation = ORBIS_PAD_BUTTON_DOWN;
			}
			const bool carousel = settings.style == ForjaStyle::Carousel; // compilation 145
			constexpr size_t grid_columns = ForjaStyle::GridColumns;
			if (navigation && (navigation != held_direction || now >= next_repeat))
			{
				// Compilation 143: `sidebar_focused` is the bar of sections on top (Up from the first row; Left/Right change the section).
				if (sidebar_focused)
				{
					unsigned next = static_cast<unsigned>(view);
					if (navigation == ORBIS_PAD_BUTTON_LEFT && next > 0)
						set_view(static_cast<LibraryView>(next - 1));
					else if (navigation == ORBIS_PAD_BUTTON_RIGHT && next + 1 < LibraryViewCount)
						set_view(static_cast<LibraryView>(next + 1));
					else if (navigation == ORBIS_PAD_BUTTON_DOWN)
						sidebar_focused = false;
				}
				else if (IsSettingsView(view))
				{
					const SettingRow row = PageRow(view, settings_row);
					if (navigation == ORBIS_PAD_BUTTON_UP && settings_row == 0)
						sidebar_focused = true;
					else if (navigation == ORBIS_PAD_BUTTON_UP && settings_row > 0)
						--settings_row;
					else if (navigation == ORBIS_PAD_BUTTON_DOWN && settings_row + 1 < PageRowCount(view))
						++settings_row;
					else if ((navigation == ORBIS_PAD_BUTTON_LEFT || navigation == ORBIS_PAD_BUTTON_RIGHT) && row == SET_LANGUAGE)
						apply_language((ForjaLang::Current() + (navigation == ORBIS_PAD_BUTTON_LEFT ? ForjaLang::LanguageCount - 1 : 1)) %
						               ForjaLang::LanguageCount);
					else if (view == LibraryView::Storage || view == LibraryView::Online)
					{
						// Compilation 98: what to show is adjusted; the folder opens with X, and the rest are numbers.
						if (row == SET_GAMES_SOURCE && (navigation == ORBIS_PAD_BUTTON_LEFT || navigation == ORBIS_PAD_BUTTON_RIGHT))
							change_source(navigation == ORBIS_PAD_BUTTON_LEFT ? -1 : 1, false);
					}
					else if (navigation == ORBIS_PAD_BUTTON_LEFT)
						change_setting(-1, false);
					else if (navigation == ORBIS_PAD_BUTTON_RIGHT)
						change_setting(1, false);
					PublishSettings(settings, settings_row);
				}
				else if (carousel && view != LibraryView::Disc) // compilation 145: the drum goes round
				{
					if (navigation == ORBIS_PAD_BUTTON_LEFT && !items.empty())
						selected = (selected + items.size() - 1) % items.size();
					else if (navigation == ORBIS_PAD_BUTTON_RIGHT && !items.empty())
						selected = (selected + 1) % items.size();
					else if (navigation == ORBIS_PAD_BUTTON_UP)
						sidebar_focused = true;
				}
				else
				{
					const size_t column = selected % grid_columns;
					const size_t row = selected / grid_columns;
					const size_t row_count = (items.size() + grid_columns - 1) / grid_columns;
					if (navigation == ORBIS_PAD_BUTTON_LEFT && column == 0)
						; // the first column: nothing to its left
					else if (navigation == ORBIS_PAD_BUTTON_LEFT)
						--selected;
					else if (navigation == ORBIS_PAD_BUTTON_RIGHT && column + 1 < grid_columns && selected + 1 < items.size())
						++selected;
					else if (navigation == ORBIS_PAD_BUTTON_UP && selected >= grid_columns)
						selected -= grid_columns;
					else if (navigation == ORBIS_PAD_BUTTON_UP)
						sidebar_focused = true;
					else if (navigation == ORBIS_PAD_BUTTON_DOWN && row + 1 < row_count)
						selected = std::min(selected + grid_columns, items.size() - 1);
				}
				next_repeat = now + (navigation == held_direction ? 0.10 : 0.35);
				if (!IsSettingsView(view) || sidebar_focused)
					status.clear();
			}
			held_direction = navigation;
			// Forja SX2 (compilation 41): Square on the Disc panel copies the disc to the PS4, or cancels the copy running.
			if ((pressed & ORBIS_PAD_BUTTON_SQUARE) && !sidebar_focused && view == LibraryView::Disc)
			{
				if (PS4DiscCopy::Busy())
				{
					PS4DiscCopy::Cancel();
					status = disc_status = T("Terminando la copia...");
				}
				else // 703 in the app: the copy starts by itself once the disc is read. Before, Triangle and then Square again
				{
					// 706 in the app: it is always looked at again first, as with X: it may be another one, and then the title and "it's copied" are the old one's.
					probe_disc(false);
					copy_disc_when_ready = disc_probe.active;
					if (copy_disc_when_ready)
						status = disc_status = T("La copia empieza sola cuando la unidad lea el disco.");
				}
			}
			if ((pressed & ORBIS_PAD_BUTTON_SQUARE) && !sidebar_focused && view != LibraryView::Disc)
			{
				const std::string selected_path = items[selected].path;
				if (!selected_path.empty())
				{
					const auto found = std::find(favorites.begin(), favorites.end(), selected_path);
					const bool removing = found != favorites.end();
					if (removing)
						favorites.erase(found);
					else
						favorites.push_back(selected_path);
					status = SavePathList(FavoritesFile, favorites) ?
					             (removing ? T("Quitado de favoritos.") : T("Agregado a favoritos.")) :
					             T("No se pudieron guardar los favoritos.");
					items = BuildView(library, view, favorites, recent);
					const auto same_item = std::find_if(items.begin(), items.end(), [&](const Item& item) { return item.path == selected_path; });
					selected = same_item == items.end() ? std::min(selected, items.size() - 1) : static_cast<size_t>(same_item - items.begin());
					Publish(items, view);
				}
			}
			if (pressed & ORBIS_PAD_BUTTON_CROSS)
			{
				if (sidebar_focused)
				{
					sidebar_focused = false;
					continue;
				}
				if (IsSettingsView(view))
				{
					// Forja SX2: X moves the selected setting to its next choice (and wraps around); on Idioma it opens the picker.
					const SettingRow row = PageRow(view, settings_row);
					if (row == SET_LANGUAGE)
					{
						language_dialog_visible = true;
						language_focus = ForjaLang::Current();
						PublishLanguageDialog(true, language_focus);
					}
					else if (row == SET_GAMES_FOLDER)
						open_folder(std::string());
					else if (row == SET_IMPORT_SAVE)
					{
						status.clear();
						save_import.Open();
					}
					else if (row == SET_ONLINE_OPEN)
					{
						status.clear();
						room.Open(library);
					}
					else if (row == SET_ONLINE_NAME)
					{
						status = room.Rename() ? "" : T("El teclado de la PS4 no abrió");
					}
					else if (row == SET_ONLINE_BACK || row == SET_ONLINE_SAVED) // 675, 679 in the app
					{
						status.clear();
						ForjaVolver::Recuerdo match;
						const bool back = row == SET_ONLINE_BACK;
						if (PS4DiscCopy::Busy())
							status = T("Hay una copia del disco en curso: espera a que termine o cancélala con □ en Disco.");
						else if (!(back ? ForjaVolver::Billete(match) : ForjaVolver::Partida(match)))
							status = T("Esa partida ya terminó");
						else if (back)
							room.Return(match);
						else if (!room.GoOn(match, library))
							status = T("El juego de esa partida no está en la biblioteca");
						OnlineRoom::PublishMatches();
					}
					else if (row == SET_ONLINE_CREATE || row == SET_ONLINE_JOIN) // 569 in the app
					{
						status.clear();
						if (PS4DiscCopy::Busy())
							status = T("Hay una copia del disco en curso: espera a que termine o cancélala con □ en Disco.");
						else if (row == SET_ONLINE_CREATE)
							room.Create(library);
						else if (!room.Write(false))
							status = T("El teclado de la PS4 no abrió");
					}
					else if (row == SET_ACHIEVEMENTS) // 570 in the app
					{
						status.clear();
						account.Open();
					}
					else if (row == SET_GAMES_SOURCE)
						change_source(1, true);
					else if (view != LibraryView::Storage)
						change_setting(1, true);
					Present(selected, status, connected, false, false, false);
					Threading::Sleep(16);
					continue;
				}
				if (PS4DiscCopy::Busy())
				{
					// Forja SX2 (compilation 41): no game while the drive and the storage are the copy's.
					status = T("Hay una copia del disco en curso: espera a que termine o cancélala con □ en Disco.");
					Present(selected, status, connected, false, false, false);
					Threading::Sleep(16);
					continue;
				}
				if (view == LibraryView::Disc)
				{
					// Re-probe before launch, so an ejected/replaced DVD cannot use old metadata.
					probe_disc(true);
					Present(selected, status, connected, false, false, false);
					Threading::Sleep(16);
					continue;
				}
				path = items[selected].path;
				struct stat info{};
				if (path.empty())
					status = view == LibraryView::Disc     ? T("El soporte de disco físico está en preparación.") :
					         IsSettingsView(view) ? T("Aquí irán las opciones de ajustes.") :
					                                         T("No hay juegos en esta vista.");
				else if (stat(path.c_str(), &info) != 0 || !S_ISREG(info.st_mode) || info.st_size <= 0)
					status = T("Archivo no disponible. Pulsa Triángulo para actualizar.");
				else
				{
					// (AI-assisted) Keep an unreadable/unsupported image in the launcher
					// with an error, instead of tearing down the UI and exiting the app.
					InputIsoFile image;
					Error image_error;
					if (!image.Open(path, &image_error))
					{
						status = T("No se puede abrir el juego: ") + image_error.GetDescription();
						ProbeLog("Game menu: launch rejected %s: %s\n", path.c_str(), image_error.GetDescription().c_str());
						Present(selected, status, connected, false, false, false);
						Threading::Sleep(16);
						continue;
					}
					image.Close();
					recent.erase(std::remove(recent.begin(), recent.end(), path), recent.end());
					recent.insert(recent.begin(), path);
					if (recent.size() > 24)
						recent.resize(24);
					if (!SavePathList(RecentFile, recent))
						ProbeLog("Game menu: could not save recent list\n");
					Present(selected, T("Iniciando..."), connected, false, false, false);
					// Consume the confirmation before handing the controller to the game.
					while (scePadReadState(pad, &data) == 0 && data.connected && (data.buttons & ORBIS_PAD_BUTTON_CROSS))
						Threading::Sleep(16);
					start = true;
					ProbeLog("Game menu: selected %s\n", path.c_str());
					platform = items[selected].platform;
					break;
				}
			}
			if (view == LibraryView::Disc && (shown_disc_state != disc_status || shown_disc_no_use != disc_no_use)) // 705 in the app
			{
				shown_disc_state = disc_status;
				shown_disc_no_use = disc_no_use;
				MTGS::RunOnGSThread([state = shown_disc_state, no_use = shown_disc_no_use]() {
					s_disc_state = state;
					s_disc_no_use = no_use;
				});
			}
			Present(selected, connected ? (view == LibraryView::Disc && status.empty() ? disc_status : status) : T("Conecta un control para elegir un juego."), connected,
				sidebar_focused, false, false);
			Threading::Sleep(16);
		}
		// Never destroy a live probe or leave a detached thread using menu state.
		disc_cover.Cancel();
		while (disc_cover.Active() && !disc_cover.Collect())
		{
			Present(selected, T("Terminando de bajar la portada..."), true, sidebar_focused, false, false);
			Threading::Sleep(16);
		}
		// The driver timeout is requested per command; hardware behavior needs proper testing.
		disc_probe.Stop(); // 703 in the app
		while (disc_probe.active && !disc_probe.Collect())
		{
			Present(selected, T("Terminando de detectar el disco..."), true, sidebar_focused, false, false);
			Threading::Sleep(16);
		}
		if (start && path == PS4Disc::DevicePath)
		{
			OrbisPadData released{};
			while (scePadReadState(pad, &released) == 0 && released.connected && (released.buttons & ORBIS_PAD_BUTTON_CROSS))
				Threading::Sleep(16);
		}
		MTGS::RunOnGSThread([start]() {
			s_visible = false;
			s_sidebar_focused = false;
			s_exit_dialog_visible = false;
			s_exit_confirm = false;
			s_update_dialog_visible = false;
			s_language_dialog_visible = false;
			s_folder_dialog_visible = false;
			s_import_visible = false;
			s_items.clear();
			s_status.clear();
			s_loading_visible = start;
			s_loading_carousel = false;
			s_loading_progress = start ? 10u : 0u;
			s_loading_status = start ? T("Preparando el emulador...") : "";
			ClearCoverTextures();
			if (start)
				GSPresentCurrentFrame();
		});
		MTGS::WaitGS(false);
		g_forja_menu_active.store(false, std::memory_order_relaxed);
		return start;
	}

	bool Render()
	{
		ForjaLang::NewFrame();
		if (s_intro_visible)
		{
			ImDrawList* draw = ImGui::GetBackgroundDrawList();
			const ImVec2 size = ImGui::GetIO().DisplaySize;
			draw->AddRectFilled(ImVec2(0, 0), size, IM_COL32(0, 0, 0, 255));
			if (ImTextureData* frame = GetIntroTexture())
			{
				const float scale = std::min(size.x / static_cast<float>(frame->Width), size.y / static_cast<float>(frame->Height));
				const ImVec2 frame_size(frame->Width * scale, frame->Height * scale);
				const ImVec2 origin((size.x - frame_size.x) * 0.5f, (size.y - frame_size.y) * 0.5f);
				draw->AddImage(frame->GetTexRef(), origin, ImVec2(origin.x + frame_size.x, origin.y + frame_size.y));
			}
			return true;
		}
		if (s_loading_visible)
		{
			ImDrawList* draw = ImGui::GetBackgroundDrawList();
			ImFont* font = MenuFont();
			const ImVec2 size = ImGui::GetIO().DisplaySize;
			const float scale = std::min(size.x / 1920.0f, size.y / 1080.0f);
			const ImVec2 origin((size.x - 1920.0f * scale) * 0.5f, (size.y - 1080.0f * scale) * 0.5f);
			const auto point = [&](float x, float y) { return ImVec2(origin.x + x * scale, origin.y + y * scale); };
			draw->AddRectFilled(ImVec2(0, 0), size, IM_COL32(2, 7, 15, 255));
			if (ImTextureData* background = GetCoverTexture(FindUiAsset("loading_background")))
				draw->AddImage(background->GetTexRef(), point(0, 0), point(1920, 1080));
			if (s_loading_carousel)
			{
				constexpr float travel = 2380.0f;
				constexpr float spacing = 520.0f;
				constexpr float art_size = 220.0f;
				for (unsigned index = 0; index < 4; index++)
				{
					const float x = std::fmod(s_loading_carousel_phase + static_cast<float>(index) * spacing, travel) - 230.0f;
					char name[32];
					std::snprintf(name, sizeof(name), "loading_carousel_%u", index + 1);
					if (ImTextureData* art = GetCoverTexture(FindUiAsset(name)))
						draw->AddImage(art->GetTexRef(), point(x, 475), point(x + art_size, 475 + art_size),
							ImVec2(0, 0), ImVec2(1, 1), IM_COL32(225, 240, 255, 235));
				}
			}

			// (AI-assisted) CyberTV-style loading bar: compact dark rail, neon glow,
			// blue/cyan fill, highlight and a real stage percentage. Needs proper testing
			// on a 720p console output in addition to the normal 1080p path.
			constexpr float bx = 630.0f, bw = 660.0f, bh = 14.0f;
			const float by = s_loading_carousel ? 748.0f : 674.0f;
			const float progress = static_cast<float>(std::min(s_loading_progress, 100u)) / 100.0f;
			const float fill_width = std::max(0.0f, (bw - 4.0f) * progress);
			for (int glow = 4; glow >= 1; --glow)
			{
				const float spread = static_cast<float>(glow) * 5.0f;
				draw->AddRectFilled(point(bx - spread, by - spread), point(bx + bw + spread, by + bh + spread),
					IM_COL32(0, 126, 255, 12 + (4 - glow) * 7), (7.0f + spread) * scale);
			}
			draw->AddRectFilled(point(bx, by), point(bx + bw, by + bh), IM_COL32(5, 18, 35, 245), 7.0f * scale);
			draw->AddRect(point(bx, by), point(bx + bw, by + bh), IM_COL32(49, 94, 143, 235), 7.0f * scale,
				1.0f * scale, 0);
			if (fill_width > 0.0f)
			{
				draw->AddRectFilledMultiColor(point(bx + 2, by + 2), point(bx + 2 + fill_width, by + bh - 2),
					IM_COL32(0, 88, 255, 255), IM_COL32(0, 220, 255, 255),
					IM_COL32(0, 178, 255, 255), IM_COL32(34, 126, 255, 255));
				if (fill_width > 8.0f)
					draw->AddRectFilled(point(bx + 4, by + 3), point(bx + fill_width - 2, by + 6),
						IM_COL32(220, 250, 255, 125), 1.5f * scale);
			}
			char percentage[16];
			std::snprintf(percentage, sizeof(percentage), "%u%%", std::min(s_loading_progress, 100u));
			const float percent_width = font->CalcTextSizeA(17.0f * scale, FLT_MAX, 0.0f, percentage).x / scale;
			draw->AddText(font, 17.0f * scale, point(960.0f - percent_width * 0.5f, by + 29),
				IM_COL32(190, 218, 241, 255), percentage);
			if (!s_loading_status.empty())
			{
				const float status_width = TextWidth(font, 18.0f * scale, s_loading_status.c_str()) / scale;
				DrawText(draw, font, 18.0f * scale, point(960.0f - status_width * 0.5f, by + 62), IM_COL32(213, 232, 249, 255),
					s_loading_status.c_str());
			}
			return true;
		}
		const auto menu_state = UnpackInGameMenuState(s_in_game_state.load(std::memory_order_acquire));
		if (menu_state.visible)
		{
			const unsigned selected_row = menu_state.selected;
			const unsigned max_upscale = menu_state.max_upscale;
			const unsigned upscale = menu_state.upscale;
			const unsigned aspect = menu_state.aspect;
			const bool show_performance_overlay = menu_state.show_overlay;
			const int ee_rate = menu_state.ee_rate;
			ImDrawList* draw = ImGui::GetBackgroundDrawList();
			ImFont* font = MenuFont();
			const ImVec2 size = ImGui::GetIO().DisplaySize;
			const float scale = std::min(size.x / 1920.0f, size.y / 1080.0f);
			const auto point = [scale](float x, float y) { return ImVec2(x * scale, y * scale); };
			const auto image = [&](const char* name, float x, float y, float w, float h) {
				if (ImTextureData* texture = GetCoverTexture(FindUiAsset(name)))
					draw->AddImage(texture->GetTexRef(), point(x, y), point(x + w, y + h));
			};
			const ImU32 white = IM_COL32(239, 246, 253, 255);
			const ImU32 muted = IM_COL32(145, 171, 193, 255);
			const ImU32 accent = IM_COL32(45, 153, 255, 255);
			// Compilation 124 (Joseph, 2026-11-07, after DolphinPS4's L3+R3 menu): one list on the left, half see-through, the game still
			// there on the right. The tabs of compilation 35 are the list's sections; L1/R1 jump between them (main.cpp).
			constexpr float PANEL_W = 860.0f;
			const ImU32 panel = IM_COL32(7, 24, 40, 205);
			draw->AddRectFilled(ImVec2(0, 0), size, IM_COL32(0, 5, 14, 80));
			draw->AddRectFilled(point(0, 0), point(PANEL_W, 1080), panel, 0.0f);
			draw->AddLine(point(PANEL_W, 0), point(PANEL_W, 1080), IM_COL32(36, 127, 204, 200), 2.0f * scale);
			image("status_controle", 40, 38, 40, 34);
			DrawText(draw, font, 32.0f * scale, point(96, 34), white, T("Menú del emulador"), 520.0f * scale);
			DrawText(draw, font, 17.0f * scale, point(640, 46), muted,
				g_match.load(std::memory_order_relaxed) == Match::On ? T("EL JUEGO SIGUE") : T("JUEGO EN PAUSA"), 190.0f * scale); // 655: online
			// Forja SX2: which profiles this game has (pcsx2/ForjaGameProfile.h). The buffers are big for the translations
			// (2026-10-19): a Russian or Chinese letter takes two or three bytes.
			const auto yes_no = [](bool on) { return on ? T("Sí") : T("No"); };
			char profile_label[256];
			std::snprintf(profile_label, sizeof(profile_label), TF("Perfil de este juego:  de fábrica %s  ·  tuyo %s"),
				menu_state.has_factory ? T("sí") : T("no"), menu_state.has_player ? T("sí") : T("no"));
			if (const Match match = g_match.load(std::memory_order_relaxed); match != Match::None) // 655 in the app: what isn't here, and why
				std::snprintf(profile_label, sizeof(profile_label), "%s", match == Match::On ?
					T("En línea no hay estados, trucos, CPU ni reinicio: cambiarían el juego solo en tu PS4") :
					T("La sala terminó. Para guardar o cambiar ajustes, abre el juego de nuevo desde la biblioteca."));
			DrawText(draw, font, 17.0f * scale, point(40, 92), muted, profile_label, 790.0f * scale);
			draw->AddLine(point(40, 128), point(PANEL_W - 30, 128), IM_COL32(38, 103, 157, 150), 1.0f * scale);
			static constexpr const char* origin_names[] = {N_("global"), N_("perfil de fábrica"), N_("tu perfil")};
			const auto origin = [&](unsigned index) { return T(origin_names[std::min(index, 2u)]); };
			char resolution[256];
			std::snprintf(resolution, sizeof(resolution), upscale == 1 ? TF("Resolución interna:  < %ux >  (nativa)") :
			                                                             TF("Resolución interna:  < %ux >"), upscale);
			if (menu_state.upscale_from > upscale) // 464 in the app: the resolution gave way
				std::snprintf(resolution, sizeof(resolution), TF("Resolución interna:  < %ux >  (bajó sola desde %ux)"), upscale, menu_state.upscale_from);
			static constexpr const char* aspect_names[] = {N_("Estirar"), N_("Auto"), "4:3", "16:9", "10:7"};
			char aspect_label[256];
			std::snprintf(aspect_label, sizeof(aspect_label), TF("Relación de aspecto:  < %s >"), T(aspect_names[std::min(aspect, 4u)]));
			char performance_label[256];
			std::snprintf(performance_label, sizeof(performance_label), TF("Contador de rendimiento:  < %s >"),
				yes_no(show_performance_overlay));
			// Forja SX2: los mismos porcentajes que muestra PCSX2 para EECycleRate -3..3; -4..-6 (compilación 36) son experimentales.
			static constexpr const char* ee_names[] = {N_("27 % (exp.)"), N_("31 % (exp.)"), N_("36 % (exp.)"), "50 %", "60 %", "75 %",
				N_("100 % (PS2 real)"), "130 %", "150 %", "180 %", "200 %", "300 %"}; // 628 in the app: ForjaCpuPs2.h's steps
			static_assert(std::size(ee_names) == std::size(ForjaCpuPs2::Porcientos));
			char ee_label[256];
			std::snprintf(ee_label, sizeof(ee_label), TF("Velocidad del CPU de la PS2:  < %s >"), T(ee_names[std::clamp(ee_rate, -6, 5) + 6]));
			// Forja SX2: the game's profile rows. Video mode: the EE rate while a movie plays (0 = off).
			static constexpr const char* video_names[] = {N_("No"), "100 %", "75 %", "60 %", "50 %", "36 %", N_("Auto")};
			char video_label[256];
			std::snprintf(video_label, sizeof(video_label), TF("Modo video:  < %s >"), T(video_names[std::min(menu_state.video, 6u)]));
			char video_description[512];
			std::snprintf(video_description, sizeof(video_description), TF("%s Para este juego  ·  ahora: %s"),
				menu_state.video == 6 ? T("Busca el CPU de la PS2 que da más cuadros en cada video (31 a 100 %).") :
										T("CPU de la PS2 durante las cinemáticas."),
				origin(menu_state.video_origin));
			// Forja SX2 (compilation 44): the picture's sharpness (main.cpp, ApplyGameSharpness).
			static constexpr const char* sharpness_names[] = {N_("Suave"), N_("Nítida"), "CAS", N_("CAS fuerte"), N_("Píxeles")};
			static constexpr const char* sharpness_descriptions[] = {
				N_("Como hasta ahora: la imagen escalada y suavizada. Se guarda para este juego"),
				N_("Bilineal nítido: bordes más definidos, sin costo. Se guarda para este juego"),
				N_("AMD CAS (de la familia del FSR): realza el detalle al agrandar la imagen. Cuesta muy poco"),
				N_("AMD CAS al máximo: aún más detalle; puede verse algo granulado"),
				N_("Sin filtro: cada píxel tal cual, estilo retro. Se guarda para este juego")};
			char sharpness_label[256];
			std::snprintf(sharpness_label, sizeof(sharpness_label), TF("Nitidez:  < %s >"), T(sharpness_names[std::min(menu_state.sharpness, 4u)]));
			// Forja SX2 (compilation 40): No, Sí (PS5SX2's, for a steady 30) and Fluida (every refresh the game leaves empty).
			static constexpr const char* frame_gen_names[] = {N_("No"), N_("Sí"), N_("Fluida"), N_("30 fijos")}; // 540 in the app: the fourth
			char frame_gen_label[256];
			std::snprintf(frame_gen_label, sizeof(frame_gen_label), TF("Generación de cuadros:  < %s >"),
				T(frame_gen_names[std::min(menu_state.frame_gen, 3u)]));
			char frame_gen_description[512];
			std::snprintf(frame_gen_description, sizeof(frame_gen_description), TF("%s Para este juego  ·  ahora: %s"),
				menu_state.frame_gen == 3 ? T("Deja el juego en 30 parejos y genera los otros 30 (25 y 25 en los europeos a 50 Hz). Para juegos que van entre 35 y 55; si ya va a 60, se ve mejor en No.") :
				menu_state.frame_gen == 2 ? T("Rellena cada refresco que la tele repetiría (juegos PAL, cuadros desparejos).") :
											T("Muestra a 60 un juego estable a 30 (experimental)."),
				origin(menu_state.frame_gen_origin));
			// Forja SX2 (compilation 47): "Saltar cuadros" (main.cpp, UpdateGsSkip; GSRendererPS4.cpp, VSync). 1.06: back in
			// Rendimiento without "(experimental)", and "1 de 2" says it skips even where the GS needs no help.
			// Compilation 82: and a fourth value, "1 de 2 sin guardián"; compilation 86: "1 de 2 rápido", the guard with short pauses
			// (without it, Dragon Ball's menus and the words at a fight's start and end flickered).
			static constexpr const char* gs_skip_names[] = {N_("No"), N_("Auto"), N_("1 de 2"), N_("1 de 2 rápido"), N_("2 de 3"), N_("Al vuelo")};
			char gs_skip_label[256];
			std::snprintf(gs_skip_label, sizeof(gs_skip_label), TF("Saltar cuadros (GS):  < %s >"), T(gs_skip_names[std::min(menu_state.gs_skip, 5u)]));
			char gs_skip_description[512];
			std::snprintf(gs_skip_description, sizeof(gs_skip_description),
				menu_state.gs_skip == 5 ? TF("Salta un cuadro solo cuando el GS se atrasa, y hasta dos seguidos: a velocidad completa con todas las imágenes que se puedan (Dragon Ball a dos)  ·  ahora: %s  ·  %s") :
				menu_state.gs_skip == 4 ? TF("Dibuja 1 cuadro de cada 3, con el guardián rápido: más velocidad que 1 de 2 donde el GS no da abasto (Dragon Ball a dos), pero la imagen va más a saltos  ·  ahora: %s  ·  %s") :
				menu_state.gs_skip == 3 ? TF("1 de cada 2 cuadros con el guardián rápido: pausa poco donde se notaría, para que las peleas vayan rápido (Dragon Ball a dos). Al abrir un menú puede verse una tanda corta  ·  ahora: %s  ·  %s") :
				menu_state.gs_skip == 2 ? TF("Siempre 1 de cada 2 cuadros, aunque el GS no lo necesite: mejor en Auto  ·  ahora: %s  ·  %s") :
										  TF("Si el GS no da abasto, dibuja 1 de cada 2 cuadros: el juego va a su velocidad  ·  ahora: %s  ·  %s"),
				menu_state.gs_skip_active ? T("saltando") : T("dibuja todos"), origin(menu_state.gs_skip_origin));
			static constexpr const char* cores_names[] = {N_("Global"), N_("Normal"), N_("Plan B"), N_("Apoyo gráfico"), N_("Propio")}; // 224: Apoyo gráfico; 234: sin GS aparte (perdió)
			char cores_label[256];
			std::snprintf(cores_label, sizeof(cores_label), TF("Núcleos de la CPU:  < %s >"), T(cores_names[std::min(menu_state.cores, 4u)]));
			char cores_description[512];
			std::snprintf(cores_description, sizeof(cores_description),
				TF("Reparto de EE, VU1 y GS (Plan B: EE 1, VU1 2, GS 3; Apoyo gráfico: además el sonido con los ayudantes en el 4 y el apoyo del GS solo en el 5). Para este juego  ·  ahora: %s"), origin(menu_state.cores_origin));
			// Forja SX2 (compilation 35): the automatic PS2 CPU speed (main.cpp, UpdateCpuAuto).
			static constexpr const char* cpu_auto_names[] = {N_("No"), N_("Hasta 75 %"), N_("Hasta 60 %"), N_("Hasta 50 %"),
				N_("Hasta 36 % (exp.)"), N_("Hasta 31 % (exp.)"), N_("Hasta 27 % (exp.)")};
			char cpu_auto_label[256];
			std::snprintf(cpu_auto_label, sizeof(cpu_auto_label), TF("CPU automático:  < %s >"), T(cpu_auto_names[std::min(menu_state.cpu_auto, 6u)]));
			char cpu_auto_description[512];
			if (menu_state.cpu_auto == 0)
				std::snprintf(cpu_auto_description, sizeof(cpu_auto_description), "%s",
					T("Baja el CPU de la PS2 solo en escenas pesadas: el juego va a su velocidad, con menos cuadros"));
			else
				std::snprintf(cpu_auto_description, sizeof(cpu_auto_description),
					TF("Solo en escenas pesadas, para este juego  ·  ahora: %s  ·  %s"),
					menu_state.cpu_auto_steps > 0 ? T(ee_names[std::clamp(ee_rate - static_cast<int>(menu_state.cpu_auto_steps), -6, 5) + 6]) :
													T("sin bajar"),
					origin(menu_state.cpu_auto_origin));
			// Forja SX2: save states (compilation 31). The slot is shared by the save and load rows.
			const unsigned slot = menu_state.slot + 1;
			char save_label[256], load_label[256], save_description[512], load_description[512];
			std::string state_date; // compilation 58: when the slot was saved
			{
				std::lock_guard lock(s_patch_text_mutex);
				state_date = s_state_date;
			}
			std::snprintf(save_label, sizeof(save_label), TF("Guardar estado:  < Ranura %u >"), slot);
			std::snprintf(load_label, sizeof(load_label), TF("Cargar estado:  < Ranura %u >"), slot);
			if (menu_state.action == STATE_SAVED)
				std::snprintf(save_description, sizeof(save_description), TF("Guardado en la ranura %u."), slot);
			else if (menu_state.action == STATE_SAVE_FAILED)
				std::snprintf(save_description, sizeof(save_description), TF("No se pudo guardar en la ranura %u."), slot);
			else if (menu_state.slot_used && !state_date.empty())
				std::snprintf(save_description, sizeof(save_description), TF("X: guarda aquí (reemplaza el del %s)"), state_date.c_str());
			else
				std::snprintf(save_description, sizeof(save_description), "%s",
					menu_state.slot_used ? T("X: guarda aquí (reemplaza lo que hay en esta ranura)") : T("X: guarda la partida en esta ranura (vacía)"));
			if (menu_state.action == STATE_EMPTY)
				std::snprintf(load_description, sizeof(load_description), TF("La ranura %u está vacía."), slot);
			else if (menu_state.action == STATE_LOAD_FAILED)
				std::snprintf(load_description, sizeof(load_description), TF("No se pudo cargar la ranura %u."), slot);
			else if (menu_state.action == STATE_LOAD_DAMAGED) // compilation 61
				std::snprintf(load_description, sizeof(load_description),
					TF("La ranura %u está dañada: rompía el juego y volviste a donde estabas. Guarda en otra ranura"), slot);
			else if (menu_state.slot_used && !state_date.empty())
				std::snprintf(load_description, sizeof(load_description), TF("Guardado el %s  ·  X: vuelve a ese momento y sigue jugando"),
					state_date.c_str());
			else
				std::snprintf(load_description, sizeof(load_description), "%s",
					menu_state.slot_used ? T("X: vuelve a ese momento y sigue jugando") : T("Ranura vacía"));
			// Each row's text by its name, not by its place: the rows moved into tabs in compilation 35.
			std::string row_labels[ROW_COUNT], row_descriptions[ROW_COUNT];
			{
				std::lock_guard lock(s_patch_text_mutex);
				for (unsigned r = 0; r < ROW_COUNT; r++)
				{
					row_labels[r] = s_row_labels[r];
					row_descriptions[r] = s_row_descriptions[r];
				}
			}
			const auto label_of = [&](unsigned row) -> const char* {
				if (row < ROW_COUNT && !row_labels[row].empty())
					return row_labels[row].c_str();
				switch (row)
				{
					case ROW_RESUME: return T("Volver al juego");
					case ROW_SAVE_STATE: return save_label;
					case ROW_LOAD_STATE: return load_label;
					case ROW_RESTART: return T("Reiniciar juego");
					case ROW_RESOLUTION: return resolution;
					case ROW_ASPECT: return aspect_label;
					case ROW_FRAME_GEN: return frame_gen_label;
					case ROW_SHARPNESS: return sharpness_label;
					case ROW_OVERLAY: return performance_label;
					case ROW_EE_RATE: return ee_label;
					case ROW_CPU_AUTO: return cpu_auto_label;
					case ROW_VIDEO_MODE: return video_label;
					case ROW_CORES: return cores_label;
					case ROW_GS_SKIP: return gs_skip_label;
					case ROW_RESET_PROFILE: return T("Restablecer ajustes de este juego");
					case ROW_LIBRARY: return T("Volver a la biblioteca");
					default: return T("Salir de la aplicación");
				}
			};
			const auto description_of = [&](unsigned row) -> const char* {
				if (row < ROW_COUNT && !row_labels[row].empty())
					return row_descriptions[row].c_str();
				switch (row)
				{
					case ROW_RESUME: return T("Seguir jugando desde donde quedó");
					case ROW_SAVE_STATE: return save_description;
					case ROW_LOAD_STATE: return load_description;
					case ROW_RESTART: return T("X: empieza el juego de nuevo sin cerrarlo (lo no guardado se pierde)");
					case ROW_RESOLUTION: return T("Más calidad de imagen (consume más). Se guarda para este juego");
					case ROW_ASPECT: return T("Forma de la imagen en pantalla. Se guarda para este juego");
					case ROW_FRAME_GEN: return frame_gen_description;
					case ROW_SHARPNESS: return T(sharpness_descriptions[std::min(menu_state.sharpness, 4u)]);
					case ROW_OVERLAY: return T("Mostrar u ocultar FPS, velocidad y tiempos");
					case ROW_EE_RATE:
						return ee_rate > ForjaCpuPs2::PasoDe130 ? // 628 in the app
							T("Más de 130 % es para mods y programas caseros: la PS4 trabaja mucho más y el juego puede ir más lento. Si pasa, vuelve a 100 %") :
							T("Menos % = más FPS en la PS4 (el juego puede perder cuadros). Se guarda para este juego");
					case ROW_CPU_AUTO: return cpu_auto_description;
					case ROW_VIDEO_MODE: return video_description;
					case ROW_CORES: return cores_description;
					case ROW_GS_SKIP: return gs_skip_description;
					case ROW_RESET_PROFILE:
						return menu_state.has_player ? T("X: borra tus cambios de este juego (queda copia .bak). Siguen el perfil de fábrica y los globales") :
													   T("Este juego no tiene cambios tuyos");
					case ROW_LIBRARY: return T("Cerrar el juego y volver a la biblioteca");
					default: return T("Cerrar el juego y salir de Forja SX2");
				}
			};
			// Icons in a 32 px circle; the shapes are drawn on a +-16 grid.
			const auto draw_option_icon = [&](unsigned row, float cx, float cy, bool selected) {
				const ImU32 icon_bg = selected ? IM_COL32(34, 127, 214, 255) : IM_COL32(16, 55, 86, 255);
				const ImU32 icon_line = selected ? IM_COL32(231, 247, 255, 255) : IM_COL32(155, 204, 235, 255);
				const auto ip = [&](float dx, float dy) { return point(cx + dx, cy + dy); };
				const float lw = 2.5f * scale;
				draw->AddCircleFilled(point(cx, cy), 32.0f * scale, icon_bg, 40);
				draw->AddCircle(point(cx, cy), 32.0f * scale, selected ? accent : IM_COL32(49, 111, 155, 255), 40, 1.5f * scale);
				switch (row)
				{
					case ROW_RESUME:
						draw->AddTriangleFilled(ip(-7, -11), ip(-7, 11), ip(13, 0), icon_line);
						break;
					case ROW_SAVE_STATE: // a floppy disk
						draw->AddRect(ip(-13, -13), ip(13, 13), icon_line, 2 * scale, lw, 0);
						draw->AddRectFilled(ip(-7, -13), ip(7, -5), icon_line);
						draw->AddRect(ip(-8, 3), ip(8, 13), icon_line, 0, lw, 0);
						break;
					case ROW_LOAD_STATE: // an arrow out of a tray
						draw->AddLine(ip(0, 6), ip(0, -12), icon_line, lw);
						draw->AddLine(ip(0, -12), ip(-7, -5), icon_line, lw);
						draw->AddLine(ip(0, -12), ip(7, -5), icon_line, lw);
						draw->AddLine(ip(-13, 4), ip(-13, 13), icon_line, lw);
						draw->AddLine(ip(-13, 13), ip(13, 13), icon_line, lw);
						draw->AddLine(ip(13, 13), ip(13, 4), icon_line, lw);
						break;
					case ROW_RESTART: // a circular arrow
						draw->PathArcTo(point(cx, cy), 13.0f * scale, 0.6f, 5.6f, 24);
						draw->PathStroke(icon_line, lw);
						draw->AddTriangleFilled(ip(9, -13), ip(17, -3), ip(6, -2), icon_line);
						break;
					case ROW_RESOLUTION:
						draw->AddRect(ip(-13, -13), ip(13, 13), icon_line, 3 * scale, lw, 0);
						draw->AddLine(ip(-7, 6), ip(7, 6), icon_line, lw);
						break;
					case ROW_ASPECT:
						draw->AddRect(ip(-15, -10), ip(15, 10), icon_line, 3 * scale, lw, 0);
						draw->AddLine(ip(-8, -15), ip(8, -15), icon_line, lw);
						break;
					case ROW_OVERLAY:
						draw->AddRect(ip(-15, -9), ip(15, 9), icon_line, 3 * scale, lw, 0);
						draw->AddLine(ip(-9, 0), ip(9, 0), icon_line, lw);
						break;
					case ROW_EE_RATE:
						draw->AddCircle(ip(0, 4), 14.0f * scale, icon_line, 28, lw);
						draw->AddLine(ip(0, 4), ip(8, -6), icon_line, lw);
						break;
					case ROW_SHARPNESS: // a diamond
						draw->AddLine(ip(0, -15), ip(14, 0), icon_line, lw);
						draw->AddLine(ip(14, 0), ip(0, 15), icon_line, lw);
						draw->AddLine(ip(0, 15), ip(-14, 0), icon_line, lw);
						draw->AddLine(ip(-14, 0), ip(0, -15), icon_line, lw);
						break;
					case ROW_DEINTERLACE: // two rows of lines, one over the other (compilation 104)
						draw->AddLine(ip(-15, -8), ip(15, -8), icon_line, lw);
						draw->AddLine(ip(-15, 0), ip(15, 0), icon_line, lw);
						draw->AddLine(ip(-15, 8), ip(15, 8), icon_line, lw);
						break;
					case ROW_TEXTURE_FILTER: // a square with a smoothed corner (compilation 104)
						draw->AddRect(ip(-13, -13), ip(13, 13), icon_line, 8 * scale, lw, 0);
						break;
					case ROW_SCREEN_FILTER: // an old TV (663 in the app)
						draw->AddRect(ip(-14, -7), ip(14, 13), icon_line, 4 * scale, lw, 0);
						draw->AddLine(ip(0, -7), ip(-7, -14), icon_line, lw);
						draw->AddLine(ip(0, -7), ip(7, -14), icon_line, lw);
						break;
					case ROW_VU1_FILTER: // a funnel
						draw->AddLine(ip(-15, -12), ip(15, -12), icon_line, lw);
						draw->AddLine(ip(-15, -12), ip(-3, 2), icon_line, lw);
						draw->AddLine(ip(15, -12), ip(3, 2), icon_line, lw);
						draw->AddLine(ip(-3, 2), ip(-3, 14), icon_line, lw);
						draw->AddLine(ip(3, 2), ip(3, 14), icon_line, lw);
						break;
					case ROW_CHEAT_GROUP:
					case ROW_CHEAT_FETCH:
					case ROW_CHEAT_WRITE:
					case ROW_CHEATS: // a lightning bolt (compilation 58)
						draw->AddLine(ip(4, -15), ip(-8, 2), icon_line, lw);
						draw->AddLine(ip(-8, 2), ip(4, 2), icon_line, lw);
						draw->AddLine(ip(4, 2), ip(-4, 15), icon_line, lw);
						break;
					case ROW_DRAW_THREAD: // two lanes, one handing over to the other (compilation 116)
						draw->AddLine(ip(-15, -8), ip(15, -8), icon_line, lw);
						draw->AddLine(ip(-15, 8), ip(15, 8), icon_line, lw);
						draw->AddLine(ip(-4, -8), ip(4, 8), icon_line, lw);
						break;
					case ROW_SW_JIT: // a pencil with a spark: the drawing turned to code (compilation 117)
						draw->AddLine(ip(-13, 13), ip(9, -9), icon_line, lw);
						draw->AddLine(ip(9, -9), ip(13, -5), icon_line, lw);
						draw->AddLine(ip(-13, 13), ip(-9, 9), icon_line, lw);
						draw->AddLine(ip(4, -15), ip(4, -9), icon_line, lw);
						draw->AddLine(ip(1, -12), ip(7, -12), icon_line, lw);
						break;
					case ROW_FPU_EXACT: // a decimal point between two digits' strokes (compilation 120)
						draw->AddLine(ip(-14, -10), ip(-14, 10), icon_line, lw);
						draw->AddLine(ip(4, -10), ip(14, -10), icon_line, lw);
						draw->AddLine(ip(14, -10), ip(14, 10), icon_line, lw);
						draw->AddLine(ip(4, 10), ip(14, 10), icon_line, lw);
						draw->AddLine(ip(4, -10), ip(4, 10), icon_line, lw);
						draw->AddLine(ip(-5, 8), ip(-5, 11), icon_line, lw);
						break;
					case ROW_IOP_FAST: // an arrow into a box (compilation 120)
						draw->AddLine(ip(-4, -12), ip(14, -12), icon_line, lw);
						draw->AddLine(ip(14, -12), ip(14, 12), icon_line, lw);
						draw->AddLine(ip(14, 12), ip(-4, 12), icon_line, lw);
						draw->AddLine(ip(-16, 0), ip(6, 0), icon_line, lw);
						draw->AddLine(ip(6, 0), ip(0, -6), icon_line, lw);
						draw->AddLine(ip(6, 0), ip(0, 6), icon_line, lw);
						break;
					case ROW_IOP_SLEEP: // a crescent moon over a line (compilation 122)
						draw->AddLine(ip(-4, -14), ip(-12, -4), icon_line, lw);
						draw->AddLine(ip(-12, -4), ip(-4, 6), icon_line, lw);
						draw->AddLine(ip(-4, 6), ip(8, 4), icon_line, lw);
						draw->AddLine(ip(-4, -14), ip(2, -6), icon_line, lw);
						draw->AddLine(ip(2, -6), ip(8, 4), icon_line, lw);
						draw->AddLine(ip(-16, 13), ip(16, 13), icon_line, lw);
						break;
					case ROW_SKIP_REPEATS: // two frames, the second crossed out (compilation 128)
						draw->AddLine(ip(-18, -8), ip(-4, -8), icon_line, lw);
						draw->AddLine(ip(-4, -8), ip(-4, 8), icon_line, lw);
						draw->AddLine(ip(-4, 8), ip(-18, 8), icon_line, lw);
						draw->AddLine(ip(-18, 8), ip(-18, -8), icon_line, lw);
						draw->AddLine(ip(2, -8), ip(16, -8), icon_line, lw);
						draw->AddLine(ip(16, -8), ip(16, 8), icon_line, lw);
						draw->AddLine(ip(16, 8), ip(2, 8), icon_line, lw);
						draw->AddLine(ip(2, 8), ip(2, -8), icon_line, lw);
						draw->AddLine(ip(2, 8), ip(16, -8), icon_line, lw);
						break;
					case ROW_DISC_NO_WAIT: // a disc with an arrow going on (compilation 130)
						draw->AddCircle(ip(-4, 0), 11.0f * scale, icon_line, 0, lw);
						draw->AddCircle(ip(-4, 0), 3.0f * scale, icon_line, 0, lw);
						draw->AddLine(ip(9, -6), ip(17, 0), icon_line, lw);
						draw->AddLine(ip(17, 0), ip(9, 6), icon_line, lw);
						break;
					case ROW_CODE_AHEAD: // compilation 132: the three new rows take the chip
					case ROW_VU_JUMPS:
					case ROW_FRAME_PUSH:
					case ROW_FG_MARGIN: // compilation 136
					case ROW_LIGHT_GFX: // 224 in the app
					case ROW_GS_REPEAT: // 322 in the app (test version)
					case ROW_CPU_SEAMLESS: // a chip with a smooth wave (compilation 128)
						draw->AddLine(ip(-10, -10), ip(10, -10), icon_line, lw);
						draw->AddLine(ip(10, -10), ip(10, 10), icon_line, lw);
						draw->AddLine(ip(10, 10), ip(-10, 10), icon_line, lw);
						draw->AddLine(ip(-10, 10), ip(-10, -10), icon_line, lw);
						draw->AddLine(ip(-7, 2), ip(-3, -3), icon_line, lw);
						draw->AddLine(ip(-3, -3), ip(2, 3), icon_line, lw);
						draw->AddLine(ip(2, 3), ip(7, -2), icon_line, lw);
						break;
					case ROW_EFFECTS_AHEAD: // a square ready and two arrows ahead (compilation 127)
						draw->AddLine(ip(-16, -8), ip(0, -8), icon_line, lw);
						draw->AddLine(ip(0, -8), ip(0, 8), icon_line, lw);
						draw->AddLine(ip(0, 8), ip(-16, 8), icon_line, lw);
						draw->AddLine(ip(-16, 8), ip(-16, -8), icon_line, lw);
						draw->AddLine(ip(4, -7), ip(10, 0), icon_line, lw);
						draw->AddLine(ip(10, 0), ip(4, 7), icon_line, lw);
						draw->AddLine(ip(11, -7), ip(17, 0), icon_line, lw);
						draw->AddLine(ip(17, 0), ip(11, 7), icon_line, lw);
						break;
					case ROW_VU1_FAST: // a chip with two speed lines (compilation 126)
						draw->AddLine(ip(-10, -10), ip(10, -10), icon_line, lw);
						draw->AddLine(ip(10, -10), ip(10, 10), icon_line, lw);
						draw->AddLine(ip(10, 10), ip(-10, 10), icon_line, lw);
						draw->AddLine(ip(-10, 10), ip(-10, -10), icon_line, lw);
						draw->AddLine(ip(-18, -4), ip(-12, -4), icon_line, lw);
						draw->AddLine(ip(-18, 4), ip(-12, 4), icon_line, lw);
						draw->AddLine(ip(-4, -4), ip(4, 0), icon_line, lw);
						draw->AddLine(ip(4, 0), ip(-4, 4), icon_line, lw);
						break;
					case ROW_FAST_CODE_CHECK: // a page with a check mark and a speed line (compilation 124)
						draw->AddLine(ip(-12, -14), ip(6, -14), icon_line, lw);
						draw->AddLine(ip(6, -14), ip(12, -8), icon_line, lw);
						draw->AddLine(ip(12, -8), ip(12, 14), icon_line, lw);
						draw->AddLine(ip(12, 14), ip(-12, 14), icon_line, lw);
						draw->AddLine(ip(-12, 14), ip(-12, -14), icon_line, lw);
						draw->AddLine(ip(-7, 1), ip(-2, 6), icon_line, lw);
						draw->AddLine(ip(-2, 6), ip(7, -5), icon_line, lw);
						break;
					case ROW_CPU_AUTO_UP: // a chip with an arrow up (compilation 122)
						draw->AddLine(ip(-12, -4), ip(-12, 14), icon_line, lw);
						draw->AddLine(ip(-12, 14), ip(6, 14), icon_line, lw);
						draw->AddLine(ip(6, 14), ip(6, -4), icon_line, lw);
						draw->AddLine(ip(6, -4), ip(-12, -4), icon_line, lw);
						draw->AddLine(ip(12, 6), ip(12, -14), icon_line, lw);
						draw->AddLine(ip(12, -14), ip(7, -9), icon_line, lw);
						draw->AddLine(ip(12, -14), ip(17, -9), icon_line, lw);
						break;
					case ROW_GS_FILTER: // a picture crossed out (compilation 51)
						draw->AddRect(ip(-15, -11), ip(15, 11), icon_line, 3 * scale, lw, 0);
						draw->AddLine(ip(-11, 8), ip(11, -8), icon_line, lw);
						break;
					case ROW_TEXTURES: // a picture
						draw->AddRect(ip(-15, -12), ip(15, 12), icon_line, 3 * scale, lw, 0);
						draw->AddLine(ip(-11, 8), ip(-3, -2), icon_line, lw);
						draw->AddLine(ip(-3, -2), ip(4, 6), icon_line, lw);
						draw->AddLine(ip(4, 6), ip(11, 0), icon_line, lw);
						break;
					case ROW_RECOMMENDED: // a cloud's arrow down
						draw->AddLine(ip(0, -14), ip(0, 10), icon_line, lw);
						draw->AddLine(ip(-8, 2), ip(0, 10), icon_line, lw);
						draw->AddLine(ip(8, 2), ip(0, 10), icon_line, lw);
						draw->AddLine(ip(-14, 15), ip(14, 15), icon_line, lw);
						break;
					case ROW_CHANGE_DISC: // a disc
						draw->AddCircle(ip(0, 0), 14.0f * scale, icon_line, 28, lw);
						draw->AddCircle(ip(0, 0), 4.0f * scale, icon_line, 12, lw);
						break;
					case ROW_PLAYERS: // two people (563 in the app)
						draw->AddCircle(ip(-6, -6), 5.0f * scale, icon_line, 16, lw);
						draw->AddBezierQuadratic(ip(-15, 12), ip(-6, -4), ip(3, 12), icon_line, lw);
						draw->AddCircle(ip(7, -4), 4.0f * scale, icon_line, 16, lw);
						draw->AddBezierQuadratic(ip(5, 5), ip(11, 0), ip(15, 12), icon_line, lw);
						break;
					case ROW_BUTTONS: // a controller (579 in the app)
						draw->AddRect(ip(-15, -8), ip(15, 9), icon_line, 7.0f * scale, lw, 0);
						draw->AddLine(ip(-11, 0), ip(-4, 0), icon_line, lw);
						draw->AddLine(ip(-7.5f, -3.5f), ip(-7.5f, 3.5f), icon_line, lw);
						draw->AddCircleFilled(ip(6, 2), 2.0f * scale, icon_line, 10);
						draw->AddCircleFilled(ip(10, -2), 2.0f * scale, icon_line, 10);
						break;
					case ROW_BIG_MEMORY: // a chip (626 in the app)
						draw->AddRect(ip(-9, -9), ip(9, 9), icon_line, 2.0f * scale, lw);
						for (int leg = -1; leg <= 1; leg++)
						{
							draw->AddLine(ip(-15.0f, leg * 6.0f), ip(-9.0f, leg * 6.0f), icon_line, lw);
							draw->AddLine(ip(9.0f, leg * 6.0f), ip(15.0f, leg * 6.0f), icon_line, lw);
						}
						break;
					case ROW_STICK_DPAD: // a d-pad and a stick (627 in the app)
						draw->AddLine(ip(-14, 0), ip(-2, 0), icon_line, 2 * lw);
						draw->AddLine(ip(-8, -6), ip(-8, 6), icon_line, 2 * lw);
						draw->AddCircle(ip(9, 0), 6.0f * scale, icon_line, 20, lw);
						draw->AddCircleFilled(ip(9, 0), 2.0f * scale, icon_line, 10);
						break;
					case ROW_VIBRATION: // something that shakes (695 in the app)
						draw->AddRect(ip(-5, -9), ip(5, 9), icon_line, 2.0f * scale, lw);
						for (int side = -1; side <= 1; side += 2)
						{
							draw->AddLine(ip(side * 9.0f, -6.0f), ip(side * 9.0f, 6.0f), icon_line, lw);
							draw->AddLine(ip(side * 13.0f, -3.0f), ip(side * 13.0f, 3.0f), icon_line, lw);
						}
						break;
					case ROW_TIMER: // a stopwatch (723 in the app), and its buttons and its best run
					case ROW_TIMER_BUTTONS:
					case ROW_TIMER_PLACE:
					case ROW_TIMER_BEST:
						draw->AddCircle(ip(0, 2), 10.0f * scale, icon_line, 24, lw);
						draw->AddLine(ip(-3, -12), ip(3, -12), icon_line, lw);
						draw->AddLine(ip(0, 2), row == ROW_TIMER_BUTTONS ? ip(5, 2) : ip(0, -4), icon_line, lw);
						if (row == ROW_TIMER_BEST)
							draw->AddCircleFilled(ip(0, 2), 4.0f * scale, icon_line, 12);
						break;
					case ROW_BRIGHTNESS: // a sun (579 in the app)
						draw->AddCircle(ip(0, 0), 6.0f * scale, icon_line, 20, lw);
						for (int ray = 0; ray < 8; ray++)
						{
							constexpr float way[8][2] = {{1, 0}, {0.7f, 0.7f}, {0, 1}, {-0.7f, 0.7f}, {-1, 0}, {-0.7f, -0.7f}, {0, -1}, {0.7f, -0.7f}};
							draw->AddLine(ip(way[ray][0] * 10, way[ray][1] * 10), ip(way[ray][0] * 15, way[ray][1] * 15), icon_line, lw);
						}
						break;
					case ROW_ACHIEVEMENTS: // a cup (570 in the app)
						draw->AddLine(ip(-8, -13), ip(8, -13), icon_line, lw);
						draw->AddBezierQuadratic(ip(-8, -13), ip(-8, 4), ip(0, 5), icon_line, lw);
						draw->AddBezierQuadratic(ip(8, -13), ip(8, 4), ip(0, 5), icon_line, lw);
						draw->AddBezierQuadratic(ip(-8, -10), ip(-17, -8), ip(-6, 0), icon_line, lw);
						draw->AddBezierQuadratic(ip(8, -10), ip(17, -8), ip(6, 0), icon_line, lw);
						draw->AddLine(ip(0, 5), ip(0, 13), icon_line, lw);
						draw->AddLine(ip(-7, 13), ip(7, 13), icon_line, lw);
						break;
					case ROW_PATCH: // a bandage
						draw->AddRect(ip(-15, -7), ip(15, 7), icon_line, 7 * scale, lw, 0);
						draw->AddLine(ip(-4, -7), ip(-4, 7), icon_line, lw);
						draw->AddLine(ip(4, -7), ip(4, 7), icon_line, lw);
						break;
					case ROW_CPU_AUTO: // the gauge with an arrow going down and up
						draw->AddCircle(ip(0, 4), 14.0f * scale, icon_line, 28, lw);
						draw->AddLine(ip(0, 4), ip(-8, -6), icon_line, lw);
						draw->AddTriangleFilled(ip(10, -14), ip(16, -6), ip(4, -6), icon_line);
						break;
					case ROW_CYCLE_SKIP: // a gauge with its needle jumping forward (compilation 100)
						draw->AddCircle(ip(0, 4), 14.0f * scale, icon_line, 28, lw);
						draw->AddLine(ip(0, 4), ip(9, -5), icon_line, lw);
						break;
					case ROW_SPEED_LIMIT: // a gauge with its needle at the top (compilation 100)
						draw->AddCircle(ip(0, 4), 14.0f * scale, icon_line, 28, lw);
						draw->AddLine(ip(0, 4), ip(0, -8), icon_line, lw);
						break;
					case ROW_VIDEO_MODE:
						draw->AddRect(ip(-15, -11), ip(15, 11), icon_line, 3 * scale, lw, 0);
						draw->AddTriangleFilled(ip(-5, -6), ip(-5, 6), ip(7, 0), icon_line);
						break;
					case ROW_FRAME_GEN:
					case ROW_FREE_FRAME: // 404 in the app
					case ROW_FG_PASS: // 229 in the app
						draw->AddRect(ip(-15, -12), ip(5, 6), icon_line, 2 * scale, lw, 0);
						draw->AddRect(ip(-5, -6), ip(15, 12), icon_line, 2 * scale, lw, 0);
						break;
					case ROW_SAFE_MODE: // a shield with a check mark (compilation 131)
						draw->AddLine(ip(-12, -12), ip(12, -12), icon_line, lw);
						draw->AddLine(ip(12, -12), ip(12, 2), icon_line, lw);
						draw->AddLine(ip(12, 2), ip(0, 14), icon_line, lw);
						draw->AddLine(ip(0, 14), ip(-12, 2), icon_line, lw);
						draw->AddLine(ip(-12, 2), ip(-12, -12), icon_line, lw);
						draw->AddLine(ip(-5, -1), ip(-1, 4), icon_line, lw);
						draw->AddLine(ip(-1, 4), ip(6, -5), icon_line, lw);
						break;
					case ROW_GS_SKIP: // two frames, the second one crossed out
						draw->AddRect(ip(-16, -9), ip(-2, 9), icon_line, 2 * scale, lw, 0);
						draw->AddRect(ip(2, -9), ip(16, 9), icon_line, 2 * scale, lw, 0);
						draw->AddLine(ip(2, 9), ip(16, -9), icon_line, lw);
						break;
					case ROW_CORES:
						for (int i = 0; i < 4; i++)
						{
							const float x = (i & 1) ? 2.0f : -14.0f, y = (i & 2) ? 2.0f : -14.0f;
							draw->AddRect(ip(x, y), ip(x + 12, y + 12), icon_line, 2 * scale, lw, 0);
						}
						break;
					case ROW_REPORT: // an envelope (compilation 77)
						draw->AddRect(ip(-15, -10), ip(15, 10), icon_line, 2 * scale, lw, 0);
						draw->AddLine(ip(-15, -10), ip(0, 2), icon_line, lw);
						draw->AddLine(ip(15, -10), ip(0, 2), icon_line, lw);
						break;
					case ROW_VOICE_MIC: // a microphone (682 in the app)
						draw->AddRect(ip(-5, -14), ip(5, 4), icon_line, 5 * scale, lw, 0);
						draw->AddBezierQuadratic(ip(-10, -2), ip(0, 20), ip(10, -2), icon_line, lw);
						draw->AddLine(ip(0, 9), ip(0, 15), icon_line, lw);
						break;
					case ROW_VOICE_VOLUME: // a loudspeaker
					case ROW_VOICE_P1:
					case ROW_VOICE_P2:
					case ROW_VOICE_P3:
					case ROW_VOICE_P4:
						draw->AddRect(ip(-14, -5), ip(-7, 5), icon_line, 0, lw, 0);
						draw->AddLine(ip(-7, -5), ip(1, -12), icon_line, lw);
						draw->AddLine(ip(1, -12), ip(1, 12), icon_line, lw);
						draw->AddLine(ip(1, 12), ip(-7, 5), icon_line, lw);
						draw->AddBezierQuadratic(ip(6, -8), ip(14, 0), ip(6, 8), icon_line, lw);
						break;
					case ROW_OPEN_ROOMS: // 646 in the app
					case ROW_NET_MODE: // a globe (compilation 144)
					case ROW_NET_DNS:
					case ROW_NET_HOST:
					case ROW_NET_KEY:
					case ROW_NET_UPNP:
						draw->AddCircle(ip(0, 0), 13.0f * scale, icon_line, 24, lw);
						draw->AddLine(ip(-13, 0), ip(13, 0), icon_line, lw);
						draw->AddLine(ip(0, -13), ip(0, 13), icon_line, lw);
						draw->AddBezierQuadratic(ip(0, -13), ip(-9, 0), ip(0, 13), icon_line, lw);
						draw->AddBezierQuadratic(ip(0, -13), ip(9, 0), ip(0, 13), icon_line, lw);
						break;
					case ROW_CROWD: // three heads, a crowd (compilation 82)
						for (int i = -1; i <= 1; i++)
						{
							draw->AddCircle(ip(i * 10.0f, -4), 4.5f * scale, icon_line, 12, lw);
							draw->AddLine(ip(i * 10.0f - 5, 11), ip(i * 10.0f + 5, 11), icon_line, lw);
						}
						break;
					case ROW_REPORT_COMMENT: // a speech bubble (compilation 86)
					draw->AddRect(ip(-15, -12), ip(15, 7), icon_line, 4 * scale, lw, 0);
					draw->AddTriangleFilled(ip(-8, 7), ip(2, 7), ip(-9, 15), icon_line);
					draw->AddLine(ip(-9, -4), ip(9, -4), icon_line, lw);
					draw->AddLine(ip(-9, 1), ip(4, 1), icon_line, lw);
					break;
				case ROW_REPORT_WHERE: // a target: where it shows (compilation 88)
						draw->AddCircle(ip(0, 0), 13.0f * scale, icon_line, 20, lw);
						draw->AddCircle(ip(0, 0), 6.0f * scale, icon_line, 14, lw);
						draw->AddCircleFilled(ip(0, 0), 2.2f * scale, icon_line, 8);
						break;
				case ROW_REPORT_ISSUE: // a warning sign (compilation 80)
						draw->AddTriangle(ip(0, -15), ip(16, 13), ip(-16, 13), icon_line, lw);
						draw->AddLine(ip(0, -5), ip(0, 4), icon_line, lw);
						draw->AddCircleFilled(ip(0, 9), 1.8f * scale, icon_line, 8);
						break;
					case ROW_RESET_PROFILE: // sliders back at their start
						draw->AddLine(ip(-13, -7), ip(13, -7), icon_line, lw);
						draw->AddLine(ip(-13, 7), ip(13, 7), icon_line, lw);
						draw->AddCircleFilled(ip(-7, -7), 4.5f * scale, icon_line, 12);
						draw->AddCircleFilled(ip(-7, 7), 4.5f * scale, icon_line, 12);
						break;
					case ROW_LIBRARY:
						draw->AddLine(ip(-12, 0), ip(10, 0), icon_line, lw);
						draw->AddLine(ip(-12, 0), ip(-2, -9), icon_line, lw);
						draw->AddLine(ip(-12, 0), ip(-2, 9), icon_line, lw);
						break;
					default:
						draw->AddLine(ip(-10, -12), ip(10, 12), icon_line, lw);
						draw->AddLine(ip(10, -12), ip(-10, 12), icon_line, lw);
						break;
				}
			};
			// Forja SX2 (compilation 35): the rows in tabs (Joseph, 2026-10-16: one list of fifteen rows was hard to follow). Compilation 124:
			// one list again, as DolphinPS4's menu, but each option on one line, its explanation in a box under the list, and the old tabs as
			// the list's sections, so the ~55 rows read in groups.
			static constexpr const char* tab_names[TAB_COUNT] = {N_("Partida"), N_("Imagen"), N_("Rendimiento"), N_("Extras"),
				N_("En línea"), N_("No tocar"), N_("Reportes"), N_("Sistema")};
			const auto action_of = [&](unsigned row) -> const char* {
				if (row == ROW_RESOLUTION || row == ROW_EE_RATE)
					return T("AJUSTAR");
				if (row == ROW_ASPECT || row == ROW_VIDEO_MODE || row == ROW_CORES || row == ROW_CPU_AUTO || row == ROW_FRAME_GEN || row == ROW_FG_PASS ||
				    row == ROW_SHARPNESS || row == ROW_DEINTERLACE || row == ROW_TEXTURE_FILTER || row == ROW_GS_SKIP || row == ROW_CROWD || row == ROW_CYCLE_SKIP ||
				    row == ROW_SPEED_LIMIT || row == ROW_FREE_FRAME || row == ROW_SAFE_MODE || row == ROW_CHEAT_GROUP)
					return T("ELEGIR");
				if (row == ROW_REPORT_ISSUE || row == ROW_REPORT_WHERE) // compilation 82: X sends the report from here too; 98: and the last
					return T("ELEGIR  ·  X");
				if (row == ROW_REPORT_COMMENT) // compilation 86: X writes, Cuadrado clears; 87: Left/Right, a phrase
					return T("ELEGIR  ·  X  ·  CUADRADO");
				if (row == ROW_VU1_FILTER || row == ROW_GS_FILTER)
					return T("ELEGIR  ·  X  ·  CUADRADO"); // compilation 52: Cuadrado brings everything back
				if (row == ROW_PATCH || row == ROW_CHEATS || row == ROW_CHANGE_DISC || row == ROW_REPORT)
					return T("ELEGIR  ·  X");
				if (row == ROW_TEXTURES || row == ROW_DRAW_THREAD || row == ROW_SW_JIT || row == ROW_FPU_EXACT || row == ROW_IOP_FAST ||
				    row == ROW_IOP_SLEEP || row == ROW_CPU_AUTO_UP || row == ROW_FAST_CODE_CHECK || row == ROW_VU1_FAST || row == ROW_EFFECTS_AHEAD || row == ROW_SKIP_REPEATS || row == ROW_CPU_SEAMLESS || row == ROW_DISC_NO_WAIT || row == ROW_CODE_AHEAD || row == ROW_VU_JUMPS || row == ROW_FRAME_PUSH || row == ROW_FG_MARGIN || row == ROW_LIGHT_GFX || row == ROW_GS_REPEAT) // 122; 124; 126; 127; 128; 130; 132; 136; 224; 322
					return T("ELEGIR");
				if (row == ROW_NET_MODE || row == ROW_NET_UPNP || row == ROW_PLAYERS || row == ROW_STICK_DPAD || row == ROW_VIBRATION || row == ROW_BIG_MEMORY || row == ROW_SCREEN_FILTER) // compilation 144; 563; 627; 695; 626; 663
					return T("ELEGIR");
				if (row == ROW_VOICE_MIC || row == ROW_VOICE_VOLUME || row == ROW_TIMER || row == ROW_TIMER_BUTTONS || row == ROW_TIMER_PLACE) // 682 and 723 in the app
					return T("ELEGIR");
				if (row == ROW_TIMER_BEST)
					return "X";
				if (row >= ROW_VOICE_P1 && row <= ROW_VOICE_P4)
					return "X";
				if (row == ROW_NET_DNS || row == ROW_NET_HOST || row == ROW_NET_KEY)
					return T("ESCRIBIR  ·  X  ·  CUADRADO");
				if (row == ROW_ACHIEVEMENTS) // 570
					return T("ELEGIR  ·  X");
				if (row == ROW_BUTTONS || row == ROW_ROOM || row == ROW_LEAVE_ROOM || row == ROW_GO_ON_WITHOUT || row == ROW_COME_BACK || row == ROW_OPEN_ROOMS) // 579; 655, 656; 646
					return "X";
				if (row == ROW_BRIGHTNESS)
					return T("AJUSTAR");
				if (row == ROW_RECOMMENDED || row == ROW_CHEAT_FETCH || row == ROW_CHEAT_WRITE) // 557
					return "X";
				if (row == ROW_OVERLAY)
					return T("CAMBIAR");
				if (row == ROW_SAVE_STATE || (row == ROW_LOAD_STATE && menu_state.slot_used))
					return T("X  ·  RANURA");
				if (row == ROW_RESTART || (row == ROW_RESET_PROFILE && menu_state.has_player))
					return "X";
				return nullptr;
			};
			// The list: where each section's header and each row go, in 1080p units from the list's top.
			constexpr float LIST_TOP = 140.0f, LIST_BOTTOM = 818.0f, HEADER_H = 48.0f, ROW_H = 54.0f, ROW_PITCH = 58.0f;
			const unsigned total_rows = TAB_FIRST_ROW[TAB_COUNT];
			// Compilation 131: a hidden row takes no place (PS4GameMenu::RowHidden).
			const auto row_offset = [&](unsigned row) {
				return static_cast<float>(VisibleTabs(TabOfRow(row))) * HEADER_H + static_cast<float>(VisibleIndex(row)) * ROW_PITCH;
			};
			const float content_h = static_cast<float>(VisibleTabs(TAB_COUNT - 1)) * HEADER_H + static_cast<float>(VisibleIndex(total_rows)) * ROW_PITCH;
			const float view_h = LIST_BOTTOM - LIST_TOP;
			// The list scrolls only when the cursor would leave it, keeping one row of room (and the section's header for its first row).
			static float s_list_scroll = 0.0f;
			{
				const unsigned sel = std::min(selected_row, total_rows - 1);
				const bool first_of_tab = sel == FirstShownRow(TabOfRow(sel));
				const float top = row_offset(sel) - (first_of_tab ? HEADER_H : ROW_PITCH);
				const float bottom = row_offset(sel) + ROW_H + ROW_PITCH;
				if (top < s_list_scroll)
					s_list_scroll = top;
				if (bottom > s_list_scroll + view_h)
					s_list_scroll = bottom - view_h;
				s_list_scroll = std::clamp(s_list_scroll, 0.0f, std::max(0.0f, content_h - view_h));
			}
			draw->PushClipRect(point(0, LIST_TOP), point(PANEL_W, LIST_BOTTOM), true);
			for (unsigned tab = 0; tab < TAB_COUNT; tab++)
			{
				if (TabHidden(tab)) // 405 in the app: "No tocar"
					continue;
				const float hy = LIST_TOP + row_offset(TAB_FIRST_ROW[tab]) - HEADER_H - s_list_scroll;
				if (hy + HEADER_H >= LIST_TOP && hy <= LIST_BOTTOM)
				{
					const char* name = T(tab_names[tab]);
					const float name_w = std::min(TextWidth(font, 19.0f * scale, name) / scale, 600.0f);
					DrawText(draw, font, 19.0f * scale, point(40, hy + 16), tab == TabOfRow(selected_row) ? accent : muted, name, 600.0f * scale);
					draw->AddLine(point(52 + name_w, hy + 28), point(PANEL_W - 30, hy + 28), IM_COL32(38, 103, 157, 120), 1.0f * scale);
				}
				for (unsigned row = TAB_FIRST_ROW[tab]; row < TAB_FIRST_ROW[tab + 1]; row++)
				{
					if (RowHidden(row))
						continue;
					const float y = LIST_TOP + row_offset(row) - s_list_scroll;
					if (y + ROW_H < LIST_TOP || y > LIST_BOTTOM)
						continue;
					const bool selected = selected_row == row;
					if (selected)
					{
						draw->AddRectFilled(point(24, y), point(PANEL_W - 24, y + ROW_H), IM_COL32(20, 77, 125, 235), 10.0f * scale);
						draw->AddRect(point(24, y), point(PANEL_W - 24, y + ROW_H), accent, 10.0f * scale, 2.0f * scale, 0);
					}
					float text_right = PANEL_W - 44.0f;
					const char* action = selected ? action_of(row) : nullptr;
					if (action)
					{
						const float action_w = std::min(TextWidth(font, 18.0f * scale, action) / scale, 260.0f);
						DrawText(draw, font, 18.0f * scale, point(PANEL_W - 44.0f - action_w, y + 18), white, action, 260.0f * scale);
						text_right = PANEL_W - 44.0f - action_w - 20.0f;
					}
					DrawText(draw, font, 25.0f * scale, point(44, y + 13), selected ? white : IM_COL32(205, 222, 238, 255), label_of(row),
						(text_right - 44.0f) * scale);
				}
			}
			draw->PopClipRect();
			if (content_h > view_h)
			{
				const float thumb_h = view_h * view_h / content_h;
				const float thumb_y = LIST_TOP + (view_h - thumb_h) * s_list_scroll / (content_h - view_h);
				draw->AddRectFilled(point(PANEL_W - 14, LIST_TOP), point(PANEL_W - 9, LIST_BOTTOM), IM_COL32(30, 66, 94, 180), 3.0f * scale);
				draw->AddRectFilled(point(PANEL_W - 14, thumb_y), point(PANEL_W - 9, thumb_y + thumb_h), accent, 3.0f * scale);
			}
			// The chosen option: its icon and its explanation, in up to four lines (the last one cut with "…" if it doesn't fit).
			constexpr float BOX_TOP = 830.0f;
			draw->AddRectFilled(point(24, BOX_TOP), point(PANEL_W - 24, BOX_TOP + 150), IM_COL32(4, 19, 34, 215), 12.0f * scale);
			draw_option_icon(selected_row, 76, BOX_TOP + 75, true);
			{
				std::string help = description_of(selected_row);
				// Compilation 53: the labs say what they are.
				if (TabOfRow(selected_row) == TAB_LAB)
					help = std::string(T("Experimentos para medir y mejorar los juegos (en prueba). Si no sabes qué hace algo, déjalo como está.")) + " " + help;
				const float max_w = PANEL_W - 48.0f - 136.0f;
				const float pixels = 18.0f * scale;
				std::vector<std::string> lines(1);
				size_t start = 0;
				while (start < help.size())
				{
					size_t end = help.find(' ', start);
					if (end == std::string::npos)
						end = help.size();
					const std::string word = help.substr(start, end - start);
					const std::string tried = lines.back().empty() ? word : lines.back() + " " + word;
					if (!lines.back().empty() && TextWidth(font, pixels, tried.c_str()) / scale > max_w)
						lines.push_back(word);
					else
						lines.back() = tried;
					start = end + 1;
				}
				for (size_t i = 0; i < lines.size() && i < 4; i++)
				{
					std::string line = lines[i];
					if (i == 3 && lines.size() > 4)
						for (size_t j = 4; j < lines.size(); j++)
							line += " " + lines[j];
					DrawText(draw, font, pixels, point(136, BOX_TOP + 18 + static_cast<float>(i) * 30.0f), muted, line.c_str(), max_w * scale);
				}
			}
			char hint[512];
			std::snprintf(hint, sizeof(hint),
				TF("Resolución: 1x-%ux (3x o más es experimental).   Lo que cambias en Imagen y Rendimiento se guarda solo para este juego."),
				max_upscale);
			DrawText(draw, font, 16.0f * scale, point(40, 992), muted,
				T("L1 / R1: otra sección     Arriba/Abajo: elegir     Izq./Der.: cambiar valor o ranura"), 790.0f * scale);
			DrawText(draw, font, 14.0f * scale, point(40, 1016), muted, hint, 790.0f * scale);
			image("controle_x", 480, 1040, 26, 26);
			DrawText(draw, font, 19.0f * scale, point(514, 1042), white, T("Aceptar"), 140.0f * scale);
			image("controle_bola", 664, 1040, 26, 26);
			DrawText(draw, font, 19.0f * scale, point(698, 1042), muted, T("Volver"), 130.0f * scale);
			DrawAchievementList(draw, font, scale); // 570 in the app
			DrawButtonList(draw, font, scale); // 579 in the app
			DrawRoomHere(draw, font, size, scale); // 656 in the app
			return true;
		}
		if (!s_visible || s_items.empty())
			return false;
		// (AI-assisted) The launcher is drawn by the same Vulkan/ImGui device as
		// the emulator. Keep this path free of file I/O so a library refresh never
		// stalls the GS thread. Cover files will plug into the art slot later.
		ImDrawList* draw = ImGui::GetBackgroundDrawList();
		ImFont* font = MenuFont();
		const ImVec2 size = ImGui::GetIO().DisplaySize;
		const float scale = std::min(size.x / 1920.0f, size.y / 1080.0f);
		const ImVec2 origin((size.x - 1920 * scale) * 0.5f, (size.y - 1080 * scale) * 0.5f);
		const auto point = [&](float x, float y) { return ImVec2(origin.x + x * scale, origin.y + y * scale); };
		const auto fill = [&](float x, float y, float w, float h, ImU32 color, float radius = 12.0f) {
			draw->AddRectFilled(point(x, y), point(x + w, y + h), color, radius * scale);
		};
		// 2026-10-19: a width (in 1080p units) fits a longer translation in its place (DrawText).
		const auto text = [&](float x, float baseline, float pixels, ImU32 color, const char* value, float max_width = 0.0f) {
			DrawText(draw, font, pixels * scale, point(x, baseline - pixels * 0.82f), color, value, max_width * scale);
		};
		const auto text_width = [&](float pixels, const char* value) { return TextWidth(font, pixels * scale, value) / scale; };
		const auto centered_text = [&](float center_x, float baseline, float pixels, ImU32 color, const char* value, float max_width = 0.0f) {
			const float width = max_width > 0.0f ? std::min(text_width(pixels, value), max_width) : text_width(pixels, value);
			text(center_x - width * 0.5f, baseline, pixels, color, value, max_width);
		};
		const auto image = [&](const char* name, float x, float y, float w, float h) {
			if (ImTextureData* texture = GetCoverTexture(FindUiAsset(name)))
				draw->AddImage(texture->GetTexRef(), point(x, y), point(x + w, y + h));
		};
		const ImU32 white = IM_COL32(239, 246, 253, 255);
		const ImU32 muted = IM_COL32(145, 171, 193, 255);
		const ImU32 accent = IM_COL32(45, 153, 255, 255);
		// Compilation 143: the library (ForjaLibraryStyle.h). Compilation 145 (Joseph, 2026-11-18: "el anterior que tenemos ya
		// desaparecerlo ... buscamos nuestra propia identidad"): the old design, taken from another program's, is gone; the two left are
		// "Original de Forja" and "Carrusel" (Ajustes > Estilos).
		DrawLibrary(draw, font, size, scale, origin);
		if (s_exit_dialog_visible)
		{
			draw->AddRectFilled(ImVec2(0, 0), size, IM_COL32(0, 0, 0, 165));
			fill(398, 282, 1124, 516, IM_COL32(0, 0, 0, 120), 20);
			fill(438, 322, 1044, 436, IM_COL32(4, 17, 31, 252), 12);
			draw->AddRect(point(438, 322), point(1482, 758), IM_COL32(35, 105, 161, 225), 12 * scale,
				1.5f * scale, 0);
			image("menu_logo", 790, 338, 340, 113);
			centered_text(960, 480, 32, white, T("¿Cerrar Forja SX2?"), 980);
			centered_text(960, 520, 18, muted, T("¿Seguro que quieres salir de la aplicación?"), 980);
			const auto dialog_button = [&](float x, const char* label, bool active) {
				fill(x, 580, 260, 72, active ? IM_COL32(18, 88, 153, 255) : IM_COL32(11, 34, 54, 255), 10);
				draw->AddRect(point(x, 580), point(x + 260, 652),
					active ? IM_COL32(48, 170, 255, 255) : IM_COL32(37, 80, 113, 190), 10 * scale,
					active ? 2.0f * scale : 1.0f * scale, 0);
				centered_text(x + 130, 626, 20, active ? white : muted, label, 236);
			};
			dialog_button(670, T("Salir de Forja SX2"), s_exit_confirm);
			dialog_button(990, T("Cancelar"), !s_exit_confirm);
			image("controle_x", 780, 694, 28, 28);
			text(816, 715, 16, white, T("Aceptar"), 170);
			image("controle_bola", 995, 694, 28, 28);
			text(1031, 715, 16, muted, T("Atrás"), 170);
		}
		// Forja SX2: the updater's question, laid out like the exit dialog above.
		if (s_update_dialog_visible)
		{
			draw->AddRectFilled(ImVec2(0, 0), size, IM_COL32(0, 0, 0, 165));
			fill(398, 282, 1124, 516, IM_COL32(0, 0, 0, 120), 20);
			fill(438, 322, 1044, 436, IM_COL32(4, 17, 31, 252), 12);
			draw->AddRect(point(438, 322), point(1482, 758), IM_COL32(35, 105, 161, 225), 12 * scale, 1.5f * scale, 0);
			image("menu_logo", 790, 338, 340, 113);
			char title[256];
			std::snprintf(title, sizeof(title), TF("%s disponible"), PS4Release::LatestName().c_str());
			centered_text(960, 480, 32, white, title, 980);
			centered_text(960, 520, 18, muted, T("Se baja a /data/pkg y se verifica. Después cierra Forja e instálala con GoldHEN."), 980);
			centered_text(960, 548, 16, muted, T("Tus juegos, ajustes y perfiles se quedan como están."), 980);
			const auto update_button = [&](float x, const char* label, bool active) {
				fill(x, 580, 260, 72, active ? IM_COL32(18, 88, 153, 255) : IM_COL32(11, 34, 54, 255), 10);
				draw->AddRect(point(x, 580), point(x + 260, 652), active ? IM_COL32(48, 170, 255, 255) : IM_COL32(37, 80, 113, 190),
					10 * scale, active ? 2.0f * scale : 1.0f * scale, 0);
				centered_text(x + 130, 626, 20, active ? white : muted, label, 236);
			};
			update_button(670, T("Descargar"), s_update_confirm);
			update_button(990, T("Ahora no"), !s_update_confirm);
			image("controle_x", 780, 694, 28, 28);
			text(816, 715, 16, white, T("Aceptar"), 170);
			image("controle_bola", 995, 694, 28, 28);
			text(1031, 715, 16, muted, T("Atrás"), 170);
		}
		// Forja SX2 (2026-10-19): the language picker, over everything; each language's name in its own letters, the title in
		// the language under the cursor.
		if (s_language_dialog_visible)
		{
			draw->AddRectFilled(ImVec2(0, 0), size, IM_COL32(0, 0, 0, 165));
			fill(398, 92, 1124, 896, IM_COL32(0, 0, 0, 120), 20);
			fill(438, 132, 1044, 816, IM_COL32(4, 17, 31, 252), 12);
			draw->AddRect(point(438, 132), point(1482, 948), IM_COL32(35, 105, 161, 225), 12 * scale, 1.5f * scale, 0);
			image("menu_logo", 840, 144, 240, 80);
			centered_text(960, 272, 32, white, s_language_texts[0].c_str(), 980);
			centered_text(960, 308, 18, muted, s_language_texts[1].c_str(), 980);
			for (unsigned index = 0; index < ForjaLang::LanguageCount; index++)
			{
				const float x = index < LanguageRowsPerColumn ? 500.0f : 980.0f;
				const float y = 340.0f + static_cast<float>(index % LanguageRowsPerColumn) * 74.0f;
				const bool active = index == s_language_focus;
				const bool current_language = index == ForjaLang::Current();
				fill(x, y, 440, 62, active ? IM_COL32(18, 88, 153, 255) : IM_COL32(11, 34, 54, 255), 10);
				draw->AddRect(point(x, y), point(x + 440, y + 62), active ? IM_COL32(48, 170, 255, 255) : IM_COL32(37, 80, 113, 190),
					10 * scale, active ? 2.0f * scale : 1.0f * scale, 0);
				centered_text(x + 220, y + 41, 24, active ? white : current_language ? accent : muted, ForjaLang::Languages[index].name, 400);
			}
			image("controle_x", 780, 878, 28, 28);
			text(816, 899, 16, white, s_language_texts[2].c_str(), 170);
			image("controle_bola", 995, 878, 28, 28);
			text(1031, 899, 16, muted, s_language_texts[3].c_str(), 170);
		}
		// Compilation 97: the game folder's picker.
		if (s_folder_dialog_visible)
		{
			draw->AddRectFilled(ImVec2(0, 0), size, IM_COL32(0, 0, 0, 165));
			fill(398, 92, 1124, 896, IM_COL32(0, 0, 0, 120), 20);
			fill(438, 132, 1044, 816, IM_COL32(4, 17, 31, 252), 12);
			draw->AddRect(point(438, 132), point(1482, 948), IM_COL32(35, 105, 161, 225), 12 * scale, 1.5f * scale, 0);
			centered_text(960, 190, 32, white, T("Carpeta de juegos"), 980);
			const bool at_roots = s_folder_path.empty();
			centered_text(960, 236, 22, accent, at_roots ? T("Elige una memoria USB o la PS4") : s_folder_path.c_str(), 980);
			if (!at_roots)
				centered_text(960, 270, 18, s_folder_games ? white : muted, ForjaLang::F(TF("%u juegos en esta carpeta"), s_folder_games).c_str(), 980);
			const size_t count = s_folder_rows.size();
			const size_t focus = std::min<size_t>(s_folder_focus, count ? count - 1 : 0);
			const size_t first_row = focus >= FolderRowsVisible ? focus - FolderRowsVisible + 1 : 0;
			if (!count)
				centered_text(960, 400, 22, muted, T("No hay más carpetas aquí"), 900);
			for (size_t slot = 0; slot < FolderRowsVisible && first_row + slot < count; slot++)
			{
				const size_t index = first_row + slot;
				const float y = 300.0f + static_cast<float>(slot) * 68.0f;
				const bool active = index == focus;
				const std::string& name = s_folder_rows[index];
				fill(490, y, 940, 60, active ? IM_COL32(18, 88, 153, 255) : IM_COL32(11, 34, 54, 255), 10);
				draw->AddRect(point(490, y), point(1430, y + 60), active ? IM_COL32(48, 170, 255, 255) : IM_COL32(37, 80, 113, 190),
					10 * scale, active ? 2.0f * scale : 1.0f * scale, 0);
				text(516, y + 40, 24, active ? white : muted, at_roots && name.empty() ? T("Quitar la carpeta") : name.c_str(), 890);
			}
			float hint_x = 640;
			image("controle_x", hint_x, 878, 28, 28);
			text(hint_x + 36, 899, 16, white, at_roots && count && s_folder_rows[focus].empty() ? T("Aceptar") : T("Entrar"), 170);
			if (!at_roots)
			{
				hint_x = 840;
				image("controle_triangulo", hint_x, 878, 28, 28);
				text(hint_x + 36, 899, 16, white, T("Usar esta carpeta"), 240);
			}
			image("controle_bola", 1120, 878, 28, 28);
			text(1156, 899, 16, muted, T("Atrás"), 170);
		}
		return true;
	}

	// 682 in the app: during the match, on the bottom left, that this console's microphone is on, and who talks. The GS thread.
	static void DrawVoices()
	{
		const ForjaVoz::Vista v = ForjaVoz::Ver();
		if (!v.hay)
			return;
		static std::string names[4]; // the room's lock, once a second and only while somebody talks
		static int me = -1;
		static Common::Timer::Value read = 0;
		bool talks = false;
		for (const auto& one : v.persona)
			talks |= one.habla;
		if (!v.micro && !talks)
			return;
		if (const Common::Timer::Value now = Common::Timer::GetCurrentValue(); read == 0 || Common::Timer::ConvertValueToSeconds(now - read) > 1.0)
		{
			read = now;
			const ForjaEnLinea::Vista room = ForjaEnLinea::Ver();
			me = room.yo;
			for (int i = 0; i < 4; i++)
				names[i] = i < room.lugares && room.persona[i].esta ? ForjaSala::Nombre(room, i) : std::string();
		}
		ForjaLang::NewFrame();
		ImDrawList* const draw = ImGui::GetBackgroundDrawList();
		ImFont* const font = MenuFont();
		const ImVec2 size = ImGui::GetIO().DisplaySize;
		const float scale = std::min(size.x / 1920.0f, size.y / 1080.0f);
		float y = size.y / scale - 44.0f - 40.0f;
		const auto pill = [&](const char* name, bool now) {
			const float w = 40.0f + (name ? std::min(TextWidth(font, 20.0f * scale, name) / scale, 320.0f) + 14.0f : 0.0f);
			const auto at = [&](float px, float py) { return ImVec2((44.0f + px) * scale, (y + py) * scale); };
			const ImU32 line = now ? IM_COL32(120, 230, 140, 255) : IM_COL32(220, 228, 236, 190);
			draw->AddRectFilled(at(0, 0), at(w, 40), IM_COL32(9, 20, 33, now ? 215 : 140), 20.0f * scale);
			draw->AddRect(at(16, 8), at(24, 22), line, 4.0f * scale, 2.0f * scale, 0);
			draw->AddBezierQuadratic(at(12, 17), at(20, 35), at(28, 17), line, 2.0f * scale);
			draw->AddLine(at(20, 26), at(20, 32), line, 2.0f * scale);
			if (name)
				DrawText(draw, font, 20.0f * scale, at(38, 8), IM_COL32(240, 246, 252, 255), name, 320.0f * scale);
			y -= 46.0f;
		};
		if (v.micro)
			pill(v.sin_micro || v.fallo ? ForjaLang::T("Sin micrófono") : nullptr, me >= 0 && me < 4 && v.persona[me].habla);
		for (int i = 0; i < 4; i++)
			if (i != me && v.persona[i].habla && !v.persona[i].callado && !names[i].empty())
				pill(names[i].c_str(), true);
	}

	// 723 in the app: the speedrun timer, in a corner. The GS thread.
	static std::mutex s_timer_view_mutex;
	static TimerView s_timer_view;
	void SetTimer(const TimerView& view)
	{
		std::lock_guard lock(s_timer_view_mutex);
		s_timer_view = view;
	}

	std::int64_t TimerClock()
	{
		return static_cast<std::int64_t>(Common::Timer::ConvertValueToNanoseconds(Common::Timer::GetCurrentValue()) / 1000.0);
	}

	// Each figure in a place as wide as the widest one: the time doesn't shake. x is its right end.
	static void DrawTime(ImDrawList* draw, ImFont* font, float pixels, float x, float y, ImU32 color, const std::string& text)
	{
		static ImFont* of = nullptr;
		static float size = 0.0f, wide = 0.0f;
		if (of != font || size != pixels)
		{
			of = font;
			size = pixels;
			wide = 0.0f;
			for (char digit[2] = "0"; digit[0] <= '9'; digit[0]++)
				wide = std::max(wide, font->CalcTextSizeA(pixels, FLT_MAX, 0.0f, digit).x);
		}
		for (size_t i = text.size(); i-- > 0;)
		{
			const char one[2] = {text[i], 0};
			const float own = font->CalcTextSizeA(pixels, FLT_MAX, 0.0f, one).x;
			const float place = one[0] >= '0' && one[0] <= '9' ? wide : own;
			x -= place;
			draw->AddText(font, pixels, ImVec2(x + (place - own) * 0.5f, y), color, one);
		}
	}

	// What it takes of its corner, from the screen's edge (0: it isn't there), and which one: the achievements' notices go past it.
	static std::pair<float, int> DrawTimer()
	{
		TimerView t;
		{
			std::lock_guard lock(s_timer_view_mutex);
			if (s_timer_view.mode == ForjaCrono::No)
				return {};
			t = s_timer_view;
		}
		using ForjaLang::T;
		using ForjaLang::TF;
		using namespace ForjaCrono;
		ForjaLang::NewFrame();
		ImDrawList* const draw = ImGui::GetBackgroundDrawList();
		ImFont* const font = MenuFont();
		const ImVec2 size = ImGui::GetIO().DisplaySize;
		const float scale = std::min(size.x / 1920.0f, size.y / 1080.0f);
		if (scale <= 0.0f)
			return {};
		const Vista& v = t.v;
		Tiempo time = v.ahora;
		if (v.fase == Fase::Corre)
			time.real += std::max<std::int64_t>(TimerClock() - v.reloj, 0);
		constexpr ImU32 white = IM_COL32(240, 246, 252, 255), muted = IM_COL32(150, 172, 194, 255), green = IM_COL32(104, 224, 140, 255),
						red = IM_COL32(255, 112, 104, 255), gold = IM_COL32(255, 210, 92, 255);
		struct Line
		{
			std::string label, value;
			ImU32 label_color, value_color;
			bool time; // the figures in their places
		};
		std::vector<Line> lines;
		const bool over = v.fase == Fase::Terminado; // the boards want the thousandths, when they take them
		lines.push_back({T("Tiempo de la PS2"), Texto(time.juego, over), muted, white, true});
		if (v.tramo > 0)
		{
			char text[96];
			if (v.fase == Fase::Terminado)
				std::snprintf(text, sizeof(text), "%s", v.record ? T("¡Mejor marca!") : T("Final"));
			else if (v.tramos > 0)
				std::snprintf(text, sizeof(text), TF("Tramo %u de %u"), v.tramo, std::max(v.tramos, v.tramo));
			else
				std::snprintf(text, sizeof(text), TF("Tramo %u"), v.tramo);
			// The first run that ends has nothing to be compared with, and its last split isn't the best run's time.
			lines.push_back({text, v.hay_diferencia ? Diferencia(v.diferencia) : over ? std::string() : Texto(v.ultimo), v.record ? gold : muted,
				v.oro ? gold : !v.hay_diferencia ? white : v.diferencia < 0 ? green : red, true});
		}
		if (v.hay_mejor && !(over && v.record)) // that one is the big figure
		{
			lines.push_back({v.mejor_sucia ? T("Mejor marca (con avisos)") : T("Mejor marca"), Texto(v.mejor), muted, muted, true});
			if (v.suma > 0 && v.suma < v.mejor)
				lines.push_back({T("Suma de mejores tramos"), Texto(v.suma), muted, muted, true});
		}
		if (t.mode == Speedrun)
		{
			char speed[64];
			std::snprintf(speed, sizeof(speed), "%.0f FPS  ·  %.0f %%  (%.0f)", t.fps, t.speed, v.peor); // the lowest of the run in brackets
			lines.push_back({T("Velocidad"), speed, muted, t.speed >= 98.0f ? green : red, false});
		}
		// With the timer alone, at the end and only what keeps a run from taking a clean one's place: why it wasn't kept.
		if (const std::uint32_t told = t.mode == Speedrun ? v.avisos : over ? v.avisos & Graves : 0; told != 0)
		{
			static constexpr std::pair<std::uint32_t, const char*> names[] = {{AvisoMitad, N_("Abre el juego de nuevo para empezar limpio")}, {AvisoEstado, N_("Se cargó un estado")},
				{AvisoTrucos, N_("Trucos o parches")}, {AvisoCpu, N_("CPU distinta de la PS2")}, {AvisoCuadros, N_("Cuadros saltados o generados")},
				{AvisoLimite, N_("Ritmo distinto de la PS2")}, {AvisoReinicio, N_("El juego se reinició")}, {AvisoLento, N_("Bajó de velocidad")}};
			for (const auto& [bit, name] : names)
				if (told & bit)
					lines.push_back({T(name), "", red, red, false});
		}
		constexpr float W = 396.0f, EDGE = 24.0f, HEAD = 100.0f, ROW = 27.0f;
		const float height = HEAD + ROW * static_cast<float>(lines.size()) + 10.0f + (t.mode == Speedrun ? 22.0f : 0.0f);
		const bool on_left = t.place == ArribaIzquierda || t.place == AbajoIzquierda, below = t.place == AbajoDerecha || t.place == AbajoIzquierda;
		const float left = on_left ? EDGE : size.x / scale - EDGE - W;
		const float voices = on_left && ForjaVoz::Ver().hay ? 200.0f : 0.0f; // DrawVoices
		const float top = below ? size.y / scale - EDGE - voices - height : EDGE;
		const auto at = [&](float x, float y) { return ImVec2((left + x) * scale, (top + y) * scale); };
		draw->AddRectFilled(at(0, 0), at(W, height), IM_COL32(6, 14, 24, 205), 10.0f * scale);
		const ImU32 state = v.fase == Fase::Corre ? green : v.fase == Fase::Terminado ? (v.record ? gold : white) : muted;
		draw->AddRectFilled(at(0, 12), at(4, HEAD - 12), state, 2.0f * scale);
		DrawText(draw, font, 17.0f * scale, at(18, 10), t.mode == Speedrun ? gold : muted, t.mode == Speedrun ? T("MODO SPEEDRUN") : T("CRONÓMETRO"), 230.0f * scale);
		if (v.intentos > 0)
		{
			char tries[64];
			std::snprintf(tries, sizeof(tries), TF("Intento %u"), v.intentos);
			const float width = TextWidth(font, 17.0f * scale, tries) / scale;
			DrawText(draw, font, 17.0f * scale, at(W - 16.0f - width, 10), muted, tries);
		}
		DrawTime(draw, font, 54.0f * scale, (left + W - 16.0f) * scale, (top + 34.0f) * scale, over && v.record ? gold : white, Texto(time.real, over));
		float y = HEAD;
		for (const Line& line : lines)
		{
			DrawText(draw, font, 19.0f * scale, at(18, y), line.label_color, line.label.c_str(), (line.value.empty() ? W - 34.0f : 210.0f) * scale);
			if (!line.value.empty())
			{
				if (line.time)
					DrawTime(draw, font, 21.0f * scale, (left + W - 16.0f) * scale, (top + y - 1.0f) * scale, line.value_color, line.value);
				else
					DrawText(draw, font, 19.0f * scale, at(W - 16.0f - TextWidth(font, 19.0f * scale, line.value.c_str()) / scale, y), line.value_color, line.value.c_str());
			}
			y += ROW;
		}
		if (t.mode == Speedrun)
			DrawText(draw, font, 15.0f * scale, at(18, y + 2.0f), muted, t.who, (W - 34.0f) * scale);
		return {EDGE + voices + height, t.place};
	}

	// 570 in the app: the achievements' notices, on the top left (the FPS box is on the right), three at a time. Each one comes in, stays its time
	// and goes; the time counts from when it is first drawn, so one that came with the menu open isn't lost.
	void DrawNotices()
	{
		DrawVoices(); // 682 in the app
		const auto [timer, corner] = DrawTimer(); // 723 in the app
		std::vector<ForjaLogros::Aviso>& all = ForjaLogros::Avisos();
		if (all.empty())
			return;
		ForjaLang::NewFrame();
		ImDrawList* const draw = ImGui::GetBackgroundDrawList();
		ImFont* const font = MenuFont();
		const ImVec2 size = ImGui::GetIO().DisplaySize;
		const float scale = std::min(size.x / 1920.0f, size.y / 1080.0f);
		const Common::Timer::Value now = Common::Timer::GetCurrentValue();
		constexpr float W = 660, H = 118, IN = 0.25f, OUT = 0.35f;
		float y = timer > 0.0f && corner == ForjaCrono::ArribaIzquierda ? timer + 14.0f : 44.0f;
		const float below = timer > 0.0f && corner == ForjaCrono::AbajoDerecha ? timer + 14.0f : 44.0f;
		size_t shown = 0;
		for (size_t i = 0; i < all.size() && shown < 3;)
		{
			ForjaLogros::Aviso& one = all[i];
			if (one.desde == 0)
				one.desde = now;
			const float t = static_cast<float>(Common::Timer::ConvertValueToSeconds(now - one.desde));
			if (t >= one.segundos)
			{
				all.erase(all.begin() + static_cast<ptrdiff_t>(i));
				continue;
			}
			const float in = std::clamp(t / IN, 0.0f, 1.0f), out = std::clamp((one.segundos - t) / OUT, 0.0f, 1.0f);
			if (one.clave == "achievement_progress") // small, on the bottom right: it comes often, and says little
			{
				const auto fade = [&](int r, int g, int b, int a) { return IM_COL32(r, g, b, static_cast<int>(static_cast<float>(a) * std::min(in, out))); };
				const float text_w = std::min(TextWidth(font, 20.0f * scale, one.texto.c_str()) / scale, 300.0f), w = 86.0f + text_w;
				const float left = size.x / scale - 44.0f - w, top = size.y / scale - below - 64.0f;
				const auto at = [&](float px, float py) { return ImVec2((left + px) * scale, (top + py) * scale); };
				draw->AddRectFilled(at(0, 0), at(w, 64), fade(9, 20, 33, 215), 12.0f * scale);
				if (ImTextureData* const badge = ForjaLogros::Textura(one.icono))
					draw->AddImage(badge->GetTexRef(), at(8, 8), at(56, 56), ImVec2(0, 0), ImVec2(1, 1), fade(255, 255, 255, 255));
				DrawText(draw, font, 20.0f * scale, at(70, 19), fade(240, 246, 252, 255), one.texto.c_str(), 300.0f * scale);
				i++;
				continue;
			}
			shown++;
			const float x = 44.0f - (1.0f - in) * (1.0f - in) * 90.0f;
			const auto color = [&](int r, int g, int b, int a) { return IM_COL32(r, g, b, static_cast<int>(static_cast<float>(a) * std::min(in, out))); };
			const auto point = [&](float px, float py) { return ImVec2((x + px) * scale, (y + py) * scale); };
			draw->AddRectFilled(point(0, 0), point(W, H), color(9, 20, 33, 226), 14.0f * scale);
			draw->AddRectFilled(point(0, 14), point(5, H - 14), color(255, 200, 87, 255), 2.0f * scale);
			draw->AddRect(point(0, 0), point(W, H), color(58, 112, 160, 170), 14.0f * scale, 1.5f * scale, 0);
			float text_x = 24;
			if (!one.icono.empty())
			{
				if (ImTextureData* const badge = ForjaLogros::Textura(one.icono))
					draw->AddImage(badge->GetTexRef(), point(20, 19), point(100, 99), ImVec2(0, 0), ImVec2(1, 1), color(255, 255, 255, 255));
				else
					draw->AddRectFilled(point(20, 19), point(100, 99), color(38, 60, 82, 255), 6.0f * scale);
				text_x = 118;
			}
			const float text_w = (W - text_x - 20.0f) * scale;
			const bool three = !one.cabeza.empty();
			if (three)
				DrawText(draw, font, 17.0f * scale, point(text_x, 14), color(255, 200, 87, 255), one.cabeza.c_str(), text_w);
			DrawText(draw, font, 23.0f * scale, point(text_x, three ? 36.0f : 20.0f), color(240, 246, 252, 255), one.titulo.c_str(), text_w);
			DrawTwoLines(draw, font, 16.0f * scale, point(text_x, three ? 70.0f : 58.0f), color(176, 194, 210, 255), one.texto, text_w);
			y += H + 14.0f;
			i++;
		}
	}

	void SetAchievementList(bool visible, const std::string& game, const std::string& summary, const std::vector<ForjaLogros::Logro>& all, size_t focus)
	{
		// The page that has the cursor, and the badges of this one and the next.
		const size_t first = focus / AchievementRows * AchievementRows;
		std::vector<ForjaLogros::Logro> rows;
		for (size_t i = first; visible && i < std::min(all.size(), first + AchievementRows * 2); i++)
		{
			ForjaLogros::PedirIcono(all[i].icono, all[i].icono_url);
			if (i < first + AchievementRows)
				rows.push_back(all[i]);
		}
		const std::string place = all.empty() ? std::string() : std::to_string(focus + 1) + " / " + std::to_string(all.size());
		MTGS::RunOnGSThread([=]() {
			s_achievements_visible = visible;
			s_achievements_game = game;
			s_achievements_summary = summary;
			s_achievements_place = place;
			s_achievements = rows;
			s_achievements_focus = focus - first;
		});
	}

	void SetButtonList(bool visible, const std::string& game, const ForjaBotones::Mapa& map, unsigned focus)
	{
		MTGS::RunOnGSThread([=]() {
			s_buttons_visible = visible;
			s_buttons_game = game;
			s_buttons_map = map;
			s_buttons_focus = focus;
		});
	}

	void SetInGameMenu(const InGameMenuState& state)
	{
		s_in_game_state.store(PackInGameMenuState(state), std::memory_order_release);
		// Paused emulation produces no VSync. Queue the redraw on the GS thread
		// so every value change is visible immediately in the panel.
		MTGS::RunOnGSThread([]() {
			GSPresentCurrentFrame();
		});
		MTGS::WaitGS(false);
	}

	void SetInGameMenuLive(const InGameMenuState& state, bool still) // 655 in the app
	{
		s_in_game_state.store(PackInGameMenuState(state), std::memory_order_release);
		if (still)
			MTGS::RunOnGSThread([]() { GSPresentCurrentFrame(); });
	}

	void ShowLoading(unsigned progress, const char* status)
	{
		const std::string text = status ? status : "";
		MTGS::RunOnGSThread([progress, text]() {
			s_visible = false;
			s_loading_visible = true;
			s_loading_carousel = false;
			s_loading_progress = std::min(progress, 100u);
			s_loading_status = text;
			GSPresentCurrentFrame();
		});
		MTGS::WaitGS(false);
	}

	void HideLoading()
	{
		MTGS::RunOnGSThread([]() {
			s_loading_visible = false;
			s_loading_carousel = false;
			s_loading_progress = 0;
			s_loading_status.clear();
		});
		MTGS::WaitGS(false);
	}

	bool ResolveGame(const std::string& request, std::string& path, GamePlatform& platform, std::string& why)
	{
		path.clear();
		platform = GamePlatform::Unknown;
		if (request.find('/') == std::string::npos)
		{
			std::string serial = request;
			std::transform(serial.begin(), serial.end(), serial.begin(), [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
			// The same folders as the library (Settings > Juegos: the internal one, the chosen one or both).
			const ForjaSettings::Values settings = ForjaSettings::Load();
			std::vector<Item> found;
			if (settings.games_source != 2)
				FindSerialInFolder(Directory, serial, found);
			if (settings.games_source != 1 && settings.games_folder[0] && std::strcmp(settings.games_folder, Directory) != 0)
				FindSerialInFolder(settings.games_folder, serial, found);
			if (found.empty())
			{
				why = "no image with serial " + serial + " in the library's folders";
				return false;
			}
			// The library's order (by name), so the same image is chosen every time; more than one is said in the log (the
			// plan can name the full path instead).
			std::sort(found.begin(), found.end(), [](const Item& a, const Item& b) { return a.name < b.name; });
			if (found.size() > 1)
				ProbeLog("Game menu: %zu images have serial %s; the automatic test uses %s (the first by name)\n", found.size(),
					serial.c_str(), found.front().path.c_str());
			path = found.front().path;
			platform = found.front().platform;
		}
		else
		{
			struct stat info{};
			if (stat(request.c_str(), &info) != 0 || !S_ISREG(info.st_mode) || info.st_size <= 0)
			{
				why = "the file " + request + " is not there";
				return false;
			}
			Item item{{}, request, {}, false, {}};
			ReadImageInfo(item);
			path = request;
			platform = item.platform;
		}
		// As the library before a start: an image that does not open stays out (Select's "launch rejected").
		InputIsoFile image;
		Error image_error;
		if (!image.Open(path, &image_error))
		{
			why = "the image " + path + " does not open: " + image_error.GetDescription();
			path.clear();
			return false;
		}
		image.Close();
		return true;
	}

	bool StartDirect(const std::string& status)
	{
		ProbeLog("STAGE: Game menu skipped (automatic test)\n");
		if (!MTGS::WaitForOpen())
		{
			ProbeLog("Game menu: GS initialization failed\n");
			return false;
		}
		ForjaSettings::Values settings = ForjaSettings::Load();
		if (!ForjaLang::Use(ForjaLang::IndexOf(settings.language)))
			ProbeLog("Game menu: the file of language %s is missing; Spanish\n", settings.language);
		LoadUiAssets();
		PresentStartupLoading(0, 0.0f);
		sceSystemServiceHideSplashScreen();
		// The library reads and deletes it (Select); the next library that opens is a new session.
		std::remove("/data/ForjaSX2/volver-biblioteca");
		// Select's last step with start = true, the status saying which test runs.
		MTGS::RunOnGSThread([status]() {
			s_visible = false;
			s_sidebar_focused = false;
			s_exit_dialog_visible = false;
			s_exit_confirm = false;
			s_update_dialog_visible = false;
			s_language_dialog_visible = false;
			s_folder_dialog_visible = false;
			s_import_visible = false;
			s_items.clear();
			s_status.clear();
			s_loading_visible = true;
			s_loading_carousel = false;
			s_loading_progress = 10u;
			s_loading_status = status;
			ClearCoverTextures();
			GSPresentCurrentFrame();
		});
		MTGS::WaitGS(false);
		g_forja_menu_active.store(false, std::memory_order_relaxed);
		return true;
	}
} // namespace PS4GameMenu
