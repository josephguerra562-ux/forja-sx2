// SPDX-License-Identifier: GPL-3.0+
// Forja SX2 1.16 (665 to 667): see ForjaAcceso.h.
#include "ForjaAcceso.h"
#include "ForjaAccesoPagina.h"
#include "ForjaAccesoPkg.h"
#include "ForjaLang.h"
#include "ForjaSettings.h"
#include "GameMenu.h"

#include <orbis/Sysmodule.h>
#include <orbis/UserService.h>
#include <orbis/_types/bgft.h>
#include <orbis/libkernel.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <dirent.h>
#include <pthread.h>
#include <sys/stat.h>
#include <unistd.h>

using ForjaLang::T;
using ForjaLang::TF;

// The shortcut's program inside this one (acceso_directo/incrustar.S), for the packaging step; naming it here keeps the linker from
// leaving it out.
extern "C" const char g_forja_lanzador[];

namespace
{
	constexpr const char* MarkerPath = "/data/ForjaSX2/vm-accesos";
	constexpr const char* TemplatePath = "/app0/resources/acceso/plantilla.bin";
	constexpr const char* Folder = "/data/ForjaSX2/accesos";
	constexpr const char* LogPath = "/data/ForjaSX2/accesos/registro.txt"; // the shortcut's own program writes here too
	constexpr const char* PendingPath = "/data/ForjaSX2/acceso-pendiente.txt";
	constexpr const char* PackageDirectory = "/data/pkg";
	constexpr const char* PackagePrefix = "Acceso - ";

	__attribute__((format(printf, 1, 2))) void Note(const char* format, ...)
	{
		std::FILE* const f = std::fopen(LogPath, "a");
		if (!f)
			return;
		va_list args;
		va_start(args, format);
		std::vfprintf(f, format, args);
		va_end(args);
		std::fclose(f);
	}

	bool ReadFile(const std::string& path, size_t most, std::string& out)
	{
		out.clear();
		std::FILE* const f = std::fopen(path.c_str(), "rb");
		if (!f)
			return false;
		std::vector<char> part(65536);
		size_t got = 0;
		while (out.size() <= most && (got = std::fread(part.data(), 1, part.size(), f)) > 0)
			out.append(part.data(), got);
		std::fclose(f);
		return out.size() <= most;
	}

	// Whole or not there: a file in the making has another name.
	bool WriteFile(const std::string& path, const void* data, size_t size)
	{
		const std::string part = path + ".parte";
		std::FILE* const f = std::fopen(part.c_str(), "wb");
		if (!f)
			return false;
		bool ok = std::fwrite(data, 1, size, f) == size && std::fflush(f) == 0;
		ok = fsync(fileno(f)) == 0 && ok;
		ok = std::fclose(f) == 0 && ok;
		ok = ok && std::rename(part.c_str(), path.c_str()) == 0;
		if (!ok)
			std::remove(part.c_str());
		return ok;
	}

	struct Job
	{
		ForjaAccesoPagina::Juego game;
		std::vector<unsigned char> rgba;
		unsigned width = 0, height = 0;
	};

	enum : int
	{
		IDLE,
		WORKING,
		DONE
	};
	std::atomic<int> s_state{IDLE};
	Job s_job; // the worker's while WORKING
	std::string s_message; // written by the worker before DONE

	// The number of this game's shortcut and how many times it was made: accesos/FRJCnnnnn.txt, "juego=<path>" and "veces=<n>".
	bool PickNumber(const std::string& path, unsigned& number, unsigned& made)
	{
		number = ForjaAccesoPagina::Numero(path);
		for (int tries = 0; tries < 200; tries++, number = (number + 1) % 100000)
		{
			char file[96];
			std::snprintf(file, sizeof(file), "%s/FRJC%05u.txt", Folder, number);
			std::string text;
			if (access(file, F_OK) != 0)
				return made = 0, true;
			if (!ReadFile(file, 4096, text) || !text.starts_with("juego=" + path + "\nveces="))
				continue; // another game's
			made = static_cast<unsigned>(std::strtoul(text.c_str() + text.find("\nveces=") + 7, nullptr, 10));
			return true;
		}
		return false;
	}

	// The packages of other shortcuts, once their hour is past, installed or not: they take 7 MB each and are made again in a moment.
	void CleanPackages()
	{
		DIR* const folder = opendir(PackageDirectory);
		if (!folder)
			return;
		std::vector<std::string> old;
		const std::time_t now = std::time(nullptr);
		while (const dirent* entry = readdir(folder))
		{
			const std::string path = std::string(PackageDirectory) + "/" + entry->d_name;
			struct stat info{};
			if (std::strncmp(entry->d_name, PackagePrefix, std::strlen(PackagePrefix)) == 0 && stat(path.c_str(), &info) == 0 &&
				S_ISREG(info.st_mode) && now - info.st_mtime > 3600)
				old.push_back(path);
		}
		closedir(folder);
		for (const std::string& path : old)
			Note("borrado %s: %d\n", path.c_str(), std::remove(path.c_str()));
	}

	template <typename Function>
	bool Find(int module, const char* name, Function& function)
	{
		void* address = nullptr;
		const int result = module < 0 ? module : sceKernelDlsym(module, name, &address);
		if (result != 0 || !address)
			Note("%s: no esta (%#x)\n", name, static_cast<unsigned>(result));
		function = reinterpret_cast<Function>(address);
		return result == 0 && address;
	}

	// The system's own installer, the way LightningMods' store and flatz's remote installer ask for it: a task that copies the package from
	// the disk. Every answer goes to the log. Nothing is ever uninstalled here, and a "no" leaves the package for GoldHEN's installer.
	bool AskInstall(const std::string& package, const std::string& title)
	{
		static void* s_heap = nullptr; // the service keeps it while the app is open
		const int util = static_cast<int>(sceKernelLoadStartModule("/system/common/lib/libSceAppInstUtil.sprx", 0, nullptr, 0, nullptr, nullptr));
		const int bgft = static_cast<int>(sceKernelLoadStartModule("/system/common/lib/libSceBgft.sprx", 0, nullptr, 0, nullptr, nullptr));
		Note("libSceAppInstUtil %#x, libSceBgft %#x\n", static_cast<unsigned>(util), static_cast<unsigned>(bgft));
		int32_t (*initialize)() = nullptr;
		int32_t (*start_service)(OrbisBgftInitParams*) = nullptr;
		int32_t (*add)(OrbisBgftDownloadParamEx*, int32_t*) = nullptr;
		int32_t (*start)(int32_t) = nullptr;
		if (!Find(util, "sceAppInstUtilInitialize", initialize) || !Find(bgft, "sceBgftServiceIntInit", start_service) ||
			!Find(bgft, "sceBgftServiceIntDownloadRegisterTaskByStorageEx", add) || !Find(bgft, "sceBgftServiceDownloadStartTask", start))
			return false;
		int32_t result = initialize();
		Note("sceAppInstUtilInitialize: %#x\n", static_cast<unsigned>(result));
		if (result < 0)
			return false;
		if (!s_heap)
		{
			constexpr size_t heap_size = 1024 * 1024;
			void* const heap = std::calloc(1, heap_size);
			OrbisBgftInitParams params{heap, heap_size};
			result = heap ? start_service(&params) : -1;
			Note("sceBgftServiceIntInit: %#x\n", static_cast<unsigned>(result));
			if (result < 0)
			{
				std::free(heap);
				return false;
			}
			s_heap = heap;
		}
		const std::string from = "/user" + package; // where the system's own services see /data
		int32_t (*read_title)(const char*, char*, int32_t*) = nullptr;
		if (Find(util, "sceAppInstUtilGetTitleIdFromPkg", read_title))
		{
			char title_id[64] = {};
			int32_t is_app = 0;
			result = read_title(from.c_str(), title_id, &is_app);
			Note("sceAppInstUtilGetTitleIdFromPkg: %#x, %.16s, app %d\n", static_cast<unsigned>(result), title_id, is_app);
		}
		int32_t user = 0;
		sceUserServiceGetForegroundUser(&user);
		OrbisBgftDownloadParamEx task{};
		task.params.userId = user;
		task.params.entitlementType = 5;
		task.params.id = "";
		task.params.contentUrl = from.c_str();
		task.params.contentName = title.c_str();
		task.params.iconPath = "";
		task.params.playgoScenarioId = "0";
		task.params.option = ORBIS_BGFT_TASK_OPT_INVISIBLE;
		int32_t id = -1;
		result = add(&task, &id);
		Note("sceBgftServiceIntDownloadRegisterTaskByStorageEx %s: %#x, tarea %d\n", from.c_str(), static_cast<unsigned>(result), id);
		if (result < 0)
			return false;
		result = start(id);
		Note("sceBgftServiceDownloadStartTask: %#x\n", static_cast<unsigned>(result));
		return result >= 0;
	}

	std::string Make(const Job& job)
	{
		mkdir(Folder, 0777);
		mkdir(PackageDirectory, 0777);
		Note("\n== crear, hora %lld: %s (%s)\n", static_cast<long long>(std::time(nullptr)), job.game.ruta.c_str(), job.game.serie.c_str());
		Note("lanzador %.16s de %llu bytes\n", g_forja_lanzador, *reinterpret_cast<const unsigned long long*>(g_forja_lanzador + 16));
		CleanPackages();
		const auto fail = [&](const std::string& why) {
			Note("no se creo: %s\n", why.c_str());
			return ForjaLang::F(TF("No se pudo crear el acceso directo: %s"), why.c_str());
		};
		std::string file, error;
		if (!ReadFile(TemplatePath, 8 * 1024 * 1024, file) || file.empty())
			return fail("plantilla.bin");
		const std::vector<std::uint8_t> base(file.begin(), file.end());
		unsigned number = 0, made = 0;
		if (!PickNumber(job.game.ruta, number, made))
			return fail("FRJC");

		ForjaAccesoPkg::Pedido order;
		char text[64];
		std::snprintf(text, sizeof(text), "FRJC%05u", number);
		order.title_id = text;
		std::snprintf(text, sizeof(text), "IV0000-FRJC%05u_00-FORJAACCESO%05u", number, number);
		order.content_id = text;
		order.titulo = ForjaAccesoPkg::Recortar(ForjaAccesoPagina::Limpio(job.game.titulo, 400), 127);
		order.version = ForjaAccesoPagina::Version(made);
		order.pagina = ForjaAccesoPagina::Escribir(job.game, T("Abre Forja SX2: el juego empieza solo."),
			T("Este acceso directo está dañado. Bórralo y vuelve a crearlo en Forja SX2."));
		if (order.pagina.empty())
			return fail(job.game.ruta);
		if (job.width && job.height && job.rgba.size() == static_cast<size_t>(job.width) * job.height * 4)
			order.icono = ForjaAccesoPkg::Icono(job.rgba.data(), job.width, job.height);
		if (order.icono.empty())
		{
			// Without a cover: Forja's red over dark, a plain mark to tell it is one of ours.
			std::vector<unsigned char> plain(64 * 64 * 4, 255);
			for (int i = 0; i < 64 * 64; i++)
			{
				const int x = i % 64 - 32, y = i / 64 - 32, r = x * x + y * y;
				const bool ring = r < 26 * 26 && r > 18 * 18, play = x > -7 && x < 11 && std::abs(y) < (11 - x) * 11 / 18;
				plain[i * 4] = ring || play ? 226 : 24;
				plain[i * 4 + 1] = ring || play ? 74 : 26;
				plain[i * 4 + 2] = ring || play ? 58 : 32;
			}
			order.icono = ForjaAccesoPkg::Icono(plain.data(), 64, 64);
		}
		std::vector<std::uint8_t> package;
		const uint64_t begin = sceKernelGetProcessTime();
		const bool ok = ForjaAccesoPkg::Crear(base, order, package, error);
		Note("%s version %s \"%s\", icono %zu bytes: %s, %zu bytes en %llu ms %s\n", order.content_id.c_str(), order.version.c_str(), order.titulo.c_str(),
			order.icono.size(), ok ? "hecho" : "no", package.size(), static_cast<unsigned long long>((sceKernelGetProcessTime() - begin) / 1000), error.c_str());
		if (!ok)
			return fail(error);

		// The file's name says which game it is, in letters any installer shows.
		std::string name;
		for (const char c : order.titulo)
			if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || ((c == ' ' || c == '-') && !name.empty() && name.back() != ' '))
				name += c;
		name.resize(std::min<size_t>(name.size(), 48));
		while (!name.empty() && name.back() == ' ')
			name.pop_back();
		const std::string path = std::string(PackageDirectory) + "/" + PackagePrefix + name + " " + order.title_id + ".pkg";
		if (!WriteFile(path, package.data(), package.size()))
			return fail(ForjaLang::F(TF("no se pudo escribir en /data/pkg (%d)"), errno));
		const std::string record = "juego=" + job.game.ruta + "\nveces=" + std::to_string(made + 1) + "\ntitulo=" + order.titulo + "\n";
		char record_path[96];
		std::snprintf(record_path, sizeof(record_path), "%s/%s.txt", Folder, order.title_id.c_str());
		if (!WriteFile(record_path, record.data(), record.size()))
			Note("%s: no se pudo escribir (%d)\n", record_path, errno);
		const bool asked = access("/data/ForjaSX2/vm-accesos-a-mano", F_OK) != 0 && AskInstall(path, order.titulo);
		Note("paquete en %s; %s\n", path.c_str(), asked ? "la PS4 lo esta instalando" : "falta instalarlo con GoldHEN");
		return asked ? T("Acceso directo creado: la PS4 lo está instalando y saldrá en la pantalla de inicio.") :
		               T("Acceso directo listo en /data/pkg. Cierra Forja e instálalo con GoldHEN, como una actualización.");
	}

	void* Work(void*)
	{
		s_message = Make(s_job);
		s_job = {};
		s_state.store(DONE, std::memory_order_release);
		return nullptr;
	}
} // namespace

bool ForjaAcceso::Disponible()
{
	return access(MarkerPath, F_OK) == 0 && access(TemplatePath, F_OK) == 0;
}

bool ForjaAcceso::Crear(const std::string& path, const std::string& serial, const std::string& title, std::vector<unsigned char> rgba, unsigned width,
	unsigned height)
{
	int expected = IDLE;
	if (!s_state.compare_exchange_strong(expected, WORKING))
		return false;
	s_job = {{path, serial, title}, std::move(rgba), width, height};
	pthread_t thread{};
	pthread_attr_t attr;
	pthread_attr_init(&attr);
	pthread_attr_setstacksize(&attr, 512 * 1024);
	pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
	const bool ok = pthread_create(&thread, &attr, Work, nullptr) == 0;
	pthread_attr_destroy(&attr);
	if (!ok)
	{
		s_job = {};
		s_state.store(IDLE);
	}
	return ok;
}

bool ForjaAcceso::Listo(std::string& message)
{
	if (s_state.load(std::memory_order_acquire) != DONE)
		return false;
	message = std::move(s_message);
	s_state.store(IDLE);
	return true;
}

bool ForjaAcceso::Elegir(std::string& path, GamePlatform& platform, std::string& status)
{
	if (access(PendingPath, F_OK) != 0)
		return false;
	std::string text, why;
	const bool read = ReadFile(PendingPath, 8192, text);
	if (!read)
		why = "it is too big or can't be read";
	// First of all, so that a game that closes the app is never started again by itself.
	const int removed = std::remove(PendingPath);
	Note("Forja: pedido leido, %zu bytes, borrado %d\n", text.size(), removed);
	ForjaAccesoPagina::Juego game;
	if (!read || removed != 0 || !ForjaAccesoPagina::Leer(text, static_cast<long long>(std::time(nullptr)), game, why))
	{
		Note("Forja: pedido no usado: %s\n", removed != 0 ? "no se pudo borrar" : why.c_str());
		return false;
	}
	ForjaLang::Use(ForjaLang::IndexOf(ForjaSettings::Load().language));
	// The file it was made with; moved or with another name, the disc's serial in the library's folders.
	if ((!game.ruta.empty() && PS4GameMenu::ResolveGame(game.ruta, path, platform, why)) ||
		(!game.serie.empty() && PS4GameMenu::ResolveGame(game.serie, path, platform, why)))
	{
		Note("Forja: abre %s\n", path.c_str());
		status = ForjaLang::F(TF("Abriendo %s..."), game.titulo.c_str());
		return true;
	}
	Note("Forja: el juego no esta: %s\n", why.c_str());
	path.clear();
	platform = GamePlatform::Unknown;
	if (std::FILE* const reason = std::fopen("/data/ForjaSX2/ultimo-error.txt", "w")) // the library shows it
	{
		std::fprintf(reason, "forja-acceso:%s",
			ForjaLang::F(TF("%s ya no está en la PS4. Si lo borraste, borra también su acceso directo."), game.titulo.c_str()).c_str());
		std::fclose(reason);
	}
	return false;
}
