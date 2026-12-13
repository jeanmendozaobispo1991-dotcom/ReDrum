#include "Rebuilder.h"
#include <juce_dsp/juce_dsp.h>
#include <algorithm>
#include <cmath>
#include <numeric>
#include <thread>

namespace redrum
{
namespace
{
constexpr int kFftOrder = 11;            // 2048
constexpr int kFft = 1 << kFftOrder;
constexpr int kHop = 512;
constexpr int kNumEdges = 161;           // 160 bandas logaritmicas 30 Hz - 16 kHz
constexpr int kShiftMin = -4, kShiftMax = 4;
constexpr int kNumFree = 2;
constexpr float kLoneHitMinRel = 0.3f;  // golpe sin ataque detectado: solo si no es muy debil

std::vector<float> hannSym (int n)
{
    std::vector<float> w ((size_t) n);
    for (int i = 0; i < n; ++i) w[(size_t) i] = 0.5f - 0.5f * std::cos (juce::MathConstants<float>::twoPi * (float) i / (float) (n - 1));
    return w;
}

Mono resampleLinear (const Mono& s, double ratio) // ratio > 1 => mas agudo y mas corto
{
    const auto n = (size_t) ((double) s.size() / ratio);
    Mono out (n);
    for (size_t i = 0; i < n; ++i)
    {
        const double p = (double) i * ratio;
        const auto i0 = (size_t) p;
        const double f = p - (double) i0;
        const float a = s[std::min (i0, s.size() - 1)], b = s[std::min (i0 + 1, s.size() - 1)];
        out[i] = (float) (a + (b - a) * f);
    }
    return out;
}

float medianOf (std::vector<float> v)
{
    if (v.empty()) return 0;
    auto mid = v.begin() + (long) v.size() / 2;
    std::nth_element (v.begin(), mid, v.end());
    return *mid;
}

// Ejecuta f(i) para i en [0, n) repartido en varios hilos.
void parallelFor (int n, const std::function<void (int, int)>& f)
{
    const int threads = juce::jlimit (1, 8, (int) std::thread::hardware_concurrency());
    if (n < 64 || threads == 1) { f (0, n); return; }
    std::vector<std::thread> pool;
    const int chunk = (n + threads - 1) / threads;
    for (int t = 0; t < threads; ++t)
    {
        const int a = t * chunk, b = std::min (n, a + chunk);
        if (a >= b) break;
        pool.emplace_back ([&f, a, b] { f (a, b); });
    }
    for (auto& th : pool) th.join();
}

// Espectrograma en bandas logaritmicas (magnitud). frames x bandas.
struct BandSpec
{
    double sr = 44100;
    std::vector<std::vector<int>> bins;  // bins de cada banda
    std::vector<double> centre;
    int numBands() const { return (int) bins.size(); }

    explicit BandSpec (double sampleRate) : sr (sampleRate)
    {
        for (int i = 0; i + 1 < kNumEdges; ++i)
        {
            const double lo = 30.0 * std::pow (16000.0 / 30.0, (double) i / (kNumEdges - 1));
            const double hi = 30.0 * std::pow (16000.0 / 30.0, (double) (i + 1) / (kNumEdges - 1));
            std::vector<int> b;
            for (int k = 0; k <= kFft / 2; ++k)
            {
                const double f = k * sr / kFft;
                if (f >= lo && f < hi) b.push_back (k);
            }
            if (! b.empty()) { bins.push_back (b); centre.push_back (std::sqrt (lo * hi)); }
        }
    }

    // devuelve frames*B en orden [frame][banda]
    std::vector<float> compute (const Mono& sig, int& frames) const
    {
        frames = (int) ((sig.size() + kHop - 1) / kHop);
        const int B = numBands();
        std::vector<float> out ((size_t) frames * (size_t) B, 0.0f);
        static const auto win = hannSym (kFft);
        parallelFor (frames, [&] (int a, int b)
        {
            juce::dsp::FFT fft (kFftOrder);
            std::vector<float> buf ((size_t) kFft * 2);
            for (int n = a; n < b; ++n)
            {
                std::fill (buf.begin(), buf.end(), 0.0f);
                const long start = (long) n * kHop - kFft / 2;
                for (int i = 0; i < kFft; ++i)
                {
                    const long idx = start + i;
                    if (idx >= 0 && idx < (long) sig.size()) buf[(size_t) i] = sig[(size_t) idx] * win[(size_t) i];
                }
                fft.performFrequencyOnlyForwardTransform (buf.data(), true);
                float* o = &out[(size_t) n * (size_t) B];
                for (int k = 0; k < B; ++k)
                {
                    double e = 0;
                    for (int q : bins[(size_t) k]) e += (double) buf[(size_t) q] * buf[(size_t) q];
                    o[k] = (float) std::sqrt (e);
                }
            }
        });
        return out;
    }
};

// Subidas de energia en una banda de frecuencias (para alinear ataques).
constexpr int kEFft = 512, kEHop = 64;
std::vector<float> bandRise (const Mono& sig, size_t maxLen, double sr, double lo, double hi)
{
    const size_t len = std::min (sig.size(), maxLen);
    const int frames = (int) ((len + kEHop - 1) / kEHop);
    std::vector<float> rise ((size_t) std::max (frames, 0));
    static const auto win = hannSym (kEFft);
    juce::dsp::FFT fft (9);
    std::vector<float> buf ((size_t) kEFft * 2);
    const int k0 = std::max (0, (int) std::ceil (lo * kEFft / sr)), k1 = std::min (kEFft / 2, (int) std::floor (hi * kEFft / sr));
    double prevLog = 0;
    for (int n = 0; n < frames; ++n)
    {
        std::fill (buf.begin(), buf.end(), 0.0f);
        const long start = (long) n * kEHop - kEFft / 2;
        for (int i = 0; i < kEFft; ++i)
        {
            const long idx = start + i;
            if (idx >= 0 && idx < (long) len) buf[(size_t) i] = sig[(size_t) idx] * win[(size_t) i];
        }
        fft.performFrequencyOnlyForwardTransform (buf.data(), true);
        double e = 1e-10;
        for (int k = k0; k <= k1; ++k) e += (double) buf[(size_t) k] * buf[(size_t) k];
        const double le = std::log (e);
        rise[(size_t) n] = n == 0 ? 0.0f : (float) (std::max (0.0, le - prevLog) * std::sqrt (e));
        prevLog = le;
    }
    return rise;
}

void applyEq (Mono& s, const std::vector<float>& gdb, const std::vector<double>& centre, double sr)
{
    if (s.empty()) return;
    int order = 1;
    while ((1 << order) < (int) s.size() + 1) ++order;
    const int n = 1 << order;
    juce::dsp::FFT fft (order);
    std::vector<float> buf ((size_t) n * 2, 0.0f);
    std::copy (s.begin(), s.end(), buf.begin());
    fft.performRealOnlyForwardTransform (buf.data(), true);
    std::vector<double> logC (centre.size());
    for (size_t i = 0; i < centre.size(); ++i) logC[i] = std::log (centre[i]);
    for (int k = 0; k <= n / 2; ++k)
    {
        const double lf = std::log (std::max (k * sr / n, 30.0));
        double g;
        if (lf <= logC.front()) g = gdb.front();
        else if (lf >= logC.back()) g = gdb.back();
        else
        {
            const auto it = std::upper_bound (logC.begin(), logC.end(), lf);
            const size_t j = (size_t) (it - logC.begin());
            const double t = (lf - logC[j - 1]) / (logC[j] - logC[j - 1]);
            g = gdb[j - 1] + (gdb[j] - gdb[j - 1]) * t;
        }
        const float gain = (float) std::pow (10.0, g / 20.0);
        buf[(size_t) (2 * k)] *= gain;
        buf[(size_t) (2 * k + 1)] *= gain;
    }
    fft.performRealOnlyInverseTransform (buf.data());
    for (size_t i = 0; i < s.size(); ++i) s[i] = buf[i];
}

juce::String friendlyName (const juce::String& n)
{
    static const std::pair<const char*, const char*> names[] = {
        { "Conga_HitN", "Conga abierta" }, { "Conga_HitFM", "Conga apagada" },
        { "Quinto_HitN", "Quinto abierto" }, { "Quinto_HitFM1", "Quinto apagado" },
        { "Tumba_HitN", "Tumba abierta" }, { "Tumba_HitFM", "Tumba apagada" },
        { "BongoH_Hit1", "Bong\xc3\xb3 agudo" }, { "BongoH_HitMuted1", "Bong\xc3\xb3 agudo apagado" },
        { "BongoL_Hit1", "Bong\xc3\xb3 grave" }, { "BongoL_HitMuted2", "Bong\xc3\xb3 grave apagado" },
        { "Guiro_Hit", "G\xc3\xbciro (golpe)" }, { "Guiro_Fast", "G\xc3\xbciro (raspado)" } };
    for (auto& [a, b] : names) if (n == a) return juce::String::fromUTF8 (b);
    return n;
}

juce::String drumOf (const juce::String& artName)
{
    if (artName.containsIgnoreCase ("guiro")) return "Guiro";
    for (auto* d : { "Conga_", "Quinto_", "Tumba_", "BongoH_", "BongoL_" })
        if (artName.startsWith (d) && (artName.contains ("_Hit") || artName.contains ("_Fast"))) return juce::String (d).dropLastCharacters (1);
    return artName;
}
} // namespace

// ---------------------------------------------------------------------------
void SampleSet::add (const juce::String& fileName, const juce::AudioBuffer<float>& audio, double rate, bool library)
{
    if (audio.getNumSamples() == 0) return;
    // mono
    Mono m ((size_t) audio.getNumSamples(), 0.0f);
    for (int ch = 0; ch < audio.getNumChannels(); ++ch)
        for (int i = 0; i < audio.getNumSamples(); ++i) m[(size_t) i] += audio.getSample (ch, i) / (float) audio.getNumChannels();
    if (std::abs (rate - sampleRate) > 0.5) m = resampleLinear (m, rate / sampleRate);
    // quitar silencio inicial
    float peak = 0;
    for (float v : m) peak = std::max (peak, std::abs (v));
    if (peak <= 0) return;
    size_t first = 0;
    while (first < m.size() && std::abs (m[first]) <= peak * 0.02f) ++first;
    first = first > 16 ? first - 16 : 0;
    m.erase (m.begin(), m.begin() + (long) first);

    // nombre -> articulacion, capa (_v2) y toma (_rr1)
    juce::String base = fileName.upToLastOccurrenceOf (".", false, false);
    for (auto* suffix : { "_Sum", "_Mid" }) if (base.endsWith (suffix)) base = base.dropLastCharacters (4);
    int rr = 1, v = 1;
    auto takeNumber = [&base] (const juce::String& tag, int& out)
    {
        const int p = base.lastIndexOf (tag);
        if (p < 0) return;
        const auto digits = base.substring (p + tag.length());
        if (digits.isNotEmpty() && digits.containsOnly ("0123456789")) { out = digits.getIntValue(); base = base.substring (0, p); }
    };
    takeNumber ("_rr", rr);
    takeNumber ("_v", v);
    juce::ignoreUnused (rr);

    for (auto& a : arts)
        if (a.name == base) { a.layers[v].push_back (std::move (m)); return; }
    Articulation a;
    a.name = base;
    a.fromLibrary = library;
    a.layers[v].push_back (std::move (m));
    arts.push_back (std::move (a));
}

void SampleSet::sortByName()
{
    std::sort (arts.begin(), arts.end(), [] (const Articulation& a, const Articulation& b) { return a.name < b.name; });
}

// ---------------------------------------------------------------------------
std::vector<double> detectOnsets (const Mono& sig, double sr)
{
    constexpr int pad = 2048, n = 1024, hop = 128;
    Mono z ((size_t) pad, 0.0f);
    z.insert (z.end(), sig.begin(), sig.end());
    const int frames = (int) ((z.size() - (size_t) n) / hop) + ((z.size() - (size_t) n) % hop ? 1 : 0);
    if (frames < 8) return {};
    const auto win = hannSym (n);
    juce::dsp::FFT fft (10);
    std::vector<float> buf ((size_t) n * 2);
    std::vector<float> prev2, prev1, cur;
    std::vector<float> flux ((size_t) frames, 0.0f);
    std::vector<std::vector<float>> Lg ((size_t) frames);
    for (int f = 0; f < frames; ++f)
    {
        std::fill (buf.begin(), buf.end(), 0.0f);
        for (int i = 0; i < n; ++i) buf[(size_t) i] = z[(size_t) (f * hop + i)] * win[(size_t) i];
        fft.performFrequencyOnlyForwardTransform (buf.data(), true);
        Lg[(size_t) f].resize ((size_t) n / 2 + 1);
        for (int k = 0; k <= n / 2; ++k) Lg[(size_t) f][(size_t) k] = std::log1p (100.0f * buf[(size_t) k]);
        if (f >= 2)
        {
            float s = 0;
            for (int k = 0; k <= n / 2; ++k) s += std::max (0.0f, Lg[(size_t) f][(size_t) k] - Lg[(size_t) f - 2][(size_t) k]);
            flux[(size_t) f] = s;
        }
    }
    double mean = 0, sq = 0;
    for (float v : flux) { mean += v; sq += (double) v * v; }
    mean /= frames;
    const double sd = std::sqrt (std::max (0.0, sq / frames - mean * mean));
    const float thr = medianOf (flux) + (float) sd;
    std::vector<double> out;
    for (int i = 3; i < frames - 3; ++i)
    {
        const float v = flux[(size_t) i];
        if (v <= thr) continue;
        bool isMax = true;
        for (int j = std::max (0, i - 6); j <= std::min (frames - 1, i + 6) && isMax; ++j) if (flux[(size_t) j] > v) isMax = false;
        if (! isMax) continue;
        // el ataque puede estar en cualquier parte de la ventana que lo detecto (un golpe suave o un
        // raspado se detectan apenas entran a la ventana): se busca en toda ella
        const long c = (long) i * hop + n / 2, lo = c - n, hi = c + n;
        // energia en bloques de 32 muestras (paso 16), con 8 bloques de historia antes de la ventana
        constexpr int histBlocks = 8;
        const long start = std::max (0L, lo - histBlocks * 16);
        std::vector<float> e;
        for (long p = start; p < hi; p += 16)
        {
            double s = 1e-12;
            for (long q = p; q < std::min (p + 32, (long) z.size()); ++q) s += (double) z[(size_t) q] * z[(size_t) q];
            e.push_back ((float) s);
        }
        const int first = (int) ((std::max (0L, lo) - start) / 16);
        if ((int) e.size() <= first) continue;
        const float emax = *std::max_element (e.begin() + first, e.end());
        int best = first; double bestScore = -1;
        for (int j = first; j < (int) e.size(); ++j)
        {
            double prev = 1e-12;
            if (j > 0) { double s = 0; int cnt = 0; for (int q = std::max (0, j - histBlocks); q < j; ++q) { s += e[(size_t) q]; ++cnt; } prev = s / cnt; }
            const double score = e[(size_t) j] / (prev + emax * 1e-4) * (e[(size_t) j] > 0.05f * emax ? 1.0 : 0.0);
            if (score > bestScore) { bestScore = score; best = j; }
        }
        const double t = (double) (start + best * 16 - pad) / sr;
        if (out.empty() || t - out.back() > 0.05) out.push_back (std::max (0.0, t));
    }
    return out;
}

// ---------------------------------------------------------------------------
namespace
{
// NMFD: V (N x B) ~ suma de plantillas W[k] (T x B) desplazadas en el tiempo por H[k] (N).
struct Nmfd
{
    int N = 0, B = 0, T = 0, K = 0;
    const std::vector<float>* V = nullptr;
    std::vector<float> W, H, L;
    std::vector<bool> adaptive;

    float& w (int k, int t, int b) { return W[((size_t) k * (size_t) T + (size_t) t) * (size_t) B + (size_t) b]; }

    void approximate()
    {
        L.assign ((size_t) N * (size_t) B, 1e-9f);
        float hmax = 0;
        for (float h : H) hmax = std::max (hmax, h);
        const float tiny = hmax * 1e-7f;
        parallelFor (N, [&] (int a, int bEnd)
        {
            for (int m = a; m < bEnd; ++m)
            {
                float* l = &L[(size_t) m * (size_t) B];
                for (int k = 0; k < K; ++k)
                    for (int t = 0; t < T && t <= m; ++t)
                    {
                        const float h = H[(size_t) k * (size_t) N + (size_t) (m - t)];
                        if (h <= tiny) continue;
                        const float* wp = &W[((size_t) k * (size_t) T + (size_t) t) * (size_t) B];
                        for (int b = 0; b < B; ++b) l[b] += wp[b] * h;
                    }
            }
        });
    }

    void iterate (int iterations, const std::function<bool()>& exit)
    {
        std::vector<float> R ((size_t) N * (size_t) B);
        for (int it = 0; it < iterations; ++it)
        {
            if ((it & 7) == 0 && exit && exit()) return;
            approximate();
            for (size_t i = 0; i < R.size(); ++i) R[i] = (*V)[i] / L[i];
            parallelFor (K, [&] (int a, int bEnd)
            {
                for (int k = a; k < bEnd; ++k)
                {
                    double wsum = 0;
                    for (size_t i = 0; i < (size_t) T * (size_t) B; ++i) wsum += W[(size_t) k * (size_t) T * (size_t) B + i];
                    for (int n = 0; n < N; ++n)
                    {
                        double num = 0;
                        for (int t = 0; t < T && n + t < N; ++t)
                        {
                            const float* wp = &W[((size_t) k * (size_t) T + (size_t) t) * (size_t) B];
                            const float* r = &R[(size_t) (n + t) * (size_t) B];
                            float acc = 0;
                            for (int b = 0; b < B; ++b) acc += wp[b] * r[b];
                            num += acc;
                        }
                        H[(size_t) k * (size_t) N + (size_t) n] *= (float) (num / (wsum + 1e-12));
                    }
                }
            });
            if (it > 5 && (it % 2) == 1)
            {
                approximate();
                for (size_t i = 0; i < R.size(); ++i) R[i] = (*V)[i] / L[i];
                for (int k = 0; k < K; ++k)
                {
                    if (! adaptive[(size_t) k]) continue;
                    double total = 0;
                    for (int t = 0; t < T; ++t)
                    {
                        double hs = 0;
                        for (int n = 0; n + t < N; ++n) hs += H[(size_t) k * (size_t) N + (size_t) n];
                        std::vector<double> num ((size_t) B, 0.0);
                        for (int n = 0; n + t < N; ++n)
                        {
                            const float h = H[(size_t) k * (size_t) N + (size_t) n];
                            const float* r = &R[(size_t) (n + t) * (size_t) B];
                            for (int b = 0; b < B; ++b) num[(size_t) b] += (double) r[b] * h;
                        }
                        for (int b = 0; b < B; ++b)
                        {
                            float& x = w (k, t, b);
                            x = (float) (x * num[(size_t) b] / (hs + 1e-12)) + 1e-12f;
                            total += x;
                        }
                    }
                    for (int t = 0; t < T; ++t) for (int b = 0; b < B; ++b) w (k, t, b) = (float) (w (k, t, b) / total);
                }
            }
        }
        approximate();
    }
};
} // namespace

RebuildResult rebuild (const Mono& x, double sr, const SampleSet& samples, const RebuildSettings& settings,
                       const std::function<bool()>& exit, const std::function<void (const juce::String&)>& progress)
{
    RebuildResult res;
    res.sampleRate = sr;
    res.length = (juce::int64) x.size();
    if (x.size() < (size_t) kFft || samples.arts.empty()) return res;
    auto say = [&] (const juce::String& s) { if (progress) progress (s); };
    juce::String& log = res.log;

    say ("Buscando los golpes...");
    res.onsets = detectOnsets (x, sr);

    BandSpec spec (sr);
    const int B = spec.numBands();
    int N = 0;
    std::vector<float> V = spec.compute (x, N);
    for (auto& v : V) v += 1e-7f;
    const int T = (int) std::lround (0.25 * sr / kHop);
    const double hopSec = kHop / sr;
    if (exit && exit()) return res;

    // ---- plantillas: cada articulacion en varias afinaciones ----
    say ("Preparando los samples...");
    const int A = (int) samples.arts.size();
    const int S = kShiftMax - kShiftMin + 1;
    std::vector<std::vector<float>> templates;     // T x B cada una
    std::vector<std::pair<int, int>> tinfo;        // (articulacion, semitonos)
    std::vector<Mono> detectRaw ((size_t) A);
    for (int a = 0; a < A; ++a)
    {
        const auto& layers = samples.arts[(size_t) a].layers;
        detectRaw[(size_t) a] = layers.rbegin()->second.front();   // capa mas fuerte, primera toma
        for (int st = kShiftMin; st <= kShiftMax; ++st)
        {
            const Mono s = resampleLinear (detectRaw[(size_t) a], std::pow (2.0, st / 12.0));
            int fr = 0;
            auto P = spec.compute (s, fr);
            std::vector<float> tpl ((size_t) T * (size_t) B, 0.0f);
            double sum = 0;
            for (int t = 0; t < std::min (T, fr); ++t)
                for (int b = 0; b < B; ++b) { tpl[(size_t) t * (size_t) B + (size_t) b] = P[(size_t) t * (size_t) B + (size_t) b]; sum += P[(size_t) t * (size_t) B + (size_t) b]; }
            for (auto& v : tpl) v = (float) (v / (sum + 1e-12));
            templates.push_back (std::move (tpl));
            tinfo.push_back ({ a, st });
        }
    }
    auto freeTemplate = [&] (int c)
    {
        std::vector<float> tpl ((size_t) T * (size_t) B);
        double sum = 0;
        for (int t = 0; t < T; ++t)
            for (int b = 0; b < B; ++b)
            {
                const double v = c == 0 ? std::exp (-(double) b / (B * 0.3)) : 1.0;
                tpl[(size_t) t * (size_t) B + (size_t) b] = (float) v; sum += v;
            }
        for (auto& v : tpl) v = (float) (v / sum);
        return tpl;
    };

    double meanV = 0;
    for (float v : V) meanV += v;
    meanV /= (double) V.size();

    auto makeNmfd = [&] (const std::vector<int>& sel)
    {
        Nmfd m;
        m.N = N; m.B = B; m.T = T; m.V = &V;
        m.K = (int) sel.size() + kNumFree;
        for (int k : sel) m.W.insert (m.W.end(), templates[(size_t) k].begin(), templates[(size_t) k].end());
        for (int c = 0; c < kNumFree; ++c) { auto f = freeTemplate (c); m.W.insert (m.W.end(), f.begin(), f.end()); }
        m.adaptive.assign ((size_t) m.K, false);
        for (int c = 0; c < kNumFree; ++c) m.adaptive[(size_t) sel.size() + (size_t) c] = true;
        m.H.assign ((size_t) m.K * (size_t) N, (float) (meanV * B / m.K));
        return m;
    };

    // ---- pasada 1: todas las afinaciones ----
    say ("Buscando cada sample en el loop (paso 1 de 2)...");
    std::vector<int> all ((size_t) templates.size());
    std::iota (all.begin(), all.end(), 0);
    auto p1 = makeNmfd (all);
    p1.iterate (60, exit);
    if (exit && exit()) return res;

    // afinaciones elegidas por articulacion
    struct Choice { int art, shift, tpl; };
    std::vector<Choice> insts;
    for (int a = 0; a < A; ++a)
    {
        std::vector<double> tot ((size_t) S);
        for (int s = 0; s < S; ++s)
        {
            double sum = 0;
            const int k = a * S + s;
            for (int n = 0; n < N; ++n) sum += p1.H[(size_t) k * (size_t) N + (size_t) n];
            tot[(size_t) s] = sum;
        }
        const double mx = *std::max_element (tot.begin(), tot.end());
        const int best = (int) (std::max_element (tot.begin(), tot.end()) - tot.begin());
        std::vector<int> chosen;
        for (int i = 0; i < S; ++i)
            if (tot[(size_t) i] >= 0.4 * mx && tot[(size_t) i] >= tot[(size_t) std::max (0, i - 1)] && tot[(size_t) i] >= tot[(size_t) std::min (S - 1, i + 1)])
                chosen.push_back (i);
        std::sort (chosen.begin(), chosen.end(), [&] (int p, int q) { return tot[(size_t) p] > tot[(size_t) q]; });
        std::vector<int> keep;
        for (int i : chosen)
        {
            bool ok = true;
            for (int k : keep) if (std::abs (i - k) < 3) ok = false;
            if (ok) keep.push_back (i);
        }
        // ruido sin nota (guiro, shaker): una sola afinacion
        {
            const auto& P = templates[(size_t) (a * S + best)];
            double num = 0, den = 0, low = 0;
            for (int t = 0; t < T; ++t)
                for (int b = 0; b < B; ++b)
                {
                    const double v = P[(size_t) t * (size_t) B + (size_t) b];
                    num += v * spec.centre[(size_t) b]; den += v;
                    if (spec.centre[(size_t) b] < 150) low += v;
                }
            if (num / den > 3000 && low < 0.3 * den) keep = { best };
        }
        std::sort (keep.begin(), keep.end());
        juce::String line = samples.arts[(size_t) a].name + ": uso";
        for (int i = 0; i < S; ++i) line << " " << juce::roundToInt (100.0 * tot[(size_t) i] / mx);
        line << " | afinaciones";
        for (int i : keep) { insts.push_back ({ a, kShiftMin + i, a * S + i }); line << " " << (kShiftMin + i); }
        log << line << "\n";
    }

    // ---- pasada 2: solo las afinaciones elegidas ----
    say ("Reconociendo cada golpe (paso 2 de 2)...");
    std::vector<int> sel;
    for (auto& c : insts) sel.push_back (c.tpl);
    auto p2 = makeNmfd (sel);
    p2.iterate (120, exit);
    if (exit && exit()) return res;
    const int I = (int) insts.size();

    // instrumentos: nombre, familia, banda
    std::map<int, int> perArt;
    for (auto& c : insts) perArt[c.art]++;
    for (int j = 0; j < I; ++j)
    {
        RebuildInstrument in;
        in.art = insts[(size_t) j].art;
        in.semitones = insts[(size_t) j].shift;
        const auto& an = samples.arts[(size_t) in.art].name;
        in.name = friendlyName (an) + (perArt[in.art] > 1 ? juce::String::formatted (" %+d", in.semitones) : juce::String());
        in.drum = drumOf (an);
        std::vector<double> prof ((size_t) B, 0.0);
        for (int t = 0; t < T; ++t) for (int b = 0; b < B; ++b) prof[(size_t) b] += p2.w (j, t, b);
        double tot = 0, low = 0, cen = 0, mx = 0;
        for (int b = 0; b < B; ++b)
        {
            tot += prof[(size_t) b]; cen += prof[(size_t) b] * spec.centre[(size_t) b];
            if (spec.centre[(size_t) b] < 150) low += prof[(size_t) b];
            mx = std::max (mx, prof[(size_t) b]);
        }
        in.family = low > 0.5 * tot ? "kick" : (cen / tot > 3000 ? "ruido" : "tonal");
        double lo = 1e9, hi = 0;
        for (int b = 0; b < B; ++b) if (prof[(size_t) b] >= 0.15 * mx) { lo = std::min (lo, spec.centre[(size_t) b]); hi = std::max (hi, spec.centre[(size_t) b]); }
        in.bandLo = (float) std::max (30.0, lo * 0.8);
        in.bandHi = (float) std::min (16000.0, hi * 1.25);
        res.insts.push_back (std::move (in));
    }

    // ---- golpes: picos de activacion ----
    struct Cand { double t; int j; float rel, share; };
    std::vector<Cand> cands;
    const float sens = juce::jmap (juce::jlimit (0.0f, 1.0f, settings.sensitivity), 0.3f, 0.06f);
    for (int j = 0; j < I; ++j)
    {
        const float* a = &p2.H[(size_t) j * (size_t) N];
        const float mx = *std::max_element (a, a + N);
        if (mx <= 0) continue;
        std::vector<double> prof ((size_t) B, 0.0);
        for (int t = 0; t < 3; ++t) for (int b = 0; b < B; ++b) prof[(size_t) b] += p2.w (j, t, b);
        const double pmax = *std::max_element (prof.begin(), prof.end());
        for (int i = 0; i < N; ++i)
        {
            const float v = a[i];
            if (v < sens * mx) continue;
            bool isMax = true;
            for (int q = std::max (0, i - 4); q <= std::min (N - 1, i + 4) && isMax; ++q) if (a[q] > v) isMax = false;
            if (! isMax) continue;
            if (i >= 3)
            {
                float before = 0;
                for (int q = std::max (0, i - 6); q < i - 2; ++q) before = std::max (before, a[q]);
                if (v < 2.0f * before) continue;
            }
            double mine = 0, tot = 0;
            for (int t = 0; t < 3 && i + t < N; ++t)
                for (int b = 0; b < B; ++b)
                {
                    if (prof[(size_t) b] <= 0.25 * pmax) continue;
                    mine += (double) p2.w (j, t, b) * v;
                    tot += p2.L[(size_t) (i + t) * (size_t) B + (size_t) b];
                }
            if (tot <= 0 || mine / tot < 0.15) continue;
            cands.push_back ({ i * hopSec, j, v / mx, (float) (mine / tot) });
        }
    }
    std::sort (cands.begin(), cands.end(), [] (const Cand& p, const Cand& q) { return p.t < q.t || (p.t == q.t && p.j < q.j); });
    // choques dentro de la misma familia
    std::vector<bool> drop (cands.size(), false);
    for (size_t p = 0; p < cands.size(); ++p)
        for (size_t q = p + 1; q < cands.size() && cands[q].t - cands[p].t <= 0.03; ++q)
        {
            if (drop[p] || drop[q] || res.insts[(size_t) cands[p].j].family != res.insts[(size_t) cands[q].j].family) continue;
            if (std::min (cands[p].share, cands[q].share) >= 0.35f) continue;
            // a igualdad, gana el sample que necesita menos afinacion (suena mas natural)
            auto score = [&] (const Cand& c) { return c.share * (1.0f - 0.06f * (float) std::abs (res.insts[(size_t) c.j].semitones)); };
            drop[score (cands[p]) >= score (cands[q]) ? q : p] = true;
        }
    for (size_t p = 0; p < cands.size(); ++p)
    {
        if (drop[p]) continue;
        RebuildHit h;
        h.time = cands[p].t;
        // se pega al ataque real mas cercano; donde no se oyo ningun ataque no hay golpe
        // (asi las colas de otros tambores no se convierten en golpes falsos)
        double bestD = 1e9;
        for (double o : res.onsets) if (std::abs (o - h.time) < bestD) { bestD = std::abs (o - h.time); if (bestD <= 0.035) h.time = o; }
        if (bestD > 0.035 && cands[p].rel < kLoneHitMinRel) continue;
        h.inst = cands[p].j;
        h.rel = cands[p].rel;
        res.hits.push_back (h);
    }
    // ningun ataque del original se queda sin sample
    for (double o : res.onsets)
    {
        bool covered = false;
        for (auto& h : res.hits) if (std::abs (h.time - o) < 0.002) { covered = true; break; }
        if (covered) continue;
        const int i = (int) std::lround (o / hopSec);
        float bestV = -1; int bestJ = -1;
        for (int j = 0; j < I; ++j)
        {
            // samples de ataque lento (raspados largos) no sirven de relleno
            const auto& s = detectRaw[(size_t) insts[(size_t) j].art];
            const size_t lim = std::min (s.size(), (size_t) (0.3 * sr));
            double acc = 0; size_t argmax = 0; double best = -1;
            for (size_t q = 0; q < lim; ++q)
            {
                acc += std::abs (s[q]);
                if (q >= 64) acc -= std::abs (s[q - 64]);
                if (acc > best) { best = acc; argmax = q >= 32 ? q - 32 : 0; }
            }
            if ((double) argmax > 0.04 * sr) continue;
            const float* a = &p2.H[(size_t) j * (size_t) N];
            const float mx = *std::max_element (a, a + N);
            float v = 0;
            for (int q = std::max (0, i - 2); q <= std::min (N - 1, i + 2); ++q) v = std::max (v, a[q]);
            if (mx > 0 && v / mx > bestV) { bestV = v / mx; bestJ = j; }
        }
        if (bestJ >= 0) res.hits.push_back ({ o, bestJ, juce::jlimit (0.15f, 1.0f, bestV) });
    }
    std::sort (res.hits.begin(), res.hits.end(), [] (const RebuildHit& a, const RebuildHit& b) { return a.time < b.time || (a.time == b.time && a.inst < b.inst); });

    // ---- adaptacion: EQ automatico por instrumento ----
    say ("Adaptando los samples al sonido del original...");
    for (int j = 0; j < I; ++j)
    {
        std::vector<double> target ((size_t) B, 0.0), own ((size_t) B, 0.0);
        double hsum = 0;
        for (int n = 0; n < N; ++n) hsum += p2.H[(size_t) j * (size_t) N + (size_t) n];
        for (int t = 0; t < T; ++t) for (int b = 0; b < B; ++b) own[(size_t) b] += p2.w (j, t, b);
        for (auto& v : own) v *= hsum;
        for (int m = 0; m < N; ++m)
            for (int b = 0; b < B; ++b)
            {
                double c = 0;
                for (int t = 0; t < T && t <= m; ++t) c += (double) p2.w (j, t, b) * p2.H[(size_t) j * (size_t) N + (size_t) (m - t)];
                target[(size_t) b] += V[(size_t) m * (size_t) B + (size_t) b] * c / p2.L[(size_t) m * (size_t) B + (size_t) b];
            }
        std::vector<float> g ((size_t) B), gs ((size_t) B, 0.0f);
        for (int b = 0; b < B; ++b) g[(size_t) b] = (float) (20.0 * std::log10 ((target[(size_t) b] + 1e-9) / (own[(size_t) b] + 1e-9)));
        for (int b = 0; b < B; ++b)
        {
            double s = 0;
            for (int q = b - 4; q <= b + 4; ++q) if (q >= 0 && q < B) s += g[(size_t) q];
            gs[(size_t) b] = (float) (s / 9.0);
        }
        const double omax = *std::max_element (own.begin(), own.end());
        std::vector<float> ref;
        for (int b = 0; b < B; ++b) if (own[(size_t) b] > omax * 0.01) ref.push_back (gs[(size_t) b]);
        const float med = medianOf (ref);
        auto& in = res.insts[(size_t) j];
        in.eqDb.resize ((size_t) B);
        for (int b = 0; b < B; ++b) in.eqDb[(size_t) b] = juce::jlimit (-12.0f, 12.0f, gs[(size_t) b] - med);
        const double ratio = std::pow (2.0, in.semitones / 12.0);
        for (auto& [v, takes] : samples.arts[(size_t) in.art].layers)
            for (auto& s0 : takes)
            {
                Mono s1 = resampleLinear (s0, ratio);
                if (settings.adaptEq) applyEq (s1, in.eqDb, spec.centre, sr);
                in.adapted[v].push_back (std::move (s1));
            }
    }

    // instrumentos sin golpes no se muestran
    {
        std::vector<int> count ((size_t) I, 0), remap ((size_t) I, -1);
        for (auto& h : res.hits) count[(size_t) h.inst]++;
        std::vector<RebuildInstrument> kept;
        for (int j = 0; j < I; ++j)
            if (count[(size_t) j] > 0) { remap[(size_t) j] = (int) kept.size(); kept.push_back (std::move (res.insts[(size_t) j])); }
        res.insts = std::move (kept);
        for (auto& h : res.hits) h.inst = remap[(size_t) h.inst];
    }
    log << "golpes del original: " << (int) res.onsets.size() << ", golpes rehechos: " << (int) res.hits.size() << "\n";
    for (int j = 0; j < (int) res.insts.size(); ++j)
    {
        juce::String line = "  " + res.insts[(size_t) j].name + " [" + res.insts[(size_t) j].family + "]:";
        for (auto& h : res.hits) if (h.inst == j) line << " " << juce::String (h.time, 2);
        log << line << "\n";
    }
    return res;
}

// ---------------------------------------------------------------------------
Mono renderRebuild (const RebuildResult& r, const Mono& x, const RebuildSettings& settings)
{
    const double sr = r.sampleRate;
    const size_t len = x.size();
    std::map<juce::String, Mono> tracks;
    std::map<std::pair<int, int>, int> rrCount;
    std::map<std::pair<float, float>, std::vector<float>> loopEnv;

    auto bestOffset = [&] (const RebuildInstrument& in, const Mono& s, double t)
    {
        const auto key = std::make_pair (in.bandLo, in.bandHi);
        if (loopEnv.find (key) == loopEnv.end()) loopEnv[key] = bandRise (x, x.size(), sr, in.bandLo, in.bandHi);
        const auto& le = loopEnv[key];
        const auto se = bandRise (s, (size_t) (0.12 * sr), sr, in.bandLo, in.bandHi);
        const int c0 = (int) std::lround (t * sr / kEHop);
        const int w = (int) (0.03 * sr / kEHop);
        double best = -1; int bo = 0;
        for (int d = -w; d <= w; ++d)
        {
            const int a = c0 + d;
            if (a < 0 || a + (int) se.size() > (int) le.size()) continue;
            double v = 0;
            for (size_t q = 0; q < se.size(); ++q) v += (double) le[(size_t) a + q] * se[q];
            if (v > best) { best = v; bo = d; }
        }
        return bo * kEHop;
    };

    for (const auto& h : r.hits)
    {
        if (h.inst < 0 || h.inst >= (int) r.insts.size()) continue;
        const auto& in = r.insts[(size_t) h.inst];
        if (in.adapted.empty()) continue;
        std::vector<int> layers;
        for (auto& [v, takes] : in.adapted) layers.push_back (v);
        const float rel = settings.dynamics ? h.rel : 1.0f;
        int v = layers.back();
        if (layers.size() > 1 && settings.dynamics) v = layers[(size_t) std::min ((int) layers.size() - 1, (int) (rel * (float) layers.size()))];
        const auto& takes = in.adapted.at (v);
        const int k = rrCount[{ h.inst, v }]++;
        const Mono& s = takes[(size_t) k % takes.size()];
        const Mono& top = in.adapted.rbegin()->second.front();
        auto peak = [] (const Mono& m) { float p = 0; for (float q : m) p = std::max (p, std::abs (q)); return p; };
        float level = rel;
        if (layers.size() > 1) level = std::min (rel * peak (top) / (peak (s) + 1e-9f), rel * 3.0f);
        level *= in.volume;

        long a = (long) std::lround (h.time * sr) + bestOffset (in, s, h.time);
        size_t s0 = 0;
        if (a < 0) { s0 = (size_t) -a; a = 0; }
        auto& tr = tracks[in.drum];
        if (tr.empty()) tr.assign (len + (size_t) sr, 0.0f);
        if (settings.choke)
        {
            const size_t f = (size_t) (0.008 * sr);
            for (size_t q = 0; q < f && (size_t) a + q < tr.size(); ++q) tr[(size_t) a + q] *= 1.0f - (float) q / (float) f;
            std::fill (tr.begin() + (long) std::min (tr.size(), (size_t) a + f), tr.end(), 0.0f);
        }
        for (size_t q = s0; q < s.size() && (size_t) a + q - s0 < tr.size(); ++q) tr[(size_t) a + q - s0] += s[q] * level;
    }
    Mono out (len, 0.0f);
    for (auto& [d, tr] : tracks) for (size_t i = 0; i < len; ++i) out[i] += tr[i];
    double eo = 0, er = 0;
    for (size_t i = 0; i < len; ++i) { eo += (double) x[i] * x[i]; er += (double) out[i] * out[i]; }
    float g = er > 0 ? (float) std::sqrt (eo / er) : 1.0f;
    // mismo volumen que el original, pero sin pasarse de 0 dB
    float pk = 0, pko = 0;
    for (float v : out) pk = std::max (pk, std::abs (v));
    for (float v : x) pko = std::max (pko, std::abs (v));
    const float limit = std::min (0.98f, std::max (pko, 0.5f));
    if (pk * g > limit) g = limit / pk;
    for (auto& v : out) v *= g;
    return out;
}

// ---------------------------------------------------------------------------
std::vector<MissingSound> findMissing (const RebuildResult& r, const Mono& x, const Mono& rendered)
{
    std::vector<MissingSound> out;
    if (r.onsets.empty()) return out;
    const double sr = r.sampleRate;
    BandSpec spec (sr);
    const int B = spec.numBands();
    int No = 0, Nr = 0;
    auto Bo = spec.compute (x, No), Br = spec.compute (rendered, Nr);
    for (auto& v : Bo) v *= v;
    for (auto& v : Br) v *= v;
    const double hopSec = kHop / sr;
    struct Region { const char* name; double lo, hi; };
    const Region regions[] = { { "graves", 40, 250 }, { "medios", 250, 2000 }, { "agudos", 2000, 16000 } };
    for (size_t k = 0; k < r.onsets.size(); ++k)
    {
        const double t = r.onsets[k];
        const double nxt = k + 1 < r.onsets.size() ? r.onsets[k + 1] : t + 0.2;
        const int i = (int) std::lround (t / hopSec);
        const int j = std::max (i + 1, std::min ((int) std::lround (nxt / hopSec), i + 7));
        const int pre = std::max (0, i - 2);
        if (j > std::min (No, Nr)) continue;
        std::vector<double> eo ((size_t) B, 0.0), er ((size_t) B, 0.0);
        for (int b = 0; b < B; ++b)
        {
            double so = 0, srr = 0;
            for (int n = i; n < j; ++n) { so += Bo[(size_t) n * (size_t) B + (size_t) b]; srr += Br[(size_t) n * (size_t) B + (size_t) b]; }
            eo[(size_t) b] = std::max (0.0, so - Bo[(size_t) pre * (size_t) B + (size_t) b] * (j - i));
            er[(size_t) b] = std::max (0.0, srr - Br[(size_t) pre * (size_t) B + (size_t) b] * (j - i));
        }
        const double tot = std::accumulate (eo.begin(), eo.end(), 0.0) + 1e-12;
        MissingSound worst; worst.deficitDb = 0;
        for (auto& rg : regions)
        {
            double so = 0, srr = 0, bestE = 0, bestF = 0;
            for (int b = 0; b < B; ++b)
                if (spec.centre[(size_t) b] >= rg.lo && spec.centre[(size_t) b] < rg.hi)
                {
                    so += eo[(size_t) b]; srr += er[(size_t) b];
                    if (eo[(size_t) b] > bestE) { bestE = eo[(size_t) b]; bestF = spec.centre[(size_t) b]; }
                }
            const double share = so / tot;
            const double deficit = 10.0 * std::log10 ((so + 1e-9) / (srr + 1e-9));
            if (share >= 0.25 && deficit >= 8.0 && deficit > worst.deficitDb)
            {
                worst.time = t; worst.region = rg.name; worst.deficitDb = (float) std::min (deficit, 60.0); worst.pitchHz = (float) bestF;
            }
        }
        if (worst.deficitDb > 0) out.push_back (worst);
    }
    return out;
}

} // namespace redrum
