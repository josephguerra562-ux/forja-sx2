#!/bin/bash
# Forja SX2 (680 in the app): builds and runs tools/en_linea/voz.cpp: see it. From the repository's folder.
#   bash tools/en_linea/voz.sh [voice.wav ...]
#   OPUS=<the PS4 SDK's usr folder>: with the PS4's own libopus.a (it is ordinary x86-64 code); without it, the system's
#   OPCIONES="-fsanitize=address,undefined": the same, watched
set -e
D=${DONDE:-$(mktemp -d)}; mkdir -p "$D"
if [ -n "$OPUS" ]; then
	printf 'unsigned long __stack_chk_guard = 0x5bd1e9955bd1e995;\n' > "$D/guarda.c"; gcc -c "$D/guarda.c" -o "$D/guarda.o"
	mkdir -p "$D/inc"; ln -sfn "$OPUS/include/opus" "$D/inc/opus" # and not the rest of the PS4's headers
	con="-I$D/inc -I$D/inc/opus"; lib="$OPUS/lib/libopus.a $D/guarda.o"
else
	con=""; lib="-lopus"
fi
op="-std=c++20 -O2 -g1 ${MARCA:--march=btver2} -Wall -Wextra ${OPCIONES} -I. $con"
g++ $op -c ps4/vm/ForjaVoz.cpp -o "$D/nucleo.o"
g++ $op -ffast-math tools/en_linea/voz.cpp "$D/nucleo.o" $lib -lm -o "$D/voz"
"$D/voz" "$@"
