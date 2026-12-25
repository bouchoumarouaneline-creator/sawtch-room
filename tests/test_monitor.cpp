// SAWTCH ADM - ecoute en direct sur enceintes : ./test_monitor hrtf.bin
#include "AdmLive.h"
#include <functional>
#include <random>
using namespace sawtch;
static int bad = 0;
static void check (bool ok, const char* m) { std::printf ("  [%s] %s\n", ok ? "ok   " : "ECHEC", m); bad += ! ok; }
constexpr double FS = 48000;
struct Sim
{
    adm::LiveEngine e; int nc; double ppm; std::uint64_t ci = 0, co = 0; std::vector<float> in; std::vector<std::vector<float>> out; std::function<void (float*, std::uint64_t)> gen; bool cable = true; int hole = -1;
    Sim (const HrtfSet* h, const char* f, double p = 0) : e (FS, h, false, adm::layoutFor (f)), nc (e.outputs()), ppm (p), in (256 * 128), out ((size_t) nc) {}
    void run (double secs)
    {
        const double rate = FS * (1 + ppm * 1e-6), end = std::max (ci / FS, co / rate) + secs;
        for (;;)
        {
            const double ti = (ci + 256) / FS, to = co / rate + 0.00131; if (std::min (ti, to) > end) break;
            if (ti <= to)
            {
                std::fill (in.begin(), in.end(), 0.0f); if (gen) for (int i = 0; i < 256; ++i) gen (&in[(size_t) i * 128], ci + (std::uint64_t) i);
                if (cable) { e.feed (in.data(), 256, (double) ci, ci / FS); while (e.step()) {} } ci += 256;
            }
            else { float* o[adm::kMaxSpeakers] {}; for (int c = 0; c < nc; ++c) { out[(size_t) c].resize (out[(size_t) c].size() + 512); if (c != hole) o[c] = &out[(size_t) c][out[(size_t) c].size() - 512]; } e.pull (o, 512, to + 0.012); co += 512; }
        }
    }
    float top (int c, size_t last = 4800) const { float m = 0; const auto& v = out[(size_t) c]; for (size_t i = v.size() - last; i < v.size(); ++i) m = std::max (m, std::fabs (v[i])); return m; }
    double rms (int c, size_t last) const { double m = 0; const auto& v = out[(size_t) c]; for (size_t i = v.size() - last; i < v.size(); ++i) m += (double) v[i] * v[i]; return 10 * std::log10 (m / (double) last + 1e-20); }
};
int main (int c, char** v)
{
    if (c < 2) return 1;
    std::ifstream hf (v[1], std::ios::binary); std::vector<char> hb ((std::istreambuf_iterator<char> (hf)), {}); HrtfSet h; check (h.loadFromMemory (hb.data(), hb.size()), "HRTF");
    // chaque canal du bed sort au niveau exact de son haut-parleur, et nulle part ailleurs ; pareil pour un objet pose dessus
    for (auto id : { "stereo", "5.1", "7.1", "7.1.2", "7.1.4" })
    {
        const auto& l = *adm::layoutFor (id); Sim s (&h, id); int on = 0; s.gen = [&on] (float* x, std::uint64_t t) { x[on] = 0.25f * (float) std::sin (0.13 * (double) t); };
        bool ok = s.nc == l.channels;
        for (on = 0; on < 11; ++on)
        {
            adm::Cube p { 0.3f, -0.2f, 0.7f }; const std::string n = on < 10 ? std::string ("RC_") + adm::liveBed (on).name : ""; if (on == 10) s.e.setPlace (10, p.x, p.y, p.z); else if (on != 3) ok &= adm::bedCube (n.rfind ("RC_RC_", 0) == 0 ? n.substr (3) : n, p);
            float g[adm::kMaxSpeakers] {}; if (on == 3) { if (l.channels > 2) g[adm::kLfe] = 1; } else adm::speakerGains (l, p, g);
            s.run (0.4); for (int k = 0; k < l.channels; ++k) if (std::fabs (s.top (k) - 0.25f * g[k]) > 0.0008f) { ok = false; std::printf ("  %s canal %d -> %s : %.4f au lieu de %.4f\n", id, on + 1, l.names[k], s.top (k), 0.25f * g[k]); }
        }
        char t[64]; std::snprintf (t, sizeof t, "%s : canaux et niveaux exacts", id); check (ok, t);
    }
    // horloges differentes : ni coupure ni perte ; tous les haut-parleurs restent alignes a l'echantillon
    for (double ppm : { 80.0, -80.0 })
    {
        Sim s (&h, "7.1.4", ppm); std::mt19937 r (5); s.gen = [&r] (float* x, std::uint64_t) { const float a = (float) ((int) (r() % 20001) - 10000) / 40000.0f; for (int k = 0; k < 8; ++k) x[k] = a; };
        s.run (10); const int u = s.e.underruns(); s.run (30); bool same = true; for (int k = 1; k < 8; ++k) same &= s.out[(size_t) k] == s.out[0];
        check (s.e.underruns() == u && u <= 3 && s.e.lost() == 0, "horloge decalee : aucune coupure"); check (same && s.top (0) > 0.1f, "haut-parleurs alignes a l'echantillon");
    }
    {   // volume, muet, haut-parleur sans sortie
        Sim s (&h, "7.1.4"); s.gen = [] (float* x, std::uint64_t) { x[0] = 0.5f; x[2] = 0.5f; }; s.e.setVolume (0.1f); s.hole = 2; s.run (1);
        float m = 0; for (float x : s.out[0]) m = std::max (m, std::fabs (x)); check (std::fabs (s.top (0) - 0.05f) < 1e-4f && m < 0.0502f, "volume : jamais depasse au depart"); check (s.top (2) == 0, "haut-parleur sans sortie : muet, sans erreur");
        s.e.setGain (0, 0); s.run (0.5); check (s.top (0) < 1e-6f, "piste muette");
    }
    {   // essai des enceintes : meme sans Nuendo ; un seul haut-parleur, puis le mix revient
        Sim s (&h, "7.1.4"); s.cable = false; s.run (0.2); bool one = true; double lo = 0, hi = -99;
        for (int k = 0; k < 12; ++k) { s.e.test (k); s.run (1.5); for (int j = 0; j < 12; ++j) one &= j == k ? s.top (j) > 0.01f : s.top (j) == 0; if (k != adm::kLfe) { lo = std::min (lo, s.rms (k, 48000)); hi = std::max (hi, s.rms (k, 48000)); } else std::printf ("  LFE : %.1f dBFS\n", s.rms (k, 48000)); s.run (1); one &= s.top (k) == 0; }
        std::printf ("  bruit rose : %.1f a %.1f dBFS\n", lo, hi); check (one, "essai : un seul haut-parleur a la fois, arret automatique"); check (lo > -27.5 && hi < -24.5, "essai : niveau -26 dBFS");
        {   // l'un apres l'autre : exactement le meme son partout
            adm::LiveEngine e (FS, &h, false, adm::layoutFor ("7.1.4")); std::vector<std::vector<float>> b (12, std::vector<float> (96000)); bool same = true; std::vector<float> first;
            for (int k = 0; k < 12; ++k) { e.test (k); for (int i = 0; i < 96000; i += 500) { float* o[adm::kMaxSpeakers] {}; for (int j = 0; j < 12; ++j) o[j] = &b[(size_t) j][(size_t) i]; e.pull (o, 500, 0); }
                const std::vector<float> x (b[(size_t) k].begin() + 2000, b[(size_t) k].end()); if (k == 0) first = x; else if (k != adm::kLfe) for (size_t i = 0; i < x.size(); ++i) same &= std::fabs (x[i] - first[i]) < 1e-6f; }
            check (same, "essai : le meme bruit, au meme niveau, sur chaque haut-parleur");
        }
        {   // reglage par haut-parleur : exact, sur lui seul, sans clic, borne ; essai long puis arret
            Sim t (&h, "7.1.4"); t.gen = [] (float* x, std::uint64_t) { x[0] = x[1] = x[2] = 0.25f; }; t.e.setTrim (0, -6); t.run (1);
            float m0 = 0; for (float x : t.out[0]) m0 = std::max (m0, x); const float want = 0.25f * std::pow (10.0f, -0.3f);
            check (std::fabs (t.top (0) - want) < 1e-5f && m0 < want + 1e-4f && std::fabs (t.top (1) - 0.25f) < 1e-6f, "reglage -6 dB : exact, un seul haut-parleur, des le depart");
            const size_t a = t.out[1].size(); t.e.setTrim (1, 40); t.e.setTrim (2, -90); t.run (1); float j = 0; for (size_t i = a; i < t.out[1].size(); ++i) j = std::max (j, std::fabs (t.out[1][i] - t.out[1][i - 1]));
            check (std::fabs (t.top (1) - 0.25f * std::pow (10.0f, 0.3f)) < 1e-4f && std::fabs (t.top (2) - 0.25f * std::pow (10.0f, -0.6f)) < 1e-4f && j < 0.002f, "reglage borne a -12 / +6 dB, sans clic");
            Sim q (&h, "7.1.4"); q.cable = false; q.run (0.2); q.e.test (4, 60); q.run (3); const double r0 = q.rms (4, 96000); const bool on = q.top (4) > 0.01f; q.e.setTrim (4, -6); q.run (3); const double r1 = q.rms (4, 96000);
            check (on && std::fabs (r1 - r0 + 6) < 0.8, "le reglage agit aussi sur l'essai"); q.e.testStop(); q.run (0.2); check (q.top (4) == 0, "essai long : arret a la demande");
        }
        Sim m (&h, "7.1.4"); m.gen = [] (float* x, std::uint64_t) { x[0] = 0.5f; }; m.run (1); m.e.test (5); m.run (1); check (m.top (0) == 0 && m.top (5) > 0.01f, "essai : le mix se tait"); m.run (1.6); check (std::fabs (m.top (0) - 0.5f) < 1e-4f && m.top (5) == 0, "puis le mix revient");
    }
    {   // canal du bed devenu objet pendant l'ecoute : sans clic
        Sim s (&h, "7.1.4"); s.gen = [] (float* x, std::uint64_t t) { x[0] = 0.25f * (float) std::sin (0.026 * (double) t); }; s.run (2); const size_t a = s.out[0].size();
        s.e.setPlace (0, 1, 1, 0); s.e.refresh(); s.run (1); float j = 0; for (auto& o : s.out) for (size_t i = a; i < o.size(); ++i) j = std::max (j, std::fabs (o[i] - o[i - 1])); check (j < 0.012f && s.top (0) < 1e-4f && std::fabs (s.top (1) - 0.25f) < 1e-3f, "bed devenu objet : L vers R sans clic");
    }
    std::printf ("%s\n", bad ? "ECHEC" : "ecoute sur enceintes : ok"); return bad != 0;
}
