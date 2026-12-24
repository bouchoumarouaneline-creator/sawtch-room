// SAWTCH ROOM - multicanal (C++17 pur, sans JUCE)
//
//   VbapRenderer : un objet (azimut, elevation) -> gains sur les haut-parleurs d'un layout (5.1, 7.1, 7.1.4...)
//   BedBinaural  : N canaux d'un "bed" (7.1.4...) -> stereo binaural, chaque canal = un haut-parleur virtuel (HRTF)
//
//  Convention d'angles = celle du HrtfSet (SOFA) : azimut +90 = gauche, 0 = devant ; elevation +90 = au-dessus.
#pragma once

#include <algorithm>
#include <cmath>
#include <vector>

#include "PannerCore.h"
#include "StereoCentre.h"

namespace sawtch
{

struct SpeakerDef
{
    float az = 0.0f;
    float el = 0.0f;
    bool lfe = false;
};

// Layouts standard, dans l'ordre des canaux de JUCE / VST3 (L R C LFE Ls Rs ... puis hauteurs)
inline std::vector<SpeakerDef> presetLayout (int channels)
{
    const SpeakerDef L { 30, 0, false }, R { -30, 0, false }, C { 0, 0, false }, LFE { 0, 0, true };
    switch (channels)
    {
        case 2: return { L, R };
        case 3: return { L, R, C };
        case 6:  // 5.1 : L R C LFE Ls Rs
            return { L, R, C, LFE, { 110, 0, false }, { -110, 0, false } };
        case 8:  // 7.1 : L R C LFE Lss Rss Lsr Rsr
            return { L, R, C, LFE, { 90, 0, false }, { -90, 0, false }, { 135, 0, false }, { -135, 0, false } };
        case 10:  // 7.1.2 : ... + Ltm Rtm
            return { L, R, C, LFE, { 90, 0, false }, { -90, 0, false }, { 135, 0, false }, { -135, 0, false },
                     { 90, 45, false }, { -90, 45, false } };
        case 12:  // 7.1.4 : ... + Tfl Tfr Trl Trr
            return { L, R, C, LFE, { 90, 0, false }, { -90, 0, false }, { 135, 0, false }, { -135, 0, false },
                     { 45, 45, false }, { -45, 45, false }, { 135, 45, false }, { -135, 45, false } };
        default: break;
    }
    return {};
}

// ----------------------------------------------------------------------------------------------
// VBAP 3D (Pulkki) : on cherche le triplet de haut-parleurs qui entoure la direction demandee.
// Deux haut-parleurs "imaginaires" (zenith, nadir) ferment la sphere si le layout n'a pas de hauteur ;
// leur energie est redistribuee sur les vrais haut-parleurs.
// Une face a plus de 3 haut-parleurs (plafond du 7.1.4, mur arriere...) est decoupee depuis son centre, et le gain du
// centre est partage egalement entre eux : aucune diagonale n'est privilegiee, gauche et droite restent equilibrees.
// ----------------------------------------------------------------------------------------------
class VbapRenderer
{
public:
    void setLayout (const std::vector<SpeakerDef>& spk)
    {
        spks = spk;
        vecs.clear();
        real.clear();
        for (size_t i = 0; i < spks.size(); ++i)
        {
            if (spks[i].lfe) continue;
            Vec v;
            HrtfSet::unitVector (spks[i].az, spks[i].el, v.x, v.y, v.z);
            vecs.push_back (v);
            real.push_back ((int) i);
        }
        nReal = (int) vecs.size();
        bool hasTop = false, hasBottom = false;
        for (auto& s : spks)
        {
            if (s.lfe) continue;
            hasTop = hasTop || s.el > 30.0f;
            hasBottom = hasBottom || s.el < -30.0f;
        }
        if (! hasTop) vecs.push_back ({ 0.0f, 0.0f, 1.0f });
        if (! hasBottom) vecs.push_back ({ 0.0f, 0.0f, -1.0f });

        tris.clear();
        faces.clear();
        nPoints = (int) vecs.size();
        const int n = nPoints;
        for (int a = 0; a < n; ++a)
            for (int b = a + 1; b < n; ++b)
                for (int c = b + 1; c < n; ++c)
                {
                    // seules les faces de l'enveloppe convexe sont valides (triangulation sans recouvrement)
                    const Vec p = vecs[(size_t) a], u = minus (vecs[(size_t) b], p), w = minus (vecs[(size_t) c], p);
                    Vec nrm { u.y * w.z - u.z * w.y, u.z * w.x - u.x * w.z, u.x * w.y - u.y * w.x };
                    const float len = std::sqrt (dot (nrm, nrm));
                    if (len < 1.0e-6f) continue;
                    bool pos = false, neg = false;
                    std::vector<int> face;   // tous les points de ce plan, dans l'ordre des canaux
                    for (int k = 0; k < n; ++k)
                    {
                        const float dk = k == a || k == b || k == c ? 0.0f : dot (nrm, minus (vecs[(size_t) k], p)) / len;
                        if (dk > 1.0e-4f) pos = true;
                        else if (dk < -1.0e-4f) neg = true;
                        else face.push_back (k);
                    }
                    if (pos && neg) continue;
                    if (face.size() == 3) addTriangle (a, b, c, 1.0e-3f);
                    else if (face[0] == a && face[1] == b && face[2] == c) addFace (face, u, nrm);   // une seule fois par face
                }
    }

    int numChannels() const { return (int) spks.size(); }
    const std::vector<SpeakerDef>& layout() const { return spks; }

    // gains[numChannels()] (canal LFE = 0), puissance totale = 1
    void gains (float azDeg, float elDeg, float* out) const
    {
        for (size_t i = 0; i < spks.size(); ++i) out[i] = 0.0f;
        if (nReal == 0) return;
        Vec s;
        HrtfSet::unitVector (azDeg, elDeg, s.x, s.y, s.z);

        float best = -1.0e9f, bestMax = -1.0e9f;
        float bg[3] = { 0, 0, 0 };
        int bi[3] = { 0, 0, 0 };
        for (auto& t : tris)
        {
            // g = s * inverse([p;q;r])
            const float g0 = s.x * t.m[0] + s.y * t.m[3] + s.z * t.m[6];
            const float g1 = s.x * t.m[1] + s.y * t.m[4] + s.z * t.m[7];
            const float g2 = s.x * t.m[2] + s.y * t.m[5] + s.z * t.m[8];
            const float mn = std::min ({ g0, g1, g2 });
            const float mx = std::max ({ g0, g1, g2 });
            // egalite (direction sur une arete ou un haut-parleur) : on prefere le triplet le plus "concentre"
            if (mn > best + 1.0e-4f || (mn > best - 1.0e-4f && mx > bestMax))
            {
                best = std::max (best, mn);
                bestMax = mx;
                bg[0] = g0; bg[1] = g1; bg[2] = g2;
                bi[0] = t.i[0]; bi[1] = t.i[1]; bi[2] = t.i[2];
            }
        }
        // on ne garde que les vrais haut-parleurs, puis on renormalise en puissance
        float sum2 = 0.0f;
        for (int k = 0; k < 3; ++k)
        {
            const float g = std::max (0.0f, bg[k]);
            if (bi[k] < nReal) out[real[(size_t) bi[k]]] += g;
            else if (bi[k] >= nPoints)  // centre d'une face : part egale pour chacun de ses haut-parleurs
            {
                const auto& face = faces[(size_t) (bi[k] - nPoints)];
                for (int m : face)
                    if (m < nReal) out[real[(size_t) m]] += g / (float) face.size();
            }
        }
        for (size_t i = 0; i < spks.size(); ++i) sum2 += out[i] * out[i];
        if (sum2 < 1.0e-12f)  // pile au-dessus sans haut-parleur au plafond (5.1, 7.1) : part egale pour tous les plus proches
        {
            float bestDot = -2.0f;
            for (int k = 0; k < nReal; ++k) bestDot = std::max (bestDot, dot (s, vecs[(size_t) k]));
            for (int k = 0; k < nReal; ++k)
                if (dot (s, vecs[(size_t) k]) > bestDot - 1.0e-3f) { out[real[(size_t) k]] = 1.0f; sum2 += 1.0f; }
        }
        const float norm = 1.0f / std::sqrt (sum2);
        for (size_t i = 0; i < spks.size(); ++i) out[i] *= norm;
    }

private:
    struct Vec { float x = 0, y = 0, z = 0; };
    struct Tri { int i[3]; float m[9]; };

    static Vec minus (const Vec& a, const Vec& b) { return { a.x - b.x, a.y - b.y, a.z - b.z }; }
    static float dot (const Vec& a, const Vec& b) { return a.x * b.x + a.y * b.y + a.z * b.z; }

    void addTriangle (int a, int b, int c, float minDet)
    {
        const Vec &p = vecs[(size_t) a], &q = vecs[(size_t) b], &r = vecs[(size_t) c];
        // inverse de la matrice [p;q;r]
        const float det = p.x * (q.y * r.z - q.z * r.y) - p.y * (q.x * r.z - q.z * r.x) + p.z * (q.x * r.y - q.y * r.x);
        if (std::abs (det) < minDet) return;
        const float d = 1.0f / det;
        Tri t;
        t.i[0] = a; t.i[1] = b; t.i[2] = c;
        t.m[0] = (q.y * r.z - q.z * r.y) * d;  t.m[1] = (p.z * r.y - p.y * r.z) * d;  t.m[2] = (p.y * q.z - p.z * q.y) * d;
        t.m[3] = (q.z * r.x - q.x * r.z) * d;  t.m[4] = (p.x * r.z - p.z * r.x) * d;  t.m[5] = (p.z * q.x - p.x * q.z) * d;
        t.m[6] = (q.x * r.y - q.y * r.x) * d;  t.m[7] = (p.y * r.x - p.x * r.y) * d;  t.m[8] = (p.x * q.y - p.y * q.x) * d;
        tris.push_back (t);
    }

    // face plane a plus de 3 points : un triangle par cote, tous relies au centre
    void addFace (const std::vector<int>& face, const Vec& side, const Vec& normal)
    {
        Vec m;
        for (int k : face)
        {
            m.x += vecs[(size_t) k].x / (float) face.size();
            m.y += vecs[(size_t) k].y / (float) face.size();
            m.z += vecs[(size_t) k].z / (float) face.size();
        }
        const int centre = (int) vecs.size();
        vecs.push_back (m);
        faces.push_back (face);

        const Vec e2 { normal.y * side.z - normal.z * side.y, normal.z * side.x - normal.x * side.z, normal.x * side.y - normal.y * side.x };
        const float l1 = std::sqrt (dot (side, side)), l2 = std::sqrt (dot (e2, e2));
        auto turn = [&] (int k)
        {
            const Vec v = minus (vecs[(size_t) k], m);
            return std::atan2 (dot (v, e2) / l2, dot (v, side) / l1);
        };
        std::vector<int> ring = face;
        std::sort (ring.begin(), ring.end(), [&] (int x, int y) { return turn (x) < turn (y); });
        for (size_t k = 0; k < ring.size(); ++k)
            addTriangle (ring[k], ring[(k + 1) % ring.size()], centre, 1.0e-5f);
    }

    std::vector<SpeakerDef> spks;
    std::vector<Vec> vecs;     // vrais haut-parleurs (hors LFE), puis imaginaires, puis centres des faces
    std::vector<std::vector<int>> faces;   // points de chaque face qui a un centre
    std::vector<int> real;     // index de canal de chaque vrai haut-parleur
    std::vector<Tri> tris;
    int nReal = 0, nPoints = 0;   // nPoints = vrais + imaginaires
};

// ----------------------------------------------------------------------------------------------
// Bed -> binaural : chaque canal est un haut-parleur virtuel place avec la HRTF. Le LFE va au centre.
// ----------------------------------------------------------------------------------------------
class BedBinaural
{
public:
    static constexpr float kLfeGain = 0.35f;

    void prepare (const HrtfSet* hrtf, double sampleRate, int maxBlockSize, const std::vector<SpeakerDef>& spk, bool splitCentre = true)
    {
        spks = spk;
        maxBlock = std::max (1, maxBlockSize);
        panners.clear();
        panners.resize (spks.size());
        for (size_t i = 0; i < spks.size(); ++i)
        {
            if (spks[i].lfe) continue;
            panners[i].prepare (hrtf, sampleRate, maxBlock);
            panners[i].setTarget (spks[i].az, spks[i].el, 1.0f);
        }
        tmpL.assign ((size_t) maxBlock, 0.0f);
        tmpR.assign ((size_t) maxBlock, 0.0f);
        // L, R, C : chaque son commun a L et R sort d'une seule direction, sa place entre L et R (HRTF au timbre naturel)
        centre = StereoCentre();
        split = splitCentre && ! hrtf->pair.empty() && isFront (spk);
        if (split)
        {
            centre.prepare (&hrtf->pair, sampleRate);
            for (auto& v : front) v.assign ((size_t) maxBlock, 0.0f);
            for (int k = 0; k < 2; ++k)
            {
                inner[k].prepare (hrtf, sampleRate, maxBlock);
                inner[k].setTarget (innerAngle (k), 0.0f, 1.0f);
            }
        }
    }

    static bool isFront (const std::vector<SpeakerDef>& s)
    {
        if (s.size() < 3) return false;
        const float az[3] = { StereoCentre::kSpread, -StereoCentre::kSpread, 0.0f };
        for (size_t i = 0; i < 3; ++i)
            if (s[i].lfe || std::abs (s[i].az - az[i]) > 0.5f || std::abs (s[i].el) > 0.5f) return false;
        return true;
    }

    void reset()
    {
        for (auto& p : panners) p.reset();
        if (split) for (auto& p : inner) p.reset();
        centre.reset();
    }

    void setAir (float amount) { for (auto& p : panners) p.setAir (amount); for (auto& p : inner) p.setAir (amount); }

    // deplace un haut-parleur virtuel (lisse par le panneur) ; sans effet sur le LFE
    void setDirection (int channel, float az, float el, float dist)
    {
        if (! spks[(size_t) channel].lfe) panners[(size_t) channel].setTarget (az, el, dist);
        if (split && channel == 2)
        {
            centre.setDirection (az, el);
            for (int k = 0; k < 2; ++k) inner[k].setTarget (az + innerAngle (k), el, dist);
        }
    }

    // in[canal][i] ; sortie stereo
    void process (const float* const* in, float* outL, float* outR, int n)
    {
        int done = 0;
        while (done < n)
        {
            const int m = std::min (maxBlock, n - done);
            for (int i = 0; i < m; ++i) outL[done + i] = outR[done + i] = 0.0f;
            if (split)
            {
                float* f[StereoCentre::kFeeds];
                for (int k = 0; k < StereoCentre::kFeeds; ++k) f[k] = front[k].data();
                centre.process (in[0] + done, in[1] + done, f, m);
                for (int i = 0; i < m; ++i) f[2][i] += in[2][done + i];
                for (int k = 0; k < 2; ++k)
                {
                    inner[k].process (f[1 + 2 * k], tmpL.data(), tmpR.data(), m);
                    for (int i = 0; i < m; ++i) { outL[done + i] += tmpL[(size_t) i]; outR[done + i] += tmpR[(size_t) i]; }
                }
            }
            for (size_t c = 0; c < spks.size(); ++c)
            {
                if (spks[c].lfe)
                {
                    for (int i = 0; i < m; ++i)
                    {
                        const float v = kLfeGain * in[c][done + i];
                        outL[done + i] += v;
                        outR[done + i] += v;
                    }
                    continue;
                }
                panners[c].process (split && c < 3 ? front[c == 0 ? 0 : c == 1 ? 4 : 2].data() : in[c] + done, tmpL.data(), tmpR.data(), m);
                for (int i = 0; i < m; ++i)
                {
                    outL[done + i] += tmpL[(size_t) i];
                    outR[done + i] += tmpR[(size_t) i];
                }
            }
            done += m;
        }
    }

private:
    std::vector<SpeakerDef> spks;
    std::vector<BinauralPanner> panners;
    static float innerAngle (int k) { return StereoCentre::feedAngle (1 + 2 * k); }

    std::vector<float> tmpL, tmpR, front[StereoCentre::kFeeds];
    BinauralPanner inner[2];   // +15 et -15 degres du centre
    StereoCentre centre;
    bool split = false;
    int maxBlock = 512;
};

}  // namespace sawtch
