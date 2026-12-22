// SAWTCH - timbre : retire la couleur des HRTF sans toucher aux indices de direction.
// Pour chaque direction, UN seul filtre a phase minimale, le meme pour les deux oreilles, rend plate la puissance moyenne G+D,
// au niveau des graves de face : l'equilibre avec le LFE et le niveau general ne changent pas
// (Merimaa, "Modification of HRTF Filters to Reduce Timbral Effects", AES 2009). Le retard et l'ecart de niveau
// entre les oreilles (ITD, ILD) restent donc ceux de la mesure.
#pragma once

#include <complex>

#include "PannerCore.h"

namespace sawtch
{
class HrtfTone
{
public:
    // Changement de frequence sans perte d'aigus (sinus cardinal fenetre) ; HrtfSet::resampledTo, lineaire, les baisse
    static HrtfSet atRate (const HrtfSet& in, double newFs)
    {
        if (in.empty() || std::abs (newFs - (double) in.fs) < 1.0) return in;
        const double ratio = (double) in.fs / newFs, cut = std::min (1.0, 1.0 / ratio), pi = 3.14159265358979323846;
        constexpr int kHalf = 24;
        HrtfSet out;
        out.nPoints = in.nPoints; out.fs = (float) newFs;
        out.azimuth = in.azimuth; out.elevation = in.elevation; out.vec = in.vec;
        out.nTaps = (int) std::ceil ((double) (in.nTaps - 1) / ratio) + 1;
        out.ir.assign ((size_t) in.nPoints * 2 * (size_t) out.nTaps, 0.0f);
        std::vector<float> w ((size_t) out.nTaps * 2 * kHalf);   // memes poids pour toutes les directions
        for (int i = 0; i < out.nTaps; ++i)
        {
            const double pos = i * ratio; const int first = (int) std::floor (pos) - kHalf + 1;
            for (int k = 0; k < 2 * kHalf; ++k)
            {
                const double x = pos - (first + k), u = x / kHalf;
                const double sinc = std::abs (x) < 1.0e-9 ? 1.0 : std::sin (pi * cut * x) / (pi * cut * x);
                w[(size_t) (i * 2 * kHalf + k)] = std::abs (u) >= 1.0 ? 0.0f : (float) (ratio * cut * sinc * (0.42 + 0.5 * std::cos (pi * u) + 0.08 * std::cos (2.0 * pi * u)));
            }
        }
        for (int p = 0; p < in.nPoints; ++p)
            for (int c = 0; c < 2; ++c)
            {
                const float* src = in.hrir (p, c);
                float* dst = &out.ir[((size_t) p * 2 + (size_t) c) * (size_t) out.nTaps];
                for (int i = 0; i < out.nTaps; ++i)
                {
                    const int first = (int) std::floor (i * ratio) - kHalf + 1;
                    const int a = std::max (0, -first), b = std::min (2 * kHalf, in.nTaps - first);
                    float s = 0.0f;
                    for (int k = a; k < b; ++k) s += w[(size_t) (i * 2 * kHalf + k)] * src[first + k];
                    dst[i] = s;
                }
            }
        return out;
    }

    // amount : 0 = mesure d'origine, 1 = timbre entierement neutre (lisse au tiers d'octave)
    static HrtfSet neutral (const HrtfSet& in, float amount)
    {
        if (in.empty() || amount <= 0.0f || in.nTaps > N / 2) return in;
        constexpr int kExtra = 128;
        HrtfSet out = in;
        out.nTaps = in.nTaps + kExtra;
        out.ir.assign ((size_t) in.nPoints * 2 * (size_t) out.nTaps, 0.0f);
        const double ref = lowPower (in);
        std::vector<Cd> z (N); std::vector<double> e (N / 2 + 1), acc (N / 2 + 2), h ((size_t) kExtra + 1), want (N / 2 + 1);
        for (int p = 0; p < in.nPoints; ++p)
        {
            for (int t = 0; t < N; ++t) z[(size_t) t] = t < in.nTaps ? Cd (in.hrir (p, 0)[t], in.hrir (p, 1)[t]) : Cd();
            fft (z, false);
            acc[0] = 0;
            for (int k = 0; k <= N / 2; ++k)   // |G|^2 + |D|^2, les deux oreilles dans une seule FFT
            {
                e[(size_t) k] = 0.5 * (std::norm (z[(size_t) k]) + std::norm (z[(size_t) ((N - k) % N)]));
                acc[(size_t) k + 1] = acc[(size_t) k] + e[(size_t) k];
            }
            auto third = [&] (int k)   // puissance moyenne, tiers d'octave autour de k
            {
                const int a = (int) std::floor (k / 1.1225), b = std::min (N / 2, (int) std::ceil (k * 1.1225));
                return (acc[(size_t) b + 1] - acc[(size_t) a]) / (b - a + 1);
            };
            for (int k = 0; k <= N / 2; ++k)
                want[(size_t) k] = std::max (-kMax, std::min (kMax, 0.5 * std::log (ref / (third (k) + 1e-12)))) * amount;
            for (int pass = 0;; ++pass)
            {
                for (int k = 0; k <= N / 2; ++k) { z[(size_t) k] = want[(size_t) k]; if (k > 0 && k < N / 2) z[(size_t) (N - k)] = want[(size_t) k]; }
                fft (z, true);   // cepstre -> phase minimale
                for (int t = 0; t < N; ++t) z[(size_t) t] = z[(size_t) t].real() / N * (t == 0 || t == N / 2 ? 1.0 : t < N / 2 ? 2.0 : 0.0);
                fft (z, false);
                for (auto& v : z) v = std::exp (v);
                fft (z, true);
                for (int t = 0; t <= kExtra; ++t)
                    h[(size_t) t] = z[(size_t) t].real() / N * (t < kExtra / 2 ? 1.0 : 0.5 + 0.5 * std::cos (3.14159265358979 * (t - kExtra / 2) / (kExtra / 2)));
                if (amount < 1.0f || pass == kPasses) break;
                // creux etroit de la mesure (haut-parleurs au plafond, vers 12,5 kHz) : un seul passage le laisse a moitie. On mesure
                // ce qui reste et on complete ; les directions deja plates ne sont pas touchees.
                for (int t = 0; t < N; ++t) z[(size_t) t] = t <= kExtra ? h[(size_t) t] : 0.0;
                fft (z, false);
                acc[0] = 0;
                for (int k = 0; k <= N / 2; ++k) acc[(size_t) k + 1] = acc[(size_t) k] + e[(size_t) k] * std::norm (z[(size_t) k]);
                double worst = 0;
                const int k0 = (int) (100.0 * N / in.fs) + 1, k1 = std::min (N / 2, (int) (16000.0 * N / in.fs));
                for (int k = k0; k <= k1; ++k) worst = std::max (worst, std::abs (0.5 * std::log (ref / (third (k) + 1e-12))));
                if (worst < kGood) break;
                for (int k = k0; k <= k1; ++k)
                    want[(size_t) k] = std::max (-kMax2, std::min (kMax2, want[(size_t) k] + 0.5 * std::log (ref / (third (k) + 1e-12))));
            }
            for (int ch = 0; ch < 2; ++ch)
            {
                const float* x = in.hrir (p, ch);
                float* y = &out.ir[((size_t) p * 2 + (size_t) ch) * (size_t) out.nTaps];
                for (int i = 0; i < out.nTaps; ++i)
                {
                    double v = 0;
                    for (int t = std::max (0, i - in.nTaps + 1); t <= std::min (kExtra, i); ++t) v += h[(size_t) t] * x[i - t];
                    y[i] = (float) v;
                }
            }
        }
        return out;
    }

private:
    using Cd = std::complex<double>;
    static double lowPower (const HrtfSet& in)   // face, moyenne des deux oreilles, ~50 a 200 Hz
    {
        const int p = in.nearest (1, 0, 0);
        std::vector<Cd> z (N);
        for (int t = 0; t < in.nTaps; ++t) z[(size_t) t] = Cd (in.hrir (p, 0)[t], in.hrir (p, 1)[t]);
        fft (z, false);
        double s = 0; for (int k = 1; k <= 4; ++k) s += 0.25 * 0.5 * (std::norm (z[(size_t) k]) + std::norm (z[(size_t) (N - k)]));
        return std::max (s, 1e-6);
    }
    static constexpr int N = 1024;
    static constexpr double kMax = 1.3816;   // +/- 12 dB
    static constexpr double kMax2 = 2.0;     // +/- 17 dB, creux etroits seulement
    static constexpr double kGood = 0.2072;  // 1.8 dB
    static constexpr int kPasses = 3;
    static void fft (std::vector<Cd>& a, bool inv)
    {
        static const std::vector<Cd> tw = [] { std::vector<Cd> t; for (int i = 0; i < N / 2; ++i) t.push_back (std::polar (1.0, -6.283185307179586 * i / N)); return t; }();
        for (int i = 1, j = 0; i < N; ++i) { int b = N >> 1; for (; j & b; b >>= 1) j ^= b; j ^= b; if (i < j) std::swap (a[(size_t) i], a[(size_t) j]); }
        for (int len = 2; len <= N; len <<= 1)
            for (int i = 0; i < N; i += len)
                for (int k = 0; k < len / 2; ++k)
                {
                    const Cd w = inv ? std::conj (tw[(size_t) (k * (N / len))]) : tw[(size_t) (k * (N / len))];
                    const Cd u = a[(size_t) (i + k)], v = a[(size_t) (i + k + len / 2)] * w;
                    a[(size_t) (i + k)] = u + v; a[(size_t) (i + k + len / 2)] = u - v;
                }
    }
};
}  // namespace sawtch
