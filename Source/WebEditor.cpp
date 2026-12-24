#include "WebEditor.h"

#ifdef SAWTCH_HAS_WEBUI

#include <UIData.h>
#include "HeadphoneEQ.h"
#include "License.h"
#include "PannerCore.h"
#include <cstring>

namespace
{
const char* const kSliderIds[] = { "azimuth", "elevation", "distance", "roomMix", "width", "length", "height", "absorption", "hpIndex",
                                   "bedAzimuth", "bedElevation", "bedDistance", "bedRoomMix", "masterRoom", "lfeSend" };
const char* const kToggleIds[] = { "bypass", "correction", "bedMode", "speakers", "roomOnly", "roomCentre", "roomCeiling" };
const char* const kComboIds[] = { "outputMode", "monitorMode", "crossfeed" };

juce::File presetDir (const juce::String& role)
{
    return juce::File::getSpecialLocation (juce::File::userApplicationDataDirectory)
               .getChildFile ("SAWTCH").getChildFile ("presets").getChildFile (role);
}

// objets masques dans la salle 3D de 8D ROOM : gardes quand on ferme et rouvre la fenetre (thread message uniquement).
// Les identifiants changent a chaque ouverture du projet : rien a enregistrer sur le disque.
juce::String& hiddenObjects()
{
    static juce::String ids;
    return ids;
}

// langue de l'interface : la meme pour tous les plugins SAWTCH, gardee d'une fois sur l'autre
juce::File langFile()
{
    return juce::File::getSpecialLocation (juce::File::userApplicationDataDirectory).getChildFile ("SAWTCH").getChildFile ("language.txt");
}

juce::String cleanName (const juce::String& n)
{
    return juce::File::createLegalFileName (n.trim()).substring (0, 40);
}
}

SawtchWebEditor::SawtchWebEditor (juce::AudioProcessor& p, juce::AudioProcessorValueTreeState& state,
                                  const juce::String& role, Tick onTick, sawtchui::WindowSize& windowSize, int width, int height)
    : juce::AudioProcessorEditor (p), tick (std::move (onTick)), size (windowSize)
{
    for (auto* id : kSliderIds) sliderRelays.push_back (std::make_unique<juce::WebSliderRelay> (juce::String (id)));
    for (auto* id : kToggleIds) toggleRelays.push_back (std::make_unique<juce::WebToggleButtonRelay> (juce::String (id)));
    for (auto* id : kComboIds) comboRelays.push_back (std::make_unique<juce::WebComboBoxRelay> (juce::String (id)));

    bool* const introShown = &introOnce->shown[role == "master" ? 1 : 0];
    auto options = juce::WebBrowserComponent::Options {}
                       .withNativeIntegrationEnabled()
                       .withInitialisationData ("role", role)
                       .withInitialisationData ("version", juce::String (JucePlugin_VersionString))
                       .withInitialisationData ("lang", langFile().loadFileAsString().trim().substring (0, 2))
                       .withInitialisationData ("intro", *introShown ? "0" : "1")
                       .withResourceProvider ([this] (const juce::String& url) { return getResource (url); },
                                              std::optional<juce::String> (juce::String ("*")))  // ACAO: needed for import() of juce/index.js in WKWebView
        .withNativeFunction ("introShown", [introShown] (const juce::Array<juce::var>&, juce::WebBrowserComponent::NativeFunctionCompletion done)
        {
            *introShown = true;   // appele quand l'ouverture commence vraiment
            done (juce::var (true));
        })
        .withNativeFunction ("licenseStatus", [] (const juce::Array<juce::var>&, juce::WebBrowserComponent::NativeFunctionCompletion done)
        {
            auto& lic = sawtchlic::License::get();
            lic.reloadIfInvalid();
            done (juce::var (lic.isValid() ? ("1|" + lic.email()) : juce::String ("0|")));
        })
        .withNativeFunction ("licenseActivate", [] (const juce::Array<juce::var>& args, juce::WebBrowserComponent::NativeFunctionCompletion done)
        {
            juce::String msg;
            const bool ok = sawtchlic::License::get().activate (args.isEmpty() ? juce::String() : args[0].toString(), msg);
            done (juce::var ((ok ? "ok|" : "err|") + msg));
        })
        .withNativeFunction ("hiddenGet", [] (const juce::Array<juce::var>&, juce::WebBrowserComponent::NativeFunctionCompletion done)
        {
            done (juce::var (hiddenObjects()));
        })
        .withNativeFunction ("hiddenSet", [] (const juce::Array<juce::var>& args, juce::WebBrowserComponent::NativeFunctionCompletion done)
        {
            hiddenObjects() = args.isEmpty() ? juce::String() : args[0].toString();
            done (juce::var (true));
        })
        .withNativeFunction ("langSet", [] (const juce::Array<juce::var>& args, juce::WebBrowserComponent::NativeFunctionCompletion done)
        {
            const auto lang = args.isEmpty() ? juce::String() : args[0].toString();
            const bool known = lang == "en" || lang == "fr" || lang == "ar";
            langFile().getParentDirectory().createDirectory();
            done (juce::var (known && langFile().replaceWithText (lang)));
        })
        .withNativeFunction ("hpImport", [this] (const juce::Array<juce::var>&, juce::WebBrowserComponent::NativeFunctionCompletion done)
        {
            importHeadphones (std::move (done));
        })
        .withNativeFunction ("presetList", [role] (const juce::Array<juce::var>&, juce::WebBrowserComponent::NativeFunctionCompletion done)
        {
            juce::Array<juce::var> names;
            auto files = presetDir (role).findChildFiles (juce::File::findFiles, false, "*.xml");
            files.sort();
            for (auto& f : files) names.add (f.getFileNameWithoutExtension());
            done (juce::var (names));
        })
        .withNativeFunction ("presetSave", [role, &state] (const juce::Array<juce::var>& args, juce::WebBrowserComponent::NativeFunctionCompletion done)
        {
            const auto name = args.isEmpty() ? juce::String() : cleanName (args[0].toString());
            if (name.isEmpty()) { done (juce::var ("err|")); return; }
            auto dir = presetDir (role);
            dir.createDirectory();
            const auto file = dir.getChildFile (name + ".xml");
            const bool replace = args.size() > 1 && (bool) args[1];
            if (file.existsAsFile() && ! replace) { done (juce::var ("exists|" + name)); return; }
            auto xml = state.copyState().createXml();
            done (juce::var ((xml != nullptr && xml->writeTo (file) ? "ok|" : "err|") + name));
        })
        .withNativeFunction ("distUpdate", [&state] (const juce::Array<juce::var>&, juce::WebBrowserComponent::NativeFunctionCompletion done)
        {
            state.state.setProperty ("bedLaw", 1, nullptr);   // Ls/Rs d'un 5.1 a 110 deg sur un bus 7.1.x
            state.state.setProperty ("distLaw", sawtch::DistanceLaw::kLatest, nullptr);   // projet d'avant : l'utilisateur choisit le nouveau niveau de distance
            done (juce::var (true));
        })
        .withNativeFunction ("toneSet", [&state] (const juce::Array<juce::var>& args, juce::WebBrowserComponent::NativeFunctionCompletion done)
        {
            state.state.setProperty ("tone", ! args.isEmpty() && (bool) args[0] ? 1 : 0, nullptr);   // timbre au casque : 1 naturel, 0 HRTF d'origine
            done (juce::var (true));
        })
        .withNativeFunction ("presetLoad", [role, &state] (const juce::Array<juce::var>& args, juce::WebBrowserComponent::NativeFunctionCompletion done)
        {
            const auto name = args.isEmpty() ? juce::String() : cleanName (args[0].toString());
            auto xml = juce::parseXML (presetDir (role).getChildFile (name + ".xml"));
            if (name.isEmpty() || xml == nullptr) { done (juce::var (false)); return; }
            for (auto* e : xml->getChildIterator())
            {
                if (! e->hasTagName ("PARAM")) continue;
                const auto id = e->getStringAttribute ("id");
                if (id == "bypass" || id == "hpIndex" || id == "correction" || id == "speakers") continue;   // reglages d'ecoute, pas de la scene
                if (auto* prm = state.getParameter (id))
                    prm->setValueNotifyingHost (prm->convertTo0to1 ((float) e->getDoubleAttribute ("value")));
            }
            done (juce::var (true));
        });

    for (auto& r : sliderRelays) options = std::move (options).withOptionsFrom (*r);
    for (auto& r : toggleRelays) options = std::move (options).withOptionsFrom (*r);
    for (auto& r : comboRelays) options = std::move (options).withOptionsFrom (*r);

    web = std::make_unique<juce::WebBrowserComponent> (options);

    // on ne relie que les parametres qui existent dans ce plugin (le Panner n'a pas "correction", etc.)
    for (size_t i = 0; i < sliderRelays.size(); ++i)
        if (auto* prm = state.getParameter (kSliderIds[i]))
            sliderAtt.push_back (std::make_unique<juce::WebSliderParameterAttachment> (*prm, *sliderRelays[i], nullptr));
    for (size_t i = 0; i < toggleRelays.size(); ++i)
        if (auto* prm = state.getParameter (kToggleIds[i]))
            toggleAtt.push_back (std::make_unique<juce::WebToggleButtonParameterAttachment> (*prm, *toggleRelays[i], nullptr));
    for (size_t i = 0; i < comboRelays.size(); ++i)
        if (auto* prm = state.getParameter (kComboIds[i]))
            comboAtt.push_back (std::make_unique<juce::WebComboBoxParameterAttachment> (*prm, *comboRelays[i], nullptr));

    addAndMakeVisible (*web);
    web->goToURL (juce::WebBrowserComponent::getResourceProviderRoot());

    setResizable (true, true);
    const juce::Rectangle<int> lim = role == "panner" ? juce::Rectangle<int> (340, 560, 300, 540)     // mini, puis marge jusqu'au maxi
                                                      : juce::Rectangle<int> (1000, 640, 700, 460);   // plus petit : la salle 3D disparait
    setResizeLimits (lim.getX(), lim.getY(), lim.getRight(), lim.getBottom());
    const int w = size.w.load(), h = size.h.load();
    setSize (juce::jlimit (lim.getX(), lim.getRight(), w > 0 ? w : width), juce::jlimit (lim.getY(), lim.getBottom(), h > 0 ? h : height));
    ready = true;
    startTimerHz (30);
}

SawtchWebEditor::~SawtchWebEditor()
{
    stopTimer();
}

void SawtchWebEditor::resized()
{
    if (web != nullptr)
        web->setBounds (getLocalBounds());
    if (ready)
    {
        size.w.store (getWidth());
        size.h.store (getHeight());
    }
}

// choisit un ou plusieurs fichiers AutoEq et les copie dans le dossier des casques ; 8D ROOM les voit ensuite (~1 s)
void SawtchWebEditor::importHeadphones (juce::WebBrowserComponent::NativeFunctionCompletion done)
{
    chooser = std::make_unique<juce::FileChooser> ("AutoEq ParametricEQ (.txt)", juce::File(), "*.txt");
    chooser->launchAsync (juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles
                              | juce::FileBrowserComponent::canSelectMultipleItems,
                          [done] (const juce::FileChooser& fc)
    {
        const auto files = fc.getResults();
        if (files.isEmpty()) { done (juce::var ("cancel")); return; }
        const auto dir = juce::File::getSpecialLocation (juce::File::userApplicationDataDirectory).getChildFile ("SAWTCH").getChildFile ("headphones");
        dir.createDirectory();
        juce::String last;
        for (const auto& f : files)
        {
            sawtch::EqPreset p;
            if (f.getSize() > 65536 || ! sawtch::parseAutoEq (f.loadFileAsString().toStdString(), p) || p.filters.empty()) continue;
            const auto target = dir.getChildFile (f.getFileName());
            if (target == f || f.copyFileTo (target))
                last = f.getFileNameWithoutExtension().replace (" ParametricEQ", "");
        }
        done (juce::var (last.isEmpty() ? juce::String ("bad") : "ok|" + last));
    });
}

void SawtchWebEditor::timerCallback()
{
    if (tick && web != nullptr)
        tick (*web);
}

std::optional<juce::WebBrowserComponent::Resource> SawtchWebEditor::getResource (const juce::String& url)
{
    const auto path = (url == "/" || url.isEmpty()) ? juce::String ("index.html") : url.fromFirstOccurrenceOf ("/", false, false);

    const char* data = nullptr;
    int size = 0;
    const char* mime = "text/plain";

    if (path == "index.html")
    {
        data = UIData::index_html;
        size = UIData::index_htmlSize;
        mime = "text/html";
    }
    else if (path == "juce/index.js")
    {
        data = UIData::index_js;
        size = UIData::index_jsSize;
        mime = "text/javascript";
    }
    else if (path == "juce/check_native_interop.js")
    {
        data = UIData::check_native_interop_js;
        size = UIData::check_native_interop_jsSize;
        mime = "text/javascript";
    }
    else
        return std::nullopt;

    std::vector<std::byte> bytes ((size_t) size);
    std::memcpy (bytes.data(), data, (size_t) size);
    return juce::WebBrowserComponent::Resource { std::move (bytes), juce::String (mime) };
}

#endif
