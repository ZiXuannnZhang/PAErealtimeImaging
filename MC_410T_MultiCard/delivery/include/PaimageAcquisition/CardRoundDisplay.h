#pragma once
#include "Constants.h"
#include "RoundIdentity.h"
#include <array>

namespace paimage {
// All fields describe one physical round, captured by a single UI read.
struct CardRoundDisplaySnapshot {
    RoundIdentity round;
    std::uint64_t visible = 0, filtered = 0;
    std::array<std::uint64_t, MAX_CARDS> complete{};
};
} // namespace paimage
