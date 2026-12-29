// Crash diagnostics for PS4 test builds.
//
// PS4 coredumps are encrypted and klog is shared with other tools, so the app reports its own
// crashes: a constructor that runs before all others (priority 101) starts
// /data/ForjaSX2/boot-trace.log and installs a handler for fatal signals that appends the
// signal, fault address, registers and the code addresses found on the stack to
// /data/ForjaSX2/crash.log. Addresses are printed relative to the start of .text, i.e. as ELF
// virtual addresses: symbolize with `llvm-symbolizer --obj=<elf> 0x...`.
//
// Handlers installed later (Dolphin's fastmem handler) chain to this one for faults they don't
// handle.

#include <fcntl.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include <cxxabi.h>
#include <exception>
#include <typeinfo>

extern "C" char __text_start[];  // defined by the OpenOrbis link.x at the start of .text

// Forja SX2 (compilation 131): the guardian's mark. main.cpp sets the path when a game starts; a session that ends badly (a signal
// here, an EE exception in HostVM.cpp, a hang in main.cpp's HangWatch) leaves the file, and the game's next start reads it.
extern "C" void forja_guard_mark(const char* reason);
// Forja SX2 (2026-12-22): the lab channel's (ps4/vm/ForjaLaboratorio.h): after the crash is written down, the app starts again so
// the next test goes on alone. Null in every other build and without the lab's folder.
extern "C" {
void (*g_forja_crash_relaunch)() = nullptr;
}

namespace {

// FreeBSD values (the PS4 kernel's); the OpenOrbis musl headers may carry Linux ones.
constexpr int kSigIll = 4, kSigAbrt = 6, kSigFpe = 8, kSigBus = 10, kSigSegv = 11;
constexpr int kSaSiginfo = 0x40;
constexpr int kMcontextOffset = 0x40;  // measured on hardware
// Registers in FreeBSD mcontext order (after mc_onstack).
constexpr const char* kRegNames[] = {"rdi", "rsi", "rdx", "rcx", "r8",  "r9",  "rax", "rbx",
                                     "rbp", "r10", "r11", "r12", "r13", "r14", "r15"};
constexpr int kRipIndex = 20, kRspIndex = 23;
constexpr uintptr_t kTextWindow = 0x4000000;  // 64 MiB covers the eboot's code

int g_traceFd = -1;

// Opened on first use: the heap may log before this file's constructor runs.
int traceFd() {
    if (g_traceFd < 0) {
        mkdir("/data/ForjaSX2", 0777);
        // A game start (launch.txt from the XMB) writes boot-trace.log; the XMB writes
        // xmb-trace.log, so restarting into the XMB keeps the last game's trace.
        struct stat st;
        const bool game = stat("/data/ForjaSX2/launch.txt", &st) == 0;
        g_traceFd = open(game ? "/data/ForjaSX2/boot-trace.log" : "/data/ForjaSX2/xmb-trace.log",
                         O_WRONLY | O_CREAT | O_TRUNC, 0666);
    }
    return g_traceFd;
}

void writeAll(int fd, const char* text) {
    size_t length = strlen(text);
    while (length > 0) {
        ssize_t written = write(fd, text, length);
        if (written <= 0)
            return;
        text += written;
        length -= static_cast<size_t>(written);
    }
}

__attribute__((format(printf, 2, 3))) void writeFormat(int fd, const char* fmt, ...) {
    char line[256];
    va_list args;
    va_start(args, fmt);
    vsnprintf(line, sizeof(line), fmt, args);
    va_end(args);
    writeAll(fd, line);
}

bool isCode(uint64_t address) {
    const uintptr_t base = reinterpret_cast<uintptr_t>(__text_start);
    return address >= base && address < base + kTextWindow;
}

uint64_t toElf(uint64_t address) { return address - reinterpret_cast<uintptr_t>(__text_start); }

void setHandler(int sig, void (*handler)(int, siginfo_t*, void*), int flags) {
    struct sigaction action;
    memset(&action, 0, sizeof(action));
    // The handler union is the first member; its member names differ between headers.
    memcpy(&action, &handler, sizeof(handler));
    action.sa_flags = flags;
    sigemptyset(&action.sa_mask);
    sigaction(sig, &action, nullptr);
}

void crashHandler(int sig, siginfo_t* info, void* context) {
    static volatile int s_depth = 0;
    const int depth = s_depth;
    s_depth = depth + 1;
    if (depth > 0)
        return;  // crashed while reporting: give up
    forja_guard_mark("signal");

    const int fd = open("/data/ForjaSX2/crash.log", O_WRONLY | O_CREAT | O_APPEND, 0666);
    if (fd >= 0) {
        const auto* regs = reinterpret_cast<const uint64_t*>(static_cast<char*>(context) + kMcontextOffset);
        const uint64_t rip = regs[kRipIndex];
        const uint64_t rsp = regs[kRspIndex];
        const uint64_t address = *reinterpret_cast<const uint64_t*>(reinterpret_cast<char*>(info) + 24);
        writeFormat(fd, "\n=== signal %d (code %d), fault address 0x%llx\n", sig,
                    *reinterpret_cast<const int*>(reinterpret_cast<char*>(info) + 8),
                    static_cast<unsigned long long>(address));
        writeFormat(fd, "rip 0x%llx%s elf 0x%llx, rsp 0x%llx, text at %p\n",
                    static_cast<unsigned long long>(rip), isCode(rip) ? "" : " (not eboot code)",
                    static_cast<unsigned long long>(toElf(rip)), static_cast<unsigned long long>(rsp),
                    static_cast<void*>(__text_start));
        for (int i = 0; i < 15; i++)
            writeFormat(fd, "%s 0x%llx%s", kRegNames[i], static_cast<unsigned long long>(regs[1 + i]),
                        i % 4 == 3 ? "\n" : "  ");
        // PS4 stack bounds are not available in this signal handler. Scanning
        // arbitrary words from RSP can cross the guard page and replace the
        // original fault with a second SIGSEGV, hiding its real RIP.
        writeAll(fd, "\nstack scan skipped (bounds unavailable)\n");
        close(fd);
    }
    if (traceFd() >= 0)
        writeAll(traceFd(), "crashed (see crash.log)\n");
    if (g_forja_crash_relaunch)
        g_forja_crash_relaunch();

    // Back to the default action: returning re-executes the faulting instruction, which now
    // ends the process with the system's crash report.
    setHandler(sig, nullptr, 0);
    s_depth = 0;
}

// std::terminate (e.g. an uncaught exception): record what was thrown, then abort as usual.
[[noreturn]] void terminateHandler() {
    char message[512] = "std::terminate called";
    if (const std::type_info* type = abi::__cxa_current_exception_type()) {
        int status = 0;
        // Type only: Dolphin builds with -fno-exceptions, so what() can't be fetched here.
        char* name = abi::__cxa_demangle(type->name(), nullptr, nullptr, &status);
        snprintf(message, sizeof(message), "uncaught exception %s", name ? name : type->name());
    }
#if defined(__cpp_exceptions)
    // Forja SX2 (compilation 59): what() too, which says which call failed and why ("thread constructor failed: Resource
    // temporarily unavailable"); the type alone, std::system_error, was all the crashes of 2026-10-18 and 19 said.
    if (std::exception_ptr current = std::current_exception()) {
        try {
            std::rethrow_exception(current);
        } catch (const std::exception& e) {
            const size_t used = strlen(message);
            snprintf(message + used, sizeof(message) - used, ": %s", e.what());
        } catch (...) {
        }
    }
#endif
    const int fd = open("/data/ForjaSX2/crash.log", O_WRONLY | O_CREAT | O_APPEND, 0666);
    if (fd >= 0) {
        const time_t now = time(nullptr);
        writeFormat(fd, "\n=== %s (time %lld)\n", message, static_cast<long long>(now));
        // Who threw it: the return addresses in the eboot along the frame pointers (ELF addresses, as the signal's rip), so
        // vm_boot_cNN.sym names the function. Each step must go up the stack by less than 1 MiB, or the walk stops.
        uintptr_t frame = reinterpret_cast<uintptr_t>(__builtin_frame_address(0));
        writeAll(fd, "callers:");
        for (int depth = 0; depth < 24 && frame && (frame & 7) == 0; depth++) {
            const uintptr_t next = reinterpret_cast<const uintptr_t*>(frame)[0];
            const uintptr_t ret = reinterpret_cast<const uintptr_t*>(frame)[1];
            if (isCode(ret))
                writeFormat(fd, " 0x%llx", static_cast<unsigned long long>(toElf(ret)));
            if (next <= frame || next - frame > 1024 * 1024)
                break;
            frame = next;
        }
        writeAll(fd, "\n");
        close(fd);
    }
    if (traceFd() >= 0)
        writeFormat(traceFd(), "%s\n", message);
    abort();
}

__attribute__((constructor(101))) void earlyInit() {
    if (traceFd() >= 0)
        writeFormat(traceFd(), "static init (text at %p)\n", static_cast<void*>(__text_start));
    std::set_terminate(terminateHandler);
    const int signals[] = {kSigIll, kSigAbrt, kSigFpe, kSigBus, kSigSegv};
    for (int sig : signals)
        setHandler(sig, crashHandler, kSaSiginfo);
}

}  // namespace

// Appends "<what>: callers 0x.. 0x.." to the boot trace: code addresses found on the calling
// thread's stack (ELF addresses, symbolize like crash.log). A cheap "who calls this" without
// frame pointers; may include stale return addresses.
extern "C" void ps4_boot_trace(const char* stage);
extern "C" __attribute__((noinline)) void ps4_trace_callers(const char* what) {
    // Read from the stack pointer itself: walking past a local variable is undefined behaviour
    // the optimizer is free to drop (an earlier version printed nothing).
    const uint64_t* stack;
    asm volatile("mov %%rsp, %0" : "=r"(stack));
    char line[320];
    int len = snprintf(line, sizeof(line), "%s: callers", what);
    int found = 0;
    for (int i = 0; i < 512 && found < 10 && len < 280; i++) {
        if (isCode(stack[i])) {
            len += snprintf(line + len, sizeof(line) - len, " 0x%llx",
                            static_cast<unsigned long long>(toElf(stack[i])));
            found++;
        }
    }
    ps4_boot_trace(line);
}

// Appends a line to /data/ForjaSX2/boot-trace.log (startup milestones), prefixed with the
// seconds since the first trace line.
extern "C" void ps4_boot_trace(const char* stage) {
    const int fd = traceFd();
    if (fd < 0)
        return;
    static timespec s_start;
    static bool s_started = false;
    timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    if (!s_started) {
        s_start = now;
        s_started = true;
    }
    const double seconds = static_cast<double>(now.tv_sec - s_start.tv_sec) +
                           static_cast<double>(now.tv_nsec - s_start.tv_nsec) / 1e9;
    // One write per line, so lines from different threads don't interleave.
    // Room for the monitor's long lines; a cut line still ends with its newline (a truncated
    // monitor line used to run into the next one).
    char line[2048];
    const size_t length = strlen(stage);
    const bool newline = length == 0 || stage[length - 1] != '\n';
    const int written =
        snprintf(line, sizeof(line), "[%8.3f] %s%s", seconds, stage, newline ? "\n" : "");
    if (written >= static_cast<int>(sizeof(line)))
        line[sizeof(line) - 2] = '\n';
    writeAll(fd, line);
}

// Forja SX2 (compilation 131): only open, write and close, so the signal handler can call it.
extern "C" {
char g_forja_guard_mark[160] = "";
// 446 in the app: " c<build>", filled once by main(). A bad end of the build before says nothing of this one's improvements.
char g_forja_guard_build[16] = "";
// 572 in the app: " (passes)" once "A/B por pasadas" came on by itself in this game (HostVM.cpp): only then it's one of the guardian's suspects.
char g_forja_guard_note[16] = "";

void forja_guard_mark(const char* reason) {
    if (!g_forja_guard_mark[0])
        return;
    const int fd = open(g_forja_guard_mark, O_WRONLY | O_CREAT | O_TRUNC, 0666);
    if (fd < 0)
        return;
    const char* const parts[3] = {reason, g_forja_guard_note, g_forja_guard_build};
    for (const char* text : parts) {
        size_t length = strlen(text);
        while (length > 0) {
            const ssize_t written = write(fd, text, length);
            if (written <= 0)
                break;
            text += written;
            length -= static_cast<size_t>(written);
        }
    }
    close(fd);
}
}
