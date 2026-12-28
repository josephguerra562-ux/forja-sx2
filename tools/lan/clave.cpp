// SPDX-License-Identifier: GPL-3.0+
// Forja SX2 (566 in the app): the Sala LAN's key on the PC. Prints what tools/lan/clave.py checks against Python's own SHA-256.
//   g++ -std=c++20 -fsanitize=address,undefined -I../../ps4/vm clave.cpp -o clave && python3 clave.py ./clave
#include "ForjaLanClave.h"

#include <cstdio>

using namespace ForjaLanClave;

template <size_t N>
static void Show(const char* name, const std::array<uint8_t, N>& value)
{
	std::printf("%s ", name);
	for (const uint8_t b : value)
		std::printf("%02x", b);
	std::printf("\n");
}

int main()
{
	std::string text;
	for (int i = 0; i < 200; i++) // every length around the block's edges
	{
		Sha256 h;
		h.Add(text.data(), text.size() / 3);
		h.Add(text.data() + text.size() / 3, text.size() - text.size() / 3);
		Show("sha", h.End());
		Show("hmac", Hmac(text.data(), text.size(), "Forja", 5));
		text += static_cast<char>('a' + i % 26);
	}
	const Digest key = Stretch("clave de la sala");
	Show("stretch", key);
	Digest secret{};
	secret[0] = 7;
	const uint8_t home[6] = {10, 0, 0, 2, 160, 60}, other[6] = {10, 0, 0, 3, 160, 60}, mac[6] = {0, 4, 31, 1, 2, 3};
	const Number number = Ticket(secret, home, 1000);
	Show("proof", Proof(key, number.data(), mac, "SLES-51511"));
	const bool good = GoodTicket(secret, home, 1000, number.data()) && GoodTicket(secret, home, 1001, number.data()) &&
		!GoodTicket(secret, home, 1002, number.data()) && !GoodTicket(secret, home, 999, number.data()) && !GoodTicket(secret, other, 1000, number.data()) &&
		Proof(Stretch("otra"), number.data(), mac, "SLES-51511") != Proof(key, number.data(), mac, "SLES-51511") &&
		Proof(key, number.data(), mac, "SLUS-20649") != Proof(key, number.data(), mac, "SLES-51511");
	std::printf("number ");
	for (const uint8_t b : number)
		std::printf("%02x", b);
	std::printf("\nrules %s\n", good ? "ok" : "WRONG");
	return good ? 0 : 1;
}
