// SAWTCH ADM - application macOS : ouvre un ADM BWF, l'ecoute au casque, montre les objets, exporte en binaural.
// Cocoa + WKWebView + CoreAudio, sans JUCE. Le moteur est dans core/adm/, l'interface dans apps/adm/adm.html.
#import <AVFoundation/AVFoundation.h>
#import <AudioToolbox/AudioToolbox.h>
#import <Cocoa/Cocoa.h>
#import <CommonCrypto/CommonDigest.h>
#import <Security/Security.h>
#import <WebKit/WebKit.h>

#include "AdmOsc.h"
#include "AdmPlayer.h"
#include "LiveAudio.h"
#include "MidiTimecode.h"
#include "LicensePublicKey.h"
#include "StereoToAdm.h"

using namespace sawtch;

// ------------------------------------------------------------------------------------------- licence (meme cle que les plugins)
static NSURL* sawtchDir()
{
    NSURL* u = [NSFileManager.defaultManager URLsForDirectory: NSApplicationSupportDirectory inDomains: NSUserDomainMask].firstObject;
    return [u URLByAppendingPathComponent: @"SAWTCH"];
}
static NSData* fromHex (NSString* s)
{
    if (s.length % 2) return nil;
    NSMutableData* d = [NSMutableData dataWithCapacity: s.length / 2];
    for (NSUInteger i = 0; i < s.length; i += 2)
    {
        int v = 0;
        for (NSUInteger k = 0; k < 2; ++k)
        {
            const unichar c = [s characterAtIndex: i + k];
            const int x = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
            if (x < 0) return nil;
            v = v * 16 + x;
        }
        const uint8_t b = (uint8_t) v; [d appendBytes: &b length: 1];
    }
    return d;
}
static NSString* licenceEmail (NSString* text)   // nil si la cle n'est pas valide
{
    NSString* key = [[text componentsSeparatedByCharactersInSet: NSCharacterSet.whitespaceAndNewlineCharacterSet] componentsJoinedByString: @""];
    NSArray<NSString*>* p = [key componentsSeparatedByString: @"."];
    if (p.count != 3 || ! [p[0] isEqualToString: @"SAWTCH1"] || p[1].length == 0 || p[1].length > 400 || p[2].length == 0 || p[2].length > 512) return nil;
    NSData* mail = fromHex (p[1]);
    NSData* sig = fromHex (p[2].length % 2 ? [@"0" stringByAppendingString: p[2]] : p[2]);
    if (! mail || ! sig) return nil;
    NSString* email = [[[NSString alloc] initWithData: mail encoding: NSUTF8StringEncoding] stringByTrimmingCharactersInSet: NSCharacterSet.whitespaceAndNewlineCharacterSet].lowercaseString;
    if (email.length == 0) return nil;

    NSMutableData* s = [NSMutableData dataWithLength: 256 - sig.length]; [s appendData: sig];
    NSMutableData* der = [NSMutableData dataWithData: fromHex (@"3082010a0282010100")];   // RSAPublicKey { n, e }
    [der appendData: fromHex (@(sawtchlic::kModulusHex))]; [der appendData: fromHex (@"0203010001")];
    NSDictionary* at = @{ (id) kSecAttrKeyType: (id) kSecAttrKeyTypeRSA, (id) kSecAttrKeyClass: (id) kSecAttrKeyClassPublic, (id) kSecAttrKeySizeInBits: @2048 };
    SecKeyRef k = SecKeyCreateWithData ((__bridge CFDataRef) der, (__bridge CFDictionaryRef) at, nullptr);
    if (! k) return nil;
    NSData* m = CFBridgingRelease (SecKeyCreateEncryptedData (k, kSecKeyAlgorithmRSAEncryptionRaw, (__bridge CFDataRef) s, nullptr));   // s^e mod n
    CFRelease (k);
    if (m.length != 256) return nil;

    NSData* msg = [[@(sawtchlic::kTag) stringByAppendingString: email] dataUsingEncoding: NSUTF8StringEncoding];
    uint8_t want[256] {};
    CC_SHA256 (msg.bytes, (CC_LONG) msg.length, want + 256 - CC_SHA256_DIGEST_LENGTH);
    return std::memcmp (want, m.bytes, 256) == 0 ? email : nil;
}
static NSString* installedLicence()
{
    NSString* t = [NSString stringWithContentsOfURL: [sawtchDir() URLByAppendingPathComponent: @"license.key"] encoding: NSUTF8StringEncoding error: nil];
    return t.length && t.length < 4096 ? licenceEmail (t) : nil;
}

// ------------------------------------------------------------------------------------------- sortie son : peripherique par defaut
class Output
{
public:
    ~Output() { close(); }
    bool open (adm::Chaser* p, double rate)
    {
        close();
        AudioComponentDescription d { kAudioUnitType_Output, kAudioUnitSubType_DefaultOutput, kAudioUnitManufacturer_Apple, 0, 0 };
        AudioComponent c = AudioComponentFindNext (nullptr, &d);
        if (! c || AudioComponentInstanceNew (c, &unit) != noErr) { unit = nullptr; return false; }
        AudioStreamBasicDescription f {};
        f.mSampleRate = rate; f.mFormatID = kAudioFormatLinearPCM; f.mFormatFlags = kAudioFormatFlagsNativeFloatPacked | kAudioFormatFlagIsNonInterleaved;
        f.mBytesPerPacket = f.mBytesPerFrame = 4; f.mFramesPerPacket = 1; f.mChannelsPerFrame = 2; f.mBitsPerChannel = 32;
        AURenderCallbackStruct cb { &Output::render, p };
        if (AudioUnitSetProperty (unit, kAudioUnitProperty_StreamFormat, kAudioUnitScope_Input, 0, &f, sizeof f) != noErr
            || AudioUnitSetProperty (unit, kAudioUnitProperty_SetRenderCallback, kAudioUnitScope_Input, 0, &cb, sizeof cb) != noErr
            || AudioUnitInitialize (unit) != noErr) { close(); return false; }
        return true;
    }
    bool start() { if (! unit) return false; if (! on) on = AudioOutputUnitStart (unit) == noErr; return on; }
    void stop() { if (unit && on) AudioOutputUnitStop (unit); on = false; }
    void close() { stop(); if (unit) { AudioUnitUninitialize (unit); AudioComponentInstanceDispose (unit); unit = nullptr; } }

private:
    static OSStatus render (void* p, AudioUnitRenderActionFlags*, const AudioTimeStamp* t, UInt32, UInt32 n, AudioBufferList* b)
    {
        ((adm::Chaser*) p)->render ((float*) b->mBuffers[0].mData, (float*) b->mBuffers[b->mNumberBuffers > 1 ? 1 : 0].mData, (int) n, live::seconds (t->mFlags & kAudioTimeStampHostTimeValid ? t->mHostTime : AudioGetCurrentHostTime()));
        return noErr;
    }
    AudioUnit unit = nullptr; bool on = false;
};

// lit n'importe quel fichier audio du systeme (WAV, AIFF, MP3, M4A...) en stereo 48 kHz. Renvoie un code d'erreur ou nil.
static NSString* decodeStereo (NSURL* url, std::vector<float>& L, std::vector<float>& R)
{
    ExtAudioFileRef f = nullptr;
    if (ExtAudioFileOpenURL ((__bridge CFURLRef) url, &f) != noErr) return @"unreadable";
    AudioStreamBasicDescription in {}; UInt32 sz = sizeof in;
    ExtAudioFileGetProperty (f, kExtAudioFileProperty_FileDataFormat, &sz, &in);
    if (in.mChannelsPerFrame != 2) { ExtAudioFileDispose (f); return in.mChannelsPerFrame == 1 ? @"mono" : @"multi"; }
    AudioStreamBasicDescription o {};
    o.mSampleRate = 48000; o.mFormatID = kAudioFormatLinearPCM; o.mFormatFlags = kAudioFormatFlagsNativeFloatPacked;
    o.mBytesPerPacket = o.mBytesPerFrame = 8; o.mFramesPerPacket = 1; o.mChannelsPerFrame = 2; o.mBitsPerChannel = 32;
    if (ExtAudioFileSetProperty (f, kExtAudioFileProperty_ClientDataFormat, sizeof o, &o) != noErr) { ExtAudioFileDispose (f); return @"unreadable"; }
    AudioConverterRef conv = nullptr; sz = sizeof conv;
    if (ExtAudioFileGetProperty (f, kExtAudioFileProperty_AudioConverter, &sz, &conv) == noErr && conv && in.mSampleRate != 48000)
    {
        UInt32 cx = kAudioConverterSampleRateConverterComplexity_Mastering, q = kAudioConverterQuality_Max;
        AudioConverterSetProperty (conv, kAudioConverterSampleRateConverterComplexity, sizeof cx, &cx);
        AudioConverterSetProperty (conv, kAudioConverterSampleRateConverterQuality, sizeof q, &q);
        CFArrayRef none = nullptr; ExtAudioFileSetProperty (f, kExtAudioFileProperty_ConverterConfig, sizeof none, &none);
    }
    std::vector<float> b (2 * 65536);
    NSString* err = nil;
    for (;;)
    {
        AudioBufferList l; l.mNumberBuffers = 1; l.mBuffers[0] = { 2, (UInt32) (b.size() * 4), b.data() };
        UInt32 n = 65536;
        if (ExtAudioFileRead (f, &n, &l) != noErr) { err = @"unreadable"; break; }
        if (n == 0) break;
        for (UInt32 i = 0; i < n; ++i) { L.push_back (std::isfinite (b[2 * i]) ? b[2 * i] : 0.0f); R.push_back (std::isfinite (b[2 * i + 1]) ? b[2 * i + 1] : 0.0f); }
        if (L.size() > 48000u * 3600u * 2u) { err = @"long"; break; }
    }
    ExtAudioFileDispose (f);
    return err ? err : L.empty() ? @"unreadable" : nil;
}

// ------------------------------------------------------------------------------------------- document
struct Doc
{
    NSURL* url = nil;
    adm::File file;
    HrtfSet hrtf, natural;   // d'origine, et timbre naturel
    std::unique_ptr<adm::Player> player;
    std::unique_ptr<adm::Chaser> chase;   // suit le timecode de Nuendo
    bool startSet = false;   // debut choisi a la main
    Output out;   // detruit en premier : le son s'arrete avant le lecteur
    ~Doc() { out.close(); }
};

// ecrit d'abord a cote, puis remplace : un export rate n'abime jamais un fichier existant
static BOOL replaceWith (NSURL* tmp, NSURL* to)
{
    NSFileManager* fm = NSFileManager.defaultManager;
    const BOOL ok = [fm fileExistsAtPath: to.path] ? [fm replaceItemAtURL: to withItemAtURL: tmp backupItemName: nil options: 0 resultingItemURL: nil error: nil] : [fm moveItemAtURL: tmp toURL: to error: nil];
    if (! ok) [fm removeItemAtURL: tmp error: nil];
    return ok;
}
static NSURL* tempFor (NSURL* to) { return [to.URLByDeletingLastPathComponent URLByAppendingPathComponent: [NSString stringWithFormat: @".sawtch-%@.tmp", NSUUID.UUID.UUIDString]]; }
static NSURL* lastFile = nil;

// du thread OSC vers le moteur du moment
struct LiveLink { std::mutex m; std::weak_ptr<live::Session> snd; };

@class AppDelegate;
@interface DropWeb : WKWebView
@property (weak) AppDelegate* app;
@end

@interface AppDelegate : NSObject <NSApplicationDelegate, WKScriptMessageHandler, WKNavigationDelegate, NSWindowDelegate>
- (void) openURL: (NSURL*) url;
- (void) js: (NSString*) type data: (id) data;
@end

@implementation DropWeb
- (NSURL*) fileFrom: (id<NSDraggingInfo>) s
{
    return [s.draggingPasteboard readObjectsForClasses: @[ NSURL.class ] options: @{ NSPasteboardURLReadingFileURLsOnlyKey: @YES }].firstObject;
}
- (NSDragOperation) draggingEntered: (id<NSDraggingInfo>) s
{
    if (! [self fileFrom: s]) return NSDragOperationNone;
    [self.app js: @"drag" data: @YES]; return NSDragOperationCopy;
}
- (NSDragOperation) draggingUpdated: (id<NSDraggingInfo>) s { return [self fileFrom: s] ? NSDragOperationCopy : NSDragOperationNone; }
- (void) draggingExited: (id<NSDraggingInfo>) s { (void) s; [self.app js: @"drag" data: @NO]; }
- (BOOL) prepareForDragOperation: (id<NSDraggingInfo>) s { return [self fileFrom: s] != nil; }
- (BOOL) performDragOperation: (id<NSDraggingInfo>) s
{
    [self.app js: @"drag" data: @NO];
    NSURL* u = [self fileFrom: s]; if (! u) return NO;
    [self.app openURL: u]; return YES;
}
- (void) concludeDragOperation: (id<NSDraggingInfo>) s { (void) s; }
@end

@implementation AppDelegate
{
    NSWindow* win; DropWeb* web; NSTimer* timer;
    BOOL ready; NSURL* pending; NSURL* stereo;
    std::shared_ptr<Doc> doc;
    std::vector<float> gains; float volume;
    HrtfSet base, baseNat; BOOL tone; EqPreset eq; BOOL eqOn;
    std::shared_ptr<std::atomic<bool>> cancel; BOOL busy; int idle, openId; NSString* lastFmt;
    std::unique_ptr<osc::Receiver> net; id<NSObject> awake; int liveTick; std::vector<int> liveIds; std::uint64_t livePos, liveLast; NSString* liveNames;   // positions en direct (ADM-OSC)
    adm::MtcReader mtc; live::TimecodePort midi; BOOL follow; unsigned tcRates; NSDictionary* tcSent; id<NSObject> tcAwake;   // timecode de Nuendo (MTC)
    std::shared_ptr<LiveLink> places; std::shared_ptr<live::Session> snd; NSString* sndState; NSDictionary* outSent; int sndId; std::array<bool, adm::kLiveChannels> heard;   // son en direct (cable SAWTCH 128)
}

- (void) js: (NSString*) type data: (id) data
{
    if (! ready) return;
    NSData* d = [NSJSONSerialization dataWithJSONObject: @[ type, data ?: NSNull.null ] options: 0 error: nil];
    if (! d) return;
    [web evaluateJavaScript: [NSString stringWithFormat: @"SAWTCH.on.apply(null,%@)", [[NSString alloc] initWithData: d encoding: NSUTF8StringEncoding]] completionHandler: nil];
}
- (void) error: (NSString*) code { [self js: @"error" data: code]; }

- (void) applicationDidFinishLaunching: (NSNotification*) n
{
    (void) n;
    // volume garde d'une fois a l'autre : c'est lui qui regle les enceintes
    id keptVolume = [NSUserDefaults.standardUserDefaults objectForKey: @"volume"];
    volume = [keptVolume isKindOfClass: NSNumber.class] && std::isfinite ([keptVolume floatValue]) ? std::max (0.0f, std::min (2.0f, [keptVolume floatValue])) : 1.0f;
    NSData* h = [NSData dataWithContentsOfURL: [NSBundle.mainBundle URLForResource: @"hrtf_sadie_d2_48k" withExtension: @"bin"]];
    if (! h || ! base.loadFromMemory (h.bytes, h.length)) { NSAlert* a = [NSAlert new]; a.messageText = @"SAWTCH ADM is damaged. Please install it again."; [a runModal]; [NSApp terminate: nil]; return; }

    baseNat = HrtfTone::neutral (base, 1.0f);
    tone = [NSUserDefaults.standardUserDefaults objectForKey: @"tone"] ? [NSUserDefaults.standardUserDefaults boolForKey: @"tone"] : YES;

    follow = [NSUserDefaults.standardUserDefaults objectForKey: @"tcFollow"] ? [NSUserDefaults.standardUserDefaults boolForKey: @"tcFollow"] : YES;
    if (NSNumber* k = [NSUserDefaults.standardUserDefaults objectForKey: @"tcRates"]; [k isKindOfClass: NSNumber.class]) mtc.setMemory (k.unsignedIntValue);
    midi.open (&mtc);

    NSMenu* bar = [NSMenu new];
    NSMenu* (^add) (NSString*) = ^(NSString* t) { NSMenuItem* i = [bar addItemWithTitle: t action: nil keyEquivalent: @""]; NSMenu* m = [[NSMenu alloc] initWithTitle: t]; i.submenu = m; return m; };
    NSMenu* m = add (@"SAWTCH ADM");
    [m addItemWithTitle: @"About SAWTCH ADM" action: @selector (orderFrontStandardAboutPanel:) keyEquivalent: @""]; [m addItem: NSMenuItem.separatorItem];
    [m addItemWithTitle: @"Hide SAWTCH ADM" action: @selector (hide:) keyEquivalent: @"h"]; [m addItemWithTitle: @"Quit SAWTCH ADM" action: @selector (terminate:) keyEquivalent: @"q"];
    m = add (@"File"); [m addItemWithTitle: @"Open…" action: @selector (openPanel) keyEquivalent: @"o"]; [m addItemWithTitle: @"Close" action: @selector (performClose:) keyEquivalent: @"w"];
    m = add (@"Edit"); [m addItemWithTitle: @"Cut" action: @selector (cut:) keyEquivalent: @"x"]; [m addItemWithTitle: @"Copy" action: @selector (copy:) keyEquivalent: @"c"];
    [m addItemWithTitle: @"Paste" action: @selector (paste:) keyEquivalent: @"v"]; [m addItemWithTitle: @"Select All" action: @selector (selectAll:) keyEquivalent: @"a"];
    m = add (@"Window"); [m addItemWithTitle: @"Minimize" action: @selector (performMiniaturize:) keyEquivalent: @"m"]; [m addItemWithTitle: @"Enter Full Screen" action: @selector (toggleFullScreen:) keyEquivalent: @"f"];
    NSApp.mainMenu = bar;

    WKWebViewConfiguration* cfg = [WKWebViewConfiguration new];
    [cfg.userContentController addScriptMessageHandler: self name: @"sawtch"];
    win = [[NSWindow alloc] initWithContentRect: NSMakeRect (0, 0, 1180, 760)
                                      styleMask: NSWindowStyleMaskTitled | NSWindowStyleMaskClosable | NSWindowStyleMaskMiniaturizable | NSWindowStyleMaskResizable
                                        backing: NSBackingStoreBuffered defer: NO];
    win.title = @"SAWTCH ADM"; win.minSize = NSMakeSize (860, 560); win.delegate = self; win.releasedWhenClosed = NO;
    win.backgroundColor = [NSColor colorWithSRGBRed: 4 / 255.0 green: 17 / 255.0 blue: 15 / 255.0 alpha: 1]; win.appearance = [NSAppearance appearanceNamed: NSAppearanceNameDarkAqua];
    web = [[DropWeb alloc] initWithFrame: win.contentView.bounds configuration: cfg];
    web.app = self; web.navigationDelegate = self; web.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
    [web setValue: @NO forKey: @"drawsBackground"];
    [web registerForDraggedTypes: @[ NSPasteboardTypeFileURL ]];
    [win.contentView addSubview: web];
    [win center]; [win setFrameAutosaveName: @"main"]; [win makeKeyAndOrderFront: nil];
    [NSApp activateIgnoringOtherApps: YES];
    NSURL* page = [NSBundle.mainBundle URLForResource: @"adm" withExtension: @"html"];
    [web loadFileURL: page allowingReadAccessToURL: page];
    timer = [NSTimer timerWithTimeInterval: 1.0 / 30 target: self selector: @selector (tick) userInfo: nil repeats: YES];
    [NSRunLoop.mainRunLoop addTimer: timer forMode: NSRunLoopCommonModes];
}
- (BOOL) applicationShouldTerminateAfterLastWindowClosed: (NSApplication*) a { (void) a; return YES; }
- (void) applicationWillTerminate: (NSNotification*) n { (void) n; [timer invalidate]; [self stopSound]; net.reset(); if (cancel) cancel->store (true); doc.reset(); midi.close(); }
- (void) application: (NSApplication*) a openURLs: (NSArray<NSURL*>*) urls { (void) a; if (urls.firstObject) [self openURL: urls.firstObject]; }
// la page ne quitte jamais l'application
- (void) webView: (WKWebView*) w decidePolicyForNavigationAction: (WKNavigationAction*) a decisionHandler: (void (^) (WKNavigationActionPolicy)) h
{
    (void) w; h (a.request.URL.isFileURL && [a.request.URL.lastPathComponent isEqualToString: @"adm.html"] ? WKNavigationActionPolicyAllow : WKNavigationActionPolicyCancel);
}
- (void) webViewWebContentProcessDidTerminate: (WKWebView*) w { ready = NO; [w reload]; }

// --------------------------------------------------------------------------- ouverture
- (void) openPanel
{
    NSOpenPanel* p = [NSOpenPanel openPanel]; p.allowsMultipleSelection = NO;
    [p beginSheetModalForWindow: win completionHandler: ^(NSModalResponse r) { if (r == NSModalResponseOK) [self openURL: p.URL]; }];
}
- (void) openURL: (NSURL*) url
{
    if (! ready) { pending = url; return; }
    if (busy) { [self error: @"busy"]; return; }
    [self js: @"loading" data: url.lastPathComponent];
    const int mine = ++openId;
    const HrtfSet *b = &base, *bn = &baseNat; const BOOL nat = tone;
    dispatch_async (dispatch_get_global_queue (QOS_CLASS_USER_INITIATED, 0), ^{
        auto d = std::make_shared<Doc>(); d->url = url;
        const auto r = d->file.open (url.fileSystemRepresentation);
        NSString* err = nil; BOOL st = NO;
        if (r == adm::File::Result::Ok)
        {
            d->hrtf = b->resampledTo ((double) d->file.w.rate); d->natural = HrtfTone::atRate (*bn, (double) d->file.w.rate); d->natural.pair = StereoCentre::table (d->natural);
            if (d->file.items.empty()) err = @"noadm";
            else d->player = std::make_unique<adm::Player> (d->file, nat ? &d->natural : &d->hrtf);
        }
        else if (r == adm::File::Result::BadFormat) err = @"format";
        else
        {
            ExtAudioFileRef f = nullptr; AudioStreamBasicDescription in {}; UInt32 sz = sizeof in;
            if (ExtAudioFileOpenURL ((__bridge CFURLRef) url, &f) == noErr)
            {
                ExtAudioFileGetProperty (f, kExtAudioFileProperty_FileDataFormat, &sz, &in); ExtAudioFileDispose (f);
                if (in.mChannelsPerFrame == 2) st = YES; else err = in.mChannelsPerFrame == 1 ? @"mono" : @"multi";
            }
            else err = @"unreadable";
        }
        dispatch_async (dispatch_get_main_queue(), ^{
            if (mine != self->openId) return;
            if (st) { if (self->net) [self stopLive]; self->stereo = url; if (self->doc && self->doc->player) self->doc->player->setPlaying (false); [self js: @"stereo" data: url.lastPathComponent]; }
            else if (err) [self error: err];
            else [self install: d];
        });
    });
}
- (void) install: (std::shared_ptr<Doc>) d
{
    [self endLive];
    if (doc) { if (doc->chase) doc->chase->setOn (false); doc->out.stop(); }   // un export peut encore tenir l'ancien
    doc = d; stereo = nil; gains.assign (d->file.items.size(), 1.0f);
    d->player->setHrtf (tone ? &d->natural : &d->hrtf); d->player->setVolume (volume); [self applyEq];
    d->chase = std::make_unique<adm::Chaser> (*d->player, mtc, (double) d->file.w.rate); [self followNow]; [self applyStart];
    if (! d->out.open (d->chase.get(), d->file.w.rate)) [self error: @"device"];
    win.title = [@"SAWTCH ADM — " stringByAppendingString: d->url.lastPathComponent]; win.representedURL = d->url;
    [self sendDoc];
}
// ---- timecode : le fichier suit la session de Nuendo ; en direct, il est seulement affiche (le son est deja celui de Nuendo)
- (void) followNow
{
    if (doc && doc->chase) doc->chase->setOn (follow && ! net);
    const bool want = follow && doc && ! net;   // Nuendo est devant : macOS ne doit pas nous endormir
    if (want && ! tcAwake) tcAwake = [NSProcessInfo.processInfo beginActivityWithOptions: NSActivityUserInitiatedAllowingIdleSystemSleep reason: @"Timecode"];
    else if (! want && tcAwake) { [NSProcessInfo.processInfo endActivity: tcAwake]; tcAwake = nil; }
}
// debut du fichier : celui choisi ici, sinon celui ecrit dans le fichier (bext), sinon le dernier choisi
- (void) applyStart
{
    if (! doc || ! doc->chase) return;
    if (! doc->startSet && doc->file.w.timeRef > 0) { doc->chase->setStartSeconds ((double) doc->file.w.timeRef / doc->file.w.rate); return; }
    adm::Timecode t; NSString* s = [NSUserDefaults.standardUserDefaults stringForKey: @"tcStart"];
    if (s && adm::Timecode::parse (s.UTF8String, t)) doc->chase->setStart (t); else doc->chase->setStart ({});
}
- (NSString*) startText: (const adm::MtcReader::State&) s
{
    if (doc && ! doc->startSet && doc->file.w.timeRef > 0) return @(adm::Timecode::from (std::lround ((double) doc->file.w.timeRef / doc->file.w.rate * s.fps()), s.code).text().c_str());
    return [NSUserDefaults.standardUserDefaults stringForKey: @"tcStart"] ?: @"00:00:00:00";
}
- (void) tickTimecode
{
    const auto s = mtc.at (live::seconds (AudioGetCurrentHostTime()));
    if (const unsigned k = mtc.memory(); s.seen && k != tcRates) { tcRates = k; [NSUserDefaults.standardUserDefaults setInteger: (NSInteger) k forKey: @"tcRates"]; }
    NSDictionary* d = @{ @"seen": @(s.seen), @"run": @(s.run), @"t": s.seen ? @(adm::Timecode::from ((long) std::floor (s.frames + 0.01), s.code).text (s.code).c_str()) : @"", @"fps": @(adm::Timecode::name (s.code, s.pull)),
                         @"on": @(follow), @"start": [self startText: s], @"busy": @(doc && ! net && doc->chase && doc->chase->active()) };
    if (! [d isEqual: tcSent]) { tcSent = d; [self js: @"tc" data: d]; }
    if (doc && ! net && follow && s.run) { idle = 0; doc->out.start(); }
}
- (void) sendDoc
{
    if (! doc) return;
    NSMutableArray* a = [NSMutableArray array];
    auto str = [] (const std::string& s) { NSString* x = [NSString stringWithUTF8String: s.c_str()]; return x ? x : @"?"; };
    for (auto& t : doc->file.items)
        [a addObject: @{ @"n": str (t.name), @"g": str (t.object), @"id": str (t.objectId), @"o": @(t.isObject), @"l": @(t.lfe), @"p": [self pos: t at: 0] }];
    [self js: @"doc" data: @{ @"name": doc->url.lastPathComponent, @"dur": @((double) doc->file.frames / doc->file.w.rate), @"rate": @(doc->file.w.rate), @"bits": @(doc->file.w.bits), @"items": a }];
}
- (NSArray*) pos: (const adm::Item&) t at: (double) s
{
    const auto& bl = t.chan->blocks;
    if (bl.empty()) return @[ @0, @1, @0 ];
    const size_t i = adm::blockAt (bl, s); const adm::Block& b = bl[i];
    float x = b.x, y = b.y, z = b.z;
    if (b.polar)
    {
        float az, el, g; adm::stateAt (bl, i, s, az, el, g);
        const float r = 0.0174532925f; x = -std::sin (az * r) * std::cos (el * r); y = std::cos (az * r) * std::cos (el * r); z = std::sin (el * r);
    }
    else if (i > 0 && b.interp > 0 && s - b.t0 < b.interp && ! bl[i - 1].polar)
    {
        const adm::Block& a = bl[i - 1]; const float w = (float) std::max (0.0, (s - b.t0) / b.interp);
        x = a.x + (x - a.x) * w; y = a.y + (y - a.y) * w; z = a.z + (z - a.z) * w;
    }
    auto q = [] (float v) { return @(std::isfinite (v) ? std::round (std::max (-1.0f, std::min (1.0f, v)) * 1000) / 1000.0 : 0.0); };
    return @[ q (x), q (y), q (z) ];
}
// --------------------------------------------------------------------------- en direct : positions par ADM-OSC, son par le cable SAWTCH 128
- (void) startLive: (int) port
{
    if (port < 1024 || port > 65535) { [self error: @"port"]; return; }
    if (doc && doc->player) doc->player->setPlaying (false);
    auto r = std::make_unique<osc::Receiver>();
    [self stopSound]; net.reset();   // libere l'ancien port avant d'ouvrir le nouveau
    places = std::make_shared<LiveLink>(); auto link = places;
    r->state.moved = [link] (int n, const osc::Object& o) { const std::lock_guard<std::mutex> g (link->m); if (auto e = link->snd.lock()) e->engine->setPlace (n - 1, o.x, o.y, o.z); };
    if (! r->start (port)) { [self stopLive]; [self error: @"port"]; return; }
    net = std::move (r); [self followNow]; liveTick = 0; heard.fill (false); outSent = nil; livePos = liveLast = 0; liveIds.clear(); liveNames = nil;
    [NSUserDefaults.standardUserDefaults setInteger: port forKey: @"oscPort"];
    if (! awake) awake = [NSProcessInfo.processInfo beginActivityWithOptions: NSActivityUserInitiatedAllowingIdleSystemSleep reason: @"Live positions"];   // Nuendo est devant : macOS ne doit pas nous endormir
    win.title = @"SAWTCH ADM — Live"; win.representedURL = nil;
    [self js: @"live" data: @{ @"on": @YES, @"port": @(port) }];
    [self startSound];
}
// ---- Setup : demarre le direct et choisit les enceintes que la carte nomme ; un choix deja fait n'est jamais change
- (NSURL*) template_ { return [sawtchDir() URLByAppendingPathComponent: @"nuendo-template.npr"]; }
- (void) sendSetup
{
    [self js: @"setup" data: @{ @"auto": @([NSUserDefaults.standardUserDefaults boolForKey: @"autoLive"]), @"tpl": @([NSFileManager.defaultManager fileExistsAtPath: self.template_.path]) }];
}
- (void) runSetup
{
    const AudioObjectID d = self.outDevice;
    if (d && ! live::loops (d) && ! [self outSetup: d][@"fmt"])
        if (const adm::Layout* l = live::suggest (live::outputNames (d)))
        {
            [self setOut: @"fmt" to: @(l->id)];
            if (volume > 0.1f) { volume = 0.1f; [NSUserDefaults.standardUserDefaults setObject: @(volume) forKey: @"volume"]; if (doc && doc->player) doc->player->setVolume (volume); [self js: @"quiet" data: @(volume)]; }   // du casque aux enceintes : jamais fort d'un coup
            if (net) { [self startSound]; [self sendOuts]; }
        }
    if (! net) [self startLive: self.oscPort];
    [self sendSetup];
}
- (void) pickTemplate: (void (^) (void)) go
{
    NSOpenPanel* p = [NSOpenPanel openPanel]; p.message = @"Nuendo project (.npr)";
    [p beginSheetModalForWindow: win completionHandler: ^(NSModalResponse r) {
        if (r != NSModalResponseOK) return;
        if (! [p.URL.pathExtension.lowercaseString isEqualToString: @"npr"]) { [self error: @"tplBad"]; return; }
        [NSFileManager.defaultManager createDirectoryAtURL: sawtchDir() withIntermediateDirectories: YES attributes: nil error: nil];
        NSURL* tmp = tempFor (self.template_);
        if (! [NSFileManager.defaultManager copyItemAtURL: p.URL toURL: tmp error: nil] || ! replaceWith (tmp, self.template_)) { [self error: @"write"]; return; }
        [self sendSetup]; if (go) dispatch_async (dispatch_get_main_queue(), go);
    }];
}
// une nouvelle session : un dossier a son nom, avec une copie du modele ; rien d'existant n'est remplace
- (void) newSession
{
    if (! [NSFileManager.defaultManager fileExistsAtPath: self.template_.path]) { [self pickTemplate: ^{ [self newSession]; }]; return; }
    NSSavePanel* p = [NSSavePanel savePanel]; p.nameFieldStringValue = @"SAWTCH ATMOS";
    [p beginSheetModalForWindow: win completionHandler: ^(NSModalResponse r) { if (r == NSModalResponseOK) [self newSessionAt: p.URL]; }];
}
- (void) newSessionAt: (NSURL*) dir
{
    NSFileManager* fm = NSFileManager.defaultManager; NSURL* to = [dir URLByAppendingPathComponent: [dir.lastPathComponent stringByAppendingString: @".npr"]];
    if ([fm fileExistsAtPath: dir.path]) { [self error: @"tplHas"]; return; }
    if (! [fm createDirectoryAtURL: dir withIntermediateDirectories: NO attributes: nil error: nil] || ! [fm copyItemAtURL: self.template_ toURL: to error: nil]) { [self error: @"write"]; return; }
    lastFile = to; [self js: @"made" data: to.lastPathComponent];
}
- (void) endLive
{
    if (! net && ! awake) return;
    [self stopSound]; net.reset();
    if (awake) { [NSProcessInfo.processInfo endActivity: awake]; awake = nil; }
    [self followNow];
    [self js: @"live" data: @{ @"on": @NO, @"port": @(self.oscPort) }];
}
- (void) stopLive
{
    [self endLive];
    win.title = doc ? [@"SAWTCH ADM — " stringByAppendingString: doc->url.lastPathComponent] : @"SAWTCH ADM"; win.representedURL = doc ? doc->url : nil;
    if (doc) { for (size_t i = 0; i < gains.size(); ++i) { gains[i] = 1.0f; doc->player->setGain (i, 1.0f); } [self sendDoc]; }   // la page repart sans muet ni solo : le son aussi
}
// ---- le son : SAWTCH 128 -> binaural -> casque
- (void) stopSound { ++sndId; if (places) { const std::lock_guard<std::mutex> g (places->m); places->snd.reset(); } snd.reset(); sndState = @"off"; }
- (NSString*) outChoice { NSString* u = [NSUserDefaults.standardUserDefaults stringForKey: @"liveOut"] ?: @""; return u.length && live::device (u) ? u : @""; }   // "" : la sortie du Mac
// format et sorties des enceintes : gardes pour chaque carte son ; sans choix, binaural
- (NSDictionary*) outSetup: (AudioObjectID) d { id a = [NSUserDefaults.standardUserDefaults dictionaryForKey: @"liveSpeakers"][live::uid (d)]; return [a isKindOfClass: NSDictionary.class] ? a : @{}; }
- (void) setOut: (NSString*) k to: (id) v
{
    NSString* u = live::uid (self.outDevice); if (! u.length) return;
    NSMutableDictionary* all = [[NSUserDefaults.standardUserDefaults dictionaryForKey: @"liveSpeakers"] mutableCopy] ?: [NSMutableDictionary dictionary], *me = [[self outSetup: self.outDevice] mutableCopy];
    me[k] = v; all[u] = me; [NSUserDefaults.standardUserDefaults setObject: all forKey: @"liveSpeakers"];
}
- (const adm::Layout*) outLayout: (AudioObjectID) d
{
    id f = [self outSetup: d][@"fmt"]; const adm::Layout* l = [f isKindOfClass: NSString.class] ? adm::layoutFor ([f UTF8String]) : nullptr;
    return l && l->channels <= live::channels (d, kAudioObjectPropertyScopeOutput) ? l : nullptr;
}
- (adm::SpeakerRoute) outPlan: (AudioObjectID) d for: (const adm::Layout&) l
{
    std::map<std::string, int> mine; id m = [self outSetup: d][@"map"];
    if ([m isKindOfClass: NSDictionary.class]) for (int c = 0; c < l.channels; ++c) { id n = m[@(l.names[c])]; if ([n isKindOfClass: NSNumber.class]) mine[l.names[c]] = [n intValue]; }
    return adm::speakerRoute (l, live::plainNames (live::outputNames (d)), mine);
}
- (std::vector<int>) outRoute: (AudioObjectID) d for: (const adm::Layout&) l { return [self outPlan: d for: l].out; }
// reglage (dB) garde par sortie de la carte : une enceinte garde le sien, meme si le format change
- (float) outTrim: (AudioObjectID) d output: (int) k
{
    id t = [self outSetup: d][@"trim"]; id x = [t isKindOfClass: NSDictionary.class] ? t[[@(k) stringValue]] : nil;
    const float v = [x isKindOfClass: NSNumber.class] ? [x floatValue] : 0.0f;
    return k > 0 && std::isfinite (v) ? std::max (adm::LiveEngine::kTrimMin, std::min (adm::LiveEngine::kTrimMax, v)) : 0.0f;
}
- (void) applyOut: (live::Session&) s layout: (const adm::Layout&) l
{
    const auto r = [self outRoute: s.out for: l]; s.speaker.setRoute (r);
    for (int c = 0; c < l.channels; ++c) s.engine->setTrim (c, [self outTrim: s.out output: r[(size_t) c]]);
}
- (void) sendOuts
{
    const AudioObjectID d = self.outDevice; const adm::Layout* l = [self outLayout: d]; NSMutableDictionary *maps = [NSMutableDictionary dictionary], *how = [NSMutableDictionary dictionary];
    for (NSString* f in @[ @"stereo", @"5.1", @"7.1", @"7.1.2", @"7.1.4" ])
    {
        const auto& y = *adm::layoutFor (f.UTF8String); const auto plan = [self outPlan: d for: y]; const auto& r = plan.out; NSMutableArray* a = [NSMutableArray array];
        for (int c = 0; c < y.channels; ++c) [a addObject: @{ @"n": @(y.names[c]), @"o": @(r[(size_t) c]), @"g": @([self outTrim: d output: r[(size_t) c]]) }];
        maps[f] = a; how[f] = plan.how == adm::SpeakerRoute::How::manual ? @"manual" : plan.how == adm::SpeakerRoute::How::order ? @"order" : @"names";
    }
    NSDictionary* o = @{ @"list": live::outputs(), @"cur": self.outChoice, @"names": live::outputNames (d), @"fmt": l ? @(l->id) : @"binaural", @"maps": maps, @"how": how };
    if (! [o isEqual: outSent]) { outSent = o; [self js: @"outs" data: o]; }
}
- (AudioObjectID) outDevice { NSString* u = self.outChoice; return u.length ? live::device (u) : live::systemOutput(); }
- (void) startSound
{
    [self stopSound];
    if (! net) return;
    const AudioObjectID in = live::device (live::kCable), out = self.outDevice;
    if (! in) { sndState = @"cable"; return; }
    if (! out) { sndState = @"device"; return; }
    if (live::loops (out)) { sndState = @"loop"; return; }
    const AVAuthorizationStatus a = [AVCaptureDevice authorizationStatusForMediaType: AVMediaTypeAudio];
    const int mine = sndId;
    if (a == AVAuthorizationStatusNotDetermined)
    {
        sndState = @"ask";
        [AVCaptureDevice requestAccessForMediaType: AVMediaTypeAudio completionHandler: ^(BOOL ok) { (void) ok; dispatch_async (dispatch_get_main_queue(), ^{ if (mine == self->sndId && self->net) [self startSound]; }); }];
        return;
    }
    if (a != AVAuthorizationStatusAuthorized) { sndState = @"mic"; return; }
    const HrtfSet *b = &base, *bn = &baseNat; const BOOL nat = tone; const double fs = live::rate (in);
    if (fs < 8000) { sndState = @"device"; return; }
    sndState = @"wait"; const adm::Layout* lay = [self outLayout: out];
    dispatch_async (dispatch_get_global_queue (QOS_CLASS_USER_INITIATED, 0), ^{
        auto s = std::make_shared<live::Session>(); s->in = in; s->out = out; s->fs = fs;
        s->hrtf = b->resampledTo (fs); s->natural = HrtfTone::atRate (*bn, fs); s->natural.pair = StereoCentre::table (s->natural);
        s->engine = std::make_unique<adm::LiveEngine> (fs, nat ? &s->natural : &s->hrtf, true, lay);
        dispatch_async (dispatch_get_main_queue(), ^{
            if (mine != self->sndId || ! self->net) return;
            if (nat != self->tone) s->engine->setHrtf (self->tone ? &s->natural : &s->hrtf);
            s->engine->setVolume (self->volume); self->snd = s; [self applyEq];
            { const std::lock_guard<std::mutex> g (self->places->m); self->places->snd = s; }
            for (auto& [n, o] : self->net->state.objects()) s->engine->setPlace (n - 1, o.x, o.y, o.z);
            self->livePos = 0; self->liveIds.clear();   // la page renvoie ses muets avec la nouvelle liste
            if (lay) [self applyOut: *s layout: *lay];
            const bool ok = s->cable.open (s->in, s->engine.get()) && s->speaker.open (s->out, s->engine.get());
            if (! ok) { [self stopSound]; self->sndState = @"device"; return; }
            self->sndState = @"on";
        });
    });
}
// deux fois par seconde : cable, sortie ou frequence changes
- (void) watchSound
{
    if ([sndState isEqualToString: @"wait"] || [sndState isEqualToString: @"ask"]) return;
    if (snd)
    {
        const AudioObjectID in = live::device (live::kCable), out = self.outDevice;
        if (in != snd->in || out != snd->out || std::fabs (live::rate (in) - snd->fs) > 1
            || snd->speaker.wide != std::min (live::channels (out, kAudioObjectPropertyScopeOutput), live::kMaxOutputs)) /* une carte ajoutee ou enlevee : ses sorties changent */ [self startSound]; else snd->engine->refresh();
    }
    else if (liveTick % 60 == 0) [self startSound];
}
- (int) oscPort { const NSInteger p = [NSUserDefaults.standardUserDefaults integerForKey: @"oscPort"]; return p >= 1024 && p <= 65535 ? (int) p : 4001; }
- (void) tickLive
{
    const auto st = net->state.stats();
    if (liveTick % 15 == 0) [self watchSound];
    bool fresh = false;
    if (snd) for (int c = 0; c < adm::kLiveChannels; ++c) if (! heard[(size_t) c] && snd->engine->level (c) > 1e-4f) heard[(size_t) c] = fresh = true;
    if (st.positions != livePos || fresh || (snd && ! liveIds.empty()))
    {
        livePos = st.positions;
        const auto obj = net->state.objects();
        std::vector<int> ids; NSMutableArray *items = [NSMutableArray array], *ps = [NSMutableArray array], *lv = [NSMutableArray array]; NSMutableString* names = [NSMutableString string];
        auto q = [] (float v) { return @(std::round (v * 1000) / 1000.0); };
        const bool any = std::find (heard.begin(), heard.end(), true) != heard.end() || ! obj.empty();
        for (int c = 0; any && c < osc::State::kMaxObject; ++c)   // le bed, puis les objets dont une position ou du son est arrive
        {
            const auto it = obj.find (c + 1); const bool has = it != obj.end(), bed = ! has && c < adm::kLiveBed;
            if (! has && ! (snd && (bed || (c < adm::kLiveChannels && heard[(size_t) c])))) continue;
            const osc::Object o = has ? it->second : osc::Object();
            NSString* nm = o.name.empty() ? nil : [NSString stringWithUTF8String: o.name.c_str()];
            NSArray* p = bed ? @[ q (adm::liveBed (c).x), q (adm::liveBed (c).y), q (adm::liveBed (c).z) ] : @[ q (o.x), q (o.y), q (o.z) ];
            ids.push_back (bed ? -1 - c : c); [names appendFormat: @"%@\n", nm ?: @""]; [ps addObject: p];
            [lv addObject: snd && c < adm::kLiveChannels ? @(std::round (std::min (4.0f, snd->engine->level (c)) * 10000) / 10000.0) : @0];
            if (bed) [items addObject: @{ @"n": @(adm::liveBed (c).name), @"g": @"Bed 7.1.2", @"id": @"bed", @"o": @NO, @"l": @(c == 3), @"p": p }];
            else [items addObject: @{ @"n": nm ?: [NSString stringWithFormat: @"Object %d", c + 1], @"g": @"", @"id": [NSString stringWithFormat: @"%d", c + 1], @"o": @YES, @"l": @NO, @"p": p }];
        }
        if (! ids.empty() && (ids != liveIds || ! [names isEqualToString: liveNames]))
        {
            liveIds = ids; liveNames = names;
            [self js: @"doc" data: @{ @"name": @"Live · Nuendo", @"live": @YES, @"dur": @0, @"rate": @0, @"bits": @0, @"items": items }];
        }
        if (! ids.empty()) [self js: @"tick" data: @{ @"t": @0, @"play": @NO, @"p": ps, @"lv": lv, @"m": snd ? @[ @(snd->engine->takePeak (0)), @(snd->engine->takePeak (1)) ] : @[ @0, @0 ], @"b": [self bus] }];
    }
    if (liveTick % 15 == 0)   // deux fois par seconde : ce qui arrive, compris ou non
    {
        [self js: @"livest" data: @{ @"rate": @((double) (st.positions - liveLast) * 2), @"pos": @(st.positions), @"packets": @(st.packets), @"other": @(st.other), @"last": [NSString stringWithUTF8String: st.last.c_str()] ?: @"", @"snd": sndState ?: @"off", @"heard": @(std::count (heard.begin(), heard.end(), true)) }];
        liveLast = st.positions;
    }
    if (liveTick++ % 60 == 0)   // liste des sorties, envoyee seulement si elle change
    {
        [self sendOuts];
    }
}
- (void) tick
{
    if (ready) [self tickTimecode];
    if (ready && net) { [self tickLive]; return; }
    if (! ready || ! doc || ! doc->player) return;
    auto& p = *doc->player;
    if (p.playing()) idle = 0; else if (++idle == 15 && ! (follow && mtc.at (0).seen)) doc->out.stop();   // en pause : la carte son est liberee
    if (idle > 30 && ! NSApp.active) return;
    const double t = (double) p.position() / doc->file.w.rate;
    NSMutableArray *ps = [NSMutableArray array], *lv = [NSMutableArray array];
    for (size_t i = 0; i < doc->file.items.size(); ++i)
    {
        auto& it = doc->file.items[i];
        [ps addObject: it.isObject ? [self pos: it at: t] : @0];
        [lv addObject: @(p.playing() ? std::round (std::min (4.0f, p.level (i)) * 10000) / 10000.0 : 0.0)];
    }
    [self js: @"tick" data: @{ @"t": @(t), @"play": @(p.playing()), @"p": ps, @"lv": lv, @"m": @[ @(p.takePeak (0)), @(p.takePeak (1)) ], @"b": [self bus] }];
}
// cretes 7.1.2 du mix depuis le dernier appel ; en pause, le rendu d'avance ne compte pas
- (NSArray*) bus
{
    NSMutableArray* a = [NSMutableArray array];
    for (int c = 0; c < adm::kLiveBed; ++c)
    {
        const float v = net ? (snd ? snd->engine->takeBus (c) : 0.0f) : doc->player->takeBus (c);
        [a addObject: @(net || doc->player->playing() ? std::round (std::min (8.0f, v) * 100000) / 100000.0 : 0.0)];
    }
    return a;
}

// --------------------------------------------------------------------------- casque
- (NSURL*) hpDir { return [sawtchDir() URLByAppendingPathComponent: @"headphones"]; }
- (NSString*) lang { NSString* l = [NSString stringWithContentsOfURL: [sawtchDir() URLByAppendingPathComponent: @"language.txt"] encoding: NSUTF8StringEncoding error: nil]; return [l stringByTrimmingCharactersInSet: NSCharacterSet.whitespaceAndNewlineCharacterSet] ?: @""; }
- (void) sendHeadphones
{
    NSMutableArray* a = [NSMutableArray array];
    for (NSString* f in [[NSFileManager.defaultManager contentsOfDirectoryAtPath: self.hpDir.path error: nil] sortedArrayUsingSelector: @selector (localizedCaseInsensitiveCompare:)])
        if ([f.pathExtension.lowercaseString isEqualToString: @"txt"]) [a addObject: f.stringByDeletingPathExtension];
    NSString* cur = [NSUserDefaults.standardUserDefaults stringForKey: @"headphones"] ?: @"";
    [self js: @"hp" data: @{ @"list": a, @"cur": [a containsObject: cur] ? cur : @"" }];
    [self loadHp: [a containsObject: cur] ? cur : @""];
}
- (BOOL) read: (NSURL*) u into: (EqPreset&) p
{
    NSString* t = [NSString stringWithContentsOfURL: u encoding: NSUTF8StringEncoding error: nil];
    return t && t.length < 65536 && parseAutoEq (t.UTF8String, p) && ! p.filters.empty();
}
- (void) loadHp: (NSString*) name
{
    EqPreset p; eqOn = NO;
    if (name.length && [name isEqualToString: name.lastPathComponent])
    {
        if ([self read: [self.hpDir URLByAppendingPathComponent: [name stringByAppendingString: @".txt"]] into: p]) { eq = p; eqOn = YES; }
        else [self error: @"hpbad"];
    }
    [self applyEq];
}
- (void) applyEq { if (snd) snd->engine->setEq (eqOn ? makeCoeffs (eq, snd->fs) : flatCoeffs()); if (doc && doc->player) doc->player->setEq (eqOn ? makeCoeffs (eq, doc->file.w.rate) : flatCoeffs()); }
- (void) importHp
{
    NSOpenPanel* p = [NSOpenPanel openPanel]; p.message = @"AutoEq ParametricEQ (.txt)";
    [p beginSheetModalForWindow: win completionHandler: ^(NSModalResponse r) {
        if (r != NSModalResponseOK) return;
        EqPreset e; NSURL* u = p.URL;
        if (! [u.pathExtension.lowercaseString isEqualToString: @"txt"] || ! [self read: u into: e]) { [self error: @"hpbad"]; return; }
        [NSFileManager.defaultManager createDirectoryAtURL: self.hpDir withIntermediateDirectories: YES attributes: nil error: nil];
        NSURL* to = [self.hpDir URLByAppendingPathComponent: u.lastPathComponent];
        if (! [NSFileManager.defaultManager fileExistsAtPath: to.path] && ! [NSFileManager.defaultManager copyItemAtURL: u toURL: to error: nil]) { [self error: @"write"]; return; }
        [NSUserDefaults.standardUserDefaults setObject: to.lastPathComponent.stringByDeletingPathExtension forKey: @"headphones"]; [self sendHeadphones];
    }];
}

// --------------------------------------------------------------------------- export et conversion
- (void) save: (NSString*) name in: (NSURL*) dir then: (void (^) (NSURL*)) go
{
    NSSavePanel* p = [NSSavePanel savePanel]; p.nameFieldStringValue = name; p.directoryURL = dir;
    [p beginSheetModalForWindow: win completionHandler: ^(NSModalResponse r) { if (r == NSModalResponseOK) go (p.URL); }];
}
- (BOOL) licensed { if (installedLicence()) return YES; [self error: @"licence"]; return NO; }

- (void) exportAs: (NSString*) fmt
{
    if (! [fmt isKindOfClass: NSString.class] || ! ([fmt isEqualToString: @"binaural"] || adm::layoutFor (fmt.UTF8String))) return;
    if (! doc || net || busy || ! [self licensed]) return;
    NSString* n = [doc->url.lastPathComponent.stringByDeletingPathExtension stringByAppendingFormat: @"_%@.wav", fmt];
    [self save: n in: doc->url.URLByDeletingLastPathComponent then: ^(NSURL* to) { [self exportTo: to as: fmt]; }];
}
- (void) exportTo: (NSURL*) to as: (NSString*) fmt
{
    if (! doc || busy) return;
    if ([to.URLByResolvingSymlinksInPath isEqual: doc->url.URLByResolvingSymlinksInPath]) { [self error: @"same"]; return; }
    busy = YES; auto d = doc; auto g = gains; const BOOL useEq = eqOn, nat = tone; const EqPreset preset = eq;
    auto stop = cancel = std::make_shared<std::atomic<bool>> (false);
    [self js: @"job" data: @{ @"k": @"exp", @"p": @0 }];
    dispatch_async (dispatch_get_global_queue (QOS_CLASS_USER_INITIATED, 0), ^{
        NSString* err = nil; double peak = 0, down = 0;
        NSURL* tmp = tempFor (to); const adm::Layout* lay = adm::layoutFor (fmt.UTF8String);   // aucun : binaural
        @autoreleasepool
        {
            adm::File f; std::vector<float> L, R;
            if (f.open (d->url.fileSystemRepresentation) != adm::File::Result::Ok || f.items.size() != g.size()) err = @"unreadable";
            else if (lay)
            {
                const auto r = adm::mixdown (f, *lay, g, tmp.fileSystemRepresentation, down, [&] (double p) {
                    dispatch_async (dispatch_get_main_queue(), ^{ if (self->busy) [self js: @"job" data: @{ @"k": @"exp", @"p": @(p) }]; });
                    return ! stop->load();
                });
                if (r != adm::MixResult::Ok) { [NSFileManager.defaultManager removeItemAtURL: tmp error: nil]; err = r == adm::MixResult::Cancelled ? @"cancel" : r == adm::MixResult::Silent ? @"silent" : @"write"; }
                else if (! replaceWith (tmp, to)) err = @"write";
            }
            else
            {
                const int cores = (int) std::thread::hardware_concurrency();
                adm::Renderer r (f, nat ? &d->natural : &d->hrtf, 2.5f, 0.0f, std::max (1, std::min (6, cores - 2)));   // l'ecoute continue pendant l'export
                for (size_t i = 0; i < g.size(); ++i) r.setGain (i, g[i]);
                r.seek (0);
                StereoEq q; if (useEq) { q.prepare (f.w.rate); q.setCoeffs (makeCoeffs (preset, f.w.rate)); }
                const bool done = adm::renderAll (f, r, useEq ? &q : nullptr, 2.0f, L, R, [&] (double p) {
                    dispatch_async (dispatch_get_main_queue(), ^{ if (self->busy) [self js: @"job" data: @{ @"k": @"exp", @"p": @(p) }]; });
                    return ! stop->load();
                });
                if (! done) err = @"cancel";
                else
                {
                    peak = adm::peakOf (L, R);
                    if (peak <= 0) err = @"silent";
                    else
                    {
                        const float k = 0.8912509f / (float) peak; for (size_t i = 0; i < L.size(); ++i) { L[i] *= k; R[i] *= k; }   // crete a -1 dBFS
                        if (! adm::writeWav24 (tmp.fileSystemRepresentation, L, R, f.w.rate) || ! replaceWith (tmp, to)) { [NSFileManager.defaultManager removeItemAtURL: tmp error: nil]; err = @"write"; }
                    }
                }
            }
        }
        dispatch_async (dispatch_get_main_queue(), ^{ self->lastFmt = fmt; [self finish: @"exp" file: to error: err gain: lay ? down : peak > 0 ? -1.0 - 20 * std::log10 (peak) : 0]; });
    });
}
- (void) finish: (NSString*) k file: (NSURL*) to error: (NSString*) err gain: (double) g
{
    busy = NO; cancel.reset();
    [self js: @"done" data: @{ @"k": k, @"file": to.lastPathComponent, @"err": err ?: @"", @"gain": @(g), @"fmt": lastFmt ?: @"" }];
    if (! err) lastFile = to;
}

- (void) convertStereo: (double) surround
{
    if (! stereo || busy || ! [self licensed]) return;
    NSString* n = [stereo.lastPathComponent.stringByDeletingPathExtension stringByAppendingString: @"_ADM.wav"];
    [self save: n in: stereo.URLByDeletingLastPathComponent then: ^(NSURL* to) { [self convertTo: to surround: surround]; }];
}
- (void) convertTo: (NSURL*) to surround: (double) surround
{
    if (! stereo || busy) return;
    NSURL* from = stereo;
    if ([to.URLByResolvingSymlinksInPath isEqual: from.URLByResolvingSymlinksInPath]) { [self error: @"same"]; return; }
    busy = YES; [self js: @"job" data: @{ @"k": @"conv", @"p": @-1 }];
    dispatch_async (dispatch_get_global_queue (QOS_CLASS_USER_INITIATED, 0), ^{
        std::vector<float> L, R; NSString* err = decodeStereo (from, L, R); stereoadm::Report rep; NSURL* tmp = tempFor (to);
        if (! err)
        {
            stereoadm::Options o; o.surround = std::isfinite (surround) ? std::max (-24.0, std::min (12.0, surround)) : 6.0;
            if (L.size() * stereoadm::NCH * 3 > 0xF0000000ull) err = @"long";
            else if (! stereoadm::convert (L, R, tmp.fileSystemRepresentation, o, rep) || ! replaceWith (tmp, to)) { [NSFileManager.defaultManager removeItemAtURL: tmp error: nil]; err = @"write"; }
        }
        const double gain = rep.gainDb;
        dispatch_async (dispatch_get_main_queue(), ^{ [self finish: @"conv" file: to error: err gain: gain]; if (! err) [self openURL: to]; });
    });
}

// --------------------------------------------------------------------------- messages de la page
- (void) userContentController: (WKUserContentController*) u didReceiveScriptMessage: (WKScriptMessage*) msg
{
    (void) u;
    if (! [msg.body isKindOfClass: NSArray.class] || [msg.body count] < 1) return;
    NSString* c = msg.body[0]; id v = [msg.body count] > 1 ? msg.body[1] : nil;
    if (! [c isKindOfClass: NSString.class]) return;
    const double num = [v isKindOfClass: NSNumber.class] && std::isfinite ([v doubleValue]) ? [v doubleValue] : 0;
    adm::Player* p = doc && ! net ? doc->player.get() : nullptr;   // en direct, les commandes de lecture ne touchent pas au fichier ouvert avant
    if ([c isEqualToString: @"ready"])
    {
        ready = YES; tcSent = nil;
        [self js: @"init" data: @{ @"lang": self.lang, @"ver": [NSBundle.mainBundle objectForInfoDictionaryKey: @"CFBundleShortVersionString"] ?: @"", @"lic": installedLicence() ?: @"", @"vol": @(volume), @"tone": @(tone), @"port": @(self.oscPort) }];
        [self sendHeadphones]; [self sendSetup];
        if (net) { liveIds.clear(); livePos = 0; outSent = nil; [self js: @"live" data: @{ @"on": @YES, @"port": @(self.oscPort) }]; } else [self sendDoc];
        if (pending) { NSURL* f = pending; pending = nil; [self openURL: f]; }
        else if (! net && ! doc && [NSUserDefaults.standardUserDefaults boolForKey: @"autoLive"]) [self startLive: self.oscPort];
#ifdef SAWTCH_DEV
        [self devRun];
#endif
    }
    else if ([c isEqualToString: @"open"]) [self openPanel];
    else if ([c isEqualToString: @"live"]) { if (num > 0.5) [self startLive: (int) std::min (num, 100000.0)]; else [self stopLive]; }
    else if ([c isEqualToString: @"setup"]) [self runSetup];
    else if ([c isEqualToString: @"auto"]) { [NSUserDefaults.standardUserDefaults setBool: num > 0.5 forKey: @"autoLive"]; [self sendSetup]; }
    else if ([c isEqualToString: @"session"]) [self newSession];
    else if ([c isEqualToString: @"template"]) [self pickTemplate: nil];
    else if ([c isEqualToString: @"play"] && p)
    {
        if (doc->chase->active()) return;   // le timecode commande
        if (num > 0.5 && ! doc->out.start()) { [self error: @"device"]; return; }
        p->setPlaying (num > 0.5); idle = 0;
    }
    else if ([c isEqualToString: @"seek"] && p && ! doc->chase->active()) p->seek ((std::uint64_t) (std::max (0.0, num) * doc->file.w.rate));
    else if ([c isEqualToString: @"tcon"]) { follow = num > 0.5; [NSUserDefaults.standardUserDefaults setBool: follow forKey: @"tcFollow"]; [self followNow]; }
    else if ([c isEqualToString: @"tcst"] && [v isKindOfClass: NSString.class])   // "" : le timecode de maintenant
    {
        const auto s = mtc.at (live::seconds (AudioGetCurrentHostTime())); adm::Timecode t;
        if ([v length] == 0) { if (! s.seen) { [self error: @"tcNo"]; return; } t = adm::Timecode::from (std::lround (s.frames), s.code); }
        else if ([v length] > 11 || ! adm::Timecode::parse ([v UTF8String], t)) { tcSent = nil; [self error: @"tcBad"]; return; }
        [NSUserDefaults.standardUserDefaults setObject: @(t.text().c_str()) forKey: @"tcStart"]; if (doc) doc->startSet = true; [self applyStart]; tcSent = nil;
    }
    else if ([c isEqualToString: @"vol"]) { volume = (float) std::max (0.0, std::min (2.0, num)); [NSUserDefaults.standardUserDefaults setObject: @(volume) forKey: @"volume"]; if (snd) snd->engine->setVolume (volume); if (doc && doc->player) doc->player->setVolume (volume); }
    else if ([c isEqualToString: @"out"] && [v isKindOfClass: NSString.class]) { [NSUserDefaults.standardUserDefaults setObject: v forKey: @"liveOut"]; outSent = nil; [self startSound]; [self sendOuts]; }
    else if ([c isEqualToString: @"ofmt"] && net && [v isKindOfClass: NSString.class] && ([v isEqualToString: @"binaural"] || adm::layoutFor ([v UTF8String]))) { [self setOut: @"fmt" to: v]; [self startSound]; [self sendOuts]; }
    else if ([c isEqualToString: @"omap"] && net && [v isKindOfClass: NSArray.class] && [v count] == 2 && [v[0] isKindOfClass: NSString.class] && [v[1] isKindOfClass: NSNumber.class])
    {
        const adm::Layout* l = [self outLayout: self.outDevice]; if (! l) return;
        const auto r = [self outRoute: self.outDevice for: *l]; id old = [self outSetup: self.outDevice][@"map"]; NSMutableDictionary* m = [old isKindOfClass: NSDictionary.class] ? [old mutableCopy] : [NSMutableDictionary dictionary]; const int n = [v[1] intValue];
        for (int k = 0; k < l->channels; ++k) if ([v[0] isEqualToString: @(l->names[k])]) m[v[0]] = @(n); else if (n > 0 && r[(size_t) k] == n) m[@(l->names[k])] = @0;   // une sortie, un seul haut-parleur
        [self setOut: @"map" to: m]; if (snd && snd->engine->speakers() == l) [self applyOut: *snd layout: *l]; [self sendOuts];
    }
    else if ([c isEqualToString: @"oauto"] && net)   // retour aux noms de la carte, pour ce format ; les dB restent
    {
        const adm::Layout* l = [self outLayout: self.outDevice]; id old = [self outSetup: self.outDevice][@"map"]; if (! l || ! [old isKindOfClass: NSDictionary.class]) return;
        NSMutableDictionary* m = [old mutableCopy]; for (int k = 0; k < l->channels; ++k) [m removeObjectForKey: @(l->names[k])];
        [self setOut: @"map" to: m]; if (snd && snd->engine->speakers() == l) [self applyOut: *snd layout: *l]; [self sendOuts];
    }
    else if ([c isEqualToString: @"otrim"] && net && [v isKindOfClass: NSArray.class] && [v count] == 2 && [v[0] isKindOfClass: NSNumber.class] && [v[1] isKindOfClass: NSNumber.class] && [v[0] intValue] > 0 && std::isfinite ([v[1] doubleValue]))
    {
        const adm::Layout* l = [self outLayout: self.outDevice]; if (! l) return;
        id old = [self outSetup: self.outDevice][@"trim"]; NSMutableDictionary* m = [old isKindOfClass: NSDictionary.class] ? [old mutableCopy] : [NSMutableDictionary dictionary];
        m[[@([v[0] intValue]) stringValue]] = @(std::max (adm::LiveEngine::kTrimMin, std::min (adm::LiveEngine::kTrimMax, [v[1] floatValue])));
        [self setOut: @"trim" to: m]; if (snd && snd->engine->speakers() == l) [self applyOut: *snd layout: *l]; [self sendOuts];
    }
    else if ([c isEqualToString: @"otest"] && [v isKindOfClass: NSArray.class] && [v count] == 2 && [v[0] isKindOfClass: NSNumber.class] && [v[1] isKindOfClass: NSNumber.class]) { if (snd) { if ([v[0] intValue] < 0) snd->engine->testStop(); else snd->engine->test ([v[0] intValue], [v[1] intValue]); } }
    else if ([c isEqualToString: @"mic"]) [NSWorkspace.sharedWorkspace openURL: [NSURL URLWithString: @"x-apple.systempreferences:com.apple.preference.security?Privacy_Microphone"]];
    else if ([c isEqualToString: @"gains"] && net && [v isKindOfClass: NSArray.class] && [v count] == liveIds.size())
    {
        if (snd) for (size_t i = 0; i < liveIds.size(); ++i) snd->engine->setGain (liveIds[i] < 0 ? -1 - liveIds[i] : liveIds[i], [v[i] isKindOfClass: NSNumber.class] && [v[i] boolValue] ? 1.0f : 0.0f);
    }
    else if ([c isEqualToString: @"gains"] && p && [v isKindOfClass: NSArray.class] && [v count] == gains.size())
        for (size_t i = 0; i < gains.size(); ++i) { gains[i] = [v[i] isKindOfClass: NSNumber.class] && [v[i] boolValue] ? 1.0f : 0.0f; p->setGain (i, gains[i]); }
    else if ([c isEqualToString: @"hp"] && [v isKindOfClass: NSString.class]) { [NSUserDefaults.standardUserDefaults setObject: v forKey: @"headphones"]; [self loadHp: v]; }
    else if ([c isEqualToString: @"tone"]) { tone = num > 0.5; [NSUserDefaults.standardUserDefaults setBool: tone forKey: @"tone"]; if (snd) snd->engine->setHrtf (tone ? &snd->natural : &snd->hrtf); if (doc && doc->player) doc->player->setHrtf (tone ? &doc->natural : &doc->hrtf); }
    else if ([c isEqualToString: @"hpImport"]) [self importHp];
    else if ([c isEqualToString: @"export"]) [self exportAs: v];
    else if ([c isEqualToString: @"cancel"]) { if (cancel) cancel->store (true); }
    else if ([c isEqualToString: @"convert"]) [self convertStereo: num];
    else if ([c isEqualToString: @"reveal"]) { if (lastFile) [NSWorkspace.sharedWorkspace activateFileViewerSelectingURLs: @[ lastFile ]]; }
    else if ([c isEqualToString: @"lang"] && [@[ @"en", @"fr", @"ar" ] containsObject: v ?: @""])
    {
        [NSFileManager.defaultManager createDirectoryAtURL: sawtchDir() withIntermediateDirectories: YES attributes: nil error: nil];
        [v writeToURL: [sawtchDir() URLByAppendingPathComponent: @"language.txt"] atomically: YES encoding: NSUTF8StringEncoding error: nil];
    }
    else if ([c isEqualToString: @"licence"] && [v isKindOfClass: NSString.class])
    {
        NSString* mail = [v length] < 4096 ? licenceEmail (v) : nil;
        if (mail && ! installedLicence())   // une licence valide deja installee n'est jamais remplacee
        {
            NSString* key = [[v componentsSeparatedByCharactersInSet: NSCharacterSet.whitespaceAndNewlineCharacterSet] componentsJoinedByString: @""];
            [NSFileManager.defaultManager createDirectoryAtURL: sawtchDir() withIntermediateDirectories: YES attributes: nil error: nil];
            if (! [[key stringByAppendingString: @"\n"] writeToURL: [sawtchDir() URLByAppendingPathComponent: @"license.key"] atomically: YES encoding: NSUTF8StringEncoding error: nil]) mail = nil;
        }
        [self js: @"lic" data: mail ?: @""];
    }
}

#ifdef SAWTCH_DEV   // essais automatiques seulement : jamais dans l'application livree
- (void) devRun
{
    static BOOL once = NO; NSString* path = NSProcessInfo.processInfo.environment[@"SAWTCH_DEV_SCRIPT"];
    if (once || ! path) return; once = YES;
    [self devStep: [[NSString stringWithContentsOfFile: path encoding: NSUTF8StringEncoding error: nil] componentsSeparatedByString: @"\n"] at: 0];
}
- (void) devStep: (NSArray<NSString*>*) l at: (NSUInteger) i
{
    if (i >= l.count) return;
    NSRange s = [l[i] rangeOfString: @" "]; NSString* c = s.length ? [l[i] substringToIndex: s.location] : l[i]; NSString* a = s.length ? [l[i] substringFromIndex: s.location + 1] : @"";
    void (^next) (double) = ^(double w) { dispatch_after (dispatch_time (DISPATCH_TIME_NOW, (int64_t) (w * 1e9)), dispatch_get_main_queue(), ^{ [self devStep: l at: i + 1]; }); };
    if ([c isEqualToString: @"open"]) { [self openURL: [NSURL fileURLWithPath: a]]; next (0); }
    else if ([c isEqualToString: @"wait"]) next (a.doubleValue);
    else if ([c isEqualToString: @"size"]) { NSArray* w = [a componentsSeparatedByString: @"x"]; [win setContentSize: NSMakeSize ([w[0] doubleValue], [w[1] doubleValue])]; next (0.3); }
    else if ([c isEqualToString: @"export"]) { NSRange k = [a rangeOfString: @" "]; [self exportTo: [NSURL fileURLWithPath: [a substringFromIndex: k.location + 1]] as: [a substringToIndex: k.location]]; next (0); }
    else if ([c isEqualToString: @"convert"]) { [self convertTo: [NSURL fileURLWithPath: a] surround: 6]; next (0); }
    else if ([c isEqualToString: @"js"]) [web evaluateJavaScript: a completionHandler: ^(id r, NSError* e) { fprintf (stdout, "js> %s\n", (e ? e.description : [r description] ?: @"nil").UTF8String); fflush (stdout); next (0.05); }];
    else if ([c isEqualToString: @"stat"]) { if (doc->chase) { const auto q = mtc.at (live::seconds (AudioGetCurrentHostTime())); fprintf (stdout, "voulu %.3f ecart %.2f ms ", doc->chase->wanted (q) / doc->file.w.rate, doc->chase->errorMs()); } fprintf (stdout, "pos %.3f playing %d underruns %d\n", (double) doc->player->position() / doc->file.w.rate, doc->player->playing(), doc->player->underruns()); fflush (stdout); next (0); }
    else if ([c isEqualToString: @"livestat"]) { fprintf (stdout, "son %s", sndState.UTF8String); if (snd) fprintf (stdout, " coupures %d pertes %d retard %.1f ms ecart %.1f ppm bed>objet %u", snd->engine->underruns(), snd->engine->lost(), snd->engine->lagSeconds() * 1e3, snd->engine->drift(), snd->engine->bedAsObject()); fprintf (stdout, "\n"); fflush (stdout); next (0); }
    else if ([c isEqualToString: @"rec"])   // rec <uid du cable> <secondes> <fichier> : ce qui sort de l'application
    {
        NSArray* w = [a componentsSeparatedByString: @" "]; const AudioObjectID d = live::device (w[0]);
        struct Rec { std::vector<float> x; size_t n = 0; double h = 0; }; static Rec q; q = {}; q.x.resize ((size_t) (48000 * 2 * [w[1] doubleValue]));
        AudioDeviceIOProcID p = nullptr;
        AudioDeviceCreateIOProcID (d, [] (AudioObjectID, const AudioTimeStamp*, const AudioBufferList* in, const AudioTimeStamp* t, AudioBufferList* o, const AudioTimeStamp*, void*) -> OSStatus {
            std::memset (o->mBuffers[0].mData, 0, o->mBuffers[0].mDataByteSize); const size_t k = in->mBuffers[0].mDataByteSize / 4;
            if (! q.n) q.h = live::seconds (t->mHostTime); if (q.n + k <= q.x.size()) { std::memcpy (&q.x[q.n], in->mBuffers[0].mData, k * 4); q.n += k; } return noErr; }, nullptr, &p);
        AudioDeviceStart (d, p); NSString* to = w[2];
        dispatch_after (dispatch_time (DISPATCH_TIME_NOW, (int64_t) ([w[1] doubleValue] * 1e9)), dispatch_get_main_queue(), ^{ AudioDeviceStop (d, p); AudioDeviceDestroyIOProcID (d, p); [[NSData dataWithBytes: q.x.data() length: q.n * 4] writeToFile: to atomically: YES]; fprintf (stdout, "rec %zu t0 %.6f\n", q.n / 2, q.h); fflush (stdout); });
        next (0);
    }
    else if ([c isEqualToString: @"shot"]) [web takeSnapshotWithConfiguration: nil completionHandler: ^(NSImage* im, NSError*) {
        NSBitmapImageRep* b = [NSBitmapImageRep imageRepWithData: im.TIFFRepresentation]; [[b representationUsingType: NSBitmapImageFileTypePNG properties: @{}] writeToFile: a atomically: YES]; next (0.05); }];
    else if ([c isEqualToString: @"newsession"]) { [self newSessionAt: [NSURL fileURLWithPath: a]]; next (0.3); }
    else if ([c isEqualToString: @"quit"]) [NSApp terminate: nil];
    else next (0);
}
#endif
@end

int main (int argc, const char** argv)
{
    @autoreleasepool
    {
        if (argc == 3 && ! std::strcmp (argv[1], "--check-licence"))   // tests : 0 si le fichier contient une cle valide
        {
            NSString* t = [NSString stringWithContentsOfFile: @(argv[2]) encoding: NSUTF8StringEncoding error: nil];
            return t && licenceEmail (t) ? 0 : 1;
        }
        NSApplication* a = NSApplication.sharedApplication; a.activationPolicy = NSApplicationActivationPolicyRegular;
        static AppDelegate* d = [AppDelegate new]; a.delegate = d;
        [a run];
    }
    return 0;
}
