#include "PaimageAcquisition/FrameConverter.h"
#include "TriggerSeqMath.h"
#include <optional>
#include <stdexcept>
namespace paimage {
FrameConverter::SaveRoute FrameConverter::saveRoute(Frame frame) {
    std::lock_guard<std::mutex> lock(mutex_);
    SaveRoute route;
    auto i=entries_.find(frame.get());
    if(i==entries_.end() || i->second->source.lock()!=frame) return route;
    const auto& entry=*i->second;
    route.generation=entry.saveSession;
    if(entry.normalization) {
        const auto& n=*entry.normalization;
        route.round={n.measurementSession,n.roundGeneration};
        route.index=n.logicalTriggerIndex;
        route.final=n.isFinalLogicalTrigger;
    }
    if(entry.saveOverride) {
        const auto& o=*entry.saveOverride;
        route.round={o.session,o.round};
        route.generation=o.generation;
        route.late=o.late;
        route.tail=!o.late;
        route.final=false;
    }
    return route;
}
void FrameConverter::tagAudit(Frame frame,const RawAuditPtr& audit) {
    std::lock_guard<std::mutex> lock(mutex_);
    entries_.at(frame.get())->audit=audit;
}
RawAuditPtr FrameConverter::audit(Frame frame) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto i=entries_.find(frame.get());
    return i!=entries_.end() && i->second->source.lock()==frame ? i->second->audit : nullptr;
}
void FrameConverter::tagSaveOverride(Frame frame,std::uint64_t session,std::uint64_t round,std::uint64_t generation,bool late){
    std::lock_guard<std::mutex> lock(mutex_);auto& entry=entries_[frame.get()];
    if(!entry||entry->source.lock()!=frame){entry=std::make_shared<Entry>();entry->source=frame;}
    entry->saveOverride=Entry::SaveOverride{session,round,generation,late};
}
void FrameConverter::tagSaveUnresolved(Frame f,uint64_t round,uint64_t request,std::string root,std::string reason) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto& e=entries_[f.get()];
    if(!e || e->source.lock()!=f) { e=std::make_shared<Entry>(); e->source=f; }
    e->saveOverride=Entry::SaveOverride{f->measurementSession,round,0,false,request,std::move(root),std::move(reason)};
}
TriggerGroupPtr FrameConverter::convertForSave(Frame frame){
    std::optional<Entry::SaveOverride> override;
    auto source=convert(frame,&override);
    if(!override)return source;
    auto result=std::make_shared<TriggerGroup>(*source);
    if (source->measurementSession != override->session || source->roundGeneration != override->round)
        result->logicalTriggerIndex = -1; // A storage tail token does not certify a logical index.
    result->measurementSession=override->session;result->roundGeneration=override->round;
    result->sessionGen=override->generation;result->normalizationApplied=true;
    result->physicalDecision=PhysicalTriggerDecision::LogicalScan;result->saveForceLate=override->late;
    result->saveForceUnresolved=!override->reason.empty();
    result->saveTailCandidate=!override->late && !result->saveForceUnresolved;
    if (result->saveForceUnresolved) {
        result->saveRequestId=override->request;
        result->saveUnresolvedRoot=override->root;
        result->saveUnresolvedReason=override->reason;
        result->saveFirstNs=frame->first;
        result->saveClosedNs=frame->closed;
        result->saveIngressId=frame->firstIngressId;
    }
    return result;
}
void FrameConverter::tagSaveSession(Frame frame, std::uint64_t generation, const std::shared_ptr<const std::string>& captureId){
    if (!generation && !captureId) return;
    std::lock_guard<std::mutex> lock(mutex_);
    auto& entry=entries_[frame.get()];
    if(!entry||entry->source.lock()!=frame){entry=std::make_shared<Entry>();entry->source=frame;
        if(++inserted_%64==0)for(auto p=entries_.begin();p!=entries_.end();){
            if(p->second->source.expired())p=entries_.erase(p);else ++p;}
    }
    entry->saveSession=generation;
    if (captureId) entry->captureId = captureId;
}
void FrameConverter::ControlAnchor::observe(const PhysicalRoundClassification& n,
                                            const CardFrame& frame)
{
    if (n.startupControls != total || n.triggerSeq != frame.trigger) {
        incomplete = true; // inconsistent domain; never borrow another card's anchor
        return;
    }
    if (n.decision != PhysicalTriggerDecision::OperationalStartupControl) {
        if (next) incomplete = true; // no retroactive promotion after scan admission
        return;
    }
    const auto remaining = n.controlsRemaining;
    if (!remaining || remaining > total) { incomplete = true; return; }
    // Every control must predict the same first scan ID modulo 2^15 (MC410T 15-bit counter).
    // Compare even a previously seen slot: the same ID is idempotent, a
    // different one is a contradiction. No reordering or phase correction.
    if (origin < 0) origin = addTriggerSeq(frame.trigger, remaining);
    const auto expected = subTriggerSeq(static_cast<std::uint16_t>(origin), remaining);
    if (frame.trigger != expected && fault.observed < 0)
        fault = {frame.trigger, expected};
    if (remaining < next) incomplete = true;
    if (remaining == next) --next;
}

void FrameConverter::tagNormalization(Frame frame,const PhysicalRoundClassification& classification){
    if(!frame)return;
    std::lock_guard<std::mutex> lock(mutex_);
    auto& entry=entries_[frame.get()];
    if(!entry||entry->source.lock()!=frame){entry=std::make_shared<Entry>();entry->source=frame;
        if(++inserted_%64==0)for(auto p=entries_.begin();p!=entries_.end();){
            if(p->second->source.expired())p=entries_.erase(p);else ++p;}
    }
    // HostOutput tags the raw control before filtering it. Bind only the
    // same card and physical round; neither another card's absolute offset
    // nor the timestamp-based idle anchor proves this card's first scan ID.
    if (classification.startupControls) {
        const RoundIdentity round{classification.measurementSession, classification.roundGeneration};
        if (entry->ringSequenceOrigin < 0) entry->ringSequenceOrigin = -2;
        if (round.valid() && frame->measurementSession == round.measurementSession &&
            frame->card >= 0 && frame->card < 4) {
            auto& anchor = control_[frame->card];
            if (anchor.round < round) {
                anchor = {};
                anchor.round = round;
                anchor.total = anchor.next = classification.startupControls;
            }
            if (anchor.round == round) {
                anchor.observe(classification, *frame);
                entry->ringSequenceOrigin = !anchor.incomplete && !anchor.next ? anchor.origin : -2;
                entry->ringControlFault = anchor.fault;
            }
        }
    }
    // The sync path classifies the same source frame after the card/save path
    // has already seen it. A cached late-card decision deliberately carries
    // roundComplete=false, but it must not erase the one-shot boundary marker
    // already attached to that frame. isFinalLogicalTrigger is stable across
    // first/cached classifications of the same identity, so it needs no merge.
    if (entry->normalization && entry->normalization->roundComplete &&
        !classification.roundComplete) {
        auto merged = classification;
        merged.roundComplete = true;
        entry->normalization = std::move(merged);
    } else {
        entry->normalization=classification;
    }
}
std::optional<PhysicalRoundClassification> FrameConverter::normalization(Frame frame) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it=entries_.find(frame.get());
    if(it==entries_.end() || it->second->source.lock()!=frame) return {};
    return it->second->normalization;
}
TriggerGroupPtr FrameConverter::convert(Frame frame){
    return convert(frame,nullptr);
}
TriggerGroupPtr FrameConverter::convert(Frame frame,std::optional<Entry::SaveOverride>* saveOverride){
    if(!frame)throw std::invalid_argument("null source frame");
    std::shared_ptr<Entry> entry;
    {std::lock_guard<std::mutex> lock(mutex_);
        auto it=entries_.find(frame.get());
        if(it!=entries_.end()&&it->second->source.lock()==frame)entry=it->second;
        else{
            entry=std::make_shared<Entry>();entry->source=frame;entries_[frame.get()]=entry;
            if(++inserted_%64==0)for(auto p=entries_.begin();p!=entries_.end();){
                if(p->second->source.expired())p=entries_.erase(p);else ++p;}
        }
    }
    std::call_once(entry->once,[&]{
        // card() publishes all three tags before either worker can receive this
        // frame. sync() may repeat classification after publication. Take the
        // conversion metadata together, and never hold mutex_ while decoding
        // or while waiting for another call_once participant.
        std::uint64_t saveSession;
        std::shared_ptr<const std::string> captureId;
        std::optional<PhysicalRoundClassification> normalization;
        int ringSequenceOrigin = -1;
        TriggerGroup::ControlFault ringControlFault;
        {std::lock_guard<std::mutex> lock(mutex_);
            saveSession=entry->saveSession;normalization=entry->normalization;
            ringSequenceOrigin=entry->ringSequenceOrigin;
            ringControlFault=entry->ringControlFault;
            captureId = entry->captureId;
            entry->frozenSaveOverride=entry->saveOverride;}
        if(afterSnapshot_)afterSnapshot_();
        auto group=std::make_shared<TriggerGroup>();group->cardId=frame->card;group->triggerSeq=frame->trigger;
        group->sessionGen=saveSession;
        group->captureId = std::move(captureId);
        group->measurementSession=frame->measurementSession;
        group->isComplete=frame->complete;group->sourceIPv4=frame->sourceIPv4;
        group->firstPacketSeq = frame->basePacket;
        group->expectedPacketSlots = frame->expected;
        group->receivedPacketSlots = frame->unique;
        if (!frame->complete) group->receivedSlotMask = frame->seen;
        group->sourceTimedOut=frame->reason==Decision::Timeout;
        if(normalization){
            const auto& n=*normalization;
            group->normalizationApplied=true;
            group->physicalDecision=n.decision;
            group->roundGeneration=n.roundGeneration;
            group->logicalTriggerIndex=n.logicalTriggerIndex;
            group->ringSequenceOrigin=ringSequenceOrigin;
            group->ringControlFault=ringControlFault;
            group->roundComplete=n.roundComplete;
            group->isFinalLogicalTrigger=n.isFinalLogicalTrigger;
        }
        auto ms=std::int64_t(wallMs_)+(frame->first-monotonic_)/1000000;
        group->timestamp_ms=ms>0?std::uint64_t(ms):0;
        decodeRaw(*frame,bits_,group->freqA,group->freqB);group->sampleCount=int(group->freqA.size());
        entry->group=std::move(group);++conversions_;
    });
    if(saveOverride)*saveOverride=entry->frozenSaveOverride;
    return entry->group;
}
}
