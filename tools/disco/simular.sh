#!/bin/bash
# The disc's detection and copy on the PC, with a made-up drive (simular.cpp). Needs g++ and zlib's library (its header isn't needed). bash tools/disco/simular.sh [test [v]]
set -e
here=$(cd "$(dirname "$0")" && pwd)
vm=${VM:-$here/../../ps4/vm}
out=${OUT:-$(mktemp -d)}
data=${DATA:-$out/data}
mkdir -p "$out/stub/orbis" "$data"
echo 'extern "C" int sceKernelDlsym(int, const char*, void**);' > "$out/stub/orbis/libkernel.h"
echo 'extern "C" int sceSystemServicePowerTick();' > "$out/stub/orbis/SystemService.h"
cat > "$out/stub/zlib.h" <<'H'
#pragma once
typedef unsigned char Bytef; typedef unsigned int uInt; typedef unsigned long uLong; typedef long z_off_t;
#define Z_NULL 0
extern "C" { uLong crc32(uLong, const Bytef*, uInt); uLong crc32_combine(uLong, uLong, z_off_t); }
H
if [ ! -x "$out/simular" ] || [ -n "$OTRA" ]; then
	g++ -std=c++20 -O2 -g ${SAN:+-fsanitize=$SAN} $MAS -I"$out/stub" -I"$vm" -include fcntl.h -include sys/wait.h -include sched.h \
		"$here/simular.cpp" "$vm/PhysicalDisc.cpp" "$vm/DiscCopy.cpp" -o "$out/simular" \
		-Wl,--wrap=ioctl,--wrap=open,--wrap=write $(ls /usr/lib/x86_64-linux-gnu/libz.so.1) -lpthread
fi
# /data is the console's: here, a folder of our own, only for this run
unshare -m bash -c 'mount --bind "$1" /data && shift && exec "$@"' - "$data" "$out/simular" "$@"
