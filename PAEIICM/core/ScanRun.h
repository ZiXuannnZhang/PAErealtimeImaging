#pragma once
#include "Paf8Protocol.h"
#include <atomic>
#include <memory>
#include <chrono>

namespace paf8 {
// Published once before START. Only the producer sets acknowledgement and completion.
struct ScanRun {
    Compiled plan;
    std::string port;
    uint64_t connection, operation;
    int firmware;
    int64_t sent, wallMs;
    std::atomic<int64_t> ack{0}, end{0};
    Status result;
    bool valid=false;
    std::array<bool,8> invalid{};
    static int64_t now() {
        return std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count();
    }
};
inline std::shared_ptr<ScanRun> currentScan;
}
