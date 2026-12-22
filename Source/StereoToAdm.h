// SAWTCH STEREO -> ADM : stereo 48 kHz -> ADM BWF, un bed 7.1.2 (L R C LFE Lss Rss Lrs Rrs Lts Rts).
// Upmix : la partie correlee (voix, basse, batterie) reste devant ; l'ambiance non correlee est repartie autour.
// Ce n'est pas une separation d'instruments : aucun objet n'est invente.
#pragma once

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace sawtch
{
namespace stereoadm
{
using cf = std::complex<float>;
static constexpr int N = 4096, HOP = 1024, NCH = 10;
static constexpr double PI = 3.14159265358979323846;

inline void fft (std::vector<cf>& a, bool inv)
{
    static std::vector<cf> tw;
    if (tw.empty()) for (int i = 0; i < N / 2; ++i) tw.push_back (cf (std::polar (1.0, -2 * PI * i / N)));
    for (int i = 1, j = 0; i < N; ++i) { int b = N >> 1; for (; j & b; b >>= 1) j ^= b; j ^= b; if (i < j) std::swap (a[i], a[j]); }
    for (int len = 2; len <= N; len <<= 1)
        for (int i = 0; i < N; i += len)
            for (int k = 0; k < len / 2; ++k)
            {
                const cf w = inv ? std::conj (tw[k * (N / len)]) : tw[k * (N / len)];
                const cf u = a[i + k], v = a[i + k + len / 2] * w;
                a[i + k] = u + v; a[i + k + len / 2] = u - v;
            }
}

inline uint32_t rd32 (const uint8_t* p) { uint32_t v; std::memcpy (&v, p, 4); return v; }
inline uint16_t rd16 (const uint8_t* p) { uint16_t v; std::memcpy (&v, p, 2); return v; }

inline bool readStereo (const char* path, std::vector<float>& L, std::vector<float>& R, std::string& err)
{
    FILE* f = std::fopen (path, "rb");
    if (! f) { err = "fichier introuvable"; return false; }
    std::vector<uint8_t> b; uint8_t tmp[65536]; size_t n;
    while ((n = std::fread (tmp, 1, sizeof tmp, f)) > 0) b.insert (b.end(), tmp, tmp + n);
    std::fclose (f);
    if (b.size() < 12 || std::memcmp (&b[0], "RIFF", 4) || std::memcmp (&b[8], "WAVE", 4)) { err = "ce n'est pas un WAV"; return false; }
    int fmt = 0, ch = 0, bits = 0; uint32_t rate = 0;
    for (size_t p = 12; p + 8 <= b.size();)
    {
        const size_t sz = rd32 (&b[p + 4]), d = p + 8, len = std::min (sz, b.size() - d);
        if (! std::memcmp (&b[p], "fmt ", 4) && len >= 16)
        {
            fmt = rd16 (&b[d]); ch = rd16 (&b[d + 2]); rate = rd32 (&b[d + 4]); bits = rd16 (&b[d + 14]);
            if (fmt == 0xFFFE && len >= 26) fmt = rd16 (&b[d + 24]);
        }
        else if (! std::memcmp (&b[p], "data", 4))
        {
            if (ch != 2) { err = "le fichier doit etre stereo (2 canaux)"; return false; }
            if (rate != 48000) { err = "le fichier doit etre en 48 kHz (stereo_to_adm.command convertit tout seul)"; return false; }
            const int by = bits / 8;
            if (! ((fmt == 1 && (by == 2 || by == 3 || by == 4)) || (fmt == 3 && by == 4))) { err = "format WAV non gere (16/24/32 bits ou float 32)"; return false; }
            const size_t fr = len / (size_t) (2 * by); L.resize (fr); R.resize (fr);
            for (size_t i = 0; i < fr * 2; ++i)
            {
                const uint8_t* q = &b[d + i * (size_t) by]; float v;
                if (fmt == 3) std::memcpy (&v, q, 4);
                else { int32_t s = 0; std::memcpy ((uint8_t*) &s + (4 - by), q, (size_t) by); v = (float) (s / 2147483648.0); }
                if (! std::isfinite (v)) v = 0;
                (i & 1 ? R : L)[i / 2] = v;
            }
            if (fr == 0) { err = "fichier vide"; return false; }
            return true;
        }
        p = d + sz + (sz & 1);
    }
    err = "pas de donnees audio"; return false;
}

struct Biquad { double b0, b1, b2, a1, a2, z1 = 0, z2 = 0;
    double run (double x) { const double y = b0 * x + z1; z1 = b1 * x - a1 * y + z2; z2 = b2 * x - a2 * y; return y; } };

// Loudness integree BS.1770 (48 kHz) d'un repli 5.1.
struct Loudness
{
    static constexpr int C = 5; Biquad s[C], h[C]; double acc[C] {}; std::vector<double> q; int n = 0;
    Loudness() { for (int c = 0; c < C; ++c) { s[c] = { 1.53512485958697, -2.69169618940638, 1.19839281085285, -1.69065929318241, 0.73248077421585 };
                                               h[c] = { 1.0, -2.0, 1.0, -1.99004745483398, 0.99007225036621 }; } }
    void add (const double* x)
    {
        for (int c = 0; c < C; ++c) { const double y = h[c].run (s[c].run (x[c])); acc[c] += y * y; }
        if (++n == 4800) { double t = 0; for (int c = 0; c < C; ++c) { t += (c > 2 ? 1.41 : 1.0) * acc[c] / 4800; acc[c] = 0; } q.push_back (t); n = 0; }
    }
    double get() const
    {
        std::vector<double> b; for (size_t i = 0; i + 4 <= q.size(); ++i) b.push_back ((q[i] + q[i + 1] + q[i + 2] + q[i + 3]) / 4);
        auto mean = [&] (double g) { double t = 0; int k = 0; for (double v : b) if (v > g) { t += v; ++k; } return k ? t / k : 0.0; };
        const double m = mean (std::pow (10, (-70 + 0.691) / 10)); if (m <= 0) return -200;
        return -0.691 + 10 * std::log10 (mean (m * 0.1));
    }
};

inline std::string clock (double s) { char t[32]; const int m = (int) (s / 60); std::snprintf (t, sizeof t, "%02d:%02d:%08.5f", m / 60, m % 60, s - m * 60); return t; }

struct Spk { const char* label; const char* name; int x, y, z; };
static const Spk SPK[NCH] = {
    { "RC_L", "RoomCentricLeft", -1, 1, 0 }, { "RC_R", "RoomCentricRight", 1, 1, 0 }, { "RC_C", "RoomCentricCenter", 0, 1, 0 }, { "RC_LFE", "RoomCentricLFE", -1, 1, -1 },
    { "RC_Lss", "RoomCentricLeftSideSurround", -1, 0, 0 }, { "RC_Rss", "RoomCentricRightSideSurround", 1, 0, 0 },
    { "RC_Lrs", "RoomCentricLeftRearSurround", -1, -1, 0 }, { "RC_Rrs", "RoomCentricRightRearSurround", 1, -1, 0 },
    { "RC_Lts", "RoomCentricLeftTopSurround", -1, 0, 1 }, { "RC_Rts", "RoomCentricRightTopSurround", 1, 0, 1 } };

inline std::string axml (double dur)
{
    const std::string e = clock (dur); std::string x; char t[1024];
    auto add = [&] (const char* f, auto... a) { std::snprintf (t, sizeof t, f, a...); x += t; };
    x += "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<ebuCoreMain xmlns=\"urn:ebu:metadata-schema:ebuCore_2016\" xmlns:xsi=\"http://www.w3.org/2001/XMLSchema-instance\" "
         "xsi:schemaLocation=\"urn:ebu:metadata-schema:ebuCore_2016 ebucore.xsd\" xml:lang=\"en\">\n<coreMetadata><format><audioFormatExtended>\n";
    add ("<audioProgramme audioProgrammeID=\"APR_1001\" audioProgrammeName=\"Atmos_Master\" start=\"00:00:00.00000\" end=\"%s\"><audioContentIDRef>ACO_1001</audioContentIDRef></audioProgramme>\n", e.c_str());
    x += "<audioContent audioContentID=\"ACO_1001\" audioContentName=\"Music\"><audioObjectIDRef>AO_1001</audioObjectIDRef><dialogue mixedContentKind=\"0\">2</dialogue></audioContent>\n";
    add ("<audioObject audioObjectID=\"AO_1001\" audioObjectName=\"BED 7.1.2\" start=\"00:00:00.00000\" duration=\"%s\"><audioPackFormatIDRef>AP_00011001</audioPackFormatIDRef>", e.c_str());
    for (int c = 1; c <= NCH; ++c) add ("<audioTrackUIDRef>ATU_%08x</audioTrackUIDRef>", c);
    x += "</audioObject>\n<audioPackFormat audioPackFormatID=\"AP_00011001\" audioPackFormatName=\"AtmosCustomPackFormat1\" typeDefinition=\"DirectSpeakers\" typeLabel=\"0001\">";
    for (int c = 1; c <= NCH; ++c) add ("<audioChannelFormatIDRef>AC_0001%04x</audioChannelFormatIDRef>", 0x1000 + c);
    x += "</audioPackFormat>\n";
    for (int c = 1; c <= NCH; ++c)
    {
        const Spk& s = SPK[c - 1];
        add ("<audioChannelFormat audioChannelFormatID=\"AC_0001%04x\" audioChannelFormatName=\"%s\" typeDefinition=\"DirectSpeakers\" typeLabel=\"0001\">"
             "<audioBlockFormat audioBlockFormatID=\"AB_0001%04x_00000001\"><speakerLabel>%s</speakerLabel><cartesian>1</cartesian>"
             "<position coordinate=\"X\">%d.0000000000</position><position coordinate=\"Y\">%d.0000000000</position><position coordinate=\"Z\">%d.0000000000</position>"
             "</audioBlockFormat></audioChannelFormat>\n", 0x1000 + c, s.name, 0x1000 + c, s.label, s.x, s.y, s.z);
    }
    for (int c = 1; c <= NCH; ++c)
        add ("<audioStreamFormat audioStreamFormatID=\"AS_0001%04x\" audioStreamFormatName=\"PCM_%s\" formatDefinition=\"PCM\" formatLabel=\"0001\"><audioChannelFormatIDRef>AC_0001%04x</audioChannelFormatIDRef>"
             "<audioPackFormatIDRef>AP_00011001</audioPackFormatIDRef><audioTrackFormatIDRef>AT_0001%04x_01</audioTrackFormatIDRef></audioStreamFormat>\n", 0x1000 + c, SPK[c - 1].name, 0x1000 + c, 0x1000 + c);
    for (int c = 1; c <= NCH; ++c)
        add ("<audioTrackFormat audioTrackFormatID=\"AT_0001%04x_01\" audioTrackFormatName=\"PCM_%s\" formatDefinition=\"PCM\" formatLabel=\"0001\"><audioStreamFormatIDRef>AS_0001%04x</audioStreamFormatIDRef></audioTrackFormat>\n", 0x1000 + c, SPK[c - 1].name, 0x1000 + c);
    for (int c = 1; c <= NCH; ++c)
        add ("<audioTrackUID UID=\"ATU_%08x\" bitDepth=\"24\" sampleRate=\"48000\"><audioTrackFormatIDRef>AT_0001%04x_01</audioTrackFormatIDRef><audioPackFormatIDRef>AP_00011001</audioPackFormatIDRef></audioTrackUID>\n", c, 0x1000 + c);
    x += "</audioFormatExtended></format></coreMetadata>\n</ebuCoreMain>\n";
    if (x.size() & 1) x += '\n';
    return x;
}

struct Options { float amount = 1.0f, centre = 1.0f, lfe = 0.0f; double lufs = -18, surround = 6; bool keepLevel = false; };
struct Report { std::string err; double seconds = 0, lufsIn = 0, lufsOut = 0, peakDb = 0, gainDb = 0, chDb[NCH] {}; };

inline bool convert (const std::vector<float>& L, const std::vector<float>& R, const char* path, const Options& o_, Report& rep)
{
    const size_t fr = L.size(); const double dur = fr / 48000.0;
    if (fr * NCH * 3 > 0xF0000000ull) { rep.err = "fichier trop long"; return false; }

    std::vector<float> C (fr), AL (fr), AR (fr);
    std::vector<float> win (N); for (int i = 0; i < N; ++i) win[i] = (float) std::sqrt (0.5 - 0.5 * std::cos (2 * PI * i / N));
    using cd = std::complex<double>; std::vector<double> ll (N / 2 + 1), rr (N / 2 + 1); std::vector<cd> lr (N / 2 + 1); std::vector<cf> z (N), y (N), w (N);
    for (long long t = -(N - HOP); t < (long long) fr; t += HOP)
    {
        for (int i = 0; i < N; ++i) { const long long p = t + i; z[i] = p >= 0 && p < (long long) fr ? cf (L[p], R[p]) * win[i] : cf(); }
        fft (z, false);
        for (int k = 0; k <= N / 2; ++k)
        {
            const cf a = z[k], b = std::conj (z[(N - k) % N]), l = (a + b) * 0.5f, r = (a - b) * cf (0, -0.5f);
            const double s = 0.8;   // lissage ~100 ms
            ll[k] = s * ll[k] + (1 - s) * std::norm (cd (l)); rr[k] = s * rr[k] + (1 - s) * std::norm (cd (r)); lr[k] = s * lr[k] + (1 - s) * cd (l) * std::conj (cd (r));
            const double sum = ll[k] + rr[k] + 1e-20, dif = ll[k] - rr[k];
            const double amb = std::max (0.0, 0.5 * (sum - std::sqrt (dif * dif + 4 * std::norm (lr[k]))));   // puissance d'ambiance par canal
            const float hz = k * 48000.0f / N, up = std::clamp ((hz - 150) / 150, 0.0f, 1.0f);   // graves : toujours devant
            const cf al = l * (up * (float) std::sqrt (std::min (1.0, amb / (ll[k] + 1e-20)))), ar = r * (up * (float) std::sqrt (std::min (1.0, amb / (rr[k] + 1e-20))));
            const cf c = (l + r) * (0.5f * o_.centre * (float) std::clamp (2 * lr[k].real() / sum, 0.0, 1.0));
            // deux signaux reels par FFT inverse : (AL, AR) puis C
            y[k] = al + cf (0, 1) * ar; w[k] = c;
            if (k > 0 && k < N / 2) { y[N - k] = std::conj (al) + cf (0, 1) * std::conj (ar); w[N - k] = std::conj (c); }
        }
        fft (y, true); fft (w, true);
        for (int i = 0; i < N; ++i)
        {
            const long long p = t + i; if (p < 0 || p >= (long long) fr) continue;
            const float g = win[i] / (2.0f * N);   // somme des hann a 75 % de recouvrement = 2
            AL[p] += y[i].real() * g; AR[p] += y[i].imag() * g; C[p] += w[i].real() * g;
        }
    }

    // Ambiance : une part reste devant, le reste va aux cotes, a l'arriere et en haut, a puissance egale (+ --surround).
    const float take = 0.5f * o_.amount, each = (float) std::pow (10, o_.surround / 20) * std::sqrt ((1 - (1 - take) * (1 - take)) / 3);
    static const int DLY[6] = { 523, 601, 907, 1009, 701, 797 };   // 11 a 21 ms : l'image reste devant
    auto at = [] (const std::vector<float>& v, size_t i, int d) { return i >= (size_t) d ? v[i - (size_t) d] : 0.0f; };
    const float hp = (float) std::exp (-2 * PI * 400 / 48000);
    auto pass = [&] (auto&& sink)
    {
        float px[2] {}, py[2] {}; Biquad lp { 0, 0, 0, 0, 0 };
        { const double w0 = 2 * PI * 80 / 48000, al = std::sin (w0) / std::sqrt (2.0), c = std::cos (w0), a0 = 1 + al;
          lp.b0 = lp.b2 = (1 - c) / 2 / a0; lp.b1 = (1 - c) / a0; lp.a1 = -2 * c / a0; lp.a2 = (1 - al) / a0; }
        for (size_t i = 0; i < fr; ++i)
        {
            float o[NCH];
            o[0] = L[i] - C[i] - take * AL[i]; o[1] = R[i] - C[i] - take * AR[i]; o[2] = C[i] * (float) std::sqrt (2.0);
            o[3] = o_.lfe > 0 ? o_.lfe * (float) lp.run (0.5 * (L[i] + R[i])) : 0.0f;
            for (int c = 0; c < 6; ++c) o[4 + c] = each * at (c & 1 ? AR : AL, i, DLY[c]);
            for (int c = 0; c < 2; ++c) { const float v = o[8 + c]; py[c] = hp * (py[c] + v - px[c]); px[c] = v; o[8 + c] = py[c]; }
            sink (o, i);
        }
    };
    Loudness in, out; double peak = 0, pw[NCH] {};
    pass ([&] (const float* o, size_t i)
    {
        const double s = std::sqrt (0.5), a[5] = { L[i], R[i], 0, 0, 0 };
        const double b[5] = { o[0] + s * o[8], o[1] + s * o[9], o[2], o[4] + o[6] + s * o[8], o[5] + o[7] + s * o[9] };
        in.add (a); out.add (b);
        for (int c = 0; c < NCH; ++c) { peak = std::max (peak, (double) std::fabs (o[c])); pw[c] += (double) o[c] * o[c]; }
    });
    const double li = in.get(), lo = out.get();
    double gain = 1;
    if (! o_.keepLevel && lo > o_.lufs) gain = std::pow (10, (o_.lufs - lo) / 20);
    if (peak * gain > 0.891) gain = 0.891 / peak;

    FILE* f = std::fopen (path, "wb");
    if (! f) { rep.err = "impossible d'ecrire le fichier"; return false; }
    const std::string x = axml (dur); const uint32_t dataSz = (uint32_t) (fr * NCH * 3), chnaSz = 4 + 40 * NCH;
    auto p32 = [&] (uint32_t v) { std::fwrite (&v, 4, 1, f); }; auto p16 = [&] (uint16_t v) { std::fwrite (&v, 2, 1, f); };
    std::fwrite ("RIFF", 1, 4, f); p32 (4 + 24 + 8 + dataSz + 8 + (uint32_t) x.size() + 8 + chnaSz); std::fwrite ("WAVEfmt ", 1, 8, f);
    p32 (16); p16 (1); p16 (NCH); p32 (48000); p32 (48000 * NCH * 3); p16 (NCH * 3); p16 (24);
    std::fwrite ("data", 1, 4, f); p32 (dataSz);
    std::vector<uint8_t> buf;
    pass ([&] (const float* o, size_t i)
    {
        for (int c = 0; c < NCH; ++c) { const int32_t v = (int32_t) std::lrint (std::clamp (o[c] * gain, -1.0, 1.0) * 8388607); for (int s = 0; s < 24; s += 8) buf.push_back ((uint8_t) (v >> s)); }
        if (buf.size() > 1u << 20 || i + 1 == fr) { std::fwrite (buf.data(), 1, buf.size(), f); buf.clear(); }
    });
    std::fwrite ("axml", 1, 4, f); p32 ((uint32_t) x.size()); std::fwrite (x.data(), 1, x.size(), f);
    std::fwrite ("chna", 1, 4, f); p32 (chnaSz); p16 (NCH); p16 (NCH);
    for (int c = 1; c <= NCH; ++c)
    {
        char id[64]; p16 ((uint16_t) c); std::snprintf (id, sizeof id, "ATU_%08xAT_0001%04x_01AP_00011001", c, 0x1000 + c); std::fwrite (id, 1, 38 - 1, f); std::fputc (0, f);
    }
    const bool bad = std::ferror (f) != 0; if (std::fclose (f) != 0 || bad) { rep.err = "erreur d'ecriture (disque plein ?)"; return false; }

    rep.seconds = dur; rep.lufsIn = li; rep.gainDb = 20 * std::log10 (gain); rep.lufsOut = lo + rep.gainDb; rep.peakDb = 20 * std::log10 (peak * gain + 1e-12);
    for (int c = 0; c < NCH; ++c) rep.chDb[c] = 10 * std::log10 (pw[c] / (double) fr * gain * gain + 1e-20);
    return true;
}
}  // namespace stereoadm
}  // namespace sawtch
