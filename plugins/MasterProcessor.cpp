#include "MasterProcessor.h"
#include <HrtfData.h>

juce::AudioProcessorValueTreeState::ParameterLayout SawtchMasterProcessor::createLayout()
{
    juce::AudioProcessorValueTreeState::ParameterLayout layout;
    sawtchui::addFloatParams (layout, sawtchui::kRoomParams, 4);
    layout.add (std::make_unique<juce::AudioParameterBool> (juce::ParameterID { "bypass", 1 }, "Bypass", false));
    layout.add (std::make_unique<juce::AudioParameterBool> (juce::ParameterID { "correction", 1 }, "Headphone Correction", true));
    layout.add (std::make_unique<juce::AudioParameterChoice> (juce::ParameterID { "outputMode", 1 }, "Output Mode",
                                                              juce::StringArray { "Binaural", "Stereo" }, 0));
    layout.add (std::make_unique<juce::AudioParameterChoice> (juce::ParameterID { "monitorMode", 1 }, "Monitor Mode",
                                                              juce::StringArray { "Monitor", "Print" }, 0));
    layout.add (std::make_unique<juce::AudioParameterChoice> (juce::ParameterID { "crossfeed", 1 }, "Crossfeed",
                                                              juce::StringArray { "Off", "Light", "Medium" }, 0));
    layout.add (std::make_unique<juce::AudioParameterInt> (juce::ParameterID { "hpIndex", 1 }, "Headphone Preset", 0, 63, 0));
    // piste multicanal : sortie sur tous les haut-parleurs (meme format) au lieu du casque
    layout.add (std::make_unique<juce::AudioParameterBool> (juce::ParameterID { "speakers", 2 }, "Speakers Output", false));
    sawtchui::addFloatParams (layout, &sawtchui::kMasterRoomParam, 1, 2);
    layout.add (std::make_unique<juce::AudioParameterBool> (juce::ParameterID { "roomCentre", 2 }, "Room In Centre", true));
    layout.add (std::make_unique<juce::AudioParameterBool> (juce::ParameterID { "roomCeiling", 2 }, "Room In Ceiling", true));
    return layout;
}

SawtchMasterProcessor::SawtchMasterProcessor()
    : AudioProcessor (BusesProperties()
                          .withInput ("Input", juce::AudioChannelSet::stereo(), true)
                          .withOutput ("Output", juce::AudioChannelSet::stereo(), true)),
      apvts (*this, nullptr, "STATE", createLayout())
{
    pWidth = apvts.getRawParameterValue ("width");
    pLength = apvts.getRawParameterValue ("length");
    pHeight = apvts.getRawParameterValue ("height");
    pAbs = apvts.getRawParameterValue ("absorption");
    pBypass = apvts.getRawParameterValue ("bypass");
    pOutMode = apvts.getRawParameterValue ("outputMode");
    pMonMode = apvts.getRawParameterValue ("monitorMode");
    pCorrection = apvts.getRawParameterValue ("correction");
    pHpIndex = apvts.getRawParameterValue ("hpIndex");
    pXfeed = apvts.getRawParameterValue ("crossfeed");
    pSpeakers = apvts.getRawParameterValue ("speakers");
    pRoomMix = apvts.getRawParameterValue ("masterRoom");
    pRoomCentre = apvts.getRawParameterValue ("roomCentre");
    pRoomCeiling = apvts.getRawParameterValue ("roomCeiling");
    presetDir = juce::File::getSpecialLocation (juce::File::userApplicationDataDirectory).getChildFile ("SAWTCH").getChildFile ("headphones");
    presetDir.createDirectory();
    scanPresets();
    hrtf = sawtch::HrtfBank::get (HrtfData::hrtf_sadie_d2_48k_bin, (size_t) HrtfData::hrtf_sadie_d2_48k_binSize, 48000.0, true);
    hrtfOk = hrtf != nullptr;
    apvts.state.setProperty ("tone", 1, nullptr);
    masterId = (std::uint32_t) sawtch::Registry::makeId() | 1u;
    lastInfo = currentInfo();
    publishRoom (false);
    startTimerHz (10);
}

SawtchMasterProcessor::~SawtchMasterProcessor()
{
    stopTimer();
    registry.releaseMaster (masterId);
}

// plusieurs 8D ROOM dans le projet : un seul publie sa salle, le dernier que l'utilisateur a regle
void SawtchMasterProcessor::publishRoom (bool force)
{
    if (registry.leadMaster (masterId, force))
        registry.publishMaster (currentInfo());
}

bool SawtchMasterProcessor::isBusesLayoutSupported (const BusesLayout& layouts) const
{
    // stereo -> stereo ; bed multicanal -> stereo (casque), ou -> meme format (casque sur L/R, ou tous les haut-parleurs)
    const auto in = layouts.getMainInputChannelSet(), out = layouts.getMainOutputChannelSet();
    const auto stereo = juce::AudioChannelSet::stereo();
    return (in == stereo && out == stereo) || (sawtchlay::isBed (in) && (out == stereo || out == in));
}

sawtch::MasterInfo SawtchMasterProcessor::currentInfo() const
{
    sawtch::MasterInfo m;
    m.width = pWidth->load();
    m.length = pLength->load();
    m.height = pHeight->load();
    m.absorption = pAbs->load();
    m.roomMix = 1.0f;
    m.outputMode = (int) std::lround (pOutMode->load());
    m.monitorMode = (int) std::lround (pMonMode->load());
    m.bypass = pBypass->load() > 0.5f;
    return m;
}

void SawtchMasterProcessor::prepareToPlay (double sampleRate, int samplesPerBlock)
{
    const juce::ScopedLock prepareGuard (prepareLock);
    sawtchlic::License::get().reloadIfInvalid();
    toneDip.store (false);
    toneFade.reset (sampleRate, 0.03);
    toneFade.setCurrentAndTargetValue (1.0f);
    toneHold.store (0);
    sampleRateHz = sampleRate;
    maxBlock = juce::jmax (1, samplesPerBlock);
    bedChannels = 0;
    if (getTotalNumInputChannels() > 2 && hrtfOk)
    {
        const auto set = getChannelLayoutOfBus (true, 0);
        const auto spk = sawtchlay::speakersFor (set);
        toneInUse = wantedTone();
        if (auto set = sawtch::HrtfBank::get (HrtfData::hrtf_sadie_d2_48k_bin, (size_t) HrtfData::hrtf_sadie_d2_48k_binSize, sampleRate, toneInUse))
            hrtf = set;
        bed.prepare (hrtf.get(), sampleRate, maxBlock, spk);
        mixRoom.prepare (spk, nullptr, sampleRate, maxBlock, 0);
        bedL.assign ((size_t) maxBlock, 0.0f);
        bedR.assign ((size_t) maxBlock, 0.0f);
        foldL.assign ((size_t) maxBlock, 0.0f);
        foldR.assign ((size_t) maxBlock, 0.0f);
        bedPanL.assign (spk.size(), 0.0f);
        bedPanR.assign (spk.size(), 0.0f);
        for (size_t c = 0; c < spk.size(); ++c)   // mixdown stereo classique : puissance constante selon l'azimut (+ = gauche)
        {
            if (spk[c].lfe) { bedPanL[c] = bedPanR[c] = 0.5f; continue; }
            const float p = -std::sin (juce::degreesToRadians (spk[c].az));   // + = droite
            const float th = (p + 1.0f) * 0.78539816f;
            bedPanL[c] = std::cos (th);
            bedPanR[c] = std::sin (th);
        }
        bedChannels = (int) spk.size();
    }
    sameOut = bedChannels > 0 && getChannelLayoutOfBus (false, 0) == getChannelLayoutOfBus (true, 0);
    spkMix = sameOut && pSpeakers->load() > 0.5f ? 1.0f : 0.0f;
    binMix = (int) std::lround (pOutMode->load()) == 0 ? 1.0f : 0.0f;
    binRunning = binMix > 0.0f;
    binWarm = 0;
    phonesIdle = true;
    eq.prepare (sampleRate);
    xfLen = juce::jmax (1, (int) std::lround (sampleRate * 0.00025));   // ~0.25 ms (difference de trajet inter-aurale)
    xfBufL.assign ((size_t) xfLen, 0.0f);
    xfBufR.assign ((size_t) xfLen, 0.0f);
    xfPos = 0;
    xfLpL = xfLpR = 0.0f;
    xfCoef = 1.0f - std::exp (-6.2831853f * 700.0f / (float) sampleRate);   // passe-bas ~700 Hz (l'oreille opposee n'entend que les graves)
    xfGain.reset (sampleRate, 0.03);
    xfGain.setCurrentAndTargetValue (0.0f);
    eqSeq = 0;
    {
        const juce::ScopedLock sl (presetLock);
        lastEqKey = {};
    }
    updateEq();   // la correction est prete des le premier bloc
}

void SawtchMasterProcessor::scanPresets()
{
    juce::Array<juce::File> files;
    presetDir.findChildFiles (files, juce::File::findFiles, false, "*.txt");
    files.sort();
    juce::String key;
    for (auto& f : files)
        key << f.getFileName() << "|" << juce::String (f.getLastModificationTime().toMilliseconds()) << "|" << juce::String (f.getSize()) << "\n";
    if (key == presetFiles && scanned)
        return;
    presetFiles = key;
    scanned = true;
    std::vector<sawtch::EqPreset> list;
    juce::StringArray names;
    for (auto& f : files)
    {
        sawtch::EqPreset p;
        if (sawtch::parseAutoEq (f.loadFileAsString().toStdString(), p))
        {
            const auto name = f.getFileNameWithoutExtension().replace (" ParametricEQ", "");
            p.name = name.toStdString();
            list.push_back (std::move (p));
            names.add (name);
        }
        if (list.size() >= 63) break;
    }
    {
        const juce::ScopedLock sl (presetLock);
        const int idx = (int) std::lround (pHpIndex->load());
        if (wantedPreset.isEmpty() && idx > 0)   // la liste change : on garde le meme casque, meme si son numero change
            wantedPreset = presetNames[idx - 1];
        presets = std::move (list);
        presetNames = names;
        ++presetsVersion;
    }
    followPreset();
}

// hpIndex est un numero dans une liste triee : un fichier ajoute decalerait le choix. On retrouve donc le casque par son nom ;
// s'il n'existe plus sur ce Mac, aucune correction plutot que celle d'un autre casque.
void SawtchMasterProcessor::followPreset()
{
    int target = 0;
    {
        const juce::ScopedLock sl (presetLock);
        if (wantedPreset.isEmpty()) return;
        target = presetNames.indexOf (wantedPreset) + 1;
        if (target > 0) wantedPreset = {};   // absent : on le garde, son fichier peut revenir
    }
    auto* p = apvts.getParameter ("hpIndex");
    if ((int) std::lround (pHpIndex->load()) != target)
        p->setValueNotifyingHost (p->convertTo0to1 ((float) target));
}

void SawtchMasterProcessor::updateEq()
{
    const int idx = juce::jlimit (0, 63, (int) std::lround (pHpIndex->load()));
    const bool active = pCorrection->load() > 0.5f && (int) std::lround (pMonMode->load()) == 0
                        && pBypass->load() < 0.5f && idx > 0;
    sawtch::EqPreset preset;
    bool have = false;
    int version = 0;
    const juce::ScopedLock sl (presetLock);   // appele par le timer et par prepareToPlay
    {
        version = presetsVersion;
        if (active && idx - 1 < (int) presets.size())
        {
            preset = presets[(size_t) (idx - 1)];
            have = true;
        }
    }
    const juce::String key = juce::String (have ? idx : 0) + "|" + juce::String (version) + "|" + juce::String ((int) sampleRateHz);
    if (key != lastEqKey)
    {
        lastEqKey = key;
        eqChannel.write (have ? sawtch::makeCoeffs (preset, sampleRateHz) : sawtch::flatCoeffs());
    }
}

// Stereo : chaque SAWTCH PANNER rend deja son binaural ; ici crossfeed et correction casque.
// Bed multicanal : voir processBed. On mesure la sortie et on publie la salle commune.
void SawtchMasterProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&)
{
    juce::ScopedNoDenormals noDenormals;
    const int n = buffer.getNumSamples();
    if (n <= 0 || buffer.getNumChannels() < 2)
        return;
    sawtchui::removeBadSamples (buffer, getTotalNumInputChannels());
    if (! sawtchlic::License::get().isValid())   // pas de licence : le son passe tel quel
        return;

    if (getTotalNumInputChannels() > 2)
    {
        if (bedChannels != getTotalNumInputChannels() || buffer.getNumChannels() < bedChannels)
        {
            buffer.clear();   // layout non prepare : silence plutot que bruit
            return;
        }
        processBed (buffer, n);
    }
    else
        headphoneStage (buffer.getWritePointer (0), buffer.getWritePointer (1), n);

    const int shown = spkMix > 0.0f ? juce::jmin (kMaxOut, bedChannels) : 2;
    const float decay = std::exp (-(float) n / (float) (sampleRateHz * 0.3));
    for (int c = 0; c < shown; ++c)
    {
        const float* x = buffer.getReadPointer (c);
        double e = 0.0;
        for (int i = 0; i < n; ++i) e += (double) x[i] * x[i];
        meterHold[c] = juce::jmax (sawtchui::toMeter ((float) std::sqrt (e / n)), meterHold[c] * decay);
        meters[c].store (meterHold[c], std::memory_order_relaxed);
    }
    meterCount.store (shown, std::memory_order_relaxed);

    lastAudioMs.store (sawtch::Registry::nowMs(), std::memory_order_relaxed);
    publishRoom (false);
}

// Bed multicanal -> casque (binaural, ou mixdown stereo classique si "Stereo") sur L/R, ou -> haut-parleurs :
// les canaux passent tels quels, sans correction casque ni crossfeed.
void SawtchMasterProcessor::processBed (juce::AudioBuffer<float>& buffer, int n)
{
    const float target = sameOut && pSpeakers->load() > 0.5f ? 1.0f : 0.0f;
    const float binTarget = (int) std::lround (pOutMode->load()) == 0 ? 1.0f : 0.0f;
    mixRoom.setParams (0.0f, 0.0f, 1.0f, pLength->load(), pWidth->load(), pHeight->load(), pAbs->load(),
                       pBypass->load() < 0.5f ? pRoomMix->load() * 0.01f : 0.0f, false);
    mixRoom.setRoomSpeakers (pRoomCentre->load() > 0.5f, pRoomCeiling->load() > 0.5f);
    const float* ins[16];
    float* chans[16];
    for (int start = 0; start < n; start += maxBlock)
    {
        const int m = juce::jmin (maxBlock, n - start);
        for (int c = 0; c < bedChannels; ++c)
            chans[c] = buffer.getWritePointer (c) + start;
        mixRoom.process (chans, m);
        const float maxStep = (float) m / (float) (sampleRateHz * 0.03);
        const float w0 = spkMix, w1 = w0 + juce::jlimit (-maxStep, maxStep, target - w0);
        spkMix = w1;
        if (w0 >= 1.0f && w1 >= 1.0f)
        {
            phonesIdle = true;
            continue;   // haut-parleurs : identique au bit pres
        }
        if (phonesIdle)
        {
            phonesIdle = false;
            binMix = binTarget;
            binRunning = binTarget > 0.0f;
            binWarm = 0;
            bed.reset();
            std::fill (xfBufL.begin(), xfBufL.end(), 0.0f);
            std::fill (xfBufR.begin(), xfBufR.end(), 0.0f);
            xfLpL = xfLpR = 0.0f;
        }

        const bool wantBinaural = binTarget > 0.0f || binMix > 0.0f;
        if (wantBinaural && ! binRunning)
        {
            bed.reset();   // pas de vieux son dans les HRTF
            binWarm = (int) (sampleRateHz * 0.02);
        }
        binRunning = wantBinaural;
        const float b0 = binMix, b1 = binWarm > 0 ? b0 : b0 + juce::jlimit (-maxStep, maxStep, binTarget - b0);
        binMix = b1;
        binWarm = juce::jmax (0, binWarm - m);

        for (int c = 0; c < bedChannels; ++c)
            ins[c] = buffer.getReadPointer (c) + start;
        const bool useBinaural = binRunning, useFold = b0 < 1.0f || b1 < 1.0f;
        if (useBinaural)
            bed.process (ins, bedL.data(), bedR.data(), m);
        if (useFold)
        {
            for (int i = 0; i < m; ++i)
            {
                float a = 0.0f, b = 0.0f;
                for (int c = 0; c < bedChannels; ++c)
                {
                    a += ins[c][i] * bedPanL[(size_t) c];
                    b += ins[c][i] * bedPanR[(size_t) c];
                }
                foldL[(size_t) i] = a;
                foldR[(size_t) i] = b;
            }
            for (int i = 0; i < m; ++i)
            {
                const float w = useBinaural ? b0 + (b1 - b0) * ((float) (i + 1) / (float) m) : 0.0f;
                bedL[(size_t) i] = useBinaural ? w * bedL[(size_t) i] + (1.0f - w) * foldL[(size_t) i] : foldL[(size_t) i];
                bedR[(size_t) i] = useBinaural ? w * bedR[(size_t) i] + (1.0f - w) * foldR[(size_t) i] : foldR[(size_t) i];
            }
        }
        const int hold = toneHold.load();
        toneFade.setTargetValue (toneDip.load() || hold > 0 ? 0.0f : 1.0f);
        if (hold > 0) toneHold.store (juce::jmax (0, hold - m));
        if (toneFade.isSmoothing() || toneFade.getTargetValue() < 1.0f)
            for (int i = 0; i < m; ++i)
            {
                const float g = toneFade.getNextValue();
                bedL[(size_t) i] *= g;
                bedR[(size_t) i] *= g;
            }
        headphoneStage (bedL.data(), bedR.data(), m);

        const bool fading = w0 > 0.0f || w1 > 0.0f;
        for (int c = 0; c < buffer.getNumChannels(); ++c)
        {
            float* x = buffer.getWritePointer (c) + start;
            const float* phones = c == 0 ? bedL.data() : (c == 1 ? bedR.data() : nullptr);
            if (! fading)
            {
                if (phones != nullptr) std::copy (phones, phones + m, x);
                else std::fill (x, x + m, 0.0f);
                continue;
            }
            for (int i = 0; i < m; ++i)
            {
                const float w = w0 + (w1 - w0) * ((float) (i + 1) / (float) m);
                x[i] = w * x[i] + (phones != nullptr ? (1.0f - w) * phones[i] : 0.0f);
            }
        }
    }
}

void SawtchMasterProcessor::headphoneStage (float* pl, float* pr, int n)
{
    const int xf = (int) std::lround (pXfeed->load());
    const bool xfOn = xf > 0 && (int) std::lround (pOutMode->load()) == 1
                      && (int) std::lround (pMonMode->load()) == 0 && pBypass->load() < 0.5f;
    xfGain.setTargetValue (xfOn ? (xf == 1 ? 0.20f : 0.35f) : 0.0f);
    if (xfGain.isSmoothing() || xfGain.getTargetValue() > 0.0f)
    {
        for (int i = 0; i < n; ++i)
        {
            const float g = xfGain.getNextValue();
            const float l = pl[i], r = pr[i];
            xfLpL += xfCoef * (l - xfLpL);
            xfLpR += xfCoef * (r - xfLpR);
            const float dl = xfBufL[(size_t) xfPos], dr = xfBufR[(size_t) xfPos];   // sortie retardee de l'autre canal
            xfBufL[(size_t) xfPos] = xfLpL;
            xfBufR[(size_t) xfPos] = xfLpR;
            if (++xfPos >= xfLen) xfPos = 0;
            const float norm = 1.0f / (1.0f + g);
            pl[i] = (l + g * dr) * norm;
            pr[i] = (r + g * dl) * norm;
        }
    }

    if (eqChannel.readIfNew (eqTmp, eqSeq))
        eq.setCoeffs (eqTmp);
    eq.process (pl, pr, n);
}

// Thread message. Le casque descend a zero, puis (au passage suivant) on echange le rendu ; les haut-parleurs ne bougent pas.
void SawtchMasterProcessor::followTone (bool now)
{
    const juce::ScopedLock guard (prepareLock);
    if (bedChannels == 0 || wantedTone() == toneInUse) { toneDip.store (false); return; }
    if (! now && ! toneDip.exchange (true)) return;
    auto set = sawtch::HrtfBank::get (HrtfData::hrtf_sadie_d2_48k_bin, (size_t) HrtfData::hrtf_sadie_d2_48k_binSize, sampleRateHz, wantedTone());
    if (set == nullptr) return;
    sawtch::BedBinaural next;
    next.prepare (set.get(), sampleRateHz, maxBlock, sawtchlay::speakersFor (getChannelLayoutOfBus (true, 0)));
    {
        const juce::ScopedLock audio (getCallbackLock());   // tres court : un simple echange
        std::swap (bed, next);
        std::swap (hrtf, set);
        toneInUse = wantedTone();
        toneFade.setCurrentAndTargetValue (0.0f);
        toneHold.store ((int) (sampleRateHz * 0.02));
        toneDip.store (false);
    }
}

void SawtchMasterProcessor::timerCallback()
{
    readTone();
    followTone (false);
    if (sawtch::Registry::nowMs() - lastAudioMs.load (std::memory_order_relaxed) > 400)
    {
        for (auto& v : meterHold) v = 0.0f;
        for (auto& v : meters) v.store (0.0f);
    }
    const auto info = currentInfo();
    const bool touched = info.width != lastInfo.width || info.length != lastInfo.length || info.height != lastInfo.height
                         || info.absorption != lastInfo.absorption || info.outputMode != lastInfo.outputMode;
    lastInfo = info;
    publishRoom (touched);  // signe de vie + reglages meme quand le DAW est arrete
    updateEq();
    if (++scanTick >= 10) { scanTick = 0; scanPresets(); }   // nouveaux fichiers AutoEq detectes (~1 s)
    {
        const juce::ScopedLock sl (presetLock);
        if (pHpIndex->load() > 0.5f) wantedPreset = {};   // un autre casque vient d'etre choisi
    }
}

juce::AudioProcessorEditor* SawtchMasterProcessor::createEditor()
{
#if defined (SAWTCH_HAS_WEBUI)
    return new SawtchWebEditor (*this, apvts, "master", [this] (juce::WebBrowserComponent& w) { pushToUi (w); }, uiSize, 1180, 760);
#else
    return new juce::GenericAudioProcessorEditor (*this);
#endif
}

#if defined (SAWTCH_HAS_WEBUI)
void SawtchMasterProcessor::pushToUi (juce::WebBrowserComponent& web)
{
    // toutes les pistes publiees par les SAWTCH PANNER
    static thread_local sawtch::ObjectInfo objs[sawtch::kMaxObjects];
    const int n = registry.snapshot (objs, sawtch::kMaxObjects);

    juce::Array<juce::var> list;
    for (int i = 0; i < n; ++i)
    {
        const auto& o = objs[i];
        juce::DynamicObject::Ptr d = new juce::DynamicObject();
        d->setProperty ("i", juce::String::toHexString ((juce::int64) o.id));
        d->setProperty ("n", juce::String::fromUTF8 (o.name));
        d->setProperty ("c", sawtchui::colourToHex (o.color));
        d->setProperty ("h", (o.flags & 2u) ? 2 : 1);
        d->setProperty ("a", o.az);
        d->setProperty ("e", o.el);
        d->setProperty ("d", o.dist);
        d->setProperty ("l", o.level);
        d->setProperty ("r", o.roomLevel);
        d->setProperty ("m", o.roomMix);
        d->setProperty ("g", (o.flags & 8u) ? 1 : 0);   // autre haut-parleur d'une piste deja comptee
        d->setProperty ("f", (int) ((o.flags >> 8) & 127u));   // envoi LFE de la piste (%)
        d->setProperty ("o", (int) (o.flags >> 16));           // ordre dans la console du DAW (0 = inconnu)
        list.add (juce::var (d.get()));
    }
    web.emitEventIfBrowserIsVisible ("objects", juce::var (list));

    int version = 0;
    juce::StringArray names;
    {
        const juce::ScopedLock sl (presetLock);
        version = presetsVersion;
        names = presetNames;
    }
    if (version != lastHpVersion || (uiTick++ % 30) == 0)
    {
        lastHpVersion = version;
        juce::Array<juce::var> hp;
        for (const auto& nm : names) hp.add (juce::var (nm));
        juce::DynamicObject::Ptr h = new juce::DynamicObject();
        h->setProperty ("list", hp);
        h->setProperty ("dir", presetDir.getFullPathName());
        web.emitEventIfBrowserIsVisible ("headphones", juce::var (h.get()));
    }

    juce::Array<juce::var> s;
    const auto outSet = getChannelLayoutOfBus (false, 0);
    const int shown = juce::jlimit (2, juce::jmax (2, juce::jmin (kMaxOut, outSet.size())), meterCount.load());
    juce::StringArray chNames;
    for (int c = 0; c < shown; ++c)
    {
        s.add (meters[c].load());
        chNames.add (juce::AudioChannelSet::getAbbreviatedChannelTypeName (outSet.getTypeOfChannel (c)));
    }
    juce::DynamicObject::Ptr m = new juce::DynamicObject();
    m->setProperty ("s", s);
    m->setProperty ("n", chNames.joinIntoString ("|"));
    m->setProperty ("f", outSet.size() > 2 ? sawtchlay::formatName (outSet) : juce::String());   // vide : pas de sortie haut-parleurs
    // piste multicanal : format du bed ("7.1.2") qui recoit la salle ; vide en stereo
    m->setProperty ("r", getTotalNumInputChannels() > 2 ? sawtchlay::formatName (getChannelLayoutOfBus (true, 0)) : juce::String());
    m->setProperty ("t", getTotalNumInputChannels() > 2 ? (wantedTone() ? 1 : 0) : -1);   // timbre au casque ; -1 : bus stereo, sans HRTF
    web.emitEventIfBrowserIsVisible ("meters", juce::var (m.get()));
}
#endif

void SawtchMasterProcessor::getStateInformation (juce::MemoryBlock& destData)
{
    auto state = apvts.copyState();
    if (auto xml = state.createXml())
    {
        uiSize.save (*xml);
        {
            const juce::ScopedLock sl (presetLock);
            const int idx = (int) std::lround (pHpIndex->load());
            xml->setAttribute ("hpName", idx > 0 ? presetNames[idx - 1] : wantedPreset);
        }
        copyXmlToBinary (*xml, destData);
    }
}

void SawtchMasterProcessor::setStateInformation (const void* data, int sizeInBytes)
{
    if (auto xml = getXmlFromBinary (data, sizeInBytes))
        if (xml->hasTagName (apvts.state.getType()))
        {
            uiSize.load (*xml);
            apvts.replaceState (juce::ValueTree::fromXml (*xml));
            {
                const juce::ScopedLock sl (presetLock);
                wantedPreset = xml->getStringAttribute ("hpName");   // vide : projet d'avant, on garde le numero
            }
            followPreset();
            readTone();
            followTone (true);   // sans "tone" : projet d'avant, HRTF d'origine
        }
}

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter()
{
    return new SawtchMasterProcessor();
}
