#include "PluginProcessor.h"
#include <BinaryData.h>

//==============================================================================
// Parametres (l'ordre compte : les premiers sortent sur les potards d'un Dock / S1 / Mackie)
//   Azimuth   : -180..180 deg, + = DROITE, 0 = devant
//   Elevation : -90..90 deg, + = au-dessus
//   Distance  : 0.25..20 m
//   Room      : None / Studio / Salle / Grande salle
//   Room Mix  : 0..100 % (quantite de piece ajoutee au son direct)
//   Bypass    : plugin neutralise (fondu de 20 ms)
//==============================================================================
juce::AudioProcessorValueTreeState::ParameterLayout SawtchRoomAudioProcessor::createLayout()
{
    using P = juce::AudioParameterFloat;
    juce::AudioProcessorValueTreeState::ParameterLayout layout;

    layout.add (std::make_unique<P> (juce::ParameterID { "azimuth", 1 }, "Azimuth",
                                     juce::NormalisableRange<float> (-180.0f, 180.0f, 0.1f), 0.0f,
                                     juce::AudioParameterFloatAttributes().withLabel (juce::String::fromUTF8 ("\xC2\xB0"))));
    layout.add (std::make_unique<P> (juce::ParameterID { "elevation", 1 }, "Elevation",
                                     juce::NormalisableRange<float> (-90.0f, 90.0f, 0.1f), 0.0f,
                                     juce::AudioParameterFloatAttributes().withLabel (juce::String::fromUTF8 ("\xC2\xB0"))));
    layout.add (std::make_unique<P> (juce::ParameterID { "distance", 1 }, "Distance",
                                     juce::NormalisableRange<float> (0.25f, 20.0f, 0.01f, 0.4f), 1.5f,
                                     juce::AudioParameterFloatAttributes().withLabel ("m")));
    layout.add (std::make_unique<juce::AudioParameterChoice> (juce::ParameterID { "room", 1 }, "Room",
                                                              juce::StringArray { "None", "Studio", "Salle", "Grande salle" }, 1));
    layout.add (std::make_unique<P> (juce::ParameterID { "roomMix", 1 }, "Room Mix",
                                     juce::NormalisableRange<float> (0.0f, 100.0f, 0.1f), 100.0f,
                                     juce::AudioParameterFloatAttributes().withLabel ("%")));
    layout.add (std::make_unique<juce::AudioParameterBool> (juce::ParameterID { "bypass", 1 }, "Bypass", false));

    return layout;
}

SawtchRoomAudioProcessor::SawtchRoomAudioProcessor()
    : AudioProcessor (BusesProperties()
                          .withInput ("Input", juce::AudioChannelSet::stereo(), true)
                          .withOutput ("Output", juce::AudioChannelSet::stereo(), true)),
      apvts (*this, nullptr, "STATE", createLayout())
{
    pAzimuth = apvts.getRawParameterValue ("azimuth");
    pElevation = apvts.getRawParameterValue ("elevation");
    pDistance = apvts.getRawParameterValue ("distance");
    pRoom = apvts.getRawParameterValue ("room");
    pRoomMix = apvts.getRawParameterValue ("roomMix");
    pBypass = apvts.getRawParameterValue ("bypass");

    hrtfOk = hrtfBase.loadFromMemory (BinaryData::hrtf_sadie_d2_48k_bin,
                                      (size_t) BinaryData::hrtf_sadie_d2_48k_binSize);
    jassert (hrtfOk);

    setLatencySamples (sawtch::SpatialEngine::kLatency);
}

SawtchRoomAudioProcessor::~SawtchRoomAudioProcessor()
{
    engine.stop();
}

double SawtchRoomAudioProcessor::getTailLengthSeconds() const
{
    return (pRoom != nullptr && pRoom->load() > 0.5f) ? 3.0 : 0.0;
}

bool SawtchRoomAudioProcessor::isBusesLayoutSupported (const BusesLayout& layouts) const
{
    if (layouts.getMainOutputChannelSet() != juce::AudioChannelSet::stereo())
        return false;

    const auto& in = layouts.getMainInputChannelSet();
    return in == juce::AudioChannelSet::mono() || in == juce::AudioChannelSet::stereo();
}

void SawtchRoomAudioProcessor::prepareToPlay (double sampleRate, int samplesPerBlock)
{
    maxBlock = juce::jmax (1, samplesPerBlock);

    engine.stop();  // le thread de fond utilise hrtfHost : on l'arrete avant de le modifier

    if (hrtfOk)
    {
        hrtfHost = (std::abs (sampleRate - (double) hrtfBase.fs) < 1.0) ? hrtfBase
                                                                       : hrtfBase.resampledTo (sampleRate);
        engine.prepare (&hrtfHost, sampleRate, maxBlock);
    }

    mono.assign ((size_t) maxBlock, 0.0f);
    dryL.assign ((size_t) maxBlock, 0.0f);
    dryR.assign ((size_t) maxBlock, 0.0f);
    outL.assign ((size_t) maxBlock, 0.0f);
    outR.assign ((size_t) maxBlock, 0.0f);

    dryDelayL.prepare (sawtch::SpatialEngine::kLatency);   // le dry est retarde comme le reste
    dryDelayR.prepare (sawtch::SpatialEngine::kLatency);

    wet.reset (sampleRate, 0.02);
    wet.setCurrentAndTargetValue (pBypass->load() > 0.5f ? 0.0f : 1.0f);

    setLatencySamples (sawtch::SpatialEngine::kLatency);
}

void SawtchRoomAudioProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&)
{
    juce::ScopedNoDenormals noDenormals;

    const int n = buffer.getNumSamples();
    const int numIn = getTotalNumInputChannels();

    if (buffer.getNumChannels() < 2)
        return;

    if (! hrtfOk)  // securite : sans HRTF on laisse passer le son
    {
        if (numIn == 1)
            buffer.copyFrom (1, 0, buffer, 0, 0, n);
        return;
    }

    // IMPORTANT : l'interface utilise + = droite ; la HRTF (SOFA) utilise + = gauche -> on inverse le signe.
    engine.setParams (-pAzimuth->load(), pElevation->load(), pDistance->load(),
                      (int) std::lround (pRoom->load()), pRoomMix->load() * 0.01f);
    wet.setTargetValue (pBypass->load() > 0.5f ? 0.0f : 1.0f);

    for (int start = 0; start < n; start += maxBlock)
    {
        const int m = juce::jmin (maxBlock, n - start);
        float* chL = buffer.getWritePointer (0) + start;
        float* chR = buffer.getWritePointer (1) + start;

        for (int i = 0; i < m; ++i)
        {
            const float l = chL[i];
            const float r = (numIn > 1) ? chR[i] : chL[i];
            mono[(size_t) i] = 0.5f * (l + r);
            dryL[(size_t) i] = dryDelayL.process (l);
            dryR[(size_t) i] = dryDelayR.process (r);
        }

        engine.process (mono.data(), outL.data(), outR.data(), m);

        for (int i = 0; i < m; ++i)
        {
            const float w = wet.getNextValue();
            chL[i] = w * outL[(size_t) i] + (1.0f - w) * dryL[(size_t) i];
            chR[i] = w * outR[(size_t) i] + (1.0f - w) * dryR[(size_t) i];
        }
    }
}

juce::AudioProcessorEditor* SawtchRoomAudioProcessor::createEditor()
{
    // v0.2 : interface generique (potards automatiques). L'interface 3D arrive plus tard.
    return new juce::GenericAudioProcessorEditor (*this);
}

void SawtchRoomAudioProcessor::getStateInformation (juce::MemoryBlock& destData)
{
    auto state = apvts.copyState();
    if (auto xml = state.createXml())
        copyXmlToBinary (*xml, destData);
}

void SawtchRoomAudioProcessor::setStateInformation (const void* data, int sizeInBytes)
{
    if (auto xml = getXmlFromBinary (data, sizeInBytes))
        if (xml->hasTagName (apvts.state.getType()))
            apvts.replaceState (juce::ValueTree::fromXml (*xml));
}

// Point d'entree du plugin
juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter()
{
    return new SawtchRoomAudioProcessor();
}
