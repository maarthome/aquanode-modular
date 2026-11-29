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

#include <atomic>
#include "JuceHeader.h"
#include "concurrentqueue/concurrentqueue.h"
#include "line_generator.h"
#include "synth_constants.h"
#include "synth_types.h"
#include "midi_manager.h"
#include "tuning.h"
#include "vita_library.h"
#include "wavetable_creator.h"

#include <set>
#include <string>

namespace vital {
  class SoundEngine;
  struct Output;
  class StatusOutput;
  class StereoMemory;
  class Sample;
  class DrawnFilterCurve;
  class WaveFrame;
  class Wavetable;
}

class SynthGuiInterface;

class SynthBase : public MidiManager::Listener {
  public:
    static constexpr float kOutputWindowMinNote = 16.0f;
    static constexpr float kOutputWindowMaxNote = 128.0f;

    SynthBase();
    virtual ~SynthBase();

    void valueChanged(const std::string& name, vital::mono_float value);
    void valueChangedThroughMidi(const std::string& name, vital::mono_float value) override;
    void pitchWheelMidiChanged(vital::mono_float value) override;
    void modWheelMidiChanged(vital::mono_float value) override;
    void pitchWheelGuiChanged(vital::mono_float value);
    void modWheelGuiChanged(vital::mono_float value);
    void presetChangedThroughMidi(File preset) override;
    void valueChangedExternal(const std::string& name, vital::mono_float value);
    void valueChangedInternal(const std::string& name, vital::mono_float value);
    bool connectModulation(const std::string& source, const std::string& destination);
    void connectModulation(vital::ModulationConnection* connection);
    void disconnectModulation(const std::string& source, const std::string& destination);
    void disconnectModulation(vital::ModulationConnection* connection);
    void clearModulations();
    void forceShowModulation(const std::string& source, bool force);
    bool isModSourceEnabled(const std::string& source);
    int getNumModulations(const std::string& destination);
    int getConnectionIndex(const std::string& source, const std::string& destination);
    vital::CircularQueue<vital::ModulationConnection*> getModulationConnections() { return mod_connections_; }
    std::vector<vital::ModulationConnection*> getSourceConnections(const std::string& source);
    bool isSourceConnected(const std::string& source);
    std::vector<vital::ModulationConnection*> getDestinationConnections(const std::string& destination);

    const vital::StatusOutput* getStatusOutput(const std::string& name);

    vital::Wavetable* getWavetable(int index);
    WavetableCreator* getWavetableCreator(int index);
    vital::Sample* getSample();
    LineGenerator* getLfoSource(int index);

    // (Aquanode 7.1.7) the oscillator whose knobs were turned last (-1: none yet), and an oscillator's
    // settings - its knobs, its wavetable and the modulations into it - copied onto another
    int lastEditedOscillator() const { return last_edited_oscillator_; }
    // the one to copy onto oscillator index: the last edited, or the one before it if that was index
    int copySourceFor(int index) const {
      return last_edited_oscillator_ != index ? last_edited_oscillator_ : previous_edited_oscillator_;
    }
    void noteOscillatorEdited(int index) {
      if (index != last_edited_oscillator_) {
        previous_edited_oscillator_ = last_edited_oscillator_;
        last_edited_oscillator_ = index;
      }
    }
    bool copyOscillator(int from, int to);
#if AQP_VITA_ENHANCED
    // (Aquanode 7.1.7) Enhanced Vita: samplers 2 and 3, the filters' drawn curves (filters, then the
    // effects filters), and the effects chain as slots (copy * kNumEffects + effect), in order
    vital::Sample* getSample(int index);
    vital::DrawnFilterCurve* getFilterCurve(int index);
    const std::vector<int>& getEffectSlots() const { return effect_slots_; }
    void setEffectSlots(const std::vector<int>& slots);
#endif

    int getSampleRate();
    void initEngine();
    void loadTuningFile(const File& file);
    void loadInitPreset();
    bool loadFromFile(File preset, std::string& error);
    json saveToJson();
    void renderAudioToFile(File file, float seconds, float bpm, std::vector<int> notes, bool render_images);
    void renderAudioForResynthesis(float* data, int samples, int note);
    bool saveToFile(File preset);

    // Vita: the presets, wavetables, LFOs and samples loaded into it (see vita_library.h)
    VitaLibrary& getLibrary() { return library_; }
    // plays the library's preset at index; the preset playing now keeps its edits in its entry
    bool loadLibraryPreset(int index, std::string& error);
    // plays one of the built-in Aquanode Soundscapes (vita_soundscapes.h); -1: none playing
    bool loadSoundscape(int index, std::string& error);
    int currentSoundscape() const { return current_soundscape_; }
    // a new growl from the Growl recipe (vita_soundscapes.h)
    // (seed 0: a new random one each time)
    void generateGrowl(uint32_t seed = 0);
    void generateKind(const std::string& kind, uint32_t seed = 0);   // (6.9.11) learned from the soundscapes
    // a preset file into the library, played at once
    bool openPresetFile(const File& preset, std::string& error);
    // the preset playing now into its library entry (when it changed), so the library is up to date
    void storeCurrentPreset();
    // what plays now counts as unchanged (after loading or saving it)
    void markPresetUnchanged();
    // the playing preset was saved to file: its library entry takes the new name and state
    void presetSaved(const File& file);
    void renderRaw(File file, float seconds, int note);
    bool saveToActiveFile();
    void clearActiveFile() { active_file_ = File(); }
    File getActiveFile() { return active_file_; }

    void setMpeEnabled(bool enabled);
    bool isMpeEnabled() const;   // (Aquanode, 6.9.12)
    // (Aquanode, 6.9.12) the default MPE map: Slide moves a frame nothing modulates
    void aqUpdateFrameFree();
    bool aqFrameFree(int osc) const { return aq_frame_free_[osc].load(std::memory_order_relaxed); }
    virtual void beginChangeGesture(const std::string& name) { }
    virtual void endChangeGesture(const std::string& name) { }
    virtual void setValueNotifyHost(const std::string& name, vital::mono_float value) { }

    void armMidiLearn(const std::string& name);
    void cancelMidiLearn();
    void clearMidiLearn(const std::string& name);
    bool isMidiMapped(const std::string& name);

    void setAuthor(const String& author);
    void setComments(const String& comments);
    void setStyle(const String& comments);
    void setPresetName(const String& preset_name);
    void setMacroName(int index, const String& macro_name);
    String getAuthor();
    String getComments();
    String getStyle();
    String getPresetName();
    String getMacroName(int index);

    vital::control_map& getControls() { return controls_; }

    // (Aquanode, 6.9.10) after a preset is loaded: its "MPE Enabled" is applied
    // in the engine (before, only Vita's panel button did); the plugin may
    // choose otherwise (the card's MPE: Follow Aquanode)
    virtual void presetMpeLoaded() {
      auto it = controls_.find("mpe_enabled");
      if (it != controls_.end())
        setMpeEnabled(it->second->value() >= 0.5f);
    }
    vital::SoundEngine* getEngine() { return engine_.get(); }
    MidiKeyboardState* getKeyboardState() { return keyboard_state_.get(); }
    const vital::poly_float* getOscilloscopeMemory() { return oscilloscope_memory_; }
    const vital::StereoMemory* getAudioMemory() { return audio_memory_.get(); }
    const vital::StereoMemory* getEqualizerMemory();
    vital::ModulationConnectionBank& getModulationBank();
    void notifyOversamplingChanged();
    void checkOversampling();
    virtual const CriticalSection& getCriticalSection() = 0;
    virtual void pauseProcessing(bool pause) = 0;
    Tuning* getTuning() { return &tuning_; }

    // 1.5.5 preset data
    int getOscillatorRandomSeed(int index) const { return random_seeds_[index]; }
    void setOscillatorRandomSeed(int index, int seed);
    LineGenerator* getCustomWarp(int index) { return custom_warps_[index].get(); }
    void setCustomWarp(int index, const json& data);
    static json defaultCustomWarp();

    struct ValueChangedCallback : public CallbackMessage {
      ValueChangedCallback(std::shared_ptr<SynthBase*> listener, std::string name, vital::mono_float val) :
          listener(listener), control_name(std::move(name)), value(val) { }

      void messageCallback() override;

      std::weak_ptr<SynthBase*> listener;
      std::string control_name;
      vital::mono_float value;
    };

  protected:
    vital::modulation_change createModulationChange(vital::ModulationConnection* connection);
    bool isInvalidConnection(const vital::modulation_change& change);
    virtual SynthGuiInterface* getGuiInterface() = 0;
    bool loadFromJson(const json& state);
    vital::ModulationConnection* getConnection(const std::string& source, const std::string& destination);

    inline bool getNextModulationChange(vital::modulation_change& change) {
      return modulation_change_queue_.try_dequeue_non_interleaved(change);
    }
  
    inline void clearModulationQueue() {
      vital::modulation_change change;
      while (modulation_change_queue_.try_dequeue_non_interleaved(change))
        ;
    }

    void processAudio(AudioSampleBuffer* buffer, int channels, int samples, int offset);
    void processAudioWithInput(AudioSampleBuffer* buffer, const vital::poly_float* input_buffer,
                               int channels, int samples, int offset);
    void writeAudio(AudioSampleBuffer* buffer, int channels, int samples, int offset);
    void processMidi(MidiBuffer& buffer, int start_sample = 0, int end_sample = 0);
    void processKeyboardEvents(MidiBuffer& buffer, int num_samples);
    void processModulationChanges();
    void updateMemoryOutput(int samples, const vital::poly_float* audio);

    std::unique_ptr<vital::SoundEngine> engine_;
    std::unique_ptr<MidiManager> midi_manager_;
    std::unique_ptr<MidiKeyboardState> keyboard_state_;

    std::unique_ptr<WavetableCreator> wavetable_creators_[vital::kNumOscillators];
    std::shared_ptr<SynthBase*> self_reference_;

    File active_file_;
    vital::poly_float oscilloscope_memory_[2 * vital::kOscilloscopeMemoryResolution];
    vital::poly_float oscilloscope_memory_write_[2 * vital::kOscilloscopeMemoryResolution];
    std::unique_ptr<vital::StereoMemory> audio_memory_;
    vital::mono_float last_played_note_;
    int last_num_pressed_;
    vital::mono_float memory_reset_period_;
    vital::mono_float memory_input_offset_;
    int memory_index_;
    bool expired_;

    std::map<std::string, String> save_info_;
    vital::control_map controls_;
    vital::CircularQueue<vital::ModulationConnection*> mod_connections_;
    std::atomic<bool> aq_frame_free_[vital::kNumOscillators] = { {true}, {true}, {true} };
    int last_edited_oscillator_ = -1;
    int previous_edited_oscillator_ = -1;
#if AQP_VITA_ENHANCED
    std::vector<int> effect_slots_;
#endif
    moodycamel::ConcurrentQueue<vital::control_change> value_change_queue_;
    moodycamel::ConcurrentQueue<vital::modulation_change> modulation_change_queue_;
    Tuning tuning_;
    int random_seeds_[vital::kNumOscillators];
    std::unique_ptr<LineGenerator> custom_warps_[vital::kNumOscillators];
    VitaLibrary library_;
    int current_soundscape_ = -1;
    size_t unchanged_state_hash_ = 0;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(SynthBase)
};

class HeadlessSynth : public SynthBase {
  public:
    virtual const CriticalSection& getCriticalSection() override {
      return critical_section_;
    }

    virtual void pauseProcessing(bool pause) override {
      if (pause)
        critical_section_.enter();
      else
        critical_section_.exit();
    }

  protected:
    virtual SynthGuiInterface* getGuiInterface() override { return nullptr; }

  private:
    CriticalSection critical_section_;
};
