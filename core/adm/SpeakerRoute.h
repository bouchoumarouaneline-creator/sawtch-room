// Sortie de la carte son pour chaque haut-parleur, avec n'importe quelle carte :
// d'apres les noms qu'elle donne, dans l'ordre WAV si elle n'en donne pas, et le choix de l'utilisateur passe avant tout.
#pragma once
#include <map>
#include <string>
#include <vector>

#include "AdmSpeakers.h"

namespace sawtch
{
namespace adm
{
struct SpeakerRoute
{
    enum class How { names, order, manual };
    std::vector<int> out;   // 1 = premiere sortie, 0 = aucune
    int named = 0;          // haut-parleurs trouves par leur nom
    How how = How::names;
};

// "Left Surround", "LEFT-SURROUND" et "left_surround" : le meme nom
inline std::string plainName (const std::string& s)
{
    std::string r;
    for (const char c : s)
        if (c >= 'A' && c <= 'Z') r += (char) (c - 'A' + 'a');
        else if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')) r += c;
    return r;
}

// du plus precis au plus vague : le premier trouve gagne
inline const std::vector<std::string>& speakerNames (const std::string& speaker)
{
    static const std::map<std::string, std::vector<std::string>> t = {
        { "L",   { "l", "left", "frontleft", "leftfront", "fl" } },
        { "R",   { "r", "right", "frontright", "rightfront", "fr" } },
        { "C",   { "c", "center", "centre", "frontcenter", "centerfront", "fc" } },
        { "LFE", { "lfe", "sub", "subwoofer", "lfe1", "sw" } },
        { "Ls",  { "ls", "leftsurround", "surroundleft", "sl", "lss", "leftsidesurround", "sideleft", "leftside", "lrs" } },
        { "Rs",  { "rs", "rightsurround", "surroundright", "sr", "rss", "rightsidesurround", "sideright", "rightside", "rrs" } },
        { "Lss", { "lss", "leftsidesurround", "sidesurroundleft", "sideleft", "leftside", "lsd", "ls", "leftsurround", "surroundleft", "sl" } },
        { "Rss", { "rss", "rightsidesurround", "sidesurroundright", "sideright", "rightside", "rsd", "rs", "rightsurround", "surroundright", "sr" } },
        { "Lrs", { "lrs", "leftrearsurround", "rearsurroundleft", "rearleft", "leftrear", "lsr", "lb", "leftback", "backleft", "bl" } },
        { "Rrs", { "rrs", "rightrearsurround", "rearsurroundright", "rearright", "rightrear", "rsr", "rb", "rightback", "backright", "br" } },
        { "Lts", { "lts", "ltm", "tml", "tsl", "lefttopside", "topsideleft", "lefttopmiddle", "topmiddleleft", "topleft", "lefttop" } },
        { "Rts", { "rts", "rtm", "tmr", "tsr", "righttopside", "topsideright", "righttopmiddle", "topmiddleright", "topright", "righttop" } },
        { "Ltf", { "ltf", "tfl", "lefttopfront", "topfrontleft" } },
        { "Rtf", { "rtf", "tfr", "righttopfront", "topfrontright" } },
        { "Ltr", { "ltr", "tbl", "trl", "lefttoprear", "toprearleft", "topbackleft" } },
        { "Rtr", { "rtr", "tbr", "trr", "righttoprear", "toprearright", "topbackright" } } };
    static const std::vector<std::string> none;
    const auto i = t.find (speaker);
    return i == t.end() ? none : i->second;
}

// Un haut-parleur que la carte ne nomme pas reste sans sortie : on ne devine pas. choice : haut-parleur -> sortie, choisi a la main.
inline SpeakerRoute speakerRoute (const Layout& l, const std::vector<std::string>& names, const std::map<std::string, int>& choice = {})
{
    SpeakerRoute r; r.out.assign ((size_t) l.channels, 0);
    std::vector<std::string> plain; for (auto& n : names) plain.push_back (plainName (n));
    const int count = (int) names.size();

    for (int c = 0; c < l.channels; ++c)
        for (auto& k : speakerNames (l.names[c]))
        {
            for (int i = 0; i < count && ! r.out[(size_t) c]; ++i) if (plain[(size_t) i] == k) r.out[(size_t) c] = i + 1;
            if (r.out[(size_t) c]) { ++r.named; break; }
        }
    if (r.named < 2)
    {
        r.how = SpeakerRoute::How::order;
        for (int c = 0; c < l.channels; ++c) r.out[(size_t) c] = c < count ? c + 1 : 0;
    }

    std::vector<bool> mine ((size_t) l.channels, false);
    for (int c = 0; c < l.channels; ++c)
    {
        const auto i = choice.find (l.names[c]);
        if (i != choice.end() && i->second >= 0 && i->second <= count) { r.out[(size_t) c] = i->second; mine[(size_t) c] = true; r.how = SpeakerRoute::How::manual; }
    }
    // une sortie, un seul haut-parleur : celui choisi a la main la garde
    for (int c = 0; c < l.channels; ++c)
        for (int k = 0; k < l.channels && ! mine[(size_t) c]; ++k)
            if (mine[(size_t) k] && r.out[(size_t) k] == r.out[(size_t) c]) { r.out[(size_t) c] = 0; break; }
    return r;
}
}  // namespace adm
}  // namespace sawtch
