// SPDX-License-Identifier: GPL-3.0+
#pragma once
#include "GamePlatform.h"
#include <atomic>
#include <cstddef>
#include <functional>
#include <pthread.h>
#include <string>
#include <vector>

// Shared native HTTPS path used by covers and the release checker. Keeping one
// SceHttp context avoids reinitializing SceNet/SceSsl when both run together.
namespace PS4CoverHttp
{
	bool Get(const std::string& url, const char* user_agent, std::vector<unsigned char>& bytes,
		size_t max_bytes);
	// Forja SX2: a large download (the updater's package). Follows redirects (GitHub's release assets redirect to their
	// storage host) and hands each chunk to `sink`, which returns false to stop. `total` gets the Content-Length, or 0.
	// Gives up after `deadline_s` seconds in all; `error` says why it failed.
	bool Stream(const std::string& url, const char* user_agent, const std::function<bool(const unsigned char*, size_t)>& sink,
		size_t& total, unsigned deadline_s, std::string& error);
	// Forja SX2 (compilation 77): sends `body` with POST (a player's report, ForjaReport.cpp). `http` gets the status code and
	// `response` up to 16 KB of the answer; true for a 2xx answer. No redirects; 8 s to connect, 20 s for the answer.
	bool Post(const std::string& url, const char* user_agent, const std::string& content_type, const std::string& body, int& http,
		std::string& response);
	// 570 in the app: several requests to one server, on one connection (ForjaLogros.cpp). One thread's.
	class Session
	{
	public:
		explicit Session(const char* user_agent, unsigned wait_s = 0); // wait_s: the most for each step, instead of 6 to 15 s
		~Session();
		Session(const Session&) = delete;
		Session& operator=(const Session&) = delete;
		// post: a form's text, or null to GET. True when the whole answer came, whatever its status code says.
		bool Ask(const std::string& url, const std::string* post, int& http, std::vector<unsigned char>& body, size_t max_bytes);
		void Close(); // the connection; the next request opens another
		// After an Ask without an answer (630 in the app): the PS4's error, and whether the certificate isn't of the console's date.
		int Error() const { return m_error; }
		bool BadDate() const { return m_bad_date; }

	private:
		std::string m_agent, m_origin;
		unsigned m_wait_s = 0;
		int m_template = -1, m_connection = -1, m_error = 0;
		bool m_bad_date = false;
	};
}

// (AI-assisted) One menu-owned request; no detached work or GPU access.
class DiscCoverDownload
{
public:
	~DiscCoverDownload();
	// cache_name is the launcher title stem. When omitted, the serial is used.
	bool Start(const std::string& serial, const std::string& cache_name = {}, GamePlatform platform = GamePlatform::PS2);
	bool Collect();
	void Cancel() { m_cancel.store(true); }
	bool Active() const { return m_active; }
	const std::string& Serial() const { return m_serial; }
	bool Succeeded() const { return m_success; } // Read only after Collect().
private:
	void Run();
	pthread_t m_thread{};
	std::atomic<bool> m_cancel{false}, m_done{false};
	bool m_active = false, m_success = false;
	std::string m_serial;
	std::string m_cache_name;
	GamePlatform m_platform = GamePlatform::PS2;
};


