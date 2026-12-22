// SAWTCH ADM RENDERER (offline) : ADM BWF (master Atmos / export Nuendo) -> stereo binaural WAV.
// Meme moteur que SAWTCH PANNER / 8D ROOM (HRTF + salle + correction casque).
//
//   ./sawtch_adm in.wav out.wav [--hrtf file.bin] [--room 0.35] [--dist 2.5] [--eq ParametricEQ.txt]
//                [--peak -1] [--tail 2] [--info]
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <map>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "BedCore.h"
#include "HeadphoneEQ.h"
#include "PannerCore.h"
#include "SpatialEngine.h"

using namespace sawtch;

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

static double parseTime (const std::string& s)   // hh:mm:ss.fffff
{
    int h = 0, m = 0; double sec = 0;
    if (std::sscanf (s.c_str(), "%d:%d:%lf", &h, &m, &sec) == 3) return h * 3600.0 + m * 60.0 + sec;
    return 0;
}
static std::string attr (const std::string& tag, const char* name)
{
    const std::string key = std::string (name) + "=\"";
    auto p = tag.find (key);
    if (p == std::string::npos) return {};
    p += key.size();
    return tag.substr (p, tag.find ('"', p) - p);
}
static bool numberAfter (const std::string& s, const std::string& marker, float& v)
{
    auto p = s.find (marker);
    if (p == std::string::npos) return false;
    p = s.find ('>', p);
    if (p == std::string::npos) return false;
    v = (float) std::atof (s.c_str() + p + 1);
    return true;
}

static std::map<std::string, Chan> parseChannels (const std::string& xml)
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
static float wrapDeg (float a) { while (a >= 180.0f) a -= 360.0f; while (a < -180.0f) a += 360.0f; return a; }
static float relAngle (float ref, float a) { while (a < ref) a += 360.0f; while (a >= ref + 360.0f) a -= 360.0f; return a; }

static void cartToPolar (float x, float y, float z, float& az, float& el, float& dist)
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

static void blockAngles (const Block& b, float& az, float& el)
{
    if (b.polar) { az = wrapDeg (b.az); el = b.el; return; }
    float d; cartToPolar (b.x, b.y, b.z, az, el, d);
}

// Position et gain d'une piste a l'instant t (i = bloc courant)
static void stateAt (const std::vector<Block>& bl, size_t i, double t, float& az, float& el, float& gain)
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
static bool bedSpeaker (const std::string& label, float& az, float& el)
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
    uint64_t dataPos = 0, dataBytes = 0;
    std::string axml; std::vector<uint8_t> chna;
};

static bool readWavHeader (std::ifstream& f, Wav& w)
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

static void writeWav24 (const char* path, const std::vector<float>& l, const std::vector<float>& r, uint32_t fs)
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
}

// ------------------------------------------------------------------------------------------- rendu
struct Track
{
    int index = 0;
    const Chan* chan = nullptr;
    bool lfe = false, isObject = false;
    std::unique_ptr<SpatialEngine> eng;
    float fixedAz = 0, fixedEl = 0;
    size_t blk = 0;
    float gain = 1.0f;   // gain ADM a la fin du bloc audio precedent
    float src = -1.0f;   // gain de source de la loi de distance, idem (-1 : pas encore calcule)
    std::string name;
    std::vector<float> lfeDelay; size_t lfePos = 0;
};

// Meme loi de distance que SAWTCH PANNER (PannerCore.h) : son direct a 0 dB a 2.5 m, LFE compris.
static constexpr int kLaw = DistanceLaw::kLatest;

int main (int argc, char** argv)
{
    std::string in, out, hrtfPath = "hrtf_sadie_d2_48k.bin", eqPath;
    float peakDb = 1000.0f, roomMix = 0.0f, dist = 2.5f, tailSec = 2.0f; bool info = false;
    SpatialEngine::RoomSpec room;   // salle a 0 par defaut : le mix ADM contient deja la sienne ; --room pour en ajouter
    for (int i = 1; i < argc; ++i)
    {
        const std::string a = argv[i];
        if (a == "--hrtf" && i + 1 < argc) hrtfPath = argv[++i];
        else if (a == "--peak" && i + 1 < argc) peakDb = (float) std::atof (argv[++i]);
        else if (a == "--room" && i + 1 < argc) roomMix = (float) std::atof (argv[++i]);
        else if (a == "--dry") roomMix = 0.0f;
        else if (a == "--dist" && i + 1 < argc) dist = (float) std::atof (argv[++i]);
        else if (a == "--tail" && i + 1 < argc) tailSec = (float) std::atof (argv[++i]);
        else if (a == "--eq" && i + 1 < argc) eqPath = argv[++i];
        else if (a == "--info") info = true;
        else if (in.empty()) in = a;
        else out = a;
    }
    dist = std::max (0.25f, dist);
    if (in.empty() || (out.empty() && ! info))
    {
        std::printf ("SAWTCH ADM RENDERER\nusage: sawtch_adm in.wav out.wav [--hrtf file.bin] [--room 0.35] [--dist 2.5]\n"
                     "                  [--eq ParametricEQ.txt] [--peak -1] [--tail 2] [--info]\n");
        return 1;
    }

    std::ifstream f (in, std::ios::binary);
    Wav w;
    if (! f || ! readWavHeader (f, w)) { std::printf ("fichier WAV/BW64 illisible\n"); return 1; }
    if (w.axml.empty() || w.chna.size() < 4) { std::printf ("pas de metadonnees ADM (axml/chna) dans ce fichier\n"); return 1; }
    if (! (w.fmtTag == 1 || w.fmtTag == 3) || (w.bits != 16 && w.bits != 24 && w.bits != 32)) { std::printf ("format non gere (PCM 16/24/32 bits ou float32)\n"); return 1; }

    const auto chans = parseChannels (w.axml);
    uint16_t nUid; std::memcpy (&nUid, &w.chna[2], 2);
    std::vector<Track> tracks;
    tracks.reserve (w.channels);
    std::vector<int> used (w.channels, 0);
    for (int i = 0; i < nUid && 4 + (i + 1) * 40 <= (int) w.chna.size(); ++i)
    {
        const uint8_t* e = &w.chna[4 + (size_t) i * 40];
        uint16_t idx; std::memcpy (&idx, e, 2);
        std::string tref ((const char*) e + 14, 14);
        tref = tref.substr (0, tref.find ('\0'));
        if (tref.size() < 11 || idx < 1 || idx > w.channels || used[idx - 1]) continue;
        auto it = chans.find ("AC_" + tref.substr (3, 8));
        if (it == chans.end()) continue;
        used[idx - 1] = 1;
        Track t; t.index = idx - 1; t.chan = &it->second;
        t.isObject = it->second.type == "Objects";
        t.lfe = ! t.isObject && it->second.label.find ("LFE") != std::string::npos;
        t.name = it->second.label.empty() ? it->second.id : it->second.label;
        if (! t.chan->blocks.empty()) t.gain = t.chan->blocks[0].gain;
        tracks.push_back (std::move (t));
    }
    const double dur = (double) w.dataBytes / ((w.bits / 8) * w.channels) / w.rate;
    int nObj = 0, nBed = 0, nLfe = 0;
    for (auto& t : tracks) { if (t.isObject) ++nObj; else if (t.lfe) ++nLfe; else ++nBed; }
    std::printf ("ADM : %d canaux, %u Hz, %d bits, %.2f s | %d objets, %d canaux de bed, %d LFE\n", w.channels, w.rate, w.bits, dur, nObj, nBed, nLfe);
    if (info) { for (auto& t : tracks) std::printf ("  piste %2d  %-12s %-6s blocs %zu\n", t.index + 1, t.name.c_str(), t.isObject ? "objet" : "bed", t.chan->blocks.size()); return 0; }

    std::ifstream hf (hrtfPath, std::ios::binary);
    if (! hf)   // cherche a cote du programme
    {
        std::string dir = argv[0]; const auto sl = dir.find_last_of ("/\\");
        dir = sl == std::string::npos ? std::string (".") : dir.substr (0, sl);
        for (const char* c : { "/hrtf_sadie_d2_48k.bin", "/../Resources/hrtf_sadie_d2_48k.bin", "/../../Resources/hrtf_sadie_d2_48k.bin" })
        { hf.clear(); hf.open (dir + c, std::ios::binary); if (hf) break; }
    }
    std::vector<char> hb ((std::istreambuf_iterator<char> (hf)), std::istreambuf_iterator<char>());
    HrtfSet base, host;
    if (hb.empty() || ! base.loadFromMemory (hb.data(), hb.size())) { std::printf ("HRTF introuvable : %s (--hrtf)\n", hrtfPath.c_str()); return 1; }
    host = std::abs ((double) w.rate - (double) base.fs) < 1.0 ? base : base.resampledTo ((double) w.rate);

    StereoEq eq; bool useEq = false;
    if (! eqPath.empty())
    {
        std::ifstream ef (eqPath);
        std::string txt ((std::istreambuf_iterator<char> (ef)), std::istreambuf_iterator<char>());
        EqPreset p;
        if (parseAutoEq (txt, p)) { eq.prepare ((double) w.rate); eq.setCoeffs (makeCoeffs (p, (double) w.rate)); useEq = true; std::printf ("correction casque : %zu filtres, preamp %.1f dB\n", p.filters.size(), p.preampDb); }
        else std::printf ("fichier EQ illisible : %s (ignore)\n", eqPath.c_str());
    }

    const int B = 512;
    const float lfeGain = BedBinaural::kLfeGain * DistanceLaw::source (kLaw, dist) / dist;   // suit le niveau direct du bed
    for (auto& t : tracks)
    {
        if (t.lfe) { t.lfeDelay.assign (SpatialEngine::kLatency, 0.0f); continue; }
        t.eng.reset (new SpatialEngine());
        t.eng->prepare (&host, w.rate, B);
        t.eng->setOffline (true);
        t.eng->setAir (DistanceLaw::air (kLaw));
        if (! t.isObject)
        {
            if (! bedSpeaker (t.name, t.fixedAz, t.fixedEl))
                blockAngles (t.chan->blocks.empty() ? Block() : t.chan->blocks[0], t.fixedAz, t.fixedEl);
        }
    }

    const uint64_t frames = w.dataBytes / ((w.bits / 8) * w.channels);
    const uint64_t total = frames + (uint64_t) (tailSec * w.rate) + SpatialEngine::kLatency;
    std::vector<float> L ((size_t) total, 0.0f), R ((size_t) total, 0.0f);
    const int nThreads = std::max (1u, std::min (8u, std::thread::hardware_concurrency()));
    const int bps = w.bits / 8;
    std::vector<uint8_t> raw ((size_t) B * w.channels * bps);
    std::vector<std::vector<float>> pcm (w.channels, std::vector<float> (B));
    f.seekg ((std::streamoff) w.dataPos);

    for (uint64_t pos = 0; pos < total; pos += B)
    {
        const int n = (int) std::min<uint64_t> (B, total - pos);
        const int nIn = pos < frames ? (int) std::min<uint64_t> (n, frames - pos) : 0;
        if (nIn > 0) f.read ((char*) raw.data(), (std::streamsize) ((size_t) nIn * w.channels * bps));
        for (int c = 0; c < w.channels; ++c) std::fill (pcm[c].begin(), pcm[c].begin() + n, 0.0f);
        for (int i = 0; i < nIn; ++i)
            for (int c = 0; c < w.channels; ++c)
            {
                const uint8_t* p = &raw[((size_t) i * w.channels + c) * bps];
                float v;
                if (w.fmtTag == 3) { float x; std::memcpy (&x, p, 4); v = x; }
                else if (bps == 3) { int32_t s = (p[0] | (p[1] << 8) | (p[2] << 16)); if (s & 0x800000) s |= ~0xFFFFFF; v = (float) s / 8388608.0f; }
                else if (bps == 2) { int16_t s; std::memcpy (&s, p, 2); v = (float) s / 32768.0f; }
                else { int32_t s; std::memcpy (&s, p, 4); v = (float) s / 2147483648.0f; }
                pcm[c][i] = v;
            }
        const double tNow = (double) pos / w.rate, tEnd = (double) (pos + n) / w.rate;
        std::vector<std::vector<float>> accL (nThreads, std::vector<float> (n, 0.0f)), accR (nThreads, std::vector<float> (n, 0.0f));
        auto work = [&] (int th)
        {
            std::vector<float> tl (n), tr (n);
            for (size_t k = (size_t) th; k < tracks.size(); k += (size_t) nThreads)
            {
                Track& t = tracks[k];
                const auto& bl = t.chan->blocks;
                float az = t.fixedAz, el = t.fixedEl;
                if (! bl.empty())
                {
                    float a, e, g;
                    while (t.blk + 1 < bl.size() && bl[t.blk + 1].t0 <= tNow) ++t.blk;
                    stateAt (bl, t.blk, tNow, a, e, g);
                    if (t.isObject) { az = a; el = e; }
                    // gain ADM : rampe jusqu'a sa valeur en fin de bloc audio (pas de clic)
                    size_t ib = t.blk;
                    while (ib + 1 < bl.size() && bl[ib + 1].t0 <= tEnd) ++ib;
                    stateAt (bl, ib, tEnd, a, e, g);
                    if (g != 1.0f || t.gain != 1.0f)
                        for (int i = 0; i < n; ++i) pcm[t.index][i] *= t.gain + (g - t.gain) * (float) (i + 1) / (float) n;
                    t.gain = g;
                }
                if (t.lfe)
                {
                    for (int i = 0; i < n; ++i)
                    {
                        const float v = lfeGain * t.lfeDelay[t.lfePos];
                        t.lfeDelay[t.lfePos] = pcm[t.index][i]; t.lfePos = (t.lfePos + 1) % t.lfeDelay.size();
                        accL[th][i] += v; accR[th][i] += v;
                    }
                    continue;
                }
                // la salle garde la source entre ses murs, comme dans PannerProcessor.cpp
                const float eff = roomMix > 0.001f ? std::min (dist, wallDistance (room.lx, room.ly, room.lz, az, el)) : dist;
                const float src = DistanceLaw::source (kLaw, eff), src0 = t.src < 0.0f ? src : t.src;
                for (int i = 0; i < n; ++i) pcm[t.index][i] *= src0 + (src - src0) * (float) (i + 1) / (float) n;
                t.src = src;
                t.eng->setParams (az, el, eff, room, roomMix);
                t.eng->process (pcm[t.index].data(), tl.data(), tr.data(), n);
                for (int i = 0; i < n; ++i) { accL[th][i] += tl[i]; accR[th][i] += tr[i]; }
            }
        };
        std::vector<std::thread> pool;
        for (int th = 1; th < nThreads; ++th) pool.emplace_back (work, th);
        work (0);
        for (auto& th : pool) th.join();
        for (int th = 0; th < nThreads; ++th)
            for (int i = 0; i < n; ++i) { L[(size_t) pos + i] += accL[th][i]; R[(size_t) pos + i] += accR[th][i]; }
        if (useEq) eq.process (&L[(size_t) pos], &R[(size_t) pos], n);
        if (((pos / B) % 100) == 0) { std::printf ("\r%5.1f %%", 100.0 * (double) pos / (double) total); std::fflush (stdout); }
    }
    std::printf ("\r100.0 %%\n");

    // retire la latence fixe du moteur (256 echantillons)
    L.erase (L.begin(), L.begin() + SpatialEngine::kLatency);
    R.erase (R.begin(), R.begin() + SpatialEngine::kLatency);
    float peak = 0.0f;
    for (size_t i = 0; i < L.size(); ++i) peak = std::max ({ peak, std::fabs (L[i]), std::fabs (R[i]) });
    std::printf ("crete avant limite : %.2f dBFS\n", 20.0f * std::log10 (std::max (peak, 1.0e-9f)));
    if (peakDb >= 100.0f && peak > 1.0f)
    {
        peakDb = -1.0f;   // un WAV 24 bits couperait net au-dessus de 0 dBFS
        std::printf ("plus de 0 dBFS : niveau baisse pour ne pas saturer (--peak pour choisir)\n");
    }
    if (peakDb < 100.0f && peak > 0.0f)
    {
        const float g = std::pow (10.0f, peakDb / 20.0f) / peak;
        for (size_t i = 0; i < L.size(); ++i) { L[i] *= g; R[i] *= g; }
        std::printf ("normalise a %.1f dBFS (gain %.2f dB)\n", peakDb, 20.0f * std::log10 (g));
    }
    writeWav24 (out.c_str(), L, R, w.rate);
    std::printf ("ecrit : %s\n", out.c_str());
    return 0;
}
