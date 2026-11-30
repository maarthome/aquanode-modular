/* Copyright 2013-2019 Matt Tytel
 *
 * vital is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * vital is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with vital.  If not, see <http://www.gnu.org/licenses/>.
 */

#pragma once

#include "synth_module.h"
#include "oscillator_module.h"
#include "sample_module.h"

namespace vital {
  class ProducersModule : public SynthModule {
    public:
      enum {
        kReset,
        kRetrigger,
        kMidi,
        kActiveVoices,
        kNoteCount,
        kAqSlide,   // (Aquanode, 6.9.12)
        kNumInputs
      };

      enum {
        kToFilter1,
        kToFilter2,
        kRawOut,
        kDirectOut,
        kExtraFilterOutputs,   // (Aquanode 7.1.7) what goes into filter 3 and on, in Enhanced Vita
        kNumOutputs = kExtraFilterOutputs + kNumFilters - 2
      };
      static constexpr int toFilterOutput(int index) { return index < 2 ? index : kExtraFilterOutputs + index - 2; }

      // (Aquanode 7.1.7) FM, RM and the other oscillator distortions use the two others in the
      // oscillator's group of three (1-3, 4-6, ...): oscillators 1-3 as in Vita
      static force_inline int getFirstModulationIndex(int index) {
        int base = index - index % 3;
        return base + (index % 3 == 0 ? 1 : 0);
      }

      static force_inline int getSecondModulationIndex(int index) {
        int base = index - index % 3;
        int local = index % 3;
        return base + (local == 1 ? 2 : ((local == 0 ? 1 : 0) + 1));
      }

      ProducersModule();
      virtual ~ProducersModule() { }

      void process(int num_samples) override;
      void init() override;
      virtual Processor* clone() const override { return new ProducersModule(*this); }

      void setOscillatorRandomSeed(int index, int seed) { oscillators_[index]->oscillator()->setRandomSeed(seed); }
      void setOscillatorWarpCurve(int index, const LineGenerator* curve) {
        oscillators_[index]->oscillator()->setWarpCurve(curve);
      }

      Wavetable* getWavetable(int index) {
        return oscillators_[index]->getWavetable();
      }
      void setAqSlideDepth(int index, float frames) { oscillators_[index]->setAqSlideDepth(frames); }
      float aqSlideShown(int index) const { return oscillators_[index]->aqSlideShown(); }

      Sample* getSample() { return sampler_->getSample(); }
      Output* samplePhaseOutput() { return sampler_->getPhaseOutput(); }
      void setFilter1On(const Value* on) { filter1_on_ = on; }
      void setFilter2On(const Value* on) { filter2_on_ = on; }
#if AQP_VITA_ENHANCED
      Sample* getSample(int index) { return samplers_[index]->getSample(); }
      Output* samplePhaseOutput(int index) { return samplers_[index]->getPhaseOutput(); }
      void setFilterOn(int index, const Value* on) { filter_on_[index] = on; }
#endif

    protected:
      bool isFilter1On() { return filter1_on_ == nullptr || filter1_on_->value() != 0.0f; }
      bool isFilter2On() { return filter2_on_ == nullptr || filter2_on_->value() != 0.0f; }
      OscillatorModule* oscillators_[kNumOscillators];
      Value* oscillator_destinations_[kNumOscillators];
      Value* sample_destination_;
      SampleModule* sampler_;
#if AQP_VITA_ENHANCED
      SampleModule* samplers_[kNumSamplers] = {};
      Value* sampler_destinations_[kNumSamplers] = {};
      const Value* filter_on_[kNumFilters] = {};
      // filter n's (from 3 on) inputs: the oscillators, then the samplers
      Value* filter_inputs_[kNumFilters][kNumOscillators + kNumSamplers] = {};
      void processEnhanced(int num_samples);
#endif

      const Value* filter1_on_;
      const Value* filter2_on_;

      JUCE_LEAK_DETECTOR(ProducersModule)
  };
} // namespace vital

