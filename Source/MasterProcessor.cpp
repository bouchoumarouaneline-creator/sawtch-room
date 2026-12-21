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
    presetDir = juce::File::getSpecialLocation (juce::File::userApplicationDataDirectory).getChildFile ("SAWTCH").getChildFile ("headphones");
    presetDir.createDirectory();
    scanPresets();
    hrtfOk = hrtfBase.loadFromMemory (HrtfData::hrtf_sadie_d2_48k_bin, (size_t) HrtfData::hrtf_sadie_d2_48k_binSize);
    registry.publishMaster (currentInfo());
    startTimerHz (10);
}

SawtchMasterProcessor::~SawtchMasterProcessor()
{
    stopTimer();
}

bool SawtchMasterProcessor::isBusesLayoutSupported (const BusesLayout& layouts) const
{
    // sortie toujours stereo ; entree : stereo, ou bed multicanal (5.1 / 7.1 / 7.1.2 / 7.1.4) rendu en binaural
    return layouts.getMainOutputChannelSet() == juce::AudioChannelSet::stereo()
           && (layouts.getMainInputChannelSet() == juce::AudioChannelSet::stereo()
               || sawtchlay::isBed (layouts.getMainInputChannelSet()));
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
    sawtchlic::License::get().reloadIfInvalid();
    sampleRateHz = sampleRate;
    maxBlock = juce::jmax (1, samplesPerBlock);
    bedChannels = 0;
    if (getTotalNumInputChannels() > 2 && hrtfOk)
    {
        const auto set = getChannelLayoutOfBus (true, 0);
        const auto spk = sawtchlay::speakersFor (set);
        hrtfHost = (std::abs (sampleRate - (double) hrtfBase.fs) < 1.0) ? hrtfBase : hrtfBase.resampledTo (sampleRate);
        bed.prepare (&hrtfHost, sampleRate, maxBlock, spk);
        bedL.assign ((size_t) maxBlock, 0.0f);
        bedR.assign ((size_t) maxBlock, 0.0f);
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
    lastEqKey = {};
}

void SawtchMasterProcessor::scanPresets()
{
    juce::Array<juce::File> files;
    presetDir.findChildFiles (files, juce::File::findFiles, false, "*.txt");
    files.sort();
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
    const juce::ScopedLock sl (presetLock);
    if (names != presetNames)
    {
        presets = std::move (list);
        presetNames = names;
        ++presetsVersion;
    }
}

void SawtchMasterProcessor::updateEq()
{
    const int idx = juce::jlimit (0, 63, (int) std::lround (pHpIndex->load()));
    const bool active = pCorrection->load() > 0.5f && (int) std::lround (pMonMode->load()) == 0
                        && pBypass->load() < 0.5f && idx > 0;
    sawtch::EqPreset preset;
    bool have = false;
    int version = 0;
    {
        const juce::ScopedLock sl (presetLock);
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

// v0.3 : le son traverse le master sans etre modifie (chaque SAWTCH PANNER rend deja son binaural).
// Ici on mesure la sortie 2.0 et on publie la salle commune. La correction casque viendra ensuite.
void SawtchMasterProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&)
{
    juce::ScopedNoDenormals noDenormals;
    const int n = buffer.getNumSamples();
    if (n <= 0 || buffer.getNumChannels() < 2)
        return;
    if (! sawtchlic::License::get().isValid())   // pas de licence : le son passe tel quel
        return;

    // ---- entree bed multicanal -> stereo (binaural, ou mixdown stereo classique si "Stereo") ----
    if (getTotalNumInputChannels() > 2)
    {
        if (bedChannels != getTotalNumInputChannels() || buffer.getNumChannels() < bedChannels)
        {
            buffer.clear();   // layout non prepare : silence plutot que bruit
            return;
        }
        const bool binaural = (int) std::lround (pOutMode->load()) == 0;
        const float* ins[16];
        for (int start = 0; start < n; start += maxBlock)
        {
            const int m = juce::jmin (maxBlock, n - start);
            for (int c = 0; c < bedChannels; ++c)
                ins[c] = buffer.getReadPointer (c) + start;
            if (binaural)
                bed.process (ins, bedL.data(), bedR.data(), m);
            else
            {
                for (int i = 0; i < m; ++i)
                {
                    float a = 0.0f, b = 0.0f;
                    for (int c = 0; c < bedChannels; ++c)
                    {
                        a += ins[c][i] * bedPanL[(size_t) c];
                        b += ins[c][i] * bedPanR[(size_t) c];
                    }
                    bedL[(size_t) i] = a;
                    bedR[(size_t) i] = b;
                }
            }
            for (int c = 2; c < buffer.getNumChannels(); ++c)
                buffer.clear (c, start, m);
            std::copy (bedL.begin(), bedL.begin() + m, buffer.getWritePointer (0) + start);
            std::copy (bedR.begin(), bedR.begin() + m, buffer.getWritePointer (1) + start);
        }
    }

    {
        const int xf = (int) std::lround (pXfeed->load());
        const bool xfOn = xf > 0 && (int) std::lround (pOutMode->load()) == 1
                          && (int) std::lround (pMonMode->load()) == 0 && pBypass->load() < 0.5f;
        xfGain.setTargetValue (xfOn ? (xf == 1 ? 0.20f : 0.35f) : 0.0f);
        if (xfGain.isSmoothing() || xfGain.getTargetValue() > 0.0f)
        {
            float* pl = buffer.getWritePointer (0);
            float* pr = buffer.getWritePointer (1);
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
    }

    if (eqChannel.readIfNew (eqTmp, eqSeq))
        eq.setCoeffs (eqTmp);
    eq.process (buffer.getWritePointer (0), buffer.getWritePointer (1), n);

    const float* l = buffer.getReadPointer (0);
    const float* r = buffer.getReadPointer (1);
    double sl = 0.0, sr = 0.0;
    for (int i = 0; i < n; ++i)
    {
        sl += (double) l[i] * l[i];
        sr += (double) r[i] * r[i];
    }
    const float decay = std::exp (-(float) n / (float) (sampleRateHz * 0.3));
    sL = juce::jmax (sawtchui::toMeter ((float) std::sqrt (sl / n)), sL * decay);
    sR = juce::jmax (sawtchui::toMeter ((float) std::sqrt (sr / n)), sR * decay);
    meterL.store (sL, std::memory_order_relaxed);
    meterR.store (sR, std::memory_order_relaxed);

    lastAudioMs.store (sawtch::Registry::nowMs(), std::memory_order_relaxed);
    registry.publishMaster (currentInfo());
}

void SawtchMasterProcessor::timerCallback()
{
    if (sawtch::Registry::nowMs() - lastAudioMs.load (std::memory_order_relaxed) > 400)
    {
        sL = sR = 0.0f;
        meterL.store (0.0f);
        meterR.store (0.0f);
    }
    registry.publishMaster (currentInfo());  // signe de vie + reglages meme quand le DAW est arrete
    updateEq();
    if (++scanTick >= 50) { scanTick = 0; scanPresets(); }   // nouveaux fichiers AutoEq detectes (~5 s)
}

juce::AudioProcessorEditor* SawtchMasterProcessor::createEditor()
{
#if defined (SAWTCH_HAS_WEBUI)
    return new SawtchWebEditor (*this, apvts, "master", [this] (juce::WebBrowserComponent& w) { pushToUi (w); }, 1180, 760);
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
    s.add (meterL.load());
    s.add (meterR.load());
    juce::DynamicObject::Ptr m = new juce::DynamicObject();
    m->setProperty ("s", s);
    web.emitEventIfBrowserIsVisible ("meters", juce::var (m.get()));
}
#endif

void SawtchMasterProcessor::getStateInformation (juce::MemoryBlock& destData)
{
    auto state = apvts.copyState();
    if (auto xml = state.createXml())
        copyXmlToBinary (*xml, destData);
}

void SawtchMasterProcessor::setStateInformation (const void* data, int sizeInBytes)
{
    if (auto xml = getXmlFromBinary (data, sizeInBytes))
        if (xml->hasTagName (apvts.state.getType()))
            apvts.replaceState (juce::ValueTree::fromXml (*xml));
}

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter()
{
    return new SawtchMasterProcessor();
}
