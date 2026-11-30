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

#include "drag_drop_effect_order.h"

#include "skin.h"
#include "fonts.h"
#include "paths.h"
#include "synth_button.h"
#include "synth_gui_interface.h"
#include "synth_base.h"
#include "synth_strings.h"
#include "text_look_and_feel.h"
#include "utils.h"

namespace {
  Path getPathForEffect(String effect) {
    if (effect == "compressor")
      return Paths::compressor();
    if (effect == "chorus")
      return Paths::chorus();
    if (effect == "delay")
      return Paths::delay();
    if (effect == "distortion")
      return Paths::distortion();
    if (effect == "eq")
      return Paths::equalizer();
    if (effect == "filter")
      return Paths::effectsFilter();
    if (effect == "flanger")
      return Paths::flanger();
    if (effect == "phaser")
      return Paths::phaser();
    if (effect == "reverb")
      return Paths::reverb();

    return Path();
  }
}

DraggableEffect::DraggableEffect(const String& name, int order) : SynthSection(name), order_(order), hover_(false) {
  setInterceptsMouseClicks(false, true);

  StringArray tokens;
  tokens.addTokens(getName(), "_", "");
  icon_ = getPathForEffect(tokens[0].toLowerCase());

  background_ = std::make_unique<OpenGlImageComponent>("background");
  addOpenGlComponent(background_.get());
  background_->setComponent(this);
  background_->paintEntireComponent(false);

  enable_ = std::make_unique<SynthButton>(name + "_on");
  enable_->setPowerButton();
  addButton(enable_.get());
  enable_->setButtonText("");
  enable_->getGlComponent()->setAlwaysOnTop(true);
}

void DraggableEffect::paint(Graphics& g) {
  static constexpr float kLeftPadding = 0.07f;
  static constexpr float kIconSize = 0.6f;
  static constexpr int kTextureRows = 2;
  static constexpr int kTextureColumns = 3;
  static constexpr float kTextureYStart = 0.13f;
  static constexpr float kTexturePadding = 0.45f;
  static constexpr float kTextureCircleRadiusPercent = 0.25f;

  g.setColour(getParentComponent()->findColour(Skin::kBody, true));
  int round_amount = findValue(Skin::kBodyRounding);
  g.fillRoundedRectangle(0, 0, getWidth(), getHeight(), round_amount);

  if (enable_->getToggleState())
    g.setColour(findColour(Skin::kPowerButtonOn, true));
  else
    g.setColour(findColour(Skin::kPowerButtonOff, true));
  g.drawRoundedRectangle(0.5f, 0.5f, getWidth() - 1.0f, getHeight() - 1.0f, round_amount, 1.0f);

  g.setFont(Fonts::instance()->proportional_regular().withPointHeight(size_ratio_ * 12.0f));
  float text_x = getWidth() * kLeftPadding;
  StringArray tokens;
  tokens.addTokens(getName(), "_", "");
  String text = tokens[0];
  text = text.substring(0, 1).toUpperCase() + text.substring(1);
#if AQP_VITA_ENHANCED
  if (tokens.size() > 1 && tokens[tokens.size() - 1].containsOnly("0123456789"))
    text << " " << tokens[tokens.size() - 1];   // (a second or third copy: "Chorus 2")
#endif
  g.drawText(text, text_x, 0, getWidth() - text_x, getHeight(), Justification::centredLeft, true);

#if AQP_VITA_ENHANCED
  if (copies_ >= 0) {
    g.setColour(findColour(Skin::kPowerButtonOn, true));
    for (int dot = 1; dot < vital::kNumFxCopies; ++dot) {
      Rectangle<float> r = dotBounds(dot);
      if ((copies_ >> dot) & 1)
        g.fillEllipse(r);
      else
        g.drawEllipse(r.reduced(0.5f), 1.0f);
    }
  }
#endif

  float icon_width = kIconSize * getHeight();
  float icon_x = getWidth() / 2.0f + (getWidth() / 2.0f - icon_width) / 2.0f;
#if AQP_VITA_ENHANCED
  juce::ignoreUnused(copies_);
#endif
  float icon_y = (getHeight() - icon_width) / 2.0f;
  Rectangle<float> icon_bounds(icon_x, icon_y, icon_width, icon_width);
  g.fillPath(icon_, icon_.getTransformToScaleToFit(icon_bounds, true));

  if (hover_) {
    g.setColour(findColour(Skin::kLightenScreen, true).withMultipliedAlpha(1.5f));

    int width = getWidth();
    int height = getHeight();
    float spacing = width * (1.0f - 2.0f * kTexturePadding) / (kTextureColumns - 1.0f);
    float radius = spacing * kTextureCircleRadiusPercent;
    float x = width * kTexturePadding;
    float y = height * kTextureYStart;
    for (int c = 0; c < kTextureColumns; ++c) {
      for (int r = 0; r < kTextureRows; ++r) {
        g.fillEllipse(x + spacing * c - radius, y + spacing * r - radius, 2.0f * radius, 2.0f * radius);
        g.fillEllipse(x + spacing * c - radius, height - y - spacing * r - radius, 2.0f * radius, 2.0f * radius);
      }
    }
  }
}

#if AQP_VITA_ENHANCED
Rectangle<float> DraggableEffect::dotBounds(int dot) const {
  // (dot 0 is the power button itself; the second and third copies' dots follow it, top left)
  float title = std::min(const_cast<DraggableEffect*>(this)->getTitleWidth(), (float)getHeight());
  float size = title * 0.34f;
  float x = title * 0.33f + dot * title * 0.62f;
  return Rectangle<float>(x, (title - size) / 2.0f, size, size);
}

int DraggableEffect::dotAt(Point<int> position) const {
  if (copies_ < 0)
    return -1;
  for (int dot = 1; dot < vital::kNumFxCopies; ++dot) {
    if (dotBounds(dot).expanded(dotBounds(dot).getWidth() * 0.6f).contains(position.toFloat()))
      return dot;
  }
  return -1;
}
#endif

void DraggableEffect::resized() {
  int width = getTitleWidth();
  enable_->setBounds(0, 0, width, width);
  background_->redrawImage(true);
}

void DraggableEffect::buttonClicked(Button* clicked_button) {
  for (Listener* listener : listeners_)
    listener->effectEnabledChanged(this, clicked_button->getToggleState());

  background_->redrawImage(true);
  SynthSection::buttonClicked(clicked_button);
}

void DraggableEffect::hover(bool hover) {
  if (hover_ != hover) {
    hover_ = hover;
    background_->redrawImage(true);
  }
}

DragDropEffectOrder::DragDropEffectOrder(String name) : SynthSection(name) {
  currently_dragged_ = nullptr;
  currently_hovered_ = nullptr;
  last_dragged_index_ = 0;
  mouse_down_y_ = 0;
  dragged_starting_y_ = 0;
  for (int i = 0; i < vital::constants::kNumEffects; ++i) {
    effect_order_[i] = i;
    effect_list_.push_back(std::make_unique<DraggableEffect>(strings::kEffectOrder[i], i));
    addSubSection(effect_list_[i].get());
    effect_list_[i]->addListener(this);
    effect_list_[i]->setSkinOverride(static_cast<Skin::SectionOverride>(Skin::kAllEffects + 1 + i));
  }
#if AQP_VITA_ENHANCED
  // (Aquanode 7.1.7) the rows of the second and third copies ("chorus_2": its power is chorus_2_on)
  for (int copy = 1; copy < vital::kNumFxCopies; ++copy) {
    for (int i = 0; i < vital::constants::kNumEffects; ++i) {
      int slot = copy * vital::constants::kNumEffects + i;
      effect_list_.push_back(std::make_unique<DraggableEffect>(strings::kEffectOrder[i] + "_" + std::to_string(copy + 1), slot));
      addSubSection(effect_list_[slot].get());
      effect_list_[slot]->addListener(this);
      effect_list_[slot]->setSkinOverride(static_cast<Skin::SectionOverride>(Skin::kAllEffects + 1 + i));
      effect_list_[slot]->setVisible(false);
    }
  }
  for (int i = 0; i < vital::constants::kNumEffects; ++i)
    shown_.push_back(i);
  updateDots();
#endif
}

#if AQP_VITA_ENHANCED
void DragDropEffectOrder::setShown(const std::vector<int>& slots) {
  shown_ = slots;
  for (auto& effect : effect_list_)
    effect->setVisible(false);
  for (int slot : shown_)
    effect_list_[slot]->setVisible(true);
  for (int i = 0; i < numShown(); ++i)
    setStationaryEffectPosition(i);
  updateDots();
}

void DragDropEffectOrder::parentHierarchyChanged() {
  SynthSection::parentHierarchyChanged();
  if (SynthGuiInterface* parent = findParentComponentOfClass<SynthGuiInterface>()) {
    setShown(parent->getSynth()->getEffectSlots());
    for (Listener* listener : listeners_)
      listener->orderChanged(this);
  }
}

void DragDropEffectOrder::updateDots() {
  for (int effect = 0; effect < vital::constants::kNumEffects; ++effect) {
    int mask = 0;
    for (int slot : shown_) {
      if (slot % vital::constants::kNumEffects == effect)
        mask |= 1 << (slot / vital::constants::kNumEffects);
    }
    effect_list_[effect]->setCopies(mask);
  }
}

void DragDropEffectOrder::commitOrder() {
  SynthGuiInterface* parent = findParentComponentOfClass<SynthGuiInterface>();
  if (parent)
    parent->getSynth()->setEffectSlots(shown_);
}

// a dot tapped: that copy into the chain (after the effect's last copy there, on) or out of it (off)
void DragDropEffectOrder::toggleCopy(int effect, int copy) {
  if (copy <= 0)
    return;
  int slot = copy * vital::constants::kNumEffects + effect;
  auto found = std::find(shown_.begin(), shown_.end(), slot);
  bool adding = found == shown_.end();
  if (adding) {
    int after = -1;
    for (int i = 0; i < numShown(); ++i) {
      if (shown_[i] % vital::constants::kNumEffects == effect)
        after = i;
    }
    shown_.insert(shown_.begin() + (after + 1), slot);
  }
  else
    shown_.erase(found);

  SynthGuiInterface* parent = findParentComponentOfClass<SynthGuiInterface>();
  std::string on_name = strings::kEffectOrder[effect] + "_" + std::to_string(copy + 1) + "_on";
  if (parent)
    parent->getSynth()->valueChangedInternal(on_name, adding ? 1.0f : 0.0f);
  effect_list_[slot]->setOn(adding);
  setShown(shown_);
  commitOrder();
  for (Listener* listener : listeners_) {
    listener->effectEnabledChanged(slot, adding);
    listener->orderChanged(this);
  }
}
#endif

DragDropEffectOrder::~DragDropEffectOrder() { }

void DragDropEffectOrder::resized() {
  float padding = size_ratio_ * kEffectPadding;

#if AQP_VITA_ENHANCED
  for (int i = 0; i < numShown(); ++i) {
#else
  for (int i = 0; i < vital::constants::kNumEffects; ++i) {
#endif
    Component* effect = getEffect(i);
    int from_y = getEffectY(i);
    int to_y = getEffectY(i + 1);
    effect->setBounds(0, from_y, getWidth(), to_y - from_y - padding);
  }
}

void DragDropEffectOrder::paintBackground(Graphics& g) {
  static constexpr float kConnectionWidth = 0.1f;
  g.setColour(findColour(Skin::kLightenScreen, true));
  int width = getWidth() * kConnectionWidth;
  int center = getWidth() / 2.0f + findValue(Skin::kWidgetRoundedCorner);
  g.fillRect(center - width / 2, 0, width, getHeight());
}

void DragDropEffectOrder::renderOpenGlComponents(OpenGlWrapper& open_gl, bool animate) {
  SynthSection::renderOpenGlComponents(open_gl, animate);

  DraggableEffect* current = currently_dragged_;
  if (current)
    current->renderOpenGlComponents(open_gl, animate);
}

void DragDropEffectOrder::mouseMove(const MouseEvent& e) {
  int current_index = getEffectIndexFromY(e.y);
  DraggableEffect* hover = effect_list_[getEffectIndex(current_index)].get();
  if (hover != currently_hovered_) {
    if (currently_hovered_)
      currently_hovered_->hover(false);
    if (hover)
      hover->hover(true);
    currently_hovered_ = hover;
  }
}

void DragDropEffectOrder::mouseDown(const MouseEvent& e) {
#if AQP_VITA_ENHANCED
  {
    // a dot on a first copy's row: a copy in or out (no dragging)
    DraggableEffect* row = effect_list_[getEffectIndex(getEffectIndexFromY(e.y))].get();
    int dot = row->dotAt(e.getEventRelativeTo(row).getPosition());
    if (dot >= 0) {
      toggleCopy(row->order() % vital::constants::kNumEffects, dot);
      currently_dragged_ = nullptr;
      return;
    }
  }
#endif
  mouse_down_y_ = e.y;
  last_dragged_index_ = getEffectIndexFromY(e.y);
  currently_dragged_ = effect_list_[getEffectIndex(last_dragged_index_)].get();
  dragged_starting_y_ = currently_dragged_->getY();

  currently_dragged_->setAlwaysOnTop(true);
}

void DragDropEffectOrder::mouseDrag(const MouseEvent& e) {
  if (currently_dragged_ == nullptr)
    return;

  int delta_y = e.y - mouse_down_y_;
  int clamped_y = vital::utils::iclamp(dragged_starting_y_ + delta_y, 0,
                                       getHeight() - currently_dragged_->getHeight());
  currently_dragged_->setTopLeftPosition(currently_dragged_->getX(), clamped_y);

  int next_index = getEffectIndexFromY(e.y);
  if (next_index != last_dragged_index_) {
    moveEffect(last_dragged_index_, next_index);
    last_dragged_index_ = next_index;
  }
}

void DragDropEffectOrder::mouseUp(const MouseEvent& e) {
#if AQP_VITA_ENHANCED
  if (currently_dragged_ == nullptr)   // (a dot was tapped)
    return;
#endif
  if (currently_dragged_)
    currently_dragged_->setAlwaysOnTop(false);

  currently_dragged_ = nullptr;
  setStationaryEffectPosition(last_dragged_index_);
}

void DragDropEffectOrder::mouseExit(const MouseEvent& e) {
  if (currently_hovered_) {
    currently_hovered_->hover(false);
    currently_hovered_ = nullptr;
  }
}

void DragDropEffectOrder::effectEnabledChanged(DraggableEffect* effect, bool enabled) {
  for (Listener* listener : listeners_)
    listener->effectEnabledChanged(effect->order(), enabled);
}

void DragDropEffectOrder::setAllValues(vital::control_map& controls) {
  SynthSection::setAllValues(controls);
#if AQP_VITA_ENHANCED
  if (SynthGuiInterface* parent = findParentComponentOfClass<SynthGuiInterface>())
    setShown(parent->getSynth()->getEffectSlots());
  for (Listener* listener : listeners_)
    listener->orderChanged(this);
  return;
#endif
  float order = controls[getName().toStdString()]->value();
  vital::utils::decodeFloatToOrder(effect_order_, order, vital::constants::kNumEffects);

  for (int i = 0; i < vital::constants::kNumEffects; ++i)
    setStationaryEffectPosition(i);

  for (Listener* listener : listeners_)
    listener->orderChanged(this);
}

void DragDropEffectOrder::moveEffect(int start_index, int end_index) {
  int delta_index = end_index - start_index;
  if (delta_index == 0)
    return;
#if AQP_VITA_ENHANCED
  {
    int moving = shown_[start_index];
    int direction = delta_index / abs(delta_index);
    for (int i = start_index; i != end_index; i += direction) {
      shown_[i] = shown_[i + direction];
      setStationaryEffectPosition(i);
    }
    shown_[end_index] = moving;
    commitOrder();
    for (Listener* listener : listeners_)
      listener->orderChanged(this);
    return;
  }
#endif

  int moving = effect_order_[start_index];

  int direction = delta_index / abs(delta_index);
  for (int i = start_index; i != end_index; i += direction) {
    effect_order_[i] = effect_order_[i + direction];
    setStationaryEffectPosition(i);
  }

  effect_order_[end_index] = moving;

  float order = vital::utils::encodeOrderToFloat(effect_order_, vital::constants::kNumEffects);
  SynthGuiInterface* parent = findParentComponentOfClass<SynthGuiInterface>();
  if (parent)
    parent->getSynth()->valueChangedInternal(getName().toStdString(), order);

  for (Listener* listener : listeners_)
    listener->orderChanged(this);
}

void DragDropEffectOrder::setStationaryEffectPosition(int index) {
  float padding = size_ratio_ * kEffectPadding;
  Component* effect = getEffect(index);
  int from_y = getEffectY(index);
  int to_y = getEffectY(index + 1);
  effect->setBounds(0, from_y, getWidth(), to_y - from_y - padding);
}

int DragDropEffectOrder::getEffectIndex(int index) const {
#if AQP_VITA_ENHANCED
  return shown_[vital::utils::iclamp(index, 0, numShown() - 1)];
#endif
  int i = vital::utils::iclamp(index, 0, vital::constants::kNumEffects - 1);
  return effect_order_[i];
}

Component* DragDropEffectOrder::getEffect(int index) const {
  return effect_list_[getEffectIndex(index)].get();
}

bool DragDropEffectOrder::effectEnabled(int index) const {
  return effect_list_[getEffectIndex(index)]->enabled();
}

int DragDropEffectOrder::getEffectIndexFromY(float y) const {
  float padding = size_ratio_ * kEffectPadding;
#if AQP_VITA_ENHANCED
  const int rows = numShown();
#else
  const int rows = vital::constants::kNumEffects;
#endif
  int index = rows * (y + padding / 2.0f) / (getHeight() + padding);
  return vital::utils::iclamp(index, 0, rows - 1);
}

int DragDropEffectOrder::getEffectY(int index) const {
  int padding = size_ratio_ * kEffectPadding;
#if AQP_VITA_ENHANCED
  const int rows = numShown();
#else
  const int rows = vital::constants::kNumEffects;
#endif
  return std::round((1.0f * index * (getHeight() + padding)) / rows);
}
