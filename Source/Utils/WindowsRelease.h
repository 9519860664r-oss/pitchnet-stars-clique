#pragma once

#include <juce_core/juce_core.h>

namespace WindowsRelease
{
inline bool hasInstaller(const juce::var &release)
{
    const auto assets = release.getProperty("assets", {});
    if (const auto *files = assets.getArray())
        for (const auto &file : *files)
        {
            const auto name = file.getProperty("name", {}).toString();
            if (name.startsWithIgnoreCase("PitchNet-") &&
                name.endsWithIgnoreCase("-Setup.exe") &&
                file.getProperty("state", {}).toString() == "uploaded" &&
                static_cast<juce::int64>(file.getProperty("size", 0)) > 0)
                return true;
        }
    return false;
}
}
