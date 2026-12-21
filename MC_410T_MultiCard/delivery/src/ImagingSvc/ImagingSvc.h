#pragma once

#include <QObject>
#include <QSharedMemory>
#include <QVector>
#include <QTimer>
#include <QJsonObject>
#include <QByteArray>
#include <memory>
#include <optional>
#include <vector>
#include "ImagingParams.h"
#include "RingShmObservability.h"
#include "RingNativeMapping.h"
#include "RingTerminalSnapshot.h"
#include "RoundIdentity.h"
#include "RingTimevarLowpassConfig.h"
#include "RingReconRoundState.h"
#include "RingTimevarLowpass.h"
#include "ring_recon_cuda.h"
#include "RingFbpSettings.h"
#include "RingFbpStream.h"
#include "RingFbpSettlement.h"
#include "RingFractionalDelay.h"
#include "RingTimevarGpu.h"
#include "ring_fbp_preprocess_cuda.h"

namespace zmq { class context_t; class socket_t; }
namespace pa_recon_qt { class PAReconstructor; struct Config; }

// =====================================================================
// ImagingSvc — GPU 子进程成像服务
//
// 职责：
//   1. 通过 ZMQ PAIR 接收主进程信令（configure / start / stop / pulse_ready）
//   2. 从 QSharedMemory 读取脉冲数据
//   3. 调用 pa_recon_qt::PAReconstructor 进行 GPU 加速图像重建
//   4. 将重建帧写回共享内存并通知主进程
//
// 对应《成像功能扩展设计方案》v2.0 §3.4
// =====================================================================
class ImagingSvc : public QObject
{
    Q_OBJECT
public:
    explicit ImagingSvc(QObject *parent = nullptr);
    ~ImagingSvc();

    bool initialize();

signals:
    // Observed by the standalone process entry only. In-process regression
    // fixtures can verify the fault without terminating the test executable.
    void fatalStopRequested();

private slots:
    void pollControlMessages();

private:
#ifdef RING_TIMEVAR_TEST_SEAM
    friend struct RingTimevarServiceTest;
    bool m_testSnapshotFailure=false, m_testResetFailure=false, m_testPreviewTimeout=false;
    bool m_testDropFatalDatagram=false;
    QJsonObject m_testLastRingProgress;
    // Test-only taps before angular processing and after successful fused submission.
    std::vector<float> m_testDbrSamples[8][2];
    std::vector<RingFbpPreprocessLine> m_testCudaMeta;
#endif
    void processMessage(const QJsonObject &msg);
    void processConfigure(const QJsonObject &params);
    void processRingConfigure(const QJsonObject &ring);
    void processPulse();
    void processRingPulse(uint64_t epoch, uint64_t publicationId, paimage::RingBlockEvidence evidence = {});
    bool trySendProgress(const QByteArray& bytes) noexcept;
    QByteArray m_pendingFbpProgress;
    int m_progressAttempts = 0;
    bool resetRingRecon();        // 圈末/超时共用：清空 CUDA 累积与跨圈边界状态
    bool processFbpBlock(const QVector<float>&, const QVector<float>&, const QVector<quint8>&, bool final);
    void processFbpDevice(const QVector<float>&, const QVector<float>&, const QVector<quint8>&,
                          const int* selected, int channelCount, double width, double step,
                          bool final, uint64_t preprocessStart);
    void sendRingObservation(const char *kind,
                             const ring_shm_obs::Snapshot &snapshot,
                             const QJsonObject &extra = QJsonObject());
    void sendFrameToHost();
    void sendRingSnapshotToHost(uint32_t seq, uint64_t submitIndex,
                                const paimage::RoundIdentity &round, bool reconstructionComplete,
                                uint64_t processUs);
    void sendStatus(float fps);
    void sendError(const QString &errMsg, int code, bool invalidatesFbp=false);
    void retireFbp();
    QString m_startToken, m_mappingEpoch;
    bool m_retiring=false;

    pa_recon_qt::PAReconstructor *m_reconstructor;
    QSharedMemory *m_sharedMemory;
    zmq::context_t *m_zmqCtx;
    zmq::socket_t  *m_zmqSocket;
    QTimer         *m_pollTimer;

    QVector<float> m_pulseBuffer;
    int m_pulseCount;

    GeneralParams m_generalParams;
    ScanParams    m_scanParams;
    ReconParams   m_reconParams;

    // 环形扫描并行分支
    RingReconCudaConfig m_ringConfig;
    QJsonObject m_fbpCalibration;
    paimage::FbpBatch m_fbpBatch;
    paimage::FbpLedger m_fbpLedger;
    RingFbpSettings m_fbpSettings;
    void* m_fbp[2]={nullptr,nullptr};
    ring_fbp_stream::Stream m_fbpStreams[8][2];
    ring_fbp_stream::FractionalDelay m_fbpFractional[8][2];
    RingTimevarGpu m_ringTimevarGpu;
    using FbpPreprocessPtr = std::unique_ptr<void, decltype(&ring_fbp_preprocess_destroy)>;
    FbpPreprocessPtr m_fbpDevice{nullptr,ring_fbp_preprocess_destroy};
    std::optional<float> m_fbpHistoryAngle[8][2];
    uint64_t m_fbpPreprocessUs=0,m_fbpAccumulateUs=0;
    QVector<float> m_fbpPrefixRaw,m_fbpPrefixAngles;
    QVector<quint8> m_fbpPrefixChannels;
    bool m_fbpTimingReady=false;
    double m_fbpCardShift[4]={};
    RingTimevarLowpassConfig   m_ringTimevarConfig;
    RingTimevarLowpass  m_ringTimevar;
    uint64_t m_fbpPrepareUs = 0;
    int                 m_ringSysDelayCh[8][2] = {
        {358, 371}, {358, 371}, {358, 371}, {358, 371},
        {358, 371}, {358, 371}, {358, 371}, {358, 371}};   // 每通道双波长延时截断（实时预处理使用）
    bool                m_ringMode = false;
    bool                m_ringConfigReady = false;
    void               *m_ringCuda[2] = {nullptr, nullptr};
    ring_input::NativeMapping m_ringSharedMemory;
    ring_input::Mutex m_ringInputMutex;
    ring_input::Mutex m_ringOutputMutex{ring_input::kOutputMutexName};
    ring_input::Mutex m_ringTerminalMutex{ring_terminal::kMutexName};
    ring_snapshot::Layout m_ringTerminalLayout;
    uint32_t m_ringSnapshotSeq = 0;
    uint64_t m_ringEpoch = 0;
    uint64_t m_ringExpectedSeq = 0;
    bool m_ringSequenceIncomplete = false;
    bool m_ringProgressGeometryVerified = true;
    uint64_t m_ringProgressSentUs = 0, m_firstFbpOutputUs = 0;
    int                 m_ringBlockSize = 0;
    int                 m_ringFrameSize = 0;
    int                 m_ringBlockIndex = 0;
    paimage::RingReconRoundState m_ringRound;
    int                 m_ringAlineCount = 0;
    int                 m_ringChannelCount = 0;
    int                 m_ringBlocksPerFrame = 1;
    int                 m_ringDisplayNx = 0;        // 方案A：= nx（显示=全分辨率）
    int                 m_ringDisplayStep = 1;
    int                 m_ringDisplayFrameSize = 0;
    std::vector<float>  m_ringDisplay0;             // nx*nx 归一化显示帧
    std::vector<float>  m_ringDisplay1;
    int                 m_ringChannels[8] = {0};
    std::vector<float>  m_ringPrevWL2[8];   // per-channel prev wl2 A-line (preprocessed)
    float               m_ringPrevAngle[8] = {0.0f};
    float               m_ringPrevRadius[8] = {0.0f};  // per-channel prev wl2 半径（多半径配准跨块对齐）
    ring_shm_obs::Tracker m_ringObs;

    bool m_initialized;
    bool m_running;
};
