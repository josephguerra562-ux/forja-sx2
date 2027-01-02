// SPDX-License-Identifier: GPL-3.0+
// Forja SX2 (681 in the app): the microphone and the loudspeaker of ForjaVoz.h, and what the menus say of them.
//
// The package has no libSceAudioIn to link with: it's loaded and its functions are found by name. If any of it fails, the row says so and everything
// else stays as it was. The voices come out through the PS4's port for chats, that goes to the headphones of the controller when there are any; if
// this console doesn't give it, through another one of the usual ones. Two threads with the helpers and after all of them: the network's, that carries
// the controllers, and whatever the game needs go first. With no time left for the voice, it's the voice that breaks.

#include "ForjaVozPS4.h"

#include "ForjaEnLinea.h"
#include "ForjaLang.h"
#include "ForjaVoz.h"
#include "ps4/core/ThreadAffinityPS4.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <orbis/AudioOut.h>
#include <orbis/Sysmodule.h>
#include <orbis/UserService.h>
#include <orbis/libkernel.h>
#include <pthread.h>
#include <string>
#include <unistd.h>
#include <utility>

extern void ProbeLog(const char* format, ...);

// The SDK's libopus.a is built with stack protectors, the only part of Forja that is. Its two names here: taken from libkernel, the value would be the
// app's only import that isn't a function, and the SDK's tools ask for it as one.
extern "C"
{
	__attribute__((visibility("hidden"))) uintptr_t __stack_chk_guard = 0x5bd1e9955bd1e900;
	[[noreturn]] __attribute__((visibility("hidden"))) void __stack_chk_fail()
	{
		ProbeLog("Voz: something wrote past its place in the stack\n");
		abort();
	}
}

namespace ForjaVoz
{
	namespace
	{
		constexpr const char* kArchivo = "/data/ForjaSX2/voz.ini";
		constexpr int kVolumenes[] = {25, 50, 75, 100, 150};

		Nucleo* s_nucleo = nullptr; // never given back: a thread may still be going out of it
		std::atomic<bool> s_sin_micro{false}, s_hilos{false};
		std::atomic<int> s_fallo{0};

		int64_t Ahora() { return std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

		void Guarda()
		{
			if (std::FILE* const f = std::fopen(kArchivo, "wb"))
			{
				std::fprintf(f, "micro=%d\nvolumen=%d\n", s_nucleo->recuerda.load() ? 1 : 0, s_nucleo->volumen.load());
				std::fclose(f);
			}
		}

		// ---------------------------------------------------------------------------------------------------------------------- the microphone

		// Sony's names, by what is known of them (shadPS4's audioin.h, GPL-2.0+, was the reference): a kind (0 is voice chat), 16 kHz, 256 samples of
		// one channel at a time. Input waits until it has them. SilentState's bit 0: there's no microphone.
		int (*s_abre)(int32_t usuario, uint32_t tipo, uint32_t cual, uint32_t cuantas, uint32_t hz, uint32_t formato) = nullptr;
		int (*s_oye)(int32_t micro, void* muestras) = nullptr;
		int (*s_cierra)(int32_t micro) = nullptr;
		int (*s_callado)(int32_t micro) = nullptr;

		bool CargaMicro()
		{
			static int cargado = 0; // the microphone's thread; 1 yes, -1 no
			if (cargado)
				return cargado > 0;
			const int modulo_dice = sceSysmoduleLoadModuleInternal(ORBIS_SYSMODULE_INTERNAL_AUDIOIN);
			int modulo = -1;
			OrbisKernelModule todos[256];
			size_t hay = 0;
			if (sceKernelGetModuleList(todos, std::size(todos), &hay) == 0)
				for (size_t i = 0; i < std::min(hay, std::size(todos)) && modulo < 0; i++)
				{
					OrbisKernelModuleInfo info{};
					info.size = sizeof(info);
					if (sceKernelGetModuleInfo(todos[i], &info) == 0 && std::strncmp(info.name, "libSceAudioIn.", 14) == 0)
						modulo = static_cast<int>(todos[i]);
				}
			if (modulo < 0)
				modulo = static_cast<int>(sceKernelLoadStartModule("/system/common/lib/libSceAudioIn.sprx", 0, nullptr, 0, nullptr, nullptr));
			int (*inicia)() = nullptr;
			if (modulo >= 0)
			{
				sceKernelDlsym(modulo, "sceAudioInInit", reinterpret_cast<void**>(&inicia));
				sceKernelDlsym(modulo, "sceAudioInOpen", reinterpret_cast<void**>(&s_abre));
				sceKernelDlsym(modulo, "sceAudioInInput", reinterpret_cast<void**>(&s_oye));
				sceKernelDlsym(modulo, "sceAudioInClose", reinterpret_cast<void**>(&s_cierra));
				sceKernelDlsym(modulo, "sceAudioInGetSilentState", reinterpret_cast<void**>(&s_callado));
			}
			const bool bien = s_abre && s_oye && s_cierra;
			const int empieza = bien && inicia ? inicia() : 0; // "already done" is an error too, and it's no matter
			ProbeLog("Voz: microphone's library %#x, module %#x, functions %s, init %#x\n", static_cast<unsigned>(modulo_dice), static_cast<unsigned>(modulo),
				bien ? "found" : "missing", static_cast<unsigned>(empieza));
			if (!bien)
				s_fallo.store(modulo < 0 ? modulo : -1, std::memory_order_relaxed);
			cargado = bien ? 1 : -1;
			return bien;
		}

		void* HiloMicro(void*)
		{
			pthread_setname_np(pthread_self(), "Forja microfono");
			Nucleo& n = *s_nucleo;
			alignas(64) int16_t muestras[512];
			for (;;)
			{
				if (!n.micro.load(std::memory_order_relaxed) || !n.Dentro())
				{
					usleep(50000);
					continue;
				}
				s_fallo.store(0, std::memory_order_relaxed);
				s_sin_micro.store(false, std::memory_order_relaxed);
				int micro = -1;
				PS4ThreadAffinity::PinCurrentThreadToSpareTime("microfono"); // here, as the cores' plan may be another one by now
				if (CargaMicro())
				{
					OrbisUserServiceUserId usuario = ORBIS_USER_SERVICE_USER_ID_INVALID;
					sceUserServiceGetInitialUser(&usuario);
					for (const uint32_t tipo : {0u, 1u}) // voice chat, or anything
						if (micro < 0)
						{
							micro = s_abre(usuario, tipo, 0, 256, kMicro, 0);
							ProbeLog("Voz: microphone %#x (kind %u)\n", static_cast<unsigned>(micro), tipo);
						}
					if (micro < 0)
						s_fallo.store(micro, std::memory_order_relaxed);
				}
				else if (s_fallo.load(std::memory_order_relaxed) == 0)
					s_fallo.store(-1, std::memory_order_relaxed);
				int seguidos = 0, miradas = 0;
				while (micro >= 0 && n.micro.load(std::memory_order_relaxed) && n.Dentro())
				{
					if (miradas++ % 64 == 0 && s_callado) // each second: they can plug it in with the row in Sí
						s_sin_micro.store((s_callado(micro) & 1) != 0, std::memory_order_relaxed);
					const int64_t antes = Ahora();
					const int hay = s_oye(micro, muestras);
					const int64_t ahora = Ahora();
					if (hay < 0)
					{
						if (++seguidos == 1)
							ProbeLog("Voz: the microphone says %#x\n", static_cast<unsigned>(hay));
						if (seguidos > 200)
						{
							s_fallo.store(hay, std::memory_order_relaxed);
							break;
						}
						usleep(16000);
						continue;
					}
					seguidos = 0;
					n.Micro(muestras, 256, ahora);
					n.Tardo((Ahora() - ahora) * 5 / 4); // 16 ms of them, as 20
					if (ahora - antes < 1000) // it didn't wait: it's behind, or there's nothing plugged in and it says so at once
						usleep(4000);
				}
				n.MicroCerrado();
				if (micro >= 0)
				{
					s_cierra(micro);
					ProbeLog("Voz: microphone closed\n");
				}
				while (s_fallo.load(std::memory_order_relaxed) != 0 && n.micro.load(std::memory_order_relaxed) && n.Dentro()) // until they try again
					usleep(100000);
			}
			return nullptr;
		}

		// --------------------------------------------------------------------------------------------------------------------- the loudspeaker

		constexpr int kBloque = 512;

		int AbreAltavoz(int intento) // 0 the chats' port, 1 the usual one
		{
			OrbisUserServiceUserId usuario = ORBIS_USER_SERVICE_USER_ID_INVALID;
			sceUserServiceGetInitialUser(&usuario);
			OrbisAudioOutPort chats = ORBIS_AUDIO_OUT_PORT_TYPE_MAIN;
			static_assert(sizeof(chats) == sizeof(int32_t));
			const int32_t dos = 2; // the SDK's header has no name for it
			std::memcpy(&chats, &dos, sizeof(chats));
			const int altavoz = sceAudioOutOpen(intento ? ORBIS_USER_SERVICE_USER_ID_SYSTEM : usuario, intento ? ORBIS_AUDIO_OUT_PORT_TYPE_MAIN : chats, 0, kBloque, kAltavoz,
				ORBIS_AUDIO_OUT_PARAM_FORMAT_S16_STEREO);
			ProbeLog("Voz: loudspeaker %#x (%s)\n", static_cast<unsigned>(altavoz), intento ? "the usual port" : "the chats' port");
			return altavoz;
		}

		void* HiloAltavoz(void*)
		{
			pthread_setname_np(pthread_self(), "Forja voces");
			Nucleo& n = *s_nucleo;
			alignas(64) static int16_t bloque[4][kBloque * 2]; // the port reads the one before while the next is made
			int16_t mono[kBloque];
			int altavoz = -1, intento = 0, cual = 0, puestos = 0;
			int64_t ultima = 0;
			for (;;)
			{
				const int64_t ahora = Ahora();
				if (!n.Dentro() || (altavoz < 0 && intento > 1) || (!n.Hay(ahora) && ahora - ultima > 1000000))
				{
					if (altavoz >= 0 && (!n.Dentro() || ahora - ultima > 60000000)) // a minute with nobody talking
					{
						sceAudioOutOutput(altavoz, nullptr);
						sceAudioOutClose(altavoz);
						altavoz = -1;
					}
					if (!n.Dentro())
						intento = 0;
					usleep(n.Dentro() ? 10000 : 100000);
					continue;
				}
				if (altavoz < 0)
				{
					static const int modulo = sceSysmoduleLoadModuleInternal(ORBIS_SYSMODULE_INTERNAL_AUDIOOUT), empieza = sceAudioOutInit();
					(void)modulo, (void)empieza; // the game's own sound does the same
					PS4ThreadAffinity::PinCurrentThreadToSpareTime("voces");
					altavoz = AbreAltavoz(intento);
					puestos = 0;
					if (altavoz < 0)
					{
						intento++;
						continue;
					}
				}
				if (n.Mezcla(mono, kBloque, ahora))
					ultima = ahora;
				int16_t* const b = bloque[cual++ % 4];
				for (int i = 0; i < kBloque; i++)
					b[i * 2] = b[i * 2 + 1] = mono[i];
				const int dice = sceAudioOutOutput(altavoz, b); // it waits for the one before
				if (dice < 0)
				{
					ProbeLog("Voz: the loudspeaker says %#x\n", static_cast<unsigned>(dice));
					sceAudioOutClose(altavoz);
					altavoz = -1;
					intento++;
					continue;
				}
				// Where it comes out: bit 6 is headphones. A port that goes nowhere is no use: the usual one.
				if (++puestos % 64 == 16)
				{
					OrbisAudioOutPostState estado{};
					const bool sabe = sceAudioOutGetPortState(altavoz, &estado) == 0;
					n.audifonos.store(sabe && (estado.output & 0x40) != 0, std::memory_order_relaxed);
					if (puestos == 16)
						ProbeLog("Voz: it comes out through %#x\n", sabe ? estado.output : 0xFFFFu);
					if (sabe && estado.output == 0 && intento == 0 && puestos > 64)
					{
						sceAudioOutClose(altavoz);
						altavoz = -1;
						intento = 1;
					}
				}
			}
			return nullptr;
		}

		void Hilo(void* (*cuerpo)(void*))
		{
			pthread_attr_t attr;
			pthread_t hilo{};
			if (pthread_attr_init(&attr) != 0)
				return;
			pthread_attr_setstacksize(&attr, 256 * 1024); // Opus keeps its work there
			pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
			if (const int dice = pthread_create(&hilo, &attr, cuerpo, nullptr); dice != 0)
				ProbeLog("Voz: no thread (%d)\n", dice);
			pthread_attr_destroy(&attr);
		}

		size_t Sale(uint32_t cual, bool dentro, bool abierta, int yo, uint8_t estan, uint8_t* d, size_t cabe)
		{
			if (dentro && !s_hilos.exchange(true, std::memory_order_relaxed))
			{
				Hilo(HiloMicro);
				Hilo(HiloAltavoz);
			}
			Sala sala;
			sala.cual = cual;
			sala.dentro = dentro;
			sala.abierta = abierta;
			sala.yo = yo;
			sala.estan = estan;
			return s_nucleo->Sale(sala, d, cabe, Ahora());
		}
	} // namespace

	void Preparar()
	{
		if (s_nucleo || access("/data/ForjaSX2/vm-voz-no", F_OK) == 0)
			return;
		auto* const n = new Nucleo;
		if (!n->Lista())
		{
			ProbeLog("Voz: Opus has no memory\n");
			delete n;
			return;
		}
		if (std::FILE* const f = std::fopen(kArchivo, "rb"))
		{
			char linea[64];
			int v;
			while (std::fgets(linea, sizeof(linea), f))
				if (std::sscanf(linea, "micro=%d", &v) == 1)
					n->recuerda = v == 1;
				else if (std::sscanf(linea, "volumen=%d", &v) == 1)
					n->volumen = std::clamp(v, 0, 150);
			std::fclose(f);
		}
		s_nucleo = n;
		ForjaEnLinea::g_voz.sale = Sale;
		ForjaEnLinea::g_voz.llega = [](int lugar, const uint8_t* d, size_t cuantos) { s_nucleo->Llega(lugar, d, cuantos, Ahora()); };
		ForjaEnLinea::g_voz.acaba = [] { s_nucleo->Acaba(); };
	}

	Vista Ver()
	{
		Vista v;
		if (!s_nucleo || !s_nucleo->Dentro())
			return v;
		const Nucleo& n = *s_nucleo;
		const int64_t ahora = Ahora();
		v.hay = true;
		v.micro = n.micro.load(std::memory_order_relaxed);
		v.abierta = n.Abierta();
		v.sin_micro = v.micro && s_sin_micro.load(std::memory_order_relaxed);
		v.fallo = v.micro ? s_fallo.load(std::memory_order_relaxed) : 0;
		v.frenada = v.micro && n.Frenada(ahora);
		v.volumen = n.volumen.load(std::memory_order_relaxed);
		for (int i = 0; i < kPersonas; i++)
		{
			v.persona[i].habla = n.Habla(i, ahora);
			v.persona[i].micro = n.SuMicro(i, ahora);
			v.persona[i].callado = n.callado[static_cast<size_t>(i)].load(std::memory_order_relaxed);
		}
		return v;
	}

	void Micro(bool si)
	{
		if (!s_nucleo)
			return;
		s_nucleo->PonMicro(si);
		if (!s_nucleo->Abierta())
			Guarda();
	}

	void Volumen(int pasos)
	{
		if (!s_nucleo)
			return;
		constexpr int cuantos = static_cast<int>(std::size(kVolumenes));
		int en = 0;
		while (en + 1 < cuantos && kVolumenes[en] < s_nucleo->volumen.load())
			en++;
		s_nucleo->volumen = kVolumenes[((en + pasos) % cuantos + cuantos) % cuantos];
		Guarda();
	}

	void Callar(int lugar)
	{
		if (s_nucleo && lugar >= 0 && lugar < kPersonas)
			s_nucleo->callado[static_cast<size_t>(lugar)].store(!s_nucleo->callado[static_cast<size_t>(lugar)].load());
	}

	bool SeAbrio() { return s_nucleo && s_nucleo->se_abrio.exchange(false); }

	std::string TextoMicro(const Vista& v)
	{
		using ForjaLang::T;
		if (!v.micro)
			return T("No");
		return v.fallo ? T("No se pudo") : v.sin_micro ? T("Sí, pero no hay ninguno") : T("Sí");
	}

	std::string AyudaMicro(const Vista& v)
	{
		using ForjaLang::T;
		if (!v.micro)
			return v.abierta ? T("Apagado: en una sala abierta te oiría gente que no conoces") : T("Préndelo para hablar con los de la sala. Mejor con audífonos");
		if (v.fallo)
			return ForjaLang::F(ForjaLang::TF("La PS4 no deja usar el micrófono (%08X). Puedes oír a los demás"), static_cast<unsigned>(v.fallo));
		if (v.sin_micro)
			return T("Conecta al mando unos audífonos con micrófono");
		if (v.frenada)
			return T("Tu voz se calla un momento: el internet o la PS4 no dan abasto");
		return v.abierta ? T("PRENDIDO: te oye gente que no conoces") : T("PRENDIDO: los de la sala te oyen. Con audífonos no se oye eco");
	}

	const char* AyudaVolumen() { return ForjaLang::T("Lo fuerte que oyes a los demás. El sonido del juego no cambia"); }
} // namespace ForjaVoz
