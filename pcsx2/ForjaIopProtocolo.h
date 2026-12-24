// SPDX-License-Identifier: GPL-3.0+
// Forja SX2 (336 in the app), "IOP en paralelo": how the EE's thread and the IOP's agree, apart from the emulator so that the same code
// is tried on the PC with the thread sanitizer (tools/iop-protocolo).
//
//   - The EE publishes a goal ("meta"): the EE cycles the IOP may run, counted from the start and only growing.
//   - The IOP's thread runs up to it and writes the goal it reached ("hecho").
//   - hecho == the last published goal: the IOP is still, all its state belongs to the EE until the next publication. Every access of the
//     EE to that state goes through Juntar(), which waits for that.
//   - The IOP never waits for the EE: what it needs from it, it leaves in "avisos" and goes on.
//
// `M` is the world it runs in, all static: Turno(s64& debe) (the IOP's turn: `debe` EE cycles or more; what is left stays in it, usually
// negative), Pausa() (the CPU's hint in a spin), Siesta() (some tens of us of sleep), Ticks(), Dormir() / Despertar() (a semaphore), and
// the constants kMinimo and kTope (EE cycles), kGiroDormir and kGiroJuntar (ticks).
#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>

namespace ForjaIop
{
	// Whether the caller runs on the stack noted by a thread. The functions both sides call ask it (thread-local variables of another
	// file do not link in this build).
	class Pila
	{
	public:
		// From the thread itself, near its stack's start, with the size it was created with.
		__attribute__((noinline)) void Anotar(size_t tamano)
		{
			const uintptr_t aqui = reinterpret_cast<uintptr_t>(__builtin_frame_address(0));
			m_baja.store(aqui - tamano, std::memory_order_relaxed);
			m_alta.store(aqui + 4096, std::memory_order_relaxed);
		}
		__attribute__((always_inline)) bool EsLaMia() const
		{
			const uintptr_t aqui = reinterpret_cast<uintptr_t>(__builtin_frame_address(0));
			return aqui > m_baja.load(std::memory_order_relaxed) && aqui < m_alta.load(std::memory_order_relaxed);
		}

	private:
		std::atomic<uintptr_t> m_baja{0}, m_alta{0};
	};

	template <typename M>
	class Protocolo
	{
	public:
		// ---- The EE's side ----

		// Whether the IOP may be running. The IOP's own functions may read it too, inside a turn (it only changes with the IOP still).
		bool EnTurno() const { return m_en_turno; }

		// `avance`: the EE cycles since the last call. `empujon`: do not leave a short step for the next time (the EE touched the IOP).
		// Returns whether it published.
		bool Publicar(uint64_t avance, bool empujon)
		{
			m_meta += avance;
			const uint64_t falta = m_meta - m_publicada;
			if (falta < static_cast<uint64_t>(M::kMinimo) && !(empujon && falta && !m_en_turno))
				return false;
			// The IOP too far behind: the EE waits for it here. It never waits by itself.
			// 492 in the app: against the last look at how far it is (it only goes on), and a new look only if that is too far: its line is
			// the IOP's core's, a miss at each of the EE's ~85,000 event tests a second.
			if (m_en_turno && m_meta - m_visto > static_cast<uint64_t>(M::kTope) &&
				m_meta - (m_visto = m_hecho.load(std::memory_order_acquire)) > static_cast<uint64_t>(M::kTope))
			{
				m_topes++;
				Juntar();
			}
			if (!m_en_turno)
				m_en_turno = true;
			m_publicada = m_meta;
			m_meta_publica.store(m_meta, std::memory_order_seq_cst); // before looking at m_dormido (Esperar has the other half)
			if (m_dormido.load(std::memory_order_seq_cst))
				Despertar();
			return true;
		}

		// Waits until the IOP is still. Returns the ticks it waited (0: it already was).
		uint64_t Juntar()
		{
			if (!m_en_turno)
				return 0;
			uint64_t espera = 0;
			if (m_hecho.load(std::memory_order_acquire) != m_publicada)
			{
				const uint64_t desde = M::Ticks();
				uint64_t ahora = desde;
				m_esperan.store(1, std::memory_order_relaxed);
				do
				{
					if (ahora - desde < static_cast<uint64_t>(M::kGiroJuntar))
						M::Pausa();
					else
						M::Siesta();
					ahora = M::Ticks();
				} while (m_hecho.load(std::memory_order_acquire) != m_publicada);
				m_esperan.store(0, std::memory_order_relaxed);
				espera = ahora - desde ? ahora - desde : 1;
			}
			m_en_turno = false;
			return espera;
		}

		// Only with the IOP still: the EE cycles it owes, with those not published yet.
		int64_t Pendiente() const { return static_cast<int64_t>(m_meta - m_publicada) + m_debe; }
		// Ditto: what it owes from here on is `debe` (the thread starts, or a state was loaded).
		void Igualar(int64_t debe)
		{
			m_meta = m_publicada;
			m_debe = debe;
		}
		uint64_t Atraso() const { return m_meta - m_hecho.load(std::memory_order_relaxed); }
		// 492 in the app: the most it can be behind (from the last look at it), and looked at again.
		uint64_t AtrasoTope() const { return m_meta - m_visto; }
		uint64_t AtrasoAlDia()
		{
			m_visto = m_hecho.load(std::memory_order_acquire);
			return m_meta - m_visto;
		}
		uint64_t Topes() const { return m_topes; }

		// ---- A third thread's, on the IOP's core (397 in the app) ----

		// The EE cycles the IOP is behind by: 0, it has nothing to do; ~0, the EE is waiting for it.
		uint64_t Falta() const
		{
			const uint64_t hecho = m_hecho.load(std::memory_order_acquire); // first: the goal only grows
			const uint64_t meta = m_meta_publica.load(std::memory_order_relaxed);
			if (meta == hecho)
				return 0;
			return m_esperan.load(std::memory_order_relaxed) ? ~static_cast<uint64_t>(0) : meta - hecho;
		}

		uint32_t HayAvisos() const { return m_avisos.load(std::memory_order_relaxed); }
		uint32_t TomarAvisos() { return m_avisos.exchange(0, std::memory_order_acquire); }

		// The thread ends its loop at its next look.
		void PedirSalida()
		{
			m_salir.store(1, std::memory_order_seq_cst);
			if (m_dormido.load(std::memory_order_seq_cst))
				Despertar();
		}

		// ---- The IOP's side ----

		void Avisar(uint32_t bits) { m_avisos.fetch_or(bits, std::memory_order_release); }

		void Hilo()
		{
			while (!m_salir.load(std::memory_order_acquire))
			{
				const uint64_t meta = m_meta_publica.load(std::memory_order_acquire);
				if (meta == m_vista)
				{
					Esperar();
					continue;
				}
				m_debe += static_cast<int64_t>(meta - m_vista);
				m_vista = meta;
				M::Turno(m_debe);
				m_hecho.store(meta, std::memory_order_release);
			}
		}

	private:
		void Esperar()
		{
			const uint64_t desde = M::Ticks();
			while (M::Ticks() - desde < static_cast<uint64_t>(M::kGiroDormir))
			{
				for (int i = 0; i < 16; i++)
				{
					if (Novedad())
						return;
					if constexpr (requires { M::PausaHilo(); }) // 366: the thread's own (it may share its core)
						M::PausaHilo();
					else
						M::Pausa();
				}
			}
			m_dormido.store(1, std::memory_order_seq_cst);
			// Someone may have published before seeing m_dormido: then nobody wakes this thread. If it was seen, a wake-up is on its way
			// and has to be taken, or the next sleep would end at once.
			if (Novedad() && m_dormido.exchange(0, std::memory_order_seq_cst))
				return;
			M::Dormir();
		}

		bool Novedad() const
		{
			return m_meta_publica.load(std::memory_order_seq_cst) != m_vista || m_salir.load(std::memory_order_seq_cst);
		}

		void Despertar()
		{
			if (m_dormido.exchange(0, std::memory_order_seq_cst))
				M::Despertar();
		}

		// One cache line per writer.
		alignas(64) uint64_t m_meta = 0; // the EE's
		uint64_t m_publicada = 0;
		uint64_t m_topes = 0;
		uint64_t m_visto = 0; // m_hecho at the EE's last look (492 in the app)
		bool m_en_turno = false;
		alignas(64) std::atomic<uint64_t> m_meta_publica{0}; // the EE writes
		std::atomic<uint32_t> m_esperan{0}; // ditto: it waits in Juntar
		alignas(64) std::atomic<uint64_t> m_hecho{0}; // the IOP writes
		int64_t m_debe = 0; // the IOP's in its turn, the EE's with the IOP still
		uint64_t m_vista = 0; // the IOP's
		alignas(64) std::atomic<uint32_t> m_avisos{0};
		alignas(64) std::atomic<uint32_t> m_dormido{0};
		std::atomic<uint32_t> m_salir{0};
	};
} // namespace ForjaIop
