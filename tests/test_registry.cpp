// Tests du registre partage (plusieurs "plugins" dans un process, puis plusieurs process).  Compilation :
//   g++ -O2 -std=c++17 -pthread -Wall -Wextra -I../Source test_registry.cpp -o test_registry && ./test_registry
#include "SharedRegistry.h"
#include <cstdio>
#include <set>
#include <thread>
#include <vector>
#if !defined(_WIN32)
 #include <sys/wait.h>
#endif

using namespace sawtch;
static int failures = 0;
#define CHECK(cond, msg) do { if (!(cond)) { std::printf("  [ECHEC] %s\n", msg); ++failures; } else { std::printf("  [ok]    %s\n", msg); } } while (0)
static const char* NAME = "/sawtch_room_test_v1";

int main()
{
    { Registry r (NAME); r.destroyForTests(); }  // repart de zero

    // ---- 1 : plusieurs instances dans un process (comme plusieurs plugins charges)
    std::printf("Test 1 : acquisition, publication, lecture par le master\n");
    {
        Registry a (NAME), b (NAME), master (NAME);
        CHECK (a.ok() && b.ok() && master.ok(), "memoire partagee ouverte");
        const auto ida = Registry::makeId(), idb = Registry::makeId();
        const int sa = a.acquire (ida), sb = b.acquire (idb);
        CHECK (sa >= 0 && sb >= 0 && sa != sb, "2 slots differents");
        a.setName (sa, ida, "Voix", 0xffff8800u);
        b.setName (sb, idb, "Guitare tres longue avec un nom depassant 31 caracteres", 0xff00aaffu);
        a.publish (sa, ida, 30.0f, 10.0f, 2.5f, 0.7f, 0.21f, 0.35f, 0);
        b.publish (sb, idb, -120.0f, 45.0f, 4.0f, 0.2f, 0.05f, 1.0f, 3);
        ObjectInfo objs[kMaxObjects];
        const int n = master.snapshot (objs, kMaxObjects);
        CHECK (n == 2, "le master voit 2 objets");
        bool okA = false, okB = false;
        for (int i = 0; i < n; ++i)
        {
            if (objs[i].id == ida) okA = std::strcmp (objs[i].name, "Voix") == 0 && objs[i].az == 30.0f && objs[i].el == 10.0f && objs[i].dist == 2.5f && objs[i].color == 0xffff8800u && objs[i].roomLevel == 0.21f && objs[i].level == 0.7f;
            if (objs[i].id == idb) okB = std::strlen (objs[i].name) == 31 && objs[i].az == -120.0f && objs[i].flags == 3 && objs[i].roomLevel == 0.05f;
        }
        CHECK (okA, "valeurs et nom de l'objet A corrects");
        CHECK (okB, "objet B correct, nom tronque a 31 caracteres");

        MasterInfo m;
        m.width = 14; m.length = 20; m.height = 8; m.absorption = 0.18f; m.roomMix = 0.5f; m.outputMode = 1;
        CHECK (! a.readMaster().present, "pas de master avant publication");
        master.publishMaster (m);
        const MasterInfo got = a.readMaster();
        CHECK (got.present && got.width == 14 && got.length == 20 && got.outputMode == 1, "le panneur lit les reglages du master");

        a.release (sa, ida);
        CHECK (master.snapshot (objs, kMaxObjects) == 1, "apres release, il reste 1 objet");
        const auto ida2 = Registry::makeId();
        const int sa2 = a.acquire (ida2);
        CHECK (sa2 == sa, "le slot libere est reutilise");
        a.release (sa2, ida2);
        b.release (sb, idb);
    }

    // ---- 2 : objet mort (plantage) : slot recupere
    std::printf("Test 2 : objet sans signe de vie\n");
    {
        Registry r (NAME);
        ObjectInfo objs[kMaxObjects];
        const int base = r.snapshot (objs, kMaxObjects);
        const auto id = Registry::makeId();
        const std::int64_t t0 = Registry::nowMs();
        const int s = r.acquire (id, t0);
        r.publish (s, id, 0, 0, 1, 0, 0, 1, 0, t0);
        CHECK (r.snapshot (objs, kMaxObjects, t0 + 1000) == base + 1, "vivant apres 1 s");
        CHECK (r.snapshot (objs, kMaxObjects, t0 + 4000) == base, "invisible apres 4 s sans heartbeat");
        const int s2 = r.acquire (Registry::makeId(), t0 + 4000);
        CHECK (s2 >= 0, "un nouvel objet peut prendre la place");
    }

    // ---- 3 : plusieurs process
#if !defined(_WIN32)
    std::printf("Test 3 : 6 process (fork) publient en meme temps\n");
    {
        { Registry r (NAME); r.destroyForTests(); }
        const int N = 6;
        std::vector<pid_t> kids;
        for (int k = 0; k < N; ++k)
        {
            const pid_t pid = fork();
            if (pid == 0)
            {
                Registry r (NAME);
                const auto id = Registry::makeId();
                const int s = r.acquire (id);
                char nm[32];
                std::snprintf (nm, sizeof nm, "piste %d", k);
                r.setName (s, id, nm, 0xff000000u | (std::uint32_t) k);
                for (int i = 0; i < 40; ++i)
                {
                    r.publish (s, id, 10.0f * (float) k, 0, 1.0f + (float) k, 0.5f, 0.2f, 1.0f, 0);
                    std::this_thread::sleep_for (std::chrono::milliseconds (10));
                }
                _exit (s >= 0 ? 0 : 1);  // sort SANS release : simule un plantage / une fermeture brutale
            }
            kids.push_back (pid);
        }
        Registry master (NAME);
        std::this_thread::sleep_for (std::chrono::milliseconds (250));
        ObjectInfo objs[kMaxObjects];
        const int n = master.snapshot (objs, kMaxObjects);
        std::set<int> slots;
        std::set<std::string> names;
        for (int i = 0; i < n; ++i) { slots.insert (objs[i].slot); names.insert (objs[i].name); }
        std::printf("  %d objets vus, %zu slots, %zu noms\n", n, slots.size(), names.size());
        CHECK (n == N && (int) slots.size() == N && (int) names.size() == N, "le master voit les 6 process, slots et noms distincts");
        int bad = 0;
        for (pid_t p : kids) { int st = 0; waitpid (p, &st, 0); if (! WIFEXITED (st) || WEXITSTATUS (st) != 0) ++bad; }
        CHECK (bad == 0, "tous les process ont obtenu un slot");
    }
#endif

    // ---- 4 : lecture/ecriture simultanees (threads)
    std::printf("Test 4 : ecriture audio + lecture UI en parallele\n");
    {
        { Registry r (NAME); r.destroyForTests(); }
        Registry w (NAME), rd (NAME);
        const auto id = Registry::makeId();
        const int s = w.acquire (id);
        std::atomic<bool> stop { false };
        std::thread writer ([&] {
            int i = 0;
            while (! stop.load())
            {
                w.publish (s, id, (float) (i % 360), 0.0f, 2.0f, 0.5f, 0.1f, 1.0f, 0);
                if (i % 50 == 0) { char nm[32]; std::snprintf (nm, sizeof nm, "nom %d", i); w.setName (s, id, nm, 0xff112233u); }
                ++i;
            }
        });
        bool good = true;
        ObjectInfo objs[kMaxObjects];
        for (int k = 0; k < 20000; ++k)
        {
            const int n = rd.snapshot (objs, kMaxObjects);
            if (n != 1 || std::strncmp (objs[0].name, "nom ", 4) != 0 || objs[0].az < 0 || objs[0].az >= 360) { if (n == 1 && objs[0].name[0] == 0) continue; good = false; }
        }
        stop.store (true);
        writer.join();
        CHECK (good, "20000 lectures sans valeur incoherente (nom, azimut)");
    }

    std::printf("Test 5 : noms longs en arabe ou avec accents\n");
    {
        { Registry old (NAME); old.destroyForTests(); }   // sans les objets des tests precedents
        Registry r (NAME);
        const auto id = Registry::makeId();
        const int slot = r.acquire (id);
        bool whole = true;
        std::string name;
        for (int k = 0; k < 40; ++k)   // decale la coupure d'un octet a chaque tour
        {
            name = std::string ((size_t) (k % 4), 'a');
            while (name.size() < 40) name += k < 20 ? "\xD8\xB5" : "\xE2\x82\xAC";   // 2 octets, puis 3
            r.setName (slot, id, name.c_str(), 0);
            ObjectInfo o[4];
            if (r.snapshot (o, 4) < 1) { whole = false; break; }
            const std::string got (o[0].name);
            const size_t step = k < 20 ? 2 : 3;
            whole = whole && got.size() > 27 && got.size() < 32 && (got.size() - (size_t) (k % 4)) % step == 0 && name.compare (0, got.size(), got) == 0;
        }
        CHECK (whole, "un nom trop long est coupe entre deux lettres");
    }

    { Registry r (NAME); r.destroyForTests(); }
    std::printf("\n%s (%d echec(s))\n", failures == 0 ? "TOUS LES TESTS PASSENT" : "ECHEC", failures);
    return failures == 0 ? 0 : 1;
}
