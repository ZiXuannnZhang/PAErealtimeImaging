#pragma once
#include "ScanTarget.h"
#include "CardSequenceSkew.h"
#include "RawSaveAudit.h"
#include "PhysicalRoundNormalizer.h"
#include "AcqConfig.h"
#include "../../../../PAEIICM/core/ScanRun.h"
#include <map>

namespace paimage::scan {
using Run=std::shared_ptr<paf8::ScanRun>;
struct Request {
    Resolve resolve;
    quint64 request=0,automatic=0;
    QString dir,suffix;
    int count=0;
};
struct OutputLedger {
    std::atomic<uint64_t> queued{0},consumed{0},evicted{0},discarded{0};
};
struct RoundSyncReport {
    std::shared_ptr<OutputLedger> output=std::make_shared<OutputLedger>();
    uint64_t span=0,controls=0,capacity=0;
    std::array<std::vector<bool>,MAX_CARDS> received;
    Time begin=0,end=0;
    bool terminal=false;
    bool factsFrozen=false, everHadTrustedPeriod=false;
    PeriodSource frozenPeriodSource=PeriodSource::Unknown;
    Time frozenTrustedPeriodNs=0;
    int frozenCardCount=0;
    bool roundOriginUnknown=false, crossRoundAffected=false, tailBlockedByLaterSkew=false;
    std::vector<uint64_t> crossRoundCandidateIds, ownedCrossRoundIds;
    std::map<std::string,uint64_t> unconfirmedReasons;
    std::vector<int64_t> evictions;
    CardSequenceSkewSnapshot status;
    std::map<int,std::pair<uint16_t,uint16_t>> sequences;
    std::vector<CardPositionGap> gaps;
    int64_t lastReliable=-1;
    bool incomplete=false;
};
struct Record;
struct Source {
    AcqConfig config;
    Request request;
    QString section,imaging,listener;
    Target manual;
    std::map<quint64,std::shared_ptr<Record>> records;
    std::vector<Run> runs;
    std::vector<quint64> starts;
    bool retry=false;
    size_t delivered=0;
    void submitRuns(quint64 gen);
    quint64 cacheSpan=0;
    PhysicalRoundPolicy policy;
    quint64 visible=0,filtered=0;
    void open(quint64 session,quint64 gen,QString capture,int cards);
    void trigger(quint64 gen,qint64 first,bool filter,Run run);
    void updateSyncSummary(quint64 gen,const RoundSyncReport&);
    void close(quint64 gen,quint64 n,quint64 k,QString why);
    void fence();
};
void deliver(const std::shared_ptr<Record>&,const RawSaveReceipt&);
bool deliverIndex(const std::shared_ptr<Record>&,const QString& path);
#ifdef SCAN_CONTROL_TEST
inline std::function<bool(std::shared_ptr<Record>,RawSaveReceipt)> intercept;
inline std::atomic<unsigned> delayTerminal{0};
inline std::atomic<bool> holdWriter{false};
inline std::atomic<quint64> peak{0};
#endif
void initializeReports();
void noteTimeout();
bool finishReports();
bool drained();
bool drain(int ms=5000);
}
