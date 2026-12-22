// Tests de l'envoi LFE.  Compilation :
//   g++ -O2 -std=c++17 -Wall -Wextra -I../Source test_lfe.cpp -o test_lfe && ./test_lfe
#include "LfeSend.h"
#include <cstdio>
#include <vector>

static int failures = 0;
#define CHECK(cond, msg) do { if (!(cond)) { std::printf("  [ECHEC] %s\n", msg); ++failures; } else { std::printf("  [ok]    %s\n", msg); } } while (0)

// gain (dB) d'un sinus identique sur tous les canaux
static double gainAt (double fs, double f, int channels, int skip)
{
    sawtch::LfeSend s;
    s.prepare (fs);
    const int n = (int) fs;
    std::vector<float> x ((size_t) n), y ((size_t) n);
    for (int i = 0; i < n; ++i) x[(size_t) i] = 0.5f * (float) std::sin (6.283185307179586 * f * i / fs);
    std::vector<const float*> in ((size_t) channels, x.data());
    s.process (in.data(), channels, skip, y.data(), n);
    double a = 0, b = 0;
    for (int i = n / 2; i < n; ++i) { a += (double) x[(size_t) i] * x[(size_t) i]; b += (double) y[(size_t) i] * y[(size_t) i]; }
    return 10.0 * std::log10 (b / a);
}

int main()
{
    for (double fs : { 44100.0, 48000.0, 96000.0 })
    {
        const double g30 = gainAt (fs, 30, 1, -1), g120 = gainAt (fs, 120, 1, -1), g480 = gainAt (fs, 480, 1, -1);
        std::printf ("  %.0f Hz : 30 Hz %.2f dB, 120 Hz %.2f dB, 480 Hz %.1f dB\n", fs, g30, g120, g480);
        CHECK (std::abs (g30) < 0.3 && std::abs (g120 + 6.02) < 0.1 && g480 < -45.0, "passe-bas 120 Hz, 24 dB/octave");
    }
    CHECK (std::abs (gainAt (48000, 30, 2, -1)) < 0.3, "stereo : un kick au centre garde son niveau");
    CHECK (std::abs (gainAt (48000, 30, 3, 2)) < 0.3, "le LFE d'entree n'est pas repris");
    std::printf ("\n%s (%d echec(s))\n", failures == 0 ? "TOUS LES TESTS PASSENT" : "ECHEC", failures);
    return failures == 0 ? 0 : 1;
}
