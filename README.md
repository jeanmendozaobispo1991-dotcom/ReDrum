# ReDrum

Plugin VST3 que **reconoce los sonidos de un loop de percusión de mala calidad** y lo **rearma con tus propios samples**, respetando el ritmo y la fuerza de cada golpe.

![Interfaz](docs/captura.png)

## Qué hace

1. Cargas un loop de percusión (WAV, MP3, FLAC, AIFF u OGG; hasta 2 minutos).
2. El plugin lo analiza y te dice **cuántos sonidos distintos tiene** y en cuántos golpes:
   *"Se detectaron 6 sonidos distintos en 26 golpes"*.
3. Crea **una casilla por cada sonido**, con un nombre según cómo suena:
   Kick, 808, Snare, Clap, Rim / Clave, Hi-Hat cerrado, Hi-Hat abierto, Platillo, Tom, Conga / Bongo, Shaker o Percusión.
   Si el nombre no es correcto, lo cambias en la lista desplegable.
4. En cada casilla puedes **oír el sonido original** y **cargar tu sample** de buena calidad (arrastrándolo o con un clic).
5. El plugin genera el loop nuevo: cada golpe se reemplaza por tu sample, en el mismo momento y con la misma fuerza.
6. Exportas el resultado como **WAV** o como **MIDI** (una nota por sonido, con velocidad), o lo **arrastras directo a tu DAW**.

### Golpes dobles
Si dos sonidos suenan a la vez (por ejemplo, kick + hi-hat), el plugin intenta separarlos y pone los dos samples.
Funciona mejor cuando cada sonido también aparece solo en alguna parte del loop.

### Corregir a mano
La IA puede equivocarse, así que puedes editar el resultado sobre la forma de onda:
- **Clic en un punto de color**: cambiar ese golpe a otro sonido, borrarlo o escucharlo.
- **Clic en un espacio vacío**: agregar un golpe nuevo de cualquier sonido.

### Controles
| Control | Para qué sirve |
|---|---|
| Sensibilidad de golpes | Más alto detecta también los golpes suaves (ghost notes). Si aparecen golpes falsos, bájala. |
| Separación de sonidos | Más alto separa en más sonidos distintos; más bajo junta los parecidos. Si un mismo kick sale en dos casillas, bájala. |
| Golpes dobles | Activa o desactiva la separación de sonidos simultáneos. |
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

1. **Detección de golpes**: flujo espectral sobre un espectrograma en escala mel, con umbral adaptativo. Luego ubica el inicio exacto de cada ataque (precisión menor a 1 ms).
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
./build/AnalyzerTest_artefacts/Release/AnalyzerTest mi_loop.wav  # ver qué detecta en tu loop
```
