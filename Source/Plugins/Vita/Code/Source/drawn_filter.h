/* Aquanode 7.1.7 - Enhanced Vita's Drawn filter model (GPL, as the rest of these sources).
 *
 * The response is a curve drawn across 128 semitones with the cutoff in its middle (Vital's own
 * line editor draws it): the cutoff moves the whole curve, so an envelope or LFO on the cutoff sweeps
 * the drawn shape; Resonance is how deep it is (50 %: as drawn, 100 %: twice as deep, 0: flat); Drive
 * pushes the sound into a soft clip before it. The curve is heard through 23 bell filters half an
 * octave apart (state-variable, smooth under modulation), their gains fitted to the curve whenever
 * it changes - on the message thread, read by the voices as they play.
 */
#pragma once

#include "processor.h"
#include "synth_filter.h"
#include "line_generator.h"

#include <atomic>

namespace vital {

  class DrawnFilterCurve {
    public:
      static constexpr int kBands = 23;
      static constexpr float kFirstBand = -66.0f;     // semitones from the cutoff
      static constexpr float kBandSpacing = 6.0f;
      static constexpr float kQ = 1.8f;
      static constexpr float kRange = 128.0f;         // the curve's width in semitones
      static constexpr float kMinDb = -48.0f;
      static constexpr float kMaxDb = 12.0f;

      DrawnFilterCurve();

      void initDefault();
      // the band gains from the curve (message thread, after every change)
      void refit();
      LineGenerator* line() { return &line_; }
      json stateToJson() { return line_.stateToJson(); }
      void jsonToState(const json& data);

      float bandDb(int band) const { return band_db_[band].load(std::memory_order_relaxed); }
      static float bandOffset(int band) { return kFirstBand + kBandSpacing * band; }
      // the curve's level (dB) this many semitones from the cutoff
      float curveDb(float semitones_from_cutoff);
      // the fitted bells' level there, at a depth (1: as drawn) - what is heard
      float responseDb(float semitones_from_cutoff, float depth) const;
      static float bellDb(float semitones_from_centre, float gain_db, float q);

    private:
      LineGenerator line_;
      std::atomic<float> band_db_[kBands];

      JUCE_LEAK_DETECTOR(DrawnFilterCurve)
  };

  class DrawnFilter : public Processor, public SynthFilter {
    public:
      DrawnFilter();
      virtual ~DrawnFilter() { }

      virtual Processor* clone() const override { return new DrawnFilter(*this); }
      virtual void process(int num_samples) override;
      void setupFilter(const FilterState& filter_state) override { }
      void reset(poly_mask reset_mask) override;
      void hardReset() override;

      void setCurve(const DrawnFilterCurve* curve) { curve_ = curve; }

    private:
      void coefficients(poly_float midi_cutoff, poly_float depth, poly_float* a1, poly_float* a2,
                        poly_float* a3, poly_float* m1) const;

      const DrawnFilterCurve* curve_;
      poly_float ic1_[DrawnFilterCurve::kBands];
      poly_float ic2_[DrawnFilterCurve::kBands];
      poly_float a1_[DrawnFilterCurve::kBands];
      poly_float a2_[DrawnFilterCurve::kBands];
      poly_float a3_[DrawnFilterCurve::kBands];
      poly_float m1_[DrawnFilterCurve::kBands];
      poly_float drive_;
      bool started_;

      JUCE_LEAK_DETECTOR(DrawnFilter)
  };
} // namespace vital
