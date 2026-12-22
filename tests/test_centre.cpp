// Milieu d'une paire stereo (StereoCentre) : voix, kick et basse sans creux, le reste a sa place, aucun effet sur les anciens projets.
#include <cstdio>
#include <fstream>
#include <iterator>
#include <random>

#include "BedCore.h"
#include "HrtfBank.h"
#include "SpatialEngine.h"

using namespace sawtch;
using V = std::vector<float>;
static int failures = 0;
static void check (bool ok, const char* what) { std::printf ("%s  %s\n", ok ? "[ok]  " : "[FAIL]", what); failures += ok ? 0 : 1; }

static V noise (size_t n, unsigned seed) { std::mt19937 g (seed); std::normal_distribution<float> d (0, 0.1f); V v (n); for (auto& x : v) x = d (g); return v; }

// energie d'un signal autour de f (deux passe-bande en serie), apres une demi-seconde
static double band (const V& x, double f, double fs)
{
    const double w = 6.283185307 * f / fs, al = std::sin (w) / 8, a0 = 1 + al, b0 = al / a0, a1 = -2 * std::cos (w) / a0, a2 = (1 - al) / a0;
    double z[2][2] = {}, e = 0;
    for (size_t i = 0; i < x.size(); ++i)
    {
        double v = x[i];
        for (auto& s : z) { const double o = b0 * v + s[0]; s[0] = s[1] - a1 * o; s[1] = -b0 * v - a2 * o; v = o; }
        if ((double) i > fs / 2) e += v * v;
    }
    return e;
}
// plus grand ecart de couleur (dB) entre la sortie et l'entree, 125 Hz a 10 kHz, autour de la moyenne
static double colour (const V& l, const V& r, const V& oL, const V& oR, double fs)
{
    double lo = 1e9, hi = -1e9;
    for (double f = 125; f < 10001; f *= 1.2599)
    {
        const double d = 10 * std::log10 ((band (oL, f, fs) + band (oR, f, fs)) / (band (l, f, fs) + band (r, f, fs)));
        lo = std::min (lo, d); hi = std::max (hi, d);
    }
    return hi - lo;
}
static void engine (const HrtfSet* h, double fs, const V& l, const V& r, float az, V& oL, V& oR)
{
    SpatialEngine e; e.prepare (h, fs, 512); e.setStereo (true); e.setAir (0.06f);
    oL.assign (l.size(), 0); oR = oL;
    for (size_t i = 0; i + 512 <= l.size(); i += 512) { e.setParams (az, 0, 1, {}, 0); e.process (&l[i], &r[i], &oL[i], &oR[i], 512); }
}

int main (int argc, char** argv)
{
    std::ifstream in (argc > 1 ? argv[1] : "Resources/hrtf_sadie_d2_48k.bin", std::ios::binary);
    std::vector<char> raw ((std::istreambuf_iterator<char> (in)), std::istreambuf_iterator<char>());
    for (double fs : { 44100.0, 48000.0, 96000.0 })
    {
        std::printf ("-- %.0f Hz\n", fs);
        const auto nat = HrtfBank::get (raw.data(), raw.size(), fs, true), org = HrtfBank::get (raw.data(), raw.size(), fs, false);
        if (! nat || ! org) { check (false, "HRTF lisible"); return 1; }
        check (org->pair.empty() && ! nat->pair.empty(), "milieu separe : timbre naturel seulement");
        const size_t n = (size_t) (fs * 3) / 512 * 512;
        const V a = noise (n, 1), b = noise (n, 2);
        V oL, oR, pL, pR;

        engine (nat.get(), fs, a, a, 0, oL, oR);
        const double same = colour (a, a, oL, oR, fs);
        HrtfSet without = *nat; without.pair.clear();
        engine (&without, fs, a, a, 0, pL, pR);
        const double was = colour (a, a, pL, pR, fs);
        engine (nat.get(), fs, a, b, 0, oL, oR);
        const double diff = colour (a, b, oL, oR, fs);
        std::printf ("ecart de couleur : L = R %.1f dB (avant %.1f), L et R differents %.1f dB\n", same, was, diff);
        check (same < 3.0 && was > 7.0, "voix au milieu : plus de creux");
        check (diff < 3.0, "L et R differents : son du mix");

        // son panoramique (-6 dB a droite), piste a 60 degres : meme son qu'une seule source a sa place (~11 degres)
        {
            V half (n), one (n); for (size_t i = 0; i < n; ++i) { half[i] = 0.5f * a[i]; one[i] = 1.118034f * a[i]; }
            engine (nat.get(), fs, a, half, 60, oL, oR); engine (&without, fs, a, half, 60, pL, pR);
            const double c1 = colour (a, half, oL, oR, fs), c0 = colour (a, half, pL, pR, fs);
            SpatialEngine e; e.prepare (nat.get(), fs, 512); e.setAir (0.06f);
            V iL (n), iR (n); for (size_t i = 0; i < n; i += 512) { e.setParams (70.9f, 0, 1, {}, 0); e.process (&one[i], &iL[i], &iR[i], 512); }
            const auto ears = [&] (const V& x, const V& y) { double d = 0; int c = 0; for (double f = 250; f < 4001; f *= 2, ++c) d += 10 * std::log10 (band (x, f, fs) / band (y, f, fs)); return d / c; };
            std::printf ("piste a 60 degres, son a -6 dB : couleur %.1f dB (sans %.1f), ecart entre oreilles %.1f dB (ideal %.1f)\n", c1, c0, ears (oL, oR), ears (iL, iR));
            check (c1 < 3.0 && c0 > 4.0, "son panoramique : plus de creux, meme sur le cote");
            check (std::abs (ears (oL, oR) - ears (iL, iR)) < 1.5, "son panoramique : a sa place");
        }

        // son d'un seul cote : identique, il ne bouge pas
        const V zero (n, 0.0f);
        engine (nat.get(), fs, a, zero, 0, oL, oR); engine (&without, fs, a, zero, 0, pL, pR);
        double w = 0, ref = 0; for (size_t i = 0; i < n; ++i) { w += std::pow (oL[i] - pL[i], 2) + std::pow (oR[i] - pR[i], 2); ref += pL[i] * pL[i] + pR[i] * pR[i]; }
        check (w < 1e-8 * ref, "un seul cote : inchange");

        // bed : meme resultat que la piste stereo, au gain 0.7071 pres ; silence -> silence
        BedBinaural bed; bed.prepare (nat.get(), fs, 512, presetLayout (10));
        for (int c = 0; c < 10; ++c) { const auto s = presetLayout (10)[(size_t) c]; bed.setDirection (c, s.az, s.el, 1); }
        V bL (n), bR (n);
        engine (nat.get(), fs, a, a, 0, oL, oR);
        for (size_t i = 0; i < n; i += 512)
        {
            const float* ch[10]; for (auto& c : ch) c = &zero[i];
            ch[0] = ch[1] = &a[i];
            bed.process (ch, &bL[i], &bR[i], 512);
        }
        double worst = 0; for (size_t i = 0; i + 256 < n; ++i) worst = std::max (worst, (double) std::abs (0.7071f * bL[i] - oL[i + 256]));
        check (worst < 1e-3, "bed et piste stereo : meme son au milieu");
        BedBinaural quiet; quiet.prepare (nat.get(), fs, 512, presetLayout (10));
        const float* z[10]; for (auto& c : z) c = zero.data();
        quiet.process (z, bL.data(), bR.data(), 4096);
        float pk = 0; for (int i = 0; i < 4096; ++i) pk = std::max (pk, std::abs (bL[(size_t) i]));
        check (pk == 0.0f, "silence -> silence");

        // passage de L = R a L et R differents, d'un coup : pas de clic (graves seuls : rien ne doit apparaitre dans les aigus)
        V l (n), r (n);
        for (size_t i = 0; i < n; ++i)
        {
            const double t = (double) i / fs, p = std::fmod (t, 0.5) < 0.25 ? 0.0 : 1.5707963;
            const double e = 0.5 - 0.5 * std::cos (6.283185307 * std::fmod (t, 0.25) / 0.25);
            l[i] = (float) (0.3 * std::sin (6.283185307 * 150 * t)); r[i] = (float) (0.3 * ((1 - e) * std::sin (6.283185307 * 150 * t) + e * std::sin (6.283185307 * 150 * t + p)));
        }
        engine (nat.get(), fs, l, r, 0, oL, oR); engine (&without, fs, l, r, 0, pL, pR);
        const double high = 10 * std::log10 ((band (oL, 5000, fs) + 1e-20) / band (oL, 150, fs)), before = 10 * std::log10 ((band (pL, 5000, fs) + 1e-20) / band (pL, 150, fs));
        std::printf ("aigus parasites pendant les changements : %.0f dB (sans : %.0f)\n", high, before);
        check (high < -80, "pas de clic quand le mix change");
    }
    {
        // changement de timbre : l'ancien jeu est libere, le moteur ne doit plus le lire
        auto nat = HrtfBank::get (raw.data(), raw.size(), 48000, true);
        const auto org = HrtfBank::get (raw.data(), raw.size(), 48000, false);
        SpatialEngine e, fresh; e.setStereo (true); fresh.setStereo (true);
        e.prepare (nat.get(), 48000, 512); e.setParams (20, 0, 1, {}, 0);
        e.stop(); nat.reset(); e.prepare (org.get(), 48000, 512); fresh.prepare (org.get(), 48000, 512);
        const V a = noise (4096, 5); V l (4096), r (4096), l2 (4096), r2 (4096);
        for (size_t i = 0; i < 4096; i += 512) for (auto* p : { &e, &fresh }) { p->setParams (40, 0, 1, {}, 0); p->process (&a[i], &a[i], p == &e ? &l[i] : &l2[i], p == &e ? &r[i] : &r2[i], 512); }
        check (l == l2 && r == r2, "retour au son d'origine : exact, sans reste du naturel");
    }
    std::printf (failures ? "%d ECHEC(S)\n" : "TOUT EST BON\n", failures);
    return failures ? 1 : 0;
}
