// SPDX-License-Identifier: GPL-3.0+
// Forja SX2 (680 in the app), the voice in a room: see ForjaVoz.h. Nothing of the PS4 here.
//
// A datagram's body (ForjaEnLinea.cpp signs it): whose it is (1), bits (1), its number (2: the 20 ms of the talker's clock, that goes on in the
// silences), the ms that clock had over (1); in the three high bits of its bits and of those ms, which datagram of voice it is, to count the lost ones;
// and 20 ms of Opus at 16 kHz, or, once a second, how much of each one's voice gets lost here (4 x 1, %)
// and how late it comes (4 x 1, in 4 ms).
#include "ForjaVoz.h"

#include <opus/opus.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <utility>

namespace ForjaVoz
{
	namespace
	{
		constexpr int kHuecos = 32; // 20 ms each
		constexpr int kMuestrasDeRed = 250;
		constexpr int kCorriente = 24000; // bits a second, with the copy of the previous 20 ms that Opus puts in each one
		constexpr float kSilencioDb = -100;
		constexpr int64_t kNunca = -1000000000;
		constexpr uint8_t kNoSe = 255;

		float Db(const float* x, int n)
		{
			double suma = 0;
			for (int i = 0; i < n; i++)
				suma += static_cast<double>(x[i]) * x[i];
			return suma > 0 ? static_cast<float>(std::max(10.0 * std::log10(suma / n), static_cast<double>(kSilencioDb))) : kSilencioDb;
		}
		float DeDb(float db) { return std::pow(10.0f, db / 20.0f); }
	} // namespace

	// ------------------------------------------------------------------------------------------------------------------- one of the others, heard here

	struct Nucleo::Oida
	{
		struct Hueco
		{
			int64_t n = -1;
			uint8_t largo = 0, bits = 0, fase = 0, d[kMaxOpus] = {};
		};
		OpusDecoder* abre = nullptr;
		Hueco hueco[kHuecos];
		int64_t ultimo = -1, siguiente = -1, visto = kNunca; // the last number that came, the next one to play, and when something came
		bool sonando = false;
		int seguidas = 0, sobra_n = 0;
		uint8_t fase = 0;
		// How long the network takes, in ms: only the difference between them means something
		double red[kMuestrasDeRed] = {};
		int64_t red_en[kMuestrasDeRed] = {};
		uint32_t redes = 0;
		double base = 0, objetivo = 60, atasco = 0;
		// Lost
		int cuenta = -1, perdidos = 0, llegados = 0; // the last one's own count, of 64
		int64_t hablo = kNunca;
		float pierdo = 0;
		// Its loudness
		float nivel = -30, ganancia = 1;
		float pcm[kTramoSale] = {};
		int queda = 0;
		Medida medida;

		void Nueva()
		{
			ultimo = siguiente = cuenta = -1;
			visto = kNunca;
			sonando = false;
			seguidas = sobra_n = queda = 0;
			redes = 0;
			objetivo = 60;
			atasco = 0;
			perdidos = llegados = 0;
			for (Hueco& h : hueco)
				h.n = -1;
		}

		void MideRed()
		{
			const int hay = static_cast<int>(std::min<uint32_t>(redes, kMuestrasDeRed));
			double v[kMuestrasDeRed];
			int n = 0;
			for (int i = 0; i < hay; i++)
				if (visto - red_en[i] < 20000000)
					v[n++] = red[i];
			if (n == 0)
				return;
			base = *std::min_element(v, v + n);
			const int cual = std::min(n - 1, n * 97 / 100);
			std::nth_element(v, v + cual, v + n);
			objetivo = std::clamp(v[cual] - base + 4.0, n < 12 ? 45.0 : 20.0, 240.0);
		}

		// d: whole, and signed by somebody of the room; that somebody can be anyone. calla: the player doesn't want to hear them.
		void Guarda(const Datagrama& p, bool calla)
		{
			const uint8_t bits = p.d[1];
			uint16_t corto;
			std::memcpy(&corto, p.d + 2, 2);
			int64_t n = 65536 + corto;
			if (ultimo >= 0)
			{
				n = ultimo + static_cast<int16_t>(static_cast<uint16_t>(corto - static_cast<uint16_t>(ultimo)));
				if (std::abs(n - (ultimo + (p.us - visto) / 20000)) > 250) // it isn't the clock of before
				{
					Nueva();
					n = 65536 + corto;
				}
			}
			visto = p.us;
			ultimo = std::max(ultimo, n);
			const uint8_t mas = std::min<uint8_t>(p.d[4] & 31, 19);
			if (!(bits & kAntes))
			{
				const double tarda = static_cast<double>(p.us) / 1000.0 - static_cast<double>(n * 20 + mas);
				red[redes % kMuestrasDeRed] = tarda;
				red_en[redes % kMuestrasDeRed] = p.us;
				redes++;
				MideRed();
				atasco += (tarda - base - atasco) / 24.0;
			}
			const int largo = p.largo - static_cast<int>(kCabeza);
			if (!(bits & kVoz) || calla || largo < 1 || largo > static_cast<int>(kMaxOpus) || opus_packet_get_nb_frames(p.d + kCabeza, largo) != 1 ||
				opus_packet_get_samples_per_frame(p.d + kCabeza, kAltavoz) != kTramoSale)
				return;
			if (p.us - std::exchange(hablo, p.us) > 3000000) // what the network was like before it kept quiet is old
			{
				cuenta = -1;
				perdidos = llegados = 0;
				pierdo = 0;
			}
			// By their own count, and not by the clock's number: a silence isn't a loss, though the first two of a phrase come the other way round.
			const int suya = bits >> 5 | (p.d[4] >> 5) << 3, avanza = cuenta < 0 ? 1 : ((suya - cuenta + 32) & 63) - 32;
			perdidos += avanza > 0 ? avanza - 1 : -1;
			llegados++;
			if (avanza > 0)
				cuenta = suya;
			if (perdidos + llegados >= 50)
			{
				pierdo += (100.0f * static_cast<float>(std::max(perdidos, 0)) / static_cast<float>(std::max(perdidos, 0) + llegados) - pierdo) * 0.6f;
				perdidos = llegados = 0;
			}
			if (siguiente >= 0 && n < siguiente)
			{
				medida.tarde++;
				return;
			}
			if (siguiente >= 0 && n >= siguiente + kHuecos) // more than what fits: from here
			{
				sonando = false;
				siguiente = n;
				for (Hueco& h : hueco)
					h.n = -1;
			}
			Hueco& h = hueco[n % kHuecos];
			h.n = n;
			h.largo = static_cast<uint8_t>(largo);
			h.bits = bits;
			h.fase = mas;
			std::memcpy(h.d, p.d + kCabeza, static_cast<size_t>(largo));
		}

		Hueco* En(int64_t n) { return n >= 0 && hueco[n % kHuecos].n == n ? &hueco[n % kHuecos] : nullptr; }

		void Abre(const Hueco* h, float* x, bool copia = false) // nullptr: out of what came before
		{
			int16_t s[kTramoSale]; // and not floats: whatever a stranger wrote in there, it's a number that fits
			const int n = opus_decode(abre, h ? h->d : nullptr, h ? h->largo : 0, s, kTramoSale, copia);
			for (int i = 0; i < kTramoSale; i++)
				x[i] = i < n ? static_cast<float>(s[i]) / 32768.0f : 0.0f;
		}

		// What it should be: nobody much louder than the rest, and nobody that hurts.
		void Nivela()
		{
			float pico = 0;
			for (const float x : pcm)
				pico = std::max(pico, std::abs(x));
			const float db = Db(pcm, kTramoSale), antes = ganancia;
			if (db > -50)
				nivel += (db - nivel) * (db > nivel ? 0.35f : 0.02f);
			float quiere = DeDb(std::clamp(-20.0f - nivel, -30.0f, 15.0f));
			quiere = std::min(quiere, DeDb(-12.0f - db)); // this one, now
			if (pico > 0)
				quiere = std::min(quiere, 0.5f / pico);
			ganancia = std::min(quiere, antes * 1.06f);
			const int rampa = ganancia < antes ? 48 : kTramoSale;
			for (int i = 0; i < kTramoSale; i++)
				pcm[i] *= i < rampa ? antes + (ganancia - antes) * static_cast<float>(i) / static_cast<float>(rampa) : ganancia;
			if (ganancia < antes) // the ramp's start was the old one
				for (int i = 0; i < rampa; i++)
					pcm[i] = std::clamp(pcm[i], -0.5f, 0.5f);
		}

		// The next 20 ms. False: silence.
		bool Siguiente(int64_t us, bool& voz)
		{
			const double ahora = static_cast<double>(us) / 1000.0;
			voz = false;
			if (!sonando)
			{
				const Hueco* primero = nullptr;
				for (const Hueco& h : hueco)
					if (h.n >= 0 && h.n >= siguiente && (!primero || h.n < primero->n))
						primero = &h;
				if (!primero || ahora < base + static_cast<double>(primero->n * 20 + primero->fase) + objetivo)
					return false;
				sonando = true;
				seguidas = sobra_n = 0;
				siguiente = primero->n;
				medida.comienzos++;
				ganancia = std::min(ganancia, DeDb(std::clamp(-20.0f - nivel, -30.0f, 15.0f)));
			}
			// Later than what it needs: waits that the network doesn't ask for any more. A 20 ms goes away, better a quiet one.
			const double sobra = ahora - (base + static_cast<double>(siguiente * 20 + fase) + objetivo);
			if (sobra > 400) // a hole: from the newest
			{
				int64_t n = siguiente;
				while (n < ultimo && ahora - (base + static_cast<double>(n * 20 + fase) + objetivo) > 0)
					n++;
				medida.saltados += static_cast<uint32_t>(n - siguiente);
				siguiente = n;
			}
			const Hueco* h = En(siguiente);
			sobra_n = sobra > 25 && h ? sobra_n + 1 : 0;
			if (!h)
			{
				const Hueco* const otro = En(siguiente + 1);
				bool despues = false;
				for (const Hueco& o : hueco)
					despues |= o.n > siguiente;
				if (++seguidas > 5 && !despues)
				{
					sonando = false; // it ended, and the last one got lost
					return false;
				}
				Abre(otro, pcm, otro != nullptr);
				(otro ? medida.arreglados : medida.inventados)++;
				if (despues) // that one won't come; otherwise it waits for it
					siguiente++;
			}
			else
			{
				if (h->bits & kPrimero)
					opus_decoder_ctl(abre, OPUS_RESET_STATE);
				fase = h->fase;
				Abre(h, pcm);
				bool fin = h->bits & kUltimo;
				seguidas = 0;
				const Hueco* const otro = En(siguiente + 1);
				if (sobra_n > 0 && !fin && otro && !(otro->bits & kPrimero) && (sobra_n > 40 || Db(pcm, kTramoSale) < -42))
				{
					float mas[kTramoSale];
					Abre(otro, mas);
					constexpr int cruce = 240;
					for (int i = 0; i < kTramoSale; i++)
						pcm[i] = i < cruce ? pcm[i] + (mas[i] - pcm[i]) * static_cast<float>(i) / cruce : mas[i];
					fin = otro->bits & kUltimo;
					siguiente++;
					sobra_n = 0;
					medida.saltados++;
				}
				medida.tramos++;
				medida.espera_ms += ahora - (base + static_cast<double>(siguiente * 20 + fase));
				siguiente++;
				sonando = !fin;
				voz = true;
			}
			medida.objetivo = static_cast<float>(objetivo);
			Nivela();
			return true;
		}

		// Adds its voice. True: there was.
		bool Suma(float* x, int cuantas, int64_t us, bool& voz)
		{
			bool algo = false;
			for (int hecho = 0; hecho < cuantas;)
			{
				if (queda == 0)
				{
					bool suya;
					if (!Siguiente(us + hecho * 1000000ll / kAltavoz, suya))
						break;
					voz |= suya;
					queda = kTramoSale;
				}
				const int n = std::min(queda, cuantas - hecho);
				for (int i = 0; i < n; i++)
					x[hecho + i] += pcm[kTramoSale - queda + i];
				queda -= n;
				hecho += n;
				algo = true;
			}
			return algo;
		}
	};

	// ------------------------------------------------------------------------------------------------------------------------------------- the whole

	Nucleo::Nucleo()
	{
		int mal = OPUS_OK, peor = OPUS_OK;
		m_codifica = opus_encoder_create(kMicro, 1, OPUS_APPLICATION_VOIP, &mal);
		for (Oida*& o : m_oida)
		{
			o = new Oida;
			o->abre = opus_decoder_create(kAltavoz, 1, &mal);
			peor = o->abre ? peor : OPUS_ALLOC_FAIL;
		}
		for (auto& t : m_habla)
			t = kNunca;
		for (auto& t : m_prendido)
			t = kNunca;
		for (auto& p : m_pierdo)
			p = kNoSe;
		m_lista = m_codifica && peor == OPUS_OK;
		if (!m_lista)
			return;
		opus_encoder_ctl(m_codifica, OPUS_SET_BITRATE(kCorriente));
		opus_encoder_ctl(m_codifica, OPUS_SET_VBR(1));
		opus_encoder_ctl(m_codifica, OPUS_SET_VBR_CONSTRAINT(1));
		opus_encoder_ctl(m_codifica, OPUS_SET_SIGNAL(OPUS_SIGNAL_VOICE));
		opus_encoder_ctl(m_codifica, OPUS_SET_MAX_BANDWIDTH(OPUS_BANDWIDTH_WIDEBAND));
		opus_encoder_ctl(m_codifica, OPUS_SET_COMPLEXITY(m_complejidad));
		opus_encoder_ctl(m_codifica, OPUS_SET_INBAND_FEC(1));
	}

	Nucleo::~Nucleo()
	{
		if (m_codifica)
			opus_encoder_destroy(m_codifica);
		for (Oida* o : m_oida)
		{
			if (o && o->abre)
				opus_decoder_destroy(o->abre);
			delete o;
		}
	}

	// ---------------------------------------------------------------------------------------------------------------------------- the microphone

	void Nucleo::Micro(const int16_t* muestras, int cuantas, int64_t us)
	{
		// Under 100 Hz there's no voice: hums, bumps and the wind of a fan.
		static constexpr float w = 6.2831853f * 100.0f / kMicro;
		static const float c = std::cos(w), a = std::sin(w) * 0.70710678f, b0 = (1 + c) / 2 / (1 + a), a1 = -2 * c / (1 + a), a2 = (1 - a) / (1 + a);
		for (int i = 0; i < cuantas; i++)
		{
			const float x = static_cast<float>(muestras[i]) / 32768.0f;
			const float y = b0 * (x - 2 * m_paso[0] + m_paso[1]) - a1 * m_paso[2] - a2 * m_paso[3];
			m_paso[1] = m_paso[0], m_paso[0] = x;
			m_paso[3] = m_paso[2], m_paso[2] = std::abs(y) < 1e-20f ? 0.0f : y;
			m_tramo[static_cast<size_t>(m_van++)] = y;
			if (m_van == kTramo)
			{
				Tramo(us - static_cast<int64_t>(cuantas - 1 - i) * 1000000 / kMicro);
				m_van = 0;
				m_antes = m_tramo;
				m_hay_antes = true;
			}
		}
	}

	void Nucleo::Ajusta()
	{
		const int pierden = std::clamp(m_me_pierden.load(std::memory_order_relaxed), 5, 25); // with less than 5 there's hardly any copy of the previous one
		if (std::exchange(m_pierden, pierden) != pierden)
			opus_encoder_ctl(m_codifica, OPUS_SET_PACKET_LOSS_PERC(pierden));
	}

	void Nucleo::Tramo(int64_t us)
	{
		const float db = Db(m_tramo.data(), kTramo);
		const bool estaba = m_abierto;
		// The room's own noise: the quietest of the last 3 s. Whoever talks stops for an instant sooner than that; a fan doesn't.
		m_suave = m_tramos == 0 ? db : m_suave + (db - m_suave) * 0.4f;
		if (m_tramos++ % 25 == 0)
			m_quieto[m_tramos / 25 % m_quieto.size()] = m_suave;
		float& quieto = m_quieto[m_tramos / 25 % m_quieto.size()];
		quieto = std::min(quieto, m_suave);
		float umbral = std::max(std::min(*std::min_element(m_quieto.begin(), m_quieto.end()), -30.0f) + 9.0f, -52.0f);
		// Out of the TV's loudspeakers the others' voices come back in here, and they would hear themselves. How much of them comes back is learnt, and
		// only what is louder than that goes out. The loudest of a third of a second of each, as the TV takes its time and the room keeps some of it.
		m_fuerte[m_tramos % m_fuerte.size()] = db;
		const int64_t hace = us - m_suena_en.load(std::memory_order_relaxed);
		if (std::abs(hace) < 350000 && // the loudspeaker's may be some ms ahead of these 20
			 !audifonos.load(std::memory_order_relaxed))
		{
			const float suena = m_suena.load(std::memory_order_relaxed);
			m_eco[m_ecos++ % m_eco.size()] = *std::max_element(m_fuerte.begin(), m_fuerte.end()) - suena;
			if (m_ecos >= 25 && m_ecos % 10 == 0)
			{
				auto v = m_eco;
				const size_t n = std::min<size_t>(m_ecos, v.size());
				std::nth_element(v.begin(), v.begin() + static_cast<ptrdiff_t>(n / 2), v.begin() + static_cast<ptrdiff_t>(n));
				m_acople = std::clamp(v[n / 2], -60.0f, 6.0f);
			}
			umbral = std::max(umbral, suena + m_acople + 6.0f);
		}
		if (db > (estaba ? umbral - 5.0f : umbral))
			m_cola = 15; // 300 ms: the pauses between words
		else if (m_cola > 0)
			m_cola--;
		m_abierto = m_cola > 0 && !Frenada(us);
		if (!m_abierto)
		{
			if (estaba)
				Manda(m_tramo.data(), ++m_numero, kUltimo);
			m_cola = 0;
			return;
		}
		if (estaba)
			Manda(m_tramo.data(), ++m_numero, 0);
		else
		{
			// The start of a word is quieter than the threshold: the 20 ms before go too, and whoever listens has that long kept anyway.
			Ajusta();
			opus_encoder_ctl(m_codifica, OPUS_RESET_STATE);
			const int64_t ahora = std::max<int64_t>(Numero(us), m_numero + 1);
			m_fase = static_cast<uint8_t>(us / 1000 % 20);
			const bool antes = m_hay_antes && ahora - 1 > m_numero;
			if (antes)
				Manda(m_antes.data(), ahora - 1, kPrimero | kAntes);
			m_numero = ahora;
			Manda(m_tramo.data(), ahora, antes ? 0 : kPrimero);
		}
		m_hablo.store(us, std::memory_order_relaxed);
	}

	void Nucleo::Manda(const float* x, int64_t numero, uint8_t bits)
	{
		uint8_t d[kMaxOpus];
		const int n = opus_encode_float(m_codifica, x, kTramo, d, static_cast<int>(kMaxOpus));
		Datagrama* const p = n > 0 ? m_salen.Hueco() : nullptr;
		if (!p) // the network's thread doesn't come for them: it's behind, and the voice is the first thing that can go
			return;
		p->largo = static_cast<uint8_t>(kCabeza + static_cast<size_t>(n));
		p->d[1] = bits | kVoz | kPrendido;
		const uint16_t corto = static_cast<uint16_t>(numero);
		std::memcpy(p->d + 2, &corto, 2);
		p->d[4] = m_fase;
		std::memcpy(p->d + kCabeza, d, static_cast<size_t>(n));
		m_salen.Puesto();
	}

	void Nucleo::MicroCerrado()
	{
		if (m_abierto)
		{
			m_tramo.fill(0);
			Manda(m_tramo.data(), ++m_numero, kUltimo);
		}
		m_abierto = m_hay_antes = false;
		m_van = m_cola = 0;
		std::fill(std::begin(m_paso), std::end(m_paso), 0.0f);
		m_tramos = 0;
		m_quieto.fill(0);
		m_fuerte.fill(kSilencioDb);
		m_hablo.store(kNunca, std::memory_order_relaxed);
	}

	void Nucleo::Tardo(int64_t us)
	{
		m_costo += (static_cast<double>(us) - m_costo) * 0.05;
		if (m_costo < 6000 || ++m_caro < 50)
			return;
		m_caro = 0;
		if (m_complejidad > 0)
			opus_encoder_ctl(m_codifica, OPUS_SET_COMPLEXITY(m_complejidad = m_complejidad > 2 ? 2 : 0));
		else
			m_freno_cpu.store(m_hablo.load(std::memory_order_relaxed) + 5000000, std::memory_order_relaxed);
		m_costo = 0;
	}

	// ------------------------------------------------------------------------------------------------------------------------------- the network

	void Nucleo::PonMicro(bool si)
	{
		micro.store(si, std::memory_order_relaxed);
		if (!Abierta())
			recuerda.store(si, std::memory_order_relaxed);
	}

	size_t Nucleo::Sale(const Sala& sala, uint8_t* d, size_t cabe, int64_t us)
	{
		if (cabe < kMaximo || !sala.dentro)
		{
			m_dentro.store(false, std::memory_order_relaxed);
			return 0;
		}
		if (sala.cual != m_sala || !m_dentro.load(std::memory_order_relaxed))
		{
			// With friends, as they left it. With strangers it always starts off.
			if (std::exchange(m_sala, sala.cual) != sala.cual)
			{
				micro.store(recuerda.load(std::memory_order_relaxed) && !sala.abierta, std::memory_order_relaxed);
				m_abierta.store(sala.abierta, std::memory_order_relaxed);
				se_abrio.store(false, std::memory_order_relaxed);
				for (auto& c : callado)
					c.store(false, std::memory_order_relaxed);
				m_malos = m_frenos = 0;
				std::fill(std::begin(m_pierden_ellos), std::end(m_pierden_ellos), 0);
				m_me_pierden = 0;
				m_freno_red = m_freno_cpu = 0;
				m_vez.fetch_add(1, std::memory_order_release);
			}
			while (m_salen.Primero())
				m_salen.Sacado();
			m_dentro.store(true, std::memory_order_relaxed);
		}
		if (sala.abierta != m_abierta.load(std::memory_order_relaxed))
		{
			m_abierta.store(sala.abierta, std::memory_order_relaxed);
			if (sala.abierta && micro.exchange(false, std::memory_order_relaxed))
				se_abrio.store(true, std::memory_order_relaxed);
		}
		for (int i = 0; i < kPersonas; i++)
			if (!((sala.estan >> i) & 1)) // whoever comes to that place next is another one
				callado[static_cast<size_t>(i)].store(false, std::memory_order_relaxed);
		const bool prendido = micro.load(std::memory_order_relaxed);
		m_yo = sala.yo & 3;
		while (Datagrama* const p = m_salen.Primero())
		{
			const size_t n = p->largo;
			std::memcpy(d, p->d, n);
			m_salen.Sacado();
			if (!prendido) // what was said before switching it off stays here
				continue;
			d[0] = static_cast<uint8_t>(sala.yo);
			d[1] |= static_cast<uint8_t>(enviados << 5);
			d[4] |= static_cast<uint8_t>(enviados >> 3 << 5);
			enviados++;
			return n;
		}
		if (us - m_latido < 1000000 && prendido == m_dije)
			return 0;
		if (!prendido && !m_dije && us - m_llego.load(std::memory_order_relaxed) > 3000000)
			return 0;
		m_latido = us;
		m_dije = prendido;
		d[0] = static_cast<uint8_t>(sala.yo);
		d[1] = prendido ? kPrendido : 0;
		const uint16_t corto = static_cast<uint16_t>(Numero(us));
		std::memcpy(d + 2, &corto, 2);
		d[4] = static_cast<uint8_t>(us / 1000 % 20);
		for (size_t i = 0; i < kPersonas; i++)
		{
			const bool oigo = us - m_habla[i].load(std::memory_order_relaxed) < 2000000;
			d[kCabeza + i] = oigo ? m_pierdo[i].load(std::memory_order_relaxed) : kNoSe;
			d[kCabeza + kPersonas + i] = oigo ? m_atasco[i].load(std::memory_order_relaxed) : 0;
		}
		return kCabeza + 2 * kPersonas;
	}

	void Nucleo::Llega(int lugar, const uint8_t* d, size_t n, int64_t us)
	{
		if (lugar < 0 || lugar >= kPersonas || n < kCabeza || n > kMaximo || !m_dentro.load(std::memory_order_relaxed))
			return;
		const size_t quien = static_cast<size_t>(lugar);
		m_prendido[quien].store(d[1] & kPrendido ? us : kNunca, std::memory_order_relaxed);
		if (d[1] & kVoz)
			m_llego.store(us, std::memory_order_relaxed);
		else if (n >= kCabeza + 2 * kPersonas && us - m_hablo.load(std::memory_order_relaxed) < 1500000)
		{
			// What they say of this one's voice. If it gets there late or in pieces, the network has no room for it: the controllers go by the same place.
			const uint8_t pierde = d[kCabeza + static_cast<size_t>(m_yo)];
			if (pierde <= 100)
			{
				m_pierden_ellos[quien] = pierde;
				m_me_pierden.store(*std::max_element(std::begin(m_pierden_ellos), std::end(m_pierden_ellos)), std::memory_order_relaxed);
				const bool mal = pierde >= 35 || d[kCabeza + kPersonas + static_cast<size_t>(m_yo)] * 4 >= 140;
				m_malos = mal ? m_malos + 1 : 0;
				if (m_malos >= 2)
				{
					m_malos = 0;
					m_freno_red.store(us + (4000000ll << std::min(m_frenos++, 3)), std::memory_order_relaxed);
				}
				else if (!mal && us - m_freno_red.load(std::memory_order_relaxed) > 30000000)
					m_frenos = 0;
			}
		}
		if (Datagrama* const p = m_llegan.Hueco())
		{
			p->us = us;
			p->lugar = static_cast<uint8_t>(lugar);
			p->largo = static_cast<uint8_t>(n);
			std::memcpy(p->d, d, n);
			m_llegan.Puesto();
		}
	}

	void Nucleo::Acaba()
	{
		m_dentro.store(false, std::memory_order_relaxed);
		micro.store(false, std::memory_order_relaxed);
		m_sala = 0;
	}

	// --------------------------------------------------------------------------------------------------------------------------- the loudspeaker

	bool Nucleo::Mezcla(int16_t* mono, int cuantas, int64_t us)
	{
		constexpr int kMas = 1024;
		cuantas = std::min(cuantas, kMas);
		if (const uint32_t vez = m_vez.load(std::memory_order_acquire); vez != m_mi_vez)
		{
			m_mi_vez = vez;
			for (size_t i = 0; i < kPersonas; i++)
			{
				m_oida[i]->Nueva();
				m_oida[i]->pierdo = 0;
				m_habla[i].store(kNunca, std::memory_order_relaxed);
			}
		}
		const bool dentro = m_dentro.load(std::memory_order_relaxed);
		while (Datagrama* const p = m_llegan.Primero())
		{
			if (dentro)
				m_oida[p->lugar]->Guarda(*p, callado[p->lugar].load(std::memory_order_relaxed));
			m_llegan.Sacado();
		}
		float x[kMas] = {};
		bool algo = false;
		for (size_t i = 0; i < kPersonas && dentro; i++)
		{
			Oida& o = *m_oida[i];
			if (callado[i].load(std::memory_order_relaxed))
			{
				if (o.sonando || o.queda)
					o.Nueva();
				continue;
			}
			bool voz = false;
			algo |= o.Suma(x, cuantas, us, voz);
			if (voz)
			{
				m_habla[i].store(us, std::memory_order_relaxed);
				m_pierdo[i].store(static_cast<uint8_t>(std::clamp(o.pierdo, 0.0f, 100.0f)), std::memory_order_relaxed);
				m_atasco[i].store(static_cast<uint8_t>(std::clamp(o.atasco / 4.0, 0.0, 255.0)), std::memory_order_relaxed);
			}
		}
		if (!algo)
		{
			std::memset(mono, 0, static_cast<size_t>(cuantas) * 2);
			return false;
		}
		const float fuerte = static_cast<float>(std::clamp(volumen.load(std::memory_order_relaxed), 0, 200)) / 100.0f;
		float pico = 0;
		for (int i = 0; i < cuantas; i++)
			pico = std::max(pico, std::abs(x[i] *= fuerte));
		// Three at once, and at 150 %: all of it turned down together, instead of cut flat.
		const float antes = m_tope, tope = pico * m_tope > 0.8f ? 0.8f / pico : std::min(1.0f, m_tope * 1.02f);
		m_tope = pico * tope > 0.8f ? 0.8f / pico : tope;
		for (int i = 0; i < cuantas; i++)
		{
			const float g = antes + (m_tope - antes) * std::min(1.0f, static_cast<float>(i) / 48.0f);
			x[i] = std::clamp(x[i] * g, -0.85f, 0.85f);
			mono[i] = static_cast<int16_t>(x[i] * 32767.0f);
		}
		if (const float db = Db(x, cuantas); db > -50) // for the microphone: the loudest of the last 350 ms
		{
			m_sono[m_sonidos++ % m_sono.size()] = {us, db};
			float mayor = db;
			for (const auto& [cuando, cuanto] : m_sono)
				if (us - cuando < 350000)
					mayor = std::max(mayor, cuanto);
			m_suena.store(mayor, std::memory_order_relaxed);
			m_suena_en.store(us, std::memory_order_relaxed);
		}
		return true;
	}

	bool Nucleo::Habla(int lugar, int64_t us) const
	{
		if (lugar < 0 || lugar >= kPersonas || !Dentro())
			return false;
		const int64_t t = lugar == m_yo ? m_hablo.load(std::memory_order_relaxed) : m_habla[static_cast<size_t>(lugar)].load(std::memory_order_relaxed);
		return us - t < 250000 && (lugar != m_yo || micro.load(std::memory_order_relaxed));
	}

	bool Nucleo::SuMicro(int lugar, int64_t us) const
	{
		return lugar >= 0 && lugar < kPersonas && us - m_prendido[static_cast<size_t>(lugar)].load(std::memory_order_relaxed) < 3500000;
	}

	Nucleo::Medida Nucleo::Mide(int lugar) const { return m_oida[lugar]->medida; }
} // namespace ForjaVoz
