// SAWTCH ADM - rendu sur haut-parleurs : stereo, 5.1, 7.1, 7.1.2, 7.1.4, et niveaux 7.1.2 (C++17 pur, sans JUCE).
// La position (X droite, Y avant, Z haut, de -1 a 1) est celle de la salle, comme dans Nuendo : couche, puis rangee, puis gauche-droite,
// a puissance constante. Un canal de bed passe par le meme calcul : 1:1 si son haut-parleur existe, sinon vers les plus proches.
// Aucun filtre, aucun retard : la sortie est alignee a l'echantillon sur le fichier.
#pragma once

#include "AdmCore.h"

namespace sawtch
{
namespace adm
{
struct Cube { float x = 0, y = 1, z = 0; };

// inverse de cartToPolar, pour les fichiers en azimut / elevation (distance 1)
inline Cube polarToCube (float az, float el)
{
    struct P { float az, x, y; };
    static const P m[5] = { { 0, 0, 1 }, { -30, 1, 1 }, { -110, 1, -1 }, { 110, -1, -1 }, { 30, -1, 1 } };
    el = std::max (-90.0f, std::min (90.0f, el));
    const float up = std::fabs (el);
    if (up > 89.9f) return { 0, 0, el > 0 ? 1.0f : -1.0f };
    float xy = 1.0f, z = std::tan (45.0f * up / 30.0f * 0.0174532925f);
    if (up > 30.0f) { z = 1.0f; xy = 1.0f / std::tan ((45.0f + 45.0f * (up - 30.0f) / 60.0f) * 0.0174532925f); }
    for (int i = 0; i < 5; ++i)
    {
        const P &R = m[i], &L = m[(i + 4) % 5];   // L : le voisin a gauche
        const float span = relAngle (0.0f, L.az - R.az), rel = relAngle (0.0f, az - R.az);
        if (rel > span + 1e-4f) continue;
        const float half = span * 0.5f, g = 0.5f - 0.5f * std::tan ((rel - half) * 0.0174532925f) / std::tan (half * 0.0174532925f);   // part de R
        const float t = std::atan2 (g, 1.0f - g) / 1.5707963f;
        return { xy * (L.x + (R.x - L.x) * t), xy * (L.y + (R.y - L.y) * t), el < 0 ? -z : z };
    }
    return { 0, xy, z };
}
inline Cube blockCube (const Block& b) { return b.polar ? polarToCube (wrapDeg (b.az), b.el) : Cube { b.x, b.y, b.z }; }

// position et gain a l'instant t (i = bloc courant) : meme regle que stateAt, sans perdre la distance au centre
inline Cube cubeAt (const std::vector<Block>& bl, size_t i, double t, float& gain)
{
    const Block& b = bl[i];
    const double u = b.interp > 0.0 ? (t - b.t0) / b.interp : 1.0;
    if (i == 0 || u >= 1.0) { gain = b.gain; return blockCube (b); }
    const Block& a = bl[i - 1];
    if (a.polar || b.polar) { float az, el; stateAt (bl, i, t, az, el, gain); return polarToCube (az, el); }
    const float w = (float) std::max (0.0, u);
    gain = a.gain + (b.gain - a.gain) * w;
    return { a.x + (b.x - a.x) * w, a.y + (b.y - a.y) * w, a.z + (b.z - a.z) * w };
}
inline bool bedCube (const std::string& label, Cube& c)
{
    static const struct { const char* n; Cube c; } t[] = {
        { "RC_L", { -1, 1, 0 } }, { "RC_R", { 1, 1, 0 } }, { "RC_C", { 0, 1, 0 } }, { "RC_Lss", { -1, 0, 0 } }, { "RC_Rss", { 1, 0, 0 } },
        { "RC_Lrs", { -1, -1, 0 } }, { "RC_Rrs", { 1, -1, 0 } }, { "RC_Lts", { -1, 0, 1 } }, { "RC_Rts", { 1, 0, 1 } }, { "RC_Ltf", { -1, 1, 1 } },
        { "RC_Rtf", { 1, 1, 1 } }, { "RC_Ltr", { -1, -1, 1 } }, { "RC_Rtr", { 1, -1, 1 } }, { "RC_Lw", { -1, 0.5f, 0 } }, { "RC_Rw", { 1, 0.5f, 0 } } };
    for (auto& e : t) if (label == e.n) { c = e.c; return true; }
    return false;
}

// ------------------------------------------------------------------------------------------- formats
// Ordre des canaux : celui du WAV (masque WAVE_FORMAT_EXTENSIBLE), l'arriere avant les cotes en 7.1.
struct Layout
{
    const char* id; int channels; std::uint32_t mask; const char* names[12];
    int sides, rears, tops, topRears;   // premier canal de chaque paire, -1 : absent
};
constexpr int kMaxSpeakers = 12, kLfe = 3;
inline const Layout* layoutFor (const std::string& id)
{
    static const Layout t[] = {
        { "stereo", 2, 0x3, { "L", "R" }, -1, -1, -1, -1 },   // Lo/Ro (ITU-R BS.775) du 5.1, sans LFE
        { "5.1", 6, 0x3F, { "L", "R", "C", "LFE", "Ls", "Rs" }, 4, -1, -1, -1 },
        { "7.1", 8, 0x63F, { "L", "R", "C", "LFE", "Lrs", "Rrs", "Lss", "Rss" }, 6, 4, -1, -1 },
        { "7.1.2", 10, 0x563F, { "L", "R", "C", "LFE", "Lrs", "Rrs", "Lss", "Rss", "Lts", "Rts" }, 6, 4, 8, -1 },
        { "7.1.4", 12, 0x2D63F, { "L", "R", "C", "LFE", "Lrs", "Rrs", "Lss", "Rss", "Ltf", "Rtf", "Ltr", "Rtr" }, 6, 4, 8, 10 } };
    for (auto& l : t) if (id == l.id) return &l;
    return nullptr;
}

// gains d'une position, a puissance constante
inline void speakerGains (const Layout& l, Cube p, float* g)
{
    std::fill (g, g + kMaxSpeakers, 0.0f);
    if (l.channels == 2)
    {
        float q[kMaxSpeakers]; speakerGains (*layoutFor ("5.1"), p, q);
        for (int c = 0; c < 2; ++c) g[c] = q[c] + 0.70710678f * (q[2] + q[4 + c]);
        return;
    }
    auto lim = [] (float v, float lo) { return std::isfinite (v) ? std::max (lo, std::min (1.0f, v)) : 0.0f; };
    p.x = lim (p.x, -1); p.y = lim (p.y, -1); p.z = lim (p.z, 0);
    auto mix = [] (float w, float& a, float& b) { a = std::cos (w * 1.57079633f); b = w >= 1.0f ? 1.0f : std::sin (w * 1.57079633f); if (w >= 1.0f) a = 0.0f; };
    auto pair = [&] (int c, float v) { if (v == 0.0f) return; float a, b; mix ((p.x + 1) * 0.5f, a, b); g[c] += v * a; g[c + 1] += v * b; };
    float low = 1, high = 0; if (l.tops >= 0) mix (p.z, low, high);
    float front = 0, side, rear = 0;
    if (p.y < 0 && l.rears >= 0) mix (-p.y, side, rear); else mix (1 - std::max (0.0f, p.y), front, side);   // sans arriere, les cotes le prennent
    pair (l.sides, low * side); if (rear > 0) pair (l.rears, low * rear);
    if (front > 0)
    {
        float a, b; mix (std::fabs (p.x), a, b);
        g[2] += low * front * a; g[p.x < 0 ? 0 : 1] += low * front * b;
    }
    if (high > 0)
    {
        if (l.topRears < 0) pair (l.tops, high);
        else { float r, f; mix ((p.y + 1) * 0.5f, r, f); pair (l.tops, high * f); pair (l.topRears, high * r); }
    }
}

// ------------------------------------------------------------------------------------------- melange
class SpeakerMix : public Tap
{
public:
    SpeakerMix (const File& file, const Layout& layout) : f (file), l (layout), v (file.items.size()), out ((size_t) layout.channels, std::vector<float> (Renderer::kBlock))
    {
        for (size_t k = 0; k < v.size(); ++k)
        {
            const Item& it = f.items[k];
            if (! it.isObject && ! it.lfe && ! bedCube (it.name, v[k].fixed)) v[k].fixed = it.chan->blocks.empty() ? Cube() : blockCube (it.chan->blocks[0]);
        }
    }
    const Layout& layout() const { return l; }
    void setGain (size_t item, float g) { v[item].user.store (g, std::memory_order_relaxed); }

    // n trames lues a la position pos ; resultat dans channel()
    void block (const std::vector<std::vector<float>>& pcm, std::uint64_t pos, int n) override
    {
        for (auto& o : out) std::fill (o.begin(), o.begin() + n, 0.0f);
        const bool jump = pos != next; next = pos + (std::uint64_t) n;
        const double t0 = (double) pos / f.w.rate, t1 = (double) next / f.w.rate;
        for (size_t k = 0; k < v.size(); ++k)
        {
            Voice& s = v[k]; const Item& it = f.items[k];
            float g[kMaxSpeakers];
            if (jump) { s.blk = blockAt (it.chan->blocks, t0); gains (k, t0, s.now); }
            gains (k, t1, g);
            const float* x = pcm[(size_t) it.index].data();
            bool any = false; for (int i = 0; i < n && ! any; ++i) any = x[i] != 0.0f;
            for (int c = 0; any && c < l.channels; ++c)
            {
                const float a = s.now[c], b = g[c]; float* o = out[(size_t) c].data();
                if (a == 0.0f && b == 0.0f) continue;
                if (a == b) for (int i = 0; i < n; ++i) o[i] += a * x[i];
                else for (int i = 0; i < n; ++i) o[i] += (a + (b - a) * (float) (i + 1) / (float) n) * x[i];
            }
            std::copy (g, g + kMaxSpeakers, s.now);
        }
        for (int c = 0; c < l.channels; ++c)
        {
            float m = 0; for (int i = 0; i < n; ++i) m = std::max (m, std::fabs (out[(size_t) c][(size_t) i]));
            if (m > peak[c].load (std::memory_order_relaxed)) peak[c].store (m, std::memory_order_relaxed);
        }
    }
    const float* channel (int c) const { return out[(size_t) c].data(); }
    float takePeak (int c) { return peak[c].exchange (0.0f); }

private:
    struct Voice { Cube fixed; size_t blk = 0; std::atomic<float> user { 1.0f }; float now[kMaxSpeakers] {}; };
    void gains (size_t k, double t, float* g)
    {
        Voice& s = v[k]; const Item& it = f.items[k]; const auto& bl = it.chan->blocks;
        float a = 1.0f; Cube p = s.fixed;
        if (! bl.empty())
        {
            while (s.blk + 1 < bl.size() && bl[s.blk + 1].t0 <= t) ++s.blk;
            const Cube q = cubeAt (bl, s.blk, t, a);
            if (it.isObject) p = q;
        }
        if (it.isObject) f.cube (k, p.x, p.y, p.z);
        a *= s.user.load (std::memory_order_relaxed);
        if (it.lfe) { std::fill (g, g + kMaxSpeakers, 0.0f); if (l.channels > kLfe) g[kLfe] = a; return; }
        speakerGains (l, p, g);
        for (int c = 0; c < kMaxSpeakers; ++c) g[c] *= a;
    }
    const File& f; const Layout& l;
    std::vector<Voice> v; std::vector<std::vector<float>> out;
    std::uint64_t next = ~0ull;
    std::atomic<float> peak[kMaxSpeakers] {};
};

// ------------------------------------------------------------------------------------------- fichier
// WAV 24 bits ecrit au fil de l'eau ; au-dela de 4 Go il devient RF64 (EBU Tech 3306)
class SpeakerWav
{
public:
    SpeakerWav (const char* path, const Layout& layout, std::uint32_t rate, std::uint64_t most = 0xFFFFFFFFull) : o (path, std::ios::binary), ch (layout.channels), limit (most)
    {
        const bool ext = ch > 2; const std::uint32_t ba = (std::uint32_t) ch * 3;
        o.write ("RIFF\0\0\0\0WAVEJUNK", 16); w32 (28); o.write (std::string (28, '\0').data(), 28);
        o.write ("fmt ", 4); w32 (ext ? 40 : 16); w16 (ext ? 0xFFFE : 1); w16 ((std::uint16_t) ch); w32 (rate); w32 (rate * ba); w16 ((std::uint16_t) ba); w16 (24);
        if (ext) { w16 (22); w16 (24); w32 (layout.mask); o.write ("\x01\0\0\0\0\0\x10\0\x80\0\0\xAA\0\x38\x9B\x71", 16); }
        o.write ("data\0\0\0\0", 8); head = (std::uint64_t) o.tellp();
    }
    void add (const SpeakerMix& m, int n, float gain)
    {
        buf.resize ((size_t) (n * ch * 3)); std::uint8_t* p = buf.data();
        for (int i = 0; i < n; ++i) for (int c = 0; c < ch; ++c, p += 3)
        {
            const auto s = (std::int32_t) std::lround (std::max (-8388608.0f, std::min (8388607.0f, m.channel (c)[i] * gain * 8388608.0f)));
            p[0] = (std::uint8_t) (s & 255); p[1] = (std::uint8_t) ((s >> 8) & 255); p[2] = (std::uint8_t) ((s >> 16) & 255);
        }
        o.write ((const char*) buf.data(), (std::streamsize) buf.size()); frames += (std::uint64_t) n;
    }
    bool good() const { return (bool) o; }
    bool finish()
    {
        const std::uint64_t data = frames * (std::uint64_t) ch * 3, riff = head - 8 + data;
        if (riff > limit)
        {
            o.seekp (0); o.write ("RF64", 4); w32 (0xFFFFFFFFu); o.seekp (12); o.write ("ds64", 4); w32 (28);
            w64 (riff); w64 (data); w64 (frames); w32 (0); o.seekp ((std::streamoff) head - 4); w32 (0xFFFFFFFFu);
        }
        else { o.seekp (4); w32 ((std::uint32_t) riff); o.seekp ((std::streamoff) head - 4); w32 ((std::uint32_t) data); }
        o.close(); return (bool) o;
    }
private:
    void w16 (std::uint16_t x) { o.write ((char*) &x, 2); }
    void w32 (std::uint32_t x) { o.write ((char*) &x, 4); }
    void w64 (std::uint64_t x) { o.write ((char*) &x, 8); }
    std::ofstream o; int ch; std::uint64_t limit, head = 0, frames = 0; std::vector<std::uint8_t> buf;
};

enum class MixResult { Ok, Cancelled, Silent, Write };
// Niveaux du mix gardes tels quels ; seulement si la somme depasse 0 dBFS, tout descend ensemble pour une crete a -1 dBFS.
// gain (item) : muet / solo. progress (0..1) renvoie faux pour annuler. gainDb : baisse appliquee (0 en general).
template <typename Progress>
inline MixResult mixdown (File& f, const Layout& l, const std::vector<float>& userGain, const char* path, double& gainDb, Progress&& progress)
{
    std::vector<std::vector<float>> pcm ((size_t) f.w.channels, std::vector<float> (Renderer::kBlock));
    float gain = 1.0f; gainDb = 0;
    for (int pass = 0; pass < 2; ++pass)
    {
        SpeakerMix m (f, l); for (size_t i = 0; i < userGain.size() && i < f.items.size(); ++i) m.setGain (i, userGain[i]);
        SpeakerWav w (path, l, f.w.rate);
        for (std::uint64_t p = 0; p < f.frames; p += Renderer::kBlock)
        {
            const int n = (int) std::min<std::uint64_t> (Renderer::kBlock, f.frames - p);
            f.read (p, n, pcm); m.block (pcm, p, n); w.add (m, n, gain);
            if (! w.good()) return MixResult::Write;
            if ((p / Renderer::kBlock) % 100 == 0 && ! progress ((double) p / (double) f.frames)) return MixResult::Cancelled;
        }
        if (! w.finish()) return MixResult::Write;
        float top = 0; for (int c = 0; c < l.channels; ++c) top = std::max (top, m.takePeak (c));
        if (top <= 0) return MixResult::Silent;
        if (pass == 1 || top <= 1.0f) break;
        gain = 0.8912509f / top; gainDb = 20.0 * std::log10 (gain);
    }
    return MixResult::Ok;
}
}  // namespace adm
}  // namespace sawtch
