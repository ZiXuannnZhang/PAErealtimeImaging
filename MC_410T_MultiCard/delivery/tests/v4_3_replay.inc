static void burstBlocks() {
    RingBlockAssembler ring;
    int mask[8] = {0, 0, 0, 0, 1, 1, 0, 0};
    int blocks = 0;
    ring.setBlockCallback([&](auto &&, auto &&, auto &&, int, const RoundIdentity &, bool) { ++blocks; });
    ring.configure(mask, 10, 200, 0, 180, 0.18, 2000, 1, 2., 1, 100);
    ring.setTimeoutManagedExternally(true);
    Rig r(200);
    r.host->setRingImagingTriggerLimit(2100);
    r.consume = [&](auto &g) {
        if (!g->frontendDisplayOnly)
            ring.pushCardGroup(g, 1);
    };
    vector<int> passed;
    r.host->onPushSync = [&](int i) { passed.push_back(i); };
    auto &q = P::admission(*r.host);
    auto settle = q.settled;
    q.settled = [&](auto &g, auto o, bool mm) {
        if (g.rejection)
            cout << "drop=" << g.seq << " " << g.rejection << endl;
        settle(g, o, mm);
    };
    vector<Event> events;
    for (int i = 1; i <= 2400; i++)
        for (int c = 0; c < 4; c++) {
            Time t = i * T + ((c == 0 || c == 3) && i >= 501 && i < 504 ? (i == 502 ? 17 : 15) * ms : 0) +
                     c * 1000;
            events.push_back({t, t + ((i == 505 && c == 3) ? 20 * ms : 0), c, i});
        }
    sort(events.begin(), events.end(), [](auto a, auto b) { return a.first < b.first; });
    for (auto e : events) {
        if (int(passed.size()) - r.delivered > 80)
            waitFor([&] { return int(passed.size()) - r.delivered < 40; });
        r.feed(e);
    }
    waitFor([&] { return r.delivered == int(passed.size()); });
    r.host->endSession();
    auto z = r.host->sequenceSkewSnapshot();
    cout << "pass=" << passed.size() << " drops=" << z.droppedUnconfirmedTimeoutGroups
         << " unresolved=" << z.unresolvedFrames << " lock=" << z.detected << " max=" << z.maxReplayDelayNs
         << " blocks=" << blocks << " incomplete=" << ring.snapshot().incompleteBlocks << endl;
    check(blocks == 200 && !ring.snapshot().incompleteBlocks && !z.detected &&
              !z.droppedUnconfirmedTimeoutGroups && !z.unresolvedFrames && passed.size() == 2400,
          "burst blocks");
    for (int i = 1; i <= 2400; ++i)
        check(passed[i - 1] == i, "burst order");
}
static void switchMatrix() {
    Rig r(2);
    for (int jitter : {0, 7, 8, 13})
        for (auto [a, b] :
             vector<pair<int, int>>{{40, 40}, {10, 40}, {20, 40}, {5, 40}, {6, 40}, {7, 40}, {8, 40}})
            for (int mode : {0, 1, 2})
                for (int omit = 0; omit < 4; ++omit)
                    for (int rank = 0; rank < 4; ++rank)
                        test("Hz/mode/card/rank/ms" + key({a, b, mode, omit + 1, rank + 1, jitter}), [&] {
                            Time old = 1000000000 / a, next = 1000000000 / b;
                            r.plan = newRun(ms, old, 1);
                            if (!mode)
                                r.plan->ack = 0;
                            atomic_store(&paf8::currentScan, r.plan);
                            r.begin();
                            map<pair<int, Time>, int> truth;
                            int wrong = 0, later = 0, good = 0, last = -1, stable = 0;
                            r.host->onMembers = [&](const auto &frames) {
                                int n = truth.at({0, frames.front()->first});
                                check(n > last, "physical order");
                                last = n;
                                if (n >= 4 && n <= 11)
                                    ++stable;
                                bool mixed = false;
                                for (auto &f : frames)
                                    mixed |= truth.at({f->card, f->first}) != n;
                                if (mixed) {
                                    ++wrong;
                                    later += frames.front()->trigger != 12;
                                } else
                                    ++good;
                            };
                            // At 10 Hz external inference needs 300 ms, longer than the first
                            // bootstrap deadline. Use a real preceding pulse to train the clock.
                            for (int i = (a == 10 && !mode ? 0 : 1); i <= 26; ++i) {
                                Time t = 3000000000LL + min(i, 12) * old + max(0, i - 12) * next;
                                if (i == 13 && mode == 2) {
                                    r.plan->end = t - ms;
                                    r.plan = newRun(t, next, 2);
                                    atomic_store(&paf8::currentScan, r.plan);
                                }
                                for (int j = 0; j < 4; ++j) {
                                    int c = j == rank ? omit : (j < rank ? j : j - 1);
                                    if (j != rank && c >= omit)
                                        ++c;
                                    if (i == 12 && c == omit)
                                        continue;
                                    Time at = t + j * 1000 + (i == 11 || i == 12 ? jitter * ms : 0);
                                    truth[{c, at}] = i;
                                    r.feed({at, at, c, i - (c == omit && i > 12), i});
                                }
                            }
                            r.host->endSession();
                            r.host->onMembers = {};
                            auto s = r.host->sequenceSkewSnapshot();
                            cout << "good=" << good << " wrong=" << wrong << " later=" << later
                                 << " lock=" << s.detectedAtNs << " period=" << s.trustedPeriodNs;
                            check(stable == 8 && good >= 8 && s.detected && !later && !wrong,
                                  "switch window");
                        });
}
static void injectedGaps() {
    Trace n, b;
    check(loadTrace(n, b), "zip");
    for (auto [k, omit] : vector<pair<int, int>>{{657, 3}, {685, 0}, {1691, 0}, {1901, 3}, {1963, 1}})
        for (int a : {10, 20, 40})
            for (int mode : {0, 1})
                test("11A injection" + key({k, omit, a, mode}), [&] {
                    Rig r(200);
                    r.plan->plan.pulses[7].period = (1000000000 / a) / 20;
                    if (!mode)
                        r.plan->ack = 0;
                    int mixed = 0, pass = 0;
                    map<pair<int, Time>, int> truth;
                    r.host->onMembers = [&](auto &g) {
                        int x = truth.at({0, g[0]->first});
                        bool bad = false;
                        for (auto &f : g)
                            bad |= truth.at({f->card, f->first}) != x;
                        mixed += bad;
                        ++pass;
                    };
                    vector<Event> ev;
                    for (auto e : n.cards)
                        if (e.seq >= k - 20 && e.seq <= k + 12 && !(e.card == omit && e.seq == k)) {
                            auto shift = min(0, e.seq - k) * (1000000000LL / a - T);
                            e.first += shift;
                            e.now += shift;
                            e.truth = e.seq;
                            truth[{e.card, e.first}] = e.seq;
                            if (e.card == omit && e.seq > k)
                                --e.seq;
                            ev.push_back(e);
                        }
                    stable_sort(ev.begin(), ev.end(), [](auto a, auto b) { return a.now < b.now; });
                    for (auto e : ev)
                        r.feed(e);
                    r.host->endSession();
                    auto z = r.host->sequenceSkewSnapshot();
                    check(mixed == 0 && z.detected && pass >= 16, "mixed/lock");
                    cout << "k=" << k << " a=" << a << " mode=" << mode << " mixed=" << mixed
                         << " pass=" << pass << " detected=" << z.detected << endl;
                });
}
static void burstWindows() {
    for (int ack : {0, 1})
        for (int order : {0, 1})
            for (int pause : {0, 15, 16, 20})
                test("11B closure" + key({ack, order, pause}), [&] {
                    Rig r(200);
                    r.plan->ack = ack;
                    vector<int> published;
                    r.host->onPushSync = [&](int i) { published.push_back(i); };
                    vector<Event> events;
                    for (int i = 1; i <= 50; i++)
                        for (int c = 0; c < 4; c++) {
                            int j = order ? (c + 3) % 4 : c;
                            Time t = i * T +
                                     ((c == 0 || c == 3) && i >= 20 && i < 23 ? (i % 2 ? 17 : 15) * ms : 0) +
                                     j * 1000;
                            events.push_back({t, t + ((i == 24 && j == 3) ? pause * ms : 0), c, i});
                        }
                    sort(events.begin(), events.end(), [](auto a, auto b) { return a.first < b.first; });
                    for (auto e : events)
                        r.feed(e);
                    r.host->endSession();
                    auto z = r.host->sequenceSkewSnapshot();
                    cout << "ack=" << ack << " order=" << order << " pause=" << pause
                         << " pass=" << published.size() << " drops=" << z.droppedUnconfirmedTimeoutGroups
                         << " unresolved=" << z.unresolvedFrames << " lock=" << z.detected
                         << " max=" << z.maxReplayDelayNs << endl;

                    if (!order) {
                        check(published.size() == 50 && !z.droppedUnconfirmedTimeoutGroups && !z.detected &&
                                  z.maxReplayDelayNs == (85 + pause) * ms,
                              "closure");
                        for (int i = 1; i <= 50; ++i)
                            check(published[i - 1] == i, "closure order");
                    }
                });
    for (int len : {4, 5, 6, 7, 8}) {
        Rig r(2);
        vector<Event> ev;
        for (int i = 1; i <= 50; i++)
            for (int c = 0; c < 4; c++) {
                Time t = i * T +
                         ((c == 0 || c == 3) && i >= 20 && i < 20 + len ? (i % 2 ? 17 : 15) * ms : 0) +
                         c * 1000;
                ev.push_back({t, t, c, i});
            }
        sort(ev.begin(), ev.end(), [](auto a, auto b) { return a.first < b.first; });
        for (auto e : ev)
            r.feed(e);
        r.host->endSession();
        auto z = r.host->sequenceSkewSnapshot();
        cout << "diagnostic lock=" << z.detected << " len=" << len << " direct=" << z.directPassedGroups
             << " replay=" << z.replayedGroups << " drop=" << z.droppedUnconfirmedTimeoutGroups
             << " peak=" << z.peakHeldGroups << " unresolved=" << z.unresolvedFrames
             << " wait=" << z.maxReplayDelayNs << endl;
    }
}
static void paired(int ack, int delay, bool stop) {
    Rig r(200);
    r.plan->ack = ack;
    vector<Event> events;
    int last = 0;
    r.host->onMembers = [&](const auto &frames) {
        ++last;
        for (auto &f : frames)
            check(f->trigger == last && f->first >= last * T && f->first <= last * T + 29 * ms,
                  "paired order");
    };
    for (int i = 1; i <= (stop ? 20 : 50); ++i)
        for (int c = 0; c < 4; ++c) {
            Time at = i * T + c * 1000;
            if (c == 0 || c == 3) {
                if (i == 20)
                    at += delay * ms;
                if (i == 21 && delay == 15)
                    at += 17 * ms;
                if (i == 21 && delay == 28)
                    at += 3200000;
            }
            events.push_back({at, at, c, i});
        }
    sort(events.begin(), events.end(), [](auto x, auto y) { return x.first < y.first; });
    for (auto ev : events)
        r.feed(ev);
    r.host->endSession();
    auto s = r.host->sequenceSkewSnapshot();
    cout << "pass=" << last << " isolated=" << s.unresolvedFrames
         << " drops=" << s.droppedUnconfirmedTimeoutGroups << " lock=" << s.detected;
    check(!s.detected && !s.provenMismatchedGroups && !r.host->hasPendingSyncAdmission(), "pair settlement");
    if (stop)
        check(last == 19 && s.unresolvedFrames == 2, "STOP isolation");
    else
        check(last == 50 && !s.droppedUnconfirmedTimeoutGroups && !s.unresolvedFrames, "paired recovery");
}
static void fieldChecks() {
    for (int ack : {0, 1}) {
        for (int delay : {5, 8, 11, 15, 28})
            test("11C pair" + key({ack, delay}), [&] { paired(ack, delay, false); });
        test("11C STOP" + key({ack}), [&] { paired(ack, 28, true); });
    }
    Trace normal, bad;
    check(loadTrace(normal, bad), "required CRC traces");
    for (int phase : {0, 5, 10, 15})
        test("11C phase" + key({phase}), [&] { field(normal, phase, false); });
    test("11C normal ring", [&] { replay(normal, false, true); });
    test("11C skew save", [&] { replayAuto(bad, true); });
}

struct ProofState {
    friend auto member(ProofState);
};
struct LastLink {
    friend auto member(LastLink);
};
template struct MemberAccess<ProofState, &SyncAdmission::proof_>;
template struct MemberAccess<LastLink, &SyncAdmission::last_>;

static void proofCase(string mode) {
    using A = SyncAdmission;
    CardSequenceSkewMonitor m;
    m.begin(4, 1);
    auto &s = m.status;
    s.trustedPeriodNs = T;
    s.periodSource = PeriodSource::ExternalInferred;
    s.periodVersion = 1;
    s.state = SyncAdmissionState::Synced;
    A q;
    auto &proof = q.*member(ProofState{});
    auto &last = q.*member(LastLink{});
    vector<int> pass;
    map<int, string> why;
    map<int, int> logical;
    int total = 0;
    auto pos = [&](Frame f) -> optional<A::Position> {
        int i = logical.at(f->trigger);
        if (mode == "missing" && i == 2)
            return {};
        bool nextRound = mode == "round" && i >= 3;
        int index = nextRound ? i - 3 : i;
        if (mode == "jump" && i >= 3)
            index += 3;
        if (mode == "mismatch" && i == 2 && f->card == 3)
            ++index;
        return A::Position{{1, uint64_t(nextRound)}, index};
    };
    q.settled = [&](const auto &g, auto outcome, bool mismatch) {
        int i = logical.at(g.seq);
        string reason = g.rejection                       ? g.rejection
                        : outcome == A::Outcome::Capacity ? "capacity"
                        : outcome == A::Outcome::Filter   ? "filtered"
                                                          : "pass";
        check(why.emplace(i, reason).second, "duplicate settlement");
        cout << " " << g.seq << "=" << reason;
        check(mismatch == (mode == "mismatch" && i == 2), "mismatch reason");
    };
    auto add = [&](int i, Time at, bool wide) {
        ++total;
        uint16_t seq = mode == "wrap" ? uint16_t(i + 65533) : mode == "wire" ? maskTriggerSeq(i + 32765) : i;
        logical[seq] = i;
        vector<Frame> frames;
        for (int c = 0; c < 4; ++c)
            frames.push_back(testFrame(c, seq, at - (wide && c < 2 ? 14 * ms : 0), at, 4 * i + c));
        A::Group g{seq, frames, false, at};
        g.planConflict = (mode == "conflict" && i == 2) || (mode == "prefix" && i == 1);
        if (mode == "version" && i == 3)
            ++s.periodVersion;
        if (mode == "run" && i >= 3)
            g.run = A::RunIdentity{1, 2, 3, 4, T};
        if (mode == "source" && i == 3)
            s.periodSource = PeriodSource::ControlPlan;
        if (mode == "period" && i == 3)
            s.trustedPeriodNs = T + 1;
        if (mode == "review")
            s.rechecking = i == 2;
        q.submit(g, m, pos, [&](auto &x) {
            int n = logical.at(x.seq);
            if (mode == "filtered" && n == 2)
                return A::PublishResult::Filtered;
            if (mode == "expired" && n == 4)
                return A::PublishResult::Expired;
            pass.push_back(n);
            return A::PublishResult::Published;
        });
        if ((mode == "suspectHead" && i == 2) || (mode == "suspectNext" && i == 3))
            (q.*member(Queue{})).back().suspect = true;
    };
    if (mode == "prefix") {
        s.state = SyncAdmissionState::Probing;
        for (int i = 0; i < 5; ++i)
            add(i, (i + 1) * T, i == 2);
        check(why.at(0) == "plan_conflict" && why.at(1) == "plan_conflict" &&
                  why.at(2) == "unclean_after_gap" && pass == vector<int>{3, 4},
              "prefix partition");
    } else {
        add(1, T, false);
        check(proof && last && proof->tail.seq == last->seq && s.directPassedGroups == 1, "direct anchor");
        if (mode == "capacity") {
            for (int i = 2; i <= int(A::kMaxHeldGroups) + 2; ++i)
                add(i, T + i * ms, true);
            check(!proof && why.at(2) == "capacity" && q.depth() == 16, "capacity reset");
            q.poll(3 * T, s, pos, true);
        } else if (mode == "force" || mode == "session") {
            add(2, 2 * T, true);
            q.poll(mode == "force" ? 3 * T : 10 * T + 1, s, pos, mode == "force");
            if (mode == "session") {
                check(proof && proof->skipped == 1 && last->seq == 1 && why.at(2) == "deadline",
                      "expiry cursor");
                q = {};
            } else
                check(why.at(2) == "insufficient_evidence", "force reason");
            check(!proof && !last, "state cleared");
        } else if (mode == "filtered") {
            add(2, 2 * T, false);
            check(!proof && last && last->seq == 2 && why.at(2) == "filtered" && s.filteredOtherGroups == 1,
                  "known filter");
            add(3, 3 * T, true);
            add(4, 4 * T, true);
            add(5, 9 * T, false);
            add(6, 11 * T + 1, false);
            check(why.at(3) == "deadline" && why.at(4) == "unclean_after_gap" && pass == vector<int>{1, 5, 6},
                  "no filtered bridge");
        } else if (mode == "expired") {
            add(2, 2 * T, true);
            add(3, 3 * T, false);
            add(4, 4 * T, false);
            check(why.at(4) == "publish_expired" && !proof && last && last->seq == 3 &&
                      pass == vector<int>{1, 2, 3} && s.replayedGroups == 2,
                  "publish expiry");
        } else {
            add(2, 2 * T, true);
            add(3, 3 * T, true);
            bool two = mode == "conflict" || mode == "double";
            if (two)
                add(4, 4 * T, true);
            int n = two ? 5 : 4;
            add(n, 9 * T, false);
            bool timely = mode == "equal" || mode == "early";
            add(n + 1, (two ? 11 : 10) * T + (mode == "equal" ? 0 : mode == "early" ? -1 : 1), false);
            bool bridge = mode == "single" || mode == "double" || mode == "wrap" || mode == "wire";
            vector<int> expected = {1};
            if (timely)
                expected.push_back(2);
            else
                check(why.at(2) == (mode == "conflict" ? "plan_conflict" : "deadline"), "head reason");
            if (two)
                check(why.at(3) == "deadline", "second deadline");
            if (bridge || timely)
                expected.push_back(n - 1);
            else
                check(why.at(n - 1) == "unclean_after_gap", "no bridge");
            expected.push_back(n);
            expected.push_back(n + 1);
            check(pass == expected && proof && proof->skipped == 0, "published order / fresh anchor");
        }
    }
    check(!q.pending() && why.size() == size_t(total) && s.sourceCandidates == uint64_t(total) &&
              s.droppedUnconfirmedTimeoutGroups + pass.size() + s.filteredOtherGroups == uint64_t(total) &&
              s.directPassedGroups + s.replayedGroups == pass.size() &&
              s.provenMismatchedGroups == uint64_t(mode == "mismatch"),
          "single settlement");
}
static void proofCases() {
    for (string name :
         {"single",   "double",  "equal",    "early",   "jump",   "conflict", "missing",     "round",
          "mismatch", "version", "run",      "source",  "period", "review",   "suspectHead", "suspectNext",
          "capacity", "force",   "filtered", "expired", "wrap",   "wire",     "session",     "prefix"})
        test("11D " + name, [&] { proofCase(name); });
}

static void r11(string part) {
    if (part.empty() || part == "a") {
        switchMatrix();
        injectedGaps();
    }
    if (part.empty() || part == "b") {
        test("11B blocks", burstBlocks);
        burstWindows();
    }
    if (part.empty() || part == "c")
        fieldChecks();
    if (part.empty() || part == "d")
        proofCases();
}
