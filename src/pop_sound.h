#pragma once
// The mod's only sound: a short soft pop, made here so that no file has to come with the dll. Pure (no Windows):
// pop() is a whole .wav in memory.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

namespace sound
{
    inline std::vector<uint8_t> pop()
    {
        constexpr int kRate = 44100, kSamples = kRate * 80 / 1000;
        constexpr double kFrom = 320, kTo = 900, kVolume = 0.30; // Hz; a rising tone that dies away fast sounds like a bubble
        std::vector<uint8_t> w;
        auto text = [&](const char* s) { w.insert(w.end(), s, s + 4); };
        auto number = [&](uint32_t v, int bytes) { for (int i = 0; i < bytes; ++i) w.push_back(static_cast<uint8_t>(v >> (8 * i))); };
        text("RIFF"); number(36 + kSamples * 2, 4); text("WAVE");
        text("fmt "); number(16, 4); number(1, 2); number(1, 2); number(kRate, 4); number(kRate * 2, 4); number(2, 2); number(16, 2);
        text("data"); number(kSamples * 2, 4);
        double phase = 0;
        for (int i = 0; i < kSamples; ++i)
        {
            const double t = static_cast<double>(i) / kSamples;
            phase += 2 * 3.14159265358979 * (kFrom + (kTo - kFrom) * t) / kRate;
            // 2 ms in and 5 ms out, so that it neither starts nor ends with a click.
            const double in = (std::min)(1.0, i / (0.002 * kRate)), out = (std::min)(1.0, (kSamples - 1 - i) / (0.005 * kRate));
            const double v = std::sin(phase) * std::exp(-5 * t) * in * out * kVolume;
            number(static_cast<uint16_t>(static_cast<int16_t>(v * 32767)), 2);
        }
        return w;
    }
}
