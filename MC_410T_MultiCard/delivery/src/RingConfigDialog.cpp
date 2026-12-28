#include "PaimageAcquisition/SettingsPath.h"
#include "RingConfigDialog.h"
#include "RingFbpSettlement.h"
#include "RingSampleWindow.h"
#include "RingSectorGeometry.h"
#include "RingTimevarLowpassSettings.h"
#include <QDialogButtonBox>
#include <QTimer>
#include <QSignalBlocker>
#include "AcqConfig.h"
#include "ChannelNaming.h"
#include "ImagingController.h"
#include "RoundPolicySettings.h"

#include <QComboBox>
#include <QLabel>
#include <QDoubleSpinBox>
#include <QSpinBox>
#include <QCheckBox>
#include <QLineEdit>
#include <QPushButton>
#include <QRegularExpression>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QVBoxLayout>
#include <QTabWidget>
#include <QSettings>
#include <QHideEvent>
#include <QShowEvent>
#include <QScrollArea>
#include <QFrame>
#include <QMessageBox>
#include <QFileDialog>
#include <algorithm>
#include <tuple>

namespace {
const auto kKeyDbrMaskRelLen = QStringLiteral("dbrMaskRelLen");

// 双声速模型参数解析（与 Handoff/Ringscan_DAS_loop_realtime_dual.m 定义一致）：
//   分层声速边界 [mm]：空/0=单一声速，可多个（上限 8），逗号/空格分隔；
//   各层声速 [m/s]：元素数 = 边界数 + 1（无边界时允许 1 个及以上，取首个为单声速）。
bool parseSoundSpeedModel(const QString &radiiText, const QString &speedsText,
                          double radiiM[8], int *radiiCount,
                          double speedsMps[8], int *speedsCount,
                          QString *err)
{
    *radiiCount = 0;
    *speedsCount = 0;

    const QStringList radiiParts = radiiText.split(
        QRegularExpression("[,\\s，；;]+"), Qt::SkipEmptyParts);
    for (const QString &s : radiiParts) {
        bool ok = false;
        const double v = s.toDouble(&ok);
        if (!ok) {
            if (err) *err = QString("分层声速边界包含非数字: %1").arg(s);
            return false;
        }
        if (v > 0.0) {
            if (*radiiCount >= 8) {
                if (err) *err = "分层声速边界最多支持 8 个";
                return false;
            }
            radiiM[(*radiiCount)++] = v * 1e-3;
        }
    }
    for (int i = 1; i < *radiiCount; ++i) {
        if (radiiM[i] <= radiiM[i - 1]) {
            if (err) *err = "分层声速边界必须严格递增";
            return false;
        }
    }

    const QStringList speedsParts = speedsText.split(
        QRegularExpression("[,\\s，；;]+"), Qt::SkipEmptyParts);
    if (speedsParts.isEmpty()) {
        if (err) *err = "各层声速不能为空";
        return false;
    }
    for (const QString &s : speedsParts) {
        bool ok = false;
        const double v = s.toDouble(&ok);
        if (!ok) {
            if (err) *err = QString("各层声速包含非数字: %1").arg(s);
            return false;
        }
        if (v <= 0.0) {
            if (err) *err = "各层声速必须为正数";
            return false;
        }
        if (*speedsCount >= 8) {
            if (err) *err = "各层声速最多支持 8 个";
            return false;
        }
        speedsMps[(*speedsCount)++] = v;
    }
    if (*radiiCount > 0 && *speedsCount != *radiiCount + 1) {
        if (err) *err = QString("各层声速元素数应为边界数+1：当前边界 %1 个，声速 %2 个")
                            .arg(*radiiCount).arg(*speedsCount);
        return false;
    }
    return true;
}

}  // namespace

// 前端滤波持久化键：与 RingConfigDialog/Defaults group 内既有键同名风格（camelCase），
// 与既有键走同一套读写路径（paimageSettingsPath()+IniFormat 的同一 group）。
// 三处共用同一组字面量，避免 restoreDefaults / saveDefaults / 启动读取失步。
namespace {
const QString kKeyFeHpEnable   = QStringLiteral("feHpEnable");
const QString kKeyFeHpCutoff   = QStringLiteral("feHpCutoffMhz");
const QString kKeyFeHpOrder    = QStringLiteral("feHpOrder");
const QString kKeyFeLpEnable   = QStringLiteral("feLpEnable");
const QString kKeyFeLpCutoff   = QStringLiteral("feLpCutoffMhz");
const QString kKeyFeLpOrder    = QStringLiteral("feLpOrder");
const QString kKeyVideoEnabled = QStringLiteral("ringVideoEnabled");
const QString kKeyVideoResolution = QStringLiteral("ringVideoResolution");
const QString kKeyVideoFps = QStringLiteral("ringVideoFps");

RingVideoConfig readVideoDefaults(const QSettings& settings)
{
    const RingVideoConfig defaults;
    return RingVideoConfig{
        settings.value(kKeyVideoEnabled, defaults.enabled).toBool(),
        settings.value(kKeyVideoResolution, defaults.resolution).toInt(),
        settings.value(kKeyVideoFps, defaults.fps).toInt()
    }.normalized();
}

void writeVideoDefaults(QSettings& settings, const RingVideoConfig& video)
{
    settings.setValue(kKeyVideoEnabled, video.enabled);
    settings.setValue(kKeyVideoResolution, video.resolution);
    settings.setValue(kKeyVideoFps, video.fps);
}
}  // namespace

RingConfigDialog::RingConfigDialog(ImagingController *controller, QWidget *parent)
    : QDialog(parent), m_controller(controller)
{
    setWindowTitle("环形扫描参数设定");
    // 与线性参数设定窗口保持一致的窗口尺寸
    setMinimumSize(500, 450);
    buildUi();

    // “设为默认”保存的默认值在构造时即加载：下次启动程序即为上次设为默认的值；
    // 未保存过时回退到出厂硬编码默认值
    restoreDefaults();
    m_acceptedChannels = draftChannelMask();
    m_timevarAccepted = timevarConfig();
    m_videoRecordAccepted = videoRecordConfig();
    m_acceptedOffset = m_spnSectorStart->value();
    // A spin box clamps malformed stored values. Do not implicitly accept that
    // different geometry for imaging while acquisition is using its fallback.
    QString invalidReason;
    RoundPolicySettings::loadRingPlan(&invalidReason);
    if (invalidReason.isEmpty()) m_requestedMeasurementConfig = captureDraft();
    else m_rawOnlyApply = true;
    m_displayMaskAccepted = m_chkDisplayMask->isChecked();
    m_displayMaskRadiusAccepted = m_spnDisplayMaskRadiusMm->value();
    captureAcceptedWidgets();

    // 记忆上次关闭前的大小
    QSettings s(paimageSettingsPath(), QSettings::IniFormat);
    const QSize saved = s.value("RingConfigDialog/Size").toSize();
    if (saved.isValid() && saved.width() >= 500 && saved.height() >= 450)
        resize(saved);
}

void RingConfigDialog::buildUi()
{
    auto *root = new QVBoxLayout(this);

    auto *tabs = m_configTabs = new QTabWidget(this);
    root->addWidget(tabs);

    // ══ 扫描参数：采集与数据格式 + 通道勾选与扇区 ══
    auto *scanPage = new QWidget;
    auto *scanLayout = new QVBoxLayout(scanPage);

    auto *grpData = new QGroupBox("采集与数据格式");
    auto *fData = new QFormLayout(grpData);
    m_spnBlock = new QSpinBox; m_spnBlock->setRange(2, 10000); m_spnBlock->setSingleStep(2); m_spnBlock->setValue(200);
    m_spnBlock->setObjectName(QStringLiteral("ringAlinesPerBlock"));
    m_chkShiftWL2 = new QCheckBox("1064 跨块对齐（首块不偏移）"); m_chkShiftWL2->setChecked(true);
    // 采样率/采样深度只读：数据来源与线性扫描一致（采集时间/采样间隔），由 MainWindow 下发
    const QString roStyle = "color:#AAAAAA; background:#2A2A2A; padding:4px 8px; border:1px solid #3C3C3C; border-radius:3px;";
    m_lblSampDepth = new QLabel(QString::number(m_sampDepth));
    m_lblSampDepth->setStyleSheet(roStyle);
    m_lblSampDepth->setAlignment(Qt::AlignCenter);
    m_lblDaqHz = new QLabel(QString::number(m_daqHz, 'f', 0));
    m_lblDaqHz->setStyleSheet(roStyle);
    m_lblDaqHz->setAlignment(Qt::AlignCenter);
    fData->addRow("每通道每块A-line数", m_spnBlock);
    fData->addRow("采样深度(点/A-line)", m_lblSampDepth);
    fData->addRow("", m_chkShiftWL2);
    fData->addRow("采样率(Hz)", m_lblDaqHz);
    scanLayout->addWidget(grpData);

    auto *grpCh = new QGroupBox("通道勾选与扇区分配（逆时针，从 9 点钟方向起均分 360°）");
    auto *fCh = new QFormLayout(grpCh);
    // 配准模式：勾选=各通道使用各自的重建半径（多扫描半径重建）
    // 拼接模式：仅配准模式勾选时可用；勾选=各通道只反投影到各自扇区
    m_chkRegister = new QCheckBox("配准模式（多扫描半径重建）");
    m_chkRegister->setToolTip("勾选：各通道按各自的重建半径重建；\n"
                              "不勾选：全部通道统一使用通道1下方输入的重建半径。");
    m_chkSplice = new QCheckBox("拼接模式");
    m_chkSplice->setToolTip("仅勾选配准模式时可用；勾选后各通道只反投影到各自扇区，\n"
                            "避免其他扇区通道在本扇区画出弧线伪影。");
    auto *regRow = new QWidget;
    auto *regLay = new QHBoxLayout(regRow);
    regLay->setContentsMargins(0, 0, 0, 0);
    regLay->addWidget(m_chkRegister);
    regLay->addWidget(m_chkSplice);
    regLay->addStretch();
    fCh->addRow("", regRow);
    m_spnSpliceBlend = new QDoubleSpinBox;
    m_spnSpliceBlend->setRange(0.0, 5.0);
    m_spnSpliceBlend->setSingleStep(0.1);
    m_spnSpliceBlend->setDecimals(1);
    m_spnSpliceBlend->setValue(1.5);
    m_spnSpliceBlend->setSuffix(" °");
    m_spnSpliceBlend->setToolTip("拼接模式边界过渡：0=硬切（v1）；\n"
                                 ">0 时相邻扇区边界按余弦羽化平滑过渡。");
    fCh->addRow("拼接羽化宽度", m_spnSpliceBlend);
    auto *chRow = new QHBoxLayout;
    for (int c = 0; c < 8; ++c) {
        // 命名与主程序时域/频域信号选项卡逐位对应（前端「卡1-通道A」⇒ 这里「1-A」）。
        // 换算只在 ChannelNaming 一处，避免两套命名各自演化后对不上现场通道。
        // 持久化键仍是 ch%1，与显示文本无关，既有配置无需迁移。
        m_chkCh[c] = new QCheckBox(ChannelNaming::channelShortName(c));
        m_chkCh[c]->setObjectName(QStringLiteral("ringChannel%1").arg(c));
        m_chkCh[c]->setChecked(true);
        chRow->addWidget(m_chkCh[c]);
    }
    fCh->addRow("启用通道", chRow);
    // 每通道重建参数：重建半径 + 波长1/波长2 延时截断（同一行排列）。
    // 半径随配准模式/通道勾选联动；双波长延时始终可编辑（与通道是否勾选无关）。
    for (int c = 0; c < 8; ++c) {
        const QString chName = ChannelNaming::channelShortName(c);
        m_spnRadiusCh[c] = new QDoubleSpinBox;
        m_spnRadiusCh[c]->setObjectName(QStringLiteral("ringRadiusCh%1").arg(c));
        m_spnRadiusCh[c]->setRange(0.1, 50);
        m_spnRadiusCh[c]->setDecimals(4);
        m_spnRadiusCh[c]->setValue(6.57);
        m_spnRadiusCh[c]->setSuffix(" mm");
        m_spnRadiusCh[c]->setToolTip(
            QString("%1 重建半径（该通道传感器的实际扫描旋转半径）").arg(chName));

        for (int w = 0; w < 2; ++w) {
            m_spnSysDelayCh[c][w] = new QSpinBox;
            m_spnSysDelayCh[c][w]->setObjectName(QStringLiteral("ringDelayCh%1Wl%2").arg(c).arg(w+1));
            m_spnSysDelayCh[c][w]->setRange(1, 100000);
            m_spnSysDelayCh[c][w]->setValue(w == 0 ? 358 : 371);
            m_spnSysDelayCh[c][w]->setToolTip(
                QString("%1 波长%2 延时截断起点（1-based，采样点）。\n"
                        "用于消除全系统链路延迟导致的时域未对齐。")
                    .arg(chName).arg(w == 0 ? 1 : 2));
        }

        auto *row = new QWidget;
        auto *rowLay = new QHBoxLayout(row);
        rowLay->setContentsMargins(0, 0, 0, 0);
        rowLay->addWidget(m_spnRadiusCh[c]);
        rowLay->addWidget(new QLabel(QStringLiteral("波长1延时")));
        rowLay->addWidget(m_spnSysDelayCh[c][0]);
        rowLay->addWidget(new QLabel(QStringLiteral("波长2延时")));
        rowLay->addWidget(m_spnSysDelayCh[c][1]);
        rowLay->addStretch();
        fCh->addRow(QString("%1 重建半径").arg(chName), row);
    }
    // 使能联动：配准模式勾选时按通道勾选决定；未勾选时仅通道1可写（统一半径）
    auto syncRadiusEditable = [this]() {
        const bool reg = m_chkRegister->isChecked();
        for (int c = 0; c < 8; ++c) {
            const bool enabled = reg ? m_chkCh[c]->isChecked() : (c == 0);
            m_spnRadiusCh[c]->setEnabled(enabled);
        }
    };
    // 拼接模式仅在配准模式下可选；取消配准模式时同时取消拼接模式。
    // 羽化宽度仅在拼接模式下可编辑，否则置 0（0=硬切，服务端按半扇区宽 clamp）。
    auto syncSpliceEnabled = [this]() {
        const bool reg = m_chkRegister->isChecked();
        const bool splice = reg && m_chkSplice->isChecked();
        m_chkSplice->setEnabled(reg);
        if (!reg) {
            m_chkSplice->setChecked(false);
            m_spnSpliceBlend->setValue(0.0);
        }
        m_spnSpliceBlend->setEnabled(splice);
    };
    for (int c = 0; c < 8; ++c)
        connect(m_chkCh[c], &QCheckBox::toggled, this, syncRadiusEditable);
    connect(m_chkRegister, &QCheckBox::toggled, this, syncRadiusEditable);
    connect(m_chkRegister, &QCheckBox::toggled, this, syncSpliceEnabled);
    connect(m_chkSplice, &QCheckBox::toggled, this, syncSpliceEnabled);
    syncRadiusEditable();
    syncSpliceEnabled();
    m_spnTotalAlines = new QSpinBox; m_spnTotalAlines->setRange(2, 1000000);
    m_spnTotalAlines->setObjectName(QStringLiteral("ringTotalAlines"));
    m_spnTotalAlines->setSingleStep(100); m_spnTotalAlines->setValue(8000);
    m_spnTotalAlines->setToolTip("单圈总A-line数（含双波长）。\n"
        "每通道每波长每圈A-line数 = 单圈总A-line数 / (启用通道数 × 2)");
    // 电机联动状态行（LabVIEW 参数文件消费状态，只读提示；实际读取在
    // MainWindow 的 MotorScanLinkageMonitor，这里只显示最新状态文本）。
    m_lblMotorLinkage = new QLabel(QStringLiteral("联动状态：等待参数文件"));
    m_lblMotorLinkage->setObjectName(QStringLiteral("motorScanLinkageStatus"));
    m_lblMotorLinkage->setStyleSheet(roStyle);
    m_lblMotorLinkage->setWordWrap(true);
    m_btnMotorParamsFile = new QPushButton(QStringLiteral("参数文件选择"));
    m_btnMotorParamsFile->setObjectName(QStringLiteral("motorScanParamsFileButton"));
    connect(m_btnMotorParamsFile, &QPushButton::clicked, this, [this] {
        const QString path = QFileDialog::getOpenFileName(this,
            QStringLiteral("选择电机联动参数文件"), m_motorParamsFile,
            QStringLiteral("JSON 参数文件 (*.json);;所有文件 (*)"));
        if (!path.isEmpty()) emit motorScanParamsFileSelected(path);
    });
    auto *motorLinkageRow = new QHBoxLayout;
    motorLinkageRow->setContentsMargins(0, 0, 0, 0);
    motorLinkageRow->addWidget(m_lblMotorLinkage, 1);
    motorLinkageRow->addWidget(m_btnMotorParamsFile);
    m_spnSectorStart = new QDoubleSpinBox; m_spnSectorStart->setRange(-360, 360);
    m_spnSectorStart->setDecimals(1); m_spnSectorStart->setValue(0.0);
    m_spnSectorStart->setToolTip("手动设置：0° = 九点钟，正值在画面中顺时针偏转。电机联动时固定从九点钟开始。");
    fCh->addRow("单圈总A-line数(含双波长)", m_spnTotalAlines);
    m_spnScanOverlapAlines = new QSpinBox;
    m_spnScanOverlapAlines->setObjectName("ringScanOverlapAlines");
    m_spnScanOverlapAlines->setRange(0, 1000000);
    m_spnScanOverlapAlines->setSuffix(" A-line");
    m_spnScanOverlapAlines->setToolTip("在单圈总数之外另加，全启用通道 × 双波长合计。须为启用通道数 × 2 的非负整数倍。"
                                       "仅实时重建跳过前段，原始数据完整保存。0 表示不跳过。");
    const auto syncOverlapStep = [this] {
        int count = 0;
        for (auto *box : m_chkCh) count += box->isChecked();
        m_spnScanOverlapAlines->setSingleStep(std::max(2, 2 * count));
    };
    for (auto *box : m_chkCh) connect(box, &QCheckBox::toggled, this, syncOverlapStep);
    syncOverlapStep();
    fCh->addRow("扫描重叠区域(含双波长)", m_spnScanOverlapAlines);
    fCh->addRow("电机联动(方向/步数)", motorLinkageRow);
    fCh->addRow("首通道扇区起点(°,0=9点钟)", m_spnSectorStart);
    m_spnTimeoutReset = new QDoubleSpinBox; m_spnTimeoutReset->setRange(0, 3600);
    m_spnTimeoutReset->setObjectName(QStringLiteral("ringTimeoutResetSec"));
    m_spnTimeoutReset->setDecimals(1); m_spnTimeoutReset->setValue(0.0);
    m_spnTimeoutReset->setSuffix(" s");
    m_spnTimeoutReset->setToolTip("0=关闭。真实采集中未采满整圈即停机时，超过该秒数无新触发"
                                  "后，下一触发判定为新一圈并重置旧图像（建议大于单圈内最大触发间隔）。");
    fCh->addRow("超时重置(0=关闭)", m_spnTimeoutReset);
    scanLayout->addWidget(grpCh);

    // ══ 物理轮次启动策略（Session B）══
    // 两个参数完全独立；持久化接入现有 RingConfigDialog/Defaults “设为默认/恢复默认”链，
    // Separate explicit acquisition operation; ordinary Apply stays imaging-only.
    auto *grpRound = new QGroupBox("物理轮次启动策略");
    auto *fRound = new QFormLayout(grpRound);
    m_spnStartupFilterTriggers = new QSpinBox;
    m_spnStartupFilterTriggers->setObjectName(QStringLiteral("ringStartupControls"));
    m_spnStartupFilterTriggers->setRange(0, 1000000);
    m_spnStartupFilterTriggers->setValue(1);
    m_spnStartupFilterTriggers->setToolTip(
        "每个物理轮次开头过滤的 distinct physical trigger 数（软件侧过滤）。\n"
        "单位是 distinct physical trigger，不是 packet/卡数：\n"
        "多卡看到同一 trigger 只消耗一个过滤名额。\n"
        "0 = 不过滤启动 trigger；1 = 兼容行为（过滤首枚）；N = 过滤前 N 枚。");
    fRound->addRow("启动过滤触发数", m_spnStartupFilterTriggers);
    m_chkDisableCountBoundary = new QCheckBox("禁用计数重置");
    m_chkDisableCountBoundary->setObjectName(QStringLiteral("ringDisableCountBoundary"));
    m_chkDisableCountBoundary->setChecked(false);
    m_chkDisableCountBoundary->setToolTip(
        "未勾选：达到配置的逻辑触发数仍产生现有计数边界（CountBoundary）。\n"
        "勾选：达到配置逻辑触发数不产生固定计数边界，物理轮次继续，直到超时重置。\n"
        "超时仍是轮次边界；与“启动过滤触发数”完全独立。");
    fRound->addRow("", m_chkDisableCountBoundary);
    scanLayout->addWidget(grpRound);
    scanLayout->addStretch();
    auto *scanScroll = new QScrollArea;
    scanScroll->setWidgetResizable(true);
    scanScroll->setFrameShape(QFrame::NoFrame);
    scanScroll->setWidget(scanPage);
    tabs->addTab(scanScroll, "扫描参数");

    // ══ 重建参数：成像网格与DAS + 声速模型 + 预处理 + 显示 ══
    auto *reconPage = new QWidget;
    auto *reconLayout = new QVBoxLayout(reconPage);

    auto *grpGrid = new QGroupBox("成像网格与重建");
    auto *fGrid = new QFormLayout(grpGrid);
    m_cmbAlgorithm=new QComboBox;m_cmbAlgorithm->setObjectName("ringReconAlgorithm");
    m_cmbAlgorithm->addItems({"DAS",QString::fromUtf8("改进 FBP（精确核 / 同心圆折射）")});
    fGrid->addRow("重建算法",m_cmbAlgorithm);
    m_chkFbpMedian=new QCheckBox("相邻扫描位置三点中值");m_chkFbpMedian->setChecked(true);
    m_chkFbpInvert=new QCheckBox("输入取反（MATLAB 原型极性）");m_chkFbpInvert->setChecked(true);
    m_edtFbpDensities=new QLineEdit("1000,1100,1100,1100,1100,1100,1100,1100");
    m_edtFbpDensities->setObjectName("fbpDensities");
    m_edtFbpCalibration = new QLineEdit;
    m_edtFbpCalibration->setObjectName(QStringLiteral("ringFbpCalibrationFile"));
    m_edtFbpCalibration->setPlaceholderText("可选环形标定 JSON：角度偏移及亚采样时延");
    auto* calibrationBrowse=new QPushButton("选择标定文件");
    connect(calibrationBrowse,&QPushButton::clicked,this,[this]{auto p=QFileDialog::getOpenFileName(this,"选择环形 FBP 标定",m_edtFbpCalibration->text(),"JSON (*.json)");if(!p.isEmpty())m_edtFbpCalibration->setText(p);});
    fGrid->addRow("FBP 预处理",m_chkFbpMedian);fGrid->addRow("",m_chkFbpInvert);
    fGrid->addRow("各层密度（内→外，kg/m³）",m_edtFbpDensities);
    fGrid->addRow("FBP 标定",m_edtFbpCalibration);fGrid->addRow("",calibrationBrowse);
    m_spnFovMm = new QDoubleSpinBox; m_spnFovMm->setRange(1, 500); m_spnFovMm->setDecimals(3); m_spnFovMm->setValue(36.0);
    m_spnGridMm = new QDoubleSpinBox; m_spnGridMm->setRange(0.005, 5); m_spnGridMm->setDecimals(3); m_spnGridMm->setValue(0.01);
    m_spnFovDeg = new QDoubleSpinBox; m_spnFovDeg->setRange(1, 360); m_spnFovDeg->setValue(360);
    m_spnFovTheta0 = new QDoubleSpinBox; m_spnFovTheta0->setRange(-360, 360); m_spnFovTheta0->setDecimals(1); m_spnFovTheta0->setValue(0.0);
    m_spnFovTheta0->setToolTip("成像扇区起始角，0° = 九点钟，正值在画面中顺时针偏转。");
    // 注：CoverageDeg/Theta0Deg 仅用于离线整帧文件重建脚本，实时链路逐 A-line 角度由扇区模型给出，故不在界面提供；
    // 插值固定为 linear（DAS 反投影需要分数采样点插值，nearest 仅调试用）。
    fGrid->addRow("FOV(mm)", m_spnFovMm);
    fGrid->addRow("GridSize(mm)", m_spnGridMm);
    fGrid->addRow("成像扇区角宽(°)", m_spnFovDeg);
    fGrid->addRow("成像扇区起始角(°,0=9点钟)", m_spnFovTheta0);
    // 显示掩膜（工作一）：环阵内相干图像无意义但不得限制环内反演——仅在显示
    // 输出上以零值圆形掩膜遮蔽环内。仅显示层参数：不写 RingReconCudaConfig、
    // 不进 ring JSON / ImagingSvc；Apply/OK 成功后经 displayMaskChanged 下发。
    m_spnDisplayMaskRadiusMm = new QDoubleSpinBox;
    m_spnDisplayMaskRadiusMm->setRange(0.1, 200);
    m_spnDisplayMaskRadiusMm->setDecimals(3);
    m_spnDisplayMaskRadiusMm->setValue(6.57);
    m_spnDisplayMaskRadiusMm->setSuffix(" mm");
    m_spnDisplayMaskRadiusMm->setToolTip(
        "显示掩膜半径（单位毫米，默认 6.57 = 环阵半径）。\n"
        "像素中心到环心距离小于该半径的像素在显示中置零。\n"
        "仅作用于显示输出（屏幕/PNG/手动保存），不影响重建、保存、发布数据。");
    fGrid->addRow("显示掩膜半径(mm)", m_spnDisplayMaskRadiusMm);
    m_chkDisplayMask = new QCheckBox("启用显示掩膜");
    m_chkDisplayMask->setChecked(false);   // 默认关闭：与现状逐位一致的显示行为
    m_chkDisplayMask->setToolTip(
        "勾选后环内（显示掩膜半径以内）像素显示为 0，关闭即恢复。\n"
        "仅显示层：不限制环内反演，不改任何成像数据与链路。");
    fGrid->addRow("", m_chkDisplayMask);
    auto *applyMask = new QPushButton(QStringLiteral("应用显示掩膜"));
    fGrid->addRow("", applyMask);
    connect(applyMask, &QPushButton::clicked, this, [this] {
        m_displayMaskAccepted = m_chkDisplayMask->isChecked();
        m_displayMaskRadiusAccepted = m_spnDisplayMaskRadiusMm->value();
        applyDisplayMask();
    });
    reconLayout->addWidget(grpGrid);

    auto *videoSettings = new QGroupBox(QStringLiteral("实时成像视频"));
    auto *videoRow = new QHBoxLayout(videoSettings);
    m_chkVideoRecord = new QCheckBox(QStringLiteral("保存实时成像视频"));
    m_chkVideoRecord->setObjectName(kKeyVideoEnabled);
    videoSettings->setToolTip(QStringLiteral(
        "勾选并开启手动保存或自动保存后，每轮按实际时间录制 532nm 和 1064nm 两个独立 MP4，"
        "保存在对应轮次的 recon_png 文件夹。未勾选时关闭录制。"));
    m_cmbVideoResolution = new QComboBox;
    m_cmbVideoResolution->setObjectName(kKeyVideoResolution);
    m_cmbVideoResolution->setAccessibleName(QStringLiteral("视频分辨率"));
    for (int edge : RingVideoConfig::resolutions)
        m_cmbVideoResolution->addItem(QStringLiteral("%1×%1").arg(edge), edge);
    m_cmbVideoFps = new QComboBox;
    m_cmbVideoFps->setObjectName(kKeyVideoFps);
    m_cmbVideoFps->setAccessibleName(QStringLiteral("视频帧率"));
    for (int fps : RingVideoConfig::frameRates)
        m_cmbVideoFps->addItem(QStringLiteral("%1 fps").arg(fps), fps);
    videoRow->addWidget(m_chkVideoRecord);
    videoRow->addWidget(m_cmbVideoResolution);
    videoRow->addWidget(m_cmbVideoFps);
    videoRow->addStretch();
    connect(m_chkVideoRecord, &QCheckBox::toggled, m_cmbVideoResolution, &QWidget::setEnabled);
    connect(m_chkVideoRecord, &QCheckBox::toggled, m_cmbVideoFps, &QWidget::setEnabled);
    reconLayout->addWidget(videoSettings);

    auto *grpEnhance = new QGroupBox("重建增强");
    auto *fEnhance = new QFormLayout(grpEnhance);
    m_chkTimevar = new QCheckBox("启用时变低通滤波");
    m_chkTimevar->setObjectName("timevarEnabled");
    m_btnTimevarAdvanced = new QPushButton("高级参数");
    m_btnTimevarAdvanced->setObjectName("timevarAdvanced");
    auto *enableRow = new QHBoxLayout;
    enableRow->addWidget(m_chkTimevar); enableRow->addWidget(m_btnTimevarAdvanced);
    fEnhance->addRow(enableRow);
    auto cutoff=[](const char* name) {
        auto *w=new QDoubleSpinBox;
        w->setObjectName(name); w->setDecimals(9); w->setRange(0.000000001, 1e9);
        w->setSuffix(" MHz"); return w;
    };
    m_spnTimevarMax=cutoff("timevarFcMaxMhz");
    m_spnTimevarMin=cutoff("timevarFcMinMhz");
    m_spnTimevarP1=new QSpinBox; m_spnTimevarP1->setRange(1,2147483647);
    m_spnTimevarP2=new QSpinBox; m_spnTimevarP2->setRange(1,2147483647);
    m_spnTimevarP1->setObjectName("timevarP1"); m_spnTimevarP2->setObjectName("timevarP2");
    connect(m_spnTimevarMax,qOverload<double>(&QDoubleSpinBox::valueChanged),this,
            [this](double v){m_timevarDraft.fcMaxMhz=v;});
    connect(m_spnTimevarMin,qOverload<double>(&QDoubleSpinBox::valueChanged),this,
            [this](double v){m_timevarDraft.fcMinMhz=v;});
    connect(m_spnTimevarP1,qOverload<int>(&QSpinBox::valueChanged),this,
            [this](int v){m_timevarDraft.p1=v;});
    connect(m_spnTimevarP2,qOverload<int>(&QSpinBox::valueChanged),this,
            [this](int v){m_timevarDraft.p2=v;});
    fEnhance->addRow("fcMax",m_spnTimevarMax); fEnhance->addRow("fcMin",m_spnTimevarMin);
    fEnhance->addRow("p1（采样点）",m_spnTimevarP1); fEnhance->addRow("p2（采样点）",m_spnTimevarP2);
    grpEnhance->setToolTip("只影响 Ring 实时成像；p1/p2 是裁切前完整 A-line 的 MATLAB 1-based 采样点。\n不改变前端时域/频域显示、raw 保存或发布。");
    connect(m_chkTimevar,&QCheckBox::toggled,this,[this](bool on) {
        m_spnTimevarMax->setEnabled(on); m_spnTimevarMin->setEnabled(on);
        m_spnTimevarP1->setEnabled(on); m_spnTimevarP2->setEnabled(on);
    });
    connect(m_btnTimevarAdvanced,&QPushButton::clicked,this,&RingConfigDialog::editTimevarAdvanced);
    setTimevarDraft(RingTimevarLowpassConfig{});
    connect(m_cmbAlgorithm,qOverload<int>(&QComboBox::currentIndexChanged),this,[this](int i){
        m_chkFbpMedian->setEnabled(i==1);m_chkFbpInvert->setEnabled(i==1);
        m_edtFbpDensities->setEnabled(i==1);m_edtFbpCalibration->setEnabled(i==1);
        m_chkShiftWL2->setEnabled(i==0);
        m_chkShiftWL2->setToolTip(i==1?QStringLiteral("FBP 使用每条 A-line 的实际角度，无需复制第二波长的跨块历史数据"):QString());
    });
    reconLayout->addWidget(grpEnhance);

    auto *grpSos = new QGroupBox("声速模型（双声速，与 Ringscan_DAS_loop_realtime_dual 一致）");
    auto *fSos = new QFormLayout(grpSos);
    m_edtSosRadii = new QLineEdit("0");
    m_edtSosRadii->setObjectName("soundSpeedRadii");
    m_edtSosRadii->setPlaceholderText("例如 3；空或 0=单一声速，多个边界用逗号分隔");
    m_edtSosSpeeds = new QLineEdit("1490,1540");
    m_edtSosSpeeds->setObjectName("soundSpeeds");
    m_edtSosSpeeds->setPlaceholderText("例如 1490,1540；元素数=边界数+1");
    fSos->addRow("分层声速边界(mm)", m_edtSosRadii);
    fSos->addRow("各层声速(m/s)", m_edtSosSpeeds);
    reconLayout->addWidget(grpSos);

    // ══ 前端滤波（逐 A-line 零相位）══
    // 只作用于两条前端显示路径（时域/频域信号显示、实时成像）消费的 frontend
    // clone；保存与发布路径的数据不参与滤波。与「预处理」（重建侧）完全独立：
    // 本组参数走 MainWindow -> NetworkController 下发到 Frontend Preprocessing
    // 配置，不写入 RingReconCudaConfig / ImagingSvc / ring_recon。
    auto *grpFeFilter = new QGroupBox("前端滤波（逐 A-line 零相位）");
    auto *fFeFilter = new QFormLayout(grpFeFilter);
    // QDoubleSpinBox 只能表达闭区间；用 3 位小数下 (0, 125) 的可实现开区间
    // [0.001, 124.999] 表达「(0, 125) MHz，开区间」。frontend_filter::validate
    // 仍是权威校验（必须 > 0 且 < 125），任何绕过控件的下发都会被拒绝。
    auto makeCutoff = []() {
        auto *spn = new QDoubleSpinBox;
        spn->setRange(0.001, 124.999);
        spn->setDecimals(3);
        spn->setSuffix(" MHz");
        return spn;
    };
    auto makeOrder = []() {
        auto *spn = new QSpinBox;
        spn->setRange(frontend_filter::kMinOrder, frontend_filter::kMaxOrder);
        return spn;
    };
    m_chkFeHpEnable = new QCheckBox("启用高通");
    m_chkFeHpEnable->setChecked(true);
    m_spnFeHpCutoffMhz = makeCutoff();
    m_spnFeHpCutoffMhz->setValue(0.4);
    m_spnFeHpOrder = makeOrder();
    m_spnFeHpOrder->setValue(2);
    m_chkFeLpEnable = new QCheckBox("启用低通");
    m_chkFeLpEnable->setChecked(true);
    m_spnFeLpCutoffMhz = makeCutoff();
    m_spnFeLpCutoffMhz->setObjectName(QStringLiteral("ringFrontendLpCutoffMHz"));
    m_spnFeLpCutoffMhz->setValue(60.0);
    m_spnFeLpOrder = makeOrder();
    m_spnFeLpOrder->setValue(2);
    m_spnFeHpCutoffMhz->setToolTip("高通截止频率（开区间 (0, 125) MHz）。");
    m_spnFeHpOrder->setToolTip("高通 Butterworth 阶数（1 ~ 8）。");
    m_spnFeLpCutoffMhz->setToolTip("低通截止频率（开区间 (0, 125) MHz）。");
    m_spnFeLpOrder->setToolTip("低通 Butterworth 阶数（1 ~ 8）。");
    fFeFilter->addRow("", m_chkFeHpEnable);
    fFeFilter->addRow("高通截止(MHz)", m_spnFeHpCutoffMhz);
    fFeFilter->addRow("高通阶数", m_spnFeHpOrder);
    fFeFilter->addRow("", m_chkFeLpEnable);
    fFeFilter->addRow("低通截止(MHz)", m_spnFeLpCutoffMhz);
    fFeFilter->addRow("低通阶数", m_spnFeLpOrder);
    // 开关未勾选时该路的截止与阶数控件置为 disabled，数值保留不清空。
    connect(m_chkFeHpEnable, &QCheckBox::toggled, this,
            [this](bool) { syncFrontendFilterControls(); });
    connect(m_chkFeLpEnable, &QCheckBox::toggled, this,
            [this](bool) { syncFrontendFilterControls(); });
    syncFrontendFilterControls();
    reconLayout->addWidget(grpFeFilter);

    auto *grpPre = new QGroupBox("预处理");
    auto *fPre = new QFormLayout(grpPre);
    m_spnMaskLen = new QSpinBox; m_spnMaskLen->setRange(0, 100000); m_spnMaskLen->setValue(20);
    m_spnMaskLen->setObjectName("ringDbrMaskLen");
    m_spnMaskLen->setToolTip("以扫描参数页各通道的波长1延时 / 波长2延时为零点向后置零，默认 20 点。"
                             "关闭延时截断时，L=0 仍清零延时前段。完全关闭请取消勾选「扣除DBR强信号」。");
    m_chkDbr = new QCheckBox("扣除DBR强信号"); m_chkDbr->setChecked(true);
    m_chkDelayCut = new QCheckBox("延时截断"); m_chkDelayCut->setChecked(true);
    m_chkImpair = new QCheckBox("阈值削顶"); m_chkImpair->setChecked(false);
    m_spnImValue1 = new QDoubleSpinBox; m_spnImValue1->setRange(0, 1e7); m_spnImValue1->setValue(2000);
    m_spnImValue2 = new QDoubleSpinBox; m_spnImValue2->setRange(0, 1e7); m_spnImValue2->setValue(400);
    fPre->addRow("DBR mask长度(相对延时,点)", m_spnMaskLen);
    fPre->addRow("", m_chkDbr);
    fPre->addRow("", m_chkDelayCut);
    fPre->addRow("", m_chkImpair);
    fPre->addRow("imValue1(532nm)", m_spnImValue1);
    fPre->addRow("imValue2(1064nm)", m_spnImValue2);
    reconLayout->addWidget(grpPre);

    reconLayout->addStretch();
    auto *reconScroll = new QScrollArea;
    reconScroll->setWidgetResizable(true);
    reconScroll->setFrameShape(QFrame::NoFrame);
    reconScroll->setWidget(reconPage);
    tabs->addTab(reconScroll, "重建参数");

    // 底部按钮栏：与线性参数设定窗口一致（设为默认 | 恢复默认 | 应用 | 取消 | 确定）
    auto *btnRow = new QHBoxLayout;
    m_btnSaveDefault = new QPushButton("设为默认");
    m_btnRestore = new QPushButton("恢复默认");
    m_btnApply = new QPushButton("应用");
    m_btnCancel = new QPushButton("取消");
    m_btnOk = new QPushButton("确定");
    btnRow->addWidget(m_btnSaveDefault);
    btnRow->addWidget(m_btnRestore);
    btnRow->addStretch();
    btnRow->addWidget(m_btnApply);
    btnRow->addWidget(m_btnCancel);
    btnRow->addWidget(m_btnOk);
    root->addLayout(btnRow);

    connect(m_btnSaveDefault, &QPushButton::clicked, this, &RingConfigDialog::saveDefaults);
    connect(m_btnRestore, &QPushButton::clicked, this, &RingConfigDialog::restoreDefaults);
    const auto apply = [this] { return m_btnApply->isEnabled() && applyConfig(); };
    connect(m_btnApply, &QPushButton::clicked, this, apply);
    connect(m_btnOk, &QPushButton::clicked, this, [this, apply] {
        if (apply()) accept();
    });
    connect(m_btnCancel, &QPushButton::clicked, this, &QDialog::reject);
}

// 采样率/采样深度只读：每次打开/启动成像前由 MainWindow 用当前线性采集参数刷新。
// 全链路真实采集采样率固定 250 MHz（MainWindow 已把注册表历史值统一为 4.0ns）。
void RingConfigDialog::setAcquisitionParams(double sampleIntervalNs, int acqTimeNs)
{
    if (sampleIntervalNs <= 0.0) return;
    const bool firstAcquisition = !m_acquisitionKnown;
    m_daqHz = 1e9 / sampleIntervalNs;
    m_lblDaqHz->setText(QString::number(m_daqHz, 'f', 0));
    if (acqTimeNs > 0) {
        m_sampDepth = std::max(1, static_cast<int>(acqTimeNs / sampleIntervalNs));
        m_lblSampDepth->setText(QString::number(m_sampDepth));
    }
    m_acquisitionKnown = true;
    if (firstAcquisition && !m_hasExplicitImagingApply && m_requestedMeasurementConfig) {
        std::string e;
        if (!ring_timevar::validate(m_requestedMeasurementConfig->timevar,m_daqHz,m_sampDepth,&e)) {
            m_timevarAccepted = RingTimevarLowpassConfig{};
            m_requestedMeasurementConfig->timevar = m_timevarAccepted;
            setTimevarDraft(m_timevarAccepted);
            const auto message=QString::fromStdString(e);
            QTimer::singleShot(0,this,[this,message] {
                QMessageBox::warning(this,"默认参数无效","时变低通默认值不适用于当前采集，使用完整关闭的出厂配置，原记录未改写："+message);
            });
        }
    }
}

void RingConfigDialog::restoreDefaults()
{
    // 采样率/采样深度不参与恢复默认：数据来源固定为线性采集参数
    // 优先使用“设为默认”保存的参数；未保存过则回退到出厂硬编码默认值
    QSettings s(paimageSettingsPath(), QSettings::IniFormat);
    // 物理轮次启动策略：与下方其他参数同一 Defaults group，经共享 helper 读写
    // （无历史 key 时回退出厂 1 / false）
    const RoundPolicySettings::Policy roundPolicy = RoundPolicySettings::load(s);
    m_spnStartupFilterTriggers->setValue(
        static_cast<int>(std::min<quint64>(roundPolicy.startupFilterTriggerCount,
                                           m_spnStartupFilterTriggers->maximum())));
    m_chkDisableCountBoundary->setChecked(roundPolicy.disableCountBoundary);
    s.beginGroup("RingConfigDialog/Defaults");
    auto val = [&s](const QString &k, const QVariant &dflt) {
        return s.contains(k) ? s.value(k) : dflt;
    };
    m_spnBlock->setValue(val("block", 200).toInt());
    m_chkShiftWL2->setChecked(val("shiftWL2", true).toBool());
    for (int c = 0; c < 8; ++c)
        m_chkCh[c]->setChecked(val(QString("ch%1").arg(c), true).toBool());
    // 配准模式与每通道重建半径（旧键 radiusMm 一次性迁移为通道1默认值）
    const double defaultRadiusMm = val("radiusMm", 6.57).toDouble();
    const bool regDefault = val("multiRadius", false).toBool();
    m_chkRegister->setChecked(regDefault);
    m_chkSplice->setChecked(regDefault && val("spliceMode", false).toBool());
    m_spnSpliceBlend->setValue(val("spliceBlendDeg", 1.5).toDouble());
    for (int c = 0; c < 8; ++c)
        m_spnRadiusCh[c]->setValue(val(QString("radiusCh%1").arg(c), defaultRadiusMm).toDouble());
    m_spnScanOverlapAlines->setValue(val("scanOverlapAlines", 0).toInt());
    m_spnTotalAlines->setValue(val("totalAlines", 8000).toInt());
    m_spnSectorStart->setValue(val("sectorStart", 0.0).toDouble());
    m_spnTimeoutReset->setValue(val("timeoutResetSec", 0.0).toDouble());
    m_spnFovMm->setValue(val("fovMm", 36.0).toDouble());
    m_spnGridMm->setValue(val("gridMm", 0.01).toDouble());
    m_spnFovDeg->setValue(val("fovDeg", 360.0).toDouble());
    m_spnFovTheta0->setValue(val("fovTheta0", 0.0).toDouble());
    RingTimevarLowpassConfig restored;
    QString timevarError;
    if (!ring_timevar::loadSettings(s,m_daqHz,m_sampDepth,restored,&timevarError,m_acquisitionKnown)) {
        restored=RingTimevarLowpassConfig{};
        QTimer::singleShot(0,this,[this,timevarError] {
            QMessageBox::warning(this,"默认参数无效","时变低通默认值无效，使用完整关闭的出厂配置，原记录未改写："+timevarError);
        });
    }
    setTimevarDraft(restored);
    m_cmbAlgorithm->setCurrentIndex(val("exactFbpEnabled",false).toBool()?1:0);
    m_chkFbpMedian->setChecked(val("exactFbpMedian",true).toBool());
    m_chkFbpInvert->setChecked(val("exactFbpInvert",true).toBool());
    m_edtFbpDensities->setText(val("exactFbpDensities","1000,1100,1100,1100,1100,1100,1100,1100").toString());
    m_edtFbpCalibration->setText(val("exactFbpCalibration",QString()).toString());
    // 显示掩膜（工作一）：与既有键同一 Defaults group、同一读写路径；
    // 无历史键时回退出厂默认（不启用、6.57mm）。
    m_chkDisplayMask->setChecked(val("displayMaskEnabled", false).toBool());
    m_spnDisplayMaskRadiusMm->setValue(val("displayMaskRadiusMm", 6.57).toDouble());
    setVideoRecordDraft(readVideoDefaults(s));
    m_edtSosRadii->setText(val("sosRadii", "0").toString());
    m_edtSosSpeeds->setText(val("sosSpeeds", "1490,1540").toString());
    // 双波长延时截断已改为每通道独立：旧全局键 sysDelay1/sysDelay2 作为各通道迁移回退值
    const int legacyDelay1 = val("sysDelay1", 358).toInt();
    const int legacyDelay2 = val("sysDelay2", 371).toInt();
    for (int c = 0; c < 8; ++c) {
        m_spnSysDelayCh[c][0]->setValue(val(QString("sysDelayCh%1Wl1").arg(c), legacyDelay1).toInt());
        m_spnSysDelayCh[c][1]->setValue(val(QString("sysDelayCh%1Wl2").arg(c), legacyDelay2).toInt());
    }
    m_spnMaskLen->setValue(val(kKeyDbrMaskRelLen, 20).toInt());
    m_chkDbr->setChecked(val("dbr", true).toBool());
    m_chkDelayCut->setChecked(val("delayCut", true).toBool());
    m_chkImpair->setChecked(val("impair", false).toBool());
    m_spnImValue1->setValue(val("imValue1", 2000).toDouble());
    m_spnImValue2->setValue(val("imValue2", 400).toDouble());
    // 前端滤波：与上面的既有键同一 Defaults group、同一读写路径（同一 val()
    // 取值）；无历史键时回退出厂默认 true/0.4/2 + true/60.0/2。停用路的数值
    // 一并保留，不清空。
    m_chkFeHpEnable->setChecked(val(kKeyFeHpEnable, true).toBool());
    m_spnFeHpCutoffMhz->setValue(val(kKeyFeHpCutoff, 0.4).toDouble());
    m_spnFeHpOrder->setValue(val(kKeyFeHpOrder, 2).toInt());
    m_chkFeLpEnable->setChecked(val(kKeyFeLpEnable, true).toBool());
    m_spnFeLpCutoffMhz->setValue(val(kKeyFeLpCutoff, 60.0).toDouble());
    m_spnFeLpOrder->setValue(val(kKeyFeLpOrder, 2).toInt());
    s.endGroup();
    // 开关与截止/阶数控件的 disabled 联动随取值一并恢复
    syncFrontendFilterControls();
}

void RingConfigDialog::saveDefaults()
{
    if (!m_btnSaveDefault->isEnabled()) return;
    QString draftError;
    if (!validateDraft(&draftError)) {
        QMessageBox::warning(this,"参数错误",draftError); return;
    }
    QSettings s(paimageSettingsPath(), QSettings::IniFormat);
    s.beginGroup("RingConfigDialog/Defaults");
    s.setValue("block", m_spnBlock->value());
    s.setValue("shiftWL2", m_chkShiftWL2->isChecked());
    for (int c = 0; c < 8; ++c)
        s.setValue(QString("ch%1").arg(c), m_chkCh[c]->isChecked());
    s.setValue("totalAlines", m_spnTotalAlines->value());
    s.setValue("sectorStart", m_spnSectorStart->value());
    s.setValue("timeoutResetSec", m_spnTimeoutReset->value());
    s.setValue("fovMm", m_spnFovMm->value());
    s.setValue("gridMm", m_spnGridMm->value());
    s.setValue("multiRadius", m_chkRegister->isChecked());
    s.setValue("spliceMode", m_chkSplice->isChecked());
    s.setValue("spliceBlendDeg", m_spnSpliceBlend->value());
    for (int c = 0; c < 8; ++c)
        s.setValue(QString("radiusCh%1").arg(c), m_spnRadiusCh[c]->value());
    s.setValue("fovDeg", m_spnFovDeg->value());
    s.setValue("fovTheta0", m_spnFovTheta0->value());
    ring_timevar::saveSettings(s,timevarConfig());
    s.setValue("exactFbpEnabled",m_cmbAlgorithm->currentIndex()==1);
    s.setValue("exactFbpMedian",m_chkFbpMedian->isChecked());s.setValue("exactFbpInvert",m_chkFbpInvert->isChecked());
    s.setValue("exactFbpDensities",m_edtFbpDensities->text());s.setValue("exactFbpCalibration",m_edtFbpCalibration->text());
    for(const auto& key:s.childKeys())
        if(key=="apod"||key=="distWeight"||key=="minDistMm"||key.startsWith("filteredDas"))s.remove(key);
    // 显示掩膜（工作一）与其他默认参数同一次“设为默认”落盘（同一 Defaults group）
    s.setValue("displayMaskEnabled", m_chkDisplayMask->isChecked());
    s.setValue("displayMaskRadiusMm", m_spnDisplayMaskRadiusMm->value());
    writeVideoDefaults(s, videoRecordConfig());
    s.setValue("sosRadii", m_edtSosRadii->text());
    s.setValue("sosSpeeds", m_edtSosSpeeds->text());
    for (int c = 0; c < 8; ++c) {
        s.setValue(QString("sysDelayCh%1Wl1").arg(c), m_spnSysDelayCh[c][0]->value());
        s.setValue(QString("sysDelayCh%1Wl2").arg(c), m_spnSysDelayCh[c][1]->value());
    }
    s.setValue("scanOverlapAlines", m_spnScanOverlapAlines->value());
    s.setValue(kKeyDbrMaskRelLen, m_spnMaskLen->value());
    s.remove(QStringLiteral("maskLen"));
    s.setValue("dbr", m_chkDbr->isChecked());
    s.setValue("delayCut", m_chkDelayCut->isChecked());
    s.setValue("impair", m_chkImpair->isChecked());
    s.setValue("imValue1", m_spnImValue1->value());
    s.setValue("imValue2", m_spnImValue2->value());
    // 前端滤波 6 个键与其他默认参数同一次“设为默认”落盘（同一 Defaults group）
    const frontend_filter::Config feFilter = frontendFilterConfig();
    s.setValue(kKeyFeHpEnable, feFilter.hpEnable);
    s.setValue(kKeyFeHpCutoff, feFilter.hpCutoffMhz);
    s.setValue(kKeyFeHpOrder, feFilter.hpOrder);
    s.setValue(kKeyFeLpEnable, feFilter.lpEnable);
    s.setValue(kKeyFeLpCutoff, feFilter.lpCutoffMhz);
    s.setValue(kKeyFeLpOrder, feFilter.lpOrder);
    s.endGroup();
    // 物理轮次启动策略与其他默认参数同一次“设为默认”落盘（同一 Defaults group，
    // 独立 key；helper 内部自行 sync）
    RoundPolicySettings::save(s, RoundPolicySettings::Policy{
        static_cast<quint64>(m_spnStartupFilterTriggers->value()),
        m_chkDisableCountBoundary->isChecked()});
    s.sync();
}

RingReconCudaConfig RingConfigDialog::config() const
{
    RingReconCudaConfig cfg{};
    int cnt = 0;
    for (int c = 0; c < 8; ++c) {
        cfg.enabledChannels[c] = m_chkCh[c]->isChecked() ? 1 : 0;
        if (cfg.enabledChannels[c]) ++cnt;
    }
    cfg.enabledChannelCount = cnt;
    cfg.alinesPerChannelPerBlock = m_spnBlock->value();
    // 单圈总A-line数(含双波长) → 每通道每波长每圈A-line数
    cfg.alinesPerChannelPerFrame = (cnt > 0) ? m_spnTotalAlines->value() / (cnt * 2) : 0;
    cfg.alinesPerFrame = m_spnTotalAlines->value();
    // 电机联动顺、逆均固定在九点钟；手动起点仍以九点钟为零偏移。
    cfg.sectorStartDeg = ring_sector::kNineOClockDeg
        + (m_motorStartLinked ? 0.0 : m_spnSectorStart->value());
    // 重建角度步进方向位：1=正向、0=负向；电机面板输入经实机校正映射写入。
    // 无联动输入时保持默认 1，不改变原有手动重建路径。
    cfg.sectorCcw = m_motorSectorCcw;
    cfg.triggerWlOdd = 1;
    cfg.timeoutResetSec = m_spnTimeoutReset->value();

    cfg.sampDepth = m_sampDepth;
    cfg.reconDepth = cfg.sampDepth;
    cfg.alinesPerBlock = m_spnBlock->value();
    cfg.shiftWL2 = m_chkShiftWL2->isChecked() ? 1 : 0;
    cfg.daqHz = m_daqHz;
    // 多扫描半径配准：勾选配准模式时各通道使用各自半径；否则统一使用通道1半径
    cfg.multiRadius = m_chkRegister->isChecked() ? 1 : 0;
    cfg.spliceMode = (cfg.multiRadius && m_chkSplice->isChecked()) ? 1 : 0;
    cfg.spliceBlendDeg = cfg.spliceMode ? m_spnSpliceBlend->value() : 0.0;
    for (int c = 0; c < 8; ++c)
        cfg.radiusPerChannel[c] = (cfg.multiRadius ? m_spnRadiusCh[c]->value()
                                                   : m_spnRadiusCh[0]->value()) * 1e-3;
    cfg.radius = cfg.radiusPerChannel[0];   // 兼容字段：默认半径 = 通道1半径

    // 双声速模型参数（与 Handoff/Ringscan_DAS_loop_realtime_dual.m 定义一致）
    QString ignoredErr;
    if (!parseSoundSpeedModel(m_edtSosRadii->text(), m_edtSosSpeeds->text(),
                              cfg.soundSpeedRadii, &cfg.soundSpeedRadiiCount,
                              cfg.soundSpeeds, &cfg.soundSpeedsCount,
                              &ignoredErr)) {
        cfg.soundSpeedRadiiCount = -1;   // applyConfig 会拦截并给出具体错误
    }

    cfg.fov = m_spnFovMm->value() * 1e-3;
    cfg.gridSize = m_spnGridMm->value() * 1e-3;
    cfg.fovDeg = m_spnFovDeg->value();
    // 成像扇区起始角 UI 语义：0 = 9 点钟方向（标准角度 180°），正值逆时针
    cfg.fovTheta0Deg = 180.0 + m_spnFovTheta0->value();
    cfg.interpolation = 0;   // 固定 linear（DAS 分数采样点插值）
    cfg.dbrSigRemove = m_chkDbr->isChecked() ? 1 : 0;
    cfg.maskLength = m_spnMaskLen->value();
    cfg.delayCut = m_chkDelayCut->isChecked() ? 1 : 0;
    cfg.singalImpair = m_chkImpair->isChecked() ? 1 : 0;
    cfg.imValue[0] = m_spnImValue1->value();
    cfg.imValue[1] = m_spnImValue2->value();
    // C 结构体中的 sysDelay[2] 保留为通道1值（兼容旧协议/离线工具）；
    // 实时链路的每通道双波长延时由 sysDelayPerChannel() 随配置一并下发。
    cfg.sysDelay[0] = m_spnSysDelayCh[0][0]->value();
    cfg.sysDelay[1] = m_spnSysDelayCh[0][1]->value();
    return cfg;
}

RingTimevarLowpassConfig RingConfigDialog::timevarConfig() const
{
    auto c=m_timevarDraft;
    c.enabled=m_chkTimevar->isChecked();
    return c;
}
void RingConfigDialog::setTimevarDraft(const RingTimevarLowpassConfig& c)
{
    m_timevarDraft=c;
    // Keep exact loaded doubles until the user edits a field; spinbox display
    // precision must not silently quantize a saved runtime configuration.
    const QSignalBlocker maxBlock(m_spnTimevarMax),minBlock(m_spnTimevarMin);
    const QSignalBlocker p1Block(m_spnTimevarP1),p2Block(m_spnTimevarP2);
    m_chkTimevar->setChecked(c.enabled);
    m_spnTimevarMax->setValue(c.fcMaxMhz); m_spnTimevarMin->setValue(c.fcMinMhz);
    m_spnTimevarP1->setValue(c.p1); m_spnTimevarP2->setValue(c.p2);
    m_spnTimevarMax->setEnabled(c.enabled); m_spnTimevarMin->setEnabled(c.enabled);
    m_spnTimevarP1->setEnabled(c.enabled); m_spnTimevarP2->setEnabled(c.enabled);
}
quint32 RingConfigDialog::draftChannelMask() const
{
    quint32 mask = 0;
    for (int i = 0; i < 8; ++i)
        if (m_chkCh[i]->isChecked()) mask |= 1u << i;
    return mask;
}

void RingConfigDialog::captureAcceptedWidgets()
{
    // Retain editable widget values, not derived CUDA fields: for example,
    // a disabled channel's own radius cannot be recovered from the aliased
    // radius in the accepted config. All these editors live with the tabs.
    m_restoreAcceptedWidgets.clear();
    for (auto* w : m_configTabs->findChildren<QCheckBox*>())
        m_restoreAcceptedWidgets.push_back([w,value=w->isChecked()] { w->setChecked(value); });
    for (auto* w : m_configTabs->findChildren<QComboBox*>())
        m_restoreAcceptedWidgets.push_back([w,value=w->currentIndex()] { w->setCurrentIndex(value); });
    for (auto* w : m_configTabs->findChildren<QSpinBox*>())
        m_restoreAcceptedWidgets.push_back([w,value=w->value()] { w->setValue(value); });
    for (auto* w : m_configTabs->findChildren<QDoubleSpinBox*>())
        m_restoreAcceptedWidgets.push_back([w,value=w->value()] { w->setValue(value); });
    for (auto* w : m_configTabs->findChildren<QLineEdit*>())
        if (!qobject_cast<QAbstractSpinBox*>(w->parentWidget()))
            m_restoreAcceptedWidgets.push_back([w,value=w->text()] { w->setText(value); });
}

void RingConfigDialog::reject()
{
    // Reopening and applying one unrelated field must not resurrect a
    // canceled draft. Keep exact advanced filter values and independently
    // applied display-mask preferences.
    for (const auto& restore : m_restoreAcceptedWidgets) restore();
    if (m_restoreAppliedRounds) m_restoreAppliedRounds();
    setTimevarDraft(m_timevarAccepted);
    m_chkDisplayMask->setChecked(m_displayMaskAccepted);
    m_spnDisplayMaskRadiusMm->setValue(m_displayMaskRadiusAccepted);
    QDialog::reject();
}
void RingConfigDialog::editTimevarAdvanced()
{
    QDialog dlg(this); dlg.setWindowTitle("时变低通高级参数");
    dlg.setObjectName("timevarAdvancedDialog");
    auto *layout=new QFormLayout(&dlg);
    auto *window=new QSpinBox; window->setRange(2,ring_timevar::maxFftLength);
    window->setObjectName("timevarWindowLength"); window->setValue(m_timevarDraft.windowLength);
    auto *overlap=new QDoubleSpinBox; overlap->setDecimals(12); overlap->setRange(0,0.999999999999);
    overlap->setObjectName("timevarOverlapRatio"); overlap->setValue(m_timevarDraft.overlapRatio);
    const double displayedOverlap=overlap->value();
    auto *automatic=new QCheckBox("自动"); automatic->setObjectName("timevarFftAuto");
    automatic->setChecked(m_timevarDraft.fftLength==0);
    auto *fft=new QSpinBox; fft->setRange(2,ring_timevar::maxFftLength);
    fft->setObjectName("timevarFftLength");
    fft->setValue(m_timevarDraft.fftLength?m_timevarDraft.fftLength:ring_timevar::fftLength(m_timevarDraft));
    fft->setEnabled(!automatic->isChecked());
    connect(automatic,&QCheckBox::toggled,fft,[fft](bool on){fft->setEnabled(!on);});
    auto *fftRow=new QHBoxLayout; fftRow->addWidget(automatic); fftRow->addWidget(fft);
    auto *order=new QDoubleSpinBox; order->setDecimals(9); order->setRange(.000000001,1e9);
    order->setObjectName("timevarFilterOrder"); order->setValue(m_timevarDraft.filterOrder);
    const double displayedOrder=order->value();
    auto *transition=new QComboBox; transition->addItems({"smoothstep","linear"});
    transition->setObjectName("timevarTransition"); transition->setCurrentText(QString::fromStdString(m_timevarDraft.transition));
    layout->addRow("WindowLength",window); layout->addRow("OverlapRatio",overlap);
    layout->addRow("FFTLength",fftRow); layout->addRow("FilterOrder",order); layout->addRow("Transition",transition);
    auto *buttons=new QDialogButtonBox(QDialogButtonBox::Ok|QDialogButtonBox::Cancel);
    layout->addRow(buttons);
    connect(buttons,&QDialogButtonBox::rejected,&dlg,&QDialog::reject);
    connect(buttons,&QDialogButtonBox::accepted,&dlg,[&] {
        auto c=timevarConfig(); c.windowLength=window->value();
        if(overlap->value()!=displayedOverlap)c.overlapRatio=overlap->value();
        c.fftLength=automatic->isChecked()?0:fft->value();
        if(order->value()!=displayedOrder)c.filterOrder=order->value();
        c.transition=transition->currentText().toStdString();
        std::string e;
        if(!ring_timevar::validate(c,m_daqHz,m_sampDepth,&e)) {
            QMessageBox::warning(&dlg,"参数错误",QString::fromStdString(e)); return;
        }
        m_timevarDraft=c; dlg.accept();
    });
    dlg.exec();
}

bool RingConfigDialog::validateDraft(QString* error) const
{
    double radii[8], speeds[8]; int nr, ns;
    if (!parseSoundSpeedModel(m_edtSosRadii->text(), m_edtSosSpeeds->text(), radii, &nr, speeds, &ns, error))
        return false;
    return validateMeasurementConfig(captureDraft(), error);
}

bool RingConfigDialog::validateMeasurementConfig(const MeasurementConfig& request, QString* error) const
{
    const auto fail = [&](const QString& message) { if (error) *error = message; return false; };
    const auto& cfg = request.ring;
    const int channels = int(std::count_if(std::begin(cfg.enabledChannels), std::end(cfg.enabledChannels),
                                          [](int enabled) { return enabled != 0; }));
    if (!channels || channels != cfg.enabledChannelCount)
        return fail(QStringLiteral("请至少勾选一个通道"));
    if (!AcquisitionRoundPlan::validOverlap(cfg.alinesPerFrame, channels, request.scanOverlapAlines))
        return fail(QStringLiteral("扫描重叠区域须为 %1 的非负整数倍且合计不能超过 INT_MAX").arg(2 * channels));
    if (!paimage::evenRingBlock(cfg.alinesPerChannelPerBlock))
        return fail(QStringLiteral("每通道每块 A-line 数须为正偶数"));
    const int total = cfg.alinesPerFrame, block = cfg.alinesPerChannelPerBlock / 2;
    if (total % (channels * 2) || total / (channels * 2) < 2 ||
        total / (channels * 2) % block)
        return fail(QStringLiteral("单圈 A-line 数与通道、波长或块数不匹配"));
    if (cfg.soundSpeedRadiiCount < 0)
        return fail(QStringLiteral("声速或半径设置无效，请在成像参数中检查并应用"));
    const auto fe = frontend_filter::validate(request.frontend);
    if (fe != frontend_filter::Validation::Ok)
        return fail(QString::fromUtf8(frontend_filter::validationMessage(fe)));
    if (cfg.dbrSigRemove) {
        for (int c = 0; c < 8; ++c) {
            if (!cfg.enabledChannels[c]) continue;
            for (int w = 0; w < 2; ++w) {
                const int delay = request.delays[c][w];
                if (delay < 1 || delay > cfg.sampDepth)
                    return fail(QStringLiteral("%1 波长%2 的延时须在 1 到 %3 点之间")
                                    .arg(ChannelNaming::channelShortName(c)).arg(w + 1).arg(cfg.sampDepth));
                if (std::int64_t(delay) - 1 + cfg.maskLength >= cfg.sampDepth)
                    return fail(QStringLiteral("%1 波长%2 的 DBR 遮盖将导致整条 A-line 全零")
                                    .arg(ChannelNaming::channelShortName(c)).arg(w + 1));
            }
        }
    }
    std::string message;
    if (!ring_timevar::validate(request.timevar,cfg.daqHz,cfg.sampDepth,&message) ||
        !ring_sample_window::validate(cfg.sampDepth,cfg.delayCut != 0,request.delays,cfg.enabledChannels,&message,cfg.dbrSigRemove != 0))
        return fail(QString::fromStdString(message));
    return ring_fbp_settings::validate(request.fbp, cfg, request.delays, error);
}

void RingConfigDialog::sysDelayPerChannel(int out[8][2]) const
{
    for (int c = 0; c < 8; ++c)
        for (int w = 0; w < 2; ++w)
            out[c][w] = m_spnSysDelayCh[c][w]->value();
}

bool RingConfigDialog::MeasurementConfig::operator==(const MeasurementConfig& other) const
{
    // Compare the fields populated by config() and the immutable imaging request.
    const auto fields = [](const RingReconCudaConfig& c) {
        return std::tie(c.sampDepth, c.reconDepth, c.daqHz, c.radius, c.multiRadius,
            c.spliceMode, c.spliceBlendDeg, c.shiftWL2, c.alinesPerFrame, c.alinesPerBlock,
            c.enabledChannelCount, c.alinesPerChannelPerBlock, c.alinesPerChannelPerFrame,
            c.sectorStartDeg, c.sectorCcw, c.triggerWlOdd, c.timeoutResetSec,
            c.soundSpeedRadiiCount, c.soundSpeedsCount, c.fov, c.gridSize, c.fovDeg,
            c.fovTheta0Deg, c.interpolation, c.dbrSigRemove, c.maskLength, c.singalImpair, c.delayCut);
    };
    const auto equalArray = [](const auto& a, const auto& b) {
        return std::equal(std::begin(a), std::end(a), std::begin(b));
    };
    if (scanOverlapAlines != other.scanOverlapAlines || fields(ring) != fields(other.ring) ||
        !equalArray(ring.enabledChannels, other.ring.enabledChannels) ||
        !equalArray(ring.radiusPerChannel, other.ring.radiusPerChannel) ||
        !equalArray(ring.soundSpeedRadii, other.ring.soundSpeedRadii) ||
        !equalArray(ring.soundSpeeds, other.ring.soundSpeeds) ||
        !equalArray(ring.imValue, other.ring.imValue) ||
        !equalArray(ring.sysDelay, other.ring.sysDelay) ||
        startupFilterCount != other.startupFilterCount ||
        disableCountBoundary != other.disableCountBoundary || frontend != other.frontend)
        return false;
    for (int channel = 0; channel < 8; ++channel) {
        if (!equalArray(delays[channel], other.delays[channel])) return false;
    }
    return ring_timevar::toJson(timevar) == ring_timevar::toJson(other.timevar) &&
           ring_fbp_settings::toJson(fbp) == ring_fbp_settings::toJson(other.fbp);
}

RingConfigDialog::MeasurementConfig RingConfigDialog::captureDraft() const
{
    MeasurementConfig requested{config(), timevarConfig(), fbpSettings(), {},
        startupFilterTriggerCount(), disableCountBoundary(), frontendFilterConfig()};
    requested.scanOverlapAlines = m_spnScanOverlapAlines->value();
    sysDelayPerChannel(requested.delays);
    return requested;
}

bool RingConfigDialog::applyConfig(QString *error)
{
    if (error) error->clear();
    if (!m_btnApply->isEnabled()) {
        if (error) *error = QStringLiteral("请先取消勾选实时成像");
        return false;
    }
    const auto rejectConfig = [this, error](const QString& message) {
        if (error) *error = message;
        else QMessageBox::warning(this, QStringLiteral("参数错误"), message);
        return false;
    };
    // Apply takes two projections. No service, GPU or block validation is
    // required to publish a valid raw cadence. Cancel restores these controls
    // even if the independently accepted imaging request is still the old one.
    auto requested = captureDraft();
    const int total = requested.ring.alinesPerFrame;
    const int overlap = requested.scanOverlapAlines;
    const int channels = requested.ring.enabledChannelCount;
    if (channels && !AcquisitionRoundPlan::validOverlap(total, channels, overlap))
        return rejectConfig(QStringLiteral("扫描重叠区域须为 %1 的非负整数倍且合计不能超过 INT_MAX").arg(2 * channels));
    const auto plan = AcquisitionRoundPlan::ring(total,
        requested.ring.enabledChannelCount, requested.startupFilterCount,
        requested.disableCountBoundary, m_spnTimeoutReset->value(), overlap);
    if (!plan.hasGeometry() || !std::isfinite(plan.timeoutSec) || plan.timeoutSec < 0)
        return rejectConfig(QStringLiteral("单圈 A-line 数与通道数不匹配或超时值无效"));
    m_restoreAppliedRounds = [this, plan, total, overlap, mask=draftChannelMask()] {
        m_spnTotalAlines->setValue(total);
        m_spnScanOverlapAlines->setValue(overlap);
        for (int i=0; i<8; ++i) m_chkCh[i]->setChecked(mask & (1u<<i));
        m_spnStartupFilterTriggers->setValue(int(plan.startupControls));
        m_chkDisableCountBoundary->setChecked(plan.disableCount);
        m_spnTimeoutReset->setValue(plan.timeoutSec);
    };
    m_rawOnlyApply = true;
    emit acquisitionRoundsApplied(plan);
    const auto imageError = [&](const QString& reason) {
        return rejectConfig(QStringLiteral("分轮设置已接收，成像设置未应用：") + reason);
    };
    QString draftError;
    if (!m_controller) return imageError(QStringLiteral("成像服务未初始化"));
    if (!validateDraft(&draftError)) return imageError(draftError);
    // An unchecked UI is editable even with a closing/retained service.
    // An Apply then changes only the accepted request, not live resources.
    const bool defer = m_controller->hasActiveService() ||
                       m_controller->isStopping();
    if (!defer && !activateMeasurementConfig(requested, &draftError))
        return imageError(draftError);

    m_acceptedOffset = m_spnSectorStart->value();
    m_requestedMeasurementConfig = requested;
    if (!defer) m_preparedImagingConfig = requested;
    m_hasExplicitImagingApply = true;
    m_acceptedChannels = ChannelNaming::selectionMask(requested.ring.enabledChannels);
    emit imagingChannelsAccepted(m_acceptedChannels);
    m_rawOnlyApply = false;
    m_measurementConfigPending = defer;
    m_timevarAccepted = requested.timevar;
    captureAcceptedWidgets();
    m_displayMaskAccepted = m_chkDisplayMask->isChecked();
    m_displayMaskRadiusAccepted = m_spnDisplayMaskRadiusMm->value();
    applyDisplayMask();
    applyVideoRecordConfig();
    return true;
}

bool RingConfigDialog::activateMeasurementConfig(const MeasurementConfig &requested,
                                                 QString *error)
{
    if (!m_controller->configureRing(requested.ring, requested.timevar,
                                     requested.delays, requested.fbp, requested.scanOverlapAlines)) {
        if (error) *error = QStringLiteral("成像服务拒绝联动配置，保留当前配置");
        return false;
    }
    return true;
}

bool RingConfigDialog::prepareImaging(int addressableSlots,
                                     frontend_filter::Config& frontend, QString *error)
{
    if (error) error->clear();
    if (!m_controller || m_controller->isStopping()) {
        if (error) *error = QStringLiteral("成像服务仍在停止");
        return false;
    }
    // Checkbox and motor events never apply an editable draft, regardless of
    // whether raw capture is active. Only Apply/OK replace the full snapshot.
    if (!m_requestedMeasurementConfig) {
        if (error) *error = QStringLiteral("请先应用成像参数");
        return false;
    }
    auto requested = *m_requestedMeasurementConfig;
    requested.ring.daqHz = m_daqHz;
    requested.ring.sampDepth = m_sampDepth;
    requested.ring.reconDepth = m_sampDepth;
    requested.ring.sectorCcw = m_motorSectorCcw;
    requested.ring.sectorStartDeg = m_motorStartLinked ? ring_sector::kNineOClockDeg : acceptedManualOrigin();

    if (!validateMeasurementConfig(requested, error)) return false;
    const auto mask = ChannelNaming::selectionMask(requested.ring.enabledChannels);
    if (addressableSlots > 0) {
        const auto missing = mask & ~ChannelNaming::addressableMask(addressableSlots);
        if (missing) {
            if (error) *error = QStringLiteral("监听缺少所选通道：%1").arg(ChannelNaming::maskNames(missing));
            return false;
        }
    }
    const auto& active = m_controller->ringConfig();
    const bool sameInstance = m_controller->isRingMode() &&
        m_preparedImagingConfig && *m_preparedImagingConfig == requested &&
        ChannelNaming::selectionMask(active.enabledChannels) == mask &&
        active.sampDepth == requested.ring.sampDepth && active.daqHz == requested.ring.daqHz;
    if (!sameInstance && !activateMeasurementConfig(requested, error)) return false;
    m_preparedImagingConfig = requested;
    m_measurementConfigPending = false;
    frontend = requested.frontend;
    applyDisplayMask();
    return true;
}

void RingConfigDialog::applyDisplayMask()
{
    emit displayMaskChanged(m_displayMaskAccepted, m_displayMaskRadiusAccepted);
}

quint64 RingConfigDialog::startupFilterTriggerCount() const
{
    return static_cast<quint64>(m_spnStartupFilterTriggers->value());
}

// ══ 电机参数联动（LabVIEW → 本程序）：读取/校验/写入接口 ══

bool RingConfigDialog::applyMotorScanDirection(bool ccw, QString *error)
{
    if (isVisible()) {
        if (error) *error = QStringLiteral("参数窗口正在编辑，关闭后应用电机方向");
        return false;
    }
    m_motorSectorCcw = ccw ? 0 : 1; // 实机校正：顺时针为正向
    m_motorStartLinked = true;
    // Forward only motor direction/origin through the existing round latch,
    // even while idle. This must never consume or validate an unrelated draft.
    if (m_controller && m_controller->isRingMode())
        m_controller->applyMotorRingDirection(m_motorSectorCcw, true);
    if (error) error->clear();
    return true;
}

void RingConfigDialog::setMotorScanLinkageStatus(const QString &status)
{
    if (m_lblMotorLinkage)
        m_lblMotorLinkage->setText(status);
}

void RingConfigDialog::setMotorScanParamsFile(const QString &path)
{
    m_motorParamsFile = path;
    m_btnMotorParamsFile->setToolTip(QStringLiteral("当前参数文件：\n%1").arg(path));
    m_lblMotorLinkage->setToolTip(path);
}

bool RingConfigDialog::disableCountBoundary() const
{
    return m_chkDisableCountBoundary->isChecked();
}

frontend_filter::Config RingConfigDialog::frontendFilterConfig() const
{
    frontend_filter::Config cfg;
    cfg.hpEnable    = m_chkFeHpEnable->isChecked();
    cfg.hpCutoffMhz = m_spnFeHpCutoffMhz->value();
    cfg.hpOrder     = m_spnFeHpOrder->value();
    cfg.lpEnable    = m_chkFeLpEnable->isChecked();
    cfg.lpCutoffMhz = m_spnFeLpCutoffMhz->value();
    cfg.lpOrder     = m_spnFeLpOrder->value();
    return cfg;
}

void RingConfigDialog::syncFrontendFilterControls()
{
    const bool hp = m_chkFeHpEnable->isChecked();
    m_spnFeHpCutoffMhz->setEnabled(hp);
    m_spnFeHpOrder->setEnabled(hp);
    const bool lp = m_chkFeLpEnable->isChecked();
    m_spnFeLpCutoffMhz->setEnabled(lp);
    m_spnFeLpOrder->setEnabled(lp);
}

frontend_filter::Config RingConfigDialog::loadFrontendFilterDefaults()
{
    frontend_filter::Config cfg;   // 出厂默认：true/0.4/2 + true/60.0/2
    QSettings s(paimageSettingsPath(), QSettings::IniFormat);
    s.beginGroup(QStringLiteral("RingConfigDialog/Defaults"));
    auto val = [&s](const QString &k, const QVariant &dflt) {
        return s.contains(k) ? s.value(k) : dflt;
    };
    cfg.hpEnable    = val(kKeyFeHpEnable, true).toBool();
    cfg.hpCutoffMhz = val(kKeyFeHpCutoff, 0.4).toDouble();
    cfg.hpOrder     = val(kKeyFeHpOrder, 2).toInt();
    cfg.lpEnable    = val(kKeyFeLpEnable, true).toBool();
    cfg.lpCutoffMhz = val(kKeyFeLpCutoff, 60.0).toDouble();
    cfg.lpOrder     = val(kKeyFeLpOrder, 2).toInt();
    s.endGroup();
    return cfg;
}

RingVideoConfig RingConfigDialog::loadVideoRecordDefaults()
{
    QSettings settings(paimageSettingsPath(), QSettings::IniFormat);
    settings.beginGroup(QStringLiteral("RingConfigDialog/Defaults"));
    return readVideoDefaults(settings);
}

RingVideoConfig RingConfigDialog::videoRecordConfig() const
{
    return {m_chkVideoRecord->isChecked(), m_cmbVideoResolution->currentData().toInt(),
            m_cmbVideoFps->currentData().toInt()};
}

void RingConfigDialog::setVideoRecordDraft(const RingVideoConfig& config)
{
    m_chkVideoRecord->setChecked(config.enabled);
    m_cmbVideoResolution->setCurrentIndex(m_cmbVideoResolution->findData(config.resolution));
    m_cmbVideoFps->setCurrentIndex(m_cmbVideoFps->findData(config.fps));
    m_cmbVideoResolution->setEnabled(config.enabled);
    m_cmbVideoFps->setEnabled(config.enabled);
}

void RingConfigDialog::applyVideoRecordConfig()
{
    m_videoRecordAccepted = videoRecordConfig();
    emit videoRecordConfigChanged(m_videoRecordAccepted);
}

void RingConfigDialog::setEditingLocked(bool locked)
{
    // Lock the editing surface only. Cancelling and the internal validated
    // configure path do not depend on user interface enablement.
    m_configTabs->setEnabled(!locked);
    for (auto* button : {m_btnApply, m_btnOk, m_btnSaveDefault, m_btnRestore})
        button->setEnabled(!locked);
}

void RingConfigDialog::showEvent(QShowEvent *event)
{
    QDialog::showEvent(event);
    QSettings s(paimageSettingsPath(), QSettings::IniFormat);
    const QSize saved = s.value("RingConfigDialog/Size").toSize();
    if (saved.isValid() && saved.width() >= 500 && saved.height() >= 450)
        resize(saved);
}

void RingConfigDialog::hideEvent(QHideEvent *event)
{
    QSettings s(paimageSettingsPath(), QSettings::IniFormat);
    s.setValue("RingConfigDialog/Size", size());
    s.sync();
    QDialog::hideEvent(event);
}

RingFbpSettings RingConfigDialog::fbpSettings() const {
    RingFbpSettings s;s.enabled=m_cmbAlgorithm->currentIndex()==1;s.median=m_chkFbpMedian->isChecked();
    s.invert=m_chkFbpInvert->isChecked();s.calibrationFile=m_edtFbpCalibration->text().trimmed();
    auto vals=m_edtFbpDensities->text().split(QRegularExpression("[,;\\s]+"),Qt::SkipEmptyParts);
    for(int i=0;i<8;++i){bool ok=false;double v=i<vals.size()?vals[i].toDouble(&ok):1100;s.densities[i]=(i>=vals.size()||ok)?v:-1;}
    if(vals.isEmpty()||vals.size()>8||vals.size()<config().soundSpeedRadiiCount+1)s.densities[0]=-1;
    return s;
}

void RingConfigDialog::setExternalFileEnabled(bool enabled)
{
    m_btnMotorParamsFile->setEnabled(enabled);
}

void RingConfigDialog::setPlanGeometry(bool linked, int direction)
{
    m_motorStartLinked = linked;
    m_motorSectorCcw = direction;
    m_spnSectorStart->setEnabled(!linked);
    if (m_controller && m_controller->isRingMode())
        m_controller->applyPlanGeometry(direction, linked ? ring_sector::kNineOClockDeg : acceptedManualOrigin());
}
