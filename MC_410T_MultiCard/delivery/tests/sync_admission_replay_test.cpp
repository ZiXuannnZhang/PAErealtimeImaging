#include <windows.h>
#include <psapi.h>
#include "PaimageAcquisition/HostOutput.h"
#include "FrontendPreprocessor.h"
#include "RingBlockAssembler.h"
#include <QCoreApplication>
#include <QTemporaryDir>
#include <QDir>
#include <QFile>
#include <QtCore/qfloat16.h>
#include <zlib.h>
#include <iostream>
#include <cstring>
#include <unordered_map>
using namespace paimage;
using namespace std::chrono_literals;
constexpr Time T = 25000000;
void check(bool ok, std::string msg) {
    if (!ok)
        throw std::runtime_error(msg);
}
template <class F> void waitFor(F f) {
    auto end = std::chrono::steady_clock::now() + 15s;
    while (!f() && std::chrono::steady_clock::now() < end)
        std::this_thread::sleep_for(1ms);
    check(f(), "worker timeout");
}
struct Event {
    Time first, now;
    int card, seq;
    int truth=0; // fixture payload only, never passed as timing/position evidence
};
struct Trace {
    std::vector<Event> cards;
    std::vector<std::pair<int, Time>> sync;
    std::unordered_map<uint64_t, Time> first;
};
bool loadTrace(Trace &normal, Trace &skew) {
    QDir dir("D:/zzx/data/test/log");
    auto names = dir.entryList({"diagnostic-6566ec1a-*.zip"}, QDir::Files);
    if (names.empty()) {
        std::cout << "OFFLINE synthetic\n";
        for (bool bad : {false, true})
            for (int i = 0; i < 7200; ++i) {
                auto &d = bad ? skew : normal;
                Time t = T * (i + 1) + 3000000000LL * (i / 2400);
                int seq = (bad ? 12832 : 1) + i;
                for (int c = 0; c < 4; ++c)
                    d.cards.push_back({t + c * 1000, t + 500000 + c * 1000, c, seq + (bad && c >= 2)});
                if (!bad || i % 2400)
                    d.sync.emplace_back(seq, t + 503000);
            }
        return false;
    }
    QFile file(dir.filePath(names.front()));
    check(file.open(QIODevice::ReadOnly), "ZIP");
    std::cout << file.fileName().toStdString() << std::endl;
    while (!file.atEnd()) {
        auto h = file.read(30);
        check(h.size() == 30, "header");
        auto get = [&](int i, int len = 2) {
            uint32_t v = 0;
            memcpy(&v, h.data() + i, len);
            return v;
        };
        if (get(0, 4) == 0x02014b50)
            break;
        check(get(0, 4) == 0x04034b50 && !(get(6) & 8), "ZIP local");
        auto name = file.read(get(26));
        file.skip(get(28));
        if (!name.contains("/trace-") || !name.endsWith(".bin") ||
            (!name.contains("4eaf56c9") && !name.contains("9bbf0767"))) {
            file.skip(get(18, 4));
            continue;
        }
        auto &d = name.contains("4eaf56c9") ? normal : skew;
        auto size = get(22, 4);
        check(get(8) == 8 && size <= 67108864 && size % 64 == 0, "trace layout");
        auto compressed = file.read(get(18, 4));
        std::vector<TraceRecord> rows(size / 64);
        z_stream z{};
        z.next_in = (Bytef *)compressed.data();
        z.avail_in = compressed.size();
        z.next_out = (Bytef *)rows.data();
        z.avail_out = size;
        check(inflateInit2(&z, -15) == Z_OK && inflate(&z, Z_FINISH) == Z_STREAM_END && z.total_out == size &&
                  inflateEnd(&z) == Z_OK && crc32(0, (Bytef *)rows.data(), size) == get(14, 4),
              "trace CRC");
        std::cout<<"ZIP "<<name.toStdString()<<" rows="<<rows.size()<<" crc32="<<std::hex<<get(14,4)<<std::dec<<" OK\n";
        for (auto &r : rows) {
            if (r.stage == 1 && !r.packet && r.length == 1444)
                d.first[r.correlation] = r.monotonicNs;
            if (r.stage == 2 && r.reason == 15)
                d.cards.push_back({d.first.at(r.correlation), Time(r.monotonicNs), r.card, r.trigger});
            if (r.stage == 2 && r.reason == 16)
                d.sync.emplace_back(r.trigger, r.monotonicNs);
        }
    }
    check(normal.cards.size() == 28800 && skew.cards.size() == 28800 && normal.sync.size() == 7200 &&
              skew.sync.size() == 7197,
          "trace counts");
    return true;
}
int marker(int c, int seq, int i, int ch) {
    // Two adjacent exact binary16 values encode the low and high bytes.
    return (ch ? -1 : 1) * (1 + c * 512 + (i%2)*256 + (((seq >> (8*(i%2))) + i/2) & 255));
}
struct Rig {
    Time now = 1;
    int samples, alerts = 0, cards;
    uint64_t ingress = 0, session = 0;
    std::vector<std::unique_ptr<DataProcessor>> cpus;
    std::vector<std::unique_ptr<FileSaver>> disk;
    std::unique_ptr<HostOutput> host;
    std::unique_ptr<SourceCore> source;

    std::shared_ptr<paf8::ScanRun> plan = std::make_shared<paf8::ScanRun>();
    const Trace *trace = nullptr;
    std::function<void(const PhysicalRoundEvent&)> boundarySink;
    std::function<void(int)> beforeSync;
    std::function<void(int,const std::vector<Frame>&)> inspectSync;
    int candidates = 0;
    std::function<void(const TriggerGroupPtr &)> consume;
    std::atomic<int> delivered{0}, errors{0}, settled{0};
    Rig(int depth, int count = 2400, int k = 0, bool disable = true, int n = 4, int block = 100)
        : samples(depth), cards(n) {
        std::vector<DataProcessor *> p;
        std::vector<FileSaver *> savers;
        AcqConfig cfg;
        cfg.acqTimeNs = depth * 4;
        for (int c = 0; c < n; ++c) {
            cpus.push_back(std::make_unique<DataProcessor>(c, nullptr, nullptr, cfg, [this](auto &g) {
                if (g->cardId == std::min(2, cards - 1)) {
                    if (consume)
                        consume(g);
                    ++delivered;
                }
                return FrontendSubmitResult::Accepted;
            }));
            disk.push_back(std::make_unique<FileSaver>(c));
            p.push_back(cpus.back().get());
            savers.push_back(disk.back().get());
        }
        host = std::make_unique<HostOutput>(
            32, block, p, savers, nullptr, nullptr, count,
            [this](auto &e) {
                if (boundarySink) boundarySink(e);
                if (e.kind == PhysicalRoundEvent::Kind::TimeoutBoundary)
                    std::cerr << "Timeout visible=" << e.lastCompletedPhysicalDistinctCount << std::endl;
            },
            2., k, disable, HostOutput::FrontendImagingGateClosedSink{}, CrossCardGuardMode::Enabled,
            [this] { return now; });
        host->setScanConfig(cfg);
        host->setSequenceSkewSink([&](auto &s) {
            check(host->sequenceSkewSnapshot().detected && s.measurementSession == session, "alert");
            ++alerts;
        });
        source = std::make_unique<SourceCore>(
            Config{n, depth, 32, 0}, [&](Frame f) { host->card(f); },
            [&](auto seq, const auto &frames, bool startup) {
                if (trace) {
                    auto [expected, time] = trace->sync.at(candidates);
                    check(expected == seq, "trace order");
                    now = time;
                }
                ++candidates;
                if (inspectSync) inspectSync(seq,frames);
                if (beforeSync) beforeSync(seq);
                host->sync(seq, frames, startup);
            },
            [&](const auto &o) { host->observeSourceGap(o); });
        source->setAssemblySink([&](auto... args) { host->assemblyStarted(args...); });
        plan->plan.config.resize(2);
        plan->sent = 0;
        plan->ack = 1;
        plan->plan.hasDaq = true;
        plan->plan.pulses[7].period = T / 20;
        std::atomic_store(&paf8::currentScan, plan);
        host->start();
        begin();
    }
    void begin() {
        host->beginSession(++session);
        source->prepareStart(session);
        source->completeStart(true, now);
        candidates = 0;
    }
    ~Rig() {
        plan->end = now;
        host->stop();
        std::atomic_store(&paf8::currentScan, std::shared_ptr<paf8::ScanRun>{});
    }
    void save(QString root) {
        auto ticket = host->startSaving(
            root, 1000, "", {},
            [&](auto &r) {
                if (r.failed || r.discarded || r.rejected || r.ioFault)
                    ++errors;
                ++settled;
            },
            {},
            [&](auto &r) {
                if (std::string(r.event) == "logical_order")
                    ++errors;
            });
        waitFor([&] { return host->savingApplied(ticket); });
    }
    void finish() {
        plan->end = now;
        host->endSession();
        auto ticket = host->stopSaving();
        waitFor([&] { return host->savingApplied(ticket); });
        check(scan::drain(15000), "journal drain");
    }
    void feed(Event e, int onlyPacket=-1) {
        now = e.now;
        uint8_t bytes[1444]{};
        for (int start = 0; start < samples; start += 180) {
            if (onlyPacket>=0 && start/180!=onlyPacket) continue;
            int len = std::min(180, samples - start);
            bytes[0] = start / 180;
            bytes[2] = e.seq;
            bytes[3] = e.seq >> 8;
            for (int i = 0; i < len; ++i) {
                int ba[2] = {marker(e.card, e.truth?e.truth:e.seq, start + i, 1), marker(e.card, e.truth?e.truth:e.seq, start + i, 0)};
                memcpy(bytes + 4 + 8 * i, ba, 8);
            }
            check(source->ingest(e.card, bytes, 4 + len * 8,
                                 start && start + len == samples ? e.now : e.first,
                                 ++ingress) == Decision::Accepted,
                  "packet");
        }
    }
    void pulse(int seq, Time t, int skew = 0, int omit = -1, bool reverse = false) {
        for (int j = 0; j < cards; ++j) {
            int c = reverse ? cards - 1 - j : j;
            if (c != omit)
                feed({t, t, c, maskTriggerSeq(seq + (c >= 2 ? skew : 0))});
        }
    }
};
void verify(QDir dir, int card, int ch, const std::vector<int> &seq, int samples, int offset = 0) {
    int index = 0;
    for (int part = 0; index < int(seq.size()); ++part) {
        QFile file(dir.filePath(QString("Card%1_Ch%2_%3.dat")
                                    .arg(card + 1)
                                    .arg(ch ? "B" : "A")
                                    .arg(offset + part, 3, 10, QChar('0'))));
        check(file.open(QIODevice::ReadOnly), file.fileName().toStdString());
        auto bytes = file.readAll();
        int n = std::min<int>(1000, seq.size() - index);
        check(bytes.size() == n * samples * 2,
              "bytes " + file.fileName().toStdString() + " " + std::to_string(bytes.size()));
        auto data = bytes.constData();
        for (int k = 0; k < n; ++k, ++index)
            for (int i = 0; i < samples; ++i) {
                qfloat16 value;
                memcpy(&value, data, 2);
                data += 2;
                if (float(value) != marker(card, seq[index], i, ch))
                    throw std::runtime_error("A/B sample mismatch");
            }
    }
}
void replay(const Trace &data, bool skew, bool real) {
    QTemporaryDir root;
    RingBlockAssembler ring;
    int mask[8] = {0, 0, 0, 0, 1, 1, 0, 0};
    int blocks[3] = {};
    ring.setBlockCallback(
        [&](auto &&, auto &&, auto &&, int, const RoundIdentity &id, bool) { ++blocks[id.roundGeneration]; });
    ring.configure(mask, 10, 7500, 0, 180, 0.18, 2000, 1, 2., 1, 100);
    ring.setTimeoutManagedExternally(true);
    Rig r(7500);
    r.trace = &data;
    r.host->setRingImagingTriggerLimit(2100);
    r.consume = [&](auto &g) {
        if (g->triggerSeq != r.delivered + 1 || g->logicalTriggerIndex != r.delivered % 2400 ||
            g->roundGeneration != uint64_t(r.delivered / 2400))
            ++r.errors;
        if (!g->frontendDisplayOnly)
            ring.pushCardGroup(g, 1);
    };
    Time published = 0, first = INT64_MAX;
    int last = 0;
    r.host->onPushSync = [&](auto seq) {
        if (seq != last + 1)
            std::cerr << "jump " << last << " -> " << seq << std::endl;
        last = seq;
        if (seq == 1728)
            published = r.now;
        for(auto target:{331,332,616,1091,1092,1381,1382,1728,1730,1961,1962})
            if(!skew && seq==target)
                std::cout<<"verified seq="<<seq<<" readyToPublish="<<r.now-data.sync.at(seq-1).second<<"\n";
    };
    r.save(root.path());
    for (auto e : data.cards) {
        if (e.seq == 1728)
            first = std::min(first, e.first);
        if (r.host->cardDepth(e.card) > 96)
            waitFor([&] { return r.host->cardDepth(e.card) < 48; });
        if (!skew && r.candidates - r.delivered > 90)
            waitFor([&] { return r.candidates - r.delivered < 40; });
        r.feed(e);
    }
    auto s = r.host->sequenceSkewSnapshot();
    std::cout << (skew ? "A01" : "A02") << " candidates=" << s.sourceCandidates
              << " direct=" << s.directPassedGroups << " replay=" << s.replayedGroups
              << " blocked=" << s.blockedConfirmedSkewGroups << " mismatch=" << s.provenMismatchedGroups
              << " expired=" << s.droppedUnconfirmedTimeoutGroups << " unresolved=" << s.unresolvedFrames
              << " peak=" << s.peakHeldGroups << " peakPayload=" << s.peakHeldGroups * 240000
              << " maxReadyNs=" << s.maxReplayDelayNs << " maxFirstNs=" << s.maxFirstToPublishDelayNs
              << " savePeak=" << r.host->stats().savePeakDepth << " alerts=" << r.alerts << std::endl;
    if (!skew && s.directPassedGroups + s.replayedGroups == 7200)
        waitFor([&] { return r.delivered == 7200; });
    r.finish();
    check(!s.unresolvedFrames && !s.droppedUnconfirmedTimeoutGroups && !s.syncEvictedFrames &&
              s.sourceCandidates == data.sync.size() && r.alerts == int(skew),
          "guard");
    if (skew)
        check(s.blockedConfirmedSkewGroups == 7197 && !s.directPassedGroups && !s.replayedGroups,
              "skew leaked");
    else {
        check(s.directPassedGroups + s.replayedGroups == 7200 && s.maxReplayDelayNs <= 4 * T,
              "normal admission");
        waitFor([&] { return r.delivered == 7200; });
        auto ready = data.sync.at(1727).second;
        std::cout << "1728 readyNs=" << ready << " firstNs=" << first << " publishedNs=" << published
                  << " delays(ns)=" << published - ready << "/" << published - first
                  << " blocks=" << blocks[0] << "," << blocks[1] << "," << blocks[2]
                  << " incomplete=" << ring.snapshot().incompleteBlocks << std::endl;
        check(!ring.snapshot().incompleteBlocks && blocks[0] == 200 && blocks[1] == 200 && blocks[2] == 200 &&
                  (!real || (published - first > 4 * T && published - ready <= 4 * T)),
              "ring/1728");
    }
    check(!r.errors && r.settled == 4 && !r.host->stats().saveQueueFull &&
              !QDir(root.path() + "/_late").exists() && !QDir(root.path() + "/_unresolved").exists(),
          "save settlement");
    auto n = r.host->normalizerSnapshot();
    std::cout << "distinct=" << n.physicalDistinctObserved << " timeouts=" << n.timeoutBoundaryResets
              << std::endl;
    check(n.physicalDistinctObserved == 7200 && n.timeoutBoundaryResets == 2, "round counts");
    for (int round = 0; round < 3; ++round)
        for (int c = 0; c < 4; ++c) {
            std::vector<int> seq;
            for (int i = 0; i < 2400; ++i)
                seq.push_back((skew ? 12832 + (c >= 2) : 1) + 2400 * round + i);
            for (int ch = 0; ch < 2; ++ch)
                verify(root.path(), c, ch, seq, 7500, round * 3);
            std::cout << "round=" << round + (skew ? 8 : 12) << " card=" << c + 1 << " first=" << seq.front()
                      << " A/B=36000000/36000000 1000+1000+400 samples OK\n";
        }
    PROCESS_MEMORY_COUNTERS memory{};
    check(GetProcessMemoryInfo(GetCurrentProcess(), &memory, sizeof(memory)), "memory");
    std::cout << "PASS saveReject=0 evicted=0 late=0 logical_order=0 peakWorkingSet="
              << memory.PeakWorkingSetSize << std::endl;
}
void inject(const Trace &data) {
    Rig r(2);
    int leaked = 0, good = 0, windows = 0;
    for (int i = 6; i <= 2390; ++i)
        for (int c = 0; c < 4; ++c) {
            r.begin();
            const auto prefixBefore=good;
            bool leak = false;
            std::unordered_map<Time,int> truth[4];
            r.host->onMembers=[&](auto &members){
                int pulse=truth[0].at(members[0]->first);
                for(auto &f:members) if(truth[f->card].at(f->first)!=pulse) leak=true;
            };
            r.host->onPushSync = [&](int seq) {
                if (seq >= i)
                    leak = true;
                else
                    ++good;
            };
            int count = 0;
            for (int j = std::max(0, i - 8) * 4; j < (i + 12) * 4; ++j) {
                auto e = data.cards.at(j);
                if (e.seq < i - 5 || e.seq > i + 9)
                    continue;
                ++count;
                if (e.card == c && e.seq == i)
                    continue;
                truth[e.card][e.first]=e.seq;
                if (e.card == c && e.seq > i)
                    --e.seq;
                r.feed(e);
            }
            check(count == 60, "window length");
            r.host->onMembers={};
            if(good-prefixBefore<5) {
                auto s=r.host->sequenceSkewSnapshot();
                std::cout<<"prefix miss="<<i<<" card="<<c+1<<" saved="<<good-prefixBefore
                    <<" locked="<<s.detected<<" expired="<<s.droppedUnconfirmedTimeoutGroups
                    <<" suspect="<<s.firstSuspicionNs<<" peak="<<s.peakHeldGroups<<"\n";
            }
            leaked += leak;
            ++windows;
        }
    std::cout << "A03 leaked=" << leaked << "/" << windows << " pre=" << good << "/" << windows * 5
              << std::endl;
    check(!leaked && windows == 9540 && good > 0, "injected skew");
}
static void boundaries() {
    for (bool reverse : {true, false})
        for (int k : {0, 1, 2})
            for (int n : {2, 2100})
                for (bool idle : {false, true}) {
                    Rig r(2, n, k, false);
                    if (idle)
                        r.pulse(99, T, 1, -1, reverse);
                    for (int i = 0; i < k + 2; ++i) {
                        r.pulse(100 + i, 3000000000LL + i * T, 1, -1, reverse);
                        auto s = r.host->normalizerSnapshot();
                        check(s.physicalDistinctObserved == unsigned(i + 1 + idle) &&
                                  s.countBoundaryResets == unsigned(n == 2 && i == k + 1) &&
                                  s.operationalControlFiltered ==
                                      unsigned(std::min(i + 1, k) + (idle && k)) &&
                                  s.timeoutBoundaryResets == unsigned(idle),
                              "A05");
                    }
                }
    std::cout << "A05 PASS 24 anchor/order/K/N/idle cases" << std::endl;
    int cases = 0;
    for (bool edge : {false, true})
        for (int miss : {1, 1500, 2100})
            for (Time pause : {T, 12 * T}) {
                QTemporaryDir root;
                Rig r(2, 2100, 0, false);
                r.save(root.path());
                std::vector<int> seq[4][2];
                for (int k = 1; k <= 4200; ++k) {

                    if (k == 2101 && pause > T)
                        r.host->pollPhysicalRoundTimeout(2100 * T + pause);
                    if (r.host->cardDepth(1) > 150)
                        waitFor([&] { return r.host->cardDepth(1) < 60; });
                    for (int c = 0; c < 4; ++c) {
                        if (!c && k == miss)
                            continue;
                        Time t = k * T + (k > 2100 ? pause - T : 0) + c * 30000;
                        int wire = maskTriggerSeq(32740 + k + (c >= 2) - (!c && edge && k > miss));
                        seq[c][(k - 1) / 2100].push_back(wire);
                        r.feed({t, t, c, wire});
                    }
                }
                r.finish();
                auto s = r.host->normalizerSnapshot();
                check(s.countBoundaryResets == 2 && !r.errors &&
                          !r.host->sequenceSkewSnapshot().unresolvedFrames,
                      "A06 boundaries");
                for (int c = 0; c < 4; ++c)
                    for (int ch = 0; ch < 2; ++ch)
                        for (int j = 0; j < 2; ++j)
                            verify(root.path(), c, ch, seq[c][j], 2, 3 * j);
                ++cases;
                std::cout << "A06 " << (edge ? "edge" : "transport") << " miss=" << miss
                          << " interval=" << pause / 1000000 << " totals=" << seq[0][0].size() << "/"
                          << seq[0][1].size() << " others=2100/2100 R2=2101" << std::endl;
            }
    Rig r(2, 2, 1, false);
    r.pulse(1, T);
    check(!r.host->stageRoundPolicy({3, 2, false, 2., 9}), "A06 pending");
    for (int k = 2; k <= 8; ++k)
        r.pulse(k, k * T);
    auto s = r.host->normalizerSnapshot();
    check(s.countBoundaryResets == 2 && s.operationalControlFiltered == 3 && s.policy.revision == 9,
          "A06 adoption");
    std::cout << "A06 PASS " << cases << "/12 + staged K/N" << std::endl;
}
static Frame testFrame(int card, int seq, Time t, Time end, uint64_t id, bool complete = true) {
    auto f = std::make_shared<CardFrame>();
    f->measurementSession = 1;
    f->card = card;
    f->trigger = seq;
    f->first = t;
    f->closed = end;
    f->firstIngressId = id;
    f->bytes.resize(16);
    f->complete = complete;
    return f;
}
void life() {
    {
        Rig r(2);
        std::vector<int> sent;
        r.host->onPushSync = [&](int s) { sent.push_back(s); };
        for (int i = 0; i < 14; ++i)
            for (int c = 0; c < 4; ++c)
                if (i != 4 || c)
                    r.feed({T * (i + 1), T * (i + 1), c, 100 + i - (!c && i > 4)});
        check(sent == std::vector<int>({100, 101, 102, 103}) && r.alerts == 1, "104/105");
        r.begin();
        sent.clear();
        for (int i = 1; i <= 12; ++i)
            r.pulse(i, T * i, 0, i == 4 ? 0 : -1, i % 2);
        check(!r.host->sequenceSkewSnapshot().detected && sent.size() == 11 && sent[3] == 5, "transport");
        r.begin();
        sent.clear();
        for (int i = 1; i <= 8; ++i)
            for (int c = 0; c < 4; ++c) {
                auto t = T * (i + (c == 3 && i == 4));
                r.feed({t, t, c, i});
            }
        check(!r.host->sequenceSkewSnapshot().detected && sent.size() == 8, "jitter");
        r.begin();
        sent.clear();
        for (int i = 1; i <= 3; ++i)
            r.pulse(i, i * T, 1, 3);
        r.host->pollPhysicalRoundTimeout(6 * T);
        check(r.alerts == 2 && !r.host->sequenceSkewSnapshot().cardObserved[3], "offline tail");
        r.begin();
        sent.clear();
        for (int i = 1; i <= 12; ++i)
            for (int c = 0; c < 4; ++c) {
                auto t = T * (i + (c == 3 && i > 3));
                r.feed({t, t, c, i});
            }
        check(sent.size() <= 3, "persistent delay");
        std::cout << "A04 PASS 104/105 blocked, transport, jitter, order, backlog, 3-card tail" << std::endl;
    }
    for (int n : {1, 2, 3, 820}) {
        QTemporaryDir root;
        Rig r(7500);
        r.save(root.path());
        for (int i = 1; i <= n; ++i) {
            if (r.host->cardDepth(0) > 128)
                waitFor([&] { return r.host->cardDepth(0) < 64; });
            r.pulse(i, i * T, 1);
        }
        r.finish();
        check(!r.errors && !r.host->hasPendingSyncAdmission(), "STOP");
        for (int c = 1; c <= 4; ++c)
            for (auto ch : {"A", "B"})
                check(QFileInfo(root.filePath(QString("Card%1_Ch%2_000.dat").arg(c).arg(ch))).size() ==
                          15000 * n,
                      "short bytes");
        r.plan->end = 0;
        r.begin();
        r.pulse(10, T);
        r.pulse(11, 2 * T);
        check(!r.host->sequenceSkewSnapshot().detected && r.host->sequenceSkewSnapshot().replayedGroups == 2,
              "restart");
    }
    for (bool late : {false, true}) {
        QTemporaryDir root;
        Rig r(2);
        r.save(root.path());
        r.pulse(1, T);
        Time cutoff = T + 2000000000LL;
        r.host->assemblyStarted(0, 1, 900, T * 2, 2);
        check(r.host->pollPhysicalRoundTimeout(cutoff), "tail boundary");
        r.host->card(testFrame(0, 2, 2 * T, cutoff + (late ? 110000000 : 1000), 900));
        r.finish();
        check(QDir(root.filePath("_late")).exists() == late, "tail evidence");
    }
    std::cout << "A07 PASS 1/2/3/820 STOP restart, 12300000 B/channel, exact tails inside/outside grace"
              << std::endl;
    {
        QTemporaryDir a, b;
        Rig r(2);
        r.pulse(10, T);
        r.save(a.path());
        r.pulse(11, 2 * T);
        r.host->endSession(false);
        r.feed({3 * T, 3 * T, 0, 12});
        r.save(b.path());
        r.pulse(13, 4 * T);
        r.host->card(testFrame(0, 9, 5 * T, 5 * T, 999));
        r.finish();
        check(QFileInfo(a.filePath("Card1_ChA_000.dat")).size() == 8 &&
                  QFileInfo(b.filePath("Card1_ChA_000.dat")).size() == 4,
              "request fence");
        QDir d(b.filePath("_unresolved/session-1/request-2"));
        check(d.entryList({"*.dat"}).size() == 2 &&
                  QFileInfo(d.filePath("unresolved_manifest.jsonl")).size() > 0,
              "manifest");
        check(!r.host->hasPendingSyncAdmission(), "residual");
    }
    for (bool fault : {false, true}) {
        QTemporaryDir a;
        Rig r(2);
        QFile file(a.filePath("file"));
        check(file.open(QIODevice::WriteOnly), "fixture");
        file.close();
        r.save(fault ? a.path() : file.fileName() + "/unavailable");
        if (fault)
            r.disk[0]->setWriteFaultForTest(1);
        r.pulse(1, T);
        r.finish();
        check(r.errors > 0, "writer failure");
    }
    std::cout << "A08 PASS request fences, unresolved, directory/write failure, STOP fail/success"
              << std::endl;
    for (int n : {1, 2, 4})
        for (Time period : {T, T / 5}) {
            Rig r(2, 10, 0, true, n);
            r.plan->ack = 0;
            for (int j = 0; j < 8; ++j)
                r.pulse(32765 + j, (j + 1) * period);
            auto s = r.host->sequenceSkewSnapshot();
            check(r.host->normalizerSnapshot().physicalDistinctObserved == 8 &&
                      (n == 1 || (s.trustedPeriodNs == period &&
                                  s.periodSource == PeriodSource::ExternalInferred && !s.detected)),
                  "period");
        }
    {
        Rig r(2);
        r.plan->ack = 0;
        r.pulse(1000, T);
        r.host->pollPhysicalRoundTimeout(T + 250000001);
        check(r.host->sequenceSkewSnapshot().droppedUnconfirmedTimeoutGroups == 1, "unknown period");
        auto f = testFrame(0, 1001, 2 * T, 2 * T, 900, false);
        r.host->card(f);
        r.host->card(f);
        check(r.host->normalizerSnapshot().physicalDistinctObserved == 2, "partial/duplicate");
        r.pulse(1, 3 * T);
        r.host->endSession();
        check(!r.host->hasPendingSyncAdmission(), "reset");
    }
    {
        Rig r(2);
        std::vector<Frame> buffered;
        for (int card = 0; card < 4; ++card) {
            r.host->assemblyStarted(card, r.session, 900 + card, T, 123);
            buffered.push_back(testFrame(card, 123, T, T, 900 + card));
        }
        r.begin();
        for (auto &frame : buffered)
            r.host->card(frame);
        r.host->sync(123, buffered, true);
        check(!r.host->sequenceSkewSnapshot().sourceCandidates &&
                  !r.host->normalizerSnapshot().physicalDistinctObserved && !r.host->hasPendingSyncAdmission(),
              "stale startup buffers crossed measurement session");
        r.pulse(1, 2 * T);
        r.pulse(2, 3 * T);
        check(r.host->sequenceSkewSnapshot().replayedGroups == 2, "fresh startup after stale buffers");
    }
    std::cout << "A09 PASS 1/2/4 cards wrap, external 40/200 Hz, unknown, reset, duplicate, partial, stale startup"
              << std::endl;
    {
        Rig r(2, 100, 0, true, 4, 1);
        r.plan->ack = 0;
        for (int i = 1; i <= 4; ++i)
            r.pulse(i, T * i);
        check(r.host->sequenceSkewSnapshot().syncEvictedFrames > 0, "queue pressure");
        r.pulse(5, 5 * T, 1);
        r.pulse(6, 6 * T, 1);
        r.pulse(7, 7 * T, 1);
        r.pulse(8, 8 * T, 1);
        check(r.host->sequenceSkewSnapshot().detected, "skew after publish");
        r.begin();
        r.plan->ack = 1;
        r.pulse(1, T);
        r.pulse(2, 2 * T);
        auto s = r.host->sequenceSkewSnapshot();
        check(!s.detected && s.replayedGroups == 2, "clean session");
        r.host->requestStop();
        check(!r.host->hasPendingSyncAdmission(), "stop listener");
    }
    std::cout << "A10 PASS replay pressure, queued then skew, fresh session, listener stop" << std::endl;
}
#include "v4_replay.inc"
#include "v4_1_replay.inc"
int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);
    try {
        if(argc>1 && (!strncmp(argv[1],"r0",2) || !strcmp(argv[1],"r10") || !strcmp(argv[1],"r11"))) return v41::run(argv[1],argc>2?argv[2]:"");
        if(argc>1 && strlen(argv[1])>1) return runV4(argv[1]);
        Trace normal, skew;
        bool real = loadTrace(normal, skew);
        std::string arg = argc > 1 ? argv[1] : "";
        if (arg.empty() || arg == "1")
            replay(skew, true, real);
        if (arg.empty() || arg == "2")
            replay(normal, false, real);
        if (arg.empty() || arg == "3")
            inject(normal);
        if (arg.empty() || arg == "6")
            boundaries();
        if (arg.empty() || arg == "4")
            life();
        waitFor([] { return scan::finishReports(); });
        return 0;
    } catch (const std::exception &e) {
        std::cerr << "FAIL " << e.what() << std::endl;
        scan::finishReports();
        return 1;
    }
}
