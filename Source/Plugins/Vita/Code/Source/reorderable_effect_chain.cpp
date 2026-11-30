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

#include "reorderable_effect_chain.h"

#include "chorus_module.h"
#include "compressor_module.h"
#include "delay_module.h"
#include "distortion_module.h"
#include "equalizer_module.h"
#include "flanger_module.h"
#include "filter_module.h"
#include "phaser_module.h"
#include "reverb_module.h"
#include "synth_strings.h"

namespace vital {

  class FilterFxModule : public SynthModule {
    public:
      enum {
        kAudio,
        kKeytrack,
        kNumInputs
      };

      FilterFxModule(const Output* keytrack) : SynthModule(kNumInputs, 1) {
        filter_ = new FilterModule("filter_fx");
        filter_->setCreateOnValue(false);
        filter_->setMono(true);
        addSubmodule(filter_);
        addProcessor(filter_);
        filter_->useOutput(output());
        filter_->plug(&input_, FilterModule::kAudio);
        filter_->plug(keytrack, FilterModule::kKeytrack);
      }

      void processWithInput(const poly_float* audio_in, int num_samples) override {
        utils::copyBuffer(input_.buffer, audio_in, num_samples);
        filter_->process(num_samples);
      }

#if AQP_VITA_ENHANCED
      void setDrawnCurve(const DrawnFilterCurve* curve) { filter_->setDrawnCurve(curve); }
#endif

      void setOversampleAmount(int oversampling) override {
        input_.ensureBufferSize(kMaxBufferSize * oversampling);
        SynthModule::setOversampleAmount(oversampling);
      }

    private:
      FilterModule* filter_;
      Output input_;
  };

  ReorderableEffectChain::ReorderableEffectChain(const Output* beats_per_second, const Output* keytrack) :
      vital::SynthModule(kNumInputs, 1), equalizer_memory_(nullptr),
      beats_per_second_(beats_per_second), keytrack_(keytrack), last_order_(0.0f) {
#if AQP_VITA_ENHANCED
    // the copies after the first: their controls named chorus_2_..., filter_fx_3_... (see SynthModule)
    slot_order_ = std::make_shared<SlotOrder>();
    for (int copy = 0; copy < kNumFxCopies; ++copy) {
      for (int i = 0; i < constants::kNumEffects; ++i) {
        const int slot = copy * constants::kNumEffects + i;
        SynthModule* effect_module = createEffectModule(i);
        VITAL_ASSERT(effect_module);
        std::string on_name = strings::kEffectOrder[i] + "_on";
        if (copy > 0) {
          std::string from = strings::kEffectOrder[i] + "_";
          std::string to = from + std::to_string(copy + 1) + "_";
          effect_module->renameControls(from, to);
          on_name = to + "on";
        }
        if (i == constants::kEq)
          copy_equalizer_memory_[copy] = equalizer_memory_;
        addSubmodule(effect_module);
        addProcessor(effect_module);
        effects_on_[slot] = createBaseControl(on_name);
        effects_[slot] = effect_module;
      }
    }
    equalizer_memory_ = copy_equalizer_memory_[0];
    for (int i = 0; i < constants::kNumEffects; ++i) {
      effect_order_[i] = i;
      current_slots_[i] = i;
      slot_order_->slots[i].store(i);
    }
    current_count_ = constants::kNumEffects;
    slot_order_->count.store(constants::kNumEffects);
    last_order_ = utils::encodeOrderToFloat(effect_order_, constants::kNumEffects);
    return;
#endif
    for (int i = 0; i < constants::kNumEffects; ++i) {
      SynthModule* effect_module = createEffectModule(i);
      VITAL_ASSERT(effect_module);

      addSubmodule(effect_module);
      addProcessor(effect_module);
      effects_on_[i] = createBaseControl(strings::kEffectOrder[i] + "_on");
      effects_[i] = effect_module;
      effect_order_[i] = i;
    }

    last_order_ = utils::encodeOrderToFloat(effect_order_, constants::kNumEffects);
  }

  SynthModule* ReorderableEffectChain::createEffectModule(int index) {
    switch(index) {
      case constants::kChorus:
        return new ChorusModule(beats_per_second_);
      case constants::kCompressor:
        return new CompressorModule();
      case constants::kDelay:
        return new DelayModule(beats_per_second_);
      case constants::kDistortion:
        return new DistortionModule();
      case constants::kEq: {
        EqualizerModule* eq = new EqualizerModule();
        equalizer_memory_ = eq->getAudioMemory();
        return eq;
      }
      case constants::kFlanger:
        return new FlangerModule(beats_per_second_);
      case constants::kFilterFx:
        return new FilterFxModule(keytrack_);
      case constants::kPhaser:
        return new PhaserModule(beats_per_second_);
      case constants::kReverb:
        return new ReverbModule();
      default:
        return nullptr;
    }
  }

  void ReorderableEffectChain::process(int num_samples) {
    const poly_float* audio_in = input(kAudio)->source->buffer;
    processWithInput(audio_in, num_samples);
  }

#if AQP_VITA_ENHANCED
  void ReorderableEffectChain::setFxCurve(int copy, const DrawnFilterCurve* curve) {
    static_cast<FilterFxModule*>(effects_[copy * constants::kNumEffects + constants::kFilterFx])->setDrawnCurve(curve);
  }

  void ReorderableEffectChain::setSlotOrder(const std::vector<int>& slots) {
    SlotOrder& order = *slot_order_;
    order.version.fetch_add(1, std::memory_order_acq_rel);   // (odd: being written)
    int count = 0;
    for (int slot : slots) {
      if (slot >= 0 && slot < kNumSlots && count < kNumSlots)
        order.slots[count++].store(slot, std::memory_order_relaxed);
    }
    order.count.store(count, std::memory_order_relaxed);
    order.version.fetch_add(1, std::memory_order_acq_rel);
  }
#endif

  void ReorderableEffectChain::processWithInput(const poly_float* audio_in, int num_samples) {
#if AQP_VITA_ENHANCED
    {
      // the order as it was last written whole
      SlotOrder& order = *slot_order_;
      const int version = order.version.load(std::memory_order_acquire);
      if (version != seen_version_ && (version & 1) == 0) {
        int slots[kNumSlots];
        const int count = std::min(kNumSlots, order.count.load(std::memory_order_relaxed));
        for (int i = 0; i < count; ++i)
          slots[i] = order.slots[i].load(std::memory_order_relaxed);
        if (order.version.load(std::memory_order_acquire) == version) {
          bool present[kNumSlots] = {};
          current_count_ = 0;
          for (int i = 0; i < count; ++i) {
            if (!present[slots[i]]) {
              present[slots[i]] = true;
              current_slots_[current_count_++] = slots[i];
            }
          }
          for (int s = 0; s < kNumSlots; ++s) {
            if (!present[s] && effects_[s]->enabled())
              effects_[s]->enable(false);
          }
          seen_version_ = version;
        }
      }

      for (int i = 0; i < current_count_; ++i) {
        VITAL_ASSERT(utils::isFinite(audio_in, num_samples));
        int slot = current_slots_[i];
        bool on = effects_on_[slot]->value();
        if (on != effects_[slot]->enabled())
          effects_[slot]->enable(on);
        if (on) {
          effects_[slot]->processWithInput(audio_in, num_samples);
          audio_in = effects_[slot]->output(0)->buffer;
        }
      }
      utils::copyBuffer(output()->buffer, audio_in, num_samples);
      return;
    }
#endif
    mono_float float_order = std::round(input(kOrder)->at(0)[0]);
    if (float_order != last_order_)
      utils::decodeFloatToOrder(effect_order_, float_order, constants::kNumEffects);
    last_order_ = float_order;

    for (int i = 0; i < constants::kNumEffects; ++i) {
      VITAL_ASSERT(utils::isFinite(audio_in, num_samples));

      int index = effect_order_[i];
      bool on = effects_on_[index]->value();
      bool enabled = effects_[index]->enabled();
      if (on != enabled)
        effects_[index]->enable(on);

      if (on) {
        effects_[index]->processWithInput(audio_in, num_samples);
        audio_in = effects_[index]->output(0)->buffer;
      }
    }

    VITAL_ASSERT(utils::isFinite(audio_in, num_samples));
    utils::copyBuffer(output()->buffer, audio_in, num_samples);
  }

  void ReorderableEffectChain::hardReset() {
    for (int i = 0; i < constants::kNumEffects * kNumFxCopies; ++i)
      effects_[i]->hardReset();
  }

  void ReorderableEffectChain::correctToTime(double seconds) {
    for (int i = 0; i < constants::kNumEffects * kNumFxCopies; ++i)
      effects_[i]->correctToTime(seconds);
  }
} // namespace vital
