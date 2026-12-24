# -*- coding: utf-8 -*-
"""El logo de Forja SX2 (dibujo de Joseph, 2026-12-23) en todos los sitios donde sale, con los tamaños de los originales:
  ui-png/menu_logo.png           2172x724 con transparencia: la barra de la biblioteca y los avisos
  ui-png/loading_background.png  1920x1080: la pantalla de carga (la misma imagen que pic1)
  sce_sys/icon0.png              512x512: el ícono en la PS4
  sce_sys/pic1.png               1920x1080: el fondo en la PS4
Uso: python logo_forja.py <carpeta ps4/vm/assets del repo>      (solo hace falta Python con Pillow y numpy)

El recorte sale de la geometría: el logo es un cuadrado visto en perspectiva (PIEZAS, en el plano 0..1) con ALTO de grosor, y
las cuatro esquinas de abajo dicen dónde cae en cada imagen. Así los bordes quedan limpios aunque el fondo sea oscuro.
intro_forja.py usa las mismas piezas para la animación."""
import pathlib
import sys

import numpy as np
from PIL import Image, ImageDraw, ImageFilter

ARTE = pathlib.Path(__file__).resolve().parent / "arte"
RADIO = .032
PIEZAS = [  # F, L, J, 2, barra y cuadro; un tercer número es el radio propio de esa esquina
    [(-.008, -.008), (.443, -.008), (.443, .100), (.105, .100), (.105, .213), (.433, .213), (.433, .322), (.105, .322), (.105, .545), (-.008, .545)],
    [(.525, -.004), (.636, -.004), (.636, .217), (.776, .217), (.776, .330), (.525, .330, .075)],
    [(.884, -.004), (.997, -.004), (.997, .550), (.720, .550), (.720, .438), (.884, .438)],
    [(.195, .438), (.641, .438), (.641, .770), (.301, .770), (.301, .888), (.641, .888), (.641, 1.004), (.190, 1.004), (.190, .662), (.533, .662),
     (.533, .552), (.195, .552)],
    [(-.007, .605), (.106, .605), (.106, 1.004), (-.007, 1.004)],
    [(.720, .602), (1.003, .602), (1.003, 1.004), (.720, 1.004)],
]
# Dónde caen las esquinas (0,0) (1,0) (1,1) (0,1) del cuadrado, el centro de la cámara y el grosor.
LOGO = dict(archivo="logo_forja.jpg", esquinas=[(143.75, 413.0), (514.75, 166.0), (887.75, 415.0), (517.25, 745.5)], centro=(512, 512), alto=.090)
ESCENA = dict(archivo="escena_forja.jpg", esquinas=[(396.69, 305.66), (673.52, 123.4), (951.86, 306.89), (674.14, 553.68)], centro=(672, 378), alto=.0825)


def abrir(imagen):
    return np.asarray(Image.open(ARTE / imagen["archivo"]).convert("RGB")).astype(np.float32) / 255


def contorno(pieza, pasos=10):
    """La pieza con sus esquinas redondeadas, como una lista de puntos."""
    puntos, n = [], len(pieza)
    for i in range(n):
        a, b, c = [np.array(pieza[k % n][:2], float) for k in (i - 1, i, i + 1)]
        u, v = (a - b) / np.linalg.norm(a - b), (c - b) / np.linalg.norm(c - b)
        r = min(pieza[i][2] if len(pieza[i]) > 2 else RADIO, .49 * np.linalg.norm(a - b), .49 * np.linalg.norm(c - b))
        for t in np.linspace(0, np.pi / 2, pasos + 1):
            puntos.append(b + (u + v) * r - v * r * np.cos(t) - u * r * np.sin(t))
    return np.array(puntos)


def camara(imagen):
    """La cámara que ve el cuadrado así: distancia focal, los tres ejes del logo y dónde está su esquina (0,0)."""
    filas, lado = [], []
    for (x, y), (px, py) in zip([(0, 0), (1, 0), (1, 1), (0, 1)], imagen["esquinas"]):
        u, v = px - imagen["centro"][0], py - imagen["centro"][1]
        filas += [[x, y, 1, 0, 0, 0, -u * x, -u * y], [0, 0, 0, x, y, 1, -v * x, -v * y]]
        lado += [u, v]
    a, b, c = np.append(np.linalg.solve(np.array(filas, float), np.array(lado, float)), 1).reshape(3, 3).T
    focal = (-(a[0] * b[0] + a[1] * b[1]) / (a[2] * b[2])) ** .5
    a, b, c = [w / [focal, focal, 1] for w in (a, b, c)]
    k = 1 / np.linalg.norm(a)
    eje_x, eje_y = a * k, b * k                      # eje_y no se normaliza: el dibujo es casi cuadrado, no exacto
    return focal, eje_x, eje_y, np.cross(eje_x, eje_y / np.linalg.norm(eje_y)), c * k


def recorte(imagen, ancho, alto, ss=4, solo_tapa=False):
    """Cuánto cubre el logo cada punto de la imagen (0..1)."""
    focal, ex, ey, ez, origen = camara(imagen)
    m = Image.new("L", (ancho * ss, alto * ss))
    d = ImageDraw.Draw(m)
    for z in ([0] if solo_tapa else np.linspace(imagen["alto"], 0, 40)):
        for pieza in PIEZAS:
            p = contorno(pieza)
            q = p[:, :1] * ex + p[:, 1:] * ey + z * ez + origen
            d.polygon([(float(x / w * focal + imagen["centro"][0]) * ss, float(y / w * focal + imagen["centro"][1]) * ss) for x, y, w in q], fill=255)
    return np.asarray(m.resize((ancho, alto), Image.BOX)).astype(np.float32) / 255


def desenfoque(a, radio):
    """Desenfoque gaussiano (tres pasadas de promedio) para imágenes con decimales, de uno o más canales."""
    ancho = max(1, round(radio * 1.88 / 2))
    a = a.astype(np.float32)
    for eje in (0, 1):
        for _ in range(3):
            margen = [(0, 0)] * a.ndim
            margen[eje] = (ancho + 1, ancho)
            s = np.cumsum(np.pad(a, margen, mode="edge"), axis=eje, dtype=np.float64)
            n = s.shape[eje]
            a = ((np.take(s, range(2 * ancho + 1, n), eje) - np.take(s, range(0, n - 2 * ancho - 1), eje)) / (2 * ancho + 1)).astype(np.float32)
    return a


def logo_transparente():
    """El logo entero (1024x1024) con transparencia: las piezas opacas, y las letras y el resplandor según su luz."""
    c = abrir(LOGO)
    piezas = recorte(LOGO, 1024, 1024)
    luz = np.clip((c.max(-1) - .10) / .62, 0, 1)
    luz[:790] = np.clip((c[:790].max(-1) - .10) / .90, 0, 1) * .8     # alrededor de las piezas, solo un resplandor suave
    borde = np.minimum.reduce([np.arange(1024), np.arange(1024)[::-1]]) / 90
    luz *= np.clip(np.minimum(borde[:, None], borde[None, :]), 0, 1)
    alfa = piezas + (1 - piezas) * luz
    color = (piezas[..., None] * c + (1 - piezas[..., None]) * np.clip(c / np.maximum(c.max(-1, keepdims=True), 1e-3), 0, 1) *
             np.clip(c.max(-1, keepdims=True), .55, 1) * luz[..., None]) / np.maximum(alfa, 1e-3)[..., None]
    return Image.fromarray((np.clip(np.dstack([color, alfa]), 0, 1) * 255 + .5).astype(np.uint8), "RGBA")


def realzar(img, k):
    """Aclara las sombras: chico, el logo se ve en 60 puntos de alto y las piezas oscuras se perderían."""
    a = np.asarray(img).astype(np.float32) / 255
    a[..., :3] = a[..., :3] ** k
    return Image.fromarray((a * 255 + .5).astype(np.uint8), "RGBA")


def escalar(img, ancho=None, alto=None):
    k = ancho / img.width if ancho else alto / img.height
    return img.resize((round(img.width * k), round(img.height * k)), Image.LANCZOS)


CAJA_MARCA, CAJA_FORJA, CAJA_SX2, CAJA_TEXTO = (120, 145, 910, 795), (176, 798, 596, 910), (580, 798, 850, 910), (176, 798, 850, 910)


def logo_menu(ancho, alto):
    """La marca a la izquierda y FORJA / SX2 en dos líneas: en la barra mide 196x66 y en una sola línea no se leería."""
    entero = realzar(logo_transparente(), .72)
    img = Image.new("RGBA", (ancho, alto))
    marca = escalar(entero.crop(CAJA_MARCA), alto=alto * 1.0)
    img.alpha_composite(marca, (int(alto * .02), 0))
    x = int(alto * .02) + marca.width - int(alto * .02)
    k = (ancho - x) / (CAJA_FORJA[2] - CAJA_FORJA[0])
    k = min(k, alto * .5 / (CAJA_FORJA[3] - CAJA_FORJA[1]))
    for caja, y in ((CAJA_FORJA, .05), (CAJA_SX2, .47)):
        t = entero.crop(caja)
        img.alpha_composite(escalar(t, ancho=(caja[2] - caja[0]) * k), (x, int(alto * y)))
    return img


def rellenar(c, tapado, niveles=8):
    """Borra lo tapado de la imagen con lo que hay alrededor, de grueso a fino."""
    piramide = [(c * (1 - tapado)[..., None], 1 - tapado)]
    for _ in range(niveles):
        a, w = piramide[-1]
        t = (max(1, a.shape[1] // 2), max(1, a.shape[0] // 2))
        r = lambda m: np.asarray(Image.fromarray(m).resize(t, Image.BOX))
        piramide.append((np.stack([r(a[..., k]) for k in range(3)], -1), r(w)))
    a, w = piramide[-1]
    sale = a / np.maximum(w, 1e-4)[..., None]
    for a, w in piramide[-2::-1]:
        t = (a.shape[1], a.shape[0])
        g = np.stack([np.asarray(Image.fromarray(sale[..., k]).resize(t, Image.BICUBIC)) for k in range(3)], -1)
        m = np.clip(w, 0, 1)[..., None]
        sale = a / np.maximum(w, 1e-4)[..., None] * m + g * (1 - m)
    return np.clip(sale, 0, 1)


def escena_sin_logo():
    """La escena de Joseph (1344x756) sin el logo ni las letras, y la escena tal cual."""
    c = abrir(ESCENA)
    alto, ancho = c.shape[:2]
    # el logo: se borra el cuadrado entero, porque entre las piezas todo está teñido de naranja
    focal, ex, ey, ez, o = camara(ESCENA)
    m = Image.new("L", (ancho, alto))
    for z in (0, ESCENA["alto"]):
        q = [(ex * x + ey * y + ez * z + o) for x, y in ((-.03, -.03), (1.03, -.03), (1.04, 1.04), (-.03, 1.03))]
        ImageDraw.Draw(m).polygon([(float(p[0] / p[2] * focal + 672), float(p[1] / p[2] * focal + 378)) for p in q], fill=255)
    tapado = np.clip(desenfoque(np.asarray(m).astype(np.float32) / 255, 8) * 2.5, 0, 1)
    s = rellenar(c, tapado)
    s *= (1 - .62 * np.clip(desenfoque(tapado, 26), 0, 1))[..., None]
    calido = np.clip((s[..., :1] - s[..., 2:]) * 12, 0, 1)              # las brasas sueltas también: saltarán al encenderse
    s = s * (1 - calido) + np.minimum(s, s[..., 2:] * .6 + .008) * calido
    # las letras: detrás está el bloque de la izquierda (cara y costado) y, a su derecha, la oscuridad
    y0, y1 = 588, 674
    y = np.arange(y0, y1)
    k = ((y - y0) / (y1 - y0))[:, None, None]
    arriba, abajo = [desenfoque(s[a:a + 6].mean(0, keepdims=True), 3) for a in (y0 - 6, y1)]
    tapa = arriba * (1 - k) + abajo * k                                 # de lo que hay encima a lo que hay debajo
    veta = s[y0:y1, 372:416] - desenfoque(s[y0:y1, 372:416], 8)
    tapa[:, 461:505] = np.array([.42, .52, .78]) * (1 - k) ** 2 + np.array([.21, .26, .40]) * (1 - (1 - k) ** 2) + veta * 1.6
    tapa[16:, 420:461] = s[y0 + 16:y1, 358:399]
    tapa[:16, 420:461] = s[y0:y0 + 16, 420:461]
    peso = np.zeros((alto, ancho), np.float32)
    peso[y0 + 3:y1 - 3, 424:726] = 1
    peso[y0 + 10:y1 - 6, 726:916] = 1
    peso = np.clip(desenfoque(peso, 2), 0, 1)[y0:y1, :, None]
    s[y0:y1] = s[y0:y1] * (1 - peso) + tapa * peso
    return np.clip(s, 0, 1).astype(np.float32), c


def fondo(ancho, alto):
    """La escena, más oscura, con el logo arriba: por debajo pasan las consolas (y 475-695) y la barra de carga (y 674-770)."""
    base, _ = escena_sin_logo()
    img = Image.fromarray((base * 255).astype(np.uint8)).resize((ancho, alto), Image.LANCZOS).filter(ImageFilter.GaussianBlur(3))
    y, x = np.mgrid[0:alto, 0:ancho] / np.array([alto, ancho])[:, None, None]
    luz = .62 - .30 * np.exp(-(((x - .5) / .30) ** 2 + ((y - .45) / .42) ** 2))
    a = np.asarray(img).astype(np.float32) / 255 * luz[..., None]
    img = Image.fromarray((np.clip(a, 0, 1) * 255 + .5).astype(np.uint8)).convert("RGBA")
    entero = realzar(logo_transparente(), .88)
    marca, texto = escalar(entero.crop(CAJA_MARCA), alto=alto * .335), escalar(entero.crop(CAJA_TEXTO), ancho=ancho * .30)
    img.alpha_composite(marca, ((ancho - marca.width) // 2 - 3, int(alto * .022)))
    img.alpha_composite(texto, ((ancho - texto.width) // 2, int(alto * .345)))
    return img.convert("RGB")


def icono(lado):
    """El logo tal cual, más de cerca para que se lea chico."""
    x0, y0, l = 97, 118, 835
    img = Image.open(ARTE / LOGO["archivo"]).convert("RGB").crop((x0, y0, x0 + l, y0 + l)).resize((lado, lado), Image.LANCZOS)
    a = (np.asarray(img).astype(np.float32) / 255) ** .86
    return Image.fromarray((np.clip(a, 0, 1) * 255 + .5).astype(np.uint8))


if __name__ == "__main__":
    assets = pathlib.Path(sys.argv[1])
    for ruta, hacer in (("ui-png/menu_logo.png", logo_menu), ("ui-png/loading_background.png", fondo), ("sce_sys/pic1.png", fondo),
                        ("sce_sys/icon0.png", lambda w, h: icono(w))):
        tam = Image.open(assets / ruta).size
        antes = (assets / ruta).stat().st_size
        hacer(*tam).save(assets / ruta, optimize=True)
        print(f"{ruta}: {tam[0]}x{tam[1]}, {antes // 1024} -> {(assets / ruta).stat().st_size // 1024} KB")
