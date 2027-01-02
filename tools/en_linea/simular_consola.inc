// SPDX-License-Identifier: GPL-3.0+
// Forja SX2 (631 in the app): one console of simular.cpp. SIM is its namespace (a copy of ForjaEnLinea), SIM_N its number.
namespace SIM
{
	static int64_t s_fin = 0;
	static bool s_habla_esta = false;
	// 641 in the app: every controller by the frame it is for, and when each one was read: the delay is what goes from there to its frame.
	static std::vector<Mando> s_mano;
	static std::vector<int64_t> s_leido;
	static Mando SimGuion(uint32_t cuadro)
	{
		cuadro = std::min<uint32_t>(cuadro, static_cast<uint32_t>(s_mano.size()) - 1);
		s_leido[cuadro] = SimReloj::t;
		return s_mano[cuadro];
	}
	static void SimFrenar(uint32_t us)
	{
		Sim::Duerme(us * 1000ll);
		s_fin += us * 1000ll;
	}
	static bool SimMiIp(uint8_t ip[4])
	{
		const uint8_t a[4] = {127, 0, 0, 1};
		std::memcpy(ip, a, 4);
		return true;
	}
	static void SimRegistro(const char* linea)
	{
		if (s_habla_esta)
			std::printf("    %9.3f s [%d] %s\n", static_cast<double>(SimReloj::t - 1000000000) / 1e9, SIM_N + 1, linea);
	}

	// 643 in the app: ForjaPantalla.h's work, by itself: this console's frames have to begin at one moment of its TV's refreshes, a few ms of all
	// the possible ones, and it can only begin later; no more than two long ones a minute.
	static double s_tv = 0, s_tv_fase = 0;
	static uint32_t SimPantalla()
	{
		static double debe = 0;
		static uint32_t cuadro = 0, grandes[2] = {}, van = 0;
		if (s_cuadro < cuadro)
			debe = 0, van = 0;
		cuadro = s_cuadro;
		if (debe <= 0 && cuadro % 100 == 99)
		{
			const double falta = s_tv - std::fmod(static_cast<double>(s_fin) / 1e6 + s_tv_fase, s_tv); // to the next one
			debe = falta > 1.0 && falta < s_tv - 4.0 ? falta : 0;
			if (debe > 6 && van >= 2 && cuadro - grandes[van % 2] < 3600)
				debe = 0;
			else if (debe > 6)
				grandes[van++ % 2] = cuadro;
		}
		if (debe <= 0)
			return 0;
		const double ms = std::min(debe, 0.4);
		debe -= ms;
		return static_cast<uint32_t>(ms * 1000);
	}

	static void SimJuega(const Caso& caso, uint32_t cuadros, Resultado& r, std::string& codigo, int& salieron)
	{
		Ganchos g;
		g.mi_ip = SimMiIp;
		g.frenar = SimFrenar;
		g.registro = SimRegistro;
		Preparar(g);
#ifdef SIM_VOZ // 680 in the app: the room's voice, everybody talking all the time
		g_voz.sale = [](uint32_t, bool dentro, bool, int yo, uint8_t estan, uint8_t* d, size_t) -> size_t { return dentro && estan ? SimVoz::Sale(yo, d) : 0; };
		g_voz.llega = [](int lugar, const uint8_t* d, size_t n) { SimVoz::Llega(SIM_N, lugar, d, n); };
#endif
		s_habla_esta = s_habla;
		Juego juego;
		std::strcpy(juego.serie, "SLES-51511");
		Casa casa;
		casa.compilacion = static_cast<uint16_t>(caso.version[SIM_N]);
		casa.bios = 1;
		casa.nombre = "Uno";
		if (SIM_N == 0)
		{
			g_secreto_de_prueba = 12345;
			Crear(juego, caso.consolas, 0, casa);
			while (Ver().codigo.empty())
				Sim::Duerme(1000000);
			codigo = Ver().codigo;
		}
		else
		{
			while (codigo.empty())
				Sim::Duerme(1000000);
			uint8_t ip[4];
			uint16_t puerto;
			uint32_t secreto;
			LeerCodigo(codigo, ip, puerto, secreto);
			Sim::Duerme(SIM_N * 20000000ll);
			EntrarA(ip, puerto, secreto, casa);
			TengoElJuego(true);
		}
		const int64_t limite = SimReloj::t + 8000000000ll;
		bool bien = false;
		while (true)
		{
			const Vista v = Ver();
			r.entro |= v.estado == Estado::Dentro || v.estado == Estado::Empezando;
			if (v.estado == Estado::Empezando || (SIM_N == 0 && v.personas == caso.consolas && Empezar()))
			{
				bien = true;
				break;
			}
			if (v.estado == Estado::Cerrado || SimReloj::t > limite)
				break;
			Sim::Duerme(2000000);
		}
		r.puerto = s_puerto;
		if (bien && AlJuego({casa.compilacion, 1, 1, 3, 4, 5}))
		{
			Sim::Dado dado;
			dado.x ^= static_cast<uint64_t>(SIM_N + 1) * 0x9E3779B97F4A7C15ull;
			s_mano.assign(cuadros + 1024, {});
			s_leido.assign(cuadros + 1024, 0);
			for (size_t i = 1; i < s_mano.size(); i++)
			{
				s_mano[i] = s_mano[i - 1];
				if (dado.Uno() < 0.14)
					s_mano[i].botones = static_cast<uint16_t>(dado.Uno() * 65536), s_mano[i].lx = static_cast<uint8_t>(dado.Uno() * 256);
			}
			g_guion = SimGuion;
			s_tv = 1000.0 / caso.hz * (1.0 + (SIM_N == 1 ? caso.tv_ppm * 1e-6 : 0.0)), s_tv_fase = SIM_N * caso.tv_fase;
			SIM_PANTALLA(caso.tv_fase > 0 ? SimPantalla : nullptr);
			if (SIM_N > 0 && caso.fase > 0) // the second one's frames begin at another moment
				Sim::Duerme(static_cast<int64_t>(caso.fase * SIM_N * 1e6));
			s_fin = SimReloj::t;
			const int64_t empezo = s_fin, periodo = static_cast<int64_t>(1e9 / caso.hz * (1.0 + (SIM_N == 1 ? caso.deriva * 1e-6 : 0.0)));
			int64_t antes = s_fin;
			const uint32_t entra = std::min(900u, cuadros / 4); // what comes before is the start
			uint32_t esperas = 0, esperado = 0;
			Mando mio;
			for (uint32_t f = 0; f < cuadros; f++)
			{
				s_cuadro_visto = std::max(s_cuadro_visto, f);
				Mando de_todos[kLugares];
				if (!Cuadro(f, mio, de_todos))
					break;
				if (f >= entra)
				{
					const double ms = static_cast<double>(SimReloj::t - s_leido[f]) / 1e6;
					r.real_ms += ms;
					r.real_peor = std::max(r.real_peor, ms);
				}
				for (const Mando& m : de_todos)
				{
					uint32_t a, b;
					std::memcpy(&a, &m, 4);
					std::memcpy(&b, reinterpret_cast<const char*>(&m) + 4, 4);
					r.suma = (r.suma ^ a) * 2654435761u + b;
					r.suma ^= r.suma >> 15;
				}
				if (f % 60 == 0)
				{
					Huella(f, r.suma);
					r.sumas.push_back(r.suma);
				}
				// The work of a frame: most of the period, and now and then more than it.
				double trabajo = (11.0 + dado.Uno() * 3.0) * 59.94 / caso.hz;
				if (dado.Uno() < caso.pesados)
					trabajo += 3.0 + dado.Uno() * 14.0;
				if (caso.carga_cada && SIM_N == 1 && f % caso.carga_cada == caso.carga_cada - 1)
					trabajo += caso.carga_ms;
				Sim::Duerme(static_cast<int64_t>(trabajo * 1e6));
				s_fin += periodo;
				if (SimReloj::t < s_fin)
					Sim::Duerme(s_fin - SimReloj::t);
				else if (SimReloj::t - s_fin > periodo)
					s_fin += (SimReloj::t - s_fin) / periodo * periodo;
				const double tardo = static_cast<double>(SimReloj::t - antes) / 1e6;
				antes = SimReloj::t;
				const Vista v = Ver();
				if (f == entra)
					esperas = v.esperas, esperado = v.esperado_ms, r.bytes = Sim::tomas[r.puerto].bytes, r.desde = SimReloj::t;
				if (f >= entra)
				{
					r.retraso += v.retraso;
					r.largos += tardo > 25;
					r.peor = std::max(r.peor, tardo);
				}
				if (f % 300 == 0)
					r.curva += static_cast<char>(v.retraso < 10 ? '0' + v.retraso : 'A' + v.retraso - 10);
				r.cuadros = f + 1;
			}
			const Vista v = Ver();
			r.fps = r.cuadros / (static_cast<double>(SimReloj::t - empezo) / 1e9);
			r.retraso /= std::max(1u, r.cuadros - std::min(r.cuadros, entra));
			r.real_ms /= std::max(1u, r.cuadros - std::min(r.cuadros, entra));
			r.separadas = v.separadas;
			r.primeras = esperas, r.primeras_ms = esperado; // the first fifteen seconds, that aren't in the rest
			r.esperas = v.esperas - esperas;
			r.esperado_ms = v.esperado_ms - esperado;
			r.kbps = static_cast<double>(Sim::tomas[r.puerto].bytes - r.bytes) * 8 / 1000 / (static_cast<double>(SimReloj::t - r.desde) / 1e9);
			r.final = v.retraso;
		}
		r.motivo = static_cast<int>(Ver().motivo);
		if (++salieron < caso.consolas && r.cuadros)
			Sim::Duerme(1000000000);
		Salir();
		r.motivo = std::max(r.motivo, static_cast<int>(Ver().motivo));
	}
} // namespace SIM
