// SAWTCH 8D ROOM : 1 instance sur le bus master. Voit TOUTES les pistes (via SAWTCH PANNER), affiche la salle 3D,
// "Objects & Bed" (128 canaux), la correction casque et tous les reglages. Publie la salle commune aux Panners.
#pragma once

#include <juce_audio_processors/juce_audio_processors.h>
#include <atomic>

#include "PluginCommon.h"
#include "BedCore.h"
#include "BedMotion.h"
#include "HeadphoneEQ.h"
#include "HrtfBank.h"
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
    double getTailLengthSeconds() const override { return bedChannels > 0 && pRoomMix->load() > 0.0f ? 3.0 : 0.0; }

    // le bouton Bypass du DAW commande le parametre "bypass" (latence gardee, fondu sans clic)
    juce::AudioProcessorParameter* getBypassParameter() const override { return apvts.getParameter ("bypass"); }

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
    void publishRoom (bool force);
    void processBed (juce::AudioBuffer<float>& buffer, int n);
    void headphoneStage (float* l, float* r, int n);   // crossfeed + correction casque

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
    std::atomic<float>* pSpeakers = nullptr;
    std::atomic<float>* pRoomMix = nullptr;
    std::atomic<float>* pRoomCentre = nullptr;
    std::atomic<float>* pRoomCeiling = nullptr;

    // Crossfeed (mode Stereo + Monitor uniquement) : une partie de chaque canal passe, filtree et retardee, dans l'autre oreille
    std::vector<float> xfBufL, xfBufR;
    int xfLen = 12, xfPos = 0;
    float xfLpL = 0.0f, xfLpR = 0.0f, xfCoef = 0.1f;
    juce::SmoothedValue<float> xfGain;

    // Entree "bed" multicanal (5.1 / 7.1 / 7.1.2 / 7.1.4) : chaque canal = haut-parleur virtuel (HRTF) -> stereo
    // timbre au casque, comme SAWTCH PANNER : "tone" dans le projet, 1 = naturel, 0 ou absent = HRTF d'origine
    sawtch::HrtfPtr hrtf;
    sawtch::BedBinaural bed;
    std::atomic<bool> toneDip { false };
    juce::SmoothedValue<float> toneFade { 1.0f };
    std::atomic<int> toneHold { 0 };            // echantillons de silence apres le changement : les nouvelles HRTF se remplissent
    juce::CriticalSection prepareLock;
    bool toneInUse = true;
    std::atomic<bool> toneWanted { true };      // copie de "tone", lisible par tous les threads
    void readTone() { toneWanted.store ((int) apvts.state.getProperty ("tone", 0) > 0); }
    bool wantedTone() const { return toneWanted.load(); }
    void followTone (bool now);
    bool hrtfOk = false;
    int bedChannels = 0, maxBlock = 512;
    std::vector<float> bedL, bedR;
    std::vector<float> foldL, foldR;
    int binWarm = 0;           // echantillons a rendre en silence avant le fondu (les HRTF se remplissent)
    bool binRunning = true;
    float binMix = 1.0f;       // 1 = binaural, 0 = stereo classique ; fondu de 30 ms
    std::vector<float> bedPanL, bedPanR;   // gains du mixdown stereo classique (par canal)

    // Salle sur tout le mix multicanal, avant le casque ou les haut-parleurs (0 % = le mix passe tel quel)
    sawtch::BedMotion mixRoom;

    // Sortie haut-parleurs : meme format en sortie qu'en entree, tous les canaux passent tels quels
    bool sameOut = false;      // l'hote a ouvert une sortie multicanal identique a l'entree
    bool phonesIdle = true;    // le rendu casque est arrete (a remettre a zero avant de repartir)
    float spkMix = 0.0f;       // 0 = casque (L/R), 1 = haut-parleurs ; fondu de 30 ms

    sawtch::Registry registry;
    std::uint32_t masterId = 0;
    sawtch::MasterInfo lastInfo;   // thread message : detecte un reglage touche par l'utilisateur
    double sampleRateHz = 48000.0;
    static constexpr int kMaxOut = 16;
    float meterHold[kMaxOut] = {};
    std::atomic<float> meters[kMaxOut] = {};   // un vu-metre par canal de sortie
    std::atomic<int> meterCount { 2 };
    std::atomic<std::int64_t> lastAudioMs { 0 };

    sawtch::StereoEq eq;
    sawtch::EqCoeffChannel eqChannel;
    sawtch::EqCoeffs eqTmp;
    std::uint32_t eqSeq = 0;
    juce::CriticalSection presetLock;
    std::vector<sawtch::EqPreset> presets;
    juce::StringArray presetNames;
    juce::String presetFiles;      // noms + dates : on ne relit les fichiers que s'ils ont change
    juce::String wantedPreset;     // casque choisi dans le projet : suivi par son nom, pas par son numero
    void followPreset();
    sawtchui::WindowSize uiSize;   // gardee dans le projet
    juce::SharedResourcePointer<sawtchui::IntroOnce> introOnce;   // garde en vie tant que la session est ouverte
    bool scanned = false;
    int presetsVersion = 0, lastHpVersion = -1, scanTick = 0, uiTick = 0;
    juce::File presetDir;
    juce::String lastEqKey;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (SawtchMasterProcessor)
};
