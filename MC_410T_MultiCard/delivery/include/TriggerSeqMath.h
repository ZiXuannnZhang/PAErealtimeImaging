#pragma once

#include <cstdint>

namespace paimage {

// MC410T hardware triggerSeq wire contract: 15-bit wrapping counter [0, 32767].
// Note: packetSeq remains 16-bit [0, 65535] and must NOT use these helpers.
inline constexpr std::uint16_t kTriggerSeqBits    = 15u;
inline constexpr std::uint16_t kTriggerSeqModulus = 32768u;
inline constexpr std::uint16_t kTriggerSeqMask    = 0x7FFFu;
inline constexpr std::uint16_t kTriggerSeqHalf    = 16384u;

constexpr bool isValidTriggerSeq(int value) noexcept {
    return value >= 0 && value <= static_cast<int>(kTriggerSeqMask);
}

constexpr std::uint16_t maskTriggerSeq(std::uint64_t value) noexcept {
    return static_cast<std::uint16_t>(value & kTriggerSeqMask);
}

constexpr std::uint16_t addTriggerSeq(std::uint16_t base, std::uint64_t delta) noexcept {
    return static_cast<std::uint16_t>(
        (static_cast<std::uint64_t>(base) + (delta & kTriggerSeqMask)) & kTriggerSeqMask);
}

constexpr std::uint16_t subTriggerSeq(std::uint16_t base, std::uint64_t delta) noexcept {
    return static_cast<std::uint16_t>(
        (static_cast<std::uint64_t>(base) + kTriggerSeqModulus - (delta & kTriggerSeqMask))
        & kTriggerSeqMask);
}

// Signed 15-bit wrap-aware difference in [-16384, +16383]:
//   diffTriggerSeq(0, 32767) == +1   (normal rollover)
//   diffTriggerSeq(2, 32767) == +3   (2 missing triggers across rollover)
//   diffTriggerSeq(32767, 0) == -1   (late packet from prior trigger)
constexpr std::int16_t diffTriggerSeq(std::uint16_t current, std::uint16_t anchor) noexcept {
    const std::uint16_t diff =
        static_cast<std::uint16_t>((current - anchor) & kTriggerSeqMask);
    return (diff & kTriggerSeqHalf)
        ? static_cast<std::int16_t>(diff | 0x8000u)
        : static_cast<std::int16_t>(diff);
}

} // namespace paimage
