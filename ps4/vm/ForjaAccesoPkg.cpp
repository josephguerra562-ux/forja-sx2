// SPDX-License-Identifier: GPL-3.0+
// Forja SX2 1.16 (665): see ForjaAccesoPkg.h. The format is LibOrbisPkg's (LGPL-3.0), read from the SDK's own copy.
#include "ForjaAccesoPkg.h"
#include "ForjaAccesoClaves.h"
#include "ForjaLanClave.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <zlib.h>

namespace
{
	using u8 = std::uint8_t;
	using u32 = std::uint32_t;
	using u64 = std::uint64_t;
	using Hash = std::array<u8, 32>;
	using ForjaLanClave::Sha256;

	constexpr std::size_t Bloque = 65536;
	constexpr std::size_t Sector = 4096;
	constexpr std::size_t Cuerpo = 0x80000; // where the file system starts
	constexpr const char* Clave = "00000000000000000000000000000000"; // the passcode of every fake package

	u32 Be32(const u8* p) { return u32(p[0]) << 24 | u32(p[1]) << 16 | u32(p[2]) << 8 | p[3]; }
	u32 Le32(const u8* p) { return u32(p[3]) << 24 | u32(p[2]) << 16 | u32(p[1]) << 8 | p[0]; }
	u64 Be64(const u8* p) { return u64(Be32(p)) << 32 | Be32(p + 4); }
	u64 Le64(const u8* p) { return u64(Le32(p + 4)) << 32 | Le32(p); }
	void PonerBe32(u8* p, u32 v)
	{
		for (int i = 0; i < 4; i++)
			p[i] = u8(v >> (24 - 8 * i));
	}

	Hash Huella(const void* data, std::size_t size)
	{
		Sha256 sha;
		sha.Add(data, size);
		return sha.End();
	}

	Hash Hmac(const Hash& key, const void* data, std::size_t size)
	{
		return ForjaLanClave::Hmac(key.data(), key.size(), data, size);
	}

	// AES-128, a round at a time with tables made at the first use.
	struct TablasAes
	{
		u8 caja[256], inversa[256];
		u32 ida[256], vuelta[256];
		TablasAes()
		{
			u8 p = 1, q = 1;
			do
			{
				p = u8(p ^ (p << 1) ^ (p & 0x80 ? 0x1b : 0));
				q ^= u8(q << 1);
				q ^= u8(q << 2);
				q ^= u8(q << 4);
				if (q & 0x80)
					q ^= 0x09;
				const auto rot = [](u8 v, int n) { return u8(v << n | v >> (8 - n)); };
				caja[p] = u8(q ^ rot(q, 1) ^ rot(q, 2) ^ rot(q, 3) ^ rot(q, 4) ^ 0x63);
			} while (p != 1);
			caja[0] = 0x63;
			for (int i = 0; i < 256; i++)
				inversa[caja[i]] = u8(i);
			for (int i = 0; i < 256; i++)
			{
				const u8 s = caja[i], v = inversa[i];
				ida[i] = u32(Por(s, 2)) | u32(s) << 8 | u32(s) << 16 | u32(Por(s, 3)) << 24;
				vuelta[i] = u32(Por(v, 14)) | u32(Por(v, 9)) << 8 | u32(Por(v, 13)) << 16 | u32(Por(v, 11)) << 24;
			}
		}
		static u8 Por(u8 a, u8 b)
		{
			u8 r = 0;
			for (; b; b >>= 1, a = u8(a << 1 ^ (a & 0x80 ? 0x1b : 0)))
				if (b & 1)
					r ^= a;
			return r;
		}
	};
	const TablasAes& Tablas()
	{
		static const TablasAes tablas;
		return tablas;
	}
	u32 Girar(u32 v, int n) { return n ? v << n | v >> (32 - n) : v; }

	class Aes
	{
	public:
		explicit Aes(const u8* key)
		{
			const TablasAes& t = Tablas();
			u8 bytes[176];
			std::memcpy(bytes, key, 16);
			u8 rcon = 1;
			for (int i = 16; i < 176; i += 4)
			{
				u8 w[4];
				std::memcpy(w, bytes + i - 4, 4);
				if (i % 16 == 0)
				{
					const u8 first = w[0];
					w[0] = u8(t.caja[w[1]] ^ rcon);
					w[1] = t.caja[w[2]];
					w[2] = t.caja[w[3]];
					w[3] = t.caja[first];
					rcon = u8(rcon << 1 ^ (rcon & 0x80 ? 0x1b : 0));
				}
				for (int k = 0; k < 4; k++)
					bytes[i + k] = u8(bytes[i + k - 16] ^ w[k]);
			}
			for (int i = 0; i < 44; i++)
				m_ida[i] = Le32(bytes + i * 4);
			// The equivalent inverse cipher's keys: those in the middle through the inverse MixColumns.
			for (int r = 0; r <= 10; r++)
				for (int c = 0; c < 4; c++)
				{
					const u32 k = m_ida[(10 - r) * 4 + c];
					u32 v = k;
					if (r != 0 && r != 10)
						v = t.vuelta[t.caja[k & 255]] ^ Girar(t.vuelta[t.caja[k >> 8 & 255]], 8) ^
							Girar(t.vuelta[t.caja[k >> 16 & 255]], 16) ^ Girar(t.vuelta[t.caja[k >> 24]], 24);
					m_vuelta[r * 4 + c] = v;
				}
		}
		void Cifrar(const u8* in, u8* out) const { Rondas(in, out, m_ida, Tablas().ida, Tablas().caja, 1); }
		void Descifrar(const u8* in, u8* out) const { Rondas(in, out, m_vuelta, Tablas().vuelta, Tablas().inversa, 3); }

	private:
		static void Rondas(const u8* in, u8* out, const u32* keys, const u32* table, const u8* box, int step)
		{
			u32 s[4], n[4];
			for (int c = 0; c < 4; c++)
				s[c] = Le32(in + c * 4) ^ keys[c];
			for (int r = 1; r < 10; r++)
			{
				for (int c = 0; c < 4; c++)
					n[c] = table[s[c] & 255] ^ Girar(table[s[(c + step) & 3] >> 8 & 255], 8) ^ Girar(table[s[(c + 2) & 3] >> 16 & 255], 16) ^
						Girar(table[s[(c + 3 * step) & 3] >> 24], 24) ^ keys[r * 4 + c];
				std::memcpy(s, n, sizeof(s));
			}
			for (int c = 0; c < 4; c++)
			{
				const u32 v = (u32(box[s[c] & 255]) | u32(box[s[(c + step) & 3] >> 8 & 255]) << 8 | u32(box[s[(c + 2) & 3] >> 16 & 255]) << 16 |
							   u32(box[s[(c + 3 * step) & 3] >> 24]) << 24) ^ keys[40 + c];
				for (int k = 0; k < 4; k++)
					out[c * 4 + k] = u8(v >> 8 * k);
			}
		}
		u32 m_ida[44], m_vuelta[44];
	};

	void CbcCifrar(u8* data, std::size_t size, const u8* key, const u8* iv)
	{
		const Aes aes(key);
		u8 chain[16];
		std::memcpy(chain, iv, 16);
		for (std::size_t i = 0; i + 16 <= size; i += 16)
		{
			for (int k = 0; k < 16; k++)
				data[i + k] ^= chain[k];
			aes.Cifrar(data + i, data + i);
			std::memcpy(chain, data + i, 16);
		}
	}

	// AES-XTS over 4 KiB sectors, numbered from the file system's start.
	class Xts
	{
	public:
		Xts(const Hash& key)
			: m_tweak(key.data())
			, m_data(key.data() + 16)
		{
		}
		void Bloque64K(u8* data, u64 block, bool encrypt) const
		{
			for (std::size_t s = 0; s < Bloque / Sector; s++)
				Uno(data + s * Sector, block * (Bloque / Sector) + s, encrypt);
		}

	private:
		void Uno(u8* data, u64 sector, bool encrypt) const
		{
			u8 t[16] = {};
			for (int i = 0; i < 8; i++)
				t[i] = u8(sector >> 8 * i);
			m_tweak.Cifrar(t, t);
			for (std::size_t i = 0; i < Sector; i += 16)
			{
				for (int k = 0; k < 16; k++)
					data[i + k] ^= t[k];
				if (encrypt)
					m_data.Cifrar(data + i, data + i);
				else
					m_data.Descifrar(data + i, data + i);
				for (int k = 0; k < 16; k++)
					data[i + k] ^= t[k];
				u8 carry = 0;
				for (int k = 0; k < 16; k++)
				{
					const u8 next = t[k] >> 7;
					t[k] = u8(t[k] << 1 | carry);
					carry = next;
				}
				if (carry)
					t[0] ^= 0x87;
			}
		}
		Aes m_tweak, m_data;
	};

	// 2048-bit numbers, 32 limbs of 64 bits, the low one first; Montgomery's product.
	struct Grande
	{
		u64 v[32] = {};
	};
	class Modulo
	{
	public:
		explicit Modulo(const u8* bytes)
		{
			m_n = Leer(bytes);
			u64 inverse = 1;
			for (int i = 0; i < 6; i++)
				inverse *= 2 - m_n.v[0] * inverse;
			m_menos = 0 - inverse;
			// R^2 mod n: 1 doubled 4096 times.
			m_r2.v[0] = 1;
			for (int i = 0; i < 4096; i++)
			{
				const u64 top = m_r2.v[31] >> 63;
				for (int k = 31; k > 0; k--)
					m_r2.v[k] = m_r2.v[k] << 1 | m_r2.v[k - 1] >> 63;
				m_r2.v[0] <<= 1;
				if (top || Mayor(m_r2))
					Restar(m_r2);
			}
		}
		// base^exponent, all of them 256 bytes with the high one first.
		void Elevar(const u8* base, const u8* exponent, u8* out) const
		{
			Grande one;
			one.v[0] = 1;
			const Grande b = Por(Leer(base), m_r2);
			Grande r = Por(one, m_r2);
			bool started = false;
			for (int i = 0; i < 2048; i++)
			{
				if (started)
					r = Por(r, r);
				if (exponent[i / 8] >> (7 - i % 8) & 1)
				{
					r = Por(r, b);
					started = true;
				}
			}
			r = Por(r, one);
			for (int i = 0; i < 256; i++)
				out[255 - i] = u8(r.v[i / 8] >> 8 * (i % 8));
		}

	private:
		static Grande Leer(const u8* bytes)
		{
			Grande g;
			for (int i = 0; i < 256; i++)
				g.v[i / 8] |= u64(bytes[255 - i]) << 8 * (i % 8);
			return g;
		}
		bool Mayor(const Grande& a) const
		{
			for (int i = 31; i >= 0; i--)
				if (a.v[i] != m_n.v[i])
					return a.v[i] > m_n.v[i];
			return true;
		}
		void Restar(Grande& a) const
		{
			u64 borrow = 0;
			for (int i = 0; i < 32; i++)
			{
				const unsigned __int128 d = static_cast<unsigned __int128>(a.v[i]) - m_n.v[i] - borrow;
				a.v[i] = u64(d);
				borrow = u64(d >> 64) & 1;
			}
		}
		Grande Por(const Grande& a, const Grande& b) const
		{
			u64 t[34] = {};
			for (int i = 0; i < 32; i++)
			{
				unsigned __int128 c = 0;
				for (int k = 0; k < 32; k++)
				{
					c += static_cast<unsigned __int128>(a.v[k]) * b.v[i] + t[k];
					t[k] = u64(c);
					c >>= 64;
				}
				c += t[32];
				t[32] = u64(c);
				t[33] = u64(c >> 64);
				const u64 m = t[0] * m_menos;
				c = static_cast<unsigned __int128>(m) * m_n.v[0] + t[0];
				c >>= 64;
				for (int k = 1; k < 32; k++)
				{
					c += static_cast<unsigned __int128>(m) * m_n.v[k] + t[k];
					t[k - 1] = u64(c);
					c >>= 64;
				}
				c += t[32];
				t[31] = u64(c);
				t[32] = t[33] + u64(c >> 64);
			}
			Grande r;
			std::memcpy(r.v, t, sizeof(r.v));
			if (t[32] || Mayor(r))
				Restar(r);
			return r;
		}
		Grande m_n, m_r2;
		u64 m_menos = 0;
	};

	// MT19937 started from an array of words, as LibOrbisPkg fills the padding (so the same package comes out every time).
	class Mersenne
	{
	public:
		explicit Mersenne(const u32 (&key)[8])
		{
			m_s[0] = 19650218u;
			for (int i = 1; i < 624; i++)
				m_s[i] = 1812433253u * (m_s[i - 1] ^ m_s[i - 1] >> 30) + u32(i);
			int i = 1, j = 0;
			for (int k = 0; k < 624; k++)
			{
				m_s[i] = (m_s[i] ^ (m_s[i - 1] ^ m_s[i - 1] >> 30) * 1664525u) + key[j] + u32(j);
				j = (j + 1) % 8;
				if (++i == 624)
				{
					m_s[0] = m_s[623];
					i = 1;
				}
			}
			for (int k = 0; k < 623; k++)
			{
				m_s[i] = (m_s[i] ^ (m_s[i - 1] ^ m_s[i - 1] >> 30) * 1566083941u) - u32(i);
				if (++i == 624)
				{
					m_s[0] = m_s[623];
					i = 1;
				}
			}
			m_s[0] = 0x80000000u;
		}
		u32 Siguiente()
		{
			if (m_i == 624)
			{
				for (int k = 0; k < 624; k++)
				{
					const u32 y = (m_s[k] & 0x80000000u) | (m_s[(k + 1) % 624] & 0x7fffffffu);
					m_s[k] = m_s[(k + 397) % 624] ^ y >> 1 ^ (y & 1 ? 0x9908b0dfu : 0u);
				}
				m_i = 0;
			}
			u32 y = m_s[m_i++];
			y ^= y >> 11;
			y ^= y << 7 & 0x9d2c5680u;
			y ^= y << 15 & 0xefc60000u;
			return y ^ y >> 18;
		}

	private:
		u32 m_s[624];
		int m_i = 624;
	};

	// Crypto.RSA2048EncryptKey: 32 bytes under a public key, with a padding that comes from both.
	void RsaPublica(const u8* modulus, const u8* key, u8* out)
	{
		u8 seed_in[288];
		std::memcpy(seed_in, modulus, 256);
		std::memcpy(seed_in + 256, key, 32);
		const Hash once = Huella(seed_in, sizeof(seed_in));
		const Hash seed = Huella(once.data(), once.size());
		u32 words[8];
		for (int i = 0; i < 8; i++)
			words[i] = Be32(seed.data() + i * 4);
		Mersenne mt(words);
		u8 block[256] = {};
		block[1] = 2;
		std::memcpy(block + 224, key, 32);
		for (int filled = 2; filled < 223;)
		{
			u8 raw[48];
			for (int i = 0; i < 12; i++)
				PonerBe32(raw + i * 4, mt.Siguiente());
			const Hash h = Huella(raw, sizeof(raw));
			for (int i = 0; i < 32 && filled < 223; i++)
				if (h[i])
					block[filled++] = h[i];
		}
		static constexpr auto e = [] {
			std::array<u8, 256> v{};
			v[253] = 1;
			v[255] = 1;
			return v;
		}();
		Modulo(modulus).Elevar(block, e.data(), out);
	}

	// Crypto.RSA2048SignSha256 with the debug licence's key (PKCS #1 v1.5).
	void RsaFirma(const Hash& hash, u8* out)
	{
		static constexpr u8 der[19] = {0x30, 0x31, 0x30, 0x0d, 0x06, 0x09, 0x60, 0x86, 0x48, 0x01, 0x65, 0x03, 0x04, 0x02, 0x01, 0x05, 0x00, 0x04, 0x20};
		u8 block[256];
		std::memset(block, 0xff, sizeof(block));
		block[0] = 0;
		block[1] = 1;
		block[256 - 32 - 19 - 1] = 0;
		std::memcpy(block + 256 - 32 - 19, der, 19);
		std::memcpy(block + 256 - 32, hash.data(), 32);
		Modulo(ForjaAccesoClaves::LicenciaModulo).Elevar(block, ForjaAccesoClaves::LicenciaExponente, out);
	}

	// Crypto.ComputeKeys: the package's key number `index`.
	Hash ClaveDe(const std::string& content_id, u32 index)
	{
		u8 all[96], number[4], id[48] = {};
		PonerBe32(number, index);
		std::memcpy(id, content_id.data(), std::min<std::size_t>(content_id.size(), 48));
		const Hash a = Huella(number, 4), b = Huella(id, 48);
		std::memcpy(all, a.data(), 32);
		std::memcpy(all + 32, b.data(), 32);
		std::memcpy(all + 64, Clave, 32);
		return Huella(all, 96);
	}

	// Crypto.PfsGenCryptoKey: 1, the encryption's; 2, the signatures'.
	Hash ClavePfs(const Hash& ekpfs, const u8* superblock, u32 index)
	{
		u8 data[20] = {u8(index), 0, 0, 0};
		std::memcpy(data + 4, superblock + 0x370, 16);
		return Hmac(ekpfs, data, sizeof(data));
	}

	// The file system's signatures (PfsBuilder: 32 bytes and the block's number), from the data up to the superblock.
	class Firmador
	{
	public:
		Firmador(std::vector<u8>& image, const Hash& key, std::vector<bool>& used)
			: m_image(image)
			, m_key(key)
			, m_used(used)
		{
		}
		bool Todo(std::string& error)
		{
			const std::size_t blocks = m_image.size() / Bloque;
			const u64 inodes = Le64(&m_image[0x30]), inode_blocks = Le64(&m_image[0x40]);
			constexpr std::size_t inode_size = 0x2c8, per_block = Bloque / inode_size;
			// Two of LibOrbisPkg's own limits for a package this small: the inodes in one block, and one indirect block each.
			if (inode_blocks != 1 || inodes == 0 || inodes > per_block || blocks < 2)
			{
				error = "inodos";
				return false;
			}
			m_used[0] = m_used[1] = true;
			for (u64 i = 0; i < inodes; i++)
			{
				const std::size_t inode = Bloque + i * inode_size;
				u32 left = Le32(&m_image[inode + 0x60]);
				for (int d = 0; d < 12 && left > 0; d++, left--)
					if (!Una(inode + 0x64 + d * 36))
						return error = "bloque directo", false;
				if (left == 0)
					continue;
				const std::size_t slot = inode + 0x64 + 12 * 36;
				const u32 indirect = Le32(&m_image[slot + 32]);
				if (left > Bloque / 36 || indirect < 2 || indirect >= blocks)
					return error = "bloque indirecto", false;
				for (u32 k = 0; k < left; k++)
					if (!Una(std::size_t(indirect) * Bloque + k * 36))
						return error = "bloque de datos", false;
				if (!Una(slot))
					return error = "bloque indirecto", false;
			}
			Poner(0xb8, Bloque, Bloque);
			std::memset(&m_image[0x380], 0, 32); // it is inside what it signs
			Poner(0x380, 0, 0x5a0);
			return true;
		}

	private:
		bool Una(std::size_t slot)
		{
			const u32 block = Le32(&m_image[slot + 32]);
			if (block < 2 || block >= m_image.size() / Bloque || m_used[block])
				return false;
			m_used[block] = true;
			Poner(slot, std::size_t(block) * Bloque, Bloque);
			return true;
		}
		void Poner(std::size_t slot, std::size_t from, std::size_t size)
		{
			const Hash h = Hmac(m_key, &m_image[from], size);
			std::memcpy(&m_image[slot], h.data(), 32);
		}
		std::vector<u8>& m_image;
		const Hash& m_key;
		std::vector<bool>& m_used;
	};

	struct Entrada
	{
		u32 id, offset, size;
		std::size_t meta;
	};

	// The text field `name` of param.sfo, in its place; false if it is missing or does not fit.
	bool PonerSfo(u8* sfo, std::size_t size, const char* name, const std::string& value)
	{
		if (size < 20 || std::memcmp(sfo, "\0PSF", 4) != 0)
			return false;
		const std::size_t keys = Le32(sfo + 8), data = Le32(sfo + 12), count = Le32(sfo + 16);
		if (count > 64 || 20 + count * 16 > size || keys >= size || data >= size)
			return false;
		for (std::size_t i = 0; i < count; i++)
		{
			u8* entry = sfo + 20 + i * 16;
			const std::size_t key = keys + (entry[0] | entry[1] << 8), room = Le32(entry + 8), at = data + Le32(entry + 12);
			if (key >= size || !std::memchr(sfo + key, 0, size - key) || std::strcmp(reinterpret_cast<const char*>(sfo + key), name) != 0)
				continue;
			if (at > size || room > size - at || value.size() + 1 > room)
				return false;
			std::memset(sfo + at, 0, room);
			std::memcpy(sfo + at, value.data(), value.size());
			const u32 length = u32(value.size() + 1);
			for (int k = 0; k < 4; k++)
				entry[4 + k] = u8(length >> 8 * k);
			return true;
		}
		return false;
	}

	bool IdDeTitulo(const std::string& id)
	{
		if (id.size() != 9)
			return false;
		for (int i = 0; i < 9; i++)
			if (i < 4 ? !(id[i] >= 'A' && id[i] <= 'Z') : !(id[i] >= '0' && id[i] <= '9'))
				return false;
		return true;
	}
	bool IdDeContenido(const std::string& id, const std::string& title_id)
	{
		if (id.size() != 36 || id[6] != '-' || id.compare(7, 9, title_id) != 0 || id.compare(16, 4, "_00-") != 0)
			return false;
		for (const char c : id)
			if (!((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_'))
				return false;
		return true;
	}
} // namespace

namespace ForjaAccesoPkg
{
	std::string Recortar(const std::string& texto, std::size_t bytes)
	{
		std::string out;
		for (std::size_t i = 0; i < texto.size();)
		{
			const u8 c = u8(texto[i]);
			const std::size_t length = c < 0x80 ? 1 : c >= 0xc2 && c < 0xe0 ? 2 : c >= 0xe0 && c < 0xf0 ? 3 : c >= 0xf0 && c < 0xf5 ? 4 : 0;
			bool good = length != 0 && i + length <= texto.size() && c >= 0x20 && c != 0x7f;
			for (std::size_t k = 1; good && k < length; k++)
				good = (u8(texto[i + k]) & 0xc0) == 0x80;
			if (!good)
			{
				i++;
				continue;
			}
			if (out.size() + length > bytes)
				break;
			out.append(texto, i, length);
			i += length;
		}
		while (!out.empty() && out.back() == ' ')
			out.pop_back();
		return out;
	}

	bool Crear(const std::vector<u8>& plantilla, const Pedido& pedido, std::vector<u8>& pkg, std::string& error)
	{
		pkg.clear();
		const auto fail = [&](const char* why) {
			error = why;
			pkg.clear();
			pkg.shrink_to_fit();
			return false;
		};
		if (!IdDeTitulo(pedido.title_id) || !IdDeContenido(pedido.content_id, pedido.title_id))
			return fail("identificador");
		const std::string titulo = Recortar(pedido.titulo, 127);
		if (titulo.empty() || pedido.version.size() != 5)
			return fail("titulo o version");
		static constexpr u8 png[8] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n'};
		if (pedido.icono.size() < 64 || pedido.icono.size() > IconoMaximo || std::memcmp(pedido.icono.data(), png, 8) != 0)
			return fail("icono");
		const std::size_t mark = std::strlen(PaginaMarca);
		if (pedido.pagina.empty() || mark + pedido.pagina.size() > PaginaBytes)
			return fail("pagina");

		// The template: PkgTool's header, whose own digest says whether the file is whole up to there.
		if (plantilla.size() < Cuerpo + 8 * Bloque || (plantilla.size() - Cuerpo) % Bloque != 0 || std::memcmp(plantilla.data(), "\x7f" "CNT", 4) != 0)
			return fail("plantilla: no es un paquete");
		const Hash header = Huella(plantilla.data(), 0xfe0);
		if (std::memcmp(header.data(), &plantilla[0xfe0], 32) != 0)
			return fail("plantilla: cabecera");
		const u64 image_size = Be64(&plantilla[0x418]), total = Be64(&plantilla[0x430]);
		if (Be64(&plantilla[0x410]) != Cuerpo || Be64(&plantilla[0x20]) != 0x2000 || Be64(&plantilla[0x28]) != Cuerpo - 0x2000 ||
			total != Cuerpo + image_size || image_size % Bloque != 0 || total > 64 * 1024 * 1024 || plantilla.size() > total)
			return fail("plantilla: medidas");
		const u32 count = Be32(&plantilla[0x10]), table = Be32(&plantilla[0x18]);
		if (count < 8 || count > 64 || table < 0x2000 || table + count * 32 > Cuerpo)
			return fail("plantilla: tabla");
		const Hash body = Huella(&plantilla[0x2000], Cuerpo - 0x2000);
		if (std::memcmp(body.data(), &plantilla[0x160], 32) != 0)
			return fail("plantilla: cuerpo");

		pkg = plantilla;
		pkg.resize(total); // the blocks the template was cut of have nothing but zeros
		std::vector<Entrada> entries(count);
		for (u32 i = 0; i < count; i++)
		{
			const std::size_t meta = table + i * 32;
			entries[i] = {Be32(&pkg[meta]), Be32(&pkg[meta + 16]), Be32(&pkg[meta + 20]), meta};
			if (entries[i].offset < 0x2000 || entries[i].offset > Cuerpo || entries[i].size > Cuerpo - entries[i].offset)
				return fail("plantilla: entrada");
		}
		const auto find = [&](u32 id, std::size_t size) -> Entrada* {
			for (Entrada& e : entries)
				if (e.id == id && (size == 0 || e.size == size))
					return &e;
			return nullptr;
		};
		Entrada* const digests = find(0x1, count * 32);
		Entrada* const keys = find(0x10, 0x800);
		Entrada* const image_key = find(0x20, 0x100);
		Entrada* const general = find(0x80, 0x180);
		Entrada* const metas = find(0x100, count * 32);
		Entrada* const license = find(0x400, 0x400);
		Entrada* const license_info = find(0x401, 0x200);
		Entrada* const sfo = find(0x1000, 0);
		Entrada* const chunk = find(0x1001, 0);
		Entrada* const chunk_sha = find(0x1002, 0);
		Entrada* const icon = find(0x1200, 0);
		if (!digests || !keys || !image_key || !general || !metas || !license || !license_info || !sfo || !chunk || !chunk_sha || !icon ||
			metas->offset != table)
			return fail("plantilla: falta una entrada");
		for (const Entrada& e : entries)
			if (e.offset > icon->offset)
				return fail("plantilla: el icono no es lo ultimo");
		if (pedido.icono.size() > Cuerpo - icon->offset || chunk_sha->size < total / Bloque * 4)
			return fail("no cabe");

		// The file system, open with the template's own keys.
		const std::string old_id(reinterpret_cast<const char*>(&pkg[0x40]), 36);
		std::vector<u8> image(pkg.begin() + Cuerpo, pkg.end());
		const std::size_t have = (plantilla.size() - Cuerpo) / Bloque, blocks = image.size() / Bloque;
		if (Le64(&image[0x38]) != blocks || image[0x1c] != 0x0d) // signed, encrypted, any case in the names
			return fail("plantilla: superbloque");
		{
			const Xts xts(ClavePfs(ClaveDe(old_id, 1), image.data(), 1));
			for (std::size_t b = 1; b < have; b++)
			{
				const u8* const at = &image[b * Bloque];
				if (std::any_of(at, at + Bloque, [](u8 v) { return v != 0; })) // the one block no one uses goes unencrypted
					xts.Bloque64K(&image[b * Bloque], b, false);
			}
		}
		std::size_t page = 0;
		for (std::size_t b = 2; b < have && !page; b++)
			if (std::memcmp(&image[b * Bloque], PaginaMarca, mark) == 0)
				page = b * Bloque;
		if (!page)
			return fail("plantilla: sin la pagina del juego");
		std::memset(&image[page + mark], ' ', PaginaBytes - mark);
		std::memcpy(&image[page + mark], pedido.pagina.data(), pedido.pagina.size());

		const Hash ekpfs = ClaveDe(pedido.content_id, 1);
		std::vector<bool> used(blocks);
		if (!Firmador(image, ClavePfs(ekpfs, image.data(), 2), used).Todo(error))
			return fail(("plantilla: " + error).c_str());
		{
			const Xts xts(ClavePfs(ekpfs, image.data(), 1));
			for (std::size_t b = 1; b < blocks; b++)
				if (used[b])
					xts.Bloque64K(&image[b * Bloque], b, true);
		}
		std::memcpy(&pkg[Cuerpo], image.data(), image.size());

		// The body's entries.
		std::memcpy(&pkg[0x40], pedido.content_id.data(), 36);
		std::memset(&pkg[icon->offset], 0, Cuerpo - icon->offset);
		std::memcpy(&pkg[icon->offset], pedido.icono.data(), pedido.icono.size());
		icon->size = u32(pedido.icono.size());
		PonerBe32(&pkg[icon->meta + 20], icon->size);
		if (!PonerSfo(&pkg[sfo->offset], sfo->size, "TITLE", titulo) || !PonerSfo(&pkg[sfo->offset], sfo->size, "TITLE_ID", pedido.title_id) ||
			!PonerSfo(&pkg[sfo->offset], sfo->size, "CONTENT_ID", pedido.content_id) ||
			!PonerSfo(&pkg[sfo->offset], sfo->size, "APP_VER", pedido.version) || !PonerSfo(&pkg[sfo->offset], sfo->size, "VERSION", pedido.version))
			return fail("param.sfo");
		{
			u8* const from = &pkg[chunk->offset];
			u8* const at = std::search(from, from + chunk->size, old_id.begin(), old_id.end(), [](u8 a, char b) { return a == u8(b); });
			if (at == from + chunk->size)
				return fail("playgo-chunk.dat");
			std::memcpy(at, pedido.content_id.data(), 36);
		}
		{
			u8* const out = &pkg[keys->offset];
			u8 id[48] = {};
			std::memcpy(id, pedido.content_id.data(), 36);
			const Hash seed = Huella(id, 48);
			std::memcpy(out, seed.data(), 32);
			for (u32 i = 0; i < 7; i++)
			{
				const Hash key = ClaveDe(pedido.content_id, i), digest = Huella(key.data(), 32);
				for (int k = 0; k < 32; k++)
					out[32 + i * 32 + k] = digest[k] ^ key[k];
				RsaPublica(ForjaAccesoClaves::Publicas[i], i == 0 ? reinterpret_cast<const u8*>(Clave) : key.data(), out + 256 + i * 256);
			}
		}
		// The three entries that go encrypted, each with its own table row and the package's key.
		const auto close = [&](const Entrada& e) {
			u8 data[64];
			std::memcpy(data, &pkg[e.meta], 32);
			const Hash key = ClaveDe(pedido.content_id, Be32(&pkg[e.meta + 12]) >> 12 & 15);
			std::memcpy(data + 32, key.data(), 32);
			const Hash both = Huella(data, 64);
			CbcCifrar(&pkg[e.offset], e.size, both.data() + 16, both.data());
		};
		RsaPublica(ForjaAccesoClaves::Falsa, ekpfs.data(), &pkg[image_key->offset]);
		close(*image_key);
		{
			u8* const out = &pkg[license->offset];
			std::memset(out, 0, 0x400);
			std::memcpy(out, "RIF\0\0\1\xff\xff", 8);
			PonerBe32(out + 0x14, 1364222275u);
			std::memset(out + 0x18, 0xff, 8);
			out[0x18] = 0x7f;
			std::memcpy(out + 0x20, pedido.content_id.data(), 36);
			out[0x50] = 2; // the licence's type, 0x200
			out[0x53] = 0x0f; // free
			out[0x55] = 0x1a; // a game
			out[0x57] = 3;
			out[0x67] = 1;
			u8 id[48] = {};
			std::memcpy(id, pedido.content_id.data(), 36);
			const Hash secret = Huella(id, 48);
			std::memcpy(out + 0x260, secret.data(), 32); // the initial vector and the first of the secret
			CbcCifrar(out + 0x270, 0x90, ForjaAccesoClaves::LicenciaAes, out + 0x260);
			RsaFirma(Huella(out, 0x300), out + 0x300);
			close(*license);
			u8* const info = &pkg[license_info->offset];
			std::memset(info, 0, 0x200);
			std::memcpy(info, pedido.content_id.data(), 36);
			info[0x47] = 0x1a;
			info[0x4f] = 1;
			close(*license_info);
		}

		// The digests, in LibOrbisPkg's order (PkgBuilder.FinishPkg).
		for (u64 i = 0; i < total / Bloque; i++)
		{
			u8* const slot = &pkg[chunk_sha->offset + i * 4];
			if (i < Cuerpo / Bloque)
				std::memset(slot, 0, 4);
			else
				std::memcpy(slot, Huella(&pkg[i * Bloque], Bloque).data(), 4);
		}
		const Hash signed_digest = Huella(&pkg[Cuerpo], Bloque), image_digest = Huella(&pkg[Cuerpo], image.size());
		std::memcpy(&pkg[0x440], image_digest.data(), 32);
		std::memcpy(&pkg[0x460], signed_digest.data(), 32);
		{
			u8* const out = &pkg[general->offset + 32]; // content, game, header, system, major, param...
			std::memcpy(out + 32, image_digest.data(), 32);
			Sha256 content;
			u8 id[48] = {};
			std::memcpy(id, pedido.content_id.data(), 36);
			content.Add(id, 48);
			content.Add(&pkg[0x70], 8); // the licence's and the content's type
			content.Add(image_digest.data(), 32);
			content.Add(out + 128, 32); // of ATTRIBUTE, CATEGORY, FORMAT and PUBTOOLVER: the template's
			const Hash c = content.End();
			std::memcpy(out, c.data(), 32);
			// The header as it is before the body's digests: only what these two stretches have.
			Sha256 h;
			h.Add(&pkg[0], 0x40);
			h.Add(&pkg[0x400], 0x80);
			const Hash hd = h.End();
			std::memcpy(out + 64, hd.data(), 32);
			const Hash p = Huella(&pkg[sfo->offset], sfo->size);
			std::memcpy(out + 160, p.data(), 32);
		}
		for (u32 i = 0; i < count; i++)
			if (entries[i].id != 0x1)
			{
				const Hash d = Huella(&pkg[entries[i].offset], entries[i].size);
				std::memcpy(&pkg[digests->offset + i * 32], d.data(), 32);
			}
		{
			const Hash b = Huella(&pkg[0x2000], Cuerpo - 0x2000), t = Huella(&pkg[digests->offset], digests->size);
			std::memcpy(&pkg[0x160], b.data(), 32);
			std::memcpy(&pkg[0x140], t.data(), 32);
			Sha256 first, second;
			for (const Entrada* e : {keys, image_key, general, metas, digests})
				first.Add(&pkg[e->offset], e->size);
			const u32 sc = u32(pkg[0x14]) << 8 | pkg[0x15];
			if (sc > count)
				return fail("plantilla: tabla");
			for (const Entrada* e : {keys, image_key, general, metas})
				second.Add(&pkg[e->offset], e == metas ? sc * 32 : e->size);
			const Hash f = first.End(), s = second.End();
			std::memcpy(&pkg[0x100], f.data(), 32);
			std::memcpy(&pkg[0x120], s.data(), 32);
		}
		const Hash end = Huella(&pkg[0], 0xfe0);
		std::memcpy(&pkg[0xfe0], end.data(), 32);
		RsaPublica(ForjaAccesoClaves::Publicas[3], Huella(&pkg[0], 0x1000).data(), &pkg[0x1000]);
		return true;
	}

	std::vector<u8> Png(const std::vector<u8>& rgb, unsigned ancho, unsigned alto)
	{
		std::vector<u8> out;
		if (ancho == 0 || alto == 0 || ancho > 4096 || alto > 4096 || rgb.size() != std::size_t(ancho) * alto * 3)
			return out;
		const std::size_t row = std::size_t(ancho) * 3;
		std::vector<u8> raw((row + 1) * alto);
		std::vector<u8> tries[5];
		for (auto& t : tries)
			t.resize(row);
		for (unsigned y = 0; y < alto; y++)
		{
			const u8* const now = &rgb[y * row];
			const u8* const up = y ? now - row : nullptr;
			u64 sums[5] = {};
			for (std::size_t x = 0; x < row; x++)
			{
				const int a = x >= 3 ? now[x - 3] : 0, b = up ? up[x] : 0, c = up && x >= 3 ? up[x - 3] : 0;
				const int pa = std::abs(b - c), pb = std::abs(a - c), pc = std::abs(a + b - 2 * c);
				const int guess[5] = {0, a, b, (a + b) / 2, pa <= pb && pa <= pc ? a : pb <= pc ? b : c};
				for (int f = 0; f < 5; f++)
				{
					tries[f][x] = u8(now[x] - guess[f]);
					sums[f] += u64(std::abs(int(static_cast<std::int8_t>(tries[f][x]))));
				}
			}
			const int best = int(std::min_element(sums, sums + 5) - sums);
			raw[y * (row + 1)] = u8(best);
			std::memcpy(&raw[y * (row + 1) + 1], tries[best].data(), row);
		}
		uLongf size = compressBound(uLong(raw.size()));
		std::vector<u8> packed(size);
		if (compress2(packed.data(), &size, raw.data(), uLong(raw.size()), 9) != Z_OK)
			return out;
		const auto chunk = [&](const char* type, const u8* data, std::size_t length) {
			const std::size_t at = out.size();
			out.resize(at + 12 + length);
			PonerBe32(&out[at], u32(length));
			std::memcpy(&out[at + 4], type, 4);
			if (length)
				std::memcpy(&out[at + 8], data, length);
			PonerBe32(&out[at + 8 + length], u32(crc32(0, &out[at + 4], uInt(length + 4))));
		};
		static constexpr u8 magic[8] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n'};
		out.assign(magic, magic + 8);
		u8 head[13] = {};
		PonerBe32(head, ancho);
		PonerBe32(head + 4, alto);
		head[8] = 8;
		head[9] = 2; // RGB, as the PS4 asks for its icons
		chunk("IHDR", head, 13);
		chunk("IDAT", packed.data(), size);
		chunk("IEND", nullptr, 0);
		return out;
	}

	std::vector<u8> Icono(const u8* rgba, unsigned ancho, unsigned alto)
	{
		constexpr int Lado = 512;
		if (!rgba || ancho < 8 || alto < 8 || ancho > 8192 || alto > 8192)
			return {};
		// The average of the source under each pixel, with its two axes on their own.
		const auto scale = [&](int width, int height) {
			std::vector<float> middle(std::size_t(width) * alto * 3), out(std::size_t(width) * height * 3);
			const auto spread = [](int from, int to, auto&& put) {
				for (int i = 0; i < to; i++)
				{
					const float ratio = float(from) / float(to), half = std::max(ratio, 1.0f) * 0.5f, center = (float(i) + 0.5f) * ratio;
					const float low = center - std::max(half, 0.5f), high = center + std::max(half, 0.5f);
					float total = 0.0f;
					for (int pass = 0; pass < 2; pass++)
						for (int k = int(std::floor(low)); k < int(std::ceil(high)); k++)
						{
							const float w = std::min(high, float(k + 1)) - std::max(low, float(k));
							if (w <= 0.0f)
								continue;
							if (pass == 0)
								total += w;
							else
								put(i, std::clamp(k, 0, from - 1), w / total);
						}
				}
			};
			spread(int(ancho), width, [&](int x, int from, float w) {
				for (unsigned y = 0; y < alto; y++)
				{
					const u8* const s = rgba + (std::size_t(y) * ancho + from) * 4;
					float* const d = &middle[(std::size_t(y) * width + x) * 3];
					const float alpha = float(s[3]) / 255.0f * w;
					for (int c = 0; c < 3; c++)
						d[c] += float(s[c]) * alpha;
				}
			});
			spread(int(alto), height, [&](int y, int from, float w) {
				for (int x = 0; x < width; x++)
					for (int c = 0; c < 3; c++)
						out[(std::size_t(y) * width + x) * 3 + c] += middle[(std::size_t(from) * width + x) * 3 + c] * w;
			});
			return out;
		};
		int width = Lado, height = Lado;
		if (ancho < alto)
			width = std::max(1, int(std::lround(double(Lado) * ancho / alto)));
		else
			height = std::max(1, int(std::lround(double(Lado) * alto / ancho)));
		const std::vector<float> front = scale(width, height);
		// Behind it, the same cover as 16x16 spots drawn large and dark.
		const std::vector<float> spots = scale(16, 16);
		std::vector<u8> rgb(std::size_t(Lado) * Lado * 3);
		const int left = (Lado - width) / 2, top = (Lado - height) / 2;
		for (int y = 0; y < Lado; y++)
			for (int x = 0; x < Lado; x++)
			{
				u8* const d = &rgb[(std::size_t(y) * Lado + x) * 3];
				if (x >= left && x < left + width && y >= top && y < top + height)
				{
					const float* const s = &front[(std::size_t(y - top) * width + (x - left)) * 3];
					for (int c = 0; c < 3; c++)
						d[c] = u8(std::clamp(s[c] + 0.5f, 0.0f, 255.0f));
					continue;
				}
				const float fx = std::clamp((float(x) + 0.5f) / 32.0f - 0.5f, 0.0f, 15.0f), fy = std::clamp((float(y) + 0.5f) / 32.0f - 0.5f, 0.0f, 15.0f);
				const int x0 = std::min(int(fx), 14), y0 = std::min(int(fy), 14);
				const float ax = fx - float(x0), ay = fy - float(y0);
				for (int c = 0; c < 3; c++)
				{
					const auto at = [&](int px, int py) { return spots[(std::size_t(py) * 16 + px) * 3 + c]; };
					const float v = (at(x0, y0) * (1 - ax) + at(x0 + 1, y0) * ax) * (1 - ay) + (at(x0, y0 + 1) * (1 - ax) + at(x0 + 1, y0 + 1) * ax) * ay;
					d[c] = u8(std::clamp(v * 0.45f, 0.0f, 255.0f));
				}
			}
		std::vector<u8> png = Png(rgb, Lado, Lado);
		for (int bits = 1; png.size() > IconoMaximo && bits <= 5; bits++)
		{
			const u8 mask = u8(0xff << bits), half = u8(1 << (bits - 1));
			std::vector<u8> coarse(rgb.size());
			for (std::size_t i = 0; i < rgb.size(); i++)
				coarse[i] = u8((rgb[i] & mask) | half);
			png = Png(coarse, Lado, Lado);
		}
		return png.size() > IconoMaximo ? std::vector<u8>() : png;
	}
} // namespace ForjaAccesoPkg
