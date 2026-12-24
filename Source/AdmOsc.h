// SAWTCH ADM - reception ADM-OSC : positions des objets envoyees en direct par un DAW (Nuendo : External OSC Renderer).
// OSC 1.0 sur UDP, messages /adm/obj/<n>/xyz (et x, y, z, xy, aed, azim, elev, dist, name). Pas de son, aucune reponse envoyee.
// Repere ADM : x + = droite, y + = devant, z + = haut, de -1 a 1 ; azimut + = gauche.
#pragma once

#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace sawtch::osc
{

struct Object
{
    float x = 0, y = 1, z = 0;
    float az = 0, el = 0, dist = 1;   // dernieres valeurs polaires, pour les messages separes
    std::string name;
};

struct Stats
{
    std::uint64_t packets = 0, positions = 0, other = 0;   // other : lisible mais pas une position ; illisible compris
    std::string last;                                      // derniere adresse non comprise (diagnostic)
};

class State
{
public:
    static constexpr int kMaxObject = 255;
    std::function<void (int, const Object&)> moved;   // appele a chaque position, depuis le thread de reception ; a fixer avant start()

    void packet (const char* d, std::size_t n)
    {
        const std::lock_guard<std::mutex> l (m);
        ++st.packets;
        parse (d, n, 0);
    }
    std::map<int, Object> objects() const { const std::lock_guard<std::mutex> l (m); return obj; }
    Stats stats() const { const std::lock_guard<std::mutex> l (m); return st; }

private:
    struct Arg { bool num = false; float f = 0; std::string s; };

    static std::uint32_t u32 (const char* p)
    {
        const auto* b = reinterpret_cast<const unsigned char*> (p);
        return ((std::uint32_t) b[0] << 24) | ((std::uint32_t) b[1] << 16) | ((std::uint32_t) b[2] << 8) | b[3];
    }
    static std::uint64_t u64 (const char* p) { return ((std::uint64_t) u32 (p) << 32) | u32 (p + 4); }

    // chaine OSC : terminee par zero, completee a un multiple de 4
    static bool text (const char* d, std::size_t n, std::size_t& at, std::string& out)
    {
        const std::size_t from = at;
        while (at < n && d[at] != 0) ++at;
        if (at >= n) return false;
        out.assign (d + from, at - from);
        at = std::min (n, (at / 4 + 1) * 4);
        return true;
    }

    void bad (const std::string& what)
    {
        ++st.other;
        st.last.clear();
        for (char c : what.substr (0, 80)) st.last += c >= 32 && c < 127 ? c : '?';
    }

    void parse (const char* d, std::size_t n, int depth)
    {
        if (n >= 16 && std::memcmp (d, "#bundle", 8) == 0)
        {
            if (depth > 4) return;
            for (std::size_t at = 16; at + 4 <= n;)
            {
                const std::size_t len = u32 (d + at);
                at += 4;
                if (len == 0 || len > n - at) { bad ("(bundle)"); return; }
                parse (d + at, len, depth + 1);
                at += len;
            }
            return;
        }
        std::size_t at = 0;
        std::string path, types;
        if (n == 0 || d[0] != '/' || ! text (d, n, at, path)) { bad ("(not OSC)"); return; }
        std::vector<Arg> a;
        if (at < n && d[at] == ',')
        {
            if (! text (d, n, at, types)) { bad (path); return; }
            for (std::size_t i = 1; i < types.size(); ++i)
            {
                Arg v;
                const char t = types[i];
                const std::size_t size = t == 'f' || t == 'i' ? 4 : t == 'd' || t == 'h' ? 8 : 0;
                if (size > n - at) { bad (path); return; }
                if (t == 'f') { const auto u = u32 (d + at); std::memcpy (&v.f, &u, 4); v.num = true; }
                else if (t == 'i') { v.f = (float) (std::int32_t) u32 (d + at); v.num = true; }
                else if (t == 'd') { const auto u = u64 (d + at); double x; std::memcpy (&x, &u, 8); v.f = (float) x; v.num = true; }
                else if (t == 'h') { v.f = (float) (std::int64_t) u64 (d + at); v.num = true; }
                else if (t == 's') { if (! text (d, n, at, v.s)) { bad (path); return; } }
                else if (t != 'T' && t != 'F' && t != 'N' && t != 'I') { bad (path); return; }
                at += size;
                if (v.num && ! std::isfinite (v.f)) { bad (path); return; }
                a.push_back (std::move (v));
            }
        }
        if (! message (path, a)) bad (path);
    }

    bool message (const std::string& path, const std::vector<Arg>& a)
    {
        static const std::string head = "/adm/obj/";
        if (path.compare (0, head.size(), head) != 0) return false;
        std::size_t p = head.size();
        int n = 0, digits = 0;
        while (p < path.size() && path[p] >= '0' && path[p] <= '9' && digits < 4) { n = n * 10 + (path[p++] - '0'); ++digits; }
        if (digits == 0 || n > kMaxObject || p >= path.size() || path[p] != '/') return false;
        const std::string what = path.substr (p + 1);
        const auto nums = [&a] (std::size_t k) { for (std::size_t i = 0; i < k; ++i) if (i >= a.size() || ! a[i].num) return false; return true; };
        const auto c = [] (float v) { return std::max (-1.0f, std::min (1.0f, v)); };

        if (what == "name")
        {
            if (a.empty() || a[0].num) return false;
            if (const auto it = obj.find (n); it != obj.end()) it->second.name = a[0].s.substr (0, 128);
            else names[n] = a[0].s.substr (0, 128);
            return true;
        }
        const std::size_t need = what == "xyz" || what == "aed" ? 3 : what == "xy" ? 2
                               : what == "x" || what == "y" || what == "z" || what == "azim" || what == "elev" || what == "dist" ? 1 : 0;
        if (need == 0 || ! nums (need)) return false;
        const bool isNew = obj.find (n) == obj.end();
        Object& o = obj[n];
        if (isNew) if (const auto it = names.find (n); it != names.end()) o.name = it->second;
        if (what == "xyz") { o.x = c (a[0].f); o.y = c (a[1].f); o.z = c (a[2].f); }
        else if (what == "xy") { o.x = c (a[0].f); o.y = c (a[1].f); }
        else if (what == "x") o.x = c (a[0].f);
        else if (what == "y") o.y = c (a[0].f);
        else if (what == "z") o.z = c (a[0].f);
        else
        {
            if (what == "aed") { o.az = a[0].f; o.el = a[1].f; o.dist = a[2].f; }
            else (what == "azim" ? o.az : what == "elev" ? o.el : o.dist) = a[0].f;
            const float r = 0.0174532925f, dd = std::max (0.0f, std::min (1.0f, o.dist));
            o.x = c (-dd * std::sin (o.az * r) * std::cos (o.el * r));
            o.y = c (dd * std::cos (o.az * r) * std::cos (o.el * r));
            o.z = c (dd * std::sin (o.el * r));
        }
        ++st.positions;
        if (moved) moved (n, o);
        return true;
    }

    mutable std::mutex m;
    std::map<int, Object> obj;
    std::map<int, std::string> names;   // nom arrive avant la premiere position
    Stats st;
};

// ecoute sur 127.0.0.1 seulement : rien n'est ouvert vers le reseau
class Receiver
{
public:
    ~Receiver() { stop(); }

    bool start (int port)
    {
        stop();
        fd = ::socket (AF_INET, SOCK_DGRAM, 0);
        if (fd < 0) return false;
        const int size = 1 << 20;
        ::setsockopt (fd, SOL_SOCKET, SO_RCVBUF, &size, sizeof size);
        sockaddr_in a {};
        a.sin_family = AF_INET;
        a.sin_port = htons ((std::uint16_t) port);
        a.sin_addr.s_addr = htonl (INADDR_LOOPBACK);
        if (::bind (fd, reinterpret_cast<const sockaddr*> (&a), sizeof a) != 0) { ::close (fd); fd = -1; return false; }
        run = true;
        th = std::thread ([this] { loop(); });
        return true;
    }
    void stop()
    {
        run = false;
        if (th.joinable()) th.join();
        if (fd >= 0) ::close (fd);
        fd = -1;
    }
    State state;

private:
    void loop()
    {
        std::vector<char> b (65536);
        while (run)
        {
            pollfd p { fd, POLLIN, 0 };
            if (::poll (&p, 1, 50) <= 0) continue;
            const auto n = ::recv (fd, b.data(), b.size(), 0);
            if (n > 0) state.packet (b.data(), (std::size_t) n);
            else if (n < 0) std::this_thread::sleep_for (std::chrono::milliseconds (10));
        }
    }
    int fd = -1;
    std::atomic<bool> run { false };
    std::thread th;
};

}  // namespace sawtch::osc
