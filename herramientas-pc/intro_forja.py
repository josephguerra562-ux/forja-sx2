# -*- coding: utf-8 -*-
"""La animación de inicio de Forja SX2, hecha con la imagen de Joseph (arte/escena_forja.jpg).
La cámara avanza entre torres de bloques con luces azules, las seis piezas del logo llegan y encajan, una onda de luz convierte
la escena en la imagen de Joseph, el 2 se enciende de azul a naranja y al final se escriben las letras. Todo es propio: el 3D lo
dibuja intro_forja.html con la gráfica y el sonido se hace aquí con cuentas.

Uso: python intro_forja.py <carpeta ps4/vm/assets del repo> [--muestras 192] [--trabajo carpeta] [--sin-3d] [--video salida.mp4]
  --muestras  pasadas por cuadro: 24 para una prueba, 192 para la final (unos 5 minutos con una RTX 4050)
  --trabajo   dónde guardar los cuadros 3D (unos 900 MB); con --sin-3d se usan los que ya están allí
  --video     además, un mp4 con sonido para verla en la PC (hace falta PyAV)
Necesita Python con Pillow y numpy, y Microsoft Edge. Deja lo que lee ps4/vm/GameMenu.cpp: frame_001.jpg... a 1280x720 y 30 por
segundo, audio_s16le_48k_stereo.pcm y manifest.txt."""
import argparse
import http.server
import json
import pathlib
import shutil
import subprocess
import sys
import tempfile
import threading
import time

import numpy as np

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import logo_forja as L  # noqa: E402

AQUI = pathlib.Path(__file__).resolve().parent
NAVEGADOR = "C:/Program Files (x86)/Microsoft/Edge/Application/msedge.exe"
ANCHO, ALTO, FPS = 1280, 720, 30
CIERRE = 3.55                                        # cuándo encaja la última pieza (el 2) y todo se enciende
LLEGAN = [2.55, 2.80, 2.98, CIERRE, 3.16, 3.34]      # F, L, J, 2, barra, cuadro


# ---------- 1. El dibujo 3D ----------
def ruido3d(n=96, semilla=5):
    """Humo: ruido que se repite sin costuras, más fuerte en lo grande que en lo chico."""
    g = np.random.default_rng(semilla).normal(size=(n, n, n)).astype(np.float32)
    f = np.fft.fftfreq(n) * n
    k = np.sqrt(f[:, None, None] ** 2 + f[None, :, None] ** 2 + f[None, None, :] ** 2)
    k[0, 0, 0] = 1
    r = np.fft.ifftn(np.fft.fftn(g) * (k + .6) ** -1.9 * (k < 30)).real
    r = (r - r.mean()) / r.std()
    return (np.clip(r * .17 + .5, 0, 1) * 255).astype(np.uint8)


def trama(n=1024, semilla=9):
    """El labrado de los bloques: parches rayados a lo ancho o a lo alto. R = labrado, G = manchas suaves."""
    al = np.random.default_rng(semilla)
    a = np.full((n, n), .5, np.float32)
    for lado, cuantos in ((150, 260), (80, 900), (38, 2600)):
        for _ in range(cuantos):
            w, h = al.integers(lado // 3, lado, 2)
            y, x = al.integers(0, n, 2)
            rayas = np.repeat(al.random(max(w, h) // 3 + 2), 3)
            franja = rayas[:h, None] if al.random() < .5 else rayas[None, :w]
            parche = np.broadcast_to(al.random() * .5 + .12 + .45 * franja, (h, w))
            iy, ix = np.ix_((np.arange(h) + y) % n, (np.arange(w) + x) % n)
            a[iy, ix] = a[iy, ix] * .45 + parche * .55
    f = np.fft.fftfreq(n) * n
    k = np.hypot(f[:, None], f[None, :])
    k[0, 0] = 1
    m = np.fft.ifft2(np.fft.fft2(al.normal(size=(n, n))) * k ** -1.25).real
    m = np.clip((m - m.mean()) / m.std() * .18 + .5, 0, 1)
    a = np.clip((a - a.mean()) / a.std() * .20 + .5 + (m - .5) * .5, 0, 1)
    return (np.dstack([a, m, a, np.ones_like(a)]) * 255).astype(np.uint8)


def distancias(n=256):
    """Para cada pieza, la distancia de cada punto del plano (-0,1 a 1,1) a su borde; negativa adentro."""
    c = (np.arange(n) + .5) / n * 1.2 - .1
    x, y = np.meshgrid(c, c)
    capas = []
    for pieza in L.PIEZAS:
        p = L.contorno(pieza, 6)
        d, s = np.full(x.shape, 1e9), np.ones(x.shape)
        for a, b in zip(p, np.roll(p, -1, 0)):
            e = b - a
            largo = e @ e
            if largo < 1e-12:
                continue
            wx, wy = x - a[0], y - a[1]
            t = np.clip((wx * e[0] + wy * e[1]) / largo, 0, 1)
            d = np.minimum(d, (wx - e[0] * t) ** 2 + (wy - e[1] * t) ** 2)
            c1, c2, c3 = y >= a[1], y < b[1], e[0] * wy > e[1] * wx
            s = np.where((c1 & c2 & c3) | (~c1 & ~c2 & ~c3), -s, s)
        capas.append(s * np.sqrt(d))
    capas += [np.ones_like(x)] * (8 - len(capas))
    return np.concatenate([np.stack(capas[:4], -1), np.stack(capas[4:], -1)]).astype(np.float32)


def dibujar(cuadros, carpeta, ancho=ANCHO, alto=ALTO, muestras=192):
    """Abre intro_forja.html en Edge sin ventana; la gráfica dibuja los cuadros y aquí se guardan con toda su luz."""
    carpeta = pathlib.Path(carpeta)
    carpeta.mkdir(parents=True, exist_ok=True)
    focal, ex, ey, ez, origen = L.camara(L.ESCENA)
    piezas = [L.contorno(p) for p in L.PIEZAS]
    trabajo = dict(ancho=ancho, alto=alto, muestras=muestras, cuadros=list(cuadros), fps=FPS, cierre=CIERRE, llegan=LLEGAN,
                   cajas=[[*map(float, p.min(0)), *map(float, p.max(0))] for p in piezas],
                   logo=dict(ex=ex.tolist(), ey=ey.tolist(), ez=ez.tolist(), origen=origen.tolist(), alto=L.ESCENA["alto"]))
    archivos = {"/": (AQUI / "intro_forja.html").read_bytes(), "/trabajo.json": json.dumps(trabajo).encode(), "/sdf.bin": distancias().tobytes(),
                "/trama.bin": trama().tobytes(), "/ruido.bin": ruido3d().tobytes()}
    listo, fallo, inicio = threading.Event(), [], time.time()

    class Servidor(http.server.BaseHTTPRequestHandler):
        def log_message(self, *a):
            pass

        def responder(self, datos=b"", codigo=200):
            self.send_response(codigo)
            self.send_header("Content-Length", str(len(datos)))
            self.send_header("Content-Type", "text/html" if self.path == "/" else "application/octet-stream")
            self.end_headers()
            self.wfile.write(datos)

        def do_GET(self):
            self.responder(archivos.get(self.path, b""), 200 if self.path in archivos else 404)

        def do_POST(self):
            datos = self.rfile.read(int(self.headers["Content-Length"]))
            if self.path.startswith("/cuadro/"):
                n = int(self.path.rsplit("/", 1)[1])
                np.save(carpeta / f"{n:03d}.npy", np.frombuffer(datos, np.float16).reshape(alto, ancho, 4)[::-1])
                if n % 20 == 0:
                    print(f"  3D: cuadro {n} ({time.time() - inicio:.0f} s)", flush=True)
            else:
                texto = datos.decode()
                if texto.startswith("ERROR"):
                    fallo.append(texto)
                if texto == "fin" or fallo:
                    listo.set()
                else:
                    print(" ", texto, flush=True)
            self.responder()

    servidor = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Servidor)
    threading.Thread(target=servidor.serve_forever, daemon=True).start()
    perfil = tempfile.mkdtemp(prefix="intro_forja_")
    edge = subprocess.Popen([NAVEGADOR, "--headless=new", f"--user-data-dir={perfil}", "--no-first-run", "--force_high_performance_gpu", "--use-angle=d3d11",
                             "--disable-extensions", "--disable-background-timer-throttling", "--remote-debugging-port=0",
                             f"http://127.0.0.1:{servidor.server_port}/"], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    try:
        while not listo.wait(1):
            if edge.poll() is not None:
                fallo.append("Edge se cerró")
                break
    finally:
        subprocess.run(["taskkill", "/PID", str(edge.pid), "/T", "/F"], capture_output=True)
        servidor.shutdown()
        time.sleep(1)
        shutil.rmtree(perfil, ignore_errors=True)
    if fallo:
        raise SystemExit("\n".join(fallo)[:3000])
    print(f"  3D: {len(trabajo['cuadros'])} cuadros en {time.time() - inicio:.0f} s", flush=True)


# ---------- 2. La imagen de Joseph: el logo se enciende, saltan chispas y aparecen las letras ----------
TOTAL = 180                                          # 6 s
PASO_A_IMAGEN = (CIERRE + .03, CIERRE + .60)         # la onda de luz recorre la pantalla y detrás de ella queda la imagen
ULTIMO_3D = int(PASO_A_IMAGEN[1] * FPS) + 1
FUEGO = CIERRE + .22                                 # el 2 empieza a ponerse naranja
LETRAS = (CIERRE + .72, CIERRE + 1.25)
APAGA = 12                                           # cuadros del final que se van a negro


def suave(a, b, x):
    x = np.clip((x - a) / (b - a), 0, 1)
    return x * x * (3 - 2 * x)


def tamano(a, ancho, alto, filtro=L.Image.BILINEAR):
    return np.stack([np.asarray(L.Image.fromarray(a[..., k]).resize((ancho, alto), filtro)) for k in range(a.shape[2])], -1)


def acercar(a, z, cx=.5, cy=.5):
    """Acerca la imagen z veces alrededor de un punto."""
    alto, ancho = a.shape[:2]
    m = (1 / z, 0, cx * ancho * (1 - 1 / z), 0, 1 / z, cy * alto * (1 - 1 / z))
    return np.stack([np.asarray(L.Image.fromarray(a[..., k]).transform((ancho, alto), L.Image.AFFINE, m, L.Image.BICUBIC)) for k in range(a.shape[2])], -1)


def resplandor(a):
    """La luz fuerte se derrama a su alrededor, de cerca y de lejos."""
    fuerte = np.maximum(a - .55, 0)
    suma, g = np.zeros_like(a), fuerte
    for nivel, peso in enumerate((.30, .26, .22, .18, .14)):
        alto, ancho = g.shape[:2]
        g = g[:alto // 2 * 2, :ancho // 2 * 2].reshape(alto // 2, 2, ancho // 2, 2, 3).mean((1, 3))
        g = L.desenfoque(g, 2.2)
        suma += tamano(g, a.shape[1], a.shape[0], L.Image.BICUBIC) * peso
    return np.maximum(suma, 0)


def revelar(a):
    """De luz real a pantalla: lo muy claro se aplana y lo oscuro queda negro."""
    a = np.maximum(a * 1.55 - .004, 0)
    return a * (2.51 * a + .03) / (a * (2.43 * a + .59) + .14)


class Final:
    """Las capas de la imagen, ya en el tamaño de la pantalla y en luz lineal."""

    def __init__(self):
        sin, con = L.escena_sin_logo()
        h, w = con.shape[:2]
        lineal = lambda a: tamano(a.astype(np.float32), ANCHO, ALTO, L.Image.LANCZOS).clip(0, 1) ** 2.2
        self.sin, self.con = lineal(sin), lineal(con)
        self.piezas = tamano(L.recorte(L.ESCENA, w, h)[..., None], ANCHO, ALTO).clip(0, 1)
        y, x = np.mgrid[0:ALTO, 0:ANCHO].astype(np.float32)
        self.x, self.y = x * w / ANCHO, y * h / ALTO
        self.zona = np.clip(L.desenfoque(self.piezas[..., 0], 14) * 5, 0, 1)[..., None]
        self.zona *= (1 - suave(584, 596, self.y))[..., None]
        self.zona_letras = (suave(590, 604, self.y) * (1 - suave(660, 674, self.y)) * suave(412, 428, self.x) * (1 - suave(914, 930, self.x)))[..., None]
        luz = self.con @ np.array([.30, .45, .25], np.float32)
        self.frio = luz[..., None] ** .80 * np.array([.20, .42, .95], np.float32) * .80
        calor = np.clip((self.con[..., 0] - self.con[..., 2]) * 4, 0, 1)
        self.calor = L.desenfoque(calor * self.piezas[..., 0], 2)[..., None]
        # el lugar de cada punto en el plano del logo, para que la luz avance por él
        focal, ex, ey, ez, o = L.camara(L.ESCENA)
        g = np.linalg.inv(np.stack([ex, ey, o], 1))
        r = np.stack([(self.x - 672) / focal, (self.y - 378) / focal, np.ones_like(x)], -1) @ g.T
        self.px, self.py = r[..., 0] / r[..., 2], r[..., 1] / r[..., 2]
        self.humo = ruido3d(96, 11).astype(np.float32) / 255
        self.niebla = L.desenfoque(self.sin, 34) * np.array([.5, .9, 1.5], np.float32)
        al = np.random.default_rng(4)
        n = 210
        self.ch = dict(t0=FUEGO + al.random(n) ** 1.6 * .55, x=al.uniform(.30, .62, n), y=al.uniform(.62, 1.02, n), vx=al.normal(0, 330, n), vy=-al.gamma(2.2, 135, n) + 60,
                       vida=al.uniform(.5, 1.7, n), luz=al.uniform(.5, 2.2, n), fase=al.random(n) * 6.28)

    def velo(self, t):
        z = (t * 2.2) % 96
        k = int(z)
        a = self.humo[k] * (1 - z + k) + self.humo[(k + 1) % 96] * (z - k)
        fila = lambda esc, dx, dy: a[((self.y * esc + dy) % 96).astype(int), ((self.x * esc + dx) % 96).astype(int)]
        chico = np.asarray(L.Image.fromarray(np.tile(a, (2, 3))).resize((ANCHO + 300, ALTO + 200), L.Image.BICUBIC))
        d = int(t * 26)
        return np.clip(chico[100 - d // 3:100 - d // 3 + ALTO, d:d + ANCHO] * 2.6 - .95, 0, 1.6)[..., None]

    def chispas(self, t):
        a = np.zeros((ALTO, ANCHO, 3), np.float32)
        c, focal = self.ch, L.camara(L.ESCENA)
        p0 = c["x"][:, None] * focal[1] + c["y"][:, None] * focal[2] + focal[4]
        sx, sy = (p0[:, 0] / p0[:, 2] * focal[0] + 672) * ANCHO / 1344, (p0[:, 1] / p0[:, 2] * focal[0] + 378) * ALTO / 756
        for s in np.linspace(0, .6 / FPS, 14):
            e = t + s - c["t0"]
            viva = (e > 0) & (e < c["vida"])
            f = (1 - np.exp(-2.6 * e)) / 2.6
            x, y = sx + c["vx"] * f + 7 * np.sin(e * 5 + c["fase"]), sy + c["vy"] * f + 85 * e * e
            q = np.clip(1 - e / c["vida"], 0, 1)
            b = c["luz"] * q ** 1.3 * (.8 + .2 * np.sin(e * 40 + c["fase"]))
            for dx, dy, w in ((0, 0, 1), (1, 0, .5), (0, 1, .5), (-1, 0, .3), (0, -1, .3)):
                ix, iy = np.rint(x).astype(int) + dx, np.rint(y).astype(int) + dy
                ok = viva & (ix >= 0) & (ix < ANCHO) & (iy >= 0) & (iy < ALTO)
                np.add.at(a, (iy[ok], ix[ok]), (b * w)[ok, None] * np.stack([np.ones(ok.sum()), .22 + .33 * q[ok], .02 + .10 * q[ok] ** 3], -1) * .20)
        return a

    def luz_que_corre(self, t):
        """Los dos arcos de luz de la imagen: un punto sale del logo y los recorre."""
        a = np.zeros((ALTO, ANCHO), np.float32)
        for puntos, t0 in (([(745, 168), (880, 190), (1008, 229), (1130, 278), (1245, 352)], CIERRE + .30), ([(352, 333), (270, 350), (187, 375), (108, 425), (92, 455), (102, 476)], CIERRE + .45)):
            u = (t - t0) / .95
            if 0 < u < 1:
                u = 1 - (1 - u) ** 1.6
                p = np.array(puntos, float)
                q = np.array([np.interp(u, np.linspace(0, 1, len(p)), p[:, k]) for k in (0, 1)])
                d2 = (self.x - q[0]) ** 2 + (self.y - q[1]) ** 2
                a += (14 / (d2 + 10) + 60 / (d2 + 900)) * np.sin(np.pi * u) ** .5 * 1.6
        return a[..., None] * np.array([.25, .60, 1.4], np.float32)

    def cuadro(self, n, carpeta):
        t = n / FPS
        z = 1 + .040 * suave(CIERRE - .05, TOTAL / FPS + 1.2, t) + .012 * np.exp(-max(t - CIERRE, 0) * 9) * (t >= CIERRE)
        e = t - CIERRE
        lejos, onda = np.hypot(self.px - .5, self.py - .5), .10 + max(e, 0) * 1.5 + max(e, 0) ** 2 * 6.5
        mezcla = 0 if t < PASO_A_IMAGEN[0] else 1 if t >= PASO_A_IMAGEN[1] else suave(-.05, .13, onda - lejos)[..., None]
        if n <= ULTIMO_3D:
            v = np.load(pathlib.Path(carpeta) / f"{n:03d}.npy").astype(np.float32)
            tres_d, hay = revelar(v[..., :3]), v[..., 3:]
        if np.max(mezcla) <= 0:
            a = tres_d
        else:
            # fondo de la imagen, con el humo que se mueve
            fondo = acercar(self.sin, 1 + (z - 1) * .55) + self.niebla * self.velo(t) * .55 + self.luz_que_corre(t)
            # el logo: primero frío; el calor nace abajo del 2 y avanza por las piezas
            d = np.hypot((self.px - .40) * .9, self.py - 1.0)
            avance = (t - FUEGO) / .62 * 1.5
            w = suave(-.10, .10, avance - d)[..., None]
            borde = np.exp(-((avance - d) / .075) ** 2)[..., None] * (t > FUEGO)
            ardor = 1 + 1.5 * np.exp(-max(t - FUEGO - .25, 0) * 3.2) * (t > FUEGO) + .05 * np.sin(t * 9)
            ardiente = self.con * (1 + (ardor - 1) * self.calor)
            frio = self.frio * (1 + 1.6 * np.exp(-(t - CIERRE) * 5))
            apagado = fondo * (1 - self.piezas) + frio * self.piezas
            logo = apagado * (1 - w) + (ardiente * self.zona + fondo * (1 - self.zona)) * w
            logo += borde * self.piezas * (self.calor * np.array([2.4, .85, .18], np.float32) + (1 - self.calor) * np.array([.12, .38, .95], np.float32) * .6)
            a = fondo * (1 - self.zona) + logo * self.zona
            # las letras, con una luz que las va escribiendo
            frente = 424 + (LETRAS[1] - LETRAS[0]) ** -1 * (t - LETRAS[0]) * 520
            escrito = suave(0, 46, frente - self.x)[..., None]
            a += (self.con - fondo) * self.zona_letras * escrito
            filo = np.exp(-((self.x - frente + 14) / 16) ** 2)[..., None] * (LETRAS[0] < t) * (frente < 960)
            a += filo * self.zona_letras * np.maximum(self.con - self.sin, 0) * 3.0
            a = acercar(a, 1 + (z - 1) * .45)
            if np.min(mezcla) < 1:
                a = acercar(tres_d, z) * (1 - mezcla) + a * mezcla
        a = np.maximum(a, 0)
        if t >= CIERRE - .02:
            r2 = ((self.x - 672) / 1.25) ** 2 + (self.y - 335) ** 2
            f = np.exp(-max(e, 0) * 8.5)
            a = a + (f * (1.35 * np.exp(-r2 / 26000) + .16 * np.exp(-r2 / 190000)))[..., None] * np.array([.42, .70, 1.25], np.float32)
            filo = np.exp(-((lejos - onda) / (.018 + e * .10)) ** 2) + .22 * np.exp(-np.maximum(onda - lejos, 0) / .20) * (lejos < onda) * suave(-.02, .02, onda - lejos)
            a = a + (filo * np.exp(-max(e, 0) * 3.4) * .75 * (e > 0))[..., None] * np.array([.16, .42, 1.0], np.float32)
            if t > FUEGO:
                a = a + acercar(self.chispas(t), z)
        a = a + resplandor(a) * .75
        a = a / (1 + np.maximum(a - .75, 0) * .55)
        a = a * (1 - .28 * np.clip(((self.x / 672 - 1) ** 2 + (self.y / 378 - 1) ** 2) - .55, 0, 1))[..., None]
        a = a * float(suave(-1, 11, n)) * float(1 - suave(TOTAL - APAGA - 1, TOTAL - 1, n))
        return (np.clip(a, 0, 1) ** (1 / 2.2) * 255 + .5).astype(np.uint8)


def _parte(orden):
    cuadros, carpeta, destino, calidad = orden
    final = Final()
    for n in cuadros:
        L.Image.fromarray(final.cuadro(n, carpeta)).save(pathlib.Path(destino) / f"frame_{n + 1:03d}.jpg", quality=calidad, subsampling=2, optimize=True)


def componer(carpeta, destino, calidad=82, procesos=3):
    """Los 180 cuadros terminados, en JPG sencillo (no progresivo: la PS4 los lee más rápido)."""
    import multiprocessing
    destino = pathlib.Path(destino)
    destino.mkdir(parents=True, exist_ok=True)
    for f in destino.glob("frame_*.jpg"):
        f.unlink()
    inicio = time.time()
    with multiprocessing.Pool(procesos) as p:
        p.map(_parte, [(range(k, TOTAL, procesos), str(carpeta), str(destino), calidad) for k in range(procesos)])
    print(f"  {TOTAL} cuadros terminados en {time.time() - inicio:.0f} s, {sum(f.stat().st_size for f in destino.glob('frame_*.jpg')) / 1e6:.1f} MB", flush=True)


# ---------- 3. El sonido, hecho entero con cuentas (nada grabado ni ajeno) ----------
TASA = 48000


def sonido():
    """Viento y un zumbido grave mientras la cámara avanza, un golpe de yunque por pieza, y al encenderse un golpe hondo y un acorde."""
    n = int(TOTAL / FPS * TASA)
    t = np.arange(n) / TASA
    al = np.random.default_rng(7)
    seco, sala = np.zeros((n, 2)), np.zeros((n, 2))
    frec = np.fft.rfftfreq(n, 1 / TASA)

    def banda(centro, ancho):
        """Ruido alrededor de un tono; ancho en octavas."""
        r = np.fft.irfft(np.fft.rfft(al.normal(size=n)) * np.exp(-(np.log2(np.maximum(frec, 1) / centro) / ancho) ** 2), n)
        return r / r.std()

    def poner(donde, onda, inicio, lado=0., fuerza=1.):
        i = int(inicio * TASA)
        m = min(len(onda), n - i)
        donde[i:i + m] += onda[:m, None] * fuerza * np.array([np.cos((lado + 1) * np.pi / 4), np.sin((lado + 1) * np.pi / 4)]) * 1.414

    def nota(f, dura, ataque, cae):
        x = np.arange(int(dura * TASA)) / TASA
        return x, (1 - np.exp(-x / ataque)) * np.exp(-x / cae)

    # el avance: zumbido en re, que se abre, y viento a los dos lados
    sube = suave(0, 1.2, t) * (1 - suave(CIERRE - .10, CIERRE + .05, t))
    for lado, d in ((-.5, .997), (.5, 1.003)):
        z = sum(np.sin(2 * np.pi * 36.71 * k * d * t + k * k) / k ** 1.25 * (1 if k < 3 else suave(.2, CIERRE, t) ** (k * .22)) for k in range(1, 15))
        poner(seco, z * sube * (.075 + .055 * suave(1.5, CIERRE, t)), 0, lado)
    for c, a, fuerza, giro in ((180, .8, .040, .9), (520, .7, .026, 1.3), (1500, .6, .011, 1.9), (3800, .5, .005, 2.7)):
        va = .55 + .45 * np.sin(2 * np.pi * .47 * giro * t + c)
        r = banda(c, a) * sube * (.35 + .65 * va) * (1 - .45 * suave(1.6, 2.6, t)) * fuerza
        seco[:, 0] += r * (.8 + .5 * np.sin(giro * 2.1 * t))
        seco[:, 1] += r * (.8 - .5 * np.sin(giro * 2.1 * t))
    # bloques y luces que pasan cerca
    for inicio, lado, c in ((.30, .8, 700), (.72, -.9, 480), (1.08, .7, 900), (1.42, -.6, 560), (1.80, .9, 760), (2.15, -.8, 620)):
        x = np.arange(int(.9 * TASA)) / TASA
        env = np.exp(-((x - .38) / .13) ** 2)
        poner(seco, banda(c, .55)[:len(x)] * env, inicio - .3, lado, .050)
        poner(sala, banda(c * 1.6, .4)[:len(x)] * env, inicio - .3, -lado, .020)
    # destellos de las luces azules
    for k in range(15):
        f = 146.83 * [2, 3, 4, 4.5, 6, 8, 9][al.integers(0, 7)] * 1.5
        x, e = nota(f, 1.2, .004, .28)
        poner(sala, np.sin(2 * np.pi * f * x + 1.1 * np.exp(-x * 6) * np.sin(2 * np.pi * f * 3.01 * x)) * e, .25 + k * .155 + al.random() * .07, al.uniform(-.9, .9), .020)

    def yunque(f, dura, fuerza):
        """Un golpe de metal: tonos que no son múltiplos entre sí, cada uno con su caída, y el chasquido del martillo."""
        x = np.arange(int(dura * TASA)) / TASA
        o = sum(p * np.sin(2 * np.pi * f * r * x + r) * np.exp(-x / (dura * c)) for r, p, c in
                ((1, 1, .34), (1.503, .55, .26), (2.31, .50, .20), (3.17, .34, .15), (4.63, .22, .10), (6.31, .13, .07), (8.9, .07, .04)))
        golpe = np.exp(-x / .006) * al.normal(size=len(x)) * .35 + np.sin(2 * np.pi * (70 + 60 * np.exp(-x * 40)) * x) * np.exp(-x / .07) * .9
        return (o * .55 + golpe) * fuerza * (1 - np.exp(-x / .0006))

    for k, (i, f) in enumerate(((0, 293.66), (1, 329.63), (2, 369.99), (4, 440.0), (5, 493.88))):
        lado = (-.6, -.15, .35, -.4, .7)[k]
        g = yunque(f, .8, .105 + .008 * k)
        poner(seco, g, LLEGAN[i], lado)
        poner(sala, g, LLEGAN[i], -lado * .4, .55)
    # antes del cierre el aire se recoge
    x = np.arange(int(.62 * TASA)) / TASA
    poner(seco, banda(1100, .9)[:len(x)] * (x / .62) ** 3 * (1 - suave(.60, .62, x)), CIERRE - .62, 0, .055)
    # el cierre: golpe hondo y yunque grande
    x = np.arange(int(2.2 * TASA)) / TASA
    hondo = np.sin(2 * np.pi * (36.7 * x + 46 / 11 * (1 - np.exp(-x * 11)))) * np.exp(-x / .60) * (1 - np.exp(-x / .002))
    poner(seco, np.tanh(hondo * 1.5), CIERRE, 0, .38)
    g = yunque(146.83, 2.2, .20)
    poner(seco, g, CIERRE)
    poner(sala, g, CIERRE, 0, .7)
    poner(sala, banda(2400, 1.2)[:len(x)] * np.exp(-x / .22), CIERRE, 0, .045)
    # el acorde que se enciende, cálido: re mayor con novena
    for f, lado, inicio, fuerza in ((73.42, 0, .02, .085), (146.83, -.3, .05, .070), (220.0, .3, .09, .060), (293.66, -.5, .14, .048), (369.99, .5, .20, .045), (440.0, -.2, .28, .034), (659.26, .4, .40, .026)):
        for d in (.9975, 1.0025):
            x, e = nota(f, 2.45, .16, 1.9)
            o = sum(np.sin(2 * np.pi * f * d * k * x + k) / k ** 1.9 * np.exp(-x * (k - 1) * .55) for k in range(1, 7)) * e
            poner(seco, o, CIERRE + inicio, lado, fuerza * .5)
            poner(sala, o, CIERRE + inicio, -lado, fuerza * .5)
    # el fuego del 2: soplo y chispas
    x = np.arange(int(1.6 * TASA)) / TASA
    poner(seco, banda(320, .9)[:len(x)] * (1 - np.exp(-x / .08)) * np.exp(-x / .42), FUEGO, .1, .045)
    for _ in range(70):
        x = np.arange(int(.03 * TASA)) / TASA
        poner(seco, al.normal(size=len(x)) * np.exp(-x / al.uniform(.0008, .004)), FUEGO + al.gamma(1.6, .30), al.uniform(-.7, .9), al.uniform(.010, .045))
    # las letras: tres notas que suben con la luz que las escribe
    for k, f in enumerate((587.33, 739.99, 880.0, 1174.66)):
        x, e = nota(f, 1.3, .004, .45)
        o = np.sin(2 * np.pi * f * x + .8 * np.exp(-x * 7) * np.sin(2 * np.pi * f * 2 * x)) * e
        poner(seco, o, LETRAS[0] + .02 + k * .125, -.6 + k * .4, .030)
        poner(sala, o, LETRAS[0] + .02 + k * .125, .6 - k * .4, .045)
    # la sala
    m = int(2.0 * TASA)
    y = np.arange(m) / TASA
    for c in (0, 1):
        eco = al.normal(size=m) * np.exp(-y / .42) * (1 - np.exp(-y / .012))
        eco = np.fft.irfft(np.fft.rfft(eco) / (1 + (np.fft.rfftfreq(m, 1 / TASA) / 3600) ** 2), m)
        eco /= np.sqrt((eco ** 2).sum())
        seco[:, c] += np.fft.irfft(np.fft.rfft(sala[:, c], n + m) * np.fft.rfft(eco, n + m), n + m)[:n] * .9
    a = np.tanh(seco * 1.25)
    a *= .40 / np.abs(a).max()        # suave: la campanita de antes tenía el pico en 0,23
    a *= (suave(0, .08, t) * (1 - suave(TOTAL / FPS - .75, TOTAL / FPS - .02, t)))[:, None]
    return (a * 32767).astype("<i2")


def video(intro, salida):
    """Un mp4 para verla en la PC."""
    import av
    with av.open(str(salida), "w") as mp4:
        v = mp4.add_stream("libx264", rate=FPS, options={"crf": "16", "preset": "slow"})
        v.width, v.height, v.pix_fmt = ANCHO, ALTO, "yuv420p"
        s = mp4.add_stream("aac", rate=TASA, layout="stereo")
        s.bit_rate = 256000
        for n in range(TOTAL):
            for p in v.encode(av.VideoFrame.from_image(L.Image.open(intro / f"frame_{n + 1:03d}.jpg"))):
                mp4.mux(p)
        a = av.AudioFrame.from_ndarray(np.fromfile(intro / "audio_s16le_48k_stereo.pcm", "<i2").reshape(1, -1), format="s16", layout="stereo")
        a.sample_rate = TASA
        for p in [*v.encode(), *s.encode(a), *s.encode()]:
            mp4.mux(p)


if __name__ == "__main__":
    o = argparse.ArgumentParser()
    o.add_argument("assets", type=pathlib.Path)
    o.add_argument("--muestras", type=int, default=192)
    o.add_argument("--trabajo", type=pathlib.Path)
    o.add_argument("--sin-3d", action="store_true")
    o.add_argument("--video", type=pathlib.Path)
    o = o.parse_args()
    intro, trabajo = o.assets / "intro", o.trabajo or pathlib.Path(tempfile.mkdtemp(prefix="forja_3d_"))
    if not o.sin_3d:
        dibujar(range(ULTIMO_3D + 1), trabajo, muestras=o.muestras)
    componer(trabajo, intro)
    audio = sonido()
    (intro / "audio_s16le_48k_stereo.pcm").write_bytes(audio.tobytes())
    (intro / "manifest.txt").write_text(f"frames={TOTAL}\nfps={FPS}\nwidth={ANCHO}\nheight={ALTO}\naudio_rate={TASA}\naudio_channels=2\naudio_bytes={audio.nbytes}\n",
                                        encoding="ascii", newline="\n")
    if o.video:
        video(intro, o.video)
    if not o.trabajo:
        shutil.rmtree(trabajo, ignore_errors=True)
    print("intro lista:", TOTAL, "cuadros,", sum(f.stat().st_size for f in intro.iterdir()) // 1024, "KB en total")
