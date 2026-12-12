// Prueba del analizador de ReDrum.
//  - Sin argumentos: genera un loop sintetico degradado con golpes conocidos y mide el resultado.
//  - Con un archivo:  AnalyzerTest loop.wav [salida.wav]  muestra lo que detecta.
#include "../Source/Analyzer.h"
#include "../Source/Separator.h"
#include <juce_audio_formats/juce_audio_formats.h>
#include <random>
#include <map>
#include <set>
#include <tuple>

using namespace redrum;

namespace
{
std::mt19937 rng (1234);
float noise() { static std::uniform_real_distribution<float> d (-1.0f, 1.0f); return d (rng); }

struct OnePole { float a = 0, z = 0; float lp (float x) { z += a * (x - z); return z; } };
float coef (double fc, double sr) { return (float) (1.0 - std::exp (-2.0 * juce::MathConstants<double>::pi * fc / sr)); }

juce::AudioBuffer<float> makeSound (const juce::String& type, double sr)
{
    const int n = (int) (sr * 0.8);
    juce::AudioBuffer<float> b (1, n);
    auto* x = b.getWritePointer (0);
    double phase = 0;
    OnePole lp1, lp2, hp1;
    for (int i = 0; i < n; ++i)
    {
        const double t = i / sr;
        float v = 0;
        if (type == "kick")
        {
            const double f = 50 + 110 * std::exp (-t * 30);
            phase += 2 * juce::MathConstants<double>::pi * f / sr;
            v = (float) (std::sin (phase) * std::exp (-t * 9) + 0.3 * std::exp (-t * 400) * noise());
        }
        else if (type == "snare")
        {
            phase += 2 * juce::MathConstants<double>::pi * 190 / sr;
            lp1.a = coef (6000, sr); hp1.a = coef (900, sr);
            const float nz = noise(); const float l = lp1.lp (nz); const float h = l - hp1.lp (l);
            v = (float) (0.5 * std::sin (phase) * std::exp (-t * 30) + 0.9 * h * std::exp (-t * 18));
        }
        else if (type == "hat" || type == "openhat")
        {
            hp1.a = coef (7000, sr);
            const float nz = noise(); const float h = nz - hp1.lp (nz);
            v = (float) (0.7 * h * std::exp (-t * (type == "hat" ? 70 : 9)));
        }
        else if (type == "clap")
        {
            lp1.a = coef (2500, sr); hp1.a = coef (800, sr);
            const float nz = noise(); const float l = lp1.lp (nz); const float h = l - hp1.lp (l);
            double env = std::exp (-t * 25);
            for (double o : { 0.0, 0.011, 0.022 }) if (t >= o && t < o + 0.01) env += std::exp (-(t - o) * 300);
            v = (float) (1.3 * h * env);
        }
        else if (type == "conga")
        {
            const double f = 330 + 60 * std::exp (-t * 60);
            phase += 2 * juce::MathConstants<double>::pi * f / sr;
            v = (float) (0.8 * std::sin (phase) * std::exp (-t * 14));
            if (std::getenv ("REDRUM_SLAP") != nullptr)
            {
                // ataque brillante como el slap de una conga real (ruido 1.5-7 kHz)
                lp1.a = coef (7000, sr); hp1.a = coef (1500, sr);
                const float nz = noise(); const float l = lp1.lp (nz); const float h = l - hp1.lp (l);
                v += (float) (0.9 * h * std::exp (-t * 60));
            }
        }
        x[i] = v;
    }
    return b;
}

struct TrueHit { juce::int64 pos; juce::String type; float vel; };

void report (const Analysis& a)
{
    std::printf ("Golpes detectados: %d   Sonidos distintos: %d   (golpes dobles separados: %d)\n",
                 (int) a.hits.size(), (int) a.sounds.size(), a.combinedHits);
    for (size_t s = 0; s < a.sounds.size(); ++s)
    {
        const auto& so = a.sounds[s];
        std::printf ("  [%zu] %-16s x%-3d  caida %.0f ms  graves %.2f medios %.2f agudos %.2f\n", s,
                     so.label.toRawUTF8(), so.count, so.decayMs, so.lowFrac, so.midFrac, so.highFrac);
    }
}

int syntheticTest (float sep)
{
    const double sr = std::getenv ("REDRUM_SR") ? juce::String (std::getenv ("REDRUM_SR")).getDoubleValue() : 44100.0;
    const juce::StringArray types { "kick", "snare", "hat", "openhat", "clap", "conga" };
    std::map<juce::String, juce::AudioBuffer<float>> clean;
    for (auto& t : types) clean[t] = makeSound (t, sr);

    // patron de 2 compases a 96 bpm en semicorcheas
    const double sixteenth = 60.0 / 96.0 / 4.0;
    std::vector<TrueHit> truth;
    std::uniform_real_distribution<float> vel (0.6f, 1.0f);
    for (int step = 0; step < 32; ++step)
    {
        const auto pos = (juce::int64) (step * sixteenth * sr);
        const int s = step % 16;
        if (s == 0 || s == 10 || (step == 23)) truth.push_back ({ pos, "kick", vel (rng) });
        if (s == 4 || s == 12) truth.push_back ({ pos, (step < 16 ? "snare" : (s == 4 ? "snare" : "clap")), vel (rng) });
        if (s % 2 == 0 && s != 14) truth.push_back ({ pos, "hat", vel (rng) * 0.7f });
        if (s == 14) truth.push_back ({ pos, "openhat", vel (rng) * 0.6f });
        if (s == 7 || s == 11 || s == 15) truth.push_back ({ pos + (juce::int64) (0.004 * sr), "conga", vel (rng) * 0.8f });
    }
    const int len = (int) (32 * sixteenth * sr);
    juce::AudioBuffer<float> loop (1, len);
    loop.clear();
    for (auto& h : truth)
    {
        const auto& src = clean[h.type];
        for (int i = 0; i < src.getNumSamples(); ++i)
            loop.getWritePointer (0)[(h.pos + i) % len] += src.getSample (0, i) * h.vel;
    }

    // modo dificil: bajo sostenido y acordes debajo de la bateria (como un loop sacado de una cancion)
    if (std::getenv ("REDRUM_HARD") != nullptr)
    {
        const double notes[] = { 55.0, 55.0, 65.41, 49.0, 55.0, 73.42, 65.41, 49.0 };
        const double chord[][3] = { { 220.0, 261.6, 329.6 }, { 196.0, 246.9, 293.7 } };
        for (int i = 0; i < len; ++i)
        {
            const double t = i / sr;
            const int beat = (int) (t / (sixteenth * 4));
            const double tb = t - beat * sixteenth * 4;
            const double f = notes[beat % 8];
            // bajo: ataque suave, sostenido
            const double env = std::min (1.0, tb / 0.02) * (0.6 + 0.4 * std::exp (-tb * 3));
            float v = (float) (0.45 * env * (std::sin (2 * juce::MathConstants<double>::pi * f * t)
                                             + 0.3 * std::sin (2 * juce::MathConstants<double>::pi * 2 * f * t)));
            // pad de acordes (cambia cada compas)
            const auto& ch = chord[(int) (t / (sixteenth * 16)) % 2];
            for (double cf : ch)
            {
                const double ph = std::fmod (cf * t, 1.0);
                v += (float) (0.06 * (2.0 * ph - 1.0) * (0.8 + 0.2 * std::sin (t * 3)));
            }
            loop.getWritePointer (0)[i] += v;
        }
    }

    // degradar: filtro a 9 kHz, saturacion, 8 bits, ruido, como un audio de mala calidad
    OnePole lpa, lpb; lpa.a = lpb.a = coef (9000, sr);
    for (int i = 0; i < len; ++i)
    {
        float v = lpb.lp (lpa.lp (loop.getSample (0, i)));
        v = std::tanh (1.8f * v) / 1.8f;
        v = std::round (v * 127.0f) / 127.0f;
        v += 0.006f * noise();
        loop.setSample (0, i, v);
    }

    AnalysisSettings st; st.separation = sep;
    st.refitByRepetition = std::getenv ("REDRUM_NOREFIT") == nullptr;
    auto a = analyse (loop, sr, st);
    report (a);

    // evaluar: tipo real de cada sonido = el mas votado en posiciones con un solo golpe real
    const auto tol = (juce::int64) (0.006 * sr);
    auto truthAt = [&] (juce::int64 p) { juce::StringArray t; for (auto& x : truth) if (std::abs (x.pos - p) <= tol) t.add (x.type); return t; };
    std::map<int, std::map<juce::String, int>> votes;
    for (auto& h : a.hits)
    {
        auto t = truthAt (h.position);
        if (t.size() == 1) votes[h.sound][t[0]] += 2;
        else for (auto& ty : t) votes[h.sound][ty] += 1;
    }
    // asignacion sonido -> tipo real: primero las parejas con mas votos y sin repetir tipo;
    // los sonidos que quedan toman su tipo mas votado (puede haber dos casillas del mismo tipo)
    std::map<int, juce::String> soundType;
    {
        std::vector<std::tuple<int, int, juce::String>> pairs;
        for (auto& [s, m] : votes) for (auto& [ty, n] : m) pairs.push_back ({ n, s, ty });
        std::sort (pairs.begin(), pairs.end(), [] (auto& x, auto& y) { return std::get<0> (x) > std::get<0> (y); });
        std::set<juce::String> usedTypes;
        for (auto& [n, s, ty] : pairs)
            if (soundType.count (s) == 0 && usedTypes.count (ty) == 0) { soundType[s] = ty; usedTypes.insert (ty); }
        for (auto& [s, m] : votes)
            if (soundType.count (s) == 0) { int bn = 0; for (auto& [ty, n] : m) if (n > bn) { bn = n; soundType[s] = ty; } }
    }
    int okHits = 0, wrongHits = 0, falseHits = 0;
    for (auto& h : a.hits)
    {
        auto t = truthAt (h.position);
        if (t.isEmpty()) ++falseHits; else if (t.contains (soundType[h.sound])) ++okHits; else ++wrongHits;
    }
    int covered = 0; double terr = 0;
    for (auto& x : truth)
    {
        bool found = false;
        for (auto& h : a.hits)
            if (std::abs (h.position - x.pos) <= tol && soundType[h.sound] == x.type) { ++covered; found = true; terr += std::abs (h.position - x.pos) / sr * 1000; break; }
        if (! found && std::getenv ("REDRUM_MISSING")) std::printf ("   FALTA %.3f %s\n", x.pos / sr, x.type.toRawUTF8());
    }
    std::printf ("Golpes reales: %d | reconstruidos con el sonido correcto: %d | golpes con sonido equivocado: %d | falsos: %d | error de tiempo medio: %.2f ms\n",
                 (int) truth.size(), covered, wrongHits, falseHits, covered ? terr / covered : 0.0);
    std::printf ("Sonido -> tipo real: ");
    for (auto& [s, ty] : soundType) std::printf ("[%d]=%s ", s, ty.toRawUTF8());
    std::printf ("\n");
    (void) okHits;
    if (std::getenv ("REDRUM_VERBOSE"))
        for (auto& h : a.hits)
            std::printf ("   %.3f  %-16s real: %s\n", h.position / sr, a.sounds[(size_t) h.sound].label.toRawUTF8(), truthAt (h.position).joinIntoString ("+").toRawUTF8());

    // render con las versiones limpias como reemplazo
    std::vector<Replacement> reps (a.sounds.size());
    for (auto& [s, ty] : soundType) reps[(size_t) s] = { &clean[ty], sr, 1.0f };
    auto outBuf = render (a, reps, 48000.0, true, true);
    std::printf ("Render: %d canales, %d muestras a 48 kHz\n", outBuf.getNumChannels(), outBuf.getNumSamples());

    juce::WavAudioFormat wav;
    // samples "buenos" para probar el plugin
    for (auto& [ty, buf] : clean)
    {
        juce::File f = juce::File::getCurrentWorkingDirectory().getChildFile ("sample_" + ty + ".wav");
        f.deleteFile();
        std::unique_ptr<juce::AudioFormatWriter> w (wav.createWriterFor (new juce::FileOutputStream (f), sr, 1, 24, {}, 0));
        if (w) w->writeFromAudioSampleBuffer (buf, 0, buf.getNumSamples());
    }
    for (auto [name, buf, rate] : { std::tuple { "test_loop_malo.wav", &loop, sr }, std::tuple { "test_loop_rehecho.wav", &outBuf, 48000.0 } })
    {
        juce::File f = juce::File::getCurrentWorkingDirectory().getChildFile (name);
        f.deleteFile();
        std::unique_ptr<juce::AudioFormatWriter> w (wav.createWriterFor (new juce::FileOutputStream (f), rate, (unsigned) buf->getNumChannels(), 24, {}, 0));
        if (w) w->writeFromAudioSampleBuffer (*buf, 0, buf->getNumSamples());
    }
    // la prueba falla si el resultado empeora (sirve en GitHub Actions)
    const bool ok = falseHits <= 2 && wrongHits <= 3 && covered >= (int) (0.85 * (double) truth.size());
    std::printf (ok ? "PRUEBA OK\n" : "PRUEBA FALLIDA\n");
    return ok ? 0 : 1;
}
} // namespace

void writeWav (const juce::File& f, const juce::AudioBuffer<float>& b, double sr)
{
    f.deleteFile();
    juce::WavAudioFormat wav;
    std::unique_ptr<juce::AudioFormatWriter> w (wav.createWriterFor (new juce::FileOutputStream (f), sr, (unsigned) b.getNumChannels(), 24, {}, 0));
    if (w) w->writeFromAudioSampleBuffer (b, 0, b.getNumSamples());
}

int main (int argc, char** argv)
{
    if (argc >= 3 && juce::String (argv[1]) == "--stems")
    {
        juce::AudioFormatManager fm; fm.registerBasicFormats();
        std::unique_ptr<juce::AudioFormatReader> r (fm.createReaderFor (juce::File (argv[2])));
        if (! r) return 1;
        juce::AudioBuffer<float> buf ((int) r->numChannels, (int) r->lengthInSamples);
        r->read (&buf, 0, buf.getNumSamples(), 0, true, true);
        juce::AudioBuffer<float> mono (1, buf.getNumSamples());
        mono.clear();
        for (int ch = 0; ch < buf.getNumChannels(); ++ch) mono.addFrom (0, 0, buf, ch, 0, buf.getNumSamples(), 1.0f / buf.getNumChannels());
        const auto t0 = juce::Time::getMillisecondCounterHiRes();
        auto st = separate (mono, r->sampleRate, true);
        std::printf ("separacion: %.0f ms\n", juce::Time::getMillisecondCounterHiRes() - t0);
        juce::AudioBuffer<float> sum (1, mono.getNumSamples()); sum.clear();
        const char* names[] = { "kick", "snare", "hats", "resto" };
        for (int s = 0; s < numStems; ++s)
        {
            sum.addFrom (0, 0, st.audio[(size_t) s], 0, 0, mono.getNumSamples());
            std::printf ("  stem %-6s rms %.4f\n", names[s], st.audio[(size_t) s].getRMSLevel (0, 0, mono.getNumSamples()));
            writeWav (juce::File::getCurrentWorkingDirectory().getChildFile (juce::String ("stem_") + names[s] + ".wav"), st.audio[(size_t) s], r->sampleRate);
        }
        sum.addFrom (0, 0, mono, 0, 0, mono.getNumSamples(), -1.0f);
        std::printf ("error de reconstruccion (rms): %.6f  vs senal %.4f\n", sum.getRMSLevel (0, 0, sum.getNumSamples()), mono.getRMSLevel (0, 0, mono.getNumSamples()));
        return 0;
    }

    if (argc < 2 || juce::String (argv[1]).startsWith ("--sep"))
    {
        float sep = 0.4f;
        if (argc >= 3) sep = juce::String (argv[2]).getFloatValue();
        return syntheticTest (sep);
    }

    juce::AudioFormatManager fm; fm.registerBasicFormats();
    std::unique_ptr<juce::AudioFormatReader> r (fm.createReaderFor (juce::File (argv[1])));
    if (! r) { std::printf ("No se pudo leer %s\n", argv[1]); return 1; }
    juce::AudioBuffer<float> buf ((int) r->numChannels, (int) r->lengthInSamples);
    r->read (&buf, 0, buf.getNumSamples(), 0, true, true);
    juce::AudioBuffer<float> mono (1, buf.getNumSamples());
    mono.clear();
    for (int ch = 0; ch < buf.getNumChannels(); ++ch) mono.addFrom (0, 0, buf, ch, 0, buf.getNumSamples(), 1.0f / buf.getNumChannels());
    auto a = analyse (mono, r->sampleRate, {});
    report (a);
    for (auto& h : a.hits) std::printf ("  %.3f s  [%d] %s  fuerza %.2f\n", h.position / r->sampleRate, h.sound, a.sounds[(size_t) h.sound].label.toRawUTF8(), h.gain);
    return 0;
}
