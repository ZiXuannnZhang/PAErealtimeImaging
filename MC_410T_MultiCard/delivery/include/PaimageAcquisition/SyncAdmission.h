#pragma once
#include "CardSequenceSkew.h"
#include <algorithm>
#include <tuple>

namespace paimage {
class SyncAdmission {
  public:
    struct Position {
        RoundIdentity round;
        int64_t index;
    };
    using RunIdentity = CommonRoundTracker::RunIdentity;
    struct Group {
        uint16_t seq;
        std::vector<Frame> frames;
        bool startup;
        Time ready;
        bool suspect = false;
        Time deadline = 0;
        uint64_t version = 0;
        bool planConflict = false;
        uint64_t generation=0, id=0;
        Time initialDeadline=0, publishNs=0;
        PeriodSource source=PeriodSource::Unknown;
        Time periodAtReady=0;
        std::optional<RunIdentity> run;
        const char* rejection=nullptr;
    };
    enum class Outcome { Direct, Replay, Blocked, Timeout, Capacity, Filter };
    using Settlement=std::function<void(const Group&,Outcome,bool)>;
    Settlement settled;
    using Lookup = std::function<std::optional<Position>(Frame)>;
    bool pending(RoundIdentity round,const Lookup& lookup) const;
    // Called only at suspension and when a candidate budget shrinks.
    std::function<void(const Group&)> bindDeadline;
    enum class PublishResult { Published, Filtered, Expired };
    using Publish = std::function<PublishResult(Group &)>;
    void submit(Group, CardSequenceSkewMonitor &, const Lookup &, const Publish &);
    void poll(Time, CardSequenceSkewSnapshot &, const Lookup &, bool force = false);
    size_t depth() const { return queue_.size(); }
    bool pending() const { return !queue_.empty(); }
    static constexpr size_t kMaxHeldGroups = 16;
    static constexpr Time kBootstrapBudgetNs = 250000000;

    static Time admissionBudgetNs(Time t) {
        if (t <= 0) return kBootstrapBudgetNs;
        return std::max<Time>(4 * t, std::min<Time>(8 * t, 200000000));
    }

  private:
    struct Evidence {
        std::optional<Position> pos;
        Time first = 0, span = 0;
        bool mismatch = false;
    };
    struct Link {
        Position pos;
        uint16_t seq;
    };
    static Evidence inspect(const Group &, const Lookup &, int);
    static bool follows(const Link &, const Link &);
    std::deque<Group> queue_;
    std::optional<Link> last_;
    // Only a clean publication can start a proof. Expiry moves this cursor, never last_.
    struct Proof {
        Link tail;
        std::optional<RunIdentity> run;
        uint64_t version;
        PeriodSource source;
        Time period;
        unsigned skipped;
        bool accepts(const Group &, const Evidence &, const CardSequenceSkewSnapshot &) const;
    };
    std::optional<Proof> proof_;
};
} // namespace paimage
