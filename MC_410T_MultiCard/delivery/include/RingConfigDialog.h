#pragma once

#include <QDialog>
#include <optional>
#include <functional>
#include <vector>
#include "Constants.h"
#include "AcqConfig.h"
#include "FrontendFilter.h"
#include "RingTimevarLowpassConfig.h"
#include "RingFbpSettings.h"
#include "RingVideoConfig.h"
#include "ring_recon_cuda.h"

class ImagingController;
class QSpinBox;
class QDoubleSpinBox;
class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QPushButton;
class QTabWidget;
class QGroupBox;

// 环形扫描参数设定窗口（工作三：替代原环形扫描控制台）
// “扫描参数”选项卡：采集与数据格式（采样率/采样深度只读，来源与线性一致）
//                   + 通道勾选与扇区（单圈总A线数 → 每通道每波长换算）
// “重建参数”选项卡：成像网格与DAS + 声速模型 + 预处理 + 显示
// 窗口尺寸与底部按钮栏（恢复默认/应用/取消/确定）与线性参数设定窗口保持一致。
class RingConfigDialog : public QDialog
{
    Q_OBJECT
public:
    explicit RingConfigDialog(ImagingController *controller, QWidget *parent = nullptr);

    // 同步线性/采集侧参数：采样率与采样深度只读显示（来源与线性扫描一致）
    void setAcquisitionParams(double sampleIntervalNs, int acqTimeNs);

    RingReconCudaConfig config() const;   // 当前控件值（含换算后的每通道每波长每圈A线数）
    RingTimevarLowpassConfig timevarConfig() const; // 环形重建增强配置（独立于 CUDA ABI）
    RingFbpSettings fbpSettings() const;
    void sysDelayPerChannel(int out[8][2]) const;   // 每通道双波长延时截断（[通道][波长]）
    bool applyConfig(QString *error = nullptr); // 自动联动传入 error 时不弹出模态窗口
    bool applyMotorScanDirection(bool ccw, QString *error);
    double acceptedManualOrigin() const { return 180.0 + m_acceptedOffset; }
    bool motorLinked() const { return m_motorStartLinked; }
    void setExternalFileEnabled(bool enabled);
    void setPlanGeometry(bool linked, int direction);
    int requestedMotorSectorCcw() const { return m_motorSectorCcw; }
    quint32 draftChannelMask() const;
    quint32 acceptedChannelMask() const { return m_acceptedChannels; }
    bool hasPendingMeasurementConfig() const { return m_measurementConfigPending || m_rawOnlyApply; }
    // Only the imaging request uses this entry. A frozen source contract is
    // read-only; mismatches reject imaging without touching acquisition.
    bool prepareImaging(int addressableSlots,
                        frontend_filter::Config& frontend, QString *error);

    // 物理轮次启动策略控件当前值（Session B；持久化见 RoundPolicySettings）
    quint64 startupFilterTriggerCount() const;
    bool    disableCountBoundary() const;

    // 前端滤波（逐 A-line 零相位）控件当前值。与重建配置完全独立：只经
    // MainWindow -> NetworkController 下发到 Frontend Preprocessing 配置，
    // 不写入 RingReconCudaConfig / ImagingSvc / ring_recon 的任何配置或 JSON。
    frontend_filter::Config frontendFilterConfig() const;
    // 同组 QSettings（paimageSettingsPath()+IniFormat）的 RingConfigDialog/Defaults
    // group 中读取已保存的前端滤波默认值。MainWindow 在弹窗尚未 lazy-create 时
    // 也经由此处取得同一份持久化值；无历史键时回退出厂默认。
    static frontend_filter::Config loadFrontendFilterDefaults();
    static RingVideoConfig loadVideoRecordDefaults();
    void setEditingLocked(bool locked);

    // ══ 电机参数联动（LabVIEW → 本程序，只读消费端见 MotorScanLinkage）══
    // 联动状态行（“电机联动”标签文本；未联动/已联动/拒绝原因）。
    void setMotorScanLinkageStatus(const QString &status);
    void setMotorScanParamsFile(const QString &path);

signals:
    void imagingChannelsAccepted(quint32 mask);
    void acquisitionRoundsApplied(const AcquisitionRoundPlan& plan);
    void motorScanParamsFileSelected(const QString &path);
    // applyConfig 成功后发出显示掩膜参数（工作一）。仅显示层：不写
    // RingReconCudaConfig / 不进 ring JSON / ImagingSvc；MainWindow 持有最新值
    // 并转发给 ImagingDisplayWindow::setDisplayMask（窗口未创建则缓存）。
    void displayMaskChanged(bool enabled, double radiusMm);
    void videoRecordConfigChanged(const RingVideoConfig& config);

protected:
    void showEvent(QShowEvent *event) override;   // 每次显示时套用记忆的大小
    void hideEvent(QHideEvent *event) override;   // 记忆上次关闭前的大小

private:
    void buildUi();
    void restoreDefaults();               // 恢复默认参数（底部“恢复默认”按钮）
    void saveDefaults();                  // 将当前参数保存为默认（底部“设为默认”按钮）
    // 前端滤波：启停开关与该路截止/阶数控件的 disabled 联动（数值保留不清空）。
    void syncFrontendFilterControls();
    RingVideoConfig videoRecordConfig() const;
    void setVideoRecordDraft(const RingVideoConfig& config);
    void applyVideoRecordConfig();

    ImagingController *m_controller;

    int    m_sampDepth = 4000;   // 采样深度只读值（点/A-line，与线性采集一致）
    bool m_acquisitionKnown = false;
    double m_daqHz = FPGA_ADC_FREQ_HZ;   // 采样率只读值（Hz，真实采集固定 250 MHz）
    int    m_motorSectorCcw = 1;  // 重建方向位：1=正角步进、0=负角步进；不等同面板文字
    // 方向联动已应用时，两种方向均固定从九点钟开始；否则使用手动偏移。
    double m_acceptedOffset = 0;
    bool   m_motorStartLinked = false;
    QString m_motorParamsFile;
    QPushButton *m_btnMotorParamsFile = nullptr;

    // 扫描参数
    QSpinBox        *m_spnBlock;
    QLabel          *m_lblSampDepth;      // 只读（来源：采集时间/采样间隔，与线性一致）
    QCheckBox       *m_chkShiftWL2;
    QLabel          *m_lblDaqHz;          // 只读（来源：采样间隔，与线性一致）
    QCheckBox       *m_chkCh[8];
    QCheckBox       *m_chkRegister;      // 配准模式：多扫描半径重建（勾选=各通道各自半径）
    QCheckBox       *m_chkSplice;        // 拼接模式：各通道只反投影到各自扇区（仅配准模式可用）
    QDoubleSpinBox  *m_spnSpliceBlend;   // 拼接羽化宽度（°，0=硬切；仅拼接模式可用）
    QDoubleSpinBox  *m_spnRadiusCh[8];   // 每通道重建半径(mm)，勾选通道生效可写
    QSpinBox        *m_spnSysDelayCh[8][2]; // 每通道双波长延时截断：[ch][0]=wl1(532nm)，[ch][1]=wl2(1064nm)
    QSpinBox        *m_spnScanOverlapAlines;
    QSpinBox        *m_spnTotalAlines;    // 单圈总A线数（含双波长）
    QLabel          *m_lblMotorLinkage;   // 电机联动状态行（LabVIEW 参数文件消费状态）
    QDoubleSpinBox  *m_spnSectorStart;
    QDoubleSpinBox  *m_spnTimeoutReset;   // 超时重置（秒，0=关闭）
    // 物理轮次启动策略（Session B）：持久化于 RingConfigDialog/Defaults，
    // 经 RoundPolicySettings 读写；普通应用/确定后用于下次采集，活动采集不变
    QSpinBox        *m_spnStartupFilterTriggers;  // 启动过滤触发数（distinct physical trigger，0=不过滤）
    QCheckBox       *m_chkDisableCountBoundary;   // 禁用计数重置（勾选后仅超时为轮次边界）
    // 前端滤波（逐 A-line 零相位）：持久化于 RingConfigDialog/Defaults（键
    // feHpEnable / feHpCutoffMhz / feHpOrder / feLpEnable / feLpCutoffMhz /
    // feLpOrder），由成像请求安装对应的前端系数。
    QCheckBox       *m_chkFeHpEnable;      // 启用高通
    QDoubleSpinBox  *m_spnFeHpCutoffMhz;   // 高通截止(MHz)
    QSpinBox        *m_spnFeHpOrder;       // 高通阶数
    QCheckBox       *m_chkFeLpEnable;      // 启用低通
    QDoubleSpinBox  *m_spnFeLpCutoffMhz;   // 低通截止(MHz)
    QSpinBox        *m_spnFeLpOrder;       // 低通阶数

    // 重建参数
    QDoubleSpinBox  *m_spnFovMm;
    QDoubleSpinBox  *m_spnGridMm;
    QDoubleSpinBox  *m_spnFovDeg;
    QDoubleSpinBox  *m_spnFovTheta0;
    QCheckBox *m_chkTimevar;
    QPushButton *m_btnTimevarAdvanced;
    QDoubleSpinBox *m_spnTimevarMax, *m_spnTimevarMin;
    QSpinBox *m_spnTimevarP1, *m_spnTimevarP2;
    RingTimevarLowpassConfig m_timevarDraft;
    RingTimevarLowpassConfig m_timevarAccepted;
    QComboBox *m_cmbAlgorithm;
    QCheckBox *m_chkFbpMedian;
    QCheckBox *m_chkFbpInvert;
    QLineEdit *m_edtFbpDensities;
    QLineEdit *m_edtFbpCalibration;
    // Widgets are fixed children of m_configTabs for the dialog lifetime.
    std::vector<std::function<void()>> m_restoreAcceptedWidgets;
    void captureAcceptedWidgets();
    std::function<void()> m_restoreAppliedRounds;
    void setTimevarDraft(const RingTimevarLowpassConfig&);
    void editTimevarAdvanced();
    bool validateDraft(QString* error) const;

    struct MeasurementConfig {
        RingReconCudaConfig ring;
        RingTimevarLowpassConfig timevar;
        RingFbpSettings fbp;
        int delays[8][2];
        quint64 startupFilterCount;
        bool disableCountBoundary;
        frontend_filter::Config frontend;
        int scanOverlapAlines = 0;
        bool operator==(const MeasurementConfig& other) const;
    };
    MeasurementConfig captureDraft() const;
    bool validateMeasurementConfig(const MeasurementConfig& config, QString *error) const;
    bool activateMeasurementConfig(const MeasurementConfig &config, QString *error);
    void applyDisplayMask();
    std::optional<MeasurementConfig> m_requestedMeasurementConfig;
    std::optional<MeasurementConfig> m_preparedImagingConfig;
    bool m_measurementConfigPending = false;
    bool m_rawOnlyApply = false;
    bool m_hasExplicitImagingApply = false;
    bool m_displayMaskAccepted = false;
    double m_displayMaskRadiusAccepted = 6.57;
    quint32 m_acceptedChannels = 0;
public slots:
    void reject() override;
private:
    // 显示掩膜（工作一）：仅显示层参数，不入 RingReconCudaConfig/JSON/ImagingSvc；
    // 持久化于 RingConfigDialog/Defaults（displayMaskEnabled / displayMaskRadiusMm），
    // Apply/OK 成功后经 displayMaskChanged 下发（MainWindow → 显示窗口）。
    QDoubleSpinBox  *m_spnDisplayMaskRadiusMm;   // 显示掩膜半径(mm)，默认 6.57（环阵半径）
    QCheckBox       *m_chkDisplayMask;           // 启用显示掩膜（默认不勾=与现状一致）
    QCheckBox *m_chkVideoRecord = nullptr;
    QComboBox *m_cmbVideoResolution = nullptr;
    QComboBox *m_cmbVideoFps = nullptr;
    RingVideoConfig m_videoRecordAccepted;
    QTabWidget *m_configTabs = nullptr;
    QLineEdit       *m_edtSosRadii;    // 分层声速边界 [mm]（空/0=单一声速，多个用逗号分隔）
    QLineEdit       *m_edtSosSpeeds;   // 各层声速 [m/s]（元素数=边界数+1，逗号分隔）
    QSpinBox        *m_spnMaskLen;
    QCheckBox       *m_chkDbr;
    QCheckBox       *m_chkDelayCut;
    QCheckBox       *m_chkImpair;
    QDoubleSpinBox  *m_spnImValue1;
    QDoubleSpinBox  *m_spnImValue2;

    QPushButton     *m_btnSaveDefault;
    QPushButton     *m_btnRestore;
    QPushButton     *m_btnApply;
    QPushButton     *m_btnOk;
    QPushButton     *m_btnCancel;
};
