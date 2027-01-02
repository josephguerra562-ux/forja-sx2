// SPDX-License-Identifier: GPL-3.0+
// Forja SX2 1.16 (665): the whole program of a game's shortcut on the PS4's home screen. Forja makes the shortcut's package on the
// console (ForjaAcceso.cpp) with this program and one page of text, /app0/acceso.txt, that says which game it is. Opening the
// shortcut leaves that page in /data/ForjaSX2/acceso-pendiente.txt and asks the system for Forja SX2, which reads it as it starts
// and goes straight to the game. If the system says no, the page stays there and a notice asks to open Forja by hand: the game
// starts by itself all the same (for ten minutes, ForjaAcceso::Pendiente).
//
// No memory is asked for here (no malloc, no FILE), so it does not need Forja's heap. What each step answered goes to
// /data/ForjaSX2/accesos/registro.txt.
#include <orbis/Sysmodule.h>
#include <orbis/SystemService.h>
#include <orbis/UserService.h>
#include <orbis/libkernel.h>

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define FORJA "FRJA00002"
#define PAGE_FILE "/app0/acceso.txt"
#define PAGE_MARK "#FORJA-ACCESO-1\n"
#define FOLDER "/data/ForjaSX2/accesos"
#define LOG_FILE FOLDER "/registro.txt"
#define PENDING_FILE "/data/ForjaSX2/acceso-pendiente.txt"
#define PENDING_PART "/data/ForjaSX2/acceso-pendiente.parte"

static int s_log = -1;
static char s_page[4097];
static char s_line[1024];

__attribute__((format(printf, 1, 2))) static void Log(const char* format, ...)
{
	va_list args;
	va_start(args, format);
	int length = vsnprintf(s_line, sizeof(s_line), format, args);
	va_end(args);
	if (s_log < 0 || length <= 0)
		return;
	if (length >= (int)sizeof(s_line))
		length = (int)sizeof(s_line) - 1;
	if (write(s_log, s_line, (size_t)length) > 0)
		fsync(s_log); // the system may close this program at any moment once Forja is asked for
}

// The value of "key=" in the page, with the length it has there; NULL without it.
static const char* Value(const char* key, int* length)
{
	const size_t size = strlen(key);
	for (const char* line = s_page; line && *line;)
	{
		const char* const end = strchr(line, '\n');
		const size_t width = end ? (size_t)(end - line) : strlen(line);
		if (width > size && strncmp(line, key, size) == 0 && line[size] == '=')
		{
			*length = (int)(width - size - 1);
			return line + size + 1;
		}
		line = end ? end + 1 : NULL;
	}
	*length = 0;
	return NULL;
}

static void Notice(const char* key, const char* spanish)
{
	OrbisNotificationRequest request;
	memset(&request, 0, sizeof(request));
	request.type = NotificationRequest;
	request.targetId = -1;
	request.useIconImageUri = 1;
	strncpy(request.iconUri, "cxml://psnotification/tex_icon_system", sizeof(request.iconUri) - 1);
	int length = 0;
	const char* const text = Value(key, &length);
	snprintf(request.message, sizeof(request.message), "%.*s", text ? length : (int)strlen(spanish), text ? text : spanish);
	const int result = sceKernelSendNotificationRequest(0, &request, sizeof(request), 0);
	Log("aviso %s: %#x\n", key, (unsigned)result);
}

static int End(int code)
{
	Log("fin %d\n", code);
	sceSystemServiceLoadExec("exit", NULL);
	return code;
}

static int ReadPage(void)
{
	const int fd = open(PAGE_FILE, O_RDONLY);
	if (fd < 0)
		return -errno;
	size_t total = 0;
	while (total < sizeof(s_page) - 1)
	{
		const ssize_t got = read(fd, s_page + total, sizeof(s_page) - 1 - total);
		if (got <= 0)
			break;
		total += (size_t)got;
	}
	close(fd);
	while (total > 0 && s_page[total - 1] == ' ') // the page always has the same size
		total--;
	s_page[total] = '\0';
	return strncmp(s_page, PAGE_MARK, strlen(PAGE_MARK)) == 0 ? (int)total : -EINVAL;
}

static int WritePending(int size)
{
	const int fd = open(PENDING_PART, O_WRONLY | O_CREAT | O_TRUNC, 0666);
	if (fd < 0)
		return -errno;
	char when[48];
	const int length = snprintf(when, sizeof(when), "hora=%lld\n", (long long)time(NULL));
	const int ok = write(fd, s_page, (size_t)size) == size && write(fd, when, (size_t)length) == length;
	fsync(fd);
	close(fd);
	if (!ok)
		return -EIO;
	return rename(PENDING_PART, PENDING_FILE) == 0 ? 0 : -errno;
}

typedef int32_t (*LaunchFn)(const char* title_id, const char* argv[], LncAppParam* param);
typedef int32_t (*StartFn)(void);

// GoldHEN's own system call (GoldHEN_Plugins_SDK: number 500, by way of 0): 0 its version, 2 this process out of its sandbox.
static int64_t Goldhen(uint64_t what, void* data)
{
	register uint64_t rax __asm__("rax") = 0;
	register uint64_t rdi __asm__("rdi") = 500;
	register uint64_t rsi __asm__("rsi") = what;
	register uint64_t rdx __asm__("rdx") = (uint64_t)(uintptr_t)data;
	uint8_t failed;
	__asm__ volatile("syscall\n\tsetc %[failed]"
					 : "+r"(rax), "+r"(rdi), "+r"(rsi), "+r"(rdx), [failed] "=q"(failed)
					 :
					 : "rcx", "r8", "r9", "r10", "r11", "memory", "cc");
	return failed ? -(int64_t)rax : (int64_t)rax;
}

static int AskGoldhen(void)
{
	struct sigaction ignore;
	memset(&ignore, 0, sizeof(ignore));
	ignore.sa_handler = SIG_IGN;
	sigaction(SIGSYS, &ignore, NULL); // without GoldHEN there is no such call
	const int64_t version = Goldhen(0, NULL);
	Log("GoldHEN: version %#llx\n", (unsigned long long)version);
	if (version <= 0)
		return 0;
	static uint8_t before[128]; // struct jailbreak_backup is 72 bytes
	const int64_t result = Goldhen(2, before);
	Log("GoldHEN: permiso %lld\n", (long long)result);
	return result == 0;
}

int main(void)
{
	mkdir("/data/ForjaSX2", 0777);
	mkdir(FOLDER, 0777);
	struct stat info;
	const int fresh = stat(LOG_FILE, &info) == 0 && info.st_size > 64 * 1024;
	s_log = open(LOG_FILE, O_WRONLY | O_CREAT | O_APPEND | (fresh ? O_TRUNC : 0), 0666);
	Log("\n== acceso directo, hora %lld\n", (long long)time(NULL));
	sceSysmoduleLoadModuleInternal(ORBIS_SYSMODULE_INTERNAL_SYSTEM_SERVICE);
	sceSysmoduleLoadModuleInternal(ORBIS_SYSMODULE_INTERNAL_USER_SERVICE);

	const int size = ReadPage();
	if (size < 0)
	{
		Log("%s: %d\n", PAGE_FILE, size);
		Notice("danado", "Este acceso directo está dañado. Bórralo y vuelve a crearlo en Forja SX2.");
		return End(1);
	}
	int length = 0;
	const char* const game = Value("juego", &length);
	Log("juego %.*s\n", length, game ? game : "");
	const int left = WritePending(size);
	Log("pedido para Forja: %d\n", left);

	int32_t user = -1;
	sceUserServiceInitialize(NULL);
	if (sceUserServiceGetForegroundUser(&user) != 0)
		sceUserServiceGetInitialUser(&user);
	LncAppParam param; // the same fields Itemzflow (LightningMods) fills to open a game
	memset(&param, 0, sizeof(param));
	param.size = sizeof(param);
	param.user_id = (uint32_t)user;
	param.LaunchAppCheck_flag = LaunchApp_SkipSystemUpdate;

	const int32_t module = (int32_t)sceKernelLoadStartModule("/system/common/lib/libSceSystemService.sprx", 0, NULL, 0, NULL, NULL);
	void* address = NULL;
	const int32_t found = module < 0 ? module : sceKernelDlsym(module, "sceLncUtilLaunchApp", &address);
	Log("libSceSystemService %#x, sceLncUtilLaunchApp %#x %s\n", (unsigned)module, (unsigned)found, address ? "si" : "no");
	int32_t result = -1;
	if (address)
	{
		void* start = NULL;
		if (sceKernelDlsym(module, "sceLncUtilInitialize", &start) == 0 && start)
			Log("sceLncUtilInitialize: %#x\n", (unsigned)((StartFn)start)());
		const LaunchFn launch = (LaunchFn)address;
		result = launch(FORJA, NULL, &param);
		Log("abrir %s: %#x\n", FORJA, (unsigned)result);
		if (result < 0 && AskGoldhen())
		{
			result = launch(FORJA, NULL, &param);
			Log("abrir %s con permiso: %#x\n", FORJA, (unsigned)result);
		}
	}
	if (result < 0)
	{
		Notice(left == 0 ? "abrir" : "danado", left == 0 ? "Abre Forja SX2: el juego empieza solo." : "No se pudo abrir el juego. Ábrelo desde Forja SX2.");
		return End(1);
	}
	// Forja takes the page as it starts. The system usually closes this program before that.
	for (int waited = 0; waited < 15000; waited += 250)
	{
		if (stat(PENDING_FILE, &info) != 0)
		{
			Log("Forja ya tomo el pedido (%d ms)\n", waited);
			return End(0);
		}
		sceKernelUsleep(250 * 1000);
	}
	Log("Forja no ha tomado el pedido en 15 s\n");
	return End(0);
}
