#!/bin/bash
# Forja SX2 (631 in the app): builds and runs tools/en_linea/simular.cpp: see it. From the repository's folder.
#   bash tools/en_linea/simular.sh [minutes] [part of a case's name] [talk]
#   OTRO=<folder with another ForjaEnLinea.cpp and .h> CUALES="0 1 2 3": those consoles have that one
#   ZSTD="-I<folder> -L<folder>": where zstd is, if it isn't the system's
#   VOZ=1: with the room's voice, everybody talking (680 in the app)
#   GRUESO="1": those consoles have vm-linea-retraso-no     SEMILLA=<n>: another luck
#   PARTE=0/3: one of each three cases
set -e
D=${DONDE:-$(mktemp -d)}; mkdir -p "$D"; cp tools/en_linea/simular* "$D"/; cp ps4/vm/ForjaLanClave.h ps4/vm/ForjaEnvio.* "$D"/; : > "$D/copias.inc"
cat >> "$D/copias.inc" <<'FIN'
#include "ForjaLanClave.h"
#include "ForjaEnvio.h"
#define socket sim_socket
#define fcntl sim_fcntl
#define setsockopt sim_setsockopt
#define bind sim_bind
#define getsockname sim_getsockname
#define sendto sim_sendto
#define recvfrom sim_recvfrom
#define poll(a, b, c) sim_poll(a, b, c)
#define usleep sim_usleep
#define close sim_close
FIN
for n in 0 1 2 3; do
	de=ps4/vm; case " $CUALES " in *" $n "*) [ -n "$OTRO" ] && de=$OTRO;; esac
	for e in h cpp; do
		sed -e "s/ForjaEnLinea\.h/enlinea_$n.h/; s/\bForjaEnLinea\b/Con$n/g; s/std::chrono::steady_clock/SimReloj/g; s/std::mutex/SimMutex/g; s/std::condition_variable/SimCond/g; s/std::thread/SimThread/g" \
			-e '/#pragma once/d' "$de/ForjaEnLinea.$e" > "$D/enlinea_$n.$e"
	done
	sed -i '1i #pragma once' "$D/enlinea_$n.h"
	case " $GRUESO " in *" $n "*) sed -i 's/bool g_retraso_fino = true;/bool g_retraso_fino = false;/' "$D/enlinea_$n.cpp";; esac
	grep -q g_pantalla "$D/enlinea_$n.cpp" && echo '#define SIM_PANTALLA(f) g_pantalla = f' >> "$D/copias.inc" || echo '#define SIM_PANTALLA(f)' >> "$D/copias.inc" # an older one
	printf '#include "enlinea_%s.cpp"\n#define SIM Con%s\n#define SIM_N %s\n#include "simular_consola.inc"\n#undef SIM\n#undef SIM_N\n#undef SIM_PANTALLA\n' $n $n $n >> "$D/copias.inc"
done
g++ -std=c++20 -O2 -g1 ${VOZ:+-DSIM_VOZ} ${OPCIONES} -w -DSIM_COPIAS='"copias.inc"' -I"$D" "$D/simular.cpp" "$D/ForjaEnvio.cpp" $ZSTD -lzstd -o "$D/simular"
"$D/simular" "$@"
