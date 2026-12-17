// SAWTCH ROOM - moteur spatial complet (C++17 pur, sans JUCE)
//
//   entree mono ──> BinauralPanner (son direct, HRTF) ──> retard B ──────────────┐
//        │                                                                        ├──> sortie G/D
//        └─────> convolueur de piece (BRIR : reflexions + queue), latence B ──x gain ┘
//
//  - Latence totale fixe = B = 256 echantillons (a declarer a l'hote).
//  - La BRIR est reconstruite dans un thread de fond quand la position ou la piece changent ;
//    le nouveau convolueur est installe avec un fondu enchaine (~85 ms).
//  - Aucun verrou, aucune allocation dans process().
#pragma once

#include <atomic>
#include <chrono>
#include <thread>

#include "RoomCore.h"

namespace sawtch
{

class SpatialEngine
{
public:
    static constexpr int kLatency = PartitionedConvolver::B;

    SpatialEngine() = default;
    ~SpatialEngine() { stop(); }
    SpatialEngine (const SpatialEngine&) = delete;
    SpatialEngine& operator= (const SpatialEngine&) = delete;

    // A appeler hors du thread audio. Le HrtfSet doit rester valide jusqu'a stop().
    void prepare (const HrtfSet* hrtf, double sampleRate, int maxBlockSize)
    {
        stop();
        set = hrtf;
        fs = sampleRate;
        maxBlock = std::max (1, maxBlockSize);
        panner.prepare (set, fs, maxBlock);
        panner2.prepare (set, fs, maxBlock);
        for (auto* v : { &dL, &dR, &rL, &rR, &oL, &oR, &dL2, &dR2, &mixBuf })
            v->assign ((size_t) maxBlock, 0.0f);
        delayL.prepare (kLatency);
        delayR.prepare (kLatency);
        gainCoef = 1.0f - std::exp (-1.0f / (float) (fs * 0.02));
        fadeLen = std::max (256, (int) (fs * 0.085));
        gain = 0.0f;
        targetGain = 0.0f;
        fadePos = 0;
        dLevel = 0.0f;
        rLevel = 0.0f;
        reqOn.store (false);
        running.store (true);
        worker = std::thread ([this] { workerLoop(); });
    }

    // Arrete le thread et libere tout. Sur : a appeler avant de modifier le HrtfSet.
    void stop()
    {
        if (worker.joinable())
        {
            running.store (false);
            worker.join();
        }
        delete incoming.exchange (nullptr);
        delete trash.exchange (nullptr);
        delete cur;
        cur = nullptr;
        delete old;
        old = nullptr;
    }

    // Piece rectangulaire : lx = longueur (axe avant), ly = largeur, lz = hauteur (m), alpha = absorption moyenne
    struct RoomSpec
    {
        float lx = 8.0f, ly = 6.0f, lz = 3.2f, alpha = 0.22f;
    };

    // Piste stereo : L et R sont deux sources a +/- spreadDeg autour de l'azimut (un seul "objet" en forme de 8)
    void setStereo (bool isStereo, float spreadDeg = 30.0f)
    {
        stereo = isStereo;
        spread = std::max (0.0f, std::min (80.0f, spreadDeg));
    }

    // Thread audio, a chaque bloc. azSofa : +90 = gauche. mix : 0..1 (0 = pas de salle)
    void setParams (float azSofa, float elDeg, float distM, const RoomSpec& room, float mix)
    {
        mix = std::max (0.0f, std::min (1.0f, mix));
        const bool roomOn = mix > 0.001f;
        float eff = distM;
        if (roomOn)
            eff = fitDistance (room.lx, room.ly, room.lz, azSofa, elDeg, distM);
        const float a1 = stereo ? azSofa + spread : azSofa;
        const float a2 = stereo ? azSofa - spread : azSofa;
        panner.setTarget (a1, elDeg, eff);
        panner2.setTarget (a2, elDeg, eff);
        targetGain = roomOn ? mix : 0.0f;

        reqAz.store (azSofa, std::memory_order_relaxed);
        reqEl.store (elDeg, std::memory_order_relaxed);
        reqDist.store (distM, std::memory_order_relaxed);
        reqLx.store (room.lx, std::memory_order_relaxed);
        reqLy.store (room.ly, std::memory_order_relaxed);
        reqLz.store (room.lz, std::memory_order_relaxed);
        reqAlpha.store (room.alpha, std::memory_order_relaxed);
        reqOn.store (roomOn, std::memory_order_release);
    }

    bool roomReady() const { return cur != nullptr; }

    // Niveaux (RMS lisses, ~0..1) du dernier bloc : son direct (l'objet) et effet de salle (ce qui va dans le BED)
    float directLevel() const { return dLevel; }
    float roomLevel() const { return rLevel; }

    // Entree mono
    void process (const float* in, float* outL, float* outR, int n) { process (in, nullptr, outL, outR, n); }

    // Entree stereo (inR != nullptr) ou mono (inR == nullptr)
    void process (const float* inL, const float* inR, float* outL, float* outR, int n)
    {
        int done = 0;
        while (done < n)
        {
            const int m = std::min (maxBlock, n - done);
            chunk (inL + done, inR ? inR + done : nullptr, outL + done, outR + done, m);
            done += m;
        }
    }

private:
    void chunk (const float* inL, const float* inR, float* outL, float* outR, int m)
    {
        // nouveau convolueur disponible ? (uniquement si aucun fondu n'est en cours)
        if (old == nullptr)
        {
            if (auto* inc = incoming.exchange (nullptr, std::memory_order_acq_rel))
            {
                old = cur;
                cur = inc;
                fadePos = (old != nullptr) ? 0 : fadeLen;
                if (old == nullptr) { /* premiere piece : pas d'ancien convolueur */ }
            }
        }

        // son direct (retarde de B pour rester aligne avec le convolueur)
        const float* roomIn = inL;
        if (inR != nullptr)
        {
            for (int i = 0; i < m; ++i) mixBuf[(size_t) i] = 0.5f * (inL[i] + inR[i]);
            roomIn = mixBuf.data();
            panner.process (inL, dL.data(), dR.data(), m);
            panner2.process (inR, dL2.data(), dR2.data(), m);
            for (int i = 0; i < m; ++i)
            {
                dL[(size_t) i] = 0.7071f * (dL[(size_t) i] + dL2[(size_t) i]);
                dR[(size_t) i] = 0.7071f * (dR[(size_t) i] + dR2[(size_t) i]);
            }
        }
        else
            panner.process (inL, dL.data(), dR.data(), m);
        double sumDirect = 0.0, sumRoom = 0.0;
        for (int i = 0; i < m; ++i)
        {
            outL[i] = delayL.process (dL[(size_t) i]);
            outR[i] = delayR.process (dR[(size_t) i]);
            sumDirect += (double) outL[i] * outL[i] + (double) outR[i] * outR[i];
        }

        // piece
        if (cur != nullptr)
        {
            cur->process (roomIn, rL.data(), rR.data(), m);
            if (old != nullptr)
            {
                old->process (roomIn, oL.data(), oR.data(), m);
                for (int i = 0; i < m; ++i)
                {
                    const float w = std::min (1.0f, (float) (fadePos + i) / (float) fadeLen);
                    rL[(size_t) i] = oL[(size_t) i] * (1.0f - w) + rL[(size_t) i] * w;
                    rR[(size_t) i] = oR[(size_t) i] * (1.0f - w) + rR[(size_t) i] * w;
                }
                fadePos += m;
            }
            for (int i = 0; i < m; ++i)
            {
                gain += (targetGain - gain) * gainCoef;
                const float a = gain * rL[(size_t) i], b = gain * rR[(size_t) i];
                outL[i] += a;
                outR[i] += b;
                sumRoom += (double) a * a + (double) b * b;
            }
        }

        const float decay = std::exp (-(float) m / (float) (fs * 0.3));
        dLevel = std::max ((float) std::sqrt (sumDirect / (2.0 * m)), dLevel * decay);
        rLevel = std::max ((float) std::sqrt (sumRoom / (2.0 * m)), rLevel * decay);

        // fondu termine : on rend l'ancien convolueur au thread de fond (qui le detruit)
        if (old != nullptr && fadePos >= fadeLen)
        {
            PartitionedConvolver* expected = nullptr;
            if (trash.compare_exchange_strong (expected, old))
                old = nullptr;
        }
    }

    void workerLoop()
    {
        bool built = false;
        float bAz = 0, bEl = 0, bDist = 0;
        RoomSpec bRs;

        while (running.load())
        {
            std::this_thread::sleep_for (std::chrono::milliseconds (5));
            delete trash.exchange (nullptr);

            if (! reqOn.load (std::memory_order_acquire)) continue;
            const float az = reqAz.load (std::memory_order_relaxed);
            const float el = reqEl.load (std::memory_order_relaxed);
            const float dist = reqDist.load (std::memory_order_relaxed);
            RoomSpec rs;
            rs.lx = reqLx.load (std::memory_order_relaxed);
            rs.ly = reqLy.load (std::memory_order_relaxed);
            rs.lz = reqLz.load (std::memory_order_relaxed);
            rs.alpha = reqAlpha.load (std::memory_order_relaxed);

            if (built)
            {
                float x0, y0, z0, x1, y1, z1;
                HrtfSet::unitVector (az, el, x0, y0, z0);
                HrtfSet::unitVector (bAz, bEl, x1, y1, z1);
                const float dot = std::min (1.0f, std::max (-1.0f, x0 * x1 + y0 * y1 + z0 * z1));
                const float angleDeg = std::acos (dot) * 57.29578f;
                const bool sameRoom = std::abs (rs.lx - bRs.lx) < 0.05f * bRs.lx && std::abs (rs.ly - bRs.ly) < 0.05f * bRs.ly
                                      && std::abs (rs.lz - bRs.lz) < 0.05f * bRs.lz && std::abs (rs.alpha - bRs.alpha) < 0.01f;
                if (sameRoom && angleDeg < 1.5f && std::abs (dist - bDist) < 0.03f * std::max (1.0f, dist))
                    continue;
            }
            if (incoming.load (std::memory_order_acquire) != nullptr)
                continue;  // le thread audio n'a pas encore pris la precedente

            Brir b = buildRoomBrir (*set, rs.lx, rs.ly, rs.lz, rs.alpha, az, el, dist);
            auto* c = new PartitionedConvolver();
            c->setIR (b.L, b.R);
            incoming.store (c, std::memory_order_release);
            built = true;
            bAz = az; bEl = el; bDist = dist; bRs = rs;
        }
    }

    const HrtfSet* set = nullptr;
    double fs = 48000.0;
    int maxBlock = 512;

    BinauralPanner panner, panner2;
    Delay delayL, delayR;
    std::vector<float> dL, dR, rL, rR, oL, oR, dL2, dR2, mixBuf;
    bool stereo = false;
    float spread = 30.0f;

    // thread audio uniquement
    PartitionedConvolver* cur = nullptr;
    PartitionedConvolver* old = nullptr;
    int fadePos = 0, fadeLen = 4096;
    float gain = 0.0f, targetGain = 0.0f, gainCoef = 0.001f;
    float dLevel = 0.0f, rLevel = 0.0f;

    // communication avec le thread de fond
    std::atomic<PartitionedConvolver*> incoming { nullptr };
    std::atomic<PartitionedConvolver*> trash { nullptr };
    std::atomic<float> reqAz { 0.0f }, reqEl { 0.0f }, reqDist { 1.5f };
    std::atomic<float> reqLx { 8.0f }, reqLy { 6.0f }, reqLz { 3.2f }, reqAlpha { 0.22f };
    std::atomic<bool> reqOn { false };
    std::atomic<bool> running { false };
    std::thread worker;
};

}  // namespace sawtch
