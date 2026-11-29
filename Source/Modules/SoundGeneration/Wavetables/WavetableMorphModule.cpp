#include "WavetableMorphModule.h"
#include "WavetableModule.h"
#include "../../Shared/AntiAlias.h"
#include "../../../Engine/PluginProcessor.h"
#include "../../../Plugins/Host/HostedPlugin.h"
#include "../../../Plugins/Host/PluginCatalog.h"
#include "../../../Platform/AndroidDocuments.h"
#include <complex>
#include <numeric>

using namespace aquanode;

// the built-in tables (Plugins/Vita/PluginVita.cpp), and the Filter Table EQ's door for tables
int aqBuiltinTableCount(int group);
std::string aqBuiltinTableName(int group, int i);
std::vector<float> aqBuiltinTable(int group, int i, uint32_t seed, std::string& name);
juce::String aqFilterTableLoadFrames(aquanode::SynthModule&, const std::vector<float>& frames, const juce::String& name);

//==============================================================================
// the morphs
//==============================================================================
namespace aquanode::tablemorph
{
    using cd = std::complex<double>;
    constexpr int kBins = kFrame / 2;          // harmonics 1 .. kBins - 1 (one cycle a frame)

    const juce::StringArray& modeNames()
    {
        static const juce::StringArray names{ "Crossfade", "Spectral", "Log Spectral", "Cepstral", "Partial",
                                               "Difference", "Spectral Difference", "Ring", "Spectral Peak",
                                               "Spectral Min", "Odd A / Even B" };
        return names;
    }

    // radix 2, in place; inverse scaled by 1 / n
    static void fft(std::vector<cd>& a, bool inverse)
    {
        const size_t n = a.size();
        for (size_t i = 1, j = 0; i < n; ++i)
        {
            size_t bit = n >> 1;
            for (; j & bit; bit >>= 1) j ^= bit;
            j ^= bit;
            if (i < j) std::swap(a[i], a[j]);
        }
        for (size_t len = 2; len <= n; len <<= 1)
        {
            const double ang = juce::MathConstants<double>::twoPi / (double)len * (inverse ? 1.0 : -1.0);
            const cd wl(std::cos(ang), std::sin(ang));
            for (size_t i = 0; i < n; i += len)
            {
                cd w(1.0, 0.0);
                for (size_t k = 0; k < len / 2; ++k)
                {
                    const cd u = a[i + k], v = a[i + k + len / 2] * w;
                    a[i + k] = u + v;
                    a[i + k + len / 2] = u - v;
                    w *= wl;
                }
            }
        }
        if (inverse)
            for (auto& x : a) x /= (double)n;
    }

    // one frame's harmonics (bins 0 .. kBins)
    static void spectrumOf(const float* x, std::vector<cd>& spec)
    {
        std::vector<cd> a((size_t)kFrame);
        for (int i = 0; i < kFrame; ++i) a[(size_t)i] = cd(x[i], 0.0);
        fft(a, false);
        spec.assign(a.begin(), a.begin() + kBins + 1);
    }

    // harmonics 1 .. maxHarm of spec into a frame of `size` samples (DC and the top left out)
    static void frameOf(const std::vector<cd>& spec, float* out, int size = kFrame, int maxHarm = kBins - 1)
    {
        const int half = size / 2;
        maxHarm = juce::jmin(maxHarm, half - 1, (int)spec.size() - 1);
        std::vector<cd> a((size_t)size, cd(0.0, 0.0));
        const double scale = (double)size / (double)kFrame;
        for (int k = 1; k <= maxHarm; ++k)
        {
            a[(size_t)k] = spec[(size_t)k] * scale;
            a[(size_t)(size - k)] = std::conj(spec[(size_t)k]) * scale;
        }
        fft(a, true);
        for (int i = 0; i < size; ++i) out[i] = (float)a[(size_t)i].real();
    }

    static double wrapPi(double x)
    {
        x = std::fmod(x + juce::MathConstants<double>::pi, juce::MathConstants<double>::twoPi);
        if (x < 0.0) x += juce::MathConstants<double>::twoPi;
        return x - juce::MathConstants<double>::pi;
    }

    // magnitude and phase t of the way from a to b (the phase the short way round). A partial
    // that is next to nothing (under `quiet`) has no phase worth going to: the other one's is kept -
    // or a loud partial would turn towards the phase of rounding noise
    static cd blendPolar(cd a, cd b, double ma, double mb, double t, double quiet)
    {
        const double m = ma + (mb - ma) * t;
        if (ma <= quiet) return std::polar(m, std::arg(b));
        if (mb <= quiet) return std::polar(m, std::arg(a));
        const double pa = std::arg(a);
        return std::polar(m, pa + wrapPi(std::arg(b) - pa) * t);
    }

    // the spectral envelope in log magnitude: a cepstrum taken along a log-frequency axis (every
    // octave as many points - a saw's steady slope stays a slope), its low quefrencies kept
    static std::vector<double> envelopeOf(const std::vector<double>& logMag)
    {
        constexpr int M = 512;
        const double lnTop = std::log((double)(kBins - 1));
        std::vector<cd> c((size_t)(2 * M));
        for (int j = 0; j < M; ++j)
        {
            const double k = std::exp(lnTop * j / (M - 1));
            const int k0 = juce::jlimit(1, kBins - 1, (int)k), k1 = juce::jmin(kBins - 1, k0 + 1);
            const double v = logMag[(size_t)k0] + (logMag[(size_t)k1] - logMag[(size_t)k0]) * (k - k0);
            c[(size_t)j] = cd(v, 0.0);
            c[(size_t)(2 * M - 1 - j)] = cd(v, 0.0);   // (mirrored: no jump at either end)
        }
        fft(c, true);
        constexpr int keep = 28;
        for (int q = 0; q < 2 * M; ++q)
        {
            const int dq = juce::jmin(q, 2 * M - q);
            c[(size_t)q] *= dq < keep ? 0.5 + 0.5 * std::cos(juce::MathConstants<double>::pi * dq / keep) : 0.0;
        }
        fft(c, false);
        std::vector<double> env((size_t)kBins + 1);
        for (int k = 1; k < kBins; ++k)
        {
            const double u = std::log((double)k) / lnTop * (M - 1);
            const int j0 = juce::jlimit(0, M - 1, (int)u), j1 = juce::jmin(M - 1, j0 + 1);
            env[(size_t)k] = c[(size_t)j0].real() + (c[(size_t)j1].real() - c[(size_t)j0].real()) * (u - j0);
        }
        env[0] = env[1];
        env[(size_t)kBins] = env[(size_t)kBins - 1];
        return env;
    }

    // frame f of a table of n frames, at position x (0 .. 1) along it: its neighbours crossfaded
    static void frameAt(const std::vector<float>& table, double x, float* out)
    {
        const int n = (int)(table.size() / (size_t)kFrame);
        if (n <= 0) { std::fill(out, out + kFrame, 0.0f); return; }
        const double fp = juce::jlimit(0.0, 1.0, x) * (double)(n - 1);
        const int f0 = juce::jlimit(0, n - 1, (int)fp), f1 = juce::jmin(n - 1, f0 + 1);
        const float m = (float)(fp - f0);
        const float* a = table.data() + (size_t)f0 * kFrame;
        const float* b = table.data() + (size_t)f1 * kFrame;
        for (int i = 0; i < kFrame; ++i) out[i] = a[i] + (b[i] - a[i]) * m;
    }

    static void morphFrame(const float* a, const float* b, int mode, double t, float* out)
    {
        if (mode == Crossfade || mode == Difference || mode == Ring)
        {
            if (mode == Crossfade)
                for (int i = 0; i < kFrame; ++i) out[i] = (float)(a[i] + (b[i] - a[i]) * t);
            else if (mode == Difference)
                for (int i = 0; i < kFrame; ++i) out[i] = (float)(a[i] - b[i] * t);
            else
            {
                // A times B (their harmonics' sums and differences), brought to A's level, blended in
                double ea = 0.0, er = 0.0;
                std::vector<double> r((size_t)kFrame);
                for (int i = 0; i < kFrame; ++i) { r[(size_t)i] = (double)a[i] * b[i]; ea += (double)a[i] * a[i]; er += r[(size_t)i] * r[(size_t)i]; }
                const double g = er > 1.0e-18 ? std::sqrt(ea / er) : 0.0;
                for (int i = 0; i < kFrame; ++i) out[i] = (float)(a[i] * (1.0 - t) + r[(size_t)i] * g * t);
            }
            return;
        }

        std::vector<cd> A, B;
        spectrumOf(a, A);
        spectrumOf(b, B);
        std::vector<cd> R((size_t)kBins + 1, cd(0.0, 0.0));
        std::vector<double> ma((size_t)kBins + 1), mb((size_t)kBins + 1);
        double peak = 0.0;
        for (int k = 0; k <= kBins; ++k)
        {
            ma[(size_t)k] = std::abs(A[(size_t)k]);
            mb[(size_t)k] = std::abs(B[(size_t)k]);
            peak = juce::jmax(peak, ma[(size_t)k], mb[(size_t)k]);
        }
        const double floor = juce::jmax(1.0e-9, peak * 1.0e-5);   // (-100 dB under the loudest harmonic)
        const double quiet = juce::jmax(1.0e-9, peak * 1.0e-4);   // (-80 dB: a phase not worth following)

        switch (mode)
        {
        case Spectral:
            for (int k = 1; k < kBins; ++k)
                R[(size_t)k] = blendPolar(A[(size_t)k], B[(size_t)k], ma[(size_t)k], mb[(size_t)k], t, quiet);
            break;

        case LogSpectral:
            for (int k = 1; k < kBins; ++k)
            {
                const double la = std::log(ma[(size_t)k] + floor), lb = std::log(mb[(size_t)k] + floor);
                const double m = juce::jmax(0.0, std::exp(la + (lb - la) * t) - floor);
                const cd dir = blendPolar(A[(size_t)k], B[(size_t)k], ma[(size_t)k], mb[(size_t)k], t, quiet) / juce::jmax(1.0e-30, ma[(size_t)k] + (mb[(size_t)k] - ma[(size_t)k]) * t);
                R[(size_t)k] = dir * m;
            }
            break;

        case Cepstral:
        {
            // A's harmonics with B's spectral envelope in place of its own, by t
            std::vector<double> la((size_t)kBins + 1), lb((size_t)kBins + 1);
            for (int k = 0; k <= kBins; ++k)
            {
                la[(size_t)k] = std::log(ma[(size_t)k] + floor);
                lb[(size_t)k] = std::log(mb[(size_t)k] + floor);
            }
            const auto ea = envelopeOf(la), eb = envelopeOf(lb);
            for (int k = 1; k < kBins; ++k)
            {
                const double m = juce::jmax(0.0, std::exp(la[(size_t)k] + (eb[(size_t)k] - ea[(size_t)k]) * t) - floor);
                R[(size_t)k] = ma[(size_t)k] > 1.0e-12 ? A[(size_t)k] / ma[(size_t)k] * m : cd(m, 0.0);
            }
            break;
        }

        case Partial:
        {
            // the strongest partials of each, paired by rank: each one travels from its harmonic
            // in A to its partner's in B (in pitch), its level and phase going over too; the
            // rest crossfades
            static constexpr int kPartials = 48;   // (static: the lambda below uses it without capturing - MSVC wants that)
            auto strongest = [](const std::vector<double>& m)
                {
                    std::vector<int> idx;
                    for (int k = 1; k < kBins / 2; ++k) idx.push_back(k);
                    const int n = juce::jmin(kPartials, (int)idx.size());
                    std::partial_sort(idx.begin(), idx.begin() + n, idx.end(), [&m](int x, int y) { return m[(size_t)x] > m[(size_t)y]; });
                    idx.resize((size_t)n);
                    return idx;
                };
            const auto pa = strongest(ma), pb = strongest(mb);
            std::vector<char> usedA((size_t)kBins + 1, 0), usedB((size_t)kBins + 1, 0);
            for (size_t r = 0; r < pa.size() && r < pb.size(); ++r)
            {
                const int ha = pa[r], hb = pb[r];
                if (ma[(size_t)ha] < floor && mb[(size_t)hb] < floor) continue;
                usedA[(size_t)ha] = usedB[(size_t)hb] = 1;
                const double h = std::exp(std::log((double)ha) * (1.0 - t) + std::log((double)hb) * t);
                const int k = juce::jlimit(1, kBins - 1, (int)std::lround(h));
                R[(size_t)k] += blendPolar(A[(size_t)ha], B[(size_t)hb], ma[(size_t)ha], mb[(size_t)hb], t, quiet);
            }
            for (int k = 1; k < kBins; ++k)
                R[(size_t)k] += (usedA[(size_t)k] ? cd() : A[(size_t)k]) * (1.0 - t) + (usedB[(size_t)k] ? cd() : B[(size_t)k]) * t;
            break;
        }

        case SpectralDifference:
            for (int k = 1; k < kBins; ++k)
            {
                const double m = juce::jmax(0.0, ma[(size_t)k] - mb[(size_t)k] * t);
                R[(size_t)k] = ma[(size_t)k] > 1.0e-12 ? A[(size_t)k] / ma[(size_t)k] * m : cd();
            }
            break;

        case SpectralMax:
            for (int k = 1; k < kBins; ++k)
            {
                const double mbt = mb[(size_t)k] * t;
                R[(size_t)k] = mbt > ma[(size_t)k] ? B[(size_t)k] * t : A[(size_t)k];
            }
            break;

        case SpectralMin:
            for (int k = 1; k < kBins; ++k)
            {
                const double target = juce::jmin(ma[(size_t)k], mb[(size_t)k]);
                const double m = ma[(size_t)k] + (target - ma[(size_t)k]) * t;
                R[(size_t)k] = ma[(size_t)k] > 1.0e-12 ? A[(size_t)k] / ma[(size_t)k] * m : cd();
            }
            break;

        case OddEven:
        default:
            // odd harmonics stay A's; the even ones go over to B's
            for (int k = 1; k < kBins; ++k)
                R[(size_t)k] = (k % 2 == 1) ? A[(size_t)k] : A[(size_t)k] * (1.0 - t) + B[(size_t)k] * t;
            break;
        }
        frameOf(R, out);
    }

    std::vector<float> morph(const std::vector<float>& a, const std::vector<float>& b, int mode, float morph01, float across01)
    {
        const int na = (int)(a.size() / (size_t)kFrame), nb = (int)(b.size() / (size_t)kFrame);
        if (na <= 0 && nb <= 0) return {};
        if (na <= 0) return b;
        if (nb <= 0) return a;
        const int n = juce::jmin(kMaxFrames, juce::jmax(na, nb));
        std::vector<float> out((size_t)n * kFrame);
        std::vector<float> fa((size_t)kFrame), fb((size_t)kFrame);
        mode = juce::jlimit(0, (int)kNumModes - 1, mode);
        for (int f = 0; f < n; ++f)
        {
            const double x = n > 1 ? (double)f / (double)(n - 1) : 0.0;
            frameAt(a, x, fa.data());
            frameAt(b, x, fb.data());
            const double t = n > 1 ? juce::jlimit(0.0, 1.0, (double)morph01 + (x - (double)morph01) * (double)across01)
                : juce::jlimit(0.0, 1.0, (double)morph01);   // (one frame: nothing to run across)
            float* o = out.data() + (size_t)f * kFrame;
            morphFrame(fa.data(), fb.data(), mode, t, o);
            // no DC: a frame the morph pushed off centre would thump at every note
            const double mean = std::accumulate(o, o + kFrame, 0.0) / kFrame;
            for (int i = 0; i < kFrame; ++i) o[i] -= (float)mean;
        }
        float peak = 0.0f;
        for (auto v : out) peak = juce::jmax(peak, std::abs(v));
        if (peak > 1.0e-6f)
            for (auto& v : out) v *= 0.95f / peak;
        return out;
    }

    std::vector<float> framesFrom(const juce::AudioBuffer<float>& audio, int frameSize)
    {
        const int len = audio.getNumSamples();
        if (len <= 0 || audio.getNumChannels() <= 0) return {};
        frameSize = juce::jlimit(16, 8192, frameSize);
        int frames = len / frameSize;
        if (frames <= 0) { frames = 1; frameSize = len; }
        const int n = juce::jmin(kMaxFrames, frames);
        std::vector<float> out((size_t)n * kFrame);
        std::vector<float> mono((size_t)frameSize);
        for (int f = 0; f < n; ++f)
        {
            const int src = n > 1 ? (int)std::lround((double)f * (frames - 1) / (n - 1)) : 0;   // (evenly picked, when there are too many)
            for (int i = 0; i < frameSize; ++i)
            {
                float s = 0.0f;
                for (int c = 0; c < audio.getNumChannels(); ++c) s += audio.getSample(c, src * frameSize + i);
                mono[(size_t)i] = s / (float)audio.getNumChannels();
            }
            float* o = out.data() + (size_t)f * kFrame;
            if (frameSize == kFrame)
                std::copy(mono.begin(), mono.end(), o);
            else
                for (int i = 0; i < kFrame; ++i)   // (one cycle to 2048 samples: read around it)
                {
                    const double p = (double)i * frameSize / kFrame;
                    const int i0 = (int)p, i1 = (i0 + 1) % frameSize;
                    const float m = (float)(p - i0);
                    o[i] = mono[(size_t)i0] + (mono[(size_t)i1] - mono[(size_t)i0]) * m;
                }
        }
        return out;
    }

    std::shared_ptr<const Playable> playable(const std::vector<float>& frames)
    {
        auto p = std::make_shared<Playable>();
        p->numFrames = (int)(frames.size() / (size_t)kFrame);
        if (p->numFrames <= 0) return p;
        for (int L = 0; L < Playable::kLevels; ++L)
            p->data[L].resize((size_t)p->numFrames * (size_t)Playable::sizeOf(L));
        std::vector<cd> spec;
        for (int f = 0; f < p->numFrames; ++f)
        {
            const float* x = frames.data() + (size_t)f * kFrame;
            std::copy(x, x + kFrame, p->data[0].data() + (size_t)f * kFrame);   // (level 0: as it is)
            spectrumOf(x, spec);
            for (int L = 1; L < Playable::kLevels; ++L)
                frameOf(spec, p->data[L].data() + (size_t)f * (size_t)Playable::sizeOf(L), Playable::sizeOf(L), Playable::harmonicsOf(L));
        }
        return p;
    }
}

using namespace aquanode::tablemorph;

//==============================================================================
ModuleDescriptor WavetableMorphModule::descriptor()
{
    ModuleDescriptor d;
    d.typeId = "osc.wavetablemorph";
    d.displayName = "Wavetable Morph";
    d.description =
        "Two wavetables in, one made of them out. A and B: Load a file, or a Built-in table (Vita's, Massif's, or a new "
        "one from a generator). Blend says how they meet: Crossfade; Spectral (each harmonic's level and phase); Log "
        "Spectral (smoother, kind to formants); Cepstral (A's harmonics through B's spectral envelope); Partial (the "
        "strongest partials travel from where they sit in A to where they sit in B, with their phases - as Camel Audio's "
        "Cameleon 5000 morphed); Difference (A minus B); Spectral Difference; Ring (A times B); Spectral Peak / Min; "
        "Odd A / Even B. Morph: how far towards B. Across: the morph runs across the table instead - the first frame A, "
        "the last B - so Position scans the morph, and a cable onto Position moves it. Listen: the result, A or B. Save "
        "writes the result as a WAV (2048-sample frames); Send to puts it into a Wavetable, a Filter Table EQ, another "
        "Wavetable Morph (as its A or B) or a plugin that takes tables (Vita, Massif, AlphaBeta, PhizmOsc). High notes "
        "play frames with fewer harmonics while CPU > Anti-alias is on.";
    d.section = ModuleSection::Oscillator;
    d.sidebarOrder = 16;
    d.searchKeywords = "wavetable morph blend cepstral spectral partial cameleon resynthesis difference";
    d.sockets = {
        modIn("fmIn",      "FM In"),
        modIn("envIn",     "Env In"),
        midiIn("addMidiIn", "Add MIDI In"),
        audioOut("audioOut",  "Audio Out")
    };
    d.params = {
        makeRotary("volume",   "Volume",   0.0f, 1.0f, 0.8f, 0),
        makeRotary("position", "Position", 0.0f, 100.0f, 0.0f, 0, "%"),
        makeRotary("morph",    "Morph",    0.0f, 100.0f, 50.0f, 0, "%").noMod(),
        makeRotary("across",   "Across",   0.0f, 100.0f, 0.0f, 1, "%").noMod(),
        makeCombo("mode",     "Blend",    modeNames(), (int)Spectral, 1, 2).noMod(),
        makeCombo("listen",   "Listen",   { "Result", "A", "B" }, 0, 1, 2).noMod(),
        makeCombo("frameSize", "File Frame", { "256", "512", "1024", "2048" }, 3, 2, 2).noMod(),
        makeRotary("voices",   "Voices",   1.0f, (float)kMaxVoices, (float)kMaxVoices, 2, {}, false, 1.0f).noMod(),
        makeRotary("glide",    "Glide",    0.0f, 1000.0f, 0.0f, 2, "ms").visibleWhen("voices", 1.0f),
        makeButton("loadA",    "Load A", 3, 1),
        makeButton("builtInA", "Built-in A", 3, 1),
        makeButton("loadB",    "Load B", 3, 1),
        makeButton("builtInB", "Built-in B", 3, 1),
        makeButton("save",     "Save", 4, 2),
        makeButton("sendTo",   "Send to", 4, 2)
    };
    return d;
}

WavetableMorphModule::WavetableMorphModule()
{
    startTimerHz(20);
}

WavetableMorphModule::~WavetableMorphModule()
{
    stopTimer();
}

//==============================================================================
void WavetableMorphModule::setBuiltIn(int slot, int group, int index, juce::uint32 seed)
{
    std::string name;
    auto frames = aqBuiltinTable(group, index, seed, name);
    if (frames.empty()) return;
    auto& s = slot == 0 ? srcA : srcB;
    s.frames = std::make_shared<const std::vector<float>>(std::move(frames));
    s.name = juce::String(name);
    s.group = group; s.index = index; s.seed = seed;
    needsDefaults = false;
    stateChanged();
    requestBuild();
}

void WavetableMorphModule::setFrames(int slot, std::vector<float> frames, const juce::String& name)
{
    if (frames.size() < (size_t)kFrame) return;
    frames.resize(juce::jmin((size_t)kMaxFrames, frames.size() / (size_t)kFrame) * (size_t)kFrame);
    auto& s = slot == 0 ? srcA : srcB;
    s.frames = std::make_shared<const std::vector<float>>(std::move(frames));
    s.name = name;
    s.group = -1; s.index = 0; s.seed = 0;
    needsDefaults = false;
    stateChanged();
    requestBuild();
}

int WavetableMorphModule::framesShown() const
{
    const int l = juce::roundToInt(getParameter("listen"));
    const auto& t = l == lA ? srcA.frames : l == lB ? srcB.frames : made;
    return t != nullptr ? (int)(t->size() / (size_t)kFrame) : 0;
}

juce::String WavetableMorphModule::shownName() const
{
    const int l = juce::roundToInt(getParameter("listen"));
    if (l == lA) return srcA.name;
    if (l == lB) return srcB.name;
    if (srcA.frames == nullptr || srcB.frames == nullptr) return srcA.frames != nullptr ? srcA.name : srcB.name;
    return srcA.name + " x " + srcB.name;
}

namespace
{
    struct Built
    {
        std::shared_ptr<const std::vector<float>> result;
        std::shared_ptr<const Playable> a, b, r;
    };

    Built buildTables(std::shared_ptr<const std::vector<float>> a, std::shared_ptr<const std::vector<float>> b,
        bool playA, bool playB, int mode, float morph01, float across01)
    {
        Built out;
        static const std::vector<float> none;
        out.result = std::make_shared<const std::vector<float>>(morph(a != nullptr ? *a : none, b != nullptr ? *b : none, mode, morph01, across01));
        out.r = playable(*out.result);
        if (playA && a != nullptr) out.a = playable(*a);
        if (playB && b != nullptr) out.b = playable(*b);
        return out;
    }
}

void WavetableMorphModule::rebuildNow()
{
    const auto built = buildTables(srcA.frames, srcB.frames, true, true, juce::roundToInt(getParameter("mode")),
        getParameter("morph") * 0.01f, getParameter("across") * 0.01f);
    builtFor = ++wanted;
    install(built.result, built.a, built.b, built.r);
}

void WavetableMorphModule::requestBuild()
{
    ++wanted;
    if (building)
        return;   // (the worker's handover starts the next one)
    building = true;
    const int gen = wanted;
    auto a = srcA.frames, b = srcB.frames;
    // A's and B's own playing copies only when they are new
    const bool newA = playA == nullptr || a == nullptr || playA->numFrames != (int)(a->size() / (size_t)kFrame) || builtA != a;
    const bool newB = playB == nullptr || b == nullptr || playB->numFrames != (int)(b->size() / (size_t)kFrame) || builtB != b;
    const int mode = juce::roundToInt(getParameter("mode"));
    const float m = getParameter("morph") * 0.01f, ac = getParameter("across") * 0.01f;
    juce::WeakReference<SynthModule> weak(this);
    juce::Thread::launch([a, b, newA, newB, mode, m, ac, gen, weak]
        {
            auto built = std::make_shared<Built>(buildTables(a, b, newA, newB, mode, m, ac));
            juce::MessageManager::callAsync([weak, built, gen, a, b, newA, newB]
                {
                    auto* self = dynamic_cast<WavetableMorphModule*> (weak.get());
                    if (self == nullptr) return;
                    self->building = false;
                    self->builtFor = gen;
                    // (A or B changed again meanwhile: their copies wait for the next build)
                    self->install(built->result, newA && self->srcA.frames == a ? built->a : nullptr,
                        newB && self->srcB.frames == b ? built->b : nullptr, built->r);
                    if (self->wanted != gen)
                        self->requestBuild();   // (a knob moved while it was made)
                });
        });
}

void WavetableMorphModule::install(std::shared_ptr<const std::vector<float>> result, std::shared_ptr<const Playable> a,
    std::shared_ptr<const Playable> b, std::shared_ptr<const Playable> r)
{
    made = std::move(result);
    auto keep = [this](std::shared_ptr<const Playable>& slot, std::shared_ptr<const Playable> next)
        {
            retire(slot);
            slot = std::move(next);
        };
    if (a != nullptr) { keep(playA, a); builtA = srcA.frames; }
    if (b != nullptr) { keep(playB, b); builtB = srcB.frames; }
    keep(playR, r);
    choosePlaying();
}

void WavetableMorphModule::retire(const std::shared_ptr<const Playable>& t)
{
    // (kept here until nothing else has it: the audio thread may still be playing it)
    if (t != nullptr && std::find(retired.begin(), retired.end(), t) == retired.end())
        retired.push_back(t);
}

void WavetableMorphModule::choosePlaying()
{
    const int l = juce::roundToInt(getParameter("listen"));
    auto p = l == lA ? playA : l == lB ? playB : playR;
    {
        const juce::SpinLock::ScopedLockType sl(swapLock);
        retire(pending);
        pending = p;
        pendingSwap = true;
    }
}

void WavetableMorphModule::timerCallback()
{
    if (needsDefaults)
    {
        // a new module: Vita's Basic Shapes into Vowels, to start from something
        needsDefaults = false;
        int vowels = 1;
        for (int i = 0; i < aqBuiltinTableCount(0); ++i)
            if (aqBuiltinTableName(0, i) == "Vowels") vowels = i;
        std::string name;
        auto a = aqBuiltinTable(0, 0, 1, name);
        if (!a.empty()) { srcA.frames = std::make_shared<const std::vector<float>>(std::move(a)); srcA.name = juce::String(name); srcA.group = 0; srcA.index = 0; srcA.seed = 1; }
        auto b = aqBuiltinTable(0, vowels, 1, name);
        if (!b.empty()) { srcB.frames = std::make_shared<const std::vector<float>>(std::move(b)); srcB.name = juce::String(name); srcB.group = 0; srcB.index = vowels; srcB.seed = 1; }
        stateChanged();
        rebuildNow();
    }
    // a knob moved (by hand, a recall, a preset): the result again / the other table plays
    const float m = getParameter("morph"), ac = getParameter("across");
    const int mode = juce::roundToInt(getParameter("mode")), l = juce::roundToInt(getParameter("listen"));
    if (seenMorph >= 0.0f && (m != seenMorph || ac != seenAcross || mode != seenMode))
        requestBuild();
    if (seenListen >= 0 && l != seenListen)
        choosePlaying();
    seenMorph = m; seenAcross = ac; seenMode = mode; seenListen = l;
    // tables the audio thread is done with go here
    retired.erase(std::remove_if(retired.begin(), retired.end(), [](const auto& t) { return t == nullptr || t.use_count() <= 1; }), retired.end());
}

//==============================================================================
// the state: built-in tables by what makes them, the others as FLAC
namespace
{
    juce::String encodeFrames(const std::vector<float>& frames)
    {
        juce::MemoryBlock data;
        {
            juce::AudioBuffer<float> buf(1, (int)frames.size());
            std::copy(frames.begin(), frames.end(), buf.getWritePointer(0));
            std::unique_ptr<juce::OutputStream> out = std::make_unique<juce::MemoryOutputStream>(data, false);
            juce::FlacAudioFormat flac;
            const auto options = juce::AudioFormatWriterOptions{}.withSampleRate(48000.0).withNumChannels(1).withBitsPerSample(24);
            if (auto writer = flac.createWriterFor(out, options))
                writer->writeFromAudioSampleBuffer(buf, 0, buf.getNumSamples());
        }
        return data.toBase64Encoding();
    }

    std::vector<float> decodeFrames(const juce::String& text)
    {
        juce::MemoryBlock data;
        if (!data.fromBase64Encoding(text) || data.getSize() == 0) return {};
        juce::FlacAudioFormat flac;
        std::unique_ptr<juce::AudioFormatReader> reader(flac.createReaderFor(new juce::MemoryInputStream(data, false), true));
        if (reader == nullptr || reader->lengthInSamples <= 0) return {};
        juce::AudioBuffer<float> buf(1, (int)reader->lengthInSamples);
        reader->read(&buf, 0, buf.getNumSamples(), 0, true, false);
        return std::vector<float>(buf.getReadPointer(0), buf.getReadPointer(0) + buf.getNumSamples());
    }
}

void WavetableMorphModule::stateChanged()
{
    juce::XmlElement root("WTMORPH");
    for (int slot = 0; slot < 2; ++slot)
    {
        const auto& s = source(slot);
        if (s.frames == nullptr) continue;
        auto* e = root.createNewChildElement(slot == 0 ? "A" : "B");
        e->setAttribute("name", s.name);
        if (s.group >= 0)
        {
            e->setAttribute("group", s.group);
            e->setAttribute("index", s.index);
            e->setAttribute("seed", (int)s.seed);
        }
        else
            e->addTextElement(encodeFrames(*s.frames));
    }
    savedText = root.getNumChildElements() > 0 ? root.toString(juce::XmlElement::TextFormat().singleLine().withoutHeader()) : juce::String();
}

void WavetableMorphModule::loadCustomState(const juce::String& text)
{
    auto xml = juce::parseXML(text);
    if (xml == nullptr || !xml->hasTagName("WTMORPH"))
        return;   // (nothing stored: the defaults, as for a new one)
    srcA = {}; srcB = {};
    for (int slot = 0; slot < 2; ++slot)
        if (auto* e = xml->getChildByName(slot == 0 ? "A" : "B"))
        {
            auto& s = slot == 0 ? srcA : srcB;
            s.name = e->getStringAttribute("name");
            if (e->hasAttribute("group"))
            {
                s.group = e->getIntAttribute("group");
                s.index = e->getIntAttribute("index");
                s.seed = (juce::uint32)e->getIntAttribute("seed");
                std::string name;
                auto frames = aqBuiltinTable(s.group, s.index, s.seed, name);
                if (!frames.empty()) s.frames = std::make_shared<const std::vector<float>>(std::move(frames));
            }
            else
            {
                auto frames = decodeFrames(e->getAllSubText().trim());
                frames.resize(frames.size() / (size_t)kFrame * (size_t)kFrame);
                if (!frames.empty()) s.frames = std::make_shared<const std::vector<float>>(std::move(frames));
            }
        }
    needsDefaults = false;
    savedText = text;
    rebuildNow();   // (at once: a render of the patch plays it from the start)
}

//==============================================================================
// the audio thread
void WavetableMorphModule::blockStart()
{
    const juce::SpinLock::ScopedTryLockType sl(swapLock);
    if (sl.isLocked() && pendingSwap)
    {
        playing = pending;
        pendingSwap = false;
    }
}

float WavetableMorphModule::readFrame(const Playable& t, int level, int frame, double phase01) const
{
    const int size = Playable::sizeOf(level);
    const float* d = t.frame(level, frame);
    const double pos = phase01 * size;
    const int i0 = juce::jlimit(0, size - 1, (int)pos);
    const int i1 = (i0 + 1) & (size - 1);
    const float frac = (float)(pos - i0);
    return d[i0] + (d[i1] - d[i0]) * frac;
}

void WavetableMorphModule::processVoiceSample(int v, const StereoFrame* inputs, StereoFrame* outputs)
{
    const float voiceGain = pool.nextGain(v, sampleRate);
    outputs[0][0] = outputs[0][1] = 0.0f;
    if (pool.isSilent(v))
        return;

    const double freq = midiNoteToHz((double)(glide.next(v, glideMillis(), isMonoVoice(), !pool.isMuted(v), sampleRate) + pitchBendSemitones()));
    phase[v] += freq / sampleRate;
    phase[v] -= std::floor(phase[v]);

    const auto* t = playing.get();
    if (t == nullptr || t->numFrames <= 0)
        return;

    double rp = phase[v] + (double)inputs[0][0];   // FM In
    rp -= std::floor(rp);

    const float posNorm = juce::jlimit(0.0f, 1.0f, param(pPosition) * 0.01f + mpeSlideOffset(v, pPosition));
    if (v == 0 || gate.isOn(v) || !uiVoiceShown)
    {
        uiPosition.store(posNorm, std::memory_order_relaxed);
        uiVoiceShown = true;
    }
    // the copy whose top harmonic stays under the top of the audio range (Anti-alias on)
    int level = 0;
    if (antiAliasOn())
    {
        const double room = 0.45 * sampleRate / juce::jmax(1.0, freq);
        while (level < Playable::kLevels - 1 && (double)Playable::harmonicsOf(level) > room)
            ++level;
    }
    const float fpos = posNorm * (float)(t->numFrames - 1);
    const int f0 = juce::jlimit(0, t->numFrames - 1, (int)fpos);
    const int f1 = juce::jmin(t->numFrames - 1, f0 + 1);
    const float mix = fpos - (float)f0;
    const float y = readFrame(*t, level, f0, rp) * (1.0f - mix) + readFrame(*t, level, f1, rp) * mix;

    const float gain = gate.next(v, isInputConnected(1), inputs[1][0], sampleRate);
    const float out = y * gain * param(pVolume) * voiceGain;
    outputs[0][0] = out;
    outputs[0][1] = out;
}

//==============================================================================
// the buttons
void WavetableMorphModule::uiButtonClicked(const juce::String& paramId)
{
    if (paramId == "loadA") loadFile(0);
    else if (paramId == "loadB") loadFile(1);
    else if (paramId == "builtInA") showBuiltInMenu(0);
    else if (paramId == "builtInB") showBuiltInMenu(1);
    else if (paramId == "save") saveResult();
    else if (paramId == "sendTo") showSendMenu();
}

void WavetableMorphModule::loadFile(int slot)
{
    chooser = std::make_unique<juce::FileChooser>(slot == 0 ? "Load wavetable A" : "Load wavetable B", juce::File(),
        "*.wav;*.aif;*.aiff;*.flac;*.ogg;*.mp3");
    juce::WeakReference<SynthModule> weak(this);
    chooser->launchAsync(juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
        [weak, slot](const juce::FileChooser& fc)
        {
            auto* self = dynamic_cast<WavetableMorphModule*> (weak.get());
            const auto url = fc.getURLResult();
            if (self == nullptr || url.isEmpty()) return;
            juce::MemoryBlock bytes;
            if (aqp::files::readDocument(url, bytes).isNotEmpty()) return;
            juce::AudioFormatManager formats;
            formats.registerBasicFormats();
            std::unique_ptr<juce::AudioFormatReader> reader(formats.createReaderFor(std::make_unique<juce::MemoryInputStream>(bytes, false)));
            if (reader == nullptr || reader->lengthInSamples <= 0) return;
            const int len = (int)juce::jmin((juce::int64)(kMaxFrames * 8192), reader->lengthInSamples);
            juce::AudioBuffer<float> audio((int)juce::jmax(1u, reader->numChannels), len);
            reader->read(&audio, 0, len, 0, true, true);
            static const int sizes[4] = { 256, 512, 1024, 2048 };
            const int fs = sizes[juce::jlimit(0, 3, juce::roundToInt(self->getParameter("frameSize")))];
            auto name = juce::URL::removeEscapeChars(url.getFileName()).upToLastOccurrenceOf(".", false, false);
            if (name.isEmpty()) name = slot == 0 ? "A" : "B";
            self->setFrames(slot, framesFrom(audio, fs), name);
        });
}

void WavetableMorphModule::showBuiltInMenu(int slot)
{
    juce::PopupMenu m;
    static const char* const groups[3] = { "Vita's Tables", "Massif's Tables", "Generate (a new one each time)" };
    for (int g = 0; g < 3; ++g)
    {
        juce::PopupMenu sub;
        for (int i = 0; i < aqBuiltinTableCount(g); ++i)
            sub.addItem(1 + g * 1000 + i, juce::String(aqBuiltinTableName(g, i)));
        m.addSubMenu(groups[g], sub);
    }
    juce::WeakReference<SynthModule> weak(this);
    m.showMenuAsync(juce::PopupMenu::Options(), [weak, slot](int r)
        {
            auto* self = dynamic_cast<WavetableMorphModule*>(weak.get());
            if (r <= 0 || self == nullptr) return;
            self->setBuiltIn(slot, (r - 1) / 1000, (r - 1) % 1000, (juce::uint32)juce::Random::getSystemRandom().nextInt(1 << 30));
        });
}

juce::MemoryBlock WavetableMorphModule::resultAsWav() const
{
    return made != nullptr ? plugins::tableAsWav(*made) : juce::MemoryBlock();
}

void WavetableMorphModule::saveResult()
{
    auto tell = [](const juce::String& text)
        {
            juce::NativeMessageBox::showMessageBoxAsync(juce::MessageBoxIconType::InfoIcon, "Wavetable Morph", text);
        };
    if (made == nullptr || made->empty()) { tell("There is nothing made yet: load A and B first."); return; }
    auto name = juce::File::createLegalFileName(shownName().isNotEmpty() ? shownName() : juce::String("Wavetable Morph"));
    const auto suggested = juce::File::getSpecialLocation(juce::File::userDocumentsDirectory).getNonexistentChildFile(name, ".wav", false);
    chooser = std::make_unique<juce::FileChooser>("Save the morphed wavetable (2048-sample frames)", suggested, "*.wav");
    juce::WeakReference<SynthModule> weak(this);
    chooser->launchAsync(juce::FileBrowserComponent::saveMode | juce::FileBrowserComponent::canSelectFiles
        | juce::FileBrowserComponent::warnAboutOverwriting,
        [weak, tell](const juce::FileChooser& fc)
        {
            auto* self = dynamic_cast<WavetableMorphModule*> (weak.get());
            const auto url = fc.getURLResult();
            if (self == nullptr || url.isEmpty()) return;
            const auto wav = self->resultAsWav();
            const auto problem = aqp::files::writeDocument(url, wav.getData(), wav.getSize());
            if (problem.isNotEmpty()) tell("The file could not be saved: " + problem + ".");
        });
}

std::vector<WavetableMorphModule::Target> WavetableMorphModule::sendTargets() const
{
    std::vector<Target> v;
    if (patch == nullptr) return v;
    std::map<juce::String, int> count, seen;
    auto labelOf = [](const ModuleInstance& inst) -> juce::String
        {
            const auto& type = inst.descriptor().typeId;
            if (type == "osc.wavetable" || type == "filter.filtertable" || type == "osc.wavetablemorph")
                return inst.descriptor().displayName;
            if (auto* h = dynamic_cast<plugins::HostedPluginModule*> (inst.dsp.get()))
            {
                juce::String where;
                if (plugins::tableReceiverFor(h->getSpec().pluginId, &where) != nullptr)
                    return inst.descriptor().displayName + " (" + where + ")";
            }
            return {};
        };
    const auto ids = patch->getModuleIds();
    for (int id : ids)
        if (auto* inst = patch->getInstance(id); inst != nullptr && inst->dsp.get() != this)
            if (const auto l = labelOf(*inst); l.isNotEmpty()) ++count[l];
    for (int id : ids)
    {
        auto* inst = patch->getInstance(id);
        if (inst == nullptr || inst->dsp.get() == this) continue;
        auto l = labelOf(*inst);
        if (l.isEmpty()) continue;
        if (count[l] > 1) l << " " << ++seen[l];
        if (inst->descriptor().typeId == "osc.wavetablemorph")
        {
            v.push_back({ l + " - as A", id, 0 });
            v.push_back({ l + " - as B", id, 1 });
        }
        else
            v.push_back({ l, id, 0 });
    }
    return v;
}

juce::String WavetableMorphModule::sendTo(const Target& target)
{
    if (made == nullptr || made->empty()) return "nothing is made yet";
    auto* inst = patch != nullptr ? patch->getInstance(target.moduleId) : nullptr;
    if (inst == nullptr) return "that module is gone";
    const auto name = shownName().isNotEmpty() ? shownName() : juce::String("Wavetable Morph");
    const auto& type = inst->descriptor().typeId;
    if (auto* w = dynamic_cast<WavetableModule*> (inst->dsp.get()))
    {
        w->loadFrames(*made, name);
        return {};
    }
    if (type == "filter.filtertable")
        return aqFilterTableLoadFrames(*inst->dsp, *made, name);
    if (auto* other = dynamic_cast<WavetableMorphModule*> (inst->dsp.get()))
    {
        other->setFrames(target.slot, *made, name);
        return {};
    }
    if (auto* h = dynamic_cast<plugins::HostedPluginModule*> (inst->dsp.get()))
        if (auto* take = plugins::tableReceiverFor(h->getSpec().pluginId))
            if (auto* p = h->getPlugin())
                return (*take) (*p, *made, name);
    return "that module takes no tables";
}

void WavetableMorphModule::showSendMenu()
{
    const auto targets = sendTargets();
    juce::PopupMenu m;
    if (targets.empty())
        m.addItem(-1, "Nothing in the patch takes a table (a Wavetable, a Filter Table EQ, another Wavetable Morph, "
            "Vita, Massif, AlphaBeta or PhizmOsc)", false);
    for (size_t i = 0; i < targets.size(); ++i)
        m.addItem((int)i + 1, targets[i].label);
    juce::WeakReference<SynthModule> weak(this);
    m.showMenuAsync(juce::PopupMenu::Options(), [weak, targets](int r)
        {
            auto* self = dynamic_cast<WavetableMorphModule*>(weak.get());
            if (self == nullptr || r <= 0 || r > (int)targets.size()) return;
            const auto problem = self->sendTo(targets[(size_t)r - 1]);
            if (problem.isNotEmpty())
                juce::NativeMessageBox::showMessageBoxAsync(juce::MessageBoxIconType::InfoIcon, "Wavetable Morph",
                    "It could not be sent: " + problem + ".");
        });
}

//==============================================================================
// the card: A, the result and B at the frame Position is on (tap one to hear it)
namespace
{
    class MorphDisplay final : public juce::Component, public ExtraContentParamListener, private juce::Timer
    {
    public:
        explicit MorphDisplay(WavetableMorphModule& m) : module(&m) { startTimerHz(20); }

        void paint(juce::Graphics& g) override
        {
            auto* w = mod();
            auto box = getLocalBounds().toFloat().reduced(2.0f);
            g.setColour(juce::Colours::black.withAlpha(0.35f));
            g.fillRoundedRectangle(box, 4.0f);
            if (w == nullptr) return;
            auto area = box.reduced(6.0f, 4.0f);
            auto caption = area.removeFromTop(13.0f);
            auto strip = area.removeFromBottom(5.0f);
            area.removeFromBottom(3.0f);
            g.setFont(juce::Font(juce::FontOptions(10.5f)));
            g.setColour(juce::Colours::white.withAlpha(0.72f));
            const int n = w->framesShown();
            g.drawText(w->isBuilding() ? juce::String("making it ...")
                : (n > 0 ? w->shownName() + "  " + juce::String(n) + (n == 1 ? " frame" : " frames")
                    : juce::String("Load or pick A and B")),
                caption, juce::Justification::centredLeft, true);
            const float pos = w->getUiPosition();
            const int listen = juce::roundToInt(w->getParameter("listen"));
            const float gap = 6.0f;
            const float side = (area.getWidth() - 2.0f * gap) * 0.25f;
            const juce::Rectangle<float> panels[3] = { area.withWidth(side),
                                                       area.withTrimmedLeft(side + gap).withWidth(area.getWidth() - 2.0f * (side + gap)),
                                                       area.withTrimmedLeft(area.getWidth() - side) };
            const std::shared_ptr<const std::vector<float>> tables[3] = { w->source(0).frames, w->result(), w->source(1).frames };
            const int which[3] = { WavetableMorphModule::lA, WavetableMorphModule::lResult, WavetableMorphModule::lB };
            const char* labels[3] = { "A", "", "B" };
            for (int i = 0; i < 3; ++i)
            {
                const auto r = panels[i];
                const bool on = listen == which[i];
                g.setColour(juce::Colours::white.withAlpha(on ? 0.10f : 0.04f));
                g.fillRoundedRectangle(r, 3.0f);
                if (on)
                {
                    g.setColour(juce::Colour(0xff00ffff).withAlpha(0.8f));
                    g.drawRoundedRectangle(r.reduced(0.5f), 3.0f, 1.0f);
                }
                if (const auto& t = tables[i]; t != nullptr && t->size() >= (size_t)kFrame)
                {
                    const int frames = (int)(t->size() / (size_t)kFrame);
                    const int f = juce::jlimit(0, frames - 1, juce::roundToInt(pos * (float)(frames - 1)));
                    const float* d = t->data() + (size_t)f * kFrame;
                    juce::Path p;
                    const auto inner = r.reduced(3.0f, 4.0f);
                    const int steps = juce::jmax(8, (int)inner.getWidth());
                    for (int s = 0; s <= steps; ++s)
                    {
                        const float x = inner.getX() + inner.getWidth() * (float)s / (float)steps;
                        const float y = inner.getCentreY() - d[juce::jlimit(0, kFrame - 1, s * kFrame / steps)] * inner.getHeight() * 0.48f;
                        if (s == 0) p.startNewSubPath(x, y); else p.lineTo(x, y);
                    }
                    g.setColour(i == 1 ? juce::Colour(0xff8dffb0) : juce::Colour(0xff4a86d9).brighter(0.6f));
                    g.strokePath(p, juce::PathStrokeType(i == 1 ? 1.4f : 1.0f));
                }
                if (labels[i][0] != 0)
                {
                    g.setColour(juce::Colours::white.withAlpha(0.6f));
                    g.setFont(juce::Font(juce::FontOptions(10.0f, juce::Font::bold)));
                    g.drawText(labels[i], r.reduced(3.0f, 1.0f), juce::Justification::topLeft);
                }
            }
            g.setColour(juce::Colours::white.withAlpha(0.12f));
            g.fillRoundedRectangle(strip, 2.0f);
            g.setColour(juce::Colour(0xff00ffff));
            g.fillRoundedRectangle(strip.withWidth(juce::jmax(3.0f, strip.getWidth() * pos)), 2.0f);
        }

        void mouseUp(const juce::MouseEvent& e) override
        {
            auto* w = mod();
            if (w == nullptr || e.mouseWasDraggedSinceMouseDown()) return;
            // a tap on A, the result or B: that one plays
            const float x = (float)e.x / (float)juce::jmax(1, getWidth());
            const int l = x < 0.27f ? WavetableMorphModule::lA : x > 0.73f ? WavetableMorphModule::lB : WavetableMorphModule::lResult;
            w->setParameter("listen", (float)l);
            if (paramValuesChangedByContent) paramValuesChangedByContent();
            repaint();
        }

    private:
        WavetableMorphModule* mod() const { return dynamic_cast<WavetableMorphModule*> (module.get()); }
        void timerCallback() override { repaint(); }
        juce::WeakReference<SynthModule> module;
    };
}

std::unique_ptr<juce::Component> WavetableMorphModule::createExtraContentComponent()
{
    return std::make_unique<MorphDisplay>(*this);
}

AQUANODE_REGISTER_MODULE(WavetableMorphModule, WavetableMorphModule::descriptor)