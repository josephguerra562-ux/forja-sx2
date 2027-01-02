// SPDX-License-Identifier: GPL-3.0+
// Forja SX2: plays ps4/vm/ForjaAbiertas.cpp in the PC: what it does with answers that are fine, broken and written on purpose to hurt, which rooms
// it lets a console into, and its thread with a server made here. With an address, the rest of it with the real one (servidor_salas/local.mjs):
//   g++ -std=c++20 -g -O1 -fsanitize=address,undefined -fno-sanitize-recover=all -pthread -Ips4/vm -Ipcsx2/ps2 tools/en_linea/abiertas.cpp
//     ps4/vm/ForjaAbiertas.cpp ps4/vm/ForjaEnLinea.cpp -o /tmp/abiertas && /tmp/abiertas [http://127.0.0.1:8787 [curl]]
#include "ForjaAbiertas.h"
#include "ForjaBiosRegion.h"
#include "ForjaEnLinea.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <mutex>
#include <random>
#include <string>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <vector>

using namespace ForjaAbiertas;

static int s_mal = 0, s_cuantas = 0;
static void Va(bool bien, const char* que, int linea)
{
	s_cuantas++;
	if (!bien)
	{
		s_mal++;
		std::printf("  MAL (%d): %s\n", linea, que);
	}
}
#define VA(...) Va((__VA_ARGS__), #__VA_ARGS__, __LINE__)

static bool EsUtf8(const std::string& t)
{
	for (size_t i = 0; i < t.size();)
	{
		const unsigned char a = static_cast<unsigned char>(t[i]);
		const size_t n = a < 0x80 ? 1 : a >= 0xC2 && a < 0xE0 ? 2 : a >= 0xE0 && a < 0xF0 ? 3 : a >= 0xF0 && a < 0xF5 ? 4 : 0;
		if (n == 0 || i + n > t.size())
			return false;
		for (size_t j = 1; j < n; j++)
			if ((static_cast<unsigned char>(t[i + j]) & 0xC0) != 0x80)
				return false;
		i += n;
	}
	return true;
}

static std::string UnaSala(const char* id, const char* mas = "", const char* nombre = "Jugador 1234")
{
	return std::string("{\"id\":\"") + id + "\",\"serie\":\"SLES-53443\",\"crc\":305419896,\"megas\":4377,\"lugares\":2,\"personas\":1,\"compilacion\":571,"
	       "\"bios\":2596069104,\"bios_nombre\":\"Europe v2.20\",\"nombre\":\"" + nombre + "\",\"pais\":\"EC\",\"jugando\":0,\"hace_s\":35" + mas + "}";
}

// Whatever it was, what comes out can be shown.
static void Sana(const std::vector<Sala>& salas)
{
	bool bien = salas.size() <= kMaxSalas;
	for (const Sala& s : salas)
		bien &= EsUtf8(s.nombre) && s.nombre.size() <= 19 && (s.bios_nombre.empty() || EsBios(s.bios_nombre)) &&
		        s.id.size() >= 4 && s.id.size() <= 32 && EsSerie(s.serie) && (s.pais.empty() || s.pais.size() == 2) && s.lugares >= 2 &&
		        s.lugares <= 4 && s.personas >= 1 && s.personas <= s.lugares && s.hace_s >= 0 &&
		        std::none_of(s.nombre.begin(), s.nombre.end(), [](char c) { return static_cast<unsigned char>(c) < 0x20 || c == '"' || c == '<' || c == 0x7F; });
	VA(bien);
}

static void Textos()
{
	VA(Limpia("  hola \t\n mundo  ", 60) == "hola mundo");
	VA(Limpia("a\"b\\c<d>e", 60) == "abcde");
	VA(Limpia("ñandú", 60) == "ñandú");
	VA(Limpia("ñandú", 1).empty()); // no half letters
	VA(Limpia("ñandú", 6) == "ñand");
	VA(Limpia("x\xE2\x80\xAE" "malo", 60) == "xmalo"); // U+202E: the line turned around
	VA(Limpia("x\xEE\x80\x80y", 60) == "xy"); // U+E000: a drawing of this program's
	VA(Limpia("a\xCC\x81\xCC\x81\xCC\x81z", 60) == "az");
	VA(Limpia("\xF0\x9F\x98\x80hola", 60) == "hola");
	VA(Limpia("a\xC0\x80" "b\xED\xA0\x80" "c\xFF\xFE" "d\xE2\x82", 60) == "abcd");
	VA(Limpia(std::string("a\0b", 3), 60) == "ab");
	VA(Limpia("戦士", 60) == "戦士");
	VA(Limpia(std::string(100000, 'a'), 19).size() == 19);

	std::string b;
	VA(LeerDireccion("https://algo.workers.dev\n", false, b) && b == "https://algo.workers.dev");
	VA(LeerDireccion("# nada aun\r\n\r\nhttps://algo.workers.dev/\r\n", false, b) && b == "https://algo.workers.dev");
	VA(LeerDireccion("\xEF\xBB\xBFhttps://algo.workers.dev", false, b) && b == "https://algo.workers.dev");
	VA(!LeerDireccion("", false, b) && !LeerDireccion("# solo esto\n", false, b) && !LeerDireccion("\n\n  \n", false, b));
	for (const char* mala : {"http://algo.workers.dev", "https://", "https://localhost", "https://a@b.com", "https://a.com/x", "https://a.com?x=1", "https://a.com:99",
			 "ftp://a.com", "https://a..com", "https://.com", "https://a.com.", "https://a .com", "https://a.com\\x", "HTTPS://a.com", "/", "///", "<html><body>404",
			 "https://\xC3\xB1.com", "404: Not Found",
			 // Nor a number or a name of inside a house: it would knock on something of whoever reads it.
			 "https://192.168.1.1", "https://127.0.0.1", "https://10.0.0.5", "https://1.1", "https://0x7f.1", "https://a.1", "https://router.local", "https://nas.lan",
			 "https://x.home", "https://algo.localhost", "https://9.168.192.in-addr.arpa", "https://-.-", "https://a.-b-.c", "https://-a.com", "https://a-.com", "https://a.b",
			 "https://com"})
		VA(!LeerDireccion(mala, false, b) && b.empty());
	VA(LeerDireccion("http://192.0.2.5:8787", true, b) && b == "http://192.0.2.5:8787");
	VA(LeerDireccion("https://forja-salas.otra-cuenta.workers.dev", false, b) && LeerDireccion("https://salas.example.org", false, b));
	VA(!LeerDireccion("https://" + std::string(64, 'a') + ".com", false, b) && LeerDireccion("https://" + std::string(63, 'a') + ".com", false, b));
	VA(!LeerDireccion(std::string("https://") + std::string(200, 'a') + ".com", false, b) && !LeerDireccion(std::string(5000, '\n') + "https://a.com", false, b));
	// The first line that says something is the one that counts.
	VA(!LeerDireccion("algo raro\nhttps://a.com\n", false, b));

	for (const char* bien : {"SLES-53443", "SLUS-21215", "SCPS-55005"})
		VA(EsSerie(bien));
	for (const char* mal : {"", "SLES-5344", "SLES-534433", "SLES53443", "SLES_534.43", "sles-53443", "SLE5-53443", "PONO-PUTO!", "SLES-5344X", "SLES-53443 "})
		VA(!EsSerie(mal));
	for (const char* bien : {"Europe v2.20", "USA v2.00", "T10K-Dev v1.70", "Free v3.100"})
		VA(EsBios(bien));
	for (const char* mal : {"", "?", "Europe", "Europe v2", "Europe v2.", " v2.20", "v2.20", "Europe v.20", "Europe v2.2", "Europe v2.20 x", "Europe  v2.20", "visita x.com v2.20",
			 "Europeeee v2.20", "Europe v2222.20", "Europe v2.2000", "Eur<b> v2.20", "a v1.v1.20"})
		VA(!EsBios(mal));

	VA(MismoTitulo("The Warriors", "Warriors, The") == false);
	VA(MismoTitulo("The Warriors (Europe)", "the warriors [PAL]") && !MismoTitulo("The Warriors", "The Warrior") && !MismoTitulo("Warriors", "Warriors 2"));
	VA(MismoTitulo("God of War II", "God of War ii") && !MismoTitulo("God of War", "God of War II") && !MismoTitulo("", "") && !MismoTitulo("(x)", "(y)"));
}

static void Respuestas()
{
	std::vector<Sala> s;
	VA(LeerSalas(200, "{\"ok\":1,\"salas\":[]}", s).fallo == Fallo::Ninguno && s.empty());
	const std::string dos = "{\"ok\":1,\"salas\":[" + UnaSala("K7M2Q9X4T1BD") + "," + UnaSala("AAAABBBBCCCC") + "]}";
	VA(LeerSalas(200, dos, s).fallo == Fallo::Ninguno && s.size() == 2);
	VA(s[0].id == "K7M2Q9X4T1BD" && s[0].serie == "SLES-53443" && s[0].crc == 305419896 && s[0].megas == 4377 && s[0].lugares == 2 &&
	   s[0].personas == 1 && s[0].compilacion == 571 && s[0].bios == 2596069104u && s[0].bios_nombre == "Europe v2.20" && s[0].nombre == "Jugador 1234" &&
	   s[0].pais == "EC" && !s[0].jugando && s[0].hace_s == 35);
	// The same one twice, once. A field that didn't exist yet doesn't matter.
	VA(LeerSalas(200, "{\"ok\":1,\"salas\":[" + UnaSala("K7M2Q9X4T1BD") + "," + UnaSala("K7M2Q9X4T1BD") + "]}", s).fallo == Fallo::Ninguno && s.size() == 1);
	VA(LeerSalas(200, "{\"ok\":1,\"salas\":[" + UnaSala("K7M2Q9X4T1BD", ",\"nuevo\":{\"a\":[1,2]}") + "]}", s).fallo == Fallo::Ninguno && s.size() == 1);

	// What isn't an answer.
	for (const std::string& mala : {std::string(), std::string("<html>Error 1101</html>"), std::string("{\"salas\":[]}"), std::string("{\"ok\":1"),
			 std::string("{\"ok\":1}"), std::string("{\"ok\":1,\"salas\":{}}"), std::string("{\"ok\":1,\"salas\":[]} "), std::string(" {\"ok\":1,\"salas\":[]}"),
			 std::string("{\"ok\":1,\"salas\":[]}x"), std::string("{\"ok\":1,\"salas\":[],}"), std::string("{\"ok\":01,\"salas\":[]}"), std::string("{\"ok\":1.0,\"salas\":[]}"),
			 std::string("{\"ok\":\"1\",\"salas\":[]}"), std::string("{\"ok\":2,\"salas\":[]}"), std::string("[]"), std::string("null"), std::string("{\"ok\":"),
			 std::string("{\"ok\":1,\"salas\":[") + std::string(100000, '[') + "]}", std::string("{\"ok\":1,\"salas\":") + std::string(60000, '['),
			 std::string("{\"ok\":1,\"salas\":[") + std::string(97 * 1024, ' ') + "]}"})
	{
		const Dicho d = LeerSalas(200, mala, s);
		const bool espacio = mala == "{\"ok\":1,\"salas\":[]} "; // a blank at the end is JSON all the same
		Va(espacio ? d.fallo == Fallo::Ninguno : d.fallo == Fallo::NoContesta && s.empty(), mala.substr(0, 60).c_str(), __LINE__);
	}
	VA(LeerSalas(500, "{\"ok\":1,\"salas\":[]}", s).fallo == Fallo::NoContesta && LeerSalas(302, dos, s).fallo == Fallo::NoContesta && s.empty());

	// A room with something wrong is left out and the good one stays.
	const std::string buena = UnaSala("BUENABUENA12");
	const auto Cambia = [&](const char* de, const char* a) {
		std::string t = UnaSala("K7M2Q9X4T1BD");
		const size_t en = t.find(de);
		VA(en != std::string::npos);
		return "{\"ok\":1,\"salas\":[" + t.replace(en, std::strlen(de), a) + "," + buena + "]}";
	};
	const struct
	{
		const char *de, *a;
	} rotas[] = {{"\"K7M2Q9X4T1BD\"", "\"../../etc\""}, {"\"K7M2Q9X4T1BD\"", "12"}, {"\"K7M2Q9X4T1BD\"", "\"\""}, {"SLES-53443", "SLES 53443"}, {"SLES-53443", "sles-53443"},
		{"SLES-53443", "SLES-53443%s%n%s%n"}, {"SLES-53443", "HOLA-MUNDO"}, {"305419896", "4294967296"}, {"305419896", "-1"}, {"305419896", "\"305419896\""}, {"305419896", "1e3"},
		{"305419896", "99999999999999999999999999"}, {"\"lugares\":2", "\"lugares\":5"}, {"\"lugares\":2", "\"lugares\":0"}, {"\"personas\":1", "\"personas\":3"},
		{"\"personas\":1", "\"personas\":0"}, {"\"compilacion\":571", "\"compilacion\":0"}, {"\"compilacion\":571", "\"compilacion\":65536"}, {"\"jugando\":0", "\"jugando\":2"},
		{"\"jugando\":0", "\"jugando\":true"}, {"\"hace_s\":35", "\"hace_s\":-5"}, {"\"hace_s\":35", "\"hace_s\":9223372036854775807"}, {",\"bios\":2596069104", ""},
		{"4377", "100001"}};
	for (const auto& r : rotas)
	{
		const Dicho d = LeerSalas(200, Cambia(r.de, r.a), s);
		Va(d.fallo == Fallo::Ninguno && s.size() == 1 && s[0].id == "BUENABUENA12", r.a, __LINE__);
	}
	// Texts written to hurt come out clean; the room stays.
	for (const char* nombre : {"%s%s%n", "\\u202Eodal", "\\ud83d\\ude00", "\\u0000\\u0001", "<b>x</b>", "\xE2\x80\xAE\xFF", "\\n\\r\\t", "\\\"},{\\\"id\\\":\\\"ROBADA"})
	{
		VA(LeerSalas(200, "{\"ok\":1,\"salas\":[" + UnaSala("K7M2Q9X4T1BD", "", nombre) + "]}", s).fallo == Fallo::Ninguno && s.size() == 1);
		Sana(s);
	}
	// The game isn't called what a stranger says, and in the BIOS's place there's no room for a message either.
	VA(LeerSalas(200, "{\"ok\":1,\"salas\":[" + UnaSala("K7M2Q9X4T1BD", ",\"titulo\":\"visita mi pagina\"") + "]}", s).fallo == Fallo::Ninguno && s.size() == 1);
	VA(LeerSalas(200, Cambia("Europe v2.20", "visita mi pagina"), s).fallo == Fallo::Ninguno && s.size() == 2 && s[0].bios_nombre.empty());
	VA(LeerSalas(200, "{\"ok\":1,\"salas\":[" + UnaSala("K7M2Q9X4T1BD", "", "\\ud800x") + "]}", s).fallo == Fallo::NoContesta); // half a letter isn't JSON's
	VA(LeerSalas(200, "{\"ok\":1,\"salas\":[" + UnaSala("K7M2Q9X4T1BD", "", std::string(2000, 'W').c_str()) + "]}", s).fallo == Fallo::Ninguno && s[0].nombre.size() == 19);
	{
		std::string muchas = "{\"ok\":1,\"salas\":[";
		for (int i = 0; i < 260; i++)
		{
			char id[16];
			std::snprintf(id, sizeof(id), "SALA%08d", i);
			muchas += (i ? "," : "") + UnaSala(id);
		}
		muchas += "]}";
		VA(muchas.size() < kMaxLista && LeerSalas(200, muchas, s).fallo == Fallo::Ninguno && s.size() == kMaxSalas);
	}

	std::string id, llave, codigo;
	int caduca = 0, cada = 0;
	const std::string buena_llave(64, 'a');
	VA(LeerAbrir(200, "{\"ok\":1,\"id\":\"K7M2Q9X4T1BD\",\"llave\":\"" + buena_llave + "\",\"caduca_s\":150,\"cada_s\":60}", id, llave, caduca, cada).fallo == Fallo::Ninguno &&
	   id == "K7M2Q9X4T1BD" && llave == buena_llave && caduca == 150 && cada == 60);
	VA(LeerAbrir(200, "{\"ok\":1,\"id\":\"K7M2Q9X4T1BD\",\"llave\":\"" + buena_llave + "\",\"caduca_s\":1,\"cada_s\":0}", id, llave, caduca, cada).fallo == Fallo::Ninguno &&
	   caduca == 30 && cada == 60); // nobody makes this console ask every instant
	VA(LeerAbrir(200, "{\"ok\":1,\"id\":\"K7M2Q9X4T1BD\",\"llave\":\"XYZ\",\"caduca_s\":150,\"cada_s\":60}", id, llave, caduca, cada).fallo == Fallo::NoContesta);
	VA(LeerAbrir(200, "{\"ok\":1}", id, llave, caduca, cada).fallo == Fallo::NoContesta);
	const struct
	{
		int http;
		const char* error;
		Fallo fallo;
	} noes[] = {{429, "despacio", Fallo::Despacio}, {403, "otra_direccion", Fallo::OtraDireccion}, {403, "sin_ipv4", Fallo::OtraDireccion}, {403, "llave_mala", Fallo::LlaveMala},
		{404, "no_esta", Fallo::NoEsta}, {404, "no_existe", Fallo::SinServidor}, {409, "llena", Fallo::Llena}, {409, "ya_empezo", Fallo::YaEmpezo},
		{409, "otra_version", Fallo::OtraVersion}, {409, "ya_tienes_dos", Fallo::YaTienesDos}, {503, "lleno", Fallo::Lleno}, {503, "sin_servicio", Fallo::NoContesta},
		{403, "origen", Fallo::Nuestro}, {405, "metodo", Fallo::Nuestro}, {413, "muy_grande", Fallo::Nuestro}, {500, "otra_cosa", Fallo::NoContesta}};
	for (const auto& no : noes)
	{
		const Dicho d = LeerBien(no.http, std::string("{\"ok\":0,\"error\":\"") + no.error + "\",\"espera_s\":42}");
		Va(d.fallo == no.fallo && d.espera_s == 42, no.error, __LINE__);
	}
	const Dicho d = LeerBien(400, "{\"ok\":0,\"error\":\"peticion_mala\",\"campo\":\"serie\"}");
	VA(d.fallo == Fallo::Nuestro && d.campo == "serie");
	VA(LeerBien(429, "{\"ok\":0,\"error\":\"despacio\",\"espera_s\":99999999}").espera_s == 0);

	std::vector<std::string> llaman;
	VA(LeerSigo(200, "{\"ok\":1,\"caduca_s\":150,\"cada_s\":60,\"llaman\":[]}", caduca, cada, llaman).fallo == Fallo::Ninguno && llaman.empty());
	VA(LeerSigo(200, "{\"ok\":1,\"caduca_s\":150,\"cada_s\":60,\"llaman\":[\"ABCD-EFGH-JKLM-NPQR\",7,\"x\",\"abcd-efgh-jklm-npqr\"]}", caduca, cada, llaman).fallo == Fallo::Ninguno &&
	   llaman.size() == 1);
	VA(LeerEntrar(200, "{\"ok\":1,\"codigo\":\"ABCD-EFGH-JKLM-NPQR\"}", codigo).fallo == Fallo::Ninguno && codigo == "ABCD-EFGH-JKLM-NPQR");
	VA(LeerEntrar(200, "{\"ok\":1,\"codigo\":\"no es un codigo\"}", codigo).fallo == Fallo::NoContesta && codigo.empty());
	VA(LeerEntrar(200, "{\"ok\":1}", codigo).fallo == Fallo::NoContesta);

	// 645: the short code. As it's read and as it's written; anything else isn't one.
	std::string corto, llave_corta;
	for (const auto& [texto, sale] : std::initializer_list<std::pair<std::string, const char*>>{{"K7M2Q", "K7M2Q"}, {" k7-m2q ", "K7M2Q"}, {"oilu8", "011V8"}, {"", ""}, {"K7M2", ""},
			 {"K7M2QQ", ""}, {"K7M2!", ""}, {"ABCD-EFGH-JKLM-NPQR", ""}, {"K7M2\xC3\x91", ""}, {std::string("K7M2Q\0", 6), ""}, {std::string(5000, 'A'), ""}, {std::string(5000, '-') + "K7M2Q", "K7M2Q"}})
		Va(EsCorto(texto, corto) == (*sale != 0) && corto == sale, texto.substr(0, 20).c_str(), __LINE__);
	const std::string llave64(64, 'a');
	VA(LeerCorto(200, "{\"ok\":1,\"corto\":\"K7M2Q\",\"llave\":\"" + llave64 + "\",\"caduca_s\":150,\"cada_s\":20}", corto, llave_corta, caduca, cada).fallo == Fallo::Ninguno &&
	   corto == "K7M2Q" && llave_corta == llave64 && caduca == 150 && cada == 20);
	for (const char* no : {"K7M2", "K7M2QQ", "k7m2q", "K7 M2Q", "", "<b>AB", "OOOOO"})
		Va(LeerCorto(200, std::string("{\"ok\":1,\"corto\":\"") + no + "\",\"llave\":\"" + llave64 + "\"}", corto, llave_corta, caduca, cada).fallo == Fallo::NoContesta && corto.empty(), no, __LINE__);
	VA(LeerCorto(200, "{\"ok\":1,\"corto\":\"K7M2Q\",\"llave\":\"x\"}", corto, llave_corta, caduca, cada).fallo == Fallo::NoContesta && corto.empty());
	VA(LeerCorto(404, "{\"ok\":0,\"error\":\"no_existe\"}", corto, llave_corta, caduca, cada).fallo == Fallo::SinServidor); // the server of the 1.15
	VA(CuerpoCorto("ABCD-EFGH-JKLM-NPQR") == "{\"codigo\":\"ABCD-EFGH-JKLM-NPQR\"}" && CuerpoDeCorto("K7M2Q") == "{\"corto\":\"K7M2Q\"}" &&
	   CuerpoDeCorto("K7M2Q", "llave", "0f") == "{\"corto\":\"K7M2Q\",\"llave\":\"0f\"}");
	{
		std::vector<Sala> nuevas;
		int cuando = 5;
		VA(LeerNuevas(200, "{\"ok\":1,\"cada_s\":346,\"salas\":[" + UnaSala("K7M2Q9X4T1BD") + "]}", nuevas, cuando).fallo == Fallo::Ninguno && nuevas.size() == 1 && cuando == 346);
		VA(LeerNuevas(200, "{\"ok\":1,\"cada_s\":0,\"salas\":[]}", nuevas, cuando).fallo == Fallo::Ninguno && nuevas.empty() && cuando == 346);
		VA(LeerNuevas(200, "{\"ok\":1,\"cada_s\":1,\"salas\":[]}", nuevas, cuando).fallo == Fallo::Ninguno && cuando == 60); // nobody makes it ask all the time
		VA(LeerNuevas(200, "{\"ok\":1,\"cada_s\":99999999,\"salas\":[]}", nuevas, cuando).fallo == Fallo::Ninguno && cuando == 60);
		VA(LeerNuevas(200, "{\"ok\":1,\"cada_s\":120}", nuevas, cuando).fallo == Fallo::NoContesta);
	}

	// What is sent, with a name that would break it.
	Anuncio a;
	a.serie = "SLES-53443", a.bios_nombre = "Europe v2.20", a.nombre = "Pepe \"el\\malo\"", a.codigo = "ABCD-EFGH-JKLM-NPQR";
	a.crc = 0xFFFFFFFF, a.megas = 4377, a.bios = 1, a.personas = 1, a.lugares = 2, a.compilacion = 571;
	const std::string cuerpo = CuerpoAbrir(a);
	VA(cuerpo.size() < 1024 && cuerpo.find("\"nombre\":\"Pepe elmalo\"") != std::string::npos && cuerpo.find("\"crc\":4294967295,") != std::string::npos);
	VA(std::count(cuerpo.begin(), cuerpo.end(), '"') == 10 * 2 + 4 * 2 && cuerpo.find('\\') == std::string::npos);
	VA(cuerpo.find("\"bios_nombre\":\"Europe v2.20\"") != std::string::npos && cuerpo.find("titulo") == std::string::npos);
	a.bios_nombre = "una \"rara\"";
	VA(CuerpoAbrir(a).find("\"bios_nombre\":\"?\"") != std::string::npos);
}

static void Basura()
{
	std::mt19937 azar(20261229);
	const std::string buena = "{\"ok\":1,\"salas\":[" + UnaSala("K7M2Q9X4T1BD") + "," + UnaSala("AAAABBBBCCCC", "", "\\u00f1and\\u00fa ñ 戦士") + "]}";
	const std::string piezas[] = {"\"", "\\", "\\u", "\\ud83d", "{", "}", "[", "]", ",", ":", "null", "-", "1e999", "0", "\xFF", "\xE2\x80\xAE", "\xF4\x90\x80\x80", std::string("\0", 1),
		"99999999999999999999", "true", "\"id\"", "\xED\xA0\x80"};
	std::vector<Sala> s;
	std::string x, y;
	std::vector<std::string> v;
	int c, d, enteras = 0;
	for (int i = 0; i < 60000; i++)
	{
		std::string t = buena;
		for (unsigned n = 1 + azar() % 6; n-- > 0 && !t.empty();)
		{
			const size_t en = azar() % t.size();
			switch (azar() % 5)
			{
				case 0: t[en] = static_cast<char>(azar()); break;
				case 1: t.erase(en, 1 + azar() % 40); break;
				case 2: t.insert(en, piezas[azar() % std::size(piezas)]); break;
				case 3: t.resize(en); break;
				default: t.insert(en, t.substr(azar() % t.size(), azar() % 60)); break;
			}
		}
		if (azar() % 3 == 0)
			t.insert(0, "{\"ok\":1,\"salas\":[");
		// Copies of the exact size, for the sanitizer to see the first byte too many.
		const std::vector<char> justo(t.begin(), t.end());
		const std::string_view vista(justo.data(), justo.size());
		if (LeerSalas(200, vista, s).fallo == Fallo::Ninguno && !s.empty())
			enteras++;
		Sana(s);
		LeerAbrir(200, vista, x, y, c, d);
		LeerSigo(200, vista, c, d, v);
		LeerEntrar(200, vista, x);
		LeerCorto(200, vista, x, y, c, d);
		LeerNuevas(200, vista, s, c);
		Sana(s);
		EsCorto(vista, x);
		LeerBien(403, vista);
		LeerDireccion(vista, azar() % 2, x);
		if (!EsUtf8(Limpia(vista, azar() % 90)))
			VA(false);
	}
	std::printf("  60000 respuestas estropeadas; %d todavía traían salas\n", enteras);
}

static void Entradas()
{
	Yo yo;
	yo.compilacion = 571;
	yo.juegos = {{"SLUS-21215", "The Warriors", 0x111, 4000, {}}, {"SLES-53443", "The Warriors", 0x222, 4377, {}},
		{"SLES-53443", "The Warriors (copia)", 0x222, 4100, {}}, {"SLUS-20946", "GTA San Andreas", 0x333, 4300, {}}};
	yo.bios = {{0xA, "USA v2.20", "usa.bin"}, {0xB, "Europe v2.20", "eur.bin"}};
	Sala s;
	s.id = "UNO1UNO1UNO1", s.serie = "SLES-53443", s.crc = 0x222, s.megas = 4377, s.compilacion = 571, s.bios = 0xB, s.bios_nombre = "Europe v2.20";
	Fila f = Mira(s, yo, "The Warriors");
	VA(f.puede == Puede::Si && f.juego == 1 && f.bios == 1 && f.titulo == "The Warriors");
	s.megas = 4100;
	VA(Mira(s, yo, "").juego == 2);
	s.megas = 9; // an image of another size with the same game inside: it plays the same
	VA(Mira(s, yo, "").puede == Puede::Si);
	s.crc = 0x999;
	VA(Mira(s, yo, "The Warriors").puede == Puede::OtraCopia);
	s.crc = 0x222;
	{
		Yo gringo = yo; // the player's own question: the disc of the USA and the room with Europe's
		gringo.juegos = {{"SLUS-21215", "The Warriors", 0x111, 4000, {}}};
		VA(Mira(s, gringo, "The Warriors").puede == Puede::OtraCopia && Mira(s, gringo, "").puede == Puede::SinJuego);
		gringo.juegos[0].titulo = "warriors usa (1)", gringo.juegos[0].base = "The Warriors"; // the file's name can be anything
		VA(Mira(s, gringo, "The Warriors").puede == Puede::OtraCopia && Mira(s, gringo, "The Warriors").titulo == "The Warriors");
		gringo.juegos = {};
		f = Mira(s, gringo, "The Warriors");
		VA(f.puede == Puede::SinJuego && f.titulo == "The Warriors" && Mira(s, gringo, "").titulo.empty()); // the menu says that it isn't known
		gringo = yo;
		gringo.bios = {{0xA, "USA v2.20", "usa.bin"}};
		f = Mira(s, gringo, "");
		VA(f.puede == Puede::OtraBios && f.juego == 1);
	}
	s.compilacion = 570;
	VA(Mira(s, yo, "").puede == Puede::OtraVersion);
	s.personas = 2;
	VA(Mira(s, yo, "").puede == Puede::Llena);
	s.jugando = true;
	VA(Mira(s, yo, "").puede == Puede::YaEmpezo);
	s.crc = 0; // a game without its number never is "the same"
	s.jugando = false, s.personas = 1;
	VA(Mira(s, yo, "").puede == Puede::OtraCopia && Mira(s, Yo{}, "").puede == Puede::SinJuego);

	std::vector<Fila> filas;
	for (const auto& [id, puede] : std::initializer_list<std::pair<const char*, Puede>>{{"a", Puede::YaEmpezo}, {"b", Puede::SinJuego}, {"c", Puede::Si}, {"d", Puede::Llena},
			 {"e", Puede::OtraBios}, {"f", Puede::Si}, {"g", Puede::YaEmpezo}, {"h", Puede::Llena}})
	{
		Fila uno;
		uno.sala.id = id, uno.puede = puede;
		filas.push_back(uno);
	}
	Ordena(filas);
	std::string orden;
	for (const Fila& uno : filas)
		orden += uno.sala.id;
	VA(orden == "cfbedhag");
}

static void Guardado()
{
	char donde[] = "/tmp/forja-mio-XXXXXX";
	const int f = mkstemp(donde);
	if (f >= 0)
		close(f);
	Mio m = LeerMio(donde, 7);
	VA(m.numero == 1007 && !m.guardado && m.nombre.empty() && m.avisado == 0 && !m.hermana);
	VA(GuardarMio(donde, m) && LeerMio(donde, 8).numero == 1007 && LeerMio(donde, 9).guardado); // the same one the next day
	m.nombre = "José ñ\n=x", m.avisado = 2;
	VA(GuardarMio(donde, m));
	const Mio n = LeerMio(donde, 8);
	VA(n.numero == 1007 && n.guardado && n.nombre == "José ñ =x" && n.avisado == 2 && !n.hermana);
	m.avisado = 1;
	VA(GuardarMio(donde, m) && LeerMio(donde, 8).avisado == 1);
	VA(LeerMio(donde, 8).avisos); // 646: on, unless they turned them off; in the file of the 1.15 it doesn't say
	m.avisos = false;
	VA(GuardarMio(donde, m) && !LeerMio(donde, 8).avisos);
	if (std::FILE* roto = std::fopen(donde, "wb"))
	{
		std::fprintf(roto, "numero=0012\nnombre=%s\navisado=si\n%s\nbios_hermana=1", std::string(900, 'x').c_str(), std::string(3000, '=').c_str());
		std::fclose(roto);
	}
	const Mio r = LeerMio(donde, 0xFFFFFFFF);
	VA(r.numero >= 1000 && r.numero <= 9999 && !r.guardado && r.nombre.size() <= 19 && r.avisado == 0 && r.hermana);
	VA(!GuardarMio("/no/existe/x", m) && LeerMio("/no/existe/x", 0).numero == 1000);
	std::remove(donde);
}

// -------------------------------------------------------------------------------------------------------------- the thread, with a server made here

using Reloj = std::chrono::steady_clock;
using ms = std::chrono::milliseconds;

static struct
{
	std::mutex llave;
	std::string txt = "# hoy\nhttps://uno.example.com\n";
	int txt_http = 200, demora_ms = 0;
	bool caido = false;
	std::string error; // to every POST
	int espera_s = 0;
	std::vector<std::string> llaman;
	std::vector<std::string> pedidos; // the route and what it carried
	std::vector<Reloj::time_point> cuando;
	int soltadas = 0, sala = 0;
	std::vector<std::string> vueltas, registro;
} s_falso;

static bool Pedir(const std::string& url, const std::string* post, int& http, std::string& cuerpo, size_t maximo)
{
	int demora;
	{
		std::lock_guard candado(s_falso.llave);
		demora = s_falso.demora_ms;
	}
	std::this_thread::sleep_for(ms(demora));
	std::lock_guard candado(s_falso.llave);
	const bool txt = url == "https://txt.example.com/salas.txt";
	s_falso.pedidos.push_back((txt ? "txt" : url.substr(url.rfind('/') + 1)) + (post ? " " + *post : ""));
	s_falso.cuando.push_back(Reloj::now());
	if (s_falso.caido)
		return false;
	http = 200;
	if (txt)
	{
		http = s_falso.txt_http;
		cuerpo = s_falso.txt;
		return cuerpo.size() <= maximo;
	}
	if (url.compare(0, 27, "https://uno.example.com/v1/") == 0 || url.compare(0, 27, "http://192.0.2.9:8787/v1/sa") == 0)
	{
		const std::string ruta = url.substr(url.rfind('/') + 1);
		if (post && !s_falso.error.empty())
		{
			http = 429;
			cuerpo = "{\"ok\":0,\"error\":\"" + s_falso.error + "\",\"espera_s\":" + std::to_string(s_falso.espera_s) + "}";
		}
		else if (ruta == "salas")
			cuerpo = "{\"ok\":1,\"salas\":[" + UnaSala("K7M2Q9X4T1BD") + "]}";
		else if (ruta == "abrir")
		{
			char id[16];
			std::snprintf(id, sizeof(id), "MIA%09d", ++s_falso.sala);
			cuerpo = std::string("{\"ok\":1,\"id\":\"") + id + "\",\"llave\":\"" + std::string(64, 'b') + "\",\"caduca_s\":150,\"cada_s\":60}";
		}
		else if (ruta == "sigo")
		{
			cuerpo = "{\"ok\":1,\"caduca_s\":150,\"cada_s\":60,\"llaman\":[";
			for (size_t i = 0; i < s_falso.llaman.size(); i++)
				cuerpo += (i ? ",\"" : "\"") + s_falso.llaman[i] + "\"";
			cuerpo += "]}";
			s_falso.llaman.clear();
		}
		else if (ruta == "entrar")
			cuerpo = "{\"ok\":1,\"codigo\":\"ABCD-EFGH-JKLM-NPQR\"}";
		else
			cuerpo = "{\"ok\":1}";
		return true;
	}
	http = 404;
	return true;
}

static int Cuantos(const char* que)
{
	std::lock_guard candado(s_falso.llave);
	return static_cast<int>(std::count_if(s_falso.pedidos.begin(), s_falso.pedidos.end(), [&](const std::string& p) { return p.compare(0, std::strlen(que), que) == 0; }));
}
static bool Ultimo(const char* que)
{
	std::lock_guard candado(s_falso.llave);
	return !s_falso.pedidos.empty() && s_falso.pedidos.back().find(que) != std::string::npos;
}
static bool Hasta(int limite_ms, const std::function<bool()>& que)
{
	for (const auto fin = Reloj::now() + ms(limite_ms); Reloj::now() < fin; std::this_thread::sleep_for(ms(2)))
		if (que())
			return true;
	return que();
}
static void Limpio()
{
	Parar();
	std::lock_guard candado(s_falso.llave);
	s_falso.txt = "# hoy\nhttps://uno.example.com\n", s_falso.txt_http = 200, s_falso.demora_ms = 0, s_falso.caido = false, s_falso.error.clear(), s_falso.espera_s = 0;
	s_falso.llaman.clear(), s_falso.pedidos.clear(), s_falso.cuando.clear(), s_falso.vueltas.clear(), s_falso.registro.clear(), s_falso.soltadas = 0;
}

static Anuncio MiSala()
{
	Anuncio a;
	a.serie = "SLES-53443", a.bios_nombre = "Europe v2.20", a.nombre = "Jugador 1234", a.codigo = "ABCD-EFGH-JKLM-NPQR";
	a.crc = 0x222, a.megas = 4377, a.bios = 0xB, a.lugares = 2, a.personas = 1, a.compilacion = 571;
	return a;
}

static void Hilo()
{
	Ganchos g;
	g.pedir = Pedir;
	g.soltar = [] { std::lock_guard c(s_falso.llave); s_falso.soltadas++; };
	g.registro = [](const char* l) { std::lock_guard c(s_falso.llave); s_falso.registro.push_back(l); };
	g.vuelta = [](const std::string& c) { std::lock_guard d(s_falso.llave); s_falso.vueltas.push_back(c); };
	Plazos p; // a second is 10 ms
	p.lista = 120, p.sigo = 200, p.minimo = 50, p.otra_vez = 60, p.ocioso = 80, p.entre_vueltas = 40, p.segundo = 10;
	const std::string donde = "https://txt.example.com/salas.txt";
	Preparar(g, donde, p);
	std::string codigo;
	Fallo fallo;

	// Nothing is asked until somebody looks.
	std::this_thread::sleep_for(ms(100));
	VA(Cuantos("") == 0 && VerLista().buscando);
	Mirar(true);
	VA(Hasta(1000, [] { return VerLista().salas.size() == 1; }) && VerLista().fallo == Fallo::Ninguno && Servidor() == Fallo::Ninguno);
	VA(Cuantos("txt") == 1 && Cuantos("salas") == 1);
	std::this_thread::sleep_for(ms(420));
	const int vistas = Cuantos("salas");
	VA(vistas >= 3 && vistas <= 5 && Cuantos("txt") == 1);
	Mirar(false);
	std::this_thread::sleep_for(ms(300));
	VA(Cuantos("salas") <= vistas + 1 && Hasta(100, [] { std::lock_guard c(s_falso.llave); return s_falso.soltadas >= 1; })); // out of the screen, out of the network
	const int ya = Cuantos("salas");
	const auto entrando = Reloj::now();
	for (int i = 0; i < 50; i++) // in and out many times: not a request each, only one each 50 ms at the most
		Mirar(true), std::this_thread::sleep_for(ms(1)), Mirar(false);
	VA(Cuantos("salas") <= ya + 1 + (Reloj::now() - entrando) / ms(p.minimo));

	// Into a room.
	Pedir("K7M2Q9X4T1BD", 571);
	Entrada e = Entrada::Nada;
	VA(Hasta(1000, [&] { return (e = VerEntrada(codigo, fallo)) == Entrada::Codigo; }) && codigo == "ABCD-EFGH-JKLM-NPQR");
	VA(VerEntrada(codigo, fallo) == Entrada::Nada && Cuantos("entrar {\"id\":\"K7M2Q9X4T1BD\",\"compilacion\":571}") == 1);
	{
		std::lock_guard c(s_falso.llave);
		s_falso.error = "llena";
	}
	Pedir("K7M2Q9X4T1BD", 571);
	VA(Hasta(1000, [&] { return (e = VerEntrada(codigo, fallo)) == Entrada::No; }) && fallo == Fallo::Llena && codigo.empty());
	{
		std::lock_guard c(s_falso.llave);
		s_falso.error.clear();
		s_falso.demora_ms = 60;
	}
	Pedir("K7M2Q9X4T1BD", 571); // and the player goes back before it comes
	std::this_thread::sleep_for(ms(10));
	Pedir("", 571);
	std::this_thread::sleep_for(ms(150));
	VA(VerEntrada(codigo, fallo) == Entrada::Nada);
	Llamar("K7M2Q9X4T1BD", "ABCD-EFGH-JKLM-NPQR");
	Llamar("K7M2Q9X4T1BD", "ABCD-EFGH-JKLM-NPQR");
	VA(Hasta(1000, [] { return Cuantos("llamar") == 1; }));
	std::this_thread::sleep_for(ms(150));
	VA(Cuantos("llamar") == 1);
	// Others are already waiting for that room: again in a moment. Not if the player went back.
	const auto Error = [](const char* error, int espera_s) { std::lock_guard c(s_falso.llave); s_falso.error = error, s_falso.espera_s = espera_s, s_falso.demora_ms = 0; };
	Error("despacio", 15);
	Llamar("AAAABBBBCCCC", "ABCD-EFGH-JKLM-NPQR");
	VA(Hasta(1000, [] { return Cuantos("llamar {\"id\":\"AAAA") >= 1; }));
	Error("", 0);
	VA(Hasta(1000, [] { return Cuantos("llamar {\"id\":\"AAAA") >= 2; }));
	std::this_thread::sleep_for(ms(100));
	const int llamadas = Cuantos("llamar");
	std::this_thread::sleep_for(ms(300));
	VA(Cuantos("llamar") == llamadas); // once it's told, no more
	{
		std::lock_guard c(s_falso.llave);
		bool bien = true;
		Reloj::time_point ultima{};
		for (size_t i = 0; i < s_falso.pedidos.size(); i++)
			if (s_falso.pedidos[i].find("\"AAAA") != std::string::npos)
				bien &= s_falso.cuando[i] - ultima >= ms(145), ultima = s_falso.cuando[i];
		VA(bien); // and not before the time it was given
	}
	Error("despacio", 15);
	Llamar("DDDDEEEEFFFF", "ABCD-EFGH-JKLM-NPQR");
	VA(Hasta(1000, [] { return Cuantos("llamar {\"id\":\"DDDD") >= 1; }));
	Pedir("", 571);
	std::this_thread::sleep_for(ms(50));
	const int hasta_volver = Cuantos("llamar");
	std::this_thread::sleep_for(ms(300));
	VA(Cuantos("llamar") == hasta_volver);
	Error("despacio", 400); // a brake of minutes: that's for who asks too much
	Llamar("GGGGHHHHJJJJ", "ABCD-EFGH-JKLM-NPQR");
	VA(Hasta(1000, [] { return Cuantos("llamar {\"id\":\"GGGG") == 1; }));
	std::this_thread::sleep_for(ms(300));
	VA(Cuantos("llamar {\"id\":\"GGGG") == 1);
	Error("", 0);

	// The menu's side never waits, whatever the server takes.
	{
		std::lock_guard c(s_falso.llave);
		s_falso.demora_ms = 400;
	}
	const auto empezo = Reloj::now();
	Mirar(true);
	Anunciar(MiSala());
	for (int i = 0; i < 2000; i++)
		VerLista(), VerAnuncio(), VerEntrada(codigo, fallo), Servidor(), Anunciar(MiSala());
	VA(Reloj::now() - empezo < ms(200));
	Limpio();

	// The host's room: announced once, again when somebody comes in, and while it waits; closed when it ends.
	Preparar(g, donde, p);
	Anuncio a = MiSala();
	Anunciar(a);
	VA(VerAnuncio().quiere);
	VA(Hasta(1000, [] { return VerAnuncio().esta; }) && VerAnuncio().fallo == Fallo::Ninguno && VerAnuncio().id.compare(0, 3, "MIA") == 0);
	for (int i = 0; i < 100; i++)
		Anunciar(a);
	std::this_thread::sleep_for(ms(100));
	VA(Cuantos("abrir") == 1 && Cuantos("sigo") == 0 && Cuantos("salas") == 0);
	{
		std::lock_guard c(s_falso.llave);
		s_falso.llaman = {"AAAA-AAAA-AAAA-AAAA", "BBBB-BBBB-BBBB-BBBB"};
	}
	VA(Hasta(1000, [] { std::lock_guard c(s_falso.llave); return s_falso.vueltas.size() == 2 && s_falso.vueltas[1] == "BBBB-BBBB-BBBB-BBBB"; }));
	const int antes = Cuantos("sigo");
	a.personas = 2;
	Anunciar(a);
	VA(Hasta(1000, [&] { return Cuantos("sigo") > antes; }) && Ultimo("\"personas\":2,\"jugando\":0}"));
	a.jugando = true;
	Anunciar(a);
	VA(Hasta(1000, [] { return Ultimo("\"personas\":2,\"jugando\":1}"); }));
	const int jugando = Cuantos("");
	std::this_thread::sleep_for(ms(900)); // 90 of its seconds: not a word during the match
	VA(Cuantos("") == jugando);
	Retirar();
	VA(Despedir(1000) && Cuantos("cerrar {\"id\":\"MIA") == 1 && !VerAnuncio().quiere && !VerAnuncio().esta);
	std::this_thread::sleep_for(ms(150));
	VA(Cuantos("cerrar") == 1);
	{
		// Two requests of the same kind never closer than the least of the protocol.
		std::lock_guard c(s_falso.llave);
		bool bien = true;
		Reloj::time_point ultimo{};
		for (size_t i = 0; i < s_falso.pedidos.size(); i++)
			if (s_falso.pedidos[i].compare(0, 4, "sigo") == 0)
				bien &= s_falso.cuando[i] - ultimo >= ms(45), ultimo = s_falso.cuando[i];
		VA(bien);
		bool calla = true; // what goes to the console's log: nothing of anybody's
		for (const std::string& l : s_falso.registro)
			calla &= l.find("ABCD") == std::string::npos && l.find("bbbb") == std::string::npos && l.find("Jugador") == std::string::npos && l.find("MIA") == std::string::npos;
		VA(calla && !s_falso.registro.empty());
	}
	Limpio();

	// Closed while it was being announced: it doesn't stay behind.
	Preparar(g, donde, p);
	{
		std::lock_guard c(s_falso.llave);
		s_falso.demora_ms = 40;
	}
	Anunciar(MiSala());
	VA(Hasta(1000, [] { return Cuantos("txt") == 1; }));
	std::this_thread::sleep_for(ms(20));
	Retirar();
	VA(Despedir(1000) && Cuantos("abrir") == Cuantos("cerrar") && !VerAnuncio().esta);
	Limpio();

	// The server forgot it: it opens again. The address isn't this house's: it isn't asked again and the room says why.
	Preparar(g, donde, p);
	Anunciar(MiSala());
	VA(Hasta(1000, [] { return VerAnuncio().esta; }));
	{
		std::lock_guard c(s_falso.llave);
		s_falso.error = "no_esta";
	}
	VA(Hasta(1000, [] { return !VerAnuncio().esta; }));
	{
		std::lock_guard c(s_falso.llave);
		s_falso.error.clear();
	}
	VA(Hasta(1500, [] { return VerAnuncio().esta; }) && Cuantos("abrir") >= 2);
	{
		std::lock_guard c(s_falso.llave);
		s_falso.error = "otra_direccion";
	}
	Anuncio otra = MiSala();
	otra.codigo = "ZZZZ-EFGH-JKLM-NPQR";
	Anunciar(otra);
	VA(Hasta(1000, [] { return VerAnuncio().fallo == Fallo::OtraDireccion; }) && !VerAnuncio().esta && VerAnuncio().quiere);
	const int veces = Cuantos("abrir");
	std::this_thread::sleep_for(ms(500));
	VA(Cuantos("abrir") == veces);
	Limpio();

	// Too many requests: not before what the server says (30 of its seconds here).
	Preparar(g, donde, p);
	{
		std::lock_guard c(s_falso.llave);
		s_falso.error = "despacio", s_falso.espera_s = 30;
	}
	Anunciar(MiSala());
	VA(Hasta(1000, [] { return VerAnuncio().fallo == Fallo::Despacio; }));
	std::this_thread::sleep_for(ms(200));
	VA(Cuantos("abrir") == 1);
	Limpio();

	// No server yet, and one that doesn't answer.
	for (const char* txt : {"", "# aun no hay\n", "http://uno.example.com\n", "<html>"})
	{
		Preparar(g, donde, p);
		{
			std::lock_guard c(s_falso.llave);
			s_falso.txt = txt;
		}
		Mirar(true);
		Pedir("K7M2Q9X4T1BD", 571);
		Anunciar(MiSala());
		VA(Hasta(1000, [] { return VerLista().fallo == Fallo::SinServidor; }) && !VerLista().buscando && Servidor() == Fallo::SinServidor);
		VA(Hasta(1000, [&] { return VerEntrada(codigo, fallo) == Entrada::No; }) && fallo == Fallo::SinServidor);
		VA(Hasta(1000, [] { return VerAnuncio().fallo == Fallo::SinServidor; }));
		std::this_thread::sleep_for(ms(100));
		VA(Cuantos("") == 1); // once each time the app opens
		Limpio();
	}
	Preparar(g, donde, p);
	{
		std::lock_guard c(s_falso.llave);
		s_falso.caido = true;
	}
	Mirar(true);
	Pedir("K7M2Q9X4T1BD", 571);
	VA(Hasta(1000, [&] { return VerEntrada(codigo, fallo) == Entrada::No; }) && fallo == Fallo::NoContesta && VerLista().fallo == Fallo::NoContesta);
	std::this_thread::sleep_for(ms(500));
	VA(Cuantos("txt") >= 2 && Cuantos("txt") <= 5); // each time later
	{
		std::lock_guard c(s_falso.llave);
		s_falso.caido = false;
	}
	VA(Hasta(2000, [] { return VerLista().salas.size() == 1; }) && VerLista().fallo == Fallo::Ninguno);
	{
		std::lock_guard c(s_falso.llave);
		s_falso.caido = true;
	}
	VA(Hasta(1000, [] { return VerLista().fallo == Fallo::NoContesta; }) && VerLista().salas.size() == 1); // what there was stays, and it says so
	Limpio();

	// Only whether there is one that answers: asked once, and again when a minute has gone by.
	Preparar(g, donde, p);
	VA(!HayLista());
	Buscar();
	VA(Hasta(1000, [] { return HayLista(); }) && Cuantos("txt") == 1 && Cuantos("salas") == 1);
	Buscar();
	std::this_thread::sleep_for(ms(300));
	VA(Cuantos("") == 2 && Servidor() == Fallo::Ninguno);
	std::this_thread::sleep_for(ms(400));
	Buscar();
	VA(Hasta(1000, [] { return Cuantos("salas") == 2; }) && Cuantos("txt") == 1);
	{
		std::lock_guard c(s_falso.llave);
		s_falso.caido = true;
	}
	std::this_thread::sleep_for(ms(700));
	Buscar();
	VA(Hasta(1000, [] { return !HayLista(); }));
	std::this_thread::sleep_for(ms(500));
	VA(Cuantos("salas") == 3); // nobody is looking: it doesn't insist
	Limpio();
	Preparar(g, donde, p);
	{
		std::lock_guard c(s_falso.llave);
		s_falso.txt = "# aun no hay\n";
	}
	Buscar();
	VA(Hasta(1000, [] { return Servidor() == Fallo::SinServidor; }) && !HayLista());
	Buscar();
	std::this_thread::sleep_for(ms(300));
	VA(Cuantos("") == 1);
	Limpio();

	// The lab's own.
	g.de_prueba = [](std::string& base) { return LeerDireccion("http://192.0.2.9:8787", true, base); };
	Preparar(g, donde, p);
	Mirar(true);
	VA(Hasta(1000, [] { return VerLista().salas.size() == 1; }) && Cuantos("txt") == 0);
	Limpio();

	// Everything at once from several threads: for the sanitizer.
	g.de_prueba = nullptr;
	Preparar(g, donde, p);
	std::atomic<bool> fin = false;
	std::vector<std::thread> hilos;
	for (int h = 0; h < 3; h++)
		hilos.emplace_back([&, h] {
			std::mt19937 azar(static_cast<unsigned>(h));
			std::string c;
			Fallo f;
			while (!fin)
			{
				Anuncio b = MiSala();
				b.codigo[0] = static_cast<char>('A' + azar() % 3);
				b.personas = 1 + static_cast<int>(azar() % 2);
				switch (azar() % 8)
				{
					case 0: Mirar(azar() % 2); break;
					case 1: ::ForjaAbiertas::Pedir(azar() % 3 ? "K7M2Q9X4T1BD" : "", 571); break;
					case 2: VerEntrada(c, f); break;
					case 3: Anunciar(b); break;
					case 4: Retirar(); break;
					case 5: Buscar(), HayLista(); break;
					case 6: Llamar(std::string(1, static_cast<char>('A' + azar() % 26)) + "AAA", "ABCD-EFGH-JKLM-NPQR"); break;
					default: VerLista(), VerAnuncio(); break;
				}
				std::this_thread::sleep_for(ms(1));
			}
		});
	std::this_thread::sleep_for(ms(1200));
	fin = true;
	for (std::thread& h : hilos)
		h.join();
	Retirar();
	VA(Despedir(2000) && !VerAnuncio().esta);
	{
		std::lock_guard c(s_falso.llave);
		s_falso.demora_ms = 300;
	}
	Anunciar(MiSala());
	std::this_thread::sleep_for(ms(120));
	Retirar();
	VA(!Despedir(20)); // who closes the program doesn't wait for a slow one
	Limpio();
}

// A made-up file with the table of a BIOS and nothing of one.
static std::vector<uint8_t> Inventada(char region, const char* fecha, uint8_t otro = 0)
{
	const std::string romver = std::string("0220") + region + "C20060905\n";
	std::string notas(16, '\x01');
	notas += std::string(fecha) + ",ROMconf,PS2" + romver.substr(0, 14) + ".bin,x@y/~/f10k/g/app/rom";
	notas.resize((notas.size() + 3) & ~size_t(3));
	const size_t primera = notas.size();
	notas += "nota de otro 20060905-111111";
	const std::vector<std::pair<std::string, std::string>> partes = {{"RESET", std::string(300, 'r')}, {"ROMDIR", std::string(16 * 7, '\0')}, {"EXTINFO", notas},
		{"ROMVER", romver}, {"SBIN", std::string(1000, 's') + static_cast<char>(otro)}, {"LOADCORE", std::string(333, 'l')}};
	std::vector<uint8_t> rom(64 * 1024);
	size_t en = 0, tabla = 0;
	for (const auto& [nombre, que] : partes)
	{
		if (nombre == "ROMDIR")
			tabla = en;
		std::copy(que.begin(), que.end(), rom.begin() + static_cast<ptrdiff_t>(en));
		en += (que.size() + 15) & ~size_t(15);
	}
	for (const auto& [nombre, que] : partes)
	{
		std::copy(nombre.begin(), nombre.end(), rom.begin() + static_cast<ptrdiff_t>(tabla));
		const size_t n = nombre == "RESET" ? primera : 4;
		rom[tabla + 10] = static_cast<uint8_t>(n), rom[tabla + 11] = static_cast<uint8_t>(n >> 8);
		rom[tabla + 12] = static_cast<uint8_t>(que.size()), rom[tabla + 13] = static_cast<uint8_t>(que.size() >> 8);
		tabla += 16;
	}
	return rom;
}

static void Bios()
{
	using namespace ForjaBiosRegion;
	const std::vector<uint8_t> usa = Inventada('A', "20060905-125913"), europa = Inventada('E', "20060905-130144"), otra = Inventada('E', "20060905-130144", 7);
	VA(Modulos(usa).size() == 6 && Modulos(usa)[3].nombre == "ROMVER" && Distintos(usa, usa).empty());
	VA(Distintos(usa, europa) == "EXTINFO ROMVER" && Distintos(usa, otra) == "EXTINFO ROMVER SBIN");
	std::vector<uint8_t> a = usa, b = europa, c = otra;
	VA(SinRegion(a) && SinRegion(b) && SinRegion(c));
	VA(a == b && a != c && Distintos(a, c) == "SBIN"); // only the labels; what runs still tells them apart
	VA(Modulos(a).size() == 6 && a != usa && std::string(a.begin(), a.end()).find("nota de otro 20060905-111111") != std::string::npos);
	std::vector<uint8_t> debug = Inventada('X', "20060905-125913"), nada(64 * 1024), corta(5);
	const std::vector<uint8_t> antes = debug;
	VA(!SinRegion(debug) && debug == antes && !SinRegion(nada) && !SinRegion(corta) && Modulos(corta).empty() && Distintos(usa, nada) == "(another table)");
	std::mt19937 azar(7);
	for (int i = 0; i < 20000; i++)
	{
		std::vector<uint8_t> rota = i % 2 ? usa : europa;
		for (int n = 0; n < 4; n++)
			rota[azar() % 1024] = static_cast<uint8_t>(azar());
		if (i % 5 == 0)
			rota.resize(azar() % rota.size());
		rota.shrink_to_fit();
		Distintos(usa, rota);
		SinRegion(rota);
	}
	VA(true);
}

// Two consoles: the guest knows that the room is open, and what each one is called changes on the way.
static void PorDentro()
{
	int tubo[2];
	if (pipe(tubo) != 0)
		return VA(false);
	const auto Prepara = [] {
		ForjaEnLinea::Ganchos g;
		g.mi_ip = [](uint8_t ip[4]) { const uint8_t a[4] = {127, 0, 0, 1}; std::memcpy(ip, a, 4); return true; };
		ForjaEnLinea::Preparar(g);
	};
	ForjaEnLinea::Casa casa;
	casa.compilacion = 571, casa.bios = 7;
	const pid_t otra = fork();
	if (otra == 0)
	{
		Prepara();
		casa.nombre = "usuario de la PS4";
		ForjaEnLinea::Juego j;
		std::snprintf(j.serie, sizeof(j.serie), "SLES-53443");
		bool bien = ForjaEnLinea::Crear(j, 2, 0, casa) && Hasta(9000, [] { return ForjaEnLinea::Ver().estado == ForjaEnLinea::Estado::Sala; });
		char codigo[32] = {};
		std::snprintf(codigo, sizeof(codigo), "%s", ForjaEnLinea::Ver().codigo.c_str());
		bien = bien && write(tubo[1], codigo, sizeof(codigo)) == sizeof(codigo);
		bien = bien && Hasta(9000, [] { return std::string(ForjaEnLinea::Ver().persona[1].nombre) == "su usuario"; });
		ForjaEnLinea::MiNombre("Jugador 1234");
		ForjaEnLinea::Abierta(true);
		bien = bien && Hasta(9000, [] { return std::string(ForjaEnLinea::Ver().persona[1].nombre) == "Jugador 5678"; });
		ForjaEnLinea::Titulo("como se llame");
		ForjaEnLinea::Abierta(false);
		bien = bien && !ForjaEnLinea::CodigoNuevo(); // there's somebody inside: the code is still that one's
		usleep(600000);
		ForjaEnLinea::Salir();
		_exit(bien ? 0 : 1);
	}
	Prepara();
	char codigo[32] = {};
	uint8_t ip[4];
	uint16_t puerto = 0;
	uint32_t secreto = 0;
	VA(read(tubo[0], codigo, sizeof(codigo)) == sizeof(codigo) && ForjaEnLinea::LeerCodigo(codigo, ip, puerto, secreto));
	casa.nombre = "Jugador 5678"; // first the one that says nothing
	const uint8_t aqui[4] = {127, 0, 0, 1};
	VA(ForjaEnLinea::EntrarA(aqui, puerto, secreto, casa) && Hasta(9000, [] { return ForjaEnLinea::Ver().estado == ForjaEnLinea::Estado::Dentro; }));
	VA(!ForjaEnLinea::Ver().abierta && std::string(ForjaEnLinea::Ver().persona[0].nombre) == "usuario de la PS4");
	ForjaEnLinea::MiNombre("su usuario");
	VA(Hasta(9000, [] { return ForjaEnLinea::Ver().abierta; }));
	VA(std::string(ForjaEnLinea::Ver().persona[0].nombre) == "Jugador 1234");
	ForjaEnLinea::Abierta(false); // not a guest's to say
	ForjaEnLinea::MiNombre("Jugador 5678");
	VA(!ForjaEnLinea::Sacar(0, 0) && !ForjaEnLinea::CodigoNuevo());
	VA(Hasta(9000, [] { return !ForjaEnLinea::Ver().abierta; }) && ForjaEnLinea::Ver().estuvo_abierta); // who came in when it was is still here
	VA(Hasta(9000, [] { return std::string(ForjaEnLinea::Ver().juego.titulo) == "como se llame"; }));
	int estado = 1;
	waitpid(otra, &estado, 0);
	VA(WIFEXITED(estado) && WEXITSTATUS(estado) == 0);
	ForjaEnLinea::Salir();
	close(tubo[0]), close(tubo[1]);
}

// 645 and 646: the short code of the host's room, and the notices of new ones, against a server made here.
static struct
{
	bool viejo = false; // the 1.15's: no /v2
	std::string error, salas; // to every /v2; what /v2/nuevas has
	int cada_s = 60, cortos = 0;
	bool bios = true;
} s_v2;

static bool PedirV2(const std::string& url, const std::string* post, int& http, std::string& cuerpo, size_t maximo)
{
	const size_t en = url.find("/v2/");
	if (en == std::string::npos)
		return Pedir(url, post, http, cuerpo, maximo);
	std::lock_guard candado(s_falso.llave);
	const std::string ruta = url.substr(en + 1);
	s_falso.pedidos.push_back(ruta + (post ? " " + *post : ""));
	s_falso.cuando.push_back(Reloj::now());
	if (s_falso.caido)
		return false;
	http = 200;
	if (s_v2.viejo)
		http = 404, cuerpo = "{\"ok\":0,\"error\":\"no_existe\"}";
	else if (!s_v2.error.empty())
		http = 404, cuerpo = "{\"ok\":0,\"error\":\"" + s_v2.error + "\"}";
	else if (ruta == "v2/corto")
	{
		char corto[20];
		std::snprintf(corto, sizeof(corto), "ABC%02d", ++s_v2.cortos);
		cuerpo = std::string("{\"ok\":1,\"corto\":\"") + corto + "\",\"llave\":\"" + std::string(64, 'c') + "\",\"caduca_s\":150,\"cada_s\":20}";
	}
	else if (ruta == "v2/sigo")
	{
		cuerpo = "{\"ok\":1,\"caduca_s\":150,\"cada_s\":20,\"llaman\":[" + (s_falso.llaman.empty() ? std::string() : "\"" + s_falso.llaman[0] + "\"") + "]}";
		s_falso.llaman.clear();
	}
	else if (ruta == "v2/entrar")
		cuerpo = "{\"ok\":1,\"codigo\":\"ABCD-EFGH-JKLM-NPQR\"}";
	else if (ruta.compare(0, 9, "v2/nuevas") == 0)
		cuerpo = "{\"ok\":1,\"cada_s\":" + std::to_string(s_v2.cada_s) + ",\"salas\":[" + s_v2.salas + "]}";
	else
		cuerpo = "{\"ok\":1}";
	return cuerpo.size() <= maximo;
}

static std::string UnaDe(const char* id, uint32_t crc, uint32_t bios, const char* nombre, int personas = 1, int compilacion = 571)
{
	return std::string("{\"id\":\"") + id + "\",\"serie\":\"SLES-53443\",\"crc\":" + std::to_string(crc) + ",\"megas\":4377,\"lugares\":2,\"personas\":" + std::to_string(personas) +
	       ",\"compilacion\":" + std::to_string(compilacion) + ",\"bios\":" + std::to_string(bios) + ",\"bios_nombre\":\"Europe v2.20\",\"nombre\":\"" + nombre +
	       "\",\"pais\":\"EC\",\"jugando\":0,\"hace_s\":3}";
}

// 700: the list left on the screen with nobody at the controller.
static void Olvidada()
{
	Ganchos g;
	g.pedir = Pedir;
	Plazos p; // a second is 10 ms
	p.lista = 60, p.minimo = 20, p.otra_vez = 60, p.ocioso = 80, p.segundo = 10, p.quieto = 600, p.lista_quieto = 1500;
	Preparar(g, "https://txt.example.com/salas.txt", p);
	const int antes = Cuantos("salas");
	Mirar(true);
	std::this_thread::sleep_for(ms(700));
	const int atento = Cuantos("salas") - antes;
	VA(atento >= 6 && atento <= 13);
	std::this_thread::sleep_for(ms(900)); // once more at the most: 1,500 from the last one
	const int olvidada = Cuantos("salas") - antes;
	VA(olvidada <= atento + 1);
	Toco(); // somebody came back: at once, and at its pace again
	VA(Hasta(200, [&] { return Cuantos("salas") - antes > olvidada; }));
	std::this_thread::sleep_for(ms(400));
	VA(Cuantos("salas") - antes >= olvidada + 4);
	for (int i = 0; i < 200; i++) // a button each time isn't a request each time
		Toco();
	std::this_thread::sleep_for(ms(30));
	VA(Cuantos("salas") - antes <= olvidada + 11);
	Mirar(false);
	Parar();
}

static void CortosYAvisos()
{
	static const char* const guardado = "/tmp/forja-avisadas.txt";
	std::remove(guardado);
	Ganchos g;
	g.pedir = PedirV2;
	g.registro = [](const char* l) { std::lock_guard c(s_falso.llave); s_falso.registro.push_back(l); };
	g.vuelta = [](const std::string& c) { std::lock_guard d(s_falso.llave); s_falso.vueltas.push_back(c); };
	g.bios = [](std::vector<MiBios>& b) { std::lock_guard d(s_falso.llave); if (s_v2.bios) b = {{0xB, "Europe v2.20", "eur.bin"}}; return s_v2.bios; };
	g.avisadas = guardado;
	Plazos p; // a second is 10 ms
	p.lista = 120, p.sigo = 200, p.minimo = 50, p.otra_vez = 60, p.ocioso = 80, p.entre_vueltas = 40, p.segundo = 10, p.primer_aviso = 100, p.entre_avisos = 1000;
	const std::string donde = "https://txt.example.com/salas.txt", mio = "ABCD-EFGH-JKLM-NPQR", otro = "ZZZZ-EFGH-JKLM-NPQR";
	const auto Pon = [](auto que) { std::lock_guard c(s_falso.llave); que(); };
	std::string codigo;
	Fallo fallo;

	// The room's: asked once though the menu says it at every turn, alive while the room is, and another one for another code.
	Preparar(g, donde, p);
	Invitar(mio, false);
	VA(VerInvitacion(mio).pidiendo && VerInvitacion(otro).corto.empty() && !VerInvitacion(otro).pidiendo);
	VA(Hasta(1000, [&] { Invitar(mio, false); return VerInvitacion(mio).corto == "ABC01"; }) && !VerInvitacion(mio).pidiendo && VerInvitacion(mio).fallo == Fallo::Ninguno);
	VA(Cuantos("v2/corto {\"codigo\":\"ABCD-EFGH-JKLM-NPQR\"}") == 1 && Cuantos("abrir") == 0 && Cuantos("salas") == 0); // and nothing in the list
	Pon([&] { s_falso.llaman = {"AAAA-AAAA-AAAA-AAAA"}; });
	VA(Hasta(1000, [] { std::lock_guard c(s_falso.llave); return s_falso.vueltas.size() == 1; }) && Cuantos("v2/sigo {\"corto\":\"ABC01\",\"llave\":\"cccc") >= 1);
	const int avisos = Cuantos("v2/sigo");
	std::this_thread::sleep_for(ms(1000)); // 100 of its seconds: one each 20
	VA(Cuantos("v2/sigo") - avisos >= 4 && Cuantos("v2/sigo") - avisos <= 6);
	Invitar(mio, true);
	const int abierta = Cuantos("v2/sigo");
	std::this_thread::sleep_for(ms(1000)); // in the list, the other one already talks
	VA(Cuantos("v2/sigo") - abierta >= 1 && Cuantos("v2/sigo") - abierta <= 2);
	Invitar(otro, false);
	VA(VerInvitacion(mio).corto.empty() && Hasta(1000, [&] { return VerInvitacion(otro).corto == "ABC02"; }));
	VA(Hasta(1000, [] { return Cuantos("v2/cerrar {\"corto\":\"ABC01\"") == 1; }));
	Pon([] { s_v2.error = "no_esta"; }); // the server lost it: another one
	VA(Hasta(2000, [&] { return VerInvitacion(otro).corto.empty(); }));
	Pon([] { s_v2.error.clear(); });
	VA(Hasta(3000, [&] { return VerInvitacion(otro).corto == "ABC03"; }));
	Invitar({}, false);
	VA(Despedir(1000) && Cuantos("v2/cerrar {\"corto\":\"ABC03\"") == 1 && VerInvitacion(otro).corto.empty());
	const int quieto = Cuantos("");
	std::this_thread::sleep_for(ms(600));
	VA(Cuantos("") == quieto); // no room, not a word

	// The guest's.
	PedirCorto("K7M2Q");
	VA(Hasta(1000, [&] { return VerEntrada(codigo, fallo) == Entrada::Codigo; }) && codigo == mio && Cuantos("v2/entrar {\"corto\":\"K7M2Q\"}") == 1);
	Llamar("K7M2Q", otro, true);
	VA(Hasta(1000, [] { return Cuantos("v2/llamar {\"corto\":\"K7M2Q\",\"codigo\":\"ZZZZ") == 1; }) && Cuantos("llamar") == 0);
	Pon([] { s_v2.error = "no_esta"; });
	PedirCorto("K7M2Q");
	VA(Hasta(1000, [&] { return VerEntrada(codigo, fallo) == Entrada::No; }) && fallo == Fallo::NoEsta && codigo.empty());
	Pedir("K7M2Q9X4T1BD", 571); // and the list's go on by their own way
	VA(Hasta(1000, [&] { return VerEntrada(codigo, fallo) == Entrada::Codigo; }) && Cuantos("entrar {\"id\":\"K7M2Q9X4T1BD\"") == 1);
	{
		std::lock_guard c(s_falso.llave);
		bool calla = true;
		for (const std::string& l : s_falso.registro)
			for (const char* secreto : {"ABC0", "cccc", "K7M2Q", "ABCD", "ZZZZ"})
				calla &= l.find(secreto) == std::string::npos;
		VA(calla);
	}
	Pon([] { s_v2.error.clear(); });
	Limpio();

	// The server of the 1.15, none, or one that doesn't answer: the long code, and nothing is asked twice for nothing.
	Preparar(g, donde, p);
	Pon([] { s_v2.viejo = true; });
	Invitar(mio, false);
	VA(Hasta(1000, [&] { return VerInvitacion(mio).fallo == Fallo::SinServidor; }) && !VerInvitacion(mio).pidiendo && VerInvitacion(mio).corto.empty());
	Yo yo;
	yo.compilacion = 571;
	yo.juegos = {{"SLES-53443", "The Warriors", 0x222, 0, {}}, {"SLUS-20946", "GTA San Andreas", 0x333, 0, {}}};
	Avisar(true, yo);
	std::this_thread::sleep_for(ms(500));
	VA(Cuantos("v2/") == 1);
	PedirCorto("K7M2Q");
	VA(Hasta(1000, [&] { return VerEntrada(codigo, fallo) == Entrada::No; }) && fallo == Fallo::SinServidor);
	Pon([] { s_v2.viejo = false; });
	Limpio();
	Preparar(g, donde, p);
	Pon([] { s_falso.caido = true; });
	Invitar(mio, false);
	Avisar(true, yo);
	VA(Hasta(1000, [&] { return VerInvitacion(mio).fallo == Fallo::NoContesta; }) && !VerInvitacion(mio).pidiendo);
	PedirCorto("K7M2Q");
	VA(Hasta(1000, [&] { return VerEntrada(codigo, fallo) == Entrada::No; }) && fallo == Fallo::NoContesta);
	Pon([] { s_falso.caido = false; });
	VA(Hasta(3000, [&] { return !VerInvitacion(mio).corto.empty(); })); // it came back: the short one appears
	Limpio();
	Preparar(g, donde, p);
	Pon([] { s_falso.caido = true; });
	Avisar(true, yo);
	std::this_thread::sleep_for(ms(1500));
	VA(Cuantos("txt") == 1); // without Internet the notices alone don't knock: one try each ten minutes
	Limpio();

	// The notices: only of what this console can go into, once each, and not too close.
	Preparar(g, donde, p);
	Pon([&] {
		s_v2.salas = UnaDe("AAAABBBBCCC1", 0x999, 0xB, "Otro juego") + "," + UnaDe("AAAABBBBCCC2", 0x222, 0xC, "Otra BIOS") + "," + UnaDe("AAAABBBBCCC3", 0x222, 0xB, "Llena", 2) + "," +
		             UnaDe("AAAABBBBCCC4", 0x222, 0xB, "Otra version", 1, 570);
		s_v2.bios = false;
	});
	Aviso a;
	Avisar(true, yo);
	std::this_thread::sleep_for(ms(50));
	VA(Cuantos("") == 0); // the app has just opened
	VA(Hasta(1000, [] { return Cuantos("v2/nuevas?c=571") == 1; }));
	Pon([&] { s_v2.salas += "," + UnaDe("ANAANAANAANA", 0x222, 0xB, "Ana"); });
	VA(Hasta(2000, [] { return Cuantos("v2/nuevas") == 2; }));
	std::this_thread::sleep_for(ms(50));
	VA(!VerAviso(a) && ParaMi() == 0); // the BIOS isn't known yet: it isn't lost either
	Pon([] { s_v2.bios = true; });
	VA(Hasta(2000, [&] { return VerAviso(a); }) && a.nombre == "Ana" && a.titulo == "The Warriors" && a.cuantas == 1 && ParaMi() == 1);
	std::this_thread::sleep_for(ms(1500));
	VA(!VerAviso(a) && ParaMi() == 1); // once
	Pon([&] { s_v2.salas = UnaDe("ANAANAANAANA", 0x222, 0xB, "Ana") + "," + UnaDe("BEABEABEABEA", 0x222, 0xB, "<b>Bea\\u202e") + "," + UnaDe("EVAEVAEVAEVA", 0x222, 0xB, "Eva"); });
	VA(Hasta(2000, [&] { return VerAviso(a); }) && a.nombre == "bBea" && a.cuantas == 2 && ParaMi() == 3);
	Pon([&] { s_v2.salas = UnaDe("LUZLUZLUZLUZ", 0x222, 0xB, "Luz"); });
	const auto una = Reloj::now();
	VA(Hasta(3000, [&] { return VerAviso(a); }) && a.nombre == "Luz" && Reloj::now() - una > ms(400)); // not before its time, but it comes
	{
		// Never closer than what the server says.
		std::lock_guard c(s_falso.llave);
		bool bien = true;
		Reloj::time_point ultima{};
		for (size_t i = 0; i < s_falso.pedidos.size(); i++)
			if (s_falso.pedidos[i].compare(0, 9, "v2/nuevas") == 0)
				bien &= s_falso.cuando[i] - ultima >= ms(595), ultima = s_falso.cuando[i];
		VA(bien);
	}
	// In a room or in a match, nothing is asked nor told.
	AvisosQuietos(true);
	Pon([&] { s_v2.salas = UnaDe("SOLSOLSOLSOL", 0x222, 0xB, "Sol"); });
	const int callado = Cuantos("");
	std::this_thread::sleep_for(ms(1500));
	VA(Cuantos("") == callado && !VerAviso(a));
	AvisosQuietos(false);
	Pon([&] { s_v2.salas = UnaDe("SOLSOLSOLSOL", 0x222, 0xB, "Sol") + "," + UnaDe("RAYRAYRAYRAY", 0x222, 0xB, "Ray"); });
	VA(Hasta(3000, [&] { return VerAviso(a); }) && a.nombre == "Sol");
	Invitar(mio, false); // and neither with a room of their own
	VA(Hasta(1000, [&] { return !VerInvitacion(mio).corto.empty(); }));
	const int suya = Cuantos("v2/nuevas");
	std::this_thread::sleep_for(ms(1500));
	VA(Cuantos("v2/nuevas") == suya);
	Limpio();

	// The app opens again (it does at the end of each game): the same rooms aren't news; what the player saw in the list isn't either.
	Preparar(g, donde, p);
	Avisar(true, yo);
	VA(Hasta(1000, [] { return Cuantos("v2/nuevas") == 1; }));
	std::this_thread::sleep_for(ms(50));
	VA(!VerAviso(a) && ParaMi() == 2);
	Mirar(true); // K7M2Q9X4T1BD, of a game that this player hasn't: the mark goes
	VA(Hasta(1000, [] { return ParaMi() == 0; }));
	Avisar(false);
	Mirar(false);
	std::this_thread::sleep_for(ms(100));
	const int apagado = Cuantos("");
	std::this_thread::sleep_for(ms(900));
	VA(Cuantos("") == apagado); // off, nothing is asked
	Limpio();

	// It waited for a movie to end: too late to tell it.
	Preparar(g, donde, p);
	Pon([&] { s_v2.salas = UnaDe("MARMARMARMAR", 0x222, 0xB, "Mar"); });
	Avisar(true, yo);
	VA(Hasta(1000, [] { return Cuantos("v2/nuevas") == 1; }));
	std::this_thread::sleep_for(ms(1900));
	VA(!VerAviso(a) && !VerAviso(a));
	Limpio();
	Pon([] { s_v2 = {}; });
	std::remove(guardado);
}

// The host against who takes a place and doesn't play: guests in another process, each time a new console (another id, the same address).
struct Visita
{
	uint32_t secreto;
	uint16_t puerto;
	bool tiene; // the game
	int se_queda; // ms inside, if nobody takes it out
};
struct Salida
{
	bool entro;
	ForjaEnLinea::Estado estado;
	ForjaEnLinea::Motivo motivo;
};

static void Echados()
{
	using ForjaEnLinea::Estado;
	using ForjaEnLinea::Motivo;
	int va[2], viene[2];
	if (pipe(va) != 0 || pipe(viene) != 0)
		return VA(false);
	ForjaEnLinea::Ganchos g;
	g.mi_ip = [](uint8_t ip[4]) { const uint8_t a[4] = {127, 0, 0, 1}; std::memcpy(ip, a, 4); return true; };
	ForjaEnLinea::Casa casa;
	casa.compilacion = 571, casa.bios = 7;
	const uint8_t aqui[4] = {127, 0, 0, 1};
	const pid_t visitas = fork();
	if (visitas == 0)
	{
		close(va[1]);
		ForjaEnLinea::Preparar(g);
		casa.nombre = "Jugador 5678";
		for (Visita v; read(va[0], &v, sizeof(v)) == sizeof(v);)
		{
			Salida s = {};
			ForjaEnLinea::EntrarA(aqui, v.puerto, v.secreto, casa);
			ForjaEnLinea::TengoElJuego(v.tiene);
			s.entro = Hasta(3000, [] { return ForjaEnLinea::Ver().estado != Estado::Llamando; }) && ForjaEnLinea::Ver().estado == Estado::Dentro;
			if (s.entro)
				Hasta(v.se_queda, [] { return ForjaEnLinea::Ver().estado != Estado::Dentro; });
			s.estado = ForjaEnLinea::Ver().estado, s.motivo = ForjaEnLinea::Ver().motivo;
			if (write(viene[1], &s, sizeof(s)) != sizeof(s))
				break;
			ForjaEnLinea::Salir();
		}
		_exit(0);
	}
	close(va[0]);
	ForjaEnLinea::Preparar(g);
	ForjaEnLinea::g_sin_juego_ms = 1000;
	ForjaEnLinea::Juego j;
	std::snprintf(j.serie, sizeof(j.serie), "SLES-53443");
	VA(ForjaEnLinea::Crear(j, 3, 0, casa) && Hasta(9000, [] { return ForjaEnLinea::Ver().estado == Estado::Sala; }));
	const auto Manda = [&](const std::string& codigo, bool tiene, int se_queda) {
		Visita v = {};
		uint8_t ip[4];
		v.tiene = tiene, v.se_queda = se_queda;
		return ForjaEnLinea::LeerCodigo(codigo, ip, v.puerto, v.secreto) && write(va[1], &v, sizeof(v)) == sizeof(v);
	};
	const auto Vuelve = [&] { Salida s = {}; return read(viene[0], &s, sizeof(s)) == sizeof(s) ? s : Salida{}; };
	const auto Personas = [](int n) { return Hasta(3000, [&] { return ForjaEnLinea::Ver().personas == n; }); };
	const std::string primero = ForjaEnLinea::Ver().codigo;

	// With a code it waits for them: they are friends. As soon as anybody can come in, it doesn't.
	VA(Manda(primero, false, 9000) && Personas(2));
	std::this_thread::sleep_for(ms(1600));
	VA(ForjaEnLinea::Ver().personas == 2);
	ForjaEnLinea::Abierta(true);
	std::this_thread::sleep_for(ms(300));
	VA(ForjaEnLinea::Ver().personas == 2); // its time begins now
	Salida s = Vuelve();
	VA(s.entro && s.estado == Estado::Cerrado && s.motivo == Motivo::SinJuego && Personas(1));
	VA(Manda(primero, false, 9000) && Personas(2) && (s = Vuelve()).motivo == Motivo::SinJuego && Personas(1));
	VA(Manda(primero, false, 9000) && !(s = Vuelve()).entro && s.motivo == Motivo::SinJuego && ForjaEnLinea::Ver().personas == 1); // enough

	// Another code: the old one opens nothing, and who comes with the new one begins from zero.
	ForjaEnLinea::Abierta(false);
	VA(ForjaEnLinea::Ver().estuvo_abierta && ForjaEnLinea::CodigoNuevo());
	const std::string segundo = ForjaEnLinea::Ver().codigo;
	VA(!segundo.empty() && segundo != primero && ForjaEnLinea::Ver().estado == Estado::Sala && !ForjaEnLinea::Ver().estuvo_abierta);
	VA(Manda(primero, true, 500) && !(s = Vuelve()).entro && s.estado == Estado::Llamando);
	ForjaEnLinea::Abierta(true);
	VA(Manda(segundo, true, 9000) && Personas(2));
	std::this_thread::sleep_for(ms(1800));
	VA(ForjaEnLinea::Ver().personas == 2); // with the game, they stay

	// The host takes them out: that one, and not whoever is there by then.
	const uint32_t quien = ForjaEnLinea::Ver().persona[1].quien;
	VA(!ForjaEnLinea::Sacar(1, quien + 1) && !ForjaEnLinea::Sacar(0, ForjaEnLinea::Ver().persona[0].quien) && !ForjaEnLinea::Sacar(2, 0) && !ForjaEnLinea::Sacar(9, quien));
	VA(ForjaEnLinea::Sacar(1, quien) && ForjaEnLinea::Ver().personas == 1 && !ForjaEnLinea::Sacar(1, quien));
	VA((s = Vuelve()).entro && s.estado == Estado::Cerrado && s.motivo == Motivo::TeSacaron);
	VA(Manda(segundo, true, 9000) && !(s = Vuelve()).entro && s.motivo == Motivo::TeSacaron && ForjaEnLinea::Ver().personas == 1);
	VA(ForjaEnLinea::CodigoNuevo() && Manda(ForjaEnLinea::Ver().codigo, true, 300) && (s = Vuelve()).entro && s.estado == Estado::Dentro);

	close(va[1]);
	int estado = 1;
	waitpid(visitas, &estado, 0);
	VA(WIFEXITED(estado) && WEXITSTATUS(estado) == 0);
	ForjaEnLinea::Salir();
	close(viene[0]), close(viene[1]);
}

// ------------------------------------------------------------------------------------------------------------------------ with the real server

static std::string s_curl = "curl";

static bool PorCurl(const std::string& url, const std::string* post, int& http, std::string& cuerpo, size_t maximo)
{
	char donde[] = "/tmp/forja-post-XXXXXX";
	std::string orden = "'" + s_curl + "' -s -m 10 -w '\n%{http_code}' ";
	if (post)
	{
		const int f = mkstemp(donde);
		if (f < 0 || write(f, post->data(), post->size()) != static_cast<ssize_t>(post->size()))
			return false;
		close(f);
		orden = std::string("cat ") + donde + " | " + orden + "--data-binary @- "; // as PS4CoverHttp: a form
	}
	orden += "'" + url + "' 2>/dev/null";
	std::string todo;
	if (std::FILE* const p = popen(orden.c_str(), "r"))
	{
		char trozo[4096];
		for (size_t n; (n = std::fread(trozo, 1, sizeof(trozo), p)) > 0;)
			todo.append(trozo, n);
		pclose(p);
	}
	if (post)
		std::remove(donde);
	const size_t en = todo.rfind('\n');
	http = en == std::string::npos ? 0 : std::atoi(todo.c_str() + en + 1);
	cuerpo = todo.substr(0, en == std::string::npos ? 0 : en);
	return http > 0 && cuerpo.size() <= maximo;
}

static std::string s_real;
static int s_vueltas_reales = 0;

static void ConElDeVerdad()
{
	Ganchos g;
	g.pedir = PorCurl;
	g.registro = [](const char* l) { std::printf("    %s\n", l); };
	g.de_prueba = [](std::string& base) { return LeerDireccion(s_real, true, base); };
	g.vuelta = [](const std::string&) { s_vueltas_reales++; };
	Plazos p;
	p.lista = 1500, p.sigo = 3000, p.minimo = 1000, p.otra_vez = 1000, p.primer_aviso = 500;
	g.bios = [](std::vector<MiBios>& b) { b = {{0xDEADBEEF, "Europe v2.20", "eur.bin"}}; return true; };
	Preparar(g, "", p);

	// The same letters as the console's: made by ForjaEnLinea, read by the server.
	const uint8_t ip[4] = {127, 0, 0, 1};
	Anuncio a = MiSala();
	a.codigo = ForjaEnLinea::HacerCodigo(ip, 41021, 0x1234567);
	a.nombre = "José \"戦士\" <b>";
	a.crc = 0xFFFFFFFE, a.bios = 0xDEADBEEF;
	Anunciar(a);
	VA(Hasta(15000, [] { return VerAnuncio().esta || VerAnuncio().fallo != Fallo::Ninguno; }) && VerAnuncio().esta);
	const std::string id = VerAnuncio().id;
	Mirar(true);
	Sala mia;
	const auto Busca = [&] {
		for (const Sala& s : VerLista().salas)
			if (s.id == id)
			{
				mia = s;
				return true;
			}
		return false;
	};
	VA(Hasta(15000, Busca));
	std::printf("    en la lista: %s de \"%s\", %d de %d, bios %s, pais \"%s\"\n", mia.serie.c_str(), mia.nombre.c_str(), mia.personas, mia.lugares,
		mia.bios_nombre.c_str(), mia.pais.c_str());
	VA(mia.serie == a.serie && mia.crc == a.crc && mia.bios == a.bios && mia.megas == a.megas && mia.nombre == "José 戦士 b" && mia.bios_nombre == a.bios_nombre && mia.personas == 1 &&
	   mia.lugares == 2 && mia.compilacion == 571 && !mia.jugando);

	std::string codigo;
	Fallo fallo = Fallo::Ninguno;
	Entrada e = Entrada::Nada;
	const auto Entra = [&](int compilacion) {
		::ForjaAbiertas::Pedir(id, compilacion);
		return Hasta(15000, [&] { e = VerEntrada(codigo, fallo); return e == Entrada::Codigo || e == Entrada::No; });
	};
	uint8_t suya[4] = {};
	uint16_t puerto = 0;
	uint32_t secreto = 0;
	VA(Entra(571) && e == Entrada::Codigo && ForjaEnLinea::LeerCodigo(codigo, suya, puerto, secreto) && std::memcmp(suya, ip, 4) == 0 && puerto == 41021 && secreto == 0x1234567);
	VA(Entra(570) && e == Entrada::No && fallo == Fallo::OtraVersion);
	Llamar(id, ForjaEnLinea::HacerCodigo(ip, 50000, 0x1234567));
	VA(Hasta(15000, [] { return s_vueltas_reales == 1; }));

	a.personas = 2;
	Anunciar(a);
	VA(Hasta(15000, [&] { return Busca() && mia.personas == 2; }));
	VA(Entra(571) && e == Entrada::No && fallo == Fallo::Llena);
	// 645: the short code of the same room, for who types it as they hear it, and a second one that isn't in the list.
	Invitar(a.codigo, true);
	VA(Hasta(15000, [&] { return !VerInvitacion(a.codigo).corto.empty(); }));
	std::string corto = VerInvitacion(a.codigo).corto, limpio;
	const auto EntraCorto = [&](const std::string& cual) {
		PedirCorto(cual);
		return Hasta(15000, [&] { e = VerEntrada(codigo, fallo); return e == Entrada::Codigo || e == Entrada::No; });
	};
	VA(EsCorto(corto, limpio) && limpio == corto && EntraCorto(corto) && e == Entrada::Codigo && codigo == a.codigo);
	const std::string otra = ForjaEnLinea::HacerCodigo(ip, 41021, 0x7654321);
	Invitar(otra, false);
	VA(Hasta(15000, [&] { return !VerInvitacion(otra).corto.empty(); }));
	VA(EntraCorto(corto) && e == Entrada::No && fallo == Fallo::NoEsta); // the room changed its code: the one of before is of no use
	corto = VerInvitacion(otra).corto;
	VA(EntraCorto(corto) && e == Entrada::Codigo && codigo == otra);
	Llamar(corto, ForjaEnLinea::HacerCodigo(ip, 50000, 0x7654321), true);
	VA(Hasta(40000, [] { return s_vueltas_reales == 2; }));
	VA(Hasta(5000, [&] { return Busca(); }));
	const Lista ahora = VerLista();
	VA(std::count_if(ahora.salas.begin(), ahora.salas.end(), [](const Sala& s) { return s.crc == 0xFFFFFFFE; }) == 1); // the second one isn't there
	Invitar({}, false);
	VA(Despedir(15000) && EntraCorto(corto) && e == Entrada::No && fallo == Fallo::NoEsta);
	Mirar(false);
	// 646: the notice of that room, for another console: here it's its own, and there's none.
	Yo yo;
	yo.compilacion = 571;
	yo.juegos = {{a.serie, "The Warriors", a.crc, 0, {}}};
	Avisar(true, yo);
	Aviso aviso;
	std::this_thread::sleep_for(ms(1500));
	VA(!VerAviso(aviso) && ParaMi() == 0);
	Avisar(false);
	Mirar(true);

	a.jugando = true;
	Anunciar(a);
	VA(Hasta(15000, [&] { return Busca() && mia.jugando; }));
	VA(Entra(571) && e == Entrada::No && fallo == Fallo::YaEmpezo);
	Retirar();
	VA(Despedir(15000));
	VA(Hasta(15000, [&] { return !Busca(); }));
	VA(Entra(571) && e == Entrada::No && fallo == Fallo::NoEsta);
	Parar();
}

int main(int argc, char** argv)
{
	const struct
	{
		const char* nombre;
		void (*prueba)();
	} todas[] = {{"textos y dirección", Textos}, {"respuestas", Respuestas}, {"basura", Basura}, {"quién puede entrar", Entradas}, {"lo guardado", Guardado}, {"la BIOS", Bios}, {"cortos y avisos", CortosYAvisos}, {"por dentro", PorDentro}, {"echados", Echados}, {"el hilo", Hilo}, {"la lista olvidada", Olvidada}};
	for (const auto& una : todas)
	{
		const int mal = s_mal, cuantas = s_cuantas;
		una.prueba();
		std::printf("%-22s %s (%d)\n", una.nombre, s_mal == mal ? "bien" : "MAL", s_cuantas - cuantas);
	}
	if (argc > 1)
	{
		s_real = argv[1];
		if (argc > 2)
			s_curl = argv[2];
		const int mal = s_mal, cuantas = s_cuantas;
		ConElDeVerdad();
		std::printf("%-22s %s (%d)\n", "con el servidor", s_mal == mal ? "bien" : "MAL", s_cuantas - cuantas);
	}
	std::printf("%s: %d comprobaciones, %d mal\n", s_mal ? "ALGO FALLA" : "TODO BIEN", s_cuantas, s_mal);
	return s_mal != 0;
}
