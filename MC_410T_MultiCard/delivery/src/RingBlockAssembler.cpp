#include "RingBlockAssembler.h"
#include "RingSectorGeometry.h"

#include <algorithm>
#include <cstring>
#include <iterator>

namespace {
constexpr std::size_t kMaxPendingTriggers = 32;

bool hasResidual(std::size_t pendingCount, int blockTriggers)
{
    return pendingCount != 0 || blockTriggers != 0;
}
}

void RingBlockAssembler::configure(const int enabledChannels[8],
                                   int perChannelBlock, int sampDepth,
                                   double sectorStartDeg, double sectorWidthDeg,
                                   double stepDeg, int perChannelFrame,
                                   int triggerWlOdd, double timeoutResetSec,
                                   int sectorCcw, int skipTriggers)
{
    m_skipTriggers = static_cast<std::uint64_t>(std::max(0, skipTriggers));
    m_channelCount = 0;
    m_allMask = 0;
    m_cardMask = 0;
    for (int c = 0; c < 8; ++c) {
        m_enabled[c] = enabledChannels[c] ? 1 : 0;
        m_physOfSel[c] = -1;
        if (m_enabled[c]) {
            m_physOfSel[m_channelCount] = c;
            m_allMask |= (1u << c);
            m_cardMask |= (1u << (c / 2));
            ++m_channelCount;
        }
    }
    m_perChannelBlock = perChannelBlock;
    m_sampDepth = sampDepth;
    m_sectorStartDeg = sectorStartDeg;
    m_sectorWidthDeg = sectorWidthDeg;
    m_stepDeg = stepDeg;
    m_perChannelFrame = perChannelFrame;
    m_triggerWlOdd = triggerWlOdd;
    m_timeoutResetSec = timeoutResetSec;
    m_sectorCcw = sectorCcw ? 1 : 0;
    m_lastTriggerUs.store(0, std::memory_order_relaxed);
    m_configured = m_channelCount > 0 && perChannelBlock > 0 && sampDepth > 0;
    reset();
}

void RingBlockAssembler::reset()
{
    m_pending.clear();
    m_orderedPending.clear();
    m_triggerOrder = {};
    m_blockEvidence = {};
    m_nextLogicalTrigger = m_highLogicalTrigger = 0;
    m_blockSeq = 0;
    m_blockTriggers.store(0, std::memory_order_relaxed);
    m_globalTrigger = 0;
    m_nextPendingOrder = 0;
    m_lastTriggerUs.store(0, std::memory_order_relaxed);
    m_activeRound.reset();
    m_minimumRound.reset();
    m_requireNewIdentityAfterTimeout = false;
    m_blockRound.reset();
    m_lastReportedStaleRound.reset();
    m_cleanTransitions = 0;
    m_residualTransitions = 0;
    m_residualPendingTriggers = 0;
    m_residualBlockTriggers = 0;
    m_staleRoundDrops = 0;
    m_generationGapTransitions = 0;
    m_invalidIdentityDrops = 0;
    m_blockIdentityViolations = 0;
    m_pendingEvictions = 0;
    m_incompleteBlocks = 0;
    m_skippedOverlapCardGroups = 0;
    if (m_configured) {
        const size_t alines = static_cast<size_t>(m_channelCount) * m_perChannelBlock;
        m_raw.assign(alines * static_cast<size_t>(m_sampDepth), 0.0f);
        m_angles.assign(alines, 0.0f);
        m_channels.assign(alines, 0);
    } else {
        m_raw.clear();
        m_angles.clear();
        m_channels.clear();
    }
}

void RingBlockAssembler::beginMeasurementSession(std::uint64_t measurementSession)
{
    reset();
    if (measurementSession != 0)
        m_minimumRound = paimage::RoundIdentity{measurementSession, 0};
}

bool RingBlockAssembler::completeLogicalRound()
{
    if (!m_configured || !m_pending.empty() || !m_orderedPending.empty() ||
        m_blockTriggers.load(std::memory_order_relaxed) != 0)
        return false;

    // Compatibility seam only. Production phase changes are driven by the
    // next identity-bearing data input, not by a CountBoundary observer.
    m_globalTrigger = 0;
    m_nextPendingOrder = 0;
    m_blockRound.reset();
    return true;
}

void RingBlockAssembler::resetAfterPhysicalTimeout()
{
    resetRoundState(true);
    if (m_timeoutCallback)
        m_timeoutCallback();
}

void RingBlockAssembler::resetRoundState(bool requireNewIdentity)
{
    resetPhaseAndResidual(true);
    // Preserve the existing timeout contract: the service-side ring reset
    // starts a new block sequence epoch.  This sequence is diagnostic only;
    // RoundIdentity remains the sole physical-round ownership key.
    m_blockSeq = 0;
    m_lastTriggerUs.store(0, std::memory_order_relaxed);
    if (requireNewIdentity && m_activeRound.has_value()) {
        // Keep the old active identity as a floor. The next physical round
        // must arrive with a strictly newer identity; late old data cannot
        // silently become the first line of a post-timeout round.
        m_requireNewIdentityAfterTimeout = true;
    } else {
        m_activeRound.reset();
        m_requireNewIdentityAfterTimeout = false;
    }
}

void RingBlockAssembler::resetPhaseAndResidual(bool countResidual)
{
    const std::size_t pendingCount = m_pending.size() + m_orderedPending.size();
    const int blockTriggers = m_blockTriggers.load(std::memory_order_relaxed);
    if (countResidual && hasResidual(pendingCount, blockTriggers)) {
        ++m_residualTransitions;
        m_residualPendingTriggers += pendingCount;
        m_residualBlockTriggers += static_cast<std::uint64_t>(blockTriggers);
    }
    m_pending.clear();
    m_orderedPending.clear();
    m_triggerOrder = {};
    m_nextLogicalTrigger = m_highLogicalTrigger = 0;
    m_blockTriggers.store(0, std::memory_order_relaxed);
    m_globalTrigger = 0;
    m_nextPendingOrder = 0;
    m_blockRound.reset();
}

void RingBlockAssembler::notifyRoundTransition(const RoundTransition &event) const
{
    if (m_roundTransitionCallback)
        m_roundTransitionCallback(event);
}

bool RingBlockAssembler::acceptRound(const paimage::RoundIdentity &round)
{
    if (!round.valid()) {
        ++m_invalidIdentityDrops;
        RoundTransition event;
        event.kind = RoundTransition::Kind::InvalidIdentity;
        event.incomingRound = round;
        notifyRoundTransition(event);
        return false;
    }

    if (m_minimumRound.has_value() && round < *m_minimumRound) {
        ++m_staleRoundDrops;
        if (!m_lastReportedStaleRound.has_value() ||
            *m_lastReportedStaleRound != round) {
            m_lastReportedStaleRound = round;
            RoundTransition event;
            event.kind = RoundTransition::Kind::StaleDrop;
            event.oldRound = m_minimumRound.value();
            event.incomingRound = round;
            notifyRoundTransition(event);
        }
        return false;
    }

    if (!m_activeRound.has_value()) {
        m_activeRound = round;
        m_requireNewIdentityAfterTimeout = false;
        RoundTransition event;
        event.kind = RoundTransition::Kind::FirstRound;
        event.incomingRound = round;
        notifyRoundTransition(event);
        return true;
    }

    const paimage::RoundIdentity active = *m_activeRound;
    if (m_requireNewIdentityAfterTimeout &&
        (round < active || round == active)) {
        ++m_staleRoundDrops;
        if (!m_lastReportedStaleRound.has_value() ||
            *m_lastReportedStaleRound != round) {
            m_lastReportedStaleRound = round;
            RoundTransition event;
            event.kind = RoundTransition::Kind::StaleDrop;
            event.oldRound = active;
            event.incomingRound = round;
            event.pendingCount = m_pending.size() + m_orderedPending.size();
            event.blockTriggers = m_blockTriggers.load(std::memory_order_relaxed);
            notifyRoundTransition(event);
        }
        return false;
    }

    if (round == active)
        return true;

    if (round < active) {
        ++m_staleRoundDrops;
        if (!m_lastReportedStaleRound.has_value() ||
            *m_lastReportedStaleRound != round) {
            m_lastReportedStaleRound = round;
            RoundTransition event;
            event.kind = RoundTransition::Kind::StaleDrop;
            event.oldRound = active;
            event.incomingRound = round;
            event.pendingCount = m_pending.size() + m_orderedPending.size();
            event.blockTriggers = m_blockTriggers.load(std::memory_order_relaxed);
            notifyRoundTransition(event);
        }
        return false;
    }

    const std::size_t pendingCount = m_pending.size() + m_orderedPending.size();
    const int blockTriggers = m_blockTriggers.load(std::memory_order_relaxed);
    const bool residual = hasResidual(pendingCount, blockTriggers);
    const bool generationGap = active.measurementSession == round.measurementSession &&
        round.roundGeneration > active.roundGeneration &&
        round.roundGeneration - active.roundGeneration > 1;

    if (generationGap)
        ++m_generationGapTransitions;

    RoundTransition event;
    event.kind = generationGap ? RoundTransition::Kind::GenerationGap
                               : (residual ? RoundTransition::Kind::ResidualDiscard
                                           : RoundTransition::Kind::Clean);
    event.oldRound = active;
    event.incomingRound = round;
    event.pendingCount = pendingCount;
    event.blockTriggers = blockTriggers;
    event.discardedPendingTriggers = residual ? pendingCount : 0;
    event.discardedBlockTriggers = residual
        ? static_cast<std::uint64_t>(blockTriggers) : 0;

    // Data-plane hard barrier: clear the old phase before accepting the first
    // line of the incoming identity. OLD residual can never be completed by
    // NEW data.
    resetPhaseAndResidual(false);
    if (residual) {
        ++m_residualTransitions;
        m_residualPendingTriggers += pendingCount;
        m_residualBlockTriggers += static_cast<std::uint64_t>(blockTriggers);
    } else {
        ++m_cleanTransitions;
    }
    m_activeRound = round;
    m_requireNewIdentityAfterTimeout = false;
    notifyRoundTransition(event);
    return true;
}

bool RingBlockAssembler::pushCardGroup(const TriggerGroupConstPtr &group, int sectorCcw)
{
    if (!m_configured || !group || group->logicalTriggerIndex < 0 ||
        group->cardId < 0 || group->cardId >= 4)
        return false;
    const auto card = static_cast<unsigned>(group->cardId);
    const auto bit = 1u << card;
    const auto round = group->physicalRoundIdentity();
    const bool sameRound = m_activeRound && *m_activeRound == round;
    if (!(m_cardMask & bit) || !acceptRound(round))
        return false;
    if (!sameRound) m_sectorCcw = sectorCcw;
    else if (m_sectorCcw != sectorCcw) return false;
    const auto rawIndex = static_cast<std::uint64_t>(group->logicalTriggerIndex);
    if (rawIndex < m_skipTriggers) {
        m_lastTriggerUs.store(std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count(), std::memory_order_relaxed);
        ++m_skippedOverlapCardGroups;
        if (group->isFinalLogicalTrigger)
            resetPhaseAndResidual(true);
        return true;
    }
    const auto index = rawIndex - m_skipTriggers;
    if (index < m_nextLogicalTrigger)
        return false; // Duplicate or arrived after the reorder window closed.
    auto &pending = m_orderedPending[index];
    if (pending.mask & bit)
        return false;
    pending.cards[card] = group;
    pending.mask |= bit;
    pending.sourceRoundComplete |= group->isFinalLogicalTrigger;
    m_highLogicalTrigger = std::max(m_highLogicalTrigger, index);
    m_lastTriggerUs.store(std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count(), std::memory_order_relaxed);
    drainOrderedTriggers();
    return true;
}

void RingBlockAssembler::drainOrderedTriggers()
{
    const auto blockSize = static_cast<std::uint64_t>(m_perChannelBlock);
    // Don't hold several otherwise ready blocks behind one missing trigger.
    const auto window = std::min<std::uint64_t>(kMaxPendingTriggers, blockSize);
    for (;;) {
        auto it = m_orderedPending.find(m_nextLogicalTrigger);
        if (it != m_orderedPending.end() && it->second.mask == m_cardMask) {
            auto trigger = std::move(it->second);
            m_orderedPending.erase(it);
            Lines lines{};
            for (int s = 0; s < m_channelCount; ++s) {
                const int ch = m_physOfSel[s];
                const auto &card = *trigger.cards[ch / 2];
                const auto &data = ch % 2 ? card.freqB : card.freqA;
                lines[ch] = {data.data(), data.size()};
            }
            const auto reconIndex = m_nextLogicalTrigger++;
            const auto rawIndex = reconIndex + m_skipTriggers;
            for (const auto& card : trigger.cards)
                if (card) m_triggerOrder.observe(rawIndex, card->triggerSeq, card->cardId,
                                                 card->ringSequenceOrigin,
                                                 card->ringControlFault.observed,
                                                 card->ringControlFault.expected);
            m_blockEvidence = m_triggerOrder.evidence(reconIndex, rawIndex, m_perChannelBlock);
            appendCompletedTrigger(*m_activeRound, lines, reconIndex, trigger.sourceRoundComplete);
            if (trigger.sourceRoundComplete)
                return;
            continue;
        }
        if (m_highLogicalTrigger - std::min(m_highLogicalTrigger, m_nextLogicalTrigger)
            < window)
            return;

        // A hole older than the window invalidates its configured block.
        // Never compact across a hole: the service demuxes the two
        // wavelengths by row parity and angles must stay at physical indices.
        auto next = (m_nextLogicalTrigger / blockSize + 1) * blockSize;
        auto end = m_orderedPending.lower_bound(next);
        m_pendingEvictions += static_cast<std::uint64_t>(std::distance(m_orderedPending.begin(), end));
        m_orderedPending.erase(m_orderedPending.begin(), end);
        // Skip wholly absent blocks in one step, but keep the trailing window
        // open for late arrivals.
        const auto expired = m_highLogicalTrigger - window;
        const auto earliest = m_orderedPending.empty()
            ? expired : std::min(expired, m_orderedPending.begin()->first);
        next = std::max(next, (earliest / blockSize) * blockSize);
        m_incompleteBlocks += (next / blockSize) - (m_nextLogicalTrigger / blockSize);
        m_nextLogicalTrigger = next;
        m_blockTriggers.store(0, std::memory_order_relaxed);
        m_blockRound.reset();
    }
}

void RingBlockAssembler::pushChannelLine(int channelId, uint16_t triggerSeq,
                                         const paimage::RoundIdentity &round,
                                         const float *line, int length, bool sourceRoundComplete)
{
    if (!m_configured || channelId < 0 || channelId >= 8 ||
        !m_enabled[channelId] || !line || length <= 0)
        return;

    // Standalone timer ownership is separate from the production normalizer.
    // It has no next identity to compare, so it starts a fresh phase directly.
    const int64_t nowUs = std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
    const int64_t lastUs = m_lastTriggerUs.load(std::memory_order_relaxed);
    if (!m_timeoutManagedExternally && m_timeoutResetSec > 0.0 && lastUs > 0) {
        const double dt = static_cast<double>(nowUs - lastUs) / 1e6;
        if (dt > m_timeoutResetSec) {
            resetRoundState(false);
            if (m_timeoutCallback)
                m_timeoutCallback();
        }
    }
    if (!acceptRound(round))
        return;
    m_lastTriggerUs.store(nowUs, std::memory_order_relaxed);

    auto it = m_pending.find(triggerSeq);
    if (it == m_pending.end()) {
        PendingTrigger pending;
        pending.round = round;
        pending.firstSeenOrder = m_nextPendingOrder++;
        it = m_pending.emplace(triggerSeq, std::move(pending)).first;
    }

    PendingTrigger &pt = it->second;
    pt.sourceRoundComplete = pt.sourceRoundComplete || sourceRoundComplete;
    if (pt.round != round) {
        ++m_blockIdentityViolations;
        resetPhaseAndResidual(false);
        return;
    }
    if ((pt.mask & (1u << channelId)) == 0) {
        const int copyCount = std::min(length, m_sampDepth);
        std::vector<float> &saved = pt.lines[channelId];
        saved.assign(static_cast<size_t>(m_sampDepth), 0.0f);
        std::copy_n(line, copyCount, saved.begin());
        pt.mask |= (1u << channelId);
    }

    // 防止个别通道丢触发导致永久等待：最多缓冲 32 个未完成触发。
    while (m_pending.size() > kMaxPendingTriggers) {
        auto oldest = m_pending.begin();
        for (auto candidate = std::next(m_pending.begin());
             candidate != m_pending.end(); ++candidate) {
            if (candidate->second.firstSeenOrder < oldest->second.firstSeenOrder)
                oldest = candidate;
        }
        m_pending.erase(oldest);
        ++m_pendingEvictions;
    }

    // Eviction may have removed the current trigger. Re-find it instead of
    // using a reference that could have been invalidated by erase above.
    it = m_pending.find(triggerSeq);
    if (it != m_pending.end() && it->second.mask == m_allMask) {
        PendingTrigger done = std::move(it->second);
        m_pending.erase(it);
        Lines lines{};
        for (int c = 0; c < 8; ++c)
            lines[c] = {done.lines[c].data(), done.lines[c].size()};
        m_blockEvidence = {}; // Unnormalized fixture: no absolute order proof.
        const auto g = m_globalTrigger++;
        if (g < m_skipTriggers) {
            if (done.sourceRoundComplete)
                resetPhaseAndResidual(true);
            return;
        }
        appendCompletedTrigger(done.round, lines, g - m_skipTriggers, done.sourceRoundComplete);
    }
}

void RingBlockAssembler::pushChannelLine(int channelId, uint16_t triggerSeq,
                                         const float *line, int length)
{
    // Historical standalone fixture seam. It still supplies an explicit
    // identity; production Ring feeding uses the identity-bearing overload.
    pushChannelLine(channelId, triggerSeq,
                    paimage::RoundIdentity{1, 0}, line, length);
}

void RingBlockAssembler::appendCompletedTrigger(const paimage::RoundIdentity &round,
                                                 const Lines &lines, std::uint64_t g,
                                                 bool sourceRoundComplete)
{
    if (!m_activeRound.has_value() || round != *m_activeRound) {
        ++m_blockIdentityViolations;
        resetPhaseAndResidual(false);
        return;
    }
    if (!m_blockRound.has_value())
        m_blockRound = round;
    if (*m_blockRound != round) {
        ++m_blockIdentityViolations;
        resetPhaseAndResidual(false);
        return;
    }

    const bool isWl1 = (m_triggerWlOdd ? (g % 2 == 0) : (g % 2 == 1));
    const int kRaw = static_cast<int>(g / 2);
    const int k = (m_perChannelFrame > 0) ? (kRaw % m_perChannelFrame) : kRaw;
    const int kNext = (m_perChannelFrame > 0 && kRaw >= m_perChannelFrame)
                      ? ((kRaw + 1) % m_perChannelFrame) : (kRaw + 1);
    const int base = m_blockTriggers.load(std::memory_order_relaxed) * m_channelCount;
    if (base == 0) {
        // A callback may take ownership. Reuse the arrays otherwise: every
        // row, including the short-line padding, is overwritten before publish.
        const auto alines = static_cast<std::size_t>(m_channelCount) * m_perChannelBlock;
        m_raw.resize(alines * m_sampDepth);
        m_angles.resize(alines);
        m_channels.resize(alines);
    }

    for (int s = 0; s < m_channelCount; ++s) {
        const int ch = m_physOfSel[s];
        auto *dest = m_raw.data() + (static_cast<size_t>(base) + s) * m_sampDepth;
        const auto count = std::min(lines[ch].second, static_cast<std::size_t>(m_sampDepth));
        if (count) std::copy_n(lines[ch].first, count, dest);
        std::fill(dest + count, dest + m_sampDepth, 0.0f);
        const double angle = ring_sector::scanStartDeg(m_sectorStartDeg, m_sectorWidthDeg, s, m_sectorCcw)
                           + ring_sector::directionSign(m_sectorCcw) * (isWl1 ? k : kNext) * m_stepDeg;
        m_angles[base + s] = static_cast<float>(angle);
        m_channels[base + s] = static_cast<uint8_t>(ch);
    }
    m_blockTriggers.fetch_add(1, std::memory_order_relaxed);
    if (m_progressCallback) m_progressCallback();

    if (m_blockTriggers.load(std::memory_order_relaxed) == m_perChannelBlock) {
        const paimage::RoundIdentity blockRound = *m_blockRound;
        const int seq = m_blockSeq++;
        m_blockTriggers.store(0, std::memory_order_relaxed);
        m_blockRound.reset();
        if (sourceRoundComplete) {
            resetPhaseAndResidual(true);
            m_requireNewIdentityAfterTimeout = true;
        }
        if (m_callback)
            m_callback(std::move(m_raw), std::move(m_angles),
                       std::move(m_channels), seq, blockRound, sourceRoundComplete);
        return;
    }
    if (sourceRoundComplete) {
        // A final trigger in a partial block cannot produce a complete image.
        // Close this identity so late channels cannot complete the residual.
        resetPhaseAndResidual(true);
        m_requireNewIdentityAfterTimeout = true;
    }
}

RingBlockAssembler::Snapshot RingBlockAssembler::snapshot() const
{
    Snapshot result;
    result.hasActiveRound = m_activeRound.has_value();
    if (result.hasActiveRound) result.activeRound = *m_activeRound;
    result.hasMinimumRound = m_minimumRound.has_value();
    if (result.hasMinimumRound) result.minimumRound = *m_minimumRound;
    result.pendingCount = m_pending.size() + m_orderedPending.size();
    result.blockTriggers = m_blockTriggers.load(std::memory_order_relaxed);
    result.cleanTransitions = m_cleanTransitions;
    result.residualTransitions = m_residualTransitions;
    result.residualPendingTriggers = m_residualPendingTriggers;
    result.residualBlockTriggers = m_residualBlockTriggers;
    result.staleRoundDrops = m_staleRoundDrops;
    result.generationGapTransitions = m_generationGapTransitions;
    result.invalidIdentityDrops = m_invalidIdentityDrops;
    result.blockIdentityViolations = m_blockIdentityViolations;
    result.pendingEvictions = m_pendingEvictions;
    result.incompleteBlocks = m_incompleteBlocks;
    result.skippedOverlapCardGroups = m_skippedOverlapCardGroups;
    return result;
}
