// SPDX-License-Identifier: GPL-3.0+
// Forja SX2 (566 in the app): the Sala LAN's key without sending it. The host answers whoever knocks with a number of that address and
// minute (Ticket); who wants in sends back that number and a proof made with the key (Proof). Nobody on the way sees the key, and a proof
// heard on the way is of no use from another address nor two minutes later. SHA-256 and HMAC as in FIPS 180-4 and RFC 2104; no PCSX2 here,
// so the PC tests it (tools/lan/clave.cpp).
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace ForjaLanClave
{
	using Digest = std::array<uint8_t, 32>;
	using Number = std::array<uint8_t, 16>;

	class Sha256
	{
	public:
		void Add(const void* data, size_t size)
		{
			const uint8_t* p = static_cast<const uint8_t*>(data);
			m_total += size;
			while (size > 0)
			{
				const size_t part = size < 64 - m_used ? size : 64 - m_used;
				std::memcpy(m_block + m_used, p, part);
				m_used += part;
				p += part;
				size -= part;
				if (m_used == 64)
				{
					Block();
					m_used = 0;
				}
			}
		}
		Digest End()
		{
			const uint64_t bits = m_total * 8;
			const uint8_t one = 0x80, zero = 0;
			Add(&one, 1);
			while (m_used != 56)
				Add(&zero, 1);
			uint8_t length[8];
			for (int i = 0; i < 8; i++)
				length[i] = static_cast<uint8_t>(bits >> (56 - 8 * i));
			Add(length, 8);
			Digest out;
			for (int i = 0; i < 32; i++)
				out[i] = static_cast<uint8_t>(m_state[i / 4] >> (24 - 8 * (i % 4)));
			return out;
		}

	private:
		static uint32_t Turn(uint32_t v, int n) { return (v >> n) | (v << (32 - n)); }
		void Block()
		{
			static constexpr uint32_t K[64] = {0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
				0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786, 0x0fc19dc6,
				0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da, 0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147,
				0x06ca6351, 0x14292967, 0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85, 0xa2bfe8a1,
				0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070, 0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5,
				0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7,
				0xc67178f2};
			uint32_t w[64];
			for (int i = 0; i < 16; i++)
				w[i] = static_cast<uint32_t>(m_block[i * 4]) << 24 | static_cast<uint32_t>(m_block[i * 4 + 1]) << 16 |
				       static_cast<uint32_t>(m_block[i * 4 + 2]) << 8 | m_block[i * 4 + 3];
			for (int i = 16; i < 64; i++)
				w[i] = w[i - 16] + (Turn(w[i - 15], 7) ^ Turn(w[i - 15], 18) ^ (w[i - 15] >> 3)) + w[i - 7] +
				       (Turn(w[i - 2], 17) ^ Turn(w[i - 2], 19) ^ (w[i - 2] >> 10));
			uint32_t s[8];
			std::memcpy(s, m_state, sizeof(s));
			for (int i = 0; i < 64; i++)
			{
				const uint32_t a = s[7] + (Turn(s[4], 6) ^ Turn(s[4], 11) ^ Turn(s[4], 25)) + ((s[4] & s[5]) ^ (~s[4] & s[6])) + K[i] + w[i];
				const uint32_t b = (Turn(s[0], 2) ^ Turn(s[0], 13) ^ Turn(s[0], 22)) + ((s[0] & s[1]) ^ (s[0] & s[2]) ^ (s[1] & s[2]));
				std::memmove(s + 1, s, 7 * sizeof(uint32_t));
				s[4] += a;
				s[0] = a + b;
			}
			for (int i = 0; i < 8; i++)
				m_state[i] += s[i];
		}

		uint32_t m_state[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
		uint8_t m_block[64] = {};
		size_t m_used = 0;
		uint64_t m_total = 0;
	};

	inline Digest Hmac(const void* key, size_t key_size, const void* data, size_t size)
	{
		uint8_t pad[64] = {};
		if (key_size > 64)
		{
			Sha256 h;
			h.Add(key, key_size);
			const Digest d = h.End();
			std::memcpy(pad, d.data(), d.size());
		}
		else if (key_size > 0)
			std::memcpy(pad, key, key_size);
		for (uint8_t& b : pad)
			b ^= 0x36;
		Sha256 inner;
		inner.Add(pad, 64);
		inner.Add(data, size);
		const Digest d = inner.End();
		for (uint8_t& b : pad)
			b ^= 0x36 ^ 0x5c;
		Sha256 outer;
		outer.Add(pad, 64);
		outer.Add(d.data(), d.size());
		return outer.End();
	}

	// PBKDF2-HMAC-SHA256's first block, 4096 turns: trying keys against a proof heard on the way costs that much for each one.
	inline Digest Stretch(const std::string& key)
	{
		static constexpr char salt[] = "Forja SX2 Sala LAN\0\0\0\1"; // and the block's number
		Digest turn = Hmac(key.data(), key.size(), salt, sizeof(salt) - 1), sum = turn;
		for (int i = 1; i < 4096; i++)
		{
			turn = Hmac(key.data(), key.size(), turn.data(), turn.size());
			for (size_t b = 0; b < sum.size(); b++)
				sum[b] ^= turn[b];
		}
		return sum;
	}

	// The host's number for an address (4 bytes and the port's 2) in a minute: nothing to remember of who only knocks.
	inline Number Ticket(const Digest& secret, const uint8_t address[6], uint64_t minute)
	{
		uint8_t text[14];
		std::memcpy(text, address, 6);
		for (int i = 0; i < 8; i++)
			text[6 + i] = static_cast<uint8_t>(minute >> (8 * i));
		const Digest d = Hmac(secret.data(), secret.size(), text, sizeof(text));
		Number out;
		std::memcpy(out.data(), d.data(), out.size());
		return out;
	}

	inline bool Same(const uint8_t* a, const uint8_t* b, size_t size)
	{
		uint8_t different = 0;
		for (size_t i = 0; i < size; i++)
			different |= a[i] ^ b[i];
		return different == 0;
	}

	inline bool GoodTicket(const Digest& secret, const uint8_t address[6], uint64_t minute, const uint8_t* number)
	{
		return Same(Ticket(secret, address, minute).data(), number, 16) || (minute > 0 && Same(Ticket(secret, address, minute - 1).data(), number, 16));
	}

	// What shows that one has the key: over the host's number, the PS2's MAC and the game.
	inline Digest Proof(const Digest& stretched, const uint8_t number[16], const uint8_t mac[6], const std::string& serial)
	{
		std::vector<uint8_t> text(number, number + 16);
		text.insert(text.end(), mac, mac + 6);
		text.insert(text.end(), serial.begin(), serial.end());
		return Hmac(stretched.data(), stretched.size(), text.data(), text.size());
	}
} // namespace ForjaLanClave
