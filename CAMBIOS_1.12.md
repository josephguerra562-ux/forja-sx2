# Forja SX2 1.12: qué se hizo, cómo y qué falta probar

Esta es la lista completa de lo que cambió desde la 1.11. La guía de uso está en [LEEME_FORJA_SX2.md](LEEME_FORJA_SX2.md); lo de la versión anterior, en
[CAMBIOS_1.11.md](CAMBIOS_1.11.md).

**Cómo leer los números.** Medido en una sola consola: una PS4 Pro con el Modo Boost. Los FPS van con la velocidad del juego: 100 % es la velocidad de una PS2;
menos es cámara lenta.

## 1. Black, y los juegos que esperan de la misma forma

| Black (europeo, SLES-53886) | 1.11 | 1.12 |
|---|---|---|
| Arranque y elegir idioma | 10,7 FPS al 43 % | **25 FPS al 100 %** |
| Dentro de la misión | 25 FPS al 100 %, con bajones al 63 % al empezar | **25 FPS al 100 %**, sin bajar del 94 % |

25 FPS es el tope del propio juego en su versión europea.

**Qué pasaba.** Muchos juegos esperan dando vueltas: preguntan una y otra vez si ya terminó el disco, la gráfica o el sonido. Desde la 1.10 Forja reconoce esas
vueltas y las salta. Black pregunta llamando a una función, y Forja no reconocía esa forma: revisaba cada vuelta, siempre decía que no, y la revisión costaba más que
la espera.

**Qué se hizo** (`pcsx2/x86/ix86-32/ForjaEsperas.h`, `iR5900.cpp`):

- El detector entra también en las funciones que se llaman dentro de la espera, y acepta que escriban en la memoria si escriben lo que ya estaba.
- Si una vuelta resulta que no es una espera, descansa cada vez más antes de volver a mirarla. Así revisar nunca pesa.

**Sirve para todos los juegos, no solo para Black.** Se reconoce por la forma del código, no por el nombre del juego: no hace falta perfil ni prender nada. En Bully, por
ejemplo, las revisiones en vano bajaron de 2,4 millones a unas 7.500. Battlefield 2: Modern Combat y otros juegos de disparos **no los hemos probado**: si te van lentos,
mándanos el reporte desde **Reportes**.

## 2. La memory card

Unos 60 reportes de jugadores mostraron que en 15 la tarjeta no tenía formato. Forja la creaba en blanco, como una recién salida de la caja, y no todos
los juegos ofrecen darle formato: en esos no se podía guardar.

- **La tarjeta nueva ya viene con formato.** Una que se quedó en blanco recibe el suyo sola al abrir un juego. Una que tenga algo guardado no se toca.
- **Lo guardado se escribe y se vuelve a leer** para comprobarlo. Si algo salió mal se intenta otra vez, y si la PS4 no puede escribir (por ejemplo, sin espacio) sale un
  aviso en pantalla. Antes solo quedaba en el registro.
- **Al abrir el menú L3+R3** lo guardado se escribe en ese momento, salvo que el juego esté en medio de un guardado.
- **Guitar Hero III ya no se queda «comprobando la memory card».** Le pasaba en más o menos la mitad de los intentos, también en la 1.11. Forja adelanta el procesador
  de entrada y salida de la PS2 en un núcleo aparte, y a veces se perdía el turno justo ahí. Ahora, mientras un juego usa la tarjeta (y 3 segundos más), trabaja como
  en PCSX2. Vale para todos los juegos (`pcsx2/ForjaIopThread.cpp`).
- **Al cargar una partida rápida** solo se «saca» la tarjeta que cambió, no las dos.
- **Los juegos de PS1** tienen su propia tarjeta (`Mcd001-PS1.mcd`). **Sin probar:** no teníamos ninguno a mano.

**Probado en la PS4.** Dragon Ball Z Budokai Tenkaichi 4 guardó su partida en una tarjeta recién creada, y Guitar Hero III pasó la comprobación de la tarjeta 4 de 4 veces.
También guardó y volvió a cargar la suya. Con lo de la 1.11 se trababa en 5 de 9.

Una partida rápida vieja guarda también lo que el juego creía de la tarjeta. Si cargas una de cuando no tenía formato y el juego insiste, cierra el juego y
ábrelo desde el principio.

## 3. 4x en todas las consolas

La PS4 normal, la Slim y la Pro sin el Modo Boost llegaban a 3x. Ahora se puede elegir hasta 4x en todas. **No lo hemos probado en ellas** y en la mayoría de los
juegos va a ir lento: si la gráfica no alcanza, Forja baja la resolución sola, un paso a la vez y nunca a menos de 2x. De fábrica se sigue empezando en 1x.

## 4. Los demás juegos

Comparados con la 1.11 en los mismos puntos, siguen igual: Shadow of the Colossus 60 y 50, GTA San Andreas 60, Need for Speed y Mortal Kombat 50, Dragon Ball 30, todos al
100 % de velocidad. En Bully, una zona pasó de 50 a 54 FPS y otra quedó igual dentro de lo que varía de una vez a otra.
