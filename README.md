# ReDrum

Plugin VST3 que **rehace un loop de percusión de mala calidad con tus samples**, usando el loop original como guía:
mismo ritmo, mismo swing y misma dinámica, pero con el sonido limpio de tus samples.

![Interfaz](docs/captura.png)

## Cómo se usa

1. **Cargar loop**: el loop de percusión de mala calidad (WAV, MP3, FLAC, AIFF u OGG; hasta 1 minuto).
2. **Agregar samples**: tus samples (kick, congas, güiro…), sueltos o una carpeta entera. También puedes arrastrarlos
   a la ventana. Si sueltas un archivo sobre la forma de onda, se usa como loop.
3. **Rehacer**: el plugin hace todo solo y en unos segundos tienes el loop nuevo.

Además trae una **biblioteca de percusión incluida** (congas, quinto, tumba, bongós y güiro, libre de derechos) para
completar los sonidos que no tengas. Se puede desactivar.

## Qué hace al presionar "Rehacer"

1. **Encuentra cada golpe** del loop con su momento exacto (swing incluido).
2. **Busca cada sample dentro del loop** (también afinado ±4 semitonos), aunque suenen otros encima, y elige en cada
   golpe el sample y la forma de tocar que más se parecen (abierto, apagado, etc.).
3. **Adapta cada sample** al sonido del original: lo afina, le aplica un EQ automático, usa la capa de fuerza adecuada
   (suave / medio / fuerte) y va alternando tomas para que suene orgánico.
4. **Arma el loop nuevo**: cada sample se alinea con el ataque del original y cada tambor corta el sonido anterior,
   como un percusionista real.
5. **Te avisa si faltan samples**: compara el resultado con el original y marca los golpes donde a tus samples les
   falta algo (por ejemplo "1,66 s: medios, ~830 Hz"). Con **Oír lo que falta** escuchas esos golpes del original para
   saber qué sample buscar.

## Revisar y corregir

- **Original / Nuevo**: compara los dos.
- **Vista por sonidos**: una fila por sonido y un bloque por golpe (más alto = más fuerte). Clic = escuchar,
  arrastrar = cambiar de sonido o de lugar, doble clic en un espacio vacío = agregar, clic derecho o Supr = borrar.
- **Filas de abajo**: de qué sample sale cada sonido, cuántos golpes tiene, escuchar el original o el sample adaptado,
  y volumen.
- **Dinámica**: respeta la fuerza de cada golpe. **Cortar sonido anterior**: un golpe apaga lo que seguía sonando en
  el mismo tambor.
- **Exportar WAV / MIDI** o **arrastrar** el resultado directo al DAW.

El proyecto del DAW guarda el loop, tus samples (las rutas), los volúmenes y los golpes que corregiste.

## Instalar (Windows)

1. Pestaña **Actions** de este repositorio → última compilación en verde.
2. Descarga **ReDrum-Windows-VST3** y descomprímelo.
3. Copia `ReDrum.vst3` en `C:\Program Files\Common Files\VST3\` y vuelve a escanear plugins en tu DAW.

También está **ReDrum-Windows-Standalone** para usarlo sin DAW.

## Cómo funciona por dentro

Todo se calcula en tu PC, sin internet ni redes neuronales:

- **Ataques**: flujo espectral y búsqueda del inicio exacto en bloques de 32 muestras (~0,4 ms).
- **Reconocimiento con tus samples**: cada articulación, en 9 afinaciones, es una plantilla tiempo-frecuencia de
  250 ms en 160 bandas. El loop se explica como suma de plantillas desplazadas en el tiempo (**NMFD**, factorización
  no negativa convolutiva) con 2 componentes libres para lo que no es ningún sample. Una segunda pasada usa solo las
  afinaciones elegidas; los picos de cada activación son los golpes de ese sonido.
- **Adaptación**: EQ por bandas a partir de lo que el loop atribuye a cada sample (máximo ±12 dB), afinación por
  remuestreo, capas de fuerza y tomas alternadas.
- **Alineación**: por correlación de las subidas de energía en la banda de cada instrumento (±30 ms).
- **Faltantes**: energía nueva de cada golpe en graves, medios y agudos, original vs. resultado (≥ 8 dB de diferencia
  en una zona con al menos 25 % de la energía).

## Biblioteca incluida

Los sonidos de `ReDrum/Library` vienen de la **Versilian Community Sample Library** (CC0, dominio público).
Ver `ReDrum/Library/README.md`.

## Compilar y probar

Necesitas CMake 3.22+ y Visual Studio 2022 (Windows), Xcode (Mac) o GCC/Clang (Linux). JUCE 8 se descarga solo.

```
cmake -S ReDrum -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release --target ReDrum_VST3
```

Pruebas:

```
cmake -S ReDrum -B build -DREDRUM_TESTS=ON
cmake --build build --config Release --target RebuildTest
./build/RebuildTest_artefacts/Release/RebuildTest --sintetico ReDrum/Library          # loop con golpes conocidos
./build/RebuildTest_artefacts/Release/RebuildTest mi_loop.wav salida.wav mis_samples/ ReDrum/Library
```
