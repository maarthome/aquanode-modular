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

#include "JuceHeader.h"

#include "filter_section.h"
#include "oscillator_section.h"
#include "sample_section.h"
#include "synth_section.h"
#if AQP_VITA_ENHANCED
#include "aq_list_scroll.h"
#endif
#include "spectral_warp_editor.h"

class LineGenerator;

class SynthesisInterface : public SynthSection, public OscillatorSection::Listener,
                           public SampleSection::Listener, public FilterSection::Listener,
                           public SpectralWarpEditor::Listener {
  public:
    SynthesisInterface(const vital::output_map& mono_modulations,
                       const vital::output_map& poly_modulations,
                       LineGenerator* const* spectral_warp_curves = nullptr);
    virtual ~SynthesisInterface();

    void paintBackground(Graphics& g) override;
    void resized() override;
    void visibilityChanged() override;

    void setFocus() { grabKeyboardFocus(); }
    void distortionTypeChanged(OscillatorSection* section, int type) override;
    void oscillatorDestinationChanged(OscillatorSection* section, int destination) override;
    void spectralWarpEditorRequested(OscillatorSection* section) override;
    void spectralWarpEditorClosed(SpectralWarpEditor* editor) override;

    void sampleDestinationChanged(SampleSection* section, int destination) override;

    void filterSerialSelected(FilterSection* section) override;
    void oscInputToggled(FilterSection* section, int index, bool on) override;
    void sampleInputToggled(FilterSection* section, bool on) override;
#if AQP_VITA_ENHANCED
    // (Aquanode 7.1.7, 7.2.0) Enhanced Vita: the oscillators, samplers and filters each a list of their
    // own (three oscillators, one sampler and two filters at a time), dragged along on a section's free
    // part or by its scroll bar, the + / - tile at its end; as many as the patch's counts say
    void sampleInputToggled(FilterSection* section, int sampler, bool on) override;
    void setAllValues(vital::control_map& controls) override;
    void mouseDown(const MouseEvent& e) override;
    void mouseDrag(const MouseEvent& e) override;
    void mouseUp(const MouseEvent& e) override;
    void scrollList(int list, int delta);
    void scrollListTo(int list, int first);
    void addToList(int list);
    void removeFromList(int list);
    int count(int list) const { return counts_[list]; }
    int scroll(int list) const { return scrolls_[list]; }
    FilterSection* getFilterSection(int index) { return filter_sections_[index].get(); }
    SampleSection* getSampleSection(int index) { return sample_sections_[index].get(); }
#endif

    Slider* getWaveFrameSlider(int index) { return oscillators_[index]->getWaveFrameSlider(); }
#if AQP_VITA_ENHANCED
    // (an oscillator not shown has none: its advanced settings are not shown either)
    Rectangle<int> getOscillatorBounds(int index) {
      return oscillators_[index]->isVisible() ? oscillators_[index]->getBounds() : Rectangle<int>();
    }
#else
    Rectangle<int> getOscillatorBounds(int index) { return oscillators_[index]->getBounds(); }
#endif
    const OscillatorSection* getOscillatorSection(int index) const { return oscillators_[index].get(); }

    void setWavetableName(int index, String name) { oscillators_[index]->setName(name); }

#if AQP_VITA_ENHANCED
    FilterSection* getFilterSection1() { return filter_sections_[0].get(); }
    FilterSection* getFilterSection2() { return filter_sections_[1].get(); }
#else
    FilterSection* getFilterSection1() { return filter_section_1_.get(); }
    FilterSection* getFilterSection2() { return filter_section_2_.get(); }
#endif
    OscillatorSection* getOscillatorSection(int index) { return oscillators_[index].get(); }

  private:
    void updateCoveredOscillators();

    std::unique_ptr<FilterSection> filter_section_1_;
    std::unique_ptr<FilterSection> filter_section_2_;
    std::unique_ptr<OscillatorSection> oscillators_[vital::kNumOscillators];
    std::unique_ptr<SampleSection> sample_section_;
    std::unique_ptr<SpectralWarpEditor> spectral_warp_editors_[vital::kNumOscillators];
#if AQP_VITA_ENHANCED
    enum { kOscillatorList, kSamplerList, kFilterList, kNumLists };
    static constexpr int kShown[kNumLists] = { 3, 1, 2 };
    static constexpr int kMinCount[kNumLists] = { 3, 1, 2 };
    static constexpr int kMaxCount[kNumLists] = { vital::kNumOscillators, vital::kNumSamplers, vital::kNumFilters };
    void layoutLists();
    void listsChanged();
    void resetSlot(int list, int index);
    int filterOf(FilterSection* section) const;
    int counts_[kNumLists] = { 3, 1, 2 };
    int scrolls_[kNumLists] = { 0, 0, 0 };
    std::unique_ptr<FilterSection> filter_sections_[vital::kNumFilters];
    std::unique_ptr<SampleSection> sample_sections_[vital::kNumSamplers];
    std::unique_ptr<AqScrollBar> bars_[kNumLists];
    std::unique_ptr<AqPlusMinusTile> tiles_[kNumLists];
    int itemSize(int list) const;
    int listAt(Point<int> position) const;
    int drag_list_ = -1;
    int drag_start_scroll_ = 0;
    Point<int> drag_start_;
    Rectangle<int> list_areas_[kNumLists];
#endif

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(SynthesisInterface)
};

