// Tests de la loi de distance (inverse du carre).  Compilation :
//   g++ -O2 -std=c++17 -Wall -Wextra -pthread -I../Source test_distance.cpp -o test_distance && ./test_distance hrtf.bin
#include "SpatialEngine.h"
#include <cstdio>
#include <fstream>
#include <iterator>

using namespace sawtch;
static int failures = 0;
#define CHECK(cond, msg) do { if (!(cond)) { std::printf("  [ECHEC] %s\n", msg); ++failures; } else { std::printf("  [ok]    %s\n", msg); } } while (0)

static double db (double x) { return 20.0 * std::log10 (x); }

int main (int argc, char** argv)
{
    const auto level = [] (int version, float d) { return db (DistanceLaw::source (version, d) / d); };
    bool six = true, old = true, down = true;
    for (float d = 1.25f; d <= 6.0f; d += 0.25f) six = six && std::abs (level (2, 2 * d) - level (2, d) + 6.0206) < 0.01;
    for (float d = 0.5f; d <= 12.0f; d += 0.25f)
    {
        old = old && DistanceLaw::source (1, d) == 1.0f;
        down = down && level (2, d + 0.25f) <= level (2, d) + 1e-4;
    }
    CHECK (six, "-6 dB a chaque doublement, de 1.25 a 12 m");
    CHECK (std::abs (level (2, 2.5f)) < 0.01, "0 dB a la valeur de depart (2.5 m)");
    CHECK (std::abs (level (2, 0.5f) - 6.02) < 0.01, "+6 dB au plus, tout pres");
    CHECK (down, "le niveau ne remonte jamais quand on s'eloigne");
    CHECK (old, "projets d'avant : aucun gain ajoute");

    bool stable = true;   // au-dela du mur : toujours la meme distance, et le moteur ne la change plus
    for (float az = -180; az < 180; az += 7) for (float el = -30; el <= 90; el += 11)
    {
        const float w = wallDistance (6, 8, 3.2f, az, el);
        for (float d = 0.5f; d <= 12.0f; d += 0.5f)
        {
            const float in = std::min (d, w);
            stable = stable && fitDistance (6, 8, 3.2f, az, el, in) == std::max (0.25f, in);
        }
    }
    CHECK (stable, "mur : distance exacte, sans oscillation");

    const float comp = 0.7071f * DistanceLaw::stereo (3, true);
    CHECK (std::abs (comp - 1.0f) < 1.0e-4f, "piste stereo : 0 dB a 2.5 m");
    CHECK (std::abs (2 * DistanceLaw::bypass (3, false) * DistanceLaw::bypass (3, false) - 1.0f) < 1.0e-4f, "bypass mono : meme puissance qu'a l'entree");
    CHECK (DistanceLaw::stereo (3, false) == 1.0f && DistanceLaw::bypass (3, true) == 1.0f, "mono actif et bypass stereo : inchanges");
    CHECK (DistanceLaw::stereo (2, true) == 1.0f && DistanceLaw::bypass (2, false) == 1.0f && DistanceLaw::stereo (1, true) == 1.0f, "projets 0.4.49 / 0.4.50 et avant : inchanges");

    HrtfSet set;
    std::ifstream f (argc > 1 ? argv[1] : "hrtf.bin", std::ios::binary);
    const std::vector<char> bytes ((std::istreambuf_iterator<char> (f)), {});
    CHECK (set.loadFromMemory (bytes.data(), bytes.size()), "HRTF chargee");
    if (failures == 0)
    {
        const auto tone = [&] (float hz, float d, float air)
        {
            BinauralPanner p;
            p.prepare (&set, 48000.0, 512);
            p.setAir (air);
            p.setTarget (0, 0, d);
            std::vector<float> x (48000), l (48000), r (48000);
            for (int i = 0; i < 48000; ++i) x[(size_t) i] = 0.1f * (float) std::sin (6.283185307 * hz * i / 48000.0);
            p.process (x.data(), l.data(), r.data(), 48000);
            double e = 0;
            for (int i = 24000; i < 48000; ++i) e += (double) l[(size_t) i] * l[(size_t) i];
            return 0.5 * db (e);
        };
        const double low = tone (300, 12, 0.06f) - tone (300, 1, 0.06f), high = tone (8000, 12, 0.06f) - tone (8000, 1, 0.06f);
        const double highOld = tone (8000, 12, 0.35f) - tone (8000, 1, 0.35f);
        std::printf ("  1 -> 12 m : 300 Hz %.1f dB, 8 kHz %.1f dB (avant : %.1f dB)\n", low, high, highOld);
        CHECK (std::abs (low + 21.6) < 0.2, "le moteur suit 1/d");
        CHECK (low - high > 0.5 && low - high < 2.0, "aigus : 1 a 2 dB de moins a 12 m");
        CHECK (low - highOld > 5.0, "projets d'avant : meme filtre qu'avant");
    }
    std::printf ("\n%s (%d echec(s))\n", failures == 0 ? "TOUS LES TESTS PASSENT" : "ECHEC", failures);
    return failures == 0 ? 0 : 1;
}
