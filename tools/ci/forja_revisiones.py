# SPDX-License-Identifier: GPL-3.0+
# -*- coding: utf-8 -*-
"""Forja SX2 (2026-11-14): las revisiones rápidas que corre GitHub antes de compilar (build.yml), y que se pueden correr en la PC.

Salen de la auditoría de ese día (informes/AUDITORIA_INGENIERIA_2026-11-14.md del laboratorio): errores que hasta ahora se veían recién en
la PS4 o en una compilación fallida, atrapados en segundos y sin dependencias (solo Python 3).

  textos   cada texto del código en los 12 idiomas, con los mismos %s/%u (ps4/vm/assets/lang/idiomas.py)
  letras   cada letra de las traducciones de ruso, árabe, chino, japonés y coreano está en su fuente (assets/fonts/*.ttf), y las de
           los idiomas latinos dentro de lo que cubre Gontserrat (latín básico, Latin-1 y Latin Extendido-A) o de lo que ya usa el español
  perfiles los perfiles de fábrica (assets/perfiles/*.ini): sin comentarios al final de una línea (el lector de PCSX2 no los acepta),
           sin claves repetidas fuera de las listas, claves de [Forja] que el emulador lee, números donde van números
  efectos  las listas de efectos de fábrica (assets/efectos/*.bin) son del mismo tfx.glsl que va en el paquete: su huella se calcula
           como la calcula el emulador (ForjaEffectsCode, FNV-1a), con el archivo en CRLF como queda al armar el paquete en Windows. Si
           no coincide, la PS4 descarta todas las listas en silencio ("from other effects' code") y vuelven los tirones
  extern   cada variable compartida (g_forja_*, g_orbis_*) declarada con "extern" en un archivo tiene el mismo tipo que donde se define
           (si no coincide, compila y enlaza igual, y falla en la PS4; la 134 no enlazó por una de estas)
  espacios lo compartido entre archivos (Forja*(), g_forja_*, g_orbis_*) se declara y se define en el mismo espacio de nombres: un
           "extern" dentro de un namespace nombra otra cosa (la 134 y la 141 no armaron el EBOOT por eso; la revisión en la PC no enlaza)

Uso: python3 tools/ci/forja_revisiones.py [textos|letras|perfiles|efectos|extern|espacios ...]   (sin nada: todas). Sale con 1 si alguna falla."""
import re
import struct
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
VM = ROOT / "ps4" / "vm"
LANG = VM / "assets" / "lang"
try:
    sys.stdout.reconfigure(encoding="utf-8")
except AttributeError:
    pass


def textos():
    r = subprocess.run([sys.executable, str(LANG / "idiomas.py")], cwd=str(LANG), capture_output=True, text=True, encoding="utf-8")
    malos = [l for l in r.stdout.splitlines() if re.search(r"[1-9]\d* (faltan|con problemas)", l)]
    for l in malos[:12]:
        print("   " + l)
    if r.returncode != 0 and not malos:
        print("   " + (r.stdout + r.stderr).strip().splitlines()[-1] if (r.stdout + r.stderr).strip() else "   idiomas.py falló")
    return r.returncode == 0


def cmap(path):
    """Los caracteres de una fuente TrueType/OpenType (tabla cmap, formatos 4 y 12), sin librerías."""
    data = path.read_bytes()
    num = struct.unpack(">H", data[4:6])[0]
    tables = {}
    for i in range(num):
        tag, _, off, length = struct.unpack(">4sIII", data[12 + 16 * i:28 + 16 * i])
        tables[tag] = (off, length)
    base = tables[b"cmap"][0]
    count = struct.unpack(">H", data[base + 2:base + 4])[0]
    chars = set()
    for i in range(count):
        _, _, off = struct.unpack(">HHI", data[base + 4 + 8 * i:base + 12 + 8 * i])
        sub = base + off
        fmt = struct.unpack(">H", data[sub:sub + 2])[0]
        if fmt == 4:
            segx2 = struct.unpack(">H", data[sub + 6:sub + 8])[0]
            ends = struct.unpack(f">{segx2 // 2}H", data[sub + 14:sub + 14 + segx2])
            starts = struct.unpack(f">{segx2 // 2}H", data[sub + 16 + segx2:sub + 16 + 2 * segx2])
            deltas = struct.unpack(f">{segx2 // 2}h", data[sub + 16 + 2 * segx2:sub + 16 + 3 * segx2])
            ro_at = sub + 16 + 3 * segx2
            ros = struct.unpack(f">{segx2 // 2}H", data[ro_at:ro_at + segx2])
            for k, (s, e) in enumerate(zip(starts, ends)):
                for c in range(s, e + 1):
                    if c == 0xFFFF:
                        continue
                    if ros[k] == 0:
                        g = (c + deltas[k]) & 0xFFFF
                    else:
                        at = ro_at + 2 * k + ros[k] + 2 * (c - s)
                        g = struct.unpack(">H", data[at:at + 2])[0]
                        g = (g + deltas[k]) & 0xFFFF if g else 0
                    if g:
                        chars.add(c)
        elif fmt == 12:
            groups = struct.unpack(">I", data[sub + 12:sub + 16])[0]
            for j in range(groups):
                s, e, g = struct.unpack(">III", data[sub + 16 + 12 * j:sub + 28 + 12 * j])
                chars.update(range(s, e + 1))
    return chars


def letras():
    fuentes = {"ru": "Forja-Cirilico.ttf", "ar": "NotoSansArabic-Forja.ttf", "ja": "NotoSansJP-Forja.ttf", "ko": "NotoSansKR-Forja.ttf",
               "zh": "NotoSansSC-Forja.ttf"}
    # Lo de Gontserrat (la fuente latina del sistema, no está en el repositorio): latín básico, Latin-1, Latin Extendido-A y la
    # puntuación de uso común.
    latin = set(range(0x20, 0x7F)) | set(range(0xA0, 0x180)) | {0x2013, 0x2014, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2026,
                                                               0x20AC, 0x2192, 0x00B7}
    # Y lo que usa el español (el idioma base, que ya se ve en la PS4: por ejemplo el botón □).
    espanol = {ord(c) for l in (LANG / "en.lng").read_text(encoding="utf-8").splitlines() if l.startswith("es:") for c in l[3:]}
    ok = True
    for lng in sorted(LANG.glob("*.lng")):
        code = lng.stem
        textos_tr = [l[3:].strip() for l in lng.read_text(encoding="utf-8").splitlines() if l.startswith("tr:")]
        tiene = latin | espanol
        if code in fuentes:
            tiene |= cmap(VM / "assets" / "fonts" / fuentes[code])
        faltan = sorted({c for t in textos_tr for c in t if ord(c) > 0x7E and ord(c) not in tiene})
        if faltan:
            ok = False
            print(f"   {code}: letras que su fuente no tiene: {' '.join(faltan[:40])}"
                  + (" (rehacer las fuentes: ps4/vm/assets/fonts/fuentes.py, o cambiar la palabra)" if code in fuentes else ""))
    return ok


def claves_forja():
    """Las claves de [Forja] que el emulador lee o escribe (ForjaGameProfile.h, main.cpp y los demás)."""
    claves = set()
    for p in [ROOT / "pcsx2" / "ForjaGameProfile.h"] + list(VM.glob("*.cpp")) + list((ROOT / "pcsx2").glob("*.cpp")):
        t = p.read_text(encoding="utf-8", errors="replace")
        claves |= set(re.findall(r'"Forja",\s*"([A-Za-z0-9]+)"', t))
        if p.name == "ForjaGameProfile.h":
            claves |= set(re.findall(r'read_int\("([A-Za-z0-9]+)"', t))
            claves |= set(re.findall(r'\{"([A-Z][A-Za-z0-9]+)",\s*&v\.', t))
    return claves


def perfiles():
    conocidas = claves_forja()
    texto_libre = {"Nucleos", "Huellas", "GSQuitar", "VU1Quitar"}  # valores que no son un número
    listas = {"Patches", "Cheats"}  # secciones donde una clave repetida es una lista
    ok = True
    for ini in sorted((VM / "assets" / "perfiles").glob("*.ini")):
        seccion, vistas = None, {}
        for n, linea in enumerate(ini.read_text(encoding="utf-8").splitlines(), 1):
            t = linea.strip()
            if not t or t[0] in ";#":
                continue
            donde = f"   {ini.name}:{n}:"
            if t.startswith("["):
                if not t.endswith("]"):
                    print(donde, "sección mal cerrada:", t)
                    ok = False
                seccion = t.strip("[]")
                vistas = {}
                continue
            if "=" not in t or seccion is None:
                print(donde, "línea que no es 'clave = valor':", t[:60])
                ok = False
                continue
            clave, valor = (x.strip() for x in t.split("=", 1))
            if re.search(r"\s[;#]", valor):
                print(donde, f"comentario al final de la línea (el lector de PCSX2 lo toma como parte del valor): {t[:60]}")
                ok = False
            if clave in vistas and seccion not in listas:
                print(donde, f"'{clave}' repetida en [{seccion}] (antes en la línea {vistas[clave]})")
                ok = False
            vistas.setdefault(clave, n)
            if seccion == "Forja":
                if clave not in conocidas:
                    print(donde, f"[Forja] {clave}: el emulador no lee esa clave (¿mal escrita?)")
                    ok = False
                elif clave not in texto_libre and not re.fullmatch(r"-?\d+", valor):
                    print(donde, f"[Forja] {clave} = {valor}: tiene que ser un número")
                    ok = False
    return ok


def efectos():
    import struct as _st
    raw = (ROOT / "bin" / "resources" / "shaders" / "vulkan" / "tfx.glsl").read_bytes()
    crlf = raw.replace(b"\r\n", b"\n").replace(b"\n", b"\r\n")
    h = 1469598103934665603
    for b in crlf:
        h = ((h ^ b) * 1099511628211) & 0xFFFFFFFFFFFFFFFF
    h = ((h ^ 32) * 1099511628211) & 0xFFFFFFFFFFFFFFFF  # sizeof(PipelineSelector)
    ok = True
    listas = sorted((VM / "assets" / "efectos").glob("*.bin"))
    for lista in listas:
        cab = lista.read_bytes()[:24]
        if len(cab) < 24:
            print(f"   {lista.name}: muy corta")
            ok = False
            continue
        magia, version, codigo, cuenta, _ = _st.unpack("<IIQII", cab)
        if magia != 0x46454A46 or version != 1:
            print(f"   {lista.name}: no es una lista de efectos (firma {magia:#x}, versión {version})")
            ok = False
        elif codigo != h:
            print(f"   {lista.name}: es de otro tfx.glsl ({codigo:#018x}; el del paquete da {h:#018x}): hay que volver a bajarla de la PS4"
                  " o no tocar tfx.glsl")
            ok = False
        else:
            # un efecto de dos pasadas (579) son dos puestos seguidos: la primera (funde 1-6) y, detrás, la segunda (7)
            datos = lista.read_bytes()[24:]
            funde = [(_st.unpack_from("<Q", datos, 32 * i + 8)[0] >> 34) & 7 for i in range(min(cuenta, len(datos) // 32))]
            sueltas = [i for i, f in enumerate(funde) if (f in range(1, 7) and funde[i + 1:i + 2] != [7]) or (f == 7 and (i == 0 or funde[i - 1] in (0, 7)))]
            if len(datos) != 32 * cuenta or sueltas:
                print(f"   {lista.name}: " + (f"parejas rotas en los puestos {sueltas}: se sumó de 32 en 32 bytes (efectos_de_reportes.py lo hace por piezas)"
                                              if sueltas else "el tamaño no cuadra con la cuenta"))
                ok = False
    # 639: los efectos ya traducidos son de este mismo texto (con otro no se rompe nada, pero dejan de servir sin avisar)
    paquete = VM / "assets" / "efectos" / "traducidos.fjsp"
    if paquete.exists():
        cab = paquete.read_bytes()[:32]
        magia, version, codigo, cuenta, _, _, propios = _st.unpack("<IIQIIII", cab.ljust(32, b"\0"))
        if magia != 0x50534A46 or version != 1 or codigo != h or not cuenta:
            print(f"   {paquete.name}: no es de este tfx.glsl ({codigo:#018x}; el del paquete da {h:#018x}): hay que rehacerlo (hacer_paquete.sh)")
            ok = False
        else:
            print(f"   {cuenta} efectos ya traducidos, del mismo tfx.glsl")
        # 729: y los propios de la app (convertir, mostrar, entrelazar...), en el orden de hacer_paquete.cpp
        p = 2166136261
        for n in ("vulkan/convert.glsl", "vulkan/present.glsl", "vulkan/interlace.glsl", "vulkan/merge.glsl", "vulkan/shadeboost.glsl",
                  "vulkan/imgui.glsl", "vulkan/cas.glsl", "common/fxaa.fx", "common/ffx_a.h", "common/ffx_cas.h"):
            for b in (ROOT / "bin" / "resources" / "shaders" / n).read_bytes().replace(b"\r\n", b"\n").replace(b"\n", b"\r\n"):
                p = ((p ^ b) * 16777619) & 0xFFFFFFFF
        if p != propios:
            print(f"   {paquete.name}: los efectos propios de la app son de otros textos ({propios:#010x}; los del paquete dan {p:#010x}):"
                  " hay que rehacerlo (hacer_paquete.sh)")
            ok = False
    if listas and ok:
        print(f"   {len(listas)} listas del mismo tfx.glsl ({h:#018x})")
    return ok


def _tipo(t):
    t = re.sub(r"\bFORJA_(?:FRONT|BACK)_S\b", " ", t)  # la 573: en qué zona de la memoria va la variable; no es parte del tipo
    t = re.sub(r"\s+", " ", t.replace("static ", "").strip())
    for a, b in (("std::uint32_t", "u32"), ("uint32_t", "u32"), ("std::uint64_t", "u64"), ("uint64_t", "u64"),
                 ("std::int32_t", "s32"), ("int32_t", "s32"), ("std::int64_t", "s64"), ("int64_t", "s64"),
                 ("std::uint8_t", "u8"), ("uint8_t", "u8"), ("std::size_t", "size_t"), ("unsigned int", "unsigned")):
        t = re.sub(r"\b" + re.escape(a) + r"\b", b, t)
    return t.replace(" <", "<").replace("< ", "<").replace(" >", ">")


def extern():
    archivos = [p for d in ("pcsx2", "ps4") for p in (ROOT / d).rglob("*")
                if p.suffix in (".cpp", ".h", ".inl") and "deps" not in p.parts and "prefix" not in p.parts]
    decl = re.compile(r"^\s*extern\s+(?!\"C\")([\w:<>,\s]+?)\s+((?:g_(?:forja|orbis)_\w+\s*(?:\[[^\]]*\])?\s*,\s*)*"
                      r"g_(?:forja|orbis)_\w+\s*(?:\[[^\]]*\])?)\s*;")
    defi = re.compile(r"^(?:static\s+)?([\w:<>,]+(?:\s+[\w:<>,]+)*?)\s+((?:g_(?:forja|orbis)_\w+\s*(?:\[[^\]]*\])?\s*"
                      r"(?:[{=][^,;]*)?\s*,\s*)*g_(?:forja|orbis)_\w+)\s*(?:\[[^\]]*\])?\s*(?:\{|=|;)")
    externs, defs = {}, {}
    for p in archivos:
        rel = p.relative_to(ROOT).as_posix()
        for linea in p.read_text(encoding="utf-8", errors="replace").splitlines():
            m = decl.match(linea)
            if m:
                for nombre in re.findall(r"g_(?:forja|orbis)_\w+", m.group(2)):
                    externs.setdefault(nombre, set()).add((_tipo(m.group(1)), rel))
                continue
            if linea[:1] in (" ", "\t") or "extern" in linea or linea.lstrip().startswith(("//", "return", "#")) or "(" in linea.split("=")[0]:
                continue
            m = defi.match(linea)
            if m:
                for nombre in re.findall(r"g_(?:forja|orbis)_\w+", m.group(2)):
                    defs.setdefault(nombre, set()).add((_tipo(m.group(1)), rel))
    ok = True
    for nombre, usos in sorted(externs.items()):
        definidas = defs.get(nombre)
        if not definidas:
            continue  # definida de otra forma (dentro de una macro o en una línea partida): no se juzga
        tipos_def = {t for t, _ in definidas}
        for t, rel in sorted(usos):
            if t not in tipos_def:
                ok = False
                print(f"   {nombre}: '{t}' en {rel}, pero se define como '{' / '.join(sorted(tipos_def))}' en "
                      f"{' / '.join(sorted({r for _, r in definidas}))}")
    return ok


def tls():
    """La 147 (2026-11-19): un "extern thread_local" leído desde otro archivo hace que clang llame a una función de inicio (_ZTH...) que el
    armado del FSELF de la PS4 no encuentra: la compilación se cae al final ("missing module for symbol _ZTH..."). Solo pasan los del
    traductor (common/emitter, pcsx2/x86/iCore.h), que enlazan desde siempre."""
    permitidos = {"common/emitter/x86types.h", "pcsx2/x86/iCore.h"}
    malos = []
    for base in ("common", "pcsx2", "ps4"):
        for ruta in (ROOT / base).rglob("*"):
            if ruta.suffix not in (".cpp", ".h", ".hpp", ".inl") or "3rdparty" in ruta.parts:
                continue
            rel = ruta.relative_to(ROOT).as_posix()
            if rel in permitidos:
                continue
            for n, linea in enumerate(ruta.read_text(encoding="utf-8", errors="replace").splitlines(), 1):
                if re.match(r"\s*extern\s+thread_local\b", linea):
                    malos.append(f"{rel}:{n}: {linea.strip()[:100]}")
    for m in malos:
        print("   " + m + " -> dejarla en su archivo y leerla con una función")
    return not malos


def _espacios_por_linea(texto):
    """El número de namespaces abiertos al empezar cada línea (sin contar llaves en comentarios, textos ni líneas #)."""
    pila, profundidades = [], []
    i, n = 0, len(texto)
    linea_ini = True
    estado = None  # None, "//", "/*", '"', "'"
    pendiente_ns = False
    palabra = ""
    while i < n:
        c = texto[i]
        if linea_ini:
            profundidades.append(sum(1 for x in pila if x))
            linea_ini = False
            if estado is None and texto[i:i + 200].lstrip(" \t").startswith("#"):
                j = texto.find("\n", i)
                while j > 0 and texto[j - 1] == "\\":
                    j = texto.find("\n", j + 1)
                    profundidades.append(profundidades[-1])
                i = n if j == -1 else j
                continue
        if c == "\n":
            linea_ini = True
            if estado == "//":
                estado = None
            i += 1
            continue
        if estado == "//":
            i += 1
            continue
        if estado == "/*":
            if texto.startswith("*/", i):
                estado = None
                i += 2
            else:
                i += 1
            continue
        if estado in ('"', "'"):
            if c == "\\":
                i += 2
                continue
            if c == estado:
                estado = None
            i += 1
            continue
        if texto.startswith("//", i):
            estado = "//"
            i += 2
            continue
        if texto.startswith("/*", i):
            estado = "/*"
            i += 2
            continue
        if c in ('"', "'"):
            if c == "'" and i > 0 and texto[i - 1].isalnum() and i + 1 < n and texto[i + 1].isalnum():
                i += 1  # separador de dígitos (1'000)
                continue
            estado = c
            i += 1
            continue
        if c.isalnum() or c == "_":
            palabra += c
        else:
            if palabra == "namespace":
                pendiente_ns = True
            palabra = ""
            if c == "{":
                pila.append(pendiente_ns)
                pendiente_ns = False
            elif c == "}":
                if pila:
                    pila.pop()
            elif c in ";=(":
                pendiente_ns = False  # "namespace x = y;" o "using namespace x;"
        i += 1
    return profundidades


def espacios():
    archivos = [p for d in ("pcsx2", "ps4") for p in (ROOT / d).rglob("*")
                if p.suffix in (".cpp", ".inl") and "deps" not in p.parts and "prefix" not in p.parts and "3rdparty" not in p.parts]
    nombre_re = r"(Forja\w+|g_(?:forja|orbis)_\w+)"
    ext = re.compile(r"^\s*extern\s+(?!\"C\")[^;(]*?\b" + nombre_re + r"\s*[\[(;,=]")
    defi_f = re.compile(r"^(?!(?:extern|static|return|else|if|while|for)\b)[\w:<>*&]+(?:\s+[\w:<>*&]+)*?\s+[*&]?" + nombre_re
                        + r"\s*\([^;]*$")
    defi_v = re.compile(r"^(?!(?:extern|static|return)\b)[\w:<>,]+(?:\s+[\w:<>,]+)*?\s+(g_(?:forja|orbis)_\w+)\s*(?:\[[^\]]*\])?\s*(?:\{|=|;)")
    externs, defs = [], {}
    for p in archivos:
        rel = p.relative_to(ROOT).as_posix()
        texto = p.read_text(encoding="utf-8", errors="replace").replace("\r\n", "\n")
        prof = _espacios_por_linea(texto)
        for k, linea in enumerate(texto.split("\n")):
            d = prof[k] if k < len(prof) else 0
            m = ext.match(linea)
            if m:
                externs.append((m.group(1), d, rel, k + 1))
                continue
            if linea[:1] in (" ", "\t") or linea.lstrip().startswith(("//", "#")):
                continue
            m = defi_f.match(linea) or defi_v.match(linea)
            if m:
                defs.setdefault(m.group(1), set()).add((d, rel))
    ok = True
    for nombre, d, rel, num in externs:
        donde = defs.get(nombre)
        if not donde:
            continue  # definida de otra forma (una macro, una línea partida): no se juzga
        if all(dd != d for dd, _ in donde):
            ok = False
            print(f"   {nombre}: el extern de {rel}:{num} está dentro de {d} namespace(s), y se define dentro de "
                  f"{' / '.join(sorted({str(dd) for dd, _ in donde}))} en {' / '.join(sorted({r for _, r in donde}))}")
    return ok


REVISIONES = {"textos": (textos, "Textos en los 12 idiomas"), "letras": (letras, "Letras de las traducciones en sus fuentes"),
              "perfiles": (perfiles, "Perfiles de fábrica"), "efectos": (efectos, "Listas de efectos del mismo sombreador"),
              "extern": (extern, "Variables compartidas con el mismo tipo"),
              "espacios": (espacios, "Lo compartido, en el mismo espacio de nombres"),
              "hilos": (tls, "Variables de hilo (thread_local) que no cruzan archivos")}


def main():
    pedidas = sys.argv[1:] or list(REVISIONES)
    fallas = []
    for nombre in pedidas:
        funcion, titulo = REVISIONES[nombre]
        print(f"== {titulo}")
        bien = funcion()
        print("   bien" if bien else "   FALLA")
        if not bien:
            fallas.append(titulo)
    print("\nResultado: " + ("BIEN" if not fallas else "FALLA en " + ", ".join(fallas)))
    sys.exit(1 if fallas else 0)


if __name__ == "__main__":
    main()
