#include "../Source/Utils/WindowsRelease.h"
#include "TestAssert.h"

int main()
{
    const auto hasInstaller = [](const char *json) {
        return WindowsRelease::hasInstaller(juce::JSON::parse(json));
    };

    CHECK(!hasInstaller(R"({"tag_name":"2026.12.22","assets":[]})"));
    CHECK(!hasInstaller(R"({"tag_name":"v1.0.1"})"));
    CHECK(!hasInstaller(R"({"assets":"PitchNet-StarsClique-1.0.1-Setup.exe"})"));
    CHECK(!hasInstaller(R"({"assets":[{"name":"PitchNet-Manual.pdf","state":"uploaded","size":4}]})"));
    CHECK(!hasInstaller(R"({"assets":[{"name":"Other-Setup.exe","state":"uploaded","size":4}]})"));
    CHECK(!hasInstaller(R"({"assets":[{"name":"PitchNet-1.0.1-Setup.exe","state":"starter","size":4}]})"));
    CHECK(!hasInstaller(R"({"assets":[{"name":"PitchNet-1.0.1-Setup.exe","state":"uploaded","size":0}]})"));
    CHECK(hasInstaller(R"({"assets":[{"name":"PitchNet-Manual.pdf"},
        {"name":"PitchNet-StarsClique-1.0.1-Setup.exe","state":"uploaded","size":123456}]})"));
    CHECK(hasInstaller(R"({"assets":[{"name":"PitchNet-Stable-FL-Smart-Disable-Setup.EXE","state":"uploaded","size":1}]})"));
}
