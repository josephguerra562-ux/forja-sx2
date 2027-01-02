#!/bin/bash
# Forja SX2 (630 in the app): entrar.cpp against servidor.py, both here. From the repository's folder.
set -e
D=${DONDE:-$(mktemp -d)}; mkdir -p "$D"
python3 - "$D/claves.txt" <<'FIN'
import random, sys
azar = random.Random(20261231)
raras = ["clave-de-juguete", "Con Espacios en medio", " espacio al principio", "espacio al final ", "a+b&c=d%e#f?g/h", "%20%26+", "\"comillas\" 'simples' `otras`", "\\barra\\n", "ñandúÁÉÍ", "Größe€",
         "пароль", "パスワード", "كلمة", "😀 emoji", "x" * 72, "y" * 199, "&t=llave&p=otra", "0", "MAYUSCULAS y minusculas 123!", "{json:\"x\"}", "<b>x</b>", "a;b,c|d~e^f", "%", "+", "&&&&"]
simbolos = [chr(c) for c in range(33, 127)] + list(" ñÑçáéíóúüß€")
raras += ["".join(azar.choice(simbolos) for _ in range(azar.randint(1, 60))) for _ in range(400)]
with open(sys.argv[1], "w", encoding="utf-8", newline="\n") as f:
    for i, clave in enumerate(raras):
        f.write(("PruebaForja" if i == 0 else f"jugador{i}") + "\t" + clave + "\n")
FIN
R=3rdparty/rcheevos
for f in rc_api_user rc_api_common; do gcc -O1 -g -fsanitize=address,undefined -w -I$R/include -I$R/src -c $R/src/rapi/$f.c -o "$D/$f.o"; done
gcc -O1 -g -w -I$R/include -I$R/src -c $R/src/rc_util.c -o "$D/rc_util.o"
gcc -O1 -g -w -I$R/include -I$R/src -c $R/src/rc_compat.c -o "$D/rc_compat.o"
g++ -std=c++20 -O1 -g -Wall -Wextra -fsanitize=address,undefined -Ips4/vm -I$R/include tools/logros/entrar.cpp "$D"/*.o -o "$D/entrar"
rm -f "$D/puerto"
python3 tools/logros/servidor.py "$D/puerto" "$D/claves.txt" & S=$!
trap 'kill $S' EXIT
for _ in $(seq 50); do [ -s "$D/puerto" ] && break; sleep 0.1; done
"$D/entrar" "$D/puerto" "$D/claves.txt"
