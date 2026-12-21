// SAWTCH ROOM - salle pour haut-parleurs (C++17 pur, sans JUCE)
//
//  Equivalent multicanal de la BRIR (RoomCore.h), sans HRTF :
//   - premieres reflexions : memes sources-images (ordre 3), chacune placee par VBAP dans sa direction
//   - queue diffuse : reseau de 16 retards (FDN), une sortie decorrelee par haut-parleur,
//     meme RT60 (Eyring, 2 bandes) et meme energie theorique que la version binaurale
//  Aucune latence, aucun thread, aucune allocation dans process(). Le son direct n'est PAS inclus.
#pragma once

#include <algorithm>
#include <cmath>
#include <vector>

#include "BedCore.h"
#include "RoomCore.h"

namespace sawtch
{

class SpeakerRoom
{
public:
    // vbap doit rester valide ; son layout doit deja etre regle. Alloue : hors du thread audio.
    void prepare (const VbapRenderer* renderer, double sampleRate)
    {
        vbap = renderer;
        fs = sampleRate;
        real.clear();
        const auto& spk = vbap->layout();
        for (size_t c = 0; c < spk.size() && c < 16; ++c)
            if (! spk[c].lfe) real.push_back ((int) c);

        size_t len = 1;
        while (len < (size_t) (fs * 0.6)) len <<= 1;
        line.assign (len, 0.0f);
        mask = len - 1;
        wpos = 0;

        static const float ms[N] = { 23.1f, 25.7f, 28.3f, 31.3f, 34.1f, 37.3f, 40.3f, 43.7f,
                                     46.9f, 50.3f, 53.3f, 57.1f, 60.1f, 63.7f, 67.3f, 71.3f };
        double sum = 0.0;
        for (int k = 0; k < N; ++k)
        {
            const int n = std::max (8, (int) (ms[k] * 0.001 * fs)) | 1;
            fdn[k].assign ((size_t) n, 0.0f);
            fpos[k] = 0;
            lp[k] = 0.0f;
            sum += n;
        }
        meanLen = sum / N;
        gainCoef = 1.0f - std::exp (-1.0f / (float) (fs * 0.02));
        fadeLen = std::max (64, (int) (fs * 0.03));
        fadePos = fadeLen;
        gain = target = 0.0f;
        built = false;
        silent = true;
        cur = 0;
    }

    // azSofa : +90 = gauche. mix : 0..1 (0 = pas de salle)
    void setParams (float azSofa, float el, float dist, float lx, float ly, float lz, float alpha, float mix)
    {
        target = mix > 0.001f ? std::min (1.0f, mix) : 0.0f;
        rq = { azSofa, el, dist, lx, ly, lz, std::max (0.01f, std::min (0.95f, alpha)) };
    }

    // ajoute la salle dans out[canal][i] ; renvoie l'energie ajoutee (somme des carres)
    double process (const float* in, float* const* out, int n)
    {
        if (vbap == nullptr || real.empty())
            return 0.0;
        if (target <= 0.0f && gain < 1.0e-5f)   // salle coupee : on garde seulement l'historique d'entree
        {
            gain = 0.0f;
            if (! silent)
            {
                for (int k = 0; k < N; ++k) { std::fill (fdn[k].begin(), fdn[k].end(), 0.0f); lp[k] = 0.0f; }
                silent = true;
            }
            for (int i = 0; i < n; ++i) { line[wpos] = in[i]; wpos = (wpos + 1) & mask; }
            return 0.0;
        }
        silent = false;
        if (fadePos >= fadeLen && needsBuild())
        {
            const bool first = ! built;
            cur ^= 1;
            build (sets[cur]);
            fadePos = first ? fadeLen : 0;
        }

        double energy = 0.0;
        const Set& a = sets[cur];
        const Set& b = sets[cur ^ 1];
        const int nReal = (int) real.size();
        for (int i = 0; i < n; ++i)
        {
            line[wpos] = in[i];
            gain += (target - gain) * gainCoef;
            float acc[16] = {};
            float send = 0.0f;
            const bool fading = fadePos < fadeLen;
            const float w = fading ? (float) (fadePos + 1) / (float) fadeLen : 1.0f;
            render (a, w, acc, send);
            if (fading)
            {
                render (b, 1.0f - w, acc, send);
                ++fadePos;
            }

            // queue : FDN 16 lignes, matrice de Hadamard (orthogonale)
            float x[N];
            for (int k = 0; k < N; ++k)
            {
                const float y = fdn[k][(size_t) fpos[k]];
                if (k < nReal) acc[real[(size_t) k]] += a.tailOut * y;
                lp[k] = (1.0f - a.p[k]) * a.g[k] * y + a.p[k] * lp[k];
                x[k] = lp[k];
            }
            for (int h = 1; h < N; h <<= 1)
                for (int j = 0; j < N; j += h << 1)
                    for (int k = j; k < j + h; ++k)
                    {
                        const float u = x[k], v = x[k + h];
                        x[k] = u + v;
                        x[k + h] = u - v;
                    }
            for (int k = 0; k < N; ++k)
            {
                fdn[k][(size_t) fpos[k]] = 0.25f * (x[k] + ((k * 7) % 3 == 1 ? -send : send));
                if (++fpos[k] == (int) fdn[k].size()) fpos[k] = 0;
            }

            for (int k = 0; k < nReal; ++k)
            {
                const int c = real[(size_t) k];
                const float v = gain * acc[c];
                out[c][i] += v;
                energy += (double) v * v;
            }
            wpos = (wpos + 1) & mask;
        }
        return energy;
    }

private:
    static constexpr int N = 16;
    static constexpr int kMaxTaps = 80;
    struct Req { float az = 0, el = 0, dist = 1, lx = 8, ly = 6, lz = 3.2f, alpha = 0.22f; };
    struct Tap { int delay = 0, n = 0; int ch[3] = {}; float g[3] = {}; };
    struct Set
    {
        Tap taps[kMaxTaps];
        int nTaps = 0, tailDelay = 0;
        float tailOut = 0.0f, g[N] = {}, p[N] = {};
    };

    void render (const Set& s, float w, float* acc, float& send) const
    {
        for (int t = 0; t < s.nTaps; ++t)
        {
            const Tap& tp = s.taps[t];
            const float v = w * line[(wpos - (size_t) tp.delay) & mask];
            for (int j = 0; j < tp.n; ++j) acc[tp.ch[j]] += tp.g[j] * v;
        }
        send += w * line[(wpos - (size_t) s.tailDelay) & mask];
    }

    // memes seuils que SpatialEngine::needsBuild
    bool needsBuild() const
    {
        if (! built) return true;
        float x0, y0, z0, x1, y1, z1;
        HrtfSet::unitVector (rq.az, rq.el, x0, y0, z0);
        HrtfSet::unitVector (bl.az, bl.el, x1, y1, z1);
        const float dot = std::max (-1.0f, std::min (1.0f, x0 * x1 + y0 * y1 + z0 * z1));
        const bool sameRoom = std::abs (rq.lx - bl.lx) < 0.01f * bl.lx && std::abs (rq.ly - bl.ly) < 0.01f * bl.ly
                              && std::abs (rq.lz - bl.lz) < 0.01f * bl.lz && std::abs (rq.alpha - bl.alpha) < 0.005f;
        return ! (sameRoom && std::acos (dot) * 57.29578f < 1.5f && std::abs (rq.dist - bl.dist) < 0.03f * std::max (1.0f, rq.dist));
    }

    void build (Set& s)
    {
        const double C = 343.0, pi = 3.14159265358979323846;
        const float L[3] = { rq.lx, rq.ly, rq.lz };
        const float lis[3] = { 0.4f * rq.lx, 0.5f * rq.ly, std::min (1.2f, 0.5f * rq.lz) };
        const float d0 = fitDistance (rq.lx, rq.ly, rq.lz, rq.az, rq.el, rq.dist);
        float u[3];
        HrtfSet::unitVector (rq.az, rq.el, u[0], u[1], u[2]);
        const float src[3] = { lis[0] + d0 * u[0], lis[1] + d0 * u[1], lis[2] + d0 * u[2] };
        const double beta = std::sqrt (1.0 - rq.alpha);

        s.nTaps = 0;
        for (int nx = -2; nx <= 2; ++nx) for (int ny = -2; ny <= 2; ++ny) for (int nz = -2; nz <= 2; ++nz)
            for (int q = 0; q < 8; ++q)
            {
                const int m[3] = { nx, ny, nz }, qq[3] = { q & 1, (q >> 1) & 1, (q >> 2) & 1 };
                int hits = 0;
                double v[3], d2 = 0.0;
                for (int k = 0; k < 3; ++k)
                {
                    hits += std::abs (2 * m[k] - qq[k]);
                    v[k] = (1 - 2 * qq[k]) * src[k] + 2.0 * m[k] * L[k] - lis[k];
                    d2 += v[k] * v[k];
                }
                if (hits == 0 || hits > 3 || s.nTaps >= kMaxTaps) continue;
                const double d = std::sqrt (d2);
                const long del = std::lround ((d - d0) / C * fs);
                if (del < 0 || (size_t) del > mask) continue;
                float g[16] = {};
                vbap->gains ((float) (std::atan2 (v[1], v[0]) * 180.0 / pi), (float) (std::asin (v[2] / d) * 180.0 / pi), g);
                Tap& t = s.taps[s.nTaps++];
                t.delay = (int) del;
                t.n = 0;
                const float amp = (float) (std::pow (beta, hits) / d);
                for (int c : real)
                    if (g[c] > 0.0f && t.n < 3) { t.ch[t.n] = c; t.g[t.n++] = amp * g[c]; }
            }

        // queue : meme depart, meme RT60 et meme energie totale que buildRoomBrir (HRTF en moins)
        const double vol = (double) L[0] * L[1] * L[2], surf = 2.0 * ((double) L[0] * L[1] + (double) L[0] * L[2] + (double) L[1] * L[2]);
        const double rt = roomRt60 (L[0], L[1], L[2], rq.alpha);
        const double tTail = 0.03 + 12.0 * vol / surf / C;
        s.tailDelay = std::min ((int) mask, std::max (0, (int) (tTail * fs) - (int) fdn[0].size()));
        const double e = 16.0 * pi * (1.0 - rq.alpha) / (surf * rq.alpha) * std::exp (-13.8155 * tTail / rt);
        for (int k = 0; k < N; ++k)
        {
            const double sec = (double) fdn[k].size() / fs;
            const double lo = std::exp (-6.9078 * sec / (rt * 1.2)), hi = std::exp (-6.9078 * sec / (rt * 0.65));
            const double r = hi / lo;
            s.g[k] = (float) lo;
            s.p[k] = (float) ((1.0 - r) / (1.0 + r));   // passe-bas 1 pole : gain lo en bas, hi a Nyquist
        }
        // energie d'une impulsion dans le reseau, moyenne sur les frequences (somme geometrique des passages)
        double net = 0.0;
        const double sec = meanLen / fs, lo = std::exp (-6.9078 * sec / (rt * 1.2)), hi = std::exp (-6.9078 * sec / (rt * 0.65));
        const double pm = (1.0 - hi / lo) / (1.0 + hi / lo);
        for (int k = 0; k < 32; ++k)
        {
            const double c = std::cos (pi * (k + 0.5) / 32.0);
            const double h2 = lo * lo * (1.0 - pm) * (1.0 - pm) / (1.0 - 2.0 * pm * c + pm * pm);
            net += 1.0 / (1.0 - h2) / 32.0;
        }
        s.tailOut = (float) std::sqrt (e / (net * (double) real.size() / N));
        bl = rq;
        built = true;
    }

    const VbapRenderer* vbap = nullptr;
    double fs = 48000.0, meanLen = 1.0;
    std::vector<int> real;
    std::vector<float> line;
    size_t mask = 0, wpos = 0;
    std::vector<float> fdn[N];
    int fpos[N] = {};
    float lp[N] = {};
    Set sets[2];
    int cur = 0, fadePos = 0, fadeLen = 1;
    float gain = 0.0f, target = 0.0f, gainCoef = 0.001f;
    Req rq, bl;
    bool built = false, silent = true;
};

}  // namespace sawtch
