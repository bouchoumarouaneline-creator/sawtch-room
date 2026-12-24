// SAWTCH ROOM - registre partage entre plugins (C++17 pur, sans JUCE)
//
//  Chaque "SAWTCH PANNER" (1 par piste) publie son objet : nom, couleur, azimut, elevation, distance, niveau.
//  Le "SAWTCH ROOM 8D" (master) lit tous les objets pour les afficher en 3D, et publie les reglages de la
//  salle que les panneurs lisent.
//
//  Les plugins Panner et Master sont des binaires differents : ils ne peuvent pas partager de variables
//  statiques. On utilise donc de la memoire partagee du systeme (shm_open/mmap sur Mac, fichier mappe sous
//  Windows), meme nom pour tous. Sans verrou : uniquement des atomiques (sur pour le thread audio).
#pragma once

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <random>
#include <string>

#if defined(_WIN32)
 #ifndef NOMINMAX
  #define NOMINMAX
 #endif
 #include <windows.h>
#else
 #include <fcntl.h>
 #include <sys/mman.h>
 #include <sys/stat.h>
 #include <unistd.h>
#endif

namespace sawtch
{

constexpr int kMaxObjects = 128;
constexpr std::uint32_t kRegistryVersion = 2;

struct ObjectInfo  // copie locale (lecture)
{
    std::uint64_t id = 0;
    int slot = -1;
    char name[32] = { 0 };
    std::uint32_t color = 0xff8b88ffu;  // ARGB
    float az = 0.0f, el = 0.0f, dist = 1.5f;  // convention interface : az + = droite
    float level = 0.0f;                       // niveau du son direct (l'objet), 0..1
    float roomLevel = 0.0f;                   // niveau de l'effet de salle produit par cet objet (va dans le BED), 0..1
    float roomMix = 1.0f;
    std::uint32_t flags = 0;                  // bit0 = muet, bit1 = piste stereo (sinon mono), bit2/3 = haut-parleur d'un bed, bits 8-14 = envoi LFE (%), bits 16-31 = ordre dans la console (0 = inconnu)
};

struct MasterInfo  // reglages publies par le master
{
    bool present = false;
    float width = 8.0f, length = 6.0f, height = 3.2f, absorption = 0.22f;
    float roomMix = 1.0f;
    int outputMode = 0;   // 0 binaural, 1 stereo
    int monitorMode = 0;  // 0 monitor, 1 print
    bool bypass = false;
};

namespace shm
{
    struct Slot
    {
        std::atomic<std::uint64_t> owner;      // 0 = libre
        std::atomic<std::int64_t> heartbeat;   // ms (horloge steady)
        std::atomic<std::uint32_t> nameSeq;    // seqlock pour le nom
        std::atomic<std::uint32_t> color, flags;
        std::atomic<float> az, el, dist, level, roomLevel, roomMix;
        char name[32];
    };
    struct Master
    {
        std::atomic<std::int64_t> heartbeat;
        std::atomic<float> width, length, height, absorption, roomMix;
        std::atomic<std::int32_t> outputMode, monitorMode, bypass;
    };
    struct Block
    {
        std::atomic<std::uint32_t> version;
        std::atomic<std::uint32_t> masterOwner;   // le 8D ROOM qui publie la salle (0 = aucun)
        Master master;
        Slot slots[kMaxObjects];
    };
    static_assert (std::atomic<std::uint64_t>::is_always_lock_free, "atomiques 64 bits requis");
    static_assert (std::atomic<float>::is_always_lock_free, "atomiques float requis");
}  // namespace shm

class Registry
{
public:
    static constexpr std::int64_t kStaleMs = 3000;  // un objet sans signe de vie depuis 3 s est considere mort

    explicit Registry (const char* name = nullptr)
    {
#if defined(_WIN32)
        const char* n = name ? name : "Local\\sawtch_room_v1";
        mapping = CreateFileMappingA (INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, (DWORD) sizeof (shm::Block), n);
        if (mapping != nullptr)
            blk = static_cast<shm::Block*> (MapViewOfFile (mapping, FILE_MAP_ALL_ACCESS, 0, 0, sizeof (shm::Block)));
#else
        const char* n = name ? name : "/sawtch_room_v1";
        shmName = n;
        const int fd = shm_open (n, O_CREAT | O_RDWR, 0666);
        if (fd >= 0)
        {
            struct stat st;
            if (fstat (fd, &st) == 0 && (size_t) st.st_size < sizeof (shm::Block))
                if (ftruncate (fd, (off_t) sizeof (shm::Block)) != 0) { /* tant pis : mmap echouera */ }
            void* p = mmap (nullptr, sizeof (shm::Block), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
            close (fd);
            if (p != MAP_FAILED)
                blk = static_cast<shm::Block*> (p);
        }
#endif
        if (blk != nullptr)
        {
            std::uint32_t expected = 0;
            blk->version.compare_exchange_strong (expected, kRegistryVersion);
            if (blk->version.load() != kRegistryVersion)  // version incompatible : on n'y touche pas
                unmap();
        }
    }

    ~Registry() { unmap(); }
    Registry (const Registry&) = delete;
    Registry& operator= (const Registry&) = delete;

    bool ok() const { return blk != nullptr; }

    static std::int64_t nowMs()
    {
        return std::chrono::duration_cast<std::chrono::milliseconds> (std::chrono::steady_clock::now().time_since_epoch()).count();
    }

    static std::uint64_t makeId()
    {
        static std::atomic<std::uint64_t> counter { 1 };
        std::random_device rd;
        std::uint64_t id = ((std::uint64_t) rd() << 32) ^ (std::uint64_t) rd() ^ (counter.fetch_add (1) * 0x9E3779B97F4A7C15ull);
        return id ? id : 1;
    }

    // ---------------------------------------------------------------- objets (cote Panner)
    // Retourne l'indice de slot ou -1 si le registre est plein / indisponible.
    int acquire (std::uint64_t id, std::int64_t now = nowMs())
    {
        if (! ok() || id == 0) return -1;
        for (int pass = 0; pass < 2; ++pass)
            for (int i = 0; i < kMaxObjects; ++i)
            {
                auto& s = blk->slots[i];
                std::uint64_t cur = s.owner.load();
                if (cur == 0 || (pass == 1 && now - s.heartbeat.load() > kStaleMs))
                {
                    if (s.owner.compare_exchange_strong (cur, id))
                    {
                        s.heartbeat.store (now);
                        s.color.store (0xff8b88ffu);
                        s.flags.store (0);
                        s.az.store (0.0f); s.el.store (0.0f); s.dist.store (1.5f); s.level.store (0.0f); s.roomLevel.store (0.0f); s.roomMix.store (1.0f);
                        writeName (i, id, "");
                        return i;
                    }
                }
            }
        return -1;
    }

    // places encore disponibles (libres, ou abandonnees par un plugin disparu)
    int freeSlots (std::int64_t now = nowMs()) const
    {
        if (! ok()) return 0;
        int n = 0;
        for (const auto& s : blk->slots)
            if (s.owner.load() == 0 || now - s.heartbeat.load() > kStaleMs) ++n;
        return n;
    }

    void release (int slot, std::uint64_t id)
    {
        if (! valid (slot)) return;
        std::uint64_t expected = id;
        blk->slots[slot].owner.compare_exchange_strong (expected, 0);
    }

    // Thread audio : uniquement des stores atomiques
    void publish (int slot, std::uint64_t id, float az, float el, float dist, float level, float roomLevel, float roomMix, std::uint32_t flags,
                  std::int64_t now = nowMs())
    {
        if (! valid (slot)) return;
        auto& s = blk->slots[slot];
        if (s.owner.load (std::memory_order_relaxed) != id) return;  // slot vole : on se tait
        s.az.store (az, std::memory_order_relaxed);
        s.el.store (el, std::memory_order_relaxed);
        s.dist.store (dist, std::memory_order_relaxed);
        s.level.store (level, std::memory_order_relaxed);
        s.roomLevel.store (roomLevel, std::memory_order_relaxed);
        s.roomMix.store (roomMix, std::memory_order_relaxed);
        s.flags.store (flags, std::memory_order_relaxed);
        s.heartbeat.store (now, std::memory_order_release);
    }

    // Signe de vie (thread message, quand l'audio ne tourne pas)
    void touch (int slot, std::uint64_t id, std::int64_t now = nowMs())
    {
        if (valid (slot) && blk->slots[slot].owner.load() == id)
            blk->slots[slot].heartbeat.store (now, std::memory_order_release);
    }

    void setName (int slot, std::uint64_t id, const char* name, std::uint32_t color)
    {
        if (! valid (slot) || blk->slots[slot].owner.load() != id) return;
        blk->slots[slot].color.store (color);
        writeName (slot, id, name);
    }

    // ---------------------------------------------------------------- lecture (cote Master)
    int snapshot (ObjectInfo* out, int capacity, std::int64_t now = nowMs()) const
    {
        if (! ok()) return 0;
        int n = 0;
        for (int i = 0; i < kMaxObjects && n < capacity; ++i)
        {
            const auto& s = blk->slots[i];
            const std::uint64_t id = s.owner.load();
            if (id == 0 || now - s.heartbeat.load (std::memory_order_acquire) > kStaleMs) continue;
            ObjectInfo& o = out[n++];
            o.id = id;
            o.slot = i;
            o.color = s.color.load (std::memory_order_relaxed);
            o.az = s.az.load (std::memory_order_relaxed);
            o.el = s.el.load (std::memory_order_relaxed);
            o.dist = s.dist.load (std::memory_order_relaxed);
            o.level = s.level.load (std::memory_order_relaxed);
            o.roomLevel = s.roomLevel.load (std::memory_order_relaxed);
            o.roomMix = s.roomMix.load (std::memory_order_relaxed);
            o.flags = s.flags.load (std::memory_order_relaxed);
            readName (i, o.name);
        }
        return n;
    }

    // ---------------------------------------------------------------- reglages master
    // Un seul 8D ROOM impose sa salle, meme s'il y en a plusieurs dans le projet. force : l'utilisateur vient de toucher celui-ci.
    // Renvoie vrai si ce master peut publier.
    bool leadMaster (std::uint32_t id, bool force, std::int64_t now = nowMs())
    {
        if (! ok()) return false;
        std::uint32_t cur = blk->masterOwner.load();
        if (cur == id) return true;
        if (! force && cur != 0 && now - blk->master.heartbeat.load() <= kStaleMs) return false;
        return blk->masterOwner.compare_exchange_strong (cur, id);
    }

    void releaseMaster (std::uint32_t id)
    {
        if (ok()) blk->masterOwner.compare_exchange_strong (id, 0);
    }

    void publishMaster (const MasterInfo& m, std::int64_t now = nowMs())
    {
        if (! ok()) return;
        auto& d = blk->master;
        d.width.store (m.width); d.length.store (m.length); d.height.store (m.height); d.absorption.store (m.absorption);
        d.roomMix.store (m.roomMix); d.outputMode.store (m.outputMode); d.monitorMode.store (m.monitorMode); d.bypass.store (m.bypass ? 1 : 0);
        d.heartbeat.store (now, std::memory_order_release);
    }

    MasterInfo readMaster (std::int64_t now = nowMs()) const
    {
        MasterInfo m;
        if (! ok()) return m;
        const auto& d = blk->master;
        const std::int64_t hb = d.heartbeat.load (std::memory_order_acquire);
        m.present = hb != 0 && now - hb <= kStaleMs;
        m.width = d.width.load (); m.length = d.length.load (); m.height = d.height.load (); m.absorption = d.absorption.load ();
        m.roomMix = d.roomMix.load (); m.outputMode = d.outputMode.load (); m.monitorMode = d.monitorMode.load (); m.bypass = d.bypass.load() != 0;
        return m;
    }

    // Pour les tests : supprime le segment partage
    void destroyForTests()
    {
#if !defined(_WIN32)
        if (! shmName.empty()) shm_unlink (shmName.c_str());
#endif
    }

private:
    bool valid (int slot) const { return ok() && slot >= 0 && slot < kMaxObjects; }

    void writeName (int slot, std::uint64_t id, const char* name)
    {
        auto& s = blk->slots[slot];
        if (s.owner.load() != id) return;
        s.nameSeq.fetch_add (1, std::memory_order_acq_rel);  // impair : ecriture en cours
        std::memset (s.name, 0, sizeof (s.name));
        std::size_t len = name ? std::strlen (name) : 0;
        if (len > sizeof (s.name) - 1)   // trop long : on coupe entre deux lettres, jamais au milieu (arabe, accents = plusieurs octets)
            for (len = sizeof (s.name) - 1; len > 0 && (((unsigned char) name[len]) & 0xC0u) == 0x80u;) --len;
        if (len > 0) std::memcpy (s.name, name, len);
        s.nameSeq.fetch_add (1, std::memory_order_release);   // pair : termine
    }

    void readName (int slot, char* dst) const
    {
        const auto& s = blk->slots[slot];
        for (int tries = 0; tries < 8; ++tries)
        {
            const std::uint32_t a = s.nameSeq.load (std::memory_order_acquire);
            if (a & 1u) continue;
            std::memcpy (dst, s.name, 32);
            std::atomic_thread_fence (std::memory_order_acquire);
            if (s.nameSeq.load (std::memory_order_relaxed) == a)
            {
                dst[31] = 0;
                return;
            }
        }
        dst[0] = 0;
    }

    void unmap()
    {
        if (blk == nullptr) return;
#if defined(_WIN32)
        UnmapViewOfFile (blk);
        if (mapping != nullptr) CloseHandle (mapping);
        mapping = nullptr;
#else
        munmap (blk, sizeof (shm::Block));
#endif
        blk = nullptr;
    }

    shm::Block* blk = nullptr;
#if defined(_WIN32)
    HANDLE mapping = nullptr;
#else
    std::string shmName;
#endif
};

}  // namespace sawtch
