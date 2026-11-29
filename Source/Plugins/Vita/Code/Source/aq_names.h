/* Aquanode 7.1.7 - the names Enhanced Vita's second and third copies of a section use (GPL, as Vita).
 *
 * A section made for the second chorus, sampler 3, ... is made with a rule in place (AqScopedNames),
 * and every knob, button and readout in it takes its name through the rule: "chorus_" at the start
 * becomes "chorus_2_". The components remember the rule they were made with (aqName), for the names
 * they look up later. With no rule (the original Vita, and the first copies) every name stays.
 */
#pragma once

#include <string>

struct AqNameRule {
  std::string from, to;

  std::string operator()(const std::string& name) const {
    if (from.empty() || name.compare(0, to.size(), to) == 0 || name.compare(0, from.size(), from) != 0)
      return name;
    return to + name.substr(from.size());
  }
  juce::String operator()(const juce::String& name) const { return juce::String((*this)(name.toStdString())); }
  juce::String operator()(const char* name) const { return (*this)(juce::String(name)); }
};

inline AqNameRule& aqCurrentNames() {
  static AqNameRule rule;
  return rule;
}

struct AqScopedNames {
  AqScopedNames(const std::string& from, const std::string& to) : saved(aqCurrentNames()) {
    aqCurrentNames() = AqNameRule { from, to };
  }
  ~AqScopedNames() { aqCurrentNames() = saved; }
  AqNameRule saved;
};
