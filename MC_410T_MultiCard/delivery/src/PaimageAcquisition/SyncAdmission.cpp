#include "PaimageAcquisition/SyncAdmission.h"
#include <algorithm>

namespace paimage {
SyncAdmission::Evidence SyncAdmission::inspect(const Group &g, const Lookup &lookup, int cards) {
    Evidence e;
    if (int(g.frames.size()) != cards || !cards)
        return e;
    Time latest = 0;
    for (int c = 0; c < cards; ++c) {
        const auto &f = g.frames[c];
        if (!f || !f->complete || f->card != c || f->trigger != g.seq)
            return {};
        const auto p = lookup(f);
        if (!p || !p->round.valid())
            return {};
        if (e.pos && (p->round != e.pos->round || p->index != e.pos->index))
            return {{}, 0, 0, true};
        e.pos = p;
        if (!c || f->first < e.first)
            e.first = f->first;
        latest = std::max(latest, f->first);
    }
    e.span = latest - e.first;
    return e;
}
bool SyncAdmission::follows(const Link &a, const Link &b) {
    return a.pos.round == b.pos.round ? b.pos.index == a.pos.index + 1 && diffTriggerSeq(b.seq, a.seq) == 1
                                      : a.pos.round.measurementSession==b.pos.round.measurementSession &&
                                        a.pos.round.roundGeneration+1==b.pos.round.roundGeneration &&
                                        b.pos.index==0 && diffTriggerSeq(b.seq,a.seq)==1;
}
bool SyncAdmission::Proof::accepts(const Group &g, const Evidence &e,
                                   const CardSequenceSkewSnapshot &s) const {
    return !s.detected && !s.rechecking && period && source != PeriodSource::Unknown &&
           s.periodVersion == version && s.trustedPeriodNs == period && s.periodSource == source &&
           g.version == version && g.periodAtReady == period && g.source == source && g.run == run &&
           !g.planConflict && !g.suspect && !e.mismatch && e.pos &&
           tail.pos.round == e.pos->round && follows(tail, {*e.pos, g.seq});
}
bool SyncAdmission::pending(RoundIdentity round,const Lookup& lookup) const {
    for (const auto& item:queue_) {
        if (item.generation==round.roundGeneration) return true;
        for (const auto& f:item.frames)
            if (auto p=lookup(f); p && p->round==round) return true;
    }
    return false;
}
void SyncAdmission::poll(Time now, CardSequenceSkewSnapshot &s, const Lookup &lookup, bool force) {
    if (s.trustedPeriodNs && !s.rechecking)
        for (auto &item:queue_) {
            const auto limit=item.ready + admissionBudgetNs(s.trustedPeriodNs);
            if (limit>=item.deadline) continue;
            item.deadline=limit;
            if (bindDeadline) bindDeadline(item);
        }
    if (force || s.detected || s.rechecking ||
        (proof_ && (proof_->version != s.periodVersion || proof_->period != s.trustedPeriodNs ||
                    proof_->source != s.periodSource)))
        proof_.reset();
    while (!queue_.empty() && (s.detected || force || now > queue_.front().deadline)) {
        const auto evidence = inspect(queue_.front(), lookup, s.cardCount);
        const bool mismatch = evidence.mismatch;
        if (mismatch) ++s.provenMismatchedGroups;
        auto& head=queue_.front();
        if (proof_ && !force && now > head.deadline && proof_->accepts(head, evidence, s)) {
            proof_->tail = {*evidence.pos, head.seq};
            ++proof_->skipped;
        } else {
            proof_.reset();
        }
        head.rejection=s.detected?"skew":head.planConflict?"plan_conflict":
                       now>head.deadline?"deadline":"insufficient_evidence";
        if(settled) settled(queue_.front(),s.detected?Outcome::Blocked:Outcome::Timeout,mismatch);
        if (s.detected)
            ++s.blockedConfirmedSkewGroups;
        else {
            ++s.droppedUnconfirmedTimeoutGroups;
            s.state = SyncAdmissionState::Unconfirmed;
        }
        queue_.pop_front();
    }
    if (force)
        last_.reset();
}
void SyncAdmission::submit(Group g, CardSequenceSkewMonitor &monitor, const Lookup &lookup,
                           const Publish &publish) {
    auto &s = monitor.status;
    g.id=++s.sourceCandidates;
    g.source=s.periodSource;
    const auto now = g.ready;
    poll(now, s, lookup);
    auto e = inspect(g, lookup, s.cardCount);
    if (s.detected) {
        ++s.blockedConfirmedSkewGroups;
        if (e.mismatch)
            ++s.provenMismatchedGroups;
        if(settled) settled(g,Outcome::Blocked,e.mismatch);
        return;
    }
    g.suspect = monitor.candidateStreak() != 0;
    // Equal periods do not imply the same operation. Give the new run a
    // distinct revision even if the estimator saw no timing change.
    if (!queue_.empty() && !g.planConflict && !queue_.back().planConflict &&
        queue_.back().version==s.periodVersion && !(queue_.back().run==g.run))
        ++s.periodVersion;
    g.version=s.periodVersion;
    g.periodAtReady=s.trustedPeriodNs;
    g.deadline = g.ready + admissionBudgetNs(s.rechecking ?
        std::max(s.trustedPeriodNs, s.tentativePeriodNs) : s.trustedPeriodNs);
    g.initialDeadline=g.deadline;
    auto clean = [&](const Group &item, const Evidence &v) {
        return s.trustedPeriodNs && !s.rechecking && !item.planConflict && v.pos && !item.suspect &&
               v.span < std::max<Time>(1, s.trustedPeriodNs / 2);
    };
    auto deliver=[&](Group& item,const Evidence& v,bool replay) {
        proof_.reset();
        Outcome outcome;
        switch (publish(item)) {
        case PublishResult::Published:
            last_=Link{*v.pos,item.seq};
            if (clean(item, v) && item.version == s.periodVersion && item.source == s.periodSource &&
                item.periodAtReady == s.trustedPeriodNs && item.source != PeriodSource::Unknown)
                proof_ = Proof{*last_, item.run, item.version, item.source, item.periodAtReady, 0};
            outcome=replay?Outcome::Replay:Outcome::Direct;
            if (replay) {
                ++s.replayedGroups;
                const auto at=item.publishNs?item.publishNs:now;
                s.maxReplayDelayNs=std::max(s.maxReplayDelayNs,at-item.ready);
                s.maxFirstToPublishDelayNs=std::max(s.maxFirstToPublishDelayNs,at-v.first);
            } else ++s.directPassedGroups;
            break;
        case PublishResult::Filtered:
            // A known control occupies a physical position but is not an image.
            last_=Link{*v.pos,item.seq};
            ++s.filteredOtherGroups;
            outcome=Outcome::Filter;
            break;
        case PublishResult::Expired:
            if (!item.rejection) item.rejection="publish_expired";
            ++s.droppedUnconfirmedTimeoutGroups;
            outcome=Outcome::Timeout;
            break;
        }
        if (settled) settled(item,outcome,false);
    };
    if (s.state == SyncAdmissionState::Synced && queue_.empty() && clean(g, e) &&
        (!last_ || follows(*last_, {*e.pos, g.seq}))) {
        deliver(g,e,false);
        return;
    }
    if (!s.firstSuspicionNs && (g.suspect || e.mismatch || (s.trustedPeriodNs && !clean(g, e))))
        s.firstSuspicionNs = now;
    if (s.state != SyncAdmissionState::Unconfirmed)
        s.state = SyncAdmissionState::Probing;
    if (queue_.size() >= kMaxHeldGroups) {
        const auto mismatch=inspect(queue_.front(),lookup,s.cardCount).mismatch;
        if(mismatch) ++s.provenMismatchedGroups;
        proof_.reset();
        if(settled) settled(queue_.front(),Outcome::Capacity,mismatch);
        queue_.pop_front();
        ++s.droppedUnconfirmedTimeoutGroups;
        s.state = SyncAdmissionState::Unconfirmed;
    }
    queue_.push_back(std::move(g));
    if (bindDeadline) bindDeadline(queue_.back());
    s.peakHeldGroups = std::max<uint64_t>(s.peakHeldGroups, queue_.size());
    if (queue_.size() < 2 || !clean(queue_.back(), e))
        return;
    const auto &prior = queue_[queue_.size() - 2];
    auto previous = inspect(prior, lookup, s.cardCount);
    if (!clean(prior, previous)) {
        // A single mixed arrival bucket can close before the delayed peers
        // arrive. Re-evaluate that one group after the bucket streak clears,
        // only if two independent projected positions now prove continuity.
        if (queue_.size() < 3 || queue_[queue_.size() - 3].suspect || !previous.pos ||
            previous.span >= std::max<Time>(1, s.trustedPeriodNs / 2) ||
            !follows({*previous.pos, prior.seq}, {*e.pos, queue_.back().seq}))
            return;
    }
    // Walk backwards from the clean pair. Never validate an earlier broken
    // prefix just because two unrelated groups recovered.
    size_t start = queue_.size();
    const char* cutoff="position_chain";
    std::optional<Link> next;
    while (start) {
        const auto &item = queue_[start - 1];
        auto v = inspect(item, lookup, s.cardCount);
        if (item.planConflict) { cutoff="plan_conflict"; break; }
        if (now>item.deadline) { cutoff="deadline"; break; }
        if (!v.pos) { cutoff=v.mismatch?"position_mismatch":"missing_position"; break; }
        if (next && !follows({*v.pos,item.seq},*next)) break;
        if (item.version!=s.periodVersion) {
            const bool runChanged=!(item.run==queue_.back().run);
            const bool rateChanged=item.periodAtReady>0 && s.trustedPeriodNs>0 &&
                std::abs(s.trustedPeriodNs-item.periodAtReady)*5>item.periodAtReady;
            const bool sourceChanged=item.source!=PeriodSource::Unknown && item.source!=s.periodSource;
            // Same-clock recovery keeps the independent successor proof.
            // Changed clocks need fresh span evidence within the same run.
            if (runChanged || ((rateChanged || sourceChanged) &&
                               v.span>=std::max<Time>(1,s.trustedPeriodNs/2))) {
                cutoff="version_change";
                break;
            }
        }
        if (last_ && (v.pos->round < last_->pos.round ||
                      (v.pos->round == last_->pos.round && v.pos->index <= last_->pos.index)))
            break;
        next = Link{*v.pos, item.seq};
        --start;
    }
    if (start + 2 > queue_.size())
        return;
    const auto brokenPrefix = start;
    bool bridge = start == 0 && last_ && proof_ && proof_->skipped > 0 &&
                  clean(prior, previous) && clean(queue_.back(), e);
    if (bridge) {
        // Recheck the entire retained suffix without committing speculative positions.
        auto cursor = *proof_;
        for (const auto &item : queue_) {
            const auto v = inspect(item, lookup, s.cardCount);
            if (now > item.deadline || !cursor.accepts(item, v, s)) {
                bridge = false;
                break;
            }
            cursor.tail = {*v.pos, item.seq};
        }
    }
    if (start || (last_ && !follows(*last_, *next) && !bridge)) {
        while (start + 2 < queue_.size() &&
               !clean(queue_[start], inspect(queue_[start], lookup, s.cardCount)))
            ++start;
    }
    for (size_t i = 0; i < queue_.size(); ++i) {
        auto &item = queue_[i];
        auto v = inspect(item, lookup, s.cardCount);
        if (i < start) {
            if (v.mismatch)
                ++s.provenMismatchedGroups;
            proof_.reset();
            item.rejection = item.planConflict ? "plan_conflict" :
                             (i < brokenPrefix ? cutoff : "unclean_after_gap");
            ++s.droppedUnconfirmedTimeoutGroups;
            if(settled) settled(item,Outcome::Timeout,v.mismatch);
            continue;
        }
        deliver(item,v,true);
    }
    queue_.clear();
    s.state = SyncAdmissionState::Synced;
}
} // namespace paimage
