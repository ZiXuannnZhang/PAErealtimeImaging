#pragma once
#include "Constants.h"
#include "CardSequenceSkew.h"
#include "RoundIdentity.h"
#include <array>

namespace paimage {
// All fields describe one physical round, captured by a single UI read.
struct CardRoundDisplaySnapshot {
    RoundIdentity round;
    std::uint64_t visible = 0, filtered = 0;
    std::array<std::uint64_t, MAX_CARDS> complete{};
    SyncAdmissionState syncState=SyncAdmissionState::Synced;
    bool sequenceSkewDetected=false;
    int referenceCard=-1;
    std::array<bool,MAX_CARDS> cardObserved{};
    std::array<int16_t,MAX_CARDS> sequenceSkewOffset{};
    uint64_t suppressedSyncGroups=0, provenMismatchedGroups=0, unconfirmedDroppedGroups=0;
};
} // namespace paimage
