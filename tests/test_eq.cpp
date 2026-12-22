// Tests de la correction casque.  Compilation :
//   g++ -O2 -std=c++17 -pthread -Wall -Wextra -I../Source test_eq.cpp -o test_eq && ./test_eq
#include "HeadphoneEQ.h"
#include <chrono>
#include <clocale>
#include <cstdio>
#include <random>
#include <thread>

using namespace sawtch;
static int failures = 0;
#define CHECK(cond, msg) do { if (!(cond)) { std::printf("  [ECHEC] %s\n", msg); ++failures; } else { std::printf("  [ok]    %s\n", msg); } } while (0)

// gain (dB) mesure d'un EQ sur un sinus de frequence f
static double gainAt (const EqPreset& p, double fs, double f)
{
    StereoEq eq;
    eq.prepare (fs);
    eq.setCoeffs (makeCoeffs (p, fs));
    const int N = (int) fs;  // 1 s
    std::vector<float> l ((size_t) N), r ((size_t) N);
    for (int i = 0; i < N; ++i) l[(size_t) i] = r[(size_t) i] = 0.3f * (float) std::sin (2.0 * 3.14159265358979 * f * i / fs);
    eq.process (l.data(), r.data(), N);
    double eIn = 0, eOut = 0;
    for (int i = N / 2; i < N; ++i)
    {
        const double x = 0.3 * std::sin (2.0 * 3.14159265358979 * f * i / fs);
        eIn += x * x;
        eOut += (double) l[(size_t) i] * l[(size_t) i];
    }
    return 10.0 * std::log10 (eOut / eIn);
}

int main()
{
    // ---- 1 : lecture d'un fichier AutoEq
    std::printf("Test 1 : lecture AutoEq\n");
    {
        const std::string txt =
            "Preamp: -5.8 dB\n"
            "Filter 1: ON PK Fc 21 Hz Gain 5.2 dB Q 1.00\n"
            "Filter 2: ON LSC Fc 105 Hz Gain 2.2 dB Q 0.70\n"
            "Filter 3: ON PK Fc 3200 Hz Gain -4.1 dB Q 2.30\n"
            "Filter 4: OFF PK Fc 5000 Hz Gain 1.0 dB Q 1.00\n"
            "Filter 5: ON HSC Fc 10000 Hz Gain -3.0 dB Q 0.70\n"
            "Filter 6: ON LP Fc 20000 Hz\n"
            "# commentaire\n";
        EqPreset p;
        const bool ok = parseAutoEq (txt, p);
        CHECK (ok, "fichier reconnu");
        CHECK (std::abs (p.preampDb + 5.8f) < 1e-4f, "preamp -5.8 dB");
        CHECK (p.filters.size() == 4, "4 filtres actifs (OFF et LP ignores)");
        CHECK (p.filters[1].type == EqType::LowShelf && p.filters[3].type == EqType::HighShelf, "types PK / LSC / HSC");
        CHECK (std::abs (p.filters[2].gainDb + 4.1f) < 1e-4f && std::abs (p.filters[2].q - 2.3f) < 1e-4f, "gain et Q lus");
        EqPreset bad;
        CHECK (! parseAutoEq ("n'importe quoi\nrien d'utile", bad), "un fichier sans EQ est refuse");
    }

    // ---- 2 : reponse en frequence
    std::printf("Test 2 : reponse en frequence (48 kHz)\n");
    {
        EqPreset pk; pk.filters.push_back ({ EqType::Peak, 1000.0f, 6.0f, 1.0f });
        const double g1k = gainAt (pk, 48000.0, 1000.0), g100 = gainAt (pk, 48000.0, 100.0);
        std::printf("  PK +6 dB @1 kHz : %.2f dB @1k, %.2f dB @100 Hz\n", g1k, g100);
        CHECK (std::abs (g1k - 6.0) < 0.3, "pic +6 dB au centre");
        CHECK (std::abs (g100) < 0.8, "pas d'effet loin du centre");

        EqPreset ls; ls.filters.push_back ({ EqType::LowShelf, 100.0f, 6.0f, 0.707f });
        const double lo = gainAt (ls, 48000.0, 20.0), hi = gainAt (ls, 48000.0, 5000.0);
        std::printf("  LSC +6 dB @100 Hz : %.2f dB @20 Hz, %.2f dB @5 kHz\n", lo, hi);
        CHECK (std::abs (lo - 6.0) < 0.6 && std::abs (hi) < 0.3, "shelf grave : +6 dB en bas, 0 en haut");

        EqPreset hs; hs.filters.push_back ({ EqType::HighShelf, 8000.0f, -4.0f, 0.707f });
        const double h15 = gainAt (hs, 48000.0, 18000.0), h200 = gainAt (hs, 48000.0, 200.0);
        std::printf("  HSC -4 dB @8 kHz : %.2f dB @18 kHz, %.2f dB @200 Hz\n", h15, h200);
        CHECK (std::abs (h15 + 4.0) < 0.8 && std::abs (h200) < 0.3, "shelf aigu : -4 dB en haut, 0 en bas");

        EqPreset pre; pre.preampDb = -3.0f; pre.filters.push_back ({ EqType::Peak, 1000.0f, 6.0f, 1.0f });
        CHECK (std::abs (gainAt (pre, 48000.0, 1000.0) - 3.0) < 0.3, "preamp -3 dB + pic +6 dB = +3 dB");
    }

    // ---- 3 : autres frequences d'echantillonnage
    std::printf("Test 3 : 44.1 kHz et 96 kHz\n");
    {
        EqPreset pk; pk.filters.push_back ({ EqType::Peak, 1000.0f, 6.0f, 1.0f });
        CHECK (std::abs (gainAt (pk, 44100.0, 1000.0) - 6.0) < 0.3, "44.1 kHz : +6 dB");
        CHECK (std::abs (gainAt (pk, 96000.0, 1000.0) - 6.0) < 0.3, "96 kHz : +6 dB");
    }

    // ---- 4 : stabilite avec un preset realiste (10 filtres, bruit)
    std::printf("Test 4 : stabilite\n");
    {
        EqPreset p; p.preampDb = -6.5f;
        const float fcs[10] = { 25, 90, 180, 450, 1200, 2800, 4200, 6500, 9500, 14000 };
        for (int i = 0; i < 10; ++i) p.filters.push_back ({ i == 1 ? EqType::LowShelf : (i == 9 ? EqType::HighShelf : EqType::Peak), fcs[i], (i % 2 ? -4.5f : 5.5f), 0.8f + 0.2f * (float) i });
        StereoEq eq; eq.prepare (48000.0); eq.setCoeffs (makeCoeffs (p, 48000.0));
        std::mt19937 rng (3); std::normal_distribution<float> nd (0.0f, 0.3f);
        std::vector<float> l (4800), r (4800);
        bool finite = true; float peak = 0;
        for (int blk = 0; blk < 100; ++blk)
        {
            for (auto& v : l) v = nd (rng);
            r = l;
            eq.process (l.data(), r.data(), 4800);
            for (float v : l) { finite = finite && std::isfinite (v); peak = std::max (peak, std::abs (v)); }
        }
        std::printf("  crete %.2f\n", peak);
        CHECK (finite && peak < 20.0f, "10 s de bruit : aucune explosion");
    }

    // ---- 5 : changement de preset sans clic
    std::printf("Test 5 : fondu enchaine (pas de clic)\n");
    {
        const double fs = 48000.0;
        EqPreset strong; strong.preampDb = -8.0f; strong.filters.push_back ({ EqType::Peak, 1000.0f, 12.0f, 1.0f });
        StereoEq eq; eq.prepare (fs);
        const int N = 48000;
        std::vector<float> l ((size_t) N), r ((size_t) N);
        for (int i = 0; i < N; ++i) l[(size_t) i] = r[(size_t) i] = 0.5f * (float) std::sin (2.0 * 3.14159265358979 * 1000.0 * i / fs);
        eq.process (l.data(), r.data(), N / 2);                       // plat
        eq.setCoeffs (makeCoeffs (strong, fs));
        eq.process (l.data() + N / 2, r.data() + N / 2, N / 2);        // fondu vers le preset
        float maxJump = 0;
        for (int i = N / 2 - 4; i < N / 2 + 2400; ++i) maxJump = std::max (maxJump, std::abs (l[(size_t) i + 1] - l[(size_t) i]));
        std::printf("  saut max entre echantillons : %.3f (sinus 0.5 a 1 kHz : pente naturelle ~0.065)\n", maxJump);
        CHECK (maxJump < 0.3f, "transition douce (pas de discontinuite)");
    }

    // ---- 6 : transfert de coefficients entre threads (seqlock)
    std::printf("Test 6 : transfert sans verrou thread message -> thread audio\n");
    {
        EqCoeffChannel ch;
        std::atomic<bool> stop { false };
        std::thread writer ([&] {
            int k = 1;
            while (! stop.load())
            {
                EqCoeffs c = flatCoeffs();
                c.n = kMaxEqFilters;
                for (int i = 0; i < kMaxEqFilters; ++i) { c.b0[i] = (float) k; c.b1[i] = (float) k; c.b2[i] = (float) k; c.a1[i] = (float) k; c.a2[i] = (float) k; }
                ch.write (c);
                ++k;
                std::this_thread::sleep_for (std::chrono::microseconds (30));   // en vrai : ~10 ecritures par seconde
            }
        });
        bool consistent = true;
        int reads = 0;
        std::uint32_t last = 0;
        EqCoeffs got;
        const auto t0 = std::chrono::steady_clock::now();
        while (std::chrono::steady_clock::now() - t0 < std::chrono::milliseconds (400))   // laisse le thread ecrivain demarrer
            if (ch.readIfNew (got, last))
            {
                ++reads;
                for (int j = 1; j < kMaxEqFilters; ++j)
                    if (got.b0[j] != got.b0[0] || got.a2[j] != got.b0[0] || got.b2[j] != got.b0[0]) consistent = false;
            }
        stop.store (true);
        writer.join();
        std::printf("  %d lectures de nouveaux coefficients\n", reads);
        CHECK (reads > 100, "des coefficients sont bien recus");
        CHECK (consistent, "jamais de coefficients a moitie ecrits");
    }

    std::printf("Lecture independante de la langue du DAW\n");
    if (std::setlocale (LC_ALL, "fr_FR.UTF-8") != nullptr || std::setlocale (LC_ALL, "de_DE.UTF-8") != nullptr)
    {
        EqPreset p;
        CHECK (parseAutoEq ("Preamp: -5.8 dB\nFilter 1: ON PK Fc 105.5 Hz Gain 2.2 dB Q 0.70\n", p) && p.filters.size() == 1, "fichier lu");
        CHECK (std::abs (p.preampDb + 5.8f) < 1e-4f && std::abs (p.filters[0].gainDb - 2.2f) < 1e-4f && std::abs (p.filters[0].q - 0.7f) < 1e-4f, "5.8 reste 5.8 (pas 5) avec une virgule decimale");
        std::setlocale (LC_ALL, "C");
    }

    std::printf("\n%s (%d echec(s))\n", failures == 0 ? "TOUS LES TESTS PASSENT" : "ECHEC", failures);
    return failures == 0 ? 0 : 1;
}
