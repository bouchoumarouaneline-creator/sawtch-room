// Tests de la reception ADM-OSC (core/adm/AdmOsc.h) : messages, bundles, paquets abimes, vrai envoi UDP local.
#include "AdmOsc.h"
#include <cstdio>
#include <random>

using namespace sawtch::osc;
static int failures = 0;
#define CHECK(cond, msg) do { const bool ok_ = (cond); std::printf ("  %s %s\n", ok_ ? "[ok]   " : "[ECHEC]", msg); failures += ok_ ? 0 : 1; } while (0)

static void pad (std::string& s) { do s += '\0'; while (s.size() % 4); }
static void be (std::string& s, std::uint32_t v) { for (int i = 24; i >= 0; i -= 8) s += (char) (v >> i); }
static std::string msg (std::string path, std::vector<float> f, char type = 'f')
{
    pad (path);
    std::string t = "," + std::string (f.size(), type);
    pad (t);
    path += t;
    for (float v : f)
    {
        if (type == 'd') { double d = v; std::uint64_t u; std::memcpy (&u, &d, 8); be (path, (std::uint32_t) (u >> 32)); be (path, (std::uint32_t) u); }
        else if (type == 'i') be (path, (std::uint32_t) (std::int32_t) v);
        else { std::uint32_t u; std::memcpy (&u, &v, 4); be (path, u); }
    }
    return path;
}
static std::string named (std::string path, std::string name) { pad (path); std::string t = ",s"; pad (t); pad (name); return path + t + name; }
static std::string bundle (std::vector<std::string> l) { std::string b ("#bundle\0\0\0\0\0\0\0\0\1", 16); for (auto& s : l) { be (b, (std::uint32_t) s.size()); b += s; } return b; }
static bool at (const State& s, int n, float x, float y, float z)
{
    const auto o = s.objects();
    const auto i = o.find (n);
    return i != o.end() && std::abs (i->second.x - x) < 1e-4f && std::abs (i->second.y - y) < 1e-4f && std::abs (i->second.z - z) < 1e-4f;
}

int main()
{
    State s;
    const auto put = [&s] (const std::string& m) { s.packet (m.data(), m.size()); };
    put (msg ("/adm/obj/1/xyz", { -0.5f, 0.25f, 0.75f }));
    CHECK (at (s, 1, -0.5f, 0.25f, 0.75f), "xyz");
    put (msg ("/adm/obj/2/xyz", { 1, -1, 0 }, 'd')); put (msg ("/adm/obj/3/xyz", { 1, -1, 0 }, 'i'));
    CHECK (at (s, 2, 1, -1, 0) && at (s, 3, 1, -1, 0), "nombres doubles et entiers");
    put (msg ("/adm/obj/1/x", { 0.1f })); put (msg ("/adm/obj/1/y", { 0.2f })); put (msg ("/adm/obj/1/z", { 0.3f }));
    CHECK (at (s, 1, 0.1f, 0.2f, 0.3f), "x, y, z separes");
    put (msg ("/adm/obj/4/aed", { 90, 0, 1 })); CHECK (at (s, 4, -1, 0, 0), "azimut +90 = gauche");
    put (msg ("/adm/obj/4/elev", { 90 })); CHECK (at (s, 4, 0, 0, 1), "elevation 90 = haut");
    put (named ("/adm/obj/9/name", "Voix")); put (msg ("/adm/obj/9/xyz", { 0, 1, 0 }));
    CHECK (s.objects().at (9).name == "Voix", "nom recu avant la position");
    put (bundle ({ msg ("/adm/obj/5/xyz", { 0.5f, 0, 0 }), bundle ({ msg ("/adm/obj/6/xyz", { 0, 0.5f, 0 }) }) }));
    CHECK (at (s, 5, 0.5f, 0, 0) && at (s, 6, 0, 0.5f, 0), "bundle, meme imbrique");
    put (msg ("/adm/obj/7/xyz", { 3, -9, 0 })); CHECK (at (s, 7, 1, -1, 0), "hors limites : ramene au bord");
    const auto before = s.stats();
    put (msg ("/adm/obj/1/xyz", { NAN, 0, 0 })); put (msg ("/adm/obj/1/xyz", { 0, 0 })); put (msg ("/adm/obj/999/xyz", { 0, 0, 0 }));
    put (msg ("/adm/obj//xyz", { 0, 0, 0 })); put ("bonjour"); put (msg ("/autre/chose", { 1 }));
    CHECK (at (s, 1, 0.1f, 0.2f, 0.3f) && s.stats().positions == before.positions && s.stats().other == before.other + 6, "messages faux refuses et comptes");
    CHECK (s.stats().last == "/autre/chose", "l'adresse non comprise est gardee");

    std::mt19937 r (1);
    const auto good = bundle ({ msg ("/adm/obj/8/xyz", { 0, 0, 0 }), named ("/adm/obj/8/name", "abc"), msg ("/adm/obj/8/aed", { 1, 2, 1 }, 'd') });
    for (int k = 0; k < 200000; ++k)
    {
        auto b = good.substr (0, r() % (good.size() + 1));
        for (int j = 0; j < 3 && ! b.empty(); ++j) b[r() % b.size()] = (char) r();
        const std::vector<char> exact (b.begin(), b.end());   // taille exacte : un debordement serait vu par le sanitizer
        s.packet (exact.data(), exact.size());
    }
    bool sane = true;
    for (auto& [n, o] : s.objects()) sane = sane && n <= State::kMaxObject && std::abs (o.x) <= 1 && std::abs (o.y) <= 1 && std::abs (o.z) <= 1;
    CHECK (sane, "200 000 paquets abimes : aucun plantage, positions toujours dans la salle");

    Receiver a, b;
    int port = 40100;
    while (port < 40200 && ! a.start (port)) ++port;
    CHECK (port < 40200, "port ouvert");
    CHECK (! b.start (port), "port deja pris : refuse");
    const int fd = ::socket (AF_INET, SOCK_DGRAM, 0);
    sockaddr_in to {};
    to.sin_family = AF_INET; to.sin_port = htons ((std::uint16_t) port); to.sin_addr.s_addr = htonl (INADDR_LOOPBACK);
    for (int k = 0; k <= 50; ++k)
    {
        for (int n = 1; n <= 118; ++n) { const auto m = msg ("/adm/obj/" + std::to_string (n) + "/xyz", { k / 50.0f, 0, 0 }); ::sendto (fd, m.data(), m.size(), 0, reinterpret_cast<const sockaddr*> (&to), sizeof to); }
        std::this_thread::sleep_for (std::chrono::milliseconds (10));
    }
    std::this_thread::sleep_for (std::chrono::milliseconds (150));
    bool all = true;
    for (int n = 1; n <= 118; ++n) all = all && at (a.state, n, 1, 0, 0);
    CHECK (all && a.state.stats().positions == 51u * 118u, "118 objets, 100 fois par seconde : rien de perdu");
    a.stop();
    CHECK (b.start (port), "port libere a l'arret");
    ::close (fd);
    std::printf ("\n%s (%d echec(s))\n", failures == 0 ? "TOUS LES TESTS PASSENT" : "ECHEC", failures);
    return failures == 0 ? 0 : 1;
}
