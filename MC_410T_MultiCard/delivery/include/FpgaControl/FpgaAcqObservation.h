#pragma once
#include "FpgaController.h"
#include <QJsonObject>
#include <QDateTime>

// UI-thread only. No acquisition or controller commands are available here.
struct FpgaAcqObservation {
    quint64 sequence = 0, generation = 0, session = 0, base = 0, acquired = 0;
    quint32 id = 0, count = 0;
    bool aligned = false, paired = false, invalid = false, sealed = false;
    std::chrono::system_clock::time_point received{};

    void begin(quint64 seq, quint64 gen, quint32 run, quint64 measurement, quint64 physical, bool full) {
        *this = {};
        sequence = seq;
        generation = gen;
        id = run;
        session = measurement;
        base = acquired = physical;
        aligned = full && session;
    }
    bool sample(const paf8::ControllerSnapshot &s, quint64 measurement, quint64 physical) {
        if (!session || sealed || invalid) return false;
        if (s.takeover || generation != s.connectionGen || measurement != session ||
            s.activeRunId != id || physical < acquired) {
            invalid = true;
            return false;
        }
        if (s.stale || !s.report) return false;
        if (s.report->runId != id) {
            invalid = true;
            return false;
        }
        const auto value = s.report->counts[7];
        if (value < count || value == UINT32_MAX || physical >= UINT32_MAX) {
            invalid = true;
            return false;
        }
        if (paired && s.receivedAt <= received && value == count) return false;
        count = value;
        acquired = physical;
        received = s.receivedAt;
        paired = true;
        return true;
    }
    QString describe(bool confirmed) const {
        if (!paired || invalid) return {};
        const auto stamp = QDateTime::fromMSecsSinceEpoch(
            std::chrono::duration_cast<std::chrono::milliseconds>(received.time_since_epoch()).count()).toString("HH:mm:ss.zzz");
        if (!aligned || !confirmed)
            return QString("本次 FPGA 累计 DAQ_SYNC: %1 | 本次测量全局物理去重累计: %2（%3，%4）")
                .arg(count).arg(acquired).arg(confirmed ? "区间未对齐" : "终值未确认",stamp);
        const auto delta = qint64(count) - qint64(acquired-base);
        return QString("观察区间 FPGA 增量 %1 | 采集全局物理去重增量 %2 | 估算差值 %3%4（%5）")
            .arg(count).arg(acquired-base).arg(delta>0 ? "+" : "").arg(delta).arg(stamp);
    }
};

struct FpgaRunRecord {
    quint64 sequence = 0, generation = 0;
    quint32 id = 0;
    bool confirmed = false, ended = false, finalCounts = false;
    QJsonObject frozen;
    FpgaAcqObservation observation;
    void freeze(const paf8::Compiled &p, const paf8::ControlConfig &c, quint64 gen) {
        const auto next = sequence+1;
        *this = {};
        sequence = next;
        generation = gen;
        id = p.runId;
        const auto &sw = c.switches;
        frozen = {{"localRunSeq",qint64(sequence)},{"connectionGen",qint64(gen)},{"runId",qint64(id)},
            {"switches",QJsonObject{{"motor",sw.motor},{"laser",sw.laser},{"laser1",sw.laser1},{"laser2",sw.laser2},{"daq",sw.daq}}},
            {"warmup",QJsonObject{{"enabled",c.warmup.enabled},{"seconds",c.warmup.seconds},{"boundaryTicks",QString::number(p.warmupBoundaryTicks)}}},
            {"motor",QJsonObject{{"clockwise",p.clockwise},{"stepsPerCycle",qint64(c.motor.stepsPerCycle)},{"totalSteps",qint64(c.motor.totalSteps)}}},
            {"compiled",QJsonObject{{"baseCycleTicks",qint64(p.baseCycleTicks)},{"groups",QString::number(p.groups)},
                {"sequenceEnd",QString::number(p.sequenceEnd)},{"configHex",QString::fromLatin1(QByteArray(reinterpret_cast<const char*>(p.config.data()),p.config.size()).toHex())}}}};
    }
    QJsonObject details() const {
        auto result = frozen;
        result["startConfirmed"] = confirmed;
        result["finalCountsConfirmed"] = finalCounts;
        result["measurementSession"] = QString::number(observation.session);
        if (observation.paired && !observation.invalid) {
            result["daqSync"] = qint64(observation.count);
            result["physicalDistinctObserved"] = QString::number(observation.acquired);
            result["fullRunAligned"] = observation.aligned;
        }
        return result;
    }
};
