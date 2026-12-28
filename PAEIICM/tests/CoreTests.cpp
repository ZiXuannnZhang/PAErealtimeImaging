#include "FpgaController.h"
#include <algorithm>
#include <chrono>
#include <iostream>
#include <iomanip>
#include <limits>
#include <memory>
#include <stdexcept>
#include <thread>

using namespace paf8;
using namespace std::chrono_literals;
using State = ControllerState;
using Clock = std::chrono::steady_clock;
using Paf8Protocol::compile;

namespace
{
#define REQUIRE(expr)                                                                                                  \
    do                                                                                                                 \
    {                                                                                                                  \
        if (!(expr))                                                                                                   \
            throw std::runtime_error(std::string("line ") + std::to_string(__LINE__) + ": " #expr);                    \
    } while (false)

template <class F> void eventually(F ready, int line)
{
    auto deadline = Clock::now() + 5s;
    while (!ready())
    {
        if (Clock::now() > deadline)
            throw std::runtime_error("timeout at line " + std::to_string(line));
        std::this_thread::sleep_for(2ms);
    }
}
#define WAIT(expr) eventually([&] { return (expr); }, __LINE__)

template <class F> void mustFail(F operation)
{
    try
    {
        operation();
    }
    catch (const std::exception &error)
    {
        REQUIRE(*error.what());
        return;
    }
    throw std::runtime_error("invalid input was accepted");
}

ControlConfig golden()
{
    ControlConfig c;
    c.switches.laser = false;
    c.motor = {4, 5, true};
    c.channels[0] = {false, 500000, .06, .04};
    c.channels[7] = {false, 500000, .10, .20};
    return c;
}

struct Rig
{
    std::shared_ptr<SimulatedPaf8Firmware> board = std::make_shared<SimulatedPaf8Firmware>();
    explicit Rig(int poll = 50) : ctl(board, poll, 150) {}
    FpgaController ctl;
    State state()
    {
        return ctl.snapshot().state;
    }
    void connect(State target = State::ConnectedIdle)
    {
        REQUIRE(ctl.connectAsync("COM3"));
        WAIT(state() == target);
    }
    void start(Compiled plan = compile(golden(), 42))
    {
        REQUIRE(ctl.startRun(plan));
        WAIT(state() == State::Running);
        const auto s = ctl.snapshot();
        REQUIRE(s.hasPlanSummary && s.plannedFinite == (plan.groups > 0));
        REQUIRE(s.plannedSequenceEnd == plan.sequenceEnd);
        for (int g = 0; g < 8; ++g)
        {
            REQUIRE(s.plannedActive[g] == (plan.pulses[g].period != 0));
            REQUIRE(s.plannedCounts[g] == plan.pulses[g].count);
        }
    }
    int sent(int cmd)
    {
        auto frames = board->frames();
        return std::count_if(frames.begin(), frames.end(), [cmd](const Bytes &f) { return f.at(1) == cmd; });
    }
};

void finalFrame()
{
    Rig r(1000);
    r.connect();
    r.start();
    auto s = r.board->status();
    s.counts[7] = 412;
    r.board->setStatus(s);
    WAIT(r.ctl.snapshot().report && r.ctl.snapshot().report->counts[7] == 412);
    const auto before = r.ctl.snapshot();
    const auto polls = r.sent(0x24);
    s.counts[7] = 421;
    r.board->setStatus(s);
    REQUIRE(r.ctl.stopRun());
    WAIT(r.state() == State::ConnectedIdle);
    const auto v = r.ctl.snapshot();
    const auto frames = r.board->frames();
    REQUIRE(r.sent(0x24) == polls + 1 && frames.at(frames.size() - 2)[1] == 0x23);
    REQUIRE(v.report && !v.stale && v.report->state == 0 && v.report->runId == 42);
    REQUIRE(v.receivedAt > before.receivedAt && v.report->counts[7] == 421);
    REQUIRE(Paf8Protocol::check(0x24, v.raw).counts[7] == 421);
    WAIT(r.sent(0x24) > polls + 1);
    REQUIRE(r.ctl.snapshot().raw == v.raw);
}

void drainConfirmation()
{
    for (int count : {0, 1, 2, 6}) {
        Rig r(1000);
        r.board->minorVersion = 8;
        r.connect();
        auto config = golden();
        config.switches.motor = false;
        config.channels[7] = {true, 40, 10000, 160};
        auto plan = compile(config, 42);
        REQUIRE(plan.pulses[7].width == 500000);
        r.start(plan);
        auto run = std::atomic_load(&currentScan);
        const int polls = r.sent(0x24);
        r.board->setStopDrainBusyReplies(count);
        REQUIRE(r.ctl.stopRun());
        if (count == 6) {
            WAIT(r.sent(0x24) >= polls + 2);
            REQUIRE(r.state() == State::Stopping && run && !run->end);
        }
        WAIT(r.state() == State::ConnectedIdle);
        REQUIRE(r.sent(0x23) == 1 && r.sent(0x24) == polls + count + 1);
        REQUIRE(run && run->end && r.ctl.snapshot().report && r.ctl.snapshot().report->quiescent);
        std::cout << "busy=" << count << " STOP=" << r.sent(0x23)
                  << " STATUS=" << r.sent(0x24)-polls << " ConnectedIdle ";
    }
    for (int mode : {0, 1, 2, 3}) {
        Rig r(1000);
        r.connect();
        if (mode != 3) r.start();
        r.board->setStopDrainBusyReplies(10000);
        auto start = Clock::now();
        REQUIRE(r.ctl.stopRun());
        WAIT(r.sent(0x23) == 1);
        if (mode == 1) {
            r.board->rejectNext(0x23, 4);
            auto s = r.board->status();
            s.fault = 1;
            r.board->setStatus(s);
        }
        if (mode == 2) r.board->offline = true;
        WAIT(r.state() == State::Uncertain);
        auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now()-start);
        if (mode == 0 || mode == 3) {
            REQUIRE(elapsed >= (mode == 3 ? 1000ms : 101ms) && elapsed < 1600ms);
            REQUIRE(r.sent(0x23) == 1);
        }
        std::cout << "Uncertain(mode=" << mode << ",ms=" << elapsed.count() << ") ";
    }
}

void stopBoundaries()
{
    for (int cmd : {0x21, 0x25, 0x22})
    {
        Rig r(1000);
        r.connect();
        r.start();
        REQUIRE(!r.ctl.snapshot().report);
        auto s = r.board->status();
        s.counts[7] = 421;
        r.board->setStatus(s);
        REQUIRE(r.ctl.stopRun());
        WAIT(r.state() == State::ConnectedIdle);
        REQUIRE(r.ctl.snapshot().report && r.ctl.snapshot().report->counts[7] == 421);
        const int before = r.sent(cmd);
        r.board->delayNext(cmd, 850);
        REQUIRE(r.ctl.startRun(compile(golden(), 43)));
        WAIT(r.sent(cmd) > before);
        s = r.board->status();
        auto starting = r.ctl.snapshot();
        REQUIRE(!starting.hasPlanSummary && !starting.report && !starting.plannedFinite && !starting.plannedSequenceEnd);
        REQUIRE((starting.plannedActive == std::array<uint8_t, 8>{}));
        REQUIRE((starting.plannedCounts == std::array<uint32_t, 8>{}));
        REQUIRE(s.runId == 43 && r.state() == State::Starting);
        s.counts[7] = 421; // Even a matching final runId is insufficient.
        r.board->setStatus(s);
        REQUIRE(r.ctl.stopRun());
        WAIT(r.state() == State::ConnectedIdle);
        auto v = r.ctl.snapshot();
        REQUIRE(!v.hasPlanSummary && !v.report && v.raw.empty() && v.message.find("最终计数未确认") != std::string::npos);
    }
    for (int mode = 0; mode < 6; ++mode)
    {
        Rig r(1000);
        Status s{2, 0, false, 42, {}};
        s.counts[7] = 88;
        r.board->setStatus(s);
        r.connect(State::Running);
        REQUIRE(!r.ctl.snapshot().hasPlanSummary && r.ctl.snapshot().takeover);
        s.counts[7] = 999;
        if (mode == 0) ++s.runId;
        if (mode == 1) r.board->shortenNext(0x24);
        if (mode == 2) r.board->rejectNext(0x23, 4);
        r.board->setStatus(s);
        auto intent = mode == 3 ? StopIntent::DisconnectAfter :
                      mode == 4 ? StopIntent::CloseAppAfter : StopIntent::KeepConnected;
        REQUIRE(r.ctl.stopRun(intent));
        bool disconnected = mode == 1 || mode == 3 || mode == 4;
        WAIT(r.state() == (disconnected ? State::Disconnected : State::ConnectedIdle));
        auto v = r.ctl.snapshot();
        REQUIRE(v.report && v.report->counts[7] == (mode <= 1 ? 88u : 999u));
        REQUIRE(v.stale == disconnected && v.closeReady == (mode == 4));
        if (mode <= 1) REQUIRE(v.message.find("停机终值未确认") != std::string::npos);
        if (mode == 1 || mode == 2) REQUIRE(r.sent(0x23) == 2);
    }
    Rig done;
    done.connect();
    done.start();
    done.board->advance(10000);
    WAIT(done.state() == State::ConnectedIdle);
    REQUIRE(done.ctl.snapshot().hasPlanSummary && done.ctl.snapshot().plannedCounts[0] == 5);
    auto raw = done.ctl.snapshot().raw;
    REQUIRE(Paf8Protocol::check(0x24, raw).state == 3 && done.ctl.stopRun());
    WAIT(done.state() == State::ConnectedIdle);
    REQUIRE(done.ctl.snapshot().raw == raw);
}

void buzzer()
{
    Rig r(1000);
    r.ctl.setBuzzerAlertOnly(true);
    r.connect();
    WAIT(r.ctl.snapshot().buzzerMessage.find("v6.8") != std::string::npos);
    REQUIRE(!r.sent(0x27));
    REQUIRE(r.ctl.stopRun(StopIntent::DisconnectAfter));
    WAIT(r.state() == State::Disconnected);
    r.board->minorVersion = 8;
    r.connect();
    WAIT(r.sent(0x27) == 1);
    REQUIRE(r.board->frames().back() == Paf8Protocol::frame(0x27, {1}));
    r.start();
    WAIT(r.ctl.snapshot().report);
    auto raw = r.ctl.snapshot().raw;
    r.board->delayNext(0x27, 150);
    r.ctl.setBuzzerAlertOnly(false);
    WAIT(r.sent(0x27) == 2);
    for (int i = 0; i < 21; ++i) r.ctl.setBuzzerAlertOnly(i % 2 == 0);
    WAIT(r.sent(0x27) == 3);
    REQUIRE(r.board->frames().back() == Paf8Protocol::frame(0x27, {1}));
    REQUIRE(r.ctl.snapshot().raw == raw);
    r.board->rejectNext(0x27, 1);
    r.ctl.setBuzzerAlertOnly(false);
    WAIT(r.ctl.snapshot().buzzerMessage.find("未确认") != std::string::npos);
    REQUIRE(r.state() == State::Running && r.sent(0x23) == 1 && r.ctl.snapshot().raw == raw && r.board->buzzerAlertOnly);
    r.ctl.setBuzzerAlertOnly(false);
    WAIT(r.sent(0x27) == 5 && !r.board->buzzerAlertOnly);
    REQUIRE(r.state() == State::Running && r.ctl.snapshot().raw == raw);
    r.board->rejectNext(0x27, 3);
    r.ctl.setBuzzerAlertOnly(true);
    WAIT(r.ctl.snapshot().buzzerMessage.find("不支持") != std::string::npos);
    REQUIRE(r.state() == State::Running && r.sent(0x23) == 1 && r.ctl.snapshot().raw == raw);
    const auto latchedRev = r.ctl.snapshot().buzzerRevision;
    r.ctl.setBuzzerAlertOnly(false);
    WAIT(r.ctl.snapshot().buzzerRevision > latchedRev);
    REQUIRE(r.sent(0x27) == 6 && r.ctl.snapshot().buzzerMessage.find("不支持") != std::string::npos);
    REQUIRE(r.ctl.stopRun(StopIntent::DisconnectAfter));
    WAIT(r.state() == State::Disconnected);
    r.connect();
    WAIT(r.sent(0x27) == 7);
    r.start();
    r.board->delayNext(0x27, 880);
    r.ctl.setBuzzerAlertOnly(true);
    WAIT(r.sent(0x27) == 8);
    auto t = Clock::now();
    REQUIRE(r.ctl.stopRun());
    WAIT(r.state() == State::ConnectedIdle);
    REQUIRE(r.board->lastStop() - t < 500ms);

    Rig optional(1000);
    optional.board->minorVersion = 8;
    optional.connect();
    WAIT(optional.ctl.snapshot().buzzerRevision == 1);
    optional.start();
    optional.board->shortenNext(0x27);
    optional.ctl.setBuzzerAlertOnly(true);
    WAIT(optional.ctl.snapshot().buzzerMessage.find("未确认") != std::string::npos);
    REQUIRE(optional.state() == State::Running && !optional.sent(0x23));
    optional.board->dropNext(0x27);
    optional.ctl.setBuzzerAlertOnly(false);
    WAIT(optional.state() == State::ConnectedIdle);
    REQUIRE(optional.sent(0x23) == 1 && !optional.ctl.snapshot().report);

    Rig busy(50);
    busy.board->minorVersion = 8;
    busy.board->setStatus({2, 0, false, 66, {}});
    busy.connect(State::Running);
    WAIT(busy.sent(0x27) == 1);
    const auto deadline = Clock::now() + 1s;
    for (int i = 0; busy.sent(0x24) < 3 && Clock::now() < deadline; ++i)
    {
        busy.ctl.setBuzzerAlertOnly(i % 2 == 0);
        std::this_thread::sleep_for(5ms);
    }
    REQUIRE(busy.sent(0x24) >= 3 && busy.state() == State::Running);
    REQUIRE(busy.ctl.stopRun());
    WAIT(busy.state() == State::ConnectedIdle);
}

void handshake()
{
    for (int fault = 0; fault < 3; ++fault)
    {
        Rig r;
        if (fault == 0)
            r.board->busy = true;
        if (fault == 1)
            r.board->wrongVersion = true;
        if (fault == 2)
            r.board->shortenNext(0x24);
        r.connect(State::Disconnected);
        REQUIRE(!r.board->isOpen());
        REQUIRE(r.ctl.snapshot().message.find("COM3") != std::string::npos);
    }
    Rig slow;
    slow.board->delayNext(0x20, 180);
    REQUIRE(slow.ctl.connectAsync("COM3"));
    WAIT(slow.sent(0x20) == 1);
    REQUIRE(slow.state() == State::Connecting);
    REQUIRE(!slow.ctl.connectAsync("COM4"));
    REQUIRE(slow.ctl.stopRun(StopIntent::CloseAppAfter));
    WAIT(slow.ctl.snapshot().closeReady);
    std::this_thread::sleep_for(220ms);
    REQUIRE(slow.state() == State::Disconnected && !slow.board->isOpen());

    Rig abortConnect;
    abortConnect.board->delayNext(0x20, 300);
    REQUIRE(abortConnect.ctl.connectAsync("COM3"));
    WAIT(abortConnect.sent(0x20) == 1);
    REQUIRE(abortConnect.state() == State::Connecting);
    abortConnect.board->offline = true;
    REQUIRE(abortConnect.ctl.stopRun(StopIntent::KeepConnected));
    WAIT(abortConnect.state() == State::Disconnected);
    std::this_thread::sleep_for(100ms);
    REQUIRE(abortConnect.state() == State::Disconnected && !abortConnect.board->isOpen() &&
            abortConnect.sent(0x23) == 0);

    Rig r;
    r.connect();
    REQUIRE(r.ctl.stopRun(StopIntent::DisconnectAfter));
    WAIT(r.state() == State::Disconnected);
    REQUIRE(!r.board->isOpen());
    r.connect();
    r.board->offline = true;
    WAIT(r.state() == State::Disconnected);
    REQUIRE(!r.board->isOpen());
}

void frequencies()
{
    auto c = ControlConfig::makeDefault();
    c.channels[0].frequencyHz = 20;
    c.channels[7].frequencyHz = 25;
    c.channels[4].frequencyHz = 100;
    c.channels[6].frequencyHz = 200;
    auto expect = [&](unsigned motor, unsigned daq) {
        auto p = compile(c, 1);
        REQUIRE(p.cycleTicks == motor && p.pulses[7].period == daq);
        REQUIRE(p.pulses[3].period == 5000000 && !p.pulses[5].period);
    };
    expect(2500000, 2000000);
    c.channels[4].frequencyHz = 300;
    expect(2500000, 2000000);
    c.switches.laser2 = true;
    mustFail([&] { compile(c, 1); });
}

void vectorTest()
{
    // Hand-derived sparse payloads, including zero padding and disabled slots.
    Bytes config(251), aux(13), motion(62);
    config[0] = 0x81;
    config[1] = 0; // CW initial DIR is low
    config[3] = aux[0] = motion[0] = 42;
    config[7] = 2;
    config[11] = 25;
    config[15] = 3;
    config[19] = 2;
    config[23] = 5;
    config[123] = 100;
    config[127] = 5;
    config[131] = 10;
    config[135] = 2;
    for (int i : {143, 155, 171, 183, 199, 211, 227, 239})
        config[i] = 1;
    motion[4] = 255;
    motion[17] = 1;
    motion[38] = 103;
    motion[46] = 200;
    motion[54] = 4;
    motion[58] = 22;
    auto p = compile(golden(), 42);
    REQUIRE(p.config == config && p.aux == aux && p.motion == motion);
    REQUIRE(p.pulses[0].period == 25 && p.groupSize == 4 && p.groupGap == 22);
    REQUIRE(p.sequenceEnd == 200 && p.scanDuration == 103);
    for (bool enabled : {true, false}) for (bool cw : {true, false}) {
        auto c = golden();
        c.switches.motor = enabled; c.motor.clockwise = cw;
        auto other = compile(c, 42);
        REQUIRE(other.clockwise == (enabled && cw));
        REQUIRE(other.config[1] == static_cast<uint8_t>(enabled && !cw));
        if (enabled) {
            auto expected = config;
            expected[1] = other.config[1];
            REQUIRE(other.config == expected && other.motion == motion && other.aux == aux && other.start == p.start);
        }
    }
    Rig r;
    r.connect();
    r.start(p);
    r.board->advance(200);
    WAIT(r.state() == State::ConnectedIdle);
    auto verify = [&](int g, std::vector<uint64_t> expected) {
        REQUIRE(p.pulses[g].count == expected.size());
        for (size_t i = 0; i < expected.size(); ++i)
            REQUIRE(p.edge(g, i) == expected[i]);
        REQUIRE(r.board->edges(g) == expected);
        auto report = r.ctl.snapshot().report;
        REQUIRE(report && report->state == 3 && report->counts[g] == expected.size());
    };
    verify(0, {2, 27, 52, 77, 102});
    verify(7, {10, 110});
    std::cout << "STEP=2,27,52,77,102 DAQ=10,110 end=200 gap=22 duration=103 counts=5/2\n";
}

void continuous()
{
    auto c = golden();
    c.motor.totalSteps = 0;
    auto p = compile(c, 40);
    REQUIRE(p.pulses[0].count == 0 && p.pulses[7].count == 0);
    Rig r;
    r.connect();
    r.start(p);
    r.board->advance(420);
    auto s = r.board->status();
    REQUIRE(s.state == 2 && s.counts[0] == 17 && s.counts[7] == 5);
    s.counts[0] = UINT32_MAX;
    r.board->setStatus(s);
    WAIT(r.ctl.snapshot().report && r.ctl.snapshot().report->counts[0] == UINT32_MAX);
    REQUIRE(r.state() == State::Running);
    REQUIRE(r.ctl.stopRun());
    WAIT(r.state() == State::ConnectedIdle);
    r.start();
    REQUIRE(r.ctl.stopRun(StopIntent::DisconnectAfter));
    WAIT(r.state() == State::Disconnected);
    REQUIRE(r.sent(0x23) == 2 && r.board->status().state == 0 && !r.board->isOpen());
}

void interruption()
{
    for (int cmd : {0x21, 0x26, 0x25, 0x24})
    {
        Rig r;
        r.connect();
        if (cmd == 0x24)
            r.start();
        auto before = r.sent(cmd);
        r.board->delayNext(cmd, 880);
        if (cmd != 0x24)
            REQUIRE(r.ctl.startRun(compile(golden(), 42)));
        WAIT(r.sent(cmd) > before);
        auto t = Clock::now();
        REQUIRE(r.ctl.stopRun());
        WAIT(r.state() == State::ConnectedIdle);
        auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(r.board->lastStop() - t).count();
        std::cout << "interrupt cmd=" << cmd << " STOP latency=" << ms << " ms\n";
        REQUIRE(ms >= 0 && ms < 500);
        REQUIRE(r.sent(0x22) == (cmd == 0x24 ? 1 : 0));
        REQUIRE(r.sent(0x23) == 1 && r.board->status().state == 0);
    }
    Rig dropped;
    dropped.connect();
    dropped.board->dropNext(0x22);
    dropped.board->dropNext(0x23);
    REQUIRE(dropped.ctl.startRun(compile(golden(), 42)));
    WAIT(dropped.state() == State::ConnectedIdle);
    REQUIRE(!dropped.ctl.snapshot().report && dropped.ctl.snapshot().message.find("本轮启动未确认") != std::string::npos);
    REQUIRE(!dropped.ctl.snapshot().hasPlanSummary);
    REQUIRE(dropped.sent(0x22) == 1 && dropped.sent(0x23) == 1);
    REQUIRE(dropped.board->status().state == 0 && dropped.sent(0x24) >= 4);
    Rig reject;
    reject.connect();
    reject.board->rejectNext(0x25, 7);
    REQUIRE(reject.ctl.startRun(compile(golden(), 42)));
    WAIT(reject.state() == State::ConnectedIdle);
    REQUIRE(!reject.ctl.snapshot().hasPlanSummary && !reject.ctl.snapshot().report);
    REQUIRE(reject.sent(0x22) == 0 && reject.board->status().state == 0);
}

void recovery()
{
    Rig armed;
    armed.board->setStatus({1, 0, true, 9, {}});
    armed.connect();
    REQUIRE(armed.sent(0x23) == 1 && armed.board->status().state == 0);
    Rig fault;
    fault.board->setStatus({4, 1, false, 11, {}});
    fault.connect(State::Uncertain);
    REQUIRE(!fault.ctl.startRun(compile(golden(), 42)));
    REQUIRE(fault.ctl.stopRun());
    WAIT(fault.state() != State::Stopping);
    REQUIRE(fault.board->status().state == 0 && fault.state() != State::Uncertain);

    Rig r;
    r.board->setStatus({2, 0, false, 55, {}});
    r.connect(State::Running);
    REQUIRE(r.ctl.snapshot().activeRunId == 55);
    REQUIRE(!r.ctl.startRun(compile(golden(), 42)));
    r.board->offline = true;
    REQUIRE(r.ctl.stopRun(StopIntent::CloseAppAfter));
    WAIT(r.state() == State::Uncertain);
    REQUIRE(!r.ctl.snapshot().closeReady && !r.board->isOpen());
    REQUIRE(!r.ctl.connectAsync("COM4"));
    REQUIRE(r.ctl.snapshot().port == "COM3" && r.ctl.snapshot().activeRunId == 55);
    r.board->offline = false;
    REQUIRE(!r.ctl.stopRun(StopIntent::CloseAppAfter));
    REQUIRE(r.ctl.stopRun());
    WAIT(r.state() == State::Disconnected);
    REQUIRE(r.board->status().state == 0 && !r.board->isOpen());

    // A temporary port can open successfully while the board goes missing
    // after receiving STOP. We must stay locked until the original port returns.
    Rig lost;
    lost.board->delayNext(0x23, 300);
    REQUIRE(lost.ctl.stopRun(StopIntent::DirectUnconnected, "COM8"));
    WAIT(lost.sent(0x23) == 1);
    lost.board->offline = true;
    WAIT(lost.state() == State::Uncertain);
    REQUIRE(lost.ctl.snapshot().port == "COM8" && !lost.ctl.connectAsync("COM9"));
    lost.board->offline = false;
    REQUIRE(lost.ctl.stopRun());
    WAIT(lost.state() == State::Disconnected);
    REQUIRE(lost.board->port() == "COM8" && !lost.board->isOpen());

    Rig direct;
    direct.board->busy = true;
    REQUIRE(direct.ctl.stopRun(StopIntent::DirectUnconnected, "COM8"));
    WAIT(direct.state() == State::Disconnected);
    REQUIRE(direct.sent(0x23) == 0);
    direct.board->busy = false;
    direct.board->setStatus({2, 0, false, 7, {}});
    REQUIRE(direct.ctl.stopRun(StopIntent::DirectUnconnected, "COM8"));
    WAIT(direct.state() == State::Disconnected);
    REQUIRE(direct.sent(0x20) == 0 && direct.sent(0x23) == 1 && direct.sent(0x24) == 1);
    REQUIRE(!direct.board->isOpen() && direct.board->status().state == 0);
}

void telemetry()
{
    for (int fault = 0; fault < 7; ++fault)
    {
        Rig r;
        r.connect();
        r.start();
        Status s{2, 0, false, 42, {11, 22, 33, 44, 55, 66, 77, 88}};
        r.board->setStatus(s);
        WAIT(r.ctl.snapshot().report && r.ctl.snapshot().report->counts == s.counts);
        s.counts.fill(999);
        switch (fault)
        {
        case 0:
            ++s.runId;
            break;
        case 1:
            r.board->shortenNext(0x24);
            break;
        case 2:
            s.state = 4;
            break;
        case 3:
            s.state = 0;
            break;
        case 4:
            s.state = 1;
            break;
        case 5:
            s.fault = 1;
            break;
        case 6:
            r.board->dropNext(0x24);
            break;
        }
        if (fault != 1 && fault != 6)
            r.board->setStatus(s);
        WAIT(r.state() == State::ConnectedIdle);
        auto report = r.ctl.snapshot().report;
        REQUIRE(r.sent(0x23) == 1 && report && report->counts[7] == 88);
        r.board->offline = true;
        WAIT(r.state() == State::Disconnected);
        REQUIRE(r.ctl.snapshot().stale);
    }
}

void boundaries()
{
    auto invalid = [](ControlConfig c) { mustFail([&] { compile(c, 1); }); };
    auto c = golden();
    mustFail([&] { compile(c, 0); });
    c.channels[0].delayUs = .019;
    invalid(c);
    c.channels[0].delayUs = .02;
    c.channels[7].delayUs = 1.9;
    REQUIRE(compile(c, 1).pulses[7].count == 2);
    c.channels[7].delayUs = 1.92;
    invalid(c);
    c = golden();
    c.channels[7].frequencyHz = 100000;
    c.channels[7].delayUs = 4;
    invalid(c);
    c = golden();
    c.motor.stepsPerCycle = 0;
    invalid(c);
    c.motor = {1, 4000000000u, true};
    c.channels[0].frequencyHz = .02;
    invalid(c);
    c.motor.totalSteps = 1000;
    invalid(c); // DAQ count exceeds uint32
    c = golden();
    c.channels[0].delayUs = .46;
    invalid(c);
    c.switches.motor = c.switches.daq = false;
    invalid(c);
    c = golden();
    c.channels[0].widthUs = std::numeric_limits<double>::quiet_NaN();
    invalid(c);
    for (double badHz : {std::numeric_limits<double>::infinity(), std::numeric_limits<double>::quiet_NaN()})
    {
        c = ControlConfig::makeDefault();
        c.channels[4].frequencyHz = badHz;
        bool caughtQ = false;
        try
        {
            compile(c, 1);
        }
        catch (const std::exception &e)
        {
            caughtQ = std::string(e.what()).find("激光 1 Q") != std::string::npos;
        }
        REQUIRE(caughtQ);
    }
    c = ControlConfig::makeDefault();
    c.channels[3].delayUs = 1;
    c.channels[4].delayUs = -2;
    invalid(c);
    c.channels[4].delayUs = -1;
    REQUIRE(compile(c, 1).pulses[4].delay == 0);
    c.switches.laser1 = false;
    invalid(c);
    c = golden();
    c.channels[1].activeLow = c.channels[2].activeLow = true;
    c.motor.clockwise = false;
    c.channels[7].activeLow = true;
    auto p = compile(c, 1);
    REQUIRE(p.config[0] == 0x81 && p.config[1] == 1 && p.config[2] == 0x80);
    c.switches.laser = true;
    c.channels[3] = {false, 400000, .1, 0};
    c.channels[4] = {false, 400000, .1, 1.6};
    p = compile(c, 1);
    REQUIRE(p.pulses[3].count == 1 && p.pulses[4].count == 1);
    using namespace Paf8Protocol;
    auto ack = frame(0xa0, {0x21});
    mustFail([&] { check(0x22, ack); });
    ack.back() ^= 1;
    mustFail([&] { check(0x21, ack); });
    mustFail([&] { check(0x24, {}); });
    REQUIRE(frame(0x23) == Bytes({0x55, 0x23, 0, 0x78}));
    SimulatedPaf8Firmware sim;
    sim.open("COM3");
    std::atomic<bool> cancel{false};
    auto expectReject = [&](int cmd, const Bytes &payload) {
        auto response = sim.exchange(frame(cmd, payload), cancel);
        REQUIRE(response.at(1) == 0xaf && response.at(3) == cmd && response.at(4) != 0);
        mustFail([&] { check(cmd, response); });
    };
    auto wire = compile(golden(), 42);
    auto bad = wire.config;
    bad[15] = 25;
    expectReject(0x21, bad);
    REQUIRE(sim.status().state == 0);
    check(0x21, sim.exchange(frame(0x21, wire.config), cancel));
    wire.aux[4] = 1;
    expectReject(0x26, wire.aux);
    wire.motion[53] = 0x80;
    expectReject(0x25, wire.motion);
    expectReject(0x22, wire.start);
    REQUIRE(sim.status().state == 1);
}
ControlConfig heated()
{
    auto c = ControlConfig::makeDefault();
    c.warmup = {true, 5};
    c.channels[4].delayUs = 0;
    c.motor.totalSteps = 5;
    return c;
}

void versions()
{
    Rig r;
    auto c = heated();
    for (int version : {7, 8, 7})
    {
        r.board->minorVersion = version;
        r.connect();
        REQUIRE(!r.ctl.snapshot().hasPlanSummary && r.ctl.snapshot().firmwareMinor == version);
        c.switches.motor = true;
        r.start(compile(c, 17));
        REQUIRE(r.ctl.stopRun());
        WAIT(r.state() == State::ConnectedIdle);
        c.switches.motor = false;
        auto p = compile(c, 18);
        REQUIRE(p.motion.size() == 54 && !p.config[1] && p.motion[37] == 255 && p.motion[4] == 255);
        int before = r.sent(0x21);
        if (version == 7)
        {
            auto old = r.ctl.snapshot();
            REQUIRE(old.hasPlanSummary && old.report && old.plannedCounts[0] == 5);
            REQUIRE(!r.ctl.startRun(p) && r.sent(0x21) == before);
            auto retained = r.ctl.snapshot();
            REQUIRE(retained.hasPlanSummary && retained.plannedCounts == old.plannedCounts &&
                    retained.plannedActive == old.plannedActive && retained.plannedSequenceEnd == old.plannedSequenceEnd &&
                    retained.raw == old.raw && retained.report && retained.report->runId == 17);
            REQUIRE(r.ctl.snapshot().message.find("BOOT.bin") != std::string::npos);
        }
        else
            r.start(p);
        REQUIRE(r.ctl.stopRun(StopIntent::DisconnectAfter));
        WAIT(r.state() == State::Disconnected);
        REQUIRE(!r.ctl.snapshot().firmwareMinor);
    }
    REQUIRE(r.sent(0x20) == 3);
}

struct Wire
{
    SimulatedPaf8Firmware board;
    Wire()
    {
        board.minorVersion = 8;
        board.open("COM3");
    }
    void send(int cmd, Bytes data = {}, bool reject = false)
    {
        auto r = board.exchange(Paf8Protocol::frame(cmd, data), std::atomic<bool>{false});
        if (reject)
            REQUIRE(r.at(1) == 0xaf && r.at(3) == cmd);
        else
            Paf8Protocol::check(cmd, r);
    }
    void start(const Compiled &p)
    {
        send(0x21, p.config);
        send(0x26, p.aux);
        send(0x25, p.motion);
        send(0x22, p.start);
    }
};

void noMotor()
{
    auto c = heated();
    REQUIRE(compile(c, 1).config[0] == 0x99);
    c.switches.daq = c.switches.laser = false;
    REQUIRE(compile(c, 1).config[0] == 1);
    c.switches.motor = false;
    mustFail([&]{ compile(c, 1); });
    c.switches.laser = true;
    auto p = compile(c, 1);
    REQUIRE(p.config[0] == 0x18 && !p.warmupBoundaryTicks && !p.scanDuration);
    auto reject = [&](int mask, int size, int ret, int minor = 8, int deadline = 1) {
        Wire w;
        w.board.minorVersion = minor;
        auto b = p.config, m = p.motion;
        b[0] = mask;
        for (int i = 0; i < 3; ++i)
            if (mask & (1 << i))
                std::copy_n(b.begin() + 59, 16, b.begin() + 11 + 16 * i);
        m.resize(size, 1);
        m[4] = ret;
        if (deadline <= 0)
        {
            std::fill_n(m.begin() + 46, 8, 0);
            if (deadline < 0)
                m[53] = 128;
        }
        w.send(0x21, b);
        w.send(0x25, m, true);
        w.send(0x22, p.start, true);
        w.board.advance(p.sequenceEnd + 1);
        std::cout << "reject mask=" << mask << " len=" << size << " return=" << ret
                  << " minor=" << minor << " deadline=" << deadline << " ";
        for (int i = 0; i < 3; ++i)
            REQUIRE(w.board.edges(i).empty());
    };
    for (int mask : {0x19, 0x1a, 0x1c})
        reject(mask, 54, 255);
    for (int size : {46, 62, 78})
        reject(0x18, size, 255);
    reject(0x18, 54, 1);
    reject(0x18, 54, 255, 7);
    reject(0x18, 54, 255, 8, 0);
    reject(0x18, 54, 255, 8, -1);
    c.warmup.enabled = false;
    for (bool daq : {false, true})
        for (unsigned n : {10u, 0u})
        {
            Wire w;
            c.switches.daq = daq;
            c.motor = {2, n, true};
            p = compile(c, 2);
            w.start(p);
            w.board.advance(30000000);
            auto s = w.board.status();
            REQUIRE(p.groups == (n ? 5u : 0u) && s.state == (n ? 3 : 2));
            REQUIRE(!s.counts[0] && s.counts[3] == (n ? 5u : 7u) && s.counts[3] == s.counts[4]);
            REQUIRE(s.counts[7] == (daq ? (n ? 5u : 6u) : 0u));
            w.send(0x23);
            REQUIRE(w.board.status().quiescent);
        }
}

void warmup()
{
    for (unsigned hz : {10u, 20u})
        for (unsigned n : {5u, 0u})
        {
            Wire w;
            auto c = heated();
            c.motor.totalSteps = n;
            for (int g : visible)
                c.channels[g].frequencyHz = hz;
            auto p = compile(c, 1);
            constexpr uint64_t b = 250000000;
            const auto period = kClockHz / hz;
            REQUIRE(!p.laserRefTick && p.warmupRequestedTicks == b && p.warmupBoundaryTicks == b);
            REQUIRE(p.sequenceEnd == b + (n ? n : 1) * period);
            REQUIRE(p.pulses[3].count == (n ? hz * 5 + 5 : 0) && p.pulses[4].count == n);
            w.start(p);
            w.board.advance(b - 1);
            REQUIRE(w.board.edges(3).size() == 5 * hz);
            for (int g : {0, 4, 6, 7})
                REQUIRE(w.board.edges(g).empty());
            w.board.advance(5 * period);
            const auto s = w.board.status();
            REQUIRE(s.counts[0] == 5 && s.counts[7] == 5);
            REQUIRE(s.counts[3] == 5 * hz + 5 && s.counts[4] == 5);
            for (int g : {0, 3, 4, 7})
            {
                const auto edges = w.board.edges(g);
                const uint64_t first = g == 3 ? 0 : (g == 4 ? b : b + 5000);
                for (size_t i = 0; i < edges.size(); ++i)
                    REQUIRE(edges[i] == first + i * period);
            }
            w.board.advance(1);
            REQUIRE(w.board.status().state == (n ? 3 : 2));
            w.send(0x23);
            std::cout << hz << "Hz N=" << n << " CLK/Q=" << s.counts[3] << "/" << s.counts[4] << " ";
        }
}

void dualLaser()
{
    auto c = heated();
    c.switches.laser2 = true;
    c.channels[0].frequencyHz = c.channels[7].frequencyHz = 40;
    for (int g : {3, 4, 5, 6})
        c.channels[g].frequencyHz = 20;
    c.channels[4].delayUs = c.channels[6].delayUs = 160;
    for (unsigned shift : {0u, 100u})
        for (unsigned seconds = 0; seconds <= 85; ++seconds)
            for (unsigned n : {4399u, 4400u, 0u})
            {
                c.warmup = {seconds != 0, seconds ? double(seconds) : 5.0};
                c.channels[3].delayUs = shift;
                c.channels[5].delayUs = 25000 + shift;
                c.channels[7].delayUs = 160 + shift;
                c.motor.totalSteps = n;
                const auto p = compile(c, 1);
                const uint64_t b = uint64_t(seconds) * kClockHz + (seconds && shift ? 2500000 : 0);
                REQUIRE(p.warmupBoundaryTicks == b);
                if (seconds == 5 && shift)
                {
                    REQUIRE(b == 252500000 && p.edge(4, 0) == 252513000 && p.edge(6, 0) == 253763000);
                    if (n) std::cout << "B=" << b << " Q1/Q2=" << p.pulses[4].count << "/" << p.pulses[6].count << " ";
                }
                REQUIRE(p.pulses[4].count == (n + 1) / 2 && p.pulses[6].count == n / 2);
                if (n)
                    for (int q : {4, 6})
                        REQUIRE(p.pulses[q - 1].count == b / 2500000 + p.pulses[q].count);
                else
                    for (int g : visible)
                        REQUIRE(!p.pulses[g].count);
                Wire wire;
                wire.start(p);
                if (!n)
                {
                    wire.board.advance(b + 50000); // Interrupt after Q1. Restart must also begin with Q1.
                    REQUIRE(wire.board.edges(4).size() == 1 && wire.board.edges(6).empty());
                    wire.send(0x23);
                    wire.start(p);
                }
                const unsigned shots = n ? n : 4400;
                wire.board.advance(b + shots * 1250000ULL);
                const auto l1 = wire.board.edges(4), l2 = wire.board.edges(6), daq = wire.board.edges(7);
                REQUIRE(l1.size() == (shots + 1) / 2 && l2.size() == shots / 2 && daq.size() == shots);
                size_t i = 0, j = 0;
                for (size_t k = 0; k < shots; ++k)
                {
                    const bool first = j == l2.size() || (i < l1.size() && l1[i] < l2[j]);
                    REQUIRE(first == (k % 2 == 0));
                    REQUIRE((first ? l1[i++] : l2[j++]) == daq[k]);
                    REQUIRE(daq[k] == b + (shift + 160) * kTicksPerUs + k * 1250000ULL);
                }
                REQUIRE(wire.board.status().state == (n ? 3 : 2));
            }
    // 25 ms and 40 ms have a 200 ms common period.
    c.warmup.seconds = 5;
    for (int g : {3, 4, 5, 6})
        c.channels[g].frequencyHz = 25;
    REQUIRE(compile(c, 1).warmupBoundaryTicks == 260000000);
    for (int g : {3, 4, 5, 6})
        c.channels[g].frequencyHz = 20;
    c.warmup.enabled = false;
    std::swap(c.channels[3].delayUs, c.channels[5].delayUs);
    mustFail([&] { compile(c, 1); });
    std::swap(c.channels[3].delayUs, c.channels[5].delayUs);
    c.channels[6].frequencyHz = 19;
    mustFail([&] { compile(c, 1); }); // Unequal Q periods cannot alternate continuously.
    c.motor.totalSteps = 4;
    REQUIRE(compile(c, 1).pulses[6].count == 2);
    c.motor.totalSteps = 4400;
    mustFail([&] { compile(c, 1); });
}

void clkMatrix()
{
    auto c = heated();
    c.motor = {2, 5, true};
    auto p = compile(c, 1);
    REQUIRE(p.groups == 3 && p.pulses[0].count == 5 && p.pulses[7].count == 3);
    REQUIRE(p.pulses[3].count == 53 && p.pulses[4].count == 3);
    for (double bad : {0., -1., 5.01, 86., 100., std::numeric_limits<double>::infinity(),
                       std::numeric_limits<double>::quiet_NaN()})
    {
        c.warmup = {true, bad};
        mustFail([&] { compile(c, 1); });
    }
    c = heated();
    c.warmup = {true, 1};
    c.switches.laser1 = false;
    c.switches.laser2 = true;
    c.channels[5].frequencyHz = c.channels[6].frequencyHz = 1;
    c.channels[5].delayUs = 500000;
    c.motor.totalSteps = 10;
    p = compile(c, 1);
    REQUIRE(p.laserRefTick == 25000000 && p.warmupBoundaryTicks == 75000000);
    REQUIRE(p.pulses[5].count == 2 && p.pulses[6].count == 1 && p.edge(6, 0) == 75005000);
    c.channels[6].delayUs = -100; // Formal CLK at B has Q before B. Skip this pair together.
    mustFail([&] { compile(c, 1); });
    c.motor.totalSteps = 11;
    p = compile(c, 1);
    REQUIRE(p.pulses[5].count == 3 && p.pulses[6].count == 1 && p.edge(6, 0) == 124995000);
    // Ch0 and Ch7 retain their 64-bit delay even when the Q delay still fits in 32 bits.
    c = heated();
    c.warmup.seconds = 85;
    for (int g : {0, 7})
    {
        c.channels[g].frequencyHz = 1.0 / .9;
        c.channels[g].delayUs = 700000;
    }
    p = compile(c, 1);
    Wire wire;
    wire.start(p);
    wire.board.advance(p.sequenceEnd);
    REQUIRE(p.warmupBoundaryTicks == 4275000000ULL);
    for (int g : {0, 7})
        REQUIRE(wire.board.edges(g).at(0) == 4310000000ULL);
    for (int q : {4, 6})
    {
        c = heated();
        c.switches.laser1 = q == 4;
        c.switches.laser2 = q == 6;
        c.warmup.seconds = 85;
        c.channels[q - 1].frequencyHz = c.channels[q].frequencyHz = 1;
        c.channels[q].delayUs = double(UINT32_MAX - 4250000000u) / kTicksPerUs;
        c.motor.totalSteps = 10;
        REQUIRE(compile(c, 1).edge(q, 0) == UINT32_MAX);
        c.channels[q].delayUs += .02;
        mustFail([&] { compile(c, 1); });
        c.channels[q].delayUs = 0;
        c.channels[q - 1].delayUs = 100;
        mustFail([&] { compile(c, 1); }); // B=85.1 s, matching CLK/Q skip to 86.0001 s.
    }
}

void portsAndTimeouts()
{
    REQUIRE(normalizeComPort(" com7 ") == "COM7" && normalizeComPort("COM12") == "COM12");
    for (auto bad : {"", "COM0", "COM07", "COM7-备用", "COM7 · CH340", "LPT1"})
        REQUIRE(normalizeComPort(bad).empty());
    REQUIRE(mergeSerialPorts({}, {}).empty());
    auto list = mergeSerialPorts({{"com12", " 中文串口 (cOm12) "}, {"COM3", ""}, {"LPT1", "x"}},
                                 {"COM12", "COM4", "com3", "COM0"});
    REQUIRE(list.size() == 3 && list[0].port == "COM3" && list[1].port == "COM4");
    REQUIRE(list[2].port == "COM12" && list[2].description == "中文串口");
    auto result = enumerateSerialPorts();
    if (result.ok)
    {
        std::string last;
        for (auto &entry : result.ports)
        {
            REQUIRE(!entry.port.empty() && normalizeComPort(entry.port) == entry.port);
            REQUIRE(last.size() < entry.port.size() || (last.size() == entry.port.size() && last < entry.port));
            last = entry.port;
        }
    }
    else
        REQUIRE(!result.error.empty());
    ReadTimeoutCache cache;
    std::vector<unsigned> calls;
    auto set = [&](unsigned ms) { calls.push_back(ms); };
    for (unsigned ms : {20, 20, 7, 7, 20})
        cache.apply(ms, set);
    cache = {};
    cache.apply(20, set);
    REQUIRE((calls == std::vector<unsigned>{20, 7, 20, 20}));
    mustFail([&] { cache.apply(6, [](unsigned) { throw std::runtime_error("setter failed"); }); });
    REQUIRE(cache.milliseconds == 20);
    cache.apply(6, set);
    REQUIRE(calls.size() == 5 && calls.back() == 6);
}

void revisions()
{
    Rig r(1000);
    std::atomic<bool> done{false}, consistent{true};
    std::thread reader([&] {
        uint64_t previous = 0;
        while (!done)
        {
            auto before = r.ctl.currentRevision();
            auto snap = r.ctl.snapshot();
            auto after = r.ctl.currentRevision();
            if (previous > before || before > snap.revision || snap.revision > after)
                consistent = false;
            previous = after;
            std::this_thread::yield();
        }
    });
    struct Join
    {
        std::atomic<bool> &stop;
        std::thread &thread;
        ~Join() { stop = true; thread.join(); }
    } join{done, reader};
    r.connect();
    auto before = r.ctl.currentRevision();
    REQUIRE(before == r.ctl.snapshot().revision);
    r.ctl.setBuzzerAlertOnly(true);
    WAIT(r.ctl.snapshot().buzzerRevision);
    REQUIRE(r.ctl.currentRevision() > before && r.state() == State::ConnectedIdle);
    r.start();
    REQUIRE(!r.ctl.snapshot().warmupBoundaryTicks);
    REQUIRE(r.ctl.stopRun());
    WAIT(r.state() == State::ConnectedIdle);
    REQUIRE(r.ctl.currentRevision() == r.ctl.snapshot().revision && consistent);
    REQUIRE(r.ctl.snapshot().hasPlanSummary && r.ctl.snapshot().plannedCounts[0] == 5);
}

void warmupStop()
{
    auto p = compile(heated(), 1);
    Wire w;
    for (auto t : {125000000, 249999999})
    {
        w.start(p);
        w.board.advance(t);
        REQUIRE(!w.board.edges(3).empty() && w.board.edges(4).empty());
        w.send(0x23);
        auto counts = w.board.status().counts;
        w.board.advance(p.sequenceEnd + 1);
        REQUIRE(w.board.status().counts == counts && !counts[0] && !counts[7]);
    }
    w.start(p);
    w.board.advance(250005000);
    REQUIRE(w.board.edges(0).at(0) == 250005000);
    for (int g : {0, 4, 6, 7, -1})
    {
        Rig r;
        r.connect();
        r.start(p);
        if (g < 0)
        {
            r.board->offline = true;
            WAIT(r.state() == State::Uncertain);
        }
        else
        {
            auto s = r.board->status();
            s.counts[g] = 1;
            r.board->setStatus(s);
            WAIT(r.state() == State::ConnectedIdle);
            REQUIRE(!r.ctl.snapshot().report && r.ctl.snapshot().raw.empty());
            REQUIRE(!r.ctl.snapshot().remaining && !r.ctl.returnMotor() && r.sent(0x22) == 1);
            REQUIRE(r.sent(0x23) == 1 && r.ctl.snapshot().message.find("提前触发") != std::string::npos);
        }
    }
}
} // namespace

int main()
{
    try
    {
        for (auto test : std::initializer_list<std::pair<const char *, void (*)()>>{{"E03 E04 A02", versions},
        {"E02 E05 A01 A03", noMotor}, {"W1 CLK", warmup}, {"W2 516 cases", dualLaser}, {"W3 protection", warmupStop},
        {"F01", finalFrame}, {"F02", stopBoundaries}, {"B03", drainConfirmation}, {"F03", buzzer},
        {"C1 P2-6", portsAndTimeouts}, {"P1-1 P1-4", revisions}, {"W3 limits", clkMatrix},
        {"T01", handshake},
                                                                                    {"T03", frequencies},
                                                                                    {"T04", vectorTest},
                                                                                    {"T05", continuous},
                                                                                    {"T06", interruption},
                                                                                    {"T07", recovery},
                                                                                    {"T08", telemetry},
                                                                                    {"T09", boundaries}})
        {
            std::cout << test.first << " " << std::flush;
            test.second();
            std::cout << "PASS" << std::endl;
        }
    }
    catch (const std::exception &e)
    {
        std::cerr << "FAIL " << e.what() << std::endl;
        return 1;
    }
}
