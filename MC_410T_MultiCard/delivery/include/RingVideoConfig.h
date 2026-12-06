#pragma once

#include <algorithm>
#include <array>
#include <thread>

struct RingVideoConfig {
    static constexpr std::array resolutions{640, 960, 1280, 1600, 1920};
    static constexpr std::array<int, 5> frameRates{10, 15, 24, 30, 60};

    bool enabled = false;
    int resolution = 1280;
    int fps = 15;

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
        constexpr std::array percentages{55, 70, 90, 100, 135};
        const auto config = normalized();
        const auto resolutionIndex = std::find(resolutions.begin(), resolutions.end(), config.resolution)
                                   - resolutions.begin();
        const auto fpsIndex = std::find(frameRates.begin(), frameRates.end(), config.fps)
                            - frameRates.begin();
        return baseRates[resolutionIndex] * percentages[fpsIndex] / 100;
    }

    static int encoderWorkerThreads(const RingVideoConfig& config, unsigned logicalCores = 0)
    {
        const auto cfg = config.normalized();
        unsigned cores = logicalCores > 0 ? logicalCores : std::thread::hardware_concurrency();
        if (cores == 0) cores = 4u;
        if (cfg.resolution <= 1280 && cfg.fps <= 30) {
            return static_cast<int>(std::clamp(cores / 4u, 1u, 2u));
        } else {
            return static_cast<int>(std::clamp(cores / 3u, 2u, 4u));
        }
    }

    bool operator==(const RingVideoConfig& other) const
    {
        return enabled == other.enabled && resolution == other.resolution && fps == other.fps;
    }
};
