// SAWTCH ROOM - salle pour haut-parleurs (C++17 pur, sans JUCE)
//
//  Equivalent multicanal de la BRIR (RoomCore.h), sans HRTF :
//   - premieres reflexions : memes sources-images (ordre 3), chacune placee par VBAP dans sa direction
//   - queue diffuse : reseau de 16 retards (FDN), une sortie decorrelee par haut-parleur,
//     meme RT60 (Eyring, 2 bandes) et meme energie theorique que la version binaurale
//  Une seule source (objet) ou une source par canal (bed) : chacune a ses reflexions, la queue est commune.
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
    void prepare (const VbapRenderer* renderer, double sampleRate, int sources = 1)
    {
        vbap = renderer;
        fs = sampleRate;
        real.clear();
        const auto& spk = vbap->layout();
        for (size_t c = 0; c < spk.size() && c < 16; ++c)
            if (! spk[c].lfe) real.push_back ((int) c);

        size_t len = 1;
        while (len < (size_t) (fs * 0.6)) len <<= 1;
        src.assign ((size_t) std::max (1, sources), Source {});
        for (auto& s : src) s.line.assign (len, 0.0f);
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
        for (auto& s : src) s.fadePos = fadeLen;
        inPos = fadeLen;
        next = 0;
        gain = target = 0.0f;
        silent = true;
    }

    // oublie tout le son en cours (sans allouer) : avant de remettre en marche un chemin arrete
    // fadeIn : le son arrive deja en route (changement de mode) ; il entre alors en 30 ms, sinon chaque reflexion clique
    void clear (bool fadeIn = true)
    {
        inPos = fadeIn ? 0 : fadeLen;
        for (auto& s : src) std::fill (s.line.begin(), s.line.end(), 0.0f);
        clearTail();
        gain = 0.0f;
    }

    // azSofa : +90 = gauche. mix : 0..1 (0 = pas de salle)
    void setParams (float azSofa, float el, float dist, float lx, float ly, float lz, float alpha, float mix, int source = 0)
    {
        target = mix > 0.001f ? std::min (1.0f, mix) : 0.0f;
        src[(size_t) source].rq = { azSofa, el, dist, lx, ly, lz, std::max (0.01f, std::min (0.95f, alpha)) };
    }

    // ajoute la salle dans out[canal][i] ; renvoie l'energie ajoutee (somme des carres)
    double process (const float* in, float* const* out, int n) { return process (&in, out, n); }

    // in[source][i]
    double process (const float* const* in, float* const* out, int n)
    {
        const int nSrc = (int) src.size();
        if (vbap == nullptr || real.empty())
            return 0.0;
        if (target <= 0.0f && gain < 1.0e-5f)   // salle coupee : on garde seulement l'historique d'entree
        {
            gain = 0.0f;
            if (! silent)
            {
                clearTail();
                silent = true;
            }
            for (int i = 0; i < n; ++i)
            {
                const float w = inPos < fadeLen ? (float) (++inPos) / (float) fadeLen : 1.0f;
                for (int s = 0; s < nSrc; ++s) src[(size_t) s].line[wpos] = w * in[s][i];
                wpos = (wpos + 1) & mask;
            }
            return 0.0;
        }
        silent = false;
        // au plus 2 calculs par bloc, a tour de role : pas de pic de CPU quand tout le bed tourne
        for (int j = 0, builds = 0, s0 = next; j < nSrc && builds < 2; ++j)
        {
            const int k = (s0 + j) % nSrc;
            Source& s = src[(size_t) k];
            if (s.fadePos < fadeLen || ! needsBuild (s)) continue;
            const bool instant = ! s.built && nSrc == 1;
            s.cur ^= 1;
            build (s, s.sets[s.cur]);
            s.fadePos = instant ? fadeLen : 0;
            next = (k + 1) % nSrc;
            ++builds;
        }

        double energy = 0.0;
        for (int start = 0; start < n; start += kChunk)
            energy += chunk (in, out, start, std::min (kChunk, n - start));
        return energy;
    }

private:
    static constexpr int N = 16;
    int inPos = 0;   // fondu d'entree apres clear()
    static constexpr int kMaxTaps = 80;
    static constexpr int kChunk = 256;
    struct Req { float az = 0, el = 0, dist = 1, lx = 8, ly = 6, lz = 3.2f, alpha = 0.22f; };
    static constexpr int kMaxPerTap = 8;   // une face peut avoir plus de 3 haut-parleurs (plafond du 9.1.6 : 6)
    struct Tap { int delay = 0, n = 0; int ch[kMaxPerTap] = {}; float g[kMaxPerTap] = {}; };
    struct Set
    {
        Tap taps[kMaxTaps];
        int nTaps = 0, tailDelay = 0;
        float tailOut = 0.0f, g[N] = {}, p[N] = {};
        float sendGain = 0.0f;   // 0 tant que rien n'est calcule
    };
    struct Source
    {
        std::vector<float> line;
        Req rq, bl;
        Set sets[2];
        int cur = 0, fadePos = 0;
        bool built = false;
    };

    static bool oddBits (int v) { v ^= v >> 2; v ^= v >> 1; return (v & 1) != 0; }

    void clearTail()
    {
        for (int k = 0; k < N; ++k) { std::fill (fdn[k].begin(), fdn[k].end(), 0.0f); lp[k] = 0.0f; }
    }

    // dst[i] += g * w[i] * (entree retardee) ; boucles simples, vectorisees par le compilateur
    void addDelayed (const Source& q, int delay, const float* w, float g, float* dst, int n) const
    {
        size_t r = (wpos - (size_t) delay) & mask;
        for (int i = 0; i < n;)
        {
            const int m = std::min (n - i, (int) (mask + 1 - r));
            const float* x = q.line.data() + r;
            for (int j = 0; j < m; ++j)
            {
                const float v = w[i + j] * x[j];
                dst[i + j] += g * v;
            }
            i += m;
            r = 0;
        }
    }

    void render (const Source& q, const Set& s, const float* w, int n)
    {
        for (int t = 0; t < s.nTaps; ++t)
            for (int j = 0; j < s.taps[t].n; ++j)
                addDelayed (q, s.taps[t].delay, w, s.taps[t].g[j], acc[s.taps[t].ch[j]], n);
        if (s.sendGain > 0.0f)
            addDelayed (q, s.tailDelay, w, 1.0f, send, n);
    }

    double chunk (const float* const* in, float* const* out, int start, int n)
    {
        for (int c : real) std::fill (acc[c], acc[c] + n, 0.0f);
        for (int k = 0; k < N; ++k) std::fill (inject[k], inject[k] + n, 0.0f);

        for (size_t s = 0; s < src.size(); ++s)
        {
            Source& q = src[s];
            if (inPos >= fadeLen)
                for (int i = 0; i < n; ++i) q.line[(wpos + (size_t) i) & mask] = in[s][start + i];
            else
                for (int i = 0; i < n; ++i)
                    q.line[(wpos + (size_t) i) & mask] = in[s][start + i] * std::min (1.0f, (float) (inPos + i + 1) / (float) fadeLen);
            const bool fading = q.fadePos < fadeLen;
            float w[kChunk], w2[kChunk];
            for (int i = 0; i < n; ++i)
            {
                w[i] = q.fadePos < fadeLen ? (float) (++q.fadePos) / (float) fadeLen : 1.0f;
                w2[i] = 1.0f - w[i];
            }
            std::fill (send, send + n, 0.0f);
            render (q, q.sets[q.cur], w, n);
            if (fading) render (q, q.sets[q.cur ^ 1], w2, n);
            // signes orthogonaux d'une source a l'autre : les queues s'ajoutent en energie, comme dans une vraie piece
            for (int k = 0; k < N; ++k)
            {
                const float sign = (((k * 7) % 3 == 1) != oddBits ((int) s & k)) ? -1.0f : 1.0f;
                for (int i = 0; i < n; ++i) inject[k][i] += sign * send[i];
            }
        }

        inPos = std::min (fadeLen, inPos + n);

        // queue : FDN 16 lignes, matrice de Hadamard (orthogonale) ; elle ne depend que de la piece
        const Set& a = src[0].sets[src[0].cur];
        const int nReal = (int) real.size();
        double energy = 0.0;
        for (int i = 0; i < n; ++i)
        {
            gain += (target - gain) * gainCoef;
            float x[N];
            for (int k = 0; k < N; ++k)
            {
                const float y = fdn[k][(size_t) fpos[k]];
                if (k < nReal) acc[real[(size_t) k]][i] += a.tailOut * y;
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
                fdn[k][(size_t) fpos[k]] = 0.25f * (x[k] + inject[k][i]);
                if (++fpos[k] == (int) fdn[k].size()) fpos[k] = 0;
            }
            for (int c : real)
            {
                const float v = gain * acc[c][i];
                out[c][start + i] += v;
                energy += (double) v * v;
            }
        }
        wpos = (wpos + (size_t) n) & mask;
        return energy;
    }

    // memes seuils que SpatialEngine::needsBuild
    static bool needsBuild (const Source& s)
    {
        const Req &rq = s.rq, &bl = s.bl;
        if (! s.built) return true;
        float x0, y0, z0, x1, y1, z1;
        HrtfSet::unitVector (rq.az, rq.el, x0, y0, z0);
        HrtfSet::unitVector (bl.az, bl.el, x1, y1, z1);
        const float dot = std::max (-1.0f, std::min (1.0f, x0 * x1 + y0 * y1 + z0 * z1));
        const bool sameRoom = std::abs (rq.lx - bl.lx) < 0.01f * bl.lx && std::abs (rq.ly - bl.ly) < 0.01f * bl.ly
                              && std::abs (rq.lz - bl.lz) < 0.01f * bl.lz && std::abs (rq.alpha - bl.alpha) < 0.005f;
        return ! (sameRoom && std::acos (dot) * 57.29578f < 1.5f && std::abs (rq.dist - bl.dist) < 0.03f * std::max (1.0f, rq.dist));
    }

    void build (Source& source, Set& s)
    {
        const Req& rq = source.rq;
        s.sendGain = 1.0f;
        const double C = 343.0, pi = 3.14159265358979323846;
        const float L[3] = { rq.lx, rq.ly, rq.lz };
        const float lis[3] = { 0.4f * rq.lx, 0.5f * rq.ly, std::min (1.2f, 0.5f * rq.lz) };
        const float d0 = fitDistance (rq.lx, rq.ly, rq.lz, rq.az, rq.el, rq.dist);
        float u[3];
        HrtfSet::unitVector (rq.az, rq.el, u[0], u[1], u[2]);
        const float pos[3] = { lis[0] + d0 * u[0], lis[1] + d0 * u[1], lis[2] + d0 * u[2] };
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
                    v[k] = (1 - 2 * qq[k]) * pos[k] + 2.0 * m[k] * L[k] - lis[k];
                    d2 += v[k] * v[k];
                }
                if (hits == 0 || hits > 3 || s.nTaps >= kMaxTaps) continue;
                const double d = std::sqrt (d2);
                const long del = std::lround ((d - d0) / C * fs);
                if (del < 0 || (size_t) del > mask - (size_t) kChunk) continue;
                float g[16] = {};
                vbap->gains ((float) (std::atan2 (v[1], v[0]) * 180.0 / pi), (float) (std::asin (v[2] / d) * 180.0 / pi), g);
                Tap& t = s.taps[s.nTaps++];
                t.delay = (int) del;
                t.n = 0;
                const float amp = (float) (std::pow (beta, hits) / d);
                for (int c : real)
                    if (g[c] > 0.0f && t.n < kMaxPerTap) { t.ch[t.n] = c; t.g[t.n++] = amp * g[c]; }
            }

        // queue : meme depart, meme RT60 et meme energie totale que buildRoomBrir (HRTF en moins)
        const double vol = (double) L[0] * L[1] * L[2], surf = 2.0 * ((double) L[0] * L[1] + (double) L[0] * L[2] + (double) L[1] * L[2]);
        const double rt = roomRt60 (L[0], L[1], L[2], rq.alpha);
        const double tTail = 0.03 + 12.0 * vol / surf / C;
        s.tailDelay = std::min ((int) mask - kChunk, std::max (0, (int) (tTail * fs) - (int) fdn[0].size()));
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
        source.bl = rq;
        source.built = true;
    }

    const VbapRenderer* vbap = nullptr;
    double fs = 48000.0, meanLen = 1.0;
    std::vector<int> real;
    std::vector<Source> src;
    size_t mask = 0, wpos = 0;
    std::vector<float> fdn[N];
    int fpos[N] = {};
    float lp[N] = {};
    float acc[16][kChunk] = {}, inject[N][kChunk] = {}, send[kChunk] = {};
    int next = 0, fadeLen = 1;
    float gain = 0.0f, target = 0.0f, gainCoef = 0.001f;
    bool silent = true;
};

}  // namespace sawtch
