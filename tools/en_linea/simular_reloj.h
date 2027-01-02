// SPDX-License-Identifier: GPL-3.0+
// Forja SX2 (631 in the app): the clock, the threads and the network that simular.cpp gives to copies of ps4/vm/ForjaEnLinea.cpp: time goes as fast
// as the PC can and every run is the same one. One thread at a time, and it only changes where the code waits.
#pragma once
#include <algorithm>
#include <arpa/inet.h>
#include <array>
#include <bit>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <fcntl.h>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <netinet/in.h>
#include <poll.h>
#include <string>
#include <sys/socket.h>
#include <thread>
#include <ucontext.h>
#include <unistd.h>
#include <utility>
#include <vector>

struct SimReloj
{
	using duration = std::chrono::nanoseconds;
	using rep = duration::rep;
	using period = duration::period;
	using time_point = std::chrono::time_point<SimReloj>;
	static constexpr bool is_steady = true;
	static inline int64_t t = 1000000000;
	static time_point now() { return time_point(duration(t)); }
};

namespace Sim
{
	struct Hebra
	{
		ucontext_t c;
		std::vector<char> pila = std::vector<char>(512 * 1024);
		std::function<void()> hace;
		int64_t cuando = 0; // when it goes on
		uint64_t orden = 0;
		const void* espera = nullptr; // what wakes it before
		bool acabo = false, aviso = false;
	};
	inline std::vector<std::shared_ptr<Hebra>> hebras;
	inline Hebra* esta = nullptr;
	inline ucontext_t fuera;
	inline uint64_t orden = 0;

	inline void Duerme(int64_t ns, const void* espera = nullptr)
	{
		Hebra* const yo = esta;
		yo->cuando = SimReloj::t + std::max<int64_t>(ns, 0);
		yo->orden = ++orden;
		yo->espera = espera;
		yo->aviso = false;
		swapcontext(&yo->c, &fuera);
	}
	inline void Despierta(const void* a, int64_t cuando = 0)
	{
		for (auto& h : hebras)
			if (!h->acabo && h.get() != esta && h->espera == a && a)
				h->cuando = std::min(h->cuando, std::max(SimReloj::t, cuando)), h->aviso = cuando <= SimReloj::t;
	}
	inline void Arranca()
	{
		esta->hace();
		esta->acabo = true;
		Despierta(esta);
		swapcontext(&esta->c, &fuera);
	}
	inline Hebra* Nueva(std::function<void()> f)
	{
		auto h = std::make_shared<Hebra>();
		h->hace = std::move(f);
		h->cuando = SimReloj::t;
		h->orden = ++orden;
		getcontext(&h->c);
		h->c.uc_stack.ss_sp = h->pila.data();
		h->c.uc_stack.ss_size = h->pila.size();
		h->c.uc_link = nullptr;
		makecontext(&h->c, Arranca, 0);
		hebras.push_back(h);
		return h.get();
	}
	inline void Corre()
	{
		for (;;)
		{
			Hebra* mejor = nullptr;
			for (auto& h : hebras)
				if (!h->acabo && (!mejor || h->cuando < mejor->cuando || (h->cuando == mejor->cuando && h->orden < mejor->orden)))
					mejor = h.get();
			if (!mejor)
				break;
			SimReloj::t = std::max(SimReloj::t, mejor->cuando);
			esta = mejor;
			swapcontext(&fuera, &mejor->c);
			esta = nullptr;
		}
		hebras.clear();
	}

	// ----------------------------------------------------------------------------------------------------------------------- the network
	struct Dado
	{
		uint64_t x = 88172645463325252ull;
		double Uno() // [0, 1)
		{
			x ^= x << 13, x ^= x >> 7, x ^= x << 17;
			return static_cast<double>(x >> 11) / 9007199254740992.0;
		}
	};
	struct Paquete
	{
		int64_t cuando;
		sockaddr_in de;
		std::vector<uint8_t> datos;
	};
	struct Toma
	{
		std::vector<Paquete> cola;
		uint64_t bytes = 0, paquetes = 0;
	};
	inline std::map<int, Toma> tomas; // by port; a socket's number is 1000 + its port
	inline int puerto_libre = 50000;
	inline Dado red;
	// ms that a datagram takes from one port to the other, now; negative: it's lost
	inline std::function<double(int de, int a)> tarda;
} // namespace Sim

struct SimMutex
{
	bool puesto = false;
	void lock()
	{
		if (std::exchange(puesto, true))
			std::printf("MAL: two threads in the same lock\n"), std::abort();
	}
	void unlock() { puesto = false; }
};
struct SimCond
{
	void notify_all() { Sim::Despierta(this); }
	template <class L, class D>
	void wait_for(L& l, D d)
	{
		l.unlock();
		Sim::Duerme(std::chrono::duration_cast<std::chrono::nanoseconds>(d).count(), this);
		l.lock();
	}
};
struct SimThread
{
	Sim::Hebra* h = nullptr;
	SimThread() = default;
	template <class F, class... A>
	explicit SimThread(F f, A... a) : h(Sim::Nueva([=] { f(a...); })) {}
	SimThread(SimThread&& o) : h(std::exchange(o.h, nullptr)) {}
	SimThread& operator=(SimThread&& o) { return h = std::exchange(o.h, nullptr), *this; }
	bool joinable() const { return h; }
	void join()
	{
		while (!h->acabo)
			Sim::Duerme(1000000000, h);
		h = nullptr;
	}
	void detach() { h = nullptr; }
};

inline std::map<int, int> s_sim_puerto; // of each socket
inline int sim_socket(int, int, int)
{
	static int n = 1000;
	s_sim_puerto[++n] = 0;
	return n;
}
inline int sim_fcntl(int, int, int = 0) { return 0; }
inline int sim_setsockopt(int, int, int, const void*, socklen_t) { return 0; }
inline int sim_bind(int s, const sockaddr* a, socklen_t)
{
	int p = ntohs(reinterpret_cast<const sockaddr_in*>(a)->sin_port);
	if (p && Sim::tomas.count(p))
		return -1;
	if (!p)
		p = Sim::puerto_libre++;
	Sim::tomas[p];
	s_sim_puerto[s] = p;
	return 0;
}
inline int sim_getsockname(int s, sockaddr* a, socklen_t*)
{
	reinterpret_cast<sockaddr_in*>(a)->sin_port = htons(static_cast<uint16_t>(s_sim_puerto[s]));
	return 0;
}
inline ssize_t sim_sendto(int s, const void* d, size_t n, int, const sockaddr* a, socklen_t)
{
	const int de = s_sim_puerto[s], para = ntohs(reinterpret_cast<const sockaddr_in*>(a)->sin_port);
	Sim::tomas[de].bytes += n + 28, Sim::tomas[de].paquetes++; // UDP's and IP's
	const double ms = Sim::tarda(de, para);
	const auto t = Sim::tomas.find(para);
	if (ms < 0 || t == Sim::tomas.end())
		return static_cast<ssize_t>(n);
	Sim::Paquete p;
	p.cuando = SimReloj::t + static_cast<int64_t>(ms * 1e6);
	p.de = {};
	p.de.sin_family = AF_INET;
	p.de.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	p.de.sin_port = htons(static_cast<uint16_t>(de));
	p.datos.assign(static_cast<const uint8_t*>(d), static_cast<const uint8_t*>(d) + n);
	t->second.cola.push_back(std::move(p));
	Sim::Despierta(&t->second, t->second.cola.back().cuando);
	return static_cast<ssize_t>(n);
}
inline ssize_t sim_recvfrom(int s, void* d, size_t n, int, sockaddr* a, socklen_t*)
{
	auto& cola = Sim::tomas[s_sim_puerto[s]].cola;
	auto mejor = cola.end();
	for (auto p = cola.begin(); p != cola.end(); ++p)
		if (p->cuando <= SimReloj::t && (mejor == cola.end() || p->cuando < mejor->cuando))
			mejor = p;
	if (mejor == cola.end())
		return -1;
	const size_t cuanto = std::min(n, mejor->datos.size());
	std::memcpy(d, mejor->datos.data(), cuanto);
	std::memcpy(a, &mejor->de, sizeof(mejor->de));
	cola.erase(mejor);
	return static_cast<ssize_t>(cuanto);
}
inline int sim_poll(pollfd* f, nfds_t, int ms)
{
	Sim::Toma& t = Sim::tomas[s_sim_puerto[f->fd]];
	int64_t espera = ms * 1000000ll;
	for (const Sim::Paquete& p : t.cola)
		espera = std::min(espera, std::max<int64_t>(0, p.cuando - SimReloj::t));
	Sim::Duerme(espera, &t);
	Sim::Duerme(150000); // what the console's own thread takes to go on
	return 1;
}
inline int sim_usleep(useconds_t us) { return Sim::Duerme(us * 1000ll), 0; }
inline int sim_close(int s) { return s >= 1000 ? (Sim::tomas.erase(s_sim_puerto[s]), 0) : close(s); }
