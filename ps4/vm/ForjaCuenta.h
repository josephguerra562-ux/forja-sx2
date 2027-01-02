// SPDX-License-Identifier: GPL-3.0+
// Forja SX2, 630 in the app: the RetroAchievements account's entrance, from what the player wrote to what the menu says, with the network as a
// function: ForjaLogros.cpp gives it the PS4's, and tools/logros/ a socket to a server made in the PC. Neither the password nor the token go in a log.
#pragma once
#include "ForjaLogros.h"
#include "rc_api_request.h"
#include "rc_api_user.h"
#include <algorithm>
#include <ctime>
#include <functional>
#include <string>
#include <vector>

namespace ForjaLogros
{
	// How a request without a whole answer ended.
	struct SinRespuesta
	{
		int error = 0; // the PS4's
		bool certificado = false; // the server's certificate isn't of this date
	};
	// True when the whole answer came, whatever its status code says.
	using Pedir = std::function<bool(const std::string& url, const std::string& post, int& http, std::vector<unsigned char>& body, SinRespuesta& why)>;

	// Before this version was made, or far after: the console's date is wrong, and no secure page opens with it (a certificate has its dates).
	inline bool FechaMala(std::time_t now) { return now < 1798588800 /* 2026-12-30 */ || now > 2082758400 /* 2036 */; }

	struct Dicho
	{
		Entrada como = Entrada::Fallo;
		std::string mensaje; // the server's own words, or an error's number
		int result = 0, http = 0;
	};

	// `clave` ends empty. With Entrada::Dentro, `cuenta` has the name and the token, not saved yet.
	inline Dicho PedirEntrada(const std::string& usuario, std::string& clave, Cuenta& cuenta, const Pedir& pedir, std::time_t now)
	{
		Dicho out;
		const auto borra = [](std::string& text) {
			std::fill(text.begin(), text.end(), '\0');
			text.clear();
		};
		rc_api_login_request_t params{};
		params.username = usuario.c_str();
		params.password = clave.c_str();
		rc_api_host_t host{};
		host.host = cuenta.servidor.c_str();
		rc_api_request_t request{};
		out.result = cuenta.servidor.empty() ? rc_api_init_login_request(&request, &params) : rc_api_init_login_request_hosted(&request, &params, &host);
		std::string post = out.result == RC_OK && request.post_data ? request.post_data : "";
		const std::string url = out.result == RC_OK && request.url ? request.url : "";
		rc_api_destroy_request(&request);
		borra(clave);
		if (out.result != RC_OK || url.empty())
			return out;
		std::vector<unsigned char> body;
		SinRespuesta why;
		const bool answered = pedir(url, post, out.http, body, why);
		borra(post);
		if (!answered)
		{
			out.como = why.certificado || FechaMala(now) ? Entrada::Fecha : Entrada::SinRed;
			if (why.error)
			{
				char number[24];
				std::snprintf(number, sizeof(number), "0x%08x", static_cast<unsigned>(why.error));
				out.mensaje = number;
			}
			return out;
		}
		rc_api_server_response_t said{};
		body.push_back(0); // rcheevos looks at the first byte even when there is none
		said.body = reinterpret_cast<const char*>(body.data());
		said.body_length = body.size() - 1;
		said.http_status_code = out.http;
		rc_api_login_response_t login{};
		out.result = rc_api_process_login_server_response(&login, &said);
		if (out.result == RC_OK && login.response.succeeded && login.username && login.api_token)
		{
			cuenta.usuario = login.username;
			cuenta.token = login.api_token;
			cuenta.activo = true;
			out.como = Entrada::Dentro;
		}
		else
		{
			// "Access denied" isn't a wrong password: the server says why (an e-mail address not confirmed yet), and so does the menu.
			const bool refused = out.result == RC_INVALID_CREDENTIALS || out.result == RC_EXPIRED_TOKEN || (out.http == 401 && out.result != RC_ACCESS_DENIED);
			out.como = refused ? Entrada::ClaveMala : out.http == 429 ? Entrada::Muchas : Entrada::Fallo;
			if (login.response.error_message && out.http < 500) // a proxy's page says nothing to the player
				out.mensaje = login.response.error_message;
		}
		rc_api_destroy_login_response(&login);
		std::fill(body.begin(), body.end(), 0);
		return out;
	}
} // namespace ForjaLogros
