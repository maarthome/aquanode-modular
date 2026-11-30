/* Aquanode 7.2.0 - Enhanced Vita's lists (GPL, as Vita).
 *
 * The oscillators, samplers and filters are lists shown a few at a time: dragged along by a finger
 * (or the mouse) on a section's free part, or by their scroll bar, a whole item at a time. The last
 * item of each list is a tile with + (one more) and - (the last one away).
 *
 * Vita draws its static parts into a background image, so these are drawn there too (draw(), called by
 * the page's paintBackground); the components themselves only take the touches.
 */
#pragma once

#include <functional>

class AqScrollBar : public Component {
  public:
    explicit AqScrollBar(bool vertical) : vertical_(vertical) { }

    // items in the list, how many are shown, the first one shown
    void setState(int items, int shown, int first) { items_ = items; shown_ = shown; first_ = first; }
    std::function<void(int first)> onScroll;

    void paint(Graphics&) override { }
    void draw(Graphics& g, Colour track, Colour thumb) const {
      Rectangle<float> r = getLocalBounds().toFloat();
      float thick = vertical_ ? r.getWidth() : r.getHeight();
      g.setColour(track);
      g.fillRoundedRectangle(r, thick * 0.5f);
      g.setColour(thumb);
      g.fillRoundedRectangle(thumbBounds(), thick * 0.5f);
    }

    void mouseDown(const MouseEvent& e) override { follow(e); }
    void mouseDrag(const MouseEvent& e) override { follow(e); }
    void mouseWheelMove(const MouseEvent&, const MouseWheelDetails& wheel) override {
      float amount = std::abs(wheel.deltaY) > std::abs(wheel.deltaX) ? wheel.deltaY : -wheel.deltaX;
      if (amount != 0.0f && onScroll)
        onScroll(first_ + (amount > 0.0f ? -1 : 1));
    }

  private:
    int range() const { return std::max(0, items_ - shown_); }
    Rectangle<float> thumbBounds() const {
      Rectangle<float> r = getLocalBounds().toFloat();
      float length = vertical_ ? r.getHeight() : r.getWidth();
      float size = items_ > 0 ? length * std::min(1.0f, shown_ / (float)items_) : length;
      float start = range() > 0 ? (length - size) * first_ / (float)range() : 0.0f;
      return vertical_ ? Rectangle<float>(r.getX(), r.getY() + start, r.getWidth(), size)
                       : Rectangle<float>(r.getX() + start, r.getY(), size, r.getHeight());
    }
    void follow(const MouseEvent& e) {
      // the thumb's middle under the finger
      float length = vertical_ ? (float)getHeight() : (float)getWidth();
      float size = items_ > 0 ? length * std::min(1.0f, shown_ / (float)items_) : length;
      float position = (vertical_ ? e.position.y : e.position.x) - size * 0.5f;
      float t = length > size ? position / (length - size) : 0.0f;
      int first = (int)std::round(std::max(0.0f, std::min(1.0f, t)) * range());
      if (first != first_ && onScroll)
        onScroll(first);
    }

    bool vertical_;
    int items_ = 1, shown_ = 1, first_ = 0;
};

// the end of a list: + adds one, - takes the last one away
class AqPlusMinusTile : public Component {
  public:
    std::function<void()> onPlus, onMinus;
    bool can_add = true, can_remove = false;

    void paint(Graphics&) override { }
    void draw(Graphics& g, Colour body, Colour button, Colour glyph, float rounding) const {
      g.setColour(body);
      g.fillRoundedRectangle(getLocalBounds().toFloat(), rounding);
      for (int i = 0; i < 2; ++i) {
        Rectangle<float> r = half(i);
        bool enabled = i == 0 ? can_add : can_remove;
        g.setColour(button.withMultipliedAlpha(enabled ? 1.0f : 0.4f));
        g.fillRoundedRectangle(r, rounding);
        g.setColour(glyph.withMultipliedAlpha(enabled ? 0.9f : 0.25f));
        float a = std::min(r.getWidth(), r.getHeight()) * 0.2f, t = std::max(1.5f, a * 0.22f);
        Point<float> c = r.getCentre();
        g.fillRect(c.x - a, c.y - t * 0.5f, 2.0f * a, t);
        if (i == 0)
          g.fillRect(c.x - t * 0.5f, c.y - a, t, 2.0f * a);
      }
    }

    void mouseUp(const MouseEvent& e) override {
      if (e.mouseWasDraggedSinceMouseDown())
        return;
      if (half(0).contains(e.position) && can_add && onPlus)
        onPlus();
      else if (half(1).contains(e.position) && can_remove && onMinus)
        onMinus();
    }

  private:
    Rectangle<float> half(int i) const {
      Rectangle<float> r = getLocalBounds().toFloat();
      float size = std::min(r.getHeight() * 0.8f, r.getWidth() * 0.38f);
      float gap = size * 0.25f;
      float x = r.getCentreX() + (i == 0 ? -gap * 0.5f - size : gap * 0.5f);
      return Rectangle<float>(x, r.getCentreY() - size * 0.5f, size, size);
    }
};
