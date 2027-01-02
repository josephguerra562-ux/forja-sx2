#!/bin/bash
# Forja SX2 (656 in the app): builds and runs tools/en_linea/sala_juego.cpp: see it. From the repository's folder.
set -e
D=${DONDE:-$(mktemp -d)}
tr -d '\r' < ps4/vm/GameMenu.cpp | awk '/^\t\tclass OnlineRoom$/{p=1} p{print} p&&/^\t\t};$/{exit}' > "$D/sala.inc"
g++ -std=c++20 -O1 -g ${OPCIONES} -w -pthread -I"$D" -Ips4/vm tools/en_linea/sala_juego.cpp ps4/vm/ForjaEnLinea.cpp ps4/vm/ForjaEnvio.cpp ps4/vm/ForjaAbiertas.cpp ps4/vm/ForjaReabrir.cpp ps4/vm/ForjaVolver.cpp $ZSTD -lzstd -o "$D/sala_juego"
"$D/sala_juego"
