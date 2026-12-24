// SAWTCH ROOM - lien entre les layouts JUCE (AudioChannelSet) et le moteur multicanal (BedCore.h)
#pragma once

#include <juce_audio_processors/juce_audio_processors.h>
#include <vector>

#include "BedCore.h"

namespace sawtchlay
{

// direction de chaque type de canal (convention SOFA : + = gauche) ; faux si le type n'a pas de place connue
inline bool speakerFor (juce::AudioChannelSet::ChannelType type, sawtch::SpeakerDef& d)
{
    using CT = juce::AudioChannelSet;
    switch (type)
    {
        case CT::left:               d = { 30, 0, false }; return true;
        case CT::right:              d = { -30, 0, false }; return true;
        case CT::centre:             d = { 0, 0, false }; return true;
        case CT::LFE:
        case CT::LFE2:               d = { 0, 0, true }; return true;
        case CT::leftCentre:         d = { 15, 0, false }; return true;
        case CT::rightCentre:        d = { -15, 0, false }; return true;
        case CT::wideLeft:           d = { 60, 0, false }; return true;
        case CT::wideRight:          d = { -60, 0, false }; return true;
        case CT::leftSurround:       d = { 110, 0, false }; return true;
        case CT::rightSurround:      d = { -110, 0, false }; return true;
        case CT::leftSurroundSide:   d = { 90, 0, false }; return true;
        case CT::rightSurroundSide:  d = { -90, 0, false }; return true;
        case CT::leftSurroundRear:   d = { 135, 0, false }; return true;
        case CT::rightSurroundRear:  d = { -135, 0, false }; return true;
        case CT::centreSurround:     d = { 180, 0, false }; return true;
        case CT::topFrontLeft:       d = { 45, 45, false }; return true;
        case CT::topFrontCentre:     d = { 0, 45, false }; return true;
        case CT::topFrontRight:      d = { -45, 45, false }; return true;
        case CT::topSideLeft:        d = { 90, 45, false }; return true;
        case CT::topMiddle:          d = { 0, 90, false }; return true;
        case CT::topSideRight:       d = { -90, 45, false }; return true;
        case CT::topRearLeft:        d = { 135, 45, false }; return true;
        case CT::topRearCentre:      d = { 180, 45, false }; return true;
        case CT::topRearRight:       d = { -135, 45, false }; return true;
        default: return false;
    }
}

// vrai pour tout format haut-parleurs de 3 a 16 canaux : LCR, quadri, 5.0, 5.1, 7.1.4, 9.1.6...
// (pas d'ambisonique ni de canaux "discrets" : leurs canaux ne sont pas des haut-parleurs)
inline bool isBed (const juce::AudioChannelSet& s)
{
    if (s.size() < 3 || s.size() > 16 || s.getAmbisonicOrder() >= 0 || s.isDiscreteLayout())
        return false;
    sawtch::SpeakerDef d;
    for (int i = 0; i < s.size(); ++i)
        if (! speakerFor (s.getTypeOfChannel (i), d))
            return false;
    return true;
}

inline std::vector<sawtch::SpeakerDef> speakersFor (const juce::AudioChannelSet& s)
{
    std::vector<sawtch::SpeakerDef> v ((size_t) s.size());
    for (int i = 0; i < s.size(); ++i)
        speakerFor (s.getTypeOfChannel (i), v[(size_t) i]);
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
