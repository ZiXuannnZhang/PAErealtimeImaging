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
#include <algorithm>
#include <limits>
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
    bool disableCountBoundary,FrontendImagingGateClosedSink frontendImagingGateClosedSink)
    :processors_(std::move(processors)),savers_(std::move(savers)),trace_(trace),timing_(timing),
     converter_(bits,QDateTime::currentMSecsSinceEpoch(),SocketReceiver::now()),
     workers_(int(processors_.size()),block,[this](Frame f){consumeCard(f);},
        [this](const SyncFrame& f){consumeSync(f);},
        [this](auto r,Frame f){observe(f,5,std::uint8_t(r));}),
     frontendImagingGateClosedSink_(std::move(frontendImagingGateClosedSink)) {
    if(processors_.size()!=savers_.size())throw std::invalid_argument("host card mapping");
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
    std::lock_guard<std::mutex> lock(normalizationMutex_);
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
        if(s.measurementSession==session && s.currentPhysicalDistinctCount)
            a.round={session,s.roundGeneration};}
    if (session==captureSession_) reportHeads_[card]=a;
}
void HostOutput::beginCapture(const PhysicalRoundNormalizer::Snapshot& s)
{
    if (!captureSession_ || !normalizer_ || !sourceSaveRequest_) return;
    scan_.section=QUuid::createUuid().toString(QUuid::WithoutBraces);
    scan_.request=sourceSaveRequest_->report;
    if (s.currentPhysicalDistinctCount)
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
        slot.partial=s.currentPhysicalDistinctCount!=0;
        if (slot.partial) slot.scope->publish({slot.first,c,captureId_,{},"partial_start",{}});
    }
}

void HostOutput::finishCapture(const char* reason)
{
    // An expired failed tail can release deferred stop/restart controls.
    // Queue them only after fencing the old capture.
    if (normalizer_ && captureSession_) {
        const auto s=normalizer_->snapshot();
        if (s.currentPhysicalDistinctCount)
            scan_.close(s.roundGeneration,s.currentPhysicalDistinctCount,s.currentStartupFilteredCount,reason);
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
            if (it!=scan_.records.end() && snap.currentPhysicalDistinctCount &&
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
    if (it!=scan_.records.end())
        row->report=[record=it->second](const auto& r){scan::deliver(record,r);};
    if (!row->totals.admitted) {
        // Under a blocked writer, an endless succession of fully rejected
        // short rounds must not create an unbounded secondary control FIFO.
        // No write for this row can still be in flight.
        if (row->totals.gap()) row->warn("no_admission");
        row->scope->empty.add(row->totals);
        auto receipt=row->receipt("round");
        if (row->report) row->report(receipt);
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
        if (waitingForFailedCount(c, old)) continue;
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
            if (a.trigger) {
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
    const bool final = frame->trigger == failure.trigger && classification.isFinalLogicalTrigger;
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
    const bool current = n.currentPhysicalDistinctCount != 0;
    if (!current && (!n.roundGeneration || !n.lastCompletedPhysicalDistinctCount)) return {};
    const RoundIdentity key{n.measurementSession, n.roundGeneration - (current ? 0 : 1)};
    auto result = current ? currentDisplay_ : previousDisplay_;
    if (result.round != key) return {};
    result.visible = current ? n.currentPhysicalDistinctCount : n.lastCompletedPhysicalDistinctCount;
    result.filtered = current ? n.currentStartupFilteredCount : n.lastCompletedStartupFilteredCount;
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
    std::lock_guard<std::mutex> lock(normalizationMutex_);
    if (!normalizer_) return false;
    preBoundarySnapshot_ = normalizer_->snapshot();
    // Receiver idle watermarks can continue moving after a successful STOP.
    // A disarmed capture cannot create a new round, directory or video edge.
    const bool result = captureSession_ && idleWatermark > 0 &&
                        normalizer_->timeoutBoundaryIfIdle(idleWatermark);
    if (!now) now = idleWatermark;
    finishTailSeals(now, cardWatermarks);
    expireCounts(now,cardWatermarks);
    expireFailedBoundary(now, cardWatermarks);
    return result;
}

void HostOutput::card(Frame f){
    if(!f)return;
    std::lock_guard<std::mutex> lock(normalizationMutex_);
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
            classification=normalizer_->bindKnownOldTail(classification);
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
            for (const auto& h:reportHeads_) consider(h);
            for (const auto& entry:bufferedHeads_) if (entry.first.first!=f->card) consider(entry.second);
            scan_.trigger(classification.roundGeneration,earliest,classification.logicalTriggerIndex<0,run);
            if (classification.roundComplete) {
                const auto end=normalizer_->snapshot();
                scan_.close(classification.roundGeneration,end.lastCompletedPhysicalDistinctCount,
                            end.lastCompletedStartupFilteredCount,"Count");
            }
        }
        converter_.tagNormalization(f,classification);
        if (imageEdgeSink_ && classification.newDistinct &&
            classification.decision == PhysicalTriggerDecision::LogicalScan &&
            classification.logicalTriggerIndex >= 0 && captureSession_ == classification.measurementSession) {
            const auto n = std::uint64_t(classification.logicalTriggerIndex) + 1;
            if (n == 1 || n == ringImagingTriggerLimit_) {
                // Snapshot before frontend fan-out, including n==L with no L+1.
                // Never depend on this observer for raw admission or rollover.
                try {
                    imageEdgeSink_({classification.measurementSession, classification.roundGeneration},
                                   n == 1, n == ringImagingTriggerLimit_, SocketReceiver::now());
                } catch (...) { qWarning("Image input edge observation failed"); }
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
    const bool staleCached = preBoundarySnapshot_.measurementSession==session &&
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
    std::unique_lock<std::mutex> lock(normalizationMutex_);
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
        if(filter)return;
    }
    const auto begin=SocketReceiver::now();const auto session=frames.empty()?0:frames.front()->measurementSession;workers_.pushSync(trigger,frames,startup,frontendOnly);
    if(timing_){const auto end=SocketReceiver::now();TimingRecord r;r.startNs=begin;r.endNs=end;r.session=session;r.threadId=GetCurrentThreadId();r.card=-1;r.kind=std::uint16_t(TimingKind::SyncEnqueue);r.value0=std::uint32_t(frames.size());r.flags=startup?1:0;timing_->observe(r,end-begin>=500000);}
    if (frontendOnly && gateRound.valid() &&
        (!lastFrontendGateClosedRound_.valid() || lastFrontendGateClosedRound_ < gateRound)) {
        lastFrontendGateClosedRound_ = gateRound;
        auto sink = frontendImagingGateClosedSink_;
        lock.unlock();
        if (sink) sink(gateRound, gateThreshold);
    }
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
                row->totals.orderUnknown=true;
                row->warn("logical_order");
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
    auto control = [this, request = std::move(request), generation, apply = std::move(apply)]() mutable {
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
    std::lock_guard<std::mutex> lock(normalizationMutex_);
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
    std::lock_guard<std::mutex> lock(normalizationMutex_);
    return configureSaving({}, [this] { settleSaveRequest(false); });
}

std::uint64_t HostOutput::resumeSaving(SaveResultSink settled, SaveHealthSink health, RawSaveSink audit, scan::Request report)
{
    std::lock_guard<std::mutex> lock(normalizationMutex_);
    auto request = std::make_shared<SaveRequest>(savers_.size(), std::move(settled), std::move(health));
    request->audit=std::move(audit);
    request->report=std::move(report);
    return configureSaving(request, [this, request] {
        applySaveRequest(request, [](FileSaver& saver) { saver.resumeAfterSourceRestart(); });
    });
}
void HostOutput::requestClose(){for(auto s:savers_)s->requestClose();}
}
