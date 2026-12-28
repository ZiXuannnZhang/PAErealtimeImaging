#include "PaimageAcquisition/SettingsPath.h"
#include "PaimageAcquisition/BuildIdentity.h"
#include "MainWindow.h"
#include "CapsuleSwitchStyle.h"
#include <utility>
#include "FpgaControl/FpgaControlWorkspace.h"
#include <windows.h>
#include <dbt.h>
#include <QSplitter>
#include <QToolButton>
#include <QScreen>
#include <QPainter>
#include "ui_MainWindow.h"
#include "NetworkController.h"
#include "ImagingController.h"
#include "RingConfigDialog.h"
#include "RingVideoRecorder.h"
#include "RoundPolicySettings.h"
#include "ImagingDisplayWindow.h"
#include "RingBlockAssembler.h"
#include "RingRoundPresentation.h"
#include "ImagingBypass.h"
#include "DiagnosticRecorder.h"
#include "DiagnosticExportDialog.h"
#include "Constants.h"
#include "AcqConfig.h"
#include "ChannelNaming.h"
#include "StartupPolicy.h"
#include "PaimageAcquisition/CardDiscovery.h"
#include "PaimageAcquisition/AutoSaveRoundCoordinator.h"
#include <QFileDialog>
#include <QFileInfo>
#include <QMenu>
#include <QApplication>
#include <QDir>
#include <QDateTime>
#include <QDeadlineTimer>
#include <QMessageBox>
#include <QStatusBar>
#include <QDialog>
#include <QGridLayout>
#include <QVBoxLayout>
#include <QFormLayout>
#include <QDialogButtonBox>
#include <QLineEdit>
#include <QLabel>
#include <QTimer>
#include <QProgressDialog>
#include <QCloseEvent>
#include <QDesktopServices>
#include <QFutureWatcher>
#include <QJsonArray>
#include <QJsonDocument>
#include <QUrl>
#include <QUuid>
#include <QApplication>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QTextDocument>
#include <mutex>
#include <condition_variable>
#include <deque>
#ifdef _WIN32
#include <windows.h>
#endif
#include <QComboBox>
#include <QFrame>
#include <QPointer>
#include <QThread>
#include <QThreadPool>
#include <QtConcurrent/QtConcurrentRun>
#include <thread>
#include <cmath>
#include <numeric>
#include <chrono>
#include <algorithm>
#include <fstream>

// ══ 成像测试数据参数（文件路径运行时拼接 exe 目录）══
static constexpr int kTestCardNum = 8;   // F8 模式 bin 文件固定有 8 路逻辑卡
static constexpr int kTestDepth = 12500; // 示例程序 F8 depth=12500（250M v3）

// 读取二进制 float 文件到 vector
// ══ 辅助：QVector<int> ↔ 逗号分隔字符串（用于 QSettings 持久化）══
static QVector<int> strToVec(const QString &s) {
    QVector<int> v;
    for (const QString &tok : s.split(',', Qt::SkipEmptyParts))
        v.append(tok.trimmed().toInt());
    return v;
}
static QString vecToStr(const QVector<int> &v) {
    QStringList sl; for (int x : v) sl.append(QString::number(x));
    return sl.join(",");
}

static bool readBinaryFloats(const char *path, std::vector<float> &data)
{
    std::ifstream ifs(path, std::ios::binary | std::ios::ate);
    if (!ifs.is_open()) return false;
    std::streamsize bytes = ifs.tellg();
    if (bytes < 0 || (bytes % static_cast<std::streamsize>(sizeof(float))) != 0)
        return false;
    ifs.seekg(0, std::ios::beg);
    data.resize(static_cast<size_t>(bytes) / sizeof(float));
    if (!data.empty())
        ifs.read(reinterpret_cast<char *>(data.data()), bytes);
    return ifs.good() || ifs.eof();
}

// ══ 辅助：设置按钮文本时同步更新 Accessibility 名称（供 windows-mcp UIA 识别）══
static void setBtnText(QPushButton *btn, const QString &text)
{
    btn->setText(text);
    btn->setAccessibleName(text);
}

static QString ringTerminalFailureDetail(const QString &reason)
{
    if (reason == QStringLiteral("coverage_incomplete")) return QStringLiteral("环形重建缺块");
    if (reason == QStringLiteral("terminal_input_rejected")) return QStringLiteral("成像输入队列容量不足，末块被拒收");
    if (reason == QStringLiteral("terminal_slots_full")) return QStringLiteral("成像服务终帧槽已满");
    if (reason == QStringLiteral("terminal_lock_failed")) return QStringLiteral("成像服务无法锁定终帧共享内存");
    if (reason == QStringLiteral("terminal_delivery_failed")) return QStringLiteral("成像服务终帧发布失败");
    return reason;
}

static QString uniqueDiagnosticZipPath(const QString &requestedPath)
{
    const QFileInfo requested(requestedPath);
    const QString absolute = requested.absoluteFilePath();
    if (!QFileInfo::exists(absolute)) return absolute;

    const QString directory = requested.absolutePath();
    const QString baseName = requested.completeBaseName();
    const QString suffix = requested.suffix().isEmpty()
        ? QStringLiteral("zip") : requested.suffix();
    for (int index = 1; index < 100000; ++index) {
        const QString candidate = QDir(directory).filePath(
            QStringLiteral("%1 (%2).%3").arg(baseName).arg(index).arg(suffix));
        if (!QFileInfo::exists(candidate)) return candidate;
    }
    return absolute;
}

// ══ 频域显示辅助：radix-2 FFT 幅值谱（Hann 窗）══
static int nextPow2Ceil(int n) {
    int p = 1;
    while (p < n) p <<= 1;
    return p;
}

// 自动重标定坐标轴的节流：每隔 N 次实际显示刷新才 rescale 一次，
// 避免每帧 rescaleAxes 触发全量重排与重绘（信号抖动时尤甚）
constexpr int kAutoRescaleEveryTick = 3;

// 前端显示裁切范围（真实全分辨率采样点）→ [start,end)。
// 该裁切位于 presentation 数据进入时域显示/FFT 之前；时域、峰峰值统计和
// 频域 FFT 必须消费同一段数据。无效输入（end<=start 等）回退为全文。
static void computePkRange(int nPts, int pkStartInput, int pkEndInput,
                           int *start, int *end)
{
    *start = 0;
    *end = nPts;
    if (nPts <= 0 || pkEndInput <= pkStartInput) return;
    if (pkStartInput >= nPts) return;   // 起点超出显示范围：不裁切（保持全文）
    const int s = qBound(0, pkStartInput, nPts - 1);
    const int e = qMin(pkEndInput, nPts);
    if (e <= s) return;
    *start = s;
    *end = e;
}

static QVector<double> computeMagnitudeSpectrum(const QVector<double> &x) {
    if (x.size() < 2) return {};
    const int n = nextPow2Ceil(x.size());
    QVector<double> re(n, 0.0), im(n, 0.0);
    const double denom = static_cast<double>(x.size() - 1);
    for (int i = 0; i < x.size(); ++i) {
        // Hann 窗降低频谱泄漏
        const double w = 0.5 - 0.5 * std::cos(2.0 * M_PI * i / denom);
        re[i] = x[i] * w;
    }
    // 位反转置换
    for (int i = 1, j = 0; i < n; ++i) {
        int bit = n >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) {
            std::swap(re[i], re[j]);
            std::swap(im[i], im[j]);
        }
    }
    // 迭代 radix-2 FFT
    for (int len = 2; len <= n; len <<= 1) {
        const double ang = -2.0 * M_PI / len;
        const double wr = std::cos(ang), wi = std::sin(ang);
        for (int i = 0; i < n; i += len) {
            double cwr = 1.0, cwi = 0.0;
            const int half = len >> 1;
            for (int k = 0; k < half; ++k) {
                const double ur = re[i + k + half] * cwr - im[i + k + half] * cwi;
                const double ui = re[i + k + half] * cwi + im[i + k + half] * cwr;
                re[i + k + half] = re[i + k] - ur;
                im[i + k + half] = im[i + k] - ui;
                re[i + k] += ur;
                im[i + k] += ui;
                const double nwr = cwr * wr - cwi * wi;
                cwi = cwr * wi + cwi * wr;
                cwr = nwr;
            }
        }
    }
    QVector<double> mag(n >> 1);
    const double scale = 2.0 / n;
    for (int k = 0; k < (n >> 1); ++k)
        mag[k] = std::sqrt(re[k] * re[k] + im[k] * im[k]) * scale;
    return mag;
}

static QVector<double> makeSpectrumBins(int halfN) {
    QVector<double> bins(halfN);
    const double nfft = static_cast<double>(halfN) * 2.0;
    for (int k = 0; k < halfN; ++k)
        bins[k] = static_cast<double>(k) * FPGA_ADC_FREQ_HZ / nfft / 1e6;
    return bins;
}

static paimage::TimeoutPresentation::Target pngTargetForRound(
    const NetworkController::RawSaveIntent& intent, const NetworkController::AutoSaveCommit* commit)
{
    if (!intent.requestId) return {};
    const auto directory = intent.automatic
        ? (commit && commit->requestId == intent.autoSaveRequestId ? commit->oldDirectory : QString{})
        : intent.directory;
    if (directory.isEmpty()) return {};
    return {QDir(directory).filePath("recon_png"), intent.suffix, intent.requestId, intent.listenId};
}

QString MainWindow::formatWindowTitle(QStringView gitSha, bool trackedDirty)
{
    const QStringView sha = gitSha.trimmed();
    const QString head = sha.isEmpty() ? QStringLiteral("unknown") : sha.left(7).toString();
    return QStringLiteral("光声内窥实时成像系统 v" PAIMAGE_VERSION_STRING "-") + head
           + (trackedDirty ? QStringLiteral("-dirty") : QString());
}

MainWindow::MainWindow(QWidget *parent)
    : QMainWindow(parent)
    , ui(new Ui::MainWindow)
    , m_nCards(4)
    , m_netController(nullptr)
    , m_statsTimer(new QTimer(this))
    , m_diagnosticStatusTimer(new QTimer(this))
    , m_displayTimer(new QTimer(this))
    , m_isListening(false)
    , m_isMeasuring(false)
    , m_highDataRateWarningShown(false)
        , m_saveWarnCooldown(0)
    , m_displayEnabled(true)
    , m_autoRescaleAxes(true)
    , m_autoRescalePlot{}
    , m_displayInterval(1)
    , m_openglInitialized(false)
    , m_isTileView(false)
    , m_groupTabBar(nullptr)
    , m_placeholderPage(nullptr)
    , m_currentGroup(0)
    , m_numGroups(1)
    , m_refreshCounter(0)
    , m_displayTickCount(0)
    , m_loadingSettings(false)
    , m_useTestImagingData(false)
    , m_imagingController(nullptr)
    , m_imagingConfigDialog(nullptr)
    , m_imagingEnabled(false)
    , m_imagingPulseCount(0)
    , m_freqColorRange(0, 500)
    , m_pixelColorRange(0, 500)
    , m_freqColorInited(false)
    , m_pixelColorInited(false)
    , m_btnImagingConfig(nullptr)
    , m_cmbImagingMode(nullptr)
    , m_chkRealtimeImaging(nullptr)
    , m_grpImaging(nullptr)
{
    paimage::scan::initializeReports(); // Start journal recovery even without a new capture.
    // Inspect historical keys before any component can create settings.
    startMotorScanLinkage();
    m_ringVideoConfig = RingConfigDialog::loadVideoRecordDefaults();
    // 0xFFFF 保证触发序号从 0 开始时首触发不被去重跳过
    for (int i = 0; i < MAX_CARDS; ++i) m_lastFeedSeq[i] = 0xFFFF;
    for (int c = 0; c < CARDS_PER_DISPLAY_GROUP; ++c)
        for (int h = 0; h < 2; ++h) {
            m_autoRescalePlot[c][h] = true;
            m_autoRescaleSpectrum[c][h] = true;
        }

    ui->setupUi(this);
    for (QWidget *field : std::initializer_list<QWidget *>{ui->label_5, ui->spnRefreshRate,
                                                          ui->label_11, ui->edtFileSuffix}) {
        field->hide();
        field->setFocusPolicy(Qt::NoFocus);
    }
    for (auto box : {ui->chkEnableDisplay, ui->chkTileView, ui->chkRealtimeImaging,
                     ui->chkAutoSave, ui->chkDiagnosticMode})
        CapsuleSwitchStyle::install(box);
    for (auto group : {ui->grpNetwork, ui->grpAcquisition, ui->grpDisplay, ui->grpImaging,
                       ui->grpSave, ui->grpLog})
        group->setProperty("graphiteCard", true);
    ui->grpNetwork->setFixedHeight(70);
    ui->btnStartListen->setFixedHeight(30);
    setWindowTitle(formatWindowTitle(QString::fromLatin1(PAIMAGE_GIT_SHA), PAIMAGE_TRACKED_DIRTY));
    // 工作七：主窗口可自由缩小，内容超出时自动出现滚动条
    {
        QScrollArea *scrollArea = new QScrollArea(this);
        scrollArea->setWidgetResizable(true);
        scrollArea->setFrameShape(QFrame::NoFrame);
        scrollArea->setWidget(ui->centralwidget);
        scrollArea->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        setCentralWidget(scrollArea);
    }

    // 重设显示类型：差分相位(0) / 瞬时频率(1)
    // 成像方式（线性/环形扫描）由“实时成像”分组框中的 cmbImagingMode 选择
    ui->cmbDisplayType->clear();
    ui->cmbDisplayType->addItem("  差分相位");
    ui->cmbDisplayType->addItem("  瞬时频率");

    // ══ 为所有控件设置 Accessibility 名称（供 windows-mcp UIA 识别）══
    // 注意：btnStartListen / btnStartMeasure / btnToggleSave 的 accessible name
    // 通过 setBtnText() 随按钮文字自动同步，此处不再硬编码。
    ui->btnConfig->setAccessibleName("配置参数");
    ui->lblNetInfoIndicator->setAccessibleName("网络信息");
    ui->edtDataTime->setAccessibleName("采集时间(ns)");
    ui->edtADelay->setAccessibleName("A延时(ns)");
    ui->edtBDelay->setAccessibleName("B延时(ns)");
    // 显示控制组
    ui->chkEnableDisplay->setAccessibleName("实时显示");
    ui->chkRealtimeImaging->setAccessibleName("实时成像");
    ui->cmbImagingMode->setAccessibleName("成像方式");
    ui->chkTileView->setAccessibleName("平铺显示");
    ui->cmbDisplayType->setAccessibleName("显示类型");
    ui->spnRefreshRate->setAccessibleName("刷新间隔");
    ui->edtPkStart->setAccessibleName("峰峰值统计起点");
    ui->edtPkEnd->setAccessibleName("峰峰值统计终点");
    // 数据保存组
    ui->btnSelectDir->setAccessibleName("选择目录");
    ui->edtSaveDir->setAccessibleName("保存目录");
    ui->edtTriggersPerFile->setAccessibleName("每文件触发数");
    ui->edtFileSuffix->setAccessibleName("文件后缀");
    ui->chkAutoSave->setAccessibleName("自动保存");
    ui->btnExportDiagnostic->setAccessibleName("导出日志");
    ui->chkDiagnosticMode->setAccessibleName("诊断模式");
    connect(ui->chkDiagnosticMode, &QCheckBox::toggled, this, [this](bool enabled) {
        logMessage(enabled ? QStringLiteral("下次监听将启用详细诊断")
                           : QStringLiteral("下次监听将使用日常日志"));
    });

    m_lblStats[0] = ui->lblStats1;
    m_lblStats[1] = ui->lblStats2;
    m_lblStats[2] = ui->lblStats3;
    m_lblStats[3] = ui->lblStats4;
    // 状态栏长文本（触发/丢失/速率/队列）不得撑大 centralwidget 最小宽度：
    // 否则开始监听后状态文本变长，布局最小宽度超过窗口，出现横向滚动条，
    // 右侧时域/频域图框也被连带撑宽超出可视区域。
    for (int i = 0; i < CARDS_PER_BOX; ++i) {
        if (!m_lblStats[i]) continue;
        m_statsStyle[i]=m_lblStats[i]->styleSheet();
        m_lblStats[i]->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        m_lblStats[i]->setMinimumSize(0, 0);
        // 状态文本显式两行（卡号/触发/丢失/速率 + 处队/存队），标签自动按两行取高，
        // 避免长文本在窄格内被横向截断或与相邻标签互相遮挡
        m_lblStats[i]->setWordWrap(true);
    }

    m_colorMapPlot = nullptr;
    m_colorMap     = nullptr;

    memset(m_prevSaveDiscards, 0, sizeof(m_prevSaveDiscards));
    memset(m_displayCounter,   0, sizeof(m_displayCounter));
    m_colorScale   = nullptr;

    for (int i = 0; i < MAX_CARDS; ++i) {
        m_displayCounter[i] = 0;
        for (int j = 0; j < 2; ++j) {
            m_stackedWidgets[i][j] = nullptr;
            m_plotsPhase[i][j]     = nullptr;
            m_plotsFrequency[i][j] = nullptr;
            m_plotsSpectrum[i][j]  = nullptr;
            m_pkpkLabels[i][j]     = nullptr;
            m_tileContainers[i][j] = nullptr;
            m_firstPlot[i][j]      = true;
        }
    }

    setupUI();        // 创建 groupTabBar、colorMapPlot 等静态部件
    createConnections();
    loadStyleSheet();
    loadSettings();   // 会读取 nCards 并触发 rebuildDynamicUI()

    // ══ 成像控制器初始化 ════════════════════════════════════════
    m_peizhunLoaded = false;
    m_peizhunFilePath.clear();

    // The preview slot remains leased until the GUI has presented or discarded it.
    m_imagingController = new ImagingController(this, true);
    connect(m_imagingController, &ImagingController::imageReady,
            this, &MainWindow::onImagingImageReady);
    // 每块显示快照：固定双缓冲 → 显示窗口（方案A：全分辨率 3600²）
    m_previewRenderPool.setMaxThreadCount(1);
    m_timeoutPngPool.setMaxThreadCount(1);
    m_terminalRenderPool.setMaxThreadCount(2);
    const auto completePng = [this](quint64 id, const ring_png::Result& result) { finishRingPng(id, result); };
    m_pngControl = new QObject;
    m_timeoutPngWriter = new ring_png::Channel(completePng, m_pngControl);
    m_terminalPngWriter = new ring_png::Channel(completePng, m_pngControl);
    m_pngControl->moveToThread(&m_pngControlThread);
    connect(&m_pngControlThread, &QThread::finished, m_pngControl, &QObject::deleteLater);
    m_pngControlThread.setObjectName(QStringLiteral("Ring PNG control"));
    m_pngControlThread.start();
    connect(m_imagingController, &ImagingController::ringTerminalUnavailable, this,
        [this](quint64 session, quint64 round, quint64 submit, const QString& reason) {
            const paimage::RoundIdentity identity{session, round};
            if (m_ringVideoRecorder && identity.valid()) m_ringVideoRecorder->missFrame(identity,true);
            const bool settledPng = rejectTerminalPng(identity, submit, reason);
            if (!identity.valid() || identity <= m_lastTerminalWarning ||
                reason == QStringLiteral("service_cancelled")) return;
            {
                const std::lock_guard<std::mutex> lock(m_ringAssemblerMutex);
                if (m_closing || session != m_ringAdmissionSession) return;
            }
            m_lastTerminalWarning = identity;
            // An existing PNG request reports the same failure at settlement.
            if (!settledPng)
                logMessage(QStringLiteral("环形成像未得到终帧 · 会话 %1 轮次 %2 · %3")
                           .arg(session).arg(round).arg(ringTerminalFailureDetail(reason)));
        });
    connect(m_imagingController, &ImagingController::ringReconstructionProgress, this,
            [this](quint64 session, quint64 generation, int accumulated, int expected,
                   int triggersPerBlock, bool verified, bool sourceEnded, const QJsonObject& detail) {
        if (m_closing || !m_imagingEnabled) return;
        const int received = detail.value("fbp_received").toInt();
        const bool orderFault = detail.value("order_fault").toBool();
        const bool fallback = detail.value("calibration").toObject().value("fallback").toBool();
        const bool inputEnd = detail.value("input_end").toBool();
        // Archive a delayed result with its own identity, never in the new round's UI.
        if (received && (received == 1 || sourceEnded || inputEnd || detail.value("first_output").toBool() ||
                         detail.value("new_order_fault").toBool() || received == expected))
            recordDiagnosticAction(QStringLiteral("ring_fbp_progress"), detail);
        if (m_roundUi.noteReconProgress({session, generation},
                {accumulated, expected, triggersPerBlock, verified, sourceEnded, received,
                 detail.value("rows_per_stream").toInt(), detail.value("pending_rows").toInt(),
                 detail.value("prefix_triggers").toInt(), orderFault, fallback, inputEnd,
                 detail.value("relative_order_only").toBool(), detail.value("control_anchor_missing").toBool()}))
            updateRingImagingStatus();
    });
    connect(m_imagingController, &ImagingController::ringSnapshotReady,
            this, [this](int seq, quint64 submitIndex, bool hasSubmitIndex,
                         quint64 measurementSession, quint64 roundGeneration,
                         bool roundComplete, int bufferIndex) {
        auto* controller = m_imagingController;
        if (!controller) return;
        const paimage::RoundIdentity round{measurementSession, roundGeneration};
        const auto release = [controller, bufferIndex] { controller->releaseSnapshotBuffer(bufferIndex); };
        if (!hasSubmitIndex || !submitIndex || !round.valid()) {
            recordDiagnosticAction(QStringLiteral("ring_snapshot_identity_missing"),
                {{"seq", seq}, {"submitIndex", QString::number(submitIndex)},
                 {"measurementSession", QString::number(measurementSession)},
                 {"roundGeneration", QString::number(roundGeneration)}});
            release();
            return;
        }

#ifdef MAINWINDOW_START_TEST_SEAM
        if (roundComplete && std::exchange(m_testHoldRingTerminal,false)) {
            m_testReleaseRingTerminal=[=] {
                emit controller->ringSnapshotReady(seq,submitIndex,hasSubmitIndex,measurementSession,
                                                   roundGeneration,true,bufferIndex);
            };
            return;
        }
#endif
        auto terminal = roundComplete ? controller->terminalSnapshotBuffer(bufferIndex) : nullptr;
        paimage::TimeoutPresentation::Target target;
        if (terminal) {
            const std::lock_guard<std::mutex> lock(m_ringAssemblerMutex);
            auto it = m_terminalPngTargets.find(round);
            if (it != m_terminalPngTargets.end() && !it->second.terminalFailed &&
                (!it->second.submitIndex || it->second.submitIndex == submitIndex)) {
                target = std::move(it->second.target);
                m_terminalPngTargets.erase(it);
                m_timeoutPngFallback.take(round); // verified terminal supersedes the same preview
            }
            m_ringPresentation.completeSnapshot(round);
        }

        bool currentSource = true;
        if (m_isListening) {
            const std::lock_guard<std::mutex> lock(m_ringAssemblerMutex);
            currentSource = m_ringAdmissionSession == measurementSession;
        }
        bool display = currentSource && m_cmbImagingMode && m_cmbImagingMode->currentIndex() == 1 && m_imagingEnabled &&
            !m_ringSnapshotAdmissionBlocked.load(std::memory_order_acquire) &&
            (!m_isListening || (m_firstRingMeasurementSession && measurementSession >= m_firstRingMeasurementSession)) &&
            submitIndex > m_lastPresentedRingSubmit && m_timeoutPresentation.accepts(measurementSession, roundGeneration);
        if (display) {
            const auto admission = m_roundUi.admitSnapshotDetailed(submitIndex);
            if (admission == paimage::RingRoundUiState::SnapshotAdmission::Duplicate)
                m_roundUi.noteDuplicateSnapshot();
            if (admission == paimage::RingRoundUiState::SnapshotAdmission::Stale)
                m_roundUi.noteStaleSnapshot();
            display = admission == paimage::RingRoundUiState::SnapshotAdmission::Accepted;
            if (!display) {
                const auto state = m_roundUi.snapshot();
                recordDiagnosticAction(
                    admission == paimage::RingRoundUiState::SnapshotAdmission::Duplicate
                        ? QStringLiteral("ring_snapshot_duplicate_dropped")
                        : QStringLiteral("physical_round_stale_frame_dropped"),
                    {{"seq", seq}, {"submitIndex", QString::number(submitIndex)},
                     {"measurementSession", QString::number(measurementSession)},
                     {"roundGeneration", QString::number(roundGeneration)},
                     {"staleCutoffSubmitIndex", QString::number(state.staleCutoffSubmitIndex)},
                     {"uiEpoch", QString::number(state.epoch)}});
            }
        }
        const auto videoInstance=terminal && m_ringVideoConfig.enabled && m_ringVideoRecorder
            ? m_ringVideoRecorder->openInstance(round) : 0;
        const int nx = controller->ringDisplayNx();
        if ((!display && !target && !videoInstance) || nx <= 0 || (roundComplete && !terminal)) {
            if (roundComplete && m_ringVideoRecorder) m_ringVideoRecorder->missFrame(round,true);
            if (target) reportRingPng(round, target, submitIndex, QStringLiteral("invalid_terminal"));
            release();
            return;
        }

        if (!m_imagingDisplayWindow) {
            m_imagingDisplayWindow = new ImagingDisplayWindow();
            connect(m_imagingDisplayWindow, &ImagingDisplayWindow::presentationChanged, this, [this] {
                m_timeoutPresentation.updateCapture(
                    m_imagingDisplayWindow->capturePngRender(m_imagingDisplayWindow->lastSeq()));
            });
            m_imagingDisplayWindow->setDisplayMask(m_displayMaskEnabled, m_displayMaskRadiusMm);
        }
        pushRingDisplayGridGeometry();
        const auto r1 = m_imagingDisplayWindow->range1();
        const auto r2 = m_imagingDisplayWindow->range2();
        const auto mask = m_imagingDisplayWindow->displayMaskForFrame(nx);
        const QPointer<MainWindow> owner(this);
        if (target) {
            queueTerminalPng(round, target, submitIndex, seq, terminal->size() * sizeof(float),
                [terminal, nx, r1, r2, mask](const std::atomic_bool* cancel) {
                    return ImagingDisplayWindow::renderPngPair(*terminal, nx, r1, r2, mask, cancel);
                });
        }
        if (terminal || !display) release();
        if (!display && !videoInstance) return;

        const auto lifecycle = controller->serviceLifecycleToken();
        const auto presentationEpoch = m_roundUi.snapshot().epoch;
        const auto videoEpoch=m_videoEpoch;
        const QPointer<ImagingController> ctrl(controller);
        const QPointer<ImagingDisplayWindow> win(m_imagingDisplayWindow);
        const auto renderDisplay = [=](std::shared_ptr<std::vector<float>> frame,
                                        const std::shared_ptr<void>& lease) {
            const auto count = std::size_t(nx) * nx;
            auto image1 = ImagingDisplayWindow::renderFrame(frame->data(), nx, r1.lower, r1.upper, mask);
            auto image2 = ImagingDisplayWindow::renderFrame(frame->data() + count, nx, r2.lower, r2.upper, mask);
            if (image1.isNull() || image2.isNull()) return;
            const auto renderNs = paimage::SocketReceiver::now();
            QMetaObject::invokeMethod(qApp, [=]() mutable {
                (void)lease; // Hold admission through queued GUI publication, including a stale drop.
                if (!owner) return;
                if (owner->m_lastRenderReady < round) {
                    owner->m_lastRenderReady = round;
                    owner->recordDiagnosticAction(QStringLiteral("ring_first_render_ready"), {
                        {"measurementSession",QString::number(round.measurementSession)},
                        {"roundGeneration",QString::number(round.roundGeneration)},
                        {"submitIndex",QString::number(submitIndex)},{"monotonicNs",QString::number(renderNs)}});
                }
                // A terminal already owned by a recorder may arrive after its
                // raw or imaging input fence. It cannot open another inbox,
                // repaint the preview, or extend the closing deadline.
                if (videoInstance && owner->m_ringVideoRecorder && owner->m_ringVideoConfig.enabled &&
                    !owner->m_closing)
                    owner->m_ringVideoRecorder->deliverTerminal(round,videoInstance,image1,image2);
                if (!display || !win || !ctrl || ctrl->serviceLifecycleToken() != lifecycle ||
                    ctrl->ringDisplayNx() != nx || !owner->m_imagingEnabled) return;
                const auto ui = owner->m_roundUi.snapshot();
                if (owner->m_ringSnapshotAdmissionBlocked.load() || ui.epoch != presentationEpoch ||
                    !owner->m_timeoutPresentation.accepts(measurementSession, roundGeneration)) return;
                // A control change while rendering must not publish a frame
                // with new color bars but old pixels or capture settings.
                const auto current1 = win->range1();
                const auto current2 = win->range2();
                const auto currentMask = win->displayMaskForFrame(nx);
                if (current1.lower != r1.lower || current1.upper != r1.upper ||
                    current2.lower != r2.lower || current2.upper != r2.upper || currentMask != mask) {
                    image1 = ImagingDisplayWindow::renderFrame(frame->data(), nx, current1.lower, current1.upper, currentMask);
                    image2 = ImagingDisplayWindow::renderFrame(frame->data() + count, nx, current2.lower, current2.upper, currentMask);
                    if (image1.isNull() || image2.isNull()) return;
                }
                {
                    const std::lock_guard<std::mutex> lock(owner->m_ringAssemblerMutex);
                    if (owner->m_ringSnapshotAdmissionBlocked.load() ||
                        owner->m_roundUi.snapshot().epoch != presentationEpoch ||
                        ((owner->m_isListening || owner->m_ringAdmissionSession) &&
                         owner->m_ringAdmissionSession != round.measurementSession) ||
                        (owner->m_lastPresentedRingRound.valid() && round < owner->m_lastPresentedRingRound) ||
                        submitIndex <= owner->m_lastPresentedRingSubmit ||
                        !owner->m_timeoutPresentation.accepts(measurementSession, roundGeneration)) return;

                    if (owner->m_lastPresentedRingRound != round) owner->m_roundUi.resetFrameCount();
                    owner->m_lastPresentedRingRound = round;
                    owner->m_lastPresentedRingSubmit = submitIndex;
                    owner->m_roundUi.onFrame();
                    if (owner->m_pendingRingDirectionRevision) {
                        const auto direction = owner->m_ringRoundDirection.find(round);
                        if (direction && direction->revision == owner->m_pendingRingDirectionRevision) {
                            owner->m_pendingRingDirectionRevision = 0;
                            owner->m_ringDirectionTarget = {};
                        }
                    }
                    const int frameIndex = int(owner->m_roundUi.frameCount());
                    if (owner->m_roundUi.noteSnapshot(roundComplete)) owner->m_roundUi.resetFrameCount();
                    win->applyRingFrame(frame, nx, frameIndex, image1, image2);
                    owner->m_timeoutPresentation.publish(measurementSession, roundGeneration,
                        win->capturePngRender(win->lastSeq()));
                }
                if (!videoInstance && owner->m_ringVideoConfig.enabled && videoEpoch==owner->m_videoEpoch)
                    owner->submitRingVideoFrame(round, image1, image2, roundComplete);
                owner->updateRingImagingStatus();
                if (!win->isVisible()) { win->show(); win->raise(); win->activateWindow(); }
            }, Qt::QueuedConnection);
        };
        if (terminal) {
            if (m_terminalPreviewLease->exchange(true)) {
                if (m_ringVideoRecorder) m_ringVideoRecorder->missFrame(round,true);
                return;
            }
            auto lease = std::shared_ptr<void>(nullptr, [busy = m_terminalPreviewLease](void*) {
                busy->store(false);
            });
            m_terminalRenderPool.start([terminal = std::move(terminal), renderDisplay, lease]() mutable {
                std::shared_ptr<std::vector<float>> pixels;
                try { pixels = std::make_shared<std::vector<float>>(*terminal); }
                catch (...) { return; }
                terminal.reset();
                QThreadPool::globalInstance()->start([=] { renderDisplay(pixels, lease); });
            });
        } else {
            auto lease = std::shared_ptr<void>(nullptr, [ctrl, bufferIndex](void*) {
                if (ctrl) ctrl->releaseSnapshotBuffer(bufferIndex);
            });
            m_previewRenderPool.start([=] {
                const float* source = ctrl ? ctrl->snapshotBuffer(bufferIndex) : nullptr;
                if (!source) return;
                const auto count = std::size_t(nx) * nx * 2;
                std::shared_ptr<std::vector<float>> pixels;
                try { pixels = std::make_shared<std::vector<float>>(source, source + count); }
                catch (...) { return; }
                renderDisplay(std::move(pixels), lease);
            });
        }
    });
    connect(m_imagingController, &ImagingController::ringInputFailed, this, [this] {
        m_ringSnapshotAdmissionBlocked.store(true, std::memory_order_release);
        m_imagingServiceReady.store(false, std::memory_order_release);
        finalizeRingVideo(QStringLiteral("input_failed"));
        settlePendingTerminalPngs(QStringLiteral("input_failed"));
    });
    connect(m_imagingController, &ImagingController::svcError,
            this, &MainWindow::onImagingError);
    connect(m_imagingController, &ImagingController::svcStatus,
            this, [this](const QString &status, float fps, bool diagnosticOnly) {
        if (status == "running") {
            // 更新进度指示显示帧率（线性/环形只读反馈格式一致）
            if (m_lblImagingStatus && m_imagingEnabled) {
                if (m_imagingController && m_imagingController->isRingMode()) {
                    // 环形模式：按组包块进度实时反馈（帧周期较长，不能等整帧）
                    updateRingImagingStatus();
                } else {
                    int total = m_imagingScanParams.move_aline;
                    int progress = m_imagingPulseCount % total;
                    if (progress == 0) progress = total;
                    m_lblImagingStatus->setText(
                        QString("采集脉冲 %1/%2 · 输出 %3 帧 · %4 fps")
                        .arg(progress).arg(total)
                        .arg(m_roundUi.frameCount())
                        .arg(fps, 0, 'f', 1));
                }
            }
        } else if (diagnosticOnly) {
            logDiagnosticMessage(QString("[成像] %1").arg(status));
        } else {
            logMessage(QString("[成像] %1").arg(status));
        }
    });

    // 阶段B：环形真实采集组包器（UDP 频率数据 → 环形块 → 重建）
    m_imagingBypass = std::make_unique<ImagingBypass>(256);
    m_imagingBypass->start();
    m_ringAssembler = new RingBlockAssembler();
    // PhysicalRoundNormalizer owns the production physical-idle boundary.
    // Keep the assembler's direct timeout path available for its standalone
    // tests, but prevent a second production reset for the same idle gap.
    m_ringAssembler->setTimeoutManagedExternally(true);
    m_ringAssembler->setBlockCallback(
        [this](std::vector<float> &&raw, std::vector<float> &&angles,
               std::vector<uint8_t> &&channels, int blockSeq,
               const paimage::RoundIdentity &round, bool sourceRoundComplete) {
            // 回调运行在独立成像 worker；只提交成像服务并更新 per-round 统计。
            m_roundUi.onBlock();
            bool submitted = false;
            std::uint64_t submitIndex = 0;
            try {
                QVector<float> rawQ(raw.begin(), raw.end());
                QVector<float> angQ(angles.begin(), angles.end());
                QVector<quint8> chQ(channels.begin(), channels.end());
                submitted = m_imagingController && m_imagingServiceReady.load(std::memory_order_acquire)
                    && m_imagingController->submitRingBlock(
                        rawQ, angQ, chQ, round, blockSeq, &submitIndex, sourceRoundComplete,
                        m_ringAssembler->activeSectorCcw(), m_ringAssembler->blockEvidence());
                // A nonzero submit_index identifies a block admitted to the
                // bounded local queue, even before its IPC notification.
                if (submitIndex != 0) {
                    m_roundUi.recordSubmitIndex(submitIndex);
                    const bool exactImageEnd = m_ringAssembler->blockEvidence().endsInput(m_expectedImageBlocks);
                    if (exactImageEnd) {
                        // This is the accepted last input, not the first card
                        // reporting the raw target trigger. Count may validly
                        // have closed the video clock immediately before it.
                        const auto atNs=paimage::SocketReceiver::now();
                        if (auto edges=std::atomic_load(&m_videoEdges))
                            edges->notify(round,QStringLiteral("imaging_range_end"));
                        QMetaObject::invokeMethod(this,[this,round,submitIndex,atNs] {
                            recordDiagnosticAction(QStringLiteral("ring_image_input_admitted_end"),{
                                {"measurementSession",QString::number(round.measurementSession)},
                                {"roundGeneration",QString::number(round.roundGeneration)},
                                {"submitIndex",QString::number(submitIndex)},
                                {"monotonicNs",QString::number(atNs)}});
                        },Qt::QueuedConnection);
                    }
                    if (sourceRoundComplete || exactImageEnd) {
                        m_lastTerminalSubmitted = round;
                        m_lastTerminalSubmittedRevision = m_ringInputRevision;
                        auto it = m_terminalPngTargets.find(round);
                        if (it != m_terminalPngTargets.end() && it->second.revision == m_ringInputRevision)
                            it->second.submitIndex = submitIndex;
                    }
                }
                if (m_imagingBypass) m_imagingBypass->observeBlockResult(submitted);
            } catch (...) {
                if (m_imagingBypass) m_imagingBypass->observeBlockException();
            }
        });
    // PhysicalRoundNormalizer is the production source of physical idle
    // boundaries. This callback clears queued pre-boundary frames and resets
    // Ring/reconstruction exactly once for each session/generation.
    m_ringAssembler->setTimeoutCallback([this]() {
        // A queued end block must reach the service; the next identity resets
        // reconstruction there before any new block can be accumulated.
        if (m_preserveTerminalInput) return;
        bool sent = false;
        if (m_imagingController && m_imagingServiceReady.load(std::memory_order_acquire))
            sent = m_imagingController->sendRingReset();
        m_ringResetCommandSent.store(sent, std::memory_order_release);
    });
    m_ringAssembler->setRoundTransitionCallback(
        [this](const RingBlockAssembler::RoundTransition &transition) {
        const auto kind = transition.kind;
        const QString kindName =
            kind == RingBlockAssembler::RoundTransition::Kind::FirstRound
                ? QStringLiteral("first")
            : kind == RingBlockAssembler::RoundTransition::Kind::Clean
                ? QStringLiteral("clean")
            : kind == RingBlockAssembler::RoundTransition::Kind::ResidualDiscard
                ? QStringLiteral("residual_discard")
            : kind == RingBlockAssembler::RoundTransition::Kind::StaleDrop
                ? QStringLiteral("stale_drop")
            : kind == RingBlockAssembler::RoundTransition::Kind::GenerationGap
                ? QStringLiteral("generation_gap") : QStringLiteral("invalid_identity");
        QMetaObject::invokeMethod(this, [this, transition, kindName]() {
            recordDiagnosticAction(QStringLiteral("ring_round_transition"),
                {{QStringLiteral("kind"), kindName},
                 {QStringLiteral("oldMeasurementSession"), QString::number(
                     static_cast<qulonglong>(transition.oldRound.measurementSession))},
                 {QStringLiteral("oldRoundGeneration"), QString::number(
                     static_cast<qulonglong>(transition.oldRound.roundGeneration))},
                 {QStringLiteral("incomingMeasurementSession"), QString::number(
                     static_cast<qulonglong>(transition.incomingRound.measurementSession))},
                 {QStringLiteral("incomingRoundGeneration"), QString::number(
                     static_cast<qulonglong>(transition.incomingRound.roundGeneration))},
                 {QStringLiteral("pendingCount"), QString::number(
                     static_cast<qulonglong>(transition.pendingCount))},
                 {QStringLiteral("blockTriggers"), transition.blockTriggers},
                 {QStringLiteral("discardedPendingTriggers"), QString::number(
                     static_cast<qulonglong>(transition.discardedPendingTriggers))},
                 {QStringLiteral("discardedBlockTriggers"), QString::number(
                     static_cast<qulonglong>(transition.discardedBlockTriggers))}});
        }, Qt::QueuedConnection);
    });
    m_imagingBypass->setConsumer([this](const TriggerGroupConstPtr& frame,
                                        const std::array<bool, 8>&) {
        if (!frame || !m_ringAssembler || !m_ringAssemblerConfigured) return false;
#ifdef MAINWINDOW_START_TEST_SEAM
        if (frame->logicalTriggerIndex>=76 && m_testPauseInputTail.load()) {
            m_testInputTailPaused.store(true);
            while (m_testPauseInputTail.load()) QThread::msleep(2);
        }
#endif
        std::lock_guard<std::mutex> assemblerLock(m_ringAssemblerMutex);
        if (!m_ringAssemblerConfigured) return false;
        if (frame->frontendFilterRevision != 0) {
            if (!matchesRingAdmission(*frame)) return false;
            if (m_assemblerMeasurementSession != frame->measurementSession) {
                m_ringAssembler->beginMeasurementSession(frame->measurementSession);
                m_assemblerMeasurementSession = frame->measurementSession;
            }
        }
        if (!frame->hasPhysicalRoundIdentity()) {
            if (!m_ringInvalidIdentityReported.exchange(true,
                                                        std::memory_order_acq_rel)) {
                QMetaObject::invokeMethod(this, [this, frame]() {
                    recordDiagnosticAction(QStringLiteral("ring_group_identity_rejected"),
                        {{QStringLiteral("cardId"), frame ? frame->cardId : -1},
                         {QStringLiteral("triggerSeq"), frame ? frame->triggerSeq : 0},
                         {QStringLiteral("measurementSession"), frame
                             ? QString::number(static_cast<qulonglong>(frame->measurementSession))
                             : QStringLiteral("0")},
                         {QStringLiteral("roundGeneration"), frame
                             ? QString::number(static_cast<qulonglong>(frame->roundGeneration))
                             : QStringLiteral("0")}});
                }, Qt::QueuedConnection);
            }
            return false;
        }
        const auto direction = m_ringRoundDirection.find(frame->physicalRoundIdentity());
        return direction && m_ringAssembler->pushCardGroup(frame, direction->sectorCcw);
    });
    connect(m_imagingController, &ImagingController::svcStopped, this, [this]() {
        m_imagingServiceReady.store(false, std::memory_order_release);
        stopRingFeedWorker();
        if (!m_closing) settlePendingTerminalPngs(QStringLiteral("service_cancelled"));
        m_pendingRingDirectionRevision = 0;
        m_ringDirectionTarget = {};
        m_ringSnapshotAdmissionBlocked.store(true, std::memory_order_release);
        m_ringResetCommandSent.store(false, std::memory_order_release);
        // 服务停止不代表物理轮结束；闩锁仍由采集轮次/监听生命周期拥有。
        if (m_imagingBypass) m_imagingBypass->setServiceReady(false);
        m_ringAssemblerConfigured = false;
        { std::lock_guard<std::mutex> lock(m_ringAssemblerMutex);
          m_ringPresentation.reset();
          m_timeoutPresentation.reset();
          if (m_ringAssembler) m_ringAssembler->reset(); }
        m_ringInvalidIdentityReported.store(false, std::memory_order_release);
        if (m_imagingController && m_imagingController->isRingMode())
            m_imagingTimer->stop();

        m_drainingImageSession = 0;
        if (std::exchange(m_restartRingOnSvcStop, false) && measurementActionsAvailable()
            && m_chkRealtimeImaging && m_chkRealtimeImaging->isChecked()) {
            // 运行中修改了环形参数：停止完成后用新参数自动重启，保持实时成像开启
            if (m_imagingController) m_imagingController->startSvc();
            refreshRealtimeToggleAccess();
            return;
        }

        const bool wasChecked = m_chkRealtimeImaging && m_chkRealtimeImaging->isChecked();
        if (m_chkRealtimeImaging) {
            QSignalBlocker blocker(m_chkRealtimeImaging);
            m_chkRealtimeImaging->setChecked(false);
            refreshRealtimeToggleAccess();
        }
        if (m_imagingEnabled && m_imagingController && m_imagingController->isRingMode()) {
            if (wasChecked) suspendRingVideoInput();
            m_roundUi.clearPreviewRound();
            m_imagingEnabled = false;
            setRingImagingStatusText(QStringLiteral("成像已停止"));
        }
        setImagingParamControlsEnabled(true);   // 服务已完全停止：恢复成像参数/采集控制
    });
    connect(m_imagingController, &ImagingController::ringConfigChangedWhileRunning,
            this, [this]() {
        if (m_closing || !m_imagingController || !m_imagingController->isRingMode()) return;
        if (!measurementActionsAvailable() || !m_chkRealtimeImaging->isChecked() || m_drainingImageSession) return;
        m_restartRingOnSvcStop = true;
        m_imagingServiceReady.store(false, std::memory_order_release);
        updateRingImagingStatus();
        // 先停馈送线程并清空组包器，避免重启期间继续提交旧尺寸的块
        stopRingFeedWorker();
        m_ringAssemblerConfigured = false;
        { std::lock_guard<std::mutex> lock(m_ringAssemblerMutex);
          m_ringPresentation.reset();
          m_ringReadyFromRound = {};
          if (m_ringAssembler) m_ringAssembler->reset(); }
        m_imagingController->stopSvc();
        refreshRealtimeToggleAccess();
    });
    connect(m_imagingController, &ImagingController::ringDirectionChanged,
            this, [this](int sectorCcw) {
        const auto direction = m_ringRoundDirection.request(sectorCcw);
        m_pendingRingDirectionRevision = direction.revision;
        m_ringDirectionTarget = {};
        updateRingImagingStatus();
    });
    connect(m_imagingController, &ImagingController::svcReady, this, [this]() {
        // No per-click connection: a cancelled request cannot attach to a later START.
        if (!measurementActionsAvailable() || m_drainingImageSession || !m_chkRealtimeImaging->isChecked() ||
            !m_imagingController->isRunning()) return;
        const bool initial = !m_imagingEnabled;
        m_ringSnapshotAdmissionBlocked.store(false, std::memory_order_release);
        m_lastPresentedRingSubmit = 0;
        m_lastPresentedRingRound = {};
        if (m_imagingController && m_imagingController->isRingMode()) {
            configureRingAssembler();
            startRingFeedWorker();
            // An automatic direction/origin service restart can reuse the
            // prepared immutable input revision, but only after this Ready.
            std::lock_guard<std::mutex> lock(m_ringAssemblerMutex);
            m_ringInputRevision = m_preparedImageRevision;
            m_ringInputSamples = m_imagingController->ringConfig().sampDepth;
        }
        if (m_imagingBypass) m_imagingBypass->setServiceReady(true);
        m_imagingServiceReady.store(true, std::memory_order_release);
        if (m_chkRealtimeImaging) {
            QSignalBlocker blocker(m_chkRealtimeImaging);
            m_chkRealtimeImaging->setChecked(true);
            refreshRealtimeToggleAccess();
            setImagingParamControlsEnabled(false);
        }
        recordDiagnosticAction(QStringLiteral("imaging_service_ready"),
            {{"monotonicNs", QString::number(paimage::SocketReceiver::now())}});
        m_imagingEnabled = true;
        if (!m_imagingController->isRingMode()) m_imagingTimer->start();
        if (initial) onImagingStarted();
        updateRingImagingStatus();
    });

    connect(m_statsTimer, &QTimer::timeout, this, &MainWindow::onUpdateStatistics);
    m_statsTimer->start(2000);
    m_diagnosticStatusTimer->setInterval(1000);
    connect(m_diagnosticStatusTimer, &QTimer::timeout,
            this, &MainWindow::onDiagnosticStatusTick);
    connect(m_diagnosticStatusTimer,&QTimer::timeout,this,&MainWindow::updateVideoStatus);
    m_diagnosticStatusTimer->start();

    // ══ 成像馈送定时器（5ms，独立于 33ms 显示刷新，确保捕获 100Hz 触发）══
    m_imagingTimer = new QTimer(this);
    m_imagingTimer->setInterval(5);
    connect(m_imagingTimer, &QTimer::timeout, this, &MainWindow::feedImagingPulse);

    connect(m_displayTimer, &QTimer::timeout, this, &MainWindow::onDisplayRefresh);
    // displayTimer 延迟到 showEvent 中启动，确保OpenGL初始化完成后再开始数据刷新

    // 电机参数联动（LabVIEW → 本程序）：读 INI 设置、创建监视器并接线
    if (m_directionMode == 2) m_motorScanMonitor->start();
    logMessage(m_directionStatus);
    m_fpga->submitted = [this](const auto &p, const auto &c, bool run) {
        if (run) {
            const auto [session,physical] = acquisitionSample();
            const auto current = m_fpga->bridge.controller.snapshot();
            const auto gen = current.connectionGen;
            m_autoReturn = {};
            if (p.hasMotor && p.hasDaq) {
                m_autoReturn.connection = gen;
                m_autoReturn.operation = current.opGen;
                m_autoReturn.run = p.runId;
                m_autoReturn.plannedDaq = p.pulses[7].count;
                m_autoReturn.finite = p.groups != 0;
            } else if (m_fpga->autoReturn_->isChecked()) {
                logAutoReturn(p.hasMotor ? "跳过：纯电机运行不适用自动复位，保留手动复位本轮" : "跳过：没有电机");
            }
            ++m_returnEpoch;
            m_fpgaRun.freeze(p,c,gen);
            m_fpgaRun.observation.begin(m_fpgaRun.sequence,gen,p.runId,session,physical,true);
            recordDiagnosticAction("start_accepted",{{"fpga",m_fpgaRun.details()}});
        }
        submitDirection(p.hasMotor,p.clockwise,run);
    };
    m_fpga->cancelReturn = [this](QString reason) { cancelAutoReturn(reason); };
    connect(m_fpga->autoReturn_, &QCheckBox::toggled, this, [this](bool enabled) {
        ++m_toggleEpoch;
        if (!enabled && m_autoReturn.pending) cancelAutoReturn("开关关闭");
    });
    m_fpga->beforeCommand = [this]{ if (!m_fpgaClosePending) pollFpga(); };
    connect(&m_fpga->bridge.timer,&QTimer::timeout,this,&MainWindow::pollFpga);
    for (auto button : {m_fpga->stop,m_fpga->link,m_fpga->start})
        connect(button,&QPushButton::clicked,this,&MainWindow::pollFpga);

    refreshMeasurementControls();
    logMessage("系统初始化完成");

    // 窗口几何尺寸恢复
    {
        QSettings s(paimageSettingsPath(), QSettings::IniFormat);
        QPoint pos(s.value("Window/X", 0).toInt(), s.value("Window/Y", 0).toInt());
        auto screen = QGuiApplication::screenAt(pos);
        const auto area = (screen ? screen : this->screen())->availableGeometry();
        const auto size = QSize(s.value("Window/W",1760).toInt(),s.value("Window/H",900).toInt())
            .expandedTo(QSize(980,560)).boundedTo(area.size());
        pos.setX(qBound(area.x(),pos.x(),area.x()+area.width()-size.width()));
        pos.setY(qBound(area.y(),pos.y(),area.y()+area.height()-size.height()));
        setGeometry(QRect(pos,size));
        m_sideWidth = qMax(360,s.value("FpgaUI/SidePanelWidth",520).toInt());
        m_sideToggle->setChecked(s.value("FpgaUI/SidePanelOpen",false).toBool());
    }
}

MainWindow::~MainWindow()
{
    m_ringVideoRecorder.reset();
    m_imagingServiceReady.store(false, std::memory_order_release);
    settlePendingTerminalPngs(QStringLiteral("application_closed"));
    QMetaObject::invokeMethod(m_pngControl, [this] { closePngDelivery(); }, Qt::BlockingQueuedConnection);
    m_timeoutPngPool.waitForDone();
    m_previewRenderPool.waitForDone();
    m_terminalRenderPool.waitForDone();
    // A finishing renderer can still post a canceled payload. Keep its
    // destination alive until every local producer has returned.
    m_pngControlThread.quit();
    m_pngControlThread.wait();
    if (m_imagingBypass) m_imagingBypass->stop();

    // 关闭成像子进程
    if (m_imagingController) {
        m_imagingController->stopSvc();
        delete m_imagingController;
        m_imagingController = nullptr;
    }

    if (m_ringConfigDialog) {
        delete m_ringConfigDialog;
        m_ringConfigDialog = nullptr;
    }
    if (m_imagingDisplayWindow) {
        delete m_imagingDisplayWindow;
        m_imagingDisplayWindow = nullptr;
    }
    delete m_ringAssembler;
    m_ringAssembler = nullptr;

    // saveSettings() 已在 closeEvent 中调用，析构时不重复保存
    if (m_netController) {
        m_netController->setParent(nullptr);
        m_netController->deleteLater();
        m_netController = nullptr;
    }
    delete ui;
}

void MainWindow::showEvent(QShowEvent *event)
{
    QMainWindow::showEvent(event);

    // 图表统一软件渲染：视口由 QCustomPlot::resizeEvent 自动维护、画面随 paintEvent 刷新，
    // 无需逐图 processEvents/msleep 同步（旧版 OpenGL 初始化曾在每次显示时阻塞 UI 线程）；
    // 仅在第一次显示时启动显示定时器
    if (!m_openglInitialized) {
        m_openglInitialized = true;
        m_displayTimer->start(DISPLAY_REFRESH_MS);
    }
}

void MainWindow::resizeEvent(QResizeEvent *event)
{
    QMainWindow::resizeEvent(event);
    // 窗口大小变化时同步图表几何布局，确保OpenGL视口正确更新
    QTimer::singleShot(0, this, [this]() {
        syncVisiblePlotsGeometry();
    });
}

void MainWindow::changeEvent(QEvent *event)
{
    QMainWindow::changeEvent(event);
    
    // 处理窗口状态变化（最小化/恢复）
    if (event->type() == QEvent::WindowStateChange) {
        QWindowStateChangeEvent *stateEvent = static_cast<QWindowStateChangeEvent*>(event);
        
        // 如果窗口从最小化恢复
        if (!(stateEvent->oldState() & Qt::WindowMinimized) && 
            (windowState() & Qt::WindowMinimized)) {
            // 窗口正在最小化，不需要处理
        } else if ((stateEvent->oldState() & Qt::WindowMinimized) && 
                   !(windowState() & Qt::WindowMinimized)) {
            // 窗口从最小化恢复，强制同步所有图表的几何布局
            QTimer::singleShot(0, this, [this]() {
                QTimer::singleShot(0, this, [this]() {
                    syncVisiblePlotsGeometry();
                });
            });
        }
    }
}

// =====================================================================
// setupUI — 只负责不随 nCards 变化的静态部件（GroupTabBar、colorMap容器等）
// =====================================================================
void MainWindow::setupUI()
{
    // 颜色图页
    m_colorMapPlot = new QCustomPlot();
    m_colorMapPlot->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    m_colorMapPlot->setMinimumSize(0, 0);
    ui->pageColorMap->layout()->addWidget(m_colorMapPlot);

    // ══ 成像控制：两个独立按钮 + 状态 label，各占一行 ════════════════
    m_btnImagingConfig = new QPushButton("成像参数");
    m_btnImagingConfig->setObjectName("btnImagingConfig");
    m_btnImagingConfig->setMinimumWidth(80);
    m_btnImagingConfig->setAccessibleName("成像参数");

    m_lblFpgaWarmupStatus = new QLabel;
    m_lblFpgaWarmupStatus->setObjectName("lblFpgaWarmupStatus");
    m_lblFpgaWarmupStatus->setStyleSheet("color:#FFAA00");
    m_lblFpgaWarmupStatus->setToolTip("预热期间仅 CLK 输出，Q、电机和 DAQ 等待正式窗口。倒计时按窗口起点 B 估算。");
    m_lblFpgaWarmupStatus->hide();
    m_lblImagingStatus = new QLabel("成像就绪");
    m_lblImagingStatus->setObjectName("lblImagingStatus");
    m_lblImagingStatus->setAccessibleName("成像状态");
    m_lblImagingStatus->setWordWrap(true);
    m_lblImagingStatus->setMinimumWidth(0);
    m_lblImagingStatus->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Minimum);
    m_videoStatus=new QLabel;
    m_videoStatus->setObjectName("ringVideoStatus");
    m_videoStatus->setWordWrap(true);
    m_videoStatus->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Minimum);
    updateVideoStatus();
    m_lblImagingStatus->setStyleSheet(
        "color: #888888; background: transparent; padding: 2px 8px;"
        "font-size: 12px;");

    // 实时成像分组框：成像方式 + 实时成像勾选框 + 成像参数按钮 + 状态
    m_cmbImagingMode = ui->cmbImagingMode;
    m_cmbImagingMode->setSizeAdjustPolicy(QComboBox::AdjustToContents);
    m_cmbImagingMode->setMinimumWidth(96);
    m_chkRealtimeImaging = ui->chkRealtimeImaging;

    // 将动态创建的成像控件加入“实时成像”分组框
    if (ui->grpImaging) {
        QGridLayout *gl = qobject_cast<QGridLayout*>(ui->grpImaging->layout());
        if (gl) {
            int nextRow = gl->rowCount();   // 0=成像方式行, 1=实时成像行
            gl->addWidget(m_btnImagingConfig, nextRow - 1, 1, 1, 1);
            gl->addWidget(m_lblImagingStatus, nextRow,     0, 1, 2);
            gl->addWidget(m_videoStatus,nextRow+1,0,1,2);
            gl->addWidget(m_lblFpgaWarmupStatus,nextRow+2,0,1,2);
        }
    }
    m_grpImaging = ui->grpImaging;

    // 连接按钮/勾选框/成像方式信号
    connect(m_btnImagingConfig, &QPushButton::clicked,
            this, &MainWindow::onImagingConfigClicked);
    connect(m_chkRealtimeImaging, &QCheckBox::toggled,
            this, &MainWindow::onRealtimeImagingToggled);
    connect(m_cmbImagingMode, static_cast<void(QComboBox::*)(int)>(&QComboBox::currentIndexChanged),
            this, &MainWindow::onImagingModeChanged);

    auto column = ui->leftPanelLayout;
    column->setContentsMargins(6,6,6,6);
    column->insertStretch(column->indexOf(ui->grpLog), 1);
    ui->grpLog->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    ui->txtLog->setFixedHeight(112);
    ui->horizontalLayout_2->setSpacing(3);
    ui->cmbDisplayType->setMinimumWidth(110);
    ui->cmbDisplayType->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    ui->edtPkEnd->setMinimumWidth(48);
    ui->btnToggleSave->setStyleSheet("min-width:80px;padding:7px 8px;");
    ui->verticalLayout_5->setContentsMargins(9,9,9,9);
    ui->verticalLayout_5->setSpacing(6);
    ui->txtLog->document()->setMaximumBlockCount(500);

    // 工作七优化：左侧交互面板独立滚动，右侧信号显示区自适应窗口
    if (ui->centralwidget && ui->leftPanel) {
        QHBoxLayout *hl = qobject_cast<QHBoxLayout*>(ui->centralwidget->layout());
        // Keep the 244 px group frames when the scrollbar occupies part of the 256 px column.
        class AcquisitionScrollArea final : public QScrollArea {
        public:
            using QScrollArea::QScrollArea;
            bool viewportEvent(QEvent *event) override {
                if (event->type() == QEvent::Resize && widget()) {
                    const int spare = qBound(0, viewport()->width() - 244, 12);
                    widget()->layout()->setContentsMargins(spare / 2, 6, spare - spare / 2, 6);
                    // Apply the new margins before the next paint when the scrollbar disappears.
                    widget()->layout()->activate();
                }
                return QScrollArea::viewportEvent(event);
            }
        };
        auto leftScroll = new AcquisitionScrollArea(ui->centralwidget);
        leftScroll->setObjectName("leftScrollArea");
        leftScroll->setWidgetResizable(true);
        leftScroll->setFrameShape(QFrame::NoFrame);
        leftScroll->setFixedWidth(256);
        // 左栏宽度固定，无需横向滚动
        leftScroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        int idx = hl ? hl->indexOf(ui->leftPanel) : -1;
        if (hl && idx >= 0) {
            hl->removeWidget(ui->leftPanel);
            hl->insertWidget(idx, leftScroll);
        }
        leftScroll->setWidget(ui->leftPanel);
    }

    ui->spnRefreshRate->setAlignment(Qt::AlignLeft);

    // GroupTabBar 占位（rebuildDynamicUI 会重建 tab 数量）
    m_groupTabBar = new QTabBar();
    m_groupTabBar->setExpanding(false);
    m_groupTabBar->setDrawBase(false);
    m_groupTabBar->setMinimumHeight(28);  // QTabBar 默认高度约 28-30px
    QHBoxLayout *groupBarLayout = qobject_cast<QHBoxLayout*>(ui->groupTabBarContainer->layout());
    if (groupBarLayout) {
        groupBarLayout->addWidget(m_groupTabBar);
    }
    m_fpga = new FpgaControlWorkspace(QCoreApplication::applicationDirPath()+"/fpga_control_config.json",
#ifdef MAINWINDOW_START_TEST_SEAM
        testFirmware ? std::static_pointer_cast<paf8::SerialTransport>(testFirmware) :
#endif
        std::make_shared<paf8::Win32SerialTransport>()
#ifdef MAINWINDOW_START_TEST_SEAM
        ,bool(testFirmware)
#else
        ,false
#endif
        ,paf8::enumerateSerialPorts, paimageSettingsPath());
    m_fpga->findChild<QWidget *>("fpgaLogActions")->setFixedHeight(ui->logActionsLayout->sizeHint().height());
    auto layout = ui->horizontalLayout;
    layout->setContentsMargins(0,0,0,0);
    layout->setSpacing(0);
    layout->insertWidget(0,m_fpga);
    layout->removeItem(ui->rightPanelLayout);
    auto display = new QWidget;
    display->setObjectName("acqDisplayPane");
    display->setMinimumWidth(300);
    ui->rightPanelLayout->setSizeConstraint(QLayout::SetNoConstraint);
    display->setLayout(ui->rightPanelLayout);
    m_rightSplitter = new QSplitter(Qt::Horizontal);
    m_rightSplitter->setObjectName("rightWorkspaceSplitter");
    m_rightSplitter->setHandleWidth(0);
    layout->addWidget(m_rightSplitter,1);
    m_rightSplitter->addWidget(display);
    m_rightSplitter->addWidget(m_fpga->side);
    m_rightSplitter->setChildrenCollapsible(false);
    m_rightSplitter->setStretchFactor(0,1);
    m_fpga->side->hide();
    m_sideToggle = new QToolButton;
    m_sideToggle->setObjectName("btnToggleFpgaSidePanel");
    m_sideToggle->setCheckable(true);
    m_sideToggle->setToolTip("切换控制详情侧面板 (Ctrl+Shift+B)");
    m_sideToggle->setShortcut(QKeySequence("Ctrl+Shift+B"));
    QPixmap icon(48,48);
    icon.fill(Qt::transparent);
    QPainter paint(&icon);
    paint.setPen(QPen(QColor("#58A6FF"),3));
    paint.drawRoundedRect(4,7,40,34,4,4);
    paint.fillRect(29,8,14,32,QColor("#58A6FF"));
    paint.end();
    m_sideToggle->setIcon(icon);
    connect(m_rightSplitter,&QSplitter::splitterMoved,this,[this]{
        m_sideWidth = qMax(360,m_fpga->side->width());
    });
    connect(m_sideToggle,&QToolButton::toggled,this,[this](bool open){
        m_fpga->side->setVisible(open);
        if (open) {
            auto applySideWidth = [this] {
                if (!m_sideToggle->isChecked() || !m_fpga->side->isVisible()) return;
                const int available = m_rightSplitter->contentsRect().width() - m_rightSplitter->handleWidth();
                if (available <= 0) return;
                const int side = qBound(360, m_sideWidth, qMax(360, available - 300));
                m_rightSplitter->setSizes({qMax(300,available-side),side});
            };
            if (m_rightSplitter->contentsRect().width() > 0 && m_fpga->side->isVisible()) applySideWidth();
            else QTimer::singleShot(0,this,applySideWidth);
        }
        QTimer::singleShot(0,this,&MainWindow::syncVisiblePlotsGeometry);
    });
    syncFpgaSidePanelTogglePlacement();
    m_placeholderPage = nullptr;
}

// =====================================================================
// rebuildDynamicUI — 根据 m_nCards 重建分组 Tab、图表、统计栏
// 监听期间不允许调用（isListening 时 spnNCards 已被禁用）
// =====================================================================
void MainWindow::rebuildDynamicUI()
{
    // ── 1. 清理旧的 Tab 和图表 ────────────────────────────────
    while (ui->tabWidget->count() > 0)
        ui->tabWidget->removeTab(0);

    // 清理旧 tile containers（从 grid 布局移除）
    for (int i = 0; i < MAX_CARDS; ++i) {
        for (int j = 0; j < 2; ++j) {
            if (m_tileContainers[i][j]) {
                ui->gridTileLayout->removeWidget(m_tileContainers[i][j]);
                m_tileContainers[i][j]->deleteLater();
                m_tileContainers[i][j] = nullptr;
            }
            // StackedWidget 若还在 tabWidget 里会被 removeTab 删除，这里只重置指针
            m_stackedWidgets[i][j] = nullptr;
            m_plotsPhase[i][j]     = nullptr;
            m_plotsFrequency[i][j] = nullptr;
            m_plotsSpectrum[i][j]  = nullptr;
            m_pkpkLabels[i][j]     = nullptr;
        }
    }

    // ── 2. 清理旧的 GroupTabBar ────────────────────────────────
    while (m_groupTabBar->count() > 0)
        m_groupTabBar->removeTab(0);

    // ── 3. 计算分组参数 ────────────────────────────────────────
    m_numGroups = (m_nCards + CARDS_PER_DISPLAY_GROUP - 1) / CARDS_PER_DISPLAY_GROUP;

    // 只有超过 1 个分组时才显示分组 Tab 栏
    if (ui->groupTabBarContainer) {
        bool showGroups = (m_numGroups > 1);
        ui->groupTabBarContainer->setVisible(showGroups);
        // 显式调用 show/hide 确保布局立即生效（setVisible 可能被布局缓存延迟应用）
        if (showGroups) {
            ui->groupTabBarContainer->show();
            m_groupTabBar->show();
        } else {
            ui->groupTabBarContainer->hide();
        }
        logDiagnosticMessage(QString("[分组] nCards=%1 groups=%2 show=%3")
                   .arg(m_nCards).arg(m_numGroups).arg(showGroups));
    }

    // ── 4. 为当前组的 4 张（或更少）卡创建 Tab + 图表 ────────────
    // 这里只为当前可见组（m_currentGroup）创建 Tab 和图表
    // 切组时由 updateGroupDisplay() 重新绑定（复用同一批图表，只更新标题）
    // 注意：为了简化内存管理，始终为最多 CARDS_PER_DISPLAY_GROUP 张卡创建图表槽位
    for (int card = 0; card < CARDS_PER_DISPLAY_GROUP; ++card) {
        for (int ch = 0; ch < 2; ++ch) {
            int globalCard = m_currentGroup * CARDS_PER_DISPLAY_GROUP + card;
            bool cardExists = (globalCard < m_nCards);
            QString tabName = cardExists
                // 与环形扫描参数设定的启用通道勾选框共用 ChannelNaming 的换算，
                // 两处命名必然逐位对应（本处是完整名 "卡1-通道A"）。
                ? ChannelNaming::channelFullName(globalCard * 2 + ch)
                : QString("--");

            // Tab 页
            QWidget *tabPage = new QWidget();
            QVBoxLayout *tabLayout = new QVBoxLayout(tabPage);
            tabLayout->setContentsMargins(0, 0, 0, 0);

            QStackedWidget *stack = new QStackedWidget();
            stack->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
            m_stackedWidgets[card][ch] = stack;

            // pk-pk 标签（放 stacked 外部，相位/频率模式均可见）
            m_pkpkLabels[card][ch] = new QLabel(QString("峰峰值: --"));
            m_pkpkLabels[card][ch]->setAlignment(Qt::AlignCenter);
            m_pkpkLabels[card][ch]->setFixedHeight(24);
            m_pkpkLabels[card][ch]->setProperty("pkpkLabel", true);

            // 第0页：相位图
            m_plotsPhase[card][ch] = new QCustomPlot();
            stack->addWidget(m_plotsPhase[card][ch]);

            // 第1页：瞬时频率
            QWidget *freqPage = new QWidget();
            freqPage->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
            QVBoxLayout *freqLayout = new QVBoxLayout(freqPage);
            freqLayout->setContentsMargins(2, 2, 2, 2);
            freqLayout->setSpacing(2);
            m_plotsFrequency[card][ch] = new QCustomPlot();
            freqLayout->addWidget(m_plotsFrequency[card][ch], 1);
            // 瞬时频率页：上方时域瞬时频率，下方频域幅值谱
            m_plotsSpectrum[card][ch] = new QCustomPlot();
            freqLayout->addWidget(m_plotsSpectrum[card][ch], 1);
            stack->addWidget(freqPage);

            tabLayout->addWidget(m_pkpkLabels[card][ch]);
            tabLayout->addWidget(stack, 1);
            ui->tabWidget->addTab(tabPage, tabName);

            // 平铺容器
            QWidget *tileContainer = new QWidget();
            QVBoxLayout *tileLayout = new QVBoxLayout(tileContainer);
            tileLayout->setSpacing(0);
            tileLayout->setContentsMargins(1, 1, 1, 1);

            QLabel *titleLabel = new QLabel(tabName);
            titleLabel->setAlignment(Qt::AlignCenter);
            titleLabel->setProperty("tileTitle", true);
            tileLayout->addWidget(titleLabel);
            tileLayout->addStretch();

            int row = (card * 2 + ch) / 4;
            int col = (card * 2 + ch) % 4;
            ui->gridTileLayout->addWidget(tileContainer, row, col);
            m_tileContainers[card][ch] = tileContainer;

            // 若该卡不存在（当前组不足4张），隐藏 Tab
            if (!cardExists) {
                ui->tabWidget->setTabVisible(card * 2 + ch, false);
                tileContainer->setVisible(false);
            }

            m_firstPlot[card][ch] = true;
        }
    }

    // ── 5. 重建 GroupTabBar ──────────────────────────────────
    for (int g = 0; g < m_numGroups; ++g) {
        int firstCard = g * CARDS_PER_DISPLAY_GROUP + 1;
        int lastCard  = std::min(firstCard + CARDS_PER_DISPLAY_GROUP - 1, m_nCards);
        m_groupTabBar->addTab(QString("第%1组").arg(g + 1));
        m_groupTabBar->setTabToolTip(g,
            QString("第%1组：卡%2 ~ 卡%3").arg(g + 1).arg(firstCard).arg(lastCard));
    }
    // 确保 GroupTabBar 本身可见
    m_groupTabBar->setVisible(m_numGroups > 0);

    // 窗口显示后修复 QTabBar 高度（容器可见但 tab 栏可能高度为 0）
    if (m_numGroups > 1 && ui->groupTabBarContainer) {
        QTimer::singleShot(100, this, [this]() {
            if (m_groupTabBar->height() < 10) {
                m_groupTabBar->setMinimumHeight(28);
                m_groupTabBar->updateGeometry();
                m_groupTabBar->adjustSize();
            }
            syncFpgaSidePanelTogglePlacement();
        });
    }

    // ── 6. 初始化图表样式（添加 graph、设置右键菜单等）──────────
    setupPlots();

    // ── 7. 重置当前组（防越界）并刷新显示 ──────────────────────
    if (m_currentGroup >= m_numGroups) m_currentGroup = 0;
    m_groupTabBar->setCurrentIndex(m_currentGroup);
    updateGroupDisplay(m_currentGroup);

    // ── 7.5 同步当前显示模式到新建的 stackedWidget ──────────────
    // loadSettings() 调用 onDisplayTypeChanged() 时 stackedWidget 还未创建，
    // 重建 UI 后必须重新应用一次，否则频率模式下 stack 停在相位页导致图表不可见
    onDisplayTypeChanged(ui->cmbDisplayType->currentIndex());
    onImagingModeChanged(ui->cmbImagingMode->currentIndex());

    // 平铺模式激活时：重建后重新应用平铺布局（新建 stack 需挂入 tile 容器，
    // 否则平铺页只剩空容器），并同步频域信号可见性（频域仅单通道窗口显示）
    if (m_isTileView)
        onTileViewToggled(true);

    syncFpgaSidePanelTogglePlacement();
    // ── 8. 更新网络信息标签 ────────────────────────────────────
    updateNetworkInfoLabels();

    // ── 9. 重置显示计数器 ─────────────────────────────────────
    for (int i = 0; i < MAX_CARDS; ++i) {
        m_displayCounter[i] = 0;
        for (int j = 0; j < 2; ++j)
            m_firstPlot[i][j] = true;
    }
}

// =====================================================================
// setupPlots — 初始化当前可见的 CARDS_PER_DISPLAY_GROUP 个图表样式
// =====================================================================
void MainWindow::setupPlots()
{
    // 应用当前图表的轴范围到所有同类图表，同时同步自适应坐标轴标志
    auto applyRangeToAll = [this](QCustomPlot *src, bool isFreq) {
        if (!src || !src->xAxis || !src->yAxis) return;
        QCPRange xr = src->xAxis->range();
        QCPRange yr = src->yAxis->range();
        // 查找当前图的 card/ch 索引
        int srcCard = -1, srcCh = -1;
        for (int c = 0; c < CARDS_PER_DISPLAY_GROUP && srcCard < 0; ++c) {
            for (int h = 0; h < 2; ++h) {
                QCustomPlot *p = isFreq ? m_plotsFrequency[c][h] : m_plotsPhase[c][h];
                if (p == src) { srcCard = c; srcCh = h; break; }
            }
        }
        for (int c = 0; c < CARDS_PER_DISPLAY_GROUP; ++c) {
            for (int h = 0; h < 2; ++h) {
                QCustomPlot *p = isFreq ? m_plotsFrequency[c][h] : m_plotsPhase[c][h];
                if (p && p != src && p->xAxis && p->yAxis) {
                    p->xAxis->setRange(xr);
                    p->yAxis->setRange(yr);
                    // 同步自适应坐标轴标志
                    if (srcCard >= 0 && srcCh >= 0)
                        m_autoRescalePlot[c][h] = m_autoRescalePlot[srcCard][srcCh];
                    p->replot(QCustomPlot::rpQueuedReplot);
                }
            }
        }
    };

    // 频率图/频域图共用右键菜单（与时域窗口一致：还原/自适应/设置范围/复制/应用到全部）
    auto attachPlotContextMenu = [this](QCustomPlot *plot, int card, int ch, bool isFreq) {
        plot->setContextMenuPolicy(Qt::CustomContextMenu);
        connect(plot, &QWidget::customContextMenuRequested, this,
                [this, plot, card, ch, isFreq](const QPoint &pos) {
            bool &autoFlag = isFreq
                ? m_autoRescalePlot[card][ch]
                : m_autoRescaleSpectrum[card][ch];
            QCPRange &savedX = isFreq
                ? m_savedXRange[card][ch]
                : m_savedSpectrumXRange[card][ch];
            QCPRange &savedY = isFreq
                ? m_savedYRange[card][ch]
                : m_savedSpectrumYRange[card][ch];
            QMenu menu(plot);
            QAction *actRestore = menu.addAction("还原视图");
            QAction *actAutoRescale = menu.addAction("自适应坐标轴");
            actAutoRescale->setCheckable(true);
            actAutoRescale->setChecked(autoFlag);
            menu.addSeparator();
            QAction *actSetRange = menu.addAction("设置坐标范围...");
            menu.addSeparator();
            QAction *actCopyClip = menu.addAction("复制到剪贴板");
            menu.addSeparator();
            QAction *actApplyAll = menu.addAction(isFreq ? "应用到所有频率图" : "应用到所有频域图");
            QAction *selected = menu.exec(plot->mapToGlobal(pos));
            if (selected == actRestore) { plot->rescaleAxes(); plot->replot(); }
            else if (selected == actAutoRescale) {
                bool wasAuto = autoFlag;
                autoFlag = actAutoRescale->isChecked();
                if (autoFlag) { plot->rescaleAxes(); plot->replot(); }
                else if (wasAuto) {
                    plot->xAxis->setRange(savedX);
                    plot->yAxis->setRange(savedY);
                    plot->replot();
                }
            }
            else if (selected == actCopyClip) { QApplication::clipboard()->setPixmap(plot->toPixmap()); }
            else if (selected == actSetRange) {
                if (autoFlag) { autoFlag = false; actAutoRescale->setChecked(false); }
                QDialog dlg(plot);
                dlg.setWindowTitle("设置坐标范围");
                QFormLayout *fl = new QFormLayout(&dlg);
                QDoubleSpinBox *xMin = new QDoubleSpinBox(); xMin->setRange(-1e9, 1e9);
                xMin->setValue(plot->xAxis->range().lower);
                QDoubleSpinBox *xMax = new QDoubleSpinBox(); xMax->setRange(-1e9, 1e9);
                xMax->setValue(plot->xAxis->range().upper);
                QDoubleSpinBox *yMin = new QDoubleSpinBox(); yMin->setRange(-1e9, 1e9);
                yMin->setValue(plot->yAxis->range().lower);
                QDoubleSpinBox *yMax = new QDoubleSpinBox(); yMax->setRange(-1e9, 1e9);
                yMax->setValue(plot->yAxis->range().upper);
                fl->addRow("X 轴最小值:", xMin);
                fl->addRow("X 轴最大值:", xMax);
                fl->addRow("Y 轴最小值:", yMin);
                fl->addRow("Y 轴最大值:", yMax);
                QDialogButtonBox *bb = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
                connect(bb, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
                connect(bb, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
                fl->addRow(bb);
                if (dlg.exec() == QDialog::Accepted) {
                    plot->xAxis->setRange(xMin->value(), xMax->value());
                    plot->yAxis->setRange(yMin->value(), yMax->value());
                    plot->replot();
                    savedX = plot->xAxis->range();
                    savedY = plot->yAxis->range();
                }
            }
            else if (selected == actApplyAll) {
                if (QMessageBox::question(plot, "确认",
                    QString("将当前 X/Y 范围应用到当前组的%1，是否继续？")
                        .arg(isFreq ? "所有频率图" : "所有频域图"),
                    QMessageBox::Yes | QMessageBox::No) == QMessageBox::Yes) {
                    QCPRange xr = plot->xAxis->range();
                    QCPRange yr = plot->yAxis->range();
                    for (int c = 0; c < CARDS_PER_DISPLAY_GROUP; ++c) {
                        for (int h = 0; h < 2; ++h) {
                            QCustomPlot *p = isFreq ? m_plotsFrequency[c][h] : m_plotsSpectrum[c][h];
                            if (!p || p == plot) continue;
                            p->xAxis->setRange(xr);
                            p->yAxis->setRange(yr);
                            if (isFreq) m_autoRescalePlot[c][h] = autoFlag;
                            else m_autoRescaleSpectrum[c][h] = autoFlag;
                            p->replot(QCustomPlot::rpQueuedReplot);
                        }
                    }
                }
            }
        });
    };

    for (int card = 0; card < CARDS_PER_DISPLAY_GROUP; ++card) {
        for (int ch = 0; ch < 2; ++ch) {
            if (!m_plotsPhase[card][ch] || !m_plotsFrequency[card][ch] ||
                !m_plotsSpectrum[card][ch]) continue;

            // 相位图 — Keysight 风格：深色背景 + 亮青色曲线
            QCustomPlot *phasePlot = m_plotsPhase[card][ch];
            phasePlot->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
            phasePlot->setMinimumSize(0, 0);
            phasePlot->setOpenGl(false);
            phasePlot->addGraph();
            // 曲线关闭抗锯齿 + 1px 画笔：信号铺满图框时（scalebar 小、长线段密集覆盖）
            // 抗锯齿逐像素混合的成本随绘制像素量暴涨，关闭后卡顿显著缓解
            phasePlot->graph(0)->setPen(QPen(QColor(0, 188, 255), 1.0));    // 亮青色 1px
            phasePlot->graph(0)->setAdaptiveSampling(true);
            phasePlot->graph(0)->setAntialiased(false);
            phasePlot->setNotAntialiasedElements(QCP::aeAxes | QCP::aeGrid | QCP::aePlottables);
            phasePlot->xAxis->setLabel("采样点");
            phasePlot->yAxis->setLabel("相位 (rad)");
            phasePlot->xAxis->setLabelColor(QColor(180, 180, 180));
            phasePlot->yAxis->setLabelColor(QColor(180, 180, 180));
            phasePlot->xAxis->setTickLabelColor(QColor(160, 160, 160));
            phasePlot->yAxis->setTickLabelColor(QColor(160, 160, 160));
            phasePlot->xAxis->setBasePen(QPen(QColor(80, 80, 80)));
            phasePlot->yAxis->setBasePen(QPen(QColor(80, 80, 80)));
            phasePlot->xAxis->setTickPen(QPen(QColor(60, 60, 60)));
            phasePlot->yAxis->setTickPen(QPen(QColor(60, 60, 60)));
            phasePlot->xAxis->setSubTickPen(QPen(QColor(90, 90, 90)));
            phasePlot->yAxis->setSubTickPen(QPen(QColor(90, 90, 90)));
            phasePlot->xAxis->setRange(0, 1024);
            phasePlot->yAxis->setRange(-M_PI, M_PI);
            phasePlot->setBackground(QBrush(QColor("#1C1F26")));
            phasePlot->axisRect()->setBackground(QBrush(QColor("#13161B")));
            // 多层次网格 —— Keysight/R&S 风格
            phasePlot->xAxis->grid()->setVisible(true);
            phasePlot->yAxis->grid()->setVisible(true);
            phasePlot->xAxis->grid()->setPen(QPen(QColor(255, 255, 255, 14), 0.5, Qt::SolidLine));
            phasePlot->yAxis->grid()->setPen(QPen(QColor(255, 255, 255, 14), 0.5, Qt::SolidLine));
            phasePlot->xAxis->grid()->setSubGridVisible(false);
            phasePlot->yAxis->grid()->setSubGridVisible(false);
            phasePlot->xAxis->grid()->setSubGridPen(QPen(QColor(68, 68, 68), 0.5, Qt::DotLine));
            phasePlot->yAxis->grid()->setSubGridPen(QPen(QColor(68, 68, 68), 0.5, Qt::DotLine));
            phasePlot->xAxis->grid()->setZeroLinePen(QPen(QColor(140, 140, 140), 1.0, Qt::DashLine));
            phasePlot->yAxis->grid()->setZeroLinePen(QPen(QColor(140, 140, 140), 1.0, Qt::DashLine));
            phasePlot->setInteractions(QCP::iRangeDrag | QCP::iRangeZoom);
            phasePlot->setContextMenuPolicy(Qt::CustomContextMenu);
            connect(phasePlot, &QWidget::customContextMenuRequested, this, [this, phasePlot, card, ch, applyRangeToAll](const QPoint &pos) {
                QMenu menu(phasePlot);
                QAction *actRestore = menu.addAction("还原视图");
                QAction *actAutoRescale = menu.addAction("自适应坐标轴");
                actAutoRescale->setCheckable(true);
                actAutoRescale->setChecked(m_autoRescalePlot[card][ch]);
                menu.addSeparator();
                QAction *actSetRange = menu.addAction("设置坐标范围...");
                menu.addSeparator();
                QAction *actCopyClip = menu.addAction("复制到剪贴板");
                menu.addSeparator();
                QAction *actApplyAll = menu.addAction("应用到所有相位图");
                QAction *selected = menu.exec(phasePlot->mapToGlobal(pos));
                if (selected == actRestore) { phasePlot->rescaleAxes(); phasePlot->replot(); }
                else if (selected == actAutoRescale) {
                    bool wasAuto = m_autoRescalePlot[card][ch];
                    m_autoRescalePlot[card][ch] = actAutoRescale->isChecked();
                    if (m_autoRescalePlot[card][ch]) {
                        phasePlot->rescaleAxes(); phasePlot->replot();
                    } else if (wasAuto) {
                        phasePlot->xAxis->setRange(m_savedXRange[card][ch]);
                        phasePlot->yAxis->setRange(m_savedYRange[card][ch]);
                        phasePlot->replot();
                    }
                }
                else if (selected == actCopyClip) { QApplication::clipboard()->setPixmap(phasePlot->toPixmap()); }
                else if (selected == actSetRange) {
                    // 自动取消自适应（如果开启），一步弹出对话框
                    if (m_autoRescalePlot[card][ch]) {
                        m_autoRescalePlot[card][ch] = false;
                        actAutoRescale->setChecked(false);
                    }
                    // 设置坐标范围对话框（同时设 X/Y）
                    QDialog dlg(phasePlot);
                    dlg.setWindowTitle("设置坐标范围");
                    QFormLayout *fl = new QFormLayout(&dlg);
                    QDoubleSpinBox *xMin = new QDoubleSpinBox(); xMin->setRange(-1e9, 1e9);
                    xMin->setValue(phasePlot->xAxis->range().lower);
                    QDoubleSpinBox *xMax = new QDoubleSpinBox(); xMax->setRange(-1e9, 1e9);
                    xMax->setValue(phasePlot->xAxis->range().upper);
                    QDoubleSpinBox *yMin = new QDoubleSpinBox(); yMin->setRange(-1e9, 1e9);
                    yMin->setValue(phasePlot->yAxis->range().lower);
                    QDoubleSpinBox *yMax = new QDoubleSpinBox(); yMax->setRange(-1e9, 1e9);
                    yMax->setValue(phasePlot->yAxis->range().upper);
                    fl->addRow("X 轴最小值:", xMin);
                    fl->addRow("X 轴最大值:", xMax);
                    fl->addRow("Y 轴最小值:", yMin);
                    fl->addRow("Y 轴最大值:", yMax);
                    QDialogButtonBox *bb = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
                    connect(bb, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
                    connect(bb, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
                    fl->addRow(bb);
                    if (dlg.exec() == QDialog::Accepted) {
                        phasePlot->xAxis->setRange(xMin->value(), xMax->value());
                        phasePlot->yAxis->setRange(yMin->value(), yMax->value());
                        phasePlot->replot();
                        m_savedXRange[card][ch] = phasePlot->xAxis->range();
                        m_savedYRange[card][ch] = phasePlot->yAxis->range();
                    }
                }
                else if (selected == actApplyAll) {
                    if (QMessageBox::question(phasePlot, "确认",
                        "将当前 X/Y 范围应用到当前组的所有相位图，是否继续？",
                        QMessageBox::Yes | QMessageBox::No) == QMessageBox::Yes) {
                        applyRangeToAll(phasePlot, false);
                    }
                }
            });
            phasePlot->replot();
            attachAxisEdit(phasePlot, card, ch, false);   // 坐标轴数字可编辑

            // 时域/频域双窗口统一样式（深色背景 + 统一坐标轴/网格配色）。
            // 两图均强制软件渲染：瞬时频率图若启用 OpenGL，其缓冲可能超出
            // 控件区域、延伸到下方频域窗口并被其遮挡，导致时域窗口下半不可见。
            auto applySignalWindowStyle = [](QCustomPlot *plot, const QColor &curveColor) {
                plot->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Ignored);
                plot->setMinimumSize(0, 0);
                plot->setOpenGl(false);
                plot->addGraph();
                // 曲线关闭抗锯齿 + 1px 画笔：绘制成本随被绘制像素量线性下降，
                // scalebar 小时信号铺满图框的密集绘制不再拖慢刷新
                plot->graph(0)->setPen(QPen(curveColor, 1.0));
                plot->graph(0)->setAdaptiveSampling(true);
                plot->graph(0)->setAntialiased(false);
                plot->setNotAntialiasedElements(QCP::aeAxes | QCP::aeGrid | QCP::aePlottables);
                plot->xAxis->setLabelColor(QColor(180, 180, 180));
                plot->yAxis->setLabelColor(QColor(180, 180, 180));
                plot->xAxis->setTickLabelColor(QColor(160, 160, 160));
                plot->yAxis->setTickLabelColor(QColor(160, 160, 160));
                plot->xAxis->setBasePen(QPen(QColor(80, 80, 80)));
                plot->yAxis->setBasePen(QPen(QColor(80, 80, 80)));
                plot->xAxis->setTickPen(QPen(QColor(60, 60, 60)));
                plot->yAxis->setTickPen(QPen(QColor(60, 60, 60)));
                plot->xAxis->setSubTickPen(QPen(QColor(90, 90, 90)));
                plot->yAxis->setSubTickPen(QPen(QColor(90, 90, 90)));
                plot->setBackground(QBrush(QColor("#1C1F26")));
                plot->axisRect()->setBackground(QBrush(QColor("#13161B")));
                plot->xAxis->grid()->setVisible(true);
                plot->yAxis->grid()->setVisible(true);
                plot->xAxis->grid()->setPen(QPen(QColor(255, 255, 255, 14), 0.5, Qt::SolidLine));
                plot->yAxis->grid()->setPen(QPen(QColor(255, 255, 255, 14), 0.5, Qt::SolidLine));
                plot->xAxis->grid()->setSubGridVisible(false);
                plot->yAxis->grid()->setSubGridVisible(false);
                plot->xAxis->grid()->setSubGridPen(QPen(QColor(68, 68, 68), 0.5, Qt::DotLine));
                plot->yAxis->grid()->setSubGridPen(QPen(QColor(68, 68, 68), 0.5, Qt::DotLine));
                plot->xAxis->grid()->setZeroLinePen(QPen(QColor(140, 140, 140), 1.0, Qt::DashLine));
                plot->yAxis->grid()->setZeroLinePen(QPen(QColor(140, 140, 140), 1.0, Qt::DashLine));
                plot->setInteractions(QCP::iRangeDrag | QCP::iRangeZoom);
            };

            // 上方时域瞬时频率图 — 暖橙曲线
            QCustomPlot *freqPlot = m_plotsFrequency[card][ch];
            applySignalWindowStyle(freqPlot, QColor(255, 170, 0));
            freqPlot->xAxis->setLabel("采样点");
            freqPlot->yAxis->setLabel("瞬时频率 (kHz)");
            freqPlot->xAxis->setRange(0, 1024);
            freqPlot->yAxis->setRange(0, 500);
            attachPlotContextMenu(freqPlot, card, ch, true);
            freqPlot->replot();
            attachAxisEdit(freqPlot, card, ch, false);     // 坐标轴数字可编辑

            // 下方频域幅值谱图 — 亮绿色曲线，样式与上方完全统一
            QCustomPlot *specPlot = m_plotsSpectrum[card][ch];
            applySignalWindowStyle(specPlot, QColor(120, 220, 120));
            specPlot->xAxis->setLabel("频率 (MHz)");
            specPlot->yAxis->setLabel("幅值");
            specPlot->xAxis->setRange(0, 1);
            specPlot->yAxis->setRange(0, 1);
            attachPlotContextMenu(specPlot, card, ch, false);
            specPlot->replot();
            attachAxisEdit(specPlot, card, ch, true);      // 坐标轴数字可编辑

            // 时域/频域两图 y 轴对齐：共享左边距组，坐标范围数字位数不同时
            // 信号区（轴矩形）仍保持相同的左边界，纵向排列的曲线区域对齐
            QCPMarginGroup *yMargin = new QCPMarginGroup(freqPlot);
            freqPlot->axisRect()->setMarginGroup(QCP::msLeft, yMargin);
            specPlot->axisRect()->setMarginGroup(QCP::msLeft, yMargin);
        }
    }

    // 颜色图（通道数随 nCards 变化）
    int numChannels = m_nCards * 2;  // 每卡2通道
    int numSamples  = 1024;
    m_colorMapPlot->setOpenGl(false); // 延迟到 showEvent 布局完成后开启
    m_colorMapPlot->setNotAntialiasedElements(QCP::aeAll);
    if (!m_colorMap) {
        m_colorMap = new QCPColorMap(m_colorMapPlot->xAxis, m_colorMapPlot->yAxis);
    }
    m_colorMap->data()->setSize(numSamples, numChannels);
    m_colorMap->data()->setRange(QCPRange(0, numSamples-1), QCPRange(0, numChannels-1));
    for (int x = 0; x < numSamples; ++x)
        for (int y = 0; y < numChannels; ++y)
            m_colorMap->data()->setCell(x, y, 0.0);
    QCPColorGradient gradient;
    gradient.setColorStopAt(0.0, QColor(0, 0, 0));
    gradient.setColorStopAt(1.0, QColor(255, 255, 255));
    // NaN/Inf 帧数据不参与色值映射（避免 QCPColorGradient::colorize 越界）
    gradient.setNanHandling(QCPColorGradient::nhLowestColor);
    m_colorMap->setGradient(gradient);
    m_settingColorRange = true;
    m_colorMap->setDataRange(QCPRange(0, 500));
    m_settingColorRange = false;
    m_colorMap->setInterpolate(true);
    m_colorMap->setTightBoundary(false);
    if (!m_colorScale) {
        m_colorScale = new QCPColorScale(m_colorMapPlot);
        m_colorMapPlot->plotLayout()->addElement(0, 1, m_colorScale);
        m_colorScale->setType(QCPAxis::atRight);
        m_colorScale->setLabel("频率 (kHz)");
        m_colorMap->setColorScale(m_colorScale);
        // setColorScale 会把地图渐变覆盖为色标默认 gpCold，重新应用项目灰度渐变
        m_colorScale->setGradient(gradient);
        m_colorMap->setGradient(gradient);
        // 用户拖拽色条后自动持久化
        connect(m_colorScale->axis(), qOverload<const QCPRange &>(&QCPAxis::rangeChanged),
                this, [this](const QCPRange &newRange) {
            if (m_settingColorRange) return;  // 程序设置，忽略
            if (m_imagingEnabled) {
                m_pixelColorRange = newRange;
            } else {
                m_freqColorRange = newRange;
            }
            saveSettings();
        });
    }
    m_colorMapPlot->xAxis->setLabel("采样点");
    m_colorMapPlot->yAxis->setLabel("通道编号");
    m_colorMapPlot->xAxis->setLabelColor(QColor(180, 180, 180));
    m_colorMapPlot->yAxis->setLabelColor(QColor(180, 180, 180));
    m_colorMapPlot->xAxis->setTickLabelColor(QColor(160, 160, 160));
    m_colorMapPlot->yAxis->setTickLabelColor(QColor(160, 160, 160));
    m_colorMapPlot->xAxis->setBasePen(QPen(QColor(80, 80, 80)));
    m_colorMapPlot->yAxis->setBasePen(QPen(QColor(80, 80, 80)));
    m_colorMapPlot->xAxis->setTickPen(QPen(QColor(60, 60, 60)));
    m_colorMapPlot->yAxis->setTickPen(QPen(QColor(60, 60, 60)));
    m_colorMapPlot->xAxis->setRange(0, numSamples-1);
    m_colorMapPlot->yAxis->setRange(-0.5, numChannels-0.5);
    m_colorScale->axis()->setTickLabelColor(QColor(180, 180, 180));
    m_colorScale->axis()->setBasePen(QPen(QColor(80, 80, 80)));
    m_colorScale->axis()->setLabelColor(QColor(180, 180, 180));
    QVector<double> yTicks;
    QVector<QString> yLabels;
    for (int i = 0; i < numChannels; ++i) {
        yTicks << i;
        yLabels << QString("卡%1-%2").arg(i/2+1).arg(i%2==0?'A':'B');
    }
    QSharedPointer<QCPAxisTickerText> textTicker(new QCPAxisTickerText);
    textTicker->addTicks(yTicks, yLabels);
    m_colorMapPlot->yAxis->setTicker(textTicker);
    m_colorMapPlot->setBackground(QBrush(QColor(30, 30, 30)));
    // 颜色图多层次网格
    m_colorMapPlot->xAxis->grid()->setVisible(true);
    m_colorMapPlot->yAxis->grid()->setVisible(true);
    m_colorMapPlot->xAxis->grid()->setPen(QPen(QColor(85, 85, 85), 0.5, Qt::SolidLine));
    m_colorMapPlot->yAxis->grid()->setPen(QPen(QColor(85, 85, 85), 0.5, Qt::SolidLine));
    m_colorMapPlot->xAxis->grid()->setSubGridVisible(true);
    m_colorMapPlot->yAxis->grid()->setSubGridVisible(true);
    m_colorMapPlot->xAxis->grid()->setSubGridPen(QPen(QColor(68, 68, 68), 0.5, Qt::DotLine));
    m_colorMapPlot->yAxis->grid()->setSubGridPen(QPen(QColor(68, 68, 68), 0.5, Qt::DotLine));
    m_colorMapPlot->setInteractions(QCP::iRangeDrag | QCP::iRangeZoom);

    // ══ 颜色图右键菜单（Keysight/R&S 风格）══════════════════════════
    m_colorMapPlot->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(m_colorMapPlot, &QWidget::customContextMenuRequested,
            this, [this](const QPoint &pos) {
        QMenu menu(m_colorMapPlot);

        QAction *actSave = menu.addAction("保存图片...");
        menu.addSeparator();
        QAction *actCopyClip = menu.addAction("复制到剪贴板");
        menu.addSeparator();
        QAction *actSetColorRange = menu.addAction("设置色条范围...");
        QAction *actAutoRange = menu.addAction("自适应数据范围");
        QAction *actResetView = menu.addAction("还原视图");

        QAction *selected = menu.exec(m_colorMapPlot->mapToGlobal(pos));
        if (selected == actSave) {
            QString fn = QFileDialog::getSaveFileName(m_colorMapPlot, "保存图片",
                "imaging.png", "PNG (*.png);;BMP (*.bmp);;JPG (*.jpg)");
            if (!fn.isEmpty()) {
                if (fn.endsWith(".png", Qt::CaseInsensitive)) m_colorMapPlot->savePng(fn);
                else if (fn.endsWith(".bmp", Qt::CaseInsensitive)) m_colorMapPlot->saveBmp(fn);
                else if (fn.endsWith(".jpg", Qt::CaseInsensitive)) m_colorMapPlot->saveJpg(fn);
            }
        } else if (selected == actCopyClip) {
            QApplication::clipboard()->setPixmap(m_colorMapPlot->toPixmap());
        } else if (selected == actSetColorRange) {
            // 设置色条范围对话框
            QDialog dlg(m_colorMapPlot);
            dlg.setWindowTitle("设置色条范围");
            QFormLayout *fl = new QFormLayout(&dlg);
            QDoubleSpinBox *minSp = new QDoubleSpinBox(); minSp->setRange(-1e9, 1e9);
            minSp->setValue(m_colorMap->dataRange().lower);
            QDoubleSpinBox *maxSp = new QDoubleSpinBox(); maxSp->setRange(-1e9, 1e9);
            maxSp->setValue(m_colorMap->dataRange().upper);
            fl->addRow("最小值:", minSp);
            fl->addRow("最大值:", maxSp);
            QDialogButtonBox *bb = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
            connect(bb, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
            connect(bb, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
            fl->addRow(bb);
            if (dlg.exec() == QDialog::Accepted) {
                QCPRange manualRng(minSp->value(), maxSp->value());
                m_settingColorRange = true;
                m_colorMap->setDataRange(manualRng);
                m_colorScale->axis()->setRange(manualRng);
                m_settingColorRange = false;
                m_colorMapPlot->replot(QCustomPlot::rpQueuedReplot);
                // 按实际数据显示类型保存（成像中=像素，停止=频率）
                if (m_imagingEnabled) {
                    m_pixelColorRange = manualRng;
                } else {
                    m_freqColorRange = manualRng;
                }
                saveSettings();
            }
        } else if (selected == actAutoRange) {
            if (m_colorMap && m_colorMap->data()) {
                double minVal = std::numeric_limits<double>::max();
                double maxVal = std::numeric_limits<double>::lowest();
                int ksz = m_colorMap->data()->keySize();
                int vsz = m_colorMap->data()->valueSize();
                bool hasFinite = false;
                for (int ky = 0; ky < ksz; ++ky)
                    for (int vz = 0; vz < vsz; ++vz) {
                        double v = m_colorMap->data()->cell(ky, vz);
                        if (std::isfinite(v)) {
                            if (v < minVal) minVal = v;
                            if (v > maxVal) maxVal = v;
                            hasFinite = true;
                        }
                    }
                if (hasFinite && maxVal > minVal) {
                    QCPRange autoRng(minVal, maxVal);
                    m_settingColorRange = true;
                    m_colorMap->setDataRange(autoRng);
                    m_colorScale->axis()->setRange(autoRng);
                    m_settingColorRange = false;
                    m_colorMapPlot->replot(QCustomPlot::rpQueuedReplot);
                    // 按实际数据显示类型保存（成像中=像素，停止=频率）
                    if (m_imagingEnabled) {
                        m_pixelColorRange = autoRng;
                    } else {
                        m_freqColorRange = autoRng;
                    }
                    saveSettings();
                } else {
                    logDiagnosticMessage(QString("[色条] 自适应跳过: hasFinite=%1 min=%2 max=%3")
                               .arg(hasFinite).arg(minVal, 0, 'g', 4).arg(maxVal, 0, 'g', 4));
                }
            }
        } else if (selected == actResetView) {
            if (m_colorMap) {
                int w = m_colorMap->data()->keySize();
                int h = m_colorMap->data()->valueSize();
                m_colorMapPlot->xAxis->setRange(0, w - 1);
                m_colorMapPlot->yAxis->setRange(-0.5, h - 0.5);
                m_colorMapPlot->replot(QCustomPlot::rpQueuedReplot);
            }
        }
    });

    m_colorMapPlot->replot();

    syncVisiblePlotsGeometry();
}

void MainWindow::recreatePlots()
{
    // 删除所有现有的图表
    for (int card = 0; card < CARDS_PER_DISPLAY_GROUP; ++card) {
        for (int ch = 0; ch < 2; ++ch) {
            if (m_plotsPhase[card][ch]) {
                delete m_plotsPhase[card][ch];
                m_plotsPhase[card][ch] = nullptr;
            }
            if (m_plotsFrequency[card][ch]) {
                delete m_plotsFrequency[card][ch];
                m_plotsFrequency[card][ch] = nullptr;
            }
            if (m_plotsSpectrum[card][ch]) {
                delete m_plotsSpectrum[card][ch];
                m_plotsSpectrum[card][ch] = nullptr;
            }
        }
    }
    
    // 删除颜色图
    if (m_colorMapPlot) {
        delete m_colorMapPlot;
        m_colorMapPlot = nullptr;
    }
    
    // 重新创建所有图表
    setupPlots();
    
    // 同步几何布局
    syncVisiblePlotsGeometry();
}

void MainWindow::syncVisiblePlotsGeometry()
{
    auto syncPlot = [](QCustomPlot *plot) {
        if (!plot) return;
        // 隐藏态（后台 Tab / 被隐藏的频域图）不参与重绘：省去无谓的同步 replot，
        // 待其重新可见时由 paintEvent 依据脏标记自动重绘
        if (!plot->isVisible()) return;
        
        // 确保widget已完成布局
        plot->ensurePolished();
        plot->updateGeometry();
        
        // 获取当前widget的实际大小
        QSize currentSize = plot->size();
        
        // 如果是OpenGL模式，强制设置正确的viewport大小
        if (plot->openGl()) {
            // 强制设置viewport为当前widget大小
            plot->setViewport(QRect(0, 0, currentSize.width(), currentSize.height()));
            // 使用立即刷新确保OpenGL缓冲区正确更新
            plot->replot(QCustomPlot::rpImmediateRefresh);
        } else {
            plot->replot(QCustomPlot::rpQueuedReplot);
        }
    };

    syncPlot(m_colorMapPlot);
    for (int card = 0; card < CARDS_PER_DISPLAY_GROUP; ++card) {
        for (int ch = 0; ch < 2; ++ch) {
            syncPlot(m_plotsPhase[card][ch]);
            syncPlot(m_plotsFrequency[card][ch]);
            syncPlot(m_plotsSpectrum[card][ch]);
        }
    }
}

// =====================================================================
// createConnections
// =====================================================================
void MainWindow::createConnections()
{
    connect(ui->btnStartListen,  &QPushButton::clicked, this, &MainWindow::onStartListenClicked);
    connect(ui->btnConfig,       &QPushButton::clicked, this,
            [this]() { onConfigParamsClicked(false); });
    connect(ui->btnStartMeasure, &QPushButton::clicked, this, &MainWindow::onStartMeasureClicked);
    connect(ui->btnExportDiagnostic, &QPushButton::clicked,
            this, &MainWindow::onExportDiagnosticClicked);
    connect(ui->btnSelectDir,    &QPushButton::clicked, this, &MainWindow::onSelectDirClicked);
    connect(ui->btnToggleSave,   &QPushButton::clicked, this, &MainWindow::onToggleSaveClicked);
    connect(ui->chkAutoSave,     &QCheckBox::toggled,   this, &MainWindow::onAutoSaveToggled);
    connect(ui->chkEnableDisplay, &QCheckBox::toggled,  this, &MainWindow::onEnableDisplayToggled);
    QCheckBox *chkTileView = ui->grpDisplay->findChild<QCheckBox*>("chkTileView");
    if (chkTileView)
        connect(chkTileView, &QCheckBox::toggled, this, &MainWindow::onTileViewToggled);
    // 单通道模式切通道 tab：立即刷新新前台通道，不等下一个刷新周期，
    // 避免后台转前台时信号长时间停留在旧数据
    connect(ui->tabWidget, &QTabWidget::currentChanged, this, [this](int) {
        if (m_isTileView) return;
        m_forceRefreshOnce = true;
        QTimer::singleShot(0, this, [this]() { onDisplayRefresh(); });
    });
    connect(ui->cmbDisplayType, static_cast<void(QComboBox::*)(int)>(&QComboBox::currentIndexChanged),
            this, &MainWindow::onDisplayTypeChanged);
    connect(ui->spnRefreshRate, static_cast<void(QSpinBox::*)(int)>(&QSpinBox::valueChanged),
            this, [this](int value) {
                onRefreshRateChanged(value);
                saveSettings();
            });
    connect(m_groupTabBar, &QTabBar::currentChanged, this, &MainWindow::onGroupTabChanged);
}

void MainWindow::onExportDiagnosticClicked()
{
    auto *recorder = DiagnosticRecorder::instance();
    if (!recorder) {
        QMessageBox::warning(this, QStringLiteral("导出诊断日志"),
                             QStringLiteral("诊断日志服务尚未初始化。"));
        return;
    }

    DiagnosticExportDialog dialog(recorder->runId(), recorder->runDirectory(), this);
    if (dialog.exec() != QDialog::Accepted) return;

    const DiagnosticExportDialog::Selection selected = dialog.selection();
    const QString requestedPath = selected.targetPath;
    if (requestedPath.trimmed().isEmpty()) {
        QMessageBox::warning(this, QStringLiteral("导出诊断日志"),
                             QStringLiteral("请选择有效的 ZIP 保存位置。"));
        return;
    }

    recordDiagnosticAction(QStringLiteral("diagnostic_export"),
                           {{QStringLiteral("targetPath"), requestedPath},
                            {QStringLiteral("requestedStartTime"), selected.startTime.toString(Qt::ISODateWithMs)},
                            {QStringLiteral("requestedEndTime"), selected.endTime.toString(Qt::ISODateWithMs)}});

    auto request = recorder->registerTimeWindowRequest(selected.startTime, selected.endTime, selected.note);

    statusBar()->showMessage(QStringLiteral("正在后台导出诊断日志…"), 3000);
    const QPointer<MainWindow> guard(this);
    auto *watcher = new QFutureWatcher<DiagnosticRecorder::ExportResult>();
    connect(watcher,
            &QFutureWatcher<DiagnosticRecorder::ExportResult>::finished,
            [watcher, guard]() {
                const DiagnosticRecorder::ExportResult result = watcher->result();
                watcher->deleteLater();
                if (!guard) return;

                if (!result.success) {
                    QMessageBox::warning(guard,
                                         QStringLiteral("导出诊断日志失败"),
                                         result.error.isEmpty()
                                             ? QStringLiteral("未知导出错误")
                                             : result.error);
                    return;
                }

                QString details = QStringLiteral("诊断日志已导出：\n%1")
                                      .arg(result.targetPath);
                if (result.noRecords)
                    details += QStringLiteral("\n\n该时间段没有日志。");
                if (!result.truncationReasons.isEmpty()) {
                    details += QStringLiteral("\n\n提示：导出包含以下记录完整性说明：\n• ")
                               + result.truncationReasons.join(QStringLiteral("\n• "));
                }
                QMessageBox box(QMessageBox::Information,
                                QStringLiteral("导出诊断日志"), details,
                                QMessageBox::NoButton, guard);
                QPushButton *openButton = box.addButton(QStringLiteral("打开目录"),
                                                        QMessageBox::AcceptRole);
                box.addButton(QStringLiteral("关闭"), QMessageBox::RejectRole);
                box.exec();
                if (box.clickedButton() == openButton)
                    QDesktopServices::openUrl(
                        QUrl::fromLocalFile(QFileInfo(result.targetPath).absolutePath()));
                guard->statusBar()->showMessage(
                    QStringLiteral("诊断日志导出完成：%1").arg(result.targetPath), 8000);
            });
    watcher->setFuture(QtConcurrent::run(
        [request = std::move(request), requestedPath]() mutable {
            auto pending = std::move(request);
            return DiagnosticRecorder::exportTimeWindow(pending, uniqueDiagnosticZipPath(requestedPath));
    }));
}

// =====================================================================
// 开始 / 停止监听
// =====================================================================
void MainWindow::onStartListenClicked()
{
    if (m_isListening) cancelAutoReturn("停止监听");
    if (!m_isListening) {
        // 扫描进行中，忽略重复点击
        if (m_scanning) return;
        m_diagnosticListenId = QUuid::createUuid().toString(QUuid::WithoutBraces);
        recordDiagnosticAction(QStringLiteral("listen_button"),
                               {{QStringLiteral("phase"), QStringLiteral("start")},
                                {QStringLiteral("scanBaseIP"), m_scanBaseIP},
                                {QStringLiteral("scanIPCount"), m_scanIPCount}});
        recordAcquisitionSnapshot({}, QStringLiteral("listen_button"));
        logMessage("开始网络监听...");

        // ══ 固定目标 IP（--target-ips）：跳过网段扫描直接监听 ══
        if (!g_targetIPs.isEmpty()) {
            QVector<QString> ips;
            for (const QString &ip : g_targetIPs) ips << ip;
            logMessage(QString("使用固定目标 IP 启动监听：%1").arg(ips.join(", ")));
            startListeningWithIPs(ips, QStringLiteral("explicit_target_ips"));
            return;
        }

        // ══ CONFIG-ACK 动态发现（后台线程；只有本次会话内返回 60 字节
        // CONFIG 确认的候选 IP 才能成为采集卡，ICMP/ARP 仅作诊断证据）══
        logMessage(QString("开始动态发现：候选 %1 起 %2 个地址（ICMP/ARP 可达仅作诊断，采集卡身份以 60 字节 CONFIG 确认为准）")
                   .arg(m_scanBaseIP).arg(m_scanIPCount));
        m_scanning = true;
        ui->btnStartListen->setEnabled(false);
        setBtnText(ui->btnStartListen, "正在发现采集卡...");
        // 发现参数在点击时取一次不可变快照；发现期间锁定相关参数控件
        ui->edtDataTime->setEnabled(false);
        ui->edtADelay->setEnabled(false);
        ui->edtBDelay->setEnabled(false);

        paimage::DiscoveryOptions options;
        options.baseIP = m_scanBaseIP;
        options.candidateCount = m_scanIPCount;
        options.localBindIP = m_localBindIP;
        options.expectedCardCount = m_nCards;
        options.configDurationNs = ui->edtDataTime->text().toInt();
        options.delayANs = ui->edtADelay->text().toInt();
        options.delayBNs = ui->edtBDelay->text().toInt();
        options.discoveryId = QUuid::createUuid().toString(QUuid::WithoutBraces);
        {
            QSettings discoverySettings(paimageSettingsPath(), QSettings::IniFormat);
            options.ackWindowMs = discoverySettings.value("Discovery/AckWindowMs", 2000).toInt();
            options.maxAttempts = discoverySettings.value("Discovery/MaxAttempts", 5).toInt();
            options.finalGraceMs = discoverySettings.value("Discovery/FinalGraceMs", 500).toInt();
            options.icmpTimeoutMs = discoverySettings.value("Discovery/IcmpTimeoutMs", 150).toInt();
        }
        QString normalizationNote;
        options = paimage::sanitizeDiscoveryOptions(options, &normalizationNote);
        if (!normalizationNote.isEmpty())
            logMessage(QString("发现参数已规范化：%1").arg(normalizationNote));
        logMessage(QString("发现参数：ACK 窗口 %1ms × 最多 %2 轮，末轮宽限 %3ms"
                           "（总等待上限约 %4 s，确认满 %5 张卡即提前结束）")
                       .arg(options.ackWindowMs).arg(options.maxAttempts)
                       .arg(options.finalGraceMs)
                       .arg((options.ackWindowMs * options.maxAttempts + options.finalGraceMs) / 1000.0,
                            0, 'f', 1)
                       .arg(options.expectedCardCount));

        // 后台发现只接收值快照与取消标志；完成后由 QFutureWatcher 回到 UI。
        // QPointer 使窗口在发现完成前关闭时直接丢弃回调，避免访问悬空 this。
        m_activeDiscoveryId = options.discoveryId;
        m_discoveryCancel = std::make_shared<std::atomic<bool>>(false);
        const paimage::DiscoveryOptions optionsSnapshot = options;
        const auto cancelFlag = m_discoveryCancel;
        const QString activeDiscoveryId = m_activeDiscoveryId;
        const QPointer<MainWindow> guard(this);
        auto *watcher = new QFutureWatcher<paimage::DiscoveryResult>(this);
        connect(watcher,
                &QFutureWatcher<paimage::DiscoveryResult>::finished,
                this,
                [guard, watcher, activeDiscoveryId, cancelFlag]() {
                    const paimage::DiscoveryResult result = watcher->result();
                    watcher->deleteLater();
                    if (!guard) return;
                    MainWindow *window = guard.data();
                    window->m_scanning = false;
                    window->ui->edtDataTime->setEnabled(true);
                    window->ui->edtADelay->setEnabled(true);
                    window->ui->edtBDelay->setEnabled(true);
                    const auto restoreButton = [window]() {
                        setBtnText(window->ui->btnStartListen, "开始监听");
                        window->ui->btnStartListen->setProperty("state", QVariant());
                        window->ui->btnStartListen->style()->unpolish(window->ui->btnStartListen);
                        window->ui->btnStartListen->style()->polish(window->ui->btnStartListen);
                        window->ui->btnStartListen->setEnabled(true);
                    };
                    // 旧发现会话的迟到结果不得覆盖新会话状态
                    if (!paimage::canApplyDiscoveryResult(window->isEnabled(),
                                                          activeDiscoveryId, result)) {
                        if (window->isEnabled()) restoreButton();
                        return;
                    }
                    window->m_activeDiscoveryId.clear();
                    if (!result.error.isEmpty()) {
                        window->logMessage(QString("❌ 动态发现失败：%1（未修改卡数）")
                                               .arg(result.error));
                        restoreButton();
                        return;
                    }
                    if (result.cancelled) {
                        restoreButton();
                        return;
                    }
                    int excludedLocal = 0, timedOut = 0, sendFailed = 0;
                    for (const auto &candidate : result.candidates) {
                        if (candidate.state == paimage::DiscoveryCandidateState::ExcludedLocal)
                            ++excludedLocal;
                        else if (candidate.state == paimage::DiscoveryCandidateState::TimedOut)
                            ++timedOut;
                        else if (candidate.state == paimage::DiscoveryCandidateState::SendFailed)
                            ++sendFailed;
                    }
                    window->logMessage(
                        QString("发现结果：候选 %1 个，本机地址排除 %2 个，CONFIG 已确认采集卡 %3 张，"
                                "超时 %4 个，发送失败 %5 个")
                            .arg(result.candidates.size())
                            .arg(excludedLocal)
                            .arg(result.verifiedIPs.size())
                            .arg(timedOut)
                            .arg(sendFailed));
                    if (result.expectedCountReached)
                        window->logMessage(
                            QString("⚡ 已确认满期望卡数 %1 张，第 %2 轮提前结束发现（用时 %3 ms）")
                                .arg(result.verifiedIPs.size())
                                .arg(result.roundsUsed)
                                .arg(result.totalDurationNs / 1000000));
                    if (result.verifiedIPs.isEmpty()) {
                        window->logMessage("❌ 未发现任何返回 60 字节 CONFIG 确认的采集卡，"
                                           "请检查网线/交换机/采集卡上电状态");
                        restoreButton();
                        return;
                    }
                    for (const auto &candidate : result.candidates) {
                        if (candidate.state != paimage::DiscoveryCandidateState::Verified)
                            continue;
                        window->logMessage(
                            QString("✅ 采集卡确认：%1（第 %2 轮确认，首次发送到确认 %3 ms，重复确认 %4 次）")
                                .arg(candidate.ip)
                                .arg(candidate.verifiedRound)
                                .arg((candidate.firstAckNs - candidate.firstSendNs + 500000) / 1000000)
                                .arg(candidate.duplicateAck60Count));
                    }
                    window->startListeningWithIPs(result.verifiedIPs,
                                                  QStringLiteral("config_ack_discovery"));
                });
        watcher->setFuture(QtConcurrent::run(
            [optionsSnapshot, cancelFlag]() {
                return paimage::runDiscovery(optionsSnapshot, *cancelFlag);
            }));

    } else {
        recordDiagnosticAction(QStringLiteral("listen_button"),
                               {{QStringLiteral("phase"), QStringLiteral("stop")}});
        logMessage("正在停止网络监听...");
        ui->btnStartListen->setEnabled(false);
        setBtnText(ui->btnStartListen, "正在停止...");

        // 简洁的停止提示标签（不用模态弹窗，避免潜在事件循环问题）
        QLabel *stopLabel = new QLabel("⏳ 正在停止所有模块，请稍候...", this);
        stopLabel->setAlignment(Qt::AlignCenter);
        stopLabel->setStyleSheet("QLabel { background: #2c3e50; color: white; "
                                 "padding: 8px 20px; border-radius: 6px; font-size: 13px; }");
        stopLabel->adjustSize();
        stopLabel->move((width() - stopLabel->width()) / 2,
                        (height() - stopLabel->height()) / 2);
        stopLabel->show();
        stopLabel->raise();

        m_listenerStopping = true;
        refreshMeasurementControls();
        if (m_isMeasuring) onStartMeasureClicked();
        if (m_netController) {
            // 捕获本次停止会话的控制器：快速重启监听时若旧会话的 stopped 迟到，
            // 不能误删新会话的控制器（m_netController 已指向新对象）
            NetworkController *ctrl = m_netController;
            auto conn = std::make_shared<QMetaObject::Connection>();
            *conn = connect(m_netController, &NetworkController::stopped, this,
                            [this, ctrl, conn, stopLabel]() {
                disconnect(*conn);
                stopLabel->hide();
                stopLabel->deleteLater();

                if (m_netController != ctrl) {
                    // 期间已启动新的监听会话：只回收旧控制器，不触碰新会话 UI
                    if (ctrl) { ctrl->setParent(nullptr); ctrl->deleteLater(); }
                    return;
                }

                // 先更新 UI，再异步删除 controller（避免在 slot 里同步 delete QObject）
                clearSequenceSkew();
                m_isListening = false;
                m_listenerStopping = false;
                if (m_isMeasuring) {
                    // An explicit listener close may follow a failed UDP
                    // STOP. Reset local ownership, not presumed card state.
                    m_isMeasuring = false;
                    setBtnText(ui->btnStartMeasure, "开始测量");
                    ui->btnStartMeasure->setProperty("state", QVariant());
                    ui->btnStartMeasure->style()->unpolish(ui->btnStartMeasure);
                    ui->btnStartMeasure->style()->polish(ui->btnStartMeasure);
                    logMessage(QStringLiteral("本机监听已关闭，采集卡停机状态未确认"));
                }
                setBtnText(ui->btnStartListen, "开始监听");
                ui->btnStartListen->setProperty("state", QVariant());
                ui->btnStartListen->style()->unpolish(ui->btnStartListen);
                ui->btnStartListen->style()->polish(ui->btnStartListen);
                ui->btnStartListen->setEnabled(true);
                ui->btnConfig->setEnabled(false);
                ui->btnStartMeasure->setEnabled(false);
                ui->btnToggleSave->setEnabled(false);
                logMessage("网络监听已停止");

                // A successful measurement STOP already fenced the old video and writer.
                // A failed STOP followed by an explicit disconnect is local teardown only.
                if (!m_lastMeasurementFence) {
                    if (!m_drainingImageSession) finalizeRingVideo(QStringLiteral("listen_stopped"));
                    endMeasurementActions(0,false); // backend has drained; do not issue a new stop request
                }
                refreshMeasurementControls();

                if (m_netController) {
                    m_netController->setParent(nullptr);
                    m_netController->deleteLater();
                    m_netController = nullptr;
                }
            }, Qt::QueuedConnection);

            m_netController->stop();
        }
    }
}

// =====================================================================
// startListeningWithIPs — 显式目标或 CONFIG-ACK 发现完成后：创建 controller 并启动监听
// 仅在主线程（异步发现完成回调）调用；onlineIPs 为按序排列的已确认卡 IP
// =====================================================================
void MainWindow::startListeningWithIPs(const QVector<QString>& onlineIPs,
                                       const QString& targetSourceKind)
{
    // 新监听会话：重置各卡触发去重序号，避免把首触发当作旧数据跳过
    for (int i = 0; i < MAX_CARDS; ++i) m_lastFeedSeq[i] = 0xFFFF;

    const bool explicitTargets = targetSourceKind == QStringLiteral("explicit_target_ips");
    const QString targetSourceLabel = explicitTargets
        ? QStringLiteral("显式 --target-ips")
        : QStringLiteral("CONFIG-ACK 动态发现");
    m_activeTargetSource = targetSourceKind;
    logMessage(QString("监听启动目标来源：%1（%2）；物理采集卡数=%3（每卡 2 个通道）")
               .arg(targetSourceLabel, targetSourceKind).arg(onlineIPs.size()));
    for (int i = 0; i < onlineIPs.size(); ++i) {
        logMessage(QString("监听目标映射：物理卡%1 -> %2（通道 A/B）")
                   .arg(i + 1).arg(onlineIPs.at(i)));
    }

    if (onlineIPs.size() != m_nCards) {
        // 自动识别卡数并重建动态 UI（监听前，符合"监听期间禁止调用"约束）
        m_nCards = static_cast<int>(onlineIPs.size());
        rebuildDynamicUI();
    }
    m_targetIPRangeText = QString("%1 ~ %2").arg(onlineIPs.first()).arg(onlineIPs.last());
    saveSettings();  // 持久化自动识别的卡数

    m_lastMeasurementFence = 0;
    m_netController = new NetworkController(this);
    if (m_motorScanMonitor) m_motorScanMonitor->setApplyGate(true);
    connect(m_netController, &NetworkController::stopped, this,
            [this, controller = m_netController]() {
        if (m_netController != controller) return;
        freezeMeasurementConfig(false);
        if (m_motorScanMonitor) m_motorScanMonitor->setApplyGate(true);
    });
    m_netController->setDiagnosticContext(
        m_diagnosticListenId,
        targetSourceKind);
    const auto rawPlan = m_acquisitionRoundPlan;
    m_netController->stageAcquisitionRoundPlan(rawPlan);
    m_netController->setRingImagingTriggerLimit(m_ringImagingTriggerLimit);
    if (m_preparedImageRevision && m_chkRealtimeImaging->isChecked())
        m_netController->setFrontendFilterConfig(m_ringImageFrontend, m_preparedImageRevision);
    else
        m_netController->setFrontendFilterConfig(RingConfigDialog::loadFrontendFilterDefaults());
    recordAcquisitionSnapshot(onlineIPs, QStringLiteral("listen_starting"));
    // 环形实时馈送回调：DataProcessor 每触发直连入队（须在 start() 之前设置）
    m_netController->setRingFeedSink(
        [this,source=m_netController](const TriggerGroupConstPtr& frame) {
            return ringFeedSink(frame, true, source);
        });
    // This edge reports the existing acquisition gate; it does not certify
    // that ImagingSvc consumed all blocks or that a final image was delivered.
    const auto videoEdges=std::make_shared<RingVideoRecorder::SourceEdges>();
    if (m_ringVideoRecorder) videoEdges->attach(m_ringVideoRecorder->boundarySink());
    std::atomic_store(&m_videoEdges,videoEdges);
    m_netController->setImageEdgeSink(
        [this](paimage::RoundIdentity round, bool first, bool last, qint64 atNs) {
            QMetaObject::invokeMethod(this, [this, round, first, last, atNs] {
                recordDiagnosticAction(QStringLiteral("ring_input_edge"), {
                    {"measurementSession",QString::number(round.measurementSession)},
                    {"roundGeneration",QString::number(round.roundGeneration)},
                    {"firstEffective",first},{"rawImageTargetSeen",last},
                    {"monotonicNs",QString::number(atNs)}});
            }, Qt::QueuedConnection);
        });
    m_netController->setFrontendImagingGateClosedSink(
        [this, source = QPointer<NetworkController>(m_netController)](paimage::RoundIdentity round,
                                                                   std::uint64_t threshold) {
            // L+1 can reach the source before an in-flight last block is
            // submitted below. Close only the preview gate, not video time.
            {
                std::lock_guard<std::mutex> lock(m_ringAssemblerMutex);
                const auto binding = m_ringRoundDirection.find(round);
                if (!binding || round.measurementSession != m_ringAdmissionSession ||
                    binding->window.revision != m_ringInputRevision ||
                    !m_roundUi.closePreviewGate(round, binding->window.previewCap(threshold))) return;
            }
            QMetaObject::invokeMethod(this, [this, source] {
                if (source && source.data() == m_netController && !m_closing)
                    updateRingImagingStatus();
            }, Qt::QueuedConnection);
        });
    // Before the editor is opened the accepted ring settings come from the same
    // persisted channel keys as RoundPolicySettings::loadRingPlan.
    quint32 acceptedMask=0;
    if (m_ringConfigDialog) acceptedMask=m_ringConfigDialog->acceptedChannelMask();
    else if (m_acquisitionRoundPlan.hasGeometry()) {
        QSettings settings(paimageSettingsPath(),QSettings::IniFormat);
        settings.beginGroup(RoundPolicySettings::groupName());
        for (int i=0;i<8;++i)
            if (settings.value(QStringLiteral("ch%1").arg(i)).toBool()) acceptedMask|=1u<<i;
    }
    m_scanImageMask=acceptedMask;
    m_netController->scanImaging=[this,mode=m_directionMode,inverted=m_directionInverted](paimage::RoundIdentity id) {
        const auto bound=m_ringRoundDirection.find(id);
        const auto mask=m_scanImageMask.load();
        return QString("成像 %1，选用通道 %2，方向 %3，来源 %4，反向映射 %5")
            .arg(m_imagingServiceReady.load() && m_measurementRingImagingAvailable.load() ? "开":"关")
            .arg(mask?ChannelNaming::maskNames(mask):QStringLiteral("unknown"))
            .arg(!bound?"unknown":bound->sectorCcw?"顺时针":"逆时针")
            .arg(mode==1?"内置 FPGA":mode==2?"外部文件":"手动").arg(inverted);
    };
    m_netController->setPhysicalRoundBoundarySink(
        [this, edges=videoEdges, source = m_netController](const paimage::PhysicalRoundEvent& event) {
            queueAutoReturnEvent(source,event);
            if (event.roundGeneration && (event.kind==paimage::PhysicalRoundEvent::Kind::CountBoundary ||
                                          event.kind==paimage::PhysicalRoundEvent::Kind::TimeoutBoundary))
                edges->notify({event.measurementSession,event.roundGeneration-1},
                    event.kind==paimage::PhysicalRoundEvent::Kind::CountBoundary ?
                    QStringLiteral("count_boundary") : QStringLiteral("timeout_boundary"));
            // RoundStarted 不依赖 startupFilter 数量，首物理触发返回前关闸。
            if (m_motorScanMonitor) m_motorScanMonitor->onPhysicalRoundEvent(event);
            if (event.kind == paimage::PhysicalRoundEvent::Kind::RoundStarted) {
                bindRingRoundDirection({event.measurementSession, event.roundGeneration});
                return;
            }
            if (event.kind == paimage::PhysicalRoundEvent::Kind::CountBoundary) {
                // Allocate and publish the next data binding synchronously on
                // the source boundary.  The old-round identity is the key of
                // the presentation transition; the observer never resets the
                // Ring assembler here.
                const auto intent = source->rawSaveIntent();
                AutoSaveCommit autoCommit;
                bool hasAutoCommit = false;
                if (source->autoSaveEnabled()) {
                    autoCommit = source->commitAutoSaveBoundary(
                        event.measurementSession,
                        event.roundGeneration,
                        paimage::AutoSaveBoundaryKind::Count,
                        QStringLiteral("normalizer_count_boundary"));
                    hasAutoCommit = true;
                }
                const auto target = pngTargetForRound(intent, hasAutoCommit ? &autoCommit : nullptr);
                if (hasAutoCommit && autoCommit.failed)
                    queueAutoSaveFailure(autoCommit, source);
                paimage::RingPresentationTransition transition;
                paimage::RingRoundPresentationState::RegisterResult registration =
                    paimage::RingRoundPresentationState::RegisterResult::Invalid;
                std::size_t pendingTransitions = 0;
                {
                    std::lock_guard<std::mutex> lock(m_ringAssemblerMutex);
                    if (hasAutoCommit &&
                        paimage::RingPresentationTransition::fromCommit(
                            autoCommit, transition)) {
                        registration = m_ringPresentation.registerTransition(transition);
                    }
                    if (event.roundGeneration > 0)
                        bindTerminalPngLocked({event.measurementSession,event.roundGeneration-1}, target);
                    pendingTransitions = m_ringPresentation.pendingCount();
                }
                const QString registrationName =
                    registration == paimage::RingRoundPresentationState::RegisterResult::Registered
                        ? QStringLiteral("registered")
                    : registration == paimage::RingRoundPresentationState::RegisterResult::Duplicate
                        ? QStringLiteral("duplicate") : QStringLiteral("invalid");
                // 低频业务事件：count 边界不在此清零帧计数（保留帧末驱动清零）。
                // 边界 sink 运行在网络线程；诊断记录 marshal 到 UI 线程，
                // 避免跨线程读 UI 成员。
                QMetaObject::invokeMethod(this, [this, source = QPointer<NetworkController>(source), event,
                                                 autoCommit, hasAutoCommit, registrationName, pendingTransitions]() {
                    if (!source || m_netController != source.data()) return;
                    if (hasAutoCommit && !autoCommit.failed) applyAutoSaveCommitToUi(autoCommit);
                    const auto ui = m_roundUi.snapshot();
                    recordDiagnosticAction(QStringLiteral("physical_round_boundary"),
                        {{QStringLiteral("measurementSession"), qint64(event.measurementSession)},
                         {QStringLiteral("roundGeneration"), qint64(event.roundGeneration)},
                         {QStringLiteral("boundaryKind"), QStringLiteral("count")},
                         {QStringLiteral("uiFrameCountBefore"), qint64(ui.frameCount)},
                         {QStringLiteral("uiFrameCountAfter"), qint64(ui.frameCount)},
                         {QStringLiteral("ringBlockCounterBefore"), qint64(ui.blockCount)},
                         {QStringLiteral("ringBlockCounterAfter"), qint64(ui.blockCount)},
                         {QStringLiteral("frameReset"), QStringLiteral("deferred_to_final_frame")},
                         {QStringLiteral("presentationRegistration"), registrationName},
                         {QStringLiteral("pendingTransitions"), QString::number(
                             static_cast<qulonglong>(pendingTransitions))},
                         {QStringLiteral("oldDirectory"), hasAutoCommit
                             ? autoCommit.oldDirectory : QString()},
                         {QStringLiteral("newDirectory"), hasAutoCommit
                             ? autoCommit.directory : QString()}});
                }, Qt::QueuedConnection);
                m_roundUi.onCountBoundary();
                return;
            }
            if (event.kind != paimage::PhysicalRoundEvent::Kind::TimeoutBoundary)
                return;
            // TimeoutBoundary is the source-side save authority.  Commit the
            // directory mapping before this callback returns; UI work below
            // is deliberately queued and cannot determine the generation.
            const auto intent = source->rawSaveIntent();
            AutoSaveCommit autoCommit;
            bool hasAutoCommit = false;
            if (source->autoSaveEnabled()) {
                autoCommit = source->commitAutoSaveBoundary(
                    event.measurementSession,
                    event.roundGeneration,
                    paimage::AutoSaveBoundaryKind::Timeout,
                    QStringLiteral("normalizer_timeout_boundary"));
                hasAutoCommit = true;
            }
            if (hasAutoCommit && autoCommit.failed)
                queueAutoSaveFailure(autoCommit, source);
            const auto uiBefore = m_roundUi.snapshot();
            paimage::TimeoutPresentation::Job pngJob;
            paimage::TimeoutPresentation::DeferredPreview::Entry omittedPreview;
            bool resetFailed = false;
            {
                std::lock_guard<std::mutex> lock(m_ringAssemblerMutex);
                if (m_lastRingTimeoutBoundarySession == event.measurementSession &&
                    m_lastRingTimeoutBoundaryGeneration == event.roundGeneration)
                    return;
                m_lastRingTimeoutBoundarySession = event.measurementSession;
                m_lastRingTimeoutBoundaryGeneration = event.roundGeneration;
                const paimage::RoundIdentity old{event.measurementSession,event.roundGeneration-1};
                auto pending = m_terminalPngTargets.find(old);
                // A completed/failed/no-save image range cannot reacquire a
                // target from a different request at the later idle boundary.
                auto timeoutTarget = pending != m_terminalPngTargets.end() ? pending->second.target :
                    (m_lastPngBinding < old ? pngTargetForRound(intent, hasAutoCommit ? &autoCommit : nullptr)
                                             : paimage::TimeoutPresentation::Target{});
                pngJob = m_timeoutPresentation.close(event.measurementSession, event.roundGeneration,
                    timeoutTarget, [this, old, &resetFailed] {
                        m_roundUi.onTimeoutBoundary();
                        if (m_imagingBypass)
                            m_imagingBypass->clear(ImagingSubmitResult::StaleSession);
                        if (!m_ringAssembler || !m_ringAssemblerConfigured) return;
                        m_ringResetCommandSent.store(false, std::memory_order_release);
                        m_preserveTerminalInput = m_lastTerminalSubmitted == old &&
                            m_lastTerminalSubmittedRevision == m_ringInputRevision;
                        m_ringAssembler->resetAfterPhysicalTimeout();
                        const bool retained = std::exchange(m_preserveTerminalInput, false);
                        const bool sent = m_ringResetCommandSent.exchange(false, std::memory_order_acq_rel) || retained;
                        const auto cutoff = sent && m_imagingController
                            ? m_imagingController->ringLastSubmitIndex() : 0;
                        paimage::TimeoutPresentation::applyResetResult(
                            sent, cutoff, m_roundUi, m_ringSnapshotAdmissionBlocked);
                        resetFailed = !sent;
                    });
                if (pending != m_terminalPngTargets.end()) {
                    if (pending->second.submitIndex && !pending->second.terminalFailed) {
                        omittedPreview=m_timeoutPngFallback.retain(old,std::exchange(pngJob,{}));
                    } else {
                        // No complete block entered the service before reset.
                        m_terminalPngTargets.erase(pending);
                    }
                }
            }
            if (omittedPreview.second) {
                reportRingPng(omittedPreview.first,omittedPreview.second.target,0,
                    QStringLiteral("timeout_preview_budget"),{},RingPngKind::Timeout);
            }
            // The captured payload owns old pixels/ranges and directory.
            // Render/write after reset without reading live UI/CUDA state.
            const bool captured = bool(pngJob);
            if (captured)
                queueTimeoutPng({event.measurementSession, event.roundGeneration - 1}, std::move(pngJob));
            QMetaObject::invokeMethod(this, [this, source, event, uiBefore, autoCommit,
                                             hasAutoCommit, captured, resetFailed] {
                if (m_netController != source) return;
                updateRingImagingStatus();
                if (hasAutoCommit && !autoCommit.failed)
                    applyAutoSaveCommitToUi(autoCommit);
                const auto uiAfter = m_roundUi.snapshot();
                recordDiagnosticAction(QStringLiteral("physical_round_boundary"),
                    {{QStringLiteral("measurementSession"), qint64(event.measurementSession)},
                     {QStringLiteral("roundGeneration"), qint64(event.roundGeneration)},
                     {QStringLiteral("boundaryKind"), QStringLiteral("timeout")},
                     {QStringLiteral("uiFrameCountBefore"), qint64(uiBefore.frameCount)},
                     {QStringLiteral("uiFrameCountAfter"), qint64(uiAfter.frameCount)},
                     {QStringLiteral("ringBlockCounterBefore"), qint64(uiBefore.blockCount)},
                     {QStringLiteral("ringBlockCounterAfter"), qint64(uiAfter.blockCount)},
                     {QStringLiteral("captureBeforeReset"), captured},
                     {QStringLiteral("oldDirectory"), autoCommit.oldDirectory},
                     {QStringLiteral("autoSessionGenBefore"), qint64(autoCommit.oldSessionGen)},
                     {QStringLiteral("autoSessionGenAfter"), qint64(autoCommit.publishedSessionGen)},
                     {QStringLiteral("saveRoundRollover"), QStringLiteral("data_plane_roundGeneration")}});
                if (resetFailed) recordDiagnosticAction(QStringLiteral("ring_reset_submit_failed"),
                    {{QStringLiteral("measurementSession"), qint64(event.measurementSession)},
                     {QStringLiteral("roundGeneration"), qint64(event.roundGeneration)}});
            }, Qt::QueuedConnection);
        });
    connect(m_netController, &NetworkController::statusMessage, this,
            [this](const QString &message, bool diagnosticOnly) {
        if (diagnosticOnly) logDiagnosticMessage(message);
        else logMessage(message);
    });
    connect(m_netController, &NetworkController::errorOccurred, this, &MainWindow::logMessage);
    connect(m_netController, &NetworkController::configurationDrainChanged, this, [this](bool waiting) {
        if (waiting) logMessage(QStringLiteral("采样配置等待旧保存队列结算"));
        else logMessage(QStringLiteral("旧保存队列已结算，继续采样配置"));
    });
    connect(m_netController, &NetworkController::rawSaveHealthChanged, this, [this, source=m_netController](int healthy, int total) {
        if (source != m_netController || !m_isMeasuring || m_listenerStopping) return;
        if (healthy == total) {
            ui->btnToggleSave->setToolTip(QString());
            return;
        }
        const auto text = healthy == 0
            ? QStringLiteral("原始保存已停止，所有参与卡的写端均已故障")
            : QStringLiteral("原始保存降级，%1/%2 张卡继续写入").arg(healthy).arg(total);
        ui->btnToggleSave->setToolTip(text);
        logMessage(text);
        if (healthy == 0 && m_autoSaveEnabled) {
            QSignalBlocker lock(ui->chkAutoSave); ui->chkAutoSave->setChecked(false);
            onAutoSaveToggled(false);
        } else if (healthy == 0 && m_reconSaveEnabled) {
            finalizeRingVideo(QStringLiteral("save_stopped"));
            resetRawSaveControls();
        }
    });
    connect(m_netController, &NetworkController::fileSaverRollover, this,
            [this](int cardId, const QString& reason,
                   quint64 oldRoundGeneration, quint64 newRoundGeneration,
                   int oldFileSequence, int newFileSequence,
                   int oldFileTriggerCount, bool manualMode) {
        // 低频：仅在文件翻滚时记录；可区分容量翻滚与物理轮次强制翻滚。
        recordDiagnosticAction(QStringLiteral("save.file_rollover"),
            {{QStringLiteral("card"), cardId},
             {QStringLiteral("boundary"), reason},
             {QStringLiteral("oldRoundGeneration"), static_cast<qint64>(oldRoundGeneration)},
             {QStringLiteral("newRoundGeneration"), static_cast<qint64>(newRoundGeneration)},
             {QStringLiteral("oldFileSequence"), oldFileSequence},
             {QStringLiteral("newFileSequence"), newFileSequence},
             {QStringLiteral("oldFileTriggerCount"), oldFileTriggerCount},
             {QStringLiteral("saveMode"), manualMode ? QStringLiteral("manual") : QStringLiteral("auto")}});
    });
    // ══ 卡片就绪信号：更新网络信息标签 ════════════════════════════
    connect(m_netController, &NetworkController::cardReady, this, [this](int cardIdx) {
        int ready = m_netController ? m_netController->readyCardCount() : 0;
        int total = m_nCards;
        ui->lblTargetIPs->setText(
            QString("目标IP: %1  [%2/%3 卡就绪]")
            .arg(m_targetIPRangeText).arg(ready).arg(total));
        ui->lblTargetIPs->setStyleSheet(
            ready == total ? "color: #00FF88;" : "color: #FFAA00;");
        updateNetworkInfoIndicator();
    });
    connect(m_netController, &NetworkController::allCardsReady, this, [this]() {
        logMessage("✅ 所有采集卡均已就绪，可以发送控制命令");
        ui->lblTargetIPs->setText(
            QString("目标IP: %1  [全部%2卡就绪 ✓]")
            .arg(m_targetIPRangeText).arg(m_nCards));
        ui->lblTargetIPs->setStyleSheet("color: #00FF88;");
        updateNetworkInfoIndicator();
    });
    // 配置参数确认（60 字节反馈）信号
    connect(m_netController, &NetworkController::configConfirmed, this, [this]() {
        logMessage("✅ 所有采集卡配置参数均已确认，可以开始测量");
    });
    connect(m_netController, &NetworkController::configAckFailed, this, [this](int cardIdx) {
        logMessage(QString("⚠️ 卡%1 配置确认失败，请检查链路后重新下发配置").arg(cardIdx + 1));
    });
    connect(m_netController,&NetworkController::sequenceSkewDetected,this,
            [this,source=m_netController](const paimage::CardSequenceSkewSnapshot& s) {
        if (m_closing || source!=m_netController || m_skewSession==s.measurementSession) return;
        if(!s.detected || !s.measurementSession || s.measurementSession!=m_syncDisplaySession) return;
        m_skewSession=s.measurementSession;
        QStringList offsets;
        for (int i=0;i<s.cardCount;++i)
            offsets<<QStringLiteral("卡%1 %2").arg(i+1).arg(CardStatusFormatting::offset(
                s.cardObserved[i],s.offsetFromReference[i]));
        const auto saving=s.writerFault ? QStringLiteral("原始数据写入故障，请检查保存目录和日志。") :
            s.savingActive ? QStringLiteral("正在逐卡保存原始数据，以落盘确认为准。") :
                             QStringLiteral("原始保存未开启。");
        const auto message=QStringLiteral("跨卡同步与成像已暂停，本圈图像不完整。\n"
            "相对卡%1的触发序号偏移为 %2。\n%3\n请将全部 %4 张采集卡一起断电重启，再开始新测量。")
            .arg(s.referenceCard+1).arg(offsets.join("，")).arg(saving).arg(s.cardCount);
        logMessage(message);
        auto* box=new QMessageBox(QMessageBox::Critical,QStringLiteral("采集卡持续失步"),
                                  message,QMessageBox::Ok,this);
        box->setWindowModality(Qt::NonModal);
        box->setAttribute(Qt::WA_DeleteOnClose);
        m_skewWarning=box;
        box->show();
        onUpdateStatistics();
    });
    connect(m_netController, &NetworkController::measurementPreparing,
            this, [this,source=m_netController](quint64 session) {
                if (m_netController==source) { m_syncDisplaySession=session; clearSequenceSkew(); m_lastMeasurementFence=0; prepareRingMeasurement(session); }
            });
    connect(m_netController, &NetworkController::measurementStarted,
            this, [this,source=m_netController](const QString& sessionId) {
        if (source!=m_netController) return;
        clearSequenceSkew();
        m_isMeasuring = true;
        refreshMeasurementControls();
        pollFpga();
        if (!fpgaDiagnostic().isEmpty()) recordAcquisitionSnapshot({},"measure_started");
        setBtnText(ui->btnStartMeasure, "停止测量");
        ui->btnStartMeasure->setProperty("state", "measuring");
        ui->btnStartMeasure->style()->unpolish(ui->btnStartMeasure);
        ui->btnStartMeasure->style()->polish(ui->btnStartMeasure);
        m_highDataRateWarningShown = false;
        logMessage(QString("测量会话已启动：%1").arg(sessionId));
    });
    connect(m_netController, &NetworkController::measurementStartFailed,
            this, [this,source=m_netController](const QString& sessionId, const QString& reason) {
        if (source!=m_netController) return;
        refreshMeasurementControls();
        freezeMeasurementConfig(false);
        logMessage(QString("❌ 测量会话启动失败并已回滚：%1（%2）")
                   .arg(sessionId, reason));
    });
    connect(m_netController, &NetworkController::measurementInputFenced, this, [this,source=m_netController](quint64 session) {
        if (source!=m_netController) return;
        cancelAutoReturn("测量输入已关闭");
        m_lastMeasurementFence=session;
        if (m_ringVideoRecorder) m_ringVideoRecorder->endMeasurement(session);
        updateVideoStatus();
    });
    connect(m_netController, &NetworkController::measurementStopped,
            this, [this,source=m_netController](const QString& sessionId, bool localStop) {
        if (!localStop || source!=m_netController) return;
        cancelAutoReturn("测量已停止");
        pollFpga();
        finishObservation(false);
        m_isMeasuring = false;
        freezeMeasurementConfig(false); // same input fence as the baseline, before draining a submitted terminal
        endMeasurementActions(m_lastMeasurementFence,true);
        setBtnText(ui->btnStartMeasure, "开始测量");
        ui->btnStartMeasure->setProperty("state", QVariant());
        ui->btnStartMeasure->style()->unpolish(ui->btnStartMeasure);
        ui->btnStartMeasure->style()->polish(ui->btnStartMeasure);
        logMessage(QString("STOP 已发送，本机已停止接收：%1（非硬件停机或原始写盘确认）").arg(sessionId));
    });
    connect(m_netController, &NetworkController::measurementStopFailed,
            this, [this,source=m_netController](const QString& sessionId, const QString& reason) {
        if (source!=m_netController) return;
        refreshMeasurementControls();
        const auto message = QStringLiteral("%1：%2").arg(reason, sessionId);
        logMessage(message);
        statusBar()->showMessage(message, 12000);
    });

    // 初始状态：等待卡片就绪
    ui->lblTargetIPs->setText(
        QString("目标IP: %1  [等待%2卡就绪...]")
        .arg(m_targetIPRangeText).arg(m_nCards));
    ui->lblTargetIPs->setStyleSheet("color: #FFAA00;");
    updateNetworkInfoIndicator();

    AcqConfig cfg;
    cfg.nCards        = onlineIPs.size();
    cfg.localBindIP   = m_localBindIP.toStdString();  // 控制 socket 绑定到指定本地接口
    cfg.targetIPs.clear();
    for (const QString& ip : onlineIPs)
        cfg.targetIPs.push_back(ip.toStdString());    // 网段扫描识别到的目标卡 IP
    cfg.acqTimeNs     = ui->edtDataTime->text().toInt();
    cfg.delayA        = ui->edtADelay->text().toInt();
    cfg.delayB        = ui->edtBDelay->text().toInt();
    // 数据格式参数：与线性实例相同来源（注册表，默认 250 MSa/s 满速率 32bit Q16.16）
    cfg.bitsPerChannel = m_bitsPerChannel;
    cfg.sampleIntervalNs = m_sampleIntervalNs;
    cfg.logicalTriggersPerRound = rawPlan.logicalTriggers;
    {
        QSettings settings(paimageSettingsPath(), QSettings::IniFormat);
        cfg.diagnosticLevel = ui->chkDiagnosticMode->isChecked() ? 1 : 0;
        cfg.diagnosticTraceEnabled = ui->chkDiagnosticMode->isChecked();
        cfg.socketTimestampMode = qBound(0, settings.value("Diagnostics/SocketTimestampMode", 0).toInt(), 3);
    }
    // Startup admission policy from the command line: --startup-policy=legacy
    // restores the 1000 ms startup filter; the diagnostic default bypasses it.
    cfg.startupIdleMs = startupIdleMsFor(startupPolicy());

    // ── 路线A（WinSock）：start() 同步完成，直接在调用后更新按钮 ──
    if (!m_netController->start(cfg)) {
        // 接收端口启动失败：不进入监听状态，恢复按钮与标签
        // （controller 内部已同步回滚，这里仅清理 UI 状态）
        m_netController->deleteLater();
        m_netController = nullptr;
        setBtnText(ui->btnStartListen, "开始监听");
        ui->btnStartListen->setProperty("state", QVariant());
        ui->btnStartListen->style()->unpolish(ui->btnStartListen);
        ui->btnStartListen->style()->polish(ui->btnStartListen);
        ui->btnStartListen->setEnabled(true);
        ui->btnConfig->setEnabled(false);
        ui->btnStartMeasure->setEnabled(false);
        ui->btnToggleSave->setEnabled(false);
        ui->lblTargetIPs->setText(
            QString("目标IP: %1  [启动失败]").arg(m_targetIPRangeText));
        ui->lblTargetIPs->setStyleSheet("color: #FF5555;");
        refreshMeasurementControls();
        updateNetworkInfoIndicator();
        logMessage("❌ 网络监听启动失败，请查看上方错误日志");
        return;
    }

    // start() 已完全返回，所有线程已启动，直接设置状态
    m_firstRingMeasurementSession = 0;
    m_isListening = true;
    setBtnText(ui->btnStartListen, "停止监听");
    ui->btnStartListen->setProperty("state", "stopping");
    ui->btnStartListen->style()->unpolish(ui->btnStartListen);
    ui->btnStartListen->style()->polish(ui->btnStartListen);
    ui->btnStartListen->setEnabled(true);
    ui->btnConfig->setEnabled(true);
    refreshMeasurementControls();
    logMessage(QString("网络监听已启动，共 %1 张卡，端口 %2~%3")
               .arg(m_nCards).arg(BASE_PORT).arg(BASE_PORT + m_nCards - 1));
    QJsonArray startedTargets;
    for (const QString &ip : onlineIPs) startedTargets.append(ip);
    recordDiagnosticAction(QStringLiteral("listen_started"),
                           {{QStringLiteral("cardCount"), m_nCards},
                            {QStringLiteral("targetIPs"), startedTargets}});
    recordAcquisitionSnapshot(onlineIPs, QStringLiteral("listen_started"));

    // 重置首次绘图标志
    for (int i = 0; i < CARDS_PER_DISPLAY_GROUP; ++i) {
        m_displayCounter[i] = 0;
        m_firstPlot[i][0] = true;
        m_firstPlot[i][1] = true;
    }
}

// =====================================================================
// 配置参数
// =====================================================================
bool MainWindow::onConfigParamsClicked(bool fromStartMeasure)
{
    int dataTime = ui->edtDataTime->text().toInt();
    int aDelay   = ui->edtADelay->text().toInt();
    int bDelay   = ui->edtBDelay->text().toInt();
    const QString trigger = fromStartMeasure
        ? QStringLiteral("start_measure") : QStringLiteral("config_button");
    recordDiagnosticAction(trigger,
                           {{QStringLiteral("dataTimeNs"), dataTime},
                            {QStringLiteral("delayA"), aDelay},
                            {QStringLiteral("delayB"), bDelay}});
    recordAcquisitionSnapshot({}, trigger);
    saveSettings();
    logMessage(QString("发送配置: 采集=%1ns, A延时=%2ns, B延时=%3ns").arg(dataTime).arg(aDelay).arg(bDelay));
    if (!m_netController || dataTime <= 0) return false;
    if (!m_netController->sendConfigCommand(dataTime, aDelay, bDelay, trigger)) {
        logMessage("配置命令发送失败，请检查网络连接和采集卡 IP");
        return false;
    }
    AcqConfig cfg = m_netController->config();
    cfg.acqTimeNs = dataTime;
    cfg.delayA = aDelay;
    cfg.delayB = bDelay;
    cfg.sampleIntervalNs = m_sampleIntervalNs;
    m_netController->reconfigure(cfg);
    logMessage("采集配置请求已提交");
    return true;
}

// =====================================================================
// 开始 / 停止测量
// =====================================================================
void MainWindow::onStartMeasureClicked()
{
    if (m_isMeasuring) cancelAutoReturn("停止测量");
    if (!m_isMeasuring) {
        if (!m_isListening || m_listenerStopping || !m_netController || !m_netController->isRunning() || m_measurementConfigFrozen || m_closing) return;
        recordDiagnosticAction(QStringLiteral("measure_button"),
                               {{QStringLiteral("phase"), QStringLiteral("start")}});
        // 功能整合：开始测量前先下发配置参数，再发送开始测量命令
        logMessage("开始测量：先下发配置参数");
        if (!onConfigParamsClicked(true)) return;
        freezeMeasurementConfig(true);
        if (m_netController->sendStartMeasure()) {
            logMessage("开始测量请求已提交，等待 PAimage CONFIG 确认及 START 发送结果");
        } else {
            freezeMeasurementConfig(false);
            logMessage("开始测量请求失败，未进入测量状态");
        }
    } else {
        recordDiagnosticAction(QStringLiteral("measure_button"),
                               {{QStringLiteral("phase"), QStringLiteral("stop")}});
        if (m_netController) m_netController->sendStopMeasure();
    }
}

// =====================================================================
// 选择目录
// =====================================================================
void MainWindow::onSelectDirClicked()
{
    auto dialog = new QFileDialog(this,"选择保存目录",ui->edtSaveDir->text());
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setOption(QFileDialog::DontUseNativeDialog);
    dialog->setFileMode(QFileDialog::Directory);
    dialog->setOption(QFileDialog::ShowDirsOnly);
    connect(dialog,&QFileDialog::fileSelected,this,[this](const QString &dir){
        if (dir.isEmpty() || !ui->edtSaveDir->isEnabled()) return;
        ui->edtSaveDir->setText(dir);
        logMessage(QString("保存目录设置为: %1").arg(dir));
    });
    dialog->setWindowModality(Qt::NonModal);
    dialog->show();
}

// =====================================================================
// 开始 / 停止保存
// =====================================================================
void MainWindow::onToggleSaveClicked()
{
    if (m_autoSaveEnabled) return;
    if (m_netController && m_netController->isSaving()) {
        stopManualSaving();
    } else {
        if (!measurementActionsAvailable()) return;
        // ── 开始保存 ──
        QString saveDir = ui->edtSaveDir->text();
        QDir dir(saveDir);
        if (!dir.exists() && !dir.mkpath(".")) {
            logMessage(QString("错误: 无法创建目录 %1").arg(saveDir));
            return;
        }
        bool ok;
        int triggersPerFile = ui->edtTriggersPerFile->text().toInt(&ok);
        if (!ok || triggersPerFile <= 0) {
            logMessage("错误: 每文件触发数必须是大于0的整数");
            return;
        }
        QString fileSuffix = ui->edtFileSuffix->text().trimmed();
        if (m_netController) {
            markVideoCutIn();
            m_netController->startSaving(saveDir, triggersPerFile, fileSuffix, false);
        }
        // 实时重建图像随数据保存联动：整圈最后一帧更新完后保存最终重建图到 保存目录/recon_png
        m_reconSaveEnabled = true;
        m_reconSaveDir = QDir(saveDir).filePath("recon_png");
        m_reconSaveSuffix = fileSuffix;
        QDir().mkpath(m_reconSaveDir);
        syncTimeoutPngSettings();
        // 锁定保存参数（主流仪表设计：采集/保存中不可修改配置）
        ui->edtSaveDir->setEnabled(false);
        ui->btnSelectDir->setEnabled(false);
        ui->edtTriggersPerFile->setEnabled(false);
        ui->edtFileSuffix->setEnabled(false);

        setBtnText(ui->btnToggleSave, "停止保存");
        ui->btnToggleSave->setProperty("state", "saving");
        ui->btnToggleSave->style()->unpolish(ui->btnToggleSave);
        ui->btnToggleSave->style()->polish(ui->btnToggleSave);
        QString suffixInfo = fileSuffix.isEmpty() ? "(none)" : fileSuffix;
        logMessage(QString("开始保存到: %1 (每文件%2触发, 后缀: %3)").arg(saveDir).arg(triggersPerFile).arg(suffixInfo));
        logMessage(QString("环形重建图像将在每整圈最后一帧更新完后保存至: %1").arg(m_reconSaveDir));
    }
}

// =====================================================================
// 自动保存（环形模式，物理轮次协调器精确分界）：
//   基线目录 = 保存目录输入路径忽略最后一层（如 D:\zzx\data\run\01 → D:\zzx\data\run）
//   勾选时扫描基线目录下纯数字命名文件夹的最大编号，从最大编号+1 起分配
//   （扫描见 AutoSaveRoundCoordinator::scanMaxDirectoryNumber）。
//   目录准备与 generation 发布由 AutoSaveRoundCoordinator 完成；TimeoutBoundary
//   与 CountBoundary 都在源线程同步提交，最终旧帧只负责应用已准备的展示目标。
//   DataProcessor 在数据入队前按 measurementSession+roundGeneration 解析，
//   FileSaver 按已解析 generation 路由目录。
// =====================================================================

void MainWindow::applyAutoSaveCommitToUi(const AutoSaveCommit& commit)
{
    if (!m_autoSaveEnabled || !m_isListening || !m_netController ||
        commit.requestId != m_netController->autoSaveRequestId())
        return;
    if (commit.failed) {
        queueAutoSaveFailure(commit, m_netController);
        return;
    }
    if ((!commit.committed && !commit.alreadyApplied) ||
        commit.newSessionGen == 0 || commit.directory.isEmpty())
        return;

    const auto presentationResult = m_autoSavePresentation.apply(commit);
    if (presentationResult == paimage::AutoSavePresentationState::ApplyResult::Stale) {
        recordDiagnosticAction(QStringLiteral("auto_save_presentation_transition_stale_ignored"),
            {{QStringLiteral("measurementSession"), qint64(commit.measurementSession)},
             {QStringLiteral("roundGeneration"), qint64(commit.roundGeneration)},
             {QStringLiteral("oldSessionGen"), qint64(commit.oldSessionGen)},
             {QStringLiteral("newSessionGen"), qint64(commit.newSessionGen)},
             {QStringLiteral("oldDirectory"), commit.oldDirectory},
             {QStringLiteral("newDirectory"), commit.directory},
             {QStringLiteral("boundaryKind"),
              QString::fromLatin1(paimage::autoSaveBoundaryKindName(commit.boundaryKind))},
             {QStringLiteral("phase"), commit.phase}});
        return;
    }

    m_reconSaveEnabled = true;
    m_reconSaveDir = QDir(commit.directory).filePath("recon_png");
    m_reconSaveSuffix = ui->edtFileSuffix->text().trimmed();
    syncTimeoutPngSettings();
    if (!QDir().mkpath(m_reconSaveDir)) {
        m_reconSaveEnabled = false;
        syncTimeoutPngSettings();
        logMessage(QString("错误: 无法创建自动保存重建目录 %1；数据目录仍按已提交代号保存")
                   .arg(m_reconSaveDir));
    }
    if (commit.committed)
        logDiagnosticMessage(QString("自动保存会话目录：%1").arg(commit.directory));
    recordDiagnosticAction(QStringLiteral("auto_save_round_generation_applied_ui"),
        {{QStringLiteral("measurementSession"), qint64(commit.measurementSession)},
         {QStringLiteral("roundGeneration"), qint64(commit.roundGeneration)},
         {QStringLiteral("boundaryKind"),
          QString::fromLatin1(paimage::autoSaveBoundaryKindName(commit.boundaryKind))},
         {QStringLiteral("oldSessionGen"), qint64(commit.oldSessionGen)},
         {QStringLiteral("newSessionGen"), qint64(commit.newSessionGen)},
         {QStringLiteral("oldDirectory"), commit.oldDirectory},
         {QStringLiteral("directory"), commit.directory},
         {QStringLiteral("phase"), commit.phase},
         {QStringLiteral("idempotent"), commit.alreadyApplied},
         {QStringLiteral("presentationTransition"),
           commit.boundaryKind == paimage::AutoSaveBoundaryKind::Count
               ? QStringLiteral("count_presentation_applied")
               : QStringLiteral("round_generation_applied")},
         {QStringLiteral("presentationApply"),
           presentationResult == paimage::AutoSavePresentationState::ApplyResult::AlreadyCurrent
               ? QStringLiteral("already_current") : QStringLiteral("applied")}});
}

void MainWindow::queueAutoSaveFailure(const AutoSaveCommit& commit, NetworkController *source)
{
    // START can replay on the GUI thread while holding HostOutput's lock.
    QMetaObject::invokeMethod(this, [this, commit, source = QPointer<NetworkController>(source)] {
        if (!source || m_netController != source.data() || !m_autoSaveEnabled ||
            commit.requestId != source->autoSaveRequestId())
            return;

        source->stopSaving();
        source->disableAutoSave();
        finalizeRingVideo(QStringLiteral("save_stopped"));
        m_autoSaveEnabled = false;
        m_reconSaveEnabled = false;
        syncTimeoutPngSettings();
        if (ui && ui->chkAutoSave) {
            QSignalBlocker blocker(ui->chkAutoSave);
            ui->chkAutoSave->setChecked(false);
        }
        if (ui) {
            refreshMeasurementControls();
            ui->edtSaveDir->setEnabled(true);
            ui->btnSelectDir->setEnabled(true);
            ui->edtTriggersPerFile->setEnabled(true);
            ui->edtFileSuffix->setEnabled(true);
        }
        recordDiagnosticAction(QStringLiteral("auto_save_round_generation_failed"),
            {{QStringLiteral("measurementSession"), qint64(commit.measurementSession)},
             {QStringLiteral("roundGeneration"), qint64(commit.roundGeneration)},
             {QStringLiteral("boundaryKind"),
              QString::fromLatin1(paimage::autoSaveBoundaryKindName(commit.boundaryKind))},
             {QStringLiteral("oldSessionGen"), qint64(commit.oldSessionGen)},
             {QStringLiteral("error"), commit.error},
             {QStringLiteral("behavior"), QStringLiteral("save_disabled_fail_closed")}});
        logMessage(QString("错误: 自动保存已停用（目录未注册，数据不会回退到旧目录）：%1")
                   .arg(commit.error));
    }, Qt::QueuedConnection);
}

// 方案B：在当前控制器上（重）建自动保存（勾选时与监听重启恢复共用）。
// 重扫基线目录最大编号防止覆盖，分配下一目录并持续开启保存器。
// 编号扫描在 AutoSaveRoundCoordinator::scanMaxDirectoryNumber：任意长度的纯
// 数字文件夹名都计入，否则 1000 号段会失踪、下次启动把编号退回去复用旧文件夹。
void MainWindow::initAutoSaveSavers()
{
    if (!measurementActionsAvailable() || !m_autoSaveEnabled) return;
    m_autoSavePresentation.reset();
    {
        std::lock_guard<std::mutex> lock(m_ringAssemblerMutex);
        m_ringPresentation.reset();
    }
    const QFileInfo fi(ui->edtSaveDir->text().trimmed());
    const QString base = fi.absolutePath();
    if (base.isEmpty()) return;
    m_netController->configureAutoSave(
        base, static_cast<std::uint64_t>(
                  paimage::AutoSaveRoundCoordinator::scanMaxDirectoryNumber(base)));
    const auto first = m_netController->beginAutoSaveSession(
        0, QStringLiteral("ui_session_start"));
    if (!first.failed) {
        applyAutoSaveCommitToUi(first);
        int tpf = ui->edtTriggersPerFile->text().toInt();
        if (tpf <= 0) tpf = 1000;
        markVideoCutIn();
        m_netController->startSaving(first.directory, tpf,
                                     ui->edtFileSuffix->text().trimmed(), true);
    } else {
        queueAutoSaveFailure(first, m_netController);
    }
}

void MainWindow::onAutoSaveToggled(bool checked)
{
    if (checked && !measurementActionsAvailable()) {
        QSignalBlocker lock(ui->chkAutoSave); ui->chkAutoSave->setChecked(false);
        refreshMeasurementControls();
        return;
    }
    if (!checked && !m_autoSaveEnabled) { refreshMeasurementControls(); return; }
    if (checked) {
        const QString in = ui->edtSaveDir->text().trimmed();
        const QFileInfo fi(in);
        const QString base = fi.absolutePath();   // 忽略输入路径最后一层
        if (in.isEmpty() || base.isEmpty()) {
            logMessage("错误: 自动保存需要有效的保存目录");
            QSignalBlocker blocker(ui->chkAutoSave);
            ui->chkAutoSave->setChecked(false);
            return;
        }
        if (m_netController && m_netController->isSaving())
            stopManualSaving();
        m_autoSaveEnabled = true;
        // 自动保存期间禁用手动保存按钮，避免两者争用同一保存器/目录
        ui->btnToggleSave->setEnabled(false);
        // 与手动“开始保存”一致：锁定保存参数（目录/每文件触发数/文件后缀）
        ui->edtSaveDir->setEnabled(false);
        ui->btnSelectDir->setEnabled(false);
        ui->edtTriggersPerFile->setEnabled(false);
        ui->edtFileSuffix->setEnabled(false);
        // 分配首个会话并持续开启保存器（此后按会话代路由目录，不再逐会话启停，
        // 首触发到达时读到的已是会话代 1，不丢触发）
        initAutoSaveSavers();
        logMessage(QString("自动保存已开启：基线目录 %1").arg(base));
    } else {
        finalizeRingVideo(QStringLiteral("save_stopped"));
        m_autoSaveEnabled = false;
        // 先关闭本次接纳。写端继续按该请求的目录结算既有数据。
        if (m_netController) {
            m_netController->stopSaving();
            m_netController->disableAutoSave();
        }
        m_autoSavePresentation.reset();
        {
            std::lock_guard<std::mutex> lock(m_ringAssemblerMutex);
            m_ringPresentation.reset();
        }
        m_reconSaveEnabled = false;   // PNG 保存随自动保存关闭
        syncTimeoutPngSettings();
        refreshMeasurementControls();
        // 恢复保存参数可写
        ui->edtSaveDir->setEnabled(true);
        ui->btnSelectDir->setEnabled(true);
        ui->edtTriggersPerFile->setEnabled(true);
        ui->edtFileSuffix->setEnabled(true);
        logMessage("自动保存已关闭");
    }
}

// =====================================================================
// 显示控制
// =====================================================================
void MainWindow::onEnableDisplayToggled(bool checked)
{
    m_displayEnabled = checked;
    logMessage(checked ? "实时显示已启用" : "实时显示已禁用");
}

void MainWindow::onRealtimeImagingToggled(bool checked)
{
    if (!m_imagingController) return;
    if (checked && (!measurementActionsAvailable() || m_drainingImageSession || m_imagingController->isStopping())) {
        QSignalBlocker guard(m_chkRealtimeImaging); m_chkRealtimeImaging->setChecked(false);
        refreshRealtimeToggleAccess(); syncImagingConfigAccess();
        return;
    }
    syncImagingConfigAccess();
    const auto imagingToggleNs = paimage::SocketReceiver::now();
    recordDiagnosticAction(checked ? QStringLiteral("imaging_start_requested")
                                   : QStringLiteral("imaging_stop_requested"),
        {{"monotonicNs", QString::number(imagingToggleNs)},
         {"ringMode", m_cmbImagingMode && m_cmbImagingMode->currentIndex() == 1},
         {"serviceRunning", m_imagingController->isRunning()}});
    if (checked) {
        const bool acquisitionInputsEditable = ui->edtDataTime->isEnabled();
        // 启动成像：线性扫描启动线性重建，环形扫描先下发环形参数再启动环形重建
        m_chkRealtimeImaging->setEnabled(false);
        // 实时成像期间锁定成像参数与采集控制，避免运行中修改参数引发重启竞态/尺寸不匹配
        setImagingParamControlsEnabled(false);
        if (m_cmbImagingMode && m_cmbImagingMode->currentIndex() == 1) {
            QString error;
            if (!prepareRingImaging(error)) {
                // Reject only the imaging subscription. Never touch raw
                // CONFIG/START, the measurement binding or the save queues.
                {
                    const QSignalBlocker blocker(m_chkRealtimeImaging);
                    m_chkRealtimeImaging->setChecked(false);
                    refreshRealtimeToggleAccess();
                }
                // Validation changed no service or raw source. Restore the
                // acquisition controls' pre-check policy, not a new guess
                // from a still-resident service.
                setImagingParamControlsEnabled(acquisitionInputsEditable);
                recordDiagnosticAction(QStringLiteral("imaging_start_rejected"),
                    {{"reason", QStringLiteral("ring_config_invalid")}, {"detail", error}});
                if (m_measurementConfigFrozen) {
                    if (!m_imagingController->hasActiveService())
                        m_measurementRingImagingAvailable.store(false, std::memory_order_release);
                    setRingImagingStatusText(error);
                    logMessage(error);
                } else {
                    QMessageBox::warning(this, QStringLiteral("参数错误"), error);
                }
                return;
            }
            configureRingAssembler();
            startRingFeedWorker();
        }
        const bool alreadyRunning = m_imagingController->isRunning();
        if (m_imagingController->startSvc()) {
            if (alreadyRunning) {
                // 服务已在运行（例如停止监听未停服务、或取消后快速再勾选）：
                // 此时 svcReady 不会再发出，直接恢复馈送与 UI 状态，
                // 避免环形模式无成像弹窗/线性模式定时器不启动
                m_imagingEnabled = true;
                if (m_imagingController->isRingMode()) {
                    configureRingAssembler();
                    startRingFeedWorker();
                    if (m_imagingBypass) m_imagingBypass->setServiceReady(true);
                } else {
                    m_imagingTimer->start();
                }
                m_imagingServiceReady.store(true, std::memory_order_release);
                refreshRealtimeToggleAccess();
                onImagingStarted();
                updateRingImagingStatus();   // 环形模式：服务就绪后先显示“成像中，等待重建数据…”
                return;
            }
            if (m_imagingController->isRingMode())
                setRingImagingStatusText(QStringLiteral("环形成像服务准备中…"));
            // A checked box can cancel preparation, never authorize input.
            // Only the controller's matched START ACK raises serviceReady.
            refreshRealtimeToggleAccess();
        } else {
            recordDiagnosticAction(QStringLiteral("imaging_start_failed"),
                {{"monotonicNs", QString::number(paimage::SocketReceiver::now())}});
            stopRingFeedWorker();
            const QSignalBlocker blocker(m_chkRealtimeImaging);
            m_chkRealtimeImaging->setChecked(false);
            refreshRealtimeToggleAccess();
            setImagingParamControlsEnabled(!m_imagingController->hasActiveService());
        }
    } else {
        // Imaging unsubscribe only. An already-open recording may take its
        // own terminal payload within the bounded closing window.
        suspendRingVideoInput();
        m_chkRealtimeImaging->setEnabled(false);
        stopRingFeedWorker();
        // 取消勾选时清除参数变更的自动重启意图，避免停止过程中服务又自动重启、
        // 导致控件无法恢复（R2 风险）
        m_restartRingOnSvcStop = false;
        auto finished = [this]() {
            recordDiagnosticAction(QStringLiteral("imaging_service_stopped"),
                {{"monotonicNs", QString::number(paimage::SocketReceiver::now())}});
            m_imagingTimer->stop();
            m_roundUi.clearPreviewRound();
            m_imagingEnabled = false;
            setImagingParamControlsEnabled(true);   // 释放采集参数；成像参数在撤勾时即已解锁
            refreshRealtimeToggleAccess();
            onImagingStopped();
        };
        if (m_imagingController->hasActiveService()) {
            connect(m_imagingController, &ImagingController::svcStopped, this,
                    std::move(finished), Qt::SingleShotConnection);
            m_imagingController->stopSvc();
        } else {
            finished();  // An idle controller will not emit a future svcStopped.
        }
    }
}

// =====================================================================
// 采集参数仍须等原始测量/服务收尾，不与“成像参数”编辑入口共用锁。
// =====================================================================
bool MainWindow::prepareRingImaging(QString& error)
{
    applyPendingGeometry();
    ensureRingConfigDialog();
    const auto* source = m_netController && m_netController->activeAcquisitionSource()
        ? &*m_netController->activeAcquisitionSource() : nullptr;
    m_ringConfigDialog->setAcquisitionParams(
        source ? source->source.sampleIntervalNs : m_sampleIntervalNs,
        source ? source->source.acqTimeNs : ui->edtDataTime->text().toInt());
    frontend_filter::Config filter;
    if (!m_ringConfigDialog->prepareImaging(m_netController ? m_netController->activePaimageSlots() : 0,
                                          filter, &error)) return false;
    const auto revision = ++m_imageRevisionSerial;
    // All cards receive the new bank before admission can open. An old
    // frontend task carries its own revision and cannot enter this subscription.
    m_imagingServiceReady.store(false, std::memory_order_release);
    {
        std::lock_guard<std::mutex> lock(m_ringAssemblerMutex);
        m_ringReadyFromRound = {};
        m_ringInputRevision = 0;
    }
    if (m_netController && !m_netController->setFrontendFilterConfig(filter, revision)) {
        error = QStringLiteral("成像滤波配置不可用");
        return false;
    }
    m_ringImageFrontend = filter;
    const auto& image = m_imagingController->ringConfig();
    m_scanImageMask=ChannelNaming::selectionMask(image.enabledChannels);
    const auto recon = ringLogicalTriggersPerRound(image.alinesPerFrame, image.enabledChannelCount);
    const auto skip = m_imagingController->ringScanOverlapAlines() / image.enabledChannelCount;
    const paimage::RingRoundDirection::Window window{std::uint64_t(skip), std::uint64_t(recon), revision};
    m_ringRoundDirection.prepareWindow(window);
    m_ringImagingTriggerLimit = window.triggerLimit();
    if (m_netController) m_netController->setRingImagingTriggerLimit(m_ringImagingTriggerLimit);
    m_preparedImageRevision = revision;
    {
        std::lock_guard<std::mutex> lock(m_ringAssemblerMutex);
        m_ringInputRevision = revision;
        m_ringInputSamples = m_imagingController->ringConfig().sampDepth;
    }
    m_ringRoundDirection.request(m_geometry ? std::get<2>(*m_geometry) : m_imagingController->ringConfig().sectorCcw);
    m_measurementRingImagingAvailable.store(true, std::memory_order_release);
    recordDiagnosticAction(QStringLiteral("imaging_revision_prepared"),
        {{"revision",QString::number(revision)},{"channels",ringInputChannels()},
         {"skipTriggers",skip},{"reconTriggers",recon},{"triggerLimit",skip+recon},
         {"samples",m_imagingController->ringConfig().sampDepth},
         {"measurementSession",QString::number(source ? source->measurementSession : 0)}});
    return true;
}

void MainWindow::freezeMeasurementConfig(bool frozen)
{
    m_measurementConfigFrozen = frozen;
    if (!frozen) {
        std::lock_guard<std::mutex> lock(m_ringAssemblerMutex);
        m_ringAdmissionSession = 0;
        m_ringReadyFromRound = {};
        m_roundUi.clearPreviewRound();
    }
    const bool serviceActive = (m_imagingController && m_imagingController->hasActiveService()) ||
        (m_chkRealtimeImaging && m_chkRealtimeImaging->isChecked());
    setImagingParamControlsEnabled(!serviceActive);
    if (!frozen && !m_closing) updateRingImagingStatus();
}

bool MainWindow::imagingConfigLocked() const
{
    return m_chkRealtimeImaging && m_chkRealtimeImaging->isChecked();
}

bool MainWindow::measurementActionsAvailable() const
{
    return !m_closing && m_isListening && !m_listenerStopping && m_netController &&
           m_netController->isRunning() && m_isMeasuring;
}

void MainWindow::refreshMeasurementControls()
{
    const bool listening=!m_closing && m_isListening && !m_listenerStopping && m_netController && m_netController->isRunning();
    ui->btnStartMeasure->setEnabled(listening);
    ui->chkAutoSave->setEnabled(listening && m_isMeasuring);
    ui->btnToggleSave->setEnabled(listening && m_isMeasuring && !m_autoSaveEnabled);
    refreshRealtimeToggleAccess();
}

void MainWindow::resetRawSaveControls()
{
    m_reconSaveEnabled=false;
    syncTimeoutPngSettings();
    setBtnText(ui->btnToggleSave,"开始保存");
    ui->btnToggleSave->setProperty("state",QVariant());
    ui->btnToggleSave->style()->unpolish(ui->btnToggleSave);
    ui->btnToggleSave->style()->polish(ui->btnToggleSave);
    ui->edtSaveDir->setEnabled(true); ui->btnSelectDir->setEnabled(true);
    ui->edtTriggersPerFile->setEnabled(true); ui->edtFileSuffix->setEnabled(true);
    refreshMeasurementControls();
}

void MainWindow::stopManualSaving()
{
    if (!m_netController || m_autoSaveEnabled || !m_netController->isSaving()) return;
    m_netController->stopSaving();
    finalizeRingVideo(QStringLiteral("save_stopped"));
    resetRawSaveControls();
    logMessage("已请求停止保存");
}

void MainWindow::endMeasurementActions(quint64 session, bool releaseRaw)
{
    if (releaseRaw && m_netController) {
        if (m_netController->isSaving()) m_netController->stopSaving();
        if (m_autoSaveEnabled) m_netController->disableAutoSave();
    }
    { QSignalBlocker b(ui->chkAutoSave); ui->chkAutoSave->setChecked(false); }
    m_autoSaveEnabled=false;
    m_autoSavePresentation.reset();
    resetRawSaveControls();

    { QSignalBlocker b(m_chkRealtimeImaging); m_chkRealtimeImaging->setChecked(false); }
    m_restartRingOnSvcStop=false;
    m_imagingEnabled=false;
    m_imagingTimer->stop();
    m_imagingServiceReady.store(false,std::memory_order_release);
    m_ringSnapshotAdmissionBlocked.store(true,std::memory_order_release);
    if (m_imagingBypass) m_imagingBypass->setServiceReady(false);
    stopRingFeedWorker();
    if (m_imagingController && m_imagingController->hasActiveService() && !m_drainingImageSession) {
        if (session && m_imagingController->isRingMode() && m_imagingController->isRunning()) {
            m_drainingImageSession=session;
            m_drainingImageLifecycle=m_imagingController->serviceLifecycleToken();
        } else if (!m_imagingController->isStopping()) {
            m_imagingController->stopSvc();
        }
    }
    setRingImagingStatusText(QStringLiteral("成像已停止"));
    syncImagingConfigAccess();
    refreshMeasurementControls();
    advanceStoppedImaging();
}

void MainWindow::advanceStoppedImaging()
{
    const auto session=m_drainingImageSession;
    if (!session || m_closing) return;
    auto *ctrl=m_imagingController;
    if (ctrl && ctrl->hasActiveService() && ctrl->serviceLifecycleToken()==m_drainingImageLifecycle) {
        // freezeMeasurementConfig(false) serialized the same assembler fence
        // as the input path. Only already-submitted terminals can still be
        // returned; CPU-side PNG jobs have their own lifetime.
        {
            const std::lock_guard<std::mutex> guard(m_ringAssemblerMutex);
            for (const auto& item:m_terminalPngTargets)
                if (item.first.measurementSession==session && item.second.submitIndex &&
                    !item.second.terminalFailed && item.second.expiryNs>paimage::SocketReceiver::now()) return;
        }
        if (m_ringVideoRecorder && m_ringVideoRecorder->awaitingTerminalForSession(session)) return;
        if (!ctrl->isStopping()) ctrl->stopSvc();
    }
    // Active-but-stopping still disables re-entry through refreshRealtimeToggleAccess.
    m_drainingImageSession=0;
    refreshMeasurementControls();
}

void MainWindow::refreshRealtimeToggleAccess()
{
    if (!m_chkRealtimeImaging) return;
    bool enabled = measurementActionsAvailable() && !m_drainingImageSession && m_imagingController && !m_editor;
    if (enabled) {
        const bool checked = m_chkRealtimeImaging->isChecked();
        if (m_imagingController->isStopping())
            enabled = checked && m_restartRingOnSvcStop; // Auto-restart remains cancellable.
        else if (!checked)
            enabled = !m_imagingController->hasActiveService() || m_imagingController->isRunning();
    }
    m_chkRealtimeImaging->setEnabled(enabled);
}

void MainWindow::syncImagingConfigAccess()
{
    const bool locked = imagingConfigLocked();
    if (m_btnImagingConfig) m_btnImagingConfig->setEnabled(!locked && !m_editor);
    if (m_cmbImagingMode) m_cmbImagingMode->setEnabled(!locked && !m_editor);
    if (m_ringConfigDialog) m_ringConfigDialog->setEditingLocked(locked);
    if (m_imagingConfigDialog) m_imagingConfigDialog->setEnabled(!locked);
}

void MainWindow::setImagingParamControlsEnabled(bool enable)
{
    syncImagingConfigAccess(); // Also covers rollbacks using QSignalBlocker.
    enable = enable && !m_measurementConfigFrozen;
    if (ui->edtDataTime)    ui->edtDataTime->setEnabled(enable);
    if (ui->edtADelay)      ui->edtADelay->setEnabled(enable);
    if (ui->edtBDelay)      ui->edtBDelay->setEnabled(enable);
}

void MainWindow::onDisplayTypeChanged(int index)
{
    // 显示类型仅控制通道信号视图（差分相位/瞬时频率）；
    // 成像方式（线性/环形扫描）由“实时成像”分组框中的 cmbImagingMode 控制
    ui->stackedMainDisplay->setCurrentIndex(0);
    ui->stackedDisplayMode->setCurrentIndex(m_isTileView ? 1 : 0);
    logMessage(index == DM_PHASE ? "切换到差分相位显示" : "切换到瞬时频率显示");
    for (int i = 0; i < CARDS_PER_DISPLAY_GROUP; ++i)
        for (int j = 0; j < 2; ++j)
            if (m_stackedWidgets[i][j])
                m_stackedWidgets[i][j]->setCurrentIndex(index);

    if (!m_loadingSettings) {
        saveSettings();
    }
}

void MainWindow::onImagingModeChanged(int index)
{
    // 成像方式：0=线性扫描（重建图像在独立弹窗显示，主窗口继续显示时域信号），
    //          1=环形扫描（主窗口保留通道监视，重建图像在独立弹窗显示）
    ui->stackedMainDisplay->setCurrentIndex(0);
    ui->stackedDisplayMode->setCurrentIndex(m_isTileView ? 1 : 0);
    if (index == 0) {
        for (int i = 0; i < CARDS_PER_DISPLAY_GROUP; ++i)
            for (int j = 0; j < 2; ++j)
                if (m_stackedWidgets[i][j])
                    m_stackedWidgets[i][j]->setCurrentIndex(ui->cmbDisplayType->currentIndex());
        logMessage("切换到线性扫描成像模式（重建图像在独立窗口显示）");
    } else {
        for (int i = 0; i < CARDS_PER_DISPLAY_GROUP; ++i)
            for (int j = 0; j < 2; ++j)
                if (m_stackedWidgets[i][j])
                    m_stackedWidgets[i][j]->setCurrentIndex(DM_FREQ);
        logMessage("切换到环形扫描成像模式（重建图像在独立窗口显示）");
    }
    if (!m_loadingSettings) {
        saveSettings();
    }
}

void MainWindow::onRefreshRateChanged(int value)
{
    m_displayInterval = value;
    logMessage(QString("显示刷新间隔已设置为每 %1 个触发更新一次").arg(value));
}

// =====================================================================
// 30fps pull 模式刷新（替代旧项目的 push 信号）
// =====================================================================
void MainWindow::onDisplayRefresh()
{
    if (!m_displayEnabled || !m_netController) return;
    ++m_refreshCounter;
    if (!m_forceRefreshOnce && (m_refreshCounter % m_displayInterval != 0)) return;
    m_forceRefreshOnce = false;
    ++m_displayTickCount;

    const int displayMode = ui->cmbDisplayType->currentIndex();
    const bool ringMode = (m_cmbImagingMode && m_cmbImagingMode->currentIndex() == 1);
    const int effMode = ringMode ? DM_FREQ : displayMode;
    const bool isTileView = m_isTileView;

    int tabSlot = -1, tabCh = -1;
    if (!isTileView) {
        const int tabIdx = ui->tabWidget->currentIndex();
        tabSlot = tabIdx / 2;
        tabCh   = tabIdx % 2;
    }

    auto toQVec = [](const std::vector<double> &v) {
        QVector<double> r(static_cast<int>(v.size()));
        for (int k = 0; k < static_cast<int>(v.size()); ++k) r[k] = v[k];
        return r;
    };

    const int pkStartInput = ui->edtPkStart->text().toInt();
    const int pkEndInput   = ui->edtPkEnd->text().toInt();
    bool anyUpdated = false;

    for (int slotIdx = 0; slotIdx < CARDS_PER_DISPLAY_GROUP; ++slotIdx) {
        const int globalCard = m_currentGroup * CARDS_PER_DISPLAY_GROUP + slotIdx;
        if (globalCard >= m_nCards) break;
        if (!isTileView && slotIdx != tabSlot) continue;

        DisplayBuffer *db = m_netController->displayBuffer(globalCard);
        if (!db) continue;
        DisplayBuffer::Snapshot snap;
        if (!db->tryRead(snap) || !snap.valid) continue;

        if (slotIdx == 0) {
            static int diagCount = 0;
            if (++diagCount <= 5) {
                logDiagnosticMessage(QString("[显示] 卡%1 读到%2点 phaseA[0]=%3 freqA[0]=%4")
                    .arg(globalCard).arg(snap.freqA.size())
                    .arg(snap.phaseA.empty() ? 0 : snap.phaseA[0], 0, 'f', 2)
                    .arg(snap.freqA.empty() ? 0 : snap.freqA[0], 0, 'f', 2));
            }
        }

        const QVector<double> freqA  = toQVec(snap.freqA);
        const QVector<double> freqB  = toQVec(snap.freqB);
        const QVector<double> phaseA = toQVec(snap.phaseA);
        const QVector<double> phaseB = toQVec(snap.phaseB);

        // 滤波已在 FrontendPreprocessing 的唯一滤波插入点
        // FrontendPreprocessor::processFrontendSignal() 完成（逐 A-line 独立的
        // 高/低通零相位滤波，只作用于 frontend clone 的 freqA/freqB）。
        // UI 侧只做视窗裁切与渲染：crop → 时域/P-P/FFT，不再接入任何滤波。
        const int nPts = qMin(qMin(freqA.size(), freqB.size()),
                              qMin(phaseA.size(), phaseB.size()));
        if (nPts <= 0) continue;
        int pkStart = 0, pkEnd = nPts;
        computePkRange(nPts, pkStartInput, pkEndInput, &pkStart, &pkEnd);
        const int len = pkEnd - pkStart;
        if (len <= 0) continue;

        const QVector<double> freqAView  = freqA.mid(pkStart, len);
        const QVector<double> freqBView  = freqB.mid(pkStart, len);
        const QVector<double> phaseAView = phaseA.mid(pkStart, len);
        const QVector<double> phaseBView = phaseB.mid(pkStart, len);
        QVector<double> xAxis(len);
        for (int k = 0; k < len; ++k) xAxis[k] = pkStart + k;

        if (!isTileView) {
            if (tabCh == 0)
                updatePlot(slotIdx, 0, effMode == DM_PHASE ? phaseAView : freqAView,
                           freqAView, xAxis);
            else
                updatePlot(slotIdx, 1, effMode == DM_PHASE ? phaseBView : freqBView,
                           freqBView, xAxis);

            QCustomPlot *specPlot = m_plotsSpectrum[slotIdx][tabCh];
            if (effMode == DM_FREQ && specPlot && specPlot->isVisible()) {
                const QVector<double> &trace = (tabCh == 0) ? freqAView : freqBView;
                const QVector<double> mag = computeMagnitudeSpectrum(trace);
                if (!mag.isEmpty())
                    updateSpectrumPlot(slotIdx, tabCh, makeSpectrumBins(mag.size()), mag);
            }
            anyUpdated = true;
        } else {
            updatePlot(slotIdx, 0, effMode == DM_PHASE ? phaseAView : freqAView,
                       freqAView, xAxis, false);
            updatePlot(slotIdx, 1, effMode == DM_PHASE ? phaseBView : freqBView,
                       freqBView, xAxis, false);
            anyUpdated = true;
        }
    }

    if (isTileView && anyUpdated) {
        for (int s = 0; s < CARDS_PER_DISPLAY_GROUP; ++s) {
            const int gc = m_currentGroup * CARDS_PER_DISPLAY_GROUP + s;
            if (gc >= m_nCards) break;
            QCustomPlot *plt0 = (effMode == DM_PHASE) ? m_plotsPhase[s][0] : m_plotsFrequency[s][0];
            QCustomPlot *plt1 = (effMode == DM_PHASE) ? m_plotsPhase[s][1] : m_plotsFrequency[s][1];
            if (plt0) plt0->replot(QCustomPlot::rpQueuedReplot);
            if (plt1) plt1->replot(QCustomPlot::rpQueuedReplot);
        }
    }
}

// =====================================================================
// updatePlot（完整保留旧项目逻辑）
// =====================================================================
void MainWindow::updatePlot(int cardId, int channel,
                             const QVector<double> &data,
                             const QVector<double> &frequency,
                             const QVector<double> &xAxis,
                             bool doReplot)
{
    if (cardId < 0 || cardId >= CARDS_PER_DISPLAY_GROUP || channel < 0 || channel >= 2) return;
    if (data.isEmpty()) return;

    // 范围裁切已在 onDisplayRefresh() 完成；这里不得再次裁切。
    auto syncViewport = [](QCustomPlot *plot) {
        if (plot && plot->openGl()) plot->setOpenGl(false);
    };

    try {
        int displayMode = ui->cmbDisplayType->currentIndex();
        if (m_cmbImagingMode && m_cmbImagingMode->currentIndex() == 1)
            displayMode = DM_FREQ;

        QVector<double> x = xAxis;
        if (x.isEmpty()) {
            x.resize(data.size());
            for (int i = 0; i < data.size(); ++i) x[i] = i;
        }

        if (displayMode == DM_PHASE) {
            QCustomPlot *plotPhase = m_plotsPhase[cardId][channel];
            if (!plotPhase || plotPhase->graphCount() == 0) return;
            syncViewport(plotPhase);
            plotPhase->graph(0)->setData(x, data);
            if (m_firstPlot[cardId][channel]) {
                plotPhase->rescaleAxes(); m_firstPlot[cardId][channel] = false;
            } else if (m_autoRescalePlot[cardId][channel] &&
                       (m_displayTickCount % kAutoRescaleEveryTick == 0)) {
                plotPhase->rescaleAxes();
            }
            if (m_pkpkLabels[cardId][channel]) {
                double mn = data[0], mx = data[0];
                for (int i = 1; i < data.size(); ++i) {
                    if (data[i] < mn) mn = data[i];
                    if (data[i] > mx) mx = data[i];
                }
                m_pkpkLabels[cardId][channel]->setText(
                    QString("峰峰值: %1 rad").arg(mx - mn, 0, 'f', 3));
            }
            if (doReplot) plotPhase->replot(QCustomPlot::rpQueuedReplot);
        } else if (displayMode == DM_FREQ) {
            QCustomPlot *plotFreq = m_plotsFrequency[cardId][channel];
            if (!plotFreq || plotFreq->graphCount() == 0 || frequency.isEmpty()) return;
            syncViewport(plotFreq);
            double mn = frequency[0], mx = frequency[0];
            for (int i = 1; i < frequency.size(); ++i) {
                if (frequency[i] < mn) mn = frequency[i];
                if (frequency[i] > mx) mx = frequency[i];
            }
            if (m_pkpkLabels[cardId][channel])
                m_pkpkLabels[cardId][channel]->setText(
                    QString("峰峰值: %1 kHz").arg(mx - mn, 0, 'f', 2));
            plotFreq->graph(0)->setData(x, frequency);
            if (m_firstPlot[cardId][channel]) {
                plotFreq->rescaleAxes(); m_firstPlot[cardId][channel] = false;
            } else if (m_autoRescalePlot[cardId][channel] &&
                       (m_displayTickCount % kAutoRescaleEveryTick == 0)) {
                plotFreq->rescaleAxes();
            }
            if (doReplot) plotFreq->replot(QCustomPlot::rpQueuedReplot);
        }
    } catch (...) {}
}

// =====================================================================
// updateSpectrumPlot — 瞬时频率模式下方频域幅值谱
// =====================================================================
void MainWindow::updateSpectrumPlot(int cardId, int channel,
                                    const QVector<double> &xAxis,
                                    const QVector<double> &magnitude,
                                    bool doReplot)
{
    if (cardId < 0 || cardId >= CARDS_PER_DISPLAY_GROUP || channel < 0 || channel >= 2) return;
    QCustomPlot *plot = m_plotsSpectrum[cardId][channel];
    if (!plot || plot->graphCount() == 0 || magnitude.isEmpty()) return;

    // 频域图使用软件渲染，避免与上方时域图叠加时的 OpenGL 缓冲覆盖问题（工作四）；
    // 软件渲染下视口由 resizeEvent 自动维护，无需手动同步
    if (plot->openGl()) plot->setOpenGl(false);

    const bool firstData = (plot->graph(0)->data()->size() == 0);
    plot->graph(0)->setData(xAxis, magnitude);

    // 首帧或开启自适应时自动标定坐标轴；关闭自适应后保留用户右键设置的范围
    if (firstData || m_autoRescaleSpectrum[cardId][channel]) {
        if (xAxis.size() == magnitude.size() && !xAxis.isEmpty()) {
            double xMax = xAxis.last();
            if (xMax <= 0) xMax = 1.0;
            plot->xAxis->setRange(0, xMax);
        }
        double maxMag = 0.0;
        for (double v : magnitude)
            if (v > maxMag) maxMag = v;
        plot->yAxis->setRange(0.0, maxMag > 0.0 ? maxMag * 1.05 : 1.0);
    }

    if (doReplot) plot->replot(QCustomPlot::rpQueuedReplot);
}

// =====================================================================
// 统计更新（1Hz/2Hz）
// =====================================================================
QString MainWindow::formatCardStatusText(int cardNumber,
                                         const CardStats::Snapshot& stats,
                                         const CardStatusFormatting::RoundDisplay& round)
{
    return CardStatusFormatting::text(cardNumber, stats, round);
}

QString MainWindow::formatCardStatusTooltip(const CardStats::Snapshot& stats,
                                            const CardStatusFormatting::RoundDisplay& round)
{
    return CardStatusFormatting::tooltip(stats, round);
}

// UI thread only. Listener slots describe the possible input pairs, not
// device identities, actual arrivals, or proof that either signal is valid.
QJsonObject MainWindow::ringInputChannels() const
{
    const int count = m_netController ? m_netController->activePaimageSlots() : 0;
    const auto active = m_imagingController && m_imagingController->isRingMode()
        ? ChannelNaming::selectionMask(m_imagingController->ringConfig().enabledChannels) : 0u;
    return {{"controllerMask", int(active)},
            {"acceptedMask", m_ringConfigDialog ? int(m_ringConfigDialog->acceptedChannelMask()) : -1},
            {"draftMask", m_ringConfigDialog ? int(m_ringConfigDialog->draftChannelMask()) : -1},
            {"pendingNextMeasurement", m_ringConfigDialog && m_ringConfigDialog->hasPendingMeasurementConfig()},
            {"measurementFrozen", m_measurementConfigFrozen},
            {"listenerSlots", count}, {"listenerMask", int(ChannelNaming::addressableMask(count))}};
}

QString MainWindow::ringInputWarning() const
{
    if (!m_netController || !m_isMeasuring || !m_imagingBypass || !m_imagingController ||
        !m_imagingController->isRingMode() || !m_imagingController->isRunning()) return {};
    const auto s = m_imagingBypass->snapshot();
    if (!s.enabled || !s.serviceReady)
        return QStringLiteral("成像输入未启用");
    const auto active = ChannelNaming::selectionMask(m_imagingController->ringConfig().enabledChannels);
    if (active != s.configuredMask)
        return QStringLiteral("成像输入与生效通道不一致");
    const int count = m_netController->activePaimageSlots();
    if (count > 0) {
        const auto missing = active & ~ChannelNaming::addressableMask(count);
        if (missing)
            return QStringLiteral("监听缺少所选通道：%1")
                .arg(ChannelNaming::maskNames(missing));
    }
    return {};
}

void MainWindow::clearSequenceSkew()
{
    if (m_skewWarning) m_skewWarning->close();
    m_skewSession=0;
    for (int i=0;i<CARDS_PER_BOX;++i)
        if (m_lblStats[i]) m_lblStats[i]->setStyleSheet(m_statsStyle[i]);
    if (m_imagingEnabled) setRingImagingStatusText(QStringLiteral("等待新测量"));
}

void MainWindow::onUpdateStatistics()
{
    // 告警冷却递减（每 2s timer tick 减 1）
    if (m_saveWarnCooldown > 0) --m_saveWarnCooldown;

    if (m_imagingBypass) {
        const auto s = m_imagingBypass->snapshot();
        if (m_imagingEnabled && !m_closing &&
            m_roundUi.snapshot().reconProgressState == paimage::RingReconProgressState::Waiting)
            updateRingImagingStatus();
        if (auto *recorder = DiagnosticRecorder::instance()) {
            const auto decision = [](const ImagingBypass::InputDecision& d) {
                if (d.cardId < 0) return QJsonObject{};
                return QJsonObject{{"measurementSession", QString::number(d.measurementSession)},
                                   {"roundGeneration", QString::number(d.roundGeneration)},
                                   {"cardId", d.cardId}, {"mask", int(d.channelMask)},
                                   {"enabled", d.enabled}, {"serviceReady", d.serviceReady}};
            };
            RingBlockAssembler::Snapshot assembly;
            {
                std::lock_guard<std::mutex> lock(m_ringAssemblerMutex);
                if (m_ringAssembler) assembly = m_ringAssembler->snapshot();
            }
            recorder->recordEvent(QStringLiteral("imaging.bypass"),
                                  QStringLiteral("imaging_queue_snapshot"),
                                  DiagnosticRecorder::Severity::Info,
                {{QStringLiteral("session"), QString::number(s.activeSession)},
                 {QStringLiteral("enqueueAttempts"), QString::number(s.attempts)},
                 {QStringLiteral("enqueued"), QString::number(s.accepted)},
                 {QStringLiteral("dequeued"), QString::number(s.dequeued)},
                 {QStringLiteral("currentDepth"), QString::number(s.currentDepth)},
                 {QStringLiteral("peakDepth"), QString::number(s.peakDepth)},
                 {QStringLiteral("processed"), QString::number(s.processed)},
                 {QStringLiteral("processFailed"), QString::number(s.processFailed)},
                 {QStringLiteral("dropDisabled"), QString::number(s.droppedDisabled)},
                 {"disabledCounterScope", "bypass_lifetime"},
                 {"dropDisabledGlobal", QString::number(s.disabledGlobal)},
                 {"dropDisabledCardRange", QString::number(s.disabledCardRange)},
                 {"dropDisabledChannelMask", QString::number(s.disabledChannelMask)},
                 {"dropDisabledWorker", QString::number(s.disabledWorker)},
                 {"dropDisabledClear", QString::number(s.disabledClear)},
                 {"lastDisabledGlobal", decision(s.lastGlobal)},
                 {"lastDisabledCardRange", decision(s.lastCardRange)},
                 {"lastDisabledChannelMask", decision(s.lastChannelMask)},
                 {"feedEnabled", s.enabled}, {"feedReady", s.serviceReady},
                 {"feedMask", int(s.configuredMask)}, {"observedSlotMask", qint64(s.observedSlotMask)},
                 {"channels", ringInputChannels()},
                 {QStringLiteral("dropQueueFull"), QString::number(s.droppedQueueFull)},
                 {QStringLiteral("dropQueueBusy"), QString::number(s.droppedQueueBusy)},
                 {QStringLiteral("dropStopping"), QString::number(s.droppedStopping)},
                 {QStringLiteral("dropInvalidFrame"), QString::number(s.droppedInvalidFrame)},
                 {QStringLiteral("dropStaleSession"), QString::number(s.droppedStaleSession)},
                 {QStringLiteral("dropServiceNotReady"), QString::number(s.droppedServiceNotReady)},
                 {QStringLiteral("dropCallbackFailed"), QString::number(s.droppedCallbackFailed)},
                 {QStringLiteral("dropOnClear"), QString::number(s.droppedOnClear)},
                 {QStringLiteral("blocksFormed"), QString::number(s.blocksFormed)},
                 {QStringLiteral("blocksSubmitted"), QString::number(s.blocksSubmitted)},
                 {QStringLiteral("blocksSkipped"), QString::number(s.blocksSkipped)},
                 {QStringLiteral("blockExceptions"), QString::number(s.blockExceptions)},
                 {QStringLiteral("skippedOverlapCardGroups"), QString::number(assembly.skippedOverlapCardGroups)},
                 {QStringLiteral("reorderPendingTriggers"), QString::number(assembly.pendingCount)},
                 {QStringLiteral("reorderEvictedTriggers"), QString::number(assembly.pendingEvictions)},
                 {QStringLiteral("reorderIncompleteBlocks"), QString::number(assembly.incompleteBlocks)},
                 {QStringLiteral("maxSubmitNs"), QString::number(s.maxSubmitNs)},
                 {QStringLiteral("maxWorkerNs"), QString::number(s.maxWorkerNs)}});
        }
    }

    // Faults are identified by rawSaveHealthChanged, not by a button label.
    if (m_isMeasuring && !m_listenerStopping && !m_autoSaveEnabled && m_reconSaveEnabled &&
        m_netController && !m_netController->isSaving()) resetRawSaveControls();

    // 计算当前组实际包含的卡数（最后一组可能不足4张）
    int firstGlobal = m_currentGroup * CARDS_PER_DISPLAY_GROUP;
    int cardsInGroup = std::min(CARDS_PER_DISPLAY_GROUP, m_nCards - firstGlobal);
    if (cardsInGroup < 0) cardsInGroup = 0;

    if (!m_netController) {
        for (int i = 0; i < CARDS_PER_DISPLAY_GROUP; ++i) {
            int virtualCardNum = firstGlobal + i + 1;
            if (i < cardsInGroup)
                m_lblStats[i]->setText(QString("卡%1: 等待连接...").arg(virtualCardNum));
            else
                m_lblStats[i]->setText(QString("--"));
            m_lblStats[i]->setToolTip(QString());
        }
        return;
    }

    const double HIGH_RATE_THRESHOLD = 800.0;
    bool anyExceeds = false;

    // One round-consistent view for all card rows; don't block the GUI on the source.
    auto roundSnapshot = m_netController->tryCardRoundDisplaySnapshot();
    if (roundSnapshot && m_syncDisplaySession &&
        roundSnapshot->round.measurementSession!=m_syncDisplaySession) roundSnapshot.reset();
    if (m_skewSession && m_imagingEnabled)
        setRingImagingStatusText(QStringLiteral("跨卡失步，成像暂停，本圈未完整"));

    for (int i = 0; i < CARDS_PER_DISPLAY_GROUP; ++i) {
        int globalCard = firstGlobal + i;
        int virtualCardNum = globalCard + 1;

        if (i >= cardsInGroup) {
            m_lblStats[i]->setText(QString("--"));
            m_lblStats[i]->setToolTip(QString());
            continue;
        }

        auto statsOpt = m_netController->getCardStats(globalCard);
        if (statsOpt.has_value()) {
            const auto &s = statsOpt.value();
            if (s.recvMbps > HIGH_RATE_THRESHOLD) anyExceeds = true;

            const auto roundDisplay = roundSnapshot ? CardStatusFormatting::row(*roundSnapshot, globalCard)
                                                    : CardStatusFormatting::RoundDisplay{};
            if (m_skewSession || (roundSnapshot && roundSnapshot->sequenceSkewDetected))
                m_lblStats[i]->setStyleSheet("color:#ffd4ce;background-color:#752a24;font-weight:bold;");
            else if (roundSnapshot && m_lblStats[i]->styleSheet().contains("#752a24"))
                m_lblStats[i]->setStyleSheet(m_statsStyle[i]);
            m_lblStats[i]->setText(formatCardStatusText(virtualCardNum, s, roundDisplay));
            m_lblStats[i]->setToolTip(formatCardStatusTooltip(s, roundDisplay) + m_observationTooltip);

            // 存储队列满 → 非阻塞告警（冷却期内不重复）
            uint64_t newDisc = s.saveQueueDiscards;
            if (newDisc < m_prevSaveDiscards[globalCard])
                m_prevSaveDiscards[globalCard] = newDisc;  // 控制器重建后重置
            const uint64_t delta = newDisc - m_prevSaveDiscards[globalCard];
            m_prevSaveDiscards[globalCard] = newDisc;
            if (delta > 0 && m_saveWarnCooldown == 0) {
                logMessage(QString("⚠ 卡%1: 存储队列已满（存队: %2/400），本周期丢失 %3 帧。"
                    "请将存储目录改到更快的磁盘，或减少同时存储的卡数")
                    .arg(virtualCardNum)
                    .arg(s.saveQueueDepth)
                    .arg(delta));
                m_saveWarnCooldown = 5;  // ~10秒不重复告警（2s定时器 × 5）
            }
        } else {
            m_lblStats[i]->setText(QString("卡%1: 等待连接...").arg(virtualCardNum));
            m_lblStats[i]->setToolTip(QString());
        }
    }

    if (anyExceeds && !m_highDataRateWarningShown && m_isMeasuring) {
        m_highDataRateWarningShown = true;
        showRateWarning(HIGH_RATE_THRESHOLD);
        logMessage(QString(" 警告：检测到高数据速率（>%1 Mb/s）").arg(HIGH_RATE_THRESHOLD));
    }
}

// =====================================================================
// 日志
// =====================================================================
void MainWindow::logMessage(const QString &message)
{
    QString timestamp = QDateTime::currentDateTime().toString("hh:mm:ss");
    ui->txtLog->append(QString("[%1] %2").arg(timestamp).arg(message));
    QTextCursor cursor = ui->txtLog->textCursor();
    cursor.movePosition(QTextCursor::End);
    ui->txtLog->setTextCursor(cursor);
    ui->txtLog->ensureCursorVisible();
    logDiagnosticMessage(message);
}

void MainWindow::logDiagnosticMessage(const QString &message)
{
    if (auto *recorder = DiagnosticRecorder::instance()) {
        QJsonObject fields{{QStringLiteral("source"), QStringLiteral("ui")}};
        if (!m_diagnosticListenId.isEmpty())
            fields.insert(QStringLiteral("listenId"), m_diagnosticListenId);
        recorder->logText(message, DiagnosticRecorder::Severity::Info, fields);
    }
}

void MainWindow::recordDiagnosticAction(const QString &action,
                                        const QJsonObject &fields)
{
    auto *recorder = DiagnosticRecorder::instance();
    if (!recorder) return;
    QJsonObject actionFields = fields;
    actionFields.insert(QStringLiteral("source"), QStringLiteral("ui"));
    if (!m_diagnosticListenId.isEmpty())
        actionFields.insert(QStringLiteral("listenId"), m_diagnosticListenId);
    recorder->recordEvent(QStringLiteral("ui.action"), action,
                          DiagnosticRecorder::Severity::Info, actionFields);
}

QJsonObject MainWindow::diagnosticAcquisitionSnapshot(
    const QVector<QString> &targetIPs, const QString &phase) const
{
    QVector<QString> effectiveTargets = targetIPs;
    if (effectiveTargets.isEmpty() && m_netController) {
        const AcqConfig &config = m_netController->config();
        for (const std::string &ip : config.targetIPs)
            effectiveTargets.append(QString::fromStdString(ip));
    }

    QJsonArray targetArray;
    for (const QString &ip : effectiveTargets) targetArray.append(ip);
    QJsonObject result{
        {QStringLiteral("kind"), QStringLiteral("acquisition")},
        {QStringLiteral("phase"), phase},
          {QStringLiteral("source"), QStringLiteral("ui")},
          {QStringLiteral("listenId"), m_diagnosticListenId},
          {QStringLiteral("targetSource"), m_activeTargetSource},
          {QStringLiteral("nCards"), effectiveTargets.isEmpty() ? m_nCards : effectiveTargets.size()},
        {QStringLiteral("targetIPs"), targetArray},
        {QStringLiteral("localBindIP"), m_localBindIP},
        {QStringLiteral("scanBaseIP"), m_scanBaseIP},
        {QStringLiteral("scanIPCount"), m_scanIPCount},
        {QStringLiteral("dataTimeNs"), ui->edtDataTime->text().toInt()},
        {QStringLiteral("delayA"), ui->edtADelay->text().toInt()},
        {QStringLiteral("delayB"), ui->edtBDelay->text().toInt()},
        {QStringLiteral("displayFullResolution"), true},
        {QStringLiteral("bitsPerChannel"), m_bitsPerChannel},
        {QStringLiteral("sampleIntervalNs"), m_sampleIntervalNs},
        {QStringLiteral("sampleRateHz"), static_cast<double>(FPGA_ADC_FREQ_HZ)},
        {QStringLiteral("sampleRateSource"), QStringLiteral("FPGA_ADC_FREQ_HZ (250MHz)")}
    };
    const auto fpga = fpgaDiagnostic();
    if (!fpga.isEmpty()) result["fpga"] = fpga;
    return result;
}

void MainWindow::recordAcquisitionSnapshot(const QVector<QString> &targetIPs,
                                           const QString &phase)
{
    if (auto *recorder = DiagnosticRecorder::instance()) {
        const QJsonObject snapshot = diagnosticAcquisitionSnapshot(targetIPs, phase);
        recorder->recordSettingsSnapshot(snapshot);
        if (phase.startsWith(QStringLiteral("listen")))
            recorder->recordNetworkSnapshot(snapshot);
    }
}

void MainWindow::onDiagnosticStatusTick()
{
    settlePendingTerminalPngs();
    advanceStoppedImaging();
    auto *recorder = DiagnosticRecorder::instance();
    if (!recorder) return;

    const DiagnosticRecorder::Status status = recorder->status();
    const auto &drops = status.drops;
    const bool hasIssue = status.writeError
        || drops.queueDropped > 0
        || drops.criticalQueueDropped > 0
        || drops.noiseDropped > 0
        || drops.writeFallbackDropped > 0;
    const bool previousIssue = m_diagnosticLastWriteError
        || m_diagnosticLastQueueDropped > 0
        || m_diagnosticLastCriticalQueueDropped > 0
        || m_diagnosticLastNoiseDropped > 0
        || m_diagnosticLastFallbackDropped > 0;
    const bool changed = !m_diagnosticStatusInitialized
        || status.writeError != m_diagnosticLastWriteError
        || status.writeErrorText != m_diagnosticLastWriteErrorText
        || drops.queueDropped != m_diagnosticLastQueueDropped
        || drops.criticalQueueDropped != m_diagnosticLastCriticalQueueDropped
        || drops.noiseDropped != m_diagnosticLastNoiseDropped
        || drops.writeFallbackDropped != m_diagnosticLastFallbackDropped;

    m_diagnosticStatusInitialized = true;
    m_diagnosticLastWriteError = status.writeError;
    m_diagnosticLastWriteErrorText = status.writeErrorText;
    m_diagnosticLastQueueDropped = drops.queueDropped;
    m_diagnosticLastCriticalQueueDropped = drops.criticalQueueDropped;
    m_diagnosticLastNoiseDropped = drops.noiseDropped;
    m_diagnosticLastFallbackDropped = drops.writeFallbackDropped;

    if (!hasIssue) {
        if (previousIssue) {
            statusBar()->showMessage(QStringLiteral("诊断日志写入状态已恢复"), 5000);
            if (m_diagnosticStatusNoticeCount < 5)
                logMessage(QStringLiteral("诊断日志写入状态已恢复"));
        }
        m_diagnosticStatusNoticeCount = 0;
        return;
    }
    if (!changed || m_diagnosticStatusNoticeCount >= 5) return;

    QStringList details;
    if (status.writeError)
        details.append(QStringLiteral("写入失败：%1")
                       .arg(status.writeErrorText.isEmpty()
                                ? QStringLiteral("未知错误") : status.writeErrorText));
    if (drops.queueDropped > 0)
        details.append(QStringLiteral("队列丢弃=%1").arg(drops.queueDropped));
    if (drops.criticalQueueDropped > 0)
        details.append(QStringLiteral("高优先级队列丢弃=%1").arg(drops.criticalQueueDropped));
    if (drops.noiseDropped > 0)
        details.append(QStringLiteral("噪声限流丢弃=%1").arg(drops.noiseDropped));
    if (drops.writeFallbackDropped > 0)
        details.append(QStringLiteral("写入回退丢弃=%1").arg(drops.writeFallbackDropped));

    const QString message = QStringLiteral("诊断日志状态异常：%1").arg(details.join(QStringLiteral("；")));
    ++m_diagnosticStatusNoticeCount;
    statusBar()->showMessage(message, 8000);
    // Update the cached status before logging so this notice cannot recursively
    // retrigger itself through the recorder's own queue accounting.
    logMessage(message);
}

// =====================================================================
// 样式表加载
// =====================================================================
void MainWindow::loadStyleSheet()
{
    QFile styleFile(":/resources/styles.qss");
    if (!styleFile.exists())
        styleFile.setFileName("resources/styles.qss");
    if (styleFile.open(QFile::ReadOnly | QFile::Text)) {
        qApp->setStyleSheet(QLatin1String(styleFile.readAll()));
        styleFile.close();
        logDiagnosticMessage("样式表加载成功");
    } else {
        logMessage(QString("警告：无法加载样式表 - %1").arg(styleFile.fileName()));
    }
}

// =====================================================================
// 设置保存 / 加载
// =====================================================================
void MainWindow::loadSettings()
{
    QSettings settings(paimageSettingsPath(), QSettings::IniFormat);

    // 阻塞信号，防止 setValue 触发 saveSettings 覆写未加载的参数
    ui->spnRefreshRate->blockSignals(true);
    ui->cmbDisplayType->blockSignals(true);
    ui->cmbImagingMode->blockSignals(true);

    // ── 注册表专属配置（无 UI 接口）────────────────────────────────────
    // 采集卡数量：AcquisitionParams/NCards（默认4，有效范围1~MAX_CARDS）
    // 修改方式：regedit → HKCU\Software\MC410T\MC410T_Receiver
    int savedNCards = settings.value("AcquisitionParams/NCards", 4).toInt();
    m_nCards = qBound(1, savedNCards, MAX_CARDS);
    // 控制 socket 本地绑定 IP：NetworkParams/LocalBindIP（默认空，即 INADDR_ANY）
    // 双口网卡（如 ConnectX-5 MCX512A-ACAT）只接一个口时必须填写已连接口的本地IP
    // 修改方式：reg add "HKCU\Software\MC410T\MC410T_Receiver\NetworkParams" /v LocalBindIP /t REG_SZ /d "192.168.0.100" /f
    m_localBindIP = settings.value("NetworkParams/LocalBindIP", "").toString();
    // 网段扫描范围（自动识别采集卡用）：ScanBaseIP 默认 192.168.0.2，ScanIPCount 默认 32
    m_scanBaseIP  = settings.value("NetworkParams/ScanBaseIP", QString(DEFAULT_SCAN_BASE_IP)).toString();
    m_scanIPCount = qBound(1, settings.value("NetworkParams/ScanIPCount", DEFAULT_SCAN_IP_COUNT).toInt(), MAX_CARDS);
    m_targetIPRangeText.clear();  // 尚未识别

    // ══ 数据格式参数（必须在 onDisplayTypeChanged 之前读取，否则 saveSettings 会覆写默认值）══
    // 真实采集采样率固定为 250 MHz（FPGA_ADC_FREQ_HZ，采样间隔 FPGA_ADC_INTERVAL_NS=4ns）。
    // 注册表历史值（AcquisitionParams/SampleIntervalNs）仅保留/回写，用于与线性实例
    // 统一处理；历史遗留的 5.0（200MHz 模拟）不再参与任何链路，避免环形成像
    // 参数窗口与重建核心把 200MHz 当成真实采样率下发。
    // 修改：reg add "HKCU\Software\MC410T\MC410T_Receiver\AcquisitionParams" /v BitsPerChannel /t REG_DWORD /d 32 /f
    m_bitsPerChannel = settings.value("AcquisitionParams/BitsPerChannel", 32).toInt();
    if (m_bitsPerChannel != 16 && m_bitsPerChannel != 32) m_bitsPerChannel = 32;
    m_logicalTriggersPerRound = settings.value("AcquisitionParams/LogicalTriggersPerRound",
        AcqConfig::kDefaultLogicalTriggersPerRound).toInt();
    if (m_logicalTriggersPerRound <= 0)
        m_logicalTriggersPerRound = AcqConfig::kDefaultLogicalTriggersPerRound;
    QString invalidReason;
    m_acquisitionRoundPlan = RoundPolicySettings::loadRingPlan(&invalidReason);
    if (!invalidReason.isEmpty())
        logMessage(QStringLiteral("环形分轮配置无效：%1，回退为每轮 %2 次逻辑触发")
                       .arg(invalidReason).arg(m_logicalTriggersPerRound));
    if (!m_acquisitionRoundPlan.hasGeometry()) {
        const auto policy = RoundPolicySettings::loadDefault();
        m_acquisitionRoundPlan = {0, 0, m_logicalTriggersPerRound,
            policy.startupFilterTriggerCount, policy.disableCountBoundary, m_acquisitionRoundPlan.timeoutSec};
    }
    const double registrySampleIntervalNs =
        settings.value("AcquisitionParams/SampleIntervalNs", FPGA_ADC_INTERVAL_NS).toDouble();
    m_sampleIntervalNs = FPGA_ADC_INTERVAL_NS;   // 全链路唯一采样率来源
    if (registrySampleIntervalNs > 0.0 &&
        std::fabs(registrySampleIntervalNs - FPGA_ADC_INTERVAL_NS) > 1e-9) {
        logMessage(QString("⚠️ 注册表历史采样间隔 %1ns 已统一为 250MHz（4.0ns/点），"
                           "历史值保留不删除，保存参数时会回写 4.0")
                       .arg(registrySampleIntervalNs, 0, 'f', 1));
    }

    ui->edtDataTime->setText(settings.value("AcquisitionParams/DataTime", "40000").toString());
    ui->edtADelay->setText(settings.value("AcquisitionParams/ADelay", "1000").toString());
    ui->edtBDelay->setText(settings.value("AcquisitionParams/BDelay", "1000").toString());
    QString defaultDir = QDir::currentPath() + "/data";
    ui->edtSaveDir->setText(settings.value("SaveParams/Directory", defaultDir).toString());
    ui->edtTriggersPerFile->setText(settings.value("SaveParams/TriggersPerFile", "1000").toString());
    ui->edtFileSuffix->setText(settings.value("SaveParams/FileSuffix", "").toString());
    ui->chkEnableDisplay->setChecked(settings.value("DisplayParams/Enabled", true).toBool());
    // ═══ 所有 DisplayParams 必须在 onDisplayTypeChanged 前读取 ═══
    const int rate = qBound(1, settings.value("DisplayParams/RefreshRate", 1).toInt(), 1000);
    ui->spnRefreshRate->setValue(rate);
    ui->edtPkStart->setText(settings.value("DisplayParams/PkStart", "0").toString());
    ui->edtPkEnd->setText(settings.value("DisplayParams/PkEnd", "10000").toString());
    m_autoRescaleAxes    = settings.value("DisplayParams/AutoRescaleAxes", true).toBool();
    int displayType = settings.value("DisplayParams/Type", 1).toInt();
    if (displayType != DM_PHASE) displayType = DM_FREQ;   // 显示类型仅保留差分相位/瞬时频率
    ui->cmbDisplayType->setCurrentIndex(displayType);
    const int initialView = settings.value("DisplayParams/ImagingMode", 0).toInt() == 1 ? 1 : 0;
    const int imagingMode = settings.value("DisplayParams/ImagingViewMode",initialView).toInt();
    ui->cmbImagingMode->setCurrentIndex(imagingMode==1 ? 1 : 0);
    // 解除信号阻塞
    ui->spnRefreshRate->blockSignals(false);
    ui->cmbDisplayType->blockSignals(false);
    ui->cmbImagingMode->blockSignals(false);

    // 设置加载标志，阻止 onDisplayTypeChanged 中 saveSettings 覆盖默认值
    m_loadingSettings = true;
    onRefreshRateChanged(ui->spnRefreshRate->value());
    onDisplayTypeChanged(displayType);

    rebuildDynamicUI();

    // rebuildDynamicUI 内部也会调用 onDisplayTypeChanged，此时必须仍持有标志
    m_loadingSettings = false;

    // 数据格式文案：采样率与采样间隔都按链路唯一采样率来源 m_sampleIntervalNs
    // 计算并显示实际值，不再写死 250/125MSa/s 或「2抽1」；位宽只区分 Q16.16 /
    // Q0.15 标注。
    const double fmtRateMsas = (m_sampleIntervalNs > 0.0)
        ? 1000.0 / m_sampleIntervalNs : 0.0;   // MSa/s = 1e9/ns/1e6
    QString fmtDesc = QString("%1MSa/s %2（%3ns/点）")
        .arg(fmtRateMsas, 0, 'f', 1)
        .arg(m_bitsPerChannel == 32 ? QStringLiteral("Q16.16") : QStringLiteral("Q0.15"))
        .arg(m_sampleIntervalNs, 0, 'f', 1);

    // ══ 测试模式开关 ════════════════════════════════════════════
    m_useTestImagingData = settings.value("TestMode/Enabled", false).toBool();

    // ══ 加载成像参数 ════════════════════════════════════════════
    // 采样率与采集侧统一固定 250 MHz：注册表历史 DaqHz 仅检测/回写，不参与链路。
    const double registryDaqHz =
        settings.value("ImagingParams/General/DaqHz", static_cast<double>(FPGA_ADC_FREQ_HZ)).toDouble();
    m_imagingGeneralParams.daq_hz = static_cast<float>(FPGA_ADC_FREQ_HZ);
    if (registryDaqHz > 0.0 && std::fabs(registryDaqHz - FPGA_ADC_FREQ_HZ) > 1.0) {
        logMessage(QString("⚠️ 注册表历史成像采样率 %1Hz 已统一为 250MHz，"
                           "历史值保留不删除，保存参数时会回写")
                       .arg(registryDaqHz, 0, 'f', 0));
    }
    m_imagingGeneralParams.depth       = settings.value("ImagingParams/General/Depth", 50000).toInt();
    m_imagingGeneralParams.isMultiFiber= settings.value("ImagingParams/General/IsMultiFiber", true).toBool();
    m_imagingGeneralParams.cardNum    = settings.value("ImagingParams/General/CardNum", 4).toInt();
    m_imagingGeneralParams.physicalChannels = settings.value("ImagingParams/General/PhysicalChannels", 8).toInt();
    m_imagingGeneralParams.channelNum = settings.value("ImagingParams/General/ChannelNum", 64).toInt();
    m_imagingScanParams.stepsize_um    = settings.value("ImagingParams/Scan/StepsizeUm", 10.0f).toFloat();
    m_imagingScanParams.move_aline     = settings.value("ImagingParams/Scan/MoveAline", 100).toInt();
    m_imagingScanParams.channel_aline  = settings.value("ImagingParams/Scan/ChannelAline", 50).toInt();
    m_imagingScanParams.nx             = settings.value("ImagingParams/Scan/Nx", 1200).toInt();
    m_imagingScanParams.ny             = settings.value("ImagingParams/Scan/Ny", 800).toInt();
    m_imagingScanParams.dx_um          = settings.value("ImagingParams/Scan/DxUm", 10.0f).toFloat();
    m_imagingScanParams.dy_um          = settings.value("ImagingParams/Scan/DyUm", 10.0f).toFloat();
    m_imagingScanParams.x0_m           = settings.value("ImagingParams/Scan/X0M", -6e-3f).toFloat();
    m_imagingScanParams.y0_m           = settings.value("ImagingParams/Scan/Y0M", 4e-3f).toFloat();
    m_imagingReconParams.delay          = settings.value("ImagingParams/Recon/Delay", 141).toInt();
    m_imagingReconParams.sos1_mps       = settings.value("ImagingParams/Recon/Sos1Mps", 1500.0f).toFloat();
    m_imagingReconParams.sos2_mps       = settings.value("ImagingParams/Recon/Sos2Mps", 1560.0f).toFloat();
    m_imagingReconParams.isDualSoS      = settings.value("ImagingParams/Recon/IsDualSoS", false).toBool();
    m_imagingReconParams.filterType     = settings.value("ImagingParams/Recon/FilterType", "Bandpass").toString();
    m_imagingReconParams.filterFreqLow_Hz  = settings.value("ImagingParams/Recon/FilterFreqLowHz", 1e6f).toFloat();
    m_imagingReconParams.filterFreqHigh_Hz = settings.value("ImagingParams/Recon/FilterFreqHighHz", 40e6f).toFloat();
    m_imagingReconParams.threshold      = settings.value("ImagingParams/Recon/Threshold", 1000.0f).toFloat();
    m_imagingReconParams.dynRange_db    = settings.value("ImagingParams/Recon/DynRangeDb", 50.0f).toFloat();
    m_imagingReconParams.outputType     = settings.value("ImagingParams/Recon/OutputType", "RF").toString();
    // ══ 新参数持久化加载 ════════════════════════════════════════════
    m_imagingReconParams.delayTimePoint = settings.value("ImagingParams/Recon/DelayTimePoint", 1601).toInt();
    m_imagingReconParams.caliCardDelay  = strToVec(settings.value("ImagingParams/Recon/CaliCardDelay",
        "0,2,2,2,4,6,6,8").toString());
    m_imagingReconParams.caliFiberDelay = strToVec(settings.value("ImagingParams/Recon/CaliFiberDelay",
        "534,484,428,372,322,264,282,202").toString());
    m_imagingReconParams.s1Period       = settings.value("ImagingParams/Recon/S1Period", 2500).toInt();
    m_imagingReconParams.isCutoffLoc    = settings.value("ImagingParams/Recon/IsCutoffLoc", false).toBool();
    m_imagingReconParams.cutoffLoc      = settings.value("ImagingParams/Recon/CutoffLoc", 2501).toInt();
    m_imagingReconParams.isCenterAlign  = settings.value("ImagingParams/Recon/IsCenterAlign", true).toBool();

    // ══ 色条范围持久化加载 ════════════════════════════════════════
    m_freqColorRange.lower = settings.value("DisplayParams/FreqColorRangeLow", 0.0).toDouble();
    m_freqColorRange.upper = settings.value("DisplayParams/FreqColorRangeHigh", 500.0).toDouble();
    m_pixelColorRange.lower = settings.value("DisplayParams/PixelColorRangeLow", 0.0).toDouble();
    m_pixelColorRange.upper = settings.value("DisplayParams/PixelColorRangeHigh", 500.0).toDouble();
    m_freqColorInited  = settings.value("DisplayParams/FreqColorInited", false).toBool();
    m_pixelColorInited = settings.value("DisplayParams/PixelColorInited", false).toBool();

    // 色条范围首次初始化：setupPlots 在 rebuildDynamicUI 中调用，色条已创建
    // 用延迟确保在 setupPlots 之后恢复范围
    QTimer::singleShot(300, this, [this]() {
        if (m_colorMap && m_colorScale) {
            m_settingColorRange = true;
            m_colorMap->setDataRange(m_freqColorRange);
            m_colorScale->axis()->setRange(m_freqColorRange);
            m_settingColorRange = false;
        }
    });

    logMessage(QString("已加载参数配置（卡数=%1，路线A WinSock，%2）").arg(m_nCards).arg(fmtDesc));
}

void MainWindow::saveSettings()
{
    QSettings settings(paimageSettingsPath(), QSettings::IniFormat);
    settings.setValue("AcquisitionParams/NCards",   m_nCards);
    settings.setValue("NetworkParams/LocalBindIP",   m_localBindIP);
    settings.setValue("NetworkParams/ScanBaseIP",    m_scanBaseIP);
    settings.setValue("NetworkParams/ScanIPCount",   m_scanIPCount);
    settings.setValue("AcquisitionParams/DataTime", ui->edtDataTime->text());
    settings.setValue("AcquisitionParams/ADelay",   ui->edtADelay->text());
    settings.setValue("AcquisitionParams/BDelay",   ui->edtBDelay->text());
    settings.setValue("SaveParams/Directory",       ui->edtSaveDir->text());
    settings.setValue("SaveParams/TriggersPerFile", ui->edtTriggersPerFile->text());
    settings.setValue("SaveParams/FileSuffix",      ui->edtFileSuffix->text());
    settings.setValue("DisplayParams/Enabled",      ui->chkEnableDisplay->isChecked());
    settings.setValue("DisplayParams/Type",         ui->cmbDisplayType->currentIndex());
    // Keep the old App's startup mode as read-only provenance for legacy
    // numeric acquisition; a preference edit must not manufacture it.
    settings.setValue("DisplayParams/ImagingViewMode", ui->cmbImagingMode->currentIndex());
    settings.setValue("DisplayParams/RefreshRate",  ui->spnRefreshRate->value());
    settings.setValue("DisplayParams/PkStart",      ui->edtPkStart->text());
    settings.setValue("DisplayParams/PkEnd",        ui->edtPkEnd->text());
    settings.setValue("DisplayParams/AutoRescaleAxes",    m_autoRescaleAxes);
    // 数据格式参数
    settings.setValue("AcquisitionParams/BitsPerChannel",   m_bitsPerChannel);
    // The raw numeric legacy threshold has no editor here. Preserve the
    // original key (including absence) instead of persisting our factory fallback.
    // 采样间隔固定写回 "4.0"（REG_SZ，与线性实例一致；不删除键，仅统一数值）
    settings.setValue("AcquisitionParams/SampleIntervalNs",
                      QString::number(m_sampleIntervalNs, 'f', 1));

    // ══ 保存成像参数 ════════════════════════════════════════════
    settings.setValue("ImagingParams/General/DaqHz",           m_imagingGeneralParams.daq_hz);
    settings.setValue("ImagingParams/General/Depth",           m_imagingGeneralParams.depth);
    settings.setValue("ImagingParams/General/ChannelNum",      m_imagingGeneralParams.channelNum);
    settings.setValue("ImagingParams/General/CardNum",         m_imagingGeneralParams.cardNum);
    settings.setValue("ImagingParams/General/IsFullScan",      m_imagingGeneralParams.isFullScan);
    settings.setValue("ImagingParams/General/IsFastScan",      m_imagingGeneralParams.isFastScan);
    settings.setValue("ImagingParams/General/IsMultiFiber",    m_imagingGeneralParams.isMultiFiber);
    settings.setValue("ImagingParams/General/PhysicalChannels", m_imagingGeneralParams.physicalChannels);
    settings.setValue("ImagingParams/General/ChannelNum",      m_imagingGeneralParams.channelNum);
    settings.setValue("ImagingParams/General/IsSaveReconData", m_imagingGeneralParams.isSaveReconData);
    settings.setValue("TestMode/Enabled",                      m_useTestImagingData);
    settings.setValue("ImagingParams/Scan/StepsizeUm",         m_imagingScanParams.stepsize_um);
    settings.setValue("ImagingParams/Scan/MoveAline",          m_imagingScanParams.move_aline);
    settings.setValue("ImagingParams/Scan/ChannelAline",       m_imagingScanParams.channel_aline);
    settings.setValue("ImagingParams/Scan/Nx",                 m_imagingScanParams.nx);
    settings.setValue("ImagingParams/Scan/Ny",                 m_imagingScanParams.ny);
    settings.setValue("ImagingParams/Scan/DxUm",               m_imagingScanParams.dx_um);
    settings.setValue("ImagingParams/Scan/DyUm",               m_imagingScanParams.dy_um);
    settings.setValue("ImagingParams/Scan/X0M",                m_imagingScanParams.x0_m);
    settings.setValue("ImagingParams/Scan/Y0M",                m_imagingScanParams.y0_m);
    settings.setValue("ImagingParams/Recon/Delay",             m_imagingReconParams.delay);
    settings.setValue("ImagingParams/Recon/Sos1Mps",           m_imagingReconParams.sos1_mps);
    settings.setValue("ImagingParams/Recon/Sos2Mps",           m_imagingReconParams.sos2_mps);
    settings.setValue("ImagingParams/Recon/IsDualSoS",         m_imagingReconParams.isDualSoS);
    settings.setValue("ImagingParams/Recon/FilterType",        m_imagingReconParams.filterType);
    settings.setValue("ImagingParams/Recon/FilterFreqLowHz",   m_imagingReconParams.filterFreqLow_Hz);
    settings.setValue("ImagingParams/Recon/FilterFreqHighHz",  m_imagingReconParams.filterFreqHigh_Hz);
    settings.setValue("ImagingParams/Recon/Threshold",         m_imagingReconParams.threshold);
    settings.setValue("ImagingParams/Recon/DynRangeDb",        m_imagingReconParams.dynRange_db);
    settings.setValue("ImagingParams/Recon/OutputType",        m_imagingReconParams.outputType);
    // ══ 新参数持久化保存 ════════════════════════════════════════════
    settings.setValue("ImagingParams/Recon/DelayTimePoint",    m_imagingReconParams.delayTimePoint);
    settings.setValue("ImagingParams/Recon/CaliCardDelay",     vecToStr(m_imagingReconParams.caliCardDelay));
    settings.setValue("ImagingParams/Recon/CaliFiberDelay",    vecToStr(m_imagingReconParams.caliFiberDelay));
    settings.setValue("ImagingParams/Recon/S1Period",          m_imagingReconParams.s1Period);
    settings.setValue("ImagingParams/Recon/IsCutoffLoc",       m_imagingReconParams.isCutoffLoc);
    settings.setValue("ImagingParams/Recon/CutoffLoc",         m_imagingReconParams.cutoffLoc);
    settings.setValue("ImagingParams/Recon/IsCenterAlign",     m_imagingReconParams.isCenterAlign);

    // ══ 色条范围持久化保存 ════════════════════════════════════════
    settings.setValue("DisplayParams/FreqColorRangeLow",  m_freqColorRange.lower);
    settings.setValue("DisplayParams/FreqColorRangeHigh", m_freqColorRange.upper);
    settings.setValue("DisplayParams/PixelColorRangeLow",  m_pixelColorRange.lower);
    settings.setValue("DisplayParams/PixelColorRangeHigh", m_pixelColorRange.upper);
    settings.setValue("DisplayParams/FreqColorInited",  m_freqColorInited);
    settings.setValue("DisplayParams/PixelColorInited", m_pixelColorInited);

    // 窗口几何尺寸（使用独立字段）
    {
        QRect g = geometry();
        settings.setValue("FpgaUI/SidePanelOpen",m_sideToggle->isChecked());
        settings.setValue("FpgaUI/SidePanelWidth",m_sideWidth);
        settings.setValue("Window/X", g.x());
        settings.setValue("Window/Y", g.y());
        settings.setValue("Window/W", g.width());
        settings.setValue("Window/H", g.height());
        logDiagnosticMessage(QString("保存窗口几何: %1,%2 %3x%4").arg(g.x()).arg(g.y()).arg(g.width()).arg(g.height()));
    }

    settings.sync();
}

// =====================================================================
// 平铺视图切换
// =====================================================================
void MainWindow::onTileViewToggled(bool checked)
{
    m_isTileView = checked;
    syncFpgaSidePanelTogglePlacement();

    // 频域幅值谱仅单通道（Tab）窗口显示：任何布局变动前先同步可见性，
    // 避免平铺切换时“时域+频域双窗先显示、频域再消失”造成的闪烁与重排卡顿
    for (int i = 0; i < CARDS_PER_DISPLAY_GROUP; ++i)
        for (int j = 0; j < 2; ++j)
            if (m_plotsSpectrum[i][j])
                m_plotsSpectrum[i][j]->setVisible(!checked);

    if (checked) {
        logMessage("切换到平铺视图模式");
        // 批量布局：先禁重绘，完成全部 widget 迁移后统一刷新一次，
        // 避免逐图窗中间重排/重绘造成的“逐个出现”与未响应
        QWidget *displayArea = ui->stackedDisplayMode;
        displayArea->setUpdatesEnabled(false);
        ui->stackedDisplayMode->setCurrentIndex(1);
        // 再将 stacked widget 移入 tile 容器
        for (int card = 0; card < CARDS_PER_DISPLAY_GROUP; ++card) {
            for (int ch = 0; ch < 2; ++ch) {
                if (!m_stackedWidgets[card][ch]) continue;
                QStackedWidget *stack = m_stackedWidgets[card][ch];
                QWidget *tileContainer = m_tileContainers[card][ch];
                if (!tileContainer) continue;
                if (stack->parentWidget()) {
                    QLayout *oldLayout = stack->parentWidget()->layout();
                    if (oldLayout) oldLayout->removeWidget(stack);
                }
                // 同时将 pkpk 标签从标签页迁移到平铺容器
                QLabel *pkpk = m_pkpkLabels[card][ch];
                if (pkpk && pkpk->parentWidget()) {
                    QLayout *pkLayout = pkpk->parentWidget()->layout();
                    if (pkLayout) pkLayout->removeWidget(pkpk);
                }
                QVBoxLayout *tileLayout = qobject_cast<QVBoxLayout*>(tileContainer->layout());
                if (tileLayout) {
                    while (tileLayout->count() > 1) { QLayoutItem *item = tileLayout->takeAt(1); delete item; }
                    if (pkpk) tileLayout->addWidget(pkpk);
                    tileLayout->addWidget(stack, 1);
                }
                stack->show();
            }
        }
        displayArea->setUpdatesEnabled(true);
        displayArea->update();
        syncVisiblePlotsGeometry();
    } else {
        logMessage("切换回标签页视图模式");
        QWidget *displayArea = ui->stackedDisplayMode;
        displayArea->setUpdatesEnabled(false);
        for (int card = 0; card < CARDS_PER_DISPLAY_GROUP; ++card) {
            for (int ch = 0; ch < 2; ++ch) {
                if (!m_stackedWidgets[card][ch]) continue;
                int tabIndex = card * 2 + ch;
                QStackedWidget *stack = m_stackedWidgets[card][ch];
                QWidget *tabPage = ui->tabWidget->widget(tabIndex);
                if (tabPage) {
                    QVBoxLayout *tabLayout = qobject_cast<QVBoxLayout*>(tabPage->layout());
                    // 先将 pkpk 标签从平铺容器移回，防止被平铺清理循环 delete
                    QLabel *pkpk = m_pkpkLabels[card][ch];
                    if (pkpk) {
                        QWidget *pw = pkpk->parentWidget();
                        if (pw && pw != tabPage) {
                            QLayout *pl = pw->layout();
                            if (pl) pl->removeWidget(pkpk);
                        }
                    }
                    if (tabLayout) {
                        tabLayout->addWidget(stack, 1);
                        if (pkpk) tabLayout->insertWidget(0, pkpk);
                    }
                }
                QWidget *tileContainer = m_tileContainers[card][ch];
                if (!tileContainer) continue;
                QVBoxLayout *tileLayout = qobject_cast<QVBoxLayout*>(tileContainer->layout());
                if (tileLayout) {
                    while (tileLayout->count() > 1) { QLayoutItem *item = tileLayout->takeAt(1); delete item; }
                    tileLayout->addStretch();
                }
            }
        }
        ui->stackedDisplayMode->setCurrentIndex(0);
        displayArea->setUpdatesEnabled(true);
        displayArea->update();
    }
}

// =====================================================================
// 分组导航
// =====================================================================
void MainWindow::onGroupTabChanged(int groupIndex)
{
    if (groupIndex < 0 || groupIndex >= m_numGroups) return;
    m_currentGroup = groupIndex;
    updateGroupDisplay(groupIndex);
}

void MainWindow::updateGroupDisplay(int groupIndex)
{
    if (groupIndex < 0 || groupIndex >= m_numGroups) return;
    m_currentGroup = groupIndex;

    int firstGlobal = groupIndex * CARDS_PER_DISPLAY_GROUP;
    int lastGlobal  = std::min(firstGlobal + CARDS_PER_DISPLAY_GROUP - 1, m_nCards - 1);
    ui->lblGroupInfo->setText(
        QString("第%1组 (卡%2-%3)").arg(groupIndex + 1).arg(firstGlobal + 1).arg(lastGlobal + 1));

    const bool ringMode = (m_cmbImagingMode && m_cmbImagingMode->currentIndex() == 1);
    ui->stackedMainDisplay->setCurrentIndex(0);
    ui->stackedDisplayMode->setCurrentIndex(m_isTileView ? 1 : 0);
    // 环形扫描在主窗口按瞬时频率监视通道信号；线性扫描按显示类型显示时域信号
    int stackIdx = ringMode ? DM_FREQ : ui->cmbDisplayType->currentIndex();
    for (int i = 0; i < CARDS_PER_DISPLAY_GROUP; ++i)
        for (int j = 0; j < 2; ++j)
            if (m_stackedWidgets[i][j])
                m_stackedWidgets[i][j]->setCurrentIndex(stackIdx);

    // 更新 Tab 标题、平铺标题，并显示/隐藏超出实际卡数的槽位
    for (int slot = 0; slot < CARDS_PER_DISPLAY_GROUP; ++slot) {
        int globalCard = firstGlobal + slot;
        bool cardExists = (globalCard < m_nCards);

        for (int ch = 0; ch < 2; ++ch) {
            int tabIdx = slot * 2 + ch;
            QString chName = cardExists
                ? ChannelNaming::channelFullName(globalCard * 2 + ch)
                : QString("--");

            ui->tabWidget->setTabText(tabIdx, chName);
            ui->tabWidget->setTabVisible(tabIdx, cardExists);

            if (m_pkpkLabels[slot][ch])
                m_pkpkLabels[slot][ch]->setText(QString("峰峰值: -- kHz"));

            QWidget *tileContainer = m_tileContainers[slot][ch];
            if (tileContainer) {
                tileContainer->setVisible(cardExists);
                const auto labels = tileContainer->findChildren<QLabel*>(QString(), Qt::FindDirectChildrenOnly);
                for (QLabel *lbl : labels) {
                    if (lbl->property("tileTitle").toBool()) { lbl->setText(chName); break; }
                }
            }
        }
        m_firstPlot[slot][0] = true;
        m_firstPlot[slot][1] = true;

        // 清空图表旧数据：切换分组后，新组的图表应显示空白，
        // 而不是残留上一组（或上一次使用该槽位时）的曲线。
        // 无数据的卡在下一次 onDisplayRefresh 的 tryRead 返回 false 时会保持空白。
        for (int ch = 0; ch < 2; ++ch) {
            if (m_plotsPhase[slot][ch] && m_plotsPhase[slot][ch]->graphCount() > 0) {
                m_plotsPhase[slot][ch]->graph(0)->data()->clear();
                m_plotsPhase[slot][ch]->replot(QCustomPlot::rpQueuedReplot);
            }
            if (m_plotsFrequency[slot][ch] && m_plotsFrequency[slot][ch]->graphCount() > 0) {
                m_plotsFrequency[slot][ch]->graph(0)->data()->clear();
                m_plotsFrequency[slot][ch]->replot(QCustomPlot::rpQueuedReplot);
            }
            if (m_pkpkLabels[slot][ch])
                m_pkpkLabels[slot][ch]->setText(QString("峰峰值: -- kHz"));
        }
    }

    // 重置统计栏
    int cardsInGroup = std::min(CARDS_PER_DISPLAY_GROUP, m_nCards - firstGlobal);
    for (int i = 0; i < CARDS_PER_DISPLAY_GROUP; ++i) {
        int virtualCardNum = firstGlobal + i + 1;
        if (i < cardsInGroup)
            m_lblStats[i]->setText(QString("卡%1: 等待数据...").arg(virtualCardNum));
        else
            m_lblStats[i]->setText(QString("--"));
    }
    QTimer::singleShot(0, this, [this]() {
        syncVisiblePlotsGeometry();
    });
    logMessage(QString("切换到第%1组（卡%2~卡%3）").arg(groupIndex + 1).arg(firstGlobal + 1).arg(lastGlobal + 1));
}

// =====================================================================
// 坐标轴范围设置对话框
// =====================================================================
void MainWindow::setAxisRange(QCustomPlot *plot, bool isXAxis)
{
    if (!plot) return;
    QCPAxis *axis = isXAxis ? plot->xAxis : plot->yAxis;
    QString axisName = isXAxis ? "X轴" : "Y轴";
    double currentMin = axis->range().lower;
    double currentMax = axis->range().upper;
    QDialog dialog(this);
    dialog.setWindowTitle(QString("设置%1范围").arg(axisName));
    dialog.setMinimumWidth(300);
    QFormLayout *layout = new QFormLayout(&dialog);
    QLineEdit *editMin = new QLineEdit(QString::number(currentMin, 'g', 10));
    QLineEdit *editMax = new QLineEdit(QString::number(currentMax, 'g', 10));
    layout->addRow(QString("%1最小值:").arg(axisName), editMin);
    layout->addRow(QString("%1最大值:").arg(axisName), editMax);
    QDialogButtonBox *buttonBox = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
    connect(buttonBox, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttonBox, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    layout->addRow(buttonBox);
    if (dialog.exec() == QDialog::Accepted) {
        bool okMin, okMax;
        double newMin = editMin->text().toDouble(&okMin);
        double newMax = editMax->text().toDouble(&okMax);
        if (okMin && okMax && newMin < newMax) {
            if (m_autoRescaleAxes) { m_autoRescaleAxes = false; saveSettings(); logMessage("已自动关闭自适应坐标轴"); }
            axis->setRange(newMin, newMax);
            plot->replot();
            logMessage(QString("%1范围已设置: [%2, %3]").arg(axisName).arg(newMin, 0, 'g', 6).arg(newMax, 0, 'g', 6));
        }
    }
}

// =====================================================================
// attachAxisEdit — 双击坐标轴刻度数字直接编辑该端范围
// 与右键“设置坐标范围”等价：编辑成功即关闭自适应并保存当前范围
// =====================================================================
void MainWindow::attachAxisEdit(QCustomPlot *plot, int card, int ch, bool isSpectrum)
{
    if (!plot) return;
    connect(plot, &QCustomPlot::mouseDoubleClick, this,
            [this, plot, card, ch, isSpectrum](QMouseEvent *e) {
        QCPAxisRect *ar = plot->axisRect();
        if (!ar) return;
        QCPAxis *axis = nullptr;
        bool isMax = false;
        const QPointF pos = e->pos();
        if (pos.x() < ar->left()) {
            // 左侧 y 轴刻度区：上半=max，下半=min（屏幕 y 向下）
            axis = plot->yAxis;
            isMax = (pos.y() < ar->center().y());
        } else if (pos.y() > ar->bottom()) {
            // 底部 x 轴刻度区：右半=max，左半=min
            axis = plot->xAxis;
            isMax = (pos.x() > ar->center().x());
        } else {
            return;
        }
        if (!axis) return;
        // 行内编辑框：位置贴着点击的刻度数字
        QLineEdit *ed = new QLineEdit(plot);
        ed->setGeometry(QRect(QPoint(e->pos().x() - 48, e->pos().y() - 12), QSize(96, 24)));
        ed->setAlignment(Qt::AlignCenter);
        ed->setText(QString::number(isMax ? axis->range().upper : axis->range().lower, 'g', 10));
        ed->show();
        ed->setFocus();
        ed->selectAll();
        QPointer<QLineEdit> edPtr(ed);
        auto applyEdit = [this, plot, axis, isMax, card, ch, isSpectrum, edPtr]() {
            if (!edPtr) return;
            bool ok = false;
            const double v = edPtr->text().toDouble(&ok);
            edPtr->deleteLater();
            if (!ok) return;
            QCPRange r = axis->range();
            if (isMax) r.upper = v; else r.lower = v;
            if (r.upper <= r.lower) return;   // 无效范围：放弃
            axis->setRange(r);
            // 与右键“设置坐标范围”语义一致：关闭自适应、记录当前范围
            bool &autoFlag = isSpectrum ? m_autoRescaleSpectrum[card][ch]
                                        : m_autoRescalePlot[card][ch];
            autoFlag = false;
            QCPRange &savedX = isSpectrum ? m_savedSpectrumXRange[card][ch]
                                          : m_savedXRange[card][ch];
            QCPRange &savedY = isSpectrum ? m_savedSpectrumYRange[card][ch]
                                          : m_savedYRange[card][ch];
            savedX = plot->xAxis->range();
            savedY = plot->yAxis->range();
            plot->replot();
        };
        connect(ed, &QLineEdit::editingFinished, this, applyEdit);
    });
}

// =====================================================================
// updateNetworkInfoLabels — 根据 m_nCards 更新网络控制面板标签
// =====================================================================
void MainWindow::updateNetworkInfoLabels()
{
    // 目标IP范围：优先使用自动识别结果；否则按扫描起始 IP + 卡数推算
    QString ipText;
    if (!m_targetIPRangeText.isEmpty()) {
        ipText = QString("目标IP: %1").arg(m_targetIPRangeText);
    } else {
        QStringList parts = m_scanBaseIP.split('.');
        int startIpLast = (parts.size() == 4) ? parts[3].toInt() : 2;
        int endIpLast   = startIpLast + m_nCards - 1;
        QString prefix  = (parts.size() == 4)
                          ? QString("%1.%2.%3").arg(parts[0]).arg(parts[1]).arg(parts[2])
                          : QString("192.168.0");
        if (m_nCards == 1)
            ipText = QString("目标IP: %1.%2").arg(prefix).arg(startIpLast);
        else
            ipText = QString("目标IP: %1.%2-%3").arg(prefix).arg(startIpLast).arg(endIpLast);
    }
    ui->lblTargetIPs->setText(ipText);

    // MAC 范围（最后一字节）
    QString macText;
    if (m_nCards == 1)
        macText = QString("MAC: 00.0A.35.01.FE.C0");
    else
        macText = QString("MAC: 00.0A.35.01.FE.C0-%1")
                  .arg(0xC0 + m_nCards - 1, 2, 16, QChar('0')).toUpper();
    ui->lblMACs->setText(macText);

    // 数据端口范围
    int portStart = BASE_PORT;
    int portEnd   = BASE_PORT + m_nCards - 1;
    QString portText;
    if (m_nCards == 1)
        portText = QString("数据端口: %1").arg(portStart);
    else
        portText = QString("数据端口: %1-%2").arg(portStart).arg(portEnd);
    ui->lblDataPorts->setText(portText);

    // tooltip 提示管理员如何修改（注册表）
    QString bindIPInfo = m_localBindIP.isEmpty()
        ? QString("未设置（INADDR_ANY）— 双口网卡请必须设置!")
        : m_localBindIP;
    ui->lblTargetIPs->setToolTip(
        QString("采集卡数量: %1\n"
                "  注册表键: HKCU\\Software\\MC410T\\MC410T_Receiver\\AcquisitionParams\\NCards\n"
                "控制包本地绑定IP: %2\n"
                "  注册表键: ...\\NetworkParams\\LocalBindIP\n"
                "  双口网卡只接一口时必须填已连接口的本地IP（如 192.168.0.100）\n"
                "  否则控制包可能从错误网口发出，采集卡收不到指令\n"
                "接收路线: WinSock")
        .arg(m_nCards)
        .arg(bindIPInfo)
        .arg("路线A WinSock")
    );
    updateNetworkInfoIndicator();
}

// =====================================================================
// updateNetworkInfoIndicator — 将只读网络信息收纳到带外圈感叹号悬停提示
// =====================================================================
void MainWindow::updateNetworkInfoIndicator()
{
    QLabel *ind = ui->lblNetInfoIndicator;
    if (!ind) return;

    QString info;
    info += ui->lblTargetIPs->text() + "\n";
    info += ui->lblMACs->text() + "\n";
    info += ui->lblControlPort->text() + "\n";
    info += ui->lblFeedbackPort->text() + "\n";
    info += ui->lblDataPorts->text();
    info += "\n──────────\n";
    const QString bindIPInfo = m_localBindIP.isEmpty()
        ? QString("未设置（INADDR_ANY）— 双口网卡请必须设置!")
        : m_localBindIP;
    info += QString("采集卡数量: %1\n").arg(m_nCards);
    info += QString("控制包本地绑定IP: %2\n").arg(bindIPInfo);
    info += "接收路线: WinSock\n";
    info += "注册表键: HKCU\\Software\\MC410T\\MC410T_Receiver";
    ind->setToolTip(info);
}

// =====================================================================
// closeEvent
// =====================================================================
void MainWindow::closeEvent(QCloseEvent *event)
{
    cancelAutoReturn("关窗");
    using State = paf8::ControllerState;
    const auto s = m_fpga->bridge.controller.snapshot();
    if (!m_closing && s.state != State::Disconnected && !s.closeReady) {
        event->ignore();
        if (s.state == State::Uncertain) {
            m_fpgaClosePending = false;
            statusBar()->showMessage("停止未确认：请恢复原串口并点击停止运行。");
        } else if (!m_fpgaClosePending) {
            m_fpgaClosePending = true;
            m_fpga->bridge.controller.stopRun(paf8::StopIntent::CloseAppAfter);
        }
        return;
    }
    m_fpgaClosePending = false;
    if (!m_closing) pollFpga();
    if (m_closeReady) {
        event->accept();
        return;
    }
    event->ignore();
    if (m_closing) return;
    m_closing = true;
    m_restartRingOnSvcStop = false;
    if (m_ringVideoRecorder && !m_ringVideoRecorder->stopped()) {
        m_ringVideoClosePending = true;
        m_ringVideoRecorder->requestShutdown();
        pollRingVideoClose(QDeadlineTimer(RingVideoRecorder::kShutdownGraceMs, Qt::PreciseTimer));
    }
    const QDeadlineTimer pngDeadline(ring_png::kShutdownGraceMs, Qt::PreciseTimer);
    QMetaObject::invokeMethod(m_pngControl, [this, pngDeadline] {
        const auto remaining = pngDeadline.remainingTime();
        if (remaining <= 0) closePngDelivery();
        else QTimer::singleShot(int(remaining), Qt::PreciseTimer, m_pngControl, [this] { closePngDelivery(); });
    }, Qt::QueuedConnection);
    setEnabled(false);
    if (m_discoveryCancel) m_discoveryCancel->store(true);
    saveSettings();

    if (!m_netController) {
        finishNetworkClose();
        return;
    }
    connect(m_netController, &NetworkController::stopped, this, &MainWindow::finishNetworkClose,
            Qt::QueuedConnection);
    QTimer::singleShot(4000, Qt::PreciseTimer, this, &MainWindow::finishNetworkClose);
    m_netController->stop();
}

void MainWindow::finishNetworkClose()
{
    if (m_closeNetworkDone) return;
    m_closeNetworkDone = true;
    delete m_netController;
    m_netController = nullptr;
    m_imagingServiceReady.store(false, std::memory_order_release);
    if (m_imagingBypass) m_imagingBypass->stop();
    if (!m_imagingController || !m_imagingController->hasActiveService()) {
        finishImagingClose();
        return;
    }
    connect(m_imagingController, &ImagingController::svcStopped, this, &MainWindow::finishImagingClose);
    m_imagingController->stopSvc();
}

void MainWindow::finishImagingClose()
{
    m_closeImagingDone = true;
    if (m_pngCloseComplete) settlePendingTerminalPngs(QStringLiteral("application_closed"));
    finishWindowClose();
}

void MainWindow::finishWindowClose()
{
    if (!m_closing || !m_closeNetworkDone || !m_closeImagingDone || m_closeReady) return;
    if (!m_pngCloseComplete) {
        {
            const std::lock_guard<std::mutex> lock(m_pngMutex);
            if (!m_pngTasks.empty()) return;
        }
        if (!m_pngCloseRequested) {
            m_pngCloseRequested = true;
            QMetaObject::invokeMethod(m_pngControl, [this] { closePngDelivery(); }, Qt::QueuedConnection);
        }
        return;
    }
    if (m_ringVideoClosePending) return;
    if (!paimage::scan::finishReports()) {
        if (!m_scanDrainTimer.isValid()) m_scanDrainTimer.start();
        if (m_scanDrainTimer.elapsed()<5000) {
            QTimer::singleShot(25,this,&MainWindow::finishWindowClose);
            return;
        }
        paimage::scan::noteTimeout();
    }
    m_closeReady = true;
    QApplication::quit();
}

void MainWindow::pollRingVideoClose(QDeadlineTimer deadline)
{
    if (m_ringVideoRecorder->stopped() || deadline.hasExpired()) {
        if (!m_ringVideoRecorder->stopped()) {
            m_ringVideoRecorder->markShutdownTimeout();
            recordDiagnosticAction(QStringLiteral("ring_video_failed"),
                                   {{QStringLiteral("result"), QStringLiteral("shutdown_timeout")}});
            logMessage(QStringLiteral("视频封口超时：双轨状态未确认。请保留 .tmp；未完成 Finalize 的文件不保证可播放。"));
        }
        m_ringVideoClosePending = false;
        finishWindowClose();
        return;
    }
    QTimer::singleShot(25, Qt::PreciseTimer, this, [this, deadline] { pollRingVideoClose(deadline); });
}

// =====================================================================
// 成像相关槽函数
// =====================================================================

void MainWindow::ensureRingConfigDialog()
{
    if (m_ringConfigDialog) return;
    m_ringConfigDialog = new RingConfigDialog(m_imagingController, this);
    syncImagingConfigAccess();
    connect(m_ringConfigDialog, &RingConfigDialog::imagingChannelsAccepted, this,
            [this](quint32 mask) {
        if (!m_imagingServiceReady.load()) m_scanImageMask=mask;
    });
    connect(m_ringConfigDialog, &RingConfigDialog::acquisitionRoundsApplied, this,
            [this](AcquisitionRoundPlan plan) {
        plan.acceptedRevision = m_acquisitionRoundPlan.acceptedRevision + 1;
        m_acquisitionRoundPlan = plan;
        if (m_netController) m_netController->stageAcquisitionRoundPlan(plan);
        recordDiagnosticAction(QStringLiteral("round_policy_applied"), {
            {"policyRevision",QString::number(plan.acceptedRevision)},
            {"plannedAlines",plan.totalAlines},{"scanOverlapAlines",plan.overlapAlines},{"plannedChannels",plan.channelCount},
            {"configuredLogicalTriggersPerRound",plan.logicalTriggers},
            {"startupFilterTriggerCount",QString::number(plan.startupControls)},
            {"disableCountBoundary",plan.disableCount},{"timeoutSec",plan.timeoutSec}});
    });
    if (m_motorScanMonitor) {
        m_ringConfigDialog->setExternalFileEnabled(m_directionMode == 2);
        m_ringConfigDialog->setMotorScanLinkageStatus(m_directionMode == 2 ? m_motorScanMonitor->lastStatus() : m_directionStatus);
        m_ringConfigDialog->setMotorScanParamsFile(m_motorScanMonitor->paramsFile());
    }
    connect(m_ringConfigDialog, &RingConfigDialog::motorScanParamsFileSelected,
            this, [this](const QString &selected) {
        if (!m_motorScanMonitor || m_directionMode != 2) return;
        const QString path = QDir::fromNativeSeparators(QFileInfo(selected).absoluteFilePath());
        QSettings settings(paimageSettingsPath(), QSettings::IniFormat);
        settings.setValue(QStringLiteral("MotorScanLinkage/ParamsFile"), path);
        settings.sync();
        m_ringConfigDialog->setMotorScanParamsFile(path);
        m_motorScanMonitor->setParamsFile(path);
        logMessage(QStringLiteral("电机联动参数文件已切换：%1").arg(path));
    });
    connect(m_ringConfigDialog, &RingConfigDialog::videoRecordConfigChanged,
            this, [this](const RingVideoConfig& config) {
        if (m_ringVideoConfig == config) return;
        if (m_ringVideoConfig.enabled!=config.enabled) {
            if (!config.enabled) finalizeRingVideo(QStringLiteral("recording_disabled"));
            else markVideoCutIn();
        }
        m_ringVideoConfig = config;
        if (m_ringVideoRecorder) m_ringVideoRecorder->setConfig(config);
        updateVideoStatus();
    });
    // 显示掩膜（工作一，仅显示层）：持有最新值；显示窗口已存在则即时下发，
    // 未创建则缓存（创建窗口时注入）。applyConfig 每次成功都会发出该信号，
    // 顺带重推网格几何（fov/nx 变更后下一帧生效）。
    connect(m_ringConfigDialog, &RingConfigDialog::displayMaskChanged,
            this, [this](bool enabled, double radiusMm) {
        m_displayMaskEnabled = enabled;
        m_displayMaskRadiusMm = radiusMm;
        if (m_imagingDisplayWindow) {
            pushRingDisplayGridGeometry();
            m_imagingDisplayWindow->setDisplayMask(enabled, radiusMm);
        }
    });
}

// 显示窗口几何注入（显示层任务）：spacing = fov/(nx−1)（真实像素间距，事实 1，
// ≠ gridSize），fov 配置存储单位为米。窗口创建时与每次 applyConfig 后调用；
// nx/fov 任一变化才重新下发（几何守卫覆盖运行中自动重启等绕过对话框信号路径）。
void MainWindow::pushRingDisplayGridGeometry()
{
    if (!m_imagingDisplayWindow || !m_imagingController) return;
    const RingReconCudaConfig &cfg = m_imagingController->ringConfig();
    if (!m_geometry) m_ringRoundDirection.request(cfg.sectorCcw);
    const int nx = m_imagingController->ringDisplayNx();
    if (nx <= 1 || cfg.fov <= 0.0) return;
    const double fovMm = cfg.fov * 1e3;
    if (nx == m_displayGridNx && fovMm == m_displayGridFovMm) return;
    m_displayGridNx = nx;
    m_displayGridFovMm = fovMm;
    m_imagingDisplayWindow->setGridGeometry(fovMm / (nx - 1), fovMm);
}

void MainWindow::onImagingConfigClicked()
{
    // Guard the slot too: a queued activation must not reopen a video-only
    // exception after live imaging has been requested.
    if (imagingConfigLocked() || m_editor) return;
    if (m_cmbImagingMode && m_cmbImagingMode->currentIndex() == 1) {
        ensureRingConfigDialog();
        const auto* source = m_netController && m_netController->activeAcquisitionSource()
            ? &*m_netController->activeAcquisitionSource() : nullptr;
        m_ringConfigDialog->setAcquisitionParams(
            source ? source->source.sampleIntervalNs : m_sampleIntervalNs,
            source ? source->source.acqTimeNs : ui->edtDataTime->text().toInt());
        showParameterEditor(m_ringConfigDialog);
        return;
    }

    if (m_imagingConfigDialog) {
        delete m_imagingConfigDialog;
    }
    m_imagingConfigDialog = new QDialog(this);
    m_imagingConfigDialog->setWindowTitle("成像参数配置");
    m_imagingConfigDialog->setMinimumSize(500, 450);
    // 记忆上次关闭前的大小
    QSettings cfgSize(paimageSettingsPath(), QSettings::IniFormat);
    if (cfgSize.contains("ImagingConfigDialog/Size")) {
        const QSize saved = cfgSize.value("ImagingConfigDialog/Size").toSize();
        if (saved.isValid() && saved.width() >= 500 && saved.height() >= 450)
            m_imagingConfigDialog->resize(saved);
    }

    QTabWidget *tabs = new QTabWidget(m_imagingConfigDialog);
    QVBoxLayout *mainLayout = new QVBoxLayout(m_imagingConfigDialog);
    mainLayout->addWidget(tabs);

    // ---- 通用参数页 ----
    QWidget *generalPage = new QWidget();
    QFormLayout *generalLayout = new QFormLayout(generalPage);

    // 只读参数
    QLabel *lblDaqHz  = new QLabel(QString("%1 MSa/s").arg(m_imagingGeneralParams.daq_hz / 1e6f, 0, 'f', 1));
    lblDaqHz->setStyleSheet("color: #AAAAAA; background: #2A2A2A; padding: 4px 8px; border: 1px solid #3C3C3C; border-radius: 3px;");

    // 采集深度 = 采集时间(ns) / 采样间隔(ns/点)，来自左侧采集控制参数
    int acqTimeNs = ui->edtDataTime->text().toInt();
    int computedDepth = (m_sampleIntervalNs > 0)
        ? static_cast<int>(acqTimeNs / m_sampleIntervalNs)
        : 50000;
    QLabel *lblDepth = new QLabel(QString("%1 pts").arg(computedDepth));
    lblDepth->setStyleSheet("color: #AAAAAA; background: #2A2A2A; padding: 4px 8px; border: 1px solid #3C3C3C; border-radius: 3px;");

    // 可编辑参数
    QSpinBox *spnPhysicalCh = new QSpinBox();
    spnPhysicalCh->setRange(1, 64);
    spnPhysicalCh->setValue(m_imagingGeneralParams.physicalChannels);
    spnPhysicalCh->setToolTip("物理通道数（算法 card_num），4张卡×2通道=8");

    QSpinBox *spnChannelNum = new QSpinBox();
    spnChannelNum->setRange(1, 128);
    spnChannelNum->setValue(m_imagingGeneralParams.channelNum);
    spnChannelNum->setToolTip("光纤通道总数（算法 channel_num），多纤→64，单纤→8");

    // 扫描模式：全扫描 / 快速扫描（互斥单选，底层用 bool 保证互斥）
    QRadioButton *radioFull = new QRadioButton("全扫描");
    QRadioButton *radioFast = new QRadioButton("快速扫描");
    radioFull->setChecked(m_imagingGeneralParams.isFullScan);
    radioFast->setChecked(m_imagingGeneralParams.isFastScan);
    QButtonGroup *scanGroup = new QButtonGroup(generalPage);
    scanGroup->addButton(radioFull, 0);
    scanGroup->addButton(radioFast, 1);
    QObject::connect(radioFull, &QRadioButton::toggled, generalPage, [radioFast](bool checked) {
        if (checked) radioFast->setChecked(false);
    });
    QObject::connect(radioFast, &QRadioButton::toggled, generalPage, [radioFull](bool checked) {
        if (checked) radioFull->setChecked(false);
    });

    // 光纤复用模式：多光纤复用 / 单光纤直连（互斥单选）
    // 多光纤复用：4卡×8通道×8光纤/通道，depth=50000，200μs
    // 单光纤直连：4卡×8通道×1光纤/通道，depth=12500，50μs
    QRadioButton *radioMulti = new QRadioButton("多光纤复用（4卡×8通道×8光纤/通道→64纤）");
    QRadioButton *radioDirect = new QRadioButton("单光纤直连（4卡×8通道×1光纤/通道→8纤）");
    radioMulti->setChecked(m_imagingGeneralParams.isMultiFiber);
    radioDirect->setChecked(!m_imagingGeneralParams.isMultiFiber);
    QButtonGroup *fiberGroup = new QButtonGroup(generalPage);
    fiberGroup->addButton(radioMulti, 0);
    fiberGroup->addButton(radioDirect, 1);

    // 光纤模式切换时联动 channelNum（cardNum 固定为 4）
    QObject::connect(radioMulti, &QRadioButton::toggled, generalPage, [spnChannelNum, radioDirect](bool checked) {
        if (checked) {
            radioDirect->setChecked(false);
            spnChannelNum->setValue(64);
        }
    });
    QObject::connect(radioDirect, &QRadioButton::toggled, generalPage, [spnChannelNum, radioMulti](bool checked) {
        if (checked) {
            radioMulti->setChecked(false);
            spnChannelNum->setValue(8);
        } else {
            spnChannelNum->setValue(64);
        }
    });

    QCheckBox *isSaveRecon = new QCheckBox("存储重建数据");
    isSaveRecon->setChecked(m_imagingGeneralParams.isSaveReconData);

    QHBoxLayout *scanRadioLayout = new QHBoxLayout();
    scanRadioLayout->addWidget(radioFull);
    scanRadioLayout->addWidget(radioFast);
    scanRadioLayout->addStretch();

    QHBoxLayout *fiberRadioLayout = new QHBoxLayout();
    fiberRadioLayout->addWidget(radioMulti);
    fiberRadioLayout->addWidget(radioDirect);
    fiberRadioLayout->addStretch();

    // 配准文件加载（放在通用参数页，属于系统校准类参数）
    QHBoxLayout *peizhunLayout = new QHBoxLayout();
    QPushButton *btnLoadPeizhun = new QPushButton("加载配准文件...");
    btnLoadPeizhun->setProperty("isLoadPeizhun", true);
    btnLoadPeizhun->style()->unpolish(btnLoadPeizhun);
    btnLoadPeizhun->style()->polish(btnLoadPeizhun);
    QLabel *lblPeizhunStatus = new QLabel(
        m_peizhunLoaded ?
        QString("已加载: %1").arg(QFileInfo(m_peizhunFilePath).fileName()) :
        "未加载");
    lblPeizhunStatus->setObjectName("lblPeizhunStatus");
    peizhunLayout->addWidget(btnLoadPeizhun);
    peizhunLayout->addWidget(lblPeizhunStatus);
    peizhunLayout->addStretch();

    generalLayout->addRow("采样率:", lblDaqHz);
    generalLayout->addRow("采集长度:", lblDepth);
    generalLayout->addRow("物理通道数:", spnPhysicalCh);
    generalLayout->addRow("光纤通道数:", spnChannelNum);
    generalLayout->addRow("扫描模式:", scanRadioLayout);
    generalLayout->addRow("光纤复用:", fiberRadioLayout);
    generalLayout->addRow("配准校准:", peizhunLayout);
    generalLayout->addRow(isSaveRecon);
    // 通用参数页放入滚动区：窗口较小时控件不重叠，出现滚动条
    auto wrapScroll = [](QWidget *page) {
        QScrollArea *sa = new QScrollArea;
        sa->setWidgetResizable(true);
        sa->setFrameShape(QFrame::NoFrame);
        sa->setWidget(page);
        return sa;
    };
    tabs->addTab(wrapScroll(generalPage), "通用参数");

    // ---- 扫描参数页 ----
    QWidget *scanPage = new QWidget();
    QFormLayout *scanLayout = new QFormLayout(scanPage);

    QDoubleSpinBox *stepsize = new QDoubleSpinBox();
    stepsize->setRange(0.1, 1000); stepsize->setSuffix(" um");
    stepsize->setValue(m_imagingScanParams.stepsize_um);
    QSpinBox *moveAline = new QSpinBox();
    moveAline->setRange(1, 10000); moveAline->setValue(m_imagingScanParams.move_aline);
    QSpinBox *channelAline = new QSpinBox();
    channelAline->setRange(1, 1000); channelAline->setValue(m_imagingScanParams.channel_aline);
    QSpinBox *nx = new QSpinBox();
    nx->setRange(100, 4000); nx->setValue(m_imagingScanParams.nx);
    QSpinBox *ny = new QSpinBox();
    ny->setRange(100, 4000); ny->setValue(m_imagingScanParams.ny);
    QDoubleSpinBox *dx = new QDoubleSpinBox();
    dx->setRange(0.1, 1000); dx->setSuffix(" um");
    dx->setValue(m_imagingScanParams.dx_um);
    QDoubleSpinBox *dy = new QDoubleSpinBox();
    dy->setRange(0.1, 1000); dy->setSuffix(" um");
    dy->setValue(m_imagingScanParams.dy_um);
    QDoubleSpinBox *x0 = new QDoubleSpinBox();
    x0->setRange(-100, 100); x0->setSuffix(" mm"); x0->setDecimals(3);
    x0->setValue(m_imagingScanParams.x0_m * 1e3f);
    QDoubleSpinBox *y0 = new QDoubleSpinBox();
    y0->setRange(-100, 100); y0->setSuffix(" mm"); y0->setDecimals(3);
    y0->setValue(m_imagingScanParams.y0_m * 1e3f);

    scanLayout->addRow("电机步长:", stepsize);
    scanLayout->addRow("单帧脉冲数:", moveAline);
    scanLayout->addRow("通道覆盖步数:", channelAline);
    scanLayout->addRow("图像宽度(nx):", nx);
    scanLayout->addRow("图像高度(ny):", ny);
    scanLayout->addRow("X像素间距:", dx);
    scanLayout->addRow("Y像素间距:", dy);
    scanLayout->addRow("原点X:", x0);
    scanLayout->addRow("原点Y:", y0);
    tabs->addTab(wrapScroll(scanPage), "扫描参数");

    // ---- 重建参数页 ----
    QWidget *reconPage = new QWidget();
    QFormLayout *reconLayout = new QFormLayout(reconPage);

    QSpinBox *delay = new QSpinBox();
    delay->setRange(0, 10000); delay->setValue(m_imagingReconParams.delay);
    QDoubleSpinBox *sos1 = new QDoubleSpinBox();
    sos1->setRange(100, 10000); sos1->setSuffix(" m/s");
    sos1->setValue(m_imagingReconParams.sos1_mps);
    QDoubleSpinBox *sos2 = new QDoubleSpinBox();
    sos2->setRange(100, 10000); sos2->setSuffix(" m/s");
    sos2->setValue(m_imagingReconParams.sos2_mps);
    QCheckBox *isDualSoS = new QCheckBox("双声速模型");
    isDualSoS->setChecked(m_imagingReconParams.isDualSoS);
    QComboBox *filterType = new QComboBox();
    filterType->addItems({"Bandpass", "Highpass", "Lowpass", "None"});
    filterType->setCurrentText(m_imagingReconParams.filterType);
    QDoubleSpinBox *freqLow = new QDoubleSpinBox();
    freqLow->setRange(0, 1000); freqLow->setSuffix(" MHz");
    freqLow->setValue(m_imagingReconParams.filterFreqLow_Hz / 1e6f);
    QDoubleSpinBox *freqHigh = new QDoubleSpinBox();
    freqHigh->setRange(0, 1000); freqHigh->setSuffix(" MHz");
    freqHigh->setValue(m_imagingReconParams.filterFreqHigh_Hz / 1e6f);
    QDoubleSpinBox *threshold = new QDoubleSpinBox();
    threshold->setRange(0, 100000); threshold->setValue(m_imagingReconParams.threshold);
    QDoubleSpinBox *dynRange = new QDoubleSpinBox();
    dynRange->setRange(1, 120); dynRange->setSuffix(" dB");
    dynRange->setValue(m_imagingReconParams.dynRange_db);
    QComboBox *outputType = new QComboBox();
    outputType->addItems({"RF", "ENV", "DB"});
    outputType->setCurrentText(m_imagingReconParams.outputType);

    // ══ 新参数：时延/周期/衰减 ════════════════════════════════════
    QSpinBox *spnDelayTimePoint = new QSpinBox();
    spnDelayTimePoint->setRange(0, 50000);
    spnDelayTimePoint->setValue(m_imagingReconParams.delayTimePoint);
    spnDelayTimePoint->setToolTip("时延补偿点，单位采样点（默认 1601）");

    QSpinBox *spnS1Period = new QSpinBox();
    spnS1Period->setRange(0, 50000);
    spnS1Period->setValue(m_imagingReconParams.s1Period);
    spnS1Period->setToolTip("S1 周期，单位采样点（默认 2500）");

    QCheckBox *chkCutoff = new QCheckBox("启用末尾衰减");
    chkCutoff->setChecked(m_imagingReconParams.isCutoffLoc);
    chkCutoff->setToolTip("对末尾干扰段进行衰减处理（对应 C 接口 is_cutoff_loc）");

    QSpinBox *spnCutoffPoint = new QSpinBox();
    spnCutoffPoint->setRange(0, 50000);
    spnCutoffPoint->setValue(m_imagingReconParams.cutoffLoc);
    spnCutoffPoint->setToolTip("衰减起始采样点（默认 2501）");

    QCheckBox *chkCenterAlign = new QCheckBox("中心对齐");
    chkCenterAlign->setChecked(m_imagingReconParams.isCenterAlign);
    chkCenterAlign->setToolTip("中心对齐后边界清零");

    // ══ 采集卡/光纤标定时延（逗号分隔的整数数组）══════════════════
    QLineEdit *editCaliCardDelay = new QLineEdit(vecToStr(m_imagingReconParams.caliCardDelay));
    editCaliCardDelay->setToolTip("采集卡标定时延，逗号分隔（如 0,2,2,2,4,6,6,8）");
    QLineEdit *editCaliFiberDelay = new QLineEdit(vecToStr(m_imagingReconParams.caliFiberDelay));
    editCaliFiberDelay->setToolTip("光纤标定时延，逗号分隔（如 534,484,428,372,322,264,282,202）");

    reconLayout->addRow("自激发起始(delay):", delay);
    reconLayout->addRow("一级声速:", sos1);
    reconLayout->addRow("二级声速:", sos2);
    reconLayout->addRow(isDualSoS);
    reconLayout->addRow("滤波器类型:", filterType);
    reconLayout->addRow("低频截止:", freqLow);
    reconLayout->addRow("高频截止:", freqHigh);
    reconLayout->addRow("数据阈值:", threshold);
    reconLayout->addRow("动态范围:", dynRange);
    reconLayout->addRow("输出类型:", outputType);
    reconLayout->addRow("时延补偿点:", spnDelayTimePoint);
    reconLayout->addRow("S1 周期:", spnS1Period);
    reconLayout->addRow(chkCutoff);
    reconLayout->addRow("衰减起始采样点:", spnCutoffPoint);
    reconLayout->addRow(chkCenterAlign);
    reconLayout->addRow("采集卡标定时延:", editCaliCardDelay);
    reconLayout->addRow("光纤标定时延:", editCaliFiberDelay);
    tabs->addTab(wrapScroll(reconPage), "重建参数");

    // 按钮 —— 使用自定义布局确保顺序：设为默认 | 恢复默认 | 应用 | 取消 | 确定
    QWidget *btnWidget = new QWidget();
    QHBoxLayout *btnLayout = new QHBoxLayout(btnWidget);
    btnLayout->setContentsMargins(0, 6, 0, 0);
    btnLayout->setSpacing(8);

    QPushButton *btnSaveDefault = new QPushButton("设为默认");
    QPushButton *btnRestore  = new QPushButton("恢复默认");
    QPushButton *btnApply    = new QPushButton("应用");
    QPushButton *btnCancel   = new QPushButton("取消");
    QPushButton *btnOk       = new QPushButton("确定");

    btnRestore->setProperty("isDefaultRestore", true);
    btnRestore->style()->unpolish(btnRestore);
    btnRestore->style()->polish(btnRestore);

    btnLayout->addWidget(btnSaveDefault);
    btnLayout->addWidget(btnRestore);
    btnLayout->addStretch();
    btnLayout->addWidget(btnApply);
    btnLayout->addWidget(btnCancel);
    btnLayout->addWidget(btnOk);

    mainLayout->addWidget(btnWidget);

    // 收集参数的 lambda，供 确定/应用 复用
    auto collectParams = [this, radioFull, radioFast, radioMulti, radioDirect, isSaveRecon,
                          spnPhysicalCh, spnChannelNum,
                          stepsize, moveAline, channelAline, nx, ny, dx, dy, x0, y0,
                          delay, sos1, sos2, isDualSoS, filterType,
                          freqLow, freqHigh, threshold, dynRange, outputType,
                          spnDelayTimePoint, spnS1Period, chkCutoff, spnCutoffPoint, chkCenterAlign,
                          editCaliCardDelay, editCaliFiberDelay]()
    {
        GeneralParams general;
        general.daq_hz = m_imagingGeneralParams.daq_hz;
        int acqTimeNs = ui->edtDataTime->text().toInt();
        general.depth  = (m_sampleIntervalNs > 0)
            ? static_cast<int>(acqTimeNs / m_sampleIntervalNs)
            : 50000;
        general.isFullScan = radioFull->isChecked();
        general.isFastScan = radioFast->isChecked();
        general.isMultiFiber = radioMulti->isChecked();
        general.cardNum           = m_imagingGeneralParams.cardNum;  // 内部固定
        general.physicalChannels  = spnPhysicalCh->value();
        general.channelNum        = spnChannelNum->value();
        general.isSaveReconData = isSaveRecon->isChecked();

        ScanParams scan;
        scan.stepsize_um = static_cast<float>(stepsize->value());
        scan.move_aline = moveAline->value();
        scan.channel_aline = channelAline->value();
        scan.nx = nx->value();
        scan.ny = ny->value();
        scan.dx_um = static_cast<float>(dx->value());
        scan.dy_um = static_cast<float>(dy->value());
        scan.x0_m = static_cast<float>(x0->value() * 1e-3);
        scan.y0_m = static_cast<float>(y0->value() * 1e-3);

        ReconParams recon;
        recon.delay = delay->value();
        recon.sos1_mps = static_cast<float>(sos1->value());
        recon.sos2_mps = static_cast<float>(sos2->value());
        recon.isDualSoS = isDualSoS->isChecked();
        recon.filterType = filterType->currentText();
        recon.filterFreqLow_Hz = freqLow->value() * 1e6f;
        recon.filterFreqHigh_Hz = freqHigh->value() * 1e6f;
        recon.threshold = static_cast<float>(threshold->value());
        recon.dynRange_db = static_cast<float>(dynRange->value());
        recon.outputType = outputType->currentText();

        // ══ 新字段映射 ═══════════════════════════════════════════
        recon.delayTimePoint = spnDelayTimePoint->value();
        recon.s1Period       = spnS1Period->value();
        recon.isCutoffLoc    = chkCutoff->isChecked();
        recon.cutoffLoc      = spnCutoffPoint->value();
        recon.isCenterAlign  = chkCenterAlign->isChecked();

        // 采集卡/光纤标定时延（从逗号分隔文本读取）
        recon.caliCardDelay  = strToVec(editCaliCardDelay->text());
        recon.caliFiberDelay = strToVec(editCaliFiberDelay->text());

        // ══ 声速参数保护（C 库无条件要求 lower_sos > 0）══════════
        if (recon.sos1_mps <= 0) { recon.sos1_mps = 1500.0f; }
        if (recon.isDualSoS && recon.sos2_mps <= 0) {
            recon.sos2_mps = recon.sos1_mps;
        }

        // 配准数据（由加载的 peizhun 文件填充）
        recon.xPeizhun     = m_imagingReconParams.xPeizhun;
        recon.yPeizhun     = m_imagingReconParams.yPeizhun;

        // 存储重建数据提示目录位置
        if (general.isSaveReconData) {
            logMessage(QString("[存储] 重建数据将保存至: %1/frame_data/")
                       .arg(QCoreApplication::applicationDirPath()));
        }

        // 测试数据模式：自动覆盖参数为 F8 示例值，无需手动修改 UI
        if (m_useTestImagingData) {
            general.cardNum = kTestCardNum;           // 8
            general.depth = kTestDepth;               // 12500
            general.channelNum = 8;
            general.physicalChannels = 8;
            general.isMultiFiber = false;
            scan.move_aline = 200;
            scan.channel_aline = 175;
            scan.nx = 800;
            scan.ny = 500;
            scan.stepsize_um = 20.0f;
            scan.dx_um = 20.0f;
            scan.dy_um = 20.0f;
            scan.x0_m = -8e-3f;
            scan.y0_m = 3e-3f;
            recon.delay = 536;
            recon.sos1_mps = 1500.0f;
            recon.sos2_mps = 1500.0f;
            recon.isDualSoS = false;
            recon.filterType = "None";
            recon.threshold = 2000.0f;
            recon.dynRange_db = 50.0f;
            recon.outputType = "RF";
            logMessage(QString("[成像测试] 使用 F8 测试参数: depth=%1 card=%2 nx=%3 ny=%4 moveAline=%5")
                       .arg(general.depth).arg(general.cardNum)
                       .arg(scan.nx).arg(scan.ny).arg(scan.move_aline));
        }

        m_imagingController->configure(general, scan, recon);

        // 持久化保存
        m_imagingGeneralParams = general;
        m_imagingScanParams = scan;
        m_imagingReconParams = recon;
        saveSettings();

        logMessage("成像参数已配置");
    };

    // 按钮信号连接
    connect(btnOk, &QPushButton::clicked, this, [collectParams, this]() {
        collectParams();
        m_imagingConfigDialog->accept();
    });
    // 配准文件加载（按钮在通用参数页 -> "配准校准"行）
    QString *lastPeizhunPath = new QString;  // 堆分配，跨 lambda 持久
    connect(btnLoadPeizhun, &QPushButton::clicked, this, [this, lblPeizhunStatus, lastPeizhunPath,
                                                          editCaliCardDelay, editCaliFiberDelay]() {
        QString path = QFileDialog::getOpenFileName(m_imagingConfigDialog,
            "选择配准文件", *lastPeizhunPath, "配准文件 (*.bin);;所有文件 (*)");
        if (path.isEmpty()) return;

        QFile f(path);
        if (!f.open(QIODevice::ReadOnly)) {
            logMessage(QString("无法打开配准文件: %1").arg(path));
            return;
        }
        QDataStream ds(&f);
        ds.setByteOrder(QDataStream::LittleEndian);

        int32_t count = 0;
        ds >> count;
        if (count <= 0 || count > 1024) {
            logMessage(QString("配准文件格式错误: count=%1").arg(count));
            return;
        }

        QVector<int> xPeizhun(count), yPeizhun(count);
        for (int i = 0; i < count; ++i) ds >> xPeizhun[i];
        for (int i = 0; i < count; ++i) ds >> yPeizhun[i];

        if (ds.status() != QDataStream::Ok) {
            logMessage("配准文件读取错误");
            return;
        }

        m_imagingReconParams.xPeizhun = xPeizhun;
        m_imagingReconParams.yPeizhun = yPeizhun;
        // 注意：配准文件只包含 x/y_peizhun，不包含标定时延
        // 标定时延由 UI 中的 editCaliCardDelay/editCaliFiberDelay 提供
        m_peizhunLoaded = true;
        m_peizhunFilePath = path;
        *lastPeizhunPath = path;
        lblPeizhunStatus->setText(QString("已加载: %1").arg(QFileInfo(path).fileName()));
        logMessage(QString("配准文件已加载: %1 (%2 通道)").arg(path).arg(count));
    });

    connect(btnCancel, &QPushButton::clicked, m_imagingConfigDialog, &QDialog::reject);
    connect(btnApply, &QPushButton::clicked, this, [collectParams]() {
        collectParams();
    });

    // “设为默认”：保存当前弹窗控件值为默认参数；“恢复默认”：读取已存默认（未保存过则回退出厂值）
    auto applyDefaults = [=](const QVariantMap &d) {
        auto v = [&d](const QString &k, const QVariant &f) {
            return d.contains(k) ? d.value(k) : f;
        };
        radioFull->setChecked(v("radioFull", false).toBool());
        radioFast->setChecked(v("radioFast", true).toBool());
        radioMulti->setChecked(v("radioMulti", false).toBool());
        radioDirect->setChecked(v("radioDirect", true).toBool());
        isSaveRecon->setChecked(v("isSaveRecon", false).toBool());
        spnPhysicalCh->setValue(v("physicalCh", 8).toInt());
        spnChannelNum->setValue(v("channelNum", 64).toInt());
        stepsize->setValue(v("stepsize", 10).toDouble());
        moveAline->setValue(v("moveAline", 100).toInt());
        channelAline->setValue(v("channelAline", 50).toInt());
        nx->setValue(v("nx", 1200).toInt());
        ny->setValue(v("ny", 800).toInt());
        dx->setValue(v("dx", 10).toDouble());
        dy->setValue(v("dy", 10).toDouble());
        x0->setValue(v("x0", -6).toDouble());
        y0->setValue(v("y0", 4).toDouble());
        delay->setValue(v("delay", 141).toInt());
        sos1->setValue(v("sos1", 1500).toDouble());
        sos2->setValue(v("sos2", 1560).toDouble());
        isDualSoS->setChecked(v("isDualSoS", false).toBool());
        filterType->setCurrentText(v("filterType", "Bandpass").toString());
        freqLow->setValue(v("freqLow", 1).toDouble());
        freqHigh->setValue(v("freqHigh", 40).toDouble());
        threshold->setValue(v("threshold", 1000).toDouble());
        dynRange->setValue(v("dynRange", 50).toDouble());
        outputType->setCurrentText(v("outputType", "RF").toString());
        spnDelayTimePoint->setValue(v("delayTimePoint", 1601).toInt());
        spnS1Period->setValue(v("s1Period", 2500).toInt());
        chkCutoff->setChecked(v("cutoff", false).toBool());
        spnCutoffPoint->setValue(v("cutoffPoint", 2501).toInt());
        chkCenterAlign->setChecked(v("centerAlign", true).toBool());
        editCaliCardDelay->setText(v("caliCardDelay", "0,2,2,2,4,6,6,8").toString());
        editCaliFiberDelay->setText(v("caliFiberDelay", "534,484,428,372,322,264,282,202").toString());
    };
    auto collectDefaults = [=]() {
        QVariantMap d;
        d["radioFull"] = radioFull->isChecked();
        d["radioFast"] = radioFast->isChecked();
        d["radioMulti"] = radioMulti->isChecked();
        d["radioDirect"] = radioDirect->isChecked();
        d["isSaveRecon"] = isSaveRecon->isChecked();
        d["physicalCh"] = spnPhysicalCh->value();
        d["channelNum"] = spnChannelNum->value();
        d["stepsize"] = stepsize->value();
        d["moveAline"] = moveAline->value();
        d["channelAline"] = channelAline->value();
        d["nx"] = nx->value();
        d["ny"] = ny->value();
        d["dx"] = dx->value();
        d["dy"] = dy->value();
        d["x0"] = x0->value();
        d["y0"] = y0->value();
        d["delay"] = delay->value();
        d["sos1"] = sos1->value();
        d["sos2"] = sos2->value();
        d["isDualSoS"] = isDualSoS->isChecked();
        d["filterType"] = filterType->currentText();
        d["freqLow"] = freqLow->value();
        d["freqHigh"] = freqHigh->value();
        d["threshold"] = threshold->value();
        d["dynRange"] = dynRange->value();
        d["outputType"] = outputType->currentText();
        d["delayTimePoint"] = spnDelayTimePoint->value();
        d["s1Period"] = spnS1Period->value();
        d["cutoff"] = chkCutoff->isChecked();
        d["cutoffPoint"] = spnCutoffPoint->value();
        d["centerAlign"] = chkCenterAlign->isChecked();
        d["caliCardDelay"] = editCaliCardDelay->text();
        d["caliFiberDelay"] = editCaliFiberDelay->text();
        return d;
    };
    connect(btnSaveDefault, &QPushButton::clicked, this, [collectDefaults]() {
        QSettings s(paimageSettingsPath(), QSettings::IniFormat);
        s.setValue("ImagingConfigDialog/Defaults", QVariant(collectDefaults()));
        s.sync();
    });
    connect(btnRestore, &QPushButton::clicked, this, [=]() {
        QSettings s(paimageSettingsPath(), QSettings::IniFormat);
        applyDefaults(s.value("ImagingConfigDialog/Defaults").toMap());
    });

    // 关闭时保存窗口大小
    connect(m_imagingConfigDialog, &QDialog::finished, this, [this](int) {
        if (!m_imagingConfigDialog) return;
        QSettings s(paimageSettingsPath(), QSettings::IniFormat);
        s.setValue("ImagingConfigDialog/Size", m_imagingConfigDialog->size());
        s.sync();
    });

    connect(m_imagingConfigDialog,&QDialog::accepted,this,[this]{logMessage("成像参数配置完成");});
    showParameterEditor(m_imagingConfigDialog);
}

void MainWindow::onImagingStarted()
{
    m_imagingPulseCount = 0;
    // The persistent svcReady slot may already have admitted a physical Ring
    // round. Reset counters without losing that round's one-shot gate edge.
    m_roundUi.reset(m_imagingController && m_imagingController->isRingMode());
    // 保存当前频率颜色图色条范围（切到像素图前）并持久化
    if (m_colorMap) {
        m_freqColorRange = m_colorMap->dataRange();
        saveSettings();
    }
    setRingImagingStatusText(QStringLiteral("正在启动…"));
    m_lblImagingStatus->setStyleSheet(
        "color: #FFAA00; background: transparent; padding: 2px 8px;"
        "font-size: 12px;");
    logMessage("成像重建已启动");
}

void MainWindow::onImagingStopped()
{
    // 保存当前像素图色条范围（切回频率颜色图前）并持久化
    if (m_colorMap) {
        m_pixelColorRange = m_colorMap->dataRange();
        saveSettings();
    }

    setRingImagingStatusText(QStringLiteral("成像已停止"));
    m_lblImagingStatus->setStyleSheet(
        "color: #888888; background: transparent; padding: 2px 8px;"
        "font-size: 12px;");
    logMessage("成像重建已停止");

    // 恢复各通道瞬时频率热图（横轴=采样点，纵轴=通道编号）
    if (m_colorMap) {
        int numChannels = m_nCards * 2;
        int numSamples  = 1024;
        m_colorMap->data()->setSize(numSamples, numChannels);
        m_colorMap->data()->setRange(QCPRange(0, numSamples-1), QCPRange(0, numChannels-1));
        m_colorMapPlot->xAxis->setLabel("采样点");
        m_colorMapPlot->yAxis->setLabel("通道编号");
        m_colorMapPlot->xAxis->setRange(0, numSamples-1);
        m_colorMapPlot->yAxis->setRange(-0.5, numChannels-0.5);
        QVector<double> yTicks;
        QVector<QString> yLabels;
        for (int i = 0; i < numChannels; ++i) {
            yTicks << i;
            yLabels << QString("卡%1-%2").arg(i/2+1).arg(i%2==0?'A':'B');
        }
        QSharedPointer<QCPAxisTickerText> textTicker(new QCPAxisTickerText);
        textTicker->addTicks(yTicks, yLabels);
        m_colorMapPlot->yAxis->setTicker(textTicker);
        m_colorScale->setLabel("频率 (kHz)");
        m_colorScale->axis()->setLabelColor(QColor(180, 180, 180));
        m_colorMapPlot->replot(QCustomPlot::rpQueuedReplot);
    }

    // 恢复保存的频率颜色图色条范围
    if (m_colorMap) {
        m_settingColorRange = true;
        m_colorMap->setDataRange(m_freqColorRange);
        m_colorScale->axis()->setRange(m_freqColorRange);
        m_colorMapPlot->replot(QCustomPlot::rpQueuedReplot);
        m_settingColorRange = false;
    }

    // ══ 确保底部信息栏始终可见（线性扫描模式下 statsLayout 可能被挤压）══
    for (int i = 0; i < CARDS_PER_DISPLAY_GROUP; ++i) {
        if (m_lblStats[i]) {
            m_lblStats[i]->setVisible(true);
            m_lblStats[i]->setMinimumHeight(20);
        }
    }
    if (ui->lblGroupInfo) {
        ui->lblGroupInfo->setVisible(true);
        ui->lblGroupInfo->setMinimumHeight(20);
    }
}

void MainWindow::onImagingImageReady(const QImage &image, int seq)
{
    if (image.isNull()) return;
    m_roundUi.onFrame();   // 线性模式输出帧沿用同一 per-round 计数
    saveReconImage(image, "linear");

    // 从 ImagingController 获取原始 float 帧数据
    QVector<float> frameData = m_imagingController->getLatestFrameData();
    int w = m_imagingController->frameWidth();
    int h = m_imagingController->frameHeight();

    if (frameData.isEmpty() || w <= 0 || h <= 0) return;

    // 线性扫描：重建图像显示在独立弹窗（首次重建帧到达时创建并弹出）
    if (m_cmbImagingMode && m_cmbImagingMode->currentIndex() == 0) {
        if (!m_imagingDisplayWindow) {
            m_imagingDisplayWindow = new ImagingDisplayWindow();
        }
        if (!m_imagingDisplayWindow->isVisible()) {
            m_imagingDisplayWindow->show();
            m_imagingDisplayWindow->raise();
            m_imagingDisplayWindow->activateWindow();
        }
        m_imagingDisplayWindow->showImage(frameData, w, h, seq);
    }

    // ══ 帧管线耗时统计 ════════════════════════════════════════
    static uint64_t lastFrameUs = 0;
    uint64_t nowUs = static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count());
    if (lastFrameUs != 0) {
        uint64_t totalUs = nowUs - lastFrameUs;
        // 每 30 帧输出一次平均耗时，避免刷屏
        static int frameCount = 0;
        static uint64_t accumUs = 0;
        ++frameCount;
        accumUs += totalUs;
        if (frameCount >= 30) {
            uint64_t avgUs = accumUs / frameCount;
            logDiagnosticMessage(QString("[成像帧耗时] %1 帧平均 %2 ms（约 %3 FPS）")
                       .arg(frameCount)
                       .arg(avgUs / 1000.0, 0, 'f', 1)
                       .arg(1000000.0 / avgUs, 0, 'f', 1));
            frameCount = 0;
            accumUs = 0;
        }
    }
    lastFrameUs = nowUs;
}

void MainWindow::onImagingError(const QString &error)
{
    suspendRingVideoInput();
    m_imagingServiceReady.store(false, std::memory_order_release);
    m_restartRingOnSvcStop = false;
    m_ringSnapshotAdmissionBlocked.store(true, std::memory_order_release);
    stopRingFeedWorker();
    settlePendingTerminalPngs(QStringLiteral("service_error"));
    if (m_imagingBypass) m_imagingBypass->setServiceReady(false);
    logMessage(QString("成像错误: %1").arg(error));
    m_imagingTimer->stop();
    m_roundUi.clearPreviewRound();
    m_imagingEnabled = false;
    const bool releasing = m_imagingController && m_imagingController->hasActiveService()
                            && !m_imagingController->isRunning();
    if (m_chkRealtimeImaging) {
        QSignalBlocker blocker(m_chkRealtimeImaging);
        m_chkRealtimeImaging->setChecked(false);
        refreshRealtimeToggleAccess();
    }
    setImagingParamControlsEnabled(!releasing);  // 有活动资源时由 svcStopped 重新开放入口
    if (m_lblImagingStatus) {
        setRingImagingStatusText(m_imagingController && m_imagingController->isRingMode()
            ? QStringLiteral("成像失败")
            : QStringLiteral("成像失败，释放后请重新勾选（原始采集独立）"));
        m_lblImagingStatus->setStyleSheet(
            "color: #FF4444; background: transparent; padding: 2px 8px;"
            "font-size: 12px;");
    }
}

// =====================================================================
// saveReconImage — 实时重建图像 PNG 保存（随数据保存开关联动）
// 文件名：数据保存框文件后缀 + 时间戳（+ 波长/模式标签）
// =====================================================================
void MainWindow::saveReconImage(const QImage &image, const QString &tag)
{
    if (!m_reconSaveEnabled || image.isNull() || m_reconSaveDir.isEmpty()) return;

    const QString ts = QDateTime::currentDateTime().toString("yyyyMMdd_HHmmss_zzz");
    const QString stem = m_reconSaveSuffix.trimmed();
    const QString name = stem.isEmpty()
        ? QString("%1_%2.png").arg(ts).arg(tag)
        : QString("%1_%2_%3.png").arg(stem).arg(ts).arg(tag);
    const QString path = QDir(m_reconSaveDir).filePath(name);
    if (!image.save(path, "PNG")) {
        logMessage(QString("[图像保存] PNG 写入失败: %1").arg(path));
    }
}

// =====================================================================
// 加载测试数据 bin 文件
// =====================================================================
bool MainWindow::loadTestImagingData()
{
    QString exeDir = QCoreApplication::applicationDirPath();
    QString dataPath = exeDir + "/all_frames_f8_cpp_float_v2.bin";

    if (!readBinaryFloats(dataPath.toUtf8().constData(), m_testImagingData)) {
        logMessage(QString("[成像测试] 无法打开数据文件: %1").arg(dataPath));
        return false;
    }
    m_testImagingPulseIndex = 0;

    // 测试数据使用固定已知参数，不依赖 UI 持久化值
    int onePulse  = kTestCardNum * kTestDepth; // 8 * 12500 = 100000
    int totalPulses = static_cast<int>(m_testImagingData.size()) / onePulse;

    if (totalPulses == 0) {
        logMessage(QString("[成像测试] 数据文件过小: %1 floats, 每脉冲需 %2")
                   .arg(m_testImagingData.size()).arg(onePulse));
        return false;
    }

    logMessage(QString("[成像测试] 加载 %1: %2 floats, %3 脉冲")
               .arg(dataPath)
               .arg(m_testImagingData.size())
               .arg(totalPulses));
    return true;
}

// =====================================================================
// 成像脉冲馈送（独立 5ms 定时器，独立于 33ms 显示刷新）
// 每 tick 馈送一个脉冲给 ImagingSvc
// kUseTestImagingData=true 时从 bin 文件读取，否则从 DisplayBuffer 实时读取
// =====================================================================
void MainWindow::feedImagingPulse()
{
    if (!m_imagingController || !m_imagingController->isRunning())
        return;
    if (m_imagingController->isRingMode())
        return;   // 环形模式由独立工作线程馈送，主线程定时器不参与
    if (!m_imagingEnabled) return;

    // ══ 馈送阶段计时 ════════════════════════════════════════════
    uint64_t tFeedStart = std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();

    if (m_useTestImagingData) {
        // ── 测试数据模式：从预加载的 bin 文件中逐脉冲馈送 ──
        if (m_testImagingData.empty() && !loadTestImagingData())
            return;

        // 使用测试数据固定深度，不依赖 UI 持久化值
        int depth     = kTestDepth;     // 12500
        int onePulse  = kTestCardNum * depth; // 8 * 12500 = 100000

        // 检查是否所有脉冲馈送完毕，循环从头开始
        if (static_cast<size_t>(m_testImagingPulseIndex * onePulse) >= m_testImagingData.size()) {
            m_testImagingPulseIndex = 0;
            m_imagingPulseCount = 0;
            logMessage("[成像测试] 数据循环，重新开始馈送");
        }

        const float *pulseBase = m_testImagingData.data() +
                                 m_testImagingPulseIndex * onePulse;
        static uint16_t testSeq = 0;
        ++testSeq;

        // 映射：bin卡 [0,1]→our卡0, [2,3]→卡1, [4,5]→卡2, [6,7]→卡3
        for (int card = 0; card < 4; ++card) {
            int testA = card * 2;
            int testB = card * 2 + 1;
            if (testB >= kTestCardNum) break;

            const float *srcA = pulseBase + testA * depth;
            const float *srcB = pulseBase + testB * depth;

            QVector<float> freqA(depth);
            QVector<float> freqB(depth);
            memcpy(freqA.data(), srcA, depth * sizeof(float));
            memcpy(freqB.data(), srcB, depth * sizeof(float));

            m_imagingController->feedPulseData(card, testSeq, freqA, freqB);
        }

        m_imagingController->flushPulseData();

        // ══ 馈送阶段计时 ════════════════════════════════════
        uint64_t tFeedEnd = std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count();
        static uint64_t accumFeed = 0;
        static int feedCount = 0;
        accumFeed += (tFeedEnd - tFeedStart);
        if (++feedCount >= 200) {
            logDiagnosticMessage(QString("[成像馈送耗时] %1 次平均 %2 us/脉冲")
                       .arg(feedCount).arg(accumFeed / feedCount));
            feedCount = 0; accumFeed = 0;
        }

        m_imagingPulseCount++;
        m_testImagingPulseIndex++;

        // 存储重建数据：按帧保存（每 move_aline 个脉冲合并为一个文件）
        if (m_imagingGeneralParams.isSaveReconData) {
            static QByteArray frameBuf;
            static int savedPulseCount = 0;
            static int frameFileIndex = 0;
            if (savedPulseCount == 0) {
                frameBuf.clear();
                frameBuf.reserve(onePulse * m_imagingScanParams.move_aline * 4);
            }
            frameBuf.append(reinterpret_cast<const char*>(pulseBase),
                            onePulse * sizeof(float));
            savedPulseCount++;
            if (savedPulseCount >= m_imagingScanParams.move_aline) {
                QString frameDir = QApplication::applicationDirPath() + "/frame_data";
                QDir().mkpath(frameDir);
                QString fname = QString("%1/frame_%2.bin")
                    .arg(frameDir).arg(++frameFileIndex, 3, 10, QChar('0'));
                QFile pf(fname);
                if (pf.open(QIODevice::WriteOnly)) {
                    pf.write(frameBuf);
                    pf.close();
                }
                savedPulseCount = 0;
                frameBuf.clear();
            }
        }

        int moveAline = m_imagingScanParams.move_aline;
        int progress = m_imagingPulseCount % moveAline;
        if (progress == 0) progress = moveAline;
        m_lblImagingStatus->setText(
            QString("测试脉冲 %1/%2 · 输出 %3 帧")
            .arg(progress).arg(moveAline).arg(m_roundUi.frameCount()));
        return;
    }

    if (m_skewSession) {
        setRingImagingStatusText(QStringLiteral("跨卡失步，成像暂停，本圈未完整"));
        return;
    }
    // ── 实时数据模式：从 DisplayBuffer 读取采集卡数据 ──
    if (!m_netController) return;

    static int64_t feedCounter = 0;
    feedCounter++;

    bool hasNewData = false;
    for (int globalCard = 0; globalCard < m_nCards; ++globalCard) {
        DisplayBuffer *db = m_netController->displayBuffer(globalCard);
        if (!db) continue;
        DisplayBuffer::FullResSnapshot snap;
        if (db->peekLatestFull(snap) && snap.valid) {
            // 跳过触发序号未变的数据（停止测量后 DisplayBuffer 保留旧快照）
            if (snap.triggerSeq == m_lastFeedSeq[globalCard]) continue;
            m_lastFeedSeq[globalCard] = snap.triggerSeq;
            hasNewData = true;
            size_t szA = snap.freqA.size();
            size_t szB = snap.freqB.size();
            QVector<float> freqA(static_cast<int>(szA), 0.0f);
            QVector<float> freqB(static_cast<int>(szB), 0.0f);
            if (szA > 0) memcpy(freqA.data(), snap.freqA.data(), szA * sizeof(float));
            if (szB > 0) memcpy(freqB.data(), snap.freqB.data(), szB * sizeof(float));
            m_imagingController->feedPulseData(globalCard, snap.triggerSeq, freqA, freqB);
            if (feedCounter % 600 == 0) {
                logDiagnosticMessage(QString("[成像馈送] 卡%1 seq=%2 freqA=%3 freqB=%4")
                           .arg(globalCard).arg(snap.triggerSeq)
                           .arg(freqA.size()).arg(freqB.size()));
            }
        }
    }

    // 无新数据时跳过（避免停止测量后反复馈送旧数据）
    if (!hasNewData) return;

    // 所有卡馈送完成后提交脉冲
    m_imagingController->flushPulseData();

    // ══ 馈送阶段计时（实时模式）════════════════════════════
    uint64_t tFeedEnd = std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
    static uint64_t accumFeed = 0;
    static int feedCount = 0;
    accumFeed += (tFeedEnd - tFeedStart);
    if (++feedCount >= 200) {
        logDiagnosticMessage(QString("[成像馈送耗时] %1 次平均 %2 us/脉冲")
                   .arg(feedCount).arg(accumFeed / feedCount));
        feedCount = 0; accumFeed = 0;
    }

    m_imagingPulseCount++;

    int moveAline = m_imagingScanParams.move_aline;
    int progress  = m_imagingPulseCount % moveAline;
    if (progress == 0) progress = moveAline;
    m_lblImagingStatus->setText(QString("采集脉冲 %1/%2 · 输出 %3 帧")
                                .arg(progress).arg(moveAline)
                                .arg(m_roundUi.frameCount()));
}

// =====================================================================
// 环形模式实时馈送（独立工作线程，高速率化）
// DataProcessor 每完成一个触发即入队（ringFeedSink），本工作线程按序送入
// RingBlockAssembler；组满 perChannelBlock 后回调提交环形块。
// 与 UI 主线程完全解耦，避免 latest-only 显示缓冲在高触发率下丢触发。
// =====================================================================
void MainWindow::startRingFeedWorker()
{
#ifdef MAINWINDOW_START_TEST_SEAM
    ++m_testFeedStarts;
#endif
    if (!m_imagingBypass) return;
    const auto beginNs = paimage::SocketReceiver::now();
    m_imagingBypass->clear(ImagingSubmitResult::StaleSession);
    m_imagingBypass->setEnabled(true);
    m_imagingBypass->setServiceReady(m_imagingServiceReady.load(std::memory_order_acquire));
    const auto endNs = paimage::SocketReceiver::now();
    recordDiagnosticAction(QStringLiteral("imaging_queue_initialized"),
        {{"startMonotonicNs", QString::number(beginNs)},
         {"endMonotonicNs", QString::number(endNs)},
         {"durationNs", QString::number(endNs - beginNs)},
         {"clearReason", QStringLiteral("stale_session")}});
}

void MainWindow::stopRingFeedWorker()
{
    {
        std::lock_guard<std::mutex> lock(m_ringAssemblerMutex);
        m_ringReadyFromRound = {};
        m_ringInputRevision = 0;
    }
    if (!m_imagingBypass) return;
    const auto beginNs = paimage::SocketReceiver::now();
    m_imagingBypass->setEnabled(false);
    m_imagingBypass->clear(ImagingSubmitResult::Disabled);
    const auto endNs = paimage::SocketReceiver::now();
    recordDiagnosticAction(QStringLiteral("imaging_queue_cleared"),
        {{"startMonotonicNs", QString::number(beginNs)},
         {"endMonotonicNs", QString::number(endNs)},
         {"durationNs", QString::number(endNs - beginNs)},
         {"clearReason", QStringLiteral("disabled")}});
}

bool MainWindow::matchesRingAdmission(const TriggerGroup& frame) const
{
    const paimage::RoundIdentity round{frame.measurementSession, frame.roundGeneration};
    return m_ringInputRevision && frame.frontendFilterRevision == m_ringInputRevision &&
           frame.sampleCount == m_ringInputSamples && m_ringAdmissionSession &&
           round.measurementSession == m_ringAdmissionSession && m_ringReadyFromRound.valid() &&
           m_ringReadyFromRound <= round && m_imagingServiceReady.load(std::memory_order_acquire) &&
           m_measurementRingImagingAvailable.load(std::memory_order_acquire);
}

ImagingSubmitResult MainWindow::ringFeedSink(const TriggerGroupConstPtr& frame, bool fromListener,
                                             NetworkController* source)
{
    if (!m_imagingBypass) return ImagingSubmitResult::Disabled;
    if (fromListener) {
        if (!frame || !frame->hasPhysicalRoundIdentity()) return ImagingSubmitResult::InvalidFrame;
        const auto binding = m_ringRoundDirection.find(frame->physicalRoundIdentity());
        if (!binding || binding->window.revision != frame->frontendFilterRevision)
            return ImagingSubmitResult::ServiceNotReady;
        const auto targetN = binding->window.triggerLimit();
        const bool atTarget=source && frame->logicalTriggerIndex>=0 &&
            std::uint64_t(frame->logicalTriggerIndex)+1==targetN;
        const paimage::RoundIdentity round{frame->measurementSession,frame->roundGeneration};
        paimage::TimeoutPresentation::Target target;
        if (atTarget) {
            // Snapshot writer intent before the assembler lock, never from
            // a GPU/GUI completion. Count can already own the old intent.
            const auto intent=source->rawSaveIntent();
            auto directory=intent.automatic ?
                source->lookupAutoSaveRoundDirectory(round.measurementSession,round.roundGeneration) : intent.directory;
            if (intent.automatic && source->autoSaveRequestId()!=intent.autoSaveRequestId)
                directory.clear();
            if (intent.requestId && !directory.isEmpty())
                target={QDir(directory).filePath("recon_png"),intent.suffix,intent.requestId,intent.listenId};
        }
        std::lock_guard<std::mutex> lock(m_ringAssemblerMutex);
        if (!matchesRingAdmission(*frame)) return ImagingSubmitResult::ServiceNotReady;
        if (atTarget) {
            const auto result=m_imagingBypass->tryPush(frame);
            if (result==ImagingSubmitResult::Accepted) bindTerminalPngLocked(round,std::move(target));
            return result;
        }
    } else if (frame && frame->normalizationApplied) {
        std::lock_guard<std::mutex> lock(m_ringAssemblerMutex);
        const paimage::RoundIdentity round{frame->measurementSession, frame->roundGeneration};
        if (m_ringAdmissionSession && round.measurementSession == m_ringAdmissionSession &&
            (!m_measurementRingImagingAvailable.load() || !m_ringReadyFromRound.valid() ||
             round < m_ringReadyFromRound))
            return ImagingSubmitResult::ServiceNotReady;
    }
    return m_imagingBypass->tryPush(frame);
}

void MainWindow::configureRingAssembler()
{
#ifdef MAINWINDOW_START_TEST_SEAM
    ++m_testAssemblerConfigs;
#endif
    if (!m_imagingController || !m_ringAssembler) return;
    const auto configureBeginNs = paimage::SocketReceiver::now();
    const RingReconCudaConfig &cfg = m_imagingController->ringConfig();
    const int overlap = m_imagingController->ringScanOverlapAlines();
    const bool roundConfigValid =
        AcquisitionRoundPlan::validOverlap(cfg.alinesPerFrame, cfg.enabledChannelCount, overlap) &&
        cfg.enabledChannelCount > 0 && cfg.alinesPerChannelPerBlock > 0 &&
        cfg.sampDepth > 0 && cfg.alinesPerChannelPerFrame > 0 &&
        cfg.alinesPerFrame > 0 && cfg.alinesPerFrame % cfg.enabledChannelCount == 0 &&
        cfg.alinesPerFrame / cfg.enabledChannelCount == 2 * cfg.alinesPerChannelPerFrame &&
        cfg.alinesPerFrame % (cfg.enabledChannelCount * cfg.alinesPerChannelPerBlock) == 0;
    if (!roundConfigValid) {
        m_ringAssemblerConfigured = false;
        recordDiagnosticAction(QStringLiteral("imaging_assembler_invalid_config"),
            {{"enabledChannelCount", cfg.enabledChannelCount},
             {"alinesPerFrame", cfg.alinesPerFrame},
             {"alinesPerChannelPerFrame", cfg.alinesPerChannelPerFrame},
             {"alinesPerChannelPerBlock", cfg.alinesPerChannelPerBlock},
             {"sampDepth", cfg.sampDepth},
             {"logicalRoundConfigSource", QStringLiteral(
                 "RingReconCudaConfig.alinesPerFrame/enabledChannelCount")}});
        logMessage(QStringLiteral("[环形采集] 轮次配置不一致，拒绝初始化组包器"));
        return;
    }
    const int logicalTriggersPerRound =
        ringLogicalTriggersPerRound(cfg.alinesPerFrame, cfg.enabledChannelCount);
    int enabled[8];
    for (int i = 0; i < 8; ++i) enabled[i] = cfg.enabledChannels[i] ? 1 : 0;
    if (m_imagingBypass) {
        std::array<bool, 8> channelMask{};
        for (int i = 0; i < 8; ++i) channelMask[i] = enabled[i] != 0;
        m_imagingBypass->setEnabledChannels(channelMask);
    }
    const double sectorWidth = 360.0 / cfg.enabledChannelCount;
    const double step = sectorWidth / cfg.alinesPerChannelPerFrame;

    const auto physicalRound = m_netController
        ? m_netController->physicalRoundSnapshot()
        : paimage::PhysicalRoundNormalizer::Snapshot{};
    { std::lock_guard<std::mutex> lock(m_ringAssemblerMutex);
      m_ringPresentation.reset();
      m_timeoutPresentation.reset();
      m_lastRingTimeoutBoundarySession = 0;
      m_lastRingTimeoutBoundaryGeneration = 0;
      m_expectedImageBlocks = logicalTriggersPerRound / cfg.alinesPerChannelPerBlock;
      m_ringAssembler->configure(enabled, cfg.alinesPerChannelPerBlock,
                                 cfg.sampDepth, cfg.sectorStartDeg, sectorWidth,
                                 step, cfg.alinesPerChannelPerFrame,
                                 cfg.triggerWlOdd, cfg.timeoutResetSec,
                                 cfg.sectorCcw, overlap / cfg.enabledChannelCount);
      m_assemblerMeasurementSession = physicalRound.measurementSession;
      if (m_assemblerMeasurementSession)
          m_ringAssembler->beginMeasurementSession(m_assemblerMeasurementSession); }
    m_ringAssemblerConfigured = true;
    m_roundUi.reset();   // 新组包会话：每轮计数与快照准入空间清零
    m_ringInvalidIdentityReported.store(false, std::memory_order_release);
    m_ringSnapshotAdmissionBlocked.store(false, std::memory_order_release);
    m_ringResetCommandSent.store(false, std::memory_order_release);
    const auto configureEndNs = paimage::SocketReceiver::now();
    recordDiagnosticAction(QStringLiteral("imaging_assembler_initialized"),
        {{"startMonotonicNs", QString::number(configureBeginNs)},
         {"endMonotonicNs", QString::number(configureEndNs)},
         {"durationNs", QString::number(configureEndNs - configureBeginNs)},
         {"enabledChannels", cfg.enabledChannelCount},
         {"channels", ringInputChannels()},
         {"feedMask", m_imagingBypass ? int(m_imagingBypass->snapshot().configuredMask) : -1},
         {"alinesPerChannelPerBlock", cfg.alinesPerChannelPerBlock},
         {"scanOverlapAlines", overlap}, {"skipTriggers", overlap / cfg.enabledChannelCount},
         {"reconTriggers", logicalTriggersPerRound},
         {"configuredLogicalTriggersPerRound", logicalTriggersPerRound + overlap / cfg.enabledChannelCount},
         {"logicalRoundConfigSource", QStringLiteral(
             "RingReconCudaConfig.alinesPerFrame/enabledChannelCount")}});
    logDiagnosticMessage(QString("[环形采集] 组包器已配置: 通道=%1 每块=%2 step=%3°")
               .arg(ChannelNaming::maskNames(ChannelNaming::selectionMask(cfg.enabledChannels)))
               .arg(cfg.alinesPerChannelPerBlock)
               .arg(step, 0, 'f', 4));
}

// =====================================================================
// 电机参数联动（LabVIEW → 本程序）：监视器接线 + 参数消费
// =====================================================================
void MainWindow::startMotorScanLinkage()
{
    // INI 键（MotorScanLinkage group，均带默认值，无需配置即可启用）：
    //   Enabled         默认 true（文件不存在只提示、不报错）
    //   ParamsFile      默认 <exe目录>/motor_scan_params.json
    //   DirectionInverted 默认 false（true = 写入方布尔语义与 逆/顺 相反）
    //   TriggerLatch    默认 true（触发闩锁：收到本轮首个触发后冻结联动参数，
    //                    源空闲超时/未成像时才应用；false = 旧行为，读到变化即应用）
    QSettings s(paimageSettingsPath(), QSettings::IniFormat);
    const auto groups = s.childGroups();
    const bool upgrade = !createdPortableSettings && (groups.contains("Window") || groups.contains("AcquisitionParams") ||
        groups.contains("RingConfigDialog") || groups.contains("MotorScanLinkage"));
    s.beginGroup(QStringLiteral("MotorScanLinkage"));
    MotorScanLinkageMonitor::Settings st;
    st.enabled = s.value(QStringLiteral("Enabled"), true).toBool();
    st.paramsFile = s.value(QStringLiteral("ParamsFile"),
        QCoreApplication::applicationDirPath()
            + QStringLiteral("/motor_scan_params.json")).toString();
    st.directionInverted = s.value(QStringLiteral("DirectionInverted"), false).toBool();
    st.pollMs = s.value(QStringLiteral("PollMs"), 500).toInt();
    st.triggerLatch = s.value(QStringLiteral("TriggerLatch"), true).toBool();
    if (!s.contains("DirControlMode")) {
        bool legacy = upgrade || QFileInfo::exists(st.paramsFile) ||
            QFileInfo::exists(QCoreApplication::applicationDirPath()+"/motor_scan_params.json");
        s.setValue("DirControlMode", !st.enabled ? 3 : legacy ? 2 : 1);
    }
    const int mode = s.value("DirControlMode").toInt();
    m_directionMode = st.enabled && mode >= 1 && mode <= 3 ? mode : 3;
    m_directionInverted = st.directionInverted;
    st.enabled = m_directionMode == 2;
    m_directionStatus = mode < 1 || mode > 3
        ? "DirControlMode 非法，已禁用自动方向输入：" + s.value("DirControlMode").toString()
        : m_directionMode == 1 ? "内置 FPGA：等待有效计划"
        : m_directionMode == 2 ? "电机联动已启用：参数文件 " + st.paramsFile : "手动方向：自动输入已禁用";
    s.endGroup();

    m_motorScanMonitor = new MotorScanLinkageMonitor(st, this);
    connect(m_motorScanMonitor, &MotorScanLinkageMonitor::linkageParamsChanged,
            this, &MainWindow::onMotorScanLinkageParams);
    connect(m_motorScanMonitor, &MotorScanLinkageMonitor::linkageStatusChanged,
            this, [this](const QString &status) {
        logMessage(QStringLiteral("电机联动：%1").arg(status));
        if (m_ringConfigDialog)
            m_ringConfigDialog->setMotorScanLinkageStatus(status);
    });

}

void MainWindow::onMotorScanLinkageParams(const motor_scan_linkage::Params &params)
{
    if (!params.hasDirection) return;
    if (m_cmbImagingMode && m_cmbImagingMode->currentIndex() != 1) {
        m_motorScanMonitor->retryPendingApply(QStringLiteral("等待环形成像模式"));
        return;
    }
    if (m_motorDirectionApplied && params.directionCcw == m_motorDirectionCcw)
        return;

    ensureRingConfigDialog();
    if (!m_measurementConfigFrozen)
        m_ringConfigDialog->setAcquisitionParams(
            m_sampleIntervalNs, ui->edtDataTime->text().toInt());

    const QString direction = motor_scan_linkage::describeDirection(params.directionCcw);
    QJsonObject fields{{QStringLiteral("seq"), static_cast<qint64>(params.seq)},
                       {QStringLiteral("writtenAt"), params.writtenAt},
                       {QStringLiteral("paramsSource"), params.source},
                       {QStringLiteral("direction"), direction}};
    QString applyError;
    if (!m_ringConfigDialog->applyMotorScanDirection(params.directionCcw, &applyError)) {
        m_motorScanMonitor->retryPendingApply(applyError);
        fields[QStringLiteral("rejectReason")] = applyError;
        recordDiagnosticAction(QStringLiteral("motor_linkage_apply_failed"), fields);
        return;
    }
    const int sectorCcw = m_ringConfigDialog->requestedMotorSectorCcw();
    m_ringRoundDirection.request(sectorCcw);
    m_motorDirectionApplied = true;
    m_motorDirectionCcw = params.directionCcw;
    fields[QStringLiteral("sectorStartDeg")] = ring_sector::kNineOClockDeg;
    fields[QStringLiteral("sectorCcw")] = sectorCcw;
    recordDiagnosticAction(QStringLiteral("motor_linkage_applied"), fields);
    logMessage(QStringLiteral("已接收电机方向：%1 起点角=%2° sectorCcw=%3")
                   .arg(direction).arg(ring_sector::kNineOClockDeg).arg(sectorCcw));
}

// =====================================================================
// 电机方向在采集侧锁定，轮次状态在 UI 线程更新。
// =====================================================================
void MainWindow::bindRingRoundDirection(const paimage::RoundIdentity &round)
{
    const auto direction = m_ringRoundDirection.bind(round);
    bool admitted = false;
    bool skipped = false;
    bool redrawRound = false;
    {
        std::lock_guard<std::mutex> lock(m_ringAssemblerMutex);
        if (round.measurementSession == m_ringAdmissionSession && !m_ringReadyFromRound.valid()) {
            if (m_measurementRingImagingAvailable.load() && m_imagingServiceReady.load()) {
                m_ringReadyFromRound = round;
                admitted = std::exchange(m_ringSkippedForReadiness, false);
            } else if (!m_ringSkippedForReadiness) {
                m_ringSkippedForReadiness = true;
                skipped = true;
            }
        }
        if (round.measurementSession == m_ringAdmissionSession &&
            m_ringReadyFromRound.valid() && m_ringReadyFromRound <= round &&
            m_measurementRingImagingAvailable.load() && m_imagingServiceReady.load()) {
            m_roundUi.beginPreviewRound(round);
            redrawRound = true; // A normal count boundary need not have closed a preview gate.
        }
    }
    QMetaObject::invokeMethod(this, [this, round, direction, admitted, skipped, redrawRound] {
        if (skipped && m_imagingEnabled)
            logMessage(QStringLiteral("环形成像尚未就绪，跳过当前物理轮"));
        if (admitted)
            logMessage(QStringLiteral("环形成像从物理轮 %1 开始接收").arg(round.roundGeneration));
        if (admitted || skipped || redrawRound) updateRingImagingStatus();
        if (m_pendingRingDirectionRevision == 0
            || m_pendingRingDirectionRevision != direction.revision) return;
        m_ringDirectionTarget = round;
        updateRingImagingStatus();
    }, Qt::QueuedConnection);
}

void MainWindow::setRingImagingStatusText(const QString& requested)
{
    const auto status=m_skewSession && m_imagingEnabled ?
        QStringLiteral("跨卡失步，成像暂停，本圈未完整") : requested;
    m_lblImagingStatus->setText(status);
    m_lblImagingStatus->setToolTip(status);
    if (m_imagingDisplayWindow && m_imagingController && m_imagingController->isRingMode())
        m_imagingDisplayWindow->setRingStatus(status);
}

void MainWindow::updateRingImagingStatus()
{
    if (!m_lblImagingStatus || !m_imagingEnabled) return;
    if (!m_imagingController || !m_imagingController->isRingMode() || !m_ringAssembler) return;

    const QString amberStyle =
        "color: #FFAA00; background: transparent; padding: 2px 8px;"
        "font-size: 12px;";
    if (!m_imagingServiceReady.load(std::memory_order_acquire)) {
        setRingImagingStatusText(QStringLiteral("环形成像服务准备中…"));
        m_lblImagingStatus->setStyleSheet(amberStyle);
        return;
    }
    if (m_isListening) {
        bool noMeasurement = false;
        {
            std::lock_guard<std::mutex> lock(m_ringAssemblerMutex);
            noMeasurement = m_ringAdmissionSession == 0;
        }
        if (noMeasurement) {
            setRingImagingStatusText(QStringLiteral("成像已就绪，等待测量开始"));
            m_lblImagingStatus->setStyleSheet(amberStyle);
            return;
        }
    }
    const auto ui = m_roundUi.snapshot();
    if (m_pendingRingDirectionRevision != 0 && !ui.hasDirectionWarning(m_ringDirectionTarget)) {
        setRingImagingStatusText(m_ringDirectionTarget.valid()
            ? QStringLiteral("已进入换向轮次，等待重建…")
            : QStringLiteral("换向已下发，等待下一轮采集…"));
        m_lblImagingStatus->setStyleSheet(amberStyle);
        return;
    }
    bool awaitingPhysicalRound = false;
    {
        std::lock_guard<std::mutex> lock(m_ringAssemblerMutex);
        awaitingPhysicalRound = m_ringAdmissionSession && !m_ringReadyFromRound.valid();
    }
    if (awaitingPhysicalRound) {
        setRingImagingStatusText(m_measurementRingImagingAvailable.load()
            ? QStringLiteral("成像已就绪，等待下一轮扫描")
            : QStringLiteral("重建配置不可用"));
        m_lblImagingStatus->setStyleSheet(amberStyle);
        return;
    }

    using State = paimage::RingReconProgressState;
    const auto progress = ui.reconProgress;
    const QString count = progress.valid()
        ? QStringLiteral("%1 / %2 块").arg(progress.accumulated).arg(progress.expected)
        : QString{};
    const auto withCount = [&count](const QString& label) {
        return count.isEmpty() ? label : label + QStringLiteral(" · 已重建 ") + count;
    };
    QString status;
    switch (ui.reconProgressState) {
    case State::Waiting:
        status = ringInputWarning();
        if (status.isEmpty()) status = QStringLiteral("成像已就绪，等待重建进度…");
        break;
    case State::Accumulating:
        status = QStringLiteral("本轮已重建 ") + count;
        break;
    case State::Draining:
        status = count.isEmpty() ? QStringLiteral("本轮成像输入已达上限，等待重建进度…")
                                 : withCount(QStringLiteral("本轮成像输入已达上限"));
        break;
    case State::Complete:
        status = QStringLiteral("本轮重建完成 · ") + count;
        break;
    case State::Incomplete:
        status = QStringLiteral("本轮重建不完整 · ") + count;
        break;
    case State::Unconfirmed:
        status = withCount(QStringLiteral("本轮重建未确认完成"));
        break;
    }
    if (progress.orderFault)
        status = withCount(QStringLiteral("本轮重建暂停：触发顺序异常"));
    else if (progress.anchorMissing)
        status = withCount(QStringLiteral("本轮重建受限：缺少控制触发记录"));
    else if (progress.prefixTriggers && ui.reconProgressState != State::Unconfirmed)
        status = withCount(QStringLiteral("环形成像校时中"));
    if (progress.calibrationFallback)
        status += QStringLiteral(" · 标定文件未应用");
    if (m_ringConfigDialog && m_ringConfigDialog->hasPendingMeasurementConfig())
        status += QStringLiteral(" · 新成像配置未生效，当前单圈 %1，重叠 %2 A-line")
                      .arg(m_imagingController->ringConfig().alinesPerFrame)
                      .arg(m_imagingController->ringScanOverlapAlines());
    setRingImagingStatusText(status);
    m_lblImagingStatus->setStyleSheet(amberStyle);
}

void MainWindow::reportRingPng(const paimage::RoundIdentity& round,
                               const paimage::TimeoutPresentation::Target& target, quint64 submitIndex,
                               const QString& status, const QString& retained, RingPngKind kind,
                               const ring_png::Paths& paths)
{
    const bool saved = status == QStringLiteral("saved");
    QJsonObject fields{{"measurementSession", QString::number(round.measurementSession)},
        {"roundGeneration", QString::number(round.roundGeneration)}, {"requestId", QString::number(target.requestId)},
        {"submitIndex", QString::number(submitIndex)}, {"directory", target.directory}, {"result", status}};
    fields.insert(QStringLiteral("source"), QStringLiteral("ui"));
    if (!target.listenId.isEmpty()) fields.insert(QStringLiteral("listenId"), target.listenId);
    if (!retained.isEmpty()) fields.insert(QStringLiteral("retainedFile"), retained);
    if (!paths[0].isEmpty()) fields.insert(QStringLiteral("path532nm"), paths[0]);
    if (!paths[1].isEmpty()) fields.insert(QStringLiteral("path1064nm"), paths[1]);
    const bool timeout = kind == RingPngKind::Timeout;
    const auto event = timeout
        ? (saved ? QStringLiteral("ring_timeout_png_saved") : QStringLiteral("ring_timeout_png_write_failed"))
        : (saved ? QStringLiteral("ring_final_png_saved") : QStringLiteral("ring_final_png_write_failed"));
    if (auto* recorder = DiagnosticRecorder::instance()) {
        recorder->recordEvent(QStringLiteral("ui.action"), event,
            saved ? DiagnosticRecorder::Severity::Info : DiagnosticRecorder::Severity::Warning, fields);
    }
    if (!saved) {
        const auto label = timeout ? QStringLiteral("环形超时截图未交付") : QStringLiteral("环形终帧未交付");
        QMetaObject::invokeMethod(this, [this, round, status, label] {
            logMessage(QStringLiteral("%1 · 会话 %2 轮次 %3 · %4")
                .arg(label).arg(round.measurementSession).arg(round.roundGeneration).arg(ringTerminalFailureDetail(status)));
        }, Qt::QueuedConnection);
    }
}

void MainWindow::bindTerminalPngLocked(paimage::RoundIdentity round, paimage::TimeoutPresentation::Target target)
{
    if (!round.valid() || !(m_lastPngBinding < round) || !m_imagingServiceReady.load() ||
        !m_measurementRingImagingAvailable.load() ||
        (m_ringAdmissionSession && (round.measurementSession != m_ringAdmissionSession ||
           !m_ringReadyFromRound.valid() || round < m_ringReadyFromRound))) return;
    m_lastPngBinding = round;
    constexpr qint64 kTerminalWaitNs = 30'000'000'000LL;
    const auto revision = m_ringInputRevision;
    const auto binding = m_ringRoundDirection.find(round);
    QMetaObject::invokeMethod(this,[this,round,target,revision,binding] {
        recordDiagnosticAction(QStringLiteral("ring_image_intent"), {
            {"measurementSession",QString::number(round.measurementSession)},
            {"roundGeneration",QString::number(round.roundGeneration)},
            {"revision",QString::number(revision)},{"requestId",QString::number(target.requestId)},
            {"skipTriggers",binding ? int(binding->window.skipTriggers) : -1},
            {"reconTriggers",binding ? int(binding->window.reconTriggers) : -1},
            {"listenId",target.listenId},{"directory",target.directory},
            {"result",target ? "bound" : "not_saving"}});
    }, Qt::QueuedConnection);
    if (!target) return;
    m_terminalPngTargets.try_emplace(round, PendingTerminalPng{
        std::move(target), paimage::SocketReceiver::now()+kTerminalWaitNs, revision});
    if (m_terminalPngTargets.size() > paimage::RingRoundPresentationState::kMaxRememberedTransitions) {
        auto dropped=m_terminalPngTargets.extract(m_terminalPngTargets.begin());
        m_timeoutPngFallback.take(dropped.key());
        QMetaObject::invokeMethod(this,[this,id=dropped.key(),intent=dropped.mapped().target] {
            reportRingPng(id,intent,0,QStringLiteral("intent_capacity"));
        }, Qt::QueuedConnection);
    }
}

bool MainWindow::rejectTerminalPng(paimage::RoundIdentity round, quint64 submitIndex, const QString& reason)
{
    paimage::TimeoutPresentation::Target target;
    paimage::TimeoutPresentation::Job preview;
    {
        const std::lock_guard<std::mutex> lock(m_ringAssemblerMutex);
        auto it = m_terminalPngTargets.find(round);
        if (it == m_terminalPngTargets.end() ||
            (submitIndex && it->second.submitIndex && it->second.submitIndex != submitIndex)) return false;
        if (it->second.terminalFailed) return true;
        target = it->second.target;
        preview = m_timeoutPngFallback.take(round);
        if (preview || m_lastPngBinding != round || m_ringAdmissionSession != round.measurementSession ||
            (m_lastRingTimeoutBoundarySession==round.measurementSession &&
             m_lastRingTimeoutBoundaryGeneration>round.roundGeneration)) {
            m_terminalPngTargets.erase(it);
        } else {
            it->second.terminalFailed = true; // Later true Timeout can use this same intent once.
        }
    }
    reportRingPng(round, target, submitIndex, reason);
    if (preview && !m_closing) queueTimeoutPng(round, std::move(preview));
    return true;
}

void MainWindow::settlePendingTerminalPngs(const QString& cancellation)
{
    std::vector<std::pair<paimage::RoundIdentity, PendingTerminalPng>> settled;
    paimage::TimeoutPresentation::DeferredPreview::Entry preview;
    const auto now = paimage::SocketReceiver::now();
    {
        const std::lock_guard<std::mutex> lock(m_ringAssemblerMutex);
        for (auto it = m_terminalPngTargets.begin(); it != m_terminalPngTargets.end();) {
            if (!cancellation.isEmpty() || now >= it->second.expiryNs) {
                if (auto captured=m_timeoutPngFallback.take(it->first); captured)
                    preview={it->first,std::move(captured)};
                settled.emplace_back(it->first, std::move(it->second));
                it = m_terminalPngTargets.erase(it);
            } else {
                ++it;
            }
        }
    }
    const auto reason = cancellation.isEmpty() ? QStringLiteral("terminal_timeout") : cancellation;
    for (auto& terminal : settled) {
        if (!terminal.second.terminalFailed)
            reportRingPng(terminal.first, terminal.second.target, terminal.second.submitIndex, reason);
    }
    if (preview.second && !m_closing)
        queueTimeoutPng(preview.first,std::move(preview.second));
}

void MainWindow::queueTerminalPng(const paimage::RoundIdentity& round,
                                  const paimage::TimeoutPresentation::Target& target,
                                  quint64 submitIndex, int sequence, std::size_t frameBytes,
                                  PngRender render)
{
    const auto tag = QStringLiteral("_session%1_round%2_frame%3")
        .arg(round.measurementSession).arg(round.roundGeneration).arg(sequence);
    queueRingPng(std::make_shared<RingPngTask>(round, target, submitIndex, RingPngKind::Terminal, frameBytes),
                 tag, std::move(render));
}

void MainWindow::queueTimeoutPng(paimage::RoundIdentity round, paimage::TimeoutPresentation::Job job)
{
    if (!job) return;
    const auto bytes = job.capture.frameBytes;
    if (bytes == 0 || bytes != paimage::TimeoutPresentation::Capture::checkedFrameBytes(
            job.capture.nx, bytes / sizeof(float))) {
        reportRingPng(round, job.target, 0, QStringLiteral("invalid_capture_layout"), {}, RingPngKind::Timeout);
        return;
    }
    queueRingPng(std::make_shared<RingPngTask>(round, job.target, 0, RingPngKind::Timeout, bytes),
                 std::move(job.capture.tag), std::move(job.capture.render));
}

void MainWindow::queueRingPng(std::shared_ptr<RingPngTask> task, QString tag, PngRender render)
{
    constexpr unsigned kTerminalLimit = 2;
    constexpr std::size_t kTerminalBytes = 256u * 1024u * 1024u;
    const bool timeout = task->kind == RingPngKind::Timeout;
    QString rejection;
    quint64 id = 0;
    {
        const std::lock_guard<std::mutex> lock(m_pngMutex);
        if (m_pngAdmissionClosed) {
            rejection = QStringLiteral("application_closed");
        } else if (timeout ? m_timeoutPngBusy :
                   m_terminalPngJobs >= kTerminalLimit ||
                   task->bytes > kTerminalBytes - m_terminalPngBytes ||
                   ring_png::kPairBytes > kTerminalBytes - m_terminalPngBytes - task->bytes) {
            rejection = QStringLiteral("png_queue_full");
        } else {
            id = ++m_nextPngId;
            m_pngTasks.emplace(id, task);
            if (timeout) m_timeoutPngBusy = true;
            else {
                ++m_terminalPngJobs;
                m_terminalPngBytes += task->bytes + ring_png::kPairBytes;
            }
            auto& pool = timeout ? m_timeoutPngPool : m_terminalRenderPool;
            try {
                pool.start([this, id, task, tag = std::move(tag), render = std::move(render)]() mutable {
                    ring_png::Pair images;
                    QString status;
                    if (!task->cancel.load(std::memory_order_relaxed)) {
                        try { images = render(&task->cancel); }
                        catch (...) { status = QStringLiteral("render_exception"); }
                    }
                    render = {}; // Release the captured float pair before staging or writing.
                    if (task->cancel.load(std::memory_order_relaxed)) return;
                    QMetaObject::invokeMethod(m_pngControl, [this, id, task, tag, status, images = std::move(images)]() mutable {
                        if (task->cancel.load(std::memory_order_relaxed)) return;
                        if (!status.isEmpty()) {
                            finishRingPng(id, {status, {}});
                            return;
                        }
                        auto* writer = task->kind == RingPngKind::Timeout ? m_timeoutPngWriter : m_terminalPngWriter;
                        writer->enqueue(id, std::move(images), ring_png::targetPaths(task->target.directory,
                                                                                  task->target.suffix, tag));
                    }, Qt::QueuedConnection);
                });
            } catch (...) {
                rejection = QStringLiteral("render_admission_failed");
            }
        }
    }
    if (rejection.isEmpty()) return;
    if (id) finishRingPng(id, {rejection, {}});
    else reportRingPng(task->round, task->target, task->submitIndex, rejection, {}, task->kind);
}

void MainWindow::finishRingPng(quint64 id, const ring_png::Result& result)
{
    decltype(m_pngTasks)::node_type job;
    {
        const std::lock_guard<std::mutex> lock(m_pngMutex);
        job = m_pngTasks.extract(id);
        if (job.empty()) return;
        const auto& task = *job.mapped();
        if (task.kind == RingPngKind::Timeout) m_timeoutPngBusy = false;
        else {
            --m_terminalPngJobs;
            m_terminalPngBytes -= task.bytes + ring_png::kPairBytes;
        }
    }
    const auto& task = *job.mapped();
    reportRingPng(task.round, task.target, task.submitIndex, result.status, result.retainedFile, task.kind, result.paths);
    QMetaObject::invokeMethod(this, &MainWindow::finishWindowClose, Qt::QueuedConnection);
}

void MainWindow::closePngDelivery()
{
    std::vector<quint64> ids;
    {
        const std::lock_guard<std::mutex> lock(m_pngMutex);
        if (m_pngAdmissionClosed) return;
        m_pngAdmissionClosed = true;
        for (const auto& [id, task] : m_pngTasks) {
            task->cancel.store(true, std::memory_order_relaxed);
            ids.push_back(id);
        }
    }
    m_timeoutPngPool.clear();
    m_terminalRenderPool.clear();
    // Writers drain a ready receipt before classifying work that has already
    // crossed the process boundary. Only work owned by this host is left below.
    m_timeoutPngWriter->shutdown();
    m_terminalPngWriter->shutdown();
    for (const auto id : ids) finishRingPng(id, {QStringLiteral("application_closed"), {}});
    QMetaObject::invokeMethod(this, [this] {
        m_pngCloseComplete = true;
        settlePendingTerminalPngs(QStringLiteral("application_closed"));
        finishWindowClose();
    }, Qt::QueuedConnection);
}

void MainWindow::prepareRingMeasurement(quint64 session)
{
    ++m_videoEpoch;
    m_videoPartial={}; m_videoWaitThrough={}; m_videoMissed={};
    if (m_ringVideoRecorder) m_ringVideoRecorder->beginMeasurement(session);
    if (!m_firstRingMeasurementSession) m_firstRingMeasurementSession = session;
    if (m_imagingBypass) m_imagingBypass->beginSession(session);
    {
        std::lock_guard<std::mutex> lock(m_ringAssemblerMutex);
        m_ringAdmissionSession = session;
        m_ringReadyFromRound = {};
        m_ringSkippedForReadiness = false;
        m_ringPresentation.reset();
        m_roundUi.reset();
        // The imaging worker resets lazily before its first admitted frame.
        // Raw START has no image-size allocation or GPU work here.
    }
    m_ringInvalidIdentityReported.store(false, std::memory_order_release);
    if (!m_closing) updateRingImagingStatus();
}

void MainWindow::syncTimeoutPngSettings()
{
    m_timeoutPresentation.configure(m_reconSaveEnabled, m_reconSaveDir, m_reconSaveSuffix);
}

void MainWindow::submitRingVideoFrame(paimage::RoundIdentity round, const QImage& image532,
                                      const QImage& image1064, bool roundComplete)
{
    if (!m_ringVideoConfig.enabled || m_closing || !m_isMeasuring || !m_netController ||
        !m_netController->isSaving() || !m_chkRealtimeImaging->isChecked() ||
        (!m_autoSaveEnabled && !m_reconSaveEnabled)) return;

    {
        std::lock_guard<std::mutex> lock(m_ringAssemblerMutex);
        if (round.measurementSession!=m_ringAdmissionSession || round<=m_videoWaitThrough) return;
    }
    const auto missed=[&] {
        if (m_ringVideoRecorder) m_ringVideoRecorder->missFrame(round,roundComplete);
        m_videoMissed=round;
    };
    QString directory;
    if (m_autoSaveEnabled) {
        if (!m_netController->autoSaveEnabled()) { missed(); return; }
        const auto request = m_netController->autoSaveRequestId();
        if (m_ringVideoDirectoryRound == round && m_ringVideoDirectoryRequest == request) {
            directory = m_ringVideoDirectory;
        } else {
            const auto bound = m_netController->lookupAutoSaveRoundDirectory(
                round.measurementSession, round.roundGeneration);
            if (bound.isEmpty()) { missed(); return; }
            directory = QDir(bound).filePath(QStringLiteral("recon_png"));
            m_ringVideoDirectoryRound = round;
            m_ringVideoDirectoryRequest = request;
            m_ringVideoDirectory = directory;
        }
    } else {
        directory = m_reconSaveDir;
    }
    if (directory.isEmpty()) { missed(); return; }

    try {
        if (!m_ringVideoRecorder) {
            m_ringVideoRecorder = std::make_unique<RingVideoRecorder>([this](RingVideoRecorder::Result result) {
                QMetaObject::invokeMethod(this, [this, result = std::move(result)] {
                    const auto& a = result.tracks[0];
                    const auto& b = result.tracks[1];
                    const bool saved = result.saved();
                    const bool pair = result.publishedPair();
                    const auto outcome=saved ? QStringLiteral("录像保存完成") :
                        pair ? QStringLiteral("部分录像，双轨已封装") : QStringLiteral("双轨未全部成功");
                    logMessage(QStringLiteral("视频 #%1 · 会话 %2 轮 %3：%4；%5；输入 %6 ms，双轨 %7 / %8 ms，终帧 %9")
                        .arg(result.instance).arg(result.round.measurementSession).arg(result.round.roundGeneration)
                        .arg(outcome,result.reason).arg(result.wallDurationMs).arg(a.duration100ns/10000)
                        .arg(b.duration100ns/10000).arg(result.terminal ? "有" : "无"));
                    updateVideoStatus();
                    if (auto* recorder = DiagnosticRecorder::instance()) {
                        recorder->recordEvent(QStringLiteral("ui.action"),
                            saved ? QStringLiteral("ring_video_saved") :
                                pair ? QStringLiteral("ring_video_partial") : QStringLiteral("ring_video_failed"),
                            saved && !result.droppedInputFrames ? DiagnosticRecorder::Severity::Info :
                                DiagnosticRecorder::Severity::Warning,
                            {{"source", "ui"},
                             {"measurementSession", QString::number(result.round.measurementSession)},
                             {"roundGeneration", QString::number(result.round.roundGeneration)},
                             {"directory", result.directory}, {"resolution", result.config.resolution},
                             {"fps", result.config.fps}, {"wallDurationMs", result.wallDurationMs},
                             {"inputFrames", result.inputFrames}, {"overwrittenInputFrames", result.overwrittenInputFrames},
                             {"videoQueueLoss", result.droppedInputFrames > 0},
                             {"droppedInputFrames", result.droppedInputFrames}, {"catchUpLimits", result.catchUpLimits},
                             {"wallClockResets", result.wallClockResets}, {"reason", result.reason},
                             {"result",saved ? "saved" : pair ? "partial" : "failed"},
                             {"instance",QString::number(result.instance)},{"terminal",result.terminal},
                             {"partialStart",result.partialStart},{"timelineComplete",result.timelineComplete},{"unconfirmed",result.unconfirmed},
                             {"firstInputNs",QString::number(result.firstInputNs)},
                             {"lastInputNs",QString::number(result.lastInputNs)},
                             {"cutoffNs",QString::number(result.cutoffNs)},{"cutoffReason",result.cutoffReason},
                             {"firstWrite532Ns",QString::number(a.firstWriteNs)},
                             {"firstWrite1064Ns",QString::number(b.firstWriteNs)},
                             {"firstPts532_100ns",a.firstPts100ns},{"firstPts1064_100ns",b.firstPts100ns},
                             {"lastPts532_100ns",a.lastPts100ns},{"lastPts1064_100ns",b.lastPts100ns},
                             {"duration532_100ns",a.duration100ns},{"duration1064_100ns",b.duration100ns},
                             {"finalized532",a.finalized},{"finalized1064",b.finalized},
                             {"published532",a.published},{"published1064",b.published},
                             {"retained532",a.retainedTemp},{"retained1064",b.retainedTemp},
                             {"path532nm", a.path}, {"path1064nm", b.path}, {"frames532nm", a.frames},
                             {"frames1064nm", b.frames}, {"error532nm", a.error}, {"error1064nm", b.error}});
                    }
                    if (!pair)
                        logMessage(QStringLiteral("实时成像视频保存失败 · 会话 %1 轮次 %2 · %3")
                            .arg(result.round.measurementSession).arg(result.round.roundGeneration)
                            .arg(a.error.isEmpty() ? b.error : a.error));
                }, Qt::QueuedConnection);
            });
            m_ringVideoRecorder->setConfig(m_ringVideoConfig);
            m_ringVideoRecorder->beginMeasurement(round.measurementSession);
            if (auto edges=std::atomic_load(&m_videoEdges)) edges->attach(m_ringVideoRecorder->boundarySink());
        }
        if (!m_ringVideoRecorder->submitFrame(round,directory,m_reconSaveSuffix,image532,image1064,
                                              roundComplete,m_videoPartial==round || m_videoMissed==round))
            m_videoWaitThrough=std::max(m_videoWaitThrough,round);
        updateVideoStatus();
    } catch (...) {
        recordDiagnosticAction(QStringLiteral("ring_video_failed"),
                               {{QStringLiteral("result"), QStringLiteral("submit_video_exception")}});
        logMessage(QStringLiteral("实时成像视频无法接收图像"));
    }
}

void MainWindow::suspendRingVideoInput()
{
    ++m_videoEpoch;
    if (!m_ringVideoRecorder) return;
    paimage::RoundIdentity through;
    if (m_isMeasuring && m_netController) {
        const auto s = m_netController->physicalRoundSnapshot();
        if (s.currentPhysicalDistinctCount)
            through = {s.measurementSession, s.roundGeneration};
        else if (s.roundGeneration)
            through = {s.measurementSession, s.roundGeneration - 1};
    }
    if (through.valid()) {
        m_ringVideoRecorder->suspendImaging(through);
        m_videoWaitThrough = through;
    }
    m_ringVideoDirectory.clear();
    m_ringVideoDirectoryRound = {};
    m_ringVideoDirectoryRequest = 0;
    updateVideoStatus();
}

void MainWindow::finalizeRingVideo(const QString& reason)
{
    ++m_videoEpoch;
    if (!m_ringVideoConfig.enabled || !m_ringVideoRecorder) return;
    m_ringVideoRecorder->finalizeActive(reason);
    if (m_isMeasuring && m_netController) {
        const auto s=m_netController->physicalRoundSnapshot();
        if (s.currentPhysicalDistinctCount)
            m_videoWaitThrough={s.measurementSession,s.roundGeneration};
    }
    updateVideoStatus();
    m_ringVideoDirectory.clear();
    m_ringVideoDirectoryRound = {};
    m_ringVideoDirectoryRequest = 0;
}

void MainWindow::markVideoCutIn()
{
    ++m_videoEpoch;
    if (!m_netController || !m_isMeasuring) return;
    const auto s=m_netController->physicalRoundSnapshot();
    if (s.currentPhysicalDistinctCount) m_videoPartial={s.measurementSession,s.roundGeneration};
}

void MainWindow::updateVideoStatus()
{
    if (!m_videoStatus) return;
    m_videoStatus->setVisible(m_ringVideoConfig.enabled);
    if (!m_ringVideoConfig.enabled) return;
    auto status=m_ringVideoRecorder ? m_ringVideoRecorder->status() :
        QStringLiteral("录像：等待保存、成像和有效输入");
    if (m_isMeasuring && m_videoWaitThrough.valid() && m_netController) {
        const auto s=m_netController->physicalRoundSnapshot();
        if (m_videoWaitThrough==paimage::RoundIdentity{s.measurementSession,s.roundGeneration})
            status=QStringLiteral("本轮录像已结束，等待下一轮");
    }
    m_videoStatus->setText(status);
}

void MainWindow::showParameterEditor(QDialog *dialog)
{
    m_editor = dialog;
    refreshRealtimeToggleAccess();
    syncImagingConfigAccess();
    dialog->installEventFilter(this);
    dialog->setWindowModality(Qt::NonModal);
    dialog->show();
}

bool MainWindow::eventFilter(QObject *obj, QEvent *event)
{
    if (obj == m_editor && event->type() == QEvent::Hide &&
        !event->spontaneous() && m_editor->isHidden()) {
        m_editor = nullptr;
        QTimer::singleShot(0,this,&MainWindow::applyPendingGeometry);
        refreshRealtimeToggleAccess();
        syncImagingConfigAccess();
    }
    return QMainWindow::eventFilter(obj,event);
}

bool MainWindow::nativeEvent(const QByteArray &type, void *message, qintptr *result)
{
    auto msg = static_cast<MSG*>(message);
    if (m_fpga && msg && msg->message == WM_DEVICECHANGE)
        m_fpga->deviceChanged();
    return QMainWindow::nativeEvent(type,message,result);
}

void MainWindow::syncFpgaSidePanelTogglePlacement()
{
    const bool groups = m_numGroups > 1;
    const bool top = groups || m_isTileView;
    ui->groupTabBarContainer->setVisible(top);
    m_groupTabBar->setVisible(groups);
    if (top) {
        ui->tabWidget->setCornerWidget(nullptr,Qt::TopRightCorner);
        ui->groupTabBarLayout->addWidget(m_sideToggle,1,Qt::AlignRight);
    } else {
        ui->groupTabBarLayout->removeWidget(m_sideToggle);
        ui->tabWidget->setCornerWidget(m_sideToggle,Qt::TopRightCorner);
    }
    m_sideToggle->show();
}

void MainWindow::submitDirection(bool motor, bool clockwise, bool starting)
{
    if (m_directionMode != 1) return;
    ensureRingConfigDialog();
    auto &dialog = *m_ringConfigDialog;
    if (starting) {
        m_previousPending = m_pendingGeometry;
        const bool linked = dialog.motorLinked();
        m_rollbackGeometry = Geometry{1,linked,dialog.requestedMotorSectorCcw(),
                                      linked ? 180.0 : dialog.acceptedManualOrigin()};
    }
    const int direction = motor ? int(clockwise != m_directionInverted) : 1;
    m_pendingGeometry = Geometry{1,motor,direction,motor ? 180.0 : dialog.acceptedManualOrigin()};
    applyPendingGeometry();
}

void MainWindow::applyPendingGeometry()
{
    if (!m_pendingGeometry || !m_ringConfigDialog || m_ringConfigDialog->isVisible()) return;
    auto &[mode,linked,direction,origin] = *m_pendingGeometry;
    if (!linked) origin = m_ringConfigDialog->acceptedManualOrigin();
    if (m_imagingController->hasActiveService() && m_imagingController->ringConfig().sectorStartDeg != origin) {
        m_directionStatus = "方向/起点变更待下次成像准备生效";
        statusBar()->showMessage(m_directionStatus);
        m_ringConfigDialog->setMotorScanLinkageStatus(m_directionStatus);
        return;
    }
    if (m_geometry != m_pendingGeometry || m_ringConfigDialog->motorLinked() != linked) {
        m_ringConfigDialog->setPlanGeometry(linked,direction);
        m_ringRoundDirection.request(direction);
        m_geometry = m_pendingGeometry;
    }
    m_directionStatus = QString("计划方向：%1，起点 %2°").arg(direction ? "顺时针" : "逆时针").arg(origin);
    m_ringConfigDialog->setMotorScanLinkageStatus(m_directionStatus);
    statusBar()->showMessage(m_directionStatus,5000);
    m_pendingGeometry.reset();
}

void MainWindow::resolveStart()
{
    if (m_rollbackGeometry) {
        const auto s = m_fpga->bridge.controller.snapshot();
        if (s.hasPlanSummary) m_rollbackGeometry.reset();
        else if (s.state != paf8::ControllerState::Starting) {
            m_pendingGeometry = m_previousPending ? m_previousPending : m_rollbackGeometry;
            m_rollbackGeometry.reset();
        }
    }
    if (m_pendingGeometry && (!m_imagingController->hasActiveService() ||
        m_imagingController->ringConfig().sectorStartDeg == std::get<3>(*m_pendingGeometry)))
        applyPendingGeometry();
}

std::pair<quint64,quint64> MainWindow::acquisitionSample() const
{
#ifdef MAINWINDOW_START_TEST_SEAM
    if (testSample) return *testSample;
#endif
    if (!m_isMeasuring || !m_netController) return {};
    const auto sample = m_netController->physicalRoundSnapshot();
    return {sample.measurementSession,sample.physicalDistinctObserved};
}

void MainWindow::updateWarmup(const paf8::ControllerSnapshot &s)
{
    const double remaining = double(s.warmupBoundaryTicks)/paf8::kClockHz -
        std::chrono::duration<double>(std::chrono::steady_clock::now()-s.runOrigin).count();
    if (s.state != paf8::ControllerState::Running || s.takeover ||
        !s.warmupBoundaryTicks || remaining <= 0) {
        m_lblFpgaWarmupStatus->hide();
        m_warmupThrottle.invalidate();
    } else if (!m_warmupThrottle.isValid() || m_warmupThrottle.elapsed() >= 100) {
        m_warmupThrottle.restart();
        m_lblFpgaWarmupStatus->setText(QString("激光预热中，剩余 %1 s").arg(remaining,0,'f',1));
        m_lblFpgaWarmupStatus->show();
    }
}

QJsonObject MainWindow::fpgaDiagnostic() const
{
    const auto s = m_fpga->bridge.controller.snapshot();
    const auto session = acquisitionSample().first;
    if (session && session == m_fpgaRun.observation.session && !s.takeover &&
        m_fpgaRun.generation == s.connectionGen && s.activeRunId == m_fpgaRun.id)
        return m_fpgaRun.details();
    if (s.state == paf8::ControllerState::ConnectedIdle && s.verified)
        return {{"state","ConnectedIdle"},{"port",QString::fromStdString(s.port)},
                {"firmware",QString("6.%1").arg(s.firmwareMinor)}};
    return {};
}

void MainWindow::finishObservation(bool final)
{
    auto &o = m_fpgaRun.observation;
    if (!o.session || o.sealed) return;
    o.sealed = true;
    if (!m_observationTooltip.isEmpty()) {
        for (auto *label : m_lblStats)
            if (label && label->toolTip().endsWith(m_observationTooltip))
                label->setToolTip(label->toolTip().chopped(m_observationTooltip.size()));
        m_observationTooltip.clear();
    }
    const auto text = o.describe(final);
    if (text.isEmpty()) return;
    m_fpga->observation->setText(text);
    logMessage(text);
    m_fpga->log->appendPlainText(text);
    recordDiagnosticAction("observation_end",{{"fpga",m_fpgaRun.details()},{"summary",text}});
}

void MainWindow::logAutoReturn(QString message)
{
    m_fpga->record("自动复位" + message);
    recordDiagnosticAction("auto_return", {{"message",message},{"runId",qint64(m_autoReturn.run)},
        {"connection",QString::number(m_autoReturn.connection)},
        {"session",QString::number(m_autoReturn.round.measurementSession)},
        {"round",QString::number(m_autoReturn.round.roundGeneration)}});
}

void MainWindow::cancelAutoReturn(QString reason)
{
    ++m_returnEpoch;
    if (m_autoReturn.run) logAutoReturn("取消：" + reason);
    m_autoReturn = {}; // Only a new local submission may arm another run.
    m_fpga->cancelPendingStop = false;
}

void MainWindow::queueAutoReturnEvent(NetworkController *source, const paimage::PhysicalRoundEvent &event)
{
    using Kind = paimage::PhysicalRoundEvent::Kind;
    const auto kind = event.kind;
    if (kind != Kind::RoundStarted && (!event.roundGeneration ||
        (kind != Kind::CountBoundary && kind != Kind::TimeoutBoundary))) return;
    const auto epoch = m_returnEpoch.load();
    const auto toggle = m_toggleEpoch.load();
    const auto at = std::chrono::steady_clock::now();
    const paimage::RoundIdentity round{event.measurementSession,
        event.roundGeneration - (kind == Kind::RoundStarted ? 0 : 1)};
    // Capture eligibility at the physical start. A queued start may be handled after DONE.
    if (kind == Kind::RoundStarted) {
        const auto s = m_fpga->bridge.controller.snapshot();
        if (s.returning || s.takeover || !s.startSentAt.time_since_epoch().count() || s.runOrigin > at ||
            (s.state != paf8::ControllerState::Running && s.state != paf8::ControllerState::Starting)) return;
    }
    QMetaObject::invokeMethod(this,[this,source = QPointer<NetworkController>(source),kind,epoch,toggle,round,at] {
        auto &a = m_autoReturn;
        if (epoch != m_returnEpoch || !a.run || a.reverseRun) return;
        if (!source || source.data() != m_netController || !round.valid() ||
            acquisitionSample().first != round.measurementSession) {
            logAutoReturn("跳过：来源或测量会话不匹配");
            return;
        }
        const auto s = m_fpga->bridge.controller.snapshot();
        if (a.pending) {
            if (kind != Kind::RoundStarted) logAutoReturn("跳过：本次运行已登记边界");
            return;
        }
        if (s.connectionGen != a.connection || s.activeRunId != a.run || s.takeover || s.returning ||
            s.opGen != a.operation) return cancelAutoReturn("普通运行身份已改变");
        if (kind == Kind::RoundStarted) {
            a.round = round;
            return;
        }
        if (round != a.round) {
            logAutoReturn("跳过：圈归属不匹配");
            return;
        }
        if (toggle != m_toggleEpoch || !m_fpga->autoReturn_->isChecked()) {
            logAutoReturn("跳过：开关关闭或事件已失效");
            a.round = {};
            return;
        }
        a.pending = true;
        a.countBoundary = kind == Kind::CountBoundary;
        a.boundaryAt = at;
        pollFpga();
    }, Qt::QueuedConnection);
}

void MainWindow::advanceAutoReturn(const paf8::ControllerSnapshot &s, quint64 session)
{
    using State = paf8::ControllerState;
    auto &a = m_autoReturn;
    if (!a.run) return;
    const bool ack = s.hasPlanSummary && s.startAckAt.time_since_epoch().count();
    if (a.reverseRun) {
        if (s.returning && s.activeRunId == a.reverseRun && s.connectionGen == a.connection && ack)
            logAutoReturn("已启动：反向 START ACK，runId=" + QString::number(a.reverseRun));
        else if (s.state == State::Starting) return;
        else logAutoReturn("预检或启动失败：" + QString::fromStdString(s.message));
        a = {};
        return;
    }
    if (s.takeover || s.returning || s.activeRunId != a.run || s.connectionGen != a.connection ||
        s.state == State::Uncertain || !s.verified || (a.round.valid() && a.round.measurementSession != session))
        return cancelAutoReturn("运行或测量归属已失效");
    if (s.opGen != (a.stopOperation ? a.stopOperation : a.operation))
        return cancelAutoReturn("保护停机或其他操作");
    if (s.state == State::Starting) return;
    if (!ack) return cancelAutoReturn("启动未确认");
    if (!a.pending || !m_fpga->autoReturn_->isChecked()) return;
    const bool valid = s.report && !s.stale && s.report->runId == a.run && !s.report->fault;
    auto &controller = m_fpga->bridge.controller;
    if (s.state == State::Running && !a.stopOperation) {
        if (a.finite) {
            if (!a.countBoundary) return; // Timeout never truncates a finite acquisition.
            if (!valid || s.statusRequestedAt < a.boundaryAt || s.report->state != 2 ||
                s.report->counts[7] >= a.plannedDaq) return;
        }
        if (controller.stopRun(paf8::StopIntent::KeepConnected, {}, a.operation)) {
            a.stopOperation = a.operation + 1;
            m_fpga->cancelPendingStop = true;
            logAutoReturn("等待 STOP 确认，点击停止运行可取消复位");
            m_fpga->refresh();
        }
        return;
    }
    if (s.state != State::ConnectedIdle || !m_fpgaRun.ended) return;
    m_fpga->cancelPendingStop = false;
    if (!valid || !s.report->quiescent || s.report->state != (a.stopOperation ? 0 : 3) ||
        !s.returnHasDaq || !s.remaining)
        return cancelAutoReturn("终值不可信或实发 STEP 为零");
    if (!controller.returnMotor()) return cancelAutoReturn("复位提交失败");
    a.reverseRun = controller.snapshot().activeRunId;
    logAutoReturn(QString("已提交：%1，%2，目标 %3 STEP")
        .arg(a.countBoundary ? "计数边界" : "超时边界",s.returnClockwise ? "顺时针" : "逆时针")
        .arg(s.remaining));
    m_fpga->refresh();
}

void MainWindow::pollFpga()
{
    using State = paf8::ControllerState;
    auto &run = m_fpgaRun;
    auto &o = run.observation;
    const auto s = m_fpga->bridge.controller.snapshot();
    resolveStart();
    updateWarmup(s);
    const bool same = run.id && !s.takeover && s.activeRunId == run.id && run.generation == s.connectionGen;
    const bool released = run.id && s.activeRunId == run.id && s.state == State::Disconnected &&
                          s.connectionGen == run.generation+1;
    const auto [session,physical] = acquisitionSample();
    if (o.session && session != o.session) finishObservation(false);
    if (!run.ended && run.id) {
        if (!run.confirmed && (same || released) && s.hasPlanSummary && s.startAckAt.time_since_epoch().count()) {
            run.confirmed = true;
            recordDiagnosticAction("start_confirmed",{{"fpga",run.details()}});
        }
        const bool terminal = !same || s.state == State::ConnectedIdle || s.state == State::Uncertain;
        if (same && session && session != o.session && !terminal) {
            o.begin(run.sequence,run.generation,run.id,session,physical,false);
            // Exclude the report which predates a late acquisition start.
            o.received = s.receivedAt;
        }
        const bool matching = s.report && s.report->runId == run.id && !s.report->fault;
        const bool done = matching && s.report->state == 3 && s.report->quiescent;
        const bool stopped = matching && s.report->state == 0 && s.report->quiescent;
        run.finalCounts = run.confirmed && (same || released) && (done || stopped) &&
                          s.report->counts[7] != UINT32_MAX;
        if (same && run.confirmed && session && !s.stale && (o.aligned || o.paired || s.receivedAt > o.received))
            o.sample(s,session,physical);
        if (terminal) {
            run.ended = true;
            if (run.finalCounts) {
                QJsonArray counts;
                for (auto v : s.report->counts) counts.append(qint64(v));
                run.frozen["counts"] = counts;
            }
            finishObservation(run.finalCounts && same);
            if (run.confirmed && (same || released) && (done || stopped || s.state == State::ConnectedIdle || s.closeReady))
                recordDiagnosticAction(done ? "run_done" : "stop_confirmed",{{"fpga",run.details()}});
        }
    }
    advanceAutoReturn(s,session);
    const bool live = same && !s.stale && session && session == o.session && !o.sealed && !o.invalid &&
                      o.paired && s.state == State::Running;
    const QString text = live ? o.describe(true) : QString();
    const auto previousTooltip = m_observationTooltip;
    m_observationTooltip = live ? "\n全局物理去重（含启动过滤，非单卡实收）：" + text : QString();
    if (previousTooltip != m_observationTooltip) {
        for (auto *label : m_lblStats) {
            if (!label || label->toolTip().isEmpty()) continue;
            auto tip = label->toolTip();
            if (!previousTooltip.isEmpty() && tip.endsWith(previousTooltip)) tip.chop(previousTooltip.size());
            label->setToolTip(tip + m_observationTooltip);
        }
    }
    if (live) m_fpga->observation->setText(text);
    else if (same && session && session == o.session && o.invalid)
        m_fpga->observation->setText("计数回退、饱和或身份变更，观察区间已作废");
    else if (same && session && session == o.session && o.paired && !o.sealed)
        m_fpga->observation->setText(o.describe(false));
    else if (!same || !session || session != o.session || !o.sealed)
        m_fpga->observation->setText("采集端未关联测量");
    if (m_fpgaClosePending && (s.closeReady || s.state == State::Disconnected || s.state == State::Uncertain)) {
        m_fpgaClosePending = false;
        if (s.state == State::Uncertain)
            statusBar()->showMessage("停止未确认：请恢复原串口并点击停止运行。");
        else
            close();
    }
}

void MainWindow::showRateWarning(double threshold)
{
        auto warning = new QMessageBox(QMessageBox::Warning, "数据吞吐量警告",
            QString("当前数据吞吐量较大（>%1 Mb/s），可能导致丢包或控制失效。\n"
                    "建议降低采集时间或触发频率。").arg(threshold), QMessageBox::Ok, this);
        warning->setAttribute(Qt::WA_DeleteOnClose);
        warning->setWindowModality(Qt::NonModal);
        warning->show();
}
