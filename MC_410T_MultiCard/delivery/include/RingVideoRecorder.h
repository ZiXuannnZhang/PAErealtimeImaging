#pragma once

#include "RingVideoConfig.h"
#include "RoundIdentity.h"

#include <chrono>
#include <mutex>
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
        qint64 frames = 0, duration100ns = 0;
        qint64 firstWriteNs = 0, firstPts100ns = -1, lastPts100ns = -1;
        bool finalized = false, published = false;
        QString retainedTemp;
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
        qint64 firstInputNs = 0, lastInputNs = 0, cutoffNs = 0;
        QString cutoffReason;
        qint64 catchUpLimits = 0;
        qint64 wallClockResets = 0;

        quint64 instance = 0;
        bool terminal = false, partialStart = false, timelineComplete = false, unconfirmed=false;
        bool publishedPair() const {
            return tracks[0].published && tracks[1].published &&
                   tracks[0].frames>0 && tracks[1].frames>0 &&
                   tracks[0].error.isEmpty() && tracks[1].error.isEmpty();
        }
        bool saved() const {
            // Scope: the preview recording only, never raw or physical phase.
            return publishedPair() && terminal && timelineComplete &&
                   !partialStart && !droppedInputFrames && !unconfirmed;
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
    using Time=std::chrono::steady_clock::time_point;
    using BoundarySink = std::function<void(paimage::RoundIdentity,const QString&,Time)>;
    // A tiny listener-owned bridge exists even when video is disabled; the
    // recorder, MF and the encoder worker remain lazy. No raw GUI pointer.
    struct SourceEdges {
        std::mutex mutex;
        paimage::RoundIdentity latest;
        Time at{};
        QString reason;
        BoundarySink sink;
        void notify(paimage::RoundIdentity round,const QString& why) {
            const auto now=std::chrono::steady_clock::now();
            std::lock_guard<std::mutex> lock(mutex);
            if (latest<round) { latest=round; at=now; reason=why; }
            if (sink) sink(round,why,now);
        }
        void attach(BoundarySink next) {
            std::lock_guard<std::mutex> lock(mutex);
            sink=std::move(next);
            if (latest.valid()) sink(latest,reason,at);
        }
    };
    BoundarySink boundarySink() const; // weak, callable directly on source thread
    void beginMeasurement(quint64 session);
    void endMeasurement(quint64 session);  // successful local input fence only
    void suspendImaging(paimage::RoundIdentity through);
    void missFrame(paimage::RoundIdentity round, bool terminal);
    // Terminal publication may lag a newer preview. A matched recording owns
    // its original directory, independent of the currently displayed round.
    quint64 openInstance(paimage::RoundIdentity round) const;
    bool awaitingTerminalForSession(quint64 session) const;
    bool deliverTerminal(paimage::RoundIdentity round, quint64 instance,
                         const QImage& img532,const QImage& img1064);
    QString status() const;
    bool submitFrame(paimage::RoundIdentity round, const QString& reconPngDir,
                     const QString& suffix, const QImage& img532, const QImage& img1064,
                     bool roundComplete, bool partialStart=false);
    void finalizeRound(paimage::RoundIdentity round);
    void finalizeActive(const QString& reason);
    void requestShutdown();
    void markShutdownTimeout();
    bool stopped() const;
    bool shutdown(int timeoutMs);

#ifdef RING_VIDEO_RECORDER_TEST
    static bool verifyCapacityReceipts();
    void simulateMissingMediaFoundation() { m_simulateMissingMf = true; }
    bool workerStarted() const { return m_worker.joinable(); }
    void injectFailure(int phase,int track=0,int stallMs=0);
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
#endif
};
