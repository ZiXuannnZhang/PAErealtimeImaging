#pragma once

#include <algorithm>
#include <array>

struct RingVideoConfig {
    static constexpr std::array resolutions{640, 960, 1280, 1600, 1920};
    static constexpr std::array frameRates{24, 30, 60};

    bool enabled = false;
    int resolution = 1280;
    int fps = 30;

    RingVideoConfig normalized() const
    {
        RingVideoConfig config = *this;
        if (std::find(resolutions.begin(), resolutions.end(), resolution) == resolutions.end())
            config.resolution = RingVideoConfig{}.resolution;
        if (std::find(frameRates.begin(), frameRates.end(), fps) == frameRates.end())
            config.fps = RingVideoConfig{}.fps;
        return config;
    }

    int bitrate() const
    {
        constexpr std::array baseRates{1'200'000, 2'200'000, 3'300'000, 5'000'000, 7'000'000};
        constexpr std::array percentages{90, 100, 135};
        const auto config = normalized();
        const auto resolutionIndex = std::find(resolutions.begin(), resolutions.end(), config.resolution)
                                   - resolutions.begin();
        const auto fpsIndex = std::find(frameRates.begin(), frameRates.end(), config.fps)
                            - frameRates.begin();
        return baseRates[resolutionIndex] * percentages[fpsIndex] / 100;
    }

    bool operator==(const RingVideoConfig& other) const
    {
        return enabled == other.enabled && resolution == other.resolution && fps == other.fps;
    }
};
