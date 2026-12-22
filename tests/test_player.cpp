// SAWTCH ADM - lecteur : ./test_player hrtf.bin fichier_adm.wav
#include "AdmPlayer.h"
using namespace sawtch;
static int bad = 0;
static void check (bool ok, const char* m) { std::printf ("  [%s] %s\n", ok ? "ok   " : "ECHEC", m); bad += ! ok; }
static void ready (adm::Player& p) { while (! p.ready()) std::this_thread::sleep_for (std::chrono::milliseconds (1)); }
static void pull (adm::Player& p, std::vector<float>& L, std::vector<float>& R, int n)
{
    const size_t a = L.size(); L.resize (a + (size_t) n); R.resize (a + (size_t) n);
    for (int i = 0; i < n; i += 441) { ready (p); p.pull (&L[a + (size_t) i], &R[a + (size_t) i], std::min (441, n - i)); }
}
static float jumpMax (const std::vector<float>& v, size_t a, size_t b) { float m = 0; for (size_t i = a + 1; i < b; ++i) m = std::max (m, std::fabs (v[i] - v[i - 1])); return m; }
int main (int c, char** v)
{
    if (c < 3) return 1;
    std::ifstream hf (v[1], std::ios::binary); std::vector<char> hb ((std::istreambuf_iterator<char> (hf)), {});
    HrtfSet h; check (h.loadFromMemory (hb.data(), hb.size()), "HRTF");
    adm::File f, g; check (f.open (v[2]) == adm::File::Result::Ok && g.open (v[2]) == adm::File::Result::Ok, "ouverture");
    const int rate = (int) f.w.rate; const size_t N = std::min<size_t> (f.frames, (size_t) rate * 20);
    adm::Renderer ref (g, &h); std::vector<float> rl (N + 512), rr (N + 512);
    for (size_t i = 0; i + 512 <= rl.size(); i += 512) ref.process (&rl[i], &rr[i], 512);

    adm::Player p (f, &h); std::vector<float> L, R;
    pull (p, L, R, 4410); check (jumpMax (L, 0, L.size()) == 0 && p.position() == 0, "pause : silence, position 0");
    L.clear(); R.clear(); p.setPlaying (true); pull (p, L, R, (int) N);
    float d = 0; for (size_t i = 600; i < N; ++i) d = std::max ({ d, std::fabs (L[i] - rl[i]), std::fabs (R[i] - rr[i]) });
    std::printf ("  ecart max avec le rendu : %g\n", d); check (d < 1e-6f, "ecoute = rendu hors-ligne");
    check (p.position() + 256 == N || p.position() == f.frames, "position exacte"); check (p.underruns() == 0, "aucune coupure");
    const float natural = jumpMax (L, 0, N);

    // position au milieu : meme son que le rendu apres le temps de remplissage des filtres
    const std::uint64_t at = (N / 512 / 2) * 512; p.seek (at); L.clear(); R.clear(); pull (p, L, R, rate);
    d = 0; for (size_t i = 24000; i < (size_t) rate && at + i < N; ++i) d = std::max (d, std::fabs (L[i] - rl[at + i]));
    std::printf ("  ecart apres saut : %g\n", d); check (d < 0.02f, "saut : bon endroit");
    // changement de timbre pendant la lecture : meme position, meme son que le rendu avec ces HRTF
    {
        const HrtfSet nat = HrtfTone::neutral (h, 1.0f);
        float worst = 0; double ears = 0;   // timbre plat, direction gardee
        for (float az : { 0.0f, 30.0f, 90.0f, 135.0f, 180.0f }) for (int hz : { 100, 500, 1000, 3000, 5000, 8000 })
        {
            float x, y, z; HrtfSet::unitVector (az, 0, x, y, z); const int k = h.nearest (x, y, z);
            auto pw = [&] (const HrtfSet& s, int c) { double t = 0; for (int q = -3; q <= 3; ++q) { std::complex<double> a = 0; const double w = 6.283185307 * hz * std::pow (2.0, q / 18.0) / s.fs; for (int i = 0; i < s.nTaps; ++i) a += (double) s.hrir (k, c)[i] * std::polar (1.0, -w * i); t += std::norm (a); } return t / 7; };
            worst = std::max (worst, (float) std::fabs (10 * std::log10 ((pw (nat, 0) + pw (nat, 1)) / 2) + 3.9));
            // rapport complexe G/D a cette frequence exacte : niveau ET phase, donc ITD et ILD
            auto at = [&] (const HrtfSet& s, int c) { std::complex<double> a = 0; for (int i = 0; i < s.nTaps; ++i) a += (double) s.hrir (k, c)[i] * std::polar (1.0, -6.283185307 * hz / s.fs * i); return a; };
            const auto q = (at (nat, 0) / at (nat, 1)) / (at (h, 0) / at (h, 1));
            ears = std::max (ears, std::abs (q - 1.0));
        }
        std::printf ("  timbre naturel : ecart max %.2f dB, rapport entre les oreilles change de %.4f\n", worst, ears); check (ears < 0.01, "direction (ITD, ILD) inchangee"); check (worst < 1.0f, "timbre naturel plat a 1 dB");
        const std::uint64_t q0 = p.position(); p.setHrtf (&nat); L.clear(); R.clear(); pull (p, L, R, 24000);
        check (p.position() > q0 + 23000 && p.position() < q0 + 24001 + 8192, "timbre : position gardee");
        p.setHrtf (&h); pull (p, L, R, 4410);
    }
    for (int k = 0; k < 40; ++k) { p.seek ((std::uint64_t) (k * 7919) % f.frames); pull (p, L, R, 441); }
    p.setPlaying (false); pull (p, L, R, 2205); p.setPlaying (true); pull (p, L, R, 4410);
    std::printf ("  plus grand saut entre echantillons : %.4f (naturel %.4f)\n", jumpMax (L, 0, L.size()), natural); check (jumpMax (L, 0, L.size()) < 2.5f * natural + 0.02f, "sauts et pause sans clic");

    p.setPlaying (false); p.seek (0); pull (p, L, R, 2205); check (p.position() == 0, "stop : retour exact a 0"); p.setPlaying (true);
    for (size_t i = 0; i < f.items.size(); ++i) p.setGain (i, 0.0f);
    pull (p, L, R, adm::Player::kRing + 4096); L.clear(); R.clear(); pull (p, L, R, 4410);
    float q = 0; for (float x : L) q = std::max (q, std::fabs (x)); check (q < 1e-4f, "tout muet : silence");
    p.seek (f.frames > 1000 ? f.frames - 1000 : 0); pull (p, L, R, 4410); check (p.finished() && ! p.playing() && p.position() == f.frames, "fin du fichier : arret");
    p.setPlaying (true); pull (p, L, R, 4410); check (p.playing() && p.position() > 0 && p.position() < 9000, "lecture apres la fin : reprend au debut");
    std::printf ("%d echec(s)\n", bad); return bad != 0;
}
