# ReDrum

Plugin VST3 que **reconoce los sonidos de un loop de percusión de mala calidad** y lo **rearma con tus propios samples**, respetando el ritmo y la fuerza de cada golpe.

![Interfaz](docs/captura.png)

## Qué hace

1. Cargas un loop de percusión (WAV, MP3, FLAC, AIFF u OGG; hasta 1 minuto).
2. **Separa el loop en stems**: Kick, Snare/Clap, Hi-Hats/Platillos, Percusión (congas, toms) y Resto (bajo, melodías).
3. Analiza cada stem por separado y te dice **cuántos sonidos distintos tiene** y en cuántos golpes:
   *"Se detectaron 6 sonidos distintos en 26 golpes"*.
4. Crea **una casilla por cada sonido**, con un nombre según cómo suena:
   Kick, 808, Snare, Clap, Rim / Clave, Hi-Hat cerrado, Hi-Hat abierto, Platillo, Tom, Conga / Bongo, Shaker o Percusión.
   Si el nombre no es correcto, lo cambias en la lista desplegable.
5. En cada casilla puedes **oír el sonido original** y **cargar tu sample** de buena calidad (arrastrándolo o con un clic).
6. El plugin genera el loop nuevo: cada golpe se reemplaza por tu sample, en el mismo momento y con la misma fuerza.
7. Exportas el resultado como **WAV** o como **MIDI** (una nota por sonido, con velocidad), o lo **arrastras directo a tu DAW**.

### Separador de stems
Antes de reconocer los golpes, el plugin separa el loop en 5 stems. Así cada golpe se analiza **sin lo que suena encima**
(el bajo, la melodía o el hi-hat que cae junto al kick), y un mismo kick ya no aparece como 3 kicks distintos.
- **Oír stems**: escucha cada stem para ver qué quedó en cada uno (clic otra vez para detener).
- **Exportar stems**: guarda los 5 stems como WAV en la carpeta que elijas.
- Si un loop se analiza mejor sin separar, apaga **Separar stems**; entonces se activa **Golpes dobles**, que intenta
  separar los sonidos simultáneos de otra forma.

### Reconocimiento por repetición (tipo Melodyne)
En un loop los sonidos se repiten: el mismo kick suena muchas veces, y solo cambia que a veces trae una conga o un
hi-hat encima. Con **Por repetición** activado, el plugin aprende la "huella" de cada sonido a partir de lo que tienen
en común sus repeticiones (primero los sonidos que aparecen solos, y luego los resta de los demás, como pelar capas).
Después vuelve a explicar cada golpe del loop con esas huellas, así un golpe que es kick + hi-hat queda como los dos.

### Vista por sonidos y corrección a mano
Debajo de la forma de onda hay una fila por sonido y un bloque por golpe (más alto = más fuerte). Los golpes que
suenan a la vez quedan alineados uno encima del otro.
- **Clic en un bloque**: escuchar ese sonido.
- **Arrastrar un bloque** a otra fila: cambiarlo de sonido. De lado: moverlo en el tiempo.
- **Doble clic en un espacio vacío** de una fila: agregar un golpe de ese sonido.
- **Clic derecho** o tecla **Supr**: borrar el golpe (o cambiarlo de sonido desde el menú).
- En la forma de onda de arriba también puedes hacer clic en los puntos de color o en un espacio vacío.

### Controles
| Control | Para qué sirve |
|---|---|
| Sensibilidad de golpes | Más alto detecta también los golpes suaves (ghost notes). Si aparecen golpes falsos, bájala. |
| Separación de sonidos | Más alto separa en más sonidos distintos; más bajo junta los parecidos. Si un mismo kick sale en dos casillas, bájala. |
| Separar stems | Separa el loop en stems antes de analizar (recomendado). |
| Por repetición | Reconoce cada golpe con la huella aprendida de las repeticiones de cada sonido (recomendado). |
| Golpes dobles | Solo sin stems: intenta separar sonidos simultáneos (kick + hi-hat). |
| Original / Nuevo | Compara el loop original con el rehecho. |
| Seguir al DAW | Cuando el DAW reproduce, el loop suena sincronizado con la línea de tiempo. |
| Dinámica | Respeta la fuerza de cada golpe. Apágalo para que todos suenen igual. |
| Colas al inicio | Las colas que pasan del final suenan al inicio, para que el loop se repita sin cortes. |
| BPM (MIDI) | Tempo para el archivo MIDI. Toma el del DAW o lo calcula a partir de la duración del loop. |

El proyecto del DAW guarda el loop, las casillas, tus samples y los golpes que corregiste (se guardan las rutas de los archivos, así que no los muevas de carpeta).

## Cómo se instala (Windows)

1. Entra a la pestaña **Actions** de este repositorio y abre la última compilación en verde.
2. Descarga el artefacto **ReDrum-Windows-VST3** y descomprímelo.
3. Copia la carpeta `ReDrum.vst3` en `C:\Program Files\Common Files\VST3\`.
4. En tu DAW, vuelve a escanear los plugins. ReDrum aparece como efecto (categoría Tools).

También está **ReDrum-Windows-Standalone**, una versión que funciona sin DAW.

## Cómo funciona por dentro

No usa una red neuronal ni internet; todo se calcula en tu PC en uno o dos segundos:

0. **Separación de stems**: primero separa lo sostenido (bajo, acordes) de lo percusivo con filtros de mediana.
   Después divide la percusión con **NMFD** (factorización no negativa convolutiva, aprendizaje no supervisado):
   parte de 4 plantillas (kick, snare, hi-hat, percusión tonal) que se adaptan a cómo suena tu loop, y reconstruye
   cada stem con máscaras de Wiener. Los golpes se detectan en las activaciones de cada stem, y se descartan las
   fugas (un golpe débil en un stem que coincide con uno fuerte en otro stem cercano en frecuencia).
0b. **Reconocimiento por repetición**: con los golpes que encontraron los stems, aprende una plantilla
   tiempo-frecuencia (~150 ms) por sonido usando un percentil bajo entre sus repeticiones, restando antes los
   sonidos ya conocidos que suenan a la vez. Luego hace NMFD con esas plantillas fijas (más 2 componentes libres para
   bajo y ruido) sobre todo el loop, y toma los picos de cada activación como golpes de ese sonido.
1. **Detección de golpes**: flujo espectral sobre un espectrograma en escala mel, con umbral adaptativo (sin stems). Luego ubica el inicio exacto de cada ataque (precisión menor a 1 ms).
2. **Huella de cada golpe**: espectro en 4 tramos de tiempo (0 a 120 ms), restando lo que ya sonaba antes del golpe (colas de otros sonidos).
3. **Agrupamiento**: agrupamiento jerárquico (aprendizaje no supervisado). Golpes parecidos se juntan y **el número de sonidos sale solo**.
4. **Golpes dobles**: revisa golpe por golpe si encima del sonido principal hay otro sonido conocido.
5. **Nombre**: reparte la energía en graves, medios y agudos, mide la caída y cuánto ruido tiene el sonido para decidir si es kick, snare, hi-hat, etc.

## Compilar desde el código

Necesitas CMake 3.22 o más nuevo y Visual Studio 2022 (Windows), Xcode (Mac) o GCC/Clang (Linux). JUCE 8 se descarga solo.

```
cmake -S ReDrum -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release --target ReDrum_VST3
```

Prueba del analizador (crea un loop sintético degradado y comprueba lo que detecta):

```
cmake -S ReDrum -B build -DREDRUM_TESTS=ON
cmake --build build --config Release --target AnalyzerTest
./build/AnalyzerTest_artefacts/Release/AnalyzerTest            # prueba sintética
REDRUM_HARD=1 ./build/AnalyzerTest_artefacts/Release/AnalyzerTest  # con bajo y acordes debajo
./build/AnalyzerTest_artefacts/Release/AnalyzerTest mi_loop.wav  # ver qué detecta en tu loop
./build/AnalyzerTest_artefacts/Release/AnalyzerTest --stems mi_loop.wav  # guardar los stems de tu loop
```
