// SAWTCH ADM - ecoute en direct : 128 canaux du cable SAWTCH 128 -> binaural.
// Canaux 1-10 = bed 7.1.2, 11-128 = objets ; un canal 1-10 dont une position arrive devient un objet.
// feed()  : thread audio du cable.   Thread de rendu : blocs de 256.   pull() : thread audio du casque.
// Le cable et la carte son n'ont pas la meme horloge : pull() relit a une vitesse tres legerement corrigee (quelques ppm).
#pragma once

#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <thread>
#if defined(__APPLE__)
 #include <dispatch/dispatch.h>
 #include <mach/mach.h>
 #include <mach/mach_time.h>
 #include <mach/thread_policy.h>
#endif

#include "AdmSpeakers.h"
#include "HeadphoneEQ.h"

namespace sawtch
{
namespace adm
{
constexpr int kLiveChannels = 128, kLiveBed = 10;

struct LiveBed { const char* name; float x, y, z; };
inline const LiveBed& liveBed (int c)
{
    static const LiveBed t[kLiveBed] = { { "RC_L", -1, 1, 0 }, { "RC_R", 1, 1, 0 }, { "RC_C", 0, 1, 0 }, { "RC_LFE", -1, 1, -1 }, { "RC_Lss", -1, 0, 0 },
        { "RC_Rss", 1, 0, 0 }, { "RC_Lrs", -1, -1, 0 }, { "RC_Rrs", 1, -1, 0 }, { "RC_Lts", -1, 0, 1 }, { "RC_Rts", 1, 0, 1 } };
    return t[c];
}

// azimut et elevation dans un seul mot : jamais une moitie de l'ancienne position
struct LivePlaces
{
    std::array<std::atomic<std::uint64_t>, kLiveChannels> v;
    std::array<std::atomic<std::uint64_t>, kLiveChannels> xyz;   // la meme position en x, y, z (21 bits chacun)
    LivePlaces() { for (auto& a : v) a.store (0); for (int c = 0; c < kLiveChannels; ++c) setCube (c, 0, 1, 0); }
    static std::uint64_t pack (float a) { return (std::uint64_t) std::lround ((std::isfinite (a) ? std::max (-1.0f, std::min (1.0f, a)) : 0.0f) * 1000000.0f + 1000000.0f); }
    static float unpack (std::uint64_t a) { return ((float) (a & 0x1FFFFF) - 1000000.0f) / 1000000.0f; }
    void setCube (int c, float x, float y, float z) { xyz[(size_t) c].store (pack (x) | (pack (y) << 21) | (pack (z) << 42)); }
    void getCube (int c, float& x, float& y, float& z) const { const auto a = xyz[(size_t) c].load(); x = unpack (a); y = unpack (a >> 21); z = unpack (a >> 42); }
    void set (int c, float az, float el) { std::uint32_t a, e; std::memcpy (&a, &az, 4); std::memcpy (&e, &el, 4); v[(size_t) c].store (((std::uint64_t) a << 32) | e); }
    void get (int c, float& az, float& el) const { const auto x = v[(size_t) c].load(); const std::uint32_t a = (std::uint32_t) (x >> 32), e = (std::uint32_t) x; std::memcpy (&az, &a, 4); std::memcpy (&el, &e, 4); }
};

class LiveFile : public File
{
public:
    LiveFile (double rate, std::uint32_t bedAsObject, const LivePlaces& p) : places (p)
    {
        w.channels = kLiveChannels; w.rate = (uint32_t) std::lround (rate); w.bits = 32; frames = ~0ull;
        for (int c = 0; c < kLiveChannels; ++c)
        {
            Item t; t.index = c; t.chan = &none;
            t.isObject = c >= kLiveBed || ((bedAsObject >> c) & 1);
            t.name = t.isObject ? std::to_string (c + 1) : liveBed (c).name;
            t.lfe = ! t.isObject && c == 3;
            items.push_back (std::move (t));
        }
    }
    const float* block = nullptr;   // n trames entrelacees, pose par le moteur avant chaque rendu
    void read (std::uint64_t, int n, std::vector<std::vector<float>>& pcm) override
    {
        for (int c = 0; c < kLiveChannels; ++c)
        {
            float* o = pcm[(size_t) c].data(); const float* i = block + c;
            for (int k = 0; k < n; ++k) { const float x = i[k * kLiveChannels]; o[k] = std::isfinite (x) ? x : 0.0f; }
        }
    }
    bool live() const override { return true; }
    void place (size_t item, float& az, float& el) const override { places.get ((int) item, az, el); }
    void cube (size_t item, float& x, float& y, float& z) const override { places.getCube ((int) item, x, y, z); }

private:
    Chan none;
    const LivePlaces& places;
};

// lecture entre deux echantillons : sinus cardinal fenetre (Kaiser), 64 points
class LiveInterp
{
public:
    static constexpr int kTaps = 64, kPhases = 512;
    LiveInterp() : t ((size_t) ((kPhases + 1) * kTaps))
    {
        const double pi = 3.14159265358979323846, beta = 9.0;
        auto i0 = [] (double x) { double s = 1, k = 1; for (int i = 1; i < 40; ++i) { k *= (x / 2 / i) * (x / 2 / i); s += k; } return s; };
        for (int p = 0; p <= kPhases; ++p)
        {
            double sum = 0; std::array<double, kTaps> h;
            for (int i = 0; i < kTaps; ++i)
            {
                const double x = (double) (i - kTaps / 2 + 1) - (double) p / kPhases, u = x / (kTaps / 2);
                h[(size_t) i] = std::fabs (u) >= 1 ? 0.0 : (std::fabs (x) < 1e-12 ? 1.0 : std::sin (pi * x) / (pi * x)) * i0 (beta * std::sqrt (1 - u * u)) / i0 (beta);
                sum += h[(size_t) i];
            }
            for (int i = 0; i < kTaps; ++i) t[(size_t) (p * kTaps + i)] = (float) (h[(size_t) i] / sum);
        }
    }
    // coefficients pour la fraction f (0..1) ; le premier point est a floor(position) - kTaps/2 + 1
    void at (double f, float* c) const
    {
        const double q = f * kPhases; const int p = std::min (kPhases - 1, (int) q); const float w = (float) (q - p);
        const float *a = &t[(size_t) (p * kTaps)], *b = a + kTaps;
        for (int i = 0; i < kTaps; ++i) c[i] = a[i] + (b[i] - a[i]) * w;
    }
private:
    std::vector<float> t;
};

class LiveEngine
{
public:
    static constexpr int kBlk = 256, kIn = 8192, kOut = 16384;

    // hrtf : a la frequence du cable, doit rester valide. threaded = false : les essais appellent step() eux-memes
    // speakers : format des enceintes (AdmSpeakers.h), nullptr = binaural
    LiveEngine (double sampleRate, const HrtfSet* hrtf, bool threaded = true, const Layout* speakers = nullptr)
        : fs (sampleRate), set (hrtf), spk (speakers), nOut (speakers ? speakers->channels : 2), in ((size_t) kIn * kLiveChannels, 0.0f), ol (kOut, 0.0f), orr (kOut, 0.0f), ring ((size_t) (nOut > 2 ? kOut * nOut : 0), 0.0f)
    {
        for (auto& t : trim) t.store (1.0f);
        trimNow.fill (1.0f);
        for (auto& g : gain) g.store (1.0f);
        cur = make();
        eq.prepare (fs); eq.setCoeffs (flatCoeffs());
#if defined(__APPLE__)
        wake = dispatch_semaphore_create (0);
#endif
        if (threaded) th = std::thread ([this] { run(); });
    }
    ~LiveEngine() { quit = true; signal(); if (th.joinable()) th.join(); }
    LiveEngine (const LiveEngine&) = delete;
    LiveEngine& operator= (const LiveEngine&) = delete;

    // ---- reglages, de n'importe quel thread sauf audio
    void setPlace (int c, float x, float y, float z)
    {
        if (c < 0 || c >= kLiveChannels) return;
        float az, el, d; cartToPolar (x, y, z, az, el, d); places.set (c, az, el); places.setCube (c, x, y, z);
        if (c < kLiveBed) wantMask.fetch_or (1u << c);
    }
    void refresh() { if (wantMask.load() != mask) swap (set); }      // thread principal : un canal du bed est devenu un objet
    std::uint32_t bedAsObject() const { return mask; }
    void setHrtf (const HrtfSet* h) { swap (h); }
    void setEq (const EqCoeffs& c) { const std::lock_guard<std::mutex> g (m); newEq = c; hasEq = true; }
    void setGain (int c, float g) { if (c >= 0 && c < kLiveChannels) gain[(size_t) c].store (g); }
    void setVolume (float v) { vol.store (v); }
    float level (int c) const { return lev[(size_t) c].load (std::memory_order_relaxed); }
    float takePeak (int c) { return peak[c].exchange (0.0f); }
    float takeBus (int c) { return bus[c].exchange (0.0f); }   // niveaux 7.1.2 du mix (ordre de Layout), avant volume et correction casque
    int underruns() const { return under.load(); }       // coupures a la sortie
    int lost() const { return drop.load(); }             // trous a l'entree ou rendu trop lent
    double rate() const { return fs; }
    double lagSeconds() const { return lagNow.load(); }  // entre l'arrivee du son du cable et sa sortie au casque
    double drift() const { return ppm.load(); }

    // ---- thread audio du cable : n trames entrelacees de 128 canaux ; heure (s) du premier echantillon, sample = horloge du cable
    void feed (const float* x, int n, double sample, double host)
    {
        std::uint64_t w = wr.load (std::memory_order_relaxed);
        if (fed)
        {
            const double gap = sample - nextSample;
            if (gap > 0.5 && gap < kIn / 2) { drop.fetch_add (1); w = put (nullptr, (int) std::lround (gap), w); }   // la suite reste a sa place
            else if (std::fabs (gap) > 0.5) drop.fetch_add (1);
        }
        const std::uint64_t first = w;
        w = put (x, n, w);
        seq.fetch_add (1, std::memory_order_acq_rel); mapS.store ((double) first); mapH.store (host); seq.fetch_add (1, std::memory_order_acq_rel);
        fed = true; nextSample = sample + n;
        wr.store (w, std::memory_order_release);
        signal();
    }

    // ---- thread audio de la sortie ; host = heure (s) de sortie du premier echantillon
    void pull (float* L, float* R, int n, double host) { float* o[2] = { L, R }; pull (o, n, host); }   // casque
    // o : un tampon par canal de sortie (outputs()) ; nullptr = haut-parleur sans sortie
    void pull (float* const* o, int n, double host)
    {
        const std::uint64_t have = done.load (std::memory_order_acquire);
        double s0 = 0, h0 = 0; const bool timed = stamp (s0, h0);
        const double here = s0 + (host - h0) * fs;
        const float v = vol.load();
        if (spk && first) { volNow = v; for (int d = 0; d < nOut; ++d) trimNow[(size_t) d] = trim[(size_t) d].load(); first = false; }   // enceintes : jamais un depart plus fort que le volume choisi
        double step = 1.0;
        if (! play && timed && have >= (std::uint64_t) (n + kBlk + kSpare + extra + LiveInterp::kTaps))
        {
            rp = (double) (have - (std::uint64_t) (n + kBlk + kSpare + extra + LiveInterp::kTaps / 2)); target = here - rp; play = true; fade = 0;
        }
        else if (play && timed)
        {
            const double err = here - target - rp;
            if (std::fabs (err) > 4096) { stop(); }
            else { step = 1.0 + std::max (-0.002, std::min (0.002, kPull * err / fs)); ppm.store ((step - 1.0) * 1e6); lagNow.store ((here - rp) / fs); }
        }
        const int want = testWant.exchange (-1); if (want >= 0 && want < 256) testLeft = 0;   // arret, en fondu
        else if (want >= 0) { testCh = want & 255; testGain = 0; seed = 1; pk0 = pk1 = pk2 = low0 = low1 = 0; /* meme bruit, donc meme niveau, sur chaque haut-parleur */ testLeft = (int) ((want >> 8) * fs); }
        std::array<float, 2> pk {}; std::array<float, LiveInterp::kTaps> c;
        for (int i = 0; i < n; ++i)
        {
            std::array<float, kMaxSpeakers> x {};
            if (play)
            {
                const auto k = (std::uint64_t) rp;
                if (k + LiveInterp::kTaps / 2 >= have) { under.fetch_add (1); extra = std::min (4096, extra + kBlk / 2); stop(); }
                else
                {
                    interp.at (rp - (double) k, c.data());
                    const std::uint64_t a = k + kOut - LiveInterp::kTaps / 2 + 1;
                    if (nOut == 2)   // casque : exactement le meme calcul qu'avant les enceintes
                    {
                        float l = 0, r = 0;
                        for (int j = 0; j < LiveInterp::kTaps; ++j) { const auto q = (size_t) ((a + (std::uint64_t) j) % kOut); l += c[(size_t) j] * ol[q]; r += c[(size_t) j] * orr[q]; }
                        fade = std::min (1.0f, fade + 1.0f / 480.0f); l *= fade; r *= fade; x[0] = l; x[1] = r;
                    }
                    else
                    {
                        for (int j = 0; j < LiveInterp::kTaps; ++j) { const float* q = &ring[(size_t) ((a + (std::uint64_t) j) % kOut) * (size_t) nOut]; for (int d = 0; d < nOut; ++d) x[(size_t) d] += c[(size_t) j] * q[d]; }
                        fade = std::min (1.0f, fade + 1.0f / 480.0f); for (int d = 0; d < nOut; ++d) x[(size_t) d] *= fade;
                    }
                    rp += step;
                }
            }
            volNow += (v - volNow) * 0.002f;
            const float hiss = testing();
            for (int d = 0; d < nOut; ++d)
            {
                const auto u = (size_t) d;
                tail[u] *= 0.99f;   // apres une coupure : pas de clic
                last[u] = x[u] + tail[u];
                float y = last[u] * volNow;
                if (testMix < 1.0f) y *= testMix;
                if (d == testCh && testGain > 0.0f) y += hiss * testGain * volNow;
                if (spk) { trimNow[u] += (trim[u].load (std::memory_order_relaxed) - trimNow[u]) * 0.002f; y *= trimNow[u]; }
                if (o[d]) o[d][i] = y;
                const float m = std::fabs (y); const char s0c = spk ? spk->names[d][0] : (d ? 'R' : 'L');
                if (s0c != 'R') pk[0] = std::max (pk[0], m);   // C et LFE : des deux cotes
                if (s0c == 'R' || (spk && (d == 2 || d == kLfe))) pk[1] = std::max (pk[1], m);
            }
        }
        for (int k = 0; k < 2; ++k) if (pk[(size_t) k] > peak[k].load()) peak[k].store (pk[(size_t) k]);
    }
    // bruit rose sur un seul haut-parleur, le mix coupe pendant ce temps ; s'arrete tout seul
    void test (int ch, int seconds = 2) { if (spk && ch >= 0 && ch < nOut) testWant.store (ch | std::max (1, std::min (60, seconds)) << 8); }
    void testStop() { testWant.store (0); }
    // reglage de niveau d'un haut-parleur (dB) : sur le mix et sur l'essai ; 0 dB = signal intact
    void setTrim (int ch, float dB) { if (spk && ch >= 0 && ch < nOut) trim[(size_t) ch].store (dB == 0.0f || ! std::isfinite (dB) ? 1.0f : std::pow (10.0f, std::max (kTrimMin, std::min (kTrimMax, dB)) / 20.0f)); }
    static constexpr float kTrimMin = -12.0f, kTrimMax = 6.0f;
    const Layout* speakers() const { return spk; }       // nullptr : casque
    int outputs() const { return nOut; }

    // un bloc de rendu si le cable en a donne un ; vrai s'il en reste
    bool step()
    {
        const std::uint64_t w = wr.load (std::memory_order_acquire);
        if (w < at + kBlk) return false;
        if (w - at > kIn - 2 * kBlk)   // trop en retard : on saute, le trou reste en silence
        {
            drop.fetch_add (1);
            const std::uint64_t to = (w - kBlk) / kBlk * kBlk;
            for (std::uint64_t k = std::max (at, to > (std::uint64_t) kOut ? to - kOut : 0); k < to; ++k) { const auto q = (size_t) (k % kOut); ol[q] = orr[q] = 0.0f; if (nOut > 2) std::fill_n (&ring[q * (size_t) nOut], nOut, 0.0f); }
            at = to;
        }
        const float* x = &in[(size_t) (at % kIn) * kLiveChannels];   // kIn est un multiple de kBlk : toujours d'un seul tenant
        if (m.try_lock())
        {
            if (pending && ! next) { next = std::move (pending); warm = 0; }
            if (hasEq) { eq.setCoeffs (newEq); hasEq = false; }
            m.unlock();
        }
        float a[kMaxSpeakers][kBlk], b[kMaxSpeakers][kBlk];
        render (*cur, x, a);
        if (next)
        {
            render (*next, x, b);
            if (++warm > kWarm)   // les filtres du nouveau rendu sont remplis : fondu, sans coupure
            {
                for (int k = 0; k < nOut; ++k) for (int i = 0; i < kBlk; ++i) a[k][i] += (b[k][i] - a[k][i]) * (float) (i + 1) / (float) kBlk;
                std::swap (cur, next);
                const std::lock_guard<std::mutex> g (m); old = std::move (next);   // libere plus tard, hors de ce thread
            }
        }
        for (int c = 0; c < kLiveChannels; ++c) lev[(size_t) c].store (cur->r->level ((size_t) c), std::memory_order_relaxed);
        for (int c = 0; c < kLiveBed; ++c) { const float p = cur->mix->takePeak (c); if (p > bus[c].load()) bus[c].store (p); }
        if (! spk) eq.process (a[0], a[1], kBlk);   // correction du casque : jamais sur les enceintes
        const auto o = (size_t) (at % kOut);
        if (nOut == 2) { std::copy (a[0], a[0] + kBlk, &ol[o]); std::copy (a[1], a[1] + kBlk, &orr[o]); }
        else { float* q = &ring[o * (size_t) nOut]; for (int i = 0; i < kBlk; ++i) for (int k = 0; k < nOut; ++k) *q++ = a[k][i]; }
        at += kBlk; done.store (at, std::memory_order_release);
        return wr.load (std::memory_order_acquire) >= at + kBlk;
    }

private:
    static constexpr int kWarm = 4, kSpare = 128;
    static constexpr double kPull = 0.3;   // l'ecart d'horloge se corrige en ~3 s : aucune variation audible
    struct Set : Tap
    {
        std::unique_ptr<LiveFile> f; std::unique_ptr<Renderer> r; std::unique_ptr<SpeakerMix> mix, out;   // mix : niveaux 7.1.2 ; out : enceintes
        void block (const std::vector<std::vector<float>>& pcm, std::uint64_t pos, int n) override { mix->block (pcm, pos, n); if (out) out->block (pcm, pos, n); }
    };

    std::unique_ptr<Set> make()
    {
        auto s = std::make_unique<Set>();
        mask = wantMask.load();
        s->f = std::make_unique<LiveFile> (fs, mask, places);
        s->r = std::make_unique<Renderer> (*s->f, set);
        s->mix = std::make_unique<SpeakerMix> (*s->f, *layoutFor ("7.1.2")); s->r->setTap (s.get());
        if (spk) { s->out = std::make_unique<SpeakerMix> (*s->f, *spk); s->r->setHeadphones (false); }
        return s;
    }
    void swap (const HrtfSet* h)
    {
        set = h; auto s = make();
        std::unique_ptr<Set> dead, dead2;
        const std::lock_guard<std::mutex> g (m); dead = std::move (old); dead2 = std::move (pending); pending = std::move (s);
    }
    void render (Set& s, const float* x, float (*o)[kBlk])
    {
        s.f->block = x;
        for (int c = 0; c < kLiveChannels; ++c) { const float g = gain[(size_t) c].load (std::memory_order_relaxed); s.r->setGain ((size_t) c, g); s.mix->setGain ((size_t) c, g); if (s.out) s.out->setGain ((size_t) c, g); }
        s.r->process (o[0], o[1], kBlk);
        if (s.out) for (int c = 0; c < nOut; ++c) std::copy (s.out->channel (c), s.out->channel (c) + kBlk, o[c]);
    }
    std::uint64_t put (const float* x, int n, std::uint64_t w)
    {
        for (int i = 0; i < n;)
        {
            const int o = (int) ((w + (std::uint64_t) i) % kIn), k = std::min (n - i, kIn - o);
            float* d = &in[(size_t) o * kLiveChannels]; const size_t len = (size_t) k * kLiveChannels;
            if (x) std::copy (x + (size_t) i * kLiveChannels, x + (size_t) i * kLiveChannels + len, d); else std::fill (d, d + len, 0.0f);
            i += k;
        }
        return w + (std::uint64_t) n;
    }
    bool stamp (double& s, double& h) const
    {
        for (int i = 0; i < 100; ++i)
        {
            const auto a = seq.load (std::memory_order_acquire);
            if (a == 0) return false;
            if (a & 1) continue;
            s = mapS.load(); h = mapH.load();
            if (seq.load (std::memory_order_acquire) == a) return true;
        }
        return false;
    }
    void stop() { play = false; tail = last; }
    // bruit rose (-26 dBFS efficaces), et fondus de 10 ms entre le mix et l'essai
    float testing()
    {
        const bool on = testLeft > 0; const float d = 1.0f / 480.0f;
        if (on) --testLeft;
        testMix = on ? std::max (0.0f, testMix - d) : (testGain > 0 ? testMix : std::min (1.0f, testMix + d));
        testGain = on ? (testMix > 0 ? testGain : std::min (1.0f, testGain + d)) : std::max (0.0f, testGain - d);
        if (! on && testGain <= 0) return 0.0f;
        seed = seed * 1664525u + 1013904223u; const float w = (float) (std::int32_t) seed / 2147483648.0f;
        pk0 = 0.99765f * pk0 + w * 0.0990460f; pk1 = 0.96300f * pk1 + w * 0.2965164f; pk2 = 0.57000f * pk2 + w * 1.0526913f;
        const float p = (pk0 + pk1 + pk2 + w * 0.1848f) * 0.0286f;
        if (testCh != kLfe || nOut <= 2) return p;
        const float k = (float) (1.0 - std::exp (-2.0 * 3.14159265358979 * 100.0 / fs)); low0 += (p - low0) * k; low1 += (low0 - low1) * k;   // LFE : grave seulement
        return low1 * 1.62f;
    }

    void signal()
    {
#if defined(__APPLE__)
        dispatch_semaphore_signal (wake);
#endif
    }
    void run()
    {
#if defined(__APPLE__)
        mach_timebase_info_data_t i; mach_timebase_info (&i);
        const double per = kBlk / fs * 1e9; auto t = [&] (double ns) { return (std::uint32_t) (ns * i.denom / i.numer); };
        thread_time_constraint_policy_data_t p { t (per), t (per * 0.5), t (per * 0.9), 1 };
        const auto port = mach_thread_self();
        thread_policy_set (port, THREAD_TIME_CONSTRAINT_POLICY, (thread_policy_t) &p, THREAD_TIME_CONSTRAINT_POLICY_COUNT);
        mach_port_deallocate (mach_task_self(), port);
#endif
        while (! quit)
        {
#if defined(__APPLE__)
            dispatch_semaphore_wait (wake, dispatch_time (DISPATCH_TIME_NOW, 100 * NSEC_PER_MSEC));
#else
            std::this_thread::sleep_for (std::chrono::milliseconds (1));
#endif
            while (! quit && step()) {}
        }
    }

    double fs; const HrtfSet* set; const Layout* spk; const int nOut;
    LivePlaces places; std::array<std::atomic<float>, kLiveChannels> gain, lev {};
    std::vector<float> in, ol, orr, ring;   // ol, orr : deux sorties ; ring : plus, entrelacees
    std::atomic<std::uint64_t> wr { 0 }, done { 0 }; std::uint64_t at = 0;
    bool fed = false; double nextSample = 0;                                        // thread du cable
    std::atomic<std::uint32_t> seq { 0 }; std::atomic<double> mapS { 0 }, mapH { 0 };
    std::unique_ptr<Set> cur, next, pending, old; int warm = 0;
    std::mutex m; StereoEq eq; EqCoeffs newEq; bool hasEq = false;
    std::atomic<std::uint32_t> wantMask { 0 }; std::uint32_t mask = 0;
    LiveInterp interp; bool play = false; double rp = 0, target = 0; int extra = 0;  // thread du casque
    float fade = 0, volNow = 1; std::array<float, kMaxSpeakers> last {}, tail {}; bool first = true;
    std::array<std::atomic<float>, kMaxSpeakers> trim; std::array<float, kMaxSpeakers> trimNow;
    std::atomic<int> testWant { -1 }; int testCh = -1, testLeft = 0; float testMix = 1, testGain = 0, pk0 = 0, pk1 = 0, pk2 = 0, low0 = 0, low1 = 0; std::uint32_t seed = 1;
    std::atomic<float> vol { 1.0f }, peak[2] { { 0.0f }, { 0.0f } };
    std::atomic<float> bus[kLiveBed] {};
    std::atomic<double> lagNow { 0 }, ppm { 0 };
    std::atomic<int> under { 0 }, drop { 0 };
    std::atomic<bool> quit { false };
#if defined(__APPLE__)
    dispatch_semaphore_t wake;
#endif
    std::thread th;
};
}  // namespace adm
}  // namespace sawtch
