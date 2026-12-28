#include "PaimageAcquisition/CardSequenceSkew.h"
#include <algorithm>
#include <cstdlib>

namespace paimage {
namespace {
template <class V> Time median(V v) {
    std::sort(v.begin(), v.end());
    return (v[(v.size() - 1) / 2] + v[v.size() / 2]) / 2;
}
Time half(Time t) { return t ? std::max<Time>(1, t / 2) : 25000001; }
} // namespace

void CardSequenceSkewMonitor::begin(int cards, uint64_t session) {
    *this = {};
    clocks_.resize(cards);
    status.cardCount = cards;
    status.measurementSession = session;
    status.state = SyncAdmissionState::Probing;
}
Time CardSequenceSkewMonitor::window() const {
    auto t=status.trustedPeriodNs;
    if (status.rechecking && status.tentativePeriodNs<t) t=status.tentativePeriodNs;
    return std::min<Time>(25000000, half(t));
}
void CardSequenceSkewMonitor::estimate(Clock &c, uint16_t seq, Time first, Time plan) {
    auto &s = status;
    const auto dt = c.last && diffTriggerSeq(seq, *c.last)==1 ? first-c.first : 0;
    c.step = dt;
    auto compatible = [](Time a, Time b) { return a * 20 > b * 11 && a <= b * 9 / 5; };
    auto trust = [&](Time t, PeriodSource source) {
        if (s.rechecking || s.trustedPeriodNs!=t || source!=s.periodSource) ++s.periodVersion;
        s.trustedPeriodNs=t;
        s.periodSource=source;
        s.rechecking=false;
        s.tentativePeriodNs=0;
    };
    if (plan && plan!=rejectedPlan_ && plan!=s.trustedPeriodNs &&
        (!dt || compatible(dt,plan))) {
        trust(plan,PeriodSource::ControlPlan);
        rejectedPlan_=0;
        for(auto &clock:clocks_) clock.steps.clear();
    }
    if (dt<=0 || dt>=500000000) {
        c.steps.clear();
        return;
    }
    auto old=s.trustedPeriodNs;
    if (old && !compatible(dt,old) && !s.rechecking) {
        ++s.periodVersion;
        recheckGen_=obsGen_;
        s.rechecking=true;
        s.tentativePeriodNs=dt;
        for(auto &clock:clocks_) clock.steps.clear();
    }
    // Independent runs of consecutive unit steps. A stale plan cannot veto
    // training or re-enable the previous tolerance during a transition.
    c.steps.push_back(dt);
    while (c.steps.size()>9) c.steps.pop_front();
    // A peer still describing the last pulse cannot cancel a rate change.
    if (s.rechecking && compatible(dt,old)) {
        int steady=0;
        for (const auto &peer:clocks_) {
            if (&peer!=&c && peer.seenGen<=recheckGen_) continue;
            const auto t=&peer==&c?first:peer.first;
            if (std::abs(t-first)<half(old) && compatible(peer.step,old)) ++steady;
        }
        if (steady>=2)
            trust(old,s.periodSource);
    }
    if (old && !s.rechecking && s.periodSource==PeriodSource::ControlPlan) return;
    std::vector<Time> samples;
    for (const auto &clock:clocks_) {
        const auto n=clock.steps.size();
        if(n<3) continue;
        const auto begin=clock.steps.end()-std::min<size_t>(n,4);
        const auto bounds=std::minmax_element(begin,clock.steps.end());
        if (*bounds.second*5<=*bounds.first*6)
            samples.push_back(median(std::vector<Time>(begin,clock.steps.end())));
    }
    if (samples.size()<2) return;
    std::sort(samples.begin(),samples.end());
    for(size_t i=1;i<samples.size();++i) {
        if(samples[i]*5>samples[i-1]*6) continue;
        const auto t=(samples[i]+samples[i-1])/2;
        if (old && compatible(t,old) && s.periodSource==PeriodSource::ControlPlan)
            trust(old,PeriodSource::ControlPlan);
        else {
            if (old && !compatible(t,old) && s.periodSource==PeriodSource::ControlPlan)
                rejectedPlan_=old;
            trust(t,PeriodSource::ExternalInferred);
        }
        break;
    }
}

void CardSequenceSkewMonitor::observe(const CardFrame &f, Time plan, Time now, uint64_t generation) {
    if (!f.complete || f.card < 0 || f.card >= status.cardCount ||
        f.measurementSession != status.measurementSession)
        return;
    auto &c = clocks_[f.card];
    if (c.last && diffTriggerSeq(f.trigger, *c.last) <= 0) {
        if (int(*c.last) - f.trigger < 256)
            return;
        c = {};
        if (!status.detected)
            status.state = SyncAdmissionState::Probing;
    }
    ++obsGen_;
    estimate(c, f.trigger, f.first, plan);
    c.seenGen=obsGen_;
    c.last = f.trigger;
    c.first = f.first;
    auto best = buckets_.end();
    Time distance = window() + 1;
    for (auto it = buckets_.begin(); it != buckets_.end(); ++it) {
        if (it->seq.count(f.card)) {
            best = buckets_.end();
            distance = window() + 1;
            continue;
        }
        auto d = std::abs(it->ref - f.first);
        if (d < distance) {
            best = it;
            distance = d;
        }
    }
    if (best == buckets_.end()) {
        auto where = std::find_if(buckets_.begin(), buckets_.end(), [&](auto &b) { return b.ref > f.first; });
        best = buckets_.insert(where, Bucket{f.first, f.first, generation, {}});
    }
    best->seq[f.card] = f.trigger;
    best->latest = std::max(best->latest, f.first);
    while (!buckets_.empty() &&
           (buckets_.size() > 8 || int(buckets_.front().seq.size()) == status.cardCount ||
            std::any_of(std::next(buckets_.begin()), buckets_.end(), [&](const Bucket &b) {
                return b.seq.size() >= 2 && b.ref - buckets_.front().ref > window();
            })))
        finish(now);
}
void CardSequenceSkewMonitor::finish(Time now) {
    auto b = std::move(buckets_.front());
    buckets_.pop_front();
    if (b.seq.size() < 2)
        return;
    ++status.cohortsEvaluated;
    if (status.detected)
        return;
    auto [ref, base] = *b.seq.begin();
    if (std::all_of(b.seq.begin(), b.seq.end(), [&](auto p) { return p.second == base; })) {
        streak_ = 0;
        candidate_ = {};
        return;
    }
    if (!status.firstSuspicionNs)
        status.firstSuspicionNs = b.ref;
    int common = -1;
    bool same = true, pair = false;
    for (auto [card, seq] : b.seq) {
        if (!candidate_.seq.count(card))
            continue;
        if (common < 0)
            common = card;
        const auto delta = diffTriggerSeq(seq, b.seq.at(common));
        same &= delta == diffTriggerSeq(candidate_.seq.at(card), candidate_.seq.at(common));
        pair |= delta && diffTriggerSeq(seq, candidate_.seq.at(card)) > 0 &&
                diffTriggerSeq(b.seq.at(common), candidate_.seq.at(common)) > 0;
    }
    streak_ = same && pair ? streak_ + 1 : 1;
    candidate_ = b;
    if (streak_ < 3)
        return;
    status.detected = true;
    status.state = SyncAdmissionState::ConfirmedSkew;
    status.detectedAtNs = now;
    status.detectedRoundGeneration = b.generation;
    status.referenceCard = ref;
    for (auto [card, seq] : b.seq) {
        status.cardObserved[card] = true;
        status.sampleTriggerSeq[card] = seq;
        status.offsetFromReference[card] = diffTriggerSeq(seq, base);
    }
}
void CardSequenceSkewMonitor::flush(Time now, bool force) {
    const auto budget = status.trustedPeriodNs ? 2 * status.trustedPeriodNs : 100000000;
    while (!buckets_.empty() && (force || now - buckets_.front().latest > budget ||
                                 int(buckets_.front().seq.size()) == status.cardCount))
        finish(now);
}
void CardSequenceSkewMonitor::onTimeoutBoundary() {
    buckets_.clear();
    streak_ = 0;
    candidate_ = {};
    obsGen_=recheckGen_=0;
    for (auto &clock : clocks_) clock={};
    rejectedPlan_=0;
    status.rechecking=false;
    status.trustedPeriodNs=status.tentativePeriodNs=0;
    status.periodSource=PeriodSource::Unknown;
    ++status.periodVersion;
    if (!status.detected) status.state=SyncAdmissionState::Probing;
}

void CommonRoundTracker::bindCandidate(const std::vector<Frame> &frames, Time deadline) {
    for (const auto &frame : frames) {
        if (!frame || frame->card < 0 || frame->card >= int(lanes_.size()))
            continue;
        auto &lane = lanes_[frame->card];
        if (std::find(lane.held.begin(), lane.held.end(), frame) != lane.held.end()) {
            auto [it, inserted]=lane.deadlines.try_emplace(frame.get(),deadline);
            if (!inserted) it->second=std::min(it->second,deadline);
        }
    }
}
bool CommonRoundTracker::pending() const {
    return !head_.empty() ||
           std::any_of(lanes_.begin(), lanes_.end(), [](auto &lane) { return !lane.held.empty(); });
}
void CommonRoundTracker::commit(Frame f, int64_t pos, const Commit &out) {
    auto &lane = lanes_.at(f->card);
    const auto next = lane.pos + 1;
    const char *reason =
        !next ? "missing_round_head"
              : (diffTriggerSeq(f->trigger, lane.seq) > 1 ? "wire_seq_jump" : "hardware_missed_edge");
    auto [slot, first] = slots_.try_emplace(pos, Slot{f->first, 0});
    if (first && timing) slot->second.source=timing(f);
    ++slot->second.members;
    slot->second.mask |= 1u<<f->card;
    slot->second.seq[f->card]=f->trigger;
    slot->second.times[f->card]=f->first;
    lane.first=f->first;
    lane.pos = pos;
    lane.seq = f->trigger;
    if (slots_.size() > 64)
        slots_.erase(slots_.begin());
    out({f, pos, first, next, reason});
}
// A collective jump is not a reason to advance a lane until all four
// independent wire and time deltas agree. Never iterate over a raw delta.
CommonRoundTracker::CollectiveOutcome CommonRoundTracker::collective(Time t,Time now,const Commit &out) {
    if (!t || lanes_.size()!=4 || slots_.empty() || slots_.rbegin()->second.mask!=15) return CollectiveOutcome::None;
    const auto last=slots_.rbegin()->first;
    bool gap=true,reset=true;
    Time lo=INT64_MAX,hi=0;
    for (auto &lane:lanes_) {
        if (lane.pos!=last || lane.held.empty() || !lane.held.front()->complete ||
            now>lane.held.front()->closed+std::min<Time>(2*t,100000000)) return CollectiveOutcome::None;
        auto f=lane.held.front();
        auto d=diffTriggerSeq(f->trigger,lane.seq);
        auto elapsed=f->first-lane.first;
        gap &= d==2 && std::abs(elapsed-2*t)<half(t);
        reset &= (d < 0 || d > 64) && std::abs(elapsed-t)<half(t);
        lo=std::min(lo,f->first);
        hi=std::max(hi,f->first);
    }
    if ((!gap && !reset) || hi-lo>=half(t) || now-hi>std::min<Time>(3*t,100000000)) return CollectiveOutcome::None;
    if (gap) out({{},last+1,true,0,"common_missing",true});
    for (auto &lane:lanes_) {
        auto f=lane.held.front();
        lane.rawDeadlines.erase(f.get());
        lane.held.pop_front();
        lane.deadlines.erase(f.get());
        if (gap) commit(f,last+2,out);
        else out({f,-1,false,0,"sequence_discontinuity",false,true});
    }
    if (gap) return CollectiveOutcome::Gap;
    // No successor from the broken segment can use the previous origin.
    for (auto& lane:lanes_) while (!lane.held.empty()) {
        auto f=lane.held.front();
        lane.held.pop_front();
        lane.rawDeadlines.erase(f.get());
        lane.deadlines.erase(f.get());
        out({f,-1,false,0,"sequence_discontinuity",false,true});
    }
    return CollectiveOutcome::Reset;
}

// Only two previously anchored observers may witness a simultaneous reset.
// Check all three slots against each original witness, without letting either
// suspect lane contribute to the proof for the other.
void CommonRoundTracker::recoverPair(Time t,Time now,const Commit &out) {
    if (!t || lanes_.size()!=4) return;
    std::vector<int> pair;
    for(int i=0;i<4;++i) if(lanes_[i].held.size()>=3) pair.push_back(i);
    if(pair.size()!=2) return;
    const auto anchor=lanes_[pair[0]].pos;
    if(anchor<0 || lanes_[pair[1]].pos!=anchor || !slots_.count(anchor) ||
       slots_.at(anchor).mask!=15) return;
    const auto witnesses=15u ^ (1u<<pair[0]) ^ (1u<<pair[1]);
    int64_t unique=-1;
    for (auto start:{anchor+1,anchor+2}) {
        bool ok=true;
        for(int i=0;i<3 && ok;++i) {
            auto it=slots_.find(start+i);
            if(it==slots_.end() || it->second.mask!=witnesses) {ok=false;break;}
            const auto& slot=it->second;
            auto lo=slot.first,hi=lo;
            for(int c=0;c<4;++c) {
                if(witnesses&(1u<<c)) {
                    for(auto p=anchor+1;p<=start+i;++p) {
                        auto a=slots_.find(p-1),b=slots_.find(p);
                        if(a==slots_.end() || b==slots_.end() || !(b->second.mask&(1u<<c)) ||
                           diffTriggerSeq(b->second.seq[c],a->second.seq[c])!=1 ||
                           std::abs(b->second.times[c]-a->second.times[c]-t)>=half(t)) {ok=false;break;}
                    }
                    lo=std::min(lo,slot.times[c]);hi=std::max(hi,slot.times[c]);
                } else {
                    auto &lane=lanes_[c];
                    auto f=lane.held[i];
                    const auto &head=lane.held.front();
                    if (!f->complete || diffTriggerSeq(f->trigger,head->trigger)!=i ||
                        std::abs(f->first-lane.first-(start+i-anchor)*t)>=half(t) ||
                        now>head->closed+std::min<Time>(3*t,100000000)) ok=false;
                    lo=std::min(lo,f->first);hi=std::max(hi,f->first);
                }
            }
            if(hi-lo>=half(t)) ok=false;
        }
        if(ok) {
            if(unique>=0) return;
            unique=start;
        }
    }
    if(unique<0) return;
    for(int i=0;i<3;++i) for(int c:pair) {
        auto &lane=lanes_[c];
        auto f=lane.held.front();
        lane.rawDeadlines.erase(f.get());
        lane.held.pop_front();
        lane.deadlines.erase(f.get());
        commit(f,unique+i,out);
    }
}

void CommonRoundTracker::resolve(Lane &lane, Time now, Time period, bool force, const Commit &out) {
    while (!lane.held.empty()) {
        auto f = lane.held.front();
        const auto delta = diffTriggerSeq(f->trigger, lane.seq);
        const bool anchored = lane.pos >= 0 && delta > 0;
        auto p = anchored ? lane.pos + delta : -1;
        auto matches = [&](int64_t pos, Time time) {
            auto it = slots_.find(pos);
            return it != slots_.end() && std::abs(time - it->second.first) < half(period);
        };
        const auto bound = lane.deadlines.find(f.get());
        const auto deadline=bound==lane.deadlines.end()?lane.rawDeadlines.at(f.get()):bound->second;
        if (now>deadline && bound==lane.deadlines.end()) {
            lane.rawDeadlines.erase(f.get());
            lane.held.pop_front();
            out({f,-1,false,0,"position_expired"});
            continue;
        }
        // A missing edge followed by a faster train can look like a +1
        // inside the old half-period. Compare both the peer skew and this
        // lane's own step against the clock frozen at the original slot.
        const auto old=slots_.find(p);
        const auto source=timing ? timing(f) : Timing{};
        const auto prior=old==slots_.end()?Timing{}:old->second.source;
        // Coincident first packets on a proven unit step identify the
        // same physical pulse even if START changes while callbacks run.
        // This exception is raw-only. validateRun still denies imaging.
        const bool coincident=anchored && delta==1 && old!=slots_.end() &&
            old->second.first==f->first && prior.period && f->first-lane.first==prior.period;
        const bool conflict=!coincident && source.run && prior.run && !(*source.run==*prior.run);
        const auto late=old==slots_.end()?0:f->first-old->second.first;
        // Cap at 90% of a 200 Hz step. Slow source clocks must not hide
        // even the shortest supported transition behind a large tolerance.
        const auto margin=std::min<Time>(prior.period*18/100,4500000);
        const bool disputed=conflict || (anchored && delta==1 && prior.period &&
            late>=margin && f->first-lane.first>=prior.period+margin &&
            !(old->second.mask & (1u<<f->card)));
        // Independent peers have moved together to a compressed +1 slot.
        // No successor of the disputed lane is needed for that proof.
        if (disputed && delta==1 && now<=deadline && slots_.count(p+1)) {
            const auto& next=slots_.at(p+1);
            const auto step=next.first-old->second.first;
            const auto radius=std::min<Time>(1000000,half(step));
            bool proven=step>0 && step*5<prior.period*3 && next.members>=2 &&
                (!source.run || !next.source.run || *source.run==*next.source.run);
            for (size_t i=0;proven && i<lanes_.size();++i) if (next.mask & (1u<<i))
                proven=(old->second.mask & (1u<<i)) &&
                    diffTriggerSeq(next.seq[i],old->second.seq[i])==1 &&
                    std::abs(next.times[i]-f->first)<radius;
            if (proven) {
                lane.deadlines.erase(f.get());
                lane.rawDeadlines.erase(f.get());
                lane.held.pop_front();
                commit(f,p+1,out);
                continue;
            }
        }
        // A following pulse at the original cadence brackets a genuinely
        // late member. Use first-packet times even when closes are inverted.
        const bool bracketedOld=disputed && !conflict && slots_.count(p+1) &&
            slots_.at(p+1).first-f->first>=half(prior.period) &&
            slots_.at(p+1).first-old->second.first>=prior.period*3/4;
        if ((!disputed || bracketedOld) && anchored && (matches(p, f->first) || (!slots_.count(p) && p == slots_.rbegin()->first + 1))) {
            lane.deadlines.erase(f.get());
            lane.rawDeadlines.erase(f.get());
            lane.held.pop_front();
            commit(f, p, out);
            continue;
        }
        // Two subsequent projected matches prove jitter. A changed offset
        // needs three consecutive independent time matches, including head.
        auto aligned = [&](int64_t start, int from) {
            if (lane.held.size() < 3)
                return false;
            for (int i = from; i < 3; ++i)
                if (!matches(start + i, lane.held[i]->first) ||
                    slots_.at(start + i).members <
                        (lanes_.size() + 1) / 2 + (lanes_.size() > 2 && lanes_.size() % 2 == 0) ||
                    diffTriggerSeq(lane.held[i]->trigger, f->trigger) != i)
                    return false;
            return true;
        };
        // Several adjacent positions may be delayed. Validate the entire
        // contiguous prefix against the next two clean peer positions.
        bool recovered = false;
        if (anchored && !conflict) {
            int clean = 0;
            for (size_t i = 1; i < lane.held.size(); ++i) {
                if (diffTriggerSeq(lane.held[i]->trigger, f->trigger) != int(i))
                    break;
                clean = matches(p + i, lane.held[i]->first) ? clean + 1 : 0;
                // A run of slow arrivals can look like two missed edges.
                // A fourth independent frame back at its projected slot
                // rules out the offset if it would duplicate that slot.
                const bool collision=i>=3 && clean==1 && matches(p+i,lane.held[i-1]->first) &&
                    slots_.at(p+i).members>=2 && lane.held[i]->first>lane.held[i-1]->first &&
                    lane.held[i]->first-lane.held[i-1]->first<half(period);
                // In a two-card Count rollover one card may finish the old
                // assembly after its peer already started the new head. A
                // matched pair on each side proves a unique intervening
                // wire position, without treating the late head as clean.
                const bool bracketed=lanes_.size()==2 && i==1 && clean==1 && delta==1 &&
                    slots_.count(lane.pos) && slots_.at(lane.pos).mask==3 && slots_.count(p) &&
                    slots_.at(p).members==1 && f->complete && lane.held[i]->complete &&
                    f->first>lane.first && f->first<lane.held[i]->first &&
                    std::abs(f->first-lane.first-period)<half(period) &&
                    std::abs(f->first-slots_.at(p).first)<period &&
                    slots_.at(lane.pos).seq[0]==slots_.at(lane.pos).seq[1] &&
                    slots_.at(p).seq[1-f->card]==f->trigger &&
                    slots_.at(p+1).seq[1-f->card]==lane.held[i]->trigger;
                if (clean == 2 || collision || bracketed) {
                    recovered = true;
                    break;
                }
            }
        }
        // A late first member has two possible origins. Its own successors
        // must independently occupy peer positions 1 and 2 to prove 0.
        if (!anchored && lane.pos<0 && slots_.count(0) && aligned(0,1) &&
            f->first<lane.held[1]->first && f->first>=slots_.at(0).first &&
            f->first-slots_.at(0).first<period) {
            recovered=true;
            p=0;
        }
        if (!recovered) {
            p = -1;
            for (auto [q, t] : slots_) {
                if (q > lane.pos && !(disputed && q==lane.pos+delta) &&
                    (!source.run || !t.source.run || *source.run==*t.source.run) && aligned(q, 0)) {
                    p = q;
                    break;
                }
            }
        }
        if (p < 0 && !force && lane.held.size() < 8 && now <= deadline)
            break;
        // At expiry, a slow card can have exactly one vacant slot between
        // two confirmed neighbours. Require all peer lanes at the successor,
        // a consecutive wire sequence and a clean successor timestamp. This
        // settles raw ownership only; sync still needs its own clean pair.
        if (p < 0 && !conflict && anchored && delta == 1 && bound != lane.deadlines.end() &&
            lane.held.size() >= 2 && diffTriggerSeq(lane.held[1]->trigger, f->trigger) == 1) {
            const auto gap = lane.pos + 1;
            const auto next = gap + 1;
            if (slots_.count(lane.pos) && slots_.at(lane.pos).members == lanes_.size() &&
                slots_.count(gap) && slots_.at(gap).members + 1 == lanes_.size() &&
                matches(next, lane.held[1]->first) && slots_.at(next).members + 1 == lanes_.size() &&
                f->first > slots_.at(lane.pos).first && f->first < slots_.at(next).first - half(period) &&
                std::all_of(lanes_.begin(), lanes_.end(), [&](const Lane &peer) {
                    // The first packet of the next pulse can trigger expiry
                    // after this peer has advanced. Compare its projection
                    // back to the successor, not just its latest sequence.
                    return &peer == &lane ||
                           (peer.pos >= next &&
                            diffTriggerSeq(peer.seq, lane.held[1]->trigger) == peer.pos - next);
                }))
                p = gap;
        }
        lane.deadlines.erase(f.get());
        lane.rawDeadlines.erase(f.get());
        lane.held.pop_front();
        if (p < 0)
            out({f, -1, false, 0, "ambiguous_position"});
        else
            commit(f, p, out);
    }
}
void CommonRoundTracker::flush(Time now, Time period, bool force, const Commit &out) {
    if (!head_.empty()) {
        const auto budget = period ? std::min<Time>(2 * period, 100000000) : 100000000;
        if (!force && head_.size() < lanes_.size() && now - head_.front()->closed <= budget)
            return;
        for (auto &f : head_)
            commit(f, 0, out);
        head_.clear();
    }
    for (auto &lane : lanes_)
        resolve(lane, now, period, force, out);
}
void CommonRoundTracker::add(Frame f, Time period, Time now, const Commit &out, Time boundDeadline) {
    if (slots_.empty()) {
        const bool next =
            !head_.empty() &&
            (std::any_of(head_.begin(), head_.end(), [&](auto &h) { return h->card == f->card; }) ||
             std::abs(f->first - head_.front()->first) > std::min<Time>(half(period), 25000000));
        if (!next) {
            head_.push_back(f);
            flush(now, period, false, out);
            return;
        }
        flush(now, period, true, out);
    }
    auto &lane = lanes_.at(f->card);
    // Freeze at first suspension. A successor behind a disputed head is
    // part of the same three-observation proof even if it later becomes
    // the next +1 after that head is committed.
    const auto delta=diffTriggerSeq(f->trigger,lane.seq);
    const bool reanchor=!lane.held.empty() || lane.pos<0 || delta!=2 ||
        std::abs(f->first-lane.first-2*period)>=half(period);
    const Time budget=period ? std::min<Time>((reanchor?3:2)*period,100000000) : 100000000;
    lane.rawDeadlines.emplace(f.get(),f->closed+budget);
    lane.held.push_back(f);
    if (boundDeadline) lane.deadlines.emplace(f.get(),boundDeadline);
    if (collective(period,now,out)==CollectiveOutcome::Reset) return;
    resolve(lane, now, period, false, out);
    for (auto &other : lanes_)
        if (&other != &lane && !other.held.empty())
            resolve(other, now, period, false, out);
    recoverPair(period,now,out);
}
} // namespace paimage
