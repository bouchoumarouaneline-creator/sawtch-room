#pragma once

#include <juce_audio_processors/juce_audio_processors.h>
#include <atomic>
#include <vector>

#include "SpatialEngine.h"

class SawtchRoomAudioProcessor : public juce::AudioProcessor
{
public:
    SawtchRoomAudioProcessor();
    ~SawtchRoomAudioProcessor() override;

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override {}
    bool isBusesLayoutSupported (const BusesLayout& layouts) const override;
    void processBlock (juce::AudioBuffer<float>&, juce::MidiBuffer&) override;

    juce::AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override { return true; }

    const juce::String getName() const override { return "SAWTCH ROOM"; }
    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return false; }
    bool isMidiEffect() const override { return false; }
    double getTailLengthSeconds() const override;

    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram (int) override {}
    const juce::String getProgramName (int) override { return {}; }
    void changeProgramName (int, const juce::String&) override {}

    void getStateInformation (juce::MemoryBlock& destData) override;
    void setStateInformation (const void* data, int sizeInBytes) override;

    juce::AudioProcessorValueTreeState apvts;

private:
    static juce::AudioProcessorValueTreeState::ParameterLayout createLayout();

    std::atomic<float>* pAzimuth = nullptr;
    std::atomic<float>* pElevation = nullptr;
    std::atomic<float>* pDistance = nullptr;
    std::atomic<float>* pRoom = nullptr;
    std::atomic<float>* pRoomMix = nullptr;
    std::atomic<float>* pBypass = nullptr;

    sawtch::HrtfSet hrtfBase, hrtfHost;
    sawtch::SpatialEngine engine;
    sawtch::Delay dryDelayL, dryDelayR;
    bool hrtfOk = false;

    int maxBlock = 512;
    std::vector<float> mono, dryL, dryR, outL, outR;
    juce::SmoothedValue<float> wet;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (SawtchRoomAudioProcessor)
};
