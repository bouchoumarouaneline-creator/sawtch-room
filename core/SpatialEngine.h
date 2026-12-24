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
#include "StereoCentre.h"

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
        split = ! set->pair.empty();
        centre = StereoCentre();   // ne garde rien du jeu precedent
        if (split)
        {
            for (auto& p : inner) p.prepare (set, fs, maxBlock);
            centre.prepare (&set->pair, fs);
            for (auto& v : feed) v.assign ((size_t) maxBlock, 0.0f);
        }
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
        built = false;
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

    // absorption de l'air (DistanceLaw::air), avant setParams
    void setAir (float amount) { panner.setAir (amount); panner2.setAir (amount); for (auto& p : inner) p.setAir (amount); }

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
        for (int k = 0; k < 3; ++k) inner[k].setTarget (azSofa + StereoCentre::feedAngle (k + 1), elDeg, eff);
        if (split) centre.setDirection (azSofa, elDeg);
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

    // Rendu hors-ligne (bounce/export plus rapide que le temps reel) : la piece est alors construite
    // de facon synchrone dans process(), pour que le resultat soit identique a l'ecoute (et reproductible).
    // Thread audio, a chaque bloc (l'hote dit si le rendu est hors-ligne).
    void setOffline (bool isOffline) { offline.store (isOffline); }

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
    // vrai si la BRIR courante ne correspond plus a la demande (position/piece ont bouge)
    bool needsBuild (float az, float el, float dist, const RoomSpec& rs) const
    {
        if (! built)
            return true;
        float x0, y0, z0, x1, y1, z1;
        HrtfSet::unitVector (az, el, x0, y0, z0);
        HrtfSet::unitVector (bAz, bEl, x1, y1, z1);
        const float dot = std::min (1.0f, std::max (-1.0f, x0 * x1 + y0 * y1 + z0 * z1));
        const float angleDeg = std::acos (dot) * 57.29578f;
        const bool sameRoom = std::abs (rs.lx - bRs.lx) < 0.05f * bRs.lx && std::abs (rs.ly - bRs.ly) < 0.05f * bRs.ly
                              && std::abs (rs.lz - bRs.lz) < 0.05f * bRs.lz && std::abs (rs.alpha - bRs.alpha) < 0.01f;
        return ! (sameRoom && angleDeg < 1.5f && std::abs (dist - bDist) < 0.03f * std::max (1.0f, dist));
    }

    RoomSpec requestedRoom() const
    {
        RoomSpec rs;
        rs.lx = reqLx.load (std::memory_order_relaxed);
        rs.ly = reqLy.load (std::memory_order_relaxed);
        rs.lz = reqLz.load (std::memory_order_relaxed);
        rs.alpha = reqAlpha.load (std::memory_order_relaxed);
        return rs;
    }

    // Construit la BRIR demandee et la depose dans `incoming` (thread de fond OU thread audio en hors-ligne)
    void buildRequested (float az, float el, float dist, const RoomSpec& rs)
    {
        Brir b = buildRoomBrir (*set, rs.lx, rs.ly, rs.lz, rs.alpha, az, el, dist);
        auto* c = new PartitionedConvolver();
        c->setIR (b.L, b.R);
        incoming.store (c, std::memory_order_release);
        built = true;
        bAz = az; bEl = el; bDist = dist; bRs = rs;
    }

    // Hors-ligne : on attend la fin d'un eventuel travail du thread de fond, puis on construit ici.
    // (autorise : en rendu hors-ligne, il n'y a pas de contrainte temps reel)
    void offlineSync()
    {
        if (! reqOn.load (std::memory_order_acquire))
            return;
        while (workerBusy.load())
            std::this_thread::sleep_for (std::chrono::milliseconds (1));
        const float az = reqAz.load (std::memory_order_relaxed);
        const float el = reqEl.load (std::memory_order_relaxed);
        const float dist = reqDist.load (std::memory_order_relaxed);
        const RoomSpec rs = requestedRoom();
        if (incoming.load (std::memory_order_acquire) != nullptr)
            return;  // une piece attend deja d'etre installee (apres le fondu en cours)
        if (needsBuild (az, el, dist, rs))
            buildRequested (az, el, dist, rs);
    }

    void chunk (const float* inL, const float* inR, float* outL, float* outR, int m)
    {
        if (offline.load())
            offlineSync();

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
            const float *a = inL, *b = inR;
            if (split)   // chaque son commun a L et R sort d'une seule direction, sa place dans la stereo
            {
                float* f[StereoCentre::kFeeds];
                for (int k = 0; k < StereoCentre::kFeeds; ++k) f[k] = feed[k].data();
                centre.process (inL, inR, f, m);
                a = f[0]; b = f[4];
            }
            panner.process (a, dL.data(), dR.data(), m);
            panner2.process (b, dL2.data(), dR2.data(), m);
            if (split)
                for (int k = 0; k < 3; ++k)   // rL/rR : libres ici, la salle les remplit plus bas
                {
                    inner[k].process (feed[k + 1].data(), rL.data(), rR.data(), m);
                    for (int i = 0; i < m; ++i) { dL2[(size_t) i] += rL[(size_t) i]; dR2[(size_t) i] += rR[(size_t) i]; }
                }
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
        while (running.load())
        {
            std::this_thread::sleep_for (std::chrono::milliseconds (5));
            delete trash.exchange (nullptr);

            if (! reqOn.load()) continue;
            workerBusy.store (true);  // (seq_cst) d'abord "occupe", ensuite on regarde le mode hors-ligne
            if (offline.load())
            {
                workerBusy.store (false);  // le thread audio construit lui-meme
                continue;
            }
            const float az = reqAz.load (std::memory_order_relaxed);
            const float el = reqEl.load (std::memory_order_relaxed);
            const float dist = reqDist.load (std::memory_order_relaxed);
            const RoomSpec rs = requestedRoom();

            if (incoming.load() == nullptr  // le thread audio a pris la precedente
                && needsBuild (az, el, dist, rs))
                buildRequested (az, el, dist, rs);
            workerBusy.store (false);
        }
    }

    const HrtfSet* set = nullptr;
    double fs = 48000.0;
    int maxBlock = 512;

    BinauralPanner panner, panner2, inner[3];   // inner : +15, 0, -15 degres
    StereoCentre centre;
    bool split = false;   // piste stereo : chaque son a sa place (HRTF au timbre naturel)
    std::vector<float> feed[StereoCentre::kFeeds];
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
    std::atomic<bool> offline { false };
    std::atomic<bool> workerBusy { false };
    // etat de la derniere BRIR construite (un seul constructeur a la fois : thread de fond OU audio hors-ligne)
    bool built = false;
    float bAz = 0, bEl = 0, bDist = 0;
    RoomSpec bRs;
    std::atomic<bool> running { false };
    std::thread worker;
};

}  // namespace sawtch
