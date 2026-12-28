#pragma once
#include <cstdint>

// Owner-thread state only. The random mapping epoch is fixed at START,
// independent of later warm ring_reset epochs. No SHM layout changes.
struct RingFbpHandshake {
    enum class Stage { Off, Preparing, Starting, Ready };
    Stage stage=Stage::Off;
    std::uint64_t token=0, mapping=0;
    void arm(std::uint64_t id,std::uint64_t epoch) {
        token=id; mapping=epoch; stage=Stage::Preparing;
    }
    bool matches(std::uint64_t id,std::uint64_t epoch) const {
        return stage!=Stage::Off && id && epoch && token==id && mapping==epoch;
    }
    bool configure(std::uint64_t id,std::uint64_t epoch) {
        if (!matches(id,epoch) || stage!=Stage::Preparing) return false;
        stage=Stage::Starting;
        return true;
    }
    bool started(std::uint64_t id,std::uint64_t epoch) {
        if (!matches(id,epoch) || stage!=Stage::Starting) return false;
        stage=Stage::Ready;
        return true;
    }
    void clear() { *this={}; }
};
