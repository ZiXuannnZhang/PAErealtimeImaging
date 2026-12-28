#pragma once
#include "FrameConverter.h"
#include "SyncAdmission.h"
#include "OutputWorkers.h"
#include "TraceWriter.h"
#include "TimingWriter.h"
#include "DataProcessor.h"
#include "FileSaver.h"
#include <functional>
#include <QUuid>
#include <limits>
#include <memory>
#include <utility>
#include "RoundIdentity.h"
#include "CardRoundDisplay.h"
#include "ScanReport.h"
namespace paimage {
// Lifetimes: processors/savers and trace outlive this adapter. Their QThreads
// remain unstarted; only the recovered two output workers invoke delivery.
class HostOutput {
public:
    std::function<QString(RoundIdentity)> scanImaging;
    using SaveSessionResolver =
        std::function<std::uint64_t(std::uint64_t measurementSession,
                                    std::uint64_t roundGeneration)>;
    using MeasurementSessionBinder = std::function<std::uint64_t(std::uint64_t)>;
    // Frontend Preprocessing Stage stale-barrier feed.  Both callbacks reuse the
    // existing measurement session and PhysicalRoundNormalizer boundary facts
    // classified here; no independent round inference is introduced.
    // measurementSession == 0 means "measurement stopped / disarmed".
    using FrontendImagingGateClosedSink = std::function<void(
        RoundIdentity round, std::uint64_t configuredLogicalTriggersPerRound)>;
    // First distinct effective input and exact imaging target are observations,
    // not normalizer events. Called at most twice per source round.
    using ImageEdgeSink = std::function<void(RoundIdentity, bool first, bool last, Time)>;
    void setImageEdgeSink(ImageEdgeSink sink) { imageEdgeSink_ = std::move(sink); }
    using FrontendSessionSink = std::function<void(std::uint64_t measurementSession)>;
    using FrontendBarrierSink =
        std::function<void(std::uint64_t measurementSession,
                           std::uint64_t roundGeneration)>;

    // logicalTriggersPerRound is required by the production Backend.  Zero
    // keeps the historical adapter-only tests in pass-through mode.
    HostOutput(int bits,int blockSize,std::vector<DataProcessor*>,std::vector<FileSaver*>,TraceWriter*,
               TimingWriter* = nullptr,
                std::uint64_t logicalTriggersPerRound = 0,
                PhysicalRoundNormalizer::Observer = {},
                double physicalRoundTimeoutSec = 0.0,
                std::uint64_t startupFilterTriggerCount = 1,
                bool disableCountBoundary = false,
                FrontendImagingGateClosedSink = {},
                CrossCardGuardMode mode=CrossCardGuardMode::Disabled,
                std::function<Time()> clock={});
#ifdef SYNC_REPLAY_TEST
    friend struct ScopeExpiryProbe;
    std::function<void(uint16_t)> onPushSync;
    std::function<void(const std::vector<Frame>&)> onMembers;
#endif
    using SkewSink=std::function<void(const CardSequenceSkewSnapshot&)>;
    void setSequenceSkewSink(SkewSink sink) { skewSink_=std::move(sink); }
    CardSequenceSkewSnapshot sequenceSkewSnapshot() const;
    bool hasPendingSyncAdmission() const;
    ~HostOutput();
    void start(){workers_.start();}
    void stop();
    void requestStop();
    void beginSession(std::uint64_t s){
        Dispatch dispatch(*this);
        settleGuard(true);
        finishCapture("superseded");
        if (guard_) {
            countIdle_={};
            monitor_.begin(int(processors_.size()),s);
            admission_={};
            admission_.bindDeadline=[this](const SyncAdmission::Group& group) {
                positions_.bindCandidate(group.frames,group.deadline);
                for (const auto& f:group.frames) {
                    auto it=pending_.find(f.get());
                    if (it==pending_.end()) continue;
                    auto& bound=it->second.deadline;
                    if (!bound || group.deadline<bound) bound=group.deadline;
                }
            };
            admission_.settled=[this](const auto &g,auto outcome,bool mismatch) {
                settleGroup(g,outcome,mismatch);
            };
            resetPositions();
            origins_={{0,0}};
            pending_.clear();
            reviewing_.clear();
            steps_={}; brokenRun_.reset(); segmentIndex_={};
            summaries_.clear();
            history_.assign(processors_.size(),{});
            skewSent_=false;
        }
        closedFailedCountRound_ = {};
        lastFrontendGateClosedRound_ = {};
        for(auto& active:activeAssemblies_) active.scanRun.reset();
        scan_.visible=scan_.filtered=0;
        scan_.runs.clear();
        scan_.starts.clear();
        reportHeads_.assign(processors_.size(), {});
        bufferedHeads_.clear();
        reportCounts_.clear();
        captureSession_ = s;
        captureId_ = std::make_shared<const std::string>(
            QUuid::createUuid().toString(QUuid::WithoutBraces).toStdString());
        if(measurementSessionBinder_)
            measurementSessionBinder_(s);
        if(normalizer_)normalizer_->beginSession(s);
        currentDisplay_ = {}; currentDisplay_.round = {s,0};
        previousDisplay_ = {};
        if(sourceSaveRequest_) beginCapture(normalizerSnapshot());
        workers_.beginSession(s);
        // Frames queued or in flight for the previous measurement session must
        // not reach Display/Ring after the session advanced.
        if(frontendSessionSink_)frontendSessionSink_(s);
    }
    // A failed STOP does not end the source session or the frontend session.
    // Already admitted raw work remains in its FIFO ahead of the capture fence.
    void endSession(bool stopAccepted=true, const char* reason="measurement"){
        Dispatch dispatch(*this);
        if (!stopAccepted) {
            for (auto& slot: auditCards_) if (slot.scope) {
                ++slot.interruptions;
                slot.scope->warn({captureSession_,normalizerSnapshot().roundGeneration},"stop_failed");
            }
            return;
        }
        // A failed STOP retains the live round; a successful one freezes the
        // visible values before endSession clears the normalizer's current counts.
        settleGuard(true);
        if (captureSession_) frozenDisplay_ = liveDisplayLocked();
        finishCapture(reason);
        reportHeads_.assign(processors_.size(), {});
        bufferedHeads_.clear();
        reportCounts_.clear();
        captureSession_=0;
        if (normalizer_) normalizer_->endSession();
        lastFrontendGateClosedRound_ = {};
        if(frontendSessionSink_)frontendSessionSink_(0);
    }
    void observeSourceGap(const Observation&);
    void setFrontendSessionSink(FrontendSessionSink sink){
        frontendSessionSink_=std::move(sink);
    }
    // Advanced from PhysicalRound TimeoutBoundary only.  CountBoundary must not
    // advance it: the just-completed final logical trigger still has to be
    // dispatched exactly once.
    void setFrontendBarrierSink(FrontendBarrierSink sink){
        frontendBarrierSink_=std::move(sink);
    }
    // Installed before the Backend starts.  The resolver is authoritative for
    // normalized LogicalScan save stamps; the old DataProcessor reader stays
    // only as a compatibility fallback for adapter-only tests.
    void setSaveSessionResolver(SaveSessionResolver resolver){
        saveSessionResolver_=std::move(resolver);
    }
    void setSaveBoundaryFaultProbe(std::function<bool()> probe) {
        saveBoundaryFaulted_ = std::move(probe);
    }
    enum class SaveTailOutcome {
        Admitted, SourceIncomplete, SourceMissing, UnverifiedRound,
        Expired, SessionEnded, BindingUnavailable, WriterFault, QueueFull, Rejected
    };
    using SaveTailSink = std::function<void(RoundIdentity, std::uint16_t, int, SaveTailOutcome)>;
    void setSaveTailSink(SaveTailSink sink) { saveTailSink_ = std::move(sink); }
    void setSegmentBinder(std::function<void(uint64_t,uint64_t)> bind) { segmentBinder_=std::move(bind); }
    void setMeasurementSessionBinder(MeasurementSessionBinder binder){
        measurementSessionBinder_=std::move(binder);
    }
    void card(Frame f);
    // Called by the receiver with its core lock held, before packet assembly.
    void assemblyStarted(int card,std::uint64_t session,std::uint64_t ingress,Time first,
                         std::optional<std::uint16_t> trigger = {});
    void sync(std::uint16_t,const std::vector<Frame>&,bool startup);
    bool pollPhysicalRoundTimeout(Time idleWatermark, const std::vector<Time>* cardWatermarks = nullptr,
                                  Time now = 0);
    // Same source lock as classification, timeout and session fences.
    bool stageRoundPolicy(const PhysicalRoundPolicy& policy) {
        std::lock_guard<std::mutex> lock(normalizationMutex_);
        return normalizer_ && normalizer_->stageRoundPolicy(policy);
    }
    void setConfiguredLogicalTriggersPerRound(std::uint64_t count){
        if(normalizer_)normalizer_->setConfiguredLogicalTriggersPerRound(count);
    }
    void setPhysicalRoundTimeout(double seconds){
        if(normalizer_)normalizer_->setTimeoutResetSec(seconds);
    }
    // Configuration-boundary policy controls for the shared physical-round
    // normalizer. Call before beginSession() for the next measurement.
    void setStartupFilterTriggerCount(std::uint64_t count){
        if(normalizer_)normalizer_->setStartupFilterTriggerCount(count);
    }
    void setRingImagingTriggerLimit(std::uint64_t limit){
        std::lock_guard<std::mutex> lock(normalizationMutex_);
        ringImagingTriggerLimit_ = limit;
    }
    void setDisableCountBoundary(bool disable){
        if(normalizer_)normalizer_->setDisableCountBoundary(disable);
    }
    PhysicalRoundNormalizer::Snapshot normalizerSnapshot() const;
    std::optional<CardRoundDisplaySnapshot> tryCardRoundDisplaySnapshot() const;
    QString captureId() {
        std::lock_guard<std::mutex> lock(normalizationMutex_);
        return captureId_ ? QString::fromStdString(*captureId_) : QString{};
    }
    void setScanConfig(const AcqConfig& c) {
        std::lock_guard<std::mutex> lock(normalizationMutex_);
        scan_.config=c;
    }
    using SaveResultSink = std::function<void(const FileSaver::SaveResult&)>;
    using SaveHealthSink = std::function<void(int healthy, int total)>;
    using Activate = std::function<bool(const PhysicalRoundNormalizer::Snapshot&)>;
    std::uint64_t startSaving(const QString&, int, const QString&,
                              std::function<QString(std::uint64_t)> directoryFor = {},
                              SaveResultSink = {}, SaveHealthSink = {},
                              RawSaveSink = {}, Activate = {}, scan::Request = {});
    std::uint64_t stopSaving();
    void prepareConfigurationRestart(){configurationRestart_=true;}
    std::uint64_t resumeSaving(SaveResultSink = {}, SaveHealthSink = {}, RawSaveSink = {}, scan::Request = {});
    bool savingApplied(std::uint64_t g)const{return workers_.savingConfigurationApplied(g);}
    void requestClose();
    unsigned cardDepth(int card){return workers_.cardDepth(card);}
    OutputWorkers::Snapshot stats() const noexcept{return workers_.snapshot();}
private:
    void beginTailSeals(const PhysicalRoundEvent&);
    void finishTailSeals(Time,const std::vector<Time>*);
    void sealCard(int,RoundIdentity,const PhysicalRoundPolicy* = nullptr);
    void cancelTailState(bool seal);
    void failSaveBoundary(const PhysicalRoundEvent&, std::uint64_t oldSaveGeneration);
    void expireFailedBoundary(Time, const std::vector<Time>*, bool sessionEnded = false);
    void finishFailedBoundary();
    bool waitingForFailedBoundary() const;
    void closeFailedCountCard(int);
    void reportSaveTail(RoundIdentity, std::uint16_t, int, SaveTailOutcome);
    bool waitingForFailedCount(std::size_t card, RoundIdentity round) const;
    void pushSaveFrame(const Frame&, const PhysicalRoundClassification&, bool timeoutEligible = false);
    struct SaveRequest {
        struct Card {
            std::uint64_t admitted = 0, rejected = 0;
            std::uint64_t callbackFailures = 0, confirmedAtStart = 0;
            std::atomic<bool> fault{false};
            std::atomic<uint64_t> indexFaults{0};
        };
        SaveRequest(std::size_t count, SaveResultSink result, SaveHealthSink health)
            : cards(count), settled(std::move(result)), healthChanged(std::move(health)),
              healthy(int(count)) {}
        std::vector<Card> cards;
        scan::Request report;
        RawSaveSink audit;
        Activate activate;
        SaveResultSink settled;
        SaveHealthSink healthChanged;
        int healthy; // Sole saving worker.
        std::map<QString,uint64_t> dirConfirmed; // absolute isolation directory, saving worker only
        uint64_t isolated=0,diagnostic=0,unconfirmed=0; // worker-owned request totals
    };
    struct AuditCard {
        std::shared_ptr<RawSaveScope> scope;
        RawAuditPtr open;
        RoundIdentity sealed, first, count;
        Time deadline=0;
        bool partial=false;
        std::uint64_t interruptions=0;
    };
    scan::Source scan_;
    quint64 scanEvent_=0;
    std::vector<AuditCard> auditCards_;
    void beginCapture(const PhysicalRoundNormalizer::Snapshot&);
    void finishCapture(const char*);
    RawAuditPtr roundFor(int, RoundIdentity, const PhysicalRoundPolicy* = nullptr);
    void countBoundary(const PhysicalRoundEvent&);
    void closeCountBefore(int, RoundIdentity);
    void expireCounts(Time,const std::vector<Time>*);
    void queueSeal(int,RoundIdentity,RawAuditPtr);
    std::uint64_t configureSaving(std::shared_ptr<SaveRequest>, std::function<void()> apply);
    SaveTailOutcome enqueueSaveFrame(const Frame&, const PhysicalRoundClassification&, bool eligible);
    void updateSaveHealth(int card, bool notify = true);
    void applySaveRequest(const std::shared_ptr<SaveRequest>&, const std::function<void(FileSaver&)>&);
    void settleSaveRequest(bool reconfigure);
    void consumeCard(Frame);void consumeSync(const SyncFrame&);
    void observe(Frame,std::uint8_t stage,std::uint8_t reason,std::uint32_t value=0);
    std::vector<DataProcessor*> processors_;std::vector<FileSaver*> savers_;
    TraceWriter* trace_;TimingWriter* timing_;FrameConverter converter_;OutputWorkers workers_;
    std::unique_ptr<PhysicalRoundNormalizer> normalizer_;
    // Serialize boundary notification/binding/reset with source enqueue, not
    // merely the normalizer counters. Observers must never wait on the UI.
    mutable std::mutex normalizationMutex_;
    CardRoundDisplaySnapshot currentDisplay_, previousDisplay_, frozenDisplay_;
    CardRoundDisplaySnapshot liveDisplayLocked() const;
    std::uint64_t ringImagingTriggerLimit_ = 0; // frontend only; never changes raw boundaries
    std::uint64_t timeoutSession_ = 0, timeoutGeneration_ = 0;
    struct ActiveAssembly {
        std::uint64_t session=0, ingress=0;
        Time first=0;
        RoundIdentity round;
        std::optional<std::uint16_t> trigger;
        scan::Run scanRun;
    };
    bool guard_=false, skewSent_=false;
    scan::Run brokenRun_;
    std::function<void(uint64_t,uint64_t)> segmentBinder_;
    std::array<uint64_t,MAX_CARDS> segmentIndex_{};
    std::function<Time()> clock_;
    SkewSink skewSink_;
    CardSequenceSkewMonitor monitor_;
    CommonRoundTracker positions_;
    SyncAdmission admission_;
    struct PendingCardItem {
        ActiveAssembly assembly;
        uint64_t limit;
        std::shared_ptr<SaveRequest> request;
        std::shared_ptr<const std::string> capture;
        std::shared_ptr<RawSaveScope> scope;
        QString root;
        uint64_t generation=0;
        Time deadline=0;
        CommonRoundTracker::Timing timing;
    };
    PendingCardItem bindItem(const ActiveAssembly&,int card);
    std::map<const CardFrame*,PendingCardItem> pending_;
    struct StepEvidence {
        uint64_t ingress;
        Time first, step, plan;
        uint16_t seq;
        scan::Run run;
        unsigned consecutive;
    };
    std::array<std::deque<StepEvidence>,MAX_CARDS> steps_;
    std::deque<Frame> reviewing_;
    void addPosition(Frame,Time);
    void drainReview(Time now,bool force);
    bool validateRun(SyncAdmission::Group& candidate);
    struct History { uint64_t ingress; Time first; PhysicalRoundClassification n; };
    std::vector<std::deque<History>> history_;
    std::map<int64_t,uint64_t> origins_;
    std::map<uint64_t,scan::RoundSyncReport> summaries_;
    std::optional<SyncAdmission::Position> lookup(Frame);
    void commit(const CommonRoundTracker::Result&);
    void unresolved(Frame,const PendingCardItem&,const char*);
    struct CountIdle {
        RoundIdentity round;
        Time committed=0, activity=0;
    } countIdle_;
    bool checkCountIdle(Time reference,Time now,bool activity);
    void resetPositions();
    void settleGuard(bool force, Time now=0);
    void observeRound(uint64_t gen,bool freeze=false);
    void summarize(uint64_t,bool terminal=false);
    void settleGroup(const SyncAdmission::Group&,SyncAdmission::Outcome,bool);
    void finishSummaries(bool force);
    std::mutex outputMutex_;
    std::map<const CardFrame*,std::shared_ptr<scan::OutputLedger>> outputs_;
    std::deque<std::function<void()>> notifications_;
    bool dispatching_=false;
    void cardLocked(Frame,ActiveAssembly,const CommonRoundTracker::Result*,uint64_t);
    using Gates=std::vector<std::pair<RoundIdentity,uint64_t>>;
    SyncAdmission::PublishResult publishLocked(uint16_t,const std::vector<Frame>&,bool,Gates&,
                                               SyncAdmission::Group* candidate=nullptr);
    struct Dispatch {
        HostOutput& host;
        std::unique_lock<std::mutex> lock;
        Gates gates;
        explicit Dispatch(HostOutput& h):host(h),lock(h.normalizationMutex_) {}
        ~Dispatch();
    };
    std::vector<ActiveAssembly> activeAssemblies_;
    // Report evidence survives save fences. Startup buffering is bounded by SourceCore.
    std::map<RoundIdentity,CardRoundDisplaySnapshot> reportCounts_;
    std::vector<ActiveAssembly> reportHeads_;
    std::map<std::pair<int,std::uint64_t>,ActiveAssembly> bufferedHeads_;
    struct Tail {
        ActiveAssembly active; RoundIdentity round; PhysicalRoundPolicy policy;
        std::uint64_t generation=0; Time deadline=0; bool waiting=false, writerArmed=false;
        bool matches(const Frame& f) const {
            return round.valid() && active.session==f->measurementSession && active.ingress &&
                   active.ingress==f->firstIngressId && active.first==f->first;
        }
    };
    std::vector<Tail> tails_;
    std::vector<RoundIdentity> cardSaveRounds_;
    PhysicalRoundNormalizer::Snapshot preBoundarySnapshot_;
    struct FailedBoundary {
        RoundIdentity round;
        std::uint64_t saveGeneration = 0;
        std::uint16_t trigger = 0;
        Time observed = 0, deadline = 0;
        bool count = false;
        struct CountCard { ActiveAssembly inFlight; bool waiting = false; };
        std::vector<CountCard> cards;
    };
    std::optional<FailedBoundary> failedBoundary_;
    RoundIdentity closedFailedCountRound_;
    std::deque<std::function<void()>> deferredSaveControls_;
    Time boundaryObservedNs_ = 0;
    std::uint64_t captureSession_ = 0;
    std::shared_ptr<const std::string> captureId_;
    std::shared_ptr<SaveRequest> sourceSaveRequest_; // Under normalizationMutex_.
    std::shared_ptr<SaveRequest> writerSaveRequest_; // Sole saving worker.
    SaveSessionResolver saveSessionResolver_;
    std::function<bool()> saveBoundaryFaulted_;
    SaveTailSink saveTailSink_;
    MeasurementSessionBinder measurementSessionBinder_;
    FrontendImagingGateClosedSink frontendImagingGateClosedSink_;
    ImageEdgeSink imageEdgeSink_;
    RoundIdentity lastFrontendGateClosedRound_;
    FrontendSessionSink frontendSessionSink_;
    FrontendBarrierSink frontendBarrierSink_;
    std::atomic<bool> configurationRestart_{false};
};
}
