/* Aquanode 7.1.7 - Enhanced Vita's Drawn filter model (see drawn_filter.h). GPL. */
#include "drawn_filter.h"

#include "futils.h"
#include "synth_constants.h"
#include "utils.h"

#include <cmath>

namespace vital {

  namespace {
    // the line's height (0 at the bottom .. 1 at the top) to dB, and back
    float heightToDb(float v) {
      return DrawnFilterCurve::kMinDb + (DrawnFilterCurve::kMaxDb - DrawnFilterCurve::kMinDb) * v;
    }
    float dbToY(float db) {   // (a point's y: 0 is the top)
      return 1.0f - (db - DrawnFilterCurve::kMinDb) / (DrawnFilterCurve::kMaxDb - DrawnFilterCurve::kMinDb);
    }
    float xOfOffset(float semitones) { return 0.5f + semitones / DrawnFilterCurve::kRange; }
  }

  DrawnFilterCurve::DrawnFilterCurve() {
    for (auto& b : band_db_)
      b.store(0.0f);
    initDefault();
  }

  void DrawnFilterCurve::initDefault() {
    // a low pass with a little lift at the cutoff: flat below, +6 dB at it, -40 dB an octave above
    line_.setNumPoints(6);
    line_.setPoint(0, { 0.0f, dbToY(0.0f) });
    line_.setPoint(1, { xOfOffset(-4.0f), dbToY(0.0f) });
    line_.setPoint(2, { xOfOffset(0.0f), dbToY(6.0f) });
    line_.setPoint(3, { xOfOffset(3.0f), dbToY(0.0f) });
    line_.setPoint(4, { xOfOffset(12.0f), dbToY(-40.0f) });
    line_.setPoint(5, { 1.0f, dbToY(-48.0f) });
    for (int i = 0; i < 6; ++i)
      line_.setPower(i, 0.0f);
    line_.setSmooth(false);
    line_.setName("Drawn");
    line_.render();
    refit();
  }

  void DrawnFilterCurve::jsonToState(const json& data) {
    if (LineGenerator::isValidJson(data))
      line_.jsonToState(data);
    else
      initDefault();
    line_.render();
    refit();
  }

  float DrawnFilterCurve::curveDb(float semitones_from_cutoff) {
    float x = utils::clamp(xOfOffset(semitones_from_cutoff), 0.0f, 1.0f);
    return heightToDb(utils::clamp(line_.valueAtPhase(x), 0.0f, 1.0f));
  }

  float DrawnFilterCurve::bellDb(float o, float gain_db, float q) {
    // an analog bell, centre 1: |H(jw)|^2 = ((1 - w^2)^2 + (w A / Q)^2) / ((1 - w^2)^2 + (w / (A Q))^2)
    double a = std::pow(10.0, gain_db / 40.0);
    double w = std::exp2(o / 12.0);
    double d = 1.0 - w * w;
    double num = d * d + (w * a / q) * (w * a / q);
    double den = d * d + (w / (a * q)) * (w / (a * q));
    return (float)(10.0 * std::log10(num / den));
  }

  float DrawnFilterCurve::responseDb(float o, float depth) const {
    float total = 0.0f;
    for (int b = 0; b < kBands; ++b)
      total += bellDb(o - bandOffset(b), depth * bandDb(b), kQ);
    return total;
  }

  void DrawnFilterCurve::refit() {
    // each band's gain moved toward what the curve wants at its centre, minus what the others give there
    float target[kBands], gain[kBands];
    for (int b = 0; b < kBands; ++b) {
      // (the curve over the band, not only at its centre: a narrow spike between two centres still counts)
      float sum = 0.0f;
      for (int k = -2; k <= 2; ++k)
        sum += curveDb(bandOffset(b) + k * kBandSpacing * 0.2f);
      target[b] = sum / 5.0f;
      gain[b] = target[b];
    }
    for (int iteration = 0; iteration < 40; ++iteration) {
      float actual[kBands];
      for (int b = 0; b < kBands; ++b) {
        actual[b] = 0.0f;
        for (int j = 0; j < kBands; ++j)
          actual[b] += bellDb(bandOffset(b) - bandOffset(j), gain[j], kQ);
      }
      for (int b = 0; b < kBands; ++b)
        gain[b] = utils::clamp(gain[b] + 0.5f * (target[b] - actual[b]), -48.0f, 24.0f);
    }
    for (int b = 0; b < kBands; ++b)
      band_db_[b].store(gain[b], std::memory_order_relaxed);
  }

  //==============================================================================================
  DrawnFilter::DrawnFilter() : Processor(SynthFilter::kNumInputs, 1), curve_(nullptr), started_(false) {
    hardReset();
  }

  void DrawnFilter::reset(poly_mask reset_mask) {
    for (int b = 0; b < DrawnFilterCurve::kBands; ++b) {
      ic1_[b] = utils::maskLoad(ic1_[b], 0.0f, reset_mask);
      ic2_[b] = utils::maskLoad(ic2_[b], 0.0f, reset_mask);
    }
  }

  void DrawnFilter::hardReset() {
    for (int b = 0; b < DrawnFilterCurve::kBands; ++b) {
      ic1_[b] = 0.0f; ic2_[b] = 0.0f;
      a1_[b] = 1.0f; a2_[b] = 0.0f; a3_[b] = 0.0f; m1_[b] = 0.0f;
    }
    drive_ = 1.0f;
    started_ = false;
  }

  void DrawnFilter::coefficients(poly_float midi_cutoff, poly_float depth, poly_float* a1, poly_float* a2,
                                 poly_float* a3, poly_float* m1) const {
    const float sample_rate = getSampleRate();
    const float top = 0.45f * sample_rate, fade_from = 0.40f * sample_rate;
    for (int b = 0; b < DrawnFilterCurve::kBands; ++b) {
      const float band_db = curve_ ? curve_->bandDb(b) : 0.0f;
      for (int lane = 0; lane < (int)poly_float::kSize; ++lane) {
        float note = midi_cutoff.access(lane) + DrawnFilterCurve::bandOffset(b);
        float hz = utils::midiNoteToFrequency(note);
        float db = band_db * utils::clamp(depth.access(lane), 0.0f, 2.0f);
        // the bands near the top fade out, the ones past it stay there, flat; the same at the bottom
        if (hz > fade_from)
          db *= utils::clamp((top - hz) / (top - fade_from), 0.0f, 1.0f);
        if (hz < 20.0f)
          db *= utils::clamp((hz - 5.0f) / 15.0f, 0.0f, 1.0f);
        hz = utils::clamp(hz, 5.0f, top);
        float a = std::pow(10.0f, db / 40.0f);
        float g = std::tan(kPi * hz / sample_rate);
        float k = 1.0f / (DrawnFilterCurve::kQ * a);
        float c1 = 1.0f / (1.0f + g * (g + k));
        a1[b].set(lane, c1);
        a2[b].set(lane, g * c1);
        a3[b].set(lane, g * g * c1);
        m1[b].set(lane, k * (a * a - 1.0f));
      }
    }
  }

  void DrawnFilter::process(int num_samples) {
    VITAL_ASSERT(inputMatchesBufferSize(kAudio));
    constexpr int kBands = DrawnFilterCurve::kBands;

    filter_state_.loadSettings(this);
    const poly_float* cutoff = filter_state_.midi_cutoff_buffer;
    poly_float depth = utils::clamp(filter_state_.resonance_percent, 0.0f, 1.0f) * 2.0f;
    poly_float drive = filter_state_.drive;

    poly_float a1[kBands], a2[kBands], a3[kBands], m1[kBands];
    coefficients(cutoff[num_samples - 1], depth, a1, a2, a3, m1);

    poly_mask reset_mask = getResetMask(kReset);
    if (reset_mask.anyMask() || !started_) {
      poly_mask jump = started_ ? reset_mask : constants::kFullMask;
      reset(jump);
      for (int b = 0; b < kBands; ++b) {
        a1_[b] = utils::maskLoad(a1_[b], a1[b], jump);
        a2_[b] = utils::maskLoad(a2_[b], a2[b], jump);
        a3_[b] = utils::maskLoad(a3_[b], a3[b], jump);
        m1_[b] = utils::maskLoad(m1_[b], m1[b], jump);
      }
      drive_ = utils::maskLoad(drive_, drive, jump);
      started_ = true;
    }

    // the bands that do anything now or did a block ago
    bool active[kBands];
    for (int b = 0; b < kBands; ++b) {
      poly_float both = poly_float::abs(m1[b]) + poly_float::abs(m1_[b]);
      active[b] = utils::maxFloat(both) > 1.0e-5f;
    }

    const float tick = 1.0f / num_samples;
    poly_float d1[kBands], d2[kBands], d3[kBands], dm[kBands];
    for (int b = 0; b < kBands; ++b) {
      d1[b] = (a1[b] - a1_[b]) * tick;
      d2[b] = (a2[b] - a2_[b]) * tick;
      d3[b] = (a3[b] - a3_[b]) * tick;
      dm[b] = (m1[b] - m1_[b]) * tick;
    }
    poly_float delta_drive = (drive - drive_) * tick;
    const bool saturate = utils::maxFloat(utils::max(drive, drive_)) > 1.001f;

    const poly_float* audio_in = input(kAudio)->source->buffer;
    poly_float* audio_out = output()->buffer;
    poly_float current_drive = drive_;
    for (int i = 0; i < num_samples; ++i) {
      current_drive += delta_drive;
      poly_float x = audio_in[i];
      if (saturate)
        x = futils::tanh(x * current_drive) * utils::sqrt(poly_float(1.0f) / current_drive);
      for (int b = 0; b < kBands; ++b) {
        if (!active[b])
          continue;
        a1_[b] += d1[b]; a2_[b] += d2[b]; a3_[b] += d3[b]; m1_[b] += dm[b];
        poly_float v3 = x - ic2_[b];
        poly_float v1 = a1_[b] * ic1_[b] + a2_[b] * v3;
        poly_float v2 = ic2_[b] + a2_[b] * ic1_[b] + a3_[b] * v3;
        ic1_[b] = v1 * 2.0f - ic1_[b];
        ic2_[b] = v2 * 2.0f - ic2_[b];
        x += m1_[b] * v1;
      }
      audio_out[i] = x;
    }
    // (the bands left out took their new coefficients at once, and start again from rest)
    for (int b = 0; b < kBands; ++b) {
      if (!active[b]) {
        a1_[b] = a1[b]; a2_[b] = a2[b]; a3_[b] = a3[b]; m1_[b] = m1[b];
        ic1_[b] = 0.0f; ic2_[b] = 0.0f;
      }
    }
    drive_ = drive;
  }
} // namespace vital
