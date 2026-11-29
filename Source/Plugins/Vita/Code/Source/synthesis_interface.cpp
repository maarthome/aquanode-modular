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

#include "synthesis_interface.h"

#include "filter_section.h"
#include "oscillator_section.h"
#include "producers_module.h"
#include "synth_oscillator.h"
#include "sample_section.h"
#include "spectral_warp_editor.h"
#if AQP_VITA_ENHANCED
#include "full_interface.h"
#include "synth_gui_interface.h"
#include "synth_base.h"
#include "synth_parameters.h"
#include "skin.h"
#endif

#if !AQP_VITA_ENHANCED
SynthesisInterface::SynthesisInterface(const vital::output_map& mono_modulations,
                                       const vital::output_map& poly_modulations,
                                       LineGenerator* const* spectral_warp_curves) : SynthSection("synthesis") {
  filter_section_2_ = std::make_unique<FilterSection>(2, mono_modulations, poly_modulations);
  addSubSection(filter_section_2_.get());
  filter_section_2_->addListener(this);

  filter_section_1_ = std::make_unique<FilterSection>(1, mono_modulations, poly_modulations);
  addSubSection(filter_section_1_.get());
  filter_section_1_->addListener(this);

  for (int i = 0; i < vital::kNumOscillators; ++i) {
    oscillators_[i] = std::make_unique<OscillatorSection>(i, mono_modulations, poly_modulations);
    addSubSection(oscillators_[i].get());
    oscillators_[i]->addListener(this);
  }

  sample_section_ = std::make_unique<SampleSection>("SMP");
  addSubSection(sample_section_.get());
  sample_section_->addListener(this);

  if (spectral_warp_curves) {
    for (int i = 0; i < vital::kNumOscillators; ++i) {
      spectral_warp_editors_[i] = std::make_unique<SpectralWarpEditor>(i, spectral_warp_curves[i]);
      addSubSection(spectral_warp_editors_[i].get(), false);
      addChildComponent(spectral_warp_editors_[i].get());
      spectral_warp_editors_[i]->addListener(this);
      oscillators_[i]->setSpectralWarp(spectral_warp_curves[i], spectral_warp_editors_[i]->getPhaseSlider());
    }
  }

  setOpaque(false);
}

#endif

SynthesisInterface::~SynthesisInterface() { }

void SynthesisInterface::paintBackground(Graphics& g) {
  paintChildrenBackgrounds(g);
#if AQP_VITA_ENHANCED
  // the lists' scroll bars and + / - tiles (into the background, as Vita's own sections are drawn)
  Colour body = findColour(Skin::kBody, true);
  Colour text = findColour(Skin::kBodyText, true);
  float rounding = findValue(Skin::kBodyRounding);
  for (int list = 0; list < kNumLists; ++list) {
    if (bars_[list] && bars_[list]->isVisible() && bars_[list]->getWidth() > 0) {
      Graphics::ScopedSaveState state(g);
      g.setOrigin(bars_[list]->getPosition());
      bars_[list]->draw(g, body, text.withMultipliedAlpha(0.35f));
    }
    if (tiles_[list] && tiles_[list]->isVisible() && tiles_[list]->getWidth() > 0) {
      Graphics::ScopedSaveState state(g);
      g.setOrigin(tiles_[list]->getPosition());
      tiles_[list]->draw(g, body, findColour(Skin::kLightenScreen, true), text, rounding);
    }
  }
#endif
}

#if !AQP_VITA_ENHANCED
void SynthesisInterface::resized() {
  int padding = getPadding();
  int active_width = getWidth() - padding;
  int width_left = (active_width - padding) / 2;
  int width_right = active_width - width_left;
  int right_x = width_left + padding;

  int oscillator_margin = oscillators_[0]->findValue(Skin::kWidgetMargin);
  int oscillator_height = 2 * (int)oscillators_[0]->getKnobSectionHeight() - oscillator_margin;

  for (int i = 0; i < vital::kNumOscillators; ++i)
    oscillators_[i]->setBounds(0, i * (oscillator_height + padding), getWidth(), oscillator_height);

  // Spectral warp editors cover the neighbouring oscillator row (as in 1.5.5), right of the controls.
  for (int i = 0; i < vital::kNumOscillators; ++i) {
    if (spectral_warp_editors_[i] == nullptr)
      continue;
    int target = i + 1 < vital::kNumOscillators ? i + 1 : i - 1;
    Rectangle<int> row = oscillators_[target]->getBounds();
    Rectangle<float> wave = oscillators_[target]->getWavetableRelativeBounds();
    int x = row.getX() + wave.getX() * row.getWidth();
    spectral_warp_editors_[i]->setBounds(x, row.getY(), row.getRight() - x, row.getHeight());
  }

  int sample_y = oscillators_[vital::kNumOscillators - 1]->getBottom() + padding;
  int sample_height = sample_section_->getKnobSectionHeight();
  int filter_y = sample_y + sample_height + findValue(Skin::kLargePadding);
  int filter_height = getHeight() - filter_y;

  sample_section_->setBounds(0, sample_y, getWidth(), sample_height);

  filter_section_1_->setBounds(0, filter_y, width_left, filter_height);
  filter_section_2_->setBounds(right_x, filter_y, width_right, filter_height);
  SynthSection::resized();
}

#endif

void SynthesisInterface::visibilityChanged() {
  if (isShowing()) {
    for (int i = 0; i < vital::kNumOscillators; ++i)
      oscillators_[i]->loadBrowserState();
  }
}

void SynthesisInterface::distortionTypeChanged(OscillatorSection* section, int distortion_type) {
  bool dependents[vital::kNumOscillators];
  for (int i = 0; i < vital::kNumOscillators; ++i)
    dependents[i] = false;

  int index = section->index();
  int last_index = index;
  while (!dependents[index]) {
    dependents[index] = true;
    last_index = index;
    int type = oscillators_[index]->getDistortion();
    if (vital::SynthOscillator::isFirstModulation(type))
      index = vital::ProducersModule::getFirstModulationIndex(index);
    else if (vital::SynthOscillator::isSecondModulation(type))
      index = vital::ProducersModule::getSecondModulationIndex(index);
    else
      return;
  }

  oscillators_[last_index]->resetOscillatorModulationDistortionType();
}

#if !AQP_VITA_ENHANCED
void SynthesisInterface::oscillatorDestinationChanged(OscillatorSection* section, int destination) {
  bool filter1_on = destination == vital::constants::kFilter1 || destination == vital::constants::kDualFilters;
  bool filter2_on = destination == vital::constants::kFilter2 || destination == vital::constants::kDualFilters;
  for (int i = 0; i < vital::kNumOscillators; ++i) {
    if (oscillators_[i].get() == section) {
      filter_section_1_->setOscillatorInput(i, filter1_on);
      filter_section_2_->setOscillatorInput(i, filter2_on);
    }
  }
}

void SynthesisInterface::filterSerialSelected(FilterSection* section) {
  if (section == filter_section_1_.get())
    filter_section_2_->clearFilterInput();
  else
    filter_section_1_->clearFilterInput();
}

void SynthesisInterface::oscInputToggled(FilterSection* section, int index, bool on) {
  int filter_index = section == filter_section_1_.get() ? 0 : 1;
  oscillators_[index]->toggleFilterInput(filter_index, on);
}

void SynthesisInterface::sampleInputToggled(FilterSection* section, bool on) {
  int filter_index = section == filter_section_1_.get() ? 0 : 1;
  sample_section_->toggleFilterInput(filter_index, on);
}

void SynthesisInterface::sampleDestinationChanged(SampleSection* section, int destination) {
  bool filter1_on = destination == vital::constants::kFilter1 || destination == vital::constants::kDualFilters;
  bool filter2_on = destination == vital::constants::kFilter2 || destination == vital::constants::kDualFilters;
  filter_section_1_->setSampleInput(filter1_on);
  filter_section_2_->setSampleInput(filter2_on);
}

#endif

void SynthesisInterface::spectralWarpEditorRequested(OscillatorSection* section) {
  for (int i = 0; i < vital::kNumOscillators; ++i) {
    if (spectral_warp_editors_[i] == nullptr)
      continue;
    bool show = oscillators_[i].get() == section && !spectral_warp_editors_[i]->isVisible();
    spectral_warp_editors_[i]->setVisible(show);
    if (show)
      spectral_warp_editors_[i]->toFront(false);
  }
  updateCoveredOscillators();
}

#if !AQP_VITA_ENHANCED
void SynthesisInterface::updateCoveredOscillators() {
  // The editor sits over the neighbouring oscillator row; hide that row while it is open.
  bool covered[vital::kNumOscillators] = { false };
  for (int i = 0; i < vital::kNumOscillators; ++i) {
    if (spectral_warp_editors_[i] && spectral_warp_editors_[i]->isVisible())
      covered[i + 1 < vital::kNumOscillators ? i + 1 : i - 1] = true;
  }
  for (int i = 0; i < vital::kNumOscillators; ++i)
    oscillators_[i]->setVisible(!covered[i]);
  repaintBackground();
}

#endif

void SynthesisInterface::spectralWarpEditorClosed(SpectralWarpEditor* editor) {
  updateCoveredOscillators();
}

#if AQP_VITA_ENHANCED
//==================================================================================================
// (Aquanode 7.1.7, 7.2.0) Enhanced Vita's synthesis page: the oscillators, the samplers and the filters
// each a list of its own, shown three, one and two at a time. A finger (or the mouse) dragged on a
// section's free part moves its list a whole item at a time - up and down, the filters sideways - and
// so does its scroll bar (at the right; the filters' under them). The last item is a tile: + adds one
// (shown and on), - takes the last one away (its knobs back to where they start). The counts are the
// patch's osc_count, sample_count and filter_count.
//==================================================================================================
static const char* const kCountNames[] = { "osc_count", "sample_count", "filter_count" };

SynthesisInterface::SynthesisInterface(const vital::output_map& mono_modulations,
                                       const vital::output_map& poly_modulations,
                                       LineGenerator* const* spectral_warp_curves) : SynthSection("synthesis") {
  for (int i = vital::kNumFilters - 1; i >= 0; --i) {
    filter_sections_[i] = std::make_unique<FilterSection>(i + 1, mono_modulations, poly_modulations);
    addSubSection(filter_sections_[i].get());
    filter_sections_[i]->addListener(this);
  }

  for (int i = 0; i < vital::kNumOscillators; ++i) {
    oscillators_[i] = std::make_unique<OscillatorSection>(i, mono_modulations, poly_modulations);
    addSubSection(oscillators_[i].get());
    oscillators_[i]->addListener(this);
  }

  for (int i = 0; i < vital::kNumSamplers; ++i) {
    if (i == 0)
      sample_sections_[i] = std::make_unique<SampleSection>("SMP");
    else {
      // sampler 2's knobs are sample_2_..., its section "SMP 2"
      AqScopedNames names("sample_", "sample_" + std::to_string(i + 1) + "_");
      sample_sections_[i] = std::make_unique<SampleSection>("SMP " + String(i + 1));
    }
    addSubSection(sample_sections_[i].get());
    sample_sections_[i]->addListener(this);
  }

  if (spectral_warp_curves) {
    for (int i = 0; i < vital::kNumOscillators; ++i) {
      spectral_warp_editors_[i] = std::make_unique<SpectralWarpEditor>(i, spectral_warp_curves[i]);
      addSubSection(spectral_warp_editors_[i].get(), false);
      addChildComponent(spectral_warp_editors_[i].get());
      spectral_warp_editors_[i]->addListener(this);
      oscillators_[i]->setSpectralWarp(spectral_warp_curves[i], spectral_warp_editors_[i]->getPhaseSlider());
    }
  }

  for (int list = 0; list < kNumLists; ++list) {
    bars_[list] = std::make_unique<AqScrollBar>(list != kFilterList);
    bars_[list]->onScroll = [this, list](int first) { scrollListTo(list, first); };
    addAndMakeVisible(bars_[list].get());
    tiles_[list] = std::make_unique<AqPlusMinusTile>();
    tiles_[list]->onPlus = [this, list] { addToList(list); };
    tiles_[list]->onMinus = [this, list] { removeFromList(list); };
    addChildComponent(tiles_[list].get());
  }

  // the drags on the sections' free parts come here too
  addMouseListener(this, true);
  setOpaque(false);
}

void SynthesisInterface::resized() {
  layoutLists();
  SynthSection::resized();
}

int SynthesisInterface::itemSize(int list) const {
  if (list == kFilterList)
    return std::max(1, list_areas_[list].getWidth() / kShown[list]);
  return std::max(1, list_areas_[list].getHeight() / kShown[list]);
}

int SynthesisInterface::listAt(Point<int> position) const {
  for (int list = 0; list < kNumLists; ++list) {
    if (list_areas_[list].contains(position))
      return list;
  }
  return -1;
}

void SynthesisInterface::layoutLists() {
  if (getWidth() <= 0 || getHeight() <= 0)
    return;
  int padding = getPadding();
  int bar_width = std::max(4, (int)(findValue(Skin::kLargePadding) * 0.7f));
  int width = getWidth() - bar_width - padding;

  int oscillator_margin = oscillators_[0]->findValue(Skin::kWidgetMargin);
  int oscillator_height = 2 * (int)oscillators_[0]->getKnobSectionHeight() - oscillator_margin;
  int oscillators_height = 3 * oscillator_height + 2 * padding;
  list_areas_[kOscillatorList] = Rectangle<int>(0, 0, width, oscillators_height + padding);

  // the oscillators in their three places, the tile after the last
  for (int i = 0; i <= vital::kNumOscillators; ++i) {
    int slot = i - scrolls_[kOscillatorList];
    bool shown = i <= counts_[kOscillatorList] && slot >= 0 && slot < kShown[kOscillatorList];
    Rectangle<int> bounds(0, slot * (oscillator_height + padding), width, oscillator_height);
    if (i < vital::kNumOscillators) {
      bool real = i < counts_[kOscillatorList];
      oscillators_[i]->setVisible(real && shown);
      if (real && shown)
        oscillators_[i]->setBounds(bounds);
    }
    if (i == counts_[kOscillatorList]) {
      tiles_[kOscillatorList]->setVisible(shown);
      if (shown)
        tiles_[kOscillatorList]->setBounds(bounds);
    }
  }
  bars_[kOscillatorList]->setBounds(width + padding, 0, bar_width, oscillators_height);

  // a spectral warp editor over the place next to its oscillator's (as in 1.5.5), right of the controls
  for (int i = 0; i < vital::kNumOscillators; ++i) {
    if (spectral_warp_editors_[i] == nullptr)
      continue;
    int slot = i - scrolls_[kOscillatorList];
    if (slot < 0 || slot >= 3 || i >= counts_[kOscillatorList]) {
      spectral_warp_editors_[i]->setVisible(false);
      continue;
    }
    int target_slot = slot + 1 < 3 ? slot + 1 : slot - 1;
    Rectangle<int> row(0, target_slot * (oscillator_height + padding), width, oscillator_height);
    Rectangle<float> wave = oscillators_[i]->getWavetableRelativeBounds();
    int x = row.getX() + wave.getX() * row.getWidth();
    spectral_warp_editors_[i]->setBounds(x, row.getY(), row.getRight() - x, row.getHeight());
  }

  int sample_y = oscillators_height + padding;
  int sample_height = sample_sections_[0]->getKnobSectionHeight();
  list_areas_[kSamplerList] = Rectangle<int>(0, sample_y, width, sample_height);
  for (int i = 0; i <= vital::kNumSamplers; ++i) {
    bool shown = i <= counts_[kSamplerList] && i == scrolls_[kSamplerList];
    Rectangle<int> bounds(0, sample_y, width, sample_height);
    if (i < vital::kNumSamplers) {
      bool real = i < counts_[kSamplerList];
      sample_sections_[i]->setVisible(real && shown);
      if (real && shown)
        sample_sections_[i]->setBounds(bounds);
    }
    if (i == counts_[kSamplerList]) {
      tiles_[kSamplerList]->setVisible(shown);
      if (shown)
        tiles_[kSamplerList]->setBounds(bounds);
    }
  }
  bars_[kSamplerList]->setBounds(width + padding, sample_y, bar_width, sample_height);

  // the filters, two side by side, their scroll bar under them
  int filter_y = sample_y + sample_height + findValue(Skin::kLargePadding);
  int filter_bar_height = bar_width;
  int filter_height = getHeight() - filter_y - filter_bar_height - padding;
  int filters_width = getWidth();
  int column_width = (filters_width - padding) / 2;
  list_areas_[kFilterList] = Rectangle<int>(0, filter_y, filters_width, filter_height + padding + filter_bar_height);
  for (int i = 0; i <= vital::kNumFilters; ++i) {
    int slot = i - scrolls_[kFilterList];
    bool shown = i <= counts_[kFilterList] && slot >= 0 && slot < 2;
    Rectangle<int> bounds(slot == 0 ? 0 : column_width + padding, filter_y,
                          slot == 0 ? column_width : filters_width - column_width - padding, filter_height);
    if (i < vital::kNumFilters) {
      bool real = i < counts_[kFilterList];
      filter_sections_[i]->setVisible(real && shown);
      if (real && shown)
        filter_sections_[i]->setBounds(bounds);
    }
    if (i == counts_[kFilterList]) {
      tiles_[kFilterList]->setVisible(shown);
      if (shown)
        tiles_[kFilterList]->setBounds(bounds);
    }
  }
  bars_[kFilterList]->setBounds(0, filter_y + filter_height + padding, filters_width, filter_bar_height);

  for (int list = 0; list < kNumLists; ++list) {
    bars_[list]->setState(counts_[list] + 1, kShown[list], scrolls_[list]);
    tiles_[list]->can_add = counts_[list] < kMaxCount[list];
    tiles_[list]->can_remove = counts_[list] > kMinCount[list];
  }
  updateCoveredOscillators();
}

void SynthesisInterface::listsChanged() {
  for (int list = 0; list < kNumLists; ++list) {
    counts_[list] = std::max(kMinCount[list], std::min(kMaxCount[list], counts_[list]));
    // (the tile is the last item)
    scrolls_[list] = std::max(0, std::min(scrolls_[list], counts_[list] + 1 - kShown[list]));
  }
  layoutLists();
  // the advanced page follows the oscillators shown
  if (FullInterface* full = findParentComponentOfClass<FullInterface>())
    full->aqOscillatorsMoved();
  repaintBackground();
}

void SynthesisInterface::scrollList(int list, int delta) {
  scrollListTo(list, scrolls_[list] + delta);
}

void SynthesisInterface::scrollListTo(int list, int first) {
  scrolls_[list] = first;
  listsChanged();
  if (FullInterface* full = findParentComponentOfClass<FullInterface>())
    full->wakeUp();
}

// a drag on a section's free part (or the page's, or a tile) moves that section's list
void SynthesisInterface::mouseDown(const MouseEvent& e) {
  drag_list_ = -1;
  Component* origin = e.originalComponent;
  bool free_part = origin == this;
  for (int list = 0; list < kNumLists; ++list)
    free_part = free_part || origin == tiles_[list].get();
  for (auto& oscillator : oscillators_)
    free_part = free_part || origin == oscillator.get();
  for (auto& sampler : sample_sections_)
    free_part = free_part || origin == sampler.get();
  for (auto& filter : filter_sections_)
    free_part = free_part || origin == filter.get();
  if (!free_part)
    return;
  drag_start_ = e.getEventRelativeTo(this).getPosition();
  drag_list_ = listAt(drag_start_);
  if (drag_list_ >= 0)
    drag_start_scroll_ = scrolls_[drag_list_];
}

void SynthesisInterface::mouseDrag(const MouseEvent& e) {
  if (drag_list_ < 0)
    return;
  Point<int> delta = e.getEventRelativeTo(this).getPosition() - drag_start_;
  int along = drag_list_ == kFilterList ? delta.x : delta.y;
  // a whole item when the finger has gone half of one
  int steps = (int)std::round(-along / (float)itemSize(drag_list_));
  if (drag_start_scroll_ + steps != scrolls_[drag_list_])
    scrollListTo(drag_list_, drag_start_scroll_ + steps);
}

void SynthesisInterface::mouseUp(const MouseEvent&) {
  drag_list_ = -1;
}

void SynthesisInterface::addToList(int list) {
  if (counts_[list] >= kMaxCount[list])
    return;
  int index = counts_[list]++;
  SynthGuiInterface* parent = findParentComponentOfClass<SynthGuiInterface>();
  if (parent) {
    SynthBase* synth = parent->getSynth();
    synth->valueChangedInternal(kCountNames[list], counts_[list]);
    // a new oscillator or filter comes on (a sampler waits for its sample)
    if (list == kOscillatorList)
      synth->valueChangedInternal("osc_" + std::to_string(index + 1) + "_on", 1.0f);
    else if (list == kFilterList)
      synth->valueChangedInternal("filter_" + std::to_string(index + 1) + "_on", 1.0f);
  }
  // the new one shown, the tile after it
  scrolls_[list] = std::max(0, index + 2 - kShown[list]);
  listsChanged();
  if (parent)
    parent->updateFullGui();
}

void SynthesisInterface::removeFromList(int list) {
  if (counts_[list] <= kMinCount[list])
    return;
  int index = --counts_[list];
  resetSlot(list, index);
  SynthGuiInterface* parent = findParentComponentOfClass<SynthGuiInterface>();
  if (parent)
    parent->getSynth()->valueChangedInternal(kCountNames[list], counts_[list]);
  listsChanged();
  if (parent)
    parent->updateFullGui();
}

// the one taken away: its knobs back to where they start, the modulations into it gone
void SynthesisInterface::resetSlot(int list, int index) {
  SynthGuiInterface* parent = findParentComponentOfClass<SynthGuiInterface>();
  if (parent == nullptr)
    return;
  SynthBase* synth = parent->getSynth();
  std::string prefix;
  if (list == kOscillatorList)
    prefix = "osc_" + std::to_string(index + 1) + "_";
  else if (list == kSamplerList)
    prefix = "sample_" + std::to_string(index + 1) + "_";
  else
    prefix = "filter_" + std::to_string(index + 1) + "_";
  vital::control_map& controls = synth->getControls();
  for (auto& control : controls) {
    if (control.first.compare(0, prefix.size(), prefix) == 0)
      synth->valueChangedInternal(control.first, vital::Parameters::getDetails(control.first).default_value);
  }
  // (the filters' toggles for the oscillator or sampler taken away)
  if (list != kFilterList) {
    std::string source = list == kOscillatorList ? "osc" + std::to_string(index + 1)
                                                 : "sample" + (index == 0 ? std::string() : std::to_string(index + 1));
    for (int f = 2; f < vital::kNumFilters; ++f) {
      std::string name = "filter_" + std::to_string(f + 1) + "_" + source + "_input";
      if (controls.count(name))
        synth->valueChangedInternal(name, 0.0f);
    }
  }
  std::vector<vital::ModulationConnection*> gone;
  for (vital::ModulationConnection* connection : synth->getModulationConnections()) {
    if (connection->destination_name.compare(0, prefix.size(), prefix) == 0)
      gone.push_back(connection);
  }
  for (vital::ModulationConnection* connection : gone)
    synth->disconnectModulation(connection);
  if (list == kOscillatorList && synth->getWavetableCreator(index)) {
    synth->getWavetableCreator(index)->init();
    synth->getWavetableCreator(index)->render();
  }
  else if (list == kSamplerList && index > 0)
    synth->getSample(index)->init();
  else if (list == kFilterList)
    synth->getFilterCurve(index)->initDefault();
}

void SynthesisInterface::setAllValues(vital::control_map& controls) {
  SynthSection::setAllValues(controls);
  for (int list = 0; list < kNumLists; ++list) {
    if (controls.count(kCountNames[list]))
      counts_[list] = (int)std::lround(controls[kCountNames[list]]->value());
  }
  listsChanged();
}

int SynthesisInterface::filterOf(FilterSection* section) const {
  for (int i = 0; i < vital::kNumFilters; ++i) {
    if (filter_sections_[i].get() == section)
      return i;
  }
  return -1;
}

void SynthesisInterface::oscillatorDestinationChanged(OscillatorSection* section, int destination) {
  bool filter1_on = destination == vital::constants::kFilter1 || destination == vital::constants::kDualFilters;
  bool filter2_on = destination == vital::constants::kFilter2 || destination == vital::constants::kDualFilters;
  for (int i = 0; i < vital::kNumOscillators; ++i) {
    if (oscillators_[i].get() == section) {
      filter_sections_[0]->setOscillatorInput(i, filter1_on);
      filter_sections_[1]->setOscillatorInput(i, filter2_on);
    }
  }
}

void SynthesisInterface::filterSerialSelected(FilterSection* section) {
  // (filter 1 from filter 2 and filter 2 from filter 1 can't both be)
  if (section == filter_sections_[0].get())
    filter_sections_[1]->clearFilterInput();
  else if (section == filter_sections_[1].get())
    filter_sections_[0]->clearFilterInput();
}

void SynthesisInterface::oscInputToggled(FilterSection* section, int index, bool on) {
  int filter_index = filterOf(section);
  if (filter_index == 0 || filter_index == 1)
    oscillators_[index]->toggleFilterInput(filter_index, on);
}

void SynthesisInterface::sampleInputToggled(FilterSection* section, bool on) {
  sampleInputToggled(section, 0, on);
}

void SynthesisInterface::sampleInputToggled(FilterSection* section, int sampler, bool on) {
  int filter_index = filterOf(section);
  if (filter_index == 0 || filter_index == 1)
    sample_sections_[sampler]->toggleFilterInput(filter_index, on);
}

void SynthesisInterface::sampleDestinationChanged(SampleSection* section, int destination) {
  bool filter1_on = destination == vital::constants::kFilter1 || destination == vital::constants::kDualFilters;
  bool filter2_on = destination == vital::constants::kFilter2 || destination == vital::constants::kDualFilters;
  for (int i = 0; i < vital::kNumSamplers; ++i) {
    if (sample_sections_[i].get() == section) {
      filter_sections_[0]->setSampleInput(i, filter1_on);
      filter_sections_[1]->setSampleInput(i, filter2_on);
    }
  }
}

void SynthesisInterface::updateCoveredOscillators() {
  // an open spectral warp editor sits over the place next to its oscillator's: what is there is hidden
  bool covered[vital::kNumOscillators + 1] = { false };
  for (int i = 0; i < vital::kNumOscillators; ++i) {
    if (spectral_warp_editors_[i] && spectral_warp_editors_[i]->isVisible()) {
      int slot = i - scrolls_[kOscillatorList];
      int target_slot = slot + 1 < 3 ? slot + 1 : slot - 1;
      int target = scrolls_[kOscillatorList] + target_slot;
      if (target >= 0 && target <= vital::kNumOscillators)
        covered[target] = true;
    }
  }
  for (int i = 0; i < vital::kNumOscillators; ++i) {
    int slot = i - scrolls_[kOscillatorList];
    bool shown = i < counts_[kOscillatorList] && slot >= 0 && slot < 3;
    oscillators_[i]->setVisible(shown && !covered[i]);
  }
  if (covered[counts_[kOscillatorList]])
    tiles_[kOscillatorList]->setVisible(false);
  repaintBackground();
}
#endif
