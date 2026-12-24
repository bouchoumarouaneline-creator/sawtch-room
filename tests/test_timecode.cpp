// SAWTCH ADM - timecode MIDI : ./test_timecode hrtf.bin fichier_adm.wav
#include "AdmTimecode.h"
#include <random>
using namespace sawtch; using adm::Timecode; using adm::MtcReader;
static int bad = 0;
static void check (bool ok, const char* m) { std::printf ("  [%s] %s\n", ok ? "ok   " : "ECHEC", m); bad += ! ok; }
// Nuendo simule : quarts d'image a partir de l'image f0, envoyes avec un retard irregulier
struct Sender
{
    MtcReader& r; int code; double fps; long f0; double t0; double jitter = 0; std::mt19937 g { 5 }; long q = 0;
    void until (double t)
    {
        for (;; ++q)
        {
            const double h = t0 + (double) q * 0.25 / fps; if (h > t) return;
            const long f = f0 + q / 8 * 2; const Timecode c = Timecode::from (f, code); const int k = (int) (q % 8);
            const int v[8] = { c.f & 15, c.f >> 4, c.s & 15, c.s >> 4, c.m & 15, c.m >> 4, c.h & 15, (c.h >> 4) | (code > 3 ? 0 : code << 1) };
            const std::uint8_t b[2] = { 0xF1, (std::uint8_t) (k << 4 | v[k]) };
            r.feed (b, 2, h + jitter * std::uniform_real_distribution<double> (0, 1) (g));
        }
    }
};
static void full (MtcReader& r, Timecode t, int code, double h) { const std::uint8_t b[] = { 0xF0, 0x7F, 0x7F, 1, 1, (std::uint8_t) ((code > 3 ? 0 : code) << 5 | t.h), (std::uint8_t) t.m, (std::uint8_t) t.s, (std::uint8_t) t.f, 0xF7 }; r.feed (b, 4, h); r.feed (b + 4, 6, h); }

int main (int c, char** v)
{
    if (c < 3) return 1;
    std::printf ("Heures et images\n");
    bool ok = true;
    for (int code = 0; code < 6; ++code) for (long n = 0; n < Timecode::day (code); n += 7) ok &= Timecode::from (n, code).frames (code) == n;
    check (ok, "aller-retour sur 24 h, les 6 cadences");
    check (Timecode::from (1800, 2).text (2) == "00:01:00;02" && Timecode::from (17982, 2).text (2) == "00:10:00;00", "drop frame");
    Timecode t; check (Timecode::parse ("01:00:10:12", t) && t.h == 1 && t.f == 12 && Timecode::parse ("10:00:00", t) && t.h == 10 && ! Timecode::parse ("1:2", t) && ! Timecode::parse ("25:00:00:00", t) && ! Timecode::parse ("01:00:00:00:1", t) && ! Timecode::parse ("", t), "saisie");

    std::printf ("Lecture du MTC\n");
    struct Cas { int code; double fps; bool pull; const char* n; };
    for (Cas k : { Cas { 0, 24, false, "24" }, Cas { 0, 24 / 1.001, true, "23.976" }, Cas { 1, 25, false, "25" }, Cas { 1, 25 / 1.001, true, "24.98" }, Cas { 2, 30 / 1.001, true, "29.97 DF" }, Cas { 2, 30, false, "30 DF" }, Cas { 4, 50, false, "50" }, Cas { 5, 60, false, "60" }, Cas { 5, 60 / 1.001, true, "59.94" }, Cas { 3, 30, false, "30" }, Cas { 3, 30 / 1.001, true, "29.97" } })
    {
        MtcReader r; Sender s { r, k.code, k.fps, Timecode { 1, 0, 0, 0 }.frames (k.code), 100.0, 0.010 };
        double worst = 0;
        for (double h = 100; h < 130; h += 0.005) { s.until (h); const auto x = r.at (h); if (h > 115) { if (! x.run) worst = 1e9; worst = std::max (worst, std::fabs (x.frames - (double) s.f0 - (h - 100.0) * k.fps) / k.fps); } }
        const auto x = r.at (130); std::printf ("  %-9s lu %-9s ecart max %.2f ms (messages en retard de 0 a 10 ms)\n", k.n, Timecode::name (x.code, x.pull), worst * 1e3);
        check (std::string (Timecode::name (x.code, x.pull)) == k.n && worst < 0.007, "cadence reconnue, position stable");
        check (! r.at (130.3).run, "arret vu");
    }
    { MtcReader r; full (r, { 10, 2, 3, 4 }, 1, 5); const auto x = r.at (6); check (x.seen && ! x.run && x.locates == 1 && Timecode::from (std::lround (x.frames), 1).text() == "10:02:03:04", "position a l'arret (coupee en deux paquets)");
      std::mt19937 g (1); for (int i = 0; i < 2000000; ++i) { const std::uint8_t b = (std::uint8_t) g(); r.feed (&b, 1, 7 + i * 1e-4); } check (std::isfinite (r.at (300).frames), "octets au hasard : rien ne casse"); }

    {   // Nuendo a 60 : arrets a 26:44 et 29:10, comme enregistre avec la vraie session, puis retour a 24
        MtcReader r; full (r, { 0, 0, 26, 44 }, 5, 5); auto x = r.at (6); check (x.seen && x.code == 5 && Timecode::from (std::lround (x.frames), 5).text() == "00:00:26:44", "60 a l'arret : image 44 acceptee");
        full (r, { 0, 0, 29, 10 }, 5, 7); check (r.at (8).code == 5, "60 garde pour une petite image");
        MtcReader r2; r2.setMemory (r.memory()); full (r2, { 0, 0, 29, 10 }, 5, 7); check (r2.at (8).code == 5, "60 garde au lancement suivant");
        Sender a { r, 0, 24, 240, 10.0 }; a.until (10.5); x = r.at (10.5); check (x.run && x.code == 0 && std::fabs (x.frames - 252) < 0.3, "retour a 24 des la lecture");
        Sender b { r, 5, 60, 600, 10.6 }; b.until (11.1); x = r.at (11.1); check (x.run && x.code == 5 && std::fabs (x.frames - 630) < 0.3, "24 puis 60 sans arret net");
        Sender d { r, 4, 50, 500, 11.2 }; d.until (11.3); x = r.at (11.3); check (x.run && x.code == 4 && std::fabs (x.frames - 505) < 0.3, "50 reconnu en 0,1 s"); }

    {   MtcReader r; Sender s { r, 1, 25, 250, 10.0 }; s.until (12.0); full (r, { 0, 0, 12, 0 }, 1, 12.0); s.until (12.09); auto x = r.at (12.3);
        check (! x.run && std::fabs (x.frames - 300) < 1e-9, "messages en retard apres l'arret : la position d'arret reste");
        Sender b { r, 1, 25, 500, 12.4 }; b.until (12.8); x = r.at (12.8); check (x.run && std::fabs (x.frames - 510) < 0.3, "relecture juste apres");
        full (r, { 0, 0, 40, 0 }, 1, 12.8); Sender l { r, 1, 25, 1000, 12.81 }; l.until (13.3); x = r.at (13.3); check (x.run && std::fabs (x.frames - 1012.25) < 0.3, "saut pendant la lecture"); }

    std::printf ("Le fichier suit\n");
    std::ifstream hf (v[1], std::ios::binary); std::vector<char> hb ((std::istreambuf_iterator<char> (hf)), {});
    HrtfSet h; adm::File f, g; check (h.loadFromMemory (hb.data(), hb.size()) && f.open (v[2]) == adm::File::Result::Ok && g.open (v[2]) == adm::File::Result::Ok, "ouverture");
    const double fs = f.w.rate, sec = (double) f.frames / fs; const size_t N = (size_t) f.frames;
    adm::Renderer ref (g, &h); std::vector<float> rl (N + 1024), rr (N + 1024);
    for (size_t i = 0; i + 512 <= rl.size(); i += 512) ref.process (&rl[i], &rr[i], 512);
    rl.erase (rl.begin(), rl.begin() + adm::Renderer::kLatency);
    // joue de h=a a h=b : la carte son tourne a fs * (1 + ppm)
    std::vector<float> L, R; double hAt = 0;
    auto play = [&] (adm::Player& p, adm::Chaser& k, Sender* s, double a, double b, double ppm = 0)
    {
        L.clear(); R.clear(); const int n = 256;
        for (hAt = a; hAt < b; hAt += n / (fs * (1 + ppm * 1e-6)))
        {
            if (s) s->until (hAt);
            for (int i = 0; i < 2; ++i) { k.poll (hAt + i * 0.0025); if (k.loading()) while (! p.ready()) std::this_thread::sleep_for (std::chrono::microseconds (200)); }
            if (p.playing()) while (! p.ready()) std::this_thread::sleep_for (std::chrono::microseconds (100));
            L.resize (L.size() + n); R.resize (R.size() + n); k.render (&L[L.size() - n], &R[R.size() - n], n, hAt);
        }
    };
    // decalage (echantillons) entre la sortie et le rendu de reference, autour de la sortie i qui devrait etre a la position w
    auto offset = [&] (size_t i, double w, int n = 9600, double like = 0.98)
    {
        double best = -2; int at = 0;
        for (int d = -700; d <= 700; ++d)
        {
            double xy = 0, xx = 1e-20, yy = 1e-20; const long o = std::lround (w) + d; if (o < 0 || (size_t) (o + n) > rl.size()) continue;
            for (int j = 0; j < n; j += 2) { const double x = L[i + (size_t) j], y = rl[(size_t) (o + j)]; xy += x * y; xx += x * x; yy += y * y; }
            const double q = xy / std::sqrt (xx * yy); if (q > best) { best = q; at = d; }
        }
        std::printf ("    a %.2f s : ecart %+.2f ms, ressemblance %.5f\n", w / fs, at / fs * 1e3, best); return best > like ? at / fs * 1e3 : 1e9;
    };
    const Timecode one { 1, 0, 0, 0 };
    {
        MtcReader r; adm::Player p (f, &h); adm::Chaser k (p, r, fs, false); k.setStart (one);
        play (p, k, nullptr, 10, 10.1); check (! p.playing(), "sans timecode : rien ne part");
        Sender s { r, 1, 25, one.frames (1) + 50, 20.0 };       // depart a 2 s dans le fichier
        play (p, k, &s, 20, 23); size_t a = 0; while (a < L.size() && L[a] == 0) ++a;
        std::printf ("  son %.0f ms apres le depart de Nuendo\n", a / fs * 1e3); check (a / fs < 0.45 && k.active(), "part tout seul");
        check (std::fabs (offset ((size_t) (1.5 * fs), 3.5 * fs)) < 0.1, "au bon endroit");
        const double stop = hAt; play (p, k, nullptr, stop, stop + 0.6);
        float tail = 0; for (size_t i = (size_t) (0.25 * fs); i < L.size(); ++i) tail = std::max (tail, std::fabs (L[i]));
        check (tail < 1e-4f && ! p.playing() && ! k.active(), "Nuendo s'arrete : le fichier aussi");
        std::printf ("  arrete a %.3f s (voulu %.3f)\n", p.position() / fs, 2 + stop - 20); check (std::fabs (p.position() / fs - (2 + stop - 20)) < 0.03, "position gardee");
        full (r, { 1, 0, 1, 0 }, 1, stop + 1); play (p, k, nullptr, stop + 1, stop + 1.1); check (std::fabs (p.position() / fs - 1) < 1e-6 && ! p.playing(), "curseur deplace a l'arret : le fichier le suit");
        k.setStart ({ 0, 59, 59, 0 }); play (p, k, nullptr, stop + 1.2, stop + 1.3); check (std::fabs (p.position() / fs - 2) < 1e-6, "debut du fichier change : position corrigee");
        p.setPlaying (true); play (p, k, nullptr, stop + 2, stop + 2.5); check (p.position() / fs > 2.3, "a l'arret, lecture a la main possible"); p.setPlaying (false);
    }
    {   // saut pendant la lecture (boucle), puis avant le debut du fichier
        MtcReader r; adm::Player p (f, &h); adm::Chaser k (p, r, fs, false); k.setStart (one);
        Sender s { r, 1, 25, one.frames (1) + 75, 20.0 }; play (p, k, &s, 20, 21.5);
        Sender s2 { r, 1, 25, one.frames (1) + 25, hAt }; const double b = hAt; play (p, k, &s2, b, b + 2);
        float j = 0; for (size_t i = 1; i < L.size(); ++i) j = std::max (j, std::fabs (L[i] - L[i - 1]));
        float jr = 0; for (size_t i = 1; i < rl.size(); ++i) jr = std::max (jr, std::fabs (rl[i] - rl[i - 1]));
        check (std::fabs (offset ((size_t) (1.2 * fs), 2.2 * fs)) < 0.1, "boucle dans Nuendo : recale"); check (j < jr * 1.5f + 0.01f, "sans clic");
        MtcReader r3; adm::Player p3 (g, &h); adm::Chaser k3 (p3, r3, fs, false); k3.setStart (one);
        Sender s3 { r3, 1, 25, one.frames (1) - 25, 20.0 }; play (p3, k3, &s3, 20, 22.5); size_t a = 0; while (a < L.size() && L[a] == 0) ++a;
        check (a / fs >= 0.999, "avant le debut : silence jusqu'au point"); check (std::fabs (offset ((size_t) (1.5 * fs), 0.5 * fs)) < 0.1, "puis part au point exact");
    }
    {   // horloges differentes et messages irreguliers, carte son 150 ppm plus rapide
        MtcReader r; adm::Player p (f, &h); adm::Chaser k (p, r, fs, false); k.setStart (one);
        const double len = std::min (sec - 1.0, 16.0); Sender s { r, 1, 25, one.frames (1), 20.0, 0.010 };
        play (p, k, &s, 20, 20 + len, 150); bool held = true;
        for (double at = 4; at <= len - 1; at += 1) held &= std::fabs (offset ((size_t) (at * fs * (1 + 150e-6)), at * fs, 800, 0.6) + 5) < 2.5;
        check (held, "150 ppm et messages irreguliers : toujours cale (retard moyen des messages : 5 ms)"); check (p.underruns() == 0, "aucune coupure");
    }
    {   // ecart d'horloge exagere : 1000 ppm, soit 8 ms en 8 s sans correction
        MtcReader r; adm::Player p (f, &h); adm::Chaser k (p, r, fs, false); k.setStart (one);
        Sender s { r, 1, 25, one.frames (1), 20.0 }; play (p, k, &s, 20, 20 + std::min (sec - 1.0, 9.0), 1000); bool held = true;
        for (double at = 2; at <= 8; at += 2) held &= std::fabs (offset ((size_t) (at * fs * 1.001), at * fs, 800, 0.6)) < 3;
        check (held && k.active(), "1000 ppm : corrige en douceur");
    }
    {   // fin du fichier, et arret du suivi
        MtcReader r; adm::Player p (f, &h); adm::Chaser k (p, r, fs, false); k.setStart (one);
        Sender s { r, 1, 25, one.frames (1) + (long) ((sec - 1) * 25), 20.0 }; play (p, k, &s, 20, 22); check (! p.playing() && L.back() == 0, "apres la fin : silence");
    }
    {
        MtcReader r2; adm::Player p2 (f, &h); adm::Chaser k2 (p2, r2, fs, false); k2.setOn (false);
        Sender s2 { r2, 1, 25, one.frames (1), 20.0 }; p2.setPlaying (true); play (p2, k2, &s2, 20, 21); float d = 0; adm::Player p4 (g, &h); p4.setPlaying (true);
        for (size_t i = 0; i < L.size(); i += 256) { float a[256], b[256]; while (! p4.ready()) std::this_thread::sleep_for (std::chrono::microseconds (100)); p4.pull (a, b, 256); for (int j = 0; j < 256; ++j) d = std::max (d, std::fabs (a[j] - L[i + (size_t) j])); }
        check (d == 0 && ! k2.active(), "suivi coupe : son identique au bit pres");
    }
    std::printf (bad ? "%d ECHEC(S)\n" : "timecode : ok\n", bad); return bad != 0;
}
