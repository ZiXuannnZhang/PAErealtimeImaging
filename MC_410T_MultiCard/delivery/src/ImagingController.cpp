#include "ImagingController.h"
#include "ChannelNaming.h"
#include "RingSampleWindow.h"
#include "AcqConfig.h"
#include "RingSectorGeometry.h"
#include "RingTimevarLowpassSettings.h"
#include "ImagingSharedMemory.h"
#ifdef _WIN32
#include <windows.h>
#endif
#include <zmq.hpp>
#include <QJsonDocument>
#include <QCryptographicHash>
#include <QJsonObject>
#include <QJsonArray>
#include <QCoreApplication>
#include <QDir>
#include <QDebug>
#include <QTimer>
#include <QFile>
#include <QThread>
#include <cmath>
#include <chrono>
#include <cstring>
#include <random>
#include <limits>

// ZMQ IPC 端点（与 ImagingSvc 子进程约定一致）
static const char *ZMQ_IPC_ENDPOINT = "tcp://127.0.0.1:5555";

static QJsonObject makeRingObservation(const char *kind,
                                       const ring_shm_obs::Snapshot &snapshot)
{
    QJsonObject json = ring_shm_obs::snapshotToJson(snapshot);
    json[QStringLiteral("cmd")] = QStringLiteral("ring_shm_observation");
    json[QStringLiteral("kind")] = QString::fromLatin1(kind);
    json[QStringLiteral("component")] = QStringLiteral("producer");
    return json;
}

// =====================================================================
// 构造 / 析构
// =====================================================================
ImagingController::ImagingController(QObject *parent, bool singlePreviewInFlight)
    : QObject(parent)
    , m_svcProcess(nullptr)
    , m_sharedMemory(nullptr)
    , m_zmqCtx(nullptr)
    , m_zmqSocket(nullptr)
    , m_pollTimer(nullptr)
    , m_frameWidth(0)
    , m_frameHeight(0)
    , m_running(false)
    , m_singlePreviewInFlight(singlePreviewInFlight)
    , m_pulseAccumCount(0)
    , m_pulseAccumSeq(0)
{
}

ImagingController::~ImagingController()
{
    blockSignals(true);
    if (m_svcProcess) disconnect(m_svcProcess, nullptr, this, nullptr);
    stopSvc();
    if (m_svcProcess && m_svcProcess->state() != QProcess::NotRunning) {
        m_svcProcess->kill();
        m_svcProcess->waitForFinished(500);
    }
    finishStopSvc();
    stopRingWorker();
}

// =====================================================================
// 生命周期管理
// =====================================================================
bool ImagingController::startSvc()
{
#ifdef MAINWINDOW_START_TEST_SEAM
    ++m_testSvcStarts;
#endif
    if (m_running) return true;
    if (m_stopping || m_svcResourcesActive) return false;
    ++m_svcLifecycleToken;
    m_svcResourcesActive = true;

    // 允许新一轮成像重新启动常驻工作线程
    {
        std::lock_guard<std::mutex> lk(m_ringReqMutex);
        m_ringWorkerStop = false;
        m_ringReqPending = false;
    }

    // 总脉冲数据量 = physicalChannels × depth（8 物理通道）
    int pulseSize = m_generalParams.physicalChannels * m_generalParams.depth;
    int frameSize = m_scanParams.nx * m_scanParams.ny;

    if (m_ringMode) {
        const auto layout = m_pendingRingLayout;
        emit svcStatus(QString("环形共享内存 %1 MB, blockSize=%2 frameSize=%3")
                           .arg(layout.bytes.mappingBytes / 1048576.0, 0, 'f', 1)
                           .arg(layout.blockSize).arg(layout.frameSize), 0, /*diagnosticOnly=*/true);
        if (!setupRingSharedMemory(layout)) {
            finishStopSvc(); return false;
        }
        m_ringObs.beginSession();
    } else {
        emit svcStatus(QString("[诊断] startSvc: pulseSize=%1 frameSize=%2 nx=%3 ny=%4 depth=%5")
                       .arg(pulseSize).arg(frameSize)
                       .arg(m_scanParams.nx).arg(m_scanParams.ny)
                       .arg(m_generalParams.depth), 0, /*diagnosticOnly=*/true);
        size_t totalSize = sizeof(ImagingShmHeader)
                           + static_cast<size_t>(pulseSize + frameSize) * sizeof(float);

        emit svcStatus(QString("共享内存 %1 MB, pulseSize=%2 frameSize=%3")
                           .arg(totalSize / 1048576.0, 0, 'f', 1)
                           .arg(pulseSize).arg(frameSize), 0, /*diagnosticOnly=*/true);

        setupSharedMemory(pulseSize, frameSize);
    }

    // 创建 ZMQ PAIR 套接字（主进程作为 server bind）
    // linger=0：停止/自动重启后立即释放端口，避免再次启动时 Address in use
    try {
        m_zmqCtx    = new zmq::context_t(1);
        m_zmqSocket = new zmq::socket_t(*m_zmqCtx, zmq::socket_type::pair);
        m_zmqSocket->set(zmq::sockopt::linger, 0);
        // 端口可能处于短暂释放期（TIME_WAIT/旧子进程连接残留），重试绑定
        int bindRetries = 5;
        bool bound = false;
        while (bindRetries-- > 0) {
            try {
                m_zmqSocket->bind(ZMQ_IPC_ENDPOINT);
                bound = true;
                break;
            } catch (const zmq::error_t &e) {
                if (e.num() != EADDRINUSE || bindRetries == 0) {
                    emit svcError(QString("ZMQ bind failed: %1").arg(e.what()));
                    finishStopSvc(); return false;
                }
                m_zmqSocket->close();
                delete m_zmqSocket;
                m_zmqSocket = new zmq::socket_t(*m_zmqCtx, zmq::socket_type::pair);
                m_zmqSocket->set(zmq::sockopt::linger, 0);
                QThread::msleep(200);
            }
        }
        if (!bound) {
            emit svcError("ZMQ bind failed: Address in use（重试后仍失败）");
            finishStopSvc(); return false;
        }
    } catch (const zmq::error_t &e) {
        emit svcError(QString("ZMQ bind failed: %1").arg(e.what()));
        finishStopSvc(); return false;
    }

    // ZMQ 轮询定时器（5ms 间隔，非阻塞收信令）
    m_pollTimer = new QTimer(this);
    connect(m_pollTimer, &QTimer::timeout, this, &ImagingController::pollControlMessages);
    m_pollTimer->start(5);

    // 启动 ImagingSvc 子进程
    // 上一次生命周期遗留的 QProcess 对象在 stopSvc 后已结束，先回收再新建，
    // 支持运行中修改环形参数后的自动重启
    if (m_svcProcess) m_svcProcess->deleteLater();
    m_svcProcess = new QProcess(this);
    m_suppressSvcCrashError = false;   // 新生命周期开始，恢复崩溃上报

    // 查找子进程可执行文件
    QString svcPath = QCoreApplication::applicationDirPath() + "/ImagingSvc.exe";
    if (!QFile::exists(svcPath)) {
        svcPath = QCoreApplication::applicationDirPath() + "/../ImagingSvc/ImagingSvc.exe";
    }
    if (!QFile::exists(svcPath)) {
        emit svcError("找不到 ImagingSvc.exe");
        finishStopSvc(); return false;
    }

    emit svcStatus(QString("启动 ImagingSvc: %1").arg(svcPath), 0, /*diagnosticOnly=*/true);

    connect(m_svcProcess, &QProcess::started,
            this, &ImagingController::onSvcStarted);
    connect(m_svcProcess,
            QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished),
            this, &ImagingController::onSvcFinished);
    connect(m_svcProcess, &QProcess::errorOccurred,
            this, &ImagingController::onSvcErrorOccurred);

    m_svcProcess->setProcessChannelMode(QProcess::ForwardedChannels);
    QStringList serviceArguments;
#ifdef RING_INPUT_TEST_SEAM
    if (m_testLostFatalChild) {
        svcPath=QCoreApplication::applicationDirPath()+"/ring_fbp_service_test.exe";
        serviceArguments << "--fatal-after-ack";
    }
#endif
    m_svcProcess->start(svcPath,serviceArguments);

    // 等待子进程就绪后下发配置和启动命令。
    // 300ms 在系统负载高时 ZMQ PAIR 连接可能尚未建立，configure 会丢失，
    // 加长到 1000ms 保证连接就绪（PAIR connect 前发送的消息会被丢弃）。
    const bool prepareFbp=m_ringMode&&m_fbpSettings.enabled;
    if (prepareFbp) {
        m_fbpPreparing=true;
        m_running=false;
        m_fbpHandshake.arm(++m_fbpPrepareToken,m_ringActiveEpoch);
    }
    const auto token=m_fbpPrepareToken;
    const auto lifecycle = m_svcLifecycleToken;
    QTimer::singleShot(1000, this, [this,prepareFbp,token,lifecycle]() {
        if (lifecycle != m_svcLifecycleToken || m_stopping || !m_svcResourcesActive) return;
        if(prepareFbp&&(!m_fbpPreparing||token!=m_fbpPrepareToken))return;
        sendConfigureAndStart();
    });

    return true;
}

void ImagingController::stopSvc()
{
    m_fbpPreparing=false;++m_fbpPrepareToken; m_fbpHandshake.clear();
#ifdef MAINWINDOW_START_TEST_SEAM
    ++m_testSvcStops;
#endif
    if (!m_svcResourcesActive || m_stopping) return;
    m_stopping = true;
    ++m_svcLifecycleToken;
    m_running.store(false);
    closeRingAdmission();

    // 主动停止（含运行中修改参数后的自动重启）：终止/强杀子进程会触发
    // QProcess::Crashed，属于预期行为，抑制对应的“成像错误”误报
    m_suppressSvcCrashError = true;
    sendCommand({{"cmd", "stop"}});

    // 先停止 ZMQ 轮询，不再处理新消息
    if (m_pollTimer) {
        m_pollTimer->stop();
        delete m_pollTimer;
        m_pollTimer = nullptr;
    }

    // 异步停止子进程（非阻塞，避免 UI 卡顿）
    if (m_svcProcess && m_svcProcess->state() != QProcess::NotRunning) {
        m_svcProcess->terminate();
        // 单次超时：1.5s 后如果进程仍运行则强制 kill
        const auto lifecycle = m_svcLifecycleToken;
        QProcess *const process = m_svcProcess;
        QTimer::singleShot(1500, this, [this, lifecycle, process]() {
            if (lifecycle != m_svcLifecycleToken || !m_stopping || process != m_svcProcess) return;
            if (m_svcProcess && m_svcProcess->state() != QProcess::NotRunning) {
                m_svcProcess->kill();
                m_svcProcess->waitForFinished(500);
            }
            if (lifecycle == m_svcLifecycleToken && m_stopping && process == m_svcProcess)
                finishStopSvc();
        });
    } else {
        finishStopSvc();
    }
}

void ImagingController::finishStopSvc()
{
    if (!m_svcResourcesActive) return;
    ++m_svcLifecycleToken;
    m_stopping = true;
    m_fbpPreparing = false; ++m_fbpPrepareToken; m_fbpHandshake.clear();
    if (m_pollTimer) { m_pollTimer->stop(); delete m_pollTimer; m_pollTimer = nullptr; }
    // 先置停止标志，再无条件汇合环形帧工作线程（不再用超时放行），
    // 最后释放共享内存/ZMQ，杜绝工作线程访问已释放资源。
    m_running.store(false, std::memory_order_relaxed);
    closeRingAdmission();
    stopRingWorker();
    m_ringInFlight = RingBlock{};
    m_ringHasInFlight = false; m_ringPublished = false; m_ringResetPending = false;

    if (m_ringMode && m_zmqSocket) {
        const QJsonDocument doc(makeRingObservation("final", m_ringObs.snapshot()));
        emit svcStatus(QStringLiteral("[RingSHMObs] ")
                           + QString::fromUtf8(doc.toJson(QJsonDocument::Compact)), 0, /*diagnosticOnly=*/true);
    }

    delete m_zmqSocket;  m_zmqSocket = nullptr;
    delete m_zmqCtx;     m_zmqCtx    = nullptr;

    if (m_sharedMemory) {
        m_sharedMemory->detach();
        delete m_sharedMemory;
        m_sharedMemory = nullptr;
    }
    m_ringMapping.close();
    {
        std::lock_guard<std::mutex> lock(m_ringQueueMutex);
        m_ringLayout = {};
    }
    m_dispActive.store(-1, std::memory_order_relaxed);
    m_svcResourcesActive = false;
    m_stopping = false;
    emit svcStopped();
}

bool ImagingController::isRunning() const
{
    return m_running
           && m_svcProcess
           && m_svcProcess->state() == QProcess::Running;
}

// =====================================================================
// 配置（startSvc 之前调用）
// =====================================================================
void ImagingController::configure(const GeneralParams &general,
                                  const ScanParams &scan,
                                  const ReconParams &recon)
{
    m_generalParams = general;
    m_scanParams    = scan;
    m_reconParams   = recon;
    m_frameWidth    = scan.nx;
    m_frameHeight   = scan.ny;

    emit svcStatus(QString("[诊断] configure: nx=%1 ny=%2 depth=%3 cardNum=%4 phyCh=%5")
                   .arg(scan.nx).arg(scan.ny)
                   .arg(general.depth).arg(general.cardNum)
                   .arg(general.physicalChannels), 0, /*diagnosticOnly=*/true);

    // 每脉冲数据量 = 物理通道数 × depth（8 通道 × depth）
    int pulseSize = general.physicalChannels * general.depth;
    m_pulseAccumBuf.resize(pulseSize);
    m_pulseAccumBuf.fill(0.0f);
    m_pulseAccumCount = 0;
    m_pulseAccumSeq   = 0;
}

// =====================================================================
// 环形扫描并行分支：配置 / 块输入 / 共享内存
// =====================================================================
bool ImagingController::configureRing(const RingReconCudaConfig &ringCfg,
                                      const RingTimevarLowpassConfig &timevarCfg,
                                      const int (*sysDelayCh)[2],
                                      const RingFbpSettings &fbp, int scanOverlapAlines)
{
    if (!AcquisitionRoundPlan::validOverlap(ringCfg.alinesPerFrame, ringCfg.enabledChannelCount,
                                             scanOverlapAlines)) {
        emit svcError(QStringLiteral("扫描重叠区域无效"));
        return false;
    }
    std::string timevarError;
    if (!ring_timevar::validate(timevarCfg, ringCfg.daqHz, ringCfg.sampDepth, &timevarError)) {
        emit svcError(QString::fromStdString(timevarError));
        return false;
    }
    int delays[8][2];
    for(int c=0;c<8;++c)for(int w=0;w<2;++w) delays[c][w]=sysDelayCh?sysDelayCh[c][w]:ringCfg.sysDelay[w];
    if(!ring_sample_window::validate(ringCfg.sampDepth,ringCfg.delayCut!=0,delays,ringCfg.enabledChannels,&timevarError,ringCfg.dbrSigRemove != 0)) {
        emit svcError(QString::fromStdString(timevarError));return false;
    }
    auto preparedFbp = fbp;
    preparedFbp.calibrationFile.clear();
    QString fbpError;
    if (!ring_fbp_settings::validate(preparedFbp, ringCfg, delays, &fbpError)) {
        emit svcError(fbpError);
        return false;
    }
    bool calibrationFallback = false;
    if (fbp.enabled && !fbp.calibrationFile.isEmpty()) {
        auto candidate = fbp;
        if (ring_fbp_settings::loadCalibration(candidate, ringCfg.daqHz, &fbpError) &&
            ring_fbp_settings::validate(candidate, ringCfg, delays, &fbpError))
            preparedFbp = std::move(candidate);
        else
            calibrationFallback = true;
    }
    const double grid = std::ceil(ringCfg.fov / ringCfg.gridSize);
    const auto alines = std::int64_t(ringCfg.enabledChannelCount) * ringCfg.alinesPerChannelPerBlock;
    constexpr auto maxInt = (std::numeric_limits<int>::max)();
    if (!(ringCfg.fov > 0 && ringCfg.gridSize > 0 && grid >= 1 &&
          grid <= (std::numeric_limits<std::uint16_t>::max)()) ||
        ringCfg.enabledChannelCount < 1 || ringCfg.enabledChannelCount > 8 ||
        alines <= 0 || alines > maxInt || ringCfg.sampDepth <= 0 ||
        ringCfg.sampDepth > maxInt / alines) {
        emit svcError(QStringLiteral("Invalid ring shared memory dimensions"));
        return false;
    }
    const int nx = static_cast<int>(grid);
    RingLayout layout{nx, int(ringCfg.sampDepth * alines), int(alines),
                      int(ring_snapshot::checkedSquareFrameSize(nx)), {}, 0};
    if (!ring_snapshot::checkedLayout(layout.blockSize, layout.alines, layout.frameSize, layout.bytes)) {
        emit svcError(QStringLiteral("Ring shared memory layout exceeds addressable size"));
        return false;
    }
    const bool restart = m_svcResourcesActive && !m_stopping;
    if (restart) {
        m_ringAdmission.store(false);
        ++m_svcLifecycleToken; // invalidate deferred startup and queued snapshots
        ++m_fbpPrepareToken;
    }
    m_pendingRingLayout = layout;
    m_fbpSettings=preparedFbp;
    const auto effective = QJsonDocument(ring_fbp_settings::toJson(preparedFbp)).toJson(QJsonDocument::Compact);
    m_fbpCalibration = QJsonObject{
        {"requested", fbp.calibrationFile}, {"applied", preparedFbp.calibrationFile},
        {"fallback", calibrationFallback}, {"reason", calibrationFallback ? fbpError : QString{}},
        {"effective_sha256", QString::fromLatin1(QCryptographicHash::hash(effective, QCryptographicHash::Sha256).toHex())}};
    m_ringConfig = ringCfg;
    m_ringScanOverlapAlines = scanOverlapAlines;
    m_ringTimevarConfig = timevarCfg;
    if (sysDelayCh) {
        for (int c = 0; c < 8; ++c)
            for (int w = 0; w < 2; ++w)
                m_ringSysDelayCh[c][w] = sysDelayCh[c][w];
    } else {
        for (int c = 0; c < 8; ++c) {
            m_ringSysDelayCh[c][0] = ringCfg.sysDelay[0];
            m_ringSysDelayCh[c][1] = ringCfg.sysDelay[1];
        }
    }
    m_ringMode   = true;
    emit svcStatus(QString("[诊断] configureRing: sampDepth=%1 block=%2 nx=%3 channels=%4")
                       .arg(m_ringConfig.sampDepth)
                       .arg(m_ringConfig.alinesPerBlock)
                       .arg(nx)
                       .arg(ChannelNaming::maskNames(ChannelNaming::selectionMask(ringCfg.enabledChannels))),
                   0, /*diagnosticOnly=*/true);
    if (calibrationFallback)
        emit svcStatus(QStringLiteral("FBP 标定未应用，使用本次基础参数。文件 %1。原因 %2")
            .arg(fbp.calibrationFile, fbpError), 0);
    // 运行中变更通道数/块尺寸时，共享内存与子进程仍按旧尺寸工作，
    // 通知主窗口自动重启成像服务，避免提交块大小不匹配导致成像错误。
    if (restart) emit ringConfigChangedWhileRunning();
    return true;
}

void ImagingController::applyPlanGeometry(int direction, double origin)
{
    if (!m_ringMode || (hasActiveService() && m_ringConfig.sectorStartDeg != origin)) return;
    m_ringConfig.sectorStartDeg = origin;
    applyMotorRingDirection(direction, false);
}

void ImagingController::applyMotorRingDirection(int sectorCcw, bool updateOrigin)
{
    if (!m_ringMode) return;
    const bool directionChanged = m_ringConfig.sectorCcw != sectorCcw;
    const bool originChanged = updateOrigin &&
        m_ringConfig.sectorStartDeg != ring_sector::kNineOClockDeg;
    m_ringConfig.sectorCcw = sectorCcw;
    if (updateOrigin) m_ringConfig.sectorStartDeg = ring_sector::kNineOClockDeg;
    if (originChanged && m_svcResourcesActive && !m_stopping) {
        m_ringAdmission.store(false);
        ++m_svcLifecycleToken;
        ++m_fbpPrepareToken;
        emit ringConfigChangedWhileRunning();
    } else if (directionChanged) emit ringDirectionChanged(sectorCcw);
}

namespace {
std::uint64_t newRingEpoch()
{
    static std::atomic<std::uint64_t> counter{0};
    static const std::uint64_t seed = [] {
        std::random_device rd;
        return (std::uint64_t(rd()) << 32) ^ rd() ^ ring_shm_obs::wallNowUs();
    }();
    std::uint64_t value = seed + ++counter;
    if (!value) value = seed + ++counter;
    return value;
}
}

bool ImagingController::submitRingBlock(const QVector<float> &rawBlock,
                                  const QVector<float> &anglesDeg,
                                  const QVector<quint8> &channels,
                                  const paimage::RoundIdentity &round,
                                  int blockSeq, std::uint64_t *outSubmitIndex,
                                  bool sourceRoundComplete, int sectorCcw,
                                  paimage::RingBlockEvidence evidence)
{
    if (outSubmitIndex) *outSubmitIndex = 0;
    if (!round.valid() || blockSeq < 0 || (sectorCcw < -1 || sectorCcw > 1)) {
        std::lock_guard<std::mutex> lock(m_ringQueueMutex);
        ++m_ringRejectedCount;
        return false;
    }
    RingBlock block{rawBlock, anglesDeg, channels, round, 0, ring_shm_obs::wallNowUs(),
                    blockSeq, sectorCcw, sourceRoundComplete, 0, evidence};
    bool accepted = false;
    {
        std::lock_guard<std::mutex> lock(m_ringQueueMutex);
        // Establish the source baseline before queue capacity can reject a block.
        if (m_ringAdmission.load() && m_ringRequestedEpoch && !m_ringInputFailed) {
            if (m_ringBaselineRound.valid() && round < m_ringBaselineRound) {
                ++m_ringRejectedCount; return false;
            }
            if (round != m_ringBaselineRound) {
                m_ringBaselineRound = round; m_ringBaselineSeq = blockSeq;
            }
            if (blockSeq < m_ringBaselineSeq) { ++m_ringRejectedCount; return false; }
            block.roundBlockIndex = uint32_t(blockSeq - m_ringBaselineSeq);
        }
        const size_t bytes = size_t(m_ringLayout.blockSize) * sizeof(float)
                           + size_t(m_ringLayout.alines) * (sizeof(float) + 1);
        constexpr size_t kMaxPendingBytes = 1024ull * 1024 * 1024;
        if (rawBlock.size() == m_ringLayout.blockSize && anglesDeg.size() == m_ringLayout.alines
            && channels.size() == m_ringLayout.alines
            && m_ringAdmission.load() && m_ringRequestedEpoch && !m_ringInputFailed
            && m_ringPendingCount < 8 && bytes <= kMaxPendingBytes
            && m_ringRetiredBytes <= kMaxPendingBytes - bytes
            && m_ringRetiredInFlightBytes <= kMaxPendingBytes - bytes - m_ringRetiredBytes
            && m_ringPendingBytes <= kMaxPendingBytes - bytes - m_ringRetiredBytes - m_ringRetiredInFlightBytes
            && m_ringSubmitIndex != std::numeric_limits<std::uint64_t>::max()) {
            block.index = ++m_ringSubmitIndex;
            if (outSubmitIndex) *outSubmitIndex = block.index;
            m_ringPendingBytes += bytes; ++m_ringPendingCount;
            m_ringQueue.push_back(std::move(block));
            accepted = true; ++m_ringAcceptedCount;
        } else {
            ++m_ringRejectedCount;
            const bool eligible = rawBlock.size() == m_ringLayout.blockSize && anglesDeg.size() == m_ringLayout.alines
                && channels.size() == m_ringLayout.alines && m_ringAdmission.load()
                && m_ringRequestedEpoch && !m_ringInputFailed
                && m_ringSubmitIndex != std::numeric_limits<std::uint64_t>::max();
            if (eligible) {
                auto *last = m_ringRejections.empty() ? nullptr : &m_ringRejections.back();
                if (last && last->epoch == m_ringRequestedEpoch && last->round == round
                    && last->afterIndex == m_ringSubmitIndex && last->direction == sectorCcw && !last->terminal
                    && last->last != UINT32_MAX && block.roundBlockIndex == last->last + 1) {
                    last->last = block.roundBlockIndex; last->terminal = sourceRoundComplete;
                } else if (m_ringRejections.size() < 64) {
                    m_ringRejections.push_back({round, m_ringRequestedEpoch, m_ringSubmitIndex,
                        block.roundBlockIndex, block.roundBlockIndex, sectorCcw, sourceRoundComplete});
                } else m_ringRejectionOverflow = true;
            }
        }
    }
    return accepted;
}

bool ImagingController::sendRingReset()
{
    std::lock_guard<std::mutex> lock(m_ringQueueMutex);
    if (!m_ringAdmission.load() || !m_ringRequestedEpoch || m_ringInputFailed || m_ringRejectionOverflow) return false;
    const size_t blockBytes = size_t(m_ringLayout.blockSize) * sizeof(float)
                            + size_t(m_ringLayout.alines) * (sizeof(float) + 1);
    m_ringRetiredInFlightBytes += (m_ringPendingCount - m_ringQueue.size()) * blockBytes;
    if (!m_ringQueue.empty()) {
        m_ringRetiredBytes += m_ringQueue.size() * blockBytes;
        m_ringRetiredQueues.push_back(std::move(m_ringQueue));
    }
    m_ringPendingBytes = 0; m_ringPendingCount = 0;
    // Retain old-epoch evidence until the owner reports it as superseded.
    m_ringRequestedEpoch = newRingEpoch();
    m_ringBaselineRound = {}; m_ringBaselineSeq = 0;
    m_ringInputFailed = false;
    return true;
}

void ImagingController::clearRingInput()
{
    std::lock_guard<std::mutex> lock(m_ringQueueMutex);
    m_ringQueue.clear(); m_ringRetiredQueues.clear(); m_ringRetiredBytes = 0; m_ringRetiredInFlightBytes = 0; m_ringPendingBytes = 0; m_ringPendingCount = 0;
    m_ringRequestedEpoch = 0;
    m_ringRejections.clear(); m_ringRejectionOverflow = false;
    m_ringBaselineRound = {}; m_ringBaselineSeq = 0;
    m_ringInputFailed = true;
}

void ImagingController::closeRingAdmission()
{
    m_ringAdmission.store(false);
    clearRingInput();
}

bool ImagingController::setupRingSharedMemory(RingLayout layout, const wchar_t *name)
{
    const size_t total = ring_terminal::mappingSize(layout.bytes);
    if (!total) return false;
    const auto created = m_ringMapping.create(total, name);
    if (created != ring_input::Result::Ok || m_ringMapping.capacity() < total) {
        emit svcError(QStringLiteral("环形 v3 映射创建失败（可能存在旧进程），result=%1").arg(int(created)));
        return false;
    }
    layout.capacity = total; // excluding OS page-rounding slack
    std::memset(m_ringMapping.data(), 0, layout.bytes.mappingBytes);
    auto *h = static_cast<RingImagingShmHeader *>(m_ringMapping.data());
    h->magic = 0x52494E47u; h->version = 2;
    h->block_size = uint32_t(layout.blockSize); h->alines = uint32_t(layout.alines);
    h->frame_size = uint32_t(layout.frameSize); h->nx = uint16_t(layout.nx); h->ny = uint16_t(layout.nx);
    h->display_nx = h->nx; h->display_ny = h->ny;
    h->display_frame_size = h->frame_size;
    h->snapshot_step = 1;
    h->flags |= ring_terminal::kFlag;
    for (int i = 0; i < ring_terminal::kSlots; ++i)
        *ring_terminal::slot(m_ringMapping.data(), total, layout.bytes, i) = {};
    const auto epoch = newRingEpoch();
    const auto result = ring_input::initialize(m_ringInputMutex, m_ringMapping.data(), layout.capacity, epoch, 5);
    if (result != ring_input::Result::Ok) {
        emit svcError(QStringLiteral("环形 v3 映射初始化失败 result=%1").arg(int(result)));
        return false;
    }
    {
        std::lock_guard<std::mutex> lock(m_ringQueueMutex);
        m_ringLayout = layout;
        m_ringRequestedEpoch = epoch;
        m_ringInputFailed = false;
    }
    m_ringActiveEpoch = epoch; m_ringHasInFlight = false; m_ringPublished = false;
    m_ringResetPending = true; m_ringResetTarget = epoch;
    m_ringDeadline = std::chrono::steady_clock::time_point::max();
    return true;
}

void ImagingController::pumpRingInput()
{
    if (!m_ringAdmission.load()) return;
    std::uint64_t requested, acceptedCount, rejectedCount; bool failed, rejectionOverflow;
    std::vector<std::deque<RingBlock>> retired;
    size_t retiredBytes = 0;
    { std::lock_guard<std::mutex> lock(m_ringQueueMutex);
      retired.swap(m_ringRetiredQueues); retiredBytes = m_ringRetiredBytes;
      requested = m_ringRequestedEpoch; failed = m_ringInputFailed; rejectionOverflow = m_ringRejectionOverflow;
      acceptedCount = m_ringAcceptedCount; rejectedCount = m_ringRejectedCount; }
    if (acceptedCount != m_ringReportedAccepted || rejectedCount != m_ringReportedRejected) {
        emit svcStatus(QStringLiteral("[RingInput] enqueued_total=%1 dropped_total=%2")
                           .arg(acceptedCount).arg(rejectedCount), 0, /*diagnosticOnly=*/true);
        m_ringReportedAccepted = acceptedCount; m_ringReportedRejected = rejectedCount;
    }
    retired.clear();
    { std::lock_guard<std::mutex> lock(m_ringQueueMutex);
      m_ringRetiredBytes -= retiredBytes; }
    if (!requested) return;
    // Reset cannot discard evidence that the service has not received. Report
    // superseded records locally, without injecting them into the new epoch.
    for (;;) {
        RingRejection marker{};
        {
            std::lock_guard<std::mutex> lock(m_ringQueueMutex);
            if (m_ringRejections.empty() || m_ringRejections.front().epoch == m_ringRequestedEpoch) break;
            marker = m_ringRejections.front(); m_ringRejections.pop_front();
        }
        QJsonObject evidence{{"cmd", "ring_shm_observation"}, {"kind", "capacity_rejected"},
            {"component", "producer"}, {"superseded", true}, {"reconstruction_complete", false},
            {"input_epoch", QString::number(marker.epoch)},
            {"measurement_session", QString::number(marker.round.measurementSession)},
            {"round_generation", QString::number(marker.round.roundGeneration)},
            {"first_block_index", static_cast<qint64>(marker.first)},
            {"last_block_index", static_cast<qint64>(marker.last)}, {"source_terminal", marker.terminal}};
        emit svcStatus(QStringLiteral("[RingSHMObs] ")
            + QString::fromUtf8(QJsonDocument(evidence).toJson(QJsonDocument::Compact)), 0, /*diagnosticOnly=*/true);
    }
    auto fail = [this, requested, failed](const QString &reason) {
        if (failed) { emit svcError(QStringLiteral("环形输入撤回失败：") + reason); stopSvc(); return; }
        { std::lock_guard<std::mutex> lock(m_ringQueueMutex);
          if (m_ringRequestedEpoch != requested) return;
          m_ringInputFailed = true; m_ringQueue.clear(); m_ringRejections.clear(); m_ringRejectionOverflow = false;
          m_ringPendingBytes = 0; m_ringPendingCount = 0;
          // Invalidate a possibly still-ready slot on the next pump.
          m_ringRequestedEpoch = newRingEpoch(); }
        m_ringInFlight = RingBlock{}; m_ringHasInFlight = false; m_ringPublished = false;
        if (m_fbpHandshake.stage!=RingFbpHandshake::Stage::Off) {
            failFbp(QStringLiteral("环形输入中止：")+reason);
        } else {
            emit ringInputFailed();
            emit svcError(QStringLiteral("环形输入中止：") + reason);
        }
    };
    const auto now = std::chrono::steady_clock::now();
    if (rejectionOverflow) { fail(QStringLiteral("容量拒收证据队列溢出")); return; }
    if (requested != m_ringActiveEpoch) {
        if (m_ringResetTarget != requested) {
            m_ringResetTarget = requested;
            m_ringDeadline = now + std::chrono::seconds(2);
        }
        if (now >= m_ringDeadline) { fail(QStringLiteral("共享槽重置超时")); return; }
        const auto r = ring_input::reset(m_ringInputMutex, m_ringMapping.data(), m_ringMapping.capacity(), requested, 5);
        if (r == ring_input::Result::Timeout) return;
        if (r != ring_input::Result::Ok) { fail(QStringLiteral("共享槽重置失败 %1").arg(int(r))); return; }
        m_ringRejectionDeadline = std::chrono::steady_clock::time_point::max();
        m_ringActiveEpoch = requested; m_ringInFlight = RingBlock{}; m_ringHasInFlight = false; m_ringPublished = false;
        { std::lock_guard<std::mutex> lock(m_ringQueueMutex); m_ringRetiredInFlightBytes = 0; }
        m_ringResetPending = true; m_ringNextNotify = now;
        m_ringDeadline = now + std::chrono::seconds(2);
        m_ringObs.resetEpoch();
    }
    if (failed) { stopSvc(); return; }
    if (m_ringResetPending) {
        if (m_ringDeadline == std::chrono::steady_clock::time_point::max())
            m_ringDeadline = now + std::chrono::seconds(2);
        if (now >= m_ringDeadline) { fail(QStringLiteral("重置信令超时")); return; }
        if (now < m_ringNextNotify) return;
        m_ringNextNotify = now + std::chrono::milliseconds(100);
        const bool sent = sendCommand({{"cmd", "ring_reset"}, {"input_epoch", QString::number(m_ringActiveEpoch)}});
        emit svcStatus(QStringLiteral("[RingInput] reset_notification_%1 epoch=%2")
            .arg(sent ? QStringLiteral("sent") : QStringLiteral("failed")).arg(m_ringActiveEpoch), 0, /*diagnosticOnly=*/true);
        if (!sent) return;
        m_ringResetPending = false;
    }
    if (!m_ringHasInFlight) {
        RingRejection marker{}; bool haveMarker = false;
        {
            std::lock_guard<std::mutex> lock(m_ringQueueMutex);
            if (m_ringRequestedEpoch != m_ringActiveEpoch || m_ringInputFailed) return;
            if (!m_ringRejections.empty() && (m_ringQueue.empty()
                || m_ringRejections.front().afterIndex < m_ringQueue.front().index)) {
                marker = m_ringRejections.front(); haveMarker = true;
            }
        }
        if (haveMarker) {
            if (m_ringRejectionDeadline == std::chrono::steady_clock::time_point::max()) {
                m_ringRejectionDeadline = now + std::chrono::seconds(2); m_ringNextNotify = now;
            }
            if (now >= m_ringRejectionDeadline) { fail(QStringLiteral("容量拒收信令超时")); return; }
            if (now < m_ringNextNotify) return;
            m_ringNextNotify = now + std::chrono::milliseconds(100);
            QJsonObject msg{{"cmd", "ring_capacity_rejected"}, {"input_epoch", QString::number(marker.epoch)},
                {"measurement_session", QString::number(marker.round.measurementSession)},
                {"round_generation", QString::number(marker.round.roundGeneration)},
                {"first_block_index", static_cast<qint64>(marker.first)},
                {"last_block_index", static_cast<qint64>(marker.last)}, {"source_terminal", marker.terminal},
                {"sector_ccw", marker.direction}};
            if (!sendCommand(msg)) return;
            { std::lock_guard<std::mutex> lock(m_ringQueueMutex);
              if (m_ringRequestedEpoch == marker.epoch && !m_ringRejections.empty()) {
                  auto &front = m_ringRejections.front();
                  if (front.last == marker.last) m_ringRejections.pop_front();
                  else front.first = marker.last + 1;
              } }
            m_ringRejectionDeadline = std::chrono::steady_clock::time_point::max();
            return;
        }
        std::lock_guard<std::mutex> lock(m_ringQueueMutex);
        if (m_ringInputFailed || m_ringRequestedEpoch != m_ringActiveEpoch || m_ringQueue.empty()) return;
        // A producer may have appended a rejection after the first check.
        if (!m_ringRejections.empty()
            && m_ringRejections.front().afterIndex < m_ringQueue.front().index) return;
        m_ringInFlight = std::move(m_ringQueue.front()); m_ringQueue.pop_front();
        m_ringHasInFlight = true; m_ringPublished = false;
        m_ringNextNotify = now;
        m_ringDeadline = now + std::chrono::seconds(2);
    }
    if (!m_ringPublished) {
        if (now >= m_ringDeadline) { fail(QStringLiteral("块发布超时")); return; }
        const auto &b = m_ringInFlight;
        ring_input::Identity id{m_ringActiveEpoch, b.index, b.round.measurementSession,
            b.round.roundGeneration, b.wallUs, uint32_t(b.seq), b.direction, b.complete, b.roundBlockIndex};
        const auto r = ring_input::publish(m_ringInputMutex, m_ringMapping.data(), m_ringMapping.capacity(), id,
                                         b.raw.constData(), b.angles.constData(), b.channels.constData(), 5);
        if (r == ring_input::Result::Busy || r == ring_input::Result::Timeout) return;
        if (r != ring_input::Result::Ok) { fail(QStringLiteral("发布失败 %1").arg(int(r))); return; }
        m_ringPublished = true;
        const auto event = m_ringObs.observeProducerSubmit(0, 0, uint32_t(b.seq), b.wallUs, b.index);
        if (event.periodicDue) {
            const QJsonDocument doc(makeRingObservation("periodic", m_ringObs.snapshot()));
            emit svcStatus(QStringLiteral("[RingSHMObs] ")
                               + QString::fromUtf8(doc.toJson(QJsonDocument::Compact)), 0, /*diagnosticOnly=*/true);
        }
    }
    // A delayed owner-thread tick may arrive after the deadline even though
    // the service already copied this exact publication. Give a published
    // block one final bounded acknowledgement check before failing.
    bool copied = false;
    const auto ack = ring_input::acknowledged(m_ringInputMutex, m_ringMapping.data(), m_ringMapping.capacity(),
                                              m_ringActiveEpoch, m_ringInFlight.index, copied, 5);
    const auto expired = std::chrono::steady_clock::now() >= m_ringDeadline;
    if (ack == ring_input::Result::Timeout) {
        if (expired) fail(QStringLiteral("块消费确认超时"));
        return;
    }
    if (ack != ring_input::Result::Ok) { fail(QStringLiteral("消费确认失败 %1").arg(int(ack))); return; }
    if (copied) {
        { std::lock_guard<std::mutex> lock(m_ringQueueMutex);
          if (m_ringRequestedEpoch == m_ringActiveEpoch && m_ringPendingCount) {
              --m_ringPendingCount;
              m_ringPendingBytes -= size_t(m_ringLayout.blockSize) * sizeof(float)
                  + size_t(m_ringLayout.alines) * (sizeof(float) + 1);
          } }
        emit svcStatus(QStringLiteral("[RingInput] acknowledged id=%1").arg(m_ringInFlight.index), 0, /*diagnosticOnly=*/true);
        m_ringInFlight = RingBlock{}; m_ringHasInFlight = false; m_ringPublished = false; return;
    }
    if (expired) { fail(QStringLiteral("块消费确认超时")); return; }
    if (now < m_ringNextNotify) return;
    m_ringNextNotify = now + std::chrono::milliseconds(100);
    QJsonObject ready{{"cmd", "ring_block_ready"}, {"input_epoch", QString::number(m_ringActiveEpoch)},
                      {"publication_id", QString::number(m_ringInFlight.index)}, {"seq", m_ringInFlight.seq},
                      {"submit_index", static_cast<qint64>(m_ringInFlight.index)},
                      {"logical_block", m_ringInFlight.evidence.logicalBlock},
                      {"trigger_observed", m_ringInFlight.evidence.observed},
                      {"trigger_expected", m_ringInFlight.evidence.expected},
                      {"relative_order_only", m_ringInFlight.evidence.relativeOnly}};
#ifdef RING_INPUT_TEST_SEAM
    int remaining = m_testFailRingNotifications.load();
    while (remaining > 0 && !m_testFailRingNotifications.compare_exchange_weak(remaining, remaining - 1)) {}
    const bool sent = remaining > 0 ? false : sendCommand(ready);
#else
    const bool sent = sendCommand(ready);
#endif
    emit svcStatus(QStringLiteral("[RingInput] notification_%1 id=%2")
        .arg(sent ? QStringLiteral("sent") : QStringLiteral("failed")).arg(m_ringInFlight.index), 0, /*diagnosticOnly=*/true);
}

void ImagingController::processRingMessage(const QJsonObject &msg)
{
    const QString cmd = msg["cmd"].toString();
    if (cmd != "ring_snapshot_ready" || !m_ringMapping.data()) return;

    const auto identity = ring_round_identity::parse(msg);
    if (!identity.valid) {
        emit svcStatus(QStringLiteral("[RingRoundIdentity] snapshot rejected: ")
                           + identity.error, 0);
        return;
    }

#ifdef MAINWINDOW_START_TEST_SEAM
    m_testLastRingAlgorithm = msg.value(QStringLiteral("recon_algorithm")).toString();
#endif
    const QJsonValue submitValue = msg.value(QStringLiteral("submit_index"));
    const bool hasSubmitIndex = !submitValue.isUndefined() &&
                                 !submitValue.isNull() &&
                                 submitValue.toVariant().toULongLong() != 0;
    const std::uint64_t submitIndex = hasSubmitIndex
        ? submitValue.toVariant().toULongLong() : 0;
    // Terminal events come from the mailbox, even if the ZMQ notification
    // arrives twice or is lost. Only the preview can be coalesced.
    if (msg.value(QStringLiteral("round_complete")).toBool(false)) {
        m_ringReqCv.notify_one();
        return;
    }
    startRingFrameWorker(msg["seq"].toInt(), submitIndex, hasSubmitIndex, identity.identity, false);
}

void ImagingController::startRingFrameWorker(int seq,
                                             std::uint64_t submitIndex,
                                             bool hasSubmitIndex,
                                             const paimage::RoundIdentity &round, bool roundComplete)
{
    if (!m_ringAdmission.load()) return;

    {
        std::lock_guard<std::mutex> lk(m_ringReqMutex);
        if (m_ringWorkerStop) return;
        m_ringReqSeq = seq;
        m_ringReqSubmitIndex = submitIndex;
        m_ringReqHasSubmitIndex = hasSubmitIndex;
        m_ringReqRound = round;
        m_ringReqRoundComplete = roundComplete;
        m_ringReqPending = true;   // 处理期间再来新帧：覆盖为最新一帧
    }
    m_ringReqCv.notify_one();
    ensureRingWorkerStarted();
}

void ImagingController::ensureRingWorkerStarted()
{
    std::lock_guard<std::mutex> lk(m_ringWorkerMutex);
    if (m_ringWorker.joinable()) return;
    {
        std::lock_guard<std::mutex> rl(m_ringReqMutex);
        if (m_ringWorkerStop) return;
    }
    const quint64 lifecycle = m_svcLifecycleToken; // owner thread only
    m_ringWorker = std::thread([this, lifecycle, layout = m_ringLayout]() { ringWorkerLoop(lifecycle, layout); });
}

void ImagingController::stopRingWorker()
{
    {
        std::lock_guard<std::mutex> lk(m_ringReqMutex);
        m_ringWorkerStop = true;
        m_ringReqPending = false;
        m_ringReqSubmitIndex = 0;
        m_ringReqHasSubmitIndex = false;
        m_ringReqRound = paimage::RoundIdentity{};
    }
    m_ringReqCv.notify_all();
    std::lock_guard<std::mutex> lk(m_ringWorkerMutex);
    if (m_ringWorker.joinable())
        m_ringWorker.join();
}

void ImagingController::ringWorkerLoop(quint64 lifecycle, const RingLayout &layout)
{
#ifdef _WIN32
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
#endif
    while (true) {
        processRingTerminal(lifecycle, layout);
        int seq = -1;
        std::uint64_t submitIndex = 0;
        bool hasSubmitIndex = false;
        paimage::RoundIdentity round;
        bool roundComplete = false;
        {
            std::unique_lock<std::mutex> lk(m_ringReqMutex);
            const auto canPublishPreview = [this] {
                if (!m_ringReqPending) return false;
                const bool first = m_dispConsumed[0].load(std::memory_order_acquire);
                const bool second = m_dispConsumed[1].load(std::memory_order_acquire);
                return m_singlePreviewInFlight ? first && second : first || second;
            };
            if (!m_ringWorkerStop && !canPublishPreview())
                m_ringReqCv.wait_for(lk, std::chrono::milliseconds(20));
            if (m_ringWorkerStop) break;
            if (!canPublishPreview()) continue;
            seq = m_ringReqSeq;
            submitIndex = m_ringReqSubmitIndex;
            hasSubmitIndex = m_ringReqHasSubmitIndex;
            round = m_ringReqRound;
            roundComplete = m_ringReqRoundComplete;
            m_ringReqPending = false;
        }
        if (seq >= 0)
            processRingFrame(seq, submitIndex, hasSubmitIndex, round, roundComplete, lifecycle, layout);
    }
}

void ImagingController::processRingTerminal(quint64 lifecycle, const RingLayout &layout)
{
    if (!m_ringAdmission.load()) return;
    for (int i = 0; i < ring_terminal::kSlots; ++i) {
        if (!m_terminalConsumed[i].load(std::memory_order_acquire) ||
            (m_terminalBuffers[i] && m_terminalBuffers[i].use_count() != 1))
            continue;
        ring_terminal::Header meta{};
        {
            const auto locked = m_ringTerminalMutex.lock(5);
            if (locked == ring_input::Result::Abandoned) m_ringTerminalMutex.unlock();
            if (locked != ring_input::Result::Ok) return;
            ring_input::Unlock unlock{m_ringTerminalMutex};
            auto *slot = ring_terminal::oldest(m_ringMapping.data(), layout.capacity, layout.bytes);
            if (!slot) return;
            auto &frame = m_terminalBuffers[i];
            if (!frame) frame = std::make_shared<std::vector<float>>();
            frame->resize(layout.bytes.frameBytes / sizeof(float));
            std::memcpy(frame->data(), slot + 1, layout.bytes.frameBytes);
            meta = *slot;
            slot->submitIndex = 0;
            m_terminalConsumed[i].store(false, std::memory_order_release);
        }
        const int index = i + 2;
        QMetaObject::invokeMethod(this, [this, meta, index, lifecycle] {
            if (lifecycle != m_svcLifecycleToken || !m_ringAdmission.load()) {
                emit ringTerminalUnavailable(meta.round.measurementSession, meta.round.roundGeneration,
                                             meta.submitIndex, QStringLiteral("service_cancelled"));
                releaseSnapshotBuffer(index);
                return;
            }
            emit ringSnapshotReady(int(meta.seq), meta.submitIndex, true,
                meta.round.measurementSession, meta.round.roundGeneration, true, index);
        }, Qt::QueuedConnection);
    }
}

void ImagingController::processRingFrame(int seq,
                                         std::uint64_t submitIndex,
                                         bool hasSubmitIndex,
                                         const paimage::RoundIdentity &round, bool roundComplete,
                                         quint64 lifecycle, const RingLayout &layout)
{
    if (!m_ringAdmission.load()) return;
#ifdef RING_INPUT_TEST_SEAM
    if (m_testBeforeRingCopy) m_testBeforeRingCopy();
#endif

    // The sole Ring worker can write only into a released transport slot.
    const int active = m_dispActive.load(std::memory_order_relaxed);
    int target = active < 0 ? 0 : 1 - active;
    if (!m_dispConsumed[target].exchange(false)) {
        target = 1 - target;
        if (!m_dispConsumed[target].exchange(false)) return;
    }
    const auto floats = layout.bytes.frameBytes / sizeof(float);
    try {
        if (m_dispBuf[target].size() != floats)
            m_dispBuf[target].resize(floats);
    } catch (...) {
        releaseSnapshotBuffer(target);
        emit svcStatus(QStringLiteral("[RingSnapshot] preview buffer allocation failed"), 0);
        return;
    }

    std::uint32_t observedSeq = 0;
    auto copied = ring_snapshot::CopyResult::LockFailed;
    const auto locked = m_ringOutputMutex.lock(5);
    if (locked == ring_input::Result::Ok) {
        struct OutputView {
            ring_input::NativeMapping &map;
            bool lock() { return true; } // already locked above
            void unlock() {}             // released below, even for invalid bounds
            void *data() {
                auto *h = static_cast<RingImagingShmHeader *>(map.data());
                return h && h->frame_ready ? h : nullptr;
            }
        } view{m_ringMapping};
        copied = ring_snapshot::copy(view, static_cast<std::uint32_t>(seq), layout.bytes,
            layout.capacity, m_dispBuf[target].data(), m_dispBuf[target].size(), observedSeq);
        m_ringOutputMutex.unlock();
    } else if (locked == ring_input::Result::Abandoned) {
        if (layout.capacity >= sizeof(RingImagingShmHeader)) {
            auto *header = static_cast<RingImagingShmHeader *>(m_ringMapping.data());
            if (header) header->frame_ready = 0;
        }
        m_ringOutputMutex.unlock();
    }
    if (copied != ring_snapshot::CopyResult::Copied) {
        m_dispConsumed[target].store(true, std::memory_order_release);
        emit svcStatus(QStringLiteral("[RingSnapshot] copy rejected result=%1 notify_seq=%2 shm_seq=%3")
            .arg(static_cast<int>(copied)).arg(seq).arg(observedSeq), 0,
            /*diagnosticOnly=*/copied != ring_snapshot::CopyResult::InvalidBounds);
        return;
    }

    m_dispSeq[target].store(seq, std::memory_order_release);
    m_dispActive.store(target, std::memory_order_release);

    // 停止后的迟到帧不再发 UI（避免停止后窗口重新弹出）
    if (!m_ringAdmission.load()) {
        releaseSnapshotBuffer(target);
        return;
    }
    QMetaObject::invokeMethod(this, [this, seq, submitIndex, hasSubmitIndex,
                                     round, roundComplete, target, lifecycle]() {
        if (lifecycle != m_svcLifecycleToken || !m_ringAdmission.load()) {
            releaseSnapshotBuffer(target);
            return;
        }
        emit ringSnapshotReady(seq,
                               static_cast<quint64>(submitIndex),
                               hasSubmitIndex,
                               static_cast<quint64>(round.measurementSession),
                               static_cast<quint64>(round.roundGeneration),
                               roundComplete, target);
    }, Qt::QueuedConnection);
}

// =====================================================================
// 数据输入（MainWindow 调用，多卡聚合模式）
// 每张采集卡提供 2 个物理通道（freqA=通道A, freqB=通道B）
// 4 卡总计 8 通道，布局：
//   [卡0_A_depth, 卡0_B_depth, 卡1_A_depth, 卡1_B_depth,
//    卡2_A_depth, 卡2_B_depth, 卡3_A_depth, 卡3_B_depth]
// 由 flushPulseData 负责提交给子进程
// =====================================================================
void ImagingController::feedPulseData(int cardId, uint16_t triggerSeq,
                                       const QVector<float> &freqA,
                                       const QVector<float> &freqB)
{
    if (!m_running || !m_sharedMemory) return;

    int depth      = m_generalParams.depth;
    int sampleCnt  = qMin(freqA.size(), depth);

    // 物理通道 A：偏移 = cardId × 2 × depth
    int offsetA = cardId * 2 * depth;
    if (offsetA + sampleCnt <= m_pulseAccumBuf.size()) {
        std::memcpy(m_pulseAccumBuf.data() + offsetA,
                    freqA.constData(),
                    static_cast<size_t>(sampleCnt) * sizeof(float));
    }

    // 物理通道 B：偏移 = (cardId × 2 + 1) × depth
    if (!freqB.isEmpty()) {
        int sampleCntB = qMin(freqB.size(), depth);
        int offsetB = (cardId * 2 + 1) * depth;
        if (offsetB + sampleCntB <= m_pulseAccumBuf.size()) {
            std::memcpy(m_pulseAccumBuf.data() + offsetB,
                        freqB.constData(),
                        static_cast<size_t>(sampleCntB) * sizeof(float));
        }
    }

    m_pulseAccumCount++;

    // 用最后一张卡的 triggerSeq 作为脉冲序号
    m_pulseAccumSeq = triggerSeq;
}

// =====================================================================
// 刷新脉冲：将累积缓冲写入共享内存，通知子进程处理
// 由 MainWindow 在完成一轮多卡馈送后调用
// =====================================================================
void ImagingController::flushPulseData()
{
    if (!m_running || !m_sharedMemory) return;
    if (m_pulseAccumCount == 0) return;

    int pulseSize = m_generalParams.physicalChannels * m_generalParams.depth;

    m_sharedMemory->lock();
    auto *h = static_cast<ImagingShmHeader *>(m_sharedMemory->data());
    std::memcpy(reinterpret_cast<float *>(h + 1),
                m_pulseAccumBuf.constData(),
                static_cast<size_t>(pulseSize) * sizeof(float));
    h->pulse_seq   = static_cast<uint32_t>(m_pulseAccumSeq);
    h->pulse_ready = 1;
    m_sharedMemory->unlock();

    sendCommand({{"cmd", "pulse_ready"}, {"seq", m_pulseAccumSeq}});

    // 清空缓冲，准备下一脉冲
    m_pulseAccumBuf.fill(0.0f);
    m_pulseAccumCount = 0;
}

// =====================================================================
// 图像数据读取
// =====================================================================
QImage ImagingController::getLatestImage() const
{
    QMutexLocker locker(&m_frameMutex);
    if (m_latestFrame.isEmpty()) return QImage();
    return frameDataToImage(m_latestFrame, m_frameWidth, m_frameHeight);
}

QVector<float> ImagingController::getLatestFrameData() const
{
    QMutexLocker l(&m_frameMutex);
    return m_latestFrame;
}

int ImagingController::frameWidth() const  { return m_frameWidth; }
int ImagingController::frameHeight() const { return m_frameHeight; }

const float *ImagingController::snapshotBuffer(int index) const
{
    if (index >= 2) {
        const auto frame = terminalSnapshotBuffer(index);
        return frame ? frame->data() : nullptr;
    }
    if (index < 0 || index > 1) return nullptr;
    if (m_dispBuf[index].empty()) return nullptr;
    if (m_dispSeq[index].load(std::memory_order_acquire) < 0) return nullptr;
    return m_dispBuf[index].data();
}

void ImagingController::releaseSnapshotBuffer(int index)
{
    if (index >= 2 && index < 2 + ring_terminal::kSlots) {
        m_terminalConsumed[index - 2].store(true, std::memory_order_release);
        m_ringReqCv.notify_one();
        return;
    }
    if (index < 0 || index > 1) return;
    m_dispConsumed[index].store(true, std::memory_order_release);
    m_ringReqCv.notify_one();
}

std::shared_ptr<std::vector<float>> ImagingController::terminalSnapshotBuffer(int index) const
{
    if (index < 2 || index >= 2 + ring_terminal::kSlots) return {};
    return m_terminalBuffers[index - 2];
}

int ImagingController::ringBlocksPerFrame() const
{
    const int cnt = m_ringConfig.enabledChannelCount;
    const int perBlock = m_ringConfig.alinesPerChannelPerBlock;
    if (cnt <= 0 || perBlock <= 0) return 1;
    // 每块每通道含 2 个波长各 perBlock/2 根 A-line；
    // 一整圈所需块数 = alinesPerFrame / (启用通道数 × 每块每通道触发数)
    const int blocks = m_ringConfig.alinesPerFrame / (cnt * perBlock);
    return blocks > 0 ? blocks : 1;
}

std::uint64_t ImagingController::ringLastSubmitIndex() const
{
    std::lock_guard<std::mutex> lock(m_ringQueueMutex);
    return m_ringSubmitIndex;
}

// =====================================================================
// Slot：子进程状态
// =====================================================================
void ImagingController::onSvcStarted()
{
    if (sender()!=m_svcProcess || m_stopping || !m_svcResourcesActive) return;
    emit svcStatus(QString("ImagingSvc 进程已启动, PID=%1")
                       .arg(m_svcProcess ? m_svcProcess->processId() : 0), 0, /*diagnosticOnly=*/true);
}

void ImagingController::onSvcFinished(int exitCode, QProcess::ExitStatus status)
{
    if (sender()!=m_svcProcess || !m_svcResourcesActive) return;
    const auto lifecycle=m_svcLifecycleToken;
    m_running = false;
    closeRingAdmission();
    if (m_ringMode) emit ringInputFailed();
    if (!m_suppressSvcCrashError && !m_stopping)
        emit svcError(QStringLiteral("ImagingSvc 意外退出（%1，代码 %2），请重新开启成像")
            .arg(status==QProcess::CrashExit ? "crash" : "normal").arg(exitCode));
    if (lifecycle==m_svcLifecycleToken) finishStopSvc();
}

void ImagingController::onSvcErrorOccurred(QProcess::ProcessError error)
{
    if (sender()!=m_svcProcess || !m_svcResourcesActive || m_stopping) return;
    const auto lifecycle=m_svcLifecycleToken;
    m_running = false;
    closeRingAdmission();
    if (m_ringMode) emit ringInputFailed();
    if (!m_suppressSvcCrashError)
        emit svcError(QString("ImagingSvc process error: %1").arg(error));
    if (lifecycle!=m_svcLifecycleToken) return;
    if (error == QProcess::FailedToStart) finishStopSvc();
    else stopSvc();
}

// =====================================================================
// ZMQ 消息轮询
// =====================================================================
void ImagingController::pollControlMessages()
{
    const auto lifecycle = m_svcLifecycleToken;
    if (m_ringAdmission.load()) ensureRingWorkerStarted();
    pumpRingInput();
    if (lifecycle!=m_svcLifecycleToken) return;
    try {
        while (lifecycle == m_svcLifecycleToken) {
            zmq::message_t msg;
            {
                std::lock_guard<std::mutex> lk(m_zmqMutex);
                if (!m_zmqSocket || !m_zmqSocket->recv(msg, zmq::recv_flags::dontwait)) break;
            }
            // UI status slots can read the assembler while its worker is
            // submitting a block. Never invoke them with the socket locked.
            QByteArray data(static_cast<const char *>(msg.data()),
                            static_cast<int>(msg.size()));
            QJsonDocument doc = QJsonDocument::fromJson(data);
            if (doc.isObject()) processMessage(doc.object());
        }
    } catch (const zmq::error_t &e) {
        if (e.num() != EAGAIN) {
            qWarning() << "ImagingController ZMQ recv error:" << e.what();
        }
    }
}

// =====================================================================
// 信令处理
// =====================================================================
void ImagingController::failFbp(const QString& reason)
{
    if (m_stopping || !m_svcResourcesActive) return;
    const auto lifecycle=m_svcLifecycleToken;
    m_running=false;
    m_fbpPreparing=false;
    m_fbpHandshake.clear();
    closeRingAdmission();
    emit ringInputFailed();
    emit svcError(reason);
    if (lifecycle==m_svcLifecycleToken) stopSvc();
}

void ImagingController::processMessage(const QJsonObject &msg)
{
    QString cmd = msg["cmd"].toString();

    if (cmd=="ring_fbp_configured" || cmd=="ring_fbp_started") {
        const auto token=msg.value("token").toString().toULongLong();
        const auto mapping=msg.value("mapping_epoch").toString().toULongLong();
        if (!m_fbpPreparing || !m_svcResourcesActive || m_stopping ||
            !m_svcProcess || m_svcProcess->state()!=QProcess::Running) return;
        if (cmd=="ring_fbp_configured") {
            if (!m_fbpHandshake.configure(token,mapping)) return;
            if (!sendCommand({{"cmd","start"},{"token",QString::number(token)},
                              {"mapping_epoch",QString::number(mapping)}})) {
                failFbp(QStringLiteral("FBP 启动命令发送失败"));
                return;
            }
            const auto lifecycle=m_svcLifecycleToken;
            QTimer::singleShot(5000,this,[this,lifecycle,token,mapping] {
                if (lifecycle==m_svcLifecycleToken && m_fbpHandshake.matches(token,mapping) &&
                    m_fbpHandshake.stage==RingFbpHandshake::Stage::Starting)
                    failFbp(QStringLiteral("FBP 启动未获服务确认，请重试"));
            });
            return;
        }
#ifdef RING_INPUT_TEST_SEAM
        // A synthetic START sent before configure is itself stale and must
        // not consume the one-shot loss of the child's genuine START ACK.
        if (m_testDropStartAck && m_fbpHandshake.stage==RingFbpHandshake::Stage::Starting &&
            m_fbpHandshake.matches(token,mapping)) {
            m_testDropStartAck=false;
            m_testDroppedStartAck=true;
            return;
        }
#endif
        if (!m_fbpHandshake.started(token,mapping)) return;
        m_fbpPreparing=false;
        m_running=true;
        m_ringAdmission.store(true);
        emit svcStatus(QStringLiteral("FBP 走时表和精确核准备完成"),0);
        if (m_fbpHandshake.matches(token,mapping) && !m_stopping) emit svcReady();
    } else if (cmd == "ring_reconstruction_progress") {
        const auto round = ring_round_identity::parse(msg);
        std::uint64_t epoch = 0;
        if (round.valid && m_ringAdmission.load() &&
            ring_round_identity::parseDecimalUint64(msg.value("input_epoch"), epoch) &&
            epoch != 0 && epoch == m_ringActiveEpoch &&
            msg.value("coverage_verified").isBool() && msg.value("source_ended").isBool()) {
#ifdef MAINWINDOW_START_TEST_SEAM
            // The terminal SHM lane is independent of ordinary preview delivery.
            if (msg.value("snapshot_ready").toBool() && msg.value("input_end").toBool())
                m_testLastRingAlgorithm = msg.value("recon_algorithm").toString();
#endif
            // A legacy service can report successful input counts but cannot
            // attest to per-stream drainage. Do not upgrade such FBP receipts.
            const bool settled = !m_fbpSettings.enabled ||
                (msg.value("fbp_received").toInt() > 0 && msg.value("rows_per_stream").toInt() > 0 &&
                 msg.value("pending_rows").toInt(-1) == 0 && msg.value("prefix_triggers").toInt(-1) == 0 &&
                 msg.value("input_end").toBool() && msg.value("snapshot_ready").toBool() &&
                 msg.value("order_verified").toBool() && !msg.value("order_fault").toBool(true));
            emit ringReconstructionProgress(round.identity.measurementSession, round.identity.roundGeneration,
                msg.value("accumulated").toInt(-1), msg.value("expected").toInt(-1),
                msg.value("triggers_per_block").toInt(-1), settled && msg.value("coverage_verified").toBool(),
                msg.value("source_ended").toBool(), msg);
        }
    } else if (cmd == "ring_shm_observation") {
        const auto kind = msg.value(QStringLiteral("kind")).toString();
        const bool terminalDeliveryFailed = kind == QStringLiteral("terminal_delivery_failed");
        std::uint64_t rejectedEpoch = 0;
        const bool terminalRejected = kind == QStringLiteral("capacity_rejected") &&
            msg.value(QStringLiteral("source_terminal")).toBool() &&
            msg.value(QStringLiteral("rejection_applied")).toBool() &&
            ring_round_identity::parseDecimalUint64(msg.value(QStringLiteral("input_epoch")), rejectedEpoch) &&
            rejectedEpoch != 0 && rejectedEpoch == m_ringActiveEpoch && m_ringAdmission.load();
        if (terminalDeliveryFailed || terminalRejected || kind == QStringLiteral("round_block_count_mismatch")) {
            const auto round = ring_round_identity::parse(msg);
            if (round.valid) {
                QString reason = QStringLiteral("coverage_incomplete");
                if (terminalDeliveryFailed)
                    reason = msg.value(QStringLiteral("reason")).toString(QStringLiteral("terminal_delivery_failed"));
                if (terminalRejected)
                    reason = QStringLiteral("terminal_input_rejected");
                emit ringTerminalUnavailable(round.identity.measurementSession, round.identity.roundGeneration,
                    msg.value(QStringLiteral("submit_index")).toString().toULongLong(), reason);
            }
        }
        emit svcStatus(QStringLiteral("[RingSHMObs] ")
                           + QString::fromUtf8(QJsonDocument(msg).toJson(QJsonDocument::Compact)), 0, /*diagnosticOnly=*/true);
    } else if (cmd == "ring_snapshot_ready") {
        processRingMessage(msg);
    } else if (cmd == "frame_ready") {
        int seq      = msg["seq"].toInt();
        int frameSize = m_scanParams.nx * m_scanParams.ny;

        m_sharedMemory->lock();
        auto *h  = static_cast<ImagingShmHeader *>(m_sharedMemory->data());
        int ps   = m_generalParams.physicalChannels * m_generalParams.depth;
        auto *fb = reinterpret_cast<float *>(
            reinterpret_cast<uint8_t *>(h + 1) + static_cast<size_t>(ps) * sizeof(float));

        QVector<float> frameData(frameSize);
        std::memcpy(frameData.data(), fb,
                    static_cast<size_t>(frameSize) * sizeof(float));
        h->frame_ready = 0;
        m_sharedMemory->unlock();

        {
            QMutexLocker l(&m_frameMutex);
            m_latestFrame = frameData;
        }

        emit imageReady(frameDataToImage(frameData, m_scanParams.nx, m_scanParams.ny), seq);

    } else if (cmd == "error") {
        if (m_fbpHandshake.stage!=RingFbpHandshake::Stage::Off) {
            const auto token=msg.value("token").toString().toULongLong();
            const auto epoch=msg.value("mapping_epoch").toString().toULongLong();
            if (!m_fbpHandshake.matches(token,epoch)) return;
            if (msg.value("fatal").toBool() || m_fbpPreparing) failFbp(msg["msg"].toString());
            else emit svcStatus(msg["msg"].toString(),0);
        } else if (!m_stopping) emit svcError(msg["msg"].toString());

    } else if (cmd == "status") {
        emit svcStatus("running", static_cast<float>(msg["fps"].toDouble()));
    }
}

// =====================================================================
// ZMQ 发送命令
// =====================================================================
bool ImagingController::sendCommand(const QJsonObject &cmd)
{
    if (!m_zmqSocket) return false;
    std::lock_guard<std::mutex> lk(m_zmqMutex);

    QJsonDocument doc(cmd);
    QByteArray data = doc.toJson(QJsonDocument::Compact);

    zmq::message_t zmsg(static_cast<size_t>(data.size()));
    std::memcpy(zmsg.data(), data.constData(), static_cast<size_t>(data.size()));

    try {
        const auto result = m_zmqSocket->send(zmsg, zmq::send_flags::dontwait);
        return result.has_value();
    } catch (const zmq::error_t &) {
        // 非阻塞发送失败时返回 false；submit_index 仍保留为一个安全 gap。
    }
    return false;
}

// =====================================================================
// 下发配置 + 启动命令
// =====================================================================
void ImagingController::sendConfigureAndStart()
{
    if (!m_zmqSocket) return;

    m_running = !m_fbpPreparing.load();
    if (!m_ringMode) emit svcReady();

    // ══ 环形扫描并行分支：下发完整可配置参数 ══
    if (m_ringMode) {
        QJsonObject ring;
        ring["sampDepth"]       = m_ringConfig.sampDepth;
        ring["reconDepth"]      = m_ringConfig.reconDepth;
        ring["alinesPerFrame"]  = m_ringConfig.alinesPerFrame;
        ring["alinesPerBlock"]  = m_ringConfig.alinesPerBlock;
        ring["shiftWL2"]        = m_ringConfig.shiftWL2;
        ring["daqHz"]           = m_ringConfig.daqHz;
        ring["radius"]          = m_ringConfig.radius;
        ring["multiRadius"]     = m_ringConfig.multiRadius;
        ring["spliceMode"]      = m_ringConfig.spliceMode;
        ring["spliceBlendDeg"]  = m_ringConfig.spliceBlendDeg;
        QJsonArray radiusCh;
        for (int i = 0; i < 8; ++i)
            radiusCh.append(m_ringConfig.radiusPerChannel[i]);
        ring["radiusPerChannel"] = radiusCh;
        QJsonArray speeds;
        for (int i = 0; i < m_ringConfig.soundSpeedsCount && i < 8; ++i)
            speeds.append(m_ringConfig.soundSpeeds[i]);
        ring["soundSpeeds"]     = speeds;
        QJsonArray radii;
        for (int i = 0; i < m_ringConfig.soundSpeedRadiiCount && i < 8; ++i)
            radii.append(m_ringConfig.soundSpeedRadii[i]);
        ring["soundSpeedRadii"] = radii;
        ring["soundSpeedRadiiCount"] = m_ringConfig.soundSpeedRadiiCount;
        ring["fov"]             = m_ringConfig.fov;
        ring["gridSize"]        = m_ringConfig.gridSize;
        ring["fovDeg"]          = m_ringConfig.fovDeg;
        ring["fovTheta0Deg"]    = m_ringConfig.fovTheta0Deg;
        ring["interpolation"]   = m_ringConfig.interpolation;
        ring["dbrSigRemove"]    = m_ringConfig.dbrSigRemove;
        ring["maskLength"]      = m_ringConfig.maskLength;
        ring["delayCut"]        = m_ringConfig.delayCut;
        ring["singalImpair"]    = m_ringConfig.singalImpair;
        QJsonArray imv;
        imv.append(m_ringConfig.imValue[0]);
        imv.append(m_ringConfig.imValue[1]);
        ring["imValue"]         = imv;
        QJsonArray sd;
        sd.append(m_ringConfig.sysDelay[0]);
        sd.append(m_ringConfig.sysDelay[1]);
        ring["sysDelay"]        = sd;   // 兼容旧协议：通道1值
        QJsonArray sdCh;
        for (int c = 0; c < 8; ++c) {
            QJsonArray pair;
            pair.append(m_ringSysDelayCh[c][0]);
            pair.append(m_ringSysDelayCh[c][1]);
            sdCh.append(pair);
        }
        ring["sysDelayPerChannel"] = sdCh;   // [8][2]：每通道双波长延时截断
        QJsonArray chArr;
        for (int i = 0; i < 8; ++i) chArr.append(m_ringConfig.enabledChannels[i]);
        ring["enabledChannels"] = chArr;
        ring["enabledChannelCount"] = m_ringConfig.enabledChannelCount;
        ring["alinesPerChannelPerBlock"] = m_ringConfig.alinesPerChannelPerBlock;
        ring["alinesPerChannelPerFrame"] = m_ringConfig.alinesPerChannelPerFrame;
        ring["sectorStartDeg"] = m_ringConfig.sectorStartDeg;
        ring["sectorCcw"] = m_ringConfig.sectorCcw;
        ring["triggerWlOdd"] = m_ringConfig.triggerWlOdd;
        ring["timeoutResetSec"] = m_ringConfig.timeoutResetSec;
        ring["timevarLowpass"] = ring_timevar::toJson(m_ringTimevarConfig);
        ring["exactFbp"] = ring_fbp_settings::toJson(m_fbpSettings);
        ring["fbpCalibration"] = m_fbpCalibration;
        ring["fbpPrepareToken"]=m_fbpSettings.enabled ? QString::number(m_fbpPrepareToken) : QString{};
        ring["fbpMappingEpoch"]=QString::number(m_ringActiveEpoch);

                QJsonObject params;
        params["imagingMode"] = "ring";
        params["ringInputProtocolVersion"] = 3;
        params["ring"] = ring;
        const bool sent=sendCommand({{"cmd", "configure"}, {"params", params}});
        if (!sent) { emit svcError(QStringLiteral("环形成像配置发送失败")); stopSvc(); return; }
        if(m_fbpSettings.enabled){
            emit svcStatus(QStringLiteral("正在准备 FBP 走时表和精确核"),0);
            const auto token=m_fbpPrepareToken;
            QTimer::singleShot(120000,this,[this,token]{if(m_fbpPreparing&&token==m_fbpPrepareToken){
                failFbp(QStringLiteral("FBP 配置预热超时"));}});
            return;
        }
        QThread::msleep(10);
        if (!sendCommand({{"cmd", "start"}})) {
            emit svcError(QStringLiteral("环形成像启动命令发送失败")); stopSvc(); return;
        }
        m_ringAdmission.store(true);
        emit svcReady();
        return;
    }

    // ══ 声速参数发送前保护 ════════════════════════════════════════
    if (m_reconParams.sos1_mps <= 0) m_reconParams.sos1_mps = 1500.0f;
    if (m_reconParams.sos2_mps <= 0) m_reconParams.sos2_mps = m_reconParams.sos1_mps;

    // 通用参数
    QJsonObject g;
    g["daq_hz"]         = static_cast<double>(m_generalParams.daq_hz);
    g["depth"]          = m_generalParams.depth;
    g["channelNum"]     = m_generalParams.channelNum;
    g["cardNum"]        = m_generalParams.cardNum;
    g["physicalChannels"] = m_generalParams.physicalChannels;
    g["isMultiFiber"]   = m_generalParams.isMultiFiber;

    // 扫描参数
    QJsonObject s;
    s["stepsize_um"]  = static_cast<double>(m_scanParams.stepsize_um);
    s["move_aline"]   = m_scanParams.move_aline;
    s["channel_aline"] = m_scanParams.channel_aline;
    s["nx"]           = m_scanParams.nx;
    s["ny"]           = m_scanParams.ny;
    s["dx_um"]        = static_cast<double>(m_scanParams.dx_um);
    s["dy_um"]        = static_cast<double>(m_scanParams.dy_um);
    s["x0_m"]         = static_cast<double>(m_scanParams.x0_m);
    s["y0_m"]         = static_cast<double>(m_scanParams.y0_m);

    // 重建参数
    QJsonObject r;
    r["delay"]              = m_reconParams.delay;
    r["sos1_mps"]           = static_cast<double>(m_reconParams.sos1_mps);
    r["sos2_mps"]           = static_cast<double>(m_reconParams.sos2_mps);
    r["mediumLinePos_m"]    = static_cast<double>(m_reconParams.mediumLinePos_m);
    r["isDualSoS"]          = m_reconParams.isDualSoS;
    r["filterType"]         = m_reconParams.filterType;
    r["filterFreqLow_Hz"]   = static_cast<double>(m_reconParams.filterFreqLow_Hz);
    r["filterFreqHigh_Hz"]  = static_cast<double>(m_reconParams.filterFreqHigh_Hz);
    r["threshold"]          = static_cast<double>(m_reconParams.threshold);
    r["dynRange_db"]        = static_cast<double>(m_reconParams.dynRange_db);
    r["outputType"]         = m_reconParams.outputType;
    r["isReadFiberPosition"] = m_reconParams.isReadFiberPosition;
    r["delayTimePoint"]     = m_reconParams.delayTimePoint;
    r["s1Period"]           = m_reconParams.s1Period;
    r["isCutoffLoc"]        = m_reconParams.isCutoffLoc;
    r["cutoffLoc"]          = m_reconParams.cutoffLoc;
    r["isCenterAlign"]      = m_reconParams.isCenterAlign;

    // 配准数据（QVector<int> → QJsonArray）
    QJsonArray xArr, yArr, caliArr, fiberArr;
    for (int v : m_reconParams.xPeizhun)       xArr.append(v);
    for (int v : m_reconParams.yPeizhun)       yArr.append(v);
    for (int v : m_reconParams.caliCardDelay)   caliArr.append(v);
    for (int v : m_reconParams.caliFiberDelay)  fiberArr.append(v);
    r["xPeizhun"]       = xArr;
    r["yPeizhun"]       = yArr;
    r["caliCardDelay"]  = caliArr;
    r["caliFiberDelay"] = fiberArr;

    QJsonObject params;
    params["general"] = g;
    params["scan"]    = s;
    params["recon"]   = r;

    sendCommand({{"cmd", "configure"}, {"params", params}});
    QThread::msleep(10);
    sendCommand({{"cmd", "start"}});
}

// =====================================================================
// 共享内存创建
// =====================================================================
void ImagingController::setupSharedMemory(int pulseSize, int frameSize)
{
    if (m_sharedMemory) {
        m_sharedMemory->detach();
        delete m_sharedMemory;
    }

    m_sharedMemory = new QSharedMemory("MC_410T_ImagingShm", this);

    // 若已存在则尝试 attach，否则 create
    if (!m_sharedMemory->create(imagingShmTotalSize(pulseSize, frameSize))) {
        if (m_sharedMemory->error() == QSharedMemory::AlreadyExists) {
            m_sharedMemory->attach();
        }
        return;
    }

    // 初始化 header
    m_sharedMemory->lock();
    std::memset(m_sharedMemory->data(), 0,
                imagingShmTotalSize(pulseSize, frameSize));
    auto *h = static_cast<ImagingShmHeader *>(m_sharedMemory->data());
    h->magic       = 0x494D4147;  // "IMAG"
    h->version     = 1;
    h->pulse_size  = static_cast<uint32_t>(pulseSize);
    h->frame_size  = static_cast<uint32_t>(frameSize);
    h->nx          = static_cast<uint16_t>(m_scanParams.nx);
    h->ny          = static_cast<uint16_t>(m_scanParams.ny);
    m_sharedMemory->unlock();
}

// =====================================================================
// 帧数据 → QImage 转换（MATLAB gray 灰度映射：黑→白线性）
// =====================================================================
QImage ImagingController::frameDataToImage(const QVector<float> &data,
                                            int nx, int ny) const
{
    if (data.size() < nx * ny) return QImage();

    // 找极值
    float minV = 1e30f, maxV = -1e30f;
    for (int i = 0; i < nx * ny; ++i) {
        float v = data[i];
        if (v < minV) minV = v;
        if (v > maxV) maxV = v;
    }

    float range = maxV - minV;
    if (range < 1e-6f) range = 1.0f;

    QImage img(nx, ny, QImage::Format_Grayscale8);

    for (int y = 0; y < ny; ++y) {
        uchar *line = img.scanLine(ny - 1 - y);   // 垂直翻转，与原逐像素行为一致
        for (int x = 0; x < nx; ++x) {
            float t = (data[y * nx + x] - minV) / range;
            t = qBound(0.0f, t, 1.0f);
            line[x] = static_cast<uchar>(t * 255.0f);
        }
    }

    return img;
}
