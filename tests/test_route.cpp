// Sorties des haut-parleurs avec des cartes son differentes (core/adm/SpeakerRoute.h)
#include <cstdio>
#include "SpeakerRoute.h"
using namespace sawtch;
using V = std::vector<int>; using N = std::vector<std::string>; using How = adm::SpeakerRoute::How;
static int fails = 0;
static void check (bool ok, const char* t) { std::printf ("  [%s] %s\n", ok ? "ok   " : "ECHEC", t); fails += ! ok; }
int main()
{
    const auto &a = *adm::layoutFor ("5.1"), &b = *adm::layoutFor ("7.1"), &c = *adm::layoutFor ("7.1.2"), &d = *adm::layoutFor ("7.1.4"), &s = *adm::layoutFor ("stereo");
    // ordre du format 7.1 : L R C LFE Lrs Rrs Lss Rss
    const N ua { "L", "R", "C", "LFE", "Lrs", "Rrs", "Lss", "Rss", "LINE 7", "LINE 8" };
    auto r = adm::speakerRoute (b, ua); check (r.out == V { 1, 2, 3, 4, 5, 6, 7, 8 } && r.how == How::names && r.named == 8, "Console SRND : arriere en 5-6, cotes en 7-8");
    const N dolby { "L", "R", "C", "LFE", "Lss", "Rss", "Lrs", "Rrs" };
    r = adm::speakerRoute (b, dolby); check (r.out == V { 1, 2, 3, 4, 7, 8, 5, 6 }, "carte dans l'autre ordre : chaque enceinte suit son nom");
    r = adm::speakerRoute (b, { "Left", "Right", "Left Side Surround", "Right Side Surround", "Center", "Sub", "Left Rear", "Right-Rear" });
    check (r.out == V { 1, 2, 5, 6, 7, 8, 3, 4 } && r.named == 8, "noms longs");
    r = adm::speakerRoute (b, { "L", "R", "C", "LFE", "Ls", "Rs", "Lb", "Rb" }); check (r.out == V { 1, 2, 3, 4, 7, 8, 5, 6 }, "carte 7.1 qui dit Ls Rs Lb Rb");
    r = adm::speakerRoute (a, ua); check (r.out == V { 1, 2, 3, 4, 7, 8 }, "5.1 sur une carte 7.1 : les cotes");
    r = adm::speakerRoute (a, { "L", "R", "C", "LFE", "Ls", "Rs" }); check (r.out == V { 1, 2, 3, 4, 5, 6 }, "carte 5.1");
    r = adm::speakerRoute (b, N (10, "")); check (r.out == V { 1, 2, 3, 4, 5, 6, 7, 8 } && r.how == How::order, "carte sans noms : dans l'ordre");
    r = adm::speakerRoute (d, { "Analog 1", "Analog 2", "Analog 3", "Analog 4", "Analog 5", "Analog 6", "Analog 7", "Analog 8" });
    check (r.out == V { 1, 2, 3, 4, 5, 6, 7, 8, 0, 0, 0, 0 } && r.how == How::order, "carte trop petite : le reste sans sortie");
    r = adm::speakerRoute (c, ua); check (r.out == V { 1, 2, 3, 4, 5, 6, 7, 8, 0, 0 }, "haut-parleur que la carte ne nomme pas : sans sortie, pas devine");
    r = adm::speakerRoute (s, { "", "", "Left", "Right" }); check (r.out == V { 3, 4 }, "stereo sur 3-4");
    r = adm::speakerRoute (c, ua, { { "Lts", 9 }, { "Rts", 10 } }); check (r.out == V { 1, 2, 3, 4, 5, 6, 7, 8, 9, 10 } && r.how == How::manual, "choix a la main ajoute aux noms");
    r = adm::speakerRoute (b, ua, { { "Lss", 8 } }); check (r.out == V { 1, 2, 3, 4, 5, 6, 8, 0 }, "choix a la main : la sortie n'est jamais partagee");
    r = adm::speakerRoute (b, ua, { { "Lss", 8 }, { "Rss", 7 } }); check (r.out == V { 1, 2, 3, 4, 5, 6, 8, 7 }, "deux sorties echangees a la main");
    r = adm::speakerRoute (b, ua, { { "Lss", 40 } }); check (r.out == V { 1, 2, 3, 4, 5, 6, 7, 8 } && r.how == How::names, "choix hors de la carte : ignore");
    r = adm::speakerRoute (b, ua, { { "Rss", 0 } }); check (r.out[7] == 0 && r.how == How::manual, "enceinte coupee a la main");
    r = adm::speakerRoute (b, {}); check (r.out == V (8, 0), "carte sans sortie");
    for (auto* l : { &s, &a, &b, &c, &d }) for (int i = 0; i < l->channels; ++i) if (adm::speakerNames (l->names[i]).empty()) check (false, l->names[i]);
    for (auto* l : { &b, &c, &d }) for (int i = 0; i < l->channels; ++i) for (int k = 0; k < i; ++k) for (auto& x : adm::speakerNames (l->names[i])) for (auto& y : adm::speakerNames (l->names[k])) if (x == y) check (false, x.c_str());
    std::printf (fails ? "\nECHEC (%d)\n" : "\nSORTIES OK\n", fails);
    return fails ? 1 : 0;
}
