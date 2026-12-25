# God of War: Ascension para Android

Port nativo de **God of War: Ascension (2013, PS3)** a Android ARM64, con controles táctiles (o mando), renderizador
Vulkan, sonido y cinemáticas. Versión **1.0.0**.

No es un emulador: el código PPU y SPU del juego se traduce a C y C++ y se ejecuta de forma nativa. Necesitas tu propia
copia del juego; este repositorio no contiene datos ni código del juego.

> **Experimental.** El juego arranca y se juega con imagen, sonido y cinemáticas, pero va muy por debajo de los 30 FPS
> de PS3 y hay fallos conocidos (más abajo).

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

- Android 10 o superior, **ARM64**, con CPU **ARMv8.2** o más nueva (Snapdragon 845, Exynos 990, Helio G90, Dimensity
  o posteriores).
- **Vulkan**. Probado en Mali-G68 (Galaxy A54) y Mali-G720 (POCO X7 Pro).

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

- **Guardar un informe**: crea un `.zip` con tus opciones y las tres últimas partidas, para contar un fallo. No se envía
  a nadie.
- **Borrar los efectos preparados**: solo si ves colores o formas raras después de actualizar. La siguiente partida
  vuelve a dar tirones mientras los prepara; las partidas guardadas no se tocan.
- Preguntas frecuentes y las licencias del software libre que usa la app.

---

## Rendimiento

En un **Samsung Galaxy A54** (Exynos 1380, Mali-G68) va a unos **6–11 FPS** a 720p con sombras, según la zona, y baja a
**4–6 FPS** en las más pesadas. En un **POCO X7 Pro** iba a unos **10–15 FPS** con sombras (medido con una versión
anterior a la 1.0.0). El juego llega como mucho a 30 FPS, como en PS3.

Lo que más ayuda es quitar las **sombras en movimiento** (Equilibrado, el de fábrica) o elegir **Fluidez**.

---

## Problemas conocidos

- **Va lento**: no llega a 30 FPS en ningún teléfono probado, y en las zonas más pesadas baja a 4–6 FPS en el A54.
- Tirones la primera vez en cada zona mientras se preparan los efectos. Se guardan: en los sitios por los que ya
  pasaste hay menos.
- En un teléfono que dibuja pocos fotogramas, la imagen de una escena puede quedarse atrás de las voces.
- Algún destello negro breve al empezar una escena.
- Solo funciona con la versión europea BCES01741 1.00.
- Probado solo en un Galaxy A54 y un POCO X7 Pro.

---

## Créditos y licencia

Este port parte de **[GoW-Ascension-Recomp](https://github.com/bc160201983/GoW-Ascension-Recomp), de BilalReloaded**,
que hizo el trabajo de fondo: la recompilación estática de God of War: Ascension desde el ejecutable de PS3 y la versión
de Windows con Direct3D 12, sobre el runtime **ps3recomp**. La adaptación a Android ARM64, el renderizador Vulkan para
GPU móviles, el sonido con AAudio, las cinemáticas, los controles táctiles, la app y las optimizaciones para teléfonos
son el añadido de este repositorio.

El desarrollo de este port fue asistido con IA.

También se apoya en **FFmpeg** (solo el decodificador MPEG-2 de las cinemáticas) y en **glslang**, de Khronos, para los
shaders.

El código de GoW-Ascension-Recomp y de ps3recomp se distribuye bajo MIT. Las dependencias conservan sus licencias,
recogidas en [licenses/README.md](licenses/README.md) y en **Ayuda → Licencias** de la app.

God of War es una marca de Sony Interactive Entertainment. Este proyecto de aficionados no está afiliado ni respaldado
por Sony Interactive Entertainment ni por Santa Monica Studio, y no incluye datos del juego.
