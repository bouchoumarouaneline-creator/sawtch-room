// Tests du moteur spatial complet (thread de fond inclus).  Compilation :
//   g++ -O2 -std=c++17 -pthread -Wall -Wextra -I../Source test_engine.cpp -o test_engine && ./test_engine ../Resources/hrtf_sadie_d2_48k.bin
#include "SpatialEngine.h"
#include <cstdio>
#include <fstream>
#include <iterator>

using namespace sawtch;
static int failures = 0;
#define CHECK(cond, msg) do { if (!(cond)) { std::printf("  [ECHEC] %s\n", msg); ++failures; } else { std::printf("  [ok]    %s\n", msg); } } while (0)

static bool waitForRoom (SpatialEngine& e, int room, float az, float el, float dist, float mix)
{
    std::vector<float> in (256, 0.0f), l (256), r (256);
    for (int t = 0; t < 2000; ++t)  // ~ 4 s max
    {
        e.setParams (az, el, dist, room, mix);
        e.process (in.data(), l.data(), r.data(), 256);
        if (e.roomReady()) return true;
        std::this_thread::sleep_for (std::chrono::milliseconds (2));
    }
    return false;
}

// energie de la sortie G/D dans [a, b[ echantillons
static double energy (const std::vector<float>& l, const std::vector<float>& r, size_t a, size_t b)
{
    double e = 0;
    for (size_t i = a; i < b && i < l.size(); ++i) e += (double) l[i] * l[i] + (double) r[i] * r[i];
    return e;
}

int main (int argc, char** argv)
{
    if (argc < 2) { std::printf("usage: test_engine hrtf.bin\n"); return 2; }
    std::ifstream f (argv[1], std::ios::binary);
    std::vector<char> bytes ((std::istreambuf_iterator<char> (f)), std::istreambuf_iterator<char>());
    HrtfSet set;
    if (! set.loadFromMemory (bytes.data(), bytes.size())) return 2;
    const int B = SpatialEngine::kLatency;

    // ---- 1 : sans piece, sortie == panneur seul retarde de B
    std::printf("Test 1 : sans piece = son direct retarde de %d echantillons\n", B);
    {
        SpatialEngine e;
        e.prepare (&set, 48000.0, 512);
        BinauralPanner ref;
        ref.prepare (&set, 48000.0, 512);
        std::vector<float> in (2048, 0.0f), l (2048), r (2048), rl (2048), rr (2048);
        in[0] = 1.0f;
        e.setParams (30.0f, 10.0f, 2.0f, 0, 1.0f);
        ref.setTarget (30.0f, 10.0f, 2.0f);
        e.process (in.data(), l.data(), r.data(), 2048);
        ref.process (in.data(), rl.data(), rr.data(), 2048);
        float maxErr = 0;
        for (int n = 0; n + B < 2048; ++n)
            maxErr = std::max (maxErr, std::max (std::abs (l[(size_t) (n + B)] - rl[(size_t) n]), std::abs (r[(size_t) (n + B)] - rr[(size_t) n])));
        std::printf("  erreur max %.3g\n", maxErr);
        CHECK (maxErr < 1.0e-6f, "identique au panneur + retard");
        e.stop();
    }

    // ---- 2 : avec piece, la queue apparait apres le direct
    std::printf("Test 2 : avec piece, reponse a une impulsion (1 s)\n");
    double eTailRoom = 0, eTailNone = 0;
    for (int room = 0; room <= 3; room += 3)  // aucune, puis grande salle
    {
        SpatialEngine e;
        e.prepare (&set, 48000.0, 512);
        bool ready = (room == 0) ? true : waitForRoom (e, room, 30.0f, 0.0f, 2.0f, 1.0f);
        CHECK (ready, room == 0 ? "mode sans piece pret" : "piece construite par le thread de fond");
        const size_t N = 256 * 188;
        std::vector<float> in (N, 0.0f), l (N), r (N);
        in[0] = 1.0f;
        for (size_t s = 0; s < N; s += 256)
        {
            e.setParams (30.0f, 0.0f, 2.0f, room, 1.0f);
            e.process (in.data() + s, l.data() + s, r.data() + s, 256);
        }
        // le gain de piece monte en ~20 ms : on regarde la queue apres 100 ms
        const double eTail = energy (l, r, 4800 + 256, N);
        (room == 0 ? eTailNone : eTailRoom) = eTail;
        e.stop();
    }
    std::printf("  energie apres 100 ms : sans piece %.3g | grande salle %.3g\n", eTailNone, eTailRoom);
    CHECK (eTailRoom > 100.0 * (eTailNone + 1e-12), "la grande salle ajoute beaucoup d'energie en queue");

    // ---- 3 : changements de piece / de position pendant la lecture
    std::printf("Test 3 : changements de piece et de position en continu (bruit)\n");
    {
        SpatialEngine e;
        e.prepare (&set, 48000.0, 256);
        std::mt19937 rng (4);
        std::normal_distribution<float> nd (0.0f, 0.2f);
        std::vector<float> in (256), l (256), r (256);
        bool finite = true;
        float peak = 0;
        int swaps = 0;
        for (int t = 0; t < 1500; ++t)
        {
            for (auto& v : in) v = nd (rng);
            const int room = 1 + (t / 300) % 3;
            const float az = 360.0f * (float) t / 1500.0f;
            e.setParams (az, 5.0f, 2.0f + (float) (t % 100) * 0.02f, room, 0.8f);
            e.process (in.data(), l.data(), r.data(), 256);
            for (int i = 0; i < 256; ++i)
            {
                finite = finite && std::isfinite (l[(size_t) i]) && std::isfinite (r[(size_t) i]);
                peak = std::max (peak, std::max (std::abs (l[(size_t) i]), std::abs (r[(size_t) i])));
            }
            if (t % 300 == 299) ++swaps;
            std::this_thread::sleep_for (std::chrono::milliseconds (1));
        }
        std::printf("  %d changements de piece, crete %.2f\n", swaps, peak);
        CHECK (finite, "aucune valeur NaN/inf");
        CHECK (peak < 10.0f, "niveau raisonnable");
        e.stop();
    }

    // ---- 4 : demarrages / arrets repetes (fuites, thread)
    std::printf("Test 4 : prepare/stop repetes\n");
    {
        SpatialEngine e;
        for (int k = 0; k < 20; ++k)
        {
            e.prepare (&set, k % 2 ? 44100.0 : 48000.0, 128 + k * 16);
            std::vector<float> in (500, 0.1f), l (500), r (500);
            e.setParams (10.0f * k, 0.0f, 2.0f, 1 + k % 3, 1.0f);
            e.process (in.data(), l.data(), r.data(), 500);
            std::this_thread::sleep_for (std::chrono::milliseconds (3));
        }
        e.stop();
        CHECK (true, "20 cycles sans plantage");
    }

    std::printf("\n%s (%d echec(s))\n", failures == 0 ? "TOUS LES TESTS PASSENT" : "ECHEC", failures);
    return failures == 0 ? 0 : 1;
}
