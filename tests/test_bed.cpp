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
    // piste dans un autre format que la sortie : le bed s'adapte
    std::printf ("formats differents\n");
    const std::vector<SpeakerDef> f50 { { 30, 0, false }, { -30, 0, false }, { 0, 0, false }, { 110, 0, false }, { -110, 0, false } };
    const std::vector<SpeakerDef> quad { { 30, 0, false }, { -30, 0, false }, { 110, 0, false }, { -110, 0, false } };
    const std::vector<SpeakerDef> lcr { { 30, 0, false }, { -30, 0, false }, { 0, 0, false } };
    const std::vector<std::vector<SpeakerDef>> all { f50, quad, lcr, presetLayout (6), presetLayout (8), presetLayout (10), presetLayout (12) };
    bool power = true, side = true, lfe = true, own = true;
    for (auto& in : all)
        for (auto& out : all)
            for (bool old : { false, true })
            {
                VbapRenderer v;
                v.setLayout (out);
                BedMap m;
                m.set (in, v, old);
                bool outLfe = false;
                for (auto& d : out) outLfe = outLfe || d.lfe;
                for (size_t s = 0; s < in.size(); ++s)
                {
                    double p = 0, wrong = 0;
                    for (size_t c = 0; c < out.size(); ++c)
                    {
                        const double g = m.g[s][c];
                        p += g * g;
                        if (in[s].az * out[c].az < 0.0f && ! in[s].lfe) wrong += g * g;
                        lfe = lfe && (g == 0.0 || in[s].lfe == out[c].lfe);
                        if (! old && ! in[s].lfe && ! out[c].lfe && in[s].az == out[c].az && in[s].el == out[c].el) own = own && g == 1.0;
                    }
                    power = power && std::abs (p - (in[s].lfe && ! outLfe ? 0.0 : 1.0)) < 1e-3;
                    side = side && wrong < 1e-6;
                }
            }
    CHECK (power, "chaque canal garde sa puissance, vers tous les formats");
    CHECK (side, "rien ne passe de l'autre cote");
    CHECK (lfe, "le LFE va au LFE, et lui seul");
    CHECK (own, "un haut-parleur present dans les deux formats est repris tel quel");
    {
        const auto in = presetLayout (6), out = presetLayout (12);
        const int n = 256;
        std::vector<std::vector<float>> buf (12, std::vector<float> ((size_t) n));
        std::vector<float*> ch;
        for (auto& b : buf) ch.push_back (b.data());
        const auto run = [&] (int source, float az, float el, bool old, double* e)
        {
            BedMotion bed;
            bed.prepare (in, nullptr, 48000.0, n, 0, &out, old);
            std::mt19937 rng (2);
            std::uniform_real_distribution<float> noise (-0.3f, 0.3f);
            for (int c = 0; c < 12; ++c) e[c] = 0.0;
            double total = 0.0;
            bed.setParams (az, el, 1.0f, room[0], room[1], room[2], room[3], 0.0f, false);
            for (int k = 0; k < 20; ++k)
            {
                for (auto& b : buf) for (auto& x : b) x = noise (rng);   // les canaux au-dela de l'entree sont du bruit perime
                for (int c = 0; c < 6; ++c) if (c != source) std::fill (buf[(size_t) c].begin(), buf[(size_t) c].end(), 0.0f);
                for (float x : buf[(size_t) source]) total += (double) x * x;
                bed.process (ch.data(), n);
                for (int c = 0; c < 12; ++c) for (float x : buf[(size_t) c]) e[c] += (double) x * x;
            }
            for (int c = 0; c < 12; ++c) e[c] /= total;
        };
        double e[12];
        bool front = true;
        for (int s = 0; s < 4; ++s) { run (s, 0, 0, false, e); for (int c = 0; c < 12; ++c) front = front && std::abs (e[c] - (c == s ? 1.0 : 0.0)) < 1e-6; }
        CHECK (front, "5.1 -> 7.1.4 : L, R, C et LFE inchanges, aucun son perime ailleurs");
        const auto at = [&] (float az, float el) { for (int c = 0; c < 12; ++c) if (! out[(size_t) c].lfe && out[(size_t) c].az == az && out[(size_t) c].el == el) return c; return 0; };
        run (4, 0, 0, false, e);
        CHECK (e[at (90, 0)] > 0.4 && e[at (135, 0)] > 0.2 && std::abs (e[at (90, 0)] + e[at (135, 0)] - 1.0) < 1e-3, "Ls : entre le cote et l'arriere");
        run (4, 0, 0, true, e);
        CHECK (std::abs (e[at (135, 0)] - 1.0) < 1e-3, "projet d'avant : Ls a l'arriere");
        run (0, 0, 45, false, e);
        double top = 0.0;
        for (int c = 0; c < 12; ++c) if (out[(size_t) c].el > 30.0f) top += e[c];
        CHECK (top > 0.5, "Elevation monte une piste 5.1 dans les haut-parleurs du plafond");
    }
    std::printf ("\n%s (%d echec(s))\n", failures == 0 ? "TOUS LES TESTS PASSENT" : "ECHEC", failures);
    return failures == 0 ? 0 : 1;
}
