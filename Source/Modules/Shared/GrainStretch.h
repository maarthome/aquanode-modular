#pragma once
// (7.0.4) Time and pitch apart, the light way: a source read by two grains that overlap by
// half (Hann windows, which add up to exactly one). Time moves through the source at one rate,
// each grain reads at another - so a sound keeps its length at another pitch, or its pitch at
// another length. Each grain starts where the time is when the one before it ends; Jitter
// starts it a little off (texture), Restart begins both anew at a point (a transient: Beats).
// No allocation, no latency: one per voice. Used by the Slicer (One Slice, Chromatic: Keep
// Length) and Sample Foundry (Beats, Tones, Texture). The plugins see it through
// Plugins/Host/PluginPrelude.h, so always as ::aquanode::GrainStretch.
#include <cmath>
#include <cstdint>
#include <algorithm>

namespace aquanode
{
    struct GrainStretch
    {
        double time { 0.0 };          // where the time is, in source samples
        double head[2] {};            // each grain's reading head (source samples)
        double age[2] {};             // how far each grain is (output samples)
        double period { 2048.0 };     // a grain's length (output samples)
        uint32_t seed { 0x2545F491u };

        // from source position `at`, grains `grainSamples` long. The first output is the second
        // grain at the top of its window: a sound starts at full level, its attack whole
        void start (double at, double grainSamples)
        {
            time = at;
            period = std::max (16.0, grainSamples);
            head[0] = at; age[0] = 0.0;
            head[1] = at; age[1] = period * 0.5;
        }

        // both grains anew at `at` (as start, keeping the grain length)
        void restart (double at) { start (at, period); }

        void setGrain (double grainSamples) { period = std::max (16.0, grainSamples); }

        // one output frame. read (position, left, right) gives the source at a fractional
        // position (0 outside it). timeRate: source samples of time per output sample;
        // pitchRate: source samples each grain reads per output sample; jitter 0..1: how far
        // (of a grain) a new grain may start before the time
        template <typename Read>
        void next (Read&& read, double timeRate, double pitchRate, double jitter, float& outL, float& outR)
        {
            outL = outR = 0.0f;
            for (int g = 0; g < 2; ++g)
            {
                if (age[g] >= period)
                {
                    age[g] -= period;
                    // where it starts: so that at the top of its window (half way) it reads where the
                    // time is then - a stretched sound's hits come neither early nor late, as near as grains go
                    double at = time + (timeRate - pitchRate) * period * 0.5;
                    if (jitter > 0.0)
                    {
                        seed ^= seed << 13; seed ^= seed >> 17; seed ^= seed << 5;
                        at -= (double) (seed & 0xFFFFu) / 65535.0 * jitter * period * std::max (0.25, std::abs (timeRate));
                    }
                    head[g] = at;
                }
                const double x = age[g] / period;
                const float w = (float) (0.5 - 0.5 * std::cos (6.283185307179586 * x));
                if (w > 0.0f)
                {
                    float l = 0.0f, r = 0.0f;
                    read (head[g], l, r);
                    outL += l * w;
                    outR += r * w;
                }
                head[g] += pitchRate;
                age[g] += 1.0;
            }
            time += timeRate;
        }
    };
}
