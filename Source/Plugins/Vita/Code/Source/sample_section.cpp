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

#include "sample_section.h"
#include "vita_file_chooser.h"

#include "load_save.h"
#include "skin.h"
#include "fonts.h"
#include "paths.h"
#include "sample_viewer.h"
#include "synth_button.h"
#include "synth_gui_interface.h"
#include "synth_slider.h"
#include "synth_strings.h"
#include "text_look_and_feel.h"
#include "vita_wavetables.h"

SampleSection::SampleSection(String name) : SynthSection(std::move(name)), sample_(nullptr) {
  transpose_quantize_button_ = std::make_unique<TransposeQuantizeButton>();
  addOpenGlComponent(transpose_quantize_button_.get());
  transpose_quantize_button_->addQuantizeListener(this);

  transpose_ = std::make_unique<SynthSlider>("sample_transpose");
  addSlider(transpose_.get());
  transpose_->setLookAndFeel(TextLookAndFeel::instance());
  transpose_->setSliderStyle(Slider::RotaryHorizontalVerticalDrag);
  transpose_->setSensitivity(kTransposeMouseSensitivity);
  transpose_->setTextEntrySizePercent(1.0f, 0.7f);
  transpose_->setShiftIndexAmount(vital::kNotesPerOctave);
  transpose_->overrideValue(Skin::kTextComponentOffset, 0.0f);
  transpose_->setModulationBarRight(false);

  tune_ = std::make_unique<SynthSlider>("sample_tune");
  addSlider(tune_.get());
  tune_->setLookAndFeel(TextLookAndFeel::instance());
  tune_->setSliderStyle(Slider::RotaryHorizontalVerticalDrag);
  tune_->setMaxDisplayCharacters(3);
  tune_->setMaxDecimalPlaces(0);
  tune_->setTextEntrySizePercent(1.0f, 0.7f);
  tune_->overrideValue(Skin::kTextComponentOffset, 0.0f);

  level_ = std::make_unique<SynthSlider>("sample_level");
  addSlider(level_.get());
  level_->setSliderStyle(Slider::RotaryHorizontalVerticalDrag);

  pan_ = std::make_unique<SynthSlider>("sample_pan");
  addSlider(pan_.get());
  pan_->setBipolar();
  pan_->setSliderStyle(Slider::RotaryHorizontalVerticalDrag);

  sample_viewer_ = std::make_unique<SampleViewer>();
  addOpenGlComponent(sample_viewer_.get());
  addAndMakeVisible(sample_viewer_.get());
  sample_viewer_->addListener(this);

  preset_selector_ = std::make_unique<PresetSelector>();
  addSubSection(preset_selector_.get());
  preset_selector_->addListener(this);
  setPresetSelector(preset_selector_.get());

  destination_selector_ = std::make_unique<ShapeButton>("Destination", Colour(0xff666666),
                                                        Colour(0xffaaaaaa), Colour(0xff888888));

  current_destination_ = 0;
  destination_control_name_ = aqName("sample_destination");
  destination_text_ = std::make_unique<PlainTextComponent>("Destination Text", "---");
  addOpenGlComponent(destination_text_.get());

  addAndMakeVisible(destination_selector_.get());
  destination_selector_->addListener(this);
  destination_selector_->setTriggeredOnMouseDown(true);
  destination_selector_->setShape(Path(), true, true, true);

  prev_destination_ = std::make_unique<OpenGlShapeButton>("Prev Destination");
  addAndMakeVisible(prev_destination_.get());
  addOpenGlComponent(prev_destination_->getGlComponent());
  prev_destination_->addListener(this);
  prev_destination_->setShape(Paths::prev());

  next_destination_ = std::make_unique<OpenGlShapeButton>("Next Destination");
  addAndMakeVisible(next_destination_.get());
  addOpenGlComponent(next_destination_->getGlComponent());
  next_destination_->addListener(this);
  next_destination_->setShape(Paths::next());

  keytrack_ = std::make_unique<OpenGlShapeButton>("sample_keytrack");
  keytrack_->useOnColors(true);
  keytrack_->setClickingTogglesState(true);
  addButton(keytrack_.get());
  keytrack_->addListener(this);
  keytrack_->setShape(Paths::keyboard());

  random_phase_ = std::make_unique<OpenGlShapeButton>("sample_random_phase");
  random_phase_->useOnColors(true);
  random_phase_->setClickingTogglesState(true);
  addButton(random_phase_.get());
  random_phase_->addListener(this);
  random_phase_->addListener(this);
  random_phase_->setShape(Paths::shuffle());

  loop_ = std::make_unique<OpenGlShapeButton>("sample_loop");
  loop_->useOnColors(true);
  loop_->setClickingTogglesState(true);
  addButton(loop_.get());
  loop_->addListener(this);
  loop_->setShape(Paths::loop());

  bounce_ = std::make_unique<OpenGlShapeButton>("sample_bounce");
  bounce_->useOnColors(true);
  bounce_->setClickingTogglesState(true);
  addButton(bounce_.get());
  bounce_->addListener(this);
  bounce_->setShape(Paths::bounce());

  on_ = std::make_unique<SynthButton>("sample_on");
  addButton(on_.get());
  setActivator(on_.get());
  setSkinOverride(Skin::kSample);
}

SampleSection::~SampleSection() = default;

void SampleSection::parentHierarchyChanged() {
  SynthGuiInterface* parent = findParentComponentOfClass<SynthGuiInterface>();

  if (sample_ == nullptr && parent) {
#if AQP_VITA_ENHANCED
    sample_ = parent->getSynth()->getSample(samplerIndex());
#else
    sample_ = parent->getSynth()->getSample();
#endif
    sample_viewer_->setSample(sample_);
    sample_viewer_->repaintAudio();
    reset();
  }
}

void SampleSection::paintBackground(Graphics& g) {
  if (getWidth() == 0)
    return;

  paintContainer(g);
  paintHeadingText(g);

  paintKnobShadows(g);

  setLabelFont(g);
  drawLabelForComponent(g, TRANS("PAN"), pan_.get());
  drawLabelForComponent(g, TRANS("LEVEL"), level_.get());

  int widget_margin = findValue(Skin::kWidgetMargin);
  int section_width = getWidth() * 0.19f;
  int component_width = section_width - 2 * widget_margin;

  int pitch_x = findValue(Skin::kTitleWidth);
  int section2_x = getWidth() - 2 * section_width + widget_margin;
  int label_height = findValue(Skin::kLabelBackgroundHeight);
  int top_row_y = widget_margin;
  int text_component_height = destination_selector_->getY() - top_row_y - widget_margin;
  paintJointControl(g, pitch_x + widget_margin, top_row_y, component_width, text_component_height, "");

  g.drawText("PITCH", pitch_x + widget_margin, widget_margin, component_width, label_height,
             Justification::centred, false);

  float label_rounding = findValue(Skin::kLabelBackgroundRounding);
  g.setColour(findColour(Skin::kTextComponentBackground, true));

  g.fillRoundedRectangle(destination_selector_->getBounds().toFloat(), label_rounding);

  int buttons_x = section2_x + section_width;
  g.fillRoundedRectangle(buttons_x, widget_margin, component_width, getHeight() - 2 * widget_margin, label_rounding);

  g.setColour(findColour(Skin::kWidgetBackground, true));
  g.fillRoundedRectangle(sample_viewer_->getX(), widget_margin,
                         sample_viewer_->getWidth(), getHeight() - 2 * widget_margin,
                         findValue(Skin::kWidgetRoundedCorner));

  paintChildrenBackgrounds(g);
  paintBorder(g);
}

void SampleSection::setActive(bool active) {
  sample_viewer_->setActive(active);
  SynthSection::setActive(active);
}

void SampleSection::resized() {
  SynthSection::resized();

  preset_selector_->setColour(Skin::kIconButtonOff, findColour(Skin::kUiButton, true));
  preset_selector_->setColour(Skin::kIconButtonOffHover, findColour(Skin::kUiButtonHover, true));
  preset_selector_->setColour(Skin::kIconButtonOffPressed, findColour(Skin::kUiButtonPressed, true));

  destination_text_->setColor(findColour(Skin::kBodyText, true));

  int title_width = getTitleWidth();
  int widget_margin = findValue(Skin::kWidgetMargin);
  int pitch_x = title_width;
  int pitch_width = getWidth() * 0.19f;
  int sample_x = pitch_x + pitch_width;
  int section2_x = getWidth() - 2 * pitch_width + widget_margin;
  int slider_x = section2_x + widget_margin - getSliderWidth() + getSliderOverlapWithSpace();

  int sample_width = slider_x - sample_x + getSliderOverlapWithSpace();
  int label_height = findValue(Skin::kLabelBackgroundHeight);
  int top_row_y = widget_margin;
  int level_pan_width = pitch_width;

  int destination_x = pitch_x + widget_margin;
  int destination_y = getHeight() - label_height - widget_margin;
  destination_selector_->setBounds(destination_x, destination_y, pitch_width - 2 * widget_margin, label_height);
  destination_text_->setBounds(destination_selector_->getBounds());
  destination_text_->setTextSize(findValue(Skin::kLabelHeight));

  prev_destination_->setBounds(destination_x, destination_y, label_height, label_height);
  next_destination_->setBounds(destination_selector_->getRight() - label_height, destination_y,
                               label_height, label_height);

  int text_component_height = destination_selector_->getY() - top_row_y - widget_margin;
  placeJointControls(pitch_x + widget_margin, top_row_y, pitch_width - 2 * widget_margin, text_component_height,
                     transpose_.get(), tune_.get(), transpose_quantize_button_.get());

  placeKnobsInArea(Rectangle<int>(section2_x, 0, level_pan_width, getHeight()), { level_.get(), pan_.get() });

  sample_viewer_->setBounds(sample_x, title_width - widget_margin, sample_width, getHeight() - title_width);
  preset_selector_->setBounds(sample_x, widget_margin, sample_width, title_width - 2 * widget_margin);

  destination_text_->setBounds(destination_selector_->getBounds());
  destination_text_->setTextSize(findValue(Skin::kLabelHeight));

  int buttons_x = section2_x + level_pan_width;
  int buttons_width = getWidth() - buttons_x - widget_margin;
  int buttons_height = getHeight() - 2 * widget_margin;
  int button_width = std::min(buttons_height / 2, buttons_width / 2);
  int button_padding_x = (buttons_width - 2 * button_width) / 3;

  int button_x1 = buttons_x + button_padding_x;
  int button_x2 = buttons_x + buttons_width - button_width - button_padding_x;
  keytrack_->setBounds(button_x1, widget_margin, button_width, button_width);
  loop_->setBounds(button_x1, widget_margin + buttons_height / 2, button_width, button_width);
  random_phase_->setBounds(button_x2, widget_margin, button_width, button_width);
  bounce_->setBounds(button_x2, widget_margin + buttons_height / 2, button_width, button_width);
}

void SampleSection::reset() {
  SynthSection::reset();
  preset_selector_->setText(sample_viewer_->getName());
  sample_viewer_->repaintAudio();
}

void SampleSection::loadFile(const File& file) {
  static constexpr int kMaxFileSamples = 17640000;
  preset_selector_->setText(file.getFileNameWithoutExtension());
  sample_->setLastBrowsedFile(file.getFullPathName().toStdString());

  std::unique_ptr<AudioFormatReader> format_reader(sample_viewer_->formatManager().createReaderFor(file));

  if (format_reader) {
    int num_samples = (int)std::min<long long>(format_reader->lengthInSamples, kMaxFileSamples);
    sample_buffer_.setSize(format_reader->numChannels, num_samples);
    format_reader->read(&sample_buffer_, 0, num_samples, 0, true, true);
    if (sample_buffer_.getNumChannels() > 1) {
      sample_->loadSample(sample_buffer_.getReadPointer(0), sample_buffer_.getReadPointer(1),
                          num_samples, format_reader->sampleRate);
    }
    else
      sample_->loadSample(sample_buffer_.getReadPointer(0), num_samples, format_reader->sampleRate);
    sample_->setName(file.getFileNameWithoutExtension().toStdString());
  }

  preset_selector_->setText(sample_viewer_->getName());
  sample_viewer_->repaintAudio();
}

void SampleSection::setAllValues(vital::control_map& controls) {
  preset_selector_->setText(sample_viewer_->getName());
  transpose_quantize_button_->setValue(static_cast<int>(controls[aqName("sample_transpose_quantize")]->value()));
  SynthSection::setAllValues(controls);

  current_destination_ = controls[destination_control_name_]->value();
  setupDestination();
}

void SampleSection::buttonClicked(Button* clicked_button) {
  if (clicked_button == destination_selector_.get()) {
    PopupItems options;
    int num_source_destinations = vital::constants::kNumSourceDestinations;
    for (int i = 0; i < num_source_destinations; ++i)
      options.addItem(i, strings::kDestinationMenuNames[i]);

    showPopupSelector(this, Point<int>(clicked_button->getX(), clicked_button->getBottom()),options,
                      [=](int selection) { setDestinationSelected(selection); });
  }
  else if (clicked_button == prev_destination_.get()) {
    int new_destination = current_destination_ - 1 + vital::constants::kNumSourceDestinations;
    setDestinationSelected(new_destination % vital::constants::kNumSourceDestinations);
  }
  else if (clicked_button == next_destination_.get()) {
    int new_destination = (current_destination_ + 1) % vital::constants::kNumSourceDestinations;
    setDestinationSelected(new_destination);
  }
  else
    SynthSection::buttonClicked(clicked_button);
}

void SampleSection::setDestinationSelected(int selection) {
  current_destination_ = selection;
  setupDestination();

  SynthGuiInterface* parent = findParentComponentOfClass<SynthGuiInterface>();
  if (parent)
    parent->getSynth()->valueChangedInternal(destination_control_name_, current_destination_);
}

void SampleSection::setupDestination() {
  for (Listener* listener : listeners_)
    listener->sampleDestinationChanged(this, current_destination_);

  destination_text_->setText(strings::kDestinationNames[current_destination_]);
}

void SampleSection::toggleFilterInput(int filter_index, bool on) {
  vital::constants::SourceDestination current_destination = (vital::constants::SourceDestination)current_destination_;
  if (filter_index == 0)
    setDestinationSelected(vital::constants::toggleFilter1(current_destination, on));
  else
    setDestinationSelected(vital::constants::toggleFilter2(current_destination, on));
}

void SampleSection::loadLibraryEntry(const VitaLibrary::Entry& entry) {
  static constexpr int kMaxFileSamples = 17640000;
  if (!entry.isAudio())
    return;

  std::unique_ptr<AudioFormatReader> format_reader(
      sample_viewer_->formatManager().createReaderFor(std::make_unique<MemoryInputStream>(entry.audio, true)));
  if (format_reader == nullptr)
    return;

  int num_samples = (int)std::min<long long>(format_reader->lengthInSamples, kMaxFileSamples);
  sample_buffer_.setSize(format_reader->numChannels, num_samples);
  format_reader->read(&sample_buffer_, 0, num_samples, 0, true, true);
  if (sample_buffer_.getNumChannels() > 1) {
    sample_->loadSample(sample_buffer_.getReadPointer(0), sample_buffer_.getReadPointer(1),
                        num_samples, format_reader->sampleRate);
  }
  else
    sample_->loadSample(sample_buffer_.getReadPointer(0), num_samples, format_reader->sampleRate);
  sample_->setName(entry.name);

  preset_selector_->setText(sample_viewer_->getName());
  sample_viewer_->repaintAudio();
}

void SampleSection::prevClicked() {
  loadNeighbourFromLibrary(VitaLibrary::kSample, preset_selector_->getText(), -1,
                           [this](const VitaLibrary::Entry& entry) { loadLibraryEntry(entry); });
}

void SampleSection::nextClicked() {
  loadNeighbourFromLibrary(VitaLibrary::kSample, preset_selector_->getText(), 1,
                           [this](const VitaLibrary::Entry& entry) { loadLibraryEntry(entry); });
}

void SampleSection::textMouseDown(const MouseEvent& e) {
  // (Aquanode 7.0.3) below the library: the sample's own generators
  Component::SafePointer<SampleSection> safe(this);
  std::vector<std::pair<std::string, std::function<void()>>> extras;
  for (const char* noise : { "White Noise", "Pink Noise", "Brown Noise" })
    extras.push_back({ std::string("Generate: ") + noise, [safe, noise] { if (safe) safe->makeNamedSample(noise); } });
  extras.push_back({ "Generate: Memory Noise", [safe] { if (safe) safe->makeMemoryNoise(); } });
  if (aquanodeSampleMaker()) {
    extras.push_back({ "Generate: Drum Loop (Cove Groove)", [safe] { if (safe) safe->makeWithAquanode(0); } });
    extras.push_back({ "Generate: Chord (a synth of Aquanode's)", [safe] { if (safe) safe->makeWithAquanode(1); } });
  }

  showLibraryBrowser(preset_selector_.get(), VitaLibrary::kSample, preset_selector_->getText(),
                     [this] {
    vitaBrowse(this, VitaBrowseMode::kOpen, "Load Sample", File(), vital::kSampleExtensionsList,
               [this](const File& file) {
      addFileToLibrary(file, VitaLibrary::kSample);
      loadFile(file);
    });
  },
  [this](const VitaLibrary::Entry& entry) { loadLibraryEntry(entry); }, nullptr, extras);
}

void SampleSection::loadGenerated(const vital::mono_float* left, const vital::mono_float* right, int length, int sample_rate,
                                  const std::string& name) {
  if (length < vital::Sample::kMinSize)
    return;
  if (right != nullptr)
    sample_->loadSample(left, right, length, sample_rate);
  else
    sample_->loadSample(left, length, sample_rate);
  sample_->setName(name);
  sample_->setLastBrowsedFile("");
  preset_selector_->setText(sample_viewer_->getName());
  sample_viewer_->repaintAudio();
}

void SampleSection::makeNamedSample(const std::string& name) {
  // two seconds, a new one every time
  constexpr int kRate = 44100;
  std::vector<vital::mono_float> data;
  const uint32_t seed = (uint32_t)Random::getSystemRandom().nextInt();
  if (vital::Sample::generateNamed(name, 2 * kRate, seed, data))
    loadGenerated(data.data(), nullptr, (int)data.size(), kRate, name);
}

void SampleSection::makeMemoryNoise() {
  // What the sampler played when a preset's sample came without its data: memory read as sound.
  // Now on purpose, and only memory of Vita's own - the patch as text, its tables' numbers as they
  // lie in memory (16 bits at a time), a few zero runs - in pieces, a new mix every time. Two
  // seconds, both sides their own.
  constexpr int kRate = 44100, kLength = 2 * kRate;
  std::string text;
  if (SynthGuiInterface* parent = findParentComponentOfClass<SynthGuiInterface>())
    text = parent->getSynth()->saveToJson().dump();
  if (text.empty())
    text = "{\"synth_version\":\"1.5.5\"}";

  std::vector<float> table;
  {
    std::string table_name;
    const int index = Random::getSystemRandom().nextInt(16);
    table = VitaWavetables::defaultFrames(index, table_name);
    if (table.empty())
      table.assign(2048, 0.25f);
  }
  const auto* table_words = reinterpret_cast<const int16_t*>(table.data());
  const int table_count = (int)(table.size() * sizeof(float) / sizeof(int16_t));

  Random random;
  std::vector<vital::mono_float> left((size_t)kLength), right((size_t)kLength);
  for (auto* side : { &left, &right }) {
    int at = 0;
    while (at < kLength) {
      const int run = std::min(kLength - at, 64 + random.nextInt(3000));
      const int kind = random.nextInt(10);
      if (kind < 4) {                // the patch's text, two letters a sample
        const int from = random.nextInt((int)std::max<size_t>(1, text.size() - 1));
        for (int i = 0; i < run; ++i) {
          const size_t p = (size_t)(from + 2 * i) % (text.size() - 1);
          const int16_t word = (int16_t)((unsigned char)text[p] | ((unsigned char)text[p + 1] << 8));
          (*side)[(size_t)(at + i)] = word / 32768.0f;
        }
      }
      else if (kind < 9) {           // a table's numbers, their bits read as samples
        const int from = random.nextInt(std::max(1, table_count));
        for (int i = 0; i < run; ++i)
          (*side)[(size_t)(at + i)] = table_words[(from + i) % table_count] / 32768.0f;
      }
      else {                         // cleared memory
        for (int i = 0; i < run; ++i)
          (*side)[(size_t)(at + i)] = 0.0f;
      }
      at += run;
    }
    // at a level beside the others (raw memory is as loud as numbers get)
    for (auto& v : *side)
      v *= 0.5f;
  }
  loadGenerated(left.data(), right.data(), kLength, kRate, "Memory Noise");
}

void SampleSection::makeWithAquanode(int kind) {
  auto& maker = aquanodeSampleMaker();
  if (!maker)
    return;
  preset_selector_->setText(kind == 0 ? "Making a Drum Loop..." : "Making a Chord...");
  Component::SafePointer<SampleSection> safe(this);
  maker(kind, (juce::uint32)Random::getSystemRandom().nextInt(), [safe](juce::AudioBuffer<float> audio, double rate, juce::String name) {
    if (safe == nullptr)
      return;
    if (audio.getNumSamples() < vital::Sample::kMinSize) {
      safe->preset_selector_->setText(safe->sample_viewer_->getName());
      return;
    }
    safe->loadGenerated(audio.getReadPointer(0), audio.getNumChannels() > 1 ? audio.getReadPointer(1) : nullptr,
                        audio.getNumSamples(), (int)std::lround(rate), name.toStdString());
  });
}

void SampleSection::quantizeUpdated() {
  int value = transpose_quantize_button_->getValue();
  SynthGuiInterface* parent = findParentComponentOfClass<SynthGuiInterface>();
  if (parent)
    parent->getSynth()->valueChangedInternal(aqName("sample_transpose_quantize"), value);
}
