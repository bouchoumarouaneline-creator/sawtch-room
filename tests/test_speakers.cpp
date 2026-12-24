// SAWTCH ADM - rendu haut-parleurs : ./test_speakers <dossier temporaire>
#include "AdmLive.h"
#include <random>
using namespace sawtch;
static int bad = 0;
static void check (bool ok, const char* m) { std::printf ("  [%s] %s\n", ok ? "ok   " : "ECHEC", m); bad += ! ok; }
struct Src : adm::File   // pistes en memoire
{
    std::vector<std::vector<float>> x; std::vector<std::unique_ptr<adm::Chan>> c;
    void add (const char* name, bool obj, std::vector<float> s, std::vector<adm::Block> b = {})
    {
        c.emplace_back (new adm::Chan()); c.back()->blocks = std::move (b);
        adm::Item t; t.index = (int) items.size(); t.chan = c.back().get(); t.isObject = obj; t.name = name; t.lfe = ! obj && t.name == "RC_LFE";
        items.push_back (t); x.push_back (std::move (s)); w.channels = (int) items.size(); w.rate = 48000; frames = x[0].size();
    }
    void read (std::uint64_t p, int n, std::vector<std::vector<float>>& pcm) override
    { for (size_t k = 0; k < x.size(); ++k) for (int i = 0; i < n; ++i) pcm[k][(size_t) i] = p + (std::uint64_t) i < x[k].size() ? x[k][(size_t) p + (size_t) i] : 0.0f; }
};
static std::uint32_t u32 (const std::string& b, size_t p) { std::uint32_t v; std::memcpy (&v, &b[p], 4); return v; }
static std::vector<std::vector<int>> readBack (const std::string& path, std::string& bytes, std::uint32_t& mask, int& tag)
{
    std::ifstream f (path, std::ios::binary); bytes.assign ((std::istreambuf_iterator<char> (f)), {});
    const auto fm = bytes.find ("fmt "); const int ch = (std::uint8_t) bytes[fm + 10]; tag = (std::uint8_t) bytes[fm + 8] | (std::uint8_t) bytes[fm + 9] << 8;
    mask = tag == 0xFFFE ? u32 (bytes, fm + 28) : 0;
    const auto d = bytes.find ("data") + 8; std::vector<std::vector<int>> v ((size_t) ch);
    for (size_t p = d, c = 0; p + 3 <= bytes.size(); p += 3, c = (c + 1) % (size_t) ch) { int s = (std::uint8_t) bytes[p] | (std::uint8_t) bytes[p + 1] << 8 | (std::uint8_t) bytes[p + 2] << 16; if (s & 0x800000) s |= ~0xFFFFFF; v[c].push_back (s); }
    return v;
}
int main (int argc, char** argv)
{
    const std::string dir = argc > 1 ? argv[1] : "."; const char* ids[] = { "5.1", "7.1", "7.1.2", "7.1.4" };
    {   // chaque haut-parleur existant : 1:1, exactement
        bool exact = true;
        for (auto id : ids) { const auto& l = *adm::layoutFor (id); for (int c = 0; c < l.channels; ++c) { if (c == adm::kLfe) continue; adm::Cube p;
            std::string n = std::string ("RC_") + l.names[c]; if (n == "RC_Ls") n = "RC_Lss"; if (n == "RC_Rs") n = "RC_Rss"; float g[12]; exact &= adm::bedCube (n, p); adm::speakerGains (l, p, g);
            for (int k = 0; k < 12; ++k) if (std::fabs (g[k] - (k == c ? 1.0f : 0.0f)) > 1e-6f) { exact = false; std::printf ("  %s %s -> %s %.4f\n", id, n.c_str(), k < l.channels ? l.names[k] : "?", g[k]); } } }
        check (exact, "bed vers le meme haut-parleur : 1:1");
    }
    {   // puissance constante et continuite dans toute la salle ; jamais dans le LFE
        float worst = 0, lfe = 0, step = 0;
        for (auto id : ids) { const auto& l = *adm::layoutFor (id);
            for (int a = -20; a <= 20; ++a) for (int b = -20; b <= 20; ++b) for (int h = 0; h <= 10; ++h)
            {
                float g[12], q[12], s = 0; const adm::Cube p { a / 20.0f, b / 20.0f, h / 10.0f }; adm::speakerGains (l, p, g);
                for (int k = 0; k < 12; ++k) s += g[k] * g[k];
                worst = std::max (worst, std::fabs (s - 1)); lfe = std::max (lfe, g[3]);
                for (int d = 0; d < 3; ++d) { adm::Cube e = p; (d == 0 ? e.x : d == 1 ? e.y : e.z) += 0.001f; adm::speakerGains (l, e, q); for (int k = 0; k < 12; ++k) step = std::max (step, std::fabs (q[k] - g[k])); }
            } }
        std::printf ("  puissance : ecart max %g ; plus grand pas %.4f pour 0.001\n", worst, step);
        check (worst < 1e-5f, "puissance constante partout"); check (step < 0.005f, "deplacement sans saut"); check (lfe == 0, "objet : rien dans le LFE");
    }
    {   // places connues
        auto g = [&] (const char* id, float x, float y, float z, int c) { float q[12]; adm::speakerGains (*adm::layoutFor (id), { x, y, z }, q); return q[c]; };
        const float h = 0.70710678f; auto eq = [] (float a, float b) { return std::fabs (a - b) < 1e-5f; };
        check (eq (g ("7.1.4", 0, 0, 1, 8), 0.5f) && eq (g ("7.1.4", 0, 0, 1, 11), 0.5f), "7.1.4 : plafond au centre = 4 haut-parleurs egaux");
        check (eq (g ("7.1.2", 0, 0, 1, 8), h) && eq (g ("7.1.2", 0, 0, 1, 9), h), "7.1.2 : plafond au centre = Lts et Rts egaux");
        check (eq (g ("7.1", 0, 0, 1, 6), h) && eq (g ("5.1", 0, -1, 0, 4), h), "sans plafond : cotes ; 5.1 arriere : Ls et Rs");
        check (eq (g ("7.1", -1, -1, 0, 4), 1) && eq (g ("7.1", -1, 0, 0, 6), 1) && eq (g ("7.1", 1, -1, 0, 5), 1) && eq (g ("7.1", 1, 0, 0, 7), 1), "7.1 : arriere 5-6, cotes 7-8 (ordre WAV)");
        check (eq (g ("stereo", 0, 1, 0, 0), h) && eq (g ("stereo", 0, 1, 0, 1), h) && eq (g ("stereo", -1, 1, 0, 0), 1) && eq (g ("stereo", -1, 1, 0, 1), 0) && eq (g ("stereo", 1, 0, 0, 1), h), "stereo Lo/Ro : L 0 dB, C et cotes -3 dB");
    }
    {   // azimut / elevation -> cube : aller-retour avec la conversion BS.2127
        float worst = 0;
        for (int a = -10; a <= 10; ++a) for (int b = -10; b <= 10; ++b) for (int z = -10; z <= 10; ++z)
        {
            const float x = a / 10.0f, y = b / 10.0f, q = z / 10.0f; if (std::max ({ std::fabs (x), std::fabs (y), std::fabs (q) }) < 0.999f || (std::fabs (x) < 0.01f && std::fabs (y) < 0.01f)) continue;
            float az, el, d; adm::cartToPolar (x, y, q, az, el, d); const auto c = adm::polarToCube (az, el);
            worst = std::max ({ worst, std::fabs (c.x * d - x), std::fabs (c.y * d - y), std::fabs (c.z * d - q) });
        }
        std::printf ("  azimut/elevation : ecart max %g\n", worst); check (worst < 2e-3f, "azimut / elevation : meme place");
    }
    const char* bed[] = { "RC_L", "RC_R", "RC_C", "RC_LFE", "RC_Lss", "RC_Rss", "RC_Lrs", "RC_Rrs", "RC_Lts", "RC_Rts" }; const int to[] = { 0, 1, 2, 3, 6, 7, 4, 5, 8, 9 };
    std::mt19937 r (3); auto noise = [&] (size_t n, int amp) { std::vector<float> v (n); for (auto& a : v) a = (float) ((int) (r() % (unsigned) (2 * amp + 1)) - amp) / 8388608.0f; return v; };
    std::string raw; std::uint32_t mask; int tag; double down;
    {   // bed 7.1.2 -> 7.1.2 : bit a bit, a l'echantillon
        Src f; for (auto n : bed) f.add (n, false, noise (10007, 2000000));
        const std::string p = dir + "/t712.wav"; check (adm::mixdown (f, *adm::layoutFor ("7.1.2"), {}, p.c_str(), down, [] (double) { return true; }) == adm::MixResult::Ok && down == 0, "ecriture 7.1.2");
        const auto v = readBack (p, raw, mask, tag); bool same = v.size() == 10;
        for (int c = 0; same && c < 10; ++c) { same = v[(size_t) to[c]].size() == 10007; for (size_t i = 0; same && i < 10007; ++i) same = v[(size_t) to[c]][i] == (int) std::lround (f.x[(size_t) c][i] * 8388608.0f); }
        check (same, "bed 7.1.2 : chaque canal identique bit a bit"); check (tag == 0xFFFE && mask == 0x563F && raw.compare (0, 4, "RIFF") == 0 && u32 (raw, 4) == raw.size() - 8, "en-tete WAV multicanal");
        std::vector<float> mute (10, 1.0f); mute[0] = 0; adm::mixdown (f, *adm::layoutFor ("7.1.2"), mute, p.c_str(), down, [] (double) { return true; });
        const auto m = readBack (p, raw, mask, tag); check (*std::max_element (m[0].begin(), m[0].end()) == 0 && *std::max_element (m[1].begin(), m[1].end()) > 0, "piste muette : absente");
        check (adm::mixdown (f, *adm::layoutFor ("7.1.2"), std::vector<float> (10, 0.0f), p.c_str(), down, [] (double) { return true; }) == adm::MixResult::Silent, "tout muet : signale");
        // fichier de plus de 4 Go : meme contenu, en RF64 (limite abaissee pour l'essai)
        adm::SpeakerMix sm (f, *adm::layoutFor ("7.1.2")); std::vector<std::vector<float>> pcm (10, std::vector<float> (512));
        { adm::SpeakerWav w (p.c_str(), *adm::layoutFor ("7.1.2"), 48000, 1000); for (int i = 0; i < 10; ++i) { f.read ((std::uint64_t) i * 512, 512, pcm); sm.block (pcm, (std::uint64_t) i * 512, 512); w.add (sm, 512, 1); } w.finish(); }
        const auto b = readBack (p, raw, mask, tag); std::ifstream in (p, std::ios::binary); adm::Wav h; const bool ok = adm::readWavHeader (in, h);
        check (raw.compare (0, 4, "RF64") == 0 && ok && h.dataBytes == 5120 * 30 && h.channels == 10 && b[9].size() == 5120, "RF64 au-dela de 4 Go");
    }
    {   // somme > 0 dBFS : tout baisse ensemble, crete a -1 dBFS ; sinon niveau garde
        Src f; std::vector<float> s (48000); for (size_t i = 0; i < s.size(); ++i) s[i] = 0.8f * std::sin (0.1f * (float) i);
        std::vector<adm::Block> c (1); f.add ("a", true, s, c); f.add ("b", true, s, c); const std::string p = dir + "/tpk.wav";
        adm::mixdown (f, *adm::layoutFor ("5.1"), {}, p.c_str(), down, [] (double) { return true; }); const auto v = readBack (p, raw, mask, tag);
        const double pk = 20 * std::log10 (*std::max_element (v[2].begin(), v[2].end()) / 8388608.0); std::printf ("  deux objets : gain %.2f dB, crete %.2f dBFS\n", down, pk);
        check (std::fabs (pk + 1) < 0.02 && std::fabs (down + 5.08) < 0.05 && mask == 0x3F, "somme trop forte : crete a -1 dBFS");
        adm::mixdown (f, *adm::layoutFor ("stereo"), { 1, 0 }, p.c_str(), down, [] (double) { return true; }); readBack (p, raw, mask, tag); check (down == 0 && tag == 1, "un seul objet : niveau garde, WAV stereo simple");
    }
    {   // objet qui va de gauche a droite : les cotes suivent, sans clic
        Src f; adm::Block a, b; a.x = -1; a.t1 = 0.5; b.x = 1; b.t0 = 0.5; b.t1 = 1.5; b.interp = 1; f.add ("o", true, std::vector<float> (96000, 0.5f), { a, b });
        const std::string p = dir + "/tmv.wav"; adm::mixdown (f, *adm::layoutFor ("7.1.4"), {}, p.c_str(), down, [] (double) { return true; }); const auto v = readBack (p, raw, mask, tag);
        int jump = 0; for (auto& c : v) for (size_t i = 1; i < c.size(); ++i) jump = std::max (jump, std::abs (c[i] - c[i - 1]));
        check (v[0][100] == 4194304 && std::abs (v[2][48000] - 4194304) < 9000 && v[1][90000] == 4194304, "objet en mouvement : L, puis C, puis R"); check (jump / 8388608.0 < 1e-4, "mouvement sans clic"); check (mask == 0x2D63F, "masque 7.1.4");
    }
    {   // direct : niveaux 7.1.2 du bed et des objets, distance au centre gardee, muet
        std::vector<float> ir; HrtfSet h; std::ifstream hf (argc > 2 ? argv[2] : "Resources/hrtf_sadie_d2_48k.bin", std::ios::binary); std::vector<char> hb ((std::istreambuf_iterator<char> (hf)), {});
        check (h.loadFromMemory (hb.data(), hb.size()), "HRTF"); adm::LiveEngine e (48000, &h, false); std::vector<float> in (256 * 128); double at = 0;
        auto run = [&] (int ch, float amp) { std::fill (in.begin(), in.end(), 0.0f); if (ch >= 0) for (int i = 0; i < 256; ++i) in[(size_t) (i * 128 + ch)] = amp; for (int k = 0; k < 4; ++k) { e.feed (in.data(), 256, at, at / 48000); at += 256; while (e.step()) {} if (k == 1) for (int c = 0; c < 10; ++c) e.takeBus (c); } };
        bool ok = true; for (int c = 0; c < 10; ++c) { run (c, 0.5f); for (int k = 0; k < 10; ++k) { const float p = e.takeBus (k); ok &= std::fabs (p - (k == to[c] ? 0.5f : 0.0f)) < 1e-6f; } } check (ok, "direct : chaque canal du bed dans sa colonne, au niveau exact");
        e.setPlace (10, 0, 0, 1); run (10, 0.5f); check (std::fabs (e.takeBus (8) - 0.35355f) < 1e-4f && std::fabs (e.takeBus (9) - 0.35355f) < 1e-4f && e.takeBus (2) < 1e-6f, "direct : objet au plafond = Lts et Rts, rien devant");
        e.setPlace (10, 0, 0, 0); run (10, 0.5f); check (std::fabs (e.takeBus (6) - 0.35355f) < 1e-4f && e.takeBus (2) < 1e-6f, "direct : objet au centre de la salle = cotes");
        e.setGain (10, 0); run (10, 0.5f); check (e.takeBus (6) == 0 && e.takeBus (7) == 0, "direct : objet muet absent du niveau");
    }
    std::printf ("\n%s (%d echec(s))\n", bad ? "ECHEC" : "TOUS LES TESTS PASSENT", bad); return bad ? 1 : 0;
}
