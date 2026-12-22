// SAWTCH - elements communs aux deux plugins (SAWTCH PANNER et SAWTCH 8D ROOM)
#pragma once

#include <juce_audio_processors/juce_audio_processors.h>
#include <atomic>
#include <cmath>
#include "License.h"

namespace sawtchui
{
// Les ids et les plages DOIVENT correspondre a Resources/ui/index.html (const PRM)
struct ParamDef
{
    const char* id;
    const char* name;
    float mn, mx, def;
    const char* unit;
};

inline constexpr ParamDef kObjectParams[4] = {
    { "azimuth", "Azimuth", -180.0f, 180.0f, 30.0f, "deg" },
    { "elevation", "Elevation", -30.0f, 90.0f, 10.0f, "deg" },
    { "distance", "Distance", 0.5f, 12.0f, 2.5f, "m" },
    { "roomMix", "Room Mix", 0.0f, 100.0f, 35.0f, "%" },
};

inline constexpr ParamDef kRoomParams[4] = {
    { "width", "Width", 3.0f, 30.0f, 8.0f, "m" },
    { "length", "Length", 3.0f, 30.0f, 6.0f, "m" },
    { "height", "Height", 2.3f, 12.0f, 3.2f, "m" },
    { "absorption", "Absorption", 0.05f, 0.9f, 0.22f, "" },
};

// mode BED du Panner : tout le bed tourne/monte/s'eloigne. Valeurs par defaut neutres (le bed passe tel quel)
inline constexpr ParamDef kBedParams[4] = {
    { "bedAzimuth", "Bed Azimuth", -180.0f, 180.0f, 0.0f, "deg" },
    { "bedElevation", "Bed Elevation", -30.0f, 90.0f, 0.0f, "deg" },
    { "bedDistance", "Bed Distance", 0.5f, 12.0f, 1.0f, "m" },
    { "bedRoomMix", "Bed Room Mix", 0.0f, 100.0f, 0.0f, "%" },
};

// PANNER : copie des graves envoyee au canal LFE de la piste (0 = rien ; sans effet si la sortie n'a pas de LFE)
inline constexpr ParamDef kLfeParam = { "lfeSend", "LFE Send", 0.0f, 100.0f, 0.0f, "%" };

// 8D ROOM sur un bus multicanal : salle ajoutee a tout le mix (0 = rien)
inline constexpr ParamDef kMasterRoomParam = { "masterRoom", "Room Mix", 0.0f, 100.0f, 0.0f, "%" };

// version : 1 pour les parametres d'origine ; plus grand pour ceux ajoutes ensuite (ordre stable en Audio Unit)
inline void addFloatParams (juce::AudioProcessorValueTreeState::ParameterLayout& layout, const ParamDef* defs, int count, int version = 1)
{
    for (int i = 0; i < count; ++i)
    {
        const auto& d = defs[i];
        layout.add (std::make_unique<juce::AudioParameterFloat> (
            juce::ParameterID { d.id, version }, d.name, juce::NormalisableRange<float> (d.mn, d.mx, 0.01f), d.def,
            juce::AudioParameterFloatAttributes().withLabel (d.unit)));
    }
}

// RMS lineaire -> position sur un vu-metre 0..1 (-60 dB .. 0 dB)
inline float toMeter (float rms)
{
    if (rms <= 1.0e-6f) return 0.0f;
    const float db = 20.0f * std::log10 (rms);
    return juce::jlimit (0.0f, 1.0f, (db + 60.0f) / 60.0f);
}

// Un plugin voisin peut envoyer NaN / infini : sans ce filtre, la salle (reinjectee) resterait muette ou bruyante pour toujours.
// Un son normal n'est jamais modifie.
inline void removeBadSamples (juce::AudioBuffer<float>& buffer, int channels)
{
    const int n = buffer.getNumSamples();
    for (int c = 0; c < juce::jmin (channels, buffer.getNumChannels()); ++c)
    {
        const float* x = buffer.getReadPointer (c);
        int broken = 0;
        for (int i = 0; i < n; ++i) broken |= (int) ! (std::abs (x[i]) < 1.0e6f);
        if (broken == 0) continue;
        float* w = buffer.getWritePointer (c);
        for (int i = 0; i < n; ++i)
            if (! (std::abs (w[i]) < 1.0e6f)) w[i] = 0.0f;
    }
}

// Ouverture (logo, 3 s) : une seule fois par session. Chaque instance garde un juce::SharedResourcePointer<IntroOnce> ;
// quand la session se ferme, la derniere instance disparait, l'objet aussi, et l'ouverture revient a la session suivante.
struct IntroOnce
{
    bool shown[2] = { false, false };   // [0] PANNER, [1] 8D ROOM (thread des messages seulement)
};

// Taille de la fenetre, gardee avec le projet (0 = taille d'origine)
struct WindowSize
{
    std::atomic<int> w { 0 }, h { 0 };
    void save (juce::XmlElement& xml) const
    {
        if (w.load() <= 0 || h.load() <= 0) return;
        xml.setAttribute ("uiW", w.load());
        xml.setAttribute ("uiH", h.load());
    }
    void load (const juce::XmlElement& xml)
    {
        w.store (xml.getIntAttribute ("uiW", 0));
        h.store (xml.getIntAttribute ("uiH", 0));
    }
};

// Couleurs de secours quand le DAW ne donne pas la couleur de la piste
inline constexpr juce::uint32 kPalette[12] = {
    0xffff8c1a, 0xff33b5ff, 0xffff4d6a, 0xffb266ff, 0xffffd24d, 0xff4dffd2,
    0xffff66d9, 0xff8cff66, 0xff4d8cff, 0xffff9a9a, 0xffc9ff4d, 0xff4dc9ff
};

inline juce::String colourToHex (juce::uint32 argb)
{
    return "#" + juce::Colour (argb).toDisplayString (false).toLowerCase();
}
}  // namespace sawtchui
