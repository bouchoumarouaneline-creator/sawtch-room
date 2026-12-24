// SAWTCH ROOM - coeur DSP (C++17 pur, sans JUCE : testable en ligne de commande)
//
// Convention : repere SOFA  x = devant, y = GAUCHE, z = haut.
// Azimut SOFA : 0 = devant, +90 = gauche. (L'interface du plugin inverse le signe : + = droite.)
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

namespace sawtch
{

// ---------------------------------------------------------------------------------------------
// Jeu de HRIR
// ---------------------------------------------------------------------------------------------
struct HrtfSet
{
    int nPoints = 0;
    int nTaps = 0;
    float fs = 48000.0f;
    std::vector<float> azimuth, elevation;  // degres
    std::vector<float> ir;                  // [point][ch][tap]
    std::vector<float> vec;                 // [point][3] vecteurs unitaires
    std::vector<float> pair;                // StereoCentre::table ; vide (timbre d'origine) : pas de milieu separe

    bool empty() const { return nPoints == 0; }

    const float* hrir (int p, int ch) const { return &ir[((size_t) p * 2 + (size_t) ch) * (size_t) nTaps]; }

    static void unitVector (float azDeg, float elDeg, float& x, float& y, float& z)
    {
        const float a = azDeg * 0.017453292519943295f;
        const float e = elDeg * 0.017453292519943295f;
        x = std::cos (e) * std::cos (a);
        y = std::cos (e) * std::sin (a);
        z = std::sin (e);
    }

    // Charge le format "SHRT" (voir tools/make_hrtf_bin.py)
    bool loadFromMemory (const void* data, size_t size)
    {
        const auto* p = static_cast<const unsigned char*> (data);
        if (size < 20 || std::memcmp (p, "SHRT", 4) != 0)
            return false;

        std::uint32_t version, n, taps;
        float sr;
        std::memcpy (&version, p + 4, 4);
        std::memcpy (&n, p + 8, 4);
        std::memcpy (&taps, p + 12, 4);
        std::memcpy (&sr, p + 16, 4);
        if (version != 1 || n == 0 || taps == 0)
            return false;

        const size_t need = 20 + ((size_t) n * 2 + (size_t) n * 2 * taps) * sizeof (float);
        if (size < need)
            return false;

        nPoints = (int) n;
        nTaps = (int) taps;
        fs = sr;
        azimuth.resize (n);
        elevation.resize (n);
        ir.resize ((size_t) n * 2 * taps);

        size_t off = 20;
        std::memcpy (azimuth.data(), p + off, n * sizeof (float));
        off += n * sizeof (float);
        std::memcpy (elevation.data(), p + off, n * sizeof (float));
        off += n * sizeof (float);
        std::memcpy (ir.data(), p + off, ir.size() * sizeof (float));

        buildVectors();
        symmetrize();
        return true;
    }

    // La tete artificielle mesuree n'est pas parfaitement symetrique (a 0 deg : oreille D ~ +1 dB plus forte)
    // => une source "au centre" penche a droite. Pour chaque direction, on ramene le niveau de chaque
    // oreille a la moyenne geometrique entre cette oreille et l'oreille opposee du point miroir gauche/droite.
    // Seul le gain global de chaque HRIR change (|g| < ~1 dB) : formes, creux du pavillon et retards (ITD) sont intacts.
    void symmetrize()
    {
        std::vector<double> lvl ((size_t) nPoints * 2);
        for (int p = 0; p < nPoints; ++p)
            for (int ch = 0; ch < 2; ++ch)
            {
                const float* h = hrir (p, ch);
                double e = 0;
                for (int t = 0; t < nTaps; ++t) e += (double) h[t] * h[t];
                lvl[(size_t) p * 2 + (size_t) ch] = std::sqrt (e);
            }

        std::vector<float> gain ((size_t) nPoints * 2, 1.0f);
        for (int p = 0; p < nPoints; ++p)
        {
            const float* v = &vec[(size_t) p * 3];
            const int j = nearest (v[0], -v[1], v[2]);
            const float* w = &vec[(size_t) j * 3];
            if (v[0] * w[0] - v[1] * w[1] + v[2] * w[2] < 0.9995f) continue;  // pas de miroir mesure
            for (int ch = 0; ch < 2; ++ch)
            {
                const double a = lvl[(size_t) p * 2 + (size_t) ch], b = lvl[(size_t) j * 2 + (size_t) (1 - ch)];
                if (a > 0 && b > 0) gain[(size_t) p * 2 + (size_t) ch] = (float) (std::sqrt (a * b) / a);
            }
        }
        for (int p = 0; p < nPoints; ++p)
            for (int ch = 0; ch < 2; ++ch)
            {
                float* h = &ir[((size_t) p * 2 + (size_t) ch) * (size_t) nTaps];
                const float g = gain[(size_t) p * 2 + (size_t) ch];
                for (int t = 0; t < nTaps; ++t) h[t] *= g;
            }
    }

    void buildVectors()
    {
        vec.resize ((size_t) nPoints * 3);
        for (int i = 0; i < nPoints; ++i)
            unitVector (azimuth[(size_t) i], elevation[(size_t) i],
                        vec[(size_t) i * 3], vec[(size_t) i * 3 + 1], vec[(size_t) i * 3 + 2]);
    }

    // Direction mesuree la plus proche (le vecteur doit etre unitaire)
    int nearest (float x, float y, float z) const
    {
        int best = 0;
        float bestDot = -2.0f;
        for (int i = 0; i < nPoints; ++i)
        {
            const float* v = &vec[(size_t) i * 3];
            const float d = v[0] * x + v[1] * y + v[2] * z;
            if (d > bestDot)
            {
                bestDot = d;
                best = i;
            }
        }
        return best;
    }

    // Reechantillonnage simple (interpolation lineaire) ; le gain DC est conserve.
    HrtfSet resampledTo (double newFs) const
    {
        if (empty() || std::abs (newFs - (double) fs) < 1.0)
            return *this;

        const double ratio = (double) fs / newFs;  // pas de lecture dans l'ancien IR
        const int newTaps = (int) std::ceil ((double) (nTaps - 1) / ratio) + 1;
        const float scale = (float) ratio;

        HrtfSet out;
        out.nPoints = nPoints;
        out.nTaps = newTaps;
        out.fs = (float) newFs;
        out.azimuth = azimuth;
        out.elevation = elevation;
        out.vec = vec;
        out.ir.assign ((size_t) nPoints * 2 * (size_t) newTaps, 0.0f);

        for (int p = 0; p < nPoints; ++p)
            for (int ch = 0; ch < 2; ++ch)
            {
                const float* src = hrir (p, ch);
                float* dst = &out.ir[((size_t) p * 2 + (size_t) ch) * (size_t) newTaps];
                for (int i = 0; i < newTaps; ++i)
                {
                    const double pos = (double) i * ratio;
                    const int i0 = (int) pos;
                    const double frac = pos - i0;
                    const float a = (i0 < nTaps) ? src[i0] : 0.0f;
                    const float b = (i0 + 1 < nTaps) ? src[i0 + 1] : 0.0f;
                    dst[i] = (float) (a + (b - a) * frac) * scale;
                }
            }
        return out;
    }
};

// ---------------------------------------------------------------------------------------------
// Loi de distance (inverse du carre) : L = L1 - 20 log10 (d / d1), soit -6 dB a chaque doublement.
//   version 1 (projets d'avant) : d1 = 1 m, aigus tres attenues au loin
//   version 2 : d1 = 2.5 m, la valeur de depart du bouton : une piste garde son niveau quand on ajoute le plugin.
//               +6 dB au plus (atteint a 1.25 m) ; plus pres, c'est la salle qui baisse : le rapport direct / salle reste celui de la loi.
//               aigus : environ 1 dB a 8 kHz pour 12 m, l'ordre de grandeur de l'air reel
// ---------------------------------------------------------------------------------------------
struct DistanceLaw
{
    static constexpr float kRef = 2.5f, kNear = 1.25f;
    // versions enregistrees dans le projet : 1 = avant 0.4.49 ; 2 = 0.4.49 et 0.4.50 ; 3 = piste stereo et bypass mono au bon niveau
    static constexpr int kLatest = 3;
    // les moteurs multiplient chaque cote d'une piste stereo par 0.7071 : la version 3 rend ces 3 dB (son direct ET salle)
    static float stereo (int version, bool stereoIn) { return version > 2 && stereoIn ? 1.41421356f : 1.0f; }
    // bypass d'une piste mono : elle sort sur L et R, donc -3 dB sur chacun pour garder la meme puissance
    static float bypass (int version, bool stereoIn) { return version > 2 && ! stereoIn ? 0.70710678f : 1.0f; }
    // gain de la source (son direct ET salle) ; le 1/d reste applique par les moteurs
    static float source (int version, float dist) { return version < 2 ? 1.0f : kRef * std::min (1.0f, std::max (dist, 0.25f) / kNear); }
    static float air (int version) { return version < 2 ? 0.35f : 0.06f; }
    static float cutoff (float dist, float air) { return std::max (3500.0f, std::min (20000.0f, 20000.0f / (1.0f + air * std::max (0.0f, dist - 1.0f)))); }
};

// ---------------------------------------------------------------------------------------------
// Panneur binaural : 1 entree mono -> 2 sorties (gauche, droite)
//   - la direction (azimut, elevation) est lissee dans l'espace des vecteurs (pas de saut a +-180)
//   - on prend la HRIR mesuree la plus proche ; si elle change, fondu enchaine sur le bloc
//   - gain de distance 1/d (reference 1 m)
// ---------------------------------------------------------------------------------------------
class BinauralPanner
{
public:
    void prepare (const HrtfSet* hrtfSet, double sampleRate, int maxBlockSize)
    {
        set = hrtfSet;
        fs = sampleRate;
        maxBlock = std::max (1, maxBlockSize);
        taps = set->nTaps;
        history = taps - 1;
        ext.assign ((size_t) (history + maxBlock), 0.0f);
        tmpOldL.assign ((size_t) maxBlock, 0.0f);
        tmpOldR.assign ((size_t) maxBlock, 0.0f);
        revL.assign ((size_t) taps, 0.0f);
        revR.assign ((size_t) taps, 0.0f);
        reset();
    }

    void reset()
    {
        std::fill (ext.begin(), ext.end(), 0.0f);
        first = true;
        currentK = -1;
        quiet = 0;
    }

    // azimut SOFA (+90 = gauche), elevation, distance en metres
    void setTarget (float azDeg, float elDeg, float distM)
    {
        HrtfSet::unitVector (azDeg, elDeg, tx, ty, tz);
        tGain = 1.0f / std::max (distM, 0.25f);
        // absorption de l'air : plus la source est loin, plus les aigus disparaissent (1 m = aucun filtre, ~12 m = ~4 kHz)
        tCut = DistanceLaw::cutoff (distM, air);
    }

    // absorption de l'air (DistanceLaw::air) ; a appeler avant setTarget
    void setAir (float amount) { air = amount; }

    // n peut etre > maxBlock : on decoupe
    void process (const float* in, float* outL, float* outR, int n)
    {
        int done = 0;
        while (done < n)
        {
            const int m = std::min (maxBlock, n - done);
            processChunk (in + done, outL + done, outR + done, m);
            done += m;
        }
    }

private:
    static void reverseInto (const float* src, std::vector<float>& dst, int taps)
    {
        for (int i = 0; i < taps; ++i)
            dst[(size_t) i] = src[taps - 1 - i];
    }

    // out[i] = somme_t h[t] * x[i-t]   avec h inverse : out[i] = somme_t hrev[t] * ext[i + t]
    // (boucle sur les coefficients a l'exterieur : vectorisable, environ 5 fois plus rapide)
    static void fir (const float* __restrict extPtr, int n, const float* hrev, int taps, float* __restrict out)
    {
        std::fill (out, out + n, 0.0f);
        int t = 0;
        for (; t + 8 <= taps; t += 8)   // huit coefficients par passage, dans le meme ordre : meme resultat, au bit pres
        {
            const float* __restrict x = extPtr + t;
            const float h0 = hrev[t], h1 = hrev[t + 1], h2 = hrev[t + 2], h3 = hrev[t + 3];
            const float h4 = hrev[t + 4], h5 = hrev[t + 5], h6 = hrev[t + 6], h7 = hrev[t + 7];
            for (int i = 0; i < n; ++i)
            {
                float y = out[i];
                y += h0 * x[i];
                y += h1 * x[i + 1];
                y += h2 * x[i + 2];
                y += h3 * x[i + 3];
                y += h4 * x[i + 4];
                y += h5 * x[i + 5];
                y += h6 * x[i + 6];
                y += h7 * x[i + 7];
                out[i] = y;
            }
        }
        for (; t < taps; ++t)
        {
            const float h = hrev[t];
            const float* __restrict x = extPtr + t;
            for (int i = 0; i < n; ++i)
                out[i] += h * x[i];
        }
    }

    void processChunk (const float* in, float* outL, float* outR, int n)
    {
        // 1) lissage de la direction et du gain (constante de temps ~ 20 ms)
        const float alpha = first ? 1.0f : 1.0f - std::exp (-(float) n / (float) (fs * 0.02));
        if (first)
        {
            cx = tx; cy = ty; cz = tz; gain = tGain;
        }
        else
        {
            cx += alpha * (tx - cx);
            cy += alpha * (ty - cy);
            cz += alpha * (tz - cz);
        }
        const float len = std::sqrt (cx * cx + cy * cy + cz * cz);
        if (len > 1.0e-6f) { cx /= len; cy /= len; cz /= len; }
        const float gPrev = gain;
        gain += alpha * (tGain - gain);
        const float gNew = gain;

        const int k = set->nearest (cx, cy, cz);

        // 2) historique + bloc
        std::memcpy (ext.data() + history, in, (size_t) n * sizeof (float));
        bool silent = true;
        for (int i = 0; i < n && silent; ++i) silent = in[i] == 0.0f;
        quiet = silent ? std::min (quiet + n, history + n) : 0;
        const bool idle = quiet >= history + n;   // rien dans l'historique ni dans le bloc : la convolution donnerait zero

        // 3) convolution (avec fondu enchaine si la HRIR a change)
        if (idle)
        {
            std::fill (outL, outL + n, 0.0f);
            std::fill (outR, outR + n, 0.0f);
        }
        else
        {
            reverseInto (set->hrir (k, 0), revL, taps);
            reverseInto (set->hrir (k, 1), revR, taps);
            fir (ext.data(), n, revL.data(), taps, outL);
            fir (ext.data(), n, revR.data(), taps, outR);
        }

        if (! idle && currentK >= 0 && currentK != k)
        {
            reverseInto (set->hrir (currentK, 0), revL, taps);
            reverseInto (set->hrir (currentK, 1), revR, taps);
            fir (ext.data(), n, revL.data(), taps, tmpOldL.data());
            fir (ext.data(), n, revR.data(), taps, tmpOldR.data());
            for (int i = 0; i < n; ++i)
            {
                const float w = (float) (i + 1) / (float) n;
                outL[i] = tmpOldL[(size_t) i] * (1.0f - w) + outL[i] * w;
                outR[i] = tmpOldR[(size_t) i] * (1.0f - w) + outR[i] * w;
            }
        }
        currentK = k;

        // 4) gain de distance (rampe lineaire sur le bloc)
        for (int i = 0; i < n; ++i)
        {
            const float g = gPrev + (gNew - gPrev) * ((float) (i + 1) / (float) n);
            outL[i] *= g;
            outR[i] *= g;
        }

        // 4b) filtre passe-bas de distance (1 pole, coupure lissee)
        cut += alpha * (tCut - cut);
        if (cut < 17000.0f)
        {
            const float a = std::exp (-6.2831853f * cut / (float) fs);
            for (int i = 0; i < n; ++i)
            {
                lpL = (1.0f - a) * outL[i] + a * lpL;
                lpR = (1.0f - a) * outR[i] + a * lpR;
                outL[i] = lpL;
                outR[i] = lpR;
            }
        }
        else if (n > 0)   // filtre coupe : il suit le signal, pour repartir sans saut
        {
            lpL = outL[n - 1];
            lpR = outR[n - 1];
        }

        // 5) decalage de l'historique
        std::memmove (ext.data(), ext.data() + n, (size_t) history * sizeof (float));
        first = false;
    }

    const HrtfSet* set = nullptr;
    double fs = 48000.0;
    int maxBlock = 512, taps = 256, history = 255;
    std::vector<float> ext, tmpOldL, tmpOldR, revL, revR;

    float tx = 1.0f, ty = 0.0f, tz = 0.0f, tGain = 1.0f;  // cible
    float cx = 1.0f, cy = 0.0f, cz = 0.0f, gain = 1.0f;   // etat lisse
    float air = 0.35f, tCut = 20000.0f, cut = 20000.0f, lpL = 0.0f, lpR = 0.0f;
    int currentK = -1, quiet = 0;   // quiet : echantillons nuls depuis le dernier son
    bool first = true;
};

}  // namespace sawtch
