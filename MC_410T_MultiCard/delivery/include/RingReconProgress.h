#pragma once

#include "RingSectorGeometry.h"

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace paimage {

struct RingReconProgress {
    int accumulated = 0;
    int expected = 0;
    int triggersPerBlock = 0;
    bool coverageVerified = false;
    bool sourceEnded = false;
    int received = 0; // FBP only; 0 denotes the original progress message
    int rowsPerStream = 0;
    int pendingRows = 0;
    int prefixTriggers = 0;
    bool orderFault = false;
    bool calibrationFallback = false;
    bool inputEnded = false;
    bool relativeOnly = false, anchorMissing = false;

    bool valid() const noexcept {
        return (accumulated > 0 || (received > 0 && accumulated == 0))
            && expected > 0 && triggersPerBlock > 0 && received >= 0 && rowsPerStream >= 0
            && pendingRows >= 0 && prefixTriggers >= 0;
    }
};

enum class RingReconProgressState { Waiting, Accumulating, Draining, Complete, Incomplete, Unconfirmed };

inline RingReconProgressState ringReconProgressState(RingReconProgress p, std::uint64_t cap,
                                                      bool endedWithoutProof = false) noexcept
{
    // Timeout must not remove a contradictory cap and then promote the old count.
    if (endedWithoutProof || p.orderFault || p.anchorMissing) return RingReconProgressState::Unconfirmed;
    if (!p.valid())
        return cap ? RingReconProgressState::Draining : RingReconProgressState::Waiting;
    const bool matchingCap = cap == std::uint64_t(p.expected) * std::uint64_t(p.triggersPerBlock);
    const bool drained = !p.received || (p.inputEnded && p.received == p.expected &&
        !p.prefixTriggers && !p.pendingRows &&
        std::int64_t(p.rowsPerStream) * 2 == std::int64_t(p.expected) * p.triggersPerBlock);
    if (p.accumulated == p.expected && drained && p.coverageVerified && (!cap || matchingCap))
        return RingReconProgressState::Complete;
    if (p.sourceEnded || p.inputEnded)
        return p.sourceEnded && p.accumulated < p.expected && !p.prefixTriggers && !p.pendingRows ? RingReconProgressState::Incomplete
                                          : RingReconProgressState::Unconfirmed;
    return cap ? RingReconProgressState::Draining : RingReconProgressState::Accumulating;
}

// The transport sequence can be rebased and the assembler can compact its
// sequence after a gap. Validate each row against the absolute position and
// channel in the physical software geometry instead of trusting seq alone.
inline bool matchesRingBlockGeometry(const float* angles, const unsigned char* channels, int rows,
                                     const int* enabled, int enabledCount, int triggersPerBlock,
                                     int perWavelength, bool oddIsWl1, int direction,
                                     double sectorStart, std::uint64_t block) noexcept
{
    if (!angles || !channels || !enabled || enabledCount <= 0 || enabledCount > 8 ||
        triggersPerBlock <= 0 || perWavelength <= 0 ||
        std::int64_t(enabledCount) * triggersPerBlock != rows ||
        (direction != 0 && direction != 1)) return false;
    const auto span = std::uint64_t(perWavelength) * 2;
    if (span % std::uint64_t(triggersPerBlock) != 0 ||
        block >= span / std::uint64_t(triggersPerBlock)) return false;
    int ranks[8] = {};
    int count = 0;
    for (int channel = 0; channel < 8; ++channel)
        if (enabled[channel]) ranks[count++] = channel;
    if (count != enabledCount) return false;
    const double width = 360.0 / enabledCount;
    const double step = width / perWavelength;
    // If float rows cannot reliably distinguish neighbouring positions,
    // report uncertainty rather than declaring full coverage.
    if (!std::isfinite(sectorStart) || step < 0.00025) return false;
    const double tolerance = std::min(0.001, step / 4);
    for (int row = 0; row < rows; ++row) {
        const auto g = block * std::uint64_t(triggersPerBlock) + row / enabledCount;
        const auto rank = row % enabledCount;
        const bool wl1 = (g % 2 == 0) == oddIsWl1;
        const auto k = g / 2 + (wl1 ? 0 : 1);
        const double expected = ring_sector::scanStartDeg(sectorStart, width, rank, direction)
                                + ring_sector::directionSign(direction) * double(k) * step;
        if (channels[row] != ranks[rank] || !std::isfinite(angles[row]) ||
            std::abs(double(angles[row]) - expected) > tolerance) return false;
    }
    return true;
}
} // namespace paimage
