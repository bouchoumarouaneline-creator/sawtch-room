// Tests du coeur DSP (sans JUCE).  Compilation :
//   g++ -O2 -std=c++17 -Wall -Wextra -I../Source test_core.cpp -o test_core && ./test_core ../Resources/hrtf_sadie_d2_48k.bin
#include "PannerCore.h"
#include <cstdio>
#include <fstream>
#include <iterator>
#include <random>

using namespace sawtch;

static int failures = 0;
#define CHECK(cond, msg) do { if (!(cond)) { std::printf("  [ECHEC] %s\n", msg); ++failures; } else { std::printf("  [ok]    %s\n", msg); } } while (0)

int main (int argc, char** argv)
{
    if (argc < 2) { std::printf("usage: test_core hrtf.bin\n"); return 2; }
    std::ifstream f (argv[1], std::ios::binary);
    std::vector<char> bytes ((std::istreambuf_iterator<char> (f)), std::istreambuf_iterator<char>());

    HrtfSet set;
    std::printf("Chargement HRTF\n");
    CHECK (set.loadFromMemory (bytes.data(), bytes.size()), "format SHRT valide");
    std::printf("  %d directions, %d taps, %.0f Hz\n", set.nPoints, set.nTaps, set.fs);

    // ---- A : une impulsion doit ressortir identique a la HRIR choisie
    std::printf("Test A : impulsion -> HRIR exacte (azimut SOFA 90 = gauche, 1 m)\n");
    {
        BinauralPanner p;
        p.prepare (&set, 48000.0, 512);
        p.setTarget (90.0f, 0.0f, 1.0f);
        std::vector<float> in (1024, 0.0f), L (1024), R (1024);
        in[0] = 1.0f;
        p.process (in.data(), L.data(), R.data(), 1024);
        float x, y, z;
        HrtfSet::unitVector (90.0f, 0.0f, x, y, z);
        const int k = set.nearest (x, y, z);
        float maxErr = 0;
        for (int i = 0; i < set.nTaps; ++i)
        {
            maxErr = std::max (maxErr, std::abs (L[(size_t) i] - set.hrir (k, 0)[i]));
            maxErr = std::max (maxErr, std::abs (R[(size_t) i] - set.hrir (k, 1)[i]));
        }
        std::printf("  point %d (az %.0f, el %.0f), erreur max %.3g\n", k, set.azimuth[(size_t) k], set.elevation[(size_t) k], maxErr);
        CHECK (maxErr < 1.0e-6f, "sortie == HRIR");
        double eL = 0, eR = 0;
        for (int i = 0; i < 1024; ++i) { eL += L[(size_t) i] * L[(size_t) i]; eR += R[(size_t) i] * R[(size_t) i]; }
        CHECK (eL > eR, "source a gauche => oreille gauche plus forte");
    }

    // ---- B : independance vis-a-vis de la taille de bloc
    std::printf("Test B : resultat identique quelle que soit la taille de bloc\n");
    {
        std::mt19937 rng (1);
        std::normal_distribution<float> nd (0.0f, 0.3f);
        const int N = 4096;
        std::vector<float> in ((size_t) N);
        for (auto& v : in) v = nd (rng);
        std::vector<float> L1 ((size_t) N), R1 ((size_t) N), L2 ((size_t) N), R2 ((size_t) N);
        BinauralPanner a, b;
        a.prepare (&set, 48000.0, 512);
        b.prepare (&set, 48000.0, 512);
        a.setTarget (-40.0f, 20.0f, 2.0f);
        b.setTarget (-40.0f, 20.0f, 2.0f);
        a.process (in.data(), L1.data(), R1.data(), N);
        for (int s = 0; s < N; s += 64) b.process (in.data() + s, L2.data() + s, R2.data() + s, 64);
        float d = 0;
        for (int i = 0; i < N; ++i) d = std::max (d, std::max (std::abs (L1[(size_t) i] - L2[(size_t) i]), std::abs (R1[(size_t) i] - R2[(size_t) i])));
        std::printf("  difference max %.3g\n", d);
        CHECK (d < 1.0e-5f, "blocs de 512 vs 64 identiques");
    }

    // ---- C : source en mouvement (tour complet) : pas de NaN, pas de saut violent, droite/gauche corrects
    std::printf("Test C : source mobile (tour de 2 s, blocs de 256)\n");
    {
        BinauralPanner p;
        p.prepare (&set, 48000.0, 256);
        std::mt19937 rng (2);
        std::normal_distribution<float> nd (0.0f, 0.3f);
        const int total = 96000, blk = 256;
        std::vector<float> in ((size_t) total), L ((size_t) total), R ((size_t) total);
        for (auto& v : in) v = nd (rng);
        for (int s = 0; s < total; s += blk)
        {
            const float az = 360.0f * (float) s / (float) total;  // SOFA : 0 -> 90 (gauche) -> 180 -> 270 (droite)
            p.setTarget (az, 0.0f, 1.5f);
            p.process (in.data() + s, L.data() + s, R.data() + s, blk);
        }
        bool finite = true;
        float peak = 0;
        for (int i = 0; i < total; ++i)
        {
            finite = finite && std::isfinite (L[(size_t) i]) && std::isfinite (R[(size_t) i]);
            peak = std::max (peak, std::max (std::abs (L[(size_t) i]), std::abs (R[(size_t) i])));
        }
        CHECK (finite, "aucune valeur NaN/inf");
        std::printf("  crete %.2f\n", peak);
        CHECK (peak < 5.0f, "niveau raisonnable");
        auto rms = [&] (const std::vector<float>& v, int a, int b) { double e = 0; for (int i = a; i < b; ++i) e += v[(size_t) i] * v[(size_t) i]; return std::sqrt (e / (b - a)); };
        // vers 0.5 s (az ~ 90, gauche) et 1.5 s (az ~ 270, droite)
        const double l1 = rms (L, 22000, 26000), r1 = rms (R, 22000, 26000);
        const double l2 = rms (L, 70000, 74000), r2 = rms (R, 70000, 74000);
        std::printf("  a 0.5 s : G %.3f D %.3f | a 1.5 s : G %.3f D %.3f\n", l1, r1, l2, r2);
        CHECK (l1 > r1 && r2 > l2, "gauche a 0.5 s, droite a 1.5 s");
    }

    // ---- D : reechantillonnage 44.1 kHz : gain DC conserve
    std::printf("Test D : reechantillonnage 48k -> 44.1k\n");
    {
        HrtfSet s2 = set.resampledTo (44100.0);
        double sumA = 0, sumB = 0;
        for (int i = 0; i < set.nTaps; ++i) sumA += set.hrir (100, 0)[i];
        for (int i = 0; i < s2.nTaps; ++i) sumB += s2.hrir (100, 0)[i];
        std::printf("  taps %d -> %d, somme IR %.4f -> %.4f\n", set.nTaps, s2.nTaps, sumA, sumB);
        CHECK (std::abs (sumA - sumB) < 0.05 * std::max (1.0e-3, std::abs (sumA)) + 0.01, "gain DC conserve (+-)");
    }

    std::printf("\n%s (%d echec(s))\n", failures == 0 ? "TOUS LES TESTS PASSENT" : "ECHEC", failures);
    return failures == 0 ? 0 : 1;
}
