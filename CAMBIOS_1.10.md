# Forja SX2 1.10: qué se hizo, cómo y qué no se pudo

Esta es la lista completa de lo que cambió desde la 1.09. El resumen corto está en la página de la
[versión](https://github.com/josephguerra562-ux/forja-sx2/releases/latest); la guía de uso, en [LEEME_FORJA_SX2.md](LEEME_FORJA_SX2.md).

**Cómo leer los números.** Todo se midió en una sola consola: una PS4 Pro con el Modo Boost, a 2x de resolución interna (GTA San Andreas a 1x;
Shadow, la que se indica), cargando siempre la misma partida guardada y contando entre 40 y 300 segundos. Los FPS van con la velocidad del juego: 100 % es la velocidad de una PS2; menos es cámara
lenta. En una PS4 normal o Slim los juegos pesados van más lentos y **no están medidos**.
"Antes" es la compilación más cercana medida con la mejora apagada, no siempre la 1.09 exacta. De fábrica Forja empieza en 1x.

## 1. Resultado

| Juego y escena | Antes | Ahora |
|---|---|---|
| Shadow of the Colossus (europeo), escaleras del templo a 60 Hz | 20 FPS | **30 FPS al 100 %**, a 3x |
| Shadow of the Colossus (europeo), la misma escalera eligiendo 50 Hz al empezar | 46 FPS al 93 % a mitad de la ronda | **50 FPS al 100 %** a 1x y 2x (43 al 90 % a 3x) |
| Bully, puerta de la escuela | 30 FPS (el tope del juego) | **60 FPS al 100 %** |
| Bully, zonas pesadas | 16 FPS en la que se midió entonces | **26 a 42 FPS al 99-100 %**, según la zona y la gente que haya |
| GTA San Andreas, de noche en el carro | 20 FPS | **50 FPS al 100 %** |
| Dragon Ball Z Budokai Tenkaichi 4, en pelea | 22 FPS al 87 % | **30 FPS al 100 %** |
| Need for Speed Most Wanted, en carrera | 20,7 FPS | **24 a 27 FPS al 99 %** |
| God of War II, zona pesada | 48 FPS al 98 % | **50 FPS al 100 %** |
| Resident Evil 4 | 58 FPS al 97 % | **60 FPS al 100 %** |
| Guitar Hero III en una canción, Downhill y Crash Nitro Kart | 50 FPS al 100 % | igual, con más margen |
| Tales of the Abyss | 60 FPS al 100 % | igual, con más margen |

## 2. Lo que cambia para quien juega

- **«60 FPS donde quepa»** (L3+R3 > Rendimiento). Bully y GTA San Andreas esperan dos refrescos de pantalla por cuadro aunque sobre tiempo. Con esto esperan
  uno cuando la consola tiene margen, sin acelerar el juego. Viene prendido en esos dos. En los demás, Forja busca ese tope al empezar y, si lo encuentra,
  muestra la fila apagada.
- **«No tocar» ya no está en el menú.** Eran experimentos y filtros para medir; quien dejaba un filtro prendido veía personajes o efectos que faltaban. La
  primera vez que abras la 1.10 se quita lo que hubiera quedado puesto ahí, con copia en `gamesettings/antes-405`. **Texturas HD y Trucos vivían en esa
  sección, así que en esta versión tampoco salen y quedan apagados.** Los parches siguen en Extras.
- **«FPU exacto»** pasó a Rendimiento y solo sale donde la ficha del juego lo pide. En Bully hace falta para una misión.
- **Adiós al ruido de colores de Dragon Ball** en las peleas y transiciones.
- **Las partidas guardadas** ya no dejan el juego a tirones los primeros segundos: cada ranura recuerda qué código necesita y lo prepara antes de soltar el juego.
- **Hacer una captura** ya no frena el juego.
- **Crash Nitro Kart** ya no se cierra al cargar una partida guardada.
- **Perfiles para otras ediciones:** 57 perfiles nuevos para otras regiones de los juegos medidos. **No se han probado en esas ediciones.**
- La CPU de la PS2 se regula sola de a poco, para sostener el 100 % de velocidad.

## 3. Cómo se hizo

Una PS2 emulada tiene cuatro trabajos grandes que en la PS4 van en hilos distintos: el **EE** (el procesador del juego), el **VU1** (la geometría), el **GS**
(el dibujo) y el **IOP** (sonido, disco y controles). El más lento manda. Así que se buscó cuál frenaba en cada juego, se alivió ese y se volvió a medir.

**El GS, el dibujo**
- *Dibujo repetido:* si un dibujo usa la misma configuración que otro reciente, no se vuelve a calcular. En Dragon Ball, un dibujo pasó de 15,7 a 6,3 microsegundos.
- *Pares juntos:* Dragon Ball manda cada pieza de un personaje dos veces, una opaca y otra que resta. Se dibujan todas las primeras y después todas las
  segundas: entre 24.000 y 56.000 dibujos menos por segundo.
- *A/B en un dibujo*, ahora también con dos formatos de textura: el muro de Shadow bajó de 43.000 a 17.000 dibujos por segundo.
- *Franjas juntas, Borrado una vez, Traza delante y Grabador completo:* menos pasadas de pantalla, menos borrados repetidos y más trabajo fuera del hilo del GS.
- *GS en dos hilos*, donde el juego lo permite.
- *Lecturas grandes:* cuando el juego se lleva una imagen entera de la gráfica, ahora se espera a que esté lista. Era el ruido de Dragon Ball.

**El VU1, la geometría**
- *Programas a mano:* los programas de geometría que más pesan en Shadow y en Bully se escribieron de nuevo, a mano, para el procesador de la PS4. Forja los
  reconoce por la huella de su código y no por el nombre del juego. En Bully el hilo del VU1 bajó del 92 al 34 %.
- *VU1 ligero:* menos trabajo alrededor de cada programa.

**El EE y el IOP**
- *IOP en paralelo:* el IOP va en su propio hilo. En Bully, +20 % de FPS en la primera prueba.
- *Cadena sin el EE:* las listas de dibujo del juego las recorre otro hilo. En Shadow, el 97 % ya no pasa por el EE.
- *Un error viejo del traductor:* cuando el juego cambiaba un trozo de su código se borraban todos los bloques traducidos anteriores, no solo los de ese trozo. Al
  corregirlo el EE bajó del 96 al 79 % en GTA, del 97 al 62 % en Shadow y del 92 al 38 % en Dragon Ball.
- *Mejor código traducido:* salidas cortas, banderas solo donde se leen, direcciones dentro del acceso y sumas exactas sin saltos. En Bully, del 98 al 81 %.
- *Esperas sin vueltas:* los bucles en que el juego solo espera se reconocen y se saltan.
- *Funciones a mano:* una función de Bully que se llama 130.000 veces por segundo, escrita de nuevo.
- *Reparto de núcleos por juego*, para que los hilos que comparten datos compartan también la memoria rápida.

**La compilación**
- Desde esta versión GitHub enlaza Forja con lld 21 y ThinLTO, igual que las versiones de prueba. Con el EE y el VU1 al límite fue lo que faltaba para los 50 FPS.

**Cómo se comprobó**
- Casi todas las mejoras tienen un modo que hace el trabajo de las dos formas y compara. Millones de dibujos, programas y sumas comparados en la consola y en la PC;
  solo se quedó lo que dio cero diferencias. Si en un juego algo no coincide, la mejora se apaga sola.
- Al final se miraron las fotos de cada juego, una por una. Los números no bastan: una mejora daba 50 FPS con cero diferencias y el menú de Guitar Hero salía sin textos.
- Todo se midió con un canal de pruebas que solo existe en las compilaciones hechas en la PC. No está en la versión pública.

## 4. Lo que no se pudo

- **Shadow a 50 FPS en las partidas a 60 Hz.** Ahí el juego solo tiene dos pasos, 60 o 30, y cada cuadro tendría que tardar menos de 16,7 ms; hoy tarda unos 18. Los 50
  FPS salen en las partidas a 50 Hz, y ni ahí son fijos: jugando se han visto bajadas a 36-41.
- **Bully a 50 FPS en las zonas pesadas.** Falta quitar cerca de una cuarta parte del trabajo por cuadro, y está repartido en más de mil funciones: ninguna pasa del 4 %.
- **Need for Speed Most Wanted a 30 FPS estables.** Baja hasta 17 en las calles más cargadas. Lo frena el dibujo, y su propio ajuste no deja usar el GS en dos hilos.
- **Que Forja note sola una imagen rota.** Mide velocidad, no ve la pantalla. Si algo se ve mal, prueba **Modo seguro: Parcial** y después **Total**, y mándanos el reporte.

## 5. Lo que se probó y se quitó

| Idea | Qué pasó |
|---|---|
| Quitar sombras, brillos y desenfoques de Shadow con parches | no sube los FPS y cambia los colores |
| Leer las listas del VIF en otro hilo | cuelga Bully |
| Un hilo ayudante para el VU1 | empezó perdiendo 3 FPS; corregido, ganó menos de uno. Otras mejoras dieron más |
| Grabador siempre despierto y Pasadas en tanda | empataron o perdieron |
| Saltos en línea del EE | igual |
| Separar el código que casi nunca corre | pierde de 1,5 a 2,9 puntos |
| Una segunda dirección base corta | 10 % menos de código, pero pierde en Shadow y en GTA |
| Partir las listas en cada espera de textura | no gana y le suma trabajo a Shadow |
| Quitar `drawBuffering` en Need for Speed | baja de 20 a 17 FPS |
| Cadena sin el EE en Guitar Hero III y Downhill | menú sin textos en uno, trabado el otro: ahí queda apagada, y un freno la corta en cualquier juego parecido |
| Usar el núcleo 6 de la PS4 para emular | el sistema lo interrumpe hasta 36 ms; solo sirve para el sonido |

## 6. Límites que conviene saber

- Una sola consola y once juegos medidos a fondo. Con otros, Forja aplica las mejoras generales y se regula midiendo; se probó dando un perfil vacío a diez de esos juegos y
  todos fueron al 97-100 % de velocidad, aunque los pesados con menos FPS que con su perfil.
- **Generación de cuadros en un juego sin perfil:** viene apagada. Si la prendes en uno pesado puede bajar los FPS de verdad. Si pasa, apágala.
- Entre 30 y 60 FPS los cuadros no duran todos lo mismo en una tele de 60 Hz: se nota menos parejo que 60 fijos.
- A 50 Hz la PS4 sigue sacando 60 por el cable, así que uno de cada cinco cuadros se repite.
- Guarda también dentro del juego, en la memory card, no solo en las ranuras de estado.
