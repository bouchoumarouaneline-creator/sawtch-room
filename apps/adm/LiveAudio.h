// SAWTCH ADM - CoreAudio pour l'ecoute en direct : lit le cable SAWTCH 128, joue sur une vraie sortie.
#pragma once
#import <AudioToolbox/AudioToolbox.h>
#import <CoreAudio/CoreAudio.h>
#import <Foundation/Foundation.h>

#include "AdmLive.h"

namespace sawtch::live
{
static constexpr int kMaxOutputs = 128;
static NSString* const kCable = @"InOutCable128";   // SAWTCH 128, installe par SAWTCH BRIDGE

template <typename T> inline bool get (AudioObjectID id, AudioObjectPropertySelector s, T& v, AudioObjectPropertyScope sc = kAudioObjectPropertyScopeGlobal)
{
    AudioObjectPropertyAddress a { s, sc, 0 }; UInt32 n = sizeof (T);
    return AudioObjectGetPropertyData (id, &a, 0, nullptr, &n, &v) == noErr && n == sizeof (T);
}
inline NSString* text (AudioObjectID id, AudioObjectPropertySelector s) { CFStringRef c = nullptr; return get (id, s, c) && c ? (NSString*) CFBridgingRelease (c) : @""; }
inline NSString* uid (AudioObjectID d) { return text (d, kAudioDevicePropertyDeviceUID); }
inline AudioObjectID device (NSString* u)
{
    AudioObjectPropertyAddress a { kAudioHardwarePropertyTranslateUIDToDevice, kAudioObjectPropertyScopeGlobal, 0 };
    AudioObjectID d = 0; UInt32 n = sizeof d; CFStringRef c = (__bridge CFStringRef) u;
    return AudioObjectGetPropertyData (kAudioObjectSystemObject, &a, sizeof c, &c, &n, &d) == noErr ? d : 0;
}
inline int channels (AudioObjectID d, AudioObjectPropertyScope sc)
{
    AudioObjectPropertyAddress a { kAudioDevicePropertyStreamConfiguration, sc, 0 }; UInt32 n = 0;
    if (AudioObjectGetPropertyDataSize (d, &a, 0, nullptr, &n) != noErr || n < sizeof (UInt32)) return 0;
    std::vector<char> b (std::max ((size_t) n, sizeof (AudioBufferList))); auto* l = (AudioBufferList*) b.data(); int c = 0;
    if (AudioObjectGetPropertyData (d, &a, 0, nullptr, &n, l) != noErr) return 0;
    for (UInt32 i = 0; i < l->mNumberBuffers; ++i) c += (int) l->mBuffers[i].mNumberChannels;
    return c;
}
inline NSArray* outputNames (AudioObjectID d)   // le nom que la carte donne a chaque sortie, "" si aucun
{
    NSMutableArray* o = [NSMutableArray array]; const int n = std::min (kMaxOutputs, channels (d, kAudioObjectPropertyScopeOutput));
    for (int i = 1; i <= n; ++i)
    {
        AudioObjectPropertyAddress a { kAudioObjectPropertyElementName, kAudioObjectPropertyScopeOutput, (UInt32) i }; CFStringRef c = nullptr; UInt32 z = sizeof c;
        NSString* t = AudioObjectHasProperty (d, &a) && AudioObjectGetPropertyData (d, &a, 0, nullptr, &z, &c) == noErr && c ? (NSString*) CFBridgingRelease (c) : @"";
        [o addObject: [t stringByTrimmingCharactersInSet: NSCharacterSet.whitespaceCharacterSet]];
    }
    return o;
}
// sortie de chaque haut-parleur (1 = premiere, 0 = aucune) : d'apres les noms de la carte ; dans l'ordre si elle n'en donne pas.
// Un haut-parleur que la carte ne nomme pas reste sans sortie : on ne devine pas.
inline std::vector<int> route (const adm::Layout& l, NSArray* names, int* named = nullptr)   // named : haut-parleurs trouves par leur nom
{
    static NSDictionary* also = @{ @"ls": @[ @"lss", @"lrs" ], @"rs": @[ @"rss", @"rrs" ], @"lts": @[ @"ltm", @"tml" ], @"rts": @[ @"rtm", @"tmr" ], @"ltf": @[ @"tfl" ], @"rtf": @[ @"tfr" ], @"ltr": @[ @"tbl", @"trl" ], @"rtr": @[ @"tbr", @"trr" ] };
    std::vector<int> r ((size_t) l.channels, 0); int found = 0; NSMutableArray* low = [NSMutableArray array]; for (NSString* n in names) [low addObject: n.lowercaseString];
    for (int c = 0; c < l.channels; ++c)
    {
        NSString* me = @(l.names[c]).lowercaseString;
        for (NSString* k in [@[ me ] arrayByAddingObjectsFromArray: also[me] ?: @[]]) { const NSUInteger i = [low indexOfObject: k]; if (i != NSNotFound) { r[(size_t) c] = (int) i + 1; ++found; break; } }
    }
    if (named) *named = found;
    if (found < 2) for (int c = 0; c < l.channels; ++c) r[(size_t) c] = c < (int) names.count ? c + 1 : 0;
    return r;
}
// le plus grand format dont la carte nomme tous les haut-parleurs ; aucun : on ne devine pas
inline const adm::Layout* suggest (NSArray* names)
{
    for (const char* f : { "7.1.4", "7.1.2", "7.1", "5.1" }) { const adm::Layout* l = adm::layoutFor (f); int n = 0; route (*l, names, &n); if (n == l->channels) return l; }
    return nullptr;
}
inline double rate (AudioObjectID d) { Float64 r = 0; get (d, kAudioDevicePropertyNominalSampleRate, r); return r; }

// jouer ici ferait une boucle : le cable lui-meme, ou un appareil regroupe qui le contient
inline bool loops (AudioObjectID d)
{
    if ([uid (d) isEqualToString: kCable]) return true;
    AudioObjectPropertyAddress a { kAudioAggregateDevicePropertyFullSubDeviceList, kAudioObjectPropertyScopeGlobal, 0 }; CFArrayRef l = nullptr; UInt32 n = sizeof l;
    if (! AudioObjectHasProperty (d, &a) || AudioObjectGetPropertyData (d, &a, 0, nullptr, &n, &l) != noErr || ! l) return false;
    return [(NSArray*) CFBridgingRelease (l) containsObject: kCable];
}
inline AudioObjectID systemOutput() { AudioObjectID d = 0; get (kAudioObjectSystemObject, kAudioHardwarePropertyDefaultOutputDevice, d); return d; }
inline NSArray* outputs()   // [{id, n, c: noms des sorties}]
{
    AudioObjectPropertyAddress a { kAudioHardwarePropertyDevices, kAudioObjectPropertyScopeGlobal, 0 }; UInt32 n = 0; NSMutableArray* o = [NSMutableArray array];
    if (AudioObjectGetPropertyDataSize (kAudioObjectSystemObject, &a, 0, nullptr, &n) != noErr) return o;
    std::vector<AudioObjectID> d (n / sizeof (AudioObjectID));
    if (d.empty() || AudioObjectGetPropertyData (kAudioObjectSystemObject, &a, 0, nullptr, &n, d.data()) != noErr) return o;
    d.resize (n / sizeof (AudioObjectID));
    for (auto x : d)
    {
        UInt32 hidden = 0; get (x, kAudioDevicePropertyIsHidden, hidden);
        NSString *u = uid (x), *t = text (x, kAudioObjectPropertyName);
        if (! hidden && u.length && t.length && channels (x, kAudioObjectPropertyScopeOutput) > 0 && ! loops (x)) [o addObject: @{ @"id": u, @"n": t, @"c": outputNames (x) }];
    }
    return o;
}
inline void smallBlocks (AudioObjectID d, UInt32 want)
{
    AudioValueRange r {}; if (! get (d, kAudioDevicePropertyBufferFrameSizeRange, r)) return;
    UInt32 n = (UInt32) std::max (r.mMinimum, std::min (r.mMaximum, (double) want));
    AudioObjectPropertyAddress a { kAudioDevicePropertyBufferFrameSize, kAudioObjectPropertyScopeGlobal, 0 };
    AudioObjectSetPropertyData (d, &a, 0, nullptr, sizeof n, &n);   // un refus n'empeche rien : on garde la taille actuelle
}
inline double seconds (UInt64 host) { return (double) AudioConvertHostTimeToNanos (host) * 1e-9; }

class Cable
{
public:
    ~Cable() { close(); }
    bool open (AudioObjectID d, adm::LiveEngine* e)
    {
        close(); smallBlocks (d, 256);
        if (AudioDeviceCreateIOProcID (d, &Cable::io, e, &proc) != noErr) { proc = nullptr; return false; }
        dev = d;
        if (AudioDeviceStart (d, proc) != noErr) { close(); return false; }
        return true;
    }
    void close() { if (proc) { AudioDeviceStop (dev, proc); AudioDeviceDestroyIOProcID (dev, proc); proc = nullptr; } }

private:
    static OSStatus io (AudioObjectID, const AudioTimeStamp*, const AudioBufferList* in, const AudioTimeStamp* t, AudioBufferList* out, const AudioTimeStamp*, void* e)
    {
        for (UInt32 i = 0; out && i < out->mNumberBuffers; ++i) if (out->mBuffers[i].mData) std::memset (out->mBuffers[i].mData, 0, out->mBuffers[i].mDataByteSize);   // rien ne repart dans le cable
        if (in && in->mNumberBuffers == 1 && in->mBuffers[0].mNumberChannels == (UInt32) adm::kLiveChannels && in->mBuffers[0].mData)
            ((adm::LiveEngine*) e)->feed ((const float*) in->mBuffers[0].mData, (int) (in->mBuffers[0].mDataByteSize / 4 / adm::kLiveChannels), t->mSampleTime, seconds (t->mHostTime));
        return noErr;
    }
    AudioObjectID dev = 0; AudioDeviceIOProcID proc = nullptr;
};

class Speaker
{
public:
    ~Speaker() { close(); }
    bool open (AudioObjectID d, adm::LiveEngine* e)
    {
        close(); if (! d || loops (d)) return false;
        AudioComponentDescription k { kAudioUnitType_Output, kAudioUnitSubType_HALOutput, kAudioUnitManufacturer_Apple, 0, 0 };
        AudioComponent c = AudioComponentFindNext (nullptr, &k);
        if (! c || AudioComponentInstanceNew (c, &unit) != noErr) { unit = nullptr; return false; }
        smallBlocks (d, 256);
        AudioStreamBasicDescription f {};
        f.mSampleRate = e->rate(); f.mFormatID = kAudioFormatLinearPCM; f.mFormatFlags = kAudioFormatFlagsNativeFloatPacked | kAudioFormatFlagIsNonInterleaved;
        f.mBytesPerPacket = f.mBytesPerFrame = 4; f.mFramesPerPacket = 1; f.mChannelsPerFrame = 2; f.mBitsPerChannel = 32;
        const int n = channels (d, kAudioObjectPropertyScopeOutput);
        const bool many = e->speakers() != nullptr; eng = e; wide = std::min (n, kMaxOutputs);
        if (many) { if (wide < 1) { close(); return false; } f.mChannelsPerFrame = (UInt32) wide; }   // enceintes : toutes les sorties de la carte, render() choisit
        AURenderCallbackStruct cb { many ? &Speaker::renderMany : &Speaker::render, many ? (void*) this : (void*) e }; UInt32 most = 4096;
        bool ok = AudioUnitSetProperty (unit, kAudioOutputUnitProperty_CurrentDevice, kAudioUnitScope_Global, 0, &d, sizeof d) == noErr;
        if (ok && ! many && n > 2)   // gauche et droite sur la paire stereo de la carte, le reste en silence
        {
            UInt32 p[2] = { 1, 2 }; get (d, kAudioDevicePropertyPreferredChannelsForStereo, p, kAudioObjectPropertyScopeOutput);
            std::vector<SInt32> map ((size_t) n, -1); for (int i = 0; i < 2; ++i) if (p[i] >= 1 && p[i] <= (UInt32) n) map[p[i] - 1] = i;
            AudioUnitSetProperty (unit, kAudioOutputUnitProperty_ChannelMap, kAudioUnitScope_Output, 0, map.data(), (UInt32) (map.size() * sizeof (SInt32)));
        }
        ok = ok && AudioUnitSetProperty (unit, kAudioUnitProperty_StreamFormat, kAudioUnitScope_Input, 0, &f, sizeof f) == noErr
            && AudioUnitSetProperty (unit, kAudioUnitProperty_MaximumFramesPerSlice, kAudioUnitScope_Global, 0, &most, sizeof most) == noErr
            && AudioUnitSetProperty (unit, kAudioUnitProperty_SetRenderCallback, kAudioUnitScope_Input, 0, &cb, sizeof cb) == noErr
            && AudioUnitInitialize (unit) == noErr && AudioOutputUnitStart (unit) == noErr;
        if (! ok) close();
        return ok;
    }
    int wide = 0;   // sorties de la carte a l'ouverture
    // sortie (1 = premiere, 0 = aucune) de chaque haut-parleur ; peut changer pendant l'ecoute
    void setRoute (const std::vector<int>& r) { for (size_t i = 0; i < to.size(); ++i) to[i].store (i < r.size() ? r[i] : 0); }
    void close() { if (unit) { AudioOutputUnitStop (unit); AudioUnitUninitialize (unit); AudioComponentInstanceDispose (unit); unit = nullptr; } }

private:
    static OSStatus render (void* e, AudioUnitRenderActionFlags*, const AudioTimeStamp* t, UInt32, UInt32 n, AudioBufferList* b)
    {
        const UInt64 h = t->mFlags & kAudioTimeStampHostTimeValid ? t->mHostTime : AudioGetCurrentHostTime();
        ((adm::LiveEngine*) e)->pull ((float*) b->mBuffers[0].mData, (float*) b->mBuffers[b->mNumberBuffers > 1 ? 1 : 0].mData, (int) n, seconds (h));
        return noErr;
    }
    static OSStatus renderMany (void* p, AudioUnitRenderActionFlags*, const AudioTimeStamp* t, UInt32, UInt32 n, AudioBufferList* b)
    {
        auto& s = *(Speaker*) p; const UInt64 h = t->mFlags & kAudioTimeStampHostTimeValid ? t->mHostTime : AudioGetCurrentHostTime();
        for (UInt32 i = 0; i < b->mNumberBuffers; ++i) std::memset (b->mBuffers[i].mData, 0, b->mBuffers[i].mDataByteSize);   // une sortie non choisie reste muette
        std::array<float*, adm::kMaxSpeakers> o {};
        for (int c = 0; c < s.eng->outputs(); ++c)
        {
            const int k = s.to[(size_t) c].load(); if (k < 1 || k > (int) b->mNumberBuffers) continue;
            float* q = (float*) b->mBuffers[k - 1].mData; if (std::find (o.begin(), o.end(), q) == o.end()) o[(size_t) c] = q;   // jamais deux haut-parleurs sur une sortie
        }
        s.eng->pull (o.data(), (int) n, seconds (h));
        return noErr;
    }
    AudioUnit unit = nullptr; adm::LiveEngine* eng = nullptr; std::array<std::atomic<int>, adm::kMaxSpeakers> to {};
};

// tout ce qui vit ensemble ; le son s'arrete avant le moteur
struct Session
{
    HrtfSet hrtf, natural; AudioObjectID in = 0, out = 0; double fs = 0;
    std::unique_ptr<adm::LiveEngine> engine; Cable cable; Speaker speaker;
    ~Session() { speaker.close(); cable.close(); engine.reset(); }
};
}  // namespace sawtch::live
