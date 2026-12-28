#ifndef MAINWINDOW_H
#define MAINWINDOW_H
#include "TimeoutPresentation.h"
#include "RingPngWriter.h"
#include "RingVideoConfig.h"
#include "RingVideoRecorder.h"

#include <QMainWindow>
#include <QPointer>
#include <QTimer>
#include <QVector>
#include <QSettings>
#include <QStringView>
#include <QTabBar>
#include <QDialog>
#include <QJsonObject>
#include <QImage>
#include <QPushButton>
#include <QCheckBox>
#include <QComboBox>
#include <QShowEvent>
#include <QResizeEvent>
#include <deque>
#include <atomic>
#include <mutex>
#include <condition_variable>
#include <thread>
#include <cmath>
#include <memory>
#include <map>
#include <array>
#include <QThread>
#include <QThreadPool>
#include "qcustomplot.h"
#include "DataTypes.h"
#include "CardStatusFormatting.h"
#include "AcqConfig.h"
#include "FrontendFilter.h"
#include <optional>
#include "Constants.h"
#include "ImagingParams.h"
#include "MotorScanLinkage.h"
#include "FpgaControl/FpgaAcqObservation.h"
#include "RingRoundUiState.h"
#include "RingRoundDirection.h"
#include "RingRoundPresentation.h"
#include "PaimageAcquisition/AutoSaveRoundCoordinator.h"

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

namespace Ui {
class MainWindow;
}

class NetworkController;
namespace paimage { struct PhysicalRoundEvent; }
class ImagingController;
class RingConfigDialog;
class RingVideoRecorder;
class QDeadlineTimer;
class ImagingDisplayWindow;
class RingBlockAssembler;
class ImagingBypass;
enum class ImagingSubmitResult : std::uint8_t;

// 命令行开关：--target-ips <ip,ip,...> 指定固定目标采集卡 IP 列表
// （真机固定 IP 与同机 UDP 联调均可用；省略时自动执行网段扫描）
extern QStringList g_targetIPs;

// 显示类型下拉索引（顺序与 cmbDisplayType 完全一致）
enum DisplayModeIndex {
    DM_PHASE = 0,   // 差分相位
    DM_FREQ  = 1,   // 瞬时频率
    DM_LINEAR = 2,  // 线性扫描
    DM_RING  = 3    // 环形扫描
};

class MainWindow : public QMainWindow
{
    Q_OBJECT

public:
    explicit MainWindow(QWidget *parent = nullptr);
    ~MainWindow();
    static QString formatWindowTitle(QStringView gitSha, bool trackedDirty = false);

    // 逐卡状态栏的稳定文本/tooltip 格式，UI 与无窗口单元测试共用。
    // 本轮完整数按物理卡取；全局可见/过滤与它来自同一轮的快照。
    static QString formatCardStatusText(int cardNumber,
                                        const CardStats::Snapshot& stats,
                                        const CardStatusFormatting::RoundDisplay& round);
    static QString formatCardStatusTooltip(const CardStats::Snapshot& stats,
                                           const CardStatusFormatting::RoundDisplay& round);

protected:
    bool nativeEvent(const QByteArray &, void *, qintptr *) override;
    bool eventFilter(QObject *, QEvent *) override;
    void closeEvent(QCloseEvent *event) override;
    void showEvent(QShowEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;
    void changeEvent(QEvent *event) override;

private slots:
    void onStartListenClicked();
    void onStartMeasureClicked();
    bool onConfigParamsClicked(bool fromStartMeasure = false);
    void onExportDiagnosticClicked();
    void onSelectDirClicked();
    void onToggleSaveClicked();
    void onAutoSaveToggled(bool checked);   // 自动保存勾选切换（环形：触发开始/圈末或超时重置停止）
    void initAutoSaveSavers();              // 方案B：在当前控制器上（重）建自动保存（用户勾选时）
    void onEnableDisplayToggled(bool checked);
    void onRealtimeImagingToggled(bool checked);
    void onDisplayTypeChanged(int index);
    void onImagingModeChanged(int index);
    void onRefreshRateChanged(int value);
    void onTileViewToggled(bool checked);
    void onUpdateStatistics();
    void onDisplayRefresh();          // 30fps pull 模式
    void onGroupTabChanged(int groupIndex);
    void onImagingConfigClicked();
    void onImagingStarted();
    void onImagingStopped();
    void onImagingImageReady(const QImage &image, int seq);
    void onImagingError(const QString &error);
    void setImagingParamControlsEnabled(bool enable); // 实时成像期间锁定成像参数/采集控制，svcStopped 后恢复
    void onDiagnosticStatusTick();
    // 电机参数联动（LabVIEW → 本程序）：MotorScanLinkageMonitor 检测到参数文件
    // 有效变化后由此消费（方向 → 环形参数对话框；步数 → 换算单圈总A-line数）。
    void onMotorScanLinkageParams(const motor_scan_linkage::Params &params);

private:
    class FpgaControlWorkspace *m_fpga = nullptr;
    class QSplitter *m_rightSplitter = nullptr;
    class QToolButton *m_sideToggle = nullptr;
    int m_sideWidth = 520;
    void syncFpgaSidePanelTogglePlacement();
    void showParameterEditor(QDialog *);
    QDialog *m_editor = nullptr;
    FpgaRunRecord m_fpgaRun;
    // UI-owned. Only the event generations cross the acquisition thread boundary.
    struct AutoReturn {
        quint64 connection = 0, operation = 0, stopOperation = 0;
        quint32 run = 0, plannedDaq = 0, reverseRun = 0;
        bool finite = false, pending = false, countBoundary = false;
        paimage::RoundIdentity round{};
        std::chrono::steady_clock::time_point boundaryAt{};
    } m_autoReturn;
    std::atomic<quint64> m_returnEpoch{0}, m_toggleEpoch{0};
    void queueAutoReturnEvent(NetworkController *, const paimage::PhysicalRoundEvent &);
    void advanceAutoReturn(const paf8::ControllerSnapshot &, quint64 session);
    void cancelAutoReturn(QString reason);
    void logAutoReturn(QString message);
    bool m_fpgaClosePending = false;
    QLabel *m_lblFpgaWarmupStatus = nullptr;
    QElapsedTimer m_warmupThrottle;
    QString m_observationTooltip;
    void showRateWarning(double threshold);
    void pollFpga();
    void finishObservation(bool final);
    void updateWarmup(const paf8::ControllerSnapshot &s);
    QJsonObject fpgaDiagnostic() const;
    std::pair<quint64,quint64> acquisitionSample() const;
    int m_directionMode = 3;
    bool m_directionInverted = false;
    QString m_directionStatus;
    using Geometry = std::tuple<int,bool,int,double>;
    std::optional<Geometry> m_geometry, m_pendingGeometry, m_rollbackGeometry;
    std::optional<Geometry> m_previousPending;
    void submitDirection(bool motor, bool clockwise, bool starting);
    void applyPendingGeometry();
    void resolveStart();
#ifdef MAINWINDOW_START_TEST_SEAM
    friend class MainWindowStartIntegrationTest;
    inline static std::shared_ptr<paf8::SimulatedPaf8Firmware> testFirmware;
    inline static std::optional<std::pair<quint64,quint64>> testSample;
    int m_testAssemblerConfigs = 0;
    int m_testFeedStarts = 0;
    std::atomic_bool m_testPauseInputTail{false}, m_testInputTailPaused{false};
    bool m_testHoldRingTerminal = false;
    std::function<void()> m_testReleaseRingTerminal;
#endif
    using AutoSaveCommit = paimage::AutoSaveRoundCoordinator::CommitResult;

    void setupUI();
    void rebuildDynamicUI();          // 根据当前 m_nCards 重建 Tab/图表/统计栏
    void setupPlots();
    void recreatePlots();  // 重新创建所有图表（用于修复OpenGL缓冲区问题）
    void createConnections();
    void updatePlot(int cardId, int channel,
                    const QVector<double> &data,
                    const QVector<double> &frequency = QVector<double>(),
                    const QVector<double> &xAxis = QVector<double>(),
                    bool doReplot = true);
    void updateSpectrumPlot(int cardId, int channel,
                            const QVector<double> &xAxis,
                            const QVector<double> &magnitude,
                            bool doReplot = true);
    void logMessage(const QString &message);
    void logDiagnosticMessage(const QString &message);
    void recordDiagnosticAction(const QString &action,
                                const QJsonObject &fields = QJsonObject());
    void recordAcquisitionSnapshot(const QVector<QString> &targetIPs,
                                   const QString &phase);
    QJsonObject diagnosticAcquisitionSnapshot(const QVector<QString> &targetIPs,
                                              const QString &phase) const;
    void loadSettings();
    void saveSettings();
    void loadStyleSheet();
    void updateGroupDisplay(int groupIndex);
    void syncVisiblePlotsGeometry();
    void setAxisRange(QCustomPlot *plot, bool isXAxis);
    // 坐标轴数字直接编辑（双击轴刻度数字 → 行内编辑 → 等同右键“设置坐标范围”）。
    // isSpectrum：频域幅值谱图使用独立的自适应/保存范围标志组。
    void attachAxisEdit(QCustomPlot *plot, int card, int ch, bool isSpectrum);
    void updateNetworkInfoLabels(); // 根据 m_nCards 刷新网络控制面板标签
    void updateNetworkInfoIndicator(); // 把只读网络信息汇总到感叹号悬停提示
    void saveReconImage(const QImage &image, const QString &tag); // 实时重建图像 PNG 保存
    void applyAutoSaveCommitToUi(const AutoSaveCommit& commit);
    void queueAutoSaveFailure(const AutoSaveCommit& commit, NetworkController *source);
    void updateRingImagingStatus(); // 主面板和弹窗共用实际重建进度
    void setRingImagingStatusText(const QString& status);
    bool imagingConfigLocked() const;
    void syncImagingConfigAccess();
    void refreshRealtimeToggleAccess();
    QJsonObject ringInputChannels() const;
    QString ringInputWarning() const;
    // targetSourceKind: "explicit_target_ips" 或 "config_ack_discovery"
    void startListeningWithIPs(const QVector<QString>& onlineIPs,
                               const QString& targetSourceKind); // 发现/显式目标完成后：创建 controller 并启动监听（主线程）
    // 电机参数联动：构造时按 INI（MotorScanLinkage group）创建监视器并接线。
    void startMotorScanLinkage();

    // UI 对象
    Ui::MainWindow *ui;

    // 注册表持久化的配置（无 UI 接口，通过注册表直接修改）
    int     m_nCards;       // 采集卡数量，注册表键 AcquisitionParams/NCards（默认4；自动识别后更新）
    QString m_localBindIP;  // 控制 socket 本地绑定IP，注册表键 NetworkParams/LocalBindIP
                            // 双口网卡只接一个口时必填（如 "192.168.0.100"），空=INADDR_ANY
    QString m_scanBaseIP;   // 网段扫描起始 IP，注册表键 NetworkParams/ScanBaseIP（默认 192.168.0.2）
    int     m_scanIPCount;  // 网段扫描 IP 数量，注册表键 NetworkParams/ScanIPCount（默认 32，上限 MAX_CARDS）
    QString m_targetIPRangeText; // 自动识别后目标 IP 范围显示文本（如 "192.168.0.2 ~ 192.168.0.5"）

    // 每组显示的卡数（固定4张，但最后一组可能不足4张）
    static constexpr int CARDS_PER_DISPLAY_GROUP = CARDS_PER_BOX; // 4

    // 动态创建的状态栏标签（数量 = 每组卡数，固定4个槽位）
    QLabel *m_lblStats[CARDS_PER_BOX];
    QPointer<QDialog> m_skewWarning;
    quint64 m_skewSession=0;
    std::array<QString,CARDS_PER_BOX> m_statsStyle;
    quint64 m_syncDisplaySession=0;
    void clearSequenceSkew();

    // 分组导航（分组数随 nCards 动态变化）
    QTabBar   *m_groupTabBar;
    QWidget   *m_placeholderPage;
    int        m_currentGroup;
    int        m_numGroups;  // ceil(m_nCards / CARDS_PER_DISPLAY_GROUP)

    // 动态 Tab + 图表（按最大卡数分配，运行时只用前 m_nCards 个）
    QStackedWidget *m_stackedWidgets[MAX_CARDS][2];
    QCustomPlot    *m_plotsPhase    [MAX_CARDS][2];
    QCustomPlot    *m_plotsFrequency[MAX_CARDS][2];
    QCustomPlot    *m_plotsSpectrum [MAX_CARDS][2];
    QLabel         *m_pkpkLabels    [MAX_CARDS][2];
    QWidget        *m_tileContainers[MAX_CARDS][2];

    // 颜色图
    QCustomPlot    *m_colorMapPlot;
    QCPColorMap    *m_colorMap;
    QCPColorScale  *m_colorScale;

    bool     m_isTileView;

    // pk-pk 历史（备用）
    std::deque<double> m_pkpkHistory[MAX_CARDS][2];

    // 核心模块
    NetworkController *m_netController;

    // 定时器
    QTimer *m_statsTimer;
    QTimer *m_diagnosticStatusTimer;
    QTimer *m_displayTimer;   // 30fps pull 定时器

    // 状态标志
    bool m_isListening;
    bool m_isMeasuring;
    bool m_highDataRateWarningShown;
    bool m_listenerStopping = false;
    quint64 m_lastMeasurementFence = 0; // current controller; assigned only on a successful local input fence
    quint64 m_drainingImageSession = 0, m_drainingImageLifecycle = 0; // GUI thread; no new capture ownership
    bool measurementActionsAvailable() const;
    void refreshMeasurementControls();
    void resetRawSaveControls();
    void stopManualSaving();
    void endMeasurementActions(quint64 session, bool releaseRaw);
    void advanceStoppedImaging();
    bool m_scanning = false; // 网段扫描进行中（防止重复触发）

    // CONFIG-ACK 动态发现会话：结果回主线程后按 discoveryId 接纳，取消标志供后台线程退出。
    QString m_activeDiscoveryId;
    std::shared_ptr<std::atomic<bool>> m_discoveryCancel;
    QString m_activeTargetSource;   // 最近一次监听启动的目标来源（诊断快照用）

    // 诊断上下文：每次开始监听生成新的会话标识，随 UI 日志/网络快照传递。
    QString m_diagnosticListenId;
    bool m_diagnosticStatusInitialized = false;
    bool m_diagnosticLastWriteError = false;
    QString m_diagnosticLastWriteErrorText;
    quint64 m_diagnosticLastQueueDropped = 0;
    quint64 m_diagnosticLastCriticalQueueDropped = 0;
    quint64 m_diagnosticLastNoiseDropped = 0;
    quint64 m_diagnosticLastFallbackDropped = 0;
    int m_diagnosticStatusNoticeCount = 0;

    // 存储队列溢出告警跟踪
    uint64_t m_prevSaveDiscards[MAX_CARDS];  // 上次 onUpdateStatistics 时各卡的 saveQueueDiscards 值
    int      m_saveWarnCooldown;             // 剩余静默计时（每个 statsTimer tick 减1，=0时可再告警）

    // 显示控制
    bool m_displayEnabled;
    bool m_autoRescaleAxes;
    bool m_autoRescalePlot[CARDS_PER_DISPLAY_GROUP][2]; // 逐图自适应坐标轴标志（默认true）
    bool m_autoRescaleSpectrum[CARDS_PER_DISPLAY_GROUP][2]; // 频域图逐图自适应坐标轴标志（默认true）
    QCPRange m_savedSpectrumXRange[CARDS_PER_DISPLAY_GROUP][2];
    QCPRange m_savedSpectrumYRange[CARDS_PER_DISPLAY_GROUP][2];
    QCPRange m_savedXRange[CARDS_PER_DISPLAY_GROUP][2]; // 取消自适应时恢复的X范围
    QCPRange m_savedYRange[CARDS_PER_DISPLAY_GROUP][2]; // 取消自适应时恢复的Y范围
    QGroupBox *m_grpImaging;        // 成像控制分组框
    int  m_displayCounter[MAX_CARDS];
    bool m_firstPlot[MAX_CARDS][2];
    int  m_displayInterval;
    bool m_openglInitialized;  // OpenGL是否已初始化

    // 数据格式参数（注册表配置，无 UI 接口；真实采集固定 250MHz=FPGA_ADC_FREQ_HZ）
    int    m_bitsPerChannel    = 32;    // 每通道位宽（16 或 32）
    double m_sampleIntervalNs  = FPGA_ADC_INTERVAL_NS;   // 采样间隔 ns（4.0=250MHz 满速率）
    int    m_logicalTriggersPerRound = AcqConfig::kDefaultLogicalTriggersPerRound;

    // pull 模式计数器（配合 spnRefreshRate 跳帧）
    int m_refreshCounter;
    // 实际显示刷新计数（每次 onDisplayRefresh 通过跳帧门槛后自增，供 rescaleAxes 节流）
    int m_displayTickCount;
    // 单通道切 tab 后强制立即刷新一次新前台通道（不等下一个刷新周期）
    bool m_forceRefreshOnce = false;

    // 加载标志：loadSettings 中禁止 saveSettings 递归覆盖默认值
    bool m_loadingSettings;

    // ══ 成像扩展 ═══════════════════════════════════════════════════
    ImagingController *m_imagingController;

    // 成像参数持久化
    GeneralParams m_imagingGeneralParams;
    ScanParams    m_imagingScanParams;
    ReconParams   m_imagingReconParams;

    // 成像参数配置对话框
    QDialog *m_imagingConfigDialog;

    // 环形扫描控制台（M3）
    RingConfigDialog *m_ringConfigDialog = nullptr;   // 环形扫描参数设定窗口

    // ══ 电机参数联动（LabVIEW → 本程序）══
    // 监视器：定时读参数文件（默认 <exe目录>/motor_scan_params.json，由 LabVIEW
    // 侧桥接写入）。当前仅消费扫描方向。
    MotorScanLinkageMonitor *m_motorScanMonitor = nullptr;
    // 最近一次已下发到对话框的联动值（变化检测：避免每 tick 重复 applyConfig）
    bool m_motorDirectionApplied = false;
    bool m_motorDirectionCcw = true;
    paimage::RingRoundDirection m_ringRoundDirection;
    void bindRingRoundDirection(const paimage::RoundIdentity &round);
    std::uint64_t m_pendingRingDirectionRevision = 0; // UI thread
    paimage::RoundIdentity m_ringDirectionTarget;    // UI thread
    ImagingDisplayWindow *m_imagingDisplayWindow = nullptr;   // 线性扫描实时成像独立弹窗
    RingBlockAssembler *m_ringAssembler = nullptr;   // 阶段B：真实采集组包器
    mutable std::mutex m_ringAssemblerMutex;          // 仅保护成像组包器，不与采集/保存共享
    std::atomic<bool> m_ringAssemblerConfigured{false};
    std::atomic<bool> m_ringSnapshotAdmissionBlocked{false};
    std::atomic<bool> m_ringResetCommandSent{false};
    std::atomic<bool> m_ringInvalidIdentityReported{false};
    uint64_t m_lastRingTimeoutBoundarySession = 0;
    uint64_t m_lastRingTimeoutBoundaryGeneration = 0;
    bool m_restartRingOnSvcStop = false;   // 运行中修改环形参数后，待停止完成时自动重启

    // 独立有界成像旁路。队列持有共享只读触发帧，不复制整卡 A/B 数据。
    std::unique_ptr<ImagingBypass> m_imagingBypass;
    std::atomic<quint32> m_scanImageMask{0};
    std::atomic<bool> m_imagingServiceReady{false};

    // 成像状态
    bool m_imagingEnabled;
    QPushButton *m_btnImagingConfig;
    QComboBox *m_cmbImagingMode;
    QCheckBox *m_chkRealtimeImaging;

    bool               m_useTestImagingData;     // 测试数据模式开关（注册表持久化）
    std::vector<float> m_testImagingData;        // 测试数据全部脉冲
    int                m_testImagingPulseIndex;  // 当前脉冲序号（测试模式）
    bool               m_peizhunLoaded;          // 配准文件是否已加载
    QString            m_peizhunFilePath;        // 配准文件路径（持久化）
    QLabel      *m_lblImagingStatus;   // 成像进度/状态指示
    QTimer      *m_imagingTimer;       // 独立成像馈送定时器（5ms）
    int          m_imagingPulseCount;  // 当前帧已采集脉冲数
    // 物理轮次业务边界的 UI 侧状态：每轮帧/块计数、快照准入 epoch、
    // TimeoutBoundary 立即清零、CountBoundary 保留帧末驱动清零。
    // 取代原 m_ringBlockCounter / m_imagingFrameCount（单一事实来源，可测试）。
    paimage::RingRoundUiState m_roundUi;
    paimage::RoundIdentity m_lastPresentedRingRound;
    quint64 m_lastPresentedRingSubmit = 0;
    paimage::RoundIdentity m_lastTerminalWarning;
    struct PendingTerminalPng {
        paimage::TimeoutPresentation::Target target;
        qint64 expiryNs;
        quint64 revision = 0, submitIndex = 0;
        bool terminalFailed = false;
    };
    // Session tokens are process-wide monotonic across listener lifetimes.
    // The high water mark also remembers a deliberate no-save decision.
    paimage::RoundIdentity m_lastPngBinding, m_lastTerminalSubmitted, m_lastRenderReady;
    quint64 m_lastTerminalSubmittedRevision = 0;
    bool m_preserveTerminalInput = false; // assembler mutex, only during local Timeout reset
    int m_expectedImageBlocks = 0;
    void bindTerminalPngLocked(paimage::RoundIdentity, paimage::TimeoutPresentation::Target);
    std::map<paimage::RoundIdentity, PendingTerminalPng> m_terminalPngTargets;
    paimage::TimeoutPresentation::DeferredPreview m_timeoutPngFallback; // assembler mutex
    bool rejectTerminalPng(paimage::RoundIdentity, quint64 submitIndex, const QString& reason);
    void settlePendingTerminalPngs(const QString& cancellation = {});
    enum class RingPngKind { Terminal, Timeout };
    struct RingPngTask {
        paimage::RoundIdentity round;
        paimage::TimeoutPresentation::Target target;
        quint64 submitIndex;
        RingPngKind kind;
        std::size_t bytes;
        std::atomic_bool cancel{false};

        RingPngTask(paimage::RoundIdentity round, const paimage::TimeoutPresentation::Target& target,
                    quint64 submitIndex, RingPngKind kind, std::size_t bytes)
            : round(round), target(target), submitIndex(submitIndex), kind(kind), bytes(bytes) {}
    };
    void reportRingPng(const paimage::RoundIdentity&, const paimage::TimeoutPresentation::Target&,
                       quint64 submitIndex, const QString& status, const QString& retained = {},
                       RingPngKind kind = RingPngKind::Terminal, const ring_png::Paths& paths = {});
    using PngRender = std::function<ring_png::Pair(const std::atomic_bool*)>;
    void queueTerminalPng(const paimage::RoundIdentity&, const paimage::TimeoutPresentation::Target&,
                          quint64 submitIndex, int sequence, std::size_t frameBytes, PngRender);
    void queueTimeoutPng(paimage::RoundIdentity, paimage::TimeoutPresentation::Job);
    void queueRingPng(std::shared_ptr<RingPngTask>, QString tag, PngRender);
    void finishRingPng(quint64 id, const ring_png::Result&);
    void closePngDelivery();
    void finishNetworkClose();
    void finishImagingClose();
    void finishWindowClose();
    void pollRingVideoClose(QDeadlineTimer deadline);
    QThreadPool m_previewRenderPool;
    QThreadPool m_timeoutPngPool;
    QThreadPool m_terminalRenderPool;
    QThread m_pngControlThread;
    QObject* m_pngControl = nullptr;
    ring_png::Channel* m_terminalPngWriter = nullptr;
    ring_png::Channel* m_timeoutPngWriter = nullptr;
    bool m_pngCloseRequested = false, m_pngCloseComplete = false; // GUI only
    std::mutex m_pngMutex;
    std::map<quint64, std::shared_ptr<RingPngTask>> m_pngTasks;
    quint64 m_nextPngId = 0;
    bool m_timeoutPngBusy = false, m_pngAdmissionClosed = false;
    unsigned m_terminalPngJobs = 0;
    std::size_t m_terminalPngBytes = 0;
    QElapsedTimer m_scanDrainTimer;
    bool m_closing = false, m_closeNetworkDone = false, m_closeImagingDone = false, m_closeReady = false;
    std::shared_ptr<std::atomic_bool> m_terminalPreviewLease{std::make_shared<std::atomic_bool>(false)};
    quint64 m_firstRingMeasurementSession = 0;
    void prepareRingMeasurement(quint64 session);
    std::atomic<bool> m_measurementRingImagingAvailable{true};
    AcquisitionRoundPlan m_acquisitionRoundPlan;
    std::atomic_uint64_t m_ringImagingTriggerLimit{0};
    frontend_filter::Config m_ringImageFrontend;              // GUI thread
    quint64 m_imageRevisionSerial = 0, m_preparedImageRevision = 0; // GUI thread
    quint64 m_ringInputRevision = 0, m_assemblerMeasurementSession = 0; // assembler lock
    int m_ringInputSamples = 0;                               // assembler lock
    paimage::RoundIdentity m_ringReadyFromRound; // guarded by m_ringAssemblerMutex
    quint64 m_ringAdmissionSession = 0;        // guarded by m_ringAssemblerMutex
    bool m_ringSkippedForReadiness = false;    // guarded by m_ringAssemblerMutex
    paimage::TimeoutPresentation m_timeoutPresentation;
    void syncTimeoutPngSettings();
    // Count/timeout presentation transitions are retained by old physical
    // round identity until the matching final snapshot arrives.
    paimage::RingRoundPresentationState m_ringPresentation;
    paimage::AutoSavePresentationState m_autoSavePresentation;
    QCPRange     m_freqColorRange;     // 频率颜色图保存的色条范围
    QCPRange     m_pixelColorRange;    // 像素图保存的色条范围
    bool         m_settingColorRange = false; // 程序设置色条范围时的互斥标记
    bool         m_freqColorInited;    // 频率颜色图是否已执行首帧自适应
    bool         m_pixelColorInited;   // 像素图是否已执行首帧自适应
    uint16_t     m_lastFeedSeq[MAX_CARDS]; // 各卡上次馈送的触发序号，用于去重
    void feedImagingPulse();           // 单次成像馈送
    void startRingFeedWorker();        // 环形模式：独立工作线程消费触发队列→组包器
    void stopRingFeedWorker();
    ImagingSubmitResult ringFeedSink(const TriggerGroupConstPtr& frame, bool fromListener = false,
                                     NetworkController* source = nullptr);
    bool matchesRingAdmission(const TriggerGroup& frame) const; // m_ringAssemblerMutex held
    bool prepareRingImaging(QString& error);
    void freezeMeasurementConfig(bool frozen);
    bool m_measurementConfigFrozen = false;
    void configureRingAssembler();     // 按控制器环形配置初始化组包器
    void ensureRingConfigDialog();     // 惰性创建环形参数窗口并接通物理轮次策略转发
    // 显示窗口几何/掩膜注入（显示层任务）：窗口创建时与每次 applyConfig 后，
    // 从 ringConfig().fov + ringDisplayNx() 计算 spacing=fov/(nx−1) 下发
    // setGridGeometry，并注入缓存的显示掩膜参数。
    void pushRingDisplayGridGeometry();
    bool loadTestImagingData();        // 加载测试数据bin文件

    // 实时重建图像保存（随数据保存开关联动）
    bool    m_reconSaveEnabled = false;
    QString m_reconSaveDir;
    QString m_reconSaveSuffix;
    void submitRingVideoFrame(paimage::RoundIdentity round, const QImage& image532,
                              const QImage& image1064, bool roundComplete);
    void finalizeRingVideo(const QString& reason);
    void suspendRingVideoInput();
    RingVideoConfig m_ringVideoConfig;
    std::shared_ptr<RingVideoRecorder::SourceEdges> m_videoEdges;
    QLabel* m_videoStatus=nullptr;
    paimage::RoundIdentity m_videoPartial, m_videoWaitThrough, m_videoMissed;
    quint64 m_videoEpoch=0;
    void updateVideoStatus();
    void markVideoCutIn();
    std::unique_ptr<RingVideoRecorder> m_ringVideoRecorder;
    paimage::RoundIdentity m_ringVideoDirectoryRound;
    quint64 m_ringVideoDirectoryRequest = 0;
    QString m_ringVideoDirectory;
    bool m_ringVideoClosePending = false;

    // 显示掩膜缓存（工作一）：对话框 displayMaskChanged 信号的最新值；显示窗口
    // 未创建时缓存、创建后注入。仅显示层，不进 RingReconCudaConfig/JSON/ImagingSvc。
    bool   m_displayMaskEnabled = false;
    double m_displayMaskRadiusMm = 6.57;
    // 已下发 setGridGeometry 的 (nx, fovMm)（几何守卫：任一变化才重新下发，
    // 覆盖运行中自动重启等绕过对话框信号路径的 nx/fov 变更）
    int    m_displayGridNx = 0;
    double m_displayGridFovMm = 0.0;

    // 自动保存（环形）：勾选后随采集触发开始、随圈末/超时重置停止；
    // 会话数据存于 输入路径上一级 下的三位数编号文件夹（001、002…）
    bool m_autoSaveEnabled = false;
};

#endif // MAINWINDOW_H
