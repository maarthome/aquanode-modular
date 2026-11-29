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

#include "filters_module.h"
#include "filter_module.h"

namespace vital {

  FiltersModule::FiltersModule() : SynthModule(kNumInputs, 1), filter_1_(nullptr), filter_2_(nullptr),
                                   filter_1_filter_input_(nullptr), filter_2_filter_input_(nullptr) {
    filter_1_input_ = std::make_shared<Output>();
    filter_2_input_ = std::make_shared<Output>();
#if AQP_VITA_ENHANCED
    for (int i = 0; i < kNumFilters; ++i) {
      inputs_[i] = std::make_shared<Output>();
      filters_[i] = new FilterModule("filter_" + std::to_string(i + 1));
      addSubmodule(filters_[i]);
      addProcessor(filters_[i]);
    }
    filter_1_ = filters_[0];
    filter_2_ = filters_[1];
#endif
  }

#if AQP_VITA_ENHANCED
  void FiltersModule::init() {
    for (int i = 0; i < kNumFilters; ++i) {
      filter_takes_[i] = createBaseControl("filter_" + std::to_string(i + 1) + "_filter_input");
      filters_[i]->plug(inputs_[i].get(), FilterModule::kAudio);
      filters_[i]->useInput(input(kReset), FilterModule::kReset);
      filters_[i]->useInput(input(kKeytrack), FilterModule::kKeytrack);
      filters_[i]->useInput(input(kMidi), FilterModule::kMidi);
    }
    filter_1_filter_input_ = filter_takes_[0];
    filter_2_filter_input_ = filter_takes_[1];
    SynthModule::init();
  }

  void FiltersModule::process(int num_samples) {
    // who takes whose output: filter n from n-1, filter 1 from filter 2 (if both would, filter 1 does)
    bool on[kNumFilters], takes[kNumFilters], taken[kNumFilters];
    for (int i = 0; i < kNumFilters; ++i) {
      on[i] = filters_[i]->getOnValue()->value() != 0.0f;
      takes[i] = on[i] && filter_takes_[i]->value() != 0.0f;
      taken[i] = false;
    }
    if (takes[0])
      takes[1] = false;
    auto from = [](int i) { return i == 0 ? 1 : i - 1; };
    for (int i = 0; i < kNumFilters; ++i) {
      if (takes[i])
        taken[from(i)] = true;
    }

    auto run = [&](int i) {
      const poly_float* straight = input(filterInput(i))->source->buffer;
      if (takes[i]) {
        Output* in = inputs_[i].get();
        in->buffer = in->owned_buffer.get();
        const poly_float* other = filters_[from(i)]->output()->buffer;
        for (int s = 0; s < num_samples; ++s)
          in->buffer[s] = other[s] + straight[s];
      }
      else
        inputs_[i]->buffer = const_cast<poly_float*>(straight);
      getLocalProcessor(filters_[i])->process(num_samples);
    };

    // filter 2 before filter 1 when filter 1 takes it in; the rest in order
    if (takes[0]) { run(1); run(0); }
    else { run(0); run(1); }
    for (int i = 2; i < kNumFilters; ++i) {
      if (on[i] || taken[i])
        run(i);
    }

    poly_float* output_buffer = output()->buffer;
    utils::zeroBuffer(output_buffer, num_samples);
    for (int i = 0; i < kNumFilters; ++i) {
      if (taken[i] || (i >= 2 && !on[i]))
        continue;
      const poly_float* buffer = filters_[i]->output()->buffer;
      for (int s = 0; s < num_samples; ++s)
        output_buffer[s] += buffer[s];
    }
  }
#else
  void FiltersModule::init() {
    filter_1_filter_input_ = createBaseControl("filter_1_filter_input");
    filter_1_ = new FilterModule("filter_1");
    addSubmodule(filter_1_);
    addProcessor(filter_1_);

    filter_1_->plug(filter_1_input_.get(), FilterModule::kAudio);
    filter_1_->useInput(input(kReset), FilterModule::kReset);
    filter_1_->useInput(input(kKeytrack), FilterModule::kKeytrack);
    filter_1_->useInput(input(kMidi), FilterModule::kMidi);

    filter_2_filter_input_ = createBaseControl("filter_2_filter_input");
    filter_2_ = new FilterModule("filter_2");
    addSubmodule(filter_2_);
    addProcessor(filter_2_);

    filter_2_->plug(filter_2_input_.get(), FilterModule::kAudio);
    filter_2_->useInput(input(kReset), FilterModule::kReset);
    filter_2_->useInput(input(kKeytrack), FilterModule::kKeytrack);
    filter_2_->useInput(input(kMidi), FilterModule::kMidi);

    SynthModule::init();
  }

  void FiltersModule::processParallel(int num_samples) {
    filter_1_input_->buffer = input(kFilter1Input)->source->buffer;
    filter_2_input_->buffer = input(kFilter2Input)->source->buffer;

    getLocalProcessor(filter_1_)->process(num_samples);
    getLocalProcessor(filter_2_)->process(num_samples);

    poly_float* output_buffer = output()->buffer;
    const poly_float* filter_1_buffer = filter_1_->output()->buffer;
    const poly_float* filter_2_buffer = filter_2_->output()->buffer;

    for (int i = 0; i < num_samples; ++i)
      output_buffer[i] = filter_1_buffer[i] + filter_2_buffer[i];
  }

  void FiltersModule::processSerialForward(int num_samples) {
    filter_1_input_->buffer = input(kFilter1Input)->source->buffer;
    filter_2_input_->buffer = filter_2_input_->owned_buffer.get();

    getLocalProcessor(filter_1_)->process(num_samples);

    poly_float* filter_2_input_buffer = filter_2_input_->buffer;
    const poly_float* filter_1_output_buffer = filter_1_->output()->buffer;
    const poly_float* filter_2_straight_input = input(kFilter2Input)->source->buffer;

    for (int i = 0; i < num_samples; ++i)
      filter_2_input_buffer[i] = filter_1_output_buffer[i] + filter_2_straight_input[i];

    getLocalProcessor(filter_2_)->process(num_samples);
    utils::copyBuffer(output()->buffer, filter_2_->output()->buffer, num_samples);
  }

  void FiltersModule::processSerialBackward(int num_samples) {
    filter_1_input_->buffer = filter_1_input_->owned_buffer.get();
    filter_2_input_->buffer = input(kFilter2Input)->source->buffer;

    getLocalProcessor(filter_2_)->process(num_samples);

    poly_float* filter_1_input_buffer = filter_1_input_->buffer;
    const poly_float* filter_2_output_buffer = filter_2_->output()->buffer;
    const poly_float* filter_1_straight_input = input(kFilter1Input)->source->buffer;

    for (int i = 0; i < num_samples; ++i)
      filter_1_input_buffer[i] = filter_2_output_buffer[i] + filter_1_straight_input[i];

    getLocalProcessor(filter_1_)->process(num_samples);
    utils::copyBuffer(output()->buffer, filter_1_->output()->buffer, num_samples);
  }

  void FiltersModule::process(int num_samples) {
    if (filter_1_filter_input_->value() && filter_1_->getOnValue()->value())
      processSerialBackward(num_samples);
    else if (filter_2_filter_input_->value() && filter_2_->getOnValue()->value())
      processSerialForward(num_samples);
    else
      processParallel(num_samples);
  }
#endif
} // namespace vital
