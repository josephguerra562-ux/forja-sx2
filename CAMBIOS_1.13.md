# Forja SX2 1.13: qué se hizo, cómo y qué falta probar

Esta es la lista completa de lo que cambió desde la 1.12. La guía de uso está en [LEEME_FORJA_SX2.md](LEEME_FORJA_SX2.md); lo de la versión anterior, en
[CAMBIOS_1.12.md](CAMBIOS_1.12.md).

**Cómo leer los números.** Medido en una sola consola: una PS4 Pro con el Modo Boost. Los FPS van con la velocidad del juego: 100 % es la velocidad de una PS2;
menos es cámara lenta.

## 1. Juegos que se quedaban trabados y solo abrían con «Plan B»

Varios nos avisaron de lo mismo en Discord. El motivo no eran los núcleos de «Plan B». Desde la 1.10 Forja adelanta el procesador de entrada y salida de la PS2 (el IOP) en un
núcleo aparte, y «Plan B» lo apaga porque no le deja sitio. Eso era lo que ayudaba.

**Guitar Hero III: causa encontrada.** Con ese núcleo aparte, a veces se perdía un aviso entre los dos procesadores y el juego se quedaba esperándolo en las pantallas de
la memory card. En la 1.12 lo evitamos apagando ese núcleo mientras se usa la tarjeta. Ahora está corregida la causa:

| Guitar Hero III, cargas trabadas en esas pantallas | |
|---|---|
| Antes de la 1.12 | 3 de 4 |
| 1.13 | **0 de 16** |

**Qué se hizo, para todos los juegos** (`pcsx2/ForjaIopThread.cpp`, `pcsx2/Sif0.cpp`):

- El aviso ya no se da por entregado hasta que el otro procesador puede atenderlo.
- El núcleo aparte se usa solo cuando el juego lo necesita para ir a su velocidad. Un juego que va sobrado ya no corre ese riesgo.
- Si un juego se queda parado con él prendido, Forja lo anota y la próxima vez lo abre sin él. **Esto está escrito, pero no lo hemos visto actuar.**

**God Hand y Gran Turismo 4** se traban por otra razón que todavía no conocemos, también con ese núcleo prendido. Sus ediciones completas traen un perfil que lo apaga. **No los hemos podido
probar:** no los tenemos en la consola. Si los tienes, cuéntanos cómo te van.

**«Plan B» sigue en el menú, pero no pasa a ser el de fábrica:** en Bully quita entre 10 y 14 FPS y en Shadow of the Colossus a 60 Hz deja la mitad. Con él, Need for Speed se quedaba
en 0 FPS; ahora va a 50.

**Si elegiste «Plan B» por una traba o por el sonido, vuelve a «Apoyo gráfico»**, que es el de fábrica: L3+R3 > Rendimiento > Núcleos de la CPU. «Normal» es un reparto viejo, no es el de
fábrica. En Shadow of the Colossus y Bully, que traen el suyo, usa **Restablecer ajustes de este juego**, en la pestaña Sistema: borra también lo demás que hayas cambiado en ese juego y deja una copia.

## 2. El sonido entrecortado

El hilo que entrega el sonido a la PS4 compartía núcleo con parte del dibujo y a veces se quedaba sin turno, aunque el juego fuera a toda velocidad. Ahora pasa primero.
Vale para todos los juegos (`ps4/core/AudioStreamPS4.cpp`, `ThreadAffinityPS4.cpp`).

| Need for Speed Most Wanted, 35 segundos | Sonido perdido |
|---|---|
| Como en la 1.12 | 2.170 ms, en 398 cortes |
| 1.13 | **0 ms** |

En Mortal Kombat Armageddon se perdían 11 o 12 ms por segundo y ahora casi nada. En las consolas más lentas, un juego que no llega al 100 % puede seguir cortándose: ahí falta velocidad, no turno.

## 3. Black

| Black (europeo, SLES-53886), en un tiroteo | FPS |
|---|---|
| Antes | 17 a 20, con tirones |
| 1.13, hasta a 4x y con la generación de cuadros | **25 al 100 %** |

En la 1.12 dijimos que iba a 25 FPS dentro de la misión: lo habíamos medido sin tiroteos.

- **Por qué se frenaba:** el juego dibuja cada pieza del escenario dos veces, el material y su luz, y en un tiroteo son hasta 87.000 dibujos por segundo. Ahora Forja los
  junta: todos los materiales primero y todas las luces después, con la misma imagen (`pcsx2/GS/GSState.cpp`).
- **Un tope que no se puede subir sin acelerar el juego:** Black cuenta el tiempo por cuadros. La versión europea va a **25 FPS a 50 Hz** y a **30 FPS a 60 Hz**.
- **Para jugar la europea a 30 FPS:** ábrela desde el principio, sin cargar una partida rápida, y elige **60HZ** cuando lo pregunte, después del idioma. Los menús, los videos y el comienzo de
  la misión van a 30 FPS al 100 %, con un bajón a 29,5 al 98 %. **Un tiroteo largo a 60 Hz no lo hemos medido:** ahí la consola va casi al límite y puede bajar. Las partidas rápidas
  viejas se quedan en 50 Hz.
- La generación de cuadros viene prendida en el perfil de Black: la pantalla muestra 50 (o 60). Si en un tiroteo te va lento, apágala en L3+R3 > Imagen.
- Las otras ediciones (`SLES-54030`, `SLUS-21376`, `SLPM-66354`, `SLKA-25372`, `SLAJ-25078`) llevan los mismos ajustes **sin probar**.

## 4. «30 fijos» en la generación de cuadros

Opción nueva en L3+R3 > Imagen > Generación de cuadros. Deja el juego en 30 cuadros parejos y genera los otros 30 (25 y 25 en los europeos a 50 Hz). Es para los juegos que
saltan entre 35 y 55. Si el tuyo ya va a 50 o 60, se ve mejor en «No». Viene apagada.

Medida en Shadow of the Colossus a 60 Hz, GTA San Andreas y Bully (30 + 30), y en God of War II, Mortal Kombat y Need for Speed (25 + 25), todos cerca del 100 %. Tras una carga tarda
hasta 10 segundos en volver a engancharse. En Shadow a 50 Hz se aparta sola.

Además, en Black, en Shadow of the Colossus y con «30 fijos», el juego espera menos a la gráfica al generar cuadros («un aviso por cuadro»). La mejora solo la hemos comprobado en Black.

## 5. Trucos

Vuelven al menú: L3+R3 > Extras > Trucos.

- **GTA San Andreas: 84 trucos listos**, los códigos de botones del propio juego. Eliges uno y Forja aprieta los botones por ti. Los 84 están comprobados con la tabla de trucos que
  trae el juego (`SLUS-20946`), y cuatro, probados en la consola.
- **Bajar los trucos de este juego:** más de 500 juegos, de la [colección de xs1l3n7x](https://github.com/xs1l3n7x/pcsx2_cheats_collection). Los baja tu consola cuando lo pides; Forja no los
  trae dentro. En esa colección cada truco de varias líneas viene partido y PCSX2 solo se queda con la primera: Forja los une al bajarlos y deja fuera los cifrados
  y los incompletos (`ps4/vm/ForjaTrucos.h`). **Los trucos son de aficionados y no los hemos probado uno por uno.**
- **Escribir un truco tuyo:** con el teclado de la PS4, de botones o de memoria sin cifrar.

## 6. Idioma del juego

Un juego con varios idiomas toma el de la PS2, y Forja le contestaba lo que dice la BIOS: con una americana, los PAL salían en inglés. Ahora lo eliges tú con cualquier BIOS: **OPTIONS** sobre
el juego, antes de abrirlo, o el general en Ajustes de juegos (`pcsx2/CDVD/CDVD.cpp`). Es para los juegos que
traen varios idiomas: uno que trae uno solo, o que lo pregunta en su propio menú, sigue igual. Una partida rápida guardada antes puede quedarse en el idioma anterior.

## 7. Los demás juegos

Vueltos a medir en los mismos puntos, siguen como en la 1.12: Shadow of the Colossus 59 y 50 FPS, GTA San Andreas 60, Resident Evil 4 60, Need for Speed, Mortal Kombat, God of War II
y Guitar Hero III 50, Dragon Ball 30, Bully entre 46 y 52, todos al 100 % de velocidad.

## 8. Lo que falta

- **No lo hemos probado en una PS4 normal, en una Slim ni en una Pro sin el Modo Boost.** Lo que nos cuentes de esas consolas nos sirve mucho.
- Siguen pendientes, de los reportes de la 1.12: Call of Duty 3, Driv3r y Vecinos invasores lentos en la Slim, y Rise to Honour, que a veces no termina una carga.
- Si un juego se te traba, manda el reporte desde **Reportes** justo después de que pase, antes de abrir otro juego: así el registro trae la falla.
