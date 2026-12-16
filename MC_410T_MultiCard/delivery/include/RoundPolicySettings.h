#pragma once

#include <QSettings>
#include <QString>

#include "PaimageAcquisition/SettingsPath.h"
#include "AcqConfig.h"
#include <algorithm>
#include <cmath>

// 物理轮次启动策略（startupFilterTriggerCount / disableCountBoundary）的
// 单一持久化源。RingConfigDialog 的“设为默认/恢复默认”与 MainWindow 在
// backend 创建前的启动读取共用这一组 helper，避免双 QSettings 源失步。
//
// 存储位置：现有 RingConfigDialog/Defaults group 内的两个独立 key；
// 无历史 key 时回退出厂默认 1 / false。两个参数完全独立持久化，
// 互不推导（startupFilterTriggerCount==0 不影响 disableCountBoundary，反之亦然）。
namespace RoundPolicySettings {

struct Policy {
    quint64 startupFilterTriggerCount = 1;   // 出厂默认：过滤每物理轮首枚 distinct trigger
    bool     disableCountBoundary = false;   // 出厂默认：保留计数边界
};

inline QString groupName() { return QStringLiteral("RingConfigDialog/Defaults"); }
inline QString keyStartupFilterTriggerCount() { return QStringLiteral("startupFilterTriggerCount"); }
inline QString keyDisableCountBoundary() { return QStringLiteral("disableCountBoundary"); }

// 从调用方提供的 QSettings 读取；调用时不得处于任何 group 内。
// 缺 key（无“设为默认”历史）时对应字段保持出厂默认。
inline Policy load(QSettings &settings)
{
    Policy policy;
    settings.beginGroup(groupName());
    if (settings.contains(keyStartupFilterTriggerCount()))
        policy.startupFilterTriggerCount =
            settings.value(keyStartupFilterTriggerCount()).toULongLong();
    if (settings.contains(keyDisableCountBoundary()))
        policy.disableCountBoundary =
            settings.value(keyDisableCountBoundary()).toBool();
    settings.endGroup();
    return policy;
}

// 写入调用方提供的 QSettings；两个 key 独立写入，不触碰 group 内其他参数。
inline void save(QSettings &settings, const Policy &policy)
{
    settings.beginGroup(groupName());
    settings.setValue(keyStartupFilterTriggerCount(), policy.startupFilterTriggerCount);
    settings.setValue(keyDisableCountBoundary(), policy.disableCountBoundary);
    settings.endGroup();
    settings.sync();
}

// 生产入口：程序正式 INI（PAimageReceiverDiagnostics.ini）。
// MainWindow 在 RingConfigDialog 尚未 lazy-create 时也经由此处读取已保存策略。
inline Policy loadDefault()
{
    QSettings settings(paimageSettingsPath(), QSettings::IniFormat);
    return load(settings);
}

// Existing display-mode preference and image draft geometry don't establish
// which cadence the operator intended for the raw source. A saved receipt
// proves only deliberate acceptance of this exact acquisition preset.
enum class RingPresetStatus { Absent, Invalid, Unconfirmed, Confirmed };
inline QString keyRawPlanConfirmation() { return QStringLiteral("rawPlanConfirmation"); }

inline QString rawPlanReceipt(const AcquisitionRoundPlan& plan)
{
    return QStringLiteral("v1|%1|%2|%3|%4|%5|%6")
        .arg(plan.totalAlines).arg(plan.channelCount).arg(plan.logicalTriggers)
        .arg(qulonglong(plan.startupControls)).arg(plan.disableCount ? 1 : 0)
        .arg(QString::number(plan.timeoutSec, 'g', 17));
}

inline bool parseStoredBool(const QVariant& value, bool& out)
{
    const auto text = value.toString().trimmed().toLower();
    if (text == QStringLiteral("true") || text == QStringLiteral("1")) {
        out = true;
        return true;
    }
    if (text == QStringLiteral("false") || text == QStringLiteral("0")) {
        out = false;
        return true;
    }
    return false;
}

inline AcquisitionRoundPlan loadRingPlan(QSettings& settings, RingPresetStatus& status)
{
    settings.beginGroup(groupName());
    status = RingPresetStatus::Absent;
    if (!settings.contains(QStringLiteral("totalAlines"))) {
        settings.endGroup();
        return {};
    }
    status = RingPresetStatus::Invalid;
    int count = 0;
    bool channelsValid = true;
    for (int i = 0; i < 8; ++i) {
        bool selected = false;
        // A partial file cannot establish the selected channel count.
        const bool known = parseStoredBool(settings.value(QStringLiteral("ch%1").arg(i)), selected);
        channelsValid &= known;
        count += known && selected;
    }
    bool linesOk = false, controlsOk = false, timeoutOk = false;
    const int lines = settings.value(QStringLiteral("totalAlines")).toInt(&linesOk);
    const qulonglong controls =
        settings.value(keyStartupFilterTriggerCount(), 1).toULongLong(&controlsOk);
    bool disableCount = false;
    const bool countOk = parseStoredBool(settings.value(keyDisableCountBoundary(), false), disableCount);
    const double timeout = settings.value(QStringLiteral("timeoutResetSec"), 0.0).toDouble(&timeoutOk);
    const auto receipt = settings.value(keyRawPlanConfirmation()).toString();
    settings.endGroup();
    // Check the stored range and resolution; do not clamp a malformed cadence.
    if (!channelsValid || !linesOk || lines < 2 || lines > 1000000
        || !controlsOk || controls > 1000000 || !countOk || !timeoutOk
        || !std::isfinite(timeout) || timeout < 0.0 || timeout > 3600.0
        || std::fabs(timeout - std::round(timeout * 10.0) / 10.0) > 1e-9)
        return {};
    const auto plan = AcquisitionRoundPlan::ring(lines, count, controls, disableCount, timeout);
    if (!plan.hasGeometry()) return {};
    status = receipt == rawPlanReceipt(plan) ? RingPresetStatus::Confirmed : RingPresetStatus::Unconfirmed;
    return plan;
}

inline AcquisitionRoundPlan loadRingPlan(RingPresetStatus& status)
{
    QSettings settings(paimageSettingsPath(), QSettings::IniFormat);
    return loadRingPlan(settings, status);
}

} // namespace RoundPolicySettings
