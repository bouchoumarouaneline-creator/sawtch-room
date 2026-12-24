// SAWTCH ADM - ecoute en direct : un thread rend un peu en avance dans un anneau, la carte son lit l'anneau.
#pragma once

#include <chrono>
#include <condition_variable>
#include <mutex>

#include "AdmSpeakers.h"

namespace sawtch
{
namespace adm
{
class Player
{
public:
    static constexpr int kRing = 8192;   // ~170 ms a 48 kHz : muet/solo reagissent vite, sans coupure

    Player (File& file, const HrtfSet* hrtf) : f (file), r (file, hrtf), bus (file, *layoutFor ("7.1.2")), rl (kRing), rr (kRing)
    {
        eq.prepare (file.w.rate); eq.setCoeffs (flatCoeffs()); r.setTap (&bus);
        th = std::thread ([this] { run(); });
    }
    ~Player() { { std::lock_guard<std::mutex> g (m); quit = true; } cv.notify_all(); th.join(); }
    Player (const Player&) = delete;
    Player& operator= (const Player&) = delete;

    std::uint64_t length() const { return f.frames; }
    std::uint64_t position() const { return heard.load(); }
    std::int64_t next() const { return nextAt.load(); }   // position exacte de l'echantillon que pull() donnera ensuite
    bool playing() const { return play.load(); }
    bool finished() const { return ended.load(); }
    void setPlaying (bool on)
    {
        if (on && ended.load()) seek (0);
        play.store (on); cv.notify_all();
    }
    void seek (std::uint64_t p)
    {
        { std::lock_guard<std::mutex> g (m); want = std::min (p, f.frames); hasSeek = true; ended.store (false); heard.store (want); }
        cv.notify_all();
    }
    // autre jeu de HRTF (timbre naturel ou d'origine), sans perdre la position ; il doit rester valide
    void setHrtf (const HrtfSet* h)
    {
        { std::lock_guard<std::mutex> g (m); newSet = h; if (! hasSeek) { want = heard.load(); hasSeek = true; } }
        cv.notify_all();
    }
    void setVolume (float v) { vol.store (v); }
    void setEq (const EqCoeffs& c) { std::lock_guard<std::mutex> g (m); newEq = c; hasEq = true; }
    void setGain (size_t item, float g) { r.setGain (item, g); bus.setGain (item, g); }
    float level (size_t item) const { return r.level (item); }
    float takePeak (int ch) { return peak[ch].exchange (0.0f); }
    float takeBus (int ch) { return bus.takePeak (ch); }   // niveaux 7.1.2 du mix (ordre de Layout), avant volume et correction casque
    int underruns() const { return under.load(); }
    bool ready() const { std::lock_guard<std::mutex> g (m); return ! hasSeek && (count >= kRing / 2 || rendered >= end()); }   // tests

    // thread audio : jamais bloquant
    void pull (float* L, float* R, int n)
    {
        std::unique_lock<std::mutex> g (m, std::try_to_lock);
        for (int i = 0; i < 2000 && ! g.owns_lock(); ++i) (void) g.try_lock();   // le rendu ne le tient que le temps d'une copie (< 1 us) : sans ca, un bloc de silence
        const bool ok = g.owns_lock() && ! hasSeek;
        const bool on = play.load();
        const float v = vol.load();
        if (ok && flushed) { flushed = false; if (! on) { fade = 0; jl = lastL; jr = lastR; } jump = true; }   // apres un saut en pause : rien ne joue a la nouvelle position
        int k = 0;
        float pl = 0, pr = 0;
        for (int i = 0; i < n; ++i)
        {
            fade = std::max (0.0f, std::min (1.0f, fade + (on ? kFade : -kFade)));
            float l = 0, q = 0;
            if (ok && fade > 0.0f && k < count)
            {
                l = rl[(size_t) rd] * fade; q = rr[(size_t) rd] * fade;
                rd = (rd + 1) % kRing; ++k;
                if (jump) { jl = lastL - l; jr = lastR - q; jump = false; }   // saut (position, manque) : raccord sans clic
            }
            else if (fade > 0.0f) { if (! jump) { jl = lastL; jr = lastR; } jump = true; }
            volNow += (v - volNow) * 0.002f;
            jl *= 0.99f; jr *= 0.99f;
            lastL = l + jl; lastR = q + jr;
            L[i] = lastL * volNow; R[i] = lastR * volNow;
            pl = std::max (pl, std::fabs (L[i])); pr = std::max (pr, std::fabs (R[i]));
        }
        if (ok)
        {
            const std::uint64_t left = end() > rendered ? 1 : 0;
            if (on && k < n && left) under.fetch_add (1);
            count -= k; out += (std::uint64_t) k; nextAt.store ((std::int64_t) (base + out) - Renderer::kLatency);
            const std::uint64_t at = base + (out > (std::uint64_t) Renderer::kLatency ? out - Renderer::kLatency : 0);
            heard.store (std::min (at, f.frames));
            if (on && ! left && count == 0) { play.store (false); ended.store (true); heard.store (f.frames); }
            g.unlock();
            cv.notify_one();
        }
        for (int c = 0; c < 2; ++c) { const float x = c ? pr : pl; if (x > peak[c].load()) peak[c].store (x); }
    }

private:
    static constexpr float kFade = 1.0f / 480.0f;
    std::uint64_t end() const { return f.frames + (std::uint64_t) Renderer::kLatency; }

    void run()
    {
        std::vector<float> L (Renderer::kBlock), R (Renderer::kBlock);
        for (;;)
        {
            bool sk = false; std::uint64_t to = 0;
            {
                std::unique_lock<std::mutex> g (m);
                cv.wait_for (g, std::chrono::milliseconds (play.load() ? 10 : 250), [this] { return quit || hasSeek || hasEq || (count + Renderer::kBlock <= kRing && rendered < end()); });
                if (quit) return;
                if (hasSeek) { sk = true; to = want; if (newSet) { r.setHrtf (newSet); newSet = nullptr; } }
                if (hasEq) { eq.setCoeffs (newEq); hasEq = false; }
                if (! sk && (count + Renderer::kBlock > kRing || rendered >= end())) continue;
            }
            if (sk)
            {
                r.seek (to);
                std::lock_guard<std::mutex> g (m);
                rendered = to; base = to; out = 0; count = 0; rd = 0; wr = 0; flushed = true;
                if (want == to && ! newSet) hasSeek = false;   // une autre demande est peut-etre arrivee entre-temps
                continue;
            }
            const int n = Renderer::kBlock;   // le fichier rend du silence apres la fin
            r.process (L.data(), R.data(), n);
            eq.process (L.data(), R.data(), n);
            std::lock_guard<std::mutex> g (m);
            if (hasSeek) continue;
            for (int i = 0; i < n; ++i) { rl[(size_t) wr] = L[(size_t) i]; rr[(size_t) wr] = R[(size_t) i]; wr = (wr + 1) % kRing; }
            count += n; rendered += (std::uint64_t) n;
        }
    }

    File& f; Renderer r; SpeakerMix bus; StereoEq eq;
    mutable std::mutex m; std::condition_variable cv; std::thread th;
    std::vector<float> rl, rr;
    int rd = 0, wr = 0, count = 0;
    const HrtfSet* newSet = nullptr;
    std::uint64_t rendered = 0, base = 0, out = 0, want = 0;
    bool quit = false, hasSeek = false, hasEq = false, flushed = false; EqCoeffs newEq;
    std::atomic<std::uint64_t> heard { 0 }; std::atomic<std::int64_t> nextAt { 0 };
    std::atomic<bool> play { false }, ended { false };
    std::atomic<float> vol { 1.0f }, peak[2] { { 0.0f }, { 0.0f } };
    std::atomic<int> under { 0 };
    float fade = 0, volNow = 1, lastL = 0, lastR = 0, jl = 0, jr = 0; bool jump = false;   // thread audio
};
}  // namespace adm
}  // namespace sawtch
