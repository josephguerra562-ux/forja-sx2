// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#include "SPU2/spu2.h"
#include "ForjaParejo.h" // 541 in the app
#include "SPU2/defs.h"
#include "SPU2/Debug.h"
#include "SPU2/Dma.h"
#include "SPU2/ForjaVoz.h" // 710 in the app
#include "SPU2/regs.h"
#include "Host/AudioStream.h"
#include "Host.h"
#include "GS/GSCapture.h"
#include "MTGS.h"
#include "R3000A.h"
#include "VMManager.h"

#include "common/Error.h"
#include "common/Timer.h"

#include "ps4/core/ThreadAffinityPS4.h"
#include "ForjaIopThread.h" // 336 in the app, "IOP en paralelo"
#include "ps4/core/ThreadCPUMetricsPS4.h" // compilation 123

#include "fmt/format.h"

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstring>
#include <emmintrin.h>
#include <mutex>
#include <thread>
#include <sched.h>
#include <unistd.h>

extern void ProbeLog(const char* format, ...);

const StereoOut32 StereoOut32::Empty(0, 0);

namespace SPU2
{
	static void CreateOutputStream();
	static void UpdateSampleRate();
	static float GetNominalRate();
	static void InternalReset(bool psxmode);
} // namespace SPU2

u64 lClocks = 0;

static bool s_audio_capture_active = false;
static bool s_psxmode = false;
static bool s_output_muted = false;

// Forja SX2: stopped SPU2 voices are replayed in batches (Mixer.cpp, MixCoreVoices); they are brought up to date before
// anything reads or writes the SPU2's registers, and dropped on a reset or a loaded savestate.
extern void (*g_forja_spu2_catch_up)();
extern void ForjaSPU2ClearPending();
extern u32 g_forja_spu2_pending[2][24];
extern void (*g_forja_spu2_catch_up_voice)(uint core, uint voice); // 711 in the app
extern void ForjaReverbLoaded(); // Reverb.cpp
extern void ForjaIrqDmaLoaded(); // spu2sys.cpp

// Forja SX2 (147 in the app): the mixing thread's mark (SetIrqCall, spu2sys.cpp), the IRQs it handed over, and the horizon's counters
// for the 5 s line (the horizon itself: below, before ForjaSPU2Sync).
// The mark stays in this file: an "extern thread_local" read from another file makes clang call a TLS init function (_ZTH...) that
// the PS4's FSELF builder cannot resolve (the 147's first build, 2026-11-19: "missing module for symbol _ZTH26g_forja_spu2_on_mix_thread").
static thread_local bool s_forja_spu2_on_mix_thread = false;
bool ForjaSPU2OnMixThread()
{
	return s_forja_spu2_on_mix_thread;
}
std::atomic<u32> g_forja_spu2_irq_missed{0};
int g_forja_mix_irq = 2; // defs.h (712 in the app)
namespace
{
	u64 s_forja_spu2_horizon_queued = 0, s_forja_spu2_horizon_calcs = 0;
	u32 s_forja_spu2_irq_late = 0;
	int s_forja_aviso_modo = -1; // 712 in the app. 0: off, 1: on, 2: compared
	u64 s_forja_aviso_sin = 0, s_forja_aviso_con = 0; // horizons from the notes, and with the queue mixed
	u32 s_forja_aviso_malas = 0;
	u32 s_forja_spu2_batch_exact = 0; // 294 in the app: ticks that went back to one sample (an SPU2 IRQ armed)
} // namespace

// 294 in the app: "Sonido en tandas" ([Forja] SonidoEnTandas, pcsx2/IopCounters.cpp) for every game. While a core has its IRQ armed,
// the SPU2's tick goes back to every sample, so a voice that reaches IRQA raises it on time, as without the batches; with none armed
// (Shadow of the Colossus, Bully: irq_armed_pct 0) it ticks every `batch` samples. EE thread only (the IOP runs on it).
int ForjaSPU2TickSamples(int batch)
{
	if (batch > 1 && (Cores[0].IRQEnable || Cores[1].IRQEnable))
	{
		s_forja_spu2_batch_exact++;
		return 1;
	}
	return batch;
}

// Forja SX2 (compilation 32): the SPU2 mix on a thread of its own, on the audio core (nucleos.txt AUDIO=).
// The mix took 8 to 14 % of the EE thread in every game (2026-10-16: the voices, the cores' mix and reverb, the output), and
// the EE thread is what limits God of War II's movies and Tales of the Abyss. The game cannot see a sample's mix until it next
// touches the SPU2: it reads or writes a register (SPU2read/SPU2write, after their TimeUpdate), a DMA writes or reads SPU2
// memory, a voice is keyed on or off, a savestate is taken. So the EE thread reads the sample's input (the ADMA stream: its
// requests and interrupts are timing the game sees), queues the rest, and goes on; this thread mixes the queue. Before any of
// those, ForjaSPU2Sync() mixes whatever is still queued right there on the EE thread: the EE thread never waits for this thread
// to wake up (on the PS4, waking a thread cost more than the work: see ForjaAudioThread above), at most for the one sample it is
// in the middle of. While an IRQ address is armed (a voice, the reverb or the output reaching it raises the IOP's interrupt at
// that very sample) and in CDDA mode, every sample is mixed on the EE thread, as before. /data/ForjaSX2/vm-spu2-mismo-hilo
// keeps every sample on the EE thread.
namespace
{
	struct ForjaSPU2Sample
	{
		StereoOut32 in0, in1;
		u32 cycles;
		u16 outpos;
		bool armada; // an IRQ was armed
	};
	constexpr u32 FORJA_SPU2_RING = 4096; // 85 ms of samples
	std::array<ForjaSPU2Sample, FORJA_SPU2_RING> s_forja_spu2_ring;
	std::atomic<u32> s_forja_spu2_head{0}; // the next sample to queue: written by the EE thread
	std::atomic<u32> s_forja_spu2_tail{0}; // the next sample to mix: written while holding s_forja_spu2_mixing
	std::atomic<bool> s_forja_spu2_mixing{false}; // whoever mixes queued samples holds it
	std::atomic<bool> s_forja_spu2_ee_wants{false}; // the EE thread is waiting for it: the thread stops after its sample
	int s_forja_spu2_threaded = -1; // read from the marker at the first sample
	bool s_forja_spu2_thread_started = false;
	// For the heartbeat line (EE thread, but s_forja_spu2_thread_mixed).
	u64 s_forja_spu2_queued = 0, s_forja_spu2_direct = 0, s_forja_spu2_direct_irq = 0, s_forja_spu2_stolen = 0;
	u64 s_forja_spu2_syncs = 0, s_forja_spu2_sync_ticks = 0;
	u64 s_forja_spu2_reads_free = 0, s_forja_spu2_reads_mixed = 0; // compilation 35: SPU2read with and without the catch-up
	u64 s_forja_notas_tomadas = 0, s_forja_notas_dadas = 0, s_forja_notas_malas = 0; // 710: voices noted down, positions told by them, and wrong ones
	std::atomic<u64> s_forja_spu2_thread_mixed{0};

	// 711 in the app, "Registros en su sitio": a register written does not wait for the mix any more. Each write (a voice's volume, pitch,
	// envelope, addresses, key on or off, the cores' volumes and gates) made the EE thread mix the samples queued, so that the new value
	// came right after them: 4 to 7 % of it in ten games (2027-01-01: Black 67 ms a second, God of War II 64, Need for Speed 48). Now it goes in a queue of its
	// own with the sample it comes before, and whoever mixes writes it when it gets there: the sound is the same, sample by sample (Battlefield 2, Bully
	// and Need for Speed on the PC, against the mix on one thread: 1.9 million samples). What only the EE thread looks at (TSA, the keys until the next sample, the input's volume) is written at once.
	// /data/ForjaSX2/vm-spu2-registros-no: off.
	struct ForjaEscrito
	{
		u32 muestra; // the sample it comes before
		u32 que; // the register, or kTecla + 2 for core 1 + 1 for a key on
		u32 valor;
	};
	constexpr u32 FORJA_SPU2_ESCRITOS = 4096, kTecla = 0x8000;
	std::array<ForjaEscrito, FORJA_SPU2_ESCRITOS> s_forja_escritos;
	std::atomic<u32> s_forja_escritos_head{0}; // the EE thread's
	std::atomic<u32> s_forja_escritos_tail{0}; // written while holding s_forja_spu2_mixing
	u32 s_forja_teclas = 0; // just after the last key in the queue
	int s_forja_escritos_modo = -1;
	u64 s_forja_escritos_luego = 0, s_forja_escritos_directo = 0;

	// What made the EE thread mix, for the log.
	enum ForjaCausa : int { kOtra, kEntrada, kDmaEscribe, kDmaLee, kLeeNax, kLee, kEscribe, kTeclas, kAlarma, kLlena, kCausas };
	constexpr const char* kCausaNombre[kCausas] = {"other", "input", "dma_write", "dma_read", "nax", "read", "write", "keys", "irq", "full"};
	int s_forja_causa = kOtra;
	u64 s_forja_causa_veces[kCausas] = {}, s_forja_causa_muestras[kCausas] = {};
	u32 s_forja_causa_reg[2][0x400] = {}, s_forja_causa_mem = 0; // the samples by register: read, written

	bool ForjaEscritosVacia()
	{
		return s_forja_escritos_tail.load(std::memory_order_acquire) == s_forja_escritos_head.load(std::memory_order_relaxed);
	}

	// Holding s_forja_spu2_mixing, with the samples before `muestra` mixed.
	void ForjaEscritosHasta(u32 muestra)
	{
		u32 tail = s_forja_escritos_tail.load(std::memory_order_relaxed);
		const u32 head = s_forja_escritos_head.load(std::memory_order_acquire);
		if (tail == head)
			return;
		for (; tail != head; tail++)
		{
			const ForjaEscrito& e = s_forja_escritos[tail % FORJA_SPU2_ESCRITOS];
			if (static_cast<s32>(e.muestra - muestra) > 0)
				break;
			// A stopped voice may owe samples (Mixer.cpp): with its registers as they were.
			if (e.que >= kTecla)
			{
				const int core = (e.que >> 1) & 1;
				if (g_forja_spu2_catch_up)
					g_forja_spu2_catch_up();
				if (e.que & 1)
					StartVoices(core, e.valor);
				else
					StopVoices(core, e.valor);
				continue;
			}
			const u32 omem = e.que & 0x3ff;
			if (e.que >= 0x760 || (omem >= REG_S_VMIXL && omem <= REG_P_MMIX)) // gates and volumes: nothing of the voices' way
				;
			else if (omem < 0x180 || (omem >= 0x1c0 && omem < 0x1c0 + 24 * 12))
			{
				if (g_forja_spu2_catch_up_voice)
					g_forja_spu2_catch_up_voice(e.que >> 10, omem < 0x180 ? omem >> 4 : (omem - 0x1c0) / 12);
			}
			else if (g_forja_spu2_catch_up)
				g_forja_spu2_catch_up();
			SPU2_FastWrite(e.que, static_cast<u16>(e.valor));
		}
		s_forja_escritos_tail.store(tail, std::memory_order_release);
	}
	u32 s_forja_spu2_log_counter = 0;
	Common::Timer::Value s_forja_spu2_log_start = 0;

	void ForjaSPU2Thread()
	{
		s_forja_spu2_on_mix_thread = true; // 147 in the app: SetIrqCall (spu2sys.cpp) hands an IRQ from here to the EE thread
		PS4ThreadAffinity::PinCurrentThread("Audio", 5);
		// Between bursts of samples it keeps looking for ~50 us, then naps 0.2 ms at a time, and 2 ms at a time once nothing
		// came for 0.1 s (a pause, the library): being late costs nothing but the EE thread mixing those samples itself.
		// 147 in the app: ~1 ms of looking, not 50 us. The samples come in bursts (a TimeUpdate every few samples); after 50 us it napped
		// and the EE thread mixed what came meanwhile itself: in God of War II's fights 25 % of the mix and 52 ms of the EE thread a
		// second in ~4,000 syncs, in Need for Speed up to 50 %. The audio core is this thread's alone (nucleos.txt AUDIO=).
		const Common::Timer::Value spin_ticks = Common::Timer::ConvertNanosecondsToValue(1000000.0);
		const Common::Timer::Value yield_ticks = Common::Timer::ConvertNanosecondsToValue(50000.0);
		const Common::Timer::Value long_idle_ticks = Common::Timer::ConvertMillisecondsToValue(100.0);
		Common::Timer::Value idle_since = 0;
		u32 idle_checks = 0;
		for (;;)
		{
			PS4ThreadCPUMetrics::Sample(PS4ThreadCPUMetrics::Role::Audio); // compilation 123: its CPU time for the "Threads" line
			const u32 head = s_forja_spu2_head.load(std::memory_order_acquire);
			if ((s_forja_spu2_tail.load(std::memory_order_relaxed) == head &&
					s_forja_escritos_tail.load(std::memory_order_relaxed) == s_forja_escritos_head.load(std::memory_order_relaxed)) ||
				s_forja_spu2_ee_wants.load(std::memory_order_relaxed))
			{
				if (idle_checks++ == 0)
					idle_since = Common::Timer::GetCurrentValue();
				else if ((idle_checks & 63) == 0)
				{
					const Common::Timer::Value idle = Common::Timer::GetCurrentValue() - idle_since;
					if (idle > spin_ticks)
					{
						// This thread lives on from game to game: each game's profile can put it on another core.
						PS4ThreadAffinity::RepinIfPlanChanged("Audio", 5);
						usleep(idle > long_idle_ticks ? 2000 : 200);
						continue;
					}
					// 147 in the app: past the old 50 us it keeps looking, but gives its turn away at each look: the audio write thread
					// (AudioStreamPS4.cpp) is on the same core and must not wait for this one.
					if (idle > yield_ticks)
						sched_yield();
				}
				_mm_pause();
				continue;
			}
			idle_checks = 0;
			if (s_forja_spu2_mixing.exchange(true, std::memory_order_acquire))
			{
				_mm_pause();
				continue;
			}
			// Compilation 33: head and tail again, now holding the lock. The EE thread can mix the whole queue between the
			// look above and the lock (ForjaSPU2Sync); with the old head this thread then mixed up to 64 stale ring entries and
			// left tail past head, and the EE thread's next sync mixed ~4 billion "samples" (God of War II froze within a
			// minute of fighting, 2026-10-16: the EE thread at 100 % in the mix, no vsync for 8 s).
			const u32 head_now = s_forja_spu2_head.load(std::memory_order_acquire);
			u32 tail = s_forja_spu2_tail.load(std::memory_order_relaxed);
			u32 mixed = 0;
			while (tail != head_now && mixed < 64 && !s_forja_spu2_ee_wants.load(std::memory_order_relaxed))
			{
				ForjaEscritosHasta(tail); // 711 in the app
				const ForjaSPU2Sample& sample = s_forja_spu2_ring[tail % FORJA_SPU2_RING];
				g_forja_mix_irq = !sample.armada ? 0 : s_forja_aviso_modo == 1 ? 1 : 2; // 712 in the app
				ForjaSPU2MixBack(sample.in0, sample.in1, sample.outpos, sample.cycles);
				tail++;
				mixed++;
			}
			ForjaEscritosHasta(tail);
			s_forja_spu2_tail.store(tail, std::memory_order_release);
			s_forja_spu2_mixing.store(false, std::memory_order_release);
			s_forja_spu2_thread_mixed.fetch_add(mixed, std::memory_order_relaxed);
		}
	}

	// Every ~5 s of the game's audio: where its samples were mixed and what keeping up cost the EE thread.
	void ForjaSPU2LogMaybe()
	{
		if (++s_forja_spu2_log_counter < 48000 * 5)
			return;
		s_forja_spu2_log_counter = 0;
		const Common::Timer::Value now = Common::Timer::GetCurrentValue();
		const double seconds = s_forja_spu2_log_start ? Common::Timer::ConvertValueToSeconds(now - s_forja_spu2_log_start) : 0.0;
		s_forja_spu2_log_start = now;
		const u64 thread_mixed = s_forja_spu2_thread_mixed.exchange(0, std::memory_order_relaxed);
		const double total = static_cast<double>(s_forja_spu2_queued + s_forja_spu2_direct);
		if (seconds > 0.0 && total > 0.0)
			ProbeLog("Audio SPU2 thread: on=%d mixed_by_thread_pct=%.1f by_EE_at_sync_pct=%.1f by_EE_direct_pct=%.1f "
					 "(irq_armed_pct=%.1f) syncs_per_second=%.0f EE_sync_ms_per_second=%.1f reads_free_per_second=%.0f "
					 "reads_mixed_per_second=%.0f irq_horizon_pct=%.1f horizon_calcs_per_second=%.0f irq_late=%u batch_exact_ticks=%u "
					 "positions_per_second=%.0f notes_per_second=%.0f wrong=%llu\n",
				s_forja_spu2_threaded, thread_mixed * 100.0 / total, s_forja_spu2_stolen * 100.0 / total,
				s_forja_spu2_direct * 100.0 / total, s_forja_spu2_direct_irq * 100.0 / total, s_forja_spu2_syncs / seconds,
				Common::Timer::ConvertValueToMilliseconds(s_forja_spu2_sync_ticks) / seconds, s_forja_spu2_reads_free / seconds,
				s_forja_spu2_reads_mixed / seconds, s_forja_spu2_horizon_queued * 100.0 / total, s_forja_spu2_horizon_calcs / seconds,
				s_forja_spu2_irq_late, s_forja_spu2_batch_exact, s_forja_notas_dadas / seconds, s_forja_notas_tomadas / seconds,
				static_cast<unsigned long long>(s_forja_notas_malas));
		s_forja_notas_dadas = s_forja_notas_tomadas = 0;
		if (seconds > 0.0)
		{
			std::string causas;
			for (int i = 0; i < kCausas; i++)
				if (s_forja_causa_muestras[i])
					causas += fmt::format(" {}={:.0f}/{:.0f}", kCausaNombre[i], s_forja_causa_muestras[i] / seconds, s_forja_causa_veces[i] / seconds);
			for (int w = 0; w < 2; w++)
			{
				causas += w ? "; written:" : "; read:";
				for (int i = 0; i < 6; i++)
				{
					u32* const peor = std::max_element(std::begin(s_forja_causa_reg[w]), std::end(s_forja_causa_reg[w]));
					if (!*peor)
						break;
					causas += fmt::format(" {:03x}={:.0f}", (peor - s_forja_causa_reg[w]) * 2, *peor / seconds);
					*peor = 0;
				}
			}
			ProbeLog("Audio SPU2 registers (711 in the app): on=%d queued_per_second=%.0f at_once_per_second=%.0f; the EE mixed (samples/times per second):%s\n",
				s_forja_escritos_modo, s_forja_escritos_luego / seconds, s_forja_escritos_directo / seconds, causas.c_str());
			if (s_forja_aviso_sin || s_forja_aviso_con)
				ProbeLog("Audio SPU2 IRQs (712 in the app): on=%d horizons_from_notes_per_second=%.0f with_the_mix_per_second=%.0f wrong=%u\n", s_forja_aviso_modo,
					s_forja_aviso_sin / seconds, s_forja_aviso_con / seconds, s_forja_aviso_malas);
		}
		s_forja_aviso_sin = s_forja_aviso_con = 0;
		s_forja_escritos_luego = s_forja_escritos_directo = 0;
		std::memset(s_forja_causa_veces, 0, sizeof(s_forja_causa_veces));
		std::memset(s_forja_causa_muestras, 0, sizeof(s_forja_causa_muestras));
		std::memset(s_forja_causa_reg, 0, sizeof(s_forja_causa_reg));
		s_forja_spu2_batch_exact = 0;
		s_forja_spu2_queued = s_forja_spu2_direct = s_forja_spu2_direct_irq = s_forja_spu2_stolen = 0;
		s_forja_spu2_syncs = s_forja_spu2_sync_ticks = 0;
		s_forja_spu2_reads_free = s_forja_spu2_reads_mixed = 0;
		s_forja_spu2_horizon_queued = s_forja_spu2_horizon_calcs = 0;
	}
} // namespace

// Forja SX2 (147 in the app): "Sonido fuera del EE". While a core's IRQ is armed every sample used to be mixed on the EE thread so the IRQ
// fires at its very sample (GTA San Andreas, 2026-11-19: 100 % of its samples, the mix 8.5 % of the EE thread and 12 % with the reverb and
// the envelopes). A voice only moves straight on from NextA, or jumps to its loop start (LoopStartA, its current block's start when that
// block has the loop start mark, or a block further on, which is on the straight line anyway). So before it checks IRQA it takes at least
// k steps: IRQA - NextA straight on, or 1 + (IRQA - LoopStartA), or 1 + (IRQA - its block's start), with the wrap of the memory; and 0 when
// IRQA is its block's start (UpdateBlockHeader checks it every sample). A sample takes one step, two when it crosses into another block
// (once in 7 samples at most): in s samples, s + (s+6)/7 steps at most. The voices' samples before that, minus 2, go to the mixing
// thread; an output area write (voices 1 and 3, the cores' dry and wet outputs, the external input: 16 areas at base + OutPos) is known
// per sample, and the reverb's area with an IRQ in it keeps the EE thread mixing. herramientas/simulaciones/simular_sonido_horizonte.py
// copies DecodeSamples, IncrementNextA, the loops, UpdatePitch and ConsumeSamples: 12,000 random cases, 4,370 with an IRQ, the horizon
// never past it (6,000 of them without the margin). Anything that changes the voices or the IRQ (a register write, a DMA, a key on or
// off, a savestate) computes it again; an IRQ the thread would raise anyway goes to the EE thread (SetIrqCall) and is logged.
namespace
{
	bool s_forja_spu2_horizon_dirty = true;
	u32 s_forja_spu2_horizon_end = 0; // the first sample (Cycles) that might reach IRQA
	int s_forja_spu2_horizon_on = -1; // /data/ForjaSX2/vm-spu2-alarma-exacta keeps the old way (every sample on the EE thread)

	bool ForjaSPU2CoreCanRaise(int i)
	{
		return Cores[i].IRQEnable && !(Spdif.Info & (4 << i)); // SetIrqCall's own condition
	}

	// The samples from now on that cannot reach an armed IRQA. donde(core, voice, next, loop): where the voice is now (the EE thread: with the queue
	// mixed, or from the voices' notes, 712 in the app).
	template <typename Donde>
	u32 ForjaSPU2Horizon(const Donde& donde)
	{
		constexpr u32 cap = 4096, margin = 2;
		u32 irqa[2];
		int armed = 0;
		for (int i = 0; i < 2; i++)
			if (ForjaSPU2CoreCanRaise(i))
				irqa[armed++] = Cores[i].IRQA & 0xFFFFF;
		if (armed == 0)
			return cap;
		// The reverb reads and writes its whole area every other sample: an IRQA in it stays on the EE thread.
		for (int c = 0; c < 2; c++)
			if (Cores[c].FxEnable)
				for (int j = 0; j < armed; j++)
					if (irqa[j] >= Cores[c].EffectsStartA && irqa[j] <= Cores[c].EffectsEndA)
						return 0;
		u32 k_min = 2 * cap;
		for (int c = 0; c < 2; c++)
		{
			for (int v = 0; v < 24; v++)
			{
				u32 next, loop;
				donde(c, v, next, loop);
				next &= 0xFFFFF;
				loop &= 0xFFFFF;
				const u32 block = next & 0xFFFF8;
				for (int j = 0; j < armed; j++)
				{
					const u32 a = irqa[j];
					if (a == block)
						return 0;
					const u32 k = std::min({(a - next) & 0xFFFFFu, 1 + ((a - block) & 0xFFFFFu), 1 + ((a - loop) & 0xFFFFFu)});
					k_min = std::min(k_min, k);
				}
			}
		}
		// The most samples s with s + (s+6)/7 steps before step k_min (8 steps in 7 samples, the first crossing at once).
		u32 safe = k_min >= 2 ? ((k_min - 1) * 7) / 8 : 0;
		while (safe > 0 && safe + (safe + 6) / 7 > k_min)
			safe--;
		safe = safe > margin ? safe - margin : 0;
		return std::min(safe, cap);
	}

	// An output area written at this sample (Mixer.cpp: spu2M_WriteFast at base + OutPos) with an armed IRQA in it.
	bool ForjaSPU2OutputHits(u16 outpos)
	{
		static constexpr u32 bases[] = {0x400, 0x600, 0xc00, 0xe00, 0x800, 0xa00, 0x1000, 0x1200, 0x1400, 0x1600, 0x1800, 0x1a00, 0x1c00,
			0x1e00};
		for (int i = 0; i < 2; i++)
		{
			if (!ForjaSPU2CoreCanRaise(i))
				continue;
			const u32 a = Cores[i].IRQA & 0xFFFFF;
			if (a >= 0x2000)
				continue;
			for (const u32 b : bases)
				if (a == b + outpos)
					return true;
		}
		return false;
	}
} // namespace

// 710 in the app, "Posición sin mezclar": where a voice reads (NAX), without the mix. Battlefield 2 asks it of its 48 voices 187 times a second and
// God of War II 128; the EE thread mixed the samples queued each time, to know (4 to 6 % of it). But nothing of the sound moves a voice: only its
// pitch and the blocks it goes over. So the first one asked has the queue mixed and the 48 noted down, and from there they go on by themselves
// (ForjaVoz.h) as many samples as were queued since. Not with an IRQ armed, nor a voice modulated by the one before (that needs its sound), nor where the mix or
// the reverb write. Whatever changes a voice's way (a key on, its addresses) leaves its note without use, and a DMA or a savestate all of them.
// /data/ForjaSX2/vm-spu2-posicion-no: off. vm-spu2-posicion-prueba: each answer compared with the mix's.
namespace
{
	struct ForjaNota
	{
		ForjaVoz::Estado voz;
		u32 hasta = 0; // the queue's sample it is at
		bool sirve = false;
	};
	ForjaNota s_forja_notas[2][24];
	bool s_forja_notas_valen = false;
	int s_forja_notas_modo = -1; // 0: off, 1: on, 2: compared

	bool ForjaNotaAlDia(ForjaNota& n);

	// 718 in the app: the samples queued with an IRQ armed don't test it any more (712), so a note gone wrong would leave a game waiting for its sound
	// without a word in the log. Here the ones still good are looked at against the voices; if one is somewhere else, the log says so and 710 and 712
	// are off until the game is opened or reset. Nothing queued and the stopped voices up to date, before anything else is written.
	// 719 in the app: it was only looked at when the notes were taken again, and a DMA or a sample mixed here had thrown them away just before. Now
	// one in eight times that the queue is mixed for the EE thread, and once per second of sound if the game only waits for its IRQ.
	void ForjaNotasMira(bool ya = false)
	{
		static u32 s_veces = 0;
		if (!s_forja_notas_valen || (s_forja_notas_modo != 1 && s_forja_aviso_modo != 1) || (!ya && (++s_veces & 7) != 0))
			return;
		for (int c = 0; c < 2; c++)
			for (int v = 0; v < 24; v++)
			{
				ForjaNota& n = s_forja_notas[c][v];
				const V_Voice& vc = Cores[c].Voices[v];
				if (!ForjaNotaAlDia(n) || (((n.voz.next ^ vc.NextA) | (n.voz.inicio ^ vc.LoopStartA)) & 0xFFFFF) == 0)
					continue;
				ProbeLog("Audio SPU2 notes (718 in the app): core %d voice %d at %05x loop %05x, not %05x loop %05x: 710 and 712 off for this game\n", c, v,
					vc.NextA, vc.LoopStartA, n.voz.next, n.voz.inicio);
				s_forja_notas_modo = s_forja_aviso_modo = 0; // nothing queued: nobody else looks at them now
				s_forja_spu2_horizon_dirty = true;
				return;
			}
	}

	// 719 in the app: asked by 712 too, or vm-spu2-posicion-no left it on in a game that never reads where its voices are (Resident Evil 4).
	int ForjaNotasModo()
	{
		if (s_forja_notas_modo < 0)
		{
			s_forja_notas_modo = ForjaParejo::Marca("/data/ForjaSX2/vm-spu2-posicion-no") ? 0 : ForjaParejo::Marca("/data/ForjaSX2/vm-spu2-posicion-prueba") ? 2 : 1;
			ProbeLog("Audio SPU2 positions without the mix (710 in the app): %s\n", s_forja_notas_modo == 0 ? "off (vm-spu2-posicion-no)" : s_forja_notas_modo == 2 ? "compared with the mix's (vm-spu2-posicion-prueba)" : "on");
		}
		return s_forja_notas_modo;
	}

	// The EE thread, just after ForjaSPU2CatchUp: nothing queued, and the mixing thread has let go of the voices.
	void ForjaNotasToma()
	{
		ForjaNotasMira();
		const u32 head = s_forja_spu2_head.load(std::memory_order_relaxed);
		for (int c = 0; c < 2; c++)
			for (int v = 0; v < 24; v++)
			{
				const V_Voice& vc = Cores[c].Voices[v];
				ForjaNota& n = s_forja_notas[c][v];
				n.sirve = !vc.Modulated || v == 0;
				n.hasta = head;
				n.voz.next = vc.NextA;
				n.voz.inicio = vc.LoopStartA;
				n.voz.escrito = vc.DecPosWrite;
				n.voz.leido = vc.DecPosRead;
				n.voz.sp = vc.SP;
				n.voz.paso = std::min<u32>(vc.Pitch, 0x3FFF);
				n.voz.fijo = vc.LoopMode != 0;
			}
		s_forja_notas_valen = true;
		s_forja_notas_tomadas++;
	}

	// A voice's note brought up to the last sample queued. False: it has to be mixed.
	bool ForjaNotaAlDia(ForjaNota& n)
	{
		if (!s_forja_notas_valen || !n.sirve)
			return false;
		const u32 head = s_forja_spu2_head.load(std::memory_order_relaxed);
		if (n.hasta != head)
		{
			const auto cabecera = [](u32 block) {
				if (block < static_cast<u32>(SPU2_DYN_MEMLINE))
					return -1;
				for (const V_Core& c : Cores)
					if (c.EffectsStartA < c.EffectsEndA && block + 7 >= (c.EffectsStartA & 0xFFFFF) && block <= (c.EffectsEndA & 0xFFFFF))
						return -1;
				return static_cast<s32>(static_cast<u16>(*GetMemPtr(block)));
			};
			// After more than a second without asking, the mix and a new note: the way of a voice that plays is gone through block by block.
			if (head - n.hasta > 48000 || !ForjaVoz::Avanza(n.voz, head - n.hasta, cabecera))
			{
				n.sirve = false;
				return false;
			}
			n.hasta = head;
		}
		return true;
	}

	// 711 in the app. 0: the write has the queue mixed first. 1: in the queue. 2: in the queue with no IRQ armed (it moves a voice or ENDX).
	// 3: nobody but the EE thread looks at it, written at once.
	int ForjaClase(u32 mem)
	{
		if (mem >= 0x760)
		{
			if (mem >= 0x760 + 2 * 0x28)
				return 0;
			const u32 omem = mem >= 0x760 + 0x28 ? mem - 0x28 : mem;
			return omem <= REG_P_AVOLR ? 1 : omem <= REG_P_BVOLR ? 3 : 0;
		}
		const u32 omem = mem & 0x3ff;
		if (omem < 0x180)
			return (omem & 0xf) < 10 ? 1 : 0; // the volumes, the pitch and the envelope, but not where the envelope is (ENVX)
		if (omem <= REG_P_MMIX)
			return 1;
		if (omem >= REG_S_KON && omem < REG__1AC)
			return 3; // the keys wait for the next sample (TimeUpdate); TSA
		if (omem >= 0x1c0 && omem < 0x1c0 + 24 * 12)
			return (omem - 0x1c0) % 12 < 4 ? 1 : 2; // where the voice starts at its next key; its loop's start and where it reads
		return omem == REG_S_ENDX || omem == REG_S_ENDX + 2 ? 2 : 0;
	}

	bool ForjaEscritosPone(u32 que, u32 valor)
	{
		const u32 head = s_forja_escritos_head.load(std::memory_order_relaxed);
		if (head - s_forja_escritos_tail.load(std::memory_order_acquire) >= FORJA_SPU2_ESCRITOS)
			return false;
		s_forja_escritos[head % FORJA_SPU2_ESCRITOS] = {s_forja_spu2_head.load(std::memory_order_relaxed), que, valor};
		s_forja_escritos_head.store(head + 1, std::memory_order_release);
		s_forja_escritos_luego++;
		return true;
	}

	bool ForjaEscritosVa()
	{
		if (s_forja_spu2_threaded <= 0 || (PlayMode & 8))
			return false;
		if (s_forja_escritos_modo < 0)
		{
			s_forja_escritos_modo = ForjaParejo::Marca("/data/ForjaSX2/vm-spu2-registros-no") ? 0 : 1;
			ProbeLog("Audio SPU2 registers in their place (711 in the app): %s\n", s_forja_escritos_modo ? "on" : "off (vm-spu2-registros-no)");
		}
		return s_forja_escritos_modo != 0;
	}

	// 712 in the app, "Avisos sin mezclar": a game that streams its sound arms an IRQ where a voice will read (Black has one armed all the time, Resident
	// Evil 4 and GTA San Andreas too), and then 710 and 711 were of no use: to know how far the voices were from it the EE thread mixed what was
	// queued, at each horizon and at each write of the IRQ's own registers (5 to 7 % of it in Black). Now where they are comes from their notes (710), and
	// the IRQ's registers, which only the EE thread looks at, are written at once: what was queued before can't reach an IRQ (that is what the
	// horizon says), so nobody tests it there (g_forja_mix_irq), and the stopped voices are left for later as with none armed. The samples that may
	// reach it are mixed here, one by one, as before. Not in "Parejo". /data/ForjaSX2/vm-spu2-aviso-no: off. vm-spu2-aviso-prueba: each horizon's voices
	// compared with the mix's.
	bool ForjaAvisoVa()
	{
		if (!ForjaEscritosVa() || s_forja_escritos_modo <= 0 || s_forja_spu2_horizon_on == 0)
			return false;
		if (s_forja_aviso_modo < 0)
		{
			ForjaSPU2Sync(); // the thread looks at the mode at each sample
			s_forja_aviso_modo = ForjaNotasModo() == 0 || ForjaParejo::Marca("/data/ForjaSX2/vm-spu2-aviso-no") ? 0 : // 718: it lives on the notes
				ForjaParejo::Marca("/data/ForjaSX2/vm-spu2-aviso-prueba") ? 2 : 1;
			ProbeLog("Audio SPU2 IRQs without the mix (712 in the app): %s\n", s_forja_aviso_modo == 0 ? "off (vm-spu2-aviso-no or vm-spu2-posicion-no)" : s_forja_aviso_modo == 2 ? "compared with the mix's (vm-spu2-aviso-prueba)" : "on");
		}
		return s_forja_aviso_modo > 0;
	}

	bool ForjaHayAviso()
	{
		return Cores[0].IRQEnable || Cores[1].IRQEnable;
	}

	// The 48 notes, up to the sample that comes now. False: one of them can't.
	bool ForjaNotasTodas()
	{
		if (!s_forja_notas_valen)
			return false;
		for (auto& core : s_forja_notas)
			for (ForjaNota& n : core)
				if (!ForjaNotaAlDia(n))
					return false;
		return true;
	}

	// The horizon from the sample that comes now.
	u32 ForjaAvisoHorizonte()
	{
		const auto notas = [](int c, int v, u32& next, u32& loop) { next = s_forja_notas[c][v].voz.next; loop = s_forja_notas[c][v].voz.inicio; };
		const bool va = ForjaAvisoVa(), sin = va && ForjaNotasTodas();
		if (sin)
		{
			static u32 s_vistas = 0; // 719 in the app: the last sample where they were looked at from here
			const u32 head = s_forja_spu2_head.load(std::memory_order_relaxed);
			s_forja_aviso_sin++;
			if (s_forja_aviso_modo == 1 && head - s_vistas < 48000)
				return ForjaSPU2Horizon(notas);
			s_vistas = head;
		}
		s_forja_aviso_con++;
		s_forja_causa = kAlarma;
		ForjaSPU2Sync();
		if (g_forja_spu2_catch_up)
			g_forja_spu2_catch_up(); // the stopped voices too
		for (int c = 0; c < 2 && sin; c++)
			for (int v = 0; v < 24; v++)
			{
				const V_Voice& vc = Cores[c].Voices[v];
				const ForjaNota& n = s_forja_notas[c][v];
				if (((n.voz.next ^ vc.NextA) & 0xFFFFF) != 0 || ((n.voz.inicio ^ vc.LoopStartA) & 0xFFFFF) != 0)
					if (s_forja_aviso_malas++ < 10)
						ProbeLog("Audio SPU2 IRQs (712 in the app): core %d voice %d at %05x loop %05x, not %05x loop %05x\n", c, v, vc.NextA, vc.LoopStartA, n.voz.next, n.voz.inicio);
			}
		if (sin)
			ForjaNotasMira(true); // 719 in the app
		if (va && !sin)
			ForjaNotasToma();
		return ForjaSPU2Horizon([](int c, int v, u32& next, u32& loop) { next = Cores[c].Voices[v].NextA; loop = Cores[c].Voices[v].LoopStartA; });
	}

	// The IRQ's own registers: IRQA, and ATTR when it changes nothing that the mix looks at (the reverb's switch and the noise's clock).
	bool ForjaAvisoEscribe(u32 mem, u16 value)
	{
		if (mem >= 0x760)
			return false;
		const u32 omem = mem & 0x3ff;
		const V_Core& c = Cores[mem >> 10];
		if (omem != REG_A_IRQA && omem != REG_A_IRQA + 2 &&
			(omem != REG_C_ATTR || c.FxEnable != (((value >> 7) & 1) != 0) || c.NoiseClk != ((value >> 8) & 0x3f)))
			return false;
		if (!ForjaAvisoVa() || s_forja_aviso_modo != 1)
			return false;
		SPU2_FastWrite(mem, value);
		s_forja_spu2_horizon_dirty = true;
		s_forja_escritos_directo++;
		return true;
	}

	// SPU2write, after its TimeUpdate. False: as before.
	bool ForjaEscribeLuego(u32 rmem, u16 value)
	{
		const u32 mem = rmem & 0xffff;
		if ((rmem >> 16) == 0x1f80 || mem >= 0x800 || !ForjaEscritosVa())
			return false;
		const int clase = ForjaClase(mem);
		if (clase == 0 && ForjaAvisoEscribe(mem, value))
			return true;
		if (clase == 0 || (clase == 2 && (Cores[0].IRQEnable || Cores[1].IRQEnable)))
			return false;
		if (clase == 3)
		{
			SPU2_FastWrite(rmem, value);
			s_forja_escritos_directo++;
			return true;
		}
		if (s_forja_notas_valen && mem < 0x760) // 710 in the app
		{
			const u32 omem = mem & 0x3ff;
			if (omem < 0x180)
			{
				if ((omem & 0xf) == 4) // the pitch: the samples before it go at the old one
				{
					ForjaNota& n = s_forja_notas[mem >> 10][omem >> 4];
					n.sirve = ForjaNotaAlDia(n);
					n.voz.paso = std::min<u32>(value, 0x3FFF);
				}
			}
			else if (omem == REG_S_PMON || omem == REG_S_PMON + 2)
				s_forja_notas_valen = false;
			else if (clase == 2 && omem < REG_S_ENDX)
				s_forja_notas[mem >> 10][(omem - 0x1c0) / 12].sirve = false;
		}
		return ForjaEscritosPone(mem, value);
	}

	// A read that needs no mix, but for what is written and waits in the queue.
	bool ForjaLeeLoEscrito(u32 mem)
	{
		if (s_forja_escritos_modo <= 0)
			return false;
		// The envelopes and the volumes of now are as the mix left them: 5 ms ago at most, now that the writes do not bring it up to date.
		const bool maestro = mem == REG_P_MVOLXL || mem == REG_P_MVOLXR || mem == REG_P_MVOLXL + 0x28 || mem == REG_P_MVOLXR + 0x28;
		if ((maestro || (mem < 0x760 && (mem & 0x3ff) < 0x180 && (mem & 0xf) >= 10)) &&
			s_forja_spu2_head.load(std::memory_order_relaxed) - s_forja_spu2_tail.load(std::memory_order_acquire) > 240)
			return true;
		if (ForjaEscritosVacia())
			return false;
		if (mem < 0x760 && (mem & 0x3ff) < 0x180 && (mem & 0xf) == 10) // ENVX: a key on starts it again
			return static_cast<s32>(s_forja_escritos_tail.load(std::memory_order_relaxed) - s_forja_teclas) < 0;
		if (maestro || (mem < 0x760 && (mem & 0x3ff) < 0x180 && (mem & 0xf) >= 10))
			return true;
		// 713 in the app: what only the EE thread writes is as its last write left it. Only that very write, still waiting, asks for the mix (Bully reads
		// a core's voice gates after it has written a voice's volumes: 150 times per second all that was queued was mixed for it).
		const int clase = ForjaClase(mem);
		if (clase != 1 && clase != 2)
			return false;
		const u32 head = s_forja_escritos_head.load(std::memory_order_relaxed);
		for (u32 t = s_forja_escritos_tail.load(std::memory_order_acquire); t != head; t++)
			if (s_forja_escritos[t % FORJA_SPU2_ESCRITOS].que == mem)
				return true;
		return false;
	}
} // namespace

// The keys of the last writes, at a new sample (TimeUpdate). False: as before.
bool ForjaSPU2Teclas()
{
	if (!ForjaEscritosVa() || (ForjaHayAviso() && !ForjaAvisoVa()))
		return false;
	if (s_forja_escritos_head.load(std::memory_order_relaxed) - s_forja_escritos_tail.load(std::memory_order_acquire) > FORJA_SPU2_ESCRITOS - 4)
		return false;
	for (u32 c = 0; c < 2; c++)
	{
		if (const u32 k = std::exchange(Cores[c].KeyOff, 0))
			ForjaEscritosPone(kTecla + c * 2, k);
		if (const u32 k = std::exchange(Cores[c].KeyOn, 0))
		{
			ForjaEscritosPone(kTecla + c * 2 + 1, k);
			s_forja_spu2_horizon_dirty = true; // the voice goes to its start
			for (u32 v = 0; v < 24; v++)
				if ((k >> v) & 1)
					s_forja_notas[c][v].sirve = false; // 710 in the app
		}
	}
	s_forja_teclas = s_forja_escritos_head.load(std::memory_order_relaxed);
	return true;
}

// 711 in the app: the input (the ADMA stream) comes into its own area (2000-27FF), which the mix does not read: each sample has its input with it. A voice
// there would be reading the stream's sound as if it was its own. Only the reverb, if the game put it there, has to be mixed first.
bool ForjaSPU2InputApart()
{
	if (!ForjaEscritosVa() || (ForjaHayAviso() && !ForjaAvisoVa())) // its IRQs are the EE thread's own (ReadInput, DoDMAwrite)
		return false;
	for (const V_Core& c : Cores)
		if (c.EffectsStartA < c.EffectsEndA && c.EffectsStartA < static_cast<u32>(SPU2_DYN_MEMLINE) && c.EffectsEndA >= 0x2000)
			return false;
	return true;
}

// 714 in the app: a DMA read of what the mix never writes (out of its output areas, below SPU2_DYN_MEMLINE, and of the reverbs') doesn't have to wait
// for it.
bool ForjaSPU2LecturaLibre(u32 desde, u32 palabras)
{
	if (!ForjaEscritosVa() || s_forja_escritos_modo <= 0 || desde < static_cast<u32>(SPU2_DYN_MEMLINE) || desde + palabras > 0x100000)
		return false;
	for (const V_Core& c : Cores)
		if (c.EffectsStartA < c.EffectsEndA && desde <= (c.EffectsEndA & 0xFFFFF) && desde + palabras > (c.EffectsStartA & 0xFFFFF))
			return false;
	return true;
}

// 714 in the app: just after ForjaSPU2CatchUp, in a DMA: with the queue mixed, the voices are where the notes want them. Or the next horizon would have
// mixed what came meanwhile just to take them (Black: 440 writes and 350 reads of its own output area per second).
void ForjaSPU2NotasYa(bool valian)
{
	if (ForjaAvisoVa() && (valian || ForjaHayAviso()))
		ForjaNotasToma();
}

bool ForjaSPU2NotasValen()
{
	return s_forja_notas_valen;
}

void ForjaSPU2HorizonDirty()
{
	s_forja_spu2_horizon_dirty = true;
	s_forja_notas_valen = false; // 710 in the app
}

// An IRQ the mixing thread would have raised: raised now, on the EE thread, and told once in the log.
static void ForjaSPU2RaiseMissed()
{
	const u32 missed = g_forja_spu2_irq_missed.exchange(0, std::memory_order_relaxed);
	if (!missed)
		return;
	for (int i = 0; i < 2; i++)
		if (missed & (1u << i))
			SetIrqCall(i);
	if (s_forja_spu2_irq_late++ == 0)
		ProbeLog("Audio SPU2 thread: an IRQ reached on the mixing thread, raised on the EE thread (the horizon was short: tell Forja)\n");
	s_forja_spu2_horizon_dirty = true;
}

void ForjaSPU2Sync()
{
	const int causa = std::exchange(s_forja_causa, kOtra);
	const u32 head = s_forja_spu2_head.load(std::memory_order_relaxed);
	if (s_forja_spu2_tail.load(std::memory_order_acquire) == head && ForjaEscritosVacia())
		return;
	const Common::Timer::Value start = Common::Timer::GetCurrentValue();
	s_forja_spu2_ee_wants.store(true, std::memory_order_relaxed);
	while (s_forja_spu2_mixing.exchange(true, std::memory_order_acquire))
		_mm_pause();
	u32 tail = s_forja_spu2_tail.load(std::memory_order_relaxed);
	// Never more than the ring: a tail past head (the compilation 32 bug above) would be ~4 billion samples. Drop the
	// queue instead, once, and say so.
	if (head - tail > FORJA_SPU2_RING)
	{
		static bool s_logged = false;
		if (!s_logged)
		{
			s_logged = true;
			ProbeLog("Audio SPU2 thread: queue out of order (head %u tail %u), dropped\n", head, tail);
		}
		tail = head;
	}
	s_forja_spu2_stolen += head - tail;
	s_forja_causa_veces[causa]++;
	s_forja_causa_muestras[causa] += head - tail;
	if (causa == kLee || causa == kLeeNax || causa == kEscribe)
		s_forja_causa_reg[causa == kEscribe][(s_forja_causa_mem & 0x7ff) >> 1] += head - tail;
	while (tail != head)
	{
		ForjaEscritosHasta(tail); // 711 in the app
		const ForjaSPU2Sample& sample = s_forja_spu2_ring[tail % FORJA_SPU2_RING];
		g_forja_mix_irq = !sample.armada ? 0 : s_forja_aviso_modo == 1 ? 1 : 2; // 712 in the app
		ForjaSPU2MixBack(sample.in0, sample.in1, sample.outpos, sample.cycles);
		tail++;
	}
	ForjaEscritosHasta(tail);
	s_forja_spu2_tail.store(tail, std::memory_order_release);
	s_forja_spu2_mixing.store(false, std::memory_order_release);
	s_forja_spu2_ee_wants.store(false, std::memory_order_relaxed);
	s_forja_spu2_syncs++;
	s_forja_spu2_sync_ticks += Common::Timer::GetCurrentValue() - start;
}

void ForjaSPU2CatchUp(int causa)
{
	if (causa)
		s_forja_causa = causa;
	ForjaSPU2Sync();
	ForjaSPU2RaiseMissed(); // 147 in the app
	s_forja_spu2_horizon_dirty = true;
	if (g_forja_spu2_catch_up)
		g_forja_spu2_catch_up();
	ForjaNotasMira(); // 719 in the app
	s_forja_notas_valen = false; // 710 in the app
}

// Forja SX2 (compilation 35): whether a register read must wait for the mix. In God of War II's fights the game read the SPU2
// ~2,400 times a second, and every read had the EE thread mix the queue itself (half of the mix, 2026-10-16). The mixing
// thread (and the stopped voices' replay) only change the voices, the master volume's slide and ENDX: a read of anything
// else (DMA status, ATTR, IRQA, TSA, the reverb's settings...) returns what only the EE thread writes, and needs no wait.
// The PS1 registers and those past 0x800 still wait, as before.
// Compilation 36: of a voice, only where it reads (NAX) and its loop start (LSAX) wait, with ENDX. Its envelope (ENVX) and
// its current volumes are levels, read as the mix left them a millisecond or two ago, as a real SPU2 is read while it plays;
// its settings (pitch, ADSR, volumes, start address) change only through SPU2write, which waits. God of War II read the
// voices ~11,600 times a second (2026-10-17), most likely their envelopes to find free ones, and each read waited.
static bool ForjaSPU2ReadNeedsMix(u32 rmem, u32 mem)
{
	if ((rmem >> 16) == 0x1f80 || mem >= 0x800)
		return true;
	const u8* field = reinterpret_cast<const u8*>(regtable[mem >> 1]);
	if (!field)
		return true;
	const auto within = [field](const auto& object) {
		const u8* start = reinterpret_cast<const u8*>(&object);
		return field >= start && field < start + sizeof(object);
	};
	for (const V_Core& core : Cores)
	{
		if (within(core.Regs.ENDX))
			return true;
		if (within(core.Voices))
		{
			// Which voice field: its offset inside one V_Voice.
			const u8* first = reinterpret_cast<const u8*>(&core.Voices[0]);
			const size_t offset = static_cast<size_t>(field - first) % sizeof(V_Voice);
			const size_t next_a = static_cast<size_t>(reinterpret_cast<const u8*>(&core.Voices[0].NextA) - first);
			const size_t loop_a = static_cast<size_t>(reinterpret_cast<const u8*>(&core.Voices[0].LoopStartA) - first);
			return (offset >= next_a && offset < next_a + sizeof(u32)) || (offset >= loop_a && offset < loop_a + sizeof(u32));
		}
	}
	return false;
}

// Forja SX2 (compilation 59): a thread the system can't give throws std::system_error, which nothing caught: the app closed
// ("uncaught exception std::__1::system_error", God of War II, 2026-10-18 and 19). Caught, the work stays on the EE thread.
template <typename Function>
static bool ForjaTryThread(Function function, const char* what)
{
	try
	{
		std::thread(function).detach();
		return true;
	}
	catch (const std::exception& e)
	{
		ProbeLog("%s: the thread could not start (%s); the work stays on the EE thread\n", what, e.what());
		return false;
	}
}

void ForjaSPU2Submit(StereoOut32 in0, StereoOut32 in1, u16 outpos, u32 cycles)
{
	if (s_forja_spu2_threaded < 0)
	{
		s_forja_spu2_threaded = !ForjaParejo::On() && access("/data/ForjaSX2/vm-spu2-mismo-hilo", F_OK) != 0 ? 1 : 0;
		ProbeLog("Audio SPU2 thread: %s (/data/ForjaSX2/vm-spu2-mismo-hilo keeps the mix on the EE thread)\n",
			s_forja_spu2_threaded ? "the mix runs on the audio core" : "off, the mix stays on the EE thread");
	}
	bool irq_armed = Cores[0].IRQEnable || Cores[1].IRQEnable;
	// 147 in the app: with an IRQ armed, the samples before the horizon go to the mixing thread all the same.
	bool by_horizon = false;
	if (irq_armed && s_forja_spu2_threaded > 0 && !(PlayMode & 8)) // the thread starts below, at the first such sample
	{
		if (s_forja_spu2_horizon_on < 0)
		{
			s_forja_spu2_horizon_on = !ForjaParejo::Marca("/data/ForjaSX2/vm-spu2-alarma-exacta") ? 1 : 0;
			ProbeLog("Audio SPU2 IRQ horizon (147 in the app): %s\n", s_forja_spu2_horizon_on ?
				"on, the samples that cannot reach IRQA are mixed on the audio core" : "off (vm-spu2-alarma-exacta)");
		}
		if (s_forja_spu2_horizon_on)
		{
			ForjaSPU2RaiseMissed();
			if (s_forja_spu2_horizon_dirty || static_cast<s32>(cycles - s_forja_spu2_horizon_end) >= 0)
			{
				s_forja_spu2_horizon_end = cycles + ForjaAvisoHorizonte();
				s_forja_spu2_horizon_dirty = false;
				s_forja_spu2_horizon_calcs++;
			}
			by_horizon = static_cast<s32>(cycles - s_forja_spu2_horizon_end) < 0 && !ForjaSPU2OutputHits(outpos);
			if (by_horizon)
				irq_armed = false;
		}
	}
	if (!s_forja_spu2_threaded || irq_armed || (PlayMode & 8))
	{
		s_forja_causa = kAlarma;
		ForjaSPU2Sync(); // the queue first: samples are mixed in order
		s_forja_notas_valen = false; // 710 in the app
		g_forja_mix_irq = irq_armed ? 2 : 0; // 712 in the app
		ForjaSPU2MixBack(in0, in1, outpos, cycles);
		s_forja_spu2_direct++;
		s_forja_spu2_direct_irq += irq_armed ? 1 : 0;
		ForjaSPU2LogMaybe();
		return;
	}
	if (!s_forja_spu2_thread_started)
	{
		s_forja_spu2_thread_started = true;
		if (!ForjaTryThread(ForjaSPU2Thread, "Audio SPU2 thread"))
		{
			ForjaSPU2Sync(); // what was written and waits
			s_forja_spu2_threaded = 0; // the mix stays on the EE thread
			g_forja_mix_irq = irq_armed || by_horizon ? 2 : 0;
			ForjaSPU2MixBack(in0, in1, outpos, cycles);
			s_forja_spu2_direct++;
			return;
		}
	}
	const u32 head = s_forja_spu2_head.load(std::memory_order_relaxed);
	if (head - s_forja_spu2_tail.load(std::memory_order_acquire) >= FORJA_SPU2_RING)
	{
		s_forja_causa = kLlena;
		ForjaSPU2Sync(); // the thread is 85 ms behind: the EE thread mixes the queue
	}
	s_forja_spu2_ring[head % FORJA_SPU2_RING] = {in0, in1, cycles, outpos, by_horizon};
	s_forja_spu2_head.store(head + 1, std::memory_order_release);
	s_forja_spu2_queued++;
	s_forja_spu2_horizon_queued += by_horizon ? 1 : 0;
	ForjaSPU2LogMaybe();
}

static std::unique_ptr<AudioStream> s_output_stream;
// Forja SX2: the audio stream is also written by ForjaAudioThread() below; everything that uses it holds this.
static std::recursive_mutex s_stream_mutex;

// Forja SX2: how often the EE thread waited for the audio write thread (main.cpp's heartbeat reports it).
u64 g_forja_audio_wait_ticks = 0, g_forja_audio_waits = 0, g_forja_audio_chunks = 0;

namespace
{
	// Forja SX2: the stream's chunk writing, with its time stretching (SoundTouch), on a thread of its own. It ran on the EE
	// thread, in spu2Output(), and took ~60 ms of it a second in MMXCM's and Tales of the Abyss's movies (2026-10-15), when the EE
	// thread was at 103-107 %. The EE thread now copies each chunk into a ring and goes on; the thread writes them into the stream
	// in order, on the helper cores. /data/ForjaSX2/vm-audio-sync-stretch keeps the old way.
	constexpr u32 FORJA_AUDIO_SLOTS = 64; // 64 chunks of 64 frames: 85 ms
	std::array<std::array<float, AudioStream::CHUNK_SIZE * 2>, FORJA_AUDIO_SLOTS> s_forja_audio_ring;
	std::atomic<u32> s_forja_audio_head{0};
	std::atomic<u32> s_forja_audio_tail{0};
	bool s_forja_audio_thread_started = false;
	int s_forja_audio_async = -1; // read from the marker at the first chunk

	void ForjaAudioThread()
	{
		// Compilation 23: on the audio core (nucleos.txt AUDIO=), not the helpers: there the ring filled up and the EE thread
		// waited for it (the output's share of the EE thread went from ~60 to ~77 ms a second in God of War II).
		PS4ThreadAffinity::PinCurrentThread("Audio", 5);
		// Compilation 24: it looks at the ring every millisecond by itself. Waking it for each chunk (a mutex and a condition
		// signal, ~600 a second) cost the EE thread more than the chunk writing had (~75 ms a second in Tales' movies).
		for (;;)
		{
			if (s_forja_audio_head.load(std::memory_order_acquire) == s_forja_audio_tail.load(std::memory_order_relaxed))
			{
				// This thread lives on from game to game: each game's profile can put it on another core.
				PS4ThreadAffinity::RepinIfPlanChanged("Audio", 5);
				usleep(1000);
				continue;
			}
			u32 tail = s_forja_audio_tail.load(std::memory_order_relaxed);
			while (tail != s_forja_audio_head.load(std::memory_order_acquire))
			{
				{
					std::lock_guard stream_lock(s_stream_mutex);
					if (s_output_stream)
						s_output_stream->WriteChunk(s_forja_audio_ring[tail % FORJA_AUDIO_SLOTS].data());
				}
				tail++;
				s_forja_audio_tail.store(tail, std::memory_order_release);
			}
		}
	}

	void ForjaAudioWrite(const float* chunk)
	{
		if (s_forja_audio_async < 0)
			s_forja_audio_async = access("/data/ForjaSX2/vm-audio-sync-stretch", F_OK) != 0 ? 1 : 0;
		if (!s_forja_audio_async)
		{
			std::lock_guard stream_lock(s_stream_mutex);
			s_output_stream->WriteChunk(chunk);
			return;
		}
		if (!s_forja_audio_thread_started)
		{
			s_forja_audio_thread_started = true;
			if (!ForjaTryThread(ForjaAudioThread, "Audio write thread"))
			{
				s_forja_audio_async = 0; // the chunks are written here, as before compilation 23
				std::lock_guard stream_lock(s_stream_mutex);
				s_output_stream->WriteChunk(chunk);
				return;
			}
		}
		const u32 head = s_forja_audio_head.load(std::memory_order_relaxed);
		// A full ring (the thread 85 ms behind) waits for a slot: dropping or reordering audio would be heard.
		if (head - s_forja_audio_tail.load(std::memory_order_acquire) >= FORJA_AUDIO_SLOTS)
		{
			const Common::Timer::Value wait_start = Common::Timer::GetCurrentValue();
			while (head - s_forja_audio_tail.load(std::memory_order_acquire) >= FORJA_AUDIO_SLOTS)
				std::this_thread::yield();
			g_forja_audio_wait_ticks += Common::Timer::GetCurrentValue() - wait_start;
			g_forja_audio_waits++;
		}
		g_forja_audio_chunks++;
		std::memcpy(s_forja_audio_ring[head % FORJA_AUDIO_SLOTS].data(), chunk, sizeof(s_forja_audio_ring[0]));
		s_forja_audio_head.store(head + 1, std::memory_order_release);
	}
} // namespace

static std::array<float, AudioStream::CHUNK_SIZE * 2> s_current_chunk;
static u32 s_current_chunk_pos;
static u32 s_standard_volume = 0;
static u32 s_fast_forward_volume = 0;

float DCFilterIn[2], DCFilterOut[2];

u32 SPU2::GetConsoleSampleRate()
{
	return s_psxmode ? PSX_SAMPLE_RATE : SAMPLE_RATE;
}

// --------------------------------------------------------------------------------------
//  DMA 4/7 Callbacks from Core Emulator
// --------------------------------------------------------------------------------------


void SPU2readDMA4Mem(u16* pMem, u32 size) // size now in 16bit units
{
	TimeUpdate(psxRegs.cycle);

	SPU2::FileLog("[%10d] SPU2 readDMA4Mem size %x\n", Cycles, size << 1);
	Cores[0].DoDMAread(pMem, size);
}

void SPU2writeDMA4Mem(u16* pMem, u32 size) // size now in 16bit units
{
	TimeUpdate(psxRegs.cycle);

	SPU2::FileLog("[%10d] SPU2 writeDMA4Mem size %x at address %x\n", Cycles, size << 1, Cores[0].TSA);

	Cores[0].DoDMAwrite(pMem, size);
}

void SPU2interruptDMA4()
{
	SPU2::FileLog("[%10d] SPU2 interruptDMA4\n", Cycles);
	if (Cores[0].DmaMode)
		Cores[0].Regs.STATX |= 0x80;
	Cores[0].Regs.STATX &= ~0x400;
	Cores[0].TSA = Cores[0].ActiveTSA;
}

void SPU2interruptDMA7()
{
	SPU2::FileLog("[%10d] SPU2 interruptDMA7\n", Cycles);
	if (Cores[1].DmaMode)
		Cores[1].Regs.STATX |= 0x80;
	Cores[1].Regs.STATX &= ~0x400;
	Cores[1].TSA = Cores[1].ActiveTSA;
}

void SPU2readDMA7Mem(u16* pMem, u32 size)
{
	TimeUpdate(psxRegs.cycle);

	SPU2::FileLog("[%10d] SPU2 readDMA7Mem size %x\n", Cycles, size << 1);
	Cores[1].DoDMAread(pMem, size);
}

void SPU2writeDMA7Mem(u16* pMem, u32 size)
{
	TimeUpdate(psxRegs.cycle);

	SPU2::FileLog("[%10d] SPU2 writeDMA7Mem size %x at address %x\n", Cycles, size << 1, Cores[1].TSA);

	Cores[1].DoDMAwrite(pMem, size);
}

void SPU2::CreateOutputStream()
{
	ForjaIop::Juntar(ForjaIop::kSpu2); // 336 in the app: the SPU2 has one caller at a time, the IOP's side
	ForjaSPU2Sync(); // Forja SX2: the SPU2 mixing thread writes chunks to the stream (before the lock: it may need it)
	std::lock_guard forja_stream_lock(s_stream_mutex); // Forja SX2: ForjaAudioThread() writes the stream too
	// Initialize volume and mute settings on new session.
	if (!s_output_stream)
	{
		s_standard_volume = EmuConfig.SPU2.StandardVolume;
		s_fast_forward_volume = EmuConfig.SPU2.FastForwardVolume;
		s_output_muted = EmuConfig.SPU2.OutputMuted;
	}
	// Else persist volume through stream recreates.
	else if (!s_output_muted)
		SPU2::SaveOutputVolume();

	const u32 sample_rate = GetConsoleSampleRate();
	s_output_stream.reset();

	Error error;
	s_output_stream = AudioStream::CreateStream(EmuConfig.SPU2.Backend, sample_rate, EmuConfig.SPU2.StreamParameters,
		EmuConfig.SPU2.DriverName.c_str(), EmuConfig.SPU2.DeviceName.c_str(), EmuConfig.SPU2.IsTimeStretchEnabled(), &error);
	if (!s_output_stream)
	{
		Host::ReportErrorAsync("Error",
			fmt::format("Failed to create or configure audio stream, falling back to null output. The error was:\n{}",
				error.GetDescription()));

		s_output_stream = AudioStream::CreateNullStream(sample_rate, EmuConfig.SPU2.StreamParameters.buffer_ms);
	}

	SPU2::UpdateOutputVolume();
	s_output_stream->SetNominalRate(GetNominalRate());
	s_output_stream->SetPaused(VMManager::GetState() == VMState::Paused);
}

void SPU2::UpdateSampleRate()
{
	{
		std::lock_guard forja_stream_lock(s_stream_mutex); // Forja SX2: ForjaAudioThread() writes the stream too
		if (s_output_stream && s_output_stream->GetSampleRate() == GetConsoleSampleRate())
			return;
	}

	// Forja SX2 (compilation 59): without the lock, as CreateOutputStream() wants it: its ForjaSPU2Sync() may wait for the audio
	// write thread, which needs the lock to write the stream.
	CreateOutputStream();

	// Can't be capturing when the sample rate changes.
	if (IsAudioCaptureActive())
	{
		MTGS::RunOnGSThread(&GSEndCapture);
		MTGS::WaitGS(false, false, false);
	}
}

u32 SPU2::GetOutputVolume()
{
	std::lock_guard forja_stream_lock(s_stream_mutex); // Forja SX2: ForjaAudioThread() writes the stream too
	return s_output_stream ? s_output_stream->GetOutputVolume() : 0;
}

void SPU2::SetOutputVolume(u32 volume)
{
	std::lock_guard forja_stream_lock(s_stream_mutex); // Forja SX2: ForjaAudioThread() writes the stream too
	if (VMManager::GetTargetSpeed() == 1.0f)
		s_standard_volume = volume;
	else
		s_fast_forward_volume = volume;

	if (s_output_stream)
		SPU2::UpdateOutputVolume();
}

float SPU2::GetNominalRate()
{
	// Adjust nominal rate when syncing to host.
	return VMManager::IsTargetSpeedAdjustedToHost() ? VMManager::GetTargetSpeed() : 1.0f;
}

bool SPU2::SetOutputMuted(const bool muted)
{
	std::lock_guard forja_stream_lock(s_stream_mutex); // Forja SX2: ForjaAudioThread() writes the stream too
	// User setting takes precedence. Unmute not guaranteed by design.
	if (!s_output_stream || (!muted && EmuConfig.SPU2.OutputMuted))
		return false;

	if (muted == s_output_muted)
		return true;

	if (muted)
		SPU2::SaveOutputVolume();

	s_output_muted = muted;
	SPU2::UpdateOutputVolume();
	return true;
}

bool SPU2::IsOutputMuted()
{
	return s_output_muted;
}

void SPU2::UpdateOutputVolume()
{
	std::lock_guard forja_stream_lock(s_stream_mutex); // Forja SX2: ForjaAudioThread() writes the stream too
	s_output_stream->SetOutputVolume(s_output_muted ?
										 0 : (VMManager::GetTargetSpeed() == 1.0f ?
										 	s_standard_volume : s_fast_forward_volume));
}

void SPU2::SaveOutputVolume()
{
	std::lock_guard forja_stream_lock(s_stream_mutex); // Forja SX2: ForjaAudioThread() writes the stream too
	if (!s_output_muted)
	{
		if (VMManager::GetTargetSpeed() == 1.0f)
			s_standard_volume = GetOutputVolume();
		else
			s_fast_forward_volume = GetOutputVolume();
	}
}

void SPU2::SetOutputPaused(bool paused)
{
	ForjaIop::Juntar(ForjaIop::kSpu2); // 336 in the app: the SPU2 has one caller at a time, the IOP's side
	std::lock_guard forja_stream_lock(s_stream_mutex); // Forja SX2: ForjaAudioThread() writes the stream too
	s_output_stream->SetPaused(paused);
}

void SPU2::SetAudioCaptureActive(bool active)
{
	s_audio_capture_active = active;
}

bool SPU2::IsAudioCaptureActive()
{
	return s_audio_capture_active;
}

void SPU2::InternalReset(bool psxmode)
{
	ForjaSPU2Sync(); // Forja SX2: the queued samples belong to the SPU2 being reset
	spu2Mix = MULTI_ISA_SELECT(spu2Mix);
	ForjaSPU2MixBack = MULTI_ISA_SELECT(ForjaSPU2MixBack);
	ReverbDownsample = MULTI_ISA_SELECT(ReverbDownsample);
	ReverbUpsample = MULTI_ISA_SELECT(ReverbUpsample);

	s_current_chunk_pos = 0;
	s_psxmode = psxmode;
	ForjaSPU2ClearPending();
	s_forja_notas_valen = false; // 710 in the app
	s_forja_notas_modo = s_forja_escritos_modo = s_forja_aviso_modo = -1;
	if (!s_psxmode)
	{
		memset(spu2regs, 0, 0x010000);
		memset(_spu2mem, 0, 0x200000);
		memset(_spu2mem + 0x2800, 7, 0x10); // from BIOS reversal. Locks the voices so they don't run free.
		memset(_spu2mem + 0xe870, 7, 0x10); // Loop which gets left over by the BIOS, Megaman X7 relies on it being there.

		memset(DCFilterIn, 0, sizeof(DCFilterIn));
		memset(DCFilterOut, 0, sizeof(DCFilterOut));

		Spdif.Info = 0; // Reset IRQ Status if it got set in a previously run game

		Cores[0].Init(0);
		Cores[1].Init(1);
	}
}

void SPU2::Reset(bool psxmode)
{
	ForjaIop::Juntar(ForjaIop::kSpu2); // 336 in the app: the SPU2 has one caller at a time, the IOP's side
	InternalReset(psxmode);
	UpdateSampleRate();
}

void SPU2::OnTargetSpeedChanged()
{
	ForjaIop::Juntar(ForjaIop::kSpu2); // 336 in the app: the SPU2 has one caller at a time, the IOP's side
	ForjaSPU2Sync(); // Forja SX2: s_current_chunk_pos below is the SPU2 mixing thread's too
	std::lock_guard forja_stream_lock(s_stream_mutex); // Forja SX2: ForjaAudioThread() writes the stream too
	if (!s_output_stream)
		return;

	if (!s_output_stream->IsStretchEnabled())
	{
		s_output_stream->EmptyBuffer();
		s_current_chunk_pos = 0;
	}

	s_output_stream->SetNominalRate(GetNominalRate());

	// Flipped save as speed has already changed.
	if (!s_output_muted)
	{
		if (VMManager::GetTargetSpeed() == 1.0f)
		{
			s_fast_forward_volume = GetOutputVolume();
			s_output_stream->SetOutputVolume(s_standard_volume);
		}
		else
		{
			s_standard_volume = GetOutputVolume();
			s_output_stream->SetOutputVolume(s_fast_forward_volume);
		}
	}
}

bool SPU2::Open()
{
#ifdef PCSX2_DEVBUILD
	if (SPU2::AccessLog())
		SPU2::OpenFileLog();
#endif

#ifdef PCSX2_DEVBUILD
	DMALogOpen();

	FileLog("[%10d] SPU2 Open\n", Cycles);
#endif

	lClocks = psxRegs.cycle;

	InternalReset(false);

	CreateOutputStream();

#ifdef PCSX2_DEVBUILD
	WaveDump::Open();
#endif

	return true;
}

void SPU2::Close()
{
	ForjaIop::Juntar(ForjaIop::kSpu2); // 336 in the app: the SPU2 has one caller at a time, the IOP's side
	ForjaSPU2Sync(); // Forja SX2: the SPU2 mixing thread's last samples go to the stream before it closes
	std::lock_guard forja_stream_lock(s_stream_mutex); // Forja SX2: ForjaAudioThread() writes the stream too
	FileLog("[%10d] SPU2 Close\n", Cycles);

	s_output_stream.reset();

#ifdef PCSX2_DEVBUILD
	WaveDump::Close();
	DMALogClose();

	DoFullDump();
	CloseFileLog();
#endif
}

bool SPU2::IsRunningPSXMode()
{
	return s_psxmode;
}

void SPU2::CheckForConfigChanges(const Pcsx2Config& old_config)
{
	ForjaIop::Juntar(ForjaIop::kSpu2); // 336 in the app: the SPU2 has one caller at a time, the IOP's side
	std::unique_lock forja_stream_lock(s_stream_mutex); // Forja SX2: ForjaAudioThread() writes the stream too
	const Pcsx2Config::SPU2Options& opts = EmuConfig.SPU2;
	const Pcsx2Config::SPU2Options& old_opts = old_config.SPU2;

	// No need to reinit for volume change.
	if (opts.OutputMuted != old_opts.OutputMuted)
		SPU2::SetOutputMuted(opts.OutputMuted);

	bool volume_settings_changed = false;
	if (opts.StandardVolume != old_opts.StandardVolume)
	{
		s_standard_volume = opts.StandardVolume;
		volume_settings_changed = true;
	}

	if (opts.FastForwardVolume != old_opts.FastForwardVolume)
	{
		s_fast_forward_volume = opts.FastForwardVolume;
		volume_settings_changed = true;
	}

	if (volume_settings_changed)
		SPU2::UpdateOutputVolume();

	// Things which require re-initialzing the output.
	if (opts.Backend != old_opts.Backend ||
		opts.StreamParameters != old_opts.StreamParameters ||
		opts.DriverName != old_opts.DriverName ||
		opts.DeviceName != old_opts.DeviceName)
	{
		// Forja SX2 (compilation 59): CreateOutputStream() without the lock (its ForjaSPU2Sync() may wait for the audio write
		// thread, which needs the lock); it takes the lock itself.
		forja_stream_lock.unlock();
		CreateOutputStream();
		forja_stream_lock.lock();
	}
	else if (opts.IsTimeStretchEnabled() != old_opts.IsTimeStretchEnabled() && s_output_stream)
	{
		s_output_stream->SetStretchEnabled(opts.IsTimeStretchEnabled());
	}

#ifdef PCSX2_DEVBUILD
	// AccessLog controls file output.
	if (opts.AccessLog != old_opts.AccessLog)
	{
		if (AccessLog())
			OpenFileLog();
		else
			CloseFileLog();
	}
#endif
}

void SPU2async()
{
	TimeUpdate(psxRegs.cycle);
}

u16 SPU2read(u32 rmem)
{
	u16 ret = 0xDEAD;
	u32 core = 0;
	const u32 mem = rmem & 0xFFFF;
	u32 omem = mem;

	if (mem & 0x400)
	{
		omem ^= 0x400;
		core = 1;
	}

	if (omem == 0x1f9001AC)
	{
		Cores[core].ActiveTSA = Cores[core].TSA;
		for (int i = 0; i < 2; i++)
		{
			if (Cores[i].IRQEnable && (Cores[i].IRQA == Cores[core].ActiveTSA))
			{
				SetIrqCall(i);
			}
		}
		ret = Cores[core].DmaRead();
	}
	else
	{
		TimeUpdate(psxRegs.cycle);
		// 710 in the app: the voices' addresses are at 1C0 and 5C0, 12 bytes each, and NAX is the last four.
		const u32 campo = (mem & 0x3ff) - 0x1c0;
		const bool nax = (rmem >> 16) != 0x1f80 && mem < 0x800 && campo < 24 * 12 && campo % 12 >= 8;
		ForjaNota* const nota = nax ? &s_forja_notas[mem >> 10][campo / 12] : nullptr;
		bool da = false;
		const bool notas = nax && s_forja_spu2_threaded > 0 && (!ForjaHayAviso() || ForjaAvisoVa());
		if (notas)
		{
			if (ForjaNotasModo() != 0)
			{
				da = ForjaNotaAlDia(*nota);
				s_forja_notas_dadas += da;
			}
			if (da && s_forja_notas_modo == 1)
			{
				s_forja_spu2_reads_free++;
				return static_cast<u16>(campo % 12 < 10 ? nota->voz.next >> 16 : nota->voz.next);
			}
		}
		const bool mezcla = ForjaSPU2ReadNeedsMix(rmem, mem) || ForjaLeeLoEscrito(mem);
		if (!mezcla && s_forja_spu2_threaded > 0 && ForjaNotasModo() == 2 && (rmem >> 16) != 0x1f80 && mem < 0x760 && (mem & 0x3ff) >= 0x180) // 713 in the app, compared
		{
			const u16 dado = *(regtable[(mem >> 1)]);
			ForjaSPU2Sync();
			if (*(regtable[(mem >> 1)]) != dado && s_forja_notas_malas++ < 10)
				ProbeLog("Audio SPU2 registers (713 in the app): reg %x is %04x, not %04x\n", mem, *(regtable[(mem >> 1)]), dado);
		}
		if (mezcla)
		{
			const bool valen = s_forja_notas_valen;
			s_forja_causa = nax ? kLeeNax : kLee;
			s_forja_causa_mem = mem;
			ForjaSPU2CatchUp();
			s_forja_notas_valen = valen; // 710 in the app: to read changes nothing
			if (da)
			{
				const u16 dado = static_cast<u16>(campo % 12 < 10 ? nota->voz.next >> 16 : nota->voz.next);
				if (*(regtable[(mem >> 1)]) != dado && s_forja_notas_malas++ < 10)
					ProbeLog("Audio SPU2 positions (710 in the app): reg %x is %04x, not %04x\n", mem, *(regtable[(mem >> 1)]), dado);
			}
			else if (notas && s_forja_notas_modo > 0 &&
				(!valen || !Cores[mem >> 10].Voices[campo / 12].Modulated))
				ForjaNotasToma();
			s_forja_spu2_reads_mixed++;
		}
		else
			s_forja_spu2_reads_free++;

		if (rmem >> 16 == 0x1f80)
		{
			ret = Cores[0].ReadRegPS1(rmem);
		}
		else if (mem >= 0x800)
		{
			ret = spu2Ru16(mem);
			if (SPU2::MsgToConsole())
				SPU2::ConLog("* SPU2: Read from reg>=0x800: %x value %x\n", mem, ret);
		}
		else
		{
			ret = *(regtable[(mem >> 1)]);
#ifdef PCSX2_DEVBUILD
			//FileLog("[%10d] SPU2 read mem %x (core %d, register %x): %x\n",Cycles, mem, core, (omem & 0x7ff), ret);
			SPU2::WriteRegLog("read", rmem, ret);
#endif
		}
	}

	return ret;
}

void SPU2write(u32 rmem, u16 value)
{
	// Note: Reverb/Effects are very sensitive to having precise update timings.
	// If the SPU2 isn't in in sync with the IOP, samples can end up playing at rather
	// incorrect pitches and loop lengths.

	TimeUpdate(psxRegs.cycle);
	if (ForjaEscribeLuego(rmem, value)) // 711 in the app
		return;
	s_forja_causa = kEscribe;
	s_forja_causa_mem = rmem;
	ForjaSPU2CatchUp();

	if (rmem >> 16 == 0x1f80)
		Cores[0].WriteRegPS1(rmem, value);
	else
	{
#ifdef PCSX2_DEVBUILD
		SPU2::WriteRegLog("write", rmem, value);
#endif
		SPU2_FastWrite(rmem, value);
	}
}

s32 SPU2freeze(FreezeAction mode, freezeData* data)
{
	pxAssume(data != nullptr);
	if (!data)
	{
		printf("SPU2 savestate null pointer!\n");
		return -1;
	}

	if (mode == FreezeAction::Size)
	{
		data->size = SPU2Savestate::SizeIt();
		return 0;
	}

	pxAssume(mode == FreezeAction::Load || mode == FreezeAction::Save);

	if (data->data == nullptr)
	{
		printf("SPU2 savestate null pointer!\n");
		return -1;
	}

	auto& spud = (SPU2Savestate::DataBlock&)*(data->data);

	switch (mode)
	{
		case FreezeAction::Load:
			ForjaSPU2Sync();
			ForjaSPU2ClearPending();
			g_forja_spu2_irq_missed.store(0, std::memory_order_relaxed); // 147 in the app: the loaded state's own
			s_forja_spu2_horizon_dirty = true;
			s_forja_notas_valen = false; // 710 in the app
			if (ForjaParejo::On()) // 670 in the app: two consoles that load the same go on the same, whatever each one was doing before
			{
				ForjaReverbLoaded();
				ForjaIrqDmaLoaded();
			}
			return SPU2Savestate::ThawIt(spud);
		case FreezeAction::Save:
			ForjaSPU2CatchUp();
			return SPU2Savestate::FreezeIt(spud);

			jNO_DEFAULT;
	}

	// technically unreachable, but kills a warning:
	return 0;
}

static void DCFilter(float *input)
{
	// A simple DC blocking high-pass filter
	// Implementation from http://peabody.sapp.org/class/dmp2/lab/dcblock/
	float output[2];
	output[0] = (input[0] - DCFilterIn[0] + ((0.995f * DCFilterOut[0])));
	output[1] = (input[1] - DCFilterIn[1] + ((0.995f * DCFilterOut[1])));

	DCFilterIn[0] = input[0];
	DCFilterIn[1] = input[1];
	DCFilterOut[0] = output[0];
	DCFilterOut[1] = output[1];

	input[0] = output[0];
	input[1] = output[1];
}

__forceinline void spu2Output(StereoOut32 out)
{
	float conv[2];

	conv[0] = static_cast<float>(clamp_mix(out.Left)) / INT16_MAX;
	conv[1] = static_cast<float>(clamp_mix(out.Right)) / INT16_MAX;

	/* Some games pause voices with the volume left on leaving us with
     * significant DC offset, so we filter it out (e.x. SSX 3)*/
	DCFilter(conv);

	s_current_chunk[s_current_chunk_pos++] = conv[0];
	s_current_chunk[s_current_chunk_pos++] = conv[1];
	if (s_current_chunk_pos == s_current_chunk.size())
	{
		s_current_chunk_pos = 0;

		ForjaAudioWrite(s_current_chunk.data()); // Forja SX2: on the audio write thread

		if (SPU2::IsAudioCaptureActive()) [[unlikely]]
			GSCapture::DeliverAudioPacket(s_current_chunk.data());
	}
}
