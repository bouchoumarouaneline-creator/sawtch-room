// SAWTCH ADM - timecode MIDI (MTC) envoye par Nuendo : lecture, et lecteur de fichier qui le suit.
// MtcReader : thread MIDI -> position lissee a n'importe quelle heure.   Chaser : cale le Player sur cette position.
#pragma once

#include "AdmLive.h"
#include "AdmPlayer.h"

namespace sawtch
{
namespace adm
{
// cadence : 0 = 24, 1 = 25, 2 = 30 drop, 3 = 30 (codes MTC), 4 = 50, 5 = 60. MTC ne connait pas 50 et 60 : Nuendo les envoie avec le code 0 et des images
// jusqu'a 59, c'est la vitesse des messages qui les distingue. "pull" = cadence / 1,001 (23,976, 24,98, 29,97, 59,94), lui aussi mesure
struct Timecode
{
    int h = 0, m = 0, s = 0, f = 0;
    static int base (int code) { static constexpr int b[] = { 24, 25, 30, 30, 50, 60 }; return b[code]; }
    static double fps (int code, bool pull) { return base (code) / (pull ? 1.001 : 1.0); }
    static const char* name (int code, bool pull) 
    {
        static constexpr const char* n[][2] = { { "24", "23.976" }, { "25", "24.98" }, { "30 DF", "29.97 DF" }, { "30", "29.97" }, { "50", "49.95" }, { "60", "59.94" } };
        return n[code][pull ? 1 : 0];
    }
    static long day (int code) { return code == 2 ? 2589408L : 86400L * base (code); }
    long frames (int code) const
    {
        const int b = base (code); const long mm = 60L * h + m, n = (mm * 60 + s) * b + std::min (f, b - 1);
        return code == 2 ? n - 2 * (mm - mm / 10) : n;
    }
    static Timecode from (long n, int code)
    {
        const long d = day (code), b = base (code); n = ((n % d) + d) % d;
        if (code == 2) { const long t = n / 17982, r = n % 17982; n += 18 * t + (r >= 2 ? 2 * ((r - 2) / 1798) : 0); }
        return { (int) (n / (b * 3600)), (int) (n / (b * 60) % 60), (int) (n / b % 60), (int) (n % b) };
    }
    std::string text (int code = 3) const { char t[16]; std::snprintf (t, sizeof t, "%02d:%02d:%02d%c%02d", h % 100, m % 100, s % 100, code == 2 ? ';' : ':', f % 100); return t; }
    static bool parse (const char* t, Timecode& o)   // hh:mm:ss:ff, hh:mm:ss ; separateurs : ; .
    {
        int v[4] = { 0, 0, 0, 0 }, k = 0, dig = 0;
        for (; *t; ++t)
        {
            if (*t >= '0' && *t <= '9') { if (++dig > 2) return false; v[k] = v[k] * 10 + (*t - '0'); }
            else if ((*t == ':' || *t == ';' || *t == '.') && dig && k < 3) { ++k; dig = 0; }
            else return false;
        }
        if (k < 2 || ! dig || v[0] > 23 || v[1] > 59 || v[2] > 59 || v[3] > 59) return false;
        o = { v[0], v[1], v[2], v[3] }; return true;
    }
};

class MtcReader
{
public:
    struct State { bool seen = false, run = false, pull = false; int code = 1; double frames = 0; std::uint32_t locates = 0; double fps() const { return Timecode::fps (code, pull); } };
    static constexpr double kStop = 0.12;   // sans quart d'image pendant ce temps : arrete

    // ce que la derniere session a appris, a garder d'un lancement a l'autre : bits 0 a 5 = pull de chaque cadence, bits 6-7 = cadence du code 0 (24, 50, 60)
    static constexpr unsigned kMemory = 1u << 2;
    void setMemory (unsigned v) { const std::lock_guard<std::mutex> g (m); mem = v & 63u; zero = (v >> 6 & 3u) == 1 ? 4 : (v >> 6 & 3u) == 2 ? 5 : 0; st.pull = mem >> st.code & 1u; }
    unsigned memory() const { const std::lock_guard<std::mutex> g (m); return mem | (zero == 4 ? 64u : zero == 5 ? 128u : 0u); }
    // thread MIDI ; host = heure (s) du paquet
    void feed (const std::uint8_t* p, size_t n, double host)
    {
        const std::lock_guard<std::mutex> g (m);
        for (size_t i = 0; i < n; ++i)
        {
            const std::uint8_t b = p[i];
            if (b >= 0xF8) continue;                      // temps reel : peut tomber n'importe ou
            if (quarter) { quarter = false; if (b < 0x80) { piece (b, host); continue; } }
            if (b == 0xF0) { sx.assign (1, b); continue; }
            if (! sx.empty())
            {
                if (b == 0xF7) { full (host); sx.clear(); continue; }
                if (b < 0x80) { if (sx.size() < 16) sx.push_back (b); continue; }
                sx.clear();
            }
            quarter = b == 0xF1;
        }
    }
    State at (double host) const
    {
        const std::lock_guard<std::mutex> g (m);
        State s = st; s.run = locked && host - last < kStop;
        s.frames = s.run ? (host - off) / qd() / 4 : pos;
        return s;
    }

private:
    double qd() const { return 0.25 / st.fps(); }
    void setCode (int c) { if (c != st.code) { st.code = c; st.pull = mem >> c & 1u; } }
    // code 0 : 24, 50 ou 60, d'apres l'ecart moyen des derniers messages (10,4, 5 ou 4,2 ms) ; une image >= 50 ne peut etre que 60
    int real (int wire, int f)
    {
        if (wire != 0) return wire;
        const double d = (when[(size_t) ((heard - 1) % kSpan)] - when[(size_t) (heard > kSpan ? heard % kSpan : 0)]) / (double) (std::min (heard, kSpan) - 1);
        zero = f >= 50 || d < 0.25 / 55 ? 5 : f >= 24 || d < 0.25 / 35 ? 4 : 0;
        return zero;
    }
    void piece (std::uint8_t b, double host)
    {
        const int k = b >> 4;
        if (std::fabs (host - last) > 0.05) heard = 0;
        when[(size_t) (heard++ % kSpan)] = host;
        if (tail > 0)   // Nuendo date ses messages a l'avance : apres l'arret, la suite de l'ancienne lecture arrive encore
        {
            if (host < tail && k == want && std::fabs (host - last) < 0.05) { last = host; want = (k + 1) & 7; return; }
            tail = 0; want = -1;
        }
        const bool next = k == want && host - last < 0.5;
        last = host; want = (k + 1) & 7;
        if (! next) { run = 0; locked = false; }
        nib[k] = b & 15;
        if (k == 0) from0 = true; else if (! next) from0 = false;
        ++run; ++q;
        if (locked) measure (host);
        if (k != 7 || ! from0 || run < 8) return;
        if (heard < 8) return;
        const Timecode t { ((nib[7] & 1) << 4) | nib[6], ((nib[5] & 3) << 4) | nib[4], ((nib[3] & 3) << 4) | nib[2], ((nib[1] & 3) << 4) | nib[0] };
        const int code = real ((nib[7] >> 1) & 3, t.f);
        if (t.h > 23 || t.m > 59 || t.s > 59 || t.f >= Timecode::base (code)) { locked = false; return; }
        const long now = t.frames (code) * 4 + 7;        // l'heure lue etait celle du premier des huit messages
        if (! locked || now != q || code != st.code) { setCode (code); q = now; n = 0; bad = 0; locked = true; measure (host); }
        st.seen = true;
    }
    // heure du quart d'image 0, moyennee : les messages arrivent par paquets, pas a l'instant exact
    void measure (double host)
    {
        const double e = host - (double) q * qd();
        if (n == 0) { off = e; sx1 = sy = sxx = sxy = syy = 0; q0 = q; h0 = host; }
        else if (std::fabs (e - off) > 0.05) { if (++bad >= 8) { n = 0; bad = 0; } return; }
        bad = 0; ++n; off += (e - off) / (double) std::min (n, 100L);
        pos = (double) q / 4;
        const double x = (double) (q - q0), y = host - h0; sx1 += x; sy += y; sxx += x * x; sxy += x * y; syy += y * y;
        if (n >= 400 && n % 100 == 0 && st.code != 4) speed();
    }
    void speed()
    {
        const double N = (double) n, dx = sxx - sx1 * sx1 / N, dxy = sxy - sx1 * sy / N, dy = syy - sy * sy / N, a = dxy / dx;
        const double err = 5 * std::sqrt (std::max (0.0, dy - a * dxy) / (N - 2) / dx), one = 0.25 / Timecode::base (st.code), mid = one * 1.0005;
        if (std::fabs (a - mid) <= err || std::fabs (a - mid) > one * 0.002) return;
        const bool p = a > mid;
        if (p != st.pull) { const double b = qd(); st.pull = p; mem ^= 1u << st.code; off += (double) q * (b - qd()); }
    }
    void full (double host)   // position envoyee a l'arret : F0 7F id 01 01 hh mm ss ff F7
    {
        if (sx.size() != 9 || sx[1] != 0x7F || sx[3] != 1 || sx[4] != 1) return;
        int code = (sx[5] >> 5) & 3; const Timecode t { sx[5] & 31, sx[6], sx[7], sx[8] };
        if (code == 0) { if (t.f >= 50 || (t.f >= 24 && zero == 0)) zero = 5; code = zero; }   // a l'arret, pas de vitesse : la derniere cadence connue
        if (t.h > 23 || t.m > 59 || t.s > 59 || t.f >= Timecode::base (code)) return;
        setCode (code);
        pos = (double) t.frames (code); tail = locked ? host + 0.15 : 0; locked = from0 = false; run = 0; if (tail <= 0) want = -1; st.seen = true; ++st.locates;
    }

    mutable std::mutex m; State st;
    std::vector<std::uint8_t> sx; bool quarter = false, from0 = false, locked = false;
    static constexpr long kSpan = 32; std::array<double, (size_t) kSpan> when {}; long heard = 0; unsigned mem = kMemory; int zero = 0;
    int nib[8] {}, want = -1, run = 0, bad = 0; long q = 0, q0 = 0, n = 0;
    double last = -1e9, tail = 0, off = 0, pos = 0, h0 = 0, sx1 = 0, sy = 0, sxx = 0, sxy = 0, syy = 0;
};

// Suit le timecode : depart cale a l'echantillon, puis correction douce de l'ecart d'horloge (meme methode que le direct).
// Sans timecode, le son est exactement celui du Player.
class Chaser
{
public:
    Chaser (Player& player, const MtcReader& reader, double rate, bool threaded = true) : p (player), mtc (reader), fs (rate), bl (kBuf), br (kBuf), tl (kBuf), tr (kBuf)
    {
        if (threaded) th = std::thread ([this] { while (! quit) { poll (clock()); std::this_thread::sleep_for (std::chrono::milliseconds (5)); } });
    }
    ~Chaser() { quit = true; if (th.joinable()) th.join(); }
    Chaser (const Chaser&) = delete;
    Chaser& operator= (const Chaser&) = delete;

    void setOn (bool b) { on = b; }
    bool active() const { return busy.load(); }            // le timecode commande : ni lecture ni position a la main
    double errorMs() const { return errNow.load(); }
    // timecode du debut du fichier : heure lue (hh:mm:ss:ff) ou secondes depuis minuit (bext)
    void setStart (const Timecode& t) { const std::lock_guard<std::mutex> g (sm); start = t; startSec = -1; moved = true; }
    void setStartSeconds (double s) { const std::lock_guard<std::mutex> g (sm); startSec = s; moved = true; }

    // position voulue (echantillons, peut etre negative) pour un etat du timecode
    double wanted (const MtcReader::State& s) const
    {
        const std::lock_guard<std::mutex> g (sm);
        const double day = (double) Timecode::day (s.code), a = startSec >= 0 ? startSec * s.fps() : (double) start.frames (s.code);
        double d = s.frames - a; if (d < -day / 2) d += day; else if (d > day / 2) d -= day;
        return d / s.fps() * fs;
    }

    // toutes les 5 ms, un seul thread
    void poll (double now)
    {
        const auto s = mtc.at (now); const bool run = on && s.run; const double w = wanted (s), len = (double) p.length();
        busy = run || st != Free;
        if (run) { seq.fetch_add (1); mapP.store (w); mapH.store (now); seq.fetch_add (1); }
        const unsigned b = beat.load(); if (b != beat0) { beat0 = b; beatAt = now; }
        const auto inside = [&] { return run && w < len; };
        const auto rest = [&] { return (std::uint64_t) std::llround (std::max (0.0, std::min (len, w))); };
        switch (st.load())
        {
            case Free:
                if (run) go (Free, p.playing() ? Release : Hold);
                else if (on && s.seen && (s.locates != loc || moved.exchange (false)) && ! p.playing()) p.seek (rest());
                loc = s.locates; stage = 0; break;
            case Release: if (now - beatAt > 0.1) go (Release, Hold); stage = 0; break;   // carte son arretee
            case Hold:
                if (stage == 0) { p.setPlaying (false); t0 = now; stage = 1; }
                else if (stage == 1 && now - t0 > 0.02)
                {
                    if (! run) { p.seek (rest()); moved = false; go (Hold, Free); }
                    else if (! inside()) { if (p.position() < p.length()) p.seek (p.length()); }
                    else { aim = std::floor (w < 0 ? 0.0 : w + lead * fs); if (aim < len) { p.seek ((std::uint64_t) aim); stage = 2; } }
                }
                else if (stage == 2)
                {
                    if (! inside() || off (w)) stage = 0;
                    else if (p.ready()) { p.setPlaying (true); lost = false; go (Hold, Armed); }
                }
                break;
            case Armed:
                stage = 0;
                if (lost.exchange (false)) { lead = std::min (1.0, lead * 1.6); go (Armed, Hold); }
                else if (! inside() || off (w)) go (Armed, Hold);
                break;
            case Run:
                stage = 0;
                if (! inside() || lost.exchange (false)) go (Run, Release);
                break;
        }
    }

    // thread audio ; host = heure (s) de sortie du premier echantillon
    void render (float* L, float* R, int n, double host)
    {
        while (n > kBlk) { block (L, R, kBlk, host); L += kBlk; R += kBlk; n -= kBlk; host += kBlk / fs; }
        if (n > 0) block (L, R, n, host);
        beat.fetch_add (1);
    }
    bool loading() const { return st == Hold && stage == 2; }   // tests

private:
    enum St { Free, Release, Hold, Armed, Run };
    static constexpr int kBlk = 1024, kBuf = 8192, kHalf = LiveInterp::kTaps / 2;
#if defined(__APPLE__)
    static double clock() { static const double k = [] { mach_timebase_info_data_t i; mach_timebase_info (&i); return 1e-9 * i.numer / i.denom; }(); return (double) mach_absolute_time() * k; }   // la meme horloge que CoreAudio et CoreMIDI
#else
    static double clock() { return std::chrono::duration<double> (std::chrono::steady_clock::now().time_since_epoch()).count(); }
#endif
    bool go (int a, int b) { return st.compare_exchange_strong (a, b); }
    bool off (double w) const { return aim > 0 ? std::fabs (aim - w) > 1.5 * fs : w > 1.5 * fs; }   // le timecode a saute pendant l'attente

    bool want (double host, double& w) const
    {
        for (int i = 0; i < 100; ++i)
        {
            const auto a = seq.load(); if (a == 0) return false; if (a & 1) continue;
            const double x = mapP.load(), h = mapH.load();
            if (seq.load() == a) { w = x + (host - h) * fs; return true; }
        }
        return false;
    }
    void block (float* L, float* R, int n, double host)
    {
        int s = st.load(), i0 = 0;
        if (s == Free) { env = 1; fifo = false; p.pull (L, R, n); return; }
        if (s == Hold)
        {
            if (! p.playing()) p.pull (tl.data(), tr.data(), n);   // le fondu interne du lecteur se termine, sans etre entendu
            silent (L, R, n); fifo = false; env = 0; return;
        }
        if (s == Armed)
        {
            double w = 0; const double k = want (host, w) ? std::round (aim - w) : 1e12;
            if (k >= n) { silent (L, R, n); return; }
            if (k < -3000) { lost = true; silent (L, R, n); return; }
            for (int skip = Renderer::kLatency + (int) std::max (0.0, -k); skip > 0;) { const int c = std::min (skip, kBlk); p.pull (tl.data(), tr.data(), c); skip -= c; }
            have = kHalf - 1; std::fill_n (bl.begin(), have, 0.0f); std::fill_n (br.begin(), have, 0.0f); rp = have;
            fifo = true; env = 0; avg = 0; fix = false; i0 = (int) std::max (0.0, k); silent (L, R, i0); if (! go (Armed, Run)) { silent (L, R, n); return; }
            s = Run;
        }
        if (fifo) read (L + i0, R + i0, n - i0, host + i0 / fs); else p.pull (L, R, n);
        const float d = s == Run ? 1.0f / 480.0f : -1.0f / 480.0f;
        if (env < 1.0f || d < 0) for (int i = i0; i < n; ++i) { env = std::max (0.0f, std::min (1.0f, env + d)); L[i] *= env; R[i] *= env; }
        if (s == Release && env <= 0) go (Release, Hold);
    }
    void read (float* L, float* R, int n, double host)
    {
        double step = 1.0;
        if (fix) step += std::max (-0.001, std::min (0.001, 0.5 * avg / fs));
        const int need = (int) std::ceil (rp + n * step) + kHalf + 1 - have;
        if (need > 0) { p.pull (&bl[(size_t) have], &br[(size_t) have], need); have += need; }
        double w = 0;
        if (want (host, w))
        {
            const double e = w - ((double) p.next() - (have - rp));   // ce qui doit sortir moins ce qui sort
            if (std::fabs (e) > 0.04 * fs) lost = true;
            avg += (e - avg) * std::min (1.0, n / fs / 0.5); errNow = avg / fs * 1e3;
            if (std::fabs (avg) > 0.001 * fs) fix = true; else if (std::fabs (avg) < 0.0001 * fs) fix = false;
        }
        std::array<float, LiveInterp::kTaps> c;
        for (int i = 0; i < n; ++i, rp += step)
        {
            const int k = (int) rp; const double f = rp - k;
            if (f == 0) { L[i] = bl[(size_t) k]; R[i] = br[(size_t) k]; continue; }   // sans correction : intact
            interp.at (f, c.data()); float l = 0, r = 0; const float *a = &bl[(size_t) (k - kHalf + 1)], *b = &br[(size_t) (k - kHalf + 1)];
            for (int j = 0; j < LiveInterp::kTaps; ++j) { l += c[(size_t) j] * a[j]; r += c[(size_t) j] * b[j]; }
            L[i] = l; R[i] = r;
        }
        const int cut = (int) rp - kHalf + 1;
        if (cut > 0) { std::copy (bl.begin() + cut, bl.begin() + have, bl.begin()); std::copy (br.begin() + cut, br.begin() + have, br.begin()); have -= cut; rp -= cut; }
    }
    static void silent (float* L, float* R, int n) { std::fill_n (L, n, 0.0f); std::fill_n (R, n, 0.0f); }

    Player& p; const MtcReader& mtc; const double fs;
    mutable std::mutex sm; Timecode start; double startSec = -1; std::atomic<bool> moved { false };
    std::atomic<bool> on { true }, busy { false }, lost { false }, quit { false };
    std::atomic<int> st { Free }; int stage = 0; double t0 = 0, lead = 0.15, beatAt = 0; std::atomic<double> aim { 0 }; std::uint32_t loc = 0; unsigned beat0 = 0;   // thread de poll
    std::atomic<unsigned> beat { 0 }; std::atomic<std::uint32_t> seq { 0 }; std::atomic<double> mapP { 0 }, mapH { 0 }, errNow { 0 };
    std::vector<float> bl, br, tl, tr; int have = 0; double rp = 0, avg = 0; bool fifo = false, fix = false; float env = 1; LiveInterp interp;   // thread audio
    std::thread th;
};
}  // namespace adm
}  // namespace sawtch
