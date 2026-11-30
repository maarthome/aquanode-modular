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
#include "filter_module.h"

namespace vital {

  class FiltersModule : public SynthModule {
    public:
      enum {
        kFilter1Input,
        kFilter2Input,
        kKeytrack,
        kMidi,
        kReset,
        kExtraFilterInputs,   // (Aquanode 7.1.7) filter 3's input and on, in Enhanced Vita
        kNumInputs = kExtraFilterInputs + kNumFilters - 2
      };
      static constexpr int filterInput(int index) { return index < 2 ? index : kExtraFilterInputs + index - 2; }

      FiltersModule();
      virtual ~FiltersModule() { }

      void process(int num_samples) override;
      void processParallel(int num_samples);
      void processSerialForward(int num_samples);
      void processSerialBackward(int num_samples);

      void init() override;
      Processor* clone() const override { return new FiltersModule(*this); }

      const Value* getFilter1OnValue() const { return filter_1_->getOnValue(); }
      const Value* getFilter2OnValue() const { return filter_2_->getOnValue(); }

#if AQP_VITA_ENHANCED
      // (Aquanode 7.1.7) fifteen filters: filter n (from 2 on) takes filter n-1's output with its
      // filter input on, filter 1 takes filter 2's (as in Vita); a filter taken in by another is
      // heard through it, the rest side by side
      const Value* getFilterOnValue(int index) const { return filters_[index]->getOnValue(); }
      void setDrawnCurve(int index, const DrawnFilterCurve* curve) { filters_[index]->setDrawnCurve(curve); }
      void setOversampleAmount(int oversample) override {
        SynthModule::setOversampleAmount(oversample);
        for (auto& in : inputs_)
          in->ensureBufferSize(oversample * kMaxBufferSize);
      }
#else
      void setOversampleAmount(int oversample) override {
        SynthModule::setOversampleAmount(oversample);
        filter_1_input_->ensureBufferSize(oversample * kMaxBufferSize);
        filter_2_input_->ensureBufferSize(oversample * kMaxBufferSize);
      }
#endif

    protected:
#if AQP_VITA_ENHANCED
      FilterModule* filters_[kNumFilters] = {};
      Value* filter_takes_[kNumFilters] = {};
      std::shared_ptr<Output> inputs_[kNumFilters];
#endif
      FilterModule* filter_1_;
      FilterModule* filter_2_;

      Value* filter_1_filter_input_;
      Value* filter_2_filter_input_;

      std::shared_ptr<Output> filter_1_input_;
      std::shared_ptr<Output> filter_2_input_;

      JUCE_LEAK_DETECTOR(FiltersModule)
  };
} // namespace vital

