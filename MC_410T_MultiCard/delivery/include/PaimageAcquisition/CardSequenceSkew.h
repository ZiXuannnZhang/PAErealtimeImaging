#pragma once
#include "Constants.h"
#include "RoundIdentity.h"
#include "SourceCore.h"
#include "TriggerSeqMath.h"
#include <map>
#include <optional>
#include <string>
#include <tuple>

namespace paimage {
enum class CrossCardGuardMode : std::uint8_t {
    Disabled = 0, // 单卡或历史直调 HostOutput 适配器单测
    Enabled = 1   // 生产多卡模式（Backend 在 cards >= 2 时强制启用）
};

enum class PeriodSource : std::uint8_t {
    Unknown = 0,
    ControlPlan = 1, // 来自可关联且已确认的 paf8::ScanRun.plan.pulses[7].period
    ExternalInferred = 2
};

enum class SyncAdmissionState : std::uint8_t { Synced = 0, Probing = 1, Unconfirmed = 2, ConfirmedSkew = 3 };

struct CardSequenceSkewSnapshot {
    SyncAdmissionState state = SyncAdmissionState::Synced;
    bool detected = false; // 会话级已确认持续失步闩锁
    std::uint64_t measurementSession = 0;
    std::uint64_t detectedRoundGeneration = 0;
    std::uint64_t cohortsEvaluated = 0;
    int cardCount = 0;
    int referenceCard = -1; // -1 表示尚无有效参考卡
    std::array<bool, MAX_CARDS> cardObserved{};
    std::array<std::int16_t, MAX_CARDS> offsetFromReference{}; // 仅 cardObserved[c]==true 时有效
    std::array<std::uint16_t, MAX_CARDS> sampleTriggerSeq{};
    PeriodSource periodSource = PeriodSource::Unknown;
    Time trustedPeriodNs = 0;
    Time tentativePeriodNs = 0;
    uint64_t periodVersion = 0;
    bool rechecking = false;
    Time firstSuspicionNs = 0;
    Time detectedAtNs = 0;
    // 分层计数（每轮另存按圈增量供 ScanReport 结算）
    std::uint64_t sourceCandidates = 0;
    std::uint64_t directPassedGroups = 0;
    std::uint64_t replayedGroups = 0;
    std::uint64_t blockedConfirmedSkewGroups = 0;
    std::uint64_t provenMismatchedGroups = 0;
    std::uint64_t droppedUnconfirmedTimeoutGroups = 0;
    std::uint64_t filteredOtherGroups = 0;
    std::uint64_t peakHeldGroups = 0;
    Time maxReplayDelayNs = 0;         // pushSyncTime - readyNs
    Time maxFirstToPublishDelayNs = 0; // pushSyncTime - min(member.firstNs)
    uint64_t syncEvictedFrames = 0;
    bool savingActive = false, writerFault = false;
    std::uint64_t unresolvedFrames = 0;
    std::uint64_t diagnosticFrames = 0;
    bool originUnknown = false;
};

struct CardPositionGap {
    int card = -1;
    RoundIdentity round;
    std::uint64_t positionBegin = 0; // 闭区间起点
    std::uint64_t positionEnd = 0;   // 闭区间终点（单缺口时 == positionBegin）
    std::uint16_t prevTriggerSeq = 0;
    std::uint16_t nextTriggerSeq = 0;
    bool hasPrevSeq = false;
    bool hasNextSeq = false;
    std::string
        evidence; // "wire_seq_jump" | "hardware_missed_edge" | "missing_round_head" | "missing_round_tail"
};

class CardSequenceSkewMonitor {
  public:
    CardSequenceSkewSnapshot status;
    void begin(int cards, uint64_t session);
    void observe(const CardFrame &, Time planPeriod, Time now, uint64_t generation);
    void flush(Time now, bool force = false);
    void onTimeoutBoundary();
    int candidateStreak() const { return streak_; }
    Time window() const;

  private:
    struct Bucket {
        Time ref = 0, latest = 0;
        uint64_t generation = 0;
        std::map<int, uint16_t> seq;
    };
    struct Clock {
        std::optional<uint16_t> last;
        Time first = 0;
        std::deque<Time> steps;
        Time step = 0;
        uint64_t seenGen = 0;
    };
    uint64_t obsGen_ = 0, recheckGen_ = 0;
    std::vector<Clock> clocks_;
    std::list<Bucket> buckets_;
    Bucket candidate_;
    int streak_ = 0;
    Time rejectedPlan_ = 0;
    void finish(Time);
    void estimate(Clock &, uint16_t, Time, Time);
};

// Absolute positions span Count boundaries. Only idle boundaries reset the origin.
class CommonRoundTracker {
  public:
    struct RunIdentity {
        uint64_t connection, operation;
        uint32_t runId;
        Time sent, period;
        bool operator==(const RunIdentity& other) const {
            return std::tie(connection,operation,runId,sent,period)==
                   std::tie(other.connection,other.operation,other.runId,other.sent,other.period);
        }
    };
    struct Timing {
        Time period=0;
        std::optional<RunIdentity> run;
    };
    // Bound at ingress. Neither a subsequent period review nor a new START
    // may change the evidence used for an already occupied position.
    std::function<Timing(const Frame&)> timing;
    struct Result {
        Frame frame;
        int64_t position;
        bool first;
        int64_t gapBegin;
        const char *evidence;
        bool vacant=false;
        bool discontinuity=false;
    };
    using Commit = std::function<void(const Result &)>;
    explicit CommonRoundTracker(int cards = 0) : lanes_(cards) {}
    void add(Frame, Time period, Time now, const Commit &, Time boundDeadline=0);
    void flush(Time now, Time period, bool force, const Commit &);
    bool pending() const;
    void bindCandidate(const std::vector<Frame> &frames, Time deadline);

  private:
    struct Lane {
        int64_t pos = -1;
        uint16_t seq = 0;
        Time first=0;
        std::deque<Frame> held;
        std::map<const CardFrame *, Time> deadlines;
        std::map<const CardFrame *, Time> rawDeadlines;
    };
    std::vector<Lane> lanes_;
    struct Slot {
        Time first;
        size_t members;
        Timing source{};
        unsigned mask=0;
        std::array<uint16_t,MAX_CARDS> seq{};
        std::array<Time,MAX_CARDS> times{};
    };
    std::map<int64_t, Slot> slots_;
    std::vector<Frame> head_;
    void commit(Frame, int64_t, const Commit &);
    enum class CollectiveOutcome { None, Gap, Reset };
    CollectiveOutcome collective(Time,Time,const Commit &);
    void recoverPair(Time,Time,const Commit &);
    void resolve(Lane &, Time, Time, bool, const Commit &);
};
} // namespace paimage
