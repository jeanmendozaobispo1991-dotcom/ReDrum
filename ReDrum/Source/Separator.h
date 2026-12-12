#pragma once

#include <juce_audio_basics/juce_audio_basics.h>
#include <functional>
#include <vector>

namespace redrum
{

// Stems que produce el separador.
enum StemIndex { stemKick = 0, stemSnare = 1, stemHats = 2, stemPerc = 3, stemRest = 4, numStems = 5 };

struct Stems
{
    std::vector<juce::AudioBuffer<float>> audio;   // numStems buffers mono, mismo largo que el loop
    std::vector<std::vector<float>> activation;    // por stem de percusion (0..3): fuerza del golpe en cada cuadro
    int hop = 512;                                 // muestras por cuadro de 'activation'
    int fftSize = 2048;
    // espectrograma de la parte percusiva agrupado en bandas (para reconocer por repeticion)
    std::vector<float> percBands;                  // frames * numBands, energia lineal
    int numBands = 0, numFrames = 0;
    bool valid() const { return audio.size() == numStems; }
};

juce::String stemName (int stem);

// Separa un loop mono en Kick, Snare/Clap, Hi-hats/Platillos, Percusion (congas, toms) y Resto (bajo, melodias...).
//  1. Separacion armonica/percusiva (filtros de mediana) para quitar lo sostenido.
//  2. NMFD (factorizacion no negativa convolutiva) con 4 plantillas iniciales que se
//     adaptan al loop: aprende como suena el kick, el snare y los hats de este loop.
//  3. Mascaras de Wiener y reconstruccion de cada stem.
Stems separate (const juce::AudioBuffer<float>& mono, double sampleRate, bool removeHarmonic,
                const std::function<bool()>& shouldExit = {});

} // namespace redrum
