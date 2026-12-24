// SAWTCH ADM - ecoute en direct, horloges simulees : ./test_live hrtf.bin [1|2|3]   (parties independantes ; sans numero : tout)
#include "AdmLive.h"
#include "AdmOsc.h"
using namespace sawtch;
static int bad = 0;
static void check (bool ok, const char* m) { std::printf ("  [%s] %s\n", ok ? "ok   " : "ECHEC", m); bad += ! ok; }
constexpr double FS = 48000, PI = 3.14159265358979323846;
struct Sim   // cable : blocs de 256 ; casque : blocs de n, horloge decalee de ppm
{
    adm::LiveEngine e; double ppm; int n; std::uint64_t ci = 0, co = 0; std::vector<float> L, R, in; std::function<void (float*, std::uint64_t)> gen;
    Sim (const HrtfSet* h, double p, int outBlock) : e (FS, h, false), ppm (p), n (outBlock), in (256 * 128) {}
    void run (double secs, std::function<void (double)> each = {})
    {
        const double end = std::max (ci / FS, co / (FS * (1 + ppm * 1e-6))) + secs;
        for (;;)
        {
            const double ti = (ci + 256) / FS, to = co / (FS * (1 + ppm * 1e-6)) + 0.00131;
            if (std::min (ti, to) > end) break;
            if (ti <= to)
            {
                std::fill (in.begin(), in.end(), 0.0f); for (int i = 0; i < 256; ++i) if (gen) gen (&in[(size_t) i * 128], ci + (std::uint64_t) i);
                e.feed (in.data(), 256, (double) ci, ci / FS); while (e.step()) {} ci += 256; if (each) each (ti);
            }
            else { const size_t a = L.size(); L.resize (a + (size_t) n); R.resize (a + (size_t) n); e.pull (&L[a], &R[a], n, to + 0.012); co += (std::uint64_t) n; }
        }
    }
};
// residu (dB) apres avoir retire le meilleur sinus, frequence ajustee ; lvl = amplitude
static double residue (const float* x, int n, double f, double& lvl)
{
    double best = 1e9;
    for (int pass = 0; pass < 7; ++pass)
    {
        const double span = 3e-4 * std::pow (0.2, pass), mid = f; double keep = f;
        for (int k = -5; k <= 5; ++k)
        {
            const double w = 2 * PI * mid * (1 + span * k / 5) / FS; double cc = 0, ss = 0, cs = 0, xc = 0, xs = 0, xx = 0;
            for (int i = 0; i < n; ++i) { const double c = std::cos (w * i), s = std::sin (w * i); cc += c * c; ss += s * s; cs += c * s; xc += x[i] * c; xs += x[i] * s; xx += (double) x[i] * x[i]; }
            const double d = cc * ss - cs * cs, a = (xc * ss - xs * cs) / d, b = (xs * cc - xc * cs) / d, r = (xx - a * xc - b * xs) / xx;
            if (r < best) { best = r; keep = mid * (1 + span * k / 5); lvl = std::sqrt (a * a + b * b); }
        }
        f = keep;
    }
    return 10 * std::log10 (std::max (best, 1e-20));
}
int main (int c, char** v)
{
    if (c < 2) return 1;
    const int part = c > 2 ? std::atoi (v[2]) : 0;
    std::ifstream hf (v[1], std::ios::binary); std::vector<char> hb ((std::istreambuf_iterator<char> (hf)), {});
    HrtfSet h; check (h.loadFromMemory (hb.data(), hb.size()), "HRTF");
    HrtfSet nat = HrtfTone::neutral (h, 1.0f); nat.pair = StereoCentre::table (nat);

    // horloges differentes, blocs differents : aucune coupure, retard stable, son propre
    if (part == 0 || part == 1) for (double ppm : { 0.0, 80.0, -80.0 }) for (int n : { 256, 441, 512, 1024 })
    {
        Sim s (&nat, ppm, n); s.gen = [] (float* x, std::uint64_t t) { x[19] = 0.1f * (float) std::sin (2 * PI * 997 * (double) t / FS); };
        s.e.setPlace (19, 1, 0, 0); s.run (20); const double lag1 = s.e.lagSeconds(); const int u1 = s.e.underruns(); s.run (60); const double lag2 = s.e.lagSeconds();
        double lvl = 0; const double res = residue (&s.R[s.R.size() - 48000], 48000, 997, lvl);
        std::printf ("  %+4.0f ppm, bloc %4d : coupures %d puis %d, retard %.1f -> %.1f ms, residu %.0f dB\n", ppm, n, u1, s.e.underruns() - u1, lag1 * 1e3, lag2 * 1e3, res);
        check (s.e.underruns() == u1 && u1 <= 3 && s.e.lost() == 0 && std::fabs (lag2 - lag1) < 0.0005 && res < -90, "stable et propre");
    }
    // hautes frequences : la relecture n'enleve rien
    if (part == 0 || part == 2) for (double f : { 100.0, 5000.0, 15000.0, 19000.0 })
    {
        double l[2] = {}; for (int k = 0; k < 2; ++k) { Sim s (&nat, k ? 60 : 0, 512); s.gen = [f] (float* x, std::uint64_t t) { x[20] = 0.1f * (float) std::sin (2 * PI * f * (double) t / FS); }; s.e.setPlace (20, 0, 1, 0); s.run (30); const double r = residue (&s.L[s.L.size() - 24000], 24000, f, l[k]); if (k) { std::printf ("  %.0f Hz : ecart %.3f dB, residu %.0f dB\n", f, 20 * std::log10 (l[1] / l[0]), r); check (std::fabs (20 * std::log10 (l[1] / l[0])) < 0.05 && r < -80, "frequence gardee"); } }
    }
    if (part == 1 || part == 2) { std::printf ("%s\n", bad ? "ECHEC" : "ecoute en direct : ok"); return bad != 0; }
    // chaque canal va a sa place, et seulement lui
    {
        Sim s (&nat, 0, 256); int on = 0; s.gen = [&on] (float* x, std::uint64_t t) { std::uint32_t q = (std::uint32_t) t * 2654435761u; q ^= q >> 15; x[on] = ((q & 0xffff) / 32768.0f - 1) * 0.1f; };
        for (int k = 10; k < 128; ++k) s.e.setPlace (k, k % 2 ? 1.0f : -1.0f, 0, 0);
        bool side = true, meter = true;
        for (on = 0; on < 128; ++on)
        {
            s.run (0.35); double l = 0, r = 0; for (size_t i = s.L.size() - 4800; i < s.L.size(); ++i) { l += s.L[i] * s.L[i]; r += s.R[i] * s.R[i]; }
            const int want = on >= 10 ? (on % 2 ? 1 : -1) : on == 2 || on == 3 ? 0 : (on % 2 ? 1 : -1); const double d = 10 * std::log10 (r / l);
            if (want == 0 ? std::fabs (d) > 1.5 : d * want < 2) { side = false; std::printf ("  canal %d : %+.1f dB\n", on + 1, d); }
            for (int k = 0; k < 128; ++k) if ((k == on) != (s.e.level (k) > 0.02f) && s.e.level (k) > (k == on ? 0.0f : 0.02f)) meter = false;
        }
        check (side, "128 canaux du bon cote"); check (meter, "vumetre du bon canal");
    }
    // meme rendu que le moteur de SAWTCH PANNER, position comprise
    {
        Sim s (&h, 0, 256); auto sig = [] (std::uint64_t t) { std::uint32_t q = (std::uint32_t) t * 2654435761u; q ^= q >> 13; return ((q & 0xffff) / 32768.0f - 1) * 0.1f; };
        s.gen = [sig] (float* x, std::uint64_t t) { x[50] = sig (t); }; s.e.setPlace (50, -1, 1, 0); s.run (3);
        BinauralPanner p; p.prepare (&h, FS, 256); p.setAir (DistanceLaw::air (DistanceLaw::kLatest)); float az, el, d; adm::cartToPolar (-1, 1, 0, az, el, d);
        std::vector<float> x (48000), l (48000), r (48000); for (size_t i = 0; i < x.size(); ++i) x[i] = sig (i) * DistanceLaw::source (DistanceLaw::kLatest, 2.5f);
        for (int i = 0; i + 256 <= 48000; i += 256) { p.setTarget (az, el, 2.5f); p.process (&x[(size_t) i], &l[(size_t) i], &r[(size_t) i], 256); }
        double e = 1e9; for (int o = 0; o < 6000; ++o) { double q = 0, m = 0; for (int i = 0; i < 2000; ++i) { const double z = s.L[(size_t) (20000 + o + i)] - l[(size_t) (20000 + i)]; q += z * z; m += l[(size_t) (20000 + i)] * l[(size_t) (20000 + i)]; } e = std::min (e, q / m); }
        std::printf ("  ecart avec le moteur PANNER : %.0f dB\n", 10 * std::log10 (e + 1e-20)); check (e < 1e-6, "meme son que PANNER");
    }
    // pendant l'ecoute : timbre, muet, canal du bed devenu objet ; pas de clic, pas de coupure
    {
        Sim s (&nat, 30, 512); s.gen = [] (float* x, std::uint64_t t) { x[0] = 0.1f * (float) std::sin (2 * PI * 200 * (double) t / FS); };
        s.run (4); const int u = s.e.underruns(); auto jump = [&] (size_t a) { float m = 0; for (size_t i = a + 1; i < s.L.size(); ++i) m = std::max ({ m, std::fabs (s.L[i] - s.L[i - 1]), std::fabs (s.R[i] - s.R[i - 1]) }); return m; };
        const float ref = jump (s.L.size() - 9600); size_t a = s.L.size();
        s.e.setHrtf (&h); s.run (1); s.e.setHrtf (&nat); s.e.setHrtf (&h); s.run (1); s.e.setHrtf (&nat); s.run (1);
        s.e.setPlace (0, 1, 0, 0); s.e.refresh(); s.run (1); check (s.e.bedAsObject() == 1, "canal 1 devenu objet");
        s.e.setGain (0, 0); s.run (1); float q = 0; for (size_t i = s.L.size() - 4800; i < s.L.size(); ++i) q = std::max (q, std::fabs (s.L[i])); check (q < 1e-5f, "muet");
        s.e.setGain (0, 1); s.run (1); std::printf ("  saut max %.4f (normal %.4f)\n", jump (a), ref); check (jump (a) < ref * 2.2f && s.e.underruns() == u, "aucun clic, aucune coupure");
    }
    // trou du cable, arret, reprise loin : jamais de vieux son, tout repart
    {
        Sim s (&nat, 0, 512); s.gen = [] (float* x, std::uint64_t) { x[30] = 0.05f; }; s.run (3);
        s.ci += 512; s.run (3); check (s.e.lost() == 1 && s.e.underruns() <= 1, "petit trou : au plus une coupure"); s.co += 48000 * 2; s.ci += 48000 * 2; s.run (4);
        float m = 0; for (size_t i = s.L.size() - 4800; i < s.L.size(); ++i) m = std::max (m, std::fabs (s.L[i])); check (m > 0.001f, "le son revient");
        bool fin = true; for (float x : s.L) fin &= std::isfinite (x); check (fin, "valeurs finies");
    }
    // position OSC -> moteur
    {
        osc::State st; int n = 0; float x = 0; st.moved = [&] (int k, const osc::Object& o) { n = k; x = o.x; };
        const char pk[] = "/adm/obj/12/x\0\0\0,f\0\0\x3f\0\0\0"; st.packet (pk, 24); check (n == 12 && x == 0.5f, "position transmise");
    }
    std::printf ("%s\n", bad ? "ECHEC" : "ecoute en direct : ok"); return bad != 0;
}
