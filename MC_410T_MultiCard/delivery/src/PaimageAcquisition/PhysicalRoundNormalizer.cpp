#include "PaimageAcquisition/PhysicalRoundNormalizer.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>
#include <utility>

namespace paimage {

namespace {
constexpr const char* kBasis = "first-visible-operational";
constexpr const char* kTimeoutBasis = "physical-idle-timeout";
}

PhysicalRoundNormalizer::PhysicalRoundNormalizer(
    std::uint64_t configuredLogicalTriggersPerRound,
    Observer observer,
    std::size_t recentDecisionCacheCapacity)
    : policy_{configuredLogicalTriggersPerRound},
      cacheCapacity_(recentDecisionCacheCapacity),
      observer_(std::move(observer)) {
    if (policy_.logicalTriggers == 0)
        throw std::invalid_argument("logical round count must be positive");
    if (cacheCapacity_ == 0)
        throw std::invalid_argument("recent decision cache capacity must be positive");
}

std::int64_t PhysicalRoundNormalizer::timeoutToNs(double seconds) {
    if (!std::isfinite(seconds) || seconds < 0.0)
        throw std::invalid_argument("physical round timeout must be finite and non-negative");
    if (seconds == 0.0)
        return 0;
    const long double ns = static_cast<long double>(seconds) * 1000000000.0L;
    if (ns > static_cast<long double>(std::numeric_limits<std::int64_t>::max()))
        throw std::out_of_range("physical round timeout is too large");
    return std::max<std::int64_t>(1, static_cast<std::int64_t>(std::ceil(ns)));
}

void PhysicalRoundNormalizer::resetSessionLocked(std::uint64_t measurementSession) {
    roundPolicies_.clear();
    measurementSession_ = measurementSession;
    roundGeneration_ = 0;
    physicalDistinctObserved_ = 0;
    operationalControlFiltered_ = 0;
    logicalDistinctAccepted_ = 0;
    countBoundaryResets_ = 0;
    timeoutBoundaryResets_ = 0;
    lastSpan_=0;
    lastCompletedPhysicalDistinctCount_ = 0;
    lastCompletedStartupFilteredCount_ = 0;
    resetCurrentRoundLocked();
    adoptPendingPolicyLocked();
    recentDecisions_.clear();
}

void PhysicalRoundNormalizer::resetCurrentRoundLocked() {
    currentLogicalDistinctCount_ = 0;
    span_=0;
    currentPhysicalDistinctCount_ = 0;
    currentStartupFilteredCount_ = 0;
    lastDistinctTriggerTimeNs_ = 0;
    lastDistinctTriggerSeq_ = 0;
    hasLastDistinctTrigger_ = false;
    state_ = policy_.startupControls == 0
        ? PhysicalRoundState::CollectingScan
        : PhysicalRoundState::AwaitingControl;
}

void PhysicalRoundNormalizer::latchCompletedRoundLocked() {
    lastSpan_=span_;
    lastCompletedPhysicalDistinctCount_ = currentPhysicalDistinctCount_;
    lastCompletedStartupFilteredCount_ = currentStartupFilteredCount_;
}

void PhysicalRoundNormalizer::beginSession(std::uint64_t measurementSession) {
    std::lock_guard<std::mutex> lock(mutex_);
    resetSessionLocked(measurementSession);
}

void PhysicalRoundNormalizer::breakCommonSegment() {
    std::lock_guard<std::mutex> lock(mutex_);
    latchCompletedRoundLocked();
    resetCurrentRoundLocked();
    ++roundGeneration_;
    adoptPendingPolicyLocked();
}
void PhysicalRoundNormalizer::endSession() {
    std::lock_guard<std::mutex> lock(mutex_);
    resetCurrentRoundLocked();
    adoptPendingPolicyLocked();
}

bool PhysicalRoundNormalizer::stageRoundPolicy(const PhysicalRoundPolicy& policy) {
    if (!policy.logicalTriggers)
        throw std::invalid_argument("logical round count must be positive");
    const auto timeoutNs = timeoutToNs(policy.timeoutSec);
    std::lock_guard<std::mutex> lock(mutex_);
    pendingPolicy_ = PendingPolicy{policy, timeoutNs};
    if (span_) return false;
    adoptPendingPolicyLocked();
    return true;
}

void PhysicalRoundNormalizer::adoptPendingPolicyLocked() {
    if (!pendingPolicy_) return;
    policy_ = pendingPolicy_->value;
    timeoutResetNs_ = pendingPolicy_->timeoutNs;
    state_ = policy_.startupControls == 0
        ? PhysicalRoundState::CollectingScan : PhysicalRoundState::AwaitingControl;
    pendingPolicy_.reset();
}

PhysicalRoundEvent PhysicalRoundNormalizer::eventLocked(
    PhysicalRoundEvent::Kind kind, std::uint16_t triggerSeq, const char* basis,
    std::int64_t idleDurationNs, bool hasLastDistinctTriggerSeq,
    std::uint16_t lastDistinctTriggerSeq, bool hasNextVisibleTriggerSeq,
    std::uint16_t nextVisibleTriggerSeq) const {
    PhysicalRoundEvent event;
    event.kind = kind;
    event.measurementSession = measurementSession_;
    event.roundGeneration = roundGeneration_;
    event.triggerSeq = triggerSeq;
    event.configuredLogicalTriggersPerRound = policy_.logicalTriggers;
    event.physicalDistinctObserved = physicalDistinctObserved_;
    event.operationalControlFiltered = operationalControlFiltered_;
    event.logicalDistinctAccepted = logicalDistinctAccepted_;
    event.countBoundaryResets = countBoundaryResets_;
    event.timeoutBoundaryResets = timeoutBoundaryResets_;
    event.currentLogicalDistinctCount = currentLogicalDistinctCount_;
    event.startupFilterTriggerCount = policy_.startupControls;
    event.disableCountBoundary = policy_.disableCount;
    event.currentPhysicalDistinctCount = currentPhysicalDistinctCount_;
    event.currentStartupFilteredCount = currentStartupFilteredCount_;
    event.lastCompletedPhysicalDistinctCount = lastCompletedPhysicalDistinctCount_;
    event.lastCompletedStartupFilteredCount = lastCompletedStartupFilteredCount_;
    event.timeoutResetSec = policy_.timeoutSec;
    event.idleDurationNs = idleDurationNs;
    event.configuredTimeoutNs = timeoutResetNs_;
    event.lastDistinctTriggerSeq = lastDistinctTriggerSeq;
    event.nextVisibleTriggerSeq = nextVisibleTriggerSeq;
    event.hasLastDistinctTriggerSeq = hasLastDistinctTriggerSeq;
    event.hasNextVisibleTriggerSeq = hasNextVisibleTriggerSeq;
    event.physicalRoundTimeoutEnabled = timeoutResetNs_ > 0;
    event.state = state_;
    event.basis = basis ? basis : kBasis;
    event.policy = policy_;
    return event;
}

void PhysicalRoundNormalizer::notify(const PhysicalRoundEvent& event) const {
    if (observer_)
        observer_(event);
}

void PhysicalRoundNormalizer::trimCacheLocked() {
    while (recentDecisions_.size() > cacheCapacity_)
        recentDecisions_.pop_front();
}

std::optional<PhysicalRoundClassification> PhysicalRoundNormalizer::cachedClassificationLocked(
    std::uint64_t session, std::uint16_t triggerSeq) const {
    // Traverse backwards with the forward iterator (MinGW 13.1 deque).
    for (auto it = recentDecisions_.end(); it != recentDecisions_.begin();) {
        --it;
        if (it->measurementSession == session && it->triggerSeq == triggerSeq) {
            auto cached = it->classification;
            cached.newDistinct = false;
            cached.roundComplete = false;
            return cached;
        }
    }
    return {};
}

std::optional<PhysicalRoundClassification> PhysicalRoundNormalizer::cachedClassification(
    std::uint64_t session, std::uint16_t triggerSeq) const {
    std::lock_guard<std::mutex> lock(mutex_);
    return cachedClassificationLocked(session,triggerSeq);
}

PhysicalRoundClassification PhysicalRoundNormalizer::bindKnownOldTail(PhysicalRoundClassification old) {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto cached=cachedClassificationLocked(old.measurementSession,old.triggerSeq);
    if (cached && cached->roundGeneration==old.roundGeneration) return *cached;
    if (!cached && old.measurementSession==measurementSession_ && old.roundGeneration<roundGeneration_) {
        recentDecisions_.push_back({old.measurementSession,old.roundGeneration,old.triggerSeq,old});
        trimCacheLocked();
    }
    return old;
}

PhysicalRoundClassification PhysicalRoundNormalizer::commitCommonPosition(
    std::uint64_t session, std::uint64_t generation, std::uint64_t position,
    std::uint16_t seq, std::int64_t observed, std::uint64_t limit, bool first, bool vacant) {
    std::vector<PhysicalRoundEvent> events;
    PhysicalRoundClassification r;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (session != measurementSession_ || (first && generation != roundGeneration_))
            throw std::logic_error("stale common position");
        if (first) {
            roundPolicies_.emplace(generation,policy_);
            if (roundPolicies_.size()>16) roundPolicies_.erase(roundPolicies_.begin());
        }
        r.policy=roundPolicies_.at(generation);
        r.measurementSession=session;
        r.roundGeneration=generation;
        r.triggerSeq=seq;
        r.imagingTriggerLimit=limit;
        r.newDistinct=first && !vacant;
        r.startupControls=r.policy.startupControls;
        if (position<r.startupControls) {
            r.controlsRemaining=r.startupControls-position;
            r.decision=PhysicalTriggerDecision::OperationalStartupControl;
        } else {
            r.logicalTriggerIndex=position-r.startupControls;
            r.isFinalLogicalTrigger=!r.policy.disableCount &&
                position-r.startupControls+1==r.policy.logicalTriggers;
        }
        if (!first) return r;
        if (position!=span_) throw std::logic_error("nonconsecutive common position");
        ++span_;
        if (!vacant) {
            ++physicalDistinctObserved_;
            ++currentPhysicalDistinctCount_;
        }
        if (!position) events.push_back(eventLocked(PhysicalRoundEvent::Kind::RoundStarted,seq));
        if (!vacant && observed>0 && observed>=lastDistinctTriggerTimeNs_) {
            lastDistinctTriggerTimeNs_=observed;
            lastDistinctTriggerSeq_=seq;
            hasLastDistinctTrigger_=true;
        }
        if (position+1>=r.startupControls) state_=PhysicalRoundState::CollectingScan;
        if (r.controlsRemaining) {
            if (!vacant) {
                ++currentStartupFilteredCount_;
                ++operationalControlFiltered_;
                events.push_back(eventLocked(PhysicalRoundEvent::Kind::ControlFiltered,seq));
            }
        } else {
            if (!vacant) {
                ++currentLogicalDistinctCount_;
                ++logicalDistinctAccepted_;
            }
            if (r.isFinalLogicalTrigger) {
                r.roundComplete=true;
                latchCompletedRoundLocked();
                ++countBoundaryResets_;
                resetCurrentRoundLocked();
                ++roundGeneration_;
                events.push_back(eventLocked(PhysicalRoundEvent::Kind::CountBoundary,seq));
                adoptPendingPolicyLocked();
            }
        }
    }
    for (const auto& event:events) notify(event);
    return r;
}

PhysicalRoundClassification PhysicalRoundNormalizer::classify(
    std::uint64_t measurementSession, std::uint16_t triggerSeq,
    std::int64_t observedMonotonicNs, std::uint64_t imagingTriggerLimit) {
    std::vector<PhysicalRoundEvent> events;
    PhysicalRoundClassification result;
    {
        std::lock_guard<std::mutex> lock(mutex_);

        // A caller that missed the explicit lifecycle hook still gets a
        // clean session boundary. Production calls beginSession before the
        // receiver is armed, so this path is mainly a defensive test seam.
        if (measurementSession_ != measurementSession)
            resetSessionLocked(measurementSession);

        // Search newest first. Late cards retain their old classification without
        // re-emitting the one-shot boundary event or consuming any new K/n.
        if (auto cached = cachedClassificationLocked(measurementSession, triggerSeq))
            return *cached;

        // Only a new physical identity can close an idle gap. A late card
        // hits the cache above and must not refresh this anchor or create a
        // timeout boundary.
        if (currentPhysicalDistinctCount_ > 0 &&
            timeoutResetNs_ > 0 && hasLastDistinctTrigger_ &&
            observedMonotonicNs >= lastDistinctTriggerTimeNs_ &&
            observedMonotonicNs - lastDistinctTriggerTimeNs_ >= timeoutResetNs_) {
            const auto idleDurationNs = observedMonotonicNs - lastDistinctTriggerTimeNs_;
            const auto hasLastDistinctTriggerSeq = hasLastDistinctTrigger_;
            const auto lastDistinctTriggerSeq = lastDistinctTriggerSeq_;
            latchCompletedRoundLocked();
            resetCurrentRoundLocked();
            ++roundGeneration_;
            ++timeoutBoundaryResets_;
            events.push_back(eventLocked(
                PhysicalRoundEvent::Kind::TimeoutBoundary, triggerSeq,
                kTimeoutBasis, idleDurationNs, hasLastDistinctTriggerSeq,
                lastDistinctTriggerSeq, true, triggerSeq));
            adoptPendingPolicyLocked();
        }

        result.measurementSession = measurementSession_;
        result.roundGeneration = roundGeneration_;
        result.triggerSeq = triggerSeq;
        result.newDistinct = true;
        result.policy = policy_;
        result.imagingTriggerLimit = imagingTriggerLimit;
        result.startupControls = policy_.startupControls;
        if (currentStartupFilteredCount_ < policy_.startupControls)
            result.controlsRemaining = policy_.startupControls - currentStartupFilteredCount_;
        ++physicalDistinctObserved_;
        ++currentPhysicalDistinctCount_;
        ++span_;
        if (currentPhysicalDistinctCount_ == 1)
            events.push_back(eventLocked(PhysicalRoundEvent::Kind::RoundStarted, triggerSeq));

        // Frame timestamps are monotonic ingress timestamps. Do not move the
        // anchor backwards if a malformed/out-of-order source timestamp is
        // presented; importantly, repeated cards never reach this block.
        if (observedMonotonicNs > 0 &&
            (!hasLastDistinctTrigger_ ||
             observedMonotonicNs >= lastDistinctTriggerTimeNs_)) {
            lastDistinctTriggerTimeNs_ = observedMonotonicNs;
            lastDistinctTriggerSeq_ = triggerSeq;
            hasLastDistinctTrigger_ = true;
        }

        if (currentStartupFilteredCount_ < policy_.startupControls) {
            result.decision = PhysicalTriggerDecision::OperationalStartupControl;
            result.logicalTriggerIndex = -1;
            ++currentStartupFilteredCount_;
            ++operationalControlFiltered_;
            state_ = currentStartupFilteredCount_ < policy_.startupControls
                ? PhysicalRoundState::AwaitingControl
                : PhysicalRoundState::CollectingScan;
            events.push_back(eventLocked(PhysicalRoundEvent::Kind::ControlFiltered, triggerSeq));
        } else {
            result.decision = PhysicalTriggerDecision::LogicalScan;
            result.logicalTriggerIndex = static_cast<std::int64_t>(currentLogicalDistinctCount_);
            ++currentLogicalDistinctCount_;
            ++logicalDistinctAccepted_;
            if (!policy_.disableCount &&
                currentLogicalDistinctCount_ == policy_.logicalTriggers) {
                result.roundComplete = true;
                result.isFinalLogicalTrigger = true;
                latchCompletedRoundLocked();
                ++countBoundaryResets_;
                resetCurrentRoundLocked();
                ++roundGeneration_;
                events.push_back(eventLocked(PhysicalRoundEvent::Kind::CountBoundary, triggerSeq));
                adoptPendingPolicyLocked();
            }
        }

        recentDecisions_.push_back({measurementSession_, result.roundGeneration,
                                     triggerSeq, result});
        trimCacheLocked();
    }
    for (const auto& event : events)
        notify(event);
    return result;
}

void PhysicalRoundNormalizer::timeoutBoundary(std::uint64_t measurementSession,
                                              std::int64_t observedMonotonicNs) {
    PhysicalRoundEvent event;
    bool hasEvent = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (measurementSession_ != measurementSession)
            resetSessionLocked(measurementSession);
        if (currentPhysicalDistinctCount_ == 0)
            return;
        const auto hasLastDistinctTriggerSeq = hasLastDistinctTrigger_;
        const auto lastDistinctTriggerSeq = lastDistinctTriggerSeq_;
        latchCompletedRoundLocked();
        resetCurrentRoundLocked();
        ++roundGeneration_;
        ++timeoutBoundaryResets_;
        (void)observedMonotonicNs;
        event = eventLocked(PhysicalRoundEvent::Kind::TimeoutBoundary, 0,
                            kTimeoutBasis, 0, hasLastDistinctTriggerSeq,
                            lastDistinctTriggerSeq);
        adoptPendingPolicyLocked();
        hasEvent = true;
    }
    if (hasEvent)
        notify(event);
}

bool PhysicalRoundNormalizer::timeoutBoundaryIfIdle(std::int64_t now) {
    PhysicalRoundEvent event;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (currentPhysicalDistinctCount_ == 0 || timeoutResetNs_ <= 0 ||
            !hasLastDistinctTrigger_ || now < lastDistinctTriggerTimeNs_ ||
            now - lastDistinctTriggerTimeNs_ < timeoutResetNs_)
            return false;
        const auto idle = now - lastDistinctTriggerTimeNs_;
        const auto last = lastDistinctTriggerSeq_;
        latchCompletedRoundLocked();
        resetCurrentRoundLocked();
        ++roundGeneration_;
        ++timeoutBoundaryResets_;
        event = eventLocked(PhysicalRoundEvent::Kind::TimeoutBoundary, 0,
                            kTimeoutBasis, idle, true, last);
        adoptPendingPolicyLocked();
    }
    notify(event);
    return true;
}

void PhysicalRoundNormalizer::setTimeoutResetSec(double seconds) {
    const auto timeoutNs = timeoutToNs(seconds);
    std::lock_guard<std::mutex> lock(mutex_);
    policy_.timeoutSec = seconds;
    timeoutResetNs_ = timeoutNs;
}

double PhysicalRoundNormalizer::timeoutResetSec() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return policy_.timeoutSec;
}

void PhysicalRoundNormalizer::setConfiguredLogicalTriggersPerRound(std::uint64_t count) {
    if (count == 0)
        throw std::invalid_argument("logical round count must be positive");
    std::lock_guard<std::mutex> lock(mutex_);
    if (policy_.logicalTriggers == count)
        return;
    policy_.logicalTriggers = count;
    resetCurrentRoundLocked();
    ++roundGeneration_;
    recentDecisions_.clear();
}

void PhysicalRoundNormalizer::setStartupFilterTriggerCount(std::uint64_t count) {
    std::lock_guard<std::mutex> lock(mutex_);
    policy_.startupControls = count;
    if (!span_) {
        state_ = policy_.startupControls == 0
            ? PhysicalRoundState::CollectingScan
            : PhysicalRoundState::AwaitingControl;
    } else {
        state_ = currentStartupFilteredCount_ < policy_.startupControls
            ? PhysicalRoundState::AwaitingControl
            : PhysicalRoundState::CollectingScan;
    }
}

std::uint64_t PhysicalRoundNormalizer::startupFilterTriggerCount() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return policy_.startupControls;
}

void PhysicalRoundNormalizer::setDisableCountBoundary(bool disable) {
    std::lock_guard<std::mutex> lock(mutex_);
    policy_.disableCount = disable;
}

bool PhysicalRoundNormalizer::disableCountBoundary() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return policy_.disableCount;
}

PhysicalRoundNormalizer::Snapshot PhysicalRoundNormalizer::snapshot() const {
    std::lock_guard<std::mutex> lock(mutex_);
    Snapshot result;
    result.measurementSession = measurementSession_;
    result.roundGeneration = roundGeneration_;
    result.configuredLogicalTriggersPerRound = policy_.logicalTriggers;
    result.physicalDistinctObserved = physicalDistinctObserved_;
    result.operationalControlFiltered = operationalControlFiltered_;
    result.logicalDistinctAccepted = logicalDistinctAccepted_;
    result.countBoundaryResets = countBoundaryResets_;
    result.timeoutBoundaryResets = timeoutBoundaryResets_;
    result.currentLogicalDistinctCount = currentLogicalDistinctCount_;
    result.startupFilterTriggerCount = policy_.startupControls;
    result.disableCountBoundary = policy_.disableCount;
    result.span=span_; result.lastCompletedSpan=lastSpan_;
    result.currentPhysicalDistinctCount = currentPhysicalDistinctCount_;
    result.currentStartupFilteredCount = currentStartupFilteredCount_;
    result.lastCompletedPhysicalDistinctCount = lastCompletedPhysicalDistinctCount_;
    result.lastCompletedStartupFilteredCount = lastCompletedStartupFilteredCount_;
    result.timeoutResetSec = policy_.timeoutSec;
    result.timeoutResetNs = timeoutResetNs_;
    result.lastDistinctTriggerTimeNs = lastDistinctTriggerTimeNs_;
    result.lastDistinctTriggerSeq = lastDistinctTriggerSeq_;
    result.hasLastDistinctTrigger = hasLastDistinctTrigger_;
    result.recentDecisionCacheSize = recentDecisions_.size();
    result.recentDecisionCacheCapacity = cacheCapacity_;
    result.state = state_;
    result.firstVisibleFilterMode = policy_.startupControls > 0;
    result.policy = policy_;
    result.latestPolicyRevision = pendingPolicy_ ? pendingPolicy_->value.revision : policy_.revision;
    return result;
}

std::uint64_t PhysicalRoundNormalizer::configuredLogicalTriggersPerRound() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return policy_.logicalTriggers;
}

const char* physicalTriggerDecisionName(PhysicalTriggerDecision decision) {
    switch (decision) {
    case PhysicalTriggerDecision::OperationalStartupControl:
        return "OperationalStartupControl";
    case PhysicalTriggerDecision::LogicalScan:
        return "LogicalScan";
    }
    return "Unknown";
}

const char* physicalRoundStateName(PhysicalRoundState state) {
    switch (state) {
    case PhysicalRoundState::AwaitingControl:
        return "AwaitingControl";
    case PhysicalRoundState::CollectingScan:
        return "CollectingScan";
    }
    return "Unknown";
}

const char* physicalRoundEventName(PhysicalRoundEvent::Kind kind) {
    switch (kind) {
    case PhysicalRoundEvent::Kind::RoundStarted:
        return "physical_round_started";
    case PhysicalRoundEvent::Kind::ControlFiltered:
        return "round_control_filtered";
    case PhysicalRoundEvent::Kind::CountBoundary:
        return "count_boundary_reset";
    case PhysicalRoundEvent::Kind::TimeoutBoundary:
        return "timeout_boundary_reset";
    }
    return "unknown";
}

} // namespace paimage
