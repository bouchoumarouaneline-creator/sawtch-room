// SAWTCH ADM - application macOS : ouvre un ADM BWF, l'ecoute au casque, montre les objets, exporte en binaural.
// Cocoa + WKWebView + CoreAudio, sans JUCE. Le moteur est dans Source/Adm*.h, l'interface dans apps/adm/adm.html.
#import <AudioToolbox/AudioToolbox.h>
#import <Cocoa/Cocoa.h>
#import <CommonCrypto/CommonDigest.h>
#import <Security/Security.h>
#import <WebKit/WebKit.h>

#include "AdmPlayer.h"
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
    bool open (adm::Player* p, double rate)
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
    static OSStatus render (void* p, AudioUnitRenderActionFlags*, const AudioTimeStamp*, UInt32, UInt32 n, AudioBufferList* b)
    {
        ((adm::Player*) p)->pull ((float*) b->mBuffers[0].mData, (float*) b->mBuffers[b->mNumberBuffers > 1 ? 1 : 0].mData, (int) n);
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
    Output out;   // detruit en premier : le son s'arrete avant le lecteur
    ~Doc() { out.close(); }
};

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
    std::shared_ptr<std::atomic<bool>> cancel; BOOL busy; int idle, openId;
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
    volume = 1.0f;
    NSData* h = [NSData dataWithContentsOfURL: [NSBundle.mainBundle URLForResource: @"hrtf_sadie_d2_48k" withExtension: @"bin"]];
    if (! h || ! base.loadFromMemory (h.bytes, h.length)) { NSAlert* a = [NSAlert new]; a.messageText = @"SAWTCH ADM is damaged. Please install it again."; [a runModal]; [NSApp terminate: nil]; return; }

    baseNat = HrtfTone::neutral (base, 1.0f);
    tone = [NSUserDefaults.standardUserDefaults objectForKey: @"tone"] ? [NSUserDefaults.standardUserDefaults boolForKey: @"tone"] : YES;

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
- (void) applicationWillTerminate: (NSNotification*) n { (void) n; [timer invalidate]; if (cancel) cancel->store (true); doc.reset(); }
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
            if (st) { self->stereo = url; if (self->doc && self->doc->player) self->doc->player->setPlaying (false); [self js: @"stereo" data: url.lastPathComponent]; }
            else if (err) [self error: err];
            else [self install: d];
        });
    });
}
- (void) install: (std::shared_ptr<Doc>) d
{
    doc = d; stereo = nil; gains.assign (d->file.items.size(), 1.0f);
    d->player->setHrtf (tone ? &d->natural : &d->hrtf); d->player->setVolume (volume); [self applyEq];
    if (! d->out.open (d->player.get(), d->file.w.rate)) [self error: @"device"];
    win.title = [@"SAWTCH ADM — " stringByAppendingString: d->url.lastPathComponent]; win.representedURL = d->url;
    [self sendDoc];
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
- (void) tick
{
    if (! ready || ! doc || ! doc->player) return;
    auto& p = *doc->player;
    if (p.playing()) idle = 0; else if (++idle == 15) doc->out.stop();   // en pause : la carte son est liberee
    if (idle > 30 && ! NSApp.active) return;
    const double t = (double) p.position() / doc->file.w.rate;
    NSMutableArray *ps = [NSMutableArray array], *lv = [NSMutableArray array];
    for (size_t i = 0; i < doc->file.items.size(); ++i)
    {
        auto& it = doc->file.items[i];
        [ps addObject: it.isObject ? [self pos: it at: t] : @0];
        [lv addObject: @(p.playing() ? std::round (std::min (4.0f, p.level (i)) * 10000) / 10000.0 : 0.0)];
    }
    [self js: @"tick" data: @{ @"t": @(t), @"play": @(p.playing()), @"p": ps, @"lv": lv, @"m": @[ @(p.takePeak (0)), @(p.takePeak (1)) ] }];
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
- (void) applyEq { if (doc && doc->player) doc->player->setEq (eqOn ? makeCoeffs (eq, doc->file.w.rate) : flatCoeffs()); }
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
// ecrit d'abord a cote, puis remplace : un export rate n'abime jamais un fichier existant
static BOOL replaceWith (NSURL* tmp, NSURL* to)
{
    NSFileManager* fm = NSFileManager.defaultManager;
    const BOOL ok = [fm fileExistsAtPath: to.path] ? [fm replaceItemAtURL: to withItemAtURL: tmp backupItemName: nil options: 0 resultingItemURL: nil error: nil] : [fm moveItemAtURL: tmp toURL: to error: nil];
    if (! ok) [fm removeItemAtURL: tmp error: nil];
    return ok;
}
static NSURL* tempFor (NSURL* to) { return [to.URLByDeletingLastPathComponent URLByAppendingPathComponent: [NSString stringWithFormat: @".sawtch-%@.tmp", NSUUID.UUID.UUIDString]]; }
- (BOOL) licensed { if (installedLicence()) return YES; [self error: @"licence"]; return NO; }

- (void) exportBinaural
{
    if (! doc || busy || ! [self licensed]) return;
    NSString* n = [doc->url.lastPathComponent.stringByDeletingPathExtension stringByAppendingString: @"_binaural.wav"];
    [self save: n in: doc->url.URLByDeletingLastPathComponent then: ^(NSURL* to) { [self exportTo: to]; }];
}
- (void) exportTo: (NSURL*) to
{
    if (! doc || busy) return;
    if ([to.URLByResolvingSymlinksInPath isEqual: doc->url.URLByResolvingSymlinksInPath]) { [self error: @"same"]; return; }
    busy = YES; auto d = doc; auto g = gains; const BOOL useEq = eqOn, nat = tone; const EqPreset preset = eq;
    auto stop = cancel = std::make_shared<std::atomic<bool>> (false);
    [self js: @"job" data: @{ @"k": @"exp", @"p": @0 }];
    dispatch_async (dispatch_get_global_queue (QOS_CLASS_USER_INITIATED, 0), ^{
        NSString* err = nil; double peak = 0;
        NSURL* tmp = tempFor (to);
        @autoreleasepool
        {
            adm::File f; std::vector<float> L, R;
            if (f.open (d->url.fileSystemRepresentation) != adm::File::Result::Ok || f.items.size() != g.size()) err = @"unreadable";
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
        dispatch_async (dispatch_get_main_queue(), ^{ [self finish: @"exp" file: to error: err gain: peak > 0 ? -1.0 - 20 * std::log10 (peak) : 0]; });
    });
}
- (void) finish: (NSString*) k file: (NSURL*) to error: (NSString*) err gain: (double) g
{
    busy = NO; cancel.reset();
    [self js: @"done" data: @{ @"k": k, @"file": to.lastPathComponent, @"err": err ?: @"", @"gain": @(g) }];
    if (! err) lastFile = to;
}
NSURL* lastFile = nil;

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
    adm::Player* p = doc ? doc->player.get() : nullptr;
    if ([c isEqualToString: @"ready"])
    {
        ready = YES;
        [self js: @"init" data: @{ @"lang": self.lang, @"ver": [NSBundle.mainBundle objectForInfoDictionaryKey: @"CFBundleShortVersionString"] ?: @"", @"lic": installedLicence() ?: @"", @"vol": @(volume), @"tone": @(tone) }];
        [self sendHeadphones]; [self sendDoc];
        if (pending) { NSURL* f = pending; pending = nil; [self openURL: f]; }
#ifdef SAWTCH_DEV
        [self devRun];
#endif
    }
    else if ([c isEqualToString: @"open"]) [self openPanel];
    else if ([c isEqualToString: @"play"] && p)
    {
        if (num > 0.5 && ! doc->out.start()) { [self error: @"device"]; return; }
        p->setPlaying (num > 0.5); idle = 0;
    }
    else if ([c isEqualToString: @"seek"] && p) p->seek ((std::uint64_t) (std::max (0.0, num) * doc->file.w.rate));
    else if ([c isEqualToString: @"vol"]) { volume = (float) std::max (0.0, std::min (2.0, num)); if (p) p->setVolume (volume); }
    else if ([c isEqualToString: @"gains"] && p && [v isKindOfClass: NSArray.class] && [v count] == gains.size())
        for (size_t i = 0; i < gains.size(); ++i) { gains[i] = [v[i] isKindOfClass: NSNumber.class] && [v[i] boolValue] ? 1.0f : 0.0f; p->setGain (i, gains[i]); }
    else if ([c isEqualToString: @"hp"] && [v isKindOfClass: NSString.class]) { [NSUserDefaults.standardUserDefaults setObject: v forKey: @"headphones"]; [self loadHp: v]; }
    else if ([c isEqualToString: @"tone"]) { tone = num > 0.5; [NSUserDefaults.standardUserDefaults setBool: tone forKey: @"tone"]; if (p) p->setHrtf (tone ? &doc->natural : &doc->hrtf); }
    else if ([c isEqualToString: @"hpImport"]) [self importHp];
    else if ([c isEqualToString: @"export"]) [self exportBinaural];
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
    else if ([c isEqualToString: @"export"]) { [self exportTo: [NSURL fileURLWithPath: a]]; next (0); }
    else if ([c isEqualToString: @"convert"]) { [self convertTo: [NSURL fileURLWithPath: a] surround: 6]; next (0); }
    else if ([c isEqualToString: @"js"]) [web evaluateJavaScript: a completionHandler: ^(id r, NSError* e) { fprintf (stdout, "js> %s\n", (e ? e.description : [r description] ?: @"nil").UTF8String); fflush (stdout); next (0.05); }];
    else if ([c isEqualToString: @"stat"]) { fprintf (stdout, "pos %.3f playing %d underruns %d\n", (double) doc->player->position() / doc->file.w.rate, doc->player->playing(), doc->player->underruns()); fflush (stdout); next (0); }
    else if ([c isEqualToString: @"shot"]) [web takeSnapshotWithConfiguration: nil completionHandler: ^(NSImage* im, NSError*) {
        NSBitmapImageRep* b = [NSBitmapImageRep imageRepWithData: im.TIFFRepresentation]; [[b representationUsingType: NSBitmapImageFileTypePNG properties: @{}] writeToFile: a atomically: YES]; next (0.05); }];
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
