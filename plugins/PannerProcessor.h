// SAWTCH PANNER : 1 instance par piste. Rend la piste en binaural (HRTF) + salle, et publie sa position
// (nom, couleur de la piste du DAW, mono/stereo, azimut, elevation, distance, niveaux) pour SAWTCH 8D ROOM.
#pragma once

#include <juce_audio_processors/juce_audio_processors.h>
#include <atomic>
#include <vector>

#include "BedCore.h"
#include "BedMotion.h"
#include "ChannelInfo.h"
#include "HrtfBank.h"
#include "LayoutUtil.h"
#include "LfeSend.h"
#include "PluginCommon.h"
#include "SharedRegistry.h"
#include "SpatialEngine.h"
#include "SpeakerRoom.h"
#include "WebEditor.h"

class SawtchPannerProcessor : public juce::AudioProcessor,
                              private juce::Timer
{
public:
    SawtchPannerProcessor();
    ~SawtchPannerProcessor() override;

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override {}
    bool isBusesLayoutSupported (const BusesLayout& layouts) const override;
    void processBlock (juce::AudioBuffer<float>&, juce::MidiBuffer&) override;

    juce::AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override { return true; }

    const juce::String getName() const override { return "SAWTCH PANNER"; }
    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return false; }
    bool isMidiEffect() const override { return false; }
    double getTailLengthSeconds() const override;

    // le bouton Bypass du DAW commande le parametre "bypass" (latence gardee, fondu sans clic)
    juce::AudioProcessorParameter* getBypassParameter() const override { return apvts.getParameter ("bypass"); }

    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram (int) override {}
    const juce::String getProgramName (int) override { return {}; }
    void changeProgramName (int, const juce::String&) override {}

    void getStateInformation (juce::MemoryBlock& destData) override;
    void setStateInformation (const void* data, int sizeInBytes) override;

    // nom et couleur de la piste donnes par le DAW (Nuendo/Cubase : oui)
    void updateTrackProperties (const TrackProperties& properties) override;

    // VST3 : place du plugin, numero et identifiant de la voie
    juce::VST3ClientExtensions* getVST3ClientExtensions() override { return &channelListener; }

    juce::AudioProcessorValueTreeState apvts;

#if defined (SAWTCH_HAS_WEBUI)
    void pushToUi (juce::WebBrowserComponent& web);
#endif

private:
    static juce::AudioProcessorValueTreeState::ParameterLayout createLayout();
    void timerCallback() override;
    void publishNow (float level, float roomLevel);

    std::atomic<float>* pAz = nullptr;
    std::atomic<float>* pEl = nullptr;
    std::atomic<float>* pDist = nullptr;
    std::atomic<float>* pMix = nullptr;
    std::atomic<float>* pWidth = nullptr;
    std::atomic<float>* pLength = nullptr;
    std::atomic<float>* pHeight = nullptr;
    std::atomic<float>* pAbs = nullptr;
    std::atomic<float>* pBypass = nullptr;
    std::atomic<float>* pBedMode = nullptr;
    std::atomic<float>* pBedAz = nullptr;
    std::atomic<float>* pBedEl = nullptr;
    std::atomic<float>* pBedDist = nullptr;
    std::atomic<float>* pBedMix = nullptr;
    std::atomic<float>* pRoomOnly = nullptr;
    std::atomic<float>* pLfe = nullptr;

    // Timbre au casque : 1 = naturel (celui du mix), 0 = HRTF d'origine. Garde dans le projet ("tone") : un projet d'avant garde son son.
    sawtch::HrtfPtr hrtf;
    std::atomic<bool> toneDip { false };        // le son descend a zero avant le changement de HRTF (pas de clic)
    juce::SmoothedValue<float> toneFade { 1.0f };
    std::atomic<int> toneHold { 0 };            // echantillons de silence apres le changement : les nouvelles HRTF se remplissent
    juce::CriticalSection prepareLock;
    bool toneInUse = true, prepared = false;
    std::atomic<bool> toneWanted { true };      // copie de "tone", lisible par tous les threads
    void readTone() { toneWanted.store ((int) apvts.state.getProperty ("tone", 0) > 0); }
    bool wantedTone() const { return toneWanted.load(); }
    void followTone (bool now);
    void render (juce::AudioBuffer<float>& buffer);
    sawtch::SpatialEngine engine;
    sawtch::Delay dryDelayL, dryDelayR;
    bool hrtfOk = false;

    // multicanal : objet -> haut-parleurs (VBAP) quand la piste est 5.1/7.1/7.1.4 ;
    // bed en entree et sortie stereo : L/R = l'objet (binaural), les autres canaux = haut-parleurs virtuels fixes
    void processSpeakers (juce::AudioBuffer<float>& buffer);
    void processBinaural (juce::AudioBuffer<float>& buffer, bool withBed);

    // mode BED (seulement si l'entree est un bed) : tout le bed bouge, voir BedMotion.h.
    // L'objet continue de tourner en silence : le retour au mode OBJECT est un simple fondu.
    bool hasBedInput() const { return getTotalNumInputChannels() > 2; }
    // mode ROOM (voie FX / groupe multicanal) : moteur du bed, mais on ne sort que la salle
    bool roomOnlyOn() const { return hasBedInput() && pRoomOnly->load() > 0.5f; }
    bool bedModeOn() const { return hasBedInput() && (pBedMode->load() > 0.5f || pRoomOnly->load() > 0.5f); }
    void processModes (juce::AudioBuffer<float>& buffer);

    // le DAW donne un format en entree et un autre en sortie (panner de voie : piste 5.1 vers un bus 7.1.4)
    bool isAdapting() const { return hasBedInput() && getTotalNumOutputChannels() > 2 && getChannelLayoutOfBus (true, 0) != getChannelLayoutOfBus (false, 0); }
    void convertBed (juce::AudioBuffer<float>& buffer);   // reglages neutres, sans moteur (sans licence)
    sawtch::BedMap bedMap;                 // pour les canaux que le mode OBJECT ne bouge pas
    bool adapting = false;
    std::atomic<bool> outHasTop { false };
    int lfeInCh = -1;                      // canal LFE de l'entree (-1 : aucun)
    // place de Ls/Rs quand un 5.1 va vers un bus avec cotes et arriere : 1 = 110 deg ; 0 = arriere (projet d'avant). "bedLaw" dans le projet.
    std::atomic<int> bedLaw { 1 };
    int bedLawInUse = 1;
    void readBedLaw() { bedLaw.store ((int) apvts.state.getProperty ("bedLaw", 0)); }
    // envoi LFE : actif si la sortie a un canal LFE, hors bypass et hors mode ROOM
    void processMultichannel (juce::AudioBuffer<float>& buffer);
    float lfeAmount() const { return lfeOut >= 0 && pBypass->load() < 0.5f && ! roomOnlyOn() ? pLfe->load() * 0.01f : 0.0f; }
    std::atomic<int> lfeOut { -1 };        // canal LFE de la sortie (-1 : aucun)
    sawtch::LfeSend lfeSend;
    juce::SmoothedValue<float> lfeGain;
    std::vector<float> lfeBuf;
    bool lfeRunning = false;
    void processBedMode (juce::AudioBuffer<float>& buffer);
    void finishMeters (int numSamples);
    void passDry (juce::AudioBuffer<float>& buffer);
    sawtch::BedMotion bedMotion;
    juce::SmoothedValue<float> modeMix;   // 0 = OBJECT .. 1 = BED
    juce::AudioBuffer<float> modeCopy;
    bool bedRunning = false, fixedBedIdle = false;
    struct { double in = 0, left = 0, right = 0, room = 0; } sums;
    sawtch::SpatialEngine::RoomSpec currentRoom (const sawtch::MasterInfo& master) const;
    sawtch::SpeakerRoom speakerRoom;
    sawtch::Delay bedDelayL, bedDelayR;
    float airCut = 20000.0f, airL = 0.0f, airR = 0.0f;
    sawtch::VbapRenderer vbap;
    sawtch::BedBinaural bedBinaural;
    int speakerChannels = 0, bedChannels = 0;
    float curGA[16] = {}, curGB[16] = {}, tgtGA[16] = {}, tgtGB[16] = {};
    bool gainsInit = false;
    std::vector<float> bedL, bedR, bedZero, roomIn, restBuf;

    int maxBlock = 512;
    double sampleRateHz = 48000.0;
    std::vector<float> inL, inR, dryL, dryR, outL, outR;
    // version de la loi de distance (DistanceLaw), gardee dans le projet : un projet d'avant garde son son
    static constexpr int kDistanceLaw = sawtch::DistanceLaw::kLatest;
    std::atomic<int> distLaw { kDistanceLaw };
    void readDistanceLaw() { distLaw.store ((int) apvts.state.getProperty ("distLaw", 1)); }
    juce::SmoothedValue<float> srcGain;
    juce::SmoothedValue<float> wet, stW, stPan, stGain;   // stW : 0 binaural .. 1 stereo (mixdown simple)

    // registre partage
    sawtch::Registry registry;
    std::uint64_t regId = 0;
    std::atomic<int> slot { -1 };
    // bed (5.1/7.1/7.1.4) en mode BED : un objet par canal dans le registre (canal 0 = slot principal)
    // Places prises et rendues par updateBedSlots (jamais par le thread audio), sous trackLock.
    static constexpr int kKeepFree = 32;   // un bed ne s'affiche en detail que s'il reste au moins ces places aux autres pistes
    static constexpr int kTooFew = 12;     // en dessous (8D ROOM affiche 118 objets au plus), il redevient un seul objet
    std::atomic<int> bedSlot[16];          // valides seulement si bedPublished > 0
    std::atomic<int> bedPublished { 0 };
    int bedCount = 0;                      // canaux du bed ouvert par le DAW (0 = mono / stereo)
    juce::AudioChannelSet bedSet;
    float bedLv[16] = { 0 };
    sawtch::SpeakerDef bedSpk[16];
    juce::String bedLabel[16];
    void setBedLayout (const juce::AudioChannelSet& set);
    void updateBedSlots();
    void releaseBedSlots();
    void nameBedSlots();
    void publishBed (int count, float roomLevel);
    juce::CriticalSection trackLock;
    void setChannelInfo (const sawtchui::ChannelInfo& info);
    sawtchui::ChannelInfo channelInfo;     // sous trackLock
    std::atomic<std::uint32_t> channelOrder { 0 };
    juce::SharedResourcePointer<sawtchui::ChannelUse> channelUse;
    juce::String trackName;
    juce::uint32 trackColour = 0xff8b88ffu;
    std::atomic<std::int64_t> lastAudioMs { 0 };

    // niveaux (0..1 apres toMeter) lus par l'interface
    float sIn = 0.0f, sOutL = 0.0f, sOutR = 0.0f, sRoom = 0.0f;
    std::atomic<float> inMeter { 0.0f }, outMeterL { 0.0f }, outMeterR { 0.0f }, roomMeter { 0.0f };

    sawtchui::WindowSize uiSize;   // gardee dans le projet
    juce::SharedResourcePointer<sawtchui::IntroOnce> introOnce;   // garde en vie tant que la session est ouverte
    juce::String lastTrackKey, lastMasterKey;
    int uiTick = 0;

    sawtchui::ChannelListener channelListener { [this] (const sawtchui::ChannelInfo& i) { setChannelInfo (i); } };   // en dernier : detruit en premier

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (SawtchPannerProcessor)
};
