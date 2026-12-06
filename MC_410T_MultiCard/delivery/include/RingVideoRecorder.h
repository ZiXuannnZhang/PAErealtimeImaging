#pragma once

#include "RingVideoConfig.h"
#include "RoundIdentity.h"

#include <QImage>
#include <QString>
#include <array>
#include <functional>
#include <memory>
#include <thread>

class RingVideoRecorder {
public:
    static constexpr int kShutdownGraceMs = 3000;

    struct TrackResult {
        QString path;
        QString error;
        qint64 frames = 0;
    };

    struct Result {
        paimage::RoundIdentity round;
        RingVideoConfig config;
        QString directory;
        QString reason;
        std::array<TrackResult, 2> tracks; // 532 nm, 1064 nm
        qint64 inputFrames = 0;
        qint64 overwrittenInputFrames = 0;
        qint64 droppedInputFrames = 0;
        qint64 wallDurationMs = 0;
        qint64 catchUpLimits = 0;
        qint64 wallClockResets = 0;
        int encoderWorkerThreads = 0;
        bool encoderWorkerThreadsApplied = false;

        bool saved() const
        {
            return tracks[0].error.isEmpty() && tracks[1].error.isEmpty();
        }
    };

    // Public methods are owned by the submitting thread. Completions can run on
    // the worker and must only post or collect the receipt, without reentering.
    using Completion = std::function<void(Result)>;
    explicit RingVideoRecorder(Completion completion);
    ~RingVideoRecorder();
    RingVideoRecorder(const RingVideoRecorder&) = delete;
    RingVideoRecorder& operator=(const RingVideoRecorder&) = delete;

    void setConfig(const RingVideoConfig& config);
    void submitFrame(paimage::RoundIdentity round, const QString& reconPngDir,
                     const QString& suffix, const QImage& img532, const QImage& img1064,
                     bool roundComplete, const QString& terminalReason = QStringLiteral("terminal_frame"));
    void finalizeRound(paimage::RoundIdentity round, const QString& reason = QStringLiteral("timeout_boundary"));
    void finalizeActive(const QString& reason);
    void requestShutdown();
    bool stopped() const;
    bool shutdown(int timeoutMs);

#ifdef RING_VIDEO_RECORDER_TEST
    void simulateMissingMediaFoundation() { m_simulateMissingMf = true; }
    void simulateRejectedEncoderParams() { m_simulateRejectedEncoderParams = true; }
    bool workerStarted() const { return bool(m_state); }
#endif

private:
    struct State;
    Completion m_completion;
    RingVideoConfig m_config;
    std::shared_ptr<State> m_state;
    std::thread m_worker;
    paimage::RoundIdentity m_threadStartFailure;
    bool m_shutdownRequested = false;
#ifdef RING_VIDEO_RECORDER_TEST
    bool m_simulateMissingMf = false;
    bool m_simulateRejectedEncoderParams = false;
#endif
};
