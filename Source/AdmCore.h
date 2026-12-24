// SAWTCH ADM - lecture d'un ADM BWF et rendu binaural (C++17 pur, sans JUCE).
// Partage par l'outil en ligne de commande (tools/adm/sawtch_adm.cpp) et l'application (apps/adm).
#pragma once

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "BedCore.h"
#include "HeadphoneEQ.h"
#include "HrtfTone.h"
#include "StereoCentre.h"
#include "PannerCore.h"
#include "SpatialEngine.h"

namespace sawtch
{
namespace adm
{
// ------------------------------------------------------------------------------------------- ADM
struct Block
{
    double t0 = 0, t1 = 0;
    float x = 0, y = 1, z = 0;      // cartesien
    bool polar = false;             // vrai : az/el donnes par le fichier, a utiliser tels quels
    float az = 0, el = 0;
    float gain = 1.0f;              // lineaire
    double interp = 0;              // duree du deplacement depuis le bloc precedent (s) ; 0 = saut
};
struct Chan
{
    std::string id, type, label;
    std::vector<Block> blocks;
};

inline double parseTime (const std::string& s)   // hh:mm:ss.fffff
{
    int h = 0, m = 0; double sec = 0;
    if (std::sscanf (s.c_str(), "%d:%d:%lf", &h, &m, &sec) == 3 && std::isfinite (sec)) return h * 3600.0 + m * 60.0 + sec;
    return 0;
}
inline std::string attr (const std::string& tag, const char* name)
{
    const std::string key = std::string (name) + "=\"";
    auto p = tag.find (key);
    if (p == std::string::npos) return {};
    p += key.size();
    return tag.substr (p, tag.find ('"', p) - p);
}
inline bool numberAfter (const std::string& s, const std::string& marker, float& v)
{
    auto p = s.find (marker);
    if (p == std::string::npos) return false;
    p = s.find ('>', p);
    if (p == std::string::npos) return false;
    const float x = (float) std::atof (s.c_str() + p + 1);
    if (! std::isfinite (x)) return false;   // "inf", "nan" ou trop grand : la valeur par defaut reste
    v = x;
    return true;
}

inline std::map<std::string, Chan> parseChannels (const std::string& xml)
{
    std::map<std::string, Chan> out;
    size_t pos = 0;
    while ((pos = xml.find ("<audioChannelFormat ", pos)) != std::string::npos)
    {
        const size_t headEnd = xml.find ('>', pos);
        const size_t end = xml.find ("</audioChannelFormat>", pos);
        if (headEnd == std::string::npos || end == std::string::npos) break;
        const std::string head = xml.substr (pos, headEnd - pos);
        Chan c;
        c.id = attr (head, "audioChannelFormatID");
        c.type = attr (head, "typeDefinition");
        // la norme permet de donner seulement typeLabel ; sinon le type est dans l'identifiant (AC_0003xxxx = objet)
        if (c.type.empty() && (attr (head, "typeLabel") == "0003" || c.id.compare (0, 7, "AC_0003") == 0)) c.type = "Objects";
        size_t b = headEnd;
        while ((b = xml.find ("<audioBlockFormat ", b)) != std::string::npos && b < end)
        {
            const size_t bh = xml.find ('>', b);
            const size_t be = xml.find ("</audioBlockFormat>", b);
            const std::string bhead = xml.substr (b, bh - b), body = xml.substr (bh, be - bh);
            Block k;
            k.t0 = parseTime (attr (bhead, "rtime"));
            k.t1 = k.t0 + parseTime (attr (bhead, "duration"));
            // les coordonnees presentes font foi (<cartesian> est facultatif, 0 par defaut dans la norme)
            k.polar = body.find ("coordinate=\"X\"") == std::string::npos && body.find ("coordinate=\"azimuth\"") != std::string::npos;
            if (k.polar)
            {
                numberAfter (body, "coordinate=\"azimuth\"", k.az); numberAfter (body, "coordinate=\"elevation\"", k.el);
            }
            else
            {
                numberAfter (body, "coordinate=\"X\"", k.x); numberAfter (body, "coordinate=\"Y\"", k.y); numberAfter (body, "coordinate=\"Z\"", k.z);
            }
            if (numberAfter (body, "<gain", k.gain))
            {
                const auto g = body.find ("<gain");
                if (attr (body.substr (g, body.find ('>', g) - g), "gainUnit") == "dB") k.gain = std::pow (10.0f, k.gain / 20.0f);
                if (! std::isfinite (k.gain)) k.gain = 1.0f;
            }
            // BS.2127 : sans jumpPosition, l'objet glisse pendant tout le bloc ; avec, pendant interpolationLength (0 par defaut).
            // Pas de glissement pour le premier bloc, ni apres un trou.
            if (c.type == "Objects" && ! c.blocks.empty() && std::fabs (c.blocks.back().t1 - k.t0) < 0.001)
            {
                float jump = 0.0f;
                numberAfter (body, "<jumpPosition", jump);
                k.interp = k.t1 - k.t0;
                if (jump > 0.5f)
                {
                    const auto j = body.find ("<jumpPosition");
                    k.interp = std::min (k.interp, std::atof (attr (body.substr (j, body.find ('>', j) - j), "interpolationLength").c_str()));
                }
            }
            auto sl = body.find ("<speakerLabel>");
            if (sl != std::string::npos) c.label = body.substr (sl + 14, body.find ('<', sl + 14) - sl - 14);
            c.blocks.push_back (k);
            b = be;
        }
        out[c.id] = std::move (c);
        pos = end;
    }
    return out;
}

// Conversion cartesienne -> polaire : ITU-R BS.2127 section 10 (identique a l'EBU ADM Renderer).
// Sortie : azimut ADM (+ = gauche, = convention SOFA), elevation, distance.
// Un angle demesure (fichier abime) : retirer 360 ne le change plus, la boucle ne finirait jamais.
inline float wrapDeg (float a) { if (! (std::fabs (a) < 3600.0f)) a = std::isfinite (a) ? std::fmod (a, 360.0f) : 0.0f; while (a >= 180.0f) a -= 360.0f; while (a < -180.0f) a += 360.0f; return a; }
inline float relAngle (float ref, float a) { while (a < ref) a += 360.0f; while (a >= ref + 360.0f) a -= 360.0f; return a; }

inline void cartToPolar (float x, float y, float z, float& az, float& el, float& dist)
{
    struct P { float az, x, y; };
    static const P m[5] = { { 0, 0, 1 }, { -30, 1, 1 }, { -110, 1, -1 }, { 110, -1, -1 }, { 30, -1, 1 } };
    if (std::fabs (x) < 1e-6f && std::fabs (y) < 1e-6f)
    {
        az = 0; el = std::fabs (z) < 1e-6f ? 0.0f : (z > 0 ? 90.0f : -90.0f); dist = std::fabs (z); return;
    }
    const float a = std::atan2 (-x, y) * 57.2957795f;
    int li = 0, ri = 1;
    for (int i = 0; i < 5; ++i)
    {
        const int j = (i + 1) % 5;
        const float start = std::atan2 (-m[j].x, m[j].y) * 57.2957795f, end = std::atan2 (-m[i].x, m[i].y) * 57.2957795f;
        const float span = relAngle (0.0f, end - start), rel = relAngle (0.0f, a - start);
        if (rel <= span + 1e-4f) { li = i; ri = j; break; }
    }
    const P &L = m[li], &R = m[ri];
    const float det = L.x * R.y - L.y * R.x;
    const float gl = (x * R.y - y * R.x) / det, gr = (L.x * y - L.y * x) / det;
    const float rxy = gl + gr;
    const float leftAz = relAngle (R.az, L.az), mid = (leftAz + R.az) * 0.5f, range = R.az - mid;
    const float t = gr / rxy, cl = std::cos (t * 1.5707963f), cr = std::sin (t * 1.5707963f), g = cr / (cl + cr);
    const float relAz = std::atan (2.0f * (g - 0.5f) * std::tan (range * 0.0174532925f)) * 57.2957795f;
    az = wrapDeg (mid + relAz);
    const float elT = std::atan (z / rxy) * 57.2957795f;
    if (std::fabs (elT) > 45.0f)
    {
        const float ae = 30.0f + 60.0f * (std::fabs (elT) - 45.0f) / 45.0f;
        el = elT < 0 ? -ae : ae; dist = std::fabs (z);
    }
    else { el = 30.0f * elT / 45.0f; dist = rxy; }
}

inline void blockAngles (const Block& b, float& az, float& el)
{
    if (b.polar) { az = wrapDeg (b.az); el = b.el; return; }
    float d; cartToPolar (b.x, b.y, b.z, az, el, d);
}

// Position et gain d'une piste a l'instant t (i = bloc courant)
inline void stateAt (const std::vector<Block>& bl, size_t i, double t, float& az, float& el, float& gain)
{
    const Block& b = bl[i];
    const double u = b.interp > 0.0 ? (t - b.t0) / b.interp : 1.0;
    if (i == 0 || u >= 1.0) { blockAngles (b, az, el); gain = b.gain; return; }
    const Block& a = bl[i - 1];
    const float w = (float) std::max (0.0, u);
    gain = a.gain + (b.gain - a.gain) * w;
    if (! a.polar && ! b.polar)
    {
        float d; cartToPolar (a.x + (b.x - a.x) * w, a.y + (b.y - a.y) * w, a.z + (b.z - a.z) * w, az, el, d);
        return;
    }
    float a0, e0, a1, e1;
    blockAngles (a, a0, e0); blockAngles (b, a1, e1);
    az = wrapDeg (a0 + wrapDeg (a1 - a0) * w);   // par le chemin le plus court
    el = e0 + (e1 - e0) * w;
}

// Bed : le label (RC_L, RC_Lss...) donne le haut-parleur 7.1.4 standard ; sinon on convertit la position.
inline bool bedSpeaker (const std::string& label, float& az, float& el)
{
    static const struct { const char* n; float az, el; } t[] = {
        { "RC_L", 30, 0 }, { "RC_R", -30, 0 }, { "RC_C", 0, 0 }, { "RC_Lss", 90, 0 }, { "RC_Rss", -90, 0 }, { "RC_Lrs", 135, 0 }, { "RC_Rrs", -135, 0 },
        { "RC_Lts", 90, 45 }, { "RC_Rts", -90, 45 }, { "RC_Ltf", 45, 45 }, { "RC_Rtf", -45, 45 }, { "RC_Ltr", 135, 45 }, { "RC_Rtr", -135, 45 },
        { "RC_Lw", 60, 0 }, { "RC_Rw", -60, 0 } };
    for (auto& e : t) if (label == e.n) { az = e.az; el = e.el; return true; }
    return false;
}

// ------------------------------------------------------------------------------------------- WAV
struct Wav
{
    int channels = 0, bits = 0, fmtTag = 0; uint32_t rate = 0;
    uint64_t dataPos = 0, dataBytes = 0, timeRef = 0;   // timeRef (bext) : echantillons depuis minuit
    std::string axml; std::vector<uint8_t> chna;
};

inline bool readWavHeader (std::ifstream& f, Wav& w)
{
    char id[4]; uint32_t sz;
    f.read (id, 4); f.read ((char*) &sz, 4);
    if (std::memcmp (id, "RIFF", 4) && std::memcmp (id, "BW64", 4) && std::memcmp (id, "RF64", 4)) return false;
    char wave[4]; f.read (wave, 4);
    uint64_t ds64Data = 0;
    while (f.read (id, 4) && f.read ((char*) &sz, 4))
    {
        const uint64_t pos = (uint64_t) f.tellg();
        if (! std::memcmp (id, "fmt ", 4))
        {
            uint16_t tag, ch, ba, bps; uint32_t sr, br;
            f.read ((char*) &tag, 2); f.read ((char*) &ch, 2); f.read ((char*) &sr, 4); f.read ((char*) &br, 4); f.read ((char*) &ba, 2); f.read ((char*) &bps, 2);
            w.fmtTag = tag; w.channels = ch; w.rate = sr; w.bits = bps;
            if (tag == 0xFFFE && sz >= 26) { f.seekg (8, std::ios::cur); uint16_t sub; f.read ((char*) &sub, 2); w.fmtTag = sub; }
        }
        else if (! std::memcmp (id, "ds64", 4)) { f.seekg (8, std::ios::cur); f.read ((char*) &ds64Data, 8); }
        else if (! std::memcmp (id, "bext", 4) && sz >= 346) { f.seekg (338, std::ios::cur); f.read ((char*) &w.timeRef, 8); }
        else if (! std::memcmp (id, "data", 4)) { w.dataPos = pos; w.dataBytes = (sz == 0xFFFFFFFFu && ds64Data) ? ds64Data : sz; }
        else if (! std::memcmp (id, "axml", 4)) { w.axml.resize (sz); f.read (&w.axml[0], sz); }
        else if (! std::memcmp (id, "chna", 4)) { w.chna.resize (sz); f.read ((char*) w.chna.data(), sz); }
        uint64_t next = pos + sz + (sz & 1);
        if (! std::memcmp (id, "data", 4) && sz == 0xFFFFFFFFu) next = pos + w.dataBytes + (w.dataBytes & 1);
        f.clear(); f.seekg ((std::streamoff) next);
        if (f.eof()) break;
    }
    f.clear();
    return w.channels > 0 && w.dataBytes > 0;
}

inline bool writeWav24 (const char* path, const std::vector<float>& l, const std::vector<float>& r, uint32_t fs)
{
    std::ofstream o (path, std::ios::binary);
    const uint32_t n = (uint32_t) l.size(), bytes = n * 6;
    auto w32 = [&] (uint32_t v) { o.write ((char*) &v, 4); };
    auto w16 = [&] (uint16_t v) { o.write ((char*) &v, 2); };
    o.write ("RIFF", 4); w32 (36 + bytes); o.write ("WAVEfmt ", 8); w32 (16); w16 (1); w16 (2); w32 (fs); w32 (fs * 6); w16 (6); w16 (24);
    o.write ("data", 4); w32 (bytes);
    std::vector<uint8_t> buf ((size_t) n * 6);
    for (uint32_t i = 0; i < n; ++i)
        for (int c = 0; c < 2; ++c)
        {
            const float v = std::max (-1.0f, std::min (1.0f, c ? r[i] : l[i]));
            const int32_t s = (int32_t) std::lround (v * 8388607.0f);
            uint8_t* p = &buf[(size_t) i * 6 + c * 3];
            p[0] = (uint8_t) (s & 255); p[1] = (uint8_t) ((s >> 8) & 255); p[2] = (uint8_t) ((s >> 16) & 255);
        }
    o.write ((char*) buf.data(), (std::streamsize) buf.size());
    o.flush();
    return (bool) o;
}


// ------------------------------------------------------------------------------------------- fichier
struct Item                        // une piste audio du fichier
{
    int index = 0;                 // canal dans le WAV
    const Chan* chan = nullptr;
    bool lfe = false, isObject = false;
    std::string name;              // haut-parleur (RC_L...) ou identifiant
    std::string object, objectId;  // audioObject qui contient la piste
};

inline std::string xmlText (std::string s)
{
    static const char* const e[][2] = { { "&lt;", "<" }, { "&gt;", ">" }, { "&quot;", "\"" }, { "&apos;", "'" }, { "&amp;", "&" } };
    for (auto& r : e) for (size_t p = 0; (p = s.find (r[0], p)) != std::string::npos; ++p) s.replace (p, std::strlen (r[0]), r[1]);
    return s;
}

class File
{
public:
    File() = default;
    virtual ~File() = default;
    Wav w;
    std::vector<Item> items;
    std::uint64_t frames = 0;
    int bps = 0;

    enum class Result { Ok, Unreadable, NoAdm, BadFormat };

    Result open (const std::string& path)
    {
        f.open (path, std::ios::binary);
        if (! f || ! readWavHeader (f, w)) return Result::Unreadable;
        if (w.axml.empty() || w.chna.size() < 4) return Result::NoAdm;
        if (! ((w.fmtTag == 1 && (w.bits == 16 || w.bits == 24 || w.bits == 32)) || (w.fmtTag == 3 && w.bits == 32)) || w.rate == 0) return Result::BadFormat;
        bps = w.bits / 8;
        f.seekg (0, std::ios::end);
        const std::uint64_t size = (std::uint64_t) f.tellg();   // fichier coupe : on s'arrete a ce qui existe
        w.dataBytes = std::min (w.dataBytes, size > w.dataPos ? size - w.dataPos : 0);
        frames = w.dataBytes / (std::uint64_t) (bps * w.channels);
        if (frames == 0) return Result::Unreadable;

        chans = parseChannels (w.axml);
        std::map<std::string, std::pair<std::string, std::string>> owner;   // ATU -> (AO, nom)
        size_t p = 0;
        while ((p = w.axml.find ("<audioObject ", p)) != std::string::npos)
        {
            const size_t h = w.axml.find ('>', p), e = w.axml.find ("</audioObject>", p);
            if (h == std::string::npos || e == std::string::npos) break;
            const std::string head = w.axml.substr (p, h - p);
            const auto val = std::make_pair (attr (head, "audioObjectID"), xmlText (attr (head, "audioObjectName")));
            for (size_t u = h; (u = w.axml.find ("<audioTrackUIDRef>", u)) != std::string::npos && u < e;)
            {
                u += 18;
                owner[w.axml.substr (u, w.axml.find ('<', u) - u)] = val;
            }
            p = e;
        }

        std::uint16_t nUid; std::memcpy (&nUid, &w.chna[2], 2);
        std::vector<int> used ((size_t) w.channels, 0);
        for (int i = 0; i < nUid && 4 + (i + 1) * 40 <= (int) w.chna.size(); ++i)
        {
            const std::uint8_t* e = &w.chna[4 + (size_t) i * 40];
            std::uint16_t idx; std::memcpy (&idx, e, 2);
            std::string tref ((const char*) e + 14, 14);
            tref = tref.substr (0, tref.find ('\0'));
            if (tref.size() < 11 || idx < 1 || idx > w.channels || used[(size_t) idx - 1]) continue;
            auto it = chans.find ("AC_" + tref.substr (3, 8));
            if (it == chans.end()) continue;
            used[(size_t) idx - 1] = 1;
            Item t; t.index = idx - 1; t.chan = &it->second;
            t.isObject = it->second.type == "Objects";
            t.lfe = ! t.isObject && it->second.label.find ("LFE") != std::string::npos;
            t.name = it->second.label.empty() ? it->second.id : it->second.label;
            const auto o = owner.find (std::string ((const char*) e + 2, 12));
            if (o != owner.end()) { t.objectId = o->second.first; t.object = o->second.second; }
            items.push_back (std::move (t));
        }
        return Result::Ok;
    }

    // n trames a partir de pos, un tampon par canal ; zero apres la fin
    virtual void read (std::uint64_t pos, int n, std::vector<std::vector<float>>& pcm)
    {
        const int nIn = pos < frames ? (int) std::min<std::uint64_t> ((std::uint64_t) n, frames - pos) : 0;
        const size_t fr = (size_t) (bps * w.channels);
        raw.resize ((size_t) n * fr);
        if (nIn > 0)
        {
            f.clear();
            const auto at = (std::streamoff) (w.dataPos + pos * fr);
            if (at != next) f.seekg (at);
            f.read ((char*) raw.data(), (std::streamsize) ((size_t) nIn * fr));
            const auto got = (size_t) std::max<std::streamsize> (0, f.gcount());
            if (got < (size_t) nIn * fr) std::fill (raw.begin() + (std::ptrdiff_t) got, raw.end(), (std::uint8_t) 0);
            next = got == (size_t) nIn * fr ? at + (std::streamoff) got : -1;
        }
        for (int c = 0; c < w.channels; ++c)
        {
            float* o = pcm[(size_t) c].data();
            std::fill (o, o + n, 0.0f);
            for (int i = 0; i < nIn; ++i)
            {
                const std::uint8_t* p = &raw[(size_t) i * fr + (size_t) (c * bps)];
                if (w.fmtTag == 3) { float x; std::memcpy (&x, p, 4); o[i] = std::isfinite (x) ? x : 0.0f; }
                else if (bps == 3) { int32_t s = (p[0] | (p[1] << 8) | (p[2] << 16)); if (s & 0x800000) s |= ~0xFFFFFF; o[i] = (float) s / 8388608.0f; }
                else if (bps == 2) { int16_t s; std::memcpy (&s, p, 2); o[i] = (float) s / 32768.0f; }
                else { int32_t s; std::memcpy (&s, p, 4); o[i] = (float) s / 2147483648.0f; }
            }
        }
    }

    // source en direct (AdmLive.h) : positions recues, et pas de retard ajoute
    virtual bool live() const { return false; }
    virtual void place (size_t item, float& az, float& el) const { (void) item; (void) az; (void) el; }
    virtual void cube (size_t item, float& x, float& y, float& z) const { (void) item; (void) x; (void) y; (void) z; }

private:
    std::ifstream f;
    std::streamoff next = -1;
    std::map<std::string, Chan> chans;
    std::vector<std::uint8_t> raw;
};

inline size_t blockAt (const std::vector<Block>& bl, double t)
{
    const auto it = std::upper_bound (bl.begin(), bl.end(), t, [] (double v, const Block& b) { return v < b.t0; });
    return it == bl.begin() ? 0 : (size_t) (it - bl.begin()) - 1;
}

// recoit les pistes telles que lues, avant le rendu casque (niveaux 7.1.2, AdmSpeakers.h)
struct Tap { virtual ~Tap() = default; virtual void block (const std::vector<std::vector<float>>& pcm, std::uint64_t pos, int n) = 0; };

// ------------------------------------------------------------------------------------------- rendu
// Meme loi de distance que SAWTCH PANNER (PannerCore.h) : son direct a 0 dB a 2.5 m, LFE compris.
class Renderer
{
public:
    static constexpr int kLaw = DistanceLaw::kLatest, kBlock = 512, kLatency = SpatialEngine::kLatency;

    // hrtf : a la frequence du fichier ; doit rester valide, comme le fichier
    Renderer (File& file, const HrtfSet* hrtf, float distance = 2.5f, float room = 0.0f, int threads = 1)
        : f (file), dist (std::max (0.25f, distance)), roomMix (room), nThreads (std::max (1, threads)),
          lfeGain (BedBinaural::kLfeGain * DistanceLaw::source (kLaw, dist) / dist), pcm ((size_t) file.w.channels, std::vector<float> (kBlock)),
          set (hrtf), voices (file.items.size())
    {
        for (size_t k = 0; k < voices.size(); ++k)
        {
            const Item& it = f.items[k]; Voice& v = voices[k];
            if (! it.isObject && ! it.lfe && ! bedSpeaker (it.name, v.fixedAz, v.fixedEl))
                blockAngles (it.chan->blocks.empty() ? Block() : it.chan->blocks[0], v.fixedAz, v.fixedEl);
        }
        seek (0);
    }

    // prochaine trame rendue ; tout l'etat (filtres, retards) repart de zero
    void seek (std::uint64_t p)
    {
        pos = p;
        const double t = (double) p / f.w.rate;
        fronts.clear();
        if (! set->pair.empty())
            for (size_t k = 0; k < voices.size(); ++k)
                if (isFront (k))
                {
                    fronts.emplace_back (new Front());
                    auto& p = *fronts.back();
                    p.item = k;
                    p.split.prepare (&set->pair, f.w.rate);
                    for (auto& b : p.feed) b.assign (kBlock, 0.0f);
                    for (int s = 0; s < 2; ++s) { p.side[s].az = StereoCentre::feedAngle (1 + 2 * s); clear (p.side[s]); }
                }
        for (size_t k = 0; k < voices.size(); ++k)
        {
            const Item& it = f.items[k]; Voice& v = voices[k];
            v.src = -1.0f; v.blk = blockAt (it.chan->blocks, t); v.gain = 1.0f; v.user = v.target.load();
            if (! it.chan->blocks.empty()) { float a, e; stateAt (it.chan->blocks, v.blk, t, a, e, v.gain); }
            if (it.lfe) { v.dl.prepare (delay()); continue; }
            clear (v);
        }
    }

    std::uint64_t position() const { return pos; }
    void setHrtf (const HrtfSet* h) { set = h; }   // pris en compte au prochain seek()
    void setTap (Tap* t) { tap = t; }
    void setHeadphones (bool b) { ears = b; }   // faux : niveaux et Tap seulement, sortie en silence (enceintes)

    // gain de l'utilisateur (muet/solo), applique en fondu sur un bloc ; de n'importe quel thread
    void setGain (size_t item, float g) { voices[item].target.store (g); }
    float level (size_t item) const { return voices[item].lv.load (std::memory_order_relaxed); }

    // rend n trames (<= kBlock) ; la sortie est en retard de kLatency trames
    void process (float* L, float* R, int n)
    {
        f.read (pos, n, pcm);
        if (tap) tap->block (pcm, pos, n);
        const double tNow = (double) pos / f.w.rate, tEnd = (double) (pos + (std::uint64_t) n) / f.w.rate;
        acc.assign ((size_t) nThreads * 2, std::vector<float> ((size_t) n, 0.0f));
        ready (n, tNow, tEnd);
        std::vector<std::thread> pool;
        for (int th = 1; ears && th < nThreads; ++th) pool.emplace_back ([=] { work (th, n); });
        if (ears) work (0, n);
        for (auto& th : pool) th.join();
        std::fill (L, L + n, 0.0f); std::fill (R, R + n, 0.0f);
        for (int th = 0; th < nThreads; ++th)
            for (int i = 0; i < n; ++i) { L[i] += acc[(size_t) th * 2][(size_t) i]; R[i] += acc[(size_t) th * 2 + 1][(size_t) i]; }
        pos += (std::uint64_t) n;
    }

private:
    struct Voice
    {
        std::unique_ptr<SpatialEngine> eng; BinauralPanner pan; Delay dl, dr;
        float fixedAz = 0, fixedEl = 0, az = 0, el = 0;
        size_t blk = 0;
        float gain = 1.0f;   // gain ADM a la fin du bloc audio precedent
        float src = -1.0f;   // gain de source de la loi de distance, idem (-1 : pas encore calcule)
        float user = 1.0f;
        std::atomic<float> target { 1.0f }, lv { 0.0f };
    };

    int delay() const { return f.live() ? 1 : kLatency; }   // le retard ne sert qu'a s'aligner sur le moteur avec salle

    // filtres et retards d'une voix a zero
    void clear (Voice& v)
    {
        v.src = -1.0f;
        v.dl.prepare (delay()); v.dr.prepare (delay());
        if (roomMix > 0.001f)
        {
            v.eng.reset (new SpatialEngine());
            v.eng->prepare (set, f.w.rate, kBlock); v.eng->setOffline (true); v.eng->setAir (DistanceLaw::air (kLaw));
        }
        else { v.pan.prepare (set, f.w.rate, kBlock); v.pan.setAir (DistanceLaw::air (kLaw)); }   // sans salle : pas de thread de fond
    }

    // position, gain ADM, muet/solo et niveau de chaque piste ; puis le milieu des paires L/R (HRTF au timbre naturel)
    void ready (int n, double tNow, double tEnd)
    {
        for (size_t k = 0; k < voices.size(); ++k)
        {
            Voice& v = voices[k]; const Item& it = f.items[k];
            const auto& bl = it.chan->blocks;
            float* x = pcm[(size_t) it.index].data();
            float az = v.fixedAz, el = v.fixedEl;
            if (! bl.empty())
            {
                float a, e, g;
                while (v.blk + 1 < bl.size() && bl[v.blk + 1].t0 <= tNow) ++v.blk;
                stateAt (bl, v.blk, tNow, a, e, g);
                if (it.isObject) { az = a; el = e; }
                // gain ADM : rampe jusqu'a sa valeur en fin de bloc audio (pas de clic)
                size_t ib = v.blk;
                while (ib + 1 < bl.size() && bl[ib + 1].t0 <= tEnd) ++ib;
                stateAt (bl, ib, tEnd, a, e, g);
                if (g != 1.0f || v.gain != 1.0f)
                    for (int i = 0; i < n; ++i) x[i] *= v.gain + (g - v.gain) * (float) (i + 1) / (float) n;
                v.gain = g;
            }
            if (it.isObject) f.place (k, az, el);
            const float u = v.target.load();
            if (u != 1.0f || v.user != 1.0f)
                for (int i = 0; i < n; ++i) x[i] *= v.user + (u - v.user) * (float) (i + 1) / (float) n;
            v.user = u;
            float sum = 0.0f;
            for (int i = 0; i < n; ++i) sum += x[i] * x[i];
            v.lv.store (std::max (std::sqrt (sum / (float) n), v.lv.load (std::memory_order_relaxed) * 0.93f), std::memory_order_relaxed);
            v.az = az; v.el = el;
        }
        for (auto& f0 : fronts)
        {
            Front& p = *f0;
            float *l = data (p.item), *r = data (p.item + 1), *c = data (p.item + 2);
            float* out[StereoCentre::kFeeds];
            for (int k = 0; k < StereoCentre::kFeeds; ++k) out[k] = p.feed[k].data();
            p.split.process (l, r, out, n);
            std::copy (out[0], out[0] + n, l);
            std::copy (out[4], out[4] + n, r);
            for (int i = 0; i < n; ++i) c[i] += out[2][i];
        }
    }

    float* data (size_t item) { return pcm[(size_t) f.items[item].index].data(); }

    // L, R, C d'un bed, dans cet ordre
    bool isFront (size_t k) const
    {
        const float az[3] = { StereoCentre::kSpread, -StereoCentre::kSpread, 0.0f };
        if (k + 3 > voices.size()) return false;
        for (size_t i = 0; i < 3; ++i)
        {
            const Item& it = f.items[k + i]; const Voice& v = voices[k + i];
            if (it.isObject || it.lfe || std::abs (v.fixedAz - az[i]) > 0.5f || std::abs (v.fixedEl) > 0.5f) return false;
        }
        return true;
    }

    void work (int th, int n)
    {
        std::vector<float> tl ((size_t) n), tr ((size_t) n);
        float *aL = acc[(size_t) th * 2].data(), *aR = acc[(size_t) th * 2 + 1].data();
        for (size_t k = (size_t) th; k < voices.size(); k += (size_t) nThreads)
        {
            Voice& v = voices[k]; const Item& it = f.items[k];
            float* x = pcm[(size_t) it.index].data();
            const float az = v.az, el = v.el;
            if (it.lfe)
            {
                for (int i = 0; i < n; ++i) { const float y = lfeGain * v.dl.process (x[i]); aL[i] += y; aR[i] += y; }
                continue;
            }
            render (v, x, az, el, aL, aR, tl.data(), tr.data(), n);
        }
        for (size_t k = 0; k < fronts.size() * 2; ++k)
            if ((int) (k % (size_t) nThreads) == th)
            {
                Voice& v = fronts[k / 2]->side[k % 2];
                render (v, fronts[k / 2]->feed[1 + 2 * (k % 2)].data(), v.az, 0.0f, aL, aR, tl.data(), tr.data(), n);
            }
    }

    // une voix (hors LFE) -> casque, ajoutee a aL / aR
    void render (Voice& v, float* x, float az, float el, float* aL, float* aR, float* tl, float* tr, int n)
    {
        // la salle garde la source entre ses murs, comme dans PannerProcessor.cpp
        const float eff = roomMix > 0.001f ? std::min (dist, wallDistance (room.lx, room.ly, room.lz, az, el)) : dist;
        const float src = DistanceLaw::source (kLaw, eff), src0 = v.src < 0.0f ? src : v.src;
        for (int i = 0; i < n; ++i) x[i] *= src0 + (src - src0) * (float) (i + 1) / (float) n;
        v.src = src;
        if (v.eng)
        {
            v.eng->setParams (az, el, eff, room, roomMix);
            v.eng->process (x, tl, tr, n);
            for (int i = 0; i < n; ++i) { aL[i] += tl[i]; aR[i] += tr[i]; }
        }
        else
        {
            v.pan.setTarget (az, el, eff);
            v.pan.process (x, tl, tr, n);
            for (int i = 0; i < n; ++i) { aL[i] += v.dl.process (tl[i]); aR[i] += v.dr.process (tr[i]); }
        }
    }

    File& f;
    float dist, roomMix; int nThreads; float lfeGain;
    std::vector<std::vector<float>> pcm, acc;
    const HrtfSet* set;
    SpatialEngine::RoomSpec room;
    std::vector<Voice> voices;
    struct Front { size_t item = 0; StereoCentre split; std::vector<float> feed[StereoCentre::kFeeds]; Voice side[2]; };   // side : +15, -15 degres
    std::vector<std::unique_ptr<Front>> fronts;
    std::uint64_t pos = 0;
    Tap* tap = nullptr; bool ears = true;
};

// Rendu complet. progress (0..1) renvoie faux pour annuler. Sortie sans la latence du moteur.
template <typename Progress>
inline bool renderAll (File& f, Renderer& r, StereoEq* eq, float tailSec, std::vector<float>& L, std::vector<float>& R, Progress&& progress)
{
    const std::uint64_t total = f.frames + (std::uint64_t) (tailSec * f.w.rate) + Renderer::kLatency;
    L.assign ((size_t) total, 0.0f); R.assign ((size_t) total, 0.0f);
    for (std::uint64_t p = 0; p < total; p += Renderer::kBlock)
    {
        const int n = (int) std::min<std::uint64_t> (Renderer::kBlock, total - p);
        r.process (&L[(size_t) p], &R[(size_t) p], n);
        if (eq) eq->process (&L[(size_t) p], &R[(size_t) p], n);
        if ((p / Renderer::kBlock) % 100 == 0 && ! progress ((double) p / (double) total)) return false;
    }
    L.erase (L.begin(), L.begin() + Renderer::kLatency);
    R.erase (R.begin(), R.begin() + Renderer::kLatency);
    return true;
}
inline float peakOf (const std::vector<float>& L, const std::vector<float>& R)
{
    float p = 0.0f;
    for (size_t i = 0; i < L.size(); ++i) p = std::max ({ p, std::fabs (L[i]), std::fabs (R[i]) });
    return p;
}
}  // namespace adm
}  // namespace sawtch
