// SAWTCH - jeux de HRTF partages par tous les plugins du meme programme (C++17 pur, sans JUCE).
// Un projet peut avoir 100 SAWTCH PANNER : chaque jeu (frequence, timbre) n'est calcule et garde qu'une fois.
// Il est libere quand le dernier plugin qui l'utilise disparait. Jamais appele depuis le thread audio.
#pragma once

#include <map>
#include <memory>
#include <mutex>
#include <utility>

#include "HrtfTone.h"
#include "StereoCentre.h"

namespace sawtch
{
using HrtfPtr = std::shared_ptr<const HrtfSet>;

class HrtfBank
{
public:
    // natural = false : mesure d'origine, exactement le son des projets d'avant ; true : timbre du mix (HrtfTone).
    // nullptr si les donnees sont invalides
    static HrtfPtr get (const void* data, std::size_t size, double rate, bool natural)
    {
        static std::mutex lock;
        static std::map<std::pair<long long, bool>, std::weak_ptr<const HrtfSet>> sets;
        const std::lock_guard<std::mutex> guard (lock);
        auto& known = sets[{ std::llround (rate * 100.0), natural }];
        if (auto p = known.lock()) return p;

        HrtfSet base;
        if (! base.loadFromMemory (data, size)) return nullptr;
        HrtfSet h = natural ? HrtfTone::atRate (HrtfTone::neutral (base, 1.0f), rate)
                            : (std::abs (rate - (double) base.fs) < 1.0 ? base : base.resampledTo (rate));
        if (natural) h.pair = StereoCentre::table (h);
        auto made = std::make_shared<const HrtfSet> (std::move (h));
        known = made;
        return made;
    }
};
}  // namespace sawtch
