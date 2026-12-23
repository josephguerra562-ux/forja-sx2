#!/bin/sh
# "Cadena sin el EE" (344 en la app): prueba en la PC de pcsx2/ForjaCadenaTramos.h, sin nada del juego.
# prueba.cpp: cadenas al azar por el armador y por un interprete aparte (lo que hoy mete el EE en los dos anillos y sus registros).
# protocolo.cpp: los cuatro hilos (copia, EE, VU1, GS), la vida de los buferes y cargar una partida a media cadena, con ThreadSanitizer.
# Al final, la misma con la carga en el orden de antes (cortar despues de esperar): tiene que fallar, o la prueba no lo ve.
# Uso: sh tools/cadena-tramos/probar.sh [cadenas] [semilla]
set -e
cd "$(dirname "$0")"
S="$(mktemp -d)"
g++ -std=c++20 -O2 -Wall -Wno-parentheses prueba.cpp -o "$S/p"
"$S/p" "${1:-200000}" "${2:-1}"
g++ -std=c++20 -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=undefined prueba.cpp -o "$S/pa"
ASAN_OPTIONS=detect_leaks=0 "$S/pa" 20000 "${2:-1}"
g++ -std=c++17 -O1 -g -fsanitize=thread -DFORJA_TRAMOS_SIN_FLUJO -I ../../pcsx2 protocolo.cpp -o "$S/t" -lpthread
setarch "$(uname -m)" -R "$S/t" 1500 "${2:-1}"
g++ -std=c++17 -O2 -I ../../pcsx2 protocolo.cpp -o "$S/t2" -lpthread
"$S/t2" 40000 "${2:-1}"
g++ -std=c++17 -O1 -g -fsanitize=thread -DFORJA_TRAMOS_SIN_FLUJO -DCARGA_MAL_ORDENADA -I ../../pcsx2 protocolo.cpp -o "$S/tm" -lpthread
if TSAN_OPTIONS=halt_on_error=1 timeout 60 setarch "$(uname -m)" -R "$S/tm" 1500 "${2:-1}" > /dev/null 2>&1; then
	echo "MAL: la prueba no ve la carga mal ordenada"
	exit 1
fi
echo "la carga en el orden de antes falla, como debe"
rm -rf "$S"
