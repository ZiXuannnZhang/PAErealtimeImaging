#pragma once
#include "ScanTarget.h"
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
    void close(quint64 gen,quint64 n,quint64 k,QString why);
    void fence();
};
void deliver(const std::shared_ptr<Record>&,const RawSaveReceipt&);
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
