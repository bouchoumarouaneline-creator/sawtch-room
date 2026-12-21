#include "PannerProcessor.h"
#include <HrtfData.h>

juce::AudioProcessorValueTreeState::ParameterLayout SawtchPannerProcessor::createLayout()
{
    juce::AudioProcessorValueTreeState::ParameterLayout layout;
    sawtchui::addFloatParams (layout, sawtchui::kObjectParams, 4);
    sawtchui::addFloatParams (layout, sawtchui::kRoomParams, 4);
    layout.add (std::make_unique<juce::AudioParameterBool> (juce::ParameterID { "bypass", 1 }, "Bypass", false));
    return layout;
}

SawtchPannerProcessor::SawtchPannerProcessor()
    : AudioProcessor (BusesProperties()
                          .withInput ("Input", juce::AudioChannelSet::stereo(), true)
                          .withOutput ("Output", juce::AudioChannelSet::stereo(), true)),
      apvts (*this, nullptr, "STATE", createLayout())
{
    pAz = apvts.getRawParameterValue ("azimuth");
    pEl = apvts.getRawParameterValue ("elevation");
    pDist = apvts.getRawParameterValue ("distance");
    pMix = apvts.getRawParameterValue ("roomMix");
    pWidth = apvts.getRawParameterValue ("width");
    pLength = apvts.getRawParameterValue ("length");
    pHeight = apvts.getRawParameterValue ("height");
    pAbs = apvts.getRawParameterValue ("absorption");
    pBypass = apvts.getRawParameterValue ("bypass");

    hrtfOk = hrtfBase.loadFromMemory (HrtfData::hrtf_sadie_d2_48k_bin, (size_t) HrtfData::hrtf_sadie_d2_48k_binSize);
    jassert (hrtfOk);

    regId = sawtch::Registry::makeId();
    slot = registry.acquire (regId);
    trackName = "Object " + juce::String (slot + 1);
    trackColour = sawtchui::kPalette[(size_t) (slot < 0 ? 0 : slot) % 12];
    registry.setName (slot, regId, trackName.toRawUTF8(), trackColour);

    setLatencySamples (sawtch::SpatialEngine::kLatency);
    startTimerHz (10);
}

SawtchPannerProcessor::~SawtchPannerProcessor()
{
    stopTimer();
    engine.stop();
    registry.release (slot, regId);
}

double SawtchPannerProcessor::getTailLengthSeconds() const
{
    return (pMix != nullptr && pMix->load() > 0.5f) ? 3.0 : 0.0;
}

bool SawtchPannerProcessor::isBusesLayoutSupported (const BusesLayout& layouts) const
{
    const auto& in = layouts.getMainInputChannelSet();
    const auto& out = layouts.getMainOutputChannelSet();
    const bool inSimple = in == juce::AudioChannelSet::mono() || in == juce::AudioChannelSet::stereo();
    if (out == juce::AudioChannelSet::stereo())
        return inSimple || sawtchlay::isBed (in);   // objet -> binaural, ou bed (5.1/7.1/7.1.4) -> binaural
    if (! sawtchlay::isBed (out))
        return false;
    // objet -> haut-parleurs (VBAP) ; ou insert sur une piste multicanal : meme layout en entree et en sortie
    // (Nuendo demande 7.1.4 -> 7.1.4), L/R = l'objet, les autres canaux du bed sont conserves
    return inSimple || in == out;
}

void SawtchPannerProcessor::updateTrackProperties (const TrackProperties& properties)
{
    const juce::ScopedLock sl (trackLock);
    if (properties.name.isNotEmpty())
        trackName = properties.name;
    if (! properties.colour.isTransparent())
        trackColour = properties.colour.getARGB() | 0xff000000u;
    registry.setName (slot, regId, trackName.toRawUTF8(), trackColour);
}

void SawtchPannerProcessor::prepareToPlay (double sampleRate, int samplesPerBlock)
{
    sawtchlic::License::get().reloadIfInvalid();
    sampleRateHz = sampleRate;
    maxBlock = juce::jmax (1, samplesPerBlock);

    engine.stop();  // le thread de fond utilise hrtfHost : on l'arrete avant de le modifier
    if (hrtfOk)
    {
        hrtfHost = (std::abs (sampleRate - (double) hrtfBase.fs) < 1.0) ? hrtfBase : hrtfBase.resampledTo (sampleRate);
        engine.prepare (&hrtfHost, sampleRate, maxBlock);
    }

    for (auto* v : { &inL, &inR, &dryL, &dryR, &outL, &outR })
        v->assign ((size_t) maxBlock, 0.0f);

    dryDelayL.prepare (sawtch::SpatialEngine::kLatency);
    dryDelayR.prepare (sawtch::SpatialEngine::kLatency);

    wet.reset (sampleRate, 0.02);
    wet.setCurrentAndTargetValue (pBypass->load() > 0.5f ? 0.0f : 1.0f);
    stW.reset (sampleRate, 0.03);   stW.setCurrentAndTargetValue (0.0f);
    stPan.reset (sampleRate, 0.02); stPan.setCurrentAndTargetValue (0.0f);
    stGain.reset (sampleRate, 0.02); stGain.setCurrentAndTargetValue (1.0f);
    speakerChannels = bedChannels = 0;
    gainsInit = false;
    if (getTotalNumOutputChannels() > 2 && hrtfOk)          // objet -> haut-parleurs
    {
        vbap.setLayout (sawtchlay::speakersFor (getChannelLayoutOfBus (false, 0)));
        speakerChannels = vbap.numChannels();
    }
    else if (getTotalNumInputChannels() > 2 && hrtfOk)      // bed -> binaural
    {
        const auto spk = sawtchlay::speakersFor (getChannelLayoutOfBus (true, 0));
        bedBinaural.prepare (&hrtfHost, sampleRate, maxBlock, spk);
        bedL.assign ((size_t) maxBlock, 0.0f);
        bedR.assign ((size_t) maxBlock, 0.0f);
        bedChannels = (int) spk.size();
    }
    // le chemin multicanal n'a pas la latence du convolueur de salle
    setLatencySamples ((speakerChannels > 0 || bedChannels > 0) ? 0 : sawtch::SpatialEngine::kLatency);
}

void SawtchPannerProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&)
{
    juce::ScopedNoDenormals noDenormals;

    const int n = buffer.getNumSamples();
    const int numIn = getTotalNumInputChannels();
    const bool stereoIn = numIn > 1;
    numInputsSeen.store (numIn, std::memory_order_relaxed);

    if (buffer.getNumChannels() < 2)
        return;

    if (getTotalNumOutputChannels() > 2 || numIn > 2)      // piste multicanal : chemins dedies
    {
        if (! hrtfOk || ! sawtchlic::License::get().isValid())
        {
            if (numIn > 2 && numIn == getTotalNumOutputChannels())
                return;                                        // meme layout : le bed passe tel quel
            for (int c = 2; c < buffer.getNumChannels(); ++c)
                buffer.clear (c, 0, n);
            if (numIn <= 2 && buffer.getNumChannels() > 1 && numIn == 1)
                buffer.copyFrom (1, 0, buffer, 0, 0, n);
            return;
        }
        if (getTotalNumOutputChannels() > 2)
            processSpeakers (buffer);
        else
            processBed (buffer);
        return;
    }

    if (! hrtfOk || ! sawtchlic::License::get().isValid())  // securite : sans HRTF ou sans licence on laisse passer le son
    {
        if (! stereoIn)
            buffer.copyFrom (1, 0, buffer, 0, 0, n);
        return;
    }

    const float az = pAz->load(), el = pEl->load(), dist = pDist->load();
    const float mix = pMix->load() * 0.01f;

    // si SAWTCH 8D ROOM est present, c'est lui qui impose la salle (tous les objets dans la meme piece)
    const auto master = registry.readMaster();
    sawtch::SpatialEngine::RoomSpec room;
    room.ly = master.present ? master.width : pWidth->load();       // largeur
    room.lx = master.present ? master.length : pLength->load();     // longueur (axe avant)
    room.lz = master.present ? master.height : pHeight->load();
    room.alpha = master.present ? master.absorption : pAbs->load();

    // l'interface utilise + = droite ; la HRTF (SOFA) utilise + = gauche
    engine.setOffline (isNonRealtime());  // bounce/export : la salle est construite en synchrone (resultat reproductible)
    engine.setStereo (stereoIn, 30.0f);
    engine.setParams (-az, el, dist, room, mix);
    wet.setTargetValue (pBypass->load() > 0.5f ? 0.0f : 1.0f);

    // Mixdown choisi sur le 8D ROOM : 0 = binaural (HRTF + salle), 1 = stereo classique (pan a puissance constante)
    const bool stereoMode = master.present && master.outputMode == 1;
    stW.setTargetValue (stereoMode ? 1.0f : 0.0f);
    stPan.setTargetValue (std::sin (juce::degreesToRadians (az)));        // + = droite, devant/derriere replies
    stGain.setTargetValue (1.0f / juce::jmax (dist, 0.25f));
    const bool needBinaural = ! (stW.getTargetValue() > 0.5f && ! stW.isSmoothing());

    const float blockDecay = std::exp (-(float) n / (float) (sampleRateHz * 0.3));
    double sumIn = 0.0, sumOL = 0.0, sumOR = 0.0;

    for (int start = 0; start < n; start += maxBlock)
    {
        const int m = juce::jmin (maxBlock, n - start);
        float* chL = buffer.getWritePointer (0) + start;
        float* chR = buffer.getWritePointer (1) + start;

        for (int i = 0; i < m; ++i)
        {
            const float l = chL[i];
            const float r = stereoIn ? chR[i] : l;
            inL[(size_t) i] = l;
            inR[(size_t) i] = r;
            dryL[(size_t) i] = dryDelayL.process (l);
            dryR[(size_t) i] = dryDelayR.process (r);
            const float mo = 0.5f * (l + r);
            sumIn += (double) mo * mo;
        }

        if (needBinaural)
            engine.process (inL.data(), stereoIn ? inR.data() : nullptr, outL.data(), outR.data(), m);
        else
        {
            std::fill (outL.begin(), outL.begin() + m, 0.0f);
            std::fill (outR.begin(), outR.begin() + m, 0.0f);
        }

        for (int i = 0; i < m; ++i)
        {
            const float w = wet.getNextValue();
            const float sw = stW.getNextValue();
            const float p = stPan.getNextValue();
            const float g = stGain.getNextValue();
            float sl, sr;   // stereo classique, aligne sur la latence du binaural
            if (stereoIn)
            {
                sl = dryL[(size_t) i] * (p > 0.0f ? 1.0f - p : 1.0f) * g;
                sr = dryR[(size_t) i] * (p < 0.0f ? 1.0f + p : 1.0f) * g;
            }
            else
            {
                const float th = (p + 1.0f) * 0.78539816f;
                sl = dryL[(size_t) i] * std::cos (th) * g;
                sr = dryL[(size_t) i] * std::sin (th) * g;
            }
            const float pl = (1.0f - sw) * outL[(size_t) i] + sw * sl;
            const float pr = (1.0f - sw) * outR[(size_t) i] + sw * sr;
            const float l = w * pl + (1.0f - w) * dryL[(size_t) i];
            const float r = w * pr + (1.0f - w) * dryR[(size_t) i];
            chL[i] = l;
            chR[i] = r;
            sumOL += (double) l * l;
            sumOR += (double) r * r;
        }
    }

    // niveaux pour l'interface et pour le Master (0..1)
    const float inRms = (float) std::sqrt (sumIn / juce::jmax (1, n));
    const float oLr = (float) std::sqrt (sumOL / juce::jmax (1, n));
    const float oRr = (float) std::sqrt (sumOR / juce::jmax (1, n));
    sIn = juce::jmax (sawtchui::toMeter (inRms), sIn * blockDecay);
    sOutL = juce::jmax (sawtchui::toMeter (oLr), sOutL * blockDecay);
    sOutR = juce::jmax (sawtchui::toMeter (oRr), sOutR * blockDecay);
    sRoom = juce::jmax (sawtchui::toMeter (engine.roomLevel()), sRoom * blockDecay);
    inMeter.store (sIn, std::memory_order_relaxed);
    outMeterL.store (sOutL, std::memory_order_relaxed);
    outMeterR.store (sOutR, std::memory_order_relaxed);
    roomMeter.store (sRoom, std::memory_order_relaxed);

    lastAudioMs.store (sawtch::Registry::nowMs(), std::memory_order_relaxed);
    publishNow (sIn, sRoom);
}

void SawtchPannerProcessor::processSpeakers (juce::AudioBuffer<float>& buffer)
{
    const int n = buffer.getNumSamples();
    const int nIn = getTotalNumInputChannels();
    const int nOut = speakerChannels;
    if (nOut < 3 || buffer.getNumChannels() < nOut || nOut > 16)
    {
        buffer.clear();
        return;
    }
    // l'interface utilise + = droite ; la HRTF/VBAP utilise + = gauche
    const float az = -pAz->load(), el = pEl->load();
    const bool stereoIn = nIn > 1;
    const bool keepBed = nIn > 2 && nIn == nOut;   // insert sur piste multicanal : L/R = objet, le reste est conserve
    const float spread = 30.0f;
    vbap.gains (stereoIn ? az + spread : az, el, tgtGA);
    if (stereoIn)
        vbap.gains (az - spread, el, tgtGB);
    if (! gainsInit)
    {
        for (int c = 0; c < 16; ++c) { curGA[c] = tgtGA[c]; curGB[c] = tgtGB[c]; }
        gainsInit = true;
    }
    const bool bypass = pBypass->load() > 0.5f;
    const float stereoNorm = 0.7071f;

    double sumIn = 0.0;
    for (int start = 0; start < n; start += maxBlock)
    {
        const int m = juce::jmin (maxBlock, n - start);
        const float* a = buffer.getReadPointer (0) + start;
        const float* b = stereoIn ? buffer.getReadPointer (1) + start : a;
        for (int i = 0; i < m; ++i)
        {
            inL[(size_t) i] = a[i];
            inR[(size_t) i] = b[i];
            const float mo = 0.5f * (a[i] + b[i]);
            sumIn += (double) mo * mo;
        }
        for (int c = 0; c < nOut; ++c)
        {
            float* o = buffer.getWritePointer (c) + start;
            const bool keep = keepBed && c >= 2;   // o contient encore le signal d'origine du canal
            if (bypass)
            {
                if (keep)
                    continue;
                for (int i = 0; i < m; ++i)
                    o[i] = (c == 0) ? inL[(size_t) i] : (c == 1 ? inR[(size_t) i] : 0.0f);
                continue;
            }
            const float a0 = curGA[c], b0 = curGB[c];
            const float a1 = tgtGA[c], b1 = tgtGB[c];
            for (int i = 0; i < m; ++i)
            {
                const float t = (float) (i + 1) / (float) m;   // rampe lineaire sur le bloc (pas de clic)
                const float ga = a0 + (a1 - a0) * t;
                if (stereoIn)
                {
                    const float gb = b0 + (b1 - b0) * t;
                    const float v = stereoNorm * (ga * inL[(size_t) i] + gb * inR[(size_t) i]);
                    o[i] = keep ? o[i] + v : v;
                }
                else
                    o[i] = ga * inL[(size_t) i];
            }
        }
        for (int c = 0; c < 16; ++c) { curGA[c] = tgtGA[c]; curGB[c] = tgtGB[c]; }
    }

    const float blockDecay = std::exp (-(float) n / (float) (sampleRateHz * 0.3));
    sIn = juce::jmax (sawtchui::toMeter ((float) std::sqrt (sumIn / juce::jmax (1, n))), sIn * blockDecay);
    sOutL = sOutR = sRoom = 0.0f;
    inMeter.store (sIn, std::memory_order_relaxed);
    outMeterL.store (0.0f, std::memory_order_relaxed);
    outMeterR.store (0.0f, std::memory_order_relaxed);
    roomMeter.store (0.0f, std::memory_order_relaxed);
    lastAudioMs.store (sawtch::Registry::nowMs(), std::memory_order_relaxed);
    publishNow (sIn, 0.0f);
}

void SawtchPannerProcessor::processBed (juce::AudioBuffer<float>& buffer)
{
    const int n = buffer.getNumSamples();
    if (bedChannels < 3 || bedChannels > 16 || buffer.getNumChannels() < bedChannels)
    {
        buffer.clear();
        return;
    }
    const bool bypass = pBypass->load() > 0.5f;
    const float* ins[16];
    double sumIn = 0.0, sumOL = 0.0, sumOR = 0.0;
    for (int start = 0; start < n; start += maxBlock)
    {
        const int m = juce::jmin (maxBlock, n - start);
        for (int c = 0; c < bedChannels; ++c)
            ins[c] = buffer.getReadPointer (c) + start;
        if (bypass)
        {
            for (int i = 0; i < m; ++i) { bedL[(size_t) i] = ins[0][i] + 0.7071f * ins[2][i]; bedR[(size_t) i] = ins[1][i] + 0.7071f * ins[2][i]; }
        }
        else
            bedBinaural.process (ins, bedL.data(), bedR.data(), m);
        for (int i = 0; i < m; ++i)
        {
            const float mo = 0.5f * (ins[0][i] + ins[1][i]);
            sumIn += (double) mo * mo;
            sumOL += (double) bedL[(size_t) i] * bedL[(size_t) i];
            sumOR += (double) bedR[(size_t) i] * bedR[(size_t) i];
        }
        for (int c = 2; c < buffer.getNumChannels(); ++c)
            buffer.clear (c, start, m);
        std::copy (bedL.begin(), bedL.begin() + m, buffer.getWritePointer (0) + start);
        std::copy (bedR.begin(), bedR.begin() + m, buffer.getWritePointer (1) + start);
    }
    const float blockDecay = std::exp (-(float) n / (float) (sampleRateHz * 0.3));
    sIn = juce::jmax (sawtchui::toMeter ((float) std::sqrt (sumIn / juce::jmax (1, n))), sIn * blockDecay);
    sOutL = juce::jmax (sawtchui::toMeter ((float) std::sqrt (sumOL / juce::jmax (1, n))), sOutL * blockDecay);
    sOutR = juce::jmax (sawtchui::toMeter ((float) std::sqrt (sumOR / juce::jmax (1, n))), sOutR * blockDecay);
    sRoom = 0.0f;
    inMeter.store (sIn, std::memory_order_relaxed);
    outMeterL.store (sOutL, std::memory_order_relaxed);
    outMeterR.store (sOutR, std::memory_order_relaxed);
    roomMeter.store (0.0f, std::memory_order_relaxed);
    lastAudioMs.store (sawtch::Registry::nowMs(), std::memory_order_relaxed);
    publishNow (sIn, 0.0f);
}

void SawtchPannerProcessor::publishNow (float level, float roomLevel)
{
    const std::uint32_t flags = getTotalNumInputChannels() > 1 ? 2u : 0u;
    registry.publish (slot, regId, pAz->load(), pEl->load(), pDist->load(), level, roomLevel, pMix->load(), flags);
}

// thread message : signe de vie + position meme quand le DAW est arrete
void SawtchPannerProcessor::timerCallback()
{
    const bool audioAlive = sawtch::Registry::nowMs() - lastAudioMs.load (std::memory_order_relaxed) < 400;
    if (audioAlive)
        registry.touch (slot, regId);
    else
    {
        sIn = sRoom = 0.0f;
        inMeter.store (0.0f);
        roomMeter.store (0.0f);
        outMeterL.store (0.0f);
        outMeterR.store (0.0f);
        publishNow (0.0f, 0.0f);
    }
}

juce::AudioProcessorEditor* SawtchPannerProcessor::createEditor()
{
#if defined (SAWTCH_HAS_WEBUI)
    return new SawtchWebEditor (*this, apvts, "panner", [this] (juce::WebBrowserComponent& w) { pushToUi (w); }, 400, 640);
#else
    return new juce::GenericAudioProcessorEditor (*this);
#endif
}

#if defined (SAWTCH_HAS_WEBUI)
void SawtchPannerProcessor::pushToUi (juce::WebBrowserComponent& web)
{
    // 1) infos de la piste (nom, couleur du DAW, mono/stereo) : seulement quand elles changent
    juce::String name;
    juce::uint32 colour;
    {
        const juce::ScopedLock sl (trackLock);
        name = trackName;
        colour = trackColour;
    }
    const int channels = getTotalNumInputChannels() > 1 ? 2 : 1;
    const bool refresh = (uiTick++ % 30) == 0;
    const juce::String trackKey = name + "|" + juce::String ((juce::int64) colour) + "|" + juce::String (channels);
    if (trackKey != lastTrackKey || refresh)
    {
        lastTrackKey = trackKey;
        juce::DynamicObject::Ptr o = new juce::DynamicObject();
        o->setProperty ("n", name);
        o->setProperty ("c", sawtchui::colourToHex (colour));
        o->setProperty ("h", channels);
        web.emitEventIfBrowserIsVisible ("track", juce::var (o.get()));
    }

    // 2) reglages de salle imposes par le Master
    const auto m = registry.readMaster();
    const juce::String masterKey = juce::String (m.present ? 1 : 0) + "|" + juce::String (m.width, 2) + "|" + juce::String (m.length, 2)
                                   + "|" + juce::String (m.height, 2) + "|" + juce::String (m.absorption, 3);
    if (masterKey != lastMasterKey || refresh)
    {
        lastMasterKey = masterKey;
        juce::DynamicObject::Ptr o = new juce::DynamicObject();
        o->setProperty ("p", m.present);
        o->setProperty ("w", m.width);
        o->setProperty ("l", m.length);
        o->setProperty ("h", m.height);
        o->setProperty ("a", m.absorption);
        web.emitEventIfBrowserIsVisible ("master", juce::var (o.get()));
    }

    // 3) vu-metre de sortie 2.0 + niveau d'entree
    juce::Array<juce::var> s;
    s.add (outMeterL.load());
    s.add (outMeterR.load());
    juce::DynamicObject::Ptr o = new juce::DynamicObject();
    o->setProperty ("s", s);
    o->setProperty ("l", inMeter.load());
    web.emitEventIfBrowserIsVisible ("meters", juce::var (o.get()));
}
#endif

void SawtchPannerProcessor::getStateInformation (juce::MemoryBlock& destData)
{
    auto state = apvts.copyState();
    if (auto xml = state.createXml())
        copyXmlToBinary (*xml, destData);
}

void SawtchPannerProcessor::setStateInformation (const void* data, int sizeInBytes)
{
    if (auto xml = getXmlFromBinary (data, sizeInBytes))
        if (xml->hasTagName (apvts.state.getType()))
            apvts.replaceState (juce::ValueTree::fromXml (*xml));
}

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter()
{
    return new SawtchPannerProcessor();
}
