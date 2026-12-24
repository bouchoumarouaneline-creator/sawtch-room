// SAWTCH ROOM - coeur "Room" (C++17 pur, sans JUCE)
//
//  1) FFT radix-2 + convolueur par partitions (1 entree mono -> 2 sorties G/D), latence = 256 echantillons
//  2) Constructeur de reponse impulsionnelle binaurale de piece (sans le son direct) :
//       - premieres reflexions : sources-images (Allen & Berkley) jusqu'a l'ordre 3, chacune avec sa HRIR
//       - queue diffuse : bruit decorrele G/D, decroissance exponentielle (RT60 d'Eyring), 2 bandes
//     Les temps sont relatifs a l'arrivee du son direct (t = 0 = son direct).
#pragma once

#include <cmath>
#include <cstring>
#include <random>
#include <vector>

#include "PannerCore.h"

namespace sawtch
{

struct Cpx
{
    float re = 0.0f, im = 0.0f;
};

// ---------------------------------------------------------------------------------------------
class FFT
{
public:
    explicit FFT (int size) : n (size)
    {
        int lg = 0;
        while ((1 << lg) < n) ++lg;
        rev.resize ((size_t) n);
        for (int i = 0; i < n; ++i)
            rev[(size_t) i] = (lg == 0) ? 0 : ((rev[(size_t) (i >> 1)] >> 1) | ((i & 1) << (lg - 1)));
        tw.resize ((size_t) n / 2);
        for (int k = 0; k < n / 2; ++k)
        {
            const double a = -2.0 * 3.14159265358979323846 * k / n;
            tw[(size_t) k] = { (float) std::cos (a), (float) std::sin (a) };
        }
    }

    int size() const { return n; }

    void transform (Cpx* x, bool inverse) const
    {
        for (int i = 0; i < n; ++i)
        {
            const int j = rev[(size_t) i];
            if (i < j) std::swap (x[i], x[j]);
        }
        for (int len = 2; len <= n; len <<= 1)
        {
            const int half = len >> 1, step = n / len;
            for (int i = 0; i < n; i += len)
                for (int j = 0; j < half; ++j)
                {
                    Cpx w = tw[(size_t) (j * step)];
                    if (inverse) w.im = -w.im;
                    const Cpx u = x[i + j], t = x[i + j + half];
                    const Cpx v { t.re * w.re - t.im * w.im, t.re * w.im + t.im * w.re };
                    x[i + j] = { u.re + v.re, u.im + v.im };
                    x[i + j + half] = { u.re - v.re, u.im - v.im };
                }
        }
        if (inverse)
        {
            const float s = 1.0f / (float) n;
            for (int i = 0; i < n; ++i) { x[i].re *= s; x[i].im *= s; }
        }
    }

private:
    int n;
    std::vector<int> rev;
    std::vector<Cpx> tw;
};

// ---------------------------------------------------------------------------------------------
// Convolution par partitions uniformes (overlap-save). Latence = B echantillons.
// setIR() alloue : a appeler hors du thread audio.
// ---------------------------------------------------------------------------------------------
class PartitionedConvolver
{
public:
    static constexpr int B = 256;

    PartitionedConvolver() : fft (2 * B) { reset(); }

    int latency() const { return B; }
    bool hasIR() const { return P > 0; }

    void setIR (const std::vector<float>& irL, const std::vector<float>& irR)
    {
        const int len = (int) std::max (irL.size(), irR.size());
        P = (len + B - 1) / B;
        const int bins = B + 1;
        specL.assign ((size_t) P * bins, Cpx());
        specR.assign ((size_t) P * bins, Cpx());
        fdl.assign ((size_t) P * bins, Cpx());
        std::vector<Cpx> buf ((size_t) 2 * B);
        for (int ch = 0; ch < 2; ++ch)
        {
            const auto& ir = ch == 0 ? irL : irR;
            auto& spec = ch == 0 ? specL : specR;
            for (int p = 0; p < P; ++p)
            {
                for (int i = 0; i < 2 * B; ++i) buf[(size_t) i] = Cpx();
                for (int i = 0; i < B; ++i)
                {
                    const size_t idx = (size_t) p * B + (size_t) i;
                    if (idx < ir.size()) buf[(size_t) i].re = ir[idx];
                }
                fft.transform (buf.data(), false);
                std::memcpy (&spec[(size_t) p * bins], buf.data(), (size_t) bins * sizeof (Cpx));
            }
        }
        reset();
    }

    void reset()
    {
        std::fill (fdl.begin(), fdl.end(), Cpx());
        inPrev.assign ((size_t) B, 0.0f);
        inCur.assign ((size_t) B, 0.0f);
        outQL.assign ((size_t) B, 0.0f);
        outQR.assign ((size_t) B, 0.0f);
        fill = 0;
        outPos = 0;
        fdlPos = 0;
        work.assign ((size_t) 2 * B, Cpx());
        accL.assign ((size_t) 2 * B, Cpx());
        accR.assign ((size_t) 2 * B, Cpx());
    }

    // sortie = (entree * IR) retardee de B echantillons
    void process (const float* in, float* outL, float* outR, int n)
    {
        for (int s = 0; s < n; ++s)
        {
            inCur[(size_t) fill] = in[s];
            outL[s] = outQL[(size_t) outPos];
            outR[s] = outQR[(size_t) outPos];
            ++outPos;
            if (++fill == B)
            {
                computeBlock();
                fill = 0;
                outPos = 0;
            }
        }
    }

private:
    void computeBlock()
    {
        const int bins = B + 1;
        if (P == 0)
        {
            std::fill (outQL.begin(), outQL.end(), 0.0f);
            std::fill (outQR.begin(), outQR.end(), 0.0f);
            std::swap (inPrev, inCur);
            return;
        }

        for (int i = 0; i < B; ++i)
        {
            work[(size_t) i] = { inPrev[(size_t) i], 0.0f };
            work[(size_t) (B + i)] = { inCur[(size_t) i], 0.0f };
        }
        fft.transform (work.data(), false);
        std::memcpy (&fdl[(size_t) fdlPos * bins], work.data(), (size_t) bins * sizeof (Cpx));

        for (int k = 0; k < bins; ++k) { accL[(size_t) k] = Cpx(); accR[(size_t) k] = Cpx(); }

        for (int p = 0; p < P; ++p)
        {
            int slot = fdlPos - p;
            if (slot < 0) slot += P;
            const Cpx* X = &fdl[(size_t) slot * bins];
            const Cpx* HL = &specL[(size_t) p * bins];
            const Cpx* HR = &specR[(size_t) p * bins];
            for (int k = 0; k < bins; ++k)
            {
                accL[(size_t) k].re += X[k].re * HL[k].re - X[k].im * HL[k].im;
                accL[(size_t) k].im += X[k].re * HL[k].im + X[k].im * HL[k].re;
                accR[(size_t) k].re += X[k].re * HR[k].re - X[k].im * HR[k].im;
                accR[(size_t) k].im += X[k].re * HR[k].im + X[k].im * HR[k].re;
            }
        }

        for (int ch = 0; ch < 2; ++ch)
        {
            auto& acc = ch == 0 ? accL : accR;
            for (int k = 1; k < B; ++k)  // symetrie hermitienne
                acc[(size_t) (2 * B - k)] = { acc[(size_t) k].re, -acc[(size_t) k].im };
            fft.transform (acc.data(), true);
            auto& q = ch == 0 ? outQL : outQR;
            for (int i = 0; i < B; ++i) q[(size_t) i] = acc[(size_t) (B + i)].re;
        }

        if (++fdlPos == P) fdlPos = 0;
        std::swap (inPrev, inCur);
    }

    FFT fft;
    int P = 0;
    std::vector<Cpx> specL, specR, fdl, work, accL, accR;
    std::vector<float> inPrev, inCur, outQL, outQR;
    int fill = 0, outPos = 0, fdlPos = 0;
};

// ---------------------------------------------------------------------------------------------
// Construction de la reponse impulsionnelle de piece
// ---------------------------------------------------------------------------------------------
struct RoomPreset
{
    const char* name;
    float lx, ly, lz;  // metres
    float alpha;       // absorption moyenne 0..1
};

inline const RoomPreset* roomPresets()
{
    static const RoomPreset presets[3] = {
        { "Studio petit (4.5x3.5x2.7)", 4.5f, 3.5f, 2.7f, 0.45f },
        { "Salle moyenne (8x6x3.2)", 8.0f, 6.0f, 3.2f, 0.25f },
        { "Grande salle (20x14x8)", 20.0f, 14.0f, 8.0f, 0.18f },
    };
    return presets;
}

struct Brir
{
    std::vector<float> L, R;
    float rt60 = 0.0f;
};

namespace detail
{
    struct Biquad
    {
        double b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0, z1 = 0, z2 = 0;
        double process (double x)
        {
            const double y = b0 * x + z1;
            z1 = b1 * x - a1 * y + z2;
            z2 = b2 * x - a2 * y;
            return y;
        }
        static Biquad make (bool lowpass, double fs, double f0, double q)
        {
            const double w0 = 2.0 * 3.14159265358979323846 * f0 / fs;
            const double al = std::sin (w0) / (2.0 * q), c = std::cos (w0);
            const double a0 = 1.0 + al;
            Biquad b;
            if (lowpass) { b.b0 = (1 - c) / 2 / a0; b.b1 = (1 - c) / a0; b.b2 = (1 - c) / 2 / a0; }
            else         { b.b0 = (1 + c) / 2 / a0; b.b1 = -(1 + c) / a0; b.b2 = (1 + c) / 2 / a0; }
            b.a1 = -2.0 * c / a0;
            b.a2 = (1.0 - al) / a0;
            return b;
        }
    };

    // Butterworth 4e ordre = 2 biquads (Q = 0.5412 et 1.3066)
    inline void butter4 (bool lowpass, double fs, double f0, std::vector<double>& x)
    {
        Biquad s1 = Biquad::make (lowpass, fs, f0, 0.5411961), s2 = Biquad::make (lowpass, fs, f0, 1.3065630);
        for (auto& v : x) v = s2.process (s1.process (v));
    }
}  // namespace detail

inline float roomRt60 (float lx, float ly, float lz, float alpha)
{
    const float vol = lx * ly * lz, surf = 2.0f * (lx * ly + lx * lz + ly * lz);
    return 0.161f * vol / (-surf * std::log (1.0f - alpha));
}

// Distance maximale utilisable pour que la source reste dans la piece (auditeur a 40 % de la longueur, milieu en largeur)
inline float fitDistance (float lx, float ly, float lz, float azSofa, float el, float dist)
{
    const float lis[3] = { 0.4f * lx, 0.5f * ly, std::min (1.2f, 0.5f * lz) };
    float ux, uy, uz;
    HrtfSet::unitVector (azSofa, el, ux, uy, uz);
    dist = std::max (dist, 0.25f);
    for (int tries = 0; tries < 40; ++tries)
    {
        const float x = lis[0] + dist * ux, y = lis[1] + dist * uy, z = lis[2] + dist * uz;
        if (x > 0.1f && x < lx - 0.1f && y > 0.1f && y < ly - 0.1f && z > 0.1f && z < lz - 0.1f)
            break;
        dist *= 0.9f;
    }
    return dist;
}

// Distance exacte du mur (moins 10 cm) dans cette direction. fitDistance avance par pas de 10 % : au-dela du mur, le niveau
// oscillait quand on tournait le bouton. Limiter la distance ici avant le moteur la rend stable (fitDistance ne change alors plus rien).
inline float wallDistance (float lx, float ly, float lz, float azSofa, float el)
{
    const float size[3] = { lx, ly, lz }, lis[3] = { 0.4f * lx, 0.5f * ly, std::min (1.2f, 0.5f * lz) };
    float u[3];
    HrtfSet::unitVector (azSofa, el, u[0], u[1], u[2]);
    float d = 1000.0f;
    for (int k = 0; k < 3; ++k)
        if (std::abs (u[k]) > 1.0e-6f)
            d = std::min (d, ((u[k] > 0.0f ? size[k] - 0.1f : 0.1f) - lis[k]) / u[k]);
    return std::max (0.25f, 0.999f * d);
}

// Ligne a retard fixe (n echantillons)
class Delay
{
public:
    void prepare (int delaySamples)
    {
        n = std::max (1, delaySamples);
        buf.assign ((size_t) n, 0.0f);
        pos = 0;
    }
    float process (float x)
    {
        const float y = buf[(size_t) pos];
        buf[(size_t) pos] = x;
        if (++pos == n) pos = 0;
        return y;
    }

private:
    std::vector<float> buf;
    int n = 1, pos = 0;
};

// azSofa : azimut SOFA (+90 = gauche) ; dist en metres. Le son direct n'est PAS inclus.
inline Brir buildRoomBrir (const HrtfSet& hr, float lx, float ly, float lz, float alpha,
                           float azSofa, float el, float dist, bool tail = true, int order = 3, unsigned seed = 0)
{
    const double fs = hr.fs;
    const double C = 343.0;
    const float vol = lx * ly * lz, surf = 2.0f * (lx * ly + lx * lz + ly * lz);
    const float rt60 = roomRt60 (lx, ly, lz, alpha);

    const float lis[3] = { 0.4f * lx, 0.5f * ly, std::min (1.2f, 0.5f * lz) };
    float ux, uy, uz;
    HrtfSet::unitVector (azSofa, el, ux, uy, uz);

    // la source doit rester dans la piece
    dist = fitDistance (lx, ly, lz, azSofa, el, dist);
    float src[3] = { lis[0] + dist * ux, lis[1] + dist * uy, lis[2] + dist * uz };

    const double beta = std::sqrt (1.0 - alpha);
    const int taps = hr.nTaps;
    const double mfp = 4.0 * vol / surf;
    const double tTail = 0.03 + 3.0 * mfp / C;
    const int length = (int) (fs * (tTail + rt60 * 1.1 + 0.15)) + taps;

    Brir out;
    out.rt60 = rt60;
    out.L.assign ((size_t) length, 0.0f);
    out.R.assign ((size_t) length, 0.0f);

    // distance du son direct
    const double d0 = dist;

    for (int nx = -2; nx <= 2; ++nx)
        for (int ny = -2; ny <= 2; ++ny)
            for (int nz = -2; nz <= 2; ++nz)
                for (int qx = 0; qx <= 1; ++qx)
                    for (int qy = 0; qy <= 1; ++qy)
                        for (int qz = 0; qz <= 1; ++qz)
                        {
                            const int hits = std::abs (2 * nx - qx) + std::abs (2 * ny - qy) + std::abs (2 * nz - qz);
                            if (hits == 0 || hits > order) continue;  // 0 = son direct (traite a part)
                            const double px = (1 - 2 * qx) * src[0] + 2.0 * nx * lx;
                            const double py = (1 - 2 * qy) * src[1] + 2.0 * ny * ly;
                            const double pz = (1 - 2 * qz) * src[2] + 2.0 * nz * lz;
                            const double vx = px - lis[0], vy = py - lis[1], vz = pz - lis[2];
                            const double d = std::sqrt (vx * vx + vy * vy + vz * vz);
                            const int k = hr.nearest ((float) (vx / d), (float) (vy / d), (float) (vz / d));
                            const int i0 = (int) std::lround ((d - d0) / C * fs);
                            if (i0 < 0 || i0 + taps > length) continue;
                            const float amp = (float) (std::pow (beta, hits) / d);
                            const float* hl = hr.hrir (k, 0);
                            const float* hrr = hr.hrir (k, 1);
                            for (int t = 0; t < taps; ++t)
                            {
                                out.L[(size_t) (i0 + t)] += amp * hl[t];
                                out.R[(size_t) (i0 + t)] += amp * hrr[t];
                            }
                        }

    if (! tail) return out;

    // --- queue diffuse
    const int kd = hr.nearest (ux, uy, uz);
    double eHrir = 0.0;
    for (int ch = 0; ch < 2; ++ch)
        for (int t = 0; t < taps; ++t) eHrir += (double) hr.hrir (kd, ch)[t] * hr.hrir (kd, ch)[t];
    eHrir *= 0.5;
    const double rConst = surf * alpha / (1.0 - alpha);
    const double eTarget = eHrir * 16.0 * 3.14159265358979323846 / rConst * std::exp (-13.8155 * tTail / rt60);

    const int n0 = (int) (tTail * fs);
    const int m = length - n0;
    std::mt19937 rng (seed);
    std::normal_distribution<double> nd (0.0, 1.0);
    std::vector<std::vector<double>> tl (2, std::vector<double> ((size_t) m));
    for (int ch = 0; ch < 2; ++ch)
    {
        std::vector<double> noise ((size_t) m), lo, hi;
        for (auto& v : noise) v = nd (rng);
        lo = noise; hi = noise;
        detail::butter4 (true, fs, 1500.0, lo);
        detail::butter4 (false, fs, 1500.0, hi);
        for (int i = 0; i < m; ++i)
        {
            const double t = (double) i / fs + tTail;
            const double fade = std::min (1.0, (double) i / (0.01 * fs));
            tl[(size_t) ch][(size_t) i] = (lo[(size_t) i] * std::exp (-6.9078 * t / (rt60 * 1.2))
                                           + hi[(size_t) i] * std::exp (-6.9078 * t / (rt60 * 0.65))) * fade;
        }
    }
    double e = 0.0;
    for (int ch = 0; ch < 2; ++ch)
        for (double v : tl[(size_t) ch]) e += v * v;
    e *= 0.5;
    const double scale = std::sqrt (eTarget / e);
    for (int i = 0; i < m; ++i)
    {
        out.L[(size_t) (n0 + i)] += (float) (tl[0][(size_t) i] * scale);
        out.R[(size_t) (n0 + i)] += (float) (tl[1][(size_t) i] * scale);
    }
    return out;
}

// RT60 estime (T20 x 3, integration de Schroeder) sur la voie gauche
inline float measureRt60 (const std::vector<float>& h, double fs)
{
    std::vector<double> edc (h.size());
    double acc = 0.0;
    for (size_t i = h.size(); i-- > 0;) { acc += (double) h[i] * h[i]; edc[i] = acc; }
    int i5 = -1, i25 = -1;
    for (size_t i = 0; i < edc.size(); ++i)
    {
        const double db = 10.0 * std::log10 (edc[i] / edc[0] + 1e-20);
        if (i5 < 0 && db < -5.0) i5 = (int) i;
        if (i25 < 0 && db < -25.0) { i25 = (int) i; break; }
    }
    if (i5 < 0 || i25 <= i5) return 0.0f;
    return (float) (3.0 * (i25 - i5) / fs);
}

}  // namespace sawtch
