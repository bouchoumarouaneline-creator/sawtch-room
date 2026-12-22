// Tests multicanal : placement sur les haut-parleurs (VBAP), mode BED, salle.  Compilation :
//   g++ -O2 -std=c++17 -Wall -Wextra -I../Source test_bed.cpp -o test_bed && ./test_bed
#include "BedMotion.h"
#include <cstdio>
#include <random>

using namespace sawtch;
static int failures = 0;
#define CHECK(cond, msg) do { if (!(cond)) { std::printf("  [ECHEC] %s\n", msg); ++failures; } else { std::printf("  [ok]    %s\n", msg); } } while (0)

int main()
{
    const float room[4] = { 6.0f, 8.0f, 3.2f, 0.22f };
    for (int channels : { 6, 8, 10, 12 })
    {
        const auto spk = presetLayout (channels);
        std::printf ("%d canaux\n", channels);
        VbapRenderer v;
        v.setLayout (spk);

        bool power = true, own = true, mirror = true;
        for (int az = -180; az < 180; az += 5)
            for (int el = -30; el <= 90; el += 15)
            {
                float g[16] = {}, m[16] = {};
                v.gains ((float) az, (float) el, g);
                v.gains ((float) -az, (float) el, m);
                double p = 0;
                for (int c = 0; c < channels; ++c) p += (double) g[c] * g[c];
                power = power && std::abs (p - 1.0) < 1e-3 && g[3] == 0.0f;
                for (int c = 0; c < channels; ++c)
                    for (int d = 0; d < channels; ++d)
                        if (! spk[(size_t) c].lfe && ! spk[(size_t) d].lfe && spk[(size_t) c].az == -spk[(size_t) d].az && spk[(size_t) c].el == spk[(size_t) d].el)
                            mirror = mirror && std::abs (g[c] - m[d]) < 2e-3f;
            }
        for (int c = 0; c < channels; ++c)
            if (! spk[(size_t) c].lfe)
            {
                float g[16] = {};
                v.gains (spk[(size_t) c].az, spk[(size_t) c].el, g);
                own = own && g[c] > 0.999f;
            }
        CHECK (power, "puissance constante partout, rien dans le LFE");
        CHECK (own, "un objet place sur un haut-parleur ne sort que de lui");
        CHECK (mirror, "gauche et droite symetriques");

        // mode BED : reglages neutres = identique au bit pres ; salle = dans tous les haut-parleurs sauf le LFE
        const int n = 256;
        std::mt19937 rng (1);
        std::uniform_real_distribution<float> noise (-0.3f, 0.3f);
        std::vector<std::vector<float>> buf ((size_t) channels, std::vector<float> ((size_t) n)), ref;
        std::vector<float*> ch;
        for (auto& b : buf) ch.push_back (b.data());
        BedMotion bed;
        bed.prepare (spk, nullptr, 48000.0, n, 0);
        bool same = true, finite = true;
        std::vector<double> added ((size_t) channels, 0.0);
        for (int k = 0; k < 400; ++k)
        {
            for (auto& b : buf) for (auto& x : b) x = noise (rng);
            ref = buf;
            const bool wet = k >= 100;
            bed.setParams (0, 0, 1, room[0], room[1], room[2], room[3], wet ? 0.5f : 0.0f, false);
            bed.process (ch.data(), n);
            for (int c = 0; c < channels; ++c)
                for (int i = 0; i < n; ++i)
                {
                    const float d = buf[(size_t) c][(size_t) i] - ref[(size_t) c][(size_t) i];
                    if (! wet) same = same && d == 0.0f;
                    else added[(size_t) c] += (double) d * d;
                    finite = finite && std::isfinite (buf[(size_t) c][(size_t) i]);
                }
        }
        bool everywhere = added[3] == 0.0;
        for (int c = 0; c < channels; ++c) if (c != 3) everywhere = everywhere && added[(size_t) c] > 1.0;
        CHECK (same, "BED neutre : le mix sort identique au bit pres");
        CHECK (everywhere, "la salle sort de tous les haut-parleurs, jamais du LFE");
        CHECK (finite, "aucune valeur infinie");
    }
    std::printf ("\n%s (%d echec(s))\n", failures == 0 ? "TOUS LES TESTS PASSENT" : "ECHEC", failures);
    return failures == 0 ? 0 : 1;
}
