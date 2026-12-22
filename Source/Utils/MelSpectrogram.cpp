#include "MelSpectrogram.h"
#include <cmath>
#include <algorithm>

MelSpectrogram::MelSpectrogram(int sampleRate, int nFft, int hopSize,
                               int numMels, float fMin, float fMax)
    : sampleRate(sampleRate), nFft(nFft), hopSize(hopSize),
      numMels(numMels), fMin(fMin), fMax(fMax),
      fft(static_cast<int>(std::log2(nFft)))
{
    // Create Hann window (periodic, matches librosa default)
    window.resize(nFft);
    for (int i = 0; i < nFft; ++i)
    {
        window[i] = 0.5f * (1.0f - std::cos(2.0f * juce::MathConstants<float>::pi * i / nFft));
    }
    
    createMelFilterbank();
}

void MelSpectrogram::createMelFilterbank()
{
    // Slaney-style mel scale (matches librosa default with htk=False)
    // This is a piecewise linear (below 1000Hz) / log (above 1000Hz) scale
    const float f_min_mel = 0.0f;
    const float f_sp = 200.0f / 3.0f;  // ~66.67 Hz per mel below 1000 Hz
    const float min_log_hz = 1000.0f;
    const float min_log_mel = (min_log_hz - f_min_mel) / f_sp;  // = 15.0
    const float logstep = std::log(6.4f) / 27.0f;  // ~0.0687
    
    // Convert Hz to Mel (Slaney formula - NOT HTK!)
    auto hzToMel = [=](float hz) -> float {
        if (hz < min_log_hz)
            return (hz - f_min_mel) / f_sp;
        else
            return min_log_mel + std::log(hz / min_log_hz) / logstep;
    };
    
    // Convert Mel to Hz (Slaney formula - NOT HTK!)
    auto melToHz = [=](float mel) -> float {
        if (mel < min_log_mel)
            return f_min_mel + f_sp * mel;
        else
            return min_log_hz * std::exp(logstep * (mel - min_log_mel));
    };
    
    float melMin = hzToMel(fMin);
    float melMax = hzToMel(fMax);
    
    // Create mel points (numMels + 2 points for the triangular filters)
    std::vector<float> melPoints(numMels + 2);
    for (int i = 0; i <= numMels + 1; ++i)
    {
        melPoints[i] = melMin + (melMax - melMin) * i / (numMels + 1);
    }
    
    // Convert to Hz
    std::vector<float> hzPoints(numMels + 2);
    for (int i = 0; i <= numMels + 1; ++i)
    {
        hzPoints[i] = melToHz(melPoints[i]);
    }
    
    // Convert to FFT bins
    int numBins = nFft / 2 + 1;
    std::vector<float> binPoints(numMels + 2);
    for (int i = 0; i <= numMels + 1; ++i)
    {
        // Use continuous (fractional) bin numbers like librosa
        binPoints[i] = (nFft + 1) * hzPoints[i] / sampleRate;
    }
    
    // Create filterbank with Slaney normalization (area normalization)
    // Store in sparse representation: only non-zero bins per mel band
    melFilterbank.resize(numMels);
    for (int m = 0; m < numMels; ++m)
    {
        float fLow = hzPoints[m];
        float fCenter = hzPoints[m + 1];
        float fHigh = hzPoints[m + 2];
        
        // Slaney normalization: divide by the width of the mel band
        float enorm = 2.0f / (fHigh - fLow);
        
        // Find the range of bins that fall within [fLow, fHigh]
        int firstBin = numBins;  // will be narrowed
        int lastBin = -1;        // will be narrowed
        
        for (int k = 0; k < numBins; ++k)
        {
            float freq = static_cast<float>(k) * sampleRate / nFft;
            if (freq >= fLow && freq <= fHigh)
            {
                if (k < firstBin) firstBin = k;
                if (k > lastBin)  lastBin = k;
            }
        }
        
        MelBand& band = melFilterbank[m];
        if (lastBin < firstBin)
        {
            // Empty band (shouldn't happen in practice)
            band.startBin = 0;
            band.endBin = 0;
            continue;
        }
        
        band.startBin = firstBin;
        band.endBin = lastBin + 1;  // exclusive
        band.weights.resize(band.endBin - band.startBin, 0.0f);
        
        for (int k = firstBin; k <= lastBin; ++k)
        {
            float freq = static_cast<float>(k) * sampleRate / nFft;
            
            if (freq >= fLow && freq < fCenter)
            {
                // Rising edge
                band.weights[k - firstBin] = enorm * (freq - fLow) / (fCenter - fLow);
            }
            else if (freq >= fCenter && freq <= fHigh)
            {
                // Falling edge
                band.weights[k - firstBin] = enorm * (fHigh - freq) / (fHigh - fCenter);
            }
        }
    }
}

std::vector<std::vector<float>> MelSpectrogram::compute(const float* audio, int numSamples,
                                                         int zeroPrefixFrames)
{
    if (audio == nullptr || numSamples <= 0)
        return {};
    // Frame i is centred at i * hopSize + hopSize / 2, the middle of the
    // hopSize samples the vocoder writes for it. This is the framing
    // PC-NSF-HiFiGAN was trained with (reflect pad (nFft - hopSize) / 2, no
    // centring), the same one FCPEPitchDetector uses. The old librosa-style
    // centring (pad nFft / 2) put frame i at i * hopSize and made every
    // resynthesised region play about 5 ms late, which softened note attacks.
    const int padLeft = (nFft - hopSize) / 2;

    // Frame count stays on the centred grid so every per-frame array (F0,
    // masks, notes) keeps its length.
    const int numFrames = numSamples / hopSize + 1;
    
    std::vector<std::vector<float>> mel(numFrames);
    const int firstFrame = juce::jlimit(0, numFrames, zeroPrefixFrames);
    if (firstFrame > 0)
        std::fill_n(mel.begin(), firstFrame, std::vector<float>(numMels, 0.0f));
    int numBins = nFft / 2 + 1;
    
    std::vector<float> frame(nFft * 2, 0.0f);  // Complex FFT buffer
    std::vector<float> mag(numBins);            // Reused across frames
    std::vector<float> silentMel;
    
    for (int i = firstFrame; i < numFrames; ++i)
    {
        int startSample = i * hopSize - padLeft;
        
        // Copy and window with proper boundary handling
        std::fill(frame.begin(), frame.end(), 0.0f);
        for (int j = 0; j < nFft; ++j)
        {
            int srcIdx = startSample + j;
            
            if (srcIdx < 0)
            {
                // Left padding: reflect
                frame[j] = audio[std::min(-srcIdx - 1, numSamples - 1)] * window[j];
            }
            else if (srcIdx >= numSamples)
            {
                // Right padding: reflect
                int reflectIdx = numSamples - 1 - (srcIdx - numSamples);
                frame[j] = audio[std::max(0, reflectIdx)] * window[j];
            }
            else
            {
                // Normal case
                frame[j] = audio[srcIdx] * window[j];
            }
        }
        
        // Reuse the exact log-mel floor of a zero window. The synthetic
        // zero-prefix frames above use a different archive convention.
        const bool silent = std::all_of(frame.begin(), frame.begin() + nFft,
                                        [](float value) { return value == 0.0f; });
        if (silent && !silentMel.empty())
        {
            mel[i] = silentMel;
            continue;
        }

        // Perform FFT
        fft.performRealOnlyForwardTransform(frame.data());
        
        // Compute magnitude spectrum with small epsilon to avoid log(0)
        for (int k = 0; k < numBins; ++k)
        {
            float real = frame[k * 2];
            float imag = frame[k * 2 + 1];
            mag[k] = std::sqrt(real * real + imag * imag + 1e-9f);
        }
        
        // Apply sparse mel filterbank
        mel[i].resize(numMels);
        for (int m = 0; m < numMels; ++m)
        {
            const auto& band = melFilterbank[m];
            float sum = 0.0f;
            for (int k = band.startBin; k < band.endBin; ++k)
            {
                sum += mag[k] * band.weights[k - band.startBin];
            }
            
            // Log scale (natural log for vocoder compatibility)
            // Use slightly larger epsilon to match common vocoder implementations
            mel[i][m] = std::log(std::max(sum, 1e-10f));
        }
        if (silent)
            silentMel = mel[i];
    }
    
    return mel;
}
