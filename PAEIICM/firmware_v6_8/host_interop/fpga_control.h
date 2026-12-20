#pragma once
#include <algorithm>
#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace paimage::fpga {
constexpr unsigned kClockHz = 50000000;
struct Wave {
    bool enabled = false;
    bool activeLow = false;
    double frequency = 10;
    double widthUs = 10;
    double delayUs = 0;
    uint32_t count = 10;
};
struct Settings {
    struct Mux {
        bool enabled=false; // Legacy programmatic callers retain the v6.1 schedule.
        double startDelayUs=0, holdUs=10; // DAQ-relative timing origin, then eight equal intervals.
    } mux;
    struct Sync {
        bool enabled=false; // Legacy protocol fixtures remain reproducible.
        double frequency=10, settleUs=10000, captureUs=100;
        bool laserMaster=false;
        uint32_t totalSteps=100; // Resolved STEP count; panel derives scanGroups * pulsesPerGroup.
        bool allMotorGroups=false; // v6 grouped axes; host 1.14.7 selects the highest enabled Q.
        bool lockToQ=true;
        bool manualPeriods() const { return allMotorGroups && !lockToQ; }
    } sync;
    struct Motion {
        bool enabled=false; // Legacy callers retain their raw pulse settings.
        uint32_t pulsesPerGroup=1, scanGroups=100;
        std::array<uint32_t,2> movePulsesPerGroup{{1,1}};
        double groupHz=10, scanUmPerPulse=.625, translationUmPerPulse=.625;
        double rotationPulsesPerRev=1600, rotationRatio=1;
        bool translationByDistance=false, rotationByAngle=false;
        double translationMm=.000625, rotationDegrees=.225;
    } motion;
    bool integrated = false;
    std::wstring port = L"COM3";
    std::array<Wave, 8> waves{};
    std::array<uint32_t,3> stepsPerCycle{{100,100,100}};
    std::array<uint32_t,3> motorCycles{{1,1,1}};
    std::array<unsigned,3> motorOrder{{0,1,2}};
    std::array<uint32_t,2> advanceSteps{{1,1}}; // Selected middle / slow roles.
    double motorWaitUs = 100;
    double laserWarmupSeconds = 5;
    uint32_t sectionsPerAngle = 3, angleCount = 3;
    unsigned daqMotor = 0;
    unsigned directions = 0;
    unsigned finalReturnMask = 0; // Independent physical motor selections: bits 0, 1, 2.
    double directionSetupUs = 100;
    bool controlledStartup = true;
    bool saveRaw = true;
};
struct Compiled {
    struct FinalReturn {
        std::vector<uint8_t> payload, motionPayload;
        std::array<uint32_t,3> steps{}, expectedBefore{};
        uint64_t endTicks = 0;
        std::wstring summary;
    } finalReturn;
    std::vector<uint8_t> payload;
    std::vector<uint8_t> motionPayload;
    std::vector<uint8_t> auxiliaryPayload; // Issued before MOTION.
    uint32_t muxStartDelayTicks=0, muxHoldTicks=0, daqPhaseTicks=0;
    bool muxUsesLaserClock=false;
    uint64_t warmupTicks = 0;
    std::wstring summary;
    struct Window { uint64_t begin=0,end=0; };
    std::array<Window,3> motorWindows{};
    std::array<uint32_t,3> motorCycles{};
    uint64_t sequenceEnd = 0;
};
bool compile(const Settings &settings, uint32_t runId, Compiled &out, std::wstring &error);
std::vector<uint8_t> frame(uint8_t command, const std::vector<uint8_t> &data);
}
