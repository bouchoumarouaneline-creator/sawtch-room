// SAWTCH - piste stereo au casque : chaque son sort de SA place (C++17 pur, sans JUCE, sans latence, sans allocation dans process).
//
//  Un son commun aux deux canaux (voix, kick, basse) rendu par DEUX directions arrive a chaque oreille en deux fois : creux vers
//  1,6 kHz et graves gonfles. Pour chaque bande on cherche donc le son dominant et sa place dans la stereo (panoramique), et on le
//  rend par UNE des cinq directions +30 +15 0 -15 -30 degres autour de l'azimut de la piste. Le reste garde ses deux cotes.
//    dominant  p = a G + b D      reste  r = b G - a D      (a, b : panoramique, a2 + b2 = 1 ; p et r sans rapport entre eux)
//    G = a p + b r,  D = b p - a r    ->    p va a sa place,  b r a gauche,  -a r a droite
//  r garde son niveau, donc la largeur du mix ; celui de p est regle pour que les oreilles recoivent l'energie du mix : la table,
//  calculee sur les HRTF, dit comment les deux cotes de r se croisent dans l'oreille.
//  Canaux sans rapport, ou son d'un seul cote : sortie identique a l'entree.
#pragma once

#include <algorithm>
#include <cmath>
#include <complex>
#include <vector>

#include "PannerCore.h"

namespace sawtch
{
class StereoCentre
{
public:
    static constexpr int kFeeds = 5, kBands = 12;
    static constexpr float kSpread = 30.0f;
    static float feedAngle (int k) { return kSpread - 15.0f * (float) k; }   // 0 : gauche, 2 : milieu, 4 : droite

    // Croisement, dans les oreilles, entre le cote gauche et le cote droit : par direction de la piste et par bande.
    static std::vector<float> table (const HrtfSet& h)
    {
        std::vector<float> out ((size_t) (kAz * kEl * kBands), 0.0f);
        if (h.empty()) return out;
        using Cf = std::complex<float>;
        constexpr int kF = 9;
        std::vector<std::vector<Cf>> seen ((size_t) h.nPoints);
        auto spec = [&] (float az, float el) -> const std::vector<Cf>&
        {
            float x, y, z; HrtfSet::unitVector (az, el, x, y, z);
            const int p = h.nearest (x, y, z);
            auto& s = seen[(size_t) p];
            if (s.empty())
                for (int b = 0; b < kBands; ++b) for (int q = 0; q < kF; ++q)
                {
                    const float f = lo (b) * std::pow (hi (b) / lo (b), ((float) q + 0.5f) / (float) kF);
                    const std::complex<double> w = std::polar (1.0, -6.283185307179586 * std::min ((double) f, 0.45 * h.fs) / h.fs);
                    for (int c = 0; c < 2; ++c)
                    {
                        const float* t = h.hrir (p, c);
                        std::complex<double> a = 0;
                        for (int i = h.nTaps; --i >= 0;) a = a * w + (double) t[i];
                        s.push_back (Cf (a));
                    }
                }
            return s;
        };
        for (int a = 0; a < kAz; ++a) for (int e = 0; e < kEl; ++e)
        {
            const float az = 15.0f * (float) a, el = 30.0f * (float) e;
            const auto &l = spec (az + kSpread, el), &r = spec (az - kSpread, el);
            for (int b = 0; b < kBands; ++b)
            {
                double pw = 1.0e-12, x = 0;
                for (size_t i = (size_t) (b * kF * 2); i < (size_t) ((b + 1) * kF * 2); ++i)
                {
                    pw += 0.5 * (std::norm (l[i]) + std::norm (r[i]));
                    x += std::real (l[i] * std::conj (r[i]));
                }
                out[(size_t) ((a * kEl + e) * kBands + b)] = (float) (x / pw);
            }
        }
        return out;
    }

    void prepare (const std::vector<float>* pairTable, double fs)
    {
        tab = pairTable;
        for (int b = 0; b < kBands - 1; ++b) lp[b] = 1.0f - std::exp (-6.2831853f * std::min (hi (b), 0.45f * (float) fs) / (float) fs);
        for (int b = 0; b < kBands; ++b)   // detection : passe-bande de deux etages
        {
            const float f = std::sqrt (lo (b) * hi (b)), w = 6.2831853f * std::min (f, 0.42f * (float) fs) / (float) fs;
            const float q = f / (hi (b) - lo (b)), al = std::sin (w) * 0.5f / (q * 0.8f), a0 = 1.0f + al;
            b0[b] = al / a0; a1[b] = -2.0f * std::cos (w) / a0; a2[b] = (1.0f - al) / a0;
        }
        avg = 1.0f - std::exp (-1.0f / (float) (fs * kAvg));
        smooth = 1.0f - std::exp (-(float) kStep / (float) (fs * kTime));
        setDirection (0.0f, 0.0f);
        reset();
    }

    void reset()
    {
        for (int b = 0; b < kBands; ++b)
        {
            ll[b] = rr[b] = lr[b] = 0.0f; on[b] = false; place[b] = 2;
            for (int k = 0; k < 2; ++k) { low[k][b] = 0.0f; for (int c = 0; c < 2; ++c) z1[k][c][b] = z2[k][c][b] = 0.0f; }
            for (int f = 0; f < kFeeds; ++f) for (int k = 0; k < 2; ++k)
            {
                now[f][k][b] = goal[f][k][b] = (f == 0 && k == 0) || (f == 4 && k == 1) ? 1.0f : 0.0f;
                step[f][k][b] = 0.0f;
            }
        }
        for (auto& u : used) u = false;
        count = 0;
    }

    // direction de la piste ; a chaque bloc
    void setDirection (float az, float el)
    {
        if (tab == nullptr || tab->size() < (size_t) (kAz * kEl * kBands)) return;
        az = std::abs (std::remainder (az, 360.0f)) / 15.0f; el = std::min (90.0f, std::abs (el)) / 30.0f;
        const int a = std::min (kAz - 2, (int) az), e = std::min (kEl - 2, (int) el);
        const float u = az - (float) a, v = el - (float) e;
        for (int b = 0; b < kBands; ++b)
        {
            auto at = [&] (int i, int j) { return (*tab)[(size_t) ((i * kEl + j) * kBands + b)]; };
            rho[b] = (1 - u) * ((1 - v) * at (a, e) + v * at (a, e + 1)) + u * ((1 - v) * at (a + 1, e) + v * at (a + 1, e + 1));
        }
    }

    // out[k][i] : ce que rend la direction feedAngle (k)
    void process (const float* l, const float* r, float* const* out, int n)
    {
        for (int i = 0; i < n; ++i)
        {
            const float x[2] = { l[i], r[i] };
            float d[2][kBands], y[2][kBands];
            for (int k = 0; k < 2; ++k)
            {
                for (int b = 0; b < kBands; ++b) d[k][b] = x[k] + 1.0e-15f;   // detection seule : pas de nombres denormalises
                for (int s = 0; s < 2; ++s)
                    for (int b = 0; b < kBands; ++b)
                    {
                        const float in = d[k][b], o = b0[b] * in + z1[k][s][b];
                        z1[k][s][b] = z2[k][s][b] - a1[b] * o;
                        z2[k][s][b] = -b0[b] * in - a2[b] * o;
                        d[k][b] = o;
                    }
                for (int b = 0; b < kBands - 1; ++b) low[k][b] += lp[b] * (x[k] - low[k][b]);
                y[k][0] = low[k][0];
                for (int b = 1; b < kBands - 1; ++b) y[k][b] = low[k][b] - low[k][b - 1];
                y[k][kBands - 1] = x[k] - low[k][kBands - 2];
            }
            for (int b = 0; b < kBands; ++b)
            {
                ll[b] += avg * (d[0][b] * d[0][b] - ll[b]);
                rr[b] += avg * (d[1][b] * d[1][b] - rr[b]);
                lr[b] += avg * (d[0][b] * d[1][b] - lr[b]);
            }
            if (count == 0) update();
            count = (count + 1) % kStep;
            for (int f = 0; f < kFeeds; ++f)
            {
                if (! used[f]) { out[f][i] = 0.0f; continue; }
                float part[4] = {};
                for (int b = 0; b < kBands; b += 4)
                    for (int j = 0; j < 4; ++j)
                    {
                        now[f][0][b + j] += step[f][0][b + j];   // rampe entre deux mises a jour : pas de marches
                        now[f][1][b + j] += step[f][1][b + j];
                        part[j] += now[f][0][b + j] * y[0][b + j] + now[f][1][b + j] * y[1][b + j];
                    }
                out[f][i] = part[0] + part[1] + part[2] + part[3];
            }
        }
    }

private:
    static constexpr int kAz = 13, kEl = 4;   // table : azimut 0..180 (pas 15), elevation 0..90 (pas 30)
    static constexpr int kStep = 32;
    static constexpr float kOn = 0.30f, kOff = 0.15f, kTime = 0.008f, kAvg = 0.15f, kStay = 0.6f;
    static float lo (int b) { static constexpr float f[kBands] = { 60, 200, 400, 700, 1000, 1400, 2000, 2800, 4000, 5600, 8000, 11000 }; return f[b]; }
    static float hi (int b) { return b < kBands - 1 ? lo (b + 1) : 16000.0f; }

    void update()
    {
        for (auto& ch : low) for (float& v : ch) if (std::abs (v) < 1.0e-20f) v = 0.0f;   // le silence reste du silence
        for (int b = 0; b < kBands; ++b)
        {
            float want[kFeeds][2] = {};
            // les bandes voisines aident a decider : un meme son garde une seule place
            float sl = 0.0f, sr = 0.0f, sx = 0.0f;
            for (int v = std::max (0, b - 1); v <= std::min (kBands - 1, b + 1); ++v)
            {
                const float g = 1.0f / (ll[v] + rr[v] + 1.0e-14f);
                sl += g * ll[v]; sr += g * rr[v]; sx += g * lr[v];
            }
            const float total = sl + sr + 1.0e-9f, both = std::max (0.0f, sx), diff = sl - sr;
            const float main = std::sqrt (4.0f * both * both + diff * diff) / total;   // part du son dominant, 0..1
            if (main > kOn) on[b] = true;
            else if (main < kOff) on[b] = false;
            if (on[b])
            {
                const float phi = 0.5f * std::atan2 (2.0f * both, diff), a = std::cos (phi), g = std::sin (phi);
                const float angle = 57.29578f * std::atan (0.57735027f * (a - g) / (a + g));   // loi des tangentes
                const float where = (kSpread - angle) / 15.0f;
                if (std::abs (where - (float) place[b]) > kStay) place[b] = std::max (0, std::min (kFeeds - 1, (int) std::lround (where)));
                const int k = place[b];
                const float rest = 0.5f * (1.0f - main), p = std::sqrt (std::max (0.0f, 1.0f - rest * (1.0f - 2.0f * a * g * rho[b])) / (1.0f - rest));
                want[k][0] += p * a;       want[k][1] += p * g;
                want[0][0] += g * g;       want[0][1] -= g * a;
                want[4][0] -= a * g;       want[4][1] += a * a;
            }
            else
                want[0][0] = want[4][1] = 1.0f / std::sqrt (std::max (0.5f, 1.0f + 2.0f * both / total * rho[b]));
            for (int f = 0; f < kFeeds; ++f) for (int c = 0; c < 2; ++c)
            {
                float& v = goal[f][c][b];
                v += smooth * (want[f][c] - v);
                if (std::abs (v - want[f][c]) < 1.0e-4f) v = want[f][c];
                step[f][c][b] = (v - now[f][c][b]) / (float) kStep;
            }
        }
        for (int f = 0; f < kFeeds; ++f)   // direction vide : exactement zero, elle ne coute rien
        {
            bool any = false;
            for (int c = 0; c < 2; ++c) for (int b = 0; b < kBands; ++b) any = any || goal[f][c][b] != 0.0f || std::abs (now[f][c][b]) > 1.0e-5f;
            if (used[f] && ! any)
                for (int c = 0; c < 2; ++c) for (int b = 0; b < kBands; ++b) now[f][c][b] = step[f][c][b] = 0.0f;
            used[f] = any;
        }
    }

    const std::vector<float>* tab = nullptr;
    float lp[kBands] = {}, low[2][kBands] = {}, b0[kBands] = {}, a1[kBands] = {}, a2[kBands] = {}, rho[kBands] = {};
    float z1[2][2][kBands] = {}, z2[2][2][kBands] = {}, ll[kBands] = {}, rr[kBands] = {}, lr[kBands] = {};
    float now[kFeeds][2][kBands] = {}, goal[kFeeds][2][kBands] = {}, step[kFeeds][2][kBands] = {};
    float avg = 0.001f, smooth = 0.1f;
    int count = 0, place[kBands] = {};
    bool on[kBands] = {}, used[kFeeds] = {};
};
}  // namespace sawtch
