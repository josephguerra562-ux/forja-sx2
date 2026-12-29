// SPDX-License-Identifier: GPL-3.0+
#include "ForjaLogros.h"
#include "CoverDownload.h"
#include "ForjaLang.h"
#include "GS/Renderers/Common/GSDevice.h"
#include "common/HTTPDownloader.h"
#include "common/Timer.h"
#include "imgui.h"
#include "imgui_internal.h"
#include "ps4/core/ThreadAffinityPS4.h"
#include "rc_api_request.h"
#include "rc_api_user.h"
#include "3rdparty/rcheevos/src/rc_version.h"
#include "stb_image.h"
#include <orbis/AudioOut.h>
#include <orbis/UserService.h>
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <deque>
#include <memory>
#include <mutex>
#include <pthread.h>
#include <sys/stat.h>
#include <unistd.h>
#include <unordered_map>

extern void ProbeLog(const char* format, ...);

namespace ForjaLogros
{
	namespace
	{
		constexpr const char* Archivo = "/data/ForjaSX2/logros.ini";
		std::string s_sistema;

		bool Hilo(void* (*cuerpo)(void*), void* dato, size_t pila)
		{
			pthread_attr_t attr;
			pthread_t hilo{};
			if (pthread_attr_init(&attr) != 0)
				return false;
			pthread_attr_setstacksize(&attr, pila);
			pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
			const int result = pthread_create(&hilo, &attr, cuerpo, dato);
			pthread_attr_destroy(&attr);
			if (result != 0)
				ProbeLog("RetroAchievements: no thread (%d)\n", result);
			return result == 0;
		}

		// What a request is, for the log: "login2", "ping"... Never its parameters: they carry the account.
		std::string Nombre(const std::string& url, const std::string& post)
		{
			for (const std::string* text : {&post, &url})
			{
				size_t at = text->starts_with("r=") ? 0 : text->find("&r=");
				if (at == std::string::npos)
					at = text->find("?r=");
				if (at == std::string::npos)
					continue;
				at += (*text)[at] == 'r' ? 2 : 3;
				return text->substr(at, std::min<size_t>(text->find('&', at) - at, 24));
			}
			return "file";
		}

		struct Pedido
		{
			std::string url, post, archivo;
			bool con_post = false;
			std::atomic<bool> hecho{false}, dejado{false};
			bool bien = false;
			int http = 0;
			std::vector<unsigned char> cuerpo;
		};

		// The requests of the game, in their order, on one thread and one connection: they are few (at the start, at every achievement and one
		// every two minutes) and the server wants them in order.
		class Cartero
		{
		public:
			bool Mandar(const std::shared_ptr<Pedido>& pedido)
			{
				std::lock_guard lock(m_mutex);
				if (!m_vivo)
					m_vivo = Hilo([](void* self) -> void* { static_cast<Cartero*>(self)->Trabajar(); return nullptr; }, this, 512 * 1024);
				if (!m_vivo)
					return false;
				m_cola.push_back(pedido);
				m_hay.notify_one();
				return true;
			}

		private:
			void Trabajar()
			{
				pthread_setname_np(pthread_self(), "Forja logros");
				PS4ThreadAffinity::PinCurrentThreadToHelpers("logros");
				PS4CoverHttp::Session sesion(Agente().c_str());
				for (;;)
				{
					std::shared_ptr<Pedido> pedido;
					{
						std::unique_lock lock(m_mutex);
						// The server closes a connection that says nothing for long: we do it first.
						if (!m_hay.wait_for(lock, std::chrono::seconds(8), [this] { return !m_cola.empty(); }))
						{
							lock.unlock();
							sesion.Close();
							lock.lock();
							m_hay.wait(lock, [this] { return !m_cola.empty(); });
						}
						pedido = std::move(m_cola.front());
						m_cola.pop_front();
					}
					if (!pedido->dejado.load(std::memory_order_acquire))
					{
						const Common::Timer::Value start = Common::Timer::GetCurrentValue();
						pedido->bien = sesion.Ask(pedido->url, pedido->con_post ? &pedido->post : nullptr, pedido->http, pedido->cuerpo, 16 * 1024 * 1024);
						const std::string name = Nombre(pedido->url, pedido->post);
						ProbeLog("RetroAchievements: %s -> %s http %d, %zu bytes, %.0f ms\n", name.c_str(), pedido->bien ? "ok" : "no answer", pedido->http,
							pedido->cuerpo.size(), Common::Timer::ConvertValueToMilliseconds(Common::Timer::GetCurrentValue() - start));
						if (name == "gameid") // only the lab's
							ProbeLog("RetroAchievements: %.*s\n", static_cast<int>(std::min<size_t>(pedido->cuerpo.size(), 200)),
								reinterpret_cast<const char*>(pedido->cuerpo.data()));
					}
					std::fill(pedido->post.begin(), pedido->post.end(), '\0');
					pedido->hecho.store(true, std::memory_order_release);
				}
			}

			std::mutex m_mutex;
			std::condition_variable m_hay;
			std::deque<std::shared_ptr<Pedido>> m_cola;
			bool m_vivo = false;
		};
		Cartero s_cartero;

		class Descargas final : public HTTPDownloader
		{
		public:
			~Descargas() override
			{
				for (Request* request : m_pending_http_requests)
					CloseRequest(request);
				m_pending_http_requests.clear();
			}

		protected:
			struct Suyo : Request
			{
				std::shared_ptr<Pedido> pedido;
			};
			Request* InternalCreateRequest() override { return new Suyo(); }
			bool StartRequest(Request* request) override
			{
				Suyo* const suyo = static_cast<Suyo*>(request);
				suyo->pedido = std::make_shared<Pedido>();
				suyo->pedido->url = suyo->url;
				suyo->pedido->post = suyo->post_data;
				suyo->pedido->con_post = suyo->type == Request::Type::Post;
				suyo->start_time = Common::Timer::GetCurrentValue();
				suyo->state.store(Request::State::Started, std::memory_order_release);
				if (!s_cartero.Mandar(suyo->pedido))
					suyo->pedido->hecho.store(true, std::memory_order_release); // it answers at the next look: no network
				return true;
			}
			void InternalPollRequests() override
			{
				for (Request* request : m_pending_http_requests)
				{
					Suyo* const suyo = static_cast<Suyo*>(request);
					if (!suyo->pedido || suyo->state.load(std::memory_order_acquire) != Request::State::Started ||
						!suyo->pedido->hecho.load(std::memory_order_acquire))
						continue;
					// Without a whole answer, or with the server in trouble, "try again": rcheevos keeps an achievement that couldn't be sent and
					// sends it later. The piece that came stays here: rcheevos would write it in the log, and a login's has the token.
					const bool answered = suyo->pedido->bien && suyo->pedido->http < 500 && suyo->pedido->http != 429;
					suyo->status_code = answered ? suyo->pedido->http : HTTP_STATUS_TIMEOUT;
					if (answered)
						suyo->data.assign(suyo->pedido->cuerpo.begin(), suyo->pedido->cuerpo.end());
					suyo->state.store(Request::State::Complete, std::memory_order_release);
				}
			}
			void CloseRequest(Request* request) override
			{
				Suyo* const suyo = static_cast<Suyo*>(request);
				if (suyo->pedido)
					suyo->pedido->dejado.store(true, std::memory_order_release);
				delete suyo;
			}
		};
	} // namespace

	// ------------------------------------------------------------------------------------------------------------------------ the account

	Cuenta Leer()
	{
		Cuenta c;
		if (std::FILE* file = std::fopen(Archivo, "r"))
		{
			char line[512];
			while (std::fgets(line, sizeof(line), file))
			{
				std::string text(line);
				while (!text.empty() && (text.back() == '\n' || text.back() == '\r'))
					text.pop_back();
				const size_t equals = text.find('=');
				if (equals == std::string::npos)
					continue;
				const std::string key = text.substr(0, equals), value = text.substr(equals + 1);
				if (key == "usuario")
					c.usuario = value;
				else if (key == "llave")
					c.token = value;
				else if (key == "servidor")
					c.servidor = value;
				else if (key == "activo")
					c.activo = value != "0";
				else if (key == "sonido")
					c.sonido = value != "0";
			}
			std::fclose(file);
		}
		return c;
	}

	bool Guardar(const Cuenta& c)
	{
		const std::string part = std::string(Archivo) + ".part";
		std::FILE* const file = std::fopen(part.c_str(), "w");
		if (!file)
			return false;
		bool ok = std::fprintf(file, "usuario=%s\nllave=%s\nactivo=%d\nsonido=%d\n", c.usuario.c_str(), c.token.c_str(), c.activo ? 1 : 0,
					  c.sonido ? 1 : 0) > 0;
		if (ok && !c.servidor.empty())
			ok = std::fprintf(file, "servidor=%s\n", c.servidor.c_str()) > 0;
		ok = std::fclose(file) == 0 && ok;
		ok = ok && std::rename(part.c_str(), Archivo) == 0;
		if (!ok)
			unlink(part.c_str());
		return ok;
	}

	void Vencio()
	{
		Cuenta account = Leer();
		if (account.token.empty())
			return;
		account.token.clear();
		Guardar(account);
		ProbeLog("RetroAchievements: the session is over\n");
	}

	void Sistema(const std::string& version) { s_sistema = version.substr(0, 5); }

	std::string Agente()
	{
		// RetroAchievements asks for "name/number (system)" and the same one in every request of a session.
		return "ForjaSX2/" + std::to_string(FORJA_VERSION_MAJOR) + "." + std::to_string(FORJA_VERSION_MINOR) + "." + std::to_string(FORJA_BUILD_NUMBER) +
		       " (PS4" + (s_sistema.empty() ? std::string() : " " + s_sistema) + ") rcheevos/" + std::to_string(RCHEEVOS_VERSION_MAJOR) + "." +
		       std::to_string(RCHEEVOS_VERSION_MINOR);
	}

	namespace
	{
		std::mutex s_entrada_mutex;
		Entrada s_entrada = Entrada::Nada;
		std::string s_entrada_mensaje;

		struct Entrante
		{
			std::string usuario, clave;
		};

		void Termina(Entrada how, const std::string& message = {})
		{
			std::lock_guard lock(s_entrada_mutex);
			s_entrada = how;
			s_entrada_mensaje = message;
			ProbeLog("RetroAchievements: account %s\n", how == Entrada::Dentro ? "in" : how == Entrada::ClaveMala ? "refused" :
														how == Entrada::SinRed ? "not asked, no network" : "failed");
		}

		void* EntrarHilo(void* context)
		{
			std::unique_ptr<Entrante> in(static_cast<Entrante*>(context));
			pthread_setname_np(pthread_self(), "Forja cuenta");
			Cuenta cuenta = Leer();
			rc_api_login_request_t params{};
			params.username = in->usuario.c_str();
			params.password = in->clave.c_str();
			rc_api_host_t host{};
			host.host = cuenta.servidor.c_str();
			rc_api_request_t request{};
			const int made = cuenta.servidor.empty() ? rc_api_init_login_request(&request, &params) :
			                                           rc_api_init_login_request_hosted(&request, &params, &host);
			std::string post = made == RC_OK && request.post_data ? request.post_data : "";
			const std::string url = made == RC_OK && request.url ? request.url : "";
			rc_api_destroy_request(&request);
			std::fill(in->clave.begin(), in->clave.end(), '\0');
			if (made != RC_OK || url.empty())
			{
				Termina(Entrada::Fallo);
				return nullptr;
			}
			int http = 0;
			std::vector<unsigned char> body;
			bool answered = false;
			{
				PS4CoverHttp::Session session(Agente().c_str());
				answered = session.Ask(url, &post, http, body, 256 * 1024);
			}
			std::fill(post.begin(), post.end(), '\0');
			if (!answered)
			{
				Termina(Entrada::SinRed);
				return nullptr;
			}
			rc_api_server_response_t said{};
			said.body = reinterpret_cast<const char*>(body.data());
			said.body_length = body.size();
			said.http_status_code = http;
			rc_api_login_response_t login{};
			const int result = rc_api_process_login_server_response(&login, &said);
			if (result == RC_OK && login.response.succeeded && login.username && login.api_token)
			{
				cuenta.usuario = login.username;
				cuenta.token = login.api_token;
				cuenta.activo = true;
				Termina(Guardar(cuenta) ? Entrada::Dentro : Entrada::SinGuardar);
			}
			else
			{
				// "Access denied" isn't a wrong password: the server says why (an e-mail address not confirmed yet), and so does the menu.
				const bool refused = result == RC_INVALID_CREDENTIALS || result == RC_EXPIRED_TOKEN || (http == 401 && result != RC_ACCESS_DENIED);
				ProbeLog("RetroAchievements: the account's answer: result %d, http %d\n", result, http);
				Termina(refused ? Entrada::ClaveMala : Entrada::Fallo, login.response.error_message ? login.response.error_message : "");
			}
			rc_api_destroy_login_response(&login);
			std::fill(body.begin(), body.end(), 0);
			return nullptr;
		}
	} // namespace

	bool Entrar(const std::string& usuario, std::string clave)
	{
		{
			std::lock_guard lock(s_entrada_mutex);
			if (s_entrada == Entrada::Entrando)
				return false;
			s_entrada = Entrada::Entrando;
			s_entrada_mensaje.clear();
		}
		Entrante* const in = new Entrante{usuario, clave};
		std::fill(clave.begin(), clave.end(), '\0');
		if (Hilo(EntrarHilo, in, 512 * 1024))
			return true;
		delete in;
		Termina(Entrada::Fallo);
		return false;
	}

	Entrada ComoVa(std::string& mensaje)
	{
		std::lock_guard lock(s_entrada_mutex);
		mensaje = s_entrada_mensaje;
		return s_entrada;
	}

	void Olvidar()
	{
		std::lock_guard lock(s_entrada_mutex);
		if (s_entrada != Entrada::Entrando)
			s_entrada = Entrada::Nada;
	}

	// --------------------------------------------------------------------------------------------------------------------------- the game

	Estado g_apagado = Estado::SinCuenta;
	std::atomic<unsigned> g_cambios{0};

	std::string TextoResumen(const Resumen& r)
	{
		if (r.total == 0)
			return ForjaLang::T("Este juego todavía no tiene logros");
		return ForjaLang::F(ForjaLang::TF("%u de %u logros  ·  %u de %u puntos"), r.ganados, r.total, r.puntos, r.puntos_total);
	}

	std::string TextoGanado(unsigned puntos)
	{
		return puntos ? ForjaLang::F(ForjaLang::TF("¡Logro ganado!  ·  %u puntos"), puntos) : std::string(ForjaLang::T("¡Logro ganado!"));
	}

	std::string TextoCompleto() { return ForjaLang::T("¡Todos los logros de este juego!"); }

	std::string TextoConexion(bool volvio, bool titulo)
	{
		if (volvio)
			return titulo ? ForjaLang::T("Volvió la conexión") : ForjaLang::T("Lo que ganaste ya está en tu cuenta");
		return titulo ? ForjaLang::T("Se fue la conexión") : ForjaLang::T("Lo que ganes se manda cuando vuelva. No cierres el juego todavía");
	}

	std::string TextoNoGuardado() { return ForjaLang::T("Un logro no se guardó en tu cuenta"); }

	std::string TextoSinEntrar(bool vencida, bool titulo)
	{
		if (vencida)
			return titulo ? ForjaLang::T("Vuelve a entrar a tu cuenta") : ForjaLang::T("Tu sesión venció. En la biblioteca: En línea > Logros");
		return titulo ? ForjaLang::T("Sin conexión con el servidor") : ForjaLang::T("Forja lo intenta de nuevo mientras juegas");
	}

	// -------------------------------------------------------------------------------------------------------------------------- the badges

	namespace
	{
		struct Pixeles
		{
			int ancho = 0, alto = 0;
			std::vector<unsigned char> rgba;
		};
		struct IconoPedido
		{
			std::string archivo, url;
		};
		std::mutex s_iconos_mutex;
		std::condition_variable s_iconos_hay;
		std::deque<IconoPedido> s_iconos_cola;
		std::unordered_map<std::string, std::shared_ptr<Pixeles>> s_iconos; // null: asked for, or it can't be had in this game
		bool s_iconos_vivo = false;

		std::shared_ptr<Pixeles> Abrir(const std::string& archivo)
		{
			int w = 0, h = 0, channels = 0;
			unsigned char* const data = stbi_load(archivo.c_str(), &w, &h, &channels, 4);
			if (!data)
				return {};
			std::shared_ptr<Pixeles> out;
			if (w > 0 && h > 0 && w <= 512 && h <= 512)
			{
				// 96 pixels at most on each side: they are drawn smaller than that, and a list may have two hundred.
				const int step = std::max({1, (w + 95) / 96, (h + 95) / 96});
				out = std::make_shared<Pixeles>();
				out->ancho = w / step;
				out->alto = h / step;
				out->rgba.resize(static_cast<size_t>(out->ancho) * out->alto * 4);
				for (int y = 0; y < out->alto; y++)
					for (int x = 0; x < out->ancho; x++)
						for (int c = 0; c < 4; c++)
						{
							unsigned sum = 0;
							for (int sy = 0; sy < step; sy++)
								for (int sx = 0; sx < step; sx++)
									sum += data[(static_cast<size_t>(y * step + sy) * w + x * step + sx) * 4 + c];
							out->rgba[(static_cast<size_t>(y) * out->ancho + x) * 4 + c] = static_cast<unsigned char>(sum / (step * step));
						}
				if (out->rgba.empty())
					out.reset();
			}
			stbi_image_free(data);
			return out;
		}

		void* IconosHilo(void*)
		{
			pthread_setname_np(pthread_self(), "Forja insignias");
			PS4ThreadAffinity::PinCurrentThreadToHelpers("insignias");
			PS4CoverHttp::Session session(Agente().c_str());
			unsigned missed = 0, brought = 0;
			for (;;)
			{
				IconoPedido want;
				{
					std::unique_lock lock(s_iconos_mutex);
					if (!s_iconos_hay.wait_for(lock, std::chrono::seconds(5), [] { return !s_iconos_cola.empty(); }))
					{
						lock.unlock();
						session.Close();
						if (brought || missed)
							ProbeLog("RetroAchievements: badges brought %u, missed %u\n", brought, missed);
						brought = missed = 0;
						lock.lock();
						s_iconos_hay.wait(lock, [] { return !s_iconos_cola.empty(); });
					}
					want = std::move(s_iconos_cola.front());
					s_iconos_cola.pop_front();
				}
				std::shared_ptr<Pixeles> picture = Abrir(want.archivo);
				if (!picture && !want.url.empty())
				{
					int http = 0;
					std::vector<unsigned char> body;
					if (session.Ask(want.url, nullptr, http, body, 1024 * 1024) && http == 200 && !body.empty())
					{
						const std::string part = want.archivo + ".part";
						bool ok = false;
						if (std::FILE* file = std::fopen(part.c_str(), "wb"))
						{
							ok = std::fwrite(body.data(), 1, body.size(), file) == body.size();
							ok = std::fclose(file) == 0 && ok;
						}
						if (ok && std::rename(part.c_str(), want.archivo.c_str()) == 0)
							picture = Abrir(want.archivo);
						else
							unlink(part.c_str());
						if (!picture)
							unlink(want.archivo.c_str()); // not a picture: asked for again another day
					}
					picture ? brought++ : missed++;
				}
				std::lock_guard lock(s_iconos_mutex);
				s_iconos[want.archivo] = std::move(picture);
			}
			return nullptr;
		}

		struct EnPantalla
		{
			ImTextureData* textura = nullptr;
			int cuadro = 0; // the last one it was drawn in
		};
		std::unordered_map<std::string, EnPantalla> s_texturas; // GS thread
		constexpr size_t MaxTexturas = 48;

		void Soltar(ImTextureData* texture)
		{
			if (GSTexture* const gs = static_cast<GSTexture*>(texture->BackendUserData); gs && g_gs_device)
				g_gs_device->Recycle(gs);
			ImGui::UnregisterUserTexture(texture);
			delete texture;
		}
	} // namespace

	void PedirIcono(const std::string& archivo, const std::string& url)
	{
		if (archivo.empty())
			return;
		std::lock_guard lock(s_iconos_mutex);
		if (!s_iconos.emplace(archivo, nullptr).second)
			return;
		if (!s_iconos_vivo)
			s_iconos_vivo = Hilo(IconosHilo, nullptr, 512 * 1024);
		s_iconos_cola.push_back({archivo, url});
		s_iconos_hay.notify_one();
	}

	ImTextureData* Textura(const std::string& archivo)
	{
		if (archivo.empty())
			return nullptr;
		const int frame = ImGui::GetFrameCount();
		if (const auto found = s_texturas.find(archivo); found != s_texturas.end())
		{
			found->second.cuadro = frame;
			return found->second.textura;
		}
		std::shared_ptr<Pixeles> picture;
		{
			std::unique_lock lock(s_iconos_mutex, std::try_to_lock);
			if (!lock.owns_lock())
				return nullptr;
			if (const auto found = s_iconos.find(archivo); found != s_iconos.end())
				picture = found->second;
		}
		if (!picture)
			return nullptr;
		while (s_texturas.size() >= MaxTexturas)
		{
			auto oldest = s_texturas.begin();
			for (auto it = s_texturas.begin(); it != s_texturas.end(); ++it)
				if (it->second.cuadro < oldest->second.cuadro)
					oldest = it;
			if (oldest->second.cuadro + 2 >= frame)
				return nullptr; // all of them are on the screen
			Soltar(oldest->second.textura);
			s_texturas.erase(oldest);
		}
		ImTextureData* const texture = new ImTextureData();
		texture->Create(ImTextureFormat_RGBA32, picture->ancho, picture->alto);
		std::memcpy(texture->Pixels, picture->rgba.data(), picture->rgba.size());
		texture->UseColors = true;
		ImGui::RegisterUserTexture(texture);
		s_texturas[archivo] = {texture, frame};
		return texture;
	}

	void SoltarTexturas()
	{
		for (const auto& [name, shown] : s_texturas)
			Soltar(shown.textura);
		s_texturas.clear();
	}

	void ProbarRed(const std::string& md5)
	{
		const std::shared_ptr<Pedido> pedido = std::make_shared<Pedido>();
		pedido->url = "https://retroachievements.org/dorequest.php?r=gameid&m=" + md5;
		s_cartero.Mandar(pedido);
		const std::string badge = "/data/ForjaSX2/laboratorio/insignia.png";
		unlink(badge.c_str());
		PedirIcono(badge, "https://media.retroachievements.org/Badge/00001.png");
	}

	// ------------------------------------------------------------------------------------------------------------------------- the notices

	std::vector<Aviso>& Avisos()
	{
		static std::vector<Aviso> notices;
		return notices;
	}

	void Avisar(Aviso aviso)
	{
		PedirIcono(aviso.icono, {}); // Achievements.cpp only asks for those that aren't in the console yet
		std::vector<Aviso>& all = Avisos();
		if (const auto same = std::find_if(all.begin(), all.end(), [&](const Aviso& a) { return a.clave == aviso.clave; }); same != all.end())
		{
			if (same->desde != 0) // already in: it changes what it says, and stays its time from now
				aviso.desde = Common::Timer::GetCurrentValue() - Common::Timer::ConvertSecondsToValue(0.5);
			*same = std::move(aviso);
			return;
		}
		if (all.size() >= 12)
			all.erase(all.begin());
		all.push_back(std::move(aviso));
	}

	// ------------------------------------------------------------------------------------------------------------------------- its sound

	namespace
	{
		std::atomic<bool> s_sonando{false};

		void* SonarHilo(void*)
		{
			pthread_setname_np(pthread_self(), "Forja sonido");
			constexpr unsigned Rate = 48000, Block = 1024, Blocks = 40; // 0.85 s
			const int handle = sceAudioOutOpen(ORBIS_USER_SERVICE_USER_ID_SYSTEM, ORBIS_AUDIO_OUT_PORT_TYPE_MAIN, 0, Block, Rate,
				ORBIS_AUDIO_OUT_PARAM_FORMAT_S16_STEREO);
			if (handle < 0)
				ProbeLog("RetroAchievements: no sound (%#x)\n", static_cast<unsigned>(handle));
			else
			{
				// Two notes, the second one a fifth above, each with a softer octave and its own fade.
				std::vector<int16_t> samples(Block * Blocks * 2);
				constexpr struct
				{
					float at, pitch, loud;
				} notes[] = {{0.0f, 659.26f, 0.20f}, {0.11f, 987.77f, 0.26f}};
				for (size_t i = 0; i < samples.size() / 2; i++)
				{
					const float t = static_cast<float>(i) / Rate;
					float value = 0.0f;
					for (const auto& note : notes)
						if (const float u = t - note.at; u >= 0.0f)
						{
							const float phase = 6.2831853f * note.pitch * u;
							value += note.loud * std::min(u / 0.004f, 1.0f) * std::exp(-u * 6.5f) * (std::sin(phase) + 0.35f * std::sin(2.0f * phase));
						}
					value *= std::min((static_cast<float>(Block * Blocks) / Rate - t) / 0.03f, 1.0f);
					samples[i * 2] = samples[i * 2 + 1] = static_cast<int16_t>(std::clamp(value, -1.0f, 1.0f) * 32000.0f);
				}
				alignas(64) int16_t block[Block * 2];
				for (unsigned b = 0; b < Blocks; b++)
				{
					std::memcpy(block, samples.data() + static_cast<size_t>(b) * Block * 2, sizeof(block));
					if (sceAudioOutOutput(handle, block) < 0)
						break;
				}
				sceAudioOutOutput(handle, nullptr);
				sceAudioOutClose(handle);
			}
			s_sonando.store(false, std::memory_order_release);
			return nullptr;
		}
	} // namespace

	bool Sonar()
	{
		if (s_sonando.exchange(true, std::memory_order_acq_rel))
			return true;
		if (Hilo(SonarHilo, nullptr, 256 * 1024))
			return true;
		s_sonando.store(false, std::memory_order_release);
		return false;
	}
} // namespace ForjaLogros

std::unique_ptr<HTTPDownloader> HTTPDownloader::Create(std::string)
{
	return std::make_unique<ForjaLogros::Descargas>(); // its requests go with ForjaLogros::Agente()
}
