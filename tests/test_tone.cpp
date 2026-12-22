// Timbre naturel (HrtfTone, HrtfBank) : plat a toutes les frequences d'echantillonnage, direction gardee,
// mesure d'origine intacte pour les projets d'avant, un seul jeu en memoire pour tous les plugins.
#include <cstdio>
#include <fstream>
#include <iterator>

#include "HrtfBank.h"

using namespace sawtch;
static int fails = 0;
static void check (bool ok, const char* t) { std::printf ("  [%s] %s\n", ok ? "ok   " : "ECHEC", t); fails += ! ok; }

static std::complex<double> at (const HrtfSet& s, int p, int c, double hz)
{
    std::complex<double> a = 0;
    for (int i = 0; i < s.nTaps; ++i) a += (double) s.hrir (p, c)[i] * std::polar (1.0, -6.283185307179586 * hz / s.fs * i);
    return a;
}
static double level (const HrtfSet& s, int p, double hz)   // tiers d'octave, moyenne des deux oreilles
{
    double e = 0;
    for (int q = -4; q <= 4; ++q) for (int c = 0; c < 2; ++c) e += std::norm (at (s, p, c, hz * std::pow (2.0, q / 27.0)));
    return 10.0 * std::log10 (e / 18.0);
}

int main (int argc, char** argv)
{
    if (argc < 2) return 2;
    std::ifstream f (argv[1], std::ios::binary);
    const std::vector<char> b ((std::istreambuf_iterator<char> (f)), std::istreambuf_iterator<char>());
    HrtfSet raw;
    if (! raw.loadFromMemory (b.data(), b.size())) return 2;

    for (double fs : { 44100.0, 48000.0, 96000.0 })
    {
        const auto org = HrtfBank::get (b.data(), b.size(), fs, false), nat = HrtfBank::get (b.data(), b.size(), fs, true);
        check (org->ir == raw.resampledTo (fs).ir, "projets d'avant : HRTF d'origine, au bit pres");
        check (nat == HrtfBank::get (b.data(), b.size(), fs, true), "un seul jeu partage");
        double worst = 0, ears = 0;
        const HrtfSet same = HrtfTone::atRate (raw, fs);
        for (float az : { 0.0f, 30.0f, 60.0f, 110.0f, 150.0f, 180.0f, 270.0f })
        {
            float x, y, z; HrtfSet::unitVector (az, 0.0f, x, y, z);
            const int p = nat->nearest (x, y, z);
            for (double hz : { 125.0, 250.0, 500.0, 1000.0, 2000.0, 4000.0, 8000.0, 10000.0 })
            {
                worst = std::max (worst, std::abs (level (*nat, p, hz) + 4.1));
                ears = std::max (ears, std::abs ((at (*nat, p, 0, hz) / at (*nat, p, 1, hz)) / (at (same, p, 0, hz) / at (same, p, 1, hz)) - 1.0));
            }
        }
        std::printf ("  %.0f Hz : ecart de timbre %.2f dB, rapport entre les oreilles %.4f\n", fs, worst, ears);
        check (worst < 1.2, "timbre plat, meme niveau");
        check (ears < 0.02, "direction (ITD, ILD) inchangee");
    }
    { std::weak_ptr<const HrtfSet> w = HrtfBank::get (b.data(), b.size(), 88200.0, true); check (w.expired(), "libere avec le dernier plugin"); }
    check (HrtfBank::get (b.data(), 10, 32000.0, true) == nullptr, "donnees invalides refusees");
    std::printf ("%d echec(s)\n", fails);
    return fails ? 1 : 0;
}
