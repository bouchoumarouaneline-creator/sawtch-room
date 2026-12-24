// SAWTCH - editeur WebView (interface HTML) : macOS uniquement pour l'instant.
// Sur les autres plateformes les plugins utilisent l'editeur generique de JUCE.
#pragma once

#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_gui_extra/juce_gui_extra.h>

#if JUCE_MAC && ! defined (SAWTCH_NO_WEBUI)
 #define SAWTCH_HAS_WEBUI 1

#include <functional>
#include <memory>
#include <optional>
#include <vector>

#include "PluginCommon.h"

class SawtchWebEditor : public juce::AudioProcessorEditor,
                        private juce::Timer
{
public:
    using Tick = std::function<void (juce::WebBrowserComponent&)>;

    // role : "panner" ou "master" (transmis a la page HTML)
    SawtchWebEditor (juce::AudioProcessor& processor, juce::AudioProcessorValueTreeState& state,
                     const juce::String& role, Tick onTick, sawtchui::WindowSize& windowSize, int width, int height);
    ~SawtchWebEditor() override;

    void resized() override;

private:
    void timerCallback() override;
    std::optional<juce::WebBrowserComponent::Resource> getResource (const juce::String& url);

    // l'ordre compte : les relais doivent vivre plus longtemps que le navigateur et les attachements
    std::vector<std::unique_ptr<juce::WebSliderRelay>> sliderRelays;
    std::vector<std::unique_ptr<juce::WebToggleButtonRelay>> toggleRelays;
    std::vector<std::unique_ptr<juce::WebComboBoxRelay>> comboRelays;
    std::unique_ptr<juce::WebBrowserComponent> web;
    std::vector<std::unique_ptr<juce::WebSliderParameterAttachment>> sliderAtt;
    std::vector<std::unique_ptr<juce::WebToggleButtonParameterAttachment>> toggleAtt;
    std::vector<std::unique_ptr<juce::WebComboBoxParameterAttachment>> comboAtt;
    Tick tick;
    sawtchui::WindowSize& size;
    juce::SharedResourcePointer<sawtchui::IntroOnce> introOnce;
    bool ready = false;   // vrai apres la construction : la taille vient alors de l'utilisateur
    std::unique_ptr<juce::FileChooser> chooser;
    void importHeadphones (juce::WebBrowserComponent::NativeFunctionCompletion done);

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (SawtchWebEditor)
};

#endif
