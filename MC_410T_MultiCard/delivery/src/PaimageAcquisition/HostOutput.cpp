#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include "PaimageAcquisition/HostOutput.h"
#include "PaimageAcquisition/SocketReceiver.h"
#include <QDateTime>
#include <stdexcept>
namespace paimage {
namespace {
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
    bool disableCountBoundary)
    :processors_(std::move(processors)),savers_(std::move(savers)),trace_(trace),timing_(timing),
     converter_(bits,QDateTime::currentMSecsSinceEpoch(),SocketReceiver::now()),
     workers_(int(processors_.size()),block,[this](Frame f){consumeCard(f);},
        [this](const SyncFrame& f){consumeSync(f);},
         [this](auto r,Frame f){
             if(r==OutputWorkers::Result::CardFull&&f&&f->card>=0&&std::size_t(f->card)<processors_.size())
                 ++processors_.at(f->card)->stats().saveQueueDiscards;
             observe(f,5,std::uint8_t(r));}) {
    if(processors_.size()!=savers_.size())throw std::invalid_argument("host card mapping");
    if(logicalTriggersPerRound){
        normalizer_=std::make_unique<PhysicalRoundNormalizer>(logicalTriggersPerRound,
            [this, observer=std::move(normalizerObserver)](const PhysicalRoundEvent& event) {
                if(event.kind==PhysicalRoundEvent::Kind::TimeoutBoundary){
                    timeoutSession_=event.measurementSession;
                    timeoutGeneration_=event.roundGeneration;
                    // Physical-round TimeoutBoundary advances the frontend
                    // stale barrier from the normalizer's own boundary facts.
                    // CountBoundary deliberately does not: its final logical
                    // trigger must still be dispatched exactly once.
                    if(frontendBarrierSink_)
                        frontendBarrierSink_(event.measurementSession,event.roundGeneration);
                    if(event.roundGeneration>0)
                        sealSaveRound({event.measurementSession,event.roundGeneration-1});
                }else if(event.kind==PhysicalRoundEvent::Kind::CountBoundary && event.roundGeneration>0){
                    // The count boundary is reported on the first card of the
                    // terminal trigger. Allow peers one assembly window.
                    countSeals_.emplace(RoundIdentity{event.measurementSession,event.roundGeneration-1},
                                        CountSeal{SocketReceiver::now()+100000000});
                }
                if(observer)observer(event);
            });
        normalizer_->setTimeoutResetSec(physicalRoundTimeoutSec);
        normalizer_->setStartupFilterTriggerCount(startupFilterTriggerCount);
        normalizer_->setDisableCountBoundary(disableCountBoundary);
    }
    for(std::size_t i=0;i<processors_.size();++i){
        auto saver=savers_[i];processors_[i]->setDirectSaveSink([saver](const TriggerGroupPtr& f){return saver->consumeTriggerGroup(f);});
    }
    workers_.setSavingHooks({},
        [this]{for(auto s:savers_){if(configurationRestart_)s->suspendForSourceRestart();else s->stopSaving();}},
        [this]{
            workers_.failSaving();
            for(auto s:savers_)s->stopSaving();
            if(savingFaultSink_)savingFaultSink_(QStringLiteral("保存队列已满；已封存已接收的数据并停止保存，请检查磁盘和数据清单"));
        },
        [this]{if(savingFaultSink_)savingFaultSink_(QStringLiteral("保存线程处理数据时发生异常"));});
}
HostOutput::~HostOutput(){stop();}
void HostOutput::card(Frame f){
    if(!f)return;
    std::lock_guard<std::mutex> lock(normalizationMutex_);
    PhysicalRoundClassification classification;
    if(normalizer_){
        classification=normalizer_->classify(f->measurementSession,f->trigger,
                                              normalizationTime(f));
        converter_.tagNormalization(f,classification);
        if(classification.decision==PhysicalTriggerDecision::OperationalStartupControl){
            // SourceCore::Decision::Timeout is a single-card packet assembly
            // timeout. It must never be promoted to a physical-round idle
            // boundary; only the normalizer's monotonic idle check owns that
            // boundary.
            return;
        }
    }
    auto destination = saveSessionResolver_
        ? saveSessionResolver_(classification.measurementSession,
                               classification.roundGeneration)
        : SaveDestination(processors_.at(f->card)->captureSaveSessionGen());
    // The resolver returns the coordinator's fail-closed sentinel for an
    // enabled lookup miss.  FrameConverter stores it on this source frame so
    // FileSaver cannot silently reuse its previous directory.
    converter_.tagSaveSession(f,destination.generation,std::move(destination.directory));const auto begin=SocketReceiver::now();const auto session=f->measurementSession,link=f->firstIngressId;const int card=f->card;
    workers_.pushCard(f);
    if(classification.isFinalLogicalTrigger){
        const RoundIdentity identity{classification.measurementSession,classification.roundGeneration};
        auto it=countSeals_.find(identity);
        if(it!=countSeals_.end()&&card>=0&&card<32){
            it->second.cards|=std::uint32_t(1)<<card;
            const auto all=savers_.size()==32 ? UINT32_MAX : (std::uint32_t(1)<<savers_.size())-1;
            if(it->second.cards==all){countSeals_.erase(it);sealSaveRound(identity);}
        }
    }
    if(timing_){const auto end=SocketReceiver::now();TimingRecord r;r.startNs=begin;r.endNs=end;r.session=session;r.correlation=link;r.threadId=GetCurrentThreadId();r.card=card;r.kind=std::uint16_t(TimingKind::CardEnqueue);timing_->observe(r,end-begin>=500000);}
}
void HostOutput::sealSaveRound(RoundIdentity identity){
    if(!lastSourceSeal_.valid()||lastSourceSeal_<identity)lastSourceSeal_=identity;
    workers_.enqueueSaveBarrier([this,identity]{
        for(auto s:savers_)if(!s->sealRound(identity))workers_.failSaving();
    });
}
void HostOutput::finishDueSaveSeals(Time now){
    for(auto it=countSeals_.begin();it!=countSeals_.end();){
        if(now<it->second.deadline){++it;continue;}
        sealSaveRound(it->first);it=countSeals_.erase(it);
    }
}
void HostOutput::sync(std::uint16_t trigger,const std::vector<Frame>& frames,bool startup){
    std::lock_guard<std::mutex> lock(normalizationMutex_);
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
    if(normalizer_){
        for(const auto& f:frames){
            if(!f)continue;
            const auto classification=normalizer_->classify(f->measurementSession,f->trigger,
                                                              normalizationTime(f));
            converter_.tagNormalization(f,classification);
            if(classification.decision==PhysicalTriggerDecision::OperationalStartupControl)filter=true;
            if(classification.measurementSession==timeoutSession_ &&
               classification.roundGeneration<timeoutGeneration_)filter=true;
            if(normalizer_->disableCountBoundary() &&
               classification.decision==PhysicalTriggerDecision::LogicalScan &&
               classification.logicalTriggerIndex >= 0 &&
               static_cast<std::uint64_t>(classification.logicalTriggerIndex) >=
                   normalizer_->configuredLogicalTriggersPerRound())frontendOnly=true;
        }
        if(filter)return;
    }
    const auto begin=SocketReceiver::now();const auto session=frames.empty()?0:frames.front()->measurementSession;workers_.pushSync(trigger,frames,startup,frontendOnly);
    if(timing_){const auto end=SocketReceiver::now();TimingRecord r;r.startNs=begin;r.endNs=end;r.session=session;r.threadId=GetCurrentThreadId();r.card=-1;r.kind=std::uint16_t(TimingKind::SyncEnqueue);r.value0=std::uint32_t(frames.size());r.flags=startup?1:0;timing_->observe(r,end-begin>=500000);}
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
void HostOutput::consumeCard(Frame f){
    const auto begin=SocketReceiver::now();
    auto group=converter_.convert(f);
    auto result=processors_.at(f->card)->deliverAssembled(group,true,false);
    if(result.exception || result.save==DataProcessor::DeliveryResult::ConsumerFailure){
        workers_.noteSaveRejected();
        if(result.exception){
            workers_.failSaving();
            if(savingFaultSink_)savingFaultSink_(QStringLiteral("保存回调发生异常"));
        }else if(!savers_.at(f->card)->isSaving())workers_.failSaving();
    }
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
std::uint64_t HostOutput::startSaving(const QString& dir,int count,const QString& suffix){
    std::lock_guard<std::mutex> lock(normalizationMutex_);
    return workers_.configureSaving(true,[this,dir,count,suffix,sealed=lastSourceSeal_]{
        for(auto s:savers_){
            s->startSaving(dir,count,suffix);
            s->sealRound(sealed);
        }
        for(auto s:savers_)if(!s->isSaving()){workers_.failSaving();break;}
    });
}
std::uint64_t HostOutput::stopSaving(){
    return workers_.configureSaving(false,[this]{
        for(auto s:savers_)if(!s->stopSaving())workers_.failSaving();
    });
}
std::uint64_t HostOutput::resumeSaving(){
    return workers_.configureSaving(true,[this]{
        for(auto s:savers_)s->resumeAfterSourceRestart();
        for(auto s:savers_)if(!s->isSaving()){
            workers_.failSaving();
            if(savingFaultSink_)savingFaultSink_(QStringLiteral("采集配置重启后保存未恢复，请检查前次保存故障"));
            break;
        }
    });
}
}
