// Outil en ligne de commande de StereoToAdm.h (stereo 48 kHz -> ADM bed 7.1.2).
#include <cstdio>
#include <cstdlib>

#include "StereoToAdm.h"

using namespace sawtch::stereoadm;

int main (int argc, char** argv)
{
    std::vector<const char*> files; Options o;
    for (int i = 1; i < argc; ++i)
    {
        const std::string a = argv[i];
        if (a == "--keep-level") { o.keepLevel = true; continue; }
        if (a.rfind ("--", 0) != 0) { files.push_back (argv[i]); continue; }
        char* end = nullptr; const double v = i + 1 < argc ? std::strtod (argv[++i], &end) : 0;
        const bool num = end && *end == 0 && end != argv[i] && std::isfinite (v), unit = num && v >= 0 && v <= 1;
        if (a == "--amount" && unit) o.amount = (float) v; else if (a == "--centre" && unit) o.centre = (float) v;
        else if (a == "--lfe" && unit) o.lfe = (float) v; else if (a == "--surround" && num && v >= -24 && v <= 12) o.surround = v; else if (a == "--lufs" && num && v < 0) o.lufs = v;
        else { std::fprintf (stderr, "option inconnue ou valeur invalide : %s\n", a.c_str()); return 1; }
    }
    if (files.size() != 2)
    {
        std::puts ("stereo_to_adm in.wav out.wav [--amount 0..1] [--surround 6 (dB)] [--centre 1] [--lfe 0..1] [--lufs -18] [--keep-level]");
        return 1;
    }
    std::vector<float> L, R; std::string err;
    if (! readStereo (files[0], L, R, err)) { std::fprintf (stderr, "erreur : %s\n", err.c_str()); return 1; }
    Report rep;
    if (! convert (L, R, files[1], o, rep)) { std::fprintf (stderr, "erreur : %s\n", rep.err.c_str()); return 1; }
    std::printf ("stereo : %.2f s, %.1f LUFS  ->  ADM bed 7.1.2 : %.1f LUFS (repli 5.1), crete %.1f dBFS, gain %.1f dB\n", rep.seconds, rep.lufsIn, rep.lufsOut, rep.peakDb, rep.gainDb);
    for (int c = 0; c < NCH; ++c) std::printf ("  %-7s %6.1f dB\n", SPK[c].label, rep.chDb[c]);
    std::printf ("ecrit : %s\n", files[1]);
    return 0;
}
