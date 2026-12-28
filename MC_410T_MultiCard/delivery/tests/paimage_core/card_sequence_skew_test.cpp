#include "PaimageAcquisition/SyncAdmission.h"
#include <iostream>
#include <stdexcept>
using namespace paimage;
constexpr Time T = 25000000;
static void check(bool v) {
    if (!v)
        throw std::runtime_error("guard contract");
}
static Frame frame(int c, int seq, Time t) {
    auto f = std::make_shared<CardFrame>();
    f->card = c;
    f->trigger = maskTriggerSeq(seq);
    f->first = f->closed = t;
    f->measurementSession = 1;
    f->complete = true;
    return f;
}
int main() {
    CardSequenceSkewMonitor m;
    m.begin(4, 1);
    for (int i = 0; i < 3; ++i)
        for (int c = 0; c < 3; ++c)
            m.observe(*frame(c, 32766 + i + (c == 2), T * (i + 1)), T, T * (i + 1), 0);
    check(!m.status.detected);
    m.flush(6 * T);
    check(m.status.detected && !m.status.cardObserved[3] && m.status.offsetFromReference[2] == 1);
    m.begin(2, 1);
    for (int i = 0; i < 4; ++i)
        for (int c = 0; c < 2; ++c)
            m.observe(*frame(c, i, i * T), 0, i * T, 0);
    check(m.status.trustedPeriodNs == T && !m.status.detected);
    auto lookup = [](Frame f) {
        return SyncAdmission::Position{{1, 0},
                                       f->firstIngressId ? int64_t(f->firstIngressId) : int64_t(f->trigger)};
    };
    auto pass = [](const auto &) { return SyncAdmission::PublishResult::Published; };
    SyncAdmission q;
    m.begin(2, 1);
    for (int i = 0; i < 17; ++i)
        q.submit({uint16_t(i), {frame(0, i, i), frame(1, i, i)}, false, i}, m, lookup, pass);
    check(m.status.peakHeldGroups == 16 && m.status.droppedUnconfirmedTimeoutGroups == 1);
    q.poll(300000000, m.status, lookup);
    check(!q.pending() && m.status.droppedUnconfirmedTimeoutGroups == 17);
    for (bool cleanNext : {false, true}) {
        CommonRoundTracker tracker(2);
        int64_t position = -2;
        auto out = [&](const auto &r) {
            if (r.frame->card == 1 && r.frame->trigger == 21)
                position = r.position;
        };
        tracker.add(frame(0, 20, T), T, T, out);
        tracker.add(frame(1, 20, T), T, T, out);
        auto fast = frame(0, 21, 2 * T);
        auto slow = frame(1, 21, 3 * T);
        tracker.add(fast, T, 2 * T, out);
        tracker.add(slow, T, 3 * T, out);
        tracker.bindCandidate({fast, slow}, 7 * T);
        tracker.flush(5 * T + 1, T, false, out);
        check(position == -2);
        tracker.add(frame(0, 22, 6 * T), T, 6 * T, out);
        tracker.add(frame(1, 22, cleanNext ? 6 * T : 7 * T), T, 7 * T, out);
        // A faster peer advances just as the candidate reaches its deadline.
        tracker.add(frame(0, 23, 7 * T + 1), T, 7 * T + 1, out);
        tracker.flush(7 * T + 1, T, false, out);
        check(position == (cleanNext ? 1 : -1));
    }
    for (bool edge : {false, true})
        for (int miss : {1, 1500, 2100})
            for (Time pause : {T, 12 * T}) {
                CommonRoundTracker tracker(4);
                int counts[4][2] = {};
                auto out = [&](const auto &r) {
                    if (r.position != int64_t(r.frame->firstIngressId) - 1)
                        throw std::runtime_error("miss=" + std::to_string(miss) +
                                                 " pos=" + std::to_string(r.position) +
                                                 " expected=" + std::to_string(r.frame->firstIngressId - 1));
                    ++counts[r.frame->card][r.position / 2100];
                };
                for (int k = 1; k <= 4200; ++k)
                    for (int c = 0; c < 4; ++c) {
                        if (!c && k == miss)
                            continue;
                        auto t = k * T + (k > 2100 ? pause - T : 0) + c * 30000;
                        auto f = std::make_shared<CardFrame>(
                            *frame(c, 32740 + k + (c >= 2) - (!c && edge && k > miss), t));
                        f->firstIngressId = k;
                        tracker.add(f, T, t, out);
                    }
                tracker.flush(5000 * T, T, true, out);
                for (int c = 0; c < 4; ++c)
                    check(counts[c][0] == 2100 - (!c) && counts[c][1] == 2100);
            }
    for (int i = 6; i <= 2390; ++i)
        for (int missing = 0; missing < 4; ++missing) {
            m.begin(4, 1);
            m.status.trustedPeriodNs = T;
            SyncAdmission admission;
            int sent = 0;
            for (int k = i - 5; k < i + 9; ++k) {
                std::vector<Frame> frames;
                for (int c = 0; c < 4; ++c)
                    frames.push_back(frame(c, k, (k + (c == missing && k >= i)) * T));
                admission.submit({uint16_t(k), frames, false, (k + (k >= i)) * T}, m, lookup,
                                 [&](const auto &g) {
                                     check(g.seq < i);
                                     ++sent;
                                     return SyncAdmission::PublishResult::Published;
                                 });
            }
            check(sent == 5);
        }
    std::cout << "PASS wrap, tail, clock, capacity, Count 12/12, synthetic windows 9540/9540\n";
}
