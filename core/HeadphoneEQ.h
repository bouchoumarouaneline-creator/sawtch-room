// SAWTCH 8D ROOM - correction casque (C++17 pur, sans JUCE)
//
//  - lit les fichiers AutoEq "ParametricEQ.txt" (Preamp + filtres PK / LSC / HSC)
//  - filtres biquad (formules RBJ), en cascade, sur 2 canaux
//  - passage des coefficients au thread audio sans verrou (seqlock) : le thread message calcule, l'audio lit
//  - changement de preset / activation en fondu enchaine (20 ms) : aucun clic
//
//  Format AutoEq reconnu, par exemple :
//      Preamp: -5.8 dB
//      Filter 1: ON PK Fc 105 Hz Gain 2.2 dB Q 0.70
//      Filter 2: ON LSC Fc 105 Hz Gain 2.2 dB Q 0.70
//      Filter 3: ON HSC Fc 10000 Hz Gain -3.0 dB Q 0.70
#pragma once

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <locale>
#include <sstream>
#include <string>
#include <vector>

namespace sawtch
{

constexpr int kMaxEqFilters = 24;

enum class EqType { Peak, LowShelf, HighShelf };

struct EqFilter
{
    EqType type = EqType::Peak;
    float fc = 1000.0f, gainDb = 0.0f, q = 1.0f;
};

struct EqPreset
{
    std::string name;
    float preampDb = 0.0f;
    std::vector<EqFilter> filters;
};

// ---------------------------------------------------------------------------------------------
// Lecture d'un fichier AutoEq
// ---------------------------------------------------------------------------------------------
// Le point est toujours la virgule decimale : strtod suit la langue du DAW et lirait "-5.8" comme -5 en francais.
inline bool readNumber (const std::string& text, double& value)
{
    std::istringstream s (text);
    s.imbue (std::locale::classic());
    return (bool) (s >> value);
}

inline bool parseAutoEq (const std::string& text, EqPreset& out)
{
    out.preampDb = 0.0f;
    out.filters.clear();
    bool any = false;

    std::istringstream lines (text);
    std::string line;
    while (std::getline (lines, line))
    {
        std::vector<std::string> tok;
        {
            std::istringstream ts (line);
            std::string w;
            while (ts >> w) tok.push_back (w);
        }
        if (tok.empty()) continue;

        auto numAfter = [&] (const char* key, float& v) -> bool
        {
            for (size_t i = 0; i + 1 < tok.size(); ++i)
                if (tok[i] == key)
                {
                    double d = 0.0;
                    if (readNumber (tok[i + 1], d)) { v = (float) d; return true; }
                }
            return false;
        };

        if (tok[0] == "Preamp:" || tok[0] == "Preamp")
        {
            float g = 0.0f;
            for (size_t i = 1; i < tok.size(); ++i)
            {
                double d = 0.0;
                if (readNumber (tok[i], d)) { g = (float) d; break; }
            }
            out.preampDb = g;
            any = true;
        }
        else if (tok[0] == "Filter")
        {
            bool on = true;
            EqType type = EqType::Peak;
            bool known = false;
            for (const auto& w : tok)
            {
                if (w == "OFF") on = false;
                else if (w == "PK" || w == "PEQ") { type = EqType::Peak; known = true; }
                else if (w == "LSC" || w == "LS" || w == "LSQ") { type = EqType::LowShelf; known = true; }
                else if (w == "HSC" || w == "HS" || w == "HSQ") { type = EqType::HighShelf; known = true; }
            }
            if (! on || ! known || (int) out.filters.size() >= kMaxEqFilters) continue;

            EqFilter f;
            f.type = type;
            f.q = (type == EqType::Peak) ? 1.0f : 0.707f;
            if (! numAfter ("Fc", f.fc)) continue;
            numAfter ("Gain", f.gainDb);
            numAfter ("Q", f.q);
            out.filters.push_back (f);
            any = true;
        }
    }
    return any;
}

// ---------------------------------------------------------------------------------------------
// Coefficients (formules RBJ "Audio EQ Cookbook"), prets pour le thread audio (aucune allocation)
// ---------------------------------------------------------------------------------------------
struct EqCoeffs
{
    int n = 0;
    float preamp = 1.0f;  // lineaire
    float b0[kMaxEqFilters], b1[kMaxEqFilters], b2[kMaxEqFilters], a1[kMaxEqFilters], a2[kMaxEqFilters];
};

inline void makeBiquad (const EqFilter& f, double fs, float& b0o, float& b1o, float& b2o, float& a1o, float& a2o)
{
    const double fc = std::min (std::max ((double) f.fc, 10.0), fs * 0.45);
    const double q = std::max ((double) f.q, 0.1);
    const double A = std::pow (10.0, (double) f.gainDb / 40.0);
    const double w0 = 2.0 * 3.14159265358979323846 * fc / fs;
    const double c = std::cos (w0), s = std::sin (w0), alpha = s / (2.0 * q);
    double b0, b1, b2, a0, a1, a2;

    switch (f.type)
    {
        case EqType::Peak:
            b0 = 1.0 + alpha * A; b1 = -2.0 * c; b2 = 1.0 - alpha * A;
            a0 = 1.0 + alpha / A; a1 = -2.0 * c; a2 = 1.0 - alpha / A;
            break;
        case EqType::LowShelf:
        {
            const double sq = 2.0 * std::sqrt (A) * alpha;
            b0 = A * ((A + 1.0) - (A - 1.0) * c + sq);
            b1 = 2.0 * A * ((A - 1.0) - (A + 1.0) * c);
            b2 = A * ((A + 1.0) - (A - 1.0) * c - sq);
            a0 = (A + 1.0) + (A - 1.0) * c + sq;
            a1 = -2.0 * ((A - 1.0) + (A + 1.0) * c);
            a2 = (A + 1.0) + (A - 1.0) * c - sq;
            break;
        }
        default:  // HighShelf
        {
            const double sq = 2.0 * std::sqrt (A) * alpha;
            b0 = A * ((A + 1.0) + (A - 1.0) * c + sq);
            b1 = -2.0 * A * ((A - 1.0) + (A + 1.0) * c);
            b2 = A * ((A + 1.0) + (A - 1.0) * c - sq);
            a0 = (A + 1.0) - (A - 1.0) * c + sq;
            a1 = 2.0 * ((A - 1.0) - (A + 1.0) * c);
            a2 = (A + 1.0) - (A - 1.0) * c - sq;
            break;
        }
    }
    b0o = (float) (b0 / a0); b1o = (float) (b1 / a0); b2o = (float) (b2 / a0);
    a1o = (float) (a1 / a0); a2o = (float) (a2 / a0);
}

inline EqCoeffs makeCoeffs (const EqPreset& p, double fs)
{
    EqCoeffs c;
    c.preamp = std::pow (10.0f, p.preampDb / 20.0f);
    c.n = std::min ((int) p.filters.size(), kMaxEqFilters);
    for (int i = 0; i < c.n; ++i)
        makeBiquad (p.filters[(size_t) i], fs, c.b0[i], c.b1[i], c.b2[i], c.a1[i], c.a2[i]);
    return c;
}

inline EqCoeffs flatCoeffs()
{
    EqCoeffs c;
    c.n = 0;
    c.preamp = 1.0f;
    return c;
}

// ---------------------------------------------------------------------------------------------
// Passage de coefficients thread message -> thread audio, sans verrou (seqlock)
// ---------------------------------------------------------------------------------------------
class EqCoeffChannel
{
public:
    EqCoeffChannel() { data = flatCoeffs(); }

    void write (const EqCoeffs& c)  // un seul ecrivain (thread message)
    {
        seq.fetch_add (1, std::memory_order_acq_rel);
        std::memcpy (&data, &c, sizeof (EqCoeffs));
        seq.fetch_add (1, std::memory_order_release);
    }

    // retourne true si de nouveaux coefficients ont ete copies dans out
    bool readIfNew (EqCoeffs& out, std::uint32_t& lastSeq) const
    {
        for (int tries = 0; tries < 4; ++tries)
        {
            const std::uint32_t a = seq.load (std::memory_order_acquire);
            if ((a & 1u) != 0u) continue;
            if (a == lastSeq) return false;
            std::memcpy (&out, &data, sizeof (EqCoeffs));
            std::atomic_thread_fence (std::memory_order_acquire);
            if (seq.load (std::memory_order_relaxed) == a) { lastSeq = a; return true; }
        }
        return false;
    }

private:
    mutable std::atomic<std::uint32_t> seq { 0 };
    EqCoeffs data;
};

// ---------------------------------------------------------------------------------------------
// EQ stereo : cascade de biquads, fondu enchaine de 20 ms quand les coefficients changent
// ---------------------------------------------------------------------------------------------
class StereoEq
{
public:
    void prepare (double sampleRate)
    {
        fadeLen = std::max (16, (int) (sampleRate * 0.02));
        cur.c = flatCoeffs();
        cur.clear();
        fading = false;
    }

    void setCoeffs (const EqCoeffs& c)
    {
        if (! fading && cur.c.n == 0 && cur.c.preamp == 1.0f && c.n == 0 && c.preamp == 1.0f) return;   // plat -> plat
        prev = cur;
        cur.c = c;
        cur.clear();
        fadePos = 0;
        fading = true;
    }

    void process (float* l, float* r, int n)
    {
        if (! fading)
        {
            if (cur.c.n == 0 && cur.c.preamp == 1.0f) return;  // plat : rien a faire
            for (int i = 0; i < n; ++i) cur.run (l[i], r[i]);
            return;
        }
        for (int i = 0; i < n; ++i)
        {
            float pl = l[i], pr = r[i], cl = l[i], cr = r[i];
            prev.run (pl, pr);
            cur.run (cl, cr);
            const float w = fading ? (float) fadePos / (float) fadeLen : 1.0f;
            l[i] = pl * (1.0f - w) + cl * w;
            r[i] = pr * (1.0f - w) + cr * w;
            if (fading && ++fadePos >= fadeLen) fading = false;
        }
    }

private:
    struct Chain
    {
        EqCoeffs c = flatCoeffs();
        float z[kMaxEqFilters][2][2];
        void clear() { std::memset (z, 0, sizeof (z)); }
        void run (float& l, float& r)
        {
            l *= c.preamp;
            r *= c.preamp;
            for (int i = 0; i < c.n; ++i)
            {
                const float yl = c.b0[i] * l + z[i][0][0];
                z[i][0][0] = c.b1[i] * l - c.a1[i] * yl + z[i][0][1];
                z[i][0][1] = c.b2[i] * l - c.a2[i] * yl;
                const float yr = c.b0[i] * r + z[i][1][0];
                z[i][1][0] = c.b1[i] * r - c.a1[i] * yr + z[i][1][1];
                z[i][1][1] = c.b2[i] * r - c.a2[i] * yr;
                l = yl;
                r = yr;
            }
        }
    };

    Chain cur, prev;
    bool fading = false;
    int fadePos = 0, fadeLen = 960;
};

}  // namespace sawtch
