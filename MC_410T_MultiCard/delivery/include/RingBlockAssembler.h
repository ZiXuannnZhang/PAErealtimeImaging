#pragma once

#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <utility>
#include <vector>
#include "RoundIdentity.h"
#include "RingFbpSettlement.h"
#include "DataTypes.h"

// =====================================================================
// RingBlockAssembler — 环形扫描真实采集组包器（阶段 B）
//
// 输入：每个物理通道（0..7）按触发到达的一根 A-line
//       （float32，sampDepth 点，频率数据，与线性实例 DataProcessor 输出一致）。
// 输出：当所有启用通道的同一个 triggerSeq 均到达后，把各通道 A-line 按
//       trigger-major 顺序组装进块缓冲；每通道累计 perChannelBlock 根后
//       通过回调提交一个环形块（raw + 每根角度 + 通道号 + 块序号）。
//
// 角度约定（与 MATLAB 参考/ImagingSvc 一致）：
//   - 通道 s（物理通道升序，跳过禁用通道）起点 = sectorStartDeg + d*s*sectorWidthDeg；
//   - 全局触发 g（0 起）：g 偶 = wl1，g 奇 = wl2（triggerWlOdd=1）；
//   - wl1 行 k=g/2 的角度 = 通道起点 + d*k*stepDeg；wl2 原始行 k=g/2 的角度 =
//     通道起点 + d*(k+1)*stepDeg（跨块对齐后与 wl1 同角）；
//   - 连续多圈采集时角度按每圈 K 回绕（首圈与单圈参考一致）；
//   - sectorCcw=1 时 d=+1，屏幕上顺时针；=0 时 d=−1，屏幕上逆时针。
// =====================================================================
class RingBlockAssembler
{
public:
    // Snapshot from the block currently being published, before the next input.
    paimage::RingBlockEvidence blockEvidence() const noexcept { return m_blockEvidence; }

    struct RoundTransition {
        enum class Kind : std::uint8_t {
            FirstRound,
            Clean,
            ResidualDiscard,
            StaleDrop,
            GenerationGap,
            InvalidIdentity
        };

        Kind kind = Kind::InvalidIdentity;
        paimage::RoundIdentity oldRound;
        paimage::RoundIdentity incomingRound;
        std::size_t pendingCount = 0;
        int blockTriggers = 0;
        std::uint64_t discardedPendingTriggers = 0;
        std::uint64_t discardedBlockTriggers = 0;
    };

    struct Snapshot {
        bool hasActiveRound = false;
        paimage::RoundIdentity activeRound;
        bool hasMinimumRound = false;
        paimage::RoundIdentity minimumRound;
        std::size_t pendingCount = 0;
        int blockTriggers = 0;
        std::uint64_t cleanTransitions = 0;
        std::uint64_t residualTransitions = 0;
        std::uint64_t residualPendingTriggers = 0;
        std::uint64_t residualBlockTriggers = 0;
        std::uint64_t staleRoundDrops = 0;
        std::uint64_t generationGapTransitions = 0;
        std::uint64_t invalidIdentityDrops = 0;
        std::uint64_t blockIdentityViolations = 0;
        std::uint64_t pendingEvictions = 0;
        std::uint64_t incompleteBlocks = 0;
        std::uint64_t skippedOverlapCardGroups = 0;
    };

    // sourceRoundComplete: the block contains the final logical trigger of its
    // physical round (stable terminal property OR-ed across the fan-in
    // channels). It reports source round end only; the service decides the
    // reconstruction completion fact from its own consumed block count.
    using BlockCallback = std::function<void(std::vector<float> &&raw,
                                             std::vector<float> &&anglesDeg,
                                             std::vector<uint8_t> &&channels,
                                             int blockSeq,
                                             const paimage::RoundIdentity &round, bool sourceRoundComplete)>;
    // 每完成一个触发脉冲回调一次（工作线程调用），用于块进度实时反馈
    using ProgressCallback = std::function<void()>;
    // 超时重置回调（触发级检测到停机超时后调用，工作线程）
    using TimeoutCallback = std::function<void()>;

    // enabledChannels: 8 个物理通道是否启用；stepDeg = sectorWidth / K
    // （K = 每通道每波长每圈 A-line 数）。sectorCcw: 1 = 重建角度递增，0 = 递减。
    void configure(const int enabledChannels[8], int perChannelBlock,
                   int sampDepth, double sectorStartDeg, double sectorWidthDeg,
                   double stepDeg, int perChannelFrame, int triggerWlOdd,
                   double timeoutResetSec, int sectorCcw = 1, int skipTriggers = 0);

    void reset();

    // Production path. The normalizer supplies a common, non-wrapping index
    // for all cards; the worker retains immutable frontend groups until paired.
    bool pushCardGroup(const TriggerGroupConstPtr &group, int sectorCcw);
    int activeSectorCcw() const noexcept { return m_sectorCcw; } // assembler worker/lock only

    // 一个物理通道在某触发的一根 A-line（取前 sampDepth 点）。
    // 所有启用通道同一 triggerSeq 到达后立即按触发顺序组块；物理轮次
    // 身份必须在这条线进入 assembler 前已经确定。sourceRoundComplete 必须
    // 来自 Normalizer 的稳定 terminal 属性（isFinalLogicalTrigger），使得
    // 最后逻辑触发无论哪张启用卡先到达都携带相同的轮末标记。
    void pushChannelLine(int channelId, uint16_t triggerSeq,
                         const paimage::RoundIdentity &round,
                         const float *line, int length, bool sourceRoundComplete = false);

    // Original standalone fixture seam. Production Ring feeding must use the
    // identity-bearing overload above.
    void pushChannelLine(int channelId, uint16_t triggerSeq,
                         const float *line, int length);

    // Called after the final configured logical trigger has delivered all
    // enabled channels. Reset the wavelength/angle phase for the next round,
    // while keeping blockSeq monotonic for producer/consumer observability.
    bool completeLogicalRound();

    // PhysicalRoundNormalizer timeout boundary. This clears a partial block
    // and invokes the existing reset callback after the canonical production
    // normalizer has classified the next visible identity.
    void resetAfterPhysicalTimeout();

    // Reset at a measurement-session boundary and reject queued data from an
    // older session until the new normalized identity is observed.
    void beginMeasurementSession(std::uint64_t measurementSession);

    void setBlockCallback(BlockCallback cb) { m_callback = std::move(cb); }
    void setProgressCallback(ProgressCallback cb) { m_progressCallback = std::move(cb); }
    void setTimeoutCallback(TimeoutCallback cb) { m_timeoutCallback = std::move(cb); }
    // Production sets this before feeding data: the PAimage physical-round
    // normalizer owns idle-boundary detection. The default remains false so
    // standalone assembler tests retain their direct timeout behavior.
    void setTimeoutManagedExternally(bool managed) { m_timeoutManagedExternally = managed; }
    using RoundTransitionCallback = std::function<void(const RoundTransition &)>;
    void setRoundTransitionCallback(RoundTransitionCallback cb) {
        m_roundTransitionCallback = std::move(cb);
    }

    // 当前块进度（线程安全）：{ 当前块已收到的触发脉冲数, 每通道每块 Aline 数 }
    std::pair<int, int> blockProgress() const {
        return { m_blockTriggers.load(std::memory_order_relaxed), m_perChannelBlock };
    }
    double timeoutResetSec() const { return m_timeoutResetSec; }
    Snapshot snapshot() const;
    // 距上一触发经过的秒数（从未触发返回 0）
    double idleSeconds() const {
        const int64_t us = m_lastTriggerUs.load(std::memory_order_relaxed);
        if (us <= 0) return 0.0;
        const int64_t nowUs = std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count();
        return static_cast<double>(nowUs - us) / 1e6;
    }

private:
    struct PendingTrigger {
        std::array<std::vector<float>, 8> lines;
        uint32_t mask = 0;
        bool sourceRoundComplete = false;
        paimage::RoundIdentity round;
        // Monotonic order of first insertion into m_pending.  triggerSeq is
        // a 16-bit wire value and its numeric order is not temporal order.
        uint64_t firstSeenOrder = 0;
    };

    struct PendingCards {
        std::array<TriggerGroupConstPtr, 4> cards;
        std::uint32_t mask = 0;
        bool sourceRoundComplete = false;
    };
    using Lines = std::array<std::pair<const float *, std::size_t>, 8>;
    void drainOrderedTriggers();
    void appendCompletedTrigger(const paimage::RoundIdentity &round, const Lines &lines,
                                std::uint64_t logicalIndex, bool sourceRoundComplete);
    void resetRoundState(bool requireNewIdentity); // physical timeout reset
    void resetPhaseAndResidual(bool countResidual);
    bool acceptRound(const paimage::RoundIdentity &round);
    void notifyRoundTransition(const RoundTransition &event) const;

    paimage::RingTriggerOrder m_triggerOrder;
    paimage::RingBlockEvidence m_blockEvidence;
    BlockCallback m_callback;
    ProgressCallback m_progressCallback;
    bool m_configured = false;
    int  m_enabled[8] = {0};
    int  m_physOfSel[8] = {-1};
    int  m_channelCount = 0;
    int  m_perChannelBlock = 0;
    int  m_sampDepth = 0;
    double m_sectorStartDeg = 0.0;
    double m_sectorWidthDeg = 0.0;
    double m_stepDeg = 0.0;
    int  m_perChannelFrame = 0;   // 每通道每波长每圈 A-line 数（角度按圈回绕）
    int  m_triggerWlOdd = 1;
    int  m_sectorCcw = 1;          // 重建角度步进：1=正向（默认），0=负向
    double m_timeoutResetSec = 0.0;   // 0=关闭
    bool m_timeoutManagedExternally = false;
    std::atomic<int64_t> m_lastTriggerUs{0};   // 上一触发时刻（steady 时钟微秒，0=从未）
    TimeoutCallback m_timeoutCallback;
    RoundTransitionCallback m_roundTransitionCallback;

    int m_blockSeq = 0;
    std::atomic<int> m_blockTriggers{0};
    uint64_t m_globalTrigger = 0;
    uint64_t m_nextPendingOrder = 0;
    uint32_t m_allMask = 0;
    std::map<uint16_t, PendingTrigger> m_pending;
    std::map<std::uint64_t, PendingCards> m_orderedPending;
    std::uint64_t m_nextLogicalTrigger = 0;
    std::uint64_t m_highLogicalTrigger = 0;
    std::uint32_t m_cardMask = 0;

    std::optional<paimage::RoundIdentity> m_activeRound;
    std::optional<paimage::RoundIdentity> m_minimumRound;
    bool m_requireNewIdentityAfterTimeout = false;
    std::optional<paimage::RoundIdentity> m_blockRound;
    std::optional<paimage::RoundIdentity> m_lastReportedStaleRound;
    std::uint64_t m_cleanTransitions = 0;
    std::uint64_t m_residualTransitions = 0;
    std::uint64_t m_residualPendingTriggers = 0;
    std::uint64_t m_residualBlockTriggers = 0;
    std::uint64_t m_staleRoundDrops = 0;
    std::uint64_t m_generationGapTransitions = 0;
    std::uint64_t m_invalidIdentityDrops = 0;
    std::uint64_t m_blockIdentityViolations = 0;
    std::uint64_t m_pendingEvictions = 0;
    std::uint64_t m_incompleteBlocks = 0;
    std::uint64_t m_skipTriggers = 0;
    std::uint64_t m_skippedOverlapCardGroups = 0;

    std::vector<float> m_raw;
    std::vector<float> m_angles;
    std::vector<uint8_t> m_channels;
};
