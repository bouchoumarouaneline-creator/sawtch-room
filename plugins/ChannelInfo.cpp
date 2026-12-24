#include "ChannelInfo.h"

JUCE_BEGIN_IGNORE_WARNINGS_GCC_LIKE ("-Wnon-virtual-dtor", "-Wextra-semi", "-Wold-style-cast", "-Wsign-conversion", "-Wzero-as-null-pointer-constant", "-Wpragma-pack", "-Wunused-parameter", "-Wfour-char-constants")
JUCE_BEGIN_IGNORE_WARNINGS_MSVC (4100 4200 4702 6387)
#include <pluginterfaces/base/funknown.h>
#include <pluginterfaces/vst/ivstattributes.h>
#include <pluginterfaces/vst/ivstchannelcontextinfo.h>
JUCE_END_IGNORE_WARNINGS_MSVC
JUCE_END_IGNORE_WARNINGS_GCC_LIKE

namespace sawtchui
{
namespace cc = Steinberg::Vst::ChannelContext;

class ChannelListener::Com final : public cc::IInfoListener
{
public:
    explicit Com (std::function<void (const ChannelInfo&)> cb) : callback (std::move (cb)) {}
    virtual ~Com() = default;

    void detach()
    {
        const juce::ScopedLock sl (lock);
        callback = nullptr;
    }

    Steinberg::tresult PLUGIN_API setChannelContextInfos (Steinberg::Vst::IAttributeList* list) override
    {
        const juce::ScopedLock sl (lock);
        if (list == nullptr || callback == nullptr) return Steinberg::kResultOk;
        // seules les cles presentes changent : le DAW peut n'envoyer qu'une partie de la fiche
        const auto text = [list] (const char* key, juce::String& dest)
        {
            Steinberg::Vst::String128 s = {};
            if (list->getString (key, s, sizeof (s)) != Steinberg::kResultTrue) return;
            s[127] = 0;
            dest = juce::String (juce::CharPointer_UTF16 (reinterpret_cast<const juce::CharPointer_UTF16::CharType*> (s)));
        };
        const auto number = [list] (const char* key, Steinberg::int64& dest) { return list->getInt (key, dest) == Steinberg::kResultTrue; };
        Steinberg::int64 v = 0;
        text (cc::kChannelNameKey, info.name);
        text (cc::kChannelUIDKey, info.uid);
        if (number (cc::kChannelColorKey, v))
            info.colour = juce::Colour (cc::GetRed ((cc::ColorSpec) v), cc::GetGreen ((cc::ColorSpec) v), cc::GetBlue ((cc::ColorSpec) v), cc::GetAlpha ((cc::ColorSpec) v)).getARGB();
        if (number (cc::kChannelIndexKey, v)) info.index = (int) juce::jlimit ((Steinberg::int64) 0, (Steinberg::int64) 100000, v);
        if (number (cc::kChannelIndexNamespaceOrderKey, v)) info.group = (int) juce::jlimit ((Steinberg::int64) 0, (Steinberg::int64) 100, v);
        if (number (cc::kChannelPluginLocationKey, v)) info.place = v >= 0 && v <= 2 ? (int) v : (int) ChannelInfo::unknown;
        callback (info);
        return Steinberg::kResultOk;
    }

    Steinberg::tresult PLUGIN_API queryInterface (const Steinberg::TUID iid, void** obj) override
    {
        if (obj == nullptr) return Steinberg::kInvalidArgument;
        *obj = nullptr;
        if (! accepts (iid) && ! same (iid, unknownId)) return Steinberg::kNoInterface;
        addRef();
        *obj = static_cast<cc::IInfoListener*> (this);
        return Steinberg::kResultOk;
    }

    static bool accepts (const Steinberg::TUID iid) { return same (iid, listenerId); }

    Steinberg::uint32 PLUGIN_API addRef() override { return (Steinberg::uint32) ++refs; }
    Steinberg::uint32 PLUGIN_API release() override
    {
        const int left = --refs;
        if (left == 0) delete this;
        return (Steinberg::uint32) left;
    }

private:
    // copies locales des identifiants : ceux du SDK ne sont definis que dans la partie VST3 du plugin, pas dans l'AU
    static constexpr Steinberg::TUID listenerId = INLINE_UID (0x0F194781, 0x8D984ADA, 0xBBA0C1EF, 0xC011D8D0);
    static constexpr Steinberg::TUID unknownId = INLINE_UID (0x00000000, 0x00000000, 0xC0000000, 0x00000046);
    static bool same (const Steinberg::TUID a, const Steinberg::TUID b) { return std::memcmp (a, b, sizeof (Steinberg::TUID)) == 0; }

    std::atomic<int> refs { 1 };
    juce::CriticalSection lock;
    std::function<void (const ChannelInfo&)> callback;
    ChannelInfo info;
};

ChannelListener::ChannelListener (std::function<void (const ChannelInfo&)> cb) : com (new Com (std::move (cb))) {}

ChannelListener::~ChannelListener()
{
    com->detach();
    com->release();
}

int32_t ChannelListener::queryIEditController (const Steinberg::TUID iid, void** obj)
{
    if (Com::accepts (iid)) return com->queryInterface (iid, obj);
    *obj = nullptr;
    return Steinberg::kNoInterface;
}

}  // namespace sawtchui
