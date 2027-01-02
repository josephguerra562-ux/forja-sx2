# Forja SX2 1.16: qué se hizo, cómo y qué falta probar

Lista de lo que cambió desde la 1.15. La guía de uso está en [LEEME_FORJA_SX2.md](LEEME_FORJA_SX2.md); lo de la versión anterior, en
[CAMBIOS_1.15.md](CAMBIOS_1.15.md).

**Cómo leer los números.** Los de las tablas están medidos en una PC, con el emulador entero sin pantalla. El 1 y el 2 de enero de 2027 se probó además en una PS4 Pro, con y sin Modo Boost (punto 7).
**Falta una PS4 normal o Slim.**

## 1. Menos trabajo para la consola

Pensado para la PS4 normal y la Slim. Son mejoras para todos los juegos y vienen puestas.

| Parte | Qué cambia | Lo medido en la PC |
|---|---|---|
| Procesador principal (EE) | Cuando un juego da vueltas esperando algo, Forja salta las vueltas que no cambian nada, con las cuentas exactas de la PS2 | Tiempo por refresco: Mortal Kombat Shaolin Monks -83 %, Mortal Kombat Armageddon -64 %, Mega Man X Command Mission -41 %, The Warriors -40 % (menús y arranque), Battlefield 2 -10 %. God of War II, Bully, Black y Tales of the Abyss: casi igual |
| Procesador de vértices (VU1) | Código más corto para las mismas cuentas | Battlefield 2 -24 %, Need for Speed Most Wanted -23 %, GTA San Andreas -31 % |
| Entrada de gráficos (VIF y GIF) | Las etiquetas seguidas se leen de una vez, y las texturas a medias ya no frenan los demás paquetes | -9 a -16 % del tiempo de esa parte; otro 9 a 13 % en Need for Speed |
| Gráfica: dibujos repetidos | Reconoce más dibujos que se pueden seguir sin volver a preparar todo, y salta los que no pintan nada | -25 % del trabajo de ese hilo en Need for Speed Most Wanted; los demás juegos probados, igual |
| Procesador de entrada y salida (IOP) | El mismo resultado con menos instrucciones | -11 a -17 % de esa parte en Battlefield 2, Bully, Need for Speed y Shaolin Monks |
| Sonido | El procesador principal ya no para a mezclar sonido cada vez que el juego pregunta por dónde va una voz o deja puesto un aviso | Medido en una PS4 Pro, de cada segundo: Battlefield 2 de 63 a 0,3 milésimas, Need for Speed de 45 a 4, Black de 65 a 21, Resident Evil 4 de 34 a casi 0, God of War II de 52 a 26 y Bully de 22 a 11 |
| Esperas repetidas | Una espera que Forja ya revisó no se vuelve a revisar entera, y también se saltan mientras el VU1 trabaja | Va junto con la primera fila |
| Hilo que graba la gráfica | Ya no espera para subir y copiar texturas | De 271 esperas a 18 en Battlefield 2, de 223 a 8 en Shadow of the Colossus y de 310 a 21 en Bully |

El resultado del juego es idéntico al de la 1.15, cuadro por cuadro, en Battlefield 2, Bully, Need for Speed Most Wanted y Mortal Kombat Shaolin Monks.

## 2. Menos tirones la primera vez

- 2.875 efectos ya vienen traducidos en el paquete, y hay listas de efectos para 50 ediciones de juegos (antes 14). Un efecto conocido cuesta menos de la mitad.
- El primer efecto de cada juego dejaba la imagen quieta más de medio segundo en una PS4 normal o Slim. Esa preparación se hace ahora aparte, mientras el juego abre. En la PC pasa de 263 a 3 ms; en una PS4 Pro sin Boost son 505 ms que ya no paran el juego.
- **Un efecto dañado en el disco ya no cierra el juego.** Si el archivo quedó a medias, Forja lo descarta y lo hace otra vez. Es lo que cerraba Resident Evil 4 en la PS4 Slim de un jugador, y él confirmó que ya no se cierra.

- **Actualizar ya no quita los efectos preparados.** Si la lista bajada del centro era de la versión anterior, Forja no usaba tampoco la del paquete, y el juego empezaba sin ninguno.
- La lista de efectos de cada juego se guarda aparte. En una PS4 Pro, 20 de 114 guardados paraban la imagen: 84 milésimas el normal, 207 el peor.
- **Los juegos abren antes.** Los 70 efectos propios de la app se leían del disco uno por uno al abrir cada juego: entre 0,14 y 0,92 s en una PS4 Pro. Ahora van en el paquete.
- Los efectos que la consola ya conocía se leen del disco por trozos, con sus vecinos, y no de uno en uno.
- **El juego ya no baja de ritmo al empezar.** En una consola sin Modo Boost, los primeros segundos de preparación hacían creer a Forja que el juego era demasiado, y le bajaba la CPU de la
  PS2 durante un minuto. Ahora esos segundos no cuentan, y una bajada que no hacía falta se devuelve enseguida.
- **Shadow of the Colossus sin Modo Boost** prueba a dar un cuadro en cada refresco donde la consola puede, y si no cabe vuelve a como iba.

## 3. Opciones nuevas (L3+R3)

- **Paquetes de texturas** (Imagen): usa los de PCSX2, por juego. Vienen apagados. Si no caben, el juego sigue con las suyas. Falta probarlos en una PS4.
- **Volver a tus ajustes.** «Ajustes recomendados» y «Restablecer» quitan los que tenías para ese juego. Si te iba mejor antes, Cuadrado en «Ajustes recomendados» los trae de vuelta.
  Y «Ajustes recomendados» ya no vuelve a encender lo que Forja había apagado porque cerraba ese juego en tu consola.
- **Con el disco lleno ya no se pierden los ajustes.** Forja decía que los había guardado y el archivo quedaba vacío.
- **Cruceta y palanca izquierda intercambiadas** (Partida).
- **Cronómetro de speedrun** (Partida): tiempo real, tiempo de la PS2, tramos, mejor marca y un modo que deja el juego como en una PS2. Cómo se usa, en el LEEME, punto 3.
- **Vibración del mando** (Partida): hasta la 1.15 no vibraba en ningún juego. Falta probarla en una PS4.
- **CPU de la PS2 a 150, 180, 200 y 300 %**, por juego. Pide más a la PS4: en una normal o una Slim puede ir más lento.
- **Memoria ampliada (128 MB)** (Extras): solo para mods que la piden.
- **Logros:** otro teclado para la contraseña, que debe aceptar números y símbolos (falta verlo en una PS4), y una fila para verla al escribirla.
- **Modo seguro** lee el disco a la velocidad de la PS2.
- **Filtro de pantalla** (Imagen): los de PCSX2 y uno propio, **Tele suave**, que imita un televisor viejo sin oscurecer la imagen. En una PS4 Pro, el Tubo de tele pide 3,7 milésimas por cuadro
  y los demás medidos casi nada; con todos, Need for Speed Most Wanted sigue a 50 FPS.
- **Trucos:** los que cambian el código del juego ya hacen efecto, como los de Resident Evil 4, y salen los de tu edición del juego. Hay que bajarlos otra vez.
  Si escribiste trucos sin nombre en tu propio archivo, ahora se encienden con la fila **Todos los que no tienen nombre**; antes se encendían solos con cualquier otro.
- **Aviso al pasar de 130 %** en la velocidad del CPU de la PS2.
- **Elegir la BIOS.** Si tienes más de una en la carpeta `bios`, eliges cuál usan tus juegos (biblioteca > Ajustes del emulador > **BIOS para jugar**) y cuál usan las salas que creas
  (En línea > **BIOS de tus salas**). Si no eliges, al crear la sala pregunta. Al entrar en la sala de otro, Forja pone sola la que esa sala pide, si la tienes.

### Discos de PS2 (pestaña Disco)

Probado con una unidad simulada en la PC; falta un DVD de verdad.

- **El disco se detecta solo** al meterlo, y el panel dice en grande lo que pasa: si no hay disco, si la unidad lo está preparando o si no sirve.
- **Un rayón ya no deja la copia parada.** Se salta esa parte, sigue con el resto y vuelve a intentarlo al final. Antes cada sector rayado podía tardar hasta 18 segundos, y una lectura fallida dejaba lenta toda la copia.
- **La copia sigue donde quedó** si sacas el disco, se corta la luz o cierras Forja. Si la cancelas tú, se borra.
- Lee y escribe a la vez, mira antes si hay espacio y dice cuánto falta.
- **Jugar desde el disco** lee por adelantado lo que sigue.

## 4. En línea

**Todas las consolas necesitan esta misma versión:** no se puede jugar con una 1.15.

- **Menos retraso.** En 40 redes simuladas, las mismas para la 1.15 y esta: entre dos consolas, de 73 a 46 milésimas de media; con tres o cuatro, de 109 a 67. A cambio hay más esperas muy
  cortas (de 2 a 6 por minuto) y viaja más por internet (de unos 100 a 260 kbit/s). En una red con saltos cada pocos segundos puede quedar igual o un poco peor.
- **Código de cinco letras**, en vez de 16.
- **Avisos de salas nuevas** de los juegos que tienes. Se pueden apagar.
- **El menú L3+R3 ya no corta la partida**, y la sala se puede crear con el juego abierto, desde el principio o desde donde vas.
- **Con memory card:** la de quien crea la sala. Lo que se guarda queda en ella en cuanto el juego termina de guardar.
- **Volver a la partida:** si alguien se cae, entra otra vez donde van los demás. Quien creó la sala también puede seguirla otro día.
- **Hablar en la sala.** El micrófono viene apagado.
- **Si dos consolas no se ponen de acuerdo**, Forja dice qué ajuste cambia. Y si la partida se separa, las dos se vuelven a juntar solas: en la prueba tardaron 7 segundos.
- **Memory cards de jugar en línea:** si entraste en la sala de otro, lo que se guardó ahí queda aparte, y puedes pasar una partida a la tuya.
- **Menos riesgo de quedarse congelado.** Una espera entre tres partes de Forja podía detener una partida en línea para siempre. Estaba ya en la 1.15. En la PC pasó en 7 de 12 pruebas con Bully y la máquina cargada; con el arreglo, en ninguna de 44.

Las dos PS4 necesitan la 1.16: con la 1.15 no se puede entrar, y el código de cinco letras le sale como «Ese código no es de una sala».

El código corto y los avisos usan el servidor de salas nuevo, que ya está puesto. Mientras la sala está abierta guarda también el código largo, que lleva dentro la dirección de internet
de quien la crea: da cualquiera de los dos solo a tus amigos. Si no responde, sale el código largo y no hay avisos; lo demás funciona.

## 5. Reportes

Dicen cuánto disco libre tiene la PS4 y, si un juego se quedó detenido, qué estaba esperando. Con «Los controles», la fila de abajo pregunta qué le pasa al mando.
Si la última sesión de ese juego terminó mal, el reporte trae también el final de esa sesión.

## 6. Lo que falta

- Una PS4 normal o Slim, sobre todo los tirones de la primera partida.
- La copia de un DVD de PS2 de verdad: la nueva solo se probó con una unidad simulada en la PC.
- Batman Begins, Spyro: A Hero's Tail y Jak X (pantalla negra al empezar) tienen un intento de arreglo sin confirmar.
- The Matrix: Path of Neo, The X-Files, The Simpsons Game y Naruto Ultimate Ninja 5 siguen sin causa probada.
- El juego en línea entre dos PS4 con esta versión, la voz entre dos personas, los paquetes de texturas, cómo se siente la vibración y los logros con una cuenta de verdad.

## 7. Medido en una PS4 Pro (1 y 2 de enero de 2027)

Sin Modo Boost, que es lo más parecido a una PS4 normal. A más velocidad que 100 % no se llega: lo que baja es el trabajo.

| Juego | 1.15 | Esta |
|---|---|---|
| Battlefield 2, lo pesado | 31 a 33 FPS | 38 a 48 FPS |
| God of War II | 36 a 45 FPS, al 94-98 % | 48 a 50 FPS, al 98-99,6 % |
| GTA San Andreas | 50 a 53 FPS | 52 a 55 FPS |
| Need for Speed, Resident Evil 4, Black, Guitar Hero III | en su tope | en su tope, casi siempre con menos trabajo |
| Shadow of the Colossus, sobre el coloso | 22 FPS | 30 FPS |
| Shadow of the Colossus, en otros dos lugares | 25 y 30 FPS | 44 a 48, y hasta 60 FPS donde cabe |

Con Modo Boost (compilación 253, el mismo código; una corrida de cada juego, todos al 100 % de velocidad pasado el arranque): Shadow of the Colossus 60 FPS, 58 sobre el coloso y 50 en el juego a
50 Hz; Battlefield 2 en lo pesado, 59 a 60; GTA San Andreas, Resident Evil 4 y Tales of the Abyss, 60; Bully, 55; God of War II, Need for Speed, Guitar Hero III, Downhill, Mortal Kombat Armageddon y el
menú de Crash Nitro Kart, 50; Dragon Ball, 30; Black, 25, su tope. Casi todos ya llegaban a su tope en la 1.15.

- **Need for Speed Most Wanted ya no se congela** tras un parón del hilo que copia su lista de dibujo. Pasaba también en la 1.15.
- **Battlefield 2 sin Boost:** el hilo aparte del sonido y el disco le quitaba tiempo; ahora se apaga solo si cuesta más de lo que ahorra, a los pocos segundos, y Forja lo recuerda para las cinco partidas siguientes.
- El primer efecto de cada juego ya no detiene la imagen: 505 ms sin Boost, en otro hilo.
- Los trucos de Resident Evil 4 funcionan (munición infinita). En línea se probó contra una PC: entrar, la sala desde el juego, el menú sin cortar la partida y volver tras caerse.
