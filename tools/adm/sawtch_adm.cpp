// SAWTCH ADM RENDERER (offline) : ADM BWF (master Atmos / export Nuendo) -> stereo binaural WAV.
// Meme moteur que SAWTCH PANNER / 8D ROOM (HRTF + salle + correction casque).
//
//   ./sawtch_adm in.wav out.wav [--hrtf file.bin] [--room 0.35] [--dist 2.5] [--eq ParametricEQ.txt]
//                [--peak -1] [--tail 2] [--info] [--format binaural|stereo|5.1|7.1|7.1.2|7.1.4]
#include "AdmSpeakers.h"

using namespace sawtch;

int main (int argc, char** argv)
{
    std::string in, out, hrtfPath = "hrtf_sadie_d2_48k.bin", eqPath, format = "binaural";
    float peakDb = 1000.0f, roomMix = 0.0f, tone = 1.0f, dist = 2.5f, tailSec = 2.0f; bool info = false;
    // salle a 0 par defaut : le mix ADM contient deja la sienne ; --room pour en ajouter
    for (int i = 1; i < argc; ++i)
    {
        const std::string a = argv[i];
        if (a == "--hrtf" && i + 1 < argc) hrtfPath = argv[++i];
        else if (a == "--peak" && i + 1 < argc) peakDb = (float) std::atof (argv[++i]);
        else if (a == "--room" && i + 1 < argc) roomMix = (float) std::atof (argv[++i]);
        else if (a == "--tone" && i + 1 < argc) tone = std::max (0.0f, std::min (1.0f, (float) std::atof (argv[++i])));
        else if (a == "--dry") roomMix = 0.0f;
        else if (a == "--dist" && i + 1 < argc) dist = (float) std::atof (argv[++i]);
        else if (a == "--tail" && i + 1 < argc) tailSec = (float) std::atof (argv[++i]);
        else if (a == "--eq" && i + 1 < argc) eqPath = argv[++i];
        else if (a == "--format" && i + 1 < argc) format = argv[++i];
        else if (a == "--info") info = true;
        else if (in.empty()) in = a;
        else out = a;
    }
    if (in.empty() || (out.empty() && ! info))
    {
        std::printf ("SAWTCH ADM RENDERER\nusage: sawtch_adm in.wav out.wav [--hrtf file.bin] [--room 0.35] [--dist 2.5]\n"
                     "                  [--tone 1] [--eq ParametricEQ.txt] [--peak -1] [--tail 2] [--info]\n"
                     "                  [--format binaural|stereo|5.1|7.1|7.1.2|7.1.4]\n");
        return 1;
    }

    adm::File f;
    switch (f.open (in))
    {
        case adm::File::Result::Unreadable: std::printf ("fichier WAV/BW64 illisible\n"); return 1;
        case adm::File::Result::NoAdm:      std::printf ("pas de metadonnees ADM (axml/chna) dans ce fichier\n"); return 1;
        case adm::File::Result::BadFormat:  std::printf ("format non gere (PCM 16/24/32 bits ou float32)\n"); return 1;
        case adm::File::Result::Ok: break;
    }
    const auto& w = f.w;
    int nObj = 0, nBed = 0, nLfe = 0;
    for (auto& t : f.items) { if (t.isObject) ++nObj; else if (t.lfe) ++nLfe; else ++nBed; }
    std::printf ("ADM : %d canaux, %u Hz, %d bits, %.2f s | %d objets, %d canaux de bed, %d LFE\n", w.channels, w.rate, w.bits, (double) f.frames / w.rate, nObj, nBed, nLfe);
    if (info) { for (auto& t : f.items) std::printf ("  piste %2d  %-12s %-6s blocs %zu\n", t.index + 1, t.name.c_str(), t.isObject ? "objet" : "bed", t.chan->blocks.size()); return 0; }

    if (format != "binaural")   // haut-parleurs : ni HRTF, ni correction casque
    {
        const adm::Layout* l = adm::layoutFor (format);
        if (! l) { std::printf ("format inconnu : %s\n", format.c_str()); return 1; }
        double down = 0; const auto res = adm::mixdown (f, *l, {}, out.c_str(), down, [] (double p) { std::printf ("\r%5.1f %%", 100.0 * p); std::fflush (stdout); return true; });
        if (res != adm::MixResult::Ok) { std::printf ("\n%s\n", res == adm::MixResult::Silent ? "tout est silencieux" : "impossible d'ecrire"); return 1; }
        std::printf ("\r100.0 %%\necrit : %s (%s, gain %.2f dB)\ncanaux :", out.c_str(), l->id, down);
        for (int c = 0; c < l->channels; ++c) std::printf (" %s", l->names[c]);
        std::printf ("\n"); return 0;
    }

    std::ifstream hf (hrtfPath, std::ios::binary);
    if (! hf)   // cherche a cote du programme
    {
        std::string dir = argv[0]; const auto sl = dir.find_last_of ("/\\");
        dir = sl == std::string::npos ? std::string (".") : dir.substr (0, sl);
        for (const char* c : { "/hrtf_sadie_d2_48k.bin", "/../Resources/hrtf_sadie_d2_48k.bin", "/../../Resources/hrtf_sadie_d2_48k.bin" })
        { hf.clear(); hf.open (dir + c, std::ios::binary); if (hf) break; }
    }
    std::vector<char> hb ((std::istreambuf_iterator<char> (hf)), std::istreambuf_iterator<char>());
    HrtfSet base, host;
    if (hb.empty() || ! base.loadFromMemory (hb.data(), hb.size())) { std::printf ("HRTF introuvable : %s (--hrtf)\n", hrtfPath.c_str()); return 1; }
    base = HrtfTone::neutral (base, tone);   // 1 : timbre du mix ; 0 : HRTF d'origine
    host = std::abs ((double) w.rate - (double) base.fs) < 1.0 ? base : tone > 0.0f ? HrtfTone::atRate (base, (double) w.rate) : base.resampledTo ((double) w.rate);
    if (tone > 0.0f) host.pair = StereoCentre::table (host);   // voix, kick, basse du bed : une seule direction

    StereoEq eq; bool useEq = false;
    if (! eqPath.empty())
    {
        std::ifstream ef (eqPath);
        std::string txt ((std::istreambuf_iterator<char> (ef)), std::istreambuf_iterator<char>());
        EqPreset p;
        if (parseAutoEq (txt, p)) { eq.prepare ((double) w.rate); eq.setCoeffs (makeCoeffs (p, (double) w.rate)); useEq = true; std::printf ("correction casque : %zu filtres, preamp %.1f dB\n", p.filters.size(), p.preampDb); }
        else std::printf ("fichier EQ illisible : %s (ignore)\n", eqPath.c_str());
    }

    adm::Renderer r (f, &host, dist, roomMix, (int) std::max (1u, std::min (8u, std::thread::hardware_concurrency())));
    std::vector<float> L, R;
    adm::renderAll (f, r, useEq ? &eq : nullptr, tailSec, L, R, [] (double p) { std::printf ("\r%5.1f %%", 100.0 * p); std::fflush (stdout); return true; });
    std::printf ("\r100.0 %%\n");
    const float peak = adm::peakOf (L, R);
    std::printf ("crete avant limite : %.2f dBFS\n", 20.0f * std::log10 (std::max (peak, 1.0e-9f)));
    if (peakDb >= 100.0f && peak > 1.0f)
    {
        peakDb = -1.0f;   // un WAV 24 bits couperait net au-dessus de 0 dBFS
        std::printf ("plus de 0 dBFS : niveau baisse pour ne pas saturer (--peak pour choisir)\n");
    }
    if (peakDb < 100.0f && peak > 0.0f)
    {
        const float g = std::pow (10.0f, peakDb / 20.0f) / peak;
        for (size_t i = 0; i < L.size(); ++i) { L[i] *= g; R[i] *= g; }
        std::printf ("normalise a %.1f dBFS (gain %.2f dB)\n", peakDb, 20.0f * std::log10 (g));
    }
    if (! adm::writeWav24 (out.c_str(), L, R, w.rate)) { std::printf ("impossible d'ecrire : %s\n", out.c_str()); return 1; }
    std::printf ("ecrit : %s\n", out.c_str());
    return 0;
}
