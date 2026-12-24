# Forja SX2 1.11: qué se hizo, cómo y qué no se pudo

Esta es la lista completa de lo que cambió desde la 1.10. El resumen corto está en la página de la
[versión](https://github.com/josephguerra562-ux/forja-sx2/releases/latest); la guía de uso, en [LEEME_FORJA_SX2.md](LEEME_FORJA_SX2.md); lo de la
versión anterior, en [CAMBIOS_1.10.md](CAMBIOS_1.10.md).

**Cómo leer los números.** Todo se midió en una sola consola: una PS4 Pro con el Modo Boost, a 2x de resolución interna (GTA San Andreas a 1x),
cargando siempre la misma partida guardada y contando entre 40 y 75 segundos. Los FPS van con la velocidad del juego: 100 % es la velocidad de una PS2;
menos es cámara lenta. En una PS4 normal o Slim los juegos pesados van más lentos y **no están medidos**. De fábrica Forja empieza en 1x.

## 1. Resultado

| Juego y escena | 1.10 | 1.11 |
|---|---|---|
| Shadow of the Colossus (europeo), escaleras del templo a 60 Hz | 30 FPS al 97-100 % | **60 FPS al 100 %** |
| Shadow of the Colossus (europeo), la misma escalera a 50 Hz | 42 FPS al 90 % puesto a 3x | **50 FPS al 100 %** (baja sola a 2x) |
| Need for Speed Most Wanted (europeo), en carrera | 24 a 26 FPS al 99 % | **50 FPS al 100 %** |
| Need for Speed Most Wanted, menú de carrera | 17 FPS | **50 FPS al 100 %** |
| Mortal Kombat Armageddon (europeo), en pelea | 38 a 40 FPS al 95-97 % | **50 FPS al 100 %** |
| GTA San Andreas, de noche en el carro | 50 a 53 FPS al 100 % | **59 a 60 FPS al 100 %** |
| Bully, dos zonas pesadas | 36 a 38 FPS al 100 % | **53 a 55 FPS al 100 %** |
| Bully, la más pesada, con pelea | 29 FPS al 99 % | **46 a 50 FPS al 100 %** |
| Dragon Ball Z Budokai Tenkaichi 4, en pelea | 30 FPS al 100 % | igual |
| God of War II, Downhill Domination y Guitar Hero III | 50 FPS al 100 % | igual |
| Resident Evil 4 y Tales of the Abyss | 60 FPS al 100 % | igual |

Son cuadros del propio juego, sin la generación de cuadros. Crash Nitro Kart, Mega Man X Command Mission y Mega Man X7 abren y van al 100 % de velocidad, pero
con esta versión solo se miraron sus primeras pantallas.

## 2. Lo que cambia para quien juega

- **Logo y animación de inicio nuevos**, con dibujo y sonido propios. Se salta con X, Círculo, Cuadrado, Triángulo u Options.
- **La resolución cede sola.** Si la gráfica está llena y el juego se frena, Forja baja un paso la resolución hasta que cierres el juego. Nunca baja de 2x, el
  menú lo avisa ("bajó sola desde 3x"), y si la subes a mano se respeta. Lo que elegiste queda guardado.
- **3x en todas las consolas.** Antes, la PS4 normal, la Slim y la Pro sin el Modo Boost llegaban a 2x. **No lo hemos probado en una Slim ni en una normal:** cuéntanos.
  Si ahí tenías guardado 3x o 4x, el juego corría a 2x de todos modos: la primera vez que abras la 1.11 queda escrito 2x, con copia en `gamesettings/antes-111`.
  Si quieres 3x, elígelo otra vez.
- **Los juegos sin perfil se ayudan solos.** Si un juego va a velocidad completa pero le faltan cuadros, y la CPU de la PS2 no descansa, Forja prueba unos segundos con
  más CPU. Se queda así solo si de verdad da más cuadros. Lo recuerda para la próxima vez.
- **«60 FPS donde quepa»** se prende solo en cualquier edición de Bully y GTA San Andreas, tengan perfil o no.
- **Bully ya no se queda sin memoria** al cambiar de zona. El juego se podía quedar quieto o cerrarse; pasa por azar, así que si lo vuelves a ver, avísanos.
- **Nueve perfiles más** para otras ediciones. **No se han probado en ellas.**
- **Lo aprendido se guarda:** Shadow y otros llegan antes a su velocidad en el siguiente arranque.

## 3. Cómo se hizo

**Para todos los juegos**
- *El emulador ordenado según lo que se usa.* Una compilación especial cuenta cuántas veces corre cada parte de Forja mientras se juega; con eso, la normal pone junto lo
  que se usa todo el tiempo. La memoria rápida de cada núcleo de la PS4 es de 32 KB, y lo más usado estaba repartido en 6,5 MB; ahora cabe en 1,4 MB. Fue lo que más dio.
- *GS en dos hilos en más juegos.* Antes se apartaba en más de cien ediciones; ahora solo donde no va, y arranca cuando el dibujo se llena. De ahí salió buena
  parte de los cuadros de Need for Speed.
- *Una lectura de la memoria de video sin esperar* podía mezclarse con una subida a medio camino. En Guitar Hero pasaba unas 20 veces por segundo. Ahora usa su propia memoria.
- *Mejor código traducido para el EE:* las llamadas y vueltas usan la pila de la propia CPU, las sumas y comparaciones no repiten lo que no cambia nada, y hay menos trabajo
  entre un bloque y el siguiente. Las sumas del traductor dieron entre +2 y +6 % en cinco de los seis juegos probados.
- *Decimales exactos por el camino corto.* Unas 158 ediciones los piden y cuestan mucho. Ahora cada cuenta se hace primero de la forma rápida y solo se repite la rara:
  0 diferencias en 16.500 programas al azar, y en Bully de 27 a 32 FPS con ese modo puesto.

**Escrito a mano, y reconocido por la huella del código** (no por el nombre del juego)
- El programa de geometría de Need for Speed: entre 4,7 y 5 veces más rápido en la PC; 0 distintas en 135.000 corridas comparadas en la consola.
- El de la ciudad de GTA San Andreas: cinco veces más rápido en la PC; 0 distintas en más de 56.000 corridas.
- Las funciones de Bully que más pesan (choques, animación, guiones, textos, rutas): entre +16 y +20 % de trabajo de la CPU.

**Bully**
- *La CPU de la PS2 más rápida donde la consola puede:* hasta el 300 %.
- *Cobrar menos por lo escrito a mano.* Esas funciones cuestan casi nada en la PS4, pero al juego se le seguía cobrando el tiempo entero de una PS2. Ahora se cobra desde la
  cuarta parte, y un freno lo ajusta en cada refresco para no perder velocidad.
- *La memoria.* Sus guiones dejaban basura que el juego no recogía a tiempo. Ahora se recoge cuando quedan menos de 256 KB. En la consola, lo mínimo libre pasó de entre 1 y 40 KB
  a entre 133 y 191 KB.

**Shadow of the Colossus**
- Dibuja en cada refresco si le cabe, y si no, en uno de cada dos: todo o nada. La CPU de la PS2 pasa al 150 % solo cuando el cuadro cabe.

**Cómo se comprobó**
- Los programas a mano se compararon con los de siempre, corrida por corrida, en la PC y en la consola.
- Dos bancos de prueba nuevos en la PC: uno para el traductor, con programas al azar, y otro que corre el emulador entero sin pantalla.
- Al final, 14 juegos con la versión instalada: cifras y fotos, una por una.

## 4. Lo que no se pudo

- **Bully a 60 fijos en lo pesado.** El hilo del EE ya va lleno. Quedan bajones cortos de velocidad: tres en cinco pruebas, el peor al 92 %.
- **Shadow a 60 todo el tiempo.** Moviéndose hay tramos cortos a 30, y cada vez que abres el juego tarda un rato en acomodarse.
- **Probar en otras consolas y en otras ediciones.** Solo hay una PS4 Pro y los juegos medidos.
- **Que Forja note sola una imagen rota.** Mide velocidad, no ve la pantalla. Si algo se ve mal, prueba **Modo seguro: Parcial** y después **Total**, y mándanos el reporte.

## 5. Lo que se probó y no quedó

| Idea | Qué pasó |
|---|---|
| Saltos juntos y bloques alineados en el traductor | empatan |
| Traducir varias funciones como un solo bloque | entre -3,5 y +4,5 % según la pasada: apagado |
| Revisar los eventos de la PS2 con menos frecuencia | dentro del ruido: apagado |
| El código del emulador en páginas grandes de memoria | empata |
| Más aciertos en el dibujo repetido | más aciertos, el mismo tiempo |
| Techo del salto de ciclo para juegos sin perfil | sube los cuadros y baja la velocidad al 83 % |

## 6. Límites que conviene saber

- Una sola consola y catorce juegos. Dando un perfil vacío a los que más dependen de él, van a velocidad completa pero con menos cuadros: Shadow 30, Bully 26, God of War II 37.
- **Texturas HD y Trucos** siguen sin salir en el menú, como en la 1.10.
- Un truco que cambie el código del juego en plena partida puede no notarse hasta reiniciar el juego.
- Entre 30 y 60 FPS los cuadros no duran todos lo mismo en una tele de 60 Hz: se nota menos parejo que 60 fijos.
- Guarda también dentro del juego, en la memory card, no solo en las ranuras de estado.
