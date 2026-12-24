// SAWTCH PANNER - ce que le DAW sait de la voie, au-dela du nom et de la couleur que JUCE transmet deja (VST3 : IInfoListener) :
// place du plugin (insert avant ou apres le fader, panner de voie), numero de la voie dans la console, identifiant unique.
// Chaque information est facultative : un DAW peut n'en donner aucune.
#pragma once

#include <juce_audio_processors/juce_audio_processors.h>
#include <atomic>
#include <functional>
#include <map>
#include <mutex>

namespace sawtchui
{

struct ChannelInfo
{
    enum Place { unknown = -1, insertPre = 0, insertPost = 1, panner = 2 };   // memes valeurs que ChannelPluginLocation (VST3)
    int place = unknown;
    int index = 0;          // a partir de 1 ; 0 = inconnu
    int group = 0;          // ordre de la famille de voies (entrees, voies, sorties...) ; 0 = inconnu
    juce::String uid, name;
    juce::uint32 colour = 0;   // 0 = pas donnee

    // ordre de la console, sur 16 bits, pour SAWTCH 8D ROOM ; 0 = inconnu
    std::uint32_t order() const { return index <= 0 ? 0u : ((std::uint32_t) juce::jlimit (0, 7, group) << 13) | (std::uint32_t) juce::jmin (index, 8191); }
};

// Combien de PANNER sur chaque voie (identifiant du DAW) : deux a la suite baissent le son deux fois.
struct ChannelUse
{
    void change (const juce::String& from, const juce::String& to)
    {
        const std::lock_guard<std::mutex> lock (m);
        if (from.isNotEmpty() && --count[from] <= 0) count.erase (from);
        if (to.isNotEmpty()) ++count[to];
    }
    int on (const juce::String& uid)
    {
        const std::lock_guard<std::mutex> lock (m);
        const auto it = count.find (uid);
        return uid.isEmpty() || it == count.end() ? 0 : it->second;
    }

private:
    std::mutex m;
    std::map<juce::String, int> count;
};

// Recoit la fiche de la voie. Le DAW peut garder l'objet COM apres la fermeture du plugin : il est compte a part et detache ici.
class ChannelListener : public juce::VST3ClientExtensions
{
public:
    explicit ChannelListener (std::function<void (const ChannelInfo&)> callback);
    ~ChannelListener() override;
    int32_t queryIEditController (const Steinberg::TUID iid, void** obj) override;

private:
    class Com;
    Com* com;
};

}  // namespace sawtchui
