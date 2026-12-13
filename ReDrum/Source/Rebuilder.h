#pragma once

#include <juce_audio_basics/juce_audio_basics.h>
#include <functional>
#include <map>
#include <vector>

// Rehace un loop usando samples como guia (idea tipo Melodyne):
//  1. Cada articulacion (un golpe de un tambor) se prueba en varias afinaciones como plantilla
//     tiempo-frecuencia, y el loop se explica como suma de esas plantillas (NMFD).
//  2. Se eligen las afinaciones que mejor encajan y se sacan los golpes de cada instrumento.
//  3. Cada sample se adapta (afinacion + EQ automatico), se elige la capa de fuerza segun el golpe,
//     se alternan tomas, se alinea con el ataque original y cada tambor corta su sonido anterior.
namespace redrum
{

using Mono = std::vector<float>;

// Una forma de tocar un tambor, con capas de fuerza (v1, v2...) y tomas (rr1, rr2...).
struct Articulation
{
    juce::String name;                      // p.ej. "Conga_HitN" o "Conga_17_Grave"
    std::map<int, std::vector<Mono>> layers; // capa -> tomas (ya a la frecuencia del loop)
    bool fromLibrary = false;
};

struct SampleSet
{
    double sampleRate = 44100.0;
    std::vector<Articulation> arts;
    // agrega un archivo de audio (ya leido) usando su nombre para la capa y la toma
    void add (const juce::String& fileName, const juce::AudioBuffer<float>& audio, double rate, bool library);
    void sortByName();
};

// Un instrumento del rehecho = una articulacion en una afinacion.
struct RebuildInstrument
{
    juce::String name;          // nombre visible
    int art = -1;               // indice en SampleSet::arts
    int semitones = 0;
    juce::String family;        // "kick", "ruido" o "tonal"
    juce::String drum;          // tambor (para que un golpe corte el anterior)
    float bandLo = 30, bandHi = 16000;
    std::vector<float> eqDb;    // curva de EQ por banda
    std::map<int, std::vector<Mono>> adapted; // capa -> tomas afinadas y ecualizadas
    float volume = 1.0f;
};

struct RebuildHit
{
    double time = 0;   // segundos (posicion del ataque en el loop)
    int inst = -1;
    float rel = 1.0f;  // fuerza relativa (1 = el golpe mas fuerte de ese instrumento)
};

// Un golpe del original donde el resultado se queda corto (falta un sample adecuado).
struct MissingSound
{
    double time = 0;
    juce::String region;       // "graves", "medios" o "agudos"
    float deficitDb = 0;
    float pitchHz = 0;         // nota dominante de lo que falta (0 si no tiene nota)
};

struct RebuildResult
{
    double sampleRate = 44100.0;
    juce::int64 length = 0;
    std::vector<double> onsets;           // ataques del original
    std::vector<RebuildInstrument> insts;
    std::vector<RebuildHit> hits;
    std::vector<MissingSound> missing;
    juce::String log;                     // detalle del proceso (para pruebas)
    bool valid() const { return length > 0 && ! insts.empty(); }
};

struct RebuildSettings
{
    float sensitivity = 0.5f;   // 0..1 (mas alto = acepta golpes mas suaves)
    bool choke = true;          // cada golpe corta el sonido anterior del mismo tambor
    bool dynamics = true;       // capas y volumen segun la fuerza de cada golpe
    bool adaptEq = true;
};

RebuildResult rebuild (const Mono& loop, double sampleRate, const SampleSet& samples, const RebuildSettings& settings,
                       const std::function<bool()>& shouldExit = {},
                       const std::function<void (const juce::String&)>& progress = {});

// Genera el loop rehecho (mono, misma frecuencia y largo que el original).
Mono renderRebuild (const RebuildResult& r, const Mono& loop, const RebuildSettings& settings);

// Busca que le falta al resultado comparado con el original, golpe por golpe.
std::vector<MissingSound> findMissing (const RebuildResult& r, const Mono& loop, const Mono& rendered);

// Ataques de un audio (precision ~0.4 ms).
std::vector<double> detectOnsets (const Mono& x, double sampleRate);

} // namespace redrum
