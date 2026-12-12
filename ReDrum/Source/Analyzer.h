#pragma once

#include <juce_audio_basics/juce_audio_basics.h>
#include <vector>
#include <functional>

namespace redrum
{

// Un golpe detectado en el loop.
struct Hit
{
    juce::int64 position = 0;  // muestra donde empieza el golpe (en la frecuencia del loop)
    float gain = 1.0f;         // fuerza relativa (1 = el golpe mas fuerte de su sonido)
    int sound = -1;            // indice del sonido (casilla) al que pertenece
    float level = 0;           // nivel absoluto en su stem (uso interno del analisis)
};

// Un sonido distinto encontrado en el loop (una casilla).
struct Sound
{
    juce::String label;        // nombre sugerido: Kick, Snare, Hi-Hat cerrado...
    juce::String category;     // categoria base sin numero (para el MIDI)
    int count = 0;             // cuantos golpes tiene
    int exampleHit = -1;       // indice de un golpe tipico para escucharlo
    double decayMs = 0;        // caida estimada
    float lowFrac = 0, midFrac = 0, highFrac = 0; // reparto de energia
    double centroidHz = 0;
    int stem = -1;             // stem donde se encontro (-1 = sin separar)
};

struct Analysis
{
    double sampleRate = 44100.0;
    juce::int64 length = 0;
    std::vector<Hit> hits;     // ordenados por posicion
    std::vector<Sound> sounds; // ordenados: kick, snare, clap, hats, ...
    int combinedHits = 0;      // golpes que eran dos sonidos a la vez
    std::vector<juce::AudioBuffer<float>> stems; // Kick, Snare, Hats, Resto (si se separo)
};

struct AnalysisSettings
{
    float sensitivity = 0.5f;  // 0..1: mas alto = detecta golpes mas suaves
    float separation  = 0.4f;  // 0..1: mas alto = separa en mas sonidos distintos
    bool splitSimultaneous = true; // separar golpes dobles (kick + hi-hat a la vez) sin stems
    bool separateStems = true;     // separar en stems antes de analizar (recomendado)
    bool refitByRepetition = true; // reconocer cada golpe con la huella aprendida de las repeticiones
};

// Analiza un loop (mono). Puede tardar un poco: llamar fuera del hilo de audio.
Analysis analyse (const juce::AudioBuffer<float>& mono, double sampleRate,
                  const AnalysisSettings& settings,
                  std::function<bool()> shouldExit = {});

// Recalcula cantidad de golpes y golpe de ejemplo de cada sonido (tras editar golpes).
void updateCounts (Analysis& a);

struct Replacement
{
    const juce::AudioBuffer<float>* buffer = nullptr; // sample del usuario (o nullptr)
    double sampleRate = 44100.0;
    float volume = 1.0f;
};

// Rearma el loop con los samples de reemplazo (uno por sonido).
// outRate: frecuencia de salida. wrapTails: las colas que pasan del final vuelven al inicio.
juce::AudioBuffer<float> render (const Analysis& a,
                                 const std::vector<Replacement>& replacements,
                                 double outRate, bool useDynamics, bool wrapTails);

// Fragmento del loop original con un golpe de ejemplo de un sonido (para escucharlo).
juce::AudioBuffer<float> extractExample (const Analysis& a, const juce::AudioBuffer<float>& loop, int soundIndex);

// Remuestreo simple de alta calidad (Lagrange) a otra frecuencia.
juce::AudioBuffer<float> resample (const juce::AudioBuffer<float>& in, double fromRate, double toRate);

// Nota MIDI General MIDI sugerida para una categoria.
int midiNoteFor (const juce::String& category);

// Lista de nombres que el usuario puede elegir en cada casilla.
juce::StringArray categoryNames();

} // namespace redrum
