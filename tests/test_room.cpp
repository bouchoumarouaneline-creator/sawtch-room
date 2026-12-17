// Tests du coeur Room.  Compilation :
//   g++ -O2 -std=c++17 -Wall -Wextra -I../Source test_room.cpp -o test_room && ./test_room ../Resources/hrtf_sadie_d2_48k.bin
#include "RoomCore.h"
#include <chrono>
#include <cstdio>
#include <fstream>
#include <iterator>

using namespace sawtch;
static int failures = 0;
#define CHECK(cond, msg) do { if (!(cond)) { std::printf("  [ECHEC] %s\n", msg); ++failures; } else { std::printf("  [ok]    %s\n", msg); } } while (0)

int main (int argc, char** argv)
{
    if (argc < 2) { std::printf("usage: test_room hrtf.bin\n"); return 2; }
    std::ifstream f (argv[1], std::ios::binary);
    std::vector<char> bytes ((std::istreambuf_iterator<char> (f)), std::istreambuf_iterator<char>());
    HrtfSet set;
    if (! set.loadFromMemory (bytes.data(), bytes.size())) { std::printf("HRTF invalide\n"); return 2; }

    // ---- 1 : convolueur par partitions == convolution directe
    std::printf("Test 1 : convolueur FFT par partitions vs convolution directe\n");
    {
        std::mt19937 rng (5);
        std::normal_distribution<float> nd (0.0f, 1.0f);
        const int irLen = 3000, N = 12000;
        std::vector<float> irL ((size_t) irLen), irR ((size_t) irLen), x ((size_t) N);
        for (auto& v : irL) v = nd (rng) * 0.1f;
        for (auto& v : irR) v = nd (rng) * 0.1f;
        for (auto& v : x) v = nd (rng);

        PartitionedConvolver pc;
        pc.setIR (irL, irR);
        std::vector<float> yL ((size_t) N), yR ((size_t) N);
        // on envoie le signal en blocs de tailles irregulieres
        int pos = 0;
        const int sizes[] = { 1, 17, 256, 300, 64, 511 };
        int si = 0;
        while (pos < N)
        {
            const int m = std::min (sizes[si++ % 6], N - pos);
            pc.process (x.data() + pos, yL.data() + pos, yR.data() + pos, m);
            pos += m;
        }
        double maxErr = 0;
        const int B = PartitionedConvolver::B;
        for (int n = 0; n + B < N; ++n)
        {
            double dl = 0, dr = 0;
            for (int t = 0; t < irLen && t <= n; ++t) { dl += (double) irL[(size_t) t] * x[(size_t) (n - t)]; dr += (double) irR[(size_t) t] * x[(size_t) (n - t)]; }
            maxErr = std::max (maxErr, std::max (std::abs (dl - yL[(size_t) (n + B)]), std::abs (dr - yR[(size_t) (n + B)])));
        }
        std::printf("  erreur max %.3g (latence %d echantillons)\n", maxErr, B);
        CHECK (maxErr < 1.0e-3, "sortie == convolution directe (retardee de B)");
    }

    // ---- 2 : pieces
    std::printf("Test 2 : reponses de piece (azimut SOFA +30 = gauche, 2 m)\n");
    std::printf("  %-30s %8s %8s %9s %9s\n", "piece", "cible", "mesure", "duree s", "build ms");
    double prevRt = 0;
    bool ordered = true, finite = true;
    const RoomPreset* pr = roomPresets();
    for (int i = 0; i < 3; ++i)
    {
        const auto t0 = std::chrono::steady_clock::now();
        Brir b = buildRoomBrir (set, pr[i].lx, pr[i].ly, pr[i].lz, pr[i].alpha, 30.0f, 0.0f, 2.0f);
        const double ms = std::chrono::duration<double, std::milli> (std::chrono::steady_clock::now() - t0).count();
        const float rt = measureRt60 (b.L, set.fs);
        for (float v : b.L) finite = finite && std::isfinite (v);
        for (float v : b.R) finite = finite && std::isfinite (v);
        std::printf("  %-30s %7.2fs %7.2fs %8.2fs %8.1f\n", pr[i].name, b.rt60, rt, b.L.size() / set.fs, ms);
        ordered = ordered && rt > prevRt;
        prevRt = rt;
    }
    CHECK (finite, "aucune valeur NaN/inf");
    CHECK (ordered, "RT60 mesure croissant : studio < salle < grande salle");

    // ---- 3 : premieres reflexions
    std::printf("Test 3 : premieres reflexions\n");
    {
        Brir b = buildRoomBrir (set, pr[1].lx, pr[1].ly, pr[1].lz, pr[1].alpha, 30.0f, 0.0f, 2.0f, false);
        int first = -1;
        double peak = 0;
        for (size_t i = 0; i < b.L.size(); ++i)
        {
            peak = std::max (peak, (double) std::abs (b.L[i]));
            if (first < 0 && std::abs (b.L[i]) > 1e-4f) first = (int) i;
        }
        std::printf("  1ere reflexion apres le direct : %.1f ms, crete %.3f\n", 1000.0 * first / set.fs, peak);
        CHECK (first >= 0 && first / set.fs < 0.02, "1ere reflexion < 20 ms apres le direct");
    }

    // ---- 4 : bout en bout : signal * BRIR via convolueur ~ convolution directe (queue incluse)
    std::printf("Test 4 : convolueur + BRIR de salle (charge CPU)\n");
    {
        Brir b = buildRoomBrir (set, pr[2].lx, pr[2].ly, pr[2].lz, pr[2].alpha, -60.0f, 10.0f, 3.0f);
        PartitionedConvolver pc;
        pc.setIR (b.L, b.R);
        std::vector<float> x (48000 * 5), yL (x.size()), yR (x.size());
        std::mt19937 rng (9);
        std::normal_distribution<float> nd (0.0f, 0.2f);
        for (auto& v : x) v = nd (rng);
        const auto t0 = std::chrono::steady_clock::now();
        for (size_t s = 0; s + 512 <= x.size(); s += 512) pc.process (x.data() + s, yL.data() + s, yR.data() + s, 512);
        const double ms = std::chrono::duration<double, std::milli> (std::chrono::steady_clock::now() - t0).count();
        std::printf("  5 s d'audio traitees en %.0f ms (IR de %.2f s) -> %.1f %% d'un coeur\n", ms, b.L.size() / set.fs, ms / 50.0);
        bool ok = true;
        for (float v : yL) ok = ok && std::isfinite (v);
        CHECK (ok, "sortie finie");
        CHECK (ms < 2500.0, "temps reel largement tenable (sans optimisation)");
    }

    std::printf("\n%s (%d echec(s))\n", failures == 0 ? "TOUS LES TESTS PASSENT" : "ECHEC", failures);
    return failures == 0 ? 0 : 1;
}
