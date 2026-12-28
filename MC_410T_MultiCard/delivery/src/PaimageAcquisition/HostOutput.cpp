#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include "PaimageAcquisition/HostOutput.h"
#include "AcqConfig.h"
#include "PaimageAcquisition/ScanJournal.h"
#include "PaimageAcquisition/AutoSaveRoundCoordinator.h"
#include "PaimageAcquisition/SocketReceiver.h"
#include <QDateTime>
#include <QFile>
#include <QDir>
#include <algorithm>
#include <limits>
#include <set>
#include <stdexcept>
namespace paimage {
namespace {
constexpr Time kSaveTailGraceNs = 100000000;

Time normalizationTime(const Frame& frame) {
    if (!frame) return 0;
    // SourceCore records first/closed using SocketReceiver::now(), i.e. the
    // same steady-clock domain used by the physical-round timeout. Do not
    // substitute wall-clock time when a source timestamp is absent.
    return frame->first > 0 ? frame->first : frame->closed;
}
}
HostOutput::HostOutput(int bits,int block,std::vector<DataProcessor*> processors,
    std::vector<FileSaver*> savers,TraceWriter* trace,TimingWriter* timing,
    std::uint64_t logicalTriggersPerRound,PhysicalRoundNormalizer::Observer normalizerObserver,
    double physicalRoundTimeoutSec,std::uint64_t startupFilterTriggerCount,
    bool disableCountBoundary,FrontendImagingGateClosedSink frontendImagingGateClosedSink,
    CrossCardGuardMode mode,std::function<Time()> clock)
    :processors_(std::move(processors)),savers_(std::move(savers)),trace_(trace),timing_(timing),
     converter_(bits,QDateTime::currentMSecsSinceEpoch(),SocketReceiver::now()),
     workers_(int(processors_.size()),block,[this](Frame f){consumeCard(f);},
        [this](const SyncFrame& f){consumeSync(f);},
        [this](auto r,Frame f){
            using R=OutputWorkers::Result;
            if (guard_ && f && (r==R::SyncEvicted || r==R::SyncConsumed || r==R::SyncStale ||
                r==R::SessionDiscard || r==R::ListenerDiscard || r==R::CallbackFailed)) {
                if(r==R::SyncEvicted) ++monitor_.status.syncEvictedFrames;
                if(f->card==0) {
                    std::lock_guard lock(outputMutex_);
                    auto task=outputs_.extract(f.get());
                    if(!task.empty()) {
                        auto &ledger=*task.mapped();
                        if(r==R::SyncEvicted) {
                            ++ledger.evicted;
                            if(auto p=lookup(f)) {
                                auto &report=summaries_[p->round.roundGeneration];
                                report.evictions.push_back(p->index);
                                ++report.status.syncEvictedFrames;
                            }
                        } else if(r==R::SyncConsumed) ++ledger.consumed;
                        else ++ledger.discarded;
                    }
                }
            }
            observe(f,5,std::uint8_t(r));}),
     frontendImagingGateClosedSink_(std::move(frontendImagingGateClosedSink)) {
    if(processors_.size()!=savers_.size())throw std::invalid_argument("host card mapping");
    guard_=mode==CrossCardGuardMode::Enabled && processors_.size()>1;
    clock_=clock ? std::move(clock) : std::function<Time()>(SocketReceiver::now);
    if (guard_ && !logicalTriggersPerRound) {
        logicalTriggersPerRound=std::numeric_limits<uint64_t>::max();
        disableCountBoundary=true;
        startupFilterTriggerCount=0;
    }
    scan_.listener=QUuid::createUuid().toString(QUuid::WithoutBraces);
    activeAssemblies_.resize(processors_.size());
    reportHeads_.resize(processors_.size());
    auditCards_.resize(savers_.size());
    tails_.resize(processors_.size());cardSaveRounds_.resize(processors_.size());
    if(logicalTriggersPerRound){
        normalizer_=std::make_unique<PhysicalRoundNormalizer>(logicalTriggersPerRound,
            [this, observer=std::move(normalizerObserver)](const PhysicalRoundEvent& event) {
                if (captureSession_ && event.measurementSession == captureSession_ &&
                    (event.kind == PhysicalRoundEvent::Kind::CountBoundary ||
                     event.kind == PhysicalRoundEvent::Kind::TimeoutBoundary)) {
                    // classify may notify the boundary BEFORE returning the last
                    // card in the old round. Keep both keys for that return.
                    previousDisplay_ = currentDisplay_;
                    currentDisplay_ = {};
                    currentDisplay_.round = {event.measurementSession, event.roundGeneration};
                }
                if(event.kind==PhysicalRoundEvent::Kind::TimeoutBoundary){
                    timeoutSession_=event.measurementSession;
                    timeoutGeneration_=event.roundGeneration;
                    // Physical-round TimeoutBoundary advances the frontend
                    // stale barrier from the normalizer's own boundary facts.
                    // CountBoundary deliberately does not: its final logical
                    // trigger must still be dispatched exactly once.
                    if(frontendBarrierSink_)
                        frontendBarrierSink_(event.measurementSession,event.roundGeneration);
                    beginTailSeals(event);
                }
                const bool canFail = sourceSaveRequest_ && !failedBoundary_ && saveBoundaryFaulted_ &&
                    (event.kind == PhysicalRoundEvent::Kind::CountBoundary ||
                     event.kind == PhysicalRoundEvent::Kind::TimeoutBoundary) &&
                    !saveBoundaryFaulted_();
                const auto oldGeneration = canFail && event.kind == PhysicalRoundEvent::Kind::CountBoundary &&
                    event.roundGeneration && saveSessionResolver_
                    ? saveSessionResolver_(event.measurementSession, event.roundGeneration - 1) : 0;
                if (observer) observer(event);
                using K=PhysicalRoundEvent::Kind;
                if (event.kind==K::RoundStarted) {
                    scan_.policy=event.policy;
                    if (scanImaging) scan_.imaging=scanImaging({event.measurementSession,event.roundGeneration});
                    scan_.runs.clear();
                    scan_.starts.clear();
                    scan_.cacheSpan=preBoundarySnapshot_.recentDecisionCacheCapacity;
                    scan_.visible=scan_.filtered=0;
                    // Keep counts through the same late-card horizon as report bindings.
                    while (!reportCounts_.empty() && event.roundGeneration >
                           reportCounts_.begin()->first.roundGeneration + scan_.cacheSpan + 1)
                        reportCounts_.erase(reportCounts_.begin());
                    if (sourceSaveRequest_ && captureId_)
                        scan_.open(captureSession_,event.roundGeneration,QString::fromStdString(*captureId_),int(savers_.size()));
                } else if (event.kind==K::TimeoutBoundary && event.roundGeneration) {
                    observeRound(event.roundGeneration-1,true);
                    summarize(event.roundGeneration-1);
                    scan_.close(event.roundGeneration-1,event.lastCompletedPhysicalDistinctCount,
                                event.lastCompletedStartupFilteredCount,"Timeout");
                }
                if (canFail && saveBoundaryFaulted_()) failSaveBoundary(event, oldGeneration);
                else if (event.kind==PhysicalRoundEvent::Kind::CountBoundary &&
                         !failedBoundary_ && sourceSaveRequest_) countBoundary(event);
            });
        normalizer_->setTimeoutResetSec(physicalRoundTimeoutSec);
        normalizer_->setStartupFilterTriggerCount(startupFilterTriggerCount);
        normalizer_->setDisableCountBoundary(disableCountBoundary);
    }
    for(std::size_t i=0;i<processors_.size();++i){
        auto saver=savers_[i];processors_[i]->setDirectSaveSink([saver](const TriggerGroupPtr& f){return saver->consumeTriggerGroup(f);});
    }
    workers_.setSavingHooks([this] {
        for (std::size_t card = 0; card < savers_.size(); ++card) {
            try { savers_[card]->serviceCloseRequest(); }
            catch (...) { savers_[card]->failSaveCallback(); }
            updateSaveHealth(int(card));
        }
    }, [this] { settleSaveRequest(configurationRestart_.load()); });
}
HostOutput::~HostOutput(){stop();}

void HostOutput::stop()
{
    requestStop();
    workers_.stop();
}

void HostOutput::requestStop()
{
    Dispatch dispatch(*this);
    settleGuard(true);
    finishCapture(configurationRestart_.load() ? "reconfigure" : "listener");
    captureSession_=0;
    sourceSaveRequest_.reset();
    workers_.requestStop();
}
void HostOutput::assemblyStarted(int card,std::uint64_t session,std::uint64_t ingress,Time first,
                                std::optional<std::uint16_t> trigger){
    std::lock_guard<std::mutex> lock(normalizationMutex_);
    if(card<0 || static_cast<std::size_t>(card)>=activeAssemblies_.size())return;
    auto& a=activeAssemblies_[card];a={session,ingress,first,{},trigger,std::atomic_load(&paf8::currentScan)};
    if(normalizer_){const auto s=normalizer_->snapshot();
        if(s.measurementSession==session && s.span)
            a.round={session,s.roundGeneration};}
    if (session==captureSession_) reportHeads_[card]=a;
}
void HostOutput::beginCapture(const PhysicalRoundNormalizer::Snapshot& s)
{
    if (!captureSession_ || !normalizer_ || !sourceSaveRequest_) return;
    if(guard_) {
        auto& row=summaries_[s.roundGeneration];
        row.terminal=false;
        // A new saving request can resume within the same physical round.
        row.factsFrozen=false;
    }
    scan_.section=QUuid::createUuid().toString(QUuid::WithoutBraces);
    scan_.request=sourceSaveRequest_->report;
    if (s.span)
        scan_.open(captureSession_,s.roundGeneration,QString::fromStdString(*captureId_),int(savers_.size()));
    for (int c=0;c<int(auditCards_.size());++c) {
        auto& slot=auditCards_[c];
        slot={};
        slot.scope=std::make_shared<RawSaveScope>();
        slot.scope->sink=sourceSaveRequest_->audit;
        slot.scope->capture=captureId_;
        slot.scope->session=captureSession_;
        slot.scope->card=c;
        slot.first={captureSession_,s.roundGeneration};
        slot.partial=s.span!=0;
        if (slot.partial) slot.scope->publish({slot.first,c,captureId_,{},"partial_start",{}});
    }
}

void HostOutput::finishCapture(const char* reason)
{
    // An expired failed tail can release deferred stop/restart controls.
    // Queue them only after fencing the old capture.
    if (normalizer_ && captureSession_) {
        const auto s=normalizer_->snapshot();
        if (s.span)
        {
            summarize(s.roundGeneration);
            scan_.close(s.roundGeneration,s.currentPhysicalDistinctCount,s.currentStartupFilteredCount,reason);
        }
    }
    auto controls=std::move(deferredSaveControls_);
    deferredSaveControls_.clear();
    cancelTailState(true);
    expireFailedBoundary(0,nullptr,true);
    for (int c=0;c<int(auditCards_.size());++c) {
        auto& slot=auditCards_[c];
        if (!slot.scope) continue;
        if (slot.count.valid()) sealCard(c,slot.count);
        if (slot.open) {
            const auto id=slot.open->round;
            if (std::string(reason)!="measurement") slot.open->totals.partial=true;
            sealCard(c,id);
        }
        auto scope=slot.scope;
        const auto interruptions=slot.interruptions;
        // No source row in this section: prove zero only behind this card's FIFO fence.
        std::shared_ptr<scan::Record> empty;
        RawSaveReceipt zero;
        if (normalizer_) {
            auto snap=normalizer_->snapshot();
            auto it=scan_.records.find(snap.roundGeneration);
            RoundIdentity id{captureSession_,snap.roundGeneration};
            if (it!=scan_.records.end() && snap.span &&
                (!slot.sealed.valid() || slot.sealed<id)) {
                empty=it->second;
                zero.round=id;
                zero.card=c;
                zero.capture=captureId_;
                zero.kind=RowKind::Official;
                zero.eventId=++scanEvent_;
                zero.totals.partial=true;
                if (c<MAX_CARDS) zero.complete=currentDisplay_.complete[c];
            }
        }
        workers_.enqueueSaveBarrier([this,scope,interruptions,reason,c,empty,zero] {
            if (empty) scan::deliver(empty,zero);
            auto& totals=scope->completed;
            totals.add(scope->empty);
            totals.interrupted+=interruptions;
            totals.ioFault |= !savers_[c]->isSaving() || savers_[c]->pairOpen();
            scope->publish({{scope->session,0},c,scope->capture,totals,reason,{}});
        });
        slot={};
    }
    finishSummaries(true);
    scan_.fence();
    for (auto& apply:controls) apply();
}

RawAuditPtr HostOutput::roundFor(int c,RoundIdentity id,const PhysicalRoundPolicy* policy)
{
    auto& slot=auditCards_.at(c);
    if (!slot.scope || !id.valid() || id.measurementSession!=slot.scope->session ||
        id<slot.first || (slot.sealed.valid() && id<=slot.sealed)) return {};
    if (slot.open && slot.open->round<id) sealCard(c,slot.open->round);
    if (slot.open && id<slot.open->round) return {};
    if (!slot.open) {
        slot.open=std::make_shared<RawSaveAudit>();
        slot.open->scope=slot.scope;
        slot.open->round=id;
        slot.open->totals.partial=slot.partial && slot.first==id;
        // Assembly gaps may open a provisional row before the first distinct.
        // In that case classification/edge evidence below replaces policy.
        const auto s=normalizer_->snapshot();
        if (!policy && id == RoundIdentity{s.measurementSession,s.roundGeneration}) {
            slot.open->totals.variable=s.disableCountBoundary;
            slot.open->totals.expected=s.disableCountBoundary ? 0 : s.configuredLogicalTriggersPerRound;
        }
    }
    if (policy) {
        slot.open->totals.variable=policy->disableCount;
        slot.open->totals.expected=policy->disableCount ? 0 : policy->logicalTriggers;
    }
    return slot.open;
}

void HostOutput::observeSourceGap(const Observation& o)
{
    if (o.decision==Decision::StartupBuffered || o.decision==Decision::StopTruncated ||
        o.decision==Decision::ListenerActiveDiscard || o.decision==Decision::ListenerBufferedDiscard ||
        o.decision==Decision::StartupIdleClear || o.decision==Decision::StartupActiveDiscard ||
        o.decision==Decision::StartupOverflowDiscard || o.decision==Decision::StartFenceFailedDiscard ||
        o.decision==Decision::StartFenceResetDiscard || o.decision==Decision::StopBufferedDiscard) {
        std::lock_guard<std::mutex> lock(normalizationMutex_);
        if (o.card<0 || o.card>=int(reportHeads_.size())) return;
        auto& head=reportHeads_[o.card];
        auto key=std::make_pair(o.card,o.firstIngressId);
        if (o.decision==Decision::StartupBuffered) {
            if (head.ingress==o.firstIngressId && bufferedHeads_.size()<4096) {
                bufferedHeads_[key]=head;
                head={};
            }
            return;
        }
        bufferedHeads_.erase(key);
        if (head.ingress==o.firstIngressId) head={};
        if (activeAssemblies_[o.card].ingress==o.firstIngressId)
            activeAssemblies_[o.card].scanRun.reset();
    }
    if (o.decision!=Decision::TriggerGap && o.decision!=Decision::StopTruncated &&
        o.decision!=Decision::StopBufferedDiscard && o.decision!=Decision::StartupOverflow &&
        o.decision!=Decision::StartFenceOverflow && o.decision!=Decision::StartFenceStopDiscard &&
        o.decision!=Decision::StartFenceShutdownDiscard && o.decision!=Decision::ListenerActiveDiscard &&
        o.decision!=Decision::ListenerBufferedDiscard) return;
    std::lock_guard<std::mutex> lock(normalizationMutex_);
    if (o.card<0 || o.card>=int(auditCards_.size()) || !auditCards_[o.card].scope) return;
    // The source has no logical classification yet. Do not advance this
    // card's seal because another card already crossed Count.
    const auto& slot=auditCards_[o.card];
    auto row=slot.open ? slot.open :
        roundFor(o.card,{captureSession_,normalizerSnapshot().roundGeneration});
    if (!row) { ++auditCards_[o.card].interruptions; return; }
    if (o.decision==Decision::TriggerGap) row->totals.sourceGap+=o.count;
    else ++row->totals.truncated;
    row->warn(o.decision==Decision::TriggerGap ? "source_gap" : "source_truncated");
}

void HostOutput::countBoundary(const PhysicalRoundEvent& e)
{
    if(!e.roundGeneration) return;
    const RoundIdentity old{e.measurementSession,e.roundGeneration-1};
    for(int c=0;c<int(auditCards_.size());++c) {
        closeCountBefore(c,old);
        auto& slot=auditCards_[c];
        if (!roundFor(c,old,&e.policy)) continue;
        // Observer runs BEFORE pushCard of the triggering frame. Only a
        // matching final admission, newer identity on THIS card, or bounded
        // watermark may arm the worker close fence.
        slot.count=old;
        slot.deadline=boundaryObservedNs_+kSaveTailGraceNs;
    }
}
void HostOutput::closeCountBefore(int c,RoundIdentity id)
{
    const auto pending=auditCards_[c].count;
    if (pending.valid() && pending<id && !waitingForFailedCount(c,id)) sealCard(c,pending);
}
void HostOutput::expireCounts(Time now,const std::vector<Time>* watermarks)
{
    for (int c=0;c<int(auditCards_.size());++c) {
        auto& slot=auditCards_[c];
        const auto watermark=watermarks && c<int(watermarks->size()) ? (*watermarks)[c] : now;
        if (slot.count.valid() && (watermark>slot.deadline || now>slot.deadline+kSaveTailGraceNs))
            sealCard(c,slot.count);
    }
}
void HostOutput::sealCard(int card,RoundIdentity round,const PhysicalRoundPolicy* policy)
{
    auto& slot=auditCards_.at(card);
    if (!slot.scope || !round.valid() || round<slot.first ||
        (slot.sealed.valid() && round<=slot.sealed)) return;
    auto row=roundFor(card,round,policy);
    if (!row) return;
    slot.open.reset();
    slot.sealed=round;
    if (slot.count.valid() && slot.count<=round) slot.count={};
    queueSeal(card,round,std::move(row));
}
void HostOutput::queueSeal(int card,RoundIdentity round,RawAuditPtr row)
{
    row->eventId=++scanEvent_;
    auto counts=reportCounts_.find(round);
    if (counts!=reportCounts_.end() && card<MAX_CARDS) row->complete=counts->second.complete[card];
    const auto it=scan_.records.find(round.roundGeneration);
    if (it!=scan_.records.end() && !row->unresolved)
        row->report=[record=it->second](const auto& r){scan::deliver(record,r);};
    if (!row->totals.admitted) {
        // Under a blocked writer, an endless succession of fully rejected
        // short rounds must not create an unbounded secondary control FIFO.
        // No write for this row can still be in flight.
        if (row->totals.gap()) row->warn("no_admission");
        row->scope->empty.add(row->totals);
        auto receipt=row->receipt("round");
        if(row->unresolved && row->report)
            workers_.enqueueSaveBarrier([row,receipt]{row->report(receipt);});
        else if (row->report) row->report(receipt);
        row->scope->publish(receipt);
        return;
    }
    workers_.enqueueSaveBarrier([this,card,round,row=std::move(row)] {
        auto* saver=savers_.at(card);
        if (!row->fragment) {
            try { saver->sealRound(round); }
            catch (...) { saver->failSaveCallback(); }
        }
        row->totals.ioFault |= !saver->isSaving();
        row->settle();
        updateSaveHealth(card);
    });
}
void HostOutput::beginTailSeals(const PhysicalRoundEvent& event){
    if(!event.roundGeneration)return;
    const RoundIdentity old{event.measurementSession,event.roundGeneration-1};
    for (std::size_t c=0;c<auditCards_.size();++c) closeCountBefore(int(c),old);
    const Time cutoff=preBoundarySnapshot_.lastDistinctTriggerTimeNs+preBoundarySnapshot_.timeoutResetNs;
    for(std::size_t c=0;c<tails_.size();++c){
        // A newer Timeout seal would advance FileSaver's watermark past
        // the failed Count round before its final column is delivered.
        if (waitingForFailedCount(c, old)) {
            // This card cannot admit an official column into a later round
            // while the failed Count tail still owns its writer. Settle the
            // report only; sealing FileSaver here would reject the old tail.
            const auto record = scan_.records.find(old.roundGeneration);
            if (failedBoundary_->round < old && record != scan_.records.end()) {
                RawSaveReceipt zero;
                zero.round = old;
                zero.card = int(c);
                zero.capture = captureId_;
                zero.kind = RowKind::Official;
                zero.eventId = ++scanEvent_;
                zero.totals.partial = true;
                const auto counts = reportCounts_.find(old);
                if (counts != reportCounts_.end() && c < MAX_CARDS)
                    zero.complete = counts->second.complete[c];
                scan::deliver(record->second, zero);
            }
            continue;
        }
        if(tails_[c].waiting)sealCard(int(c),tails_[c].round);
        auto& t=tails_[c];t={};const auto& a=activeAssemblies_[c];
        t.round=old;t.policy=event.policy;t.deadline=cutoff+kSaveTailGraceNs;
        t.generation=saveSessionResolver_ ? saveSessionResolver_(old.measurementSession,old.roundGeneration) : 0;
        const bool healthy = !sourceSaveRequest_ || !sourceSaveRequest_->cards[c].fault.load();
        // The idle interval is half-open: a fresh first ingress at the
        // threshold belongs to the new round, not to an old writer tail.
        const bool knownOld=a.round==old && a.ingress && a.first>0 && a.first<cutoff;
        if (knownOld) {
            t.active=a; // identity even during K or with no writer
            if (a.trigger && !guard_) {
                PhysicalRoundClassification bound;
                bound.measurementSession=old.measurementSession;
                bound.roundGeneration=old.roundGeneration;
                bound.triggerSeq=*a.trigger;
                bound.policy=event.policy;
                bound.startupUnresolved=preBoundarySnapshot_.currentStartupFilteredCount<event.policy.startupControls;
                normalizer_->bindKnownOldTail(bound);
            }
        }
        t.waiting=t.writerArmed=knownOld && healthy && cardSaveRounds_[c]==old;
        if (!t.waiting) sealCard(int(c),old,&event.policy);
        else roundFor(int(c),old,&event.policy);
    }
}
void HostOutput::finishTailSeals(Time now,const std::vector<Time>* cardWatermarks){
    for (std::size_t c = 0; c < tails_.size(); ++c) {
        auto& tail = tails_[c];
        if (!tail.waiting) continue;
        const auto watermark = cardWatermarks ? (c < cardWatermarks->size() ? (*cardWatermarks)[c] : 0) : now;
        const bool failed = failedBoundary_ && !failedBoundary_->count && failedBoundary_->round == tail.round;
        const bool writerFault = failed && sourceSaveRequest_->cards[c].fault.load();
        if (watermark <= tail.deadline && !(failed && now > tail.deadline) && !writerFault) continue;
        tail.waiting = false;
        sealCard(int(c), tail.round);
        if (failed)
            reportSaveTail(tail.round, failedBoundary_->trigger, int(c),
                           writerFault ? SaveTailOutcome::WriterFault : SaveTailOutcome::SourceMissing);
    }
}
void HostOutput::cancelTailState(bool seal){
    for(std::size_t c=0;c<tails_.size();++c){
        if(seal && tails_[c].waiting)sealCard(int(c),tails_[c].round);
        tails_[c]={};activeAssemblies_[c]={};cardSaveRounds_[c]={};
    }
}
void HostOutput::failSaveBoundary(const PhysicalRoundEvent& event, std::uint64_t oldSaveGeneration)
{
    if (!event.roundGeneration) return;
    FailedBoundary failure;
    failure.round = {event.measurementSession, event.roundGeneration - 1};
    failure.count = event.kind == PhysicalRoundEvent::Kind::CountBoundary;
    failure.trigger = event.triggerSeq;
    if (failure.count) {
        failure.saveGeneration = oldSaveGeneration;
        failure.observed = boundaryObservedNs_;
        failure.deadline = failure.observed + kSaveTailGraceNs;
        failure.cards.resize(savers_.size());
        closedFailedCountRound_ = failure.round;
        for (std::size_t card = 0; card < savers_.size(); ++card) {
            const bool fault = sourceSaveRequest_->cards[card].fault.load();
            failure.cards[card] = {activeAssemblies_[card], !fault};
            if (fault) {
                sealCard(int(card), failure.round);
                reportSaveTail(failure.round, failure.trigger, int(card), SaveTailOutcome::WriterFault);
            }
        }
    }
    failedBoundary_ = std::move(failure);
}

bool HostOutput::waitingForFailedBoundary() const
{
    if (!failedBoundary_) return false;
    if (failedBoundary_->count)
        return std::any_of(failedBoundary_->cards.begin(), failedBoundary_->cards.end(),
                           [](const auto& card) { return card.waiting; });
    return std::any_of(tails_.begin(), tails_.end(), [this](const Tail& tail) {
        return tail.round == failedBoundary_->round && tail.waiting;
    });
}

void HostOutput::finishFailedBoundary()
{
    if (deferredSaveControls_.empty() || waitingForFailedBoundary()) return;
    auto controls = std::move(deferredSaveControls_);
    deferredSaveControls_.clear();
    for (auto& apply : controls) apply();
}

void HostOutput::reportSaveTail(RoundIdentity round, std::uint16_t trigger, int card,
                                 SaveTailOutcome outcome)
{
    if (saveTailSink_) saveTailSink_(round, trigger, card, outcome);
}

void HostOutput::closeFailedCountCard(int card)
{
    failedBoundary_->cards[card].waiting = false;
    sealCard(card, failedBoundary_->round);
}

void HostOutput::expireFailedBoundary(Time now, const std::vector<Time>* cardWatermarks, bool sessionEnded)
{
    if (failedBoundary_ && failedBoundary_->count) {
        const auto& failure = *failedBoundary_;
        for (std::size_t card = 0; card < failure.cards.size(); ++card) {
            if (!failure.cards[card].waiting) continue;
            const auto watermark = cardWatermarks && card < cardWatermarks->size()
                ? (*cardWatermarks)[card] : 0;
            const bool fault = sourceSaveRequest_->cards[card].fault.load();
            if (!fault && !sessionEnded && now <= failure.deadline && watermark <= failure.deadline) continue;
            const auto outcome = fault ? SaveTailOutcome::WriterFault :
                sessionEnded ? SaveTailOutcome::SessionEnded : SaveTailOutcome::Expired;
            reportSaveTail(failure.round, failure.trigger, int(card), outcome);
            closeFailedCountCard(int(card));
        }
    }
    finishFailedBoundary();
}

bool HostOutput::waitingForFailedCount(std::size_t card, RoundIdentity round) const
{
    return failedBoundary_ && failedBoundary_->count && failedBoundary_->cards[card].waiting &&
           round.measurementSession == failedBoundary_->round.measurementSession &&
           round.roundGeneration >= failedBoundary_->round.roundGeneration;
}

void HostOutput::pushSaveFrame(const Frame& frame, const PhysicalRoundClassification& classification,
                               bool timeoutEligible)
{
    const RoundIdentity round{classification.measurementSession, classification.roundGeneration};
    if (!failedBoundary_) {
        if (closedFailedCountRound_.valid() && round.measurementSession == closedFailedCountRound_.measurementSession &&
            round <= closedFailedCountRound_) {
            if (sourceSaveRequest_ && auditCards_[frame->card].scope)
                ++auditCards_[frame->card].interruptions;
            return;
        }
        enqueueSaveFrame(frame, classification, true);
        return;
    }
    auto& failure = *failedBoundary_;
    if (!failure.count) {
        const auto outcome = enqueueSaveFrame(frame, classification, timeoutEligible);
        if (timeoutEligible)
            reportSaveTail(failure.round, frame->trigger, frame->card, outcome);
        return;
    }

    auto& card = failure.cards[frame->card];
    const auto& active = card.inFlight;
    const bool inFlight = active.session == frame->measurementSession && active.ingress &&
        active.ingress == frame->firstIngressId && active.first == frame->first &&
        active.first > 0 && active.first <= failure.observed;
    if (inFlight) card.inFlight = {};
    const bool final = (guard_ || frame->trigger == failure.trigger) && classification.isFinalLogicalTrigger;
    const bool belongs = round == failure.round && classification.logicalTriggerIndex >= 0 &&
        (final || (inFlight && !classification.newDistinct));

    if (!card.waiting || !belongs) {
        enqueueSaveFrame(frame, classification, false);
        if (card.waiting && inFlight)
            reportSaveTail(failure.round, frame->trigger, frame->card, SaveTailOutcome::UnverifiedRound);
        return;
    }

    SaveTailOutcome outcome;
    if (frame->closed <= 0 || frame->closed > failure.deadline) {
        outcome = SaveTailOutcome::Expired;
        enqueueSaveFrame(frame, classification, false);
    } else if (failure.saveGeneration == AutoSaveRoundCoordinator::kFailedGeneration) {
        outcome = SaveTailOutcome::BindingUnavailable;
        enqueueSaveFrame(frame, classification, false);
    } else {
        // Already classified in the original logical round. Use the regular
        // writer so a split at the configured file length can still advance.
        converter_.tagSaveSession(frame, failure.saveGeneration, captureId_);
        outcome = enqueueSaveFrame(frame, classification, true);
    }
    reportSaveTail(failure.round, frame->trigger, frame->card, outcome);
    if (final || outcome == SaveTailOutcome::WriterFault) {
        closeFailedCountCard(frame->card);
        finishFailedBoundary();
    }
}

CardRoundDisplaySnapshot HostOutput::liveDisplayLocked() const
{
    if (!normalizer_) return {};
    auto n = normalizer_->snapshot();
    if (n.measurementSession != captureSession_) return {};
    const bool current = n.span != 0;
    if (!current && (!n.roundGeneration || !n.lastCompletedPhysicalDistinctCount)) return {};
    const RoundIdentity key{n.measurementSession, n.roundGeneration - (current ? 0 : 1)};
    auto result = current ? currentDisplay_ : previousDisplay_;
    if (result.round != key) return {};
    result.visible = current ? n.currentPhysicalDistinctCount : n.lastCompletedPhysicalDistinctCount;
    result.filtered = current ? n.currentStartupFilteredCount : n.lastCompletedStartupFilteredCount;
    const auto& s=monitor_.status;
    result.syncState=s.state;
    result.sequenceSkewDetected=s.detected;
    result.referenceCard=s.referenceCard;
    result.cardObserved=s.cardObserved;
    result.sequenceSkewOffset=s.offsetFromReference;
    result.suppressedSyncGroups=s.blockedConfirmedSkewGroups;
    result.provenMismatchedGroups=s.provenMismatchedGroups;
    result.unconfirmedDroppedGroups=s.droppedUnconfirmedTimeoutGroups;
    return result;
}

std::optional<CardRoundDisplaySnapshot> HostOutput::tryCardRoundDisplaySnapshot() const
{
    std::unique_lock<std::mutex> lock(normalizationMutex_, std::try_to_lock);
    if (!lock) return std::nullopt;
    return captureSession_ ? liveDisplayLocked() : frozenDisplay_;
}

bool HostOutput::pollPhysicalRoundTimeout(Time idleWatermark, const std::vector<Time>* cardWatermarks, Time now)
{
    Dispatch dispatch(*this);
    if (!normalizer_) return false;
    if (!now) now=idleWatermark;
    if (guard_) checkCountIdle(idleWatermark,now,false);
    settleGuard(false,now);
    auto snap=normalizerSnapshot();
    if (guard_ && snap.timeoutResetNs && snap.hasLastDistinctTrigger &&
        idleWatermark-snap.lastDistinctTriggerTimeNs>=snap.timeoutResetNs)
        settleGuard(true,now);
    preBoundarySnapshot_ = normalizer_->snapshot();
    // Receiver idle watermarks can continue moving after a successful STOP.
    // A disarmed capture cannot create a new round, directory or video edge.
    const bool result = captureSession_ && snap.hasLastDistinctTrigger && idleWatermark > 0 &&
                        normalizer_->timeoutBoundaryIfIdle(idleWatermark);
    if (result && guard_) {
        monitor_.onTimeoutBoundary();
        resetPositions();
    }
    finishTailSeals(now, cardWatermarks);
    expireCounts(now,cardWatermarks);
    expireFailedBoundary(now, cardWatermarks);
    return result;
}

HostOutput::Dispatch::~Dispatch() {
    auto& s=host.monitor_.status;
    const bool notify=s.detected && !host.skewSent_;
    if (notify) {
        host.skewSent_=true;
        host.summarize(s.detectedRoundGeneration);
    }
    auto status=s;
    status.savingActive=bool(host.sourceSaveRequest_);
    if (host.sourceSaveRequest_) for (auto& c:host.sourceSaveRequest_->cards)
        status.writerFault|=c.fault.load();
    if (notify && host.skewSink_)
        host.notifications_.push_back([sink=host.skewSink_,status]{sink(status);});
    if (host.frontendImagingGateClosedSink_)
        for (auto& gate:gates)
            host.notifications_.push_back([sink=host.frontendImagingGateClosedSink_,gate]{sink(gate.first,gate.second);});
    if(host.dispatching_ || host.notifications_.empty()) return;
    host.dispatching_=true;
    while(!host.notifications_.empty()) {
        auto call=std::move(host.notifications_.front());
        host.notifications_.pop_front();
        lock.unlock();
        try { call(); } catch (...) { qWarning("Output observer failed"); }
        lock.lock();
    }
    host.dispatching_=false;
}
CardSequenceSkewSnapshot HostOutput::sequenceSkewSnapshot() const {
    std::lock_guard<std::mutex> lock(normalizationMutex_);
    return monitor_.status;
}
bool HostOutput::hasPendingSyncAdmission() const {
    std::lock_guard<std::mutex> lock(normalizationMutex_);
    return !reviewing_.empty() || positions_.pending() || admission_.pending();
}
// Count has already advanced the normalizer. Only the independent projection
// needs an idle boundary, and only while this exact new round is still empty.
bool HostOutput::checkCountIdle(Time reference,Time now,bool activity) {
    if (!countIdle_.round.valid() || !captureSession_ || monitor_.status.originUnknown) return false;
    const auto round=countIdle_.round;
    auto empty=[&](const PhysicalRoundNormalizer::Snapshot& snap) {
        return countIdle_.round==round && round.measurementSession==captureSession_ &&
               snap.roundGeneration==round.roundGeneration && !snap.hasLastDistinctTrigger;
    };
    const auto snap=normalizerSnapshot();
    const auto anchor=std::max(countIdle_.committed,countIdle_.activity);
    if (!empty(snap) || snap.timeoutResetNs<=0 || anchor<=0) return false;
    if (reference-anchor<snap.timeoutResetNs) {
        // A pending jump is still activity. A polling timestamp never is.
        if (activity) countIdle_.activity=std::max(countIdle_.activity,reference);
        return false;
    }
    observeRound(round.roundGeneration-1,true);
    summarize(round.roundGeneration-1);
    settleGuard(true,now);
    if (empty(normalizerSnapshot()) && !monitor_.status.originUnknown) {
        monitor_.onTimeoutBoundary();
        resetPositions();
        countIdle_={};
    }
    return true;
}
void HostOutput::resetPositions() {
    steps_={};
    positions_=CommonRoundTracker(int(processors_.size()));
    positions_.timing=[this](const Frame& f){ return pending_.at(f.get()).timing; };
    origins_={{0,normalizerSnapshot().roundGeneration}};
    pending_.clear();
}
void HostOutput::finishSummaries(bool force) {
    if(!guard_) return;
    auto current=normalizerSnapshot().roundGeneration;
    for(auto &[gen,row]:summaries_) {
        if (row.terminal || (!force && gen>=current)) continue;
        // A card() callback precedes SourceCore's corresponding sync().
        // The first new position can still close a candidate for the old
        // tail (one lane has a wire offset). Keep its ledger open through
        // that callback, including already-latched skew with no sync queue.
        if (!force && gen+1==current && (normalizerSnapshot().span<2 ||
            !reviewing_.empty() || positions_.pending())) continue;
        if (admission_.pending({captureSession_,gen},[this](Frame f){return lookup(f);})) continue;
        summarize(gen,true);
    }
}
void HostOutput::settleGroup(const SyncAdmission::Group& g,SyncAdmission::Outcome outcome,bool mismatch) {
    using O=SyncAdmission::Outcome;
    auto pos=g.frames.empty()?std::optional<SyncAdmission::Position>{}:lookup(g.frames.front());
    auto gen=pos?pos->round.roundGeneration:g.generation;
    // A cross-round rejection belongs to the earliest proven position,
    // independent of the faulty card's index or its completion order.
    if (!g.publishNs)
        for (const auto& member:g.frames)
            if (auto p=lookup(member)) gen=std::min(gen,p->round.roundGeneration);
    auto &row=summaries_[gen];
    const RoundIdentity owner{captureSession_,gen};
    std::set<RoundIdentity> other;
    // Successful inspection already proved all member positions identical.
    // A failed inspection can stop at a missing member before seeing a peer
    // from another round, so inspect every available position on rejection.
    if (outcome==O::Timeout || outcome==O::Blocked || outcome==O::Capacity) {
        for (const auto& f:g.frames) {
            auto p=lookup(f);
            if (p && p->round!=owner) other.insert(p->round);
        }
    }
    if (!other.empty()) {
        row.crossRoundCandidateIds.push_back(g.id);
        row.ownedCrossRoundIds.push_back(g.id);
    }
    for (const auto& id:other) {
        auto& referenced=summaries_[id.roundGeneration];
        referenced.crossRoundAffected=true;
        referenced.crossRoundCandidateIds.push_back(g.id);
    }
    auto &s=row.status;
    ++s.sourceCandidates;
    if(mismatch) ++s.provenMismatchedGroups;
    if(outcome==O::Direct) ++s.directPassedGroups;
    if(outcome==O::Replay) ++s.replayedGroups;
    if(outcome==O::Filter) ++s.filteredOtherGroups;
    if(outcome==O::Blocked) ++s.blockedConfirmedSkewGroups;
    if(outcome==O::Timeout || outcome==O::Capacity) ++s.droppedUnconfirmedTimeoutGroups;
    if(outcome==O::Capacity) ++row.capacity;
    if(outcome==O::Timeout || outcome==O::Capacity)
        ++row.unconfirmedReasons[g.rejection?g.rejection:"capacity"];
    if(!s.firstSuspicionNs && (mismatch || g.suspect || outcome==O::Timeout || outcome==O::Blocked))
        s.firstSuspicionNs=g.ready;
    if(g.publishNs && pos) {
        row.lastReliable=pos->index;
        s.maxReplayDelayNs=std::max(s.maxReplayDelayNs,g.publishNs-g.ready);
        for(auto &frame:g.frames)
            s.maxFirstToPublishDelayNs=std::max(s.maxFirstToPublishDelayNs,g.publishNs-frame->first);
    }
}
void HostOutput::observeRound(uint64_t gen,bool freeze) {
    if (!guard_ || !captureSession_) return;
    auto& row=summaries_[gen];
    if (row.factsFrozen) return;
    const auto& live=monitor_.status;
    row.frozenCardCount=live.cardCount;
    if (live.trustedPeriodNs && !live.rechecking) {
        row.everHadTrustedPeriod=true;
        row.frozenTrustedPeriodNs=live.trustedPeriodNs;
        row.frozenPeriodSource=live.periodSource;
    }
    row.roundOriginUnknown|=live.originUnknown;
    row.factsFrozen=freeze;
}
void HostOutput::summarize(uint64_t gen,bool terminal) {
    if (!guard_ || !summaries_.count(gen)) return;
    auto &stored=summaries_.at(gen);
    const auto& live=monitor_.status;
    if (!stored.factsFrozen && gen==normalizerSnapshot().roundGeneration) observeRound(gen,terminal);
    auto& facts=stored.status;
    facts.cardCount=stored.frozenCardCount;
    facts.periodSource=stored.frozenPeriodSource;
    facts.trustedPeriodNs=stored.frozenTrustedPeriodNs;
    if (live.detected && live.measurementSession==captureSession_) {
        if (gen>=live.detectedRoundGeneration) {
            facts.detected=true;
            facts.detectedAtNs=live.detectedAtNs;
            facts.detectedRoundGeneration=live.detectedRoundGeneration;
            facts.referenceCard=live.referenceCard;
            facts.cardObserved=live.cardObserved;
            facts.offsetFromReference=live.offsetFromReference;
        } else if (facts.blockedConfirmedSkewGroups) stored.tailBlockedByLaterSkew=true;
    }
    const bool unconfirmed=stored.crossRoundAffected || stored.tailBlockedByLaterSkew || facts.droppedUnconfirmedTimeoutGroups ||
                           facts.provenMismatchedGroups || facts.blockedConfirmedSkewGroups;
    facts.state=facts.detected ? SyncAdmissionState::ConfirmedSkew :
                !stored.everHadTrustedPeriod ? SyncAdmissionState::Probing :
                unconfirmed ? SyncAdmissionState::Unconfirmed : SyncAdmissionState::Synced;
    stored.terminal|=terminal;
    auto report=stored;
    for(int card=0;card<int(processors_.size());++card) {
        const auto &seen=report.received[card];
        if(seen.size()<report.span && std::none_of(report.gaps.begin(),report.gaps.end(),
            [&](const auto& gap){return gap.card==card && gap.positionBegin==seen.size() &&
                                       gap.positionEnd+1==report.span;})) {
            CardPositionGap gap;
            gap.round={captureSession_,gen}; gap.card=card;
            gap.positionBegin=seen.size(); gap.positionEnd=report.span-1;
            gap.evidence="missing_round_tail";
            report.gaps.push_back(gap);
        }
    }
    report.incomplete=report.roundOriginUnknown || report.crossRoundAffected || facts.detected ||
        unconfirmed || !report.gaps.empty() || facts.unresolvedFrames ||
        report.output->evicted || report.output->discarded;
    stored.incomplete=report.incomplete;
    scan_.updateSyncSummary(gen,report);
}
std::optional<SyncAdmission::Position> HostOutput::lookup(Frame f) {
    auto n=converter_.normalization(f);
    if (!n || n->measurementSession!=captureSession_ || n->startupUnresolved) return {};
    auto pos=n->logicalTriggerIndex<0 ? n->startupControls-n->controlsRemaining :
        n->startupControls+n->logicalTriggerIndex;
    return SyncAdmission::Position{{n->measurementSession,n->roundGeneration},int64_t(pos)};
}
void HostOutput::settleGuard(bool force,Time now) {
    if (!guard_ || !captureSession_) return;
    if (!now) now=clock_();
    drainReview(now,force);
    monitor_.flush(now,force);
    auto& s=monitor_.status;
    positions_.flush(now,s.trustedPeriodNs,force,[this](const auto& r){commit(r);});
    admission_.poll(now,s,[this](Frame x){return lookup(x);},force);
    if(force) finishSummaries(false);
}
void HostOutput::commit(const CommonRoundTracker::Result& r) {
    if (r.vacant) {
        const auto [base,gen]=*std::prev(origins_.upper_bound(r.position));
        preBoundarySnapshot_=normalizerSnapshot();
        boundaryObservedNs_=clock_();
        const auto n=normalizer_->commitCommonPosition(captureSession_,gen,r.position-base,
            preBoundarySnapshot_.lastDistinctTriggerSeq,0,ringImagingTriggerLimit_,true,true);
        auto &row=summaries_[gen];
        row.span=r.position-base+1; row.controls=n.startupControls;
        if(n.roundComplete) {
            const auto last=preBoundarySnapshot_.lastDistinctTriggerTimeNs;
            countIdle_={{captureSession_,gen+1},last,last};
            origins_[r.position+1]=gen+1;
            auto end=normalizerSnapshot();
            observeRound(gen,true);
            summarize(gen);
            scan_.close(gen,end.lastCompletedPhysicalDistinctCount,end.lastCompletedStartupFilteredCount,"Count");
        }
        return;
    }
    auto item=pending_.extract(r.frame.get());
    if(item.empty()) return;
    auto& binding=item.mapped();
    if (r.discontinuity) {
        auto &s=monitor_.status;
        if(!s.originUnknown) {
            s.originUnknown=true;
            brokenRun_=binding.assembly.scanRun;
            admission_.poll(clock_(),s,[this](Frame x){return lookup(x);},true);
            const auto snap=normalizerSnapshot();
            observeRound(snap.roundGeneration,true);
            summarize(snap.roundGeneration);
            scan_.close(snap.roundGeneration,snap.currentPhysicalDistinctCount,snap.currentStartupFilteredCount,
                QString("sequence_discontinuity %1→%2").arg(snap.lastDistinctTriggerSeq).arg(r.frame->trigger));
            for(int c=0;c<int(auditCards_.size());++c)
                if(auto row=auditCards_[c].open) {
                    row->totals.partial=true;
                    sealCard(c,row->round);
                }
            summarize(snap.roundGeneration,true);
            normalizer_->breakCommonSegment();
            previousDisplay_=currentDisplay_;
            currentDisplay_={};
            currentDisplay_.round={captureSession_,snap.roundGeneration+1};
            monitor_.onTimeoutBoundary();
            steps_={};
        }
        unresolved(r.frame,binding,"sequence_discontinuity");
        return;
    }
    if (r.position<origins_.begin()->first || binding.request!=sourceSaveRequest_ || binding.capture!=captureId_)
        unresolved(r.frame,binding,r.evidence);
    else cardLocked(r.frame,binding.assembly,&r,binding.limit);
}
HostOutput::PendingCardItem HostOutput::bindItem(const ActiveAssembly &own,int card) {
    const auto gen=normalizerSnapshot().roundGeneration;
    auto root=sourceSaveRequest_?sourceSaveRequest_->report.dir:QString{};
    return {own,ringImagingTriggerLimit_,sourceSaveRequest_,captureId_,auditCards_[card].scope,root,gen};
}
void HostOutput::unresolved(Frame f,const PendingCardItem& item,const char* reason) {
#if defined(SYNC_REPLAY_TEST) || defined(MAINWINDOW_START_TEST_SEAM)
    fprintf(stderr,"raw isolation card=%d seq=%d first=%lld closed=%lld now=%lld T=%lld reason=%s\n",
        f->card,f->trigger,(long long)f->first,(long long)f->closed,(long long)clock_(),
        (long long)monitor_.status.trustedPeriodNs,reason);
#endif
    const auto gen=normalizerSnapshot().roundGeneration;
    if(monitor_.status.originUnknown) {
        ++monitor_.status.diagnosticFrames;
        ++segmentIndex_[f->card];
    } else {
        ++monitor_.status.unresolvedFrames;
        ++summaries_[gen].status.unresolvedFrames;
    }
    auto& active=activeAssemblies_[f->card];
    if (active.ingress==f->firstIngressId) active={};
    if (!item.request) return;
    auto& card=item.request->cards[f->card];
    auto row=std::make_shared<RawSaveAudit>();
    row->scope=item.scope;
    if (!item.scope || item.scope!=auditCards_[f->card].scope ||
        item.request!=sourceSaveRequest_ || item.capture!=captureId_) {
        ++card.rejected;
        // A gap warning may already have used the scope's one-shot alert.
        // Rejection is a separate receipt, delivered only to its origin.
        RawSaveReceipt rejected;
        rejected.card=f->card;
        rejected.capture=item.capture;
        rejected.round={f->measurementSession,item.generation};
        rejected.eventId=++scanEvent_;
        rejected.event="scope_expired";
        rejected.kind=RowKind::RejectedFragment;
        rejected.totals.otherRejected=1;
        if (item.scope)
            notifications_.push_back([scope=item.scope,rejected]{scope->publish(rejected);});
        else if (item.request->audit)
            notifications_.push_back([audit=item.request->audit,rejected]{audit(rejected);});
        return;
    }
    row->round={f->measurementSession,item.generation};
    row->fragment=row->unresolved=true;
    const auto segment=monitor_.status.originUnknown;
    const auto original=scan_.records.find(item.generation);
    const auto record=original==scan_.records.end()?nullptr:original->second;
    row->report=[req=item.request,root=item.root,segment,record](const RawSaveReceipt& receipt) {
        const auto paths=isolationPaths(root,receipt.round.measurementSession,req->report.request,segment);
        auto& count=segment?req->diagnostic:req->isolated;
        auto& confirmed=req->dirConfirmed[paths.directory];
        confirmed+=receipt.totals.confirmed;
        count+=receipt.totals.confirmed;
        if (!receipt.totals.confirmed) ++req->unconfirmed;
        auto indexFault=[&] {
            ++req->cards[receipt.card].indexFaults;
            qWarning()<<"隔离索引交付失败"<<paths.index<<"卡"<<receipt.card+1;
        };
        if (root.isEmpty() || !QDir().mkpath(paths.directory)) return indexFault();
        QFile manifest(paths.manifest);
        const auto link=confirmed && manifest.open(QIODevice::ReadOnly)
            ? QStringLiteral("[清单](%1)").arg(QFileInfo(manifest).fileName())
            : QStringLiteral("清单 未生成（本次写入未确认/队列满）");
        const auto reason=receipt.totals.queueFull?"queue_full":receipt.totals.otherRejected?"rejected":
                          receipt.totals.confirmed?"none":"write_unconfirmed";
        const auto text=QStringLiteral("请求 %1 · %2 · 卡 %3 · %4 %5 · 写入未确认 %6 · 本次拒收原因 %7 · "
                                       "当前目录确认数 %8 · 请求总累计 %5 · %9\n\n")
            .arg(req->report.request).arg(QString::fromStdString(receipt.firstFragment)).arg(receipt.card+1)
            .arg(segment?"诊断段":"未归属").arg(count).arg(req->unconfirmed).arg(reason).arg(confirmed).arg(link).toUtf8();
        QFile index(paths.index);
        if (!index.open(QIODevice::WriteOnly|QIODevice::Append) ||
            index.write(text)!=text.size() || !index.flush()) return indexFault();
        index.close();
        if (record && !scan::deliverIndex(record,paths.index)) indexFault();
    };
    row->totals.partial=true;
    const auto& report=item.request->report;
    auto root=item.root;
    converter_.tagSaveSession(f,0,item.capture);
    converter_.tagSaveUnresolved(f,item.generation,report.request,root.toStdString(),reason);
    converter_.tagAudit(f,row);
    OutputWorkers::Result rejection=OutputWorkers::Result::CardDisabled;
    if (!card.fault && workers_.pushCard(f,&rejection)) {
        ++card.admitted;
        ++row->totals.admitted;
    } else {
        ++card.rejected;
        if (rejection==OutputWorkers::Result::CardFull) {
            ++row->totals.queueFull;
            row->warn("queue_full");
        } else ++row->totals.otherRejected;
    }
    queueSeal(f->card,row->round,row);
}

void HostOutput::addPosition(Frame f,Time period) {
    const auto it=pending_.find(f.get());
    if (it==pending_.end()) return;
    if (monitor_.status.originUnknown) {
        commit({f,-1,false,0,"sequence_discontinuity",false,true});
        return;
    }
    positions_.add(f,period,f->closed,[this](const auto& r){commit(r);},it->second.deadline);
}
void HostOutput::drainReview(Time now,bool force) {
    const auto &s=monitor_.status;
    while(!reviewing_.empty()) {
        const auto f=reviewing_.front();
        if (s.originUnknown) {
            reviewing_.pop_front();
            addPosition(f,0);
            continue;
        }
        // A plan acknowledged long before this listener's first packet
        // gives us a frequency, but no absolute startup phase. Collect a
        // complete same-sequence control cohort as a raw anchor only.
        // Never use the bootstrap radius to admit an imaging group.
        const auto& evidence=steps_[f->card];
        const bool initialControl=s.periodSource==PeriodSource::ControlPlan &&
            history_[f->card].empty() && !evidence.empty() && evidence.front().run &&
            evidence.front().consecutive==0 && normalizerSnapshot().startupFilterTriggerCount &&
            std::all_of(history_.begin(),history_.end(),[](const auto& h){return h.empty();});
        const bool uncertain=s.rechecking || (!s.trustedPeriodNs && f->complete);
        const auto budget=s.rechecking ? std::min<Time>(100000000,
                                4*std::max(s.trustedPeriodNs,s.tentativePeriodNs))
                                        : SyncAdmission::kBootstrapBudgetNs;
        // At STOP or natural expiry, prove a whole raw cohort before removing
        // any member. This radius is never a trusted imaging period.
        const auto cards=processors_.size();
        if (!s.trustedPeriodNs && !s.rechecking && (force || now>f->closed+budget) &&
            cards && reviewing_.size()>=cards) {
            Time stopRadius=10000000;
            for (const auto& steps:steps_) for (const auto& x:steps)
                if (x.step>0) stopRadius=std::min(stopRadius,std::max<Time>(1,x.step/2));
            Time lo=f->first,hi=f->first;
            unsigned seen=0;
            const auto end=reviewing_.begin()+cards;
            const bool whole=std::all_of(reviewing_.begin(),end,[&](const Frame& x){
                const auto bit=1u<<x->card;
                if (!x->complete || x->measurementSession!=captureSession_ ||
                    x->trigger!=f->trigger || (seen&bit)) return false;
                seen|=bit;
                lo=std::min(lo,x->first);
                hi=std::max(hi,x->first);
                return hi-lo<stopRadius;
            });
            if (whole && std::none_of(end,reviewing_.end(),[&](const Frame& x){
                    return x->trigger==f->trigger && (seen&(1u<<x->card));
                })) {
                std::vector<Frame> cohort(reviewing_.begin(),end);
                reviewing_.erase(reviewing_.begin(),end);
                for (const auto& member:cohort)
                    addPosition(member,2*stopRadius);
                continue;
            }
        }
        // An already committed Count tail and its own +1 successor identify
        // the new raw position even when the other card is still assembling
        // the old tail. This does not establish a period or admit a sync group.
        const auto &lane=history_[f->card];
        if(uncertain && !lane.empty() && lane.back().n.isFinalLogicalTrigger &&
           lane.back().n.roundGeneration+1==normalizerSnapshot().roundGeneration &&
           diffTriggerSeq(f->trigger,lane.back().n.triggerSeq)==1 && f->first>lane.back().first &&
           std::any_of(activeAssemblies_.begin(),activeAssemblies_.end(),[&](const auto &a) {
               return a.session==captureSession_ && a.trigger==lane.back().n.triggerSeq &&
                      a.ingress && a.first<f->first;
           })) {
            reviewing_.pop_front();
            addPosition(f,s.trustedPeriodNs);
            continue;
        }
        // Use a compact raw cohort only. A contradicted control plan is
        // not a valid clock for this projection. Sync still requires the
        // independent period proof and strict half-period test.
        const auto rawStep=initialControl?0:(s.rechecking ? s.tentativePeriodNs : s.trustedPeriodNs);
        const auto radius=std::min<Time>(1000000,rawStep?std::max<Time>(1,rawStep/2):1000000);
        unsigned members=0;
        if(initialControl && !positions_.pending() && !force && reviewing_.size()<processors_.size() &&
           now<=f->closed+std::min<Time>(2*s.trustedPeriodNs,100000000)) break;
        const bool compactHead=(uncertain || initialControl) && reviewing_.size()>=processors_.size() &&
            std::all_of(reviewing_.begin(),reviewing_.begin()+processors_.size(),[&](auto &x){
                const auto bit=1u<<x->card;
                if (members&bit) return false;
                members|=bit;
                return x->complete && x->measurementSession==captureSession_ &&
                       x->trigger==f->trigger && std::abs(x->first-f->first)<radius;
            });
        if (compactHead) {
            for(size_t i=0;i<processors_.size();++i) {
                auto member=reviewing_.front();
                reviewing_.pop_front();
                addPosition(member,2*radius);
            }
            continue;
        }
        // A delayed completion can be one position behind a fast peer.
        // Retain both committed identities across the Count boundary. A
        // matching old tail can be resolved immediately, even during a
        // frequency review. The next head still needs independent proof.
        bool witnessed=false, closePeer=false;
        if (uncertain && s.rechecking && !lane.empty() && f->complete &&
            diffTriggerSeq(f->trigger,lane.back().n.triggerSeq)==1 && f->first>lane.back().first) {
            for(const auto& peer:history_) {
                if(&peer==&lane) continue;
                for(auto it=peer.rbegin();it!=peer.rend() && it-peer.rbegin()<2;++it) {
                    if(it->n.triggerSeq!=f->trigger) continue;
                    const auto dist=std::abs(it->first-f->first);
                    witnessed |= dist<s.trustedPeriodNs;
                    closePeer |= dist<radius;
                }
            }
        }
        if (closePeer || (witnessed && lane.back().n.isFinalLogicalTrigger)) {
            reviewing_.pop_front();
            addPosition(f,closePeer?2*radius:s.trustedPeriodNs);
            continue;
        }
        if (uncertain && !force && now<=f->closed+budget &&
            std::count_if(reviewing_.begin(),reviewing_.end(),[&](auto &x){return x->card==f->card;})<8)
            break;
        reviewing_.pop_front();
        auto period=s.trustedPeriodNs;
        if (uncertain) {
            // Raw-only fallback for a short run. Require a compact, complete
            // cohort, never the bootstrap search radius as a sync proof.
            const auto peers=std::count_if(reviewing_.begin(),reviewing_.end(),[&](auto &x){
                return x->card!=f->card && std::abs(x->first-f->first)<radius;
            });
            const bool projected=std::any_of(history_.begin(),history_.end(),[&](const auto& peer){
                return &peer!=&lane && !peer.empty() && peer.back().n.triggerSeq==f->trigger &&
                       std::abs(peer.back().first-f->first)<radius;
            });
            if (!peers && !projected && !witnessed && !positions_.pending() && f->complete && s.rechecking) {
                commit({f,-1,false,0,"period_unconfirmed"});
                continue;
            }
            period=witnessed?s.trustedPeriodNs:2*radius;
        }
        addPosition(f,period);
    }
}

bool HostOutput::validateRun(SyncAdmission::Group& candidate) {
    const auto& frames=candidate.frames;
    auto &s=monitor_.status;
    scan::Run run;
    bool active=false, missing=false, chained=true, terminal=true;
    for (const auto &f:frames) {
        if(!f || f->card<0 || f->card>=int(steps_.size())) return false;
        const auto &steps=steps_[f->card];
        auto it=std::find_if(steps.rbegin(),steps.rend(),[&](auto &v){
            return v.ingress==f->firstIngressId && v.first==f->first;
        });
        if(it==steps.rend()) return false;
        if (it->run) {
            if(run && run!=it->run && (run->connection!=it->run->connection ||
                run->operation!=it->run->operation || run->plan.runId!=it->run->plan.runId ||
                run->sent!=it->run->sent ||
                run->plan.pulses[7].period!=it->run->plan.pulses[7].period)) return false;
            run=it->run;
        }
        active|=it->plan>0;
        missing|=!it->plan;
        chained &= it->step>0 && std::abs(it->step-s.trustedPeriodNs)<s.trustedPeriodNs/2;
        terminal &= it->run && it->run->end.load()>0 && it->run->ack.load()>0 &&
                    it->run->plan.hasDaq && it->run->plan.pulses[7].period &&
                    it->first>it->run->sent && uint64_t(it->first-it->run->sent)/20>=it->run->plan.pulses[7].delay &&
                    it->run->valid && !it->run->invalid[7] &&
                    it->run->result.counts[7]==it->consecutive && it->consecutive>1 &&
                    it->first>it->run->end.load() && it->first-it->run->end.load()<s.trustedPeriodNs/2;
    }
    // An ended plan no longer supplies timing evidence. Its acknowledged
    // identity still distinguishes the same observed run from a new START.
    if (run && run->ack.load()>0 && run->plan.hasDaq && run->plan.pulses[7].period &&
        std::all_of(frames.begin(),frames.end(),[&](const Frame& f){return f->first>run->sent;}))
        candidate.run=SyncAdmission::RunIdentity{run->connection,run->operation,run->plan.runId,
                                                run->sent,Time(run->plan.pulses[7].period)*20};
    if(s.periodSource!=PeriodSource::ControlPlan || !missing) return true;
    if(active) return chained;
    if(terminal && chained) return true;
    // No member associates this group with the control run. Train externally.
    if (!s.rechecking) {
        s.periodSource=PeriodSource::Unknown;
        s.trustedPeriodNs=0;
        ++s.periodVersion;
    }
    return true;
}

void HostOutput::card(Frame f){
    if(!f)return;
    Dispatch dispatch(*this);
    // Consume only the exact ingress, including on early returns below.
    ActiveAssembly own;
    auto take=[&](ActiveAssembly& h) {
        if (h.ingress==f->firstIngressId && h.session==f->measurementSession &&
            h.first==f->first && h.trigger==f->trigger) {
            own=h;
            h={};
        }
    };
    take(reportHeads_.at(f->card));
    auto buffered=bufferedHeads_.find({f->card,f->firstIngressId});
    if (buffered!=bufferedHeads_.end()) {
        take(buffered->second);
        if (!buffered->second.session) bufferedHeads_.erase(buffered);
    }
    if (!guard_ || tails_.at(f->card).matches(f)) {
        cardLocked(f,own,nullptr,ringImagingTriggerLimit_);
        return;
    }
    if (!captureSession_ || captureSession_!=f->measurementSession || pending_.count(f.get())) return;
    if (monitor_.status.originUnknown) {
        auto run=own.scanRun;
        const auto start=run?run->sent+Time(run->plan.pulses[7].delay)*20:0;
        const bool newRun=run && run!=brokenRun_ && run->plan.hasDaq &&
            run->plan.pulses[7].period && run->ack.load()>0 && !run->end.load() &&
            (!brokenRun_ || (brokenRun_->end.load()>0 && run->sent>=brokenRun_->end.load() &&
             (run->operation!=brokenRun_->operation || run->connection!=brokenRun_->connection))) &&
            f->complete && f->first>=start && f->first-start<Time(run->plan.pulses[7].period)*10;
        if (!newRun) {
            auto item=bindItem(own,f->card);
            unresolved(f,item,"sequence_discontinuity");
            return;
        }
        monitor_.status.originUnknown=false;
        resetPositions();
        history_.assign(processors_.size(),{});
        if(segmentBinder_) segmentBinder_(captureSession_,normalizerSnapshot().roundGeneration);
        segmentIndex_={};
    }
    auto& history=history_[f->card];
    for (const auto& h:history) {
        if ((h.ingress && h.ingress==f->firstIngressId && h.first==f->first) ||
            (h.n.triggerSeq==f->trigger && h.first==f->first)) return;
    }
    const Time now=clock_();
    auto snap=normalizerSnapshot();
    if (f->complete && countIdle_.round.valid()) {
        // A delayed member of a committed Count tail cannot renew the gap.
        const bool oldTail=std::any_of(history_.begin(),history_.end(),[&](const auto& lane){
            return !lane.empty() && lane.back().n.isFinalLogicalTrigger &&
                   lane.back().n.roundGeneration+1==snap.roundGeneration &&
                   lane.back().n.triggerSeq==f->trigger && f->first-countIdle_.committed<snap.timeoutResetNs;
        });
        if (!oldTail && checkCountIdle(f->first,now,true)) snap=normalizerSnapshot();
    }
    if (snap.timeoutResetNs && snap.hasLastDistinctTrigger &&
        f->first-snap.lastDistinctTriggerTimeNs>=snap.timeoutResetNs) {
        settleGuard(true,now);
        preBoundarySnapshot_=normalizerSnapshot();
        if (normalizer_->timeoutBoundaryIfIdle(f->first)) {
            monitor_.onTimeoutBoundary();
            resetPositions();
            snap=normalizerSnapshot();
        }
    }
    admission_.poll(now,monitor_.status,[this](Frame x){return lookup(x);});
    Time period=0;
    if (const auto& run=own.scanRun; run && run->plan.hasDaq && run->ack.load()>0 &&
        f->first>run->sent && uint64_t(f->first-run->sent)/20>=run->plan.pulses[7].delay) {
        const auto end=run->end.load();
        if (!end || f->first<=end) period=Time(run->plan.pulses[7].period)*20;
    }
    auto &steps=steps_[f->card];
    Time step=0;
    // A terminal count is meaningful only if we observed the run origin.
    // Do not restart the count at an arbitrary mid-run observation.
    unsigned consecutive=0;
    if (period && own.scanRun) {
        const auto origin=own.scanRun->sent+Time(own.scanRun->plan.pulses[7].delay)*20;
        if (f->first>=origin && f->first-origin<period+period/2) consecutive=1;
    }
    if (!steps.empty() && diffTriggerSeq(f->trigger,steps.back().seq)==1) {
        step=f->first-steps.back().first;
        if (own.scanRun && steps.back().consecutive && own.scanRun==steps.back().run && step>0 &&
            std::abs(step-Time(own.scanRun->plan.pulses[7].period)*20)<
                Time(own.scanRun->plan.pulses[7].period)*10)
            consecutive=steps.back().consecutive+1;
    }
    if(f->complete) {
        steps.push_back({f->firstIngressId,f->first,step,period,f->trigger,own.scanRun,consecutive});
        if(steps.size()>64) steps.pop_front();
    }
    monitor_.observe(*f,period,now,snap.roundGeneration);
    if (snap.span) observeRound(snap.roundGeneration);
    auto& item=pending_[f.get()];
    item=bindItem(own,f->card);
    item.timing.period=monitor_.status.trustedPeriodNs;
    if (period) {
        const auto& run=*own.scanRun;
        item.timing.run=SyncAdmission::RunIdentity{run.connection,run.operation,run.plan.runId,run.sent,period};
    }
    reviewing_.push_back(f);
    drainReview(now,false);
    if (admission_.pending())
        admission_.poll(now,monitor_.status,[this](Frame x){return lookup(x);});
}

void HostOutput::cardLocked(Frame f,ActiveAssembly own,const CommonRoundTracker::Result* position,uint64_t limit) {
    PhysicalRoundClassification classification;
    bool preBoundaryLate=false, unknownStartup=false;
    if(normalizer_){
        preBoundarySnapshot_=normalizer_->snapshot();
        boundaryObservedNs_ = f->closed > 0 ? f->closed : normalizationTime(f);
        const auto& priorTail=tails_.at(f->card);
        if (priorTail.matches(f) && !waitingForFailedCount(f->card,priorTail.round)) {
            // The already-bound ingress token identifies an old assembly even
            // if no card completed that trigger before Timeout. It must not
            // enter the new distinct path from either card() or sync().
            classification.measurementSession=priorTail.round.measurementSession;
            classification.roundGeneration=priorTail.round.roundGeneration;
            classification.triggerSeq=f->trigger;
            classification.policy=priorTail.policy;
            // A token identifies the old assembly, not a new logical column.
            // Remember its bounded identity for another card with the same seq.
            if (!guard_) classification=normalizer_->bindKnownOldTail(classification);
        } else if (position) {
            auto origin=std::prev(origins_.upper_bound(position->position));
            const auto gen=origin->second;
            const auto pos=position->position-origin->first;
            classification=normalizer_->commitCommonPosition(captureSession_,gen,pos,f->trigger,
                normalizationTime(f),limit,position->first);
            if (classification.roundComplete) {
                const Time last=std::max(preBoundarySnapshot_.lastDistinctTriggerTimeNs,f->first);
                countIdle_={{captureSession_,gen+1},last,last};
                origins_[position->position+1]=gen+1;
                if (origins_.size()>64) origins_.erase(origins_.begin());
            }
            if (classification.newDistinct && !classification.roundComplete) countIdle_={};
            auto& h=history_[f->card];
            h.push_back({f->firstIngressId,f->first,classification});
            if (h.size()>64) h.pop_front();
#ifdef MAINWINDOW_START_TEST_SEAM
            fprintf(stderr,"raw c=%d seq=%d gen=%llu pos=%lld complete=%d t=%lld T=%lld recheck=%d\n",
                f->card,f->trigger,(unsigned long long)gen,(long long)pos,f->complete,
                (long long)f->first,(long long)monitor_.status.trustedPeriodNs,monitor_.status.rechecking);
#endif
            observeRound(gen,classification.roundComplete);
            auto& report=summaries_[gen];
            report.span=std::max<uint64_t>(report.span,pos+1);
            report.controls=classification.startupControls;
            if(!report.begin) report.begin=f->first;
            report.end=std::max(report.end,f->closed);
            auto &seen=report.received[f->card];
            if(seen.size()<=size_t(pos)) seen.resize(pos+1);
            seen[pos]=f->complete;
            auto& range=report.sequences.try_emplace(f->card,f->trigger,f->trigger).first->second;
            range.second=f->trigger;
            for (auto start=position->gapBegin;start<position->position;) {
                auto next=origins_.upper_bound(start);
                if (next==origins_.begin()) break;
                auto [base,generation]=*std::prev(next);
                auto end=next==origins_.end()?position->position:std::min(position->position,next->first);
                CardPositionGap gap;
                gap.card=f->card;
                gap.round={captureSession_,generation};
                gap.positionBegin=start-base;
                gap.positionEnd=end-base-1;
                gap.evidence=generation==gen ? position->evidence : "missing_round_tail";
                gap.hasNextSeq=true;
                gap.nextTriggerSeq=f->trigger;
                if (h.size()>1) { gap.hasPrevSeq=true; gap.prevTriggerSeq=h[h.size()-2].n.triggerSeq; }
                summaries_[generation].gaps.push_back(gap);
                if (generation!=gen) summarize(generation);
                start=end;
            }
            if(position->first && pos<=1) finishSummaries(false);
            while (summaries_.size()>64 && summaries_.begin()->second.terminal)
                summaries_.erase(summaries_.begin());
        } else {
            const auto& old=preBoundarySnapshot_;
            const auto observed=normalizationTime(f);
            const RoundIdentity oldId{old.measurementSession,old.roundGeneration};
            // Match an already-open old assembly across cards before
            // classify can treat a post-cutoff packet as a new distinct.
            // A cache/tail hit does not itself produce a Timeout; the idle
            // watermark or the next genuinely new trigger still owns it.
            const bool afterOldCutoff=oldId.valid() && old.measurementSession==f->measurementSession &&
                old.hasLastDistinctTrigger && old.timeoutResetNs>0 && observed>old.lastDistinctTriggerTimeNs &&
                observed-old.lastDistinctTriggerTimeNs>=old.timeoutResetNs;
            const bool matchesOld=afterOldCutoff && std::any_of(activeAssemblies_.cbegin(),activeAssemblies_.cend(),
                [&](const auto& a){return a.round==oldId && a.ingress && a.ingress!=f->firstIngressId &&
                    a.first>0 && a.first-old.lastDistinctTriggerTimeNs<old.timeoutResetNs &&
                    a.trigger && *a.trigger==f->trigger;});
            if (matchesOld) {
                preBoundaryLate=true;
                if (auto cached=normalizer_->cachedClassification(f->measurementSession,f->trigger))
                    classification=*cached;
                else {
                    // Quarantine this particular late card only. A genuine old
                    // card can still complete BEFORE Timeout and must consume
                    // its original K/scan slot, not inherit a guess from here.
                    classification.measurementSession=oldId.measurementSession;
                    classification.roundGeneration=oldId.roundGeneration;
                    classification.triggerSeq=f->trigger;
                    classification.policy=old.policy;
                    unknownStartup=old.currentStartupFilteredCount<old.startupFilterTriggerCount;
                }
            } else {
                classification=normalizer_->classify(f->measurementSession,f->trigger,
                                                    observed,ringImagingTriggerLimit_);
            }
        }
        if (f->complete && captureSession_ && f->measurementSession == captureSession_
            && classification.measurementSession == captureSession_ && f->card >= 0 && f->card < MAX_CARDS) {
            const RoundIdentity key{classification.measurementSession, classification.roundGeneration};
            auto *slot = key == currentDisplay_.round ? &currentDisplay_
                       : key == previousDisplay_.round ? &previousDisplay_ : nullptr;
            ++reportCounts_[key].complete[f->card];
            if (slot) ++slot->complete[f->card]; // Includes cached cards and complete startup controls.
        }
        if (classification.newDistinct && captureSession_==classification.measurementSession) {
            Time earliest=f->first;
            auto run=own.scanRun;
            auto consider=[&](const ActiveAssembly& h) {
                if (!own.ingress || !h.ingress || h.session!=captureSession_ || h.trigger!=f->trigger) return;
                if (h.first<earliest) { earliest=h.first; run=h.scanRun; }
                else if (h.first==earliest && h.scanRun!=run) run.reset();
            };
            if (!guard_) for (const auto& h:reportHeads_) consider(h);
            if (!guard_) for (const auto& entry:bufferedHeads_) if (entry.first.first!=f->card) consider(entry.second);
            scan_.trigger(classification.roundGeneration,earliest,classification.logicalTriggerIndex<0,run);
            if (classification.roundComplete) {
                const auto end=normalizer_->snapshot();
                summarize(classification.roundGeneration);
                scan_.close(classification.roundGeneration,end.lastCompletedPhysicalDistinctCount,
                            end.lastCompletedStartupFilteredCount,"Count");
            }
        }
        converter_.tagNormalization(f,classification);
        if (!monitor_.status.detected && imageEdgeSink_ && classification.newDistinct &&
            classification.decision == PhysicalTriggerDecision::LogicalScan &&
            classification.logicalTriggerIndex >= 0 && captureSession_ == classification.measurementSession) {
            const auto n = std::uint64_t(classification.logicalTriggerIndex) + 1;
            if (n == 1 || n == limit) {
                const RoundIdentity key{classification.measurementSession,classification.roundGeneration};
                notifications_.push_back([sink=imageEdgeSink_,key,n,limit,at=clock_()] {
                    sink(key,n==1,n==limit,at);
                });
            }
        }
        const auto& t=tails_.at(f->card);
        const bool token=t.matches(f);
        const bool oldControl=classification.roundGeneration==t.round.roundGeneration &&
                              classification.decision==PhysicalTriggerDecision::OperationalStartupControl;
        if (unknownStartup || classification.startupUnresolved ||
            (preBoundaryLate && classification.decision==PhysicalTriggerDecision::OperationalStartupControl)) {
            if ((unknownStartup || classification.startupUnresolved) && sourceSaveRequest_)
                reportSaveTail({classification.measurementSession,classification.roundGeneration},
                f->trigger,f->card,SaveTailOutcome::UnverifiedRound);
            auto& active=activeAssemblies_[f->card];
            if (active.session==f->measurementSession && active.ingress==f->firstIngressId && active.first==f->first) active={};
            return;
        }
        if(classification.decision==PhysicalTriggerDecision::OperationalStartupControl && (!token || oldControl)){
            const RoundIdentity control{classification.measurementSession,classification.roundGeneration};
            closeCountBefore(f->card,control);
            if (auto row=roundFor(f->card,control,&classification.policy)) ++row->totals.controls;
            // SourceCore::Decision::Timeout is a single-card packet assembly
            // timeout. It must never be promoted to a physical-round idle
            // boundary; only the normalizer's monotonic idle check owns that
            // boundary.
            auto& active=activeAssemblies_[f->card];
            if(active.session==f->measurementSession && active.ingress==f->firstIngressId && active.first==f->first)active={};
            return;
        }
    }
    const auto saveGeneration = saveSessionResolver_
        ? saveSessionResolver_(classification.measurementSession,
                               classification.roundGeneration)
        : processors_.at(f->card)->captureSaveSessionGen();
    // The resolver returns the coordinator's fail-closed sentinel for an
    // enabled lookup miss.  FrameConverter stores it on this source frame so
    // FileSaver cannot silently reuse its previous directory.
    converter_.tagSaveSession(f, saveGeneration,
        sourceSaveRequest_ && f->measurementSession == captureSession_ ? captureId_ : nullptr);
    const auto begin=SocketReceiver::now();const auto session=f->measurementSession,link=f->firstIngressId;const int card=f->card;
    auto& tail=tails_.at(card);
    const bool token=tail.matches(f);
    // A cache hit bypasses the normalizer's idle test.  Do not let a frame
    // first seen after the effective cutoff reopen the old official file in
    // the interval before the next idle poll.  This is save-only: frontend
    // and shared normalizer decisions remain untouched.
    const bool staleCached = !guard_ && preBoundarySnapshot_.measurementSession==session &&
        preBoundarySnapshot_.hasLastDistinctTrigger && preBoundarySnapshot_.timeoutResetNs>0 &&
        f->first>preBoundarySnapshot_.lastDistinctTriggerTimeNs &&
        f->first-preBoundarySnapshot_.lastDistinctTriggerTimeNs>=preBoundarySnapshot_.timeoutResetNs &&
        !classification.newDistinct && classification.roundGeneration==preBoundarySnapshot_.roundGeneration;
    // Count recovery owns saving for this card while the old request is
    // draining. Keep the normalized index and avoid Timeout's late/tail tags.
    const bool recoveringCount = waitingForFailedCount(card, {session, classification.roundGeneration});
    if(token && !recoveringCount){
        if (!tail.writerArmed && classification.logicalTriggerIndex<0) {
            // Known old for normalization, but no original writer-tail
            // admission and no established logical column (e.g. K-only).
            if (sourceSaveRequest_) reportSaveTail(tail.round,f->trigger,card,SaveTailOutcome::UnverifiedRound);
            auto& active=activeAssemblies_[card];
            if (active.session==session && active.ingress==link && active.first==f->first) active={};
            return;
        }
        const bool accept=tail.waiting && f->closed>0 && f->closed<=tail.deadline;
        converter_.tagSaveOverride(f,session,tail.round.roundGeneration,tail.generation,!accept);
        if (tail.waiting) {
            tail.waiting = false;
            const auto closing = tail.round;
            pushSaveFrame(f, classification, accept);
            if (!accept && failedBoundary_ && !failedBoundary_->count && failedBoundary_->round == closing)
                reportSaveTail(closing, f->trigger, card, SaveTailOutcome::Expired);
            sealCard(card, closing);
            auto& active = activeAssemblies_[card];
            if (active.session == session && active.ingress == link && active.first == f->first) active = {};
            finishFailedBoundary();
            return;
        }
    }else if(!recoveringCount && (preBoundaryLate || staleCached || (classification.measurementSession==timeoutSession_ && classification.roundGeneration<timeoutGeneration_))){
        converter_.tagSaveOverride(f,session,classification.roundGeneration,saveGeneration,true);
    }
    if(tail.waiting && classification.roundGeneration>tail.round.roundGeneration &&
       !recoveringCount &&
       !(failedBoundary_ && !failedBoundary_->count && failedBoundary_->round == tail.round)){
        tail.waiting=false;sealCard(card,tail.round);
    }
    const RoundIdentity round{session, classification.roundGeneration};
    if (classification.decision == PhysicalTriggerDecision::LogicalScan &&
        classification.logicalTriggerIndex>=0 && !preBoundaryLate && !staleCached &&
        (session!=timeoutSession_ || classification.roundGeneration>=timeoutGeneration_) &&
        cardSaveRounds_[card]<round) cardSaveRounds_[card]=round;
    // Publication contract: classification, save generation and any save
    // override are all tagged before this enqueue. SourceCore delivers each
    // card before publishing the corresponding sync group (also on startup).
    pushSaveFrame(f, classification);
    {auto& active=activeAssemblies_[card];if(active.session==session&&active.ingress==link&&active.first==f->first)active={};}
    if(timing_){const auto end=SocketReceiver::now();TimingRecord r;r.startNs=begin;r.endNs=end;r.session=session;r.correlation=link;r.threadId=GetCurrentThreadId();r.card=card;r.kind=std::uint16_t(TimingKind::CardEnqueue);timing_->observe(r,end-begin>=500000);}
}
void HostOutput::sync(std::uint16_t trigger,const std::vector<Frame>& frames,bool startup){
    Dispatch dispatch(*this);
    if (!guard_) { publishLocked(trigger,frames,startup,dispatch.gates); return; }
    if (monitor_.status.originUnknown) return;
    if (!captureSession_ || frames.empty() || !frames.front() ||
        frames.front()->measurementSession!=captureSession_) return;
    const auto now=clock_();
    auto pos=lookup(frames.front());
    const auto gen=pos?pos->round.roundGeneration:normalizerSnapshot().roundGeneration;
    SyncAdmission::Group candidate{trigger,frames,startup,now};
    candidate.generation=gen;
    candidate.planConflict=!validateRun(candidate);
    const auto depth=admission_.depth();
    const auto direct=monitor_.status.directPassedGroups;
    admission_.submit(std::move(candidate),monitor_,
        [this](Frame x){return lookup(x);},[&](auto& item) {
            return publishLocked(item.seq,item.frames,item.startup,dispatch.gates,&item);
        });
    auto &s=summaries_[gen].status;
    const auto& after=monitor_.status;
    if (after.directPassedGroups==direct && !after.detected)
        s.peakHeldGroups=std::max<uint64_t>(s.peakHeldGroups,std::min(depth+1,SyncAdmission::kMaxHeldGroups));
    if(depth && !admission_.pending()) finishSummaries(false);
}
SyncAdmission::PublishResult HostOutput::publishLocked(uint16_t trigger,const std::vector<Frame>& frames,
                                                       bool startup,Gates& gates,SyncAdmission::Group* candidate) {
    using Result=SyncAdmission::PublishResult;
    auto missing=[&] {
        if (candidate) candidate->rejection="missing_position";
        return Result::Expired;
    };
    // Three-state group gate (count-boundary frontend-only, task 20260929):
    //   Drop         -- startup control trigger or expired-round frame; the
    //                   whole group is discarded exactly as before, in every
    //                   mode, with the original precedence.
    //   FrontendOnly -- disableCountBoundary && LogicalScan at or beyond the
    //                   configured per-round count: the group still reaches
    //                   the frontend signal path (time/frequency windows keep
    //                   refreshing) while the imaging publisher stays frozen
    //                   (consumeSync -> deliverAssembled(imagingSubmit=false)).
    //   Pass         -- everything else keeps the verbatim previous behavior.
    // Drop outranks FrontendOnly; one FrontendOnly frame marks the whole group.
    bool filter=false;
    bool frontendOnly=false;
    RoundIdentity gateRound;
    std::uint64_t gateThreshold = 0;
    if(normalizer_){
        for(const auto& f:frames){
            if(!f)continue;
            auto existing=converter_.normalization(f);
            if (!existing && guard_) return missing();
            if (!existing) {
                // Production always delivers card() first for the same
                // Frame. Keep standalone sync fixture callers supported.
                preBoundarySnapshot_=normalizer_->snapshot();
                existing=normalizer_->classify(f->measurementSession,f->trigger,
                                              normalizationTime(f), ringImagingTriggerLimit_);
                converter_.tagNormalization(f,*existing);
            }
            const auto& classification=*existing;
            // An attribution-only old identity is never a logical imaging
            // column. This also covers a pre-watermark, quarantined late card.
            if(classification.logicalTriggerIndex<0)filter=true;
            if(classification.measurementSession==timeoutSession_ &&
               classification.roundGeneration<timeoutGeneration_)filter=true;
            if ((classification.imagingTriggerLimit || classification.policy.disableCount) &&
                classification.decision == PhysicalTriggerDecision::LogicalScan) {
                const auto threshold = classification.imagingTriggerLimit
                    ? classification.imagingTriggerLimit : classification.policy.logicalTriggers;
                if (classification.logicalTriggerIndex >= 0 &&
                    static_cast<std::uint64_t>(classification.logicalTriggerIndex) >= threshold) {
                    frontendOnly = true;
                    const RoundIdentity round{classification.measurementSession, classification.roundGeneration};
                    if (!gateRound.valid() || !(round < gateRound)) {
                        gateRound = std::max(gateRound, round);
                        gateThreshold = threshold;
                    }
                }
            }
        }
        if(filter)return Result::Filtered;
    }
    if(guard_ && !frames.empty()) {
        auto pos=lookup(frames.front());
        if(!pos) return missing();
        auto ledger=summaries_[pos->round.roundGeneration].output;
        std::lock_guard lock(outputMutex_);
        // Sample once at admission to the output ledger, including lock wait.
        if (candidate) {
            const auto at=clock_();
            if (at>candidate->deadline) return Result::Expired;
            candidate->publishNs=at;
        }
        outputs_[frames.front().get()]=ledger;
        ++ledger->queued;
    }
    const auto begin=SocketReceiver::now();
    const auto session=frames.empty()?0:frames.front()->measurementSession;
    workers_.pushSync(trigger,frames,startup,frontendOnly);
#ifdef SYNC_REPLAY_TEST
    if (onMembers) onMembers(frames);
    if (onPushSync) onPushSync(trigger);
#endif
    if(timing_){const auto end=SocketReceiver::now();TimingRecord r;r.startNs=begin;r.endNs=end;r.session=session;r.threadId=GetCurrentThreadId();r.card=-1;r.kind=std::uint16_t(TimingKind::SyncEnqueue);r.value0=std::uint32_t(frames.size());r.flags=startup?1:0;timing_->observe(r,end-begin>=500000);}
    if (frontendOnly && gateRound.valid() &&
        (!lastFrontendGateClosedRound_.valid() || lastFrontendGateClosedRound_ < gateRound)) {
        lastFrontendGateClosedRound_ = gateRound;
        gates.emplace_back(gateRound,gateThreshold);
    }
    return Result::Published;
}
PhysicalRoundNormalizer::Snapshot HostOutput::normalizerSnapshot() const{
    if(normalizer_)return normalizer_->snapshot();
    PhysicalRoundNormalizer::Snapshot result;result.firstVisibleFilterMode=false;return result;
}
void HostOutput::observe(Frame f,std::uint8_t stage,std::uint8_t reason,std::uint32_t value){
    if(!trace_)return;TraceRecord r;r.monotonicNs=SocketReceiver::now();
    r.threadId=GetCurrentThreadId();r.stage=stage;r.reason=reason;r.value=value;
    if(f){r.session=f->measurementSession;r.correlation=f->firstIngressId;
        r.card=f->card;r.trigger=f->trigger;r.packet=f->basePacket;r.sourceIPv4=f->sourceIPv4;}
    trace_->push(r);
}
HostOutput::SaveTailOutcome HostOutput::enqueueSaveFrame(const Frame& frame,
    const PhysicalRoundClassification& classification, bool eligible)
{
    if (!sourceSaveRequest_) return SaveTailOutcome::Rejected;
    const int c=frame->card;
    auto& card=sourceSaveRequest_->cards[c];
    auto& slot=auditCards_[c];
    const auto route=converter_.saveRoute(frame);
    const auto id=route.round;
    const bool waiting=waitingForFailedCount(c,id);
    RawAuditPtr row;
    if (slot.scope && id.valid()) {
        if (waiting && !eligible) {
            // A quarantined frame in R+1 must not close a recoverable R.
            row=slot.open;
        } else if (id.measurementSession!=slot.scope->session || id<slot.first) {
            ++card.rejected;
            ++slot.interruptions;
            slot.scope->warn(id,"unbound_identity");
            return SaveTailOutcome::BindingUnavailable;
        } else {
            closeCountBefore(c,id);
            if (slot.count==id && frame->closed>slot.deadline) sealCard(c,id);
            const RoundIdentity classified{classification.measurementSession, classification.roundGeneration};
            row=roundFor(c,id,id==classified ? &classification.policy : nullptr);
            if (!row) {
                row=std::make_shared<RawSaveAudit>();
                row->scope=slot.scope;
                row->round=id;
                row->fragment=true;
                row->totals.partial=true;
                converter_.tagSaveOverride(frame,id.measurementSession,id.roundGeneration,
                                           route.generation,true);
            }
        }
    }
    if (row) {
        if (!frame->complete) { ++row->totals.incomplete; row->warn("source_incomplete"); }
        if (eligible && !route.tail && !route.late && !row->fragment) {
            if (!row->totals.partial && route.index!=row->nextIndex) {
                if (guard_ && route.index>row->nextIndex) {
                    row->totals.positionGaps+=route.index-row->nextIndex;
                    row->warn("position_gap");
                } else {
                    row->totals.orderUnknown=true;
                    row->warn("logical_order");
                }
            }
            row->nextIndex=route.index+1;
        }
        converter_.tagAudit(frame,row);
    }
    const bool fault=card.fault.load();
    const bool missing=route.generation==AutoSaveRoundCoordinator::kFailedGeneration;
    OutputWorkers::Result rejection=OutputWorkers::Result::CardDisabled;
    SaveTailOutcome outcome=SaveTailOutcome::Rejected;
    if (eligible && !fault && !missing && workers_.pushCard(frame,&rejection)) {
        ++card.admitted;
        if (row) ++row->totals.admitted;
        outcome=frame->complete ? SaveTailOutcome::Admitted : SaveTailOutcome::SourceIncomplete;
    } else {
        ++card.rejected;
        const char* reason="rejected";
        if (fault) {
            outcome=SaveTailOutcome::WriterFault;
            if (row) ++row->totals.writerRejected;
            reason="writer_fault";
        } else if (missing) {
            outcome=SaveTailOutcome::BindingUnavailable;
            if (row) ++row->totals.binding;
            reason="binding_missing";
        } else if (rejection==OutputWorkers::Result::CardFull) {
            outcome=SaveTailOutcome::QueueFull;
            if (row) ++row->totals.queueFull;
            reason="queue_full";
        } else if (row) {
            if (!eligible && (route.late || waiting)) ++row->totals.excluded;
            else ++row->totals.otherRejected;
        }
        if (row && (eligible || missing || fault || !(route.late || waiting))) row->warn(reason);
    }
    if (row && row->fragment) queueSeal(c,id,row);
    else if (slot.count==id && id.valid() && route.final) sealCard(c,id);
    return outcome;
}

void HostOutput::updateSaveHealth(int card, bool notify)
{
    if (!writerSaveRequest_ || savers_[card]->isSaving()) return;
    auto& request = *writerSaveRequest_;
    if (request.cards[card].fault.exchange(true)) return;
    --request.healthy;
    if (notify && request.healthChanged)
        request.healthChanged(request.healthy, int(savers_.size()));
}

void HostOutput::consumeCard(Frame f){
    const auto begin=SocketReceiver::now();
    const auto row=converter_.audit(f);
    if (!writerSaveRequest_ || writerSaveRequest_->cards[f->card].fault.load()) {
        if (row) { ++row->totals.discarded; row->warn("admitted_discard"); }
        observe(f, 5, std::uint8_t(OutputWorkers::Result::SavingDiscard));
        return;
    }
    auto* saver = savers_[f->card];
    saver->setWriteAudit(row);
    const auto acceptedBefore = saver->acceptedCount();
    DataProcessor::DeliveryResult result;
    try {
        auto group = converter_.convertForSave(f);
        result = processors_.at(f->card)->deliverAssembled(group, true, false);
    } catch (...) {
        result.exception = true;
    }
    saver->setWriteAudit({});
    if (row && (result.exception || !result.saveAccepted)) {
        ++row->totals.consumerFailed;
        row->warn(saver->isSaving() ? "consumer_failed" : "writer_fault");
    }
    if (result.exception) {
        if (acceptedBefore == saver->acceptedCount())
            ++writerSaveRequest_->cards[f->card].callbackFailures;
        saver->failSaveCallback();
    }
    updateSaveHealth(f->card);
    // stage 7: 0 save consumer result, 1 frontend enqueue accepted,
    // 2 frontend submit result (FrontendSubmitResult), 3 publisher returned,
    // 4 exception, 5 session stale after conversion.
    // The card worker owns raw save only; reason 1/2 describe frontend queue
    // admission and never masquerade as the asynchronous Ring outcome.
    observe(f,7,0,std::uint32_t(result.save));
    if(result.exception)observe(f,7,4);
    if(timing_){const auto end=SocketReceiver::now();TimingRecord r;r.startNs=begin;r.endNs=end;r.session=f->measurementSession;r.correlation=f->firstIngressId;r.threadId=GetCurrentThreadId();r.card=f->card;r.kind=std::uint16_t(TimingKind::CardWorker);r.value0=std::uint32_t(result.save);timing_->observe(r,end-begin>=500000);}
}
void HostOutput::consumeSync(const SyncFrame& sync){
    std::lock_guard<std::mutex> lock(normalizationMutex_);
    const auto begin=SocketReceiver::now();
    std::vector<TriggerGroupPtr> groups;groups.reserve(sync.cards.size());
    for(auto f:sync.cards)groups.push_back(converter_.convert(f));
    if(!workers_.isCurrentSession(sync.session)){for(auto f:sync.cards)observe(f,7,5);return;}
    for(std::size_t i=0;i<groups.size();++i){auto f=sync.cards[i];
        // beyondCountBoundary groups submit to the frontend signal path only:
        // imagingSubmit=false freezes the imaging publisher for this group;
        // every Pass group keeps the verbatim imagingSubmit=true behavior.
        auto result=processors_.at(f->card)->deliverAssembled(groups[i],false,true,
                                                              !sync.beyondCountBoundary);
        // reason 1/2 record the frontend enqueue outcome only.  The final Ring
        // Accepted/QueueFull/Busy/Disabled outcome stays with ImagingBypass/Ring.
        observe(f,7,1,result.frontendAccepted);
        observe(f,7,2,std::uint32_t(result.frontendSubmit));
        observe(f,7,3,result.publisherAccepted);
        if(result.exception)observe(f,7,4);
    }
    if(timing_){const auto end=SocketReceiver::now();TimingRecord r;r.startNs=begin;r.endNs=end;r.session=sync.session;r.threadId=GetCurrentThreadId();r.card=-1;r.kind=std::uint16_t(TimingKind::SyncWorker);r.value0=std::uint32_t(sync.cards.size());timing_->observe(r,end-begin>=500000);}
}
std::uint64_t HostOutput::configureSaving(std::shared_ptr<SaveRequest> request,
                                          std::function<void()> apply)
{
    const auto generation = workers_.reserveSavingConfiguration();
    if (request && !request->report.request) request->report.request=generation;
    auto control = [this, request = std::move(request), generation, apply = std::move(apply)]() mutable {
        if (guard_) drainReview(clock_(),true);
        if (guard_) positions_.flush(clock_(),monitor_.status.trustedPeriodNs,true,
            [this](const auto& r){commit(r);});
        finishCapture("request");
        if (request) failedBoundary_.reset();
        sourceSaveRequest_ = std::move(request);
        const auto snapshot=captureSession_ ? normalizerSnapshot() : PhysicalRoundNormalizer::Snapshot{};
        if (sourceSaveRequest_ && sourceSaveRequest_->activate &&
            !sourceSaveRequest_->activate(snapshot)) {
            const auto rejected=std::move(sourceSaveRequest_);
            workers_.configureSaving(false,[this,rejected] {
                settleSaveRequest(false);
                for (int card=0;card<int(savers_.size());++card) {
                    FileSaver::SaveResult result{}; result.cardId=card; result.rejected=1;
                    if (rejected->settled) rejected->settled(result);
                }
                if (rejected->healthChanged) rejected->healthChanged(0,int(savers_.size()));
            },generation);
            return;
        }
        if (sourceSaveRequest_) {
            if (!sourceSaveRequest_->report.resolve)
                scan_.manual=scan::target(sourceSaveRequest_->report.dir);
            beginCapture(snapshot);
        }
        workers_.configureSaving(bool(sourceSaveRequest_), std::move(apply), generation);
    };
    if (waitingForFailedBoundary()) deferredSaveControls_.push_back(std::move(control));
    else control();
    return generation;
}

void HostOutput::applySaveRequest(const std::shared_ptr<SaveRequest>& request,
                                  const std::function<void(FileSaver&)>& apply)
{
    settleSaveRequest(false);
    writerSaveRequest_ = request;
    for (std::size_t card = 0; card < savers_.size(); ++card) {
        auto* saver = savers_[card];
        request->cards[card].confirmedAtStart = saver->savedCount();
        try { apply(*saver); }
        catch (...) { saver->failSaveCallback(); }
        updateSaveHealth(int(card), false);
    }
    if (request->healthChanged) request->healthChanged(request->healthy, int(savers_.size()));
}

void HostOutput::settleSaveRequest(bool reconfigure)
{
    auto request = std::move(writerSaveRequest_);
    if (!request) return;
    for (std::size_t card = 0; card < savers_.size(); ++card) {
        auto* saver = savers_[card];
        const auto& totals = request->cards[card];
        FileSaver::SaveResult result{};
        result.cardId = int(card);
        try {
            result = reconfigure ? saver->suspendForSourceRestart() : saver->stopSaving();
        } catch (...) {
            saver->failSaveCallback();
            result.confirmed = saver->savedCount() - totals.confirmedAtStart;
            result.failed = totals.admitted - std::min(totals.admitted, result.confirmed);
            result.ioFault = true;
            result.configurationSegment = reconfigure;
        }
        result.ioFault = result.ioFault || totals.fault.load();
        result.admitted = totals.admitted;
        result.rejected = totals.rejected;
        result.confirmed = std::min(result.confirmed, result.admitted);
        const auto unconfirmed = result.admitted - result.confirmed;
        result.failed = std::min(unconfirmed, result.failed + totals.callbackFailures);
        result.discarded = unconfirmed - result.failed;
        if (!reconfigure) saver->setSessionDirResolver({});
        if (request->settled) request->settled(result);
    }
}

std::uint64_t HostOutput::startSaving(const QString& dir, int count, const QString& suffix,
                                     std::function<QString(std::uint64_t)> directoryFor,
                                     SaveResultSink settled, SaveHealthSink health,
                                     RawSaveSink audit, Activate activate, scan::Request report)
{
    Dispatch dispatch(*this);
    auto request = std::make_shared<SaveRequest>(savers_.size(), std::move(settled), std::move(health));
    request->audit=std::move(audit);
    report.dir=dir; report.suffix=suffix; report.count=count;
    request->report=std::move(report);
    request->activate=std::move(activate);
    return configureSaving(request, [this, request, dir, count, suffix,
                                      directoryFor = std::move(directoryFor)] {
        applySaveRequest(request, [&](FileSaver& saver) {
            if (directoryFor) saver.setSessionDirResolver(directoryFor);
            saver.startSaving(dir, count, suffix);
        });
    });
}

std::uint64_t HostOutput::stopSaving()
{
    Dispatch dispatch(*this);
    return configureSaving({}, [this] { settleSaveRequest(false); });
}

std::uint64_t HostOutput::resumeSaving(SaveResultSink settled, SaveHealthSink health, RawSaveSink audit, scan::Request report)
{
    Dispatch dispatch(*this);
    auto request = std::make_shared<SaveRequest>(savers_.size(), std::move(settled), std::move(health));
    request->audit=std::move(audit);
    request->report=std::move(report);
    return configureSaving(request, [this, request] {
        applySaveRequest(request, [](FileSaver& saver) { saver.resumeAfterSourceRestart(); });
    });
}
void HostOutput::requestClose(){for(auto s:savers_)s->requestClose();}
}
