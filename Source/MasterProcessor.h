// SAWTCH 8D ROOM : 1 instance sur le bus master. Voit TOUTES les pistes (via SAWTCH PANNER), affiche la salle 3D,
// "Objects & Bed" (128 canaux), la correction casque et tous les reglages. Publie la salle commune aux Panners.
#pragma once

#include <juce_audio_processors/juce_audio_processors.h>
#include <atomic>

#include "PluginCommon.h"
#include "BedCore.h"
#include "HeadphoneEQ.h"
#include "LayoutUtil.h"
#include "SharedRegistry.h"
#include "WebEditor.h"

class SawtchMasterProcessor : public juce::AudioProcessor,
                              private juce::Timer
{
public:
    SawtchMasterProcessor();
    ~SawtchMasterProcessor() override;

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override {}
    bool isBusesLayoutSupported (const BusesLayout& layouts) const override;
    void processBlock (juce::AudioBuffer<float>&, juce::MidiBuffer&) override;

    juce::AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override { return true; }

    const juce::String getName() const override { return "SAWTCH 8D ROOM"; }
    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return false; }
    bool isMidiEffect() const override { return false; }
    double getTailLengthSeconds() const override { return 0.0; }

    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram (int) override {}
    const juce::String getProgramName (int) override { return {}; }
    void changeProgramName (int, const juce::String&) override {}

    void getStateInformation (juce::MemoryBlock& destData) override;
    void setStateInformation (const void* data, int sizeInBytes) override;

    juce::AudioProcessorValueTreeState apvts;

#if defined (SAWTCH_HAS_WEBUI)
    void pushToUi (juce::WebBrowserComponent& web);
#endif

private:
    static juce::AudioProcessorValueTreeState::ParameterLayout createLayout();
    void timerCallback() override;
    sawtch::MasterInfo currentInfo() const;
    void scanPresets();
    void updateEq();

    std::atomic<float>* pWidth = nullptr;
    std::atomic<float>* pLength = nullptr;
    std::atomic<float>* pHeight = nullptr;
    std::atomic<float>* pAbs = nullptr;
    std::atomic<float>* pBypass = nullptr;
    std::atomic<float>* pOutMode = nullptr;
    std::atomic<float>* pMonMode = nullptr;
    std::atomic<float>* pCorrection = nullptr;
    std::atomic<float>* pHpIndex = nullptr;
    std::atomic<float>* pXfeed = nullptr;

    // Crossfeed (mode Stereo + Monitor uniquement) : une partie de chaque canal passe, filtree et retardee, dans l'autre oreille
    std::vector<float> xfBufL, xfBufR;
    int xfLen = 12, xfPos = 0;
    float xfLpL = 0.0f, xfLpR = 0.0f, xfCoef = 0.1f;
    juce::SmoothedValue<float> xfGain;

    // Entree "bed" multicanal (5.1 / 7.1 / 7.1.2 / 7.1.4) : chaque canal = haut-parleur virtuel (HRTF) -> stereo
    sawtch::HrtfSet hrtfBase, hrtfHost;
    sawtch::BedBinaural bed;
    bool hrtfOk = false;
    int bedChannels = 0, maxBlock = 512;
    std::vector<float> bedL, bedR;
    std::vector<float> bedPanL, bedPanR;   // gains du mixdown stereo classique (par canal)

    sawtch::Registry registry;
    double sampleRateHz = 48000.0;
    float sL = 0.0f, sR = 0.0f;
    std::atomic<float> meterL { 0.0f }, meterR { 0.0f };
    std::atomic<std::int64_t> lastAudioMs { 0 };

    sawtch::StereoEq eq;
    sawtch::EqCoeffChannel eqChannel;
    sawtch::EqCoeffs eqTmp;
    std::uint32_t eqSeq = 0;
    juce::CriticalSection presetLock;
    std::vector<sawtch::EqPreset> presets;
    juce::StringArray presetNames;
    int presetsVersion = 0, lastHpVersion = -1, scanTick = 0, uiTick = 0;
    juce::File presetDir;
    juce::String lastEqKey;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (SawtchMasterProcessor)
};
