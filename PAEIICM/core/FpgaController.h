#pragma once
#include "SerialTransport.h"
#include "ScanRun.h"
#include <condition_variable>
#include <memory>
#include <optional>
#include <thread>
namespace paf8
{
enum class ControllerState
{
    Disconnected,
    Connecting,
    ConnectedIdle,
    Starting,
    Running,
    Stopping,
    Uncertain
};
enum class StopIntent
{
    KeepConnected,
    DisconnectAfter,
    CloseAppAfter,
    DirectUnconnected
};
struct ControllerSnapshot
{
    ControllerState state = ControllerState::Disconnected;
    std::string port, message, buzzerMessage;
    uint64_t buzzerRevision = 0;
    uint32_t activeRunId = 0;
    std::optional<Status> report;
    bool stale = false, closeReady = false, verified = false, takeover = false;
    uint64_t connectionGen = 0, opGen = 0, revision = 0;
    std::chrono::system_clock::time_point receivedAt{}, startSentAt{}, startAckAt{};
    uint8_t firmwareMinor = 0;
    uint64_t warmupBoundaryTicks = 0;
    std::chrono::steady_clock::time_point runOrigin{}, statusRequestedAt{};
    bool hasPlanSummary = false, plannedFinite = false;
    uint64_t plannedSequenceEnd = 0;
    std::array<uint8_t, 8> plannedActive{};
    std::array<uint32_t, 8> plannedCounts{};
    uint32_t remaining = 0;
    std::optional<Status> returnPreflight;
    Bytes returnPreflightRaw;
    bool returning = false, returnClockwise = false, returnHasDaq = false;
    Bytes raw;
};
class FpgaController
{
  public:
    explicit FpgaController(std::shared_ptr<SerialTransport>, int pollMs = 1000, int idleMs = 2000);
    ~FpgaController();
    bool connectAsync(std::string port);
    void setBuzzerAlertOnly(bool);
    bool startRun(Compiled);
    bool returnMotor();
    bool stopRun(StopIntent intent = StopIntent::KeepConnected, std::string port = {},
                 std::optional<uint64_t> expectedRunningOp = std::nullopt);
    bool resetConfirmed();
    ControllerSnapshot snapshot();
    uint64_t currentRevision() const noexcept { return revision_.load(std::memory_order_acquire); }

  private:
    using Lock = std::unique_lock<std::mutex>;
    void work();
    void transition(ControllerState, std::string);
    void release();
    void stopping(StopIntent, std::string, bool requested = false);
    void confirm(Lock &);
    std::shared_ptr<SerialTransport> io;
    const int pollMs, idleMs;
    std::mutex mutex;
    std::condition_variable wake;
    ControllerSnapshot view;
    std::atomic<uint64_t> revision_{0};
    void bumpRevision()
    {
        revision_.store(++view.revision, std::memory_order_release);
    }
    void clearRun();
    bool submit(Compiled, bool);
    void finishMotion(const Status*);
    void observeCounts(const Status&);
    Compiled plan, original;
    std::shared_ptr<ScanRun> scan;
    uint64_t motionConnection=0, motionOp=0;
    uint32_t lastId=0, lastSteps=0, target=0;
    std::array<uint32_t,8> observed{};
    std::array<bool,8> invalid{};
    StopIntent intent{};
    bool quit = false, opened = false, startAttempted_ = false, temporary = false, cancelConnect = false;
    bool recheckIdle_ = false;
    bool allowFinalPublish_ = false, stoppingStart_ = false;
    bool stopDaqWidthKnown_ = false;
    uint32_t stopDaqWidthTicks_ = 0;
    std::atomic<bool> shuttingDown_{false};
    uint32_t stopRunId_ = 0;
    uint64_t stopConnGen_ = 0;
    bool buzzerAlertOnly_ = false, buzzerSyncPending_ = false, buzzerUnsupported_ = false;
    std::chrono::steady_clock::time_point nextPoll_{};
    std::atomic<bool> cancelBackground_{false};
    std::thread worker;
};
} // namespace paf8
