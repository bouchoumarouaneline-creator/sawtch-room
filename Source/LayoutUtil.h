// SAWTCH ROOM - lien entre les layouts JUCE (AudioChannelSet) et le moteur multicanal (BedCore.h)
#pragma once

#include <juce_audio_processors/juce_audio_processors.h>
#include <vector>

#include "BedCore.h"

namespace sawtchlay
{

// vrai pour un bed/layout haut-parleurs gere : 5.1, 7.1, 7.0.2, 7.1.2, 7.0.4, 7.1.4 (pas d'ambisonique, pas de canaux "discrets")
inline bool isBed (const juce::AudioChannelSet& s)
{
    const int n = s.size();
    return (n == 6 || (n >= 8 && n <= 12)) && s.getAmbisonicOrder() < 0 && ! s.isDiscreteLayout();
}

// angle de chaque canal (convention SOFA : + = gauche). Type inconnu -> position du layout standard de meme taille.
inline std::vector<sawtch::SpeakerDef> speakersFor (const juce::AudioChannelSet& s)
{
    using CT = juce::AudioChannelSet;
    std::vector<sawtch::SpeakerDef> v;
    const auto fallback = sawtch::presetLayout (s.size());
    for (int i = 0; i < s.size(); ++i)
    {
        sawtch::SpeakerDef d;
        bool known = true;
        switch (s.getTypeOfChannel (i))
        {
            case CT::left:               d = { 30, 0, false }; break;
            case CT::right:              d = { -30, 0, false }; break;
            case CT::centre:             d = { 0, 0, false }; break;
            case CT::LFE:
            case CT::LFE2:               d = { 0, 0, true }; break;
            case CT::leftSurround:       d = { 110, 0, false }; break;
            case CT::rightSurround:      d = { -110, 0, false }; break;
            case CT::leftSurroundSide:   d = { 90, 0, false }; break;
            case CT::rightSurroundSide:  d = { -90, 0, false }; break;
            case CT::leftSurroundRear:   d = { 135, 0, false }; break;
            case CT::rightSurroundRear:  d = { -135, 0, false }; break;
            case CT::topFrontLeft:       d = { 45, 45, false }; break;
            case CT::topFrontRight:      d = { -45, 45, false }; break;
            case CT::topRearLeft:        d = { 135, 45, false }; break;
            case CT::topRearRight:       d = { -135, 45, false }; break;
            case CT::topSideLeft:        d = { 90, 45, false }; break;
            case CT::topSideRight:       d = { -90, 45, false }; break;
            default: known = false; break;
        }
        if (! known)
            d = ((size_t) i < fallback.size()) ? fallback[(size_t) i] : sawtch::SpeakerDef {};
        v.push_back (d);
    }
    return v;
}

// nom court du format pour l'interface : "Mono", "Stereo", "5.1", "7.1", "7.1.4"...
inline juce::String formatName (const juce::AudioChannelSet& s)
{
    if (s.size() == 1) return "Mono";
    if (s.size() == 2) return "Stereo";
    int flat = 0, lfe = 0, top = 0;
    for (auto& d : speakersFor (s))
        ++(d.lfe ? lfe : (d.el > 30.0f ? top : flat));
    return juce::String (flat) + "." + juce::String (lfe) + (top > 0 ? "." + juce::String (top) : juce::String());
}
}  // namespace sawtchlay
