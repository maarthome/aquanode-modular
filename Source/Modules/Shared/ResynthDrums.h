#pragma once
//==============================================================================
// Resynthesized drums (7.1.4, model format 3 in 7.1.5, 4 in 7.1.6): the Break Kit and Tabla
// Kit modules and the Tabla plugin's Resynthesized mode.
//
// A sound here is not a recording but a model fitted to one (offline, with the
// reassignment analysis of Spectral Resynthesis, ResynthAnalysis.h), played by
// a small synthesizer. A sound holds one or more hits (a break slice can hold
// a kick and the snare right after it); each hit, from its onset on, is
//
//   partials  sines, each with its frequency, a glide into it at the onset
//             (semitones, falling off with a time constant), the hit's bend
//             curve (a tabla's heel pressing into the bayan), a start phase,
//             a pan, a breakpoint envelope (its level in dBFS at the times of
//             the model's grid after the onset) and the slope it decays at
//             after its last breakpoint;
//   noise     bands of filtered noise, each with its own breakpoint envelope -
//             and for a stereo kit a second, independent set for the side;
//   click     a minimum-phase impulse shaped by band levels: the strike's
//             first moment, phase-coherent as a beater or a finger is;
//   burst     (format 3) a short burst of noise shaped by its own band levels,
//             0.5 - 3 ms long: the noisy crack of a snare or a hat, which a
//             phase-coherent click cannot be;
//   ringing   (format 4) decaying sines, each with its level, its decay and its
//             own start inside the hit: the breaks' whole register under 2.5 kHz
//             (a kick's body, a snare's shell, the toms, the room), which as noise
//             wobbled and gurgled - a drum rings there, it does not hiss.
//
// Two band layouts and two time grids:
//   layout 0  32 bands, 30 Hz .. 19 kHz a third of an octave apart (the tabla)
//   layout 1  64 bands spaced as the ear resolves pitch (equal steps of its
//             critical bandwidth): narrow in the highs where hats and snare
//             wires live, never so narrow in the lows that the noise there
//             wobbles slowly like a muffled tone (the breaks)
//   grid 0    25 breakpoints from 0 to 2.56 s, sparse after 50 ms
//   grid 1    64 breakpoints, every 0.5 ms at the onset, every 2.5 - 3 ms up
//             to 40 ms, 5 - 10 ms up to 140 ms (the breaks' fine grain)
//
// Every envelope goes on past its last breakpoint at its tail slope, so Decay
// can let a slice ring beyond the point where it was cut. Between breakpoints
// the level moves in a straight line in dB (an exponential decay).
//
// The flat float format a model is stored in (Modules/Shared/ResynthDrumData.inl):
//   format 2 (layout 0, grid 0, no burst; the tails from the last breakpoints)
//     2, source rate, length (s, 0 = rings out), fade (ms), hit count;
//     per hit: onset (s), nT, partial count, stereo (0 / 1), click position (ms),
//              bend[nT], click[32], noise[32 * nT] (band by band), side[32 * nT] (stereo only),
//              then per partial hz, glide (st), glide time (ms), phase (rad), pan, env[nT].
//   format 3
//     3, source rate, length, fade, hit count, layout, grid;
//     per hit: onset, nT, partial count, stereo, click position, burst length (ms),
//              bend[nT], click[B], burst[B], noise[B * nT], side[B * nT] (stereo only),
//              then per partial hz, glide, glide time, phase, pan, tail (dB / ms, 0 = from
//              the last breakpoints), env[nT].
//   format 4 (7.1.6, the breaks) format 3, and per hit a count of ringing partials
//     after the burst length; they follow the partials, each hz, phase, pan, its level
//     at its start (dB), the slope it decays at (dB / ms) and its start (ms after the
//     hit's onset): a decaying sine - a drum's shell, a kick's body, the room - which
//     needs no breakpoints of its own.
//
// Voice renders a model as it plays (the Tabla plugin, which bends it live);
// render() renders one whole (the kit modules render their pads once);
// morph() blends two models (the Tabla Kit's Character between strokes).
// Nothing in Voice allocates once it exists.
//==============================================================================
#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <cstdint>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

namespace aquanode::resynthdrums
{
    constexpr int kMaxBands = 64;
    constexpr int kMaxGrid = 64;
    constexpr int kMaxHits = 6;
    constexpr int kMaxPartials = 64;
    constexpr int kControl = 16;              // samples between envelope points (linear in between)
    constexpr float kFloorDb = -120.0f;

    //==========================================================================
    // the band layouts
    struct Layout
    {
        int nBands { 0 };
        std::array<double, kMaxBands> hz {}, q {}, bwPerHz {};   // centre, each band-pass's Q, the pair's noise bandwidth / centre
        std::array<double, kMaxBands> lhz {};                     // log2 of the centres
    };

    namespace detail
    {
        // the two band-passes' noise bandwidth over their centre frequency: a band's
        // noise is scaled by sqrt ((sr / 2) / bandwidth), so its envelope reads in dB
        // of the band's own level
        inline double bandwidthPerHz (double q)
        {
            // integral over f of |H (f / f0)|^4 df / f0, H the analogue band-pass
            double sum = 0.0;
            const int n = 200000;
            for (int i = 1; i < n; ++i)
            {
                const double x = 8.0 * i / n;   // f / f0 up to 8
                const double num = (x / q) * (x / q);
                const double h2 = num / ((1.0 - x * x) * (1.0 - x * x) + num);
                sum += h2 * h2 * (8.0 / n);
            }
            return sum;
        }

        inline double erbRate (double hz)   { return 21.4 * std::log10 (1.0 + 0.00437 * hz); }
        inline double erbToHz (double e)    { return (std::pow (10.0, e / 21.4) - 1.0) / 0.00437; }
    }

    inline const Layout& layout (int id)
    {
        static const Layout l0 = []
        {
            Layout l;
            l.nBands = 32;
            const double bw = detail::bandwidthPerHz (3.09);
            for (int b = 0; b < 32; ++b)
            {
                l.hz[(size_t) b] = 30.0 * std::pow (19000.0 / 30.0, (double) b / 31.0);
                l.q[(size_t) b] = 3.09;                  // -3 dB where the next band begins
                l.bwPerHz[(size_t) b] = bw;
                l.lhz[(size_t) b] = std::log2 (l.hz[(size_t) b]);
            }
            return l;
        }();
        static const Layout l1 = []
        {
            Layout l;
            l.nBands = 64;
            const double e0 = detail::erbRate (30.0), e1 = detail::erbRate (19000.0);
            for (int b = 0; b < 64; ++b)
                l.hz[(size_t) b] = detail::erbToHz (e0 + (e1 - e0) * b / 63.0);
            for (int b = 0; b < 64; ++b)
            {
                // each of the two band-passes 1.5 dB down halfway (in log) to its neighbours: the pair 3 dB down
                const double up = b < 63 ? std::sqrt (l.hz[(size_t) b + 1] / l.hz[(size_t) b]) : std::sqrt (l.hz[63] / l.hz[62]);
                const double dn = b > 0 ? std::sqrt (l.hz[(size_t) b] / l.hz[(size_t) b - 1]) : std::sqrt (l.hz[1] / l.hz[0]);
                const double span = 0.5 * ((up - 1.0 / up) + (dn - 1.0 / dn));
                l.q[(size_t) b] = 0.64226 / span;
                l.bwPerHz[(size_t) b] = detail::bandwidthPerHz (l.q[(size_t) b]);
                l.lhz[(size_t) b] = std::log2 (l.hz[(size_t) b]);
            }
            return l;
        }();
        return id == 1 ? l1 : l0;
    }

    // the classic layout's centres (layout 0), kept for older callers
    inline double bandHz (int b) { return 30.0 * std::pow (19000.0 / 30.0, (double) b / 31.0); }

    //==========================================================================
    // the time grids: breakpoint times in ms after a hit's onset
    struct Grid { int n { 0 }; std::array<float, kMaxGrid> ms {}; };

    inline const Grid& grid (int id)
    {
        static const Grid g0 = []
        {
            Grid g;
            const float t[] = { 0.0f, 0.7f, 1.5f, 2.5f, 4.0f, 6.0f, 9.0f, 13.0f, 19.0f, 27.0f, 38.0f, 53.0f, 73.0f,
                                100.0f, 135.0f, 180.0f, 240.0f, 320.0f, 430.0f, 580.0f, 780.0f, 1050.0f, 1420.0f,
                                1900.0f, 2560.0f };
            g.n = 25;
            for (int i = 0; i < g.n; ++i) g.ms[(size_t) i] = t[i];
            return g;
        }();
        static const Grid g1 = []
        {
            Grid g;
            const float t[] = { 0.0f, 0.5f, 1.0f, 1.5f, 2.0f, 2.5f, 3.0f, 4.0f, 5.0f, 6.0f, 7.0f, 8.0f, 9.5f, 11.0f, 12.5f,
                                14.0f, 16.0f, 18.0f, 20.0f, 22.5f, 25.0f, 27.5f, 30.0f, 33.0f, 36.0f, 39.0f, 42.0f, 46.0f,
                                50.0f, 55.0f, 60.0f, 65.0f, 70.0f, 76.0f, 82.0f, 88.0f, 95.0f, 102.0f, 110.0f, 118.0f,
                                127.0f, 136.0f, 146.0f, 157.0f, 168.0f, 180.0f, 193.0f, 207.0f, 222.0f, 238.0f, 256.0f,
                                280.0f, 310.0f, 350.0f, 400.0f, 470.0f, 560.0f, 680.0f, 830.0f, 1020.0f, 1260.0f, 1560.0f,
                                1950.0f, 2560.0f };
            g.n = 64;
            for (int i = 0; i < g.n; ++i) g.ms[(size_t) i] = t[i];
            return g;
        }();
        return id == 1 ? g1 : g0;
    }

    //==========================================================================
    struct Partial
    {
        float hz { 100.0f }, glide { 0.0f }, glideMs { 10.0f }, phase { 0.0f }, pan { 0.0f };
        std::vector<float> env;               // nT
        float tailSlope { -0.05f };           // dB per ms after the last breakpoint
        bool ring { false };                  // (format 4) a decaying sine: it starts at its onset level exactly
        float startMs { 0.0f };               // (format 4) ... this long after the hit's onset (real time)
        float ringDb { 0.0f }, ringSlope { 0.0f };   // (format 4) its level at its start, its decay (dB / ms)
    };

    struct Hit
    {
        float t0 { 0.0f };                    // seconds after the sound's start
        float clickMs { 0.0f };               // where the click (and the burst) lands, after the onset
        float burstMs { 0.0f };               // the burst's length (0: none)
        int nT { 1 };                         // breakpoints in use
        bool stereo { false };
        std::vector<float> bend;              // nT, semitones, for every partial
        std::array<float, kMaxBands> click {}, burst {};   // dB
        std::vector<float> noise, side;       // nBands * nT, band by band (dB)
        std::array<float, kMaxBands> noiseSlope {}, sideSlope {};
        std::vector<Partial> partials;
        const float* noiseEnv (int b) const { return noise.data() + (size_t) b * (size_t) nT; }
        const float* sideEnv (int b) const  { return side.data() + (size_t) b * (size_t) nT; }
    };

    struct Model
    {
        float sourceRate { 48000.0f };
        float length { 0.0f };                // seconds: the slice's own end (0: the sound rings out)
        float fadeMs { 5.0f };
        bool stereo { false };
        int layoutId { 0 }, gridId { 0 };
        std::vector<Hit> hits;
        bool valid() const { return ! hits.empty(); }
        int nBands() const { return layout (layoutId).nBands; }
        const float* gridMs() const { return grid (gridId).ms.data(); }
    };

    // what a pad's knobs (or the Tabla plugin's) do to a model
    struct Mods
    {
        double pitch { 1.0 };     // frequency ratio
        double decay { 1.0 };     // time after the first 10 ms runs this much slower
        double tone { 0.5 };      // 0 .. 1: darker .. brighter (0.5: as fitted)
        double attack { 0.0 };    // -1 .. 1: the click, the burst and the first 15 ms (-12 .. +12 dB)
        double body { 0.0 };      // -1 .. 1: the partials (-12 .. +12 dB)
        double noise { 0.0 };     // -1 .. 1: the noise (-12 .. +12 dB)
        double bend { 1.0 };      // scales the bend curve and the onset glides
        double ring { 0.0 };      // -1 .. 1: the partials' decay apart from the rest (/2 .. x2)
        double gain { 1.0 };
    };

    //==========================================================================
    // reading a model from its flat floats; false if they do not make one
    // (the tail: a least-squares line through the last breakpoints - at least four,
    // and all of the last third of the time they cover)
    inline float lastSlope (const float* env, int nT, const float* g)
    {
        if (nT < 2) return -0.05f;
        int a = nT >= 4 ? nT - 4 : 0;
        const int b = nT - 1;
        while (a > 0 && g[a - 1] >= g[b] * 0.67f) --a;
        double sx = 0, sy = 0, sxx = 0, sxy = 0;
        const int n = b - a + 1;
        for (int i = a; i <= b; ++i) { sx += g[i]; sy += env[i]; sxx += (double) g[i] * g[i]; sxy += (double) g[i] * env[i]; }
        const double den = n * sxx - sx * sx;
        double s = den > 1.0e-9 ? (n * sxy - sx * sy) / den : -0.05;
        // never rising, never slower than 10 dB a second, never faster than 2 dB a ms
        return (float) std::min (-0.01, std::max (-2.0, s));
    }

    // (format 2's own tail: the last four breakpoints, as 7.1.4 played it)
    inline float lastSlope4 (const float* env, int nT, const float* g)
    {
        if (nT < 2) return -0.05f;
        const int a = nT >= 4 ? nT - 4 : 0, b = nT - 1;
        double sx = 0, sy = 0, sxx = 0, sxy = 0;
        const int n = b - a + 1;
        for (int i = a; i <= b; ++i) { sx += g[i]; sy += env[i]; sxx += (double) g[i] * g[i]; sxy += (double) g[i] * env[i]; }
        const double den = n * sxx - sx * sx;
        double s = den > 1.0e-9 ? (n * sxy - sx * sy) / den : -0.05;
        return (float) std::min (-0.01, std::max (-2.0, s));
    }

    inline bool parseModel (const float* v, int count, Model& m)
    {
        int i = 0;
        auto next = [&] () -> float { return i < count ? v[i++] : 0.0f; };
        auto has = [&] (int n) { return i + n <= count; };
        if (! has (5)) return false;
        const int version = (int) next();
        if (version < 2 || version > 4) return false;
        const bool v3 = version >= 3;
        m = Model();
        m.sourceRate = next();
        m.length = next();
        m.fadeMs = next();
        const int nHits = (int) next();
        if (nHits < 1 || nHits > kMaxHits) return false;
        if (v3)
        {
            if (! has (2)) return false;
            m.layoutId = (int) next() == 1 ? 1 : 0;
            m.gridId = (int) next() == 1 ? 1 : 0;
        }
        const int nb = m.nBands();
        const auto& gr = grid (m.gridId);
        const float* g = gr.ms.data();
        for (int h = 0; h < nHits; ++h)
        {
            const int head = version == 4 ? 7 : (v3 ? 6 : 5);
            if (! has (head)) return false;
            Hit hit;
            hit.t0 = next();
            hit.nT = (int) next();
            const int nP = (int) next();
            hit.stereo = next() > 0.5f;
            hit.clickMs = std::max (0.0f, std::min (20.0f, next()));
            if (v3) hit.burstMs = std::max (0.0f, std::min (8.0f, next()));
            const int nD = version == 4 ? (int) next() : 0;
            if (hit.nT < 1 || hit.nT > gr.n || nP < 0 || nD < 0 || nP + nD > kMaxPartials) return false;
            const int nT = hit.nT;
            const int need = nT + nb * (v3 ? 2 : 1) + nb * nT * (hit.stereo ? 2 : 1) + nP * ((v3 ? 6 : 5) + nT) + nD * 6;
            if (! has (need)) return false;
            hit.bend.resize ((size_t) nT);
            for (int t = 0; t < nT; ++t) hit.bend[(size_t) t] = next();
            hit.click.fill (kFloorDb);
            hit.burst.fill (kFloorDb);
            for (int b = 0; b < nb; ++b) hit.click[(size_t) b] = next();
            if (v3) for (int b = 0; b < nb; ++b) hit.burst[(size_t) b] = next();
            hit.noise.assign ((size_t) nb * (size_t) nT, kFloorDb);
            hit.side.assign ((size_t) nb * (size_t) nT, kFloorDb);
            hit.noiseSlope.fill (-0.05f);
            hit.sideSlope.fill (-0.05f);
            for (int pass = 0; pass < (hit.stereo ? 2 : 1); ++pass)
                for (int b = 0; b < nb; ++b)
                {
                    float* env = (pass == 0 ? hit.noise : hit.side).data() + (size_t) b * (size_t) nT;
                    for (int t = 0; t < nT; ++t) env[t] = next();
                    (pass == 0 ? hit.noiseSlope : hit.sideSlope)[(size_t) b] = v3 ? lastSlope (env, nT, g) : lastSlope4 (env, nT, g);
                }
            hit.partials.resize ((size_t) (nP + nD));
            for (int k = 0; k < nP; ++k)
            {
                auto& p = hit.partials[(size_t) k];
                p.hz = next(); p.glide = next(); p.glideMs = std::max (0.2f, next()); p.phase = next(); p.pan = next();
                const float tail = v3 ? next() : 0.0f;
                p.env.resize ((size_t) nT);
                for (int t = 0; t < nT; ++t) p.env[(size_t) t] = next();
                p.tailSlope = tail < 0.0f ? std::max (-2.0f, std::min (-0.005f, tail))
                                          : (v3 ? lastSlope (p.env.data(), nT, g) : lastSlope4 (p.env.data(), nT, g));
            }
            // (format 4) the ringing partials: their straight line in dB, on the grid's breakpoints
            for (int k = nP; k < nP + nD; ++k)
            {
                auto& p = hit.partials[(size_t) k];
                p.hz = next(); p.phase = next(); p.pan = std::max (-1.0f, std::min (1.0f, next()));
                const float db0 = std::min (12.0f, next()), slope = std::min (0.0f, next());
                p.startMs = std::max (0.0f, std::min (2000.0f, next()));
                p.glide = 0.0f; p.glideMs = 10.0f; p.ring = true;
                // (its phase is given at its start: the rotation runs from the hit's onset)
                p.phase -= (float) (2.0 * 3.14159265358979323846 * std::fmod ((double) p.hz * p.startMs * 0.001, 1.0));
                p.env.resize ((size_t) nT);
                for (int t = 0; t < nT; ++t)
                    p.env[(size_t) t] = g[t] < p.startMs ? kFloorDb : std::max (kFloorDb, db0 + slope * (g[t] - p.startMs));
                p.env[0] = p.startMs > 0.0f ? kFloorDb : std::max (kFloorDb, db0);
                p.ringDb = db0;
                p.tailSlope = std::max (-2.0f, std::min (-0.005f, slope));
                p.ringSlope = slope;
            }
            m.stereo = m.stereo || hit.stereo;
            m.hits.push_back (std::move (hit));
        }
        return true;
    }

    //==========================================================================
    namespace detail
    {
        // where model time tau (ms) lies on a grid: the breakpoint before it and how far past it
        struct GridPos { int j { 0 }; float f { 0.0f }; float past { 0.0f }; bool after { false }; };

        inline GridPos gridPos (const float* g, int nT, float tauMs)
        {
            GridPos p;
            if (tauMs <= 0.0f || nT < 2) { p.j = 0; p.f = 0.0f; p.after = nT < 2 && tauMs > 0.0f; p.past = std::max (0.0f, tauMs - g[0]); return p; }
            if (tauMs >= g[nT - 1]) { p.j = nT - 1; p.after = true; p.past = tauMs - g[nT - 1]; return p; }
            int j = 1;
            while (j < nT - 1 && g[j] < tauMs) ++j;
            p.j = j - 1;
            p.f = (tauMs - g[j - 1]) / (g[j] - g[j - 1]);
            return p;
        }

        inline float envAt (const float* env, int nT, float slope, const GridPos& p)
        {
            if (p.after) return env[nT - 1] + slope * p.past;
            if (p.f <= 0.0f) return env[p.j];
            return env[p.j] + (env[p.j + 1] - env[p.j]) * p.f;
        }

        inline float bendAt (const float* bend, int nT, const GridPos& p)
        {
            if (p.after) return bend[nT - 1];
            if (p.f <= 0.0f) return bend[p.j];
            return bend[p.j] + (bend[p.j + 1] - bend[p.j]) * p.f;
        }

        // real time after an onset -> model time: the first 10 ms as they are, then slower by decay
        inline float modelTime (float realMs, double decay)
        {
            constexpr float keep = 10.0f;
            return realMs <= keep ? realMs : keep + (realMs - keep) / (float) decay;
        }
        inline float realTime (float modelMs, double decay)
        {
            constexpr float keep = 10.0f;
            return modelMs <= keep ? modelMs : keep + (modelMs - keep) * (float) decay;
        }

        // Tone: a tilt around 800 Hz, up to 6 dB an octave either way (at most +-18 dB)
        inline float toneDb (double hz, double tone)
        {
            const double t = (tone - 0.5) * 2.0;
            return (float) std::max (-18.0, std::min (18.0, t * 6.0 * std::log2 (std::max (20.0, hz) / 800.0)));
        }

        // 10^(dB / 20), quickly (to about 0.01 dB); silent below -110 dB
        inline float dbToGain (float db) noexcept
        {
            if (db <= -110.0f) return 0.0f;
            const float x = std::min (60.0f, db) * 0.16609640474f;   // log2 of the gain
            const float fl = std::floor (x), f = x - fl;
            const float p = 1.0f + f * (0.69314718f + f * (0.24022650f + f * (0.05550411f + f * (0.00961813f + f * 0.00133336f))));
            int32_t bits;
            const float scale = 1.0f;
            std::memcpy (&bits, &scale, 4);
            bits += (int32_t) fl << 23;
            float two;
            std::memcpy (&two, &bits, 4);
            return p * two;
        }

        // white noise, one generator per band (bands add as powers, never as phases)
        struct Noise
        {
            uint32_t s { 1 };
            float next() noexcept
            {
                s ^= s << 13; s ^= s >> 17; s ^= s << 5;
                return ((float) (int32_t) s) * (1.7320508f / 2147483648.0f);   // unit variance
            }
        };

        struct Biquad
        {
            float b0 { 0 }, b2 { 0 }, a1 { 0 }, a2 { 0 }, z1 { 0 }, z2 { 0 };   // a band-pass: b1 = 0
            void bandpass (double hz, double q, double sr)
            {
                const double w = 2.0 * 3.14159265358979323846 * std::min (hz, sr * 0.47) / sr;
                const double alpha = std::sin (w) / (2.0 * q), a0 = 1.0 + alpha;
                b0 = (float) (alpha / a0); b2 = -b0;
                a1 = (float) (-2.0 * std::cos (w) / a0); a2 = (float) ((1.0 - alpha) / a0);
                z1 = z2 = 0.0f;
            }
            float process (float x) noexcept
            {
                const float y = b0 * x + z1;
                z1 = -a1 * y + z2;
                z2 = b2 * x - a2 * y;
                return y;
            }
        };

        // an in-place radix-2 FFT (the click's minimum phase, the burst)
        inline void fft (std::complex<double>* a, int n, bool inverse)
        {
            for (int i = 1, j = 0; i < n; ++i)
            {
                int bit = n >> 1;
                for (; j & bit; bit >>= 1) j ^= bit;
                j ^= bit;
                if (i < j) std::swap (a[i], a[j]);
            }
            for (int len = 2; len <= n; len <<= 1)
            {
                const double ang = 2.0 * 3.14159265358979323846 / len * (inverse ? 1.0 : -1.0);
                const std::complex<double> wl (std::cos (ang), std::sin (ang));
                for (int i = 0; i < n; i += len)
                {
                    std::complex<double> w (1.0, 0.0);
                    for (int k = 0; k < len / 2; ++k)
                    {
                        const auto u = a[i + k], v = a[i + k + len / 2] * w;
                        a[i + k] = u + v;
                        a[i + k + len / 2] = u - v;
                        w *= wl;
                    }
                }
            }
            if (inverse)
                for (int i = 0; i < n; ++i) a[i] /= (double) n;
        }

        // a bin's level (dB) from band levels: log-frequency in between, -12 dB an
        // octave past the outer bands, spread over the bins a band covers
        // (bins come in rising order: hint carries the band from one to the next)
        inline double binDb (const std::array<float, kMaxBands>& bandDb, const Layout& L, double hz, double lpitch, double binHz, int& hint)
        {
            const int nb = L.nBands;
            const double lhz = std::log2 (hz) - lpitch;   // (in the layout's own frequencies)
            const double lo = L.lhz[0], hi = L.lhz[(size_t) nb - 1];
            double db, octPerBand;
            if (lhz <= lo)
            {
                octPerBand = L.lhz[1] - L.lhz[0];
                db = bandDb[0] - 12.0 * (lo - lhz);
            }
            else if (lhz >= hi)
            {
                octPerBand = L.lhz[(size_t) nb - 1] - L.lhz[(size_t) nb - 2];
                db = bandDb[(size_t) nb - 1] - 12.0 * (lhz - hi);
            }
            else
            {
                int b = std::max (0, std::min (nb - 2, hint));
                while (b > 0 && L.lhz[(size_t) b] > lhz) --b;
                while (b < nb - 2 && L.lhz[(size_t) b + 1] < lhz) ++b;
                hint = b;
                const double a0 = L.lhz[(size_t) b], a1 = L.lhz[(size_t) b + 1];
                const double f = (lhz - a0) / (a1 - a0);
                db = bandDb[(size_t) b] + (bandDb[(size_t) b + 1] - bandDb[(size_t) b]) * f;
                octPerBand = a1 - a0;
            }
            // a band's level is the impulse's level within the band: per bin that is
            // the band's power spread over its width (the bins it covers)
            const double bandBins = std::max (1.0, hz * (std::pow (2.0, octPerBand) - 1.0) / binHz);
            return db - 10.0 * std::log10 (bandBins);
        }
    }

    //==========================================================================
    // the click: an impulse whose spectrum is the band levels, made minimum-phase
    // so all of it lands at the onset; the burst: noise with that spectrum under a
    // short envelope (its energy that of a click with the same band levels)
    constexpr int kClickMax = 1024;
    constexpr int kClickFft = 4096;

    struct ClickWork { std::array<std::complex<double>, kClickFft> a {}; };

    inline int makeClick (const std::array<float, kMaxBands>& bandDb, const Layout& L, double pitch, double sr, double tone,
                          float extraDb, float* out, ClickWork& w)
    {
        int len = std::min (kClickMax, (int) std::lround (0.006 * sr));
        int n = 512;
        while (n < 4 * len && n < kClickFft) n <<= 1;
        len = std::min (len, n / 4);
        float top = kFloorDb;
        for (int b = 0; b < L.nBands; ++b) top = std::max (top, bandDb[(size_t) b]);
        if (top <= kFloorDb + 1.0f) return 0;
        const double lpitch = std::log2 (pitch);
        int hint = 0;
        for (int k = 0; k <= n / 2; ++k)
        {
            const double hz = (double) k * sr / n;
            double db = kFloorDb;
            if (k > 0) db = detail::binDb (bandDb, L, hz, lpitch, sr / n, hint) + detail::toneDb (hz, tone) + extraDb;
            w.a[(size_t) k] = std::log (std::max (1.0e-9, std::pow (10.0, db / 20.0)));
        }
        for (int k = n / 2 + 1; k < n; ++k) w.a[(size_t) k] = w.a[(size_t) (n - k)];
        detail::fft (w.a.data(), n, true);            // the real cepstrum
        for (int k = 1; k < n / 2; ++k) w.a[(size_t) k] *= 2.0;
        for (int k = n / 2 + 1; k < n; ++k) w.a[(size_t) k] = 0.0;
        w.a[0] = { w.a[0].real(), 0.0 };
        w.a[(size_t) n / 2] = { w.a[(size_t) n / 2].real(), 0.0 };
        detail::fft (w.a.data(), n, false);
        for (int k = 0; k < n; ++k) w.a[(size_t) k] = std::exp (w.a[(size_t) k]);
        detail::fft (w.a.data(), n, true);
        for (int i = 0; i < len; ++i)
        {
            const double taper = i < len / 2 ? 1.0 : 0.5 + 0.5 * std::cos (3.14159265358979323846 * (i - len / 2) / (len - len / 2));
            out[i] = (float) (w.a[(size_t) i].real() * taper);
        }
        return len;
    }

    inline int makeBurst (const std::array<float, kMaxBands>& bandDb, const Layout& L, double burstMs, double pitch, double sr,
                          double tone, float extraDb, uint32_t seed, float* out, ClickWork& w)
    {
        if (burstMs <= 0.0) return 0;
        float top = kFloorDb;
        for (int b = 0; b < L.nBands; ++b) top = std::max (top, bandDb[(size_t) b]);
        if (top <= kFloorDb + 1.0f) return 0;
        // rises over 0.1 ms, falls by 20 dB over burstMs, ends at -60 dB
        const double tau = burstMs / 2.3026;
        const int len = std::min (kClickMax, (int) std::lround ((0.1 + 3.0 * burstMs) * 0.001 * sr));
        int n = 512;
        while (n < 2 * len && n < kClickFft) n <<= 1;
        detail::Noise rnd;
        rnd.s = 0x2545F491u ^ (seed * 2654435761u);
        if (rnd.s == 0) rnd.s = 1;
        const double lpitch = std::log2 (pitch);
        int hint = 0;
        for (int k = 0; k <= n / 2; ++k)
        {
            const double hz = (double) k * sr / n;
            double mag = 0.0;
            if (k > 0 && k < n / 2)
                mag = std::pow (10.0, (detail::binDb (bandDb, L, hz, lpitch, sr / n, hint) + detail::toneDb (hz, tone) + extraDb) / 20.0);
            const double ph = 3.14159265358979323846 * (double) rnd.next() / 1.7320508;
            w.a[(size_t) k] = std::polar (mag, ph);
        }
        for (int k = n / 2 + 1; k < n; ++k) w.a[(size_t) k] = std::conj (w.a[(size_t) (n - k)]);
        detail::fft (w.a.data(), n, true);
        // the circular noise has the click's energy over n samples; the envelope
        // keeps that energy in its few milliseconds
        double esum = 0.0;
        for (int i = 0; i < len; ++i)
        {
            const double t = (double) i / sr * 1000.0;
            const double e = std::min (1.0, t / 0.1) * std::exp (-t / tau);
            esum += e * e;
        }
        const double g = std::sqrt ((double) n / std::max (1.0e-9, esum));
        for (int i = 0; i < len; ++i)
        {
            const double t = (double) i / sr * 1000.0;
            const double e = std::min (1.0, t / 0.1) * std::exp (-t / tau);
            out[i] = (float) (w.a[(size_t) i].real() * e * g);
        }
        return len;
    }

    //==========================================================================
    // one model playing: start it, then render as long as it says it is active
    class Voice
    {
    public:
        void start (const Model& m, const Mods& mods, double sampleRate, uint32_t seed)
        {
            model = &m;
            md = mods;
            sr = sampleRate;
            pos = 0;
            ctl = 0;
            fade = 1.0f;
            fadeStep = 0.0f;
            active = m.valid();
            stereoOut = m.stereo;
            nb = m.nBands();
            g = m.gridMs();
            const auto& L = layout (m.layoutId);
            const double cutMs = m.length > 0.0f ? detail::realTime (m.length * 1000.0f, md.decay) : 0.0;
            endSample = m.length > 0.0f ? (int64_t) std::llround (cutMs * 0.001 * sr) : (int64_t) (12.0 * sr);
            fadeLen = std::max (1, (int) std::lround (m.fadeMs * 0.001 * sr));
            nHits = std::min ((int) m.hits.size(), kMaxHits);
            const float bodyDb = (float) (md.body * 12.0), noiseDb = (float) (md.noise * 12.0), attackDb = (float) (md.attack * 12.0);
            for (int h = 0; h < nHits; ++h)
            {
                const auto& hit = m.hits[(size_t) h];
                auto& st = hits[(size_t) h];
                st.onset = (int64_t) std::llround (hit.t0 * sr);
                st.started = false;
                st.clickAt = (int64_t) std::llround (hit.clickMs * 0.001 * sr);
                st.nP = std::min ((int) hit.partials.size(), kMaxPartials);
                for (int k = 0; k < st.nP; ++k)
                {
                    const auto& p = hit.partials[(size_t) k];
                    st.re[(size_t) k] = std::cos (p.phase);
                    st.im[(size_t) k] = std::sin (p.phase);
                    st.amp[(size_t) k] = 0.0f;
                    st.pDb[(size_t) k] = detail::toneDb (p.hz * md.pitch, md.tone) + bodyDb;
                    st.pl[(size_t) k] = 1.0f + p.pan;
                    st.pr[(size_t) k] = 1.0f - p.pan;
                    st.wait[(size_t) k] = p.ring && p.startMs > 0.0f;   // (turning, silent, until it starts)
                }
                for (int b = 0; b < nb; ++b)
                {
                    const double hz = L.hz[(size_t) b] * md.pitch;
                    st.bandOn[(size_t) b] = hz < sr * 0.47;
                    for (int c = 0; c < 2; ++c)
                    {
                        auto& band = st.band[(size_t) c][(size_t) b];
                        band.f1.bandpass (hz, L.q[(size_t) b], sr);
                        band.f2.bandpass (hz, L.q[(size_t) b], sr);
                        band.noise.s = 0x9E3779B9u ^ (seed * 2654435761u) ^ (uint32_t) (h * 7919 + b * 104729 + c * 1299709 + 1);
                        if (band.noise.s == 0) band.noise.s = 1;
                        band.amp = 0.0f;
                    }
                    // unit-variance noise through the band: its own level in dB
                    st.norm[(size_t) b] = (float) std::sqrt ((sr * 0.5) / std::max (1.0, L.bwPerHz[(size_t) b] * hz));
                    st.nDb[(size_t) b] = detail::toneDb (hz, md.tone) + noiseDb;
                }
                st.clickLen = makeClick (hit.click, L, md.pitch, sr, md.tone, attackDb, st.click.data(), work);
                st.burstLen = makeBurst (hit.burst, L, hit.burstMs, md.pitch, sr, md.tone, attackDb, seed * 31u + (uint32_t) h + 1u,
                                         st.burstBuf.data(), work);
            }
        }

        bool isActive() const noexcept { return active; }
        bool isStereo() const noexcept { return stereoOut; }

        // fades the voice out over ms (a choke)
        void release (float ms) noexcept
        {
            if (active) fadeStep = std::max (fadeStep, 1.0f / std::max (1.0f, (float) (ms * 0.001 * sr)));
        }

        // adds n samples into l (and r, if not null); bendSemis moves every partial
        // (the plugin's pressure, wheel and slide). False once it is over.
        bool render (float* l, float* r, int n, float bendSemis = 0.0f) noexcept
        {
            if (! active) return false;
            for (int i = 0; i < n; )
            {
                if (ctl == 0)
                {
                    if (! control (bendSemis)) { active = false; return false; }
                    ctl = kControl;
                }
                const int run = std::min (n - i, ctl);
                for (int s = 0; s < run; ++s)
                {
                    float L = 0.0f, R = 0.0f;
                    renderSample (L, R);
                    float gn = 1.0f;
                    if (fadeStep > 0.0f)
                    {
                        fade -= fadeStep;
                        if (fade <= 0.0f) { active = false; return false; }
                        gn = fade;
                    }
                    const int64_t left = endSample - pos;
                    if (left <= 0) { active = false; return false; }
                    if (left < fadeLen) gn *= (float) left / (float) fadeLen;
                    l[i + s] += L * gn * (float) md.gain;
                    if (r != nullptr) r[i + s] += (stereoOut ? R : L) * gn * (float) md.gain;
                    ++pos;
                }
                ctl -= run;
                i += run;
            }
            return true;
        }

    private:
        struct Band { detail::Biquad f1, f2; detail::Noise noise; float amp { 0 }, step { 0 }; };
        struct HitState
        {
            int64_t onset { 0 }, clickAt { 0 };
            int nP { 0 }, clickLen { 0 }, burstLen { 0 };
            std::array<float, kMaxPartials> re {}, im {}, cs {}, sn {}, amp {}, ampStep {}, pDb {}, pl {}, pr {}, semis {};
            std::array<bool, kMaxPartials> wait {};   // a ringing partial not yet started: its rotation runs on
            std::array<std::array<Band, kMaxBands>, 2> band {};
            std::array<float, kMaxBands> norm {}, nDb {};
            std::array<bool, kMaxBands> bandOn {};
            std::array<float, kClickMax> click {}, burstBuf {};
            bool live { false }, started { false };
        };

        // the next control point: every envelope's level kControl samples ahead
        bool control (float bendSemis) noexcept
        {
            const double decayP = md.decay * std::pow (2.0, md.ring);
            bool anyLeft = false;
            for (int h = 0; h < nHits; ++h)
            {
                const auto& hit = model->hits[(size_t) h];
                auto& st = hits[(size_t) h];
                const int64_t rel = pos + kControl - st.onset;   // where the ramp ends
                if (rel < 0)
                {
                    st.live = false;
                    for (int k = 0; k < st.nP; ++k) st.ampStep[(size_t) k] = 0.0f;
                    for (auto& c : st.band) for (auto& b : c) b.step = 0.0f;
                    anyLeft = true;
                    continue;
                }
                st.live = true;
                // (7.1.5) its first control point: the levels start there at once and every partial's rotation
                // is set (7.1.4 asked rel < kControl, which misses a hit whose onset falls on a control point
                // - every hit at 0 - so a partial with no bend or glide never turned and stayed silent)
                const bool first = ! st.started;
                st.started = true;
                const int nT = hit.nT;
                const float realMs = (float) (rel * 1000.0 / sr);
                const float tauN = detail::modelTime (realMs, md.decay);
                const float tauP = detail::modelTime (realMs, decayP);
                const auto posN = detail::gridPos (g, nT, tauN), posP = detail::gridPos (g, nT, tauP);
                // Attack: the click's gain, and the first 15 ms going over into the rest
                const float early = (float) (md.attack * 12.0) * std::max (0.0f, 1.0f - realMs / 15.0f);
                const float lastMs = g[nT - 1];
                bool loud = false;

                // partials
                const float bendNow = detail::bendAt (hit.bend.data(), nT, posP) * (float) md.bend + bendSemis;
                const float midMs = (float) ((rel - kControl / 2) * 1000.0 / sr);
                for (int k = 0; k < st.nP; ++k)
                {
                    const auto& p = hit.partials[(size_t) k];
                    // (a ringing partial: its straight line from its start, silent before it - the start in real
                    // time, as a hit's onset, its decay in the model's time, as every envelope)
                    const float db = (p.ring ? (realMs < p.startMs ? -200.0f
                                                                   : p.ringDb + p.ringSlope * (tauP - detail::modelTime (p.startMs, decayP)))
                                             : detail::envAt (p.env.data(), nT, p.tailSlope, posP))
                                   + st.pDb[(size_t) k] + early;
                    const float target = detail::dbToGain (db);
                    // the onset: the partial is there from its first sample (its phase says how it starts)
                    if (first && p.ring && rel > 0 && p.startMs <= 0.0f)
                    {
                        // (7.1.6) a ringing partial starts at its level at the onset itself and ramps from there
                        // over the samples of this first step that lie past the onset (a fast decay loses
                        // several dB in 16 samples)
                        const float db0 = p.env[0] + st.pDb[(size_t) k] + (float) (md.attack * 12.0);
                        st.amp[(size_t) k] = detail::dbToGain (db0);
                        st.ampStep[(size_t) k] = (target - st.amp[(size_t) k]) / (float) std::min ((int64_t) kControl, rel);
                    }
                    else
                    {
                        if (first) st.amp[(size_t) k] = target;
                        st.ampStep[(size_t) k] = (target - st.amp[(size_t) k]) / (float) kControl;
                    }
                    if (target > 0.0f) { loud = true; st.wait[(size_t) k] = false; }
                    else if (st.wait[(size_t) k]) anyLeft = true;   // (one still to start keeps the voice on)
                    const float glideSt = p.glide * (float) md.bend * std::exp (-std::max (0.0f, detail::modelTime (midMs, decayP)) / p.glideMs);
                    const float semis = bendNow + glideSt;
                    if (semis != st.semis[(size_t) k] || first)   // (a steady pitch keeps its rotation)
                    {
                        st.semis[(size_t) k] = semis;
                        const double hz = p.hz * md.pitch * std::exp2 (semis / 12.0);
                        const double w = 2.0 * 3.14159265358979323846 * std::min (hz, sr * 0.49) / sr;
                        st.cs[(size_t) k] = (float) std::cos (w);
                        st.sn[(size_t) k] = (float) std::sin (w);
                    }
                    // (keeps the rotation on the unit circle)
                    const float mag = std::sqrt (st.re[(size_t) k] * st.re[(size_t) k] + st.im[(size_t) k] * st.im[(size_t) k]);
                    if (mag > 0.0f) { st.re[(size_t) k] /= mag; st.im[(size_t) k] /= mag; }
                }

                // noise (and side)
                for (int c = 0; c < (hit.stereo ? 2 : 1); ++c)
                    for (int b = 0; b < nb; ++b)
                    {
                        auto& band = st.band[(size_t) c][(size_t) b];
                        float target = 0.0f;
                        if (st.bandOn[(size_t) b])
                        {
                            const float* env = c == 0 ? hit.noiseEnv (b) : hit.sideEnv (b);
                            const float slope = c == 0 ? hit.noiseSlope[(size_t) b] : hit.sideSlope[(size_t) b];
                            const float db = detail::envAt (env, nT, slope, posN) + st.nDb[(size_t) b] + early;
                            target = detail::dbToGain (db) * st.norm[(size_t) b];
                        }
                        if (first) band.amp = target;
                        band.step = (target - band.amp) / (float) kControl;
                        if (target > 0.0f) loud = true;
                    }

                const bool pastEnvelopes = tauN > lastMs && tauP > lastMs;
                const int64_t attackEnd = st.clickAt + std::max (st.clickLen, st.burstLen) + kControl;
                if (loud || ! pastEnvelopes || rel < attackEnd) anyLeft = true;
            }
            return anyLeft;
        }

        void renderSample (float& L, float& R) noexcept
        {
            for (int h = 0; h < nHits; ++h)
            {
                auto& st = hits[(size_t) h];
                if (! st.live || pos < st.onset) continue;
                const int64_t rel = pos - st.onset;
                float m = 0.0f, s = 0.0f, pl = 0.0f, pr = 0.0f;
                if (rel >= st.clickAt)
                {
                    const int64_t k = rel - st.clickAt;
                    if (k < st.clickLen) m += st.click[(size_t) k];
                    if (k < st.burstLen) m += st.burstBuf[(size_t) k];
                }
                for (int k = 0; k < st.nP; ++k)
                {
                    const float a = st.amp[(size_t) k];
                    st.amp[(size_t) k] = a + st.ampStep[(size_t) k];
                    if (a <= 0.0f && st.ampStep[(size_t) k] <= 0.0f && ! st.wait[(size_t) k]) continue;   // (below -110 dB)
                    const float re = st.re[(size_t) k], im = st.im[(size_t) k];
                    const float y = a * re;
                    pl += y * st.pl[(size_t) k];
                    pr += y * st.pr[(size_t) k];
                    st.re[(size_t) k] = re * st.cs[(size_t) k] - im * st.sn[(size_t) k];
                    st.im[(size_t) k] = re * st.sn[(size_t) k] + im * st.cs[(size_t) k];
                }
                const bool stereoHit = model->hits[(size_t) h].stereo;
                for (int c = 0; c < (stereoHit ? 2 : 1); ++c)
                {
                    float acc = 0.0f;
                    auto& bands = st.band[(size_t) c];
                    for (int b = 0; b < nb; ++b)
                    {
                        auto& band = bands[(size_t) b];
                        const float a = band.amp;
                        band.amp = a + band.step;
                        if (a <= 0.0f && band.step <= 0.0f) continue;
                        acc += a * band.f2.process (band.f1.process (band.noise.next()));
                    }
                    (c == 0 ? m : s) += acc;
                }
                L += m + s + pl;
                R += m - s + pr;
            }
        }

        const Model* model { nullptr };
        const float* g { nullptr };
        Mods md;
        double sr { 48000.0 };
        int64_t pos { 0 }, endSample { 0 };
        int ctl { 0 }, fadeLen { 1 }, nHits { 0 }, nb { 32 };
        float fade { 1.0f }, fadeStep { 0.0f };
        bool active { false }, stereoOut { false };
        std::array<HitState, kMaxHits> hits {};
        ClickWork work;
    };

    //==========================================================================
    // a whole sound, rendered (the kit modules' pads): mono in l (r empty) unless the model is stereo
    struct Rendered { std::vector<float> l, r; bool stereo { false }; };

    inline Rendered render (const Model& m, const Mods& mods, double sr, uint32_t seed, double maxSeconds = 8.0)
    {
        Rendered out;
        if (! m.valid()) return out;
        auto v = std::make_unique<Voice>();
        v->start (m, mods, sr, seed);
        out.stereo = v->isStereo();
        const int block = 512;
        const size_t maxLen = (size_t) (maxSeconds * sr);
        while (v->isActive() && out.l.size() < maxLen)
        {
            const size_t at = out.l.size();
            out.l.resize (at + block, 0.0f);
            if (out.stereo) out.r.resize (at + block, 0.0f);
            v->render (out.l.data() + at, out.stereo ? out.r.data() + at : nullptr, block);
        }
        // trims the silent end (below -100 dBFS), keeping a short fade
        size_t end = out.l.size();
        auto quiet = [&] (size_t i) { return std::abs (out.l[i]) < 1.0e-5f && (! out.stereo || std::abs (out.r[i]) < 1.0e-5f); };
        while (end > 0 && quiet (end - 1)) --end;
        out.l.resize (end);
        if (out.stereo) out.r.resize (end);
        return out;
    }

    //==========================================================================
    // (7.1.5) a model between two others: t = 0 is a, 1 is b. Their hits pair up in
    // order (a hit only one has fades in or out); envelopes, bends, bands and
    // pans move in a straight line (in dB), frequencies in ratio; partials pair
    // up by frequency (within a semitone, the strongest pairs first), and one
    // without a partner fades. Both must share a layout and grid.
    inline Model morph (const Model& a, const Model& b, float t)
    {
        t = std::max (0.0f, std::min (1.0f, t));
        if (t <= 0.0f || ! b.valid() || a.layoutId != b.layoutId || a.gridId != b.gridId) return a;
        if (t >= 1.0f || ! a.valid()) return b;
        const float* g = a.gridMs();
        const int nb = a.nBands(), nG = grid (a.gridId).n;
        auto lerp = [t] (float x, float y) { return x + (y - x) * t; };
        const float fadeA = 20.0f * std::log10 (std::max (1.0e-6f, 1.0f - t)), fadeB = 20.0f * std::log10 (std::max (1.0e-6f, t));
        // an envelope's value at breakpoint j, past its own end at its tail
        auto at = [g] (const float* env, int nT, float slope, int j) { return j < nT ? env[j] : env[nT - 1] + slope * (g[j] - g[nT - 1]); };

        Model m;
        m.sourceRate = a.sourceRate;
        m.length = (a.length > 0.0f && b.length > 0.0f) ? lerp (a.length, b.length) : 0.0f;
        m.fadeMs = lerp (a.fadeMs, b.fadeMs);
        m.stereo = a.stereo || b.stereo;
        m.layoutId = a.layoutId; m.gridId = a.gridId;
        const size_t nh = std::max (a.hits.size(), b.hits.size());
        for (size_t h = 0; h < nh && h < (size_t) kMaxHits; ++h)
        {
            const Hit* ha = h < a.hits.size() ? &a.hits[h] : nullptr;
            const Hit* hb = h < b.hits.size() ? &b.hits[h] : nullptr;
            if (ha == nullptr || hb == nullptr)
            {
                // only one has it: it fades
                Hit x = ha != nullptr ? *ha : *hb;
                const float f = ha != nullptr ? fadeA : fadeB;
                for (auto& v : x.click) v += f;
                for (auto& v : x.burst) v += f;
                for (auto& v : x.noise) v += f;
                for (auto& v : x.side) v += f;
                for (auto& p : x.partials) for (auto& v : p.env) v += f;
                m.hits.push_back (std::move (x));
                continue;
            }
            Hit x;
            x.t0 = lerp (ha->t0, hb->t0);
            x.clickMs = lerp (ha->clickMs, hb->clickMs);
            x.burstMs = lerp (ha->burstMs, hb->burstMs);
            x.nT = std::min (nG, std::max (ha->nT, hb->nT));
            x.stereo = ha->stereo || hb->stereo;
            const int nT = x.nT;
            x.bend.resize ((size_t) nT);
            for (int j = 0; j < nT; ++j)
                x.bend[(size_t) j] = lerp (ha->bend[(size_t) std::min (j, ha->nT - 1)], hb->bend[(size_t) std::min (j, hb->nT - 1)]);
            for (int k = 0; k < kMaxBands; ++k)
            {
                x.click[(size_t) k] = lerp (ha->click[(size_t) k], hb->click[(size_t) k]);
                x.burst[(size_t) k] = lerp (ha->burst[(size_t) k], hb->burst[(size_t) k]);
            }
            x.noise.assign ((size_t) nb * (size_t) nT, kFloorDb);
            x.side.assign ((size_t) nb * (size_t) nT, kFloorDb);
            for (int k = 0; k < nb; ++k)
            {
                for (int j = 0; j < nT; ++j)
                {
                    x.noise[(size_t) k * (size_t) nT + (size_t) j] = lerp (at (ha->noiseEnv (k), ha->nT, ha->noiseSlope[(size_t) k], j),
                                                                           at (hb->noiseEnv (k), hb->nT, hb->noiseSlope[(size_t) k], j));
                    x.side[(size_t) k * (size_t) nT + (size_t) j] = lerp (at (ha->sideEnv (k), ha->nT, ha->sideSlope[(size_t) k], j),
                                                                          at (hb->sideEnv (k), hb->nT, hb->sideSlope[(size_t) k], j));
                }
                x.noiseSlope[(size_t) k] = lerp (ha->noiseSlope[(size_t) k], hb->noiseSlope[(size_t) k]);
                x.sideSlope[(size_t) k] = lerp (ha->sideSlope[(size_t) k], hb->sideSlope[(size_t) k]);
            }
            // partials: the strongest pairs first, within a semitone
            auto peak = [] (const Partial& p) { return p.env.empty() ? kFloorDb : *std::max_element (p.env.begin(), p.env.end()); };
            std::vector<int> usedB (hb->partials.size(), 0), partnerA (ha->partials.size(), -1);
            std::vector<int> orderA (ha->partials.size());
            for (size_t i = 0; i < orderA.size(); ++i) orderA[i] = (int) i;
            std::sort (orderA.begin(), orderA.end(), [&] (int i, int j) { return peak (ha->partials[(size_t) i]) > peak (ha->partials[(size_t) j]); });
            for (int i : orderA)
            {
                const auto& pa = ha->partials[(size_t) i];
                int best = -1; float bestD = 1.0f;
                for (size_t j = 0; j < hb->partials.size(); ++j)
                {
                    if (usedB[j]) continue;
                    const float d = std::abs (12.0f * std::log2 (std::max (1.0f, hb->partials[j].hz) / std::max (1.0f, pa.hz)));
                    if (d < bestD) { bestD = d; best = (int) j; }
                }
                if (best >= 0) { usedB[(size_t) best] = 1; partnerA[(size_t) i] = best; }
            }
            auto envOf = [&] (const Partial& p, int pnT, int j) { return at (p.env.data(), pnT, p.tailSlope, j); };
            for (size_t i = 0; i < ha->partials.size() && x.partials.size() < (size_t) kMaxPartials; ++i)
            {
                const auto& pa = ha->partials[i];
                Partial p;
                p.env.resize ((size_t) nT);
                if (partnerA[i] >= 0)
                {
                    const auto& pb = hb->partials[(size_t) partnerA[i]];
                    p.hz = pa.hz * std::pow (pb.hz / pa.hz, t);
                    p.glide = lerp (pa.glide, pb.glide);
                    p.glideMs = pa.glideMs * std::pow (pb.glideMs / pa.glideMs, t);
                    p.phase = t < 0.5f ? pa.phase : pb.phase;
                    p.pan = lerp (pa.pan, pb.pan);
                    p.tailSlope = lerp (pa.tailSlope, pb.tailSlope);
                    for (int j = 0; j < nT; ++j) p.env[(size_t) j] = lerp (envOf (pa, ha->nT, j), envOf (pb, hb->nT, j));
                }
                else
                {
                    p = pa;
                    p.env.resize ((size_t) nT);
                    for (int j = 0; j < nT; ++j) p.env[(size_t) j] = envOf (pa, ha->nT, j) + fadeA;
                }
                x.partials.push_back (std::move (p));
            }
            for (size_t j = 0; j < hb->partials.size() && x.partials.size() < (size_t) kMaxPartials; ++j)
            {
                if (usedB[j]) continue;
                Partial p = hb->partials[j];
                p.env.resize ((size_t) nT);
                for (int k = 0; k < nT; ++k) p.env[(size_t) k] = envOf (hb->partials[j], hb->nT, k) + fadeB;
                x.partials.push_back (std::move (p));
            }
            m.hits.push_back (std::move (x));
        }
        return m;
    }

    //==========================================================================
    // the fitted sounds (ResynthDrums.cpp, from ResynthDrumData.inl)
    enum class Bank { Break1 = 0, Break2, Tabla };
    int numSounds (Bank b);
    const Model& sound (Bank b, int index);
    const char* soundName (Bank b, int index);
    float soundLevel (Bank b, int index);              // a loudness estimate (dB), to sort strokes by
    // the tabla strokes of one bol ("Ghe Open", "Ghe Bend", "Na", "Ta", "Tin", "Taka"), quietest first
    const std::vector<int>& tablaGroup (const std::string& bol);
}
