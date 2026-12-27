# God of War: Ascension para Android

Port nativo de **God of War: Ascension (2013, PS3)** a Android ARM64, con controles táctiles (o mando), renderizador
Vulkan, sonido y cinemáticas. Versión **1.0.2**.

No es un emulador: el código PPU y SPU del juego se traduce a C y C++ y se ejecuta de forma nativa. Necesitas tu propia
copia del juego; este repositorio no contiene datos ni código del juego.

---

## Del juego

Tu copia de **God of War: Ascension de PS3**, la europea **BCES01741**, versión **1.00**. Hacen falta dos archivos:

| Archivo | Para qué |
|---|---|
| El `.iso` del disco | El juego (obligatorio). Tiene que estar descifrado. Se lee donde está, sin extraerlo |
| `EBOOT.ELF` | El programa que arranca el juego (obligatorio): el `PS3_GAME/USRDIR/EBOOT.BIN` de ese disco, ya descifrado |

Al abrir la app por primera vez, la pantalla de inicio pide los dos y los comprueba: avisa si el `.iso` está cifrado o
es de otro juego, y si el `EBOOT` sigue cifrado o es de otra versión. La app no descifra nada. Recuerda los dos para
las siguientes partidas.

Los idiomas de los textos y de las voces son los que tenga tu disco.

---

## Del teléfono

- Android 10 o superior, **ARM64**, con CPU **ARMv8.2** o más nueva.
- **Vulkan**, en Mali o en Snapdragon (Adreno).

Teléfonos probados:

| Teléfono | GPU | Estado |
|---|---|---|
| Samsung Galaxy A54 | Mali-G68 | Funciona |
| POCO X7 Pro | Mali-G720 | Funciona |
| POCO F8 Pro | Adreno 830 | Funciona con el driver del teléfono y con Turnip |
| POCO F7 Ultra | Adreno 830 | Funciona con el driver del teléfono |
| Samsung Galaxy S23 | Adreno 740 | Funciona con Turnip; falta probar el driver del teléfono |

---

## Ajustes

Se aplican la próxima vez que pulsas **Jugar**. La app está en español e inglés (sigue el idioma del teléfono) y se usa
solo en horizontal.

**Imagen**:

| Ajuste | Opciones |
|---|---|
| Elección rápida | Fluidez (540p, lo básico), Equilibrado (720p sin sombras, el de fábrica) o Calidad (720p con todo) |
| Resolución | 720p (como PS3), 540p o 360p |
| Sombras en movimiento | Las de personajes y objetos. Son lo que más cuesta |
| Bordes suaves (MLAA) | Como en PS3. Da trabajo al procesador |
| Desenfoque de movimiento y de fondo | Cada uno por separado |
| Detalle de suelos y paredes | Filtrado anisotrópico: Original, 4×, 8× o 16× |
| Preparar efectos aparte | Menos tirones la primera vez; algo puede aparecer un instante después |
| No dibujar lo que no se ve | Ahorra trabajo. Quítalo si ves objetos parpadear |
| Reparto del procesador | Automático (usa más núcleos rápidos en teléfonos con cinco o más) o Fijo |

**Driver gráfico** (Snapdragon): puedes elegir entre el del teléfono (el de fábrica), el Turnip incluido o uno importado
desde un `.zip`. Si el juego se cierra o se ve mal con el del teléfono, prueba Turnip. Si el driver elegido falla, la
siguiente partida vuelve sola al del teléfono.

**Geometría directa**: déjala desactivada. Puede bloquear el juego en cualquier teléfono.

**Juego**: idioma de los textos (menús y subtítulos) y de las voces por separado, entre los de tu disco, y botón de
aceptar en los menús (✕ o ○). La primera vez el juego arranca con el mismo idioma en los dos; desde la segunda partida
cada uno lleva el suyo. Los subtítulos se ponen y se quitan en las opciones del propio juego.

**Controles**: botones en pantalla, multitáctiles: un stick izquierdo que aparece donde apoyas el pulgar, el stick
derecho, la cruceta, los cuatro botones, L1/R1/L2/R2, SELECT y START. Puedes elegir cuándo se ven (Automático: se quitan
con un mando y vuelven al tocar la pantalla; Siempre o Nunca), su tamaño, cuánto se notan y si vibran al pulsar. También
puedes mostrar los FPS en una esquina.

Durante la partida, **Atrás** (o los dos eslabones de arriba de la pantalla) abre el menú: Continuar, botones en
pantalla o Salir. La partida sigue detrás; para pausarla, pulsa START antes.

**Ayuda**:

- **Borrar los efectos preparados**: solo si ves colores o formas raras después de actualizar. La siguiente partida
  vuelve a dar tirones mientras los prepara; las partidas guardadas no se tocan.
- **Guardar informe**: guarda un informe de diagnóstico que ayuda a saber por qué se cerró el juego. Adjúntalo si avisas
  de un fallo, junto con el modelo del teléfono y el driver que usabas.
- Preguntas frecuentes y las licencias del software libre que usa la app.

---

## Rendimiento

En un **Samsung Galaxy A54** (Exynos 1380, Mali-G68) va a unos **6–11 FPS** a 720p con sombras, según la zona, y baja a
**4–6 FPS** en las más pesadas. En un **POCO X7 Pro** iba a unos **15–20 FPS** con sombras.

En Snapdragon, con la versión 1.0.2:

| Teléfono | Mínimo | Media | Máximo |
|---|---|---|---|
| POCO F8 Pro | 15,4 FPS | 27,8 FPS | 30 FPS |
| POCO F7 Ultra (imagen al 50 %) | 26,8 FPS | 29,8 FPS | 30 FPS |
| Samsung Galaxy S23 | 8,2 FPS | 26,1 FPS | 30 FPS |

Las escenas y los ajustes no eran los mismos, así que no es una comparación exacta entre teléfonos. La
partida del POCO F7 Ultra no llegó a la escena más pesada, donde el POCO F8 Pro bajó a 15–19 FPS.

El juego está limitado a 30 FPS, como en PS3. En las bajadas suele limitar el procesador, no la gráfica, por la
arquitectura actual del port.

Lo que más ayuda es quitar las **sombras en movimiento** (Equilibrado, el de fábrica) o elegir **Fluidez**.

---

## Problemas conocidos

- **Bajadas de FPS** en todos los teléfonos medidos, más fuertes en los menos potentes. Se está trabajando en reducirlas.
- **Geometría directa** puede bloquear el juego. Déjala desactivada.
- Tirones la primera vez en cada zona mientras se preparan los efectos; alguno puede tardar unos segundos en
  aparecer. Se guardan: en los sitios por los que ya pasaste hay menos.
- En un teléfono que dibuja pocos fotogramas, la imagen de una escena puede quedarse atrás de las voces.
- Algún destello negro breve al empezar una escena.
- Solo funciona con la versión europea BCES01741 1.00.
- Hay errores gráficos conocidos, que se arreglarán en futuras actualizaciones.

---

## Créditos y licencia

Este port parte de **[GoW-Ascension-Recomp](https://github.com/bc160201983/GoW-Ascension-Recomp), de BilalReloaded**,
que hizo el trabajo de fondo: la recompilación estática de God of War: Ascension desde el ejecutable de PS3 y la versión
de Windows con Direct3D 12, sobre el runtime **ps3recomp**. La adaptación a Android y la
optimización son el añadido de este repositorio.

El desarrollo de este port fue asistido con IA.

El código de GoW-Ascension-Recomp y de ps3recomp se distribuye bajo MIT. Las dependencias conservan sus licencias,
recogidas en [licenses/README.md](licenses/README.md) y en **Ayuda → Licencias** de la app.

God of War es una marca de Sony Interactive Entertainment. Este proyecto de aficionados no está afiliado ni respaldado
por Sony Interactive Entertainment ni por Santa Monica Studio, y no incluye datos del juego.
