# Forja SX2: guía de uso en la PS4

**Comunidad:** únete al [Discord de Forja SX2](https://discord.gg/YVCQF5XFFd): novedades, ayuda para instalar, juegos probados y el foro
**reportar-errores** para avisar de un problema.

**Lo nuevo de la 1.16:** [CAMBIOS_1.16.md](CAMBIOS_1.16.md). Lo de las anteriores: [CAMBIOS_1.15.md](CAMBIOS_1.15.md), [CAMBIOS_1.14.md](CAMBIOS_1.14.md), [CAMBIOS_1.13.md](CAMBIOS_1.13.md), [CAMBIOS_1.12.md](CAMBIOS_1.12.md), [CAMBIOS_1.11.md](CAMBIOS_1.11.md) y [CAMBIOS_1.10.md](CAMBIOS_1.10.md).

## 1. Instalar (una sola vez)
1. Copia `IV0000-FRJA00002_00-FORJASX2EMULADOR.pkg` a una USB en exFAT.
2. En la PS4 con GoldHEN, entra a Ajustes > Ajustes de depuración > Juego > Instalador de paquetes e instálalo.
3. Abre Forja SX2 una vez y ciérralo. Así crea su carpeta `/data/ForjaSX2/`.

### Actualizar a una compilación nueva
- Desde la compilación 31, cada PKG trae su número de versión (la 31 es `01.31`, la 32 es `01.32`). La nueva debería
  instalarse **encima** de la vieja con el mismo Instalador de paquetes, sin borrar nada. Si la PS4 dice que ya está
  instalada, borra la app vieja y vuelve a instalar: tus juegos, ajustes y perfiles de `/data/ForjaSX2/` no se borran.
- **Actualizador dentro de la app:** cuando salga una compilación más nueva que la tuya **en tu canal**, la biblioteca lo
  pregunta una vez (**Descargar** / **Ahora no**); **OPTIONS** lo vuelve a preguntar. Baja el PKG a
  `/data/pkg/ForjaSX2-Emulador-v<versión>-<compilación>.pkg` (por ejemplo `ForjaSX2-Emulador-v1.03-58.pkg`; hasta la 57 se
  llamaba `ForjaSX2-compilacion-N.pkg`), lo comprueba con el `SHA256SUMS.txt` de la versión y, si no coincide, lo borra.
  Arriba a la derecha se ve el avance. Cuando diga "lista en /data/pkg", cierra Forja y en GoldHEN abre el
  **Package Installer**: el PKG aparece ahí.
- **Dos canales de actualización:**
  - **Estable (el normal, para todos):** solo avisa de las compilaciones que ya probé en mi PS4 Pro y aprobé. En
    [Releases](https://github.com/josephguerra562-ux/forja-sx2/releases) son las que **no** dicen "Pre-release"; la
    más nueva dice "Latest". Mientras no haya ninguna aprobada, este canal no avisa de nada.
  - **De pruebas:** avisa de **cada** compilación apenas sale de GitHub, aunque nadie la haya probado todavía. Puede
    venir rota. Para entrar, crea el archivo vacío `/data/ForjaSX2/canal-pruebas` (sección 6); para volver al estable,
    bórralo. Se lee al abrir la app.
  - En `logs/`, la línea `Release check: channel=estable` (o `channel=pruebas`) dice en qué canal estás.
  - La 31 todavía avisa de todas las compilaciones. Los canales empiezan en la compilación siguiente.
- **Cómo apruebo una compilación:** en GitHub, Actions > **Aprobar compilación** > Run workflow, y el número. Eso le
  quita la marca de pre-release y desde ese momento el canal estable la ofrece.

**Si tienes PS4 Pro:** activa Ajustes > Sistema > **Modo Boost**. El CPU sube de 1,6 a ~2,1 GHz (+33 %). Como el emulador está limitado por el CPU, es la mejora más grande que existe y no cuesta nada.

## 2. Carpetas en la PS4 (`/data/ForjaSX2/`)
| Carpeta | Qué va ahí |
|---|---|
| `bios/` | BIOS de PS2 (`.bin` + `.mec` + `.nvm`), de la misma región que el juego. También la encuentra en una USB, en `bios/` |
| `roms/` | Juegos: **.iso, .bin, .chd, .cso, .zso, .gz** (las comprimidas ocupan menos) |
| `covers/` | Portadas: mismo nombre que el juego + `.jpg` o `.png` (opcional) |
| `gamesettings/` | Ajustes POR JUEGO (sección 4) |
| `patches/` | Parches `.pnach` por juego (sección 5) |
| `logs/` | Registros: bajarlos por FTP cuando algo falle |
| `logs/sesiones/` | Desde la 31: **las últimas 10 sesiones de juego**, una carpeta por sesión (`FECHA-HORA_SERIAL`, hora UTC). Una prueba ya no borra la anterior |
| `sstates/` | Los estados guardados con L3+R3 (sección 3) |

Los archivos se pasan por FTP (GoldHEN, puerto 2121, con FileZilla) o con PS4 Xplorer desde la USB.

## 3. Controles
- **Biblioteca:** L1 y R1 = cambiar de sección, X = jugar, Cuadrado = favorito, Triángulo = actualizar, Círculo = salir.
- **En el juego:** OPTIONS = Start, clic en el touchpad = Select, **L3+R3 = menú del emulador**. Desde la 53, en
  Ajustes > **Botón del menú del emulador** eliges L3+R3, la **mitad derecha del panel táctil** (la mitad izquierda sigue
  siendo el Select de la PS2, que algunos juegos usan) o los dos.
- **Dos jugadores (desde la 43):** prende el segundo control. La PS4 pregunta "¿Quién usa este control?": elige otro
  usuario o **Usuario nuevo > Jugar**, que es el usuario temporal de la PS4 y no queda guardado. En un segundo Forja lo
  conecta al puerto 2 de la PS2, sin tocar nada más. Si ese usuario cierra sesión, el puerto 2 queda libre para el siguiente.
  El menú L3+R3 lo maneja solo el jugador 1.
- **Tres o cuatro jugadores en la misma PS4 (en prueba, desde la 1.14):** en los juegos que lo permiten, prende todos los controles
  **antes** de abrir el juego, cada uno con su usuario; Forja conecta el multitap sola. Si los prendes después, usa L3+R3 > Partida >
  Reiniciar juego. Ahí mismo, **Jugadores en esta PS4** lo fija a mano.
- **Cambiar los botones (desde la 1.15):** L3+R3 > Partida > **Botones del mando**. Arriba y Abajo eligen un botón de tu mando, e Izquierda y Derecha
  lo que hace en el juego: por ejemplo, que X sea Círculo. El botón que hacía eso toma su lugar, así que ninguno se queda sin función. Cuadrado los
  devuelve todos. Se guarda para cada juego y vale para todos los mandos de esa PS4. No cambia los menús de Forja.
- **Cruceta y palanca izquierda (desde la 1.16):** L3+R3 > Partida. La cruceta hace de palanca izquierda y al revés, en ese juego o en todos.
- **Vibración del mando (desde la 1.16):** L3+R3 > Partida, en No, 50, 100 o 150 %, para ese juego; para todos, en Ajustes del emulador. De fábrica, 100 %. El mando vibra
  solo cuando el juego lo pide: si no vibra, mira que la vibración esté prendida en las opciones del juego y en los ajustes de mandos de la PS4. `vm-vibracion-no` la apaga.
- **Cronómetro de speedrun (desde la 1.16):** L3+R3 > Partida > **Cronómetro**, en No, Sí o Modo speedrun, para ese juego. Sale arriba a la derecha; si ahí
    tapa algo del juego, **Lugar del cronómetro** lo lleva a otra esquina.
  - **Botones:** con **R3 apretado**, derecha empieza y marca un tramo, arriba termina, izquierda deshace el último tramo (o el final, y sigue corriendo) y abajo un segundo
    reinicia. En un juego de varios discos sigue corriendo al cambiarlos. En **Botones del cronómetro** se cambian por **L3** con X, triángulo, cuadrado y círculo. Esos botones no le llegan al juego mientras R3 o L3 estén apretados; R3 o L3, sí.
  - **Dos tiempos:** el grande es el **tiempo real**: no se detiene con el menú, con las cargas ni si el juego va lento. El **tiempo de la PS2** cuenta los refrescos del juego: lo
    que tardaría a velocidad completa. No es el reloj del propio juego ni descuenta las cargas.
  - **Tu mejor marca** se guarda al terminar, con sus tramos, en la carpeta `crono/`. La del Modo speedrun va aparte, y una partida con un estado cargado o con trucos nunca reemplaza a una limpia. Verde es que vas por delante, rojo por detrás y dorado tu mejor tramo. X dos veces en **Mejor marca** la borra.
  - **Modo speedrun:** el juego va como en una PS2: CPU al 100 %, el disco a su velocidad, sin trucos ni parches, sin saltar ni crear cuadros y sin cargar estados. En un juego pesado puede
    ir más lento que con tus ajustes. Ciérralo y ábrelo de nuevo después de ponerlo. En pantalla quedan la versión, la consola, los FPS, la velocidad con la más baja, y en rojo lo que
    quitaría validez.
  - **Antes de enviar una partida** pregunta a los moderadores de ese juego: cada tabla tiene sus reglas, algunas no aceptan emuladores y casi todas miden con el video.
- **Paquetes de texturas (desde la 1.16):** L3+R3 > Imagen. Usa los paquetes de PCSX2 en ese juego; la fila dice en qué carpeta van y cuántas texturas sirven. Viene apagado, y si no caben en la memoria el juego sigue con las suyas.
- **El menú L3+R3 va por secciones** (como el menú rápido de Dolphin): Partida, Imagen, Rendimiento, Extras, En línea, Reportes y Sistema. **L1 y R1** cambian de sección,
  Arriba/Abajo eligen dentro de ella e Izq./Der. cambian el valor:
  - **Partida:** volver al juego, guardar estado, cargar estado, reiniciar el juego y **cambiar disco** (desde la 44, para
    juegos de varios discos: ponlos en roms/ como "Juego (Disco 1).iso", "Juego (Disco 2).iso"; ←/→ elige y X lo cambia
    cuando el juego lo pida).
  - **Imagen:** resolución interna, relación de aspecto, **brillo** (desde la 1.15: 100 % es el del juego y se guarda para cada juego), **nitidez**
    (desde la 44), generación de cuadros, contador de FPS y, desde la 1.16, **Filtro de pantalla** (los de PCSX2 y Tele suave).
    **Nitidez:** Suave (como antes), Nítida (bilineal nítido, sin costo), CAS y CAS fuerte (el realce de AMD, de la familia
    del FSR que usa Dolphin para PS4; cuesta muy poco) y Píxeles (sin filtro, estilo retro). Se guarda por juego.
  - **Partida** (desde la 58 también; Avance rápido estuvo aquí hasta la 101, lo reemplaza Límite de velocidad):
    en Guardar/Cargar estado, **la fecha y la hora** en que se guardó cada
    ranura.
  - **Rendimiento:** velocidad del CPU de la PS2, **CPU automático**, modo video, núcleos, **Saltar cuadros** (de vuelta
    aquí desde la 75), **Límite de velocidad** y **Modo seguro** (si un juego falla, prueba Parcial y después Total).
    - **60 FPS donde quepa** (desde la 1.10): en los juegos que se limitan solos a 30 cuadros (Bully, GTA San Andreas y, desde la 1.14, Battlefield 2), los deja pasar de 30 cuando
      la consola tiene margen, sin cambiar la velocidad del juego. Viene en Sí; la fila solo sale en esos juegos.
      Desde la 1.11 se prende sola en cualquier edición de esos dos, tenga perfil o no.
    - **FPU exacto:** solo sale en los juegos cuya ficha de PCSX2 lo pide. Cuesta velocidad. En Bully viene en No: si una misión no se deja completar,
      ponlo en Sí, pásala y vuelve a No.
  - **Extras** (se llamaba Parches; desde la 44 trae más; desde la 83,
    **Público por software**, que en la 82 estaba en Rendimiento: ver más abajo):
    - **Parche:** los parches de ese juego, uno por uno. ←/→ elige, **X** lo pone o lo quita y se guarda para ese juego.
      Algunos piden reiniciar el juego para quitarse del todo.
      **Huellas de Forja** (desde la 55): al final de la lista pueden aparecer parches propios de Forja, marcados "(Forja)".
      Son efectos que Forja reconoce **por cómo se dibujan** (tipo de textura, mezcla, figura, dónde se dibujan), no por
      direcciones de memoria, así que sirven con cualquier copia o región del juego y con cualquier otro juego que dibuje
      igual. Forja mide cada huella mientras juegas y la ofrece en el juego donde aparece (o en los juegos que la huella
      nombra). Vienen apagadas: tú las prendes. Las huellas están en `huellas.ini` y llegan por el centro de ajustes, así
      que se pueden agregar nuevas sin otro PKG. La primera es **"Menos efectos: sombreado de personajes"**: en los Dragon
      Ball Z Budokai Tenkaichi 2, 3 y el 4 (mod) quita la capa de sombras y brillos de la ropa y los personajes; se ve con
      menos detalle, pero en las peleas del Tenkaichi 4 la velocidad pasó de ~45 % a ~85 % (de 13 a 25-30 cuadros por segundo).
      Desde la 56 hay otra, **"Menos efectos: pasadas de pantalla (experimental)"**: brillos y desenfoques que un juego
      dibuja en imágenes aparte; solo aparece donde pesa mucho. Y el parche automático del **motor Alchemy** (el de Crash
      Nitro Kart) sirve también con los juegos de ese motor que ya fijan su propio límite: 30 a 60 FPS (25 a 50 en PAL).
    - **Trucos:** en "Trucos" eliges el grupo y en la fila de abajo el truco. Hay tres clases:
      - **De botones, los que ya trae el juego.** Por ahora, **GTA San Andreas** (84 trucos en 8 grupos). Con X se cierra el menú y Forja
        aprieta los botones por ti en unos 2 segundos: no los toques hasta que salga el aviso del juego. Si el truco se queda puesto,
        elígelo otra vez para quitarlo. Mejor a pie y sin moverte: los botones del código también mueven al personaje.
      - **De memoria, para más de 500 juegos:** "Bajar los trucos de este juego" los busca en la
        [colección de xs1l3n7x](https://github.com/xs1l3n7x/pcsx2_cheats_collection) y los deja en la lista, todos en No y con sus nombres en
        inglés. Forja no los trae dentro: los baja tu consola cuando lo pides. Con X se prende o se apaga cada uno. Van por partes de 40, y en
        "Puestos ahora" están los prendidos. Casi todos son de ediciones americanas, y cada truco es de una edición exacta del juego. Son de aficionados y no
        los hemos probado: si uno cuelga el juego, apágalo.
      - **Los tuyos:** "Escribir un truco tuyo" abre el teclado dos veces, para el nombre y para el código. De botones, `R1 R2 L1 X U D L R`
        (U D L R son arriba, abajo, izquierda y derecha; X O S T, equis, círculo, cuadrado y triángulo). De memoria, sin cifrar (RAW), `2034ABCD 0000270F`, hasta 11
        líneas seguidas. En el teclado termina con R2. Cuadrado sobre un truco tuyo lo borra.

      Desde la 1.16 también hacen efecto los que cambian el código del juego, que antes salían en Sí y no hacían nada. Si los bajaste con una versión anterior, usa
      **Bajar otra vez los trucos de este juego**. Algunos se quedan en tu partida: guarda antes en otra ranura. También sirve un archivo como los de PCSX2 en
      `/data/ForjaSX2/cheats/<SERIAL>_<CRC>.pnach` (el menú te dice el nombre exacto).
    - **Texturas HD:** No / Sí / Sí, precargadas. El pack va por FTP en `/data/ForjaSX2/textures/<SERIAL>/replacements`
      (como en PCSX2). Precargar evita tirones pero usa más memoria: con packs enormes, mejor "Sí".
    - **Ajustes recomendados:** de dónde vienen los ajustes de fábrica de ese juego: del centro de ajustes (GitHub, con
      su fecha), del PKG, o ninguno. **X** los busca otra vez. Al empezar cada juego Forja baja de su GitHub el perfil y
      los parches recomendados de ese juego (desde la 54, cada vez que empieza el juego; antes, una vez al día), así las mejoras
      llegan sin un PKG nuevo. Lo que llega se usa desde la siguiente vez que abras ese juego. `vm-sin-centro` lo apaga.
      Desde la 1.06 cada versión baja sus propios ajustes: la versión publicada, los de su rama `centro-v1.06` (o los
      que traía su compilación, si esa rama todavía no existe); el canal de pruebas, los más nuevos.
      Son los mismos que trae el PKG de esa versión: **X** no pone otros mejores ni peores, lo que hace es quitar los tuyos de ese juego
      (quedan en una copia). Solo se quedan la resolución, el formato, los botones, el brillo, la vibración y el cronómetro. Si te iba
      mejor como lo tenías, desde la 1.16 **Cuadrado** en esa fila trae de vuelta tus ajustes, y otra vez Cuadrado, los recomendados.
  - **«No tocar» ya no está** (desde la 1.10). Eran experimentos y filtros para medir los juegos; quien dejaba un filtro prendido veía personajes o
    efectos que faltaban. Las mejoras que tenía van prendidas de fábrica en todos los juegos, y al abrir cada juego por primera vez con la 1.10 se quita de
    tus ajustes lo que hubiera quedado puesto ahí. Tus otros ajustes (resolución, CPU, parches...) no se tocan.
  - **Reportes** (desde la 86; hasta la 85 estaba en Sistema): **Reportar este
    juego** (desde la 77), **Qué falló** y, desde la 86, **Comentario**: X abre el teclado de la PS4 para escribir qué pasó y
    dónde (200 letras); Cuadrado lo borra; se manda con el próximo reporte, en el archivo y en la línea del canal. **En la 86
    el teclado no abría** (la PS4 no le dejaba cargarlo desde esa carpeta); desde la 87 se carga como lo hacen las apps de la
    PS4, y además **Izquierda/Derecha elige una frase lista** ("Se ve pixelado", "La imagen parpadea", "Da tirones"...), que
    sirve aunque el teclado no abra. Desde la 87 el reporte también dice si la consola es una **Pro** aunque no tenga el Modo
    Boost (antes solo se sabía con el Modo Boost). **Desde la 88:** en el teclado de la PS4, **R2 (o su tecla "Listo")
    guarda** lo escrito; si se cierra con Círculo, Forja igual se queda con lo escrito si el sistema lo dejó. Y una fila
    nueva, **Dónde se ve**, elige con Izquierda/Derecha en qué parte o en qué momento se ve lo que falla (en los personajes,
    en el fondo, en el público, en los textos o menús, en las luces y sombras, en toda la pantalla, al empezar o terminar
    una pelea o canción, en los videos): lo que solo ve el jugador, sin escribir. Va con el reporte. Mientras se
    manda, la fila cuenta los segundos (suele tardar ~5-10 s; con internet lento, hasta un minuto). Si no llega (sin internet,
    o se cerró el juego mientras se mandaba), queda pendiente y **se vuelve a mandar solo al abrir otro juego**.
  - **Sistema:** restablecer los ajustes del juego, volver a la biblioteca y salir.
    En "Reportar este juego" eliges con Izquierda/Derecha cómo te va (desde la 79: Pésimo, Mal, Regular, Bien, Perfecto)
    y X lo manda al canal de reportes del Discord de Forja: el resumen de la partida, los ajustes del juego, los medidores
    de los últimos minutos y el `crash.log` si hay. **Nada de tu cuenta de PSN.** Te da un número (por ejemplo `F-3A2C`)
    para mencionarlo en el Discord. Si no hay internet, el reporte queda en `/data/ForjaSX2/reportes/`. Uno por minuto.
    **Desde la 85 el reporte lleva también el registro completo de la partida**, comprimido (un segundo archivo,
    `..._registro.log.gz`, de ~50-150 KB): cómo arrancó el juego, sus arreglos y parches y todos sus medidores, no solo los
    de los últimos 2 minutos.
    Desde la 80, debajo está **Qué falló** (desde la 82, **X ahí también lo manda**) (Nada en especial, Va lento, Fallos de imagen, Fallos de sonido, Los controles,
    Se cuelga o se cierra): se manda con el reporte, junto con lo que midieron los medidores. La velocidad la miden ellos;
    la imagen, el sonido y los controles solo los ves tú.
- **Todo lo que cambies en L3+R3 se guarda solo para ese juego** (como las propiedades por juego de Dolphin), menos el
  contador de FPS. Se aplica al instante:
  - **Resolución interna** y **relación de aspecto**. Desde la 1.12, hasta 4x está en todas las consolas (3x desde la 1.11; en una PS4 normal o Slim no lo hemos
    probado) y la resolución cede: si la gráfica está llena y el juego se frena, baja un paso sola hasta que cierres el juego, nunca a menos de 2x. El menú lo avisa ("bajó sola
    desde 3x"), lo que elegiste queda guardado y, si la subes a mano, se respeta.
  - **Velocidad del CPU de la PS2:** de 27 % a 130 %, y desde la 1.16 también 150, 180, 200 y 300 % solo por juego (en una PS4 normal o Slim puede ir más lento). De fábrica, **100 %** en todos los juegos. Menos % = menos trabajo para la PS4, pero el
    juego puede perder cuadros o ir en cámara lenta. Déjala como viene salvo que un juego no llegue a su velocidad. En Bully y GTA San Andreas, desde
    la 1.10, Forja la sube sola donde la consola puede; desde la 1.11, también en los juegos sin perfil a los que les falta, si así dan más cuadros.
  - **CPU automático** (desde la 35): No / Hasta 75 % / Hasta 60 % / Hasta 50 % (desde la 36 también hasta 36, 31 y 27 %,
    experimental). Si el juego va por debajo del 92 % unos 3 segundos, baja un paso el CPU de la PS2 (desde la 87, si va
    muy lento, **baja varios pasos de una vez**, hasta 4: un juego que la base de datos pone al 300 % y va al 13 % ya no da
    11 tirones para llegar). Cuando hay margen otra vez, vuelve a subir. Cada cambio da un tironcito, así que hay como
    mucho uno cada 6 s. La fila dice a qué velocidad
    va **ahora**. En los juegos medidos en una Pro viene apagado, porque su perfil ya los lleva a velocidad completa.
    Desde la 45, un juego sin ajuste propio usa el de la pestaña Ajustes (de fábrica, "Hasta 31 %"): si le subes el CPU y se
    pone lento en una escena pesada, baja solo, como mucho hasta ese límite. Solo **baja**: si el CPU de la PS2 del juego ya
    está igual o más bajo que el límite, no tiene nada que hacer, y desde la 76 la fila lo dice ("No actúa…").
  - **Modo video:** No / **Auto** / 100 % / 75 % / 60 % / 50 % / 36 %. Es el CPU de la PS2 durante las cinemáticas.
    Desde la 87, si los videos van y vienen (menús con video de fondo, como los de FIFA Street 2), espera 12 s en vez de 4
    antes de apagarse: así no se prende y se apaga a cada rato, que era un tirón cada vez.
    **Auto** busca solo el punto justo de cada video: desde la 51 mide cuántos cuadros salen, prueba un paso más arriba
    (y si no mejora, uno más abajo) y se queda con el que da más cuadros, entre 31 y 100 %. Vuelve a medir cada 40 s y
    recuerda dónde quedó para el siguiente video del juego. **Desde la 1.14** arranca con la CPU casi entera (60 % en una PS4 normal
    o Slim), sin tirones, baja solo si el video va lento y se la devuelve al juego un segundo después de la última imagen. Si sabes que
    tu juego va mejor con un valor, déjalo fijo. Con 100 % o 75 % fijos todo el video puede ir más lento si la PS4 no da
    abasto: en Tales of the Abyss, al 100 % salían 14 cuadros por segundo y al 60 %, 23. God of War II lo trae de fábrica. Desde la 48 también lo **sube**: con el
    juego al 27 %, los videos de God of War II se decodificaban con muy poco CPU y salían a 17-21 cuadros en vez de 25.
    **Desde la 76 también baja cuando le sobran imágenes:** si el video saca un 30 % más de las que necesita y va bajo el
    95 % de velocidad, prueba un paso abajo y se queda si no pierde imágenes y va 4 puntos más rápido (Resident Evil 4 sacaba
    el doble al 50 % y su video iba al 85 %).
  - **Público por software** (desde la 82, solo en los Guitar Hero; en **Extras** desde la 83): todos los cuadros / 1 de
    cada 2 / 4 / 8. La base de datos de PCSX2 hace que estos juegos dibujen el público **con la CPU** y no con la gráfica,
    porque la gráfica lo dibuja roto. En la PS4 eso era lo que más frenaba a Guitar Hero III (~70 % del GS). Con "1 de cada
    N", el público se dibuja en uno de cada N cuadros y en los demás queda el anterior: con la CPU de la PS2 al 31 %, las
    canciones van al 40 % con todos, 56 % con 1 de 2, 73 % con 1 de 4 y 86 % con 1 de 8. **En la 82 se pixelaba**: el
    juego también dibuja con la gráfica en esas imágenes cada cuadro, y quedaban a medias. Desde la 83, en los cuadros sin
    público esos dibujos tampoco se hacen, y queda entero el público anterior. Sin elegir nada va en **1 de cada 2**;
    Guitar Hero III viene de fábrica en **1 de cada 8** desde la 83 (en la 82, 1 de cada 4). Con 1 de 8, el cuadro que
    dibuja el público costaba ~55 ms y los demás ~20: un tirón cada 8 cuadros cuando la cámara mira al público. **Desde la
    84 el público se dibuja con 3 núcleos de la PS4** en vez de uno (los que no usan el EE, el VU1 ni el sonido): cada
    pasada cuesta menos y el tirón es más chico. **En la 83-85 las notas de la guitarra se volvían transparentes** con
    "1 de cada N": el juego usa la misma dirección de memoria como imagen chica del público y como parte de una imagen ancha
    donde arma la guitarra, y en los cuadros sin público se saltaban también los dibujos de la guitarra. Desde la 86 cada
    imagen del público se reconoce por su dirección **y su ancho**, y la guitarra no se toca. **En la 86 el público volvió a
    pixelarse** (puntos azules y morados): en los cuadros sin público, el juego manda sus figuritas del público a la misma
    memoria donde guarda el público ya armado, y la gráfica las leía como si fueran el público. **Desde la 87 se guarda una
    copia del público armado** y en los cuadros sin público se vuelve a poner justo antes de que la gráfica lo lea. Desde la
    87, además, los dibujos por software chiquitos (64x64, como los de Dragon Ball) los hace el hilo del GS solo, sin
    esperar a los otros núcleos: esa espera costaba más que el dibujo. **Desde la 88 el público también va 1 de cada 16
    y 1 de cada 32** (se mueve menos, pero hay menos tirones), y el registro dice cuánto cuesta cada tipo de cuadro (con el
    público dibujado, sin dibujarlo y sin público), para buscar lo que todavía lo frena. **En la 88, con 1 de 32 el público
    se pixelaba otra vez**: el juego arma su público en dos o tres cuadros seguidos (las figuritas en uno, la copia y el
    desenfoque en otro, la lectura de la gráfica en otro), y Forja decidía "dibujar o no" por cuadro, así que partía la
    secuencia. **Desde la 89 decide por secuencia del público**: toda entera se dibuja o se deja afuera, y la copia siempre
    está.
    **En la 89 los personajes del público seguían pixelados**: el juego arma el público en dos partes por cuadro (primero
    los personajes, que la gráfica lee como textura de 8 bits; después el fondo del público, que lee en 32 bits), y solo se
    reponía la copia de las lecturas de 32 bits. **Desde la 90**, cada N cuadros se dibujan las dos partes seguidas, se
    guarda una foto de todo lo que arma el software (en cualquier formato que se lea) y se repone en cada lectura que la tomó.
    **En la 90 todavía quedaba ~1 personaje de cada 4 pixelado** (más en 1 de 32): la foto se reponía solo en la lectura
    exacta que la tomó, y los personajes que lee la gráfica cambian con la cámara. **Desde la 91** se repone en la primera
    lectura que caiga en esa zona, cualquiera sea, eligiendo la foto de los personajes (8 bits) o la del fondo (32 bits).
    Además guarda la foto del desenfoque justo antes de que la otra secuencia lo pise, y si falta una foto dibuja el
    público enseguida en vez de esperar N cuadros. Probado en la PC (`herramientas/simulaciones/simular_publico_gh.py`,
    calibrado contra los contadores de la 90 en la PS4): en 1 de 2 a 1 de 32 queda a lo mucho **un cuadro** con puntos,
    cuando aparecen personajes que no se veían en el cuadro dibujado; la 90 dejaba ~21 % de las lecturas mal.
    **La 91 se ponía lenta y los personajes parpadeaban**: su regla "si falta una foto, dibujar enseguida" se disparaba
    sin parar, porque el juego arma el público en **tres** secuencias por cuadro en esas escenas y la tercera (que lee solo
    el desenfoque) nunca quedaba en la ventana. **Desde la 92** esa regla no existe; cada secuencia se reconoce por su
    **firma** (dónde y en qué formato la gráfica lee primero lo armado), la ventana sigue hasta dar una vuelta completa, y
    las fotos son solo de las páginas que el software escribió. Además, una vez por minuto el registro guarda tres cuadros
    completos del público (`Crowd trace`: cada dibujo con su tamaño y cada envío del EE), para arreglar lo que quede con
    datos exactos.
    **En la 92 (prueba 93) seguía muy pixelado**, y el rastro mostró por qué. El juego arma el público en **una** secuencia
    por cuadro: las figuritas en cuatro búferes chicos, **una copia de 256x512 en 02bc0** que la gráfica lee como cuatro
    tiras de 32 bits, y después el EE manda encima las texturas del escenario. Lo que se tomaba por "personajes de 8 bits"
    y por "tres secuencias" eran esas texturas del escenario: **la explicación de la 89 a la 92 estaba equivocada**. Y la
    92 calculaba las páginas con el rectángulo del dibujo **anterior** (el emulador todavía no calculó el del dibujo en ese
    punto): la foto guardaba 28 de las 64 páginas de la copia, y en los cuadros sin público dos de las cuatro tiras
    mostraban las figuritas del EE como colores. **Desde la 94**: el rectángulo de cada dibujo es el suyo; solo cuenta como
    público una lectura en el formato que escribió el software (32 bits); lo que el EE escribe encima deja de ser público;
    en los tramos en que el juego no redibuja las figuritas (la 93 tuvo uno de 33 s al 57 %) el público también se deja
    afuera; la ventana dibuja solo lo necesario (1 de cada N secuencias, no 2 o más); y la foto dura toda la canción.
    Probado en la PC repitiendo los cuadros reales del rastro (`herramientas/simulaciones/simular_publico_gh_rastro.py`):
    la 92 deja mal el 43 % de las lecturas del público en 1 de 8 y el 62 % en 1 de 32 (lo que se ve en la PS4); la 94,
    ninguna. Queda una duda que el rastro de la 94 va a resolver: el tamaño real del desenfoque (si pisa una textura del
    escenario en 03b60, cosa que pasa igual desde la 83).
    **En la 94 seguía pixelado "en ciertos ángulos, la mayor parte"** (reportes F-6281 y F-84ED). La foto ya tenía sus 64
    páginas, pero muchas veces era **vieja** (de 600 a 1600 cuadros, hasta medio minuto): la ventana solo la tomaba en una
    lectura que reconociera como del público, y el **brillo** que la gráfica dibuja en `02dc0` también contaba como público.
    **Desde la 95 cambia la idea**, y es más simple: en un cuadro sin público solo se saltan las figuritas (lo caro); la
    copia no se dibuja sino que **se pone la foto en el mismo momento en que el juego la haría**, y todo lo demás
    (desenfoque, brillo, texturas del EE, la gráfica) pasa exactamente igual que en PCSX2. La foto se toma **justo después
    de cada copia dibujada**, así que nunca es más vieja que la ventana; si lo es (después de un tramo sin figuritas), el
    público se dibuja. Probado con los cuadros reales de la 94
    (`herramientas/simulaciones/simular_publico_gh_copia.py`): en 1 de 2, 8 y 32, **0** lecturas del público con puntos o
    viejas y **0** errores en el escenario o el brillo (la 94: hasta 0,9 % y 231 lecturas del escenario mal).
    **La 95 fue muy lenta (51-56 %)** y en 1 de 8 y 1 de 32 todavía se veía pixelado ("en el fondo o el escenario"); **en
    "todos los cuadros" se vio bien** ("Nada en especial"). Lo lento: antes de cada dibujo del público, PCSX2 borra su
    zona de profundidad con el rectángulo del dibujo **anterior** (casi toda la pantalla), y como esos búferes son
    angostos ese borrado va **píxel por píxel**: ~25 por cuadro, ~4 millones de píxeles, **~15 ms de los ~20 que cuesta
    el público** (la 95 los hacía también en los cuadros sin público). **Desde la 96** ese borrado se hace por bloques de
    8x8: los mismos píxeles con los mismos valores, de a 256 bytes. Las 4 primeras veces de cada partida se hace de las
    dos formas, se comparan los 4 MB de memoria byte por byte y el registro dice si quedó igual ("Crowd clear check");
    si alguna vez difiere, vuelve el de PCSX2. Esto acelera también "todos los cuadros".
    **Desde la 97** esa comparación se hace sobre un patrón: sobre la memoria real, que ya estaba en cero, no probaba nada.
    Con el marcador `/data/ForjaSX2/fotos-publico` guarda hasta 20 fotos por partida en `snaps/`, para diagnosticar la imagen.
  - **Saltar cuadros (GS)** (desde la 47; en Rendimiento desde la 75, ya sin "experimental"): No / Auto / 1 de 2 / desde
    la 86 **1 de 2 rápido** (abajo; en la 82-85 ese lugar era "1 de 2 sin guardián"). Para juegos en los que el GS de la PS4 no da
    abasto (Dragon Ball Z Budokai Tenkaichi 4: ~2.100 dibujos por cuadro en las peleas, 48 % de velocidad). El GS dibuja
    1 de cada 2 cuadros del juego y la tele sigue mostrando el último dibujado: el juego, su música y sus movimientos van
    a su velocidad, con la mitad de cuadros en pantalla. **Auto** (desde la 1.06) lo prende solo cuando el GS es el que
    frena unos 6 s (velocidad bajo 95 % con el GS al 80 % o más y el EE y el VU1 al 75 % o menos), sube de a un paso,
    baja cuando sobra o cuando el que frena es el EE o el VU1, y **no arranca mientras la generación de cuadros está
    generando**: las dos se estorban. Desde la 76 solo la espera si de verdad genera: prendida pero sin generar (un juego a
    50 cuadros en una tele de 60 Hz con "Sí", o en una pausa por lenta) ya no la frena; y si la generación de cuadros se
    apagó sola por lenta (desde la 76, a la segunda vez), el Auto trabaja como siempre. **Desde la 76, si en ~15 s prendido
    no salta ni un cuadro** (el juego dibuja su imagen aparte y la copia a la pantalla, como Shadow of the Colossus o God
    of War II), se apaga solo para ese juego y la fila lo dice. **Guardián** (desde la 1.06, en
    Auto y en "1 de 2"): los cuadros saltados tienen que quedar ocultos en la tele. Los revisa de a 3, un momento después
    (Dragon Ball muestra cada cuadro un cuadro más tarde); si la tele no los ocultó (una pantalla de victoria, un menú, el
    inicio de una pelea), Saltar cuadros se pausa 2 s, después 8 s y después 30 s. Después de una
    carga espera un segundo de escena pesada antes de saltar. Solo funciona en juegos que anuncian cada cuadro con los
    registros de pantalla, como Dragon Ball; en los demás dibuja todo. Puede dejar algún efecto a medias en juegos que
    dibujan algo en una imagen aparte y lo reusan: si pasa, ponlo en No. **"1 de 2" salta siempre**, aunque el GS no lo
    necesite: casi siempre conviene más Auto, que solo salta cuando hace falta. **En God of War II, mejor en No** (su
    perfil ya lo trae así): el que frena es el VU1, y además no salta ningún cuadro porque arma su imagen de otra forma.
    **Dragon Ball Z Budokai Tenkaichi 4 lo trae en Auto de fábrica desde la 75** (en la 73: 100 % de velocidad a 30
    cuadros en las peleas). **"1 de 2 sin guardián"** (82-85; desde la 86 es "1 de 2 rápido", abajo) saltaba igual, pero sin las pausas del guardián (sí
    espera el segundo de escena pesada después de una carga). Es para los juegos donde el guardián frena de más: en
    Dragon Ball a dos jugadores tuvo "1 de 2" en pausa casi todo el tiempo (52-65 % de velocidad) y, en los ratos que lo
    soltó, fue al 78-89 %. Si algo parpadea, vuelve a "1 de 2". **Desde la 84 el guardián es más listo:** una carga
    termina su pausa (la pelea que viene después arranca saltando cuadros; antes una pausa de 30 s se comía su primer medio
    minuto), y con **dos mandos** sus pausas son de 2, 8 y 15 s en vez de 2, 8 y 30. El menú de pausa y el mensaje de
    derrota siguen protegidos. En Dragon Ball a dos, con la 84 conviene volver a **"1 de 2"** (con guardián). **Desde la
    85, después de una carga espera ~3 s de escena pesada** antes de saltar (antes ~1 s): las palabras del inicio de la
    pelea ya no parpadean, con o sin guardián. **Desde la 86, "1 de 2 sin guardián" pasa a ser "1 de 2 rápido"**: con
    guardián, pero con sus pausas cortas (2, 8 y 15 s) con uno o dos mandos. Sin guardián, el menú de pausa y las palabras
    del inicio y del fin de la pelea parpadeaban. Quien lo tenía elegido pasa solo al nuevo. **Desde la 88 hay "2 de 3"**:
    dibuja 1 cuadro de cada 3 (con el guardián rápido), para las peleas pesadas donde ni 1 de 2 alcanza (Dragon Ball a dos:
    48-95 % con 1 de 2 en la 87). Va más rápido, pero la imagen va más a saltos. **En la 88 saltaba lo mismo que 1 de 2**
    (Dragon Ball muestra cada imagen un cuadro después, y el seguro que obliga a dibujar saltaba justo en el segundo
    cuadro); desde la 89 ese seguro espera tres imágenes escondidas en "2 de 3".
    **Desde la 90 hay "Al vuelo"**: salta un cuadro solo cuando el GS se atrasa (cuando ya tiene dos cuadros esperando), hasta
    dos seguidos. Con "2 de 3" Dragon Ball iba a velocidad completa pero mostraba ~5 imágenes nuevas por segundo (se veía
    lento); "Al vuelo" salta lo justo, así que muestra muchas más.
  - **Generación de cuadros:** No / Sí / **Fluida** (desde la 40) / **30 fijos** (desde la 1.13). "Sí" dobla un juego estable a 30. "Fluida" rellena con un
    cuadro generado cada refresco en que la tele repetiría el anterior: es para los juegos PAL (50 cuadros en una tele de
    60 Hz: sin esto, 1 de cada 5 se queda el doble) y para los que alternan entre dos velocidades, como God of War II al 27 %
    (su perfil trae "Sí"). Cuesta trabajo a la gráfica: mejor en 1x o 2x. Si el juego va lento, se pausa sola; si sin ella
    el juego va más rápido, se apaga sola para ese juego (desde la 1.06 a la tercera vez, desde la 76 a la segunda; para
    traerla de vuelta, ponla en No y otra vez en Sí). En los videos, "Sí" pasa a "Fluida" (desde la 65),
    salvo en los juegos PAL con la tele a 60 Hz (desde la 1.06): sus 25 imágenes por segundo no caen parejas y la imagen
    generada se notaba, así que esos videos se ven con sus propias imágenes, como sin la generación de cuadros.
    "30 fijos" deja el juego en 30 cuadros parejos y genera los otros 30 (25 y 25 en los europeos a 50 Hz): es para los juegos que saltan entre 35 y 55.
    Si el tuyo ya va a 50 o 60, se ve mejor en "No".
- **Salida a 50 Hz para juegos PAL (desde la 37):** la PS4 manda la imagen a 60 Hz, y un juego PAL hace 50 cuadros por
  segundo. 50 en 60 no reparte parejo: 1 de cada 5 cuadros queda el doble en pantalla y se nota un tironcito 10 veces por
  segundo. Forja le pide 50 Hz a la PS4 al empezar un juego PAL, pero una PS4 Pro probada lo rechaza
  (`0x80290016`, modo no soportado) y se queda a 60 sin que se note nada. Para eso está la generación de cuadros "Fluida".
  - **Si la tele se queda en negro:** espera unos segundos; si no vuelve, cierra la app con el botón PS. La próxima vez
    Forja queda sola a 60 Hz (escribe `/data/ForjaSX2/vm-sin-50hz`). Para volver a probar, borra ese archivo.
  - El registro lo cuenta en las líneas `Output rate:` y `VideoOut: the TV now at ... Hz`.
  - **Núcleos de la CPU:** Global / Normal / Plan B / Apoyo gráfico (el de fábrica). Ver la sección 7.
  - **Restablecer ajustes de este juego:** con X borra tus cambios de ese juego. Queda una copia `.bak`.
- **Estados guardados (desde la 31, EXPERIMENTAL):** las filas 2 a 4 del menú L3+R3.
  - **Guardar estado:** Izq./Der. eligen la ranura (1 a 5) y X guarda ahí el momento exacto del juego (tarda ~1 s).
  - **Cargar estado:** X vuelve a ese momento y el menú se cierra. Si la ranura está vacía, la fila lo dice.
  - **Reiniciar juego:** X empieza el juego de nuevo sin volver a la biblioteca. Lo que no hayas guardado se pierde.
  - Sirven para probar (repetir la misma pelea con otro ajuste, por ejemplo). Sigue guardando en la **memory card** del
    juego: un estado de una compilación puede no cargar en la siguiente.
- Cada fila dice de dónde sale su valor ahora: **global**, **perfil de fábrica** o **tu perfil**.

## 3b. Pestaña Ajustes (para todos los juegos)
En la biblioteca, menú lateral > **Ajustes**. Arriba/Abajo eligen, Izq./Der. cambian, X pasa al siguiente valor y Círculo vuelve al menú.
Se guarda al momento en `/data/ForjaSX2/ajustes.ini` y se aplica al iniciar el siguiente juego:
- **Ajustes de juegos:** velocidad del CPU de la PS2 (de fábrica 100 %), **CPU automático** (de fábrica "Hasta 31 %"), resolución (de fábrica la nativa,
  1x) y relación de aspecto.
- **Idioma del juego:** los juegos con varios idiomas (casi todos los PAL) toman el de la PS2, y con una BIOS americana salían en inglés. Pon el cursor sobre el juego,
  aprieta **OPTIONS** y elige **Idioma del juego** antes de abrirlo. En Ajustes de juegos está el general, para todos. Funciona con cualquier BIOS. Si no
  cambia, el juego trae un solo idioma o lo pregunta en su propio menú. Una partida rápida guardada antes puede seguir en el idioma anterior.
- **Ajustes del emulador:** idioma, saltar el logo, **botón del menú del emulador** (L3+R3, panel táctil derecho o los dos), contador de FPS y
  **sensibilidad de la palanca** (133 % por defecto, como el PCSX2 de PC; arregla que X caminara con la palanca a tope).

La generación de cuadros se elige por juego, en L3+R3 > Imagen.
Lo que se guarde para un juego en L3+R3 manda sobre esto.

## 3c. Tus discos de PS2: jugar y copiarlos a la PS4 (desde la 41)
- Mete el DVD de PS2 en la PS4 y ve a **Disco** en la biblioteca. La unidad de la PS4 lee DVD, no CD: los juegos de PS2
  en CD (los de disco azul) no se pueden usar.
- **X:** jugar desde el disco. **□:** copiarlo a la PS4. La copia va a `/data/ForjaSX2/roms/<juego> (<serial>).iso` y
  tarda según la unidad (un DVD de 4 GB, unos 15-30 min). Puedes seguir en la biblioteca mientras copia; la línea de abajo
  dice el porcentaje, la velocidad y lo que falta. **□ otra vez la cancela** y no deja nada a medias. No saques el disco
  mientras copia.
- **Desde la 1.16** el disco se detecta solo al meterlo. Si la copia se corta (sacaste el disco, se fue la luz o cerraste Forja), **□** la sigue desde donde quedó.
  Donde el disco está rayado, Forja salta esa parte y la vuelve a intentar al final. Falta probarlo con un DVD de verdad.
- **Con la copia hecha, el disco es la llave:** cada vez que lo metas, X en Disco abre la copia de la PS4, que carga más
  rápido y sin ruido de la unidad. La copia también sale en la Biblioteca como cualquier juego.
- Si un sector del disco no se puede leer (un rayón), va en ceros y el aviso final dice cuántos. El registro anota el
  CRC-32 de la copia (`Disc copy: done`), para compararlo con redump.org.
- Basado en la copia de discos de PS5SX2 (swordpdf, GPL-3.0).

## 3d. Importar una partida (en prueba, desde la 1.14)
Pestaña **Memoria o USB** > **Importar una partida**. Sirven `.max`, `.psu`, `.cbs`, `.sps`, `.xps`, `.psv` y memory cards enteras
(`.ps2`, `.mc2`, `.vmc`). Ponlas en una memoria USB o, por FTP, en `/data/ForjaSX2/partidas`. Si están en un `.zip` o `.rar`, ábrelo antes en la PC.
- **La partida tiene que ser de la misma región que tu juego** (el código, como SLUS-21678): la pantalla te dice de cuál es.
- Eliges la ranura 1 o 2. Antes de tocar la memory card, Forja guarda una copia. **Para volver atrás:** Importar una partida >
  **Copias de tu memory card**, elige la fecha y la partida que quieres de vuelta. Quedan las últimas 10 de cada ranura.

## 4. Perfiles por juego (como Dolphin)
Cada juego arma sus ajustes en tres capas. La de más abajo gana:
1. **Global:** la pestaña Ajustes y `nucleos.txt`.
2. **Perfil de fábrica:** viene dentro del PKG (`resources/perfiles/SERIAL.ini`), con lo que medimos en la consola. Hoy hay 93:
   - **Medidos en la PS4 para la 1.11:** Shadow of the Colossus (`SCES-53326`), Bully (`SLUS-21269`), GTA San Andreas (`SLUS-20946`), Dragon Ball Z
     Budokai Tenkaichi 4 (`SLUS-21978`), God of War II (`SCES-54206`), Resident Evil 4 (`SLES-53702`), Need for Speed Most Wanted (`SLES-53559`),
     Guitar Hero III (`SLES-54974`), Tales of the Abyss (`SLUS-21386`), Downhill Domination (`SLES-52202`) y Crash Nitro Kart (`SLES-51511`). Mortal Kombat
     Armageddon (`SLES-54156`) también está medido, y no necesita perfil. Cómo va cada uno está en [CAMBIOS_1.11.md](CAMBIOS_1.11.md).
   - **Otras ediciones de esos juegos (66):** hechos a partir de los medidos. **No se han probado**, y cada archivo lo dice arriba.
   - No copies valores viejos de esta guía o de un video (CPU al 27 %, 31 %...): lo que pongas a mano le gana al perfil. Para volver al de fábrica, L3+R3 >
     Sistema > Restablecer ajustes de este juego.
3. **Tu perfil:** `gamesettings/SERIAL_CRC.ini`. Lo escribe el menú L3+R3, y también se puede escribir a mano.

Lo que diga un perfil **también le gana a la base de datos de PCSX2 (GameIndex), clave por clave**. Ya no hace falta
`EnableGameFixes = false`, que apagaba todas sus correcciones de golpe. Sigue funcionando, si ya lo tenías.
Las correcciones gráficas del GameIndex (`gsHWFixes`) siguen aplicándose siempre.

Claves propias de Forja, en la sección `[Forja]`:
```ini
[Forja]
; Modo video: 1 = sí, 0 = no
VideoMode = 1
; CPU de la PS2 durante las cinemáticas: -3 (50 %), -2 (60 %), -1 (75 %), 0 (100 %)
VideoEECycleRate = -2
; Generación de cuadros: 1 = sí, 0 = no
FrameGen = 0
; Núcleos de este juego, con la misma forma que nucleos.txt en una línea ("global" = usar nucleos.txt)
Nucleos = EE=1 VU1=2 GS=3 AUDIO=5 AYUDANTES=4
; Saltar cuadros: 0 = no, 1 = Auto, 2 = 1 de 2
SaltarCuadros = 0
```
En un perfil de fábrica, `SaltarCuadrosConGuardian` (desde la 75) es el valor para las versiones con el guardián de
Saltar cuadros, y le gana a su `SaltarCuadros` (nunca a tu perfil). Las versiones anteriores a la 1.06 bajan los perfiles
de fábrica de main y solo leen `SaltarCuadros`: así Dragon Ball sigue en No para ellas, porque su Auto no tiene el guardián.

### Archivo de tu perfil (`gamesettings/`)
El nombre del archivo es `SERIAL_CRC.ini`. Para sacarlo de cualquier ISO:
```
python herramientas\crc_juego.py "ruta\del\juego.iso"
```
Mega Man X Command Mission (nuestras ISO):
- versión de 30 FPS: `SLUS-20903_0EA58EED.ini`
- versión de 60 FPS: `SLUS-20903_12E1728B.ini`

Ejemplo de contenido (son los nombres de ajustes del PCSX2 de PC; solo pon lo que quieras cambiar).
Los comentarios van **en su propia línea** empezando con `;`, nunca al final de un valor:
```ini
[EmuCore/Speedhacks]
; Ciclos del EE: -6 a 3 (-6 27 %, -5 31 %, -4 36 %, -3 50 %, -2 60 %, -1 75 %). Por defecto, el de la pestaña Ajustes
; (desde la 45, -6). 0 = 100 %, como una PS2 real.
; Negativo = menos trabajo para la PS4 (más FPS, pero el juego puede perder cuadros).
; Positivo = más trabajo (solo para juegos que van lentos "por dentro", p. ej. con parche de 60 FPS).
EECycleRate = 0
; 0 a 3. Sube la velocidad, pero el juego puede ir "en cámara lenta".
EECycleSkip = 0
; Cargas más rápidas.
fastCDVD = true
```
Lo que diga este archivo **manda sobre** los interruptores generales, solo para ese juego.

## 5. Parches (`patches/`)
Archivo `SERIAL_CRC.pnach` (mismo nombre que el .ini pero con `.pnach`), en formato de PCSX2.
Sirve para pantalla ancha, 60 FPS o trucos. **Desde la 42 se ponen y se quitan en L3+R3 > Extras**, sin editar archivos.

**Cómo sabe Forja que un parche es de tu juego:** por el serial del disco y el CRC del programa del juego, que van en el
nombre del archivo (`SCES-54206_44A8A22A`). Otra región u otra versión tiene otro CRC, así que no carga parches ajenos.

**Parches de la comunidad de PCSX2 (desde la 42):** al empezar un juego, Forja baja de
[github.com/PCSX2/pcsx2_patches](https://github.com/PCSX2/pcsx2_patches) el archivo de ese juego exacto a
`patches/<SERIAL>_<CRC>_comunidad.pnach` (pantalla ancha, sin entrelazado, saltar videos...). Necesita internet y lo vuelve
a bajar a los 7 días. Ninguno se activa solo: los eliges en L3+R3 > Extras. No vienen dentro del PKG porque ese repositorio
no tiene licencia; los baja tu consola desde su fuente. `vm-sin-parches-comunidad` apaga la descarga.

**Más cuadros automáticos para el motor Alchemy (desde la 47).** Activision usó ese motor en muchos juegos de PS2 (el de
Crash Nitro Kart). Cuando un juego arranca, Forja busca en su memoria la configuración del motor ("[INSIGHT]") y, si el
juego no tiene ya un parche de FPS, le escribe uno en `patches/<SERIAL>_<CRC>_alchemy.pnach`: aparece en L3+R3 > Extras
como "50 FPS (motor Alchemy, experimental)" (60 en juegos NTSC), apagado. Se activa ahí y vale desde Partida > Reiniciar
juego. Si el juego va acelerado (su lógica cuenta cuadros), apágalo.

**Crash Nitro Kart (PAL), desde la 46: "50 FPS (experimental)".** El juego va a 25 cuadros por segundo en carrera. Su
motor (Alchemy) trae su configuración escrita dentro del juego; el parche le agrega "un cuadro por refresco" y "hasta 50
cuadros" antes de que arranque. Sin probar en la consola: se activa en L3+R3 > Extras y vale desde Partida > Reiniciar juego.

**Dragon Ball Z Budokai Tenkaichi 4 (mod de fans, SLUS-21978), desde la 46:** la base de datos de juegos lo reconoce y le
aplica los arreglos del Tenkaichi 3 (usa su mismo ejecutable). Sin ellos el GS leía de vuelta de la gráfica los dibujos
de paleta de los personajes en cada cuadro (33-45 ms por cuadro en las peleas) y los personajes salían con fallas. Las
notas del mod piden no activar parches de pantalla ancha: ya viene en 16:9.

**Parches que vienen en el PKG** (desde la 35, en `resources/parches/`). Para God of War II (PAL):
- **Menos efectos 1, 2 y 3 (Sony):** del emulador de Sony para God of War II USA, pasados a la PAL. Quitan algunos efectos
  a cambio de velocidad en las peleas. Con el 2 y el 3, el promedio pasó de ~66 % a ~87 %. Probados uno por uno en el
  Coloso (2026-10-18, CPU de la PS2 al 27 %): el 1 con el 2 dio 97 % aun a 3x, lo más rápido; desde la 44 esos dos vienen
  encendidos de fábrica (se apagan en L3+R3 > Extras).
- Saltar cinemáticas y la pantalla ancha: desde la 44 ya no van repetidos aquí; llegan con el archivo de la comunidad
  ("Skip Cutscenes", que viene activo de fábrica, y "Widescreen 16:9").
- **Menos efectos 4 (de God of War 1, experimental)** (desde la 43): Sony apaga esa función en God of War 1 y en God of
  War II existe la misma. En el Coloso no sumó velocidad en ninguna combinación: mejor apagado.

**Los parches de rendimiento de Sony, traducidos (desde la 43).** De los 39 scripts que Sony usa en su emulador de PS2 para
PS4, solo dos ganan velocidad: los de God of War y God of War II (EE. UU.), que apagan funciones de efectos. Los demás
arreglan fallos de su propio emulador (una puerta que no abre, música que se corta) que PCSX2 no tiene. Forja los escribe
como parches propios, "dinámicos": en vez de una dirección fija, buscan el principio exacto de cada función (8 instrucciones
sacadas de God of War II PAL) y la apagan donde la encuentren. Así sirven en otra región sin el disco a mano, y si la
función no es idéntica, no hacen nada. Vienen para:
- **God of War II USA** (`SCUS-97481_2F123FD8`): Menos efectos 1, 2, 3 y 4. Sin probar en esta versión. Su perfil de fábrica
  trae el CPU al 27 %, vuFlagHack y los Menos efectos 1 y 2, igual que la PAL.
- **God of War USA y PAL** (`SCUS-97399_D6385328`, `SCES-53133_FB0E6D72`): Menos efectos A y B (dos de las cuatro funciones
  de Sony; las otras dos no se pueden reconocer sin ese disco). Sin probar.
Se ponen en L3+R3 > Extras. Los dinámicos valen desde el próximo arranque del juego (Partida > Reiniciar juego).

**Arreglos de Sony (desde la 43):** de los demás scripts de Sony, los que cambian una instrucción en una dirección fija se
escribieron como parches condicionales ("Arreglo de Sony"): solo cambian algo si en esa dirección está la instrucción que
Sony esperaba. Corrigen fallos del emulador de Sony (choques, parpadeos, cuelgues), que en Forja quizá no pasen: ponlos
solo si el juego tiene ese problema. Vienen para 17 juegos (20 versiones): Ace Combat (Squadron Leader, The Belkan War,
The Unsung War, Zero), Oni, Soul Reaver 2, Legacy of Kain: Defiance, Ghost in the Shell: Stand Alone Complex, Tomb Raider
Legend y Anniversary, Raw Danger y otros. La lista completa, con todos los parches de la comunidad por juego, está en
`Catalogo de parches.html`.

Para activarlos a mano, en `gamesettings/SCES-54206_44A8A22A.ini`:
```ini
[Patches]
Enable = Skip Cutscenes
Enable = Menos efectos 1 (Sony)
Enable = Menos efectos 2 (Sony)
```
Si tu archivo tiene su propia lista `Enable`, esa lista manda sobre la de fábrica, así que agrega ahí también
"Skip Cutscenes". El menú L3+R3 > Extras escribe esa lista por ti. Un parche con el mismo nombre en `/data/ForjaSX2/patches` gana al que viene en el PKG.

## 5b. Jugar online (adaptador de red de la PS2)
Forja emula el adaptador de red de la PS2 en modo **Sockets**, como el PCSX2 de PC: lo que el juego manda por internet
sale por la conexión de la PS4 (cable o Wi-Fi). Así se juega el **online original** del juego en los servidores de fans
que lo revivieron (PS2Online, SOCOM Community, OpenSpy...), por ejemplo Mortal Kombat: Armageddon o Deception.
Viene **apagado**: solo se prende en el juego cuyo perfil lo pide, así los demás no gastan nada.

1. La PS4 tiene que estar conectada a internet.
2. En `gamesettings/SERIAL_CRC.ini` del juego (sección 4), agrega:
   ```ini
   [DEV9/Eth]
   EthEnable = true
   ; El DNS del servidor de fans de ESE juego (cada juego tiene el suyo: búscalo en la tabla de la comunidad PS2Online)
   ModeDNS1 = Manual
   DNS1 = 0.0.0.0
   ; Para ver en logs/ a qué servidores llama el juego (opcional)
   EthLogDNS = true
   ```
   Cambia `0.0.0.0` por el DNS del servidor. Si lo dejas en `Auto`, el juego usa el DNS de la PS4 (sirve para los
   juegos que no necesitan DNS especial).
3. Dentro del juego, la configuración de red de la tarjeta de memoria va con **IP automática (DHCP)**. El DNS puede ir
   en automático (Forja le da el del paso 2) o a mano con el del servidor. Algunos juegos crean esa configuración desde
   su propio menú; otros piden el disco "Network Adapter Start-Up Disc".
4. Si el juego pide **DNAS** (error -1xx/-6xx al conectar), pon su parche de DNAS de la comunidad en `patches/`
   (sección 5) y actívalo como cualquier otro parche.
5. En `logs/`, al entrar al juego, deben salir `DEV9: PS4 adapter ps4net, IP ...` y `DEV9: PS2 network adapter on`.
   Si sale `PS4 has no IP address`, la PS4 no tiene internet.

Qué no hace: esta parte no sincroniza los controles entre dos Forja; es el online que el juego ya traía. **Para jugar con un amigo un
juego que nunca tuvo modo en línea, ve a la 5d.** Para los juegos con modo LAN está la Sala LAN (5c). El ping (ICMP) todavía no.

## 5c. Sala LAN: tu propia sala, sin servidores de la comunidad
Para los juegos con **modo LAN** (los mismos que se juegan por XLink Kai: Gran Turismo 4, Star Wars Battlefront,
TimeSplitters 2...). Una Forja crea la sala (el **anfitrión**) y las demás entran a ella. Todo lo que la PS2 manda por
el cable de red viaja al anfitrión, y él lo reparte como si todos estuvieran en la misma casa. No hay servidor en el
medio: si el anfitrión cierra el juego, la sala se cierra. Hasta 8 jugadores.

**El anfitrión**, en el `gamesettings/` del juego:
```ini
[DEV9/Eth]
EthEnable = true
EthApi = Forja LAN

[DEV9/ForjaLAN]
; Vacío = yo creo la sala
Host =
Port = 41020
; Clave obligatoria para abrir la sala: los demás tienen que poner la misma
Key = mortal
```
Al entrar al juego, la PS4 avisa (arriba a la izquierda) la IP que tus amigos tienen que poner. Forja intenta abrir
el puerto solo (UPnP). Si avisa que no pudo, abre **UDP 41020** en tu router hacia la IP de tu PS4. Si avisa
**CGNAT**, tu internet no deja que te encuentren desde fuera: que otro sea el anfitrión.

**Los que entran**: lo mismo, pero con la IP (o el dominio, por ejemplo uno gratis de DuckDNS) del anfitrión:
```ini
[DEV9/ForjaLAN]
Host = 203.0.113.25
Key = mortal
```

En el juego: configuración de red con **IP automática**. Cada jugador recibe su dirección de la sala
(192.168.242.10 el anfitrión, .11, .12...). Todos tienen que tener el mismo juego y la misma versión; si no, la
PS4 avisa. En la misma casa (dos PS4 en el mismo router) se usa la IP local del anfitrión y no hace falta abrir
nada.

## 5d. En línea: jugar con amigos cualquier juego de dos o más (en prueba, desde la 1.14)

Sirve para los juegos en que dos personas juegan en la misma consola (pelea, carreras, cooperativo), aunque nunca hayan tenido
modo en línea. Cada consola corre el juego entero y por internet solo viajan los mandos, así que todos ven la misma pantalla: si
el juego la parte en dos, cada uno la ve partida. Es para juegos de PS2 que estén en la biblioteca: los de PS1 no salen en la lista, y un
DVD hay que copiarlo antes a la PS4 (sección 3c).

**Está en prueba:** se comprobó con una PS4 Pro y una PC que hace de las otras consolas. Falta probarlo entre PS4 distintas y entre casas
distintas: si lo pruebas, cuéntanos en el Discord cómo te fue.

Se hace en la biblioteca (L1 y R1 cambian de sección) o, desde la 1.16, con el juego ya abierto: L3+R3 > En línea > **Jugar en línea este juego**.
Las filas de Internet y Sala LAN de esa sección son otra cosa: las de 5b y 5c.

1. **Quien invita:** en la biblioteca, pestaña **En línea** > **Crear una sala** > elige el juego. Sale un código de cinco letras y números: pásaselo a tus amigos. Si el servidor de Forja no contesta, sale el largo de 16, que sirve igual.
2. **Los demás:** en la biblioteca, pestaña **En línea** > **Entrar con un código**. Aparecen en la sala con su nombre.
3. Cuando todos dicen **Listo**, quien creó la sala elige **Empezar** y el juego se abre en todas las consolas.

Todos necesitan **la misma versión de Forja, la misma BIOS y la misma copia del juego**. De la versión cuenta el número entre paréntesis que sale
en la biblioteca: una 1.16 y otra 1.16 con otro número no entran juntas. Si algo no coincide, Forja dice qué.

- **Cuántos entran:** dos, o hasta cuatro en los juegos que admiten más (Crash Nitro Kart, Downhill Domination). Los de tres o
  más salen de una lista y de lo que el juego pide. **Los demás aparecen como de dos, aunque sean de uno solo:** antes de invitar, mira que tu
  juego tenga modo para dos.
- **"Mi amigo no logra entrar":** algunos routers no dejan pasar la llamada. A los pocos segundos, a tu amigo le sale otro código en su pantalla. Que
  no salga de ahí y te lo pase: escríbelo tú en la fila **Mi amigo no logra entrar**. Si tampoco, prueben a que la sala la cree el otro. Si sabes
  entrar a tu router, también puede ayudar abrir **UDP 41021** hacia la PS4 que crea la sala (no es el 41020 de la Sala LAN).
- **Con la memory card de quien crea la sala (desde la 1.16):** antes de empezar, Forja les pasa una copia a los demás, y lo que se guarde en la partida queda en la de
  quien la creó. La memory card de los invitados no se toca. Para jugar sin ella: la fila **Memory card** de la sala.
- **Sin trucos y sin cargar ni guardar estados:** cada consola tendría algo distinto y dejarían de ir iguales.
- **Puede ir más lento que a solas:** en la sala no corren el CPU automático, el Salto de ciclo ni Saltar cuadros, y tampoco los parches (60 FPS,
  pantalla ancha), porque todas las consolas tienen que hacer lo mismo. El juego va al paso de la más lenta. Para saber cómo irá, pruébalo antes a
  solas con L3+R3 > Rendimiento: velocidad del CPU de la PS2 en 100 %, y CPU automático, Salto de ciclo y Saltar cuadros en No.
- **El retraso de los mandos se ajusta solo** según la conexión. Con el otro lejos se nota más.
- **El menú (L3+R3) no para la partida:** se abre encima del juego y todos siguen; solo tu mando queda quieto hasta que lo cierras. En una partida
  el menú tiene la imagen, los botones, los reportes y la salida. Para irte, elige **Dejar la sala y seguir solo** (pide X dos veces).
- **Si a alguien se le va la conexión (desde la 1.16):** lo esperan un momento y después los demás siguen. Esa persona puede **volver a la misma partida, donde va**, sin
  empezar de cero: pestaña **En línea** > **Volver a la partida**, también después de cerrar Forja. Vale tres horas, mientras la sala siga abierta. En una sala de
  tres o cuatro, quien la creó puede no esperar: L3+R3 > **Seguir sin** esa persona. Si quien se va del todo es quien creó la sala, cada uno sigue solo.
- **Seguir otro día:** a quien creó la sala le queda la última partida en la pestaña **En línea** > **Seguir la partida**. Crea la sala otra vez, pasa el código nuevo y
  todos siguen donde la dejaron. Tiene que ser la misma versión de Forja.
- **Con el juego ya abierto:** L3+R3 > En línea > **Jugar en línea este juego**. Creas la sala, pasas el código y sigues jugando; un aviso te dice
  quién entra. Al elegir **Empezar**, el juego empieza desde el principio para todos, o **Desde donde vas**: Forja les pasa tu partida a los demás, y puede tardar un minuto.
  Lo que no hayas guardado en la memory card solo sigue si eliges **Desde donde vas**.
- **Avisos de salas nuevas (desde la 1.16):** cuando alguien abre una sala abierta a todos de un juego que tienes, sale un aviso en la biblioteca o mientras juegas. Con Forja
  cerrado no llega nada. Se apaga en la biblioteca, pestaña **En línea** > **Avisos de salas nuevas**.
- **Hablar en la sala (desde la 1.16):** con un micrófono conectado al mando o a la PS4. Viene apagado: se prende en la fila **Micrófono** de la sala o de L3+R3 > En línea. Desde ahí
  también se deja de oír a alguien. La voz va de consola a consola y no se guarda.
- Con código, los nombres son los usuarios de cada PS4. El código de cinco letras lo guarda el servidor de Forja mientras la sala está abierta, junto con el largo, que lleva
  dentro la dirección de internet de quien crea la sala. Con cualquiera de los dos se llega a esa dirección: dáselos solo a tus amigos.
- Para saber con qué dirección te ven desde fuera, la consola le pregunta a dos servidores públicos (stun.cloudflare.com y stun.l.google.com), al
  crear una sala y al entrar a una. Solo ven tu dirección de internet: no se les manda tu nombre ni tu juego. Los mandos van de consola a consola,
  sin pasar por ningún servidor.
- En una sala con código de tres o cuatro, las consolas de los invitados también se mandan los mandos entre ellas, para que haya menos retraso.
  Para eso quien crea la sala les dice la dirección de cada una. En las salas abiertas a todos no lo hace.

### Salas abiertas: jugar con cualquiera, sin código (en prueba, desde la 1.15)

- **Entrar en una:** pestaña **En línea** > **Salas abiertas**. Cada fila dice el juego, cuántos hay, quién la abrió y si puedes entrar. Si te falta algo
  (el juego, su región, la BIOS o la versión de Forja), lo dice ahí mismo. X entra.
- **Abrir una:** **Crear una sala** > elige el juego > **Abierta a todos**. También puedes cambiar una sala con código a abierta, y al revés, desde
  la misma sala.
- **Tu nombre en línea:** el que ven los que no conoces. Tu usuario de la PS4 no se muestra en las salas abiertas.
- **Quien abre la sala** puede sacar a alguien, y esa persona no vuelve a entrar en esa sala.
- **Tu dirección de internet:** las PS4 se conectan directo, así que mientras tu sala está abierta cualquiera puede llegar a saber la dirección de
  internet de tu casa. Forja te lo avisa antes. Si no quieres eso, usa las salas con código, solo con tus amigos.
- La lista la guarda un servidor pequeño de Forja: el juego, el nombre en línea y la dirección para conectarse, mientras la sala está abierta. La
  partida no pasa por ahí.
- **La BIOS tiene que ser la misma**, aunque el juego sea el mismo. Si guardas varias tuyas en la carpeta `bios`, Forja usa la que pide la sala.
  Desde la 1.16 eliges la de las salas que creas en **En línea > BIOS de tus salas** (si no, pregunta), y la de tus juegos en **Ajustes del emulador > BIOS para jugar**. Las dos filas salen solo si tienes más de una.

## 5e. Logros (RetroAchievements) (en prueba, desde la 1.14)

Gana logros en los juegos de PS2, como los trofeos, con la comunidad de [RetroAchievements](https://retroachievements.org).
**Está en prueba:** se comprobó en una PS4 Pro con un servidor de prueba. Falta probarlo con una cuenta de verdad.

1. **Crea tu cuenta** gratis en retroachievements.org, desde tu celular o tu computadora, y confirma el correo que te mandan.
2. En la biblioteca: pestaña **En línea** > **Logros (RetroAchievements)** > **Entrar con mi cuenta**. Escribe tu usuario y tu contraseña.
   Forja no guarda la contraseña: solo una llave que da el servidor, en `/data/ForjaSX2/logros.ini`. **No le pases ese archivo a nadie.**
3. Abre un juego de PS2. Arriba a la izquierda sale cuántos logros tiene, y un aviso cada vez que ganas uno.

Dentro del juego, **L3+R3 > Partida > Logros** abre la lista: los que faltan primero, con su avance, y después los ganados.

**Para apagarlos o encenderlos:** en esa misma fila, Izquierda o Derecha, sin reiniciar el juego. También en la biblioteca, en **Logros al jugar**.
Apagados, Forja no mira la memoria del juego ni usa internet para esto. La sala en línea (5d) tampoco gasta nada si no entras a una.

- **Modo Casual:** Forja usa el modo normal de RetroAchievements, en el que se pueden usar estados guardados y trucos. El modo difícil (Hardcore)
  es solo para los emuladores que ellos aprueban, así que aquí no está, y las tablas de puntajes tampoco.
- **"Copia no reconocida":** RetroAchievements conoce cada juego por su disco exacto. Las versiones de otro país, las traducciones y los
  discos modificados a veces no están en su lista.
- **"Este juego no tiene":** nadie ha hecho logros para ese juego todavía.
- **Sin internet:** el juego va igual. Si lo abres sin conexión, los logros empiezan a contar cuando Forja logra conectarse. Si se cae
  después, lo que ganes se manda cuando vuelva, si no cierras el juego antes.
- **No cuentan** en las partidas en línea de la sección 5d ni en los juegos de PS1.

## 6. Interruptores generales (archivos vacíos en `/data/ForjaSX2/`)
Afectan a TODOS los juegos. Si el archivo existe, la opción se activa. Reinicia la app después de ponerlo o quitarlo.
- `vm-ee-cycle-normal`, `vm-ee-cycle-underclock`, `vm-ee-cycle-skip`: velocidad del CPU de la PS2
- `vm-fast-cdvd`: cargas rápidas · `vm-no-fast-boot`: mostrar el logo de la BIOS
- `vm-no-audio`, `vm-audio-legacy-stretch`: audio
- `vm-sin-50hz`: la tele siempre a su frecuencia normal, también con juegos PAL (ver "Salida a 50 Hz")
- **Medidor del VU1** (desde la 35, siempre activo): cada 5 s el registro anota en `VU1 programs:` los 8 programas del VU1
  que más tiempo toman. Así se ve qué efecto de un juego cuesta más, para quitarlo juego por juego.
- `vm-spu2-mismo-hilo`: deja la mezcla del sonido en el hilo del juego (EE), como hasta la 31. Desde la 32 la mezcla
  (voces, reverberación y salida) corre en el núcleo del audio y el EE queda más libre; el registro lo cuenta en la línea
  `Audio SPU2 thread:` (qué parte mezcló el hilo nuevo y cuánto esperó el EE). Si un juego suena raro o se cuelga, prueba con este archivo.
  Desde la 35 las lecturas que no tocan las voces no esperan la mezcla, y desde la 36 tampoco las del volumen y la envolvente
  de cada voz (God of War II las leía ~11 600 veces por segundo, y cada una paraba al EE). Solo esperan la posición de
  lectura de una voz, su inicio de bucle y ENDX. El registro las cuenta en `reads_free_per_second` y `reads_mixed_per_second`.
- `vm-audio-cortes-antes`: el audio como en la compilación 30, para comparar. Desde la 31, cuando el juego va lento y el
  sonido se queda sin datos, la cola de audio crece sola (hasta 200 ms, y baja otra vez tras 15 s sin cortes) y cada corte
  se apaga y vuelve con un fundido corto en vez de un chasquido. El registro lo cuenta en `PS4 audio queue: ... underruns=`
  (cortes), `soft_cuts=` (suavizados) y `cushion=` (tamaño de la cola, 100 % = normal).
- `vm-no-fastmem`: si se cuelga al arrancar · `vm-verbose-log`: registro detallado para mandarme
- `vm-no-thread-affinity`: dejar que la PS4 reparta los núcleos sola
- `vm-cpu-flip`: manda la imagen a la tele desde el CPU, como antes de la compilación 30. Desde la 30, el cuadro se encola en
  la GPU y el CPU ya no espera (como hace DolphinPS4). Solo lo creas tú, para probar. Tras un cuelgue al arrancar Forja lo usa por
  una sesión, sin crear el archivo.
- `vm-sync-flip`: modo antiguo de mandar la imagen a la tele (más lento; solo si ves parpadeos o imagen cortada)
- `canal-pruebas`: el actualizador avisa de **todas** las compilaciones nuevas, también de las que nadie probó (canal de
  pruebas, sección 1). Sin este archivo solo avisa de las aprobadas (canal estable).

## 7. Reparto de núcleos (`nucleos.txt`): para experimentar
El CPU de la PS4 son **dos grupos de 4 núcleos** (0-3 y 4-7). Cada grupo tiene su propia memoria rápida (caché L2) y pasar datos de un grupo al otro es lento.
El emulador tiene 4 trabajadores pesados: **EE** (el juego), **VU1** (el 3D), **GS** (el dibujo) y **Audio**.

Por defecto (**Apoyo gráfico**): `EE=1, VU1=2, GS=3` en el primer grupo; el sonido y los ayudantes en el 4 y el grabador de dibujos en el 5. Los juegos medidos
pueden traer otro en su perfil.
Para probar otro reparto, crea `/data/ForjaSX2/nucleos.txt` y elige L3+R3 > Rendimiento > **Núcleos: Global** (sin eso no se lee):
```
# Plan B: EE, VU1 y GS en el mismo grupo
EE=1
VU1=2
GS=3
Audio=5
```
Los hilos secundarios (lectura del disco, registro, guardado de la caché) van a los núcleos 0-1, que están libres;
con `AYUDANTES=0` los dejas en uno solo.
Compara los FPS (L3+R3 > contador) en la MISMA escena con y sin el archivo. Usa los núcleos 0 a 5: desde la versión 1.05
Forja SX2 ya no pide el séptimo núcleo (el 6), que el sistema comparte; con él, en las PS4 con firmware 9.00 la app se
cerraba.

**Por juego:** la fila "Núcleos de la CPU" del menú L3+R3, o `Nucleos =` en `[Forja]`, cambia el reparto solo para ese juego.
Las opciones son "Global" (usa `nucleos.txt`), "Normal" (un reparto viejo: `EE=2, VU1=3, GS=4, Audio=5`), "Plan B" y "Apoyo gráfico" (el de fábrica, el de arriba). EE, VU1, GS y Audio se mueven al
momento (desde la 31 también el VU1 en escenas pesadas: antes se quedaba en su núcleo viejo y chocaba con el GS).
Algunos hilos secundarios solo cambian al volver a abrir el juego, así que para medir, reabre el juego.
Desde la 1.13 no hace falta "Plan B" para el sonido entrecortado ni para la traba de Guitar Hero III: vuelve a "Apoyo gráfico". En Shadow of the Colossus y Bully, que traen su propio reparto,
usa "Restablecer ajustes de este juego". Ver [CAMBIOS_1.13.md](CAMBIOS_1.13.md).

## 8. Medir una prueba
**Desde la 1.06, dos ayudas para cualquiera:**
- **El medidor en pantalla marca entre corchetes lo que frena el juego:** `[GS 18.3 ms]`, `[VU1 ...]`, `[EE ...]`, o
  `[GPU ...]` en lugar de los Hz de la PS2. Sin corchetes, el juego va a velocidad completa. Qué hacer con cada uno:
  - **GS:** Saltar cuadros en Auto, una huella (Extras) o apagar la generación de cuadros. Bajar la resolución casi no
    ayuda: el GS gasta en preparar cada dibujo, no en pintarlo.
  - **VU1 o EE:** bajar la CPU de la PS2 (Rendimiento) o el CPU automático.
  - **GPU:** bajar la resolución.
- **`logs/resumen.txt`:** una página con cómo fue la partida: velocidad, cuadros por segundo, qué frenó, tirones por
  causa, cortes de sonido, memoria libre, generación de cuadros, Saltar cuadros y videos. Se reescribe cada minuto y al
  terminar el juego, y se guarda con cada sesión en `logs/sesiones/`. Para reportar un problema, es lo primero que hay
  que mandar. Desde la 76 un tirón es un cuadro de más de 50 ms **y** del doble de los de alrededor: un juego que va lento
  pero parejo ya no cuenta cada cuadro como tirón (Guitar Hero III tenía 1.250 en 7 minutos). Desde la 79 se compara con
  lo que dura un cuadro del juego, no un refresco de la PS2: con "1 de 2" o con el GS atrasado (Shadow of the Colossus) ya
  no cuenta de más. También dice cuántos cortes de sonido fueron en videos y **cuánto crece el heap por minuto** después del
  primero (si pasa de 10 MB por minuto, avisa: es una fuga, como la de Crash Nitro Kart). Desde la 77 dice también
  **cuánto más barato tenía que ser lo que frenó** para ir al 100 % (Shadow of the Colossus: "GS 41 %"): cuanto más alto,
  más lejos está ese juego de ir completo en la PS4.
  **Desde la 80 separa las escenas:** cada tramo de 5 s es juego, pantalla simple (menús y mapas, que dibujan menos de 100
  cosas por cuadro), video o carga, y el resumen empieza con **la compatibilidad medida** (velocidad completa, casi
  completa, jugable con bajones, lento o muy lento) contando solo el juego, no los menús. También dice **cuándo apareció
  el primer cuadro y cuándo llegó al juego**, cuántas cargas hubo y la más larga, **cuántos mandos había** (si jugaste a
  uno y a dos, la velocidad de cada uno: Dragon Ball va completo a uno y muy lento a dos), si **dos partes frenaban a la
  vez** (en Guitar Hero el EE y el GS) y **cuántas veces se colgó** (10 s sin cuadros). "El limitador suavizó N picos de
  volumen" no es un error: solo dice que el juego suena fuerte.
- **Reportar este juego** (L3+R3 > Reportes desde la 86; Sistema de la 77 a la 85): manda todo eso al Discord de Forja
  sin FTP, con tu comentario si escribiste uno.

Baja `/data/ForjaSX2/logs` por FTP y arrástrala encima de `Herramientas PC\ANALIZAR LOGS (arrastra la carpeta aqui).bat`.
Te dice los FPS, la velocidad, los tirones y qué parte frenó el juego, y crea `INFORME_RENDIMIENTO.md`.
Para una sesión anterior, usa su carpeta de `logs/sesiones/` (trae los mismos archivos, y `samples.log` si el muestreador estaba encendido).
`herramientas\linea_de_tiempo.py` saca la línea de tiempo cada 5 s; desde la 31 incluye las columnas de cortes de audio.

## 9. Si algo falla
- **Vuelve a la biblioteca al ver el logo de PS2:** casi siempre es la BIOS. Usa una de la misma región que el juego.
- **Error al arrancar:** prueba `vm-no-fastmem`.
- **Audio roto:** prueba `vm-audio-legacy-stretch`. Si lo nuevo de la 31 suena peor, prueba `vm-audio-cortes-antes` y avísame.
- **Un estado no carga:** pasa si es de otra compilación. Usa la memory card del juego.
- Para cualquier otra cosa: baja `/data/ForjaSX2/logs/` y `crash.log` por FTP y pásamelos, o abre un tema en el foro
  **reportar-errores** del [Discord](https://discord.gg/YVCQF5XFFd) con `logs/resumen.txt`.

## Menú lateral desde la 97

Biblioteca, Disco, Recientes, Favoritos, **En línea** (salas y logros: 5d y 5e), **Memoria o USB** (qué juegos mostrar: todas, solo la interna o solo la carpeta elegida; elegir la carpeta, y cuántos juegos y memorias hay), **Ajustes de juegos** (CPU, resolución, relación de aspecto, cargas, lecturas de la gráfica, modo video, generación de cuadros) y **Ajustes del emulador** (idioma, saltar el logo, botón del menú, contador de FPS, palanca). Dentro de la app las memorias USB son `/usb0` a `/usb7`.

## Desde la 102

**Desde la 106**, Forja anota cada 5 s en qué partes del juego se va el tiempo del CPU de la PS2 (línea `EE guest PC:` del registro; va también en los reportes). `vm-sin-medidor-ee` en `/data/ForjaSX2/` lo apaga.

**Salto de ciclo > «Al vuelo»** es lo normal en todos los juegos (reemplazó a «Salto Auto», que ya no existe): si el juego no llega a su velocidad, le quita a la PS2 un poco
de trabajo por cuadro, de a pasos pequeños, y se lo devuelve cuando sobra. Protege la velocidad a cambio de cuadros. Cada juego empieza donde terminó la última vez.

**Desde la 110**, los registros traen tres medidores nuevos, sin cambiar cómo se juega:
- El medidor del EE cuenta solo el tiempo en que el EE trabaja; las esperas van en una línea aparte.
- Una línea dice en qué se va el hilo del GS: esperar, transferencias, dibujar, leer de la gráfica, fin de cuadro.
- En los reportes, si no mueves la palabra (Pésimo a Perfecto), sale "Regular (sin elegir)" en vez de "Regular".

**Avance rápido se quitó de Partida**: lo reemplaza Rendimiento > Límite de velocidad. **Salto de ciclo** tiene cuartos: No, 1/4, 1/2, 3/4, 1, 2, 3 y Al vuelo. En el registro, `cycle_skip` va en cuartos.
