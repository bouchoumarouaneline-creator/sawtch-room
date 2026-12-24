#include "PannerProcessor.h"
#include <HrtfData.h>

juce::AudioProcessorValueTreeState::ParameterLayout SawtchPannerProcessor::createLayout()
{
    juce::AudioProcessorValueTreeState::ParameterLayout layout;
    sawtchui::addFloatParams (layout, sawtchui::kObjectParams, 4);
    sawtchui::addFloatParams (layout, sawtchui::kRoomParams, 4);
    layout.add (std::make_unique<juce::AudioParameterBool> (juce::ParameterID { "bypass", 1 }, "Bypass", false));
    // mono/stereo = objet ; tout format multicanal = bed (ambiance), sauf si l'utilisateur choisit OBJECT
    layout.add (std::make_unique<juce::AudioParameterBool> (juce::ParameterID { "bedMode", 2 }, "Bed Mode", true));
    sawtchui::addFloatParams (layout, sawtchui::kBedParams, 4, 2);
    layout.add (std::make_unique<juce::AudioParameterBool> (juce::ParameterID { "roomOnly", 2 }, "Room Only", false));
    sawtchui::addFloatParams (layout, &sawtchui::kLfeParam, 1, 3);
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
    pBedMode = apvts.getRawParameterValue ("bedMode");
    pBedAz = apvts.getRawParameterValue ("bedAzimuth");
    pBedEl = apvts.getRawParameterValue ("bedElevation");
    pBedDist = apvts.getRawParameterValue ("bedDistance");
    pBedMix = apvts.getRawParameterValue ("bedRoomMix");
    pRoomOnly = apvts.getRawParameterValue ("roomOnly");
    pLfe = apvts.getRawParameterValue ("lfeSend");

    hrtf = sawtch::HrtfBank::get (HrtfData::hrtf_sadie_d2_48k_bin, (size_t) HrtfData::hrtf_sadie_d2_48k_binSize, 48000.0, true);
    hrtfOk = hrtf != nullptr;
    jassert (hrtfOk);

    apvts.state.setProperty ("tone", 1, nullptr);
    apvts.state.setProperty ("distLaw", kDistanceLaw, nullptr);
    apvts.state.setProperty ("bedLaw", 1, nullptr);
    regId = sawtch::Registry::makeId();
    slot = registry.acquire (regId);
    trackName = "Object " + juce::String (slot + 1);
    trackColour = sawtchui::kPalette[(size_t) juce::jmax (0, slot.load()) % 12];
    registry.setName (slot, regId, trackName.toRawUTF8(), trackColour);

    setLatencySamples (sawtch::SpatialEngine::kLatency);
    startTimerHz (10);
}

SawtchPannerProcessor::~SawtchPannerProcessor()
{
    stopTimer();
    engine.stop();
    releaseBedSlots();
    registry.release (slot, regId);
    const juce::ScopedLock sl (trackLock);
    channelUse->change (channelInfo.uid, {});
    channelInfo.uid.clear();
}

double SawtchPannerProcessor::getTailLengthSeconds() const
{
    if (pRoomOnly != nullptr && roomOnlyOn()) return 3.0;
    return (pMix != nullptr && (bedModeOn() ? pBedMix : pMix)->load() > 0.5f) ? 3.0 : 0.0;
}

bool SawtchPannerProcessor::isBusesLayoutSupported (const BusesLayout& layouts) const
{
    const auto& in = layouts.getMainInputChannelSet();
    const auto& out = layouts.getMainOutputChannelSet();
    const bool inSimple = in == juce::AudioChannelSet::mono() || in == juce::AudioChannelSet::stereo();
    // AU seulement : si toutes les entrees de 1 a 16 canaux vont vers le stereo, JUCE annonce "n'importe quelle entree"
    // pour chaque sortie (donc 4 -> 5, refuse plus bas) et auval echoue. Sans le 9.0.6 (15 canaux), il annonce la vraie liste.
    if (wrapperType == wrapperType_AudioUnit && in.size() == 15)
        return false;
    if (out == juce::AudioChannelSet::stereo())
        return inSimple || sawtchlay::isBed (in);   // objet -> binaural, ou bed (tout format multicanal) -> binaural
    if (! sawtchlay::isBed (out))
        return false;
    if (inSimple || in == out)   // objet -> haut-parleurs (VBAP) ; ou piste multicanal : meme format en entree et en sortie
        return true;
    // panner de voie : la piste garde son format (5.1), la sortie est celle du bus (7.1.4). Pas en AU : aucun DAW ne le demande.
    return wrapperType != wrapperType_AudioUnit && sawtchlay::isBed (in);
}

void SawtchPannerProcessor::updateTrackProperties (const TrackProperties& properties)
{
    const juce::ScopedLock sl (trackLock);
    if (properties.name.isNotEmpty())
        trackName = properties.name;
    if (! properties.colour.isTransparent())
        trackColour = properties.colour.getARGB() | 0xff000000u;
    registry.setName (slot, regId, trackName.toRawUTF8(), trackColour);
    nameBedSlots();
}

// VST3 : la fiche de la voie, tout ce que le DAW en dit
void SawtchPannerProcessor::setChannelInfo (const sawtchui::ChannelInfo& info)
{
    {
        const juce::ScopedLock sl (trackLock);
        if (info.uid != channelInfo.uid) channelUse->change (channelInfo.uid, info.uid);
        channelInfo = info;
    }
    channelOrder.store (info.order());
    TrackProperties p;
    p.name = info.name;
    p.colour = juce::Colour (info.colour);
    updateTrackProperties (p);
}

// nouveau format de piste (vide = mono / stereo)
void SawtchPannerProcessor::setBedLayout (const juce::AudioChannelSet& set)
{
    const juce::ScopedLock sl (trackLock);
    if (set != bedSet)
    {
        releaseBedSlots();
        bedSet = set;
        const auto spk = sawtchlay::speakersFor (set);
        bedCount = set.isDisabled() ? 0 : juce::jmin (16, (int) spk.size());
        for (int i = 0; i < bedCount; ++i)
        {
            bedSpk[i] = spk[(size_t) i];
            bedLabel[i] = juce::AudioChannelSet::getAbbreviatedChannelTypeName (set.getTypeOfChannel (i));
        }
    }
    updateBedSlots();
}

// Un objet par haut-parleur en mode BED seulement, et tant que les autres pistes gardent de la place ;
// sinon la piste reste un seul objet.
void SawtchPannerProcessor::updateBedSlots()
{
    const juce::ScopedLock sl (trackLock);
    if (slot < 0)   // registre plein a l'ouverture : on reessaie
    {
        slot = registry.acquire (regId);
        registry.setName (slot, regId, trackName.toRawUTF8(), trackColour);
    }
    const bool want = bedCount > 0 && slot >= 0 && bedModeOn() && ! roomOnlyOn();
    if (bedPublished > 0)
    {
        if (! want || registry.freeSlots() < kTooFew)
            releaseBedSlots();
    }
    else if (want && registry.freeSlots() >= bedCount - 1 + kKeepFree)
    {
        bedSlot[0] = slot.load();
        for (int i = 1; i < bedCount; ++i)
            bedSlot[i] = registry.acquire (regId + (std::uint64_t) i);
        bedPublished = bedCount;
        nameBedSlots();
    }
}

void SawtchPannerProcessor::releaseBedSlots()
{
    const int n = bedPublished.exchange (0);
    if (n == 0) return;
    for (int i = 1; i < n; ++i)
        registry.release (bedSlot[i], regId + (std::uint64_t) i);
    registry.setName (slot, regId, trackName.toRawUTF8(), trackColour);
}

void SawtchPannerProcessor::nameBedSlots()
{
    for (int i = 0; i < bedPublished; ++i)
    {
        // c'est le nom de la piste qu'on raccourcit (31 octets au plus), jamais le haut-parleur : 8D ROOM en deduit le format
        const juce::String tail = " " + bedLabel[i];
        juce::String nm = trackName;
        while (nm.isNotEmpty() && nm.getNumBytesAsUTF8() + tail.getNumBytesAsUTF8() > 31)
            nm = nm.dropLastCharacters (1);
        nm += tail;
        registry.setName (bedSlot[i], regId + (std::uint64_t) i, nm.toRawUTF8(), trackColour);
    }
}

// un objet par canal du bed, a la place du haut-parleur (tourne / monte avec les reglages BED, comme le son : BedMotion)
void SawtchPannerProcessor::publishBed (int count, float roomLevel)
{
    const bool canLift = getTotalNumOutputChannels() == 2 || outHasTop.load();
    int inRoom = 0;
    for (int i = 0; i < count; ++i)
        inRoom += bedSpk[i].lfe ? 0 : 1;
    const std::uint32_t order = channelOrder.load() << 16;
    roomLevel /= std::sqrt ((float) juce::jmax (1, inRoom));   // 8D ROOM additionne les puissances de tous les objets
    const float rot = pBedAz->load(), lift = canLift ? pBedEl->load() : 0.0f, dist = pBedDist->load();
    const float mix = pBedMix->load();
    const std::uint32_t lfeFlags = (std::uint32_t) juce::roundToInt (lfeAmount() * 100.0f) << 8;
    for (int i = 0; i < count; ++i)
    {
        const auto& d = bedSpk[i];
        const float az = d.lfe ? 0.0f : std::remainder (rot - d.az, 360.0f);   // interface : + = droite ; fait le tour complet
        const float el = d.lfe ? -30.0f : juce::jlimit (-90.0f, 90.0f, d.el + lift);
        registry.publish (bedSlot[i], regId + (std::uint64_t) i, az, el, dist, bedLv[i], d.lfe ? 0.0f : roomLevel, d.lfe ? 0.0f : mix,
                          order | (i == 0 ? 4u | lfeFlags : 12u));   // bit2 = haut-parleur d'un bed, bit3 = pas le premier (une seule piste)
    }
}

void SawtchPannerProcessor::prepareToPlay (double sampleRate, int samplesPerBlock)
{
    const juce::ScopedLock prepareGuard (prepareLock);
    sawtchlic::License::get().reloadIfInvalid();
    sampleRateHz = sampleRate;
    maxBlock = juce::jmax (1, samplesPerBlock);

    engine.stop();  // le thread de fond utilise hrtf : on l'arrete avant de le modifier
    if (hrtfOk)
    {
        toneInUse = wantedTone();
        if (auto set = sawtch::HrtfBank::get (HrtfData::hrtf_sadie_d2_48k_bin, (size_t) HrtfData::hrtf_sadie_d2_48k_binSize, sampleRate, toneInUse))
            hrtf = set;
        engine.prepare (hrtf.get(), sampleRate, maxBlock);
    }

    for (auto* v : { &inL, &inR, &dryL, &dryR, &outL, &outR })
        v->assign ((size_t) maxBlock, 0.0f);

    dryDelayL.prepare (sawtch::SpatialEngine::kLatency);
    dryDelayR.prepare (sawtch::SpatialEngine::kLatency);

    wet.reset (sampleRate, 0.02);
    wet.setCurrentAndTargetValue (pBypass->load() > 0.5f ? 0.0f : 1.0f);
    stW.reset (sampleRate, 0.03);   stW.setCurrentAndTargetValue (0.0f);
    stPan.reset (sampleRate, 0.02); stPan.setCurrentAndTargetValue (0.0f);
    srcGain.reset (sampleRate, 0.02);
    srcGain.setCurrentAndTargetValue (sawtch::DistanceLaw::source (distLaw, pDist->load()) * sawtch::DistanceLaw::stereo (distLaw, getTotalNumInputChannels() > 1));
    stGain.reset (sampleRate, 0.02); stGain.setCurrentAndTargetValue (1.0f);
    speakerChannels = bedChannels = 0;
    adapting = isAdapting();
    readBedLaw();
    bedLawInUse = bedLaw;
    outHasTop = false;
    for (auto& d : sawtchlay::speakersFor (getChannelLayoutOfBus (false, 0))) outHasTop = outHasTop || d.el > 30.0f;
    lfeInCh = -1;
    if (hasBedInput())
    {
        const auto in = sawtchlay::speakersFor (getChannelLayoutOfBus (true, 0));
        for (int c = (int) in.size(); --c >= 0;) if (in[(size_t) c].lfe) lfeInCh = c;
        if (adapting)
        {
            sawtch::VbapRenderer v;
            v.setLayout (sawtchlay::speakersFor (getChannelLayoutOfBus (false, 0)));
            bedMap.set (in, v, bedLawInUse == 0);
        }
        modeCopy.setSize (juce::jmax (getTotalNumInputChannels(), getTotalNumOutputChannels()), maxBlock);
    }
    gainsInit = false;
    if (getTotalNumOutputChannels() > 2 && hrtfOk)          // objet -> haut-parleurs
    {
        vbap.setLayout (sawtchlay::speakersFor (getChannelLayoutOfBus (false, 0)));
        speakerChannels = vbap.numChannels();
        speakerRoom.prepare (&vbap, sampleRate);
        roomIn.assign ((size_t) maxBlock, 0.0f);
        airCut = 20000.0f;
        airL = airR = 0.0f;
    }
    else if (getTotalNumInputChannels() > 2 && hrtfOk)      // bed -> binaural
    {
        auto spk = sawtchlay::speakersFor (getChannelLayoutOfBus (true, 0));
        spk[0].lfe = spk[1].lfe = true;   // L/R passent par le moteur d'objet : pas de HRTF fixe pour eux (entree nulle)
        bedBinaural.prepare (hrtf.get(), sampleRate, maxBlock, spk);
        bedL.assign ((size_t) maxBlock, 0.0f);
        bedR.assign ((size_t) maxBlock, 0.0f);
        bedZero.assign ((size_t) maxBlock, 0.0f);
        bedDelayL.prepare (sawtch::SpatialEngine::kLatency);   // aligne le bed sur l'objet
        bedDelayR.prepare (sawtch::SpatialEngine::kLatency);
        bedChannels = (int) spk.size();
    }
    if (hasBedInput() && hrtfOk)
    {
        const auto outSpk = sawtchlay::speakersFor (getChannelLayoutOfBus (false, 0));
        bedMotion.prepare (sawtchlay::speakersFor (getChannelLayoutOfBus (true, 0)), speakerChannels > 0 ? nullptr : hrtf.get(),
                           sampleRate, maxBlock, sawtch::SpatialEngine::kLatency, adapting ? &outSpk : nullptr, bedLawInUse == 0);
        bedRunning = fixedBedIdle = false;
    }
    lfeOut = -1;
    if (speakerChannels > 0)
        for (int c = speakerChannels; --c >= 0;)
            if (vbap.layout()[(size_t) c].lfe) lfeOut = c;   // le premier LFE
    restBuf.assign (adapting ? (size_t) (16 * maxBlock) : 0, 0.0f);
    lfeSend.prepare (sampleRate);
    lfeBuf.assign ((size_t) maxBlock, 0.0f);
    lfeRunning = false;
    lfeGain.reset (sampleRate, 0.02);
    lfeGain.setCurrentAndTargetValue (lfeAmount());
    setBedLayout (hasBedInput() && hrtfOk ? getChannelLayoutOfBus (true, 0) : juce::AudioChannelSet());
    modeMix.reset (sampleRate, 0.03);
    modeMix.setCurrentAndTargetValue (bedModeOn() ? 1.0f : 0.0f);
    // le chemin haut-parleurs n'a pas la latence du convolueur de salle
    setLatencySamples (speakerChannels > 0 ? 0 : sawtch::SpatialEngine::kLatency);
    const bool wasDown = toneDip.exchange (false);
    toneFade.reset (sampleRate, 0.03);
    toneFade.setCurrentAndTargetValue (wasDown ? 0.0f : 1.0f);
    toneHold.store (wasDown ? (int) (sampleRate * 0.02) : 0);
    prepared = true;
}

// Thread message. Timbre change dans le projet : on descend le son, puis (au passage suivant) on change de HRTF.
// now : projet qu'on ouvre, sans attendre. Sortie haut-parleurs : pas de HRTF, mais la place de Ls/Rs ("bedLaw") peut changer.
void SawtchPannerProcessor::followTone (bool now)
{
    const juce::ScopedLock guard (prepareLock);
    const bool same = speakerChannels > 0 ? ! adapting || bedLaw == bedLawInUse : wantedTone() == toneInUse;
    if (! prepared || ! hrtfOk || same) { toneDip.store (false); return; }
    if (! now && ! toneDip.exchange (true)) return;
    // calcule avant la coupure : prepareToPlay le retrouve tout pret
    const auto ready = sawtch::HrtfBank::get (HrtfData::hrtf_sadie_d2_48k_bin, (size_t) HrtfData::hrtf_sadie_d2_48k_binSize, sampleRateHz, wantedTone());
    toneDip.store (true);
    suspendProcessing (true);
    prepareToPlay (sampleRateHz, maxBlock);
    suspendProcessing (false);
}

void SawtchPannerProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&)
{
    render (buffer);
    const int hold = toneHold.load();
    toneFade.setTargetValue (toneDip.load() || hold > 0 ? 0.0f : 1.0f);
    if (hold > 0) toneHold.store (juce::jmax (0, hold - buffer.getNumSamples()));
    if (toneFade.isSmoothing() || toneFade.getTargetValue() < 1.0f)
        toneFade.applyGain (buffer, buffer.getNumSamples());
}

sawtch::SpatialEngine::RoomSpec SawtchPannerProcessor::currentRoom (const sawtch::MasterInfo& master) const
{
    sawtch::SpatialEngine::RoomSpec room;
    room.ly = master.present ? master.width : pWidth->load();       // largeur
    room.lx = master.present ? master.length : pLength->load();     // longueur (axe avant)
    room.lz = master.present ? master.height : pHeight->load();
    room.alpha = master.present ? master.absorption : pAbs->load();
    return room;
}

void SawtchPannerProcessor::render (juce::AudioBuffer<float>& buffer)
{
    juce::ScopedNoDenormals noDenormals;

    const int n = buffer.getNumSamples();
    const int numIn = getTotalNumInputChannels();
    const bool stereoIn = numIn > 1;

    if (buffer.getNumChannels() < 2)
        return;
    sawtchui::removeBadSamples (buffer, numIn);

    if (getTotalNumOutputChannels() > 2 || numIn > 2)      // piste multicanal : chemins dedies
    {
        if (! hrtfOk || ! sawtchlic::License::get().isValid())
        {
            if (numIn > 2 && numIn == getTotalNumOutputChannels())
            {
                if (adapting) convertBed (buffer);             // meme nombre de canaux, autre format
                return;                                        // meme layout : le bed passe tel quel
            }
            if (numIn > 2 && getTotalNumOutputChannels() > 2)
            {
                convertBed (buffer);
                return;
            }
            for (int c = 2; c < buffer.getNumChannels(); ++c)
                buffer.clear (c, 0, n);
            if (numIn == 1)
                buffer.copyFrom (1, 0, buffer, 0, 0, n);
            passDry (buffer);
            return;
        }
        const int prepared = getTotalNumOutputChannels() > 2 ? speakerChannels : bedChannels;
        const int wanted = getTotalNumOutputChannels() > 2 ? getTotalNumOutputChannels() : numIn;
        if (prepared != wanted || prepared > 16 || buffer.getNumChannels() < prepared)
        {
            buffer.clear();   // layout non prepare : silence plutot que bruit
            return;
        }
        if (hasBedInput())
        {
            const float dec = std::exp (-(float) n / (float) (sampleRateHz * 0.3));   // niveau de chaque canal du bed (affiche dans 8D ROOM)
            for (int ch = 0; ch < juce::jmin (16, numIn); ++ch)
            {
                const float* x = buffer.getReadPointer (ch);
                double s = 0.0;
                for (int i = 0; i < n; ++i) s += (double) x[i] * x[i];
                bedLv[ch] = juce::jmax (sawtchui::toMeter ((float) std::sqrt (s / juce::jmax (1, n))), bedLv[ch] * dec);
            }
        }
        processMultichannel (buffer);
        finishMeters (n);
        return;
    }

    if (! hrtfOk || ! sawtchlic::License::get().isValid())  // securite : sans HRTF ou sans licence on laisse passer le son
    {
        if (! stereoIn)
            buffer.copyFrom (1, 0, buffer, 0, 0, n);
        passDry (buffer);
        return;
    }
    processBinaural (buffer, true);
    finishMeters (n);
}

// sans licence : le son passe tel quel, mais avec la latence annoncee au DAW (sinon la piste est en avance sur les autres)
void SawtchPannerProcessor::passDry (juce::AudioBuffer<float>& buffer)
{
    if (getLatencySamples() == 0) return;
    float* l = buffer.getWritePointer (0);
    float* r = buffer.getWritePointer (1);
    for (int i = 0; i < buffer.getNumSamples(); ++i)
    {
        l[i] = dryDelayL.process (l[i]);
        r[i] = dryDelayR.process (r[i]);
    }
}

void SawtchPannerProcessor::convertBed (juce::AudioBuffer<float>& buffer)
{
    const int nIn = getTotalNumInputChannels(), nOut = getTotalNumOutputChannels(), size = modeCopy.getNumSamples();
    if (! adapting || size < 1 || nIn > modeCopy.getNumChannels() || juce::jmax (nIn, nOut) > juce::jmin (16, buffer.getNumChannels()))
    {
        buffer.clear();
        return;
    }
    for (int start = 0; start < buffer.getNumSamples(); start += size)
    {
        const int m = juce::jmin (size, buffer.getNumSamples() - start);
        for (int c = 0; c < nIn; ++c) modeCopy.copyFrom (c, 0, buffer, c, start, m);
        buffer.clear (start, m);
        for (int s = 0; s < nIn; ++s)
            for (int c = 0; c < nOut; ++c)
                if (bedMap.g[s][c] != 0.0f) buffer.addFrom (c, start, modeCopy, s, 0, m, bedMap.g[s][c]);
    }
}

// piste multicanal, avec l'envoi LFE : la copie des graves est prise a l'entree et ajoutee au LFE de la sortie
void SawtchPannerProcessor::processMultichannel (juce::AudioBuffer<float>& buffer)
{
    const auto run = [this] (juce::AudioBuffer<float>& b)
    {
        if (hasBedInput()) processModes (b);
        else processSpeakers (b);
    };
    lfeGain.setTargetValue (lfeAmount());
    const int out = lfeOut;
    if (out < 0 || (! lfeGain.isSmoothing() && lfeGain.getTargetValue() <= 0.0f))
    {
        lfeRunning = false;
        run (buffer);
        return;
    }
    if (! lfeRunning) lfeSend.reset();
    lfeRunning = true;

    const int n = buffer.getNumSamples(), numIn = juce::jmin (16, getTotalNumInputChannels());
    const int lfeIn = lfeInCh;   // le LFE de la piste, s'il y en a un : deja dans la sortie, on n'en fait pas de copie
    double sum = 0.0;
    for (int start = 0; start < n; start += maxBlock)
    {
        const int m = juce::jmin (maxBlock, n - start);
        juce::AudioBuffer<float> part (buffer.getArrayOfWritePointers(), buffer.getNumChannels(), start, m);   // vue : aucune allocation
        lfeSend.process (part.getArrayOfReadPointers(), numIn, lfeIn, lfeBuf.data(), m);
        run (part);
        float* o = part.getWritePointer (out);
        for (int i = 0; i < m; ++i)
        {
            o[i] += lfeBuf[(size_t) i] * lfeGain.getNextValue();
            sum += (double) o[i] * o[i];
        }
    }
    if (lfeIn >= 0)   // niveau du LFE affiche dans 8D ROOM : ce qui sort vraiment
        bedLv[lfeIn] = juce::jmax (sawtchui::toMeter ((float) std::sqrt (sum / juce::jmax (1, n))), bedLv[lfeIn]);
}

// piste multicanal en entree : OBJECT (L/R seulement), BED (tout), ou un fondu entre les deux
void SawtchPannerProcessor::processModes (juce::AudioBuffer<float>& buffer)
{
    modeMix.setTargetValue (bedModeOn() ? 1.0f : 0.0f);
    const int n = buffer.getNumSamples();
    const int channels = juce::jmin (buffer.getNumChannels(), modeCopy.getNumChannels());
    const auto object = [this] (juce::AudioBuffer<float>& b, bool withBed)
    {
        if (speakerChannels > 0) processSpeakers (b);
        else processBinaural (b, withBed);
    };

    if (! modeMix.isSmoothing() && modeMix.getTargetValue() < 0.5f)
    {
        bedRunning = false;
        object (buffer, true);
        return;
    }
    for (int start = 0; start < n; start += maxBlock)
    {
        const int m = juce::jmin (maxBlock, n - start);
        juce::AudioBuffer<float> out (buffer.getArrayOfWritePointers(), channels, start, m);   // vues : aucune allocation
        juce::AudioBuffer<float> copy (modeCopy.getArrayOfWritePointers(), channels, 0, m);
        for (int c = 0; c < channels; ++c)
            copy.copyFrom (c, 0, out, c, 0, m);
        if (! bedRunning)
        {
            bedMotion.restart (modeMix.isSmoothing());
            bedRunning = true;
        }
        const bool fading = modeMix.isSmoothing();
        if (fading && fixedBedIdle && bedChannels > 0)   // retour vers OBJECT : pas de vieux son dans les HRTF fixes
        {
            bedBinaural.reset();
            for (int i = 0; i < sawtch::SpatialEngine::kLatency; ++i) { bedDelayL.process (0.0f); bedDelayR.process (0.0f); }
        }
        fixedBedIdle = ! fading;
        const auto before = sums;
        object (copy, fading);
        if (! fading) sums = before;      // l'objet est muet : il ne compte pas dans les niveaux
        processBedMode (out);
        if (fading)
            for (int i = 0; i < m; ++i)
            {
                const float w = modeMix.getNextValue();
                for (int c = 0; c < channels; ++c)
                    out.setSample (c, i, w * out.getSample (c, i) + (1.0f - w) * copy.getSample (c, i));
            }
    }
}

void SawtchPannerProcessor::processBedMode (juce::AudioBuffer<float>& buffer)
{
    const auto master = registry.readMaster();
    const auto room = currentRoom (master);
    // bypass = reglages neutres : haut-parleurs, le bed ressort tel quel ; stereo, simple ecoute binaurale du bed
    const bool on = pBypass->load() < 0.5f;
    bedMotion.setAir (sawtch::DistanceLaw::air (distLaw));   // reference du bed : 1 m, sa valeur de depart
    if (roomOnlyOn())   // la salle seule, a 100 %, chaque canal depuis sa place ; bypass = silence (le son direct passe par les pistes)
        bedMotion.setParams (0.0f, 0.0f, 1.0f, room.lx, room.ly, room.lz, room.alpha, on ? 1.0f : 0.0f,
                             master.present && master.outputMode == 1, true);
    else
        bedMotion.setParams (on ? -pBedAz->load() : 0.0f, on ? pBedEl->load() : 0.0f, on ? pBedDist->load() : 1.0f,
                         room.lx, room.ly, room.lz, room.alpha, on ? pBedMix->load() * 0.01f : 0.0f,
                         master.present && master.outputMode == 1);
    const auto lv = bedMotion.process (buffer.getArrayOfWritePointers(), buffer.getNumSamples());
    sums.in += lv.in;
    sums.left += lv.left;
    sums.right += lv.right;
    sums.room += lv.room;
    if (speakerChannels == 0)
        for (int c = 2; c < buffer.getNumChannels(); ++c)
            buffer.clear (c, 0, buffer.getNumSamples());
}

// niveaux pour l'interface et pour le Master (0..1)
void SawtchPannerProcessor::finishMeters (int numSamples)
{
    const float blockDecay = std::exp (-(float) numSamples / (float) (sampleRateHz * 0.3));
    const auto meter = [&] (double sum, float& state, std::atomic<float>& dest)
    {
        state = juce::jmax (sawtchui::toMeter ((float) std::sqrt (sum / juce::jmax (1, numSamples))), state * blockDecay);
        dest.store (state, std::memory_order_relaxed);
    };
    meter (sums.in, sIn, inMeter);
    meter (sums.left, sOutL, outMeterL);
    meter (sums.right, sOutR, outMeterR);
    meter (sums.room, sRoom, roomMeter);
    sums = {};
    lastAudioMs.store (sawtch::Registry::nowMs(), std::memory_order_relaxed);
    publishNow (sIn, sRoom);
}

// objet -> stereo (HRTF + salle) ; withBed : ajoute les canaux 3..N du bed, fixes
void SawtchPannerProcessor::processBinaural (juce::AudioBuffer<float>& buffer, bool withBed)
{
    const int n = buffer.getNumSamples();
    const bool stereoIn = getTotalNumInputChannels() > 1;
    withBed = withBed && bedChannels > 0;

    const float az = pAz->load(), el = pEl->load(), dist = pDist->load();
    const float mix = pMix->load() * 0.01f;

    // si SAWTCH 8D ROOM est present, c'est lui qui impose la salle (tous les objets dans la meme piece)
    const auto master = registry.readMaster();
    const auto room = currentRoom (master);

    // l'interface utilise + = droite ; la HRTF (SOFA) utilise + = gauche
    engine.setOffline (isNonRealtime());  // bounce/export : la salle est construite en synchrone (resultat reproductible)
    engine.setStereo (stereoIn, 30.0f);
    const int law = distLaw.load();
    float inRoom = dist;   // la salle garde l'objet entre ses murs
    if (law > 1 && mix > 0.001f) inRoom = juce::jmin (dist, sawtch::wallDistance (room.lx, room.ly, room.lz, -az, el));
    const float eff = mix > 0.001f ? sawtch::fitDistance (room.lx, room.ly, room.lz, -az, el, inRoom) : dist;
    srcGain.setTargetValue (sawtch::DistanceLaw::source (law, eff) * sawtch::DistanceLaw::stereo (law, stereoIn));
    const float dryGain = sawtch::DistanceLaw::bypass (law, stereoIn);
    engine.setAir (sawtch::DistanceLaw::air (law));
    engine.setParams (-az, el, inRoom, room, mix);
    wet.setTargetValue (pBypass->load() > 0.5f ? 0.0f : 1.0f);

    // Mixdown choisi sur le 8D ROOM : 0 = binaural (HRTF + salle), 1 = stereo classique (pan a puissance constante)
    const bool stereoMode = master.present && master.outputMode == 1;
    stW.setTargetValue (stereoMode ? 1.0f : 0.0f);
    stPan.setTargetValue (std::sin (juce::degreesToRadians (az)));        // + = droite, devant/derriere replies
    stGain.setTargetValue (sawtch::DistanceLaw::source (law, dist) / juce::jmax (dist, 0.25f));
    const bool needBinaural = ! (stW.getTargetValue() > 0.5f && ! stW.isSmoothing());

    double sumIn = 0.0, sumOL = 0.0, sumOR = 0.0;

    for (int start = 0; start < n; start += maxBlock)
    {
        const int m = juce::jmin (maxBlock, n - start);
        float* chL = buffer.getWritePointer (0) + start;
        float* chR = buffer.getWritePointer (1) + start;

        if (withBed)   // canaux 3..N du bed : haut-parleurs virtuels fixes
        {
            const float* ins[16];
            for (int c = 0; c < bedChannels; ++c)
                ins[c] = c < 2 ? bedZero.data() : buffer.getReadPointer (c) + start;
            bedBinaural.process (ins, bedL.data(), bedR.data(), m);
        }

        for (int i = 0; i < m; ++i)
        {
            const float l = chL[i];
            const float r = stereoIn ? chR[i] : l;
            const float src = srcGain.getNextValue();
            inL[(size_t) i] = src * l;
            inR[(size_t) i] = src * r;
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
            float l = w * pl + (1.0f - w) * dryGain * dryL[(size_t) i];
            float r = w * pr + (1.0f - w) * dryGain * dryR[(size_t) i];
            if (withBed)
            {
                l += bedDelayL.process (bedL[(size_t) i]);
                r += bedDelayR.process (bedR[(size_t) i]);
            }
            chL[i] = l;
            chR[i] = r;
            sumOL += (double) l * l;
            sumOR += (double) r * r;
        }
    }

    if (bedChannels > 0)
        for (int c = 2; c < buffer.getNumChannels(); ++c)
            buffer.clear (c, 0, n);

    sums.in += sumIn;
    sums.left += sumOL;
    sums.right += sumOR;
    sums.room += (double) engine.roomLevel() * engine.roomLevel() * n;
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
    float dist = pDist->load();
    const float mix = pMix->load() * 0.01f;
    const auto room = currentRoom (registry.readMaster());
    const bool stereoIn = nIn > 1;
    const bool keepBed = nIn > 2 && ! adapting;   // insert sur piste multicanal : L/R = objet, le reste est conserve
    const float spread = 30.0f;

    // distance : memes lois que le binaural (DistanceLaw : gain 1/d et absorption de l'air)
    const int law = distLaw.load();
    if (law > 1 && mix > 0.001f) dist = juce::jmin (dist, sawtch::wallDistance (room.lx, room.ly, room.lz, az, el));
    const float eff = mix > 0.001f ? sawtch::fitDistance (room.lx, room.ly, room.lz, az, el, dist) : dist;
    const float source = sawtch::DistanceLaw::source (law, eff) * sawtch::DistanceLaw::stereo (law, stereoIn);
    const float dryGain = sawtch::DistanceLaw::bypass (law, stereoIn);
    const float distGain = source / juce::jmax (eff, 0.25f);
    const float cutTarget = sawtch::DistanceLaw::cutoff (eff, sawtch::DistanceLaw::air (law));
    srcGain.setTargetValue (source);
    vbap.gains (stereoIn ? az + spread : az, el, tgtGA);
    if (stereoIn)
        vbap.gains (az - spread, el, tgtGB);
    const float norm = distGain * (stereoIn ? 0.7071f : 1.0f);
    for (int c = 0; c < nOut; ++c)
    {
        tgtGA[c] *= norm;
        tgtGB[c] = stereoIn ? tgtGB[c] * norm : 0.0f;
    }
    if (! gainsInit)
    {
        for (int c = 0; c < 16; ++c) { curGA[c] = tgtGA[c]; curGB[c] = tgtGB[c]; }
        airCut = cutTarget;
        gainsInit = true;
    }
    speakerRoom.setParams (az, el, dist, room.lx, room.ly, room.lz, room.alpha, mix);
    wet.setTargetValue (pBypass->load() > 0.5f ? 0.0f : 1.0f);

    const auto& spk = vbap.layout();
    double sumIn = 0.0, sumOL = 0.0, sumOR = 0.0, sumRoom = 0.0;
    for (int start = 0; start < n; start += maxBlock)
    {
        const int m = juce::jmin (maxBlock, n - start);
        const float* a = buffer.getReadPointer (0) + start;
        const float* b = stereoIn ? buffer.getReadPointer (1) + start : a;
        airCut += (1.0f - std::exp (-(float) m / (float) (sampleRateHz * 0.02))) * (cutTarget - airCut);
        const float k = airCut < 17000.0f ? std::exp (-6.2831853f * airCut / (float) sampleRateHz) : 0.0f;
        for (int i = 0; i < m; ++i)
        {
            dryL[(size_t) i] = a[i];
            dryR[(size_t) i] = b[i];
            const float mo = 0.5f * (a[i] + b[i]);
            roomIn[(size_t) i] = mo;
            sumIn += (double) mo * mo;
            airL = (1.0f - k) * a[i] + k * airL;
            airR = (1.0f - k) * b[i] + k * airR;
            inL[(size_t) i] = airL;
            inR[(size_t) i] = airR;
        }
        if (adapting)                               // les canaux gardes, a convertir au format de la sortie
            for (int c = 2; c < juce::jmin (16, nIn); ++c)
                std::copy_n (buffer.getReadPointer (c) + start, m, restBuf.data() + c * maxBlock);

        // canaux gardes (bed) : l'objet s'ajoute au signal d'origine ; les autres repartent de zero
        float* outs[16];
        for (int c = 0; c < nOut; ++c)
        {
            outs[c] = buffer.getWritePointer (c) + start;
            if (! (keepBed && c >= 2))
                std::fill (outs[c], outs[c] + m, 0.0f);
        }
        if (adapting)
            for (int s = 2; s < juce::jmin (16, nIn); ++s)
                for (int c = 0; c < nOut; ++c)
                    if (bedMap.g[s][c] != 0.0f)
                        juce::FloatVectorOperations::addWithMultiply (outs[c], restBuf.data() + s * maxBlock, bedMap.g[s][c], m);

        // enveloppe de bypass (20 ms) : appliquee a l'entree directe et a la salle, jamais au bed
        for (int i = 0; i < m; ++i)
        {
            const float w = wet.getNextValue();
            inL[(size_t) i] *= w;
            inR[(size_t) i] *= w;
            roomIn[(size_t) i] *= w * srcGain.getNextValue();
            dryL[(size_t) i] *= (1.0f - w) * dryGain;
            dryR[(size_t) i] *= (1.0f - w) * dryGain;
        }

        for (int c = 0; c < nOut; ++c)
        {
            const float a0 = curGA[c], b0 = curGB[c], da = tgtGA[c] - a0, db = tgtGB[c] - b0;
            float* o = outs[c];
            double e = 0.0;
            for (int i = 0; i < m; ++i)
            {
                const float t = (float) (i + 1) / (float) m;   // rampe lineaire sur le bloc (pas de clic)
                const float v = (a0 + da * t) * inL[(size_t) i] + (b0 + db * t) * inR[(size_t) i];
                o[i] += v;
                e += (double) v * v;
            }
            if (spk[(size_t) c].az >= 0.0f) sumOL += e;
            if (spk[(size_t) c].az <= 0.0f) sumOR += e;
            curGA[c] = tgtGA[c];
            curGB[c] = tgtGB[c];
        }
        sumRoom += speakerRoom.process (roomIn.data(), outs, m);
        for (int i = 0; i < m; ++i)
        {
            outs[0][i] += dryL[(size_t) i];
            outs[1][i] += dryR[(size_t) i];
        }
    }

    sums.in += sumIn;
    sums.left += sumOL;
    sums.right += sumOR;
    sums.room += sumRoom;
}

void SawtchPannerProcessor::publishNow (float level, float roomLevel)
{
    const std::uint32_t flags = (getTotalNumInputChannels() > 1 ? 2u : 0u) | ((std::uint32_t) juce::roundToInt (lfeAmount() * 100.0f) << 8) | (channelOrder.load() << 16);
    if (roomOnlyOn())
    {
        registry.publish (slot, regId, 0.0f, 0.0f, 1.0f, level, roomLevel, 100.0f, flags);
        return;
    }
    const bool bed = bedModeOn();
    if (const int n = bedPublished.load(); bed && n > 0) { publishBed (n, roomLevel); return; }
    registry.publish (slot, regId, (bed ? pBedAz : pAz)->load(), (bed ? pBedEl : pEl)->load(), (bed ? pBedDist : pDist)->load(),
                      level, roomLevel, (bed ? pBedMix : pMix)->load(), flags);
}

// thread message : signe de vie + position meme quand le DAW est arrete
void SawtchPannerProcessor::timerCallback()
{
    readDistanceLaw();
    readTone();
    readBedLaw();
    followTone (false);
    updateBedSlots();
    const bool audioAlive = sawtch::Registry::nowMs() - lastAudioMs.load (std::memory_order_relaxed) < 400;
    if (audioAlive)
    {
        registry.touch (slot, regId);
        for (int i = 1; i < bedPublished; ++i) registry.touch (bedSlot[i], regId + (std::uint64_t) i);
    }
    else
    {
        for (int i = 0; i < 16; ++i) bedLv[i] = 0.0f;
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
    return new SawtchWebEditor (*this, apvts, "panner", [this] (juce::WebBrowserComponent& w) { pushToUi (w); }, uiSize, 400, 690);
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
    sawtchui::ChannelInfo info;
    {
        const juce::ScopedLock sl (trackLock);
        info = channelInfo;
        name = trackName;
        colour = trackColour;
    }
    const int channels = getTotalNumInputChannels() > 1 ? 2 : 1;
    // format multicanal negocie avec le DAW : "5.1", ou "Stereo > 7.1.4" si l'entree et la sortie different ; vide en mono/stereo
    juce::String format;
    if (getTotalNumInputChannels() > 2 || getTotalNumOutputChannels() > 2)
    {
        const auto in = sawtchlay::formatName (getChannelLayoutOfBus (true, 0));
        const auto out = sawtchlay::formatName (getChannelLayoutOfBus (false, 0));
        format = in == out ? in : in + " > " + out;
    }
    const int sameTrack = channelUse->on (info.uid);   // plus de 1 : un autre PANNER sur la meme voie
    // projet d'avant, 5.1 vers un bus avec cotes et arriere : Ls/Rs sont encore a l'arriere
    bool oldSurrounds = false;
    if (bedLaw == 0 && isAdapting())
    {
        bool rear = false;
        for (auto& d : sawtchlay::speakersFor (getChannelLayoutOfBus (false, 0))) rear = rear || std::abs (std::abs (d.az) - 135.0f) < 0.5f;
        for (auto& d : sawtchlay::speakersFor (getChannelLayoutOfBus (true, 0))) oldSurrounds = oldSurrounds || (rear && std::abs (std::abs (d.az) - 110.0f) < 0.5f);
    }
    const bool refresh = (uiTick++ % 30) == 0;
    const juce::String trackKey = name + "|" + juce::String ((juce::int64) colour) + "|" + juce::String (channels) + "|" + format + "|" + juce::String (distLaw.load()) + (wantedTone() ? "n" : "o")
                                  + "|" + juce::String (info.place) + "|" + juce::String (sameTrack) + "|" + juce::String (oldSurrounds ? 1 : 0);
    if (trackKey != lastTrackKey || refresh)
    {
        lastTrackKey = trackKey;
        juce::DynamicObject::Ptr o = new juce::DynamicObject();
        o->setProperty ("n", name);
        o->setProperty ("c", sawtchui::colourToHex (colour));
        o->setProperty ("h", channels);
        o->setProperty ("f", format);
        juce::Array<juce::var> bed;   // canaux du bed (nom, azimut + = droite, elevation) : l'interface propose alors OBJECT | BED
        if (hasBedInput())
        {
            const auto set = getChannelLayoutOfBus (true, 0);
            const auto spk = sawtchlay::speakersFor (set);
            for (int c = 0; c < set.size(); ++c)
                if (! spk[(size_t) c].lfe)
                    bed.add (juce::Array<juce::var> { juce::AudioChannelSet::getAbbreviatedChannelTypeName (set.getTypeOfChannel (c)),
                                                      -spk[(size_t) c].az, spk[(size_t) c].el });
        }
        o->setProperty ("q", bed);
        // Elevation du bed : sans effet si la sortie est en haut-parleurs sans plafond (5.1, 7.1)
        bool lift = getTotalNumOutputChannels() <= 2;
        for (auto& d : sawtchlay::speakersFor (getChannelLayoutOfBus (false, 0)))
            lift = lift || d.el > 30.0f;
        o->setProperty ("u", lift);
        o->setProperty ("d", distLaw.load());
        o->setProperty ("t", speakerChannels > 0 ? -1 : wantedTone() ? 1 : 0);   // timbre au casque ; -1 : sortie haut-parleurs, sans HRTF
        o->setProperty ("x", lfeOut >= 0);   // la sortie a un canal LFE : bouton LFE actif
        o->setProperty ("w", info.place);     // place du plugin sur la voie (ChannelInfo::Place), -1 : le DAW ne le dit pas
        o->setProperty ("k", sameTrack);
        o->setProperty ("b", oldSurrounds);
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
    {
        uiSize.save (*xml);
        copyXmlToBinary (*xml, destData);
    }
}

void SawtchPannerProcessor::setStateInformation (const void* data, int sizeInBytes)
{
    if (auto xml = getXmlFromBinary (data, sizeInBytes))
        if (xml->hasTagName (apvts.state.getType()))
        {
            uiSize.load (*xml);
            apvts.replaceState (juce::ValueTree::fromXml (*xml));   // sans "distLaw" : projet d'avant la version 2
            if (! apvts.state.hasProperty ("distLaw")) apvts.state.setProperty ("distLaw", 1, nullptr);
            readDistanceLaw();
            readTone();
            readBedLaw();
            followTone (true);   // sans "tone" : HRTF d'origine
        }
}

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter()
{
    return new SawtchPannerProcessor();
}
