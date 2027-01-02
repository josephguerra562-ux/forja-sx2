# Forja SX2 1.16 (665): the program of a game's shortcut on the home screen (main.c), linked on its own with the SDK's own crt1.o and C
# library (none of Forja's runtime: no heap, no log thread), signed as Forja's is, and put inside <target> as data (incrustar.S).
function(forja_acceso_directo target)
  set(source ${CMAKE_CURRENT_FUNCTION_LIST_DIR})
  set(out ${CMAKE_BINARY_DIR}/acceso_directo)
  file(MAKE_DIRECTORY ${out})
  set(flags -target x86_64-pc-freebsd12-elf -D_GNU_SOURCE -D__PS4__ -D__OPENORBIS__ -D__ORBIS__ -DPS4 -D__BSD_VISIBLE -D_BSD_SOURCE
    -isysroot ${OPENORBIS} -isystem ${PS4_SYSROOT}/libc-overlay -isystem ${OPENORBIS}/include -I${OPENORBIS}/usr/include)
  add_custom_command(
    OUTPUT ${out}/lanzador.o
    COMMAND ${CMAKE_C_COMPILER} ${flags} -std=gnu23 -O2 -march=btver2 -fPIC -funwind-tables -Wall -Wno-unknown-pragmas -c ${source}/main.c -o ${out}/main.o
    COMMAND ${CMAKE_LINKER} -m elf_x86_64 -pie --eh-frame-hdr --script ${PS4_LINK_SCRIPT} -L${OPENORBIS}/lib -L${OPENORBIS}/usr/lib
      -o ${out}/acceso ${OPENORBIS}/lib/crt1.o ${out}/main.o --start-group -lSceSysmodule -lSceSystemService -lSceUserService
      -lkernel -lc -lclang_rt.builtins-x86_64 -lSceLibcInternal --end-group
    COMMAND ${CMAKE_COMMAND} -E env OO_PS4_TOOLCHAIN=${OPENORBIS} ${OPENORBIS}/bin/create-fself -in=${out}/acceso
      -out=${out}/acceso.oelf --eboot ${out}/eboot.bin --paid ${PS4_PAID} --authinfo ${PS4_AUTH_INFO}
    COMMAND ${CMAKE_COMMAND} -DOELF=${out}/acceso.oelf -P ${source}/../../toolchain/check-oelf.cmake
    COMMAND ${CMAKE_C_COMPILER} -target x86_64-pc-freebsd12-elf "-DFORJA_LANZADOR=\"${out}/eboot.bin\"" -c ${source}/incrustar.S -o ${out}/lanzador.o
    DEPENDS ${source}/main.c ${source}/incrustar.S ${PS4_LINK_SCRIPT}
    VERBATIM)
  set_source_files_properties(${out}/lanzador.o PROPERTIES EXTERNAL_OBJECT TRUE GENERATED TRUE)
  target_sources(${target} PRIVATE ${out}/lanzador.o)
endfunction()
