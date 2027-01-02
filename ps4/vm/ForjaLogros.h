// SPDX-License-Identifier: GPL-3.0+
// Forja SX2, 570 in the app (players: "necesitamos que tenga RetroAchievements"): RetroAchievements, on PCSX2's own client
// (pcsx2/Achievements.cpp, rcheevos). Here is what the PS4 has to give it: the requests on threads of their own (HTTPDownloader), the account,
// the badges and the notices. Always their Casual mode: the Hardcore one is for the emulators RetroAchievements has approved.
#pragma once
#include <atomic>
#include <cstdint>
#include <string>
#include <vector>

struct ImTextureData;

namespace ForjaLogros
{
	// /data/ForjaSX2/logros.ini. The password is never kept: the server gives a token for it, and neither goes in a log or a report.
	struct Cuenta
	{
		std::string usuario, token;
		std::string servidor; // the lab's own server, by hand in the file; empty: retroachievements.org
		bool activo = true, sonido = true;
	};
	Cuenta Leer();
	bool Guardar(const Cuenta& cuenta);
	void Vencio(); // the server doesn't take the token any more: it goes, and the library asks to sign in again

	std::string Agente(); // "ForjaSX2/1.13.168 (PS4 13.02) rcheevos/12.4"
	void Sistema(const std::string& version); // main.cpp, at the start: the console's software, "13.020.000"

	// The library's: user and password for a token, on a thread of its own. One at a time.
	enum class Entrada
	{
		Nada,
		Entrando,
		Dentro, // the account is saved
		ClaveMala,
		SinRed, // its message: the PS4's error, if there is one
		Fecha, // 630 in the app: no secure page opens with the console's date
		Muchas, // too many tries: the server wants a pause
		SinGuardar, // the account is good, and the file couldn't be written
		Fallo, // the server said something else: its message
	};
	bool Entrar(const std::string& usuario, std::string clave);
	Entrada ComoVa(std::string& mensaje);
	void Olvidar(); // the result, once shown

	// The game's, for the menu's row and list (CPU thread).
	enum class Estado
	{
		SinCuenta,
		Apagado,
		EnSala, // in a room: the game is everybody's
		Conectando,
		SinRed,
		Vencida, // the token isn't good any more
		NoReconocido,
		SinLogros,
		Listo,
	};
	struct Resumen
	{
		unsigned ganados = 0, total = 0, puntos = 0, puntos_total = 0;
	};
	struct Logro
	{
		uint32_t id = 0;
		std::string titulo, detalle, avance; // avance: "12/50"
		std::string icono, icono_url; // its badge's file and where it comes from
		unsigned puntos = 0;
		bool ganado = false;
	};
	extern Estado g_apagado; // why there is no client in this game: SinCuenta, Apagado or EnSala
	extern std::atomic<unsigned> g_cambios; // goes up when what the row shows may be another thing
	std::string TextoResumen(const Resumen& r);
	std::string TextoGanado(unsigned puntos);
	std::string TextoCompleto();
	std::string TextoConexion(bool volvio, bool titulo);
	std::string TextoSinEntrar(bool vencida, bool titulo);
	std::string TextoNoGuardado();

	// The badges, on their own thread so that the game's requests never wait for a picture: it brings it if it isn't in the console, and opens it.
	void PedirIcono(const std::string& archivo, const std::string& url);
	ImTextureData* Textura(const std::string& archivo); // GS thread; null until it is ready
	void SoltarTexturas(); // GS thread, before ImGui's context goes: the GS opens again with another device after an error

	// The notices over the game (GS thread; ImGuiFullscreen::AddNotification fills them, GameMenu.cpp draws them).
	struct Aviso
	{
		std::string clave, cabeza, titulo, texto, icono;
		float segundos = 5.0f;
		uint64_t desde = 0; // when it was first drawn; 0: not yet
	};
	std::vector<Aviso>& Avisos();
	void Avisar(Aviso aviso);

	void ProbarRed(const std::string& md5); // the lab's: the real server, without an account: a game by its hash, and a badge

	bool Sonar(); // two short notes of our own, for an achievement
} // namespace ForjaLogros
