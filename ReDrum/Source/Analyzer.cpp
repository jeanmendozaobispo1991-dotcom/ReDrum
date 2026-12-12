#include "Analyzer.h"
#include "Separator.h"
#include <juce_dsp/juce_dsp.h>
#include <juce_dsp/juce_dsp.h>
#include <algorithm>
#include <cmath>
#include <numeric>
#include <map>
#include <functional>
#include <array>

namespace redrum
{
#ifdef REDRUM_DEBUG
 #define DBG_C(...) std::printf (__VA_ARGS__)
#else
 #define DBG_C(...)
#endif

namespace
{
constexpr int numMel = 64;
constexpr int numSegments = 4;
// Tramos de tiempo (ms desde el inicio del golpe) que forman la "huella" de cada golpe.
constexpr double segmentMs[numSegments + 1] = { 0.0, 12.0, 35.0, 70.0, 120.0 };
constexpr float segmentWeight[numSegments] = { 2.0f, 1.5f, 1.0f, 0.7f };
constexpr int maxHits = 1500;

double hzToMel (double hz) { return 2595.0 * std::log10 (1.0 + hz / 700.0); }
double melToHz (double m)  { return 700.0 * (std::pow (10.0, m / 2595.0) - 1.0); }

struct Spectrogram
{
    int hop = 128, fftSize = 1024, numFrames = 0;
    std::vector<float> mel;           // numFrames * numMel (energia lineal)
    std::vector<double> bandHz;       // frecuencia central de cada banda
    float* frame (int n) { return mel.data() + (size_t) n * numMel; }
    const float* frame (int n) const { return mel.data() + (size_t) n * numMel; }
};

Spectrogram computeMel (const float* x, juce::int64 len, double sr, const std::function<bool()>& exit)
{
    Spectrogram s;
    const int order = sr > 60000.0 ? 11 : 10;
    s.fftSize = 1 << order;
    s.hop = s.fftSize / 8;
    s.numFrames = (int) (len / s.hop) + 1;
    s.mel.assign ((size_t) s.numFrames * numMel, 0.0f);

    const int nBins = s.fftSize / 2 + 1;
    const double fMin = 30.0, fMax = std::min (16000.0, sr * 0.5 * 0.95);
    const double mMin = hzToMel (fMin), mMax = hzToMel (fMax);

    // Banco de filtros triangulares en escala mel.
    std::vector<std::vector<std::pair<int, float>>> filters (numMel);
    s.bandHz.resize (numMel);
    for (int b = 0; b < numMel; ++b)
    {
        const double lo = melToHz (mMin + (mMax - mMin) * b / (numMel + 1));
        const double ce = melToHz (mMin + (mMax - mMin) * (b + 1) / (numMel + 1));
        const double hi = melToHz (mMin + (mMax - mMin) * (b + 2) / (numMel + 1));
        s.bandHz[(size_t) b] = ce;
        float sum = 0;
        for (int k = 0; k < nBins; ++k)
        {
            const double f = k * sr / s.fftSize;
            double w = 0;
            if (f > lo && f <= ce) w = (f - lo) / (ce - lo);
            else if (f > ce && f < hi) w = (hi - f) / (hi - ce);
            if (w > 0) { filters[(size_t) b].push_back ({ k, (float) w }); sum += (float) w; }
        }
        if (sum <= 0) // banda mas estrecha que un bin: usar el bin mas cercano
            filters[(size_t) b].push_back ({ juce::jlimit (0, nBins - 1, (int) std::lround (ce * s.fftSize / sr)), 1.0f });
    }

    juce::dsp::FFT fft (order);
    std::vector<float> window ((size_t) s.fftSize), buf ((size_t) s.fftSize * 2);
    for (int i = 0; i < s.fftSize; ++i)
        window[(size_t) i] = 0.5f - 0.5f * std::cos (juce::MathConstants<float>::twoPi * i / s.fftSize);

    for (int n = 0; n < s.numFrames; ++n)
    {
        if ((n & 255) == 0 && exit && exit()) return s;
        std::fill (buf.begin(), buf.end(), 0.0f);
        const juce::int64 start = (juce::int64) n * s.hop - s.fftSize / 2; // ventana centrada
        for (int i = 0; i < s.fftSize; ++i)
        {
            const juce::int64 idx = start + i;
            if (idx >= 0 && idx < len) buf[(size_t) i] = x[idx] * window[(size_t) i];
        }
        fft.performFrequencyOnlyForwardTransform (buf.data(), true);
        float* m = s.frame (n);
        for (int b = 0; b < numMel; ++b)
        {
            float e = 0;
            for (auto& [k, w] : filters[(size_t) b]) e += w * buf[(size_t) k] * buf[(size_t) k];
            m[b] = e;
        }
    }
    return s;
}

float median (std::vector<float> v)
{
    if (v.empty()) return 0;
    auto mid = v.begin() + (long) v.size() / 2;
    std::nth_element (v.begin(), mid, v.end());
    return *mid;
}

juce::int64 refineOnset (const float* x, juce::int64 len, juce::int64 lo, juce::int64 hi)
{
    // Se mide en la senal original y en su derivada (resalta agudos): asi un hi-hat
    // suave encima de la cola de un kick tambien se ubica bien.
    constexpr int block = 32, step = 16, history = 8;
    lo = std::max<juce::int64> (1, lo - history * step);
    hi = std::min<juce::int64> (len - block, hi);
    if (hi <= lo) return std::max<juce::int64> (0, lo);

    std::vector<float> eRaw, eDiff;
    for (juce::int64 p = lo; p <= hi; p += step)
    {
        float s1 = 0, s2 = 0;
        for (int i = 0; i < block; ++i)
        {
            const float v = x[p + i], dv = v - x[p + i - 1];
            s1 += v * v; s2 += dv * dv;
        }
        eRaw.push_back (s1 + 1e-12f); eDiff.push_back (s2 + 1e-12f);
    }
    auto scoreOf = [&] (const std::vector<float>& e, std::vector<float>& score)
    {
        const float maxE = *std::max_element (e.begin(), e.end());
        score.assign (e.size(), 0.0f);
        for (int b = 0; b < (int) e.size(); ++b)
        {
            if (e[(size_t) b] < maxE * 0.05f) continue;
            if (b < history && lo > 1) continue; // sin historia suficiente
            float prev = 0; int cnt = 0;
            for (int j = std::max (0, b - history); j < b; ++j) { prev += e[(size_t) j]; ++cnt; }
            prev = cnt > 0 ? prev / cnt : maxE * 1e-4f;
            score[(size_t) b] = e[(size_t) b] / (prev + maxE * 1e-4f);
        }
    };
    std::vector<float> sRaw, sDiff;
    scoreOf (eRaw, sRaw); scoreOf (eDiff, sDiff);
    int best = 0; float bestScore = 0;
    for (int b = 0; b < (int) sRaw.size(); ++b)
    {
        const float s = std::max (sRaw[(size_t) b], sDiff[(size_t) b]);
        if (s > bestScore) { bestScore = s; best = b; }
    }
    return lo + (juce::int64) best * step;
}

struct HitFeature
{
    float seg[numSegments][numMel] {};       // energia lineal media por tramo
    float shape[numSegments][numMel] {};     // dB normalizados (forma + caida)
    bool valid[numSegments] {};
    float energy = 0;                        // energia del primer tramo
};

float featureDistance (const HitFeature& a, const HitFeature& b)
{
    double sum = 0, wsum = 0;
    for (int s = 0; s < numSegments; ++s)
    {
        if (! (a.valid[s] && b.valid[s])) continue;
        for (int k = 0; k < numMel; ++k)
        {
            const double d = a.shape[s][k] - b.shape[s][k];
            sum += segmentWeight[s] * d * d;
        }
        wsum += segmentWeight[s] * numMel;
    }
    return wsum > 0 ? (float) std::sqrt (sum / wsum) : 100.0f;
}

// Agrupamiento jerarquico (enlace promedio): une golpes parecidos hasta que la
// distancia entre grupos supera el umbral. El numero de sonidos sale solo.
std::vector<int> cluster (const std::vector<HitFeature>& f, float threshold, int& numClusters)
{
    const int n = (int) f.size();
    std::vector<int> label ((size_t) n);
    std::iota (label.begin(), label.end(), 0);
    if (n <= 1) { numClusters = n; return label; }

    std::vector<float> d ((size_t) n * n, 0.0f);
    for (int i = 0; i < n; ++i)
        for (int j = i + 1; j < n; ++j)
            d[(size_t) i * n + j] = d[(size_t) j * n + i] = featureDistance (f[(size_t) i], f[(size_t) j]);

    std::vector<int> size ((size_t) n, 1);
    std::vector<bool> alive ((size_t) n, true);
    std::vector<int> nearest ((size_t) n, -1);
    std::vector<float> nearestD ((size_t) n, 1e30f);

    auto updateNearest = [&] (int i)
    {
        nearest[(size_t) i] = -1; nearestD[(size_t) i] = 1e30f;
        for (int j = 0; j < n; ++j)
            if (j != i && alive[(size_t) j] && d[(size_t) i * n + j] < nearestD[(size_t) i])
            { nearestD[(size_t) i] = d[(size_t) i * n + j]; nearest[(size_t) i] = j; }
    };
    for (int i = 0; i < n; ++i) updateNearest (i);

    std::vector<int> parent ((size_t) n);
    std::iota (parent.begin(), parent.end(), 0);

    for (int step = 0; step < n - 1; ++step)
    {
        int a = -1; float best = 1e30f;
        for (int i = 0; i < n; ++i)
            if (alive[(size_t) i] && nearestD[(size_t) i] < best) { best = nearestD[(size_t) i]; a = i; }
        if (a < 0 || best > threshold) break;
        const int b = nearest[(size_t) a];

        // Lance-Williams para enlace promedio: el grupo b se une a a.
        for (int k = 0; k < n; ++k)
        {
            if (! alive[(size_t) k] || k == a || k == b) continue;
            const float nd = (d[(size_t) a * n + k] * size[(size_t) a] + d[(size_t) b * n + k] * size[(size_t) b])
                             / (float) (size[(size_t) a] + size[(size_t) b]);
            d[(size_t) a * n + k] = d[(size_t) k * n + a] = nd;
        }
        size[(size_t) a] += size[(size_t) b];
        alive[(size_t) b] = false;
        parent[(size_t) b] = a;

        for (int k = 0; k < n; ++k)
            if (alive[(size_t) k] && (k == a || nearest[(size_t) k] == a || nearest[(size_t) k] == b))
                updateNearest (k);
            else if (alive[(size_t) k] && d[(size_t) k * n + a] < nearestD[(size_t) k])
            { nearestD[(size_t) k] = d[(size_t) k * n + a]; nearest[(size_t) k] = a; }
    }

    auto root = [&] (int i) { while (parent[(size_t) i] != i) i = parent[(size_t) i]; return i; };
    std::vector<int> remap ((size_t) n, -1);
    numClusters = 0;
    for (int i = 0; i < n; ++i)
    {
        const int r = root (i);
        if (remap[(size_t) r] < 0) remap[(size_t) r] = numClusters++;
        label[(size_t) i] = remap[(size_t) r];
    }
    return label;
}

// Como se explica cada grupo: sonido puro, sonido + otro encima, o suma de dos sonidos.
// (Fuera de la funcion: MSVC no acepta enums locales en inicializadores de structs locales.)
enum class Kind { pure, contains, combo };
struct Decomp
{
    Kind kind = Kind::pure;
    int a = -1, b = -1;
    double alpha = 0, beta = 0;
    std::vector<double> residual;
};

const juce::StringArray& categoryOrder()
{
    static const juce::StringArray order { "Kick", "808", "Snare", "Clap", "Rim / Clave",
                                           "Hi-Hat cerrado", "Hi-Hat abierto", "Platillo",
                                           "Tom", "Conga / Bongo", "Shaker", "Percusion" };
    return order;
}

} // namespace

juce::StringArray categoryNames() { return categoryOrder(); }

int midiNoteFor (const juce::String& c)
{
    if (c == "Kick") return 36;
    if (c == "808") return 35;
    if (c == "Snare") return 38;
    if (c == "Clap") return 39;
    if (c == "Rim / Clave") return 37;
    if (c == "Hi-Hat cerrado") return 42;
    if (c == "Hi-Hat abierto") return 46;
    if (c == "Platillo") return 49;
    if (c == "Tom") return 45;
    if (c == "Conga / Bongo") return 63;
    if (c == "Shaker") return 70;
    return 60;
}

// Analiza una senal (el loop entero o un stem). Si 'activation' no es nulo, los golpes
// se toman de las activaciones del separador en lugar del flujo espectral.
static Analysis analyseCore (const juce::AudioBuffer<float>& mono, double sr, const AnalysisSettings& settings,
                             const std::function<bool()>& shouldExit, const std::vector<float>* activation,
                             int actHop, int actFft, int stem)
{
    Analysis out;
    out.sampleRate = sr;
    out.length = mono.getNumSamples();
    if (out.length < 256) return out;

    const float* x = mono.getReadPointer (0);
    const auto len = out.length;
    auto spec = computeMel (x, len, sr, shouldExit);
    if (shouldExit && shouldExit()) return out;

    const int N = spec.numFrames, hop = spec.hop;
    const double framesPerMs = sr / 1000.0 / hop;

    // ---- 1. Deteccion de golpes (flujo espectral en dB) ----
    float globalMax = 0;
    for (float v : spec.mel) globalMax = std::max (globalMax, v);
    if (globalMax <= 0) return out;
    const float floorE = globalMax * 1e-8f;

    std::vector<float> logMel (spec.mel.size());
    for (size_t i = 0; i < spec.mel.size(); ++i) logMel[i] = 10.0f * std::log10 (spec.mel[i] + floorE);

    std::vector<float> frameEnergy ((size_t) N, 0.0f);
    for (int n = 0; n < N; ++n)
        for (int b = 0; b < numMel; ++b) frameEnergy[(size_t) n] += spec.frame (n)[b];
    const float maxFrameEnergy = *std::max_element (frameEnergy.begin(), frameEnergy.end());

    constexpr int lag = 2;
    std::vector<float> flux ((size_t) N, 0.0f);
    std::vector<float> silenceFrame ((size_t) numMel, 10.0f * std::log10 (floorE * 2.0f));
    for (int n = 0; n < N; ++n)
    {
        float f = 0;
        const float* cur = logMel.data() + (size_t) n * numMel;
        // antes del inicio del archivo se asume silencio: asi se detecta el golpe del tiempo 0
        const float* prv = n >= lag ? logMel.data() + (size_t) (n - lag) * numMel : silenceFrame.data();
        for (int b = 0; b < numMel; ++b)
        {
            // compara con el maximo de las bandas vecinas del cuadro anterior (menos falsos golpes)
            float p = prv[b];
            if (b > 0) p = std::max (p, prv[b - 1]);
            if (b < numMel - 1) p = std::max (p, prv[b + 1]);
            f += std::max (0.0f, cur[b] - p);
        }
        flux[(size_t) n] = f;
    }

    double mean = 0, sq = 0;
    for (float f : flux) { mean += f; sq += f * f; }
    mean /= N;
    const double sd = std::sqrt (std::max (0.0, sq / N - mean * mean));
    const float sens = juce::jlimit (0.0f, 1.0f, settings.sensitivity);
    const float delta = (float) (sd * juce::jmap (sens, 2.5f, 0.25f));
    const float silenceDb = juce::jmap (sens, -35.0f, -60.0f);
    const int medianHalf = std::max (2, (int) std::lround (60 * framesPerMs));
    const int peakHalf = std::max (1, (int) std::lround (8 * framesPerMs));
    const juce::int64 minGap = (juce::int64) (0.030 * sr);

    std::vector<juce::int64> onsets;
    if (activation != nullptr)
    {
        // golpes = picos de la activacion de este stem
        const auto& act = *activation;
        const int NA = (int) act.size();
        const float amax = NA > 0 ? *std::max_element (act.begin(), act.end()) : 0.0f;
        const float thrRel = juce::jmap (sens, 0.30f, 0.04f);
        const int aPeak = std::max (1, (int) std::lround (0.025 * sr / actHop));
        const int aMed = std::max (2, (int) std::lround (0.15 * sr / actHop));
        for (int n = 0; n < NA && amax > 0 && (int) onsets.size() < maxHits; ++n)
        {
            const float v = act[(size_t) n];
            if (v < thrRel * amax) continue;
            bool isPeak = true;
            for (int j = std::max (0, n - aPeak); j <= std::min (NA - 1, n + aPeak) && isPeak; ++j)
                if (act[(size_t) j] > v || (act[(size_t) j] == v && j < n)) isPeak = false;
            if (! isPeak) continue;
            std::vector<float> win;
            for (int j = std::max (0, n - aMed); j <= std::min (NA - 1, n + aMed); ++j) win.push_back (act[(size_t) j]);
            if (v < 2.0f * median (win)) continue;

            const juce::int64 approx = (juce::int64) n * actHop;
            if (approx > len - (juce::int64) (0.012 * sr)) break;
            const int mf = std::min (N - 1, (int) (approx / hop));
            float after = 0;
            for (int j = mf; j <= std::min (N - 1, mf + (int) std::lround (40 * framesPerMs)); ++j)
                after = std::max (after, frameEnergy[(size_t) j]);
            if (10.0f * std::log10 (after / maxFrameEnergy + 1e-12f) < silenceDb) continue;

            const juce::int64 pos = refineOnset (x, len, approx - actFft / 2, approx + actFft / 4);
            if (pos > len - (juce::int64) (0.012 * sr)) continue;
            if (! onsets.empty() && pos - onsets.back() < minGap) continue;
            onsets.push_back (pos);
        }
    }
    else
    for (int n = 0; n < N && (int) onsets.size() < maxHits; ++n)
    {
        const float f = flux[(size_t) n];
        if (f <= 0) continue;
        bool isPeak = true;
        for (int j = std::max (0, n - peakHalf); j <= std::min (N - 1, n + peakHalf) && isPeak; ++j)
            if (flux[(size_t) j] > f || (flux[(size_t) j] == f && j < n)) isPeak = false;
        if (! isPeak) continue;

        std::vector<float> win;
        for (int j = std::max (0, n - medianHalf); j <= std::min (N - 1, n + medianHalf); ++j) win.push_back (flux[(size_t) j]);
        if (f < median (win) + delta) continue;

        // descarta ruido de fondo: el cuadro despues del golpe debe tener energia suficiente
        float after = 0;
        for (int j = n; j <= std::min (N - 1, n + (int) std::lround (15 * framesPerMs)); ++j)
            after = std::max (after, frameEnergy[(size_t) j]);
        if (10.0f * std::log10 (after / maxFrameEnergy + 1e-12f) < silenceDb) continue;

        const juce::int64 approx = (juce::int64) n * hop;
        if (approx > len - (juce::int64) (0.012 * sr)) break; // golpe cortado al final del archivo
        const juce::int64 pos = refineOnset (x, len, approx - spec.fftSize / 2, approx + spec.fftSize / 2);
        if (pos > len - (juce::int64) (0.012 * sr)) continue;
        if (! onsets.empty() && pos - onsets.back() < minGap)
        {
            // dos detecciones del mismo golpe: quedarse con la primera
            continue;
        }
        onsets.push_back (pos);
    }
    std::sort (onsets.begin(), onsets.end());
    if (onsets.empty()) return out;

    // ---- 2. Huella de cada golpe (sin lo que ya sonaba antes) ----
    const int H = (int) onsets.size();
    std::vector<HitFeature> feats ((size_t) H);
    std::vector<int> frameStart ((size_t) H), frameLimit ((size_t) H);
    for (int h = 0; h < H; ++h)
    {
        auto& hf = feats[(size_t) h];
        const juce::int64 pos = onsets[(size_t) h];
        // cuadro cuya ventana es casi toda posterior al ataque
        const int f0 = std::min (N - 1, (int) ((pos + spec.fftSize / 4 + hop - 1) / hop));
        const juce::int64 nextPos = h + 1 < H ? onsets[(size_t) h + 1] : len + spec.fftSize;
        const int fLimit = std::min (N - 1, (int) ((nextPos - spec.fftSize / 4) / hop));
        frameStart[(size_t) h] = f0;
        frameLimit[(size_t) h] = std::max (f0, fLimit);

        // fondo: lo que sonaba justo antes del golpe (colas de otros sonidos)
        float bg[numMel] {};
        {
            const int fb = (int) ((pos - spec.fftSize * 3 / 4) / hop);
            int cnt = 0;
            for (int n = fb - 1; n <= fb; ++n)
                if (n >= 0 && n < N) { for (int k = 0; k < numMel; ++k) bg[k] += spec.frame (n)[k]; ++cnt; }
            if (cnt > 0) for (auto& v : bg) v /= (float) cnt;
        }

        for (int s = 0; s < numSegments; ++s)
        {
            int a = f0 + (int) std::floor (segmentMs[s] * framesPerMs);
            int b = f0 + (int) std::ceil (segmentMs[s + 1] * framesPerMs);
            if (s == 0) b = std::max (a + 1, b);
            b = std::min (b, s == 0 ? std::max (a + 1, frameLimit[(size_t) h] + 1) : frameLimit[(size_t) h] + 1);
            b = std::min (b, N);
            if (a >= b) { hf.valid[s] = false; continue; }
            for (int n = a; n < b; ++n)
                for (int k = 0; k < numMel; ++k) hf.seg[s][k] += spec.frame (n)[k];
            for (int k = 0; k < numMel; ++k)
                hf.seg[s][k] = std::max (hf.seg[s][k] / (float) (b - a) - bg[k], floorE);
            hf.valid[s] = true;
        }

        float peak = -1000, sum = 0;
        for (int k = 0; k < numMel; ++k) sum += hf.seg[0][k];
        hf.energy = sum;
        for (int s = 0; s < numSegments; ++s)
            if (hf.valid[s])
                for (int k = 0; k < numMel; ++k)
                {
                    hf.shape[s][k] = 10.0f * std::log10 (hf.seg[s][k] + floorE);
                    if (s == 0) peak = std::max (peak, hf.shape[s][k]);
                }
        double meanDb = 0;
        for (int k = 0; k < numMel; ++k) { hf.shape[0][k] = std::max (hf.shape[0][k], peak - 50.0f); meanDb += hf.shape[0][k]; }
        meanDb /= numMel;
        for (int s = 0; s < numSegments; ++s)
            if (hf.valid[s])
                for (int k = 0; k < numMel; ++k)
                    hf.shape[s][k] = std::max (hf.shape[s][k], peak - 50.0f) - (float) meanDb;
    }
    if (shouldExit && shouldExit()) return out;

    // ---- 3. Agrupar en sonidos distintos (la cantidad sale sola) ----
    const float threshold = juce::jmap (juce::jlimit (0.0f, 1.0f, settings.separation), 14.0f, 3.0f);
    int K = 0;
    auto label = cluster (feats, threshold, K);

    // plantilla tiempo-frecuencia de cada grupo: los 4 tramos (0-120 ms)
    constexpr int fitDims = numMel * numSegments;
    using Vec = std::vector<double>;
    std::vector<Vec> centroid ((size_t) K, Vec (fitDims, 0.0));
    std::vector<int> counts ((size_t) K, 0);
    {
        std::vector<std::array<int, numSegments>> segCount ((size_t) K);
        for (auto& a : segCount) a.fill (0);
        for (int h = 0; h < H; ++h)
        {
            const int c = label[(size_t) h];
            const auto& hf = feats[(size_t) h];
            // energia normalizada por golpe para que los golpes fuertes no dominen la forma
            const double norm = 1.0 / (hf.energy + 1e-30);
            for (int s = 0; s < numSegments; ++s)
            {
                if (! hf.valid[s]) continue;
                for (int k = 0; k < numMel; ++k) centroid[(size_t) c][(size_t) (s * numMel + k)] += hf.seg[s][k] * norm;
                segCount[(size_t) c][(size_t) s]++;
            }
            counts[(size_t) c]++;
        }
        for (int c = 0; c < K; ++c)
        {
            double meanE = 0;
            for (int h = 0; h < H; ++h) if (label[(size_t) h] == c) meanE += feats[(size_t) h].energy;
            meanE /= std::max (1, counts[(size_t) c]);
            for (int s = 0; s < numSegments; ++s)
                for (int k = 0; k < numMel; ++k)
                {
                    auto& v = centroid[(size_t) c][(size_t) (s * numMel + k)];
                    if (segCount[(size_t) c][(size_t) s] > 0) v = v / segCount[(size_t) c][(size_t) s] * meanE;
                    else v = s > 0 ? centroid[(size_t) c][(size_t) ((s - 1) * numMel + k)] * 0.5 : 0.0; // tramo tapado por el siguiente golpe
                }
        }
    }

    auto sumOf = [] (const Vec& v, int from, int to) { double s = 0; for (int i = from; i < to; ++i) s += v[(size_t) i]; return s; };
    auto dbError = [&] (const Vec& target, const Vec& fit)
    {
        double peak = 0;
        for (double v : target) peak = std::max (peak, v);
        double e = 0; int n = 0;
        for (size_t i = 0; i < target.size(); ++i)
        {
            if (target[i] < peak * 1e-4) continue;
            const double d = 10.0 * std::log10 ((target[i] + 1e-30) / (fit[i] + peak * 1e-6));
            e += d * d; ++n;
        }
        return n > 0 ? std::sqrt (e / n) : 100.0;
    };

#ifdef REDRUM_DEBUG
    for (int c = 0; c < K; ++c)
    {
        std::printf ("cluster %d n=%d :", c, counts[(size_t) c]);
        for (int h = 0; h < H; ++h) if (label[(size_t) h] == c) std::printf (" %.3f", onsets[(size_t) h] / sr);
        std::printf ("\n");
    }
#endif
    // ---- 4. Golpes simultaneos ----
    // Un grupo "contiene" a otro si en las bandas propias del otro tiene su misma forma
    // (p.ej. kick + hi-hat contiene al hi-hat). Lo que sobra es el otro sonido.
    struct Contain { bool ok = false; double alpha = 0, score = 1e9; Vec residual; };
    auto contains = [&] (const Vec& C, int a) -> Contain
    {
        Contain r;
        const auto& A = centroid[(size_t) a];
        double peakA = 0;
        for (double v : A) peakA = std::max (peakA, v);
        if (peakA <= 0) return r;
        std::vector<int> Sa;
        for (int i = 0; i < fitDims; ++i) if (A[(size_t) i] >= peakA * 0.0316) Sa.push_back (i); // -15 dB
        if (Sa.size() < 4) return r;
        std::vector<float> ratioDb;
        for (int i : Sa) ratioDb.push_back ((float) (10.0 * std::log10 ((C[(size_t) i] + 1e-30) / A[(size_t) i])));
        std::vector<float> sorted = ratioDb;
        std::sort (sorted.begin(), sorted.end());
        const float p20 = sorted[sorted.size() / 5];
        double mean = 0, sq = 0;
        for (float v : ratioDb) { mean += v; sq += v * v; }
        mean /= ratioDb.size();
        const double sdv = std::sqrt (std::max (0.0, sq / ratioDb.size() - mean * mean));
        DBG_C ("\na=%d sd=%.2f", a, sdv);
        if (sdv > 3.0) return r;
        const double alpha = std::pow (10.0, p20 / 10.0);
        double inSaC = 0, inSaA = 0;
        for (int i : Sa) { inSaC += C[(size_t) i]; inSaA += alpha * A[(size_t) i]; }
        DBG_C (" expl=%.2f", inSaA / inSaC);
        if (inSaA < 0.6 * inSaC) return r;
        Vec R (fitDims);
        for (int i = 0; i < fitDims; ++i) R[(size_t) i] = std::max (C[(size_t) i] - alpha * A[(size_t) i], 0.0);
        const double totR = sumOf (R, 0, fitDims), totC = sumOf (C, 0, fitDims);
        double inSaR = 0;
        for (int i : Sa) inSaR += R[(size_t) i];
        DBG_C (" R/C=%.2f RinSa=%.2f", totR / totC, inSaR / totR);
        if (totR < 0.2 * totC || inSaR > 0.35 * totR) return r;
        // la parte del otro sonido tiene que pesar algo (no un roce)
        double peakC = 0, peakCinSa = 0;
        for (double v : C) peakC = std::max (peakC, v);
        for (int i : Sa) peakCinSa = std::max (peakCinSa, C[(size_t) i]);
        const double share = alpha * sumOf (A, 0, fitDims) / totC;
        DBG_C (" share=%.4f lvl=%.1fdB", share, 10 * std::log10 (peakCinSa / peakC + 1e-30));
        if (share < 0.0003 || peakCinSa < peakC * 6.3e-5) return r; // -42 dB
        // el otro sonido debe ser una "isla": justo al lado de sus bandas el resto debe ser mucho mas debil
        // (evita confundir un armonico del kick con una conga, por ejemplo)
        std::vector<bool> inSa ((size_t) fitDims, false);
        for (int i : Sa) inSa[(size_t) i] = true;
        double neigh = 0; int nn = 0;
        for (int i : Sa)
        {
            const int k = i % numMel;
            for (int dk : { -2, -1, 1, 2 })
            {
                const int kk = k + dk;
                if (kk < 0 || kk >= numMel || inSa[(size_t) (i + dk)]) continue;
                neigh += R[(size_t) (i + dk)]; ++nn;
            }
        }
        const double meanSaA = inSaA / Sa.size();
        const double island = nn > 0 ? neigh / nn / (meanSaA + 1e-30) : 0.0;
        DBG_C (" island=%.3f n=%d", island, (int) Sa.size());
        if (island > 0.25) return r;
        r.ok = true; r.alpha = alpha; r.score = sdv; r.residual = std::move (R);
        return r;
    };

    std::vector<Decomp> dec ((size_t) K);
    std::vector<bool> isPure ((size_t) K, true);
    if (settings.splitSimultaneous && K >= 2)
    {
        std::vector<std::vector<Contain>> test ((size_t) K, std::vector<Contain> ((size_t) K));
        for (int c = 0; c < K; ++c)
            for (int a = 0; a < K; ++a)
                if (a != c)
                {
                    test[(size_t) c][(size_t) a] = contains (centroid[(size_t) c], a);
                    if (test[(size_t) c][(size_t) a].ok) isPure[(size_t) c] = false;
                }
        // cada grupo compuesto se explica con el grupo puro que mejor encaja
        std::vector<Contain> best ((size_t) K);
        std::vector<int> bestA ((size_t) K, -1);
        for (int c = 0; c < K; ++c)
            for (int a = 0; a < K; ++a)
                if (a != c && isPure[(size_t) a] && test[(size_t) c][(size_t) a].ok
                    && test[(size_t) c][(size_t) a].score < best[(size_t) c].score)
                { best[(size_t) c] = test[(size_t) c][(size_t) a]; bestA[(size_t) c] = a; }
        for (int c = 0; c < K; ++c)
        {
            const int a = bestA[(size_t) c];
            if (a < 0) continue;
            auto& d = dec[(size_t) c];
            d.kind = Kind::contains; d.a = a; d.alpha = best[(size_t) c].alpha; d.residual = best[(size_t) c].residual;
        }
        // si lo que sobra es otro sonido que ya existe, este grupo desaparece
        auto ownSpectrum = [&] (int b) -> const Vec& { return dec[(size_t) b].kind == Kind::contains ? dec[(size_t) b].residual : centroid[(size_t) b]; };
        std::vector<int> mergedInto ((size_t) K, -1);
        for (int c = 0; c < K; ++c)
        {
            auto& d = dec[(size_t) c];
            if (d.kind != Kind::contains) continue;
            const int a = d.a;
            int bestB = -1; double bestErr = 3.0, bestBeta = 0;
            for (int b = 0; b < K; ++b)
            {
                if (b == c || b == a || dec[(size_t) b].kind == Kind::combo) continue;
                const auto& B = ownSpectrum (b);
                double bb = 0, br = 0;
                for (int i = 0; i < fitDims; ++i) { bb += B[(size_t) i] * B[(size_t) i]; br += B[(size_t) i] * d.residual[(size_t) i]; }
                const double beta = br / (bb + 1e-30);
                if (beta <= 0) continue;
                Vec fit (fitDims);
                for (int i = 0; i < fitDims; ++i) fit[(size_t) i] = beta * B[(size_t) i];
                const double err = dbError (d.residual, fit);
                if (err < bestErr) { bestErr = err; bestB = b; bestBeta = beta; }
            }
            if (bestB >= 0) { d.kind = Kind::combo; d.b = bestB; d.beta = bestBeta; mergedInto[(size_t) c] = bestB; }
        }
    }

    // ---- 5. Lista final de golpes ----
    // Cada golpe se revisa por separado: si encima del sonido principal hay otro sonido
    // puro (p.ej. un hi-hat sobre el kick), se agrega tambien ese golpe.
    struct RawHit { juce::int64 pos; float strength; int cluster; };
    std::vector<RawHit> raw;
    for (int h = 0; h < H; ++h)
    {
        const int c = label[(size_t) h];
        const auto& hf = feats[(size_t) h];
        const auto& d = dec[(size_t) c];
        if (d.kind == Kind::combo)
        {
            const double scale = hf.energy / (sumOf (centroid[(size_t) c], 0, numMel) + 1e-30);
            const Vec& B = dec[(size_t) d.b].kind == Kind::contains ? dec[(size_t) d.b].residual : centroid[(size_t) d.b];
            raw.push_back ({ onsets[(size_t) h], (float) std::sqrt (d.alpha * sumOf (centroid[(size_t) d.a], 0, numMel) * scale), d.a });
            raw.push_back ({ onsets[(size_t) h], (float) std::sqrt (d.beta * sumOf (B, 0, numMel) * scale), d.b });
            out.combinedHits++;
            continue;
        }
        Vec Ch (fitDims);
        for (int sIdx = 0; sIdx < numSegments; ++sIdx)
            for (int k = 0; k < numMel; ++k)
                Ch[(size_t) (sIdx * numMel + k)] = hf.valid[sIdx] ? hf.seg[sIdx][k]
                                                  : (sIdx > 0 ? Ch[(size_t) ((sIdx - 1) * numMel + k)] * 0.5 : 0.0);
        bool extra = false;
        if (settings.splitSimultaneous)
        {
            std::vector<bool> used ((size_t) K, false);
            used[(size_t) c] = true;
            for (int round = 0; round < 2; ++round)
            {
                int bestA = -1; Contain best;
                for (int a = 0; a < K; ++a)
                {
                    if (used[(size_t) a] || ! isPure[(size_t) a] || dec[(size_t) a].kind != Kind::pure) continue;
                    auto r = contains (Ch, a);
                    if (r.ok && r.score < best.score) { best = std::move (r); bestA = a; }
                }
                if (bestA < 0) break;
                raw.push_back ({ onsets[(size_t) h], (float) std::sqrt (best.alpha * sumOf (centroid[(size_t) bestA], 0, numMel)), bestA });
                used[(size_t) bestA] = true;
                Ch = best.residual;
                extra = true;
            }
        }
        raw.push_back ({ onsets[(size_t) h], (float) std::sqrt (std::max (sumOf (Ch, 0, numMel), 0.05 * hf.energy)), c });
        if (extra) out.combinedHits++;
    }

    std::vector<int> soundClusters;
    std::vector<int> soundOf ((size_t) K, -1);
    for (int c = 0; c < K; ++c)
        if (dec[(size_t) c].kind != Kind::combo) { soundOf[(size_t) c] = (int) soundClusters.size(); soundClusters.push_back (c); }

    // ---- 6. Nombrar cada sonido segun su espectro y su caida ----
    struct Desc { juce::String category; double decayMs, centroid; float low, mid, high; };
    std::vector<Desc> desc;
    for (int c : soundClusters)
    {
        const Vec& cen = dec[(size_t) c].kind == Kind::contains ? dec[(size_t) c].residual : centroid[(size_t) c];
        double eLow = 0, eLowMid = 0, eMid = 0, eHigh = 0, tot = 0, logC = 0, domE = 0, domHz = 100;
        for (int k = 0; k < numMel; ++k)
        {
            const double e = cen[(size_t) k] + cen[(size_t) (numMel + k)];
            const double f = spec.bandHz[(size_t) k];
            if (f < 120) eLow += e; else if (f < 500) eLowMid += e; else if (f < 4000) eMid += e; else eHigh += e;
            tot += e; logC += e * std::log (f);
            if (e > domE) { domE = e; domHz = f; }
        }
        tot = std::max (tot, 1e-30);
        const double centroidHz = std::exp (logC / tot);

        double lg = 0, ar = 0; int nb = 0;
        for (int k = 0; k < numMel; ++k)
        {
            const double f = spec.bandHz[(size_t) k];
            if (f < 200 || f > 12000) continue;
            const double e = cen[(size_t) k] + 1e-30;
            lg += std::log (e); ar += e; ++nb;
        }
        const double flatness = nb > 0 ? std::exp (lg / nb) / (ar / nb) : 0;

        // caida: tiempo hasta bajar 20 dB en las bandas dominantes de este sonido
        std::vector<int> bands ((size_t) numMel);
        std::iota (bands.begin(), bands.end(), 0);
        std::sort (bands.begin(), bands.end(), [&] (int p, int q) { return cen[(size_t) p] > cen[(size_t) q]; });
        std::vector<bool> use ((size_t) numMel, false);
        double acc = 0;
        const double sum0 = sumOf (cen, 0, numMel);
        for (int b : bands) { use[(size_t) b] = true; acc += cen[(size_t) b]; if (acc > 0.7 * sum0) break; }

        std::vector<float> decays, lowerBounds;
        for (int h = 0; h < H; ++h)
        {
            if (label[(size_t) h] != c) continue;
            const int f0 = frameStart[(size_t) h], fl = frameLimit[(size_t) h];
            auto bandE = [&] (int n) { float s = 0; for (int k = 0; k < numMel; ++k) if (use[(size_t) k]) s += spec.frame (n)[k]; return s; };
            float peak = 0; int peakN = f0;
            for (int n = f0; n <= std::min (fl, f0 + (int) std::lround (30 * framesPerMs)); ++n)
                if (bandE (n) > peak) { peak = bandE (n); peakN = n; }
            bool reached = false;
            for (int n = peakN; n <= fl; ++n)
                if (bandE (n) < peak * 0.01f) { decays.push_back ((float) ((n - f0) / framesPerMs + 6.0)); reached = true; break; }
            if (! reached) lowerBounds.push_back ((float) ((fl - f0) / framesPerMs + 6.0));
        }
        double decay = 0;
        if (! decays.empty() && decays.size() >= lowerBounds.size())
            decay = median (decays);
        else if (! lowerBounds.empty())
            decay = std::max ((double) *std::max_element (lowerBounds.begin(), lowerBounds.end()),
                              decays.empty() ? 0.0 : (double) median (decays));

        const double low = eLow / tot, lowMid = eLowMid / tot, mid = eMid / tot, high = eHigh / tot;
        DBG_C ("sonido c=%d low=%.2f lowmid=%.2f mid=%.2f high=%.2f cent=%.0f dom=%.0f flat=%.2f decay=%.0f\n", c, low, lowMid, mid, high, centroidHz, domHz, flatness, decay);
        juce::String cat;
        if (low + 0.5 * lowMid > 0.55 && domHz < 160)
            cat = decay > 400 ? "808" : "Kick";
        else if (high > 0.55)
            cat = decay < 100 ? (centroidHz < 6000 && decay < 50 && flatness > 0.5 ? "Shaker" : "Hi-Hat cerrado")
                              : decay < 400 ? "Hi-Hat abierto" : "Platillo";
        else if (flatness > 0.3 && mid + high > 0.25)
            cat = (low + lowMid > 0.15) ? "Snare" : "Clap";
        else if (domHz < 230 && decay > 100)
            cat = "Tom";
        else if (decay < 50 && centroidHz > 1500)
            cat = "Rim / Clave";
        else if (centroidHz < 2500)
            cat = "Conga / Bongo";
        else
            cat = "Percusion";

        // cada stem solo puede tener ciertos tipos de sonido
        auto isAny = [&] (std::initializer_list<const char*> l) { for (auto* c : l) if (cat == c) return true; return false; };
        if (stem == stemKick && isAny ({ "Hi-Hat cerrado", "Hi-Hat abierto", "Platillo", "Shaker", "Snare", "Clap", "Rim / Clave" }))
            cat = domHz < 160 ? "Kick" : "Tom";
        else if (stem == stemHats && ! isAny ({ "Hi-Hat cerrado", "Hi-Hat abierto", "Platillo", "Shaker" }))
            cat = decay < 100 ? "Hi-Hat cerrado" : decay < 400 ? "Hi-Hat abierto" : "Platillo";
        else if (stem == stemSnare && isAny ({ "Kick", "808" }))
            cat = "Tom";
        else if ((stem == stemSnare || stem == stemPerc) && isAny ({ "Hi-Hat cerrado", "Hi-Hat abierto", "Platillo" }))
            cat = "Percusion";
        else if (stem == stemPerc && isAny ({ "Kick", "808" }))
            cat = "Tom";

        desc.push_back ({ cat, decay, centroidHz, (float) low, (float) (lowMid + mid), (float) high });
    }

    // ordenar casillas: kick, snare, ... y dentro de cada tipo de grave a agudo
    std::vector<int> order (soundClusters.size());
    std::iota (order.begin(), order.end(), 0);
    std::sort (order.begin(), order.end(), [&] (int p, int q)
    {
        const int cp = categoryOrder().indexOf (desc[(size_t) p].category), cq = categoryOrder().indexOf (desc[(size_t) q].category);
        if (cp != cq) return cp < cq;
        return desc[(size_t) p].centroid < desc[(size_t) q].centroid;
    });
    std::vector<int> finalIndex (soundClusters.size());
    for (size_t i = 0; i < order.size(); ++i) finalIndex[(size_t) order[i]] = (int) i;

    out.sounds.resize (soundClusters.size());
    std::map<juce::String, int> seen, total;
    for (auto& d : desc) total[d.category]++;
    for (size_t i = 0; i < order.size(); ++i)
    {
        const auto& d = desc[(size_t) order[i]];
        auto& s = out.sounds[i];
        s.category = d.category;
        const int nth = ++seen[d.category];
        s.label = total[d.category] > 1 ? d.category + " " + juce::String (nth) : d.category;
        s.decayMs = d.decayMs; s.lowFrac = d.low; s.midFrac = d.mid; s.highFrac = d.high;
        s.centroidHz = d.centroid; s.stem = stem;
    }

    std::vector<float> maxStrength (out.sounds.size(), 1e-12f);
    for (auto& r : raw)
    {
        const int s = finalIndex[(size_t) soundOf[(size_t) r.cluster]];
        maxStrength[(size_t) s] = std::max (maxStrength[(size_t) s], r.strength);
    }
    for (auto& r : raw)
    {
        Hit hit;
        hit.position = r.pos;
        hit.sound = finalIndex[(size_t) soundOf[(size_t) r.cluster]];
        hit.gain = juce::jlimit (0.05f, 1.0f, r.strength / maxStrength[(size_t) hit.sound]);
        hit.level = r.strength;
        out.hits.push_back (hit);
    }
    std::stable_sort (out.hits.begin(), out.hits.end(), [] (const Hit& a, const Hit& b) { return a.position < b.position; });
    updateCounts (out);
    return out;
}

// ---------------------------------------------------------------------------
// Reconocimiento por repeticion (idea tipo Melodyne):
// 1. Cada sonido se repite en el loop. Su "huella" (espectro en el tiempo, ~150 ms) se aprende
//    de lo que tienen en comun sus repeticiones: un percentil bajo por banda y cuadro, asi lo que
//    suena encima solo en algunas repeticiones (una conga, un hi-hat) no entra en la huella.
// 2. Todo el loop se vuelve a explicar como suma de esas huellas (NMFD con plantillas fijas, mas
//    dos componentes libres para lo que no es percusion). Cada sonido tiene su propia activacion:
//    un golpe de kick con un hi-hat encima activa las dos.
// 3. Los picos de cada activacion son los golpes definitivos.
static void refitByRepetition (Analysis& out, const Stems& st, const juce::AudioBuffer<float>& mono, double sr,
                               float sensitivity, const std::function<bool()>& shouldExit)
{
    const int S = (int) out.sounds.size();
    const int N = st.numFrames, B = st.numBands, hop = st.hop;
    if (S == 0 || N < 8 || B < 8 || st.percBands.size() != (size_t) N * (size_t) B) return;
    const double hopSec = hop / sr;
    const int T = std::max (6, (int) std::lround (0.15 / hopSec));
    const int numFree = 2, K = S + numFree;

    std::vector<float> V ((size_t) N * (size_t) B);
    for (size_t i = 0; i < V.size(); ++i) V[i] = std::sqrt (st.percBands[i]) + 1e-9f;
    auto frameOf = [&] (juce::int64 pos) { return juce::jlimit (0, N - 1, (int) std::lround ((double) pos / hop)); };

    // ---- 1. Huellas ----
    std::vector<float> W ((size_t) K * (size_t) T * (size_t) B, 0.0f);
    auto Widx = [&] (int k, int t, int b) { return ((size_t) k * (size_t) T + (size_t) t) * (size_t) B + (size_t) b; };
    std::vector<bool> known ((size_t) S, false);
    const int near = 2; // cuadros: dos golpes "a la vez"

    // aprende la huella de un sonido. Si ya se conocen otros sonidos que suenan a la vez en
    // alguna repeticion, se restan primero (como pelar capas): asi el hi-hat que cae sobre
    // todos los kicks no termina dentro de la huella del kick.
    auto learn = [&] (int so)
    {
        struct Inst { int frame; double score; juce::int64 pos; };
        std::vector<Inst> inst;
        for (size_t i = 0; i < out.hits.size(); ++i)
        {
            if (out.hits[i].sound != so) continue;
            const auto pos = out.hits[i].position;
            int others = 0;
            for (size_t j = 0; j < out.hits.size(); ++j)
                if (j != i && out.hits[j].position > pos - (juce::int64) (0.03 * sr) && out.hits[j].position < pos + (juce::int64) T * hop
                    && ! (known[(size_t) out.hits[j].sound] && std::abs (frameOf (out.hits[j].position) - frameOf (pos)) <= near))
                    ++others;
            inst.push_back ({ frameOf (pos), (others == 0 ? 2.0 : 1.0 / (1 + others)) * out.hits[i].gain, pos });
        }
        if (inst.empty()) return false;
        std::sort (inst.begin(), inst.end(), [] (const Inst& x, const Inst& y) { return x.score > y.score; });
        if (inst.size() > 8) inst.resize (8);

        std::vector<std::vector<float>> patches;
        for (auto& in : inst)
        {
            std::vector<float> p ((size_t) T * (size_t) B, 0.0f);
            const int fb = std::max (0, in.frame - 2); // fondo: lo que sonaba antes
            for (int t = 0; t < T; ++t)
                for (int b = 0; b < B; ++b)
                {
                    const int n = std::min (N - 1, in.frame + t);
                    p[(size_t) t * (size_t) B + (size_t) b] = std::max (0.0f, V[(size_t) n * (size_t) B + (size_t) b] - V[(size_t) fb * (size_t) B + (size_t) b]);
                }
            // restar los sonidos ya conocidos que suenan a la vez
            for (auto& h : out.hits)
            {
                const int o = h.sound;
                if (o == so || ! known[(size_t) o] || std::abs (frameOf (h.position) - in.frame) > near) continue;
                std::vector<float> own ((size_t) B, 0.0f);
                for (int t = 0; t < 3; ++t) for (int b = 0; b < B; ++b) own[(size_t) b] += W[Widx (o, t, b)];
                const float ownMax = *std::max_element (own.begin(), own.end());
                std::vector<float> ratios;
                for (int t = 0; t < 3; ++t)
                    for (int b = 0; b < B; ++b)
                        if (own[(size_t) b] >= 0.3f * ownMax)
                            ratios.push_back (p[(size_t) t * (size_t) B + (size_t) b] / (W[Widx (o, t, b)] + 1e-20f));
                if (ratios.empty()) continue;
                std::sort (ratios.begin(), ratios.end());
                const float alpha = ratios[ratios.size() / 4]; // prudente: percentil 25
                for (int t = 0; t < T; ++t)
                    for (int b = 0; b < B; ++b)
                    {
                        float& v = p[(size_t) t * (size_t) B + (size_t) b];
                        v = std::max (0.0f, v - alpha * W[Widx (o, t, b)]);
                    }
            }
            double tot = 0;
            for (int t = 0; t < 3; ++t) for (int b = 0; b < B; ++b) tot += p[(size_t) t * (size_t) B + (size_t) b];
            if (tot <= 0) continue;
            for (auto& v : p) v = (float) (v / tot);
            patches.push_back (std::move (p));
        }
        if (patches.empty()) return false;
        // lo comun entre repeticiones: percentil 35 (con 1-2 repeticiones, la mas limpia)
        const size_t q = patches.size() <= 2 ? 0 : (size_t) std::floor (0.35 * (double) (patches.size() - 1));
        std::vector<float> col (patches.size());
        double sum = 0;
        for (int t = 0; t < T; ++t)
            for (int b = 0; b < B; ++b)
            {
                float v;
                if (patches.size() <= 2) v = patches[0][(size_t) t * (size_t) B + (size_t) b];
                else
                {
                    for (size_t i = 0; i < patches.size(); ++i) col[i] = patches[i][(size_t) t * (size_t) B + (size_t) b];
                    std::nth_element (col.begin(), col.begin() + (long) q, col.end());
                    v = col[q];
                }
                W[Widx (so, t, b)] = v + 1e-7f;
                sum += v + 1e-7f;
            }
        for (int t = 0; t < T; ++t) for (int b = 0; b < B; ++b) W[Widx (so, t, b)] = (float) (W[Widx (so, t, b)] / sum);
        return true;
    };

    // orden: primero los sonidos que mas veces suenan solos
    std::vector<std::pair<double, int>> isolation;
    for (int so = 0; so < S; ++so)
    {
        int alone = 0, total = 0;
        for (size_t i = 0; i < out.hits.size(); ++i)
        {
            if (out.hits[i].sound != so) continue;
            ++total;
            bool other = false;
            for (size_t j = 0; j < out.hits.size() && ! other; ++j)
                if (j != i && std::abs (frameOf (out.hits[j].position) - frameOf (out.hits[i].position)) <= near) other = true;
            alone += other ? 0 : 1;
        }
        isolation.push_back ({ total > 0 ? (double) alone / total + 0.01 * alone : 0.0, so });
    }
    std::sort (isolation.begin(), isolation.end(), [] (auto& x, auto& y) { return x.first > y.first; });
    // dos pasadas: en la segunda cada huella se recalcula restando todas las demas
    for (int pass = 0; pass < 2; ++pass)
        for (auto& [score, so] : isolation)
        {
            juce::ignoreUnused (score);
            const bool wasKnown = known[(size_t) so];
            known[(size_t) so] = false; // no restarse a si mismo
            known[(size_t) so] = learn (so) || wasKnown;
        }

    // componentes libres (bajo, acordes, ruido): una grave y una ancha
    for (int c = 0; c < numFree; ++c)
    {
        double sum = 0;
        for (int t = 0; t < T; ++t)
            for (int b = 0; b < B; ++b)
            {
                const double shape = (c == 0 ? std::exp (-(double) b / (B * 0.2)) : 1.0) + 0.01;
                W[Widx (S + c, t, b)] = (float) shape;
                sum += shape;
            }
        for (int t = 0; t < T; ++t) for (int b = 0; b < B; ++b) W[Widx (S + c, t, b)] = (float) (W[Widx (S + c, t, b)] / sum);
    }
    if (shouldExit && shouldExit()) return;

    // ---- 2. NMFD con huellas fijas ----
    double meanV = 0;
    for (float v : V) meanV += v;
    meanV /= (double) V.size();
    std::vector<float> H ((size_t) K * (size_t) N, (float) (meanV * B / K));
    std::vector<float> L ((size_t) N * (size_t) B), R ((size_t) N * (size_t) B);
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
                    if (h <= 1e-12f) continue;
                    float* l = &L[(size_t) (n + t) * (size_t) B];
                    for (int b = 0; b < B; ++b) l[b] += w[b] * h;
                }
            }
    };
    for (int it = 0; it < 60; ++it)
    {
        if ((it & 7) == 0 && shouldExit && shouldExit()) return;
        approximate();
        for (size_t i = 0; i < R.size(); ++i) R[i] = V[i] / L[i];
        for (int k = 0; k < K; ++k)
        {
            double wsum = 0;
            for (int t = 0; t < T; ++t) for (int b = 0; b < B; ++b) wsum += W[Widx (k, t, b)];
            for (int n = 0; n < N; ++n)
            {
                double num = 0;
                for (int t = 0; t < T && n + t < N; ++t)
                {
                    const float* w = &W[Widx (k, t, 0)];
                    const float* r = &R[(size_t) (n + t) * (size_t) B];
                    float acc = 0;
                    for (int b = 0; b < B; ++b) acc += w[b] * r[b];
                    num += acc;
                }
                H[(size_t) k * (size_t) N + (size_t) n] *= (float) (num / (wsum + 1e-20));
            }
        }
        // las componentes libres se adaptan a lo que no es ningun sonido conocido
        if (it >= 5 && it % 2 == 1)
        {
            approximate();
            for (size_t i = 0; i < R.size(); ++i) R[i] = V[i] / L[i];
            for (int k = S; k < K; ++k)
            {
                double total = 0;
                for (int t = 0; t < T; ++t)
                {
                    double hs = 0;
                    for (int n = 0; n + t < N; ++n) hs += H[(size_t) k * (size_t) N + (size_t) n];
                    for (int b = 0; b < B; ++b)
                    {
                        double num = 0;
                        for (int n = 0; n + t < N; ++n) num += R[(size_t) (n + t) * (size_t) B + (size_t) b] * H[(size_t) k * (size_t) N + (size_t) n];
                        float& w = W[Widx (k, t, b)];
                        w = (float) (w * num / (hs + 1e-20)) + 1e-12f;
                        total += w;
                    }
                }
                for (int t = 0; t < T; ++t) for (int b = 0; b < B; ++b) W[Widx (k, t, b)] = (float) (W[Widx (k, t, b)] / total);
            }
        }
    }
    approximate();

    // ---- 3. Golpes = picos de cada activacion ----
    const int peakHalf = std::max (1, (int) std::lround (0.03 / hopSec));
    const int snap = std::max (1, (int) std::lround (0.015 / hopSec));
    const int rise = std::max (2, (int) std::lround (0.035 / hopSec));
    std::vector<Hit> hits;
    std::vector<float> share; // cuanto explica cada golpe nuevo (para resolver conflictos)
    for (int so = 0; so < S; ++so)
    {
        const float* act = &H[(size_t) so * (size_t) N];
        // activacion tipica de este sonido en sus golpes originales
        std::vector<float> typical;
        for (auto& h : out.hits)
            if (h.sound == so)
            {
                const int f = frameOf (h.position);
                float m = 0;
                for (int j = std::max (0, f - snap); j <= std::min (N - 1, f + snap); ++j) m = std::max (m, act[j]);
                typical.push_back (m);
            }
        if (typical.empty()) continue;
        const float ref = median (typical);
        const float thr = juce::jmap (juce::jlimit (0.0f, 1.0f, sensitivity), 0.45f, 0.15f) * ref;
        // bandas propias de este sonido
        std::vector<float> own ((size_t) B, 0.0f);
        for (int t = 0; t < std::min (T, 4); ++t) for (int b = 0; b < B; ++b) own[(size_t) b] += W[Widx (so, t, b)];
        const float ownMax = *std::max_element (own.begin(), own.end());

        for (int n = 0; n < N; ++n)
        {
            const float v = act[n];
#ifdef REDRUM_DEBUG
            if (std::getenv ("REDRUM_ACTDBG") && out.sounds[(size_t) so].category == std::getenv ("REDRUM_ACTDBG") && v > 0.05f * ref
                && (n == 0 || act[n - 1] <= v) && (n == N - 1 || act[n + 1] < v))
                std::printf ("  act %s %.3f s %.2f (umbral %.2f)\n", out.sounds[(size_t) so].label.toRawUTF8(), n * hopSec, v, thr);
#endif
            if (v < thr) continue;
            bool isPeak = true;
            for (int j = std::max (0, n - peakHalf); j <= std::min (N - 1, n + peakHalf) && isPeak; ++j)
                if (act[j] > v || (act[j] == v && j < n)) isPeak = false;
            if (! isPeak) continue;
            // un golpe sube de golpe: la activacion de antes debe ser mucho menor (una cola o un
            // ruido sostenido sube despacio y no cuenta)
            float before = 0;
            for (int j = std::max (0, n - 2 * rise); j <= n - rise; ++j) before = std::max (before, act[j]);
            if (n >= rise && v < 2.5f * before) continue;
            // este sonido debe explicar una parte real de la energia de sus bandas en ese momento
            double mine = 0, total = 0;
            for (int t = 0; t < 3 && n + t < N; ++t)
                for (int b = 0; b < B; ++b)
                {
                    if (own[(size_t) b] < 0.2f * ownMax) continue;
                    mine += W[Widx (so, t, b)] * v;
                    total += L[(size_t) (n + t) * (size_t) B + (size_t) b];
                }
            DBG_C ("refit %s %.3f s act %.2f (ref %.2f) parte %.2f\n", out.sounds[(size_t) so].label.toRawUTF8(), n * hopSec, v, ref, total > 0 ? mine / total : 0.0);
            if (total <= 0 || mine / total < 0.04) continue;

            // posicion precisa: la de un golpe ya detectado cerca, o se busca el ataque
            juce::int64 pos = -1, bestD = (juce::int64) snap * hop + 1;
            for (auto& h : out.hits)
            {
                const auto d = std::abs (h.position - (juce::int64) n * hop);
                if (d < bestD) { bestD = d; pos = h.position; }
            }
            // solo en instantes donde los stems vieron un ataque: el reconocimiento por repeticion
            // decide QUE sonidos hay en cada golpe, no inventa golpes en lugares nuevos
            // (en las pruebas, crear golpes nuevos agregaba mas falsos que aciertos)
            if (pos < 0) continue;
            Hit h;
            h.position = pos;
            h.sound = so;
            h.level = v;
            hits.push_back (h);
            share.push_back ((float) (mine / total));
        }
    }
    if (hits.empty()) return;

    // dos sonidos del mismo stem en el mismo instante (p.ej. hi-hat cerrado y abierto que
    // empiezan igual): se queda el que mejor explica ese momento
    {
        std::vector<bool> drop (hits.size(), false);
        for (size_t i = 0; i < hits.size(); ++i)
            for (size_t j = i + 1; j < hits.size(); ++j)
            {
                if (drop[i] || drop[j] || std::abs (hits[i].position - hits[j].position) > (juce::int64) snap * hop) continue;
                if (out.sounds[(size_t) hits[i].sound].stem != out.sounds[(size_t) hits[j].sound].stem) continue;
                // prioridad: el sonido que el analisis por stems ya habia puesto ahi
                auto hadIt = [&] (const Hit& x)
                {
                    for (auto& h : out.hits)
                        if (h.sound == x.sound && std::abs (h.position - x.position) <= (juce::int64) snap * hop) return true;
                    return false;
                };
                const bool hi = hadIt (hits[i]), hj = hadIt (hits[j]);
                if (hi != hj) { (hi ? drop[j] : drop[i]) = true; continue; }
                if (share[i] >= share[j]) drop[j] = true; else drop[i] = true;
            }
        std::vector<Hit> kept;
        for (size_t i = 0; i < hits.size(); ++i) if (! drop[i]) kept.push_back (hits[i]);
        hits = std::move (kept);
    }

    // ningun golpe que encontraron los stems se pierde sin reemplazo: si en ese instante el
    // reconocimiento por repeticion no puso ningun golpe, se conserva el original
    for (auto& h : out.hits)
    {
        bool covered = false;
        for (auto& g : hits) if (std::abs (g.position - h.position) <= (juce::int64) snap * hop) { covered = true; break; }
        if (! covered) { Hit k = h; k.level = -1.0f; hits.push_back (k); }
    }
    std::vector<float> maxLevel ((size_t) S, 1e-20f);
    for (auto& h : hits) maxLevel[(size_t) h.sound] = std::max (maxLevel[(size_t) h.sound], h.level);
    for (auto& h : hits)
        if (h.level >= 0) h.gain = juce::jlimit (0.05f, 1.0f, h.level / maxLevel[(size_t) h.sound]); // los conservados mantienen su fuerza
    std::stable_sort (hits.begin(), hits.end(), [] (const Hit& a, const Hit& b) { return a.position < b.position; });
    out.hits = std::move (hits);

    // sonidos que se quedaron sin golpes desaparecen
    std::vector<int> cnt ((size_t) S, 0), remap ((size_t) S, -1);
    for (auto& h : out.hits) cnt[(size_t) h.sound]++;
    std::vector<Sound> kept;
    for (int so = 0; so < S; ++so) if (cnt[(size_t) so] > 0) { remap[(size_t) so] = (int) kept.size(); kept.push_back (out.sounds[(size_t) so]); }
    out.sounds = std::move (kept);
    for (auto& h : out.hits) h.sound = remap[(size_t) h.sound];
    std::map<juce::String, int> seen, total;
    for (auto& so : out.sounds) total[so.category]++;
    for (auto& so : out.sounds)
        so.label = total[so.category] > 1 ? so.category + " " + juce::String (++seen[so.category]) : so.category;
}

Analysis analyse (const juce::AudioBuffer<float>& mono, double sr, const AnalysisSettings& settings,
                  std::function<bool()> shouldExit)
{
    if (! settings.separateStems)
        return analyseCore (mono, sr, settings, shouldExit, nullptr, 0, 0, -1);

    auto st = separate (mono, sr, true, shouldExit);
    if (shouldExit && shouldExit()) return {};
    if (! st.valid()) return analyseCore (mono, sr, settings, shouldExit, nullptr, 0, 0, -1);

    // cada stem se analiza por separado: sus golpes ya no tienen otros sonidos encima
    AnalysisSettings perStem = settings;
    perStem.splitSimultaneous = false;
    Analysis out;
    out.sampleRate = sr;
    out.length = mono.getNumSamples();
    for (int s = 0; s < stemRest; ++s)
    {
        auto part = analyseCore (st.audio[(size_t) s], sr, perStem, shouldExit, &st.activation[(size_t) s], st.hop, st.fftSize, s);
        if (shouldExit && shouldExit()) return {};
        const int offset = (int) out.sounds.size();
        for (auto& so : part.sounds) out.sounds.push_back (so);
        for (auto h : part.hits) { h.sound += offset; out.hits.push_back (h); }
    }

    // orden global de casillas y nombres numerados (Kick 1, Kick 2...)
    std::vector<int> order (out.sounds.size());
    std::iota (order.begin(), order.end(), 0);
    std::stable_sort (order.begin(), order.end(), [&] (int p, int q)
    {
        const int cp = categoryOrder().indexOf (out.sounds[(size_t) p].category), cq = categoryOrder().indexOf (out.sounds[(size_t) q].category);
        if (cp != cq) return cp < cq;
        return out.sounds[(size_t) p].centroidHz < out.sounds[(size_t) q].centroidHz;
    });
    std::vector<int> newIndex (order.size());
    std::vector<Sound> sorted;
    for (size_t i = 0; i < order.size(); ++i) { newIndex[(size_t) order[i]] = (int) i; sorted.push_back (out.sounds[(size_t) order[i]]); }
    out.sounds = std::move (sorted);
    std::map<juce::String, int> seen, total;
    for (auto& so : out.sounds) total[so.category]++;
    for (auto& so : out.sounds)
        so.label = total[so.category] > 1 ? so.category + " " + juce::String (++seen[so.category]) : so.category;
    for (auto& h : out.hits) h.sound = newIndex[(size_t) h.sound];
    std::stable_sort (out.hits.begin(), out.hits.end(), [] (const Hit& a, const Hit& b) { return a.position < b.position; });

    // fugas entre stems: un golpe debil que coincide con un golpe fuerte de otro stem
    // (p.ej. el cuerpo grave del snare que se cuela en el stem del kick) se descarta
    const auto tol = (juce::int64) (0.010 * sr);
    {
        // nivel tipico de referencia: el mayor entre el del propio sonido y el de todo su stem
        // (un sonido con un solo golpe que en realidad es fuga no se compara solo consigo mismo)
        std::vector<float> medLevel (out.sounds.size(), 0.0f);
        std::map<int, std::vector<float>> stemLevels;
        for (auto& h : out.hits) stemLevels[out.sounds[(size_t) h.sound].stem].push_back (h.level);
        for (size_t so = 0; so < out.sounds.size(); ++so)
        {
            std::vector<float> lv;
            for (auto& h : out.hits) if (h.sound == (int) so) lv.push_back (h.level);
            medLevel[so] = std::max (median (lv), 0.5f * median (stemLevels[out.sounds[so].stem]));
        }
        std::vector<bool> drop (out.hits.size(), false);
        for (size_t i = 0; i < out.hits.size(); ++i)
        {
            const auto& h = out.hits[i];
            const float rel = h.level / (medLevel[(size_t) h.sound] + 1e-20f);
            DBG_C ("fuga? %.3f s %s rel=%.2f\n", h.position / sr, out.sounds[(size_t) h.sound].category.toRawUTF8(), rel);
            if (rel >= 0.6f) continue;
            const int stemH = out.sounds[(size_t) h.sound].stem;
            for (size_t j = 0; j < out.hits.size(); ++j)
            {
                const auto& g = out.hits[j];
                if (j == i || std::abs (g.position - h.position) > tol) continue;
                const int stemG = out.sounds[(size_t) g.sound].stem;
                if (stemG == stemH) continue;
                // solo hay fugas entre stems con frecuencias cercanas
                float maxRel = 0.0f;
                auto pair = [&] (int a, int b) { return (stemG == a && stemH == b) || (stemG == b && stemH == a); };
                if (pair (stemKick, stemPerc) || pair (stemKick, stemSnare) || pair (stemSnare, stemPerc)) maxRel = 0.6f;
                else if (pair (stemSnare, stemHats) || pair (stemPerc, stemHats)) maxRel = 0.35f;
                if (rel >= maxRel) continue;
                const float relG = g.level / (medLevel[(size_t) g.sound] + 1e-20f);
                if (relG >= 0.6f && relG > rel * 1.5f) { drop[i] = true; break; }
            }
        }
        // fugas por comportamiento: si casi todos los golpes de un sonido (p.ej. la conga) tienen
        // un "golpe" en otro stem cercano en frecuencia (p.ej. hi-hats) en el mismo instante, y ese
        // golpe sube y baja de volumen junto con el original, es una fuga y no un sonido real.
        {
            struct PairRule { int from, to; };
            const PairRule rules[] = { { stemPerc, stemHats }, { stemSnare, stemHats }, { stemKick, stemPerc },
                                       { stemKick, stemSnare }, { stemPerc, stemSnare }, { stemSnare, stemPerc } };
            for (size_t so = 0; so < out.sounds.size(); ++so)
                for (auto rule : rules)
                {
                    if (out.sounds[so].stem != rule.from) continue;
                    std::vector<std::pair<size_t, size_t>> pairs; // (golpe origen, golpe acompanante)
                    int total = 0;
                    for (size_t i = 0; i < out.hits.size(); ++i)
                    {
                        if (out.hits[i].sound != (int) so || drop[i]) continue;
                        ++total;
                        for (size_t j = 0; j < out.hits.size(); ++j)
                            if (! drop[j] && std::abs (out.hits[j].position - out.hits[i].position) <= tol
                                && out.sounds[(size_t) out.hits[j].sound].stem == rule.to)
                            { pairs.push_back ({ i, j }); break; }
                    }
                    if (total < 3 || (double) pairs.size() < 0.75 * total || pairs.size() < 3) continue;
                    // correlacion de volumen (en dB) entre el golpe y su acompanante
                    double mx = 0, my = 0;
                    for (auto& [i, j] : pairs) { mx += std::log (out.hits[i].level + 1e-12); my += std::log (out.hits[j].level + 1e-12); }
                    mx /= pairs.size(); my /= pairs.size();
                    double sxy = 0, sxx = 0, syy = 0;
                    for (auto& [i, j] : pairs)
                    {
                        const double dx = std::log (out.hits[i].level + 1e-12) - mx, dy = std::log (out.hits[j].level + 1e-12) - my;
                        sxy += dx * dy; sxx += dx * dx; syy += dy * dy;
                    }
                    const double corr = sxy / std::sqrt (sxx * syy + 1e-30);
                    // si las fuerzas casi no varian, la correlacion no dice nada: se acepta la cobertura total
                    const bool flat = std::sqrt (sxx / pairs.size()) < 0.08;
                    DBG_C ("comportamiento %s -> stem %d: %d/%d acompanados, corr %.2f%s\n", out.sounds[so].label.toRawUTF8(),
                           rule.to, (int) pairs.size(), total, corr, flat ? " (plano)" : "");
                    const bool all = pairs.size() == (size_t) total;
                    if (corr >= 0.75 || (all && total >= 4 && corr >= 0.4) || (flat && all))
                        for (auto& [i, j] : pairs) drop[j] = true;
                }
        }

        std::vector<Hit> kept;
        for (size_t i = 0; i < out.hits.size(); ++i) if (! drop[i]) kept.push_back (out.hits[i]);
        out.hits = std::move (kept);
        // los sonidos que se quedaron sin golpes desaparecen
        std::vector<int> cnt (out.sounds.size(), 0), remap (out.sounds.size(), -1);
        for (auto& h : out.hits) cnt[(size_t) h.sound]++;
        std::vector<Sound> keptSounds;
        for (size_t so = 0; so < out.sounds.size(); ++so)
            if (cnt[so] > 0) { remap[so] = (int) keptSounds.size(); keptSounds.push_back (out.sounds[so]); }
        out.sounds = std::move (keptSounds);
        for (auto& h : out.hits) h.sound = remap[(size_t) h.sound];
        seen.clear(); total.clear();
        for (auto& so : out.sounds) total[so.category]++;
        for (auto& so : out.sounds)
            so.label = total[so.category] > 1 ? so.category + " " + juce::String (++seen[so.category]) : so.category;
    }

    if (settings.refitByRepetition)
        refitByRepetition (out, st, mono, sr, settings.sensitivity, shouldExit);

    // golpes que suenan a la vez en distintos stems
    out.combinedHits = 0;
    for (size_t i = 0; i < out.hits.size(); ++i)
        if ((i > 0 && out.hits[i].position - out.hits[i - 1].position <= tol)
            || (i + 1 < out.hits.size() && out.hits[i + 1].position - out.hits[i].position <= tol))
            out.combinedHits++;
    out.combinedHits /= 2;

    out.stems = std::move (st.audio);
    updateCounts (out);
    return out;
}

void updateCounts (Analysis& a)
{
    for (auto& s : a.sounds) { s.count = 0; s.exampleHit = -1; }
    std::vector<double> bestScore (a.sounds.size(), -1.0);
    for (int i = 0; i < (int) a.hits.size(); ++i)
    {
        const auto& h = a.hits[(size_t) i];
        if (h.sound < 0 || h.sound >= (int) a.sounds.size()) continue;
        a.sounds[(size_t) h.sound].count++;
        // ejemplo: golpe fuerte, solo, y con espacio hasta el siguiente
        juce::int64 gap = a.length - h.position;
        bool alone = true;
        for (int j = 0; j < (int) a.hits.size(); ++j)
        {
            if (j == i) continue;
            const auto d = a.hits[(size_t) j].position - h.position;
            if (d == 0) alone = false;
            if (d > 0) gap = std::min (gap, d);
        }
        const double score = std::min ((double) gap / a.sampleRate, 0.4) * h.gain * (alone ? 2.0 : 1.0);
        if (score > bestScore[(size_t) h.sound]) { bestScore[(size_t) h.sound] = score; a.sounds[(size_t) h.sound].exampleHit = i; }
    }
}


juce::AudioBuffer<float> resample (const juce::AudioBuffer<float>& in, double fromRate, double toRate)
{
    if (std::abs (fromRate - toRate) < 0.5 || in.getNumSamples() == 0)
        return juce::AudioBuffer<float> (in);
    const double ratio = fromRate / toRate;
    const int outLen = (int) std::ceil (in.getNumSamples() / ratio);
    juce::AudioBuffer<float> out (in.getNumChannels(), outLen);
    for (int ch = 0; ch < in.getNumChannels(); ++ch)
    {
        // copia con relleno para que el interpolador no lea fuera
        std::vector<float> padded ((size_t) in.getNumSamples() + 16, 0.0f);
        std::copy (in.getReadPointer (ch), in.getReadPointer (ch) + in.getNumSamples(), padded.begin());
        juce::LagrangeInterpolator interp;
        interp.process (ratio, padded.data(), out.getWritePointer (ch), outLen);
    }
    return out;
}

juce::AudioBuffer<float> render (const Analysis& a, const std::vector<Replacement>& reps,
                                 double outRate, bool useDynamics, bool wrapTails)
{
    const auto outLen = (int) std::lround ((double) a.length * outRate / a.sampleRate);
    juce::AudioBuffer<float> out (2, std::max (1, outLen));
    out.clear();
    if (outLen <= 0) return out;

    std::vector<juce::AudioBuffer<float>> conv (a.sounds.size());
    for (size_t s = 0; s < a.sounds.size() && s < reps.size(); ++s)
        if (reps[s].buffer != nullptr && reps[s].buffer->getNumSamples() > 0)
            conv[s] = resample (*reps[s].buffer, reps[s].sampleRate, outRate);

    for (const auto& h : a.hits)
    {
        if (h.sound < 0 || h.sound >= (int) conv.size() || conv[(size_t) h.sound].getNumSamples() == 0) continue;
        const auto& src = conv[(size_t) h.sound];
        const float g = (useDynamics ? h.gain : 1.0f) * reps[(size_t) h.sound].volume;
        const auto start = (juce::int64) std::llround ((double) h.position * outRate / a.sampleRate);
        for (int ch = 0; ch < 2; ++ch)
        {
            const float* in = src.getReadPointer (std::min (ch, src.getNumChannels() - 1));
            float* o = out.getWritePointer (ch);
            for (int i = 0; i < src.getNumSamples(); ++i)
            {
                juce::int64 p = start + i;
                if (p >= outLen) { if (! wrapTails) break; p %= outLen; }
                o[p] += in[i] * g;
            }
        }
    }
    return out;
}

juce::AudioBuffer<float> extractExample (const Analysis& a, const juce::AudioBuffer<float>& loop, int soundIndex)
{
    if (soundIndex < 0 || soundIndex >= (int) a.sounds.size()) return {};
    const int hi = a.sounds[(size_t) soundIndex].exampleHit;
    if (hi < 0) return {};
    const auto pos = a.hits[(size_t) hi].position;
    juce::int64 end = std::min<juce::int64> (loop.getNumSamples(), pos + (juce::int64) (0.7 * a.sampleRate));
    for (const auto& h : a.hits)
        if (h.position > pos + (juce::int64) (0.01 * a.sampleRate)) { end = std::min (end, h.position); break; }
    const auto start = std::max<juce::int64> (0, pos - (juce::int64) (0.003 * a.sampleRate));
    end = std::max (end, std::min<juce::int64> (loop.getNumSamples(), start + (juce::int64) (0.06 * a.sampleRate)));
    const int n = (int) (end - start);
    if (n <= 0) return {};
    juce::AudioBuffer<float> out (loop.getNumChannels(), n);
    for (int ch = 0; ch < loop.getNumChannels(); ++ch)
        out.copyFrom (ch, 0, loop, ch, (int) start, n);
    const int fade = std::min (n / 4, (int) (0.005 * a.sampleRate));
    out.applyGainRamp (n - fade, fade, 1.0f, 0.0f);
    return out;
}

} // namespace redrum
