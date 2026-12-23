#!/bin/sh
# Prueba en la PC del protocolo de "IOP en paralelo" (pcsx2/ForjaIopProtocolo.h). Uso, en Linux o WSL: sh tools/iop-protocolo/probar.sh
# Corre dos veces: con ThreadSanitizer (carreras) y sin Ã©l, optimizado (otros tiempos). Termina en "BIEN" las dos, o con error.
set -e
aqui=$(cd "$(dirname "$0")" && pwd)
salida=${TMPDIR:-/tmp}/iop-protocolo
mkdir -p "$salida"
CXX=${CXX:-g++}
$CXX -std=c++20 -O1 -g -Wall -Wno-parentheses -Wno-interference-size -fsanitize=thread "$aqui/prueba.cpp" -o "$salida/tsan" -pthread
$CXX -std=c++20 -O2 -g -Wall -Wno-parentheses "$aqui/prueba.cpp" -o "$salida/normal" -pthread
# Sin ASLR: con el azar de direcciones de los núcleos nuevos, ThreadSanitizer no arranca ("unexpected memory mapping").
TSAN_OPTIONS="halt_on_error=1 second_deadlock_stack=1" timeout 900 setarch "$(uname -m)" -R "$salida/tsan" "${1:-20}" "${2:-20000}"
timeout 900 "$salida/normal" "${3:-60}" "${4:-60000}"
