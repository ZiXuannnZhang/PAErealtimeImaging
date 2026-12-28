#pragma once
#include "RoundIdentity.h"
#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace paimage {
// One producer writes the admission columns, one FIFO worker the I/O columns.
// A receipt is copied ONLY on that worker, after the last producer admission
// and the corresponding close barrier. No vector of trigger IDs is retained.
struct RawSaveTotals {
    std::uint64_t expected=0, admitted=0, confirmed=0, controls=0, excluded=0;
    std::uint64_t incomplete=0, sourceGap=0, truncated=0, interrupted=0;
    std::uint64_t queueFull=0, binding=0, writerRejected=0, otherRejected=0;
    std::uint64_t consumerFailed=0, discarded=0, fragments=0, unresolved=0, positionGaps=0;
    bool partial=false, variable=false, ioFault=false, orderUnknown=false;
    bool gap() const {
        return unresolved || positionGaps || incomplete || sourceGap || truncated || interrupted || queueFull ||
            binding || writerRejected || otherRejected || consumerFailed || discarded ||
            ioFault || orderUnknown || confirmed != admitted ||
            (!partial && !variable && expected && expected != admitted);
    }
    // This is NOT evidence of physical phase or unseen triggers before start.
    bool covered() const {
        return !gap() && !partial && !variable && !fragments && expected && expected == confirmed;
    }
    void add(const RawSaveTotals& o) {
        expected+=o.expected; admitted+=o.admitted; confirmed+=o.confirmed;
        controls+=o.controls; excluded+=o.excluded; incomplete+=o.incomplete;
        sourceGap+=o.sourceGap; truncated+=o.truncated; interrupted+=o.interrupted;
        queueFull+=o.queueFull; binding+=o.binding; writerRejected+=o.writerRejected;
        otherRejected+=o.otherRejected; consumerFailed+=o.consumerFailed;
        unresolved+=o.unresolved; positionGaps+=o.positionGaps; discarded+=o.discarded; fragments+=o.fragments;
        partial|=o.partial; variable|=o.variable; ioFault|=o.ioFault; orderUnknown|=o.orderUnknown;
    }
};
enum class RowKind { Other, Official, Fragment, RejectedFragment, Unresolved };
struct RawSaveReceipt {
    RoundIdentity round;
    int card=0;
    std::shared_ptr<const std::string> capture;
    RawSaveTotals totals;
    // First alert: immutable identity only, never read a live tally.
    const char* event="round";
    std::string firstFragment;
    RowKind kind=RowKind::Other;
    uint64_t eventId=0, complete=0;
    std::vector<std::string> paths;
};
using RawSaveSink = std::function<void(const RawSaveReceipt&)>;
struct RawSaveScope {
    RawSaveSink sink;
    std::atomic<bool> warned{false};
    RawSaveTotals completed;  // worker only
    RawSaveTotals empty;      // source only until final barrier
    std::shared_ptr<const std::string> capture;
    int card=0;
    std::uint64_t session=0;
    void publish(const RawSaveReceipt& r) const noexcept {
        try { if (sink) sink(r); } catch (...) {} // diagnostics cannot stop recording
    }
    void warn(RoundIdentity id, const char* reason) {
        if (!warned.exchange(true)) publish({id,card,capture,{},reason,{}});
    }
};
struct RawSaveAudit {
    std::shared_ptr<RawSaveScope> scope;
    RoundIdentity round;
    RawSaveTotals totals;
    std::string firstFragment;
    RawSaveSink report;
    bool fragment=false, unresolved=false;
    uint64_t eventId=0, complete=0;
    std::vector<std::string> paths;
    RawSaveReceipt receipt(const char* label) const {
        return {round,scope->card,scope->capture,totals,label,firstFragment,
            unresolved ? RowKind::Unresolved : !fragment ? RowKind::Official : totals.admitted ? RowKind::Fragment : RowKind::RejectedFragment,
            eventId,complete,paths};
    }
    std::int64_t nextIndex=0; // source only; sequence anomaly, never reorders data
    void warn(const char* why) const { scope->warn(round,why); }
    void settle() {
        if (totals.gap()) warn("unconfirmed");
        scope->completed.add(totals);
        // Missing in one round and an extra column elsewhere never cancel.
        scope->completed.orderUnknown |= totals.gap() &&
            (totals.admitted != totals.expected || totals.admitted != totals.confirmed);
        auto r=receipt(unresolved ? "unresolved" : fragment ? "fragment" : "round");
        if (report) report(r);
        scope->publish(r);
    }
};
using RawAuditPtr = std::shared_ptr<RawSaveAudit>;
}
