#pragma once
#include "FpgaConfig.h"
#include <vector>
#include <stdexcept>
namespace paf8
{
using Bytes = std::vector<uint8_t>;
struct Status
{
    uint8_t state = 0, fault = 0;
    bool quiescent = true;
    uint32_t runId = 0;
    std::array<uint32_t, 8> counts{};
};
constexpr uint32_t kClockHz = 50000000, kTicksPerUs = 50;
// Motor 1 initial DIR pin, not operator direction or STEP active polarity.
constexpr bool motor1InitialDirHigh(bool enabled, bool clockwise) noexcept { return enabled && !clockwise; }
struct Pulse
{
    uint32_t period = 0, width = 0, count = 0;
    uint64_t delay = 0;
    bool activeLow = false;
};
struct CapsInfo
{
    uint8_t major = 0, minor = 0;
};
struct Compiled
{
    ControlConfig settings;
    std::array<Pulse, 8> pulses{};
    uint32_t cycleTicks = 0, groupSize = 0, groupGap = 0, runId = 0;
    uint64_t sequenceEnd = 0, scanDuration = 0, groups = 0;
    uint64_t warmupBoundaryTicks = 0, laserRefTick = 0, warmupRequestedTicks = 0;
    uint32_t baseCycleTicks = 0;
    bool hasMotor = true, hasDaq = false, hasLaser = false, asyncRates = false;
    bool requiresV68() const { return !hasMotor; }
    bool clockwise = false;
    Bytes config, aux, motion, start;
    uint64_t edge(int g, uint64_t index) const;
};
namespace Paf8Protocol
{
struct Rejected : std::runtime_error
{
    uint8_t cmd = 0, reason = 0;
    Rejected(uint8_t cmd, uint8_t reason);
};
Compiled compile(ControlConfig c, uint32_t id);
Bytes frame(uint8_t cmd, const Bytes &payload = {});
CapsInfo checkCaps(const Bytes &response);
Status check(uint8_t cmd, const Bytes &response);
} // namespace Paf8Protocol
} // namespace paf8
