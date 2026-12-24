// SAWTCH PANNER - envoi vers le canal LFE (C++17 pur, sans JUCE)
//   somme mono des canaux (hors LFE) -> passe-bas 120 Hz, 24 dB/octave (Linkwitz-Riley) -> gain 0..1.
//   Le son d'origine n'est pas touche ; a gain 0, rien n'est calcule.
#pragma once

#include <cmath>

namespace sawtch
{

class LfeSend
{
public:
    static constexpr double kCutoff = 120.0;

    void prepare (double sampleRate)
    {
        const double w = 6.283185307179586 * kCutoff / sampleRate, c = std::cos (w), alpha = std::sin (w) * 0.7071067811865476;   // Q = 0.7071, deux fois
        const double a0 = 1.0 + alpha;
        b0 = (1.0 - c) * 0.5 / a0;
        a1 = -2.0 * c / a0;
        a2 = (1.0 - alpha) / a0;
        reset();
    }

    void reset() { for (auto& s : st) s = {}; }

    // in[canal][i] ; skip = canal LFE d'entree (-1 : aucun). Mono : tel quel ; sinon la moitie de la somme,
    // pour qu'un kick identique a gauche et a droite sorte au meme niveau que sur chaque canal.
    void process (const float* const* in, int channels, int skip, float* out, int n)
    {
        const double g = channels > 1 ? 0.5 : 1.0;
        for (int i = 0; i < n; ++i)
        {
            double x = 0.0;
            for (int c = 0; c < channels; ++c)
                if (c != skip) x += in[c][i];
            x *= g;
            for (auto& s : st)
            {
                const double y = b0 * x + s.z1;
                s.z1 = 2.0 * b0 * x - a1 * y + s.z2;
                s.z2 = b0 * x - a2 * y;
                x = y;
            }
            out[i] = (float) x;
        }
    }

private:
    struct State { double z1 = 0.0, z2 = 0.0; } st[2];
    double b0 = 0.0, a1 = 0.0, a2 = 0.0;
};

}  // namespace sawtch
