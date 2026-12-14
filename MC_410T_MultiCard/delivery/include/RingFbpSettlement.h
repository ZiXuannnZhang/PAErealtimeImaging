#pragma once
#include <algorithm>
#include <cstdint>
#include <limits>

namespace paimage {
// Relative order is testable. The laser phase itself is not.
struct RingBlockEvidence {
    int logicalBlock = -1; // absolute, never rebased after a gap
    int observed = -1, expected = -1;
    bool ordered() const noexcept {
        return logicalBlock >= 0 && observed >= 0 && observed <= 65535 && observed == expected;
    }
    bool mismatch() const noexcept { return logicalBlock >= 0 && observed != expected; }
    bool endsInput(int blocks) const noexcept {
        return blocks > 0 && ordered() && logicalBlock == blocks - 1;
    }
};

class RingTriggerOrder {
    bool anchored_ = false;
    std::uint16_t origin_ = 0;
    int actual_ = -1, expected_ = -1;
public:
    // Called after fan-in; late cards can arrive in either order. A hole
    // after normalization retains the original index and must not shift phase.
    void observe(std::uint64_t index, std::uint16_t seq) noexcept {
        if (!anchored_) {
            origin_ = std::uint16_t(seq - std::uint16_t(index));
            anchored_ = true;
        }
        const auto expected = std::uint16_t(origin_ + std::uint16_t(index));
        if (seq != expected && actual_ < 0) {
            actual_ = seq;
            expected_ = expected;
        }
    }
    RingBlockEvidence evidence(std::uint64_t last, int size) const noexcept {
        if (!anchored_ || size <= 0) return {};
        const auto block = last / std::uint64_t(size);
        if (block > std::uint64_t((std::numeric_limits<int>::max)())) return {};
        const auto seq = std::uint16_t(origin_ + std::uint16_t(last));
        if (actual_ >= 0) return {int(block), actual_, expected_};
        return {int(block), seq, seq};
    }
};

inline bool evenRingBlock(int triggers) noexcept { return triggers >= 2 && triggers % 2 == 0; }

struct FbpBatch {
    int appended[8][2]{};
    bool pending[8][2]{};
    int prefixTriggers = 0;
    bool hasOutput() const noexcept {
        for (const auto& ch : appended)
            for (int n : ch) if (n) return true;
        return false;
    }
};

struct FbpLedger {
    int applied[8][2]{};
    int pendingRows = 0, prefixTriggers = 0;
    bool orderVerified = true, orderFault = false;
    // Only after successful append(s) and snapshot. A buffered batch credits no rows.
    void commit(const FbpBatch& batch) noexcept {
        prefixTriggers = batch.prefixTriggers;
        pendingRows = 0;
        for (int c = 0; c < 8; ++c)
            for (int w = 0; w < 2; ++w) {
                applied[c][w] += batch.appended[c][w];
                pendingRows += batch.pending[c][w] ? 1 : 0;
            }
    }
    int minRows(const int* enabled) const noexcept {
        int n = (std::numeric_limits<int>::max)();
        for (int c = 0; c < 8; ++c) if (enabled[c])
            n = (std::min)(n, (std::min)(applied[c][0], applied[c][1]));
        return n == (std::numeric_limits<int>::max)() ? 0 : n;
    }
    int fullBlocks(const int* enabled, int triggers) const noexcept {
        return evenRingBlock(triggers) ? minRows(enabled) / (triggers / 2) : 0;
    }
    bool complete(const int* enabled, int rows, bool coverage) const noexcept {
        if (!coverage || !orderVerified || orderFault || prefixTriggers ||
            pendingRows || rows <= 0 || minRows(enabled) != rows) return false;
        for (int c = 0; c < 8; ++c) if (enabled[c])
            for (int n : applied[c]) if (n != rows) return false;
        return true;
    }
};

template<class Reset>
int resetFbpPair(Reset reset) {
    int failed = 0;
    for (int w = 0; w < 2; ++w) if (reset(w)) failed |= 1 << w;
    return failed;
}
} // namespace paimage
