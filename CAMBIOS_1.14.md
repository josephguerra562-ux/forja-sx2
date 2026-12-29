# Forja SX2 1.14: qué se hizo, cómo y qué falta probar

Esta es la lista de lo que cambió desde la 1.13. La guía de uso está en [LEEME_FORJA_SX2.md](LEEME_FORJA_SX2.md); lo de la versión anterior, en
[CAMBIOS_1.13.md](CAMBIOS_1.13.md).

**Cómo leer los números.** Medido en una sola consola: una PS4 Pro con el Modo Boost. Los FPS van con la velocidad del juego: 100 % es la velocidad de una PS2;
menos es cámara lenta.

## 1. Rendimiento

| Juego y lugar | 1.13 | 1.14 |
|---|---|---|
| Battlefield 2: Modern Combat (americano), combate pesado | 9,5 FPS al 99 % | **30 FPS al 100 %** |
| El mismo Battlefield, mirando al cielo | no medido | **60 FPS al 100 %** |
| Shadow of the Colossus a 60 Hz, agarrado de un coloso, a 2x | 30 FPS al 100 % | **55 FPS al 97 %** |
| Bully, zona pesada | 47,7 FPS | **50,5 FPS** |

- **Battlefield 2: Modern Combat** ya va a su velocidad en el combate pesado. Ahí el propio juego espera para no pasar de 30, y Forja acorta esa espera donde la consola tiene margen para 40 o
  más, sin cambiar la velocidad: los relojes del juego van por tiempo, no por cuadros. En lo pesado se queda en 30 parejos: sin el tope daba 33 a tirones. Se apaga en
  L3+R3 > Rendimiento > «60 FPS donde quepa» (`ps4/vm/main.cpp`).
- **Los juegos que dibujan cada pieza dos veces**, el material y su luz, reciben solos la misma mejora del dibujo.
- **Los triángulos se arman por lotes**, también en los más de 350 juegos que PCSX2 abre con «Auto Flush»: God of War, GTA San Andreas, Black (`pcsx2/GS/ForjaLotes.inl`).
- **Shadow of the Colossus:** la CPU de la PS2 sube hasta el 180 % solo donde un cuadro por refresco cabe entero. Al caer cerca de un coloso sigue en 30 FPS: ahí lo que se llena es la gráfica.

## 2. Jugar en línea con amigos (en prueba)

En la biblioteca, pestaña **En línea** > **Crear una sala** o **Entrar con un código**. Sirve para los juegos en que dos o más personas juegan en la misma consola, aunque nunca hayan
tenido modo en línea. Hasta cuatro consolas en los juegos que lo permiten.

- Cada consola corre el juego entero y por la red solo viajan los mandos.
- Todos necesitan la misma versión de Forja, la misma BIOS y la misma copia del juego. La sala dice qué no coincide.
- Se juega sin memory card, sin trucos y sin estados guardados, al paso de la consola más lenta.
- El código lleva la dirección de internet de quien invita: **compártelo solo con amigos.**

**Comprobado** con una PS4 Pro y una PC que hace de las otras consolas: el juego sale igual, cuadro por cuadro. **Sin comprobar:** entre dos PS4 y entre dos casas. La guía es la sección 5d.

## 3. Logros de RetroAchievements (en prueba)

Pestaña **En línea** > **Logros**: entras con tu cuenta gratis de [RetroAchievements](https://retroachievements.org) y ganas logros en los juegos de PS2, con aviso, insignia y sonido.

- Se apagan y se encienden sin reiniciar el juego: L3+R3 > Partida > Logros, Izquierda o Derecha.
- **No bajan los FPS:** la diferencia entre apagados y encendidos es la de una medida a otra.
- Van en modo Casual: se puede usar con estados guardados y trucos.
- Forja no guarda tu contraseña. No compartas `logros.ini`: tiene la llave de tu cuenta.

**Comprobado** con un servidor de prueba. **Sin comprobar:** con una cuenta de verdad. La guía es la sección 5e.

## 4. Lo demás

- **Importar una partida** a la memory card, desde la memoria o un USB: `.max`, `.psu`, `.cbs`, `.sps`, `.xps`, `.psv` y tarjetas `.ps2`. No borra las otras y deja una copia.
- **Hasta cuatro mandos en la misma consola**, en los juegos que lo permiten (L3+R3 > Partida).
- **Los videos de los juegos** ya no pierden CPU si van bien, y se ven más nítidos.
- **Need for Speed Most Wanted** ya no se queda trabado después de la cinemática de la carrera.
- **Sala LAN:** la clave ya no viaja por la red, los avisos no muestran la IP de quien entra y el invitado vuelve solo tras un corte. Todas las consolas necesitan la 1.14.

## 5. Los demás juegos

Vueltos a medir en los mismos puntos contra la 1.13: Need for Speed Most Wanted a 48 en carrera, Resident Evil 4 a 60, GTA San Andreas a 59, God of War II y Guitar Hero III a 50, Tales of the Abyss a 60, Dragon Ball a 30 y Black a 25, todos
cerca del 100 % de velocidad y sin cortes en el sonido. Ninguno bajó respecto a la 1.13.

## 6. Lo que falta

- **No la hemos probado en una PS4 normal, en una Slim ni en una Pro sin el Modo Boost.**
- El juego en línea entre dos PS4, y los logros con una cuenta de verdad.
- Las otras ediciones de Battlefield 2: Forja busca la misma espera en su código, pero no las tenemos.
- Siguen pendientes, de los reportes: Call of Duty 3, Driv3r y Vecinos invasores lentos en la Slim, y Rise to Honour, que a veces no termina una carga.
- Si un juego se te traba, manda el reporte desde **Reportes** justo después de que pase, antes de abrir otro juego: así el registro trae la falla.
