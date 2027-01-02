# SPDX-License-Identifier: GPL-3.0+
# Forja SX2 1.16 (665): the packages Forja makes for its shortcuts, beside the ones PkgTool makes from the same files: every byte the same,
# and PkgTool's own validation. On Windows (PkgTool), with prueba.cpp built in WSL or anywhere:
#   python -X utf8 comparar.py OPENORBIS PLANTILLA EBOOT CARPETA_DE_TRABAJO COMANDO_PRUEBA...
# PLANTILLA and EBOOT: what plantilla.ps1 made and the launcher's eboot.bin inside it. The command gets paths by way of
# FORJA_RUTA ("C:/=/mnt/c/" for WSL).
import os
import shutil
import struct
import subprocess
import sys
import time
from pathlib import Path

from PIL import Image

root, template, eboot, work = (Path(a).resolve() for a in sys.argv[1:5])
command = sys.argv[5:]
tool, gp4 = (str(root / "bin/windows" / n) for n in ("PkgTool.Core.exe", "create-gp4.exe"))
env = dict(os.environ, DOTNET_ROLL_FORWARD="Major")
here = Path(__file__).resolve().parent
swap = os.environ.get("FORJA_RUTA", "=").split("=")


def run(*args, cwd=None):
    done = subprocess.run([str(a) for a in args], cwd=cwd, env=env, capture_output=True, text=True, encoding="utf-8", errors="replace")
    return done.returncode, done.stdout + done.stderr


def prueba(*args):
    fixed = [(swap[1] + a.as_posix()[len(swap[0]):] if swap[0] and a.as_posix().startswith(swap[0]) else str(a)) if isinstance(a, Path) else a for a in args]
    return run(*command, *fixed)


def cover(name, size, how):
    path = work / name
    im = Image.new("RGB", size)
    px = im.load()
    for y in range(size[1]):
        for x in range(size[0]):
            px[x, y] = how(x, y)
    im.save(path)
    return path


def reference(folder, title_id, content_id, title, version, page, icon, stamp):
    shutil.rmtree(folder, ignore_errors=True)
    for sub in ("sce_sys/about", "sce_module"):
        (folder / sub).mkdir(parents=True)
    files = ["sce_sys/about/right.sprx", "sce_module/libc.prx", "sce_module/libSceFios2.prx"]
    for f in files:
        shutil.copyfile(root / "samples/graphics" / f, folder / f)
    shutil.copyfile(eboot, folder / "eboot.bin")
    shutil.copyfile(icon, folder / "sce_sys/icon0.png")
    text = b"#FORJA-ACCESO-1\n" + page
    (folder / "acceso.txt").write_bytes(text + b" " * (4096 - len(text)))
    run(tool, "sfo_new", "sce_sys/param.sfo", cwd=folder)
    for key, kind, most, value in (("APP_TYPE", "Integer", 4, 1), ("APP_VER", "Utf8", 8, version), ("ATTRIBUTE", "Integer", 4, 0),
                                   ("CATEGORY", "Utf8", 4, "gd"), ("CONTENT_ID", "Utf8", 48, content_id), ("DOWNLOAD_DATA_SIZE", "Integer", 4, 0),
                                   ("SYSTEM_VER", "Integer", 4, 0), ("TITLE", "Utf8", 128, title), ("TITLE_ID", "Utf8", 12, title_id),
                                   ("VERSION", "Utf8", 8, version)):
        code, out = run(tool, "sfo_setentry", "sce_sys/param.sfo", key, "--type", kind, "--maxsize", most, "--value", value, cwd=folder)
        assert code == 0, out
    run(gp4, "-out", "a.gp4", "--content-id=" + content_id, "--files",
        " ".join(["eboot.bin", "sce_sys/param.sfo"] + files + ["sce_sys/icon0.png", "acceso.txt"]), cwd=folder)
    project = (folder / "a.gp4").read_text(encoding="utf-8")
    start = project.index("<volume_ts>") + 11
    project = project[:start] + stamp + project[project.index("</volume_ts>"):]
    (folder / "a.gp4").write_text(project, encoding="utf-8")
    code, out = run(tool, "pkg_build", "a.gp4", ".", cwd=folder)
    assert code == 0, out
    return folder / (content_id + ".pkg")


work.mkdir(parents=True, exist_ok=True)
base = template.read_bytes()
stamp = time.strftime("%Y-%m-%d %H:%M:%S", time.localtime(struct.unpack("<Q", base[0x80068:0x80070])[0]))
covers = [
    cover("vertical.png", (512, 736), lambda x, y: (x // 2, y // 3, (x * y) % 256)),
    cover("chica.png", (90, 128), lambda x, y: (200, x, y)),
    cover("acostada.png", (900, 300), lambda x, y: ((x ^ y) & 255, 80, x % 256)),
    cover("punto.png", (16, 16), lambda x, y: (255, 0, 0)),
    cover("grande.png", (1500, 2100), lambda x, y: ((x * 7 + y * 3) % 256, (x + y) % 256, (y * 5) % 256)),
]
titles = ["Bully", "Ñandú: Canción de Otoño", "ファイナルファンタジーX インターナショナル", "كرة القدم 2010", "战神 II", "Ведьмак & <Герои> \"3\"",
          "Un nombre larguísimo de esos que traen las imágenes, con región (Europe) (En,Fr,De,Es,It) y más cosas hasta pasar del tope", "%s %n {0} 100 %d"]
failures = 0
for i, title in enumerate(titles):
    folder = work / f"caso{i}"
    number = (i * 12345 + 7) % 100000
    title_id, content_id = f"FRJC{number:05d}", f"IV0000-FRJC{number:05d}_00-FORJAACCESO{number:05d}"
    version = ["01.00", "01.01", "02.00", "99.99"][i % 4]
    while len(title.encode()) > 127:
        title = title[:-1]
    icon = work / f"icono{i}.png"
    code, said = prueba("ruido", icon) if i == 7 else prueba("icono", covers[i % len(covers)], icon)
    image = Image.open(icon)
    image.load()  # the whole file, its checks too
    page = f"juego=/data/ForjaSX2/roms/{title}.iso\nserie=SLUS-2{i}269\ntitulo={title}\n".encode()
    if i == 6:
        page = page.ljust(4096 - 16, b"x")
    (work / f"pagina{i}.txt").write_bytes(page)
    mine = work / f"mio{i}.pkg"
    code2, said2 = prueba("crear", template, icon, title_id, content_id, title, version, work / f"pagina{i}.txt", mine)
    theirs = reference(folder, title_id, content_id, title, version, page, icon, stamp)
    a, b = mine.read_bytes() if code2 == 0 else b"", theirs.read_bytes()
    _, valid = run(tool, "pkg_validate", mine)
    marks = [line for line in valid.splitlines() if line.startswith("[")]
    bad = [line for line in marks if not line.startswith("[OK]")]
    good = code == 0 and code2 == 0 and a == b and marks and not bad and image.size == (512, 512) and image.mode == "RGB"
    failures += not good
    print(f"{'bien' if good else 'MAL '} {title_id} {version} {title[:40]!r}: {said.strip()}; {said2.strip()}; "
          f"{'identico a PkgTool' if a == b else 'DISTINTO'}, {len(marks) - len(bad)} de {len(marks)} comprobaciones OK")
    for line in bad[:4]:
        print("    ", line)
    shutil.rmtree(folder)
print("RESULTADO:", "BIEN" if failures == 0 else f"{failures} MAL")
sys.exit(1 if failures else 0)
