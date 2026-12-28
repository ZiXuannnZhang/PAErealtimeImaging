#pragma once
#include <array>
#include <cstdint>
#include <string>
namespace paf8
{
inline constexpr std::array<int, 6> visible{0, 3, 4, 5, 6, 7};
inline constexpr const char *names[] = {"电机 1",        "",         "",        "激光 1 外触发", "激光 1 Q",
                                        "激光 2 外触发", "激光 2 Q", "DAQ_SYNC"};
inline constexpr int pins[] = {17, 0, 0, 9, 11, 13, 15, 21};
struct Switches
{
    bool motor = true, laser = true, laser1 = true, laser2 = false, daq = true;
};
struct Warmup
{
    bool enabled = false;
    double seconds = 5;
};
struct Channel
{
    bool activeLow = false;
    double frequencyHz = 10, widthUs = 20, delayUs = 100;
};
struct Motor
{
    uint32_t stepsPerCycle = 1, totalSteps = 1000;
    bool clockwise = true;
};
struct ControlConfig
{
    std::string port = "COM3";
    Switches switches;
    Warmup warmup;
    bool buzzerAlertOnly = false;
    bool waitsForLaser() const { return switches.laser && (switches.motor || switches.daq); }
    Motor motor;
    std::array<Channel, 8> channels{};
    static ControlConfig makeDefault();
    bool channelActive(int g) const;
};
} // namespace paf8
