// Prueba del rehecho:  RebuildTest loop.wav salida.wav carpeta_samples [carpeta_samples ...]
// Imprime instrumentos, golpes, faltantes, diferencia de espectro y desfase de tiempo contra el original.
#include "../Source/Rebuilder.h"
#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_dsp/juce_dsp.h>

using namespace redrum;

static bool readMono (juce::AudioFormatManager& fm, const juce::File& f, Mono& out, double& sr)
{
    std::unique_ptr<juce::AudioFormatReader> r (fm.createReaderFor (f));
    if (! r) return false;
    juce::AudioBuffer<float> b ((int) r->numChannels, (int) r->lengthInSamples);
    r->read (&b, 0, b.getNumSamples(), 0, true, true);
    out.assign ((size_t) b.getNumSamples(), 0.0f);
    for (int ch = 0; ch < b.getNumChannels(); ++ch)
        for (int i = 0; i < b.getNumSamples(); ++i) out[(size_t) i] += b.getSample (ch, i) / (float) b.getNumChannels();
    sr = r->sampleRate;
    return true;
}

// Loop sintetico armado con samples de la biblioteca (golpes conocidos), degradado como un audio malo.
static int syntheticTest (const juce::File& libDir)
{
    juce::AudioFormatManager fm; fm.registerBasicFormats();
    const double sr = 44100;
    SampleSet set; set.sampleRate = sr;
    std::map<juce::String, Mono> oneShot;   // articulacion -> capa fuerte, toma 1
    for (auto& f : libDir.findChildFiles (juce::File::findFiles, false, "*.flac"))
    {
        std::unique_ptr<juce::AudioFormatReader> r (fm.createReaderFor (f));
        if (! r) continue;
        juce::AudioBuffer<float> b ((int) r->numChannels, (int) r->lengthInSamples);
        r->read (&b, 0, b.getNumSamples(), 0, true, true);
        set.add (f.getFileName(), b, r->sampleRate, true);
    }
    set.sortByName();
    for (auto& a : set.arts)
    {
        Mono m = a.layers.rbegin()->second.back();
        float pk = 0;
        for (float v : m) pk = std::max (pk, std::abs (v));
        for (auto& v : m) v /= std::max (pk, 1e-6f);   // todos al mismo volumen de pico
        oneShot[a.name] = std::move (m);
    }
    // patron de 2 compases a 96 bpm en semicorcheas (tumbao con bongo y guiro)
    struct Truth { double t; juce::String art; float vel; };
    std::vector<Truth> truth;
    const double s16 = 60.0 / 96.0 / 4.0;
    juce::Random rnd (7);
    for (int step = 0; step < 32; ++step)
    {
        const int m = step % 16;
        const double t = step * s16 + (m % 2 == 1 ? 0.012 : 0.0);  // un poco de swing
        auto v = [&] { return 0.6f + 0.4f * rnd.nextFloat(); };
        if (m == 6 || m == 14) truth.push_back ({ t, "Conga_HitN", v() });
        if (m == 7 || m == 15) truth.push_back ({ t, "Tumba_HitN", v() });
        if (m == 2 || m == 10) truth.push_back ({ t, "Quinto_HitFM1", v() });
        if (m == 0 || m == 4 || m == 8 || m == 12) truth.push_back ({ t, "BongoH_Hit1", v() });
        if (m == 3 || m == 11) truth.push_back ({ t, "Guiro_Hit", v() });
    }
    const size_t len = (size_t) (32 * s16 * sr);
    Mono x (len, 0.0f);
    for (auto& tr : truth)
    {
        const auto& s = oneShot[tr.art];
        const size_t a = (size_t) (tr.t * sr);
        for (size_t i = 0; i < s.size(); ++i) x[(a + i) % len] += s[i] * tr.vel * 0.5f;
    }
    // degradar: filtro a 7 kHz, saturacion, ruido
    float z1 = 0, z2 = 0; const float c = 1.0f - std::exp (-2.0f * 3.14159f * 7000.0f / (float) sr);
    for (auto& v : x)
    {
        z1 += c * (v - z1); z2 += c * (z1 - z2);
        v = std::tanh (1.5f * z2) / 1.5f + 0.004f * (rnd.nextFloat() * 2 - 1);
    }
    RebuildSettings st;
    auto res = rebuild (x, sr, set, st);
    auto out = renderRebuild (res, x, st);
    res.missing = findMissing (res, x, out);
    std::printf ("%s", res.log.toRawUTF8());
    std::printf ("ataques detectados:");
    for (double o : res.onsets) std::printf (" %.3f", o);
    std::printf ("\nreales:            ");
    for (auto& tr : truth) std::printf (" %.3f", tr.t);
    std::printf ("\n");
    if (std::getenv ("REDRUM_WRITE"))
    {
        juce::WavAudioFormat wav; juce::File of (std::getenv ("REDRUM_WRITE")); of.deleteFile();
        juce::AudioBuffer<float> ob (1, (int) x.size());
        for (size_t i = 0; i < x.size(); ++i) ob.setSample (0, (int) i, x[i]);
        std::unique_ptr<juce::AudioFormatWriter> w (wav.createWriterFor (new juce::FileOutputStream (of), sr, 1, 24, {}, 0));
        if (w) w->writeFromAudioSampleBuffer (ob, 0, ob.getNumSamples());
    }
    int correct = 0;
    for (auto& tr : truth)
    {
        bool ok = false;
        for (auto& h : res.hits)
            if (std::abs (h.time - tr.t) < 0.010 && set.arts[(size_t) res.insts[(size_t) h.inst].art].name == tr.art) ok = true;
        if (ok) ++correct; else std::printf ("  FALTA %.3f %s\n", tr.t, tr.art.toRawUTF8());
    }
    int falseHits = 0;
    for (auto& h : res.hits)
    {
        bool near = false;
        for (auto& tr : truth) if (std::abs (h.time - tr.t) < 0.010) near = true;
        if (! near) { ++falseHits; std::printf ("  FALSO %.3f %s\n", h.time, res.insts[(size_t) h.inst].name.toRawUTF8()); }
    }
    std::printf ("golpes reales %d | reconocidos con la articulacion correcta %d | falsos %d | avisos de faltante %d\n",
                 (int) truth.size(), correct, falseHits, (int) res.missing.size());
    // guarda contra retrocesos: hoy reconoce 22 de 24 con 8 falsos (golpes suaves sobre colas)
    const bool ok = correct >= 20 && falseHits <= 9;
    std::printf (ok ? "PRUEBA OK\n" : "PRUEBA FALLIDA\n");
    return ok ? 0 : 1;
}

int main (int argc, char** argv)
{
    if (argc >= 3 && juce::String (argv[1]) == "--sintetico") return syntheticTest (juce::File (argv[2]));
    if (argc >= 3 && juce::String (argv[1]) == "--ataques")
    {
        juce::AudioFormatManager fm; fm.registerBasicFormats();
        Mono x; double sr = 44100;
        if (! readMono (fm, juce::File (argv[2]), x, sr)) return 1;
        for (double o : detectOnsets (x, sr)) std::printf ("%.4f ", o);
        std::printf ("\n");
        return 0;
    }
    if (argc < 4) { std::printf ("uso: RebuildTest loop.wav salida.wav carpeta [carpeta...]   |   RebuildTest --sintetico carpeta_biblioteca\n"); return 1; }
    juce::AudioFormatManager fm; fm.registerBasicFormats();
    Mono x; double sr = 44100;
    if (! readMono (fm, juce::File (argv[1]), x, sr)) { std::printf ("no se pudo leer el loop\n"); return 1; }
    SampleSet set; set.sampleRate = sr;
    for (int a = 3; a < argc; ++a)
        for (auto& f : juce::File (argv[a]).findChildFiles (juce::File::findFiles, true, "*.wav;*.aif;*.aiff;*.flac"))
        {
            if (f.getFileName().startsWith ("conv_")) continue;
            std::unique_ptr<juce::AudioFormatReader> r (fm.createReaderFor (f));
            if (! r) continue;
            juce::AudioBuffer<float> b ((int) r->numChannels, (int) r->lengthInSamples);
            r->read (&b, 0, b.getNumSamples(), 0, true, true);
            set.add (f.getFileName(), b, r->sampleRate, a > 3);
        }
    set.sortByName();
    std::printf ("articulaciones: %d\n", (int) set.arts.size());
    RebuildSettings st;
    const auto t0 = juce::Time::getMillisecondCounterHiRes();
    auto res = rebuild (x, sr, set, st, {}, [] (const juce::String& s) { std::printf ("  ... %s\n", s.toRawUTF8()); });
    const auto t1 = juce::Time::getMillisecondCounterHiRes();
    auto out = renderRebuild (res, x, st);
    const auto t2 = juce::Time::getMillisecondCounterHiRes();
    res.missing = findMissing (res, x, out);
    std::printf ("%s", res.log.toRawUTF8());
    std::printf ("tiempo: analisis %.1f s, render %.2f s\n", (t1 - t0) / 1000.0, (t2 - t1) / 1000.0);
    std::printf ("faltan samples en %d golpes:\n", (int) res.missing.size());
    for (auto& m : res.missing) std::printf ("  %.2f s  %s (-%.0f dB, nota ~%.0f Hz)\n", m.time, m.region.toRawUTF8(), m.deficitDb, m.pitchHz);

    juce::WavAudioFormat wav;
    juce::File of (argv[2]); of.deleteFile();
    juce::AudioBuffer<float> ob (1, (int) out.size());
    for (size_t i = 0; i < out.size(); ++i) ob.setSample (0, (int) i, out[i]);
    std::unique_ptr<juce::AudioFormatWriter> w (wav.createWriterFor (new juce::FileOutputStream (of), sr, 1, 24, {}, 0));
    if (w) w->writeFromAudioSampleBuffer (ob, 0, ob.getNumSamples());
    return 0;
}
