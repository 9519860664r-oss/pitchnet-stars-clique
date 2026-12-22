#include "../Source/Audio/Synthesis/PsolaSynthesizer.h"
#include "TestAssert.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <limits>

namespace {
constexpr int sr = 48000;
constexpr int hop = 480;
constexpr double pi = 3.14159265358979323846;

PsolaSynthesizer::Request makeRequest(int frames, float f0) {
    PsolaSynthesizer::Request r;
    r.sampleRate = sr; r.hopSize = hop; r.numOutputFrames = frames;
    r.source.resize(static_cast<size_t>(frames) * hop);
    for (size_t i = 0; i < r.source.size(); ++i)
        r.source[i] = static_cast<float>(0.6 * std::sin(2.0 * pi * f0 * i / sr));
    r.sourceF0.assign(frames, f0);
    r.pitchRatio.assign(frames, 1.0f);
    for (int i = 0; i < frames; ++i) r.sourceFrame.push_back(i);
    return r;
}

double middleFrequency(const std::vector<float>& x) {
    double first = 0, last = 0; int count = 0;
    for (size_t i = x.size()/5+1; i < (4*x.size())/5; ++i) {
        if (x[i-1] <= 0 && x[i] > 0) {
            const double pos = static_cast<double>(i-1) - x[i-1] / (x[i]-x[i-1]);
            if (count++ == 0) first = pos;
            last = pos;
        }
    }
    CHECK(count > 4 && last > first);
    return (count-1) * double(sr) / (last-first);
}

void marksTest() {
    const float nan = std::numeric_limits<float>::quiet_NaN();
    // Preserve the short frame pattern itself, but use 100ms per frame
    // so each valid frame contains enough periods for real pitch marks.
    auto r = makeRequest(40, 220); r.hopSize *= 10; r.numOutputFrames = 4;
    r.sourceFrame = {0,1,2,3}; r.pitchRatio.assign(4,1.02f);
    for (auto explicitMask : {false,true}) {
        r.sourceF0 = {220,0,nan,220};
        if (explicitMask) r.sourceVoiced = {1,1,1,1};
        const auto marks = PsolaSynthesizer::detectPitchMarks(r);
        bool head = false, tail = false;
        for (int s : marks) {
            const int frame = static_cast<int>(std::lround(double(s) / r.hopSize));
            CHECK(frame != 1 && frame != 2);
            head |= frame == 0; tail |= frame == 3;
        }
        CHECK(head && tail);
        const auto out = PsolaSynthesizer::render(r);
        CHECK(out.size() == r.source.size());
        for (float v : out) CHECK(std::isfinite(v));
    }
    // An explicitly unvoiced frame also overrides a plausible interpolated F0.
    r.sourceF0.assign(4,220); r.sourceVoiced.assign(4,0);
    CHECK(PsolaSynthesizer::detectPitchMarks(r).empty());
    r.sourceVoiced.clear(); r.sourceF0 = {0,nan,0,-1};
    CHECK(PsolaSynthesizer::detectPitchMarks(r).empty());
}

void bypassTest() {
    auto r = makeRequest(40, 217);
    // Non-periodic samples (including signed zero) reveal even a tiny OLA or gain change.
    std::uint32_t state = 1;
    for (float& v : r.source) {
        state = state * 1664525u + 1013904223u;
        v = float(state >> 8) / 16777216.0f - 0.5f;
    }
    r.source[3*hop] = -0.f;
    r.sourceStartSample = 5*hop; r.numOutputFrames = 32;
    for (int i=0;i<32;++i) r.sourceFrame[i] = 8+i;
    const auto dry = PsolaSynthesizer::render(r);
    CHECK(dry.size() == size_t(32*hop));
    CHECK(std::memcmp(dry.data(), r.source.data()+3*hop, dry.size()*sizeof(float))==0);
    // Unity pitch is not a bypass for a non-identity time map.
    for (int i=0; i<32; ++i) r.sourceFrame[i] = 8+i*0.8;
    const auto retimed = PsolaSynthesizer::render(r);
    CHECK(retimed.size() == dry.size());
    CHECK(std::memcmp(dry.data(), retimed.data(), dry.size()*sizeof(float))!=0);
    auto cancelled = std::make_shared<std::atomic<bool>>(true);
    CHECK(PsolaSynthesizer::render(r,cancelled).empty());
}

void smallShiftTest() {
    auto r = makeRequest(100, 200);
    const double base = middleFrequency(r.source);
    for (int cents : {-50,-25,-10,10,25,50}) {
        const float factor = static_cast<float>(std::exp2(double(cents)/1200));
        std::fill(r.pitchRatio.begin(),r.pitchRatio.end(),factor);
        const auto processed = PsolaSynthesizer::render(r);
        CHECK(processed.size() == r.source.size());
        const double measured = 1200*std::log2(middleFrequency(processed)/base);
        std::cout << cents << " cents: " << measured << " measured\n";
        CHECK(std::abs(measured-cents) < 3);
    }
}
} // namespace

int main() { marksTest(); bypassTest(); smallShiftTest(); }

