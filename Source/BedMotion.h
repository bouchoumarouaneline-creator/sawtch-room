// SAWTCH ROOM - mode BED du Panner (C++17 pur, sans JUCE)
//
//  Tout le bed bouge d'un bloc, comme s'il etait pose sur un plateau autour de l'auditeur :
//   - azimut : chaque canal tourne du meme angle       - elevation : chaque canal monte du meme angle (90 max)
//   - distance : meme gain et meme absorption de l'air  - salle : chaque canal entre depuis SA position
//  Le LFE ne tourne pas et n'entre pas dans la salle ; il suit seulement la distance.
//  Reglages neutres (0, 0, 1 m, 0 %) : sortie haut-parleurs identique a l'entree, au bit pres.
//
//  Sortie haut-parleurs (meme format, ou un autre : BedMap ; VBAP, sans latence) ou stereo (binaural direct, latence kLatency).
#pragma once

#include <algorithm>
#include <cmath>
#include <vector>

#include "BedCore.h"
#include "RoomCore.h"
#include "SpeakerRoom.h"

namespace sawtch
{

// Bed dans un autre format que la sortie (piste 5.1 vers un bus 7.1.4, par exemple).
// surroundsAtRear : Ls/Rs d'un 5.1 sur les haut-parleurs arriere (projet d'avant) au lieu de leur vraie place, 110 deg.
struct BedMap
{
    static constexpr int kMax = 16;
    float g[kMax][kMax] = {};              // [canal d'entree][canal de sortie], reglages neutres
    std::vector<SpeakerDef> from;          // place de chaque canal d'entree, ramenee a ce que la sortie sait jouer

    void setSame (const std::vector<SpeakerDef>& layout)
    {
        *this = BedMap();
        from = layout;
        for (int c = 0; c < std::min (kMax, (int) layout.size()); ++c) g[c][c] = 1.0f;
    }

    void set (const std::vector<SpeakerDef>& in, const VbapRenderer& out, bool surroundsAtRear)
    {
        *this = BedMap();
        from = in;
        const auto& spk = out.layout();
        const int nOut = std::min (kMax, (int) spk.size());
        float lo = 1000.0f, hi = 0.0f, widest = 0.0f;   // surrounds de la sortie (cotes et arriere)
        float topLo = 1000.0f, topHi = 0.0f;                  // et ses paires au plafond
        bool top = false, rear = false;
        for (auto& d : spk)
        {
            const float a = std::abs (d.az);
            top = top || d.el > 30.0f;
            if (! d.lfe && d.el > 30.0f && d.el < 89.0f && a > 1.0f && a < 179.0f) { topLo = std::min (topLo, a); topHi = std::max (topHi, a); }
            if (d.lfe || d.el > 30.0f) continue;
            if (a < 179.0f) widest = std::max (widest, a);
            if (a >= 90.0f && a < 179.0f) { lo = std::min (lo, a); hi = std::max (hi, a); }
            rear = rear || std::abs (a - 135.0f) < 0.5f;
        }
        for (int s = 0; s < std::min (kMax, (int) in.size()); ++s)
        {
            auto& d = from[(size_t) s];
            if (d.lfe)   // LFE vers LFE ; sans LFE en sortie il n'est pas joue (comme une reduction standard)
            {
                for (int c = 0; c < nOut; ++c) if (spk[(size_t) c].lfe) { g[s][c] = 1.0f; break; }
                continue;
            }
            float a = std::abs (d.az);
            const bool high = d.el > 30.0f;
            if (high && top)
            {
                if (topHi > 0.0f && a > 1.0f && a < 179.0f && d.el < 89.0f)   // 7.1.4 vers 7.1.2 : la paire du plafond la plus proche
                    d.az = (d.az < 0.0f ? -1.0f : 1.0f) * std::max (topLo, std::min (topHi, a));
            }
            else if (a < 179.0f)
            {
                if (hi <= 0.0f) a = std::min (a, widest);                             // pas de surround : au plus large
                else if (a >= 90.0f && ! high) a = std::max (lo, std::min (hi, a));   // cote ou arriere : le surround le plus proche
                else a = std::min (a, hi);
                if (surroundsAtRear && rear && ! high && std::abs (std::abs (d.az) - 110.0f) < 0.5f) a = 135.0f;
                d.az = d.az < 0.0f ? -a : a;
            }
            int own = -1;
            for (int c = 0; c < nOut && own < 0; ++c)
                if (! spk[(size_t) c].lfe && std::abs (spk[(size_t) c].az - d.az) < 0.01f && std::abs (spk[(size_t) c].el - d.el) < 0.01f) own = c;
            if (own >= 0) g[s][own] = 1.0f;       // le meme haut-parleur existe : au bit pres
            else out.gains (d.az, d.el, g[s]);
        }
    }
};

class BedMotion
{
public:
    static constexpr int kMax = 16;
    BedMotion() { std::fill (busGain, busGain + kMax, 1.0f); std::fill (busTarget, busTarget + kMax, 1.0f); }
    struct Levels { double in = 0, left = 0, right = 0, room = 0; };

    // hrtf == nullptr : sortie haut-parleurs ; sinon sortie stereo. Alloue : hors du thread audio.
    // output : format de sortie s'il n'est pas celui de l'entree (haut-parleurs seulement)
    void prepare (const std::vector<SpeakerDef>& layout, const HrtfSet* hrtf, double sampleRate, int maxBlockSize, int latency,
                  const std::vector<SpeakerDef>* output = nullptr, bool surroundsAtRear = false)
    {
        if (output != nullptr && hrtf == nullptr)
        {
            VbapRenderer v;
            v.setLayout (*output);
            map.set (layout, v, surroundsAtRear);
        }
        else map.setSame (layout);
        spk = map.from;
        outSpk = output != nullptr && hrtf == nullptr ? *output : spk;
        nCh = std::min (kMax, (int) spk.size());
        fs = sampleRate;
        maxBlock = std::max (1, maxBlockSize);
        binaural = hrtf != nullptr;
        hasTop = false;
        dirSrc.clear();
        for (int c = 0; c < nCh; ++c)
            if (! spk[(size_t) c].lfe) dirSrc.push_back (c);
        for (auto& d : outSpk) hasTop = hasTop || d.el > 30.0f;

        // en binaural la salle est jouee sur 12 haut-parleurs virtuels (7.1.4), quel que soit le bed
        vbap.setLayout (binaural ? presetLayout (12) : outSpk);
        nBus = vbap.numChannels();
        room.prepare (&vbap, fs, (int) dirSrc.size());
        wetBuf.assign ((size_t) (nBus * maxBlock), 0.0f);
        dryBuf.assign ((size_t) (nCh * maxBlock), 0.0f);
        if (binaural)
        {
            direct.prepare (hrtf, fs, maxBlock, spk);
            roomRig.prepare (hrtf, fs, maxBlock, vbap.layout(), false);   // la salle est deja diffuse
            for (auto* v : { &dL, &dR, &rL, &rR })
                v->assign ((size_t) maxBlock, 0.0f);
            delayL.prepare (latency);
            delayR.prepare (latency);
        }
        lat = latency;
        restart (false);
    }

    // repart sans aucun son ancien (sans allouer) : quand le mode BED est reactive
    // fadeIn : la musique joue deja (changement de mode)
    void restart (bool fadeIn = true)
    {
        room.clear (fadeIn);
        first = true;
        air = 20000.0f;
        rigHold = 0;
        std::fill (lp, lp + kMax, 0.0f);
        if (binaural)
        {
            direct.reset();
            roomRig.reset();
            for (int i = 0; i < lat; ++i) { delayL.process (0.0f); delayR.process (0.0f); }
        }
    }

    // roomOnly : le son direct (LFE compris) est coupe, il ne reste que la salle (retour d'effet sur une voie FX)
    // azSofa : + = gauche. stereoMix : sortie stereo simple (sans HRTF ni salle), binaural seulement
    void setParams (float azSofa, float elevation, float distance, float lx, float ly, float lz, float alpha, float mix, bool stereoMix, bool roomOnly = false)
    {
        dryTarget = roomOnly ? 0.0f : 1.0f;
        rot = azSofa;
        lift = binaural || hasTop ? elevation : 0.0f;   // 5.1 / 7.1 : pas de haut-parleur en hauteur
        dist = std::abs (distance - 1.0f) < 0.004f ? 1.0f : std::max (0.25f, distance);   // 1.00 m affiche = gain 1 exact
        stTarget = binaural && stereoMix ? 1.0f : 0.0f;
        for (size_t k = 0; k < dirSrc.size(); ++k)
        {
            const auto& s = spk[(size_t) dirSrc[k]];
            room.setParams (s.az + rot, raised (s.el), dist, lx, ly, lz, alpha, mix, (int) k);
        }
    }

    // absorption de l'air (DistanceLaw::air)
    void setAir (float amount) { airAmount = amount; direct.setAir (amount); }

    // haut-parleurs qui recoivent la salle (sortie haut-parleurs) : centre (dialogue) et plafond peuvent en etre exclus
    void setRoomSpeakers (bool centre, bool ceiling)
    {
        for (int c = 0; c < std::min (kMax, (int) outSpk.size()); ++c)
        {
            const auto& d = outSpk[(size_t) c];
            const bool isTop = d.el > 30.0f, isCentre = ! isTop && std::abs (d.az) < 0.5f;
            busTarget[c] = (isTop && ! ceiling) || (isCentre && ! centre) ? 0.0f : 1.0f;
        }
    }

    // ch[canal][i], n <= maxBlock. Haut-parleurs : remplace les canaux (autant que le plus grand des deux formats). Stereo : ecrit ch[0] et ch[1].
    Levels process (float* const* ch, int n)
    {
        Levels lv;
        const float* in[kMax] = {};
        for (int c = 0; c < nCh; ++c)
        {
            float* d = &dryBuf[(size_t) (c * maxBlock)];
            for (int i = 0; i < n; ++i)
            {
                d[i] = ch[c][i];
                lv.in += (double) d[i] * d[i] / std::max (1, nCh - 1);
            }
            in[c] = d;
        }

        float* bus[kMax] = {};
        for (int c = 0; c < nBus; ++c)
        {
            bus[c] = &wetBuf[(size_t) (c * maxBlock)];
            std::fill (bus[c], bus[c] + n, 0.0f);
        }
        const float* roomIn[kMax] = {};
        for (size_t k = 0; k < dirSrc.size(); ++k) roomIn[k] = in[dirSrc[k]];
        lv.room = room.process (roomIn, bus, n);

        smooth = first ? 1.0f : 1.0f - std::exp (-(float) n / (float) (fs * 0.02));
        if (binaural) stereoOut (ch, in, bus, n, lv);
        else speakerOut (ch, in, bus, n, lv);
        first = false;
        return lv;
    }

private:
    float raised (float el) const { return std::max (-90.0f, std::min (90.0f, el + lift)); }

    // approche exponentielle qui finit exactement sur la cible
    float approach (float cur, float target) const
    {
        const float v = cur + smooth * (target - cur);
        return first || std::abs (target - v) < 1.0e-5f ? target : v;
    }

    void speakerOut (float* const* ch, const float* const* in, float* const* bus, int n, Levels& lv)
    {
        const bool still = std::abs (rot) < 0.005f && std::abs (lift) < 0.005f;
        const float g = dryTarget / dist;

        // absorption de l'air, sur une copie (memes lois que l'objet)
        const float cut = DistanceLaw::cutoff (dist, airAmount);
        air = first ? cut : air + smooth * (cut - air);
        const float k = air < 17000.0f ? std::exp (-6.2831853f * air / (float) fs) : 0.0f;

        for (int c = 0; c < nBus; ++c) std::fill (ch[c], ch[c] + n, 0.0f);
        for (int s = 0; s < nCh; ++s)
        {
            float tgt[kMax] = {};
            const auto& d = spk[(size_t) s];
            if (d.lfe || still) std::copy (map.g[s], map.g[s] + kMax, tgt);
            else vbap.gains (d.az + rot, raised (d.el), tgt);

            float* x = &dryBuf[(size_t) (s * maxBlock)];
            if (k > 0.0f && ! d.lfe)
                for (int i = 0; i < n; ++i) x[i] = lp[s] = (1.0f - k) * x[i] + k * lp[s];
            else
                lp[s] = n > 0 ? x[n - 1] : 0.0f;

            for (int c = 0; c < nBus; ++c)
            {
                const float to = approach (gains[s][c], tgt[c] * g), from = first ? to : gains[s][c];
                gains[s][c] = to;
                if (from == 0.0f && to == 0.0f) continue;
                const float step = (to - from) / (float) n;
                for (int i = 0; i < n; ++i) ch[c][i] += (from + step * (float) (i + 1)) * in[s][i];
            }
        }
        for (int c = 0; c < nBus; ++c)
        {
            double e = 0.0;
            const float b1 = approach (busGain[c], busTarget[c]), b0 = first ? b1 : busGain[c];
            busGain[c] = b1;
            if (b0 != 1.0f || b1 != 1.0f)
                for (int i = 0; i < n; ++i) bus[c][i] *= b0 + (b1 - b0) * ((float) (i + 1) / (float) n);
            for (int i = 0; i < n; ++i)
            {
                ch[c][i] += bus[c][i];
                e += (double) ch[c][i] * ch[c][i];
            }
            if (outSpk[(size_t) c].az >= 0.0f) lv.left += e;
            if (outSpk[(size_t) c].az <= 0.0f) lv.right += e;
        }
    }

    void stereoOut (float* const* ch, const float* const* in, float* const* bus, int n, Levels& lv)
    {
        // son direct : chaque canal a sa vraie direction (pas de haut-parleur virtuel intermediaire)
        for (int s = 0; s < nCh; ++s)
        {
            const auto& d = spk[(size_t) s];
            float gl = BedBinaural::kLfeGain / dist, gr = gl;
            if (! d.lfe)
            {
                direct.setDirection (s, d.az + rot, raised (d.el), dist);
                foldDown (d.az + rot, raised (d.el), gl, gr);
                gl /= dist;
                gr /= dist;
            }
            foldL[s][0] = first ? gl : foldL[s][1];
            foldR[s][0] = first ? gr : foldR[s][1];
            foldL[s][1] = approach (foldL[s][1], gl);
            foldR[s][1] = approach (foldR[s][1], gr);
        }
        // le LFE n'a pas de HRTF : on lui applique ici le gain de distance
        const float lfeTo = approach (lfeGain, 1.0f / dist), lfeFrom = first ? lfeTo : lfeGain;
        lfeGain = lfeTo;
        const float* src[kMax];
        for (int s = 0; s < nCh; ++s) src[s] = in[s];

        const float st0 = first ? stTarget : stMix;
        const float maxStep = (float) n / (float) (fs * 0.03);
        const float st1 = first ? stTarget : st0 + std::max (-maxStep, std::min (maxStep, stTarget - st0));
        stMix = st1;

        std::vector<float> &sl = rL, &sr = rR;   // d'abord la version stereo simple
        std::fill (sl.begin(), sl.begin() + n, 0.0f);
        std::fill (sr.begin(), sr.begin() + n, 0.0f);
        if (st0 > 0.0f || st1 > 0.0f)
            for (int s = 0; s < nCh; ++s)
                for (int i = 0; i < n; ++i)
                {
                    const float t = (float) (i + 1) / (float) n;
                    sl[(size_t) i] += (foldL[s][0] + t * (foldL[s][1] - foldL[s][0])) * in[s][i];
                    sr[(size_t) i] += (foldR[s][0] + t * (foldR[s][1] - foldR[s][0])) * in[s][i];
                }
        for (int s = 0; s < nCh; ++s)
            if (spk[(size_t) s].lfe)
            {
                float* x = &dryBuf[(size_t) (s * maxBlock)];
                for (int i = 0; i < n; ++i) x[i] *= lfeFrom + (lfeTo - lfeFrom) * ((float) (i + 1) / (float) n);
            }
        direct.process (src, dL.data(), dR.data(), n);

        const float dryTo = approach (dryGain, dryTarget), dryFrom = first ? dryTo : dryGain;
        dryGain = dryTo;
        for (int i = 0; i < n; ++i)
        {
            const float t = (float) (i + 1) / (float) n, w = st0 + (st1 - st0) * t, d = dryFrom + (dryTo - dryFrom) * t;
            dL[(size_t) i] = d * ((1.0f - w) * dL[(size_t) i] + w * sl[(size_t) i]);
            dR[(size_t) i] = d * ((1.0f - w) * dR[(size_t) i] + w * sr[(size_t) i]);
        }

        // salle : seulement tant qu'elle sonne (plus l'historique des HRTF)
        if (lv.room > 0.0) rigHold = 4096;
        if (rigHold > 0)
        {
            rigHold -= n;
            roomRig.process (bus, rL.data(), rR.data(), n);
            for (int i = 0; i < n; ++i)
            {
                const float w = 1.0f - (st0 + (st1 - st0) * ((float) (i + 1) / (float) n));
                dL[(size_t) i] += w * rL[(size_t) i];
                dR[(size_t) i] += w * rR[(size_t) i];
            }
        }
        for (int i = 0; i < n; ++i)
        {
            const float l = ch[0][i] = delayL.process (dL[(size_t) i]);
            const float r = ch[1][i] = delayR.process (dR[(size_t) i]);
            lv.left += (double) l * l;
            lv.right += (double) r * r;
        }
    }

    // reduction stereo classique : avant gauche/droite pleins, centre et arrieres a -3 dB
    static void foldDown (float az, float el, float& gl, float& gr)
    {
        const float r = 0.017453293f, x = std::sin (az * r) * std::cos (el * r), front = std::cos (az * r) * std::cos (el * r);
        const float p = std::max (-1.0f, std::min (1.0f, x / 0.5f));                                   // + = gauche ; 30 deg = plein
        const float a = 0.7071f + 0.2929f * std::max (0.0f, std::min (1.0f, front / 0.866f));   // devant 1, cote/arriere 0.707
        const float th = (1.0f - p) * 0.78539816f;
        gl = a * std::cos (th);
        gr = a * std::sin (th);
    }

    std::vector<SpeakerDef> spk, outSpk;   // entree, sortie
    BedMap map;
    std::vector<int> dirSrc;   // canaux qui ont une direction (tous sauf le LFE)
    VbapRenderer vbap;
    SpeakerRoom room;
    BedBinaural direct, roomRig;
    Delay delayL, delayR;
    std::vector<float> dryBuf, wetBuf, dL, dR, rL, rR;
    double fs = 48000.0;
    int nCh = 0, nBus = 0, maxBlock = 512, lat = 0, rigHold = 0;
    bool binaural = false, hasTop = false, first = true;
    float rot = 0.0f, lift = 0.0f, dist = 1.0f, smooth = 1.0f, dryTarget = 1.0f, dryGain = 1.0f;
    float gains[kMax][kMax] = {}, lp[kMax] = {}, air = 20000.0f, airAmount = 0.35f;
    float busGain[kMax], busTarget[kMax];   // part de la salle envoyee a chaque haut-parleur
    float foldL[kMax][2] = {}, foldR[kMax][2] = {}, lfeGain = 1.0f, stTarget = 0.0f, stMix = 0.0f;
};

}  // namespace sawtch
