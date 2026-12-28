#pragma once

#include <QString>
#include "DataTypes.h"
#include "PaimageAcquisition/CardRoundDisplay.h"

namespace CardStatusFormatting {

struct RoundDisplay {
    bool valid = false;
    quint64 complete = 0, visible = 0, filtered = 0;
    QString suffix, detail;
};

inline QString offset(bool observed,int delta)
{
    if (!observed) return QStringLiteral("未观测");
    return (delta>0 ? QStringLiteral("+") : QString())+QString::number(delta);
};

inline RoundDisplay row(const paimage::CardRoundDisplaySnapshot& snapshot, int card)
{
    if (!snapshot.round.valid() || card < 0 || card >= MAX_CARDS) return {};
    RoundDisplay result{true, snapshot.complete[card], snapshot.visible, snapshot.filtered};
    using State=paimage::SyncAdmissionState;
    if (snapshot.sequenceSkewDetected || snapshot.syncState==State::ConfirmedSkew) {
        if(snapshot.referenceCard<0 || snapshot.referenceCard>=MAX_CARDS) {
            result.suffix=QStringLiteral(" | 失步");
            result.detail=QStringLiteral("\n跨卡同步已暂停");
            return result;
        }
        const auto delta=offset(snapshot.cardObserved[card],snapshot.sequenceSkewOffset[card]);
        result.suffix=QStringLiteral(" | 失步(%1)").arg(delta);
        result.detail=QStringLiteral("\n相对卡%1偏移 %2，拦截 %3 组，已证错配 %4 组。请将全部采集卡一起断电重启。")
            .arg(snapshot.referenceCard+1).arg(delta).arg(snapshot.suppressedSyncGroups)
            .arg(snapshot.provenMismatchedGroups);
    } else if (snapshot.syncState==State::Probing) result.suffix=QStringLiteral(" | 核对同步");
    else if (snapshot.syncState==State::Unconfirmed) {
        result.suffix=QStringLiteral(" | 同步未确认");
        result.detail=QStringLiteral("\n未确认丢弃 %1 组").arg(snapshot.unconfirmedDroppedGroups);
    }
    return result;
}

inline QString value(bool valid, quint64 count)
{
    return valid ? QString::number(count) : QStringLiteral("--");
}

inline QString text(int cardNumber, const CardStats::Snapshot& stats, const RoundDisplay& round)
{
    return QStringLiteral("卡%1 | 丢失: %2 | 本轮完整: %3")
        .arg(cardNumber).arg(stats.triggersPartial).arg(value(round.valid, round.complete))+round.suffix;
}

inline QString tooltip(const CardStats::Snapshot& stats, const RoundDisplay& round)
{
    // 丢包 = packetsDropped 原语义：partial trigger 内缺失包 + 完整 missing
    // trigger 的 gap * expectedPackets 包当量（不是 trigger 数）。
    // 跳号数 = 完全 0 包到达的 missing trigger 数（自常驻栏移入）。
    //
    // 合并的两处都是"同一量的另一种表达"，不是信息删减：
    //   * 丢失包率就是 packetsDropped 的相对值（NetworkController 里
    //     packetLossRate = ddrop / totalPkts，ddrop 即 packetsDropped 增量）；
    //   * 存储队列丢弃与触发丢弃在 DataProcessor 里同步递增（两处都是双增），
    //     前者是后者的成因细分。
    // 被并入项的原名以括注保留：只少占行，不丢术语。
    return QStringLiteral(
        "本卡累计触发完成: %1\n"
        "跳号数: %2\n"
        "丢包: %3（丢失包率: %4）\n"
        "处队: %5\n"
        "存队: %6\n"
        "Socket接收: %7\n"
        "Processor出队: %8\n"
        "批边界丢弃: %9\n"
        "速率: %10 Mb/s\n"
        "触发率: %11 Hz\n"
        "触发丢弃: %12（存储队列丢弃: %13）\n"
        "本轮全局可见: %14（已过滤: %15）")
        .arg(QString::number(static_cast<qulonglong>(stats.triggersComplete)))
        .arg(QString::number(static_cast<qulonglong>(stats.missingTriggerCount)))
        .arg(QString::number(static_cast<qulonglong>(stats.packetsDropped)))
        .arg(stats.packetLossRate, 0, 'f', 6)
        .arg(stats.inputQueueDepth)
        .arg(stats.saveQueueDepth)
        .arg(QString::number(static_cast<qulonglong>(stats.socketPacketsReceived)))
        .arg(QString::number(static_cast<qulonglong>(stats.processorPacketsDequeued)))
        .arg(QString::number(static_cast<qulonglong>(stats.batchBoundaryDiscards)))
        .arg(stats.recvMbps, 0, 'f', 2)
        .arg(stats.triggerHz, 0, 'f', 2)
        .arg(QString::number(static_cast<qulonglong>(stats.triggersDiscarded)))
        .arg(QString::number(static_cast<qulonglong>(stats.saveQueueDiscards)))
        .arg(value(round.valid, round.visible)).arg(value(round.valid, round.filtered))+round.detail;
}

} // namespace CardStatusFormatting
