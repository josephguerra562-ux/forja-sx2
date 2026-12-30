# Forja SX2 1.15: qué se hizo, cómo y qué falta probar

Esta es la lista de lo que cambió desde la 1.14. La guía de uso está en [LEEME_FORJA_SX2.md](LEEME_FORJA_SX2.md); lo de la versión anterior, en
[CAMBIOS_1.14.md](CAMBIOS_1.14.md).

**Cómo leer los números.** Medido en una sola consola: una PS4 Pro con el Modo Boost. Los FPS van con la velocidad del juego: 100 % es la velocidad de una PS2;
menos es cámara lenta.

## 1. Rendimiento

| Juego y lugar | 1.14 | 1.15 |
|---|---|---|
| Battlefield 2: Modern Combat (americano), combate pesado | 30 FPS al 100 % | **54 a 57 FPS al 98-100 %** |
| El mismo Battlefield, mirando al cielo | 60 FPS al 100 % | 60 FPS al 100 % |
| Need for Speed Most Wanted, carrera | 50 FPS al 100 %, con bajones a 48 | 50 FPS al 100 %, sin esos bajones |

- **Battlefield 2: Modern Combat** dibuja cada pieza dos veces, el material y su luz, y vuelve a traer sus texturas en cada cuadro. Ahora las dos capas salen en un solo dibujo, la textura
  repetida se reconoce sin rehacerla, y cada hilo de Forja tiene su propio núcleo de la PS4. **No llega a 60 parejos en lo más pesado:** ahí lo que se llena es el procesador de vértices de la PS2.
- **Los juegos parecidos lo reciben solos.** Forja no mira el nombre: mira si el juego dibuja dos veces la misma malla, si llena el hilo de la gráfica y si su código tiene ese mismo límite de
  30 cuadros. Al que lo necesita le da los dos hilos, un núcleo para cada uno y el dibujo unido, y lo recuerda para la próxima vez.
- **Menos tirones la primera vez:** los efectos que usan 14 juegos ya vienen en el paquete y se preparan al abrir.

## 2. Cambiar los botones del mando

L3+R3 > Partida > **Botones del mando**. Eliges qué hace cada botón en el juego: por ejemplo, que X sea Círculo. El botón que hacía eso toma su lugar, así que
ninguno se queda sin función. Cuadrado los devuelve todos. Se guarda para cada juego y no cambia los menús de Forja (`ps4/vm/ForjaBotones.h`).

## 3. Brillo

L3+R3 > Imagen > **Brillo**. Aclara u oscurece la imagen de cada juego; 100 % es la del juego. No cuesta FPS.

## 4. Salas abiertas (en prueba)

Pestaña **En línea** > **Salas abiertas**: una lista con las salas que otros abrieron para todos, sin código. Cada una dice el juego, cuántos hay y si puedes entrar;
si te falta algo (el juego, su región, la BIOS o la versión), también lo dice.

- Al crear una sala eliges quién entra: **solo con código**, como antes, o **abierta a todos**. Se puede cambiar después.
- Sales con un **nombre en línea** que eliges tú. Tu usuario de la PS4 no se muestra en las salas abiertas.
- Quien abre la sala puede sacar a alguien.
- **Tu dirección de internet:** las PS4 se conectan directo, así que mientras tu sala está abierta cualquiera puede llegar a saber la dirección de internet de tu
  casa. Si no quieres eso, usa las salas con código, solo con tus amigos.
- **La BIOS tiene que ser la misma.** Si guardas varias tuyas en la carpeta `bios`, Forja usa la que pide la sala.
- Todas las consolas necesitan esta misma versión.

**Comprobado** en una PS4 Pro, con el servidor de verdad: crear una sala abierta, verla en la lista y que desaparezca al cerrarla. **Sin comprobar:** que otra persona entre desde su casa.

## 5. Los demás juegos

Medimos 14 juegos en sus lugares de siempre, contra la 1.14, y ninguno queda más lento: God of War II, Need for Speed Most Wanted, GTA San Andreas, Bully, Black, Resident Evil 4,
Guitar Hero III, Shadow of the Colossus, Dragon Ball Z Budokai Tenkaichi 4, Mortal Kombat Armageddon, Downhill Domination, Tales of the Abyss y Crash Nitro Kart, además de Battlefield 2.
Tampoco hubo cortes de sonido. La vuelta completa se hizo con una compilación de esa misma tarde; después de los últimos retoques se repitieron GTA San Andreas, Bully y Battlefield 2.

## 6. Lo que falta

- **La compilación final no tiene FPS medidos.** Los de arriba son de las compilaciones de esa tarde. Sus últimos cambios (que cada hilo reciba solo su núcleo, y unos retoques) pasaron por
  los 14 juegos sin que ninguno se trabara, con una versión de prueba que no sirve para medir.
- **No la hemos probado en una PS4 normal, en una Slim ni en una Pro sin el Modo Boost.**
- El juego en línea entre dos PS4 de casas distintas, y los logros con una cuenta de verdad.
- Las otras ediciones de Battlefield 2: Forja busca lo mismo en su código, pero no las tenemos.
- Siguen pendientes, de los reportes: Call of Duty 3, Driv3r y Vecinos invasores lentos en la Slim, y Rise to Honour, que a veces no termina una carga.
- Si un juego se te traba, manda el reporte desde **Reportes** justo después de que pase, antes de abrir otro juego: así el registro trae la falla.
