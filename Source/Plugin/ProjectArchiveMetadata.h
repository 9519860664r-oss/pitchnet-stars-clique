#pragma once

#include "../Models/ProjectSerializer.h"
#include <mutex>

// Host saves can race new edits. Freeze the shared key, replace ranges and
// note data at publication, but only encode a revision if a host requests it.
// Intermediate renders during a drag never pay the JSON cost.
class ProjectArchiveMetadata {
public:
  explicit ProjectArchiveMetadata(const Project &project)
      : frozen(project.makeLightCopy(false, false)) {
    frozen->setMacroParameters(std::make_shared<MacroParameters>(*project.getMacroParameters()));
  }

  const juce::String &json() const {
    std::call_once(once, [this] {
      encoded = juce::JSON::toString(ProjectSerializer::toJson(*frozen, false, false), false);
      frozen.reset();
    });
    return encoded;
  }

private:
  mutable std::once_flag once;
  mutable std::shared_ptr<Project> frozen;
  mutable juce::String encoded;
};
