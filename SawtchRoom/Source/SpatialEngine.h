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
        for (auto* v : { &dL, &dR, &rL, &rR, &oL, &oR })
            v->assign ((size_t) maxBlock, 0.0f);
        delayL.prepare (kLatency);
        delayR.prepare (kLatency);
        gainCoef = 1.0f - std::exp (-1.0f / (float) (fs * 0.02));
        fadeLen = std::max (256, (int) (fs * 0.085));
        gain = 0.0f;
        targetGain = 0.0f;
        fadePos = 0;
        reqRoom.store (0);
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

    // Thread audio, a chaque bloc. azSofa : +90 = gauche. room : 0 = aucune, 1..3 = presets. mix : 0..1
    void setParams (float azSofa, float elDeg, float distM, int room, float mix)
    {
        room = std::max (0, std::min (3, room));
        float eff = distM;
        if (room > 0)
        {
            const RoomPreset& r = roomPresets()[room - 1];
            eff = fitDistance (r.lx, r.ly, r.lz, azSofa, elDeg, distM);
        }
        panner.setTarget (azSofa, elDeg, eff);
        targetGain = (room > 0) ? std::max (0.0f, std::min (1.0f, mix)) : 0.0f;

        reqAz.store (azSofa, std::memory_order_relaxed);
        reqEl.store (elDeg, std::memory_order_relaxed);
        reqDist.store (distM, std::memory_order_relaxed);
        reqRoom.store (room, std::memory_order_release);
    }

    bool roomReady() const { return cur != nullptr; }

    void process (const float* in, float* outL, float* outR, int n)
    {
        int done = 0;
        while (done < n)
        {
            const int m = std::min (maxBlock, n - done);
            chunk (in + done, outL + done, outR + done, m);
            done += m;
        }
    }

private:
    void chunk (const float* in, float* outL, float* outR, int m)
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
        panner.process (in, dL.data(), dR.data(), m);
        for (int i = 0; i < m; ++i)
        {
            outL[i] = delayL.process (dL[(size_t) i]);
            outR[i] = delayR.process (dR[(size_t) i]);
        }

        // piece
        if (cur != nullptr)
        {
            cur->process (in, rL.data(), rR.data(), m);
            if (old != nullptr)
            {
                old->process (in, oL.data(), oR.data(), m);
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
                outL[i] += gain * rL[(size_t) i];
                outR[i] += gain * rR[(size_t) i];
            }
        }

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
        int bRoom = 0;
        float bAz = 0, bEl = 0, bDist = 0;

        while (running.load())
        {
            std::this_thread::sleep_for (std::chrono::milliseconds (5));
            delete trash.exchange (nullptr);

            const int room = reqRoom.load (std::memory_order_acquire);
            if (room <= 0) continue;
            const float az = reqAz.load (std::memory_order_relaxed);
            const float el = reqEl.load (std::memory_order_relaxed);
            const float dist = reqDist.load (std::memory_order_relaxed);

            if (built && room == bRoom)
            {
                float x0, y0, z0, x1, y1, z1;
                HrtfSet::unitVector (az, el, x0, y0, z0);
                HrtfSet::unitVector (bAz, bEl, x1, y1, z1);
                const float dot = std::min (1.0f, std::max (-1.0f, x0 * x1 + y0 * y1 + z0 * z1));
                const float angleDeg = std::acos (dot) * 57.29578f;
                if (angleDeg < 1.5f && std::abs (dist - bDist) < 0.03f * std::max (1.0f, dist))
                    continue;
            }
            if (incoming.load (std::memory_order_acquire) != nullptr)
                continue;  // le thread audio n'a pas encore pris la precedente

            const RoomPreset& r = roomPresets()[room - 1];
            Brir b = buildRoomBrir (*set, r.lx, r.ly, r.lz, r.alpha, az, el, dist);
            auto* c = new PartitionedConvolver();
            c->setIR (b.L, b.R);
            incoming.store (c, std::memory_order_release);
            built = true;
            bRoom = room; bAz = az; bEl = el; bDist = dist;
        }
    }

    const HrtfSet* set = nullptr;
    double fs = 48000.0;
    int maxBlock = 512;

    BinauralPanner panner;
    Delay delayL, delayR;
    std::vector<float> dL, dR, rL, rR, oL, oR;

    // thread audio uniquement
    PartitionedConvolver* cur = nullptr;
    PartitionedConvolver* old = nullptr;
    int fadePos = 0, fadeLen = 4096;
    float gain = 0.0f, targetGain = 0.0f, gainCoef = 0.001f;

    // communication avec le thread de fond
    std::atomic<PartitionedConvolver*> incoming { nullptr };
    std::atomic<PartitionedConvolver*> trash { nullptr };
    std::atomic<float> reqAz { 0.0f }, reqEl { 0.0f }, reqDist { 1.5f };
    std::atomic<int> reqRoom { 0 };
    std::atomic<bool> running { false };
    std::thread worker;
};

}  // namespace sawtch
