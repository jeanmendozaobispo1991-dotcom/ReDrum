#include "Separator.h"
#include <juce_dsp/juce_dsp.h>
#include <algorithm>
#include <cmath>
#include <complex>

namespace redrum
{

juce::String stemName (int s)
{
    switch (s)
    {
        case stemKick:  return "Kick";
        case stemSnare: return "Snare / Clap";
        case stemHats:  return "Hi-Hats / Platillos";
        case stemPerc:  return "Percusion (congas, toms)";
        default:        return "Resto (bajo, melodia)";
    }
}

namespace
{
using cpx = std::complex<float>;

struct STFT
{
    int fft = 2048, hop = 512, bins = 1025, frames = 0;
    std::vector<cpx> data; // frames * bins
    cpx* frame (int n) { return data.data() + (size_t) n * (size_t) bins; }
};

std::vector<float> hann (int n)
{
    std::vector<float> w ((size_t) n);
    for (int i = 0; i < n; ++i) w[(size_t) i] = 0.5f - 0.5f * std::cos (juce::MathConstants<float>::twoPi * (float) i / (float) n);
    return w;
}

STFT forward (const float* x, juce::int64 len, int order)
{
    STFT s;
    s.fft = 1 << order;
    s.hop = s.fft / 4;
    s.bins = s.fft / 2 + 1;
    s.frames = (int) (len / s.hop) + 1;
    s.data.resize ((size_t) s.frames * (size_t) s.bins);
    juce::dsp::FFT fft (order);
    const auto win = hann (s.fft);
    std::vector<float> buf ((size_t) s.fft * 2);
    for (int n = 0; n < s.frames; ++n)
    {
        std::fill (buf.begin(), buf.end(), 0.0f);
        const juce::int64 start = (juce::int64) n * s.hop - s.fft / 2;
        for (int i = 0; i < s.fft; ++i)
        {
            const auto idx = start + i;
            if (idx >= 0 && idx < len) buf[(size_t) i] = x[idx] * win[(size_t) i];
        }
        fft.performRealOnlyForwardTransform (buf.data(), true);
        auto* f = s.frame (n);
        for (int k = 0; k < s.bins; ++k) f[k] = { buf[(size_t) (2 * k)], buf[(size_t) (2 * k + 1)] };
    }
    return s;
}

// Reconstruye una senal a partir de un espectro (con ventana de sintesis y normalizacion).
std::vector<float> inverse (const STFT& s, const std::vector<cpx>& spec, juce::int64 len, int order)
{
    juce::dsp::FFT fft (order);
    const auto win = hann (s.fft);
    std::vector<float> out ((size_t) len, 0.0f), wsum ((size_t) len, 0.0f), buf ((size_t) s.fft * 2);
    for (int n = 0; n < s.frames; ++n)
    {
        std::fill (buf.begin(), buf.end(), 0.0f);
        const cpx* f = spec.data() + (size_t) n * (size_t) s.bins;
        for (int k = 0; k < s.bins; ++k) { buf[(size_t) (2 * k)] = f[k].real(); buf[(size_t) (2 * k + 1)] = f[k].imag(); }
        fft.performRealOnlyInverseTransform (buf.data());
        const juce::int64 start = (juce::int64) n * s.hop - s.fft / 2;
        for (int i = 0; i < s.fft; ++i)
        {
            const auto idx = start + i;
            if (idx < 0 || idx >= len) continue;
            out[(size_t) idx] += buf[(size_t) i] * win[(size_t) i];
            wsum[(size_t) idx] += win[(size_t) i] * win[(size_t) i];
        }
    }
    for (size_t i = 0; i < out.size(); ++i) out[i] /= std::max (wsum[i], 1e-3f);
    return out;
}

// Mediana de una ventana deslizante sobre una serie (bordes recortados).
void medianFilter (const float* in, float* out, int n, int stride, int half, std::vector<float>& tmp)
{
    for (int i = 0; i < n; ++i)
    {
        tmp.clear();
        for (int j = std::max (0, i - half); j <= std::min (n - 1, i + half); ++j) tmp.push_back (in[(size_t) j * (size_t) stride]);
        auto mid = tmp.begin() + (long) tmp.size() / 2;
        std::nth_element (tmp.begin(), mid, tmp.end());
        out[(size_t) i * (size_t) stride] = *mid;
    }
}
} // namespace

Stems separate (const juce::AudioBuffer<float>& mono, double sr, bool removeHarmonic, const std::function<bool()>& shouldExit)
{
    Stems out;
    const juce::int64 len = mono.getNumSamples();
    if (len < 1024) return out;
    const float* x = mono.getReadPointer (0);

    const int order = sr > 100000.0 ? 13 : (sr > 50000.0 ? 12 : 11);
    auto X = forward (x, len, order);
    const int N = X.frames, B = X.bins;
    out.hop = X.hop;
    out.fftSize = X.fft;
    const double hopSec = X.hop / sr, binHz = sr / X.fft;
    if (shouldExit && shouldExit()) return out;

    // ---- 1. Separacion armonica / percusiva ----
    std::vector<float> mag ((size_t) N * (size_t) B);
    for (size_t i = 0; i < mag.size(); ++i) mag[i] = std::abs (X.data[i]);

    std::vector<float> percMask ((size_t) N * (size_t) B, 1.0f);
    if (removeHarmonic)
    {
        std::vector<float> harm (mag.size()), perc (mag.size()), tmp;
        const int halfT = std::max (3, (int) std::lround (0.1 / hopSec));    // ~200 ms en el tiempo
        const int halfF = std::max (2, (int) std::lround (200.0 / binHz));   // ~400 Hz en frecuencia
        for (int k = 0; k < B; ++k) medianFilter (mag.data() + k, harm.data() + k, N, B, halfT, tmp);
        if (shouldExit && shouldExit()) return out;
        for (int n = 0; n < N; ++n) medianFilter (mag.data() + (size_t) n * (size_t) B, perc.data() + (size_t) n * (size_t) B, B, 1, halfF, tmp);
        for (size_t i = 0; i < mag.size(); ++i)
        {
            const float p = perc[i] * perc[i], h = harm[i] * harm[i];
            percMask[i] = p / (p + h + 1e-12f);
        }
    }
    if (shouldExit && shouldExit()) return out;

    // ---- 2. NMFD sobre la parte percusiva ----
    constexpr int K = stemRest; // kick, snare, hats, percusion
    const int F = std::min (B, (int) (16000.0 / binHz) + 1);           // bandas hasta 16 kHz
    const int T = std::max (6, (int) std::lround (0.25 / hopSec));    // plantillas de ~250 ms (colas incluidas)
    std::vector<float> V ((size_t) N * (size_t) F);
    for (int n = 0; n < N; ++n)
        for (int f = 0; f < F; ++f)
        {
            const size_t i = (size_t) n * (size_t) B + (size_t) f;
            V[(size_t) n * (size_t) F + (size_t) f] = mag[i] * percMask[i] + 1e-9f;
        }

    // espectrograma percusivo en ~100 bandas logaritmicas (30 Hz - 16 kHz) para el reconocimiento por repeticion
    {
        std::vector<int> bandOf ((size_t) F, -1);
        int last = -1, nb = 0;
        for (int f = 1; f < F; ++f)
        {
            const double hz = f * binHz;
            const int b = (int) std::floor (100.0 * std::log (std::max (hz, 30.0) / 30.0) / std::log (16000.0 / 30.0));
            if (b != last) { last = b; ++nb; }
            bandOf[(size_t) f] = nb - 1;
        }
        out.numBands = nb;
        out.numFrames = N;
        out.percBands.assign ((size_t) N * (size_t) nb, 0.0f);
        for (int n = 0; n < N; ++n)
            for (int f = 1; f < F; ++f)
            {
                const float v = V[(size_t) n * (size_t) F + (size_t) f];
                out.percBands[(size_t) n * (size_t) nb + (size_t) bandOf[(size_t) f]] += v * v;
            }
    }

    // plantillas iniciales y zonas permitidas para que cada componente conserve su papel
    std::vector<float> W ((size_t) K * (size_t) T * (size_t) F), support ((size_t) K * (size_t) F);
    auto Widx = [&] (int k, int t, int f) { return ((size_t) k * (size_t) T + (size_t) t) * (size_t) F + (size_t) f; };
    for (int f = 0; f < F; ++f)
    {
        const double hz = std::max (1.0, f * binHz);
        const double lg = std::log (hz);
        const double kickSpec = std::exp (-0.5 * std::pow ((lg - std::log (65.0)) / 0.5, 2.0)) + 0.01;
        const double body = std::exp (-0.5 * std::pow ((lg - std::log (200.0)) / 0.35, 2.0));
        const double noise = (hz > 700 ? std::min (1.0, (hz - 700) / 1000.0) : 0.0) * std::exp (-hz / 10000.0);
        const double snareSpec = 0.5 * body + 0.6 * noise + 0.01;
        const double hatSpec = std::pow (hz / (hz + 6000.0), 4.0) + 0.002;
        // percusion tonal (congas, bongos, toms): tono en graves-medios con algo de armonicos
        const double percSpec = std::exp (-0.5 * std::pow ((lg - std::log (330.0)) / 0.45, 2.0))
                              + 0.3 * std::exp (-0.5 * std::pow ((lg - std::log (900.0)) / 0.5, 2.0))
                              + 0.15 * std::exp (-0.5 * std::pow ((lg - std::log (3000.0)) / 0.5, 2.0)) + 0.01;
        for (int t = 0; t < T; ++t)
        {
            const double ts = t * hopSec;
            W[Widx (0, t, f)] = (float) (kickSpec * std::exp (-ts / 0.09));
            W[Widx (1, t, f)] = (float) (snareSpec * std::exp (-ts / 0.06));
            W[Widx (2, t, f)] = (float) (hatSpec * std::exp (-ts / 0.03));
            W[Widx (3, t, f)] = (float) (percSpec * std::exp (-ts / 0.12));
        }
        support[(size_t) 0 * (size_t) F + (size_t) f] = (float) (hz < 200 ? 1.0 : std::max (0.01, std::pow (200.0 / hz, 2.0)));
        support[(size_t) 1 * (size_t) F + (size_t) f] = (float) (hz < 90 ? 0.15 : 1.0);
        // hi-hats: solo agudos de verdad (el slap de una conga o bongo no debe caer aqui)
        support[(size_t) 2 * (size_t) F + (size_t) f] = (float) (hz > 6000 ? 1.0 : hz > 3000 ? std::pow ((hz - 3000) / 3000.0, 2.0) + 0.005 : 0.005);
        // percusion tonal: tono grave-medio y tambien el ataque brillante (slap) hasta ~7 kHz
        support[(size_t) 3 * (size_t) F + (size_t) f] = (float) (hz < 100 ? 0.05 : hz < 7000 ? 1.0 : std::max (0.02, std::pow (7000.0 / hz, 2.0)));
    }
    auto normaliseW = [&]
    {
        for (int k = 0; k < K; ++k)
        {
            double s = 0;
            for (int t = 0; t < T; ++t) for (int f = 0; f < F; ++f) s += W[Widx (k, t, f)];
            const float inv = (float) (1.0 / (s + 1e-20));
            for (int t = 0; t < T; ++t) for (int f = 0; f < F; ++f) W[Widx (k, t, f)] *= inv;
        }
    };
    normaliseW();

    // activaciones iniciales: proyeccion de cada cuadro sobre el primer cuadro de cada plantilla
    std::vector<float> H ((size_t) K * (size_t) N);
    for (int k = 0; k < K; ++k)
    {
        double ww = 0;
        for (int f = 0; f < F; ++f) ww += (double) W[Widx (k, 0, f)] * W[Widx (k, 0, f)];
        for (int n = 0; n < N; ++n)
        {
            double s = 0;
            for (int f = 0; f < F; ++f) s += (double) W[Widx (k, 0, f)] * V[(size_t) n * (size_t) F + (size_t) f];
            H[(size_t) k * (size_t) N + (size_t) n] = (float) std::max (1e-6, s / (ww + 1e-20) * 0.05);
        }
    }

    std::vector<float> L ((size_t) N * (size_t) F), R ((size_t) N * (size_t) F);
    auto approximate = [&]
    {
        std::fill (L.begin(), L.end(), 1e-12f);
        for (int k = 0; k < K; ++k)
            for (int t = 0; t < T; ++t)
            {
                const float* w = &W[Widx (k, t, 0)];
                for (int n = 0; n + t < N; ++n)
                {
                    const float h = H[(size_t) k * (size_t) N + (size_t) n];
                    if (h <= 0) continue;
                    float* l = &L[(size_t) (n + t) * (size_t) F];
                    for (int f = 0; f < F; ++f) l[f] += w[f] * h;
                }
            }
    };

    constexpr int iterations = 30;
    for (int it = 0; it < iterations; ++it)
    {
        if (shouldExit && shouldExit()) return out;
        // H (divergencia KL)
        approximate();
        for (size_t i = 0; i < R.size(); ++i) R[i] = V[i] / L[i];
        for (int k = 0; k < K; ++k)
        {
            double wsum = 0;
            for (int t = 0; t < T; ++t) for (int f = 0; f < F; ++f) wsum += W[Widx (k, t, f)];
            for (int n = 0; n < N; ++n)
            {
                double num = 0, den = 0;
                for (int t = 0; t < T && n + t < N; ++t)
                {
                    const float* w = &W[Widx (k, t, 0)];
                    const float* r = &R[(size_t) (n + t) * (size_t) F];
                    float acc = 0;
                    for (int f = 0; f < F; ++f) acc += w[f] * r[f];
                    num += acc;
                }
                den = wsum;
                H[(size_t) k * (size_t) N + (size_t) n] *= (float) (num / (den + 1e-20));
            }
        }
        // W (las plantillas se adaptan al loop, dentro de su zona de frecuencias)
        if (it >= 3)
        {
            approximate();
            for (size_t i = 0; i < R.size(); ++i) R[i] = V[i] / L[i];
            for (int k = 0; k < K; ++k)
                for (int t = 0; t < T; ++t)
                {
                    double hs = 0;
                    for (int n = 0; n + t < N; ++n) hs += H[(size_t) k * (size_t) N + (size_t) n];
                    std::vector<double> num ((size_t) F, 0.0);
                    for (int n = 0; n + t < N; ++n)
                    {
                        const float h = H[(size_t) k * (size_t) N + (size_t) n];
                        if (h <= 0) continue;
                        const float* r = &R[(size_t) (n + t) * (size_t) F];
                        for (int f = 0; f < F; ++f) num[(size_t) f] += r[f] * h;
                    }
                    for (int f = 0; f < F; ++f)
                    {
                        float& w = W[Widx (k, t, f)];
                        w = w * (float) (num[(size_t) f] / (hs + 1e-20)) * support[(size_t) k * (size_t) F + (size_t) f] + 1e-12f;
                    }
                }
            // la energia se mueve a H para que W quede normalizada
            for (int k = 0; k < K; ++k)
            {
                double s = 0;
                for (int t = 0; t < T; ++t) for (int f = 0; f < F; ++f) s += W[Widx (k, t, f)];
                for (int n = 0; n < N; ++n) H[(size_t) k * (size_t) N + (size_t) n] *= (float) s;
            }
            normaliseW();
        }
    }

    // ---- 3. Mascaras de Wiener y reconstruccion ----
    std::vector<std::vector<float>> comp ((size_t) K, std::vector<float> ((size_t) N * (size_t) F, 0.0f));
    for (int k = 0; k < K; ++k)
        for (int t = 0; t < T; ++t)
        {
            const float* w = &W[Widx (k, t, 0)];
            for (int n = 0; n + t < N; ++n)
            {
                const float h = H[(size_t) k * (size_t) N + (size_t) n];
                float* c = &comp[(size_t) k][(size_t) (n + t) * (size_t) F];
                for (int f = 0; f < F; ++f) c[f] += w[f] * h;
            }
        }

    out.audio.resize (numStems);
    std::vector<cpx> spec ((size_t) N * (size_t) B);
    for (int s = 0; s < numStems; ++s)
    {
        if (shouldExit && shouldExit()) { out.audio.clear(); return out; }
        for (int n = 0; n < N; ++n)
            for (int b = 0; b < B; ++b)
            {
                const size_t i = (size_t) n * (size_t) B + (size_t) b;
                float m;
                if (s == stemRest) m = 1.0f - percMask[i];
                else if (b >= F) m = (s == stemHats) ? percMask[i] : 0.0f; // encima de 16 kHz: hats
                else
                {
                    double tot = 0;
                    for (int k = 0; k < K; ++k) { const double c = comp[(size_t) k][(size_t) n * (size_t) F + (size_t) b]; tot += c * c; }
                    const double c = comp[(size_t) s][(size_t) n * (size_t) F + (size_t) b];
                    m = (float) (c * c / (tot + 1e-20)) * percMask[i];
                }
                spec[i] = X.data[i] * m;
            }
        auto sig = inverse (X, spec, len, order);
        out.audio[(size_t) s].setSize (1, (int) len);
        std::copy (sig.begin(), sig.end(), out.audio[(size_t) s].getWritePointer (0));
    }

    out.activation.assign (K, std::vector<float> ((size_t) N, 0.0f));
    for (int k = 0; k < K; ++k)
        for (int n = 0; n < N; ++n) out.activation[(size_t) k][(size_t) n] = H[(size_t) k * (size_t) N + (size_t) n];
    return out;
}

} // namespace redrum
